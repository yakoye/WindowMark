#include "windowmark/core/ShadowMeasure.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <optional>

namespace windowmark {
namespace {

// 阴影合成到黑底后该有多暗、界面该有多亮。两个阈值之间留空：落在中间说明边缘不是突变。
constexpr int kShadowMax = 12;
constexpr int kContentMin = 24;
// 从阴影到界面最多隔几个像素（抗锯齿过渡）。
constexpr int kEdgeWidth = 2;
constexpr int kSamples = 5;
constexpr int kAgree = 4;

[[nodiscard]] int Brightness(std::uint32_t pixel) {
    return static_cast<int>(std::max({pixel & 0xFFU, (pixel >> 8) & 0xFFU, (pixel >> 16) & 0xFFU}));
}

// 沿一条线往里扫，返回界面从第几个像素开始。at(i) 给出第 i 个像素的亮度。
template <typename At>
[[nodiscard]] std::optional<int> EdgeAlong(int limit, At at) {
    for (int i = 0; i < limit; ++i) {
        if (at(i) <= kShadowMax) continue;
        // 第一个不算阴影的像素就是边缘。紧接着必须真的亮起来，否则是渐变而不是边。
        for (int k = i; k <= i + kEdgeWidth && k < limit; ++k) {
            if (at(k) >= kContentMin) return i;
        }
        return std::nullopt;
    }
    return std::nullopt;
}

// 五处里至少四处相差不超过 1 像素，取中位数。
[[nodiscard]] std::optional<int> Agree(const std::array<std::optional<int>, kSamples>& reads) {
    std::array<int, kSamples> values{};
    int count = 0;
    for (const auto& one : reads) {
        if (one) values[static_cast<std::size_t>(count++)] = *one;
    }
    if (count < kAgree) return std::nullopt;
    std::sort(values.begin(), values.begin() + count);
    const int middle = values[static_cast<std::size_t>(count / 2)];
    const auto close = std::count_if(values.begin(), values.begin() + count,
                                     [middle](int v) { return std::abs(v - middle) <= 1; });
    if (close < kAgree) return std::nullopt;
    return middle;
}

} // namespace

ShadowReading MeasureShadowOnBlack(const std::uint32_t* pixels, int width, int height,
                                   std::size_t strideInPixels, int reach) {
    ShadowReading result;
    if (pixels == nullptr || width < 32 || height < 32 || reach < 1) return result;
    const auto at = [=](int x, int y) {
        return Brightness(pixels[static_cast<std::size_t>(y) * strideInPixels +
                                 static_cast<std::size_t>(x)]);
    };
    const int limitX = std::min(reach + kEdgeWidth, width / 3);
    const int limitY = std::min(reach + kEdgeWidth, height / 3);

    std::array<std::optional<int>, kSamples> left, right, top, bottom;
    for (int s = 0; s < kSamples; ++s) {
        // 30% 到 70%，避开圆角和四角上更淡的阴影。
        const int y = height * (3 + s) / 10;
        const int x = width * (3 + s) / 10;
        const auto i = static_cast<std::size_t>(s);
        left[i] = EdgeAlong(limitX, [&](int d) { return at(d, y); });
        right[i] = EdgeAlong(limitX, [&](int d) { return at(width - 1 - d, y); });
        top[i] = EdgeAlong(limitY, [&](int d) { return at(x, d); });
        bottom[i] = EdgeAlong(limitY, [&](int d) { return at(x, height - 1 - d); });
    }
    const auto l = Agree(left), r = Agree(right), t = Agree(top), b = Agree(bottom);
    if (!l || !r || !t || !b) return result;
    if (*l <= 1 && *r <= 1 && *t <= 1 && *b <= 1) {
        result.verdict = ShadowVerdict::None;
        return result;
    }
    // 投影可以上下偏移，左右总是对称的。不对称多半是界面自己有一块黑。
    if (*l < 2 || *r < 2 || *t < 2 || *b < 2 || std::abs(*l - *r) > 2) return result;
    result.verdict = ShadowVerdict::Found;
    result.margins = {*l, *t, *r, *b};
    return result;
}

} // namespace windowmark
