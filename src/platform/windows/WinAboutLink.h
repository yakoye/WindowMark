#pragma once

#include <windows.h>
#include <shellapi.h>
#include <string>
#include <string_view>

namespace windowmark::win {

inline constexpr wchar_t kProjectUrl[] = L"https://github.com/yakoye/WindowMark";

inline std::wstring ProjectLinkMarkup() {
    return std::wstring(L"<a href=\"") + kProjectUrl + L"\">GitHub 项目主页</a>";
}

// TaskDialog 传入链接的 href。只打开本程序内置的项目地址。
inline void OpenProjectLink(HWND owner, const wchar_t* href) {
    if (!href || std::wstring_view(href) != kProjectUrl) return;
    if (reinterpret_cast<INT_PTR>(ShellExecuteW(owner, L"open", kProjectUrl, nullptr, nullptr,
                                                SW_SHOWNORMAL)) <= 32) {
        MessageBoxW(owner, kProjectUrl, L"无法打开浏览器，项目地址如下", MB_OK | MB_ICONINFORMATION);
    }
}

} // namespace windowmark::win
