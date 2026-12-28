# 明暗主题

按时间自动切换 Windows 的浅色和深色，也可以随时手动切。默认关闭。

## 使用

托盘右键 → **明暗主题**：

- 启用明暗主题：打开后立刻切到当前时间该有的颜色，之后到点自动切。
- 现在切到深色 / 浅色：手动切一次，功能关着也能用。
- 下一次：显示下次什么时候切。
- 主题设置…：切换方式、时间、地点、范围和快捷键。

默认快捷键是 Win+Ctrl+Shift+D，只在功能打开时注册。手动切换的结果保持到下一次到点，重启 WindowMark 也不变。关机或睡眠错过的切换，回来后几秒内补上。关闭功能不会改回原来的颜色。

## 设置项

| 配置 | 含义 | 默认 |
| --- | --- | --- |
| `theme.enabled` | 总开关 | `false` |
| `theme.mode` | `sun` 日出日落，`fixed` 固定时间，`manual` 只手动 | `sun` |
| `theme.light_at` / `theme.dark_at` | 固定时间方式的两个时刻 | `07:00` / `19:00` |
| `theme.city` | `auto` 按系统时区选，`custom` 用经纬度，或城市名 | `auto` |
| `theme.latitude` / `theme.longitude` | `custom` 时用，北纬和东经为正 | 北京 |
| `theme.sunrise_offset` / `theme.sunset_offset` | 日出日落前后挪多少分钟，负数提前 | `0` |
| `theme.apps` / `theme.system` | 应用窗口；任务栏和开始菜单 | `true` |
| `theme.hotkey` | 留空 = 不用快捷键 | `Ctrl+Shift+Win+D` |

日出日落按 NOAA 的公式在本机计算，误差一两分钟，不联网，也不读系统定位。

## 限制

- PowerToys 的 Light Switch 也开着时，两边会各切各的，请只留一个。WindowMark 会提示，但不会去关它。
- Windows 开着高对比度时不切换。
- 有些程序只在启动时读一次主题，切换后要重开才变色。

## 实现

`WinThemeSwitch` 改 `HKCU\Software\Microsoft\Windows\CurrentVersion\Themes\Personalize` 下的 `AppsUseLightTheme` 和 `SystemUsesLightTheme`，两个都写完再通知窗口。

不用 `HWND_BROADCAST`，因为它逐个窗口等待。资源管理器每个窗口要处理约半秒，开着十几个时最后一个要等 8 秒多，这段时间会半黑半白。现在按窗口所属线程分组并行发送，看得见的先发，看得见的窗口不用再排在后面等。实测全部变完要 3 到 10 秒，取决于开着多少窗口和机器忙不忙。当时没有反应的窗口在 2、5、15、60 秒后补发。

时间表和日出日落在 `src/core/ThemeSchedule.cpp`，不依赖 Windows，测试在 `tests/core_tests.cpp`；切换逻辑的测试在 `tests/theme_tests.cpp`，使用单独的注册表位置，不改本机主题。
