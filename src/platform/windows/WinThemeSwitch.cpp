#include "WinThemeSwitch.h"

#include "PinDiag.h"

#include <tlhelp32.h>

#include <chrono>
#include <fstream>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace windowmark::win {
namespace {

constexpr const wchar_t* kAppsValue = L"AppsUseLightTheme";
constexpr const wchar_t* kSystemValue = L"SystemUsesLightTheme";

bool ReadValue(const std::wstring& key, const wchar_t* name) {
    DWORD value = 1, size = sizeof(value);
    RegGetValueW(HKEY_CURRENT_USER, key.c_str(), name, RRF_RT_REG_DWORD, nullptr, &value, &size);
    return value != 0;   // 没有这个值时 Windows 按浅色处理
}

bool WriteValue(const std::wstring& key, const wchar_t* name, bool light) {
    const DWORD value = light ? 1 : 0;
    return RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), name, REG_DWORD, &value, sizeof(value)) ==
           ERROR_SUCCESS;
}

bool HighContrast() {
    HIGHCONTRASTW info{};
    info.cbSize = sizeof(info);
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(info), &info, 0) &&
           (info.dwFlags & HCF_HIGHCONTRASTON) != 0;
}

// 返回 false = 窗口这会儿没反应，消息没送到，得再发一次。权限更高的窗口发不进去，不算。
bool Notify(HWND hwnd) {
    DWORD_PTR ignored = 0;
    SetLastError(ERROR_SUCCESS);
    if (SendMessageTimeoutW(hwnd, WM_SETTINGCHANGE, 0, reinterpret_cast<LPARAM>(L"ImmersiveColorSet"),
                            SMTO_ABORTIFHUNG, 2000, &ignored) &&
        SendMessageTimeoutW(hwnd, WM_THEMECHANGED, 0, 0, SMTO_ABORTIFHUNG, 2000, &ignored)) return true;
    return GetLastError() == ERROR_ACCESS_DENIED || !IsWindow(hwnd);
}

// 通知所有顶层窗口重新读主题。
//
// 不用 HWND_BROADCAST：它一个窗口一个窗口地等。资源管理器每个窗口要处理半秒上下，实测开着
// 十几个时，最后一个要等 8 秒多，这段时间屏幕上半黑半白。窗口按所属线程分组，组和组之间
// 互不相干，几个线程一起发；看得见的先发。返回没送到的窗口。
std::vector<HWND> Announce() {
    std::vector<std::vector<HWND>> groups;
    for (const bool visible : {true, false}) {
        std::unordered_map<DWORD, std::size_t> byThread;
        int guard = 0;
        // EnumWindows 不列出开始菜单这类系统窗口，FindWindowEx 列得出。
        for (HWND hwnd = nullptr; (hwnd = FindWindowExW(nullptr, hwnd, nullptr, nullptr)) && ++guard < 20000;) {
            if ((IsWindowVisible(hwnd) != FALSE) != visible) continue;
            const DWORD thread = GetWindowThreadProcessId(hwnd, nullptr);
            const auto [it, added] = byThread.try_emplace(thread, groups.size());
            if (added) groups.emplace_back();
            groups[it->second].push_back(hwnd);
        }
    }
    std::atomic<std::size_t> next{0};
    std::mutex mutex;
    std::vector<HWND> missed;
    std::vector<std::thread> workers;
    for (int i = 0; i < 12; ++i) {
        workers.emplace_back([&] {
            for (std::size_t mine; (mine = next++) < groups.size();)
                for (const HWND hwnd : groups[mine]) {
                    if (Notify(hwnd)) continue;
                    const std::lock_guard lock(mutex);
                    missed.push_back(hwnd);
                }
        });
    }
    for (auto& one : workers) one.join();
    return missed;
}

} // namespace

WinThemeSwitch::WinThemeSwitch(std::filesystem::path dataDirectory, std::wstring key,
                               std::function<Now()> clock, bool announce)
    : progress_(std::move(dataDirectory) / L"theme-switch.state"), key_(std::move(key)),
      clock_(std::move(clock)), announce_(announce),
      generation_(std::make_shared<std::atomic<unsigned>>(0)) {}

WinThemeSwitch::~WinThemeSwitch() { ++*generation_; }

WinThemeSwitch::Now WinThemeSwitch::SystemNow() {
    SYSTEMTIME local{};
    GetLocalTime(&local);
    DYNAMIC_TIME_ZONE_INFORMATION zone{};
    const DWORD kind = GetDynamicTimeZoneInformation(&zone);
    Now now;
    now.minute = DayNumber(local.wYear, local.wMonth, local.wDay) * 1440 + local.wHour * 60 + local.wMinute;
    now.utcOffsetMinutes = -(zone.Bias + (kind == TIME_ZONE_ID_DAYLIGHT ? zone.DaylightBias
                                          : kind == TIME_ZONE_ID_STANDARD ? zone.StandardBias : 0));
    for (const wchar_t* c = zone.TimeZoneKeyName; *c; ++c) now.zone.push_back(static_cast<char>(*c));
    return now;
}

WinThemeSwitch::State WinThemeSwitch::Read() const {
    return {ReadValue(key_, kAppsValue), ReadValue(key_, kSystemValue)};
}

bool WinThemeSwitch::LightNow() const {
    const State state = Read();
    return settings_.apps ? state.apps : state.system;
}

void WinThemeSwitch::Configure(const ThemeSettings& settings, bool applyNow) {
    settings_ = settings;
    handled_.reset();
    if (!applyNow) {
        std::ifstream input(progress_);
        long long id{};
        if (input >> id) handled_ = id;
    }
    Tick();
}

void WinThemeSwitch::Remember(long long id) {
    handled_ = id;
    std::ofstream(progress_, std::ios::trunc) << id << '\n';
}

void WinThemeSwitch::Tick() {
    if (!settings_.enabled || settings_.mode == ThemeMode::Manual) return;
    const Now now = clock_();
    const auto plan = PlanTheme(settings_, now.minute,
                                ThemeLocation(settings_, now.zone, now.utcOffsetMinutes),
                                now.utcOffsetMinutes);
    if (!plan.current || handled_ == plan.current->id) return;
    if (!Set(plan.current->light)) return;
    PinDiag(L"明暗主题：按时切到%s", plan.current->light ? L"浅色" : L"深色");
    Remember(plan.current->id);
}

bool WinThemeSwitch::Toggle() { return Set(!LightNow()); }

bool WinThemeSwitch::Set(bool light) {
    // 高对比度有自己的一套颜色，这时改主题会把它搅乱。
    if (HighContrast()) return false;
    const State before = Read();
    const bool apps = settings_.apps && before.apps != light;
    const bool system = settings_.system && before.system != light;
    if (!apps && !system) return true;
    // 两个值都写完才通知。写一个通知一次的话，窗口会在两次通知之间按「一半新一半旧」刷新。
    if ((apps && !WriteValue(key_, kAppsValue, light)) ||
        (system && !WriteValue(key_, kSystemValue, light))) return false;
    if (!announce_) return true;
    // 广播要等每个窗口处理完，不能占着界面线程；这个线程只碰自己手里的计数，程序先退出也不要紧。
    std::thread([generation = generation_, mine = ++*generation_] {
        auto missed = Announce();
        // 切换那一刻正好卡住的窗口收不到通知，之后会一直半黑半白，所以隔一会儿补发几次。
        // 又切了一次的话，由新的那轮接手。
        for (const int seconds : {2, 5, 15, 60}) {
            if (missed.empty()) return;
            std::this_thread::sleep_for(std::chrono::seconds(seconds));
            if (*generation != mine) return;
            std::erase_if(missed, Notify);
        }
    }).detach();
    return true;
}

std::wstring WinThemeSwitch::DescribeNext(const ThemeSettings& settings, const Now& now) {
    if (settings.mode == ThemeMode::Manual) return L"只手动切换";
    const auto plan = PlanTheme(settings, now.minute,
                                ThemeLocation(settings, now.zone, now.utcOffsetMinutes),
                                now.utcOffsetMinutes);
    if (!plan.next) return plan.current && plan.current->light ? L"极昼，一直浅色" : L"极夜，一直深色";
    const auto dayOf = [](long long minute) { return minute >= 0 ? minute / 1440 : (minute - 1439) / 1440; };
    const long long days = dayOf(plan.next->minute) - dayOf(now.minute);
    const std::string clock = FormatClock(static_cast<int>(((plan.next->minute % 1440) + 1440) % 1440));
    return (days == 0 ? L"今天 " : days == 1 ? L"明天 " : L"后天 ") +
           std::wstring(clock.begin(), clock.end()) + (plan.next->light ? L" 变浅色" : L" 变深色");
}

std::wstring WinThemeSwitch::NextText() const { return DescribeNext(settings_, clock_()); }

bool WinThemeSwitch::PowerToysAlsoSwitching() {
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    bool found = false;
    for (BOOL ok = Process32FirstW(snapshot, &entry); ok && !found; ok = Process32NextW(snapshot, &entry))
        found = _wcsicmp(entry.szExeFile, L"PowerToys.LightSwitchService.exe") == 0;
    CloseHandle(snapshot);
    return found;
}

} // namespace windowmark::win
