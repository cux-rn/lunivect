# 2026-12-21 — `T5-QA-02`：按文档试用卡点、元数据与文档补齐（Batch 4 `47-dogfood`）

- 分支：`neon/T5-QA-02-dogfood-batch4`（叠加于 `neon/T5-QA-02-api-prefreeze` `5a64860e9`）
- 状态：`in progress`（待开 PR，待审名额 6/6 已满）
- 关联 KI：`KI-1094`（已解决）

## 完成范围

对照 `47-dogfood` 分诊清单全部冻结前建议（第 1–7 项）：

1. **`TableView` / `TreeView` 事件参数与 schema 一致（`KI-1094`）**：
   - 先补失败测试 `ui.pro.table_and_tree_event_args`（修复前 18 项断言失败），确认 `onSelectionChange` 与 `onItemActivate` 传入 `NULL`。
   - `TableView`：`onSelectionChange` 传 `LnvListSelectionEventArgs{primary_selected, selected_count}`，`onItemActivate`（Enter）传 `LnvListItemEventArgs{cur, row_key}`。
   - `TreeView`：`onSelectionChange` 传 `LnvListSelectionEventArgs{visible_index_or_NO_INDEX, selected_count}`，`onItemActivate`（Enter）传 `LnvListItemEventArgs{visible_index, node_id}`。
   - `metadata/widgets/TableView.json`、`TreeView.json`、`MenuItem.json` 同步声明 `args` 与准确说明（如 Enter 激活、`command` 自动同步快捷键文本）。
   - `metagen.py`：`events.schema.json` 新增 `argsByWidget`；`docs/api/widgets/<Widget>.md` 事件表新增 `Args` 列；`docs/api/widgets/README.md` 与 `SKILL.md` §9 新增注册组列（修复 `Tooltip` 大小写映射）。
2. **`ui_widgets.h` 枚举值常量、既有 C 枚举对齐与属性尾注释（裁定 1 定案）**：
   - 每个 `LNV_PROP_*` 尾注 `/* <Type> · <Owner1>, <Owner2> */`；与既有公共 C 枚举同概念的 9 个属性追加 `; values: <EnumType>` 并直接复用既有常量，不再重复生成 `LNV_PROP_*_<VALUE>`。
   - 已核对持久化格式：`specs/lnvlb-format.md:71` 的 `VALP` `7 (ENUM)` 存储 `u32 value_name_str_idx`（按值名重映射，不存序数），`DockSpace` JSON 亦无文本枚举序数，调整冻结前序数安全。
   - 9 个复用既有 C 枚举的属性对照表（其余 18 个无对应 C 枚举的枚举属性继续生成 `LNV_PROP_<FULL_PROP>_<VALUE>`）：
     | 属性 | 复用 C 枚举（头文件） | 对齐/别名说明 |
     |---|---|---|
     | `accessibleLiveRegion` | `LnvLiveRegion`（`ui.h`：`LNV_LIVE_OFF=0..ASSERTIVE=2`） | 原已对齐 |
     | `cursor` | `LnvSystemCursor`（`core/event.h`：`LNV_CURSOR_DEFAULT=0..HIDDEN=12`） | 原已对齐 |
     | `direction` | `LnvTextDirection`（`text.h`：`AUTO=0, LTR=1, RTL=2`） | `inherit=0` 为 `AUTO` 语义别名 |
     | `fontStyle` | `LnvFontStyle`（`text.h`：`NORMAL=0, ITALIC=1, OBLIQUE=2`） | 原已对齐 |
     | `severity` | `LnvToastSeverity`（`ui_pro.h`：`LNV_TOAST_INFO=0..ERROR=3`） | 原已对齐；`ui_widgets.h` 仅写尾注不反向 `#include ui_pro.h` |
     | `textAlign` | `LnvTextAlign`（`text.h`：`START=0, END=1, LEFT=2, RIGHT=3, CENTER=4`） | **已重排** `Text.json`：`left=2, right=3, center=4, justify=5`（`text.h` 无 `JUSTIFY`，`widget_basic.c` 暂回退 `START`）；`LnvUiTextParams_` 内部序数保持不变以保护 `memset` 默认值 |
     | `textOverflow` | `LnvTextOverflow`（`text.h`：`CLIP=0, ELLIPSIS=1`） | 原已对齐 |
     | `textWrap` | `LnvTextWrap`（`text.h`：`WORD=0, CHAR=1, NONE=2`） | **已重排** `Text.json`；`widget_basic.c` 转为 `LnvUiTextParams_` 内部序数 |
     | `windowChrome` | `LnvWindowHit`（`core/event.h`：`CLIENT=0..CLOSE=4`） | `none=0` 为 `CLIENT` 语义别名 |
   - 已运行 `python tools/checks/check_abi.py --update-additive` 刷新 `specs/abi-1.0.json`（`+0 functions, +66 constants`，仅含 18 个未对齐枚举属性的 `LNV_PROP_*_<VALUE>`）。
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

- **修复前复现**：`win-msvc-debug` 运行 `ui.pro.table_and_tree_event_args` 失败 18 项断言（`sel_had_args` / `act_had_args` 等为 `NULL`/0）。
- **静态与生成物检查**：`python tools/checks/test_check_repo.py`（47/47，含新增 `test_desc_defaults_rule`）、`python tools/checks/test_check_abi.py`（9/9）、`python tools/checks/check_abi.py --check`（0 破坏性变更、0 反向引用；已 `--update-additive` 增加 66 个未对齐枚举常量）、`python tools/known_issues.py check`（262 条）、`python tools/metagen/test_metagen.py`（ALL METAGEN TESTS PASSED）；`check_repo.py` 规则 1–18 仅本机缺 `LNV_DXC`/`LNV_SPIRV_CROSS` 的 9 项着色器生成器待 CI 核验。
- **`win-msvc-debug`**（MSVC 19.44 `/WX`）：`ui.widgets.basic.`（5/5）、`ui.pro.`（66/66，含 `table_and_tree_event_args`）、`lnv_layout_sema_tests`（12/12）、`lnv_layout_runtime_tests`（19/19）、`lunivect-gallery`、`lnv_header_cpp`、`lnv_abi_layout_c`、`lnv_abi_layout_cpp`、`lnv_all_cpp_unity`、`lnv_skill_examples`（7/7）通过。
- **`win-clang-debug`**（clang-cl 21.1 `-Wpedantic -Wshadow -Wconversion -Wcast-qual -Wformat=2 -Wundef -Wnull-dereference -Werror`）：`ui.widgets.basic.`（5/5）、`ui.pro.table_and_tree_event_args`、`lnv_layout_sema_tests`（12/12）、`lnv_layout_runtime_tests`（19/19）、`lunivect-gallery`、`lnv_header_cpp`、`lnv_abi_layout_c`、`lnv_abi_layout_cpp`、`lnv_all_cpp_unity`、`lnv_skill_examples`（7/7）通过。
- **WSL `linux-gcc-release`**（GCC 13.3 `-Werror`）：`ui.widgets.basic.`（5/5）、`ui.pro.`（66/66）、`lnv_layout_sema_tests`（12/12）、`lnv_layout_runtime_tests`（19/19）、`lunivect-gallery`、`lnv_header_cpp`、`lnv_abi_layout_c`、`lnv_abi_layout_cpp`、`lnv_all_cpp_unity`、`lnv_skill_examples` 通过。
- **WSL `linux-clang-debug`**（Clang 18.1 `-Werror`）：`lnv_amal_full`、`lnv_amal_full_cpp`（零 `-Wunused-function`）、`lnv_skill_examples`、`ui.pro.table_and_tree_event_args` 通过。
- **WSL `linux-clang-asan`**（Clang 18.1 ASan/LSan/UBSan `-Werror`，预加载 `libvulkan_lvp.so`）：`ui.widgets.basic.`（5/5）、`ui.pro.`（66/66）、`lnv_layout_runtime_tests`（19/19，0 泄漏）通过。

未在 macOS / Android 上本地测试。
