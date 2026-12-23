# 2026-12-24 KI-2008：应用设的值不再被 Esc 改回去（Claude）

状态：Windows 上测试通过，待 CI 和独立审查。

- 弹层开着或输入框有焦点时，应用改 `selectedIndex`、`text`，按 `Esc` 保留应用的值；以前退回旧值并写回模型。
- 用户正在筛选时应用设值，筛选条件一起清掉，弹层显示全部项目（KI-2003 的后一条）。
- 内存不足时整个值不生效，返回 `LNV_ERR_OUT_OF_MEMORY`，绑定会在下一帧重试。
- 改动只在 `src/ui/widgets/widget_combo_box.c`：`lnv_wcb_keep_text_`、`lnv_wcb_value_set_`。公共接口不变。
- 逐处改坏 13 处，都能被测试发现。

没有测：真实输入法和读屏、macOS、Android、iOS。
