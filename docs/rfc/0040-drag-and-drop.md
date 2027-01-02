# RFC-0040 · 控件级拖放与延迟提供的剪贴板

- **状态**：Accepted（2026-12-24，Claude）
- **任务**：`T5-REF-01`；为 `T5-UI-07` 剩下的面板拖动提供底层
- **关联文档**：`docs/api/01-c-api-conventions.md`、`docs/architecture/07-memory-and-lifetime.md`、`08-threading.md`、`RFC-0014`（列表）、`RFC-0023` §2.7.1（多视口）、`RFC-0025` §8（触摸）、`RFC-0026` §3–§4（剪贴板、对外拖放）、`RFC-0039` §6–§7（URL、文件类型）、`docs/decisions/2026-12-24-formatters-only-read.md`、`KI-185`
- **修改已有决定**：`RFC-0026` 的 OQ-3（1.0 不提供延迟回调）和 §4.1 的“互斥”，`RFC-0023` §2.7.1 第 6 条。见 §16.1。

标着“实测”的是 2026-12-24 在 Windows 11（10.0.26300）上用小程序测的，程序跑在自己新建的窗口站里：[窗口站各有各的剪贴板，只有 `WinSta0` 收得到用户输入](https://learn.microsoft.com/en-us/windows/win32/winstation/window-stations)，所以不碰用户的剪贴板和桌面。“SDL”指 `third_party/SDL3`（3.4.22）的源码。标着“没有核实”的只是推断，实现那一步要先写测试；其中要在真实桌面上测的列在 §16.2。

---

## 1. 现状

| 能力 | 仓库里已有 | 缺什么 |
|---|---|---|
| 控件之间拖放 | 手势事件 `onDragStart/Move/End`（`ui_events.c`），阈值鼠标 4 DIP、触摸 8 DIP | 拖着“内容”的概念、放置目标、预览、边缘滚动 |
| 列表重排 | 只有 `TableView` 的列头 | `ListView`、`TreeView`、`TabView` 和表格的行都没有。按下已选中的行会立刻变成单选，多行根本拖不动 |
| 从别的程序拖进来 | `LNV_EVENT_DROP_*`：位置、文件、文字 | 不知道是什么类型，不能拒绝，不能选动作；界面层（`LnvUi`）完全不处理 |
| 拖到别的程序 | `lnv_platform_start_drag`，四个桌面平台（`src/platform/drag_out*`，约 7200 行） | 内容必须先全部准备好；和控件没有关系；拖动期间 Windows 上不画新的帧 |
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

- **Windows 上拖出文件并“移动”时，应用分不清该不该删原件**。目标可以用[“优化的移动”](https://learn.microsoft.com/en-us/windows/win32/shell/datascenarios#handling-optimized-move-operations)自己搬走文件，再用 `CFSTR_PERFORMEDDROPEFFECT` 告诉来源不要删。`drag_out_win32.c` 收下了这个值，结束时却只看 `DoDragDrop` 的返回值（`:1360–1382`）：文件已经被搬走，应用可能得到“没有人接受”；也可能得到“移动”，又删一次。
- **X11 上读剪贴板超过 1 秒，SDL 会把用户的剪贴板清空**（`SDL_x11clipboard.c:134–157`：超时后用空文字抢走所有权）。SDL 也不会分段发送大数据（`SDL_x11events.c:891` 的 `FIXME`）。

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
typedef uint32_t LnvAppDragDropFlags;
#define LNV_APP_DRAG_DROP_OLD_EVENTS 0x1u  /* files and text that no control takes still arrive as LNV_EVENT_DROP_* */

/**
 * Turn on drag and drop for every window of the application, also windows created later: between controls,
 * between windows, and with other programs where the platform can do it. Call once, before or after creating windows.
 * Programs that never call it (or lnv_ui_enable_drag_drop) do not contain the code, and get LNV_EVENT_DROP_* as before.
 * @thread main-thread
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD. A platform that cannot
 *         exchange drags with other programs is not an error; see lnv_platform_caps.
 * @ownership Borrows `app`.
 * @stability experimental
 */
LNV_API LnvResult lnv_app_enable_drag_drop(LnvApp *app, LnvAppDragDropFlags flags);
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
 * Content that is made when somebody asks for it. Used for dragging and for the clipboard.
 * `types` are MIME types, best first. Two have a meaning on every platform:
 *   "text/plain"    UTF-8 text
 *   "text/uri-list" files, as file: URLs separated by CRLF (RFC 2483)
 * `provide` appends the content of one type to `out`. It runs on the platform thread, possibly in the middle of an
 * event of the application: it may read application data, but not change the UI, the clipboard or a drag, and not
 * wait for the user. It may run several times or never, and long before anything is dropped: the Explorer asks for the
 * files as soon as the pointer comes over one of its windows. After a failure the receiver gets nothing for that type.
 * `make_files` (optional) is for programs that first have to make the files, such as those in an archive: `provide` may
 * give "text/uri-list" the names of files that are not there yet then. It runs under the same rules, at most once, when
 * the receiver is about to open them: when a drag was dropped somewhere and somebody has asked for the files, or after
 * `provide` when they are pasted. All of them have to be there when it returns. After a failure nothing was dropped or
 * pasted. Where a clipboard cannot ask later, that is right after they were copied.
 * `release` (optional) runs exactly once, when nobody can ask any more.
 * A function that takes an offer owns it after LNV_OK and calls `release` later; after an error it does not own it
 * and `release` does not run. The array `types` and its strings are copied.
 * @stability experimental
 */
typedef struct LnvDataOffer {
    uint32_t size;                     /* = sizeof(LnvDataOffer) */
    uint32_t type_count;               /* 1 .. LNV_TRANSFER_MAX_TYPES */
    const char *const *types;
    LnvResult (*provide)(void *user, const char *type, LnvStrBuf *out);
    void (*release)(void *user);
    void *user;
    LnvResult (*make_files)(void *user);   /* default NULL: the files are there; read only when `size` covers it */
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
    o.make_files = NULL;
    return o;
}
```

接收 `LnvDataOffer` 的函数都遵守同一条规则：返回 `LNV_OK` 就接管它，以后由框架调用 `release`；返回错误则没有接管，`release` 不会被调用。`types` 数组和字符串在调用时复制。

`text/uri-list` 也可以延迟，分两步（2026-12-26 改，`make_files` 是新加的）：`provide` 只给文件名，文件可以还不存在；`make_files` 才把压缩包里的文件解到临时文件夹。这代替了各平台不一样的“虚拟文件”机制（`CFSTR_FILECONTENTS`、`NSFilePromiseProvider`），第一版不做那些。

分成两步是因为资源管理器在松手之前就来要文件列表：鼠标每次进入一个文件夹窗口要 1～4 次，松开后再要 5～7 次，都在我们的界面线程上（实测，§16.2）。在 `provide` 里解压，鼠标只要经过资源管理器，界面就卡住，而用户可能根本没想放在那里。`make_files` 的规则：

- **拖动**：松开、目标最后答的效果不是“无”、并且有人要过文件列表时，在告诉系统“放下”之前调用。松开后才第一次来要的，在 `provide` 之后、交出去之前调用。经过、按 Esc、松开在不收的地方，都不调用。
- **剪贴板**：粘贴文件时，在 `provide` 之后、交出去之前。系统不能事后来要的地方（X11、Wayland 现在如此），复制时就调用。macOS 也是复制时调用：它马上就要知道文件在哪里（§16.2 第 6 条）。
- **界面内的投放**：目标收下的是文件时，在 `onDrop` 之前。
- **macOS 上拖动**（2027-01-01）：松开在本程序的窗口以外时就调用，不管有没有人收，因为系统不告诉来源对方最后答了什么。文件还不存在时访达不收（§16.2 第 6 条），所以从拖动开始到调用之前，平台在那些位置放空文件；调用 `make_files` 之前先删掉，没有放下也删掉；只删自己放下的那一个（认设备号和文件号，不只看路径），而且还是空的。那个位置本来就有东西时不放，也不碰它。文件所在的文件夹要已经存在。程序在拖动中崩溃时会留下空文件。
- 最多一次，和 `provide` 一样不能改界面、剪贴板和拖动。失败就当没有放下：来源不删原件，`onDragFinish` 的 `result` 是原因；界面内的目标照 `provide` 失败处理。
- 没有要过文件就不调用，例如只取了文字。

同一次拖动里，每个类型的 `provide` 只叫一次，生成的内容留到拖动结束；失败也留着，只有内存不够时下次再试。剪贴板上失败后下一次粘贴会再叫（§7.2）。

### 3.2 开始拖动

```c
/* lunivect/ui_drag.h */

typedef uint32_t LnvUiDragFlags;
#define LNV_UI_DRAG_STAY_INSIDE 0x1u   /* never leaves this LnvUi: no system drag */
#define LNV_UI_DRAG_NO_PREVIEW  0x2u
#define LNV_UI_DRAG_MOVE_OUT    0x4u   /* other programs may move it away, too (§3.3) */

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
    LnvDragAction allowed;             /* default COPY | MOVE; other programs may not MOVE without LNV_UI_DRAG_MOVE_OUT */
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
- **来源要活得和拖动一样久**，它被销毁拖动就取消。列表的行会被回收，再用来显示别的数据，所以行上不能当来源：用列表本身（它自己的 `onDragPrepare`），要删的是什么记在 `local` 里。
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

`remove_source` 为真要同时满足：动作是 `MOVE`；目标不是同一个列表；目标没有自己搬走。最后一条在 Windows 上看内容里有没有文件（`file_paths`，或者有 `text/uri-list` 这个类型）：

**有文件没收下时不算移动**（2027-01-02，`KI-2312`）：`LnvDropEventArgs.skipped` 不为 0、动作是 `MOVE`，而应用在 `onDrop` 里没有调用 `lnv_ui_drop_accept`，就回答 `COPY`（来源不给 `COPY` 时回答 `NONE`）。原来回答 `MOVE`，来源会把没送到的也删掉。应用确定那些不要紧，自己回答 `MOVE`。别的程序拖来的也一样。

- **有文件**，按微软给外壳定的规定：`DoDragDrop` 返回的效果和 `CFSTR_PERFORMEDDROPEFFECT` 都是 `DROPEFFECT_MOVE` 才由来源删除，否则目标已经搬走了，只报告 `action = MOVE`，应用刷新显示即可。
- **没有文件**（2026-12-26 审查时改）：目标写了 `Performed DropEffect`，仍然要两处都是“移动”；**根本没写**，就按 OLE 的老规矩，返回值是“移动”就由来源删除。写字板、Word 这类目标收下文字后只返回 `DROPEFFECT_MOVE`，不写第二处；照文件的规定判断，“移动”就变成了复制。“写了 0”和“没写”是两回事，写得读不懂也算写了。还有一道保险：**松手以后**目标一次内容都没有要过，就算它什么也没拿到，这时不删。松手以前读的不算：浏览器在拖动一进来就读全部内容，网页不要它也照样返回“移动”（Firefox 在允许 `COPY | MOVE` 时默认就是移动）。代价是浏览器的文本框收下时“移动”变成复制。

资源管理器搬文件时正是后一种（2026-12-26 实测，同一个盘和两个盘之间一样）：`DoDragDrop` 返回 `DRAGDROP_S_DROP`，效果是 **0**，`Performed DropEffect` 和 `Logical Performed DropEffect` 都是 2（移动），原文件已经不在了。所以效果是 0 不等于没有放下，要看后两个值；复制时三个值都是 1，按 Esc 时后两个没有写。判断之前先去掉 `DROPEFFECT_SCROLL`（0x80000000），第一次回调的效果可能是 7，不能用“等于”。

`outside` 和 `position` 供面板“拖出去变成新窗口”使用（`T5-UI-07`）。Wayland 上位置未知，新窗口由系统放。

**拖到别的程序，默认只许复制**（2026-12-26 架构师定）。`allowed` 默认含“移动”，是给程序内换位置用的。原样交给系统会丢东西：带文件的一项拖到同一个盘的文件夹，资源管理器直接把文件搬走；一首歌拖到记事本，`remove_source` 为真，歌从应用里消失，那边只剩歌名。不能指望每个应用都记得防这个，所以：

| 来源的 `allowed` | 自己的窗口（包括别的窗口） | 别的程序，没有 `LNV_UI_DRAG_MOVE_OUT` | 别的程序，有这个标志 |
|---|---|---|---|
| 含 `MOVE`，还有别的 | 都可以 | 去掉 `MOVE` | 都可以 |
| 只有 `MOVE` | 可以移动 | 什么也得不到：给系统的类型只有私有的那一个，允许的动作填 `COPY`，因为系统要求至少有一个 | 可以移动 |
| 不含 `MOVE` | 照 `allowed` | 照 `allowed` | 照 `allowed`，标志不起作用 |

- 没有标志时，别的程序收下的拖动 `remove_source` 永远是假，不管系统或宿主怎么说。所以应用的 `onDragFinish` 仍然只写 `if (a->remove_source)`。
- 什么时候用标志：用户本来就期待能搬走的东西。文字编辑器里选中的文字，文件管理器里的文件。
- **自己的窗口问的是来源真正允许的动作**（放在 `session` 里），不是系统知道的那一份；系统从那一份里挑出来的建议也不算，由修饰键决定。
- 自己的窗口要“移动”，而系统不知道可以移动时，答复系统的是它允许的动作里的一个（通常是“复制”）：OLE 把不允许的动作当成“不收”。真正做了什么由窗口告诉来源，不看系统的结果。光标不能出现复制的加号：`GiveFeedback` 这时自己设普通箭头，返回 `S_OK`。
- 列表、表格、树、标签页自己开始的拖动不离开窗口（`STAY_INSIDE`），所以没有开关。要让行能拖出去，在列表的 `onDragPrepare` 里自己调用 `lnv_ui_start_drag`，标志写在那里，和别的控件一样。
- 直接用 `lnv_platform_start_drag` 的不变：`allowed_actions` 是什么，系统听到的就是什么。
- 苹果系统本来就分程序内外（`draggingSession:sourceOperationMaskForDraggingContext:` 的 `context`）。macOS 已经这样做（2027-01-01），以后 X11、Wayland 照同样的规矩：给系统的是去掉 `MOVE` 的那一份，自己的窗口靠 `session`。

**松开之后、结束之前**（2026-12-25 补）：

- 松开后先再找一次目标，再生成内容，然后 `onDrop`，最后 `onDragFinish`，都在同一次更新里。从生成内容起就来不及取消了：`lnv_ui_cancel_drag` 和 Esc 不起作用，再开始拖动返回 `LNV_ERR_BUSY`。`provide` 期间界面只读；它失败时仍然有 `onDrop`，`result` 是原因，来源不删原件。
- 别的程序拖来的，内容由平台先取到，再交给 `lnv_ui_drop_input`，所以等待发生在界面之外：目标在此之前收到的是最后一次 `onDragOver`，之后要么 `onDrop`（取不到时 `result` 不是 `LNV_OK`），要么 `onDragLeave`。
- **“取消”和“没有人要”是两件事**：前者 `cancelled` 为真（Esc、`lnv_ui_cancel_drag`、指针被拿走），后者为假、`action` 是 `NONE`。松开的地方在本程序所有窗口之外时 `outside` 为真，`position` 是松开的位置，面板“拖出去变成新窗口”靠它。界面内的拖动和 Windows 的系统拖动都分得清（2026-12-26 改）：Windows 按 Esc 返回 `DRAGDROP_S_CANCEL`，松开返回 `DRAGDROP_S_DROP`，位置在松开的那一刻取，因为对方随后可能要复制很久的文件。`LnvDragOutEventData` 为此加了 `dropped`、`outside`、`x`、`y`，`LnvEvent` 仍是 72 字节。X11 和 Wayland 只说没有完成，macOS 没有核实：那里没有人收下时一律 `cancelled = true`。要不要删原件只看 `remove_source`。

### 3.4 预览

- **界面内**：直接画 `preview` 指向的活节点，不截图。列表画被按下的那一行，多行时下面再露出一两张空白卡片的边（各 4 DIP），加数字角标；下面的行只看得见边，所以不生成它们的内容（2026-12-25 改，原来写的是画前 3 行）。这一行由列表的委托另外生成一份，来源行滚走、回收都不影响。右下角的小图标表示复制、移动、链接或不能放。
- **系统拖动**：开始拖动时 App 就把预览画进一张不超过 256×256 像素的离屏图，异步读回（读回缓冲已有，`gpu.h`）。鼠标到达窗口边缘时通常已经好了；没好就不带图，不等。Wayland、macOS、Windows 都把图交给系统画，X11 用现有的预览窗口。
- 应用想画自己的样子：把一个不在树里的节点交给 `preview`。
- 预览按布局的大小画，不带节点自己和外层的 `transform`。这样框、抓住的位置、数量角标和交给系统的图用的是同一个大小。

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

五个新事件，编号 32–36。25、26 已被组合键占用，`RFC-0025` 原定给捏合等手势的 25–27 因此要改号；这里从 32 开始，把 27–31 留给它。

| 事件 | 发给 | 时机 |
|---|---|---|
| `onDragPrepare` | 被按下的节点，向上冒泡 | 要开始拖动 |
| `onDragOver` | 目标 | 进入、移动、修饰键变化，或者脚下的内容因为滚动变了 |
| `onDragLeave` | 目标 | 离开、取消、换了目标 |
| `onDrop` | 目标 | 松开，并且内容已经取到 |
| `onDragFinish` | 来源 | 结束，恰好一次 |

只写 `dropTypes` 和 `onDrop` 就够用：类型对得上就接受，动作按修饰键。要按位置改变主意，才写 `onDragOver`。

**没有人处理 `onDrop` 的目标**（2026-12-25 补）照样参加找目标，也会高亮，但放下去等于没有收下：`action` 是 `NONE`，来源不删原件。`.lnvl` 里写的名字没有登记、命令不存在或停用时一样。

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
    const LnvDragItems *items;         /* never NULL; items->ui is NULL unless a list of this program is dragged from */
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
    const LnvDragItems *items;         /* never NULL, as in onDragOver */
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
3. 目标变了，先发旧目标的 `onDragLeave`，再发新目标的带 `ENTERED` 的 `onDragOver`。例外（2026-12-25 补）：指针从外层目标走进它里面的另一个目标时，要先问里面的收不收，才知道外层要不要离开，所以里面的 `onDragOver` 在前，外层的 `onDragLeave` 在后；里面的拒绝，外层就不离开。
4. 界面在静止的鼠标下变了（滚动、展开、数据变化），下一帧重新找一次。每帧最多一次；松开之前再找一次，保证 `onDrop` 和最后显示的一致。
5. **不能放进自己里面**，否则新的一份会随原件一起被删掉。目标在被拖的东西里面时，当作不存在，外层的照常问。被拖的东西是：
   - `preview` 在树里，并且在来源里面，或者来源在它里面（拖把手、预览是整张卡片）：就是 `preview`；
   - 来源是列表、表格、树：被拖的那几行，预览只是其中一格时也一样。从一行拖进另一行里的格子可以；
   - 两样都没有时是来源本身。自己做的看板替卡片发起拖动时，`preview` 要指向那张卡片，否则整块看板都放不进。

   来源自己仍然可以是目标，这时 `remove_source` 为假。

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

`canReorder = true` 后，列表自己会拖起选中的行、画插入线、滚动、处理键盘，最后给应用一个 `onDrop`，`items->list` 就是它自己。应用没有另外给内容时，这种拖动只允许 `MOVE`，也不离开窗口。**框架不改应用的数据**：行在应用的模型里，只有应用能移动。没有 `onDrop` 就什么也不会动。`both` 时一行的上下各四分之一是“之间”，中间一半是“之上”。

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
 * In a list with selectionMode "none" it moves the row that has the focus. Rows that are not next to each other come
 * together first.
 * @thread owner-thread
 * @return LNV_OK (also at the end, where nothing moves, and without a row to move), LNV_ERR_INVALID_ARGUMENT,
 *         LNV_ERR_STALE_HANDLE (also if the application destroyed `list` in something that this called),
 *         LNV_ERR_PRECONDITION (canReorder is off, drag and drop is not enabled, or the UI can only be read now),
 *         LNV_ERR_BUSY (a drag is running), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD.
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

- **多选**：按下已经选中的行时先不动选择，松开且没有拖动才变成单选。现在是按下就变（`widget_list_view.c`），多行拖不动。只限鼠标、没有按修饰键的时候；触摸和键盘不变。按下没有选中的行：先选中它，再拖它一行。`selectionMode = "none"` 的列表也能拖。
- **大列表**：`ranges` 直接借用选择集里的区间，选中 1000 万行仍然只有一个区间，不逐行调用应用。超过 16 个区间的移动以 `RESET` 通知，之后靠键恢复选择，沿用现有的 4096 行上限（`KI-049`）。
- **数据在拖动中变化**：插入、删除、移动时，区间和插入位置跟着调整，用的是选择集现有的那段代码。`RESET` 后用键找不回来的，取消拖动。
- **放回原处**（移动后顺序不变）不发 `onDrop`。
- **树**：拖一个节点就是拖整棵子树，所以同时选中的下级不重复列出。不能放进自己或自己的下级，不用应用检查。放在展开的节点下边缘是“成为第一个孩子”；放在一组最后一行的下边缘时，鼠标越靠左，层级越高。
- **标签**：`TabView` 在自己的标签栏里换位置，拖动的标签跟着鼠标，别的标签让开。拖到另一组、拖出去成为窗口是 `DockSpace` 的事（`T5-UI-07`）：行为照本文，让位用同一份代码，但不带上整个拖放引擎（`RFC-0023` §2.7，2027-01-01）。
- 网格里“之间”按阅读顺序算，插入线是竖的。

2026-12-25 补（实现第 3 个 PR 时定的）：

- **自己的行在自己的列表里没有类型**：`type` 是 `""`，`data` 是 NULL，`data_size`、`file_count` 是 0，要移动什么看 `items->list` 和 `items->ranges`。应用在 `onDragPrepare` 里另外给了内容也一样。确实要那份内容的，在 `onDragOver` 里用 `lnv_ui_drop_accept(ui, LNV_DRAG_ACTION_MOVE, "类型")` 点名。
- **自己的行在自己的列表里只有 `MOVE`**，不看修饰键、来源的 `allowed` 和自己的 `dropActions`。
- **最后一行之后的空白**算“最后一行后面”：`before`、`both` 时是 `BEFORE`、`index` 等于行数，插入线在末尾。横向列表、网格同理。`CONTROL` 只在列表是空的，或者 `dropPlaces = "on"` 时出现。
- **不能放到自己身上**：`on`、`both` 时被拖的行不是目标。`both` 时在它的中间算“之间”。
- **按下已选中的行，松开时才变单选**，对所有能多选的列表和表格都这样，和有没有打开 `canReorder` 无关。
- **拖动中被删掉的行**从这次拖动里去掉，一行都不剩才取消。`RESET` 之后用键找回，找不到的同样去掉；一次拖动超过 4096 行、或者模型没有键时不记键，`RESET` 就取消。换模型一律取消。模型在被问到键的时候改变也算在内：问几次都在变，就当作不知道。
- **事件里的行号都是模型里现在的行号**（2026-12-25 补，#492 审查后）。列表把模型的变化攒到下一次更新才算进来，应用却是拿行号去查自己的数组。所以 `onDragPrepare`、`onDragOver`、`onDrop`、`onDragFinish` 之前，列表先把变化算进来，插入位置仍在用户看到的那一行前面；来源在另一个 `LnvUi` 时，那边的列表也一样。`onDrop` 的内容生成时模型又变了，也跟着走。一个事件里靠里的控件先改了模型，外面的控件拿到的仍是事件开始时的行号。
- **算不清行号时不移动**：在委托或模型的函数里调用 `lnv_ui_move_selected`、`lnv_ui_start_drag`，而那个列表还没有把模型的变化算进来（也可能是同一个模型的另一个列表先听到了），返回 `LNV_ERR_BUSY`；松手时模型仍然每次一问就变，就当作没有放下，`onDragFinish` 里没有行。宁可不动，也不移动别的行。
- **放下之后，放下的第一行要看得见**：列表保持正在看的内容不动，放到最上面一行之前的行会在画面之上，所以再滚到它那里。应用没有照 `onDrop` 说的位置放（以后才移动，或者自己排序）时不滚动。用键盘、命令、读屏移动时总是滚到那些行。
- **网格两行之间的空隙**算离得近的那一行的，和两个格子之间的空隙一样，插入线也画在那一行。
- **按下已选中的行不动 Shift 的起点**：拖动取消之后，Shift 仍从原来的起点选，列表和表格一样。
- **按下之后、开始拖动之前行变了**：拖的还是按下的那一行，它已经被删掉就不开始。模型每次被问到键都在改变，问不清选中了哪些行时，只拖按下的那一行。
- **行变淡**：被拖的行带 `LNV_STATE_DRAGGED`，按 `drag.sourceOpacity` 画淡；滚进来的新行也一样。
- 内置的列表和表格不经过下面两个回调，用内部的一张函数表：区间要直接借用选择集，预览要请委托生成，这两样回调给不了。没有打开拖放的程序不会链接进这张表。

2026-12-25 补（实现第 4 个 PR 时定的），树：

- **认节点只用编号（id）**，不用行号，也不问模型。`items->ids` 按从上到下的次序；同时选中的下级不列。`ranges` 是空的。
- **展开着的下级跟着走**：整棵子树变淡，移动之后原来展开的节点仍然展开。插入位置按整棵子树算，不会落进自己中间：指针在它自己或它的下级上时，落点在整棵子树的前面或后面。
- **`index` 是移动之前的次序**，和列表一样；`key` 是紧跟在后面的那个兄弟的编号，放在最后时是 0。`LNV_DROP_ON` 时 `key` 是放进去的那一项，`index`、`parent` 说的是那一项自己在哪里，放到它下级的第几个由应用定（一般是最后）。
- **一行的上边缘总是“在它前面”**；下边缘看横向位置：展开着的，是它的第一个孩子前面；一组里最后一行，越靠左层级越高；展开了但没有孩子的，可以选“放进它”或“放在它后面”。最后一行之后的空白是最外层的末尾。从右到左时镜像。
- **不能放进自己**，另一个 `TreeView` 显示同一个模型时也查得出来（编号相同）。
- **停留 700 ms 展开的节点，指针离开后不收起。** 按 Esc 取消也不收起。
- **模型变了**指的是节点增、删、移动。树在每次发事件之前先把变化读进来，再按编号找拖着的节点、按下的节点和插入位置；`RESET` 不需要另外的键。拿走又放回来的节点找得到；拖着的全没了，下一次更新取消。插入位置后面的那个兄弟没了，或者换了上级，这个位置就没有了。
- **`onDrop` 之后编号不再改**：`onDragFinish` 里的 `items->ids` 是放下的那些，应用把它们放进收起的节点、或者删掉了也一样。
- **预览**只有按下的那一项的内容，没有缩进和箭头。
- 按下已选中的一项，松开时才变单选，和列表、表格一样，与有没有打开 `canReorder` 无关。

标签页：

- **`items->ranges` 是那一个标签**，`place.index` 是移动之前的下标，`place.key` 是 0。应用在 `onDrop` 里调用 `lnv_node_insert_before(ui, 标签页, 拖的那一页, 第 index 页)`。
- **被拖的标签跟着指针走**，不超出标签条，画在别的标签上面；别的标签让出空位。没有另外的预览，也不画插入线。落点是离这个标签最近的空位，不看指针在哪个标签上，所以宽窄不一的标签不会来回跳。让位没有动画。
- 指针在整个 `TabView` 上都算；离开后标签回到原处，这时松开什么也不变。应用拒绝时标签仍然跟着走，别的不让位。
- **应用在 `onDragPrepare` 里另外给了内容**，就照普通的拖动：有预览（标题），在自己的标签条里画插入线。
- 从关闭钮、溢出箭头、禁用的标签和页的内容上按下，不会开始拖标签。按下标签时照旧先选中它。
- 标签条放不下时，指针在标签条两端自动滚动，页的内容不滚。
- **别的内容停在另一个可用的标签上 700 ms，切到那一页**，不论 `TabView` 收不收；拖的是这个 `TabView` 自己的标签时不切。
- 页在拖动中增删、移动，拖着的标签和空位按页找；拖着的那一页不在了就取消。

**移动正看着的页**（会影响现有程序）：用 `lnv_node_insert_before`、`lnv_node_append` 在同一个 `TabView` 里移动页，看的还是原来那一页，页里的焦点、滚动位置、动画和打开的弹出层都不动，不发 `FOCUS_LOST`、`FOCUS_GAINED`；全部移动完之后 `selectedIndex` 才跟着变，下标真的变了发一次 `onTabChange`。以前会换成旁边的页。和在前面删除一页时一致；在前面插入一页还不是这样（KI-2130）。应用在双向绑定的模型的 `set` 里直接写别的 `selectedIndex`，按写的算，只发一次。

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
    LnvDragAction allowed;             /* by the source; COPY when the system does not tell. With `session`: to other programs */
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
 * Receive the drags of other programs on all windows, with their types and actions and the possibility to refuse (RFC-0040 §6). `fn`
 * answers during the call, because Windows wants to know at once what the cursor shall look like. This replaces LNV_EVENT_DROP_*:
 * they are not produced while there is a handler. `fn` NULL ends it, and calling it again only changes `fn` and `user`.
 *
 * `fn` runs inside lnv_platform_poll_event and _wait_event, and on Windows also inside lnv_platform_start_drag. A wait ends after it.
 * It gets LNV_DROP_PHASE_OVER for every movement, then either LEAVE, or once more OVER and DROP with the content of the type that it has
 * asked for. It must not take events, start a drag or destroy the platform; closing a window takes effect afterwards, and there is no
 * LEAVE for a window that is closed. An answer that `allowed` does not contain counts as LNV_DRAG_ACTION_NONE; only for a drag with
 * `session` it may be LNV_DRAG_ACTION_MOVE nevertheless (§3.3).
 *
 * On Windows the content is fetched while the program that has it waits: if it is slow, this thread waits, too. For files
 * LNV_DRAG_ACTION_MOVE is never allowed: that program would delete them before you have copied them.
 * @thread platform-thread
 * @return LNV_OK, LNV_ERR_UNSUPPORTED (so far everywhere but on Windows, and with the host backend: nothing is written to the log, the
 *         events come as before), LNV_ERR_PRECONDITION (inside `fn`), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO, LNV_ERR_INVALID_ARGUMENT,
 *         LNV_ERR_WRONG_THREAD. After an error everything is as before.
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

**2026-12-26 补（Windows 的接收，第 5 个 PR 的前一半）**：

- 处理函数里不能取事件、开始拖动、换处理函数、销毁平台（`LNV_ERR_PRECONDITION`）；关窗口推迟到下一次取事件，因为 OLE 还没有用完它。可以用剪贴板。
- 取内容时系统会继续派发消息，所以取一份慢的内容途中可能又来一次拖动：一律拒绝。
- 处理函数返回后，正在等的 `lnv_platform_wait_event` 会结束，这样改动能画出来。
- 正被拖过的窗口关掉时没有 `LEAVE`。
- 别的系统现在返回 `LNV_ERR_UNSUPPORTED`，不写日志（App 每次都会问一遍），旧事件照旧。
- 界面正在自己的更新或事件处理里时，App 直接拒绝。只有一种情况会这样：应用在事件处理函数里调用 `lnv_platform_start_drag`，`DoDragDrop` 就在那里面转（KI-2161）。按 §6.2 第 2 步由 App 来启动之后就不会了。

**旧事件 `LNV_EVENT_DROP_*`**：没有打开拖放的程序完全照旧。打开之后默认不再产生，没有控件接受的内容就拒绝，光标如实显示。还有旧代码的应用带上 `LNV_APP_DRAG_DROP_OLD_EVENTS`：没有控件接受的文件和文字，由 App 答“复制”，松开后按原来的顺序产生旧事件。把 `dropTypes` 写在根控件上是等价的新写法。

### 6.2 交给系统

在 `LnvDragDesc` 末尾加两个字段（按 `size` 判断有没有，旧程序不受影响）：

```c
    const LnvDataOffer *offer;            /* default NULL; content made on demand, taken over on LNV_OK */
    void *session;                        /* default NULL; comes back in LnvDropInput.session */
```

`LnvDragOutEventData` 加 `bool remove_source`，意思同 §3.3；2026-12-26 又加了 `dropped`、`outside`、`x`、`y`（§3.3）。它从 24 字节变成 32 字节，`LnvEvent` 仍是 72 字节。

过程：

1. 指针离开客户区，或者系统能告诉我们鼠标下是别的窗口（Windows、X11、macOS；Wayland 不能）。
2. 等本次 `lnv_ui_update` 结束，App 才调用 `lnv_platform_start_drag`：`DoDragDrop` 会一直占住线程，不能在事件处理函数中间进去。
3. 没有给别的程序的内容时，或者只许移动而别的程序又不许移动时（§3.3），用私有类型 `application/x-lunivect-drag` 占位，别的程序不认识，自己的其他窗口靠 `session` 认出来。带 `STAY_INSIDE` 的不走这一步，光标显示“不能放”。
4. 交不出去的时候（别的程序在拖、触摸和笔、`STAY_INSIDE`）仍然要问“鼠标下是不是别的窗口”：是的话，松手就是没有人要，不能放进用户看不见的控件；那个窗口不是本程序的，`outside` 才为真（2026-12-26 审查时补）。
5. 拖动期间线程被系统占着，所以 `lnv_app_quit` 要先取消拖动；被关掉的窗口要等松手才能真的销毁，先隐藏（2026-12-26 审查时补）。
6. 启动失败（没有这个能力、X11 上抢不到指针）就留在界面内继续拖，不报错。返回 `LNV_ERR_BUSY` 时，过半秒、指针还在外面就再试一次，鼠标不动也试；别的错误不再试。

**同一个桌面同时只能有一次拖动**（2026-12-26 实测）。别的程序正在拖，或者卡在拖动里时，`DoDragDrop` 在 2 ms 内返回 `E_FAIL`，一个回调都没有。`lnv_platform_start_drag` 这时返回 `LNV_ERR_BUSY`：没有结束事件，指针仍归窗口。所以“指针取消”要等第一个回调来了才发，在那之前系统还可能拒绝。旧程序（没有 `offer`、`session`）也是这样，以前它们得到的是 `LNV_OK` 和一个 `LNV_ERR_IO` 的结束事件。自己的窗口站隔不开这个限制，所以测试不能调用真的 `DoDragDrop`：卡住一次，用户所有的程序都拖不动。

**结束以后还会有人来要内容**（2026-12-26 实测，按 Esc 后 2.2 秒）：答 `DV_E_FORMATETC`，不碰已经放掉的东西。

| | 需要什么 | 说明 |
|---|---|---|
| Windows | OLE 单线程套间，鼠标键按着 | [触摸和笔不能从自己的处理函数里启动](https://learn.microsoft.com/en-us/windows/win32/api/ole2/nf-ole2-dodragdrop)，要等系统合成的鼠标消息；第一版触摸和笔留在窗口内 |
| macOS | 按下时的 `NSEvent` | 拖了 20 步、按下已经过了 1.2 秒再启动也可以（实测，§16.2 第 6 条） |
| X11 | 指针捕获 | 现有代码；先放开 SDL 的捕获再抢，没有核实 |
| Wayland | [按下时的序号，并且按键还按着](https://wayland.app/protocols/wayland#wl_data_device:request:start_drag) | 现有代码已经跟踪真实的按下序号 |

**Windows 上拖动期间继续画。** `DoDragDrop` 会一直占住线程，不处理的话插入线和边缘滚动就看不到。做法：复用缩放窗口时的那条路（`lnv_platform_set_live_resize_callback`），由一个 10 ms 的定时器以及 `QueryContinueDrag`、`GiveFeedback`、`DragOver` 三个回调驱动，都走平台里同一个入口（每 4 ms 最多一次），App 再限制成每个刷新周期最多一帧。2026-12-26 用真鼠标测过（Windows 11 26300）：

| | 间隔 |
|---|---|
| `DoDragDrop` 分发 `WM_TIMER`（定时器设 10 ms） | 中位数 15.6 ms，95 % 在 40 ms 以内，最长 148 ms（进入资源管理器窗口时） |
| 鼠标在动时的回调 | 中位数 1 ms |
| 鼠标不动时的 `QueryContinueDrag`、`GiveFeedback` | 中位数 6～7 ms，最长 67 ms |

**系统在等我们，所以每次回调都不能久**（2026-12-26 审查时改）。交换链没有名额的窗口这次就不画，等下一次回调；不能调用 `lnv_gpu_swapchain_acquire` 去等，它最长等一秒，每个窗口一次（锁屏、窗口在别的虚拟桌面上时会遇到）。应用自己用 `lnv_platform_start_drag` 加 `offer` 开始的拖动也一样。

只靠定时器就有约 60 帧，回调让它跟得上更高的刷新率。别的线程发来的消息也照常分发。只有用了 `offer` 或 `session` 的拖动才这样做，旧程序的行为不变。

**macOS 上拖动期间继续画**（2027-01-01）。系统的调用 1～3 ms 就返回，但随后第一次取事件会一直占到松开。做法：有 `offer` 或 `session` 的拖动，`lnv_platform_start_drag` 自己取事件等到结束，期间一个每 8 ms 一次的定时器（加在 `NSRunLoopCommonModes` 里，占着的时候也走）经过同一个入口出帧。没有这两样的旧拖动和以前一样马上返回。程序自己取消时，往自己的事件队列放一个 Esc：系统先让图像飞回去，约 0.6 秒后才说结束，所以窗口要关时先隐藏。检查过按键之后、系统开始之前松开的（例如 `provide` 列文件名用了半秒）也不会卡住：松开的事件还在队列里，约 0.2 秒后结束，当作在那里松了手。

### 6.3 各平台怎么接收

| | 做法 | 来源不可信时要防的 |
|---|---|---|
| Windows | 自己的 `IDropTarget`，关掉 SDL 的（`SDL_SetEventEnabled(SDL_EVENT_DROP_FILE / DROP_TEXT, false)`）。COM 的写法沿用 `drag_out_win32.c` | `CF_HDROP` 的偏移和结尾、`HTML Format` 的偏移、`HGLOBAL` 的实际大小、非法 UTF-16 |
| macOS | 在内容视图上盖一个点不到的子视图（`hitTest:` 返回空）并登记类型，系统就问它，不再问 SDL 的窗口（`drop_in_cocoa.m`）。类是运行时造的：写在源文件里的 Objective-C 类会进每一个程序 | 类型数量和长度、URL 指向的位置 |
| X11 | 用现有的事件钩子先于 SDL 处理 `Xdnd*` 消息。和对外拖放共用 INCR 与超时代码 | 窗口随时消失、类型列表过长、`XdndTypeList` 不是 `ATOM`、伪造的 `ClientMessage`、INCR 声称的大小 |
| Wayland | 复用 `drag_out_wayland.c` 自己的 `wl_data_device`（平时在默认队列，悬停期间切到平台线程的悬停队列，确保先于 SDL 分派并在 `drop` 回调内当场发 `receive`） | 对端不关管道、类型过多、来源中途取消、放下后再来消息；SDL 那一份 `wl_data_device` 也会答复或销毁自己的 `offer` |
| 宿主后端 | 宿主直接调用 `lnv_ui_drop_input`（§6.5） | 宿主负责，上限照样检查 |

**Wayland 三类桌面的多 `wl_data_device` 行为与我们的分派次序（2027-01-01 补）**：因为 SDL 已经创建了一份 `wl_data_device`，剪贴板或拖放打开后本进程会有两份 `wl_data_device`，三类桌面合成器的行为不同：

1. **只发给最新一份（GNOME / Weston）**：我们的 `wl_data_device` 建得比 SDL 晚，因此 SDL 收不到拖放。未装 `set_drop_handler` 但剪贴板持有 `wl_data_device` 时，我们关掉 SDL 的 `DROP` 事件，复用同一套悬停与读取代码自己发旧的 `LNV_EVENT_DROP_BEGIN / POSITION / FILE / TEXT / COMPLETE`（只认 `text/uri-list` 与文字、只答 `COPY`）；从未用过剪贴板的程序仍完全由 SDL 处理。
2. **每份都发，新的在前，不调 `finish` 就销毁会取消来源（wlroots / sway 等）**：SDL 在放下时销毁它那份 `offer` 而不调 `finish`，会导致合成器取消整个来源。
3. **每份都发，旧的在前，放下后销毁会向来源发 `dnd_finished`（KDE 等）**：SDL 先收到 `drop` 并销毁它那份 `offer`，来源收到 `dnd_finished` 后多半立即释放；若我们的 `receive` 晚于 SDL 发出，数据就会丢失。

因此，平时除对外拖出外的所有 Wayland 代理（含 `wl_data_device`、`wl_data_offer`、剪贴板 `wl_data_source`）均在连接的默认队列上由平台线程随 SDL 事件循环一起分派（空闲时不多线程、不多醒）；进入拖动悬停（`enter` 到 `leave`/`drop` 处理完）时，把 `wl_data_device` 和该 `offer` 切到平台线程私有的悬停队列，事件循环先读并分派悬停队列、再跑 `SDL_PollEvent`，并在 `drop` 回调内当场发 `wl_data_offer.receive` 与 `flush`。这样无论合成器先发给旧设备还是新设备，我们的 `receive` 总先于 SDL 销毁它的 `offer` 到达合成器；退出悬停后切回默认队列并将悬停队列分派到空。来源被取消后，若已读到完整数据仍算成功，若读到 0 字节且来源已消失则按 `LNV_ERR_IO` 报告。

合成器定的是“移动”、应用放下时却答了“复制”，我们销毁 `offer` 而不调 `finish`：来源会当作取消，什么都不删。放下的位置用松手前最后一次移动的位置，哪怕那次移动和 `drop` 是一起读到的。别的程序拖文字过来时按住 Shift 还不会变成“移动”（KI-2405）。

别的程序拖来的**文件**，“移动”只在 Windows 上提供：那里有明确的约定让目标自己搬走、来源不删。这时 `onDrop` 的 `action` 是 `MOVE`，由应用移动文件（可以放到工作线程），平台答复来源“不要删”。这是 §2.2 那条规则唯一的例外。XDND 和 Wayland 的“移动”表示来源随后删除（[Wayland](https://wayland.app/protocols/wayland#wl_data_source:event:dnd_finished)），而应用收到的只是路径，复制往往还没做完，会丢文件。这些平台上只给 `COPY`、`LINK`；macOS 也是，那里没有告诉来源“不要删”的办法。文字、图片没有这个问题：答复来源之前内容已经在手里。

具体的答法（2026-12-26 补）：应用对文件答“移动”时，平台给来源的数据对象写 `Performed DropEffect` = 无、`Logical Performed DropEffect` = 移动，`Drop` 返回的效果是“复制”。来源只在两处都是“移动”时才删（§3.3），所以无论它看哪一处都不会删。

Windows 上还要在 `IDropTarget` 的四个方法里转告系统的 `IDropTargetHelper`（2026-12-26 补，KI-2160），否则来源自己的半透明图像拖到我们的窗口上就看不到，只剩光标。这个对象在装拖入处理函数时创建，创建不了也不影响拖放。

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
     * `offer`; it owns nothing after an error, and the drag then goes on inside. `allowed` is for other programs (§3.3): over a
     * window of this one the UI can answer LNV_DRAG_ACTION_MOVE although that is not in it; tell the system one that is. */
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
 * Put content on the clipboard that is made when somebody pastes it (RFC-0040 §7). Replaces the clipboard. Pasting can come
 * minutes later: what `offer->user` points to has to be the content of the moment of copying, not data that is still edited.
 *
 * On Windows `offer->provide` runs when a program asks for one of the types, inside lnv_platform_poll_event / _wait_event or any
 * other call that talks to Windows; that program waits for up to 30 s. While it runs, the functions of the clipboard and
 * lnv_platform_start_drag return LNV_ERR_PRECONDITION, and closing a window takes effect afterwards. If it fails, that program
 * gets nothing, and the clipboard stays as it is. `offer->release` runs as soon as nobody can ask any more: another program has
 * copied something, the clipboard was set or cleared here, everything has been made, or the platform was destroyed;
 * lnv_platform_destroy first makes what has not been asked for, as lnv_platform_clipboard_flush does.
 *
 * Elsewhere, and with the host backend, everything is made at once, and `release` runs before the function returns. Types that fail,
 * or pass 64 MiB together, are left out then; if none remains, the clipboard does not change and the first error is returned.
 * With a host that only has a clipboard for text, "text/plain" is copied.
 *
 * If there are "text/plain" and "text/plain;charset=utf-8", only the first of them is asked for. "text/uri-list" is a list of files
 * for other programs on Windows only if it names nothing but local files. Small content that is there already is copied faster with
 * lnv_platform_clipboard_set_data.
 * @thread platform-thread
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL, no types, an invalid or repeated type), LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_PRECONDITION (inside `provide`), LNV_ERR_BUSY (another program holds the clipboard), LNV_ERR_UNSUPPORTED (no
 *         clipboard: the host has none, Android), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO, LNV_ERR_WRONG_THREAD, or an error of `provide`.
 * @ownership Copies the type names; takes over `offer` on LNV_OK, else leaves it to the caller.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_clipboard_set_offer(LnvPlatform *platform, const LnvDataOffer *offer);

/**
 * Make all content of the offer on the clipboard now, so that it stays when the program ends. Does nothing when the clipboard belongs
 * to somebody else. Types that fail, or pass 64 MiB together, are gone when the program ends; the others stay.
 * lnv_platform_destroy does the same, so this is for programs that end in another way, or that want to have it behind them.
 * @thread platform-thread (blocks while the content is made)
 * @return LNV_OK, LNV_ERR_UNSUPPORTED (Linux: on Wayland nothing can keep the content, and on X11 it is not implemented yet to
 *         hand it to a clipboard manager), LNV_ERR_PRECONDITION (inside `provide`), LNV_ERR_BUSY, LNV_ERR_OUT_OF_MEMORY,
 *         LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD.
 * @ownership None.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_clipboard_flush(LnvPlatform *platform);

/**
 * Gets what lnv_platform_clipboard_read_async has read. `result` is LNV_OK, or why there is no data: LNV_ERR_NOT_FOUND (the type is
 * not on the clipboard), LNV_ERR_TIMEOUT (the program that has it, or that holds the clipboard, takes too long),
 * LNV_ERR_LIMIT_EXCEEDED (more than 64 MiB), LNV_ERR_INVALID_DATA, LNV_ERR_CANCELLED, LNV_ERR_OUT_OF_MEMORY or LNV_ERR_IO.
 * `type` is what has been read; `data` (NULL if `size` is 0) is valid during the call. It may do everything but take events and
 * destroy the platform.
 * @stability experimental
 */
typedef void (*LnvClipboardReadFn)(void *user, LnvResult result, const char *type, const uint8_t *data, size_t size);

/**
 * Read the clipboard without waiting for the program that has the content: `fn` runs exactly once, inside a later
 * lnv_platform_poll_event or _wait_event, also after lnv_platform_clipboard_cancel_read (LNV_ERR_CANCELLED) and when the platform is
 * destroyed. `type` may end in "/" + "*", such as "image/" + "*": the first type on the clipboard that fits is read.
 * Only Windows reads on another thread so far; elsewhere the content is read inside that later call, which can take as long as
 * lnv_platform_clipboard_get_data.
 * @thread platform-thread
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED (more than 8 reads at once), LNV_ERR_UNSUPPORTED,
 *         LNV_ERR_PRECONDITION (inside LnvDataOffer.provide, or while the platform is destroyed), LNV_ERR_OUT_OF_MEMORY,
 *         LNV_ERR_WRONG_THREAD.
 * @ownership Copies `type`; borrows `user` until `fn` has run. `out_read_id` may be NULL.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_clipboard_read_async(LnvPlatform *platform, const char *type,
                                                    LnvClipboardReadFn fn, void *user, uint64_t *out_read_id);

/**
 * End a read early. Its `fn` still runs, with LNV_ERR_CANCELLED, inside a later lnv_platform_poll_event or _wait_event.
 * @thread platform-thread
 * @return LNV_OK, LNV_ERR_NOT_FOUND (it has already ended), LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (inside
 *         LnvDataOffer.provide), LNV_ERR_WRONG_THREAD.
 * @ownership None.
 * @stability experimental
 */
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

`lnv_platform_clipboard_set_data` 保留：内容小、已经是成品时用它更快。微软测得[100 KiB 以下的成品数据，延迟提供反而更慢](https://learn.microsoft.com/en-us/windows/win32/dataxchg/clipboard-operations#delayed-rendering)。两者共用同一张格式表和同一套检查。

**`release` 什么时候来**：没有人会再来要的时候。除了别人复制了东西、我们自己改了剪贴板、平台销毁，还有全部类型都已经生成的时候——系统存着，不会再来要，应用不用一直留着那份数据。恰好一次。

**`provide` 里不能做什么**：剪贴板的全部函数、`lnv_platform_start_drag`、取事件、销毁平台都返回 `LNV_ERR_PRECONDITION`；关窗口推迟到下一次取事件。对方要内容的消息会在我们等别的事时到来，这时可能正嵌在那个窗口的系统调用里。

### 7.2 各平台

| | 按需生成 | 退出后还在吗 | 不卡界面地读 |
|---|---|---|---|
| Windows | `SetClipboardData(格式, NULL)`，收到 `WM_RENDERFORMAT` 时生成。现有的纯消息窗口就能收到（实测） | 在。销毁窗口时系统发 `WM_RENDERALLFORMATS`，那时全部生成（实测可行）；我们在 `lnv_platform_destroy` 里主动做 | 工作线程打开剪贴板读。对方生成得慢时最多等 30 秒，然后得到 `ERROR_TIMEOUT`（实测 30.0 秒） |
| macOS | `NSPasteboardItemDataProvider`（`offer_cocoa.m`）。对方来要时在我们的主线程生成，我们忙多久它等多久（忙 1 秒，它等了 963 ms） | 主动把每种类型读一遍，内容就留下了（实测，`flush` 和 `lnv_platform_destroy` 都这样做）。苹果只说[经 `terminate:` 退出时可能会来要](https://developer.apple.com/documentation/objectivec/nsobject-swift.class/pasteboard:providedatafortype:)，所以不依赖它 | 不能在别的线程读（§16.2 第 6 条），所以 `read_async` 在下一次取事件时在主线程读，仅此平台会等 |
| X11 | 协议本来如此 | 要有剪贴板管理器接手（[`SAVE_TARGETS`](https://www.freedesktop.org/specifications/clipboard-manager-spec/)）；SDL 没有做，自己做 | 自己收，INCR，5 秒没有进展才放弃 |
| Wayland | 协议本来如此 | 协议没有办法；有的桌面自带管理器会提前读走 | 自己的 `wl_data_offer`，非阻塞管道 |
| Android | 没有：Android 后端还没有剪贴板（`T7-AND-01`），返回 `LNV_ERR_UNSUPPORTED`。有了之后立即生成 | 在 | 同步读，系统服务很快 |
| 宿主后端 | 立即生成，调用现有的 `set_clipboard_data` | 由宿主决定 | 调用现有的 `get_clipboard_data`，下一次 poll 通知 |

- **生成失败**：Windows 上对方得到空结果，格式仍然列着，下次还会再来要（实测）。所以 `provide` 失败不清空剪贴板。
- **生成太慢**：Windows 上 30 秒后对方放弃；别的平台由对方决定。`provide` 占着我们的界面线程。要花几秒的内容，应用应该在复制时就用工作线程准备。
- **剪贴板历史、远程桌面**这类程序会在复制之后马上把常见格式都读一遍，那时延迟提供省不了时间（Win+V 读哪些格式，没有核实）。
- **X11 不再经过 SDL**：用 `drag_out_x11.c` 的选区收发代码处理 `CLIPBOARD`，§1 的两个问题（清空别人的剪贴板、大数据不分段）随之消失。Wayland 同理。

**2026-12-26 补（第 1 个 PR） / 2027-01-01 补（第 6、7 个 PR，X11 & Wayland）**：

- **macOS 从 2027-01-01 起按需生成**；`read_async` 在下一次取事件时同步读，和 `get_data` 一样慢；`flush` 在 macOS 没有要做的事。**X11 已在第 6 个 PR 中按上表实现**：不再经过 SDL3，支持按需生成（`set_offer`）、64 MiB 内 `INCR` 分段收发（`KI-2062`）、5 秒空闲 / 30 秒总超时且超时不抢所有权（`KI-2061`）、非阻塞 `read_async`、`SAVE_TARGETS` 交接给 `CLIPBOARD_MANAGER`（无管理器返回 `LNV_ERR_UNSUPPORTED`，`lnv_platform_destroy` 最多等约 1 秒），以及 XDND v5 拖入（外部文件只允许 `COPY`/`LINK`、异步 `XdndSelection`/INCR 拉取与 7 类不可信对方防护）。**Wayland 已在第 7 个 PR 中按上表实现**：不再经过 SDL3，除对外拖出（`wl_data_source` 及其写任务留在私有队列和后台线程）外，全部代理与剪贴板/拖入均在平台线程的默认队列上随 SDL 事件循环分派（`set_selection` 往返用平台线程单独队列、拖入悬停用平台线程悬停队列，空闲时不多线程不多醒）；自有 `wl_data_source`/`wl_data_offer` 支持按需生成、真实输入序号与焦点校验（无焦点或被合成器拒绝返回 `LNV_ERR_PRECONDITION`，无 seat/ddm 返回 `LNV_ERR_UNSUPPORTED`）、非阻塞写（放大管道缓冲、防 `SIGPIPE`）与非阻塞读（5 秒空闲 / 30 秒总超时 / 64 MiB 上限 / 1 字节滴水防护）、`flush` 返回 `LNV_ERR_UNSUPPORTED`，以及入站拖放（悬停队列先于 SDL 发出 `receive`、放下后按合成器最终 `dnd_action` 给 `proposed`、外部文件禁 `MOVE`、零协议错误；用过剪贴板但未装处理器时由同一套代码发旧 `LNV_EVENT_DROP_*`，从未用过剪贴板时仍全交 SDL）。上表其余一行（macOS）是第 8 个 PR 的目标。
- **Windows 上等着打开剪贴板时要继续回答别的程序**。占着剪贴板的程序可能正在等我们生成内容：只睡眠的话两边互相等，实测 1.5 秒打不开；等的时候放行别的线程发来的消息，156 ms 就好了。
- **读的线程要有自己的窗口。** `OpenClipboard(NULL)` 时，两个都不带窗口的程序不会互相挡住，后来的会把剪贴板抢走，前一个读到一半就失败（实测）。
- **读的线程不用平台的任何东西**，销毁平台时也不等它：对方不回答时它要卡 30 秒。
- **空内容**：Windows 不接受 0 字节的块。我们放 1 个字节，并在自己的长度记录里注明是空的；别的程序看到的是 1 个 0 字节。
- **CF_DIB 和 CF_DIBV5 各登记一次**，对方要哪个就生成哪个。只登记一个时系统会自己换算，但会丢掉透明通道的说明。
- 退出时 `lnv_platform_destroy` 最多等 1 秒左右去打开剪贴板，对方正在读我们的内容时最多约 2 秒；别的程序一直占着就放弃，那时没有生成的内容会丢，日志里有一行。

### 7.3 文件和 HTML

剪贴板和拖放共用一张“类型 ↔ 系统格式”的表。现在拖出有 `CF_HDROP`，剪贴板没有，所以从资源管理器复制的文件粘贴不进来。这次补齐：

| 类型 | Windows | macOS | X11、Wayland |
|---|---|---|---|
| `text/plain` | `CF_UNICODETEXT` | `public.utf8-plain-text` | 原样，另加 `UTF8_STRING` |
| `text/uri-list` | `CF_HDROP`（只含本地文件时） | `public.file-url` | 原样 |
| `text/html` | `HTML Format`，解决 `KI-185` | `public.html` | 原样 |
| 图片 | 现有的 PNG、BMP 规则 | 现有 | 原样 |

`text/uri-list` 的编码、解码用 `RFC-0039` 的 `lunivect/core/url.h`。

**2026-12-26 补**，Windows 已经照表实现，剪贴板、拖出、拖入共用 `win32_formats.c` 一张表：

- **读 `text/html`** 得到整份文档。片段外面只是浏览器放的空页（`<html><body>…</body></html>`）时，只给片段。我们写的时候总加一对片段注释，读回来逐字节相同。
- **写 `text/uri-list`** 时另外保留原样的一份，本程序和认得这个名字的程序读它；列表里有不是本地文件的项，就只有这一份。
- **`CF_HDROP` 里的 `\\主机\共享` 收下**，因为它是用户在资源管理器里自己选的；列表里带主机名的地址不收（§10）。`\\?`、`\\.` 开头的不收：那是设备路径，后面写 `/` 也一样。`\\主机\pipe`、`\\主机\mailslot`、`\\主机\IPC$` 和 `\\;` 开头的也不收：那是别的程序在听，不是文件。文件名里不能有的字符（包括盘符以外的 `:`，它指向文件的附加流）不收，列表里的也一样。
- 拖入时文件以 `CF_HDROP` 为准，没有才读列表。

**2027-01-01 补**，macOS 照表实现，剪贴板、拖出、拖入共用 `pasteboard_cocoa.m`：

- **文件每个是一项**，只写本地文件；列表里有别的地址时不写 `public.file-url`，只有原样的列表。读的时候访达给的是文件编号（`file:///.file/id=…`），换成路径。
- **写 `text/html`** 时前面加 `<meta charset='utf-8'>`：不加的话别的程序（包括系统自己的文字类）当成 Latin-1，中文变乱码。Chrome 也这样做。读的时候去掉同样的一段，所以自己写的读回来逐字节相同。
- **几种文字并成一个 `text/plain`**，由系统换算编码。
- 拖出的每样东西另带一个记号类型 `org.lunivect.drag`，我们的窗口登记它：系统不拿只有应用自己起名的类型来问窗口。

### 7.4 文字控件

`TextField`、`TextArea`、`RichText` 的复制粘贴不变，仍走 `LnvUiHostServices` 的文字接口。改两处：粘贴时用 `lnv_ui_begin_read_only_` 包住（内容可能来自本程序自己的 `provide`）；拖动支持见 §8.4。复制时会放掉以前的 offer，也就是调用应用的 `release`，所以 App 在这一步同样包住；自己接 `LnvUiHostServices` 的宿主不受影响。

## 8. 触摸、键盘、读屏、文字

### 8.1 触摸

- 手指**长按 500 ms** 提起，再移动就是拖动；没到时间就移动是滚动（`RFC-0025` §8.2）。长按时先问 `onDragPrepare`：没人提供内容就照旧发 `onLongPress`；有人提供，就提起预览。提起之后没有移动就松开，取消拖动并补发 `onLongPress`，所以同一行可以既能拖又有长按菜单。
- 预览放在手指上方 24 DIP，不被挡住。拖动期间滚动区不再跟手，只有边缘滚动。第二根手指不影响拖动。
- 笔按鼠标处理：超过阈值就拖。
- `TextArea` 里长按仍然是选词，按在选区上时是拖选中的文字（§8.4）。
- **跨应用拖放不进 1.0**（Android、iOS）。Android 从 7.0 起[只能传 `content:` 地址，接收方要临时申请权限](https://developer.android.com/develop/ui/views/touch-and-input/drag-drop/multi-window)，发送方要自带 `ContentProvider`；iOS 要接 [`UIDragInteraction` / `UIDropInteraction`](https://developer.apple.com/documentation/uikit/drag-and-drop)，我们没有 Mac，验证很慢。接口不用变：两个系统都是“先给类型，松开才取内容”，和 `LnvDataOffer`、`LnvDropInput` 对得上。应用内的拖动两个系统都有。

### 8.2 键盘

拖动必须有不拖的办法。[WCAG 2.5.7](https://www.w3.org/WAI/WCAG22/Understanding/dragging-movements.html)（AA）还要求用指针也能不拖着完成，只有键盘不够。

- `canReorder` 的列表：**Alt+↑ / Alt+↓** 移动选中的行；网格和横向列表另有 Alt+← / →；树的 Alt+← / → 改层级（成为上一个兄弟的孩子，或提升一级）；`TabView` 用 Alt+← / →，和 `TableView` 列头现在的键一致。连续多选分散的行时，第一次先合拢成一块。
- 键盘、`lnv_ui_move_selected`、读屏动作、鼠标都走同一条路，应用只写一个 `onDrop`。
- 2026-12-25 补：
  - 键盘、读屏和 `lnv_ui_move_selected` 先发一次 `onDragOver`（带 `ENTERED`，`mods` 是 0），应用同意才发 `onDrop`，拒绝就发 `onDragLeave`；`onDragOver` 里改了动作的按改后的做。不发 `onDragPrepare`、`onDragFinish`：没有拖动，也不用问来源。
  - 分散的行第一次只合拢，不再多走一步：向上靠最前一行，向下靠最后一行。已经在头上或末尾时什么也不发。
  - `selectionMode = "none"` 的列表移动键盘焦点所在的行；没有焦点行时 `lnv_ui_move_selected` 返回 `LNV_OK`，什么也不做。
  - 从右到左的网格里，Alt+← 往后，Alt+→ 往前，和方向键一致。
  - 树的 Alt+↑、Alt+↓ 只在同一个上级里移动，跳过整棵子树；到头了什么也不发。Alt+→ 放到上一个兄弟的最后，那一项收着就展开；Alt+← 放到上级的后面。选中的几项要是相连的兄弟，Alt+←、Alt+→ 才动；上级不同时，Alt+↑、Alt+↓ 先把它们合拢到第一项（向下是最后一项）那里。`lnv_ui_move_selected` 是同一个上级里的上下移动。
  - 树从右到左时 Alt+←、Alt+→ 与树的左右方向键一起对调：Alt+← 放进上一个兄弟，Alt+→ 提升一级（2026-12-28 改，KI-2134）。标签页对调：Alt+← 是往屏幕左边。
  - 竖的标签条用 Alt+↑、Alt+↓。
  - **从这四种控件派生的自定义类不能换位置**：它们也有 `canReorder` 属性，但设成 `true` 不起作用，键照旧往上传，读屏也不提供这两个动作，`lnv_ui_move_selected` 返回 `LNV_ERR_INVALID_ARGUMENT`。原因和派生的 `ScrollView` 不能滚动一样，要一起改（KI-329）。
  - **没有调用过 `lnv_app_enable_drag_drop` 或 `lnv_ui_enable_drag_drop` 时**，这些键和读屏动作都没有，`lnv_ui_move_selected` 返回 `LNV_ERR_PRECONDITION`。`canReorder = true` 而没有打开，第一次按下行或 Alt+方向键时记一条警告，写明要调用哪个函数，每个 `LnvUi` 只记一次。
- 菜单项或按钮“上移、下移”用 `lnv_ui_move_selected`，这是满足 2.5.7 的最简单写法，指南里给例子。
- 跨控件、跨程序：剪切和粘贴。应用把两边都接到 `LnvDataOffer`，拖放和剪贴板共用一个 `provide`。
- **不做**“按空格提起、方向键选目标、回车放下”的模式：要在所有目标之间定义顺序，用户也很少知道有它。

### 8.3 读屏

- 两个新的语义动作 `LNV_SEM_ACTION_MOVE_BACKWARD`（`0x800`）、`LNV_SEM_ACTION_MOVE_FORWARD`（`0x1000`），`canReorder` 的行和标签带上它们，效果同 Alt+方向键。
- 用现有的 `lnv_ui_semantic_announce` 播报（`LNV_LIVE_POLITE`）：移动后的位置、放下的结果、取消。新增 4 条内置文字（`LNV_UI_STR_*` 8–11，可以翻译）：`"Moved to {0} of {1}"`、`"Dropped {0} items"`、`"Cannot drop here"`、`"Drag cancelled"`。鼠标拖动时只播报结果，不逐行播报。名字是 `LNV_UI_STR_DRAG_MOVED`、`_DRAG_DROPPED`、`_DRAG_REFUSED`、`_DRAG_CANCELLED`。`"Moved to {0} of {1}"` 里 {0} 是移动之后第一行的位置（从 1 数），{1} 是总行数；换位置（鼠标、键盘、读屏）都用这一条，放到别处用 `"Dropped {0} items"`（2026-12-25 补）。树里 {0}、{1} 是在同一个上级里的位置和个数；放进了收着的节点，看不到放在哪里，就用 `"Dropped {0} items"`。
- [UIA 的 Drag / DropTarget 模式](https://learn.microsoft.com/en-us/windows/win32/winauto/ui-automation-support-for-drag-and-drop)第一版不做：它只描述状态，不能替用户完成拖动。

### 8.4 文字框

最后一个 PR，可以单独砍掉：

- `TextField`、`TextArea` 默认接受 `text/plain`：插入符跟着鼠标走，放在鼠标处，作为一步撤销。只读、禁用、密码框不接受。
- 从选区里按下并拖动，是拖文字；按下后不动就松开，才取消选区。同一个框里默认移动，拖出去默认复制。密码框不能拖出。
- 属性 `textDrag`：Bool，默认 true。

2026-12-26 审定，写实现时补的细节：

**按下**
- 只有左键单击、没按 Shift、按在**画出底色的文字上**才等一等。选区右边、上下的空白不算，和按在别处一样，马上取消选区。折行的选区每一行只认画出底色的那一段；两种书写方向混排时底色分成几块，每一块都能拖，中间没有底色的地方不能。选中的换行符现在不画底色，所以那里不能拖。
- 等的时候选区不变。松手时取消选区，插入符到按下的地方；按下右键则是打开菜单，选区留着。途中用键盘改了选区，那里不再是选中的文字，松手时什么都不做。
- 没有调用 `lnv_app_enable_drag_drop` 或 `lnv_ui_enable_drag_drop` 的程序不等，和以前完全一样。
- 手指：按在选区上 500 毫秒提起选中的文字；提起以后没有移动就松开，选区还在，照常补发 `onLongPress`（可以弹菜单）。按在别处是选词，按下就移动是滚动或选择，都不变。

**松手**
- 一次放下是一步撤销，连插入符和选区一起恢复。在同一个控件里移动，是一次替换（两段文字对调），不是先删后插（隔得很远时撤销记录放不下，KI-2164）；放在选区自己里面或边上，什么也不做，不进撤销，也不播报“不能放”。按着复制键放在选区边上会多出一份。
- 移到同一个程序的别的框，两边各是一步撤销。
- 插入走粘贴的同一条路：换行、`maxLength`、非法的 UTF-8 都一样。插进去的文字被选中，控件得到焦点。输入法正在组字时，先结束组字。
- **没有全部放下，就不删来源**，动作报成“复制”；来源只许移动时报成“没有人收”，不报它没有许可的动作。判断办法：放下以后（应用的处理函数也跑完了），拖来的文字原样在那里，而且控件的文字正好多了那么多。`TextField` 去掉换行不算丢失。一个字都没放进去，算没有人收，不进撤销。
- 拖动途中来源的选区或文字被改掉了，也不删：来源只删“现在选中的、和拖走时一样的”文字。途中变成只读或禁用的，也不删。
- 应用在 `onDrop` 里换掉了控件的文字，又没有说 `handled`：仍然插在原来的位置；新的文字没有那么长，就插在末尾。

**删了以后再看还在不在**（2026-12-27 两轮审查后定）：两个框可以显示同一份内容，那样来源一删，刚放下的文字可能跟着没了。两边怎么绑定（双向、单向、布局里的 `bind`、转换器、`ComboBox`、应用自己在 `onChange` 里存、两个 `LnvModel` 包着同一份数据）猜不全，所以不猜，删完再看：
1. 删之前先看一次：目标把模型的新内容取过来以后，放下的文字还在原处，长度也没变。不是这样，或者目标已经没了，就不删。
2. 来源也先把新内容取过来，在里面找到要删的那一段。来源的文字和放下时一样，删的就是选中的那段；正好长了插进去的那么多，拖来的文字也在那个位置，就是同一份文档，原来那一段现在在哪里可以算出来。放进了自己的选区里面的，删掉刚插入的那一份，等于什么都没有发生。两样都不是（别人改过，或者 `maxLength` 截掉了一段），不删。
3. 删掉以后，让目标再取一次新内容。只有两种算“还在”：目标和刚插入时一样长，文字在原处；或者正好短了被拖的长度，文字在原处或者前移了那么多，这是同一份文档。
4. 不在，或者说不准，就把文字放回来源原来的地方，照旧选中。和没有删过一样：撤销记录里删掉的那一步也去掉，以前的步骤照样能撤销；`maxLength` 和只读也不挡它。只差一点：在那以前撤销过、还没有重做的步骤，不能再重做，删掉那一步时它们已经清掉了。
5. 没有删，或者又放回去了，来源的 `onDragFinish` 听到的是“复制”。

细节：
- “取新内容”就是提前做下一次更新开头的事：这个窗口里绑定了的属性，和列表里要换内容的行。两个窗口时，中间哪个窗口、哪个控件没了都可以，说不准就不删或放回。
- 模型改了但是还没有通知的，也看得见：删之前和之后各问一次目标绑定的那个模型里文字有多长。不一样，说明两边是同一份数据，就先让目标拿到它，再按第 3 条看。一样就不管，所以会改写文字的模型（例如全部转成大写）和不收新值的模型都不影响移动。
- 放回去时没有内存：下一次更新再放，直到放回为止；这期间再拖别的文字只会是复制。应用在途中把来源换成了接近长度或行数上限的内容，已经没有地方放：不再放，也不等。
- 放下以前，目标先把模型的新内容取过来，再插进去。用户刚在来源里打的字，可能是目标得到焦点时来源才存的；目标拿着旧内容写回去，会把它盖掉。别的程序拖来的也一样。
- 来源是 `ComboBox` 里的框：它平时要等用户离开才提交，而拖走文字时用户早就不在那里了。所以开始拖的时候先提交已经打的字，删掉以后和放回以后再各提交一次，同时关掉列表；不能编辑、只能筛选的，改回显示选中的那一项。只是按下又放开不提交；手指长按提起，或者拖到一半取消，会提交，这和离开这个框一样，只是之后按 Escape 不能再回到打字以前的内容。
- 目标只显示内容、自己不存的（单向绑定），以及要离开时才写进模型的（可编辑的 `ComboBox`），和来源是同一份内容时，放下的文字会跟着那次更新消失，来源里的还在。
- 目标是单向绑定、由应用在 `onChange` 里存，而模型又改写了刚放下的文字（去掉了末尾的空格、转成大写、截短了）：目标里已经不是原来的文字，来源不删，听到的是“复制”。
- 应用在 `onDrop` 里自己处理了文字（`handled = true`），说是移动就是移动，来源照删，不再核对。
- 撤销：从模型来的新文字会清空撤销记录，移动以后目标里没有可以撤销的，来源里只有“删掉”这一步。放回以前应用或用户又改过来源的，以前的步骤对不上了，一起清空，不会把文字弄丢。
- **看不出来的**：模型要在 `set` 里就把值存好，不能先答应、过一会儿才存（`LnvModelVtbl.set` 的注释里写了）；还有应用自己过一会儿才把一个框的文字写到另一个框。这两种，删完再看的时候什么都还没有变，后来才被盖掉，和在旧的框里打字一样。
- **看不出来的，框架自己的**：`PropertyGrid` 里正在编辑的字符串框也是离开时才提交。从里面拖到**另一个窗口**里只显示同一个值的框，以后提交时会把刚放下的盖掉。同一个窗口里没有这个问题：它一失去焦点就收起来，来源不在了，听到的是“复制”。
- **没有地方放回的**：目标只显示来源那个字段（单向绑定），而应用偏偏在来源写完以后、核对的途中（转换函数或模型的函数里）把来源控件销毁了。

**应用**
- `dropTypes` 写了 `text/plain`，而且有人处理 `onDrop`：完全交给应用，和别的控件一样，控件自己不画插入符，也不插入。
- 其他情况，`onDragOver` 和 `onDrop` 先给应用：应用在 `onDrop` 里设 `event->handled = true` 就是它做了；没有设，控件插入。在 `onDragOver` 里用 `lnv_ui_drop_accept` 改动作或拒绝，照样有效；拒绝以后插入符不再跟着鼠标走。用它要了别的类型，控件也不插入。
- `LnvDropPlace` 仍然是 `LNV_DROP_CONTROL`：不告诉应用在哪两个字之间。
- **应用自己的拖动**（例如一首歌，附带歌名）放到文字框上只能是复制，`onDragOver` 里看到的、光标显示的也是复制，按着 Shift 也一样：拿走的只是名字，歌还在。只允许移动的拖动，文字框不收。带 `LNV_UI_DRAG_MOVE_OUT` 的除外，那是应用说了可以给不认识的人移走。
- `onDragPrepare` 在控件上问（`items` 是空的）：应用可以拒绝，那么这次按下就从按下的地方开始选择；也可以自己拖别的东西。控件外面的父节点不会被问，也拖不走。
- 控件拖出文字时，**原来的文字由控件自己删**，`onDragFinish` 里 `remove_source` 总是假。
- `textDrag = false`：不能拖出，也不接收；上面第一条（全部交给应用）照样有效。

**拖出程序**
- 不带 `LNV_UI_DRAG_MOVE_OUT`：别的程序只能复制，不管它回答什么，这边的文字都不动。同一个程序的别的窗口照样能移动。
- 只读框可以拖出，只能复制。

**范围**
- 组合框（可编辑时）、颜色选择器的十六进制框用的就是 `TextField`，不用另写。`SpinBox`、`DateTimePicker` 自己存输入的字，没有插入符、选区和粘贴，所以既不能拖进也不能拖出，以后再说。`RichText` 只显示，不在内。
- 拖到边上时滚动：`TextArea` 用现有的边缘滚动，`TextField` 左右滚。`TextField` 被拖着滚动以后，拖动离开了，文字、插入符、选区都没有变，下一次绘制滚回到看得见插入符的地方。
- 输入法正在框里组字时拖文字经过，不画插入符（位置照样是对的）：那时插入符的位置要连同正在组的字一起排版，只为画一条线不值得。
- 预览是选中的文字：最多 3 行、宽 240 DIP，放不下的用省略号；前面的空白去掉。在鼠标右下方，不挡住插入符。

**和别处的做法对照**：[HTML 标准](https://html.spec.whatwg.org/multipage/dnd.html#drag-and-drop-processing-model)里，文字拖到 `textarea` 上而页面没有处理时，由浏览器插入，位置按平台习惯，例如鼠标处；从文字控件拖出选区默认是移动；目标也是文字控件时由浏览器删掉来源的选区。上面的做法和它一致，不同的一点是标准没有说放不下怎么办，我们不删。浏览器和 RichEdit 对“放在自己的选区里”“按在选区旁边的空白”具体怎么做，没有核实。

## 9. 线程、所有权、重入

| 对象 | 谁拥有 | 何时释放 |
|---|---|---|
| `LnvUiDragDesc` 里的字符串、路径 | 复制进会话 | `onDragFinish` 之后 |
| `LnvDataOffer.user` | 框架（返回 `LNV_OK` 起） | `release`，恰好一次，在平台线程。拖动：`onDragFinish` 之后；剪贴板：失去所有权时 |
| `LnvUiDragDesc.local` | 应用 | 应用自己，不早于 `onDragFinish` |
| 事件参数里的全部指针 | 框架 | 事件处理函数返回时 |
| 收到的内容 | 平台 | `LnvDropFn`、`LnvClipboardReadFn` 返回时 |
| 系统的外壳对象（COM、AppKit、`wl_data_source`） | 系统 | 随系统；只持有带锁的载荷指针，载荷先走则回答失败（`RFC-0026` §4.2 的协议不变） |

- **全部回调都在平台线程**，也就是界面线程。Wayland 的写管道工作线程不直接调用 `provide`：平台线程先生成好，再交给它写。macOS 在主线程来要内容；只有本程序自己在别的线程读自己的剪贴板时会在那个线程上来要，这时同步转回主线程。
- **`provide` 期间界面只读**：改节点、属性、剪贴板、拖动都返回 `LNV_ERR_PRECONDITION`。别的程序来粘贴时，`provide` 在取事件时运行，那时界面不在做事，平台也不知道有哪些界面，所以只有剪贴板、拖动、取事件和销毁平台被拒绝（§7.1）；`provide` 也不该去改界面。
- **`onDragOver`、`onDrop` 里可以改界面**，和别的事件一样，也可以销毁来源或目标。
- Windows 的 `DoDragDrop` 占住线程期间，事件从它的回调里进来，不在 `lnv_ui_update` 里面（§6.2 第 2 步）。期间再调用 `lnv_platform_start_drag` 返回 `LNV_ERR_BUSY`（现有行为）。
- 一个 `LnvPlatform` 同时只有一个对外拖动，一个 `LnvUi` 同时只有一个拖动。
- 销毁 `LnvUi` 或窗口时正在拖：取消，`onDragFinish` 在销毁之前发出。销毁期间不能再开始拖动。
- 内容用的是来源界面的 `LnvContext` 的内存，所以它要活到最后一次 `release`。内容在别的界面上时来源结束了，那个界面立即放手；它正在事件处理或更新里时，下一次更新放手。

## 10. 错误码与上限

不新增错误码。

| 上限 | 值 | 超出时 |
|---|---|---|
| 类型个数 | 64 | 自己提供：`LIMIT_EXCEEDED`；外来的：只看前 64 个 |
| 类型名 | 128 字节 ASCII | 自己：`INVALID_ARGUMENT`；外来的：跳过 |
| 一份内容 | 64 MiB | 整份拒绝，`result = LIMIT_EXCEEDED`，不截断 |
| 文件个数，拖出和拖入 | 65 536（现在拖出是 4096） | 同上 |
| 文件列表总字节 | 16 MiB | 同上 |
| 一个路径 | 4096 字节 | 跳过，计入 `skipped` |
| `dropTypes` | 32 项、2 KiB | 设置属性时 `LIMIT_EXCEEDED` |
| 没有新数据的等待 | 5 秒 | `result = TIMEOUT` |
| 预览 | 256×256 像素 | 按比例缩小 |
| 同时进行的剪贴板读取 | 8 | `LIMIT_EXCEEDED` |

**外来内容的检查**，全部在平台层，界面拿到的已经是干净的：文字里非法的 UTF-8 换成 U+FFFD，在第一个 NUL 处结束；文件必须是绝对路径、名字是合法 Unicode，不检查是否存在；带主机名的 `file:` 地址只认空和 `localhost`（打开 `\\主机\共享` 会让 Windows 向那台主机登录；本程序自己提供的列表不受此限，`file://主机/共享/a` 在 Windows 上就是编码前的 UNC 路径）；图片和其他类型原样给应用，由解码器自己防。来源不可信这件事用 `external` 告诉应用。

## 11. 平台支持

“有”指系统提供、本文会做；标 ? 的没有核实。

| | Windows | macOS | X11 | Wayland | Android、iOS |
|---|---|---|---|---|---|
| 窗口内拖动、列表重排 | 有 | 有 | 有 | 有 | 有（长按） |
| 本程序的窗口之间 | 有 | 有 | 有 | 有 | — |
| 从别的程序拖入：拖动中知道类型、位置、修饰键 | 有 | 有 | 有；修饰键要自己查 | 有；修饰键由合成器换算成动作 | 1.0 不做 |
| 来源允许哪些动作 | 有 | 有 | 看来源填不填 `XdndActionList` | 有 | — |
| 拒绝，光标如实显示 | 有 | 有 | 有 | 有 | — |
| 拖到别的程序，内容按需生成 | 有 | 有 | 有 | 有 | — |
| 收大内容不卡界面 | 没有（同步） | 没有（同步） | 有 | 有 | — |
| 知道对方是否自己搬走了 | 有 | 没有 | 没有 | 没有 | — |
| 拖动期间界面照常画 | ?（§6.2） | 有 | 有 | 有 | 有 |
| 用触摸拖出窗口 | 第一版没有 | — | ? | ? | — |
| 延迟的剪贴板 | 有 | 有 | 有 | 有 | 立即生成 |
| 退出后内容还在 | 有 | 有 | 有剪贴板管理器时 | 没有 | 有 |
| 不卡界面地读剪贴板 | 有 | 没有 | 有 | 有 | 有 |

XWayland 下按 X11 处理，和 Wayland 程序之间由合成器转换，没有核实。

## 12. 体积

没有调用 `lnv_app_enable_drag_drop` 或 `lnv_ui_enable_drag_drop` 的程序不包含这些代码：打开函数往 `LnvUi`、`LnvPlatform` 里装一张函数表，界面和平台只在表不为空时调用（和 `text_area_read_prop_text` 相同的办法），链接器去掉没有引用的部分。留下的是判断和属性、事件的登记，预算 0.5 KB。延迟剪贴板的函数也各自只在被调用时链接。

预算（x64、MSVC Release，代码加只读数据）。参照现有的目标文件：`ui_scrollbar.c` 525 行 9.9 KB，`drag_out.c` 1087 行 13.4 KB，`drag_out_win32.c` 1454 行 10.7 KB，`clipboard_win32.c` 1126 行 12.1 KB。

| 部分 | 预算 |
|---|---|
| 没有打开的程序 | 0.5 KB |
| 界面内拖动：会话、找目标、预览、滚动、停留（`ui_drag.c`） | 12 KB |
| 列表共用部分：插入线、多选、键盘、播报（`ui_drag_list.c`、`list_move.c`） | 7 KB |
| 每种列表的两个回调（用到该控件就有，不论是否打开） | 各 0.7 KB |
| App：预览截图、交给系统、`DoDragDrop` 期间出帧 | 4 KB |
| 平台接收：Windows / macOS / X11 / Wayland | 7 / 5 / 8 / 5 KB |
| 延迟剪贴板和不等待的读取：Windows | 4 KB |
| 同上：X11 / Wayland / macOS | 4 / 5 / 2 KB |
| 文字框 | 3 KB |

典型合计（Windows）：只在窗口内重排列表 **约 20 KB**；加上和别的程序互拖 **约 31 KB**，并且要用到现有的拖出代码 24 KB；再加剪贴板和文字框 **约 38 KB**；只用延迟剪贴板 **约 4 KB**。每个 PR 附 `Perf and size report` 的增量，超出预算要说明原因；第 2 个 PR 加一项检查：最小程序和 `player-demo` 的链接映射里不能出现 `lnv_uidrag_`。

**第 2 个 PR 的实测**（x64、MSVC Release）：没有打开的程序多 1.2 KB（`player-demo`）和 0.8 KB（`hello-ui`），界面内拖动 36 KB，都超出预算。前者主要是 42 张内置控件的回调表各多两个指针（672 字节）和属性、事件的登记，代码只多 0.2 KB。后者是估低了：交给宿主、接收系统拖动和内容打包没有算进去，行数是估计的约三倍。上面的合计相应要加约 24 KB。只有按钮的小程序打开之后一共多 43.5 KB，其中约 14 KB 是预览用到的现有绘图代码。

**第 3 个 PR 的实测**（2026-12-25，审查的修改之后，和它之前比）：

| | 预算 | 实测 |
|---|---|---|
| 没有打开的程序（`hello-ui`） | 1 KB | 1.7 KB。新代码是 4.1 KB：列表 1.3、表格 0.9（松开时才变单选，没有键时选择跟着行走）、事件 0.6、两个属性的登记 0.4、读屏 0.3（问完控件后重新查，KI-2082）等；同时把内置控件的回调表在空的地方截断，省下 2.3 KB |
| 打开之后，已经自己用 `lnv_ui_start_drag` 的程序 | 10 KB | 29 KB：`ui_reorder.c` 15.1，列表 4.2，表格 3.6，多行预览 1.8，投放 1.1，读屏 0.9，会话 0.8，事件 0.7，其余是展开信息和小处 |
| 打开之后，没有用过 `lnv_ui_start_drag` 的程序 | — | 35 KB：列表自己会开始拖动，所以上一行之外再带进内容打包和 `lnv_ui_start_drag` |

**第 7 个 PR（Wayland）的实测与新上限**（2027-01-01，Linux x64 GCC Release `-O3`）：初版实测 `hello-ui` 增 +22.9 KiB（`text` +23.1 KiB；含 `clipboard_wayland.c.o` 15.6 KiB 与共用核心增量，经 `check_drag_zero_link` 验证未链接 `clipboard_offer_wayland.c.o` 7.2 KiB 与 `drop_in_wayland.c.o` 9.2 KiB），启用拖放的 `lunivect-player-demo` 增 +35.7 KiB（`text` +33.0 KiB）。架构师 2027-01-01 接受这两项作为 Wayland 新上限（+22.9 KiB / +35.7 KiB，用过剪贴板后的旧 `LNV_EVENT_DROP_*` 回退另给至多 +3 KiB）。

打开之后超出的原因：预算只算了插入线、多选、键盘和播报。实际最大的几块是应用在回调里改数据时跟着走（区间、落点、按键找回、重问）、落点的几何（网格、横向、从右到左、`both`）、请委托生成预览的行并在各种时候收回。这些是 §5.3 要求的行为，没有为体积去掉检查。只用列表的程序也会带进表格的那 3.6 KB，反过来一样；要省掉就得把函数表挂在控件类上，那样没有打开的程序会多 7 KB。

**第 4 个 PR 的实测**（2026-12-26，和当时的 `main` 比）：

| | 目标 | 实测 |
|---|---|---|
| 没有打开的程序（`hello-ui`） | 0.3 KB | 2.2 KB。大头是对所有程序都生效的两处行为：移动正看着的页（0.6）、树松开时才变单选（0.4）；其余是属性的登记（0.3）、画被拖的标签（0.2）、问一声“能不能换位置”的地方和展开信息。只有拖动才用的代码都在函数表后面，不会链接进来 |
| 打开之后 | — | 24.4 KB：`ui_reorder.c` 13.8，树 4.2，标签页 4.2，投放 0.6，属性、事件、画预览各 0.2～0.3 |

打开之后的 24.4 KB 是所有打开拖放的程序都要带上的，只用列表的程序也一样，原因和上一段相同。

速度（Release，1000 万行选中 500 万）：列表自己处理一次 `lnv_ui_move_selected` 平均 0.008 ms、最长 0.044 ms，拖动中每帧平均 0.014 ms。`lnv_list_move_items` 搬动 1000 万个 4 字节元素的真实数组是 1～5 ms（平均 2.0 ms），全是内存复制（20 MB），这一项超过 1 ms，列表的部分没有。

**第 1 个 PR 和第 5 个 PR 前一半的实测**（2026-12-26，并入 #500 之前，x64、MSVC Release，整个程序的大小）：

| | 预算 | 实测 |
|---|---|---|
| 没有用到的程序（`hello-ui`），和 `main` 比 | 0.5 KB | **少 3.7 KB**：剪贴板和拖出的两份格式表合成了一份。新的函数一个也没有链接进来，由 `check_drag_zero_link.py` 检查 |
| 只用 `set_data`、`get_data` 的程序，和 `main` 比 | — | 多 5.8 KB：多了 HTML 和文件列表的转换（约 9 KB），减去上一行省下的 |
| 在只用 `set_text` 的程序里加 `set_offer` 和 `flush` | 4 KB（连同下一行） | 18.3 KB：本身 6.6，转换约 9，`set_data` 那条路 2 |
| 加 `read_async` | | 15.8 KB：本身 5.3，转换约 9 |
| 加 `lnv_platform_set_drop_handler` | 7 KB | 15.6 KB：本身 5.8，转换约 9 |
| 三样都加到已经用 `set_data` 的程序里 | 11 KB | 19.8 KB：剪贴板 11.7，拖入 5.8，其余是线程和小处 |
| `player-demo`（已经接收拖入的文件），和 `main` 比 | — | 多 17.2 KB |

拖入在预算以内，剪贴板的 11.7 KB 是预算的约三倍，转换没有算进预算。多出来的主要是各种失败时怎么办（一种类型失败、超过上限、途中被抢走、取消、退出时有人在等）和读的线程那一套登记。转换只有一份，剪贴板、拖出、拖入共用。

**第 5 个 PR 后一半的实测**（2026-12-26，改完两次审查的意见以后，和 `main` 的 `d847d80f9` 比，x64、MSVC Release，整个程序的大小）：

| | 预算 | 实测 |
|---|---|---|
| 没有用到的程序（`hello-ui`） | 0.5 KB | **少 8.6 KB**：以前每个程序都带着 Windows 的拖出代码（8 KB），现在只有调用 `lnv_platform_start_drag` 的才有。App 自己多了 1.1 KB，已经算在里面 |
| App：预览图、交给系统、拖动期间出帧 | 4 KB | **5.1 KB**：预览图 2.1（`drag_image.c`：离屏画 0.9，读回 0.6），`app.c` 3.0。架构师接受了。审查之前是 4.7（`app.c` 2.6：交给系统的那个函数 0.7，打开 0.5，里层的主循环和出帧 0.4，窗口关闭、销毁时的收尾 0.2），没有哪一块是意外的，是预算估低了；改审查意见又多 0.4：退出时取消，关掉的窗口先隐藏，`DragLeave` 交给已经关掉的窗口 |
| 来源自己的图像（KI-2160） | 1 KB | 1.0 KB，只在装了 `lnv_platform_set_drop_handler` 的程序里 |
| 只用 `lnv_platform_start_drag` 的程序 | — | 多 7.0 KB：拖出 4.0，按需生成 2.2，其余 0.8 是登记和函数表。用不用 `offer` 差不到 0.1 KB |
| 打开了拖放的程序（`player-demo`） | — | 多 25.0 KB：现有的拖出代码 6.5（以前没有人调用），拖出的新代码 4.0，App 5.1，按需生成 2.1，界面 2.5，预览图用到的现有读回代码 2.2，接收 1.0，其余是小处。其中 `LNV_UI_DRAG_MOVE_OUT` 这条规则约 0.2 |

**第 6 个 PR 的实测**（2027-01-01，Linux x86_64 GCC `-O3` Release）：

| | 预算 | 实测 |
|---|---|---|
| `hello-ui`（不调用 `set_offer`/`read_async`/`set_drop_handler`） | 4 KB（剪贴板） | 整程序多 30.8 KB（`text` 多 32.5 KB，含同批其他条目；其中 X11 原生核心剪贴板替代 SDL3 占 **26.7 KB**：`x11_common.c.o` 4.7 KB、`clipboard_x11.c.o` 16.9 KB、`transfer_unix.c.o` 链接部分 5.1 KB）。`clipboard_offer_x11.c` 与 `drop_in_x11.c` 零链接（`check_drag_zero_link.py` 通过） |
| 延迟剪贴板与异步读（`clipboard_offer_x11.c.o`，按需链接） | （含在 4 KB 内） | **7.7 KB**（7,881 B） |
| XDND v5 拖入（`drop_in_x11.c.o` + `transfer_unix.c.o` 状态机，按需链接） | 8 KB | **15.3 KB**（`drop_in_x11.c.o` 12.8 KB + XDND 状态机 2.5 KB；与 Windows `drop_in_win32` + 转换 15.6 KB 相当） |

超出原预算的原因：原 4 KB 预算未计入完整替换 SDL3 的 X11 `CLIPBOARD` 选区协议栈（`INCR` 双向分段、`MULTIPLE`、`SAVE_TARGETS`、5 秒/30 秒/防滴漏与 X 错误隔离），原 8 KB 拖入预算未计入完整异步 `XdndSelection`/INCR 拉取与 7 类不可信对方校验。

**架构师 2027-01-01 接受了这三个数。** 26.7 KB 每个 Linux 程序都带着，是 `hello-ui` 的 0.4%；换来的是别的程序忙的时候用户的剪贴板不会被清空（`KI-2061`），大的内容也交得出去（`KI-2062`），这两件事 SDL 的写法做不到，`third_party/` 又不改。拖入和延迟生成只有用到的程序才链接。

**第 9 个 PR 的实测**（2026-12-27 三轮审查以后，和 `main` 的 `61d292e98` 比，x64、MSVC Release，整个程序的大小）：

| | 预算 | 实测 |
|---|---|---|
| 没有打开的程序（`hello-ui`） | 0 | **少 5.0 KB**：`ComboBox` 提交文字的函数以前被编译器抄了四份，现在只有一份，少 5.7。新代码是 0.7：属性 `textDrag` 的登记 0.24，`TextArea` 的粘贴改成和放下共用的函数 0.27，事件分发里多一次判断 0.1。拖放的函数一个也没有链接进来（`check_drag_zero_link.py`），行为没有变 |
| 打开之后（`player-demo`，以及只有按钮、登记了基本控件的小程序） | 3 KB | **9.3 KB**：新代码 15.0，减去上一行 `ComboBox` 省下的 5.7。公用部分 `ui_drag_text.c` 7.8，`TextField` 2.3，`TextArea` 1.7，预览 0.9，会话和投放 0.5，绑定 0.4，`ComboBox` 马上提交 0.2，其余是上一行和对齐 |
| 打开了拖放，但是没有登记 `TextField`、`TextArea` 的程序（只有一个按钮和一个面板） | — | 一共 26.5 KB：上一行之外，还带进两个文字控件里本来用不到的命中测试、排版和编辑代码 |

预算是估低了，架构师 2026-12-27 接受了审查以前的 10.5 KB。三轮审查以后新代码是 15.0 KB（架构师也接受了，那时是 14.2），多出来的都是“删了以后再看还在不在”那一节：核对和删 1.4，放回去（包括去掉撤销里的那一步）约 1.1，问目标的模型 0.3，`ComboBox` 和没有地方放的 0.6，其余是取新内容、记住放下时的样子和窗口、控件中途没了的处理。3 KB 只算了“插入符跟着走、插进去、删来源”；`ui_drag_text.c` 里别的大块是：按下以后先等一等、没有拖就补给控件 0.7，按的地方有没有底色（折行、双向文字）0.6，放下和“没有放全就不删来源” 1.0，在同一个控件里移动只算一步 0.5，插入符的位置 0.5，开始拖 0.5。

能砍而没有砍的：预览里的文字 1.0，`TextField` 拖到边上时滚动 0.35，“没有放全就不删来源” 0.6，同一个控件里移动只算一步撤销 0.5。全部砍掉还有约 12 KB。

最后一行的 26.5 KB 和列表、树、表格是同一个原因：会话直接引用各种控件的函数表，打开拖放就全部带上。可以改成登记控件时把它挂上去，代价落在登记了文字控件、没有打开拖放的程序上，而这种程序多得多（下面的数按函数大小算，没有实测）：

- 只挂两个控件的函数表：上面那种程序省约 17 KB，每个有文字控件的程序多约 2.6 KB；
- 连 `ui_drag_text.c` 一起挂：省下全部 26.5 KB，每个有文字控件的程序多约 11 KB。

“两样都用到才链接”要靠弱符号，不是标准 C，单文件版也做不到。不用拖放的程序不该为它付钱，所以两种都没有做。

运行时：没有拖动时每个指针事件多一次指针判断；拖动时每帧三次命中测试（边缘滚动一次，更新之前和布局之后各找一次目标），同一帧里移动几次都一样；不分配内存（会话、参数和预览行在开始时分配好）。

**第 8 个 PR（macOS）的实测**（2027-01-01，和 `8796659c2` 比，arm64、AppleClang Release，`macos.yml -f sizes=8796659c2`，运行 `53121602023`；数的是各节的字节，不是文件大小，文件按 16 KB 一页增长）。透明窗口和材质（`T6-FX-09`）也在里面：

| | 预算 | 实测 |
|---|---|---|
| 没有用到的程序（`hello-quad`、`hello-ui`） | 0.5 KB | **少 3681 字节**。新增约 6 KB：剪贴板和别的程序交换文件、HTML（普通的 `set_data`、`get_data` 也用）、透明和材质、拖动来源的类，各约 2 KB；同时拖出改成只有调用 `lnv_platform_start_drag` 的程序才链接（和 Windows 一样），省下的更多 |
| 原来就拖出文件的程序（`drag-out-demo`） | — | 多 15352 字节：`offer`、`session`、`make_files`、拖动期间出帧 |
| 原来只接收文件、用 `LnvApp` 的程序（`player-demo`） | — | 多 32616 字节：拖出的全部代码第一次进来，加上接收 |
| 接收本身（`drop_in_cocoa.m`） | 5 KB | 约 5.4 KB |

第一次量时没有用到的程序多 9944 字节，上面的拖出改法和“不把 Windows 的格式转换放进 Mac 的程序”是为此做的。

## 13. 与 Qt 对照

| Qt 6 | 有 | 没有或不同，为什么 |
|---|---|---|
| [`QDrag`](https://doc.qt.io/qt-6/qdrag.html) | `lnv_ui_start_drag`：图、热点、允许的动作、取消、结果 | `exec` 要等到结束才返回，在 Windows 上占住事件循环；我们不等，结果用 `onDragFinish`。自定义光标图：预览角标代替。`targetChanged`：来源不需要知道 |
| [`QMimeData`](https://doc.qt.io/qt-6/qmimedata.html) | `LnvDataOffer`；延迟提供在 Qt 里要继承并重写 `retrieveData` | 颜色、图片的专用取值函数：按 MIME 类型取 |
| [拖放事件](https://doc.qt.io/qt-6/dnd.html) | 进入、移动、离开、放下；改动作；向上找父控件 | 松开前读内容：§4.4 |
| `QAbstractItemView` | `canReorder`、`dropPlaces`、插入线、边缘滚动、键盘移动。Qt 没有现成的键盘移动 | Qt 要给模型写 `mimeData`、`dropMimeData`、`removeRows`，行要先序列化再解析；我们直接给下标区间 |
| `QTabBar::movable` | `TabView` 的 `canReorder` | — |
| QML [`DropArea`](https://doc.qt.io/qt-6/qml-qtquick-droparea.html)、`DragHandler` | `dropTypes`（相当于 `keys`）、五个事件 | 用手势直接拖动控件本身的 `DragHandler`：现有的 `onDragMove` |
| 自动展开、弹簧加载 | 树和标签自带 | — |
| `QWindowsMimeConverter`、`QUtiMimeConverter` | §7.3 的内置表 | 应用自定义的转换：没有需求 |
| [`QClipboard`](https://doc.qt.io/qt-6/qclipboard.html) | 延迟提供、退出时保留、不等待地读取（Qt 没有最后一项） | X11 的鼠标选区（`Selection`）：另立任务，中键粘贴 |

## 14. 测试

都不碰真实桌面：

1. **界面内**（`tests/ui`，合成指针事件）：状态图的每条边；阈值两侧；每种取消方式之后来源恰好收到一次 `onDragFinish`；拖动中销毁来源、目标、对话框、整个 `LnvUi`；来源行滚出并被回收；目标拒绝后找到父节点；停留、边缘滚动的速度和时间（假时钟）；修饰键不动鼠标就生效；拖动中每帧零分配。
2. **列表**：`lnv_list_move_items` 对照逐个移动的参照实现，随机 10 万次；每一步的通知重放到另一份数据上结果相同；1000 万行选中一半；拖动中插入、删除、`RESET`；树不能进自己的下级；键盘、`lnv_ui_move_selected`、鼠标三条路得到相同的 `onDrop`。
3. **两个 `LnvUi` 加一个假宿主**：假宿主实现 `LnvUiDragHost`，把一个界面的拖动送进另一个的 `lnv_ui_drop_input`，覆盖“离开窗口、经过别处、回来、放下”。
4. **Windows 接收**：测试自己造 `IDataObject`，直接调用 `IDropTarget` 的四个方法，不调用 `DoDragDrop`（测试程序链接了一个直接返回 `E_FAIL` 的替身，改错了也叫不到真的）。包括声称的大小和实际不符、`GetData` 失败、优化的移动的四种返回组合。
5. **Windows 剪贴板**：扩展现有的 `win32_clip_iso_helper.c`，它已经在自己新建的窗口站里跑，不碰开发者的剪贴板。加上延迟生成、生成失败、生成很慢、所有者退出、`CF_HDROP`、`HTML Format`。
6. **X11、Wayland**：CI 已有 Xvfb 和 weston 无界面后端。X11 用第二个连接扮演别的程序，发 `Xdnd*` 消息和选区请求：INCR、中途退出、超时、`SAVE_TARGETS`。Wayland 在 weston 里能不能产生指针按下来启动拖动，没有核实；不能就用现有的 `_for_test_` 入口，特性表写 `implemented (untested on Wayland)`。
7. **体积和截图**：最小程序检查（§12）；插入线、高亮、角标、叠起的预览各一张 Golden，三套主题。
8. **真实桌面**：§16.2，由负责人或架构师安排。

**fuzz 目标**（ASan + UBSan）：

| 目标 | 检查 |
|---|---|
| `drop_uri_list` | 解析文件列表；结果都是合法 UTF-8 的绝对路径，不超过上限 |
| `drop_hdrop` | `DROPFILES`：任意偏移、宽窄字符、没有结尾 |
| `clip_html` | `HTML Format` 的偏移；转过去再转回来内容相同 |
| `xdnd_messages` | 任意顺序的消息、类型列表、INCR 分块；不越界，状态机总能回到空闲 |
| `ui_drop_input` | 任意顺序的 `OVER`、`LEAVE`、`DROP`、树的增删；进入和离开成对，`onDrop` 之后不再有 `onDragOver` |
| `drop_types` | `dropTypes` 的匹配，和参照实现相同 |

## 15. 实现顺序

每个 PR 都要：Windows、Linux 的 CI 全绿，头注释齐全，指南加一段示例，更新 `qt6.md` 和 `feature-matrix.md`，附体积增量。

| PR | 内容 | 另外的完成标准 |
|---|---|---|
| 2 | `core/transfer.h`；界面内拖动：§3、§4、§8.1 的长按、状态和主题 | 没有打开时 `player-demo` 增加不超过 0.5 KB；现有手势测试不改就通过 |
| 3 | `ListView`、`TableView`：§5、§8.2、§8.3 | 播放器示例的队列可以重排；1000 万行时一次移动不超过 1 ms（列表的部分，§12）；§14 的“来源行滚出并被回收”有用例；“不能放进自己”（§4.2 第 5 条）改用拖动给出的行 |
| 4 | `TreeView`、`TabView` | 同一套测试用例跑四种控件；树的“不能放进自己”连同下级 |
| 1 | Windows 的延迟剪贴板、`flush`、不等待的读取；`CF_HDROP`、`HTML Format`；宿主后端 | 慢的提供者存在时，界面线程最长停顿不超过 16 ms；`KI-185` 关闭 |
| 5 | Windows：接收（2026-12-26 起和第 1 个 PR 一起做，没有优化的移动）、交给系统、拖动期间出帧、优化的移动 | 先做 §16.2 第 1 项；文件管理器互拖人工验收 |
| 6 | X11 的接收和剪贴板 | §1 的两个剪贴板问题有回归测试 |
| 7 | Wayland 的接收和剪贴板 | 同上 |
| 8 | macOS | 随每周的 macOS CI |
| 9 | 文字框（§8.4） | 撤销一步还原 |

按表里从上到下的顺序做：**2 → 3 → 4 → 1 → 5 → 6 → 7 → 8 → 9**。窗口内的拖动和列表重排用得到的软件最多，所以排在剪贴板前面。编号沿用起草时的，别处的引用不用改。`T5-UI-07` 的面板拖动依赖 2 和 5，不必等 6–8。

## 16. 已定

### 16.1 决定

2026-12-24 定案，记录在 `docs/decisions/2026-12-24-rfc-0040-drag-and-drop.md`。

1. **改掉三条已有决定**：1.0 提供延迟回调（`RFC-0026` OQ-3）；面板拖动和系统拖动不再互斥（`RFC-0026` §4.1）；面板跨窗口拖动用本文的系统拖动，不由 App 按全局坐标找窗口（`RFC-0023` §2.7.1 第 6 条）。
2. **松开之前不能读内容**，只知道类型（§4.4）。
3. **新事件编号 32–36**，`RFC-0025` 的手势事件改到 27–31（§4.1）。
4. **按下已选中的行，松开时才变单选**（§5.3）。只限没有按修饰键、也没有开始拖动的时候；触摸和键盘的行为不变。写进头文件和更新说明。
5. **别的程序拖来的文件，“移动”只在 Windows 上给**（§6.3）。
6. **文件个数上限从 4096 提到 65 536**（§10）。
7. **Android、iOS 的跨应用拖放不进 1.0**（§8.1）。
8. **`KI-185`（HTML 格式）放进第 1 个 PR**（§7.3）。
9. **文字框默认可以拖文字**（§8.4），最后做，可以推迟。

### 16.2 要在真实桌面上测的

按重要性排列。会动负责人的鼠标，由架构师去问，之前不做：

1. **Windows，已测**（2026-12-26，Windows 11 26300）：`DoDragDrop` 期间会分发 `WM_TIMER`，鼠标不动时约 6～7 ms 回调一次。数字和做法见 §6.2。从回调里画一帧会不会让光标卡顿，还没有用真的程序看过。
2. **Windows，已测**：资源管理器在松开之前就来要 `CF_HDROP` 的内容，每次进入文件夹窗口 1～4 次，松开后 5～7 次。因此加了 `make_files`（§3.1）。它问了一次 `IDataObjectAsyncCapability`，没有也照常工作。
3. **Windows，已测**：把文件移动到资源管理器，同一个盘和不同的盘都是效果 0、`Performed DropEffect` 2、`Logical Performed DropEffect` 2，原文件已经不在；§3.3 的判断对。
4. **Windows**：Win+V 的历史记录会不会在复制后马上读取全部格式。
5. **X11、Wayland**（GNOME、KDE）：和文件管理器互拖；拖了一段之后再交给系统；慢的来源。
6. **macOS，已测**（2027-01-01，GitHub 的 macOS 26.7.3 虚拟机；`tests/platform/macos_facts.m`，鼠标事件是真的，由程序发出）：
   - **较早的按下事件可以用**：拖了 20 步、按下已经过了 1226 ms 再调用 `beginDraggingSessionWithItems:event:source:`，照样开始。调用 1～3 ms 就返回，随后第一次取事件会占到拖动结束；加在 `NSRunLoopCommonModes` 里的定时器照走。
   - **盖过 SDL 的办法**：在内容视图上加一个 `hitTest:` 返回空的子视图并登记类型，系统问它，不问窗口。全部回调在主线程。
   - **登记什么才会被问**：登记 `public.data` 就会被问到图片、文件、文字等一切系统认识的类型。只有 MIME 名的类型（系统给它 `dyn.…` 的名字）不会被问，除非登记了同一个名字，所以我们拖出的东西另带 `org.lunivect.drag`。
   - **`NSPasteboardItemDataProvider`**：别的程序来要时在我们的主线程被调用，要等我们取事件。同一个程序在别的线程读自己的内容时，在那个线程被调用，系统还打印警告。
   - **在别的线程读 `NSPasteboard`**：不做。读得到，但苹果的工程师对开发者说过它不能在主线程以外用，里面的类型缓存被两个线程同时改会写坏内存（<https://mjtsai.com/blog/2026/08/03/nspasteboard-crashes-when-handling-file-promises/>，同样的崩溃：<https://bugs.webkit.org/show_bug.cgi?id=232670>）。
   - **松开的先后**：来源在 `draggingSession:movedToPoint:` 里最先知道，比对方早约 10 ms；在那里停 0.5 秒，对方就晚 0.5 秒拿到。`make_files` 在这里调用。
   - **文件的地址**：拖动一离开窗口系统就来要，只要一次。那时文件不在，地址等于没给：访达不收，别的程序收下了也读不到。松开后重新设一次地址，普通程序能读到，访达仍然不收。先放一个空文件，松开时再写内容，两者都对，访达拷到桌面的是最后的内容。剪贴板上是复制之后马上来要，也只要一次。
   - **别的程序写了剪贴板，系统不通知**：要等我们读 `changeCount`，AppKit 才发现并当场调用 `pasteboardFinishedWithDataProvider:`。所以占着剪贴板时，取事件时最多每秒读一次。
   - **程序自己取消**：往自己的队列放一个 Esc 的按键事件就行，约 0.6 秒后结束；放一个松开的鼠标事件没有用。
   - **没有测**：真的 Mac，和浏览器、邮件、Office 互拖。普通用户的 Mac 上，程序自己读剪贴板时系统可能会问用户（这台机器上设的是一律允许）。
