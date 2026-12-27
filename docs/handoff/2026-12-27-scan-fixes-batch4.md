# 交接：第 4 批 · 剪贴板、热键、回收站与文件夹修复（KI-1226–KI-1242、KI-2106，含第 3 批审查复核）

- **日期**：2026-12-27
- **分支**：`neon/scan-fixes-1`（接在第 3 批之上）
- **状态**：implemented (untested on macOS, Android, iOS)
- **作者**：Neon

本批先按第 3 批审查意见修正了 3 处遗留细节，随后处理剪贴板、热键、回收站与文件夹代码审查报告（`62-exchange.md`）中的全部问题：新登记 `KI-1226`–`KI-1242`，其中 `KI-1239`（macOS 回收站）按指示仅登记不改，其余 16 项与 `KI-2106`（3 点）全部按 TDD 顺序修复并验证。

## 第 3 批审查复核（3 项）

| 项目 | 改动摘要 | 用例与改前确认 |
|---|---|---|
| 复核 #1（`KI-1215`） | `src/ui/ui_drag.c`：`lnv_uidrag_hand_over_` 在 `lnv_ui_end_call_` 收掉推迟销毁节点后检查 `d->serial != serial`；若拖动已结束则恢复 `lnv_ui_begin_call_`、归还 `p->refs` 并释放 payload，直接返回而不调用 `d->host.start` | `ui.drag.destroy_in_callbacks`（新增 `way == 7`）；改前失败 2 项 |
| 复核 #2（`KI-1219`） | `src/ui/ui_drag_internal.h`、`ui_drag.c`、`ui_drop.c`：`LnvUiDragPayload_` 保留规范化 `types` 用于匹配与事件，仅在存在大小写/空白差异时额外保存 `offer_types` 原样传给 `provide`（相同字符串不复制）；`lnv_ui_drop_accept` 先规范化 MIME 再匹配，非 MIME 格式原样比较 | `ui.drag.offer_mime_validation`（增测 `Text/HTML`、`text/html; Charset=x` 与大小写敏感参数值）；改前失败 18 项 |
| 复核 #3 | `src/platform/platform.c`：将函数内 `(void)sizeof(char[...])` 替换为文件作用域 `LNV_STATIC_ASSERT` | 静态断言在编译期验证 |

## 第 4 批已修复（16 项 + `KI-2106`；`KI-1239` 仅登记未改）

| KI | 模块 / 摘要 | 新增 / 更新用例 | 改前失败确认 |
|---|---|---|---|
| `KI-1226` | `src/platform/hotkeys_x11.c`：三个全局错误处理器状态改为 `LnvAtomic*`（函数指针通过 `LnvAtomicU64` + `memcpy` 严守 ISO C），安装 `before` 后再发布 `trap_dpy`，恢复处理器前将 `trap_dpy` 清为空，留在链上时所有错误转发给 `before` | `conformance.platform.hotkeys_x11_other_library` | 改前失败 2 项（SDL 自身 `dpy` 错误被吞） |
| `KI-1227` | `src/platform/clipboard_offer.c`：新增统一能力查询 `lnv_clip_has_cap_`，宿主后端检查 `p->host.*`，缺 `has_clipboard_format` 时直接读取 | `platform.host.offer_other_hosts`、`platform.host.read_async_other_hosts` | 改前分别失败 2 项、4 项 |
| `KI-1228` | `src/core/transfer_internal.h`、`transfer.c`、`src/platform/clip_formats.c`、`win32_formats.c`：新增零分配 `lnv_transfer_utf8_sanitized_fits_`，HTML 三段及 `LNV_W32_UTF8_` 在分配前先验原始与清洗后总长不超 `LNV_TRANSFER_MAX_BYTES` | `platform.host.clip_html_limits`（0 分配配额跟踪分配器） | 改前失败 2 项（报 OOM 而非 `LIMIT_EXCEEDED`） |
| `KI-1229` | `src/platform/clipboard_offer_win32.c`：`lnv_win32_clip_offer_flush_` 在生成前、生成后及 `OpenClipboard` 后检查 `GetClipboardOwner()`，失主即当场释放 offer 不再生成 | `win32_clip_iso_offers.c` `iso_offers_in_the_middle_` | 改前失败（line 662） |
| `KI-1230` | `src/platform/backend_sdl3.c`：提取共享 `lnv_sdl_mime_matches_`，供快照查询、通告检查与 `lnv_sdl_clipboard_resolve_mime_` 复用，枚举 `SDL_GetClipboardMimeTypes` 做规范等价解析，且 0 字节 `text/plain` 与 `text/plain;charset=utf-8` 互认 | `conformance.platform.clipboard_mime_sdl3` | 改前失败 13 项（WSL Xvfb） |
| `KI-1231` | `src/platform/hotkeys_x11.c`：`lnv_x11_hotkeys_event_` 收到同键码但修饰键不匹配的 `KeyPress` 时清除 `down`/`unsure` | `conformance.platform.hotkeys_x11_focus` | 改前失败 1 项（普通按键 `KEY_UP` 被吞） |
| `KI-1232` | `src/platform/hotkeys.c`：`lnv_hotkeys_replace_` 仅在 `same_id` 为真时沿用 `old->serial`，换 `id` 则取消旧登记并分配新 `serial` | 更新 `platform.hotkeys.replace` | 改前失败 5 项 |
| `KI-1233`、`KI-2106` | `src/platform/trash_linux.c`、`src/core/files_ops.c`：共享卷 `.Trash` 须属 root 或当前用户；拒绝组/其他可写的卷回收站及卷内 `info`/`files` 符号链接；用户 `$XDG_DATA_HOME/Trash` 允许链接但 `files` 跨卷时返 `LNV_ERR_UNSUPPORTED`；改名报错但目标已就位且源已消失时保留 `.trashinfo` 并返 `LNV_OK`；`files_is_one_name_` 增加父目录同一性校验修复跨目录同名硬链接误报成功 | `platform.trash.half`、`other_volume`、`home_unusable`、`no_trash`；`files_ops.rename` | 改前 4 项回收站用例共失败 26 项，`files_ops.rename*` 失败 3 项（WSL `nobody`） |
| `KI-1234` | `src/platform/folders.c`：`lnv_user_dir_` 支持 `XDG_*_DIR="$HOME"` 禁用语法，且先扫描闭合引号再清空 `out`，跳过缺右引号行不影响前值 | 更新 `platform.folders.user_dirs_text`、`user_dirs` | 改前共失败 11 项（WSL） |
| `KI-1235` | `src/platform/hotkeys_x11.c`：PC 键盘 `lnv_hotkeys_sdl_scancode_` 返回 0 时直接返回 0（`LNV_ERR_UNSUPPORTED`），不再回落 `XKeysymToKeycode` 跨组误抓 | `conformance.platform.hotkeys_x11_second_layout` | 改前失败 2 项（WSL Xvfb） |
| `KI-1236` | `src/platform/hotkeys_win32.c`、`hotkeys_macos.c`、`hotkeys.c`：校验 `SDL_GetCurrentVideoDriver()` 为 `"windows"`/`"cocoa"`/`"x11"`/`"wayland"`，无头驱动下（含 Linux 同设 `WAYLAND_DISPLAY`）返回 `LNV_ERR_UNSUPPORTED` | 更新 `conformance.platform.hotkeys_no_display` | Windows 改前失败 2 项；Linux Xvfb 复验通过（未在 macOS 测试） |
| `KI-1237` | `src/platform/win32_formats.c`：0 字节 DIB/DIBV5/HTML/CF_HDROP 返回 `LNV_ERR_INVALID_DATA`，纯文本/字节仍为空 | `platform.host.clip_bitmaps` | 改前失败 16 项 |
| `KI-1238` | `src/core/transfer.c`：Windows `file:` URI 先解码进带前缀余量的缓冲再剥除 `/` 或 `localhost\` 并校验 4096 字节上限 | 更新 `transfer.limits` | 改前失败 9 项 |
| `KI-1240` | `src/platform/clipboard_offer.c`：`lnv_clip_offer_copy_` 规范化全部输入并对 `0..i-1` 查重后再跳过纯文本别名 | `platform.host.offer_arguments` | 改前失败 2 项 |
| `KI-1241` | `src/platform/trash_win32.c`、`include/lunivect/folders.h`、`docs/api/reference/platform.md`：按 `GetFinalPathNameByHandleW(..., VOLUME_NAME_GUID)` 解析的真实卷根 `\\?\Volume{GUID}\` 调 `GetDriveTypeW`，`DRIVE_REMOVABLE` 返 `LNV_ERR_UNSUPPORTED` | `platform.trash.off`（含挂载点/联接点替身断言） | 改前失败 4 项 |
| `KI-1242` | `src/platform/hotkeys_internal.h`、`hotkeys.c`、`hotkeys_macos.c`、`hotkeys_x11.c`：与 X11 共用 `lnv_hotkeys_sdl_scancode_` 做反向校验（`implemented (untested on macOS)`，待 macOS CI 覆盖） | X11 `hotkeys_x11_*` 回归通过；未在 macOS 上测试 | — |
| `KI-1239` | 仅登记 `open`（macOS `trash_macos.c`），按要求未改代码 | — | — |

## 现有测试调整说明

- `tests/platform/test_hotkeys.c`（`KI-1232`）：`test_hotkeys_replace` 原断言换 `id` 时复用 `serial` 且不增 `adds`/`removes`，已按新规格更新为重新登记并校验旧 `serial` 被忽略。
- `tests/platform/test_folders.c`（`KI-1234`）：`test_user_dirs_text` 原 4 行用例测试旧的无右引号截断接收与 `"$HOME"` 返 `NOT_FOUND` 行为，已按新规格更新。
- `tests/conformance/platform/test_hotkeys_sdl3.c`（`KI-1236`）：`test_no_display` 去掉 Windows/macOS 的跳过分支和 Linux `WAYLAND_DISPLAY` 跳过条件，改为全平台断言 `LNV_ERR_UNSUPPORTED`。
- `tests/unit/test_transfer.c`（`KI-1238`）：`test_limits` 移除原先 `#if defined(_WIN32) n--;` 变通写法，验证完整 4096 字节盘符路径往返。

## 验证记录

- **Windows Debug**：
  - `lnv_platform_tests platform.host. platform.folders. platform.hotkeys. platform.trash. conformance.platform.hotkeys_no_display`：**96/96 PASS**
  - 隔离 WindowStation Win32 剪贴板套件（逐项运行：`mime_sdl3`、`image_sdl3`、`files_and_html_win32`、`offers_win32`、`reads_win32`、`drops_win32`、`drags_out_win32`）：**7/7 PASS**
  - `lnv_unit_tests transfer. files_ops.rename`：**8/8 PASS**
  - `lnv_ui_tests ui.drag. ui.text_drag. ui.reorder.`：**349/349 PASS**
  - `LNV_TEST_DERIVED=1` `lnv_ui_tests ui.scroll. ui.touch. ui.reorder. ui.tabs. ui.widgets.basic. ui.widgets.controls. ui.widgets.extended.`：**288/288 PASS**
  - 系统盘非 `AppData` 独立临时目录（跑完已删除）：`platform.trash.` **10/10 PASS**、`files_ops.rename` **3/3 PASS**
- **Linux Clang ASan+UBSan+LSan（WSL）**：
  - `lnv_ui_tests ui.drag. ui.text_drag. ui.reorder.`（`LD_PRELOAD=libvulkan_lvp.so` + `lsan.supp`）：**349/349 PASS**（0 泄漏）
  - `lnv_unit_tests transfer. files_ops.rename`（非 root `nobody`）：**11/11 PASS**（0 泄漏）
  - `lnv_platform_tests platform.host. platform.folders. platform.hotkeys. platform.trash.`（非 root `nobody`）：**105/105 PASS**（0 泄漏）
  - Xvfb（`detect_leaks=0`）：`conformance.platform.hotkeys` + `conformance.platform.x11_hook` **14/14 PASS**；`conformance.platform.clipboard` **8/8 PASS**
- **Linux GCC Release（WSL）**：
  - `lnv_unit_tests transfer. files_ops.rename`（`nobody`）：**11/11 PASS**
  - `lnv_platform_tests platform.host. platform.folders. platform.hotkeys. platform.trash.`（`nobody`）：**105/105 PASS**
  - Xvfb：`conformance.platform.hotkeys` + `x11_hook` + `clipboard`：**22/22 PASS**
- **静态检查与合并单文件**：
  - `clangcl-tests.sh`（15 个修改的 `.c`）：`all clean`；`clang-cl` 带 SDL3/platform 头文件查 11 个平台/一致性 `.c`：0 警告 0 错误
  - `gccsyn.sh`（12 个测试与源码 `.c`）：`rc=0`（`files_ops.c` 需 `-D_GNU_SOURCE`，已在 `neon-gcc`、`neon-b2-asan`、`gccamal`、`clangamal` 下 `-Werror` 通过）
  - `gccamal.sh`（full C17 `-O3`）：`gcc rc=0`
  - `clangamal.sh`：`clang render2d rc=0`、`clang++ render2d rc=0`、`clang full rc=0`、`clang++ full rc=0`
- **仓库检查**：`check_repo.py`、`check_abi.py --check`、`check_registered_tests.py`、`known_issues.py check --no-table` 均通过；WSL 进程检查无本会话残留。
- **未测平台**：macOS（含 `KI-1236` macOS 分支、`KI-1242`）、Android、iOS。
