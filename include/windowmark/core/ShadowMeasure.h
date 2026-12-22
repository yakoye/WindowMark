#pragma once

#include <cstddef>
#include <cstdint>

namespace windowmark {

// 自绘阴影四边各有多厚，单位是所测位图的像素。
struct ShadowMargins {
    int left{};
    int top{};
    int right{};
    int bottom{};
    friend bool operator==(const ShadowMargins&, const ShadowMargins&) = default;
};

enum class ShadowVerdict {
    Found,     // 四边都量到了，margins 可用
    None,      // 内容一直画到窗口边缘，没有阴影
    Unknown,   // 说不准：还没画出来、内容本身是黑的、几处量出来不一致
};

struct ShadowReading {
    ShadowVerdict verdict{ShadowVerdict::Unknown};
    ShadowMargins margins{};
};

// 从一张「合成到纯黑底上」的窗口截图里量出自绘阴影的厚度。
//
// 用 UpdateLayeredWindow 画自己的窗口（Chatterfly 设置页、不少输入法面板）把阴影画在窗口
// 矩形里，系统报的各种边界都含着那一圈。PrintWindow 抓得到它的内容，但透明度已经丢了：
// 预乘过的像素直接盖在黑底上，于是阴影几乎全黑，看得见的界面从某个像素起突然亮起来。
// 找的就是这个跳变。Chatterfly 实测阴影最亮处是 3/255，界面边缘第一个像素是 221/255。
//
// 每条边在中段取五个位置往里扫，至少四处一致才算数；四边都有、且左右一样厚才报 Found。
// 宁可说不准也不乱收：说不准只是维持原样，收错了边框会画进窗口里面。
//
// pixels 是从上往下的 32 位 BGRA，strideInPixels 是一行的像素数，reach 是最多往里找多深。
[[nodiscard]] ShadowReading MeasureShadowOnBlack(const std::uint32_t* pixels, int width,
                                                 int height, std::size_t strideInPixels,
                                                 int reach);

} // namespace windowmark
