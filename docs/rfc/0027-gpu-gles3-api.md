# RFC-0027：`include/lunivect/gpu_gles3.h` GLES 3.0 / OpenGL 3.3 嵌入公共 API

> 状态：**Accepted（2026-12-19，GPT/Codex 审定，PR #304）** · 起草：Neon · 审查：Claude（首轮）、GPT/Codex（终审定案）
> 关联任务：`T7-GPU-01`（`docs/tasks/phase5-7-taskbook.md` §3）
> 上游规范：`ADR-0020`（OpenGL ES 3.0 / 桌面 OpenGL 3.3 共用兼容后端与着色器策略）、`RFC-0021`（C ABI 与结构体演进）、`docs/architecture/05-context-and-embedding.md`、`include/lunivect/gpu_d3d11.h`

---

## 1. 目标

在 `T7-GPU-01` 动工前，完整定义 `include/lunivect/gpu_gles3.h` 的全部公共 C17/C++17 符号（结构体、标志位、函数签名、`@thread`、`@ownership`、`@return` 与稳定性标注），严格对齐已接受的 `ADR-0020` §6 与 §7。

- 不在公共头中引入 `<GLES3/gl3.h>`、`<EGL/egl.h>` 或 `<GL/gl.h>`；使用 `uint32_t` 承载 GL 对象名（`GLuint` 在所有目标平台均为 32 位无符号整数），保持头文件零系统 GL 依赖。
- 结构体首字段均为 `uint32_t size`（遵循 `RFC-0021` §3.2），并提供内联 `*_init()` / `*_default()` 辅助函数。
- 嵌入契约与分阶段上下文生命周期（对齐 `ADR-0020` §6.1–§6.2 与 `src/gpu/common/recovery.c`）：
  - **正常活跃期（`import_gles3` 或 `restore_gles3` 返回 `LNV_OK` 后，至下次 `lnv_gpu_device_lost` 或 `lnv_gpu_device_destroy`）**：宿主确保在调用任意 `lnv_gpu_*` / `lnv_render2d_*` 时，当前关联的 GL/GLES3 上下文在 `LnvContext` 属主线程保持存活并处于 current 状态；Lunivect 在嵌入模式下绝不调用 `eglMakeCurrent` / `wglMakeCurrent` / `glXMakeCurrent`，绝不销毁宿主上下文或宿主传入的 `GLuint` 纹理/FBO。
  - **设备丢失期（调用 `lnv_gpu_device_lost` 本身及丢失期间，直至恢复成功或 `lnv_gpu_device_destroy` 完成）**：宿主在调用 `lnv_gpu_device_lost` 前即可销毁或解绑旧上下文（如 Android 退到后台销毁 EGL 上下文）；`lnv_gpu_device_lost` 本身及丢失期间的全部销毁调用（包括 `lnv_gpu_texture_destroy` 释放旧导入纹理/FBO 包装、其他资源销毁与 `lnv_gpu_device_destroy`）**不依赖旧上下文存活或 current，且绝不调用任何 GL 函数**，仅丢弃旧整数对象名并释放 CPU 侧包装与状态。
  - **恢复期（`lnv_gpu_device_restore_gles3`）**：调用前宿主须先销毁所有旧导入纹理/FBO 包装（否则返回 `LNV_ERR_PRECONDITION`），并确保**新的** GL/GLES3 上下文在属主线程处于 current 状态。`restore_gles3` **仅对新的 current 上下文调用 GL** 以重新加载入口点并重建存活的 Lunivect 资源（透传后端/分配错误，含 `LNV_ERR_OUT_OF_MEMORY`、`LNV_ERR_UNSUPPORTED`、`LNV_ERR_DEVICE_LOST` 等）：
    - 返回 `LNV_OK` 时设备回到正常活跃期（恢复上述 current 上下文契约）；
    - 返回错误时设备**仍保持丢失状态（lost）**，清理本次恢复过程中新建的临时/部分对象，宿主可修正条件后重试 `restore_gles3` 或直接调用 `lnv_gpu_device_destroy`（继续保证零 GL 调用）。
- **宿主保证元数据与 Debug `glGetError` 检查**：
  - OpenGL ES 3.0 没有 `glGetTexLevelParameter`，且宿主 FBO（含 FBO 0）的真实属性无法在所有平台上无副作用反查；因此导入纹理的 `width`/`height`/`format` 以及导入 FBO 的 `width`/`height`/`format`/`sample_count` 均由宿主保证准确。元数据不一致可能导致渲染错误或 GL 错误，但由 GL 侧完成边界检查，绝不造成 CPU 侧内存越界。
  - **Debug 构建 `glGetError()` 规则**：仅在 Debug 构建且设备处于**正常活跃期（有效 current 上下文）**时启用检查；**严禁**在 `lnv_gpu_device_lost` 或丢失期间的任何清理/销毁路径中调用 `glGetError()`。为避免将宿主已有错误误报为 Lunivect 缺陷，Debug 检查在进入 Lunivect 的 GL 调用序列前先排空并按需告警记录宿主遗留错误（最多排空固定次数防死循环），随后在 Lunivect GL 调用结束后检查并记录新产生的错误。
- **非嵌入（独立窗口）模式**：继续通过 `include/lunivect/gpu.h` 的 `lnv_gpu_device_create` 创建，并在内部通过 `ADR-0020` §2.2 窗口/上下文适配层（Android `ANativeWindow`/EGL 1.4、Linux X11/Wayland EGL、Windows WGL）管理上下文与交换链。
- **`include/lunivect/gpu.h` 增量枚举值**（对齐 `ADR-0020` OQ-1 / OQ-2，仅增量追加、不破坏 `stable` ABI）：
  - `LnvGpuBackend`：`#define LNV_GPU_BACKEND_GLES3 5u`（涵盖 OpenGL ES 3.0+ 与桌面 OpenGL 3.3 Core）；
  - `LnvGpuShaderFormat`：`#define LNV_GPU_SHADER_GLSL_ES3 6u`、`#define LNV_GPU_SHADER_GLSL_330 7u`。

---

## 2. 公共 C API（`include/lunivect/gpu_gles3.h`，`@stability experimental`）

> 初期标为 `@stability experimental`（跟随 `T7-GPU-01` 首版），经 Phase 7 真机与桌面验证后在发布前评估晋升 `stable`。

```c
/*
 * Lunivect GPU - OpenGL ES 3.0 / Desktop OpenGL 3.3 specifics: importing a host context
 * (Embedded mode), host texture / FBO import, and state-preservation contract.
 * SPDX-License-Identifier: MIT
 *
 * Ownership & current-context rules: ADR-0020 §6 and docs/architecture/05-context-and-embedding.md §3.
 * @stability experimental
 */
#ifndef LUNIVECT_GPU_GLES3_H
#define LUNIVECT_GPU_GLES3_H

#include "lunivect/gpu.h"

LNV_EXTERN_C_BEGIN

typedef uint32_t LnvGpuGles3ImportFlags;
/* Host resets its own GL state after Lunivect submits; skip glGet* save/restore around execute. */
#define LNV_GPU_GLES3_IMPORT_ASSUME_DIRTY 0x1u

typedef void *(*LnvGpuGles3GetProcAddress)(const char *name, void *user);

typedef struct LnvGpuGles3Import {
    uint32_t size;                              /* = sizeof(LnvGpuGles3Import) */
    LnvGpuGles3GetProcAddress get_proc_address; /* required: resolves GL / GLES3 entry points */
    void *get_proc_user;                        /* passed through to get_proc_address */
    LnvGpuGles3ImportFlags flags;               /* 0 = save & restore host GL state */
} LnvGpuGles3Import;

LNV_INLINE LnvGpuGles3Import lnv_gpu_gles3_import_default(void)
{
    LnvGpuGles3Import d;
    d.size = (uint32_t)sizeof(LnvGpuGles3Import);
    d.get_proc_address = NULL;
    d.get_proc_user = NULL;
    d.flags = 0u;
    return d;
}

/**
 * Wrap a host's current OpenGL ES 3.0+ or desktop OpenGL 3.3 Core context.
 * By default saves and restores the host GL state documented in ADR-0020 §6.2 around
 * execute/resource calls; LNV_GPU_GLES3_IMPORT_ASSUME_DIRTY skips state save/restore.
 * @thread owner thread of `ctx` (with the host GL/GLES3 context current)
 * @ownership Borrows `ctx` and `import`. During normal active operation (until
 *            `lnv_gpu_device_lost` or `lnv_gpu_device_destroy`), the host MUST keep the
 *            associated GL/GLES3 context alive and current on this thread for every GPU call.
 *            Exception on loss: the host may destroy/unbind the old context before calling
 *            `lnv_gpu_device_lost`; `lnv_gpu_device_lost` itself and all destroy calls while
 *            lost (including `lnv_gpu_device_destroy`) make zero GL calls and do not require
 *            the old context to remain alive or current.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (context version below
 *         GLES 3.0 / GL 3.3 Core or required entry points missing), or LNV_ERR_OUT_OF_MEMORY.
 * @stability experimental
 */
LNV_API LnvResult lnv_gpu_device_import_gles3(LnvContext *ctx, const LnvGpuGles3Import *import,
                                              const LnvGpuDeviceDesc *desc, LnvGpuDevice **out_device);

/**
 * Embedded mode, after lnv_gpu_device_lost: adopt the host's new current GL/GLES3 context
 * and recreate live Lunivect objects (RFC-0001). All old imported texture/FBO wrappers must
 * be destroyed via `lnv_gpu_texture_destroy` first (which makes zero GL calls while lost).
 * GL calls during restore target ONLY the new current context. If restore succeeds, the device
 * returns to the normal active current-context contract; if restore fails (e.g. unsupported
 * context, missing entry points, or OOM while recreating live resources), temporary objects
 * created during the attempt are cleaned up and the device remains in the lost state so the
 * host may retry `lnv_gpu_device_restore_gles3` or call `lnv_gpu_device_destroy`.
 * @thread owner thread (with the new host GL/GLES3 context current)
 * @ownership Borrows `device` and `import`; on LNV_OK, establishes the same active-phase
 *            context contract as `lnv_gpu_device_import_gles3` for the new context.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (not lost, frame open, or
 *         imported textures/FBOs still alive), LNV_ERR_UNSUPPORTED, LNV_ERR_OUT_OF_MEMORY,
 *         or LNV_ERR_DEVICE_LOST (backend/resource recreation error propagated per recovery.c).
 * @stability experimental
 */
LNV_API LnvResult lnv_gpu_device_restore_gles3(LnvGpuDevice *device, const LnvGpuGles3Import *import);

typedef struct LnvGpuGles3TextureImport {
    uint32_t size;                 /* = sizeof(LnvGpuGles3TextureImport) */
    uint32_t texture;              /* GLuint 2D texture name owned by host */
    uint32_t width;
    uint32_t height;
    LnvGpuFormat format;
    LnvGpuTextureUsage usage;      /* RENDER_TARGET, SAMPLED, COPY_SRC, COPY_DST */
    bool y_up;                     /* true if GL bottom-left origin (typical host texture); false if top-down */
    const char *debug_name;        /* optional, copied */
} LnvGpuGles3TextureImport;

LNV_INLINE LnvGpuGles3TextureImport lnv_gpu_gles3_texture_import_default(void)
{
    LnvGpuGles3TextureImport d;
    d.size = (uint32_t)sizeof(LnvGpuGles3TextureImport);
    d.texture = 0u;
    d.width = 0u;
    d.height = 0u;
    d.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    d.usage = LNV_GPU_TEXTURE_SAMPLED;
    d.y_up = true;
    d.debug_name = NULL;
    return d;
}

/**
 * Import a host-owned GLuint 2D texture into a GLES3/GL33 LnvGpuDevice.
 * Note: OpenGL ES 3.0 has no `glGetTexLevelParameter`; `width`, `height`, and `format` are
 * guaranteed by the host. A mismatch may produce visual artifacts or GL errors, never CPU
 * out-of-bounds memory access. Debug builds check `glGetError()` only while the device is
 * active with a valid current context (draining/logging any pre-existing host error first,
 * and never querying GL during lost-state cleanup).
 * @thread owner thread (with the imported GL/GLES3 context current)
 * @ownership Host keeps ownership of `import->texture`; Lunivect never deletes it.
 *            During normal active operation, the host MUST keep `import->texture` alive
 *            until `lnv_gpu_texture_destroy` completes. Lost exception: once the device is
 *            marked lost via `lnv_gpu_device_lost`, `import->texture` need not remain alive
 *            or current; `lnv_gpu_texture_destroy` makes zero GL calls and only releases the
 *            Lunivect wrapper handle (required before `lnv_gpu_device_restore_gles3`).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_DEVICE_LOST, LNV_ERR_UNSUPPORTED
 *         (non-GLES3 device or unsupported format/usage), or LNV_ERR_OUT_OF_MEMORY.
 * @stability experimental
 */
LNV_API LnvResult lnv_gpu_texture_import_gles3(LnvGpuDevice *device,
                                               const LnvGpuGles3TextureImport *import,
                                               LnvGpuTexture *out_texture);

typedef struct LnvGpuGles3FboImport {
    uint32_t size;                 /* = sizeof(LnvGpuGles3FboImport) */
    uint32_t fbo;                  /* GLuint framebuffer object name owned by host (may be 0 or non-zero e.g. QOpenGLWidget) */
    uint32_t width;
    uint32_t height;
    LnvGpuFormat format;
    uint32_t sample_count;         /* 0 or 1 = non-MSAA (default 1u); otherwise only 2, 4, or 8 accepted (aligned with gpu.h); > caps.max_msaa_samples or unsupported returns LNV_ERR_UNSUPPORTED */
    bool y_up;                     /* true for standard GL bottom-left FBOs */
    const char *debug_name;        /* optional, copied */
} LnvGpuGles3FboImport;

LNV_INLINE LnvGpuGles3FboImport lnv_gpu_gles3_fbo_import_default(void)
{
    LnvGpuGles3FboImport d;
    d.size = (uint32_t)sizeof(LnvGpuGles3FboImport);
    d.fbo = 0u;
    d.width = 0u;
    d.height = 0u;
    d.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    d.sample_count = 1u;
    d.y_up = true;
    d.debug_name = NULL;
    return d;
}

/**
 * Wrap a host-owned framebuffer object (e.g. Qt QOpenGLWidget::defaultFramebufferObject() or
 * Android GLSurfaceView FBO) as a color-only, write-only RENDER_TARGET LnvGpuTexture handle (ADR-0020 OQ-4).
 * `width`, `height`, `format`, and `sample_count` are guaranteed by the host (same Debug-only
 * active-context `glGetError()` contract as `lnv_gpu_texture_import_gles3`, never queried
 * during lost cleanup). `sample_count` accepts 0/1 (non-MSAA) or 2/4/8 (aligned with `gpu.h`);
 * any other value returns `LNV_ERR_INVALID_ARGUMENT`, and values exceeding device MSAA support
 * return `LNV_ERR_UNSUPPORTED`.
 * Rendering that requires depth/stencil must render to a Lunivect-owned target first and composite;
 * pairing an imported FBO with a Lunivect depth texture in the same render pass returns LNV_ERR_UNSUPPORTED.
 * @thread owner thread (with the imported GL/GLES3 context current)
 * @ownership Host keeps ownership of `import->fbo`; Lunivect never deletes it.
 *            During normal active operation, the host MUST keep `import->fbo` alive until
 *            `lnv_gpu_texture_destroy` completes. Lost exception: once `lnv_gpu_device_lost`
 *            is called, `import->fbo` need not remain alive or current; `lnv_gpu_texture_destroy`
 *            makes zero GL calls and only releases the wrapper handle (required before restore).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (incl. invalid sample_count outside {0,1,2,4,8}),
 *         LNV_ERR_DEVICE_LOST, LNV_ERR_UNSUPPORTED (incl. sample_count > max_msaa_samples),
 *         or LNV_ERR_OUT_OF_MEMORY.
 * @stability experimental
 */
LNV_API LnvResult lnv_gpu_texture_import_gles3_fbo(LnvGpuDevice *device,
                                                   const LnvGpuGles3FboImport *import,
                                                   LnvGpuTexture *out_texture);

LNV_EXTERN_C_END

#endif /* LUNIVECT_GPU_GLES3_H */
```

---

## 3. 勘误与增量补充（2026-12-20，T7-GPU-01 Part 3c）

为支持 Wayland 等绑定显示连接的原生窗口系统在不依赖先创建窗口的情况下完成 GLES3/EGL 设备与交换链匹配，在不破坏既有 `LnvGpuDeviceDesc` 二进制布局（`RFC-0021` `size` 门控尾部追加）的前提下，新增以下两项 `@stability experimental` 接口：

1. **`LnvGpuDeviceDesc::compatible_surface`（`include/lunivect/gpu.h`，`@stability experimental`）**
   - 尾部追加字段 `const LnvNativeSurface *compatible_surface;`，默认值 `NULL`（`lnv_gpu_device_desc_default()` 初始化为 `NULL`）；运行时通过 `LNV_DESC_HAS` 读取，保持旧尺寸 `desc->size` 完全兼容。
   - 仅在调用 `lnv_gpu_device_create` / `lnv_gpu_device_create_custom` 期间借用指针，Lunivect 不保存传入指针本身；`window` 可为 `NULL`；`kind == LNV_NATIVE_SURFACE_WAYLAND` 时要求 `display != NULL`（否则返回 `LNV_ERR_INVALID_ARGUMENT`），并在需要创建/恢复 Wayland 交换链的设备生命周期内由调用方保持 `display` 存活。
2. **`lnv_platform_native_display`（`include/lunivect/platform.h`，`@stability experimental`）**
   - 签名：`LNV_API LnvResult lnv_platform_native_display(const LnvPlatform *platform, LnvNativeSurface *out_surface);`
   - 仅填充 `out_surface->kind` 与 `out_surface->display`（其余字段清零），当前在 SDL3 Wayland 驱动下通过 `SDL_PROP_GLOBAL_VIDEO_WAYLAND_WL_DISPLAY_POINTER` 返回 `LNV_NATIVE_SURFACE_WAYLAND` 与 `wl_display *`；`host` 后端及未暴露无窗口显示句柄的驱动返回 `LNV_ERR_UNSUPPORTED`。`LnvApp` 在未显式指定 `compatible_surface` 时自动调用该接口并传入 `lnv_gpu_device_create`。
