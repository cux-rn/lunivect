# 2026-12-23 · T5-OPUS-G 第 1 步：滚轮（Claude）

分支 `claude/T5-OPUS-G-wheel`，设计见 `RFC-0037` §2。

## 做了什么

- 滚轮事件带上 `wheel_unit_dip`（一格等于多少 DIP，按系统设置换算）和 `wheel_flags`（`LNV_WHEEL_PRECISE`：触控板）。放在原来的填充字节里，`LnvEvent` 仍是 72 字节。
- Windows 按系统设置的行数、字符数或整屏滚动（`KI-312`）。
- macOS 和 Wayland：方向以系统给出的增量为准，触控板 1:1 跟手（`KI-311`）。
- 所有可滚动控件改用同一个函数 `lnv_uiev_wheel_delta_`，不再各自乘 48。
- `Shift` + 滚轮横向滚动；`TextArea` 支持横向滚动，并按文字的行高滚动；`SpinBox` 把触控板的小增量攒满一格才走一步。

## 注意

- 程序自己构造滚轮事件时只填 `wheel_x/y` 也可以，一格按 48 DIP 计。
- 触控板靠“增量不是整数”判断，SDL 不提供设备种类。高分辨率滚轮也会被当成触控板，以后不做平滑动画，这是有意的。

## 状态

- 测试：`platform.host.wheel_units`、`ui.events.wheel_distance`，以及 `SpinBox` 和 SDL 事件测试里新增的检查。
- 未在 macOS、Wayland 和真实触控板上测试。

## 下一步

`RFC-0037` §3 起：`ui_scroll.c`（弹簧）、`smoothScroll`、`ScrollView` 的滚动条、`contentInsets`，然后是网格。
