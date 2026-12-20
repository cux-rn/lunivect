# 2026-12-21 T5-QA-02 — PR B (`ModelImport` 剩余问题修复与切线生成)

## 状态
- 分支：`neon/T5-QA-02-model-import-rest`
- 基线：PR J (`b7e56772b`)（完整保留 `39#18` 的 `mtllib` 错误传播修复）
- 范围：`include/lunivect/ext/model_import.h`、`docs/api/reference/ext_model_import.md`、`src/ext/model_import/mi_internal.h`、`src/ext/model_import/mi_common.c`、`src/ext/model_import/mi_gltf.c`、`src/ext/model_import/mi_obj.c`、`tests/scene3d/test_model_import.c`、`tests/fuzz/corpus/gltf/joints_u32_wrap.bin`、`tests/fuzz/corpus/obj/multifile_cont_mtl.bin`、`docs/known-issues/KI-264.md`..`KI-267.md`、`docs/known-issues/KI-285.md`

## 修复清单
| 条目 | 位置 | 根因与修复摘要 |
|---|---|---|
| `32#7` | `mi_internal.h`、`mi_common.c`、`mi_gltf.c`、`mi_obj.c` | 新增共享 `LnvMiBudget_` 分配器包装（零额外头开销，透传尺寸并追踪 `live_bytes` / `ext_read_bytes` / `exceeded`），将 cgltf、Stage 1 全部网格/变形目标/切线/图像/动画分配以及 OBJ/MTL/哈希表/行续接缓冲/贴图读取统一计入 `max_memory_budget_bytes` 与 `LNV_MI_MAX_EXT_BYTES_`（超限返回 `LNV_ERR_LIMIT_EXCEEDED`）；消除 `mi_gltf_decode_image_bytes_` base64 局部 `live_bytes = 0` 绕过；`mi_cgltf_file_read_` 与外部图像/MTL/贴图读取均受剩余外部预算与 `max_file_bytes` 约束（`mi_cgltf_file_read_` 临时缓冲走 inner 分配器避免双倍计费）；OBJ `vt`、`vn` 受 `opts->max_vertices` 约束；MTL 传入 `opts` 并受 `opts->max_materials` 约束。全路径使用 `lnv_mul_overflow_size` / `lnv_add_overflow_size`。 |
| `32#8` | `mi_obj.c` | 在 `MiObjParsed_` 新增开放寻址 FNV-1a 哈希表（`mtl_ht`）并在 `MiObjMtl_` 缓存 `name_len`，`usemtl` 查找从 $O(M)$ 降至均摊 $O(1)$；重复 `newmtl` 名称保持首条优先语义。 |
| `32#11` | `mi_internal.h`、`mi_common.c`、`mi_gltf.c`、`mi_obj.c` | 新增 `lnv_mi_check_thread_`，在五个公共入口（`lnv_model_import_gltf_memory`、`lnv_model_import_gltf_fs`、`lnv_model_import_obj_memory`、`lnv_model_import_obj_fs`、`lnv_model_import_fs`）检查 `scene != NULL` 后立即校验属主线程。 |
| `32#12` | `mi_obj.c`、`mi_common.c` | `mi_parse_f32_tok_` 在 `double` 转 `float` 后检查 `isfinite(f)`；`v x y z w` 校验 `p4` 并检查齐次除法后 `x/y/z` 有限性；`lnv_mi_compute_flat_normals_` 跳过非有限叉积并校验长度有限性。 |
| `32#13` | `mi_common.c`、`mi_gltf.c`、`mi_obj.c` | 新增 `lnv_mi_extract_base_dir_`，在三个 `*_fs` 入口先通过 `lnv_mi_sanitize_rel_path_` 规范化路径再提取父目录，修复 `"./model.gltf"`、`"a/../model.obj"` 等合法路径无法加载同目录外部资源的问题。 |
| `32#14` | `mi_gltf.c` | `mi_gltf_decode_mesh_` 严格要求 `JOINTS_0` 为 `cgltf_type_vec4` 且分量类型为 `cgltf_component_type_r_8u` 或 `cgltf_component_type_r_16u`（glTF 2.0 §3.7.2.1）。 |
| `32#15` / `KI-285` | `include/lunivect/ext/model_import.h`、`docs/api/reference/ext_model_import.md`、`mi_common.c`、`mi_gltf.c`、`mi_obj.c` | 新增 `mi_obj_load_tex_`，对 `map_Kd`（sRGB）与 `map_Bump`/`bump`（线性法线贴图，解析 `-bm <scale>`，非有限比例返回 `LNV_ERR_INVALID_DATA`）统一校验 URI、仅容忍 `LNV_ERR_NOT_FOUND` 并传播所有其余读取/限额/解码/上传错误（同时修复 `KI-285`，保持与 `39#18` `mtllib` 语义一致）；新增 `mi_obj_next_logical_line_` 在 OBJ 与 MTL 支持行尾 `#` 注释与末尾 `\` 行续接（遵守 `LNV_MI_OBJ_MAX_LINES_` 与 `LNV_MI_OBJ_MAX_LINE_BYTES_`）；新增 `lnv_mi_compute_tangents_`（三角面位置与 UV0 导数累积、`double` 行列式计算防溢出、Gram-Schmidt 正交化与 `w = +/-1` 手性标记、退化 UV 安全回退），在 glTF（按图元）与 OBJ（按子网格关联材质）存在法线贴图且缺切线时真实生成并计入内存预算；更新公共头文件注释并重新生成 `docs/api/reference/ext_model_import.md`。 |

## TDD 修复前失败证据（`win-msvc-debug`）
在修改 `src/` 前执行 `ext.model_import`（16 项），共 **6 项失败**（另 `batch3_obj_usemtl_index` 功能通过，但在修复前后从总耗时 1.60 s 降至 0.37 s）：
- `ext.model_import.batch3_budget_and_limits` (9 checks)：glTF 网格+8 变形目标在 64 KiB 预算下返回 `0` 而非 `-9`；base64 图像绕过预算返回 `-4` 而非 `-9`；OBJ `vt`/`vn` 超 `max_vertices`、MTL 超 `max_materials`、OBJ 超 4 KiB 预算均返回 `0` 而非 `-9`。
- `ext.model_import.batch3_dot_relative_base_dir` (7 checks)：`./model.gltf`、`a/../model.gltf`（`gltf_fs` 与 `import_fs`）返回 `-3`，`./model.obj`、`a/../model.obj` 返回 `-18`。
- `ext.model_import.batch3_obj_float_overflow` (7 checks)：`v 1e100` / `v 1e100 0 0 1e100` / `v 1e38 0 0 1e-5` 返回 `-1`（由 `lnv_r3d_mesh_create` 拒绝而非解析阶段返回 `-18`），`vt 1e100 0` 与 `vn 0 1e100 0` 返回 `0`。
- `ext.model_import.batch3_gltf_joints_component_types` (1 check)：`UNSIGNED_INT` (5125) 值 `0` 返回 `0` 而非 `-18`（值 `65536` 已被 PR A 的上界检查拦截）。
- `ext.model_import.batch3_wrong_thread_checks` (5 checks)：五个公共入口在非属主线程分别返回 `-18`、`-3`、`-18`、`-3`、`-3`，均非 `LNV_ERR_WRONG_THREAD (-7)`。
- `ext.model_import.batch3_obj_textures_syntax_and_tangents` (14 checks)：行续接与行尾注释返回 `-18`；`max_textures = 1` 第二张 `map_Kd` 返回 `0`；损坏 PNG 返回 `0`；`KI-285` `map_Kd` 超限与 IO 错误均返回 `0`（并泄漏 2 个 GPU 纹理）；glTF 法线贴图缺切线在紧预算下返回 `0` 而非 `-9`。

## 实测验证（Windows，零编译警告）
- **`win-msvc-debug`**（`-DLNV_WARNINGS_AS_ERRORS=ON`，MSVC 19.44）：
  - 构建目标：`lnv_model_import_tests`、`lnv_fuzz_gltf_replay`、`lnv_fuzz_obj_replay`、`lnv_all_cpp_unity`（零警告零错误）。
  - `ctest -R '^(ext\.model_import|fuzz\.gltf\.replay|fuzz\.obj\.replay)$'`：**3/3 Passed**（`ext.model_import` 0.37 s、`fuzz.gltf.replay` 1.03 s、`fuzz.obj.replay` 0.15 s）。
- **`win-clang-debug`**（`-DLNV_WARNINGS_AS_ERRORS=ON`，LLVM 21.1.0 `clang-cl`）：
  - 构建目标：`lnv_model_import_tests`、`lnv_fuzz_gltf_replay`、`lnv_fuzz_obj_replay`、`lnv_all_cpp_unity`（零警告零错误，覆盖 C++17 unity 编译与 `-Wall -Wshadow -Wfloat-conversion -Wdocumentation -Wimplicit-fallthrough`）。
  - `ctest -R '^(ext\.model_import|fuzz\.gltf\.replay|fuzz\.obj\.replay)$'`：**3/3 Passed**（`ext.model_import` 1.10 s、`fuzz.gltf.replay` 0.76 s、`fuzz.obj.replay` 0.73 s）。
- 仓库与文档检查：
  - `python tools/docs/api_reference.py --out docs/api/reference`：已重新生成（仅 `docs/api/reference/ext_model_import.md` 变更）。
  - `python tools/known_issues.py check`：Passed（225 entries）。
  - `git diff --check`：Passed（无空白/行尾问题）。
  - `python tools/checks/check_repo.py`：除本机缺少 `LNV_DXC` 1.9.2609 的 9 项着色器生成器检查外，其余检查全部通过。

## 回归种子与已知问题
- 新增 fuzz 回归种子：`tests/fuzz/corpus/gltf/joints_u32_wrap.bin`、`tests/fuzz/corpus/obj/multifile_cont_mtl.bin`。
- 新增 KI（均标 `fixed`）：`KI-264`（`32#7`）、`KI-265`（`32#8`/`32#12`）、`KI-266`（`32#11`/`32#13`/`32#14`）、`KI-267`（`32#15`）。
- 更新 KI：`KI-285` 更新为 `fixed`（`mi_obj_load_tex_` 已修复 `map_Kd` 与 `map_Bump`/`bump` 非 `NOT_FOUND` 错误吞没）。

## 待外部环境验证与后续说明
- **Linux / macOS / WSL**：按分工未在本工作树执行 WSL 或 macOS 构建与 ASan/UBSan/libFuzzer 复核，交由父代理及 CI 验证（尤其需确认 GCC `-Wextra` / `-Wtype-limits` 与 libFuzzer 对新增语料的回归）。
- **细微注意事项**：
  - `mi_gltf_commit_scene_` 仍以 `srgb = true` 上传所有 glTF 图像（沿用既有行为，未在本 PR 改动，以避免共享图像语义变化）；OBJ 路径 `map_Kd` 使用 `srgb = true`，`map_Bump`/`bump` 使用 `srgb = false`。
  - `generate_missing_tangents` 的数学正确性（标准 UV `w=+1`、镜像 U `w=-1`、退化零 UV、`v_base` 切片）已由 `ext.model_import.batch3_tangent_math_and_dup_mtl` 直接校验，glTF 端到端触发已由预算测试校验；着色器渲染像素级比对未在本测试内添加。
  - `stats.nodes_created` 与 `out_stats->size < sizeof(uint32_t)` 未在本 PR 改动（现有单测明确断言 `stats.nodes_created == 1u`，不计合成根节点）。
