#include "windowmark/core/DragGeometry.h"

#include <algorithm>
#include <cstdlib>

namespace windowmark {
namespace {

// 把一维坐标归到 0/1/2 三格之一。左闭右开，超出范围夹到两端。
//
// 用 extent/3 和 extent - extent/3 划界而不是先算格宽再乘：整数除法的余数落在中间格，
// 三格加起来正好是 extent，不会因为舍入丢掉或重复一两个像素。
[[nodiscard]] int Band(int value, int start, int extent) {
    if (extent <= 0) return 1;
    const int offset = value - start;
    if (offset < extent / 3) return 0;
    if (offset < extent - extent / 3) return 1;
    return 2;
}

} // namespace

DragEdges HitZone(const Rect& frame, int x, int y) {
    const int col = Band(x, frame.left, frame.width());
    const int row = Band(y, frame.top, frame.height());

    if (col == 1 && row == 1) return DragEdges{true, true, true, true};

    DragEdges edges;
    edges.left = col == 0;
    edges.right = col == 2;
    edges.top = row == 0;
    edges.bottom = row == 2;
    return edges;
}

Rect ApplyDrag(const Rect& start, const DragEdges& edges, int dx, int dy, int minWidth,
               int minHeight) {
    if (edges.IsMove()) {
        return Rect{start.left + dx, start.top + dy, start.right + dx, start.bottom + dy};
    }

    Rect out = start;
    if (edges.left) out.left = start.left + dx;
    if (edges.right) out.right = start.right + dx;
    if (edges.top) out.top = start.top + dy;
    if (edges.bottom) out.bottom = start.bottom + dy;

    // 夹到下限时，动的是被拖的那条边，对面那条始终保持不动。没有这一段，用力拖过头
    // 会把窗口拉成一条线甚至左右反转——而那只在拖得够猛时才出现，手工测试最容易漏。
    const int minW = std::max(1, minWidth);
    const int minH = std::max(1, minHeight);
    if (out.right - out.left < minW) {
        if (edges.left) {
            out.left = out.right - minW;
        } else {
            out.right = out.left + minW;
        }
    }
    if (out.bottom - out.top < minH) {
        if (edges.top) {
            out.top = out.bottom - minH;
        } else {
            out.bottom = out.top + minH;
        }
    }
    return out;
}

bool IsTap(int dx, int dy, int slop) {
    const int limit = std::max(0, slop);
    return std::abs(dx) <= limit && std::abs(dy) <= limit;
}

Rect CenterInWorkArea(const Rect& frame, const Rect& work) {
    const int w = frame.width();
    const int h = frame.height();
    const int left = work.left + (work.width() - w) / 2;
    const int top = std::max(work.top, work.top + (work.height() - h) / 2);
    return Rect{left, top, left + w, top + h};
}

RevealEdge RevealEdgeAt(const Rect& monitor, const Rect& work, int y) {
    constexpr int band = 8;
    if (y < monitor.top || y >= monitor.bottom) return RevealEdge::None;
    if (y >= monitor.bottom - band || (y >= work.bottom - band && y < work.bottom))
        return RevealEdge::Bottom;
    if (y < monitor.top + band || (y >= work.top && y < work.top + band))
        return RevealEdge::Top;
    return RevealEdge::None;
}

RevealEdge EdgeHover::Sample(WindowId window, const Rect& monitor, const Rect& work,
                             int x, int y, std::uint64_t nowMs, int dwellMs) {
    const bool sameScreen = monitor_.left == monitor.left && monitor_.top == monitor.top &&
                            monitor_.right == monitor.right && monitor_.bottom == monitor.bottom;
    const auto edge = RevealEdgeAt(monitor, work, y);
    const auto previous = RevealEdgeAt(monitor, work, lastY_);
    const bool toward = (edge == RevealEdge::Bottom && y > lastY_) ||
                        (edge == RevealEdge::Top && y < lastY_);
    const bool changed = window_ != window;
    const bool moved = x != lastX_ || y != lastY_;
    window_ = window;
    monitor_ = monitor;
    lastX_ = x;
    lastY_ = y;

    if (!sameScreen || !window || edge == RevealEdge::None) {
        pending_ = RevealEdge::None;
        return RevealEdge::None;
    }
    if (edge != previous || changed) {
        // 沿边横移到另一个窗口也能触发。指针静止时若有新窗口盖上来，取消原来的停留。
        const bool entered = edge != previous ? toward : moved;
        pending_ = entered ? edge : RevealEdge::None;
        since_ = nowMs;
    }
    if (pending_ == RevealEdge::None || nowMs - since_ < static_cast<std::uint64_t>(dwellMs)) return RevealEdge::None;
    pending_ = RevealEdge::None;
    return edge;
}

int RevealOffset(const Rect& visible, const Rect& monitor, const Rect& work, int cursorX,
                 RevealEdge edge) {
    if (cursorX < visible.left || cursorX >= visible.right ||
        visible.top >= work.bottom || visible.bottom <= work.top || visible.height() <= 0 ||
        (visible.left <= monitor.left && visible.right >= monitor.right &&
         visible.top <= monitor.top && visible.bottom >= monitor.bottom)) return 0;
    if (edge == RevealEdge::Bottom && visible.bottom > work.bottom)
        return work.bottom - visible.bottom;
    if (edge == RevealEdge::Top && visible.top < work.top)
        return work.top - visible.top;
    return 0;
}

Rect SwapAxes(const Rect& rect) {
    return {rect.top, rect.left, rect.bottom, rect.right};
}

int AbsolutePush::Direction(int pos, int begin, int end) {
    // 缩放映射可能差一个像素。正值对应窗口右移或下移。
    if (pos < begin || pos >= end) return 0;
    if (pos < begin + 2) return 1;
    return pos >= end - 2 ? -1 : 0;
}

void AbsolutePush::Enter(int direction, std::uint64_t now) {
    if (direction == direction_) return;
    direction_ = direction;
    start_ = now;
    last_ = now + 120;
    fraction_ = 0;
}

int AbsolutePush::Tick(int direction, int sensitivity, std::uint64_t now) {
    // 失去输入、目标阻塞或会话长时间挂起后，不追补历史位移。
    if (direction != direction_ || now - start_ > 8000 || now > last_ + 750) {
        *this = {};
        return 0;
    }
    if (!direction_ || now <= last_) return 0;
    const int ms = static_cast<int>(std::min<std::uint64_t>(now - last_, 64));
    last_ = now;
    // 100% 时每秒 400 像素。保留余数，低速时也能移动。
    fraction_ += ms * std::clamp(sensitivity, 10, 300) * 4;
    const int step = fraction_ / 1000;
    fraction_ %= 1000;
    return direction_ * step;
}

void EdgePush::Add(int pos, int begin, int end, int delta, int percent) {
    const bool towardStart = pos == begin && delta <= 0;
    const bool towardEnd = pos == end - 1 && delta >= 0;
    if (end <= begin || (!towardStart && !towardEnd)) {
        scaled_ = 0;
        return;
    }
    if ((scaled_ > 0 && pos != begin) || (scaled_ < 0 && pos != end - 1)) scaled_ = 0;
    // 相对位移与移窗方向相反。异常大的单帧输入最多移动一屏。
    const std::int64_t limit = static_cast<std::int64_t>(end - begin) * 100;
    scaled_ = std::clamp(scaled_ - static_cast<std::int64_t>(delta) * percent, -limit, limit);
}

int EdgePush::Take(int pos, int begin, int end) {
    if ((scaled_ > 0 && pos != begin) || (scaled_ < 0 && pos != end - 1)) scaled_ = 0;
    const int pixels = static_cast<int>(scaled_ / 100);
    scaled_ %= 100;
    return pixels;
}

int EdgePush::Step(int actual, int movement, int remaining, std::uint64_t nowMs) {
    if (!movement || !remaining) return 0;
    // 目标进程可能把物理坐标舍入到逻辑像素。单次误差不能反复累加到下一帧。
    // 换方向、停顿或窗口被外部挪走时，重新采用当前的实测坐标。
    const int error = requested_ - actual;
    const bool continuing = lastMovement_ && (lastMovement_ > 0) == (movement > 0) &&
                            nowMs - lastStep_ <= 250 && error >= -1 && error <= 1;
    const int step = LimitPush(movement + (continuing ? error : 0), remaining);
    requested_ = actual + step;
    lastMovement_ = movement;
    lastStep_ = nowMs;
    return step;
}

int LimitPush(int movement, int remaining) {
    return std::clamp(movement, std::min(0, remaining), std::max(0, remaining));
}

} // namespace windowmark
