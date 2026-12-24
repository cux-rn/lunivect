# RFC-0040 · 控件级拖放与延迟提供的剪贴板

- **状态**：Draft（2026-12-24，Claude）
- **任务**：`T5-REF-01`；为 `T5-UI-07` 剩下的面板拖动提供底层
- **关联文档**：`docs/api/01-c-api-conventions.md`、`docs/architecture/07-memory-and-lifetime.md`、`08-threading.md`、`RFC-0014`（列表）、`RFC-0023` §2.7.1（多视口）、`RFC-0025` §8（触摸）、`RFC-0026` §3–§4（剪贴板、对外拖放）、`RFC-0039` §6–§7（URL、文件类型）、`docs/decisions/2026-12-24-formatters-only-read.md`、`KI-185`
- **修改已有决定**：`RFC-0026` 的 OQ-3（1.0 不提供延迟回调）和 §4.1 的“互斥”，`RFC-0023` §2.7.1 第 6 条。见 §16。

标着“实测”的是 2026-12-24 在 Windows 11（10.0.26300）上用小程序测的，程序跑在自己新建的窗口站里：[窗口站各有各的剪贴板，只有 `WinSta0` 收得到用户输入](https://learn.microsoft.com/en-us/windows/win32/winstation/window-stations)，所以不碰用户的剪贴板和桌面。“SDL”指 `third_party/SDL3`（3.4.22）的源码。标着“没有核实”的只是推断，实现那一步要先写测试；其中要在真实桌面上测的列在 §16.2。

---

## 1. 现状

| 能力 | 仓库里已有 | 缺什么 |
|---|---|---|
| 控件之间拖放 | 手势事件 `onDragStart/Move/End`（`ui_events.c`），阈值鼠标 4 DIP、触摸 8 DIP | 拖着“内容”的概念、放置目标、预览、边缘滚动 |
| 列表重排 | 只有 `TableView` 的列头 | `ListView`、`TreeView`、`TabView` 和表格的行都没有。按下已选中的行会立刻变成单选，多行根本拖不动 |
| 从别的程序拖进来 | `LNV_EVENT_DROP_*`：位置、文件、文字 | 不知道是什么类型，不能拒绝，不能选动作；界面层（`LnvUi`）完全不处理 |
| 拖到别的程序 | `lnv_platform_start_drag`，四个桌面平台（`src/platform/drag_out*`，约 7100 行） | 内容必须先全部准备好；和控件没有关系；拖动期间 Windows 上不画新的帧 |
| 剪贴板 | 多种格式，立即复制（`lnv_platform_clipboard_set_data`） | 复制时就要生成每一种格式；读别的程序的大数据会卡住界面 |

SDL 的拖入帮不上更多忙，四个平台都一样：

| | SDL 的做法 | 出处 |
|---|---|---|
| Windows | 有 `IDropTarget`，但不管落在哪里都回答 `DROPEFFECT_COPY`；文字按行拆成多个事件 | `video/windows/SDL_windowswindow.c:1771–2175` |
| macOS | 固定回答复制；只登记文件和文字 | `video/cocoa/SDL_cocoawindow.m:164–325` |
| X11 | 固定回答 `XdndActionCopy`；进入时就选定一种类型 | `video/x11/SDL_x11events.c:1763–1853` |
| Wayland | 固定 `COPY`；只认文件和文字；每段数据最多等 14 ms，慢的来源会被截断 | `video/wayland/SDL_waylandevents.c:2587–3021`、`SDL_waylanddatamanager.c:46` |

所以拖入要自己接收。拖出的代码已经有一半：COM 对象、XDND 的 INCR 发送、Wayland 自己的 `wl_data_device` 都在，本文沿用并补上另一半。

查代码时发现两个现有的错误，本文的设计顺带改掉：

- **Windows 上拖出文件并“移动”时，来源可能重复删除**。资源管理器移动文件用的是[“优化的移动”](https://learn.microsoft.com/en-us/windows/win32/shell/datascenarios#handling-optimized-move-operations)：它自己搬走，并用 `CFSTR_PERFORMEDDROPEFFECT` 告诉来源不要再删。`drag_out_win32.c` 把这个值存下来了，但结束时没有看，应用无从得知。
- **X11 上读剪贴板超过 1 秒，SDL 会把用户的剪贴板清空**（`SDL_x11clipboard.c:127–145`：超时后用空文字抢走所有权）。SDL 也不会分段发送大数据（`SDL_x11events.c:891` 的 `FIXME`）。

## 2. 总体做法

### 2.1 一次拖动

```
                      没有人提供内容 → 仍是普通手势（onDragStart… / onLongPress）
                     ↑
 空闲 ──按下──▶ 按住 ──超过阈值（鼠标、笔）或长按（触摸）──▶ 问来源：onDragPrepare
                                                             │ lnv_ui_start_drag
                                                             ▼
        ┌────────────────────────── 界面内拖动 ───────────────────────────┐
        │ 每次移动：onDragOver 问目标 → 高亮、插入线、边缘滚动、停留展开  │
        └──┬──────────────────────┬──────────────────────────┬────────────┘
     松开  │     Esc、失去捕获、  │     指针离开窗口，         │
           │     来源被销毁       │     并且内容可以带出去     ▼
           ▼                      │                   系统拖动（OLE、AppKit、XDND、Wayland）
     目标：onDrop                 │                    经过本程序的窗口：同样的 onDragOver / onDrop
           │                      │                    经过别的程序：由那个程序决定
           ▼                      ▼                          │ 系统报告结果
     来源：onDragFinish ◀─────────┴──────────────────────────┘
```

别的程序拖进来时没有左边一半，直接从 `onDragOver` 开始。应用写的 `dropTypes` 和 `onDrop` 不区分内容来自哪里。

- **先在界面内拖，离开窗口才交给系统。** 列表重排、标签换位这些最常见的拖动从不离开窗口：没有模态循环，预览是活的控件，测试只要合成的指针事件。交出去之后就不再收回，指针回到自己的窗口也由系统送事件，平台认出这是自己的拖动，直接用原来的对象，不经过序列化。
- **不选“一开始就交给系统”**（Qt 的做法）：Windows 上 `DoDragDrop` 会占住线程，触摸和 Android 用不了，而且每次重排都要先截图等 GPU 读回。
- **不选“应用自己找鼠标下的窗口”**（`RFC-0023` §2.7.1 第 6 条）：别的程序的窗口可能盖在上面，Wayland 没有全局坐标，DPI 要自己换算。系统拖动本来就解决了这些。
- 指针由拖动会话持有，不由被按下的那一行持有。来源行滚出屏幕、被回收、重新绑定都不影响。

### 2.2 谁负责什么

**目标只管加进来，来源只管删掉。** `onDrop` 里把内容插入自己的数据；`onDragFinish` 里如果 `remove_source` 为真就删掉原来的。同一个列表内的重排只有 `onDrop`，不会再叫来源删除。这样在控件之间、窗口之间、程序之间都是同一段代码。

### 2.3 放在哪里

| 位置 | 内容 |
|---|---|
| `lunivect/core/transfer.h`（新） | `LnvDataOffer`、`LnvDropInput`、`LnvDropReply`：平台和界面都要用，两个模块互不依赖，所以放在 Core |
| `lunivect/ui_drag.h`（新） | 事件参数、`lnv_ui_start_drag` 等（§3、§4、§5） |
| `lunivect/ui.h` | 事件号、两个状态位、`LnvWidgetCallbacks` 末尾两个可选回调 |
| `lunivect/platform.h` | 接收拖入、`LnvDragDesc` 末尾两个字段、延迟的剪贴板（§6、§7） |
| `lunivect/app.h` | `lnv_app_enable_drag_drop` |

不加第三方依赖，不加模块依赖边，不加 `LnvEvent` 类型；`LnvEvent` 仍是 72 字节。全部 `@stability experimental`。本文把同类函数的注释合成一段，头文件里每个函数各写一份。

### 2.4 打开

```c
/**
 * Turn on drag and drop for every window of the application, also windows created later: between controls,
 * between windows, and with other programs where the platform can do it. Call once, before or after creating windows.
 * Programs that never call it (or lnv_ui_enable_drag_drop) do not contain the code.
 * LNV_EVENT_DROP_* events keep arriving as before.
 * @thread main-thread
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD. A platform that cannot
 *         exchange drags with other programs is not an error; see lnv_platform_caps.
 * @ownership Borrows `app`.
 * @stability experimental
 */
LNV_API LnvResult lnv_app_enable_drag_drop(LnvApp *app);
```

只要窗口内的拖动（例如嵌入式宿主），用 §6.5 的 `lnv_ui_enable_drag_drop`，那样连平台的代码也不会链接进来。

## 3. 拖动来源

### 3.1 内容

```c
/* lunivect/core/transfer.h */

#define LNV_TRANSFER_MAX_TYPES    64u                    /* more types than this: the first 64 count */
#define LNV_TRANSFER_MAX_TYPE_LEN 128u
#define LNV_TRANSFER_MAX_BYTES    (64u * 1024u * 1024u)  /* one content */

/**
 * Content that is made when somebody asks for it. Used for the clipboard and for dragging.
 * `types` are MIME types, best first. Two have a meaning on every platform:
 *   "text/plain"    UTF-8 text
 *   "text/uri-list" files, as file: URLs separated by CRLF (RFC 2483)
 * Other types reach other programs under the name the platform uses (RFC-0026 §3.2) or under their own name.
 * `provide` appends the content of one type to `out`. It runs on the platform thread, possibly in the middle of
 * an event of the application: it may read application data, but not change the UI, the clipboard or a drag, and not
 * wait for the user. It may run several times or never. After a failure the receiver gets nothing for that type.
 * `release` (optional) runs exactly once, when nobody can ask any more.
 * @stability experimental
 */
typedef struct LnvDataOffer {
    uint32_t size;
    uint32_t type_count;
    const char *const *types;
    LnvResult (*provide)(void *user, const char *type, LnvStrBuf *out);
    void (*release)(void *user);
    void *user;
} LnvDataOffer;

LNV_INLINE LnvDataOffer lnv_data_offer_default(void)
{
    LnvDataOffer o;
    o.size = (uint32_t)sizeof(LnvDataOffer);
    o.type_count = 0u;
    o.types = NULL;
    o.provide = NULL;
    o.release = NULL;
    o.user = NULL;
    return o;
}
```

接收 `LnvDataOffer` 的函数都遵守同一条规则：返回 `LNV_OK` 就接管它，以后由框架调用 `release`；返回错误则没有接管，`release` 不会被调用。`types` 数组和字符串在调用时复制。

`text/uri-list` 也可以延迟：`provide` 里才把压缩包里的文件解到临时文件夹。这代替了各平台不一样的“虚拟文件”机制（`CFSTR_FILECONTENTS`、`NSFilePromiseProvider`），第一版不做那些。资源管理器会不会在松手之前就来要文件列表，没有核实（§16.2）。

### 3.2 开始拖动

```c
/* lunivect/ui_drag.h */

typedef uint32_t LnvUiDragFlags;
#define LNV_UI_DRAG_STAY_INSIDE 0x1u   /* never leaves this LnvUi: no system drag */
#define LNV_UI_DRAG_NO_PREVIEW  0x2u

/** Rows [first, first + count) of a list. @stability experimental */
typedef struct LnvListRange {
    uint32_t first;
    uint32_t count;
} LnvListRange;

/**
 * The rows that are being dragged. A ListView or TableView fills `ranges` (ascending, not touching), a TreeView fills
 * `ids` (without items whose parent is dragged too), a TabView one range. Borrowed for the duration of the event.
 * @stability experimental
 */
typedef struct LnvDragItems {
    LnvUi *ui;                         /* with `list`: the list they come from; NULL: no rows are dragged */
    LnvNode list;
    uint32_t count;                    /* rows or ids in total */
    uint32_t range_count;
    const LnvListRange *ranges;
    const uint64_t *ids;               /* `count` ids, or NULL */
} LnvDragItems;

/** What is dragged. Every pointer except `local` is copied. @stability experimental */
typedef struct LnvUiDragDesc {
    uint32_t size;
    LnvUiDragFlags flags;
    LnvDragAction allowed;             /* default COPY | MOVE */
    const char *local_type;            /* a name for `local`, such as "app/track"; targets list it in dropTypes */
    void *local;                       /* given to targets of this program; must live until onDragFinish */
    const char *text;                  /* UTF-8 text, or NULL */
    const char *const *files;          /* absolute UTF-8 paths, or NULL */
    uint32_t file_count;
    const LnvDataOffer *offer;         /* more types, made on demand; or NULL */
    LnvNode preview;                   /* zero: the source itself, or the first dragged rows of a list */
    LnvVec2 hotspot;                   /* pointer position in the preview, DIP; NAN = where the source was pressed */
    uint32_t count;                    /* > 1 shows a badge with the number; 0 = the number of dragged rows */
} LnvUiDragDesc;

LNV_INLINE LnvUiDragDesc lnv_ui_drag_desc_default(void)
{
    LnvUiDragDesc d;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(LnvUiDragDesc);
    d.allowed = LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE;
    d.hotspot.x = NAN;
    d.hotspot.y = NAN;
    return d;
}

/**
 * Start dragging. Call it in a handler of onDragPrepare, onDragStart or onLongPress, while the pointer is still down.
 * The pressed control gets POINTER_CANCEL. `source` gets onDragFinish exactly once, whatever happens.
 * Without text, files and offer the content can still go to other windows of this program, unless
 * LNV_UI_DRAG_STAY_INSIDE is set.
 * @thread owner-thread
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION (not enabled, or no pointer is
 *         down), LNV_ERR_BUSY (a drag is running), LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD.
 * @ownership Copies `desc`; takes over `desc->offer` on LNV_OK; borrows `desc->local` until onDragFinish.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_start_drag(LnvUi *ui, LnvNode source, const LnvUiDragDesc *desc);

/**
 * Cancel the running drag of this program. Does nothing when there is none.
 * @thread owner-thread
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD.
 * @ownership None.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_cancel_drag(LnvUi *ui);
```

- **`onDragPrepare` 从被按下的节点向上冒泡**，第一个调用 `lnv_ui_start_drag` 的成为来源。没有人调用，就照旧发手势事件，现有应用不受影响。自己要用拖动手势的控件（滑块、分隔条、滚动条、列头、文字选区、`DockSpace` 的分隔线）把它标成已处理，外层的容器就抢不走。自定义控件同样写一行。
- **阈值**用现有的 `gesture.dragThresholdMouse` 和 `gesture.dragThresholdTouch`。
- **取消**：Esc、`POINTER_CANCEL`、窗口失去焦点、来源节点被销毁、`lnv_ui_cancel_drag`。Esc 在分发给控件之前截住，不会顺便关掉对话框。
- **修饰键**：默认动作是同一程序内 `MOVE`、跨程序 `COPY`，来源不允许时取另一个。Windows、Linux：Ctrl 复制，Shift 移动，Ctrl+Shift 链接（[微软的约定](https://learn.microsoft.com/en-us/windows/win32/api/oleidl/nf-oleidl-idroptarget-dragenter)）。macOS：Option 复制，Command 移动，Control 链接（没有核实）。拖动中按下或松开立即生效，不用移动鼠标。界面内由本框架判断；系统拖动时以系统给的为准。

### 3.3 结束

```c
/** args of onDragPrepare. @stability experimental */
typedef struct LnvDragPrepareEventArgs {
    uint32_t size;
    LnvPointerType pointer;            /* touch: the finger has rested, see §8 */
    const LnvDragItems *items;         /* the rows a list would drag; items->list is zero elsewhere */
} LnvDragPrepareEventArgs;

/** args of onDragFinish. @stability experimental */
typedef struct LnvDragFinishEventArgs {
    uint32_t size;
    LnvDragAction action;              /* what the target did; NONE: nobody took it, or it was cancelled */
    bool remove_source;                /* the content was copied to its new place: delete the original now */
    bool cancelled;
    bool external;                     /* another program took it */
    bool outside;                      /* released outside every window of this program and not taken */
    LnvVec2 position;                  /* where it was released, in the source's viewport, DIP; NAN = unknown */
    LnvResult result;                  /* LNV_OK, or why the system drag failed */
    const LnvDragItems *items;         /* as the rows are now */
    const char *local_type;
    void *local;                       /* may be freed after the handler */
} LnvDragFinishEventArgs;
```

`remove_source` 为真要同时满足：动作是 `MOVE`；目标不是同一个列表；目标没有自己搬走。最后一条在 Windows 上按微软的规定判断：`DoDragDrop` 的返回值和 `CFSTR_PERFORMEDDROPEFFECT` 都是 `DROPEFFECT_MOVE` 才由来源删除，否则目标已经搬走了，只报告 `action = MOVE`，应用刷新显示即可。

`outside` 和 `position` 供面板“拖出去变成新窗口”使用（`T5-UI-07`）。Wayland 上位置未知，新窗口由系统放。

### 3.4 预览

- **界面内**：直接画 `preview` 指向的活节点，不截图。列表画前 3 行叠在一起，加数字角标。来源行滚走后，列表多保留这几行不回收。右下角的小图标表示复制、移动、链接或不能放。
- **系统拖动**：开始拖动时 App 就把预览画进一张不超过 256×256 像素的离屏图，异步读回（读回缓冲已有，`gpu.h`）。鼠标到达窗口边缘时通常已经好了；没好就不带图，不等。Wayland、macOS、Windows 都把图交给系统画，X11 用现有的预览窗口。
- 应用想画自己的样子：把一个不在树里的节点交给 `preview`。

### 3.5 例子：把图片卡片拖到别的程序

```c
static LnvResult provide_photo(void *user, const char *type, LnvStrBuf *out)
{
    const Photo *photo = (const Photo *)user;
    if (strcmp(type, "image/png") == 0) return photo_encode_png(photo, out);     /* only now, only if asked */
    return photo_append_uri(photo, out);                                        /* "text/uri-list" */
}

static void on_card_drag(LnvUi *ui, LnvUiEvent *e, void *user)
{
    static const char *const types[] = { "text/uri-list", "image/png" };
    LnvUiDragDesc d = lnv_ui_drag_desc_default();
    LnvDataOffer offer = lnv_data_offer_default();
    offer.types = types;
    offer.type_count = 2u;
    offer.provide = provide_photo;
    offer.user = user;
    d.offer = &offer;
    d.allowed = LNV_DRAG_ACTION_COPY;
    d.local_type = "app/photo";                                                /* the album panel accepts this one */
    d.local = user;
    (void)lnv_ui_start_drag(ui, e->current, &d);
}
```

`provide` 运行时界面只读（`lnv_ui_begin_read_only_`），和格式化文字的回调同一条规则（2026-12-24 决定）：它可能在粘贴做到一半时被调用。

## 4. 放置目标

### 4.1 属性和事件

所有控件都有两个新属性：

| 属性 | 类型 | 意思 |
|---|---|---|
| `dropTypes` | String | 接受的类型，逗号分隔，靠前的优先：`"app/track, text/uri-list, image/*"`。空（默认）就不是目标，拖过它没有任何开销 |
| `dropActions` | Flags | `copy`、`move`、`link`，默认前两个 |

五个新事件，编号 32–36。16–24 之后的 25、26 已被组合键占用，`RFC-0025` 计划给捏合等手势的 25–27 要改号，所以这里从 32 开始，中间留给它。

| 事件 | 发给 | 时机 |
|---|---|---|
| `onDragPrepare` | 被按下的节点，向上冒泡 | 要开始拖动 |
| `onDragOver` | 目标 | 进入、移动、修饰键变化，或者脚下的内容因为滚动变了 |
| `onDragLeave` | 目标 | 离开、取消、换了目标 |
| `onDrop` | 目标 | 松开，并且内容已经取到 |
| `onDragFinish` | 来源 | 结束，恰好一次 |

只写 `dropTypes` 和 `onDrop` 就够用：类型对得上就接受，动作按修饰键。要按位置改变主意，才写 `onDragOver`。

```c
/** Where in a control something is dropped. @stability experimental */
typedef uint32_t LnvDropWhere;
#define LNV_DROP_CONTROL 0u            /* the control as a whole; also a list without rows below the pointer */
#define LNV_DROP_BEFORE  1u            /* between rows: in front of row `index`; index == row count: at the end */
#define LNV_DROP_ON      2u            /* on row `index` */

typedef struct LnvDropPlace {
    LnvDropWhere where;
    uint32_t index;                    /* row; TreeView: position among the children of `parent` */
    uint64_t key;                      /* key or id of that row; 0 when there is none */
    uint64_t parent;                   /* TreeView: id of the parent (LNV_TREE_ROOT_ID = top level) */
} LnvDropPlace;

typedef uint32_t LnvDragOverFlags;
#define LNV_DRAG_OVER_ENTERED 0x1u     /* first event for this target */
#define LNV_DRAG_OVER_DWELL   0x2u     /* the pointer has stayed at this place for 700 ms; sent once per place */

/** args of onDragOver. @stability experimental */
typedef struct LnvDragOverEventArgs {
    uint32_t size;
    LnvDragOverFlags flags;
    LnvDragAction allowed;             /* what the source and dropActions both allow */
    LnvDragAction proposed;            /* one of them: from the modifier keys, else the default */
    LnvKeyMods mods;
    LnvDropPlace place;
    const char *type;                  /* the type that will be delivered: first match in dropTypes */
    const char *const *types;          /* everything on offer */
    uint32_t type_count;
    bool external;                     /* comes from another program */
    const LnvDragItems *items;         /* the rows, when the drag comes from a list of this program */
    const char *local_type;            /* NULL when it comes from another program */
    void *local;
} LnvDragOverEventArgs;

/** args of onDrop. All pointers are valid during the event. @stability experimental */
typedef struct LnvDropEventArgs {
    uint32_t size;
    LnvResult result;                  /* not LNV_OK: the content could not be fetched, there is no data */
    LnvDragAction action;
    LnvKeyMods mods;
    LnvDropPlace place;
    const char *type;
    const uint8_t *data;               /* the content; NULL for `local_type` and for rows */
    size_t data_size;
    const char *const *files;          /* "text/uri-list": the local files in it, absolute UTF-8 paths */
    uint32_t file_count;
    uint32_t skipped;                  /* entries that are not local files, or whose name is not valid Unicode */
    bool external;                     /* untrusted: comes from another program */
    const LnvDragItems *items;
    const char *local_type;
    void *local;
} LnvDropEventArgs;

/**
 * Decide in a handler of onDragOver or onDrop.
 * onDragOver: take the drop with `action` (one of `allowed`) and ask for `type` (NULL = as proposed), or refuse it
 * with LNV_DRAG_ACTION_NONE. After a refusal the parents are asked, unless the handler also sets `handled`.
 * Without a call the proposed action and type are accepted.
 * onDrop: LNV_DRAG_ACTION_NONE says that nothing was taken after all; the source then keeps the original.
 * @thread owner-thread
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (an action or type that is not on offer), LNV_ERR_PRECONDITION (outside
 *         those two events), LNV_ERR_WRONG_THREAD.
 * @ownership Copies `type`.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_drop_accept(LnvUi *ui, LnvDragAction action, const char *type);
```

`LnvUiEvent.position` 是目标自己坐标系里的位置，和指针事件一样。

### 4.2 找目标

1. 从鼠标下最深的节点往上找，跳过没有 `dropTypes` 的、被禁用的。类型对得上就问 `onDragOver`；拒绝就继续往上。命中测试和指针事件是同一套，弹出层、模态对话框的遮挡规则不变。
2. `local_type` 参加匹配时排在所有类型前面：同一程序内优先给对象，不经过序列化。
3. 目标变了，先发旧目标的 `onDragLeave`，再发新目标的带 `ENTERED` 的 `onDragOver`。
4. 界面在静止的鼠标下变了（滚动、展开、数据变化），下一帧重新找一次。每帧最多一次；松开之前再找一次，保证 `onDrop` 和最后显示的一致。

### 4.3 拖动时的帮助

- **边缘滚动**：鼠标在滚动区边缘 24 DIP 内（区域小于 96 DIP 时取四分之一）开始滚，越靠边越快，最快每秒 1200 DIP。最里层、还能往那个方向滚的先滚。没有目标的滚动区也滚：用户要去的地方可能在下面。滚轮照常可用。
- **停留**：`TreeView` 上停 700 ms 展开折叠的节点，`TabView` 的标签上停 700 ms 切过去，即使它们自己不接受。应用用 `DWELL` 标志做别的。
- **高亮**：目标带状态 `LNV_STATE_DROP_TARGET`（`0x100`，主题里叫 `dropTarget`），正被拖走的来源和行带 `LNV_STATE_DRAGGED`（`0x200`，`dragged`）。插入线由拖放的代码统一画，令牌 `drag.lineColor`、`drag.lineWidth`。三套内置主题都给默认样子，应用不用画任何东西。
- 只在需要时请求帧：滚动中、停留计时中、预览移动时。鼠标不动就不画。

### 4.4 不提供

- **松开之前读内容。** X11、Wayland 上要另走一轮数据传输，慢的来源会让拖动卡顿；浏览器也不允许。`onDragOver` 里能知道类型，不知道文件名。扩展名不对的文件在 `onDrop` 里说明（§16.1 第 2 条）。
- **松开后弹菜单选动作**（右键拖动）。应用可以在 `onDrop` 里自己开菜单。

### 4.5 例子：文件夹树接受照片和外部文件

```lua
{ TreeView; id = "folders";
    dropTypes = "app/photo, text/uri-list";
    onDragOver = "onFolderOver";
    onDrop = "onFolderDrop"; };
```

```c
static void on_folder_over(LnvUi *ui, LnvUiEvent *e, void *user)
{
    const LnvDragOverEventArgs *a = (const LnvDragOverEventArgs *)e->args;
    if (a->place.where != LNV_DROP_ON || album_is_read_only((Album *)user, a->place.key)) {
        (void)lnv_ui_drop_accept(ui, LNV_DRAG_ACTION_NONE, NULL);
    }
}

static void on_folder_drop(LnvUi *ui, LnvUiEvent *e, void *user)
{
    const LnvDropEventArgs *a = (const LnvDropEventArgs *)e->args;
    LnvResult r = a->result;
    if (r == LNV_OK && a->local != NULL) {
        r = album_add((Album *)user, a->place.key, (Photo *)a->local);          /* the source removes its own copy */
    } else if (r == LNV_OK) {
        r = album_import((Album *)user, a->place.key, a->files, a->file_count); /* start a job; do not block here */
    }
    if (r != LNV_OK) (void)lnv_ui_drop_accept(ui, LNV_DRAG_ACTION_NONE, NULL);  /* a move must not delete anything */
}
```

`onDrop` 里不要等用户（弹对话框再决定）：系统拖动时别的程序正等着答复。先记下内容，返回之后再问。

## 5. 列表

### 5.1 开关

| 控件 | 属性 | 默认 |
|---|---|---|
| `ListView`（含网格）、`TableView`、`TreeView`、`TabView` | `canReorder`：Bool，行（标签）可以在自己里面换位置 | false |
| 前三个 | `dropPlaces`：`before`、`on`、`both` | 列表、表格 `before`，树 `both` |

`canReorder = true` 后，列表自己会拖起选中的行、画插入线、滚动、处理键盘，最后给应用一个 `onDrop`，`items->list` 就是它自己。**框架不改应用的数据**：行在应用的模型里，只有应用能移动。`both` 时一行的上下各四分之一是“之间”，中间一半是“之上”。

跨控件不需要另外的开关：来源列表的 `onDragPrepare` 里给出内容，目标列表写 `dropTypes`。同时要重排和拖出去，就两样都写；列表会把 `items` 补上。

```c
/**
 * Move rows of an array the way a drop asks for, and report every step so that lists keep selection and position.
 * `to_index` counts rows before the move, as LnvDropPlace does. With more than 16 ranges the array is rebuilt in
 * one go and reported as LNV_LIST_CHANGE_RESET.
 * @thread any-thread (the thread that owns the model)
 * @return LNV_OK (also when nothing changes), LNV_ERR_INVALID_ARGUMENT (ranges not ascending or outside `count`),
 *         LNV_ERR_OUT_OF_MEMORY (nothing was moved), LNV_ERR_OVERFLOW.
 * @ownership Borrows all arguments; `allocator` NULL = default, used for a temporary copy.
 * @stability experimental
 */
LNV_API LnvResult lnv_list_move_items(void *items, size_t item_size, uint32_t count,
                                      const LnvListRange *ranges, uint32_t range_count, uint32_t to_index,
                                      LnvListModelChangedFn changed, void *changed_user,
                                      const LnvAllocator *allocator);

/**
 * Move the selected rows by `steps` places (negative: up), exactly as a drop would: the list gets onDrop. For buttons
 * and menu items "move up / move down", which users who cannot drag need. TabView: the selected tab.
 * @thread owner-thread
 * @return LNV_OK (also at the end, where nothing moves), LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_PRECONDITION (canReorder is off), LNV_ERR_BUSY (a drag is running), LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `ui`.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_move_selected(LnvUi *ui, LnvNode list, int32_t steps);
```

`lnv_list_move_items` 存在的理由：多个区间一起移动时，每一步都会改变后面的下标，而模型的 `MOVE` 用的是“拿走之后”的下标。这段换算每个应用都会写错一次。

### 5.2 例子：播放列表

```lua
{ ListView; id = "queue";
    selectionMode = "multiple";
    canReorder = true;
    dropTypes = "app/track, text/uri-list";
    onDrop = "onQueueDrop"; };
```

```c
static void on_queue_drop(LnvUi *ui, LnvUiEvent *e, void *user)
{
    const LnvDropEventArgs *a = (const LnvDropEventArgs *)e->args;
    Queue *q = (Queue *)user;
    uint32_t at = a->place.where == LNV_DROP_BEFORE ? a->place.index : q->count;
    if (a->result != LNV_OK) return;
    if (a->items->ui == ui && a->items->list.id == e->current.id) {             /* reorder: mouse, keyboard or menu */
        (void)lnv_list_move_items(q->tracks, sizeof(q->tracks[0]), q->count, a->items->ranges,
                                  a->items->range_count, at, q->changed, q->changed_user, NULL);
    } else if (a->file_count > 0u) {                                            /* from the file manager */
        (void)queue_insert_files(q, at, a->files, a->file_count);
    } else if (a->items->range_count > 0u) {                                    /* from the library list */
        (void)queue_insert_tracks(q, at, (const Library *)a->local, a->items);
    }
}
```

### 5.3 行为

- **多选**：按下已经选中的行时先不动选择，松开且没有拖动才变成单选。现在是按下就变（`widget_list_view.c`），多行拖不动。按下没有选中的行：先选中它，再拖它一行。`selectionMode = "none"` 的列表也能拖。
- **大列表**：`ranges` 直接借用选择集里的区间，选中 1000 万行仍然只有一个区间，不逐行调用应用。
- **数据在拖动中变化**：插入、删除、移动时，区间和插入位置跟着调整，用的是选择集现有的那段代码。`RESET` 后用键找不回来的，取消拖动。
- **放回原处**（移动后顺序不变）不发 `onDrop`。
- **树**：拖一个节点就是拖整棵子树，所以同时选中的下级不重复列出。不能放进自己或自己的下级，不用应用检查。放在展开的节点下边缘是“成为第一个孩子”；放在一组最后一行的下边缘时，鼠标越靠左，层级越高。
- **标签**：`TabView` 在自己的标签栏里换位置，拖动的标签跟着鼠标，别的标签让开。拖到另一组、拖出去成为窗口是 `DockSpace` 的事（`T5-UI-07`），它用本文的机制：`local_type` 加 `outside`。
- 网格里“之间”按阅读顺序算，插入线是竖的。

自定义的列表控件也能用同一套：

```c
/* lunivect/ui.h, at the end of LnvWidgetCallbacks (checked via LNV_DESC_HAS) */

    /* Fill `out` with the rows a drag from `local_point` would take; the arrays stay valid until the model or the
     * selection changes. false = not on a row. */
    bool (*drag_items)(const LnvWidgetSelf *self, LnvVec2 local_point, LnvDragItems *out);
    /* The place a drop at `local_point` would go to, and where to draw the insertion line or the highlight
     * (node-local DIP). false = the control as a whole. */
    bool (*drop_place)(const LnvWidgetSelf *self, LnvVec2 local_point, LnvDropPlace *out, LnvRect *out_mark);
```

## 6. 和系统连接

### 6.1 接收：平台到界面

```c
/* lunivect/core/transfer.h */

typedef uint32_t LnvDropPhase;
#define LNV_DROP_PHASE_OVER  0u        /* entered, moved, or the modifier keys changed */
#define LNV_DROP_PHASE_LEAVE 1u        /* left the window, or cancelled */
#define LNV_DROP_PHASE_DROP  2u        /* released, and the content is here (or has failed) */

/** A drag of the system over a window. Pointers are valid during the call. @stability experimental */
typedef struct LnvDropInput {
    uint32_t size;
    LnvDropPhase phase;
    uint64_t window_id;
    LnvVec2 position;                  /* in the window, DIP */
    LnvKeyMods mods;
    LnvDragAction allowed;             /* by the source; COPY when the system does not tell */
    LnvDragAction proposed;
    const char *const *types;          /* MIME types, best first */
    uint32_t type_count;
    void *session;                     /* LnvDragDesc.session when this program started the drag, else NULL */
    /* DROP: the content of the type that the last reply asked for */
    LnvResult result;
    const char *type;
    const uint8_t *data;
    size_t data_size;
    const char *const *files;          /* "text/uri-list": local files, checked, absolute UTF-8 paths */
    uint32_t file_count;
    uint32_t skipped;
} LnvDropInput;

/** The answer. OVER: action NONE refuses; `type` is an index into types. DROP: what was done. @stability experimental */
typedef struct LnvDropReply {
    LnvDragAction action;
    uint32_t type;
} LnvDropReply;

/** @stability experimental */
typedef void (*LnvDropFn)(void *user, const LnvDropInput *in, LnvDropReply *out);

/* lunivect/platform.h */

/**
 * Receive drags from the system on all windows, with types, actions and the possibility to refuse.
 * The answer is given during the call, because Windows and macOS want it at once. Replaces the simpler reception of
 * the windowing library; LNV_EVENT_DROP_* events are still produced, from the same data, for drops that `fn` refuses.
 * `fn` runs inside lnv_platform_poll / _wait, and on Windows also inside lnv_platform_start_drag.
 * @thread platform-thread
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (no such system, or the host backend),
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `user` until `fn` is NULL or the platform is destroyed.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_set_drop_handler(LnvPlatform *platform, LnvDropFn fn, void *user);
```

用同步回调而不是 `LnvEvent`，因为 `IDropTarget::DragOver` 和 `draggingUpdated:` 必须在返回时给出答案；排进队列再答，光标总是慢一步，SDL 固定回答“复制”就是这个原因。应用一般看不到这个接口，由 App 接到 `LnvUi`。

松手之后平台自己取内容，取到（或失败）才以 `DROP` 通知，应用不用写异步代码：

- **X11、Wayland**：不阻塞，在事件循环里分段收（X11 的 INCR，Wayland 的非阻塞管道）。连续 5 秒没有新数据就放弃，`result = LNV_ERR_TIMEOUT`。这期间插入位置跟着列表变化调整；目标被销毁就拒绝。
- **Windows、macOS**：在系统的回调里同步取。对方生成得慢，我们的界面也会等，Qt 同样如此。Windows 允许来源声明[可以在后台线程取](https://learn.microsoft.com/en-us/windows/win32/shell/datascenarios#dragging-and-dropping-shell-objects-asynchronously)；以后支持它不用改接口，第一版不做。
- 超过 64 MiB 的内容拒绝，不截断。

旧事件 `LNV_EVENT_DROP_*`：没有调用 `lnv_platform_set_drop_handler` 时完全照旧；调用之后，没有控件接受的文件和文字仍然以旧事件送给应用。现有应用打开拖放以后不用同时改旧代码。

### 6.2 交给系统

在 `LnvDragDesc` 末尾加两个字段（按 `size` 判断有没有，旧程序不受影响）：

```c
    const LnvDataOffer *offer;            /* default NULL; content made on demand, taken over on LNV_OK */
    void *session;                        /* default NULL; comes back in LnvDropInput.session */
```

`LnvDragOutEventData` 的尾部填充里加一个 `bool remove_source`，意思同 §3.3，大小仍是 24 字节。

过程：

1. 指针离开客户区，或者系统能告诉我们鼠标下是别的窗口（Windows、X11、macOS；Wayland 不能）。
2. 等本次 `lnv_ui_update` 结束，App 才调用 `lnv_platform_start_drag`：`DoDragDrop` 会一直占住线程，不能在事件处理函数中间进去。
3. 没有给别的程序的内容时，用私有类型 `application/x-lunivect-drag` 占位，别的程序不认识，自己的其他窗口靠 `session` 认出来。带 `STAY_INSIDE` 的不走这一步，光标显示“不能放”。
4. 启动失败（没有这个能力、X11 上抢不到指针）就留在界面内继续拖，不报错。

| | 需要什么 | 说明 |
|---|---|---|
| Windows | OLE 单线程套间，鼠标键按着 | [触摸和笔不能从自己的处理函数里启动](https://learn.microsoft.com/en-us/windows/win32/api/ole2/nf-ole2-dodragdrop)，要等系统合成的鼠标消息；第一版触摸和笔留在窗口内 |
| macOS | 按下时的 `NSEvent` | 现有代码已经保存（`drag_out_cocoa.m:698`）。拖了一段之后再用它启动，没有核实 |
| X11 | 指针捕获 | 现有代码；先放开 SDL 的捕获再抢，没有核实 |
| Wayland | [按下时的序号，并且按键还按着](https://wayland.app/protocols/wayland#wl_data_device:request:start_drag) | 现有代码已经跟踪真实的按下序号 |

**Windows 上拖动期间继续画。** 现在 `DoDragDrop` 期间整个程序不出新帧，插入线和边缘滚动就看不到。做法：复用缩放窗口时的那条路（`lnv_platform_set_live_resize_callback`），由定时器以及 `QueryContinueDrag`、`GiveFeedback`、`DragOver` 三个回调驱动，每个刷新周期最多一帧。`DoDragDrop` 的循环会不会分发定时器消息、鼠标不动时多久回调一次，没有核实：微软只写了鼠标和按键变化时回调，在没有输入的窗口站里它根本不进入回调（实测）。这是第 5 个 PR 的第一个探针（§16.2）。

### 6.3 各平台怎么接收

| | 做法 | 来源不可信时要防的 |
|---|---|---|
| Windows | 自己的 `IDropTarget`，关掉 SDL 的（`SDL_SetEventEnabled(SDL_EVENT_DROP_FILE / DROP_TEXT, false)`）。COM 的写法沿用 `drag_out_win32.c` | `CF_HDROP` 的偏移和结尾、`HTML Format` 的偏移、`HGLOBAL` 的实际大小、非法 UTF-16 |
| macOS | 给窗口的内容视图接上 `NSDraggingDestination`。SDL 的窗口类已经实现了一份，覆盖它的办法（运行时子类，或在内容视图上登记）没有核实 | 类型数量和长度、URL 指向的位置 |
| X11 | 用现有的事件钩子先于 SDL 处理 `Xdnd*` 消息。和对外拖放共用 INCR 与超时代码 | 窗口随时消失、类型列表过长、`XdndTypeList` 不是 `ATOM`、伪造的 `ClientMessage`、INCR 声称的大小 |
| Wayland | 扩展 `drag_out_wayland.c` 自己的 `wl_data_device`：它已经收到全部外来的 `offer`，现在只用来认自己的拖动 | 对端不关管道、类型过多；SDL 那一份 `wl_data_device` 也会答复，每次移动都要在它之后再答一次（现有做法） |
| 宿主后端 | 宿主直接调用 `lnv_ui_drop_input`（§6.5） | 宿主负责，上限照样检查 |

别的程序拖来的**文件**，“移动”只在 Windows 上提供：那里有明确的约定让目标自己搬走、来源不删。XDND 和 Wayland 的“移动”表示来源随后删除（[Wayland](https://wayland.app/protocols/wayland#wl_data_source:event:dnd_finished)），而应用收到的只是路径，复制往往还没做完，会丢文件。这些平台上只给 `COPY`、`LINK`；macOS 验证过再放开。文字、图片没有这个问题：答复来源之前内容已经在手里。

### 6.4 自己的数据认得出来

拖动从本程序的一个窗口到另一个窗口时，`session` 不为空，目标直接得到 `local`、`items` 和 `provide`，不经过系统传数据，也不受 64 MiB 限制。两个窗口的 `LnvUi` 在同一线程时才这样；不在同一线程就按外来的处理。

### 6.5 给宿主的接口

App 用的就是这些，嵌入式宿主可以自己接：

```c
/* lunivect/ui_drag.h */

/** What the system can do for a drag. All functions run on the owner thread. @stability experimental */
typedef struct LnvUiDragHost {
    uint32_t size;
    void *user;
    /* A drag has begun that may leave the window: get its picture ready with lnv_ui_draw_drag_image. Optional. */
    void (*prepare)(void *user, LnvViewportId viewport);
    /* The pointer has left the window: go on as a drag of the system. Called after lnv_ui_update. The host takes over
     * `offer`; it owns nothing after an error, and the drag then goes on inside. */
    LnvResult (*start)(void *user, LnvViewportId viewport, const LnvDataOffer *offer, LnvDragAction allowed,
                       void *session, uint64_t *out_drag_id);
    void (*cancel)(void *user, uint64_t drag_id);
} LnvUiDragHost;

/**
 * Turn on drag and drop inside `ui`; with `host` also to other windows and programs.
 * @thread owner-thread
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD.
 * @ownership Copies `host` (may be NULL); borrows `host->user` until the UI is destroyed.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_enable_drag_drop(LnvUi *ui, const LnvUiDragHost *host);

/**
 * Give the UI a drag of the system over one of its viewports. `in->position` is relative to the viewport.
 * @thread owner-thread (not inside lnv_ui_update or lnv_ui_draw)
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND (viewport), LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_PRECONDITION (not enabled, or called inside an update), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD.
 *         `out` is NONE after an error.
 * @ownership Borrows `in`; writes `out`.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_drop_input(LnvUi *ui, LnvViewportId viewport, const LnvDropInput *in, LnvDropReply *out);

/**
 * Tell the UI how the drag ended that LnvUiDragHost.start began. The source gets onDragFinish.
 * @thread owner-thread
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND (no such drag), LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `end`.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_drag_out_finished(LnvUi *ui, const LnvDragOutEventData *end);

/**
 * Draw the picture of the running drag with its top left corner at the origin. `canvas` NULL only measures.
 * @thread owner-thread
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND (no drag, or no picture), LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `canvas`; writes `out_size` and `out_hotspot` in DIP.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_draw_drag_image(LnvUi *ui, LnvCanvas *canvas, LnvVec2 *out_size, LnvVec2 *out_hotspot);
```

## 7. 剪贴板

### 7.1 复制时只登记类型

```c
/* lunivect/platform.h */

/**
 * Put content on the clipboard that is made when somebody pastes it. Replaces the clipboard.
 * Ownership ends, and offer->release runs, when another program copies something, at the next clipboard_set_* or
 * _clear, or when the platform is destroyed. lnv_platform_destroy first makes the content that has not been asked for,
 * as lnv_platform_clipboard_flush does. Where the system or host cannot ask later, everything is made at once.
 * @thread platform-thread
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_BUSY (another program holds the clipboard),
 *         LNV_ERR_UNSUPPORTED, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO, LNV_ERR_WRONG_THREAD, or an error of `provide`.
 * @ownership Copies the type names; takes over `offer` on LNV_OK, else leaves it to the caller.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_clipboard_set_offer(LnvPlatform *platform, const LnvDataOffer *offer);

/**
 * Make all content of the offer on the clipboard now, so that it stays when the program ends. Does nothing when the
 * clipboard belongs to somebody else. Types that fail or pass 64 MiB in total are dropped, the others stay.
 * @thread platform-thread (blocks while the content is made; on X11 up to 1 s for the clipboard manager)
 * @return LNV_OK, LNV_ERR_UNSUPPORTED (Wayland; X11 without a clipboard manager: nothing can keep it),
 *         LNV_ERR_TIMEOUT, LNV_ERR_BUSY, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO, LNV_ERR_INVALID_ARGUMENT,
 *         LNV_ERR_WRONG_THREAD.
 * @ownership None.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_clipboard_flush(LnvPlatform *platform);

/** `data` is valid during the call. result is LNV_OK, or why there is no data. @stability experimental */
typedef void (*LnvClipboardReadFn)(void *user, LnvResult result, const char *type, const uint8_t *data, size_t size);

/**
 * Read the clipboard without waiting: `fn` runs exactly once from a later lnv_platform_poll / _wait, also after
 * lnv_platform_clipboard_cancel_read (LNV_ERR_CANCELLED) and when the platform is destroyed.
 * `type` may end in "/" + "*", such as "image/" + "*": the first one on the clipboard is read.
 * `fn` gets LNV_ERR_NOT_FOUND, LNV_ERR_TIMEOUT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_CANCELLED or LNV_ERR_IO on failure.
 * @thread platform-thread
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED (more than 8 reads at once), LNV_ERR_UNSUPPORTED,
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD.
 * @ownership Copies `type`; borrows `user` until `fn` has run. `out_read_id` may be NULL.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_clipboard_read_async(LnvPlatform *platform, const char *type,
                                                    LnvClipboardReadFn fn, void *user, uint64_t *out_read_id);

/** @thread platform-thread @ownership None. @return LNV_OK, LNV_ERR_NOT_FOUND (it has already ended),
 *  LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD. @stability experimental */
LNV_API LnvResult lnv_platform_clipboard_cancel_read(LnvPlatform *platform, uint64_t read_id);
```

```c
static LnvResult provide_cells(void *user, const char *type, LnvStrBuf *out)
{
    const CellCopy *c = (const CellCopy *)user;      /* an immutable copy of the selection, made when copying */
    if (strcmp(type, "text/html") == 0) return cells_write_html(c, out);
    if (strcmp(type, "text/csv") == 0) return cells_write_csv(c, out);
    return cells_write_text(c, out);
}

static LnvResult copy_cells(LnvPlatform *platform, const Sheet *sheet)
{
    static const char *const types[] = { "text/html", "text/csv", "text/plain" };
    LnvDataOffer o = lnv_data_offer_default();
    LnvResult r;
    o.types = types;
    o.type_count = 3u;
    o.provide = provide_cells;
    o.release = cells_free;
    o.user = cells_copy(sheet);
    if (o.user == NULL) return LNV_ERR_OUT_OF_MEMORY;
    r = lnv_platform_clipboard_set_offer(platform, &o);
    if (r != LNV_OK) cells_free(o.user);
    return r;
}
```

粘贴可能在几分钟以后，那时用户已经改了文档。所以 `user` 里要放复制那一刻的内容（或者能还原它的版本号），不能直接指向正在编辑的数据。指南里把这一条放在第一句。

`lnv_platform_clipboard_set_data` 保留：内容小、已经是成品时用它更快。微软测得[100 KiB 以下的成品数据，延迟提供反而更慢](https://learn.microsoft.com/en-us/windows/win32/dataxchg/clipboard-operations#delayed-rendering)。两者在平台里是同一条路：`set_data` 就是“内容已经准备好的 offer”。

### 7.2 各平台

| | 按需生成 | 退出后还在吗 | 不卡界面地读 |
|---|---|---|---|
| Windows | `SetClipboardData(格式, NULL)`，收到 `WM_RENDERFORMAT` 时生成。现有的纯消息窗口就能收到（实测） | 在。销毁窗口时系统发 `WM_RENDERALLFORMATS`，那时全部生成（实测可行）；我们在 `lnv_platform_destroy` 里主动做 | 工作线程打开剪贴板读。对方生成得慢时最多等 30 秒，然后得到 `ERROR_TIMEOUT`（实测 30.0 秒） |
| macOS | `NSPasteboardItemDataProvider`，SDL 已经在用（`SDL_cocoaclipboard.m:31–264`） | 主动写入全部内容后在。苹果只说[经 `terminate:` 退出时可能会来要](https://developer.apple.com/documentation/objectivec/nsobject-swift.class/pasteboard:providedatafortype:)，所以不依赖它 | `NSPasteboard` 能不能在别的线程读，没有核实；不能就仍在主线程读，仅此平台会等 |
| X11 | 协议本来如此 | 要有剪贴板管理器接手（[`SAVE_TARGETS`](https://www.freedesktop.org/specifications/clipboard-manager-spec/)）；SDL 没有做，自己做 | 自己收，INCR，5 秒没有进展才放弃 |
| Wayland | 协议本来如此 | 协议没有办法；有的桌面自带管理器会提前读走 | 自己的 `wl_data_offer`，非阻塞管道 |
| Android | 第一版立即生成 | 在 | 同步读，系统服务很快 |
| 宿主后端 | 立即生成，调用现有的 `set_clipboard_data` | 由宿主决定 | 调用现有的 `get_clipboard_data`，下一次 poll 通知 |

- **生成失败**：Windows 上对方得到空结果，格式仍然列着，下次还会再来要（实测）。所以 `provide` 失败不清空剪贴板。
- **生成太慢**：Windows 上 30 秒后对方放弃；别的平台由对方决定。`provide` 占着我们的界面线程。要花几秒的内容，应用应该在复制时就用工作线程准备。
- **剪贴板历史、远程桌面**这类程序会在复制之后马上把常见格式都读一遍，那时延迟提供省不了时间（Win+V 读哪些格式，没有核实）。
- **X11 不再经过 SDL**：用 `drag_out_x11.c` 的选区收发代码处理 `CLIPBOARD`，§1 的两个问题（清空别人的剪贴板、大数据不分段）随之消失。Wayland 同理。

### 7.3 文件和 HTML

剪贴板和拖放共用一张“类型 ↔ 系统格式”的表。现在拖出有 `CF_HDROP`，剪贴板没有，所以从资源管理器复制的文件粘贴不进来。这次补齐：

| 类型 | Windows | macOS | X11、Wayland |
|---|---|---|---|
| `text/plain` | `CF_UNICODETEXT` | `public.utf8-plain-text` | 原样，另加 `UTF8_STRING` |
| `text/uri-list` | `CF_HDROP`（只含本地文件时） | `public.file-url` | 原样 |
| `text/html` | `HTML Format`，解决 `KI-185` | `public.html` | 原样 |
| 图片 | 现有的 PNG、BMP 规则 | 现有 | 原样 |

`text/uri-list` 的编码、解码用 `RFC-0039` 的 `lunivect/core/url.h`。

### 7.4 文字控件

`TextField`、`TextArea`、`RichText` 的复制粘贴不变，仍走 `LnvUiHostServices` 的文字接口。改两处：粘贴时用 `lnv_ui_begin_read_only_` 包住（内容可能来自本程序自己的 `provide`）；拖动支持见 §8.4。
