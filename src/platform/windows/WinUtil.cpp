#include "WinUtil.h"

#include "AppIdentity.h"

#include <dwmapi.h>
#include <shlobj.h>

#include <algorithm>
#include <cwctype>
#include <iterator>
#include <string_view>
#include <system_error>
#include <vector>

namespace windowmark::win {

std::string WideToUtf8(const std::wstring& value) {
    if (value.empty()) return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string result(static_cast<std::size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), result.data(), needed, nullptr, nullptr);
    return result;
}

std::wstring Utf8ToWide(const std::string& value) {
    if (value.empty()) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring result(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), result.data(), needed);
    return result;
}

std::string LowerAscii(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return value;
}

bool IsOwnProcessWindow(HWND hwnd) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    return pid == GetCurrentProcessId();
}

std::wstring QueryProcessPath(DWORD processId) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
    if (!process) return {};

    // Virtually every path fits in MAX_PATH; only fall back to a heap buffer for the
    // rare long one, instead of allocating 64 KB on every call.
    std::wstring result;
    wchar_t inlineBuffer[MAX_PATH];
    DWORD size = static_cast<DWORD>(std::size(inlineBuffer));

    if (QueryFullProcessImageNameW(process, 0, inlineBuffer, &size) && size > 0) {
        result.assign(inlineBuffer, size);
    } else if (GetLastError() == ERROR_INSUFFICIENT_BUFFER) {
        std::wstring buffer(32768, L'\0');
        size = static_cast<DWORD>(buffer.size());
        if (QueryFullProcessImageNameW(process, 0, buffer.data(), &size) && size > 0) {
            buffer.resize(size);
            result = std::move(buffer);
        }
    }

    CloseHandle(process);
    return result;
}

std::string FileStemUtf8(const std::wstring& path) {
    if (path.empty()) return {};
    return WideToUtf8(std::filesystem::path(path).stem().wstring());
}

Rect ToCoreRect(const RECT& rect) {
    return Rect{rect.left, rect.top, rect.right, rect.bottom};
}

RECT ToWinRect(const Rect& rect) {
    return RECT{rect.left, rect.top, rect.right, rect.bottom};
}

namespace {

std::filesystem::path KnownFolder(REFKNOWNFOLDERID id) {
    PWSTR value = nullptr;
    if (FAILED(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &value)) || !value) {
        return {};
    }
    std::filesystem::path result(value);
    CoTaskMemFree(value);
    return result;
}

} // namespace

std::filesystem::path InstalledExePath() {
    wchar_t buffer[MAX_PATH * 4]{};
    const DWORD length = GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
    if (length == 0 || length >= std::size(buffer)) return {};
    return std::filesystem::path(buffer);
}

std::filesystem::path LocalDataRoot() {
    auto base = KnownFolder(FOLDERID_LocalAppData);
    return base.empty() ? std::filesystem::path{} : base / L"WindowMark";
}

std::filesystem::path PortableConfigPath() {
    const auto exe = InstalledExePath();
    if (exe.empty()) return {};
    return exe.parent_path() / L"settings.conf";
}

std::filesystem::path PortableMarkerPath() {
    const auto exe = InstalledExePath();
    if (exe.empty()) return {};
    return exe.parent_path() / L"portable.on";
}

bool CreateDesktopShortcut(std::filesystem::path& outPath) {
    const auto exe = InstalledExePath();
    const auto desktop = KnownFolder(FOLDERID_Desktop);
    if (exe.empty() || desktop.empty()) return false;
    outPath = desktop / L"WindowMark.lnk";

    // 和安装程序建开始菜单快捷方式用的是同一套做法（InstallerCommon.cpp）。COM 已经在
    // WinMain 里初始化过了。
    IShellLinkW* link = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                IID_IShellLinkW, reinterpret_cast<void**>(&link)))) {
        return false;
    }
    bool ok = false;
    link->SetPath(exe.wstring().c_str());
    link->SetWorkingDirectory(exe.parent_path().wstring().c_str());
    link->SetDescription(L"WindowMark - 同应用多窗口书签层");
    link->SetIconLocation(exe.wstring().c_str(), 0);
    IPersistFile* file = nullptr;
    if (SUCCEEDED(link->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&file)))) {
        ok = SUCCEEDED(file->Save(outPath.wstring().c_str(), TRUE));
        file->Release();
    }
    link->Release();
    return ok;
}

std::filesystem::path ReadConfiguredConfigPath() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, app::kProductKeyPath, 0, KEY_QUERY_VALUE, &key) !=
        ERROR_SUCCESS) {
        return {};
    }
    DWORD type = 0;
    DWORD bytes = 0;
    LSTATUS status =
        RegQueryValueExW(key, app::kConfigPathValue, nullptr, &type, nullptr, &bytes);
    if (status != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ) ||
        bytes < sizeof(wchar_t)) {
        RegCloseKey(key);
        return {};
    }
    std::vector<wchar_t> buffer(bytes / sizeof(wchar_t) + 1, L'\0');
    status = RegQueryValueExW(key, app::kConfigPathValue, nullptr, &type,
                              reinterpret_cast<BYTE*>(buffer.data()), &bytes);
    RegCloseKey(key);
    if (status != ERROR_SUCCESS || buffer[0] == L'\0') return {};
    return std::filesystem::path(buffer.data());
}

bool WriteConfiguredConfigPath(const std::filesystem::path& path) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, app::kProductKeyPath, 0, nullptr, 0, KEY_SET_VALUE,
                        nullptr, &key, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    LSTATUS status = ERROR_SUCCESS;
    if (path.empty()) {
        status = RegDeleteValueW(key, app::kConfigPathValue);
        if (status == ERROR_FILE_NOT_FOUND) status = ERROR_SUCCESS;
    } else {
        const std::wstring text = path.wstring();
        status = RegSetValueExW(key, app::kConfigPathValue, 0, REG_SZ,
                                reinterpret_cast<const BYTE*>(text.c_str()),
                                static_cast<DWORD>((text.size() + 1) * sizeof(wchar_t)));
    }
    RegCloseKey(key);
    return status == ERROR_SUCCESS;
}

bool IsDirectoryWritable(const std::filesystem::path& directory) {
    if (directory.empty()) return false;
    std::error_code ec;
    if (!std::filesystem::is_directory(directory, ec)) return false;
    // 真写一次再删掉。只看权限位在网络盘和只读介质上会给出错误答案。
    const auto probe = directory / (L"windowmark-write-probe-" + std::to_wstring(GetCurrentProcessId()) +
                                     L"-" + std::to_wstring(GetTickCount64()) + L".tmp");
    HANDLE file = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                              FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    CloseHandle(file);
    return true;
}

ConfigLocation CurrentConfigLocation() {
    return ConfigLocation{PortableConfigPath(), ConfigSource::Portable, false};
}

std::filesystem::path RoamingDataRoot() {
    auto base = KnownFolder(FOLDERID_RoamingAppData);
    return base.empty() ? std::filesystem::path{} : base / L"WindowMark";
}

bool IsCloaked(HWND hwnd) {
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked)))) {
        return cloaked != 0;
    }
    return false;
}

// System UI that is not a window in the sense the user means. Everything here was seen
// getting an outline in practice, or is a default tacky-borders ships for the same reason.
//
// The IME entry is the one that matters most. "Windows 输入体验" is a full-screen
// Windows.UI.Core.CoreWindow owned by TextInputHost that DWM keeps cloaked, so it passes
// the cloaked check while idle - but typing uncloaks it and the switcher flyout uncloaks
// it too, which put a screen-sized outline on screen for as long as the candidate list was
// up. Cloak, uncloak, cloak: that is the flicker.
//
// Making this list configurable is ROADMAP item 1 (window_rules).
constexpr std::wstring_view kExcludedClasses[] = {
    L"Progman",                             // desktop
    L"WorkerW",                             // desktop wallpaper host
    L"Shell_TrayWnd",                       // taskbar
    L"Shell_SecondaryTrayWnd",              // taskbar on secondary monitors
    L"Windows.UI.Core.CoreWindow",          // 「Windows 输入体验」, full-screen IME host
    L"XamlExplorerHostIslandWindow",        // Explorer's XAML islands
    L"TopLevelWindowForOverflowXamlIsland", // tray overflow flyout
    L"Shell_InputSwitchTopLevelWindow",     // 「Input Flyout」, the IME switcher, 480x410
    L"MS_WebcheckMonitor",                  // Explorer helper; 1920x1010 but never painted
    L"CicLoaderWndClass",                   // ctfmon helper
};

// ApplicationFrameWindow is the host frame for UWP apps, and a real one - 设置, 照片,
// 计算器 - is a window the user means, so the class cannot simply be excluded. The shell
// reuses it for its own chrome though: the IME candidate bar is an ApplicationFrameWindow
// too, measured at 751x90 with an empty title, and that one must not get an outline.
//
// What tells them apart is ownership. An app's frame belongs to ApplicationFrameHost.exe;
// the shell's belongs to explorer.exe. GetShellWindow() is the desktop window, so whoever
// owns it is the shell - looked up per call rather than cached, because explorer can
// restart and come back with a different pid.
bool IsShellOwned(HWND hwnd) {
    DWORD windowPid = 0;
    GetWindowThreadProcessId(hwnd, &windowPid);
    if (windowPid == 0) return false;

    DWORD shellPid = 0;
    GetWindowThreadProcessId(GetShellWindow(), &shellPid);
    return shellPid != 0 && windowPid == shellPid;
}

namespace {

// "12,0,12,20" -> 四个整数。写坏了返回 false。
[[nodiscard]] bool ParseFourInts(const std::string& text, int (&out)[4]) {
    std::size_t start = 0;
    for (int i = 0; i < 4; ++i) {
        const std::size_t comma = text.find(',', start);
        const std::string piece =
            text.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        if (piece.empty()) return false;
        try {
            out[i] = std::stoi(piece);
        } catch (...) {
            return false;
        }
        if (comma == std::string::npos) return i == 3;
        start = comma + 1;
    }
    return true;
}

} // namespace

std::vector<ShadowInset> ParseShadowInsets(const std::vector<std::string>& entries) {
    std::vector<ShadowInset> out;
    for (const auto& entry : entries) {
        // rfind：类名里不会有冒号，但将来值的写法可能有，所以以最后一个冒号为界。
        const std::size_t colon = entry.rfind(':');
        if (colon == std::string::npos || colon == 0) continue;
        int values[4]{};
        if (!ParseFourInts(entry.substr(colon + 1), values)) continue;
        if (values[0] == 0 && values[1] == 0 && values[2] == 0 && values[3] == 0) continue;
        const auto selector = entry.substr(0, colon);
        const auto separator = selector.find('@');
        std::wstring executable;
        std::wstring className;
        if (separator == std::string::npos) {
            className = Utf8ToWide(selector);
        } else {
            executable = Utf8ToWide(selector.substr(0, separator));
            className = Utf8ToWide(selector.substr(separator + 1));
            if (executable.empty() || className.empty()) continue;
        }
        out.push_back({className, values[0], values[1], values[2], values[3], executable});
    }
    return out;
}

bool ApplyShadowInset(HWND hwnd, RECT& rect, const wchar_t* className,
                      const std::vector<ShadowInset>& insets) {
    if (insets.empty() || className == nullptr) return false;
    for (const auto& shadow : insets) {
        if (shadow.className != className) continue;
        if (!shadow.executable.empty()) {
            DWORD pid{};
            GetWindowThreadProcessId(hwnd, &pid);
            const auto name = std::filesystem::path(QueryProcessPath(pid)).filename().wstring();
            if (_wcsicmp(name.c_str(), shadow.executable.c_str()) != 0) continue;
        }
        const LONG width = rect.right - rect.left;
        const LONG height = rect.bottom - rect.top;
        // 收过头会让矩形翻转。写错的值应该看着不对，而不是让边框消失或者反着画。
        if (shadow.left + shadow.right < width && shadow.top + shadow.bottom < height) {
            rect.left += shadow.left;
            rect.top += shadow.top;
            rect.right -= shadow.right;
            rect.bottom -= shadow.bottom;
        }
        return true;
    }
    return false;
}

static bool EligibleWindow(HWND hwnd, const std::vector<std::wstring>& alsoExclude,
                           const std::vector<std::wstring>& forceInclude, bool forDrag) {
    if (!IsWindow(hwnd) || !IsWindowVisible(hwnd)) return false;
    if (GetAncestor(hwnd, GA_ROOT) != hwnd) return false;

    // 排除名单先于强制名单：两边都写了就当没写强制的。谁也说不清那是什么意思，
    // 而「不要画」比「一定要画」更保险。
    bool forced = false;
    if (!forceInclude.empty() || !alsoExclude.empty()) {
        wchar_t probe[128]{};
        if (GetClassNameW(hwnd, probe, static_cast<int>(std::size(probe))) > 0) {
            for (const auto& name : alsoExclude) {
                if (name == probe) return false;
            }
            for (const auto& name : forceInclude) {
                if (name == probe) {
                    forced = true;
                    break;
                }
            }
        }
    }
    // 强制名单只跳过后面那些「这像不像一个窗口」的判据。cloaked 不跳——那是「DWM
    // 根本不画它」，给一个不存在于屏幕上的东西描边没有意义。
    if (forced) return !IsCloaked(hwnd);

    // 有 owner 的窗口通常是对话框、属性页那类附属窗口，不是用户心里的「一个窗口」。
    // 但 owner 本身得像个窗口才算数——Delphi / VCL 应用把主窗体挂在一个隐藏的
    // TApplication 窗口下面，那东西是 0x0 尺寸的 TOOLWINDOW，纯粹是框架内部结构。
    //
    // 实测 MobaXterm：主窗口 TMobaXtermForm 各项资格全都合格，却因为 owner 非空被整个
    // 滤掉，从来拿不到边框。所有 VCL 程序都是这个结构，不是个例。
    //
    // 判据取「owner 有实际尺寸且不是 TOOLWINDOW」。真正的模态对话框，owner 是那个有尺寸
    // 的主窗口，照旧被排除。
    if (const HWND owner = GetWindow(hwnd, GW_OWNER); owner != nullptr) {
        const LONG_PTR ownerEx = GetWindowLongPtrW(owner, GWL_EXSTYLE);
        RECT ownerRect{};
        const bool haveRect = GetWindowRect(owner, &ownerRect) != FALSE;
        const bool ownerIsRealWindow = (ownerEx & WS_EX_TOOLWINDOW) == 0 && haveRect &&
                                       (ownerRect.right - ownerRect.left) > 0 &&
                                       (ownerRect.bottom - ownerRect.top) > 0;
        if (ownerIsRealWindow) {
            if (!forDrag) return false;
            // 标准对话框或有标题栏的自绘附属窗可以拖动；菜单和下拉列表仍跳过。
            wchar_t name[64]{};
            GetClassNameW(hwnd, name, static_cast<int>(std::size(name)));
            if (std::wstring_view(name) != L"#32770" &&
                (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CAPTION) != WS_CAPTION) return false;
        }
    }

    if (IsCloaked(hwnd)) return false;

    const LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((exStyle & WS_EX_TOOLWINDOW) != 0) return false;

    // Two bits that say "this is not a window anyone switches to", which is the only kind
    // this app is about. Both were arrived at by catching an actual offender rather than
    // by guessing: ChatGPT's hover chip, 61x32 at the cursor, empty title,
    // style 0x96000000 (WS_POPUP only - no caption, no frame),
    // ex 0x08200028 (NOACTIVATE | NOREDIRECTIONBITMAP | TRANSPARENT | TOPMOST).
    //
    //   WS_EX_NOACTIVATE  - the window refuses activation. Clicking a bookmark activates a
    //                       window; something that cannot be activated cannot be a target.
    //   WS_EX_TRANSPARENT - hit-test transparent, so the mouse passes straight through.
    //                       A window the user cannot even click is not one they mean.
    //
    // Note what is *not* used here. Excluding by class name would have taken out Chrome,
    // Claude and ChatGPT along with it - all three are Chrome_WidgetWin_1, the same class
    // as the chip. Excluding by size would have taken out every minimized window, whose
    // DWM extended bounds measure 183x34. Neither is a property of "is this a real
    // window"; these two flags are.
    if ((exStyle & (WS_EX_NOACTIVATE | WS_EX_TRANSPARENT)) != 0) return false;

    // Chromeless composition overlays: the launcher panel an app drops out of its tray
    // icon, and its like. Measured on Claude's quick-launch box, whose window rect is
    // 767x595 while only a strip at the top is opaque - it collected an outline several
    // times its visible size, and a bookmark tab besides.
    //
    // All four conditions together, because no one of them is enough:
    //   no WS_CAPTION and no WS_THICKFRAME - frameless, but so are plenty of real windows
    //   no WS_SYSMENU               - YeImageViewer and Picasa are frameless yet keep one
    //   WS_EX_NOREDIRECTIONBITMAP   - renders only through DirectComposition
    //
    // WS_EX_TOPMOST separates it just as well and was deliberately not used: pinning a
    // window *sets* that bit, so a frameless window like Czkawka would drop out of
    // tracking the moment the user pinned it, taking its own pin with it. Nothing ever
    // sets WS_EX_NOREDIRECTIONBITMAP on another app's window.
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    const bool frameless = (style & WS_CAPTION) != WS_CAPTION &&
                           (style & WS_THICKFRAME) == 0 &&
                           (style & WS_SYSMENU) == 0;
    if (frameless && (exStyle & WS_EX_NOREDIRECTIONBITMAP) != 0) return false;

    wchar_t className[128]{};
    GetClassNameW(hwnd, className, static_cast<int>(std::size(className)));
    const std::wstring_view cls(className);
    for (const auto excluded : kExcludedClasses) {
        if (cls == excluded) return false;
    }
    for (const auto& excluded : alsoExclude) {
        if (cls == excluded) return false;
    }
    if (cls == L"ApplicationFrameWindow" && IsShellOwned(hwnd)) return false;
    return true;
}

bool IsEligibleTopLevelWindow(HWND hwnd, const std::vector<std::wstring>& alsoExclude,
                              const std::vector<std::wstring>& forceInclude) {
    return EligibleWindow(hwnd, alsoExclude, forceInclude, false);
}

bool IsEligibleDragWindow(HWND hwnd) {
    return IsWindowEnabled(hwnd) && !IsIconic(hwnd) && EligibleWindow(hwnd, {}, {}, true);
}

Rect ExtendedFrame(HWND hwnd, bool& fromDwm) {
    RECT rect{};
    fromDwm = SUCCEEDED(
        DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &rect, sizeof(rect)));
    if (!fromDwm) GetWindowRect(hwnd, &rect);
    return ToCoreRect(rect);
}

Rect ExtendedFrame(HWND hwnd) {
    bool ignored = false;
    return ExtendedFrame(hwnd, ignored);
}

Rect WorkAreaFor(HWND hwnd) {
    HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(monitor, &info)) {
        RECT desktop{};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &desktop, 0);
        return ToCoreRect(desktop);
    }
    return ToCoreRect(info.rcWork);
}

void RemoveStartupRegistration() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                      0,
                      KEY_SET_VALUE,
                      &key) == ERROR_SUCCESS) {
        RegDeleteValueW(key, L"WindowMark");
        RegCloseKey(key);
    }
}

unsigned SystemAccentColor() {
    // DWM stores it as ABGR, which is why the red and blue bytes come out swapped from
    // the order the name suggests.
    DWORD abgr = 0;
    DWORD size = sizeof(abgr);
    DWORD type = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM",
                     L"AccentColor", RRF_RT_REG_DWORD, &type, &abgr, &size) != ERROR_SUCCESS) {
        return 0xFF0078D4u;  // Windows' own default blue, for a machine with no override.
    }
    const unsigned r = abgr & 0xFFu;
    const unsigned g = (abgr >> 8) & 0xFFu;
    const unsigned b = (abgr >> 16) & 0xFFu;
    return 0xFF000000u | (r << 16) | (g << 8) | b;
}

void PurgeAllUserData() {
    RemoveStartupRegistration();
    std::error_code ec;
    const auto root = InstalledExePath().parent_path();
    if (root.empty()) return;
    // 只清理明确属于本程序的条目，绝不递归删除 EXE 所在目录。
    for (const auto* name : {L"settings.conf", L"diag.on", L"diag.log", L"startup.log", L"ImeTrayGuard", L".runtime",
                             L"mouse-speed.restore", L"pointer-arrow.restore"}) {
        ec.clear();
        std::filesystem::remove_all(root / name, ec);
    }
}

} // namespace windowmark::win
