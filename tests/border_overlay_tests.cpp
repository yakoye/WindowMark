#include <windows.h>
#include <dwmapi.h>
#include <cstdio>

static int submissions{};
static bool failNext{};
static RECT submittedArea{};
static BOOL WINAPI Submit(HWND hwnd, const UPDATELAYEREDWINDOWINFO* info) {
    ++submissions;
    submittedArea = *info->prcDirty;
    if (failNext) {
        failNext = false;
        return FALSE;
    }
    return UpdateLayeredWindowIndirect(hwnd, info);
}
#define UpdateLayeredWindowIndirect Submit
#include "WinOverlay.cpp"
#undef UpdateLayeredWindowIndirect
#include "WinBorderPlan.h"
#include "WinShadowProbe.h"

#include <cstdint>

// 建一个用 UpdateLayeredWindow 画自己的窗口：外圈是半透明的阴影，里面是不透明的界面。
static HWND ShadowWindow(int width, int height, RECT margins, HWND reuse = nullptr) {
    HWND hwnd = reuse ? reuse
                      : CreateWindowExW(WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                                        L"WindowMark.ShadowTest", L"", WS_POPUP, -30000, -30000, width,
                                        height, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    HDC dc = CreateCompatibleDC(nullptr);
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), width, -height, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
    void* bits{};
    HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    auto* px = static_cast<std::uint32_t*>(bits);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const bool body = x >= margins.left && x < width - margins.right && y >= margins.top &&
                              y < height - margins.bottom;
            px[y * width + x] = body ? 0xFFE8E9EBU : 0x30000000U;
        }
    }
    HGDIOBJ old = SelectObject(dc, bitmap);
    SIZE size{width, height};
    POINT from{};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    UpdateLayeredWindow(hwnd, nullptr, nullptr, &size, dc, &from, 0, &blend, ULW_ALPHA);
    SelectObject(dc, old);
    DeleteObject(bitmap);
    DeleteDC(dc);
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    return hwnd;
}

// 反复取边界直到四边收进去的量等于 want，最多等三秒。
static bool ShadowBecomes(HWND hwnd, RECT want) {
    RECT window{}, got{};
    for (int i = 0; i < 150; ++i) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        GetWindowRect(hwnd, &window);
        got = window;
        windowmark::win::ApplyMeasuredShadow(hwnd, got);
        got = {got.left - window.left, got.top - window.top, window.right - got.right,
               window.bottom - got.bottom};
        if (i > 0 && EqualRect(&got, &want)) return true;
        Sleep(20);
    }
    std::fprintf(stderr, "shadow got %ld,%ld,%ld,%ld want %ld,%ld,%ld,%ld\n", got.left, got.top,
                 got.right, got.bottom, want.left, want.top, want.right, want.bottom);
    return false;
}

static int OverlayCount() {
    int count = 0;
    EnumThreadWindows(GetCurrentThreadId(), [](HWND hwnd, LPARAM context) -> BOOL {
        wchar_t name[128]{};
        if (GetClassNameW(hwnd, name, 128) && wcscmp(name, windowmark::app::kOverlayWindowClass) == 0)
            ++*reinterpret_cast<int*>(context);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&count));
    return count;
}

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "%d: %s\n", __LINE__, #x); return 1; } } while (false)
int main() {
    using namespace windowmark::win;
    // 只测自建窗口的样式和非客户区状态，不操作第三方窗口，也不改变视觉效果配置。
    WNDCLASSW wc{};
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpfnWndProc = DefWindowProcW;
    wc.style = CS_DROPSHADOW;
    wc.lpszClassName = L"WindowMark.ShadowTest";
    CHECK(RegisterClassW(&wc));
    HWND sample = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW,
                                  -30000, -30000, 400, 300, nullptr, nullptr, wc.hInstance, nullptr);
    CHECK(sample);
    ShowWindow(sample, SW_SHOWNOACTIVATE);
    const auto style = GetWindowLongPtrW(sample, GWL_STYLE);
    const auto extended = GetWindowLongPtrW(sample, GWL_EXSTYLE);
    BOOL ncBefore{}, ncAfter{};
    const auto before = DwmGetWindowAttribute(sample, DWMWA_NCRENDERING_ENABLED, &ncBefore, sizeof(ncBefore));
    CHECK(OverlayCount() == 0);
    MonitorOverlay canvas;
    CHECK(canvas.Create({-30000, -30000, -29900, -29900}));
    CHECK(OverlayCount() == 1);
    BorderStroke line{};
    line.rect = {-29990, -29990, -29975, -29987};
    line.color = 0xff667788u;
    failNext = true;
    canvas.Render({line});
    CHECK(submissions == 1 && canvas.NeedsRepaint());
    canvas.Render({line});
    CHECK(submissions == 2);
    CHECK(submittedArea.left == 0 && submittedArea.right == 100);
    canvas.Render({line});
    CHECK(submissions == 2);
    failNext = true;
    canvas.Render({});
    CHECK(submissions == 3 && canvas.NeedsRepaint());
    canvas.Render({});
    CHECK(submissions == 4);
    canvas.Render({});
    CHECK(submissions == 4);
    CHECK(!canvas.NeedsRepaint());
    canvas.Destroy();
    CHECK(OverlayCount() == 0);
    OverlaySet set;
    set.Sync();
    CHECK(set.NeedsRender());
    set.Render({});
    CHECK(!set.NeedsRender());
    set.Sync();
    CHECK(!set.NeedsRender());
    set.Destroy();
    CHECK(OverlayCount() == 0);
    set.Sync();
    CHECK(set.NeedsRender());
    set.Render({});
    CHECK(!set.NeedsRender());
    set.Destroy();
    CHECK(OverlayCount() == 0);
    CHECK((GetClassLongPtrW(sample, GCL_STYLE) & CS_DROPSHADOW) != 0);
    CHECK(style == GetWindowLongPtrW(sample, GWL_STYLE));
    CHECK(extended == GetWindowLongPtrW(sample, GWL_EXSTYLE));
    const auto after = DwmGetWindowAttribute(sample, DWMWA_NCRENDERING_ENABLED, &ncAfter, sizeof(ncAfter));
    CHECK(before == after && ncBefore == ncAfter);
    // 前台窗口盖住别人的边框，但盖不住置顶窗口的：后者按定义在它上面。
    {
        using namespace windowmark;
        const auto window = [](std::uintptr_t id, RECT frame, bool topmost) {
            SnapshotWindow one;
            one.hwnd = reinterpret_cast<HWND>(id);
            one.frame = frame;
            one.topmost = topmost;
            return one;
        };
        DesktopSnapshot desk;
        desk.windows = {window(16, {100, 100, 300, 300}, true), window(32, {0, 0, 800, 600}, false),
                        window(48, {150, 350, 400, 500}, false)};
        desk.foreground = desk.windows[1].hwnd;
        Settings settings;
        BorderModel pinned;
        pinned.windowId = 16;
        pinned.pinned = true;
        CHECK(!PlanBorders(desk, {pinned}, settings).empty());
        BorderModel covered;
        covered.windowId = 48;
        CHECK(PlanBorders(desk, {covered}, settings).empty());
    }
    // 窗口自己是直角的，边框跟着画直角；说不准的照设置画圆角。
    {
        using namespace windowmark;
        const auto radiusOf = [](HWND hwnd, const Settings& settings) {
            SnapshotWindow one;
            one.hwnd = hwnd;
            GetWindowRect(hwnd, &one.frame);
            DesktopSnapshot desk;
            desk.windows = {one};
            BorderModel model;
            model.windowId = reinterpret_cast<std::uintptr_t>(hwnd);
            const auto strokes = PlanBorders(desk, {model}, settings);
            return strokes.empty() ? -1.0F : strokes.front().radius;
        };
        const auto popup = [](DWORD extended) {
            HWND hwnd = CreateWindowExW(extended, L"WindowMark.ShadowTest", L"", WS_POPUP | WS_CAPTION | WS_THICKFRAME,
                                        -30000, -30000, 400, 300, nullptr, nullptr,
                                        GetModuleHandleW(nullptr), nullptr);
            ShowWindow(hwnd, SW_SHOWNOACTIVATE);
            return hwnd;
        };
        Settings settings;
        int preference{};
        const bool win11 = SUCCEEDED(DwmGetWindowAttribute(sample, 33, &preference, sizeof(preference)));
        CHECK(radiusOf(sample, settings) > 0.0F);
        HWND plain = popup(0);
        CHECK(radiusOf(plain, settings) > 0.0F);
        SetWindowRgn(plain, CreateRectRgn(0, 0, 400, 300), TRUE);
        CHECK((radiusOf(plain, settings) == 0.0F) == win11);
        settings.border.corners = BorderCorners::Auto;
        CHECK(radiusOf(plain, settings) == 0.0F);
        settings.border.corners = BorderCorners::Custom;
        settings.border.followSquareWindows = false;
        CHECK(radiusOf(plain, settings) > 0.0F);
        settings.border.followSquareWindows = true;
        SetWindowRgn(plain, CreateRoundRectRgn(0, 0, 401, 301, 24, 24), TRUE);
        CHECK(radiusOf(plain, settings) > 0.0F);
        SetWindowRgn(plain, nullptr, TRUE);
        CHECK(radiusOf(plain, settings) > 0.0F);
        const int square = 1;
        if (win11 && SUCCEEDED(DwmSetWindowAttribute(plain, 33, &square, sizeof(square)))) {
            CHECK(radiusOf(plain, settings) == 0.0F);
            const int automatic = 0;
            DwmSetWindowAttribute(plain, 33, &automatic, sizeof(automatic));
        }
        const DWMNCRENDERINGPOLICY off = DWMNCRP_DISABLED;
        DwmSetWindowAttribute(plain, DWMWA_NCRENDERING_POLICY, &off, sizeof(off));
        CHECK((radiusOf(plain, settings) == 0.0F) == win11);
        // 自绘的分层窗口形状由它自己画，有矩形区域也不能当直角。
        HWND layered = popup(WS_EX_LAYERED);
        SetWindowRgn(layered, CreateRectRgn(0, 0, 400, 300), TRUE);
        CHECK(radiusOf(layered, settings) > 0.0F);
        DestroyWindow(plain);
        DestroyWindow(layered);
    }
    // 自绘阴影：量得到、尺寸变了重量、没有阴影就不收。
    {
        const auto previous = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        HWND shadowed = ShadowWindow(600, 400, {32, 28, 32, 36});
        CHECK(ShadowBecomes(shadowed, {32, 28, 32, 36}));
        ShadowWindow(700, 500, {20, 16, 20, 24}, shadowed);
        CHECK(ShadowBecomes(shadowed, {20, 16, 20, 24}));
        ShadowWindow(720, 520, {0, 0, 0, 0}, shadowed);
        CHECK(ShadowBecomes(shadowed, {0, 0, 0, 0}));
        // 普通窗口和只调整体透明度的分层窗口一律不碰。
        RECT frame{}, same{};
        GetWindowRect(sample, &frame);
        same = frame;
        ApplyMeasuredShadow(sample, same);
        CHECK(EqualRect(&frame, &same));
        DestroyWindow(shadowed);
        SetThreadDpiAwarenessContext(previous);
    }
    std::printf("DWM hr=%ld nc=%d->%d, overlay count after stop=%d\n", before, ncBefore, ncAfter, OverlayCount());
    DestroyWindow(sample);
    return 0;
}
