#pragma once

#include "windowmark/core/Types.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <optional>
#include <vector>

namespace windowmark {

// 点到圆角矩形轮廓的有符号距离：轮廓上为 0，里面为负，外面为正。
//
// px、py 是相对矩形中心的坐标。把点折进第一象限，减掉「直边的半长」，剩下的负数说明
// 还落在某条直边上，正数才走到角的那段弧上——两个方向都为正时才需要开方。
//
// 边框的每个像素都要过一遍这个函数（一个窗口三万像素），所以写在头文件里让它内联。
[[nodiscard]] inline float RoundedRectDistance(float px, float py, float halfWidth,
                                               float halfHeight, float radius) {
    const float r =
        std::max(0.0F, std::min(radius, std::min(halfWidth, halfHeight)));
    const float dx = std::fabs(px) - (halfWidth - r);
    const float dy = std::fabs(py) - (halfHeight - r);
    const float ax = std::max(dx, 0.0F);
    const float ay = std::max(dy, 0.0F);
    // 两个短路分支都必须把另一个方向的值带上。只写 ax == 0 就返回 0 会让整条上下边的
    // 距离算成 -radius，覆盖率为负，边框直接消失。
    const float outside = ax == 0.0F ? ay
                        : ay == 0.0F ? ax
                                     : std::sqrt(ax * ax + ay * ay);
    return outside + std::min(std::max(dx, dy), 0.0F) - r;
}

// 环里面那块「肯定没有笔迹」的矩形，从路径矩形的边界往里收多少。
//
// 逐像素算距离场之前先把它挖掉，循环就从整个窗口缩到环那一圈带子——一个 1223x724 的
// 窗口从 88 万像素降到 3 万。挖掉的这块必须整个落在环内侧。
//
// 按「半个线宽」往里收是不够的：那对直边成立，对角不成立。环的内沿在角上是一段半径
// 为 radius - halfStroke 的圆弧，而挖掉的是**直角**矩形，它的角会顶进环带里，把那一
// 段笔迹连着削掉——屏幕上就是圆角内侧缺一块、紧挨着的那一行相对凸出一个小直角。
//
// 直角的角要缩到内沿圆弧的 45 度点上才不会顶出去，那个点比弧的极点近 1 - cos45。
[[nodiscard]] inline float RingHoleInset(float radius, float halfStroke) {
    constexpr float kCornerPull = 0.29289322F;   // 1 - cos(45°)
    const float innerRadius = std::max(0.0F, radius - halfStroke);
    // 末尾那 1 像素是留给抗锯齿过渡带的余量。
    return halfStroke + innerRadius * kCornerPull + 1.0F;
}

// 从 from 里挖掉 hole，返回剩下的部分（最多四块，互不重叠）。
//
// 用矩形分解而不是 GDI 的 Region：边框是四条细带，减法产生的碎片很少，而 Region
// 每次都要跨进 GDI 分配内核对象。这里全是纯算术，可以脱离 Windows 测试。
[[nodiscard]] std::vector<Rect> SubtractRect(const Rect& from, const Rect& hole);

// 把边框环拆成四条互不重叠的边：上、下、左、右。
//
// outer 是边框的外矩形，inner 是它围住的那个洞（也就是窗口自己的边界）。左右两条边
// 只占中间那段高度，不和上下两条在四个角上重叠——重叠会让同一块像素被画两次，半透明
// 色下四个角会明显更深。
[[nodiscard]] std::vector<Rect> BorderRingSegments(const Rect& outer, const Rect& inner);

// 一组矩形减去所有遮挡物，返回还看得见的部分。
//
// 传进来的是「边框可能出现在哪些矩形里」。直角边框传四条边（互不重叠，画的时候直接
// 填满）；圆角边框传整个外矩形一块——角上的弧跨越相邻两条边，而边的直角范围装不下
// 它向内弯的那一段，按四条边裁会把角削平。
[[nodiscard]] std::vector<Rect> ClipSegments(const std::vector<Rect>& segments,
                                             const std::vector<Rect>& occluders);

// 边框环减去所有遮挡物，返回还看得见的段。
//
// 这是整个 Overlay 方案的核心：非激活窗口的边框不再靠 z 序去「排到正确的位置」，而是
// 直接把被上方窗口盖住的那几段**不画**。于是「边框排第几」这个要和整个系统抢一条全局
// 链表的时序问题，变成了「哪几段该画」的纯几何问题——后者不会失败，也没有竞争。
//
// 激活窗口不走这个函数：它的边框完整画、最后画。
[[nodiscard]] std::vector<Rect> VisibleBorderSegments(const Rect& outer, const Rect& inner,
                                                      const std::vector<Rect>& occluders);

// 把线段限制在 bounds 之内，整个落在外面的丢掉。
//
// 和 ClipSegments 正好相反：那个是「减去挡住的」，这个是「只留在框里的」。边框不该
// 越过屏幕/工作区边界时用它——夹取不能直接改边框环的外矩形，因为圆角的路径以那个矩形
// 为基准，改了弧就错位；外矩形保持不动、只限制可见范围，弧才还是原来那条弧。
[[nodiscard]] std::vector<Rect> ClipToBounds(const std::vector<Rect>& segments,
                                             const Rect& bounds);

// 在窗口里某个点上做命中测试，打中了谁。
enum class ProbeHit {
    Self,    // 打中这个窗口自己：它在这里接得住鼠标
    Above,   // 打中 z 序排在它上面的窗口：这个点被别人挡着，说明不了它
    Below,   // 穿过了它，打到它下面的窗口或者桌面
};

// 命中测试打中的那个窗口，相对被测窗口算哪一种。
//
// index 是被测窗口在快照里的位置（从上往下），hitIndex 是打中的窗口的位置，不在快照里就是空。
//
// 不在快照里的一律算 Above（说明不了）。系统的弹出层（输入法切换、开始菜单、托盘溢出）
// 位于普通枚举走不到的层级，会带一张铺满全屏、看不见却接得住鼠标的收起层
// （Shell_InputSwitchDismissOverlay）。把它当成「穿过去了」，底下每个分层窗口都会被误判为
// 透明，被它挡住的窗口边框就整圈画出来（2026-12-22 实测：Claude 前台时点任务栏输入法按钮）。
[[nodiscard]] ProbeHit ClassifyProbe(bool hitNothing, bool hitSelf,
                                     std::optional<std::size_t> hitIndex, std::size_t index);

// 这个窗口鼠标能不能穿过去。能穿过去的不算遮挡物。
//
// 边框的遮挡是 WindowMark 自己用矩形算的，系统说「可见」的窗口一律当成不透明的板子。
// WGestures（鼠标手势）常驻一个铺满全屏、置顶、完全透明的窗口画轨迹——眼睛看不见，系统
// 却说它可见，于是屏幕上所有边框被整圈裁光。
//
// 判据选「鼠标能不能穿过去」而不是「看不看得见」：透明度从外面问不出来，命中测试却问得
// 出来。而且两者在现实里几乎总是一致的——一个铺满全屏、置顶、鼠标又穿不过去的窗口会让
// 整个桌面点不动，只有真锁屏、全屏程序会这样，它们本来就该挡住边框。
//
// 跨进程让鼠标穿透只有两条路，都要求 WS_EX_LAYERED：
//   - 再加 WS_EX_TRANSPARENT：样式位一看便知，不用做命中测试（transparentStyle）
//   - 靠 alpha 为 0 的像素：样式位看不出来，只能靠命中测试。实测两种都会被
//     WindowFromPoint 穿过去（tools/check-transparent-overlay.py）
//
// 判定依次是：
//   1. 用户在 tracking.treat_as_topmost_classes 里点名的——明说了要边框给它让路——算遮挡
//   2. 不是分层窗口——跨进程穿不过去——算遮挡
//   3. 分层 + WS_EX_TRANSPARENT——穿透
//   4. 被禁用的窗口（比如开着模态对话框的主窗口）命中测试本来就会跳过它，测不出东西——算遮挡
//   5. 任何一个探测点打中了它自己——它在那里接得住鼠标——算遮挡
//   6. 有探测点穿过了它——穿透
//   7. 探测点全被上面的窗口挡着，或者一个都没测——说明不了，保守算遮挡
//
// 第 5、6 两条的顺序决定了「部分透明」的窗口怎么算：只要有一处接得住鼠标就算遮挡。
// 录屏软件那种中间透明、四周一圈可见框的选区窗口，四个象限的探测点会打中那圈框。
[[nodiscard]] bool PassesMouseThrough(bool layered, bool transparentStyle, bool enabled,
                                      bool treatAsTopmost, const std::vector<ProbeHit>& probes);

} // namespace windowmark
