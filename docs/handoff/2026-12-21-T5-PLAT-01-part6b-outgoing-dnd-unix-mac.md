# 交接：T5-PLAT-01 第 6b 部分 — 对外 OS 级拖放（macOS Cocoa、Linux X11 XDND v5、Linux Wayland）

- **日期**：2026-12-21
- **任务**：`T5-PLAT-01` 第 6b 部分（已合入最新 `origin/main` 含 `#351` `a6c830292`）
- **分支**：`neon/T5-PLAT-01-part6b-outgoing-dnd-unix-mac`
- **状态**：`in progress`（共享 RFC 2483 `text/uri-list` 与线程安全 `LnvDragShell_`、macOS `NSDraggingSession`、Linux X11 XDND v5、Linux Wayland `wl_data_device.start_drag` 及四平台拖放启动 `LNV_EVENT_POINTER_CANCEL` + 持久滞留松开丢弃均已实现；**未在 macOS 上编译/测试**；**未在真实桌面环境下完成跨进程鼠标拖放验收**（X11 仅在 `xvfb-run` 双连接模拟目标窗口通过；Wayland 在嵌套 `weston --backend=x11` 验证了能力探测与无 serial 返回 `LNV_ERR_PRECONDITION`，未完成带真实鼠标按下的跨进程放置））

## 改动摘要

1. **共享纯辅助函数与 OS 堆并发外壳（`src/platform/drag_out.c`、`src/platform/platform_internal.h`）**
   - `lnv_drag_encode_uri_list_`：RFC 2483 `text/uri-list` 编码器（CRLF 行尾、RFC 3986 percent-encoding 大写十六进制、POSIX/Windows 盘符/UNC 路径支持、拒绝相对路径/控制字符/非法 UTF-8、溢出检查与长度上限拦截，支持 `out_buf == NULL` 预测量）。
   - `lnv_drag_xdnd_choose_action_`：XDND 动作优先级选择辅助函数。
   - `LnvDragShell_`：独立于 `LnvPlatform *` 与 `LnvAllocator *` 的 OS 堆（`calloc`/`free`）引用计数外壳，持 `LnvMutex` 保护 `LnvDragPayload_ *payload`、取消标志、可选 `wake_sdl_event_type` 与单次待处理完成槽：
     - 读者（`lnv_drag_shell_copy_format_malloc_` / `copy_text_malloc_` / `copy_files_malloc_` / `copy_preview_malloc_` / `copy_mime_list_malloc_`）仅在持锁期间做纯内存复制到独立 `malloc` 缓冲，解锁后绝不解引用 `payload`（锁内不调 OS 回调、阻塞 I/O 或 `LnvAllocator`）；
     - `platform-thread` 写者在释放 `LnvDragPayload_` 之前持锁置空 `shell->payload = NULL` 与 `shell->wake_sdl_event_type = 0u`；
     - `lnv_drag_shell_set_pending_complete_` 保证首个终结状态胜出，由 `platform-thread` 在 `pump()` 中单次消费并入队 `LNV_EVENT_DRAG_OUT_COMPLETE`（`window_id == 0u`）。
2. **macOS 原生 Cocoa 拖放（`src/platform/drag_out_cocoa.m`，`-fno-objc-arc`）**
   - 复用 `clipboard_cocoa.m` 的 `lnv_cocoa_clip_uti_for_mime_`（改为内部可见声明，不重复维护 UTI 映射）。
   - 通过 `SDL_PROP_WINDOW_COCOA_WINDOW_POINTER` 取 `NSWindow *` -> `contentView`，校验 `[NSApp currentEvent]` 为鼠标/数位板按下或拖动事件（否则返回 `LNV_ERR_PRECONDITION`）。
   - `LnvCocoaDragProvider_` / `LnvCocoaDragSource_` 仅持有 `LnvDragShell_ *`；`pasteboard:item:provideDataForType:` 从独立 `malloc` 缓冲拷入 `NSData` 后立即 `free`；`draggingSession:endedAtPoint:operation:` 写入待处理完成槽并发送 SDL wake 事件；`markSelfRetained` 保持 source/provider 存活直至 AppKit 回调 `endedAtPoint:operation:`（即使提前取消或平台销毁已解绑载荷）。
   - 支持文本（`NSPasteboardTypeString` / `public.plain-text`）、文件（`NSURL fileURLWithPath:`）、自定义 MIME 与可选预览 `NSDraggingImageComponent`（预乘 RGBA8 `NSBitmapImageRep`）。
   - AppKit 未公开 `NSDraggingSession -cancel` 方法：`cancel_drag` 执行尽力取消（关闭返航动画、置取消标记、解绑载荷并立即单次交付取消完成事件，后续迟到 `endedAtPoint:operation:` 由待处理槽幂等忽略）。
3. **Linux X11 XDND v5（`src/platform/drag_out_x11.c`）**
   - 运行时 `dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL)`，零强链接依赖、零 `<X11/Xlib.h>` 宏污染（兼容 C17 与 C++17 统一/合并编译）。
   - 维护私有 1×1 `InputOnly` 选区拥有者窗口（源窗口中途销毁不丢失 `XdndSelection` 与事件路由），经 `SDL_SetX11EventHook` 仅拦截拖放相关事件（`SelectionRequest` / `SelectionClear` / `XdndStatus` / `XdndFinished` / 取消用 `Escape`），放行 `MotionNotify` 与 `ButtonRelease` 以保持 SDL 指针状态一致。
   - 完整实现 `XdndAware`/`XdndProxy` 顶层命中检测、`XdndEnter`、`XdndTypeList`、`XdndPosition`、`XdndStatus`、`XdndDrop`、`XdndFinished`、`XdndLeave` 与 `TARGETS`/`UTF8_STRING`/`text/plain;charset=utf-8`/`text/plain`/`TEXT`/`STRING`/`text/uri-list`/自定义 MIME 的 `SelectionRequest` 响应，受 `XExtendedMaxRequestSize`/`XMaxRequestSize` 限制保护并用临时 `XSetErrorHandler` 捕获 `BadWindow` 等异步错误；`SelectionClear` 核对 `XGetSelectionOwner != owner_win` 以忽略上一轮释放选区产生的迟到事件；`WAITING_FINISHED` 配 2 s 超时兜底。
4. **Linux Wayland（`src/platform/drag_out_wayland.c`）**
   - 运行时 `dlopen("libwayland-client.so.0", RTLD_LAZY | RTLD_LOCAL)`，零强链接依赖、零 Wayland 头文件依赖，兼容 C17 与 C++17。
   - 使用 `wl_proxy_create_wrapper(wl_display)` + 私有 `wl_event_queue`（不修改 SDL 默认队列），绑定 `wl_seat`（≤ 5）、`wl_data_device_manager`（≤ 3）、可选 `wl_compositor`（≤ 4）与 `wl_shm`（≤ 1），并销毁忽略的 `wl_data_offer` 防止对象 ID 泄漏。
   - `lnv_wl_add_listener_` 通过 `memcpy` 规避 `-Wcast-qual` 并将 listener 表保留在 `.rodata`。
   - 严格跟踪真实 `wl_pointer.button` / `wl_touch.down` 按下 `serial` 与表面（**绝不伪造 serial**）：缺 `wl_seat`/`wl_data_device_manager` 返回 `LNV_ERR_UNSUPPORTED`，无有效按下 serial 或表面不匹配返回 `LNV_ERR_PRECONDITION`。
   - `wl_data_source` 监听器持有独立 `LnvWlSourceCtx_` -> `LnvDragShell_ *`，`send` 在锁外以 `O_NONBLOCK` + `poll`（500 ms 上限）+ 线程级 `SIGPIPE` 屏蔽写管道并保证关闭 `fd`；支持 `target`/`send`/`cancelled`/`dnd_drop_performed`/`dnd_finished`/`action` 与可选 `memfd_create`/`mkstemp` ARGB8888 预乘预览图标表面。
5. **四平台拖放启动取消指针与丢弃滞留松开（落实 `#351` 复审定案）**
   - `src/platform/platform_internal.h`、`src/platform/platform.c`：在 `LnvPlatformWindow` 跟踪 `pointer_buttons_down`、`drag_suppressed_buttons` 及最近指针参数，在 `LnvPlatform` 增加 `active_drag_cancel_emitted` 保证每轮拖放仅入队一次。
   - `lnv_platform_drag_emit_cancel_`（`src/platform/drag_out.c`）：在系统接管指针之前向源窗口为已按下按键置 `drag_suppressed_buttons`、清 `pointer_buttons_down` 并入队 `LNV_EVENT_POINTER_CANCEL`（`timestamp_ns = lnv_time_now_ns()`）；`lnv_platform_queue_event_` 丢弃被抑制键的所有 `LNV_EVENT_POINTER_UP`（含 SDL/OS 补发），直到该键下一次 `LNV_EVENT_POINTER_DOWN` 才解除抑制。
   - 四后端接入一致：Win32 在 `DoDragDrop` 前、`drag_out_cocoa.m` 在 `beginDraggingSessionWithItems:` 成功后、`drag_out_x11.c` 在 `XGrabPointer` 成功后、`drag_out_wayland.c` 在 `wl_data_device.start_drag` + `display_flush` 后（`LNV_ERR_PRECONDITION` 不发）触发；`lnv_platform_start_drag` 在 `be->start_drag` 返回 `LNV_OK` 且未触发时兜底调用一次（兼容 `HOST` 后端）。
6. **能力上报与构建集成**
   - `src/platform/backend_sdl3.c`：接入 Cocoa / X11 / Wayland `drag_state` 初始化、`pump()`、销毁（位于 `SDL_Quit()` 之前）与接口分派；`caps_ex.outgoing_dnd` 仅在原生桥初始化且后端受支持时为 `true`（headless/Android/iOS 及无 `wl_seat`/`wl_data_device_manager` 的 Wayland 合成器诚实返回 `false`）。
   - `src/platform/CMakeLists.txt`、`tools/amalgamate/amalgamate.py`、`tests/amalgamation/CMakeLists.txt`、`tests/cpp/all_unity.cpp`：注册 `drag_out_cocoa.m`、`drag_out_x11.c`、`drag_out_wayland.c`。
7. **测试**
   - `tests/platform/test_platform_host.c`：新增 `platform.host.drag_uri_list_and_shell_concurrency`（RFC 2483 编码/边界/非法输入、动作优先级、4 线程并发读 `LnvDragShell_` 竞态解绑释放且 `live_bytes == 0`、单次完成槽幂等性）以及 `platform.host.drag_pointer_cancel_and_suppress_release`（多键取消、重复滞留 `POINTER_UP` 持续丢弃直至下次 `POINTER_DOWN`、失败启动不发取消）。
   - `tests/app/test_app.c`：新增 `app.args.drag_start_cancels_button_press`（真实无头 `LnvUi` `Button` 按下后经 `HOST` 触发对外拖放，验证 `LNV_STATE_PRESSED` 被清除、两次滞留 `POINTER_UP` 被丢弃且 `clicks == 0`，下次真实按下+松开正常触发 `clicks == 1`）。
   - `tests/conformance/platform/test_platform_sdl3.c`：更新 `conformance.platform.outgoing_dnd_native_contract`，在 Linux X11 下通过第二条独立 `XOpenDisplay` 连接模拟跨进程 XDND v5 目标完成全链路（`XdndEnter`/`TypeList`/`Position`/`Status`/`Drop`/`SelectionRequest` 三格式字节校验/`XdndFinished` 单次完成 + `cancel_drag`→`XdndLeave`），在 Linux Wayland 下验证无 `wl_seat` 诚实返回 `UNSUPPORTED`、有 `wl_seat` 但无 press serial 返回 `LNV_ERR_PRECONDITION`。

## 验证结果（实测）

- **ABI 检查（合入 `#351`/`#353`/`#354` 及本 PR 取消补丁后）**：`python tools/checks/check_abi.py --check` 通过（`716 baseline functions, 1017 baseline constants, 236 experimental types (0 back-references)`）。
- **合入 `origin/main` 与 `POINTER_CANCEL` 补丁后回归（`-DLNV_WARNINGS_AS_ERRORS=ON`）**：
  - `win-msvc-debug`：`platform.host.` `29 tests, 0 failed`（含 `drag_pointer_cancel_and_suppress_release`）、`app.args.` `5 tests, 0 failed`（含 `drag_start_cancels_button_press`）；
  - `win-clang-debug`：`platform.host.` `29 tests, 0 failed`、`app.args.` `5 tests, 0 failed`；
  - WSL `Lunivect-CI` `linux-gcc-release`：`platform.host.` `29 tests, 0 failed`、`app.args.` `5 tests, 0 failed`；
  - WSL `Lunivect-CI` `linux-clang-asan`（ASan + UBSan + LSan）：`platform.host.` `29 tests, 0 failed`、`app.args.` `5 tests, 0 failed`。
- **前序双连接/嵌套合成器/合并包验证（合入 `origin/main` 前，未改 X11/Wayland 协议实现，仅新增取消钩子 1 行）**：
  - `win-msvc-debug` 与 `win-clang-debug`：`lnv_all_cpp_unity`、`lnv_amal_full`、`lnv_amal_full_cpp`、`lnv_amal_full_smoke`（`PASS: 11 stable modules verified, gpu=yes, live_bytes=0`）通过，`conformance.platform.outgoing_dnd_native_contract` 通过；
  - WSL `linux-gcc-release`：`SDL_VIDEO_DRIVER=x11 xvfb-run` 双连接 XDND v5 全链路 + 取消 `2 tests, 0 failed`、`weston --backend=headless` `2 tests, 0 failed`、嵌套 `weston --backend=x11 --use-pixman` `2 tests, 0 failed`、`lnv_amal_full_smoke` 通过；
  - WSL `linux-clang-asan`：`xvfb-run` X11 `2 tests, 0 failed`、`weston --backend=headless` `2 tests, 0 failed`（LSan 报告 1 条既有外部库 `libdecor-gtk.so` `gdk_set_allowed_backends` 8 字节泄漏）、嵌套 `weston --backend=x11 --use-pixman`（`ASAN_OPTIONS=detect_leaks=0`）`1 tests, 0 failed`；
  - `ldd lnv_platform_tests | grep -iE 'x11|wayland'`：`NO_HARD_X11_OR_WAYLAND_LINK`；
  - `amalgamate.py --profile full --check-reproducible`：`two runs are identical (2497 files)`。

## 未测试范围（诚实标注）

- **macOS (`src/platform/drag_out_cocoa.m`)**：未在 macOS 上编译或运行测试（需 macOS CI 及真机手动拖放验收）。
- **Linux X11 / Wayland 真实桌面跨进程鼠标拖放**：未在真实桌面窗口管理器/合成器（GNOME/KDE/Sway/Finder）中以真实指针手势向外部应用（文件管理器、浏览器、编辑器）拖放验收；Wayland 下带真实 press serial 的 `wl_data_device.start_drag` 数据管道写入与预览图标未在自动化测试中端到端执行。

## 手动拖放验收步骤

1. **macOS（`NSDraggingSession`）**：在 `SDL_EVENT_MOUSE_BUTTON_DOWN` / `MOTION` 拖动超过阈值时调用 `lnv_platform_start_drag`（文本、绝对路径文件、自定义 MIME 及可选预览图），拖向访达与备忘录/编辑器，确认数据接收正确且控制台收到一次 `LNV_EVENT_DRAG_OUT_COMPLETE`（`window_id == 0`）；按 `Esc` 取消确认 `accepted=0`。
2. **Linux X11（`SDL_VIDEO_DRIVER=x11`）**：拖向 Nautilus/Dolphin/VS Code/浏览器输入框，确认 UTF-8 文本、`file://` URI 列表及自定义 MIME 可被接收，且 `Esc` 取消时 `XUngrabPointer` 正常释放、光标与鼠标按钮状态不卡死。
3. **Linux Wayland（`SDL_VIDEO_DRIVER=wayland`）**：在真实 Wayland 合成器（如 Mutter/KWin/Sway/Weston）下左键按下拖动超过阈值后启动拖放，拖向外部应用确认文本/文件接收及预览图标显示；在无鼠标按下状态调用时确认返回 `LNV_ERR_PRECONDITION`。
