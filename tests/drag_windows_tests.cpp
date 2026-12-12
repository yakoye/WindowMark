#include "WinUtil.h"
#include "WinDragBackend.h"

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

    // 7.100 的实际配置：清空手动触发键后，调整灵敏度不能关闭自动移窗。
    // 只检查本进程的原始输入注册，不操作桌面鼠标。
    const HWND receiver = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0,
                                          HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(receiver);
    const auto registered = [&]() {
        UINT count = 0;
        if (GetRegisteredRawInputDevices(nullptr, &count, sizeof(RAWINPUTDEVICE)) != 0 ||
            count == 0) return false;
        std::vector<RAWINPUTDEVICE> list(count);
        if (GetRegisteredRawInputDevices(list.data(), &count, sizeof(RAWINPUTDEVICE)) == UINT(-1))
            return false;
        for (const auto& entry : list) {
            if (entry.usUsagePage == 1 && entry.usUsage == 2 && entry.hwndTarget == receiver &&
                (entry.dwFlags & RIDEV_INPUTSINK)) return true;
        }
        return false;
    };
    WinDragBackend backend;
    windowmark::DragSettings drag;
    drag.enabled = true;
    drag.modifiers.clear();
    drag.edge.mode = windowmark::EdgeMode::Push;
    CHECK(backend.Apply(drag, receiver));
    CHECK(registered());
    drag.edge.sensitivity = 175;
    CHECK(backend.Apply(drag, receiver) && registered());
    drag.edge.mode = windowmark::EdgeMode::Dwell;
    CHECK(backend.Apply(drag, receiver) && !registered());
    drag.edge.mode = windowmark::EdgeMode::Push;
    CHECK(backend.Apply(drag, receiver) && registered());
    drag.edge.enabled = false;
    CHECK(backend.Apply(drag, receiver) && !registered());
    drag.edge.enabled = true;
    CHECK(backend.Apply(drag, receiver) && registered());
    drag.enabled = false;
    CHECK(backend.Apply(drag, receiver) && !registered());
    DestroyWindow(receiver);
    return 0;
}
