#include "WinDragBackend.h"

#include "PinDiag.h"
#include "WinUtil.h"

#include <algorithm>

namespace windowmark::win {
namespace {

// 钩子回调不带用户参数，只能靠这个。钩子本身是进程级的全局资源，同时存在两个实例
// 本来也没有意义。
WinDragBackend* g_instance = nullptr;

[[nodiscard]] RECT WindowRectOf(HWND hwnd) {
    RECT rect{};
    GetWindowRect(hwnd, &rect);
    return rect;
}

} // namespace

WinDragBackend::~WinDragBackend() { Shutdown(); }

bool WinDragBackend::Apply(const DragSettings& settings, HWND receiver) {
    modifiers_ = ParseDragModifiers(settings.modifiers);
    excluded_.clear();
    excluded_.reserve(settings.excludedAppKeys.size());
    for (const auto& key : settings.excludedAppKeys) {
        if (!key.empty()) excluded_.push_back(LowerAscii(key));
    }

    if (!settings.enabled) {
        Shutdown();
        return true;
    }

    // 定时器回调也使用实例指针。只开自动移窗时，没有手动拖动的鼠标钩子。
    g_instance = this;
    StopEdges();
    edge_ = settings.edge;
    bool ready = true;
    if (edge_.enabled && (edge_.vertical || edge_.horizontal)) {
        if (edge_.mode == EdgeMode::Push) {
            const RAWINPUTDEVICE mouse{1, 2, RIDEV_INPUTSINK, receiver};
            rawRegistered_ = receiver && RegisterRawInputDevices(&mouse, 1, sizeof(mouse));
            ready = rawRegistered_;
        } else {
            edgeTimer_ = SetTimer(nullptr, 0, 50, &WinDragBackend::EdgeTimerProc);
            ready = edgeTimer_ != 0;
        }
        if (!ready) PinDiag(L"自动移窗启动失败，错误 %lu", GetLastError());
    }

    if (modifiers_.Empty()) {
        StopManual();
        return ready;
    }

    // 键盘钩子只为 Win 键而装：Win 键按下再松开、中间什么都没发生时会弹出开始菜单，
    // 要压掉那一次抬起只能靠 WH_KEYBOARD_LL。配置里没勾 Win 就不装——键盘钩子比鼠标
    // 钩子更敏感（杀毒软件更关注、出错影响更大），不该让所有人默认承担。
    const bool needsKeyboard = modifiers_.Contains(0x5B) || modifiers_.Contains(0x5C);
    if (!needsKeyboard && keyboardHook_ != nullptr) {
        UnhookWindowsHookEx(keyboardHook_);
        keyboardHook_ = nullptr;
        winConsumed_ = false;
        PinDiag(L"拖动：键盘钩子已卸（配置里没有 Win 键）");
    }

    if (mouseHook_ != nullptr) {
        // 鼠标钩子已经装着，但配置可能刚勾上 Win 键，键盘钩子还得补装。
        if (needsKeyboard && keyboardHook_ == nullptr) {
            keyboardHook_ = SetWindowsHookExW(WH_KEYBOARD_LL, &WinDragBackend::KeyboardProc,
                                              GetModuleHandleW(nullptr), 0);
            PinDiag(L"拖动：键盘钩子%s（配置含 Win 键）",
                    keyboardHook_ != nullptr ? L"已装" : L"装不上");
        }
        return ready;
    }

    mouseHook_ = SetWindowsHookExW(WH_MOUSE_LL, &WinDragBackend::MouseProc,
                                   GetModuleHandleW(nullptr), 0);
    if (mouseHook_ == nullptr) {
        PinDiag(L"拖动：鼠标钩子装不上，错误 %lu", GetLastError());
        StopManual();
        return false;
    }
    PinDiag(L"拖动：鼠标钩子已装，触发键 %d 个", static_cast<int>(modifiers_.keys.size()));

    if (needsKeyboard) {
        keyboardHook_ = SetWindowsHookExW(WH_KEYBOARD_LL, &WinDragBackend::KeyboardProc,
                                          GetModuleHandleW(nullptr), 0);
        PinDiag(L"拖动：键盘钩子%s（配置含 Win 键）",
                keyboardHook_ != nullptr ? L"已装" : L"装不上");
    }
    return ready;
}

void WinDragBackend::ResetMotion() noexcept {
    if (edge_.mode == EdgeMode::Push && edgeTimer_) {
        KillTimer(nullptr, edgeTimer_);
        edgeTimer_ = 0;
    }
    absoluteInput_ = false;
    absoluteX_ = {};
    absoluteY_ = {};
    hoverX_ = {};
    hoverY_ = {};
    pushX_ = {};
    pushY_ = {};
    pushTarget_ = nullptr;
    pushMonitor_ = nullptr;
}

void WinDragBackend::StopEdges() noexcept {
    if (edgeTimer_) KillTimer(nullptr, edgeTimer_);
    edgeTimer_ = 0;
    if (rawRegistered_) {
        const RAWINPUTDEVICE mouse{1, 2, RIDEV_REMOVE, nullptr};
        if (!RegisterRawInputDevices(&mouse, 1, sizeof(mouse)))
            PinDiag(L"移除原始鼠标输入失败，错误 %lu", GetLastError());
        rawRegistered_ = false;
    }
    ResetMotion();
}

void WinDragBackend::Shutdown() noexcept {
    StopEdges();
    StopManual();
    if (g_instance == this) g_instance = nullptr;
}

void WinDragBackend::StopManual() noexcept {
    if (keyboardHook_ != nullptr) {
        UnhookWindowsHookEx(keyboardHook_);
        keyboardHook_ = nullptr;
        PinDiag(L"拖动：键盘钩子已卸");
    }
    winConsumed_ = false;
    if (mouseHook_ != nullptr) {
        UnhookWindowsHookEx(mouseHook_);
        mouseHook_ = nullptr;
        PinDiag(L"拖动：鼠标钩子已卸");
    }
    dragging_ = false;
    pendingRestore_ = false;
    target_ = nullptr;
}

LRESULT CALLBACK WinDragBackend::MouseProc(int code, WPARAM wParam, LPARAM lParam) {
    // 快速路径：绝大多数时候这里什么都不该做。先看有没有正在拖动，再看修饰键——两个
    // 都是纯内存/纯寄存器判断，不查窗口、不算几何、不碰配置。
    //
    // 这是性能的全部要害：WH_MOUSE_LL 在安装它的线程上同步处理每一个鼠标事件，这里
    // 慢一点，整个系统的鼠标就跟着钝。
    if (code != HC_ACTION || g_instance == nullptr) {
        return CallNextHookEx(nullptr, code, wParam, lParam);
    }

    // 这两行就是空闲路径的全部。这里曾经插过一段耗时统计，量出来才发现插桩自己
    // （两次 QPC、三个原子操作、一个 CAS 循环，外加偶尔一次同步写日志）比被测的
    // 代码还贵，峰值 708µs 全是它贡献的。开销从外面比较「装/不装钩子」更准，
    // 也不用让每个用户为一次验证长期买单。见 tools/bench-drag-hook.py。
    if (!g_instance->dragging_ && !g_instance->AnyModifierDown()) {
        return CallNextHookEx(nullptr, code, wParam, lParam);
    }

    return g_instance->HandleMouse(wParam, lParam);
}

LRESULT CALLBACK WinDragBackend::KeyboardProc(int code, WPARAM wParam, LPARAM lParam) {
    if (code != HC_ACTION || g_instance == nullptr) {
        return CallNextHookEx(nullptr, code, wParam, lParam);
    }
    const auto* info = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam);
    if (info == nullptr) return CallNextHookEx(nullptr, code, wParam, lParam);

    const bool isWin = info->vkCode == VK_LWIN || info->vkCode == VK_RWIN;
    const bool isUp = wParam == WM_KEYUP || wParam == WM_SYSKEYUP;

    // 只吞「确实被手势用掉」的那一次抬起。winConsumed_ 在拖动真正开始、且当时按住的
    // 是 Win 键时才置位。
    //
    // 这个「只吞一次」是这段代码的全部要点：吞过头会把 Win 键整个废掉——单独按一下
    // Win 键再也弹不出开始菜单——那比不做这个功能更糟。
    if (g_instance->winConsumed_ && isWin && isUp) {
        g_instance->winConsumed_ = false;
        return 1;
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

bool WinDragBackend::WinKeyDown() {
    return (GetAsyncKeyState(VK_LWIN) & 0x8000) != 0 ||
           (GetAsyncKeyState(VK_RWIN) & 0x8000) != 0;
}

bool WinDragBackend::AnyModifierDown() const {
    // GetAsyncKeyState 的高位表示「当前按下」。对每个配置的键查一次，量级几十纳秒。
    for (const unsigned vk : modifiers_.keys) {
        if ((GetAsyncKeyState(static_cast<int>(vk)) & 0x8000) != 0) return true;
    }
    return false;
}

bool WinDragBackend::CanDrag(HWND hwnd) const {
    // 对话框可以单独移动，禁用的主窗口不能成为目标。
    if (hwnd == nullptr) return false;
    if (!IsEligibleDragWindow(hwnd)) return false;
    if (IsOwnProcessWindow(hwnd)) return false;
    if (IsExcluded(hwnd)) return false;
    return true;
}

HWND WinDragBackend::TargetWindowAt(POINT pt) const {
    // WindowFromPoint 给的是鼠标底下那个子控件，要一路上溯到顶级窗口。
    HWND hit = WindowFromPoint(pt);
    HWND top = hit != nullptr ? GetAncestor(hit, GA_ROOT) : nullptr;
    if (CanDrag(top)) return top;
    // 点击排除名单内的应用或被模态框禁用的主窗口时，不拖走后面的其他程序。
    if (top && (IsExcluded(top) || (!IsWindowEnabled(top) && IsEligibleTopLevelWindow(top))))
        return nullptr;

    // 鼠标底下那个不能拖，但不能就此放弃。系统会留下一些**看不见却铺满整块屏**的
    // topmost 窗口：锁屏的 Windows.UI.Core.CoreWindow（LockApp.exe）和它的
    // LockScreenInputOcclusionFrame，解锁之后有时并不消失，IsWindowVisible 仍然是 1。
    // 只问 WindowFromPoint 一次就放弃的话，整个手势会在那块屏上彻底失效，而屏幕上
    // 什么异常都看不出来——正是最难查的那种。
    //
    // 于是往 z 序下面找第一个能拖、且盖住这个点的窗口。只在按下时走一次，移动时不走，
    // 所以这点遍历开销不进热路径。
    for (HWND w = GetTopWindow(nullptr); w != nullptr; w = GetWindow(w, GW_HWNDNEXT)) {
        if (!CanDrag(w)) continue;
        RECT frame{};
        if (GetWindowRect(w, &frame) == FALSE) continue;
        if (PtInRect(&frame, pt) == FALSE) continue;
        return w;
    }
    return nullptr;
}

bool WinDragBackend::IsExcluded(HWND hwnd) const {
    if (excluded_.empty()) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    // key 的算法必须和 WinWindowBackend 算 groupKey 的那份完全一致（现在共用
    // WinUtil 里的 LowerAscii），否则排除名单会静默失效——看起来一切正常，就是不生效。
    const std::string key = LowerAscii(WideToUtf8(QueryProcessPath(pid)));
    return std::find(excluded_.begin(), excluded_.end(), key) != excluded_.end();
}

void CALLBACK WinDragBackend::EdgeTimerProc(HWND, UINT, UINT_PTR id, DWORD) {
    if (g_instance && id == g_instance->edgeTimer_) g_instance->PollEdge();
}

namespace {
struct EdgePoint {
    POINT pt{};
    HMONITOR monitor{};
    Rect screen{}, work{};

    bool Read() {
        if (!GetCursorPos(&pt)) return false;
        monitor = MonitorFromPoint(pt, MONITOR_DEFAULTTONULL);
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        if (!monitor || !GetMonitorInfoW(monitor, &info)) return false;
        screen = ToCoreRect(info.rcMonitor);
        work = ToCoreRect(info.rcWork);
        return work.height() > 0 && work.width() > 0;
    }

    // 指针落在任务栏时，取紧邻任务栏的工作区像素。不能穿过遮挡去拖后面的窗口。
    POINT Probe() const {
        return {std::clamp<int>(pt.x, work.left, work.right - 1),
                std::clamp<int>(pt.y, work.top, work.bottom - 1)};
    }

    HWND Hit() const {
        const HWND hit = WindowFromPoint(Probe());
        return hit ? GetAncestor(hit, GA_ROOT) : nullptr;
    }
};

bool MouseHeld() {
    return ((GetAsyncKeyState(VK_LBUTTON) | GetAsyncKeyState(VK_RBUTTON) |
             GetAsyncKeyState(VK_MBUTTON) | GetAsyncKeyState(VK_XBUTTON1) |
             GetAsyncKeyState(VK_XBUTTON2)) & 0x8000) != 0;
}

RevealEdge Direction(int displacement) {
    if (displacement == 0) return RevealEdge::None;
    return displacement > 0 ? RevealEdge::Top : RevealEdge::Bottom;
}
} // namespace

void WinDragBackend::OnRawMouse(HRAWINPUT input) {
    if (!rawRegistered_) return;
    RAWINPUT raw{};
    UINT bytes = sizeof(raw);
    if (GetRawInputData(input, RID_INPUT, &raw, &bytes, sizeof(RAWINPUTHEADER)) == UINT(-1) ||
        bytes < sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE) || raw.header.dwType != RIM_TYPEMOUSE)
        return;
    QueuePush(raw.data.mouse);
}

void WinDragBackend::QueuePush(const RAWMOUSE& mouse) {
    const bool absolute = (mouse.usFlags & MOUSE_MOVE_ABSOLUTE) != 0;
    if (dragging_ || mouse.usButtonFlags) {
        ResetMotion();
        return;
    }
    if (!absolute && !mouse.lLastX && !mouse.lLastY) return;
    EdgePoint point;
    if (!point.Read()) {
        ResetMotion();
        return;
    }
    const auto& r = point.screen;
    const auto& p = point.pt;
    const int ax = edge_.horizontal ? AbsolutePush::Direction(p.x, r.left, r.right) : 0;
    const int ay = edge_.vertical ? AbsolutePush::Direction(p.y, r.top, r.bottom) : 0;
    const bool atX = absolute ? ax != 0 : edge_.horizontal && (p.x == r.left || p.x == r.right - 1);
    const bool atY = absolute ? ay != 0 : edge_.vertical && (p.y == r.top || p.y == r.bottom - 1);
    if ((!atX && !atY) || MouseHeld()) {
        ResetMotion();
        return;
    }
    const HWND target = point.Hit();
    if (!target || target != pushTarget_ || point.monitor != pushMonitor_ || absolute != absoluteInput_) {
        ResetMotion();
        if (!target) return;
        pushTarget_ = target;
        pushMonitor_ = point.monitor;
    }
    if (absolute) {
        absoluteInput_ = true;
        const auto now = GetTickCount64();
        absoluteX_.Enter(ax, now);
        absoluteY_.Enter(ay, now);
        if (!edgeTimer_) edgeTimer_ = SetTimer(nullptr, 0, 16, &WinDragBackend::EdgeTimerProc);
        if (!edgeTimer_) ResetMotion();
        return;
    }
    if (edge_.horizontal) pushX_.Add(p.x, r.left, r.right, mouse.lLastX, edge_.sensitivity);
    if (edge_.vertical) pushY_.Add(p.y, r.top, r.bottom, mouse.lLastY, edge_.sensitivity);
    // 一帧合并多个高频鼠标报告，不在每个报告里查进程、提交跨进程移窗。
    if (!edgeTimer_ && (pushX_.Pending() || pushY_.Pending())) {
        edgeTimer_ = SetTimer(nullptr, 0, 10, &WinDragBackend::EdgeTimerProc);
        if (!edgeTimer_) ResetMotion();
    }
}

void WinDragBackend::PollEdge() {
    const bool pushing = edge_.mode == EdgeMode::Push;
    if (pushing && !absoluteInput_ && edgeTimer_) {
        KillTimer(nullptr, edgeTimer_);
        edgeTimer_ = 0;
    }
    EdgePoint point;
    if (dragging_ || MouseHeld() || !point.Read()) {
        ResetMotion();
        return;
    }
    const auto& screen = point.screen;
    const auto& work = point.work;
    const auto& pt = point.pt;
    const Rect screenX = SwapAxes(screen);
    const Rect workX = SwapAxes(work);
    RevealEdge x = RevealEdge::None, y = RevealEdge::None;
    int stepX = 0, stepY = 0;
    HWND hwnd{};
    if (pushing) {
        if (!pushTarget_ || pushMonitor_ != point.monitor || point.Hit() != pushTarget_) {
            ResetMotion();
            return;
        }
        hwnd = pushTarget_;
        if (absoluteInput_) {
            const auto now = GetTickCount64();
            stepX = absoluteX_.Tick(AbsolutePush::Direction(pt.x, screen.left, screen.right),
                                    edge_.sensitivity, now);
            stepY = absoluteY_.Tick(AbsolutePush::Direction(pt.y, screen.top, screen.bottom),
                                    edge_.sensitivity, now);
            if (!absoluteX_.Active() && !absoluteY_.Active()) ResetMotion();
            if (!stepX && !stepY) return;
        } else {
            stepX = pushX_.Take(pt.x, screen.left, screen.right);
            stepY = pushY_.Take(pt.y, screen.top, screen.bottom);
        }
        x = Direction(stepX);
        y = Direction(stepY);
    } else {
        if ((edge_.horizontal && RevealEdgeAt(screenX, workX, pt.x) != RevealEdge::None) ||
            (edge_.vertical && RevealEdgeAt(screen, work, pt.y) != RevealEdge::None))
            hwnd = point.Hit();
        const auto id = reinterpret_cast<WindowId>(hwnd);
        const auto now = GetTickCount64();
        if (edge_.horizontal)
            x = hoverX_.Sample(id, screenX, workX, pt.y, pt.x, now, edge_.dwellMs);
        if (edge_.vertical)
            y = hoverY_.Sample(id, screen, work, pt.x, pt.y, now, edge_.dwellMs);
    }
    if ((x == RevealEdge::None && y == RevealEdge::None) || !hwnd ||
        IsZoomed(hwnd) || !CanDrag(hwnd) ||
        MonitorFromWindow(hwnd, MONITOR_DEFAULTTONULL) != point.monitor) {
        if (absoluteInput_) ResetMotion();
        return;
    }

    const Rect visible = ExtendedFrame(hwnd);
    const POINT probe = point.Probe();
    int dx = RevealOffset(SwapAxes(visible), screenX, workX, probe.y, x);
    int dy = RevealOffset(visible, screen, work, probe.x, y);
    RespectDisplaySeams(screen, pt.x, pt.y, dx, dy, [](int sx, int sy) {
        return MonitorFromPoint({sx, sy}, MONITOR_DEFAULTTONULL) != nullptr;
    });
    RECT raw{};
    if ((!dx && !dy) || !GetWindowRect(hwnd, &raw) || point.Hit() != hwnd) {
        if (absoluteInput_) ResetMotion();
        return;
    }
    if (pushing) {
        const auto now = GetTickCount64();
        dx = pushX_.Step(raw.left, stepX, dx, now);
        dy = pushY_.Step(raw.top, stepY, dy, now);
        if (!dx && !dy) return;
    }
    if (!SetWindowPos(hwnd, nullptr, raw.left + dx, raw.top + dy, 0, 0,
                      SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOSIZE | SWP_ASYNCWINDOWPOS)) {
        ResetMotion();
    }
}

void WinDragBackend::RestoreForDrag(POINT cursor) {
    // 最大化的窗口先还原，否则 SetWindowPos 对它无效——和拖标题栏的行为一致。
    //
    // 还原之后要让窗口跟着光标走，而不是跳回它上次的还原位置：把光标在最大化窗口里的
    // 横向比例，映射到还原后的宽度上。否则手一动窗口就窜到别处，很难接着拖。
    const RECT before = WindowRectOf(target_);
    const double ratioX =
        before.right > before.left
            ? static_cast<double>(cursor.x - before.left) / (before.right - before.left)
            : 0.5;

    ShowWindow(target_, SW_RESTORE);

    const RECT after = WindowRectOf(target_);
    const int width = after.right - after.left;
    const int height = after.bottom - after.top;
    const int left = cursor.x - static_cast<int>(ratioX * width);
    // 纵向不按比例：还原后窗口通常比原来矮很多，按比例算会把标题栏送到光标上方，
    // 手感是「窗口从手里掉下去」。让光标落在标题栏高度的位置更自然。
    const int top = cursor.y - std::min(height / 2, GetSystemMetrics(SM_CYCAPTION));
    SetWindowPos(target_, nullptr, left, top, width, height,
                 SWP_NOACTIVATE | SWP_NOZORDER);

    startCursor_ = cursor;
    startFrame_ = ToCoreRect(WindowRectOf(target_));
}

void WinDragBackend::TraceReset() {
    // 有没有开诊断只在按下的那一刻查一次。每个事件都去查文件属性的话，光这一下就够
    // 让钩子变慢。
    traceOn_ = PinDiagOn();
    traceCount_ = 0;
}

void WinDragBackend::TraceAdd(WPARAM message, POINT pt, RECT applied, long long micros,
                              BOOL ok) {
    if (!traceOn_ || traceCount_ >= kTraceCap) return;
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    trace_[traceCount_++] =
        TraceEntry{now.QuadPart, message, pt, applied, micros, ok};
}

void WinDragBackend::TraceDump(const wchar_t* why) const {
    if (!traceOn_ || traceCount_ == 0) return;
    LARGE_INTEGER freq{};
    QueryPerformanceFrequency(&freq);
    const double tick = freq.QuadPart > 0 ? 1000.0 / static_cast<double>(freq.QuadPart) : 0.0;
    const long long base = trace_[0].qpc;
    PinDiag(L"拖动跟踪（%s）：%d 条", why, traceCount_);
    for (int i = 0; i < traceCount_; ++i) {
        const TraceEntry& e = trace_[i];
        PinDiag(L"  +%7.1fms  msg=%llu  pt=(%ld,%ld)  ->(%ld,%ld,%ld,%ld)  "
                L"SetWindowPos %lldus %s",
                static_cast<double>(e.qpc - base) * tick,
                static_cast<unsigned long long>(e.message), e.pt.x, e.pt.y, e.applied.left,
                e.applied.top, e.applied.right, e.applied.bottom, e.setPosMicros,
                e.setPosOk != FALSE ? L"ok" : L"失败");
    }
}

LRESULT WinDragBackend::PassMoveThrough(WPARAM message, LPARAM lParam) {
    // 移动事件必须放行，绝对不能像按下/松开那样吞掉。
    //
    // WH_MOUSE_LL 返回非零 = 这个事件不再往下走，对移动来说就是**光标不动**。而真实鼠标
    // 报的是相对位移，系统拿「当前光标位置 + 这一跳的位移」算出 MSLLHOOKSTRUCT::pt——
    // 光标被钉死，pt 就永远只在按下点附近晃一个鼠标 tick 的距离，永不累加。表现正是
    // 「窗口只晃一下就不动了」。
    //
    // 这个 bug 能躲过合成测试：SendInput 用绝对坐标时 pt 不依赖当前光标位置，照样累加，
    // 看起来完全正常。要测出来，注入的必须是相对位移（见 tools/check-drag-offscreen.py）。
    //
    // 放行的代价只是应用会看到光标划过——按下已经被吞了，它不认为有键按着，最多触发一点
    // 悬停高亮。比起拖不动，这不值一提。
    return CallNextHookEx(nullptr, HC_ACTION, message, lParam);
}

void WinDragBackend::CenterOnCursorMonitor(POINT cursor) {
    // 按光标所在的那块屏，不是窗口现在大部分身体所在的那块。这个手势最主要的用途是
    // 把跑到屏幕外的窗口找回来，那时用户正盯着自己点的地方，窗口就该回到眼前这块屏。
    HMONITOR monitor = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (monitor == nullptr || GetMonitorInfoW(monitor, &info) == FALSE) return;

    // 用工作区而不是整块屏：任务栏占掉的那一条不该算进居中的范围。
    const Rect centered =
        CenterInWorkArea(ToCoreRect(WindowRectOf(target_)), ToCoreRect(info.rcWork));
    SetWindowPos(target_, nullptr, centered.left, centered.top, 0, 0,
                 SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOSIZE);
}

LRESULT WinDragBackend::HandleMouse(WPARAM message, LPARAM lParam) {
    const auto* info = reinterpret_cast<const MSLLHOOKSTRUCT*>(lParam);
    if (info == nullptr) return CallNextHookEx(nullptr, HC_ACTION, message, lParam);

    switch (message) {
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN: {
        if (dragging_) break;
        HWND target = TargetWindowAt(info->pt);
        if (target == nullptr) break;

        target_ = target;
        startCursor_ = info->pt;
        startFrame_ = ToCoreRect(WindowRectOf(target));
        // 左键整窗移动，右键按九宫格决定拉哪几条边。
        leftButton_ = message == WM_LBUTTONDOWN;
        edges_ = leftButton_ ? DragEdges{true, true, true, true}
                             : HitZone(startFrame_, info->pt.x, info->pt.y);
        dragging_ = true;
        TraceReset();
        TraceAdd(message, info->pt, ToWinRect(startFrame_), 0, TRUE);
        // 这次拖动是按着 Win 键触发的话，它的抬起就归这次手势了。只有装了键盘钩子
        // 才谈得上吞——没装的话置位也没人读。
        if (keyboardHook_ != nullptr && WinKeyDown()) winConsumed_ = true;
        pendingRestore_ = IsZoomed(target_) != FALSE;
        return 1;   // 吞掉：这一次按下已经被手势用掉了
    }

    case WM_MOUSEMOVE: {
        if (!dragging_) break;
        if (pendingRestore_) {
            RestoreForDrag(info->pt);
            pendingRestore_ = false;
        }
        const Rect next = ApplyDrag(startFrame_, edges_, info->pt.x - startCursor_.x,
                                    info->pt.y - startCursor_.y,
                                    GetSystemMetrics(SM_CXMINTRACK),
                                    GetSystemMetrics(SM_CYMINTRACK));
        const RECT r = ToWinRect(next);
        const UINT flags = SWP_NOACTIVATE | SWP_NOZORDER | (edges_.IsMove() ? SWP_NOSIZE : 0U);
        // SWP_NOACTIVATE：拖背景窗口不该抢焦点，这正是这个手势好用的地方。
        // 诊断关着的时候（默认如此）这里只有一次 SetWindowPos，一个多余的时钟调用都没有。
        if (!traceOn_) {
            SetWindowPos(target_, nullptr, r.left, r.top, r.right - r.left,
                         r.bottom - r.top, flags);
            return PassMoveThrough(message, lParam);
        }
        LARGE_INTEGER t0{};
        LARGE_INTEGER t1{};
        LARGE_INTEGER freq{};
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&t0);
        const BOOL ok =
            SetWindowPos(target_, nullptr, r.left, r.top, r.right - r.left,
                         r.bottom - r.top, flags);
        QueryPerformanceCounter(&t1);
        const long long micros =
            freq.QuadPart > 0 ? (t1.QuadPart - t0.QuadPart) * 1000000 / freq.QuadPart : 0;
        TraceAdd(message, info->pt, r, micros, ok);
        return PassMoveThrough(message, lParam);
    }

    case WM_LBUTTONUP:
    case WM_RBUTTONUP: {
        if (!dragging_) break;
        // 按下到松开几乎没动 = 单击，把窗口居中。这一次点击本来就已经被按下那一步吞掉了，
        // 应用永远收不到它——不接这个手势，它就是白白浪费的一个事件。
        //
        // 只认左键：右键的单击也被吞了，但右键管缩放，让它改位置会很意外。
        // 最大化的窗口不动：它已经占满屏幕，居中没有意义。
        if (leftButton_ && target_ != nullptr && IsZoomed(target_) == FALSE &&
            IsTap(info->pt.x - startCursor_.x, info->pt.y - startCursor_.y, kTapSlop)) {
            CenterOnCursorMonitor(info->pt);
            TraceAdd(message, info->pt, WindowRectOf(target_), 0, TRUE);
        }
        TraceAdd(message, info->pt, RECT{}, 0, TRUE);
        TraceDump(L"松开");
        traceOn_ = false;
        dragging_ = false;
        pendingRestore_ = false;
        target_ = nullptr;
        // 两个键的抬起都要吞，因为对应的按下已经被吞掉了——放行一个没有配对按下的
        // 抬起，应用的状态机会错乱。右键这一次尤其关键：放行它，应用会当成一次完整
        // 右击并弹出上下文菜单。
        return 1;
    }

    default:
        break;
    }
    return CallNextHookEx(nullptr, HC_ACTION, message, lParam);
}

} // namespace windowmark::win
