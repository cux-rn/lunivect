# 交接：第 3 批 · 拖放代码审查修复（KI-1214–KI-1225，含第 2 批复核 KI-1213）

- **日期**：2026-12-27
- **分支**：`neon/scan-fixes-1`（接在第 2 批之上；第 4 批将继续接在此分支上）
- **状态**：implemented (untested on macOS, Android, iOS)
- **作者**：Neon

本批处理拖放模块代码审查报告（`61-drag.md`）中的全部 12 处问题（第 5 条经核查为误报，未登记 KI），新登记编号 `KI-1214`–`KI-1225`，并在同一分支补修了第 2 批审查复核定案的 `KI-1213`。

## 已修复（12 项 + `KI-1213` 复核）

| KI | 模块 / 摘要 | 新增 / 更新用例 | 改前失败确认 |
|---|---|---|---|
| `KI-1214` | `src/ui/ui_reorder.c`：`lnv_uidrag_can_move_` 增加 `\|\| d->asking != 0u`，在 `onDragOver`/`onDrop` 回调期间拒绝行移动命令 | `ui.reorder.commands_in_drop` | 改前失败 21 项 |
| `KI-1215` | `src/ui/ui_internal.h`、`ui_tree.c`、`ui_drag.c`：新增 `ui->no_destroy_depth` 保护 `host.start`，并把拖放回调与 `lnv_ui_start_drag`/`lnv_ui_cancel_drag`/`lnv_ui_drag_out_finished`/`lnv_ui_drop_input` 纳入 `lnv_ui_begin_call_`/`lnv_ui_end_call_` 保护 | `ui.drag.destroy_in_callbacks`（含 Release `-DNDEBUG` 实调 `lnv_ui_destroy`） | 改前失败 12 项 |
| `KI-1216` | `src/ui/ui_drag.c`：`WANT_OUT_` 仅在 `d->head.has_pointer` 为真时切换，并在 `lnv_uidrag_step_` 对指针已释放的内部拖放补不变量取消 | `ui.reorder.tabs_stuck_on_release`、`tree_stuck_on_release`、`list_stuck_on_release`、`random_callbacks_release` | 改前分别失败 4、4、4、3 项 |
| `KI-1217` | `src/ui/ui_drag_text.c`：同文档内部放置前用 `lnv_uidrag_text_sum_skip_` 校验哈希（跳过 `[lo, lo + put_len)`），按 `inside ? p->put_len : p->text_len` 删除，避免删短或误走 `lnv_uidrag_text_back_` 污染单行控件 | `ui.text_drag.same_document_multiline_inside` | 改前失败 18 项 |
| `KI-1218` | `src/platform/drop_in_win32.c`：去掉整次拖放的 `files` 标志，改为在 `lnv_w32i_drop_` 依据实际接受的类型是否为 `"text/uri-list"` 设置 `*out_files` | 更新 `win32_clip_iso_drops.c` `iso_drops_formats_` | 改前失败（line 704） |
| `KI-1219` | `src/core/transfer_internal.h`、`src/core/transfer.c`、`src/platform/platform.c`、`src/ui/ui_drag.c`：下沉 RFC-0026 MIME 规范化到 `lnv_transfer_mime_canonicalize_`，UI offer 复用并拒绝非法/规范重复类型（含与 `files` 的 `"text/uri-list"` 冲突）；更新原测试旧宽松行为的 `test_offer` 与 `test_files_made_late` | `ui.drag.offer_mime_validation` | 改前失败 14 项 |
| `KI-1220` | `src/ui/ui_drag_internal.h`、`ui_drop.c`、`ui_drag.c`：提取共享 `lnv_uidrag_drop_stays_`，供 `lnv_uidrag_let_go_` 与 `lnv_uidrag_lands_` 共用，系统拖放落回原槽位时不再派发 `onDrop` | `ui.reorder.system_drag_back_to_same_slot` | 改前失败 4 项 |
| `KI-1221` | `src/ui/ui_drag_internal.h`、`ui_reorder.c`、`ui_drop.c`、`ui_drag_draw.c`：新增显式 `own_mark` 标志（仅 `TabView` 抬起标签时为真），`lnv_uidrag_draw_` 改用 `!e->own_mark` 替代 `mark.w <= 0 \|\| mark.h <= 0`；测试边界约束在 128×96 画布内 | `ui.drag.custom_drop_place_line` | 改前失败 4 处像素断言 |
| `KI-1222` | `src/platform/drag_out_win32.c`：`lnv_win32_window_covered_` 先检查 `isfinite`（含 `scale`），以 `double` 计算并夹紧至 `[LONG_MIN, LONG_MAX]` 再转 `LONG` | `win32_clip_iso_out.c` `iso_out_where_` | 改前失败（`g_iso_window_at_calls_ == 0u`） |
| `KI-1223` | `src/ui/ui_drag.c`：`lnv_ui_drop_input` 在 `LNV_VERIFY_ARG` 前清零 `out->action`/`out->type`；已通查其余 `ui_drag.h` 与 `platform.h` 含错误输出约定的函数，均已在校验前清零 | `ui.drag.foreign_errors` | 改前失败 2 项 |
| `KI-1224` | `src/platform/drag_out_win32.c`：先以 `CoGetApartmentType` 拒绝 MTA，随后一律成对调用 `OleInitialize(NULL)` / `OleUninitialize()` | `win32_clip_iso_out.c` `iso_out_ole_sta_` | 改前失败（COM-only STA 上 `OleInitialize` 探针返回 `S_OK` 与预期不符） |
| `KI-1225` | `src/platform/drop_in.h`、`src/platform/drop_in_win32.c`：先写入 `fn`/`user` 再调用 `RegisterDragDrop`/`CoCreateInstance`，并在 `lnv_w32i_begin_` 将 `fn == NULL` 视为拒绝 | `win32_clip_iso_drops.c` `iso_drops_null_fn_` | 改前崩溃 `0xC0000005` |
| `KI-1213` | `src/core/settings.c`（第 2 批审查复核）：流式版本探测仅接受整数+可选小数，指数与畸形数字标 `unclear`（超限大文件返 `LNV_ERR_IO` 不改名不覆盖；小文件交 JSON 解析器并按数值判断 `> 1` 为高版本） | `settings.version_probe_exponents_and_malformed` | 改前失败 29 项 |

## 误报核查（未登记 KI）

- `61-drag.md` 第 5 条（`ui_drag_text.c:302-322` `lnv_uidrag_text_same_`）：单行 `TextField` 内 `lnv_uidrag_text_drop_` 与 `lnv_uidrag_text_gone_` 均对 `p->text` 的换行做归一化或由 `KI-1217` 覆盖，原报告假定的不匹配情形并不成立。

## 现有测试调整说明

- `tests/conformance/platform/win32_clip_iso_drops.c`（`KI-1218`）：原 `iso_drops_formats_` 在 `o->want = "text/plain"` 时断言旧的整次拖放 `files == true` 行为，已按新规格更新为仅在接受 `"text/uri-list"` 时为真。
- `tests/ui/test_ui_drag.c`（`KI-1219`）：原 `test_offer`（重复 `"image/png"`）与 `test_files_made_late`（`desc.files` 与 `offer` 同时含 `"text/uri-list"`）测试旧的静默去重行为，已按新规格更新。

## 验证记录

- **Windows Debug**：
  - `lnv_win32_clip_iso_helper --suite-drops`：PASS（退出码 0）
  - `lnv_win32_clip_iso_helper --suite-out`：PASS（退出码 0）
  - `lnv_ui_tests ui.drag. ui.text_drag.`：**192/192 PASS**（修改 `test_ui_effects.c` 像素边界后重跑 `ui.drag.custom_drop_place_line`：**1/1 PASS**）
  - `lnv_ui_tests ui.reorder.`：**157/157 PASS**
  - `lnv_ui_tests ui.effects. ui.focus`：**28/28 PASS**
  - `LNV_TEST_DERIVED=1` `lnv_ui_tests ui.scroll. ui.touch. ui.reorder. ui.tabs. ui.widgets.basic. ui.widgets.controls. ui.widgets.extended.`：**288/288 PASS**
  - `lnv_unit_tests transfer.`：**5/5 PASS**
  - 系统盘非 `AppData` 独立临时目录重跑 `lnv_unit_tests settings.` 及第 2 批 5 项系统盘用例（跑完已删除）：**28/28 PASS**
- **Linux Clang ASan+UBSan+LSan（WSL，使用 CI 同款 `LD_PRELOAD=/usr/lib/x86_64-linux-gnu/libvulkan_lvp.so` + `LSAN_OPTIONS=suppressions=.../tests/sanitizers/lsan.supp`）**：
  - `lnv_ui_tests ui.drag. ui.text_drag. ui.reorder.`：**349/349 PASS**（0 泄漏、0 ASan/UBSan 报错）
  - `lnv_unit_tests settings. transfer.`（非 root `nobody`）：**26/26 PASS**（0 泄漏、0 ASan/UBSan 报错）
- **Linux GCC Release（WSL，`-DNDEBUG`）**：
  - `lnv_ui_tests ui.drag.destroy_in_callbacks ui.drag.offer_mime_validation ui.drag.custom_drop_place_line ui.reorder.system_drag_back_to_same_slot ui.text_drag.same_document_multiline_inside`：**5/5 PASS**
- **静态检查与合并单文件**：
  - `clangcl-tests.sh`（全部 18 个改过的 `.c`）与 `clang-cl` 查 `win32_clip_iso_{drops,out}.c`：全清
  - `gccsyn.sh`（全部 7 个改过的单测 `.c`）与严格 GCC `-std=c17 -D_GNU_SOURCE -Werror`（全部 8 个改过的 `src/*.c`）：退出码 0
  - `gccamal.sh`：退出码 0；`clangamal.sh`（C/C++ render2d 与 full 4 项）：退出码 0
- **仓库检查**：`check_repo.py`、`check_abi.py --check`、`check_registered_tests.py`、`known_issues.py check --no-table` 均通过；WSL 进程检查无残留。
- **未测平台**：macOS、Android、iOS。
