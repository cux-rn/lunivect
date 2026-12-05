/*
 * Lunivect tests - a rendering fixture shared by the backend tests (D3D11, Vulkan, Metal).
 * SPDX-License-Identifier: MIT
 *
 * Every device renders into a 64x64 RGBA8 target that is read back through a READBACK buffer.
 * Shaders come from tests/gpu/shaders/generated/basic.h in the device's format.
 * The fixture counts the warnings and errors logged on its context (Vulkan validation messages,
 * leaks, fallbacks; not the "LNV_ERR_..." record of a failed call, which tests check themselves)
 * and fails the test on teardown if there was one; on D3D11 it also reads the debug layer.
 *
 * Environment:
 *   LNV_TEST_D3D11_HARDWARE=1  D3D11 on the default hardware adapter instead of WARP
 *   LNV_TEST_VK_HARDWARE=1     Vulkan on a hardware device instead of lavapipe
 *   LNV_TEST_VK_VALIDATION=1   Vulkan with the validation layer (incl. synchronization validation);
 *                              the layer must then be installed, or the warning fails the test
 *   LNV_TEST_VK_OPTIONAL=1     machines without any Vulkan loader or device (e.g. a CI runner without
 *                              a GPU driver): the Vulkan tests print SKIP instead of failing.
 *                              Without it, a missing Vulkan device is a failure.
 *   LNV_TEST_VK_PRESENT_OPTIONAL=1  Windows sessions whose processes run on a desktop that is never
 *                              displayed (KI-035, some sandboxed command runners): gpu.vulkan.swapchain
 *                              prints SKIP there instead of failing. It still runs on "Default".
 *   LNV_TEST_TIMESTAMPS_OPTIONAL=1  devices without GPU timestamp queries (caps.timestamp_queries ==
 *                              false): after verifying LNV_ERR_UNSUPPORTED, timing tests print SKIP
 *                              instead of failing. Without it, missing timestamp support is a failure.
 *
 * CI sets none of the *_OPTIONAL variables (except LNV_TEST_VK_OPTIONAL on a runner without a Vulkan
 * loader, and LNV_TEST_TIMESTAMPS_OPTIONAL on macOS per KI-038), so a capability that CI should cover
 * cannot turn into a silent skip there.
 */
#ifndef LUNIVECT_TESTS_RENDER_FX_H
#define LUNIVECT_TESTS_RENDER_FX_H

#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/gpu.h"

#define RT_SIZE 64

typedef struct RenderLog {
    int warnings;
    char last[1024];
} RenderLog;

typedef struct RenderFx {
    LnvContext *ctx;
    LnvLogSink sink;
    RenderLog log;
    LnvGpuDevice *dev;
    LnvGpuShader vs, ps_color, ps_tex;
    LnvGpuPipeline color, color_blend, tex;
    LnvGpuSampler nearest;
    LnvGpuTexture rt;
    LnvGpuBuffer rb;
} RenderFx;

typedef struct Vtx { float x, y, u, v; } Vtx;
typedef struct Params { float color[4]; float offset[4]; } Params;

/* Device flags for tests of `backend`, from the environment variables above. */
uint32_t render_device_flags(LnvGpuBackend backend);
/* True (and prints SKIP with the reason, once per process) when `backend` tests should be skipped:
 * only with LNV_TEST_VK_OPTIONAL=1 and only if no Vulkan device can be created (T1-GPU-03). */
bool render_skip(LnvGpuBackend backend);
/* Context with the warning-counting log sink (no device). */
bool render_fx_context(RenderFx *f);
/* Shaders, pipelines, sampler, render target and readback buffer on f->dev. */
bool render_fx_setup(RenderFx *f);
/* Context + device on `backend` + setup. Prints the reason when the device cannot be created. */
bool render_fx_init(RenderFx *f, LnvGpuBackend backend);
void render_fx_destroy_objects(RenderFx *f);
/* Wait, check the debug layer / logged warnings, destroy everything. */
void render_fx_destroy(RenderFx *f, int line);

/* A shader of the basic set in the device's format; 0 when the header has no code for it. */
LnvGpuShader render_shader(LnvGpuDevice *dev, bool (*fn)(LnvGpuShaderFormat, LnvGpuShaderDesc *));
/* Two triangles covering [x0,x1] x [y0,y1] in NDC; uv (0,0) at the top-left corner. */
void render_quad(Vtx *v, float x0, float y0, float x1, float y1);
/* Acquire a command buffer and begin a pass on f->rt, cleared to the color. */
LnvGpuCommandBuffer *render_begin_rt_pass(RenderFx *f, float r, float g, float b, float a);
/* Copy f->rt to `px` (RGBA8, 64 x 64, tightly packed) in a frame of its own. */
bool render_read_rt(RenderFx *f, unsigned char *px);
bool render_px_near(const unsigned char *px, int x, int y, int r, int g, int b, int a);

#define CHECK_PX(px, x, y, r, g, b, a)                                                                           \
    do {                                                                                                        \
        if (!render_px_near((px), (x), (y), (r), (g), (b), (a))) {                                              \
            const unsigned char *p_ = (px) + ((y) * RT_SIZE + (x)) * 4;                                         \
            lnv_test_failf(__FILE__, __LINE__, "pixel (%d,%d) = (%d,%d,%d,%d), expected (%d,%d,%d,%d)", (x), (y), \
                           p_[0], p_[1], p_[2], p_[3], (r), (g), (b), (a));                                     \
        }                                                                                                       \
    } while (0)

#endif /* LUNIVECT_TESTS_RENDER_FX_H */
