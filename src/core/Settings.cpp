#include "windowmark/core/Settings.h"

#include "windowmark/core/PointerTrail.h"
#include "windowmark/core/ThemeSchedule.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <unordered_map>

namespace windowmark {
namespace {

std::string Trim(std::string value) {
    const auto notSpace = [](unsigned char c) { return !std::isspace(c); };
    value.erase(value.begin(), std::find_if(value.begin(), value.end(), notSpace));
    value.erase(std::find_if(value.rbegin(), value.rend(), notSpace).base(), value.end());
    return value;
}

bool ParseBool(const std::string& value, bool fallback) {
    std::string lowered = value;
    std::transform(lowered.begin(), lowered.end(), lowered.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (lowered == "true" || lowered == "1" || lowered == "yes" || lowered == "on") {
        return true;
    }
    if (lowered == "false" || lowered == "0" || lowered == "no" || lowered == "off") {
        return false;
    }
    return fallback;
}

int ParseInt(const std::unordered_map<std::string, std::string>& values,
             const std::string& key,
             int fallback,
             int minValue,
             int maxValue) {
    const auto it = values.find(key);
    if (it == values.end()) {
        return fallback;
    }
    try {
        return std::clamp(std::stoi(it->second), minValue, maxValue);
    } catch (...) {
        return fallback;
    }
}

double ParseDouble(const std::unordered_map<std::string, std::string>& values,
                   const std::string& key, double fallback, double minValue, double maxValue) {
    const auto it = values.find(key);
    if (it == values.end()) return fallback;
    try {
        const double value = std::stod(it->second);
        return value >= minValue && value <= maxValue ? value : fallback;
    } catch (...) {
        return fallback;
    }
}

bool IsUnreserved(unsigned char c) {
    return std::isalnum(c) != 0 || c == '-' || c == '_' || c == '.' || c == '~';
}

std::string PercentEncode(const std::string& value) {
    std::ostringstream out;
    out << std::uppercase << std::hex;
    for (unsigned char c : value) {
        if (IsUnreserved(c)) {
            out << static_cast<char>(c);
        } else {
            out << '%' << std::setw(2) << std::setfill('0') << static_cast<int>(c);
        }
    }
    return out.str();
}

int HexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string PercentDecode(const std::string& value) {
    std::string out;
    out.reserve(value.size());
    for (std::size_t i = 0; i < value.size(); ++i) {
        if (value[i] == '%' && i + 2 < value.size()) {
            const int hi = HexDigit(value[i + 1]);
            const int lo = HexDigit(value[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        out.push_back(value[i]);
    }
    return out;
}

std::vector<std::string> ParseEncodedList(const std::string& value) {
    std::vector<std::string> result;
    std::size_t start = 0;
    while (start <= value.size()) {
        const std::size_t end = value.find('|', start);
        const std::string token = value.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (!token.empty()) result.push_back(PercentDecode(token));
        if (end == std::string::npos) break;
        start = end + 1;
    }
    std::sort(result.begin(), result.end());
    result.erase(std::unique(result.begin(), result.end()), result.end());
    return result;
}

std::string EncodeList(std::vector<std::string> values) {
    std::sort(values.begin(), values.end());
    values.erase(std::unique(values.begin(), values.end()), values.end());
    std::ostringstream out;
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i != 0) out << '|';
        out << PercentEncode(values[i]);
    }
    return out.str();
}

// Accepts the same hex forms tacky-borders does - #RGB, #RGBA, #RRGGBB, #RRGGBBAA, with
// or without the leading '#'. Returns 0xAARRGGBB; alpha defaults to opaque when omitted.
// Anything unparseable keeps the previous value rather than silently turning the border
// transparent or black.
unsigned ParseColor(const std::string& value, unsigned fallback) {
    std::string digits = Trim(value);
    if (!digits.empty() && digits.front() == '#') digits.erase(digits.begin());

    const auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };

    std::vector<int> n;
    n.reserve(digits.size());
    for (char c : digits) {
        const int v = nibble(c);
        if (v < 0) return fallback;
        n.push_back(v);
    }

    int r = 0, g = 0, b = 0, a = 255;
    switch (n.size()) {
    case 3:  // #RGB
        r = n[0] * 17; g = n[1] * 17; b = n[2] * 17;
        break;
    case 4:  // #RGBA
        r = n[0] * 17; g = n[1] * 17; b = n[2] * 17; a = n[3] * 17;
        break;
    case 6:  // #RRGGBB
        r = n[0] * 16 + n[1]; g = n[2] * 16 + n[3]; b = n[4] * 16 + n[5];
        break;
    case 8:  // #RRGGBBAA
        r = n[0] * 16 + n[1]; g = n[2] * 16 + n[3]; b = n[4] * 16 + n[5];
        a = n[6] * 16 + n[7];
        break;
    default:
        return fallback;
    }
    return (static_cast<unsigned>(a) << 24) | (static_cast<unsigned>(r) << 16) |
           (static_cast<unsigned>(g) << 8) | static_cast<unsigned>(b);
}

// Writes #RRGGBB when fully opaque, #RRGGBBAA otherwise, so the common case stays short.
std::string ColorToString(unsigned color) {
    std::ostringstream out;
    out << '#' << std::uppercase << std::hex << std::setfill('0');
    out << std::setw(6) << (color & 0xFFFFFFu);
    const unsigned alpha = (color >> 24) & 0xFFu;
    if (alpha != 0xFFu) out << std::setw(2) << alpha;
    return out.str();
}

} // namespace

std::string ToString(ThemeMode mode) {
    switch (mode) {
    case ThemeMode::Manual: return "manual";
    case ThemeMode::Fixed: return "fixed";
    case ThemeMode::Sun:
    default: return "sun";
    }
}

std::string ToString(BorderCorners corners) {
    switch (corners) {
    case BorderCorners::Square: return "square";
    case BorderCorners::Round: return "round";
    case BorderCorners::RoundSmall: return "round_small";
    case BorderCorners::Custom: return "custom";
    case BorderCorners::Auto:
    default: return "auto";
    }
}

BorderCorners BorderCornersFromString(const std::string& value) {
    std::string lowered = value;
    std::transform(lowered.begin(), lowered.end(), lowered.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (lowered == "square") return BorderCorners::Square;
    if (lowered == "round") return BorderCorners::Round;
    if (lowered == "round_small" || lowered == "roundsmall") return BorderCorners::RoundSmall;
    if (lowered == "custom") return BorderCorners::Custom;
    return BorderCorners::Auto;
}

std::string ToString(Placement placement) {
    switch (placement) {
    case Placement::Left: return "left";
    case Placement::Right: return "right";
    case Placement::Top: return "top";
    case Placement::Bottom: return "bottom";
    case Placement::Auto:
    default: return "auto";
    }
}

Placement PlacementFromString(const std::string& value) {
    std::string lowered = value;
    std::transform(lowered.begin(), lowered.end(), lowered.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (lowered == "left") return Placement::Left;
    if (lowered == "right") return Placement::Right;
    if (lowered == "top") return Placement::Top;
    if (lowered == "bottom") return Placement::Bottom;
    return Placement::Auto;
}

Settings Settings::LoadOrCreate(const std::filesystem::path& filePath) {
    Settings settings;
    if (!std::filesystem::exists(filePath)) {
        Save(filePath, settings);
        return settings;
    }

    std::ifstream input(filePath);
    if (!input) {
        return settings;
    }

    std::unordered_map<std::string, std::string> values;
    std::string line;
    while (std::getline(input, line)) {
        line = Trim(line);
        if (line.empty() || line.front() == '#') {
            continue;
        }
        const auto pos = line.find('=');
        if (pos == std::string::npos) {
            continue;
        }
        values[Trim(line.substr(0, pos))] = Trim(line.substr(pos + 1));
    }

    if (const auto it = values.find("placement"); it != values.end()) {
        settings.drawer.placement = PlacementFromString(it->second);
    }
    settings.drawer.collapsedExtent = ParseInt(values, "drawer.collapsed_extent", settings.drawer.collapsedExtent, 24, 160);
    settings.drawer.expandedExtent = ParseInt(values, "drawer.expanded_extent", settings.drawer.expandedExtent, settings.drawer.collapsedExtent, 480);
    settings.drawer.thickness = ParseInt(values, "drawer.thickness", settings.drawer.thickness, 20, 80);
    settings.drawer.gap = ParseInt(values, "drawer.gap", settings.drawer.gap, 0, 32);
    settings.drawer.cornerRadius = ParseInt(values, "drawer.corner_radius", settings.drawer.cornerRadius, 0, 32);
    settings.drawer.animationMs = ParseInt(values, "drawer.animation_ms", settings.drawer.animationMs, 0, 1000);
    settings.drawer.shortNameChars = ParseInt(values, "drawer.short_name_chars", settings.drawer.shortNameChars, 1, 16);
    settings.drawer.topOffset = ParseInt(values, "drawer.top_offset", settings.drawer.topOffset, 0, 800);
    settings.drawer.attachOverlap = ParseInt(values, "drawer.attach_overlap", settings.drawer.attachOverlap, 0, 24);
    settings.drawer.activeExtraExtent = ParseInt(values, "drawer.active_extra_extent", settings.drawer.activeExtraExtent, 0, 80);
    settings.drawer.bottomCollapsedExtent = ParseInt(values, "drawer.bottom_collapsed_extent", settings.drawer.bottomCollapsedExtent, 24, 240);
    settings.drawer.bottomExpandedExtent = ParseInt(values, "drawer.bottom_expanded_extent", settings.drawer.bottomExpandedExtent, settings.drawer.bottomCollapsedExtent, 480);
    settings.drawer.bottomCollapsedThickness = ParseInt(values, "drawer.bottom_collapsed_thickness", settings.drawer.bottomCollapsedThickness, 0, 80);
    settings.drawer.bottomActiveThickness = ParseInt(values, "drawer.bottom_active_thickness", settings.drawer.bottomActiveThickness, 0, 80);
    settings.drawer.transparency = ParseInt(values, "drawer.transparency", settings.drawer.transparency, 0, 90);
    settings.drawer.magnetMaxExtent = ParseInt(values, "drawer.magnet_max_extent", settings.drawer.magnetMaxExtent, 16, 320);
    settings.drawer.magnetMaxThickness = ParseInt(values, "drawer.magnet_max_thickness", settings.drawer.magnetMaxThickness, 16, 320);
    settings.drawer.bottomMagnetMaxExtent = ParseInt(values, "drawer.bottom_magnet_max_extent", settings.drawer.bottomMagnetMaxExtent, 16, 480);
    settings.drawer.bottomMagnetMaxThickness = ParseInt(values, "drawer.bottom_magnet_max_thickness", settings.drawer.bottomMagnetMaxThickness, 8, 240);
    settings.drawer.magnetRadius = ParseInt(values, "drawer.magnet_radius", settings.drawer.magnetRadius, 20, 800);
    settings.drawer.magnetGraceMs = ParseInt(values, "drawer.magnet_grace_ms", settings.drawer.magnetGraceMs, 0, 1000);
    if (const auto it = values.find("drawer.enabled"); it != values.end()) {
        settings.drawer.enabled = ParseBool(it->second, settings.drawer.enabled);
    }
    if (const auto it = values.find("drawer.active_window_only"); it != values.end()) {
        settings.drawer.activeWindowOnly = ParseBool(it->second, settings.drawer.activeWindowOnly);
    }

    if (const auto it = values.find("border.enabled"); it != values.end()) {
        settings.border.enabled = ParseBool(it->second, settings.border.enabled);
    }
    settings.border.width = ParseInt(values, "border.width", settings.border.width, 1, 20);
    settings.border.offset = ParseInt(values, "border.offset", settings.border.offset, -20, 20);
    settings.border.cornerRadius = ParseInt(values, "border.corner_radius", settings.border.cornerRadius, 0, 64);
    if (const auto it = values.find("border.follow_square_windows"); it != values.end()) {
        settings.border.followSquareWindows = ParseBool(it->second, settings.border.followSquareWindows);
    }
    settings.border.cornerWidthExtra = ParseInt(values, "border.corner_width_extra", settings.border.cornerWidthExtra, -8, 16);
    settings.border.cornerInset = ParseInt(values, "border.corner_inset", settings.border.cornerInset, -16, 16);
    if (const auto it = values.find("drawer.switch_hotkey"); it != values.end()) {
        settings.drawer.switchHotkey = Trim(it->second);
    }
    if (const auto it = values.find("border.corners"); it != values.end()) {
        settings.border.corners = BorderCornersFromString(it->second);
    }
    if (const auto it = values.find("border.active_color"); it != values.end()) {
        settings.border.activeColor = ParseColor(it->second, settings.border.activeColor);
    }
    if (const auto it = values.find("border.inactive_color"); it != values.end()) {
        settings.border.inactiveColor = ParseColor(it->second, settings.border.inactiveColor);
    }
    if (const auto it = values.find("pin.enabled"); it != values.end()) {
        settings.pin.enabled = ParseBool(it->second, settings.pin.enabled);
    }
    settings.pin.width = ParseInt(values, "pin.width", settings.pin.width, 1, 20);
    if (const auto it = values.find("pin.color"); it != values.end()) {
        // "accent" is a keyword, not a colour: it defers to whatever the system accent
        // is at the moment the highlight is drawn, so it follows a theme change.
        settings.pin.color = it->second == "accent"
                                 ? PinSettings::kAccentColor
                                 : ParseColor(it->second, settings.pin.color);
    }
    if (const auto it = values.find("pin.show_in_system_menu"); it != values.end()) {
        settings.pin.showInSystemMenu = ParseBool(it->second, settings.pin.showInSystemMenu);
    }
    if (const auto it = values.find("pin.hotkey"); it != values.end()) {
        settings.pin.hotkey = it->second;
    }

    if (const auto it = values.find("preview.enabled"); it != values.end()) {
        settings.preview.enabled = ParseBool(it->second, settings.preview.enabled);
    }
    settings.preview.delayMs = ParseInt(values, "preview.delay_ms", settings.preview.delayMs, 0, 5000);
    settings.preview.width = ParseInt(values, "preview.width", settings.preview.width, 160, 1600);
    settings.preview.height = ParseInt(values, "preview.height", settings.preview.height, 100, 1200);
    settings.preview.cornerRadius = ParseInt(values, "preview.corner_radius", settings.preview.cornerRadius, 0, 32);
    settings.preview.titleGap = ParseInt(values, "preview.title_gap", settings.preview.titleGap, 0, 64);
    settings.preview.thumbnailGap = ParseInt(values, "preview.thumbnail_gap", settings.preview.thumbnailGap, 0, 64);
    settings.preview.crossfadeMs = ParseInt(values, "preview.crossfade_ms", settings.preview.crossfadeMs, 0, 1000);
    settings.performance.geometryThrottleMs = ParseInt(values, "performance.geometry_throttle_ms", settings.performance.geometryThrottleMs, 8, 250);

    if (const auto it = values.find("selection.disabled_apps"); it != values.end()) {
        settings.selection.disabledAppKeys = ParseEncodedList(it->second);
    }
    if (const auto it = values.find("border.excluded_apps"); it != values.end()) {
        settings.border.excludedAppKeys = ParseEncodedList(it->second);
    }
    if (const auto it = values.find("mouse.wheel_enabled"); it != values.end())
        settings.mouse.wheelEnabled = ParseBool(it->second, false);
    if (const auto it = values.find("mouse.pointer_enabled"); it != values.end())
        settings.mouse.pointerEnabled = ParseBool(it->second, false);
    settings.mouse.pointerSpeed = ParseInt(values, "mouse.pointer_speed", 10, 1, 20);
    settings.mouse.wheelIntervalMs = ParseInt(values, "mouse.wheel_interval_ms", 50, 1, 1000);
    if (const auto it = values.find("mouse.trail_enabled"); it != values.end())
        settings.mouse.trail.enabled = ParseBool(it->second, false);
    if (const auto it = values.find("mouse.trail_arrow"); it != values.end())
        settings.mouse.trail.arrow = ParseBool(it->second, true);
    if (const auto it = values.find("mouse.trail_color");
        it != values.end() && IsTrailColor(it->second))
        settings.mouse.trail.color = it->second;
    if (const auto it = values.find("mouse.trail_arrow_shape"); it != values.end())
        settings.mouse.trail.arrowShape = ToString(ParseArrowShape(it->second));
    settings.mouse.trail.arrowPercent = ParseInt(values, "mouse.trail_arrow_size", 50, 25, 150);
    auto& theme = settings.theme;
    if (const auto it = values.find("theme.enabled"); it != values.end())
        theme.enabled = ParseBool(it->second, false);
    if (const auto it = values.find("theme.mode"); it != values.end())
        theme.mode = it->second == "manual"  ? ThemeMode::Manual
                     : it->second == "fixed" ? ThemeMode::Fixed
                                             : ThemeMode::Sun;
    if (const auto it = values.find("theme.light_at"); it != values.end())
        theme.lightMinute = ParseClock(it->second).value_or(theme.lightMinute);
    if (const auto it = values.find("theme.dark_at"); it != values.end())
        theme.darkMinute = ParseClock(it->second).value_or(theme.darkMinute);
    if (const auto it = values.find("theme.city");
        it != values.end() && (it->second == "custom" || FindThemeCity(it->second)))
        theme.city = it->second;
    theme.latitude = ParseDouble(values, "theme.latitude", theme.latitude, -90, 90);
    theme.longitude = ParseDouble(values, "theme.longitude", theme.longitude, -180, 180);
    theme.sunriseOffset = ParseInt(values, "theme.sunrise_offset", 0, -180, 180);
    theme.sunsetOffset = ParseInt(values, "theme.sunset_offset", 0, -180, 180);
    if (const auto it = values.find("theme.apps"); it != values.end())
        theme.apps = ParseBool(it->second, true);
    if (const auto it = values.find("theme.system"); it != values.end())
        theme.system = ParseBool(it->second, true);
    if (const auto it = values.find("theme.hotkey"); it != values.end()) theme.hotkey = it->second;
    if (const auto it = values.find("ime_guard.enabled"); it != values.end()) {
        settings.imeGuard.enabled = ParseBool(it->second, false);
    }
    if (const auto it = values.find("ime_guard.show_hints"); it != values.end()) {
        settings.imeGuard.showHints = ParseBool(it->second, true);
    }
    if (const auto it = values.find("drag.enabled"); it != values.end()) {
        settings.drag.enabled = ParseBool(it->second, settings.drag.enabled);
    }
    if (const auto it = values.find("drag.edge_reveal"); it != values.end()) {
        settings.drag.edge.enabled = ParseBool(it->second, settings.drag.edge.enabled);
    }
    auto& edge = settings.drag.edge;
    if (const auto it = values.find("drag.edge_mode"); it != values.end()) {
        edge.mode = it->second == "push" ? EdgeMode::Push : EdgeMode::Dwell;
    }
    edge.dwellMs = ParseInt(values, "drag.edge_dwell_ms", edge.dwellMs, 100, 1500);
    edge.sensitivity = ParseInt(values, "drag.edge_sensitivity", edge.sensitivity, 10, 300);
    if (const auto it = values.find("drag.edge_vertical"); it != values.end()) {
        edge.vertical = ParseBool(it->second, edge.vertical);
    }
    if (const auto it = values.find("drag.edge_horizontal"); it != values.end()) {
        edge.horizontal = ParseBool(it->second, edge.horizontal);
    }
    if (const auto it = values.find("drag.modifiers"); it != values.end()) {
        settings.drag.modifiers = it->second;
    }
    if (const auto it = values.find("drag.excluded_apps"); it != values.end()) {
        settings.drag.excludedAppKeys = ParseEncodedList(it->second);
    }
    if (const auto it = values.find("tracking.exclude_classes"); it != values.end()) {
        settings.tracking.excludeClasses = ParseEncodedList(it->second);
    }
    if (const auto it = values.find("tracking.shadow_insets"); it != values.end()) {
        settings.tracking.shadowInsets = ParseEncodedList(it->second);
    }
    if (const auto it = values.find("tracking.force_include_classes"); it != values.end()) {
        settings.tracking.forceIncludeClasses = ParseEncodedList(it->second);
    }
    if (const auto it = values.find("tracking.treat_as_topmost_classes");
        it != values.end()) {
        settings.tracking.treatAsTopmostClasses = ParseEncodedList(it->second);
    }

    if (settings.drawer.expandedExtent < settings.drawer.collapsedExtent) {
        settings.drawer.expandedExtent = settings.drawer.collapsedExtent;
    }
    return settings;
}

bool Settings::Save(const std::filesystem::path& filePath, const Settings& settings) {
    std::error_code ec;
    std::filesystem::create_directories(filePath.parent_path(), ec);

    std::ofstream output(filePath, std::ios::trunc);
    if (!output) {
        return false;
    }

    output << "# WindowMark settings\n";
    output << "mouse.wheel_enabled=" << (settings.mouse.wheelEnabled ? "true" : "false") << "\n";
    output << "mouse.pointer_enabled=" << (settings.mouse.pointerEnabled ? "true" : "false") << "\n";
    output << "mouse.pointer_speed=" << settings.mouse.pointerSpeed << "\n";
    output << "mouse.wheel_interval_ms=" << settings.mouse.wheelIntervalMs << "\n";
    output << "# 鼠标拖尾\n";
    output << "#   trail_color  system | blue | cyan | rose | purple | orange | red | white | black | invert | #RRGGBB\n";
    output << "#   trail_arrow  箭头换成同色的那一款；false = 只画尾线，不动系统箭头\n";
    output << "#   trail_arrow_shape  vertical | diagonal | sharp45 | pointed | classic-vertical\n";
    output << "#   trail_arrow_size   箭头大小，百分比 25-150\n";
    output << "mouse.trail_enabled=" << (settings.mouse.trail.enabled ? "true" : "false") << "\n";
    output << "mouse.trail_color=" << settings.mouse.trail.color << "\n";
    output << "mouse.trail_arrow=" << (settings.mouse.trail.arrow ? "true" : "false") << "\n";
    output << "mouse.trail_arrow_shape=" << settings.mouse.trail.arrowShape << "\n";
    output << "mouse.trail_arrow_size=" << settings.mouse.trail.arrowPercent << "\n";
    const auto& theme = settings.theme;
    output << "# 明暗主题：按时间自动切换 Windows 的浅色 / 深色\n";
    output << "#   mode      sun 日出到日落 | fixed 固定时间 | manual 只用快捷键和菜单手动切\n";
    output << "#   city      auto 按系统时区选 | custom 用 latitude / longitude | 城市名（在设置窗口里选）\n";
    output << "#   *_offset  日出日落前后挪多少分钟，负数提前\n";
    output << "#   apps 应用窗口；system 任务栏和开始菜单。hotkey 留空 = 不用快捷键\n";
    output << "theme.enabled=" << (theme.enabled ? "true" : "false") << "\n";
    output << "theme.mode=" << ToString(theme.mode) << "\n";
    output << "theme.light_at=" << FormatClock(theme.lightMinute) << "\n";
    output << "theme.dark_at=" << FormatClock(theme.darkMinute) << "\n";
    output << "theme.city=" << theme.city << "\n";
    output << "theme.latitude=" << theme.latitude << "\n";
    output << "theme.longitude=" << theme.longitude << "\n";
    output << "theme.sunrise_offset=" << theme.sunriseOffset << "\n";
    output << "theme.sunset_offset=" << theme.sunsetOffset << "\n";
    output << "theme.apps=" << (theme.apps ? "true" : "false") << "\n";
    output << "theme.system=" << (theme.system ? "true" : "false") << "\n";
    output << "theme.hotkey=" << theme.hotkey << "\n";
    output << "# Edit this file, then restart WindowMark.\n\n";
    output << "ime_guard.enabled=" << (settings.imeGuard.enabled ? "true" : "false") << "\n";
    output << "ime_guard.show_hints=" << (settings.imeGuard.showHints ? "true" : "false") << "\n";
    output << "drawer.enabled=" << (settings.drawer.enabled ? "true" : "false") << "\n";
    output << "placement=" << ToString(settings.drawer.placement) << "\n";
    output << "drawer.collapsed_extent=" << settings.drawer.collapsedExtent << "\n";
    output << "drawer.thickness=" << settings.drawer.thickness << "\n";
    output << "drawer.gap=" << settings.drawer.gap << "\n";
    output << "drawer.corner_radius=" << settings.drawer.cornerRadius << "\n";
    output << "drawer.animation_ms=" << settings.drawer.animationMs << "\n";
    output << "drawer.short_name_chars=" << settings.drawer.shortNameChars << "\n";
    output << "drawer.top_offset=" << settings.drawer.topOffset << "\n";
    output << "# 磁性书签栏：鼠标正对一个标签中心时它长到的绝对尺寸（像素，不是倍率），\n";
    output << "# 周围的标签按离鼠标的距离平滑衰减，radius 以外完全不动。\n";
    output << "#   magnet_max_extent / magnet_max_thickness                 侧边：伸进窗口的深度 / 高度\n";
    output << "#   bottom_magnet_max_extent / bottom_magnet_max_thickness   横排：宽度 / 伸进窗口的高度\n";
    output << "#   magnet_grace_ms  鼠标离开整条栏后磁场再保持多久，回来得及时就当没离开过\n";
    output << "drawer.magnet_max_extent=" << settings.drawer.magnetMaxExtent << "\n";
    output << "drawer.magnet_max_thickness=" << settings.drawer.magnetMaxThickness << "\n";
    output << "drawer.bottom_magnet_max_extent=" << settings.drawer.bottomMagnetMaxExtent << "\n";
    output << "drawer.bottom_magnet_max_thickness=" << settings.drawer.bottomMagnetMaxThickness << "\n";
    output << "drawer.magnet_radius=" << settings.drawer.magnetRadius << "\n";
    output << "drawer.magnet_grace_ms=" << settings.drawer.magnetGraceMs << "\n";
    output << "# 已退役，不再生效（磁性书签栏里没有「展开」，书签条也不再挂在窗口外）。\n";
    output << "# 留着是为了不丢你写过的值。\n";
    output << "drawer.expanded_extent=" << settings.drawer.expandedExtent << "\n";
    output << "drawer.bottom_expanded_extent=" << settings.drawer.bottomExpandedExtent << "\n";
    output << "drawer.attach_overlap=" << settings.drawer.attachOverlap << "\n";
    output << "# Show bookmarks only on the foreground window. Turning this off restores a\n";
    output << "# strip on every window, but background strips can then overlap other windows.\n";
    output << "drawer.active_window_only=" << (settings.drawer.activeWindowOnly ? "true" : "false") << "\n";
    output << "drawer.active_extra_extent=" << settings.drawer.activeExtraExtent << "\n";
    output << "# Percent. 0 is fully opaque; raise it to let the window show through.\n";
    output << "drawer.transparency=" << settings.drawer.transparency << "\n\n";
    output << "# Bottom/top rows (used for maximized windows) size independently of the sides:\n";
    output << "# here the extent is a tab's width. A row tab rests at half thickness against\n";
    output << "# the window edge and grows upward on hover.\n";
    output << "#   bottom_collapsed_thickness  resting height; 0 = half of drawer.thickness\n";
    output << "#   bottom_active_thickness     how tall the active tab stands at rest;\n";
    output << "#                               0 = drawer.thickness\n";
    output << "drawer.bottom_collapsed_extent=" << settings.drawer.bottomCollapsedExtent << "\n";
    output << "drawer.bottom_collapsed_thickness=" << settings.drawer.bottomCollapsedThickness << "\n";
    output << "drawer.bottom_active_thickness=" << settings.drawer.bottomActiveThickness << "\n\n";
    output << "# Window borders. Independent of bookmarks: these apply to every top-level\n";
    output << "# window, including apps that only ever have one.\n";
    output << "#   border.offset  negative shrinks the outline inwards, positive pushes it out.\n";
    output << "#                  Keep it at -1: at 0 the outline stops one pixel short of\n";
    output << "#                  the window and the frame Windows draws for itself shows\n";
    output << "#                  through as a grey seam.\n";
    output << "#   border.corners auto | square | round | round_small | custom\n";
    output << "#                  auto asks DWM what shape each window is\n";
    output << "#   border.follow_square_windows  窗口自己是直角的，边框也画直角（Windows 11）。\n";
    output << "#                  认错了就设成 false\n";
    output << "#   border.corner_width_extra / border.corner_inset\n";
    output << "#                  only used when the outline is round. The whole ring is one\n";
    output << "#                  antialiased arc there, and antialiasing eats about 1px on\n";
    output << "#                  each side, so the extra buys back the lost thickness. It\n";
    output << "#                  grows inwards - the outer edge does not move. corner_inset\n";
    output << "#                  shifts the ring towards the window centre; negative pushes\n";
    output << "#                  it outwards.\n";
    output << "#   colors         #RGB, #RGBA, #RRGGBB or #RRGGBBAA - alpha is part of the color\n";
    output << "#   drawer.switch_hotkey 修饰键+1..9 跳到这一组的第 N 个窗口，修饰键+` 回到上一个\n";
    output << "#                        写法如 Ctrl+Alt；留空=关掉（全局快捷键先到先得，"
              "开了就等于从别的程序手里抢走）\n";
    output << "drawer.switch_hotkey=" << settings.drawer.switchHotkey << "\n\n";
    output << "border.enabled=" << (settings.border.enabled ? "true" : "false") << "\n";
    output << "border.width=" << settings.border.width << "\n";
    output << "border.offset=" << settings.border.offset << "\n";
    output << "border.corners=" << ToString(settings.border.corners) << "\n";
    output << "border.corner_radius=" << settings.border.cornerRadius << "\n";
    output << "border.follow_square_windows=" << (settings.border.followSquareWindows ? "true" : "false") << "\n";
    output << "border.corner_width_extra=" << settings.border.cornerWidthExtra << "\n";
    output << "border.corner_inset=" << settings.border.cornerInset << "\n";
    output << "border.active_color=" << ColorToString(settings.border.activeColor) << "\n";
    output << "border.inactive_color=" << ColorToString(settings.border.inactiveColor) << "\n\n";
    output << "\n";
    output << "# Window pinning. The highlight is deliberately independent of border.enabled:\n";
    output << "# a pinned window is always outlined, because that outline is the only sign\n";
    output << "# the pin took effect.\n";
    output << "pin.enabled=" << (settings.pin.enabled ? "true" : "false") << "\n";
    output << "# accent = 跟随系统强调色；也可以写死成 #RRGGBB\n";
    output << "pin.color="
           << (settings.pin.color == PinSettings::kAccentColor ? std::string("accent")
                                                               : ColorToString(settings.pin.color))
           << "\n";
    output << "pin.width=" << settings.pin.width << "\n";
    output << "pin.show_in_system_menu=" << (settings.pin.showInSystemMenu ? "true" : "false") << "\n";
    output << "# Empty means no shortcut is registered at all. Format: Ctrl+Alt+T\n";
    output << "pin.hotkey=" << settings.pin.hotkey << "\n";

    output << "\n";
    output << "# 悬停时从书签往窗口内容方向依次排开：书签 -> 浮动标题 -> 缩略图，互不重叠。\n";
    output << "#   enabled       只管缩略图；浮动标题总是显示（标签里只放得下几个字）\n";
    output << "#   delay_ms      缩略图第一次出现前等多久，一扫而过时不乱闪\n";
    output << "#   title_gap     书签到标题的间距；thumbnail_gap 标题到缩略图的间距\n";
    output << "#   crossfade_ms  主标签换人时标题和缩略图交叉淡入淡出的时长\n";
    output << "preview.enabled=" << (settings.preview.enabled ? "true" : "false") << "\n";
    output << "preview.delay_ms=" << settings.preview.delayMs << "\n";
    output << "preview.width=" << settings.preview.width << "\n";
    output << "preview.height=" << settings.preview.height << "\n";
    output << "preview.corner_radius=" << settings.preview.cornerRadius << "\n";
    output << "preview.title_gap=" << settings.preview.titleGap << "\n";
    output << "preview.thumbnail_gap=" << settings.preview.thumbnailGap << "\n";
    output << "preview.crossfade_ms=" << settings.preview.crossfadeMs << "\n\n";
    output << "performance.geometry_throttle_ms=" << settings.performance.geometryThrottleMs << "\n";
    output << "\n";
    output << "# Extra window classes to ignore completely - no bookmark and no border.\n";
    output << "# Adds to the built-in list; comma separated. Run mark_borders.bat to find a\n";
    output << "# class name: it numbers every outline on screen and prints the class next to\n";
    output << "# the number. Needed because the built-in list was measured on one Windows\n";
    output << "# build with one set of IMEs, and neither of those travels.\n";
    output << "tracking.exclude_classes=" << EncodeList(settings.tracking.excludeClasses) << "\n\n";
    output << "# Applications that paint their own shadow inside their window rect - GTK does -\n";
    output << "# leave a transparent margin that no Windows API reports, so the outline ends up\n";
    output << "# floating away from the visible window. Give the margin here as\n";
    output << "#   class:left,top,right,bottom\n";
    output << "# separated by '|'. Ignored while a window is maximized, because the shadow is\n";
    output << "# not drawn then. Run WindowMarkInspect.exe to measure one.\n";
    output << "tracking.shadow_insets=" << EncodeList(settings.tracking.shadowInsets) << "\n";
    output << "# 边框出问题时的三个逃生口，都按窗口类名认（类名用 WindowMarkInspect.exe 查）：\n";
    output << "#   force_include_classes     该有边框却没有：跳过所有资格判据，强制画\n";
    output << "#   treat_as_topmost_classes  它浮在上面，边框却盖过去了：让边框给它让路\n";
    output << "#   exclude_classes（上面那个）不该有边框却有\n";
    output << "tracking.force_include_classes="
           << EncodeList(settings.tracking.forceIncludeClasses) << "\n";
    output << "tracking.treat_as_topmost_classes="
           << EncodeList(settings.tracking.treatAsTopmostClasses) << "\n\n";
    output << "# Applications that never get a border, by normalized executable path. Set from\n";
    output << "# 边框设置 -> 排除应用. Separate from selection.disabled_apps, which is the\n";
    output << "# bookmark list - not wanting an outline is not the same as not wanting a bookmark.\n";
    output << "border.excluded_apps=" << EncodeList(settings.border.excludedAppKeys) << "\n\n";
    output << "# 按住修饰键拖动窗口：左键拖=移动，右键拖=缩放。默认关闭。\n";
    output << "# modifiers 里的键**任一按下即触发**，不是组合键。多个用 | 分隔。\n";
    output << "# 六个预设：LAlt RAlt LWin RWin LCtrl RCtrl，另外可写任意键名（F13、\n";
    output << "# CapsLock 等，与 pin.hotkey 用同一张键名表）。设置界面只呈现那六个，\n";
    output << "# 这里写的其他键界面读得懂也不会覆盖掉。\n";
    output << "#\n";
    output << "# 勾选 Win 键会让程序额外安装一个键盘钩子，用来吞掉抬起时的开始菜单。\n";
    output << "# 只用 Alt / Ctrl 时不会安装。\n";
    output << "drag.enabled=" << (settings.drag.enabled ? "true" : "false") << "\n";
    output << "# 自动移窗仅在窗口拖动开启时生效。dwell 为边缘停留，push 为持续推动。\n";
    output << "drag.edge_reveal=" << (settings.drag.edge.enabled ? "true" : "false") << "\n";
    const auto& edge = settings.drag.edge;
    output << "drag.edge_mode=" << (edge.mode == EdgeMode::Push ? "push" : "dwell") << "\n";
    output << "drag.edge_vertical=" << (edge.vertical ? "true" : "false") << "\n";
    output << "drag.edge_horizontal=" << (edge.horizontal ? "true" : "false") << "\n";
    output << "drag.edge_dwell_ms=" << edge.dwellMs << "\n";
    output << "drag.edge_sensitivity=" << edge.sensitivity << "\n";
    output << "drag.modifiers=" << settings.drag.modifiers << "\n";
    output << "# 不参与拖动的应用。和 border.excluded_apps 分开：有些程序自己就用\n";
    output << "# Alt+拖动（Photoshop 等）。用「窗口拖动 -> 排除应用」勾选。\n";
    output << "drag.excluded_apps=" << EncodeList(settings.drag.excludedAppKeys) << "\n\n";
    output << "# Application selections are persistent. Individual-window selections are session-only.\n";
    output << "selection.disabled_apps=" << EncodeList(settings.selection.disabledAppKeys) << "\n";
    output.close();  // 缓冲区最终写入失败时，也要将保存失败告知调用方。
    return static_cast<bool>(output);
}

} // namespace windowmark
