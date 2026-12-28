#pragma once

#include "windowmark/core/ThemeSchedule.h"

#include <windows.h>

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace windowmark::win {

// 明暗主题切换：改 Windows 个性化里「应用模式」「Windows 模式」那两个值，再通知所有窗口。
// 不依赖 PowerToys，Windows 10 和 11 用的是同一对值。
//
// 到点只切一次。用户中途手动切了，就一直保持到下一次到点，不会过几秒又被改回去；已经切过
// 哪一次记在数据目录里，重启程序也不会把手动切的结果冲掉。
class WinThemeSwitch {
public:
    struct Now {
        long long minute{};      // 本地绝对分钟，见 ThemeSchedule.h
        int utcOffsetMinutes{};
        std::string zone;        // Windows 时区名
    };
    struct State {
        bool apps{true};
        bool system{true};       // true = 浅色
    };
    static constexpr const wchar_t* kPersonalizeKey =
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";

    // 后三个参数只给测试用：换一个注册表位置、换一个时钟、不发广播。
    explicit WinThemeSwitch(std::filesystem::path dataDirectory, std::wstring key = kPersonalizeKey,
                            std::function<Now()> clock = SystemNow, bool announce = true);
    ~WinThemeSwitch();
    WinThemeSwitch(const WinThemeSwitch&) = delete;
    WinThemeSwitch& operator=(const WinThemeSwitch&) = delete;

    // applyNow：用户刚改了设置，马上切到该有的样子。启动时传 false，沿用上次记下的进度。
    void Configure(const ThemeSettings& settings, bool applyNow);
    // 几秒调一次。到点了就切；切换失败下次再试。
    void Tick();
    // 手动切到另一种颜色。返回 false = 系统设置写不进去，或正开着高对比度。
    bool Toggle();

    [[nodiscard]] State Read() const;
    [[nodiscard]] bool LightNow() const;
    // 「今天 16:57 变深色」，菜单和设置窗口用。
    [[nodiscard]] std::wstring NextText() const;
    [[nodiscard]] static std::wstring DescribeNext(const ThemeSettings& settings, const Now& now);
    [[nodiscard]] static Now SystemNow();
    // PowerToys 的 Light Switch 是不是也在按时切换。
    [[nodiscard]] static bool PowerToysAlsoSwitching();

private:
    bool Set(bool light);
    void Remember(long long id);

    std::filesystem::path progress_;
    std::wstring key_;
    std::function<Now()> clock_;
    bool announce_{};
    ThemeSettings settings_;
    std::optional<long long> handled_;
    std::shared_ptr<std::atomic<unsigned>> generation_;
};

bool ShowThemeSettings(HWND owner, ThemeSettings& settings);

} // namespace windowmark::win
