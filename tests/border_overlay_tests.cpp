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
    std::printf("DWM hr=%ld nc=%d->%d, overlay count after stop=%d\n", before, ncBefore, ncAfter, OverlayCount());
    DestroyWindow(sample);
    return 0;
}
