#pragma once

#include "windowmark/core/Settings.h"

#include <array>
#include <optional>
#include <string>
#include <string_view>

namespace windowmark {

// 明暗主题的时间表：什么时候该是浅色、什么时候该是深色。只算时间，不碰系统。
//
// 时间一律用「本地绝对分钟」：从 1970-01-01 00:00（本地钟面）数起的分钟数。日出日落、
// 跨零点、另一个时区的城市都落在同一根数轴上，不用分别处理。

struct GeoPoint {
    double latitude{};
    double longitude{};
};

struct ThemeCity {
    const char* key;        // 写进配置文件的名字
    const wchar_t* label;   // 界面上显示
    GeoPoint where;
    const char* zone;       // 默认用在哪个 Windows 时区；空 = 只能手动选
};

inline constexpr std::array<ThemeCity, 45> kThemeCities{{
    {"beijing", L"北京", {39.90, 116.41}, "China Standard Time"},
    {"shanghai", L"上海", {31.23, 121.47}, ""},
    {"guangzhou", L"广州", {23.13, 113.26}, ""},
    {"shenzhen", L"深圳", {22.54, 114.06}, ""},
    {"hangzhou", L"杭州", {30.27, 120.16}, ""},
    {"nanjing", L"南京", {32.06, 118.80}, ""},
    {"suzhou", L"苏州", {31.30, 120.58}, ""},
    {"wuhan", L"武汉", {30.59, 114.31}, ""},
    {"chengdu", L"成都", {30.57, 104.07}, ""},
    {"chongqing", L"重庆", {29.56, 106.55}, ""},
    {"xian", L"西安", {34.34, 108.94}, ""},
    {"shenyang", L"沈阳", {41.80, 123.43}, ""},
    {"harbin", L"哈尔滨", {45.80, 126.53}, ""},
    {"kunming", L"昆明", {24.88, 102.83}, ""},
    {"urumqi", L"乌鲁木齐", {43.83, 87.62}, ""},
    {"lhasa", L"拉萨", {29.65, 91.14}, ""},
    {"hongkong", L"香港", {22.32, 114.17}, ""},
    {"taipei", L"台北", {25.03, 121.57}, "Taipei Standard Time"},
    {"tokyo", L"东京", {35.68, 139.69}, "Tokyo Standard Time"},
    {"osaka", L"大阪", {34.69, 135.50}, ""},
    {"nagoya", L"名古屋", {35.18, 136.91}, ""},
    {"fukuoka", L"福冈", {33.59, 130.40}, ""},
    {"sapporo", L"札幌", {43.06, 141.35}, ""},
    {"seoul", L"首尔", {37.57, 126.98}, "Korea Standard Time"},
    {"singapore", L"新加坡", {1.35, 103.82}, "Singapore Standard Time"},
    {"bangkok", L"曼谷", {13.76, 100.50}, "SE Asia Standard Time"},
    {"mumbai", L"孟买", {19.08, 72.88}, "India Standard Time"},
    {"dubai", L"迪拜", {25.20, 55.27}, "Arabian Standard Time"},
    {"moscow", L"莫斯科", {55.76, 37.62}, "Russian Standard Time"},
    {"cairo", L"开罗", {30.04, 31.24}, "Egypt Standard Time"},
    {"berlin", L"柏林", {52.52, 13.40}, "W. Europe Standard Time"},
    {"paris", L"巴黎", {48.86, 2.35}, "Romance Standard Time"},
    {"warsaw", L"华沙", {52.23, 21.01}, "Central European Standard Time"},
    {"london", L"伦敦", {51.51, -0.13}, "GMT Standard Time"},
    {"saopaulo", L"圣保罗", {-23.55, -46.63}, "E. South America Standard Time"},
    {"newyork", L"纽约", {40.71, -74.01}, "Eastern Standard Time"},
    {"toronto", L"多伦多", {43.65, -79.38}, ""},
    {"chicago", L"芝加哥", {41.88, -87.63}, "Central Standard Time"},
    {"denver", L"丹佛", {39.74, -104.99}, "Mountain Standard Time"},
    {"losangeles", L"洛杉矶", {34.05, -118.24}, "Pacific Standard Time"},
    {"vancouver", L"温哥华", {49.28, -123.12}, ""},
    {"honolulu", L"檀香山", {21.31, -157.86}, "Hawaiian Standard Time"},
    {"sydney", L"悉尼", {-33.87, 151.21}, "AUS Eastern Standard Time"},
    {"perth", L"珀斯", {-31.95, 115.86}, "W. Australia Standard Time"},
    {"auckland", L"奥克兰", {-36.85, 174.76}, "New Zealand Standard Time"},
}};

[[nodiscard]] const ThemeCity* FindThemeCity(std::string_view key);
// Windows 时区名 → 代表城市。表里没有的返回空。
[[nodiscard]] const ThemeCity* ThemeCityForZone(std::string_view zone);
// 设置里的地点落到哪个坐标。zone 不在表里时，按当前时差推一个大概的经度。
[[nodiscard]] GeoPoint ThemeLocation(const ThemeSettings& settings, std::string_view zone,
                                     int utcOffsetMinutes);

[[nodiscard]] long long DayNumber(int year, unsigned month, unsigned day);

enum class SunDay { Normal, AlwaysUp, AlwaysDown };
struct SunTimes {
    SunDay kind{SunDay::Normal};
    long long sunrise{};   // 本地绝对分钟，kind == Normal 时有效
    long long sunset{};
};
// 某一天（本地日期）的日出日落，按太阳上缘碰到地平线算，误差一两分钟。
[[nodiscard]] SunTimes SunTimesFor(long long day, GeoPoint where, int utcOffsetMinutes);

struct ThemeSwitchPoint {
    long long minute{};   // 本地绝对分钟
    bool light{};
    long long id{};       // 日期 * 2 + 是否浅色：同一次切换永远是同一个 id
};
struct ThemePlan {
    std::optional<ThemeSwitchPoint> current;   // 最近一次已经到点的切换
    std::optional<ThemeSwitchPoint> next;      // 下一次真正会变色的切换
};
[[nodiscard]] ThemePlan PlanTheme(const ThemeSettings& settings, long long nowMinute,
                                  GeoPoint where, int utcOffsetMinutes);

// 认 "7:05" 和 "07:05"，返回一天里的第几分钟；别的写法返回空。
[[nodiscard]] std::optional<int> ParseClock(std::string_view text);
[[nodiscard]] std::string FormatClock(int minuteOfDay);

} // namespace windowmark
