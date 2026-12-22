#pragma once

// 鼠标拖尾和配套箭头的纯计算部分，移植自独立小工具 SilkPointer 2.8（C#）。
//
// 这里不碰任何系统接口：输入是指针坐标和毫秒时间，输出是预乘过 alpha 的 BGRA 像素。
// 窗口、定时和系统光标在 platform/windows/WinPointerTrail 里。

#include "windowmark/core/Types.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace windowmark {

struct PointF {
    float x{};
    float y{};
    [[nodiscard]] bool operator==(const PointF&) const = default;
};

// 0xRRGGBB。
using Rgb = std::uint32_t;

enum class ArrowShape { Diagonal, Vertical, Sharp45, Pointed, ClassicVertical };

// 配置文件里写的名字。ParseArrowShape 认不出来时返回 Vertical（默认款）。
[[nodiscard]] const char* ToString(ArrowShape shape);
[[nodiscard]] ArrowShape ParseArrowShape(std::string_view text);

// 一种配色。invert 只影响箭头（逐像素反转背景），拖尾仍是黑线白边。
struct TrailInk {
    Rgb color{0xFAFA00};
    bool invert{false};
};

struct TrailColorName {
    const char* key;
    const wchar_t* label;
};
// 第一项 system 跟随 Windows 辅助功能里设的指针颜色，由调用方把实际色值传给 ParseTrailInk。
inline constexpr std::array<TrailColorName, 10> kTrailColors{{
    {"system", L"本机颜色"}, {"blue", L"蓝色"}, {"cyan", L"青绿"}, {"rose", L"玫红"},
    {"purple", L"紫色"}, {"orange", L"橙色"}, {"red", L"红色"}, {"white", L"白色"},
    {"black", L"黑色"}, {"invert", L"反色（跟随背景）"},
}};
inline constexpr std::array<int, 9> kArrowPercents{25, 33, 40, 50, 60, 75, 100, 125, 150};

// 认上面的名字，也认 #RRGGBB；写错了按 system 处理。
[[nodiscard]] TrailInk ParseTrailInk(std::string_view text, Rgb systemColor);
[[nodiscard]] bool IsTrailColor(std::string_view text);

// 描边用深色还是浅色。
[[nodiscard]] Rgb TrailContrast(Rgb color);

// 一条跟着指针走的尾线。样本从旧到新排列，最后一个就是指针热点。
class PointerTrail {
public:
    explicit PointerTrail(float scale) : scale_(scale), limit_(400.0F * scale) {}

    void Reset();
    // 推进到 now（毫秒），返回这一帧要画的矩形（屏幕坐标）；没有尾线时是空矩形。
    Rect Step(PointF point, double now);
    // 按 Step 返回的矩形栅格化。行距等于矩形宽度，内容到下一次 Render 为止有效。
    [[nodiscard]] const std::vector<std::uint32_t>& Render(Rgb color);
    // 任何一帧的矩形都不会超过这个边长。
    [[nodiscard]] int Side() const noexcept;

private:
    struct Sample {
        PointF p;
        double time{};
        float pause{};
    };
    struct Vertex {
        PointF p;
        float strength{};
    };

    void FairCurve(float length);
    void Segment(PointF a, PointF b, float s0, float s1, Rgb color, Rgb edge);

    static constexpr int kKnots = 24;
    float scale_{};
    float limit_{};
    std::vector<Sample> track_;
    std::vector<Vertex> path_;
    std::array<PointF, kKnots + 1> knots_{};
    std::array<PointF, kKnots + 1> smooth_{};
    double previousPoll_{};
    double clock_{};
    double idle_{};
    float drift_{};
    float carried_{};
    float opacity_{};
    float stroke_{};
    Rect bounds_;
    std::vector<std::uint32_t> pixels_;
};

// Windows 辅助功能自己生成的箭头（arrow_eoa.cur）里的一档尺寸。像素是未预乘的 ARGB。
struct NativeArrowImage {
    int side{};
    int hotX{};
    int hotY{};
    std::vector<std::uint32_t> pixels;
};
// 解析 .cur 文件内容，只收 32 位正方形图层，按边长从小到大排。格式不对返回空。
[[nodiscard]] std::vector<NativeArrowImage> ParseNativeArrow(const std::vector<std::uint8_t>& file);

// 箭头热点在 n x n 画布上的坐标（横竖相同）。
[[nodiscard]] int ArrowPin(int n);

// 把箭头直接画在 n x n 的画布上，返回未预乘的 ARGB。
//
// native 非空且形状是 Vertical 时优先用系统那份图形，nativeFill 是它原本的填充色。
[[nodiscard]] std::vector<std::uint32_t> RasterArrow(
    Rgb ink, int n, int percent, ArrowShape shape,
    const std::vector<NativeArrowImage>& native, Rgb nativeFill);

// 组一份多分辨率 .cur。给系统多档真实尺寸，辅助功能放大指针时才不会糊。
[[nodiscard]] std::vector<std::uint8_t> BuildCursorFile(
    TrailInk ink, const std::vector<int>& sizes, int percent, ArrowShape shape,
    const std::vector<NativeArrowImage>& native, Rgb nativeFill);

} // namespace windowmark
