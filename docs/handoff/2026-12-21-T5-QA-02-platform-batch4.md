# 2026-12-21 T5-QA-02 — 桌面平台（41）、并发（46 B1/B4/B5）与 `condattr_setclock` 修复

分支：`neon/T5-QA-02-platform-batch4`（PR `#381`）。

## 修复范围

| 来源 | KI | 文件 | 修复摘要 |
| :--- | :--- | :--- | :--- |
| `41#1` / `46 B1` | `KI-1040` | `src/platform/system_prefs_cocoa.m` | 通知观察者改用 `[NSOperationQueue mainQueue]`，并通过带锁 ObjC 持有者 `LnvCocoaSysPrefsHolder_` 在销毁时清空 `_state`，避免后台线程通知与销毁竞争导致释放后使用（未在 macOS 本机测试，待 macOS CI 验证） |
| `41#2` | `KI-1041` | `src/platform/backend_sdl3.c` | 在第二次调用 `GetUserPreferredUILanguages` 前保存分配长度 `alloc_wlen`，避免 `wlen` 被改写后触发 `lnv_free` 尺寸不匹配 panic |
| `41#4` | `KI-1042` | `src/platform/platform.c` | 事件队列消费至 `head >= 64 && head * 2 >= queue.count` 时压缩队列与字符串池，防止“取 1 推 1”持续增长 |
| `41#5` | `KI-1043` | `src/platform/drag_out_win32.c` | 预览热点在 `double` 下计算并钳位到 `[0, w-1]` / `[0, h-1]` 后再转 `LONG` |
| `41#6` | `KI-1044` | `src/platform/drag_out.c` | 记录 `last_completed_drag_id`，丢弃 `active_drag_id` 清零后迟到的重复 `LNV_EVENT_DRAG_OUT_COMPLETE` |
| `41#9` | `KI-1045` | `src/platform/system_prefs_win32.c`、`src/platform/system_prefs_linux.c`、`src/platform/backend_sdl3.c` | 系统偏好变更时推送 `SDL_Event` 唤醒 `SDL_WaitEventTimeout`（含 `timeout=-1` 空闲等待） |
| `41#10` | `KI-1046` | `src/platform/clipboard_win32.c` | `lnv_win32_clip_find_open_fmt_` 改用 `_stricmp` 与 `RegisterClipboardFormatA` 大小写语义一致 |
| `41#12` | `KI-1047` | `src/platform/platform.c` | `lnv_platform_window_native_surface` 补齐属主线程检查；`set_size` 将线程与存活检查前移至参数校验之前 |
| `41#15` | `KI-1048` | `src/platform/platform.c` | `lnv_platform_window_get_insets` 补齐窗口存活检查并写回 `copy_n` |
| `41#16` | `KI-1049` | `src/platform/clipboard_win32.c`、`src/platform/drag_out_win32.c` | 导出并复用 `lnv_win32_clip_dib_prefix_size_` 处理 `bfOffBits` 间隙，并在创建拖拽外壳时校验 `image/bmp` 拒绝无效载荷 |
| `41#17` | `KI-1050` | `src/platform/locale.c` | 扩展子标签 singleton 之后停止大写；`@modifier` 脚本插在 3 字母 extlang 之后；大小写无关去重（`lnv_loc_ascii_ieq_both_`） |
| `41#18` | `KI-1051` | `src/platform/clipboard_cocoa.m` | 为 macOS 10.x（无 `UTType` API）补常用 UTI→MIME 映射表（未在 macOS 本机测试，待 macOS CI 验证） |
| `41#19` | `KI-1052` | `src/platform/tray.c` | `lnv_platform_tray_set_tooltip` 超长返回 `LNV_ERR_LIMIT_EXCEEDED` |
| `41#20` | `KI-1053` | `src/platform/platform.c` | `lnv_platform_preferred_locales` 向宿主回调传临时 `LnvStrBuf`（预填 `orig_len` 保持缩容检测），校验通过后再回写调用方缓冲 |
| `41#21` | `KI-1054` | `src/platform/system_prefs_linux.c` | 将 `dbus_bus_get_private`、异步 `dbus_bus_add_match(..., NULL)`、初始 portal 查询与 `poll` 移入 `LnvThread` 后台线程（`pipe2(O_CLOEXEC)`、2 s 超时与退避重试、优先 `org.freedesktop.appearance/reduced-motion` 再回退 `org.gnome.desktop.interface/enable-animations`）；portal 读取改为非阻塞 `dbus_connection_send` + `poll(stop_pipe, dbus_fd)` 并在每次读前检查 `stop`、超时即中止本轮刷新，读取等待期间销毁在数毫秒内返回（仅 connect/SASL 握手挂起仍可能等待至 libdbus 默认 25 s） |
| `46 B4` | `KI-1055` | `src/gpu/common/gpu_internal.h`、`swapchain.c`、`recovery.c` | `LnvGpuSwapchain.format` 改为 `LnvAtomicU32`，保留 `lnv_gpu_swapchain_format` `@thread any-thread` 契约 |
| `46 B5` | `KI-1056` | `src/media/audio_feeder.c` | `lnv_media_audio_feeder_destroy` 在锁内取出 `active`/`queued_next` 后解锁再调用 `lnv_mr_cancel_` |
| `46` 待确认 | `KI-1057` | `src/core/thread.c` | `lnv_cond_init` 检查 `pthread_condattr_setclock` 返回值，失败返回 `LNV_ERR_UNSUPPORTED` |
| `T5-OPUS-T` | `KI-1095` | `src/platform/backend_sdl3.c` | 仅当 `SDL_GetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER) == NULL` 时默认设为 `"1"`（默认允许屏保，不覆盖嵌入方预设值；视频/游戏按需防休眠见 `RFC-0032` §2.3） |

## 测试与验证状态

- **平台单元测试与一致性测试（Round 043 复跑）**：
  - `win-msvc-debug`：`platform.host.` 34/34、`conformance.platform.system_prefs_smoke` 1/1（含 `41#9` `WM_DWMCOLORIZATIONCOLORCHANGED` 空闲唤醒）、`outgoing_dnd_native_contract` 1/1（含 `41#5` 热点钳位与 `41#16` `BITMAPV5HEADER` `CF_DIBV5`+`CF_DIB` `QueryGetData`/`GetData`）、`clipboard_mime_sdl3` 1/1（含 `41#10` 大小写无关 MIME 参数值查找）、`clipboard_image_sdl3` 1/1、`screensaver_allowed_by_default` 1/1 均通过。
  - `win-clang-debug`（`-Werror`）：上述 6 组测试全部通过。
  - WSL `linux-gcc-release`：`platform.host.` 35/35（含 `platform.host.linux_fake_dbus_sysprefs`）、`conformance.platform.system_prefs_smoke` 1/1、`screensaver_allowed_by_default` 1/1 均通过。
  - WSL `linux-clang-asan`（ASan+LSan+UBSan `-Werror`）：`platform.host.` 35/35（0 错误、0 泄漏）、`conformance.platform.system_prefs_smoke` 1/1、`screensaver_allowed_by_default` 1/1 均通过。
- **`46 B4` / `46 B5` / `thread.c` 附加验证**：
  - `win-msvc-debug`：`thread.` 9/9、`media.player.` 11/11、非 Vulkan `gpu.` 87/87（含 `gpu.frames.swapchain`、`gpu.frames.device_recovery`、`gpu.d3d11.recover`、`gpu.d3d12.recover`）通过；`lnv_all_cpp_unity` 通过。
  - `win-clang-debug`（`-Werror` + `lnv_all_cpp_unity`）：`thread.` 9/9、`media.player.` 11/11、非 Vulkan `gpu.` 87/87 通过。
  - WSL `linux-gcc-release`：`thread.` 9/9、`media.player.` 11/11 通过（首跑冷启动后 `seek_and_scrub` 出现一次瞬时节流抖动，复跑通过）。
  - WSL `linux-clang-asan`（ASan+LSan+UBSan `-Werror`）：`thread.` 9/9（0 错误、0 泄漏）、`media.player.` 11/11（0 ASan/UBSan 错误，0 Lunivect 泄漏；仅已知 112 B `2x56 B` `<unknown module>` Mesa llvmpipe 泄漏）。
- **macOS**：`system_prefs_cocoa.m`（`41#1` / `46 B1`）与 `clipboard_cocoa.m`（`41#18`）未在 macOS 本机测试，待 PR 的 macOS CI 验证。
- **Linux portal 异步启动行为变化（`41#21` / `KI-1054`）**：`lnv_platform_create` 返回后首次 `lnv_platform_system_prefs` 可能暂时拿不到 portal 值（`known_mask == 0`），待后台 `LnvThread` 完成非阻塞读取与退避重试后通过 `LNV_EVENT_SYSTEM_PREFS_CHANGED` 通知应用刷新。portal 读取等待期间（`dbus_connection_send` + `poll(stop_pipe, dbus_fd)`）调用 `lnv_platform_destroy` 会立即唤醒退出（假 D-Bus 2 s 挂起读实测 `< 500 ms` 返回且仅发起 1 次读取）；仅当会话总线 socket 在 `dbus_bus_get_private` 连接/SASL 握手阶段只接受连接不响应时，`lnv_thread_join` 仍可能等待至 libdbus 默认 25 s 超时（`KI-1054` 已如实标为 `partial`）。
- **`41#1` / `41#9` 回归说明**：`system_prefs_win32.c` 的跨线程 `WM_DWMCOLORIZATIONCOLORCHANGED` 唤醒已在 `conformance.platform.system_prefs_smoke` 实测通过（`WM_SETTINGCHANGE` 跨线程 `PostMessageW`/`SendNotifyMessageW` 受 Win32 限制返回 `1159` `ERROR_MESSAGE_SYNC_ONLY`，故测试使用同走唤醒分支的 `WM_DWMCOLORIZATIONCOLORCHANGED`）；真实桌面广播行为与 macOS `system_prefs_cocoa.m` 仍需真机/CI 验证。
