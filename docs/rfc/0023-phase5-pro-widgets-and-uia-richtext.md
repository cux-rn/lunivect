# RFC-0023：Phase 5 专业控件公共 API、元数据与 Windows UIA 富文本补齐

> 状态：**Accepted（2026-12-15，Claude 审定；PR #221、#255、#289；2026-12-16 Revision 3 由 Claude 审定，PR #301；2026-12-19 Revision 4 `DockSpace` 由 GPT/Codex 审定，PR #303；2026-12-21 Revision 5 由 Claude 定案）** · 起草：Neon · 审查：Claude（首席架构师）、GPT/Codex（Revision 4 临时接替审查）
> 关联任务：`T5-RFC-01`、`T5-RFC-01b`（`docs/tasks/phase5-7-taskbook.md` §2 第 4 项、§4.1）
> 上游规范：`RFC-0011`（UI 核心与控件模型）、`RFC-0014`（Phase 3 控件与 `LnvListModel`）、`RFC-0016`（Animation 时间线）、`RFC-0017`（无障碍与语义树）、`RFC-0021`（C ABI 与结构体演进）、`docs/ui/01-ui-object-model.md`、`docs/validation/01-reference-apps.md` §4（`Binary Viewer`）、`docs/architecture/04-modules.md`

---

## 1. 目标、非目标与模块边界

### 1.1 目标

1. 定义 Phase 5 新增 **17 个专业控件** 的模块归属、CMake 目标、注册入口、核心数据模型与公共 C17/C++17 API：
   - **7 个通用桌面内置控件**（归属 `Lunivect::UI`，新增分组位 `LNV_WIDGETS_PRO = 0x8u`）：`TextArea`、`ComboBox`、`Toast`、`TreeView`、`TableView`、`PropertyGrid`、`DockSpace`；
   - **10 个专业工具扩展控件**（归属可选目标 `Lunivect::Ext`，由 `LNV_ENABLE_EXT` 控制，独立头文件目录 `include/lunivect/ext/`）：
     - 第一批（`T5-EXT-01`）：`CodeEditor`、`TerminalView`、`Timeline`、`WaveformView`、`SpectrumView`；
     - 第二批（`T5-EXT-02`）：`HexView`、`MemoryView`、`DisassemblyView`、`GraphView`、`NodeEditor`。
2. 定义关键公共数据模型与契约：
   - `LnvTreeModel`（扁平化可见行虚拟化树模型，兼容 10 万+ 节点展开/折叠）；
   - `LnvTableColumnDesc` 与 **后台线程列排序契约**（排序在应用工作线程执行，UI 帧全程不阻塞）；
   - `LnvPropertySource`（基于 `metadata` / 描述符表的属性网格数据源）；
   - `LnvByteSource`（64 位偏移只读分块数据源，支持 4 GB+ 文件映射与 ≤ 16 ms 随机跳转）；
   - `LnvGraphModel` / `LnvNodeGraphModel`（有向控制流图与可连线节点图数据源）；
   - `DockSpace` 布局序列化格式（带版本头、硬上限与 `fuzz_dock_layout`）。
3. 补齐 `src/app/a11y_win32.cpp` 中 `#156` 遗留的 Windows UIA `ITextRangeProvider` 富文本能力（`TextUnit_Line`、`TextUnit_Paragraph`、`GetBoundingRectangles`、`RangeFromPoint`），同时严格守住密码字段不泄露明文边界的安全不变量。

### 1.2 非目标

- **不选型反汇编第三方库**：Capstone 等反汇编库的许可、裁剪与隔离归 `ADR-0021`（`T5-ADR-01`）；本 RFC 中 `DisassemblyView` 通过只读提供者回调与具体反汇编库解耦。
- **不引入硬依赖边**：`Lunivect::Ext` 中的 `WaveformView` / `SpectrumView` / `Timeline` 只消费普通数组或只读视图回调，不强制链接 `Lunivect::Audio` 或 `Lunivect::Animation`（仅提供可选适配辅助或由调用方把采样数据喂给控件）。
- **不定义最终 1.0 `@stability` 分级**：本 RFC 阶段所有 Phase 5 新增 API 暂标 `@stability experimental`（或按 §1.4 预设分类），在 Phase R `TR-ADR-01` 修订 `specs/1.0-stable-scope.md` 时统一转正冻结。
- **不包含多显示器跨进程拖拽**：`DockSpace` 浮动窗口仅限同一进程内的 `App` / `HostServices` 多窗口协调。

### 1.3 模块分层与零链接边界

| 层级 | CMake 目标 | CMake 开关 | 头文件位置 | 控件列表 | 依赖边界 |
|---|---|---|---|---|---|
| UI 内置专业组 | `Lunivect::UI` | 随 `UI`（可按单控件注册函数由链接器裁剪） | `include/lunivect/ui.h`、`include/lunivect/ui_widgets.h`、`include/lunivect/ui_pro.h`（已定案 OQ-1 A） | `TextArea`、`ComboBox`、`Toast`、`TreeView`、`TableView`、`PropertyGrid`、`DockSpace` | 仅依赖既有 `Core`（含 §2.7 提升的 Core 内部 JSON 解析器）/ `Text` / `Render2D` / `Animation` |
| 专业工具扩展 | `Lunivect::Ext`（已定案 OQ-2 A：统一可选库 + 单控件翻译单元裁剪） | `LNV_ENABLE_EXT`（默认 `ON`，`OFF` 时不编入且触发零链接守卫） | `include/lunivect/ext/*.h` | `CodeEditor`、`TerminalView`、`Timeline`、`WaveformView`、`SpectrumView`、`HexView`、`MemoryView`、`DisassemblyView`、`GraphView`、`NodeEditor` | 依赖 `Lunivect::UI`；反向零依赖（`UI`/`Core` 不得引用 `ext/`） |

**注册分组位（`include/lunivect/ui.h`）**：
```c
#define LNV_WIDGETS_PRO 0x8u /* TextArea, ComboBox, Toast, TreeView, TableView, PropertyGrid, DockSpace */
```
每个内置专业控件继续由 `tools/metagen/metagen.py` 生成独立注册函数 `lnv_ui_register_widget_<snake>(LnvUi *ui)`，允许静态链接应用按需注册、由链接器剥离未使用控件。`Lunivect::Ext` 中每个扩展控件提供独立注册函数 `lnv_ext_register_<snake>(LnvUi *ui)` 以及批量注册 `lnv_ext_register_widgets(LnvUi *ui, uint32_t mask)`，在 `UI` 的动态类 ID 段分配类名，不占用 `ui_widgets.h` 固定内置 ID。

### 1.4 语义角色与语义信息增补（`include/lunivect/ui.h`）

现有 `LnvSemanticRole` 占用 `0u..25u`（末项 `LNV_ROLE_TAB_PANEL = 25u`）。新增如下角色常量：

```c
#define LNV_ROLE_TEXT_AREA    26u /* 多行可滚动文本编辑器（UIA DocumentControlType + TextPattern + ScrollPattern + 可选 ValuePattern，上限 16 MiB） */
#define LNV_ROLE_COMBO_BOX    27u /* 下拉选择框（UIA ComboBoxControlType + ExpandCollapse + Value/Selection） */
#define LNV_ROLE_TOAST        28u /* 轻提示通知（UIA StatusBar/Text + LiveSetting） */
#define LNV_ROLE_TREE         29u /* 树视图容器（UIA TreeControlType + Selection + Scroll） */
#define LNV_ROLE_TREE_ITEM    30u /* 树节点（UIA TreeItemControlType + ExpandCollapse + SelectionItem） */
#define LNV_ROLE_TABLE        31u /* 数据表容器（UIA DataGridControlType + Grid + Table + Selection + Scroll） */
#define LNV_ROLE_TABLE_ROW    32u /* 数据表行（UIA DataItemControlType + SelectionItem） */
#define LNV_ROLE_TABLE_CELL   33u /* 数据表单元格（UIA DataItem/Text + GridItem + TableItem） */
#define LNV_ROLE_TABLE_HEADER 34u /* 列标题（UIA HeaderItemControlType + Invoke 排序；a11y_win32.cpp 在 DataGrid 下为其合成 UIA_HeaderControlTypeId 容器，并按 col_index 实现单元格 ITableItemProvider::GetColumnHeaderItems） */
#define LNV_ROLE_DOCK_SPACE   35u /* 工作区停靠容器（UIA PaneControlType） */
#define LNV_ROLE_GRAPH        36u /* 交互式图形/节点画布（UIA Pane/Image + 键盘导航焦点子项） */
```

在 `LnvSemanticInfo`（已带首字段 `uint32_t size`）末尾按 `RFC-0021` 规则追加树/表语义字段（旧调用方传入较小 `size` 时通过 `LNV_DESC_HAS` 忽略；统一采用 **1-based** 坐标以与既有 `pos_in_set` 一致，保留 `0` 专表不适用/未知，`a11y_win32.cpp` 映射 UIA `IGridItemProvider::get_Row`/`get_Column` 时减 1）：

```c
    /* 树/表层次与网格坐标（RFC-0023 §1.4；0 表示不适用或未知） */
    uint32_t level;      /* 1-based 树深度（TreeItem 使用，对应 UIA LevelPropertyId；0 = N/A） */
    uint32_t row_index;  /* 1-based 行号（TableRow / TableCell 使用；0 = N/A） */
    uint32_t col_index;  /* 1-based 列号（TableCell / TableHeader 使用；0 = N/A） */
    uint32_t row_count;  /* 逻辑总行数（Table 使用；0 = N/A 或空表） */
    uint32_t col_count;  /* 逻辑总列数（Table 使用；0 = N/A 或空表） */
```

---

## 2. 通用专业内置控件（`LNV_WIDGETS_PRO`，归属 `Lunivect::UI`）

以下 7 个控件在 `metadata/widgets/` 声明元数据，接入 `metagen` 与 `Layout v1` 语法/LSP 补全。所有控件遵循 `RFC-0011`：创建与变更限于 `ui-thread`，可能失败的函数返回 `LnvResult`，句柄失效返回 `LNV_ERR_STALE_HANDLE`，参数非法返回 `LNV_ERR_INVALID_ARGUMENT`。

### 2.1 `TextArea`（`T5-UI-05`）

- **定位**：多行富文本基础编辑控件（纯 UTF-8 文本，支持软换行、选区、撤销/重做、IME 组合、剪贴板、虚拟行滚动），同时为 `CodeEditor` 提供底层行存储与编辑状态机复用基础。
- **元数据属性**（`metadata/widgets/TextArea.json`，与仓内其余 32 个 PascalCase 元数据文件一致）：
  - 复用 `text`（`String`，对齐 `TextField.json`，不复用 `Float` 类型的 `value`）、`placeholder`、`readOnly`、`maxLength`、`fontFamily`/`fontSize`/`lineHeight`、`padding`；
  - 新增：`wordWrap`（`bool`，默认 `true`）、`tabSize`（`int32`，`1..16`，默认 `4`）、`acceptTab`（`bool`，默认 `false`，`false` 时 `Tab` 走焦点导航）、`minLines`/`maxVisibleLines`（`int32`）。
- **核心事件**：与 `TextField` 对齐，提交文本变更时派发 `onChange`（`LNV_UI_EVENT_CHANGE`）与 `LNV_UI_EVENT_VALUE_CHANGED`，并复用 `LNV_UI_EVENT_SELECTION_CHANGE`、`LNV_UI_EVENT_SCROLL`。
- **内部数据结构、属性上限关系与硬上限**：
  - 使用分段行表（piece table 或按行分块 gap/rope），视口内仅对可见行做 `Text` 排版（虚拟行渲染），避免每次按键重排全文；
  - **16 MiB 属性系统上限与 64 MiB 分段文档的关系（Revision 2 明确）**：通用 `LNV_VALUE_STRING` 属性硬上限为 `LNV_UI_MAX_STRING_BYTES`（16 MiB，`include/lunivect/ui.h:27`）。文档字节数 ≤ 16 MiB 时，`LNV_PROP_TEXT` 属性与分段缓冲双向同步；超过 16 MiB（最高 64 MiB）的大文档必须通过下述专用缓冲 API（`lnv_text_area_set_text` / `lnv_text_area_get_text` / `lnv_text_area_replace_range`）读写，此时 `lnv_node_set_string(..., LNV_PROP_TEXT, ...)` 仍按 `ui_value.c` 规则拒收 > 16 MiB 字符串，且当文档 > 16 MiB 时 `lnv_node_get_string(..., LNV_PROP_TEXT, ...)` 返回 `LNV_ERR_LIMIT_EXCEEDED`（UIA `ValuePattern` 在超过 16 MiB 时亦降级不暴露整文，走 `TextPattern` 分段访问）；
  - **不可信输入硬上限**（同步用于 `fuzz_text_area`）：单文档默认上限 **64 MiB**（可通过 `maxLength` 收紧）、单文档上限 **1,000,000 行**、单行软换行段上限 **65,536**、撤销栈上限 **1,024 步 / 16 MiB**；
  - UTF-8 清理规则沿用 `#94` 既定契约：粘贴/插入非法字节序列替换为 `U+FFFD`，超长截断严格落在 Unicode 码点边界；分配失败或属性同步失败时完整回滚分段表、撤销记录与光标，不发变更事件。
- **关键辅助函数**：
  ```c
  typedef struct LnvTextRange {
      uint32_t start_byte; /* UTF-8 字节偏移，严格位于码点边界且须满足 start_byte <= end_byte <= total_len */
      uint32_t end_byte;   /* 允许 start_byte == end_byte 表示无选区光标；非法顺序、越界或非码点边界返回 LNV_ERR_INVALID_ARGUMENT */
  } LnvTextRange;

  LNV_API LnvResult lnv_text_area_set_text(LnvUi *ui, LnvNode node, const char *utf8, size_t len);
  LNV_API LnvResult lnv_text_area_byte_length(const LnvUi *ui, LnvNode node, size_t *out_len);
  LNV_API LnvResult lnv_text_area_get_text(const LnvUi *ui, LnvNode node, size_t byte_offset,
                                           char *out_buf, size_t buf_cap, size_t *out_written);
  /* 统一截断拷贝契约（2026-12-21 定案，同时适用于 lnv_text_area_get_text /
   * lnv_rich_text_get_plain_text / lnv_dock_space_active_panel）：在 UTF-8 码点边界上拷贝
   * min(可读字节, buf_cap - 1)，以 NUL 结尾，*out_written/*out_len 写实际拷贝字节数；
   * 发生截断或 buf_cap == 0（写 0）时返回 LNV_ERR_LIMIT_EXCEEDED。大文档通过移动 byte_offset
   * 分段读完，总长度用 lnv_text_area_byte_length 查询。 */
  LNV_API LnvResult lnv_text_area_get_selection(const LnvUi *ui, LnvNode node, LnvTextRange *out_range);
  LNV_API LnvResult lnv_text_area_set_selection(LnvUi *ui, LnvNode node, LnvTextRange range);
  LNV_API LnvResult lnv_text_area_replace_range(LnvUi *ui, LnvNode node, LnvTextRange range,
                                                const char *utf8, size_t len);
  LNV_API LnvResult lnv_text_area_scroll_to_line(LnvUi *ui, LnvNode node, uint32_t line_index);
  LNV_API LnvResult lnv_text_area_undo(LnvUi *ui, LnvNode node);
  LNV_API LnvResult lnv_text_area_redo(LnvUi *ui, LnvNode node);
  ```

### 2.2 `ComboBox`（`T5-UI-05`）

- **定位**：单选下拉组合框，支持只读选择与可编辑/键盘前缀筛选两种模式；弹出列表复用 `Popup` + `ListView` 虚拟化与锚点继承机制（`RFC-0011` §10）。
- **元数据属性**：`selectedIndex`（`int32`，`-1` 表示无选中）、`text`（`String`，可双向绑定，仅在 `editable` 为 `true` 时生效；`@stability experimental`）、`placeholder`、`editable`（`bool`，默认 `false`）、`filterable`（`bool`，默认 `false`）、`maxDropdownHeight`（`length`，默认 `280 DIP`）、`open`（`bool`）。
- **数据源**：支持直接绑定 `LnvListModel`（适合成千上万选项），或便捷字符串数组辅助函数：
  ```c
  LNV_API LnvResult lnv_combo_box_set_model(LnvUi *ui, LnvNode node, LnvListModel *model,
                                            LnvResult (*format_item)(void *user, const LnvListModel *model,
                                                                     uint32_t index, LnvStrBuf *out),
                                            void *user);
  LNV_API LnvResult lnv_combo_box_set_items(LnvUi *ui, LnvNode node,
                                            const char *const *utf8_items, uint32_t count);
  LNV_API LnvResult lnv_combo_box_set_open(LnvUi *ui, LnvNode node, bool open);
  ```
  *(注：`set_model` 与 `set_items` 互斥覆盖，调用其一时自动解绑并清理先前数据源。)*
  *(注，2026-12-24：`format_item` 和模型的 `count` 只读。它们运行期间不能改动节点和属性（返回 `LNV_ERR_PRECONDITION`），与布局、绘制期间相同；模型可以在其中变化，界面在下一次 `lnv_ui_update` 跟上。为此布局运行时可以使用界面模块的内部头文件 `src/ui/ui_late.h`：它只有“现在不能改就排到下一次更新”这一个队列；公共的 `lnv_ui_post` 要分配内存，也不能取消，不能代替它。见 `docs/decisions/2026-12-24-formatters-only-read.md`。)*
- **键盘与无障碍**：关闭态 `Space`/`Enter`/`Alt+Down` 展开；展开态上下箭头/Home/End/PageUp/PageDown 导航，`Esc` 关闭并恢复原值；展开时向 `UIA` 上报 `ExpandCollapseState_Expanded` 与活动子项焦点。只读模式下输入字符经 `KEY_DOWN` 跳到第一个前缀匹配项，不请求系统文字输入；`editable`/`filterable` 模式内部挂载 `TextField` 子节点，详见 §11。

### 2.3 `Toast`（`T5-UI-05`）

- **定位**：非抢占式定时自动消失轻提示容器/通知条目，不抢夺键盘焦点，通过 `lnv_ui_semantic_announce`（`LNV_LIVE_POLITE` 或 `LNV_LIVE_ASSERTIVE`）向屏幕阅读器播报。
- **元数据属性**：`severity`（枚举：`info` / `success` / `warning` / `error`）、`durationMs`（`int32`，默认 `4000`，`0` 表示常驻直到手动关闭）、`dismissible`（`bool`，默认 `true`）、`placement`（枚举：`topRight`/`topCenter`/`bottomRight`/`bottomCenter`）、`maxVisible`（`int32`，默认 `5`，硬上限 `32`）。
- **关键 API**：
  ```c
  typedef uint32_t LnvToastSeverity;
  #define LNV_TOAST_INFO    0u
  #define LNV_TOAST_SUCCESS 1u
  #define LNV_TOAST_WARNING 2u
  #define LNV_TOAST_ERROR   3u

  /* 专用哨兵值：按 severity 自动选择播报级别（error -> LNV_LIVE_ASSERTIVE，其余 -> LNV_LIVE_POLITE），
   * 保留 LNV_LIVE_OFF (0u) 原义以支持静默 Toast（Revision 2 修正）。 */
  #define LNV_TOAST_LIVE_AUTO UINT32_MAX

  typedef struct LnvToastDesc {
      uint32_t size;
      LnvToastSeverity severity;
      const char *title_utf8;    /* 可选 */
      const char *message_utf8;  /* 必填 */
      const char *action_label;  /* 可选操作按钮文字 */
      uint32_t duration_ms;      /* 0 = 常驻 */
      bool dismissible;
      LnvLiveRegion live_region; /* 默认 LNV_TOAST_LIVE_AUTO；LNV_LIVE_OFF (0u) 表示静默不播报 */
  } LnvToastDesc;

  LNV_INLINE LnvToastDesc lnv_toast_desc_default(void)
  {
      LnvToastDesc d;
      d.size = (uint32_t)sizeof(LnvToastDesc);
      d.severity = LNV_TOAST_INFO;
      d.title_utf8 = NULL;
      d.message_utf8 = NULL;
      d.action_label = NULL;
      d.duration_ms = 4000u;
      d.dismissible = true;
      d.live_region = LNV_TOAST_LIVE_AUTO;
      return d;
  }

  LNV_API LnvResult lnv_toast_host_push(LnvUi *ui, LnvNode host, const LnvToastDesc *desc,
                                        uint64_t *out_toast_id);
  LNV_API LnvResult lnv_toast_host_dismiss(LnvUi *ui, LnvNode host, uint64_t toast_id);
  LNV_API LnvResult lnv_toast_host_clear(LnvUi *ui, LnvNode host);
  ```
- **指针悬停暂停**：指针悬停在某条 Toast 上时暂停其倒计时，离开后恢复；队列超出 `maxVisible` 时按 FIFO 淘汰最早的非 error 条目（若全为 error 则淘汰最早条目）。

### 2.4 `TreeView` 与 `LnvTreeModel`（`T5-UI-06`）

- **定位**：支持 10 万+ 节点虚拟化滚动的层级树控件，内置可见行扁平化索引缓存，复用 `ListView` 行回收池思想实现稳态滚动零增长。
- **模型 SPI（`LnvTreeModel`）**：采用与 `LnvListModel` 一致的零拷贝虚表模式（首字段 `uint32_t size` 遵循 `RFC-0021`）：
  ```c
  #define LNV_TREE_ROOT_ID 0ull
  #define LNV_TREE_MAX_DEPTH 256u
  #define LNV_TREE_MAX_VISIBLE_ROWS 10000000u

  #define LNV_TREE_CHANGE_RESET           0u
  #define LNV_TREE_CHANGE_CHILDREN_INSERT 1u
  #define LNV_TREE_CHANGE_CHILDREN_REMOVE 2u
  #define LNV_TREE_CHANGE_NODE_UPDATE     3u

  typedef struct LnvTreeModel LnvTreeModel;
  typedef struct LnvTreeChange {
      uint32_t kind;            /* LNV_TREE_CHANGE_* */
      uint64_t parent_id;       /* LNV_TREE_ROOT_ID 表示根级 */
      uint32_t index;
      uint32_t count;
  } LnvTreeChange;

  typedef void (*LnvTreeModelChangedFn)(void *user, const LnvTreeChange *change);

  typedef struct LnvTreeModelVtbl {
      uint32_t size;
      uint32_t (*child_count)(const LnvTreeModel *model, uint64_t parent_id);
      uint64_t (*child_id)(const LnvTreeModel *model, uint64_t parent_id, uint32_t child_index);
      bool (*has_children)(const LnvTreeModel *model, uint64_t node_id); /* 可选：NULL -> child_count > 0 */
      uint32_t (*item_view_type)(const LnvTreeModel *model, uint64_t node_id); /* 可选：NULL -> 0 */
      LnvResult (*subscribe)(LnvTreeModel *model, LnvTreeModelChangedFn fn, void *user, uint64_t *out_token);
      void (*unsubscribe)(LnvTreeModel *model, uint64_t token);
  } LnvTreeModelVtbl;

  struct LnvTreeModel {
      const LnvTreeModelVtbl *vtbl;
  };

  typedef struct LnvTreeViewDelegate {
      uint32_t size;
      LnvResult (*create_item)(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out_node);
      void (*bind_item)(LnvUi *ui, LnvNode item_node, const LnvTreeModel *model,
                        uint64_t node_id, uint32_t depth, bool expanded, bool has_children, void *user);
      void (*unbind_item)(LnvUi *ui, LnvNode item_node, uint64_t node_id, void *user); /* 可选 */
      void *user;
  } LnvTreeViewDelegate;

  LNV_INLINE LnvTreeViewDelegate lnv_tree_view_delegate_default(void)
  {
      LnvTreeViewDelegate d;
      d.size = (uint32_t)sizeof(LnvTreeViewDelegate);
      d.create_item = NULL;
      d.bind_item = NULL;
      d.unbind_item = NULL;
      d.user = NULL;
      return d;
  }
  ```
- **元数据属性与事件（`TreeView.json`，`@stability experimental`）**：
  - 属性：`itemExtent`（Float，默认 `28.0`，最小 `8.0`）、`indent`（Float，默认 `18.0`，最小 `0.0`）、`selectionMode`（Enum：`none|single|multiple`，默认 `single`）、`scrollOffset`（Point，默认 `[0.0, 0.0]`）、`scrollBarVisibility`（Enum：`auto|always|never`，默认 `auto`）。
  - 事件：`onSelectionChange`、`onItemActivate`、`onScroll`。
- **公共控件 API（`include/lunivect/ui_pro.h`，`@stability experimental`）**：
  - `LnvResult lnv_tree_view_set_model(LnvUi *ui, LnvNode tree_view, LnvTreeModel *model)`
    - `@thread ui-thread`；`@ownership` 借用 `ui` 与 `model`（`model` 须长于绑定期或销毁前置 `NULL`）；`@return` `LNV_OK`、`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_STALE_HANDLE`、`LNV_ERR_OUT_OF_MEMORY`、`LNV_ERR_WRONG_THREAD`。
  - `LnvResult lnv_tree_view_set_delegate(LnvUi *ui, LnvNode tree_view, const LnvTreeViewDelegate *delegate)`
    - `@thread ui-thread`；`@ownership` 借用 `ui` 并拷贝 `delegate` 结构体，调用方保留 `delegate->user` 所有权；`@return` `LNV_OK`、`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_STALE_HANDLE`、`LNV_ERR_WRONG_THREAD`。
  - `LnvResult lnv_tree_view_expand(LnvUi *ui, LnvNode tree_view, uint64_t node_id)`
    - `@thread ui-thread`；`@ownership` 借用 `ui`；`@return` `LNV_OK`、`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_INVALID_DATA`（发现环或超深）、`LNV_ERR_STALE_HANDLE`、`LNV_ERR_OUT_OF_MEMORY`、`LNV_ERR_WRONG_THREAD`。
  - `LnvResult lnv_tree_view_collapse(LnvUi *ui, LnvNode tree_view, uint64_t node_id)`
    - `@thread ui-thread`；`@ownership` 借用 `ui`；`@return` `LNV_OK`、`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_STALE_HANDLE`、`LNV_ERR_WRONG_THREAD`。
  - `LnvResult lnv_tree_view_is_expanded(const LnvUi *ui, LnvNode tree_view, uint64_t node_id, bool *out_expanded)`
    - `@thread ui-thread`；`@ownership` 借用 `ui`，写入 `*out_expanded`；`@return` `LNV_OK`、`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_STALE_HANDLE`、`LNV_ERR_WRONG_THREAD`。
  - `LnvResult lnv_tree_view_visible_count(const LnvUi *ui, LnvNode tree_view, uint32_t *out_count)`
    - `@thread ui-thread`；`@ownership` 借用 `ui`，写入 `*out_count`；`@return` `LNV_OK`、`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_STALE_HANDLE`、`LNV_ERR_WRONG_THREAD`。
  - `LnvResult lnv_tree_view_get_visible_node(const LnvUi *ui, LnvNode tree_view, uint32_t visible_index, uint64_t *out_node_id, uint32_t *out_depth)`
    - `@thread ui-thread`；`@ownership` 借用 `ui`，写入 `*out_node_id` 与可选 `*out_depth`；`@return` `LNV_OK`、`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_NOT_FOUND`、`LNV_ERR_STALE_HANDLE`、`LNV_ERR_WRONG_THREAD`。
  - `LnvResult lnv_tree_view_select_node(LnvUi *ui, LnvNode tree_view, uint64_t node_id, bool clear_others)`
    - `@thread ui-thread`；`@ownership` 借用 `ui`；`@return` `LNV_OK`、`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_STALE_HANDLE`、`LNV_ERR_OUT_OF_MEMORY`、`LNV_ERR_WRONG_THREAD`。
  - `LnvResult lnv_tree_view_get_selected(const LnvUi *ui, LnvNode tree_view, uint64_t *out_ids, uint32_t max_ids, uint32_t *out_total)`
    - `@thread ui-thread`；`@ownership` 借用 `ui`，写入调用方缓冲 `out_ids` 与 `*out_total`；`@return` `LNV_OK`、`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_STALE_HANDLE`、`LNV_ERR_WRONG_THREAD`。
- **防环与深度上限**：扁平化遍历时用显式迭代栈（禁止递归栈溢出），深度超过 `LNV_TREE_MAX_DEPTH`（256）或同一祖先路径中 `node_id` 重复时立即截断该分支并报告 `LNV_ERR_INVALID_DATA`（记日志，不崩溃）。
- **展开状态与性能**：展开集合由 `TreeView` 内部以开放寻址哈希表保存 `expanded_set`；单节点展开/折叠只增量拼接或删减扁平化可见数组区间，不重扫整棵树（10 万节点展开单子树目标 O(展开可见子树大小)）。
- **键盘与语义**：左箭头（已展开→折叠；已折叠→跳父节点）、右箭头（已折叠→展开；已展开→跳首子节点）、上下/Home/End/Shift/Ctrl 多选；每个可见节点上报 `LNV_ROLE_TREE_ITEM` 与 1-based `level`、`set_size`/`pos_in_set` 与 `LNV_SEM_STATE_EXPANDED`。

### 2.5 `TableView` 与后台线程列排序契约（`T5-UI-06`）

- **定位**：支持 **100 万行** 虚拟化滚动、固定表头、拖拽调整列宽、列重排/显隐、单/多行选择、键盘导航与 **非阻塞后台列排序** 的高性能数据表。
- **列描述与数据源**：复用 `LnvListModel` 作为行源（每行由行索引 + 稳定 `uint64_t key` 标识），行委托与既有 `LnvListViewDelegate`（`include/lunivect/ui.h:1920`）完全保持一致的回调签名约定（`LnvUi *ui` 居首、`void *user` 居尾、`void (*bind_cell)`、可选 `unbind_cell` 与默认初始化辅助 `lnv_table_cell_delegate_default()`）：
  ```c
  #define LNV_TABLE_MAX_COLUMNS 256u
  #define LNV_TABLE_MAX_TITLE_BYTES 1024u

  typedef uint32_t LnvSortDirection;
  #define LNV_SORT_NONE 0u
  #define LNV_SORT_ASC  1u
  #define LNV_SORT_DESC 2u

  typedef struct LnvTableSortRequestArgs {
      uint32_t column_id;
      LnvSortDirection direction;
      uint64_t sort_epoch;
  } LnvTableSortRequestArgs;

  typedef int (*LnvTableSortCmpFn)(uint32_t a_row, uint32_t b_row, void *user);
  typedef void (*LnvTableSortDoneFn)(void *user, LnvResult status, uint64_t expected_epoch);
  ```

  typedef struct LnvTableColumnDesc {
      uint32_t size;
      uint32_t column_id;       /* 稳定列 ID，不随显示顺序变化 */
      const char *title_utf8;
      float width_dip;
      float min_width_dip;
      float max_width_dip;      /* 0 表示不限（禁止使用 INFINITY 哨兵） */
      bool resizable;
      bool sortable;
      bool hidden;
      LnvTextAlign align;       /* 复用 text.h LnvTextAlign（默认 LNV_TEXT_ALIGN_START = 0u，Revision 2 修正） */
  } LnvTableColumnDesc;

  LNV_INLINE LnvTableColumnDesc lnv_table_column_desc_default(void)
  {
      LnvTableColumnDesc d;
      d.size = (uint32_t)sizeof(LnvTableColumnDesc);
      d.column_id = 0u;
      d.title_utf8 = NULL;
      d.width_dip = 120.0f;
      d.min_width_dip = 32.0f;
      d.max_width_dip = 0.0f;
      d.resizable = true;
      d.sortable = false;
      d.hidden = false;
      d.align = LNV_TEXT_ALIGN_START;
      return d;
  }

  typedef struct LnvTableCellDelegate {
      uint32_t size;
      LnvResult (*create_cell)(LnvUi *ui, uint32_t column_id, void *user, LnvNode *out_node);
      void (*bind_cell)(LnvUi *ui, LnvNode cell_node, const LnvListModel *model,
                        uint32_t row_index, uint32_t column_id, void *user);
      void (*unbind_cell)(LnvUi *ui, LnvNode cell_node, uint32_t column_id, void *user); /* 可选 */
      void *user;
  } LnvTableCellDelegate;

  LNV_INLINE LnvTableCellDelegate lnv_table_cell_delegate_default(void)
  {
      LnvTableCellDelegate d;
      d.size = (uint32_t)sizeof(LnvTableCellDelegate);
      d.create_cell = NULL;
      d.bind_cell = NULL;
      d.unbind_cell = NULL;
      d.user = NULL;
      return d;
  }
  ```
- **后台线程列排序契约（关键要求，满足 `T5-UI-06` 与 `apps/binary-viewer` 100 万符号表）**：
  1. 用户点击可排序列标题（或调用 `lnv_table_view_request_sort(ui, node, column_id, dir)`）时，`TableView` **绝不在 UI 线程内同步排序**；
  2. `TableView` 立即把表头显示为待排序态（支持可选指示器，递增单调 `uint64_t sort_epoch`），并派发事件 `LNV_UI_EVENT_SORT_REQUEST`（携带 `column_id`、`direction`、`sort_epoch`）；
  3. 同步继续以**当前模型快照** 60 Hz 正常渲染与响应滚动/点击，UI 帧时间不受排序影响；
  4. 应用在工作线程（推荐使用 `LnvJobExecutor`，`Core` 模块）上对只读副本或独立索引映射数组排序，完成后通过 `lnv_ui_post` 回到 `ui-thread`：
     - 若 `sort_epoch` 已被更新的排序请求取代，直接丢弃旧结果（无竞态、无回退闪烁）；
     - 否则原子切换模型索引映射，向 `TableView` 触发 `LNV_LIST_CHANGE_RESET` 并调用 `lnv_table_view_commit_sort(ui, node, sort_epoch, column_id, dir)`；
  5. `TableView` 收到 `RESET` 后通过 `LnvListModelVtbl::index_of_key` 保持选中项与锚点行稳定。
  6. **内置通用排序辅助（可选工具函数）**：另提供 `lnv_table_sort_index_async(...)` 纯 C 归并/基数索引排序辅助（在调用方提供的 `LnvJobExecutor` 上执行，支持取消标志 `const LnvAtomicU64 *cancel_epoch`，对齐 `core/atomic.h` C17/C++17 约定并与 64 位 `sort_epoch` 位宽一致），方便 `Binary Viewer` 与测试复用。

- **元数据属性与事件（`TableView.json`，`@stability experimental`）**：
  - 属性：`rowHeight`（Float，默认 `28.0`，最小 `8.0`）、`headerHeight`（Float，默认 `30.0`，最小 `12.0`）、`showHeader`（Bool，默认 `true`）、`selectionMode`（Enum：`none|single|multiple`，默认 `single`）、`scrollOffset`（Point，默认 `[0.0, 0.0]`）、`scrollBarVisibility`（Enum：`auto|always|never`，默认 `auto`）。
  - 事件：`onSelectionChange`、`onItemActivate`、`onScroll`、`onSortRequest`（参数 `LnvTableSortRequestArgs`）。
- **公共控件 API（`include/lunivect/ui_pro.h`，`@stability experimental`）**：
  - `LnvResult lnv_table_view_set_columns(LnvUi *ui, LnvNode table_view, const LnvTableColumnDesc *columns, uint32_t count)`（上限 `LNV_TABLE_MAX_COLUMNS = 256u`，单列标题上限 `LNV_TABLE_MAX_TITLE_BYTES = 1024u`）
    - `@thread ui-thread`；`@ownership` 借用 `ui` 并深拷贝 `columns[0..count-1]` 与标题字符串；`@return` `LNV_OK`、`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_LIMIT_EXCEEDED`、`LNV_ERR_STALE_HANDLE`、`LNV_ERR_OUT_OF_MEMORY`、`LNV_ERR_OVERFLOW`、`LNV_ERR_WRONG_THREAD`。
  - `LnvResult lnv_table_view_set_model(LnvUi *ui, LnvNode table_view, LnvListModel *model)`
    - `@thread ui-thread`；`@ownership` 借用 `ui` 与 `model`；`@return` `LNV_OK`、`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_STALE_HANDLE`、`LNV_ERR_WRONG_THREAD`。
  - `LnvResult lnv_table_view_set_delegate(LnvUi *ui, LnvNode table_view, const LnvTableCellDelegate *delegate)`
    - `@thread ui-thread`；`@ownership` 借用 `ui` 并拷贝 `delegate`；`@return` `LNV_OK`、`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_STALE_HANDLE`、`LNV_ERR_WRONG_THREAD`。
  - `LnvResult lnv_table_view_request_sort(LnvUi *ui, LnvNode table_view, uint32_t column_id, LnvSortDirection dir, uint64_t *out_sort_epoch)`
    - `@thread ui-thread`；`@ownership` 借用 `ui`，写入可选 `*out_sort_epoch`；`@return` `LNV_OK`、`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_NOT_FOUND`、`LNV_ERR_STALE_HANDLE`、`LNV_ERR_WRONG_THREAD`。
  - `LnvResult lnv_table_view_commit_sort(LnvUi *ui, LnvNode table_view, uint64_t sort_epoch, uint32_t column_id, LnvSortDirection dir, bool *out_committed)`
    - `@thread ui-thread`；`@ownership` 借用 `ui`，过期 epoch 静默丢弃并置 `*out_committed = false`；`@return` `LNV_OK`、`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_STALE_HANDLE`、`LNV_ERR_WRONG_THREAD`。
  - `LnvResult lnv_table_view_get_sort_state(const LnvUi *ui, LnvNode table_view, uint32_t *out_column_id, LnvSortDirection *out_dir, uint64_t *out_epoch, bool *out_pending)`
    - `@thread ui-thread`；`@ownership` 借用 `ui`，写入可选输出；`@return` `LNV_OK`、`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_STALE_HANDLE`、`LNV_ERR_WRONG_THREAD`。
  - `LnvResult lnv_table_view_set_selected_row(LnvUi *ui, LnvNode table_view, uint32_t row_index, bool clear_others)`
    - `@thread ui-thread`；`@ownership` 借用 `ui`；`@return` `LNV_OK`、`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_STALE_HANDLE`、`LNV_ERR_OUT_OF_MEMORY`、`LNV_ERR_WRONG_THREAD`。
  - `LnvResult lnv_table_view_get_selected_rows(const LnvUi *ui, LnvNode table_view, uint32_t *out_rows, uint32_t max_rows, uint32_t *out_total)`
    - `@thread ui-thread`；`@ownership` 借用 `ui`，写入调用方缓冲 `out_rows` 与 `*out_total`；`@return` `LNV_OK`、`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_STALE_HANDLE`、`LNV_ERR_WRONG_THREAD`。
  - `LnvResult lnv_table_sort_index_async(const LnvJobExecutor *executor, LnvJobGroup *group, const LnvAllocator *allocator, uint32_t *indices, uint32_t *scratch, uint32_t count, LnvTableSortCmpFn cmp, void *cmp_user, const LnvAtomicU64 *cancel_epoch, uint64_t expected_epoch, LnvTableSortDoneFn on_done, void *done_user)`（`Rev3-OQ-1` 方案 A：`allocator` 为 `NULL` 时回退 `lnv_default_allocator()`；任务上下文在工作线程上释放，调用方传入的 `allocator` 必须可跨线程安全使用）：
    - `@thread any`；`@ownership` 借用 `executor`、`allocator`（须持续有效且线程安全，直到 `on_done` 返回或 `lnv_job_group_wait` 结束）、`indices`、`scratch`（长度至少 `count`）、`cancel_epoch` 与回调用户指针；`@return` `LNV_OK`、`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_OUT_OF_MEMORY` 或 `executor` 提交错误；任务被取消时 `on_done` 收到 `LNV_ERR_PRECONDITION`。

### 2.6 `PropertyGrid`（`T5-UI-06`）

- **定位**：面向工具/检查器场景的分分组、可搜索过滤、自动生成编辑器行（布尔开关、整数/浮点滑块或数字框、枚举下拉、颜色拾取触发、字符串输入、只读只显）的属性检视器。
- **元数据驱动数据源（`LnvPropertySource`）**：
  ```c
  typedef struct LnvPropertySource LnvPropertySource;

  typedef struct LnvPropertyEntry {
      uint32_t size;                /* = sizeof(LnvPropertyEntry)，对齐 §5 约定 */
      uint32_t id;
      const char *group_utf8;       /* NULL = 默认分组 */
      const char *name_utf8;
      const char *display_name_utf8;/* 可选，NULL 则用 name_utf8 */
      const char *description_utf8; /* 可选，悬停提示与无障碍描述 */
      LnvValueType type;            /* 复用 ui.h LNV_VALUE_*（无类型占位用 LNV_VALUE_NONE） */
      bool read_only;
      float min_value, max_value, step;
      const char *const *enum_names;
      uint32_t enum_count;
  } LnvPropertyEntry;

  LNV_INLINE LnvPropertyEntry lnv_property_entry_default(void)
  {
      LnvPropertyEntry e;
      e.size = (uint32_t)sizeof(LnvPropertyEntry);
      e.id = 0u;
      e.group_utf8 = NULL;
      e.name_utf8 = NULL;
      e.display_name_utf8 = NULL;
      e.description_utf8 = NULL;
      e.type = LNV_VALUE_NONE;
      e.read_only = false;
      e.min_value = 0.0f;
      e.max_value = 0.0f;
      e.step = 0.0f;
      e.enum_names = NULL;
      e.enum_count = 0u;
      return e;
  }

  typedef struct LnvPropertySourceVtbl {
      uint32_t size;
      uint32_t (*count)(const LnvPropertySource *src);
      LnvResult (*describe)(const LnvPropertySource *src, uint32_t index, LnvPropertyEntry *out_entry);
      LnvResult (*get_value)(const LnvPropertySource *src, uint32_t prop_id, LnvValue *out_val);
      LnvResult (*set_value)(LnvPropertySource *src, uint32_t prop_id, const LnvValue *val); /* read_only 可返回 UNSUPPORTED */
  } LnvPropertySourceVtbl;

  struct LnvPropertySource {
      const LnvPropertySourceVtbl *vtbl;
  };
  ```
- **内置适配器与公共控件 API（`include/lunivect/ui_pro.h`，`@stability experimental`）**：
  - 硬上限：`LNV_PROPERTY_GRID_MAX_ENTRIES = 4096u`。
  - 元数据属性（`PropertyGrid.json`）：`filterText`（String，默认 `""`）、`showDescriptions`（Bool，默认 `true`）、`nameColumnRatio`（Float，默认 `0.42`，范围 `[0.15, 0.85]`）、`rowHeight`（Float，默认 `28.0`，最小 `16.0`）、`scrollOffset`（Point，默认 `[0.0, 0.0]`）。
  - 事件：`onPropertyChange`（`LNV_UI_EVENT_PROPERTY_CHANGE`，冒泡路由）。
  - `LnvResult lnv_property_grid_set_source(LnvUi *ui, LnvNode property_grid, LnvPropertySource *source)`
    - `@thread ui-thread`；`@ownership` 借用 `ui` 与 `source`；`@return` `LNV_OK`、`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_STALE_HANDLE`、`LNV_ERR_OUT_OF_MEMORY`、`LNV_ERR_WRONG_THREAD`。
  - `LnvResult lnv_property_grid_refresh(LnvUi *ui, LnvNode property_grid)`
    - `@thread ui-thread`；`@ownership` 借用 `ui`；`@return` `LNV_OK`、`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_STALE_HANDLE`、`LNV_ERR_OUT_OF_MEMORY`、`LNV_ERR_WRONG_THREAD`。
  - `LnvResult lnv_property_grid_visible_count(const LnvUi *ui, LnvNode property_grid, uint32_t *out_count)`
    - `@thread ui-thread`；`@ownership` 借用 `ui`，写入 `*out_count`；`@return` `LNV_OK`、`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_STALE_HANDLE`、`LNV_ERR_WRONG_THREAD`。
  - `LnvResult lnv_property_grid_get_visible_entry(const LnvUi *ui, LnvNode property_grid, uint32_t visible_index, LnvPropertyEntry *out_entry, bool *out_is_group_header)`
    - `@thread ui-thread`；`@ownership` 借用 `ui`，写入 `*out_entry` 与可选 `*out_is_group_header`；`@return` `LNV_OK`、`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_NOT_FOUND`、`LNV_ERR_STALE_HANDLE`、`LNV_ERR_WRONG_THREAD`。
  - `LnvResult lnv_property_grid_toggle_group(LnvUi *ui, LnvNode property_grid, const char *group_utf8)`
    - `@thread ui-thread`；`@ownership` 借用 `ui` 与 `group_utf8`；`@return` `LNV_OK`、`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_NOT_FOUND`、`LNV_ERR_STALE_HANDLE`、`LNV_ERR_OUT_OF_MEMORY`、`LNV_ERR_WRONG_THREAD`。
  - `LnvResult lnv_property_grid_set_value(LnvUi *ui, LnvNode property_grid, uint32_t prop_id, const LnvValue *val)`
    - `@thread ui-thread`；`@ownership` 借用 `ui` 与 `val`，只读属性返回 `LNV_ERR_UNSUPPORTED`；`@return` `LNV_OK`、`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_NOT_FOUND`、`LNV_ERR_UNSUPPORTED`、`LNV_ERR_STALE_HANDLE`、`LNV_ERR_WRONG_THREAD`。
  - `LnvResult lnv_property_source_from_ui_node(LnvUi *ui, LnvNode target, LnvPropertySource **out_source)`
    - `@thread ui-thread`；`@ownership` 借用 `ui`，调用方拥有 `*out_source` 并须通过 `lnv_property_source_destroy` 释放；`@return` `LNV_OK`、`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_NOT_FOUND`、`LNV_ERR_STALE_HANDLE`、`LNV_ERR_OUT_OF_MEMORY`、`LNV_ERR_WRONG_THREAD`。
  - `void lnv_property_source_destroy(LnvPropertySource *source)`
    - `@thread ui-thread`；`@ownership` 交还 `source` 所有权并释放（允许 `NULL`）。

### 2.7 `DockSpace` 与布局序列化（`T5-UI-07`）

- **定位**：完整 IDE/工具型工作区停靠系统：支持任意层级的水平/垂直切分、标签页合并/重排、拖拽引导（左/右/上/下/中心合并）、最小尺寸与比例保持、拖拽分离为浮动窗口、拖回主窗口停靠，以及跨会话布局保存/恢复。
- **核心概念与 API**：
  - 面板以调用方提供的稳定字符串 `panel_id`（UTF-8，1..128 字节，禁止 NUL 与控制字符）标识，面板内容为普通 `LnvNode` 子树；
  - 布局树内部由 `SPLIT`（水平/垂直，含切分比例 `[0.05, 0.95]`）、`TABS`（面板 ID 列表 + 活动索引）、`FLOATING`（浮动窗口几何位置与内部子树）三类节点构成：
  ```c
  #define LNV_DOCK_MAX_JSON_BYTES     (256u * 1024u)
  #define LNV_DOCK_MAX_DEPTH          32u
  #define LNV_DOCK_MAX_NODES          1024u
  #define LNV_DOCK_MAX_PANELS         256u
  #define LNV_DOCK_MAX_FLOATING       32u
  #define LNV_DOCK_MAX_PANEL_ID_BYTES 128u
  #define LNV_DOCK_MAX_TITLE_BYTES    256u

  typedef uint32_t LnvDockDropZone;
  #define LNV_DOCK_DROP_CENTER 0u
  #define LNV_DOCK_DROP_LEFT   1u
  #define LNV_DOCK_DROP_RIGHT  2u
  #define LNV_DOCK_DROP_TOP    3u
  #define LNV_DOCK_DROP_BOTTOM 4u

  typedef struct LnvDockEventArgs {
      const char *panel_id;   /* 目标/活动面板 ID（仅在事件回调同步返回前有效，不可缓存指针） */
  } LnvDockEventArgs;

  typedef struct LnvDockPanelDesc {
      uint32_t size;
      const char *panel_id;   /* 唯一稳定标识 */
      const char *title_utf8;
      LnvNode content;        /* 面板内容子树（留在同一主 LnvUi 内，所有权移交 DockSpace；见 §7.2 Rev-OQ-1） */
      float min_width_dip;
      float min_height_dip;
      bool closable;
      bool floatable;
  } LnvDockPanelDesc;

  LNV_INLINE LnvDockPanelDesc lnv_dock_panel_desc_default(void)
  {
      LnvDockPanelDesc d;
      d.size = (uint32_t)sizeof(LnvDockPanelDesc);
      d.panel_id = NULL;
      d.title_utf8 = NULL;
      d.content.id = 0u;
      d.min_width_dip = 120.0f;
      d.min_height_dip = 80.0f;
      d.closable = true;
      d.floatable = true;
      return d;
  }
  ```
- **元数据属性与事件（`DockSpace.json`，`@stability experimental`）**：
  - 属性：`tabBarHeight`（Float，默认 `28.0`，最小 `18.0`）、`splitterThickness`（Float，默认 `4.0`，最小 `2.0`）、`allowFloating`（Bool，默认 `true`）、`allowClose`（Bool，默认 `true`）。
  - 事件：`onLayoutChange`（`LnvDockEventArgs`，`panel_id` 可为最后操作面板或 `NULL`；冒泡）、`onPanelClose`（`LnvDockEventArgs`，冒泡）、`onActivePanelChange`（`LnvDockEventArgs`，冒泡）。
- **交互、关闭请求、重入与无障碍语义规则（Revision 4 补充）**：
  - **关闭请求分离**：点击面板标签关闭按钮或触发关闭命令时，仅派发 `onPanelClose` 请求事件，**不自动移除面板**；应用决定关闭后调用 `lnv_dock_space_remove_panel` 才真正移除（以便编辑器先弹窗提示“未保存”）。当 `allowClose == false` 或 `desc->closable == false` 时不显示关闭按钮。
  - **参数校验与夹紧**：`split_ratio` 为 `NaN` 或 `Inf` 时返回 `LNV_ERR_INVALID_ARGUMENT`；有限值自动夹紧至 `[0.05, 0.95]`。`zone > LNV_DOCK_DROP_BOTTOM`，或 `anchor_panel_id != NULL` 且与目标 `panel_id` **按 UTF-8 字节内容相同**（自锚定，按字节内容比较而非 C 指针地址比较）时，返回 `LNV_ERR_INVALID_ARGUMENT`。
  - **回调重入安全**：在 `onPanelClose` / `onActivePanelChange` / `onLayoutChange` 回调中调用 `lnv_dock_space_remove_panel`、`lnv_dock_space_dock_panel`、`lnv_dock_space_float_panel` 或 `lnv_dock_space_load_layout` 必须安全（遵循 `src/ui/ui_internal.h` 的 `callback_depth` 与延迟销毁规则，回调返回后不得再解引用旧面板/旧布局树指针）。
  - **非拖拽停靠与键盘/语义映射**：面板标签右键菜单与快捷键提供“浮动 / 停靠到左·右·上·下（`Ctrl+Shift+方向键`）/ 合并到默认中心组（`Ctrl+Shift+M`）/ 关闭（`Ctrl+W` 或 `Delete`）”；在分屏布局下，当焦点位于某可见面板内容子树内时，关闭、切换与停靠快捷键均以**当前焦点所在面板**为目标。面板双向切换明确绑定 **`Ctrl+Tab`（正向循环）与 `Ctrl+Shift+Tab`（反向循环）**（**明确不使用 `LNV_MOD_PRIMARY`**，因 `include/lunivect/ui.h` 在 macOS 下将其映射为 `Command`，避免与系统 `Cmd+Tab` 切换应用冲突）。切换范围为当前焦点所属 `DockSpace` 内的全部已注册面板（按停靠树顺序依次遍历各标签组内面板，随后接浮动面板，首尾循环，不跨出到其他 `DockSpace`）。无障碍语义树映射复用 `LNV_ROLE_TAB_LIST`（每个 `TABS` 分组标签栏）、`LNV_ROLE_TAB`（单个面板标签，暴露选中与位置）、可关闭标签配套的 `LNV_ROLE_BUTTON` 关闭虚拟子项（执行 `LNV_SEM_ACTION_CLICK` 仅派发 `onPanelClose`）与 `LNV_ROLE_SPLITTER`（每个 `SPLIT` 分隔条，聚焦指定分隔条后支持方向键微调该分隔条比例）。
- **公共控件 API（`include/lunivect/ui_pro.h`，`@stability experimental`）**（所有写入口遵循 `UI` 全局不可变期约束：在布局或绘制回调期间调用返回 `LNV_ERR_PRECONDITION` 且不改变状态；只读查询入口允许在布局/绘制期间调用）：
  - `LnvResult lnv_dock_space_add_panel(LnvUi *ui, LnvNode dock, const LnvDockPanelDesc *desc, const char *anchor_panel_id, LnvDockDropZone zone, float split_ratio)`
    - 锚点与所有权规则：`anchor_panel_id == NULL` 指向默认中心组；工作区树为空时自动创建首个默认中心 `TABS` 组并加入该面板（`zone` 与 `split_ratio` 仍按上文校验合法性）；`anchor_panel_id != NULL` 但未匹配到已注册面板时返回 `LNV_ERR_NOT_FOUND`。成功时内部深度复制 `desc->panel_id` 与 `desc->title_utf8`，并将 `desc->content` 子树挂载归属 `dock`（同时受整棵 UI 树最大深度 256 限制）；**失败时不接管 `desc->content`**（调用方仍保有 `desc->content` 所有权且工作区状态不变）。
    - `@thread ui-thread`；`@ownership` 借用 `ui`、`desc`、`anchor_panel_id`，仅在返回 `LNV_OK` 时复制 `panel_id`/`title_utf8` 并接管 `desc->content` 归属 `dock`；`@return` `LNV_OK`、`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_INVALID_DATA`、`LNV_ERR_ALREADY_EXISTS`、`LNV_ERR_NOT_FOUND`、`LNV_ERR_PRECONDITION`、`LNV_ERR_LIMIT_EXCEEDED`、`LNV_ERR_STALE_HANDLE`、`LNV_ERR_OUT_OF_MEMORY`、`LNV_ERR_WRONG_THREAD`。
  - `LnvResult lnv_dock_space_remove_panel(LnvUi *ui, LnvNode dock, const char *panel_id)`
    - `@thread ui-thread`；`@ownership` 借用 `ui` 与 `panel_id`，移除面板并销毁其内容节点及关联浮动视口；`@return` `LNV_OK`、`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_NOT_FOUND`、`LNV_ERR_PRECONDITION`、`LNV_ERR_STALE_HANDLE`、`LNV_ERR_WRONG_THREAD`。
  - `LnvResult lnv_dock_space_activate_panel(LnvUi *ui, LnvNode dock, const char *panel_id)`
    - `@thread ui-thread`；`@ownership` 借用 `ui` 与 `panel_id`；`@return` `LNV_OK`、`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_NOT_FOUND`、`LNV_ERR_PRECONDITION`、`LNV_ERR_STALE_HANDLE`、`LNV_ERR_WRONG_THREAD`。
  - `LnvResult lnv_dock_space_float_panel(LnvUi *ui, LnvNode dock, const char *panel_id, LnvRect placement_hint)`（`placement_hint` 中 `x`/`y` 为 `RFC-0026` §2.2 虚拟桌面坐标［可为负；无全局定位平台如 Wayland/host 忽略］、`w`/`h` 为初始 DIP 尺寸请求；宿主未提供或拒绝浮动窗时返回 `LNV_ERR_UNSUPPORTED` 且面板保持原停靠位置）
    - `@thread ui-thread`；`@ownership` 借用 `ui` 与 `panel_id`；`@return` `LNV_OK`、`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_NOT_FOUND`、`LNV_ERR_PRECONDITION`、`LNV_ERR_UNSUPPORTED`、`LNV_ERR_LIMIT_EXCEEDED`、`LNV_ERR_STALE_HANDLE`、`LNV_ERR_OUT_OF_MEMORY`、`LNV_ERR_WRONG_THREAD`。
  - `LnvResult lnv_dock_space_dock_panel(LnvUi *ui, LnvNode dock, const char *panel_id, const char *anchor_panel_id, LnvDockDropZone zone, float split_ratio)`（将已存在的停靠面板或浮动面板重新停靠/拖回至 `anchor_panel_id`；`anchor_panel_id == NULL` 指向默认中心组，主停靠树为空时创建首组，非 `NULL` 且找不到对应已注册面板时返回 `LNV_ERR_NOT_FOUND`；失败时面板保持原停靠或浮动状态不变）
    - `@thread ui-thread`；`@ownership` 借用 `ui`、`panel_id`、`anchor_panel_id`；`@return` `LNV_OK`、`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_NOT_FOUND`、`LNV_ERR_PRECONDITION`、`LNV_ERR_LIMIT_EXCEEDED`、`LNV_ERR_STALE_HANDLE`、`LNV_ERR_OUT_OF_MEMORY`、`LNV_ERR_WRONG_THREAD`。
  - `LnvResult lnv_dock_space_is_floating(const LnvUi *ui, LnvNode dock, const char *panel_id, bool *out_floating)`
    - `@thread ui-thread`；`@ownership` 借用 `ui` 与 `panel_id`，写入 `*out_floating`；`@return` `LNV_OK`、`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_NOT_FOUND`、`LNV_ERR_STALE_HANDLE`、`LNV_ERR_WRONG_THREAD`。
  - `LnvResult lnv_dock_space_panel_count(const LnvUi *ui, LnvNode dock, uint32_t *out_count)`
    - `@thread ui-thread`；`@ownership` 借用 `ui`，写入 `*out_count`；`@return` `LNV_OK`、`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_STALE_HANDLE`、`LNV_ERR_WRONG_THREAD`。
  - `LnvResult lnv_dock_space_active_panel(const LnvUi *ui, LnvNode dock, char *out_buf, size_t buf_cap, size_t *out_len)`
    - `@thread ui-thread`；`@ownership` 借用 `ui`，写入调用方缓冲（不足返回 `LNV_ERR_LIMIT_EXCEEDED` 并在 `*out_len` 写入所需字节数，不含 NUL）；`@return` `LNV_OK`、`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_NOT_FOUND`、`LNV_ERR_LIMIT_EXCEEDED`、`LNV_ERR_STALE_HANDLE`、`LNV_ERR_WRONG_THREAD`。
  - `LnvResult lnv_dock_space_save_layout(const LnvUi *ui, LnvNode dock, LnvStrBuf *out_json)`
    - `@thread ui-thread`；`@ownership` 借用 `ui`，写入调用方 `out_json`（失败时保持 `out_json` 原样）；`@return` `LNV_OK`、`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_LIMIT_EXCEEDED`、`LNV_ERR_STALE_HANDLE`、`LNV_ERR_OUT_OF_MEMORY`、`LNV_ERR_WRONG_THREAD`。
  - `LnvResult lnv_dock_space_load_layout(LnvUi *ui, LnvNode dock, const char *json, size_t len)`
    - `@thread ui-thread`；`@ownership` 借用 `ui` 与 `json`，校验、不可变期、宿主浮动窗拒绝、视口上限、OOM 或重入失败时保持当前停靠与浮动布局原样并返回对应错误码（含 `LNV_ERR_UNSUPPORTED` / 宿主错误）；`@return` `LNV_OK`、`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_INVALID_DATA`、`LNV_ERR_LIMIT_EXCEEDED`、`LNV_ERR_PRECONDITION`、`LNV_ERR_UNSUPPORTED`、`LNV_ERR_STALE_HANDLE`、`LNV_ERR_OUT_OF_MEMORY`、`LNV_ERR_WRONG_THREAD`。
- **布局序列化格式、JSON 解析器归属与不可信输入契约（`fuzz_dock_layout`）**：
  - 采用 **UTF-8 版本化 JSON**（`{"version":1,"active":...,"default_center":...,"root":{...},"floating":[...]}`），便于用户检视、版本控制与错误诊断；其中可选 `"default_center"` 保存默认中心组内的稳定 `panel_id`（`null`、缺失或对应面板已不存在时确定性回退至首个叶组），确保左/上切分后重载仍保持原默认中心组归属；
  - **JSON 解析器来源与模块依赖方向（`AGENTS.md` §2 第 7 条）**：仓库内**不新写第二份 JSON 解析器**。将现有已经过 G-07 `lnvl_lsp` 长时 fuzz 且饱和的 `tools/lnvl-ls/lnvl_json.{h,c}`（受限 RFC 8259 DOM 解析与序列化器）提升为 **Core 内部组件**（如 `src/core/core_json_internal.{h,c}`，不进入 `include/lunivect/` 公共头，不暴露公共 ABI）：
    - **依赖方向**：`Lunivect::UI -> Core 内部 JSON`、`tools/lnvl-ls -> Core 内部 JSON`（`UI` 与 `lnvl-ls` 原本即依赖 `Lunivect::Core`，不引入新的外部库或反向依赖边）；
    - **需在 `lnvl_json.c` 上补齐的 4 项缺口**（当前实现核对自 `tools/lnvl-ls/lnvl_json.{h,c}`）：
      1. **可配置解析上限结构体 `LnvJsonLimits`**：当前 `lnvl_json.h:20-23` 硬编码 `16 MiB / 深度 64 / 262,144 DOM 节点 / 64 MiB arena`；改为接受可选 `const LnvJsonLimits *limits`（`NULL` 时保留 LSP 默认值），`DockSpace` 传入固定收紧上限（输入 ≤ `256 KiB`、DOM 容器深度 ≤ `36`［对应布局节点深度 `32` + 固定外层包装：主树 `+2`（文档对象 + `panels` 数组）、浮动树 `+4`（文档对象 + `floating` 数组 + 浮窗对象 + `panels` 数组），布局语义递归仍严格限 `32`］、DOM 节点 ≤ `16,384`、arena ≤ `2 MiB`）；
      2. **浮点读写辅助**：现有实现已有与 locale 无关的 `lnv_parse_f64` 与 `!isfinite(dval)` 拒绝（`lnvl_json.c:292-296`），但缺少 `lnv_json_get_f64`（兼容 `INT64`/`DOUBLE`）与 `lnv_json_write_f64`（基于 `lnv_format_f64`，拒绝 NaN/Inf），需补齐以读写切分比例与浮动窗口矩形；
      3. **重复对象键校验**：`lnvl_json_obj_get` 当前为线性首匹配；`DockSpace` 语义校验层须拒绝同一对象内出现重复键；
      4. **嵌入 NUL 校验**：`jp_parse_string_raw_` 允许 `\u0000`；`DockSpace` 的 `panel_id` 校验须检查 `len == strlen(data)` 且不含 `< 0x20` 控制字符。
  - **严格解析上限**：输入字节 ≤ **256 KiB**、最大嵌套深度 ≤ **32**、最大布局节点数 ≤ **1,024**、最大面板数 ≤ **256**、最大浮动窗口数 ≤ **32**、`panel_id` ≤ 128 字节；
  - **容错与原子性**：反序列化先在临时布局结构中完整解析并校验（含未知 `version` 拒绝、NaN/Inf/越界比例拒绝、重复键与重复 `panel_id` 拒绝），校验全部通过后再原子替换当前布局；若布局中引用已不存在的面板则忽略，若当前已注册面板未出现在布局中则回落到默认中心组（绝不丢失或泄漏内容 `LnvNode`）；解析失败时当前布局原样保持不变并返回 `LNV_ERR_INVALID_DATA`。
- **多窗口浮动宿主协调、节点归属与跨平台定位降级（Revision 2 修订，见 §7.2 `Rev-OQ-1`）**：
  - **节点归属（解决 `LnvNode` 绑定单 `LnvUi` 的限制）**：按 §7.2 `Rev-OQ-1` 推荐方案 A，浮动面板的 `LnvNode` 子树始终保留在主 `LnvUi` 内（保持数据绑定、命令作用域、主题与句柄零迁移），由 `LnvUi` 新增次级视口布局/绘制/事件入口（以 `uint64_t viewport_id` 区分，主窗口为 `0`），不再构造独立 `sub_ui`；
  - **浮动窗口坐标单位与跨平台降级（2026-12-20 勘误，Claude 定案，PR #318）**：
    - 布局 JSON `"floating"` 条目的 `x`/`y`、`lnv_dock_space_float_panel` 与 `LnvUiHostServices::create_floating_window` 的 `placement_hint.x`/`y` 统一为 **`RFC-0026` §2.2 虚拟桌面坐标**，且 **`x`/`y` 指客户区左上角**（与 `lnv_platform_window_get_position`/`set_position`、`client_to_desktop` 同一空间，可为负；原生标题栏与外框位于 `y` 上方与四周），`w`/`h` 仍为 **DIP**；`LnvApp` 保存与恢复时直接读写虚拟桌面坐标，不做比例乘除，跨比例移动时按目标屏 `content_scale` 重新应用 DIP `w`/`h`，并读回 `get_position` 最多修正两次以消除跨 DPI 标题栏高度变化造成的客户区漂移；
    - 次级视口位置仅由 `LnvApp` 通过内部接口上报，`LNV_EVENT_WINDOW_MOVED` 携带 DIP 坐标、不用于更新次级视口桌面位置；可见判断检查外框标题栏 `[x - 左, x + w + 右) × [y - 上, y)` 是否与任意屏的 `usable_*` 达到最小可抓尺寸（目标屏按整个外框与各屏相交面积最大决定）；屏幕移除或标题栏落出可见区时，`LnvApp` 将整个外框拉回最近一块显示器的 `usable_*` 内，放不下时优先保证标题栏在内（`y >= usable_y + 上`）；跨两块屏摆放且标题栏可点到的窗口保持原坐标不变；
    - **Wayland / 嵌入 `host` 后端降级**：无全局定位能力时，`placement_hint` 的 `x`/`y` 仅保留为最后一次提示值，`w`/`h` 正常生效；当宿主未提供 `create_floating_window` 或其返回 `LNV_ERR_UNSUPPORTED` 时，浮动功能安全降级为禁用（`lnv_dock_space_float_panel` 返回 `LNV_ERR_UNSUPPORTED`，拖拽保持在主窗口内停靠）；
  - 在 `LnvUiHostServices`（`include/lunivect/ui.h:89`，首字段 `uint32_t size`）末尾按 `RFC-0021` 追加三个可选回调（经 `LNV_DESC_HAS` 判定，旧宿主传 `NULL` 时安全退化为仅限单窗口停靠与主视口 IME，符合 `RFC-0021` §4.2）：
  ```c
  LnvResult (*create_floating_window)(void *user, const char *title_utf8, LnvRect placement_hint,
                                      LnvViewportId viewport, uint64_t *out_host_win_id);
  void (*destroy_floating_window)(void *user, uint64_t host_win_id);
  LnvResult (*set_text_input_viewport)(void *user, LnvViewportId viewport, bool enabled, LnvRect caret_dip);
  ```
  - `LnvApp` 实现上述回调，负责维护辅助平台窗口的渲染、DPI 同步与事件路由；辅助窗口关闭时通知 `DockSpace` 把面板收回到主工作区或触发面板关闭事件。

- **用鼠标和手指拖标签（2027-01-01 加，架构师任务 11b）**。行为照 `RFC-0040` 的拖动：取消、`Esc`、触摸、光标和读屏都一样，也挂在它的同一张表上（`LnvUiDragHooks_`），应用的节点收不到它的 `onDragOver`、`onDrop`、`onDragFinish`。但不带上整个拖放引擎，引导拖动自己一份（`src/ui/ui_tab_drag.c`）：引擎约 90 KB，应用没有打开拖放时用 `DockSpace` 不该付。所以不用应用先打开拖放，打开了也互不妨碍；`lnv_ui_cancel_drag` 只管应用自己的拖动。鼠标按住标签走过拖动距离就开始，手指长按开始。拖动期间不动布局树，松开才改，改一次发一次 `onLayoutChange`。
  - **浮动窗从此有自己的标签栏和布局树**（以前窗口里只有面板的内容）：能并排、能合并标签，和主窗口里一样画、一样操作。因此 `dock_panel`、`add_panel` 的锚点可以是浮动着的面板（以前返回 `LNV_ERR_INVALID_ARGUMENT`），布局文件里一个浮动窗可以有几个面板和切分（以前返回 `LNV_ERR_UNSUPPORTED`），旧文件照样能读。窗口标题是它当前面板的标题。关掉一个浮动窗，里面的面板按顺序回到默认中心组。
  - 一个面板在哪里松开会怎样：

    | 鼠标在哪里 | 画什么 | 松开以后 |
    |---|---|---|
    | 自己那一组的标签栏 | 标签跟着鼠标，别的让开（和 `TabView` 同一份代码；固定的只在固定的里面换）。开始换以后，出了标签栏 8 DIP 以内还算在里面 | 换位置；回到原位就什么都不做 |
    | 一组的内容上 | 组中央五个标记（左、右、上、下、中），鼠标那一个亮着，面板会占的那块地方盖一层强调色。鼠标在标记上就是它；不在标记上时，离边不到四分之一是那一边，其余是中间。内容的宽或高不到 112 DIP 时不画标记，只按四分之一算 | 左右上下：切开那一组，各占一半；中间：成为那一组最后一个标签。不能浮动的面板不进浮动窗 |
    | 别的组的标签栏 | 同“中间” | 同“中间” |
    | 离整个 `DockSpace`（或浮动窗）的边 16 DIP 以内，上边从标签栏下面算起；只有一组时没有 | 鼠标在窗口里时四边中点就各有一个标记，鼠标在标记上也算；和那一组的五个标记会叠在一起的那个不画，也不算 | 沿整条边停靠，占四分之一（不小于面板的最小尺寸） |
    | 窗口外面，或者窗口里 `DockSpace` 以外 | 没有引导 | 窗口外面：在那里成为浮动窗，鼠标还在标签上，大小是它原来那一组的大小。`allowFloating` 或 `floatable` 为假、没有宿主、宿主拒绝：留在原处，指针是禁止的样子。窗口里 `DockSpace` 以外：留在原处 |
    | 另一个浮动窗或主窗口上 | 那个窗口里的引导 | 停到那里；来的那个浮动窗空了就关掉 |

  - 盖着强调色的那一块就是放下以后面板真正占的地方，最小尺寸算在内，不是大概（用例逐次核对）。除了在自己标签栏里，鼠标旁边一直跟着半透明的标签。
  - 放下以后布局和原来一样（只差比例）就是原地不动：什么都不做，不发 `onLayoutChange`。单独在一个浮动窗里的面板放到空处也不动，移动窗口用它的标题栏。
  - 左右按看到的算，从右到左的界面里也是。引导没有动画，直接出现；高对比度下是实色的标记和两像素的框。
  - **当作取消**：`Esc`、来的窗口失去焦点或者关掉、系统收回指针、那个面板被程序删掉或者搬走、`load_layout`、`DockSpace` 停用、藏起来或者离开界面。拖动中按别的鼠标键不理会。别的面板变了不取消，引导跟着新的布局算。
  - **读屏**：换位置和停靠以后念“移到第几个，共几个”（`LNV_UI_STR_DRAG_MOVED`，在它的新标签栏里），成为浮动窗时由新窗口自己念标题；没有成就念“不能放在这里”。
  - **窗口之间怎么找**：`LnvApp` 本来就把浮动窗在桌面上的位置告诉界面，现在也告诉主窗口的。浮动窗盖在主窗口上面，后用过的盖在先用过的上面。应用打开了拖放时还会问系统那一点上有没有别的程序的窗口盖着，有就当作窗口外面。Wayland 不告诉程序窗口在哪里：能拖出来成为浮动窗（放在哪里由系统定），从一个窗口拖到另一个做不到，用键盘（`KI-2302`）。
  - **不做**：拖标签栏的空白处搬整组；拖浮动窗的系统标题栏时出引导（`KI-2301`）。
  - **体积**（Windows x64 Release，`hello-ui`、画廊和 `examples/dock-demo`，和动手以前的 `b01443e5d` 比，浮动窗有自己的标签一起算）：用 `DockSpace` 的程序多约 32 KB（`dock-demo` 4 556 800 → 4 588 544 字节，画廊 +34 816）。不用的程序少约 11 KB（`hello-ui` 4 118 528 → 4 107 776）：以前界面收到“关窗口”就直接叫 `DockSpace`，每个有界面的程序因此都带着它的一部分；现在由它加第一个面板时登记。`tools/checks/check_drag_zero_link.py` 看着，以后再带进来检查会失败。

#### 2.7.1 多视口（Secondary Viewports，依 `Rev-OQ-1` 方案 A 定案）

本节定义 `LnvUi` 支撑 `DockSpace` 浮动窗口所需的全部多视口公共契约（新增符号位于 `include/lunivect/ui.h`，初始标注 `@stability experimental`，不破坏任何既有单窗口或 `stable` 结构体 ABI）：

1. **视口定义、隔离规则与生命周期**：
   - `typedef uint64_t LnvViewportId;`；主视口固定为 `#define LNV_VIEWPORT_MAIN 0ull`（对应 `lnv_ui_root(ui)`），次级视口为非零单调 ID，单 `LnvUi` 硬上限 `#define LNV_UI_MAX_VIEWPORTS 32u`（与最大浮动窗口数一致）。
   - 每个次级视口绑定主 `LnvUi` 内的一棵节点子树根（由 `DockSpace` 浮动面板指定）。该视口根及其全部后代**自动从主视口（`LNV_VIEWPORT_MAIN`）的布局、绘制与指针命中测试中排除**，但继续留在主 `LnvUi` 的同一节点表、主题、数据绑定与命令作用域内。
   - **创建与销毁归属**：次级视口的创建/销毁由 `DockSpace` 通过 `src/ui/ui_internal.h` 内部函数（`lnv_ui_viewport_create_` / `lnv_ui_viewport_destroy_`）完成，并与 `LnvUiHostServices::create_floating_window` / `destroy_floating_window` 一一配对，不对外暴露脱离 `DockSpace` 管理的裸视口创建函数；若视口根节点被 `lnv_node_destroy` 销毁，`LnvUi` 自动注销对应视口并通知宿主销毁浮动窗口。
   - 既有单窗口入口（`lnv_ui_begin_frame`、`lnv_ui_push_event`、`lnv_ui_draw`、`lnv_ui_semantic_root`）语义完全不变，等价于 `viewport == LNV_VIEWPORT_MAIN`。

2. **公共函数签名、线程与更新契约（`include/lunivect/ui.h`）**：
   ```c
   typedef uint64_t LnvViewportId;
   #define LNV_VIEWPORT_MAIN 0ull
   #define LNV_UI_MAX_VIEWPORTS 32u

   typedef struct LnvUiViewportMetrics {
       uint32_t size;          /* = sizeof(LnvUiViewportMetrics) */
       float width;            /* 视口宽度（DIP，>= 0） */
       float height;           /* 视口高度（DIP，>= 0） */
       float content_scale;    /* 像素/DIP 缩放比（> 0，各视口独立以适配不同 DPI 显示器） */
   } LnvUiViewportMetrics;

   LNV_INLINE LnvUiViewportMetrics lnv_ui_viewport_metrics_default(void)
   {
       LnvUiViewportMetrics m;
       m.size = (uint32_t)sizeof(LnvUiViewportMetrics);
       m.width = 0.0f;
       m.height = 0.0f;
       m.content_scale = 1.0f;
       return m;
   }

   /**
    * 更新指定视口的逻辑尺寸与 DPI 缩放（在 lnv_ui_update 前调用；各视口可处于不同 DPI 显示器）。
    * @thread owner-thread
    * @ownership Borrows `ui` and `metrics`.
    * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION,
    *         or LNV_ERR_WRONG_THREAD.
    * @stability experimental
    */
   LNV_API LnvResult lnv_ui_set_viewport_metrics(LnvUi *ui, LnvViewportId viewport,
                                                 const LnvUiViewportMetrics *metrics);

   /**
    * 向指定视口投递输入事件（指针坐标为该视口局部 DIP；`viewport == LNV_VIEWPORT_MAIN` 等价于 lnv_ui_push_event）。
    * @thread owner-thread
    * @ownership Copies `event` and referenced strings into `ui`.
    * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_LIMIT_EXCEEDED,
    *         LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
    * @stability experimental
    */
   LNV_API LnvResult lnv_ui_push_event_viewport(LnvUi *ui, LnvViewportId viewport,
                                                const LnvEvent *event);

   /**
    * 将指定视口子树绘制到对应窗口的 LnvCanvas（`viewport == LNV_VIEWPORT_MAIN` 等价于 lnv_ui_draw）。
    * @thread owner-thread
    * @ownership Borrows `ui` and `canvas`.
    * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION,
    *         or LNV_ERR_WRONG_THREAD.
    * @stability experimental
    */
   LNV_API LnvResult lnv_ui_draw_viewport(LnvUi *ui, LnvViewportId viewport, LnvCanvas *canvas);

   /**
    * 切换当前 OS 激活窗口对应的活动视口（触发跨视口焦点转移规则，见第 3 条）。
    * @thread owner-thread
    * @ownership Borrows `ui`.
    * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, or LNV_ERR_WRONG_THREAD.
    * @stability experimental
    */
   LNV_API LnvResult lnv_ui_set_active_viewport(LnvUi *ui, LnvViewportId viewport);

   /**
    * 查询当前活动视口 ID（非法调用返回 LNV_VIEWPORT_MAIN）。
    * @thread owner-thread
    * @ownership Read-only query.
    * @return Active LnvViewportId.
    * @stability experimental
    */
   LNV_API LnvViewportId lnv_ui_active_viewport(const LnvUi *ui);

   /**
    * 查询指定视口的语义树根节点（未知视口或非法线程返回 {0}）。
    * @thread owner-thread
    * @ownership Read-only query.
    * @return Semantic root id for `viewport`, or {0}.
    * @stability experimental
    */
   LNV_API LnvSemanticId lnv_ui_semantic_root_for_viewport(const LnvUi *ui, LnvViewportId viewport);

   /**
    * 查询语义节点所属视口 ID（未知节点返回 LNV_VIEWPORT_MAIN）。
    * @thread owner-thread
    * @ownership Read-only query.
    * @return Owning LnvViewportId.
    * @stability experimental
    */
   LNV_API LnvViewportId lnv_ui_semantic_viewport(const LnvUi *ui, LnvSemanticId id);
   ```
   - **`lnv_ui_update` 统一驱动**：每帧仍只需调用**一次** `lnv_ui_update(ui)`——统一执行投递任务、推进共享动画时钟、按序派发所有带 `viewport` 标签的排队事件、调和样式/绑定、按各视口独立的 `LnvUiViewportMetrics` 排版主视口及全部脏次级视口，并在末尾统一派发语义事件。随后宿主按需对每个需要重绘的原生窗口调用 `lnv_ui_draw_viewport(ui, vp, canvas)`。

3. **焦点与活动视口规则**：
   - 整个 `LnvUi` 始终保持**单一全局键盘焦点节点**（`focused_node`），同时维护当前活动视口（`active_viewport`，初始为 `LNV_VIEWPORT_MAIN`）以及每个视口最近一次聚焦节点的弱句柄缓存。
   - 操作系统激活主窗口或任意浮动窗口时，宿主调用 `lnv_ui_set_active_viewport(ui, vp)`（或经 `lnv_ui_push_event_viewport` 收到窗口获焦事件自动触发）：若当前 `focused_node` 不属于新 `vp`，先在旧焦点节点派发 `LNV_UI_EVENT_FOCUS_LOST`，再恢复新 `vp` 缓存的焦点节点（失效则聚焦该视口内首个可聚焦节点，否则焦点置空）。
   - **键盘与文本输入路由（两层边界澄清）**：
     - **直接 / 嵌入式 UI（`lnv_ui_push_event` / `lnv_ui_push_event_viewport`）**：所有有效键盘（`KEY_DOWN`/`KEY_UP`）与文本输入（`TEXT_INPUT`/`TEXT_EDITING`）事件按当前单一全局 `focused_node` 路由（无焦点时落到 `active_viewport` 根），保障单视口及全局焦点嵌入式宿主稳定送达；但若显式投递到某一视口 `vp` 的 `TEXT_INPUT`/`TEXT_EDITING` 在入队时该视口已失焦，或自入队至 `lnv_ui_update` 期间焦点已离开 `vp`（或目标为非活动次级视口且该视口无焦点），一律**静默丢弃**，绝不退回来源视口根（避免根本身即为已失焦编辑控件或挂有应用级处理器时误收旧提交），也不串入新焦点控件。
     - **原生 `LnvApp` / `LnvPlatform` 交界**：`LnvApp` 经内部原生会话通道入队 `TEXT_INPUT`/`TEXT_EDITING`，在入队时与 `lnv_ui_update` 消费时双向校验来源视口处于活跃聚焦且 `ime_active == true`、焦点节点未变更且会话代数一致；任何已失效的原生文本输入均直接丢弃，绝不投给视口根或新控件。
     - `Tab`/`Shift+Tab` 顺序遍历限定在 `active_viewport` 对应子树内循环。

4. **语义与无障碍**：
   - 每个视口各自维护独立语义根（`lnv_ui_semantic_root_for_viewport(ui, vp)`），主视口语义树不包含已分离到次级视口的子树；`LnvSemanticInfo`（已带 `uint32_t size`）末尾按 `RFC-0021` 追加 `LnvViewportId viewport`。
   - Windows UIA 桥（`src/app/a11y_win32.cpp`）：`LnvApp` 为每个浮动窗口的 `HWND` 维护 `HWND -> viewport_id` 映射，`WM_GETOBJECT` 返回对应 `lnv_ui_semantic_root_for_viewport(ui, vp)` 的根 Provider。
   - **语义事件带视口（不破坏既有 `LnvSemanticEvent` 稳定 ABI）**：既有 `LnvSemanticEvent` 布局与 `lnv_ui_set_semantic_observer` 保持完全不变；新增带 `size` 与 `viewport` 字段的事件包装及 V2 观察者注册接口，确保即使在 `LNV_SEM_EVENT_NODE_DESTROYED`（节点已销毁）时也能精确获知原所属视口并路由到对应 `HWND`：
     ```c
     typedef struct LnvSemanticEventV2 {
         uint32_t size;             /* = sizeof(LnvSemanticEventV2) */
         LnvViewportId viewport;    /* 事件所属视口（含 NODE_DESTROYED 销毁前视口） */
         LnvSemanticEvent base;     /* 既有事件载荷 */
     } LnvSemanticEventV2;

     typedef void (*LnvSemanticObserverV2Fn)(LnvUi *ui, const LnvSemanticEventV2 *events,
                                             uint32_t count, void *user);

     /**
      * Register or clear (fn == NULL) a viewport-aware semantic observer (RFC-0023 §2.7.1).
      * Replaces any previously registered observer (v1 or v2).
      * @thread owner-thread
      * @ownership Borrows `user` until replaced or `ui` is destroyed.
      * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
      * @stability experimental
      */
     LNV_API LnvResult lnv_ui_set_semantic_observer_v2(LnvUi *ui, LnvSemanticObserverV2Fn fn, void *user);
     ```

5. **输入法（IME）**：
   - 控件调用既有 `lnv_widget_set_text_input(self, enabled, caret)` 时，传入的 `caret` 仍为控件所在视口的局部 DIP 坐标。`LnvUi` 自动解析 `self->node` 所属 `viewport`：
     - 若宿主在 `LnvUiHostServices` 中提供了 `set_text_input_viewport`（通过 `LNV_DESC_HAS` 判定），优先调用 `set_text_input_viewport(user, viewport, enabled, caret)`，由平台层（`LnvApp`）将其映射到对应原生窗口的物理像素坐标以定位系统 IME 候选框；
     - 若旧宿主未提供 `set_text_input_viewport`，仅在 `viewport == LNV_VIEWPORT_MAIN` 时回退调用旧 `set_text_input`。
   - 活动视口切换或焦点离开可编辑控件时，`LnvUi` 自动向原视口发送 `enabled = false` 关闭候选框。

6. **跨视口拖放（与 `T5-PLAT-01` 对外拖放的分工）**：**被 `RFC-0040` 取代（2026-12-24）**，下面几条不再实现：面板跨窗口拖动改用 `RFC-0040` 的拖动（离开窗口后是系统拖动），`LnvApp` 不按全局坐标找窗口。
   - **职责边界**：`T5-UI-07` 的跨视口拖拽仅负责**同一进程、同一 `LnvUi` 内**主窗口与浮动窗口之间的 `DockSpace` 面板停靠/分离；`T5-PLAT-01` 负责面向外部进程的 OS 原生拖放（文件/文本/MIME 负载、OLE/Cocoa/Wayland DND）。两者互不重叠：只要拖动的是 `DockSpace` 内部面板且未启动外部 MIME 负载，走本节进程内视口转交；拖入外部文件或向外应用拖出数据走 `T5-PLAT-01`。
   - **指针事件转交规则**：
     - 拖拽开始（`LNV_UI_EVENT_DRAG_START`）时由源视口持有指针捕获，`DockSpace` 进入面板拖拽态；
     - 在提供全局窗口坐标的桌面平台（Windows / macOS / X11）：拖拽期间 `LnvApp` 按指针全局坐标命中本进程内所有已注册视口窗口，将 `LNV_UI_EVENT_DRAG_MOVE` 以**目标视口的 `viewport_id` 及该视口局部 DIP 坐标**投递给 `lnv_ui_push_event_viewport`（跨出上一视口时清除其停靠引导高亮）；松开时将 `LNV_UI_EVENT_DRAG_END` 投递给目标视口完成停靠，若释放在所有本进程窗口之外且面板允许浮动，则触发 `create_floating_window` 分离为浮动窗口；
     - 在禁止全局坐标的平台（Wayland）：指针在当前窗口内正常显示停靠引导；移入本进程另一已打开视口窗口时，由该窗口收到的 `POINTER_ENTER`/`POINTER_MOVE` 触发 `LnvApp` 将拖拽目标视口切换至新窗口继续停靠；若合成器不支持 `xdg-toplevel-drag-v1`，拖出窗口外不强行按坐标创建浮动窗，改为通过面板标题栏命令/菜单显式调用 `lnv_dock_space_float_panel`。

---

## 3. 专业工具扩展控件（`Lunivect::Ext`，`LNV_ENABLE_EXT`）

扩展控件均通过 `Lunivect::UI` 公共控件注册机制注册，不侵入 `src/ui/` 内部私有头；关闭 `LNV_ENABLE_EXT=OFF` 时零编译、零符号进入目标产物（配零链接正反证守卫）。

### 3.1 通用 64 位只读分块数据源 `LnvByteSource`（`include/lunivect/ext/byte_source.h`）

服务于 `HexView`、`MemoryView`、`DisassemblyView` 与 `apps/binary-viewer` 的 4 GB+ 大文件访问（`01-reference-apps.md` §4：随机跳转 ≤ 16 ms、内存映射只读）：

```c
typedef struct LnvByteSource LnvByteSource;

typedef struct LnvByteSourceVtbl {
    uint32_t size;
    uint64_t (*byte_size)(const LnvByteSource *src);
    /**
     * 从 64 位字节偏移 `offset` 最多读取 `len` 字节到 `dst`。
     * 越界部分截断，实际读取字节数写入 `*out_read`（可为 0）。
     * @thread ui-thread（实现可内部缓存页或使用只读内存映射）
     */
    LnvResult (*read)(const LnvByteSource *src, uint64_t offset,
                      uint8_t *dst, size_t len, size_t *out_read);
    /** 可选：读取基地址（如进程虚拟地址基址，用于地址列显示）；NULL 表示基址 0。 */
    uint64_t (*base_address)(const LnvByteSource *src);
} LnvByteSourceVtbl;

struct LnvByteSource {
    const LnvByteSourceVtbl *vtbl;
};

/* 打开标志（默认 0：安全按需 seek+read + 固定 LRU 页缓存；整文件映射须显式开启） */
typedef uint32_t LnvByteSourceFlags;
#define LNV_BYTE_SOURCE_DEFAULT   0u
/**
 * 显式允许在 64 位平台上尝试整文件只读内存映射（LnvFileSystem::map）。
 * 风险警告：若映射中的文件在读取期间被其他进程截断，访问映射区在 POSIX 上会触发 SIGBUS，
 * 在 Windows（网络盘/可移动介质）上会触发 EXCEPTION_IN_PAGE_ERROR；库内无法安全捕获，
 * 进程将直接崩溃。仅在调用方明确确认目标文件只读且不会被并发截断时开启。
 */
#define LNV_BYTE_SOURCE_ALLOW_MAP 0x1u

/* 内置适配器：基于 Core const LnvFileSystem（默认 seek+read + LRU 页缓存；仅 ALLOW_MAP 才尝试 map）。
 * @ownership 借用 `fs`，调用方须保证 `fs` 存活至 lnv_byte_source_destroy(source)。
 * 打开时校验 LNV_DESC_HAS(fs, LnvFileSystem, seek) && fs->seek != NULL，不支持 seek 返回 LNV_ERR_UNSUPPORTED。 */
LNV_API LnvResult lnv_byte_source_open_file(LnvContext *ctx, const LnvFileSystem *fs,
                                            const char *path, uint32_t cache_pages,
                                            LnvByteSourceFlags flags,
                                            LnvByteSource **out_source);
LNV_API void lnv_byte_source_destroy(LnvByteSource *source);
```

- **4 GB+ 安全**：所有偏移与长度严格采用 `uint64_t`，严禁强转为 `uint32_t` 或 `float` 行像素偏移（滚动条采用归一化 `double` 进度 + `uint64_t top_row` 锚点，避免单精度 `float` 在 > 2^24 像素时精度丢失）。
- **默认按需读取与页缓存硬上限（OQ-3 定案）**：默认（`flags == 0`）始终走 `LnvFileSystem::seek` + `read` + 固定容量 LRU 页缓存（每页 64 KiB，`cache_pages` 钳位在 `[4, 1024]`，默认 64 页 = 4 MiB），单次随机跳转仅需 1 次 64 KiB `read`，满足 ≤ 16 ms 指标且在外部并发截断文件时安全返回 `LNV_ERR_IO`（绝不触发 `SIGBUS` / `EXCEPTION_IN_PAGE_ERROR`）。仅当调用方显式传入 `LNV_BYTE_SOURCE_ALLOW_MAP` 且处于 64 位平台、文件系统支持 `map` 时才走整文件只读映射（失败则自动回落至分页缓存）。

### 3.2 第一批扩展控件（`T5-EXT-01`）

> 不进 1.0，由软件用 `RFC-0043` 自己写（2026-12-26，`docs/decisions/2026-12-26-software-features-out-of-1.0.md`）。设计留着作参考。

1. **`CodeEditor`**（`include/lunivect/ext/code_editor.h`）：
   - 复用 `TextArea` 行存储与编辑内核，叠加：行号边栏（gutter）、当前行高亮、可折叠行区间、基于词法标记（token）回调的按可见行增量语法高亮：
   ```c
   typedef struct LnvCodeToken {
       uint32_t start_byte; /* 行内 UTF-8 字节偏移 */
       uint32_t len_bytes;
       uint16_t style_id;   /* 映射到编辑器调色板（关键字/字符串/注释/数字/类型/指令/寄存器等） */
       uint16_t flags;
   } LnvCodeToken;

   typedef struct LnvCodeHighlighterVtbl {
       uint32_t size;
       /** 为行 `line_index` 生成有序、不重叠的 token，返回写入条数；传入上一行末尾状态 `in_state`，输出本行末尾状态。 */
       uint32_t (*tokenize_line)(void *user, uint32_t line_index, const char *line_utf8, size_t len,
                                 uint64_t in_state, uint64_t *out_state,
                                 LnvCodeToken *out_tokens, uint32_t max_tokens);
   } LnvCodeHighlighterVtbl;
   ```
   - 折叠状态与行状态缓存支持 10 万行虚拟化编辑，滚屏仅对可见行窗口（+ 上下缓冲 32 行）词法着色。

2. **`TerminalView`**（`include/lunivect/ext/terminal_view.h`）：
   - 纯视图与 VT100/ANSI/CSI/SGR 子集屏幕缓冲控件（**不内置 PTY/子进程启动**，字节流由调用方经 `lnv_terminal_view_feed(ui, node, bytes, len)` 推入，键盘输入通过 `LNV_UI_EVENT_TERMINAL_INPUT` 回调发出，确保跨平台纯函数可测与安全隔离）。
   - 支持能力：固定等宽字符网格、256 色与 24-bit 真彩 SGR、光标移动/清屏/滚动区、环形回滚缓冲（默认 4,000 行，硬上限 **100,000 行**）、网格列/行上限 **512 × 512**、鼠标选区与纯文本复制。
   - **安全与 fuzz**：未知/畸形 CSI/OSC 序列按 ECMA-48 状态机静默丢弃（单序列参数上限 16 个、OSC 负载上限 4 KiB），单次 `feed` 上限校验，配独立 `fuzz_terminal_vt` 目标。

3. **`Timeline`**（`include/lunivect/ext/timeline.h`）：
   - 多轨道时间轴编辑控件：标尺缩放（毫秒/帧）、播放头（playhead）拖拽、轨道分组、关键帧/区间片段选中与拖拽。
   - 数据经 `LnvTimelineModel` 回调（轨道列表、片段/关键帧读写与移动提交）提供，并可选桥接 `RFC-0016` `LnvTimeline` 播放进度（只读当前时间与标记点），不强绑定 `Animation` 内部实现。

4. **`WaveformView` 与 `SpectrumView`**（`include/lunivect/ext/audio_views.h`）：
   - 将 `apps/player-demo` 中的波形与频谱绘制沉淀为可复用控件；
   - `WaveformView` 接收按峰值对 `(min_f32, max_f32)` 提供的多级 LOD 峰值数据、播放进度 `[0, 1]`、缩放与点击/拖拽跳转事件（`onSeek`）；
   - `SpectrumView` 接收 `const float *bins_db`（长度 16..4096）与峰值保持衰减参数（`peakDecayPerSec`），支持线性/对数频率轴与柱状/曲线模式；
   - 两控件零依赖 `Lunivect::Audio`，仅依赖 `Render2D` 与 `UI`。

### 3.3 第二批扩展控件（`T5-EXT-02`）

> 不进 1.0，由软件用 `RFC-0043` 自己写（2026-12-26，`docs/decisions/2026-12-26-software-features-out-of-1.0.md`）。设计留着作参考。

1. **`HexView`**（`include/lunivect/ext/hex_view.h`）：
   - 绑定 `LnvByteSource`；支持 64 位地址列、可配每行字节数（8/16/32，默认 16）、十六进制区与 ASCII 区同步选区与光标、字节范围高亮标注（如节/段着色）、64 位偏移即时跳转 `lnv_hex_view_goto(ui, node, uint64_t offset)`。
   - 仅按视口可见行数（通常 30–80 行，约 1–2 KiB）调用 `LnvByteSource::read`，保证 4 GB 文件任意跳转与滚屏稳定 ≤ 16 ms 且稳态零分配增长。

2. **`MemoryView`**（`include/lunivect/ext/memory_view.h`）：
   - 面向调试/内存检视：基于 `LnvByteSource` 按可配字宽（`u8`/`u16`/`u32`/`u64`/`f32`/`f64`）与端序（LE/BE）显示结构化内存列；支持保留上一快照对比字节差异高亮（`changed` 样式类）。

3. **`DisassemblyView`**（`include/lunivect/ext/disassembly_view.h`）：
   - 虚拟化指令行视图，底层与具体反汇编库（`ADR-0021`）完全解耦，通过 `LnvDisasmProvider` 回调按地址区间/行号提供结构化指令（地址、原始机器码字节、助记符、操作数 token、标签/符号名、交叉引用目标地址）：
   ```c
   #define LNV_DISASM_FLAG_BRANCH            (1u << 0)
   #define LNV_DISASM_FLAG_CALL              (1u << 1)
   #define LNV_DISASM_FLAG_FUNC_ENTRY        (1u << 2)
   #define LNV_DISASM_FLAG_LABEL             (1u << 3)
   #define LNV_DISASM_FLAG_HAS_BRANCH_TARGET (1u << 4) /* 置位时 branch_target 有效（允许 0x0 地址） */

   typedef struct LnvDisasmLine {
       uint32_t size;             /* = sizeof(LnvDisasmLine)，对齐 §5 约定 */
       uint64_t address;
       uint8_t raw_bytes[16];
       uint8_t raw_len;
       uint8_t flags;             /* LNV_DISASM_FLAG_* */
       uint64_t branch_target;    /* 仅当 flags & LNV_DISASM_FLAG_HAS_BRANCH_TARGET 置位时有效 */
       const char *label_utf8;    /* 可选符号/标签 */
       const char *mnemonic_utf8;
       const char *operands_utf8;
       const char *comment_utf8;  /* 可选交叉引用/字符串注释 */
   } LnvDisasmLine;
   ```
   - 支持语法高亮、双击/回车跟随 `branch_target`（维护内部跳转历史栈，支持后退/前进导航）以及派发 `LNV_UI_EVENT_XREF_NAVIGATE`。

4. **`GraphView`**（`include/lunivect/ext/graph_view.h`）：
   - 面向逆向控制流图（CFG）与依赖图：支持有向基本块节点（标题 + 多行文本/指令摘要 + 颜色标签）、有向边（条件真/假/无条件样式）、正交/贝塞尔边路由、鼠标平移与以指针为中心的缩放、小地图（minimap）与 LOD（缩放过小时自动省去块内文字只绘色块与主干边）。
   - **空间索引与视口裁剪**：节点坐标由外部布局结果或内置 Sugiyama 分层有向图布局引擎提供（内置分层布局作为独立纯计算函数，支持在 `LnvJobExecutor` 工作线程计算后提交）；渲染与命中检测基于均匀网格/BVH 空间索引做严格视口裁剪，保证 **1,000 基本块 + 2,000 边** 平移缩放稳定 60 Hz。

5. **`NodeEditor`**（`include/lunivect/ext/node_editor.h`）：
   - 面向着色器/音频/逻辑管线的交互式节点图编辑器：复用 `GraphView` 的画布变换、平移缩放与空间裁剪内核，增加：输入/输出引脚（`pin_id` + 类型颜色）、拖拽连线与类型兼容性校验回调、框选多节点拖拽、撤销/重做钩子与只读预览模式。

---

## 4. Windows UIA 富文本补齐（关闭 `#156` 遗留）

### 4.1 现状缺口（`src/app/a11y_win32.cpp`）

`#156` 审查通过后，Windows UIA `ITextRangeProvider` 与 `ITextProvider` 仍有四处未补齐项（行号核对自当前 `main` 的 `src/app/a11y_win32.cpp`）：
1. `src/app/a11y_win32.cpp:320–355`（`step_unit_forward` / `step_unit_backward`）：被 `Move`（`:659`）与 `MoveEndpointByUnit`（`:697`）调用时对 `TextUnit_Line` / `TextUnit_Paragraph` 退化为 `TextUnit_Document`；
2. `src/app/a11y_win32.cpp:468–495`（`ExpandToEnclosingUnit`）：对 `TextUnit_Line` / `TextUnit_Paragraph` 退化为 `TextUnit_Document`；
3. `src/app/a11y_win32.cpp:621`：`GetBoundingRectangles` 返回 `E_NOTIMPL`；
4. `src/app/a11y_win32.cpp:893`：`RangeFromPoint` 返回 `E_NOTIMPL`。

### 4.2 公共语义文本几何查询接口（`include/lunivect/ui.h`）

在 `include/lunivect/ui.h` 新增三个跨平台只读语义查询函数（供 `a11y_win32.cpp` 及未来 macOS/Linux 无障碍桥复用，统一使用 UTF-8 字节偏移与窗口 DIP 坐标，由平台桥转换为屏幕物理像素与 UTF-16 码元偏移）：

```c
/**
 * 查询语义节点文本在 `byte_offset` 处的视觉行或逻辑段落范围 [out_start, out_end)（UTF-8 字节偏移）。
 * `unit`: 0 = 视觉行（软换行），1 = 逻辑段落（按 \n/\r\n 切分）。
 * 边界规则（Revision 2 补全）：
 *   - 非法 `unit > 1`、越界 `byte_offset > total_len`、非 UTF-8 码点边界或输出指针为 NULL -> LNV_ERR_INVALID_ARGUMENT；
 *   - 空文本（total_len == 0）且 byte_offset == 0 -> 输出 [0, 0) 并返回 LNV_OK；
 *   - EOF 光标（total_len > 0 && byte_offset == total_len）-> 返回末视觉行 / 末逻辑段落范围；
 *   - 密码字段（LNV_SEM_FLAG_IS_PASSWORD）必须返回整个文本范围 [0, total_len)，严禁暴露行/段边界。
 * @thread ui-thread
 */
LNV_API LnvResult lnv_ui_semantic_text_unit_range(const LnvUi *ui, LnvSemanticId id,
                                                  uint32_t unit, uint32_t byte_offset,
                                                  uint32_t *out_start_byte, uint32_t *out_end_byte);

/**
 * 查询范围 [start_byte, end_byte) 的视觉包围矩形列表（窗口 DIP 坐标，按可见视觉行切分）。
 * 写入实际可见矩形总数至 `*out_total`；`out_rects` 非空时最多写入 `max_rects` 个。
 * 边界规则（Revision 2 补全，对齐 Microsoft Learn ITextRangeProvider::GetBoundingRectangles）：
 *   - `out_total == NULL`、`start_byte > end_byte`、`end_byte > total_len` 或偏移不在 UTF-8 码点边界 -> LNV_ERR_INVALID_ARGUMENT；
 *   - 退化选区（start_byte == end_byte）或范围完全滚出/被控件可见裁剪区遮挡时，一律输出 `*out_total = 0` 并返回 LNV_OK；
 *   - 仅收集与控件可见视口相交的视觉行外接矩形（并裁剪至可见视口）；
 *   - 密码字段不得暴露逐字符位置，非空选区仅返回单个控件内容区整体矩形（退化或完全不可见时返回 0 个）。
 * @thread ui-thread
 */
LNV_API LnvResult lnv_ui_semantic_text_rects(const LnvUi *ui, LnvSemanticId id,
                                             uint32_t start_byte, uint32_t end_byte,
                                             LnvRect *out_rects, uint32_t max_rects,
                                             uint32_t *out_total);

/**
 * 将窗口 DIP 坐标 `point_dip` 命中测试为最近的文本 UTF-8 字节偏移（落在码点边界）。
 * 边界规则（Revision 2 补全）：
 *   - `out_byte_offset == NULL` 或 `point_dip` 落在控件外接矩形之外 -> 返回 LNV_ERR_INVALID_ARGUMENT
 *     （UIA 桥接层映射为 E_INVALIDARG）；
 *   - 控件内点（含空文本）返回最近的合法 UTF-8 码点边界偏移（空文本返回 0）；
 *   - 密码字段在控件矩形内始终返回 0，不得通过屏幕坐标反推出明文字符宽度。
 * @thread ui-thread
 */
LNV_API LnvResult lnv_ui_semantic_text_hit_test(const LnvUi *ui, LnvSemanticId id,
                                                LnvVec2 point_dip, uint32_t *out_byte_offset);
```

对应在 `LnvWidgetCallbacks`（`include/lunivect/ui.h:688`，首字段 `uint32_t size`）末尾按 `RFC-0021` 追加三个可选回调（经 `LNV_DESC_HAS` 判定，`NULL` 时回退默认实现）：
- `semantic_text_unit_range`
- `semantic_text_rects`
- `semantic_text_hit_test`

`Text`、`TextField`、`TextArea`、`CodeEditor` 实现上述回调；`src/app/a11y_win32.cpp` 借此完整实现：
- `TextUnit_Line`（软换行视觉行）与 `TextUnit_Paragraph`（逻辑换行分段）的 `Move`、`MoveEndpointByUnit`、`ExpandToEnclosingUnit`；
- `GetBoundingRectangles`：把窗口 DIP 矩形经窗口原点与 DPI 换算为 UIA 屏幕物理像素 `SAFEARRAY(VT_R8)`（`[left, top, width, height, ...]`），单次调用上限 256 个矩形（防超大选区 OOM）；
- `RangeFromPoint`：把屏幕物理像素坐标换算为窗口 DIP，调用 `lnv_ui_semantic_text_hit_test` 构造零宽 `ITextRangeProvider`（脱敏密码字段返回起始偏移 `0`）。

### 4.3 密码字段安全不变量（沿用并扩展 `#156` 审查要求）

当 `LnvSemanticInfo::flags & LNV_SEM_FLAG_IS_PASSWORD` 置位时：
1. `TextUnit_Word`、`TextUnit_Line`、`TextUnit_Paragraph` 一律等同于 `TextUnit_Document`；
2. `FindText` 一律返回 `NULL`；
3. `GetBoundingRectangles` 不得按字符/掩码宽度切分，仅返回掩码文本区外框或空数组；
4. `RangeFromPoint` 固定返回偏移 `0`，不得暴露逐字符边界；
5. 上述 4 条均在 Windows CI 的真实 `IUIAutomation` 客户端测试中逐条断言。

---

## 5. ABI 演进、`metagen` 与构建兼容

1. **结构体向前兼容（`RFC-0021`）**：
   - 本 RFC 扩展的所有既有结构体（`LnvUiHostServices`、`LnvWidgetCallbacks`、`LnvSemanticInfo`）均已带首字段 `uint32_t size`，新增字段/回调仅允许追加在末尾且必须通过 `LNV_DESC_HAS` 判定；
   - 本 RFC 新增的所有描述/虚表/条目结构体（`LnvToastDesc`、`LnvTreeModelVtbl`、`LnvTableColumnDesc`、`LnvTableCellDelegate`、`LnvPropertyEntry`、`LnvPropertySourceVtbl`、`LnvDockPanelDesc`、`LnvUiViewportMetrics`、`LnvSemanticEventV2`、`LnvByteSourceVtbl`、`LnvCodeHighlighterVtbl`、`LnvDisasmLine`）一律以 `uint32_t size` 开头，描述符结构体配套提供 `*_default()` 内联初始化辅助。
2. **ABI 基线更新**：
   - `T5-UI-05/06/07` 均只向 `include/lunivect/ui.h` / `ui_widgets.h` **增量添加** 符号、角色常量与尾部字段，不修改或删除任何既有 `specs/abi-1.0.json` 冻结签名；
   - 新增 API 初始标注 `@stability experimental`，不影响 `check_abi.py` 既有 `stable` 基线，待 Phase R `TR-ADR-01` / `TR-ABI-01` 统一决定转正并刷新 `specs/abi-1.0.json`。
3. **单头文件合并与零链接守卫**：
   - `LNV_ENABLE_EXT=OFF` 时，`Lunivect::Ext` 不构建，CI 新增 `ext` 零链接正反证守卫（验证 `hello-quad` / 纯 UI 应用不包含 `lnv_ext_*` 符号，`--expect-present` 反证确认 `ext` 开启时检测脚本能抓到）；
   - `tools/metagen/metagen.py` 保持确定性排序：内置专业控件 `metadata/widgets/*.json` 生成进 `ui_widgets.h`，扩展控件元数据存放在 `metadata/ext/`（见 OQ-4），避免未启用 `LNV_ENABLE_EXT` 时在核心头文件暴露未链接的注册符号。

---

## 6. 安全边界、Fuzz 与测试计划

### 6.1 新增 libFuzzer 目标（全部纳入 `.github/workflows/ci.yml` 60 s 冒烟与 Phase R G-07）

| Fuzz 目标 | 所属任务 | 覆盖解析器/状态机 | 硬上限 |
|---|---|---|---|
| `fuzz_text_area` | `T5-UI-05` | `TextArea` UTF-8 插入/删除/换行/选区/撤销重做操作序列 | 文档 ≤ 64 MiB、≤ 1M 行、单步批操作 ≤ 256 次 |
| `fuzz_dock_layout` | `T5-UI-07` | `DockSpace` JSON 布局解析器与原子重建 | 输入 ≤ 256 KiB、深度 ≤ 32、节点 ≤ 1,024、面板 ≤ 256 |
| `fuzz_terminal_vt` | `T5-EXT-01` | `TerminalView` VT100/ANSI/CSI/OSC/SGR 状态机与滚屏缓冲 | 网格 ≤ 512×512、回滚 ≤ 100k 行、OSC ≤ 4 KiB |

### 6.2 各任务核心验收矩阵

- **`T5-UI-05`**：`TextArea` 多行编辑/软换行/非法 UTF-8 回滚/撤销栈测试、`ComboBox` 筛选与键盘导航、`Toast` 定时/悬停暂停/Live Region、Windows CI 真实 `IUIAutomation` 客户端测试（`Line`/`Paragraph`/`GetBoundingRectangles`/`RangeFromPoint` + 密码字段 4 条不变量）、三后端 Golden、`fuzz_text_area`。
- **`T5-UI-06`**：`TreeView` 10 万节点展开/折叠与防环测试、`TableView` 100 万行虚拟化零增长测试 + **TSan 并发后台排序测试**（排序期间主线程持续驱动渲染帧验证无数据竞争且不阻塞）、`PropertyGrid` 元数据反射与过滤测试、三后端 Golden。
- **`T5-UI-07`**：`DockSpace` 拆分/合并/浮动/拖回状态机测试、JSON 序列化往返与畸形输入原子回滚测试、`fuzz_dock_layout`、三后端 Golden。
- **`T5-EXT-01` / `T5-EXT-02`**：10 万行 `CodeEditor`、`fuzz_terminal_vt`、`LnvByteSource` 双路径单测（默认按需分页缓存路径 + `LNV_BYTE_SOURCE_ALLOW_MAP` 路径，以及**默认路径读取过程中截断文件返回 `LNV_ERR_IO` 且不崩溃的回归测试**）、4 GB 稀疏文件 `HexView` 随机跳转（≤ 16 ms）、1,000 基本块 `GraphView` 视口裁剪与 60 Hz 帧时间测试、`NodeEditor` 连线与撤销测试、`LNV_ENABLE_EXT=OFF` 零链接正反证测试、三后端 Golden。

---

## 7. 架构决定记录（OQ-1 至 OQ-4，2026-12-14 Claude 审查定案）

| 编号 | 议题 | 定案 | 要点 |
|---|---|---|---|
| **OQ-1** | 内置专业控件专用 C API 头文件位置 | **采用方案 A** | 新增公共头文件 `include/lunivect/ui_pro.h`（包含 `ui.h` 与 `ui_widgets.h`），承载 7 个内置专业控件的类型与辅助函数；`ui.h` 仅增补 `LNV_WIDGETS_PRO`、`LnvSemanticRole` 新值、`LnvSemanticInfo` / `LnvUiHostServices` / `LnvWidgetCallbacks` 尾部扩展及三个 `lnv_ui_semantic_text_*`。 |
| **OQ-2** | `Lunivect::Ext` CMake 目标粒度 | **采用方案 A** | 统一可选库 `Lunivect::Ext`（由 `LNV_ENABLE_EXT` 控制），每个扩展控件独立翻译单元与注册函数以供链接器裁剪；含第三方依赖的适配器（反汇编 `ADR-0021`、`GltfImport` `T6-S3D-01`）保持独立子目标。 |
| **OQ-3** | `LnvByteSource` 4 GB+ 文件读取策略 | **修订定案：默认按需读取 + 显式 `LNV_BYTE_SOURCE_ALLOW_MAP`** | 默认走 `LnvFileSystem::seek` + `read` + 固定容量 LRU 页缓存（64 KiB/页），避免并发截断或网络/可移动盘引发无法兜底的 `SIGBUS` / `EXCEPTION_IN_PAGE_ERROR`；整文件只读映射须调用方显式传 `LNV_BYTE_SOURCE_ALLOW_MAP` 并写明风险注释；配双路径单测与“读取中途截断返回 `LNV_ERR_IO` 不崩溃”回归测试。 |
| **OQ-4** | 扩展控件元数据目录与 `Layout v1` 集成 | **采用方案 A** | 扩展控件元数据独立存放于 `metadata/ext/`，`metagen.py --ext-dir` 生成 `include/lunivect/ext/ext_widgets.h` 与 `src/ext/ext_widget_tables.c`，`Layout v1` 与 `lnvl-ls` 按外部元数据加载，不污染 `ui_widgets.h`。 |

### 7.2 Revision 2 架构定案（`Rev-OQ-1`，2026-12-15 Claude 审查定案）

1. **`Rev-OQ-1`（已定案，Claude，2026-12-15：采用方案 A）**：`DockSpace` 浮动面板的 `LnvNode` 子树始终留在主 `LnvUi` 中，`LnvUi` 通过多视口机制支持次级原生窗口的独立尺寸/DPI 排版、绘制、输入路由、焦点、无障碍语义、IME 与跨视口拖拽，完整公共 API 签名与 6 条契约规则见 **§2.7.1**。未采纳方案 B（每次浮动/拖回在独立 `sub_ui` 重建子树）的原因：避免应用自行保存/恢复绑定、主题、命令作用域、焦点与控件内部状态，并维护“句柄唯一归属单个 `LnvUi`”的核心对象模型。

---

## 8. 增量修订（已定案，`Rev2-OQ-1` 至 `Rev2-OQ-3`）：`SpinBox`、只读 `RichText` 与内置文案覆写表

> **状态：已定案（Claude，2026-12-16）**（本节为 `T5-UI-05` 补齐 `17-gaps.md` #1 / #2 / #14 的增量 API 修订；以下新增符号全部标注 `@stability experimental`，不改动 `specs/abi-1.0.json` 既有 `stable` 基线）。

### 8.1 `SpinBox`（`T5-UI-05`）

- **定位与模块归属**：归属 `Lunivect::UI`（`LNV_WIDGETS_PRO`，`metadata/widgets/SpinBox.json` + `include/lunivect/ui_pro.h`），创建方式、生命周期、事件与属性风格对齐既有 `Slider`。
- **元数据属性**（`metadata/widgets/SpinBox.json`）：
  - `value`（`Float`，默认 `0.0`）、`min`（`Float`，默认 `0.0`）、`max`（`Float`，默认 `100.0`）、`step`（`Float`，默认 `1.0`）、`decimals`（`Int32`，默认 `0`，范围 `0..15`）；
  - **`double` 为唯一真实值**：通用 `LnvValue` 当前仅含单精度 `float`，因此 `SpinBox` 内部状态与下列 C API 统一以 **`double`** 作为唯一真实值（避免修改已冻结的 `LnvValue` ABI）。读取 `LNV_PROP_VALUE`（以及 `min`/`max`/`step`）`Float` 属性时返回 `(float)double_value`；通过 `LNV_PROP_VALUE` 写入 `Float` 属性等价于调用 `lnv_spin_box_set_value(ui, node, (double)f)`。
- **交互与解析规则**：
  - 键盘：`Up`/`Down` 按 `step` 增减；`PageUp`/`PageDown` 按 `10.0 * step` 增减；`Home`/`End` 跳至 `min`/`max`；
  - 鼠标滚轮：**仅在控件拥有键盘焦点时生效**（未聚焦时事件正常向父级滚动容器冒泡）；
  - 步进舍入：每次按 `step` 或 `10.0 * step` 步进后，按当前 `decimals` 位小数做十进制四舍五入（`round(v * 10^decimals) / 10^decimals`，再夹紧至 `[min, max]`），避免二进制浮点步进累积出 `0.30000000000000004` 等误差；
  - 手动文本输入：使用与 `LC_NUMERIC` locale 无关的 `lnv_parse_f64` / `lnv_format_f64` 解析与格式化；非法输入在失焦或按 `Enter` 提交时回退到上一个合法值；
  - 范围钳制：任意赋值或步进超出 `[min, max]`（或 `NaN`）时静默夹紧至 `[min, max]`（`NaN` 退回 `min`），不返回错误；
  - 事件（与 `Slider` 保持一致）：**仅用户交互**（键盘步进、滚轮、递增/递减按钮、手动文本提交）使值变化时派发 `onChange`（`LNV_UI_EVENT_CHANGE`）与 `onValueCommitted`（`LNV_UI_EVENT_VALUE_COMMITTED`）；程序调用 `lnv_spin_box_set_value`、`lnv_spin_box_set_range` 或直接写入 `LNV_PROP_VALUE` 只更新状态（及同步属性），**不**派发 `onChange` 或 `onValueCommitted`。
- **新增语义角色与 UIA 映射**：
  - `include/lunivect/ui.h` 新增 `#define LNV_ROLE_SPIN_BUTTON 37u`（见 `Rev2-OQ-1`）；
  - Windows `a11y_win32.cpp` 映射至 `UIA_SpinnerControlTypeId` + `IRangeValueProvider`（`Value`/`Minimum`/`Maximum`/`SmallChange`/`LargeChange`）+ `IValueProvider`。
- **公共 C API（`include/lunivect/ui_pro.h`，`@stability experimental`）**：
  ```c
  /**
   * Set the SpinBox numeric value (clamped to [min, max]; NaN falls back to min).
   * Updates state and synced Float property without dispatching onChange (matches Slider).
   * @thread ui-thread
   * @ownership borrows ui
   * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_STALE_HANDLE
   */
  LNV_API LnvResult lnv_spin_box_set_value(LnvUi *ui, LnvNode node, double value);

  /**
   * Read the current SpinBox double-precision value.
   * @thread ui-thread
   * @ownership borrows ui; writes *out_value
   * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_STALE_HANDLE
   */
  LNV_API LnvResult lnv_spin_box_get_value(const LnvUi *ui, LnvNode node, double *out_value);

  /**
   * Configure SpinBox range, step, and display decimal places (0..15).
   * Requires isfinite(min_val), isfinite(max_val), min_val <= max_val,
   * isfinite(step), step > 0.0, and 0 <= decimals <= 15; otherwise returns
   * LNV_ERR_INVALID_ARGUMENT without mutating state.
   * Re-clamps current value to [min_val, max_val] without dispatching onChange.
   * @thread ui-thread
   * @ownership borrows ui
   * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_STALE_HANDLE
   */
  LNV_API LnvResult lnv_spin_box_set_range(LnvUi *ui, LnvNode node,
                                           double min_val, double max_val,
                                           double step, int32_t decimals);
  ```

### 8.2 只读 `RichText`（`T5-UI-05`）

- **定位与 1.0 范围边界**：归属 `Lunivect::UI`（`LNV_WIDGETS_PRO`，`metadata/widgets/RichText.json` + `include/lunivect/ui_pro.h`）。1.0 **仅支持结构化文本段数组**，**不做任何标记语言解析**（不解析 HTML 子集、Markdown 或 BBCode）。
- **硬上限**：单控件最多 **`LNV_RICH_TEXT_MAX_SPANS = 65536u`** 个段、拼接后纯文本总字节数上限 **`LNV_RICH_TEXT_MAX_BYTES = LNV_UI_MAX_STRING_BYTES`**（16 MiB）。
- **功能与交互**：
  - 每段支持 UTF-8 文本、粗体/斜体/下划线/删除线、前景色、字号倍率（`NaN` 或 `<= 0.0f` 默认 `1.0f`，夹紧至 `[0.1f, 16.0f]`）、可选 `uint64_t link_id`（`0` 表示普通文本，`!= 0` 表示可点击超链接）；
  - 控件支持文本选区与纯文本复制（Ctrl/Cmd+C）；
  - **Tab 顺序与键盘焦点**：当控件内存在至少一个链接段（`link_id != 0`）时，各链接段按文档顺序作为 Tab 停靠点，从最后一个链接按 Tab 离开控件；当控件内**没有链接段**时，控件**不是** Tab 停靠点；
  - 链接激活与重入安全：指针点击或 `Enter`/`Space` 激活当前焦点链接段并触发链接回调（参数为 `link_id`）；触发链接回调遵守 `src/ui` 既有重入规则（升高 `callback_depth`，允许回调内销毁节点或修改文本段，回调返回后按句柄重新查找节点与状态）；
  - 无障碍语义：容器复用 `LNV_ROLE_TEXT`，每个链接段作为虚拟子项暴露为 `LNV_ROLE_LINK`，其虚拟子项 **`sub_id` 为该链接在段数组中的从 1 开始的链接序号**（第 1 个链接 `sub_id = 1u`，第 2 个 `sub_id = 2u`，依此类推，不使用可能超出 32 位或重复的 `link_id`）；语义文本单元与矩形/命中测试直接复用 §4.2 已定的 `lnv_ui_semantic_text_unit_range` / `lnv_ui_semantic_text_rects` / `lnv_ui_semantic_text_hit_test`。
- **公共 C API（`include/lunivect/ui_pro.h`，`@stability experimental`）**：
  ```c
  typedef uint32_t LnvRichTextStyleFlags;
  #define LNV_RICH_TEXT_BOLD          0x1u
  #define LNV_RICH_TEXT_ITALIC        0x2u
  #define LNV_RICH_TEXT_UNDERLINE     0x4u
  #define LNV_RICH_TEXT_STRIKETHROUGH 0x8u
  #define LNV_RICH_TEXT_CUSTOM_COLOR  0x10u

  typedef struct LnvRichTextSpan {
      const char *text_utf8;          /* valid UTF-8; NULL allowed only when text_len == 0 */
      uint32_t text_len;              /* byte length (0 -> empty span) */
      LnvRichTextStyleFlags style;
      LnvColor8 color;                /* used when LNV_RICH_TEXT_CUSTOM_COLOR is set */
      float font_scale;               /* NaN or <= 0.0f -> 1.0f; clamped to [0.1f, 16.0f] */
      uint64_t link_id;               /* 0 = plain text; non-zero = focusable/clickable link */
  } LnvRichTextSpan;

  typedef void (*LnvRichTextLinkFn)(void *user, LnvUi *ui, LnvNode node, uint64_t link_id);

  /**
   * Replace the RichText node's content with a deep copy of `spans[0..count-1]`.
   * Validates UTF-8 and enforces span/byte limits atomically before mutating state.
   * Passing (ui, node, NULL, 0) clears the content.
   * @thread ui-thread
   * @ownership copies all span text and metadata into ui-owned storage; caller retains ownership of spans
   * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, LNV_ERR_STALE_HANDLE,
   *         LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY
   */
  LNV_API LnvResult lnv_rich_text_set_spans(LnvUi *ui, LnvNode node,
                                            const LnvRichTextSpan *spans, uint32_t count);

  /**
   * Set or clear the callback invoked when a link span (link_id != 0) is clicked or activated via Enter.
   * Callback obeys UI reentry rules (may destroy node or mutate spans).
   * @thread ui-thread
   * @ownership borrows ui and user (user must outlive callback registration or be cleared with fn=NULL)
   * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_STALE_HANDLE
   */
  LNV_API LnvResult lnv_rich_text_set_link_callback(LnvUi *ui, LnvNode node,
                                                    LnvRichTextLinkFn fn, void *user);

  /**
   * Copy concatenated plain UTF-8 text into caller buffer (NUL-terminated when buf_cap > 0).
   * Copies up to min(total, buf_cap - 1) bytes rounded down to a UTF-8 codepoint boundary,
   * writes actual copied byte count (excluding NUL) into *out_len, and returns
   * LNV_ERR_LIMIT_EXCEEDED when truncated (including buf_cap == 0, which writes 0).
   * @thread ui-thread
   * @ownership borrows ui; writes into caller-owned out_buf and *out_len
   * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_LIMIT_EXCEEDED
   */
  LNV_API LnvResult lnv_rich_text_get_plain_text(const LnvUi *ui, LnvNode node,
                                                 char *out_buf, size_t buf_cap, size_t *out_len);
  ```

### 8.3 内置 UI 文案覆写表（`T5-UI-05`）

- **定位与边界**：归属 `Lunivect::UI`（`include/lunivect/ui.h`）。不在 Lunivect 内做语言探测或自动选择，由应用按自身 Locale 一次性传入覆写表；未覆写的枚举 ID 回退到内置英文默认文案。
- **稳定枚举 ID 与使用控件（`LnvUiStringId`，只追加不重排；不暴露公共 `*_COUNT` 宏）**：
  ```c
  typedef uint32_t LnvUiStringId;
  #define LNV_UI_STR_CUT            0u /* "Cut"        — TextField / TextArea context menu & command */
  #define LNV_UI_STR_COPY           1u /* "Copy"       — TextField / TextArea / RichText context menu & command */
  #define LNV_UI_STR_PASTE          2u /* "Paste"      — TextField / TextArea context menu & command */
  #define LNV_UI_STR_SELECT_ALL     3u /* "Select All" — TextField / TextArea context menu & command */
  #define LNV_UI_STR_COMBO_EMPTY    4u /* "No items"   — ComboBox empty dropdown placeholder */
  #define LNV_UI_STR_TOAST_DISMISS  5u /* "Dismiss"    — Toast dismiss button label & accessible name */
  #define LNV_UI_STR_SPIN_INCREMENT 6u /* "Increment"  — SpinBox increment button accessible name (screen reader) */
  #define LNV_UI_STR_SPIN_DECREMENT 7u /* "Decrement"  — SpinBox decrement button accessible name (screen reader) */
  ```
- **硬上限、校验与刷新**：
  - 单条上限 **`LNV_UI_STR_MAX_ENTRY_BYTES = 1024u`**、单表最多 **`LNV_UI_STR_MAX_ENTRIES = 256u`** 条、单表总字节上限 **`LNV_UI_STR_MAX_TOTAL_BYTES = 65536u`**；
  - 同一次调用中若出现**重复的已知 `LnvUiStringId`**，返回 **`LNV_ERR_INVALID_ARGUMENT`** 且不修改现有覆写表；未知的高版本 `id` 按 `Rev2-OQ-3` 忽略；
  - 覆写表变更成功后，标记受影响的内置控件节点为脏，触发重新排版与无障碍语义树刷新。
- **公共 C API（`include/lunivect/ui.h`，`@stability experimental`）**：
  ```c
  typedef struct LnvUiStringEntry {
      LnvUiStringId id;
      const char *utf8;   /* valid NUL-terminated UTF-8 string */
  } LnvUiStringEntry;

  /**
   * Replace the UI's built-in string override table with a validated deep copy of `entries[0..count-1]`.
   * Unspecified IDs fall back to built-in English; unknown future IDs are ignored.
   * Duplicate known IDs in the same call return LNV_ERR_INVALID_ARGUMENT.
   * Passing (ui, NULL, 0) clears all overrides. Marks affected widgets dirty for layout and semantics.
   * On validation or allocation failure, the previous override table remains intact.
   * @thread ui-thread
   * @ownership copies all UTF-8 strings into ui-owned storage; caller may free entries immediately
   * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, LNV_ERR_LIMIT_EXCEEDED,
   *         or LNV_ERR_OUT_OF_MEMORY
   */
  LNV_API LnvResult lnv_ui_set_string_overrides(LnvUi *ui,
                                                const LnvUiStringEntry *entries, uint32_t count);
  ```

### 8.4 ABI 影响与开放问题（`Rev2-OQ-1` 至 `Rev2-OQ-3`）

- **ABI 影响**：本节全部函数、结构体与枚举常量均标为 `@stability experimental`，仅增量追加，不改变 `specs/abi-1.0.json` 已冻结的 `stable` 签名与既有结构体布局。`LnvRichTextSpan` 与 `LnvUiStringEntry` 作为数组元素，按 `RFC-0021` §3 第 ③ 类规范**不带 `uint32_t size` 字段**；其在 `@stability experimental` 期间布局可调整，晋升为 `stable` 时冻结布局。
- **`Rev2-OQ-1`（已定案，Claude，2026-12-16：采用方案 A）**：新增 `LNV_ROLE_SPIN_BUTTON = 37u`，Windows UIA 映射至 `UIA_SpinnerControlTypeId` + `IRangeValueProvider` + `IValueProvider`。
- **`Rev2-OQ-2`（已定案，Claude，2026-12-16：采用方案 A）**：提供专用 `lnv_rich_text_set_link_callback` 直接把 `uint64_t link_id` 传给应用回调。
- **`Rev2-OQ-3`（已定案，Claude，2026-12-16：采用方案 A）**：忽略未知的高版本 `id`（仅校验 `utf8` 合法性与长度上限），其余合法条目正常生效，保证较新应用向旧版库传表时的向前兼容。

---

## 9. Revision 3 修订与开放问题（2026-12-16，`Rev3-OQ-1`）

本修订（Revision 3）将 `T5-UI-06`（`TreeView`、`TableView`、`PropertyGrid`）实现所需但原 §2.4–§2.6 尚未逐一列出的控件函数、类型、常量与元数据属性全部补入规范，确保公共头文件严格对应已接受 RFC。

- **`Rev3-OQ-1`（已定案，Claude，2026-12-16：采用方案 A）**：`lnv_table_sort_index_async` 增加 `const LnvAllocator *allocator` 参数（传 `NULL` 时回退 `lnv_default_allocator()`）。任务上下文在工作线程上释放，调用方传入的 `allocator` 必须能跨线程安全使用（`@thread any-thread`）。

---

## 10. Revision 4 修订说明（2026-12-16，`DockSpace` `T5-UI-07`）

本修订（Revision 4）在 `T5-UI-07` 动工前补齐 §2.7 `DockSpace` 的全部硬上限常量（`LNV_DOCK_MAX_*`）、`DockSpace.json` 属性（`tabBarHeight`、`splitterThickness`、`allowFloating`、`allowClose`）与事件（`onLayoutChange`、`onPanelClose`、`onActivePanelChange`）、拖回/查询函数（`lnv_dock_space_dock_panel`、`lnv_dock_space_is_floating`、`lnv_dock_space_panel_count`、`lnv_dock_space_active_panel`）以及全部 `lnv_dock_space_*` 函数的 `@thread` / `@ownership` / `@return` 契约，不改变已有结构体或函数签名。

---

## 11. Revision 5 勘误与增量接口（2026-12-21，Claude 定案；全部 `@stability experimental`）

配合重开并补完 `T5-UI-05` 与 `T5-UI-06`，新增以下 `@stability experimental` 事件、结构体与 `TableView` 列状态接口（不改变任何 `stable` 签名与布局）：

```c
#define LNV_UI_EVENT_TOAST_ACTION        270u  /* 冒泡，参数 LnvToastEventArgs */
#define LNV_UI_EVENT_COLUMN_STATE_CHANGE 271u  /* 冒泡，用户改列宽、顺序或显隐之后 */

typedef struct LnvToastEventArgs {
    uint32_t size;
    uint32_t reason;    /* 仅 CLOSE：0 超时 1 用户关闭 2 点了操作按钮 3 API 4 被挤出 */
    uint64_t toast_id;
} LnvToastEventArgs;

typedef struct LnvTableColumnState {   /* 数组顺序就是显示顺序 */
    uint32_t size;
    uint32_t column_id;
    float width_dip;
    bool hidden;
} LnvTableColumnState;

/**
 * Query TableView column display order, widths, and visibility.
 * @thread ui-thread
 * @ownership Borrows `ui`; writes up to `max` entries to `out` and total column count to optional `*out_total`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_table_view_get_column_states(const LnvUi *ui, LnvNode node,
                                                   LnvTableColumnState *out, uint32_t max,
                                                   uint32_t *out_total);

/**
 * Update TableView column display order, widths, and visibility atomically.
 * Unknown column IDs are ignored; omitted existing columns stay in their prior relative order
 * after the listed columns. On validation or allocation failure, existing state is unchanged.
 * @thread ui-thread
 * @ownership Borrows `ui` and `states`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_table_view_set_column_states(LnvUi *ui, LnvNode node,
                                                   const LnvTableColumnState *states, uint32_t count);
```

补充行为契约：
- **`Toast`**：`LNV_UI_EVENT_CLOSE` 亦携带 `LnvToastEventArgs`（`reason`：`0` 超时、`1` 用户关闭、`2` 点击操作按钮、`3` API 调用、`4` 超过 `maxVisible` 被挤出）；点击操作按钮时先派发 `LNV_UI_EVENT_TOAST_ACTION`，再以 `reason = 2` 关闭该条。操作按钮与关闭按钮为内部 `Button` 子节点，宿主本身不抢焦点，按钮可用 `Tab` 到达，焦点在其内时 `Esc` 关闭该条。
- **`TableView`**：列头支持拖动换位与右键菜单显隐；键盘支持 `Alt+Left/Right` 移动列、`Shift+Left/Right` 调整列宽、`Space` 排序。
- **`TextArea`**：`LNV_PROP_TEXT` 同步上限保持 §2.1 的 16 MiB，但不在每次按键时复制整文，改为读取属性时按需生成（`> 16 MiB` 仍返回 `LNV_ERR_LIMIT_EXCEEDED`）。文档在上次写属性之后修改过时，外部写入 `LNV_PROP_TEXT` 跳过相等比较总是应用；若 `LNV_PROP_TEXT` 存在 `LNV_BINDING_TWO_WAY` 绑定或节点订阅了 `LNV_UI_EVENT_PROPERTY_CHANGED`，每次编辑立即生成快照写回属性（`> 16 MiB` 不写回并每控件警告一次）。编辑通知顺序为先 `LNV_UI_EVENT_VALUE_CHANGED`（`property = LNV_PROP_TEXT`，`old_value` / `new_value` 类型为 `LNV_VALUE_NONE`，接收方通过 `lnv_node_get` 按需读取）、后 `LNV_UI_EVENT_CHANGE`。
- **`ComboBox`（2026-12-21 Claude 定案，`@stability experimental`）**：
  - `filterable`：打字用于临时筛选下拉列表，最终结果必须是列表中的一项；提交（`Enter`/`Tab`/点击）、`Esc` 或失去焦点后清空筛选并显示选中项。
  - `editable`：允许输入列表之外的文字；新增可双向绑定属性 `text`（`String`，仅在 `editable` 为 `true` 时生效）。选中一项时 `text` 同步为该项文字；提交的文字与某项完全相同时 `selectedIndex` 指向该项，否则为 `-1`；按 `Enter`、`Tab` 或失去焦点时提交并派发 `onChange`（`selectedIndex` 变化时同时派发 `onSelectionChange`）。`editable` 与 `filterable` 可同时开启。
  - 两种模式均在 `ComboBox` 内部挂载一个 `TextField` 子节点，完整复用光标、选区、剪贴板、IME 与撤销栈；键盘焦点位于该子节点上（`ComboBox` 自身 `tabIndex = -1` 以保持单次 Tab 停靠，程序化聚焦 `ComboBox` 转发至子节点），下拉导航键由 `ComboBox` 通过 `LNV_HANDLER_PREVIEW`（tunnel 阶段）先行处理。之前“焦点留在 `ComboBox` 上”仅适用于只读模式。
  - 打字时自动展开；展开期间方向键和打字仅移动高亮而不改变 `selectedIndex`（`Enter`/`Tab`/点击提交，`Esc` 放弃并恢复打开前的值与文字）；收起期间方向键直接改变选中项。
  - 只读模式下输入字符通过 `KEY_DOWN` 跳转到第一个前缀匹配项，不请求系统文字输入。

---

## 12. Revision 6（Accepted）：`T5-EXT-01` 第一批扩展控件精确公共 API

> **状态**：Accepted（2026-12-21，Claude，PR #370）。本节全部新增符号标注 `@stability experimental`，不修改 `specs/abi-1.0.json` 既有 `stable` 基线。

### 12.1 模块配置、构建开关与关键约束

- **CMake 与依赖图**：新增 `LNV_ENABLE_EXT`（默认 `OFF`），构建可选静态库 `Lunivect::Ext`（`src/ext/` 下每个控件独立翻译单元与注册函数以供链接器裁剪）；`tools/checks/modules.json` 增补 `"ext": { "target": "Lunivect::Ext", "deps": ["ui"] }`（与 `docs/architecture/04-modules.md` §1 一致，**零新增模块依赖边**）。关闭 `LNV_ENABLE_EXT=OFF` 时零编译、零符号进入目标产物（配零链接正反证守卫）。
- **命名冲突修正（已定案，Claude，2026-12-21）**：`include/lunivect/animation.h:620` 已冻结 `LnvTimeline` 与 `lnv_timeline_*` 符号。§3.2 中的 `Timeline` 控件统一更名为 **`TimelineView`**（头文件 `include/lunivect/ext/timeline_view.h`，类型 `LnvTimelineView*`，函数 `lnv_timeline_view_*`），避免与 `Animation` 冲突。
- **公共头边界与实例状态访问（`Rev6-OQ-1` 定案）**：`src/ext/` 绝不包含 `src/ui/` 内部私有头；数组元素结构体（`LnvCodeToken`、`LnvCodeDecoration`、`LnvCodeGutterMarker`、`LnvTerminalCell`、`LnvWaveformPeak`）按 `RFC-0021` §3 第 ③ 类规范不带 `uint32_t size`，其余描述符/回调表/事件参数结构体均带 `uint32_t size`。在 `include/lunivect/ui.h` 增量新增 `@stability experimental` 实例状态访问器（见 §12.6）：
  ```c
  /**
   * Retrieve the widget-class-private instance state pointer for `node` (RFC-0023 Rev6).
   * Performs an EXACT class match (`node`'s class ID == `expected_class`): subclasses in
   * `src/ui/ui_registry.c` replace `state_size` / `state_align` rather than extending the base
   * class state struct, so subclass matching is intentionally rejected to prevent type confusion.
   * On any failure, sets `*out_state = NULL` (when `out_state != NULL`).
   * The returned pointer is valid ONLY for the duration of the current synchronous call; NEVER
   * cache it across callbacks or frames (the node may be destroyed or its state reallocated).
   * Only the owning widget class implementation may interpret the pointed-to memory.
   * @thread owner-thread
   * @ownership Borrows `ui`; writes borrowed pointer into `*out_state`.
   * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (`ui == NULL`, `expected_class == 0`, `out_state == NULL`,
   *         or class mismatch), LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
   * @stability experimental
   */
  LNV_API LnvResult lnv_node_widget_state(LnvUi *ui, LnvNode node,
                                          LnvWidgetClassId expected_class, void **out_state);
  ```
- **通用注册约定与动态事件链路（`Rev6-OQ-3` 定案）**：每个控件提供幂等的 `lnv_ext_register_<widget>(LnvUi *ui, LnvWidgetClassId *out_widget)`（重复注册跳过并返回已有 `LnvWidgetClassId`，`out_widget` 可为 `NULL`），另提供汇总入口 `lnv_ext_register_all(LnvUi *ui)`。扩展事件经既有稳定接口 `lnv_ui_register_event` 动态注册（ID `>= 0x10000`），应用与测试经 `lnv_ui_find_event` 按名查找；`metadata/ext/` 仅声明事件名与路由规则。**链路核实**：`src/layout/runtime/layout_runtime.c:1312` 已直接调用 `lnv_ui_find_event(inst->ui, ev_name, &ev_type)` 解析 `.lnvl` 事件绑定，实现时必须附一条集成测试验证 `.lnvl` 按名绑定动态注册的扩展事件。

### 12.2 `CodeEditor`（`include/lunivect/ext/code_editor.h`）

> 2026-12-26：这一批控件由软件自己写，合入过的存储核、`lnv_ext_register_all` 和 `LNV_ENABLE_EXT` 已删掉，见 `docs/decisions/2026-12-26-remove-bpm-and-code-buffer.md`。

- **存储引擎与架构边界（`Rev6-OQ-2` 定案）**：在 `src/ext/` 内独立实现编辑内核，不扩大 `ui_pro.h` 公共面：
  - 文本存储采用 **piece table 或 rope** 配合**行起点索引**，`line_index <-> byte_offset` 互相换算必须为亚线性（如 O(log N)），**严禁线性扫描全文**；
  - 保留原文件换行风格（**LF** 或 **CRLF**），通过 `get_text` / `get_range` / `get_line` 读取与保存时原样输出（不静默改写换行符）；
  - 光标移动与前/后删字符严格按**字素簇**处理，复用 `Text` 模块公开接口 `lnv_text_next_grapheme` / `lnv_text_prev_grapheme`（`include/lunivect/text.h:590,599`）；
  - **着色状态缓存与收敛**：每行缓存上一轮词法着色输出的 `out_state`；编辑后仅从被修改行起向后重新着色，一旦某行输出的 `out_state` 与缓存一致即刻终止（状态收敛）；滚动仅对可见行窗口 + 上下各 32 行着色；
  - **只读模式**：`readOnly == true` 时拒绝一切修改文本的操作（`set_text`、`replace_range`、`replace_all`、`undo`、`redo`、键盘与 IME 编辑均返回 `LNV_ERR_PRECONDITION` 且不改变内容或 `version`）；语法着色器、装饰层、行号槽标记、选区与查找仍可正常使用；
  - **1.x 延后范围**：1.0 为单选区（锚点 + 光标）与纯文本查找替换；**多光标编辑**与**正则表达式查找**留至 1.x（不为此引入正则依赖）；
  - **输入法（IME）**：复用 `lnv_widget_set_text_input_ex` 镜像协议（`RFC-0025` §5.2，PR `#362`），以光标所在行的有界字素簇切片（上限 4 KiB）作为活跃镜像窗口，仅光标移动沿用同 `revision` 更新光标矩形不打断组合，在移动端与桌面端一致可用；
  - **性能预算（配独立基准测试）**：在参考机上打开 **1,000,000 行（约 50 MB）**文件 **`<= 1,000 ms`** 可交互；在文件正中执行单字符插入或删除 **`<= 1 ms`**；滚动仅着色可见行 + 上下各 32 行。
- **硬上限**：单文件文本 **`LNV_CODE_EDITOR_MAX_BYTES = 64u * 1024u * 1024u`**（64 MiB）、最大行数 **`LNV_CODE_EDITOR_MAX_LINES = 1000000u`**、单行最大着色 token 数 **`LNV_CODE_EDITOR_MAX_LINE_TOKENS = 4096u`**、调色板槽位 **`LNV_CODE_EDITOR_MAX_STYLES = 64u`**、折叠区间 **`LNV_CODE_EDITOR_MAX_FOLDS = 65536u`**、装饰层数 **`LNV_CODE_EDITOR_MAX_DECORATION_LAYERS = 16u`**、单层装饰条目数 **`LNV_CODE_EDITOR_MAX_DECORATIONS_PER_LAYER = 65536u`**、行号槽标记数 **`LNV_CODE_EDITOR_MAX_GUTTER_MARKERS = 65536u`**。
- **元数据（`metadata/ext/CodeEditor.json`）**：属性 `readOnly`（Bool，`false`）、`showLineNumbers`（Bool，`true`）、`highlightCurrentLine`（Bool，`true`）、`tabSize`（Int32，`4`，范围 `1..16`）、`fontSize`（Float，`13.0`）、`wordWrap`（Bool，`false`）；事件 `onChange`（复用 UI `LNV_UI_EVENT_CHANGE`）、`onCodeChange`（`LnvCodeChangeEventArgs`，供 LSP 增量同步）、`onCodeCaretChange`（`LnvCodeCaretEventArgs`）、`onGutterClick`（`LnvCodeGutterClickEventArgs`）。
- **核心类型与 API（全部 `@stability experimental`）**：

```c
#define LNV_CODE_EDITOR_MAX_BYTES                 (64u * 1024u * 1024u)
#define LNV_CODE_EDITOR_MAX_LINES                 1000000u
#define LNV_CODE_EDITOR_MAX_LINE_TOKENS           4096u
#define LNV_CODE_EDITOR_MAX_STYLES                64u
#define LNV_CODE_EDITOR_MAX_FOLDS                 65536u
#define LNV_CODE_EDITOR_MAX_DECORATION_LAYERS     16u
#define LNV_CODE_EDITOR_MAX_DECORATIONS_PER_LAYER 65536u
#define LNV_CODE_EDITOR_MAX_GUTTER_MARKERS        65536u

typedef struct LnvCodeToken {
    uint32_t start_byte; /* line-relative UTF-8 byte offset */
    uint32_t len_bytes;  /* non-zero; tokens must be strictly non-overlapping and sorted */
    uint16_t style_id;   /* index into palette [0, LNV_CODE_EDITOR_MAX_STYLES) */
    uint16_t flags;      /* reserved; 0 */
} LnvCodeToken;

typedef struct LnvCodeHighlighterVtbl {
    uint32_t size; /* = sizeof(LnvCodeHighlighterVtbl) */
    /**
     * Tokenize one UTF-8 line `[line_utf8, line_utf8 + len)` into `out_tokens[0..max_tokens-1]`.
     * Called only for visible lines plus +/-32 overscan lines (and forward from edited lines
     * until `out_state` converges with cached state); must be reentrancy-safe (read-only).
     */
    uint32_t (*tokenize_line)(void *user, uint32_t line_index, const char *line_utf8, size_t len,
                              uint64_t in_state, uint64_t *out_state,
                              LnvCodeToken *out_tokens, uint32_t max_tokens);
    void *user;
} LnvCodeHighlighterVtbl;

typedef uint32_t LnvCodeDecorationKind;
#define LNV_CODE_DECOR_SQUIGGLE      0u
#define LNV_CODE_DECOR_BACKGROUND    1u
#define LNV_CODE_DECOR_STRIKETHROUGH 2u

/* Array element (no `size` per RFC-0021 §3 class 3). Ranges shift automatically across edits;
 * deleted spans clamp to empty and are dropped. */
typedef struct LnvCodeDecoration {
    uint64_t start_byte;
    uint64_t len_bytes;
    uint16_t style_id;   /* index into palette [0, LNV_CODE_EDITOR_MAX_STYLES) */
    uint8_t  kind;       /* LnvCodeDecorationKind */
    uint8_t  reserved;   /* 0 */
} LnvCodeDecoration;

typedef uint32_t LnvCodeGutterMarkerKind;
#define LNV_CODE_GUTTER_BREAKPOINT   0u
#define LNV_CODE_GUTTER_BOOKMARK     1u
#define LNV_CODE_GUTTER_DIAG_ERROR   2u
#define LNV_CODE_GUTTER_DIAG_WARNING 3u
#define LNV_CODE_GUTTER_DIAG_INFO    4u

/* Array element (no `size` per RFC-0021 §3 class 3). */
typedef struct LnvCodeGutterMarker {
    uint32_t line;       /* 0-based line index */
    uint16_t kind;       /* LnvCodeGutterMarkerKind */
    uint16_t style_id;   /* optional palette index */
} LnvCodeGutterMarker;

typedef uint32_t LnvCodeFindOptions;
#define LNV_CODE_FIND_CASE_SENSITIVE 0x1u
#define LNV_CODE_FIND_WHOLE_WORD     0x2u

/* Incremental change notification for LSP sync (RFC-0023 Rev6). Full `set_text` also emits one
 * event with `start = 0`, `old_len = previous byte length`, and `new_len = new byte length`.
 * `version` starts at 0 and increments by 1 on every committed text mutation. */
typedef struct LnvCodeChangeEventArgs {
    uint32_t size;
    uint64_t start;
    uint64_t old_len;
    uint64_t new_len;
    uint64_t version;
} LnvCodeChangeEventArgs;

typedef struct LnvCodeCaretEventArgs {
    uint32_t size;
    uint32_t line;
    uint32_t column_byte;
    uint64_t offset_byte;
} LnvCodeCaretEventArgs;

typedef struct LnvCodeGutterClickEventArgs {
    uint32_t size;
    uint32_t line;
    uint32_t button;     /* LnvMouseButton / LNV_BUTTON_* */
} LnvCodeGutterClickEventArgs;

/* @thread ui-thread @ownership borrows ui @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD */
LNV_API LnvResult lnv_ext_register_code_editor(LnvUi *ui, LnvWidgetClassId *out_widget);

/* Replace full UTF-8 text atomically (rejects invalid UTF-8 with LNV_ERR_INVALID_DATA; preserves
 * LF/CRLF verbatim; emits onCodeChange with start=0, old_len=prev_len; rejected with
 * LNV_ERR_PRECONDITION when readOnly).
 * @thread ui-thread @ownership borrows ui and text_utf8 (copied internally)
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_PRECONDITION, LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD */
LNV_API LnvResult lnv_code_editor_set_text(LnvUi *ui, LnvNode node, const char *text_utf8, size_t len);

/* Read full UTF-8 text (NUL-terminated when cap > 0). On small cap writes required bytes (excl. NUL)
 * to *out_len and returns LNV_ERR_LIMIT_EXCEEDED.
 * @thread ui-thread @ownership borrows ui; writes out_buf / *out_len
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_WRONG_THREAD */
LNV_API LnvResult lnv_code_editor_get_text(const LnvUi *ui, LnvNode node, char *out_buf, size_t cap, size_t *out_len);

/* Replace byte range [start_byte, end_byte) atomically without copying the whole document.
 * Shifts selection, folds, and decorations; pushes one undo command; increments version and emits
 * onCodeChange. Rejects invalid UTF-8, out-of-range/mid-codepoint offsets, or readOnly mode.
 * @thread ui-thread @ownership borrows ui and text_utf8 (copied into piece table/rope)
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_PRECONDITION, LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD */
LNV_API LnvResult lnv_code_editor_replace_range(LnvUi *ui, LnvNode node,
                                                uint64_t start_byte, uint64_t end_byte,
                                                const char *text_utf8, size_t len);

/* Read byte range [start_byte, end_byte) or single line (including original LF/CRLF ending).
 * On small cap writes required bytes (excl. NUL) into *out_len and returns LNV_ERR_LIMIT_EXCEEDED.
 * @thread ui-thread @ownership borrows ui; writes out_buf / *out_len
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_WRONG_THREAD */
LNV_API LnvResult lnv_code_editor_get_range(const LnvUi *ui, LnvNode node,
                                            uint64_t start_byte, uint64_t end_byte,
                                            char *out_buf, size_t cap, size_t *out_len);
LNV_API LnvResult lnv_code_editor_get_line(const LnvUi *ui, LnvNode node, uint32_t line_index,
                                           char *out_buf, size_t cap, size_t *out_len);
LNV_API LnvResult lnv_code_editor_byte_length(const LnvUi *ui, LnvNode node, uint64_t *out_bytes);
LNV_API LnvResult lnv_code_editor_line_count(const LnvUi *ui, LnvNode node, uint32_t *out_lines);
LNV_API LnvResult lnv_code_editor_version(const LnvUi *ui, LnvNode node, uint64_t *out_version);

/* Single selection (anchor + caret; multi-cursor deferred to 1.x). Offsets snap to grapheme
 * cluster boundaries via Text public APIs.
 * @thread ui-thread @ownership borrows ui
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD */
LNV_API LnvResult lnv_code_editor_set_selection(LnvUi *ui, LnvNode node,
                                                uint64_t anchor_byte, uint64_t caret_byte);
LNV_API LnvResult lnv_code_editor_get_selection(const LnvUi *ui, LnvNode node,
                                                uint64_t *out_anchor_byte, uint64_t *out_caret_byte);

/* Install/clear (vtbl == NULL) incremental line highlighter; invalidates cached line states.
 * @thread ui-thread @ownership borrows ui and vtbl (must remain valid until replaced/cleared/destroyed)
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD */
LNV_API LnvResult lnv_code_editor_set_highlighter(LnvUi *ui, LnvNode node, const LnvCodeHighlighterVtbl *vtbl);

/* Replace foreground colors for style_id [0..count-1].
 * @thread ui-thread @ownership borrows ui and colors (copied internally)
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD */
LNV_API LnvResult lnv_code_editor_set_palette(LnvUi *ui, LnvNode node, const LnvColor8 *colors, uint32_t count);

/* Decoration layers (layer_id < LNV_CODE_EDITOR_MAX_DECORATION_LAYERS). Ranges auto-shift on edit.
 * @thread ui-thread @ownership borrows ui and items (copied internally)
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD */
LNV_API LnvResult lnv_code_editor_set_decorations(LnvUi *ui, LnvNode node, uint32_t layer_id,
                                                  const LnvCodeDecoration *items, uint32_t count);
LNV_API LnvResult lnv_code_editor_clear_decorations(LnvUi *ui, LnvNode node, uint32_t layer_id);

/* Gutter markers (breakpoints, bookmarks, diagnostic icons). Clicking gutter emits onGutterClick.
 * @thread ui-thread @ownership borrows ui and items (copied internally)
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD */
LNV_API LnvResult lnv_code_editor_set_gutter_markers(LnvUi *ui, LnvNode node,
                                                     const LnvCodeGutterMarker *items, uint32_t count);

/* Define/toggle/clear foldable line ranges [start_line, end_line] (0-based inclusive, start_line < end_line).
 * @thread ui-thread @ownership borrows ui
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_NOT_FOUND,
 *         LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD */
LNV_API LnvResult lnv_code_editor_set_fold(LnvUi *ui, LnvNode node, uint32_t start_line, uint32_t end_line, bool collapsed);
LNV_API LnvResult lnv_code_editor_clear_folds(LnvUi *ui, LnvNode node);

/* Plain-text Find & Replace (regex deferred to 1.x; zero new dependencies).
 * `replace_all` commits all matches as ONE single undoable edit (emitting one onCodeChange).
 * @thread ui-thread @ownership borrows ui and strings; writes output match offsets/count
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_PRECONDITION (readOnly on replace_all), LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD */
LNV_API LnvResult lnv_code_editor_find_next(const LnvUi *ui, LnvNode node,
                                            const char *needle_utf8, size_t needle_len,
                                            uint64_t from_byte, LnvCodeFindOptions options, bool wrap,
                                            uint64_t *out_start_byte, uint64_t *out_end_byte, bool *out_found);
LNV_API LnvResult lnv_code_editor_replace_all(LnvUi *ui, LnvNode node,
                                              const char *needle_utf8, size_t needle_len,
                                              const char *replacement_utf8, size_t replacement_len,
                                              LnvCodeFindOptions options, uint32_t *out_replaced);

/* Undo / Redo (RFC-0028 §6 LnvUndoStack). Each CodeEditor owns an internal LnvUndoStack by default;
 * calling `set_undo_stack` borrows a host-provided stack (passing NULL restores the internal stack).
 * While focused, Ctrl/Cmd+Z, Ctrl/Cmd+Y, Ctrl/Cmd+Shift+Z, and UNDO/REDO commands are always
 * consumed by the editor even when the stack is empty (never leaking to a parent document stack).
 * @thread ui-thread @ownership borrows ui and optional host stack (must outlive attachment)
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (readOnly on undo/redo),
 *         LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD */
LNV_API LnvResult lnv_code_editor_set_undo_stack(LnvUi *ui, LnvNode node, LnvUndoStack *stack);
LNV_API LnvResult lnv_code_editor_undo(LnvUi *ui, LnvNode node, bool *out_applied);
LNV_API LnvResult lnv_code_editor_redo(LnvUi *ui, LnvNode node, bool *out_applied);

/* Move caret/scroll viewport (0-based line, UTF-8 byte column snapped to grapheme cluster boundary).
 * @thread ui-thread @ownership borrows ui
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD */
LNV_API LnvResult lnv_code_editor_set_caret(LnvUi *ui, LnvNode node, uint32_t line, uint32_t column_byte);
LNV_API LnvResult lnv_code_editor_scroll_to_line(LnvUi *ui, LnvNode node, uint32_t line);
```

- **Fuzz 目标 `fuzz_code_editor`（必须接入 CI）**：驱动随机操作序列（`set_text`、`replace_range`、`set_selection`、`set_decorations`、`set_gutter_markers`、`set_fold`、`find_next`、`replace_all`、`undo`、`redo`、随机 LF/CRLF/多字节 UTF-8），每一步之后校验：（1）piece table / rope 字节内容与朴素参考数组逐字节一致；（2）行起点索引与全文重扫逐项一致；（3）全部装饰区间满足 `start_byte + len_bytes <= byte_length`；（4）`version` 仅在真实提交修改时严格递增。

### 12.3 `TerminalView`（`include/lunivect/ext/terminal_view.h`）

- **纯视图安全边界**：不内置 PTY 或子进程；字节流由宿主经 `feed` 推入，键盘/粘贴输入通过 `onTerminalInput`（`LnvTerminalInputEventArgs`）回传宿主。畸形/未知 CSI 与 OSC 按 ECMA-48 状态机静默丢弃；配独立 `fuzz_terminal_vt` 目标并接入 CI。
- **硬上限**：网格最大 **`512 × 512`**、回滚默认 `4000` 行 / 硬上限 **`100000`** 行、单次 `feed` 上限 **`1048576`** 字节（1 MiB）、CSI 参数上限 `16`、OSC 负载上限 `4096` 字节、单次 `onTerminalInput` 缓冲上限 `4096` 字节。
- **元数据（`metadata/ext/TerminalView.json`）**：属性 `cols`（Int32，`80`，`1..512`）、`rows`（Int32，`24`，`1..512`）、`scrollbackLimit`（Int32，`4000`，`0..100000`）、`fontSize`（Float，`13.0`）；事件 `onTerminalInput`（直接路由，`LnvTerminalInputEventArgs`）、`onTerminalResize`（`LnvTerminalResizeEventArgs`）。
- **核心类型与 API（全部 `@stability experimental`）**：

```c
#define LNV_TERMINAL_MAX_COLS        512u
#define LNV_TERMINAL_MAX_ROWS        512u
#define LNV_TERMINAL_MAX_SCROLLBACK  100000u
#define LNV_TERMINAL_MAX_FEED_BYTES  (1024u * 1024u)
#define LNV_TERMINAL_MAX_CSI_PARAMS  16u
#define LNV_TERMINAL_MAX_OSC_BYTES   4096u

typedef uint32_t LnvTerminalCellFlags;
#define LNV_TERM_CELL_BOLD      0x1u
#define LNV_TERM_CELL_ITALIC    0x2u
#define LNV_TERM_CELL_UNDERLINE 0x4u
#define LNV_TERM_CELL_INVERSE   0x8u
#define LNV_TERM_CELL_WIDE      0x10u
#define LNV_TERM_CELL_CONT      0x20u /* trailing cell of a wide glyph */

typedef struct LnvTerminalCell {
    uint32_t codepoint; /* Unicode scalar value; 0 = empty cell */
    LnvColor8 fg;
    LnvColor8 bg;
    uint16_t flags;     /* LnvTerminalCellFlags */
    uint16_t reserved;
} LnvTerminalCell;

typedef struct LnvTerminalInputEventArgs {
    uint32_t size;
    const uint8_t *bytes; /* valid only synchronously during callback */
    uint32_t len;
} LnvTerminalInputEventArgs;

typedef struct LnvTerminalResizeEventArgs {
    uint32_t size;
    uint32_t cols;
    uint32_t rows;
} LnvTerminalResizeEventArgs;

/* @thread ui-thread @ownership borrows ui @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD */
LNV_API LnvResult lnv_ext_register_terminal_view(LnvUi *ui, LnvWidgetClassId *out_widget);

/* Feed VT100/ANSI/CSI/OSC/SGR bytes (untrusted input; never executes processes or reads host FS).
 * @thread ui-thread @ownership borrows ui and bytes
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD */
LNV_API LnvResult lnv_terminal_view_feed(LnvUi *ui, LnvNode node, const uint8_t *bytes, size_t len);

/* Reset screen buffer, scrollback, cursor, and parser state. */
LNV_API LnvResult lnv_terminal_view_clear(LnvUi *ui, LnvNode node);
LNV_API LnvResult lnv_terminal_view_set_grid_size(LnvUi *ui, LnvNode node, uint32_t cols, uint32_t rows);
LNV_API LnvResult lnv_terminal_view_get_grid_size(const LnvUi *ui, LnvNode node, uint32_t *out_cols, uint32_t *out_rows);
LNV_API LnvResult lnv_terminal_view_set_scrollback_limit(LnvUi *ui, LnvNode node, uint32_t max_lines);

/* Inspect visible viewport cell at (row, col) and cursor position (0-based). */
LNV_API LnvResult lnv_terminal_view_get_cell(const LnvUi *ui, LnvNode node, uint32_t row, uint32_t col, LnvTerminalCell *out_cell);
LNV_API LnvResult lnv_terminal_view_get_cursor(const LnvUi *ui, LnvNode node, uint32_t *out_row, uint32_t *out_col, bool *out_visible);

/* Copy plain UTF-8 text of visible screen or active selection (small cap -> LNV_ERR_LIMIT_EXCEEDED + *out_len). */
LNV_API LnvResult lnv_terminal_view_copy_text(const LnvUi *ui, LnvNode node, bool selection_only,
                                              char *out_buf, size_t cap, size_t *out_len);
```

### 12.4 `TimelineView`（`include/lunivect/ext/timeline_view.h`）

- **硬上限**：单次查询/显示轨道上限 **`LNV_TIMELINE_VIEW_MAX_TRACKS = 1024u`**、单轨道标签 `256` 字节、标记点上限 **`4096u`**。
- **元数据（`metadata/ext/TimelineView.json`）**：属性 `fps`（Float，`60.0`，`1.0..240.0`）、`showFrames`（Bool，`false`）、`durationSec`（Float，`10.0`）、`trackHeight`（Float，`28.0`）、`headerWidth`（Float，`180.0`）；事件 `onSeek`（`LnvTimelineViewSeekEventArgs`）、`onItemMove`（`LnvTimelineViewMoveEventArgs`）、`onSelectionChange`。
- **核心类型与 API（全部 `@stability experimental`）**：

```c
#define LNV_TIMELINE_VIEW_MAX_TRACKS  1024u
#define LNV_TIMELINE_VIEW_MAX_MARKERS 4096u

typedef struct LnvTimelineViewTrack {
    uint32_t size;
    uint64_t track_id;
    const char *label_utf8;
    uint32_t item_count;
    bool expanded;
    bool is_group;
} LnvTimelineViewTrack;

typedef struct LnvTimelineViewItem {
    uint32_t size;
    uint64_t item_id;
    double start_sec;
    double duration_sec; /* 0.0 = keyframe diamond; > 0.0 = clip bar */
    LnvColor8 color;
} LnvTimelineViewItem;

typedef struct LnvTimelineViewMarker {
    uint32_t size;
    double time_sec;
    const char *label_utf8;
    LnvColor8 color;
} LnvTimelineViewMarker;

typedef struct LnvTimelineViewModel LnvTimelineViewModel;
typedef struct LnvTimelineViewModelVtbl {
    uint32_t size;
    uint32_t (*track_count)(const LnvTimelineViewModel *m);
    LnvResult (*get_track)(const LnvTimelineViewModel *m, uint32_t index, LnvTimelineViewTrack *out);
    LnvResult (*get_item)(const LnvTimelineViewModel *m, uint64_t track_id, uint32_t item_index, LnvTimelineViewItem *out);
    /* Optional writeback when user commits a clip/keyframe drag; NULL = read-only. */
    LnvResult (*move_item)(LnvTimelineViewModel *m, uint64_t track_id, uint64_t item_id,
                           double new_start_sec, double new_duration_sec);
} LnvTimelineViewModelVtbl;

struct LnvTimelineViewModel {
    const LnvTimelineViewModelVtbl *vtbl;
};

typedef struct LnvTimelineViewSeekEventArgs {
    uint32_t size;
    double time_sec;
} LnvTimelineViewSeekEventArgs;

typedef struct LnvTimelineViewMoveEventArgs {
    uint32_t size;
    uint64_t track_id;
    uint64_t item_id;
    double new_start_sec;
    double new_duration_sec;
} LnvTimelineViewMoveEventArgs;

/* @thread ui-thread @ownership borrows ui/model; markers copied internally */
LNV_API LnvResult lnv_ext_register_timeline_view(LnvUi *ui, LnvWidgetClassId *out_widget);
LNV_API LnvResult lnv_timeline_view_set_model(LnvUi *ui, LnvNode node, LnvTimelineViewModel *model);
LNV_API LnvResult lnv_timeline_view_refresh(LnvUi *ui, LnvNode node);
LNV_API LnvResult lnv_timeline_view_set_playhead(LnvUi *ui, LnvNode node, double time_sec);
LNV_API LnvResult lnv_timeline_view_get_playhead(const LnvUi *ui, LnvNode node, double *out_time_sec);
LNV_API LnvResult lnv_timeline_view_set_view_range(LnvUi *ui, LnvNode node, double start_sec, double end_sec);
LNV_API LnvResult lnv_timeline_view_set_markers(LnvUi *ui, LnvNode node,
                                                const LnvTimelineViewMarker *markers, uint32_t count);
LNV_API LnvResult lnv_timeline_view_get_selected(const LnvUi *ui, LnvNode node,
                                                 uint64_t *out_track_id, uint64_t *out_item_id, bool *out_has_selection);
```

### 12.5 `WaveformView` 与 `SpectrumView`（`include/lunivect/ext/audio_views.h`）

- **零依赖 `Lunivect::Audio`**：仅依赖 `Lunivect::UI`（传递使用 `Render2D`）。
- **硬上限**：单次峰值数组上限 **`LNV_WAVEFORM_MAX_PEAKS = 1048576u`**；频谱 bin 数量范围 **`[16u, 4096u]`**（`LNV_SPECTRUM_MIN_BINS` / `LNV_SPECTRUM_MAX_BINS`）。
- **元数据（`metadata/ext/WaveformView.json`、`SpectrumView.json`）**：
  - `WaveformView`：属性 `progress`（Float，`0.0`，`0.0..1.0`）、`showCenterLine`（Bool，`true`）；事件 `onSeek`（`LnvAudioSeekEventArgs`）。
  - `SpectrumView`：属性 `minDb`（Float，`-90.0`）、`maxDb`（Float，`0.0`）、`peakDecayPerSec`（Float，`24.0`）、`mode`（Enum：`bars|curve`，`bars`）、`freqScale`（Enum：`linear|log`，`log`）。
- **核心类型与 API（全部 `@stability experimental`）**：

```c
#define LNV_WAVEFORM_MAX_PEAKS 1048576u
#define LNV_SPECTRUM_MIN_BINS  16u
#define LNV_SPECTRUM_MAX_BINS  4096u

typedef struct LnvWaveformPeak {
    float min_val; /* finite, expected in [-1.0, 1.0] (clamped at draw time) */
    float max_val; /* finite, >= min_val (swapped/clamped if inverted) */
} LnvWaveformPeak;

typedef struct LnvAudioSeekEventArgs {
    uint32_t size;
    double normalized_pos; /* [0.0, 1.0] */
} LnvAudioSeekEventArgs;

typedef uint32_t LnvSpectrumMode;
#define LNV_SPECTRUM_MODE_BARS  0u
#define LNV_SPECTRUM_MODE_CURVE 1u

typedef uint32_t LnvSpectrumFreqScale;
#define LNV_SPECTRUM_FREQ_LINEAR 0u
#define LNV_SPECTRUM_FREQ_LOG    1u

/* @thread ui-thread @ownership borrows ui and peaks/bins (deep-copied into ui-owned widget state) */
LNV_API LnvResult lnv_ext_register_waveform_view(LnvUi *ui, LnvWidgetClassId *out_widget);
LNV_API LnvResult lnv_waveform_view_set_peaks(LnvUi *ui, LnvNode node,
                                              const LnvWaveformPeak *peaks, uint32_t count);
LNV_API LnvResult lnv_waveform_view_set_progress(LnvUi *ui, LnvNode node, double normalized_pos);
LNV_API LnvResult lnv_waveform_view_set_view_range(LnvUi *ui, LnvNode node, double start_norm, double end_norm);

LNV_API LnvResult lnv_ext_register_spectrum_view(LnvUi *ui, LnvWidgetClassId *out_widget);
LNV_API LnvResult lnv_spectrum_view_set_bins(LnvUi *ui, LnvNode node,
                                             const float *bins_db, uint32_t count);
LNV_API LnvResult lnv_spectrum_view_set_range_db(LnvUi *ui, LnvNode node, float min_db, float max_db);
LNV_API LnvResult lnv_spectrum_view_set_peak_decay(LnvUi *ui, LnvNode node, float db_per_sec);
LNV_API LnvResult lnv_spectrum_view_set_mode(LnvUi *ui, LnvNode node, LnvSpectrumMode mode);
LNV_API LnvResult lnv_spectrum_view_set_freq_scale(LnvUi *ui, LnvNode node, LnvSpectrumFreqScale scale);
LNV_API LnvResult lnv_spectrum_view_reset_peaks(LnvUi *ui, LnvNode node);
```

### 12.6 开放问题定案记录（Claude，2026-12-21）

- **`Timeline` 更名为 `TimelineView`（已定案）**：避免与 `include/lunivect/animation.h:620` 既有的 `LnvTimeline` / `lnv_timeline_*` 冲突，统一使用 `include/lunivect/ext/timeline_view.h`、`LnvTimelineView*`、`lnv_timeline_view_*`。
- **`Rev6-OQ-1`（已定案：方案 A + `LnvResult` 输出参数签名，2026-12-22 勘误）**：在 `include/lunivect/ui.h` 增量新增 `@stability experimental` 函数 `LNV_API LnvResult lnv_node_widget_state(LnvUi *ui, LnvNode node, LnvWidgetClassId expected_class, void **out_state);`；因 `src/ui/ui_registry.c:704-705` 子类会替换而非扩展父类 `state_size` / `state_align`，仅做**精确类 ID 匹配**，失败时 `*out_state` 置 `NULL` 并返回对应错误码；指针仅在本次同步调用期间有效，禁止缓存。
  - **勘误（PR `#393`，Claude 裁定）**：① 仅对动态注册类（`>= LNV_UI_CUSTOM_ID_FIRST`）开放，传入内置控件类 ID 或指向内置控件节点时一律返回 `LNV_ERR_INVALID_ARGUMENT`（防止应用依赖 `src/ui` 私有内部布局形成隐性 ABI）；② 以 `state_size == 0` 注册的动态类在精确匹配时返回 `LNV_OK` 且 `*out_state = NULL`。
  - **源码目录约定（PR `#393`）**：`Lunivect::Ext` 的源码平铺在 `src/ext/*.c`（头在 `include/lunivect/ext/*.h`，模块归属 `ext`）；`src/ext/<subdir>/` 仅用于 `tools/checks/modules.json` 中单独声明的子模块（如 `ext_model_import`）。
- **`Rev6-OQ-2`（已定案：方案 A + piece table/rope + 性能预算）**：`src/ext/` 内独立实现 `CodeEditor` 编辑核（piece table 或 rope + 亚线性行起点索引、保留 LF/CRLF、`Text` 公开字素簇接口、状态收敛着色缓存、100 万行打开 `<= 1 s` 与中间单字增删 `<= 1 ms` 性能预算、复用 `lnv_widget_set_text_input_ex` 镜像协议、`fuzz_code_editor`），不扩大 `ui_pro.h` 公共面。
- **`Rev6-OQ-3`（已定案：方案 A 动态事件注册）**：使用既有稳定接口 `lnv_ui_register_event`（ID `>= 0x10000`）动态注册并按 `lnv_ui_find_event` 查找；`metadata/ext/` 仅声明事件名与路由规则；`src/layout/runtime/layout_runtime.c:1312` 已通过 `lnv_ui_find_event` 绑定事件，实现 PR 须补 `.lnvl` 按名绑定集成测试。
