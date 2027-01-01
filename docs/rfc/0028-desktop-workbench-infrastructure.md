# RFC-0028 · 桌面工作台基础设施（命令源、图标注册、菜单栏/工具栏/状态栏、键位、命令面板、撤销栈、设置存储与文档标签）

- **状态**：Accepted（2026-12-20，Claude 审定；PR #321）
- **任务**：`T5-RFC-03`（Phase 5，1.0 必做项）
- **起草**：Neon（2026-12-20）
- **审定**：Claude（2026-12-20；`DECISIONS.md` 已登记）
- **输入**：`RFC-0011`（UI 核心与命令）、`RFC-0017`（语义树与无障碍）、`RFC-0021`（ABI 演进）、`RFC-0023`（专业控件与 `DockSpace`）、`RFC-0026`（§7 macOS 全局 `NSMenu` 含 2026-12-20 四角色勘误）、`docs/architecture/04-modules.md`、`07-memory-and-lifetime.md`、`08-threading.md`、`docs/api/01-c-api-conventions.md`

---

## 0. 背景、目标与明确不做

### 0.1 背景

Lunivect 1.0 面向对标 IDA 与 Qt 6 的重型多面板桌面工作台与专业工具（Binary Viewer、Model Viewer、IDE 等）。当前仓库已落地 `DockSpace`、`TableView`、`TreeView`、`PropertyGrid`、`TextArea`、`RichText`、`SpinBox` 及 macOS 全局 `NSMenu` 底层契约（`RFC-0026` §7），但缺失重型桌面工作台必不可少的 8 项横切基础设施（含配套应用图标注册）：

1. 命令作为唯一事实来源（图标、勾选态/单选分组、分类、默认两段快捷键、枚举与状态变化通知）+ 应用自定义图标注册（矢量/位图）；
2. 跨平台统一声明式菜单模型（一份描述同时驱动 Windows/Linux 窗口内 `MenuBar` 与 macOS `LnvApp` 自动转 `lnv_platform_set_app_menu`）；
3. `ToolBar` 与 `StatusBar`；
4. 可用户覆盖、支持每命令多键位、两段连按、AltGr 保护与冲突检测的键位系统（含 JSON 存取与 fuzz）；
5. 模糊匹配（文字 + 命令名 + 分类）且支持引用计数异步取消令牌的 `CommandPalette`；
6. 文档级 `LnvUndoStack`（含分组原子回滚与与输入控件自带撤销的清晰边界）；
7. 三层版本化原子写入设置存储 `LnvSettings`（含高版本只读保护、坏文件保留、多开合并、符号链接保留与 fuzz）；
8. `TabView` / `DockSpace` 文档标签增强（未保存标记、固定与 MRU `Ctrl+Tab` 切换）。

此外，`RFC-0026` §7 明确写着 Windows / Linux“继续渲染窗口内 `MenuBar`”，此前尚未定义该控件。本 RFC 定案上述全部设施的完整 C17/C++17 公共 API、线程与所有权契约、错误码、硬上限、安全/fuzz 边界、测试计划与按 PR 拆分的实现路线。

### 0.2 模块依赖与零新增边承诺（依 OQ-1 方案 A 定案）

对照 `tools/checks/modules.json`：

- **`Lunivect::Core`**（`deps: []`）：承载 `LnvUndoStack`（`include/lunivect/core/undo.h`）与 `LnvSettings`（`include/lunivect/core/settings.h`），复用已在 PR `#305` 提升入 Core 的内部 JSON 解析/序列化器 `src/core/core_json_internal.{h,c}`，不引入任何新第三方依赖。
- **`Lunivect::UI`**（`deps: ["render2d", "text", "animation"]`，隐含 `core`）：承载 `LnvCommandDesc` 尾扩展（`include/lunivect/ui.h`）、应用图标注册、命令查询/枚举/监听、`LnvMenuModel`、`MenuBar`、`ToolBar`、`StatusBar`、`LnvKeymap`、`CommandPalette`（`include/lunivect/ui_workbench.h`）与文档标签增强（`ui_widgets.h` / `ui_pro.h`）。`UI` 不依赖 `platform` 或 `app`。
- **`Lunivect::App`**（`deps: ["platform", "ui"]`）：承载 `lnv_app_set_menu_model`（`include/lunivect/app.h`），天然同时拥有 `LnvPlatform` 与 `LnvUi`，负责 macOS 全局 `NSMenu` 自动桥接与 Windows/Linux 既有 `MenuBar` 绑定。
- **零新增模块依赖边**（无需新增 ADR）。全部新增公共符号初始标注 `@stability experimental`，对既有 `stable` 结构体 `LnvCommandDesc` 的扩展严格遵守 `RFC-0021` §4.2 尾部 `size` 追加规则，所有新增数组元素结构体（`RFC-0021` §3 第 ③ 类）均预留 `flags` 及两个必须为 0 的保留字段。

### 0.3 明确不做（留 1.1，另写 RFC）

- **插件动态加载**（共享库发现、ABI 隔离、沙箱与生命周期管理）；
- **嵌入式脚本语言**（Lua / Python / JS 脚本主机与命令/界面脚本绑定）；
- 远程/云端配置同步与多进程设置热监听（1.0 仅提供本地进程内原子读写、多开合并与显式重载）。

---

## 1. 命令作为唯一来源与自定义图标注册

### 1.1 设计原则

菜单项、工具栏按钮、命令面板条目、快捷键调度器与 macOS `NSMenu` 桥接层**均只引用命令名（或 `LnvCommand` 句柄）**，绝不各自拷贝一份显示文字、图标或启用/勾选状态。应用只需在命令层修改一次状态（`enabled`、`checked`、`label`、`icon_name` 或键位覆盖），所有已绑定的工作台控件与原生菜单通过统一监听器同步刷新。

### 1.2 `LnvCommandDesc` 尾部向后兼容扩展（`include/lunivect/ui.h`）

在 `include/lunivect/ui.h:344` 既有的 `LnvCommandDesc`（首字段 `uint32_t size`）末尾追加 6 个可选字段，实现侧经 `LNV_DESC_HAS(desc, LnvCommandDesc, <field>)` 读取；旧 ABI 调用方传入原结构体大小时自动取默认值（`NULL` / `false` / `{LNV_KEY_UNKNOWN, 0}`），`specs/abi-1.0.json` 中已有字段偏移完全不变：

```c
#define LNV_UI_MAX_COMMANDS          4096u
#define LNV_UI_MAX_COMMAND_LISTENERS 64u
#define LNV_UI_MAX_COMMAND_STR_BYTES 256u

typedef struct LnvCommandDesc {
    uint32_t size;
    const char *name;                 /* "file.save"; unique within its scope (1..256B UTF-8, no control chars) */
    const char *label;                /* display text; may contain '&' mnemonic (0..256B UTF-8) */
    LnvShortcut shortcut;             /* default first-stroke shortcut; key 0 = none */
    LnvNode scope;                    /* {0} = whole UI; otherwise active while focus is inside scope */
    LnvCommandFn execute;
    void *user;
    /* ---- RFC-0028 §1 tail extensions (read via LNV_DESC_HAS; @stability experimental) ---- */
    LnvShortcut shortcut_second;      /* default second-stroke shortcut (key 0 = single-stroke; requires shortcut.key != 0) */
    const char *icon_name;            /* default NULL; built-in or registered icon name (<= 128B UTF-8, copied) */
    bool checkable;                   /* default false; toggle/radio command */
    bool checked;                     /* default false; initial checked state (ignored when !checkable) */
    const char *radio_group;          /* default NULL; non-NULL mutually-exclusive group in same scope (<= 128B) */
    const char *category;             /* default NULL; display category e.g. "File"/"View" (<= 128B, copied) */
} LnvCommandDesc;
```

- **校验规则**：
  - `shortcut_second.key != LNV_KEY_UNKNOWN` 但 `shortcut.key == LNV_KEY_UNKNOWN` → 返回 `LNV_ERR_INVALID_ARGUMENT`；
  - `radio_group != NULL && radio_group[0] != '\0'` 但 `checkable == false` → 返回 `LNV_ERR_INVALID_ARGUMENT`；
  - `name`、`label`、`icon_name`、`radio_group`、`category` 任一包含非法 UTF-8、控制字符（`< 0x20`）或超出字节上限（`name`/`label` `<= 256B`，`icon_name`/`radio_group`/`category` `<= 128B`）→ 返回 `LNV_ERR_INVALID_ARGUMENT` / `LNV_ERR_LIMIT_EXCEEDED`；
  - 命令总数超过 `LNV_UI_MAX_COMMANDS` → 返回 `LNV_ERR_LIMIT_EXCEEDED`；
  - 同一 `(scope, radio_group)` 内新创建的命令若 `checked == true`，自动将同组其余命令置 `checked = false` 并发出 `LNV_COMMAND_CHANGE_CHECKED` 通知。
- `lnv_command_desc_default()` 同步初始化全部新尾字段为 `0` / `NULL` / `false`。

### 1.3 状态变更、查询、枚举与监听 API（`include/lunivect/ui_workbench.h`，`@stability experimental`）

```c
typedef uint32_t LnvCommandChangeFlags;
#define LNV_COMMAND_CHANGE_CREATED   0x01u
#define LNV_COMMAND_CHANGE_DESTROYED 0x02u
#define LNV_COMMAND_CHANGE_ENABLED   0x04u
#define LNV_COMMAND_CHANGE_CHECKED   0x08u
#define LNV_COMMAND_CHANGE_LABEL     0x10u
#define LNV_COMMAND_CHANGE_ICON      0x20u
#define LNV_COMMAND_CHANGE_SHORTCUT  0x40u /* emitted when keymap overrides change effective chords */

typedef uint64_t LnvCommandListenerId;

typedef struct LnvCommandInfo {
    uint32_t size;                    /* = sizeof(LnvCommandInfo) */
    LnvCommand handle;
    const char *name;                 /* borrowed until next command mutation or destroy on owner-thread */
    const char *label;                /* borrowed; "" if unset */
    const char *icon_name;            /* borrowed; NULL if unset */
    const char *radio_group;          /* borrowed; NULL if unset */
    const char *category;             /* borrowed; NULL if unset */
    LnvNode scope;
    LnvShortcut default_first;
    LnvShortcut default_second;
    bool enabled;
    bool checkable;
    bool checked;
} LnvCommandInfo;

LNV_INLINE LnvCommandInfo lnv_command_info_default(void);

typedef void (*LnvCommandListenerFn)(LnvUi *ui, LnvCommand command,
                                     LnvCommandChangeFlags changed, void *user);

/**
 * Set checked state of a checkable command. For radio-grouped commands, setting `checked == true`
 * atomically unchecks siblings in the same `(scope, radio_group)` and notifies listeners.
 * @thread owner-thread
 * @ownership Borrows `ui`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION (!checkable or
 *         called during layout/draw), or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_command_set_checked(LnvUi *ui, LnvCommand command, bool checked);

/**
 * Query whether `command` is valid, checkable, and currently checked.
 * @thread owner-thread
 * @ownership Pure query.
 * @return true if valid, checkable, and checked; false otherwise.
 * @stability experimental
 */
LNV_API bool lnv_ui_command_is_checked(const LnvUi *ui, LnvCommand command);

/**
 * Update display label of `command` (UTF-8 <= 256B, deep-copied) and emit LNV_COMMAND_CHANGE_LABEL.
 * @thread owner-thread
 * @ownership Borrows `ui` and `label_utf8`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_command_set_label(LnvUi *ui, LnvCommand command, const char *label_utf8);

/**
 * Update icon name of `command` (`NULL` clears; UTF-8 <= 128B, deep-copied) and emit LNV_COMMAND_CHANGE_ICON.
 * @thread owner-thread
 * @ownership Borrows `ui` and `icon_name`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_command_set_icon(LnvUi *ui, LnvCommand command, const char *icon_name);

/**
 * Snapshot metadata and current state of `command` into `*out_info` (within `out_info->size`).
 * @thread owner-thread
 * @ownership Borrows `ui`; string pointers in `*out_info` are borrowed until next command mutation/destroy.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_command_get_info(const LnvUi *ui, LnvCommand command, LnvCommandInfo *out_info);

/**
 * Return the total number of live registered commands in `ui`.
 * @thread owner-thread
 * @ownership Pure query.
 * @return Live command count (0 on NULL or wrong thread).
 * @stability experimental
 */
LNV_API uint32_t lnv_ui_command_count(const LnvUi *ui);

/**
 * Enumerate live command handles in stable registration order.
 * Passing `out_commands == NULL && cap == 0` queries `*out_total` only.
 * @thread owner-thread
 * @ownership Borrows `ui`; writes up to `cap` handles into `out_commands` and total live count into `*out_total`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_command_enumerate(const LnvUi *ui, LnvCommand *out_commands,
                                           uint32_t cap, uint32_t *out_total);

/**
 * Subscribe to command registry lifecycle and state changes (single source of truth fan-out).
 * @thread owner-thread
 * @ownership Borrows `ui`; caller keeps `user` valid until removed or `ui` destroyed.
 *            Writes non-zero `*out_id` (0 on error).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED (>64 listeners),
 *         LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_command_add_listener(LnvUi *ui, LnvCommandListenerFn fn, void *user,
                                              LnvCommandListenerId *out_id);

/**
 * Unsubscribe a command listener. Unknown/zero ID is a no-op; safe to call reentrantly from inside a listener.
 * @thread owner-thread
 * @ownership Borrows `ui`.
 * @stability experimental
 */
LNV_API void lnv_ui_command_remove_listener(LnvUi *ui, LnvCommandListenerId id);
```

- **重入与现有函数联动**：
  - 既有 `lnv_ui_command_set_enabled` 同样触发 `LNV_COMMAND_CHANGE_ENABLED`；`lnv_ui_command_create` 触发 `CREATED`；`lnv_ui_command_destroy` 触发 `DESTROYED`（监听器内仍可对句柄执行 `get_info` 只读查询，随后槽位回收）；
  - 所有监听器均在升高 `ui->callback_depth` 后调用，遵循 `src/ui/ui_internal.h` 既有延迟销毁与重入规则，监听器内增删监听或销毁命令安全无 UAF。

### 1.4 应用自定义图标注册（`include/lunivect/ui_workbench.h`，纳入 PR 1，`@stability experimental`）

既有 `Icon` 控件与工作台控件（`MenuBar`、`ToolBar`、`CommandPalette`、`TabView`、`DockSpace`）共用同一份按名字索引的图标注册表，支持**矢量路径**与**位图**两种来源；同名的注册项覆盖内置图标或先前注册项，注销后若存在同名内置图标则自动恢复内置图标。

```c
#define LNV_UI_MAX_CUSTOM_ICONS        1024u
#define LNV_UI_MAX_ICON_NAME_BYTES     128u
#define LNV_UI_MAX_ICON_BITMAP_DIM     256u
#define LNV_UI_MAX_ICON_PATH_COMMANDS  1024u
#define LNV_UI_MAX_ICON_PATH_POINTS    4096u

typedef uint32_t LnvIconKind;
#define LNV_ICON_VECTOR 0u /* LnvPathData + viewbox; tinted with theme/foreground color */
#define LNV_ICON_BITMAP 1u /* straight-alpha RGBA8 pixels; deep-copied, lazy GPU upload */

typedef uint32_t LnvIconFlags;
#define LNV_ICON_FLAG_STROKE   0x1u /* VECTOR only: stroke path instead of fill */
#define LNV_ICON_FLAG_TINTABLE 0x2u /* BITMAP only: multiply RGB by foreground tint */

typedef struct LnvIconDesc {
    uint32_t size;                    /* = sizeof(LnvIconDesc) */
    LnvIconKind kind;
    LnvIconFlags flags;
    /* VECTOR fields (ignored when kind == LNV_ICON_BITMAP): */
    const LnvPathData *path;          /* deep-copied commands & points; <= 1024 cmds / 4096 pts */
    float viewbox_width;              /* finite > 0 */
    float viewbox_height;             /* finite > 0 */
    LnvFillRule fill_rule;            /* default LNV_FILL_NONZERO (when FLAG_STROKE is clear) */
    float stroke_width;               /* finite > 0 in viewbox units (when FLAG_STROKE is set) */
    /* BITMAP fields (ignored when kind == LNV_ICON_VECTOR): */
    const uint8_t *rgba8_pixels;      /* straight-alpha RGBA8, deep-copied */
    uint32_t width;                   /* 1..256 */
    uint32_t height;                  /* 1..256 */
    uint32_t stride_bytes;            /* 0 = width * 4; otherwise >= width * 4 */
} LnvIconDesc;

LNV_INLINE LnvIconDesc lnv_icon_desc_default(void);

/**
 * Register or replace a custom icon under `name` (1..128B valid UTF-8, no control chars) on `ui`.
 * Vector paths and RGBA8 bitmaps are deep-copied before return; bitmap GPU textures are created
 * lazily on draw and automatically recreated after GPU device loss.
 * @thread owner-thread
 * @ownership Borrows `ui`, `name`, and `desc` (all payloads deep-copied before return).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OVERFLOW,
 *         LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_icon_register(LnvUi *ui, const char *name, const LnvIconDesc *desc);

/**
 * Unregister a custom icon by `name` (restoring any built-in icon of the same name). No-op if absent.
 * @thread owner-thread
 * @ownership Borrows `ui` and `name`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_icon_unregister(LnvUi *ui, const char *name);

/**
 * Query whether `name` resolves to a registered custom or built-in icon on `ui`.
 * @thread owner-thread
 * @ownership Pure query.
 * @return true if found, false otherwise.
 * @stability experimental
 */
LNV_API bool lnv_ui_icon_exists(const LnvUi *ui, const char *name);
```

---

## 2. 统一声明式菜单模型、`MenuBar` 与 macOS `NSMenu` 自动桥接

### 2.1 设计目标（一份描述跨三桌面）

应用只写**一棵菜单树（`LnvMenuModel`）**，叶节点绑定命令名并按需标注跨平台标准语义角色 `role`（不再需要用 `platform_mask` 单独为 macOS 重写第二棵菜单树）：

- **Windows / Linux**：渲染为应用布局树中的窗口内 `MenuBar` 控件（支持 `Alt` 助记键、AltGr 保护、方向键、F10、鼠标划过切换与屏幕阅读器角色）；标准编辑角色优先交给打开菜单前聚焦的文本控件；
- **macOS**：`LnvApp` 自动将其翻译为 `RFC-0026` §7 的 `LnvAppMenuItem` 树（含 2026-12-20 勘误新增的 `SERVICES`、`WINDOW_MENU`、`HELP_MENU`、`TOGGLE_FULLSCREEN`），自动将 `ABOUT`/`SETTINGS`/`QUIT` 归位至应用菜单并补齐标准系统项，调用 `lnv_platform_set_app_menu`，并监听命令状态做增量 `lnv_platform_app_menu_set_item_state`。

### 2.2 `LnvMenuModel` 公共 API（`include/lunivect/ui_workbench.h`，`@stability experimental`）

为保持 `Lunivect::UI` 零依赖 `Lunivect::Platform`，`role` 字段使用 `uint32_t`（数值严格对齐 `RFC-0026` §7.3 `LnvAppMenuRole` `0u..19u`，在 `tests/app/` 以静态断言锁死等价）：

```c
typedef struct LnvMenuModel LnvMenuModel;

typedef uint32_t LnvMenuModelItemKind;
#define LNV_MENU_MODEL_COMMAND   0u /* binds `command_name` (or OS-handled role) */
#define LNV_MENU_MODEL_SUBMENU   1u /* nested submenu with `children[0..child_count-1]` */
#define LNV_MENU_MODEL_SEPARATOR 2u

typedef uint32_t LnvMenuPlatformMask;
#define LNV_MENU_PLAT_ALL     0u   /* visible on all desktop platforms */
#define LNV_MENU_PLAT_WINDOWS 0x1u
#define LNV_MENU_PLAT_LINUX   0x2u
#define LNV_MENU_PLAT_MACOS   0x4u

#define LNV_MENU_MODEL_MAX_TOP_MENUS   32u
#define LNV_MENU_MODEL_MAX_DEPTH       8u
#define LNV_MENU_MODEL_MAX_ITEMS       512u
#define LNV_MENU_MODEL_MAX_LABEL_BYTES 256u

/* Array element (RFC-0021 §3 cat. ③): flags + reserved0/reserved1 must be 0. */
typedef struct LnvMenuModelItem {
    LnvMenuModelItemKind kind;
    const char *command_name;         /* COMMAND: target command name (NULL only if OS-handled role) */
    const char *label_utf8;           /* SUBMENU: required; COMMAND: optional override (NULL = command label) */
    uint32_t role;                    /* 0 = NONE; cross-platform role matching RFC-0026 §7 LnvAppMenuRole 0..19 */
    LnvMenuPlatformMask platform_mask;/* 0 = all platforms */
    const struct LnvMenuModelItem *children;
    uint32_t child_count;
    uint32_t flags;                   /* must be 0 */
    uint32_t reserved0;               /* must be 0 */
    uint32_t reserved1;               /* must be 0 */
} LnvMenuModelItem;

/**
 * Create a declarative menu model by validating and deep-copying `top_menus`.
 * Top-level items must all be `LNV_MENU_MODEL_SUBMENU`. Validates depth (<=8), total items (<=512),
 * UTF-8/label limits (<=256B), zero flags/reserved fields, and role constraints
 * (`SERVICES`/`WINDOW_MENU`/`HELP_MENU` on SUBMENU only, <=1 each; `TOGGLE_FULLSCREEN` on COMMAND only).
 * @thread owner-thread (of `ctx`)
 * @ownership Caller owns `*out_model` (NULL on error); destroy with lnv_menu_model_destroy.
 *            All input strings and arrays are deep-copied before return.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_menu_model_create(LnvContext *ctx, const LnvMenuModelItem *top_menus,
                                        uint32_t count, LnvMenuModel **out_model);

/**
 * Atomically replace all items in `model` and notify all bound `MenuBar`s and `LnvApp`.
 * On any validation or OOM error, previous items remain intact.
 * @thread owner-thread
 * @ownership Borrows `model` and `top_menus` (deep-copied before return).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_menu_model_set_items(LnvMenuModel *model, const LnvMenuModelItem *top_menus,
                                           uint32_t count);

/**
 * Destroy `model` (NULL-safe). Automatically unbinds from every attached `MenuBar` and `LnvApp`
 * via internal observer teardown before freeing (callers do not need to unbind manually first).
 * @thread owner-thread
 * @ownership Consumes `model`.
 * @stability experimental
 */
LNV_API void lnv_menu_model_destroy(LnvMenuModel *model);
```

- **打开前焦点解析（强制不变量）**：
  - `MenuBar` 在进入激活态或展开下拉菜单的瞬间捕获当前键盘焦点 **`previous_focus`**（并监听其销毁，若期间被销毁则回落 `{0}` 全局）；
  - 整个菜单打开期间，所有 `LNV_MENU_MODEL_COMMAND` 的解析（显示文字、图标、生效快捷键、启用态、勾选态）**一律以 `previous_focus` 为作用域起点调用 `lnv_ui_find_command(ui, command_name, previous_focus)`**，绝不用临时获得焦点的菜单栏自身解析，避免绑定在编辑器作用域上的 `edit.comment` 等命令被误判为“未注册”而置灰；
  - 触发菜单项时，先关闭弹层并归还焦点至 `previous_focus`，再针对该焦点作用域执行命令；
  - 仅用于 macOS OS 直连角色（`SERVICES`/`HIDE`/`HIDE_OTHERS`/`SHOW_ALL`）且 `command_name == NULL` 的条目，在 Windows/Linux `MenuBar` 中自动过滤并折叠相邻/首尾多余分隔符。

### 2.3 窗口内 `MenuBar` 控件（`LNV_WIDGET_MENU_BAR`、`LNV_ROLE_MENU_BAR = 38u`）

- **元数据（`metadata/widgets/MenuBar.json`，归入 `LNV_WIDGETS_PRO`）**：
  - 属性：`autoHideOnNativeAppMenu`（`Bool`，默认 `true`——由 `LnvApp` 在 `caps_ex.app_menu == true` 的 macOS 上自动置折叠隐藏）；`showMnemonics`（`Enum`: `auto`［按左 `Alt` 时显示下划线］/ `always` / `never`，默认 `auto`）。
  - 控件函数：
    ```c
    /**
     * Bind or clear (`model == NULL`) the declarative menu model rendered by `menu_bar`.
     * Destroying `model` automatically unbinds `menu_bar`.
     * @thread owner-thread
     * @ownership Borrows `ui` and `model`.
     * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION (layout/draw),
     *         LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
     * @stability experimental
     */
    LNV_API LnvResult lnv_menu_bar_set_model(LnvUi *ui, LnvNode menu_bar, const LnvMenuModel *model);
    ```
- **键盘、AltGr 与标准编辑角色契约**：
  - **激活与焦点归还**：左 `Alt` 单独按下并抬起（无其他键或指针点击介入）或 `F10` 进入菜单栏焦点态，捕获 `previous_focus` 并高亮首个顶层菜单；再次左 `Alt`/`F10` 或 `Esc` 退出并归还焦点至 `previous_focus`；
  - **AltGr 保护（欧洲键盘，Windows 上产生 `Ctrl+Alt`）**：
    - 单独按下并抬起右 `Alt` / `AltGr`（含 `LNV_MOD_CTRL | LNV_MOD_ALT` 合成态）**绝不激活 `MenuBar`**；
    - `AltGr + 字母` 若该按键产生输入字符（或携带右 Alt / `Ctrl+Alt` 修饰），**绝不匹配 `MenuBar` 助记键**；
    - 处于活跃 IME 组合期间，`Alt+<字母>` 与助记键同样严格禁用；
  - **导航与 RTL**：`Alt+<助记字母>`（仅单 `Alt`，无 `Ctrl`/`Super`）直接展开匹配顶层下拉菜单；`Left`/`Right` 切换顶层菜单（RTL 自动镜像）；`Up`/`Down` 跳过分隔符；`Right`（RTL 为 `Left`）展开子菜单；`Left`（RTL 为 `Right`）关闭子菜单或切上一顶层；悬停无缝切换顶层下拉；
  - **Windows / Linux 标准编辑角色路由（`UNDO`/`REDO`/`CUT`/`COPY`/`PASTE`/`SELECT_ALL`）**：通过 `MenuBar` 触发上述 6 个 `role` 时，**先交由 `previous_focus` 对应的文本输入控件（`TextField` / `TextArea`）处理**；仅当 `previous_focus` 不是文本控件或未消费时，再执行条目绑定的 `command_name`（确保“编辑 > 复制”对弹窗/属性栏里的输入框始终生效，且单次执行无双分派）；
  - **无障碍语义映射**：新增 `#define LNV_ROLE_MENU_BAR 38u`（Windows UIA `UIA_MenuBarControlTypeId`），顶层菜单项暴露为 `LNV_ROLE_MENU_ITEM`（带 `EXPANDED`/`EXPAND`/`COLLAPSE`），弹层复用 `LNV_ROLE_MENU`（19）、`LNV_ROLE_MENU_ITEM`（20）与 `LNV_ROLE_SEPARATOR`（21）。

### 2.4 `LnvApp` 自动桥接（`include/lunivect/app.h`，依 OQ-2 定案，`@stability experimental`）

```c
/**
 * Attach an application-wide declarative menu model to `app` (write once, run on all three desktops).
 * - On Windows / Linux (`caps_ex.app_menu == false`): binds `model` to every UI window that already
 *   contains a `MenuBar` widget in its UI tree. The library NEVER injects nodes into the user's UI
 *   tree; if a UI window has no `MenuBar` node, no in-window menu is rendered and a single warning
 *   is logged once per window.
 * - On macOS (`caps_ex.app_menu == true`): hides in-window `MenuBar` nodes whose
 *   `autoHideOnNativeAppMenu` is true, translates `model` + active window's `LnvUi` commands into
 *   `lnv_platform_set_app_menu`, incrementally updates enabled/checked via
 *   `lnv_platform_app_menu_set_item_state`, and dispatches `LNV_EVENT_APP_MENU_ACTIVATED` once
 *   (honoring RFC-0026 §7.1 target_window_id and focus/document version guards).
 * Destroying `model` automatically unbinds `app`. Passing `model == NULL` unbinds and restores
 * default macOS menu / clears bound `MenuBar`s.
 * @thread app-thread
 * @ownership Borrows `app` and `model`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (inside callback),
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD, or platform error.
 * @stability experimental
 */
LNV_API LnvResult lnv_app_set_menu_model(LnvApp *app, const LnvMenuModel *model);
```

- **macOS 自动应用菜单归位规则（真正“只写一次”）**：
  - 桥接时扫描整棵 `LnvMenuModel`：若应用未显式提供独立的应用菜单（即首个顶层菜单不含 `LNV_APP_MENU_ROLE_SERVICES` 或 `LNV_APP_MENU_ROLE_HIDE`），`LnvApp` 自动在最左侧生成标准 macOS 应用菜单（标题取 `LnvAppDesc::app_name`）：
    1. 将原树中标有 `ABOUT`（如在 `Help` 中）、`SETTINGS`（如在 `Edit`/`File` 中）、`QUIT`（如在 `File` 中）的条目自动搬入应用菜单标准位置（并从原父菜单摘除，同时折叠原父菜单因此产生的相邻或首尾多余分隔符）；
    2. 按 macOS HIG 顺序补齐 `SERVICES` 子菜单、`HIDE`（`Cmd+H`）、`HIDE_OTHERS`（`Opt+Cmd+H`）、`SHOW_ALL` 及分隔符；
    3. 原树中若含 `WINDOW_MENU`/`HELP_MENU`/`TOGGLE_FULLSCREEN` 角色则原位保留并直连对应 `NSApp` 属性/selector；
  - 若应用已显式提供应用菜单（首顶层菜单含 `SERVICES` 或 `HIDE`），桥接层完全尊重应用结构，不额外自动生成应用菜单；
  - **两段连按与多键位衔接**：macOS `NSMenuItem` 原生只支持单段单快捷键；桥接时仅将命令主绑定（`chords[0]`）为单段快捷键者写入 `LnvAppMenuItem::shortcut`，主绑定为两段连按或次级绑定（`chords[1..3]`）均由 `LnvUi` 键位调度器（§4）统一处理，避免 AppKit 误截获首段。
- **和按键的先后**（2027-01-01，KI-333）：从原生菜单选的命令，目标窗口还有没处理的事件时排进它的队列，所以先敲的字先到，再执行“保存”。队列是空的就当场执行。窗口不更新界面（隐藏、最小化、设备丢失）时也当场执行，不等它回来。
- **什么时候重算**（KI-373）：模型、命令、作用域、前面的窗口变了才算；焦点动了但看得到的命令一样时不算。关窗口的那一轮就换成新的。内存不够时 250 毫秒以后再试，直到成功。

---

## 3. `ToolBar` 与 `StatusBar`

### 3.1 `ToolBar`（`LNV_WIDGET_TOOL_BAR`、`LNV_ROLE_TOOL_BAR = 39u`）

- **硬上限**：`LNV_TOOLBAR_MAX_ITEMS = 128u`。
- **元数据（`metadata/widgets/ToolBar.json`，归入 `LNV_WIDGETS_PRO`）**：
  - 属性：`orientation`（`horizontal` / `vertical`，默认 `horizontal`）、`displayMode`（`iconOnly` / `textOnly` / `iconTextBeside` / `iconTextBelow`，默认 `iconOnly`）、`iconSize`（`Float`，默认 `16.0`，范围 `[12.0, 48.0]`）、`overflowEnabled`（`Bool`，默认 `true`）。
- **焦点与命令作用域规则（强制不变量）**：
  - **鼠标点击工具栏按钮绝不夺走键盘焦点**，命令始终按当前焦点节点（如活动编辑器）的作用域解析与执行；
  - 通过 `Tab` 键进入工具栏时，工具栏记录进入前的 `previous_focus`，在工具栏持有键盘焦点期间一律按 `previous_focus` 解析全部按钮的启用/勾选/快捷键与执行目标（若 `previous_focus` 被销毁则回落全局 `{0}`）。
- **C API（`include/lunivect/ui_workbench.h`，`@stability experimental`）**：
  ```c
  #define LNV_TOOLBAR_MAX_ITEMS 128u

  typedef uint32_t LnvToolBarItemKind;
  #define LNV_TOOLBAR_ITEM_COMMAND   0u /* binds command_name; inherits label/icon/enabled/checked/shortcut */
  #define LNV_TOOLBAR_ITEM_SEPARATOR 1u
  #define LNV_TOOLBAR_ITEM_SPACER    2u /* flexible spacer pushing following items to far end */
  #define LNV_TOOLBAR_ITEM_CUSTOM    3u /* detached LnvNode child (e.g. search TextField / ComboBox) */

  typedef uint32_t LnvToolBarDisplayMode;
  #define LNV_TOOLBAR_DISPLAY_ICON_ONLY        0u
  #define LNV_TOOLBAR_DISPLAY_TEXT_ONLY        1u
  #define LNV_TOOLBAR_DISPLAY_ICON_TEXT_BESIDE 2u
  #define LNV_TOOLBAR_DISPLAY_ICON_TEXT_BELOW  3u

  /* Array element (RFC-0021 §3 cat. ③): flags + reserved0/reserved1 must be 0. */
  typedef struct LnvToolBarItemDesc {
      LnvToolBarItemKind kind;
      const char *command_name;     /* COMMAND only (1..256B UTF-8) */
      const char *tooltip_utf8;     /* optional override; NULL uses command label + effective primary shortcut */
      LnvNode custom_node;          /* CUSTOM only; detached node owned by ToolBar ONLY on LNV_OK */
      bool hide_in_overflow;        /* CUSTOM only: true = hide when overflowing; false = move into popup */
      uint32_t flags;               /* must be 0 */
      uint32_t reserved0;           /* must be 0 */
      uint32_t reserved1;           /* must be 0 */
  } LnvToolBarItemDesc;

  /**
   * Atomically replace all items of `tool_bar`. On error, previous items remain intact and any
   * `custom_node` entries remain caller-owned.
   * @thread owner-thread
   * @ownership Borrows `ui` and `items`; takes ownership of `custom_node` children ONLY on LNV_OK.
   * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_STALE_HANDLE,
   *         LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
   * @stability experimental
   */
  LNV_API LnvResult lnv_tool_bar_set_items(LnvUi *ui, LnvNode tool_bar,
                                           const LnvToolBarItemDesc *items, uint32_t count);
  ```
- **溢出菜单与无障碍**：溢出按钮（`>>`）展开标准 `Menu` 弹层保留命令勾选/启用/快捷键，图标取自 §1.4 统一图标表；roving tabindex（`Left`/`Right`、`Home`/`End`）；无障碍角色 `LNV_ROLE_TOOL_BAR = 39u`（Windows UIA `UIA_ToolBarControlTypeId`）。

### 3.2 `StatusBar`（`LNV_WIDGET_STATUS_BAR`、`LNV_ROLE_STATUS_BAR = 40u`）

- **硬上限**：`LNV_STATUS_BAR_MAX_SECTIONS = 32u`，`LNV_STATUS_BAR_MAX_TEXT_BYTES = 512u`，`LNV_STATUS_BAR_MAX_ID_BYTES = 64u`。
- **元数据（`metadata/widgets/StatusBar.json`，归入 `LNV_WIDGETS_PRO`）**：
  - 属性：`height`（默认 `24.0` DIP）；**无障碍播报默认关闭**，改由每个分区单独通过 `LnvStatusSectionDesc::live_region`（默认 `false`）显式开启，防止光标行列号每次移动刷屏打断屏幕阅读器。
- **C API（`include/lunivect/ui_workbench.h`，`@stability experimental`）**：
  ```c
  #define LNV_STATUS_BAR_MAX_SECTIONS   32u
  #define LNV_STATUS_BAR_MAX_TEXT_BYTES 512u
  #define LNV_STATUS_BAR_MAX_ID_BYTES   64u

  typedef uint32_t LnvStatusSectionKind;
  #define LNV_STATUS_SECTION_TEXT     0u /* plain text label (e.g. cursor Ln/Col, chord hint) */
  #define LNV_STATUS_SECTION_COMMAND  1u /* clickable command trigger (e.g. UTF-8 / LF / branch) */
  #define LNV_STATUS_SECTION_PROGRESS 2u /* compact progress bar (determinate 0..1 or indeterminate) + label */
  #define LNV_STATUS_SECTION_CUSTOM   3u /* detached custom LnvNode */

  typedef uint32_t LnvStatusSectionAlign;
  #define LNV_STATUS_ALIGN_START 0u      /* left in LTR, right in RTL */
  #define LNV_STATUS_ALIGN_END   1u      /* right in LTR, left in RTL */

  /* Array element (RFC-0021 §3 cat. ③): flags + reserved0/reserved1 must be 0. */
  typedef struct LnvStatusSectionDesc {
      const char *section_id;        /* unique stable key (1..64B UTF-8) */
      LnvStatusSectionKind kind;
      LnvStatusSectionAlign align;
      const char *text_utf8;         /* initial text (<= 512B; optional) */
      const char *command_name;      /* COMMAND only */
      const char *tooltip_utf8;      /* optional <= 256B */
      LnvNode custom_node;           /* CUSTOM only */
      float min_width_dip;           /* >= 0; 0 = fit content */
      float max_width_dip;           /* 0 = unbounded */
      float flex;                    /* >= 0; stretch weight */
      int32_t priority;              /* higher priority kept longer when bar shrinks */
      bool visible;                  /* default true */
      bool live_region;              /* default false; opt-in polite screen-reader announcement for this section */
      uint32_t flags;                /* must be 0 */
      uint32_t reserved0;            /* must be 0 */
      uint32_t reserved1;            /* must be 0 */
  } LnvStatusSectionDesc;

  /**
   * Atomically configure all sections of `status_bar`. Rejects duplicate `section_id`, non-finite
   * widths/flex, non-zero flags/reserved, or limits exceeded without mutating existing sections.
   * @thread owner-thread
   * @ownership Borrows `ui` and `sections`; takes ownership of `custom_node` ONLY on LNV_OK.
   * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_STALE_HANDLE,
   *         LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
   * @stability experimental
   */
  LNV_API LnvResult lnv_status_bar_set_sections(LnvUi *ui, LnvNode status_bar,
                                                const LnvStatusSectionDesc *sections, uint32_t count);

  /** Update text of an existing TEXT / COMMAND / PROGRESS section without rebuilding the bar. */
  LNV_API LnvResult lnv_status_bar_set_text(LnvUi *ui, LnvNode status_bar,
                                            const char *section_id, const char *text_utf8);

  /** Update progress state of a PROGRESS section (`value_0_1` clamped to [0,1]; NaN/Inf rejected). */
  LNV_API LnvResult lnv_status_bar_set_progress(LnvUi *ui, LnvNode status_bar,
                                                const char *section_id, float value_0_1,
                                                bool indeterminate, bool visible);

  /** Toggle visibility of an existing section. */
  LNV_API LnvResult lnv_status_bar_set_visible(LnvUi *ui, LnvNode status_bar,
                                               const char *section_id, bool visible);
  ```
- **窄窗口降级与无障碍**：总宽不足时按 `priority` 从低到高依次隐藏分区；最后一个可见分区不隐藏，宽度限制为可用宽度并以省略号截断；无障碍角色 `LNV_ROLE_STATUS_BAR = 40u`（Windows UIA `UIA_StatusBarControlTypeId`），仅 `live_region == true` 的分区在文本变更时发送 polite live-region 变更通知。

---

## 4. 键位系统与两段连按（`LnvKeymap`）

### 4.1 键位模型、作用域重叠、多键位与性能索引

1. **无独立字符串上下文（1.0 不设 `when_context`）**：
   - 上下文就是命令的 **`LnvCommandDesc::scope`**（`{0}` 为全局，否则为 UI 子树节点）；
   - 默认层直接来自命令注册时的 `(shortcut, shortcut_second)`（无额外 `set_default` 函数）；
   - 用户覆盖层按 **`command_name`** 生效：每个命令可绑定 `0..4` 个键位（`LNV_KEYMAP_MAX_CHORDS_PER_COMMAND = 4u`，如 `edit.redo` 同时绑定 `Ctrl+Y` 与 `Ctrl+Shift+Z`）；`count == 0` 表示显式解绑默认快捷键；`chords[0]` 用于菜单/工具栏/命令面板的快捷键显示文本；
   - **延迟生效与无损保存**：`lnv_ui_keymap_set_user` 或 `lnv_ui_keymap_load_json` 遇到尚未注册的 `command_name` 时**必须原样保留**在用户覆盖表中；待该命令随后注册时自动生效，且 `save_json` 不会丢弃它。
2. **作用域重叠与确定性优先级**：
   - 两条命令的绑定**重叠**，当且仅当两者的 `scope` 相同、存在祖先/后代关系、或其中至少一个为全局（`{0}`）；
   - **匹配优先级**：从当前焦点节点沿父链**由内到外**查找至全局 `{0}`；
   - **同作用域单段与两段共存规则**：在同一作用域内若单段 `A` 与两段 `A B` 并存，按下 `A` 时**进入 `PENDING_CHORD` 等待状态而不即时触发单段 `A`**，同时 `lnv_ui_keymap_find_conflicts` 会将其报告为 `LNV_KEY_CONFLICT_PREFIX`。
3. **按键索引加速（4,096 命令上限）**：
   - `LnvUi` 内部维护按首段规范化 `(key, mods)` 哈希索引的加速表，仅在命令增删或用户键位变化时增量/惰性重建；每次按键仅做 $O(1)$ 哈希查找，绝不对每层作用域线性扫描全部命令。
4. **两段连按状态机、`TEXT_INPUT` 抑制与 AltGr / IME 保护**：
   - **IME 组合抑制**：活跃 IME 组合期间（`TEXT_EDITING` 非空）绝不匹配任何单段或两段快捷键；`PENDING_CHORD` 下进入 IME 组合立即取消回 `IDLE`；
   - **AltGr 保护**：Windows 欧洲键盘（如波兰/德语布局）的 AltGr（合成 `Ctrl+Alt`）若与字母组合产生文本输入，绝不匹配 `Ctrl+Alt+<字母>` 快捷键；
   - **第二段 `TEXT_INPUT` 抑制**：在 `PENDING_CHORD` 下，第二段非修饰键被消费（无论是匹配执行命令还是因不匹配取消连按）时，**紧随同一原生按键而来的 `TEXT_INPUT` 事件也必须一并丢弃**，防止向当前编辑器误插入残留字符；
   - **状态转换**：
     - `IDLE` → 首段匹配至少一个两段绑定：进入 `PENDING_CHORD`，设 UI 定时器超时（默认 `1500 ms`，范围 `200..10000 ms`），向 `lnv_ui_root(ui)` 派发 `LNV_UI_EVENT_KEY_CHORD_PENDING`（`args = const LnvKeyChordEventArgs *`）；
     - `PENDING_CHORD` 下：纯修饰键忽略；`Escape` 立即取消回 `IDLE`（消费 `Escape` 并派发 `LNV_UI_EVENT_KEY_CHORD_CANCELLED`）；命中某绑定的 `second` → 回 `IDLE`、消费按键与对应 `TEXT_INPUT`、执行命令；不匹配非修饰键 → 回 `IDLE`、消费按键与对应 `TEXT_INPUT`、派发 `LNV_UI_EVENT_KEY_CHORD_CANCELLED`；超时或窗口失焦 → 回 `IDLE` 并派发 `LNV_UI_EVENT_KEY_CHORD_CANCELLED`。

### 4.2 事件编号与公共 C API（`include/lunivect/ui.h`、`include/lunivect/ui_workbench.h`，`@stability experimental`）

```c
/* include/lunivect/ui.h built-in UI event IDs (follows LNV_UI_EVENT_POPUP_CLOSED = 24u) */
#define LNV_UI_EVENT_KEY_CHORD_PENDING   25u /* args: const LnvKeyChordEventArgs * */
#define LNV_UI_EVENT_KEY_CHORD_CANCELLED 26u /* args: const LnvKeyChordEventArgs * */

/* include/lunivect/ui_workbench.h */
#define LNV_KEYMAP_MAX_JSON_BYTES         (256u * 1024u)
#define LNV_KEYMAP_MAX_BINDINGS           2048u
#define LNV_KEYMAP_MAX_CHORDS_PER_COMMAND 4u
#define LNV_KEYMAP_MAX_JSON_DEPTH         8u
#define LNV_KEYMAP_MAX_KEY_STR_BYTES      64u

typedef struct LnvKeyChord {
    LnvShortcut first;                /* key == LNV_KEY_UNKNOWN means unbound */
    LnvShortcut second;               /* key == LNV_KEY_UNKNOWN means single-stroke */
} LnvKeyChord;

typedef uint32_t LnvKeybindingOrigin;
#define LNV_KEYBINDING_DEFAULT       0u
#define LNV_KEYBINDING_USER_OVERRIDE 1u
#define LNV_KEYBINDING_USER_UNBIND   2u

typedef uint32_t LnvKeyConflictKind;
#define LNV_KEY_CONFLICT_EXACT  1u    /* identical chord in overlapping scopes */
#define LNV_KEY_CONFLICT_PREFIX 2u    /* single stroke collides with two-chord prefix in overlapping scopes */

typedef struct LnvKeybindingConflict {
    LnvKeyConflictKind kind;
    LnvKeyChord existing_chord;
    LnvNode existing_scope;           /* {0} = global */
    char command_name[LNV_UI_MAX_COMMAND_STR_BYTES];
} LnvKeybindingConflict;

typedef uint32_t LnvKeyChordCancelReason;
#define LNV_KEY_CHORD_CANCEL_NONE     0u /* used in LNV_UI_EVENT_KEY_CHORD_PENDING */
#define LNV_KEY_CHORD_CANCEL_ESCAPE   1u
#define LNV_KEY_CHORD_CANCEL_MISMATCH 2u
#define LNV_KEY_CHORD_CANCEL_TIMEOUT  3u
#define LNV_KEY_CHORD_CANCEL_FOCUS    4u
#define LNV_KEY_CHORD_CANCEL_IME      5u

typedef struct LnvKeyChordEventArgs {
    LnvKeyChord pending;              /* first filled, second empty */
    LnvKeyChordCancelReason reason;   /* NONE for PENDING; cancel cause for CANCELLED */
} LnvKeyChordEventArgs;

/**
 * Configure two-chord timeout in milliseconds (valid range [200, 10000]; default 1500).
 * @thread owner-thread
 * @ownership Borrows `ui`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_keymap_set_chord_timeout_ms(LnvUi *ui, uint32_t timeout_ms);

/**
 * Set user keymap overrides for `command_name` (up to 4 chords; `count == 0` explicitly unbinds
 * the command's default shortcut). `chords[0]` is used for display text. Retains overrides even
 * if `command_name` is not registered yet. Rebuilds key index and emits `LNV_COMMAND_CHANGE_SHORTCUT`.
 * @thread owner-thread
 * @ownership Borrows `ui`, `command_name`, and `chords[0..count-1]` (deep-copied).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED (>4 chords or >2048 bindings),
 *         LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_keymap_set_user(LnvUi *ui, const char *command_name,
                                         const LnvKeyChord *chords, uint32_t count);

/**
 * Remove user overrides for `command_name` (`NULL` resets ALL user overrides back to defaults).
 * Rebuilds key index and emits `LNV_COMMAND_CHANGE_SHORTCUT`.
 * @thread owner-thread
 * @ownership Borrows `ui` and `command_name`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_keymap_reset_user(LnvUi *ui, const char *command_name);

/**
 * Query effective chords (`0..4`) for `command_name` (resolved against `scope`, `{0}` = global).
 * Passing `out_chords == NULL && cap == 0` queries `*out_count` and `*out_origin` only.
 * @thread owner-thread
 * @ownership Borrows `ui`; writes up to `cap` chords into `out_chords`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_keymap_get_effective(const LnvUi *ui, const char *command_name, LnvNode scope,
                                              LnvKeyChord *out_chords, uint32_t cap, uint32_t *out_count,
                                              LnvKeybindingOrigin *out_origin);

/**
 * Find all exact and prefix conflicts for `chord` overlapping `scope` (`{0}` = global).
 * Two bindings overlap iff scopes are equal, ancestor/descendant, or either is `{0}`.
 * Passing `out == NULL && cap == 0` queries `*out_total` only.
 * @thread owner-thread
 * @ownership Borrows `ui`; writes up to `cap` entries into `out` and total count into `*out_total`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_keymap_find_conflicts(const LnvUi *ui, LnvKeyChord chord, LnvNode scope,
                                               LnvKeybindingConflict *out, uint32_t cap,
                                               uint32_t *out_total);

/**
 * Format `chord` into platform-idiomatic UTF-8 text (e.g. "Ctrl+K, Ctrl+C" or "Cmd+K, Cmd+C").
 * `buf == NULL || cap == 0` queries required bytes (excluding NUL) in `*out_len`.
 * @thread owner-thread
 * @ownership Borrows `ui`; writes NUL-terminated UTF-8 into `buf`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_keymap_format_chord(const LnvUi *ui, LnvKeyChord chord,
                                             char *buf, size_t cap, size_t *out_len);

/**
 * Serialize user keymap overrides (including entries for not-yet-registered commands) as versioned
 * UTF-8 JSON: `{"version":1,"bindings":[{"command":"edit.redo","keys":["Primary+Y","Primary+Shift+Z"]},
 * {"command":"file.save","keys":[]}]}` (empty `keys` array = explicit user unbind).
 * Replaces `out_json` atomically on LNV_OK; leaves `out_json` untouched on failure.
 * @thread owner-thread
 * @ownership Borrows `ui` and `out_json`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_keymap_save_json(const LnvUi *ui, LnvStrBuf *out_json);

/**
 * Parse and atomically replace user keymap overrides from untrusted UTF-8 JSON.
 * Reuses `core_json_internal` with strict limits (`<= 256 KiB`, depth `<= 8`, bindings `<= 2048`,
 * `<= 4` chords per command, duplicate object keys and duplicate command entries rejected,
 * unknown `version != 1` rejected, malformed key strings rejected).
 * On any failure, existing user bindings remain 100% unchanged.
 * @thread owner-thread
 * @ownership Borrows `ui` and `json[0..len)`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_keymap_load_json(LnvUi *ui, const char *json, size_t len);
```

- **不可信输入与 Fuzz**：新增 `tests/fuzz/fuzz_keymap_json.c`（调用 `lnv_ui_keymap_load_json` 并在成功时验证 `save_json` 往返与冲突查询不崩溃、零泄漏），纳入 `ci.yml` 60 s 冒烟与 G-07。

---

## 5. `CommandPalette`（命令面板与引用计数异步取消令牌）

### 5.1 定位、焦点解析与多字段模糊匹配

- **打开前焦点解析**：`lnv_command_palette_open` 捕获当前焦点 **`previous_focus`**（若当前焦点在 `ToolBar` 或其子控件上，命令作用域继承该工具栏保存的 `previous_focus`）；整个打开期间内置命令提供方一律按该作用域解析可用命令与启用态；执行选中命令前先关闭弹层并归还焦点至 `previous_focus`，再派发命令。
- **前缀 `""` 默认混合模式（rv430 定案）**：注册 `prefix_utf8 = ""` 的提供方与内置命令**合并显示**（统一按 `score` 降序稳定排序，并列保留提交顺序），不取代内置命令；最多 200 行里给该提供方留 50 行，任何一方不够时由另一方用完；其余非空前缀（如 `@`、`:`、`#`）按最长前缀匹配独占当前查询。
- **模糊匹配范围与排序（确定性线性扫描 $O(n + m)$，无正则回溯）**：
  - 内置命令提供方同时匹配 **显示文字（`label`）**、**命令名（`name`，如 `file.save`）** 与 **分类（`category`）**；
  - **排序权重**：显示文字命中严格排在仅命令名/分类命中之前（因此即使界面为中文，输入 `file save` 仍可稳定搜出“保存文件”命令，而输入中文显示名优先靠前）；同类命中内部按连续匹配 > 词首边界（空格、`.`、`_`、`/`、驼峰）> 靠前位置 > 较短候选排序，并列按注册顺序稳定输出；
  - 返回最多 `LNV_PALETTE_MAX_HIGHLIGHT_SPANS = 32u` 组 UTF-8 字节高亮区间。
- **引用计数取消令牌（`LnvPaletteQuery *`，依 OQ-3 方案 A + 审查定案）**：
  - 公共 API **不暴露裸 `LnvAtomicU64` 指针或裸 `epoch` 整数**（兼顾内存安全与 Rust/C# 绑定友好）；
  - 每次按键查询或提供方切换，面板将上一枚 `LnvPaletteQuery` 标记 cancelled 并释放面板所持引用，随后分配新 `LnvPaletteQuery`（内含原子引用计数、原子取消标志、不可变查询文本副本、`max_results` 以及内部 `(palette_id, provider_id, epoch)` 绑定）；
  - `provider->query(user, query)` 期间 `query` 为借用；**同步提供方**直接用 `query` 调用 `lnv_command_palette_submit_results` 无需 `retain`；**异步提供方**在派发工作线程前调用 `lnv_palette_query_retain(query)`，工作线程任意时刻可安全调用 `lnv_palette_query_is_cancelled(query)` 与 `lnv_palette_query_text(query, &len)`（即使面板或 `LnvUi` 已被销毁也绝无 UAF），完成后切回 UI 线程调用 `lnv_command_palette_submit_results(ui, palette, query, ...)` 并最终调用 `lnv_palette_query_release(query)`。

### 5.2 公共 C API（`include/lunivect/ui_workbench.h`，`@stability experimental`）

```c
#define LNV_PALETTE_MAX_PROVIDERS       16u
#define LNV_PALETTE_MAX_PREFIX_BYTES    16u
#define LNV_PALETTE_MAX_QUERY_BYTES     256u
#define LNV_PALETTE_MAX_RESULTS         200u
#define LNV_PALETTE_MAX_HIGHLIGHT_SPANS 32u
#define LNV_PALETTE_MAX_ITEM_TEXT_BYTES 512u

typedef uint64_t LnvPaletteProviderId;
typedef struct LnvPaletteQuery LnvPaletteQuery;

typedef struct LnvTextByteSpan {
    uint32_t start;                   /* UTF-8 byte offset within label_utf8 */
    uint32_t len;                     /* UTF-8 byte length */
} LnvTextByteSpan;

/* Array element (RFC-0021 §3 cat. ③): flags + reserved0/reserved1 must be 0. */
typedef struct LnvPaletteItem {
    uint64_t item_id;                 /* provider-defined stable ID */
    const char *label_utf8;           /* primary text (1..512B UTF-8, copied) */
    const char *detail_utf8;          /* optional secondary text/category/address (<= 512B) */
    const char *shortcut_utf8;        /* optional right-aligned shortcut/badge (<= 64B) */
    const char *icon_name;            /* optional icon name (<= 128B) */
    int32_t score;                    /* higher ranks first */
    const LnvTextByteSpan *highlights;/* optional highlight spans (<= 32) */
    uint32_t highlight_count;
    bool enabled;                     /* false = shown dimmed, Enter ignored */
    uint32_t flags;                   /* must be 0 */
    uint32_t reserved0;               /* must be 0 */
    uint32_t reserved1;               /* must be 0 */
} LnvPaletteItem;

typedef void (*LnvPaletteQueryFn)(void *user, LnvPaletteQuery *query);
typedef void (*LnvPaletteExecuteFn)(void *user, uint64_t item_id);

typedef struct LnvPaletteProviderDesc {
    uint32_t size;                    /* = sizeof(LnvPaletteProviderDesc) */
    const char *prefix_utf8;          /* e.g. "@", ":", "#" ("" = default mixed mode; unique per palette) */
    const char *placeholder_utf8;     /* optional search input placeholder when prefix active */
    LnvPaletteQueryFn query;          /* required; `query` borrowed for call duration */
    LnvPaletteExecuteFn execute;      /* required */
    void *user;
} LnvPaletteProviderDesc;

LNV_INLINE LnvPaletteProviderDesc lnv_palette_provider_desc_default(void);

/**
 * Increment atomic reference count of `query` so an async worker can safely hold it past `query()`.
 * @thread any-thread
 * @ownership Caller acquires one reference and must pair with `lnv_palette_query_release`.
 * @stability experimental
 */
LNV_API void lnv_palette_query_retain(LnvPaletteQuery *query);

/**
 * Decrement atomic reference count of `query`, freeing its immutable buffer when count hits 0. NULL-safe.
 * @thread any-thread
 * @ownership Releases one reference.
 * @stability experimental
 */
LNV_API void lnv_palette_query_release(LnvPaletteQuery *query);

/**
 * Poll whether `query` has been superseded, provider removed, or palette closed/destroyed.
 * @thread any-thread
 * @ownership Pure atomic load.
 * @return true if cancelled (or NULL), false while still current.
 * @stability experimental
 */
LNV_API bool lnv_palette_query_is_cancelled(const LnvPaletteQuery *query);

/**
 * Return immutable NUL-terminated UTF-8 query text (prefix stripped) owned by `query`.
 * Valid for as long as the caller holds a reference to `query`.
 * @thread any-thread
 * @ownership Borrowed from `query`.
 * @return Non-NULL UTF-8 string ("" on NULL), writing byte length to optional `*out_len`.
 * @stability experimental
 */
LNV_API const char *lnv_palette_query_text(const LnvPaletteQuery *query, size_t *out_len);

/** Return maximum requested result count for `query` (<= LNV_PALETTE_MAX_RESULTS). @thread any-thread */
LNV_API uint32_t lnv_palette_query_max_results(const LnvPaletteQuery *query);

/**
 * Open `palette` as a top-centered dismissible overlay on `viewport`, saving `previous_focus`.
 * @thread owner-thread
 * @ownership Borrows `ui` and `initial_query_utf8`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_command_palette_open(LnvUi *ui, LnvNode palette, LnvViewportId viewport,
                                           const char *initial_query_utf8);

/**
 * Close `palette`, cancel active `LnvPaletteQuery`, and restore `previous_focus`.
 * @thread owner-thread
 * @ownership Borrows `ui`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_command_palette_close(LnvUi *ui, LnvNode palette);

/**
 * Register a custom sync/async data provider on `palette`. Rejects duplicate `prefix_utf8` or >16 providers.
 * @thread owner-thread
 * @ownership Borrows `ui` and `desc` (`desc->user` remains caller-owned until unregistered or palette destroyed).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_command_palette_add_provider(LnvUi *ui, LnvNode palette,
                                                   const LnvPaletteProviderDesc *desc,
                                                   LnvPaletteProviderId *out_id);

/**
 * Unregister a custom provider and cancel any active query bound to it. Safe if unknown/0.
 * @thread owner-thread
 * @ownership Borrows `ui`.
 * @stability experimental
 */
LNV_API void lnv_command_palette_remove_provider(LnvUi *ui, LnvNode palette, LnvPaletteProviderId id);

/**
 * Submit sync or async results for `query` on the UI owner thread.
 * If `query` is cancelled, belongs to another palette, or its provider was removed, discards cleanly
 * (returns `LNV_OK`, `*out_accepted = false`). Deep-copies all items/spans (<= 200 items, zero flags/reserved).
 * @thread owner-thread
 * @ownership Borrows `ui`, `query`, and `items[0..count-1]`; writes optional `*out_accepted`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_command_palette_submit_results(LnvUi *ui, LnvNode palette,
                                                     const LnvPaletteQuery *query,
                                                     const LnvPaletteItem *items, uint32_t count,
                                                     bool is_final, bool *out_accepted);
```

---

## 6. 文档级撤销栈（`LnvUndoStack`）

### 6.1 能力、分组失败恢复与淘汰契约

- **所有权唯一规则**：`lnv_undo_stack_push` **仅在返回 `LNV_OK` 时接管 `desc->cmd_user` 的所有权**；任何错误返回（参数非法、`redo()` 失败、OOM、超内存上限或重入拒绝）下，`desc->cmd_user` 均**保持归调用方所有**且栈状态完全不变。
- **合并（Coalescing）**：相邻两条命令若具有相同非零 `merge_id`、且未跨越干净状态标记、未跨越事务分组边界、未被显式 `seal_merge`，则调用 `existing->try_merge(existing_user, incoming_user, &new_memory_bytes)`；返回 `true` 时栈调用 `incoming->destroy` 释放并更新总内存统计，不新增栈项。
- **事务分组与第 N 条失败恢复（强制不变量）**：
  - `begin_group` / `end_group` / `abort_group` 支持嵌套最多 `LNV_UNDO_MAX_GROUP_DEPTH = 16u` 层；打开期间禁止 `undo`/`redo`/`set_clean`/`clear`（`LNV_ERR_PRECONDITION`）；
  - 当对一个分组执行 `undo()`（逆序逐条撤销组内命令）或 `redo()`（正序逐条重做组内命令）而在第 $k$ 条失败时：
    1. 栈立即对已成功执行的前 $0..k-1$ 条执行逆向恢复（`undo` 失败时正序 `redo` 恢复；`redo` 失败时逆序 `undo` 恢复），游标不移动并返回原错误；
    2. **若逆向恢复过程本身也失败**：文档状态已不可知，栈必须**清空全部历史、将干净状态永久置为未保存（`is_clean = false`、`clean_index = -1`）、触发变更监听并返回原错误**；
  - `abort_group()` 对组内已压入命令逆序执行 `undo()` 恢复；若其中某条 `undo()` 失败，同样按上述灾难恢复规则清空全部历史、标为未保存并返回该错误。
- **按整组淘汰与干净状态标记**：
  - 内存/条数超限时**严格按顶层整组（或单条独立命令）为单位**从最旧一端淘汰（绝不拆散已提交的事务分组），逐条调用 `destroy`；
  - 若已保存点 `clean_index` 被淘汰，或位于因新 `push` 而被截断的重做分支中，则 `clean_index` 置为失效哨兵（`-1`），**除非应用再次调用 `lnv_undo_stack_set_clean`，否则 `is_clean` 永远为 `false`**。

### 6.2 与输入控件自带撤销（`TextField` / `TextArea`）的关系（1.0 定案）

- **1.0 中 `TextField` 与 `TextArea` 仅支持内置本地撤销（`LOCAL`）**：
  - 当键盘焦点位于 `TextField` 或 `TextArea` 内时，`Ctrl/Cmd+Z` / `Ctrl/Cmd+Y` / `Ctrl/Cmd+Shift+Z` 与菜单 `UNDO`/`REDO` 角色一律由该输入控件本地撤销缓冲处理并**消费事件**——**即使该输入控件自身的本地撤销栈已空，也必须消费按键，绝不穿透落到文档级 `LnvUndoStack`**（避免用户在弹窗或搜索框里多按一次撤销误撤主文档）；
  - 文档级外部撤销模式（需提供位置、删除内容、插入内容的结构化编辑增量回调）不在 1.0 的 `TextField` / `TextArea` 中强加，改由 **`CodeEditor`（`T5-EXT-01`）** 专门提供并定义编辑增量回调；
  - 当焦点位于非文本控件（`Canvas`、`GraphView`、`TreeView`、`PropertyGrid`、`DockSpace` 等）时，`Ctrl/Cmd+Z` 与 `UNDO`/`REDO` 直接路由到当前活动文档的 `LnvUndoStack`。

### 6.3 公共 C API（`include/lunivect/core/undo.h`，归属 `Lunivect::Core`，`@stability experimental`）

```c
typedef struct LnvUndoStack LnvUndoStack;

#define LNV_UNDO_MAX_GROUP_DEPTH      16u
#define LNV_UNDO_MAX_LABEL_BYTES      256u
#define LNV_UNDO_DEFAULT_MAX_BYTES    (64u * 1024u * 1024u)
#define LNV_UNDO_DEFAULT_MAX_ENTRIES  4096u

typedef uint32_t LnvUndoPushFlags;
#define LNV_UNDO_PUSH_EXECUTE         0u   /* call redo() on push; if redo() fails, do not push */
#define LNV_UNDO_PUSH_ALREADY_APPLIED 0x1u /* mutation already applied; record without calling redo() */

typedef struct LnvUndoCommandVtbl {
    uint32_t size;                    /* = sizeof(LnvUndoCommandVtbl) */
    LnvResult (*redo)(void *cmd_user);
    LnvResult (*undo)(void *cmd_user);
    /* Optional: absorb `incoming_user` into `existing_user`; write updated size to `*inout_bytes`. */
    bool (*try_merge)(void *existing_user, void *incoming_user, size_t *inout_bytes);
    /* Called on eviction, redo-truncation, merge-absorb of incoming, abort, clear, destroy. */
    void (*destroy)(void *cmd_user, const LnvAllocator *allocator);
} LnvUndoCommandVtbl;

typedef struct LnvUndoCommandDesc {
    uint32_t size;                    /* = sizeof(LnvUndoCommandDesc) */
    const LnvUndoCommandVtbl *vtbl;   /* required; must outlive stack (typically static const) */
    void *cmd_user;                   /* transferred to stack ONLY on LNV_OK; caller keeps on any error */
    const char *label_utf8;           /* <= 256B UTF-8, deep-copied */
    uint64_t merge_id;                /* 0 = never merge */
    size_t memory_bytes;              /* caller-estimated payload footprint */
    LnvUndoPushFlags flags;
} LnvUndoCommandDesc;

typedef struct LnvUndoStateSnapshot {
    uint32_t size;
    uint32_t count;
    uint32_t index;                   /* next redo slot; 0 = at bottom */
    size_t used_bytes;
    bool can_undo;
    bool can_redo;
    bool is_clean;
    const char *undo_label;           /* borrowed until next stack mutation; NULL if !can_undo */
    const char *redo_label;           /* borrowed until next stack mutation; NULL if !can_redo */
} LnvUndoStateSnapshot;

typedef void (*LnvUndoListenerFn)(LnvUndoStack *stack, const LnvUndoStateSnapshot *state, void *user);

typedef struct LnvUndoStackDesc {
    uint32_t size;                    /* = sizeof(LnvUndoStackDesc) */
    size_t max_bytes;                 /* 0 = 64 MiB; minimum 4096 when non-zero */
    uint32_t max_entries;             /* 0 = 4096; minimum 1 */
} LnvUndoStackDesc;

LNV_INLINE LnvUndoStackDesc lnv_undo_stack_desc_default(void);
LNV_INLINE LnvUndoCommandDesc lnv_undo_command_desc_default(void);

/** Create a document undo stack bound to `ctx`'s owner thread and allocator. @thread owner-thread */
LNV_API LnvResult lnv_undo_stack_create(LnvContext *ctx, const LnvUndoStackDesc *desc,
                                        LnvUndoStack **out_stack);
/** Destroy `stack` and invoke `destroy` on every retained command. Accepts NULL. @thread owner-thread */
LNV_API void      lnv_undo_stack_destroy(LnvUndoStack *stack);

/**
 * Push a command onto `stack`. Ownership of `desc->cmd_user` transfers to `stack` ONLY on `LNV_OK`;
 * on ANY error (validation, redo failure, limit exceeded, OOM, precondition), caller retains `cmd_user`.
 * @thread owner-thread
 * @ownership Borrows `stack` and `desc`; takes `desc->cmd_user` solely on LNV_OK.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_PRECONDITION,
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD, or error from `redo()`.
 * @stability experimental
 */
LNV_API LnvResult lnv_undo_stack_push(LnvUndoStack *stack, const LnvUndoCommandDesc *desc);

/** Undo top command/group with rollback-on-partial-failure semantics (§6.1). @thread owner-thread */
LNV_API LnvResult lnv_undo_stack_undo(LnvUndoStack *stack);
/** Redo next command/group with rollback-on-partial-failure semantics (§6.1). @thread owner-thread */
LNV_API LnvResult lnv_undo_stack_redo(LnvUndoStack *stack);
/** Begin a transaction group (nestable up to depth 16). @thread owner-thread */
LNV_API LnvResult lnv_undo_stack_begin_group(LnvUndoStack *stack, const char *label_utf8);
/** Commit the innermost open transaction group. Empty group is a no-op. @thread owner-thread */
LNV_API LnvResult lnv_undo_stack_end_group(LnvUndoStack *stack);
/** Abort innermost open group, undoing and destroying its commands in reverse order (§6.1). @thread owner-thread */
LNV_API LnvResult lnv_undo_stack_abort_group(LnvUndoStack *stack);
/** Prevent the next push from merging with the current top entry. @thread owner-thread */
LNV_API void      lnv_undo_stack_seal_merge(LnvUndoStack *stack);
/** Mark current cursor position as clean (saved). Forbidden inside an open group. @thread owner-thread */
LNV_API LnvResult lnv_undo_stack_set_clean(LnvUndoStack *stack);
/** Clear all history entries and reset clean state to true. Forbidden inside an open group. @thread owner-thread */
LNV_API LnvResult lnv_undo_stack_clear(LnvUndoStack *stack);
/** Snapshot current stack state into `*out_state`. @thread owner-thread */
LNV_API LnvResult lnv_undo_stack_state(const LnvUndoStack *stack, LnvUndoStateSnapshot *out_state);
/** Set or clear (`fn == NULL`) single change listener. @thread owner-thread */
LNV_API LnvResult lnv_undo_stack_set_listener(LnvUndoStack *stack, LnvUndoListenerFn fn, void *user);
```

---

## 7. 三层版本化设置存储（`LnvSettings`）

### 7.1 分层、高版本保护、类型往返、多开合并与符号链接契约

1. **三层优先级（由高到低）**：`WORKSPACE -> USER -> DEFAULT`。`unset` 某层键后自动显露下一层值。
2. **高版本文件只读保护（绝不当损坏文件改名）**：
   - 文件格式：`{"version":1,"schema_version":<uint32>,"values":{...}}`；
   - **格式 `version > 1`（未来高版本）**：**绝不改名、绝不备份、绝不修改磁盘文件**！解析器先用宽松上限只探测根对象的 `version`（含超深、超 1 MiB、小数或超大整数），判定为未来高版本即按此分支处理。加载时清空该层内存（回退下层默认值），将目标层标记为**只读**，在 `LnvSettingsLoadReport` 置 `newer_version = true`、`corrupt = false`、`fell_back_to_defaults = true`、`read_only = true`，并返回 `LNV_ERR_UNSUPPORTED`；高版本的文件永远不会被低版本改写。`clear_layer` 只解锁内存里的这一层，之后可以存到别的路径；存到原来的路径仍然返回 `LNV_ERR_PRECONDITION`，且被拒绝的保存**不改变这一层的任何状态**（不会重新锁住该层；想重新开始，由用户删除那个文件）；
   - **`version == 1` 但 `schema_version > app_schema_version`**：照常加载全部合法键值，内存与写盘时**原样保留未知键**，且保存时写出 `max(loaded_schema_version, app_schema_version)`，**绝不降低版本号**；缺少 `schema_version` 按 `1` 处理（后续 PR 落地完整单键容错，详见定案 E）；
   - **`version == 1` 且 `schema_version < app_schema_version`**：调用可选 `migrate` 回调升级内存数据；迁移期间禁止 `save_file`（返回 `LNV_ERR_PRECONDITION`）；迁移失败时置目标层只读（报告 `read_only = true`）并保留旧 `schema_version`，加载引起的监听器通知在迁移之后触发（即使迁移失败仍通知已加载的键）；
   - **真正损坏的文件**（`version == 0`、非正整数、JSON 语法错、重复键、非法 UTF-8/NaN/Inf、根结构不对或整体超硬上限；前导 UTF-8 BOM 自动跳过）：`load_file` 清空目标层内存回退默认值且**不设置整层替换标记**（若用户随后修好磁盘文件，下次 `save_file` 按 B2 合并），**保留损坏磁盘文件**（非符号链接路径尝试重命名至同目录 `<real_path>.corrupt.<epoch_sec>`（已有同名的就加 `.2`、`.3`，从不覆盖），无写权限则保持原文件不动绝不截断），填写 `report.corrupt = true` / `backup_path` 并返回 `LNV_ERR_INVALID_DATA`；文件不存在返回 `LNV_OK` 且 `report.file_missing = true`。`load_json` 失败时不修改内存层、不改变绑定路径、不设置整层替换标记。
   - **单键容错（定案 E，完整行为随下一 PR 落地）**：值类型不支持、单值超上限或键名过长时只跳过该键，保留原 JSON 并在 `report.skipped_keys` 计数；本版先在 `LnvSettingsLoadReport` 尾部预留 `skipped_keys` 字段。
3. **数值类型往返保证**：
   - 序列化 `LNV_SETTING_DOUBLE` 时**必须保留小数点**（例如 `4.0` 写出为 `4.0` 而非 `4`），确保重新读取时仍识别为 `LNV_SETTING_DOUBLE`；
   - 同时允许 `lnv_settings_get_f64` 透明读取 `LNV_SETTING_INT64` 类型的键（手写 JSON 中的 `"zoom": 2` 也能被 `get_f64` 正常读作 `2.0`，不报类型错）。
4. **多开实例增量合并与已知竞争窗口（定案 B2，代替原定案 B）**：
   - 不变式：**没有成功的 `clear_layer` 或 `load_json`，磁盘上的键只会因为 `unset` 而消失。**
   - 每个层内部追踪自上次加载/保存以来**本实例实际修改过的键集合（dirty set，含新增/改值与显式 `unset` 墓碑）**，以及**最近一次 `load_file` 传入的原始路径字符串（无论加载结果如何）**，即绑定路径（从来没有加载过时，由第一次成功的 `save_file` 决定）；
   - `lnv_settings_save_file` **永远先重读目标文件**，在其内容上修改后再写回；磁盘上有、内存里没有的键一律保留，除非应用显式 `unset` 过它：
     - 保存路径与绑定路径按**调用方传入字符串精确相等**比较。相同时仅叠加本实例 dirty set（含墓碑），成功后清空 dirty set；目标文件不存在时写出本层全部键；
     - 不同时算**导出**：将本层全部存活键叠加到目标文件，并应用墓碑；dirty set、整层替换标记与绑定路径都不变，之后存回绑定路径仍然完整；真实路径解析仅用于定案 A 与原子替换；
     - `clear_layer` 或 `load_json` **成功**后执行整层替换（仍拒绝高版本文件），直到成功存到绑定路径才清除标记；失败的 `load_json` 不设置该标记且内存层不变；两者都不改变绑定路径；
     - `load_file` 失败（读错误、内存不足）时：若路径与原绑定路径相同则保留内存层不变（热重载不闪回默认值）；不同则清空内存层以避免跨项目泄漏；加载到损坏文件时清空内存层且**不设置整层替换标记**；
   - 若磁盘文件在保存时已损坏（定案 C），**先写好临时文件并刷盘，再将坏文件备份为 `.corrupt.*`，最后原子替换**；临时文件写入或备份失败则返回错误、丢弃临时文件且不覆盖或删除原文件。读错误和内存不足原样返回；
   - 序列化结果超过 `LNV_SETTINGS_MAX_JSON_BYTES`（1 MiB）时，`save_json` 与 `save_file` 均返回 `LNV_ERR_LIMIT_EXCEEDED`，不动磁盘文件、保留 dirty 集；
   - **文档化的残留竞争窗口**：1.0 不跨平台加进程级文件锁，若两个实例在同一毫秒并发执行“重读 → 写临时文件 → 替换”，仍存在极窄的 TOCTOU 窗口（后替换者胜出），文件本身始终保持原子完整不损坏。
5. **符号链接解析、安全限制与权限保留（dotfiles 友好，定案 A）**：
   - 只看路径最后一段是否为符号链接：
     - 经链接到达的文件存在但不是合法的设置文件：不改名、不备份、不覆盖；加载返回 `LNV_ERR_INVALID_DATA`（`corrupt = true`、`read_only = true`、`backup_path` 为空），保存返回 `LNV_ERR_PRECONDITION`（`clear_layer` 之后亦然）；
     - `WORKSPACE` 层经链接到达且目标不存在（悬空链接）：加载按文件不存在处理（`LNV_OK`、`file_missing = true`），保存返回 `LNV_ERR_PRECONDITION`（避免不可信项目决定新建文件位置）；
     - `USER` 层的悬空链接照旧允许新建（支持 dotfiles 管理器）；
     - 目标是合法设置文件：照旧替换真实文件，符号链接保持不变。
   - `lnv_settings_save_file` 落盘前先解析目标路径的符号链接链（POSIX `realpath`/逐跳 `readlink` 上限 32 跳、环检测返回 `LNV_ERR_IO`；Windows 解析重解析点至最终目标路径），在**真实目标文件所在目录**创建临时文件（`<real_path>.tmp.<pid>.<counter>`，冲突自动递增重试）；
   - POSIX 上读取原目标文件的 `st_mode` 权限位（若已存在），写入临时文件后 `fchmod` 保留原权限、`fsync` 文件与父目录，最后 `rename()` 替换**真实目标文件**（Windows 使用 `FlushFileBuffers` + `MoveFileExW(MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)`，遇到共享冲突/拒绝访问短暂重试），保证符号链接本身永不被替换成普通文件！
6. **不可信输入上限与 Fuzz**：
   - 复用 `core_json_internal.{h,c}`；硬上限 `1 MiB` / 深度 `8` / `2048` 键 / 键 `128B` / 字符串 `16 KiB` / 数组 `256` 项；新增 `tests/fuzz/fuzz_settings_json.c` 纳入 `ci.yml` 与 G-07。

### 7.2 公共 C API（`include/lunivect/core/settings.h`，归属 `Lunivect::Core`，`@stability experimental`）

```c
typedef struct LnvSettings LnvSettings;

typedef uint32_t LnvSettingsLayer;
#define LNV_SETTINGS_LAYER_DEFAULT   0u
#define LNV_SETTINGS_LAYER_USER      1u
#define LNV_SETTINGS_LAYER_WORKSPACE 2u

typedef uint32_t LnvSettingType;
#define LNV_SETTING_NONE         0u
#define LNV_SETTING_BOOL         1u
#define LNV_SETTING_INT64        2u
#define LNV_SETTING_DOUBLE       3u
#define LNV_SETTING_STRING       4u
#define LNV_SETTING_STRING_ARRAY 5u

#define LNV_SETTINGS_MAX_JSON_BYTES   (1024u * 1024u)
#define LNV_SETTINGS_MAX_KEYS         2048u
#define LNV_SETTINGS_MAX_KEY_BYTES    128u
#define LNV_SETTINGS_MAX_STRING_BYTES (16u * 1024u)
#define LNV_SETTINGS_MAX_ARRAY_ITEMS  256u
#define LNV_SETTINGS_MAX_LISTENERS    64u

typedef uint64_t LnvSettingsListenerId;

typedef struct LnvSettingsLoadReport {
    uint32_t size;                    /* = sizeof(LnvSettingsLoadReport) */
    uint32_t loaded_format_version;
    uint32_t loaded_schema_version;
    bool file_missing;                /* true when target path did not exist (normal first run) */
    bool newer_version;               /* true when format version > 1 (file untouched, layer read-only) */
    bool read_only;                   /* true when layer cannot be saved until explicitly cleared */
    bool corrupt;                     /* true when syntax/limits/duplicate-key check failed */
    bool fell_back_to_defaults;       /* true when layer was cleared in memory */
    char backup_path[512];            /* preserved .corrupt.* path when corrupt == true and writable */
    char diagnostic[256];             /* short UTF-8 error summary */
    uint32_t skipped_keys;            /* reserved for Decision E single-key tolerance */
} LnvSettingsLoadReport;

typedef LnvResult (*LnvSettingsMigrateFn)(uint32_t from_schema_version, LnvSettingsLayer layer,
                                          LnvSettings *settings, void *user);
typedef void (*LnvSettingsListenerFn)(LnvSettings *settings, const char *key,
                                      LnvSettingsLayer effective_layer, void *user);

typedef struct LnvSettingsDesc {
    uint32_t size;                    /* = sizeof(LnvSettingsDesc) */
    uint32_t schema_version;          /* application schema version (>= 1; default 1) */
    LnvSettingsMigrateFn migrate;     /* optional migration callback */
    void *migrate_user;
} LnvSettingsDesc;

LNV_INLINE LnvSettingsDesc lnv_settings_desc_default(void);
LNV_INLINE LnvSettingsLoadReport lnv_settings_load_report_default(void);

LNV_API LnvResult lnv_settings_create(LnvContext *ctx, const LnvSettingsDesc *desc,
                                      LnvSettings **out_settings);
LNV_API void      lnv_settings_destroy(LnvSettings *settings);

/* Typed writes (records key in layer's dirty set for multi-instance merge; rejects NaN/Inf). */
LNV_API LnvResult lnv_settings_set_bool(LnvSettings *s, LnvSettingsLayer layer, const char *key, bool v);
LNV_API LnvResult lnv_settings_set_i64(LnvSettings *s, LnvSettingsLayer layer, const char *key, int64_t v);
LNV_API LnvResult lnv_settings_set_f64(LnvSettings *s, LnvSettingsLayer layer, const char *key, double v);
LNV_API LnvResult lnv_settings_set_string(LnvSettings *s, LnvSettingsLayer layer, const char *key, const char *utf8);
LNV_API LnvResult lnv_settings_set_string_array(LnvSettings *s, LnvSettingsLayer layer, const char *key,
                                                const char *const *items, uint32_t count);
/** Remove `key` from `layer` (recording unset tombstone for merge; revealing lower layer). */
LNV_API LnvResult lnv_settings_unset(LnvSettings *s, LnvSettingsLayer layer, const char *key);
/** Clear all keys and read-only lock on `layer`. */
LNV_API LnvResult lnv_settings_clear_layer(LnvSettings *s, LnvSettingsLayer layer);

/* Effective reads (WORKSPACE -> USER -> DEFAULT; `get_f64` also accepts INT64 values). */
LNV_API LnvSettingType lnv_settings_get_type(const LnvSettings *s, const char *key,
                                             LnvSettingsLayer *out_origin);
LNV_API LnvResult lnv_settings_get_bool(const LnvSettings *s, const char *key, bool *out_v);
LNV_API LnvResult lnv_settings_get_i64(const LnvSettings *s, const char *key, int64_t *out_v);
LNV_API LnvResult lnv_settings_get_f64(const LnvSettings *s, const char *key, double *out_v);
LNV_API LnvResult lnv_settings_get_string(const LnvSettings *s, const char *key,
                                          char *out_buf, size_t cap, size_t *out_len);
LNV_API LnvResult lnv_settings_get_string_array_count(const LnvSettings *s, const char *key, uint32_t *out_count);
LNV_API LnvResult lnv_settings_get_string_array_item(const LnvSettings *s, const char *key, uint32_t index,
                                                     char *out_buf, size_t cap, size_t *out_len);

/* JSON memory & atomic symlink-preserving merged file persistence (USER or WORKSPACE only). */
LNV_API LnvResult lnv_settings_load_json(LnvSettings *s, LnvSettingsLayer layer,
                                         const char *json, size_t len, LnvSettingsLoadReport *out_report);
LNV_API LnvResult lnv_settings_save_json(const LnvSettings *s, LnvSettingsLayer layer, LnvStrBuf *out_json);
LNV_API LnvResult lnv_settings_load_file(LnvSettings *s, LnvSettingsLayer layer,
                                         const char *path_utf8, LnvSettingsLoadReport *out_report);
/**
 * Re-read current on-disk file, merge this instance's dirty keys, resolve symlinks, preserve
 * permissions, write temp file + flush + atomic replace. Returns LNV_ERR_PRECONDITION if layer is
 * read-only due to a newer on-disk format version.
 */
LNV_API LnvResult lnv_settings_save_file(LnvSettings *s, LnvSettingsLayer layer,
                                         const char *path_utf8);

/* Change subscription (`key_prefix == NULL` receives all effective changes). */
LNV_API LnvResult lnv_settings_add_listener(LnvSettings *s, const char *key_prefix,
                                            LnvSettingsListenerFn fn, void *user,
                                            LnvSettingsListenerId *out_id);
LNV_API void      lnv_settings_remove_listener(LnvSettings *s, LnvSettingsListenerId id);
```

---

## 8. 文档标签增强（`TabView` & `DockSpace`：未保存标记、固定与 MRU `Ctrl+Tab`）

### 8.1 未保存标记（Dirty Indicator）

- **`TabView`（`metadata/widgets/TabView.json`）**：在页面子节点上新增附加属性 `dirty`（`LNV_PROP_TAB_VIEW_DIRTY`，`Bool`，默认 `false`，`affects: ["render", "semantics"]`）；
- **`DockSpace`（`include/lunivect/ui_pro.h`）**：`LnvDockPanelDesc`（`@stability experimental`，首字段 `size`）末尾追加 `bool pinned; bool dirty;`（默认 `false`，`LNV_DESC_HAS` 读取），并新增 `lnv_dock_space_set_panel_dirty` / `is_panel_dirty`；
- **视觉与无障碍**：未保存标签在关闭位渲染圆点（悬停切关闭 `×`），不可关闭或固定标签在标题旁显示圆点；内置文案表（`RFC-0023` §8.3）追加 `LNV_UI_STR_TAB_MODIFIED`（`"modified"`）与 `LNV_UI_STR_TAB_PINNED`（`"pinned"`），无障碍语义自动拼入标签 `description`。

### 8.2 固定标签（Pinned Tabs）

- **`TabView`**：页面子节点新增附加属性 `pinned`（`LNV_PROP_TAB_VIEW_PINNED`，`Bool`，默认 `false`）；
- **`DockSpace`**：新增 `lnv_dock_space_set_panel_pinned` / `is_panel_pinned`；
- **语义**：已固定标签按稳定顺序聚集在标签栏起始端（LTR 左、RTL 右），显示图钉矢量图标，抑制关闭按钮、中键关闭与 `Ctrl+W`/`Delete` 关闭；`DockSpace` 布局 JSON `version: 1` 的 `TABS` 对象可选保存 `"pinned": ["panel_a", ...]`（向后兼容旧布局）。

### 8.3 MRU `Ctrl+Tab` / `Ctrl+Shift+Tab` 切换（依 OQ-4 方案 A 定案）

- 新增枚举属性 `tabSwitchMode`（`LINEAR = 0` / `MRU = 1`）：`TabView` 默认 `LINEAR`（零破坏既有单测），`DockSpace` 默认 `MRU`（可设回 `LINEAR`）；
- 严格使用物理 `LNV_MOD_CTRL`（不使用 `LNV_MOD_PRIMARY`，避免与 macOS `Cmd+Tab` 冲突）：按住 `Ctrl` 按 `Tab`/`Shift+Tab` 冻结 `mru[]` 快照、步进预览并展示轻量 MRU 切换弹层，松开 `Ctrl` 提交并提升目标至 `mru[0]`，`Escape` 或失焦取消并恢复原活动页。

### 8.4 实现前补的细节（2026-12-28）

**次序**
1. 页的下标就是子节点的次序，固定不固定都不变。`selectedIndex` 和所有事件里的下标都是它。标签条先画固定的，再画其余的，两组各按下标排。方向键、`Home`、`End`、线性的 `Ctrl+Tab` 和读屏软件，走的都是看到的次序。
2. 换位置（`RFC-0040` §5.3）只能在自己那一组里，过不了分界线。给应用的下标仍是页的下标；“放在这一组最后”就是放在这组下标最大的那一页后面。应用照做以后，看到的次序和松手时画的一样。

**样子**
3. 固定的标签把关闭钮换成图钉，图钉只是标记，不能点。标签放不下时，它们跟着标签条一起滚动，不钉在头上。
4. 没有保存的标签，关闭位画圆点；鼠标在标签上、标签有键盘焦点或关闭钮按着时换成 `×`。触摸屏没有悬停，点圆点就是点关闭钮。不能关闭的和固定的标签，圆点在标题后面，占的宽度要排版，所以 `dirty` 也影响排版。
5. 图钉和圆点在高对比度下仍看得见，颜色取自主题。

**关不掉**
6. 固定的标签：没有关闭钮，中键、`Ctrl+W`、`Delete`、读屏软件的关闭动作都不请求关闭，也不把按键吃掉。应用自己调用 `lnv_dock_space_remove_panel`、销毁页，照常。

**按最近使用切换**
7. 记的是页，不是下标。正看着的页变了就提到最前；没有看过的页排在后面，按看到的次序。禁用的页跳过。`TabView` 是 `LINEAR` 时不分配这份列表；运行时改成 `MRU`，从正看着的页开始。
8. 按住 `Ctrl` 期间只移动列表里的高亮，**不换页**，所以不会一路发 `onTabChange`。松开才换一次。第一次按下选的是上一页。
9. 弹层在按住 150 毫秒以后才出现，快速点一下 `Ctrl+Tab` 不闪。最多同时显示 12 行，多了滚动；每行有图标、标题、图钉、圆点。点一行就换到那一页。只有一页能换时什么也不出现，按键照旧往上传。
10. 弹层不拿焦点。一个 `LnvUi` 同时只有一次切换，按键先给它：`Ctrl` 松开就提交；来了一个不带 `Ctrl` 的按键，说明松开的事件丢了，也提交；`Escape`、窗口失去焦点、控件被隐藏或销毁就取消。列表里的页中途没了，从列表里拿掉，高亮落在下一行。
11. 高亮变了，读屏软件念出标题和“第几个，共几个”；后面这句是内置文字 `LNV_UI_STR_TAB_POSITION`（`"{0} of {1}"`），应用可以翻译。
12. `DockSpace` 的列表是全部面板，包括在别的窗口里的；提交就是 `lnv_dock_space_activate_panel`。它以前是线性的，现在默认 `MRU`，写进 `CHANGELOG.md`。
13. 两个控件用同一份代码。

**保存**
14. 布局 JSON 里每组的 `"pinned"` 只认这一组 `panels` 里有的编号；认不得的、重复的，处理办法和 `panels` 一样。`dirty` 不保存。组里的 `panels` 仍按下标的次序存。

### 8.5 用公共接口写工作台时发现缺的（2026-12-28 补）

写 Gallery 的 “Workbench” 页时记下来的。

1. **标题能改**：文件另存以后标签要换名字，现在只能删掉再加。
   ```c
   LNV_API LnvResult lnv_dock_space_set_panel_title(LnvUi *ui, LnvNode dock, const char *panel_id, const char *title_utf8);
   LNV_API LnvResult lnv_dock_space_panel_title(const LnvUi *ui, LnvNode dock, const char *panel_id,
                                                char *out_buf, size_t buf_cap, size_t *out_len);
   ```
   `NULL` 或空串显示 `panel_id`，查询时得到的也是空串，长度 0。上限和 `LnvDockPanelDesc::title_utf8` 一样。复制的办法和 `lnv_dock_space_active_panel` 一样。改了要重新排版，浮动窗口的标题跟着换（`LnvUiHostServices` 末尾加 `set_floating_window_title`，可以是 `NULL`），告诉读屏软件。标题不进布局 JSON。
2. **图标**：`LnvDockPanelDesc` 末尾加 `const char *icon_name`（默认 `NULL`），另有 `lnv_dock_space_set_panel_icon(ui, dock, panel_id, icon_name)`。画在标题前面，和 `TabView.iconName` 一样；`Ctrl+Tab` 的列表里也有。名字的上限是 `LNV_UI_MAX_ICON_NAME_BYTES`，没有注册的名字什么也不画，位置照留。标签窄到放不下图标加 24 DIP 的字时不画图标。
3. **默认值**：`lnv_menu_model_item_default()`、`lnv_tool_bar_item_desc_default()`、`lnv_status_section_desc_default()`，都是头文件里的 `LNV_INLINE`。最后一个的 `visible` 是 `true`：清零以后忘了写它，整段状态栏就看不见。
4. **不改的**：`onTabCloseRequested` 和 `onPanelClose` 名字不对称，两个都已经在用，留着，指南里写明两者是一回事。

---

## 9. 错误码、硬上限与安全边界汇总

| 组件 | 核心硬上限 | 不可信输入 / Fuzz 目标 | 原子性与失败保证 |
|---|---|---|---|
| 命令系统与图标表 | 4,096 命令、64 监听、1,024 自定义图标、位图 ≤ 256×256、路径 ≤ 1,024 指令 / 4,096 点 | — | 校验失败不修改表；监听器重入安全；位图支持设备丢失自动重建 |
| `LnvMenuModel` / `MenuBar` | 32 顶层、深度 8、总项 512、标签 ≤ 256B | — | `set_items` 全量校验拷贝后提交；`destroy` 自动解绑；按 `previous_focus` 解析 |
| `ToolBar` / `StatusBar` | ToolBar ≤ 128 项；StatusBar ≤ 32 分区、文本 ≤ 512B | — | `set_items`/`set_sections` 失败不接管 `custom_node`；播报默认关闭 |
| `LnvKeymap` | JSON ≤ 256 KiB、深度 8、2,048 绑定、每命令 ≤ 4 键位、键串 ≤ 64B | **`fuzz_keymap_json`** | 失败保持原用户键位；未注册命令保留不丢；IME/AltGr 保护；第二段消费同步抑制 `TEXT_INPUT` |
| `CommandPalette` | 16 提供方、查询 ≤ 256B、结果 ≤ 200 项、高亮 ≤ 32 段、文本 ≤ 512B | — | `LnvPaletteQuery *` 原子引用计数令牌零悬空；按 `previous_focus` 解析 |
| `LnvUndoStack` | 默认 64 MiB / 4,096 项、分组嵌套 ≤ 16、标签 ≤ 256B | — | 失败 `cmd_user` 归调用方；分组部分失败逆向恢复，恢复失败清空标脏；按整组淘汰 |
| `LnvSettings` | JSON ≤ 1 MiB、深度 8、2,048 键、键 ≤ 128B、串 ≤ 16 KiB、数组 ≤ 256 项 | **`fuzz_settings_json`** | 高版本只读不动文件；损坏文件保留备份并回退；多开增量合并；解析符号链接与保留权限 |
| 文档标签 | `LNV_DOCK_MAX_PANELS = 256u`、`LNV_DOCK_MAX_JSON_BYTES = 256 KiB` | 扩展 **`fuzz_dock_layout`** 覆盖 `"pinned"` | 固定标签拒关闭；`Esc` 取消 MRU 恢复原页 |

新增语义角色汇总（`include/lunivect/ui.h`）：
- `LNV_ROLE_MENU_BAR = 38u`
- `LNV_ROLE_TOOL_BAR = 39u`
- `LNV_ROLE_STATUS_BAR = 40u`

---

## 10. 测试与验证计划

1. **单元测试（全平台 + ASan/UBSan/LSan，零泄漏）**：
   - **命令、图标与监听**：`LnvCommandDesc` 旧 `size` 兼容、默认两段快捷键、单选组互斥、监听器内重入销毁/退订；**自定义图标注册**（矢量路径与位图注册、同名覆盖内置图标、注销恢复内置、尺寸/路径上限拒绝、设备丢失后位图自动重建、`Icon`/`ToolBar`/`MenuBar` 共用）；
   - **菜单模型与 `MenuBar`**：`previous_focus` 作用域解析与执行（验证编辑器作用域命令在菜单打开期间保持启用）、`&` 助记键与 `&&` 转义、左 `Alt`/`F10`/方向键/RTL/`Esc` 归还焦点、**波兰与德语键盘布局 AltGr 回归**（单独 AltGr 不激活菜单，AltGr+字母产字符时不触发助记键与 `Ctrl+Alt` 快捷键）、Windows/Linux 标准编辑角色优先交 `previous_focus` 文本控件再回退命令、macOS 自动应用菜单归位（`ABOUT`/`SETTINGS`/`QUIT` 迁移 + 自动补 `SERVICES`/`HIDE`）与自定义应用菜单不重复生成、`lnv_menu_model_destroy` 自动解绑；
   - **`ToolBar` / `StatusBar`**：鼠标点击工具栏不夺焦、`Tab` 进入工具栏按 `previous_focus` 解析、4 种显示模式、溢出菜单、roving tabindex、状态栏默认不播报与按分区显式开启 `live_region`、进度条与优先级折叠；
   - **键位系统**：每命令最多 4 键位与 `count == 0` 解绑、未注册命令先加载后注册生效且保存不丢、作用域由内到外优先级与同作用域单段/两段冲突进入等待、**第二段消费后同步丢弃随后的 `TEXT_INPUT`**、波兰/德语 AltGr 抑制、IME 组合抑制、4,096 命令键位索引性能验证、JSON 往返与原子回滚；
   - **`CommandPalette`**：中文显示名下以英文 `name`/`category` 命中且显示名命中排前、按 `previous_focus` 解析与执行、**`LnvPaletteQuery *` 引用计数令牌 TSan 多线程并发测试**（工作线程并发 `retain`/`is_cancelled`/`text`/`release`，主线程连续改查询并在工作线程仍在跑时直接销毁 `CommandPalette` / `LnvUi`，TSan + ASan 零竞争零 UAF 零泄漏）；
   - **`LnvUndoStack`**：失败时 `cmd_user` 归调用方、合并规则、分组内第 N 条 `undo`/`redo`/`abort_group` 失败逆向恢复与“恢复也失败 → 清空标脏”、按整组淘汰、淘汰/截断越过 `clean_index` 后永久变脏、**`TextField`/`TextArea` 本地撤销已空时按 `Ctrl+Z` 仍消费不穿透至 `LnvUndoStack`**；
   - **`LnvSettings`**：三层优先级、`version > 1` 高版本不动磁盘文件且置只读（`save_file` 返回 `LNV_ERR_PRECONDITION`）、高 `schema_version` 保留未知键且不降版本、`double 4.0` 写小数点往返与 `get_f64` 接受整数、损坏文件保留 `.corrupt.*` 并回退默认值、**多开两实例并发交错修改不同键合并保存不互相覆盖**、**符号链接解析替换（不破坏 symlink）与 POSIX 权限位保留**；
   - **文档标签**：脏圆点与无障碍描述、固定排序与禁关闭、`"pinned"` JSON 往返、MRU `Ctrl+Tab` 冻结快照、松开 `Ctrl` 提交与 `Esc` 取消。
2. **Fuzz 目标（接入 `ci.yml` 60 s 冒烟与 G-07）**：`fuzz_keymap_json`、`fuzz_settings_json`、扩充 `fuzz_dock_layout`。
3. **四后端 Golden（D3D11 / D3D12 / Vulkan / Metal，含 Dark/Light × 100%/150% × RTL）**：`ui_workbench_chrome`、`ui_command_palette`、`ui_doc_tabs`（Metal 参考图在对应 PR 取自 macOS CI 制品）。
4. **Windows UIA 客户端测试**：`MenuBar` / `ToolBar` / `StatusBar`（含分区 `live_region` 默认关闭与显式开启）与脏/固定标签无障碍描述。

---

## 11. 实现拆分（每个 PR 一块，顺序清晰、可独立验收）

| PR 序号 | 建议任务 ID | 范围 | 依赖 | 交付与验收 |
|---|---|---|---|---|
| PR 1 | `T5-WB-01` | 命令扩展（`LnvCommandDesc` 尾字段含 `shortcut_second`、勾选/单选/标签/图标、枚举与监听）+ **应用图标注册（`lnv_ui_icon_register` 矢量/位图）** + `LnvKeymap`（每命令多键位、作用域重叠、键位索引、两段连按、`TEXT_INPUT`/AltGr/IME 抑制、`fuzz_keymap_json`） | `RFC-0028` Accepted | 单测 + 波兰/德语 AltGr 回归 + `fuzz_keymap_json` + ABI 增量门禁通过 |
| PR 2 | `T5-WB-02` | `LnvMenuModel` + 窗口内 `MenuBar`（`previous_focus` 解析、AltGr、标准编辑角色优先文本框、RTL、UIA）+ `LnvApp` 绑定与 macOS `NSMenu` 自动归位桥接（含 `RFC-0026` §7 四新角色） | `T5-WB-01`、`T5-PLAT-01`（`NSMenu`） | 单测 + `host` & macOS CI 真 `NSMenu` 测试 + UIA 测试 + 四后端 Golden |
| PR 3 | `T5-WB-03` | `ToolBar`（不夺焦 / `previous_focus`、4 模式、溢出菜单、自定义图标）+ `StatusBar`（分区、进度、默认不播报与按分区 `live_region`） | `T5-WB-01` | 单测 + UIA 测试 + 四后端 Golden（`ui_workbench_chrome`） |
| PR 4 | `T5-WB-04` | `CommandPalette`（`label`/`name`/`category` 模糊匹配、`previous_focus`、`LnvPaletteQuery *` 引用计数取消令牌与 TSan 并发销毁回归） | `T5-WB-01` | 单测 + TSan 并发测试 + 四后端 Golden（`ui_command_palette`） |
| PR 5 | `T5-WB-05` | `LnvUndoStack`（Core，分组失败恢复、按整组淘汰、与 `TextField`/`TextArea` 本地撤销不穿透边界）+ `LnvSettings`（Core，三层、高版本只读、多开合并、符号链接与权限保留、`fuzz_settings_json`） | `RFC-0028` Accepted（可与 PR 2–4 并行） | 单测 + 多开合并/symlink/高版本/双撤销回归 + `fuzz_settings_json` |
| PR 6 | `T5-WB-06` | 文档标签增强（`TabView` & `DockSpace` 脏圆点、固定与 `"pinned"` JSON、MRU `Ctrl+Tab` 与弹层）+ Gallery Workbench 集成演示页 | `T5-UI-07`、`T5-WB-02`–`05` | 单测 + `fuzz_dock_layout` 语料 + 四后端 Golden（`ui_doc_tabs`） |

---

## 12. 开放问题定案（Claude，2026-12-20，PR #321）

- **OQ-1（已定案：方案 A）**：`LnvUndoStack`（`include/lunivect/core/undo.h`）与 `LnvSettings`（`include/lunivect/core/settings.h`）归属 `Lunivect::Core`，其余工作台设施归属 `Lunivect::UI`（`ui.h` 尾扩展 + `ui_workbench.h`），`lnv_app_set_menu_model` 归属 `Lunivect::App`（`app.h`）；零新增模块依赖边。
- **OQ-2（已定案：方案 A，库不往用户界面树插节点）**：Windows/Linux 下调用 `lnv_app_set_menu_model` 仅绑定应用布局树中已有的 `MenuBar` 节点；布局树中无 `MenuBar` 时不自动注入节点、不显示窗口内菜单，并按窗口记一次警告；macOS 上自动转成 `lnv_platform_set_app_menu` 并默认按 `autoHideOnNativeAppMenu = true` 隐藏窗口内 `MenuBar`。
- **OQ-3（已定案：方案 A，取消机制升级为引用计数令牌）**：`lnv_command_palette_submit_results` 保持 `@thread owner-thread`（`LnvUi` 零隐藏锁），异步取消采用引用计数不透明令牌 `LnvPaletteQuery *`（`retain`/`release`/`is_cancelled`/`text` 均为 `@thread any-thread`，公共 API 不暴露 `LnvAtomicU64` 或裸 `epoch`）。
- **OQ-4（已定案：方案 A）**：新增 `tabSwitchMode`（`LINEAR = 0` / `MRU = 1`）：`TabView` 默认 `LINEAR`，`DockSpace` 默认 `MRU` 并配轻量 MRU 切换弹层（松开 `Ctrl` 提交、`Esc` 取消恢复原页）。
