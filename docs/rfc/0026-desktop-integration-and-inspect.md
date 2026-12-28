# RFC-0026：桌面平台集成补齐与运行时检查器（`Lunivect::Inspect`）公共 API

- **状态**：Accepted（2026-12-19，PR #308；OQ-1 = B 负责人裁定，OQ-2/3/4 = A GPT/Codex 审定，见 `DECISIONS.md`；本 PR 不修改公共头文件，实现由 `T5-PLAT-01` 与 `T5-DEV-01` 落地）
- **作者**：Neon
- **审查者**：GPT/Codex（代理首席架构师） / Claude
- **日期**：2026-12-19
- **关联任务**：`T5-RFC-02` → `T5-PLAT-01`、`T5-DEV-01`（`docs/tasks/phase5-7-taskbook.md` §2 第 9 项、§4.1、§8 `17-gaps.md` #5/#6/#7/#8/#12/#14/#16/#17）
- **上游规范**：`RFC-0002`（Platform）、`RFC-0003`（App）、`RFC-0011`（UI/Theme）、`RFC-0015`（i18n 与本地化边界）、`RFC-0017`（Win32 UIA）、`RFC-0021`（C ABI 与结构体演进）、`RFC-0023` §2.7.1（多视口、跨视口 IME 与进程内停靠拖放边界）、`docs/architecture/04-modules.md`、`docs/architecture/07-memory-and-lifetime.md`、`docs/architecture/08-threading.md`、`docs/architecture/10-platform.md`、`docs/security/01-threat-model.md`（T12、T13）、`docs/ai/01-ai-native.md`

---

## 1. 动机、范围、模块边界与 ABI 兼容性

### 1.1 目标

补齐 Lunivect 1.0 面向专业桌面应用（IDE / 逆向工具 / 编辑器 / 多面板工作台）的两块基础设施公共 API：

1. **桌面平台集成补齐（`T5-PLAT-01`）**：
   - 多窗口管理元数据（位置读写、最小/最大尺寸约束、窗口图标、置顶、父子/模态/工具窗所有权）、**多显示器混合 DPI 坐标契约**与**跨窗口 IME 协调**；
   - 多格式 MIME 剪贴板（任意 MIME 字节读写、格式查询与列表、BMP 图片便捷封装、宿主后端扩展与不可信输入上限）；
   - 对外 OS 级拖放（文件、文本与自定义 MIME 载荷，明确跨同步/异步原生拖拽循环的 **MIME 载荷与释放线程生命周期**，并与 `RFC-0023` §2.7.1 `DockSpace` 进程内拖放严格划界）；
   - 可选系统托盘（封装已入库 SDL3 `SDL_CreateTray` 与声明式原子更新菜单）；
   - 系统偏好自动跟随（高对比度、强调色、减少动画）、系统 BCP-47 Locale 与默认文字方向（LTR/RTL，严格对齐 `text.h` 常量值与脚本子标签优先）及 `LnvApp` 联动；
   - **macOS 原生全局菜单栏（`NSMenu`，依负责人 2026-12-19 OQ-1 方案 B 定案纳入 1.0 `T5-PLAT-01`）**：声明式应用菜单树、增量状态更新、菜单跟踪期安全延迟、基于 `menu_epoch` 的异步排队动作与单次命令分派、无窗口默认行为与非 macOS 能力降级（§7）。
2. **运行时 UI 检查器与调试叠加层（`T5-DEV-01`，`Lunivect::Inspect`）**：
   - 可在编译期完全裁剪（`LNV_ENABLE_INSPECT`）的独立诊断模块 `Lunivect::Inspect`，支持布局盒模型/裁剪/脏区/焦点链/语义高亮叠加层、帧性能与渲染/内存 HUD、只读控件树 JSON 快照导出与自动布局/无障碍 lint，并严格落实密码字段脱敏与 `docs/security/01-threat-model.md` T12 安全边界。

### 1.2 明确非目标（留 1.x 或其他 RFC）

- **系统原生通知**（Windows Toast / macOS `UNUserNotificationCenter` / Linux `org.freedesktop.Notifications`）：强耦合应用打包身份与权限，按 `17-gaps.md` #7 留 1.x；
- **多窗口独立渲染线程**（`KI-026`）：保持 1.0 单平台/应用线程渲染不变量，留 1.x；
- **IME 重新转换（Reconversion）**：依赖各 OS 私有输入法协议，按 `17-gaps.md` #13 留 1.x；
- **移动端平台能力**（安全区、软键盘高度/输入类型提示、触觉、屏幕方向、移动无障碍）：归 `T7-RFC-01`（`RFC-0025`）；
- **完整 `.ftl`/`.po` 翻译引擎与本地化日期/数字格式化**：沿用 `RFC-0015` OQ-4 与 `17-gaps.md` #14/#15 留 1.x；
- **统一脚手架 CLI（`lunivect new/doctor/inspect`）与本地 IPC 服务**：留 1.x（`17-gaps.md` #17，OQ-4 原则同意方案 A）。

### 1.3 模块边界与依赖（对齐 `tools/checks/modules.json`）

| 模块 / CMake 目标 | `modules.json` 键 | CMake 开关 | 公共头文件 | 严格依赖边 |
|---|---|---|---|---|
| `Lunivect::Platform` | `platform` | 始终启用 | `include/lunivect/platform.h` | `core`（**不新增** `image` 或 `text` 依赖边） |
| `Lunivect::App` | `app` | 始终启用 | `include/lunivect/app.h` | `platform`, `ui`；可选 `layout` |
| `Lunivect::Inspect` | `inspect`（已在 `modules.json` 登记） | `LNV_ENABLE_INSPECT`（Debug 默认 `ON`，**Release 默认 `OFF`**） | `include/lunivect/inspect.h`（新增） | `ui`（传递 `render2d`/`text`/`animation`/`gpu`/`core`；**绝不依赖 `app` 或 `platform`**） |

- **无新增第三方运行时依赖**：窗口元数据、多格式剪贴板、托盘与 Locale 直接复用已入库 SDL3（`third_party/SDL3` 3.4.22，已开启 `SDL_TRAY`）；对外拖放与系统偏好（高对比度/强调色/减少动画）使用各桌面 OS 既有系统库（Win32 `ole32`/`dwmapi`/`user32`、macOS `AppKit`、Linux X11/Wayland/D-Bus 动态解析），不引入新第三方库。
- **稳定性分级**：本 RFC 新增的全部函数、类型、枚举值、结构体尾部字段与 `include/lunivect/inspect.h` 在 Phase 5 初始一律标注 `@stability experimental`，于 Phase R `TR-ADR-01`（`ADR-0023`）评审晋升 `stable`。

### 1.4 `RFC-0021` ABI 兼容约束（零破坏）

1. **禁止修改无 `size` 稳定结构体或既有稳定函数/事件语义**：
   - 既有 `LnvPlatformCaps`（`platform.h:93`）与 `LnvDisplayInfo`（`platform.h:335`）均为 `@stability stable` 且**不含 `uint32_t size` 字段**；本 RFC **严禁修改两者布局**，改为新增带 `uint32_t size` 首字段的 `LnvPlatformCapsEx` 与 `LnvDisplayInfoEx` 及对应 `*_ex` 查询函数。
   - 既有 `LNV_EVENT_WINDOW_MOVED`（`include/lunivect/core/event.h:31`、`src/platform/backend_sdl3.c:257-258`）保持 **DIP 坐标语义完全不变**，绝不改为虚拟桌面坐标。
   - 既有 `void lnv_platform_destroy(LnvPlatform *platform)`（`platform.h:117`）签名与返回类型保持 `void` 不变。
2. **仅对带 `size` 结构体尾部追加并保持 `*_SIZE_1_0` 冻结**：
   - `LnvPlatformWindowDesc`、`LnvWindowDesc`、`LnvAppDesc`、`LnvPlatformHostServices` 均以 `uint32_t size` 开头；实现必须通过 `LNV_DESC_HAS` 读取新尾字段，缺省时按下列明确默认值回退；`LNV_PLATFORM_HOST_SERVICES_SIZE_1_0`（`platform.h:55`）**保持冻结不变**。
3. **数组元素结构体约定（`RFC-0021` §3 第 ③ 类）**：
   - `LnvPlatformIcon`、`LnvClipboardItem`、`LnvTrayMenuItem`、`LnvAppMenuItem`、`LnvInspectLintIssue` 均作为数组元素传递，按 `RFC-0021` §3 第 ③ 类**不带 `size` 字段**；`experimental` 期间可修订，在 `TR-ADR-01` 转 `stable` 时冻结布局。所有带 `size` 的描述符/查询结构体均配 `LNV_INLINE *_default()` 辅助函数，并在下文显式写明各字段默认值。
4. **`LnvEvent` 联合体尺寸不变与新增字段名**：
   - 既有 `LnvEvent`（`include/lunivect/core/event.h:205`）受 `LnvPointerEventData`（64 位下 56 字节、对齐 8）决定尺寸；本 RFC 在 `LnvEvent::u` 中仅新增三个命名成员：
     - `LnvDragOutEventData drag_out;`（24 字节、对齐 8，对应 `LNV_EVENT_DRAG_OUT_COMPLETE = 0x505u`）；
     - `LnvTrayEventData tray;`（12 字节、对齐 4，对应 `LNV_EVENT_TRAY_ACTIVATED = 0x603u`）；
     - `LnvAppMenuEventData app_menu;`（24 字节、对齐 8，对应 `LNV_EVENT_APP_MENU_ACTIVATED = 0x604u`）。
   - `LNV_EVENT_SYSTEM_PREFS_CHANGED = 0x103u` 与 `LNV_EVENT_LOCALE_CHANGED = 0x104u` 不增加联合体成员。`sizeof(LnvEvent)` 与 `alignof(LnvEvent)` 保持完全不变（由 `test_abi_layout.c` 锁定）。
5. **非 `LnvResult` 查询函数契约**：
   - 所有返回 `bool`、`uint32_t` 或 `uint64_t` 的查询函数（`is_always_on_top`、`has_format`、`window_display_id`、`tray_id`、`app_menu_epoch`、`default_text_direction`、`locale_text_direction`、`inspect_flags`、`inspect_selected_node`）**绝不承诺返回 `LNV_ERR_UNSUPPORTED`**，而是在对应函数注释中明确给出 `NULL`/错线程/不支持时的确定性回退值（与既有 `lnv_platform_window_is_maximized` 对齐）。

---

## 2. 多窗口元数据、多显示器混合 DPI 与跨窗口 IME（`T5-PLAT-01`）

### 2.1 扩展能力查询、描述符尾字段与窗口元数据 API（`include/lunivect/platform.h`、`app.h`）

#### 描述符尾部扩展与精确默认值

1. **`LnvPlatformWindowDesc`（`platform.h:174`，通过 `LNV_DESC_HAS` 读取）尾部新增字段**：
   ```c
   LnvPlatformWindow *parent;  /* 默认 NULL：无父窗；借用，供 MODAL / UTILITY 窗口使用 */
   int32_t min_width;          /* 默认 0：最小客户区宽（DIP，0 = 不限） */
   int32_t min_height;         /* 默认 0：最小客户区高（DIP，0 = 不限） */
   int32_t max_width;          /* 默认 0：最大客户区宽（DIP，0 = 不限） */
   int32_t max_height;         /* 默认 0：最大客户区高（DIP，0 = 不限） */
   ```
   - 同步新增内联默认初始化器 `LNV_INLINE LnvPlatformWindowDesc lnv_platform_window_desc_default(void)`（`size = sizeof(LnvPlatformWindowDesc)`、`title = "Lunivect"`、`width = 800`、`height = 600`、`flags = LNV_PLATFORM_WINDOW_RESIZABLE`、其余字段全零/`NULL`）。
2. **`LnvWindowDesc`（`app.h:204`，通过 `LNV_DESC_HAS` 读取）尾部新增同语义字段**（`lnv_window_desc_default()` 全部置零/`NULL`）：
   ```c
   LnvWindow *parent;          /* 默认 NULL */
   int32_t min_width;          /* 默认 0（DIP） */
   int32_t min_height;         /* 默认 0（DIP） */
   int32_t max_width;          /* 默认 0（DIP） */
   int32_t max_height;         /* 默认 0（DIP） */
   ```
3. **增量窗口标志位（`platform.h`）**：
   ```c
   #define LNV_PLATFORM_WINDOW_ALWAYS_ON_TOP 0x40u  /* 窗口置顶 */
   #define LNV_PLATFORM_WINDOW_MODAL         0x80u  /* 应用模态窗；无 parent 时 create 返回 INVALID_ARGUMENT */
   #define LNV_PLATFORM_WINDOW_UTILITY       0x100u /* 工具/浮动面板提示（供 DockSpace 浮动窗隐藏任务栏按钮） */
   ```

#### 扩展能力与窗口元数据函数（`@stability experimental`）

```c
typedef struct LnvPlatformCapsEx {
    uint32_t size;              /* = sizeof(LnvPlatformCapsEx) */
    bool window_position;       /* get/set_position 与 client<->desktop 坐标转换可用（Wayland 为 false） */
    bool window_icon;           /* set_icon 生效 */
    bool window_always_on_top;  /* set_always_on_top 生效 */
    bool window_parent_modal;   /* parent / modal 所有权可用 */
    bool clipboard_mime;        /* 多格式 MIME 剪贴板可用 */
    bool outgoing_dnd;          /* 对外 OS 级拖放可用 */
    bool tray;                  /* 系统托盘可用 */
    bool app_menu;              /* 原生全局应用菜单栏可用（macOS Cocoa / 宿主回调为 true；Win/Linux 为 false） */
    bool system_prefs;          /* 高对比度 / 强调色 / 减少动画查询可用 */
    bool system_locale;         /* 系统 Locale 查询可用 */
} LnvPlatformCapsEx;

/* 默认值：size = sizeof(LnvPlatformCapsEx)，所有 bool 字段均为 false。 */
LNV_INLINE LnvPlatformCapsEx lnv_platform_caps_ex_default(void);

/**
 * Query extended platform capabilities into `*out_caps` (caller sets `out_caps->size`).
 * @thread platform-thread
 * @ownership Borrows `platform` and writes `*out_caps` (only fields within `out_caps->size`).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL or size < sizeof(uint32_t)), or LNV_ERR_WRONG_THREAD.
 *         On error `*out_caps` is untouched.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_caps_ex(const LnvPlatform *platform, LnvPlatformCapsEx *out_caps);

typedef struct LnvPlatformIcon {
    uint32_t width;             /* 像素宽，1..1024 */
    uint32_t height;            /* 像素高，1..1024 */
    const uint8_t *rgba8;       /* 紧致 RGBA8 straight-alpha，长度 width * height * 4 */
} LnvPlatformIcon;

#define LNV_PLATFORM_MAX_ICON_IMAGES 8u
#define LNV_PLATFORM_MAX_ICON_DIM    1024u
#define LNV_PLATFORM_MAX_ICON_BYTES  (16u * 1024u * 1024u)

/**
 * Query window position in virtual desktop coordinates (§2.2).
 * @thread platform-thread
 * @ownership Borrows `window`; writes optional `*out_x` / `*out_y` (at least one non-NULL).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED (Wayland / host),
 *         or LNV_ERR_IO. On error outputs are untouched.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_window_get_position(const LnvPlatformWindow *window,
                                                   int32_t *out_x, int32_t *out_y);

/**
 * Move window to `(x, y)` in virtual desktop coordinates (§2.2).
 * @thread platform-thread
 * @ownership Borrows `window`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED (Wayland / host), or LNV_ERR_IO.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_window_set_position(LnvPlatformWindow *window, int32_t x, int32_t y);

/**
 * Set minimum client-area size in DIP (`0` clears that axis). Rejects negative values or `min > max`.
 * @thread platform-thread
 * @ownership Borrows `window`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (state unchanged), LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, or LNV_ERR_IO.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_window_set_min_size(LnvPlatformWindow *window,
                                                   int32_t min_w_dip, int32_t min_h_dip);

/**
 * Set maximum client-area size in DIP (`0` clears that axis). Rejects negative values or `max < min`.
 * @thread platform-thread
 * @ownership Borrows `window`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (state unchanged), LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, or LNV_ERR_IO.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_window_set_max_size(LnvPlatformWindow *window,
                                                   int32_t max_w_dip, int32_t max_h_dip);

/**
 * Set multi-resolution window icons (`icons == NULL && count == 0` restores default icon).
 * Validates all images (count <= 8, each 1..1024, overflow-checked total bytes <= 16 MiB) before mutating.
 * @thread platform-thread
 * @ownership Borrows `window` and `icons`; pixels are deep-copied before return.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OVERFLOW,
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, or LNV_ERR_IO
 *         (on LNV_ERR_IO after acquiring the OS clipboard, the clipboard may have been cleared).
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_window_set_icon(LnvPlatformWindow *window,
                                               const LnvPlatformIcon *icons, uint32_t count);

/**
 * Toggle always-on-top state on `window`.
 * @thread platform-thread
 * @ownership Borrows `window`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, or LNV_ERR_IO.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_window_set_always_on_top(LnvPlatformWindow *window, bool on_top);

/**
 * Return whether `window` is currently always-on-top.
 * @thread platform-thread
 * @ownership Borrows `window`.
 * @return true if always-on-top; false on NULL, wrong thread, or unsupported backend.
 * @stability experimental
 */
LNV_API bool      lnv_platform_window_is_always_on_top(const LnvPlatformWindow *window);

/**
 * Set or clear (`parent == NULL`) parent ownership. Rejects self-parenting, cross-platform parents,
 * and ancestor cycles. Clearing `parent` automatically clears modal state first.
 * Destroying a parent window detaches surviving children (clearing their parent & modal state, warning in Debug).
 * @thread platform-thread
 * @ownership Borrows `window` and `parent` (non-owning ownership link).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, or LNV_ERR_IO.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_window_set_parent(LnvPlatformWindow *window,
                                                 LnvPlatformWindow *parent);

/**
 * Enable or disable application-modal behavior relative to `window`'s parent.
 * Enabling modal when `window` has no parent returns LNV_ERR_PRECONDITION.
 * @thread platform-thread
 * @ownership Borrows `window`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_WRONG_THREAD,
 *         LNV_ERR_UNSUPPORTED, or LNV_ERR_IO.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_window_set_modal(LnvPlatformWindow *window, bool modal);

/**
 * Return the current display ID containing `window`'s center (matches LnvDisplayInfoEx::id).
 * @thread platform-thread
 * @ownership Borrows `window`.
 * @return Non-zero display ID, or `0u` on NULL, wrong thread, or unsupported/headless backend.
 * @stability experimental
 */
LNV_API uint32_t  lnv_platform_window_display_id(const LnvPlatformWindow *window);
```

### 2.2 多显示器混合 DPI 坐标契约（保留既有 `WINDOW_MOVED` DIP 语义）

现有 `src/platform/backend_sdl3.c:1084` 在非 macOS 平台上直接将 `SDL_GetDisplayBounds` 的原点 `b.x / scale`、`b.y / scale` 除以各自显示器的 `scale`。在**混合 DPI 多屏**配置下（例如主屏 1920×1080 @ 100% 位于 `[0, 1920)`，副屏 3840×2160 @ 200% 位于 `[1920, 5760)`），把副屏原点 `1920` 除以副屏自身 `scale = 2.0` 会得出 `960`，导致两个显示器逻辑矩形在虚拟桌面上**重叠**。

为在不破坏 `LnvDisplayInfo` 与 `LNV_EVENT_WINDOW_MOVED` 既有 `stable` ABI/语义的前提下彻底消除混合 DPI 漂移，本 RFC 明确定义**三套坐标空间**：

| 坐标空间 | 适用接口 | 单位与语义 |
|---|---|---|
| **1. 窗口局部 DIP** | `window_size`、`min/max_size`、指针事件 `x/y`、IME `caret`、`LnvUiViewportMetrics`、**既有 `LNV_EVENT_WINDOW_MOVED`（`event.h:31`、`backend_sdl3.c:257-258`，保持 DIP 语义不变）** | 相对**该窗口自身**客户区左上角（`WINDOW_MOVED` 维持既有按该窗 `coords_per_dip` 换算的 DIP 坐标），按**该窗口独立 `content_scale`** 换算物理像素。多窗口绝不共享单一全局缩放比。 |
| **2. 物理像素** | `window_pixel_size`、`LnvAppFrame::width/height`、交换链尺寸、`LnvDisplayInfoEx::pixel_w/h` | 该窗口后端缓冲或显示器的实际光栅像素。 |
| **3. 虚拟桌面坐标（Desktop Coords）** | **新增** `window_get/set_position`、`LnvDisplayInfoEx::desktop_x/y/w/h`、`client_to_desktop` / `desktop_to_client` | OS/SDL3 统一虚拟桌面整数坐标空间（Windows/X11 为虚拟桌面像素，macOS 为 Cocoa 全局点，Wayland 为 `UNSUPPORTED`），**保持各显示器拓扑邻接不重叠**；允许负坐标（如副屏位于主屏左侧或上方）。 |

```c
typedef struct LnvDisplayInfoEx {
    uint32_t size;                    /* = sizeof(LnvDisplayInfoEx) */
    uint32_t id;
    char name[64];
    int32_t desktop_x, desktop_y;     /* 虚拟桌面原点（OS 屏幕坐标，可为负，邻接显示器不重叠） */
    int32_t desktop_w, desktop_h;     /* 虚拟桌面宽高（同坐标空间） */
    int32_t usable_x, usable_y;       /* 排除任务栏/Dock 的可用区域原点 */
    int32_t usable_w, usable_h;
    int32_t pixel_w, pixel_h;         /* 物理分辨率像素 */
    float content_scale;              /* 像素 / DIP（1.0, 1.25, 1.5, 2.0 ...） */
    float coord_scale;                /* 虚拟桌面单位 / DIP（Windows/X11 = content_scale；macOS = 1.0） */
    float refresh_rate;               /* Hz；0 = 未知 */
    bool primary;                     /* 是否主显示器 */
} LnvDisplayInfoEx;

/* 默认值：size = sizeof(LnvDisplayInfoEx)，content_scale = 1.0f，coord_scale = 1.0f，其余为 0 / false / ""。 */
LNV_INLINE LnvDisplayInfoEx lnv_display_info_ex_default(void);

/**
 * Query extended display geometry and mixed-DPI scaling metadata.
 * @thread platform-thread
 * @ownership Borrows `platform`; writes `*out_info` within `out_info->size`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL, size too small, or index >= display_count),
 *         LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, or LNV_ERR_IO. On error `*out_info` is untouched.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_display_info_ex(LnvPlatform *platform, uint32_t index,
                                               LnvDisplayInfoEx *out_info);

/**
 * Convert window-local DIP coordinates to integer virtual desktop coordinates.
 * @thread platform-thread
 * @ownership Borrows `window`; writes optional `*out_desktop_x` / `*out_desktop_y` (at least one non-NULL).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL or non-finite local_x_dip/local_y_dip),
 *         LNV_ERR_OVERFLOW (converted coordinate outside [INT32_MIN, INT32_MAX]),
 *         LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED (Wayland / host without position), or LNV_ERR_IO.
 *         On error outputs are untouched.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_window_client_to_desktop(const LnvPlatformWindow *window,
                                                        float local_x_dip, float local_y_dip,
                                                        int32_t *out_desktop_x, int32_t *out_desktop_y);

/**
 * Convert integer virtual desktop coordinates to window-local DIP coordinates.
 * @thread platform-thread
 * @ownership Borrows `window`; writes optional `*out_local_x_dip` / `*out_local_y_dip` (at least one non-NULL).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD,
 *         LNV_ERR_UNSUPPORTED (Wayland / host without position), or LNV_ERR_IO.
 *         On error outputs are untouched.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_window_desktop_to_client(const LnvPlatformWindow *window,
                                                        int32_t desktop_x, int32_t desktop_y,
                                                        float *out_local_x_dip, float *out_local_y_dip);
```

**舍入、有限值、溢出与往返误差契约**：
1. **有限值与溢出**：`client_to_desktop` 拒绝 `NaN`/`Inf`（`LNV_ERR_INVALID_ARGUMENT`）；内部在 `double` 精度计算 `v = (double)win_desktop_origin + (double)local_dip * (double)coord_scale`，若 `v < (double)INT32_MIN || v > (double)INT32_MAX` 返回 `LNV_ERR_OVERFLOW` 且不改写输出。
2. **负坐标对称舍入**：对正数与负数统一采用 **向远离零四舍五入（round half away from zero：`v >= 0.0 ? floor(v + 0.5) : ceil(v - 0.5)`，等价 C99/C17 `llround`）**，避免 `(int32_t)` 向零截断导致左置负坐标副屏出现 1 像素方向偏移。
3. **允许误差（非精确往返）**：分数缩放（如 125% / 150%）下浮点 DIP 与整数桌面坐标不可能逐比特精确往返；契约保证 `client_to_desktop` → `desktop_to_client` 的单次往返误差不超过 **`0.5f / coord_scale + 1e-4f` DIP**（即至多 0.5 个整数桌面坐标单位）；反向 `desktop_to_client` → `client_to_desktop` 误差不超过 **1 个桌面坐标单位**。
4. **跨混合 DPI 屏拖拽状态机（100% ↔ 150% ↔ 200%）**：收到 `LNV_EVENT_WINDOW_SCALE_CHANGED` 与 `LNV_EVENT_WINDOW_RESIZED` 后，`LnvApp` 仅更新该窗口对应的 `LnvUiViewportMetrics::content_scale`、重建该窗交换链、按独立 `(face, size_px, scale_bucket)` 光栅化字形，并按 §2.3 同步该窗 IME 候选框坐标。

### 2.3 跨窗口 IME 协调（衔接 `RFC-0023` §2.7.1）

多窗口（含 `LnvApp` 多独立 `LnvWindow` 与 `DockSpace` 单 `LnvUi` 多视口浮动窗）下的输入法必须满足以下 6 条契约，且**全过程禁止在事件处理/焦点回调内重入泵取 OS 事件**：

1. **进程内单活跃输入法窗口、会话代数（`text_input_epoch`）与会话起始时间戳**：
   - `LnvPlatform` 维护全局 `uint32_t active_text_input_window_id` 与单调递增的 `uint64_t next_text_input_epoch`；每个 `LnvPlatformWindow` 保存 `bool text_input_active`、`uint64_t text_input_epoch`、`int64_t text_input_started_ns`（开启当前会话时的单调时钟基线）与 `LnvRect last_caret_dip`。
   - 调用 `lnv_platform_window_set_text_input(win_B, true, caret)` 时，若已有另一窗口 `win_A` 处于活跃态，Platform 先对 `win_A` 调用 `SDL_StopTextInput(win_A)`、清零 `win_A->text_input_active` 并推进 `win_A->text_input_epoch`，再为 `win_B` 分配新的 `text_input_epoch`、记录 `win_B->text_input_started_ns = lnv_time_now_ns()` 并启用 `SDL_StartTextInput(win_B)`。
   - **队列级会话标签（严格封装在 `Lunivect::Platform` 内部，不改公共 `LnvEvent`）**：在 `src/platform/platform_internal.h` 的私有 `LnvQueuedEvent_` 中记录 `uint64_t ime_epoch`（入队时快照目标窗口当时的 `text_input_epoch`）。**`LnvApp` 绝不访问 `LnvQueuedEvent_` 或任何 `platform_internal.h` 私有字段**，仅消费 `lnv_platform_poll_event` / `wait_event` 返回的公共 `LnvEvent`。
   - **App/Platform → UI 交界与入队至 `update` 间过期丢弃**：`LnvApp` 向 `LnvUi` 转发原生 `TEXT_INPUT`/`TEXT_EDITING` 时，通过内部原生会话入口校验来源视口处于活跃聚焦且 `ime_active` 有效，并在 UI 队列中快照 `ime_session_gen` 与当前聚焦节点；若入队时已失效或在入队后至 `lnv_ui_update` 消费前发生焦点变更、失焦或视口切换，事件必须**直接丢弃**，绝不回落至来源视口根节点，也不误投至新焦点控件；同时不破坏直接/嵌入式 `lnv_ui_push_event` 遵循 `RFC-0023` §2.7.1 的全局焦点投递契约。
2. **焦点离开与提交截止点（Commit Cutoff）**：
   - 严禁在 `WINDOW_FOCUS_LOST` 处理器内重入调用 `SDL_PumpEvents` / `lnv_platform_poll_event` 强行拉取系统事件。
   - **截止点前**：已进入 `LnvPlatform` 事件队列且排在 `LNV_EVENT_WINDOW_FOCUS_LOST(A)` 之前的 `LNV_EVENT_TEXT_INPUT(A)` 按 FIFO 顺序正常交付给窗口 A。
   - **截止点**：当 `LNV_EVENT_WINDOW_FOCUS_LOST(A)` 被交付（或 `LNV_EVENT_WINDOW_FOCUS_GAINED(B)` / `lnv_ui_set_active_viewport(..., vp_B)` / `set_text_input(A, false)` 被执行）时，窗口 A 的 IME 会话立即关闭（`A->text_input_active = false`，推进 `A->text_input_epoch`），`LnvUi` 取消/清空窗口 A 焦点控件的未提交组合串，并经 `LnvUiHostServices::set_text_input_viewport(user, vp_A, false, {0})` 关闭 A 的 OS 输入法。
3. **两层过滤边界（区分“已入平台队列的旧事件”与“滞留 SDL/OS 队列未翻译的迟到事件”，不过度承诺）**：
   - **边界 A（已进入 `LnvPlatform` 队列后才发生会话切换的旧事件 —— 100% 精确识别）**：`LnvPlatform` 在 `poll_event` / `wait_event` 出队交付前校验内部 `queued.ime_epoch`：若目标窗口不存在、`ev.window_id != active_text_input_window_id`、目标窗口 `text_input_active == false`，或 `queued.ime_epoch != win->text_input_epoch`，则 `LnvPlatform` 在内部直接丢弃该 `TEXT_INPUT` / `TEXT_EDITING` 事件，**不返回给上层**。
   - **边界 B（尚未翻译、仍滞留在 SDL/OS 原生队列里的迟到事件 —— 按活跃态与后端时间戳尽力过滤并诚实声明边界）**：`ime_epoch` 仅在事件进入 Lunivect 队列时打标，无法凭翻译时刻的当前 `text_input_epoch` 识别仍滞留在 SDL/OS 队列的旧事件。因此 `backend_sdl3` 在翻译 `SDL_EVENT_TEXT_INPUT` / `SDL_EVENT_TEXT_EDITING` 时执行两步策略：
     1. 若目标窗口当前 `text_input_active == false` 或 `win->id != active_text_input_window_id`，翻译期直接丢弃（仅当 `win->text_input_active == false` 且底层 `SDL_TextInputActive(win)` 仍意外开启时，可防卫性调用一次 `SDL_StopTextInput(win)`，不泵事件）；
     2. 若目标窗口当前已处于活跃态（例如快速 `A → B → A` 后 A 已开启新会话），将事件经 `lnv_sdl_time_` 映射后的单调时间戳与 `win->text_input_started_ns` 比较：凡 `ev.timestamp_ns < win->text_input_started_ns`（确定早于新会话开启时刻）的迟到事件在翻译期直接丢弃，且**绝不调用 `SDL_StopTextInput`**；
     3. **诚实边界声明**：若 OS/输入法在 A 重新启用新会话**之后**才异步合成迟到提交并赋予 `>= text_input_started_ns` 的新时间戳（OS 未提供 IME 会话令牌），SDL3 边界上无法将其与 A 新会话的正常输入区分，按 A 当前活跃会话交付；本规范不对此类 OS 合成事件作不可实现的承诺。
   - **`LnvApp` 路由职责**：`LnvApp` 仅基于公共 `LnvEvent::window_id` 将 `TEXT_INPUT` / `TEXT_EDITING` 路由至对应窗口（及该窗口对应的 `LnvViewportId`），绝不将窗口 A 的事件回退或转投给另一窗口 B。
4. **快速 `A → B → A` 切换归属（禁止误关 A 的新 IME 会话）**：
   - `A` 首次获焦拥有 `epoch = 1`；切至 `B` 后 `A` 关闭并推进为 `epoch = 2`（`B` 得 `epoch = 3`）；快速切回 `A` 并重新启用 IME 后，`A` 处于 `text_input_active == true`、`epoch = 4`、`text_input_started_ns = t_new`。
   - 当队列中滞留的旧 `epoch = 1` 的非空 `TEXT_EDITING` 或 `TEXT_INPUT` 被出队校验时（以及翻译期时间戳 `< t_new` 的迟到事件），Platform **只能静默丢弃该旧事件，严禁调用 `SDL_StopTextInput(A)`**，确保 A 已重新启用的新 IME 会话不受干扰、后续新组合与提交完全正常。
5. **组合期间销毁窗口（`lnv_platform_window_destroy`）**：
   - 若被销毁窗口是当前 `active_text_input_window_id`，先调用 `SDL_StopTextInput(win)` 并清零 `active_text_input_window_id`；`lnv_platform_window_destroy` 既有逻辑随后清掉队列中全部属于该 `window_id` 的待交付事件（含 `TEXT_INPUT`/`TEXT_EDITING`），杜绝悬空路由。
6. **组合期间 DPI 变化与窗口移动**：
   - 收到 `LNV_EVENT_WINDOW_SCALE_CHANGED` 或 `LNV_EVENT_WINDOW_MOVED` 时，若该窗口 `text_input_active == true`，Platform 直接按该窗口更新后的 `coords_per_dip = SDL_GetWindowDisplayScale(win) / SDL_GetWindowPixelDensity(win)` 与缓存的 `last_caret_dip` 重算 `SDL_Rect` 并调用 `SDL_SetTextInputArea(win, &r, 0)`（不泵事件、不中断正在进行的组合串）。
   - Embedded `host` 后端既有 `LnvPlatformHostServices::set_text_input(user, window_id, enabled, caret)` 同样纳入上述单活跃窗、内部 `ime_epoch` 与 `text_input_started_ns` 过滤逻辑。

---

## 3. 多格式 MIME 剪贴板（`T5-PLAT-01`，`17-gaps.md` #5）

### 3.1 语法、去重与安全上限（威胁模型 T13）

- 保留既有 `lnv_platform_clipboard_set_text` / `lnv_platform_clipboard_get_text`（`@stability stable`）语义不变。
- **MIME 令牌与参数语法**（对齐 RFC 6838 / RFC 9110，兼容带参数的 `text/plain;charset=utf-8`）：
  - 合法格式：`<type>/<subtype>` 后可接零个或多个 `;<key>=<value>` 参数（如 `"text/plain;charset=utf-8"`、`"image/bmp"`、`"image/png"`、`"application/x-lunivect-nodes"`）；
  - 字符约束：总长度 `1..LNV_CLIPBOARD_MAX_MIME_LEN`（128 字节）；`<type>`、`<subtype>`、参数 `<key>` 必须为非空 ASCII `tchar`；参数 `<value>` 允许可见 ASCII（`0x21..0x7E`，禁止 CR/LF/NUL/控制字符）；仅允许 `;` 后紧跟可选单个空格 `0x20`；非法语法一律返回 `LNV_ERR_INVALID_ARGUMENT`。
- **去重规则**：
  - `set_data` 时对入参 `items[0..count-1]` 做规范化比较（`type/subtype` 与参数键按 ASCII 大小写不敏感、去掉 `;` 后可选单空格）；若存在重复 MIME，返回 `LNV_ERR_INVALID_ARGUMENT`（原子拒绝，不静默覆盖）；
  - `list_formats` 返回前对 OS 上报的 MIME 列表做同样规范化去重。
- **硬性上限与实际生效边界（诚实标注 SDL3 限制）**：
  - `#define LNV_CLIPBOARD_MAX_MIME_TYPES   64u`（单次写入最多 64 种格式）；
  - `#define LNV_CLIPBOARD_MAX_MIME_LEN     128u`（单条 MIME 名称上限）；
  - `#define LNV_CLIPBOARD_MAX_BYTES        (64u * 1024u * 1024u)`（64 MiB 载荷上限）；
  - `#define LNV_CLIPBOARD_MAX_LIST_FORMATS 256u`、`#define LNV_CLIPBOARD_MAX_LIST_BYTES (32u * 1024u)`（`list_formats` 最多收录 256 条且总输出 ≤ 32 KiB；超出的条目与超长非法条目静默跳过，防止恶意外部进程宣告海量格式导致 OOM）。
  - **64 MiB 限额在不同层的真实边界**：
    - **写路径（`set_data`）**：在 Lunivect 分配任何快照内存或调用 SDL 之前严格校验总字节数 `<= 64 MiB`（超限直接返回 `LNV_ERR_LIMIT_EXCEEDED`）；
    - **读路径（`get_data`）**：
      - `host` 后端：将 `max_bytes = LNV_CLIPBOARD_MAX_BYTES` 显式传入宿主回调，宿主在分配前拦截超限；
      - Windows（原生 `src/platform/clipboard_win32.c`）：在锁住 `HGLOBAL` 后立即核对长度 `<= 64 MiB`，仅向 `LnvContext` 分配器拷贝精确长度；
      - macOS / Linux（经 SDL3 读路径）：**`SDL_GetClipboardData(mime_type, &size)` 的 `size` 是输出参数**，SDL3 会先在其内部以 `SDL_malloc` 读取 OS 剪贴板数据后才返回 `size`。因此 64 MiB 上限在 **Lunivect 收到 `SDL_GetClipboardData` 返回后立即生效**：若 `sdl_size > LNV_CLIPBOARD_MAX_BYTES`，Lunivect 立即 `SDL_free(raw)` 并返回 `LNV_ERR_LIMIT_EXCEEDED`，不向 `LnvContext` 分配器拷贝、不把超大数据交给调用方或图片解码器；**不宣称该限额能阻止 SDL3 内部临时预分配**。
- **纯文本合法性校验（2026-12-20 勘误，Claude，PR #319）**：
  - 凡规范化 MIME 为 `text/plain` 或 `text/plain` 且无非 UTF-8 `charset` 参数（含 `text/plain;charset=utf-8` / `UTF-8`）的条目，若非空载荷含嵌入 NUL（`0x00`）或非法 UTF-8 字节序列，必须在公共层 `platform.c`、**调用任何后端之前**返回 `LNV_ERR_INVALID_DATA`，所有后端行为一致（避免误入平台文本特例或污染原生文本剪贴板）；0 字节允许；其他 MIME（含 `application/*`、`text/plain;charset=iso-8859-1` 等）按原始字节处理，允许嵌入 NUL。
- **平台写路径与退出持久性（2026-12-20 勘误，Claude，PR #319）**：
  - `lnv_platform_destroy` **绝不清空系统剪贴板**（仅释放进程内状态/私有消息窗口，避免销毁外部应用或其他实例的剪贴板内容）。
  - **Windows**：由原生 `src/platform/clipboard_win32.c`（不依赖 SDL）在 `OpenClipboard` 前预分配并校验全部 `HGLOBAL`（失败原子返回、不触碰原剪贴板），经进程私有的 `HWND_MESSAGE` 窗口有限次重试 `OpenClipboard`（持续占用返回 `LNV_ERR_BUSY`）并立即写入（`text/plain*` → `CF_UNICODETEXT` 含独立 LF→CRLF、`image/bmp` 剥离 14 字节文件头 → `CF_DIB`/`CF_DIBV5`、`image/png` → 注册格式 `PNG`、其余规范化 MIME → `RegisterClipboardFormatA`；0 字节与精确长度通过私有注册格式 `Lunivect.ClipboardLengths.v1` 记录，不对 `list_formats` 暴露）。`EmptyClipboard()` 之后若中途某项 `SetClipboardData` 失败，先再调一次 `EmptyClipboard()` 再关闭剪贴板，避免残留半份格式。`lnv_platform_destroy` 及进程退出后数据仍可粘贴。`text/html` 与系统 `HTML Format` 的转换登记为 `KI-185` 放后续 PR。**2026-12-26**：已经做了，连同 `text/uri-list` 和 `CF_HDROP`，见 `RFC-0040` §7.3。
  - **macOS**：由原生 `src/platform/clipboard_cocoa.m`（`-fno-objc-arc`，弱链接 `-weak_framework UniformTypeIdentifiers`）共用同一 MIME→UTI 映射函数（`typeWithTag:tagClass:UTTagClassMIMEType conformingToType:nil`，与 SDL 的 `UTTypeCreatePreferredIdentifierForTag(..., NULL)` 一致）完成 `set_data` / `get_data` / `has_format` / `list_formats` / `clear`（纯文本读取走 `stringForType:NSPasteboardTypeString`，0 字节返回 `NULL` / `0`）；原生查不到时回退 SDL3 以保留访达文件 URL 合成 `text/uri-list` 的能力；`lnv_platform_destroy` 及进程退出后数据仍可粘贴。
  - **Linux（X11 / Wayland）**：写路径继续走 SDL3 急切深拷贝快照；`SDL_VideoQuit` 经 `SDL_CancelClipboardData(0)` 单次释放快照且不清空系统剪贴板；平台销毁或进程退出后剪贴板内容能否保留取决于桌面剪贴板管理器（已在 `platform.h` 写明）。
- **宿主回调重入寿命保护**：`LnvPlatformHostServices` 的全部回调执行期间均递增 `host_cb_depth`；在任意宿主回调内重入调用 `lnv_platform_destroy` 将记录 `LNV_ERR_PRECONDITION` 并直接返回，防止释放正在使用的平台与分配器。

### 3.2 图片剪贴板（BMP 文件头 vs 裸 DIB、行序/步长/Alpha 与平台降级，OQ-2 原则同意方案 A）

严格遵守 `tools/checks/modules.json`（`platform` 仅依赖 `core`，**不新增 `platform -> image` 边**）与威胁模型 T5（PNG/JPEG 复杂解码隔离在 `Lunivect::Image`）：

1. **BMP 文件头 vs 裸 DIB 的区分（已核对 `third_party/SDL3/src/video/windows/SDL_windowsclipboard.c:187-190,372-395`）**：
   - MIME `image/bmp` 载荷为**完整 BMP 文件格式**（14 字节 `BITMAPFILEHEADER` 魔数 `"BM"` + DIB 信息头 + 像素数组），**不是**缺少 14 字节文件头的裸 Win32 `CF_DIB`/`CF_DIBV5` 内存块；
   - 在 Windows 上，SDL3 的 `WIN_ConvertBMPtoDIB` / `WIN_ConvertDIBtoBMP` 在 `image/bmp` 与系统 `CF_DIB`/`CF_DIBV5` 之间自动剥离/补回 14 字节 `BITMAPFILEHEADER`。
   - `lnv_platform_clipboard_set_image_rgba8` 写出标准 14 字节 `BITMAPFILEHEADER` + 124 字节 `BITMAPV5HEADER`（`BI_BITFIELDS`、32bpp BGRA 掩码、自底向上 `biHeight > 0` 以获最广第三方兼容、4 字节对齐步长 `width * 4`），并通过 `image/bmp` 提交至 SDL3；
   - `lnv_platform_clipboard_get_image_rgba8` 读取 `image/bmp`：
     - **支持**：14 字节 `BITMAPFILEHEADER` + `BITMAPINFOHEADER`(40B) / `BITMAPV4HEADER`(108B) / `BITMAPV5HEADER`(124B)，未压缩 `BI_RGB`（24bpp / 32bpp）与 `BI_BITFIELDS`（32bpp）；
     - **拒绝**：裸无文件头 DIB、RLE/JPEG/PNG 压缩、调色板/1/4/8/16bpp、畸形偏移返回 `LNV_ERR_INVALID_DATA` 或 `LNV_ERR_UNSUPPORTED`；
     - **行方向与 `INT32_MIN` 防护**：同时支持自底向上（`biHeight > 0`）与自顶向下（`biHeight < 0`），取绝对值前拦截 `biHeight == INT32_MIN`；
     - **步长与溢出校验**：行步长 `stride = ((width * bpp + 31u) / 32u) * 4u`，全部乘法与 `bfOffBits + stride * height` 均用 `lnv_mul_overflow_size` / `lnv_add_overflow_size` 校验；宽高限于 `1..16384`，解码后 RGBA8 总字节数 `<= LNV_CLIPBOARD_MAX_BYTES`；
     - **Alpha 语义**：24bpp 统一置 `A = 255`；`BI_BITFIELDS` 32bpp 当 `bV5AlphaMask != 0` 时保留 straight alpha，为 0 时置 `A = 255`；`BI_RGB` 32bpp 若所有像素 `A == 0`（旧 Win32 GDI 不透明位图）自动提升为 `A = 255`，否则保留原 straight alpha；
     - **Fuzz 强制要求**：BMP 解析器配独立 libFuzzer 目标 **`fuzz_clipboard_bmp`**（纳入 `ci.yml` 60 s 冒烟与 `run_campaign.py`）。
2. **各桌面平台降级边界**：
   - Windows：外部应用复制图片通常提供 `CF_DIB`/`CF_DIBV5`，SDL3 自动映射为 `image/bmp`，`get_image_rgba8` 可直接互通；
   - Linux（X11/Wayland）与 macOS：部分外部应用（如 macOS 截图/Preview）仅提供 `image/png` 或 `public.tiff` 而非 `image/bmp`（`SDL_cocoaclipboard.m` 按 UTType 映射，`com.microsoft.bmp` ↔ `image/bmp`、`public.png` ↔ `image/png`）。当剪贴板无 `image/bmp` 时：若剪贴板存在其他图片 MIME（如 `image/png`）返回 `LNV_ERR_UNSUPPORTED`，否则返回 `LNV_ERR_NOT_FOUND`。需要 PNG 互通的应用调用 `lnv_platform_clipboard_get_data(p, "image/png", ...)` 后交给 `Lunivect::Image` 解码。

### 3.3 公共 C API 与 `LnvPlatformHostServices` 精确签名（`include/lunivect/platform.h`，`@stability experimental`）

```c
#define LNV_CLIPBOARD_MAX_MIME_TYPES   64u
#define LNV_CLIPBOARD_MAX_MIME_LEN     128u
#define LNV_CLIPBOARD_MAX_BYTES        (64u * 1024u * 1024u)
#define LNV_CLIPBOARD_MAX_LIST_FORMATS 256u
#define LNV_CLIPBOARD_MAX_LIST_BYTES   (32u * 1024u)

typedef struct LnvClipboardItem {
    const char *mime_type;      /* ASCII MIME（允许参数，如 "text/plain;charset=utf-8"） */
    const uint8_t *data;        /* 载荷字节；size == 0 时可为 NULL */
    size_t size;                /* 单项与总计均 <= LNV_CLIPBOARD_MAX_BYTES */
} LnvClipboardItem;

typedef struct LnvClipboardImage {
    uint32_t width;             /* 1..16384 */
    uint32_t height;            /* 1..16384；总字节 <= LNV_CLIPBOARD_MAX_BYTES */
    uint8_t *rgba8;             /* straight-alpha RGBA8；get 返回时由 lnv_platform_clipboard_free 释放 */
} LnvClipboardImage;

/**
 * Offer one or more MIME formats to the system clipboard.
 *
 * Windows and macOS write eagerly to the native OS clipboard so payloads remain pasteable after
 * `lnv_platform_destroy` and process exit; Linux (X11/Wayland) serves an eager deep-copied
 * snapshot via SDL3, so post-exit persistence depends on the desktop clipboard manager.
 * `lnv_platform_destroy` never clears the system clipboard.
 * `text/plain` (with or without `charset=utf-8`) payloads MUST be valid NUL-free UTF-8
 * (validated before dispatching to any backend); other MIME types accept arbitrary raw bytes.
 * @thread platform-thread
 * @ownership Borrows `platform` and `items`; all names and payloads are copied before return.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL, count == 0, invalid/duplicate MIME),
 *         LNV_ERR_INVALID_DATA (text/plain contains NUL or invalid UTF-8, or malformed image/bmp),
 *         LNV_ERR_LIMIT_EXCEEDED (> 64 formats or total > 64 MiB), LNV_ERR_OVERFLOW,
 *         LNV_ERR_BUSY (OS clipboard locked by another application after retries),
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, or LNV_ERR_IO
 *         (on LNV_ERR_IO after acquiring the OS clipboard, the clipboard may have been cleared).
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_clipboard_set_data(LnvPlatform *platform,
                                                  const LnvClipboardItem *items, uint32_t count);

/**
 * Atomically read clipboard bytes for `mime_type` into memory allocated by `platform`'s allocator.
 * @thread platform-thread
 * @ownership Borrows `platform` and `mime_type`. On LNV_OK, caller owns `*out_data` (NULL when
 *            `*out_size == 0`) and MUST release it via `lnv_platform_clipboard_free(platform, *out_data)`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND (format absent),
 *         LNV_ERR_INVALID_DATA (malformed native payload, e.g. invalid DIB),
 *         LNV_ERR_LIMIT_EXCEEDED (payload > 64 MiB), LNV_ERR_BUSY, LNV_ERR_OUT_OF_MEMORY,
 *         LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, or LNV_ERR_IO.
 *         On error sets `*out_data = NULL` and `*out_size = 0` (when non-NULL).
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_clipboard_get_data(LnvPlatform *platform, const char *mime_type,
                                                  uint8_t **out_data, size_t *out_size);

/**
 * Release a buffer returned by `lnv_platform_clipboard_get_data` or `get_image_rgba8`. Accepts NULL.
 * @thread platform-thread
 * @ownership Consumes `ptr` (must have been allocated by `platform`).
 * @stability experimental
 */
LNV_API void      lnv_platform_clipboard_free(LnvPlatform *platform, void *ptr);

/**
 * Query whether `mime_type` is currently offered on the clipboard.
 * @thread platform-thread
 * @ownership Borrows `platform` and `mime_type`.
 * @return true if present; false if absent, NULL, invalid MIME, wrong thread, or unsupported backend.
 * @stability experimental
 */
LNV_API bool      lnv_platform_clipboard_has_format(LnvPlatform *platform, const char *mime_type);

/**
 * Append deduplicated MIME names (NUL-separated, capped at 256 formats / 32 KiB) to `out_nul_separated`.
 * @thread platform-thread
 * @ownership Borrows `platform`; appends to `out_nul_separated` and writes optional `*out_count`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD,
 *         LNV_ERR_UNSUPPORTED, or LNV_ERR_IO. On error `out_nul_separated` is rolled back to its original length.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_clipboard_list_formats(LnvPlatform *platform,
                                                      LnvStrBuf *out_nul_separated,
                                                      uint32_t *out_count);

/**
 * Clear all data from the clipboard (and release any owned snapshot).
 * @thread platform-thread
 * @ownership Borrows `platform`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, or LNV_ERR_IO.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_clipboard_clear(LnvPlatform *platform);

/**
 * Encode straight-alpha RGBA8 pixels as BMP (`image/bmp`) and place onto the clipboard.
 * @thread platform-thread
 * @ownership Borrows `platform` and `rgba8`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OVERFLOW,
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, or LNV_ERR_IO
 *         (on LNV_ERR_IO after acquiring the OS clipboard, the clipboard may have been cleared).
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_clipboard_set_image_rgba8(LnvPlatform *platform,
                                                         uint32_t width, uint32_t height,
                                                         const uint8_t *rgba8);

/**
 * Read `image/bmp` from the clipboard and decode to straight-alpha RGBA8.
 * @thread platform-thread
 * @ownership Borrows `platform`. On LNV_OK, caller owns `out_image->rgba8` and frees it via
 *            `lnv_platform_clipboard_free(platform, out_image->rgba8)`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_INVALID_DATA,
 *         LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OVERFLOW, LNV_ERR_OUT_OF_MEMORY,
 *         LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, or LNV_ERR_IO.
 *         On error zeroes `*out_image` (when non-NULL).
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_clipboard_get_image_rgba8(LnvPlatform *platform,
                                                         LnvClipboardImage *out_image);
```

#### `LnvPlatformHostServices` 尾部精确扩展签名（`platform.h`，`LNV_PLATFORM_HOST_SERVICES_SIZE_1_0` 保持冻结）

以下可选回调按顺序追加在既有 `set_text_input` 之后（`lnv_platform_host_services_init()` 全部置 `NULL`；`host` 后端通过 `LNV_DESC_HAS` 读取，缺省或 `NULL` 时对应 `LnvResult` 接口返回 `LNV_ERR_UNSUPPORTED`，`bool` 接口返回 `false`）：

```c
/* Tail additions to LnvPlatformHostServices (all called on platform-thread, all default NULL): */
LnvResult (*set_clipboard_data)(void *user, const LnvClipboardItem *items, uint32_t count);
/* Host allocates `*out_data` via `allocator` (must enforce `size <= max_bytes`, else LNV_ERR_LIMIT_EXCEEDED). */
LnvResult (*get_clipboard_data)(void *user, const char *mime_type, const LnvAllocator *allocator,
                                size_t max_bytes, uint8_t **out_data, size_t *out_size);
bool      (*has_clipboard_format)(void *user, const char *mime_type);
LnvResult (*list_clipboard_formats)(void *user, LnvStrBuf *out_nul_separated, uint32_t *out_count);
LnvResult (*clear_clipboard)(void *user);
LnvResult (*get_system_prefs)(void *user, LnvSystemPrefs *out_prefs);
LnvResult (*get_preferred_locales)(void *user, LnvStrBuf *out_nul_separated, uint32_t *out_count);
/* Host starts/cancels an outgoing drag with platform-assigned `drag_id`; completes by pushing LNV_EVENT_DRAG_OUT_COMPLETE. */
LnvResult (*start_drag)(void *user, uint32_t window_id, const LnvDragDesc *desc, uint64_t drag_id);
LnvResult (*cancel_drag)(void *user, uint64_t drag_id);
/* Optional native global app menu hooks (host backend; default NULL -> LNV_ERR_UNSUPPORTED).
 * Platform passes the authoritative candidate `menu_epoch` (= current + 1) to `set_app_menu`;
 * host binds that epoch to its menu items and stamps it on pushed LNV_EVENT_APP_MENU_ACTIVATED. */
LnvResult (*set_app_menu)(void *user, const LnvAppMenuItem *top_menus, uint32_t count, uint64_t menu_epoch);
LnvResult (*set_app_menu_item_state)(void *user, uint32_t item_id, bool enabled, bool checked);
```

---

## 4. 对外 OS 级拖放与 MIME 生命周期（`T5-PLAT-01`，`17-gaps.md` #6）

### 4.1 与 `RFC-0023` §2.7.1（`DockSpace`）的严格划界

| 维度 | `RFC-0023` §2.7.1（`DockSpace` 跨视口停靠） | 本节 `T5-PLAT-01`（对外 OS 级拖放） |
|---|---|---|
| 目标范围 | 同一进程、同一 `LnvUi` 的主窗与浮动面板窗口 | 跨进程：向外部应用、桌面、文件管理器或另一原生进程拖出数据 |
| 数据形态 | 进程内面板 ID 与布局树句柄 | OS 剪贴板/拖拽格式：文件路径（`text/uri-list` / `CF_HDROP` / `NSURL`）、UTF-8 文本、任意自定义 MIME 字节 |
| 触发机制 | UI 指针捕获 + 视口坐标转交（无 OS 拖拽会话） | 原生 OS 拖拽会话（Win32 OLE `DoDragDrop` / macOS `NSDraggingSession` / X11 XDND / Wayland `wl_data_device.start_drag`） |

两者**互斥**：同一指针手势不得同时启动 `DockSpace` 进程内停靠与 OS 对外拖放。

> **被 `RFC-0040` 取代（2026-12-24）**：不再互斥。拖动先在窗口内进行，离开窗口后交给系统拖动，面板停靠也走这条路（`RFC-0040` §2.1、§16.1）。

### 4.2 同步/异步平台模型与严格资源生命周期（OQ-3 原则同意方案 A）

SDL3 3.4.22 仅支持拖入（`SDL_EVENT_DROP_*`），不提供拖出 API。`T5-PLAT-01` 在 `src/platform/` 内封装薄原生桥：Windows（OLE `DoDragDrop`，同步嵌套模态循环，要求调用线程为 COM STA，MTA 返回 `LNV_ERR_PRECONDITION`）、macOS（`[NSView beginDraggingSessionWithItems:event:source:]`，异步）、Linux Wayland（`wl_data_device.start_drag`，异步，需有效触发 serial）、Linux X11（XDND v5，异步）。

**资源寿命、释放线程、模态重入与完成事件竞态契约**：

1. **发起即深拷贝（Eager Immutable Snapshot）**：
   - `lnv_platform_start_drag` 在进入任何 OS API 前完成全部校验与深拷贝（`text_utf8`、`file_paths_utf8`、`mime_items`、`preview_icon`），使用 `platform->allocator` 分配不可变载荷 `LnvDragPayload_`；调用返回后宿主可立即释放全部入参指针。1.0 不暴露外部延迟提供回调（OQ-3 原则同意方案 A）。
2. **原生外壳并发读取协议与 `platform->allocator` 解耦（锁内复制到独立 OS 缓冲，禁止持锁跨 OS 回调或阻塞 I/O）**：
   - Windows COM `IDataObject` 或 macOS `NSPasteboardItemDataProvider` 外壳可能被外部进程/OS 在后台 RPC/粘贴板线程或 `lnv_platform_destroy` 之后访问与释放。只锁住指针本身不足以保护读取期间的并发释放，因此本 RFC 规定如下严格并发协议：
     - **OS 外壳独立内存**：OS 原生外壳对象（COM `IDataObject` / ObjC 委托 / `wl_data_source` listener）由各自 OS 运行时管理极小外壳内存，仅持有一个受内部 `LnvMutex` 保护的 `LnvDragPayload_ *payload` 指针（**不持有 `LnvPlatform *` 或 `LnvAllocator *`**）；
     - **读者协议（后台线程或主线程读取 MIME 数据时）**：
       1. 加锁；若 `shell->payload == NULL`，立即解锁并返回无数据（`DV_E_FORMATETC` / `nil` / 直接关闭 fd）；
       2. **在持有锁期间，仅执行纯内存操作**：定位所请求的格式并将该格式字节**完整复制到独立存活的 OS 缓冲**（Win32 `GlobalAlloc(GMEM_MOVEABLE)` + `memcpy`、macOS `[NSData dataWithBytes:length:]`、Linux X11/Wayland 独立 `malloc` 缓冲供后续非阻塞/异步写 fd），**严禁在锁内调用任何 OS 回调、阻塞管道/套接字 I/O 或 `LnvAllocator`**；
       3. 立即解锁；**解锁后绝不再读取或解引用 `shell->payload`**，后续向 OS 交付 `HGLOBAL` / `NSData` 或执行 Wayland `write(fd)` 均仅操作独立存活的 OS 缓冲并在完成后按 OS 语义释放；
     - **写者/解绑协议（仅在 `platform-thread` 执行）**：正常会话结束或 `lnv_platform_destroy` 时，在 **platform-thread** 上加锁将 `shell->payload = NULL`、解锁，随后立即使用 `platform->allocator` 在平台线程释放 `LnvDragPayload_`。因所有并发读者均在锁内完成复制且解锁后绝不触碰已解绑载荷，此解绑与释放 100% 无数据竞争、100% 在平台线程归还 `LnvAllocator` 且绝不越过 `LnvContext` 寿命。
3. **Windows 模态循环重入守卫与 `void lnv_platform_destroy` 规则（不改既有签名）**：
   - 进入 Win32 `DoDragDrop` 前置位 `platform->in_drag_modal = true`（与既有 `in_live` 对称），退出后清零：
     - `in_drag_modal == true` 期间，重入调用 `lnv_platform_start_drag` 返回 `LNV_ERR_BUSY`；`lnv_platform_poll_event` / `wait_event` 按 `in_live` 语义不重入泵 OS 事件；
     - 既有 `void lnv_platform_destroy(LnvPlatform *platform)`（`platform.h:117`）**保持 `void` 签名不变**。在 `in_drag_modal == true` 期间调用 `lnv_platform_destroy` 属于违反前置条件的非法重入：Debug/开启检查时记录错误并触发 `LNV_PANIC`；Release 下记录错误、尽力取消拖拽并直接返回（不释放活动栈帧正在使用的 `platform`；应用不得在模态拖拽回调栈内销毁 `platform`）。
4. **拖拽中途销毁源窗口（`lnv_platform_window_destroy`）不吞掉完成通知**：
   - 先对绑定该窗口的活跃拖拽发起尽力取消并将 `session->source_window` 置空；载荷快照在会话真正终止前保持有效（不触碰已销毁窗口）。
   - **关键不变量**：`LNV_EVENT_DRAG_OUT_COMPLETE` 定义为**平台级事件（`ev.window_id == 0u`，同 `LNV_EVENT_FILE_DIALOG` / `LNV_EVENT_CLIPBOARD_CHANGED`），由 `ev.u.drag_out.drag_id` 关联对应拖拽会话**。由于 `src/platform/platform.c:514`（`lnv_platform_window_destroy`）会清掉队列中所有 `window_id == destroyed_window->id` 的待交付事件，将完成事件固定为 `window_id == 0u` 可确保无论源窗口是在完成事件入队之前还是入队之后销毁，已入队或随后产生的 `LNV_EVENT_DRAG_OUT_COMPLETE` 都**绝不会被源窗口销毁误删**。
5. **完成状态串行化、取消与自然完成竞态（单次交付）及平台退出例外**：
   - **串行化规则**：每个拖拽会话的 `complete_emitted` 与完成状态迁移**严格在 `platform-thread` 串行更新**（若某 OS 终结回调来自非平台线程，仅在互斥保护的待处理完成槽写入终结结果并调用 `lnv_platform_wake`，由平台线程在 `pump()` 中统一串行消费、解绑 `shell->payload`、释放 `LnvDragPayload_` 并入队事件）。
   - 无论由正常放置、用户取消、调用 `lnv_platform_cancel_drag` 还是销毁源窗口终结，平台线程仅对首个终结迁移置位 `complete_emitted = true` 并入队一次 `LNV_EVENT_DRAG_OUT_COMPLETE`（`ev.window_id = 0u`，写入 `ev.u.drag_out`），后续重复终结或竞态回调一律忽略，保证正常平台存活期内**严格交付一次**。
   - **退出例外**：若由 `lnv_platform_destroy` 强制终止未完成拖拽，平台线程直接解绑并释放载荷，因平台与事件队列同步销毁，**不再交付 `LNV_EVENT_DRAG_OUT_COMPLETE`**。

### 4.3 公共 C API 与事件（`core/event.h`、`platform.h`，`@stability experimental`）

```c
/* core/event.h 增量事件类型与 LnvEvent::u.drag_out（24 字节，align 8，不增大 sizeof(LnvEvent)）
 * 平台级事件：ev.window_id 固定为 0u，应用通过 ev.u.drag_out.drag_id 关联对应拖拽会话
 * （确保源窗口在中途销毁时不会按 platform.c:514 误清掉已排队的完成通知）。 */
#define LNV_EVENT_DRAG_OUT_COMPLETE 0x505u

typedef uint32_t LnvDragAction;
#define LNV_DRAG_ACTION_NONE 0u
#define LNV_DRAG_ACTION_COPY 0x1u
#define LNV_DRAG_ACTION_MOVE 0x2u
#define LNV_DRAG_ACTION_LINK 0x4u

typedef struct LnvDragOutEventData {
    uint64_t drag_id;
    LnvDragAction action;       /* 目标接受的动作，未接受时为 LNV_DRAG_ACTION_NONE */
    LnvResult result;           /* LNV_OK（含用户/应用取消）或平台错误 */
    bool accepted;
} LnvDragOutEventData;

/* platform.h */
#define LNV_DRAG_MAX_FILES         4096u
#define LNV_DRAG_MAX_PATH_BYTES    4096u
#define LNV_DRAG_MAX_MIME_ITEMS    32u
#define LNV_DRAG_MAX_TOTAL_BYTES   (64u * 1024u * 1024u)
#define LNV_DRAG_MAX_PREVIEW_DIM   256u

typedef struct LnvDragDesc {
    uint32_t size;                        /* = sizeof(LnvDragDesc) */
    LnvDragAction allowed_actions;        /* 默认 LNV_DRAG_ACTION_COPY；须为非零合法掩码 */
    const char *text_utf8;                /* 默认 NULL；可选 UTF-8 文本 */
    const char *const *file_paths_utf8;   /* 默认 NULL；可选绝对文件路径数组（合法 UTF-8，无控制字符） */
    uint32_t file_count;                  /* 默认 0；<= LNV_DRAG_MAX_FILES */
    const LnvClipboardItem *mime_items;   /* 默认 NULL；可选自定义 MIME 列表（遵循 §3.1 语法与去重） */
    uint32_t mime_count;                  /* 默认 0；<= LNV_DRAG_MAX_MIME_ITEMS */
    const LnvPlatformIcon *preview_icon;  /* 默认 NULL；可选拖拽预览图（<= 256x256） */
    int32_t preview_hotspot_x_dip;        /* 默认 0 */
    int32_t preview_hotspot_y_dip;        /* 默认 0 */
} LnvDragDesc;

/* 默认值：size = sizeof(LnvDragDesc)，allowed_actions = LNV_DRAG_ACTION_COPY，其余全 0 / NULL。 */
LNV_INLINE LnvDragDesc lnv_drag_desc_default(void);

/**
 * Start an external OS drag-and-drop session with eager-copied payloads.
 * @thread platform-thread (must be called during an active pointer/touch press)
 * @ownership Borrows `platform`, `source_window`, and `desc` (all payloads deep-copied before return).
 *            Writes optional non-zero `*out_drag_id` (0 on error when non-NULL).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL, empty payload, invalid MIME/UTF-8/actions),
 *         LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OVERFLOW, LNV_ERR_PRECONDITION (no active input serial / Win32 MTA),
 *         LNV_ERR_BUSY (another drag active), LNV_ERR_UNSUPPORTED, LNV_ERR_OUT_OF_MEMORY,
 *         LNV_ERR_IO, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_start_drag(LnvPlatform *platform, LnvPlatformWindow *source_window,
                                          const LnvDragDesc *desc, uint64_t *out_drag_id);

/**
 * Request best-effort cancellation of an active outgoing drag session.
 * @thread platform-thread
 * @ownership Borrows `platform`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL or drag_id == 0), LNV_ERR_NOT_FOUND (no matching active drag),
 *         LNV_ERR_UNSUPPORTED, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_cancel_drag(LnvPlatform *platform, uint64_t drag_id);
```

---

## 5. 可选系统托盘（`T5-PLAT-01`，`17-gaps.md` #7）

直接封装已入库 SDL3 `SDL_tray.h`（`SDL_CreateTray` / `SDL_SetTrayIcon` / `SDL_SetTrayTooltip` / `SDL_CreateTrayMenu` / `SDL_InsertTrayEntryAt` / `SDL_SetTrayEntryCallback` / `SDL_DestroyTray`）。

- **字符串/图标拷贝期限与硬上限**：
  - `tooltip_utf8`（`<= LNV_TRAY_MAX_TOOLTIP_BYTES = 256u`）、`icon`（`1..256` RGBA8，总字节 `<= 256 KiB`）及整棵 `LnvTrayMenuItem` 菜单树中全部 `label_utf8`（`<= LNV_TRAY_MAX_LABEL_BYTES = 256u`）均在 API 返回前完成校验并深拷贝，调用方返回后可立即释放全部指针；
  - 菜单深度上限 `LNV_TRAY_MAX_DEPTH = 8u`、整棵树条目总数上限 `LNV_TRAY_MAX_ITEMS = 256u`；
  - **非法与重复 ID 校验**：非分隔符条目的 `item_id` 必须非零且在整棵菜单树（含全部子菜单）内**唯一**（重复返回 `LNV_ERR_INVALID_ARGUMENT`）；非分隔符 `label_utf8` 必须为非空合法 UTF-8 且无控制字符；`SUBMENU` 须提供非空子项或合法空子菜单，`BUTTON`/`CHECKBOX` 不得带非零 `submenu_count`。
- **更新失败原子性**：
  - `lnv_platform_tray_set_menu` 必须先完成整棵新菜单树的全量校验（深度、总数、UTF-8/字节上限、类型规则、全局重复 `item_id` 集合）及内部镜像内存预分配，**全部通过后再重建底层 `SDL_TrayMenu`**；任何校验或 OOM 失败时旧菜单保持 100% 原样不变。`items == NULL && count == 0` 清空菜单；
  - `lnv_platform_tray_set_icon` / `set_tooltip` 校验或分配失败时保持旧图标/旧提示文本不变；传 `NULL` 分别清除图标或提示文本。
- **事件队列投递（无回调重入）与生命周期**：
  - 点击托盘项时内部 SDL 回调仅将 `LNV_EVENT_TRAY_ACTIVATED`（`ev.u.tray`：`tray_id`、`item_id`、`checked`）推入事件队列并调用 `lnv_platform_wake`；
  - 调用方须在 `lnv_platform_destroy` 之前调用 `lnv_platform_tray_destroy`；销毁托盘同时移除队列中尚未交付的该 `tray_id` 事件；若 `lnv_platform_destroy` 时仍有残留托盘，自动销毁并在 Debug 下报告泄漏（同 `LnvPlatformWindow`）。

```c
/* core/event.h 增量事件类型与 LnvEvent::u.tray（12 字节，align 4） */
#define LNV_EVENT_TRAY_ACTIVATED 0x603u

typedef struct LnvTrayEventData {
    uint32_t tray_id;
    uint32_t item_id;
    bool checked;               /* CHECKBOX 条目切换后的新状态 */
} LnvTrayEventData;

/* platform.h */
typedef struct LnvPlatformTray LnvPlatformTray;

typedef uint32_t LnvTrayItemKind;
#define LNV_TRAY_ITEM_BUTTON    0u
#define LNV_TRAY_ITEM_CHECKBOX  1u
#define LNV_TRAY_ITEM_SUBMENU   2u
#define LNV_TRAY_ITEM_SEPARATOR 3u

#define LNV_TRAY_MAX_DEPTH         8u
#define LNV_TRAY_MAX_ITEMS         256u
#define LNV_TRAY_MAX_LABEL_BYTES   256u
#define LNV_TRAY_MAX_TOOLTIP_BYTES 256u
#define LNV_TRAY_MAX_ICON_DIM      256u

typedef struct LnvTrayMenuItem {
    uint32_t item_id;           /* 非 0 且全树唯一（SEPARATOR 忽略） */
    LnvTrayItemKind kind;
    const char *label_utf8;     /* SEPARATOR 为 NULL；其余为非空合法 UTF-8，<= 256 字节 */
    bool enabled;
    bool checked;               /* 仅 CHECKBOX 有效 */
    const struct LnvTrayMenuItem *submenu_items;
    uint32_t submenu_count;
} LnvTrayMenuItem;

typedef struct LnvTrayDesc {
    uint32_t size;              /* = sizeof(LnvTrayDesc) */
    const LnvPlatformIcon *icon;/* 默认 NULL；可选（1..256） */
    const char *tooltip_utf8;   /* 默认 NULL；可选，<= 256 字节 */
} LnvTrayDesc;

/* 默认值：size = sizeof(LnvTrayDesc)，icon = NULL，tooltip_utf8 = NULL。 */
LNV_INLINE LnvTrayDesc lnv_tray_desc_default(void);

/**
 * Create a system tray icon (wraps SDL3 SDL_CreateTray).
 * @thread platform-thread
 * @ownership Caller owns `*out_tray` (NULL on error); destroy with lnv_platform_tray_destroy before `platform`.
 *            `desc`, `icon`, and `tooltip_utf8` are deep-copied before return.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OVERFLOW,
 *         LNV_ERR_UNSUPPORTED, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_tray_create(LnvPlatform *platform, const LnvTrayDesc *desc,
                                           LnvPlatformTray **out_tray);

/**
 * Destroy a tray icon and drop queued events for its tray_id. Accepts NULL.
 * @thread platform-thread
 * @ownership Consumes `tray`.
 * @stability experimental
 */
LNV_API void      lnv_platform_tray_destroy(LnvPlatformTray *tray);

/**
 * Return the non-zero unique ID of `tray` (matches LnvTrayEventData::tray_id).
 * @thread platform-thread
 * @ownership Borrows `tray`.
 * @return Non-zero tray_id, or `0u` on NULL or wrong thread.
 * @stability experimental
 */
LNV_API uint32_t  lnv_platform_tray_id(const LnvPlatformTray *tray);

/**
 * Update or clear (`icon == NULL`) the tray icon. Preserves previous icon on error.
 * @thread platform-thread
 * @ownership Borrows `tray` and `icon` (deep-copied before return).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OVERFLOW,
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_UNSUPPORTED, LNV_ERR_IO, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_tray_set_icon(LnvPlatformTray *tray, const LnvPlatformIcon *icon);

/**
 * Update or clear (`tooltip_utf8 == NULL`) the tray tooltip. Preserves previous tooltip on error.
 * @thread platform-thread
 * @ownership Borrows `tray` and `tooltip_utf8` (deep-copied before return).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_UNSUPPORTED, LNV_ERR_IO, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_tray_set_tooltip(LnvPlatformTray *tray, const char *tooltip_utf8);

/**
 * Atomically replace (`items != NULL`) or clear (`items == NULL && count == 0`) the tray menu.
 * Validates entire tree (depth <= 8, items <= 256, unique item_id, valid UTF-8 <= 256B) before mutating;
 * previous menu remains intact on any failure.
 * @thread platform-thread
 * @ownership Borrows `tray` and `items` (deep-copied before return).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_UNSUPPORTED, LNV_ERR_IO, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_tray_set_menu(LnvPlatformTray *tray,
                                             const LnvTrayMenuItem *items, uint32_t count);
```

---

## 6. 系统偏好跟随、Locale 与默认文字方向（`T5-PLAT-01`，`17-gaps.md` #12 / #14 / #16）

### 6.1 Platform 查询、对齐 `text.h` 的方向常量与脚本子标签优先判定

为避免 `platform.h` 引入 `text.h` 违反 `modules.json`，`platform.h` 定义与 `include/lunivect/text.h:220-222`（`LNV_TEXT_DIRECTION_AUTO = 0u`、`LNV_TEXT_DIRECTION_LTR = 1u`、`LNV_TEXT_DIRECTION_RTL = 2u`）**数值完全一致**的常量，并在 `tests/app/` 中用静态断言锁定等价：

```c
/* core/event.h 增量事件（无额外载荷，收到后调用对应查询 API 获取快照） */
#define LNV_EVENT_SYSTEM_PREFS_CHANGED 0x103u
#define LNV_EVENT_LOCALE_CHANGED       0x104u

/* platform.h：与 text.h LNV_TEXT_DIRECTION_AUTO(0) / LTR(1) / RTL(2) 数值严格一致 */
typedef uint32_t LnvLocaleTextDirection;
#define LNV_LOCALE_DIRECTION_AUTO 0u
#define LNV_LOCALE_DIRECTION_LTR  1u
#define LNV_LOCALE_DIRECTION_RTL  2u

typedef uint32_t LnvSystemPrefsFlags;
#define LNV_SYS_PREF_HIGH_CONTRAST_KNOWN  0x1u
#define LNV_SYS_PREF_REDUCED_MOTION_KNOWN 0x2u
#define LNV_SYS_PREF_ACCENT_COLOR_KNOWN   0x4u

typedef struct LnvSystemPrefs {
    uint32_t size;                    /* = sizeof(LnvSystemPrefs) */
    LnvSystemTheme theme;             /* 默认 LNV_THEME_UNKNOWN */
    LnvSystemPrefsFlags known_mask;   /* 默认 0；指示哪些系统偏好项在本平台可靠获取 */
    bool high_contrast;               /* 默认 false */
    bool reduced_motion;              /* 默认 false */
    LnvColor8 accent_color;           /* 默认 {0,0,0,0}；KNOWN 时为 sRGB straight-alpha (a=255) */
} LnvSystemPrefs;

/* 默认值：size = sizeof(LnvSystemPrefs)，theme = LNV_THEME_UNKNOWN，其余全 0 / false。 */
LNV_INLINE LnvSystemPrefs lnv_system_prefs_default(void);

/**
 * Query system accessibility & appearance preferences snapshot.
 * @thread platform-thread
 * @ownership Borrows `platform`; writes `*out_prefs` within `out_prefs->size`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL or size < sizeof(uint32_t)),
 *         LNV_ERR_WRONG_THREAD, or LNV_ERR_UNSUPPORTED. On error `*out_prefs` is untouched.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_system_prefs(LnvPlatform *platform, LnvSystemPrefs *out_prefs);

/**
 * Append user-preferred normalized BCP-47 locale tags (NUL-separated, e.g. "zh-CN\0en-US\0")
 * to `out_nul_separated` (wraps SDL_GetPreferredLocales; capped at 64 tags / 4 KiB).
 * @thread platform-thread
 * @ownership Borrows `platform`; appends to `out_nul_separated` and writes optional `*out_count`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD,
 *         or LNV_ERR_UNSUPPORTED. On error `out_nul_separated` is rolled back to its original length.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_preferred_locales(LnvPlatform *platform,
                                                 LnvStrBuf *out_nul_separated,
                                                 uint32_t *out_count);

/**
 * Derive default writing direction from the platform's primary preferred locale.
 * @thread platform-thread
 * @ownership Borrows `platform`.
 * @return LNV_LOCALE_DIRECTION_RTL (2u) or LNV_LOCALE_DIRECTION_LTR (1u);
 *         returns LNV_LOCALE_DIRECTION_LTR (1u) on NULL, wrong thread, or unsupported/unavailable locale.
 * @stability experimental
 */
LNV_API LnvLocaleTextDirection lnv_platform_default_text_direction(LnvPlatform *platform);

/**
 * Pure helper: derive writing direction from a BCP-47 locale tag with script-subtag precedence.
 * @thread any-thread
 * @ownership Borrows `bcp47`.
 * @return LNV_LOCALE_DIRECTION_RTL (2u) or LNV_LOCALE_DIRECTION_LTR (1u);
 *         returns LNV_LOCALE_DIRECTION_LTR (1u) on NULL, empty, malformed, or unknown tag.
 * @stability experimental
 */
LNV_API LnvLocaleTextDirection lnv_locale_text_direction(const char *bcp47);
```

**BCP-47 脚本子标签优先判定规则（RFC 5646 / UTS #35）**：
1. 按 `-` 或 `_` 拆分子标签（忽略大小写，遇单字母扩展子标签如 `-u-` / `-x-` 停止）；
2. **若存在 4 字母 ISO 15924 脚本子标签（如 `ar-Latn`、`ku-Arab`、`pa-Arab`、`pa-Guru`、`ug-Latn`、`sd-Deva`），脚本子标签严格优先于语言默认方向**：
   - 已知 RTL 脚本集合（37 个：Unicode 16.0 中字母双向类别为 `R` 或 `AL` 的全部文字，外加 `Aran`；原 22 个 `Arab`、`Hebr`、`Syrc`、`Thaa`、`Nkoo`、`Adlm`、`Mand`、`Samr`、`Mend`、`Rohg`、`Yezi`、`Chrs`、`Sogd`、`Elym`、`Hatr`、`Armi`、`Phnx`、`Lydi`、`Avst`、`Khar`、`Orkh`、`Hung`，2026-12-21 增补 15 个 `Aran`、`Cprt`、`Gara`、`Mani`、`Merc`、`Mero`、`Narb`、`Nbat`、`Ougr`、`Palm`、`Phli`、`Phlp`、`Prti`、`Sarb`、`Sogo`）→ 返回 `LNV_LOCALE_DIRECTION_RTL (2u)`；
   - 其余合法 4 字母脚本（如 `Latn`、`Cyrl`、`Deva`、`Guru`、`Hans`、`Hant`）→ 返回 `LNV_LOCALE_DIRECTION_LTR (1u)`（例如 `ar-Latn`、`fa-Latn`、`ug-Latn` 必返 LTR！）；
3. **仅当未显式给出 4 字母脚本子标签时，按主语言子标签默认方向判定**：
   - `ar`、`he`、`iw`、`fa`、`ur`、`ps`、`sd`、`ug`、`yi`、`ji`、`dv`、`ckb`、`syr`、`nqo`、`arc`、`ks` → 返回 `LNV_LOCALE_DIRECTION_RTL (2u)`；
   - 其余语言（含无脚本的 `ku`、`en`、`zh`、`ja`）或畸形/空串/`NULL` → 返回 `LNV_LOCALE_DIRECTION_LTR (1u)`。

**各桌面平台原生查询来源**：
- **Windows**：`SPI_GETHIGHCONTRAST`、`SPI_GETCLIENTAREAANIMATION`（取反）、`HKCU\Software\Microsoft\Windows\DWM`（`AccentColor` / `ColorizationColor`）或 `DwmGetColorizationColor`；变更监听复用 `WM_SETTINGCHANGE` / `WM_DWMCOLORIZATIONCOLORCHANGED`。
- **macOS**：`NSWorkspace` `accessibilityDisplayShouldIncreaseContrast` / `accessibilityDisplayShouldReduceMotion`、`NSColor.controlAccentColor`；监听 `NSWorkspaceAccessibilityDisplayOptionsDidChangeNotification` 与 `NSSystemColorsDidChangeNotification`。
- **Linux**：优先通过运行时 `dlopen("libdbus-1.so.3")` 查询 `org.freedesktop.portal.Settings`（`contrast` / `accent-color` / `enable-animations`），缺失时静默降级 `known_mask = 0`（不新增强链接依赖）。
- **Host 后端**：通过 §3.3 `LnvPlatformHostServices` 尾部回调 `get_system_prefs` / `get_preferred_locales` 注入，供全平台 CI 确定性测试。

### 6.2 `LnvApp` 自动联动策略（`include/lunivect/app.h`）

在 `LnvAppDesc` 尾部追加 `LnvAppPrefsFlags prefs_flags;`（默认 `0u`，`lnv_app_desc_default()` 置 `0u`，经 `LNV_DESC_HAS` 读取）：

```c
typedef uint32_t LnvAppPrefsFlags;
#define LNV_APP_PREFS_NO_AUTO_HIGH_CONTRAST  0x1u  /* 关闭高对比度自动切 LNV_BUILTIN_THEME_HIGH_CONTRAST */
#define LNV_APP_PREFS_NO_AUTO_REDUCED_MOTION 0x2u  /* 关闭减少动画自动同步到 LnvAnimDriver */
#define LNV_APP_PREFS_FOLLOW_SYSTEM_ACCENT   0x4u  /* 显式开启跟随系统强调色（覆盖内置主题 accent） */
#define LNV_APP_PREFS_FOLLOW_SYSTEM_RTL      0x8u  /* 显式开启按系统首选 Locale 自动设置根 UI 布局方向 */
```

- **默认开启（可显式关闭）**：高对比度（`user_theme == NULL` 时切 `LNV_BUILTIN_THEME_HIGH_CONTRAST`）、减少动画（自动同步至 `lnv_anim_driver_set_reduced_motion`）；
- **默认关闭（显式开启）**：系统强调色（`user_theme == NULL && theme_options.accent.a == 0 && FOLLOW_SYSTEM_ACCENT`）、自动 RTL（`FOLLOW_SYSTEM_RTL` 置位时将根 UI 方向设为 `lnv_platform_default_text_direction` 对应值，保证既有未适配 RTL 的应用与 Golden 不意外翻转）。

---

## 7. 原生全局应用菜单栏（macOS `NSMenu`，依负责人 OQ-1 方案 B 定案纳入 1.0 `T5-PLAT-01`）

依据 2026-12-19 负责人决定（`DECISIONS.md`），**OQ-1 采纳方案 B**：将面向 macOS 的声明式原生全局菜单栏（`NSMenu`）提前纳入 1.0 `T5-PLAT-01`，使 Lunivect 构建的重型多面板桌面工具/IDE 在 macOS 上具备符合系统 HIG 的顶部全局菜单栏，同时保持 Windows / Linux 的窗口内 `MenuBar`/`Menu` 与 1.0 ABI 零破坏。

### 7.1 职责边界、命令路由、无窗口行为与 IME 优先级

1. **应用级菜单与焦点窗口命令的关系（单次分派与触发时刻目标绑定不变量）**：
   - macOS 全局菜单栏归属于**应用/平台级（`LnvPlatform`）**，跨进程内全部窗口共享；触发事件 `LNV_EVENT_APP_MENU_ACTIVATED` 为**平台级事件（`ev.window_id == 0u`）**，与任意单窗口销毁解耦（即使焦点窗口在触发后销毁，已入队的“新建窗口/退出”等应用级菜单动作也不会被 `platform.c:514` 误清）。
   - **触发时刻的命令目标与同窗口焦点/文档版本绑定（防滞留编辑/关窗命令误投新目标）**：菜单动作触发时，平台层同时捕获此刻拥有焦点的窗口 ID 写入 `ev.u.app_menu.target_window_id`（无焦点窗口时为 `0u`）；`LnvApp` 内部同时维护按窗口的焦点/编辑目标单调版本（每当同一窗口内焦点控件、`TextField`/`TextArea` 编辑目标或文档切换触发重绑时递增，不新增公共字段）。当事件稍后出队交付给 `LnvApp` 时，凡**窗口/焦点作用域角色**（`UNDO`/`REDO`/`CUT`/`COPY`/`PASTE`/`SELECT_ALL`/`CLOSE_WINDOW`），若 `target_window_id == 0u`、窗口 `target_window_id` 已被销毁、当前焦点窗口已切换为其他窗口（不再等于 `target_window_id`），**或同一窗口内当前焦点/编辑目标版本已晚于触发时刻记录的版本**，`LnvApp` 的默认路由**绝不得将该滞留编辑/关窗命令转投给新焦点窗口或同一窗口内的新文档/新控件**，必须直接安全丢弃（不能仅校验窗口 ID；应用自定义编辑/文档命令处理器亦须核对 `target_window_id` 与活动文档版本后再执行）；应用级全局角色（`ABOUT`/`SETTINGS`/`QUIT`/自定义 `ROLE_NONE`）仍正常按 `ev.window_id == 0u` 交付。
   - 应用在焦点窗口切换或 `DockSpace` 面板焦点切换时，通过 `lnv_platform_app_menu_set_item_state`（轻量增量更新 `enabled`/`checked`，不重建整棵 `NSMenu`）或 `lnv_platform_set_app_menu` 同步上下文命令状态。
   - **命令严格单次分派（平台适配层强制不变量，绝不假定 AppKit 自动消除 SDL `KEY_DOWN`）**：
     - 仓库内已入库的 SDL3 Cocoa 后端（`third_party/SDL3/src/video/cocoa/SDL_cocoaevents.m:84–103` 与 `SDL_cocoakeyboard.m:566–573`）在调用 `[super sendEvent:theEvent]` 之前先执行 `Cocoa_DispatchEvent(theEvent)`，按下快捷键时 SDL3 **可能已先将一条 `SDL_EVENT_KEY_DOWN` 提交至 SDL 队列**，随后 `[super sendEvent:]` 才由 AppKit 触发 `NSMenuItem` action。因此，**不能依赖 AppKit 自动抑制 `KEY_DOWN`**，单次分派必须作为 macOS 平台适配层的显式不变量实现：
     - **同一原生按键匹配与精确去重**：当 `NSMenuItem` action 在 `[super sendEvent:]` 期间同步触发时，ObjC action 从 `[NSApp currentEvent]` 捕获本次触发的原生 `NSEvent`（校验类型为 `NSEventTypeKeyDown`、提取经 `Cocoa_GetEventTimestamp([event timestamp])` 对齐后的事件时间戳以及物理键/规范化修饰键），在入队 `LNV_EVENT_APP_MENU_ACTIVATED` 的同时向平台适配层登记一条当次内部事件泵周期有效的一次性去重令牌；在 `lnv_platform_poll_event` / `lnv_platform_wait_event`（`include/lunivect/platform.h:127,133`）驱动的同一轮内部事件泵将 SDL 事件翻译进 `LnvPlatform` 队列时，适配层**仅精准匹配并消费对应的那一条 `LNV_EVENT_KEY_DOWN`**（其余非匹配按键、鼠标事件、以及未被菜单消费的禁用快捷键均原样保留；绝不误删 `TEXT_INPUT`/`TEXT_EDITING` 或活跃 IME 组合输入产生的事件）。
     - 当菜单项处于禁用态（`enabled == false`）时，AppKit 不触发 action，适配层不登记去重令牌，未被菜单消费的原始 `LNV_EVENT_KEY_DOWN` 照常送达焦点窗口，且不产生 `LNV_EVENT_APP_MENU_ACTIVATED`。
2. **无窗口（0 窗口）时的事件循环承载与默认行为（对齐 `app.h:109–110`、`app.c:772`）**：
   - **严格保留既有 `lnv_app_run` 默认退出语义**：`include/lunivect/app.h:109–110` 与 `src/app/app.c:772` 约定无可见窗口时 `lnv_app_run` 立即返回（`while (app->windows != NULL && !lnv_app_quitting_(app))`），本 RFC **不破坏也不改变**该既定 1.0 行为。
   - **0 窗口菜单存活由调用方事件泵承载**：全局 `NSMenu` 绑定于 `LnvPlatform` 生命周期，在创建首个窗口前或销毁最后一个窗口后均保持存活且可交互，`lnv_platform_set_app_menu` 在 0 窗口状态下均可合法调用；需要 macOS“关掉全部窗口后仍经顶部菜单栏响应新建/打开/退出”的宿主或应用，通过以下两条既有路径之一承载 0 窗口事件泵：
     1. `Platform` 层宿主/嵌入循环在 0 窗口期间持续调用 `lnv_platform_poll_event` / `lnv_platform_wait_event`（`include/lunivect/platform.h:127,133`，驱动平台内部事件泵）；
     2. 独立 `LnvApp` 调用方在 `lnv_app_run` 返回后、无窗口期间改为手动循环调用 `lnv_app_poll`（单步驱动 `lnv_app_iterate_(app, false)`，不要求 `app->windows != NULL`），收到应用级菜单动作后再新建窗口重新进入 `lnv_app_run` 或退出。
   - 0 窗口状态下，应用级命令（`ABOUT`、`SETTINGS`、`QUIT`、自定义“新建窗口/打开文件”等）照常经 `LNV_EVENT_APP_MENU_ACTIVATED`（`window_id == 0u`、`target_window_id == 0u`）或 `LNV_EVENT_QUIT_REQUESTED` 送达；依赖焦点窗口的命令（`CLOSE_WINDOW`/`MINIMIZE`/`ZOOM`/编辑命令）因 `target_window_id == 0u` 由应用置灰并在 `LnvApp` 默认路由中安全忽略（零空指针解引用）。
3. **编辑 / 退出命令与 IME 快捷键优先级**：
   - **IME 组合输入最高优先**：当焦点窗口存在活跃 IME 组合串时，未修饰的字符/编辑键及组合控制键（`Return`/`Escape`/`Backspace`/`Space`/方向键）必须优先交由系统输入法处理，**严禁被全局菜单快捷键劫持或被去重逻辑误吞**。为此菜单快捷键强制受限：非空快捷键（`key != LNV_KEY_UNKNOWN`）**必须**包含 `LNV_MOD_SUPER`、`LNV_MOD_CTRL` 或 `LNV_MOD_ALT` 至少其一，或为功能键 `F1..F12`；否则 `set_app_menu` 返回 `LNV_ERR_INVALID_ARGUMENT`。
   - **标准编辑与关闭窗口角色（`UNDO`/`REDO`/`CUT`/`COPY`/`PASTE`/`SELECT_ALL`/`CLOSE_WINDOW`）**：触发时一律入队 `LNV_EVENT_APP_MENU_ACTIVATED`（携带 `item_id`、`role` 与触发时刻的 `target_window_id`）；在 `LnvApp` 中先交 `LnvAppCallbacks::event`，若应用未消费（返回 `false`）且 `target_window_id != 0u` **且该目标窗口仍存活并仍为当前焦点窗口**，才由 `LnvApp` 执行对应焦点控件标准编辑动作或向 `target_window_id` 发起关窗请求，确保应用自定义处理与内置默认路由**二选一、仅分派一次且绝不误投给已切换的新窗口/新文档**。
   - **系统窗口/应用角色（`HIDE`/`HIDE_OTHERS`/`SHOW_ALL`/`MINIMIZE`/`ZOOM`/`TOGGLE_FULLSCREEN`）与系统注册子菜单角色（`SERVICES`/`WINDOW_MENU`/`HELP_MENU`，2026-12-20 勘误，PR #321）**：
     - `HIDE`/`HIDE_OTHERS`/`SHOW_ALL`/`MINIMIZE`/`ZOOM`/`TOGGLE_FULLSCREEN` 仅用于 `LNV_APP_MENU_ITEM_ACTION`，在 macOS 上直接绑定 AppKit 标准 selector（`hide:`/`hideOtherApplications:`/`unhideAllApplications:`/`performMiniaturize:`/`performZoom:`/`toggleFullScreen:`），由系统直接完成，不产生冗余应用事件（允许 `item_id == 0`）；
     - `SERVICES`/`WINDOW_MENU`/`HELP_MENU` **仅允许用于 `LNV_APP_MENU_ITEM_SUBMENU` 项，且全树各最多出现 1 个**（用于其他 `kind` 或重复出现均返回 `LNV_ERR_INVALID_ARGUMENT` 并保持旧菜单不变；允许 `item_id == 0` 且允许空子菜单）。在 macOS 上分别登记至 `NSApp.servicesMenu`（应用菜单中的“服务”子菜单，系统自动填充）、`NSApp.windowsMenu`（系统自动维护打开窗口列表）与 `NSApp.helpMenu`（系统自动注入菜单搜索框）；替换菜单或销毁平台时同步重置为新菜单的对应子菜单或 `nil`，不残留悬空引用。
   - **退出角色（`LNV_APP_MENU_ROLE_QUIT`，通常 `Cmd+Q`）**：
     - 未调用 `set_app_menu`（或传入 `NULL, 0` 恢复默认菜单）时，保持现有 SDL3 默认应用菜单行为：`Cmd+Q` / Quit 入队一次 `LNV_EVENT_QUIT_REQUESTED`；
     - 自定义菜单包含 `LNV_APP_MENU_ROLE_QUIT` 且 `item_id == 0` 时，同样入队一次 `LNV_EVENT_QUIT_REQUESTED`；
     - 自定义菜单包含 `LNV_APP_MENU_ROLE_QUIT` 且 `item_id != 0` 时，**仅入队一次 `LNV_EVENT_APP_MENU_ACTIVATED`**（携带该 `item_id` 与 `role == LNV_APP_MENU_ROLE_QUIT`），并由适配层抑制同一次菜单触发产生的冗余 `SDL_EVENT_QUIT` 与 `SDL_EVENT_KEY_DOWN`，绝不同时再发 `LNV_EVENT_QUIT_REQUESTED`（允许应用弹出“未保存提示”后再自行决定 `lnv_app_quit`）。
4. **非 macOS 平台能力降级**：
   - Windows、Linux（X11/Wayland）、Android、iOS 上 `caps_ex.app_menu == false`；`lnv_platform_set_app_menu` 与 `lnv_platform_app_menu_set_item_state` 均返回 `LNV_ERR_UNSUPPORTED` 且无任何副作用，`lnv_platform_app_menu_epoch` 返回 `0u`。跨平台应用按 `caps_ex.app_menu` 自动决定：macOS 使用原生全局菜单栏，Windows/Linux 继续渲染窗口内 `MenuBar`/`Menu`。

### 7.2 深拷贝、尺寸上限、原子更新、菜单跟踪期、`menu_epoch` 与 `host` 代数规则

1. **深拷贝与硬上限**：
   - `top_menus` 顶层数组每项必须为 `LNV_APP_MENU_ITEM_SUBMENU`（macOS 菜单栏顶层条目为下拉菜单；首项对应应用菜单）；
   - 硬上限：`LNV_APP_MENU_MAX_TOP_MENUS = 32u`、`LNV_APP_MENU_MAX_DEPTH = 8u`、`LNV_APP_MENU_MAX_ITEMS = 512u`、`LNV_APP_MENU_MAX_LABEL_BYTES = 256u`；
   - 全部 `label_utf8`（非分隔符须为非空合法 UTF-8 且无控制字符）与整棵描述符树在调用返回前深拷贝至 `platform->allocator` 镜像状态，调用方返回后可立即释放全部入参；
   - **唯一性校验**：
     - 全树（含全部嵌套子菜单）中非零 `item_id` 必须**全局唯一**（重复返回 `LNV_ERR_INVALID_ARGUMENT`）；非分隔符且非系统直连/系统注册角色（`HIDE`/`HIDE_OTHERS`/`SHOW_ALL`/`MINIMIZE`/`ZOOM`/`TOGGLE_FULLSCREEN`/`SERVICES`/`WINDOW_MENU`/`HELP_MENU`/`QUIT` 默认）的条目必须提供非零 `item_id`；`SERVICES`/`WINDOW_MENU`/`HELP_MENU` 仅允许用于 `LNV_APP_MENU_ITEM_SUBMENU` 且全树各最多 1 个，`TOGGLE_FULLSCREEN` 仅允许用于 `LNV_APP_MENU_ITEM_ACTION`；
     - 全树中非空快捷键按规范化 `(key, mods)`（字符键统一小写）**禁止重复**（两个条目绑定同一快捷键返回 `LNV_ERR_INVALID_ARGUMENT`，防止 AppKit 歧义分派）。
2. **原子性更新与 `host` 后端同一代数规则**：
   - `LnvPlatform` 持有唯一权威单调计数器 `app_menu_epoch`；**仅 `lnv_platform_set_app_menu` 成功时递增 `app_menu_epoch`（`+1`），`lnv_platform_app_menu_set_item_state` 任何时候都不递增 `app_menu_epoch`**。
   - `lnv_platform_set_app_menu` 必须先完成整棵新树的全量合法性/上限/唯一性校验、新镜像深拷贝，以及候选目标树构建（macOS 预构建新 `NSMenu` 对象树，每个 `NSMenuItem` 绑定本次候选 `next_epoch`；`host` 后端将 `next_epoch = platform->app_menu_epoch + 1u` 显式传入 `LnvPlatformHostServices::set_app_menu(user, top_menus, count, next_epoch)`），**全部成功后再一次性提交镜像与 `platform->app_menu_epoch = next_epoch` 并替换 `[NSApp setMainMenu:]`**；任何校验、宿主失败或 OOM 时，旧菜单、旧状态与旧 `app_menu_epoch` 保持 100% 原样不变。
   - **`host` 后端代数一致性**：`host` 回调在收到 `set_app_menu(..., menu_epoch)` 时将 `menu_epoch` 绑定至宿主侧菜单项（亦可随时通过 `lnv_platform_app_menu_epoch(platform)` 读取已提交代数）；当宿主通过 `lnv_platform_host_push_event` 推送 `LNV_EVENT_APP_MENU_ACTIVATED` 时，必须写入该菜单项创建时绑定的 `menu_epoch`（以及触发时刻焦点窗口 `target_window_id`），不得动态读取最新 `platform->app_menu_epoch`，从而与 macOS 原生桥遵守完全一致的过期丢弃语义。
   - `top_menus == NULL && count == 0` 原子恢复 SDL3 默认最小 macOS 菜单（`host` 后端传 `NULL, 0, next_epoch` 清空菜单）并递增 `app_menu_epoch`。
3. **菜单跟踪（Menu Tracking）期间的嵌套计数、旧项 epoch 绑定与延迟冲刷**：
   - macOS 用户展开下拉菜单及多层嵌套子菜单期间处于 `NSEventTrackingRunLoopMode`；Platform 通过 `NSMenuDelegate` 维护**嵌套跟踪计数 `in_menu_tracking`**（每次 `menuWillOpen:` 递增 `1`，每次 `menuDidClose:` 递减 `1`，直至归零）：
     - 若在 `in_menu_tracking > 0` 期间调用 `lnv_platform_set_app_menu`：Platform 完成全量校验与镜像更新并立即递增 `app_menu_epoch`（标记存在待应用的新树；若跟踪期间多次成功调用，保留**最后一次成功**的新树镜像及后续累加于该树之上的状态），将 `[NSApp setMainMenu:]` 延迟至 `in_menu_tracking` 归零后同步应用；
     - 若在 `in_menu_tracking > 0` 期间调用 `lnv_platform_app_menu_set_item_state`：仅更新当前镜像对应条目的 `enabled`/`checked` 并标记待冲刷状态，**绝不递增 `app_menu_epoch`**，同样在 `in_menu_tracking` 归零后随最后成功的菜单树一并应用；
     - **旧 `NSMenuItem` 严格绑定创建时 `epoch`**：正在展示的旧 `NSMenu` 中每个 `NSMenuItem` 仅携带自身创建时绑定的 `item_epoch`，其 ObjC action 回调**严禁动态读取 `platform->app_menu_epoch`**。因此在跟踪期间替换菜单后，若用户在旧菜单关闭前点了旧条目，回调入队的必是旧 `item_epoch`（`< platform->app_menu_epoch`），随后在出队阶段被平台自动识别为过期动作并丢弃；
     - 当嵌套跟踪计数 `in_menu_tracking` 归零时，Platform 按顺序一次性应用**最后一次成功**的待定菜单树及其最新条目 `enabled`/`checked` 状态；
     - 若在跟踪期间调用 `lnv_platform_destroy`：先调用 `[menu cancelTrackingWithoutAnimation]` 终止跟踪、恢复默认空菜单、将全部 ObjC 委托对象的 `platform` 指针置 `NULL` 并解除目标绑定（防止延迟 autorelease 访问已释放平台）、在 `platform-thread` 释放全部 `platform->allocator` 镜像内存（`live_allocs == 0`），并丢弃队列中尚未交付的 `LNV_EVENT_APP_MENU_ACTIVATED`。
4. **排队动作的稳定身份与过期处理（`menu_epoch`）**：
   - 每次点击 `NSMenuItem` 时，ObjC action 回调**绝不重入应用回调**，仅将 `{ item_epoch, item_id, role, target_window_id, checked }` 作为 `LNV_EVENT_APP_MENU_ACTIVATED`（`ev.window_id = 0u`）推入 `LnvPlatform` 事件队列并调用 `lnv_platform_wake`；
   - **稳定身份与过期丢弃**：每条动作以 `(menu_epoch, item_id)` 唯一标识；当 `lnv_platform_set_app_menu` 替换整棵菜单（递增 `app_menu_epoch`）后，平台出队交付 `LNV_EVENT_APP_MENU_ACTIVATED` 时自动校验 `ev.u.app_menu.menu_epoch == platform->app_menu_epoch`，**自动丢弃所有旧 `menu_epoch` 的滞留动作**（彻底杜绝旧菜单点击或跟踪期残留点击误触发新菜单中复用的同号 `item_id`）；仅增量调用 `set_item_state` 不递增 `app_menu_epoch`（不误杀同代菜单的合法排队点击），但若某条目已被 `set_item_state(..., false, ...)` 禁用则在出队前核对当前启用态，已禁用项的迟到点击同样丢弃。

### 7.3 公共 C API 与事件（`core/event.h`、`platform.h`，`@stability experimental`）

```c
/* core/event.h 增量事件类型与 LnvEvent::u.app_menu（24 字节，align 8，不增大 sizeof(LnvEvent)）
 * 平台级事件：ev.window_id 固定为 0u（与任意单窗口销毁解耦）。 */
#define LNV_EVENT_APP_MENU_ACTIVATED 0x604u

typedef uint32_t LnvAppMenuRole;
#define LNV_APP_MENU_ROLE_NONE         0u
#define LNV_APP_MENU_ROLE_ABOUT        1u
#define LNV_APP_MENU_ROLE_SETTINGS     2u  /* macOS Cmd+, */
#define LNV_APP_MENU_ROLE_HIDE         3u  /* macOS Cmd+H (OS handled) */
#define LNV_APP_MENU_ROLE_HIDE_OTHERS  4u  /* macOS Opt+Cmd+H (OS handled) */
#define LNV_APP_MENU_ROLE_SHOW_ALL     5u  /* macOS Show All (OS handled) */
#define LNV_APP_MENU_ROLE_QUIT         6u  /* macOS Cmd+Q (single-dispatch rule §7.1) */
#define LNV_APP_MENU_ROLE_UNDO         7u  /* focus-scoped: bound to target_window_id at trigger time */
#define LNV_APP_MENU_ROLE_REDO         8u  /* focus-scoped: bound to target_window_id at trigger time */
#define LNV_APP_MENU_ROLE_CUT          9u  /* focus-scoped: bound to target_window_id at trigger time */
#define LNV_APP_MENU_ROLE_COPY         10u /* focus-scoped: bound to target_window_id at trigger time */
#define LNV_APP_MENU_ROLE_PASTE        11u /* focus-scoped: bound to target_window_id at trigger time */
#define LNV_APP_MENU_ROLE_SELECT_ALL   12u /* focus-scoped: bound to target_window_id at trigger time */
#define LNV_APP_MENU_ROLE_MINIMIZE          13u /* OS handled on macOS: performMiniaturize: */
#define LNV_APP_MENU_ROLE_ZOOM              14u /* OS handled on macOS: performZoom: */
#define LNV_APP_MENU_ROLE_CLOSE_WINDOW      15u /* focus-scoped: bound to target_window_id at trigger time */
/* 2026-12-20 erratum (PR #321, Claude): standard macOS system submenus & fullscreen toggle */
#define LNV_APP_MENU_ROLE_SERVICES          16u /* SUBMENU only (<=1): NSApp.servicesMenu */
#define LNV_APP_MENU_ROLE_WINDOW_MENU       17u /* SUBMENU only (<=1): NSApp.windowsMenu */
#define LNV_APP_MENU_ROLE_HELP_MENU         18u /* SUBMENU only (<=1): NSApp.helpMenu */
#define LNV_APP_MENU_ROLE_TOGGLE_FULLSCREEN 19u /* ACTION only, OS handled on macOS: toggleFullScreen: */

typedef struct LnvAppMenuEventData {
    uint64_t menu_epoch;        /* 菜单项创建时绑定的代数（绝不动态读取最新 epoch） */
    uint32_t item_id;           /* 菜单项唯一 ID */
    LnvAppMenuRole role;        /* 语义角色 */
    uint32_t target_window_id;  /* 触发时刻焦点窗口 ID（0u 表示无焦点窗口；用于防滞留编辑/关窗误投） */
    bool checked;               /* CHECKBOX 切换后的状态 */
} LnvAppMenuEventData;

/* platform.h */
typedef uint32_t LnvAppMenuItemKind;
#define LNV_APP_MENU_ITEM_ACTION    0u
#define LNV_APP_MENU_ITEM_CHECKBOX  1u
#define LNV_APP_MENU_ITEM_SUBMENU   2u
#define LNV_APP_MENU_ITEM_SEPARATOR 3u

#define LNV_APP_MENU_MAX_TOP_MENUS   32u
#define LNV_APP_MENU_MAX_DEPTH       8u
#define LNV_APP_MENU_MAX_ITEMS       512u
#define LNV_APP_MENU_MAX_LABEL_BYTES 256u

typedef struct LnvAppMenuShortcut {
    LnvKey key;                 /* LNV_KEY_UNKNOWN (0u) = 无快捷键 */
    LnvKeyMods mods;            /* 非功能键须含 SUPER/CTRL/ALT 至少其一（防劫持 IME） */
} LnvAppMenuShortcut;

typedef struct LnvAppMenuItem {
    uint32_t item_id;           /* 非 0 且全树唯一（SEPARATOR 与 OS 直连默认角色允许 0） */
    LnvAppMenuItemKind kind;
    LnvAppMenuRole role;        /* 默认 LNV_APP_MENU_ROLE_NONE (0u) */
    const char *label_utf8;     /* SEPARATOR 为 NULL；其余为非空合法 UTF-8，<= 256 字节 */
    LnvAppMenuShortcut shortcut;/* { LNV_KEY_UNKNOWN, 0u } = 无快捷键 */
    bool enabled;
    bool checked;               /* 仅 CHECKBOX 有效 */
    const struct LnvAppMenuItem *submenu_items;
    uint32_t submenu_count;
} LnvAppMenuItem;

/**
 * Atomically replace (`top_menus != NULL`) or reset to default (`top_menus == NULL && count == 0`)
 * the application-global native menu bar (macOS NSMenu / host callback).
 * Validates entire tree (limits, UTF-8, unique item_id, unique shortcut, IME-safe modifiers) before
 * mutating; previous menu and menu_epoch remain intact on any failure.
 * @thread platform-thread
 * @ownership Borrows `platform` and `top_menus` (deep-copied before return); writes optional `*out_menu_epoch`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY,
 *         LNV_ERR_UNSUPPORTED (non-macOS / host without hook), LNV_ERR_IO, or LNV_ERR_WRONG_THREAD.
 *         On error `*out_menu_epoch` is untouched.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_set_app_menu(LnvPlatform *platform,
                                            const LnvAppMenuItem *top_menus, uint32_t count,
                                            uint64_t *out_menu_epoch);

/**
 * Return the current monotonic app-menu epoch (incremented on every successful `set_app_menu`).
 * @thread platform-thread
 * @ownership Borrows `platform`.
 * @return Current epoch (>= 1 after first set_app_menu), or `0u` on NULL, wrong thread, or unsupported.
 * @stability experimental
 */
LNV_API uint64_t  lnv_platform_app_menu_epoch(const LnvPlatform *platform);

/**
 * Incrementally update enabled/checked state of a single item without rebuilding the menu tree or
 * advancing `menu_epoch`. Deferred cleanly if currently inside OS menu tracking.
 * @thread platform-thread
 * @ownership Borrows `platform`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL or item_id == 0), LNV_ERR_NOT_FOUND,
 *         LNV_ERR_UNSUPPORTED, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_app_menu_set_item_state(LnvPlatform *platform, uint32_t item_id,
                                                       bool enabled, bool checked);
```

---

## 8. 运行时 UI 检查器与调试叠加层（`Lunivect::Inspect`，`T5-DEV-01`）

> 2026-12-26 负责人决定（`docs/decisions/2026-12-26-software-features-out-of-1.0.md`）：1.0 只做这一节的快照，把界面的结构和位置导出成文字；叠加层和运行时检查器不进 1.0，设计留着。

### 8.0 1.0 里做的部分（Claude，2026-12-28，和下面不一样的以这里为准）

给测试和 AI 用：不看截图就知道界面上有什么、在哪里。

```c
/* include/lunivect/inspect.h, @stability experimental */
#define LNV_INSPECT_SNAP_BOUNDS     0x01u
#define LNV_INSPECT_SNAP_PROPERTIES 0x02u  /* those that are set: by the application, a binding, a style or an animation, not defaults */
#define LNV_INSPECT_SNAP_SEMANTICS  0x04u
#define LNV_INSPECT_SNAP_HIDDEN     0x08u
#define LNV_INSPECT_SNAP_JSON       0x10u  /* else text, one line per node */

LNV_API LnvResult lnv_inspect_snapshot(const LnvUi *ui, LnvViewportId viewport, LnvNode root,
                                       const LnvInspectSnapshotOpts *opts, LnvStrBuf *out);
```

- 没有 `LnvInspector` 对象：它的状态都是叠加层要的。`root` 为 0 是整个视口，连同开着的弹出层。`opts` 为 `NULL` 是默认值。
- `LnvInspectSnapshotOpts`、三个上限、脱敏、超限时的约定照 §8.1、§8.2；`pretty` 只管 JSON。
- JSON：根是 `{ "viewport", "truncated", "truncate_reason", "children" }`，每个节点是 `{ "class", "name", "label", "value", "bounds": [x, y, w, h], "states": [...], "properties": { … }, "children": [...] }`，没有的不写。
- 文字格式给人和 AI 看，默认用它，因为短得多。一个节点一行，每深一层缩进两格，字段按固定的次序，没有的不写：

  ```text
  Column #root 0,0 640x420
    Button #save "保存" 16,8 80x28 focused default
    TextField #name = "Lunivect" 104,8 200x28
    ListView #files 16,48 608x300 rows=1200 visible=0-11
      ListItem "a.txt" 16,48 608x24 selected
  ```

  次序：类名，`#名字`，`"读屏的名字"`，`= "值"`，位置（窗口里的 DIP，保留一位小数，整数不写小数点），大小，状态（读屏的状态名，按 `LNV_SEM_FLAG_*` 的次序），控件自己的数。引号里的字按 JSON 转义，超过 80 个字素簇的截断加 `…`。控件自己画出来的部分（表格的格子、停靠空间的标签）没有节点，用读屏的虚拟孩子列出来，没有 `#名字`。
- 只读：`const LnvUi *`，不触发排版、不改脏位。在回调和绘制里也能调用。界面还没有排过版时返回 `LNV_ERR_PRECONDITION`。
- 构建开关 `LNV_ENABLE_INSPECT` 照 §8.1，但 `Release` 里也默认 `ON`：它是单独的静态库 `Lunivect::Inspect`，不调用就不链接，关着反而让 AI 在发行版上用不了。威胁模型 T12 防的是监听端口和叠加层，这两样都没有；密码照样脱敏。
- 代价：库不超过 8 KB，`Lunivect::UI` 最多多 0.3 KB。10,000 个节点不超过 20 毫秒。
- 测试：每个内建控件一行的参考文字（一个文件，全部控件），密码不出现（用例直接在整个输出里搜），三个上限，分配失败时 `out` 不变，JSON 能被 `lnv_json_*` 读回来，随机的界面不崩。

叠加层、检查和运行时检查器不进 1.0，下面的设计留着。

### 8.1 模块定位、编译期裁剪、多视口构建依赖与数据安全边界

- **模块目标与依赖**：`Lunivect::Inspect`（`include/lunivect/inspect.h`，`src/inspect/`），在 `tools/checks/modules.json` 中已定义 `"inspect": { "target": "Lunivect::Inspect", "deps": ["ui"] }`。**绝不依赖 `platform` 或 `app`**，同时适用于 Standalone 与 Embedded。
- **对尚未落地的 `RFC-0023` §2.7.1 `LnvViewportId` 的构建依赖**：
  - 当前 `include/lunivect/ui.h` 尚未落盘 `LnvViewportId` / `LNV_VIEWPORT_MAIN`（计划随 `T5-UI-07` Step 3 落地）。
  - **构建解耦契约**：`T5-DEV-01` 依赖 `include/lunivect/ui.h` 提供 `typedef uint64_t LnvViewportId;` 与 `#define LNV_VIEWPORT_MAIN 0ull`（来自已 Accepted 的 `RFC-0023` §2.7.1）。若 `T5-DEV-01` 早于 `T5-UI-07` Step 3 开工，可在 `T5-DEV-01` 首个提交中先向 `ui.h` 补入这两个已定案基础定义（仅主视口 `LNV_VIEWPORT_MAIN` 有效，其他非零 `viewport` 返回 `LNV_ERR_NOT_FOUND`）；待 `T5-UI-07` Step 3 合入次级视口后，`Inspect` 自动无缝支持多视口，零 ABI 变动、零循环依赖。
- **编译期开关与零链接正反证守卫（威胁模型 T12）**：
  - `LNV_ENABLE_INSPECT`：单配置 `Release`/`MinSizeRel` 默认 **`OFF`**，`Debug`/`RelWithDebInfo` 默认 **`ON`**；多配置生成器下 Release 配置默认编译排除（除非显式 `-DLNV_ENABLE_INSPECT_ALLOW_RELEASE=ON` 并输出 CMake 警告）；
  - `LNV_ENABLE_INSPECT=OFF` 时不编译 `src/inspect/`、不导出任何 `lnv_inspect_*` 符号、`Lunivect::UI` 与 `Lunivect::App` 零新增字段与零运行时分支，配正反证链接守卫测试。
- **只读与零篡改不变量**：
  - `pick_node`、`draw_overlay`、`snapshot_tree_json`、`lint` 全部接受 **`const LnvUi *`**，绝不修改被检 `LnvUi` 的节点属性、脏位、布局缓存、焦点、悬停态或动画时钟。
- **密码与敏感字段脱敏红线（强制，对齐 `LNV_SEM_FLAG_IS_PASSWORD` 与 `RFC-0023` §4）**：
  - 凡带 `LNV_SEM_FLAG_IS_PASSWORD`（`include/lunivect/ui.h:476`）或密码模式的控件节点（如密码态 `TextField`）：
    1. **属性快照（`LNV_INSPECT_SNAP_PROPERTIES`）**：`text` / `value` / `selectedText` 等文本类属性**严禁输出明文**，统一替换为固定脱敏标记 `"[REDACTED]"`（不泄露明文也不泄露真实长度）；
    2. **语义快照（`LNV_INSPECT_SNAP_SEMANTICS`）**：`value` / `text` 统一输出 `"[REDACTED]"` 并标 `"is_password": true`；
    3. **调试叠加层（`LNV_INSPECT_OVERLAY_SEMANTICS` / `BOX_MODEL`）**：角标仅绘制角色与可访问标签名及 `"[password]"`，**绝不绘制密码文本**；
    4. **Lint 诊断消息（`LnvInspectLintIssue::message`）**：只报告控件类型与节点句柄，绝不回显节点文本或密码值。
- **超限合法输出契约（绝不留下半个 JSON 文档）**：
  - `lnv_inspect_snapshot_tree_json` 全程先序列化到内部临时 `LnvStrBuf`，**校验完整后再一次性追加至调用方 `out_json`**：
    1. 触发 `max_depth` 或 `max_nodes` 上限时：停止展开更深/后续节点，正常闭合所有 JSON 数组与对象，在根对象写入 `"truncated": true` 与 `"truncate_reason": "max_depth" | "max_nodes"`，确保输出为**100% 合法可解析的完整 JSON**，追加至 `out_json` 并返回 `LNV_OK`；
    2. 触发 `max_bytes` 字节上限或 OOM 时：直接丢弃内部临时缓冲，**保持调用方 `out_json` 原样不变（长度与既有内容逐字节无损）**，返回 `LNV_ERR_LIMIT_EXCEEDED` 或 `LNV_ERR_OUT_OF_MEMORY`。
- **网络与 IPC 安全红线（T12，OQ-4 原则同意方案 A）**：
  - 绝不监听任何 TCP/UDP/HTTP/WebSocket 网络端口；1.0 `T5-DEV-01` 仅交付进程内 C API、叠加层、快照与 Lint；本地 IPC（命名管道/Unix 域套接字 `0600` + 256 位随机令牌）留 1.x `lunivect inspect` CLI。

### 8.2 公共 C API（`include/lunivect/inspect.h`，`@stability experimental`）

```c
#ifndef LUNIVECT_INSPECT_H
#define LUNIVECT_INSPECT_H

#include "lunivect/ui.h"

LNV_EXTERN_C_BEGIN

typedef struct LnvInspector LnvInspector;

typedef uint32_t LnvInspectOverlayFlags;
#define LNV_INSPECT_OVERLAY_NONE       0u
#define LNV_INSPECT_OVERLAY_BOUNDS     0x01u /* 所有可见节点边界框 */
#define LNV_INSPECT_OVERLAY_BOX_MODEL  0x02u /* 选中节点的 margin/border/padding/content 分色盒模型 */
#define LNV_INSPECT_OVERLAY_CLIP       0x04u /* 裁剪区域边框 */
#define LNV_INSPECT_OVERLAY_DIRTY      0x08u /* 本帧脏布局/重绘区高亮（带短时衰减） */
#define LNV_INSPECT_OVERLAY_FOCUS      0x10u /* 当前焦点节点与焦点祖先链高亮 */
#define LNV_INSPECT_OVERLAY_SEMANTICS  0x20u /* 语义角色与可访问名称角标（密码字段脱敏） */
#define LNV_INSPECT_OVERLAY_PERF_HUD   0x40u /* 实时 FPS / 帧时间 P50/P95 / 节点数 / Render2D 批次 / 内存 HUD */

typedef struct LnvInspectDesc {
    uint32_t size;                     /* = sizeof(LnvInspectDesc) */
    LnvInspectOverlayFlags flags;      /* 默认 LNV_INSPECT_OVERLAY_NONE (0u) */
    uint32_t perf_history_frames;      /* 默认 120u；0 = 120，最大 1024 */
} LnvInspectDesc;

LNV_INLINE LnvInspectDesc lnv_inspect_desc_default(void);

typedef struct LnvInspectFrameSample {
    uint32_t size;                     /* = sizeof(LnvInspectFrameSample) */
    double frame_time_ms;              /* 默认 0.0；本帧总耗时（ms，须有限且 >= 0） */
    double ui_update_ms;               /* 默认 -1.0；可选 UI update 耗时（ms，< 0 表示未知） */
    LnvRender2DStats render2d;         /* 默认全 0；来自 lnv_render2d_stats */
    bool has_alloc_stats;              /* 默认 false */
    LnvAllocStats alloc;               /* 默认全 0；可选来自 LnvTrackingAllocator */
} LnvInspectFrameSample;

/* 默认值：size = sizeof(LnvInspectFrameSample)，frame_time_ms = 0.0，ui_update_ms = -1.0，其余全 0 / false。 */
LNV_INLINE LnvInspectFrameSample lnv_inspect_frame_sample_default(void);

typedef uint32_t LnvInspectSnapshotFlags;
#define LNV_INSPECT_SNAP_BOUNDS     0x01u /* 包含 window_bounds / local_bounds / box_model */
#define LNV_INSPECT_SNAP_PROPERTIES 0x02u /* 包含显式/已计算样式与控件属性（密码字段脱敏） */
#define LNV_INSPECT_SNAP_SEMANTICS  0x04u /* 包含 role / accessible_name / states（密码字段脱敏） */
#define LNV_INSPECT_SNAP_HIDDEN     0x08u /* 包含 visibility != visible 的节点 */

#define LNV_INSPECT_MAX_SNAPSHOT_DEPTH 256u
#define LNV_INSPECT_MAX_SNAPSHOT_NODES 200000u
#define LNV_INSPECT_MAX_SNAPSHOT_BYTES (32u * 1024u * 1024u)

typedef struct LnvInspectSnapshotOpts {
    uint32_t size;                     /* = sizeof(LnvInspectSnapshotOpts) */
    LnvInspectSnapshotFlags flags;     /* 默认 LNV_INSPECT_SNAP_BOUNDS | LNV_INSPECT_SNAP_SEMANTICS */
    uint32_t max_depth;                /* 默认 256u；0 = 256，钳制到 LNV_INSPECT_MAX_SNAPSHOT_DEPTH */
    uint32_t max_nodes;                /* 默认 200000u；0 = 200000，钳制到 LNV_INSPECT_MAX_SNAPSHOT_NODES */
    size_t max_bytes;                  /* 默认 32 MiB；0 = 32 MiB，钳制到 LNV_INSPECT_MAX_SNAPSHOT_BYTES */
    bool pretty;                       /* 默认 false；true 缩进格式化，false 紧凑单行 */
} LnvInspectSnapshotOpts;

/* 默认值：size = sizeof(LnvInspectSnapshotOpts)，flags = BOUNDS | SEMANTICS，max_depth = 256，
 * max_nodes = 200000，max_bytes = 32 MiB，pretty = false。 */
LNV_INLINE LnvInspectSnapshotOpts lnv_inspect_snapshot_opts_default(void);

typedef uint32_t LnvInspectLintKind;
#define LNV_INSPECT_LINT_CLIPPED_OVERFLOW   1u /* 子内容超出父容器裁剪区 */
#define LNV_INSPECT_LINT_ZERO_SIZE_VISIBLE  2u /* 可见节点宽或高为 0 */
#define LNV_INSPECT_LINT_MISSING_A11Y_NAME  3u /* 可交互语义节点缺少非空可访问名称 */
#define LNV_INSPECT_LINT_SMALL_TOUCH_TARGET 4u /* 可交互节点尺寸小于 24x24 DIP（桌面）/ 44x44 DIP */

typedef struct LnvInspectLintIssue {
    LnvNode node;
    LnvInspectLintKind kind;
    LnvRect bounds_dip;
    char message[128];                 /* 仅含控件类与诊断描述，绝不包含用户文本或密码 */
} LnvInspectLintIssue;

/**
 * Create a runtime UI inspector instance (`desc == NULL` uses defaults).
 * @thread owner-thread of `ctx`
 * @ownership Caller owns `*out_inspector` (NULL on error); destroy with lnv_inspect_destroy before `ctx`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_inspect_create(LnvContext *ctx, const LnvInspectDesc *desc,
                                     LnvInspector **out_inspector);

/**
 * Destroy an inspector instance. Accepts NULL.
 * @thread owner-thread of `ctx`
 * @ownership Consumes `inspector`.
 * @stability experimental
 */
LNV_API void      lnv_inspect_destroy(LnvInspector *inspector);

/**
 * Set overlay visualization flags.
 * @thread owner-thread of `ctx`
 * @ownership Borrows `inspector`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_inspect_set_flags(LnvInspector *inspector, LnvInspectOverlayFlags flags);

/**
 * Return current overlay flags (`LNV_INSPECT_OVERLAY_NONE` on NULL or wrong thread).
 * @thread owner-thread of `ctx`
 * @ownership Borrows `inspector`.
 * @stability experimental
 */
LNV_API LnvInspectOverlayFlags lnv_inspect_flags(const LnvInspector *inspector);

/**
 * Set or clear (`{0}`) the node highlighted by BOX_MODEL overlay.
 * @thread owner-thread of `ctx`
 * @ownership Borrows `inspector` (stores weak handle only; stale handles are safely ignored on draw).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_inspect_set_selected_node(LnvInspector *inspector, LnvNode node);

/**
 * Return currently selected node handle (`{0}` on NULL, wrong thread, or none selected).
 * @thread owner-thread of `ctx`
 * @ownership Borrows `inspector`.
 * @stability experimental
 */
LNV_API LnvNode   lnv_inspect_selected_node(const LnvInspector *inspector);

/**
 * Read-only hit pick at `point_dip` in `viewport` without mutating hover or focus state of `ui`.
 * @thread owner-thread of `ui` (must share owner thread with `inspector`)
 * @ownership Borrows `inspector` and `ui`; writes `*out_node` (`{0}` when unhit or on error).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL or non-finite point), LNV_ERR_NOT_FOUND (unknown viewport),
 *         or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_inspect_pick_node(const LnvInspector *inspector, const LnvUi *ui,
                                        LnvViewportId viewport, LnvVec2 point_dip,
                                        LnvNode *out_node);

/**
 * Push one frame performance sample into the inspector HUD ring buffer.
 * @thread owner-thread of `ctx`
 * @ownership Borrows `inspector` and `sample`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL, bad size, negative/non-finite frame_time_ms),
 *         or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_inspect_record_frame_stats(LnvInspector *inspector,
                                                 const LnvInspectFrameSample *sample);

/**
 * Draw active debug overlays onto `canvas` after `lnv_ui_draw_viewport`. Strictly read-only on `ui`;
 * redacts password fields.
 * @thread owner-thread of `ui`
 * @ownership Borrows `inspector`, `ui`, and `canvas`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND (unknown viewport),
 *         LNV_ERR_PRECONDITION (outside canvas frame), or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_inspect_draw_overlay(LnvInspector *inspector, const LnvUi *ui,
                                           LnvViewportId viewport, LnvCanvas *canvas);

/**
 * Export a deterministic, password-redacted JSON tree snapshot of `viewport` into `out_json` (`opts == NULL`
 * uses defaults). Depth/node limits produce valid JSON with `"truncated": true`; byte-limit or OOM leaves
 * `out_json` completely unchanged.
 * @thread owner-thread of `ui`
 * @ownership Borrows `inspector`, `ui`, and `opts`; appends valid JSON to `out_json` only on LNV_OK.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND (unknown viewport),
 *         LNV_ERR_LIMIT_EXCEEDED (exceeds max_bytes; `out_json` untouched), LNV_ERR_OUT_OF_MEMORY,
 *         or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_inspect_snapshot_tree_json(const LnvInspector *inspector, const LnvUi *ui,
                                                 LnvViewportId viewport,
                                                 const LnvInspectSnapshotOpts *opts,
                                                 LnvStrBuf *out_json);

/**
 * Run read-only layout and accessibility lint on `viewport`. Writes up to `max_issues` entries into
 * `out_issues` (may be NULL when `max_issues == 0`) and total issue count into optional `*out_total`.
 * @thread owner-thread of `ui`
 * @ownership Borrows `inspector` and `ui`; writes caller buffer `out_issues` and `*out_total`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND (unknown viewport),
 *         LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD. On error `*out_total` is untouched.
 * @stability experimental
 */
LNV_API LnvResult lnv_inspect_lint(const LnvInspector *inspector, const LnvUi *ui,
                                   LnvViewportId viewport,
                                   LnvInspectLintIssue *out_issues, uint32_t max_issues,
                                   uint32_t *out_total);

LNV_EXTERN_C_END

#endif /* LUNIVECT_INSPECT_H */
```

- **Gallery 集成**：`apps/gallery/` 在 `LNV_ENABLE_INSPECT=ON` 时绑定快捷键（如 `Ctrl+Shift+I` / `F12`）一键切换叠加层与鼠标拾取盒模型显示，并在 `LNV_ENABLE_INSPECT=OFF` 下零条件编译错误、零链接 `Lunivect::Inspect`。

---

## 9. 开放问题（Open Questions — 已全部定案，待 §7 复审后整份转 `Accepted`）

| 编号 | 议题 | 方案 A | 方案 B | 定案结论（2026-12-19） |
|---|---|---|---|---|
| **OQ-1** | **macOS 原生全局 `NSMenu` 是否提前至 1.0？**（§7） | 1.0 保持统一窗口内 `MenuBar`，全局 `NSMenu` 延后至 1.1。 | 提前至 1.0 `T5-PLAT-01`，新增声明式 `lnv_platform_set_app_menu` → macOS `NSMenu` 桥（非 macOS 诚实降级 `UNSUPPORTED`）。 | **选 B（负责人决定，记入 `DECISIONS.md`，已定案 Accepted）** |
| **OQ-2** | **剪贴板图片便捷封装与 `platform -> image` 模块边**（§3.2） | `Platform` 仅保留完整 BMP（`image/bmp`）RGBA8 便捷函数（配 `fuzz_clipboard_bmp`），不新增 `platform -> image` 边；PNG 走 `get_data("image/png")` + `Lunivect::Image`。 | 新增可选边 `platform -> image`（需另立 ADR）。 | **选 A**（GPT/Codex，2026-12-19） |
| **OQ-3** | **多格式剪贴板与对外拖放的 1.0 载荷提供模式**（§3.1、§4.2） | 1.0 统一发起时有界深拷贝快照（上限 64 MiB），无外部延迟提供回调；1.x 按需增量增加 provider 接口。 | 1.0 同时提供延迟回调型 provider。 | **选 A**（GPT/Codex，2026-12-19）。**被 `RFC-0040` 取代（2026-12-24）**：1.0 就提供延迟回调 `LnvDataOffer`，立即复制的接口保留 |
| **OQ-4** | **`T5-DEV-01`（1.0 `Lunivect::Inspect`）是否包含本地 IPC 服务？**（§8.1） | 1.0 仅交付进程内 C API、调试叠加层、JSON 快照与 Lint；本地 IPC 随 1.x `lunivect inspect` CLI 交付。 | 1.0 即内置仅本地 + 随机令牌的 IPC 服务端。 | **选 A**（GPT/Codex，2026-12-19） |

---

## 10. 测试、Fuzz 与 ABI 验证计划

1. **多窗口元数据、混合 DPI 与跨窗 IME（`tests/platform/`、`tests/app/`）**：
   - `host` 与 `sdl3` 后端覆盖 `min/max_size`、`always_on_top`、`parent/modal`（含防环与先销毁父窗防悬空）、图标尺寸/溢出边界、Wayland `get/set_position` 与 `client<->desktop` 返回 `LNV_ERR_UNSUPPORTED`；
   - **既有 `LNV_EVENT_WINDOW_MOVED` DIP 兼容性测试**：验证 `WINDOW_MOVED` 仍输出 DIP 坐标不回归；
   - **混合 DPI 与舍入/误差测试**：构造 100% + 150% + 200% 及**负坐标左置副屏**虚拟桌面布局，验证 `LnvDisplayInfoEx` 拓扑不重叠、`NaN`/`Inf` 返回 `INVALID_ARGUMENT`、越 `INT32` 边界返回 `OVERFLOW`、负坐标 `llround` 对称舍入、`client_to_desktop` → `desktop_to_client` 往返误差 `<= 0.5f / coord_scale + 1e-4f` DIP；
   - **跨窗 IME 状态机与时序回归（全平台 CI 可跑）**：覆盖 ① A 失焦前已入队的 `TEXT_INPUT` 正常送达 A；② A 失焦后迟到的 `TEXT_INPUT` 与 `TEXT_EDITING`（队列内与翻译期）均丢弃、绝不串入 B；③ **快速 `A → B → A` 时序回归**：A 重新启用新 IME 会话后，队列中旧 `ime_epoch` 的非空 `TEXT_EDITING`/`TEXT_INPUT` 以及翻译期早于 `text_input_started_ns` 的旧事件仅被丢弃、**绝不调用 `SDL_StopTextInput` 关闭 A 的新会话**，随后向 A 发送新组合（`TEXT_EDITING`）与新提交（`TEXT_INPUT`）均正常生效；④ 组合中销毁窗口清理队列无 UAF；⑤ 组合中 `SCALE_CHANGED` 重算 `caret` 区域且不重入泵事件；⑥ 验证 `LnvApp` 仅通过公共 `LnvEvent` 路由（不访问 `platform_internal.h` 私有字段）。
2. **多格式 MIME 剪贴板与对外拖放（`tests/platform/`、`tests/fuzz/`）**：
   - 剪贴板：验证带参数 MIME（`text/plain;charset=utf-8`）、非法字符与重复 MIME 拒绝、`list_formats` 256 条/32 KiB 上限与去重、写路径与 `host` 读路径 64 MiB 拦截；
   - **BMP vs 裸 DIB 与三桌面互通计划**：单元测试覆盖 24bpp/32bpp `BI_RGB`/`BI_BITFIELDS`、自底向上与自顶向下（含 `INT32_MIN`）、步长溢出、全 0 Alpha 提升、拒绝裸无文件头 DIB；新增 **`fuzz_clipboard_bmp`**（纳入 `ci.yml` 与 `run_campaign.py`）；人工/实机互通验收（并入 `TR-VAL-01`）验证 Windows（画图/截图工具 `CF_DIB`/`CF_DIBV5` ↔ `image/bmp`）、Linux（`xclip`/`wl-copy` `image/bmp` 与 `image/png` 降级）与 macOS（`com.microsoft.bmp` 往返与 `public.png` 经 `get_data("image/png")` + `Lunivect::Image` 互通）；
   - **对外拖放并发与时序验收（ASan + TSan）**：① 调用方释放入参后零 UAF、Windows STA/MTA 检查与 `in_drag_modal` 防重入；② **取消与自然完成竞态**：同时触发 `lnv_platform_cancel_drag` 与后台/OS 自然完成通知，验证平台线程串行裁决、`LNV_EVENT_DRAG_OUT_COMPLETE`（`ev.window_id == 0u`，匹配 `drag_id`）严格交付一次；③ **销毁源窗口不吞掉完成通知**：覆盖“拖拽进行中销毁源窗”以及“完成事件已入队但尚未 `poll_event` 时销毁源窗”两条路径，断言 `LNV_EVENT_DRAG_OUT_COMPLETE`（`window_id == 0u`、`drag_id` 匹配）均正常送达、不被 `platform.c:514` 清掉；④ **后台并发读取与退出时序（TSan）**：后台线程高频执行“加锁复制载荷到独立 OS 缓冲 → 解锁 → 在锁外模拟阻塞消费该独立缓冲”，同时平台线程执行 `lnv_platform_destroy` 解绑并释放 `LnvDragPayload_`，验证 TSan/ASan 零数据竞争、无死锁、解锁后零访问已解绑载荷、`platform->allocator` 在平台线程全量归还（`live_allocs == 0`）且退出后不再交付完成事件。
3. **系统托盘、macOS 原生全局菜单栏（`NSMenu`）与系统偏好/Locale（`tests/platform/`、`tests/app/`）**：
   - 托盘：验证菜单深度/总数/字节上限、重复 `item_id` 跨子菜单拒绝、**`set_menu`/`set_icon`/`set_tooltip` 失败后旧状态 100% 原子保留**、调用方立即释放入参无 UAF、点击入队 `LNV_EVENT_TRAY_ACTIVATED`；
   - **原生全局菜单栏（CI 自动化与真机交互验收严格分开标注）**：
     - **跨平台自动化 CI（`host` 后端，Win/Linux/macOS 全跑）**：线程归属检查、`sizeof(LnvEvent)` ABI 锁定、深拷贝与深度/条目/字节上限、重复 `item_id` 与**重复快捷键**拒绝、无修饰键（IME 不安全）快捷键拒绝、失败后旧菜单与 `menu_epoch` 原子保旧、`host` 传入同一 `menu_epoch` 绑定与过期动作丢弃、`set_item_state` 不递增 `menu_epoch` 但禁用项迟到点击丢弃、0 窗口下由 `lnv_platform_poll_event`/`lnv_platform_wait_event` 或 `lnv_app_poll` 正常送达应用级菜单动作（同时验证 `lnv_app_run` 保持 0 窗口立即返回）、**焦点目标切换/销毁与同窗口文档切换回归**（① 窗口 A 触发编辑/关窗菜单动作并入队后，在消费前将焦点切至窗口 B 或销毁窗口 A，断言滞留命令**绝不**投递给窗口 B 且无 UAF；② 同一窗口内焦点/编辑文档由 A 切至 B 后，消费先前入队的旧剪切/粘贴等编辑命令时按内部焦点/编辑目标版本校验直接丢弃，**绝不作用到 B**）、销毁焦点窗口不吞掉 `window_id == 0u` 的应用级菜单事件、以及**命令严格单次分派**（不出现 `KEY_DOWN` + `APP_MENU_ACTIVATED` 或 `QUIT_REQUESTED` + `APP_MENU_ACTIVATED` 双重触发）；
     - **macOS 无头 CI（`macos-clang-debug`）**：真实 Cocoa `NSMenu` 创建与层级/标题/`keyEquivalent`/启用勾选态探针核对、**经由真实事件链的按键去重测试**（向 `[NSApp sendEvent:]` 投递真实 `NSEvent` `keyDown` 并经 `lnv_platform_poll_event` / `lnv_platform_wait_event` 驱动的内部事件泵消费，而非仅单独调 `performActionForItemAtIndex:`：验证启用快捷键仅交付 1 条 `APP_MENU_ACTIVATED` 且 0 条 `KEY_DOWN`、禁用快捷键 0 条 `APP_MENU_ACTIVATED` 且保留 1 条 `KEY_DOWN`、非菜单按键及 IME 输入完整保留）、嵌套菜单跟踪期（`in_menu_tracking` 多次 `menuWillOpen:`/`menuDidClose:` 计数归零）替换与状态更新延迟冲刷及旧 `NSMenuItem` 绑定旧 `item_epoch` 触发后被过期过滤、0 窗口下 `lnv_platform_poll_event`/`lnv_platform_wait_event` 与 `lnv_app_poll` 存活、`lnv_platform_destroy` 恢复默认菜单且 `live_allocs == 0`、以及 `caps_ex.app_menu == true`（Windows/Linux 断言 `false` 且返回 `UNSUPPORTED`）；
     - **macOS 真机交互验收（单独标注，并入 `TR-VAL-01`，与 CI 状态严格区分）**：真实屏幕顶部菜单栏展开点击跟踪、中文/日文真实 IME 组合期间 `Cmd` 快捷键优先级、多窗口切换实时更新、0 窗口点击 Dock 恢复；若无 Apple Silicon Mac 硬件，在 `feature-matrix.md` 与 Release Notes 中按 `AGENTS.md` §6 诚实标注“已通过 macOS CI Cocoa `NSMenu` 自动化测试，未在 macOS 真机交互验收”；
   - Locale/方向：静态断言 `LNV_LOCALE_DIRECTION_{AUTO,LTR,RTL} == LNV_TEXT_DIRECTION_{AUTO,LTR,RTL}`（`0/1/2`）；**脚本子标签优先测试**覆盖 `ar-Latn`→LTR、`fa-Latn`→LTR、`ug-Latn`→LTR、`sd-Deva`→LTR、`pa-Guru`→LTR、`ku-Latn`→LTR、`ku-Arab`→RTL、`az-Arab`→RTL、`pa-Arab`→RTL、`he-IL`→RTL、`ar`→RTL、畸形/空/`NULL`→LTR；`LnvApp` 通过 `host` 回调测试高对比度/减少动画/强调色/RTL 联动。
4. **运行时检查器 `Lunivect::Inspect`（`tests/inspect/`、`tests/golden/`）**：
   - 只读不变量测试：`pick_node`、`draw_overlay`、`snapshot_tree_json`、`lint` 前后断言 `LnvUi` 全部节点布局矩形、脏位与焦点零变化；
   - **密码脱敏哨兵回归**：向密码态 `TextField` 写入唯一哨兵明文（如 `"LNV_SENTINEL_PW_987654"`），分别执行全标志 `snapshot_tree_json`、`lint` 与 `draw_overlay`（校验叠加层文本输出），断言哨兵明文在所有输出中**零出现**且快照含 `"[REDACTED]"` 与 `"is_password": true`；
   - **超限合法输出回归**：① `max_depth`/`max_nodes` 触发截断时，由 `core_json_internal` 回读验证 JSON 合法且根对象含 `"truncated": true`；② 小 `max_bytes` 触发 `LNV_ERR_LIMIT_EXCEEDED` 时，验证 `out_json` 既有内容与长度逐字节无损；
   - 四后端（D3D11 / D3D12 / Vulkan / Metal）叠加层 Golden（Metal 参考图取自 macOS CI 真实制品）与 `LNV_ENABLE_INSPECT=OFF` 零链接正反证守卫。
5. **ABI 门禁**：
   - `T5-PLAT-01` 与 `T5-DEV-01` 实现合入时须通过 `test_abi_layout.c`（锁定 `sizeof(LnvEvent)`、`LNV_PLATFORM_HOST_SERVICES_SIZE_1_0`、`LnvPlatformCaps`、`LnvDisplayInfo` 与 `LNV_EVENT_WINDOW_MOVED` 语义零变动）与 `tools/checks/check_abi.py`；
   - 本 RFC 文档 PR 阶段通过 `python tools/checks/check_repo.py`。
