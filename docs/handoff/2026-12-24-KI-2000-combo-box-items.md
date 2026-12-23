# 2026-12-24 · KI-2000：下拉框的选中项可以先于项目设置

分支 `claude/KI-2000-combo-items`，建在 `claude/KI-394-396-small-fixes`（#456）上。

## 做了什么

- **KI-2000**：`ComboBox` 先有 `selectedIndex` 或 `text`、后有项目时，项目一到就选中。规则写在 `ui_pro.h` 的 `lnv_combo_box_set_model`、`lnv_combo_box_set_items` 和 `docs/known-issues/KI-2000.md`。
- **绑定队列满时**（#456 审查的建议 C1）：模型变化时没有内存把绑定排进队列，下一次更新以前重取所有绑定，会盖掉用户打的字；现在只重取变了的。
- **macOS 上不过的用例** `media.player.output_change_with_a_wrong_header`：2026-12-23 在主线 `f6ea39dc5` 上完整跑了一次 macOS（运行 51324494378），两种配置都只有它不过。文件头把单声道 ALAC 写成两个声道时，macOS 的解码器给两个（内容相同），Windows 的给一个。播放器按解码器的格式走，两边都对；用例写死了一个声道，现在先问解码器。

## 行为变化

- `lnv_combo_box_set_model`：以前总把 `selectedIndex` 写成 -1、把可编辑的文字清空。现在只在旧数据里有选中项时才这样。
- `lnv_combo_box_set_items` 可能因为放不下选中项的文字而返回 `LNV_ERR_OUT_OF_MEMORY`，这时项目已经换成新的。

## 已知限制

- 可编辑、文字不是空的、又和 `selectedIndex` 说的项目不同：以文字为准，`selectedIndex` 保持原值，直到有一次选择。
- 按文字找项目最多看模型的前 262144 行（以前就这样）。
- 清空项目（`set_items(NULL, 0)`、模型变成 0 行）就清掉选中项，再填回来也不恢复；头文件里提醒了不要先清空。
- KI-2001、KI-2002、KI-2003 没有修。

## 测试

Windows 11，Debug，0 失败：

| 组 | 用例数 |
|---|---|
| `lnv_layout_runtime_tests` | 72 |
| `ui.pro.` / `ui.workbench` / `ui.widgets.` | 139 / 122 / 60 |
| `ui.scroll` / `ui.core.` / `ui.text.` | 37 / 33 / 29 |
| `ui.events.` / `ui.semantics` / `ui.binding.` | 19 / 16 / 10 |
| `ui.style` / `ui.layout` / `ui.matrix` | 9 / 8 / 1 |
| `media.player.` | 165 |

新用例在旧代码上失败。逐处改坏 29 处，都被发现。单文件和 C++ 的编译目标通过，GCC 发布配置的警告检查（改动的两个文件）通过。

没有测：真实窗口、真实输入法、读屏软件、Android、iOS。Linux 和 macOS 的结果见 PR。
