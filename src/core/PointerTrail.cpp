#include "windowmark/core/PointerTrail.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace windowmark {
namespace {

constexpr double kLifeMs = 300.0;
constexpr Rgb kWhite = 0xFFFFFF;
constexpr Rgb kBlack = 0x000000;

[[nodiscard]] int R(Rgb c) { return static_cast<int>((c >> 16) & 0xFFU); }
[[nodiscard]] int G(Rgb c) { return static_cast<int>((c >> 8) & 0xFFU); }
[[nodiscard]] int B(Rgb c) { return static_cast<int>(c & 0xFFU); }

[[nodiscard]] std::uint32_t Pack(int a, int r, int g, int b) {
    return (static_cast<std::uint32_t>(a) << 24) | (static_cast<std::uint32_t>(r) << 16) |
           (static_cast<std::uint32_t>(g) << 8) | static_cast<std::uint32_t>(b);
}

[[nodiscard]] float Distance(PointF a, PointF b) {
    const float dx = a.x - b.x;
    const float dy = a.y - b.y;
    return std::sqrt(dx * dx + dy * dy);
}
[[nodiscard]] PointF Mix(PointF a, PointF b, float t) {
    return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t};
}
[[nodiscard]] float Ease(float u) {
    u = std::clamp(u, 0.0F, 1.0F);
    return u * u * (3.0F - 2.0F * u);
}
[[nodiscard]] int Floor(float v) { return static_cast<int>(std::floor(v)); }
[[nodiscard]] int Ceil(float v) { return static_cast<int>(std::ceil(v)); }
[[nodiscard]] int Round(double v) { return static_cast<int>(std::nearbyint(v)); }

} // namespace

const char* ToString(ArrowShape shape) {
    switch (shape) {
    case ArrowShape::Diagonal:        return "diagonal";
    case ArrowShape::Sharp45:         return "sharp45";
    case ArrowShape::Pointed:         return "pointed";
    case ArrowShape::ClassicVertical: return "classic-vertical";
    case ArrowShape::Vertical:
    default:                          return "vertical";
    }
}

ArrowShape ParseArrowShape(std::string_view text) {
    for (const ArrowShape shape : {ArrowShape::Diagonal, ArrowShape::Sharp45, ArrowShape::Pointed,
                                   ArrowShape::ClassicVertical}) {
        if (text == ToString(shape)) return shape;
    }
    return ArrowShape::Vertical;
}

namespace {
[[nodiscard]] bool ParseHexColor(std::string_view text, Rgb& out) {
    if (text.size() != 7 || text[0] != '#') return false;
    Rgb value = 0;
    for (const char c : text.substr(1)) {
        unsigned digit = 0;
        if (c >= '0' && c <= '9') digit = static_cast<unsigned>(c - '0');
        else if (c >= 'a' && c <= 'f') digit = static_cast<unsigned>(c - 'a') + 10U;
        else if (c >= 'A' && c <= 'F') digit = static_cast<unsigned>(c - 'A') + 10U;
        else return false;
        value = value * 16U + digit;
    }
    out = value;
    return true;
}
} // namespace

bool IsTrailColor(std::string_view text) {
    Rgb ignored = 0;
    return ParseHexColor(text, ignored) ||
           std::any_of(kTrailColors.begin(), kTrailColors.end(),
                       [text](const TrailColorName& one) { return text == one.key; });
}

TrailInk ParseTrailInk(std::string_view text, Rgb systemColor) {
    if (text == "blue") return {0x1554E8, false};
    if (text == "cyan") return {0x008CA2, false};
    if (text == "rose") return {0xE71B78, false};
    if (text == "purple") return {0x5032AE, false};
    if (text == "orange") return {0xF97719, false};
    if (text == "red") return {0xE62D42, false};
    if (text == "white") return {kWhite, false};
    if (text == "black") return {kBlack, false};
    if (text == "invert") return {kBlack, true};
    Rgb custom = 0;
    if (ParseHexColor(text, custom)) return {custom, false};
    return {systemColor & 0xFFFFFFU, false};
}

Rgb TrailContrast(Rgb c) {
    return R(c) * 299 + G(c) * 587 + B(c) * 114 > 161000 ? Rgb{0x262615} : kWhite;
}

// ---------------------------------------------------------------------------
// 尾线

int PointerTrail::Side() const noexcept { return Ceil(limit_ + 64.0F * scale_); }

void PointerTrail::Reset() {
    track_.clear();
    path_.clear();
    bounds_ = Rect{};
    idle_ = clock_ = 0;
    drift_ = carried_ = 0;
}

// 按弧长取样再拟合。拐角处鼠标走得慢、样本密，按样本数加权会把那里拉变形。
void PointerTrail::FairCurve(float length) {
    constexpr int N = kKnots;
    std::size_t j = 1;
    knots_[0] = path_.front().p;
    knots_[N] = path_.back().p;
    for (int k = 1; k < N; ++k) {
        const float arc = length * static_cast<float>(k) / N;
        while (j + 1 < path_.size() && path_[j].strength < arc) ++j;
        const Vertex& a = path_[j - 1];
        const Vertex& b = path_[j];
        knots_[static_cast<std::size_t>(k)] =
            Mix(a.p, b.p, (arc - a.strength) / (b.strength - a.strength));
    }
    // 固定两端的三次贝塞尔最小二乘拟合。急转弯处拟合不上，就退回局部曲线，免得打圈。
    float aa = 0, ab = 0, ax = 0, ay = 0, bx = 0, by = 0;
    const PointF p = knots_[0];
    const PointF q = knots_[N];
    for (std::size_t k = 1; k < N; ++k) {
        const float t = static_cast<float>(k) / N;
        const float u = 1.0F - t;
        const float a = 3.0F * t * u * u;
        const float b = 3.0F * t * t * u;
        const float x = knots_[k].x - u * u * u * p.x - t * t * t * q.x;
        const float y = knots_[k].y - u * u * u * p.y - t * t * t * q.y;
        aa += a * a;
        ab += a * b;
        ax += a * x;
        ay += a * y;
        bx += b * x;
        by += b * y;
    }
    const float det = aa * aa - ab * ab;
    const PointF c1{(aa * ax - ab * bx) / det, (aa * ay - ab * by) / det};
    const PointF c2{(aa * bx - ab * ax) / det, (aa * by - ab * ay) / det};
    float err = 0;
    for (std::size_t k = 1; k < N; ++k) {
        const float t = static_cast<float>(k) / N;
        const PointF a = Mix(p, c1, t);
        const PointF b = Mix(c1, c2, t);
        const PointF c = Mix(c2, q, t);
        smooth_[k] = Mix(Mix(a, b, t), Mix(b, c, t), t);
        err = std::max(err, Distance(smooth_[k], knots_[k]));
    }
    const float local = Ease((err / scale_ - 4.0F) / 11.0F);
    path_.clear();
    float arcLength = 0;
    for (std::size_t k = 0; k <= N; ++k) {
        PointF at = knots_[k];
        if (k > 0 && k < N) {
            const PointF average = Mix(at, Mix(knots_[k - 1], knots_[k + 1], 0.5F), 0.5F);
            at = Mix(smooth_[k], average, local);
        }
        if (k > 0) arcLength += Distance(at, path_[k - 1].p);
        path_.push_back({at, arcLength});
    }
    stroke_ = 0.54F + 0.46F * Ease(arcLength / (54.0F * scale_));
    for (Vertex& v : path_) {
        v.strength = std::max(0.0F, 1.0F - v.strength / std::max(0.01F, arcLength));
    }
}

Rect PointerTrail::Step(PointF point, double now) {
    path_.clear();
    bounds_ = Rect{};
    const double dt = now - previousPoll_;
    previousPoll_ = now;
    if (track_.empty() || dt < 0 || dt > 100 ||
        Distance(point, track_.back().p) > limit_ * 1.35F) {
        Reset();
        track_.push_back({point, clock_, 0});
        return bounds_;
    }
    const bool still = track_.back().p == point;
    if (!still && idle_ > 125) {
        // 停住之后重新起步，不能把快要消失的旧尾线重新点亮。
        const PointF anchor = track_.back().p;
        track_.clear();
        track_.push_back({anchor, clock_, carried_});
    }
    idle_ = still ? idle_ + dt : 0;
    if (!still) carried_ += drift_;
    drift_ = still ? Ease(static_cast<float>((idle_ - 20) / 200)) : 0.0F;
    clock_ += dt * (1 + 0.55 * static_cast<double>(Ease(static_cast<float>((idle_ - 15) / 35))));
    if (still && (track_.size() == 1 || idle_ >= 220)) {
        carried_ = drift_ = 0;
        track_.clear();
        track_.push_back({point, clock_, 0});
        return bounds_;
    }
    if (!still) {
        if (track_.back().time < clock_ - dt - 0.1) {
            const PointF last = track_.back().p;
            track_.push_back({last, clock_ - dt, carried_});
        }
        track_.push_back({point, clock_, carried_});
    }
    std::size_t expired = 0;
    while (track_.size() - expired > 1 && track_[expired + 1].time <= clock_ - kLifeMs) ++expired;
    track_.erase(track_.begin(), track_.begin() + static_cast<std::ptrdiff_t>(expired));

    opacity_ = 1.0F - Ease(static_cast<float>((idle_ - 55) / 165));
    path_.push_back({point, 0});
    float distance = 0;
    // 在（弧长，时间）平面上按椭圆截断：甩得快时长度有上限，走得慢时多留一点弯。
    for (std::size_t i = track_.size() - 1; i-- > 0;) {
        const Sample& a = track_[i + 1];
        const Sample& b = track_[i];
        const float length = Distance(a.p, b.p);
        if (length < 0.001F) continue;
        const float x = distance / limit_ + drift_ + (carried_ - a.pause);
        const float y = static_cast<float>((clock_ - a.time) / kLifeMs);
        const float dx = length / limit_;
        const float dy = static_cast<float>((a.time - b.time) / kLifeMs);
        const float slack = 1.0F - x * x - y * y;
        if (slack <= 0) break;
        const float dot = x * dx + y * dy;
        const float t = std::min(
            1.0F, slack / (dot + std::sqrt(dot * dot + (dx * dx + dy * dy) * slack)));
        if (t * length < 0.001F) break;
        distance += length * t;
        path_.push_back({Mix(a.p, b.p, t), distance});
        if (t < 1.0F) break;
    }
    if (distance < 1.8F * scale_ || opacity_ <= 0.005F) {
        path_.clear();
        return bounds_;
    }
    FairCurve(distance);
    float x0 = point.x, x1 = point.x, y0 = point.y, y1 = point.y;
    for (const Vertex& v : path_) {
        x0 = std::min(x0, v.p.x);
        x1 = std::max(x1, v.p.x);
        y0 = std::min(y0, v.p.y);
        y1 = std::max(y1, v.p.y);
    }
    const int pad = Ceil(7.0F * scale_);
    bounds_ = Rect{Floor(x0) - pad, Floor(y0) - pad, Ceil(x1) + pad, Ceil(y1) + pad};
    return bounds_;
}

// 每个像素只取覆盖最大的那一次。半透明的圆头互相叠加会在线上留下等距的亮点。
void PointerTrail::Segment(PointF a, PointF b, float s0, float s1, Rgb color, Rgb edge) {
    const float dx = b.x - a.x;
    const float dy = b.y - a.y;
    const float denominator = dx * dx + dy * dy;
    if (denominator < 0.0001F) return;
    const float pad = 4.0F * scale_ + 1.0F;
    const int left = std::max(bounds_.left, Floor(std::min(a.x, b.x) - pad));
    const int right = std::min(bounds_.right, Ceil(std::max(a.x, b.x) + pad));
    const int top = std::max(bounds_.top, Floor(std::min(a.y, b.y) - pad));
    const int bottom = std::min(bounds_.bottom, Ceil(std::max(a.y, b.y) + pad));
    for (int y = top; y < bottom; ++y) {
        std::uint32_t* row = pixels_.data() + static_cast<std::size_t>(y - bounds_.top) *
                                                  static_cast<std::size_t>(bounds_.width());
        for (int x = left; x < right; ++x) {
            float u = static_cast<float>(x) + 0.5F - a.x;
            float v = static_cast<float>(y) + 0.5F - a.y;
            const float t = std::clamp((u * dx + v * dy) / denominator, 0.0F, 1.0F);
            u -= dx * t;
            v -= dy * t;
            const float d2 = u * u + v * v;
            if (d2 > pad * pad) continue;
            const float f = s0 + (s1 - s0) * t;
            const float cover =
                scale_ * stroke_ * (0.18F + 1.15F * f + 1.18F * f * f) + 0.5F - std::sqrt(d2);
            const float rim = cover + scale_ * (0.38F + 0.45F * f);
            if (rim <= 0) continue;
            const float strength = opacity_ * Ease(f * 3.0F) * (0.86F + 0.14F * f);
            const int fill = static_cast<int>(255.0F * strength * std::clamp(cover, 0.0F, 1.0F));
            const int outer = static_cast<int>(143.0F * strength * std::min(1.0F, rim) *
                                               (1.0F - static_cast<float>(fill) / 255.0F));
            const int alpha = fill + outer;
            std::uint32_t& pixel = row[x - bounds_.left];
            if (alpha <= static_cast<int>(pixel >> 24)) continue;
            pixel = Pack(alpha, (R(color) * fill + R(edge) * outer) / 255,
                         (G(color) * fill + G(edge) * outer) / 255,
                         (B(color) * fill + B(edge) * outer) / 255);
        }
    }
}

const std::vector<std::uint32_t>& PointerTrail::Render(Rgb color) {
    pixels_.clear();
    if (path_.size() < 2 || bounds_.width() <= 0 || bounds_.height() <= 0) return pixels_;
    pixels_.assign(static_cast<std::size_t>(bounds_.width()) *
                       static_cast<std::size_t>(bounds_.height()), 0U);

    Rgb edge = TrailContrast(color);
    if (color == kBlack) edge = kWhite;
    else if (color == kWhite) edge = kBlack;
    else if (edge == kWhite) {
        edge = Pack(0, R(color) / 3, G(color) / 3, B(color) / 3);
    }

    PointF previous = path_[0].p;
    float power = 1.0F;
    float previousStrength = 1.0F;
    for (std::size_t i = 0; i < path_.size(); ++i) {
        const Vertex& v = path_[i];
        const Vertex& next = path_[std::min(path_.size() - 1, i + 1)];
        const PointF start = previous;
        const PointF end = Mix(v.p, next.p, 0.5F);
        const float endStrength = (v.strength + next.strength) * 0.5F;
        const int count = std::max(
            2, Ceil((Distance(start, v.p) + Distance(v.p, end)) / (6.0F * scale_)));
        for (int j = 1; j <= count; ++j) {
            const float t = static_cast<float>(j) / static_cast<float>(count);
            const PointF at = Mix(Mix(start, v.p, t), Mix(v.p, end, t), t);
            const float f = power + (endStrength - power) * t;
            Segment(previous, at, previousStrength, f, color, edge);
            previous = at;
            previousStrength = f;
        }
        power = endStrength;
    }
    return pixels_;
}

// ---------------------------------------------------------------------------
// 箭头

int ArrowPin(int n) { return Round(n / 40.0); }

namespace {

struct Reader {
    const std::vector<std::uint8_t>& data;
    [[nodiscard]] std::uint32_t U16(std::size_t at) const {
        return static_cast<std::uint32_t>(data[at]) | (static_cast<std::uint32_t>(data[at + 1]) << 8);
    }
    [[nodiscard]] std::uint32_t U32(std::size_t at) const { return U16(at) | (U16(at + 2) << 16); }
};

} // namespace

std::vector<NativeArrowImage> ParseNativeArrow(const std::vector<std::uint8_t>& file) {
    std::vector<NativeArrowImage> images;
    const Reader in{file};
    if (file.size() < 6 || in.U16(0) != 0 || in.U16(2) != 2) return images;
    const std::size_t count = in.U16(4);
    if (count > 32 || file.size() < 6 + 16 * count) return images;
    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t entry = 6 + 16 * i;
        if (file[entry] != file[entry + 1]) continue;
        const std::uint32_t side = file[entry] == 0 ? 256U : file[entry];
        const std::uint32_t hotX = in.U16(entry + 4);
        const std::uint32_t hotY = in.U16(entry + 6);
        const std::uint64_t length = in.U32(entry + 8);
        const std::uint64_t start = in.U32(entry + 12);
        if (side < 16 || hotX >= side || hotY >= side ||
            length < 40ULL + 4ULL * side * side || start + length > file.size()) {
            continue;
        }
        const auto at = static_cast<std::size_t>(start);
        if (in.U32(at) != 40 || in.U32(at + 4) != side || in.U32(at + 8) != 2 * side ||
            in.U16(at + 12) != 1 || in.U16(at + 14) != 32 || in.U32(at + 16) != 0) {
            continue;
        }
        NativeArrowImage image;
        image.side = static_cast<int>(side);
        image.hotX = static_cast<int>(hotX);
        image.hotY = static_cast<int>(hotY);
        image.pixels.resize(static_cast<std::size_t>(side) * side);
        std::size_t source = at + 40;
        for (std::size_t y = side; y-- > 0;) {
            for (std::size_t x = 0; x < side; ++x, source += 4) {
                image.pixels[y * side + x] = in.U32(source);
            }
        }
        images.push_back(std::move(image));
    }
    std::sort(images.begin(), images.end(),
              [](const NativeArrowImage& a, const NativeArrowImage& b) { return a.side < b.side; });
    return images;
}

namespace {

[[nodiscard]] std::vector<std::uint32_t> RasterNative(Rgb ink, int n, int percent,
                                                      const std::vector<NativeArrowImage>& native,
                                                      Rgb nativeFill) {
    // 160 像素画布的 50% 对应系统的 64 像素箭头。
    const double target = n * percent / 125.0;
    const auto found = std::find_if(native.begin(), native.end(), [target](const auto& one) {
        return static_cast<double>(one.side) >= target;
    });
    const NativeArrowImage& a = found != native.end() ? *found : native.back();
    const int pin = ArrowPin(n);
    std::vector<std::uint32_t> canvas(static_cast<std::size_t>(n) * static_cast<std::size_t>(n));
    const bool original = ink == nativeFill;
    const auto source = [&a](int x, int y) {
        return a.pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(a.side) +
                        static_cast<std::size_t>(x)];
    };
    // 换了颜色才重新上色，保留原图的边缘覆盖率；尺寸之间按面积取平均。
    const Rgb rim = TrailContrast(ink) == kWhite ? kWhite : kBlack;
    const int peak = std::max({1, R(nativeFill), G(nativeFill), B(nativeFill)});
    const double step = a.side / target;
    const int ox = pin - Round(a.hotX / step);
    const int oy = pin - Round(a.hotY / step);
    for (int y = std::max(0, oy); y < n && y < oy + target; ++y) {
        for (int x = std::max(0, ox); x < n && x < ox + target; ++x) {
            const double x0 = (x - ox) * step;
            const double y0 = (y - oy) * step;
            const double x1 = std::min(x0 + step, static_cast<double>(a.side));
            const double y1 = std::min(y0 + step, static_cast<double>(a.side));
            double alpha = 0, red = 0, green = 0, blue = 0;
            for (int j = static_cast<int>(y0); j < y1; ++j) {
                for (int i = static_cast<int>(x0); i < x1; ++i) {
                    const std::uint32_t c = source(i, j);
                    const int ca = static_cast<int>(c >> 24);
                    if (ca == 0) continue;
                    const double weight = ca *
                        (std::min(i + 1.0, x1) - std::max(static_cast<double>(i), x0)) *
                        (std::min(j + 1.0, y1) - std::max(static_cast<double>(j), y0));
                    alpha += weight;
                    if (original) {
                        red += weight * R(c);
                        green += weight * G(c);
                        blue += weight * B(c);
                    } else {
                        const double t =
                            std::min(1.0, std::max({R(c), G(c), B(c)}) / static_cast<double>(peak));
                        red += weight * (R(rim) + (R(ink) - R(rim)) * t);
                        green += weight * (G(rim) + (G(ink) - G(rim)) * t);
                        blue += weight * (B(rim) + (B(ink) - B(rim)) * t);
                    }
                }
            }
            const int coverage = std::min(255, Round(alpha / (step * step)));
            if (coverage > 0) {
                canvas[static_cast<std::size_t>(y) * static_cast<std::size_t>(n) +
                       static_cast<std::size_t>(x)] =
                    Pack(coverage, Round(red / alpha), Round(green / alpha), Round(blue / alpha));
            }
        }
    }
    return canvas;
}

using Outline = std::array<PointF, 7>;

template <std::size_t N>
[[nodiscard]] bool Inside(const std::array<PointF, N>& p, PointF at) {
    bool inside = false;
    for (std::size_t i = 0, j = N - 1; i < N; j = i++) {
        if ((p[i].y > at.y) != (p[j].y > at.y) &&
            at.x < (p[j].x - p[i].x) * (at.y - p[i].y) / (p[j].y - p[i].y) + p[i].x) {
            inside = !inside;
        }
    }
    return inside;
}

[[nodiscard]] float EdgeDistance(const Outline& p, PointF at) {
    float best = 1.0e9F;
    for (std::size_t i = 0, j = p.size() - 1; i < p.size(); j = i++) {
        const float dx = p[i].x - p[j].x;
        const float dy = p[i].y - p[j].y;
        const float t = std::clamp(
            ((at.x - p[j].x) * dx + (at.y - p[j].y) * dy) / (dx * dx + dy * dy), 0.0F, 1.0F);
        best = std::min(best, Distance(at, {p[j].x + dx * t, p[j].y + dy * t}));
    }
    return best;
}

// 绕箭尖把轮廓转到箭杆落在 45 度线上，再把两侧成对镜像，保证左右一样锐利。
void Rotate45(Outline& p) {
    const double angle =
        std::numbers::pi / 4 - std::atan2(static_cast<double>(p[3].y + p[4].y),
                                          static_cast<double>(p[3].x + p[4].x));
    const double cosine = std::cos(angle);
    const double sine = std::sin(angle);
    for (std::size_t i = 1; i <= 3; ++i) {
        const PointF a = p[i];
        const PointF b = p[7 - i];
        const auto x = static_cast<float>((a.x * cosine - a.y * sine + b.x * sine + b.y * cosine) / 2);
        const auto y = static_cast<float>((a.x * sine + a.y * cosine + b.x * cosine - b.y * sine) / 2);
        p[i] = {x, y};
        p[7 - i] = {y, x};
    }
}

} // namespace

std::vector<std::uint32_t> RasterArrow(Rgb ink, int n, int percent, ArrowShape shape,
                                       const std::vector<NativeArrowImage>& native,
                                       Rgb nativeFill) {
    if (shape == ArrowShape::Vertical && !native.empty()) {
        return RasterNative(ink, n, percent, native, nativeFill);
    }
    const bool upright = shape == ArrowShape::Vertical || shape == ArrowShape::ClassicVertical;
    const bool crisp = upright || shape == ArrowShape::Sharp45;
    const auto h = static_cast<float>(std::nearbyint(n * percent * 0.004875));
    const float k = static_cast<float>(n * percent) / 6400.0F;
    const float origin = static_cast<float>(ArrowPin(n)) + (crisp ? 0.0F : 0.5F);
    const float width = crisp ? std::clamp(std::nearbyint(h * 0.051F), 0.75F, 4.0F)
                              : std::clamp(0.65F + 0.78F * k, 0.98F, 2.65F);
    const Rgb rim = TrailContrast(ink) == kWhite ? kWhite
                    : crisp || ink == kWhite     ? kBlack
                                                 : Rgb{0x0A0A03};

    Outline p{};
    std::array<PointF, 4> cap{};
    const bool pointed = shape == ArrowShape::Pointed;
    if (crisp) {
        // 描边画在轮廓里面，箭尖因此正好落在热点上。
        const float shelf = upright ? std::nearbyint(0.61F * h) : 0.61F * h;
        p = {{{0, 0}, {0.65F * h, shelf}, {0.375F * h, shelf}, {0.5F * h, 0.926F * h},
              {0.315F * h, h}, {0.19F * h, 0.703F * h}, {0, 0.89F * h}}};
        if (shape == ArrowShape::Sharp45) Rotate45(p);
    } else {
        p = {{{0, 0}, {27.05F, 11.75F}, {17.45F, 14.55F}, {25.65F, 24.05F}, {20.75F, 28.75F},
              {12.45F, 18.95F}, {8.55F, 28.45F}}};
        for (PointF& one : p) one = {one.x * k, one.y * k};
    }
    for (PointF& one : p) one = {origin + one.x, origin + one.y};
    if (pointed) {
        // 只补箭尖缺的那个尖角，其余圆角接头不动。
        const double a = std::atan2(static_cast<double>(p[1].y - p[0].y),
                                    static_cast<double>(p[1].x - p[0].x));
        const double b = std::atan2(static_cast<double>(p[6].y - p[0].y),
                                    static_cast<double>(p[6].x - p[0].x));
        const double w = static_cast<double>(width);
        const double reach = w / std::sin((b - a) * 0.5);
        const auto at = [&p](double dx, double dy) {
            return PointF{p[0].x + static_cast<float>(dx), p[0].y + static_cast<float>(dy)};
        };
        cap = {p[0], at(w * std::sin(a), -w * std::cos(a)),
               at(-reach * std::cos((a + b) * 0.5), -reach * std::sin((a + b) * 0.5)),
               at(-w * std::sin(b), w * std::cos(b))};
    }

    // 每个像素取 8x8 个点：描边和填充各占多少，直接就是覆盖率和混色比例。
    constexpr int kSamples = 8;
    constexpr int kTotal = kSamples * kSamples;
    std::vector<std::uint32_t> pixels(static_cast<std::size_t>(n) * static_cast<std::size_t>(n));
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            const PointF center{static_cast<float>(x) + 0.5F, static_cast<float>(y) + 0.5F};
            // 整个像素都离轮廓很远时不用取 64 个点。
            const float far = EdgeDistance(p, center) - 0.75F;
            int fill = 0;
            int border = 0;
            if (far > width * (pointed ? 4.0F : 1.0F)) {
                if (!Inside(p, center)) continue;
                fill = kTotal;
            } else {
                for (int j = 0; j < kSamples; ++j) {
                    for (int i = 0; i < kSamples; ++i) {
                        const PointF at{
                            static_cast<float>(x) + (static_cast<float>(i) + 0.5F) / kSamples,
                            static_cast<float>(y) + (static_cast<float>(j) + 0.5F) / kSamples};
                        const bool inside = Inside(p, at);
                        const bool near = EdgeDistance(p, at) < width;
                        if (inside && !(crisp && near)) ++fill;
                        else if (inside || (!crisp && near) || (pointed && Inside(cap, at))) ++border;
                    }
                }
            }
            const int hit = fill + border;
            if (hit == 0) continue;
            const auto blend = [&](int a, int b) { return (a * fill + b * border + hit / 2) / hit; };
            pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(n) +
                   static_cast<std::size_t>(x)] =
                Pack((255 * hit + kTotal / 2) / kTotal, blend(R(ink), R(rim)),
                     blend(G(ink), G(rim)), blend(B(ink), B(rim)));
        }
    }
    return pixels;
}

std::vector<std::uint8_t> BuildCursorFile(TrailInk ink, const std::vector<int>& sizes, int percent,
                                          ArrowShape shape,
                                          const std::vector<NativeArrowImage>& native,
                                          Rgb nativeFill) {
    std::vector<std::uint8_t> out;
    const auto u8 = [&out](unsigned v) { out.push_back(static_cast<std::uint8_t>(v & 0xFFU)); };
    const auto u16 = [&u8](unsigned v) { u8(v); u8(v >> 8); };
    const auto u32 = [&u16](unsigned v) { u16(v); u16(v >> 16); };
    const auto pitchOf = [](int n) { return static_cast<unsigned>(4 * ((n + 31) / 32)); };

    u16(0);
    u16(2);
    u16(static_cast<unsigned>(sizes.size()));
    unsigned offset = 6U + 16U * static_cast<unsigned>(sizes.size());
    for (const int n : sizes) {
        const auto side = static_cast<unsigned>(n);
        u8(side);   // 256 按格式写 0，截断后正好是 0
        u8(side);
        u16(ink.invert ? 2U : 0U);
        u16(static_cast<unsigned>(ArrowPin(n)));
        u16(static_cast<unsigned>(ArrowPin(n)));
        const unsigned length = ink.invert ? 48U + 2U * side * pitchOf(n)
                                           : 40U + side * (side * 4U + pitchOf(n));
        u32(length);
        u32(offset);
        offset += length;
    }
    for (const int n : sizes) {
        const auto side = static_cast<std::size_t>(n);
        const std::size_t pitch = pitchOf(n);
        const auto pixels = RasterArrow(ink.color, n, percent, shape, native, nativeFill);
        std::vector<std::uint8_t> mask(pitch * side);
        const auto mark = [&mask, pitch](std::size_t row, std::size_t x) {
            mask[row * pitch + x / 8] = static_cast<std::uint8_t>(mask[row * pitch + x / 8] |
                                                                  (128U >> (x % 8)));
        };
        u32(40);
        u32(static_cast<unsigned>(n));
        u32(static_cast<unsigned>(n) * 2U);
        u16(1);
        u16(ink.invert ? 1U : 32U);
        for (int i = 0; i < 6; ++i) u32(0);
        if (ink.invert) {
            // 单色光标的结果是（背景 AND 掩码）XOR 图像：掩码全 1 保留背景，图像为 1 处反转。
            u32(0);
            u32(0xFFFFFF);
            const auto pin = static_cast<std::size_t>(ArrowPin(n));
            for (std::size_t y = 0; y < side; ++y) {
                for (std::size_t x = 0; x < side; ++x) {
                    if ((pixels[y * side + x] >> 31) != 0 || (x == pin && y == pin)) {
                        mark(side - 1 - y, x);
                    }
                }
            }
            out.insert(out.end(), mask.begin(), mask.end());
            out.insert(out.end(), mask.size(), std::uint8_t{0xFF});
            continue;
        }
        for (std::size_t row = 0; row < side; ++row) {
            for (std::size_t x = 0; x < side; ++x) {
                const std::uint32_t color = pixels[(side - 1 - row) * side + x];
                u32(color);
                if (color == 0) mark(row, x);
            }
        }
        out.insert(out.end(), mask.begin(), mask.end());
    }
    return out;
}

} // namespace windowmark
