/*
 * Lunivect tests - a CPU backend for the GPU common layer (test code, not shipped).
 * SPDX-License-Identifier: MIT
 *
 * It simulates a GPU timeline: `execute` only records commands; clears and copies run when the
 * test declares a frame complete (tb_complete, or wait_frame). So
 *  - destroying an object while a frame that uses it is still "on the GPU" is detected
 *    (premature_destroys), and executing a command on a destroyed object is detected (use_after_free);
 *  - upload memory reused before its frame completed shows up as wrong copied data.
 * Draws are counted, not rasterized.
 */
#ifndef LUNIVECT_TESTS_GPU_TEST_BACKEND_H
#define LUNIVECT_TESTS_GPU_TEST_BACKEND_H

#include "lunivect/backend/gpu.h"

#define TB_MAX_STREAM 512u

typedef struct TbObject {
    LnvGpuObjectType type;
    bool alive;
    uint64_t last_use_frame;
    uint64_t size;              /* buffers: bytes; textures: pixel bytes of mip 0 */
    unsigned char *data;
    uint32_t width, height, bpp;
    LnvGpuFormat format;
    LnvGpuNative images[2];     /* swapchains */
    uint32_t next_image;
    char name[64];
} TbObject;

typedef struct TbPendingOp {
    uint64_t frame;
    LnvGpuCmd cmd;
    LnvGpuPassAttachment atts[LNV_GPU_MAX_COLOR_TARGETS];
    LnvGpuCopyTexture copy_tex;
} TbPendingOp;

typedef struct TestBackend {
    LnvGpuBackendInterface iface;
    LnvGpuCaps caps;
    TbObject *objects;
    uint32_t count, capacity;
    TbPendingOp *ops;
    size_t op_head, op_count, op_capacity;
    uint64_t completed;
    uint64_t ended;
    bool destroyed;
    /* statistics */
    uint32_t live[8];           /* by LnvGpuObjectType */
    uint32_t premature_destroys;
    uint32_t use_after_free;
    uint32_t double_destroys;
    uint32_t executes, draws, presents, wait_calls, flushes;
    uint32_t dispatches, indirect_draws, indirect_dispatches;
    LnvGpuCmdType last_stream[TB_MAX_STREAM];
    size_t last_stream_count;
    /* fault injection */
    LnvResult next_execute_result;
    LnvResult next_create_result;
    LnvResult next_recreate_result;
    LnvResult next_present_result;
    LnvResult next_resize_result;
    /* device loss recovery (device_release / device_recreate) */
    bool gpu_lost;                      /* an injected DEVICE_LOST: queued frames never complete */
    bool device_alive;
    uint32_t device_releases, device_recreates;
    uint32_t released_with_live;        /* device_release while objects were still alive */
    uint32_t created_while_released;    /* objects created with no device */
    /* frame pacing (swapchain_wait) */
    uint32_t swapchain_waits;
    LnvResult next_wait_result;         /* returned once by the next swapchain_wait */
    /* presentation feedback (RFC-0033 §2.3) */
    bool feedback_enabled;
    uint32_t feedback_set_calls;
    uint64_t feedback_last_present_count;
    LnvResult feedback_enable_result;
    LnvGpuPresentFeedback feedback_queue[8];
    uint32_t feedback_queue_count;
    /* colour spaces of swapchains (RFC-0055), tb_enable_color_spaces */
    uint32_t color_spaces;              /* bits that the surface has now; without SRGB */
    LnvGpuNative color_spaces_asked_with;   /* `swapchain` of the last surface_color_spaces */
    uint32_t color_space_changes;       /* successful swapchain_set_color_space */
    uint32_t color_space_calls;         /* all of them */
    LnvGpuColorSpace color_space;       /* of the swapchain that was changed last */
    uint32_t swapchain_resizes;
    LnvResult next_color_space_result;  /* returned once instead of changing anything */
    /* the pipeline cache (RFC-0060), tb_enable_pipeline_cache: the driver has `made_size` bytes, made_byte(i) each */
    size_t made_size, given_size;       /* given: what pipeline_cache_set got */
    uint32_t cache_gets, cache_sets;
    LnvGpuPipelineCacheKey cache_key;
    LnvResult next_cache_result;        /* returned once by either */
    /* RFC-0022 test hooks */
    bool has_format_features_override;
    LnvGpuFormatFeatures format_features_table[20];
    LnvGpuFormat preferred_swapchain_format; /* 0 = BGRA8_UNORM */
    uint32_t last_sampler_max_anisotropy;
    LnvGpuCompareOp last_sampler_compare;
    uint32_t last_stencil_ref;
    uint32_t copy_textures;
    /* GPU timing (RFC-0005) */
    bool timing_allocated;
    uint32_t timing_count;
    bool timing_next_disjoint;
    uint32_t timing_creates, timing_destroys, timing_begins, timing_ends, timing_reads;
    uint32_t timing_bad_calls;
    uint32_t timing_stamps;             /* LNV_GPU_CMD_TIMESTAMP commands seen */
    uint64_t timing_clock_ns;
    struct {
        uint64_t frame;
        bool active;
        bool ended;
        bool disjoint;
        uint64_t ts[2u + 2u * LNV_GPU_MAX_TIMING_SCOPES];
        bool written[2u + 2u * LNV_GPU_MAX_TIMING_SCOPES];
    } timing_slots[LNV_GPU_MAX_FRAMES_IN_FLIGHT];
} TestBackend;

/* host_completion: no completed_frame/wait_frame, the test reports completion through the API. */
void tb_init(TestBackend *tb, bool host_completion);
/* Remove the optional timing SPI group and set caps.timestamp_queries = false. */
void tb_disable_timing(TestBackend *tb);
/* Install optional RFC-0033 §2.3 presentation feedback SPI slots. */
void tb_enable_present_feedback(TestBackend *tb);
/* Install the optional colour spaces group (RFC-0055); the surface has `bits`. */
void tb_enable_color_spaces(TestBackend *tb, uint32_t bits);
/* Install the optional pipeline cache group (RFC-0060); the driver has `made_size` bytes. */
void tb_enable_pipeline_cache(TestBackend *tb, size_t made_size);
/* The simulated GPU finishes every frame <= frame (bounded by the last ended frame). */
void tb_complete(TestBackend *tb, uint64_t frame);
/* Release the backend's memory after the device that owned it was destroyed. */
void tb_free(TestBackend *tb);
TbObject *tb_obj(TestBackend *tb, LnvGpuNative native);

/* A minimal SPIR-V blob (valid header) for shader creation. */
extern const uint32_t tb_spirv_stub[5];

#endif
