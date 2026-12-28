// 明暗主题：到点切一次、手动切换保持到下次到点、重启不重复切。
// 用自己的注册表位置和自己的时钟，不改本机主题，也不发广播。
#include "WinThemeSwitch.h"

#include <cstdlib>
#include <filesystem>
#include <iostream>

#define CHECK(x) do { if (!(x)) { std::cerr << "Failed line " << __LINE__ << ": " #x << '\n'; std::exit(1); } } while (false)

int main() {
    using namespace windowmark;
    using namespace windowmark::win;
    namespace fs = std::filesystem;
    const std::wstring key = L"Software\\WindowMarkThemeTest" + std::to_wstring(GetCurrentProcessId());
    const fs::path data = fs::temp_directory_path() / (L"windowmark-theme-" + std::to_wstring(GetCurrentProcessId()));
    fs::create_directories(data);
    const long long day = DayNumber(2026, 12, 28) * 1440;
    long long minute = day + 12 * 60;
    const auto clock = [&] { return WinThemeSwitch::Now{minute, 540, "Tokyo Standard Time"}; };
    const auto is = [](const WinThemeSwitch& one, bool apps, bool system) {
        const auto state = one.Read();
        return state.apps == apps && state.system == system;
    };
    ThemeSettings settings;
    settings.enabled = true;
    settings.mode = ThemeMode::Fixed;   // 07:00 浅，19:00 深
    {
        WinThemeSwitch theme(data, key, clock, false);
        CHECK(is(theme, true, true));   // 没有这两个值 = 浅色
        theme.Configure(settings, true);
        CHECK(is(theme, true, true) && theme.NextText() == L"今天 19:00 变深色");
        minute = day + 19 * 60 - 1; theme.Tick(); CHECK(is(theme, true, true));
        minute = day + 19 * 60; theme.Tick(); CHECK(is(theme, false, false));
        CHECK(theme.NextText() == L"明天 07:00 变浅色");
        CHECK(theme.Toggle() && is(theme, true, true));          // 手动切回浅色
        minute += 60; theme.Tick(); CHECK(is(theme, true, true)); // 不会被改回去
    }
    {
        WinThemeSwitch theme(data, key, clock, false);            // 重启程序
        theme.Configure(settings, false);
        CHECK(is(theme, true, true));
        minute = day + 1440 + 7 * 60; theme.Tick(); CHECK(is(theme, true, true));
        minute = day + 1440 + 19 * 60 + 3; theme.Tick(); CHECK(is(theme, false, false));
        // 关机、睡眠错过了几次切换，回来直接到该有的颜色。
        minute = day + 4 * 1440 + 9 * 60; theme.Tick(); CHECK(is(theme, true, true));
        minute = day + 4 * 1440 + 21 * 60;
        settings.enabled = false; theme.Configure(settings, true); CHECK(is(theme, true, true));
        settings.enabled = true; theme.Configure(settings, true); CHECK(is(theme, false, false));
        settings.mode = ThemeMode::Manual; theme.Configure(settings, true); CHECK(is(theme, false, false));
        CHECK(theme.NextText() == L"只手动切换");
        // 只管其中一样；两样不一致时手动切一下就对齐。
        settings.system = false; theme.Configure(settings, true);
        CHECK(theme.Toggle() && is(theme, true, false));
        settings.system = true; theme.Configure(settings, true);
        CHECK(theme.LightNow() && theme.Toggle() && is(theme, false, false));
        settings.apps = false; theme.Configure(settings, true);
        CHECK(!theme.LightNow() && theme.Toggle() && is(theme, false, true));
    }
    const auto now = WinThemeSwitch::SystemNow();
    CHECK(!now.zone.empty() && now.minute > day - 1440 * 3650 && std::abs(now.utcOffsetMinutes) <= 14 * 60);
    RegDeleteTreeW(HKEY_CURRENT_USER, key.c_str());
    fs::remove_all(data);
    std::cout << "WindowMark theme tests passed.\n";
    return 0;
}
