# 交接：T5-PLAT-01 第 6b 部分 — 对外 OS 级拖放（macOS Cocoa、Linux X11 XDND v5、Linux Wayland）

- **日期**：2026-12-21
- **任务**：`T5-PLAT-01` 第 6b 部分（已合入最新 `origin/main` 含 `#351` `a6c830292`）
- **分支**：`neon/T5-PLAT-01-part6b-outgoing-dnd-unix-mac`
- **状态**：`in progress`（已完成 PR #357 首轮审查 `issuecomment-7899838792` 的全部修改：X11 1–8、Wayland 1–6、macOS 1–6 及多进程测试扩展；**未在 macOS 上编译/测试**；**未在 sway/wlroots 与 GNOME/mutter 上测试**（WSL 容器无网络/DNS，无法 `apt` 安装）；Linux X11 已在 `xvfb-run` 下通过 `fork()` 独立子进程 XDND v5 全链路测试，Linux Wayland 已在嵌套 `weston 13.0.0`（`--backend=x11 --use-pixman`）下通过跨进程拖放、同进程放置、松开竞争及外部文件拖入共存测试；**未在真实桌面环境下完成跨进程鼠标拖放验收**）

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

## 第 2 轮审查修复摘要（对应 PR #357 `issuecomment-7899838792`）

### X11（`src/platform/drag_out_x11.c`、`src/platform/backend_sdl3.c`）
1. **空闲唤醒与等待上限**：`lnv_x11_complete_now_` 向 `lnv_drag_shell_set_pending_complete_` 传入 `&wake_type` 并推 `SDL_PushEvent`；`backend_sdl3.c` 在活动拖放期间将 `SDL_WaitEventTimeout` 切片上限设为 `20 ms`（`lnv_sdl_drag_needs_short_wait_`），确保 `XdndFinished`/`Esc`/`SelectionClear`/2 s 超时均可及时送达。
2. **仅响应发起按键松开**：通过 `lnv_x11_detect_drag_button_` 记录 `drag_button`；`lnv_x11_handle_release_` 忽略滚轮 `4..7` 及任何非发起按键。新增测试钩子 `lnv_x11_drag_dispatch_release_button_for_test_`。
3. **异步错误防护**：`XGetAtomName` 纳入 `lnv_x11_trap_handler_` + `XSync`（拦截伪造非法 `target` 的 `BadAtom`）；`SelectionNotify` 后由 `XFlush` 改为 `XSync` 后再恢复错误处理函数（拦截请求方销毁导致的 `BadWindow`）。
4. **ICCCM `INCR` 分块传输**：新增 `LnvX11IncrTransfer_` 链表，单块上限 `min(max_prop_bytes, 256 KiB)`，在保留原事件掩码基础上增选 `PropertyChangeMask | StructureNotifyMask` 并由 `PropertyNotify(PropertyDelete)` 逐块推进直至 0 字节结束；含 `DestroyNotify` 与 5 s 空闲回收，`incr_list` 可跨 `clear_active_` 存活并在 `destroy` 释放。
5. **`waiting_finished` 期间不中断**：`cancel_drag`、`cleanup_drag`、`drag_destroy` 在 `waiting_finished` 期间不发 `XdndLeave`、不放弃 `XdndSelection`/载荷（`cancel_drag` 返回 `LNV_OK` 等待 `XdndFinished` 或超时）。
6. **动作过滤**：`XdndStatus` 与 `XdndFinished` 均按 `allowed_actions` 过滤返回动作，不允许或 `NONE` 强制置为 `accepted=false` / `NONE`。
7. **代理寻址**：`lnv_x11_send_client_msg_` 将 `xclient.window` 设为原目标窗口、消息发给代理窗口；`lnv_x11_query_xdnd_aware_` 先查代理窗口 `XdndAware`，缺失时回退查询原目标窗口。
8. **命中检测容错与缓存**：枚举子窗口时单窗口错误跳过并继续（不中断整次遍历，避免 Leave/Enter 闪烁）；为顶层窗口列表加 100 ms TTL 缓存、为 `XdndAware`/`XdndProxy` 加 128 槽每拖放缓存，并在 `DestroyNotify`/`UnmapNotify`/`MapNotify`/`ConfigureNotify`/`PropertyNotify` 与拖放结束/出错时失效（循环内采用 `tree_dirty` 延迟失效）。

### Wayland（`src/platform/drag_out_wayland.c`、`src/platform/backend_sdl3.c`）
1. **私有队列后台线程**：活动拖放或异步 `send_jobs` 期间启动 `lnv_wl_worker_fn_`，使用 `wl_display_prepare_read_queue` + `poll({dpy_fd, wake_pipe[0]})` + `read_events`/`cancel_read` + `dispatch_queue_pending` 专责分发私有队列并推 `wake_type`；无工作时停止线程。新增原子标志 `has_pending_work` 与 `lnv_wayland_drag_has_pending_work_`。
2. **惰性 `wl_data_device` 与 `enter` 不销毁 offer**：实测发现 **weston 13.0.0** 会将拖拽的 `data_offer`/`enter`/`motion`/`drop` 仅发给同一 `wl_seat` 上**最后创建**的 `wl_data_device`；因此 `lnv_wayland_drag_init_` 不再预建 `wl_data_device`，改为 `start_drag` 期间惰性创建、`clear_active_` 时调用 `wl_data_device.release` 销毁，保障空闲时外部文件拖入与剪贴板归还给 SDL3（已由 `ext_drop` 与 `drag_then_ext` 实测验证）。同时 `enter` 不销毁活跃 `dnd_offer`，并快照自有窗口表在私有 `wl_data_device` 收到自身表面拖放时直接走锁内拷贝入队 `DROP_BEGIN`/`DROP_FILE`/`DROP_TEXT`/`DROP_COMPLETE` + `wl_data_offer.finish`（规避 SDL 主线程 `read_pipe` 14 ms 阻塞与 weston 自拖放取消）。
3. **未响应 `start_drag` 兜底取消**：跟踪 `drag_saw_leave`；若在未收到 `leave` 且未 `drop_performed` 时指针/触控全部松开，设 `150 ms` 取消期限（`unacked_release_deadline_ns`）；`dnd_drop_performed` 后设 `5000 ms` 完成超时；`wl_seat`/`wl_data_device_manager` `global_remove` 立即取消并清理。
4. **要求 `wl_data_device_manager >= v3`**：低于 v3 时 `caps_ex.outgoing_dnd = false` 且 `start_drag` 返回 `LNV_ERR_UNSUPPORTED`。
5. **非阻塞异步 `send`**：移除 `lnv_wl_ds_send_` 内的同步 `poll`；设 `O_NONBLOCK` 并屏蔽 `SIGPIPE` 执行单次写，遇 `EAGAIN`/`EWOULDBLOCK` 入队 `LnvWlSendJob_`（5 s 空闲超时），由工作线程/pump 推进写完再关闭 `fd`，异常错误直接关闭 `fd`。
6. **预览图标顺序与缩放**：先调用 `wl_data_device.start_drag`，再执行 `set_buffer_scale`（`comp_ver >= 3`）、`attach(-hx_dip, -hy_dip)`、`damage`、`commit`，并夹紧热点范围。

### macOS（`src/platform/drag_out_cocoa.m`、`src/platform/drag_out.c`）
1. **局部事件监视器记录触发事件**：`lnv_cocoa_drag_init_` 注册 `addLocalMonitorForEventsMatchingMask:`，以弱键强值 `NSMapTable` 按 `NSWindow *` 保存最近按下/拖动事件、mouse-up 移除（block 仅捕获 `NSMapTable`，不捕获 `st`）；`start_drag` 校验窗口归属与 `[NSEvent pressedMouseButtons]`（对 `TabletPoint` 校验非零按键，不调 `buttonNumber`）。
2. **取消真正阻断操作**：`sourceOperationMaskForDraggingContext:` 在 `lnv_drag_shell_is_cancel_requested_` 为真时返回 `NSDragOperationNone`；`provideDataForType:` 取消后不再供数；新增 `lnv_drag_shell_unbind_payload_only_` 供 `cancel_drag` 仅解绑 `payload` 而保留 `wake_sdl_event_type` 与 `active_drag_id` 直至 `endedAtPoint:operation:` 结束并强制交付 `{NONE, LNV_OK, accepted=false}`（`cleanup_drag` 仍执行完整解绑）。
3. **Retina 缩放与热点夹紧**：按 `[nsWin backingScaleFactor]`（回退 `src->scale` / `1.0`）换算 `NSImage` 与 `NSBitmapImageRep` 的逻辑点尺寸，并将 DIP 热点夹紧到 `[0, max(0, logicalSize - 1)]`。
4. **无窗口返回码**：`st == NULL` 时返回 `LNV_ERR_UNSUPPORTED`（匹配 `test_platform_sdl3.c:3525-3529`）。
5. **合成 mouse-up**：`LnvCocoaDragSource_` 仅保存 `_srcWindowNumber`（不持 `NSWindow *`/`LnvPlatform *`）、`_hasUpEvent`/`_upEventType`/`_btnMask`；`endedAtPoint:operation:` 在按键已松开且源窗口仍存在时向其投递对应 `*MouseUp`（滞留释放仍由 `platform.c` `drag_suppressed_buttons` 拦截）。
6. **默认拖动图像**：无 `preview_rgba8` 时优先取 `[NSWorkspace sharedWorkspace] iconForFile:`（有文件时），否则用 `imageWithSize:flipped:drawingHandler:` 绘制单行文本片段胶囊（至多 32 字符）或默认圆角徽章。

## 验证结果（第 2 轮实测）

- **ABI 检查**：`python tools/checks/check_abi.py --check` → `ABI check passed: 716 baseline functions, 1017 baseline constants, 236 experimental types (0 back-references).`
- **合并包可复现性**：`python3 tools/amalgamate/amalgamate.py --profile full --check-reproducible` → `two runs are identical (2497 files)`。
- **动态依赖检查**：`ldd build/linux-gcc-release/tests/lnv_platform_tests | grep -E 'X11|wayland'` → `NO_HARD_X11_WAYLAND_LINK`。
- **Windows（`-DLNV_WARNINGS_AS_ERRORS=ON`）**：
  - `win-msvc-debug`：`lnv_platform_tests`、`lnv_all_cpp_unity`、`lnv_amal_full`、`lnv_amal_full_cpp`、`lnv_app_tests` 构建通过；`platform.host.` `29 tests, 0 failed`、`conformance.platform.outgoing_dnd_native_contract` `1 tests, 0 failed`、`app.args.` `4 tests, 0 failed`。
  - `win-clang-debug`：同上 5 目标构建通过；`platform.host.` `29 tests, 0 failed`、`conformance.platform.outgoing_dnd_native_contract` `1 tests, 0 failed`、`app.args.` `4 tests, 0 failed`。
- **WSL `Lunivect-CI` `linux-gcc-release`（GCC 13.3.0，`-DLNV_WARNINGS_AS_ERRORS=ON`）**：
  - `lnv_platform_tests`、`lnv_all_cpp_unity`、`lnv_amal_full`、`lnv_amal_full_cpp` 构建通过。
  - `platform.host.`：`29 tests, 0 failed`。
  - `SDL_VIDEODRIVER=x11 xvfb-run` 多进程 `conformance.platform.outgoing_dnd_native_contract`（`fork()` 独立 XDND v5 目标子进程覆盖：>3 类型 `XdndTypeList`、`XdndPosition`/`Status`、滚轮 `4/5` 与非发起键 `3` 忽略、320 KiB ICCCM `INCR` 逐块字节校验、伪造非法 `target` `SelectionRequest`（`BadAtom`）、请求方立即销毁（`BadWindow`）、空闲 `wait_event(-1)` 及时唤醒、不允许动作过滤、`waiting_finished` 期间 `cancel_drag` 不发 `XdndLeave` 且保留 `XdndSelection`、`XdndProxy` 寻址）：`1 tests, 0 failed`。
  - `weston --backend=headless`（`weston 13.0.0`）：`1 tests, 0 failed`（诚实返回 `LNV_ERR_UNSUPPORTED`）。
  - 嵌套 `weston 13.0.0 --backend=x11 --use-pixman`（`xvfb-run` + `XTestFakeButtonEvent` 注入真实指针 press serial，独立 `libwayland-client` 客户端）：5/5 通过：
    - `cross_proc`（跨进程文本 + percent-encoded UTF-8 `text/uri-list` + 320 KiB 慢读异步非阻塞 `send` + 16×16 预览图标 + 空闲 `wait_event(-1)` 唤醒）：`PASS`（`accepted=1, action=COPY, result=0, wid=0`）；
    - `same_proc`（同进程自拖放文本）：`PASS`（`SAME DROP_TEXT='same-proc-wl'`, `accepted=1, action=COPY`）；
    - `release_race`（按下后先松开再调 `start_drag`）：`PASS`（返回 `LNV_ERR_PRECONDITION`）；
    - `ext_drop`（外部客户端向 SDL3 窗口拖入 `file:///tmp/lnv_wl_ext_drop.txt`）：`PASS`；
    - `drag_then_ext`（先执行一次自拖放销毁惰性 `wl_data_device`，再由外部客户端拖入文件）：`PASS`（证明销毁后路由正确归还给 SDL3）。
- **WSL `Lunivect-CI` `linux-clang-asan`（Clang 18.1.3，ASan + UBSan + LSan，`-DLNV_WARNINGS_AS_ERRORS=ON`）**：
  - `lnv_platform_tests`、`lnv_all_cpp_unity` 构建通过。
  - `platform.host.`：`29 tests, 0 failed`。
  - `SDL_VIDEODRIVER=x11 xvfb-run` 多进程 `conformance.platform.outgoing_dnd_native_contract`：`1 tests, 0 failed`（零泄漏/零 ASan/UBSan）。
  - `weston --backend=headless`：`1 tests, 0 failed`（仅抑制既有外部库 `libdecor-gtk.so` `gdk_set_allowed_backends` 8 字节泄漏，本分支零泄漏）。

## 未测试范围（诚实标注）

- **macOS (`src/platform/drag_out_cocoa.m`)**：**未在 macOS 真机或 macOS CI 上编译/运行测试**（需 macOS CI 核验 `-Werror -fno-objc-arc`，及真机手势验证跨进程拖放与取消阻断移动）。
- **Wayland `sway`（wlroots）与 `GNOME`（mutter）**：**未在 sway/wlroots 与 mutter 上测试**（当前 WSL `Lunivect-CI` 环境无 DNS/外网连接，`apt-get install sway mutter` 失败；仅在已安装的 `weston 13.0.0` 上完成实测）。
- **Wayland `start_drag` 竞争窗口分支**：`release_race` 探针中 SDL3 在 `start_drag` 前即已看到 `POINTER_UP`，命中了 `LNV_ERR_PRECONDITION` 分支；“合成器已处理松开而工作线程尚未收到 `wl_pointer.button(RELEASED)`”触发 150 ms `unacked_release_deadline_ns` 的竞态分支已在代码中实现但未在嵌套 weston 下确定性复现。
- **真实桌面跨进程鼠标拖放**：**未在真实桌面环境下完成跨进程鼠标拖放验收**（待审查者在 WSLg X11/Wayland 与 macOS 真机复测）。

## 手动拖放验收步骤

1. **macOS（`NSDraggingSession`）**：在按下/拖动超过阈值时调用 `lnv_platform_start_drag`（文本、绝对路径文件、自定义 MIME、可选预览图与 Retina 2×），拖向访达与编辑器，验证接收数据及缩放/热点/默认预览图正确、结束后单次收到 `LNV_EVENT_DRAG_OUT_COMPLETE`（`window_id == 0`）、放回本应用后原地再次点击不丢失；并在拖动中触发 `cancel_drag`（或销毁源窗口）确认访达无法移动/复制文件且仅收到 `{NONE, accepted=false}`。
2. **Linux X11（`SDL_VIDEO_DRIVER=x11`）**：拖向 Nautilus/Dolphin/VS Code/浏览器，验证文本/URI/大文件（> 256 KiB）接收、边拖边滚滚轮不误放置/取消、及 `Esc` 取消后鼠标状态正常。
3. **Linux Wayland（`SDL_VIDEO_DRIVER=wayland`）**：在 Mutter/KWin/Sway/WSLg/Weston 下验证跨进程拖放、同进程放置、预览图标及缩放、以及拖放结束前后外部文件拖入本应用窗口仍正常。

## 第 3 轮审查修复摘要（对应 PR #357 `issuecomment-7901201460`）

1. **X11 XI2 抓取修复（`src/platform/drag_out_x11.c`）**
   - **根因确认**：SDL3 X11 后端使用 XInput2 监听 `XI_ButtonPress`/`XI_ButtonRelease`/`XI_Motion`（`third_party/sdl3/src/video/x11/SDL_x11xinput2.c`），左键按下后 X 服务器建立 XI2 隐式抓取；此时再发核心协议 `XGrabPointer` 会被拒绝为 `AlreadyGrabbed`（`LNV_ERR_BUSY`），且在 `SDL_SetX11EventHook` 收到 `GenericEvent` 时 SDL3 已先调用 `XGetEventData`。此外在已由 SDL3 协商过 XI2 版本的同一 `Display *` 上以较低次版本重调 `XIQueryVersion(2, 0)` 会触发 `BadValue`。
   - **修复**：运行时按需 `dlopen("libXi.so.6", RTLD_LAZY | RTLD_LOCAL)`（零强链接依赖、不 `dlclose`）；优先以 `XIQueryDevice(XIAllMasterDevices)` 探测避免重调 `XIQueryVersion` 触发 `BadValue`（失败才回退 `XIQueryVersion(2, 0)`）。支持 XI2 时通过 `XIGetClientPointer` / `XIQueryDevice` 找到主指针及配对主键盘，以 `XIGrabDevice` 分别抓取 `XI_Motion | XI_ButtonRelease` 与 `XI_KeyPress`，并在 `lnv_x11_event_hook_` 中解析 `GenericEvent`（`XGenericEventCookie`）的 `XI_Motion` / `XI_ButtonRelease` / `XI_KeyPress`（不调 `XFreeEventData`，由 SDL3 负责释放）；释放时对称调用 `XIUngrabDevice`。服务器不支持 XI2 时保留核心 `XGrabPointer` / `XGrabKeyboard` 回退路径。
2. **跨平台启用 `drag-out-demo`（`examples/CMakeLists.txt`、`examples/drag-out-demo/main.c`）**
   - 移除 `WIN32` 限制（改为 `NOT ANDROID`），同步将 `_CRT_SECURE_NO_WARNINGS` 限定在 `WIN32` 并更新注释与默认演示文本（不再限定为 Win32 OLE）。
3. **真实抓取 GTK3 + XTest 端到端回归测试（`tests/conformance/platform/test_platform_sdl3.c`）**
   - 新增 `test_linux_x11_xi2_gtk3_xtest_`（接入 `conformance.platform.outgoing_dnd_native_contract` X11 分支）：`fork()` 独立子进程在 `GDK_BACKEND=x11` 下经 `dlopen` 加载 `libgtk-3.so.0` / `libgdk-3.so.0` / `libgobject-2.0.so.0` / `libglib-2.0.so.0` 创建真实 GTK3 拖放目标窗口，父进程经 `dlopen("libXtst.so.6")` 用 XTest 注入真实鼠标按下、拖动、滚轮、Esc 与松开，且保持 **`no_grab_for_test = false`**（走真实 `XIGrabDevice` 抓取）。覆盖：文本、文件（`text/uri-list`）、拖动中滚轮（4/5 键不终止拖放且松开正常送达）、Esc 取消（`accepted=false`、`action=NONE`、目标零收包）。
4. **同步 `origin/main`**：合入 `origin/main` `fc997a2b9`（解决 `platform_internal.h`、`test_platform_host.c` 两侧新增字段/用例的纯增量冲突）。

### 第 3 轮验证结果

- **真实 `drag-out-demo` + GTK3 + XTest 探针**（Xvfb 1600×900×24、`SDL_VIDEO_DRIVER=x11`、`GDK_BACKEND=x11`）：TEXT / FILE / WHEEL / ESC 四项全部通过（`accepted=1`、`action=1`、`result=0`；ESC `accepted=0`、`action=0`、目标未收到数据）。
- **WSL `linux-gcc-release`（`-DLNV_WARNINGS_AS_ERRORS=ON`）**：`lnv_platform_tests`、`drag-out-demo`、`lnv_all_cpp_unity` 构建通过；`platform.host.` **32/32 通过**；`xvfb-run` 下 `conformance.platform.outgoing_dnd_native_contract`（含真实 `XIGrabDevice` + GTK3 + XTest 四场景）**1/1 通过**。
- **WSL `linux-clang-asan`（ASan + UBSan + LSan，`-DLNV_WARNINGS_AS_ERRORS=ON`）**：`lnv_platform_tests`、`drag-out-demo` 构建通过；`platform.host.` **32/32 通过**；`xvfb-run` 下 `conformance.platform.outgoing_dnd_native_contract` **1/1 通过**（零 ASan/UBSan/LSan 报错）。
- **Android NDK r30 `android-arm64-release`**：`lunivect_platform` 构建通过。
- **Windows `win-msvc-debug` 与 `win-clang-debug`（LLVM 21.1.0）**：`lnv_platform_tests`、`drag-out-demo` 构建通过。
- **未测试项**：Wayland sway/wlroots 与 mutter 继续标注“未测试”；macOS 实际构建与拖放待 macOS CI 及真机验收。
