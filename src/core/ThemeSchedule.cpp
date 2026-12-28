#include "windowmark/core/ThemeSchedule.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <vector>

namespace windowmark {
namespace {

constexpr long long kDayMinutes = 24 * 60;

double Radians(double degrees) { return degrees * std::numbers::pi / 180.0; }
double Degrees(double radians) { return radians * 180.0 / std::numbers::pi; }

} // namespace

const ThemeCity* FindThemeCity(std::string_view key) {
    for (const auto& one : kThemeCities) if (key == one.key) return &one;
    return nullptr;
}

const ThemeCity* ThemeCityForZone(std::string_view zone) {
    if (zone.empty()) return nullptr;
    for (const auto& one : kThemeCities) if (zone == one.zone) return &one;
    return nullptr;
}

GeoPoint ThemeLocation(const ThemeSettings& settings, std::string_view zone, int utcOffsetMinutes) {
    if (settings.city == "custom") return {settings.latitude, settings.longitude};
    if (const auto* city = FindThemeCity(settings.city)) return city->where;
    if (const auto* city = ThemeCityForZone(zone)) return city->where;
    // 时差每 4 分钟对应 1 度经度。纬度没法从时区看出来，取人口最多的北纬中段。
    return {35.0, std::clamp(utcOffsetMinutes / 4.0, -180.0, 180.0)};
}

long long DayNumber(int year, unsigned month, unsigned day) {
    // Howard Hinnant 的 days_from_civil。
    year -= month <= 2;
    const long long era = (year >= 0 ? year : year - 399) / 400;
    const auto yoe = static_cast<unsigned>(year - era * 400);
    const unsigned doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<long long>(doe) - 719468;
}

SunTimes SunTimesFor(long long day, GeoPoint where, int utcOffsetMinutes) {
    // NOAA 的公式，取当地正午那一刻的太阳位置。
    const double noonUtc = static_cast<double>(day) + 0.5 - where.longitude / 360.0;
    const double century = (noonUtc + 2440587.5 - 2451545.0) / 36525.0;
    const double meanLongitude = std::fmod(280.46646 + century * (36000.76983 + century * 0.0003032), 360.0);
    const double anomaly = Radians(357.52911 + century * (35999.05029 - 0.0001537 * century));
    const double eccentricity = 0.016708634 - century * (0.000042037 + 0.0000001267 * century);
    const double center = std::sin(anomaly) * (1.914602 - century * (0.004817 + 0.000014 * century)) +
                          std::sin(2 * anomaly) * (0.019993 - 0.000101 * century) +
                          std::sin(3 * anomaly) * 0.000289;
    const double omega = Radians(125.04 - 1934.136 * century);
    const double apparent = Radians(meanLongitude + center - 0.00569 - 0.00478 * std::sin(omega));
    const double obliquity = Radians(23.0 + (26.0 + 21.448 / 60.0) / 60.0 - 0.0130042 * century +
                                     0.00256 * std::cos(omega));
    const double declination = std::asin(std::sin(obliquity) * std::sin(apparent));
    const double y = std::pow(std::tan(obliquity / 2), 2);
    const double l = Radians(meanLongitude);
    const double equation = 4 * Degrees(y * std::sin(2 * l) - 2 * eccentricity * std::sin(anomaly) +
                                        4 * eccentricity * y * std::sin(anomaly) * std::cos(2 * l) -
                                        0.5 * y * y * std::sin(4 * l) -
                                        1.25 * eccentricity * eccentricity * std::sin(2 * anomaly));
    const double latitude = Radians(std::clamp(where.latitude, -89.8, 89.8));
    const double cosine = std::cos(Radians(90.833)) / (std::cos(latitude) * std::cos(declination)) -
                          std::tan(latitude) * std::tan(declination);
    SunTimes out;
    if (cosine < -1.0) { out.kind = SunDay::AlwaysUp; return out; }
    if (cosine > 1.0) { out.kind = SunDay::AlwaysDown; return out; }
    const double half = Degrees(std::acos(cosine)) * 4;
    const double noon = static_cast<double>(day * kDayMinutes) + 720 - 4 * where.longitude - equation +
                        utcOffsetMinutes;
    out.sunrise = std::llround(noon - half);
    out.sunset = std::llround(noon + half);
    return out;
}

ThemePlan PlanTheme(const ThemeSettings& settings, long long nowMinute, GeoPoint where,
                    int utcOffsetMinutes) {
    ThemePlan plan;
    if (settings.mode == ThemeMode::Manual) return plan;
    const long long today = nowMinute >= 0 ? nowMinute / kDayMinutes
                                           : (nowMinute - kDayMinutes + 1) / kDayMinutes;
    std::vector<ThemeSwitchPoint> points;
    const auto add = [&](long long day, long long minute, bool light) {
        points.push_back({minute, light, day * 2 + (light ? 1 : 0)});
    };
    // 城市和本机不在同一个时区时，日出日落会挪到前后一天，所以两头各多算两天。
    for (long long day = today - 2; day <= today + 2; ++day) {
        if (settings.mode == ThemeMode::Fixed) {
            add(day, day * kDayMinutes + settings.lightMinute, true);
            add(day, day * kDayMinutes + settings.darkMinute, false);
            continue;
        }
        const SunTimes sun = SunTimesFor(day, where, utcOffsetMinutes);
        if (sun.kind == SunDay::Normal) {
            add(day, sun.sunrise + settings.sunriseOffset, true);
            add(day, sun.sunset + settings.sunsetOffset, false);
        } else {
            add(day, day * kDayMinutes, sun.kind == SunDay::AlwaysUp);   // 极昼一直浅色，极夜一直深色
        }
    }
    std::stable_sort(points.begin(), points.end(),
                     [](const auto& a, const auto& b) { return a.minute < b.minute; });
    for (const auto& point : points) {
        if (point.minute <= nowMinute) {
            plan.current = point;
        } else if (!plan.current || point.light != plan.current->light) {
            plan.next = point;
            break;
        }
    }
    return plan;
}

std::optional<int> ParseClock(std::string_view text) {
    while (!text.empty() && text.front() == ' ') text.remove_prefix(1);
    while (!text.empty() && text.back() == ' ') text.remove_suffix(1);
    const auto colon = text.find(':');
    if (colon == std::string_view::npos || colon == 0 || colon > 2 || text.size() - colon != 3) return {};
    int parts[2]{};
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (i == colon) continue;
        if (text[i] < '0' || text[i] > '9') return {};
        int& part = parts[i > colon ? 1 : 0];
        part = part * 10 + (text[i] - '0');
    }
    if (parts[0] > 23 || parts[1] > 59) return {};
    return parts[0] * 60 + parts[1];
}

std::string FormatClock(int minuteOfDay) {
    minuteOfDay = ((minuteOfDay % 1440) + 1440) % 1440;
    const int hour = minuteOfDay / 60, minute = minuteOfDay % 60;
    return {static_cast<char>('0' + hour / 10), static_cast<char>('0' + hour % 10), ':',
            static_cast<char>('0' + minute / 10), static_cast<char>('0' + minute % 10)};
}

} // namespace windowmark
