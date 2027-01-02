/*
 * Tests: Direct3D 12 backend (T6-GPU-02, ADR-0019).
 * SPDX-License-Identifier: MIT
 *
 * Covers device/adapter selection, D3D12MA + LnvAllocator integration, per-frame command
 * allocators & monotonic fence synchronization, GPU/UPLOAD/READBACK buffers, 2D & 2D_ARRAY
 * textures + Placed RT DiscardResource initialization, copy commands, Flip-Discard swapchain,
 * GPU timestamp queries, deduplicated 2048-slot sampler heap, root signature caching, graphics
 * draw pipelines, device-loss recovery (simulate_loss + ID3D12Device5::RemoveDevice), Embedded
 * host device/command-list/texture/NV12-plane import contract, and COM refcount conservation.
 */
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/gpu.h"
#include "lunivect/gpu_d3d12.h"
#include "shaders/generated/basic.h"

#define COBJMACROS
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct D12CountingAlloc_ {
    LnvAllocator iface;
    const LnvAllocator *inner;
    uint64_t alloc_count;
    uint64_t free_count;
    uint64_t live_bytes;
    int left;                  /* so many more succeed, if `failing` */
    bool failing;
} D12CountingAlloc_;

static bool d12_cnt_none_left_(D12CountingAlloc_ *c)
{
    return c->failing && c->left-- <= 0;
}

static void *d12_cnt_alloc_(void *user, size_t size, size_t align)
{
    D12CountingAlloc_ *c = (D12CountingAlloc_ *)user;
    void *p = d12_cnt_none_left_(c) ? NULL : lnv_alloc(c->inner, size, align);
    if (p != NULL) {
        c->alloc_count++;
        c->live_bytes += (uint64_t)size;
    }
    return p;
}

static void *d12_cnt_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    D12CountingAlloc_ *c = (D12CountingAlloc_ *)user;
    void *p = d12_cnt_none_left_(c) ? NULL : lnv_realloc(c->inner, ptr, old_size, new_size, align);
    if (p != NULL) {
        if (ptr == NULL) c->alloc_count++;
        c->live_bytes = c->live_bytes - (uint64_t)old_size + (uint64_t)new_size;
    }
    return p;
}

static void d12_cnt_free_(void *user, void *ptr, size_t size, size_t align)
{
    D12CountingAlloc_ *c = (D12CountingAlloc_ *)user;
    if (ptr == NULL) return;
    c->free_count++;
    c->live_bytes -= (uint64_t)size;
    lnv_free(c->inner, ptr, size, align);
}

static void d12_cnt_init_(D12CountingAlloc_ *c)
{
    memset(c, 0, sizeof(*c));
    c->inner = lnv_default_allocator();
    c->iface.size = (uint32_t)sizeof(LnvAllocator);
    c->iface.alloc = d12_cnt_alloc_;
    c->iface.realloc = d12_cnt_realloc_;
    c->iface.free = d12_cnt_free_;
    c->iface.user = c;
}

typedef struct D12Fx_ {
    D12CountingAlloc_ alloc;
    LnvContext *ctx;
    LnvGpuDevice *dev;
} D12Fx_;

static bool d12_fx_init_ex_(D12Fx_ *f, uint32_t frames_in_flight, uint32_t extra_flags)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    const char *hw = getenv("LNV_TEST_D3D12_HARDWARE");
    memset(f, 0, sizeof(*f));
    d12_cnt_init_(&f->alloc);
    cd.allocator = &f->alloc.iface;
    cd.flags = LNV_CONTEXT_CHECK_THREAD;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK) return false;
    dd.backend = LNV_GPU_BACKEND_D3D12;
    dd.frames_in_flight = frames_in_flight;
    dd.flags = extra_flags;
    if (hw == NULL || hw[0] == '\0' || hw[0] == '0') {
        dd.flags |= LNV_GPU_DEVICE_SOFTWARE;
    }
    if (lnv_gpu_device_create(f->ctx, &dd, &f->dev) != LNV_OK) {
        printf("  d3d12 device create failed: %s\n", lnv_context_last_error(f->ctx));
        lnv_context_destroy(f->ctx);
        f->ctx = NULL;
        return false;
    }
    return true;
}

static bool d12_fx_init_(D12Fx_ *f)
{
    return d12_fx_init_ex_(f, 2u, LNV_GPU_DEVICE_DEBUG);
}

static void d12_fx_destroy_(D12Fx_ *f)
{
    lnv_gpu_device_destroy(f->dev);
    f->dev = NULL;
    lnv_context_destroy(f->ctx);
    f->ctx = NULL;
    LNV_CHECK(f->alloc.alloc_count > 0u);
    LNV_CHECK_EQ_U64(f->alloc.live_bytes, 0u);
}

static void test_d3d12_device_and_caps(void)
{
    D12Fx_ f;
    LnvGpuCaps caps;
    LnvGpuDevice *auto_dev = NULL;
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    const bool had_dcomp = GetModuleHandleW(L"dcomp.dll") != NULL; /* another test of this process has used it (KI-360) */
    LNV_REQUIRE(d12_fx_init_(&f));
    caps = lnv_gpu_caps_init();
    LNV_CHECK_OK(lnv_gpu_device_caps(f.dev, &caps));
    /* RFC-0030: querying caps must NOT load dcomp.dll when no transparent swapchain is created. */
    LNV_CHECK(had_dcomp || GetModuleHandleW(L"dcomp.dll") == NULL);
    printf("  d3d12 device: '%s' driver %s (%s)\n", caps.device_name, caps.driver_version,
           caps.software ? "software" : "hardware");
    LNV_CHECK(caps.backend == LNV_GPU_BACKEND_D3D12);
    LNV_CHECK(caps.shader_format == LNV_GPU_SHADER_DXIL);
    LNV_CHECK(caps.device_name[0] != '\0');
    LNV_CHECK(caps.max_texture_2d == 16384u);
    LNV_CHECK(caps.uniform_offset_alignment == 256u);
    LNV_CHECK((caps.present_modes & (1u << LNV_GPU_PRESENT_FIFO)) != 0u);
    LNV_CHECK((caps.present_modes & (1u << LNV_GPU_PRESENT_MAILBOX)) != 0u);
    LNV_CHECK(caps.timestamp_queries);
    LNV_CHECK((lnv_gpu_device_format_features(f.dev, LNV_GPU_FORMAT_BGRA8_UNORM) &
               (LNV_GPU_FORMAT_FEATURE_SAMPLED | LNV_GPU_FORMAT_FEATURE_FILTERABLE |
                LNV_GPU_FORMAT_FEATURE_RENDER_TARGET | LNV_GPU_FORMAT_FEATURE_BLENDABLE |
                LNV_GPU_FORMAT_FEATURE_SWAPCHAIN)) ==
              (LNV_GPU_FORMAT_FEATURE_SAMPLED | LNV_GPU_FORMAT_FEATURE_FILTERABLE |
               LNV_GPU_FORMAT_FEATURE_RENDER_TARGET | LNV_GPU_FORMAT_FEATURE_BLENDABLE |
               LNV_GPU_FORMAT_FEATURE_SWAPCHAIN));
    LNV_CHECK((lnv_gpu_device_format_features(f.dev, LNV_GPU_FORMAT_RGBA32_FLOAT) & LNV_GPU_FORMAT_FEATURE_BLENDABLE) ==
              0u);
    LNV_CHECK((lnv_gpu_device_format_features(f.dev, LNV_GPU_FORMAT_D32_FLOAT) &
               LNV_GPU_FORMAT_FEATURE_DEPTH_STENCIL) != 0u);

    /* ADR-0019 §2.2: AUTO still picks D3D11 when LNV_GPU_D3D11=ON, or D3D12 otherwise. */
    LNV_CHECK_OK(lnv_gpu_device_create(f.ctx, &dd, &auto_dev));
    if (auto_dev != NULL) {
        caps = lnv_gpu_caps_init();
        LNV_CHECK_OK(lnv_gpu_device_caps(auto_dev, &caps));
#if defined(LNV_GPU_HAS_D3D11)
        LNV_CHECK(caps.backend == LNV_GPU_BACKEND_D3D11);
#else
        LNV_CHECK(caps.backend == LNV_GPU_BACKEND_D3D12);
#endif
        lnv_gpu_device_destroy(auto_dev);
    }

    /* Hardware adapter check when available (non-fatal if runner has no hardware GPU). */
    dd.backend = LNV_GPU_BACKEND_D3D12;
    dd.flags = LNV_GPU_DEVICE_REQUIRE_HARDWARE;
    {
        LnvResult hw_r = lnv_gpu_device_create(f.ctx, &dd, &auto_dev);
        if (hw_r == LNV_OK && auto_dev != NULL) {
            caps = lnv_gpu_caps_init();
            LNV_CHECK_OK(lnv_gpu_device_caps(auto_dev, &caps));
            printf("  d3d12 hardware: '%s'\n", caps.device_name);
            LNV_CHECK(caps.backend == LNV_GPU_BACKEND_D3D12 && !caps.software);
            lnv_gpu_device_destroy(auto_dev);
        } else {
            LNV_CHECK(hw_r == LNV_ERR_UNSUPPORTED);
            printf("  d3d12 hardware: none available (%s); skipping hardware assertion\n",
                   lnv_context_last_error(f.ctx));
        }
    }
    d12_fx_destroy_(&f);
}

static void test_d3d12_buffers_upload_readback(void)
{
    D12Fx_ f;
    LnvGpuBufferDesc bd;
    LnvGpuBuffer gpu_a = {0}, gpu_b = {0}, unused = {0}, rb = {0};
    unsigned char init_bytes[304]; /* multiple of 16 (UNIFORM rule) and not 256 (tests 256B padding) */
    unsigned char out_bytes[304];
    uint32_t i, frame;
    LNV_REQUIRE(d12_fx_init_ex_(&f, 3u, LNV_GPU_DEVICE_DEBUG));
    for (i = 0u; i < sizeof(init_bytes); ++i) init_bytes[i] = (unsigned char)((i * 37u + 13u) & 0xFFu);

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = sizeof(init_bytes);
    bd.usage = LNV_GPU_BUFFER_UNIFORM | LNV_GPU_BUFFER_COPY_SRC | LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_GPU;
    bd.debug_name = "d12-init-buf";
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, init_bytes, &gpu_a) == LNV_OK);

    /* Initial-data buffer destroyed before any execute must cancel staging cleanly. */
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, init_bytes, &unused) == LNV_OK);
    lnv_gpu_buffer_destroy(f.dev, unused);

    bd.usage = LNV_GPU_BUFFER_VERTEX | LNV_GPU_BUFFER_COPY_SRC | LNV_GPU_BUFFER_COPY_DST;
    bd.debug_name = "d12-dst-buf";
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, NULL, &gpu_b) == LNV_OK);

    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    bd.debug_name = "d12-rb-buf";
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, NULL, &rb) == LNV_OK);

    /* Frame 1: GPU->GPU copy from initial-data buffer, then GPU->READBACK. */
    {
        LnvGpuCommandBuffer *cmd = NULL;
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
        lnv_gpu_cmd_copy_buffer(cmd, gpu_a, 0u, gpu_b, 0u, sizeof(init_bytes));
        lnv_gpu_cmd_copy_buffer(cmd, gpu_b, 0u, rb, 0u, sizeof(init_bytes));
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
        memset(out_bytes, 0, sizeof(out_bytes));
        LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, rb, 0u, out_bytes, sizeof(out_bytes)));
        LNV_CHECK(memcmp(init_bytes, out_bytes, sizeof(init_bytes)) == 0);
    }

    /* Multi-frame transient upload + fence pacing across 20 frames; steady state must be 0 heap allocs. */
    {
        uint64_t steady_allocs = 0u;
        for (frame = 0u; frame < 20u; ++frame) {
            LnvGpuCommandBuffer *cmd = NULL;
            LnvGpuTransient tr;
            uint32_t tag = 0x10203040u + frame;
            uint32_t got = 0u;
            if (frame == 6u) steady_allocs = f.alloc.alloc_count;
            LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, 64u, 16u, &tr) == LNV_OK);
            memcpy(tr.data, &tag, sizeof(tag));
            LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
            lnv_gpu_cmd_copy_buffer(cmd, tr.buffer, tr.offset, gpu_b, 0u, sizeof(tag));
            lnv_gpu_cmd_copy_buffer(cmd, gpu_b, 0u, rb, 0u, sizeof(tag));
            LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
            LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
            if (frame == 19u) {
                LNV_CHECK_EQ_U64(f.alloc.alloc_count, steady_allocs);
                LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
                LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, rb, 0u, &got, sizeof(got)));
                LNV_CHECK_EQ_U64(got, tag);
            }
        }
    }

    lnv_gpu_buffer_destroy(f.dev, gpu_a);
    lnv_gpu_buffer_destroy(f.dev, gpu_b);
    lnv_gpu_buffer_destroy(f.dev, rb);
    d12_fx_destroy_(&f);
}

static void test_d3d12_textures_clear_and_copies(void)
{
    D12Fx_ f;
    LnvGpuTextureDesc td;
    LnvGpuTextureData init[2];
    LnvGpuTexture tex = {0}, arr = {0}, rt = {0}, unused = {0};
    LnvGpuBufferDesc bd;
    LnvGpuBuffer rb = {0};
    unsigned char layer0[16] = {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 0, 255};
    unsigned char layer1[16] = {10, 20, 30, 255, 40, 50, 60, 255, 70, 80, 90, 255, 100, 110, 120, 255};
    unsigned char patch[4] = {11, 22, 33, 255};
    unsigned char px[512];
    LnvGpuTextureRegion reg;
    LnvGpuCommandBuffer *cmd = NULL;

    LNV_REQUIRE(d12_fx_init_(&f));

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = 2u;
    td.height = 2u;
    td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_SRC | LNV_GPU_TEXTURE_COPY_DST;
    td.debug_name = "d12-tex-2x2";
    init[0].data = layer0;
    init[0].row_pitch = 8u;
    init[1].data = layer1;
    init[1].row_pitch = 8u;
    LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, &init[0], &tex) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, &init[0], &unused) == LNV_OK);
    lnv_gpu_texture_destroy(f.dev, unused);

    td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY;
    td.array_layers = 2u;
    td.debug_name = "d12-tex-arr";
    LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, init, &arr) == LNV_OK);

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = 4u;
    td.height = 4u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC | LNV_GPU_TEXTURE_COPY_DST;
    td.debug_name = "d12-rt-4x4";
    LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, NULL, &rt) == LNV_OK);

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = 4096u;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, NULL, &rb) == LNV_OK);

    /* 1. Placed RT first use with LOAD_DONT_CARE (DiscardResource path), then CLEAR + readback. */
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
    {
        LnvGpuColorAttachment att;
        LnvGpuRenderPassDesc rp = lnv_gpu_render_pass_desc_default();
        memset(&att, 0, sizeof(att));
        att.texture = rt;
        att.load = LNV_GPU_LOAD_DONT_CARE;
        att.store = LNV_GPU_STORE_STORE;
        rp.color = &att;
        rp.color_count = 1u;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);

        att.load = LNV_GPU_LOAD_CLEAR;
        att.clear[0] = 0.25f;
        att.clear[1] = 0.5f;
        att.clear[2] = 0.75f;
        att.clear[3] = 1.0f;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);
    }
    memset(&reg, 0, sizeof(reg));
    reg.width = 4u;
    reg.height = 4u;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &reg, rb, 0u, 256u);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
    LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, rb, 0u, px, 256u));
    LNV_CHECK(px[0] >= 63u && px[0] <= 65u && px[1] >= 127u && px[1] <= 129u && px[2] >= 190u && px[2] <= 192u &&
              px[3] == 255u);

    /* 2. Sub-region update + texture-to-texture copy from array layer 1 -> rt -> readback. */
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    memset(&reg, 0, sizeof(reg));
    reg.x = 1u;
    reg.y = 1u;
    reg.width = 1u;
    reg.height = 1u;
    LNV_CHECK_OK(lnv_gpu_texture_update(f.dev, tex, &reg, patch, 4u));
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
    {
        LnvGpuTextureRegion src_r, dst_r;
        memset(&src_r, 0, sizeof(src_r));
        src_r.width = 2u;
        src_r.height = 2u;
        memset(&dst_r, 0, sizeof(dst_r));
        dst_r.width = 2u;
        dst_r.height = 2u;
        lnv_gpu_cmd_copy_texture(cmd, tex, &src_r, rt, &dst_r);

        src_r.layer = 1u;
        dst_r.x = 2u;
        lnv_gpu_cmd_copy_texture(cmd, arr, &src_r, rt, &dst_r);
    }
    memset(&reg, 0, sizeof(reg));
    reg.width = 4u;
    reg.height = 2u;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &reg, rb, 0u, 256u);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
    LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, rb, 0u, px, 512u));
    /* (0,0) = layer0[0] red; (1,1) = patch (11,22,33,255); (2,0) = layer1[0] (10,20,30,255) */
    LNV_CHECK(px[0] == 255u && px[1] == 0u && px[2] == 0u && px[3] == 255u);
    LNV_CHECK(px[256 + 4] == 11u && px[256 + 5] == 22u && px[256 + 6] == 33u && px[256 + 7] == 255u);
    LNV_CHECK(px[8] == 10u && px[9] == 20u && px[10] == 30u && px[11] == 255u);

    lnv_gpu_texture_destroy(f.dev, tex);
    lnv_gpu_texture_destroy(f.dev, arr);
    lnv_gpu_texture_destroy(f.dev, rt);
    lnv_gpu_buffer_destroy(f.dev, rb);
    d12_fx_destroy_(&f);
}

static LRESULT CALLBACK d12_test_wndproc_(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void test_d3d12_swapchain(void)
{
    D12Fx_ f;
    WNDCLASSW wc;
    HWND hwnd;
    LnvGpuSwapchainDesc sd;
    LnvGpuSwapchain *sc = NULL;
    LnvGpuTexture back = {0};
    LnvGpuTextureDesc td;
    int i;

    LNV_REQUIRE(d12_fx_init_(&f));
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = d12_test_wndproc_;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"LunivectD3D12TestWindow";
    (void)RegisterClassW(&wc);
    hwnd = CreateWindowExW(0, L"LunivectD3D12TestWindow", L"lunivect d3d12 test", WS_OVERLAPPEDWINDOW, 0, 0, 200, 150,
                           NULL, NULL, wc.hInstance, NULL);
    LNV_REQUIRE(hwnd != NULL);

    memset(&sd, 0, sizeof(sd));
    sd.size = (uint32_t)sizeof(sd);
    sd.surface.kind = LNV_NATIVE_SURFACE_WIN32;
    sd.surface.window = hwnd;
    sd.width = 128u;
    sd.height = 96u;
    sd.format = LNV_GPU_FORMAT_BGRA8_UNORM_SRGB;
    sd.present_mode = LNV_GPU_PRESENT_MAILBOX;
    sd.debug_name = "d12-test-sc";
    LNV_CHECK_OK(lnv_gpu_swapchain_create(f.dev, &sd, &sc));
    LNV_REQUIRE(sc != NULL);

    for (i = 0; i < 6; ++i) {
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment att;
        LnvGpuRenderPassDesc rp = lnv_gpu_render_pass_desc_default();
        if (i == 3) LNV_CHECK_OK(lnv_gpu_swapchain_resize(sc, 64u, 48u));
        LNV_CHECK_OK(lnv_gpu_swapchain_wait(sc, 2000000000));
        LNV_CHECK_OK(lnv_gpu_swapchain_wait(sc, 0));
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_CHECK_OK(lnv_gpu_swapchain_acquire(sc, &back));
        LNV_CHECK_OK(lnv_gpu_texture_desc(f.dev, back, &td));
        LNV_CHECK(td.width == (i < 3 ? 128u : 64u) && td.format == LNV_GPU_FORMAT_BGRA8_UNORM_SRGB);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
        memset(&att, 0, sizeof(att));
        att.texture = back;
        att.load = LNV_GPU_LOAD_CLEAR;
        att.clear[0] = 0.1f * (float)i;
        att.clear[1] = 0.5f;
        att.clear[3] = 1.0f;
        rp.color = &att;
        rp.color_count = 1u;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        LNV_CHECK_OK(lnv_gpu_swapchain_present(sc));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    }

    /* Minimized (0x0) returns LNV_ERR_BUSY on acquire; restoring size resumes cleanly. */
    LNV_CHECK_OK(lnv_gpu_swapchain_resize(sc, 0u, 0u));
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_acquire(sc, &back), LNV_ERR_BUSY);
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_CHECK_OK(lnv_gpu_swapchain_resize(sc, 96u, 64u));

    lnv_gpu_swapchain_destroy(sc);
    DestroyWindow(hwnd);
    d12_fx_destroy_(&f);
}

static void test_d3d12_timing(void)
{
    D12Fx_ f;
    LnvGpuTextureDesc td;
    LnvGpuTexture rt = {0};
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuFrameInfo info;
    LnvGpuFrameTiming ft;
    LnvGpuTimingScope scopes[4];
    LnvGpuColorAttachment att;
    LnvGpuRenderPassDesc rp = lnv_gpu_render_pass_desc_default();

    LNV_REQUIRE(d12_fx_init_(&f));
    LNV_CHECK_OK(lnv_gpu_set_timing(f.dev, true));
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = 32u;
    td.height = 32u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
    LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, NULL, &rt) == LNV_OK);

    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, &info) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_begin_timing(cmd, "clear");
    memset(&att, 0, sizeof(att));
    att.texture = rt;
    att.load = LNV_GPU_LOAD_CLEAR;
    att.clear[3] = 1.0f;
    rp.color = &att;
    rp.color_count = 1u;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_end_render_pass(cmd);
    lnv_gpu_cmd_end_timing(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));

    memset(&ft, 0, sizeof(ft));
    memset(scopes, 0, sizeof(scopes));
    LNV_CHECK_OK(lnv_gpu_frame_timing(f.dev, info.frame, &ft, scopes, 4u));
    LNV_CHECK_EQ_U64(ft.frame, info.frame);
    LNV_CHECK(ft.scope_count == 1u);
    LNV_CHECK(strcmp(scopes[0].label, "clear") == 0);
    LNV_CHECK(scopes[0].end_ns >= scopes[0].begin_ns);

    lnv_gpu_texture_destroy(f.dev, rt);
    d12_fx_destroy_(&f);
}

static void d12_flush_deferred_(LnvGpuDevice *dev)
{
    int i;
    /* Advance enough frames to retire deferred-destruction slots cleanly. */
    for (i = 0; i < 4; ++i) {
        LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    }
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);
}

static void test_d3d12_sampler_dedup_and_limit(void)
{
    D12Fx_ f;
    LnvGpuSamplerDesc sd;
    LnvGpuSampler *dups = NULL;
    LnvGpuSampler *uniq = NULL;
    LnvGpuSampler extra = {0}, dup_of_existing = {0};
    uint32_t i;

    LNV_REQUIRE(d12_fx_init_(&f));
    dups = (LnvGpuSampler *)calloc(3000u, sizeof(LnvGpuSampler));
    uniq = (LnvGpuSampler *)calloc(2048u, sizeof(LnvGpuSampler));
    LNV_REQUIRE(dups != NULL && uniq != NULL);

    /* 3,000 identical samplers (including -0.0f vs +0.0f min_lod) must deduplicate to 1 slot. */
    for (i = 0u; i < 3000u; ++i) {
        memset(&sd, 0, sizeof(sd));
        sd.size = (uint32_t)sizeof(sd);
        sd.min_filter = LNV_GPU_FILTER_LINEAR;
        sd.mag_filter = LNV_GPU_FILTER_LINEAR;
        sd.mip_filter = LNV_GPU_FILTER_LINEAR;
        sd.address_u = LNV_GPU_ADDRESS_CLAMP_TO_EDGE;
        sd.address_v = LNV_GPU_ADDRESS_CLAMP_TO_EDGE;
        sd.address_w = LNV_GPU_ADDRESS_CLAMP_TO_EDGE;
        sd.min_lod = (i & 1u) ? -0.0f : +0.0f;
        sd.max_lod = 16.0f;
        LNV_REQUIRE(lnv_gpu_sampler_create(f.dev, &sd, &dups[i]) == LNV_OK);
    }
    for (i = 0u; i < 3000u; ++i) lnv_gpu_sampler_destroy(f.dev, dups[i]);
    d12_flush_deferred_(f.dev);

    /* 2,048 distinct samplers fill the global shader-visible sampler heap. */
    for (i = 0u; i < 2048u; ++i) {
        memset(&sd, 0, sizeof(sd));
        sd.size = (uint32_t)sizeof(sd);
        sd.min_filter = LNV_GPU_FILTER_NEAREST;
        sd.mag_filter = LNV_GPU_FILTER_NEAREST;
        sd.mip_filter = LNV_GPU_FILTER_NEAREST;
        sd.address_u = LNV_GPU_ADDRESS_CLAMP_TO_EDGE;
        sd.address_v = LNV_GPU_ADDRESS_CLAMP_TO_EDGE;
        sd.address_w = LNV_GPU_ADDRESS_CLAMP_TO_EDGE;
        sd.min_lod = (float)i * 0.25f;
        sd.max_lod = 1000.0f;
        LNV_REQUIRE(lnv_gpu_sampler_create(f.dev, &sd, &uniq[i]) == LNV_OK);
    }

    /* 2,049th distinct sampler must fail cleanly with LNV_ERR_LIMIT_EXCEEDED. */
    memset(&sd, 0, sizeof(sd));
    sd.size = (uint32_t)sizeof(sd);
    sd.min_filter = LNV_GPU_FILTER_NEAREST;
    sd.mag_filter = LNV_GPU_FILTER_NEAREST;
    sd.mip_filter = LNV_GPU_FILTER_NEAREST;
    sd.address_u = LNV_GPU_ADDRESS_CLAMP_TO_EDGE;
    sd.address_v = LNV_GPU_ADDRESS_CLAMP_TO_EDGE;
    sd.address_w = LNV_GPU_ADDRESS_CLAMP_TO_EDGE;
    sd.min_lod = 2048.0f * 0.25f;
    sd.max_lod = 1000.0f;
    LNV_CHECK_EQ_INT(lnv_gpu_sampler_create(f.dev, &sd, &extra), LNV_ERR_LIMIT_EXCEEDED);

    /* A duplicate of an existing sampler still succeeds when the heap is full (refcount++). */
    sd.min_lod = 0.0f;
    LNV_CHECK_OK(lnv_gpu_sampler_create(f.dev, &sd, &dup_of_existing));
    lnv_gpu_sampler_destroy(f.dev, dup_of_existing);

    /* Releasing one unique sampler frees its slot after frame retirement. */
    lnv_gpu_sampler_destroy(f.dev, uniq[1024u]);
    uniq[1024u].id = 0u;
    d12_flush_deferred_(f.dev);

    sd.min_lod = 2048.0f * 0.25f;
    LNV_CHECK_OK(lnv_gpu_sampler_create(f.dev, &sd, &extra));

    lnv_gpu_sampler_destroy(f.dev, extra);
    for (i = 0u; i < 2048u; ++i) {
        if (uniq[i].id != 0u) lnv_gpu_sampler_destroy(f.dev, uniq[i]);
    }
    free(dups);
    free(uniq);
    d12_fx_destroy_(&f);
}

typedef struct D12Vtx_ {
    float x, y, u, v;
} D12Vtx_;

typedef struct D12Params_ {
    float color[4];
    float offset[4];
} D12Params_;

static bool d12_px_near_(const uint8_t *px, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    int dr = (int)px[0] - (int)r;
    int dg = (int)px[1] - (int)g;
    int db = (int)px[2] - (int)b;
    int da = (int)px[3] - (int)a;
    if (dr < 0) dr = -dr;
    if (dg < 0) dg = -dg;
    if (db < 0) db = -db;
    if (da < 0) da = -da;
    return dr <= 2 && dg <= 2 && db <= 2 && da <= 2;
}

static void test_d3d12_graphics_draw_and_rootsig(void)
{
    D12Fx_ f;
    LnvGpuShaderDesc vsd, ps_col_d, ps_tex_d;
    LnvGpuShader vs = {0}, ps_col = {0}, ps_tex = {0};
    LnvGpuPipeline pipe_solid = {0}, pipe_blend = {0}, pipe_tex = {0};
    LnvGpuSampler smp = {0};
    LnvGpuTexture rt = {0}, tex = {0};
    LnvGpuBuffer vb = {0}, ib = {0}, ub = {0}, rb = {0};
    LnvGpuVertexBufferLayout vbl = {sizeof(D12Vtx_), LNV_GPU_STEP_VERTEX};
    LnvGpuVertexAttribute attrs[2] = {
        {0u, LNV_GPU_VERTEX_FLOAT2, 0u, 0u},
        {1u, LNV_GPU_VERTEX_FLOAT2, 8u, 0u},
    };
    static const D12Vtx_ k_quad[4] = {
        {-1.0f, -1.0f, 0.0f, 1.0f},
        { 1.0f, -1.0f, 1.0f, 1.0f},
        { 1.0f,  1.0f, 1.0f, 0.0f},
        {-1.0f,  1.0f, 0.0f, 0.0f},
    };
    static const uint16_t k_idx[6] = {0u, 1u, 2u, 0u, 2u, 3u};
    static const uint8_t k_tex_px[2u * 2u * 4u] = {
        255u, 0u,   0u,   255u,   0u,   255u, 0u,   255u,
        0u,   0u,   255u, 255u,   255u, 255u, 0u,   255u,
    };
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvGpuSamplerDesc sd;
    LnvGpuPipelineDesc pd;
    LnvGpuColorTarget ct;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuColorAttachment att;
    LnvGpuRenderPassDesc rp = lnv_gpu_render_pass_desc_default();
    LnvGpuBindGroupEntry binds[2];
    LnvGpuBindGroupDesc bgd;
    LnvGpuTextureRegion reg;
    LnvGpuTextureData init_td;
    D12Params_ p_base, p_blend;
    uint32_t frame;
    uint64_t allocs_before = 0u;
    uint8_t *px = NULL;

    LNV_REQUIRE(d12_fx_init_(&f));
    LNV_REQUIRE(lnv_shader_basic_vs_main(LNV_GPU_SHADER_DXIL, &vsd));
    LNV_REQUIRE(lnv_shader_basic_ps_color(LNV_GPU_SHADER_DXIL, &ps_col_d));
    LNV_REQUIRE(lnv_shader_basic_ps_tex(LNV_GPU_SHADER_DXIL, &ps_tex_d));
    LNV_REQUIRE(lnv_gpu_shader_create(f.dev, &vsd, &vs) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_shader_create(f.dev, &ps_col_d, &ps_col) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_shader_create(f.dev, &ps_tex_d, &ps_tex) == LNV_OK);

    /* Two pipelines with identical binding layout (solid + alpha blend) share the cached root sig. */
    memset(&ct, 0, sizeof(ct));
    ct.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = vs;
    pd.fragment_shader = ps_col;
    pd.vertex_buffers = &vbl;
    pd.vertex_buffer_count = 1u;
    pd.attributes = attrs;
    pd.attribute_count = 2u;
    pd.color_targets = &ct;
    pd.color_target_count = 1u;
    pd.debug_name = "d12.solid";
    LNV_REQUIRE(lnv_gpu_pipeline_create(f.dev, &pd, &pipe_solid) == LNV_OK);

    ct.blend.enabled = true;
    ct.blend.src_color = LNV_GPU_BLEND_SRC_ALPHA;
    ct.blend.dst_color = LNV_GPU_BLEND_ONE_MINUS_SRC_ALPHA;
    ct.blend.src_alpha = LNV_GPU_BLEND_ONE;
    ct.blend.dst_alpha = LNV_GPU_BLEND_ONE_MINUS_SRC_ALPHA;
    pd.debug_name = "d12.blend";
    LNV_REQUIRE(lnv_gpu_pipeline_create(f.dev, &pd, &pipe_blend) == LNV_OK);

    ct.blend.enabled = false;
    pd.fragment_shader = ps_tex;
    pd.debug_name = "d12.tex";
    LNV_REQUIRE(lnv_gpu_pipeline_create(f.dev, &pd, &pipe_tex) == LNV_OK);

    memset(&sd, 0, sizeof(sd));
    sd.size = (uint32_t)sizeof(sd);
    sd.min_filter = LNV_GPU_FILTER_NEAREST;
    sd.mag_filter = LNV_GPU_FILTER_NEAREST;
    sd.mip_filter = LNV_GPU_FILTER_NEAREST;
    sd.address_u = LNV_GPU_ADDRESS_CLAMP_TO_EDGE;
    sd.address_v = LNV_GPU_ADDRESS_CLAMP_TO_EDGE;
    sd.address_w = LNV_GPU_ADDRESS_CLAMP_TO_EDGE;
    LNV_REQUIRE(lnv_gpu_sampler_create(f.dev, &sd, &smp) == LNV_OK);

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = 64u;
    td.height = 64u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, NULL, &rt) == LNV_OK);

    td.width = 2u;
    td.height = 2u;
    td.usage = LNV_GPU_TEXTURE_SAMPLED;
    memset(&init_td, 0, sizeof(init_td));
    init_td.data = k_tex_px;
    init_td.row_pitch = 8u;
    LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, &init_td, &tex) == LNV_OK);

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = sizeof(k_quad);
    bd.usage = LNV_GPU_BUFFER_VERTEX;
    bd.memory = LNV_GPU_MEMORY_GPU;
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, k_quad, &vb) == LNV_OK);

    bd.byte_size = sizeof(k_idx);
    bd.usage = LNV_GPU_BUFFER_INDEX;
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, k_idx, &ib) == LNV_OK);

    bd.byte_size = 512u;
    bd.usage = LNV_GPU_BUFFER_UNIFORM | LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_GPU;
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, NULL, &ub) == LNV_OK);

    bd.byte_size = 64u * 256u;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, NULL, &rb) == LNV_OK);

    memset(&p_base, 0, sizeof(p_base));
    p_base.color[0] = 0.0f; p_base.color[1] = 0.0f; p_base.color[2] = 1.0f; p_base.color[3] = 1.0f;
    memset(&p_blend, 0, sizeof(p_blend));
    p_blend.color[0] = 1.0f; p_blend.color[1] = 0.0f; p_blend.color[2] = 0.0f; p_blend.color[3] = 0.5f;

    /* Run 20 frames: verify pixel output on frame 1 and zero heap allocations in steady state. */
    for (frame = 0u; frame < 20u; ++frame) {
        if (frame == 4u) allocs_before = f.alloc.alloc_count;

        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_CHECK_OK(lnv_gpu_buffer_update(f.dev, ub, 0u, &p_base, sizeof(p_base)));
        LNV_CHECK_OK(lnv_gpu_buffer_update(f.dev, ub, 256u, &p_blend, sizeof(p_blend)));
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);

        memset(&att, 0, sizeof(att));
        att.texture = rt;
        att.load = LNV_GPU_LOAD_CLEAR;
        att.clear[3] = 1.0f;
        rp.color = &att;
        rp.color_count = 1u;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);

        /* 1. Fullscreen solid blue quad (shared VS/PS b0). */
        lnv_gpu_cmd_set_pipeline(cmd, pipe_solid);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vb, 0u);
        lnv_gpu_cmd_set_index_buffer(cmd, ib, LNV_GPU_INDEX_U16, 0u);
        memset(binds, 0, sizeof(binds));
        binds[0].binding = 0u;
        binds[0].buffer = ub;
        binds[0].offset = 0u;
        binds[0].range = sizeof(p_base);
        bgd.entries = binds;
        bgd.entry_count = 1u;
        lnv_gpu_cmd_set_bind_group(cmd, 0u, &bgd);
        lnv_gpu_cmd_draw_indexed(cmd, 6u, 1u, 0u, 0, 0u);

        /* 2. Top-left 32x32 scissored 50% red blend over blue -> ~(128, 0, 128, 255). */
        lnv_gpu_cmd_set_pipeline(cmd, pipe_blend);
        lnv_gpu_cmd_set_scissor(cmd, 0u, 0u, 32u, 32u);
        binds[0].offset = 256u;
        lnv_gpu_cmd_set_bind_group(cmd, 0u, &bgd);
        lnv_gpu_cmd_draw_indexed(cmd, 6u, 1u, 0u, 0, 0u);

        /* 3. Bottom-right 32x32 viewport textured 2x2 quad (R, G / B, Y). */
        lnv_gpu_cmd_set_pipeline(cmd, pipe_tex);
        lnv_gpu_cmd_set_viewport(cmd, 32.0f, 32.0f, 32.0f, 32.0f, 0.0f, 1.0f);
        lnv_gpu_cmd_set_scissor(cmd, 32u, 32u, 32u, 32u);
        binds[0].offset = 0u;
        lnv_gpu_cmd_set_bind_group(cmd, 0u, &bgd);
        memset(binds, 0, sizeof(binds));
        binds[0].binding = 0u;
        binds[0].texture = tex;
        binds[1].binding = 1u;
        binds[1].sampler = smp;
        bgd.entries = binds;
        bgd.entry_count = 2u;
        lnv_gpu_cmd_set_bind_group(cmd, 1u, &bgd);
        lnv_gpu_cmd_draw_indexed(cmd, 6u, 1u, 0u, 0, 0u);

        lnv_gpu_cmd_end_render_pass(cmd);

        if (frame == 0u) {
            memset(&reg, 0, sizeof(reg));
            reg.width = 64u;
            reg.height = 64u;
            lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &reg, rb, 0u, 256u);
        }
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    }
    LNV_CHECK_EQ_U64(f.alloc.alloc_count, allocs_before);

    LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
    px = (uint8_t *)malloc(64u * 256u);
    LNV_REQUIRE(px != NULL);
    LNV_REQUIRE(lnv_gpu_buffer_read(f.dev, rb, 0u, px, 64u * 256u) == LNV_OK);
    /* Top-left (16, 16): blended purple ~(128, 0, 128, 255). */
    LNV_CHECK(d12_px_near_(px + 16u * 256u + 16u * 4u, 128u, 0u, 128u, 255u));
    /* Top-right (48, 16): solid blue (0, 0, 255, 255). */
    LNV_CHECK(d12_px_near_(px + 16u * 256u + 48u * 4u, 0u, 0u, 255u, 255u));
    /* Bottom-right texture quadrants: TL=(40,40) red, TR=(56,40) green, BL=(40,56) blue, BR=(56,56) yellow. */
    LNV_CHECK(d12_px_near_(px + 40u * 256u + 40u * 4u, 255u, 0u, 0u, 255u));
    LNV_CHECK(d12_px_near_(px + 40u * 256u + 56u * 4u, 0u, 255u, 0u, 255u));
    LNV_CHECK(d12_px_near_(px + 56u * 256u + 40u * 4u, 0u, 0u, 255u, 255u));
    LNV_CHECK(d12_px_near_(px + 56u * 256u + 56u * 4u, 255u, 255u, 0u, 255u));
    free(px);

    lnv_gpu_buffer_destroy(f.dev, rb);
    lnv_gpu_buffer_destroy(f.dev, ub);
    lnv_gpu_buffer_destroy(f.dev, ib);
    lnv_gpu_buffer_destroy(f.dev, vb);
    lnv_gpu_texture_destroy(f.dev, tex);
    lnv_gpu_texture_destroy(f.dev, rt);
    lnv_gpu_sampler_destroy(f.dev, smp);
    lnv_gpu_pipeline_destroy(f.dev, pipe_tex);
    lnv_gpu_pipeline_destroy(f.dev, pipe_blend);
    lnv_gpu_pipeline_destroy(f.dev, pipe_solid);
    lnv_gpu_shader_destroy(f.dev, ps_tex);
    lnv_gpu_shader_destroy(f.dev, ps_col);
    lnv_gpu_shader_destroy(f.dev, vs);
    d12_fx_destroy_(&f);
}

/* ==== Part 4 tests: recovery, ID3D12Device5::RemoveDevice, Embedded mode, Flip Model sRGB, NV12 ==== */

typedef HRESULT(WINAPI *D12TestPfnCreateDevice_)(IUnknown *, D3D_FEATURE_LEVEL, REFIID, void **);
typedef HRESULT(WINAPI *D12TestPfnGetDebug_)(REFIID, void **);

typedef struct D12Host_ {
    HMODULE dll;
    IDXGIFactory4 *factory;
    IDXGIAdapter1 *adapter;
    ID3D12Device *device;
    ID3D12CommandQueue *queue;
    ID3D12CommandAllocator *alloc;
    ID3D12GraphicsCommandList *list;
    ID3D12Fence *fence;
    HANDLE event;
    uint64_t fence_val;
    uint64_t ts_freq;
} D12Host_;

static void d12_host_destroy_(D12Host_ *h)
{
    if (h->fence != NULL && h->queue != NULL && h->event != NULL) {
        h->fence_val++;
        if (SUCCEEDED(ID3D12CommandQueue_Signal(h->queue, h->fence, h->fence_val))) {
            if (ID3D12Fence_GetCompletedValue(h->fence) < h->fence_val) {
                (void)ResetEvent(h->event);
                if (SUCCEEDED(ID3D12Fence_SetEventOnCompletion(h->fence, h->fence_val, h->event))) {
                    (void)WaitForSingleObject(h->event, 5000u);
                }
            }
        }
    }
    if (h->list != NULL) ID3D12GraphicsCommandList_Release(h->list);
    if (h->alloc != NULL) ID3D12CommandAllocator_Release(h->alloc);
    if (h->fence != NULL) ID3D12Fence_Release(h->fence);
    if (h->queue != NULL) ID3D12CommandQueue_Release(h->queue);
    if (h->device != NULL) ID3D12Device_Release(h->device);
    if (h->adapter != NULL) IDXGIAdapter1_Release(h->adapter);
    if (h->factory != NULL) IDXGIFactory4_Release(h->factory);
    if (h->event != NULL) (void)CloseHandle(h->event);
    if (h->dll != NULL) (void)FreeLibrary(h->dll);
    memset(h, 0, sizeof(*h));
}

static bool d12_host_init_(D12Host_ *h)
{
    D12TestPfnCreateDevice_ pfn_create;
    D12TestPfnGetDebug_ pfn_dbg;
    D3D12_COMMAND_QUEUE_DESC qd;
    UINT64 freq = 0u;
    HRESULT hr;

    memset(h, 0, sizeof(*h));
    h->dll = LoadLibraryExW(L"d3d12.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (h->dll == NULL) return false;
    pfn_create = (D12TestPfnCreateDevice_)(void *)GetProcAddress(h->dll, "D3D12CreateDevice");
    pfn_dbg = (D12TestPfnGetDebug_)(void *)GetProcAddress(h->dll, "D3D12GetDebugInterface");
    if (pfn_create == NULL) {
        d12_host_destroy_(h);
        return false;
    }
    if (pfn_dbg != NULL) {
        ID3D12Debug *dbg = NULL;
        if (SUCCEEDED(pfn_dbg(&IID_ID3D12Debug, (void **)&dbg)) && dbg != NULL) {
            ID3D12Debug_EnableDebugLayer(dbg);
            ID3D12Debug_Release(dbg);
        }
    }
    hr = CreateDXGIFactory2(0u, &IID_IDXGIFactory4, (void **)&h->factory);
    if (FAILED(hr) || h->factory == NULL) {
        d12_host_destroy_(h);
        return false;
    }
    hr = IDXGIFactory4_EnumWarpAdapter(h->factory, &IID_IDXGIAdapter1, (void **)&h->adapter);
    if (FAILED(hr) || h->adapter == NULL) {
        d12_host_destroy_(h);
        return false;
    }
    hr = pfn_create((IUnknown *)h->adapter, D3D_FEATURE_LEVEL_12_0, &IID_ID3D12Device, (void **)&h->device);
    if (FAILED(hr) || h->device == NULL) {
        d12_host_destroy_(h);
        return false;
    }
    memset(&qd, 0, sizeof(qd));
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    hr = ID3D12Device_CreateCommandQueue(h->device, &qd, &IID_ID3D12CommandQueue, (void **)&h->queue);
    if (FAILED(hr)) {
        d12_host_destroy_(h);
        return false;
    }
    if (SUCCEEDED(ID3D12CommandQueue_GetTimestampFrequency(h->queue, &freq))) h->ts_freq = (uint64_t)freq;
    hr = ID3D12Device_CreateCommandAllocator(h->device, D3D12_COMMAND_LIST_TYPE_DIRECT, &IID_ID3D12CommandAllocator,
                                             (void **)&h->alloc);
    if (FAILED(hr)) {
        d12_host_destroy_(h);
        return false;
    }
    hr = ID3D12Device_CreateCommandList(h->device, 0u, D3D12_COMMAND_LIST_TYPE_DIRECT, h->alloc, NULL,
                                        &IID_ID3D12GraphicsCommandList, (void **)&h->list);
    if (FAILED(hr)) {
        d12_host_destroy_(h);
        return false;
    }
    (void)ID3D12GraphicsCommandList_Close(h->list);
    hr = ID3D12Device_CreateFence(h->device, 0u, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&h->fence);
    if (FAILED(hr)) {
        d12_host_destroy_(h);
        return false;
    }
    h->event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (h->event == NULL) {
        d12_host_destroy_(h);
        return false;
    }
    return true;
}

static bool d12_host_submit_and_wait_(D12Host_ *h)
{
    ID3D12CommandList *lists[1];
    HRESULT hr = ID3D12GraphicsCommandList_Close(h->list);
    if (FAILED(hr)) return false;
    lists[0] = (ID3D12CommandList *)h->list;
    ID3D12CommandQueue_ExecuteCommandLists(h->queue, 1u, lists);
    h->fence_val++;
    hr = ID3D12CommandQueue_Signal(h->queue, h->fence, h->fence_val);
    if (FAILED(hr)) return false;
    if (ID3D12Fence_GetCompletedValue(h->fence) < h->fence_val) {
        (void)ResetEvent(h->event);
        hr = ID3D12Fence_SetEventOnCompletion(h->fence, h->fence_val, h->event);
        if (FAILED(hr)) return false;
        if (WaitForSingleObject(h->event, 5000u) != WAIT_OBJECT_0) return false;
    }
    return true;
}

static ID3D12Resource *d12_host_make_tex2d_(ID3D12Device *dev, DXGI_FORMAT fmt, UINT w, UINT h, UINT16 mips,
                                            D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES init_state)
{
    D3D12_HEAP_PROPERTIES hp;
    D3D12_RESOURCE_DESC rd;
    ID3D12Resource *res = NULL;
    memset(&hp, 0, sizeof(hp));
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    memset(&rd, 0, sizeof(rd));
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = w;
    rd.Height = h;
    rd.DepthOrArraySize = 1u;
    rd.MipLevels = mips;
    rd.Format = fmt;
    rd.SampleDesc.Count = 1u;
    rd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    rd.Flags = flags;
    if (FAILED(ID3D12Device_CreateCommittedResource(dev, &hp, D3D12_HEAP_FLAG_NONE, &rd, init_state, NULL,
                                                    &IID_ID3D12Resource, (void **)&res))) {
        return NULL;
    }
    return res;
}

static ID3D12Resource *d12_host_make_buf_(ID3D12Device *dev, D3D12_HEAP_TYPE heap_type, UINT64 size,
                                          D3D12_RESOURCE_STATES init_state)
{
    D3D12_HEAP_PROPERTIES hp;
    D3D12_RESOURCE_DESC rd;
    ID3D12Resource *res = NULL;
    memset(&hp, 0, sizeof(hp));
    hp.Type = heap_type;
    memset(&rd, 0, sizeof(rd));
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = size;
    rd.Height = 1u;
    rd.DepthOrArraySize = 1u;
    rd.MipLevels = 1u;
    rd.Format = DXGI_FORMAT_UNKNOWN;
    rd.SampleDesc.Count = 1u;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(ID3D12Device_CreateCommittedResource(dev, &hp, D3D12_HEAP_FLAG_NONE, &rd, init_state, NULL,
                                                    &IID_ID3D12Resource, (void **)&res))) {
        return NULL;
    }
    return res;
}

static ULONG d12_com_refcount_(IUnknown *u)
{
    (void)IUnknown_AddRef(u);
    return IUnknown_Release(u);
}

static void test_d3d12_recover_and_device_removed(void)
{
    D12Fx_ f;
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvGpuTexture rt = {0};
    LnvGpuBuffer rb = {0};
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuColorAttachment att;
    LnvGpuRenderPassDesc rp = lnv_gpu_render_pass_desc_default();
    LnvGpuTextureRegion reg;
    uint8_t px[256];
    ID3D12Device *raw_dev = NULL;
    ID3D12Device5 *dev5 = NULL;

    LNV_REQUIRE(d12_fx_init_(&f));
    LNV_CHECK(lnv_gpu_d3d12_device(f.dev) != NULL);
    LNV_CHECK(lnv_gpu_d3d12_command_queue(f.dev) != NULL);

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = 4u;
    td.height = 4u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, NULL, &rt) == LNV_OK);

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = 4u * 256u;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, NULL, &rb) == LNV_OK);

    /* 1. Simulated device loss -> recover. */
    LNV_CHECK_EQ_U64(lnv_gpu_device_generation(f.dev), 0u);
    LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
    LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_ERR_DEVICE_LOST);
    LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
    LNV_CHECK_EQ_U64(lnv_gpu_device_generation(f.dev), 1u);

    /* Render after simulated recovery must succeed. */
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
    memset(&att, 0, sizeof(att));
    att.texture = rt;
    att.load = LNV_GPU_LOAD_CLEAR;
    att.clear[0] = 0.0f; att.clear[1] = 1.0f; att.clear[2] = 0.0f; att.clear[3] = 1.0f;
    rp.color = &att;
    rp.color_count = 1u;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_end_render_pass(cmd);
    memset(&reg, 0, sizeof(reg));
    reg.width = 4u;
    reg.height = 4u;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &reg, rb, 0u, 256u);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
    LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, rb, 0u, px, 16u));
    LNV_CHECK(d12_px_near_(px, 0u, 255u, 0u, 255u));

    /* 2. Real ID3D12Device5::RemoveDevice regression (ADR-0019 §7.3, Windows 10 Build 20348+). */
    raw_dev = lnv_gpu_d3d12_device(f.dev);
    LNV_REQUIRE(raw_dev != NULL);
    if (SUCCEEDED(ID3D12Device_QueryInterface(raw_dev, &IID_ID3D12Device5, (void **)&dev5)) && dev5 != NULL) {
        LnvResult sr, er;
        ID3D12Device5_RemoveDevice(dev5);
        ID3D12Device5_Release(dev5);
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
        att.clear[0] = 1.0f; att.clear[1] = 0.0f;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);
        sr = lnv_gpu_submit(f.dev, cmd);
        er = lnv_gpu_end_frame(f.dev);
        LNV_CHECK(sr == LNV_ERR_DEVICE_LOST || er == LNV_ERR_DEVICE_LOST);
        LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
        LNV_CHECK_EQ_U64(lnv_gpu_device_generation(f.dev), 2u);

        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
        att.clear[0] = 0.0f; att.clear[1] = 0.0f; att.clear[2] = 1.0f;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &reg, rb, 0u, 256u);
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
        LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, rb, 0u, px, 16u));
        LNV_CHECK(d12_px_near_(px, 0u, 0u, 255u, 255u));
    } else {
        printf("  SKIP real RemoveDevice sub-check: ID3D12Device5 unavailable on this OS build\n");
    }

    lnv_gpu_buffer_destroy(f.dev, rb);
    lnv_gpu_texture_destroy(f.dev, rt);
    d12_fx_destroy_(&f);
}

static void test_d3d12_embed_d3d12(void)
{
    D12Host_ host1, host2;
    D12CountingAlloc_ cnt;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvGpuD3D12Import imp;
    LnvGpuCaps caps;
    LnvGpuSwapchainDesc scd;
    LnvGpuSwapchain *sc = NULL;
    ID3D12Resource *host_rt1 = NULL, *host_rb1 = NULL;
    ID3D12Resource *host_rt2 = NULL, *host_rb2 = NULL;
    LnvGpuD3D12TextureImport timp;
    LnvGpuTexture imp_tex = {0};
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuColorAttachment att;
    LnvGpuRenderPassDesc rp = lnv_gpu_render_pass_desc_default();
    LnvGpuFrameInfo finfo;
    ULONG base_refs1, refs_after_lost;

    LNV_REQUIRE(d12_host_init_(&host1));
    d12_cnt_init_(&cnt);
    cd.allocator = &cnt.iface;
    cd.flags = LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    /* Validation error checks on LnvGpuD3D12Import. */
    memset(&imp, 0, sizeof(imp));
    imp.size = 4u;
    imp.device = host1.device;
    LNV_CHECK_EQ_INT(lnv_gpu_device_import_d3d12(ctx, &imp, NULL, &dev), LNV_ERR_INVALID_ARGUMENT);
    imp.size = (uint32_t)sizeof(imp);
    imp.flags = 1u;
    LNV_CHECK_EQ_INT(lnv_gpu_device_import_d3d12(ctx, &imp, NULL, &dev), LNV_ERR_INVALID_ARGUMENT);
    imp.flags = 0u;
    imp.node_mask = 3u; /* multi-bit invalid */
    LNV_CHECK_EQ_INT(lnv_gpu_device_import_d3d12(ctx, &imp, NULL, &dev), LNV_ERR_INVALID_ARGUMENT);
    imp.node_mask = 1u << 30; /* out-of-range node */
    LNV_CHECK_EQ_INT(lnv_gpu_device_import_d3d12(ctx, &imp, NULL, &dev), LNV_ERR_UNSUPPORTED);

    /* Record baseline host device refcount before import. */
    base_refs1 = d12_com_refcount_((IUnknown *)host1.device);

    /* Valid import with optional host timestamp_frequency (Rev-OQ-1). */
    imp.node_mask = 0u;
    imp.timestamp_frequency = host1.ts_freq;
    LNV_REQUIRE(lnv_gpu_device_import_d3d12(ctx, &imp, NULL, &dev) == LNV_OK);
    LNV_CHECK(lnv_gpu_d3d12_device(dev) == host1.device);
    LNV_CHECK(lnv_gpu_d3d12_command_queue(dev) == NULL); /* host owns the queue */
    caps = lnv_gpu_caps_init();
    LNV_CHECK_OK(lnv_gpu_device_caps(dev, &caps));
    LNV_CHECK(caps.backend == LNV_GPU_BACKEND_D3D12);
    LNV_CHECK(caps.timestamp_queries == (host1.ts_freq != 0u));

    /* Swapchains are host-owned in Embedded mode. */
    memset(&scd, 0, sizeof(scd));
    scd.size = (uint32_t)sizeof(scd);
    scd.surface.kind = LNV_NATIVE_SURFACE_WIN32;
    scd.width = 64u;
    scd.height = 64u;
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_create(dev, &scd, &sc), LNV_ERR_UNSUPPORTED);

    /* Import a host render-target texture (initial=COMMON, final=COPY_SOURCE). */
    host_rt1 = d12_host_make_tex2d_(host1.device, DXGI_FORMAT_R8G8B8A8_UNORM, 16u, 16u, 1u,
                                    D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_COMMON);
    host_rb1 = d12_host_make_buf_(host1.device, D3D12_HEAP_TYPE_READBACK, 16u * 256u, D3D12_RESOURCE_STATE_COPY_DEST);
    LNV_REQUIRE(host_rt1 != NULL && host_rb1 != NULL);

    memset(&timp, 0, sizeof(timp));
    timp.size = (uint32_t)sizeof(timp);
    timp.resource = host_rt1;
    timp.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    timp.width = 16u;
    timp.height = 16u;
    timp.mip_levels = 1u;
    timp.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    timp.initial_state = (uint32_t)D3D12_RESOURCE_STATE_COMMON;
    timp.final_state = (uint32_t)D3D12_RESOURCE_STATE_COPY_SOURCE;
    timp.debug_name = "host.rt1";
    LNV_REQUIRE(lnv_gpu_texture_import_d3d12(dev, &timp, &imp_tex) == LNV_OK);

    /* Calling submit without set_command_list must return LNV_ERR_PRECONDITION. */
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, &finfo) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    memset(&att, 0, sizeof(att));
    att.texture = imp_tex;
    att.load = LNV_GPU_LOAD_CLEAR;
    att.clear[0] = 1.0f; att.clear[1] = 0.25f; att.clear[2] = 0.0f; att.clear[3] = 1.0f;
    rp.color = &att;
    rp.color_count = 1u;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(dev, cmd), LNV_ERR_PRECONDITION);

    /* Now host opens its command list, hands it to Lunivect, copies RT (which Lunivect left in COPY_SOURCE!),
     * submits, waits, and reports completion. */
    LNV_REQUIRE(SUCCEEDED(ID3D12CommandAllocator_Reset(host1.alloc)));
    LNV_REQUIRE(SUCCEEDED(ID3D12GraphicsCommandList_Reset(host1.list, host1.alloc, NULL)));
    LNV_CHECK_OK(lnv_gpu_d3d12_set_command_list(dev, host1.list));
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(dev));

    {
        D3D12_TEXTURE_COPY_LOCATION dst_loc, src_loc;
        D3D12_RESOURCE_BARRIER bar;
        D3D12_RANGE rr = {0, 256}, wr = {0, 0};
        void *mapped = NULL;
        memset(&dst_loc, 0, sizeof(dst_loc));
        dst_loc.pResource = host_rb1;
        dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst_loc.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        dst_loc.PlacedFootprint.Footprint.Width = 16u;
        dst_loc.PlacedFootprint.Footprint.Height = 16u;
        dst_loc.PlacedFootprint.Footprint.Depth = 1u;
        dst_loc.PlacedFootprint.Footprint.RowPitch = 256u;
        memset(&src_loc, 0, sizeof(src_loc));
        src_loc.pResource = host_rt1;
        src_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        /* If Lunivect did NOT transition host_rt1 to final_state (COPY_SOURCE), Debug Layer errors here. */
        ID3D12GraphicsCommandList_CopyTextureRegion(host1.list, &dst_loc, 0u, 0u, 0u, &src_loc, NULL);
        memset(&bar, 0, sizeof(bar));
        bar.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bar.Transition.pResource = host_rt1;
        bar.Transition.Subresource = 0u;
        bar.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
        bar.Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
        ID3D12GraphicsCommandList_ResourceBarrier(host1.list, 1u, &bar);
        LNV_REQUIRE(d12_host_submit_and_wait_(&host1));
        lnv_gpu_frame_completed(dev, finfo.frame);
        LNV_REQUIRE(SUCCEEDED(ID3D12Resource_Map(host_rb1, 0u, &rr, &mapped)) && mapped != NULL);
        LNV_CHECK(d12_px_near_((const uint8_t *)mapped, 255u, 64u, 0u, 255u));
        ID3D12Resource_Unmap(host_rb1, 0u, &wr);
    }

    /* Destroy imported texture, report device_lost, and verify COM refcount conservation on host1.device! */
    lnv_gpu_texture_destroy(dev, imp_tex);
    imp_tex.id = 0u;
    ID3D12Resource_Release(host_rt1); host_rt1 = NULL;
    ID3D12Resource_Release(host_rb1); host_rb1 = NULL;

    lnv_gpu_device_lost(dev);
    LNV_CHECK(lnv_gpu_d3d12_device(dev) == NULL);
    refs_after_lost = d12_com_refcount_((IUnknown *)host1.device);
    LNV_CHECK_EQ_U64((uint64_t)refs_after_lost, (uint64_t)base_refs1);
    d12_host_destroy_(&host1);

    /* Restore onto a brand-new host2 device and render again! */
    LNV_REQUIRE(d12_host_init_(&host2));
    imp.device = host2.device;
    imp.timestamp_frequency = 0u; /* disable timing on restore */
    LNV_REQUIRE(lnv_gpu_device_restore_d3d12(dev, &imp) == LNV_OK);
    LNV_CHECK(lnv_gpu_d3d12_device(dev) == host2.device);
    LNV_CHECK_EQ_U64(lnv_gpu_device_generation(dev), 1u);
    caps = lnv_gpu_caps_init();
    LNV_CHECK_OK(lnv_gpu_device_caps(dev, &caps));
    LNV_CHECK(!caps.timestamp_queries);

    host_rt2 = d12_host_make_tex2d_(host2.device, DXGI_FORMAT_R8G8B8A8_UNORM, 16u, 16u, 1u,
                                    D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_COMMON);
    host_rb2 = d12_host_make_buf_(host2.device, D3D12_HEAP_TYPE_READBACK, 16u * 256u, D3D12_RESOURCE_STATE_COPY_DEST);
    LNV_REQUIRE(host_rt2 != NULL && host_rb2 != NULL);
    timp.resource = host_rt2;
    LNV_REQUIRE(lnv_gpu_texture_import_d3d12(dev, &timp, &imp_tex) == LNV_OK);

    LNV_REQUIRE(SUCCEEDED(ID3D12CommandAllocator_Reset(host2.alloc)));
    LNV_REQUIRE(SUCCEEDED(ID3D12GraphicsCommandList_Reset(host2.list, host2.alloc, NULL)));
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, &finfo) == LNV_OK);
    LNV_CHECK_OK(lnv_gpu_d3d12_set_command_list(dev, host2.list));
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    att.texture = imp_tex;
    att.clear[0] = 0.0f; att.clear[1] = 0.5f; att.clear[2] = 1.0f; att.clear[3] = 1.0f;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(dev));

    {
        D3D12_TEXTURE_COPY_LOCATION dst_loc, src_loc;
        D3D12_RANGE rr = {0, 256}, wr = {0, 0};
        void *mapped = NULL;
        memset(&dst_loc, 0, sizeof(dst_loc));
        dst_loc.pResource = host_rb2;
        dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst_loc.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        dst_loc.PlacedFootprint.Footprint.Width = 16u;
        dst_loc.PlacedFootprint.Footprint.Height = 16u;
        dst_loc.PlacedFootprint.Footprint.Depth = 1u;
        dst_loc.PlacedFootprint.Footprint.RowPitch = 256u;
        memset(&src_loc, 0, sizeof(src_loc));
        src_loc.pResource = host_rt2;
        src_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        ID3D12GraphicsCommandList_CopyTextureRegion(host2.list, &dst_loc, 0u, 0u, 0u, &src_loc, NULL);
        LNV_REQUIRE(d12_host_submit_and_wait_(&host2));
        lnv_gpu_frame_completed(dev, finfo.frame);
        LNV_REQUIRE(SUCCEEDED(ID3D12Resource_Map(host_rb2, 0u, &rr, &mapped)) && mapped != NULL);
        LNV_CHECK(d12_px_near_((const uint8_t *)mapped, 0u, 128u, 255u, 255u));
        ID3D12Resource_Unmap(host_rb2, 0u, &wr);
    }

    lnv_gpu_texture_destroy(dev, imp_tex);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_U64(cnt.live_bytes, 0u);
    ID3D12Resource_Release(host_rt2);
    ID3D12Resource_Release(host_rb2);
    d12_host_destroy_(&host2);
}

static void test_d3d12_texture_import_srgb_and_validation(void)
{
    D12Fx_ f;
    D12Host_ other_host;
    ID3D12Device *raw_dev = NULL;
    ID3D12Resource *bgra_res = NULL, *no_rt_res = NULL, *other_res = NULL;
    LnvGpuD3D12TextureImport timp;
    LnvGpuTexture srgb_tex = {0}, bad = {0};
    LnvGpuBufferDesc bd;
    LnvGpuBuffer rb = {0};
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuColorAttachment att;
    LnvGpuRenderPassDesc rp = lnv_gpu_render_pass_desc_default();
    LnvGpuTextureRegion reg;
    uint8_t px[256];

    LNV_REQUIRE(d12_fx_init_(&f));
    LNV_REQUIRE(d12_host_init_(&other_host));
    raw_dev = lnv_gpu_d3d12_device(f.dev);
    LNV_REQUIRE(raw_dev != NULL);

    /* Flip Model backbuffer style: BGRA8_UNORM resource imported as BGRA8_UNORM_SRGB view (ADR-0019 §6.1 Rev 2). */
    bgra_res = d12_host_make_tex2d_(raw_dev, DXGI_FORMAT_B8G8R8A8_UNORM, 8u, 8u, 1u,
                                    D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_COMMON);
    no_rt_res = d12_host_make_tex2d_(raw_dev, DXGI_FORMAT_R8G8B8A8_UNORM, 8u, 8u, 1u,
                                     D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
    other_res = d12_host_make_tex2d_(other_host.device, DXGI_FORMAT_R8G8B8A8_UNORM, 8u, 8u, 1u,
                                     D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_COMMON);
    LNV_REQUIRE(bgra_res != NULL && no_rt_res != NULL && other_res != NULL);

    /* Cross-device check: D3D12CreateDevice is a per-adapter singleton, so only a distinct adapter yields a
     * distinct ID3D12Device*. Check when other_host.device != raw_dev (e.g. hardware vs WARP). */
    memset(&timp, 0, sizeof(timp));
    timp.size = (uint32_t)sizeof(timp);
    timp.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    timp.width = 8u;
    timp.height = 8u;
    timp.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
    if (other_host.device != raw_dev) {
        timp.resource = other_res;
        LNV_CHECK_EQ_INT(lnv_gpu_texture_import_d3d12(f.dev, &timp, &bad), LNV_ERR_INVALID_ARGUMENT);
    }

    timp.resource = no_rt_res;
    LNV_CHECK_EQ_INT(lnv_gpu_texture_import_d3d12(f.dev, &timp, &bad), LNV_ERR_UNSUPPORTED);

    timp.resource = bgra_res;
    timp.width = 16u;
    LNV_CHECK_EQ_INT(lnv_gpu_texture_import_d3d12(f.dev, &timp, &bad), LNV_ERR_INVALID_ARGUMENT);

    timp.width = 8u;
    timp.format = LNV_GPU_FORMAT_RGBA8_UNORM; /* BGRA resource vs RGBA view */
    LNV_CHECK_EQ_INT(lnv_gpu_texture_import_d3d12(f.dev, &timp, &bad), LNV_ERR_UNSUPPORTED);

    /* Valid Flip Model sRGB view on BGRA8_UNORM resource: clear linear 0.25 -> ~137 sRGB in B/G/R. */
    timp.format = LNV_GPU_FORMAT_BGRA8_UNORM_SRGB;
    timp.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    timp.initial_state = (uint32_t)D3D12_RESOURCE_STATE_COMMON;
    timp.final_state = (uint32_t)D3D12_RESOURCE_STATE_COMMON;
    LNV_REQUIRE(lnv_gpu_texture_import_d3d12(f.dev, &timp, &srgb_tex) == LNV_OK);

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = 8u * 256u;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, NULL, &rb) == LNV_OK);

    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
    memset(&att, 0, sizeof(att));
    att.texture = srgb_tex;
    att.load = LNV_GPU_LOAD_CLEAR;
    att.clear[0] = 0.25f; att.clear[1] = 0.0f; att.clear[2] = 0.0f; att.clear[3] = 1.0f;
    rp.color = &att;
    rp.color_count = 1u;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_end_render_pass(cmd);
    memset(&reg, 0, sizeof(reg));
    reg.width = 8u;
    reg.height = 8u;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, srgb_tex, &reg, rb, 0u, 256u);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
    LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, rb, 0u, px, 16u));
    /* BGRA byte order: B=0, G=0, R=sRGB(0.25)~=137, A=255. */
    LNV_CHECK(d12_px_near_(px, 0u, 0u, 137u, 255u));

    lnv_gpu_buffer_destroy(f.dev, rb);
    lnv_gpu_texture_destroy(f.dev, srgb_tex);
    ID3D12Resource_Release(bgra_res);
    ID3D12Resource_Release(no_rt_res);
    ID3D12Resource_Release(other_res);
    d12_host_destroy_(&other_host);
    d12_fx_destroy_(&f);
}

static void test_d3d12_nv12_plane_import(void)
{
    D12Host_ host;
    D12CountingAlloc_ cnt;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvGpuD3D12Import imp;
    ID3D12Resource *nv12 = NULL, *up = NULL, *rgba = NULL;
    LnvGpuD3D12TexturePlaneImport pimp;
    LnvGpuTexture tex_y = {0}, tex_uv = {0}, bad = {0}, rt = {0};
    LnvGpuShaderDesc vsd, psd;
    LnvGpuShader vs = {0}, ps = {0};
    LnvGpuPipeline pipe = {0};
    LnvGpuSampler smp = {0};
    LnvGpuBuffer vb = {0}, ub = {0}, rb = {0};
    LnvGpuVertexBufferLayout vbl = {sizeof(D12Vtx_), LNV_GPU_STEP_VERTEX};
    LnvGpuVertexAttribute attrs[2] = {
        {0u, LNV_GPU_VERTEX_FLOAT2, 0u, 0u},
        {1u, LNV_GPU_VERTEX_FLOAT2, 8u, 0u},
    };
    static const D12Vtx_ k_tri[6] = {
        {-1.0f, -1.0f, 0.0f, 1.0f}, { 1.0f, -1.0f, 1.0f, 1.0f}, { 1.0f,  1.0f, 1.0f, 0.0f},
        {-1.0f, -1.0f, 0.0f, 1.0f}, { 1.0f,  1.0f, 1.0f, 0.0f}, {-1.0f,  1.0f, 0.0f, 0.0f},
    };
    D12Params_ prm;
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvGpuSamplerDesc sd;
    LnvGpuPipelineDesc pd;
    LnvGpuColorTarget ct;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuColorAttachment att;
    LnvGpuRenderPassDesc rp = lnv_gpu_render_pass_desc_default();
    LnvGpuBindGroupEntry bg0[1], bg1[2];
    LnvGpuBindGroupDesc bgd;
    LnvGpuTextureRegion reg;
    LnvGpuFrameInfo finfo;
    uint8_t px[256];

    LNV_REQUIRE(d12_host_init_(&host));
    d12_cnt_init_(&cnt);
    cd.allocator = &cnt.iface;
    cd.flags = LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    memset(&imp, 0, sizeof(imp));
    imp.size = (uint32_t)sizeof(imp);
    imp.device = host.device;
    LNV_REQUIRE(lnv_gpu_device_import_d3d12(ctx, &imp, NULL, &dev) == LNV_OK);

    /* Create a 4x4 NV12 texture and upload Y=200 (plane 0) and UV=(64, 192) (plane 1). */
    nv12 = d12_host_make_tex2d_(host.device, DXGI_FORMAT_NV12, 4u, 4u, 1u, D3D12_RESOURCE_FLAG_NONE,
                                D3D12_RESOURCE_STATE_COPY_DEST);
    rgba = d12_host_make_tex2d_(host.device, DXGI_FORMAT_R8G8B8A8_UNORM, 4u, 4u, 1u, D3D12_RESOURCE_FLAG_NONE,
                                D3D12_RESOURCE_STATE_COMMON);
    up = d12_host_make_buf_(host.device, D3D12_HEAP_TYPE_UPLOAD, 4096u, D3D12_RESOURCE_STATE_GENERIC_READ);
    LNV_REQUIRE(nv12 != NULL && rgba != NULL && up != NULL);
    {
        D3D12_RANGE rr = {0, 0};
        uint8_t *m = NULL;
        D3D12_TEXTURE_COPY_LOCATION dst_loc, src_loc;
        D3D12_RESOURCE_BARRIER bars[2];
        uint32_t y, x;
        LNV_REQUIRE(SUCCEEDED(ID3D12Resource_Map(up, 0u, &rr, (void **)&m)) && m != NULL);
        memset(m, 0, 4096u);
        for (y = 0u; y < 4u; ++y) memset(m + y * 256u, 200, 4u);
        for (y = 0u; y < 2u; ++y) {
            for (x = 0u; x < 2u; ++x) {
                m[1024u + y * 256u + x * 2u + 0u] = 64u;
                m[1024u + y * 256u + x * 2u + 1u] = 192u;
            }
        }
        ID3D12Resource_Unmap(up, 0u, NULL);

        LNV_REQUIRE(SUCCEEDED(ID3D12CommandAllocator_Reset(host.alloc)));
        LNV_REQUIRE(SUCCEEDED(ID3D12GraphicsCommandList_Reset(host.list, host.alloc, NULL)));
        /* Copy plane 0 (Y: subresource 0) and plane 1 (UV: subresource 1). */
        memset(&dst_loc, 0, sizeof(dst_loc));
        dst_loc.pResource = nv12;
        dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dst_loc.SubresourceIndex = 0u;
        memset(&src_loc, 0, sizeof(src_loc));
        src_loc.pResource = up;
        src_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src_loc.PlacedFootprint.Offset = 0u;
        src_loc.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R8_UNORM;
        src_loc.PlacedFootprint.Footprint.Width = 4u;
        src_loc.PlacedFootprint.Footprint.Height = 4u;
        src_loc.PlacedFootprint.Footprint.Depth = 1u;
        src_loc.PlacedFootprint.Footprint.RowPitch = 256u;
        ID3D12GraphicsCommandList_CopyTextureRegion(host.list, &dst_loc, 0u, 0u, 0u, &src_loc, NULL);

        dst_loc.SubresourceIndex = 1u;
        src_loc.PlacedFootprint.Offset = 1024u;
        src_loc.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R8G8_UNORM;
        src_loc.PlacedFootprint.Footprint.Width = 2u;
        src_loc.PlacedFootprint.Footprint.Height = 2u;
        ID3D12GraphicsCommandList_CopyTextureRegion(host.list, &dst_loc, 0u, 0u, 0u, &src_loc, NULL);

        /* Put plane 0 in PIXEL_SHADER_RESOURCE and plane 1 in COMMON to prove single-plane transitions! */
        memset(bars, 0, sizeof(bars));
        bars[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bars[0].Transition.pResource = nv12;
        bars[0].Transition.Subresource = 0u;
        bars[0].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        bars[0].Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        bars[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bars[1].Transition.pResource = nv12;
        bars[1].Transition.Subresource = 1u;
        bars[1].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        bars[1].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
        ID3D12GraphicsCommandList_ResourceBarrier(host.list, 2u, bars);
        LNV_REQUIRE(d12_host_submit_and_wait_(&host));
    }

    /* Validation checks: non-NV12/P010 format, mismatched view_format, bad plane_index. */
    memset(&pimp, 0, sizeof(pimp));
    pimp.size = (uint32_t)sizeof(pimp);
    pimp.resource = rgba;
    pimp.view_format = LNV_GPU_FORMAT_R8_UNORM;
    pimp.plane_index = 0u;
    LNV_CHECK_EQ_INT(lnv_gpu_texture_import_d3d12_plane(dev, &pimp, &bad), LNV_ERR_UNSUPPORTED);

    pimp.resource = nv12;
    pimp.view_format = LNV_GPU_FORMAT_RG8_UNORM; /* wrong for plane 0 */
    LNV_CHECK_EQ_INT(lnv_gpu_texture_import_d3d12_plane(dev, &pimp, &bad), LNV_ERR_INVALID_ARGUMENT);

    pimp.plane_index = 2u;
    LNV_CHECK_EQ_INT(lnv_gpu_texture_import_d3d12_plane(dev, &pimp, &bad), LNV_ERR_INVALID_ARGUMENT);

    /* Import plane 0 (Y) and plane 1 (UV) with distinct initial/final states. */
    pimp.plane_index = 0u;
    pimp.view_format = LNV_GPU_FORMAT_R8_UNORM;
    pimp.initial_state = (uint32_t)D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    pimp.final_state = (uint32_t)D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    LNV_REQUIRE(lnv_gpu_texture_import_d3d12_plane(dev, &pimp, &tex_y) == LNV_OK);

    pimp.plane_index = 1u;
    pimp.view_format = LNV_GPU_FORMAT_RG8_UNORM;
    pimp.initial_state = (uint32_t)D3D12_RESOURCE_STATE_COMMON;
    pimp.final_state = (uint32_t)D3D12_RESOURCE_STATE_COMMON;
    LNV_REQUIRE(lnv_gpu_texture_import_d3d12_plane(dev, &pimp, &tex_uv) == LNV_OK);

    /* Sample plane 0 (Y) into left half and plane 1 (UV) into right half of a 16x16 RT. */
    LNV_REQUIRE(lnv_shader_basic_vs_main(LNV_GPU_SHADER_DXIL, &vsd));
    LNV_REQUIRE(lnv_shader_basic_ps_tex(LNV_GPU_SHADER_DXIL, &psd));
    LNV_REQUIRE(lnv_gpu_shader_create(dev, &vsd, &vs) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_shader_create(dev, &psd, &ps) == LNV_OK);

    memset(&ct, 0, sizeof(ct));
    ct.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = vs;
    pd.fragment_shader = ps;
    pd.vertex_buffers = &vbl;
    pd.vertex_buffer_count = 1u;
    pd.attributes = attrs;
    pd.attribute_count = 2u;
    pd.color_targets = &ct;
    pd.color_target_count = 1u;
    LNV_REQUIRE(lnv_gpu_pipeline_create(dev, &pd, &pipe) == LNV_OK);

    memset(&sd, 0, sizeof(sd));
    sd.size = (uint32_t)sizeof(sd);
    sd.min_filter = LNV_GPU_FILTER_NEAREST;
    sd.mag_filter = LNV_GPU_FILTER_NEAREST;
    sd.mip_filter = LNV_GPU_FILTER_NEAREST;
    sd.address_u = LNV_GPU_ADDRESS_CLAMP_TO_EDGE;
    sd.address_v = LNV_GPU_ADDRESS_CLAMP_TO_EDGE;
    sd.address_w = LNV_GPU_ADDRESS_CLAMP_TO_EDGE;
    LNV_REQUIRE(lnv_gpu_sampler_create(dev, &sd, &smp) == LNV_OK);

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = 16u;
    td.height = 16u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &rt) == LNV_OK);

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = sizeof(k_tri);
    bd.usage = LNV_GPU_BUFFER_VERTEX;
    bd.memory = LNV_GPU_MEMORY_GPU;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, k_tri, &vb) == LNV_OK);

    memset(&prm, 0, sizeof(prm));
    prm.color[0] = 1.0f; prm.color[1] = 1.0f; prm.color[2] = 1.0f; prm.color[3] = 1.0f;
    bd.byte_size = sizeof(prm);
    bd.usage = LNV_GPU_BUFFER_UNIFORM;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, &prm, &ub) == LNV_OK);

    bd.byte_size = 16u * 256u;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb) == LNV_OK);

    LNV_REQUIRE(SUCCEEDED(ID3D12CommandAllocator_Reset(host.alloc)));
    LNV_REQUIRE(SUCCEEDED(ID3D12GraphicsCommandList_Reset(host.list, host.alloc, NULL)));
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, &finfo) == LNV_OK);
    LNV_CHECK_OK(lnv_gpu_d3d12_set_command_list(dev, host.list));
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    memset(&att, 0, sizeof(att));
    att.texture = rt;
    att.load = LNV_GPU_LOAD_CLEAR;
    att.clear[3] = 1.0f;
    rp.color = &att;
    rp.color_count = 1u;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_set_pipeline(cmd, pipe);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vb, 0u);
    memset(bg0, 0, sizeof(bg0));
    bg0[0].binding = 0u; bg0[0].buffer = ub; bg0[0].range = sizeof(prm);
    bgd.entries = bg0; bgd.entry_count = 1u;
    lnv_gpu_cmd_set_bind_group(cmd, 0u, &bgd);

    /* Left half [0..8): sample Y plane (R8_UNORM -> (200, 0, 0, 255)). */
    lnv_gpu_cmd_set_scissor(cmd, 0u, 0u, 8u, 16u);
    memset(bg1, 0, sizeof(bg1));
    bg1[0].binding = 0u; bg1[0].texture = tex_y;
    bg1[1].binding = 1u; bg1[1].sampler = smp;
    bgd.entries = bg1; bgd.entry_count = 2u;
    lnv_gpu_cmd_set_bind_group(cmd, 1u, &bgd);
    lnv_gpu_cmd_draw(cmd, 6u, 1u, 0u, 0u);

    /* Right half [8..16): sample UV plane (RG8_UNORM -> (64, 192, 0, 255)). */
    lnv_gpu_cmd_set_scissor(cmd, 8u, 0u, 8u, 16u);
    bg1[0].texture = tex_uv;
    lnv_gpu_cmd_set_bind_group(cmd, 1u, &bgd);
    lnv_gpu_cmd_draw(cmd, 6u, 1u, 0u, 0u);

    lnv_gpu_cmd_end_render_pass(cmd);
    memset(&reg, 0, sizeof(reg));
    reg.width = 16u;
    reg.height = 16u;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &reg, rb, 0u, 256u);
    LNV_CHECK_OK(lnv_gpu_submit(dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(dev));
    LNV_REQUIRE(d12_host_submit_and_wait_(&host));
    lnv_gpu_frame_completed(dev, finfo.frame);

    LNV_CHECK_OK(lnv_gpu_buffer_read(dev, rb, 0u, px, 64u));
    LNV_CHECK(d12_px_near_(px + 4u * 4u, 200u, 0u, 0u, 255u));
    LNV_CHECK(d12_px_near_(px + 12u * 4u, 64u, 192u, 0u, 255u));

    lnv_gpu_buffer_destroy(dev, rb);
    lnv_gpu_buffer_destroy(dev, ub);
    lnv_gpu_buffer_destroy(dev, vb);
    lnv_gpu_texture_destroy(dev, rt);
    lnv_gpu_texture_destroy(dev, tex_uv);
    lnv_gpu_texture_destroy(dev, tex_y);
    lnv_gpu_sampler_destroy(dev, smp);
    lnv_gpu_pipeline_destroy(dev, pipe);
    lnv_gpu_shader_destroy(dev, ps);
    lnv_gpu_shader_destroy(dev, vs);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_U64(cnt.live_bytes, 0u);
    ID3D12Resource_Release(up);
    ID3D12Resource_Release(rgba);
    ID3D12Resource_Release(nv12);
    d12_host_destroy_(&host);
}

static void test_d3d12_batch3_fixes(void)
{
    static const GUID k_debug_name_w = {
        0x4cca5fd8u, 0x921fu, 0x42c8u, {0x85u, 0x66u, 0x70u, 0xcau, 0xf2u, 0xa9u, 0xb7u, 0x41u}
    };
    D12Fx_ f;
    uint32_t i;

    LNV_REQUIRE(d12_fx_init_(&f));

    /* 30#2: 1 resident sampler + 4500 unique create/destroy cycles must rehash cleanly and never hang. */
    {
        LnvGpuSamplerDesc sd;
        LnvGpuSampler resident = {0}, tmp = {0}, last = {0};
        memset(&sd, 0, sizeof(sd));
        sd.size = (uint32_t)sizeof(sd);
        sd.min_filter = sd.mag_filter = sd.mip_filter = LNV_GPU_FILTER_LINEAR;
        sd.address_u = sd.address_v = sd.address_w = LNV_GPU_ADDRESS_CLAMP_TO_EDGE;
        sd.min_lod = 0.0f;
        sd.max_lod = 10000.0f;
        LNV_REQUIRE(lnv_gpu_sampler_create(f.dev, &sd, &resident) == LNV_OK);
        for (i = 1u; i <= 4500u; ++i) {
            sd.min_lod = (float)i * 0.125f;
            LNV_REQUIRE(lnv_gpu_sampler_create(f.dev, &sd, &tmp) == LNV_OK);
            lnv_gpu_sampler_destroy(f.dev, tmp);
        }
        sd.min_lod = 5000.0f;
        LNV_REQUIRE(lnv_gpu_sampler_create(f.dev, &sd, &last) == LNV_OK);
        lnv_gpu_sampler_destroy(f.dev, last);
        lnv_gpu_sampler_destroy(f.dev, resident);
        d12_flush_deferred_(f.dev);
    }

    /* 30#3: Placed 2D_ARRAY color RT with DONT_CARE per layer + D32_FLOAT depth_read_only first pass. */
    {
        LnvGpuTextureDesc td;
        LnvGpuTexture arr = {0}, dep = {0};
        LnvGpuFrameInfo fi;
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment att;
        LnvGpuDepthStencilAttachment da;
        LnvGpuRenderPassDesc rp;
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY;
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.width = 16u; td.height = 16u; td.mip_levels = 1u; td.array_layers = 2u; td.sample_count = 1u;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED;
        LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, NULL, &arr) == LNV_OK);

        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
        td.format = LNV_GPU_FORMAT_D32_FLOAT;
        td.width = 16u; td.height = 16u; td.mip_levels = 1u; td.array_layers = 1u; td.sample_count = 1u;
        td.usage = LNV_GPU_TEXTURE_DEPTH_STENCIL | LNV_GPU_TEXTURE_SAMPLED;
        LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, NULL, &dep) == LNV_OK);

        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, &fi) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
        /* Layer 0 DONT_CARE */
        rp = lnv_gpu_render_pass_desc_default();
        memset(&att, 0, sizeof(att));
        att.texture = arr; att.array_layer = 0u; att.load = LNV_GPU_LOAD_DONT_CARE;
        rp.color = &att; rp.color_count = 1u;
        memset(&da, 0, sizeof(da));
        da.texture = dep; da.depth_load = LNV_GPU_LOAD_LOAD; da.depth_read_only = true;
        rp.depth_stencil = &da;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);
        /* Layer 1 DONT_CARE (must still have its own init flag cleared cleanly) */
        att.array_layer = 1u;
        rp.depth_stencil = NULL;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        lnv_gpu_texture_destroy(f.dev, dep);
        lnv_gpu_texture_destroy(f.dev, arr);
        d12_flush_deferred_(f.dev);
    }

    /* 30#4: Same-buffer non-overlapping copy (0..256 -> 512..768) must succeed and preserve bytes. */
    {
        uint8_t src_data[1024], got[256];
        LnvGpuBufferDesc bd;
        LnvGpuBuffer gbuf = {0}, rb = {0};
        LnvGpuFrameInfo fi;
        LnvGpuCommandBuffer *cmd = NULL;
        for (i = 0u; i < 1024u; ++i) src_data[i] = (uint8_t)((i < 256u) ? (i ^ 0x5Au) : 0xCCu);
        memset(&bd, 0, sizeof(bd));
        bd.size = (uint32_t)sizeof(bd);
        bd.byte_size = 1024u;
        bd.usage = LNV_GPU_BUFFER_COPY_SRC | LNV_GPU_BUFFER_COPY_DST;
        bd.memory = LNV_GPU_MEMORY_GPU;
        LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, src_data, &gbuf) == LNV_OK);
        bd.byte_size = 256u;
        bd.usage = LNV_GPU_BUFFER_COPY_DST;
        bd.memory = LNV_GPU_MEMORY_READBACK;
        LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, NULL, &rb) == LNV_OK);

        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, &fi) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
        lnv_gpu_cmd_copy_buffer(cmd, gbuf, 0u, gbuf, 512u, 256u);
        lnv_gpu_cmd_copy_buffer(cmd, gbuf, 512u, rb, 0u, 256u);
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
        LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, rb, 0u, got, 256u));
        for (i = 0u; i < 256u; ++i) {
            LNV_CHECK(got[i] == (uint8_t)(i ^ 0x5Au));
        }
        lnv_gpu_buffer_destroy(f.dev, rb);
        lnv_gpu_buffer_destroy(f.dev, gbuf);
        d12_flush_deferred_(f.dev);
    }

    /* 30#10 & 30#12: invalid depth/sRGB-UAV imports rejected; imported resource debug name preserved. */
    {
        ID3D12Device *raw_dev = lnv_gpu_d3d12_device(f.dev);
        ID3D12Resource *d32_res = NULL, *uav_res = NULL, *named_res = NULL;
        LnvGpuD3D12TextureImport timp;
        LnvGpuTexture bad = {0}, ok_imp = {0};
        wchar_t wname[64];
        UINT wsize = (UINT)sizeof(wname);
        LNV_REQUIRE(raw_dev != NULL);

        d32_res = d12_host_make_tex2d_(raw_dev, DXGI_FORMAT_D32_FLOAT, 8u, 8u, 1u,
                                       D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, D3D12_RESOURCE_STATE_COMMON);
        uav_res = d12_host_make_tex2d_(raw_dev, DXGI_FORMAT_R8G8B8A8_UNORM, 8u, 8u, 1u,
                                       D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
        named_res = d12_host_make_tex2d_(raw_dev, DXGI_FORMAT_R8G8B8A8_UNORM, 8u, 8u, 1u,
                                         D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_COMMON);
        LNV_REQUIRE(d32_res != NULL && uav_res != NULL && named_res != NULL);

        /* Non-typeless D32_FLOAT + SAMPLED must be rejected. */
        memset(&timp, 0, sizeof(timp));
        timp.size = (uint32_t)sizeof(timp);
        timp.resource = d32_res;
        timp.format = LNV_GPU_FORMAT_D32_FLOAT;
        timp.width = 8u; timp.height = 8u;
        timp.usage = LNV_GPU_TEXTURE_DEPTH_STENCIL | LNV_GPU_TEXTURE_SAMPLED;
        LNV_CHECK_EQ_INT(lnv_gpu_texture_import_d3d12(f.dev, &timp, &bad), LNV_ERR_UNSUPPORTED);

        /* sRGB + STORAGE (UAV) must be rejected. */
        timp.resource = uav_res;
        timp.format = LNV_GPU_FORMAT_RGBA8_UNORM_SRGB;
        timp.usage = LNV_GPU_TEXTURE_STORAGE;
        LNV_CHECK_EQ_INT(lnv_gpu_texture_import_d3d12(f.dev, &timp, &bad), LNV_ERR_UNSUPPORTED);

        /* Host SetName must not be overwritten by imported debug_name (30#12). */
        LNV_REQUIRE(SUCCEEDED(ID3D12Resource_SetName(named_res, L"HostOwnedTex")));
        timp.resource = named_res;
        timp.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        timp.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
        timp.debug_name = "LnvOverwriteAttempt";
        LNV_REQUIRE(lnv_gpu_texture_import_d3d12(f.dev, &timp, &ok_imp) == LNV_OK);
        memset(wname, 0, sizeof(wname));
        LNV_REQUIRE(SUCCEEDED(ID3D12Resource_GetPrivateData(named_res, &k_debug_name_w, &wsize, wname)));
        LNV_CHECK(wcscmp(wname, L"HostOwnedTex") == 0);
        lnv_gpu_texture_destroy(f.dev, ok_imp);
        d12_flush_deferred_(f.dev);

        ID3D12Resource_Release(named_res);
        ID3D12Resource_Release(uav_res);
        ID3D12Resource_Release(d32_res);
    }

    /* 30#1: same-frame two submits where submit 1 overflows the 16,384-slot main CBV/SRV/UAV ring heap. */
    {
        static const D12Vtx_ k_quad[6] = {
            {-1.0f, -1.0f, 0.0f, 1.0f}, { 1.0f, -1.0f, 1.0f, 1.0f}, { 1.0f,  1.0f, 1.0f, 0.0f},
            {-1.0f, -1.0f, 0.0f, 1.0f}, { 1.0f,  1.0f, 1.0f, 0.0f}, {-1.0f,  1.0f, 0.0f, 0.0f},
        };
        LnvGpuShaderDesc vsd, psd;
        LnvGpuShader vs = {0}, ps = {0};
        LnvGpuVertexBufferLayout vbl = {sizeof(D12Vtx_), LNV_GPU_STEP_VERTEX};
        LnvGpuVertexAttribute attrs[2] = {
            {0u, LNV_GPU_VERTEX_FLOAT2, 0u, 0u},
            {1u, LNV_GPU_VERTEX_FLOAT2, 8u, 0u},
        };
        LnvGpuColorTarget ct;
        LnvGpuPipelineDesc pd;
        LnvGpuPipeline pipe = {0};
        LnvGpuBufferDesc bd;
        LnvGpuBuffer vb = {0}, ub_red = {0}, ub_grn = {0}, rb1 = {0}, rb2 = {0};
        LnvGpuTextureDesc td;
        LnvGpuTexture rt1 = {0}, rt2 = {0};
        LnvGpuBindGroupEntry e0;
        LnvGpuBindGroupDesc bgd;
        LnvGpuFrameInfo fi;
        LnvGpuCommandBuffer *cmd1 = NULL, *cmd2 = NULL;
        LnvGpuColorAttachment att;
        LnvGpuRenderPassDesc rp;
        LnvGpuTextureRegion reg;
        D12Params_ red, grn;
        uint8_t p1[4], p2[4];

        memset(&red, 0, sizeof(red));
        red.color[0] = 1.0f; red.color[3] = 1.0f;
        memset(&grn, 0, sizeof(grn));
        grn.color[1] = 1.0f; grn.color[3] = 1.0f;

        LNV_REQUIRE(lnv_shader_basic_vs_main(LNV_GPU_SHADER_DXIL, &vsd));
        LNV_REQUIRE(lnv_shader_basic_ps_color(LNV_GPU_SHADER_DXIL, &psd));
        LNV_REQUIRE(lnv_gpu_shader_create(f.dev, &vsd, &vs) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_shader_create(f.dev, &psd, &ps) == LNV_OK);

        memset(&ct, 0, sizeof(ct));
        ct.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        memset(&pd, 0, sizeof(pd));
        pd.size = (uint32_t)sizeof(pd);
        pd.vertex_shader = vs; pd.fragment_shader = ps;
        pd.vertex_buffers = &vbl; pd.vertex_buffer_count = 1u;
        pd.attributes = attrs; pd.attribute_count = 2u;
        pd.color_targets = &ct; pd.color_target_count = 1u;
        LNV_REQUIRE(lnv_gpu_pipeline_create(f.dev, &pd, &pipe) == LNV_OK);

        memset(&bd, 0, sizeof(bd));
        bd.size = (uint32_t)sizeof(bd); bd.byte_size = sizeof(k_quad);
        bd.usage = LNV_GPU_BUFFER_VERTEX; bd.memory = LNV_GPU_MEMORY_GPU;
        LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, k_quad, &vb) == LNV_OK);
        bd.byte_size = sizeof(red); bd.usage = LNV_GPU_BUFFER_UNIFORM;
        LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, &red, &ub_red) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, &grn, &ub_grn) == LNV_OK);
        bd.byte_size = 256u; bd.usage = LNV_GPU_BUFFER_COPY_DST; bd.memory = LNV_GPU_MEMORY_READBACK;
        LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, NULL, &rb1) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, NULL, &rb2) == LNV_OK);

        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td); td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM; td.width = 4u; td.height = 4u;
        td.mip_levels = 1u; td.array_layers = 1u; td.sample_count = 1u;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
        LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, NULL, &rt1) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, NULL, &rt2) == LNV_OK);

        memset(&e0, 0, sizeof(e0)); e0.binding = 0u; e0.range = sizeof(red);
        bgd.entries = &e0; bgd.entry_count = 1u;
        memset(&reg, 0, sizeof(reg)); reg.width = 1u; reg.height = 1u;

        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, &fi) == LNV_OK);
        /* Submit 1: force > 16,384 CBV allocations via repeated bind-group updates (uses red). */
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd1) == LNV_OK);
        rp = lnv_gpu_render_pass_desc_default();
        memset(&att, 0, sizeof(att)); att.texture = rt1; att.load = LNV_GPU_LOAD_CLEAR; att.clear[3] = 1.0f;
        rp.color = &att; rp.color_count = 1u;
        lnv_gpu_cmd_begin_render_pass(cmd1, &rp);
        lnv_gpu_cmd_set_pipeline(cmd1, pipe);
        lnv_gpu_cmd_set_vertex_buffer(cmd1, 0u, vb, 0u);
        lnv_gpu_cmd_set_scissor(cmd1, 0u, 0u, 1u, 1u);
        e0.buffer = ub_red;
        for (i = 0u; i < 16400u; ++i) {
            lnv_gpu_cmd_set_bind_group(cmd1, 0u, &bgd);
            lnv_gpu_cmd_draw(cmd1, 6u, 1u, 0u, 0u);
        }
        lnv_gpu_cmd_end_render_pass(cmd1);
        lnv_gpu_cmd_copy_texture_to_buffer(cmd1, rt1, &reg, rb1, 0u, 256u);
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd1));

        /* Submit 2 (same frame): draws green; must NOT overwrite Submit 1's in-flight red descriptors. */
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd2) == LNV_OK);
        att.texture = rt2;
        lnv_gpu_cmd_begin_render_pass(cmd2, &rp);
        lnv_gpu_cmd_set_pipeline(cmd2, pipe);
        lnv_gpu_cmd_set_vertex_buffer(cmd2, 0u, vb, 0u);
        e0.buffer = ub_grn;
        lnv_gpu_cmd_set_bind_group(cmd2, 0u, &bgd);
        lnv_gpu_cmd_draw(cmd2, 6u, 1u, 0u, 0u);
        lnv_gpu_cmd_end_render_pass(cmd2);
        lnv_gpu_cmd_copy_texture_to_buffer(cmd2, rt2, &reg, rb2, 0u, 256u);
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd2));

        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
        LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, rb1, 0u, p1, 4u));
        LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, rb2, 0u, p2, 4u));
        LNV_CHECK(d12_px_near_(p1, 255u, 0u, 0u, 255u));
        LNV_CHECK(d12_px_near_(p2, 0u, 255u, 0u, 255u));

        lnv_gpu_texture_destroy(f.dev, rt2);
        lnv_gpu_texture_destroy(f.dev, rt1);
        lnv_gpu_buffer_destroy(f.dev, rb2);
        lnv_gpu_buffer_destroy(f.dev, rb1);
        lnv_gpu_buffer_destroy(f.dev, ub_grn);
        lnv_gpu_buffer_destroy(f.dev, ub_red);
        lnv_gpu_buffer_destroy(f.dev, vb);
        lnv_gpu_pipeline_destroy(f.dev, pipe);
        lnv_gpu_shader_destroy(f.dev, ps);
        lnv_gpu_shader_destroy(f.dev, vs);
        d12_flush_deferred_(f.dev);
    }

    d12_fx_destroy_(&f);

    /* 30#13: node_mask > 1u single-bit -> LNV_ERR_UNSUPPORTED, multi-bit -> LNV_ERR_INVALID_ARGUMENT. */
    {
        D12Host_ host;
        LnvContext *ctx = NULL;
        LnvGpuD3D12Import imp;
        LnvGpuDevice *dev = NULL;
        LnvContextDesc cd = lnv_context_desc_default();
        LNV_REQUIRE(d12_host_init_(&host));
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        memset(&imp, 0, sizeof(imp));
        imp.size = (uint32_t)sizeof(imp);
        imp.device = host.device;
        imp.node_mask = 2u;
        LNV_CHECK_EQ_INT(lnv_gpu_device_import_d3d12(ctx, &imp, NULL, &dev), LNV_ERR_UNSUPPORTED);
        imp.node_mask = 3u;
        LNV_CHECK_EQ_INT(lnv_gpu_device_import_d3d12(ctx, &imp, NULL, &dev), LNV_ERR_INVALID_ARGUMENT);

        /* 30#11: embedded timing skips unresolved frame instead of reporting stale earlier frame timestamps. */
        imp.node_mask = 0u;
        imp.timestamp_frequency = host.ts_freq;
        LNV_REQUIRE(lnv_gpu_device_import_d3d12(ctx, &imp, NULL, &dev) == LNV_OK);
        if (host.ts_freq != 0u) {
            LnvGpuFrameInfo fi;
            LnvGpuFrameTiming ft;
            for (i = 0u; i < 4u; ++i) {
                LNV_REQUIRE(SUCCEEDED(ID3D12CommandAllocator_Reset(host.alloc)));
                LNV_REQUIRE(SUCCEEDED(ID3D12GraphicsCommandList_Reset(host.list, host.alloc, NULL)));
                LNV_REQUIRE(lnv_gpu_begin_frame(dev, &fi) == LNV_OK);
                if (i < 3u) {
                    LNV_CHECK_OK(lnv_gpu_d3d12_set_command_list(dev, host.list));
                }
                LNV_CHECK_OK(lnv_gpu_end_frame(dev));
                if (i < 3u) LNV_REQUIRE(d12_host_submit_and_wait_(&host));
                lnv_gpu_frame_completed(dev, fi.frame);
                memset(&ft, 0, sizeof(ft));
                if (i == 3u) {
                    LNV_CHECK_EQ_INT(lnv_gpu_frame_timing(dev, fi.frame, &ft, NULL, 0u), LNV_ERR_NOT_FOUND);
                }
            }
        }
        lnv_gpu_device_destroy(dev);
        lnv_context_destroy(ctx);
        d12_host_destroy_(&host);
    }
}

#include "../../src/core/win32_overlay_bridge.h"
#include "../../src/gpu/common/dcomp_win32.h"

static void test_d3d12_transparent_swapchain(void)
{
    D12Fx_ f;
    LnvGpuCaps caps;
    WNDCLASSW wc;
    HWND opaque_hwnd = NULL;
    HWND ov_hwnd = NULL;
    LnvGpuSwapchainDesc sd;
    LnvGpuSwapchain *sc = NULL, *sc2 = NULL;
    LnvWin32OverlayState_ prop;
    volatile float zero_v = 0.0f;
    float nan_v = zero_v / zero_v;
    int i;
    static const uint32_t k_sizes[12][2] = {
        {128u, 96u}, {140u, 100u}, {160u, 112u}, {192u, 144u},
        {220u, 150u}, {180u, 130u}, {150u, 105u}, {120u, 80u},
        {96u, 72u}, {132u, 99u}, {200u, 150u}, {128u, 96u},
    };

    LNV_REQUIRE(d12_fx_init_(&f));
    caps = lnv_gpu_caps_init();
    LNV_CHECK_OK(lnv_gpu_device_caps(f.dev, &caps));
    if ((caps.features & LNV_GPU_FEAT_TRANSPARENT_SWAPCHAIN) == 0u) {
        const char *req = getenv("LNV_TEST_REQUIRE_OVERLAY");
        if (req != NULL && strcmp(req, "1") == 0) {
            lnv_test_failf(__FILE__, __LINE__, "LNV_TEST_REQUIRE_OVERLAY=1 but DirectComposition unavailable on D3D12");
        } else {
            printf("  skip (T5-OPUS-A): DirectComposition unavailable on this Windows environment\n");
        }
        d12_fx_destroy_(&f);
        return;
    }

    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = d12_test_wndproc_;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"LunivectOverlayD3D12Test";
    (void)RegisterClassW(&wc);

    opaque_hwnd = CreateWindowExW(0, wc.lpszClassName, L"opaque", WS_POPUP,
                                  0, 0, 128, 96, NULL, NULL, wc.hInstance, NULL);
    LNV_REQUIRE(opaque_hwnd != NULL);
    sd = lnv_gpu_swapchain_desc_default();
    sd.surface.kind = LNV_NATIVE_SURFACE_WIN32;
    sd.surface.window = opaque_hwnd;
    sd.width = 128u;
    sd.height = 96u;
    sd.debug_name = "d3d12.transp.bad";

    sd.alpha_mode = 99u;
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_create(f.dev, &sd, &sc), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(sc == NULL);

    /* Missing WS_EX_NOREDIRECTIONBITMAP must return LNV_ERR_PRECONDITION (RFC-0030 §2). */
    sd.alpha_mode = LNV_GPU_ALPHA_PREMULTIPLIED;
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_create(f.dev, &sd, &sc), LNV_ERR_PRECONDITION);
    LNV_CHECK(sc == NULL);

    ov_hwnd = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                              wc.lpszClassName, L"overlay", WS_POPUP,
                              0, 0, 128, 96, NULL, NULL, wc.hInstance, NULL);
    LNV_REQUIRE(ov_hwnd != NULL);
    memset(&prop, 0, sizeof(prop));
    prop.magic = LNV_WIN32_OVERLAY_MAGIC_;
    prop.version = LNV_WIN32_OVERLAY_VERSION_;
    prop.struct_size = (uint32_t)sizeof(prop);
    prop.opacity = 0.45f;
    prop.applied_opacity = 1.0f;
    InitializeSRWLock(&prop.lock);
    LNV_REQUIRE(SetPropW(ov_hwnd, LNV_WIN32_OVERLAY_PROP_NAME_, (HANDLE)&prop));

    sd.surface.window = ov_hwnd;
    sd.debug_name = "d3d12.transp.ok";
    LNV_REQUIRE(lnv_gpu_swapchain_create(f.dev, &sd, &sc) == LNV_OK);
    AcquireSRWLockExclusive(&prop.lock);
    LNV_REQUIRE(sc != NULL && prop.on_opacity != NULL && prop.gpu_ctx != NULL);
    LNV_CHECK_EQ_U64((uint64_t)prop.applied_alpha_mode, (uint64_t)DXGI_ALPHA_MODE_PREMULTIPLIED);
    LNV_CHECK_EQ_U64((uint64_t)lnv_dcomp_alpha_mode_for_test_((const LnvDCompState_ *)prop.gpu_ctx),
                     (uint64_t)DXGI_ALPHA_MODE_PREMULTIPLIED);
    LNV_CHECK(fabsf(lnv_dcomp_opacity_for_test_((const LnvDCompState_ *)prop.gpu_ctx) - 0.45f) < 1e-5f);
    LNV_CHECK(fabsf(prop.applied_opacity - 0.45f) < 1e-5f);
    ReleaseSRWLockExclusive(&prop.lock);

    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_create(f.dev, &sd, &sc2), LNV_ERR_BUSY);
    LNV_CHECK(sc2 == NULL);

    AcquireSRWLockExclusive(&prop.lock);
    LNV_CHECK(prop.on_opacity(prop.gpu_ctx, nan_v) != 0);
    LNV_CHECK(fabsf(lnv_dcomp_opacity_for_test_((const LnvDCompState_ *)prop.gpu_ctx) - 0.45f) < 1e-5f);
    LNV_CHECK(prop.on_opacity(prop.gpu_ctx, -0.1f) != 0);
    LNV_CHECK(fabsf(lnv_dcomp_opacity_for_test_((const LnvDCompState_ *)prop.gpu_ctx) - 0.45f) < 1e-5f);
    LNV_CHECK(prop.on_opacity(prop.gpu_ctx, 0.75f) == 0);
    LNV_CHECK(fabsf(lnv_dcomp_opacity_for_test_((const LnvDCompState_ *)prop.gpu_ctx) - 0.75f) < 1e-5f);
    LNV_CHECK(prop.on_opacity(prop.gpu_ctx, 1.0f) == 0);
    LNV_CHECK(fabsf(lnv_dcomp_opacity_for_test_((const LnvDCompState_ *)prop.gpu_ctx) - 1.0f) < 1e-5f);
    ReleaseSRWLockExclusive(&prop.lock);
    LNV_CHECK((GetWindowLongPtrW(ov_hwnd, GWL_EXSTYLE) & WS_EX_LAYERED) == 0);

    for (i = 0; i < 12; ++i) {
        LnvGpuTexture back = {0};
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment att;
        LnvGpuRenderPassDesc rp;
        LNV_CHECK_OK(lnv_gpu_swapchain_resize(sc, k_sizes[i][0], k_sizes[i][1]));
        LNV_CHECK_OK(lnv_gpu_swapchain_wait(sc, 2000000000));
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_CHECK_OK(lnv_gpu_swapchain_acquire(sc, &back));
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
        memset(&att, 0, sizeof(att));
        att.texture = back;
        att.load = LNV_GPU_LOAD_CLEAR;
        att.store = LNV_GPU_STORE_STORE;
        if ((i & 1) == 0) {
            att.clear[0] = 0.0f; att.clear[1] = 0.0f; att.clear[2] = 0.0f; att.clear[3] = 0.0f;
        } else {
            att.clear[0] = 0.1f; att.clear[1] = 0.4f; att.clear[2] = 0.3f; att.clear[3] = 0.5f;
        }
        memset(&rp, 0, sizeof(rp));
        rp.size = (uint32_t)sizeof(rp);
        rp.color = &att;
        rp.color_count = 1u;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        LNV_CHECK_OK(lnv_gpu_swapchain_present(sc));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    }

    lnv_gpu_swapchain_destroy(sc);
    LNV_CHECK(prop.on_opacity == NULL);
    LNV_CHECK(prop.gpu_ctx == NULL);
    (void)RemovePropW(ov_hwnd, LNV_WIN32_OVERLAY_PROP_NAME_);
    DestroyWindow(ov_hwnd);
    DestroyWindow(opaque_hwnd);
    d12_fx_destroy_(&f);
    printf("  executed (T5-OPUS-A): gpu.d3d12.transparent_swapchain (DComp PREMULTIPLIED + opacity + 12x resize)\n");
}

static void test_d3d12_destroy_swapchain_in_frame(void)
{
    D12Fx_ f;
    WNDCLASSW wc;
    HWND hwnd;
    LnvGpuSwapchainDesc sd = lnv_gpu_swapchain_desc_default();
    LnvGpuSwapchain *sc = NULL;
    LnvGpuTexture back = {0};
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuColorAttachment att;
    LnvGpuRenderPassDesc rp;
    uint32_t i;

    if (!d12_fx_init_(&f)) return;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"lnv_d12_r85_sc_destroy";
    (void)RegisterClassW(&wc);
    hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName, L"d12_r85",
                           WS_POPUP, -20000, -20000, 128, 96, NULL, NULL, wc.hInstance, NULL);
    LNV_REQUIRE(hwnd != NULL);

    sd.surface.kind = LNV_NATIVE_SURFACE_WIN32;
    sd.surface.window = hwnd;
    sd.width = 4096u;
    sd.height = 4096u;
    sd.present_mode = LNV_GPU_PRESENT_FIFO;
    sd.debug_name = "r85-destroy-in-frame";
    LNV_REQUIRE(lnv_gpu_swapchain_create(f.dev, &sd, &sc) == LNV_OK && sc != NULL);

    /* gpu.h only forbids destroying between acquire and present; destroying AFTER present
     * and BEFORE end_frame must wait for the current frame's queue work to finish. */
    LNV_CHECK_OK(lnv_gpu_swapchain_wait(sc, 2000000000));
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_swapchain_acquire(sc, &back) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
    memset(&att, 0, sizeof(att));
    att.texture = back;
    att.load = LNV_GPU_LOAD_CLEAR;
    att.store = LNV_GPU_STORE_STORE;
    att.clear[1] = 0.5f;
    att.clear[3] = 1.0f;
    memset(&rp, 0, sizeof(rp));
    rp.size = (uint32_t)sizeof(rp);
    rp.color = &att;
    rp.color_count = 1u;
    for (i = 0u; i < 60u; ++i) {
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);
    }
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_swapchain_present(sc));
    lnv_gpu_swapchain_destroy(sc);
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_CHECK(!lnv_gpu_device_is_lost(f.dev));

    DestroyWindow(hwnd);
    d12_fx_destroy_(&f);
}

/* KI-303: after some allocation there is no more memory. Textures and buffers are then made or refused, and later they can be made again. */
static void test_d3d12_out_of_memory(void)
{
    int i, refused = 0;
    for (i = 0; i < 60; ++i) {
        LnvGpuTextureDesc td = lnv_gpu_texture_desc_default();
        LnvGpuBufferDesc bd;
        LnvGpuTexture t[3];
        LnvGpuBuffer b;
        LnvResult r[4];
        bool all = true;
        int k;
        D12Fx_ f;
        if (!d12_fx_init_ex_(&f, 2u, 0u)) return;
        memset(t, 0, sizeof(t));
        memset(&b, 0, sizeof(b));
        td.format = LNV_GPU_FORMAT_R8_UNORM;
        td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST;
        memset(&bd, 0, sizeof(bd));
        bd.size = (uint32_t)sizeof(bd);
        bd.byte_size = 300000u;
        bd.usage = LNV_GPU_BUFFER_VERTEX | LNV_GPU_BUFFER_COPY_DST;
        f.alloc.left = i;
        f.alloc.failing = true;
        for (k = 0; k < 3; ++k) {
            td.width = td.height = 64u << (2 * k);
            r[k] = lnv_gpu_texture_create(f.dev, &td, NULL, &t[k]);
        }
        r[3] = lnv_gpu_buffer_create(f.dev, &bd, NULL, &b);
        f.alloc.failing = false;
        for (k = 0; k < 4; ++k) {
            LNV_CHECK(r[k] == LNV_OK || r[k] == LNV_ERR_OUT_OF_MEMORY);
            all = all && r[k] == LNV_OK;
        }
        refused += !all;
        for (k = 0; k < 3; ++k) {
            td.width = td.height = 64u << (2 * k);
            if (r[k] != LNV_OK) LNV_CHECK_OK(lnv_gpu_texture_create(f.dev, &td, NULL, &t[k]));
            lnv_gpu_texture_destroy(f.dev, t[k]);
        }
        if (r[3] != LNV_OK) LNV_CHECK_OK(lnv_gpu_buffer_create(f.dev, &bd, NULL, &b));
        lnv_gpu_buffer_destroy(f.dev, b);
        lnv_gpu_device_destroy(f.dev);
        lnv_context_destroy(f.ctx);
        LNV_CHECK_EQ_U64(f.alloc.live_bytes, 0u);
        if (all) break;
    }
    LNV_CHECK(refused > 3 && i < 60);
}

/* Audit H3: (1) non-overlapping same-subresource LNV_GPU_CMD_COPY_TEXTURE must preserve pixels
 * without invalid D3D12 resource state transitions; (2) copying a 2-plane D24_UNORM_S8_UINT texture
 * must copy the stencil plane (plane 1) as well as depth (plane 0). */
static void test_d3d12_copy_texture_self_and_stencil(void)
{
    D12Fx_ f;
    if (!d12_fx_init_(&f)) return;

    /* Part 1: non-overlapping same-subresource copy (left 2x2 -> right 2x2 of a 4x2 RGBA8 texture). */
    {
        uint8_t init_px[4 * 2 * 4];
        uint8_t got[512];
        LnvGpuTextureDesc td;
        LnvGpuTextureData init_data;
        LnvGpuTexture tex = {0};
        LnvGpuBufferDesc bd;
        LnvGpuBuffer rb = {0};
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuTextureRegion sr, dr, rr;
        uint32_t x, y;

        for (y = 0u; y < 2u; ++y) {
            for (x = 0u; x < 4u; ++x) {
                uint8_t *p = &init_px[(y * 4u + x) * 4u];
                if (x < 2u) {
                    p[0] = (uint8_t)(40u + x * 50u);
                    p[1] = (uint8_t)(80u + y * 60u);
                    p[2] = 200u;
                    p[3] = 255u;
                } else {
                    p[0] = 0u; p[1] = 0u; p[2] = 0u; p[3] = 255u;
                }
            }
        }
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.width = 4u; td.height = 2u; td.mip_levels = 1u; td.array_layers = 1u; td.sample_count = 1u;
        td.usage = LNV_GPU_TEXTURE_COPY_SRC | LNV_GPU_TEXTURE_COPY_DST;
        memset(&init_data, 0, sizeof(init_data));
        init_data.data = init_px;
        init_data.row_pitch = 4u * 4u;
        LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, &init_data, &tex) == LNV_OK);

        memset(&bd, 0, sizeof(bd));
        bd.size = (uint32_t)sizeof(bd);
        bd.byte_size = 512u;
        bd.usage = LNV_GPU_BUFFER_COPY_DST;
        bd.memory = LNV_GPU_MEMORY_READBACK;
        LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, NULL, &rb) == LNV_OK);

        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
        memset(&sr, 0, sizeof(sr)); sr.x = 0u; sr.y = 0u; sr.width = 2u; sr.height = 2u;
        memset(&dr, 0, sizeof(dr)); dr.x = 2u; dr.y = 0u; dr.width = 2u; dr.height = 2u;
        lnv_gpu_cmd_copy_texture(cmd, tex, &sr, tex, &dr);
        memset(&rr, 0, sizeof(rr)); rr.width = 4u; rr.height = 2u;
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, tex, &rr, rb, 0u, 256u);
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));

        memset(got, 0, sizeof(got));
        LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, rb, 0u, got, 512u));
        /* Right half (x=2,3) must match left half (x=0,1). */
        LNV_CHECK(got[8] == 40u && got[9] == 80u && got[10] == 200u && got[11] == 255u);
        LNV_CHECK(got[12] == 90u && got[13] == 80u && got[14] == 200u && got[15] == 255u);
        LNV_CHECK(got[256 + 8] == 40u && got[256 + 9] == 140u && got[256 + 10] == 200u && got[256 + 11] == 255u);
        LNV_CHECK(got[256 + 12] == 90u && got[256 + 13] == 140u && got[256 + 14] == 200u && got[256 + 15] == 255u);

        lnv_gpu_buffer_destroy(f.dev, rb);
        lnv_gpu_texture_destroy(f.dev, tex);
        d12_flush_deferred_(f.dev);
    }

    /* Part 2: 2-plane D24_UNORM_S8_UINT copy must copy stencil (plane 1) in addition to depth (plane 0). */
    {
        static const D12Vtx_ k_quad[6] = {
            {-1.0f, -1.0f, 0.0f, 1.0f}, { 1.0f, -1.0f, 1.0f, 1.0f}, { 1.0f,  1.0f, 1.0f, 0.0f},
            {-1.0f, -1.0f, 0.0f, 1.0f}, { 1.0f,  1.0f, 1.0f, 0.0f}, {-1.0f,  1.0f, 0.0f, 0.0f},
        };
        LnvGpuShaderDesc vsd, psd;
        LnvGpuShader vs = {0}, ps = {0};
        LnvGpuVertexBufferLayout vbl = {sizeof(D12Vtx_), LNV_GPU_STEP_VERTEX};
        LnvGpuVertexAttribute attrs[2] = {
            {0u, LNV_GPU_VERTEX_FLOAT2, 0u, 0u},
            {1u, LNV_GPU_VERTEX_FLOAT2, 8u, 0u},
        };
        LnvGpuColorTarget ct;
        LnvGpuDepthStencilState dss;
        LnvGpuPipelineDesc pd;
        LnvGpuPipeline pipe = {0};
        LnvGpuBufferDesc bd;
        LnvGpuBuffer vb = {0}, ub_grn = {0}, rb = {0};
        LnvGpuTextureDesc td;
        LnvGpuTexture rt = {0}, ds_src = {0}, ds_dst = {0};
        LnvGpuBindGroupEntry e0;
        LnvGpuBindGroupDesc bgd;
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment att;
        LnvGpuDepthStencilAttachment da;
        LnvGpuRenderPassDesc rp;
        LnvGpuTextureRegion reg;
        D12Params_ grn;
        uint8_t px[4];

        memset(&grn, 0, sizeof(grn));
        grn.color[1] = 1.0f; grn.color[3] = 1.0f;
        LNV_REQUIRE(lnv_shader_basic_vs_main(LNV_GPU_SHADER_DXIL, &vsd));
        LNV_REQUIRE(lnv_shader_basic_ps_color(LNV_GPU_SHADER_DXIL, &psd));
        LNV_REQUIRE(lnv_gpu_shader_create(f.dev, &vsd, &vs) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_shader_create(f.dev, &psd, &ps) == LNV_OK);

        memset(&ct, 0, sizeof(ct));
        ct.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        memset(&dss, 0, sizeof(dss));
        dss.format = LNV_GPU_FORMAT_D24_UNORM_S8_UINT;
        dss.stencil_test = true;
        dss.stencil_read_mask = 0xFFu;
        dss.stencil_write_mask = 0x00u;
        dss.stencil_front.compare = LNV_GPU_COMPARE_EQUAL;
        dss.stencil_back.compare = LNV_GPU_COMPARE_EQUAL;
        memset(&pd, 0, sizeof(pd));
        pd.size = (uint32_t)sizeof(pd);
        pd.vertex_shader = vs; pd.fragment_shader = ps;
        pd.vertex_buffers = &vbl; pd.vertex_buffer_count = 1u;
        pd.attributes = attrs; pd.attribute_count = 2u;
        pd.color_targets = &ct; pd.color_target_count = 1u;
        pd.depth_stencil = &dss;
        LNV_REQUIRE(lnv_gpu_pipeline_create(f.dev, &pd, &pipe) == LNV_OK);

        memset(&bd, 0, sizeof(bd));
        bd.size = (uint32_t)sizeof(bd); bd.byte_size = sizeof(k_quad);
        bd.usage = LNV_GPU_BUFFER_VERTEX; bd.memory = LNV_GPU_MEMORY_GPU;
        LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, k_quad, &vb) == LNV_OK);
        bd.byte_size = sizeof(grn); bd.usage = LNV_GPU_BUFFER_UNIFORM;
        LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, &grn, &ub_grn) == LNV_OK);
        bd.byte_size = 256u; bd.usage = LNV_GPU_BUFFER_COPY_DST; bd.memory = LNV_GPU_MEMORY_READBACK;
        LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, NULL, &rb) == LNV_OK);

        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td); td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM; td.width = 4u; td.height = 4u;
        td.mip_levels = 1u; td.array_layers = 1u; td.sample_count = 1u;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
        LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, NULL, &rt) == LNV_OK);

        td.format = LNV_GPU_FORMAT_D24_UNORM_S8_UINT;
        td.usage = LNV_GPU_TEXTURE_DEPTH_STENCIL | LNV_GPU_TEXTURE_COPY_SRC | LNV_GPU_TEXTURE_COPY_DST;
        LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, NULL, &ds_src) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, NULL, &ds_dst) == LNV_OK);

        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);

        /* Clear ds_src stencil to 0x5A, ds_dst stencil to 0x00. */
        rp = lnv_gpu_render_pass_desc_default();
        memset(&da, 0, sizeof(da));
        da.texture = ds_src; da.depth_load = LNV_GPU_LOAD_CLEAR; da.clear_depth = 1.0f;
        da.stencil_load = LNV_GPU_LOAD_CLEAR; da.clear_stencil = 0x5Au;
        rp.depth_stencil = &da;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);

        da.texture = ds_dst; da.clear_stencil = 0x00u;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);

        /* Copy ds_src -> ds_dst (must copy both depth and stencil planes). */
        memset(&reg, 0, sizeof(reg)); reg.width = 4u; reg.height = 4u;
        lnv_gpu_cmd_copy_texture(cmd, ds_src, &reg, ds_dst, &reg);

        /* Draw green into red-cleared rt only where ds_dst stencil == 0x5A. */
        rp = lnv_gpu_render_pass_desc_default();
        memset(&att, 0, sizeof(att));
        att.texture = rt; att.load = LNV_GPU_LOAD_CLEAR; att.clear[0] = 1.0f; att.clear[3] = 1.0f;
        rp.color = &att; rp.color_count = 1u;
        memset(&da, 0, sizeof(da));
        da.texture = ds_dst; da.depth_load = LNV_GPU_LOAD_LOAD; da.stencil_load = LNV_GPU_LOAD_LOAD;
        rp.depth_stencil = &da;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_set_pipeline(cmd, pipe);
        lnv_gpu_cmd_set_stencil_reference(cmd, 0x5Au);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vb, 0u);
        memset(&e0, 0, sizeof(e0)); e0.binding = 0u; e0.buffer = ub_grn; e0.range = sizeof(grn);
        bgd.entries = &e0; bgd.entry_count = 1u;
        lnv_gpu_cmd_set_bind_group(cmd, 0u, &bgd);
        lnv_gpu_cmd_draw(cmd, 6u, 1u, 0u, 0u);
        lnv_gpu_cmd_end_render_pass(cmd);

        reg.width = 1u; reg.height = 1u;
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &reg, rb, 0u, 256u);
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));

        memset(px, 0, sizeof(px));
        LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, rb, 0u, px, 4u));
        LNV_CHECK(px[0] == 0u && px[1] == 255u && px[2] == 0u && px[3] == 255u);

        lnv_gpu_buffer_destroy(f.dev, rb);
        lnv_gpu_buffer_destroy(f.dev, ub_grn);
        lnv_gpu_buffer_destroy(f.dev, vb);
        lnv_gpu_texture_destroy(f.dev, ds_dst);
        lnv_gpu_texture_destroy(f.dev, ds_src);
        lnv_gpu_texture_destroy(f.dev, rt);
        lnv_gpu_pipeline_destroy(f.dev, pipe);
        lnv_gpu_shader_destroy(f.dev, ps);
        lnv_gpu_shader_destroy(f.dev, vs);
        d12_flush_deferred_(f.dev);
    }

    d12_fx_destroy_(&f);
}

LNV_TEST_SUITE(gpu_d3d12) = {
    {"gpu.d3d12.device_and_caps", test_d3d12_device_and_caps},
    {"gpu.d3d12.out_of_memory", test_d3d12_out_of_memory},
    {"gpu.d3d12.buffers_upload_readback", test_d3d12_buffers_upload_readback},
    {"gpu.d3d12.textures_clear_and_copies", test_d3d12_textures_clear_and_copies},
    {"gpu.d3d12.swapchain", test_d3d12_swapchain},
    {"gpu.d3d12.timing_basic", test_d3d12_timing},
    {"gpu.d3d12.sampler_dedup_and_limit", test_d3d12_sampler_dedup_and_limit},
    {"gpu.d3d12.graphics_draw_and_rootsig", test_d3d12_graphics_draw_and_rootsig},
    {"gpu.d3d12.recover", test_d3d12_recover_and_device_removed},
    {"gpu.d3d12.embed_d3d12", test_d3d12_embed_d3d12},
    {"gpu.d3d12.texture_import", test_d3d12_texture_import_srgb_and_validation},
    {"gpu.d3d12.nv12_plane_import", test_d3d12_nv12_plane_import},
    {"gpu.d3d12.batch3_fixes", test_d3d12_batch3_fixes},
    {"gpu.d3d12.transparent_swapchain", test_d3d12_transparent_swapchain},
    {"gpu.d3d12.destroy_swapchain_in_frame", test_d3d12_destroy_swapchain_in_frame},
    {"gpu.d3d12.copy_texture_self_and_stencil", test_d3d12_copy_texture_self_and_stencil},
};
LNV_TEST_SUITE_COUNT(gpu_d3d12);
