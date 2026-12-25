# 交接：T5-REF-07、T5-PAR-10 · 全局热键和按语言排序（RFC-0042 的 PR 1 和 PR 2）

- **日期**：2026-12-26
- **分支**：`claude/T5-REF-07-hotkeys-collate`（从 `a71bc3bc8` 开）
- **状态**：in progress（代码写完，等审查）
- **作者**：Claude

RFC-0042 分五个 PR。这里是前两个：按语言排序，全局热键的共用部分和 Windows、X11、macOS，`app_id` 字段，X11 事件钩子分给两家。Wayland 的热键（PR 3）、升级 SDL、托盘点击不在里面。

## 现在的样子

- `lunivect/collate.h`：`lnv_collator_sort` 给出次序和名次，`lnv_collator_compare` 比两个。用系统的排序函数；数字按大小。Linux 上没有装的语言退回 `lnv_str_cmp_natural`。
- `lunivect/hotkeys.h`：`lnv_platform_hotkeys_set` 一次换整张表，`lnv_platform_hotkey_state` 问单个热键能不能用。事件是 `LNV_EVENT_HOTKEY`（`0x608`）和 `LNV_EVENT_HOTKEYS_CHANGED`（`0x609`）；`0x607` 留给托盘点击。
- **Wayland 会话里还没有热键**：换表返回 `LNV_OK`，每个热键的状态是 `LNV_ERR_UNSUPPORTED`，也不去抓 XWayland 的键。
- `LnvPlatformDesc::app_id`、`LnvAppDesc::app_id`：现在只交给 SDL；PR 3 用它向 portal 登记。

| 文件 | 内容 |
|---|---|
| `src/platform/collate.c`、`collate_android.c` | 排序：共用部分、Windows、苹果、glibc；Android 走 Java |
| `src/platform/hotkeys.c` | 热键：检查整张表、换表、跟着键盘布局走、送事件。不碰系统 |
| `src/platform/hotkeys_win32.c`、`hotkeys_x11.c`、`hotkeys_macos.c` | 只管换算键码、注册、注销 |
| `src/platform/x11_hook.c`、`x11_internal.h` | SDL 只有一个 X11 事件钩子，分给热键和拖放 |
| `src/platform/app_id.c`、`locale.c` | 从别处挪来的：标识的格式；语言标签换成 POSIX 的名字 |

## 需要知道的

- **`compare` 也用排序键**，不用 `CompareStringEx`、`strcoll_l`：实测它们和排序键的次序对少量字符不一致（带圈数字、控制符），两个函数就会对不上。只有苹果没有键，两边都用比较函数。
- **没有变的热键不重新注册**。上次失败的，再给一次同一张表就会重新试。
- **键按字符给**。换键盘布局时三个系统都用 `SDL_EVENT_KEYMAP_CHANGED`；编号变了的先全部注销再注册，因为 Y 和 Z 可能互换。
- 两个字符在同一个键上（`1` 和 `!`）、修饰键也相同时，后一个得到 `ALREADY_EXISTS`。不拦的话，X11 会让同一个程序抓两次，注销一个就两个都没了。
- X11：键盘上没有的字符键码是 0，`XGrabKey` 把 0 当成“所有的键”，所以在共用部分就拦下。每个热键抓 4 种组合（大写锁、数字锁），有一种被占就全部放开。
- SDL 只从窗口给出 X11 的连接。没有窗口的程序第一次注册时会临时建一个隐藏的窗口，马上销毁。
- 平台代码不直接引用 `hotkeys.c`，用 `LnvPlatform` 里的两个函数指针，所以不用热键的程序里没有它。
- 测试怎么换系统：`lnv_hotkeys_use_for_test_` 塞进一个假的系统，在哪个平台、哪个后端都能跑。

## 真的热键什么时候注册

用例只在 `LNV_TEST_HOTKEYS=1` 时才注册真的热键，免得占用开发者的键。`ci.yml` 的 Windows 任务和 Xvfb 那一步、`macos.yml` 都设了。Linux 上自己跑要在 Xvfb 里：

```sh
env -u WAYLAND_DISPLAY -u XDG_SESSION_TYPE LNV_TEST_HOTKEYS=1 SDL_VIDEO_DRIVER=x11 \
  xvfb-run -a -s "-screen 0 1280x800x24" ./tests/lnv_platform_tests --filter conformance.platform.hotkeys
```

## Android 真机要跑的

排序要 Java，用 adb 直接启动的测试程序里没有，所以分两步：

1. 文字处理和假系统的热键，不要界面：
   `ctest --preset android-arm64-release -R '^platform\.(collate|hotkeys)$' -V`
2. 排序本身：照常构建、安装 `examples/android-hello`，启动后看日志：
   `adb logcat -d -s LunivectAndroidHello:I | grep COLLATE`

第 2 步要看到：五种语言都是 `rc=0 disagree=0`；`zh-CN` 里“李四”在“张三”前面、`Teil 2` 在 `Teil 10` 前面；`de-DE` 的 `Ärger` 挨着 `Alice`，`sv-SE` 的在最后；`100000 names` 一行两个 `rc` 都是 0、`0 places differ`，两个时间就是 RFC §12.2 第 4 条要的数。

**第 2 步 2026-12-26 在真机上跑过**（Snapdragon 8 Gen 3、Android 16，Debug 构建），结果和上面说的都一样：五种语言 `rc=0 disagree=0`；10 万个名字第一次 487 ms，另一个线程第二次 268 ms，0 处不同。`zh-CN` 里“重庆”按 chong 排，和 Windows、glibc 不同。第 1 步没有跑。测完已经卸载。

## 请负责人试的

Windows 上在别的程序里真的按一次热键，再换一个被占用的组合看状态。自动的用例只向自己的窗口投递 `WM_HOTKEY`。

## 顺便修的

- 单文件合并版在 Android 上漏了 `date_style_android.c`，那里的 `lnv_platform_date_style` 链接不上。

### 审查之后改的

| 问题 | 改法 | 用例 |
|---|---|---|
| X11：热键把自己的窗口藏起来以后，下一次按键没有反应，三次丢一次 | 焦点变化以后，按重复的延迟和间隔区分“按住不放”和“又按了一次”；还剩很小的机会丢（KI-2128） | `hotkeys_x11_focus` |
| X11：装了几种键盘布局时，热键落在第一种布局的键上 | 问 SDL 现在的布局里哪个键给出这个字符 | `hotkeys_x11_second_layout` |
| X11：ğ、ş 这类字母报“没有这个键” | 同上 | 没有；审查者用脚本在 13 种布局组合上验证过 |
| X11：数字锁换了修饰位以后，旧的组合没有放开 | 每个热键记住登记时的那一位 | `hotkeys_x11_num_lock_moves` |
| 不带修饰键的字母键，用扫描码给时能通过检查，macOS 上会占住这个字母 | 和字符一样要求修饰键 | `platform.hotkeys.*` |
| X11：登记的那一刻，别的库在自己连接上出的错会算成我们的 | 不是自己的连接就交给原来的处理函数 | 没有 |
| 头文件和实际不一样：在别的程序里换布局；Windows 上超过 19 位的数字 | 头文件、指南写明；KI-2127 | — |

另外登记了 KI-2129（Windows 的 Ctrl+Pause）。审查者列的、还缺的用例在它的报告里：X11 的 F13 到 F24、松开事件不给 SDL、Windows 上只有 Alt 或只有 Ctrl 的热键、小键盘 5。

## 测试

| 要求（RFC §10） | 在哪里测 |
|---|---|
| 排序：大家都该满足的次序、`compare` 和 `sort` 一致、全序（随机字符串，含写错的 UTF-8、空的、超过 1024 字节、很长的数字串）、内存不足、几个线程同时用 | `platform.collate.*` |
| 没有语言数据时退回 | `platform.collate.without_language`；CI 上 `LNV_TEST_LOCALES_REQUIRED=1`，语言没有装上就失败 |
| 热键的共用部分：检查、上限、换表、别的程序占用、键盘上没有、换键盘布局、内存不足、编号绕回、线程 | `platform.hotkeys.*`，用假的系统 |
| X11：按键、按住不放、数字锁和大写锁、第二个连接占住键、换布局、没有窗口、自己的窗口抓着键盘时、唤醒正在等的程序 | `conformance.platform.hotkeys_x11_*` |
| 钩子分给两家 | `conformance.platform.x11_hook` |
| Wayland 会话里不抓键 | `conformance.platform.hotkeys_wayland_session` |
| Windows 的虚拟键；真的注册、占用、注销 | `platform.hotkeys.win32_codes`；`conformance.platform.hotkeys_win32`（只在 CI） |
| macOS 注册、注销、处理函数 | `conformance.platform.hotkeys_macos`（只在 CI） |

本机跑过的，全部没有失败：

- **Windows**（MSVC）：Debug 全部目标编译（含指南里的示例、单文件合并版）；Debug 和 Release 的 `core.`、`platform.host`、`platform.hotkeys`、`platform.collate`、`platform.date_style`、`ui.widgets.`；Release 的 `shared.exports`。
- **Linux**（Clang ASan+UBSan+LSan；GCC 发布版，全部目标编译）：同样的组；Xvfb 里整个 `conformance.platform.`（47 个，真的热键也开着），ASan 下另有 `conformance.app.app_id`；无界面的 weston 里 `conformance.platform.hotkeys`。TSan：`platform.host`、`hotkeys`、`collate`、`date_style`。
- 单文件合并版：GCC、Clang 的检查脚本。clang-cl、NDK clang 语法检查。macOS 的代码只用自己写的头文件桩查过语法，键码表用脚本和 SDL 的对过。
- **fuzz**：`lnv_fuzz_collate` 带和不带语言数据各 90 秒（180 万、280 万次），改过代码后又各跑 60 秒，没有发现问题。
- **手工改坏** 136 处：133 处被测试发现。剩下 3 处不影响结果：`hotkeys.c` 里“只沿用注册着的”（没注册的随后反正重新注册）；glibc 取键时 `n < cap` 改成 `n <= cap`（glibc 刚好写满时内容也对）；`app_id` 是 NULL 的检查（调用的地方都先查过）。`hotkeys_win32.c` 和 `hotkeys_macos.c` 没有改坏过。
- **速度和内存**，10 万个短名字：Windows 20–30 ms、最多 6 MB；glibc 中文 73–78 ms、8.4 MB，拉丁字母 27–32 ms、15 MB。

macOS CI（Debug、Release）在 `dedc75ce3` 上全部通过，真的注册热键的用例也开着；审查之后的修改没有在 macOS 上跑。审查之后在 Windows 上重跑了 `platform.` 的四组，Linux（ASan+UBSan）上重跑了 `platform.hotkeys` 和 Xvfb 里的 12 个真热键用例，全部通过。

**没有跑**：Windows 上真的注册热键（只在 CI）；iOS；Android 上的单元测试；几个 X11 屏幕。

## 接下来

1. 负责人在 Windows 上试一次。
2. PR 3：`KI-1096`、`Registry.Register`、Wayland 的 portal。`hotkeys.c` 里接的地方是 `lnv_hotkeys_open_system_`；portal 一次绑定整张表，回答来得晚，所以系统的函数表要加一个“整张表换好了”和一个“状态变了”。
