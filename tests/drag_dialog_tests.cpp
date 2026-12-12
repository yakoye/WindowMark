// 复用真实设置窗，模拟显示器工作区和 DPI。始终隐藏，不抢焦点。
#include <windows.h>
#include <shellscalingapi.h>
#include <cstdio>

static UINT simulatedDpi = 96;
static int workHeight{};
static int failures{};
static bool saving{};
static BOOL Inspect(HWND, int);
static BOOL NoFocus(HWND) { return TRUE; }
static BOOL Work(HMONITOR, MONITORINFO* info) {
    info->rcWork = {0, 0, 1280, workHeight};
    return TRUE;
}
static HRESULT Dpi(HMONITOR, MONITOR_DPI_TYPE, UINT* x, UINT* y) {
    *x = *y = simulatedDpi;
    return S_OK;
}
#define ShowWindow Inspect
#define SetForegroundWindow NoFocus
#define GetMonitorInfoW Work
#define GetDpiForMonitor Dpi
#include "WinDragSettingsDialog.cpp"
#undef GetDpiForMonitor
#undef GetMonitorInfoW
#undef SetForegroundWindow
#undef ShowWindow

#define VERIFY(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "%d: %s\n", __LINE__, #expr); ++failures; } } while (false)

using namespace windowmark::win;

static void CheckBounds(HWND h) {
    RECT dialog{};
    VERIFY(GetWindowRect(h, &dialog));
    VERIFY(dialog.top >= 0 && dialog.bottom <= workHeight);
    VERIFY(dialog.left >= 0 && dialog.right <= 1280);
    for (const int id : {kOkId, kCancelId, kSensitivityId}) {
        RECT r{};
        VERIFY(GetWindowRect(GetDlgItem(h, id), &r));
        VERIFY(r.top >= 0 && r.bottom <= workHeight && r.bottom > r.top);
        VERIFY(r.left >= 0 && r.right <= 1280 && r.right > r.left);
    }
}

static BOOL Inspect(HWND h, int) {
    const auto click = [h](int id) { SendDlgItemMessageW(h, id, BM_CLICK, 0, 0); };
    const auto enabled = [h](int id) { return IsWindowEnabled(GetDlgItem(h, id)); };
    CheckBounds(h);
    if (saving) {
        VERIFY(enabled(kDelayId) && !enabled(kSensitivityId));
        VERIFY(GetDlgItemInt(h, kSensitivityId, nullptr, FALSE) == 150);
        click(kPushId);
        VERIFY(!enabled(kDelayId) && enabled(kSensitivityId));
        click(kEdgeRevealId);
        VERIFY(!enabled(kVerticalId) && !enabled(kPushId) && !enabled(kSensitivityId));
        click(kEdgeRevealId);
        click(kHorizontalId);
        SetDlgItemInt(h, kSensitivityId, 175, FALSE);
        simulatedDpi = 168;
        workHeight = 636;
        RECT suggested{0, 0, 1280, 720};
        SendMessageW(h, WM_DPICHANGED, MAKEWPARAM(168, 168), reinterpret_cast<LPARAM>(&suggested));
        CheckBounds(h);
    } else {
        click(kDwellId);
        SetDlgItemInt(h, kDelayId, 800, FALSE);
    }
    PostMessageW(h, WM_COMMAND, saving ? kOkId : kCancelId, 0);
    return TRUE;
}

int main() {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    for (const UINT scale : {96U, 120U, 144U, 168U, 192U}) {
        simulatedDpi = scale;
        workHeight = 720 - static_cast<int>(scale / 2);
        windowmark::EdgeSettings opts;
        std::string keys;
        saving = true;
        VERIFY(WinDragSettingsDialog::ShowModal(nullptr, keys, opts));
        VERIFY(opts.enabled && !opts.horizontal && opts.vertical && keys.empty());
        VERIFY(opts.mode == windowmark::EdgeMode::Push && opts.sensitivity == 175);
        saving = false;
        VERIFY(!WinDragSettingsDialog::ShowModal(nullptr, keys, opts));
        VERIFY(opts.mode == windowmark::EdgeMode::Push && opts.dwellMs == 250);
    }
    return failures ? 1 : 0;
}
