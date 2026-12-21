# 交接：T7-GPU-01 — RFC-0027 GLES 3.0 / OpenGL 3.3 嵌入公共 API

- **日期**：2026-12-21
- **分支**：`neon/T7-GPU-01-gles3-embed`（基线 `origin/main` `71a12b5cd`）
- **依据**：`docs/rfc/0027-gpu-gles3-api.md`（Accepted，PR #304）、`docs/adr/0020-gles3-and-gl33-backend.md` §6.2
- **状态**：`done (local MSVC/clang-cl & WSL GCC/ASan/UBSan verified; CI pending; macOS excluded as Apple disables GLES3; Android device untested for embedded import)`

## 1. 改动范围

- `include/lunivect/gpu_gles3.h`（新增，`@stability experimental`）：严格对齐 RFC-0027 §2，零系统 GL 头文件依赖，新增 `LnvGpuGles3Import`（含 `LNV_GPU_GLES3_IMPORT_ASSUME_DIRTY`）、`LnvGpuGles3TextureImport`、`LnvGpuGles3FboImport` 及 4 个公共函数：`lnv_gpu_device_import_gles3`、`lnv_gpu_device_restore_gles3`、`lnv_gpu_texture_import_gles3`、`lnv_gpu_texture_import_gles3_fbo`。
- `src/gpu/gles3/gles3_gl_defs.h` & `src/gpu/gles3/gles3_loader.c`：补充 ADR-0020 §6.2 状态查询常量及 `glIsEnabled` / `glGetBooleanv` / `glGetIntegeri_v` / `glGetInteger64i_v`（及可选 `glIsEnabledi` / `glGetBooleani_v`）。
- `src/gpu/gles3/gles3.c`：
  - 新增 `gles3_is_lost_`（区分活跃期、丢失期与 `restore_gles3` 重建期）：丢失期（含 `lnv_gpu_device_lost` 自身与旧导入纹理/FBO 包装销毁）**零 GL 调用**；嵌入模式下绝不调用 `eglMakeCurrent` / `wglMakeCurrent` / `glXMakeCurrent` 或删除宿主纹理/FBO。
  - 新增 `gles3_embed_enter_` / `gles3_embed_leave_` 与按需单元快照（`gles3_embed_save_tex_unit_` / `gles3_embed_save_ubo_slot_`）：默认完整保存并恢复 ADR-0020 §6.2 列出的绑定对象、光栅/混合/深度/模板（含独立混合多目标）、像素传输参数、`active_texture` 及实际触碰的纹理单元/采样器与 indexed UBO 槽位、`GL_FRAMEBUFFER_SRGB` / `GL_TEXTURE_CUBE_MAP_SEAMLESS`、`GL_CLIP_ORIGIN` / `GL_CLIP_DEPTH_MODE`（且不在 `import_gles3` / `restore_gles3` 期间永久修改宿主状态）；`LNV_GPU_GLES3_IMPORT_ASSUME_DIRTY` 跳过 `glGet*` 保存/恢复。
  - Debug 构建且处于活跃期时，`gles3_embed_enter_` 最多排空并告警记录 16 个宿主遗留 `glGetError()`，`gles3_embed_leave_` 检查并告警新产生错误；丢失期严禁调用 `glGetError()`。
  - 支持导入宿主 FBO（含 FBO `0` 与非零多 FBO，如多 `QOpenGLWidget` 场景）作为只写颜色 `RENDER_TARGET`；与深度附件、MRT 或 MSAA resolve 同 pass 搭配时返回 `LNV_ERR_UNSUPPORTED`；拆分 `pass_is_host_fbo` 与 `pass_y_up` 处理原点翻转与结束期行为。
  - 嵌入模式下 `lnv_gpu_swapchain_create` 返回 `LNV_ERR_UNSUPPORTED`；`lnv_gpu_texture_import_gles3_fbo` 严格限制 `sample_count` 在 `{0,1,2,4,8}` 且不超过 `caps.max_msaa_samples`。
  - 通过既有 `lnv_gpu_texture_adopt_` 设置 `LNV_GPU_REC_IMPORTED`，复用 `recovery.c` 的 `lnv_gpu_imported_textures_` 守卫确保未销毁旧导入包装前 `restore_gles3` 返回 `LNV_ERR_PRECONDITION`。
- `tests/gpu/test_gles3.c`：新增 `gpu.gles3.embed_validation_and_lost_zero_gl` 与 `gpu.gles3.embed_host_state_and_fbo_render`。
- 自动生成物：`docs/api/reference/`、`schemas/api.schema.json`、`llms-full.txt`、`SKILL.md` 等由 `api_reference.py` 与 `metagen.py` 重新生成。

## 2. 验证结果

- `tools/docs/api_reference.py`、`tools/metagen/metagen.py`、`tools/checks/check_abi.py --check`：通过（`716` 基线函数、`1017` 基线常量、`251` experimental 类型）。
- `win-msvc-debug`（`-DLNV_GPU_GLES3=ON -DLNV_WARNINGS_AS_ERRORS=ON`）：`lnv_gpu_tests --filter gpu.gles3.` **37/37 通过**（含 `embed_validation_and_lost_zero_gl` 与 `embed_host_state_and_fbo_render`，30+ 项宿主 GL 状态逐位一致、预置宿主 `0x500` 错误排空日志已触发、双宿主 FBO 像素读回准确、丢失零 GL 调用及恢复至第二宿主上下文通过）；`lnv_all_cpp_unity` 编译通过。
- `win-clang-debug`（LLVM 21.1.0，`-DLNV_GPU_GLES3=ON -DLNV_WARNINGS_AS_ERRORS=ON`）：`lnv_gpu_tests --filter gpu.gles3.` **37/37 通过**、`lnv_all_cpp_unity` 编译通过。
- WSL `Lunivect-CI` `linux-gcc-release`（`-DLNV_GPU_GLES3=ON -DLNV_WARNINGS_AS_ERRORS=ON`）：`lnv_gpu_tests --filter gpu.gles3.` **42/42 通过**、`lnv_all_cpp_unity` 编译通过。
- WSL `Lunivect-CI` `linux-clang-asan`（ASan/LSan/UBSan，`-DLNV_GPU_GLES3=ON -DLNV_WARNINGS_AS_ERRORS=ON`）：`lnv_gpu_tests --filter gpu.gles3.` **42/42 通过**、`lnv_all_cpp_unity` 编译通过。
  - WSL 验证捕获两处测试问题并已修复：（1）OpenGL ES 3.2 按规范在无模板缓冲的颜色 FBO 上将 `GL_STENCIL_REF` 夹紧为 `0`，测试改为导入前采样 `expected_st_ref`（桌面 GL 仍严格断言 `7`）；（2）`spy_get_proc` 对 `glGetInternalformativ` / `glActiveTexture` / `glBind*` / `glPixelStorei` / `glDelete*` 补齐严格匹配签名的桩函数（可选 `glIsEnabledi` / `glGetBooleani_v` / `glClipControl` 返回 `NULL`），消除 UBSan 函数指针类型不匹配告警。
- 未测试项：尚未在 Android 真机 GLES 3.0 嵌入模式下运行 `embed_host_state_and_fbo_render`；macOS 不支持 GLES3（`ADR-0020`）。
