#include "WinImeTrayGuard.h"
#include "windowmark/core/ImeGuardPolicy.h"
#include "windowmark/core/LogRetention.h"
#include <shellapi.h>
#include <wtsapi32.h>
#include <fstream>
#include <thread>

namespace windowmark::win {
namespace {
constexpr wchar_t kClass[] = L"WindowMark.ImeTrayGuard.Backend";
constexpr wchar_t kUnsupportedXamlMessage[] = L"当前 Windows XAML 组件尚未适配，已保留启用设置。请更新 WindowMark。";
// 会话日志只留最近这些，够查一两周的问题。
constexpr std::size_t kKeepLogs = 20;
constexpr std::uintmax_t kKeepLogBytes = 8ULL * 1024 * 1024;
constexpr wchar_t kVersionKey[] = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
ULONGLONG TimeValue(FILETIME time) {
    return (static_cast<ULONGLONG>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
}
ULONGLONG ProcessCreated(HANDLE process) {
    FILETIME created{}, exited{}, kernel{}, user{};
    return process && GetProcessTimes(process, &created, &exited, &kernel, &user) ? TimeValue(created) : 0;
}
}
WinImeTrayGuard::~WinImeTrayGuard() { Shutdown(); }
bool WinImeTrayGuard::Initialize(std::filesystem::path tools, std::filesystem::path data) {
    tools_ = std::move(tools); data_ = std::move(data); marker_ = data_ / L"active-session.lock";
    {
        std::ifstream cache(data_ / L"width-cache.conf");
        ime_guard::WidthHint value;
        if(cache >> value.milliDip >> value.dpi >> value.taskbar.left >> value.taskbar.top >> value.taskbar.right >> value.taskbar.bottom;
           cache && ime_guard::Valid(value)) widthHint_=value;
    }
    WNDCLASSW cls{}; cls.hInstance = GetModuleHandleW(nullptr); cls.lpfnWndProc = WndProc;
    cls.lpszClassName = kClass;
    if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    taskbarCreated_ = RegisterWindowMessageW(L"TaskbarCreated");
    // 隐藏顶层窗口接收 Explorer/显示器广播；message-only 窗口收不到广播。
    hwnd_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kClass, L"", WS_POPUP,
                           0, 0, 0, 0, nullptr, nullptr, cls.hInstance, this);
    if (!hwnd_) return false;
    if (!SetTimer(hwnd_, 1, 250, nullptr) ||
        !WTSRegisterSessionNotification(hwnd_, NOTIFY_FOR_THIS_SESSION)) {
        message_ = L"无法建立恢复监视器，未启用保护。";
        DestroyWindow(hwnd_); hwnd_ = nullptr; return false;
    }
    TrimLogs();
    return true;
}
void WinImeTrayGuard::TrimLogs() const {
    // 旧版会留下几万个小文件，删完要好几秒，不能占着界面线程。退出时不等它，下次启动接着删。
    try {
        std::thread([directory = data_] {
            SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
            try { (void)TrimSessionLogs(directory, kKeepLogs, kKeepLogBytes); } catch (...) {}
        }).detach();
    } catch (...) {}   // 起不了线程就算了，清日志不值得影响保护本身。
}
std::wstring WinImeTrayGuard::Compatibility() const {
#ifdef WINDOWMARK_IME_GUARD_TESTING
    if (fixturePid_) return {};
#endif
    wchar_t buildText[32]{}; DWORD size = sizeof(buildText), revision = 0;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, kVersionKey, L"CurrentBuildNumber", RRF_RT_REG_SZ,
                     nullptr, buildText, &size) != ERROR_SUCCESS) return L"无法读取系统版本。";
    size = sizeof(revision);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, kVersionKey, L"UBR", RRF_RT_REG_DWORD,
                     nullptr, &revision, &size) != ERROR_SUCCESS) return L"无法读取系统补丁版本。";
    const auto build = static_cast<unsigned>(wcstoul(buildText, nullptr, 10));
    if (!ImeGuardPlatformEligible(build)) {
        return std::wstring(L"Windows 10 适配已暂停，当前接口不支持该任务栏。系统：") +
               std::to_wstring(build) + L"." + std::to_wstring(revision);
    }
    const HWND taskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!taskbar) return L"尚未找到原生任务栏。";
    return {};
}
void WinImeTrayGuard::SetRequested(bool value) {
    if (requested_ == value) return;
    requested_ = value;
    if (onRequestedChanged) onRequestedChanged(value);
}
DWORD WinImeTrayGuard::TargetPid() const {
#ifdef WINDOWMARK_IME_GUARD_TESTING
    if (fixturePid_) return fixturePid_;
#endif
    DWORD pid{};
    if (const HWND bar = FindWindowW(L"Shell_TrayWnd", nullptr)) GetWindowThreadProcessId(bar, &pid);
    return pid;
}
bool WinImeTrayGuard::TargetExited() const {
    return targetProcess_ && WaitForSingleObject(targetProcess_, 0) == WAIT_OBJECT_0;
}
bool WinImeTrayGuard::MarkerObsolete(DWORD pid, ULONGLONG created) const {
    std::ifstream input(marker_);
    std::string line;
    DWORD previousPid{}; ULONGLONG previousCreated{};
    while (std::getline(input, line)) {
        if (line.starts_with("target_pid=")) previousPid = static_cast<DWORD>(strtoul(line.c_str()+11, nullptr, 10));
        if (line.starts_with("target_created=")) previousCreated = _strtoui64(line.c_str()+15, nullptr, 10);
    }
    if (previousPid && previousCreated) {
        HANDLE previous = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, previousPid);
        if (!previous) return GetLastError() == ERROR_INVALID_PARAMETER;
        const auto stamp = ProcessCreated(previous);
        const bool gone = WaitForSingleObject(previous, 0) == WAIT_OBJECT_0 || (stamp && stamp != previousCreated);
        CloseHandle(previous);
        return gone;
    }
    // 兼容旧版仅记录主程序 PID 的标记：新 Explorer 晚于标记创建，旧布局不会跨进程遗留。
    WIN32_FILE_ATTRIBUTE_DATA attributes{};
    return pid && created && GetFileAttributesExW(marker_.c_str(), GetFileExInfoStandard, &attributes) &&
        created > TimeValue(attributes.ftLastWriteTime);
}
bool WinImeTrayGuard::Enable(bool automatic) {
    // 保存用户偏好；运行失败、任务栏未就绪不等于用户取消启用。
    SetRequested(true);
    if (!hwnd_ || shuttingDown_) { message_ = L"恢复监视器不可用，未启用。"; return false; }
    if (client_.Current().running) { message_ = L"等待上一会话恢复完成后再启用。"; return false; }
    recovering_ = false;
    const auto reason = Compatibility();
    if (!reason.empty()) {
        message_ = L"已保存启用设置；" + reason;
        if (!TargetPid()) RecoverLayout(L"已保存启用设置，等待任务栏就绪后自动恢复。");
        return false;
    }
    const DWORD pid = TargetPid();
    HANDLE target = pid ? OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr;
    const auto created = ProcessCreated(target);
    if (!target || !created || WaitForSingleObject(target, 0) != WAIT_TIMEOUT) {
        if (target) CloseHandle(target);
        RecoverLayout(L"已保存启用设置，等待任务栏进程就绪。"); return false;
    }
    if (targetProcess_) CloseHandle(targetProcess_);
    targetProcess_ = target;
    observedPid_ = pid; observedCreated_ = created;
    std::error_code ec;
    const bool marked = std::filesystem::exists(marker_, ec);
    const bool obsolete = marked && MarkerObsolete(pid, created);
    if (obsolete) std::filesystem::remove(marker_, ec);
    const bool remains = std::filesystem::exists(marker_, ec);
    if (ec) {
        message_ = L"启用设置已保留；无法读取恢复标记，请检查程序目录权限。";
        return false;
    }
    // 未确认标记存在时只能复用已有空闲端点，控制程序禁止首次附加。
    // 旧版端点的 WM_COPYDATA 会原子拒绝仍持有租约或恢复失败的会话。
    reuseOnly_ = automatic && remains;
    hadPreviousMarker_ = remains;
    try {
        // Explorer 加载独立运行副本，避免安装目录 DLL 锁定阻塞升级/卸载。
        const auto id = std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
        // 本次进程内的自动重试复用同一份组件，避免等待期间反复复制 EXE/DLL 占满磁盘。
        if (runtime_.empty()) runtime_ = data_ / L"runtime" / id;
        const auto& runtime = runtime_;
        std::filesystem::create_directories(runtime);
        // 记录实际分支，区分普通启动与旧标记端点恢复，避免仅凭最终宽度误判测试。
        {
            std::ofstream trace(data_ / L"last-recovery.txt", std::ios::trunc);
            trace << "automatic=" << automatic << "\nmarked=" << marked << "\nobsolete=" << obsolete
                  << "\nremains=" << remains << "\nreuse_only=" << reuseOnly_ << "\n";
        }
        for (const auto* name : {L"WindowMarkXamlContainerTrial.exe", L"WindowMarkXamlContainerTap.dll"})
            std::filesystem::copy_file(tools_ / name, runtime / name, std::filesystem::copy_options::skip_existing);
        log_ = data_ / (id + L".jsonl");
        std::ofstream marker(marker_, std::ios::trunc);
        marker << "pid=" << GetCurrentProcessId() << "\ntarget_pid=" << pid
               << "\ntarget_created=" << created << "\n"; marker.close();
        if (!marker) throw std::runtime_error("marker");
        DWORD fixturePid = 0;
#ifdef WINDOWMARK_IME_GUARD_TESTING
        fixturePid = fixturePid_;
#endif
        client_.SetWidthHint(widthHint_);
        if (!client_.Start(runtime, log_, fixturePid, reuseOnly_)) {
            message_ = client_.Current().error;
            // 不能确认失败发生在哪一步，保留标记供下次启动诊断。
            if (requested_ && reuseOnly_) RetryExistingEndpoint();
            return false;
        }
        if (!reuseOnly_) TrimLogs();
        hadLease_ = true; message_ = L"已请求启用，正在核验原生容器；尚未生效。";
        taskbar_ = FindWindowW(L"Shell_TrayWnd", nullptr);
        taskbarDpi_ = taskbar_ ? GetDpiForWindow(taskbar_) : 0;
        taskbarMonitor_ = taskbar_ ? MonitorFromWindow(taskbar_, MONITOR_DEFAULTTONULL) : nullptr;
        SetRequested(true); return true;
    } catch (...) {
        message_ = L"启用设置已保留；准备原生组件或恢复标记失败，当前未生效。"; return false;
    }
}
bool WinImeTrayGuard::Active() const noexcept {
    const auto& s = client_.Current();
    const auto now = GetTickCount64();
    return requested_ && s.targetHeartbeat && s.targetHeartbeat <= now && now - s.targetHeartbeat <= 3000 &&
        ImeGuardActuallyActive(s.running, s.stopping, s.state, s.restoreFailures);
}
std::wstring WinImeTrayGuard::StatusText() const {
    const auto& s = client_.Current();
    if (s.running && s.stopping) return L"正在恢复系统默认布局；请稍候。";
    if (recovering_) return message_;
    if (Active()) return L"原生占位保护已生效：" + std::to_wstring(static_cast<int>(s.width)) +
        L" DIP；未添加替代图标。";
    if (requested_ && s.running && s.state == 2 && s.width == 0)
        return L"正在学习完整宽度；请让原生输入法图标显示一次，随后自动生效。";
    return message_;
}
void WinImeTrayGuard::Restore() {
    recovering_ = false;
    reuseFailures_ = 0;
    SetRequested(false);
    if (client_.Current().running) { client_.Stop(); message_ = L"正在恢复系统默认布局。"; }
    else {
        std::error_code ec;
        if (std::filesystem::exists(marker_, ec) || ec)
            message_ = L"没有活动控制会话，但上次恢复未确认；请查看日志，不重复连接 Explorer。";
        else message_ = L"已关闭；没有本进程正在修改的布局。";
    }
}
void WinImeTrayGuard::Pause(const wchar_t* reason) {
    recovering_ = false;
    if (!requested_ && !client_.Current().running) return;
    client_.Stop(); message_ = reason;
}
void WinImeTrayGuard::RecoverLayout(const wchar_t* reason) {
    if (!requested_ || shuttingDown_) return;
    recovering_ = true;
    recoverAt_ = GetTickCount64() + 2000;
    client_.Stop();
    message_ = reason;
}
void WinImeTrayGuard::RetryExistingEndpoint(bool neverAttached) {
    if (!requested_ || shuttingDown_) return;
    const unsigned delay = reuseFailures_ == 0 ? 5 : reuseFailures_ == 1 ? 15 : 30;
    ++reuseFailures_;
    recovering_ = true;
    recoverAt_ = GetTickCount64() + delay * 1000ULL;
    message_ = neverAttached ? L"任务栏诊断连接尚未就绪，未发生附加；" + std::to_wstring(delay) + L" 秒后自动重试。" :
        L"已开启自动恢复，当前未占位；" + std::to_wstring(delay) + L" 秒后重试已有原生端点，不重新注入。";
}
void WinImeTrayGuard::SaveWidthCache() {
    const auto& status=client_.Current();
    const auto bar=FindWindowW(L"Shell_TrayWnd",nullptr);
    if(status.width<12 || status.width>512 || !bar)return;
    ime_guard::WidthHint value;
    value.milliDip=static_cast<std::int64_t>(status.width*1000.0);
    value.dpi=GetDpiForWindow(bar);
    if(!GetWindowRect(bar,&value.taskbar) || !ime_guard::Valid(value))return;
    if(value.milliDip==widthHint_.milliDip && value.dpi==widthHint_.dpi && EqualRect(&value.taskbar,&widthHint_.taskbar))return;
    const auto path=data_/L"width-cache.conf",pending=data_/L"width-cache.tmp";
    std::ofstream file(pending,std::ios::trunc);
    file<<value.milliDip<<' '<<value.dpi<<' '<<value.taskbar.left<<' '<<value.taskbar.top<<' '<<value.taskbar.right<<' '<<value.taskbar.bottom;
    file.close();
    if(file && MoveFileExW(pending.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))widthHint_=value;
}
void WinImeTrayGuard::Tick() {
    client_.Tick();
    const auto& s = client_.Current();
    if (Active()) { reuseFailures_ = 0;SaveWidthCache(); }
    if (requested_ && !shuttingDown_) {
        const DWORD pid = TargetPid();
        HANDLE target = pid ? OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr;
        const auto created = ProcessCreated(target);
        if (target) CloseHandle(target);
        if (created && (pid != observedPid_ || created != observedCreated_)) {
            observedPid_ = pid; observedCreated_ = created;
            RecoverLayout(L"任务栏进程已重建，保留启用设置，等待稳定后自动恢复。");
        } else if (TargetExited() && !recovering_) {
            RecoverLayout(L"任务栏进程已退出，保留启用设置，等待新任务栏。");
        }
    }
    if (s.running && s.restoreFailures) Pause(L"恢复校验异常；已停止续租，请查看日志。");
    if (!s.running && hadLease_) {
        hadLease_ = false;
        if (s.exitCode==kImeUnsupportedXaml && s.writes==0 && s.restoreFailures==0) {
            // 只清理本次未发起附加的标记。旧会话可能尚未完成恢复。
            std::error_code ec;
            if (!hadPreviousMarker_) std::filesystem::remove(marker_,ec);
            recovering_=false;
            message_=kUnsupportedXamlMessage;
        } else if (!reuseOnly_ && s.exitCode==8 && s.writes==0 && s.restoreFailures==0) {
            // 控制程序确认所有连接均 ERROR_NOT_FOUND，且从未进入附加路径；可等待连接就绪再试。
            std::error_code ec;std::filesystem::remove(marker_,ec);
            if(!ec)RetryExistingEndpoint(true);
            else {recovering_=false;message_=L"诊断连接尚未就绪，但恢复标记清理失败，请检查程序目录权限。";}
        } else if (TargetExited() || ImeGuardRestored(s.running, s.exitCode, s.state, s.writes, s.restores, s.restoreFailures)) {
            std::error_code ec; std::filesystem::remove(marker_, ec);
            if (ec) { recovering_ = false; message_ = L"布局已恢复，但恢复标记清理失败；请手动检查。"; }
            else if (!recovering_ && requested_ && !shuttingDown_ && s.writes > 0)
                RecoverLayout(L"原生布局已确认恢复，保留启用设置并重新建立保护。");
            else if (!recovering_) message_ = requested_ ? L"启用设置已保留，当前保护停止。" : L"已关闭，原生布局已确认恢复。";
        } else if (requested_ && !shuttingDown_ && !s.restoreFailures) {
            // 无已知恢复失败时，后续只请求端点自身确认空闲；不删除未确认标记。
            // 没有端点的重试每次结果都一样，只留第一份日志，否则一天能攒近三千个文件。
            if (reuseOnly_ && s.exitCode == kImeNoEndpoint && reuseFailures_ > 0) {
                std::error_code ec;
                std::filesystem::remove(log_, ec);
            }
            RetryExistingEndpoint();
        } else { recovering_ = false; message_ = L"已开启但未生效：恢复校验失败，请查看诊断日志。"; }
    }
    if (recovering_ && requested_ && !s.running && !suspended_) {
        const auto now = GetTickCount64();
        if (now >= recoverAt_ && Compatibility().empty()) {
            // 未确认标记存在时，Enable 仅允许已有端点复用，不重走附加入口。
            Enable(true);
        }
    }
    if (requested_ && s.running && !s.stopping && !recovering_) {
        const HWND bar = FindWindowW(L"Shell_TrayWnd", nullptr);
        if (bar && bar == taskbar_ &&
            (GetDpiForWindow(bar) != taskbarDpi_ || MonitorFromWindow(bar, MONITOR_DEFAULTTONULL) != taskbarMonitor_))
            RecoverLayout(L"任务栏缩放或所在显示器变化，正在自动重新学习宽度。");
    }
}
void WinImeTrayGuard::Check() {
    const auto reason = Compatibility();
    if (reason.empty() && requested_ && !client_.Current().running &&
        client_.Current().exitCode==kImeUnsupportedXaml) {
        message_=kUnsupportedXamlMessage;
        return;
    }
    if (!client_.Current().running)
        message_ = reason.empty() ? L"已开放各种缩放与多屏下的主任务栏测试；启用时校验原生组件兼容性。" : reason;
}
void WinImeTrayGuard::OpenDiagnostics(HWND owner) const {
    std::error_code ec; std::filesystem::create_directories(data_, ec);
    if (!ec) ShellExecuteW(owner, L"open", data_.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}
void WinImeTrayGuard::Shutdown() {
    if (shuttingDown_) return;
    shuttingDown_ = true;
    // 正常退出只停止运行会话，保留用户启用偏好；失败和系统事件也不清除配置。
    onRequestedChanged = {};
    Restore();
    const auto deadline = GetTickCount64() + 6500;
    while (client_.Current().running && GetTickCount64() < deadline) { Tick(); Sleep(20); }
    if (hwnd_) { WTSUnRegisterSessionNotification(hwnd_); DestroyWindow(hwnd_); hwnd_ = nullptr; }
    if (targetProcess_) { CloseHandle(targetProcess_); targetProcess_ = nullptr; }
}
LRESULT CALLBACK WinImeTrayGuard::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* self = reinterpret_cast<WinImeTrayGuard*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        self = static_cast<WinImeTrayGuard*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (self) {
        if (msg == WM_TIMER) { self->Tick(); return 0; }
        if (msg == WM_DISPLAYCHANGE || msg == WM_DPICHANGED)
            self->RecoverLayout(L"显示布局变化，等待稳定后自动恢复保护。");
        if (msg == self->taskbarCreated_ && self->taskbarCreated_)
            self->RecoverLayout(L"Explorer 已重建任务栏，保留启用设置，自动恢复保护。");
        if (msg == WM_POWERBROADCAST && wp == PBT_APMSUSPEND) {
            self->suspended_ |= 4; self->RecoverLayout(L"系统休眠，唤醒后自动恢复保护。");
        }
        if (msg == WM_POWERBROADCAST && (wp == PBT_APMRESUMEAUTOMATIC || wp == PBT_APMRESUMESUSPEND)) {
            self->suspended_ &= ~4U; self->RecoverLayout(L"系统已唤醒，等待布局稳定后恢复保护。");
        }
        if (msg == WM_WTSSESSION_CHANGE && (wp == WTS_SESSION_LOCK ||
            wp == WTS_REMOTE_DISCONNECT || wp == WTS_CONSOLE_DISCONNECT))
        {
            self->suspended_ |= wp == WTS_SESSION_LOCK ? 1U : 2U;
            self->RecoverLayout(L"会话锁定或断开，解锁或重连后自动恢复保护。");
        }
        if (msg == WM_WTSSESSION_CHANGE && (wp == WTS_SESSION_UNLOCK ||
            wp == WTS_REMOTE_CONNECT || wp == WTS_CONSOLE_CONNECT)) {
            self->suspended_ &= wp == WTS_SESSION_UNLOCK ? ~1U : ~2U;
            self->RecoverLayout(L"会话已恢复，等待布局稳定后恢复保护。");
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
}
