#pragma once

#include "WinOverlay.h"

#include "windowmark/core/Interfaces.h"

#include "WinDesktopSnapshot.h"

#include <vector>
#include <windows.h>

namespace windowmark::win {

// 边框后端：不再给每个窗口配一个 HWND 去抢 z 序，而是每块显示器一个透明画布，按当前
// 桌面快照算出该画哪几段线，一次画完。
//
// **Z 序只读，不写。** 这是整个设计的一句话。以前十几个边框窗口各自调 SetWindowPos
// 去精确插进 Windows 的全局 z 序链表，而那条链是全局共享的、任何进程都能改的、调整还
// 会静默失败的（返回 TRUE、GetLastError 为 0、状态纹丝不动）。后一个边框的插入打乱前
// 一个刚排好的位置，窗口越多越乱——「边框不全」「切换时闪一下」都出在这里。
//
// 现在「边框排第几」这个时序问题变成了「哪几段该画」的几何问题：非激活窗口的边框环
// 减去排在它上面的所有窗口，剩下的才画；激活窗口完整画、最后画。几何计算不会失败，
// 也没有竞争。
//
// 唯一还会动 z 序的是 overlay 自己在 topmost 层内挪到末尾（好让菜单、候选框、任务栏
// 压在它上面），那是层内换位，不是「提进层」——后者才是会卡死的那个操作，而 overlay
// 创建时就带 WS_EX_TOPMOST，根本不需要它。
class WinBorderBackend final : public IBorderBackend {
public:
    ~WinBorderBackend() override;

    bool Start(const Settings& settings) override;
    void Apply(const std::vector<BorderModel>& models) override;
    void MoveBorder(WindowId id, const Rect& frame) override;
    void UpdateSettings(const Settings& settings) override;
    // 看门狗的定期一问：卡在「挂起」里出不来就自己恢复。见实现处的注释。
    void HealthTick() override;
    void Stop() noexcept override;

private:
    // fromMove 只用来分类统计：几何事件那条不节流的路，和其余事件走的是同一个函数，
    // 但拖动时前者的调用量是后者的十几倍，混在一起看不出问题在哪。
    void Redraw(bool fromMove = false);

    // 重取一份快照再算一遍，内容没变就不提交。
    //
    // 事件到达的那一刻桌面往往还没稳定：FOREGROUND 先于 z 序调整，最大化和还原的 DWM 边界
    // 落后于窗口矩形，而纯 z 序变化根本不发事件。所以每次事件之后隔 kSettleMs 复查一次，
    // 平时每 kResyncMs 再查一次兜底。
    void Resync();
    void ScheduleSettle();

    // 锁屏期间不画。
    //
    // 那时 GetForegroundWindow() 返回 LockApp.exe，它会以前台窗口的身份混进快照，边框
    // 就画到锁屏界面上去了。而且锁屏后台仍会有窗口在动（播放器、定时刷新的面板），
    // 每一次都白白重画一遍谁也看不见的东西。
    void StartSessionWatch();
    void StopSessionWatch() noexcept;
    static LRESULT CALLBACK SessionProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    Settings settings_;
    std::vector<BorderModel> models_;
    OverlaySet overlays_;
    // 上一帧的桌面快照。几何事件只更新动了的那一个窗口，其余事件让它整份作废。
    DesktopSnapshot snapshot_;
    bool snapshotValid_{false};
    // 每帧都要用，配置变了才重新解析一次。
    std::vector<ShadowInset> shadowInsets_;
    std::vector<std::wstring> treatAsTopmostClasses_;
    HWND sessionWindow_{};
    bool suspended_{false};
    // 上一次确认画布层级的时刻。见 Redraw 里那段注释。
    unsigned long long lastBandCheck_{0};
    // 上一帧画了什么。一样就不必再提交一次——这不是兜底，只是省掉重复工作。
    std::vector<BorderStroke> lastStrokes_;
    bool started_{false};
};

} // namespace windowmark::win
