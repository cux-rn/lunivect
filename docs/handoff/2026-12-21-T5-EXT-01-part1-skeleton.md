# 2026-12-21 · `T5-EXT-01` 第 1 部分：`Lunivect::Ext` 构建骨架与 `lnv_node_widget_state`

- **分支**：`neon/T5-EXT-01-part1-skeleton`
- **依据**：`RFC-0023 §12.1`（PR `#370`）、`§12.6` 勘误（PR `#393`）
- **状态**：`in progress`（PR `#393` 审查修订完成，等待 CI 与 Claude 复审及手动合并）

## 改动内容

1. **实例状态访问器 `lnv_node_widget_state`（`@stability experimental`）**
   - `include/lunivect/ui.h`、`src/ui/ui_tree.c`：新增 `LNV_API LnvResult lnv_node_widget_state(LnvUi *ui, LnvNode node, LnvWidgetClassId expected_class, void **out_state);`。
   - 仅做精确类 ID 匹配（`n->widget_id == expected_class`），拒绝子类（因 `src/ui/ui_registry.c` 子类替换而非扩展 `state_size` / `state_align`）；失败时置 `*out_state = NULL`；`state_size == 0` 时返回 `LNV_OK` 且 `*out_state = NULL`。
   - `tests/ui/test_ui_core.c`：新增 `ui.core.node_widget_state` 覆盖空参、零值、跨线程、陈旧句柄、跨 UI、已销毁、子类不匹配、精确匹配与零状态控件。
2. **`Lunivect::Ext` 模块与零链接守卫**
   - 新增 `include/lunivect/ext/ext.h`、`src/ext/CMakeLists.txt`、`src/ext/ext_register.c`、`tests/ext/test_ext.c`。
   - 根 `CMakeLists.txt` 增加 `LNV_ENABLE_EXT`（默认 `OFF`，依赖 `LNV_ENABLE_UI`）。
   - `tools/checks/modules.json` 增加 `"ext": { "target": "Lunivect::Ext", "deps": ["ui"] }`（零新增模块依赖边）。
   - `tests/CMakeLists.txt` 在开启 `LNV_ENABLE_EXT` 时把 `include/lunivect/ext/ext.h` 加入 `shared.exports` 检查清单。
   - 新增 `tools/checks/check_ext_zero_link.py` 与 `tools/checks/test_check_ext_zero_link.py`。
3. **检查脚本与 API 参考适配**
   - `tools/checks/check_repo.py`：`header_module` 与 `owner_of` 支持将未单独声明 `ext_<name>` 子模块的 `include/lunivect/ext/*.h` 归属到已声明的 `ext` 模块（保留 `src/ext/<subdir>/` 子模块必须显式声明的约束）。
   - `tools/docs/api_reference.py`：读取 `tools/checks/modules.json`，将 `ext/ext.h` 等归入 `ext.md`（`ext/model_import.h` 仍归入 `ext_model_import.md`），并在 `MODULE_ORDER` 中置于 `ui` 之后。
   - 重新生成 `docs/api/reference/`、`SKILL.md`、`llms.txt`、`llms-full.txt`、`schemas/api.schema.json`。

## 验证结果

- `python tools/checks/check_abi.py --check`：`ABI check passed: 716 baseline functions, 1017 baseline constants, 246 experimental types (0 back-references).`
- `python tools/checks/test_check_ext_zero_link.py -v`：`Ran 7 tests in 0.016s — OK`
- `python tools/checks/test_check_repo.py -q`：`Ran 45 tests in 6.068s — OK`
- `python tools/checks/check_repo.py`：除本机缺少 DXC 1.9.2609 的 9 个固定着色器生成器外无其他错误
- `win-msvc-debug`（`LNV_ENABLE_EXT=ON`）：`lnv_ui_tests ui.core.` **21 tests, 0 failed**，`lnv_ext_tests ext.skeleton.` **1 tests, 0 failed**，`lnv_all_cpp_unity` 构建通过
- `win-clang-debug`（`LNV_ENABLE_EXT=ON`）：`lnv_ui_tests ui.core.` **21 tests, 0 failed**，`lnv_ext_tests ext.skeleton.` **1 tests, 0 failed**，`lnv_all_cpp_unity` 构建通过
- 零链接 OFF 证明（默认 `LNV_ENABLE_EXT=OFF` 共享库）：`PASS: Ext OFF zero-link verified (lunivect.map)`
- 零链接 ON 反证（`LNV_ENABLE_EXT=ON` 共享库）：`PASS: Ext ON counter-proof verified (lunivect.map)`，`ctest -R "^shared\.exports$"` **1/1 Passed**
- 已在 PR `#393` 的 Windows / Linux / macOS CI 中实跑通过（`ext.skeleton` 与 `Ext ON/OFF` 零链接正反证）；未在 Android 上测试。
