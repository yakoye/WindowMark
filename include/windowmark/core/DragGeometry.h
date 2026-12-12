#pragma once

#include "windowmark/core/Types.h"

namespace windowmark {

// 拖动改变窗口矩形的哪几条边。四条全为真 = 移动（整体平移）。
struct DragEdges {
    bool left{};
    bool top{};
    bool right{};
    bool bottom{};

    [[nodiscard]] bool IsMove() const { return left && top && right && bottom; }
    [[nodiscard]] bool None() const { return !left && !top && !right && !bottom; }
};

// 鼠标按下的位置落在窗口的哪一格。九宫格 1:1:1 等分，正中间返回「移动」——否则在窗口
// 中间按下右键将无事可做。
//
// 格线归属：左闭右开。窗口宽 300 时，x=100 属于中间列而不是左列。这个约定必须稳定，
// off-by-one 会让某一列的行为随窗口尺寸漂移，而那种 bug 靠肉眼几乎发现不了。
[[nodiscard]] DragEdges HitZone(const Rect& frame, int x, int y);

// 起始矩形 + 光标位移 -> 新矩形。
//
// 缩放受 minWidth / minHeight 限制：到达下限后继续拖不再改变尺寸，被拖的那条边停住，
// 对面那条边始终不动。没有这个夹取，窗口会被拖成一条线甚至左右反转。
// 移动不受限制——把窗口拖出屏幕是用户的自由，Windows 自己也允许。
[[nodiscard]] Rect ApplyDrag(const Rect& start, const DragEdges& edges, int dx, int dy,
                             int minWidth, int minHeight);

// 按下到松开几乎没动 = 单击，不是拖动。slop 是允许的抖动，单位像素，两个方向分别判断。
//
// 只看位移不看时间：按住修饰键瞄准、犹豫两秒再松手，仍然是一次单击。加时限只会让慢的人
// 得不到反应，而他们恰恰是最需要这个手势的人。
[[nodiscard]] bool IsTap(int dx, int dy, int slop);

// 把窗口摆到工作区正中，尺寸不变。
//
// 纵向夹到 work.top：窗口比工作区高时，居中会把标题栏顶出屏幕外，那正好毁掉这个手势要
// 解决的问题——够不着标题栏。横向不夹，比工作区宽的窗口左右均等溢出，两边都还够得着。
[[nodiscard]] Rect CenterInWorkArea(const Rect& frame, const Rect& work);

enum class RevealEdge { None, Top, Bottom };

[[nodiscard]] RevealEdge RevealEdgeAt(const Rect& monitor, const Rect& work, int y);

// 屏内不查询窗口。进入边缘后，停留时间只算在实际命中的同一窗口上。
class EdgeHover {
public:
    [[nodiscard]] RevealEdge Sample(WindowId window, const Rect& monitor, const Rect& work,
                                    int x, int y, std::uint64_t nowMs, int dwellMs = 250);
private:
    WindowId window_{};
    Rect monitor_{};
    int lastX_{};
    int lastY_{};
    RevealEdge pending_{RevealEdge::None};
    std::uint64_t since_{};
};

// 按可见边界计算位移，保留原始窗口的不可见边框和尺寸。
[[nodiscard]] int RevealOffset(const Rect& visible, const Rect& monitor, const Rect& work,
                               int cursorX, RevealEdge edge);

// 交换坐标轴后，左右沿与上下沿使用完全相同的越界规则。
[[nodiscard]] Rect SwapAxes(const Rect& rect);

// 绝对坐标设备没有越过边界的位移。到边后短暂确认，再按时间平移。
class AbsolutePush {
public:
    [[nodiscard]] static int Direction(int pos, int begin, int end);
    void Enter(int direction, std::uint64_t now);
    [[nodiscard]] int Tick(int direction, int sensitivity, std::uint64_t now);
    [[nodiscard]] bool Active() const { return direction_ != 0; }
private:
    int direction_{};
    int fraction_{};
    std::uint64_t start_{};
    std::uint64_t last_{};
};

// 原始相对位移按百分比换算，保留不足一像素的余数。每帧合并同轴输入。
class EdgePush {
public:
    void Add(int pos, int begin, int end, int delta, int percent);
    [[nodiscard]] int Take(int pos, int begin, int end);
    // 用上一帧请求坐标消化跨 DPI 回读的 1px 舍入差，停手时不会主动补移动。
    [[nodiscard]] int Step(int actual, int movement, int remaining, std::uint64_t nowMs);
    [[nodiscard]] bool Pending() const { return scaled_ >= 100 || scaled_ <= -100; }
private:
    std::int64_t scaled_{};
    int requested_{};
    int lastMovement_{};
    std::uint64_t lastStep_{};
};

[[nodiscard]] int LimitPush(int movement, int remaining);

// 只在指针所在的行、列往外探一个像素。错位屏幕相接的部分让出跨屏通道。
template<class HasDisplay>
void RespectDisplaySeams(const Rect& screen, int x, int y, int& dx, int& dy, HasDisplay hasDisplay) {
    const int outsideX = dx > 0 ? screen.left - 1 : screen.right;
    const int outsideY = dy > 0 ? screen.top - 1 : screen.bottom;
    if (dx && hasDisplay(outsideX, y)) dx = 0;
    if (dy && hasDisplay(x, outsideY)) dy = 0;
    if (dx && dy && hasDisplay(outsideX, outsideY)) dx = dy = 0;
}

} // namespace windowmark
