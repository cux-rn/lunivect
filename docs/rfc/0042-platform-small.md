# RFC-0042 · 托盘图标的点击、全局热键、嵌入原生子窗口、按语言排序

- **状态**：Accepted（2026-12-26，Claude；`docs/decisions/2026-12-26-rfc-0042-platform-small.md`）
- **任务**：`T5-REF-07`、`T5-PAR-10`
- **关联文档**：`docs/api/01-c-api-conventions.md`、`docs/architecture/08-threading.md`、`RFC-0018`（原始输入）、`RFC-0026` §2.2、§5（桌面坐标、托盘）、`RFC-0031`（媒体键、共用的 D-Bus 线程）、`RFC-0032`（窗口提到前台）、`RFC-0039` §5.3（自然排序）、`KI-1096`
- **修改已有决定**：`RFC-0026` §5 里 Linux 的 `caps_ex.tray`（§4.4）；`docs/decisions/2026-12-23-base-only-scope.md` 里“嵌入子窗口留在 1.0”改为 1.0 不做（§6）

标着“实测”的是 2026-12-26 用控制台小程序测的：Windows 11（10.0.26300）和 WSL 里的 Ubuntu 24.04（glibc 2.39）。没有在本机注册热键、没有加托盘图标。“SDL”指 `third_party/SDL3`（3.4.22），“SDL 3.5.2”指上游的预览版 [`preview-3.5.2`](https://github.com/libsdl-org/SDL/tree/preview-3.5.2)。标着“没有核实”的只是推断，汇总在 §12.3。

---

## 1. 结论

| 项目 | 1.0 做不做 | 怎么做 |
|---|---|---|
| 托盘图标的点击 | 做 | 等 SDL 3.6.0 正式版，用它的回调。左键、双击、右键、中键，图标的位置。不做滚轮 |
| 全局热键 | 做 | 单独的 `hotkeys.h`，一次给出整张表。Windows、macOS、X11 直接注册，Wayland 走 portal |
| 嵌入第三方原生子窗口 | **不做** | 需要它的软件大多已经移出 1.0；现有接口够应用自己接；以后加不用改现有接口 |
| 按语言排序 | 做 | 单独的 `collate.h`，用系统的函数。大量数据先算键再排，给出次序和名次 |

## 2. 现状

| 能力 | 仓库里已有 | 缺什么 |
|---|---|---|
| 托盘 | 图标、提示、菜单，`LNV_EVENT_TRAY_ACTIVATED`（点了菜单项） | 点图标没有事件；Windows 上左键和右键都弹菜单（`SDL_tray.c:122`）；不知道图标在哪里 |
| 后台按键 | `RFC-0018` 的原始输入，Windows 上失去焦点也收 | 它收的是所有按键，不拦截，也不知道有没有冲突；别的系统只在有焦点时收 |
| 原生子窗口 | `lnv_platform_window_native_surface`、`lnv_node_window_bounds` | 没有封装 |
| 排序 | `lnv_str_cmp_natural`，按码位 | “张”排在“李”前面，和系统的文件管理器相反 |

## 3. 共同的前提

### 3.1 应用标识提前给

`LnvPlatformDesc` 和 `LnvAppDesc` 末尾各加一个字段：

```c
    const char *app_id;   /* optional, copied: as in LnvSingleInstanceDesc ("com.example.player"). Linux: the name of the
                           * .desktop file; without it a Wayland desktop may refuse global hotkeys. Not used elsewhere. */
```

`LnvAppDesc::app_id` 为 NULL 时用 `single_instance->app_id`。格式不对返回 `LNV_ERR_INVALID_ARGUMENT`。

必须在创建平台时给，不能等到注册热键时：

- 不在沙箱里的程序要先用 [`Registry.Register`](https://flatpak.github.io/xdg-desktop-portal/docs/doc-org.freedesktop.host.portal.Registry.html) 报上标识，而且要在这条 D-Bus 连接的任何 portal 调用**之前**，之后再报会出错。我们全平台共用一条连接（`RFC-0031` §3），它连上后先读系统偏好的 portal（`system_prefs_linux.c:57`）。
- xdg-desktop-portal 从 1.21.0 起[没有有效标识就不给用全局热键](https://github.com/flatpak/xdg-desktop-portal/blob/main/NEWS.md)。

实现：标识交给 `SDL_SetAppMetadata`（已做；SDL 3.5.2 的头文件说，Linux 的托盘要靠它才正常）。D-Bus 线程连上后，有 `app_id` 就先调 `Register`，失败只写一条日志（PR 3）。

### 3.2 新事件

`0x607` 起在远端所有分支上都没有用过。

| 编号 | 事件 | 载荷 |
|---|---|---|
| `0x607` | `LNV_EVENT_TRAY_CLICK` | `LnvTrayClickEventData`，24 字节 |
| `0x608` | `LNV_EVENT_HOTKEY` | `LnvHotkeyEventData`，16 字节 |
| `0x609` | `LNV_EVENT_HOTKEYS_CHANGED` | 无 |

`window_id` 都是 0。`LnvEvent` 仍是 72 字节。

### 3.3 线程、内存、重入

三个事件都走平台的事件队列，和菜单项、媒体键一样。系统的回调里只排队，不调用应用，所以处理事件时可以销毁托盘、换掉或清空热键。排队时内存不足：这一次点击或按键丢掉，写一条日志。

### 3.4 只在 Linux 上要先改的两处

- `dbus_linux_internal.h` 写死了 2 个客户（系统偏好、媒体键），Wayland 的热键是第 3 个（PR 3）。线程和连接仍然只有一个。
- SDL 只留一个 X11 事件钩子（`SDL_x11events.c:236`），原来被 `drag_out_x11.c` 占着。`x11_hook.c` 把它分给两家：按固定次序问，谁返回假，后面的和 SDL 就都看不到这个事件。

## 4. 托盘图标的点击

### 4.1 SDL 给什么

SDL 3.4.22 不给：`SDL_CreateTray` 只有图标和提示两个参数，头文件里唯一的回调属于菜单项。三个平台的源码都没有留口子：

| 平台 | 3.4.22 的做法 | 出处 |
|---|---|---|
| Windows | 左键松开和右键都弹菜单，其余消息丢掉；窗口句柄在不公开的结构里 | `tray/windows/SDL_tray.c:121` |
| macOS | 菜单直接挂在 `NSStatusItem` 上，[这时单击动作不起作用](https://developer.apple.com/documentation/appkit/nsstatusitem/menu) | `tray/cocoa/SDL_tray.m:219` |
| Linux | 载入 GTK 3 和 libappindicator，只用它的 4 个函数，没有点击；不支持提示文字 | `tray/unix/SDL_tray.c:117`、`:356` |

SDL 3.5.2（2026-12-19 发布，将来的 3.6.0）已经有了，[头文件](https://github.com/libsdl-org/SDL/blob/preview-3.5.2/include/SDL3/SDL_tray.h)里标着 3.6.0：

- `SDL_CreateTrayWithProperties`：激活、右键、中键三个回调，带屏幕坐标；
- `SDL_GetTrayIconRect`（Linux 不支持）、`SDL_ShowTrayMenu`（Linux 不支持）；
- Linux 改成自己通过 D-Bus 实现 [StatusNotifierItem](https://specifications.freedesktop.org/status-notifier-item/latest-single/)，不再载入 GTK，提示文字也能用了。

### 4.2 选哪条路

| 办法 | 代价 |
|---|---|
| **等 3.6.0，用它的回调**（建议） | 我们加约 200 行。等的时间不由我们定 |
| 自己写三个平台，不用 SDL 的托盘 | 参照 SDL 3.5.2：Windows 1035 行、macOS 794 行、Linux 1455 行再加菜单协议。SDL 已经写好，只等发布 |
| 在 Windows 上按类名 `SDL_TRAY` 找到 SDL 的窗口再截消息 | 靠内部细节，升级就可能坏；另外两个平台没有办法 |
| 现在就把预览版放进仓库 | 它替换的是整个平台层，不只托盘 |

上一次的节奏是：第一个预览版 2025-10-23，3.4.0 在 2026-01-01（[发布记录](https://github.com/libsdl-org/SDL/releases)）。3.6.0 哪天出没有公布。

### 4.3 接口

加在 `platform.h` 和 `core/event.h`，现有程序的行为不变。

```c
/* platform.h, appended to LnvTrayDesc (default 0) */
    uint32_t flags;             /* LNV_TRAY_CLICK_EVENTS */

/*
 * A left click, or Space or Enter while the icon has the keyboard, queues LNV_EVENT_TRAY_CLICK and does not open the menu.
 * A right click opens the menu; without a menu it queues the event. A middle click queues the event.
 * Without this flag the menu opens as the system does it, and there are no such events.
 */
#define LNV_TRAY_CLICK_EVENTS 0x1u

/* core/event.h */
#define LNV_EVENT_TRAY_CLICK 0x607u

typedef struct LnvTrayClickEventData {
    uint32_t tray_id;
    LnvPointerButton button;    /* LNV_BUTTON_LEFT, LNV_BUTTON_RIGHT, LNV_BUTTON_MIDDLE */
    uint32_t clicks;            /* 1; 2 for the second click of a double click, whose first came as 1 before */
    int32_t x, y;               /* desktop coordinates, if has_position */
    bool has_position;
} LnvTrayClickEventData;        /* 24 B, align 4 */

/* platform.h */
/**
 * Where the icon is on the screen, in the coordinates of lnv_platform_window_set_position: to open a small window next to it.
 * Ask when the click comes: the icon moves when others appear.
 * @thread platform-thread
 * @ownership Borrows `tray`; writes the outputs, each of which may be NULL. After an error they are untouched.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED (Linux: the desktop does not tell),
 *         LNV_ERR_NOT_FOUND (the system does not know a place for the icon now).
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_tray_get_rect(const LnvPlatformTray *tray, int32_t *out_x, int32_t *out_y,
                                             int32_t *out_width, int32_t *out_height);
```

- **双击**：SDL 只报两次激活，次数由我们数：同一个图标、同一个键，间隔不超过系统的双击时间。Windows 上双击会再来一次 `NIN_SELECT`，Qt 为此[专门丢掉第二次](https://github.com/qt/qtbase/blob/dev/src/plugins/platforms/windows/qwindowssystemtrayicon.cpp)。第一次点击立刻送出，不等是不是双击：等的话每次单击都慢半秒。
- **右键的规则**只有这一种三个平台都做得到：Linux 上有菜单时由桌面自己弹，程序收不到右键。
- **弹出小窗**：取图标的矩形和所在显示器的 `usable_*`（`lnv_platform_display_info_ex`），放在图标朝屏幕中间的一侧，再夹进可用区域。写进指南，不另加函数。
- **窗口提到前台**：收到事件后 1 秒内调用 `lnv_platform_window_raise(p, w, NULL)`。Wayland 桌面点击前送来的令牌由 SDL 保存 1 秒，提窗口时自动用上（SDL 3.5.2 的 `SDL_dbustray.c:570`、`SDL_waylandwindow.c:2787`）。
- 销毁托盘时，队列里属于它的点击事件一起删掉，和菜单项的事件一样。

### 4.4 各平台

本节 SDL 的行号是 3.5.2 的。

| 平台 | 左键、双击 | 右键（没有菜单时） | 中键 | 图标的位置 |
|---|---|---|---|---|
| Windows | 支持：`NIN_SELECT`、`NIN_KEYSELECT`（[文档](https://learn.microsoft.com/en-us/windows/win32/api/shellapi/nf-shellapi-shell_notifyiconw)） | 支持：`WM_CONTEXTMENU` | 支持 | 支持：[`Shell_NotifyIconGetRect`](https://learn.microsoft.com/en-us/windows/win32/api/shellapi/nf-shellapi-shell_notifyicongetrect) |
| macOS | 支持：`button` 的动作 | 支持 | 支持：SDL 用事件监视器（`SDL_tray.m:326`、`:174`） | 支持 |
| Linux，KDE 等 | 支持：`Activate`，“通常是左键” | 支持：`ContextMenu` | 支持：`SecondaryActivate` | 不支持，返回 `UNSUPPORTED` |
| Linux，GNOME | 部分支持，要装扩展：有菜单时单击弹菜单，双击才发一次 `Activate`（[扩展的源码](https://github.com/ubuntu/gnome-shell-extension-appindicator/blob/master/indicatorStatusIcon.js)） | 源码里只切换菜单，不发 `ContextMenu` | 支持 | 不支持 |
| Android、iOS | 没有托盘：`lnv_platform_tray_create` 返回 `UNSUPPORTED` | | | |

- Linux 的事件只在 X11 会话里带位置；Wayland 上 `has_position` 为假（`SDL_dbustray.c:461`）。
- 所以应用要把左键做的事也放进菜单（“打开主窗口”），GNOME 用户才容易找到。
- **`caps_ex.tray` 在 Linux 上换含义**：现在查的是有没有 appindicator 库。改成会话里有没有托盘宿主（`StatusNotifierWatcher` 的 `IsStatusNotifierHostRegistered`）。SDL 3.5.2 没有宿主时也报告创建成功，等宿主出现再登记（`SDL_dbustray.c:491` 起）。应用若照样“关闭就缩到托盘”，用户就找不回窗口了。D-Bus 是异步的，刚启动时可能先是假。

### 4.5 不做滚轮

只有 Linux 的协议里有 `Scroll`，SDL 3.5.2 收到后没有往外传（`SDL_dbustray.c:616`）。Qt 的滚轮事件也[只在 X11 上有](https://doc.qt.io/qt-6/qsystemtrayicon.html)。以后要加：事件结构末尾加两个字段，另给一个标志。

## 5. 全局热键

### 5.1 各系统给什么

| | Windows | macOS | X11 | Wayland |
|---|---|---|---|---|
| 函数 | [`RegisterHotKey`](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-registerhotkey) | `RegisterEventHotKey`（Carbon） | [`XGrabKey`](https://www.x.org/releases/current/doc/man/man3/XGrabKey.3.xhtml) | [`GlobalShortcuts` portal](https://flatpak.github.io/xdg-desktop-portal/docs/doc-org.freedesktop.portal.GlobalShortcuts.html) |
| 权限 | 不要 | 普通的键不要（见下） | 不要 | 由桌面决定，多半要用户同意 |
| 别的程序已经占用 | 错误 [1409](https://learn.microsoft.com/en-us/windows/win32/debug/system-error-codes--1300-1699-) | **查不出来**：几个程序可以登记同一个，都会收到 | `BadAccess` | 用户在桌面的对话框里解决，可能换成别的键 |
| 结果什么时候知道 | 立刻 | 立刻 | 立刻（要等服务器回答） | 稍后，可能要等用户 |
| 松开的通知 | 没有 | 有 | 有 | 有 |

- **macOS**：苹果头文件 `CarbonEvents.h` 里 `RegisterEventHotKey` 标着 10.0 起可用，没有弃用标记（看的是 11.3 SDK 的[镜像](https://github.com/phracker/MacOSX-SDKs/blob/master/MacOSX11.3.sdk/System/Library/Frameworks/Carbon.framework/Versions/A/Frameworks/HIToolbox.framework/Versions/A/Headers/CarbonEvents.h)）；常用的 [KeyboardShortcuts](https://github.com/sindresorhus/KeyboardShortcuts) 库也写明苹果没有给替代品。[Electron 的文档](https://www.electronjs.org/docs/latest/api/global-shortcut)只对媒体键要求辅助功能权限。macOS 15 起，沙箱里的程序注册只带 Option 或 Option+Shift 的组合会失败，苹果的工程师说是[有意的](https://applech2.com/archives/20240925-apple-block-option-key-shortcut-on-macos-15-sequoia.html)；[开发者论坛](https://developer.apple.com/forums/thread/763878)里有人说 15.2 改回来了，也有人说没有，没有核实。
- **Windows**：F12 留给调试器，带 Win 键的组合留给系统（同一篇文档）。处理热键时[允许把自己的窗口提到前台](https://devblogs.microsoft.com/oldnewthing/20090226-00/?p=19013)。
- **Wayland 上谁支持**：看各后端声明的接口，[KDE](https://github.com/KDE/xdg-desktop-portal-kde/blob/master/data/kde.portal) 和 [Hyprland](https://github.com/hyprwm/xdg-desktop-portal-hyprland/blob/master/hyprland.portal) 有，GNOME [从 48 起](https://gitlab.gnome.org/GNOME/xdg-desktop-portal-gnome/-/blob/main/NEWS)有；[wlr](https://github.com/emersion/xdg-desktop-portal-wlr/blob/master/wlr.portal)、[COSMIC](https://github.com/pop-os/xdg-desktop-portal-cosmic/blob/master/data/cosmic.portal)、[xapp](https://github.com/linuxmint/xdg-desktop-portal-xapp/blob/master/data/xapp.portal)（Cinnamon、MATE、Xfce）没有。
- 各桌面的做法不同：GNOME 第一次弹对话框，填好我们建议的键（Electron 的文档）；KDE 只对没见过的 `name` 弹对话框，用户拒绝之后它把热键登记成“没有键”，下次启动不再问，照样回答成功（[源码](https://github.com/KDE/xdg-desktop-portal-kde/blob/master/src/globalshortcuts.cpp)）；Hyprland 不理会建议的键，要用户自己在配置里绑，也不说绑了什么（[源码](https://github.com/hyprwm/xdg-desktop-portal-hyprland/blob/master/src/portals/GlobalShortcuts.cpp)）。

### 5.2 接口

portal 规定[一个会话只能绑定一次](https://flatpak.github.io/xdg-desktop-portal/docs/doc-org.freedesktop.portal.GlobalShortcuts.html)，一个一个地注册会弹很多次对话框。所以接口是一次给出整张表，换的时候给新的整张。这也正是设置页面“应用”按钮要做的事。

```c
/* include/lunivect/hotkeys.h */
#define LNV_HOTKEYS_MAX                  64u
#define LNV_HOTKEY_MAX_NAME_BYTES        64u
#define LNV_HOTKEY_MAX_DESCRIPTION_BYTES 256u
#define LNV_HOTKEY_MAX_TRIGGER_BYTES     128u   /* with the NUL */

/** One hotkey of the list (array element, no `size`). @stability experimental */
typedef struct LnvHotkey {
    uint32_t id;                 /* not 0, once in the list; comes back in LNV_EVENT_HOTKEY */
    LnvKey key;                  /* as in LnvKeyEventData. Letters, digits, punctuation, Space, Enter, Tab, Escape, Backspace
                                  * and Delete need CTRL, ALT or SUPER; others (F9, Print Screen) may be alone. Not a modifier key */
    LnvKeyMods mods;             /* LNV_MOD_SHIFT, _CTRL, _ALT, _SUPER; others are refused */
    const char *name;            /* "toggle-recording": A-Z a-z 0-9 - _, once in the list. Keep it the same in later versions:
                                  * a Wayland desktop remembers by it what the user has chosen */
    const char *description;     /* what it does, in the language of the user, UTF-8, not empty; a Wayland desktop shows it */
} LnvHotkey;

/** Whether one hotkey works. @stability experimental */
typedef struct LnvHotkeyState {
    uint32_t size;               /* = sizeof(LnvHotkeyState) */
    LnvResult result;            /* LNV_OK: it works.
                                  * LNV_ERR_ALREADY_EXISTS: another program has it (Windows, X11), or this keyboard has the
                                  * character on the same key as that of another hotkey, as 1 and !.
                                  * LNV_ERR_ACCESS_DENIED: the user or the desktop refused it (Wayland).
                                  * LNV_ERR_BUSY: the desktop has not answered yet (Wayland).
                                  * LNV_ERR_UNSUPPORTED: the system does not take this key, the keyboard layout does not have it,
                                  * or the desktop has no hotkeys.
                                  * LNV_ERR_IO: any other failure; the log says which. */
    char trigger[LNV_HOTKEY_MAX_TRIGGER_BYTES];
                                 /* Wayland: the keys as the desktop names them, which may be others than asked for. "" there:
                                  * the desktop does not say, or the user has given it no keys; point to the settings of the
                                  * desktop. Always "" elsewhere */
} LnvHotkeyState;

LNV_INLINE LnvHotkeyState lnv_hotkey_state_default(void);   /* size set, the rest 0 */

/**
 * Replace all global hotkeys of the application: they arrive as LNV_EVENT_HOTKEY also while another program has the focus.
 * Hotkeys that are in the old list too, with the same key, keep working without a gap. NULL and 0 remove all, which works
 * everywhere; lnv_platform_destroy does it as well. LNV_OK means that the list was taken: one hotkey can still fail alone,
 * see lnv_platform_hotkey_state. Set the same list again to try those once more that another program had.
 * A key is a character, wherever the keyboard layout has it; when the user changes the layout, the hotkeys move with it, and
 * LNV_EVENT_HOTKEYS_CHANGED comes if one of them works no more, or works now.
 * Wayland (see above; when it is done): the desktop may show a dialog. Call it once after the start and when the user has
 * changed something, not more often; LNV_EVENT_HOTKEYS_CHANGED follows when the answer is there. LnvPlatformDesc::app_id
 * should be set.
 * Windows: Ctrl+Alt is AltGr on many keyboards and types letters there; F12 belongs to the debugger.
 * macOS: other programs can have the same hotkey, and all of them get it.
 * @thread platform-thread
 * @ownership Borrows `platform`; copies `hotkeys` and its strings before it returns.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED (too many, or a string is too long),
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO (the connection to the system failed), LNV_ERR_WRONG_THREAD,
 *         LNV_ERR_UNSUPPORTED (Android, iOS, the host backend, no display). After an error the old hotkeys stay.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_hotkeys_set(LnvPlatform *platform, const LnvHotkey *hotkeys, uint32_t count);

/**
 * Ask whether the hotkey with this id works, and with which keys.
 * @thread platform-thread
 * @ownership Borrows `platform`; writes `*out_state` within `out_state->size`. After an error it is untouched.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND (no such id in the list), LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_hotkey_state(const LnvPlatform *platform, uint32_t id, LnvHotkeyState *out_state);

/* core/event.h */
#define LNV_EVENT_HOTKEY 0x608u           /* pressed; not repeated while the keys are held */
#define LNV_EVENT_HOTKEYS_CHANGED 0x609u  /* the state of some hotkey has changed: ask lnv_platform_hotkey_state */

typedef struct LnvHotkeyEventData {
    uint32_t id;                  /* LnvHotkey::id */
    const char *activation_token; /* nullable; for lnv_platform_window_raise. Valid until the next poll or wait */
} LnvHotkeyEventData;             /* 16 B, align 8 */
```

### 5.3 规则

- 先检查整张表、复制好、分配好内存，再动系统。`id`、`name`、“键加修饰键”重复都是 `INVALID_ARGUMENT`。
- 换表时，被去掉的和换了键的热键还在队列里的事件一起删掉。
- 清空（NULL、0）在哪里都返回 `LNV_OK`，包括没有热键的平台，设置页面不用先问。
- 没有变的热键不重新注册，不会有一瞬间失灵；上次失败的重新试一次，所以“再按一次应用”就能拿回别的程序让出来的键。
- 键按**字符**给（和应用菜单的快捷键一样），注册时换成系统要的编号。键盘布局变了要重新换算，三个系统都用 `SDL_EVENT_KEYMAP_CHANGED`（X11 上有 XKB 时来的是 XKB 事件，不是 `MappingNotify`，SDL 处理完才发这个事件）。编号变了的先全部注销再注册，因为 Y 和 Z 可能互换；原来失败的也再试一次，因为别的热键可能让出了位置。有热键因此失灵或恢复，就发 `LNV_EVENT_HOTKEYS_CHANGED`。Windows 的字母和数字在哪种布局里都是同一个虚拟键，要换算的只有标点；没有窗口的程序收不到布局变化，标点热键到下次换表才跟上。
- 两个字符可以在同一个键上（`1` 和 `!`）。修饰键也相同时，后一个得到 `ALREADY_EXISTS`：X11 会让同一个程序抓两次，注销一个就两个都没了。
- 键盘上没有这个字符：`UNSUPPORTED`。在 X11 上它的键码是 0，而 `XGrabKey` 把 0 当成“所有的键”，所以绝不能传下去。
- **选 X11 还是 portal 看会话，不看 SDL 用的驱动**。桌面没有 `fifo-v1` 时 SDL 会在 Wayland 会话里改用 XWayland（`SDL_waylandvideo.c:543`），而 XWayland 里的抓键[传不到 Wayland 桌面](https://wayland.app/protocols/xwayland-keyboard-grab-unstable-v1)。有 `WAYLAND_DISPLAY`，或者 `XDG_SESSION_TYPE` 是 `wayland`，就走 portal。**portal 还没有做**（§11 的 PR 3）：现在 Wayland 会话里换表返回 `LNV_OK`，每个热键的状态是 `UNSUPPORTED`，不去抓 XWayland 的键。
- 没有媒体键：`RFC-0031` 已经管了。

### 5.4 实现要点

| 平台 | 支持情况 | 要点 |
|---|---|---|
| Windows | 支持 | 第一次用时建一个只收消息的窗口（照 `media_controls_win32.c:443`），`MOD_NOREPEAT` 去掉重复。只重新注册有变化的 |
| macOS | 支持，查不出冲突 | `kEventHotKeyNoOptions`，处理函数装在应用的事件目标上。只能在主线程。字符在哪个键上由 SDL 回答（`SDL_GetScancodeFromKey`），再查一张表得到虚拟键码 |
| Linux，X11 | 支持 | 在每个屏幕的根窗口上抓。`XGrabKey` 要求没有别的修饰键按着，大写锁和数字锁也算，所以每个热键抓 4 种组合，有一种失败就全部放开。`BadAccess` 用自己的错误处理函数加 `XSync` 捕捉。哪一位是 Alt、Super、数字锁由 `XGetModifierMapping` 说，不写死。SDL 只从窗口给出连接，没有窗口的程序（只有托盘图标）临时建一个隐藏的再销毁。SDL 打开了 `XkbSetDetectableAutoRepeat`（`SDL_x11keyboard.c:221`），重复按下没有松开，据此去重。抓键引起的焦点事件 SDL 已经忽略（`SDL_x11events.c:1596`） |
| Linux，Wayland | 部分支持，看桌面 | 在共用的 D-Bus 线程上：`CreateSession`、`BindShortcuts`、收 `Activated` 和 `ShortcutsChanged`。每次换表关掉旧会话，开新的。父窗口传空字符串（[文档](https://flatpak.github.io/xdg-desktop-portal/docs/window-identifiers.html)允许），不为它另接 `xdg_foreign`。等回答不设超时：用户可能正在看对话框。回答里没有的热键算 `ACCESS_DENIED`；没有这个接口、没有 D-Bus，全部 `UNSUPPORTED`。建议的键写成[快捷键规范](https://specifications.freedesktop.org/shortcuts-spec/latest/)的文字，如 `CTRL+ALT+r`。桌面送来的文字超过 127 字节就在字符边界截断 |
| Android、iOS | 不支持 | `lnv_platform_hotkeys_set` 返回 `UNSUPPORTED`；没有普通应用能用的接口（没有核实） |

`activation_token` 只有 Wayland 有，xdg-desktop-portal 1.21 起才送。`lnv_platform_window_raise` 现在收到令牌返回 `NOT_IMPLEMENTED`（`KI-1096`），做 portal 之前先修它。

### 5.5 不做

- **松开的通知**（按住说话）：Windows 的热键没有。要的程序用 `RFC-0018` 的原始输入，Windows 上失去焦点也收得到。
- 打开桌面的热键设置（portal 的 `ConfigureShortcuts`，第 2 版才有）、鼠标键、连续按几个键。
- 收听所有按键。

## 6. 嵌入第三方原生子窗口：1.0 不做

### 6.1 谁要用

| 软件 | 嵌什么 | 1.0 里有没有 |
|---|---|---|
| 邮件、聊天、带网页扩展的编辑器 | 系统的网页控件 | 有，是主要的理由 |
| 音乐工作站 | 音频插件的界面 | 没有：插件宿主 `T5-REF-09` 已移出 1.0 |
| 播放器 | libmpv 等的画面 | 不需要：我们有 `Media`；mpv 自己也[建议用渲染接口，不要嵌窗口](https://github.com/mpv-player/mpv/blob/master/include/mpv/client.h) |
| 远程桌面、文档预览、旧的 ActiveX | 只有 Windows | 很少 |

### 6.2 绕不开的毛病

1. **盖在最上面**：Qt 的文档说嵌进来的窗口[像一个不透明的盒子盖在所有控件上](https://doc.qt.io/qt-6/qwidget.html#createWindowContainer)；微软说窗口里[每个像素只属于一个 HWND](https://learn.microsoft.com/en-us/dotnet/desktop/wpf/advanced/technology-regions-overview)。我们的菜单、提示、对话框画在同一个窗口里，会被它挡住。
2. **没有圆角、半透明、阴影、动画**：同一条规则，不能混合。
3. **滚动时错位**：子窗口由系统移动，我们的内容随交换链显示，两者不在同一帧（推断，没有核实）。
4. **焦点**：Qt 的文档说，焦点怎么从嵌入的窗口回到自己的控件，要看那个窗口怎么实现。SDL 在 Windows 上不会因为点了主窗口就把键盘拿回来：整个视频部分只在强制提起窗口时调用 `SetFocus`（`SDL_windowswindow.c:1136`，读源码）。
5. **Wayland 做不到**：别的程序不能把自己的表面放进我们的窗口。mpv 的窗口嵌入只支持 X11、Windows、macOS；[CLAP 的头文件](https://github.com/free-audio/clap/blob/main/include/clap/ext/gui.h)写着 Wayland 不能嵌入，要用浮动窗口。

这些都不是封装一层就能解决的。做了，用户看到的仍是“菜单被网页挡住”，而三个平台的焦点和缩放都要长期维护。

### 6.3 1.0 里怎么办

不加接口，应用有三条路，写进指南：

1. **单独一个窗口**：登录页、插件界面放进自己的窗口（`LnvPlatformWindowDesc` 的父窗口）。上面的毛病都没有，Wayland 上也行。
2. **画到纹理里**：mpv 的渲染接口、浏览器内核的离屏渲染，用 `Render2D` 画出来。能裁剪、能加圆角。
3. **自己接**：`lnv_platform_window_native_surface` 给出 `HWND`、`NSView` 或 X11 窗口；在 `LnvAppCallbacks::frame` 里取 `lnv_node_window_bounds`，乘以 `scale`，变了就移动子窗口。适合不滚动、上面不弹东西的固定区域。

第 3 条要先在真机上确认：我们用翻转模型的交换链（`d3d11.c:2494`），微软只说它[不能和 GDI 用在同一个 HWND 上](https://learn.microsoft.com/en-us/windows/win32/api/dxgi/ne-dxgi-dxgi_swap_effect)，子窗口能不能正常显示没有核实。

### 6.4 以后怎么加

出现其中一条再做：`T5-REF-09` 启动，或者有两个以上的项目要在界面里嵌网页。全部是新增：App 里一个新头文件，不动 `LnvPlatform` 和 `LnvUi`。

```c
/* Later: include/lunivect/native_view.h. Keeps a child window of somebody else on the place of a node. */
LNV_API LnvResult lnv_native_view_create(LnvWindow *window, LnvNode node, const LnvNativeSurface *child,
                                         LnvNativeView **out_view);  /* LNV_ERR_UNSUPPORTED on Wayland */
LNV_API void      lnv_native_view_destroy(LnvNativeView *view);     /* gives the child back, does not destroy it */
```

它做四件事：每帧布局后移动和裁剪；节点看不见，或者有弹出层和它重叠时，藏起子窗口；Tab 走到节点时把键盘交过去，点回我们的界面时拿回来；换显示器时通知新的缩放。

## 7. 按语言排序

### 7.1 各系统给什么

| | 比较 | 排序键 | 数字按大小 |
|---|---|---|---|
| Windows | [`CompareStringEx`](https://learn.microsoft.com/en-us/windows/win32/api/stringapiset/nf-stringapiset-comparestringex) | `LCMapStringEx(LCMAP_SORTKEY)`，用 `memcmp` 比，文档说[次序和比较函数相同](https://learn.microsoft.com/en-us/windows/win32/intl/handling-sorting-in-your-applications)，实测不完全是，见下 | `SORT_DIGITSASNUMBERS`，两边都能用 |
| macOS、iOS | [`CFStringCompareWithOptionsAndLocale`](https://developer.apple.com/documentation/corefoundation/cfstringcomparewithoptionsandlocale(_:_:_:_:_:)) | CF 没有。`UCGetCollationKey` 有，Qt 只在 macOS 上用 | `kCFCompareNumerically` |
| Linux（glibc） | `strcoll_l` | [`strxfrm_l`](https://man7.org/linux/man-pages/man3/strxfrm.3.html)，用 `strcmp` 比 | 没有，见 §7.4 |
| Android | `android.icu.text.Collator`（Java） | [`CollationKey.toByteArray`](https://developer.android.com/reference/android/icu/text/CollationKey) | [`setNumericCollation`](https://developer.android.com/reference/android/icu/text/RuleBasedCollator) |

**比较函数和排序键的次序不完全一致**（实测，随机字符串两两比较）：Windows 上约 0.1% 到 0.6% 的对不同，都带有圈数字（②）、控制符或可以忽略的字符；glibc 的 `strcoll_l` 和 `strxfrm_l` 也有少量不同。所以我们的 `compare` 也用键，只有苹果（没有键）用比较函数。

Android 不用 NDK 的 `ucol_*`：它们[从 API 33 才有](https://developer.android.com/guide/topics/resources/internationalization)（网页写的 31 对 `ubrk_*` 成立；NDK r30 的 `ucol.h` 全部标 `__ANDROID_API_T__`，31 和 32 的 `libicu.so` 里一个 `ucol_` 也没有），而我们最低是 26。Java 的类从 24 起就有，一条路全部覆盖；日期写法已经是这样做的（`date_style_android.c`）。

**实测**，同样 15 个名字：

| | 次序 |
|---|---|
| 现在（码位，自然排序） | 2、10、alice、Bob、Zoe、一、啊、张三、李四、王五、赵六、重庆、长沙、阿明、陈七 |
| Windows `zh-CN`，数字按大小 | 2、10、alice、Bob、Zoe、阿明、啊、陈七、李四、王五、一、张三、**长沙**、赵六、重庆 |
| glibc `zh_CN`，数字按 §7.4 | 2、10、阿明、啊、**长沙**、陈七、李四、王五、一、张三、赵六、重庆、alice、Bob、Zoe |
| Windows `zh-TW`（按笔画） | 2、10、alice、Bob、Zoe、一、王五、长沙、张三、李四、阿明、陈七、赵六、重庆、啊 |

看得出三件事：

- Windows 的 `zh-CN` 和资源管理器（`StrCmpLogicalW`）一致。
- 都是**逐字**取一个读音，不看词：“重庆”两边都按 zhong 排在最后；“长”在 Windows 上按 zhang，在 glibc 上按 chang。
- 字母和汉字谁在前也不一样。

所以结果**只能用来显示**，不能存进文件，不能拿一台机器排好的数据到另一台上二分查找。同一台机器也会变：微软写明[次序会随 Windows 版本改变](https://learn.microsoft.com/en-us/windows/win32/api/stringapiset/nf-stringapiset-comparestringex)，ICU 写明[键会随版本改变](https://unicode-org.github.io/icu/userguide/collation/api.html)。

### 7.2 为什么要先算键

**实测** 10 万个短名字（2 到 4 个汉字加一个数字），一个线程：

| | 排序时每次都比较 | 先算键再排 | 每个键 |
|---|---|---|---|
| Windows | 150–190 ms | 40–55 ms | 22 字节 |
| glibc | 780–900 ms | 95–115 ms | 35 字节 |

这是起草时的试验程序。写好以后的 `lnv_collator_sort`（归并排序，先比键的前 8 个字节）：Windows 20–30 ms，内存最多 6 MB；glibc 中文 73–78 ms、8.4 MB，拉丁字母 27–32 ms、15 MB（键比预想的长，中途重新分配一次）。

键不公开：苹果的公共接口没有，公开了应用也会想存它。改成公开“排好的次序”和“名次”：表格有多列排序、`lnv_table_sort_index_async` 要一个比较函数，这时比名次就行，一次整数减法。

### 7.3 接口

```c
/* include/lunivect/collate.h */
typedef struct LnvCollator LnvCollator;

#define LNV_COLLATE_DIGITS_AS_TEXT 0x1u   /* "10" before "2"; without it numbers are ordered by their value */
#define LNV_COLLATE_MAX_BYTES      1024u  /* the language decides by this much of a string; see lnv_collator_compare */

typedef struct LnvCollatorDesc {
    uint32_t size;                 /* = sizeof(LnvCollatorDesc) */
    uint32_t flags;                /* LNV_COLLATE_* */
    const char *language;          /* BCP 47: "zh-CN", "de". NULL: what the user has set in the system. Pass the language of
                                    * the user interface if it has its own */
    const LnvAllocator *allocator; /* NULL: lnv_default_allocator(). Must be usable from every thread that sorts */
    LnvPlatform *platform;         /* Android: needed, for access to Java. Not used elsewhere */
} LnvCollatorDesc;

LNV_INLINE LnvCollatorDesc lnv_collator_desc_default(void);   /* size set, the rest 0 or NULL */

/**
 * Prepare to order strings as people who read this language expect: Chinese (zh-CN) by pinyin, German with the umlauts
 * next to their letters. The order is that of the system. It differs between systems, between their versions and with what
 * the user has installed, so use it to show lists, and never store a result or rely on it in a file.
 * Where the system has no data for the language, the order is that of lnv_str_cmp_natural (Linux; see
 * lnv_collator_has_language), or the one the system has for all languages (Windows). After LNV_EVENT_LOCALE_CHANGED make
 * a new one if `language` was NULL.
 * @thread any-thread (Android: platform-thread)
 * @param desc NULL = defaults.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (also: `language` is not a language tag), LNV_ERR_OUT_OF_MEMORY,
 *         LNV_ERR_IO. Android also: LNV_ERR_WRONG_THREAD, LNV_ERR_PRECONDITION (`platform` is missing or not one of an
 *         activity).
 * @ownership Caller owns `*out_collator` (NULL after an error) and destroys it with lnv_collator_destroy. Copies `language`,
 *            borrows `platform` during the call. The allocator must outlive the collator.
 * @stability experimental
 */
LNV_API LnvResult lnv_collator_create(const LnvCollatorDesc *desc, LnvCollator **out_collator);

/** Accepts NULL. No other thread may still use it. @thread any-thread @ownership Consumes `collator`. @return None. @stability experimental */
LNV_API void lnv_collator_destroy(LnvCollator *collator);

/**
 * False if the system has no data for the language and the order is that of lnv_str_cmp_natural. Windows, macOS, iOS and
 * Android do not tell: always true there.
 * @thread any-thread
 * @ownership Borrows `collator`.
 * @return See above; false for NULL.
 * @stability experimental
 */
LNV_API bool lnv_collator_has_language(const LnvCollator *collator);

/**
 * Compare two strings, for example to insert one into a sorted list. For a whole list use lnv_collator_sort, which is
 * several times as fast. Strings that the language counts as equal are ordered by lnv_str_cmp_natural, so 0 means
 * identical. Beyond LNV_COLLATE_MAX_BYTES only that function decides. Invalid UTF-8 is ordered in some way, always the same.
 * @thread any-thread; several threads may use one collator at the same time.
 * @ownership Borrows everything. Allocates for long strings; on macOS, iOS and Android always.
 * @return <0, 0 or >0. For a NULL collator, and when lnv_collator_sort would fail, the result of lnv_str_cmp_natural.
 * @stability experimental
 */
LNV_API int lnv_collator_compare(const LnvCollator *collator, LnvStr a, LnvStr b);

/**
 * Order a list. Blocks: 100 000 names take some 50 to 100 ms, so give long lists to a job.
 * @param out_order Room for `count`: out_order[0] is the index of the first string, and so on. May be NULL.
 * @param out_rank  Room for `count`: out_rank[i] is the place of items[i]; identical strings have the same. May be NULL, but
 *                  not both. Comparing two ranks is comparing the strings: use them in a LnvTableSortCmpFn, or when there
 *                  is a second column to sort by.
 * @thread any-thread; several threads may use one collator at the same time.
 * @ownership Borrows everything; writes the outputs. After an error they are untouched.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OVERFLOW, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO (the system refused a text).
 * @stability experimental
 */
LNV_API LnvResult lnv_collator_sort(const LnvCollator *collator, const LnvStr *items, uint32_t count,
                                    uint32_t *out_order, uint32_t *out_rank);
```

同一个次序从两个函数出来必须一致：两边都只看前 1024 字节（在字符边界截断），打平时都用 `lnv_str_cmp_natural`，再打平按原来的位置。`compare` 也先算两个键（§7.1），所以比 `strcoll` 之类慢一些：Windows 0.2–0.4 µs，glibc 拉丁文字 0.2 µs、中文 1.3 µs（实测）。短字符串的键放在栈上，长的才分配内存；分配不到就用自然排序的结果。

放在 Platform：苹果要 CoreFoundation，Android 要 Java，Core 两样都不碰。Android 以外不需要 `LnvPlatform`，控制台程序也能用。

### 7.4 各平台

| 平台 | 支持情况 | 做法和差别 |
|---|---|---|
| Windows | 支持 | 直接用。语言标签写得不像标签时返回 `INVALID_ARGUMENT`（系统报错误 87）；像标签但没有这种语言（`xx-YY`）时系统照收，给出通用的次序（实测），所以没法报告“没有数据” |
| macOS、iOS | 支持 | `kCFCompareLocalized \| kCFCompareNumerically`。先把字符串都换成 `CFString`，排序时逐个比较。苹果说不可变的 CF 对象[可以在多个线程里用](https://developer.apple.com/library/archive/documentation/Cocoa/Conceptual/Multithreading/ThreadSafetySummary/ThreadSafetySummary.html)。速度没有测；太慢时 macOS 可以改用 `UCGetCollationKey` |
| Linux | 部分支持 | 只有装了的语言才有，见下 |
| Android 8 起 | 支持 | JNI，每个字符串取一次键。`Collator` [冻结后才能给多个线程用](https://developer.android.com/reference/android/icu/text/RuleBasedCollator)，创建时就冻结；没有连着 Java 的线程临时连上。`LnvPlatform` 只在创建时用 |

**Linux 的语言数据**：`newlocale` 只认系统里生成过的，没有就返回 `ENOENT`。WSL 里和 CI 同版本的 Ubuntu 24.04 只装了 `C`、`C.UTF-8`、`POSIX`（实测），CI 自己用 `locale-gen` 加了德语。`zh-CN` 找的是 `zh_CN.UTF-8`；只给 `zh` 时按 `zh_CN`，`zh-Hant` 按 `zh_TW`，其他只给语言的按一张小表补地区。`language` 为 NULL 时读环境变量 `LC_ALL`、`LC_COLLATE`、`LANG`，一律换成同一语言的 UTF-8 版本再找。没有就退回自然排序，`lnv_collator_has_language` 返回假。musl 的 `strcoll` 就是按字节比（没有核实），结果等于没有语言次序，不会出错。

**glibc 没有“数字按大小”**，自己换写法：取键之前，把每串数字（去掉前导零）前面加上它的位数。`2` 变成 `12`，`10` 变成 `210`，普通的比较就对了。位数超过 8 时每多 8 位先写一个 `9`，长度不限。实测 `zh_CN` 和 `en_US` 都把“第 2 集”排在“第 10 集”前面、`A2` 排在 `a10` 前面；把字符串在数字处切开、逐段比较则会先比出 `a` 和 `A` 的差别，得到 `a10`、`A2`。

**和自然排序的关系**：

- 语言次序在前，自然排序只用来打平，所以“第02集”和“第2集”总有先后。
- 空格算字符：“第 2 集”和“第2集”在 Windows 上不相邻（实测），各系统照旧，不去改。
- 只保证 ASCII 数字按大小；全角数字 Windows 也认（实测），别的系统没有核实。“第二集”和“第十集”按拼音，不按数。

### 7.5 不做

- 选拼音还是笔画：用语言标签选（`zh-CN`、`zh-TW`）。标准的 `zh-u-co-stroke` 写法 Windows 不理会（实测），不在文档里许诺。
- 忽略大小写、忽略重音的比较：那是查找用的，另有需要再说。
- 通讯录右侧的字母索引（A–Z 分组）：各系统没有共同的接口。
- 自带拼音表。Linux 上没有中文数据时才用得到，几万个字的表不值得让每个程序背着。

## 8. 体积

参照现有源文件的发布版目标文件（x64，代码加只读数据）：`tray.c` 7.9 KB，`folders.c` 1.3 KB，`raw_input_win32.c` 6.1 KB，SDL 3.4.22 的 Windows 托盘 5.3 KB。排序和热键（PR 1、2）是写好后量的，其余是估计。

| 部分 | Windows | macOS、iOS | Linux | Android |
|---|---|---|---|---|
| 托盘点击，我们加的 | 1 KB | 1 KB | 1 KB | 0 |
| 全局热键 | 8.6 KB（共用 6.6、系统 2.0） | 没有量 | 11 KB（共用 6.9、X11 3.8、钩子 0.3），portal 另加约 7 KB | 只有共用部分，没有量 |
| 按语言排序 | 9.3 KB | 没有量 | 9.0 KB | 没有量 |
| 嵌入子窗口 | 0 | 0 | 0 | 0 |

Windows 是 MSVC、Linux 是 GCC 的发布版，数的是目标文件，链接后会小一些。

不用就不进程序（`hello-ui.exe` 前后对照：代码多 192 字节，是 `app_id` 和送事件的几行；文件里没有排序和热键的代码）：

- `collate.h`、`hotkeys.h` 各有自己的头文件和源文件，`platform.h` 不包含它们，和 `folders.h` 一样。
- 热键要在平台销毁和收事件时动手，照媒体键的办法：`LnvPlatform` 里放几个函数指针，第一次调用 `lnv_platform_hotkeys_set` 才填上，平台的代码不直接引用它。
- 托盘点击在平台后端里，现在的托盘代码本来就总会链接进去，点击跟着它。
- 升级 SDL 本身的体积变化不算在这里，升级的 PR 单独量。

## 9. 与 Qt 6 对照

| Qt | 我们 | 差别 |
|---|---|---|
| `QSystemTrayIcon::activated`：`Trigger`、`DoubleClick`、`Context`、`MiddleClick` | `LNV_EVENT_TRAY_CLICK` | 双击用 `clicks` 表示。Qt 在有菜单时右键也发 `Context`，我们不发，因为 Linux 上做不到 |
| `QSystemTrayIcon::geometry()` | `lnv_platform_tray_get_rect` | |
| `QSystemTrayIcon` 的滚轮（只在 X11） | 没有 | §4.5 |
| 没有全局热键 | `lnv_platform_hotkeys_set` | Qt 程序要用第三方库 |
| `QWindow::fromWinId`、`QWidget::createWindowContainer` | 没有 | §6 |
| `QCollator` 比较、`sortKey`、`setNumericMode` | `lnv_collator_compare`、`lnv_collator_sort` | Qt 用 ICU 构建时都支持；不带 ICU 时，Linux 上[不支持数字按大小，也只认系统当前的语言](https://github.com/qt/qtbase/blob/dev/src/corelib/text/qcollator_posix.cpp)。我们不带 ICU，两样都支持 |
| `QCollator::setCaseSensitivity`、`setIgnorePunctuation` | 没有 | §7.5 |

## 10. 测试

| 部分 | CI 上能测 | 要真机 |
|---|---|---|
| 排序 | Windows、Linux 全部；macOS 每周一次；Android 用连着的设备 | iOS |
| 热键，共用部分 | 参数检查、上限、换表时保留和删除、内存不足、销毁平台 | |
| 热键，Windows | 同一个组合注册两次得到 `ALREADY_EXISTS`；给自己的窗口投递 `WM_HOTKEY` 得到事件。只在 CI 上跑，要设环境变量才开，免得占用开发者的键 | 在别的程序里真的按；对方以管理员身份运行时 |
| 热键，X11 | Xvfb 里全部：第二个连接占住键，用 XTest 按键，开着数字锁，换键盘布局，按住不放，没有窗口时。只在 `LNV_TEST_HOTKEYS=1` 时跑 | |
| 热键，portal | `dbus-run-session` 里一个假的 portal：同意、拒绝、只同意一部分、不回答、中途退出、超长和类型不对的回答 | GNOME、KDE、Hyprland 的对话框 |
| 热键，macOS | 注册和注销；自己造一个热键事件送给处理函数 | 按键、冲突、只带 Option 的组合 |
| 托盘点击 | 直接调用我们的 SDL 回调：规则、次数、销毁时删事件；Linux 用假的宿主发 `Activate`、`ContextMenu` | 每个桌面各点一遍 |

排序的用例不写死整串次序（各系统不同），只查大家都该满足的：“李”在“张”前，“第2集”在“第10集”前，`compare` 和 `sort` 一致，结果是全序（随机字符串三个一组检查传递），多线程同时用（TSan）。CI 的 Linux 任务加一行 `locale-gen zh_CN.UTF-8`，另有一例在没有语言数据时退回自然排序。

两个小的 fuzz 目标：

- 桌面在 D-Bus 上的回答是不可信输入。字节由 libdbus 拆，取出来的名字和文字交给一个不碰系统的函数整理（对上我们的表、截断、超过 64 条的丢掉），对它做 fuzz。
- 排序里自己处理文字的部分：语言标签换成系统的名字，按字符边界截断，给数字加位数，以及 `compare` 和 `sort` 对任意字符串一致（`fuzz_collate`）。

## 11. 实现顺序

| PR | 内容 | 完成标准 | 依赖 |
|---|---|---|---|
| 1（已写） | 按语言排序：`collate.h`，五个平台 | §10 的用例；`qt6.md` 更新；macOS 写 `implemented (untested on macOS)` | 无 |
| 2（已写，和 1 合成一个 PR） | `app_id` 字段；X11 事件钩子分给两家；全局热键的共用部分、Windows、X11、macOS | CI 全绿；负责人在 Windows 上按一次 | 无 |
| 3 | `KI-1096`；D-Bus 第 3 个客户和 `Registry.Register`；portal | 假 portal 的用例全过；一个真桌面上试过再标 `done` | 2 |
| 4 | 升级 SDL 到 3.6.0 | 单独的 PR，按 `docs/architecture/14-dependencies.md`；现有托盘的用例照过；Linux 的 `caps_ex.tray` 换含义 | SDL 发布正式版 |
| 5 | 托盘点击 | §10 的用例；三个系统的真机清单 | 4 |

1 和 2 互不相关，可以同时做。指南里加两小段：托盘弹出小窗的位置，§6.3 的三条路。

## 12. 决定、开放问题、没有核实

### 12.1 起草时定下的

1. 托盘点击要用标志打开，现有程序不变（§4.3）。
2. 第一次点击不等双击（§4.3）。
3. 热键一次给整张表（§5.2）；单个失败不算整张失败。
4. 热键按会话选 X11 还是 portal（§5.3）。
5. 不公开排序键，给次序和名次（§7.2）。
6. 数字默认按大小（§7.3），因为这是列表里最常见的要求。

### 12.2 开放问题（2026-12-26 全部照建议定）

| # | 问题 | 决定 | 理由 |
|---|---|---|---|
| 1 | 托盘点击等 SDL 3.6.0，还是自己写？ | 等 | SDL 的三份合计约 3300 行，自己写完就重复。到 1.0 定稿时还没有正式版，就先发布没有点击的 1.0：接口都是末尾追加，1.0.x 加上不破坏 ABI |
| 2 | 嵌入原生子窗口进不进 1.0？2026-12-23 的决定是留在 1.0 | 不进 | §6.1、§6.2：用它的软件少了，毛病封装不掉，应用自己接得上。`T5-REF-07` 其余两项照做 |
| 3 | `app_id` 加在 `LnvPlatformDesc` 和 `LnvAppDesc` 上？ | 加 | 晚给就注册不了（§3.1）。以后系统通知也要它 |
| 4 | Android 的排序只走 Java，还是 API 33 以上走 `libicu`？ | 只走 Java | 一条路少一半代码。10 万个名字实测 270～490 ms（Android 16，Debug 构建），放在后台线程够用 |
| 5 | Linux 没有中文数据时退回自然排序，够不够？ | 够 | 系统设成中文就要有 `zh_CN`。界面是中文、系统是英文的用户会看到按码位排的中文，和现在一样 |
| 6 | macOS 上查不出热键冲突，要不要用独占方式注册？ | 不要 | 独占会让别的程序收不到，而且头文件里两处对“什么时候报错”的说法不一致 |

### 12.3 没有核实

1. Windows：图标收在溢出区时 `Shell_NotifyIconGetRect` 给什么；双击时 `NIN_SELECT` 的次数（根据是 Qt 的源码）；前台是管理员程序时热键收不收得到。
2. macOS：全部没有在 Mac 上跑过。包括 SDL 的事件循环会不会分发 Carbon 热键、和系统快捷键（聚焦搜索等）冲突时返回什么、只带 Option 的组合在 15.2 以后的行为、`CFString` 排 10 万个名字的时间。
3. KDE 上双击是不是两次 `Activate`；KDE 对话框和 Electron 文档的说法（不弹）不一致，这里以源码为准。
4. GNOME 的 portal 在没有 `.desktop` 文件时怎么回答。
5. Android、iOS 没有普通应用可用的全局热键（没有找到官方的明确说法）。
6. §6.2 第 3 条和 §6.3 第 3 条：滚动错位的程度；子窗口在翻转模型的交换链上能不能正常显示。
7. musl 的 `strcoll`；桌面发行版默认生成哪些语言，Flatpak 里有哪些。
8. macOS、Android 上的体积。
9. X11 上只有一个屏幕时测过；几个屏幕（`:0.0`、`:0.1`）没有测。

### 12.4 要在真机上测的

不在负责人的桌面上自动跑，做完相应的 PR 后请负责人试：

1. Windows：托盘图标左键、双击、右键、中键，图标在任务栏和溢出区各一次，任务栏在上、左、右时小窗的位置；在别的程序里按热键，换一个被占用的组合看提示。
2. GNOME、KDE、Hyprland 各一次：portal 的对话框，拒绝，在系统设置里改键之后界面跟着变，按热键把窗口提到前台。
3. Mac：同第 1 条，加上菜单栏图标被刘海挡住时。

### 12.5 起草时看到的旧问题

Windows 上创建托盘时不给提示文字，按代码会崩溃：`lnv_sdl_tray_create` 把 NULL 原样交给 `SDL_CreateTray`，它对提示文字直接取长度（`tray/windows/SDL_tray.c:300`、`core/windows/SDL_windows.h:133`）。现有用例只用了非空的文字。已登记为 `KI-2126` 并修复。
