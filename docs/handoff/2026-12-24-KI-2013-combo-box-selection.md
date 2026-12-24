# 2026-12-24 KI-2013、KI-2014、KI-2015：下拉框的 Esc 和两处边界（Claude）

状态：Windows 上测试通过，待 CI 和独立审查。

- **KI-2013**：删掉“`Esc` 要退回的值”的两份副本（打开弹层前、得到焦点前各一份）。选中项和文字只由用户确认或应用改变，`Esc` 只丢掉没有确认的输入、高亮和筛选。
- **KI-2014**：`format_item` 和模型的 `count` 运行期间界面只读，改动返回 `LNV_ERR_PRECONDITION`；模型在其中变化，由此要改的界面（下拉框的行、布局的 `when` 和 `Repeat`、销毁布局实例）排到下一次 `lnv_ui_update`（`src/ui/ui_late.h`）。绑定的模型在 `set` 里换掉项目，不再读到已释放的文字。
- **KI-2015**：应用设 `text` 或 `selectedIndex`，写另一个属性时没有内存，整个值都不生效。
- 改动主要在 `src/ui/widgets/widget_combo_box.c`，另有 `lnv_ui_begin_read_only_`（`ui_internal.h`）。公共函数的签名不变。

## 行为变化

- `Esc` 不再写 `text` 和 `selectedIndex` 属性，也就不会触发绑定写回。以前值相同时也会写一次。
- `lnv_combo_box_set_model`、`set_items`、`set_open` 在布局、绘制期间和 `format_item` 里返回 `LNV_ERR_PRECONDITION`。以前会做一半。`lnv_toast_host_push`、`lnv_spin_box_set_value` 也是，以前返回 `LNV_OK` 而没有做成。`lnv_layout_instance_set_model`、`lnv_layout_apply_patch` 在这时也被拒绝，以前会做一半。

## 已知限制

- 输入框（内部的 `TextField`）更新文字时没有内存，画面上仍是旧文字，直到下一次更新；属性和模型是对的。以前就这样。
- KI-2002、KI-2003 的前一条没有修。
- 绑定的模型在 `set` 里直接改同一个框的 `text` 或 `selectedIndex`，控件不理会：属性是新的，控件是旧的。以前就这样。
- 其他控件的格式化回调还没有这样包住，没有逐个查过。

没有测：真实输入法和读屏、macOS、Android、iOS。
