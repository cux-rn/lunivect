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

只要窗口内的拖动（例如嵌入式宿主），用 §3.4 的 `lnv_ui_enable_drag_drop`，那样连平台的代码也不会链接进来。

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
- **修饰键**：默认动作是同一程序内 `MOVE`、跨程序 `COPY`，来源不允许时取另一个。Windows、Linux：Ctrl 复制，Shift 移动，Ctrl+Shift 链接。macOS：Option 复制，Command 移动，两个一起是链接。拖动中按下或松开立即生效，不用移动鼠标。界面内由本框架判断；系统拖动时以系统给的为准。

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
