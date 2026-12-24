# 2026-12-24 KI-2011：主题规则里的 variant、checked 生效（Claude）

状态：Windows 上测试通过，待 CI 和独立审查。

- 主题里写 `Button { variant = "primary" }`、`CheckBox { checked = true }`，第一帧就有 `.primary`、`:checked` 的样式。以前要等别的原因让样式重算。
- 自定义控件在 `property_changed` 里改自己、父节点或兄弟的状态和样式类，也一样在同一帧生效。
- 改动只在 `src/ui/ui_tree.c`：新函数 `lnv_ui_update_styles_` 代替原来的第 4 步。公共接口不变。没有这类修改时仍然只算一轮。
- 行为变化：主题和控件一直互相改（不会稳定）时，以前停在某个值，现在每帧都要再算，并记一次警告日志，与绑定相同。

登记：KI-2019（内存不足时按钮可能丢掉样式类）。

没有测：macOS、Android、iOS。
