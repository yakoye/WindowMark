#include "WinUtil.h"

#include <cstdio>

#define CHECK(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "%d: %s\n", __LINE__, #condition); return 1; } } while (false)

int main() {
    using namespace windowmark::win;
    // 只在屏幕外创建自有窗口，不切前台，不发送键鼠输入。
    const auto make = [](const wchar_t* cls, HWND owner, DWORD style, DWORD ex) {
        HWND hwnd = CreateWindowExW(ex, cls, L"", WS_POPUP | style, -30000, -30000,
                                    1120, 1219, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (hwnd) ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        return hwnd;
    };
    const HWND mainWindow = make(L"STATIC", nullptr, WS_CAPTION, 0);
    CHECK(mainWindow && IsEligibleDragWindow(mainWindow));
    const HWND dialog = make(L"#32770", mainWindow, WS_CAPTION | WS_SYSMENU, WS_EX_DLGMODALFRAME);
    EnableWindow(mainWindow, FALSE);
    CHECK(dialog && IsEligibleDragWindow(dialog));
    CHECK(!IsEligibleDragWindow(mainWindow));
    CHECK(!IsEligibleTopLevelWindow(dialog));
    const HWND popup = make(L"STATIC", mainWindow, 0, 0);
    CHECK(popup && !IsEligibleDragWindow(popup));
    const HWND tool = make(L"STATIC", mainWindow, WS_CAPTION, WS_EX_TOOLWINDOW);
    CHECK(tool && !IsEligibleDragWindow(tool));
    ShowWindow(dialog, SW_HIDE);
    CHECK(!IsEligibleDragWindow(dialog));
    DestroyWindow(mainWindow);
    return 0;
}
