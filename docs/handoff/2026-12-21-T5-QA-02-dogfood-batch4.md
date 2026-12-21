# 2026-12-21 — `T5-QA-02`：按文档试用卡点、元数据与文档补齐（Batch 4 `47-dogfood`）

- 分支：`neon/T5-QA-02-dogfood-batch4`（叠加于 `neon/T5-QA-02-api-prefreeze` `5a64860e9`）
- 状态：`in progress`（待开 PR，待审名额 6/6 已满）
- 关联 KI：`KI-1094`（已解决）

## 完成范围

对照 `47-dogfood` 分诊清单全部冻结前建议（第 1–7 项）：

1. **`TableView` / `TreeView` 事件参数与 schema 一致（`KI-1094`）**：
   - 先补失败测试 `ui.pro.table_and_tree_event_args`（修复前实测失败 **16** 项断言），确认 `onSelectionChange` 与 `onItemActivate` 传入 `NULL`。
   - `TableView`：`onSelectionChange` 传 `LnvListSelectionEventArgs{primary_selected, selected_count}`，`onItemActivate`（Enter）传 `LnvListItemEventArgs{cur, row_key}`。
   - `TreeView`：`onSelectionChange` 传 `LnvListSelectionEventArgs{visible_index_or_NO_INDEX, selected_count}`，`onItemActivate`（Enter）传 `LnvListItemEventArgs{visible_index, node_id}`。
   - `metadata/widgets/TableView.json`、`TreeView.json`、`MenuItem.json` 同步声明 `args` 与准确说明（如 Enter 激活、`command` 自动同步快捷键文本）。
   - `metagen.py`：`events.schema.json` 新增 `argsByWidget`；`docs/api/widgets/<Widget>.md` 事件表新增 `Args` 列；`docs/api/widgets/README.md` 与 `SKILL.md` §9 新增注册组列（修复 `Tooltip` 大小写映射）。
2. **`ui_widgets.h` 枚举值常量、既有 C 枚举对齐与属性尾注释（裁定 1 定案）**：
   - 每个 `LNV_PROP_*` 尾注 `/* <Type> · <Owner1>, <Owner2> */`；与既有公共 C 枚举同概念的 9 个属性追加 `; values: <EnumType>` 并直接复用既有常量，不再重复生成 `LNV_PROP_*_<VALUE>`。
   - 已核对持久化格式：`specs/lnvlb-format.md:71` 的 `VALP` `7 (ENUM)` 存储 `u32 value_name_str_idx`（按值名重映射，不存序数），`DockSpace` JSON 亦无文本枚举序数，调整冻结前序数安全。
   - 10 个复用既有 C 枚举的属性对照表（其余 17 个无对应 C 枚举的枚举属性继续生成 `LNV_PROP_<FULL_PROP>_<VALUE>`；`sampling` 复用 `render2d.h` 的 `LnvCanvasSampling`）：
     | 属性 | 复用 C 枚举（头文件） | 对齐/别名说明 |
     |---|---|---|
     | `accessibleLiveRegion` | `LnvLiveRegion`（`ui.h`：`LNV_LIVE_OFF=0..ASSERTIVE=2`） | 原已对齐 |
     | `cursor` | `LnvSystemCursor`（`core/event.h`：`LNV_CURSOR_DEFAULT=0..HIDDEN=12`） | 原已对齐 |
     | `direction` | `LnvTextDirection`（`text.h`：`AUTO=0, LTR=1, RTL=2`） | `inherit=0` 为 `AUTO` 语义别名 |
     | `fontStyle` | `LnvFontStyle`（`text.h`：`NORMAL=0, ITALIC=1, OBLIQUE=2`） | 原已对齐 |
     | `sampling` | `LnvCanvasSampling`（`render2d.h`：`LINEAR=0, NEAREST=1`） | 原已对齐（Round 046 复审移除重复的 `LNV_PROP_SAMPLING_*`） |
     | `severity` | `LnvToastSeverity`（`ui_pro.h`：`LNV_TOAST_INFO=0..ERROR=3`） | 原已对齐；`ui_widgets.h` 仅写尾注不反向 `#include ui_pro.h` |
     | `textAlign` | `LnvTextAlign`（`text.h`：`START=0, END=1, LEFT=2, RIGHT=3, CENTER=4`） | **已重排** `Text.json`：`left=2, right=3, center=4, justify=5`（`text.h` 无 `JUSTIFY`，`widget_basic.c` 暂回退 `START`）；`LnvUiTextParams_` 内部序数保持不变以保护 `memset` 默认值 |
     | `textOverflow` | `LnvTextOverflow`（`text.h`：`CLIP=0, ELLIPSIS=1`） | 原已对齐 |
     | `textWrap` | `LnvTextWrap`（`text.h`：`WORD=0, CHAR=1, NONE=2`） | **已重排** `Text.json`；`widget_basic.c` 转为 `LnvUiTextParams_` 内部序数 |
     | `windowChrome` | `LnvWindowHit`（`core/event.h`：`CLIENT=0..CLOSE=4`） | `none=0` 为 `CLIENT` 语义别名 |
   - `specs/abi-1.0.json` 以 `#377`（`4ab5a2e13`，1017 项 `stable_constants`）为底，删除原本混入的 7 项实验性 `VideoView` 常量（`LNV_WIDGET_VIDEO_VIEW`、`LNV_PROP_SAMPLING`、`LNV_PROP_SHOW_SUBTITLES`、`LNV_PROP_SUBTITLE_*`），仅增补 60 项归属稳定控件的枚举值常量（总计 **1070** 项；不含实验性控件、移动端事件、GLES3 等）。`tools/checks/check_abi.py` 的 `find_experimental_only_widget_constants` 覆盖 `LNV_WIDGET_*`、`LNV_PROP_*`、`LNV_UI_EVENT_*` 与 `LNV_ROLE_*`（含子角色），并同时接入 `--check`、`check_repo_abi` 与 `--update-additive`（附 `test_violation_6_experimental_widget_constants_rejected` 自测）。
3. **`tools/metagen/skill_rules.md` 与 `SKILL.md`**：
   - 删除过时的 "`TreeView` 未实现" 行，标明 `MenuBar`/`ToolBar`/`StatusBar` 属 `RFC-0028`（`T5-WB-02`–`03`，尚未实现）。
   - 写明 `LNV_WIDGETS_PRO`（9 个控件）与 `#include "lunivect/ui_pro.h"`、菜单 `LNV_PROP_COMMAND` 自动同步快捷键。
   - Pattern C 改用 `lnv_app_set_theme(app, theme)` 并说明 `lnv_ui_set_theme` 在 `LnvApp` 下会被系统偏好覆盖。
   - 最小示例启用 `LNV_CONTEXT_JOB_THREADS`；`Dock.side` 示例消除魔数（改用 `LNV_PROP_DOCK_SIDE_LEFT`/`FILL`）。
   - 规则 3 补回调内错误处理原则；规则 4 修正 `*_desc_default()` / `*_init()` 与 `lnv_widget_callbacks_init()` 表述。
4. **公共头文件文档与便捷内联函数**：
   - `core/context.h:28` 移除错误的 `(App sets this)` 注释；`core/fs.h` 注明 1.0 无目录枚举。
   - `ui.h`：`LNV_WIDGETS_PRO` 列全 9 个控件；`lnv_node_set` `@return` 补"属性不适用于该控件"；`lnv_ui_set_theme` 补 `LnvApp` 覆盖提示；新增 `lnv_value_{bool,int,float,length,color,string,enum,flags,thickness,command,brush}`。
   - `ui_pro.h`：补 `LnvTreeViewDelegate`（自带箭头/缩进、`itemExtent`、事件参数）、`lnv_table_view_request_sort`（异步排序流程）、`LnvPropertySourceVtbl`（字符串生命周期）、`lnv_dock_space_add_panel`/`dock_panel`（`split_ratio` 为新面板占比）。
   - `app.h`：注明 `LnvApp` 已实现 `create_floating_window` 支持 `DockSpace` 浮动窗口。
   - 补齐全部 31 个缺失的输入描述符 `*_desc_default(void)`（`core/pak.h`、`animation.h`、`game2d.h` 含规则 18 新捕获的 `LnvG2dEmitterDesc`、`gpu.h` 含 `LnvGpuShaderDesc`/`LnvGpuPipelineDesc`、`media.h` 含 `LnvMediaLimits`/`LnvMediaMetaReadDesc`、`platform.h`、`render2d.h`、`text.h`），并在 `check_repo.py` 新增规则 18 强制检查（附 `test_desc_defaults_rule`）。
5. **`TASKS.md` 与迁移文档**：
   - `TASKS.md` 补齐 `RFC-0028` 的 `T5-WB-01`–`T5-WB-06` 行（`not started`）。
   - `docs/migration/0.x-to-1.0.md` 将 `fix-45-api` 的 5 条冻结前改名整理为标准 `| 0.x（旧） | 1.0（新） | 说明 |` 对照表，消除 `check_repo.py` 规则 14 告警。

## 未纳入本 PR（留后续）

- `lnv_menu_is_open`（可选，需先确认 RFC-0028 API 归属）。
- `LNV_VALUE_INT64` 与 `LnvFileSystem` 目录枚举 / `stat`（1.x 范围）。

## 验证状态

已在本机五套构建配置与 Python 守卫套件上验证通过（含修复前失败复现）：

- **Round 046 复审补齐**：
  - `apps/gallery/gallery_pages.c:459`、`tests/ui/widgets/test_video_view.c:230`、`tests/ui/widgets/test_widgets_pro.c:7749/7760/7772/7773`、`tests/golden/golden_ui.c:2218` 消除相关属性数字字面量，改用命名常量。
  - `docs/migration/0.x-to-1.0.md` §6（3 列格式）记录 `LNV_PROP_TEXT_WRAP`（旧 `0=none,1=word,2=character` → 新 `LnvTextWrap`）、`LNV_PROP_TEXT_ALIGN`（旧 `0=start,1=center,2=end,3=justify` → 新 `LnvTextAlign`）序数变更及 `textOverflow`/`sampling` 复用说明。
  - `tests/ui/widgets/test_widgets_basic.c` 新增 `ui.widgets.basic.enum_property_ordinals_match_c_constants`（同时注册 `LNV_WIDGETS_EXTENDED`，`LNV_REQUIRE` 强制校验 `LNV_PROP_SAMPLING` 不得静默跳过），经 `lnv_ui_property_info` 逐项核对 10 组复用枚举属性的值名与 C 常量。
  - `src/ui/widgets/widget_tree_view.c`：`lnv_wtv_emit_selection_change_` 在 `st->tree_dirty` 时先原子重建行表再计算 `primary_index`（重建失败回退 `LNV_LIST_NO_INDEX`）。
  - `tools/checks/check_repo.py` 规则 18 放宽匹配非 `typedef` 写法（如 `struct LnvDragDesc { ... };`），全仓已有 13 个非 `typedef` 描述符均通过。
- **修复前复现**：
  - `win-msvc-debug` 运行 `ui.pro.table_and_tree_event_args` 失败 **16** 项断言（`sel_had_args` / `act_had_args` 等为 `NULL`/0，详见 PR 评论原始输出）。
  - `win-msvc-debug`（`4ab5a2e13` `widget_tables.c`）运行 `ui.widgets.basic.enum_property_ordinals_match_c_constants` 失败 **8** 项断言（详见 PR 评论原始输出）。
- **静态与生成物检查**：`python tools/checks/test_check_repo.py`（48/48）、`python tools/checks/test_check_abi.py`（11/11）、`python tools/checks/check_abi.py --check`（`719 baseline functions, 1070 baseline constants, 266 experimental types (0 back-references)`）、`python tools/metagen/test_metagen.py`（ALL METAGEN TESTS PASSED）；`check_repo.py` 仅本机缺 `LNV_DXC` 的 9 项着色器生成器待 CI 核验。
- **`win-msvc-debug`**（MSVC 19.44 `/WX`）：`ui.widgets.basic.`（5/5）、`ui.pro.`（66/66，含 `table_and_tree_event_args`）、`lnv_layout_sema_tests`（12/12）、`lnv_layout_runtime_tests`（19/19）、`lunivect-gallery`、`lnv_header_cpp`、`lnv_abi_layout_c`、`lnv_abi_layout_cpp`、`lnv_all_cpp_unity`、`lnv_skill_examples`（7/7）通过。
- **`win-clang-debug`**（clang-cl 21.1 `-Wpedantic -Wshadow -Wconversion -Wcast-qual -Wformat=2 -Wundef -Wnull-dereference -Werror`）：`ui.widgets.basic.`（5/5）、`ui.pro.table_and_tree_event_args`、`lnv_layout_sema_tests`（12/12）、`lnv_layout_runtime_tests`（19/19）、`lunivect-gallery`、`lnv_header_cpp`、`lnv_abi_layout_c`、`lnv_abi_layout_cpp`、`lnv_all_cpp_unity`、`lnv_skill_examples`（7/7）通过。
- **WSL `linux-gcc-release`**（GCC 13.3 `-Werror`）：`ui.widgets.basic.`（5/5）、`ui.pro.`（66/66）、`lnv_layout_sema_tests`（12/12）、`lnv_layout_runtime_tests`（19/19）、`lunivect-gallery`、`lnv_header_cpp`、`lnv_abi_layout_c`、`lnv_abi_layout_cpp`、`lnv_all_cpp_unity`、`lnv_skill_examples` 通过。
- **WSL `linux-clang-debug`**（Clang 18.1 `-Werror`）：`lnv_amal_full`、`lnv_amal_full_cpp`（零 `-Wunused-function`）、`lnv_skill_examples`、`ui.pro.table_and_tree_event_args` 通过。
- **WSL `linux-clang-asan`**（Clang 18.1 ASan/LSan/UBSan `-Werror`，预加载 `libvulkan_lvp.so`）：`ui.widgets.basic.`（5/5）、`ui.pro.`（66/66）、`lnv_layout_runtime_tests`（19/19，0 泄漏）通过。

未在 macOS / Android 上本地测试。
