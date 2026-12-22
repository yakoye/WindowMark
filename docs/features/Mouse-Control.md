# 鼠标控制

适用于 WindowMark 0.6.5。独立于窗口拖动、窗口书签、输入法占位等模块，无需安装 AutoHotkey。

## 使用

托盘右键 → 鼠标控制：

- 滚轮调节：点击启用/关闭。
- 指针调节：点击启用/关闭。
- 鼠标设置…：在一个面板中调整两项参数，也可分别开关。

- 鼠标拖尾：开关尾线和同色箭头。

三项默认关闭。子项启用时对应打勾，任意子项实际运行时父级鼠标控制打勾。主面板提供鼠标控制按钮。

滚轮默认 50 毫秒，觉得快可用 80 或 100；可设 1–1000。上下左右四个方向各自计时，首次及方向切换立即响应；持续滚动只以已放行时间为基准，避免全部被吞掉。不超过一格的事件直接限频放行，保留精细滚动；多格事件在回调结束后规范化为一格，过期 250 毫秒不补发。垂直滚轮、水平滚轮都处理；Ctrl、Shift 状态保持原样。因此启用时也会影响 Ctrl+滚轮缩放。此设置作用于当前桌面可监听的全部滚轮，不按硬件或 ToDesk 进程区分。

指针速度范围 1–20，10 为预设值。它调整 Windows 原生指针速度，可能同时影响本地鼠标。ToDesk 如果直接发送绝对坐标，指针移动可能不经过 Windows 速度设置，需要手机实测；不承诺改变远程端的绝对坐标映射。

## 保存与恢复

配置保存在主 EXE 同目录的 settings.conf：

```ini
mouse.wheel_enabled=false
mouse.wheel_interval_ms=50
mouse.pointer_enabled=false
mouse.pointer_speed=10
```

参数保存后立即生效，两个开关互不依赖。开启指针调节前，程序将原速度和应用速度原子记录到同目录 mouse-speed.restore；关闭或正常退出时恢复原值。异常退出时该记录留到下次启动恢复。若系统速度已被用户或别的软件改过，恢复时不覆盖新的值。无法读取有效恢复记录会显示错误，保留原件，不猜测原速度。

滚轮钩子运行于独立消息线程，回调内部不调用 SendInput。处理第三方模拟输入，仅跳过本模块标记的重发事件；队列投递失败时放行原始事件，异步重发失败时解除监听并提示。已经拦截的单个多格事件无法在事后还原，不会因此继续吞后续滚轮。启动和退出等待有界；退出先解除监听，再等待线程，迟退出线程仅持有独立共享状态。受保护桌面、权限较高应用或远程工具绕过普通输入链的情况，不能仅凭核心测试保证拦截有效。无需修改系统滚动行数或全局输入法配置。

## 构建标识

主面板标题、托盘悬停提示和关于窗口按「0.6.5 · 7 位 Git 提交号 · 构建时间」显示。文件属性的数值版本为 0.6.5；重复编译同一提交的时间不同，用于区分实际产物。

## 实现依据

- [Windows 指针速度接口](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-systemparametersinfow)
- [低级鼠标事件](https://learn.microsoft.com/en-us/windows/win32/api/winuser/ns-winuser-msllhookstruct)

真实手机 ToDesk 和 M720 的使用效果仍需设备链路验收；自动测试不会冒充该场景已验证。

## 鼠标拖尾

算法移植自独立小工具「丝线指针」（SilkPointer 2.8），在 `src/core/PointerTrail.cpp`，窗口和系统光标在 `src/platform/windows/WinPointerTrail.cpp`。

| 键 | 默认 | 说明 |
|---|---|---|
| `mouse.trail_enabled` | false | 总开关 |
| `mouse.trail_color` | system | `system`（辅助功能里的指针颜色）/ `blue` / `cyan` / `rose` / `purple` / `orange` / `red` / `white` / `black` / `invert`，或 `#RRGGBB` |
| `mouse.trail_arrow` | true | 箭头换成同色；false 只画尾线，不动系统箭头 |
| `mouse.trail_arrow_shape` | vertical | `vertical` / `diagonal` / `sharp45` / `pointed` / `classic-vertical` |
| `mouse.trail_arrow_size` | 50 | 百分比，25–150 |

- 尾线在单独的线程里画，每 8 毫秒一帧。静止时降到 16 毫秒查一次位置，指针隐藏时降到 60 毫秒。
- 替换箭头是全系统的改动。替换前先在程序目录写 `pointer-arrow.restore`，恢复成功后删除；异常退出时这个文件会留下，下次启动据此恢复。
- 只替换普通箭头，文本光标、手形和等待圈不变。
- 独立版「丝线指针」在运行时不启用，先从它的托盘菜单退出。
- 远程桌面和截图里可能看不到尾线，取决于远程工具是否采集分层窗口。
