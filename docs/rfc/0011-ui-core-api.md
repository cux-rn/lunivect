# RFC-0011: UI 核心 API、控件元数据格式，以及 App 承载 UI

- 状态：Accepted（2026-12-08）
- 作者：Claude
- 审查者：负责人授权 Claude 决定技术方向（DECISIONS.md 2026-12-04）；非作者的技术复核由实现者 Neon 在 T2-META-01、T2-UI-01、T2-APP-02 中完成，发现问题走修订
- 关联任务 / ADR：T2-RFC-03；T2-META-01、T2-UI-01、T2-UI-02、T2-APP-02、T2-PLAT-03（本 RFC 新增）；UI 设计 `docs/ui/01-ui-object-model.md`；05-context §3–4；08-threading；09-frame-scheduling；ADR-0004 决策 6；RFC-0002（Platform）、RFC-0003（App）、RFC-0007（Render2D）、RFC-0008（Text）、RFC-0010（Animation）

## 动机

UI 设计文档（下称"UI 文档"）定了对象模型、属性系统、布局、事件、主题、绑定和元数据的方向，但没有 C API。T2-META-01 要生成注册表和属性 ID，T2-UI-01 要实现核心，T2-APP-02 要让 App 承载 UI，它们都需要先定下：

1. `LnvUi`、`LnvNode`、属性 ID、控件类注册、事件路由、主题、数据绑定的公共接口；
2. 控件元数据的 JSON 格式（UI 文档 §8），以及从它生成什么；
3. App 怎样为每个窗口创建 UI、把平台事件和帧节拍交给它；
4. ADR-0004 决策 6 留下的接口：Windows 自定义标题栏由谁声明哪里是标题栏、哪里是按钮。

## 范围

| 部分 | 本 RFC | 以后 |
|---|---|---|
| 节点树、属性、样式与主题、布局（Phase 2 的容器）、事件与焦点、命令与快捷键、手势、数据绑定（C API）、同表面弹出层、语义树数据结构、自定义控件 | 完整定义 | — |
| 嵌入协议（宿主驱动 UI） | 完整定义 | — |
| 控件元数据 JSON 格式与生成物 | 完整定义 | — |
| App 承载 UI；Platform 的打开 URL、自定义标题栏命中测试 | 完整定义 | — |
| 列表数据源 `LnvListSource` 与虚拟化（UI 文档 §9） | 不定义 | Phase 3，随 ListView |
| `.lnvl` 布局加载、按名字注册处理器、绑定表达式 | 不定义 | Phase 3，随 Layout |
| 原生弹出窗口（超出主窗口） | 不定义 | Phase 3 |
| 平台无障碍桥 | 不定义（只定义语义数据） | Phase 4 |
| Inspect 与设计时数据 | 不定义 | Phase 3 |

## 详细设计

所有新声明放在 `include/lunivect/ui.h`（手写）和 `include/lunivect/ui_widgets.h`（由 `tools/metagen` 生成，`ui.h` 包含它）。全部标 `@stability experimental`。

### 一、对象、句柄与线程

```c
typedef struct LnvUi LnvUi;           /* system object: one per window or embedded surface */
typedef struct LnvTheme LnvTheme;     /* immutable; shared between UIs; retain/release */
typedef struct LnvStore LnvStore;     /* standard observable data store (§九) */

typedef struct LnvNode { uint64_t id; } LnvNode;                 /* generational handle; {0} = none */
typedef struct LnvCommand { uint64_t id; } LnvCommand;
typedef struct LnvSubscription { uint64_t id; } LnvSubscription;
#define LNV_HANDLE_TAG_UI_NODE 0x38u
#define LNV_HANDLE_TAG_UI_COMMAND 0x39u
#define LNV_HANDLE_TAG_UI_SUBSCRIPTION 0x3Au

typedef uint32_t LnvWidgetClassId;    /* built-in: LNV_WIDGET_* (generated); custom: >= 0x10000 */
typedef uint32_t LnvPropId;           /* built-in: LNV_PROP_* (generated); custom: >= 0x10000 */
typedef uint32_t LnvUiEventType;      /* built-in: LNV_UI_EVENT_*; widget events (generated); custom: >= 0x10000 */
```

- **句柄标签**：07-memory 把 0x30–0x3F 划给了 UI，但 Render2D 已经用了 0x31、0x32。本 RFC 把这一段拆开：Render2D 用 0x30–0x37，UI 用 0x38–0x3F（07 的表随本 RFC 修订）。
- **节点函数都带 `LnvUi *`**：`lnv_node_set(ui, node, ...)`，而不是 API 约定文档示例里的 `lnv_node_set_text(node, ...)`。原因：
  - 从句柄找回所属的 UI 需要全局表，违反 ADR-0007 决策 1；
  - 显式传 `ui` 后，线程检查和查表都是 O(1)。
- **跨 UI 误用**：每个 UI 的节点表，代数从一个由 `lnv_context_next_id` 派生的值开始。所以把另一个 UI 的句柄传进来时，代数几乎一定对不上，返回 `LNV_ERR_STALE_HANDLE`。Debug 构建另外核对节点的所属 UI。
- **线程**（08-threading）：
  - `LnvUi`、`LnvStore` 及其上的全部函数都是 `[owner-thread]`，即 Context 的属主线程。Debug 检查线程，违规返回 `LNV_ERR_WRONG_THREAD`。
  - 例外：`lnv_ui_post` 是 `[any-thread]`；`LnvTheme` 不可变，它的创建、`retain`、`release` 都是 `[any-thread]`。
- **回调中的重入**：处理器和控件回调里可以调用同一个 UI 的大部分函数，包括销毁触发回调的节点。销毁推迟到当前分发结束才真正执行，但句柄立即失效。禁止在回调里调用的函数，在各自声明里写明（如 `lnv_ui_destroy`、`lnv_ui_update`、`lnv_ui_draw`）。

### 二、创建与帧协议

```c
typedef struct LnvUiHostServices LnvUiHostServices;   /* §十二 */

typedef struct LnvUiDesc {
    uint32_t size;
    LnvRender2D *render2d;            /* borrowed; NULL = headless (no lnv_ui_draw, no images) */
    LnvTextEngine *text;              /* borrowed; same LnvContext; NULL = text widgets measure as empty */
    LnvTheme *theme;                  /* retained; NULL = built-in Default Light, regular density */
    const LnvUiHostServices *host;    /* borrowed; NULL = every service returns LNV_ERR_UNSUPPORTED */
    uint32_t flags;                   /* none yet; must be 0 */
    uint32_t initial_node_capacity;   /* 0 = 256 */
    LnvFontCollection *fonts;         /* retained; collection of `text`; NULL = the engine's system collection
                                         (appended 2026-12-09; check with LNV_DESC_HAS) */
} LnvUiDesc;

LNV_API LnvResult lnv_ui_create(LnvContext *ctx, const LnvUiDesc *desc, LnvUi **out_ui);
LNV_API void lnv_ui_destroy(LnvUi *ui);
/* Replace the default font collection (retained; NULL = system); every text node re-measures (2026-12-09). */
LNV_API LnvResult lnv_ui_set_fonts(LnvUi *ui, LnvFontCollection *fonts);

typedef struct LnvUiFrameInfo {
    uint32_t size;
    int64_t time_ns;                  /* predicted present time t_present (H clock, 09 §4); non-decreasing */
    uint32_t clock_generation;        /* LNV_ANIM_CLOCK_UI generation: bump when the display or clock resets */
    float width, height;              /* viewport, DIP */
    float content_scale;              /* pixels per DIP, > 0 */
} LnvUiFrameInfo;

LNV_API LnvResult lnv_ui_begin_frame(LnvUi *ui, const LnvUiFrameInfo *info);
LNV_API LnvResult lnv_ui_push_event(LnvUi *ui, const LnvEvent *event);   /* copied; processed by the next update */
LNV_API LnvResult lnv_ui_update(LnvUi *ui);
LNV_API LnvResult lnv_ui_draw(LnvUi *ui, LnvCanvas *canvas);
LNV_API bool lnv_ui_needs_frame(const LnvUi *ui, int64_t *out_deadline_ns);
LNV_API void lnv_ui_invalidate(LnvUi *ui);    /* everything needs restyle, relayout and redraw */
/* `node` must be redrawn although none of its properties changed (Canvas, custom widgets drawing app data);
   no restyle or relayout. Owner thread; ignores stale handles (2026-12-09). */
LNV_API void lnv_node_invalidate_render(LnvUi *ui, LnvNode node);

typedef void (*LnvUiTaskFn)(LnvUi *ui, void *user);
LNV_API LnvResult lnv_ui_post(LnvUi *ui, LnvUiTaskFn fn, void *user);    /* [any-thread] */

LNV_API LnvAnimDriver *lnv_ui_anim_driver(LnvUi *ui);   /* borrowed: the UI's driver (RFC-0010 §7) */
LNV_API LnvContext *lnv_ui_context(const LnvUi *ui);
```

- **每帧顺序**：`begin_frame` → 任意次 `push_event` → `update` → `draw`（可选）。`update` 按下面的顺序做：
  1. 执行 `lnv_ui_post` 投递的任务和到期的定时器；
  2. 把模型的变更应用到绑定（§九）；
  3. 按到达顺序分发输入事件。命中测试用**上一次的布局**，也就是用户看到的画面；
  4. 在 `time_ns` 推进 UI 的动画驱动器；
  5. 重新计算脏节点的样式；
  6. 布局脏子树；
  7. 更新语义。
- **事件**：`push_event` 不要求在 `begin_frame` 之后，属主线程上随时可以调用。事件连同其中的字符串一起被拷贝进 UI 的事件队列（上限见 §十四）。`window_id` 被忽略。UI 把下面这些事件转成自己的处理：
  - `WINDOW_FOCUS_LOST`：取消所有指针捕获，清除悬停，并关闭该视口里非模态的 `LNV_POPUP_LIGHT_DISMISS` 弹层（菜单、下拉框）；模态对话框保留；
  - `WINDOW_POINTER_LEAVE`：清除悬停；
  - `THEME_CHANGED`、`WINDOW_SCALE_CHANGED`：忽略，由宿主改主题或缩放。
- **`draw`**：
  - 在宿主已经 `lnv_render2d_begin` 的画布上，按 DIP 录制整棵树。Phase 2 每次都完整录制，不缓存子树显示列表（Render2D 没有保留的显示列表）。
  - 稳态下不需要重画时，宿主根本不调用 `draw`（由 `needs_frame` 判断）。
  - `render2d` 为 NULL 时返回 `LNV_ERR_PRECONDITION`。
- **`needs_frame`**：
  - 在下列情况下返回 `true`：有脏样式、布局或绘制；队列里有事件或任务；UI 时钟上有活跃动画。
  - 否则返回 `false`，并在 `*out_deadline_ns` 写入最早的未来截止时刻（H 时钟）：延迟动画的开始、定时器、长按判定。没有就写 `INT64_MAX`。宿主据此睡眠（B-IDLE）。
- **`invalidate`**：宿主在设备恢复后、或者换了文本引擎的字体集合后调用。
- **动画驱动器**：UI 拥有一个 `LnvAnimDriver`，`update` 用 `time_ns` 和 `clock_generation` 推进它的 UI 时钟槽。应用可以借用它，在同一时钟上放自己的动画。CONTENT、SIMULATION 时钟由应用自己推进（RFC-0010 §7）。

### 三、节点树

```c
LNV_API LnvResult lnv_node_create(LnvUi *ui, LnvWidgetClassId widget, LnvNode *out_node);
LNV_API LnvResult lnv_node_create_by_name(LnvUi *ui, const char *widget_name, LnvNode *out_node);
LNV_API void lnv_node_destroy(LnvUi *ui, LnvNode node);      /* the node and its subtree */
LNV_API LnvNode lnv_ui_root(const LnvUi *ui);

LNV_API LnvResult lnv_node_append(LnvUi *ui, LnvNode parent, LnvNode child);
LNV_API LnvResult lnv_node_insert_before(LnvUi *ui, LnvNode parent, LnvNode child, LnvNode before);
LNV_API LnvResult lnv_node_detach(LnvUi *ui, LnvNode node);  /* keeps the node alive, without a parent */

LNV_API LnvNode lnv_node_parent(const LnvUi *ui, LnvNode node);
LNV_API LnvNode lnv_node_first_child(const LnvUi *ui, LnvNode node);
LNV_API LnvNode lnv_node_last_child(const LnvUi *ui, LnvNode node);
LNV_API LnvNode lnv_node_next_sibling(const LnvUi *ui, LnvNode node);
LNV_API LnvNode lnv_node_prev_sibling(const LnvUi *ui, LnvNode node);
LNV_API uint32_t lnv_node_child_count(const LnvUi *ui, LnvNode node);
LNV_API bool lnv_node_is_valid(const LnvUi *ui, LnvNode node);
LNV_API LnvWidgetClassId lnv_node_widget(const LnvUi *ui, LnvNode node);

LNV_API LnvResult lnv_node_set_name(LnvUi *ui, LnvNode node, const char *name);   /* NULL clears */
LNV_API LnvNode lnv_ui_find(const LnvUi *ui, LnvNode scope, const char *name);    /* first match, document order */
LNV_API void lnv_node_set_user(LnvUi *ui, LnvNode node, void *user);
LNV_API void *lnv_node_user(const LnvUi *ui, LnvNode node);
```

- **根节点**：随 UI 创建，类型是内置的 `Root`。它占满视口，子节点按 Stack 规则叠放。根节点不能销毁或移动。
- **游离节点**：新建的节点和 `detach` 之后的节点没有父节点。它们不参与布局和绘制，不收事件，但属性和绑定都保留，随 UI 一起销毁。
- **校验**：
  - 把祖先插到自己下面（形成环）返回 `LNV_ERR_INVALID_ARGUMENT`；
  - 超过类的内容规则（`content` 为 `none` 的类不能有子节点，`single` 只能有一个）返回 `LNV_ERR_INVALID_ARGUMENT`；
  - 深度超过上限返回 `LNV_ERR_LIMIT_EXCEEDED`（§十四）。
- **名字**：用来查找和测试，不要求唯一。字符串拷贝。
- **存储**：UI 文档 §2 的单树多视图。节点放在 `LnvPool` 里，父、首子、兄弟、标志、矩形按结构体数组存放。

### 四、属性系统

#### 4.1 值类型

```c
typedef uint32_t LnvValueType;
#define LNV_VALUE_NONE 0u
#define LNV_VALUE_BOOL 1u
#define LNV_VALUE_INT32 2u
#define LNV_VALUE_FLOAT 3u
#define LNV_VALUE_LENGTH 4u
#define LNV_VALUE_COLOR 5u          /* LnvColor8, straight alpha, sRGB */
#define LNV_VALUE_STRING 6u         /* UTF-8 */
#define LNV_VALUE_ENUM 7u           /* index into the property's value names */
#define LNV_VALUE_FLAGS 8u          /* bit i = value name i */
#define LNV_VALUE_THICKNESS 9u
#define LNV_VALUE_CORNER_RADII 10u  /* LnvCornerRadii (render2d.h) */
#define LNV_VALUE_SIZE 11u          /* LnvVec2, DIP */
#define LNV_VALUE_POINT 12u         /* LnvVec2, DIP */
#define LNV_VALUE_TRANSFORM 13u     /* LnvMat3, render transform (does not affect layout) */
#define LNV_VALUE_IMAGE 14u         /* LnvRender2DImage, borrowed: the application keeps it alive */
#define LNV_VALUE_BRUSH 15u         /* LnvPaint; gradient points in the node's unit box (0..1) */
#define LNV_VALUE_DURATION 16u      /* int64 ns */
#define LNV_VALUE_EASING 17u        /* LnvEasing (animation.h) */
#define LNV_VALUE_NODE 18u
#define LNV_VALUE_COMMAND 19u
#define LNV_VALUE_TRACKS 20u        /* grid track list */

typedef uint32_t LnvLengthUnit;
#define LNV_UNIT_DP 0u              /* DIP (default) */
#define LNV_UNIT_PX 1u              /* physical pixels */
#define LNV_UNIT_PERCENT 2u         /* of the parent's available space on that axis */
#define LNV_UNIT_EM 3u              /* of the node's effective font size */
#define LNV_UNIT_FILL 4u            /* share of the remaining space; value = weight (1 = "fill", 2 = "2*") */
#define LNV_UNIT_AUTO 5u            /* size to content ("wrap" / "auto"); value ignored */
typedef struct LnvLength { float value; LnvLengthUnit unit; } LnvLength;
typedef struct LnvThickness { float left, top, right, bottom; } LnvThickness;   /* DIP */
typedef struct LnvGridTrack {
    LnvLength size;                 /* DP/PX, AUTO, or FILL(weight) */
    float min_size, max_size;       /* DIP; 0 and INFINITY = unconstrained */
    const char *shared_group;       /* tracks with the same group get the same size across grids; NULL = none */
} LnvGridTrack;

typedef struct LnvValue {
    LnvValueType type;
    union {
        bool b; int32_t i; float f; LnvLength length; LnvColor8 color;
        struct { const char *ptr; size_t len; } str;
        uint32_t bits;                                    /* ENUM, FLAGS */
        LnvThickness thickness; LnvCornerRadii radii; LnvVec2 vec2; LnvMat3 transform;
        LnvRender2DImage image; LnvPaint brush; int64_t duration_ns; LnvEasing easing;
        LnvNode node; LnvCommand command;
        struct { const LnvGridTrack *items; uint32_t count; } tracks;
    } u;
} LnvValue;
```

- **拷贝**：传入的值一律深拷贝，包括字符串、渐变停止点、轨道和其中的组名。字符串在 UI 内驻留并引用计数。
- **借用指针的有效期**：取值得到的字符串、停止点、轨道指针，有效到同一个 UI 上的下一次修改性调用，或者下一次 `lnv_ui_update`，以先到者为准。
- **画刷的坐标**：画刷里渐变的点用节点边框盒的单位坐标（左上 0,0，右下 1,1），画的时候换算成 DIP。

#### 4.2 属性 ID 与元数据查询

```c
typedef uint32_t LnvPropFlags;
#define LNV_PROP_AFFECTS_MEASURE 0x01u
#define LNV_PROP_AFFECTS_ARRANGE 0x02u
#define LNV_PROP_AFFECTS_RENDER 0x04u
#define LNV_PROP_AFFECTS_SEMANTICS 0x08u
#define LNV_PROP_INHERITS 0x10u          /* font, foreground, direction, lang */
#define LNV_PROP_BINDABLE 0x20u
#define LNV_PROP_ANIMATABLE 0x40u
#define LNV_PROP_ATTACHED 0x80u          /* defined by a container, set on its children ("Grid.row") */

typedef struct LnvPropertyInfo {
    const char *name;                 /* camelCase; attached: "Grid.row" */
    LnvValueType type;
    LnvPropFlags flags;
    LnvWidgetClassId owner;           /* class that declares it */
    LnvValue default_value;
    const char *const *value_names;   /* ENUM / FLAGS */
    uint32_t value_name_count;
    float min_value, max_value;       /* numeric types; -INFINITY / INFINITY = none */
} LnvPropertyInfo;

LNV_API LnvResult lnv_ui_find_property(const LnvUi *ui, const char *name, LnvPropId *out_prop);
LNV_API LnvResult lnv_ui_property_info(const LnvUi *ui, LnvPropId prop, LnvPropertyInfo *out_info);
LNV_API bool lnv_ui_widget_has_property(const LnvUi *ui, LnvWidgetClassId widget, LnvPropId prop);
```

- **名字空间**：一个 UI 里属性名唯一。不同控件的同名属性（如 `text`）是同一个属性，类型必须相同，metagen 会拒绝冲突的类型。附加属性用 `容器名.属性名`。
- **适用性**：给节点设置它的类没有的属性，返回 `LNV_ERR_INVALID_ARGUMENT`。有两个例外：一是附加属性；二是可继承属性，它可以设在任何节点上，作用于子树。
- **附加属性**（2026-12-09 修订）：
  - 可以设在任何节点上，包括还没挂到父节点上的节点；类型和取值范围照常校验；
  - 只有父节点的类声明了它时才生效：容器测量、排列时读取，别的父节点忽略它；
  - 换父节点时值保留：从 Grid 移到 Row 再移回来，`Grid.row` 仍在；
  - `lnv_node_get` 总是返回设的值（没设时是默认值），不管当前父节点是谁；
  - 原因：最自然的写法是"创建 → 设属性 → 挂上去"。初版要求先挂再设，否则返回 `INVALID_ARGUMENT`，这个顺序很容易写错（PR #95 的 Gallery 和 PR #96 的 SKILL.md 都专门提醒了这一条）；Phase 3 的 Layout 语言也是先给属性、后建父子关系。

#### 4.3 设置、清除与读取

```c
typedef uint32_t LnvValueSource;
#define LNV_SOURCE_DEFAULT 0u
#define LNV_SOURCE_INHERITED 1u
#define LNV_SOURCE_STYLE_TYPE 2u
#define LNV_SOURCE_STYLE_CLASS 3u
#define LNV_SOURCE_STYLE_STATE 4u
#define LNV_SOURCE_LOCAL 5u
#define LNV_SOURCE_BINDING 6u
#define LNV_SOURCE_ANIMATION 7u

LNV_API LnvResult lnv_node_set(LnvUi *ui, LnvNode node, LnvPropId prop, const LnvValue *value);
LNV_API LnvResult lnv_node_clear(LnvUi *ui, LnvNode node, LnvPropId prop);   /* removes local value and binding */
LNV_API LnvResult lnv_node_get(const LnvUi *ui, LnvNode node, LnvPropId prop, LnvValue *out_value);
LNV_API LnvValueSource lnv_node_value_source(const LnvUi *ui, LnvNode node, LnvPropId prop);

/* Typed shorthands: same rules as lnv_node_set / lnv_node_get; type mismatch = LNV_ERR_INVALID_ARGUMENT. */
LNV_API LnvResult lnv_node_set_bool(LnvUi *ui, LnvNode node, LnvPropId prop, bool v);
LNV_API LnvResult lnv_node_set_int(LnvUi *ui, LnvNode node, LnvPropId prop, int32_t v);
LNV_API LnvResult lnv_node_set_float(LnvUi *ui, LnvNode node, LnvPropId prop, float v);
LNV_API LnvResult lnv_node_set_length(LnvUi *ui, LnvNode node, LnvPropId prop, LnvLength v);
LNV_API LnvResult lnv_node_set_color(LnvUi *ui, LnvNode node, LnvPropId prop, LnvColor8 v);
LNV_API LnvResult lnv_node_set_string(LnvUi *ui, LnvNode node, LnvPropId prop, const char *utf8);
LNV_API LnvResult lnv_node_set_string_n(LnvUi *ui, LnvNode node, LnvPropId prop, const char *utf8, size_t len);
LNV_API LnvResult lnv_node_set_enum(LnvUi *ui, LnvNode node, LnvPropId prop, uint32_t v);
LNV_API bool lnv_node_get_bool(const LnvUi *ui, LnvNode node, LnvPropId prop);
LNV_API int32_t lnv_node_get_int(const LnvUi *ui, LnvNode node, LnvPropId prop);
LNV_API float lnv_node_get_float(const LnvUi *ui, LnvNode node, LnvPropId prop);
LNV_API const char *lnv_node_get_string(const LnvUi *ui, LnvNode node, LnvPropId prop, size_t *out_len);
```

- **优先级**（UI 文档 §3.2，由高到低）：
  1. 动画层；
  2. 本地值与绑定值，二者同级，后写的生效；
  3. 样式中的状态规则；
  4. 样式中的类规则；
  5. 样式中的类型规则；
  6. 继承值（只限可继承属性）；
  7. 元数据默认值。
- **校验**：
  - 类型不对、枚举越界、数值不在元数据的 `min`/`max` 范围内，都返回 `LNV_ERR_INVALID_ARGUMENT`；
  - NaN 一律拒绝；
  - 字符串必须是合法的 UTF-8。
- **读取时机**：`lnv_node_get` 返回上一次 `update` 算出的有效值；但如果在那之后设置了本地值，就立即返回这个本地值。样式、继承的变化在下一次 `update` 生效。
- **设置后**：设置只做两件事：按元数据的 `affects` 置脏，以及通知订阅者（§七）；不做任何重算。同一帧内多次设置只触发一次重算（UI 文档 §3.3）。值与当前本地值相等时什么也不做。
- **存储**（UI 文档 §3.4）：布局用到的热属性放固定槽，其余放每个节点的小稀疏数组。

#### 4.4 动画层

```c
LNV_API LnvResult lnv_node_animate(LnvUi *ui, LnvNode node, LnvPropId prop, const LnvAnimDesc *desc,
                                   LnvAnim *out_anim);
LNV_API LnvResult lnv_node_animate_to(LnvUi *ui, LnvNode node, LnvPropId prop, const LnvValue *to,
                                      int64_t duration_ns, LnvEasing easing, LnvAnim *out_anim);
```

- **可动画的属性**：只有元数据标了 `animatable` 的属性。值类型限 `FLOAT`、`COLOR`、`LENGTH`（两端单位相同，且只能是 `DP` 或 `PX`）、`THICKNESS`、`CORNER_RADII`、`SIZE`、`POINT`、`TRANSFORM`，它们都能对应到 RFC-0010 的值类型。
- **`lnv_node_animate`**：
  - UI 接管描述里的 `target_id`、`prop_id`、`on_update`、`user` 和 `clock`（固定为 UI 时钟）；
  - 调用方的 `on_complete` 和 `user` 保存在 UI 的复用池里，在 UI 自己的完成处理之后调用。
- **`lnv_node_animate_to`**：从当前有效值出发的简写。
- **第一个值**（2026-12-24 补充，KI-2010）：动画建立时，属性立刻有动画此刻的值，不等下一次推进；暂停的、还在延迟而没有 `BACKWARDS` 的、已经放完而没有 `FORWARDS` 的除外。控件的 `property_changed` 从第一次推进开始调用。这个值由动画模块的内部函数 `lnv_anim_peek_` 给出，界面模块可以为此包含 `src/animation/anim_peek.h`，里面只有界面需要、而从回调里得不到的东西。
- **动画结束**：`fill_mode` 没有 `FORWARDS` 时移除动画层，属性回到下一层的值（RFC-0010 §7）。节点销毁时，它的动画一并销毁。
- **句柄**（2026-12-24 补充，KI-2009）：
  - `lnv_anim_destroy`：属性立刻回到下一层的值，不管动画在等待、进行、暂停，还是已经结束、由 `FORWARDS` 保持着；不调用 `on_complete` 和 `on_cancel`。在布局、绘制期间或只读的回调里销毁的，下一次 `lnv_ui_update` 才回去。
  - `lnv_anim_seek`：属性显示动画在那个时刻的值，暂停的也一样。跳到末尾和放完一样，没有 `FORWARDS` 就是下一层的值；跳回延迟里、没有 `BACKWARDS` 也是。`on_complete` 不因此调用（RFC-0010）。再跳回中间，又是动画的值，除非别的动画已经占用了这个属性。
  - 没有句柄的动画（`LNV_ANIM_AUTO_DESTROY`，或 `out_anim` 为 NULL）由 `FORWARDS` 保持的值，留到同一属性的下一个动画。
- **样式过渡**：同样走动画层（§八）。

### 五、布局

#### 5.1 所有节点都有的布局属性（基类 `Node`）

| 属性 | 类型 | 默认 | 说明 |
|---|---|---|---|
| `width`、`height` | Length | `auto` | `Row`、`Column` 按 `fill`/权重分配剩余空间；在只按格子摆放子节点的容器里（`Grid`、`Stack`、`Panel`、`Window`、`Tooltip`、`Button` 等），`fill` 占满格子，不看 `hAlign`/`vAlign`；`Grid` 分配空间的权重写在 `columns`、`rows` 上（2026-12-25 改，`KI-2059`）。写了大小的方向，子节点就用这个大小（按最小、最大值限制后）测量，哪怕父容器没有这么大（2026-12-28 补，`KI-2103`） |
| `minWidth`、`minHeight` | Length | 0 | 只允许 `dp`、`px`、`%`、`em` |
| `maxWidth`、`maxHeight` | Length | `auto`（不限） | 同上；`auto` 表示不限（2026-12-08 修订） |
| `margin` | Thickness | 0 | |
| `hAlign`、`vAlign` | Enum：`stretch`、`start`、`center`、`end` | `stretch` | 父容器给的格子比节点大时的位置 |
| `visibility` | Enum：`visible`、`hidden`、`collapsed` | `visible` | `hidden` 占位不画，`collapsed` 不占位 |
| `direction` | Enum：`inherit`、`ltr`、`rtl`（可继承） | `inherit` | 根节点的 `inherit` 取 `ltr` |
| `mirror` | Bool | `true` | 为 `false` 时 RTL 下不镜像（媒体控制条） |
| `clip` | Bool | `false` | 把子节点裁剪到自己的边框盒（有圆角时按圆角） |
| `zIndex` | Int32 | 0 | 只在兄弟之间调整绘制与命中顺序 |
| `opacity` | Float 0..1（可动画） | 1 | 小于 1 且有子节点时，用 Render2D 的图层做组透明 |
| `transform`、`transformOrigin` | Transform、Point（单位坐标） | 单位矩阵、(0.5, 0.5) | 只影响绘制和命中，不影响布局 |
| `enabled` | Bool | `true` | `false` 时子树进入 `disabled` 状态，不收输入；被按住的控件变成禁用、隐藏、折叠或从树里取下来时，取消捕获、发 `POINTER_CANCEL`，拖动中再发 `DRAG_END`（销毁节点时不发事件） |
| `hitTestVisible` | Bool | `true` | |
| `focusable`、`tabIndex`、`focusScope` | Bool、Int32、Bool | 按类 | §七 |
| `toolTip` | String | 空 | 非空时，悬停后由 Tooltip 显示 |
| `windowChrome` | Enum：`none`、`caption`、`minimize`、`maximize`、`close` | `none` | §十五 自定义标题栏 |

具体的属性表由 `metadata/widgets/Node.json` 和 `Control.json` 给出，以上是本 RFC 要求的最小集合。`Control` 在 `Node` 之上加 `padding`、`background`、`borderBrush`、`borderThickness`、`cornerRadius`、`foreground`（可继承）、`fontFamily`、`fontSize`、`fontWeight`、`fontStyle`（可继承）、`lang`（可继承）。

#### 5.2 算法（UI 文档 §5.2）

```c
typedef struct LnvConstraints { float min_width, max_width, min_height, max_height; } LnvConstraints;   /* DIP */
typedef struct LnvMeasureResult { LnvVec2 size; float baseline; } LnvMeasureResult;   /* baseline: NaN = none */

LNV_API LnvRect lnv_node_bounds(const LnvUi *ui, LnvNode node);          /* last layout, parent's space, DIP */
LNV_API LnvRect lnv_node_window_bounds(const LnvUi *ui, LnvNode node);   /* last layout, viewport space */
```

- **测量**：自下而上。父节点给子节点约束，`max` 可以是 INFINITY；子节点返回期望尺寸和可选的基线。结果按约束缓存：约束不变、子树不脏时直接返回缓存。
- **排列**：自上而下，父节点给子节点最终矩形（扣除外边距之后）。
- **取整**：最终矩形的左上和右下各自在物理像素上取整，`x0 = round(x × s) / s`，右下角同理。所以相邻节点没有缝隙，1 px 的边框清晰。正好在一个像素中间的边（很常见，例如 1.5 倍缩放时四等分）向右、向下，并有 1/64 像素的余地，这样浮点误差不会让两边各取一个（2026-12-25 补，`KI-2096`）。
- **RTL**：有效方向为 RTL 且 `mirror` 为真时，Row 的主轴、`Column` 的 `crossAlign`（`start` 是右边）、Dock 的左右、Grid 的列顺序都镜像。`hAlign = stretch` 而占不满格子（有 `maxWidth`）的，按 `start` 摆（2026-12-28 补，`KI-2091`、`KI-2118`）。子节点的 `start` 在哪一边看容器的方向和 `mirror`，不看它自己的 `direction`：从左到右的页面里放一块 `direction = rtl` 的内容，那一块仍然在左边。子节点自己写 `mirror = false` 时始终在左边。Absolute 的 `left` 和 `right` 不互换。
- **单位换算**：
  - `%` 相对父容器在该轴上可用的空间。父容器在该轴上不限（INFINITY）时，按 `auto` 处理。各容器的“可用空间”（2026-12-25 补，`KI-2090`）：
    - 一般是父容器内框的大小，先减去子节点自己的外边距。`Row`、`Column` 的主轴也是，不减去兄弟节点和 `gap`：`50%`、`50%` 加上 `gap` 会超出，要分剩余空间用 `fill`；
    - `Dock`：轮到这个子节点时还剩下的空间；
    - `Grid`：所在的格子；格子跨到 `auto` 轨道时，这一轴是整个 `Grid`，因为 `auto` 轨道的大小由内容决定；
    - `Absolute`：两边都给了距离时，是两边之间的空间；
    - 弹出层（包括 `Dialog`）：窗口去掉安全区和键盘之后的大小；拖动预览：1024×1024 dp；
    - `ListView`、`TreeView`、`TableView` 的一行或一个单元格：这一行或单元格去掉留白的大小（2026-12-25 补，`KI-2099`）；
    - 写了 `fill` 的子节点，`minWidth`、`maxWidth` 等的 `%` 相对它分到的那一份。
    - 父容器自己的大小由内容决定时，`%` 在测量时按能用的最大空间算，摆放时按父容器最后的大小算，两次可能不同；要确定的结果，给父容器一个大小。
  - `em` 用节点自己的有效字号。
  - `px` 按当前的内容缩放换算成 DIP。

#### 5.3 Phase 2 的容器

| 类 | 自身属性 | 附加属性（设在子节点上） |
|---|---|---|
| `Row`、`Column` | `gap`（Float）、`mainAlign`（`start`/`center`/`end`/`spaceBetween`/`spaceAround`/`spaceEvenly`）、`crossAlign`（`stretch`/`start`/`center`/`end`/`baseline`，只对 Row 有 `baseline`）、`wrap`（Bool） | — |
| `Grid` | `columns`、`rows`（Tracks）、`columnGap`、`rowGap` | `Grid.row`、`Grid.column`、`Grid.rowSpan`、`Grid.columnSpan` |
| `Stack`，以及只放一个子节点的 `Panel`、`Window`、`Tooltip` | — | —（用子节点自己的 `hAlign`/`vAlign`） |
| `Button`（里面放了子节点时） | — | 同上，但 `stretch`（默认）在这里是居中，和按钮自己的文字一样；要占满写 `fill`（2026-12-25 补，`KI-2059`） |
| `Absolute`：没有写大小时，刚好装得下每个子节点加上它写的距离（2026-12-25 补，`KI-2100`） | — | `Absolute.left`、`top`、`right`、`bottom`（Length，`auto` = 不设）。两边都写时，子节点得到两边之间的空间，文字按它折行 |
| `Dock` | `lastChildFill`（Bool，默认 `true`） | `Dock.side`（`left`/`top`/`right`/`bottom`/`fill`） |
| `ScrollView` | `scrollX`、`scrollY`（`none`/`auto`/`always`）、`scrollOffset`（Point） | — |

- **Row / Column**：主轴上 `fill`/权重的子节点按权重分配剩余空间，其余按测量结果。`wrap` 为真时折到下一行，这时权重只在本行内分配。
- **Grid**：
  - `auto` 轨道按内容；
  - `FILL` 轨道按权重分剩余空间；碰到自己最小或最大大小的就用那个大小，其余的重新分剩下的，和 CSS、WPF 一样，所以不留空、也不超出（最小大小加起来放得下时）（2026-12-25 补，`KI-2098`）；
  - 跨多个轨道的子节点，按 WPF 的做法把多出的尺寸分给其中的 `auto` 轨道；跨到 `FILL` 轨道的不分，那里有地方，`FILL` 轨道有最大大小时只算到那么大；有轨道到了最大大小，多出的给另外几个；没有上限的方向上，先分给跨到的 `FILL` 轨道，它们到了最大大小再分给 `auto`，和有上限时的结果一样（2026-12-25 补，`KI-2097`、`KI-2098`）；
  - 先定列宽，再用最后的列宽测量 `auto` 行里的内容来定行高，所以折行的文字放得下（同上）；
  - 没有上限的方向上没有剩余空间可分，`FILL` 轨道按内容，并保持权重的比例（2026-12-25 补，`KI-2098`）；
  - 同一个 `LnvUi` 里 `shared_group` 相同的轨道取最大值。
- **ScrollView**：
  - 内容在可滚动的轴上按无限约束测量；
  - 视口裁剪；
  - 滚动条的样式（悬浮或经典）由主题决定；
  - 滚轮和触摸拖动改 `scrollOffset`，可以带惯性（UI 时钟上的动画）。

  ```c
  LNV_API LnvResult lnv_scroll_view_scroll_to(LnvUi *ui, LnvNode scroll_view, LnvVec2 offset, bool animate);
  LNV_API LnvResult lnv_node_scroll_into_view(LnvUi *ui, LnvNode node, bool animate);   /* nearest ScrollView ancestors */
  ```

### 六、控件类与自定义控件

```c
typedef struct LnvWidgetSelf {
    LnvUi *ui;
    LnvNode node;
    void *state;                      /* instance state: state_size bytes, zeroed at creation */
} LnvWidgetSelf;

typedef struct LnvWidgetCallbacks {
    uint32_t size;
    LnvResult (*init)(const LnvWidgetSelf *self);                                  /* may fail: node not created */
    void (*fini)(const LnvWidgetSelf *self);
    LnvMeasureResult (*measure)(const LnvWidgetSelf *self, LnvConstraints constraints);
    void (*arrange)(const LnvWidgetSelf *self, LnvRect content_rect);              /* place children */
    void (*draw)(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds);    /* node-local DIP; children drawn after */
    bool (*event)(const LnvWidgetSelf *self, LnvUiEvent *event);                   /* class handler; true = handled */
    void (*semantics)(const LnvWidgetSelf *self, LnvSemantics *out);
    void (*property_changed)(const LnvWidgetSelf *self, LnvPropId prop);
    bool (*hit_test)(const LnvWidgetSelf *self, LnvVec2 local_point);              /* NULL = border box */
} LnvWidgetCallbacks;

/* Only inside measure / arrange of the same node. */
LNV_API LnvMeasureResult lnv_widget_measure_child(const LnvWidgetSelf *self, LnvNode child, LnvConstraints c);
LNV_API void lnv_widget_arrange_child(const LnvWidgetSelf *self, LnvNode child, LnvRect rect);
/* Text-input widgets: report the caret (node-local DIP, full line height) while focused (§七). */
LNV_API void lnv_widget_set_text_input(const LnvWidgetSelf *self, bool enabled, LnvRect caret);
/* Request a frame at `time_ns` (UI clock), e.g. caret blinking; the widget gets LNV_UI_EVENT_TIMER. */
LNV_API void lnv_widget_request_timer(const LnvWidgetSelf *self, int64_t time_ns);

typedef uint32_t LnvWidgetContent;
#define LNV_CONTENT_NONE 0u
#define LNV_CONTENT_SINGLE 1u
#define LNV_CONTENT_MULTIPLE 2u

typedef struct LnvPropertyDesc {
    const char *name;
    LnvValueType type;
    LnvPropFlags flags;
    LnvValue default_value;
    const char *const *value_names;   /* ENUM / FLAGS: names, index = value */
    uint32_t value_name_count;
    float min_value, max_value;       /* numeric; use -INFINITY / INFINITY for none */
} LnvPropertyDesc;

typedef struct LnvEventDesc {
    const char *name;                 /* "onValueCommitted" */
    uint32_t routing;                 /* LNV_ROUTING_DIRECT / _BUBBLE / _TUNNEL_BUBBLE */
} LnvEventDesc;

typedef struct LnvWidgetClassDesc {
    uint32_t size;
    const char *name;                 /* PascalCase, unique in the UI */
    const char *base;                 /* base class name; NULL = "Control" */
    LnvWidgetContent content;
    const LnvPropertyDesc *properties;
    uint32_t property_count;
    const LnvEventDesc *events;
    uint32_t event_count;
    uint32_t states;                  /* LNV_STATE_* the class sets or reacts to */
    uint32_t semantic_role;           /* LNV_ROLE_* */
    bool focusable;                   /* default of the focusable property */
    const LnvWidgetCallbacks *callbacks;   /* borrowed; must outlive the UI */
    size_t state_size, state_align;
} LnvWidgetClassDesc;

LNV_API LnvResult lnv_ui_register_widget(LnvUi *ui, const LnvWidgetClassDesc *desc, LnvWidgetClassId *out_widget);
LNV_API LnvResult lnv_ui_find_widget(const LnvUi *ui, const char *name, LnvWidgetClassId *out_widget);
LNV_API LnvResult lnv_ui_find_event(const LnvUi *ui, const char *name, LnvUiEventType *out_type);   /* "onClick" */

/* Built-in widgets (generated, ui_widgets.h): one function per widget so unused ones are stripped. */
/*   LnvResult lnv_ui_register_widget_button(LnvUi *ui); ...                                       */
#define LNV_WIDGETS_LAYOUT 0x1u       /* Row, Column, Grid, Stack, Absolute, Dock, ScrollView */
#define LNV_WIDGETS_BASIC 0x2u        /* the other Phase 2 widgets (UI §13) */
LNV_API LnvResult lnv_ui_register_builtin_widgets(LnvUi *ui, uint32_t groups);
```

- **注册**：
  - 每个 UI 各自注册（05-context §5.2：显式注册，链接器能剥离没用到的控件）。
  - `Root`、`Node`、`Control` 在 UI 创建时就注册好。
  - 内置控件的类 ID、属性 ID、事件类型由 metagen 生成，在所有 UI 和所有版本里都相同。
  - 自定义控件的 ID 在注册时分配，从 0x10000 起，同一个 UI 内稳定。
- **运行时不解析 JSON**：UI 文档 §12 的草图里有 `metadata_json`，本 RFC 改成 C 描述表。原因：
  - 运行时不放 JSON 解析器，体积小、攻击面小；
  - 单一真相来源仍是 JSON：内置控件由 metagen 从 `metadata/widgets/*.json` 生成这张表；应用的自定义控件可以手写，也可以用同一个 metagen 从自己的 JSON 生成。
- **继承**：
  - 子类继承基类的全部属性、事件和状态，回调为 NULL 时用基类的；
  - 基类必须先注册；
  - 同名属性（例如另一个控件的 `text`）必须类型一致。
- **回调里的限制**：
  - `measure` 和 `arrange` 不能修改树、属性或启动动画，否则返回 `LNV_ERR_PRECONDITION` 并记录到画布或日志。理由：布局期间改树会让脏标记失效。允许注册控件类和事件。
  - `draw` 只能读，允许注册控件类和事件。
  - `event` 和 `property_changed` 可以修改。`property_changed` 也会在样式计算期间调用；它在那时改的状态、样式类和属性在同一次 `lnv_ui_update` 里生效，最多再算 8 轮，还没有稳定就留到下一帧，并记一次警告日志（2026-12-24 补充，KI-2011）。
- **失败**：`init` 失败时 `lnv_node_create` 返回同一个错误，节点不创建。

#### Canvas 控件的绘制回调（2026-12-09 修订）

简单的自定义绘图不必注册一个控件类。`Canvas` 节点可以直接挂一个绘制回调：

```c
typedef void (*LnvUiCanvasDrawFn)(LnvUi *ui, LnvNode node, LnvCanvas *canvas, LnvRect bounds, void *user);
/* fn == NULL removes the callback. INVALID_ARGUMENT if `node` is not a Canvas (or a subclass). */
LNV_API LnvResult lnv_ui_canvas_set_draw(LnvUi *ui, LnvNode node, LnvUiCanvasDrawFn fn, void *user);
```

- **调用时机**：在 `lnv_ui_draw` 里，和控件类的 `draw` 回调同一位置：背景和边框之后，子节点之前。`bounds` 是节点自己的坐标（原点在左上角，单位 DIP）。
- **限制**：和类的 `draw` 回调一样只能读；修改树或属性的调用返回 `LNV_ERR_PRECONDITION`。
- **裁剪**：`Canvas` 的 `clip` 默认为 `true`，画出边界的部分被裁掉。
- **重画**：回调画的是应用自己的数据，数据变了 UI 不知道，所以要调用 `lnv_node_invalidate_render`（§二）。
- **生命周期**：`user` 由应用管理；节点销毁或回调被替换后，不再调用旧的回调。
- **不采用的方案**：
  - 新增 `DRAW` 事件：事件系统是给输入和状态变化用的，绘制期间不允许修改，放进路由反而要加一堆例外；
  - 只允许子类化：画一条曲线也要写一张控件描述表，太重。

### 七、事件、焦点与命令

#### 7.1 事件与处理器

```c
#define LNV_ROUTING_DIRECT 0u
#define LNV_ROUTING_BUBBLE 1u
#define LNV_ROUTING_TUNNEL_BUBBLE 2u

#define LNV_PHASE_TUNNEL 0u
#define LNV_PHASE_TARGET 1u
#define LNV_PHASE_BUBBLE 2u

typedef struct LnvUiEvent {
    LnvUiEventType type;
    uint32_t phase;
    LnvNode target;                   /* original target */
    LnvNode current;                  /* node whose handler runs */
    int64_t timestamp_ns;             /* from the input event (H clock); 0 if synthesized */
    LnvVec2 position;                 /* pointer events: in `current`'s local space, DIP; else 0 */
    const LnvEvent *input;            /* the input event, NULL if synthesized */
    const void *args;                 /* per type, see the table below; NULL if none */
    bool handled;
} LnvUiEvent;

typedef void (*LnvUiHandlerFn)(LnvUi *ui, LnvUiEvent *event, void *user);
#define LNV_HANDLER_PREVIEW 0x1u      /* run in the tunnel phase */
#define LNV_HANDLER_HANDLED_TOO 0x2u  /* run even if an earlier handler set handled */

LNV_API LnvResult lnv_node_on(LnvUi *ui, LnvNode node, LnvUiEventType type, uint32_t flags,
                              LnvUiHandlerFn fn, void *user, LnvSubscription *out_sub);
LNV_API void lnv_ui_unsubscribe(LnvUi *ui, LnvSubscription sub);   /* returns: no further calls */
```

内置事件类型和参数：

| 类型 | 路由 | `args` |
|---|---|---|
| `POINTER_DOWN`、`POINTER_UP`、`POINTER_MOVE`、`POINTER_WHEEL`、`POINTER_CANCEL` | 隧道 + 冒泡 | 无（看 `input`） |
| `POINTER_ENTER`、`POINTER_LEAVE` | 直接 | 无 |
| `KEY_DOWN`、`KEY_UP`、`TEXT_INPUT`、`TEXT_EDITING` | 隧道 + 冒泡，目标是焦点节点（没有焦点时是根） | 无 |
| `FOCUS_GAINED`、`FOCUS_LOST` | 直接 | `LnvFocusEventArgs`：原因（指针、Tab、方向键、程序） |
| `CLICK`、`DOUBLE_CLICK` | 冒泡 | `LnvClickEventArgs`：按钮、次数、修饰键 |
| `LONG_PRESS` | 冒泡 | `LnvClickEventArgs` |
| `DRAG_START`、`DRAG_MOVE`、`DRAG_END` | 冒泡 | `LnvDragEventArgs`：起点、当前点、累计位移（DIP） |
| `SCROLL` | 冒泡 | `LnvScrollEventArgs`：新偏移、变化量 |
| `VALUE_CHANGED` | 冒泡 | `LnvValueChangedEventArgs`：属性、旧值、新值 |
| `PROPERTY_CHANGED` | 直接（只给本节点的订阅者） | `LnvValueChangedEventArgs` |
| `TIMER` | 直接（只给请求的控件） | 无 |
| 元数据里声明的事件（如 Button 的 `onClick` 对应 `CLICK`） | 按元数据 | 按元数据 |

- **执行顺序**：同一节点同一阶段的处理器按注册顺序执行。控件类的 `event` 回调在目标阶段和冒泡阶段先于实例处理器执行。
- **`handled`**：设了 `handled` 之后，剩下的处理器只有带 `HANDLED_TOO` 的会执行。
- **`PROPERTY_CHANGED`**：属性的有效值在 `update` 里发生变化后，在同一次 `update` 的末尾、布局之后发出。所以订阅者看到的是新布局。
- **合成事件**：`lnv_ui_dispatch(ui, node, type, args)` 让控件和应用发出自己的事件（例如 Slider 发 `VALUE_CHANGED`）：

  ```c
  LNV_API LnvResult lnv_ui_dispatch(LnvUi *ui, LnvNode target, LnvUiEventType type, const void *args);
  LNV_API LnvResult lnv_ui_register_event(LnvUi *ui, const char *name, uint32_t routing, LnvUiEventType *out_type);
  ```

#### 7.2 命中测试与指针捕获

```c
LNV_API LnvNode lnv_ui_hit_test(const LnvUi *ui, LnvVec2 point);   /* viewport DIP, last layout */
LNV_API LnvResult lnv_node_capture_pointer(LnvUi *ui, LnvNode node, uint64_t pointer_id);
LNV_API void lnv_ui_release_pointer(LnvUi *ui, uint64_t pointer_id);
```

- **命中测试**：
  - 弹出层先于普通树；
  - 同级按 `zIndex` 和文档顺序的逆序；
  - 考虑 `transform` 的逆、`clip`、`visibility`、`enabled`、`hitTestVisible` 和控件的 `hit_test` 回调。
- **悬停**：每次指针移动后缓存命中结果，用来设置 `hover` 状态。
  - `hover` 设在命中节点**和它的所有祖先**上（同 CSS 的 `:hover`），所以带子节点的控件（Button 里的 Text）在指针落到子节点上时仍处于悬停状态；
  - 命中结果变化时，只改动新旧两条祖先链不重合的部分：先对离开的节点从深到浅逐个发 `POINTER_LEAVE`，再对进入的节点从浅到深逐个发 `POINTER_ENTER`；这两个事件都是直接事件，不冒泡；
  - 捕获期间命中结果不更新，悬停链保持按下时的样子，释放捕获后按当前指针位置重算。
- **按下**：`POINTER_DOWN` 把 `pressed` 状态设在目标节点和它的所有祖先上（同 CSS 的 `:active`），`UP` 或 `CANCEL` 时清除。之后用 `lnv_node_capture_pointer` 把捕获转给祖先（例如 Button 抓给自己）时，`pressed` 链不变。
- **捕获**：`POINTER_DOWN` 自动把该指针捕获到目标节点，`UP` 或 `CANCEL` 时释放。捕获期间，这个指针的事件都发给捕获节点，不再做命中测试。

#### 7.3 焦点

```c
typedef uint32_t LnvFocusReason;
#define LNV_FOCUS_PROGRAM 0u
#define LNV_FOCUS_POINTER 1u
#define LNV_FOCUS_TAB 2u
#define LNV_FOCUS_ARROW 3u

typedef uint32_t LnvFocusMove;
#define LNV_FOCUS_NEXT 0u
#define LNV_FOCUS_PREV 1u
#define LNV_FOCUS_LEFT 2u
#define LNV_FOCUS_RIGHT 3u
#define LNV_FOCUS_UP 4u
#define LNV_FOCUS_DOWN 5u

LNV_API LnvResult lnv_node_focus(LnvUi *ui, LnvNode node, LnvFocusReason reason);
LNV_API LnvNode lnv_ui_focused(const LnvUi *ui);
LNV_API bool lnv_ui_move_focus(LnvUi *ui, LnvFocusMove move);
```

- **Tab 顺序**：在当前焦点作用域内，先排 `tabIndex` 大于 0 的节点（按数值升序），再排其余节点（按文档顺序）。`tabIndex` 小于 0 的节点不参与 Tab，但可以用程序设置焦点。Tab 和 Shift+Tab 的默认处理，在焦点链冒泡之后、命令匹配之前执行。
- **焦点作用域**：`focusScope` 为真的节点自成一个作用域，Tab 在其中循环。打开模态弹出层会进入它的作用域，关闭后焦点回到原来的节点。
- **方向键**：容器的 `arrowNavigation`（`none`/`horizontal`/`vertical`/`both`）打开方向键导航，按几何位置选择最近的可聚焦子节点。
- **焦点可见**：焦点因 Tab 或方向键获得时，节点带 `focus_visible` 状态（显示焦点环）；因指针获得时不带。
- **焦点移出**：焦点节点被销毁、隐藏或禁用时，焦点交给最近的可聚焦祖先；没有就清空。

#### 7.4 命令与快捷键

```c
#define LNV_MOD_PRIMARY 0x100u        /* Ctrl on Windows and Linux, Command (SUPER) on macOS */

typedef struct LnvShortcut { LnvKey key; LnvKeyMods mods; } LnvShortcut;
typedef void (*LnvCommandFn)(LnvUi *ui, LnvCommand command, void *user);

typedef struct LnvCommandDesc {
    uint32_t size;
    const char *name;                 /* "file.save"; unique within its scope */
    const char *label;                /* display text; may contain the mnemonic '&' */
    LnvShortcut shortcut;             /* key 0 = none */
    LnvNode scope;                    /* {0} = the whole UI; otherwise active while focus is inside scope */
    LnvCommandFn execute;
    void *user;
} LnvCommandDesc;

LNV_API LnvResult lnv_ui_command_create(LnvUi *ui, const LnvCommandDesc *desc, LnvCommand *out_command);
LNV_API void lnv_ui_command_destroy(LnvUi *ui, LnvCommand command);
LNV_API void lnv_ui_command_set_enabled(LnvUi *ui, LnvCommand command, bool enabled);
LNV_API bool lnv_ui_command_is_enabled(const LnvUi *ui, LnvCommand command);
LNV_API LnvResult lnv_ui_command_execute(LnvUi *ui, LnvCommand command);   /* PRECONDITION if disabled */
LNV_API LnvResult lnv_ui_shortcut_text(const LnvUi *ui, LnvShortcut shortcut, char *buf, size_t cap, size_t *out_len);
/* NOT_FOUND if no command with `name` is visible from `scope` (2026-12-09 revision) */
LNV_API LnvResult lnv_ui_find_command(const LnvUi *ui, const char *name, LnvNode scope, LnvCommand *out_command);
```

- **匹配**：`KEY_DOWN` 冒泡完仍没被处理时，UI 从焦点节点沿祖先链向上，依次找 `scope` 是这些祖先的可用命令；找不到再找全局命令。第一个快捷键匹配的命令被执行。
- **按名字查找**（2026-12-09 修订）：`lnv_ui_find_command` 用和快捷键匹配相同的可见范围。
  - `scope` 为 `{0}` 时只找全局命令；否则从 `scope` 开始沿祖先向上，找作用域是这些节点的同名命令，近的优先，最后找全局命令；
  - 不看命令是否可用：禁用的命令也能找到，按钮绑上之后据此进入 `disabled` 状态；
  - 找不到返回 `LNV_ERR_NOT_FOUND`，`*out_command` 置 `{0}`；
  - 用途：App 预先注册的 `window.minimize`/`window.maximize`/`window.close`（§15.2）要靠它拿到句柄、绑到标题栏按钮；Phase 3 的 Layout 语言也按名字引用命令。
- **`LNV_MOD_PRIMARY`**：在匹配和显示文字时换成平台约定（`ui.h` 按编译目标决定）。
- **绑到控件**：Button 等控件的 `command` 属性（CommandRef）在点击时执行命令；命令不可用时，控件进入 `disabled` 状态。

#### 7.5 手势

UI 从指针事件识别手势。阈值是主题的令牌，可以覆盖：
- **拖动**：鼠标移动超过 4 dp，触摸和笔超过 8 dp，开始 `DRAG_*`，同时取消这次按下的 `CLICK`。
- **双击**：用平台给的 `clicks` 计数（系统设置的双击间隔）。
- **长按**：触摸和笔按住 500 ms 不动，触发 `LONG_PRESS`。截止时间进入 `needs_frame` 的 deadline。
- **滚动**：滚轮和触摸拖动由 ScrollView 自己处理；捏合缩放在 Phase 3。

#### 7.6 文本输入

- 文本类控件在获得焦点时调用 `lnv_widget_set_text_input(self, true, caret)`，光标移动时再次调用，失去焦点时传 `false`。
- UI 把 `caret` 从节点坐标换算成视口 DIP，转给宿主服务的 `set_text_input`。语义与 RFC-0002 的 `lnv_platform_window_set_text_input` 相同（KI-047 修订后）：光标矩形取整行行高；组合串由控件按 `TEXT_EDITING` 自己画。
- `TEXT_INPUT` 和 `TEXT_EDITING` 发给焦点节点。

### 八、样式与主题

```c
typedef uint32_t LnvStates;
#define LNV_STATE_HOVER 0x01u         /* managed by UI */
#define LNV_STATE_PRESSED 0x02u       /* managed by UI */
#define LNV_STATE_FOCUSED 0x04u       /* managed by UI */
#define LNV_STATE_FOCUS_VISIBLE 0x08u /* managed by UI */
#define LNV_STATE_DISABLED 0x10u      /* managed by UI (enabled property, disabled command) */
#define LNV_STATE_CHECKED 0x20u       /* set by widgets or the application */
#define LNV_STATE_SELECTED 0x40u
#define LNV_STATE_INVALID 0x80u
#define LNV_STATE_CUSTOM_FIRST 0x10000u   /* bits 16..31: declared by custom widgets */

LNV_API LnvStates lnv_node_states(const LnvUi *ui, LnvNode node);
LNV_API LnvResult lnv_node_set_state(LnvUi *ui, LnvNode node, LnvStates states, bool on);   /* not UI-managed bits */
LNV_API LnvResult lnv_node_add_class(LnvUi *ui, LnvNode node, const char *style_class);
LNV_API LnvResult lnv_node_remove_class(LnvUi *ui, LnvNode node, const char *style_class);
LNV_API bool lnv_node_has_class(const LnvUi *ui, LnvNode node, const char *style_class);

typedef struct LnvThemeToken { const char *name; LnvValue value; } LnvThemeToken;   /* "color.accent" */

typedef struct LnvStyleSetter {
    const char *property;             /* property name */
    LnvValue value;                   /* used when token is NULL */
    const char *token;                /* take the value from this token */
    int64_t transition_ns;            /* > 0: animate changes caused by this rule */
    LnvEasing transition_easing;
} LnvStyleSetter;

typedef struct LnvStyleRule {
    const char *widget;               /* class name; NULL = any */
    const char *style_class;          /* NULL = none */
    LnvStates states;                 /* all of them must be set; 0 = none */
    const LnvStyleSetter *setters;
    uint32_t setter_count;
} LnvStyleRule;

typedef uint32_t LnvDensity;
#define LNV_DENSITY_REGULAR 0u
#define LNV_DENSITY_COMPACT 1u
#define LNV_DENSITY_COMFORTABLE 2u

typedef struct LnvThemeDesc {
    uint32_t size;
    LnvTheme *base;                   /* retained; tokens and rules are layered on top of it; NULL = none */
    const LnvThemeToken *tokens;
    uint32_t token_count;
    const LnvStyleRule *rules;
    uint32_t rule_count;
} LnvThemeDesc;

typedef uint32_t LnvBuiltinTheme;
#define LNV_BUILTIN_THEME_LIGHT 0u
#define LNV_BUILTIN_THEME_DARK 1u
#define LNV_BUILTIN_THEME_HIGH_CONTRAST 2u

typedef struct LnvBuiltinThemeOptions {
    uint32_t size;
    LnvColor8 accent;                 /* alpha 0 = the default (not a brand color, BRAND §4.4) */
    LnvDensity density;
} LnvBuiltinThemeOptions;

LNV_API LnvResult lnv_theme_create(LnvContext *ctx, const LnvThemeDesc *desc, LnvTheme **out_theme);           /* [any-thread] */
LNV_API LnvResult lnv_theme_create_builtin(LnvContext *ctx, LnvBuiltinTheme which,
                                           const LnvBuiltinThemeOptions *options, LnvTheme **out_theme);      /* [any-thread] */
LNV_API void lnv_theme_retain(LnvTheme *theme);    /* [any-thread] */
LNV_API void lnv_theme_release(LnvTheme *theme);   /* [any-thread] */
LNV_API LnvResult lnv_theme_token(const LnvTheme *theme, const char *name, LnvValue *out_value);

LNV_API LnvResult lnv_ui_set_theme(LnvUi *ui, LnvTheme *theme);
LNV_API LnvResult lnv_node_set_theme(LnvUi *ui, LnvNode node, LnvTheme *theme);   /* subtree scope; NULL clears */
```

- **规则匹配**（UI 文档 §4）：形式是 `类型 [.类]* [:状态]*`，不支持后代或子代选择器。
- **规则优先级**：先比层级（状态规则 > 类规则 > 类型规则）。同层级内，主题里后出现的规则优先；派生主题的规则优先于基主题的规则。
- **规则里用名字，不用 ID**：主题可以在多个 UI 之间共享，而自定义控件和属性的 ID 在每个 UI 里分配。所以规则里写名字，在主题应用到 UI 时解析一次并缓存。名字不存在、或者类型不匹配的设置项被忽略，并记一次警告日志，不让主题整体失败。
- **令牌**：
  - 值可以是任何值类型；
  - 派生主题可以覆盖基主题的令牌；
  - 设置项引用的令牌在应用时取值。
- **主题作用域**：节点上设的主题作用于整个子树，相当于 UI 文档 §4 的"主题作用域"。局部覆盖令牌的做法是：以当前主题为基，派生一个新主题，再设到这个节点上。
- **密度**：
  - 内置主题按 `density` 生成对应的尺寸令牌：regular 档控件高 28 dp，compact 24 dp，comfortable 36 dp（UI 文档 §4，Gallery 之后微调）；
  - 换密度就是换一个主题。
- **过渡**：
  - 样式规则带了 `transition_ns` 时，因为状态变化而改变的有效值，走动画层从旧值过渡到新值。
  - 本地值的变化不触发过渡，要动画请用 §4.4。
  - 系统开启"减少动画"时，宿主调用 `lnv_anim_driver_set_reduced_motion`；颜色、画刷和不透明度的样式过渡照常运行，其余过渡立即完成（2026-12-28 随 `RFC-0046` §7 修订；此前全部立即完成）。
- **内置主题**：Light、Dark、High Contrast 由 `metadata/themes/*.json` 生成，与控件元数据走同一条管线（§十三）。
- **控件的外观变体走主题**（2026-12-09 修订）：
  - 元数据里表示外观变体的枚举属性（例如 Button 的 `variant`：`primary`/`secondary`/`ghost`/`danger`），由控件自己映射成同名样式类：变体改变时，控件去掉旧类、加上新类；默认值不加类；
  - 背景、边框、前景色这些外观全部由主题里的 `Button.primary`、`Button.primary:hover` 之类的规则给出；控件代码和 `lnv_ui_draw` 不按变体硬编码颜色，也不跳过主题画的背景和边框；
  - 好处：应用的主题能改每一种变体；前景色走继承，按钮里的 Icon、Text 自动跟着变色；
  - 这些类对应用可见（`lnv_node_has_class` 能查到），元数据文档里写明，应用不要手动去掉。

### 九、数据绑定

```c
typedef struct LnvModel LnvModel;
typedef void (*LnvModelChangedFn)(void *user, const char *path);

typedef struct LnvModelVtbl {
    uint32_t size;
    LnvResult (*get)(LnvModel *model, const char *path, LnvValue *out_value);
    LnvResult (*set)(LnvModel *model, const char *path, const LnvValue *value);
    LnvResult (*subscribe)(LnvModel *model, const char *path, LnvModelChangedFn fn, void *user, uint64_t *out_token);
    void (*unsubscribe)(LnvModel *model, uint64_t token);
} LnvModelVtbl;
struct LnvModel { const LnvModelVtbl *vtbl; };   /* embed as the first member of your model */

typedef struct LnvStoreDesc { uint32_t size; uint32_t initial_capacity; } LnvStoreDesc;
LNV_API LnvResult lnv_store_create(LnvContext *ctx, const LnvStoreDesc *desc, LnvStore **out_store);
LNV_API void lnv_store_destroy(LnvStore *store);
LNV_API LnvModel *lnv_store_model(LnvStore *store);
LNV_API LnvResult lnv_store_set(LnvStore *store, const char *path, const LnvValue *value);
/* 2027-01-02: lnv_store_set_bool, _int, _float, _string(store, path, v): the same without a LnvValue, LNV_INLINE. */
LNV_API LnvResult lnv_store_get(LnvStore *store, const char *path, LnvValue *out_value);

typedef uint32_t LnvBindingMode;
#define LNV_BINDING_ONE_WAY 0u        /* model -> property (default) */
#define LNV_BINDING_TWO_WAY 1u        /* and property -> model when the widget changes it */
#define LNV_BINDING_ONE_TIME 2u
typedef LnvResult (*LnvBindingConvertFn)(void *user, const LnvValue *in, LnvValue *out, bool to_model);

typedef struct LnvBindingDesc {
    uint32_t size;
    LnvModel *model;                  /* borrowed; must outlive the binding */
    const char *path;
    LnvBindingMode mode;
    LnvBindingConvertFn convert;      /* NULL = values must already have the property's type */
    void *user;
} LnvBindingDesc;

LNV_API LnvResult lnv_node_bind(LnvUi *ui, LnvNode node, LnvPropId prop, const LnvBindingDesc *desc,
                                LnvSubscription *out_sub);
```

- **路径**（2026-12-09 随 `RFC-0015` 修订）：Phase 2 初版仅支持点分标识符（`user.name`）；Phase 3 由 `RFC-0015` §2.6 正式修订为 `path = ident , { "." , ident | "[" , index , "]" }`（`index` 为 `0` 或不以 `0` 开头的十进制非负整数 `<= INT32_MAX`，每个 `[i]` 计入 16 段上限，总长 ≤ 256 字节）。
- **批处理**（UI 文档 §7）：模型的变更通知只把绑定标成脏，在下一次 `update` 里统一取值并应用。同一路径在一帧里变多次，只取最后的值。
- **双向绑定**：控件因用户操作改了属性（例如 TextField 的 `text`），UI 在同一次分发里调用模型的 `set`。模型因此发回的通知，对同一个绑定忽略一次，防止回声。
- **两边不一样时听谁的**（2026-12-28 补，`KI-361`、`KI-363`、`KI-2002`、`KI-2138`、`KI-2165`）：
  1. 写回模型的是属性**当时**的值，不是进来时的参数：控件在 `property_changed` 里又改了它（例如限制到范围内），模型得到的是改过的值。
  2. 模型的 `set` 失败，或者它在 `set` 期间发了通知而 `get` 得到的值和写进去的不同，说明模型不接受：下一次 `update` 把模型的值送回控件。`get` 也失败就维持原样。
  3. `set` 返回 `LNV_ERR_OUT_OF_MEMORY`（或者拼要写的值时没有内存）不算拒绝：在绑定上记一笔，每次 `update` 用控件当时的值再写，直到写成。其间模型自己变了，以模型为准，不再写。
  4. `update` 正在把模型的值送给控件时，控件因此改了另一个属性，而那个属性的绑定也有新值在等：不写回，等着的值随后送到。用户操作引起的改动不受这一条影响。
  5. 给已有绑定的属性重新绑定：先订阅新的、读到新值并检查类型，再写属性，都成功了才拆旧的。中途任何一步失败，旧绑定和属性都不变。写属性时旧绑定不写回，新模型的值不会写进旧模型。
  6. 绑定时会调用应用的代码（新模型的 `get`、转换函数、控件的 `property_changed`、旧模型的 `unsubscribe`）。在里面又绑定同一个属性，后绑的留下；在里面解除或者清掉属性，就不再绑定，返回 `LNV_OK`。`unsubscribe` 最后调用，那时属性已经归新绑定，在里面写属性会写进新模型。
  7. 模型的值送给控件时（包括刚绑定时），控件在 `property_changed` 里改成了别的值（例如限制到范围内），不写回模型：模型里是应用给的值，等用户或程序下一次改属性才写。
- **转换函数**：`convert` 失败时，这次更新不应用，记一次警告日志，绑定保留。
- **解除**：`lnv_ui_unsubscribe` 解除绑定；`lnv_node_clear` 同样解除。
- **线程**：模型在 UI 的属主线程上使用。其他线程上的数据，用 `lnv_ui_post` 送到属主线程再写模型。
- **`LnvStore`**（2026-12-09 随 `RFC-0015` 修订）：
  - 按路径存值，值拷贝；校验接受上述带 `[index]` 的合法路径；
  - 订阅精确匹配路径，也匹配前缀：`.` 与 `[` 均为段边界（订阅 `user` 会收到 `user.name`，订阅 `tracks` 会收到 `tracks.count` 与 `tracks[3].name`，不会收到 `tracks2`）。集合增删/重排通知协议见 `RFC-0015` §2.6。

### 十、弹出层（同表面覆盖层）

```c
typedef uint32_t LnvPopupPlacement;
#define LNV_POPUP_BELOW 0u
#define LNV_POPUP_ABOVE 1u
#define LNV_POPUP_START 2u            /* left in LTR */
#define LNV_POPUP_END 3u
#define LNV_POPUP_CENTER 4u           /* centered in the viewport (dialogs) */
#define LNV_POPUP_POINTER 5u          /* at the last pointer position (context menus, tooltips) */

#define LNV_POPUP_MODAL 0x1u          /* block input to everything below; focus scope */
#define LNV_POPUP_LIGHT_DISMISS 0x2u  /* close on outside pointer down, Escape, or window focus lost (non-modal) */
#define LNV_POPUP_NO_FOCUS 0x4u       /* do not take focus (tooltips) */

typedef struct LnvPopupDesc {
    uint32_t size;
    LnvNode content;                  /* a detached node; attached to the overlay layer while open */
    LnvNode anchor;                   /* {0} = viewport */
    LnvPopupPlacement placement;
    LnvVec2 offset;                   /* DIP */
    uint32_t flags;
} LnvPopupDesc;

LNV_API LnvResult lnv_ui_open_popup(LnvUi *ui, const LnvPopupDesc *desc);
LNV_API void lnv_ui_close_popup(LnvUi *ui, LnvNode content);     /* the node is detached again, not destroyed */
```

- 覆盖层在根节点之上绘制，按打开顺序叠放。
- **继承来源**：`content` 打开期间没有父节点，但可继承属性（字体、字号、前景色、语言、方向）、主题作用域和 `enabled` 都按"父节点是锚点"来取；没有锚点（或锚点已销毁）时取根节点。这样 RTL 应用里的菜单仍是 RTL，深色面板里的下拉框跟着用深色主题。`hover`、`pressed` 链和事件路由仍在 `content` 处结束，不经过锚点。
- **对齐与书写方向**：`LNV_POPUP_BELOW`、`LNV_POPUP_ABOVE` 对齐锚点的起始边（LTR 对齐左边，RTL 对齐右边），`offset.x` 从该起始边向内偏移（RTL 下向左）；`LNV_POPUP_START`、`LNV_POPUP_END` 在 RTL 下镜像左右侧。
- 放不下时翻到锚点的另一侧，仍放不下时贴着视口边缘。
- 关闭时发 `LNV_UI_EVENT_POPUP_CLOSED`（直接路由，发给 `content`），参数是关闭原因（程序、点击外部、Escape）。
- Tooltip 控件和 `toolTip` 属性用这一套。原生弹出窗口（UI 文档 §10）在 Phase 3 共用同一个接口，由宿主能力决定用哪种。

### 十一、语义树

```c
typedef uint32_t LnvSemanticRole;     /* LNV_ROLE_*: generic, group, window, text, image, button, checkbox,
                                         radio, switch, slider, progress, text_field, scroll_view, tooltip,
                                         link, list (Phase 3), ... (ui.h lists them all) */
typedef struct LnvSemantics {
    LnvSemanticRole role;
    const char *name;                 /* accessible name */
    const char *description;
    const char *value_text;           /* text fields, sliders with formatted values */
    float value, min_value, max_value;   /* NaN = none */
    uint32_t states;                  /* LNV_SEM_STATE_*: checked, mixed, expanded, disabled, read_only,
                                         required, invalid, selected, focused, focusable, hidden */
    uint32_t actions;                 /* LNV_SEM_ACTION_*: click, focus, increment, decrement, set_value,
                                         scroll_into_view, expand, collapse */
    LnvNode labelled_by;
} LnvSemantics;

LNV_API LnvResult lnv_ui_semantics(const LnvUi *ui, LnvNode node, LnvSemantics *out);   /* strings: valid until next update */
LNV_API uint32_t lnv_ui_semantic_children(const LnvUi *ui, LnvNode node, LnvNode *out, uint32_t max);
LNV_API LnvResult lnv_ui_semantic_action(LnvUi *ui, LnvNode node, uint32_t action, const LnvValue *arg);
```

- **派生**：语义树由 UI 树派生。角色为 `generic`、没有名字的节点会被跳过，它的子节点上提一层，所以纯布局容器不出现在语义树里。
- **名字的来源**：按元数据的 `name_from` 取，例如 Button 的 `text`；也可以用 `accessibleName` 属性覆盖。
- **Phase 2 的用途**：语义树先用于测试和以后的 Inspect。`lnv_ui_semantic_action` 让测试能像辅助技术那样操作控件，例如对 Button 执行 `click`、对 Slider 执行 `set_value`。
- **平台桥**：Phase 4，增量事件到时再定。

### 十二、宿主服务

```c
struct LnvUiHostServices {
    uint32_t size;
    void *user;
    LnvResult (*set_clipboard_text)(void *user, const char *utf8);
    LnvResult (*get_clipboard_text)(void *user, LnvStrBuf *out);
    LnvResult (*set_cursor)(void *user, LnvSystemCursor cursor);
    LnvResult (*set_text_input)(void *user, bool enabled, LnvRect caret);   /* viewport DIP; RFC-0002 semantics */
    LnvResult (*open_url)(void *user, const char *url);
    void (*request_frame)(void *user);                                      /* [any-thread] */
};
```

- **可选**：每个成员都可以为 NULL，对应的功能返回 `LNV_ERR_UNSUPPORTED`。
- **`request_frame`**：在 UI 需要宿主"尽快再跑一帧"时调用，例如别的线程 `lnv_ui_post` 了任务。它可能在任意线程上被调用，宿主自己保证线程安全。
- **光标**：悬停节点的 `cursor` 属性（Enum，同 `LnvSystemCursor`）决定光标；捕获期间以捕获节点为准。UI 只在光标变化时调用 `set_cursor`。
- **`LnvSystemCursor` 移到 Core**：这个类型和它的常量从 `platform.h` 移到 `core/event.h`，值不变，`platform.h` 继续可用。原因是 UI 不依赖 Platform（04-modules）。

### 十三、控件元数据格式（UI 文档 §8 定稿）

#### 13.1 文件与字段

`metadata/widgets/<Name>.json`，一个文件一个控件类，按 `metadata/metadata.schema.json`（JSON Schema 2020-12）校验。

| 字段 | 类型 | 必需 | 规则 |
|---|---|---|---|
| `name` | string | 是 | PascalCase，`^[A-Z][A-Za-z0-9]*$`，全局唯一，与文件名一致 |
| `since` | string | 是 | `major.minor` |
| `stability` | enum | 是 | `experimental`、`stable`、`deprecated` |
| `category` | enum | 是 | `layout`、`basic`、`input`、`display`、`container`、`advanced` |
| `summary` | string | 是 | 一句英文，不超过 120 字符 |
| `doc` | string | 否 | 更长的英文说明（Markdown） |
| `base` | string | 否 | 基类名；缺省为 `Control`；`Node` 自己没有基类 |
| `abstract` | bool | 否 | 不能直接创建（`Node`、`Control`） |
| `content` | enum | 是 | `none`、`single`、`multiple` |
| `focusable` | bool | 否 | `focusable` 属性的默认值 |
| `properties` | array | 是 | 见下表；可以为空 |
| `events` | array | 否 | `{ "name": "onX", "args": "LnvXEventArgs" 或 null, "routing": "direct"/"bubble"/"tunnelBubble", "doc" }` |
| `states` | array | 否 | 内置状态名（`hover`、`pressed`、`focused`、`focusVisible`、`disabled`、`checked`、`selected`、`invalid`），或自定义状态名（camelCase） |
| `semantics` | object | 否 | `{ "role": "button", "nameFrom": "text", "valueFrom": "value" }` |
| `studio` | object | 否 | 工具用的数据（图标、面板分组、默认尺寸）；运行时不用，Schema 只检查类型 |
| `examples` | array | 否 | 仓库内的示例路径；文件必须存在 |

属性项：

| 字段 | 类型 | 必需 | 规则 |
|---|---|---|---|
| `name` | string | 是 | camelCase；附加属性写不带前缀的名字，加 `"attached": true`，生成的全名是 `容器名.名字` |
| `type` | enum | 是 | `Bool`、`Int32`、`Float`、`Length`、`Color`、`String`、`Enum`、`Flags`、`Thickness`、`CornerRadii`、`Size`、`Point`、`Transform2D`、`ImageRef`、`Brush`、`Duration`、`Easing`、`NodeRef`、`CommandRef`、`Tracks` |
| `default` | 依类型 | 是 | 文字写法见 13.2；`ImageRef`、`NodeRef`、`CommandRef` 只能是 `null` |
| `values` | array | Enum/Flags 必需 | camelCase 名字；Flags 最多 32 个 |
| `min`、`max` | number | 否 | 数值类型 |
| `affects` | array | 否 | `measure`、`arrange`、`render`、`semantics` 的子集 |
| `inherits`、`bindable`、`animatable`、`attached` | bool | 否 | 默认 `false`；`animatable` 只允许 §4.4 列出的类型 |
| `since`、`deprecated`、`doc` | — | 否 | 同控件级 |

UI 文档 §8 的示例按本表改两处：`base` 用 `Control`；属性名和状态名统一用 camelCase。

#### 13.2 字面量写法

| 类型 | 写法 |
|---|---|
| Length | `12`（dp）、`"12dp"`、`"3px"`、`"50%"`、`"1.5em"`、`"auto"`、`"fill"`、`"2*"` |
| Color | `"#RRGGBB"` 或 `"#RRGGBBAA"` |
| Thickness | 一个数字（四边相同）或 `[左, 上, 右, 下]` |
| CornerRadii | 一个数字或 `[左上, 右上, 右下, 左下]` |
| Size、Point | `[x, y]` |
| Duration | `"150ms"`、`"1.5s"` |
| Easing | `"linear"`、`"standard"` 等 RFC-0010 的预设名，或 `"cubic-bezier(x1, y1, x2, y2)"` |
| Brush | `"#RRGGBBAA"` 或 `{ "linear": [[x0,y0],[x1,y1]], "stops": [[offset, "#color"], ...] }` |
| Tracks | 字符串 `"auto 1* 2* 120"` |
| Transform2D | `[a, b, c, d, tx, ty]` |

#### 13.3 ID 分配与生成物

- **ID 登记表**：`metadata/ids.json` 记录每个控件类、属性、事件、状态的数字 ID。
  - metagen 只追加新名字，**从不重排、从不复用**，删掉的名字也保留它的 ID；
  - 这样内置 ID 跨版本稳定，可以写进二进制布局文件（Phase 3）；
  - 类、属性、事件的 ID 范围都是 1–0xFFFF，自定义从 0x10000 起。
- **主题**：`metadata/themes/*.json` 写令牌和规则，格式由 metagen 定，Schema 一起生成。
- **生成物**（全部入库，由 `tools/checks/generated.json` 核对）：
  - `include/lunivect/ui_widgets.h`：`LNV_WIDGET_*`、`LNV_PROP_*`（全大写下划线，例如 `minWidth` → `LNV_PROP_MIN_WIDTH`，`Grid.row` → `LNV_PROP_GRID_ROW`）、`LNV_UI_EVENT_*`（`onClick` → `LNV_UI_EVENT_CLICK`）、每个控件一个注册函数的声明；
  - `src/ui/generated/widget_tables.c`：每个控件的 `LnvWidgetClassDesc` 数据（不含回调；回调由 `src/ui/widgets/` 里手写的代码提供，按名字链接）；
  - `src/ui/generated/builtin_themes.c`；
  - `schemas/widgets.schema.json`、`properties.schema.json`、`events.schema.json`（给 Layout、Studio、LSP 用）；
  - `docs/api/widgets/<Name>.md`；
  - 给 T2-AI-01 的中间数据。
- **校验**（T2-META-01 的验收）：以下情况都会被拒，每条规则都要有"故意违规"的自测：
  - 未知字段、未知类型；
  - 名字重复；
  - 同名属性类型不一致；
  - 默认值超出 `min`/`max`，或不在 `values` 里；
  - `animatable` 用在不支持的类型上；
  - 基类不存在，或继承成环；
  - 示例文件不存在。
- **fuzz**：metagen 是 Python 工具，不进运行时，所以不需要 libFuzzer 目标。它的解析器用随机变异的输入做冒烟测试（不引入新的 Python 依赖），放在 `tools/` 的测试里。运行时不解析元数据 JSON，没有可 fuzz 的面。

### 十四、上限与资源

```c
#define LNV_UI_MAX_NODES (1u << 20)           /* per UI */
#define LNV_UI_MAX_DEPTH 256u
#define LNV_UI_MAX_STRING_BYTES (16u << 20)   /* same as LNV_TEXT_MAX_LAYOUT_BYTES */
#define LNV_UI_MAX_CUSTOM_WIDGETS 4096u
#define LNV_UI_MAX_CLASS_PROPERTIES 256u
#define LNV_UI_MAX_QUEUED_EVENTS 65536u       /* pending input events per frame */
#define LNV_UI_MAX_POSTED_TASKS 65536u
#define LNV_UI_MAX_BINDING_PATH 256u
#define LNV_THEME_MAX_RULES 65535u
#define LNV_THEME_MAX_TOKENS 65535u
```

- 超出上限时返回 `LNV_ERR_LIMIT_EXCEEDED`，状态不变。事件队列满时，后来的事件被丢弃，并计数和记一次警告；但指针抬起和取消事件总会保留，免得捕获卡住。
- **稳态零堆分配**：
  - 树结构和属性集合不变时，`begin_frame`、`push_event`、`update`、`draw` 不分配堆内存；
  - 悬停、按下、焦点变化、样式过渡和滚动也一样；
  - 文本内容变化可以分配。
- **测试**：用 Core 的计数分配器证明（任务书通用规则 8）。

### 十五、App 与 Platform 增补

#### 15.1 App 承载 UI

```c
/* LnvWindowDesc: new trailing member (its flags are LNV_PLATFORM_WINDOW_*; custom chrome uses
 * LNV_PLATFORM_WINDOW_CUSTOM_CHROME, 15.2) */
/*   bool ui;                  App creates an LnvUi for this window                                    */

/* LnvAppDesc: new trailing members */
/*   LnvTheme *theme;          retained; NULL = follow the system light/dark preference (built-in themes) */
/*   LnvBuiltinThemeOptions theme_options;   accent and density for the built-in themes                    */

LNV_API LnvUi *lnv_window_ui(const LnvWindow *window);         /* NULL unless LnvWindowDesc::ui */
LNV_API LnvRender2D *lnv_app_render2d(LnvApp *app);             /* created with the first UI window; one per device */
LNV_API LnvTextEngine *lnv_app_text_engine(LnvApp *app);        /* created with the first UI window */
LNV_API LnvResult lnv_app_set_theme(LnvApp *app, LnvTheme *theme);   /* all UI windows; NULL = follow the system */
```

带 UI 的窗口，App 在 RFC-0003 的循环里增加以下处理：

1. **事件**：平台事件先交给应用的 `event` 回调。回调返回 `false` 时，App 把带这个窗口 id 的事件 `lnv_ui_push_event` 给该窗口的 UI；`window_id` 为 0 的事件（例如 `THEME_CHANGED`）发给所有 UI。
2. **帧**：
   - 调用 `lnv_ui_begin_frame`，其中 `time_ns` 取 `LnvAppFrame::present_time_ns`，尺寸取窗口的 DIP 尺寸，`content_scale` 取 `LnvAppFrame::scale`；
   - 然后调用 `lnv_ui_update`；
   - 渲染时，先调用应用的 `frame` 回调（可选，例如画 3D 底层），再在同一个后台缓冲上 `lnv_render2d_begin`，最后 `lnv_ui_draw`。
   - 后台缓冲的处理方式：应用提供了 `frame` 回调时用 `LOAD`；否则用 `CLEAR`，清成主题令牌 `window.background` 的颜色。
3. **调度**：
   - 窗口需要渲染的条件，在 RFC-0003 的基础上加一条：`lnv_ui_needs_frame` 返回 `true`。
   - 所有窗口都不需要时，`lnv_platform_wait_event` 的超时取各 UI 截止时刻的最小值减去当前时刻；没有截止时刻时无限等待（B-IDLE）。
   - `frame` 回调返回 `true` 的旧语义保留。
4. **宿主服务**由 App 实现：
   - 剪贴板、光标、文本输入转给该窗口的平台窗口；
   - `open_url` 转给 `lnv_platform_open_url`（15.3）；
   - `request_frame` 设一个原子标志，再调用 `lnv_app_wake`（任意线程安全）。
5. **主题**：
   - `theme` 为 NULL 时，App 按 `lnv_platform_system_theme` 选内置的 Light 或 Dark，收到 `THEME_CHANGED` 后重新选；
   - High Contrast 要等 Platform 能查询系统设置，见未决问题。
6. **设备丢失**：收到 `GPU_DEVICE_RESTORED` 后，App 对每个 UI 调用 `lnv_ui_invalidate`。
7. **生命周期**：
   - 窗口销毁时先销毁它的 UI；
   - App 在销毁最后一个 UI 之后，再销毁 `LnvRender2D` 和 `LnvTextEngine`；
   - 文本引擎用 App 的 Context，带系统字体。

#### 15.2 自定义标题栏（ADR-0004 决策 6）

```c
/* core/event.h (shared by UI and Platform; UI does not depend on Platform) */
typedef uint32_t LnvWindowHit;
#define LNV_WINDOW_HIT_CLIENT 0u
#define LNV_WINDOW_HIT_CAPTION 1u
#define LNV_WINDOW_HIT_MINIMIZE 2u
#define LNV_WINDOW_HIT_MAXIMIZE 3u
#define LNV_WINDOW_HIT_CLOSE 4u

/* platform.h */
#define LNV_PLATFORM_WINDOW_CUSTOM_CHROME 0x10u   /* no system title bar; hit test decides caption and buttons */
/* Called on the platform thread from inside the OS hit test: must be fast and must not pump events. */
typedef LnvWindowHit (*LnvPlatformHitTestFn)(void *user, uint32_t window_id, float x_dip, float y_dip);
LNV_API LnvResult lnv_platform_window_set_hit_test(LnvPlatformWindow *window, LnvPlatformHitTestFn fn, void *user);

/* ui.h: the windowChrome region under `point` (viewport DIP), from the last layout. */
LNV_API LnvWindowHit lnv_ui_window_hit_test(const LnvUi *ui, LnvVec2 point);
```

- **职责划分**：标题栏和按钮的位置由 UI 决定，也就是节点的 `windowChrome` 属性；Platform 只负责把它交给操作系统。缩放边框由 Platform 自己判定，不经过回调。
- **App 的接法**：窗口的 `flags` 带 `LNV_PLATFORM_WINDOW_CUSTOM_CHROME`、且 `ui` 为真时，App 安装回调，回调里调用 `lnv_ui_window_hit_test`。
- **命中规则**：`lnv_ui_window_hit_test` 找到最上层的 `windowChrome` 不为 `none` 的节点。如果其上有可命中的普通控件（例如标题栏里的搜索框），返回 `CLIENT`。
  - 具体做法（2026-12-09 补充）：从命中节点沿祖先链向上，逐个检查：先看 `windowChrome`，不为 `none` 就返回它的值；再看是否可聚焦，可聚焦（普通控件）就返回 `CLIENT`；到根节点仍没有结果就返回 `CLIENT`；
  - 所以标题栏里的标题文字、图标这类纯展示节点不挡拖动；搜索框挡；最小化、最大化、关闭按钮自己带 `windowChrome`，按按钮区处理；
  - 命中落在弹出层里时一律返回 `CLIENT`。
- **各平台的实现**（新任务 T2-PLAT-03）：
  - Windows 按 ADR-0004 决策 6 做：给 SDL 的 HWND 加子类，处理 `WM_NCCALCSIZE` 和 `WM_NCHITTEST`，按钮返回 `HTMINBUTTON`/`HTMAXBUTTON`/`HTCLOSE`，所以贴靠布局可用；
  - Linux 和 macOS 用 `SDL_SetWindowHitTest`：`CAPTION` 对应 `DRAGGABLE`，按钮区按 `CLIENT` 处理，由控件自己执行最小化、最大化和关闭；
  - 平台不支持时，`lnv_platform_window_set_hit_test` 返回 `LNV_ERR_UNSUPPORTED`，窗口退回系统标题栏。
- **按钮的动作**：按钮控件通过窗口命令执行最小化、最大化和关闭。App 预先注册三个全局命令（`window.minimize`、`window.maximize`、`window.close`），UI 里的按钮用 `command` 属性绑定它们。这三个命令用到下面的 Platform 函数（2026-12-08 修订：初版漏了它们）：

  ```c
  LNV_API LnvResult lnv_platform_window_minimize(LnvPlatformWindow *window);   /* @thread platform thread */
  LNV_API LnvResult lnv_platform_window_maximize(LnvPlatformWindow *window);
  LNV_API LnvResult lnv_platform_window_restore(LnvPlatformWindow *window);    /* from minimized or maximized */
  LNV_API bool lnv_platform_window_is_maximized(const LnvPlatformWindow *window);
  ```

  - SDL3 后端分别用 `SDL_MinimizeWindow`、`SDL_MaximizeWindow`、`SDL_RestoreWindow` 和 `SDL_WINDOW_MAXIMIZED` 标志；状态变化照旧通过 `WINDOW_MINIMIZED`/`MAXIMIZED`/`RESTORED` 事件报告。host 后端返回 `LNV_ERR_UNSUPPORTED`（`is_maximized` 返回 `false`）。
  - `window.maximize` 在已最大化时还原；`window.close` 不直接销毁窗口，而是走与 `WINDOW_CLOSE_REQUESTED` 相同的路径，应用的 `event` 回调可以拦下。
- **Windows 上按钮区的指针**：`HTMINBUTTON`/`HTMAXBUTTON`/`HTCLOSE` 上的非客户区指针移动和按键，转成普通的 `POINTER_*` 事件交给 UI（系统默认的按钮处理被屏蔽），这样 UI 能显示悬停和按下状态、执行命令。指针离开按钮区时，如果不是进入客户区，要发 `WINDOW_POINTER_LEAVE`，否则悬停状态会卡住。

#### 15.3 Platform：打开 URL

```c
/* Open a URL (http, https, mailto) with the system handler. @thread platform thread */
LNV_API LnvResult lnv_platform_open_url(LnvPlatform *platform, const char *url);
```

- **SDL3 后端**：用 `SDL_OpenURL`。
- **host 后端**：没有这个函数对应的宿主服务，返回 `LNV_ERR_UNSUPPORTED`。
- **限制**：URL 必须是合法的 UTF-8，最长 8 KiB，不含控制字符；只放行 `http`、`https`、`mailto`。
- **不放行 `file:`**（2026-12-08 修订，初版放行了它）：在 Windows 上，`SDL_OpenURL` 走 ShellExecute，`file:` 指向可执行文件时会直接运行它，指向 UNC 路径（`file://server/share/...`）时会向外发送 NTLM 凭据。应用显示不可信内容（例如 Markdown 里的链接）时，这就是一个漏洞。打开本地文件或在文件管理器里显示，以后另设专门的函数，按路径校验（Phase 3 按需）。

### 十六、实现分工

| 任务 | 内容 | 依赖 |
|---|---|---|
| T2-PLAT-03（新） | Core：`LnvSystemCursor` 移到 `core/event.h`，新增 `LnvWindowHit`；Platform：`lnv_platform_open_url`、`LNV_PLATFORM_WINDOW_CUSTOM_CHROME`、`lnv_platform_window_set_hit_test`（Windows 子类，其他平台用 SDL 命中测试）、窗口的最小化/最大化/还原/查询（2026-12-08 修订），后端 SPI 的可选成员 | 本 RFC；可以立即开始 |
| T2-META-01 | §十三 | 本 RFC；可以立即开始 |
| T2-UI-01 | §一–§十二、§十四 | META-01；Core 的两处类型先由 PLAT-03 合入 |
| T2-UI-02 | Phase 2 控件，按 §六 注册，元数据按 §十三 | UI-01 |
| T2-APP-02 | §十五.1；三个窗口命令；标题栏回调的接法 | UI-01、PLAT-03 |

T2-UI-01 建议拆成 5 个 PR，按顺序：
1. 节点树、属性系统、动画层；
2. 样式与主题；
3. 布局；
4. 事件、焦点、命令、手势；
5. 数据绑定、弹出层、语义树。

## 兼容性

- **新模块**：`Lunivect::UI`，依赖 Core、Render2D、Text、Animation（04-modules），由 `LNV_ENABLE_UI` 控制。
- **新头文件**：`ui.h`、生成的 `ui_widgets.h`；`lunivect.h` 在 UI 打开时包含它们。
- **Core**：
  - `LnvSystemCursor` 及其常量从 `platform.h` 移到 `core/event.h`，值不变；
  - 新增 `LnvWindowHit`。
  - 源码层面兼容：包含 `platform.h` 的代码照常编译。
- **Platform**（修订 RFC-0002）：新增 `LNV_PLATFORM_WINDOW_CUSTOM_CHROME`、`lnv_platform_window_set_hit_test`、`lnv_platform_open_url`，以及 `lnv_platform_window_minimize`/`maximize`/`restore`/`is_maximized`。后端 SPI 末尾增加对应的可选成员。
- **App**（修订 RFC-0003）：
  - `LnvWindowDesc` 末尾新增 `ui`；
  - `LnvAppDesc` 末尾新增 `theme`、`theme_options`；
  - 新增四个函数。
  - `ui` 为假的窗口行为不变。
- **文档修订**：
  - 07-memory 的句柄标签表：Render2D 用 0x30–0x37，UI 用 0x38–0x3F；
  - API 约定文档里 `lnv_node_set_text(node, ...)` 一类的示例，在 T2-UI-01 合并时按本 RFC 改为带 `ui` 的形式。
- **稳定性**：所有新声明标 `@stability experimental`。

## 备选方案

| 方案 | 为何未选 |
|---|---|
| 节点函数只传 `LnvNode`，靠句柄找回 UI | 要么需要进程级的全局表（违反 ADR-0007 决策 1），要么把 UI 编号塞进句柄，挤占代数位，削弱失效检测 |
| 运行时注册控件时解析元数据 JSON（UI 文档 §12 草图） | 运行时多一个解析器（体积、攻击面、fuzz 负担）；单一真相来源已由 metagen 生成 C 表保证 |
| 主题规则用类 ID 和属性 ID | 自定义控件的 ID 在每个 UI 里分配，主题却要跨 UI 共享；在应用主题时按名字解析一次，代价很小 |
| 每帧缓存子树显示列表（UI 文档 §2） | Render2D 没有保留的显示列表；Phase 2 不画脏区（任务书 §7）。静止时根本不画，已满足 B-IDLE。等 BENCH-02 有数据再决定 |
| 弹出层直接用原生窗口 | 嵌入模式和移动端做不到；Phase 2 先做同表面覆盖层，接口按两种实现共用来设计 |
| 自定义标题栏由 Platform 读 UI 的节点 | Platform 不能依赖 UI；用回调把命中测试交给 App，再由 App 接到 UI |
| 提供完整的绑定表达式语言 | 属于 Layout（Phase 3，Layout 文档 §6）；Phase 2 用路径加可选的转换函数 |

## 测试计划

- **T2-META-01**：
  - Schema 自测：每条规则一个故意违规的样例；
  - 生成物一致性：改了元数据却不重新生成，CI 失败；
  - ID 登记表只追加：删除或重排名字时检查失败。
- **T2-UI-01**（任务书已列的项之外，补充）：
  - 属性优先级：8 种来源两两组合，以及"本地值与绑定值后写者生效"；
  - 动画层：结束后回落到下一层；样式过渡；减少动画时立即完成；
  - 布局：每种容器、每种单位、取整、RTL 镜像、`shared_group`、跨轨道分配；
  - 事件：隧道、目标、冒泡的顺序；`handled` 与 `HANDLED_TOO`；捕获；悬停；回调里销毁节点；
  - 焦点：`tabIndex` 与文档顺序、焦点作用域、模态弹出层、方向键导航、焦点可见；
  - 命令：作用域匹配；`LNV_MOD_PRIMARY` 在各平台的显示文字；
  - 手势：拖动阈值取消点击；长按截止时间进入 `needs_frame`；
  - 绑定：批处理（同一路径一帧多次变化只应用一次）；双向绑定无回声；转换失败；
  - 语义：派生规则；对 Button 执行 `click` 动作；
  - 上限：每个上限触发 `LIMIT_EXCEEDED`，事件队列满时保留抬起事件；
  - 稳态零分配：悬停、过渡、滚动；
  - 树操作的随机性质测试；1 万节点的测量和排列计时写入基准报告。
- **T2-APP-02**：
  - `conformance.app` 的 UI 用例：点击、键盘、DPI 变化后重新布局、空闲时零帧、截止时刻唤醒、`request_frame` 跨线程唤醒；
  - "嵌入 UI"配置（`tests/configs/`）：不链接 Platform 和 App，由测试扮演宿主跑帧协议。
- **T2-PLAT-03**：
  - Windows：注入 `WM_NCHITTEST`，核对返回值；
  - 负责人在正式版 Windows 11 上验收贴靠布局（ADR-0004 决策 8）。

## 未决问题

- **列表数据源与虚拟化**：Phase 3，随 ListView 定 `LnvListSource`。
- **Layout 的处理器注册和绑定表达式**：Phase 3，随 Layout 的 RFC。
- **High Contrast 跟随系统**：需要 Platform 能查询系统的高对比度设置（Windows `SPI_GETHIGHCONTRAST`、macOS 的"增强对比度"）。Phase 2 只能由应用显式选择这个主题。
- **子树显示列表缓存与脏区重绘**：等 T2-BENCH-02 的 Gallery 数据。
- **编辑器级文本输入**：如果需要"整块输入区域 + 光标偏移"这样更细的输入法接口，在 Phase 3 的 TextArea 和 CodeEditor 时修订。KI-047 那次修订已经把现有 `caret` 的语义写清楚了。

## 修订

- 2026-12-08：初版，Accepted。
- 2026-12-08（审查 PR #80 后）：
  - `lnv_platform_open_url` 不再放行 `file:`（Windows 上会运行可执行文件、泄露 NTLM 凭据）；
  - 补上窗口命令要用的 `lnv_platform_window_minimize`/`maximize`/`restore`/`is_maximized`；
  - 写明 Windows 按钮区的指针事件和离开时的 `WINDOW_POINTER_LEAVE`；
  - `maxWidth`/`maxHeight` 的默认值写成 `auto`（不限），与 PR #81 的元数据一致。
- 2026-12-09（审查 PR #86 后）：§7.2 写明 `hover`、`pressed` 设在命中节点和它的所有祖先上，`POINTER_ENTER`/`POINTER_LEAVE` 对悬停链上进出的每个节点各发一次。
- 2026-12-09（审查 PR #88 后）：§10 写明弹出层内容的继承来源是锚点（没有锚点时是根节点）；§15.2 写明 `lnv_ui_window_hit_test` 沿祖先链的判定顺序，纯展示节点不挡标题栏拖动。
- 2026-12-09（审查 PR #89 后）：§7.4 新增 `lnv_ui_find_command`，按名字查找命令，可见范围同快捷键匹配。§15.2 要求 App 预先注册窗口命令，但初版没给 C 代码拿到这些句柄的办法。
- 2026-12-09（T2-UI-02 PR 3 开工前，Neon 提出的三处缺口，审查 PR #91 时一并决定）：
  - §二：`LnvUiDesc` 末尾加 `fonts`，并新增 `lnv_ui_set_fonts`。应用要内嵌字体；macOS、Android 还没有系统字体发现，含文字控件的 Golden 需要确定的字体；
  - §二：新增 `lnv_node_invalidate_render`，给 Canvas 和画应用数据的自定义控件请求重画；
  - §六：新增 Canvas 的绘制回调 `lnv_ui_canvas_set_draw`；
  - §八：控件的外观变体（Button 的 `variant`）映射成样式类，由主题规则给出外观。PR #91 在 `lnv_ui_draw` 里对 Button 特判、在控件代码里硬编码变体颜色，应用的主题改不了；
  - RFC-0007 同日新增 `lnv_render2d_image_size`，供 `Image` 控件使用。
- 2026-12-09（审查 PR #95、#96 后）：§4.2 附加属性可以设在任何节点上，只在父节点的类声明它时生效，换父节点时保留。初版要求先挂到容器上再设，"创建 → 设属性 → 挂上去"会失败。
- 2026-12-09（随 `RFC-0015` PR #112 修订）：§九路径文法扩展为支持数组下标段 `path = ident , { "." , ident | "[" , index , "]" }`（`index` 为 `0` 或无前导零的 `<= INT32_MAX` 十进制数，每个 `[i]` 计 1 段，仍受 16 段与 256 字节上限约束），`LnvStore` 校验与前缀通知同时以 `.` 和 `[` 为段边界（订阅 `tracks` 收到 `tracks.count` 与 `tracks[3].name`，不收到 `tracks2`），并定义 `Repeat` 集合变更通知协议；由 `T3-LAY-03` 落地并补齐测试。
