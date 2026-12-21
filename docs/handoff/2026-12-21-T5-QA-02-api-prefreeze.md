# 2026-12-21 — `T5-QA-02`：公共 API 冻结前整理（Batch 4 `45-api`）

- 分支：`neon/T5-QA-02-api-prefreeze`（基于 `main` `cd5a187fc`）
- 状态：`in progress`（待开 PR，待审名额 6/6 已满）
- 关联 KI：`KI-1081`–`KI-1093`（全部已解决）

## 完成范围

对照 `45-api` 核实清单全部 13 条确认项（含 3 条 P1 定案）及 `DECISIONS.md` / `RFC-0021` 修订：

1. **A1（P1，`KI-1081`）**：
   - `LnvAllocator` 在 1.x 冻结为 ③ 类（无尾部增长），`LnvTrackingAllocator` 保持按值内嵌（`core/alloc.h`、`RFC-0021` §2.2/§4.2）。
   - `LnvFileSystem` 保持 ① 类，`LnvDirFileSystem` 改为不透明 `lnv_dir_file_system_create(const LnvAllocator *allocator, const char *root, LnvFileSystem **out_fs)` / `lnv_dir_file_system_destroy(LnvFileSystem *fs)`（`core/fs.h`、`src/core/fs.c`）；同步更新全部调用方（`examples/layout-demo/main.c`、`tests/game2d/test_game2d.c`、`tests/unit/test_pak.c`、`tests/unit/test_fs_context.c`、`tests/layout/test_layout_runtime.c`、`tests/abi/test_abi_layout.c`、`docs/guides/04-layout-workflow.md`）。
   - `LnvAppDesc::theme_options` 由按值改为 `const LnvBuiltinThemeOptions *`（`NULL` 为默认，创建时按 `min(size, sizeof)` 拷贝；`app.h`、`src/app/app.c`、`tests/app/test_app.c`）。
2. **A3（P1，`KI-1082`）**：`src/core/pak.c:703`（`!=`）改为 `desc->size < LNV_PAK_OPEN_DESC_SIZE_1_0` 并按 `min(desc->size, sizeof(d))` 拷贝；`src/audio/audio_engine.c`（6 处）与 `src/audio/analysis/analysis_waveform.c:77`（额外发现的同类问题）去掉 `> sizeof` 拒绝并按前缀拷贝；`src/ui/ui_theme.c:610` 的 `LnvBuiltinThemeOptions` 一并改为前缀拷贝。
3. **A4（P2，`KI-1083`）**：新增 `LNV_PAK_OPEN_DESC_SIZE_1_0` 与 `LNV_RENDER2D_STATS_SIZE_1_0`；`tools/checks/check_repo.py` 的 `RFC0021_SIZE_TYPES` 扩展纳入 8 个 pak/audio 描述符与 `LnvRender2DStats`（共 22 项）。
4. **A6（P1，`KI-1084`）**：修订 `RFC-0021` §4.5 与 `DECISIONS.md` 允许 1.0 冻结前在 `stable` 聚合中按成员标注 `@stability experimental`；补齐 `core/event.h`（`LnvDragOutEventData`、`LnvAppMenuEventData` 及 `LnvEvent` 的 `text_replace`/`drag_out`/`app_menu`）与 `platform.h`（前向 `LnvDragDesc`/`LnvAppMenuItem`、`LnvSystemPrefs` 及 `LnvPlatformHostServices` 新槽位）标注；重生成 `schemas/api.schema.json` 确认全部 9 个类型正确归为 `experimental`；`tools/checks/check_abi.py` 新增 `check_struct_experimental_members` 强制守卫。
5. **A8（P2，`KI-1085`）**：`LnvRender2DStats` 迁为 ② 类输出结构，新增 `uint32_t size`、`LNV_RENDER2D_STATS_SIZE_1_0`、`lnv_render2d_stats_init()`，`lnv_render2d_stats` 仅写入 `min(out_stats->size, sizeof)` 并回写实际字节数；同步更新 `tests/render2d/test_render2d.c`、`tests/golden/golden_render2d.c`、`tests/abi/test_abi_layout.c`（64 B / align 8）。
6. **A10（P3，`KI-1086`）**：`core/context.h` / `src/core/context.c` 新增 `lnv_context_failv` 与 `lnv_context_logv`。
7. **A11（P3，`KI-1087`）**：`ui.h` 新增 `LNV_INLINE LnvWidgetCallbacks lnv_widget_callbacks_init(void)` 并补 C++17 初始化示例。
8. **A15（P2，`KI-1088`）**：修正 `platform.h:15`、`render2d.h:18`、`ui.h:7` 三处文件头例外小节的 `@stability stable` 笔误为 `experimental`。
9. **A16（P3，`KI-1089`）**：`lnv_text_area_get_text` 在 `out_buf == NULL || buf_cap == 0u || buf_cap <= avail` 时统一返回 `LNV_ERR_LIMIT_EXCEEDED` 并写入所需长度。
10. **A17（P3，`KI-1090`）**：`lnv_anim_is_valid`、`lnv_timeline_is_valid`、`lnv_semantic_id_is_valid` 改名为 `lnv_anim_is_null`、`lnv_timeline_is_null`、`lnv_semantic_id_is_null`（返回 `id == 0u`），更新 `tests/animation/test_timeline.c`。
11. **A18（P3，`KI-1091`）**：`lnv_store_get` 首参数改为 `const LnvStore *store`。
12. **A22（P2，`KI-1092`）**：补齐全部 22 份公共头文件中 332 个 `stable` `LNV_API` 声明缺失的 `@thread`/`@ownership`/`@return` 注释；`check_repo.py` 新增规则 17 强制检查。
13. **A23（P4，`KI-1093`）**：`core/pak.h:146` 的 `` `size` `` 更正为 `` `file_size` ``。

## 同步生成物与文档

- `DECISIONS.md`：记录 2026-12-21 `A1`/`A3`/`A6` 三条 P1 定案。
- `docs/rfc/0021-host-interface-evolution-and-abi.md`：更新 §2.2、§4.2、§4.5。
- `docs/migration/0.x-to-1.0.md`：补充 `LnvRender2DStats`、`LnvPakOpenDesc` 与冻结前 API 变更条目。
- 重新运行 `tools/docs/api_reference.py` 与 `tools/metagen/metagen.py` 刷新 API 参考、`schemas/api.schema.json`、`SKILL.md`、`llms-full.txt`。
- 冻结前更新 `specs/abi-1.0.json`（719 个 stable 函数、1155 个 stable 常量、263 个 experimental 类型）。

## 新增回归测试

- `tests/unit/test_pak.c`：`pak.open_desc_forward_size`
- `tests/unit/test_fs_context.c`：`context.failv_and_dir_fs_create`
- `tests/audio/test_audio.c`：`audio.core.desc_forward_size`
- `tests/render2d/test_render2d.c`：`render2d.<be>.qa_audit_regressions` 内追加 `LnvRender2DStats` 小/大尺寸钳制与哨兵校验
- `tests/app/test_app.c`：`app.args.theme_options_ptr_versioning`
- `tests/ui/widgets/test_widgets_pro.c`：`ui.pro.text_area_get_text_buf_cap_zero`
- `tools/checks/test_check_abi.py`：`test_violation_5_stable_struct_unannotated_experimental_member`
- `tools/checks/test_check_repo.py`：`test_stable_doc_tags_rule`

## 验证状态

已在本机四个工具链与静态检查脚本上验证（`lnv_all_cpp_unity`、`lnv_header_cpp`、`lnv_abi_layout_c`、`lnv_abi_layout_cpp` 全绿）：

- **静态检查**：`python tools/checks/test_check_abi.py`（9/9）、`python tools/checks/test_check_repo.py`（46/46）、`python tools/known_issues.py check`（261 条）、`python tools/checks/check_abi.py --check`（0 反向引用）；`check_repo.py` 规则 1–17 仅本机缺少 `LNV_DXC`/`LNV_SPIRV_CROSS` 环境变量的着色器生成器检查待 CI 核验。
- **`win-msvc-debug`**（MSVC 19.44 `/WX`）：`pak.`、`fs.`、`context.`、`lnv_abi_layout_c`、`lnv_abi_layout_cpp`、`lnv_header_cpp`、`audio.core.desc_forward_size`、`app.args.theme_options_ptr_versioning`、`ui.pro.text_area_get_text_buf_cap_zero`、`render2d.d3d11.qa_audit_regressions`、`conformance.app.system_prefs_auto_follow_and_opt_out`、`layout.runtime.`（19/19）、`lnv_anim_tests`（21/21）通过。
- **`win-clang-debug`**（clang-cl 21.1 `-Wformat=2 -Werror`）：`lnv_all_cpp_unity` 及上述非 D3D11 目标通过。
- **WSL `linux-gcc-release`**（GCC 13.3 `-Werror`，ext4 工作目录，lavapipe）：`pak.`、`fs.`（8/8，含 `fs.dir_exact_names`）、`context.`、`lnv_abi_layout_c`、`lnv_abi_layout_cpp`、`lnv_header_cpp`、`audio.core.desc_forward_size`、`ui.pro.text_area_get_text_buf_cap_zero`、`layout.runtime.`（19/19）、`lnv_anim_tests`（21/21）、`app.args.theme_options_ptr_versioning`、`render2d.vulkan.qa_audit_regressions` 全部通过，`lnv_all_cpp_unity` 构建通过。
- **WSL `linux-clang-asan`**（Clang 18.1 ASan/LSan/UBSan `-Werror`，ext4 工作目录，预加载 `libvulkan_lvp.so`）：同上全部用例通过（首轮运行因未预加载 `libvulkan_lvp.so` 触发已知 Mesa dlopen 泄漏报告，按 CI 配置补加 `LD_PRELOAD=/usr/lib/x86_64-linux-gnu/libvulkan_lvp.so` 后 0 泄漏通过）。

未在 macOS / Android 上本地测试。
