# 2026-12-21 T5-QA-02 — 专业控件第二批（43#3、#8、#11、#12、#14、#15、#17、#18 第二批、#20–#24）

分支：`neon/T5-QA-02-widgets-batch4-p2`（叠在 PR `#374` 分支 `neon/T5-QA-02-widgets-batch4` `9a0bace45` 上）。待审 PR 已满 6/6，先在本地完成验证与提交。

## 修复范围

| 来源 | KI | 文件 | 修复摘要 |
| :--- | :--- | :--- | :--- |
| `43#3` | `KI-1068` | `src/ui/widgets/widget_rich_text.c` | OOM 路径按完整 `count` 释放 `new_spans` 数组 |
| `43#8` | `KI-1069` | `src/ui/widgets/widget_table_view.c`、`widget_combo_box.c` | `set_model` 补齐 `vtbl->size < sizeof(LnvListModelVtbl)` 校验 |
| `43#11` | `KI-1070` | `src/ui/widgets/widget_table_view.c` | `lnv_wtb_on_model_changed_` 处理 `INSERT`/`MOVE`/`REMOVE` 的索引平移与钳位 |
| `43#12` | `KI-1071` | `src/ui/widgets/widget_tree_view.c` | `event_` 与语义回调入口在 `tree_dirty` 时立即重建行表 |
| `43#14` | `KI-1072` | `src/ui/widgets/widget_rich_text.c` | Shift+Left/Right 改用 `lnv_text_prev_grapheme` / `lnv_text_next_grapheme` |
| `43#15` | `KI-1073` | `src/ui/widgets/widget_text_field.c`、`widget_text_area.c` | 外部 `TEXT` 修改及 `TextArea` `set_selection`/`replace_range`/`undo`/`redo` 清空预编辑文本 |
| `43#17` | `KI-1074` | `src/ui/widgets/widget_property_grid.c` | 行重建时按 `editor_prop_id` 追踪或关闭活动编辑器 |
| `43#18` | `KI-1075` | `src/ui/widgets/widget_table_view.c`、`src/ui/ui_semantics.c` | 补齐 `TableView` 虚拟行语义回调；`lnv_ui_semantic_focused` 支持可编辑 `ComboBox` 上报高亮下拉项 |
| `43#20` | `KI-1076` | `src/ui/widgets/widget_text_edit_common.h`、`.c` | 新增 `LNV_TE_MAX_PREEDIT_BYTES = 16384u` 限制预编辑长度 |
| `43#21` | `KI-1077` | `src/ui/widgets/widget_table_view.c` | `set_columns` 与 `set_column_states` 取消进行中的列宽调整/表头拖拽并释放捕获 |
| `43#22` | `KI-1078` | `src/ui/widgets/widget_toast.c` | 超长播报按 UTF-8 码点边界截断至 `LNV_UI_MAX_ANNOUNCE_BYTES` 后发送 |
| `43#23` | `KI-1079` | `src/ui/widgets/widget_property_grid.c` | `lnv_wpg_format_float_roundtrip_` 改用与区域设置无关的 `lnv_format_f64` |
| `43#24` | `KI-1080` | `src/ui/widgets/widget_text_area.c` | 空操作 `splice`/`replace_range`/粘贴跳过撤销记录与 `CHANGE` 派发 |

## PR `#374` 留到 Part 2 的 8 项跟进

| 序号 | KI / 位置 | 修复或登记摘要 |
| :--- | :--- | :--- |
| 1 | `src/ui/widgets/widget_text_field.c` | `lnv_wtf_sem_hit_test_` 在 `layout == NULL` 时复用 `lnv_wtf_hit_test_byte_` 返回最近码点边界；预编辑期间（且已完成测量时）命中可视布局并映射回已提交文本最近边界；密码字段仍返回 `0` |
| 2 | `src/ui/widgets/widget_text_area.c`、`src/ui/ui_internal.h` | 新增 `lnv_text_area_sem_rect_iters_for_test_` 循环迭代计数钩子，在 5000 行文档顶部与底部（`Ctrl+End`）均断言迭代与排版增量 `<= 20` |
| 3 | `src/ui/widgets/widget_property_grid.c` | 新增 `rows_gen`（`lnv_wpg_clear_rows_` 递增），在全部 3 处 `get_value` 回调返回处同时核对 `rows_gen` 与 `reload_gen`，绘制循环增加 `r < st->row_count`；`test_b4_w2_*` GPU 不可用时打印 `[skip]` 并新增 `get_value` 调 `toggle_group` 缩减行数的绘制回归 |
| 4 | `tests/ui/widgets/test_widgets_pro.c` | `43#19` 拆分为 `wheel_y = 0.0f` 与 `wheel_y = NAN` 两次独立断言，并通过父节点冒泡监听核对两者均未被消费（同时核对 `wheel_y = 1.0f` 被消费且步进到 `6.0`） |
| 5 | `docs/known-issues/KI-1102.md` | 登记 `TextField` 在 `maxLength` 已满时撤销纯删除返回 `false` 导致 `undo_pos` 卡住 |
| 6 | `src/ui/widgets/widget_text_field.c` | `lnv_wtf_sem_rects_` 超过 8 个选区矩形时改为 `lnv_mul_overflow_size` + 堆分配回退，双向混排文本不再静默截断 `out_total` |
| 7 | `src/ui/widgets/widget_rich_text.c` | `lnv_wrt_sem_info_` 在 `SELECTABLE == false` 时上报 `has_text_selection = false` 并清零选区范围 |
| 8 | `docs/known-issues/KI-1028.md` | 补充记录 `SpinBox` `value` / `max` 属性写入顺序依赖，留待后续 PR 定案 |

## 验证状态

- `win-msvc-debug`：`ui.pro.*` **76/76** 通过。
- `win-clang-debug`（`-Werror` + `lnv_all_cpp_unity`）：`ui.pro.*` **76/76** 通过。
- WSL `linux-gcc-release`：`ui.pro.*` **76/76** 通过。
- WSL `linux-clang-asan`（ASan+LSan+UBSan `-Werror`，CI `LD_PRELOAD=libvulkan_lvp.so` + `lsan.supp`）：`ui.pro.b4_*` **12/12** 通过（0 错误、0 泄漏）。
- 修复前失败复现（WSL `linux-clang-asan` 逐项验证后恢复）：
  - `PropertyGrid` 绘制重入 `toggle_group`：`SUMMARY: UndefinedBehaviorSanitizer: undefined-behavior widget_property_grid.c:1032:17`（`lnv_wpg_draw_`）；
  - `TextArea` 迭代计数：`test_widgets_pro.c:11113: (it1 - it0) > 0u && (it1 - it0) <= 20u`；
  - `TextField` `layout == NULL` 命中：`test_widgets_pro.c:11133: boff == 11u (0 vs 11)`；
  - `TextField` 预编辑命中：`test_widgets_pro.c:11162: boff == 11u (0 vs 11)`；
  - `TextField` 10 层嵌套 bidi 选区矩形：`test_widgets_pro.c:11201: bidi_total > 8u`；
  - `RichText` `SELECTABLE == false`：`test_widgets_pro.c:11239: !si.has_text_selection`；
  - `SpinBox` `wheel_y = 0.0f / NAN`：`test_widgets_pro.c:11330-11345` 6 项断言全失败。
- `python tools/known_issues.py check`：**319** 条通过。
- `python tools/checks/check_repo.py`：除本机缺失 `LNV_DXC` 的 9 项着色器生成检查外无错误。
