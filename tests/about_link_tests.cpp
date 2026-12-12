#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <cstdio>
#include <string>

#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

// 使用真实 SysLink 解析链接，截获浏览器启动请求，不打开用户浏览器。
static std::wstring destination;
static int requests{};
static HINSTANCE RecordOpen(HWND, LPCWSTR verb, LPCWSTR url, LPCWSTR, LPCWSTR, int) {
    ++requests;
    if (std::wstring(verb) == L"open") destination = url;
    return reinterpret_cast<HINSTANCE>(static_cast<INT_PTR>(33));
}
#define ShellExecuteW RecordOpen
#include "WinAboutLink.h"
#undef ShellExecuteW

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "%d: %s\n", __LINE__, #x); return 1; } } while (false)
int main() {
    using namespace windowmark::win;
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_LINK_CLASS};
    CHECK(InitCommonControlsEx(&controls));
    const auto markup = ProjectLinkMarkup();
    HWND link = CreateWindowExW(0, WC_LINK, markup.c_str(), WS_CHILD, 0, 0, 360, 40,
                                HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(link);
    LITEM item{};
    item.mask = LIF_ITEMINDEX | LIF_URL;
    CHECK(SendMessageW(link, LM_GETITEM, 0, reinterpret_cast<LPARAM>(&item)));
    OpenProjectLink(nullptr, nullptr);
    OpenProjectLink(nullptr, L"https://example.org/");
    CHECK(requests == 0);
    OpenProjectLink(nullptr, item.szUrl);
    CHECK(requests == 1 && destination == L"https://github.com/yakoye/WindowMark");
    DestroyWindow(link);
    return 0;
}
