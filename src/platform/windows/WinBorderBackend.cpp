#include "WinBorderBackend.h"

#include "PinDiag.h"
#include "WinBorderPlan.h"
#include "WinDesktopSnapshot.h"
#include "WinShadowProbe.h"

#include <wtsapi32.h>

#include <string>

namespace windowmark::win {
namespace {

constexpr UINT_PTR kResyncTimer = 1;
constexpr UINT_PTR kSettleTimer = 2;
constexpr UINT kResyncMs = 250;
constexpr UINT kSettleMs = 40;
// 后台量完一个窗口的自绘阴影。
constexpr UINT kShadowMeasured = WM_APP + 1;

// 拖动时 Redraw 每秒被调几百次。哪一段吃掉的时间最多，光看代码猜不出来。
struct RedrawTrace {
    bool on{false};
    ULONGLONG checkedAt{};
    ULONGLONG since{};
    int calls{};
    int skipped{};
    int fromMove{};
    int fullSnapshots{};
    double sync{};
    double snap{};
    double plan{};
    double render{};
};
RedrawTrace g_trace;

// 最近一次用来规划的快照，只给诊断报告读。
DesktopSnapshot g_lastSnapshot;

[[nodiscard]] std::vector<std::wstring> ToWideList(const std::vector<std::string>& items) {
    std::vector<std::wstring> out;
    out.reserve(items.size());
    for (const auto& one : items) {
        if (!one.empty()) out.push_back(Utf8ToWide(one));
    }
    return out;
}

[[nodiscard]] LONGLONG Ticks() {
    LARGE_INTEGER value{};
    QueryPerformanceCounter(&value);
    return value.QuadPart;
}

[[nodiscard]] double MsSince(LONGLONG start) {
    static const double perMs = [] {
        LARGE_INTEGER freq{};
        QueryPerformanceFrequency(&freq);
        return static_cast<double>(freq.QuadPart) / 1000.0;
    }();
    return static_cast<double>(Ticks() - start) / perMs;
}

// 每秒问一次诊断开关够了。PinDiagOn() 每次都查文件存在与否，放在每帧都走的路上，
// 那一个系统调用本身就比要测的东西还贵。
[[nodiscard]] bool TraceOn() {
    const ULONGLONG now = GetTickCount64();
    if (now - g_trace.checkedAt >= 1000) {
        g_trace.checkedAt = now;
        g_trace.on = PinDiagOn();
    }
    return g_trace.on;
}

void ReportIfDue() {
    const ULONGLONG now = GetTickCount64();
    if (g_trace.since == 0) {
        g_trace.since = now;
        return;
    }
    if (now - g_trace.since < 1000) return;
    const double secs = static_cast<double>(now - g_trace.since) / 1000.0;
    const double total = g_trace.sync + g_trace.snap + g_trace.plan + g_trace.render;
    const RenderTrace render = TakeRenderTrace();
    PinDiag(L"Redraw %d 次 / %.1fs（%.0f 次每秒），几何事件触发 %d，内容没变跳过 %d，"
            L"整取快照 %d 次"
            L" | 各段累计 ms：sync %.1f  snapshot %.1f  plan %.1f  render %.1f"
            L" | 合计 %.1f ms，占这一秒的 %.0f%%",
            g_trace.calls, secs, g_trace.calls / secs, g_trace.fromMove, g_trace.skipped,
            g_trace.fullSnapshots,
            g_trace.sync, g_trace.snap, g_trace.plan, g_trace.render,
            total, 100.0 * total / (secs * 1000.0));
    // 快照摘要：前台是谁、它在 z 序里排第几、上面压着谁。
    //
    // 「边框穿过了排在它上面的窗口」这类问题，光看系统此刻的 z 序判断不了——里面用的
    // 是快照，而快照有缓存。两份对不上才是根因。
    {
        const auto name = [](HWND hwnd) {
            static wchar_t buffer[64];
            buffer[0] = L'\0';
            if (hwnd != nullptr) GetClassNameW(hwnd, buffer, 64);
            return buffer;
        };
        std::wstring head;
        int index = 0;
        int foregroundIndex = -1;
        for (const auto& entry : g_lastSnapshot.windows) {
            if (entry.hwnd == g_lastSnapshot.foreground) foregroundIndex = index;
            if (index < 8) {
                head += L"  ";
                head += name(entry.hwnd);
                if (entry.hwnd == g_lastSnapshot.foreground) head += L"[前台]";
                if (entry.cloaked) head += L"[cloaked]";
                if (entry.passThrough) head += L"[穿透]";
                if (entry.minimized) head += L"[最小化]";
            }
            ++index;
        }
        PinDiag(L"  快照：共 %d 个窗口，前台是 %s，在快照里排第 %d%s | 头几个：%s",
                static_cast<int>(g_lastSnapshot.windows.size()),
                name(g_lastSnapshot.foreground), foregroundIndex,
                foregroundIndex < 0 ? L"（**不在快照里，减去前台矩形那道保险失效**）" : L"",
                head.c_str());
    }
    PinDiag(L"  render 拆开：%d 帧（每屏各算一帧），圆角段 %d 个"
            L" | 填像素 %.1f ms  画弧 %.1f ms  提交 %.1f ms"
            L" | 圆角共算了 %.2f 百万像素 | 脏区共 %.1f 百万像素，平均每帧 %.2f",
            render.frames, render.arcSegments, render.fillMs, render.arcMs,
            render.commitMs, render.arcPixels / 1000000.0, render.dirtyMegapixels,
            render.frames > 0 ? render.dirtyMegapixels / render.frames : 0.0);
    g_trace.since = now;
    g_trace.calls = 0;
    g_trace.skipped = 0;
    g_trace.fromMove = 0;
    g_trace.fullSnapshots = 0;
    g_trace.sync = 0;
    g_trace.snap = 0;
    g_trace.plan = 0;
    g_trace.render = 0;
}

} // namespace

WinBorderBackend::~WinBorderBackend() { Stop(); }

// 锁屏时把 overlay 收起来。
//
// 锁屏期间 GetForegroundWindow() 会返回 LockApp.exe，它以前台窗口的身份混进快照，边框
// 就画到锁屏界面上；解锁后还要等下一个事件才恢复。而且锁屏后台仍会有窗口在动（播放器、
// 定时刷新的面板），每次都白重画一遍谁也看不见的东西。
//
// 用一个 message-only 窗口收通知，而不是挂在控制窗口上：这件事只跟边框有关，收在边框
// 后端自己手里，生命周期跟着它走，不用去另一层要一个回调。
void WinBorderBackend::StartSessionWatch() {
    if (sessionWindow_ != nullptr) return;
    static const ATOM sessionClass = [] {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpfnWndProc = SessionProc;
        wc.lpszClassName = L"WindowMark.SessionWatch";
        return RegisterClassExW(&wc);
    }();
    if (sessionClass == 0) return;

    sessionWindow_ = CreateWindowExW(0, L"WindowMark.SessionWatch", L"", 0, 0, 0, 0, 0,
                                     HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr),
                                     this);
    if (sessionWindow_ == nullptr) return;
    SetWindowLongPtrW(sessionWindow_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    // 注册失败就当没有这个功能：锁屏时多画几帧没人看见的东西，比起启动不起来是小事。
    WTSRegisterSessionNotification(sessionWindow_, NOTIFY_FOR_THIS_SESSION);
    SetTimer(sessionWindow_, kResyncTimer, kResyncMs, nullptr);
    SetShadowProbeNotify(sessionWindow_, kShadowMeasured);
}

void WinBorderBackend::StopSessionWatch() noexcept {
    if (sessionWindow_ == nullptr) return;
    SetShadowProbeNotify(nullptr, 0);
    WTSUnRegisterSessionNotification(sessionWindow_);
    DestroyWindow(sessionWindow_);
    sessionWindow_ = nullptr;
    suspended_ = false;
}

LRESULT CALLBACK WinBorderBackend::SessionProc(HWND hwnd, UINT msg, WPARAM wParam,
                                               LPARAM lParam) {
    if (msg == kShadowMeasured ||
        (msg == WM_TIMER && (wParam == kResyncTimer || wParam == kSettleTimer))) {
        if (msg == WM_TIMER && wParam == kSettleTimer) KillTimer(hwnd, kSettleTimer);
        if (auto* self = reinterpret_cast<WinBorderBackend*>(
                GetWindowLongPtrW(hwnd, GWLP_USERDATA))) {
            self->Resync();
        }
        return 0;
    }
    if (msg == WM_WTSSESSION_CHANGE) {
        auto* self =
            reinterpret_cast<WinBorderBackend*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (self != nullptr) {
            // 只有锁屏挂起，**其余每一个会话事件都恢复**。
            //
            // 原来只认 UNLOCK 一个恢复事件，于是挂起状态可能再也出不来：锁屏之后走
            // ToDesk 之类的远程接入，到达的是 CONSOLE_CONNECT / REMOTE_CONNECT，
            // UNLOCK 未必来。结果是进程好好跑着、消息循环正常、一条边框也不画，而且
            // overlays_.Sync() 在挂起判断后面，画布尺寸也跟着停在显示配置变化之前
            // （实测挂起时画布还是 1536x864，屏幕已经换成 1920x1080）。
            //
            // 写成「LOCK 挂起，其余一律恢复」而不是逐个列出恢复事件：新的事件类型
            // 只会把它推向「恢复」，不会把它锁死在挂起里。多画几帧没人看的东西是小事，
            // 永远不画是大事。
            if (wParam == WTS_SESSION_LOCK) {
                self->suspended_ = true;
                // 空列表 = 把画布擦干净。不擦的话锁屏界面上会留着上一帧的线。
                self->overlays_.Render({});
                self->lastStrokes_.clear();
                PinDiag(L"会话锁定，边框挂起");
            } else {
                const bool wasSuspended = self->suspended_;
                self->suspended_ = false;
                PinDiag(L"会话事件 %llu，边框%s",
                        static_cast<unsigned long long>(wParam),
                        wasSuspended ? L"恢复" : L"本来就在跑");
                // 恢复时一定要重画一次：Redraw 里的 overlays_.Sync() 会按当前的显示器
                // 配置重建画布，挂起期间的插拔和分辨率变化全靠这一下补上。
                self->Redraw();
            }
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void WinBorderBackend::HealthTick() {
    if (!started_) return;

    // 桌面静着的时候 Redraw 不会被调用，那条 500ms 的检查也就不跑。看门狗这一问补上：
    // 没有任何窗口事件的几分钟里画布照样可能被挤下去。
    if (!suspended_) {
        overlays_.Sync();
        if (overlays_.EnsureBandPositions()) {
            PinDiag(L"看门狗：边框画布被挤到普通窗口下面了，已提回置顶层");
        }
        if (overlays_.NeedsRender()) Redraw();
        return;
    }

    // 挂起只有一个正当理由：锁屏。锁屏时输入桌面是安全桌面（Winlogon），普通用户进程打不开
    // 它；桌面能打开就说明人已经回到自己的桌面了，而解除挂起的那条会话事件没收到。
    //
    // 这就是用户报过两次的「边框不刷新了，重启才好」的形态之一：进程好好跑着、消息循环正常，
    // 就是永远不画。等事件等不来，所以改成自己看一眼。
    HDESK input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!input) return;
    CloseDesktop(input);

    suspended_ = false;
    PinDiag(L"看门狗：边框还挂着但桌面已经回来了，自己恢复");
    // 和收到会话事件时一样走完整的 Redraw：里面的 overlays_.Sync() 会按当前显示器配置重建
    // 画布，挂起期间的插拔和分辨率变化靠这一下补上。
    Redraw();
}

void WinBorderBackend::Resync() {
    if (!started_ || suspended_) return;
    // 没有要画的、屏幕上也没有留着的，就不去枚举窗口。
    if (models_.empty() && lastStrokes_.empty()) return;
    snapshotValid_ = false;
    Redraw();
}

void WinBorderBackend::ScheduleSettle() {
    // 同一个编号重复设定等于重新计时，所以连续拖动期间不会插进来，停手后才查一次。
    if (sessionWindow_ != nullptr) SetTimer(sessionWindow_, kSettleTimer, kSettleMs, nullptr);
}

bool WinBorderBackend::Start(const Settings& settings) {
    if (started_) return true;
    settings_ = settings;
    shadowInsets_ = ParseShadowInsets(settings.tracking.shadowInsets);
    treatAsTopmostClasses_ = ToWideList(settings.tracking.treatAsTopmostClasses);
    overlays_.Sync();
    StartSessionWatch();
    started_ = true;
    PinDiag(L"边框后端启动（overlay 模型）");
    return true;
}

void WinBorderBackend::Apply(const std::vector<BorderModel>& models) {
    if (!started_) return;
    models_ = models;
    // 走到 Apply 的都是几何以外的事件：谁出现了、谁没了、焦点换了、z 序动了。这些都
    // 可能改变快照里除几何以外的任何一项，整份重取。
    snapshotValid_ = false;
    Redraw();
    ScheduleSettle();
}

void WinBorderBackend::MoveBorder(WindowId id, const Rect& frame) {
    if (!started_) return;
    // 几何事件的快速路径：只有一个窗口动了。位置本身会在 Redraw 里从快照现取，这里
    // 只需要把模型里的 frame 跟上，免得下一次 Apply 用到旧值。
    for (auto& model : models_) {
        if (model.windowId == id) {
            model.frame = frame;
            break;
        }
    }
    // 只刷新这一个窗口的几何。frame 参数没直接用：快照里的矩形要和 CaptureDesktop
    // 同一个口径（DWM 扩展边界），混用两个来源会让边框错位一两像素。
    if (snapshotValid_ &&
        !RefreshWindowFrame(snapshot_,
                            reinterpret_cast<HWND>(static_cast<std::uintptr_t>(id)),
                            shadowInsets_)) {
        snapshotValid_ = false;
    }
    Redraw(true);
    ScheduleSettle();
}

void WinBorderBackend::UpdateSettings(const Settings& settings) {
    settings_ = settings;
    shadowInsets_ = ParseShadowInsets(settings.tracking.shadowInsets);
    treatAsTopmostClasses_ = ToWideList(settings.tracking.treatAsTopmostClasses);
    // BorderStroke 已比较颜色和线宽。保留上一帧，才能识别从有边框变为空的情况。
    snapshotValid_ = false;
    if (started_) Redraw();
}

void WinBorderBackend::Redraw(bool fromMove) {
    // 锁屏期间画的东西谁也看不见，而快照里还混着 LockApp.exe。
    if (suspended_) return;

    const bool trace = TraceOn();
    LONGLONG mark = trace ? Ticks() : 0;
    if (trace) {
        ++g_trace.calls;
        if (fromMove) ++g_trace.fromMove;
    }

    // 显示器配置可能变了（插拔、改分辨率、改缩放）。没变时 Sync 只做一次
    // EnumDisplayMonitors 加一次矩形比较，代价可以忽略，所以每帧确认一次就行，
    // 不用再接一套监听。
    overlays_.Sync();
    // 画布可能被挤到普通窗口下面去（实测见 SunkBelowNormalWindows 的注释）。那时段照画、
    // 像素被盖住，从外面看就是「很多窗口没有边框」。每 500ms 确认一次：正常情况下这一走
    // 几步就撞到自己，代价可以忽略；真沉了就提回来。
    const ULONGLONG nowTick = GetTickCount64();
    if (nowTick - lastBandCheck_ >= 500) {
        lastBandCheck_ = nowTick;
        if (overlays_.EnsureBandPositions()) {
            PinDiag(L"边框画布被挤到普通窗口下面了，已提回置顶层");
            // 被提升的画布已标记为需要完整重画。
        }
    }
    if (overlays_.NeedsRender()) snapshotValid_ = false;
    if (trace) {
        g_trace.sync += MsSince(mark);
        mark = Ticks();
    }

    // 一帧只认一份快照，这一帧里所有判断都只看它。以前 Coordinator 记着一份事件驱动
    // 的 active、平台层又实时问 GetForegroundWindow()，两者在焦点切换途中会分家。
    if (!snapshotValid_) {
        snapshot_ = CaptureDesktop(shadowInsets_, treatAsTopmostClasses_);
        snapshotValid_ = true;
        if (trace) ++g_trace.fullSnapshots;
    }
    if (trace) {
        g_trace.snap += MsSince(mark);
        mark = Ticks();
    }

    if (trace) g_lastSnapshot = snapshot_;
    std::vector<BorderStroke> strokes = PlanBorders(snapshot_, models_, settings_);
    if (trace) {
        g_trace.plan += MsSince(mark);
        mark = Ticks();
    }

    // 和上一帧一模一样就什么都不做：同样的线不必再提交一次。
    if (!overlays_.NeedsRender() && strokes == lastStrokes_) {
        if (trace) {
            ++g_trace.skipped;
            ReportIfDue();
        }
        return;
    }
    lastStrokes_ = strokes;
    overlays_.Render(strokes);
    if (trace) {
        g_trace.render += MsSince(mark);
        ReportIfDue();
    }
}

void WinBorderBackend::Stop() noexcept {
    StopSessionWatch();
    overlays_.Destroy();
    models_.clear();
    lastStrokes_.clear();
    snapshotValid_ = false;
    snapshot_ = DesktopSnapshot{};
    started_ = false;
}

} // namespace windowmark::win
