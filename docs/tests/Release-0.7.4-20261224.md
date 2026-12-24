# WindowMark 0.7.4 发布验收

2026-12-24，代码提交 `519b321`，构建时间 13:26:40（UTC+9）。后续发布提交只更新文档。单文件 `WindowMark.exe` 共 3,024,384 字节，SHA-256 为 `57C1991F68A243A15848BD933D9B2B3FF0E4BC322B444486F5104E6D7A092583`。

## 自动检查

- x64 Release 构建日志未检出警告或错误。8 组 CTest、17 项单文件验收通过。58 项输入法相关 Python 测试通过，其中 15 项因缺少专用测试程序跳过。
- 边框测试覆盖矩形区域、圆角区域、声明不要圆角、关闭系统外框渲染、分层窗口，以及关掉 `border.follow_square_windows` 的情况。

## 实机检查

- Windows 11 两台机器用本次发布的文件升级并正常重启，输入法占位接上任务栏，零恢复失败。配置原有的值未变，只补写了新配置项。
- 运行中的 0.7.4 给自建的直角窗口画直角边框，给普通窗口画圆角边框，截图核对过四个角。
- 用同一份判断代码检查两台机器上当时打开的窗口，只有 Teledyne PCIe Protocol Analysis 被判为直角。该软件在升级后处于最小化，未截到它的边框。
- 本版未在 Windows 10 上重测。直角判断在 Windows 10 上不启用。

## 已知问题

- [#1](https://github.com/yakoye/WindowMark/issues/1) 退出后原窗口阴影消失，尚未复现，继续跟踪。

对发布文件运行 `python -X utf8 tools/test-single-exe.py --exe dist/v0.7.4/WindowMark.exe` 可以核对。
