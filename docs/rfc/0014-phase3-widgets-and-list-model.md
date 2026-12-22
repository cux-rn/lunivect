# RFC-0014: Phase 3 控件（ListView / SplitView / Menu / Dialog / TabView）与列表数据源 `LnvListModel`

- 状态：**Accepted（2026-12-09，Claude）**
- 作者：Neon
- 审查者：Claude（首席架构师，依据 `DECISIONS.md` 2026-12-04 授权）
- 关联任务 / ADR：`T3-RFC-03`、`T3-UI-03`、`T3-UI-04`、`T3-VAL-01`（`apps/player-demo`）；`RFC-0011`（UI 核心 API）；`docs/ui/01-ui-object-model.md` §5.3、§7、§9、§10、§13；`docs/tasks/phase3-taskbook.md`

---

## 动机

Phase 2 完成了 UI 核心（`RFC-0011`）与 24 个基础/布局控件（`LNV_WIDGETS_LAYOUT`、`LNV_WIDGETS_BASIC`）。Phase 3（Opus 路线与仓库内 `apps/player-demo`）需要 5 类桌面生产力与播放器核心控件，以及不复制数据、可支撑 10 万～100 万级列表的虚拟化数据源接口：

1. **`LnvListModel` + `ListView`**：支撑 2 万首曲库乃至 100 万行列表的虚拟化滚动（可见区 + 缓冲回收、固定与可变行高、单选/多选、键盘导航、滚动锚定、稳态零堆分配）；
2. **`SplitView`**：多窗格可拖动分隔容器（侧边栏 + 曲库 + 详情/频谱等分屏布局，最小/最大尺寸与折叠）；
3. **`Menu` / `MenuItem` / `MenuSeparator`（含右键 `ContextMenu`）**：依托 `RFC-0011` §10 同表面弹出层与 `LnvCommand` 体系的命令菜单与级联子菜单；
4. **`Dialog`**：模态/非模态对话框（焦点陷阱、关闭恢复焦点、遮罩层、标准返回码）；
5. **`TabView`**：标签页容器（附加属性声明页签标题/图标/可关闭，仅排列与绘制活动页，保留非活动页状态）。

本 RFC 增补上述控件所需的公共 C API（`include/lunivect/ui.h`）、控件元数据（`metadata/widgets/` 与只追加的 `metadata/ids.json`）、语义角色、内置主题规则，以及稳态零分配与性能验收口径。全部新声明标 `@stability experimental`。

---

## 范围

| 部分 | 本 RFC | 延后 |
|---|---|---|
| `LnvListModel` SPI（零拷贝列表数据源 + 差异变更通知） | 完整定义 | — |
| `ListView`、`SplitView`、`Menu`/`MenuItem`/`MenuSeparator`、`Dialog`、`TabView` | 完整定义 | — |
| 注册组 `LNV_WIDGETS_EXTENDED`、新增 `LnvSemanticRole`、`LNV_POPUP_SCRIM`、事件参数结构体 | 完整定义 | — |
| 内置三套主题（Light / Dark / High Contrast）对上述控件的默认规则与令牌 | 完整定义 | — |
| 独立 OS 原生弹出窗口（超出主窗口边界） | 不定义（沿用 RFC-0011 §10 同表面覆盖层） | 后续按桌面需求另立 RFC |
| `TreeView`、`TableView`、`ComboBox`、`TextArea`、`DockSpace` | 不定义 | Phase 4 / 后续增补 |
| `.lnvl` 布局加载与 `lnv_ui_register_handler` | 不定义 | `RFC-0015`（Layout v1） |

---

## 详细设计

### 一、注册组与新增语义角色

#### 1.1 控件注册组（`include/lunivect/ui.h`）

```c
/* Existing (RFC-0011 §6):
 * #define LNV_WIDGETS_LAYOUT 0x1u
 * #define LNV_WIDGETS_BASIC  0x2u
 */
#define LNV_WIDGETS_EXTENDED 0x4u /* ListView, SplitView, Menu, MenuItem, MenuSeparator, Dialog, TabView */
```

- 与 Phase 2 一致，每个控件同时由 `tools/metagen` 在 `include/lunivect/ui_widgets.h` 生成独立的 `lnv_ui_register_widget_<snake>(LnvUi *ui)`，应用可按需单选注册以便链接器裁剪未用控件；调用 `lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_EXTENDED)` 则幂等注册整组。
- 命名遵循 `DECISIONS.md` R-18（代码中 `opus` 仅指 Opus 编解码器，且控件组不以具体应用命名）。
- `metadata/ids.json` 严格只追加，不重排或复用 Phase 2 已分配的 ID。

#### 1.2 新增 `LnvSemanticRole`（`include/lunivect/ui.h`，追加在 `LNV_ROLE_CANVAS = 16u` 之后）

```c
#define LNV_ROLE_LIST_ITEM 17u
#define LNV_ROLE_SPLITTER  18u
#define LNV_ROLE_MENU      19u
#define LNV_ROLE_MENU_ITEM 20u
#define LNV_ROLE_SEPARATOR 21u
#define LNV_ROLE_DIALOG    22u
#define LNV_ROLE_TAB_LIST  23u
#define LNV_ROLE_TAB       24u
#define LNV_ROLE_TAB_PANEL 25u
```

`metadata/metadata.schema.json` 的 `semantics.role` 枚举与 `tools/metagen/metagen.py` 的角色映射表同步追加上述 9 项。

---

### 二、列表数据源 SPI：`LnvListModel`

与 `RFC-0011` §9 的 `LnvModel` 一致（并统一 `docs/ui/01-ui-object-model.md` §7 中 `LnvListSource` 的命名），应用通过内嵌 `LnvListModel` 虚表提供数据，**控件永不复制整份业务列表**。

```c
#define LNV_LIST_NO_INDEX  UINT32_MAX
#define LNV_LIST_MAX_ITEMS 10000000u /* 10M hard safety cap */

typedef struct LnvListModel LnvListModel;

typedef uint32_t LnvListChangeKind;
#define LNV_LIST_CHANGE_RESET  0u /* whole model replaced/sorted/filtered; index/count/to_index ignored */
#define LNV_LIST_CHANGE_INSERT 1u /* [index, index + count) inserted */
#define LNV_LIST_CHANGE_REMOVE 2u /* [index, index + count) removed */
#define LNV_LIST_CHANGE_MOVE   3u /* [index, index + count) moved to to_index (index in post-remove coordinates) */
#define LNV_LIST_CHANGE_UPDATE 4u /* [index, index + count) mutated in place; count and keys unchanged */

typedef struct LnvListChange {
    LnvListChangeKind kind;
    uint32_t index;
    uint32_t count;
    uint32_t to_index; /* MOVE only; 0 for other kinds */
} LnvListChange;

typedef void (*LnvListModelChangedFn)(void *user, const LnvListChange *change);

typedef struct LnvListModelVtbl {
    uint32_t size;
    /** Return current row count (clamped by ListView to LNV_LIST_MAX_ITEMS). Required. */
    uint32_t (*count)(const LnvListModel *model);
    /**
     * Return a stable non-zero identity key for row `index`, used for scroll anchoring and
     * selection tracking across INSERT/REMOVE/MOVE. Optional: NULL falls back to (uint64_t)index + 1u.
     */
    uint64_t (*item_key)(const LnvListModel *model, uint32_t index);
    /**
     * Return a template bucket ID for row `index` so ListView recycles compatible subtrees
     * (e.g., 0 = track row, 1 = section header). Optional: NULL treats all rows as view_type 0.
     */
    uint32_t (*item_view_type)(const LnvListModel *model, uint32_t index);
    /**
     * Optional reverse lookup for stable keys after LNV_LIST_CHANGE_RESET (e.g., sorting or
     * filtering). Returns the current row index of `key`, or LNV_LIST_NO_INDEX if absent.
     * Optional: NULL means RESET clears selection and scrolls back to top.
     */
    uint32_t (*index_of_key)(const LnvListModel *model, uint64_t key);
    /** Subscribe to structural/data changes. Required. */
    LnvResult (*subscribe)(LnvListModel *model, LnvListModelChangedFn fn, void *user, uint64_t *out_token);
    /** Cancel a subscription returned by `subscribe`. Required. */
    void (*unsubscribe)(LnvListModel *model, uint64_t token);
} LnvListModelVtbl;

struct LnvListModel {
    const LnvListModelVtbl *vtbl; /* embed as the first member of your model */
};
```

#### 规则与线程约定

- **为什么没有 `item(i) -> LnvValue`**：播放器曲库等真实列表的每一行包含 5–10 个字段（曲名、艺人、专辑、时长、码率徽章、正在播放图标）。若强制通过单一 `LnvValue` 传出，要么需要嵌套字典（堆分配），要么无法表达复合行。采用 `LnvListModel`（提供结构、稳定键、模板类型与变更通知）+ `LnvListViewDelegate::bind_item`（由应用通过 `model` 指针直接读取结构体字段并写入复用项节点）可避免复制整份列表并最小化热路径开销。
- **只提供 SPI，不内置 `LnvStringListModel`**：Phase 3 仅暴露 `LnvListModel` 虚表接口，由应用与测试嵌入自定义业务模型（保持公共 API 精简）。
- **整体重置（`LNV_LIST_CHANGE_RESET`）后的选择、焦点与锚定**：
  - 当 `vtbl->index_of_key != NULL` 时：在应用 `RESET` 前记下当前选中键集合、焦点行键与滚动锚点键（`anchor_key` + `anchor_offset_in_viewport`）；`RESET` 后通过 `index_of_key` 逐一重映射到新下标（不存在返回 `LNV_LIST_NO_INDEX` 的项被剔除），恢复选中集合、焦点行与滚动锚点；若映射后选中集合变化则触发 `onSelectionChange`；
  - 当 `vtbl->index_of_key == NULL` 时：`RESET` 清空全部选择、焦点行置为 `LNV_LIST_NO_INDEX`、滚动偏移回到顶部（`(0, 0)`）；若重置前存在选中项则触发 `onSelectionChange`。
- **线程**：所有虚表函数与 `LnvListModelChangedFn` 通知都在 UI 属主线程（`owner-thread`）调用；后台线程更新曲库后应通过 `lnv_ui_post` 切回属主线程再触发变更通知。
- **所有权**：`ListView` 借用 `LnvListModel *`；应用必须在销毁 `model` 前先调用 `lnv_list_view_set_model(ui, list, NULL)` 或销毁该 `ListView` / `LnvUi`。
- **变更批处理**：同一帧内连续收到的多次 `LnvListModelChangedFn` 通知只记入 `ListView` 的轻量待处理队列（上限 256 条；超出或遇到 `RESET` 时折叠为单次 `RESET`），在 `lnv_ui_update` 的模型同步阶段统一应用，避免重复布局。
- **坐标约定（`MOVE`）**：`[index, index + count)` 先从列表中逻辑移除，再插入到移除后坐标 `to_index`（因此 `to_index <= old_count - count`）。非法区间（越界、`count == 0` 且非 `RESET`）在 Debug 下断言，Release 下安全降级为 `RESET`。

---

### 三、控件 1：`ListView`（虚拟化列表）

#### 3.1 元数据（`metadata/widgets/ListView.json`）

- `base`: `"Control"`，`content`: `"none"`（项节点由虚拟化池内部管理；外部调用 `lnv_node_append` 到 `ListView` 返回 `LNV_ERR_INVALID_ARGUMENT`）。
- `focusable`: `true`，`clip` 默认为 `true`（类型样式规则设置）。
- `semantics`: `{ "role": "list" }`。
- **属性**（与现有 `metadata/ids.json` 复用同名属性时保持类型与枚举序完全一致）：
  | 属性名 | 类型 | 默认值 | 影响 | 说明 |
  |---|---|---|---|---|
  | `orientation`（复用） | `Enum` `["horizontal", "vertical"]` | `"vertical"` | `measure`, `arrange`, `render` | 主滚动轴（枚举序与 `Slider` 一致） |
  | `itemExtent` | `Float`（min `0.0`） | `0.0` | `measure`, `arrange`, `render` | `> 0` 时启用固定行高/宽 O(1) 快速路径；`0` 表示可变尺寸（Fenwick 树） |
  | `estimatedItemExtent` | `Float`（min `1.0`） | `32.0` | `measure`, `arrange` | 可变尺寸模式下未测量项的估计主轴尺寸（DIP） |
  | `overscan` | `Float`（min `0.0`） | `0.0` | `arrange` | 视口前后预创建缓冲距离（DIP）；`0` 表示自动取 `1.0 ×` 视口主轴尺寸 |
  | `gap`（复用） | `Float`（min `0.0`） | `0.0` | `measure`, `arrange` | 相邻项间距（DIP） |
  | `selectionMode` | `Enum` `["none", "single", "multiple"]` | `"single"` | `semantics` | 选择模式 |
  | `scrollOffset`（复用） | `Point`（`LnvVec2`） | `[0.0, 0.0]` | `arrange`, `render` | 当前滚动偏移（DIP；竖向用 `.y`，横向用 `.x`，另一轴钳位为 `0`；`bindable`, `animatable`） |
  | `scrollBarVisibility` | `Enum` `["auto", "always", "never"]` | `"auto"` | `render` | 滚动条显示策略 |
- **事件**：
  | 事件名 | 路由 | 参数类型 | 说明 |
  |---|---|---|---|
  | `onSelectionChange` | `bubble` | `LnvListSelectionEventArgs` | 选中集合变更 |
  | `onItemActivate` | `bubble` | `LnvListItemEventArgs` | 双击或回车激活项 |
  | `onScroll`（复用 `LNV_UI_EVENT_SCROLL`） | `bubble` | `LnvScrollEventArgs` | 滚动偏移变化 |

#### 3.2 C API（`include/lunivect/ui.h`）

```c
typedef struct LnvListSelectionEventArgs {
    uint32_t primary_index;  /* anchor/focused selected index, or LNV_LIST_NO_INDEX */
    uint32_t selected_count;
} LnvListSelectionEventArgs;

typedef struct LnvListItemEventArgs {
    uint32_t index;
    uint64_t key;
} LnvListItemEventArgs;

typedef struct LnvListViewDelegate {
    uint32_t size;
    /**
     * Create a detached item root subtree for `view_type` (called only when the recycle pool
     * for `view_type` is empty). ListView takes ownership of `*out_node` and destroys it when
     * the ListView or delegate is cleared/destroyed.
     */
    LnvResult (*create_item)(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out_node);
    /**
     * Bind row `index` from `model` into `item_node`. Called before the item enters the
     * visible/overscan range and on LNV_LIST_CHANGE_UPDATE for realized items.
     * Steady-state scrolling requires this callback not to destroy or detach `item_node`.
     */
    void (*bind_item)(LnvUi *ui, LnvNode item_node, const LnvListModel *model, uint32_t index, void *user);
    /**
     * Optional hook called before `item_node` is moved into the recycle pool (e.g., to clear
     * transient image references or cancel item-scoped animations). NULL = no-op.
     */
    void (*unbind_item)(LnvUi *ui, LnvNode item_node, void *user);
    void *user;
} LnvListViewDelegate;

LNV_INLINE LnvListViewDelegate lnv_list_view_delegate_default(void)
{
    LnvListViewDelegate d;
    d.size = (uint32_t)sizeof(LnvListViewDelegate);
    d.create_item = NULL;
    d.bind_item = NULL;
    d.unbind_item = NULL;
    d.user = NULL;
    return d;
}

typedef uint32_t LnvListScrollAlign;
#define LNV_LIST_SCROLL_NEAREST 0u /* minimal scroll to bring item fully into view */
#define LNV_LIST_SCROLL_START   1u /* align item start with viewport start */
#define LNV_LIST_SCROLL_CENTER  2u /* center item in viewport */
#define LNV_LIST_SCROLL_END     3u /* align item end with viewport end */

/**
 * Attach or clear the borrowed data model of `list_view` (passing NULL detaches and recycles realized items).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `model`; caller must keep `model` alive until detached or `list_view` is destroyed.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_list_view_set_model(LnvUi *ui, LnvNode list_view, LnvListModel *model);

/**
 * Set or clear the item factory/binder delegate of `list_view` (passing NULL destroys pooled items).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD.
 * @ownership Copies `*delegate`; `delegate->user` is borrowed until replaced or `list_view` is destroyed.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_list_view_set_delegate(LnvUi *ui, LnvNode list_view, const LnvListViewDelegate *delegate);

/**
 * Scroll `list_view` so row `index` is aligned per `align`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (out of range / not ListView), LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD.
 * @ownership Updates `scrollOffset` (directly or via UI clock animation when `animate` is true and reduced motion is off).
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_list_view_scroll_to_index(LnvUi *ui, LnvNode list_view, uint32_t index,
                                                LnvListScrollAlign align, bool animate);

/**
 * Replace the selection set of `list_view`. In `single` mode, `count > 1` returns LNV_ERR_INVALID_ARGUMENT;
 * in `none` mode, `count > 0` returns LNV_ERR_PRECONDITION. Duplicate/unsorted indices are normalized.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD.
 * @ownership Copies indices into internal range-compressed storage.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_list_view_set_selection(LnvUi *ui, LnvNode list_view,
                                              const uint32_t *indices, uint32_t count);

/**
 * Clear all selected indices on `list_view`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership Mutates internal selection state in place.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_list_view_clear_selection(LnvUi *ui, LnvNode list_view);

/** @return true if `index` is currently selected, false otherwise. @ownership Pure query. @thread owner-thread @stability experimental */
LNV_API bool lnv_list_view_is_selected(const LnvUi *ui, LnvNode list_view, uint32_t index);

/** @return Total number of selected indices. @ownership Pure query. @thread owner-thread @stability experimental */
LNV_API uint32_t lnv_list_view_selected_count(const LnvUi *ui, LnvNode list_view);

/**
 * Copy up to `max` selected indices (ascending) into `out_indices`; passing `out_indices == NULL`
 * or `max == 0` queries the total count.
 * @return Total number of selected indices (may exceed `max`).
 * @ownership Writes into caller-owned `out_indices`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API uint32_t lnv_list_view_selected_indices(const LnvUi *ui, LnvNode list_view,
                                                uint32_t *out_indices, uint32_t max);

/** @return Current keyboard-focused row index, or LNV_LIST_NO_INDEX if none. @ownership Pure query. @thread owner-thread @stability experimental */
LNV_API uint32_t lnv_list_view_focused_index(const LnvUi *ui, LnvNode list_view);
```

#### 3.3 虚拟化、内存与零分配保证

1. **固定行高快速路径（`itemExtent > 0`）**：
   - 总内容主轴尺寸 = `count == 0 ? 0 : count * itemExtent + (count - 1) * gap`；偏移 ↔ 索引均为 O(1) 算术。
   - **不分配任何按行数组**：100 万行列表的几何索引占用 **0 字节**，仅实例化 `[first_visible - overscan, last_visible + overscan]` 约 30–80 个节点。
2. **可变行高路径（`itemExtent == 0`）**：
   - 采用增量 Fenwick 树（树状数组）存储每行相对 `estimatedItemExtent` 的差值 `delta[i] = measured[i] - estimatedItemExtent`（首次有实际测量偏离估计值时按需分配；每行 8 字节：原始 `float` + BIT `float`，100 万行约 8 MB，与 `01-ui-object-model.md` §9 一致）；前缀和与偏移二分查找（Fenwick 二进制提升）均为 **O(log N)**。
3. **回收池与两层稳态分配口径**：
   - 离开 `[first_keep, last_keep]` 的项节点调用 `unbind_item` 并移入按 `view_type` 分桶的回收池（仅藏起/脱出渲染布局链，**不销毁节点**，每桶池上限默认为 `max(64, 2 * visible_count)`）。
   - 进入范围的新索引先从对应 `view_type` 回收池取复用节点，仅池空时调 `create_item`；随后调 `bind_item` 刷新内容、同步 `LNV_STATE_SELECTED` 状态位并参与布局。
   - **第 1 层（`ListView` 自身机制严格零分配）**：回收池、几何索引、选择状态、滚动锚定与可见范围计算在池预热后的稳态滚动中**每帧 0 次堆分配**（用不设文字的行测试，连续滚动 200 帧分配次数 = 0）。
   - **第 2 层（带文字的行有界稳态）**：由于 `bind_item` 给复用行设置新文字时需驻留字符串并重建 `LnvTextLayout`，每次绑定允许分配；但在一定范围内来回滚动 **1 万行**时，**前后活跃堆字节数不增长**（分配与释放完全相抵，无累积泄漏），且帧耗时满足 `01-budget.md` 预算。待后续 Text 模块实现排版对象复用（`TD-019`）后再收紧此口径。
4. **滚动锚定**：
   - 在应用 `INSERT`/`REMOVE`/`MOVE` 变更前，记录首可见项的 `(anchor_index, anchor_key, anchor_offset_in_viewport)`；变更后通过变更区间或 `anchor_key` 重新定位新索引并补偿 `scrollOffset`，保证视口上方增删项时可见内容不跳动；`RESET` 时的锚定与选择重映射按 §二 `index_of_key` 规则执行。
5. **选择存储**：
   - `multiple` 模式用有序互不相交的闭区间 `[start, end]` 数组存储选中集合，Shift+Click 选中 50 万行只占 1 个区间（8 字节）；`INSERT`/`REMOVE` 时同步平移/裁剪区间，避免 O(N) 位图或哈希表。
6. **键盘导航、焦点与语义树范围**：
   - `Up`/`Down`（横向时 `Left`/`Right`）移动焦点行并滚动入视口；`PageUp`/`PageDown` 翻页；`Home`/`End` 跳首尾；`Enter`/`Space` 触发 `onItemActivate`（或切换选中）；`multiple` 模式下 `Shift+方向键` 扩选、`Ctrl+Space` 切换单行、`Ctrl+A` 全选；
   - **语义树范围（Phase 3）**：`ListView` 的派生语义树**仅暴露当前已实例化的行**（`LNV_ROLE_LIST_ITEM`），不为未实例化行合成语义节点；`LnvSemantics` 尚无集合总大小与项索引字段（`setsize` / `posinset`），留待 Phase 4 无障碍阶段增补（见 §兼容性）。

---

### 四、控件 2：`SplitView`（可拖动分屏容器）

#### 4.1 元数据（`metadata/widgets/SplitView.json`）

- `base`: `"Control"`，`content`: `"multiple"`（直接子节点即各窗格；0 或 1 个子节点时退化为单窗格、不显示分隔条）。
- `semantics`: `{ "role": "group" }`（各分隔条通过子语义或焦点项暴露 `LNV_ROLE_SPLITTER`）。
- **自身属性**：
  | 属性名 | 类型 | 默认值 | 影响 | 说明 |
  |---|---|---|---|---|
  | `orientation`（复用） | `Enum` `["horizontal", "vertical"]` | `"horizontal"` | `measure`, `arrange`, `render` | `horizontal` 窗格左右排布，`vertical` 上下排布 |
  | `splitterThickness` | `Float`（min `1.0`） | `4.0` | `measure`, `arrange`, `render` | 分隔条视觉与占布局宽度（DIP） |
  | `splitterHitThickness` | `Float`（min `1.0`） | `8.0` | `render` | 分隔条命中热区宽度（以视觉中心对称扩展，不改变窗格布局） |
  | `liveResize` | `Bool` | `true` | `render` | `true` 拖动时实时重排；`false` 拖动时只画预览指示条，松手后应用 |
- **附加属性**（挂在子节点上，遵循 `RFC-0011` §4.2，先设再挂与换父保留均有效）：
  | 附加属性名 | 类型 | 默认值 | 影响 | 说明 |
  |---|---|---|---|---|
  | `SplitView.size` | `Length` | `fill(1)` | `measure`, `arrange` | 窗格主轴初始/当前尺寸（支持 `dp`、`px`、`%`、`em`、`fill`/`*`、`auto`） |
  | `SplitView.minSize` | `Length` | `48 dp` | `measure`, `arrange` | 窗格最小主轴尺寸；只允许 `dp`、`px`、`%`、`em`（不允许 `fill`、`auto`，与 `minWidth`/`minHeight` 一致） |
  | `SplitView.maxSize` | `Length` | `auto`（不限） | `measure`, `arrange` | 窗格最大主轴尺寸；`auto` 表示不限（实现时按 `INFINITY` 处理，与 `maxWidth`/`maxHeight` 一致）；其余只允许 `dp`、`px`、`%`、`em` |
  | `SplitView.collapsible` | `Bool` | `false` | `arrange` | 是否允许拖动过阈值或双击折叠 |
  | `SplitView.collapsed` | `Bool` | `false` | `measure`, `arrange`, `render`, `semantics` | 折叠状态；为 `true` 时主轴占 0 DIP 且跳过绘制/命中 |
- **事件**：
  - `onResize`（`bubble`，参数 `LnvSplitResizeEventArgs`）：
    ```c
    typedef struct LnvSplitResizeEventArgs {
        uint32_t splitter_index; /* 0 = between pane 0 and pane 1 */
        float before_size;       /* DIP of pane before splitter */
        float after_size;        /* DIP of pane after splitter */
    } LnvSplitResizeEventArgs;
    ```

#### 4.2 布局与交互规则

1. **尺寸分配**：可用主轴空间 = 容器内容主轴 − `(visible_pane_count - 1) * splitterThickness`。先计算 `dp`/`%`/`auto` 窗格并钳位到 `[minSize, maxSize]`，再把剩余空间按 `fill` 权重分配并迭代满足 `minSize`/`maxSize` 约束。使用 UI 自有的只增不减暂存栈（与 `Row`/`Column`/`Grid` 一致），稳态拖动零堆分配。
2. **分隔条交互**：
   - 悬停分隔条热区时通过宿主服务设光标 `LNV_CURSOR_RESIZE_EW`（`horizontal`）或 `LNV_CURSOR_RESIZE_NS`（`vertical`）；
   - 按下捕获指针，拖动只调整相邻两个未折叠窗格（总和守恒），尊重各自 `[minSize, maxSize]`；当某侧 `collapsible == true` 且目标尺寸 `< minSize * 0.5` 时置 `SplitView.collapsed = true`，向相反方向拖过阈值自动展开；
   - 拖动结果写回相邻两窗格的 `SplitView.size`（按当前单位类型：若原为 `dp` 写新 `dp`，原为 `fill`/`%` 按新占比重算权重/百分比，保证窗口缩放时比例行为符合预期）；
   - 双击分隔条：若相邻窗格有可折叠者则切换折叠，否则按默认初始尺寸复位。
3. **RTL**：`horizontal` 且 `direction == rtl` 且 `mirror == true` 时，窗格顺序与拖动增量符号自动镜像。
4. **键盘**：分隔条可获得焦点（`Tab` 遍历），方向键按 10 DIP（`Shift` 为 40 DIP）调整，`Home`/`End` 跳到极限或折叠。

---

### 五、控件 3：`Menu` / `MenuItem` / `MenuSeparator`（菜单与右键菜单）

#### 5.1 为什么用节点组合而非扁平结构体数组

菜单由 3 个内置控件类组合：`Menu`（容器）、`MenuItem`（菜单项）、`MenuSeparator`（分隔线）。原因：
- 与 `.lnvl` 声明式语法（`RFC-0015`）天然统一，无需额外发明菜单专用 DSL；
- 直接复用属性绑定（`checked`、`enabled`、`text`）、`LnvCommand` 绑定（`command` 属性自动同步标题、禁用态与平台快捷键文本）、主题规则（`Menu`、`MenuItem:hover`、`MenuItem:disabled`、`MenuSeparator`）与派生语义树；
- 级联子菜单复用已有的 `lnv_ui_open_popup` 覆盖层机制，无第二套弹出管线。

#### 5.2 元数据

1. **`Menu`**（`metadata/widgets/Menu.json`）：
   - `base`: `"Control"`，`content`: `"multiple"`，`focusScope`: `true`，`semantics`: `{ "role": "menu" }`。
   - 布局为垂直列，自动对齐所有子 `MenuItem` 的四列：勾选/图标列、标题列、快捷键/子菜单箭头列（测量两遍：第一遍算最大标题宽与最大快捷键宽，第二遍统一对齐）。
2. **`MenuItem`**（`metadata/widgets/MenuItem.json`）：
   - `base`: `"Control"`，`content`: `"none"`，`focusable`: `true`，`semantics`: `{ "role": "menu_item", "nameFrom": "text" }`。
   - 属性：
     | 属性名 | 类型 | 默认值 | 说明 |
     |---|---|---|---|
     | `text`（复用） | `String` | `""` | 显示文本；若为空且绑定了 `command`，回退显示 `command` 的 `label` |
     | `iconName`（复用） | `String` | `""` | 左侧图标名 |
     | `command`（复用） | `CommandRef` | `{0}` | 绑定 `LnvCommand`：自动同步 `enabled` 状态与快捷键文本（经 `lnv_ui_shortcut_text`），激活时执行命令 |
     | `shortcutText` | `String` | `""` | 未绑定 `command` 时手动显示的快捷键文本 |
     | `checkable` | `Bool` | `false` | 是否为可勾选菜单项 |
     | `checked`（复用） | `Bool` | `false` | 勾选状态（`bindable`，同步 `LNV_STATE_CHECKED` 与 `LNV_SEM_STATE_CHECKED`） |
     | `submenu` | `NodeRef` | `{0}` | 指向一个**游离的** `Menu` 节点；非 `{0}` 时显示子菜单箭头，激活或悬停后级联打开。**所有权**：`NodeRef` 仅为非持有引用，销毁父 `Menu` 或 `MenuItem` **不会**销毁被 `submenu` 指向的子菜单节点（由应用自行销毁或复用；`lnv_ui_destroy` 时会统一回收 UI 内全部存活节点） |
   - 事件：`onClick`（复用 `LNV_UI_EVENT_CLICK`，仅非子菜单项激活时触发）。
3. **`MenuSeparator`**（`metadata/widgets/MenuSeparator.json`）：
   - `base`: `"Node"`，`content`: `"none"`，`focusable`: `false`，`hitTestVisible`: `false`，`semantics`: `{ "role": "separator" }`。

#### 5.3 C API 辅助函数（`include/lunivect/ui.h`）

```c
/**
 * Open a detached `Menu` node anchored to `anchor` using the UI overlay layer (LNV_POPUP_LIGHT_DISMISS).
 * Saves the current focus node and restores it when the menu chain closes.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not Menu or already attached), LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_PRECONDITION, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD.
 * @ownership `menu` remains owned by `ui` and is detached (not destroyed) on close.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_menu_open(LnvUi *ui, LnvNode menu, LnvNode anchor,
                                LnvPopupPlacement placement, LnvVec2 offset);

/**
 * Open a detached `Menu` node as a context menu at `viewport_point` (DIP), inheriting theme/RTL
 * from `anchor` (or root when `anchor` is `{0}`).
 * @return Same as `lnv_menu_open`.
 * @ownership Same as `lnv_menu_open`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_menu_open_context(LnvUi *ui, LnvNode menu, LnvNode anchor, LnvVec2 viewport_point);

/**
 * Close an open `Menu` and any open descendant submenus. No-op if not currently open.
 * @return None.
 * @ownership Detaches open menu nodes; does not destroy them.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API void lnv_menu_close(LnvUi *ui, LnvNode menu);
```

#### 5.4 级联子菜单与键盘行为

- **悬停打开/切换**：悬停到带 `submenu` 的 `MenuItem` 经 150 ms 定时器（`lnv_widget_request_timer`）打开子菜单，锚定到该 `MenuItem`（`LNV_POPUP_END`，溢出视口则自动翻至 `LNV_POPUP_START`，RTL 自动镜像）；同时只允许同一层打开一个子菜单，且检测环（若 `submenu` 已在当前打开链中，返回 `LNV_ERR_PRECONDITION`）。
- **关闭传播**：
  - 点击叶子 `MenuItem`（非禁用、无 `submenu`）：若 `checkable` 则切换 `checked`，派发 `onClick`、关闭整条菜单链并恢复打开前焦点，随后执行绑定的 `command`（若有，使“粘贴”等命令作用在恢复了焦点的目标控件上）；
  - `Esc` 或 `Left`（RTL 下 `Right`）：仅关闭最深一层子菜单并把焦点还给父 `MenuItem`；在根菜单按 `Esc` 或点击菜单链外区域则关闭整条链并恢复焦点。
- **键盘导航**：`Up`/`Down` 循环跳过禁用项与 `MenuSeparator`，`Home`/`End` 跳首尾可用项，`Right`（RTL 下 `Left`）或 `Enter`/`Space` 打开子菜单或激活叶子项。

#### 5.5 长菜单滚动

当菜单项总高度超过窗口（或安全区/软键盘之上）的可用高度时，菜单启用内部纵向滚动，而非溢出窗口或压扁菜单项：

- **高度上限**：弹出层布局传入的 `constraints.max_height` 即窗口可用内容高度上限；若内容总高超出 `max_height`，菜单高度钳位在 `max_height` 内并进入溢出滚动状态（`overflowing`）。
- **上下滚动区**：溢出期间在内容区顶部和底部各保留一条固定高度（`18 DIP`；极端小高度下按比例收敛）的箭头滚动区，分别绘制居中向上/向下箭头图标（到达对应边界时以禁用色显示）。固定保留避免滚动到端点时内容区跳动。
- **裁剪与命中**：菜单裁剪到自身边框盒；溢出期间，子项绘制与指针命中测试额外裁剪到上下滚动区之间的视口框。落在上下滚动区内的指针命中菜单本身，不会误点被滚到其下方的菜单项。
- **滚轮滚动**：纵向 `POINTER_WHEEL` 按 `RFC-0037` §2 换算距离、按 §3 运动，并钳位到 `[0, max_scroll]`；目标位置不再变化时事件交给外层。
- **悬停连续滚动**：指针进入或停留在上/下滚动区且该方向仍可滚动时，菜单按固定间隔（`30 ms`、`8 DIP`/步）通过 `lnv_widget_request_timer` 连续滚动；**连续滚动期间不得每帧分配堆内存**。指针离开滚动区或到达边界即停止。
- **键盘保持可见**：`Up`/`Down`/`Home`/`End` 及打开时的初始焦点均确保当前聚焦项的纵向范围完全落在视口框内（`Home`/`End` 到首尾可用项并滚动到对应端）。
- **子菜单与重开复位**：子菜单同为 `Menu` 节点，自动复用上述全部规则。每次打开或关闭菜单时将滚动偏移复位为 `0` 并清除滚动方向。

---

### 六、控件 4：`Dialog`（模态与非模态对话框）

#### 6.1 元数据（`metadata/widgets/Dialog.json`）

- `base`: `"Control"`，`content`: `"single"`（正文区域容器，与 `Window`/`Panel` 一致；应用可放入 `Column`/`Grid` 承载正文与底部按钮栏）。
- `focusScope`: `true`，`semantics`: `{ "role": "dialog", "nameFrom": "title" }`。
- **属性**：
  | 属性名 | 类型 | 默认值 | 影响 | 说明 |
  |---|---|---|---|---|
  | `title`（复用） | `String` | `""` | `measure`, `render`, `semantics` | 对话框标题栏文本（为空且 `showCloseButton == false` 时隐藏标题栏） |
  | `modal` | `Bool` | `true` | `semantics` | `true` 时使用 `LNV_POPUP_MODAL` 阻断下层输入并绘制遮罩层 |
  | `dismissible` | `Bool` | `true` | — | `true` 时允许按 `Esc` 或点击遮罩关闭（`LNV_POPUP_LIGHT_DISMISS`） |
  | `showCloseButton` | `Bool` | `true` | `measure`, `arrange`, `render` | 标题栏右上角关闭按钮 |
- 注：**不设 `Dialog.scrimColor` 属性**；模态遮罩颜色统一由弹出层有效主题的 `color.scrim` 令牌决定（如需定制某对话框遮罩色，可通过派生主题 + `lnv_node_set_theme` 覆盖 `color.scrim`）。
- **事件**：
  - `onClose`（`direct`，参数 `LnvDialogCloseEventArgs`）：
    ```c
    #define LNV_DIALOG_RESULT_NONE   0
    #define LNV_DIALOG_RESULT_ACCEPT 1
    #define LNV_DIALOG_RESULT_CANCEL 2

    typedef struct LnvDialogCloseEventArgs {
        int32_t result;             /* LNV_DIALOG_RESULT_* or application-defined int32 */
        LnvPopupCloseReason reason; /* PROGRAM / OUTSIDE / ESCAPE */
    } LnvDialogCloseEventArgs;
    ```

#### 6.2 C API（`include/lunivect/ui.h`）

```c
/* Popup overlay flag addition in include/lunivect/ui.h (RFC-0011 §10): */
#define LNV_POPUP_SCRIM 0x8u /* draw a viewport backdrop scrim using the popup's effective `color.scrim` theme token */

/**
 * Open a detached `Dialog` node centered in the viewport via the UI overlay layer.
 * Inherits theme/font/RTL from `anchor` (or root when `anchor` is `{0}`).
 * Moves focus into the dialog (first focusable descendant, or the dialog itself) and saves the
 * previous focus node for restoration on close.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not Dialog or attached), LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_PRECONDITION (already open), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD.
 * @ownership `dialog` remains owned by `ui` and is detached (not destroyed) on close.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_dialog_open(LnvUi *ui, LnvNode dialog, LnvNode anchor);

/**
 * Programmatically close an open `Dialog` with `result`, emitting `onClose` (reason = PROGRAM)
 * and restoring focus to the node focused before `lnv_dialog_open` (if still valid and visible).
 * No-op if `dialog` is not open.
 * @return None.
 * @ownership Detaches `dialog`; does not destroy it.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API void lnv_dialog_close(LnvUi *ui, LnvNode dialog, int32_t result);

/** @return true if `dialog` is currently open in the overlay layer. @ownership Pure query. @thread owner-thread @stability experimental */
LNV_API bool lnv_dialog_is_open(const LnvUi *ui, LnvNode dialog);
```

#### 6.3 弹出层遮罩与焦点陷阱补充

- 在 `LnvPopupDesc::flags` 新增 `LNV_POPUP_SCRIM = 0x8u`；在 `src/ui/ui_popup.c` 中，凡带 `LNV_POPUP_SCRIM` 的弹出层均在其内容正下方绘制全视口遮罩矩形，颜色取该弹出层有效主题的 `color.scrim` 令牌。
- `lnv_dialog_open` 当 `modal == true` 时组合 `LNV_POPUP_MODAL | LNV_POPUP_SCRIM`（若 `dismissible == true` 再叠加 `LNV_POPUP_LIGHT_DISMISS`）；非模态 `Dialog` 不设 `LNV_POPUP_MODAL` 与 `LNV_POPUP_SCRIM`，不画遮罩且不阻断下层输入。自定义模态弹出层（命令面板、抽屉等）同样可直接复用 `LNV_POPUP_SCRIM`。
- 当用户通过 `Esc`、点击遮罩或点击标题栏关闭按钮关闭时，`result` 固定为 `LNV_DIALOG_RESULT_CANCEL`，并分别上报对应的 `LnvPopupCloseReason`（关闭按钮报 `LNV_POPUP_CLOSE_PROGRAM`），触发 `onClose` 并恢复先前焦点。
- 多层嵌套模态对话框按 LIFO 栈顺序恢复焦点与遮罩。

---

### 七、控件 5：`TabView`（标签页容器）

#### 7.1 元数据（`metadata/widgets/TabView.json`）

- `base`: `"Control"`，`content`: `"multiple"`（每个直接子节点是一页内容，无需额外 `TabPage` 包装节点，与 `Dock`/`Grid` 的附加属性设计一致）。
- `semantics`: `{ "role": "tab_list" }`。**Phase 3 语义树范围**：由于页签头由 `TabView` 自行绘制而非独立 `LnvNode`，Phase 3 中 `TabView` 暴露为单个 `LNV_ROLE_TAB_LIST` 节点，其 `value` 为当前 `selectedIndex`（`min_value = 0`、`max_value = count - 1`，无页时 `NaN`），`value_text` 为当前页签 `TabView.title`，支持 `LNV_SEM_ACTION_SET_VALUE`（参数为 `Int32` 或 `Float` 目标索引，跳过禁用页签或返回 `LNV_ERR_PRECONDITION`）切换页签；每个页签头单独成为 `LNV_ROLE_TAB` 语义节点与活动页暴露为 `LNV_ROLE_TAB_PANEL` 留到 Phase 4 无障碍桥阶段实现。
- **自身属性**：
  | 属性名 | 类型 | 默认值 | 影响 | 说明 |
  |---|---|---|---|---|
  | `selectedIndex` | `Int32`（min `-1`） | `0` | `measure`, `arrange`, `render`, `semantics` | 活动页签索引；`-1` 表示无选中页；超出子节点数时钳位到最后一个可用页（`bindable`） |
  | `tabPlacement` | `Enum` `["top", "bottom", "start", "end"]` | `"top"` | `measure`, `arrange`, `render` | 标签栏方位（`start`/`end` 随 RTL 镜像） |
  | `tabBarAlignment` | `Enum` `["start", "center", "end", "stretch"]` | `"start"` | `arrange` | 标签栏内页签对齐方式 |
  | `tabOverflow` | `Enum` `["scroll", "shrink"]` | `"scroll"` | `measure`, `arrange` | 页签总宽超过标签栏时的处理策略（`scroll` 支持滚轮与左右箭头滚动） |
- **附加属性**（挂在各页子节点上）：
  | 附加属性名 | 类型 | 默认值 | 影响 | 说明 |
  |---|---|---|---|---|
  | `TabView.title` | `String` | `""` | `measure`, `render`, `semantics` | 页签标题 |
  | `TabView.iconName` | `String` | `""` | `measure`, `render` | 页签图标 |
  | `TabView.closable` | `Bool` | `false` | `measure`, `render` | 是否显示页签关闭按钮 |
  | `TabView.disabled` | `Bool` | `false` | `render`, `semantics` | 禁用该页签（不可点击/键盘切换选中） |
- **事件**：
  ```c
  typedef struct LnvTabChangeEventArgs {
      int32_t old_index;
      int32_t new_index;
  } LnvTabChangeEventArgs;

  typedef struct LnvTabCloseEventArgs {
      int32_t index;
      LnvNode page;
  } LnvTabCloseEventArgs;
  ```
  - `onTabChange`（`bubble`，参数 `LnvTabChangeEventArgs`）：`selectedIndex` 改变时触发；
  - `onTabCloseRequested`（`bubble`，参数 `LnvTabCloseEventArgs`）：点击关闭按钮或按中键 / `Ctrl+W`（聚焦在页签栏时）触发；**`TabView` 不自动销毁页面节点**，由应用决定直接 `lnv_node_destroy` / `lnv_node_detach` 或弹窗确认。

#### 7.2 布局、状态保留与键盘行为

- **非活动页行为**：只有 `index == selectedIndex` 的页子节点参与 `measure`、`arrange`、`draw` 与 `hit_test`；非活动页保留全部节点树、属性、滚动偏移与输入框内容，切换回来时零重建开销。
- **子节点增删修正**：当当前选中页被移除时，自动向后或向前选中最近的非禁用页（若无则置 `-1`），触发 `onTabChange`。
- **键盘**：
  - 焦点在标签栏时：`Left`/`Right`（`start`/`end` 布局为 `Up`/`Down`）切换选中页（跳过 `TabView.disabled`），`Home`/`End` 跳首尾，`Delete` 触发 `onTabCloseRequested`（当 `closable == true`）；
  - 焦点在 `TabView` 任意后代内时：`Ctrl+Tab` / `Ctrl+Shift+Tab` 循环切换页签。

---

### 八、内置主题增补

内置三套主题（`Light`、`Dark`、`High Contrast`）在 `metadata/themes/` 中增补令牌与规则（由 `tools/metagen` 生成 `builtin_themes.c`）：

- **新增令牌**：`color.scrim`（Light `rgba(0,0,0,0.35)`、Dark `rgba(0,0,0,0.55)`、High Contrast `rgba(0,0,0,0.75)`）、`color.splitter`、`color.splitter.hover`、`color.surface.menu`、`color.surface.dialog`、`color.tab.active`、`color.tab.inactive`、`color.list.selected`、`color.list.hover`。
- **新增类型规则**：`ListView`（`clip = true`）、`SplitView`、`Menu`、`MenuItem`（含 `:hover`、`:selected`、`:disabled`）、`MenuSeparator`、`Dialog`、`TabView`，全部支持 `compact / regular / comfortable` 三档密度。

---

## 兼容性

- **严格向后兼容（仅追加）**：
  - `include/lunivect/ui.h` 仅新增宏、结构体与函数声明，不修改任何 Phase 2 已有签名或结构体字段布局；
  - `metadata/ids.json` 仅追加新控件、属性与事件 ID，不改动任何已有 ID；
  - `LNV_WIDGETS_LAYOUT` 与 `LNV_WIDGETS_BASIC` 行为不变，不使用 `LNV_WIDGETS_EXTENDED` 的 Phase 2 程序零体积增量。
- **语义树 Phase 3 范围与 Phase 4 演进**：
  - `ListView` 在 Phase 3 仅将已实例化行暴露到派生语义树中；`LnvSemantics` 尚无"集合大小（setsize）/ 项位置（posinset）"字段，将在 Phase 4 接入 Windows UIA / 无障碍桥时追加（向后兼容扩展结构体）；
  - `TabView` 在 Phase 3 暴露为 `LNV_ROLE_TAB_LIST` + `value`（`selectedIndex`）+ `LNV_SEM_ACTION_SET_VALUE`，逐页签语义节点留到 Phase 4。
- **文档对齐**：本 RFC 获批并实现后，同步在 `docs/ui/01-ui-object-model.md` §7 标注 `LnvListSource` 在 C API 中命名为 `LnvListModel`。

---

## 备选方案

1. **`LnvListModel` 是否提供通用 `item(index) -> LnvValue`**：
   - 备选：让模型直接返回 `LnvValue`（单字段或字典）。
   - 不选原因：真实桌面列表行几乎都是多列复合结构（曲名/艺人/时长/图标），单值接口无法满足，而引入字典值类型会违背稳态零分配目标；`LnvListModel` + `bind_item` 委托回调零分配、类型安全且易于和任意业务数据结构对接。
2. **`Menu` 用扁平 `LnvMenuItemDesc[]` 数组还是节点树（`Menu`/`MenuItem`/`MenuSeparator`）**：
   - 备选：提供 `lnv_menu_set_items(ui, menu, items, count)`。
   - 不选原因：会分裂 C API 与 `.lnvl` 布局模型，并需要额外同步命令状态/绑定/主题类；节点树模型可直接复用现有属性、绑定、命令、主题与语义树全部基础设施。
3. **`TabView` 是否引入独立的 `TabPage` 控件类**：
   - 备选：要求每个页签必须包一层 `TabPage { title = "..." }`。
   - 不选原因：与已有 `Dock.side`、`Grid.row` 的附加属性体系不一致，并多一层无意义包装节点；附加属性（`TabView.title`/`iconName`/`closable`/`disabled`）在 C 与 `.lnvl` 中都更简洁。

---

## 测试计划（获批后在 `T3-UI-03` / `T3-UI-04` / `T3-VAL-01` 执行）

1. **元数据与 ABI 检查**：`tools/metagen/metagen.py --check`、故意违规元数据自测、C17 与 C++17 双编译检查。
2. **`ListView` 专项单测与基准**：
   - 100 万行固定行高：内存占用验证（无按行数组，活跃 + 池节点数有界）、跳到第 999,999 行与来回滚动；
   - 可变行高 Fenwick 树：混合高度随机滚动、偏移↔索引双向一致、插入/删除/移动后滚动锚定不跳动；
   - `RESET` 重映射：`index_of_key != NULL` 时排序/过滤后选择、焦点行与滚动锚点按键保持；`index_of_key == NULL` 时清空选择、回到顶部并派发 `onSelectionChange`；
   - **两层分配计数测试**：
     - 机制层零分配：使用**不设文字的行**，回收池预热后连续滚动 200 帧（含不同 `view_type` 切换），堆分配次数 = 0；
     - 带文字行稳态无增长：在固定范围内来回滚动 **1 万行**带文字项，验证前后活跃字节数不增长（分配与释放相抵）且单帧耗时达标；
   - 选择（`none`/`single`/`multiple`、范围选择 50 万行、删除选中项后区间修正）与键盘导航；
   - 基准 `B-LIST-1M`（写入 `tools/bench/bench.py` 与标准报告）。
3. **`SplitView` 单测**：多窗格比例与 `Length` 类型的 `minSize`/`maxSize`（含 `auto` 不限、非法 `fill` 拒绝）钳位、拖动零分配、折叠/展开、RTL 镜像、键盘调宽、`liveResize = false` 预览。
4. **`Menu` / `Dialog` / `TabView` 单测**：
   - 级联子菜单打开/关闭、环检测、父菜单销毁不销毁 `submenu` 节点、`LnvCommand` 禁用态与快捷键文本同步、Esc/外部点击关闭链与焦点恢复；
   - 模态对话框 `LNV_POPUP_SCRIM`（使用主题 `color.scrim`）与遮罩拦截下层点击、Tab 焦点陷阱、Esc/取消/确定结果码、嵌套对话框 LIFO 焦点恢复；
   - `TabView` 切换保留非活动页状态、`TabView.disabled` 跳过、`LNV_SEM_ACTION_SET_VALUE` 语义切页、`onTabCloseRequested` 不自动销毁、移除当前页后自动修正 `selectedIndex`、滚轮溢出滚动。
5. **视觉与集成验证**：
   - 离屏 Golden（使用仓库内 OFL 测试字体，覆盖 Light / Dark 主题下的 `ListView`、`SplitView`、`Menu`、`Dialog`、`TabView`）；
   - Gallery 新增 Phase 3 控件演示页；`apps/player-demo` 以 2 万首合成曲库验证 `ListView` + `SplitView` + `Menu` + `Dialog` + `TabView` 综合交互。

---

## 审定决定与后续记录（2026-12-09，Claude）

1. **只提供 `LnvListModel` SPI**：不做内置 `LnvStringListModel`；
2. **`ListView` 复用 `LNV_PROP_SCROLL_OFFSET`（`Point`）**；
3. **`LnvPopupDesc` 追加 `LNV_POPUP_SCRIM = 0x8u`**：遮罩颜色统一取弹出层有效主题的 `color.scrim` 令牌，移除 `Dialog.scrimColor`；
4. **`LNV_WIDGETS_EXTENDED`（`0x4u`）**：替代 `LNV_WIDGETS_OPUS`（遵循 `DECISIONS.md` R-18）；
5. **两层稳态分配口径 + `TD-019`**：`ListView` 自身机制严格零分配，带文字行来回滚动 1 万行活跃字节不增长；Text 模块排版对象复用记入 `TECH_DEBT.md`（`TD-019`）；
6. **放到实现阶段评估（不阻塞）**：`ListView` 按键首字母跳转（type-ahead）在 `T3-UI-03` 实现时评估，不在此 RFC 中提前增加公共 API；
7. **兼容性说明（PR #107 审定补充）**：`ListView` 内部缓存选中行键的上限为 `4096` 行；当单次选中超过 4096 行（如 `Ctrl+A` 全选大列表）并收到 `LNV_LIST_CHANGE_RESET` 时，即便模型提供 `index_of_key`，也退化为仅按 `primary_key` 恢复主选行（见 `KI-049`）。
