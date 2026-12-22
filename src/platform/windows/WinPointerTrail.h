#pragma once

#include "windowmark/core/PointerTrail.h"
#include "windowmark/core/Settings.h"

#include <windows.h>

#include <filesystem>
#include <string>
#include <thread>

namespace windowmark::win {

// 鼠标拖尾：一条跟着指针走的尾线，外加一个同色的系统箭头。
//
// 尾线在自己的线程里画：界面线程会被对话框、边框重画占住，那时尾线会一顿一顿。窗口是透明、
// 穿透、不抢焦点的分层窗口，类名以 WindowMark. 开头，因此边框的遮挡计算会自动跳过它。
//
// 箭头用 SetSystemCursor 替换，这是全系统、进程退出后仍然有效的改动。替换前先在数据目录写
// 一个标记文件，恢复成功才删；上次没来得及恢复的，下次启动由 Recover 补上。
class WinPointerTrail {
public:
    // cache 放生成的 .cur 文件，丢了会重新生成。
    WinPointerTrail(std::filesystem::path dataDirectory)
        : marker_(dataDirectory / L"pointer-arrow.restore"),
          cache_(dataDirectory / L".runtime" / L"Cursors") {}
    ~WinPointerTrail() { Stop(); }
    WinPointerTrail(const WinPointerTrail&) = delete;
    WinPointerTrail& operator=(const WinPointerTrail&) = delete;

    bool Apply(const PointerTrailSettings& settings, std::wstring& error);
    bool Recover(std::wstring& error);
    void Stop() noexcept;
    [[nodiscard]] bool Active() const noexcept { return worker_.joinable(); }

private:
    bool ReplaceArrow(TrailInk ink, const PointerTrailSettings& settings, Rgb systemColor,
                      std::wstring& error);
    bool RestoreArrow() noexcept;

    std::filesystem::path marker_;
    std::filesystem::path cache_;
    PointerTrailSettings applied_;
    std::thread worker_;
    HANDLE stop_{};
    bool arrowReplaced_{false};
};

} // namespace windowmark::win
