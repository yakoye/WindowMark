#include "WinPointerTrail.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <set>
#include <system_error>

namespace windowmark::win {
namespace {

constexpr wchar_t kTrailClass[] = L"WindowMark.PointerTrail";
constexpr WORD kArrowId = 32512;   // OCR_NORMAL / IDC_ARROW
// 独立版 SilkPointer 运行期间一直持有的事件名。两份同时开会画出两条尾线。
constexpr wchar_t kStandaloneEvent[] = L"Local\\SilkPointer.Exit.87bc41";

[[nodiscard]] HCURSOR SystemArrow() {
    return LoadCursorW(nullptr, MAKEINTRESOURCEW(kArrowId));
}

[[nodiscard]] DWORD ReadDword(const wchar_t* key, const wchar_t* name, DWORD fallback) {
    DWORD value = 0;
    DWORD size = sizeof(value);
    return RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_REG_DWORD, nullptr, &value, &size) ==
                   ERROR_SUCCESS
               ? value
               : fallback;
}

// 辅助功能里设的指针颜色，注册表里是 0xBBGGRR。没设过时用 Windows 自己的默认亮黄。
[[nodiscard]] Rgb SystemPointerColor() {
    const DWORD bgr = ReadDword(L"Software\\Microsoft\\Accessibility", L"CursorColor", 0x00FAFA);
    return ((bgr & 0xFFU) << 16) | (bgr & 0xFF00U) | ((bgr >> 16) & 0xFFU);
}

[[nodiscard]] std::vector<std::uint8_t> ReadFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// 只认系统辅助功能生成的那一份，而且只读本地文件。
[[nodiscard]] std::vector<NativeArrowImage> LoadNativeArrow() {
    wchar_t text[MAX_PATH * 2]{};
    DWORD size = sizeof(text);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Control Panel\\Cursors", L"Arrow", RRF_RT_REG_SZ,
                     nullptr, text, &size) != ERROR_SUCCESS) {
        return {};
    }
    const std::filesystem::path path(text);
    std::error_code ec;
    if (_wcsicmp(path.filename().c_str(), L"arrow_eoa.cur") != 0 || !path.is_absolute() ||
        std::wcsncmp(text, L"\\\\", 2) == 0 ||
        std::filesystem::file_size(path, ec) > 4U * 1024U * 1024U || ec) {
        return {};
    }
    return ParseNativeArrow(ReadFile(path));
}

// 系统现在用多大的箭头画布。
[[nodiscard]] int ArrowCanvas(int baseSize) {
    int size = 32;
    ICONINFO info{};
    if (GetIconInfo(SystemArrow(), &info)) {
        BITMAP bitmap{};
        if (GetObjectW(info.hbmColor ? info.hbmColor : info.hbmMask, sizeof(bitmap), &bitmap)) {
            size = bitmap.bmWidth;
        }
        if (info.hbmColor) DeleteObject(info.hbmColor);
        if (info.hbmMask) DeleteObject(info.hbmMask);
    }
    const double scale = std::clamp(GetDpiForSystem() / 96.0, 1.0, 3.0);
    return std::clamp(std::max(size, static_cast<int>(std::nearbyint(baseSize * scale))), 32, 256);
}

[[nodiscard]] int CursorBaseSize() {
    return std::clamp(
        static_cast<int>(ReadDword(L"Control Panel\\Cursors", L"CursorBaseSize", 32)), 32, 256);
}

// 一个线程内的画布窗口。只由画尾线的线程使用。
class TrailSurface {
public:
    explicit TrailSurface(int side) : side_(side) {
        static const ATOM atom = [] {
            WNDCLASSEXW wc{};
            wc.cbSize = sizeof(wc);
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.lpfnWndProc = [](HWND hwnd, UINT msg, WPARAM w, LPARAM l) -> LRESULT {
                if (msg == WM_NCHITTEST) return HTTRANSPARENT;
                if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
                return DefWindowProcW(hwnd, msg, w, l);
            };
            wc.lpszClassName = kTrailClass;
            return RegisterClassExW(&wc);
        }();
        if (atom == 0) return;
        hwnd_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW |
                                    WS_EX_NOACTIVATE | WS_EX_TOPMOST,
                                kTrailClass, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr,
                                GetModuleHandleW(nullptr), nullptr);
        dc_ = CreateCompatibleDC(nullptr);
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(info.bmiHeader);
        info.bmiHeader.biWidth = side;
        info.bmiHeader.biHeight = -side;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        void* bits = nullptr;
        bitmap_ = CreateDIBSection(dc_, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        bits_ = static_cast<std::uint32_t*>(bits);
        if (bitmap_) previous_ = SelectObject(dc_, bitmap_);
    }
    ~TrailSurface() {
        if (hwnd_) DestroyWindow(hwnd_);
        if (previous_) SelectObject(dc_, previous_);
        if (bitmap_) DeleteObject(bitmap_);
        if (dc_) DeleteDC(dc_);
    }
    TrailSurface(const TrailSurface&) = delete;
    TrailSurface& operator=(const TrailSurface&) = delete;

    [[nodiscard]] bool Ready() const noexcept { return hwnd_ && bits_; }

    void Present(const Rect& rect, const std::vector<std::uint32_t>& pixels) {
        const int width = rect.width();
        const int height = rect.height();
        if (pixels.empty() || width > side_ || height > side_) {
            Hide();
            return;
        }
        for (int y = 0; y < height; ++y) {
            std::memcpy(bits_ + static_cast<std::size_t>(y) * static_cast<std::size_t>(side_),
                        pixels.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(width),
                        static_cast<std::size_t>(width) * sizeof(std::uint32_t));
        }
        POINT position{rect.left, rect.top};
        POINT origin{};
        SIZE size{width, height};
        BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        // 锁屏、切换桌面时这里会失败，那时本来就看不见，下一帧再说。
        if (!UpdateLayeredWindow(hwnd_, nullptr, &position, &size, dc_, &origin, 0, &blend,
                                 ULW_ALPHA)) {
            Hide();
            return;
        }
        if (!visible_) {
            SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
            visible_ = true;
        }
    }
    void Hide() {
        if (!visible_) return;
        ShowWindow(hwnd_, SW_HIDE);
        visible_ = false;
    }

private:
    int side_{};
    HWND hwnd_{};
    HDC dc_{};
    HBITMAP bitmap_{};
    HGDIOBJ previous_{};
    std::uint32_t* bits_{};
    bool visible_{false};
};

void RunTrail(HANDLE stop, Rgb color, PointF offset) {
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const float scale = std::clamp(static_cast<float>(GetDpiForSystem()) / 96.0F, 1.0F, 3.0F);
    PointerTrail trail(scale);
    TrailSurface surface(trail.Side());
    // 高精度定时器只影响自己，不改全系统的时钟精度。老系统没有这个选项就用普通的。
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                          TIMER_ALL_ACCESS);
    if (!timer) timer = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
    if (!surface.Ready() || !timer) {
        if (timer) CloseHandle(timer);
        return;
    }

    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    int interval = 16;
    for (;;) {
        LARGE_INTEGER due{};
        due.QuadPart = -10000LL * interval;
        SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
        const HANDLE handles[] = {stop, timer};
        const DWORD woke = MsgWaitForMultipleObjects(2, handles, FALSE, INFINITE, QS_ALLINPUT);
        if (woke == WAIT_OBJECT_0 || woke == WAIT_FAILED) break;
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        if (woke != WAIT_OBJECT_0 + 1) continue;

        CURSORINFO cursor{};
        cursor.cbSize = sizeof(cursor);
        if (!GetCursorInfo(&cursor) || cursor.flags != CURSOR_SHOWING) {
            surface.Hide();
            trail.Reset();
            interval = 60;
            continue;
        }
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        const PointF at{static_cast<float>(cursor.ptScreenPos.x) + offset.x,
                        static_cast<float>(cursor.ptScreenPos.y) + offset.y};
        const Rect rect = trail.Step(
            at, static_cast<double>(now.QuadPart) * 1000.0 / static_cast<double>(frequency.QuadPart));
        if (rect.width() <= 0) {
            surface.Hide();
            interval = 16;
            continue;
        }
        interval = 8;
        surface.Present(rect, trail.Render(color));
    }
    CloseHandle(timer);
}

} // namespace

bool WinPointerTrail::RestoreArrow() noexcept {
    // 重新载入用户自己的指针方案，各档 DPI 的图形一起恢复。
    if (!SystemParametersInfoW(SPI_SETCURSORS, 0, nullptr, 0)) return false;
    arrowReplaced_ = false;
    DeleteFileW(marker_.c_str());
    return true;
}

bool WinPointerTrail::Recover(std::wstring& error) {
    if (GetFileAttributesW(marker_.c_str()) == INVALID_FILE_ATTRIBUTES) return true;
    if (RestoreArrow()) return true;
    error = L"上次的自定义箭头未能恢复，可以在 Windows 鼠标设置里重新应用指针方案。";
    return false;
}

void WinPointerTrail::Stop() noexcept {
    if (worker_.joinable()) {
        SetEvent(stop_);
        worker_.join();
    }
    if (stop_) {
        CloseHandle(stop_);
        stop_ = nullptr;
    }
    if (arrowReplaced_) RestoreArrow();
}

bool WinPointerTrail::ReplaceArrow(TrailInk ink, const PointerTrailSettings& settings,
                                   Rgb systemColor, std::wstring& error) {
    const int baseSize = CursorBaseSize();
    const int canvas = ArrowCanvas(baseSize);
    const int large = std::clamp(static_cast<int>(std::nearbyint(canvas * baseSize / 32.0)),
                                 canvas, 256);
    std::set<int> sizes{canvas, large};
    if (canvas <= 128) sizes.insert(canvas * 2);

    std::error_code ec;
    std::filesystem::create_directories(cache_, ec);
    const auto file = cache_ / L"pointer-arrow.cur";
    const auto bytes = BuildCursorFile(ink, {sizes.begin(), sizes.end()}, settings.arrowPercent,
                                       ParseArrowShape(settings.arrowShape), LoadNativeArrow(),
                                       systemColor);
    // 每次都重写：几十毫秒的事，省掉一套「缓存还对不对」的判断。
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    out.close();
    const auto cursor = out ? static_cast<HCURSOR>(LoadImageW(nullptr, file.c_str(), IMAGE_CURSOR,
                                                              canvas, canvas, LR_LOADFROMFILE))
                            : nullptr;
    if (!cursor) {
        error = L"生成拖尾箭头失败，请检查程序目录是否可写。";
        return false;
    }
    std::ofstream marker(marker_, std::ios::trunc);
    marker << "SetSystemCursor\n";
    marker.close();
    // SetSystemCursor 成功后光标归系统所有，失败才需要自己释放。
    if (!marker || !SetSystemCursor(cursor, kArrowId)) {
        DestroyCursor(cursor);
        DeleteFileW(marker_.c_str());
        error = L"替换系统箭头失败，拖尾未启用。";
        return false;
    }
    arrowReplaced_ = true;
    return true;
}

bool WinPointerTrail::Apply(const PointerTrailSettings& settings, std::wstring& error) {
    if (settings.enabled && Active() && settings == applied_) return true;
    if (!settings.enabled) {
        Stop();
        if (!arrowReplaced_) return true;
        error = L"原来的箭头未能恢复，请重试。";
        return false;
    }
    if (const HANDLE other = OpenEventW(SYNCHRONIZE, FALSE, kStandaloneEvent)) {
        CloseHandle(other);
        error = L"独立版「丝线指针」正在运行。请先从它的托盘菜单退出，再启用鼠标拖尾。";
        return false;
    }
    Stop();
    const Rgb systemColor = SystemPointerColor();
    const TrailInk ink = ParseTrailInk(settings.color, systemColor);
    // 尾线从箭尖稍微往里一点的地方长出来，和箭头大小无关。
    const auto canvas = static_cast<float>(ArrowCanvas(CursorBaseSize()));
    const PointF offset{0.7F * canvas / 64.0F, 0.9F * canvas / 64.0F};
    if (settings.arrow && !ReplaceArrow(ink, settings, systemColor, error)) return false;
    stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    try {
        if (!stop_) throw std::system_error(std::make_error_code(std::errc::not_enough_memory));
        worker_ = std::thread(RunTrail, stop_, ink.color, offset);
    } catch (...) {
        Stop();
        error = L"拖尾线程未能启动。";
        return false;
    }
    applied_ = settings;
    return true;
}

} // namespace windowmark::win
