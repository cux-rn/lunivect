# RFC-0017: 无障碍平台桥（Windows UIA）与语义树增补（扩展 RFC-0011 §11）

- 状态：Accepted（2026-12-10，Claude）
- 作者：Neon
- 审查者：Claude
- 关联任务 / ADR：`T4-RFC-02`、`T4-A11Y-01`；前置规范 `docs/rfc/0011-ui-core-api.md` §11、`docs/rfc/0014-phase3-widgets-and-list-model.md`；设计文档 `docs/ui/01-ui-object-model.md` §11；已知问题 `KI-050`；线程与生命周期 `docs/architecture/07-memory-and-lifetime.md`、`08-threading.md`；模块依赖 `tools/checks/modules.json`

---

## 动机

`RFC-0011` §11 在 Phase 2 建立了平台无关的最小语义树接口（`LnvSemantics`、`lnv_ui_semantics`、`lnv_ui_semantic_children`、`lnv_ui_semantic_action`），并在 `RFC-0014` 中扩展了 Phase 3 控件语义角色。然而在进入 Phase 4 的 Windows 无障碍闭环（`T4-A11Y-01`，目标：Windows 讲述人 Narrator 与 NVDA 遍历并键盘操作 Gallery 全部控件）前，现有接口存在四处明确缺口：

1. **缺乏虚拟子语义节点能力（`KI-050` 及 `TabView`）**：现有接口以 `LnvNode` 1:1 标识语义节点，导致内部自绘子部件无法作为独立语义子节点暴露——`SplitView` 分隔条无法暴露 `LNV_ROLE_SPLITTER`（`KI-050`），`TabView` 无法暴露逐页签 `LNV_ROLE_TAB` 节点（仅能整体暴露为 `tab_list`），`ListView` 缺乏集合大小（`set_size`）与逻辑位置（`pos_in_set`）；
2. **缺乏增量语义变更事件 SPI**：屏幕阅读器（Narrator / NVDA）不会以 60 Hz 轮询整棵树，依赖焦点变化、值变化、状态变化、结构变化、文本选区变化与实时区域（Live Region）的增量事件推送；
3. **缺乏 Platform / App 与 Windows UIA 桥的挂载及销毁生命周期契约**：需严格遵守 `tools/checks/modules.json` 的单向模块依赖（`Platform -> Core`，`UI -> Render2D/Text/Animation`，`App -> Platform + UI`，**不新增依赖边**），同时明确 `WM_GETOBJECT` 拦截、COM 引用计数、MTA/STA 跨线程封送与窗口销毁时 `UiaDisconnectProvider` 清理规则；
4. **缺乏嵌入式宿主的禁用或接管开关**：嵌入式宿主（不走 `LnvApp`）需要按需完全禁用无障碍（零开销）、通过语义观察者接管并接入宿主自带的无障碍树，或显式挂载 Lunivect 的 Windows UIA 桥到自有 `HWND`。

本 RFC 在不破坏 `RFC-0011` 既有任何类型与函数签名的前提下，以纯增量方式补齐上述四项能力。

---

## 范围

| 部分 | 本 RFC | 说明 |
|---|---|---|
| 统一语义节点标识 `LnvSemanticId`（真实节点 + 控件虚拟子节点） | 完整定义 | 解决 `KI-050`（`SplitView` 分隔条）与 `TabView` 逐页签语义节点 |
| 扩展语义信息 `LnvSemanticInfo`（边界框、集合大小/位置、滚动比例、文本选区、实时区域、`controls`、扩展动作） | 完整定义 | 保持旧 `LnvSemantics` 与旧函数 100% 兼容 |
| `LnvWidgetCallbacks` 末尾可选虚拟语义扩展回调 | 完整定义 | 通过 `LNV_DESC_HAS` 前向兼容，既有自定义控件零改动 |
| 增量语义事件队列与观察者 SPI（`lnv_ui_set_semantic_observer`、`lnv_ui_semantic_announce`） | 完整定义 | 未注册观察者时零追踪、零分配 |
| `Platform` / `App` 的 Windows UIA 桥挂载、COM 线程封送与销毁生命周期契约 | 完整定义 | 不新增 `modules.json` 依赖边；支持 Standalone 自动挂载与 Embedded 禁用/接管 |
| macOS NSAccessibility、Linux AT-SPI、Android AccessibilityNodeInfo | 不在本 RFC | 留 1.x / Phase 7（需求审查 R-15）；本 RFC 语义层 SPI 保持跨平台中性 |

---

## 详细设计

### 一、模块边界与零新增依赖边

严格遵循 `tools/checks/modules.json`（不新增任何边）：
- **`Lunivect::UI`（`include/lunivect/ui.h`）**：定义并实现平台无关的语义节点标识 `LnvSemanticId`、扩展查询/动作 API、控件虚拟子节点 SPI 与增量语义事件观察者；不依赖 Platform，不包含任何 Win32 / COM 头文件。
- **`Lunivect::Platform`（`include/lunivect/platform.h`）**：保持仅依赖 `Lunivect::Core`；仅在 `LnvPlatformWindow` 上新增最小 `WM_GETOBJECT` 挂钩（`lnv_platform_window_set_a11y_get_object`）与 `LNV_PLATFORM_WINDOW_NO_A11Y` 退出标志，不引入任何语义适配结构体。
- **`Lunivect::App`（`include/lunivect/app.h`、`src/app/a11y_win32.cpp`）**：同时依赖 `Platform` 与 `UI`；承载 Windows UIA COM Provider 实现，直接读取 `LnvUi` 语义接口（零重复适配层）。Standalone 窗口启用 UI（`LnvWindowDesc::ui == true`）且未设 `LNV_PLATFORM_WINDOW_NO_A11Y` 时自动挂载；嵌入式宿主可通过 `lnv_a11y_win32_*` 复用同一实现。

---

### 二、`Lunivect::UI` 语义树增补（`include/lunivect/ui.h`）

#### 2.1 统一语义节点标识（真实节点 + 虚拟子节点）

```c
/**
 * Identifies a semantic tree node (RFC-0017 §2.1):
 * - `sub_id == 0`: primary semantic node corresponding directly to UI node `node`.
 * - `sub_id != 0`: widget-owned virtual child under `node` (e.g. SplitView splitter 1..N,
 *   TabView tab header 1..N). Virtual `sub_id`s must be non-zero and stable across frames for
 *   the same logical sub-item.
 * Zero-initialized `{ {0}, 0, 0 }` is always invalid.
 */
typedef struct LnvSemanticId {
    LnvNode node;
    uint32_t sub_id;
    uint32_t reserved; /* must be 0 */
} LnvSemanticId;

LNV_INLINE LnvSemanticId lnv_semantic_id_node(LnvNode node)
{
    LnvSemanticId id;
    id.node = node;
    id.sub_id = 0u;
    id.reserved = 0u;
    return id;
}

LNV_INLINE LnvSemanticId lnv_semantic_id_virtual(LnvNode owner, uint32_t sub_id)
{
    LnvSemanticId id;
    id.node = owner;
    id.sub_id = sub_id;
    id.reserved = 0u;
    return id;
}

LNV_INLINE bool lnv_semantic_id_is_valid(LnvSemanticId id) { return id.node.id != 0u; }

LNV_INLINE bool lnv_semantic_id_equal(LnvSemanticId a, LnvSemanticId b)
{
    return a.node.id == b.node.id && a.sub_id == b.sub_id;
}
```

> **稳定 RuntimeId 映射**：`LnvNode.id` 已内含 32 位槽索引 + 24 位代数 + 8 位类型标签，因此 `(node.id, sub_id)` 天然无碰撞地映射为 Windows UIA `RuntimeId`：`{ UiaAppendRuntimeId, (int)(node.id & 0xFFFFFFFFu), (int)(node.id >> 32), (int)sub_id }`。节点销毁并复用槽位后代数自增，新旧 UIA 元素绝不冲突。

#### 2.2 扩展状态、动作、实时区域与 `LnvSemanticInfo`

在既有 `LNV_SEM_ACTION_*`（`0x01u`–`0x80u`）基础上新增三个动作位：

```c
#define LNV_SEM_ACTION_SELECT   0x100u /* Select a ListItem / Tab / RadioButton (UIA SelectionItem::Select) */
#define LNV_SEM_ACTION_DESELECT 0x200u /* Remove from multi-selection (UIA SelectionItem::RemoveFromSelection) */
#define LNV_SEM_ACTION_SCROLL   0x400u /* Scroll container; arg = Point(h_percent, v_percent) in [0,100] or -1 = no change */

typedef uint32_t LnvLiveRegion;
#define LNV_LIVE_OFF       0u /* default: not a live region */
#define LNV_LIVE_POLITE    1u /* announce when idle (UIA LiveSetting::Polite) */
#define LNV_LIVE_ASSERTIVE 2u /* interrupt current speech (UIA LiveSetting::Assertive) */

typedef uint32_t LnvSemanticFlags;
#define LNV_SEM_FLAG_IS_MODAL     0x01u /* Modal dialog (UIA WindowPattern::IsModal) */
#define LNV_SEM_FLAG_IS_PASSWORD  0x02u /* Masked password input (UIA IsPasswordPropertyId) */
#define LNV_SEM_FLAG_MULTISELECT  0x04u /* Container allows multiple selected items (UIA Selection::CanSelectMultiple) */
#define LNV_SEM_FLAG_HORIZONTAL   0x08u /* Horizontal orientation (Slider / SplitView / ScrollView / TabList) */
#define LNV_SEM_FLAG_VERTICAL     0x10u /* Vertical orientation */

typedef struct LnvSemanticInfo {
    uint32_t size;              /* caller sets = sizeof(LnvSemanticInfo) before calling */
    LnvSemantics base;          /* existing RFC-0011 fields (role, name, description, value_text, value/min/max, states, actions, labelled_by) */
    LnvRect bounds_dip;         /* bounding rectangle in window DIP coordinates (0-sized if unarranged) */
    float step;                 /* range increment/decrement step (NaN = none) */
    uint32_t set_size;          /* total logical collection count (0 = not in a set; e.g. ListView model count, Tab count) */
    uint32_t pos_in_set;        /* 1-based logical position in set (0 = unknown) */
    LnvLiveRegion live_region;  /* LNV_LIVE_* */
    LnvSemanticId controls;     /* target controlled by this element ({0} = none; e.g. Tab -> TabPanel) */
    LnvSemanticFlags flags;     /* LNV_SEM_FLAG_* */

    /* Scroll state (ScrollView / ListView): -1.0f = not scrollable on that axis, else [0.0, 100.0] */
    float scroll_h_percent;
    float scroll_v_percent;
    float scroll_h_view_percent;/* visible viewport size as percentage [0.0, 100.0] */
    float scroll_v_view_percent;

    /* Text selection / caret state (TextField): UTF-8 byte offsets into `base.value_text` */
    uint32_t text_sel_start;
    uint32_t text_sel_end;
    bool has_text_selection;
} LnvSemanticInfo;

LNV_INLINE LnvSemanticInfo lnv_semantic_info_init(void)
{
    LnvSemanticInfo info;
    memset(&info, 0, sizeof(info));
    info.size = (uint32_t)sizeof(LnvSemanticInfo);
    return info;
}
```

#### 2.3 扩展查询与动作函数（`LnvUi`）

既有 `lnv_ui_semantics`、`lnv_ui_semantic_children`、`lnv_ui_semantic_action` 保持签名与行为不变（等价于 `sub_id == 0` 视图）。新增以下函数：

```c
/** Return the root semantic ID of `ui` (invalid `{0}` if `ui` has no root). @thread owner-thread */
LNV_API LnvSemanticId lnv_ui_semantic_root(const LnvUi *ui);

/**
 * Query full semantic metadata for `id` (real node or virtual child).
 * Caller must set `out_info->size = sizeof(LnvSemanticInfo)`.
 * Borrowed strings inside `out_info->base` remain valid until the next mutation of `ui`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_NOT_FOUND (unknown virtual sub_id),
 *         or LNV_ERR_WRONG_THREAD.
 * @thread owner-thread
 */
LNV_API LnvResult lnv_ui_semantic_info(const LnvUi *ui, LnvSemanticId id, LnvSemanticInfo *out_info);

/**
 * Return the semantic parent of `id` (skipping unnamed LNV_ROLE_GENERIC ancestors; returns `{0}`
 * for root or invalid/stale IDs). For a virtual child `{owner, sub_id}`, returns `{owner, 0}`
 * (or the nearest non-transparent semantic ancestor if `owner` itself is transparent).
 * @thread owner-thread
 */
LNV_API LnvSemanticId lnv_ui_semantic_parent(const LnvUi *ui, LnvSemanticId id);

/**
 * Enumerate semantic children of `id` (both real non-transparent child nodes with `sub_id == 0`
 * and widget-declared virtual children with `sub_id != 0` in deterministic navigation order).
 * Passing `out == NULL` or `max == 0` returns the total child count without writing.
 * Virtual children have no children of their own unless explicitly exposed (Phase 4: always 0).
 * @return Total semantic child count (may exceed `max`; 0 on error or invalid ID).
 * @thread owner-thread
 */
LNV_API uint32_t lnv_ui_semantic_children_ex(const LnvUi *ui, LnvSemanticId id,
                                             LnvSemanticId *out, uint32_t max);

/**
 * Return the currently focused semantic node (including virtual sub-focus such as a focused
 * TabView tab header or SplitView splitter), or `{0}` if nothing is focused.
 * @thread owner-thread
 */
LNV_API LnvSemanticId lnv_ui_semantic_focused(const LnvUi *ui);

/**
 * Hit-test the semantic tree at window DIP coordinates `point_dip` (top-most open popup first,
 * then root tree; resolves virtual children and walks up past unnamed GENERIC containers).
 * Required by Windows UIA IRawElementProviderFragmentRoot::ElementProviderFromPoint.
 * @return Hit semantic ID, or `{0}` if outside window/root.
 * @thread owner-thread
 */
LNV_API LnvSemanticId lnv_ui_semantic_hit_test(const LnvUi *ui, LnvVec2 point_dip);

/**
 * Invoke a single semantic action bit (`LNV_SEM_ACTION_*`) on `id` (real node or virtual child).
 * Disabled or hidden targets return LNV_ERR_PRECONDITION; unsupported action bits return LNV_ERR_UNSUPPORTED.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_NOT_FOUND,
 *         LNV_ERR_PRECONDITION, LNV_ERR_UNSUPPORTED, or LNV_ERR_WRONG_THREAD.
 * @thread owner-thread
 */
LNV_API LnvResult lnv_ui_semantic_action_ex(LnvUi *ui, LnvSemanticId id, uint32_t action, const LnvValue *arg);
```

#### 2.4 控件虚拟语义 SPI 扩展（`LnvWidgetCallbacks`）

在 `LnvWidgetCallbacks` 结构体末尾追加 5 个可选回调（UI 注册器用 `LNV_DESC_HAS(cb, LnvWidgetCallbacks, ...)` 判定，完全兼容现有自定义控件）：

```c
/* Appended to LnvWidgetCallbacks (RFC-0017 §2.4, optional; checked via LNV_DESC_HAS): */
uint32_t (*semantic_virtual_children)(const LnvWidgetSelf *self, uint32_t *out_sub_ids, uint32_t max);
LnvResult (*semantic_info)(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info);
LnvResult (*semantic_action)(const LnvWidgetSelf *self, uint32_t sub_id, uint32_t action, const LnvValue *arg);
uint32_t (*semantic_focused_sub_id)(const LnvWidgetSelf *self);
uint32_t (*semantic_hit_test_sub_id)(const LnvWidgetSelf *self, LnvVec2 local_point);
```

- **子节点混排顺序**：当某容器同时存在虚拟子节点与真实子节点时，默认顺序为“先虚拟子节点、再真实子节点”（如 `TabView` 先列全部 `LNV_ROLE_TAB` 页签头，再列当前活跃 `LNV_ROLE_TAB_PANEL` 面板；`SplitView` 按需要也可直接在 `semantic_virtual_children` 暴露 `1..N-1` 分隔条，紧跟窗格或按窗格/分隔条顺序——具体顺序在 §2.5 中明确）。

#### 2.5 内置控件语义补齐（解决 `KI-050` 与 Phase 3 遗留项）

| 控件 | 虚拟子节点与语义增强 | 对应 UIA 映射 |
|---|---|---|
| **`SplitView`（解决 `KI-050`）** | 暴露 `N - 1` 个虚拟子节点（`sub_id = 1..N-1`），角色 `LNV_ROLE_SPLITTER`，名称默认 `"Splitter"`（或 `"Splitter 1"` 等，可由 `accessibleName` 覆盖）；`bounds_dip` 为分隔条实际热区矩形；`value` / `min_value` / `max_value` / `step` 对应前窗格尺寸（DIP）与键盘步进；支持 `FOCUS` / `INCREMENT` / `DECREMENT` / `SET_VALUE`；置 `LNV_SEM_FLAG_HORIZONTAL` 或 `VERTICAL`。容器子节点顺序：先各可见窗格，再各分隔条（或与窗格交替——固定按“各窗格后接分隔条”使 `semantic_children_ex` 无需额外重排回调） | `UIA_ThumbControlTypeId` + `IRangeValueProvider` |
| **`TabView`** | 容器保持 `LNV_ROLE_TAB_LIST`（并置 `HORIZONTAL`/`VERTICAL`）；为每个页签暴露虚拟子节点 `sub_id = 1..tab_count`，角色 `LNV_ROLE_TAB`，名称取页签标题（`TabView.title`），`bounds_dip` 为页签头矩形，`set_size = tab_count`、`pos_in_set = i + 1`，当前激活页签置 `LNV_SEM_STATE_SELECTED`，`controls` 指向对应页面节点，支持 `SELECT` / `CLICK` / `FOCUS`；活跃页面节点暴露为 `LNV_ROLE_TAB_PANEL`。子顺序：先全部 `TAB`，再当前 `TAB_PANEL` | `UIA_TabControlTypeId`（`ISelectionProvider`）+ 子 `UIA_TabItemControlTypeId`（`ISelectionItemProvider`）+ `UIA_PaneControlTypeId` |
| **`ListView`** | 容器为 `LNV_ROLE_LIST`（多选时置 `LNV_SEM_FLAG_MULTISELECT`，填 `scroll_v_percent` / `scroll_v_view_percent` 与 `LNV_SEM_ACTION_SCROLL`）；每个已实例化可见行保持 `LNV_ROLE_LIST_ITEM`，新增填充 `set_size = model->count()`、`pos_in_set = row_index + 1`、`LNV_SEM_STATE_SELECTED`、支持 `SELECT` / `DESELECT` / `SCROLL_INTO_VIEW`（**仍只暴露已实例化行，不实例化百万虚拟行**） | `UIA_ListControlTypeId`（`ISelectionProvider` + `IScrollProvider`）+ 子 `UIA_ListItemControlTypeId`（`ISelectionItemProvider` + `SizeOfSet`/`PositionInSet`） |
| **`ScrollView`** | 填充 `scroll_h_percent` / `scroll_v_percent` / `scroll_h_view_percent` / `scroll_v_view_percent`，支持 `LNV_SEM_ACTION_SCROLL` | `UIA_PaneControlTypeId` + `IScrollProvider` |
| **`TextField`** | 填充 `text_sel_start` / `text_sel_end`（UTF-8 字节偏移）与 `has_text_selection`；密码模式置 `LNV_SEM_FLAG_IS_PASSWORD` | `UIA_EditControlTypeId` + `IValueProvider` + `ITextProvider`（全文/选区 + `Character`/`Word`/`Document` 文本单位，复用 `Text` 字素簇与 UAX #29 词边界） |
| **`Dialog`** | 模态打开时置 `LNV_SEM_FLAG_IS_MODAL` | `UIA_WindowControlTypeId`（`IsModal`） |
| **`Control` 公共属性** | 元数据新增 `accessibleLiveRegion`（`Enum`: `off` / `polite` / `assertive`，默认 `off`，`affects: ["semantics"]`，随 `T4-A11Y-01` 经 `metagen.py` 重生成，只追加 `ids.json`） | `UIA_LiveSettingPropertyId` |

---

### 三、增量语义变更事件与观察者 SPI

#### 3.1 事件类型与结构

```c
typedef uint32_t LnvSemanticEventKind;
#define LNV_SEM_EVENT_FOCUS_CHANGED     1u /* Keyboard/semantic focus moved to `id` (`{0}` = blur) */
#define LNV_SEM_EVENT_VALUE_CHANGED     2u /* Numeric value / value_text changed on `id` */
#define LNV_SEM_EVENT_STATE_CHANGED     3u /* Checked / expanded / selected / disabled / invalid / hidden changed */
#define LNV_SEM_EVENT_NAME_CHANGED      4u /* Accessible name or description changed */
#define LNV_SEM_EVENT_STRUCTURE_CHANGED 5u /* Semantic children added/removed/reordered under `id` */
#define LNV_SEM_EVENT_TEXT_SEL_CHANGED  6u /* TextField caret or selection range changed */
#define LNV_SEM_EVENT_LIVE_REGION       7u /* Live region content changed or explicit announcement */
#define LNV_SEM_EVENT_NODE_DESTROYED    8u /* Semantic node destroyed/detached (bridge must disconnect provider) */

#define LNV_UI_MAX_SEMANTIC_EVENTS      4096u
#define LNV_UI_MAX_ANNOUNCE_BYTES       1024u

typedef struct LnvSemanticEvent {
    LnvSemanticEventKind kind;
    LnvSemanticId id;           /* affected semantic node */
    LnvSemanticId parent_id;    /* parent for STRUCTURE_CHANGED / NODE_DESTROYED ({0} if unknown) */
    uint32_t old_states;        /* valid for STATE_CHANGED */
    uint32_t new_states;        /* valid for STATE_CHANGED */
    LnvLiveRegion live_region;  /* valid for LIVE_REGION */
    const char *announcement;   /* valid for LIVE_REGION; borrowed for the duration of callback */
} LnvSemanticEvent;

typedef void (*LnvSemanticObserverFn)(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user);
```

#### 3.2 注册、主动播报与合并规则

```c
/**
 * Register or clear the semantic change observer for `ui` (RFC-0017 §3).
 * Passing `fn == NULL` disables delta tracking (zero allocation and zero tracking overhead).
 * Replacing an existing observer overwrites it; at most one observer (the active platform or host
 * accessibility bridge) is attached per `LnvUi`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `user` until cleared or `lnv_ui_destroy`.
 * @thread owner-thread
 */
LNV_API LnvResult lnv_ui_set_semantic_observer(LnvUi *ui, LnvSemanticObserverFn fn, void *user);

/**
 * Queue a transient live-region announcement (e.g. validation error, toast, status update).
 * Copies `utf8_text` (must be valid UTF-8, <= LNV_UI_MAX_ANNOUNCE_BYTES). No-op if no semantic
 * observer is registered or `politeness == LNV_LIVE_OFF`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @thread owner-thread
 */
LNV_API LnvResult lnv_ui_semantic_announce(LnvUi *ui, LnvSemanticId source,
                                           LnvLiveRegion politeness, const char *utf8_text);
```

- **投递时机与合并**：
  - 全部增量事件在 `lnv_ui_update` 末尾（布局、样式、属性与焦点状态均已收敛后）于属主线程一次性批量派发给 `LnvSemanticObserverFn`；
  - 帧内同一 `(kind, id)` 重复事件合并为一条（保留最新 `new_states` / `announcement`）；
  - 若帧内队列达到上限 `LNV_UI_MAX_SEMANTIC_EVENTS`（4 096 条，例如批量重建 2 万节点树），队列折叠为一条根节点 `LNV_SEM_EVENT_STRUCTURE_CHANGED`（并保留本帧最新 `FOCUS_CHANGED` 与全部 `NODE_DESTROYED` 断开通知），绝不因事件风暴触发 OOM；
  - **零稳态分配**：观察者注册后在 `LnvUi` 内复用固定上限暂存数组；稳态无语义事件或重复焦点/值更新复用已有缓冲（0 堆分配），未注册观察者时完全跳过追踪。
  - **销毁顺序**：`lnv_ui_destroy` 调用前，桥接层须先解绑自身并清除观察者；若 `lnv_ui_destroy` 时仍有观察者，先将 `observer` 置空再释放节点，不在半销毁态回调。

---

### 四、Platform / App 挂载、Windows UIA COM 线程契约与窗口销毁生命周期

#### 4.1 Platform 窗口 `WM_GETOBJECT` 挂钩与禁用标志（`include/lunivect/platform.h`）

在 `LnvPlatformWindowFlags` 新增退出开关：

```c
/** Disable automatic OS accessibility bridge attachment for this window (RFC-0017 §4). @stability experimental */
#define LNV_PLATFORM_WINDOW_NO_A11Y 0x20u
```

为避免 `Platform` 依赖 `UI`，提供最小原生消息挂钩（仅 Windows `HWND` 后端生效，Linux/macOS/Host 后端返回 `LNV_ERR_UNSUPPORTED`）：

```c
/**
 * Platform-native accessibility object query callback (Windows: invoked on WM_GETOBJECT when
 * `(LONG)lparam == (LONG)UiaRootObjectId`). Must run fast on the platform thread.
 * Return the platform LRESULT (e.g. return value of UiaReturnRawElementProvider), or 0 to fall
 * through to the default window procedure.
 * @thread platform thread
 */
typedef intptr_t (*LnvPlatformA11yGetObjectFn)(void *user, uint32_t window_id,
                                             uintptr_t wparam, intptr_t lparam);

/**
 * Install or clear the WM_GETOBJECT accessibility provider callback on `window` (RFC-0017 §4.1).
 * On Windows, installs/reuses the existing HWND subclass used for live-resize and custom chrome.
 * @param fn NULL clears the callback.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, or LNV_ERR_UNSUPPORTED.
 * @ownership Borrows `user` until cleared or `lnv_platform_window_destroy`.
 * @thread platform thread
 */
LNV_API LnvResult lnv_platform_window_set_a11y_get_object(LnvPlatformWindow *window,
                                                          LnvPlatformA11yGetObjectFn fn, void *user);
```

> **模块放置定案（OQ-1 方案 A）**：Windows UIA COM Provider 实现归属 **`src/app/a11y_win32.cpp`**（`App` 本身已依赖 `Platform` + `UI`，不新增 `modules.json` 依赖边、无需重复语义适配结构）；`Platform` 仅提供上述 `WM_GETOBJECT` 挂钩。另在 `include/lunivect/app.h` 新增只读状态查询：
>
> ```c
> /**
>  * Return whether the OS accessibility bridge (Windows UIA) is currently active on `window`.
>  * Returns false on platforms without a bridge, when LNV_PLATFORM_WINDOW_NO_A11Y is set, when
>  * UIAutomationCore.dll is unavailable, or when the UI thread was already initialized as MTA
>  * (RPC_E_CHANGED_MODE).
>  * @thread app thread
>  */
> LNV_API bool lnv_window_a11y_active(const LnvWindow *window);
> ```

#### 4.2 Windows UIA COM 套间、线程模型、坐标换算与销毁契约（强制红线）

1. **UI 线程 COM 套间要求（STA）与 `RFC-0013` §3.5 兼容性**：
   - `ProviderOptions_UseComThreading` 只有在 Provider 所在线程初始化为 **STA** 且运行消息循环时，UIA Core 才会把跨线程/跨进程客户端调用封送回该线程；
   - `LnvApp` 在 UI 线程启动时（Windows 平台）调用 `OleInitialize(NULL)`（或 `CoInitializeEx(NULL, COINIT_APARTMENTTHREADED)`），成功（`S_OK` / `S_FALSE`）时于 `lnv_app_destroy` 配对调用 `OleUninitialize` / `CoUninitialize`；
   - 若返回 `RPC_E_CHANGED_MODE`（说明宿主已将该线程初始化为 MTA）：**不强制覆盖套间、不调用 `CoUninitialize`**，Windows UIA 桥保持关闭，记录一条 `WARNING` 日志，且 `lnv_window_a11y_active(window)` 如实返回 `false`；
   - **与 `RFC-0013` §3.5（Media MF COM 规则）的兼容性**：`RFC-0013` §3.5 规定 Media 在每个 MF 入口调用 `CoInitializeEx(NULL, COINIT_MULTITHREADED)`，遇到 `RPC_E_CHANGED_MODE` 时显式容忍且不调用 `CoUninitialize`。当 UI 线程初始化为 STA 时，UI 线程上任何 Media MF 调用自然走该容忍路径，两者完全兼容、互不冲突；
   - **嵌入式宿主前提**：嵌入式宿主调用 `lnv_a11y_win32_create` 时，其 `HWND` 所在 UI 线程**必须已是 STA**；若探测到 `RPC_E_CHANGED_MODE`，`lnv_a11y_win32_create` 记录警告并返回 `LNV_ERR_PRECONDITION`。
2. **动态加载 `UIAutomationCore.dll`**：
   - 运行时以 `LoadLibraryW(L"UIAutomationCore.dll")` + `GetProcAddress` 加载 `UiaReturnRawElementProvider`、`UiaHostProviderFromHwnd`、`UiaRaiseAutomationEvent`、`UiaRaiseAutomationPropertyChangedEvent`、`UiaRaiseStructureChangedEvent`、`UiaRaiseNotificationEvent`、`UiaDisconnectProvider`、`UiaClientsAreListening`。缺失时优雅降级（桥保持关闭、`lnv_window_a11y_active` 返回 `false`、不崩溃）。
3. **惰性激活（零无屏读开销）**：
   - 正常运行时，仅在 `UiaClientsAreListening()` 返回 `TRUE`、或窗口已收到过 `WM_GETOBJECT(UiaRootObjectId)`、或测试显式开启强制激活模式时，才创建子 Provider 与推送 UIA 事件。
4. **禁止持有裸 `LnvUi *` 与严格单线程执行（OQ-2 方案 B）**：
   - 窗口无障碍桥持有共享引用计数控制块 `A11yBridgeCore`（堆分配、原子引用计数 + 锁保护 `ui` 指针与存活状态）；
   - 所有 UIA Provider COM 对象（根 `FragmentRoot` 与子元素 `Fragment`）**仅持有 `A11yBridgeCore` 引用和 `LnvSemanticId`**，绝不直接缓存裸 `LnvUi *` 或 `LnvUiNode_ *`；
   - `IRawElementProviderSimple::get_ProviderOptions` 返回 `ProviderOptions_ServerSideProvider | ProviderOptions_UseComThreading`，使 UIA Core 自动将经由 UIA Core 的跨进程及进程内 `IUIAutomation` 调用封送至拥有 `HWND` 的 UI STA 线程；
   - **不在 Provider 内做 `SendMessageTimeoutW` 同步封送**（避免 UI 线程反过来等待调用方时死锁）：每个 COM 方法入口均校验 `core->ui != NULL` 且 `GetCurrentThreadId() == core->owner_thread_id`；若绕过 UIA Core 从非属主线程直接调用 Provider COM 方法，一律立即返回 **`UIA_E_ELEMENTNOTAVAILABLE`**，绝不在非属主线程触碰 `LnvUi`。
5. **窗口 DIP ↔ 屏幕物理像素坐标换算（由桥负责）**：
   - `LnvUi` 的 `LnvSemanticInfo::bounds_dip` 与 `lnv_ui_semantic_hit_test` 一律使用**窗口客户区 DIP 坐标**；
   - Windows UIA 的 `IRawElementProviderFragment::get_BoundingRectangle` 与 `IRawElementProviderFragmentRoot::ElementProviderFromPoint` 一律使用**屏幕物理像素坐标**；
   - 双向换算由 `src/app/a11y_win32.cpp` 负责：每次查询时结合 `ClientToScreen(hwnd, &origin)` 与当前窗口缩放因子 `s`（Standalone 取 `lnv_platform_window_content_scale(pw)`，Embedded 取 `GetDpiForWindow(hwnd) / 96.0f`，回退 `1.0f`）实时计算：
     - DIP → 屏幕物理像素：`left = origin.x + bounds.x * s`、`top = origin.y + bounds.y * s`、`width = bounds.w * s`、`height = bounds.h * s`；
     - 屏幕物理像素 → DIP：`x_dip = (px - origin.x) / s`、`y_dip = (py - origin.y) / s`；
   - 窗口移动、跨显示器或收到 DPI 变更（`LNV_EVENT_WINDOW_SCALE_CHANGED` / `WM_DPICHANGED`）后实时生效，不缓存过期屏幕坐标。
6. **严格窗口销毁清理（防 UAF 与 COM 泄漏）**：
   - 窗口销毁顺序（`lnv_window_destroy` / 嵌入式 `lnv_a11y_win32_destroy`）：
     1. 清除 `lnv_ui_set_semantic_observer(ui, NULL, NULL)`；
     2. 清除 `lnv_platform_window_set_a11y_get_object(pw, NULL, NULL)`；
     3. 持锁将 `core->ui = NULL`、`core->detached = true`；
     4. 遍历桥维护的**本窗口存活 Provider 侵入式链表**，对每个存活 Provider 逐一调用 `UiaDisconnectProvider(provider)`（**严禁调用 `UiaDisconnectAllProviders()`**，以免破坏嵌入式宿主自身的 UIA Provider）；
     5. 释放桥持有的根 Provider 引用与 `core` 引用；
     6. 之后才销毁 `LnvUi` 与 `LnvPlatformWindow`（`DestroyWindow`）。
   - 若外部屏幕阅读器在 `lnv_window_destroy` 后仍短暂持有某个 COM 接口指针，后续调用立即返回 `UIA_E_ELEMENTNOTAVAILABLE`，直到客户端 `Release()` 使 COM 引用计数归零并安全释放内存（ASan 下 0 UAF、0 泄漏）。
7. **动态节点销毁清理**：
   - 收到 `LNV_SEM_EVENT_NODE_DESTROYED` 时，桥从哈希表摘除对应 `(node.id, sub_id)` 的缓存 Provider，标记其 `disconnected = true`，对其调用 `UiaDisconnectProvider`，释放桥侧引用。

#### 4.3 Windows UIA 角色与 Control Pattern 映射表

| `LnvSemanticRole` | UIA `ControlTypeId` | 实现的 UIA Control Patterns |
|---|---|---|
| `WINDOW` | `UIA_WindowControlTypeId` | `IRawElementProviderFragmentRoot` |
| `DIALOG` | `UIA_WindowControlTypeId`（`IsModal`） | `IWindowProvider`（最小只读/关闭） |
| `GROUP` / `GENERIC`（具名） | `UIA_GroupControlTypeId` | — |
| `TEXT` | `UIA_TextControlTypeId` | — |
| `IMAGE` / `CANVAS` | `UIA_ImageControlTypeId` | — |
| `BUTTON` | `UIA_ButtonControlTypeId` | `IInvokeProvider` |
| `LINK` | `UIA_HyperlinkControlTypeId` | `IInvokeProvider` |
| `CHECKBOX` / `SWITCH` | `UIA_CheckBoxControlTypeId` | `IToggleProvider`（`ToggleState_Off`/`On`/`Indeterminate`） |
| `RADIO` | `UIA_RadioButtonControlTypeId` | `ISelectionItemProvider` |
| `SLIDER` | `UIA_SliderControlTypeId` | `IRangeValueProvider` + `IValueProvider` |
| `PROGRESS` | `UIA_ProgressBarControlTypeId` | `IRangeValueProvider`（`IsReadOnly = TRUE`） |
| `TEXT_FIELD` | `UIA_EditControlTypeId` | `IValueProvider` + `ITextProvider` / `ITextRangeProvider`（全文、选区/光标及 `Character` / `Word` / `Document` 三种文本单位的 `ExpandToEnclosingUnit`/`Move`/`MoveEndpointByUnit`，复用 `Text` 字素簇与 UAX #29 词边界；`Line`/`Paragraph` 与逐字符 `GetBoundingRectangles` 留 Phase 5 并在 `feature-matrix.md` 登记） |
| `SCROLL_VIEW` | `UIA_PaneControlTypeId` | `IScrollProvider` |
| `LIST` | `UIA_ListControlTypeId` | `ISelectionProvider` + `IScrollProvider` |
| `LIST_ITEM` | `UIA_ListItemControlTypeId` | `ISelectionItemProvider` + `IScrollItemProvider` |
| `SPLITTER` | `UIA_ThumbControlTypeId` | `IRangeValueProvider` |
| `MENU` | `UIA_MenuControlTypeId` | — |
| `MENU_ITEM` | `UIA_MenuItemControlTypeId` | `IInvokeProvider`；有子菜单时加 `IExpandCollapseProvider` |
| `SEPARATOR` | `UIA_SeparatorControlTypeId` | — |
| `TAB_LIST` | `UIA_TabControlTypeId` | `ISelectionProvider` |
| `TAB` | `UIA_TabItemControlTypeId` | `ISelectionItemProvider` |
| `TAB_PANEL` | `UIA_PaneControlTypeId` | — |
| `TOOLTIP` | `UIA_ToolTipControlTypeId` | — |

---

### 五、嵌入式宿主禁用或接管无障碍桥的开关

嵌入式宿主（`docs/architecture/05-context-and-embedding.md`，不使用 `LnvApp`）拥有完全控制权：

1. **完全禁用（默认）**：`LnvUi` 本身不自动创建任何 OS 无障碍桥；不调用 `lnv_ui_set_semantic_observer` 即零开销。Standalone 窗口亦可在 `LnvWindowDesc::flags` 传入 `LNV_PLATFORM_WINDOW_NO_A11Y` 显式关闭。
2. **宿主接管（接入宿主自有无障碍框架）**：调用 `lnv_ui_set_semantic_observer(ui, host_cb, host_user)` 订阅增量事件，并调用 `lnv_ui_semantic_root/info/parent/children_ex/focused/hit_test/action_ex` 将语义树桥接到宿主自身系统（如 Qt/Win32/游戏引擎无障碍系统）。
3. **嵌入式复用 Lunivect 内置 Windows UIA 桥（`include/lunivect/app.h`，`src/app/a11y_win32.cpp`）**：嵌入式宿主无需重实现 UIA COM 即可把 `LnvUi` 接入自有 `HWND`（**前提：宿主 `HWND` 线程必须初始化为 STA**，若为 MTA 则 `lnv_a11y_win32_create` 记警告并返回 `LNV_ERR_PRECONDITION`）：
   ```c
   /* Optional embedded Win32 UIA helper (Windows only; provided by Lunivect::App / Lunivect::Lunivect). */
   typedef struct LnvA11yWin32Bridge LnvA11yWin32Bridge;
   /** Attach Win32 UIA bridge to `ui` + host `hwnd`. Caller thread must be STA (`ui` owner thread). */
   LNV_API LnvResult lnv_a11y_win32_create(LnvUi *ui, void *hwnd, LnvA11yWin32Bridge **out_bridge);
   /** Forward WM_GETOBJECT (returns LRESULT from UiaReturnRawElementProvider, or 0 to fall through). */
   LNV_API intptr_t  lnv_a11y_win32_handle_get_object(LnvA11yWin32Bridge *bridge, uintptr_t wparam, intptr_t lparam);
   /** Detach observer, disconnect all live providers for this window, and destroy `bridge`. Accepts NULL. */
   LNV_API void      lnv_a11y_win32_destroy(LnvA11yWin32Bridge *bridge);
   ```

---

## 兼容性

- **100% 向后兼容 `RFC-0011` 与 `RFC-0014`**：
  - 既有 `LnvSemantics`、`lnv_ui_semantics`、`lnv_ui_semantic_children`、`lnv_ui_semantic_action` 签名与行为不变；
  - `LnvWidgetCallbacks` 仅在末尾追加可选函数指针并通过 `LNV_DESC_HAS` 判定；
  - `LnvSemanticInfo` 带 `size` 字段支持后续字段扩展；
  - `Control.json` 新增 `accessibleLiveRegion` 属性并在 `metadata/ids.json` 末尾只追加 ID，经 `metagen.py` 重生成并校验。
- **不新增 `modules.json` 依赖边**；新增公共符号接入 `shared.exports`。

---

## 备选方案

| 方案 | 为何未选 |
|---|---|
| 为 `SplitView` 分隔条和 `TabView` 页签头创建真实 `LnvNode` | 破坏 Phase 3 既有布局/树结构与子节点计数语义（`lnv_node_child_count(tab_view)` 等于页数、`split_view` 子节点等于窗格数），且增加节点内存开销；`LnvSemanticId { LnvNode, sub_id }` 保持 UI 树与语义树职责清晰分离 |
| 复用第三方跨平台无障碍库（如 AccessKit C 绑定） | AccessKit 依赖 Rust 工具链构建，违反 Lunivect 纯 C17/C++17 零 Rust 依赖与极简构建原则（ADR-0001/0002） |
| 窗口销毁时调用 `UiaDisconnectAllProviders()` | 会误断开嵌入式宿主进程内其他非 Lunivect 窗口的 UIA Provider；按本窗口存活 Provider 侵入式链表逐一 `UiaDisconnectProvider` 才安全 |
| 在 `LnvUi` 中直接写死 Windows UIA 代码 | 违反模块分层（`UI` 保持 OS 无关、可在无头/Linux/macOS/Android 独立测试） |

---

## 测试计划（供 `T4-A11Y-01` 实施）

1. **平台无关语义树单测（四平台 CI 全跑）**：
   - `SplitView`（`KI-050` 回归）：验证 `lnv_ui_semantic_children_ex` 暴露 `LNV_ROLE_SPLITTER` 虚拟子节点，校验 `bounds_dip`/范围/步进及 `INCREMENT`/`DECREMENT`/`SET_VALUE` 动作真实调整窗格尺寸；
   - `TabView`：验证逐页签 `LNV_ROLE_TAB` 虚拟子节点（`set_size`/`pos_in_set`/`SELECTED`/`controls`）与 `SELECT`/`CLICK` 切换页签；
   - `ListView`：验证已实例化行 `set_size`/`pos_in_set`/`SELECT`/`DESELECT` 与容器滚动百分比/`SCROLL` 动作（不实例化未见行）；
   - `TextField` 选区偏移、密码标志、`Dialog` 模态标志、`accessibleLiveRegion` 与 `lnv_ui_semantic_announce`；
   - 增量事件合并与 4 096 上限折叠（含未注册观察者零分配与稳态零分配验证）。
2. **Windows UIA 桥 PR 1 可行性验证与 150% DPI 坐标测试（对齐 `phase4-taskbook.md` §4）**：
   - PR 1 仅交付最小 UIA Provider 与一条 `IUIAutomation` 客户端测试，实测 GitHub Windows CI runner 是否允许 `IUIAutomation` 客户端遍历真实窗口；
   - 若 CI runner 支持：后续 PR 用 `IUIAutomation` 遍历 Gallery 全部控件（Name / ControlType / BoundingRectangle / State / Invoke / Toggle / Value / RangeValue / Selection / Scroll / ExpandCollapse / Text 含 `Character`/`Word`/`Document` 单位移动）；
   - 若 CI runner 受限于无交互桌面：切换为**进程内直接调用 Provider COM 接口**完成全控件自动化测试，并在 `KNOWN_ISSUES.md` 登记 runner 限制；
   - **150% 缩放坐标换算用例**：在 `scale = 1.5f` 下验证 `bounds_dip` → UIA `get_BoundingRectangle`（屏幕物理像素）→ `ElementProviderFromPoint`（屏幕物理像素回转 DIP 命中）的往返一致性，以及窗口原点移动/DPI 变更后的实时更新。
3. **COM 套间、生命周期、跨线程与 ASan 压力测试（Windows CI）**：
   - 窗口打开/关闭 100 次 + 动态增删控件 + 模拟客户端在窗口销毁后延迟 `Release()` 并调用已断开 Provider（断言返回 `UIA_E_ELEMENTNOTAVAILABLE`、零 UAF、COM 引用计数归零、ASan 零泄漏）；
   - STA 线程验证 `lnv_window_a11y_active == true` 且同线程 Media MF 调用（`RFC-0013` §3.5）兼容不报错；另建 MTA 线程验证 `RPC_E_CHANGED_MODE` 时 UIA 桥保持关闭、`lnv_window_a11y_active == false`；
   - 从 MTA 工作线程经 `IUIAutomation`（由 UIA Core `UseComThreading` 封送）并发查询 Provider；另验证绕过 UIA Core 从非属主线程直接调用 Provider COM 接口立即返回 `UIA_E_ELEMENTNOTAVAILABLE`（零跨线程触碰 `LnvUi`）。
4. **人工验收（`manual`，留待负责人）**：
   - Windows 讲述人（Narrator）与 NVDA 完整遍历并键盘操作 `apps/gallery/` 全部控件（Phase 4 DoD）。

---

## 审查修订记录（2026-12-10，按 Claude PR #128 定案修订，待复审转 Accepted）

1. **OQ-1（方案 A）**：Windows UIA COM Provider 归属 `src/app/a11y_win32.cpp`，`Platform` 仅增 `WM_GETOBJECT` 挂钩，嵌入式宿主经 `lnv_a11y_win32_*` 复用；同步更新 `docs/tasks/phase4-taskbook.md` `T4-A11Y-01` 范围。
2. **OQ-2（方案 B）**：全部 Provider COM 调用必须在 UI 属主线程执行，禁用 `SendMessageTimeoutW` 封送；绕过 UIA Core 的直接跨线程调用立即返回 `UIA_E_ELEMENTNOTAVAILABLE`。
3. **OQ-3（方案 A 扩展）**：Phase 4 `ITextProvider` / `ITextRangeProvider` 覆盖全文、选区/光标及 `TextUnit_Character` / `Word` / `Document` 三种文本单位的 `ExpandToEnclosingUnit`/`Move`/`MoveEndpointByUnit`（复用 `Text` 字素簇与 UAX #29 词边界）；`Line`/`Paragraph` 与逐字符 `GetBoundingRectangles` 留 Phase 5 并登记 `feature-matrix.md`。
4. **规范缺口补齐**：补齐 UI 线程 STA 套间要求（`OleInitialize`、`RPC_E_CHANGED_MODE` 时关闭桥并经 `lnv_window_a11y_active` 如实上报、与 `RFC-0013` §3.5 Media MTA 容忍路径兼容说明）与桥侧窗口 DIP ↔ 屏幕物理像素坐标换算（含 150% 缩放往返测试）。
