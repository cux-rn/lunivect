/*
 * Lunivect GPU - device, frames, deferred destruction, per-frame upload memory, submission.
 * SPDX-License-Identifier: MIT
 */
#include "gpu_internal.h"

#include <stdio.h>
#include <string.h>

#if defined(LNV_PLATFORM_ANDROID)
#  include <android/api-level.h>
#endif

/* ==== Errors and entry checks ====================================================================== */

LnvResult lnv_gpu_failv_(const LnvGpuDevice *dev, LnvResult r, const char *fmt, va_list args)
{
    char msg[384];
    int n = vsnprintf(msg, sizeof(msg), fmt, args);
    if (n < 0) msg[0] = '\0';
    return lnv_context_fail(dev->ctx, r, "%s", msg);
}

LnvResult lnv_gpu_fail_(const LnvGpuDevice *dev, LnvResult r, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    r = lnv_gpu_failv_(dev, r, fmt, args);
    va_end(args);
    return r;
}

/* Thread-local quiet probe state for AUTO backend fallback (zero ERROR logs on expected fallbacks). */
static LNV_THREAD_LOCAL bool lnv_gpu_probe_quiet_;
static LNV_THREAD_LOCAL char lnv_gpu_probe_err_[512];

bool lnv_gpu_set_probe_quiet_(bool quiet)
{
    bool prev = lnv_gpu_probe_quiet_;
    lnv_gpu_probe_quiet_ = quiet;
    if (quiet) lnv_gpu_probe_err_[0] = '\0';
    return prev;
}

const char *lnv_gpu_probe_last_error_(void)
{
    return lnv_gpu_probe_err_;
}

LnvResult lnv_gpu_init_fail_(LnvContext *ctx, LnvResult result, const char *fmt, ...)
{
    char msg[512];
    va_list args;
    int n = -1;
    if (fmt != NULL) {
        va_start(args, fmt);
        n = vsnprintf(msg, sizeof(msg), fmt, args);
        va_end(args);
    }
    if (n < 0) msg[0] = '\0';
    if (lnv_gpu_probe_quiet_) {
        size_t len = strlen(msg);
        if (len >= sizeof(lnv_gpu_probe_err_)) len = sizeof(lnv_gpu_probe_err_) - 1u;
        memcpy(lnv_gpu_probe_err_, msg, len);
        lnv_gpu_probe_err_[len] = '\0';
        lnv_context_log(ctx, LNV_LOG_DEBUG, "gpu", NULL, 0, "%s: %s", lnv_result_name(result), msg);
        return result;
    }
    return lnv_context_fail(ctx, result, "%s", msg);
}

bool lnv_gpu_lost_(const LnvGpuDevice *dev)
{
    return lnv_atomic_load_u32(&dev->lost, LNV_ORDER_ACQUIRE) != 0u;
}

void lnv_gpu_set_lost_(LnvGpuDevice *dev, bool lost)
{
    lnv_atomic_store_u32(&dev->lost, lost ? 1u : 0u, LNV_ORDER_RELEASE);
}

void lnv_gpu_backend_begin_(const LnvGpuDevice *dev)
{
    lnv_context_clear_error(dev->ctx);
}

LnvResult lnv_gpu_backend_result_(LnvGpuDevice *dev, LnvResult r, const char *what)
{
    const char *detail;
    if (r == LNV_OK) return LNV_OK;
    if (r == LNV_ERR_DEVICE_LOST) lnv_gpu_set_lost_(dev, true);
    detail = lnv_context_last_error(dev->ctx);
    if (detail[0] != '\0') {   /* the backend explained it (the slot was cleared before the call) */
        /* Copy first: failing rewrites the slot `detail` points into. Truncation is intended. */
        char copy[256];
        size_t n = strlen(detail);
        if (n > sizeof(copy) - 1u) n = sizeof(copy) - 1u;
        memcpy(copy, detail, n);
        copy[n] = '\0';
        return lnv_gpu_fail_(dev, r, "%s: %s", what, copy);
    }
    return lnv_gpu_fail_(dev, r, "%s: the %s backend reported %s", what, dev->be->name, lnv_result_name(r));
}

LnvResult lnv_gpu_enter_(const LnvGpuDevice *dev, const char *fn)
{
    if (lnv_context_check_thread(dev->ctx) != LNV_OK) {
        return lnv_gpu_fail_(dev, LNV_ERR_WRONG_THREAD, "%s: called from a thread that does not own the device", fn);
    }
    if (lnv_gpu_lost_(dev)) return lnv_gpu_fail_(dev, LNV_ERR_DEVICE_LOST, "%s: the device is lost", fn);
    return LNV_OK;
}

void lnv_gpu_copy_name_(char *dst, const char *src)
{
    size_t n = 0;
    if (src != NULL) {
        while (n < LNV_GPU_DEBUG_NAME_MAX - 1u && src[n] != '\0') ++n;
        memcpy(dst, src, n);
    }
    dst[n] = '\0';
}

/* ==== Completion tracking and deferred destruction ===================================================== */

uint64_t lnv_gpu_retire_frame_(const LnvGpuDevice *dev)
{
    return dev->in_frame ? dev->frame : dev->last_ended;
}

void lnv_gpu_release_native_(LnvGpuDevice *dev, LnvGpuObjectType type, LnvGpuNative native)
{
    const LnvGpuBackendInterface *be = dev->be;
    if (native == 0) return;
    switch (type) {
    case LNV_GPU_OBJECT_BUFFER: be->buffer_destroy(dev->be_self, native); break;
    case LNV_GPU_OBJECT_TEXTURE: be->texture_destroy(dev->be_self, native); break;
    case LNV_GPU_OBJECT_SAMPLER: be->sampler_destroy(dev->be_self, native); break;
    case LNV_GPU_OBJECT_SHADER: be->shader_destroy(dev->be_self, native); break;
    case LNV_GPU_OBJECT_PIPELINE: be->pipeline_destroy(dev->be_self, native); break;
    case LNV_GPU_OBJECT_SWAPCHAIN:
        if (be->swapchain_destroy != NULL) be->swapchain_destroy(dev->be_self, native);
        break;
    case LNV_GPU_OBJECT_COMPUTE_PIPELINE:
        if (LNV_DESC_HAS(be, LnvGpuBackendInterface, compute_pipeline_destroy) && be->compute_pipeline_destroy != NULL) {
            be->compute_pipeline_destroy(dev->be_self, native);
        }
        break;
    default: LNV_ASSERT(0); break;
    }
}

void lnv_gpu_update_completed_(LnvGpuDevice *dev)
{
    uint64_t c = dev->completed;
    if (lnv_gpu_lost_(dev)) {
        c = dev->last_ended;   /* nothing will run any more */
    } else if (dev->be->completed_frame != NULL) {
        uint64_t b = dev->be->completed_frame(dev->be_self);
        if (b > c) c = b;
    } else if (dev->host_completed > c) {
        c = dev->host_completed;
    }
    if (c > dev->last_ended) c = dev->last_ended;
    dev->completed = c;
}

/* Harvest completed in-flight timing slots into the history ring before they can be reused. */
static void lnv_gpu_timing_harvest_(LnvGpuDevice *dev)
{
    uint32_t i;
    lnv_gpu_update_completed_(dev);
    for (i = 0; i < dev->frames_in_flight; ++i) {
        LnvGpuTimingSlot_ *slot = &dev->timing_slots[i];
        LnvGpuTimingHistory_ *h;
        if (slot->frame == 0 || slot->frame > dev->completed) continue;
        h = &dev->timing_history[slot->frame % LNV_GPU_TIMING_HISTORY];
        memset(h, 0, sizeof(*h));
        h->frame = slot->frame;
        if (slot->active) {
            if (!slot->executed) {
                /* Empty frame (RFC-0005 revision): 0 ns without touching backend timing SPI. */
                h->valid = true;
                h->result.frame = slot->frame;
                h->result.gpu_ns = 0;
                h->result.scope_count = 0;
                h->result.dropped_scopes = 0;
            } else if (!lnv_gpu_lost_(dev) && dev->timing_allocated && dev->be->timing_read != NULL) {
                uint64_t ts[LNV_GPU_MAX_TIMESTAMPS];
                uint32_t count = 2u + 2u * slot->scope_count;
                bool valid = false;
                LnvResult r;
                lnv_gpu_backend_begin_(dev);
                r = lnv_gpu_backend_result_(dev, dev->be->timing_read(dev->be_self, slot->frame, ts, count, &valid),
                                            "timing_read");
                if (r == LNV_OK && valid) {
                    uint64_t base = ts[0];
                    uint32_t s;
                    h->valid = true;
                    h->result.frame = slot->frame;
                    h->result.gpu_ns = ts[1] >= base ? ts[1] - base : 0;
                    h->result.scope_count = slot->scope_count;
                    h->result.dropped_scopes = slot->dropped_scopes;
                    for (s = 0; s < slot->scope_count; ++s) {
                        uint64_t b = ts[2u + 2u * s] >= base ? ts[2u + 2u * s] - base : 0;
                        uint64_t e = ts[3u + 2u * s] >= base ? ts[3u + 2u * s] - base : 0;
                        if (e < b) e = b;
                        h->scopes[s].label = slot->scopes[s].label;
                        h->scopes[s].depth = slot->scopes[s].depth;
                        h->scopes[s].begin_ns = b;
                        h->scopes[s].end_ns = e;
                    }
                }
            }
        }
        slot->frame = 0;
        slot->active = false;
        slot->executed = false;
        slot->scope_count = 0;
        slot->dropped_scopes = 0;
    }
}

void lnv_gpu_timing_release_(LnvGpuDevice *dev)
{
    memset(dev->timing_slots, 0, sizeof(dev->timing_slots));
    memset(dev->timing_history, 0, sizeof(dev->timing_history));
    dev->frame_timing_active = false;
    if (dev->timing_allocated && dev->be->timing_destroy != NULL) {
        dev->be->timing_destroy(dev->be_self);
    }
    dev->timing_allocated = false;
}

LnvResult lnv_gpu_timing_recreate_(LnvGpuDevice *dev)
{
    LnvResult r;
    if (!dev->timing_enabled) return LNV_OK;
    if ((dev->caps.features & LNV_GPU_FEAT_FRAME_TIMING) == 0u || dev->be->timing_create == NULL) {
        dev->timing_enabled = false;
        return LNV_OK;
    }
    lnv_gpu_backend_begin_(dev);
    r = dev->be->timing_create(dev->be_self, LNV_GPU_MAX_TIMESTAMPS);
    if (r != LNV_OK) return lnv_gpu_backend_result_(dev, r, "timing_create");
    dev->timing_allocated = true;
    return LNV_OK;
}

/* Release retired objects whose frame has completed.
 * Re-entrancy safe (KI-163): copy the entry and advance retired_head before invoking the backend
 * destructor, and re-read retired.count on each iteration in case a callback retires more objects. */
static void lnv_gpu_collect_(LnvGpuDevice *dev)
{
    lnv_gpu_timing_harvest_(dev);
    while (dev->retired_head < dev->retired.count) {
        LnvGpuRetired_ item = *LNV_VEC_AT(&dev->retired, LnvGpuRetired_, dev->retired_head);
        if (item.frame > dev->completed) break;
        dev->retired_head++;
        lnv_gpu_release_native_(dev, item.type, item.native);
    }
    if (dev->retired_head == dev->retired.count) {
        lnv_vec_clear(&dev->retired);
        dev->retired_head = 0;
    } else if (dev->retired_head >= 64u && dev->retired_head * 2u >= dev->retired.count) {
        size_t keep = dev->retired.count - dev->retired_head;
        memmove(dev->retired.data, LNV_VEC_AT(&dev->retired, LnvGpuRetired_, dev->retired_head),
                keep * sizeof(LnvGpuRetired_));
        dev->retired.count = keep;
        dev->retired_head = 0;
    }
}

/* Block until `frame` has completed. LNV_ERR_BUSY: completion is host-reported and not there yet. */
LnvResult lnv_gpu_wait_frame_(LnvGpuDevice *dev, uint64_t frame)
{
    LnvResult r;
    lnv_gpu_update_completed_(dev);
    if (dev->completed >= frame || lnv_gpu_lost_(dev)) return LNV_OK;
    if (dev->be->wait_frame == NULL) return LNV_ERR_BUSY;
    lnv_gpu_backend_begin_(dev);
    r = dev->be->wait_frame(dev->be_self, frame);
    if (r != LNV_OK) return lnv_gpu_backend_result_(dev, r, "wait for frame");
    lnv_gpu_update_completed_(dev);
    if (dev->completed < frame) dev->completed = frame;   /* the backend promised completion */
    return LNV_OK;
}

void lnv_gpu_retire_(LnvGpuDevice *dev, LnvGpuObjectType type, LnvGpuNative native)
{
    LnvGpuRetired_ e;
    if (native == 0) return;
    e.frame = lnv_gpu_retire_frame_(dev);
    e.type = type;
    e.native = native;
    if (e.frame <= dev->completed || lnv_gpu_lost_(dev)) {
        lnv_gpu_release_native_(dev, type, native);
        return;
    }
    if (lnv_vec_push(&dev->retired, &e) == LNV_OK) return;
    /* Out of memory for the queue: releasing now could free an object the GPU still reads. */
    if (lnv_gpu_wait_frame_(dev, e.frame) == LNV_OK) {
        lnv_gpu_release_native_(dev, type, native);
    } else {
        LNV_LOG_ERRORF(dev->ctx, "gpu", "out of memory while retiring a GPU object; it is leaked");
    }
}

/* ==== Per-frame upload memory ============================================================================ */

static uint64_t lnv_gpu_next_pow2_u64_(uint64_t v)
{
    uint64_t p = 1;
    while (p < v && p < ((uint64_t)1 << 62)) p <<= 1;
    return p;
}

static void lnv_gpu_upload_release_chunk_(LnvGpuDevice *dev, LnvGpuUploadChunk_ *c)
{
    if (c->handle.id != 0) {
        (void)lnv_handle_table_release(&dev->buffers, c->handle.id);
        c->handle.id = 0;
    }
    dev->be->buffer_destroy(dev->be_self, c->native);
}

static void lnv_gpu_upload_invalidate_slot_handles_(LnvGpuDevice *dev, LnvGpuUploadSlot_ *slot)
{
    size_t i;
    for (i = 0; i < slot->chunks.count; ++i) {
        LnvGpuUploadChunk_ *c = LNV_VEC_AT(&slot->chunks, LnvGpuUploadChunk_, i);
        if (c->handle.id != 0) {
            (void)lnv_handle_table_release(&dev->buffers, c->handle.id);
            c->handle.id = 0;
        }
    }
}

static LnvResult lnv_gpu_upload_bind_handle_(LnvGpuDevice *dev, LnvGpuUploadChunk_ *c)
{
    LnvGpuBufferRec_ *rec;
    void *payload = NULL;
    uint64_t id = 0;
    LnvResult r;
    if (c->handle.id != 0) return LNV_OK;
    r = lnv_handle_table_create(&dev->buffers, &id, &payload);
    if (r != LNV_OK) return lnv_gpu_fail_(dev, r, "upload memory: %s", lnv_result_description(r));
    rec = (LnvGpuBufferRec_ *)payload;
    memset(rec, 0, sizeof(*rec));
    rec->native = c->native;
    rec->desc.size = (uint32_t)sizeof(LnvGpuBufferDesc);
    rec->desc.byte_size = c->capacity;
    rec->desc.usage = LNV_GPU_BUFFER_VERTEX | LNV_GPU_BUFFER_INDEX | LNV_GPU_BUFFER_UNIFORM | LNV_GPU_BUFFER_COPY_SRC;
    rec->desc.memory = LNV_GPU_MEMORY_UPLOAD;
    rec->flags = LNV_GPU_REC_INTERNAL;
    lnv_gpu_copy_name_(rec->name, "lnv-upload");
    rec->desc.debug_name = rec->name;
    c->handle.id = id;
    return LNV_OK;
}

void lnv_gpu_upload_release_all_(LnvGpuDevice *dev)
{
    uint32_t i;
    size_t k;
    for (i = 0; i < LNV_GPU_MAX_FRAMES_IN_FLIGHT; ++i) {
        for (k = 0; k < dev->slots[i].chunks.count; ++k) {
            lnv_gpu_upload_release_chunk_(dev, LNV_VEC_AT(&dev->slots[i].chunks, LnvGpuUploadChunk_, k));
        }
        lnv_vec_clear(&dev->slots[i].chunks);
    }
}

/* The slot's previous frame has completed: reuse its memory. */
static void lnv_gpu_upload_reset_slot_(LnvGpuDevice *dev, LnvGpuUploadSlot_ *slot)
{
    size_t i, n = slot->chunks.count;
    uint64_t total = 0;
    if (n == 0) return;
    if (n == 1u) {
        LnvGpuUploadChunk_ *c = LNV_VEC_AT(&slot->chunks, LnvGpuUploadChunk_, 0);
        const uint64_t used = c->used;
        c->used = c->flushed = 0;
        if (c->capacity <= dev->ring_size || used > c->capacity / 4u) {
            slot->quiet = 0;
            slot->quiet_most = 0;
            return;
        }
        /* One picture needed that much, and nothing since: it would stay as long as the program (KI-2307). */
        if (used > slot->quiet_most) slot->quiet_most = used;
        if (++slot->quiet < LNV_GPU_UPLOAD_QUIET_FRAMES) return;
        lnv_gpu_upload_release_chunk_(dev, c);
        lnv_vec_clear(&slot->chunks);
        slot->next_capacity = lnv_gpu_next_pow2_u64_(slot->quiet_most);
        if (slot->next_capacity < dev->ring_size) slot->next_capacity = dev->ring_size;
        slot->quiet = 0;
        slot->quiet_most = 0;
        return;
    }
    /* The frame outgrew one chunk: replace the chunks by one large enough for that demand. */
    for (i = 0; i < n; ++i) {
        LnvGpuUploadChunk_ *c = LNV_VEC_AT(&slot->chunks, LnvGpuUploadChunk_, i);
        total += c->used;
        lnv_gpu_upload_release_chunk_(dev, c);
    }
    lnv_vec_clear(&slot->chunks);
    total = lnv_gpu_next_pow2_u64_(total);
    if (total > LNV_GPU_UPLOAD_MAX_ALLOC) total = LNV_GPU_UPLOAD_MAX_ALLOC;
    if (total > slot->next_capacity) slot->next_capacity = total;
    slot->quiet = 0;
    slot->quiet_most = 0;
}

LnvResult lnv_gpu_upload_alloc_(LnvGpuDevice *dev, uint64_t size, uint64_t align, LnvGpuUploadChunk_ **out_chunk,
                                uint64_t *out_offset)
{
    LnvGpuUploadSlot_ *slot = &dev->slots[dev->frame % dev->frames_in_flight];
    LnvGpuUploadChunk_ nc, *c;
    void *mapped = NULL;
    uint64_t cap;
    LnvResult r;
    LNV_ASSERT(dev->in_frame && size != 0 && size <= LNV_GPU_UPLOAD_MAX_ALLOC);
    if (slot->chunks.count != 0) {
        uint64_t off;
        c = LNV_VEC_AT(&slot->chunks, LnvGpuUploadChunk_, slot->chunks.count - 1u);
        off = (c->used + align - 1u) & ~(align - 1u);
        if (off >= c->used && off <= c->capacity && size <= c->capacity - off) {
            r = lnv_gpu_upload_bind_handle_(dev, c);
            if (r != LNV_OK) return r;
            c->used = off + size;
            *out_chunk = c;
            *out_offset = off;
            return LNV_OK;
        }
    }
    cap = slot->next_capacity;
    if (cap < size) cap = lnv_gpu_next_pow2_u64_(size);
    memset(&nc, 0, sizeof(nc));
    lnv_gpu_backend_begin_(dev);
    r = dev->be->upload_buffer_create(dev->be_self, cap, &nc.native, &mapped);
    if (r != LNV_OK) return lnv_gpu_backend_result_(dev, r, "create upload memory");
    if (nc.native == 0 || mapped == NULL) {
        if (nc.native != 0) dev->be->buffer_destroy(dev->be_self, nc.native);
        return lnv_gpu_fail_(dev, LNV_ERR_INVALID_DATA, "upload memory: backend returned no buffer or mapping");
    }
    nc.cpu = (unsigned char *)mapped;
    nc.capacity = cap;
    nc.used = size;
    r = lnv_gpu_upload_bind_handle_(dev, &nc);
    if (r != LNV_OK) {
        dev->be->buffer_destroy(dev->be_self, nc.native);
        return r;
    }
    if (dev->be->set_debug_name != NULL) dev->be->set_debug_name(dev->be_self, LNV_GPU_OBJECT_BUFFER, nc.native, "lnv-upload");
    if (lnv_vec_push(&slot->chunks, &nc) != LNV_OK) {
        lnv_gpu_upload_release_chunk_(dev, &nc);
        return lnv_gpu_fail_(dev, LNV_ERR_OUT_OF_MEMORY, "upload memory: out of memory");
    }
    *out_chunk = LNV_VEC_AT(&slot->chunks, LnvGpuUploadChunk_, slot->chunks.count - 1u);
    *out_offset = 0;
    return LNV_OK;
}

static void lnv_gpu_upload_flush_(LnvGpuDevice *dev)
{
    LnvGpuUploadSlot_ *slot = &dev->slots[dev->frame % dev->frames_in_flight];
    size_t i;
    for (i = 0; i < slot->chunks.count; ++i) {
        LnvGpuUploadChunk_ *c = LNV_VEC_AT(&slot->chunks, LnvGpuUploadChunk_, i);
        if (c->used > c->flushed) {
            if (dev->be->upload_flush != NULL) dev->be->upload_flush(dev->be_self, c->native, c->flushed, c->used - c->flushed);
            c->flushed = c->used;
        }
    }
}

LnvResult lnv_gpu_frame_alloc(LnvGpuDevice *device, uint64_t size, uint32_t align, LnvGpuTransient *out)
{
    LnvGpuUploadChunk_ *chunk = NULL;
    uint64_t off = 0;
    LnvResult r;
    LNV_VERIFY_ARG(out != NULL);
    memset(out, 0, sizeof(*out));
    LNV_VERIFY_ARG(device != NULL);
    r = lnv_gpu_enter_(device, "lnv_gpu_frame_alloc");
    if (r != LNV_OK) return r;
    if (!device->in_frame) return lnv_gpu_fail_(device, LNV_ERR_PRECONDITION, "lnv_gpu_frame_alloc: no open frame");
    if (size == 0) return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "lnv_gpu_frame_alloc: size is 0");
    if (size > LNV_GPU_UPLOAD_MAX_ALLOC) {
        return lnv_gpu_fail_(device, LNV_ERR_LIMIT_EXCEEDED, "lnv_gpu_frame_alloc: %llu bytes exceeds the 256 MiB limit",
                             (unsigned long long)size);
    }
    if (align == 0) align = 16;
    if ((align & (align - 1u)) != 0 || align > 256u) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "lnv_gpu_frame_alloc: align %u is not a power of two <= 256",
                             (unsigned)align);
    }
    r = lnv_gpu_upload_alloc_(device, size, align, &chunk, &off);
    if (r != LNV_OK) return r;
    out->buffer = chunk->handle;
    out->offset = off;
    out->data = chunk->cpu + off;
    if (device->diag_upload_bytes != 0) lnv_diag_counter_add(device->ctx, device->diag_upload_bytes, size);
    return LNV_OK;
}

/* ==== Device creation ===================================================================================== */

static LnvResult lnv_gpu_read_device_desc_(LnvContext *ctx, const LnvGpuDeviceDesc *desc, LnvGpuDeviceDesc *out)
{
    *out = lnv_gpu_device_desc_default();
    if (desc == NULL) return LNV_OK;
    if (!LNV_DESC_HAS(desc, LnvGpuDeviceDesc, backend)) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_gpu_device_create: desc->size %u is too small",
                                (unsigned)desc->size);
    }
    out->backend = desc->backend;
    if (LNV_DESC_HAS(desc, LnvGpuDeviceDesc, flags)) out->flags = desc->flags;
    if (LNV_DESC_HAS(desc, LnvGpuDeviceDesc, frames_in_flight)) out->frames_in_flight = desc->frames_in_flight;
    if (LNV_DESC_HAS(desc, LnvGpuDeviceDesc, upload_ring_size)) out->upload_ring_size = desc->upload_ring_size;
    if (LNV_DESC_HAS(desc, LnvGpuDeviceDesc, compatible_surface)) out->compatible_surface = desc->compatible_surface;
    if (out->compatible_surface != NULL &&
        out->compatible_surface->kind == LNV_NATIVE_SURFACE_WAYLAND &&
        out->compatible_surface->display == NULL) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_gpu_device_create: compatible_surface with kind WAYLAND requires non-NULL display");
    }
    if (out->flags & ~(LNV_GPU_DEVICE_DEBUG | LNV_GPU_DEVICE_PREFER_LOW_POWER | LNV_GPU_DEVICE_REQUIRE_HARDWARE |
                       LNV_GPU_DEVICE_SOFTWARE)) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_gpu_device_create: unknown flags 0x%x",
                                (unsigned)out->flags);
    }
    if ((out->flags & LNV_GPU_DEVICE_SOFTWARE) && (out->flags & LNV_GPU_DEVICE_REQUIRE_HARDWARE)) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_gpu_device_create: SOFTWARE contradicts REQUIRE_HARDWARE");
    }
    if (out->frames_in_flight > LNV_GPU_MAX_FRAMES_IN_FLIGHT) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_gpu_device_create: frames_in_flight %u is not in 1..%u",
                                (unsigned)out->frames_in_flight, (unsigned)LNV_GPU_MAX_FRAMES_IN_FLIGHT);
    }
    if ((uint64_t)out->upload_ring_size > LNV_GPU_UPLOAD_MAX_ALLOC) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_gpu_device_create: upload_ring_size exceeds 256 MiB");
    }
    return LNV_OK;
}

static bool lnv_gpu_backend_available_(LnvGpuBackend b)
{
    switch (b) {
#if defined(LNV_PLATFORM_WINDOWS)
    case LNV_GPU_BACKEND_D3D11:
        return true;
    case LNV_GPU_BACKEND_D3D12:
#  if defined(LNV_GPU_HAS_D3D12)
        return true;
#  else
        return false;
#  endif
#endif
#if defined(LNV_PLATFORM_APPLE)
    case LNV_GPU_BACKEND_METAL:
#endif
#if defined(LNV_PLATFORM_WINDOWS) || defined(LNV_PLATFORM_LINUX) || defined(LNV_PLATFORM_ANDROID) || defined(LNV_PLATFORM_APPLE)
    case LNV_GPU_BACKEND_VULKAN:
        return true;
#endif
#if defined(LNV_GPU_HAS_GLES3) && !defined(LNV_PLATFORM_APPLE)
    case LNV_GPU_BACKEND_GLES3:
        return true;
#endif
    default: return false;
    }
}

void *lnv_gpu_backend_self_(const LnvGpuDevice *dev, LnvGpuBackend kind)
{
    return (dev != NULL && dev->be->kind == kind) ? dev->be_self : NULL;
}

/* Create a built-in backend, then the device on it. The backend reports its own errors. */
static LnvResult lnv_gpu_device_create_builtin_(LnvContext *ctx, const LnvGpuDeviceDesc *d, LnvGpuDevice **out_device)
{
    const LnvGpuBackendInterface *iface = NULL;
    void *self = NULL;
    LnvResult r = LNV_ERR_NOT_IMPLEMENTED;
#if defined(LNV_GPU_HAS_D3D11)
    if (d->backend == LNV_GPU_BACKEND_D3D11) r = lnv_gpu_d3d11_backend_create_(ctx, d, NULL, &iface, &self);
#endif
#if defined(LNV_GPU_HAS_D3D12)
    if (d->backend == LNV_GPU_BACKEND_D3D12) r = lnv_gpu_d3d12_backend_create_(ctx, d, NULL, &iface, &self);
#endif
#if defined(LNV_GPU_HAS_VULKAN)
    if (d->backend == LNV_GPU_BACKEND_VULKAN) r = lnv_gpu_vulkan_backend_create_(ctx, d, NULL, &iface, &self);
#endif
#if defined(LNV_GPU_HAS_METAL)
    if (d->backend == LNV_GPU_BACKEND_METAL) r = lnv_gpu_metal_backend_create_(ctx, d, NULL, &iface, &self);
#endif
#if defined(LNV_GPU_HAS_GLES3)
    if (d->backend == LNV_GPU_BACKEND_GLES3) r = lnv_gpu_gles3_backend_create_(ctx, d, NULL, &iface, &self);
#endif
    if (iface == NULL && r == LNV_ERR_NOT_IMPLEMENTED) {
        return lnv_gpu_init_fail_(ctx, LNV_ERR_NOT_IMPLEMENTED,
                                  "lnv_gpu_device_create: the %s backend is not implemented yet (docs/status/feature-matrix.md)",
                                  lnv_gpu_backend_name(d->backend));
    }
    if (r != LNV_OK) return r;
    r = lnv_gpu_device_create_custom(ctx, d, iface, self, out_device);
    if (r != LNV_OK) iface->destroy(self);
    else (*out_device)->origin = LNV_GPU_ORIGIN_CREATED;   /* recovers with lnv_gpu_device_recover */
    return r;
}

/* Conservative Android AUTO Vulkan driver blacklist (ADR-0020 §3.2).
 * Only matches confirmed legacy GPUs/drivers; explicit LNV_GPU_BACKEND_VULKAN bypasses this table. */
typedef struct LnvGpuVkBlacklistEntry_ {
    uint32_t vendor_id;
    const char *name_prefix;
    uint32_t fixed_driver_version; /* driver_version < fixed_driver_version is skipped in AUTO */
    const char *reason;
} LnvGpuVkBlacklistEntry_;

static const LnvGpuVkBlacklistEntry_ g_android_vk_blacklist_[] = {
    {0x1010u, "PowerVR Rogue GE8", UINT32_MAX,
     "PowerVR Rogue GE8xxx early Vulkan driver (ADR-0020 §3.2)"},
    {0x13B5u, "Mali-T7", UINT32_MAX,
     "ARM Mali-T7xx Midgard incomplete Vulkan driver (ADR-0020 §3.2)"},
    {0x13B5u, "Mali-T8", UINT32_MAX,
     "ARM Mali-T8xx Midgard incomplete Vulkan driver (ADR-0020 §3.2)"},
    {0x5143u, "Adreno (TM) 5", UINT32_MAX,
     "Qualcomm Adreno 5xx legacy Vulkan driver (ADR-0020 §3.2)"},
};

bool lnv_gpu_android_auto_should_try_vulkan_(int api_level, const char **out_reason)
{
    if (api_level < 29) {
        if (out_reason != NULL) *out_reason = "Android API level below 29 (ADR-0020 §3.2)";
        return false;
    }
    if (out_reason != NULL) *out_reason = NULL;
    return true;
}

const char *lnv_gpu_android_vk_blacklist_reason_(uint32_t vendor_id, const char *device_name,
                                                 uint32_t driver_version)
{
    size_t i;
    const char *name = (device_name != NULL) ? device_name : "";
    for (i = 0u; i < sizeof(g_android_vk_blacklist_) / sizeof(g_android_vk_blacklist_[0]); ++i) {
        const LnvGpuVkBlacklistEntry_ *e = &g_android_vk_blacklist_[i];
        size_t plen;
        if (vendor_id != e->vendor_id) continue;
        if (driver_version >= e->fixed_driver_version) continue;
        plen = strlen(e->name_prefix);
        if (plen == 0u || strncmp(name, e->name_prefix, plen) == 0) {
            return e->reason;
        }
    }
    return NULL;
}

uint32_t lnv_gpu_desktop_auto_candidates_(bool is_windows, bool is_linux, bool is_apple,
                                          uint32_t avail_mask, LnvGpuBackend out[4])
{
    uint32_t n = 0u;
    if (is_windows) {
        static const LnvGpuBackend k_win[] = {
            LNV_GPU_BACKEND_D3D11,
            LNV_GPU_BACKEND_D3D12,
            LNV_GPU_BACKEND_VULKAN,
            LNV_GPU_BACKEND_GLES3,
        };
        size_t i;
        for (i = 0u; i < sizeof(k_win) / sizeof(k_win[0]); ++i) {
            if ((avail_mask & (1u << (uint32_t)k_win[i])) != 0u) out[n++] = k_win[i];
        }
    } else if (is_apple) {
        if ((avail_mask & (1u << (uint32_t)LNV_GPU_BACKEND_METAL)) != 0u) out[n++] = LNV_GPU_BACKEND_METAL;
    } else if (is_linux) {
        if ((avail_mask & (1u << (uint32_t)LNV_GPU_BACKEND_VULKAN)) != 0u) out[n++] = LNV_GPU_BACKEND_VULKAN;
        if ((avail_mask & (1u << (uint32_t)LNV_GPU_BACKEND_GLES3)) != 0u) out[n++] = LNV_GPU_BACKEND_GLES3;
    }
    return n;
}

LnvResult lnv_gpu_device_create(LnvContext *ctx, const LnvGpuDeviceDesc *desc, LnvGpuDevice **out_device)
{
    LnvGpuDeviceDesc d;
    LnvResult r;
    LNV_VERIFY_ARG(out_device != NULL);
    *out_device = NULL;
    LNV_VERIFY_ARG(ctx != NULL);
    if (lnv_context_check_thread(ctx) != LNV_OK) {
        return lnv_context_fail(ctx, LNV_ERR_WRONG_THREAD, "lnv_gpu_device_create: not the context's owner thread");
    }
    r = lnv_gpu_read_device_desc_(ctx, desc, &d);
    if (r != LNV_OK) return r;
    switch (d.backend) {
    case LNV_GPU_BACKEND_AUTO:
        /* ADR-0020 §3.1:
         *   Windows: D3D11 -> D3D12 -> Vulkan -> GL 3.3 Core (if compiled in)
         *   Linux:   Vulkan -> GL 3.3 Core / GLES 3.0 (if compiled in)
         *   Apple:   Metal
         *   Android: Vulkan (API >= 29 + conservative blacklist) -> GLES3 */
#if defined(LNV_PLATFORM_ANDROID) && defined(LNV_GPU_HAS_VULKAN) && defined(LNV_GPU_HAS_GLES3)
        {
            const char *reason = NULL;
            if (lnv_gpu_android_auto_should_try_vulkan_(android_get_device_api_level(), &reason)) {
                const LnvGpuBackendInterface *iface = NULL;
                void *self = NULL;
                bool prev_quiet;
                const char *detail;
                d.backend = LNV_GPU_BACKEND_VULKAN;
                prev_quiet = lnv_gpu_set_probe_quiet_(true);
                r = lnv_gpu_vulkan_backend_create_ex_(ctx, &d, NULL, true, &iface, &self);
                (void)lnv_gpu_set_probe_quiet_(prev_quiet);
                if (r == LNV_OK) {
                    r = lnv_gpu_device_create_custom(ctx, &d, iface, self, out_device);
                    if (r != LNV_OK) iface->destroy(self);
                    else (*out_device)->origin = LNV_GPU_ORIGIN_CREATED;
                    return r;
                }
                detail = lnv_gpu_probe_last_error_();
                if (detail[0] == '\0') detail = lnv_context_last_error(ctx);
                LNV_LOG_WARNF(ctx, "gpu",
                              "Android AUTO: Vulkan unavailable (%s: %s); falling back to GLES3",
                              lnv_result_name(r), detail);
            } else {
                LNV_LOG_WARNF(ctx, "gpu",
                              "Android AUTO: skipping Vulkan (%s); falling back to GLES3",
                              reason != NULL ? reason : "API < 29");
            }
            d.backend = LNV_GPU_BACKEND_GLES3;
            return lnv_gpu_device_create_builtin_(ctx, &d, out_device);
        }
#elif defined(LNV_PLATFORM_ANDROID)
#  if defined(LNV_GPU_HAS_VULKAN)
        d.backend = LNV_GPU_BACKEND_VULKAN;
        return lnv_gpu_device_create_builtin_(ctx, &d, out_device);
#  elif defined(LNV_GPU_HAS_GLES3)
        d.backend = LNV_GPU_BACKEND_GLES3;
        return lnv_gpu_device_create_builtin_(ctx, &d, out_device);
#  else
        return lnv_context_fail(ctx, LNV_ERR_NOT_IMPLEMENTED,
                                "lnv_gpu_device_create: no GPU backend is compiled into this Android build");
#  endif
#else
        {
            uint32_t avail_mask = 0u;
            LnvGpuBackend cands[4];
            uint32_t count, i;
            bool is_win = false, is_linux = false, is_apple = false;
#  if defined(LNV_PLATFORM_WINDOWS)
            is_win = true;
#  elif defined(LNV_PLATFORM_LINUX)
            is_linux = true;
#  elif defined(LNV_PLATFORM_APPLE)
            is_apple = true;
#  endif
#  if defined(LNV_GPU_HAS_D3D11)
            avail_mask |= (1u << (uint32_t)LNV_GPU_BACKEND_D3D11);
#  endif
#  if defined(LNV_GPU_HAS_D3D12)
            avail_mask |= (1u << (uint32_t)LNV_GPU_BACKEND_D3D12);
#  endif
#  if defined(LNV_GPU_HAS_METAL)
            avail_mask |= (1u << (uint32_t)LNV_GPU_BACKEND_METAL);
#  endif
#  if defined(LNV_GPU_HAS_VULKAN)
            avail_mask |= (1u << (uint32_t)LNV_GPU_BACKEND_VULKAN);
#  endif
#  if defined(LNV_GPU_HAS_GLES3)
            avail_mask |= (1u << (uint32_t)LNV_GPU_BACKEND_GLES3);
#  endif
            count = lnv_gpu_desktop_auto_candidates_(is_win, is_linux, is_apple, avail_mask, cands);
            if (count == 0u) {
                return lnv_context_fail(ctx, LNV_ERR_NOT_IMPLEMENTED,
                                        "lnv_gpu_device_create: no GPU backend is compiled into this build "
                                        "(D3D11/D3D12: Windows, Vulkan: Windows, Linux, Android; GLES3: Windows, Linux, Android; Metal: macOS)");
            }
            for (i = 0u; i < count; ++i) {
                bool try_quiet = (i + 1u < count);
                bool prev_quiet = false;
                d.backend = cands[i];
                lnv_context_clear_error(ctx);
                if (try_quiet) prev_quiet = lnv_gpu_set_probe_quiet_(true);
                r = lnv_gpu_device_create_builtin_(ctx, &d, out_device);
                if (try_quiet) (void)lnv_gpu_set_probe_quiet_(prev_quiet);
                if (r == LNV_OK) {
                    if (i > 0u) lnv_context_clear_error(ctx);
                    return LNV_OK;
                }
                if (try_quiet) {
                    const char *detail = lnv_gpu_probe_last_error_();
                    char copy[256];
                    size_t n;
                    if (detail[0] == '\0') detail = lnv_context_last_error(ctx);
                    n = strlen(detail);
                    if (n > sizeof(copy) - 1u) n = sizeof(copy) - 1u;
                    memcpy(copy, detail, n);
                    copy[n] = '\0';
                    LNV_LOG_WARNF(ctx, "gpu",
                                  "AUTO: %s unavailable (%s: %s); falling back to %s",
                                  lnv_gpu_backend_name(cands[i]), lnv_result_name(r), copy,
                                  lnv_gpu_backend_name(cands[i + 1u]));
                } else {
                    return r;
                }
            }
            return LNV_ERR_NOT_IMPLEMENTED;
        }
#endif
    case LNV_GPU_BACKEND_D3D11:
    case LNV_GPU_BACKEND_VULKAN:
    case LNV_GPU_BACKEND_METAL:
    case LNV_GPU_BACKEND_D3D12:
    case LNV_GPU_BACKEND_GLES3:
        if (!lnv_gpu_backend_available_(d.backend)) {
            return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "lnv_gpu_device_create: %s is not available on this platform",
                                    lnv_gpu_backend_name(d.backend));
        }
        return lnv_gpu_device_create_builtin_(ctx, &d, out_device);
    case LNV_GPU_BACKEND_CUSTOM:
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_gpu_device_create: custom backends are created with lnv_gpu_device_create_custom");
    default:
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_gpu_device_create: unknown backend %u",
                                (unsigned)d.backend);
    }
}

static LnvResult lnv_gpu_check_backend_(LnvContext *ctx, const LnvGpuBackendInterface *be, const LnvGpuCaps *caps)
{
    const char *missing = NULL;
    bool any_sc, all_sc, any_tm, all_tm;
    if (be->size < sizeof(LnvGpuBackendInterface)) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "backend interface size %u is smaller than this library's %u",
                                (unsigned)be->size, (unsigned)sizeof(LnvGpuBackendInterface));
    }
    if (be->destroy == NULL) missing = "destroy";
    else if (be->caps == NULL) missing = "caps";
    else if (be->buffer_create == NULL) missing = "buffer_create";
    else if (be->upload_buffer_create == NULL) missing = "upload_buffer_create";
    else if (be->buffer_destroy == NULL) missing = "buffer_destroy";
    else if (be->buffer_read == NULL) missing = "buffer_read";
    else if (be->texture_create == NULL) missing = "texture_create";
    else if (be->texture_destroy == NULL) missing = "texture_destroy";
    else if (be->sampler_create == NULL) missing = "sampler_create";
    else if (be->sampler_destroy == NULL) missing = "sampler_destroy";
    else if (be->shader_create == NULL) missing = "shader_create";
    else if (be->shader_destroy == NULL) missing = "shader_destroy";
    else if (be->pipeline_create == NULL) missing = "pipeline_create";
    else if (be->pipeline_destroy == NULL) missing = "pipeline_destroy";
    else if (be->execute == NULL) missing = "execute";
    else if (be->end_frame == NULL) missing = "end_frame";
    if (missing != NULL) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "backend interface: required member %s is NULL", missing);
    }
    if ((be->swapchain_set_present_feedback == NULL) != (be->swapchain_poll_present_feedback == NULL)) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                "backend interface: swapchain_set_present_feedback and swapchain_poll_present_feedback go together");
    }
    if ((be->surface_color_spaces == NULL) != (be->swapchain_set_color_space == NULL)) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                "backend interface: surface_color_spaces and swapchain_set_color_space go together");
    }
    if ((be->pipeline_cache_key == NULL) != (be->pipeline_cache_get == NULL) || (be->pipeline_cache_get == NULL) != (be->pipeline_cache_set == NULL)) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "backend interface: the three functions of the pipeline cache go together");
    }
    if ((be->completed_frame == NULL) != (be->wait_frame == NULL)) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "backend interface: completed_frame and wait_frame go together");
    }
    any_sc = be->swapchain_create || be->swapchain_destroy || be->swapchain_resize || be->swapchain_acquire ||
             be->swapchain_present;
    all_sc = be->swapchain_create && be->swapchain_destroy && be->swapchain_resize && be->swapchain_acquire &&
             be->swapchain_present;
    if (any_sc && !all_sc) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "backend interface: swapchain members are all or nothing");
    }
    any_tm = be->timing_create || be->timing_destroy || be->timing_begin_frame || be->timing_end_frame || be->timing_read;
    all_tm = be->timing_create && be->timing_destroy && be->timing_begin_frame && be->timing_end_frame && be->timing_read;
    if (any_tm && !all_tm) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "backend interface: timing members are all or nothing");
    }
    if (!all_tm && (caps->timestamp_queries || (caps->features & LNV_GPU_FEAT_FRAME_TIMING) != 0u)) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                "backend caps: timestamp_queries or FRAME_TIMING without timing interface members");
    }
    if (caps->shader_format == LNV_GPU_SHADER_NONE || caps->shader_format >= LNV_GPU_SHADER_FORMAT_COUNT_) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "backend caps: invalid shader_format %u",
                                (unsigned)caps->shader_format);
    }
    if (caps->max_texture_2d == 0) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "backend caps: max_texture_2d is 0");
    }
    if (caps->uniform_offset_alignment == 0 || caps->uniform_offset_alignment > 256u ||
        (caps->uniform_offset_alignment & (caps->uniform_offset_alignment - 1u)) != 0) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                "backend caps: uniform_offset_alignment %u is not a power of two <= 256",
                                (unsigned)caps->uniform_offset_alignment);
    }
    if (all_sc && !(caps->present_modes & (1u << LNV_GPU_PRESENT_FIFO))) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "backend caps: FIFO presentation must be supported");
    }
    return LNV_OK;
}

static void lnv_gpu_device_free_(LnvGpuDevice *dev)
{
    uint32_t i;
    LnvGpuCapsSnapshot_ *snap;
    lnv_handle_table_destroy(&dev->buffers);
    lnv_handle_table_destroy(&dev->textures);
    lnv_handle_table_destroy(&dev->samplers);
    lnv_handle_table_destroy(&dev->shaders);
    lnv_handle_table_destroy(&dev->pipelines);
    lnv_handle_table_destroy(&dev->compute_pipelines);
    for (i = 0; i < LNV_GPU_MAX_FRAMES_IN_FLIGHT; ++i) lnv_vec_destroy(&dev->slots[i].chunks);
    for (i = 0; i < LNV_GPU_MAX_COMMAND_BUFFERS; ++i) {
        lnv_vec_destroy(&dev->cmd_pool[i].cmds);
        lnv_vec_destroy(&dev->cmd_pool[i].readback_writes);
    }
    lnv_vec_destroy(&dev->retired);
    lnv_vec_destroy(&dev->pending);
    lnv_vec_destroy(&dev->scratch);
    lnv_arena_destroy(&dev->frame_arena);
    snap = dev->caps_snapshots;
    while (snap != NULL) {
        LnvGpuCapsSnapshot_ *prev = snap->prev;
        lnv_free(dev->allocator, snap, sizeof(LnvGpuCapsSnapshot_), LNV_ALIGNOF(LnvGpuCapsSnapshot_));
        snap = prev;
    }
    lnv_free(dev->allocator, dev, sizeof(LnvGpuDevice), LNV_ALIGNOF(LnvGpuDevice));
}

void lnv_gpu_finalize_caps_(const LnvGpuBackendInterface *be, LnvGpuCaps *caps)
{
    caps->size = (uint32_t)sizeof(LnvGpuCaps);
    caps->backend = be->kind;
    if (caps->max_texture_2d > LNV_GPU_TEXTURE_SIZE_LIMIT) caps->max_texture_2d = LNV_GPU_TEXTURE_SIZE_LIMIT;
    if (be->swapchain_create == NULL) caps->present_modes = 0u;
    if (be->timing_create == NULL) {
        caps->timestamp_queries = false;
        caps->features &= ~(uint64_t)LNV_GPU_FEAT_FRAME_TIMING;
    } else if (caps->timestamp_queries) {
        caps->features |= LNV_GPU_FEAT_FRAME_TIMING;
    }
    if (be->pipeline_cache_get != NULL) caps->features |= LNV_GPU_FEAT_PIPELINE_CACHE;
    else caps->features &= ~(uint64_t)LNV_GPU_FEAT_PIPELINE_CACHE;
    if (caps->max_uniform_block_size == 0u || caps->max_uniform_block_size > LNV_GPU_MAX_UNIFORM_SIZE) {
        caps->max_uniform_block_size = LNV_GPU_MAX_UNIFORM_SIZE;
    }
    if (caps->max_uniform_blocks_per_stage == 0u || caps->max_uniform_blocks_per_stage > LNV_GPU_MAX_UNIFORM_SLOTS) {
        caps->max_uniform_blocks_per_stage = LNV_GPU_MAX_UNIFORM_SLOTS;
    }
    if (caps->max_sampled_textures_per_stage == 0u || caps->max_sampled_textures_per_stage > LNV_GPU_MAX_TEXTURE_SLOTS) {
        caps->max_sampled_textures_per_stage = LNV_GPU_MAX_TEXTURE_SLOTS;
    }
    if (caps->max_samplers_per_stage == 0u || caps->max_samplers_per_stage > LNV_GPU_MAX_SAMPLER_SLOTS) {
        caps->max_samplers_per_stage = LNV_GPU_MAX_SAMPLER_SLOTS;
    }
    if (!(caps->features & LNV_GPU_FEATURE_ANISOTROPY)) {
        caps->max_anisotropy = 1u;
    } else {
        if (caps->max_anisotropy < 1u) caps->max_anisotropy = 1u;
        if (caps->max_anisotropy > 16u) caps->max_anisotropy = 16u;
    }
    if (!LNV_DESC_HAS(be, LnvGpuBackendInterface, compute_pipeline_destroy) || be->compute_pipeline_create == NULL ||
        be->compute_pipeline_destroy == NULL) {
        caps->features &= ~(uint64_t)LNV_GPU_FEATURE_COMPUTE;
    }
    if (!(caps->features & LNV_GPU_FEATURE_STORAGE_BUFFERS)) {
        caps->storage_offset_alignment = 0u;
        caps->max_storage_buffers_per_stage = 0u;
        caps->features &= ~(uint64_t)LNV_GPU_FEATURE_VERTEX_STORAGE_BUFFERS;
    } else {
        if (caps->storage_offset_alignment == 0u || (caps->storage_offset_alignment & (caps->storage_offset_alignment - 1u)) != 0u) {
            caps->storage_offset_alignment = 16u;
        }
        if (caps->storage_offset_alignment < 4u) caps->storage_offset_alignment = 4u;
        if (caps->storage_offset_alignment > 256u) caps->storage_offset_alignment = 256u;
        if (caps->max_storage_buffers_per_stage == 0u || caps->max_storage_buffers_per_stage > LNV_GPU_MAX_STORAGE_SLOTS) {
            caps->max_storage_buffers_per_stage = LNV_GPU_MAX_STORAGE_SLOTS;
        }
    }
    if (!(caps->features & LNV_GPU_FEATURE_STORAGE_TEXTURES)) {
        caps->max_storage_textures_per_stage = 0u;
    } else if (caps->max_storage_textures_per_stage == 0u || caps->max_storage_textures_per_stage > LNV_GPU_MAX_STORAGE_SLOTS) {
        caps->max_storage_textures_per_stage = LNV_GPU_MAX_STORAGE_SLOTS;
    }
    if (!(caps->features & LNV_GPU_FEATURE_COMPUTE)) {
        caps->max_compute_workgroup_size[0] = 0u;
        caps->max_compute_workgroup_size[1] = 0u;
        caps->max_compute_workgroup_size[2] = 0u;
        caps->max_compute_workgroup_invocations = 0u;
        caps->max_compute_workgroups[0] = 0u;
        caps->max_compute_workgroups[1] = 0u;
        caps->max_compute_workgroups[2] = 0u;
    } else {
        if (caps->max_compute_workgroup_size[0] == 0u) caps->max_compute_workgroup_size[0] = 64u;
        if (caps->max_compute_workgroup_size[1] == 0u) caps->max_compute_workgroup_size[1] = 64u;
        if (caps->max_compute_workgroup_size[2] == 0u) caps->max_compute_workgroup_size[2] = 64u;
        if (caps->max_compute_workgroup_invocations == 0u) caps->max_compute_workgroup_invocations = 64u;
        if (caps->max_compute_workgroups[0] == 0u) caps->max_compute_workgroups[0] = 65535u;
        if (caps->max_compute_workgroups[1] == 0u) caps->max_compute_workgroups[1] = 65535u;
        if (caps->max_compute_workgroups[2] == 0u) caps->max_compute_workgroups[2] = 65535u;
    }
}

LnvResult lnv_gpu_publish_caps_snapshot_(LnvGpuDevice *dev, const LnvGpuCaps *caps)
{
    LnvGpuCapsSnapshot_ *snap, *old;
    LnvGpuFormat f;
    snap = (LnvGpuCapsSnapshot_ *)lnv_alloc(dev->allocator, sizeof(LnvGpuCapsSnapshot_), LNV_ALIGNOF(LnvGpuCapsSnapshot_));
    if (snap == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(snap, 0, sizeof(*snap));
    snap->caps = *caps;
    for (f = 1u; f < LNV_GPU_FORMAT_COUNT_; ++f) {
        if (dev->be->format_features != NULL) {
            snap->format_features[f] = dev->be->format_features(dev->be_self, f);
        } else {
            const LnvGpuFormatInfo *info = lnv_gpu_format_info(f);
            LnvGpuFormatFeatures bits = 0u;
            if (info != NULL) {
                if (lnv_gpu_format_is_depth_(f)) {
                    bits |= LNV_GPU_FORMAT_FEATURE_DEPTH_STENCIL | LNV_GPU_FORMAT_FEATURE_SAMPLED;
                    if (snap->caps.max_msaa_samples > 1u) bits |= LNV_GPU_FORMAT_FEATURE_MSAA;
                } else {
                    bits |= LNV_GPU_FORMAT_FEATURE_SAMPLED;
                    if (info->filterable) bits |= LNV_GPU_FORMAT_FEATURE_FILTERABLE;
                    if (info->renderable) bits |= LNV_GPU_FORMAT_FEATURE_RENDER_TARGET;
                    if (info->blendable) bits |= LNV_GPU_FORMAT_FEATURE_BLENDABLE;
                    if (dev->be->swapchain_create != NULL && lnv_gpu_swapchain_format_ok_(f)) {
                        bits |= LNV_GPU_FORMAT_FEATURE_SWAPCHAIN;
                    }
                    if (info->renderable && snap->caps.max_msaa_samples > 1u) {
                        bits |= LNV_GPU_FORMAT_FEATURE_MSAA;
                        if (!lnv_gpu_format_is_integer_(f) && (snap->caps.features & LNV_GPU_FEATURE_MSAA_RESOLVE)) {
                            bits |= LNV_GPU_FORMAT_FEATURE_MSAA_RESOLVE;
                        }
                    }
                    if (!info->srgb && info->renderable && (snap->caps.features & LNV_GPU_FEATURE_STORAGE_TEXTURES)) {
                        bits |= LNV_GPU_FORMAT_FEATURE_STORAGE;
                    }
                }
            }
            snap->format_features[f] = bits;
        }
    }
    /* Another thread may be reading any of them, so none is freed before the device. Nearly every recovery finds the device as it was: take the
     * one that says the same (KI-2306). What differs only in the bytes between the fields gets one of its own, which does no harm. */
    for (old = dev->caps_snapshots; old != NULL; old = old->prev) {
        if (memcmp(&old->caps, &snap->caps, sizeof(snap->caps)) == 0 &&
            memcmp(old->format_features, snap->format_features, sizeof(snap->format_features)) == 0) break;
    }
    if (old != NULL) {
        lnv_free(dev->allocator, snap, sizeof(LnvGpuCapsSnapshot_), LNV_ALIGNOF(LnvGpuCapsSnapshot_));
        snap = old;
    } else {
        snap->prev = dev->caps_snapshots;
        dev->caps_snapshots = snap;
    }
    lnv_atomic_store_ptr(&dev->caps_snapshot, snap, LNV_ORDER_RELEASE);
    dev->caps = snap->caps;
    return LNV_OK;
}

#define LNV_GPU_MAX_HANDLES (1u << 20)

LnvResult lnv_gpu_device_create_custom(LnvContext *ctx, const LnvGpuDeviceDesc *desc, const LnvGpuBackendInterface *backend,
                                       void *backend_self, LnvGpuDevice **out_device)
{
    LnvGpuDeviceDesc d;
    LnvGpuCaps caps;
    LnvGpuDevice *dev;
    const LnvAllocator *a;
    LnvResult r;
    uint32_t i;
    LNV_VERIFY_ARG(out_device != NULL);
    *out_device = NULL;
    LNV_VERIFY_ARG(ctx != NULL && backend != NULL);
    if (lnv_context_check_thread(ctx) != LNV_OK) {
        return lnv_context_fail(ctx, LNV_ERR_WRONG_THREAD, "lnv_gpu_device_create_custom: not the context's owner thread");
    }
    r = lnv_gpu_read_device_desc_(ctx, desc, &d);
    if (r != LNV_OK) return r;
    memset(&caps, 0, sizeof(caps));
    if (LNV_DESC_HAS(backend, LnvGpuBackendInterface, timing_read) && backend->caps != NULL) backend->caps(backend_self, &caps);
    r = lnv_gpu_check_backend_(ctx, backend, &caps);
    if (r != LNV_OK) return r;
    lnv_gpu_finalize_caps_(backend, &caps);

    a = lnv_context_allocator(ctx);
    dev = (LnvGpuDevice *)lnv_alloc(a, sizeof(LnvGpuDevice), LNV_ALIGNOF(LnvGpuDevice));
    if (dev == NULL) return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_gpu_device_create_custom: out of memory");
    memset(dev, 0, sizeof(*dev));
    dev->ctx = ctx;
    dev->allocator = a;
    dev->be = backend;
    dev->be_self = backend_self;
    r = lnv_gpu_publish_caps_snapshot_(dev, &caps);
    if (r != LNV_OK) {
        lnv_gpu_device_free_(dev);
        return lnv_context_fail(ctx, r, "lnv_gpu_device_create_custom: out of memory");
    }
    dev->frames_in_flight = d.frames_in_flight != 0 ? d.frames_in_flight : 2u;
    dev->ring_size = d.upload_ring_size != 0 ? (uint64_t)d.upload_ring_size : LNV_GPU_UPLOAD_DEFAULT_RING;

    r = lnv_handle_table_init(&dev->buffers, a, sizeof(LnvGpuBufferRec_), LNV_ALIGNOF(LnvGpuBufferRec_),
                              LNV_HANDLE_TAG_GPU_BUFFER, LNV_GPU_MAX_HANDLES);
    if (r == LNV_OK) {
        r = lnv_handle_table_init(&dev->textures, a, sizeof(LnvGpuTextureRec_), LNV_ALIGNOF(LnvGpuTextureRec_),
                                  LNV_HANDLE_TAG_GPU_TEXTURE, LNV_GPU_MAX_HANDLES);
    }
    if (r == LNV_OK) {
        r = lnv_handle_table_init(&dev->samplers, a, sizeof(LnvGpuSamplerRec_), LNV_ALIGNOF(LnvGpuSamplerRec_),
                                  LNV_HANDLE_TAG_GPU_SAMPLER, LNV_GPU_MAX_HANDLES);
    }
    if (r == LNV_OK) {
        r = lnv_handle_table_init(&dev->shaders, a, sizeof(LnvGpuShaderRec_), LNV_ALIGNOF(LnvGpuShaderRec_),
                                  LNV_HANDLE_TAG_GPU_SHADER, LNV_GPU_MAX_HANDLES);
    }
    if (r == LNV_OK) {
        r = lnv_handle_table_init(&dev->pipelines, a, sizeof(LnvGpuPipelineRec_), LNV_ALIGNOF(LnvGpuPipelineRec_),
                                  LNV_HANDLE_TAG_GPU_PIPELINE, LNV_GPU_MAX_HANDLES);
    }
    if (r == LNV_OK) {
        r = lnv_handle_table_init(&dev->compute_pipelines, a, sizeof(LnvGpuComputePipelineRec_),
                                  LNV_ALIGNOF(LnvGpuComputePipelineRec_), LNV_HANDLE_TAG_GPU_COMPUTE_PIPELINE,
                                  LNV_GPU_MAX_HANDLES);
    }
    if (r != LNV_OK) {
        lnv_gpu_device_free_(dev);
        return lnv_context_fail(ctx, r, "lnv_gpu_device_create_custom: %s", lnv_result_description(r));
    }
    for (i = 0; i < LNV_GPU_MAX_FRAMES_IN_FLIGHT; ++i) {
        lnv_vec_init(&dev->slots[i].chunks, a, sizeof(LnvGpuUploadChunk_), LNV_ALIGNOF(LnvGpuUploadChunk_));
        dev->slots[i].next_capacity = dev->ring_size;
    }
    for (i = 0; i < LNV_GPU_MAX_COMMAND_BUFFERS; ++i) {
        dev->cmd_pool[i].device = dev;
        lnv_vec_init(&dev->cmd_pool[i].cmds, a, sizeof(LnvGpuCmd), LNV_ALIGNOF(LnvGpuCmd));
        lnv_vec_init(&dev->cmd_pool[i].readback_writes, a, sizeof(LnvGpuBuffer), LNV_ALIGNOF(LnvGpuBuffer));
        lnv_gpu_cmd_reset_(&dev->cmd_pool[i]);
    }
    lnv_vec_init(&dev->retired, a, sizeof(LnvGpuRetired_), LNV_ALIGNOF(LnvGpuRetired_));
    lnv_vec_init(&dev->pending, a, sizeof(LnvGpuCmd), LNV_ALIGNOF(LnvGpuCmd));
    lnv_vec_init(&dev->scratch, a, sizeof(LnvGpuCmd), LNV_ALIGNOF(LnvGpuCmd));
    lnv_arena_init(&dev->frame_arena, a, 16u << 10, 0);

    /* Counters are optional: a full counter table must not prevent creating a device. */
    (void)lnv_diag_counter_register(ctx, "gpu.draw_calls", LNV_DIAG_CUMULATIVE, &dev->diag_draws);
    (void)lnv_diag_counter_register(ctx, "gpu.submits", LNV_DIAG_CUMULATIVE, &dev->diag_submits);
    (void)lnv_diag_counter_register(ctx, "gpu.upload_bytes", LNV_DIAG_CUMULATIVE, &dev->diag_upload_bytes);

    lnv_context_object_created(ctx);
    *out_device = dev;
    return LNV_OK;
}

void lnv_gpu_device_destroy(LnvGpuDevice *device)
{
    LnvContext *ctx;
    uint32_t i;
    if (device == NULL) return;
    ctx = device->ctx;
    if (device->in_frame) {
        for (i = 0; i < LNV_GPU_MAX_COMMAND_BUFFERS; ++i) {
            if (device->cmd_pool[i].in_use) {
                device->cmd_pool[i].in_use = false;
                lnv_gpu_cmd_reset_(&device->cmd_pool[i]);
            }
        }
        lnv_vec_clear(&device->pending);
        if (!lnv_gpu_lost_(device)) {
            LnvGpuTimingSlot_ *tslot = &device->timing_slots[device->frame % device->frames_in_flight];
            if (device->frame_timing_active && tslot->executed && device->be->timing_end_frame != NULL) {
                (void)device->be->timing_end_frame(device->be_self, device->frame);
            }
            lnv_gpu_backend_begin_(device);
            (void)lnv_gpu_backend_result_(device, device->be->end_frame(device->be_self, device->frame), "end frame");
        }
        device->last_ended = device->frame;
        device->in_frame = false;
        device->frame_timing_active = false;
    }
    if (!lnv_gpu_lost_(device) && device->last_ended != 0) {
        /* Host-reported completion cannot be waited for: the host must be idle (05-context §4.1). */
        (void)lnv_gpu_wait_frame_(device, device->last_ended);
    }
    device->completed = device->last_ended;
    lnv_gpu_collect_(device);
    lnv_gpu_timing_release_(device);

    while (device->swapchains != NULL) {
        LNV_LOG_ERRORF(ctx, "gpu", "leak: swapchain '%s' was not destroyed before its device", device->swapchains->name);
        lnv_gpu_swapchain_destroy(device->swapchains);
    }
    lnv_gpu_resources_release_all_(device);
    lnv_gpu_upload_release_all_(device);
    lnv_gpu_collect_(device);
    LNV_ASSERT(device->retired.count == 0);
    device->be->destroy(device->be_self);
    lnv_gpu_device_free_(device);
    lnv_context_object_destroyed(ctx);
}

LNV_STATIC_ASSERT(LNV_GPU_CAPS_SIZE_1_0 <= sizeof(LnvGpuCaps),
                  "LNV_GPU_CAPS_SIZE_1_0 must never exceed sizeof(LnvGpuCaps)");
/* 1.0 baseline check only: remove if 1.1+ appends fields; NEVER modify LNV_GPU_CAPS_SIZE_1_0. */
LNV_STATIC_ASSERT(sizeof(LnvGpuCaps) - LNV_GPU_CAPS_SIZE_1_0 < LNV_ALIGNOF(LnvGpuCaps),
                  "1.0 baseline LnvGpuCaps size mismatch");

LnvResult lnv_gpu_device_caps(const LnvGpuDevice *device, LnvGpuCaps *out_caps)
{
    const LnvGpuCapsSnapshot_ *snap;
    LnvGpuCaps full;
    uint32_t n;
    if (device == NULL || out_caps == NULL || out_caps->size < LNV_GPU_CAPS_SIZE_1_0) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    snap = (const LnvGpuCapsSnapshot_ *)lnv_atomic_load_ptr(&device->caps_snapshot, LNV_ORDER_ACQUIRE);
    full = snap->caps;
    n = out_caps->size < (uint32_t)sizeof(full) ? out_caps->size : (uint32_t)sizeof(full);
    full.size = n;
    memcpy(out_caps, &full, n);
    return LNV_OK;
}

LnvGpuFormatFeatures lnv_gpu_device_format_features(const LnvGpuDevice *device, LnvGpuFormat format)
{
    const LnvGpuCapsSnapshot_ *snap;
    if (device == NULL || format == LNV_GPU_FORMAT_UNDEFINED || format >= LNV_GPU_FORMAT_COUNT_) return 0u;
    snap = (const LnvGpuCapsSnapshot_ *)lnv_atomic_load_ptr(&device->caps_snapshot, LNV_ORDER_ACQUIRE);
    return snap->format_features[format];
}

LnvGpuBackend lnv_gpu_device_backend(const LnvGpuDevice *device)
{
    const LnvGpuCapsSnapshot_ *snap;
    if (device == NULL) return LNV_GPU_BACKEND_AUTO;
    snap = (const LnvGpuCapsSnapshot_ *)lnv_atomic_load_ptr(&device->caps_snapshot, LNV_ORDER_ACQUIRE);
    return snap->caps.backend;
}

LnvContext *lnv_gpu_device_context(const LnvGpuDevice *device)
{
    return device != NULL ? device->ctx : NULL;
}

bool lnv_gpu_device_is_lost(const LnvGpuDevice *device)
{
    return device != NULL && lnv_gpu_lost_(device);
}

uint64_t lnv_gpu_current_frame(const LnvGpuDevice *device)
{
    if (device == NULL || lnv_context_check_thread(device->ctx) != LNV_OK || !device->in_frame) return 0u;
    return device->frame;
}

uint64_t lnv_gpu_completed_frame(LnvGpuDevice *device)
{
    if (device == NULL || lnv_context_check_thread(device->ctx) != LNV_OK) return 0u;
    lnv_gpu_update_completed_(device);
    return device->completed;
}

LnvResult lnv_gpu_device_simulate_loss(LnvGpuDevice *device)
{
    static const char fn[] = "lnv_gpu_device_simulate_loss";
    LNV_VERIFY_ARG(device != NULL);
    if (lnv_context_check_thread(device->ctx) != LNV_OK) {
        return lnv_gpu_fail_(device, LNV_ERR_WRONG_THREAD, "%s: called from a thread that does not own the device", fn);
    }
    if (device->in_frame) {
        return lnv_gpu_fail_(device, LNV_ERR_PRECONDITION, "%s: frame %llu is still open; call lnv_gpu_end_frame first", fn,
                             (unsigned long long)device->frame);
    }
    if (lnv_gpu_lost_(device)) return LNV_OK;
    /* Unlike a real loss the device still works: let the GPU finish, so that releasing the natives
     * later cannot free objects it still uses (host-reported completion: the host must be idle). */
    if (device->last_ended != 0) (void)lnv_gpu_wait_frame_(device, device->last_ended);
    lnv_gpu_set_lost_(device, true);
    memset(device->timing_slots, 0, sizeof(device->timing_slots));
    memset(device->timing_history, 0, sizeof(device->timing_history));
    LNV_LOG_INFOF(device->ctx, "gpu", "device loss simulated (lnv_gpu_device_simulate_loss)");
    return LNV_OK;
}

/* ==== GPU timing (RFC-0005) =================================================================================== */

LnvResult lnv_gpu_set_timing(LnvGpuDevice *device, bool enabled)
{
    static const char fn[] = "lnv_gpu_set_timing";
    LnvResult r;
    LNV_VERIFY_ARG(device != NULL);
    r = lnv_gpu_enter_(device, fn);
    if (r != LNV_OK) return r;
    if (enabled) {
        if ((device->caps.features & LNV_GPU_FEAT_FRAME_TIMING) == 0u || device->be->timing_create == NULL) {
            return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: this device cannot time frames", fn);
        }
        if (!device->timing_allocated) {
            lnv_gpu_backend_begin_(device);
            r = device->be->timing_create(device->be_self, LNV_GPU_MAX_TIMESTAMPS);
            if (r != LNV_OK) return lnv_gpu_backend_result_(device, r, fn);
            device->timing_allocated = true;
        }
        device->timing_enabled = true;
    } else {
        device->timing_enabled = false;
    }
    return LNV_OK;
}

LnvResult lnv_gpu_frame_timing(LnvGpuDevice *device, uint64_t frame, LnvGpuFrameTiming *out, LnvGpuTimingScope *scopes,
                               uint32_t scope_capacity)
{
    static const char fn[] = "lnv_gpu_frame_timing";
    const LnvGpuTimingHistory_ *h;
    uint32_t i, copy_count;
    if (out != NULL) memset(out, 0, sizeof(*out));
    LNV_VERIFY_ARG(device != NULL && out != NULL);
    if (lnv_context_check_thread(device->ctx) != LNV_OK) {
        return lnv_gpu_fail_(device, LNV_ERR_WRONG_THREAD, "%s: called from a thread that does not own the device", fn);
    }
    if (scope_capacity != 0 && scopes == NULL) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: scopes is NULL with scope_capacity %u", fn,
                             (unsigned)scope_capacity);
    }
    if (frame == 0 || frame > device->frame) return LNV_ERR_NOT_FOUND;
    lnv_gpu_timing_harvest_(device);
    if (lnv_gpu_lost_(device)) return LNV_ERR_NOT_FOUND;
    if (frame > device->completed) {
        const LnvGpuTimingSlot_ *slot = &device->timing_slots[frame % device->frames_in_flight];
        if (slot->frame == frame && slot->active) return LNV_ERR_BUSY;
        return LNV_ERR_NOT_FOUND;
    }
    if (device->completed >= LNV_GPU_TIMING_HISTORY && frame <= device->completed - LNV_GPU_TIMING_HISTORY) {
        return LNV_ERR_NOT_FOUND;
    }
    h = &device->timing_history[frame % LNV_GPU_TIMING_HISTORY];
    if (h->frame != frame || !h->valid) return LNV_ERR_NOT_FOUND;
    *out = h->result;
    copy_count = h->result.scope_count < scope_capacity ? h->result.scope_count : scope_capacity;
    for (i = 0; i < copy_count; ++i) scopes[i] = h->scopes[i];
    return LNV_OK;
}

/* ==== Frames ================================================================================================ */

LnvResult lnv_gpu_begin_frame(LnvGpuDevice *device, LnvGpuFrameInfo *out_info)
{
    uint64_t next;
    LnvResult r;
    if (out_info != NULL) memset(out_info, 0, sizeof(*out_info));
    LNV_VERIFY_ARG(device != NULL);
    r = lnv_gpu_enter_(device, "lnv_gpu_begin_frame");
    if (r != LNV_OK) return r;
    if (device->in_frame) {
        return lnv_gpu_fail_(device, LNV_ERR_PRECONDITION, "lnv_gpu_begin_frame: frame %llu is still open",
                             (unsigned long long)device->frame);
    }
    next = device->frame + 1u;
    if (next > device->frames_in_flight) {
        uint64_t oldest = next - device->frames_in_flight;
        r = lnv_gpu_wait_frame_(device, oldest);
        if (r == LNV_ERR_BUSY) {
            return lnv_gpu_fail_(device, LNV_ERR_BUSY,
                                 "lnv_gpu_begin_frame: frame %llu has not been reported complete (lnv_gpu_frame_completed)",
                                 (unsigned long long)oldest);
        }
        if (r != LNV_OK) return r;
        if (lnv_gpu_lost_(device)) return lnv_gpu_fail_(device, LNV_ERR_DEVICE_LOST, "lnv_gpu_begin_frame: the device is lost");
    }
    lnv_gpu_collect_(device);
    lnv_gpu_upload_reset_slot_(device, &device->slots[next % device->frames_in_flight]);
    lnv_arena_reset(&device->frame_arena);
    device->frame = next;
    device->in_frame = true;
    device->frame_timing_active = device->timing_enabled && device->timing_allocated;
    {
        LnvGpuTimingSlot_ *tslot = &device->timing_slots[next % device->frames_in_flight];
        tslot->frame = next;
        tslot->active = device->frame_timing_active;
        tslot->executed = false;
        tslot->scope_count = 0;
        tslot->dropped_scopes = 0;
    }
    if (out_info != NULL) {
        out_info->frame = next;
        out_info->completed_frame = device->completed;
    }
    return LNV_OK;
}

static LnvResult lnv_gpu_execute_(LnvGpuDevice *dev, const LnvGpuCmd *cmds, size_t count)
{
    if (dev->frame_timing_active) {
        LnvGpuTimingSlot_ *tslot = &dev->timing_slots[dev->frame % dev->frames_in_flight];
        if (!tslot->executed) {
            LnvResult tr;
            lnv_gpu_backend_begin_(dev);
            tr = lnv_gpu_backend_result_(dev, dev->be->timing_begin_frame(dev->be_self, dev->frame), "timing_begin_frame");
            if (tr != LNV_OK) return tr;
            tslot->executed = true;
        }
    }
    lnv_gpu_upload_flush_(dev);
    lnv_gpu_backend_begin_(dev);
    return lnv_gpu_backend_result_(dev, dev->be->execute(dev->be_self, dev->frame, cmds, count), "execute");
}

LnvResult lnv_gpu_end_frame(LnvGpuDevice *device)
{
    uint32_t i, discarded = 0;
    LnvResult r = LNV_OK;
    LNV_VERIFY_ARG(device != NULL);
    if (lnv_context_check_thread(device->ctx) != LNV_OK) {
        return lnv_gpu_fail_(device, LNV_ERR_WRONG_THREAD, "lnv_gpu_end_frame: called from a thread that does not own the device");
    }
    if (!device->in_frame) return lnv_gpu_fail_(device, LNV_ERR_PRECONDITION, "lnv_gpu_end_frame: no open frame");
    for (i = 0; i < LNV_GPU_MAX_COMMAND_BUFFERS; ++i) {
        if (device->cmd_pool[i].in_use) {
            device->cmd_pool[i].in_use = false;
            lnv_gpu_cmd_reset_(&device->cmd_pool[i]);
            discarded++;
        }
    }
    if (!lnv_gpu_lost_(device) && device->pending.count != 0) {   /* updates with no later submit in this frame */
        r = lnv_gpu_execute_(device, (const LnvGpuCmd *)device->pending.data, device->pending.count);
    }
    lnv_vec_clear(&device->pending);
    if (!lnv_gpu_lost_(device)) {
        LnvGpuTimingSlot_ *tslot = &device->timing_slots[device->frame % device->frames_in_flight];
        LnvResult e;
        if (device->frame_timing_active && tslot->executed) {
            if (r == LNV_OK) lnv_gpu_backend_begin_(device);
            e = lnv_gpu_backend_result_(device, device->be->timing_end_frame(device->be_self, device->frame), "timing_end_frame");
            if (r == LNV_OK) r = e;
        }
        if (!lnv_gpu_lost_(device)) {
            if (r == LNV_OK) lnv_gpu_backend_begin_(device);   /* keep an earlier execute error's message */
            e = lnv_gpu_backend_result_(device, device->be->end_frame(device->be_self, device->frame), "end frame");
            if (r == LNV_OK) r = e;
        }
    }
    lnv_gpu_upload_invalidate_slot_handles_(device, &device->slots[device->frame % device->frames_in_flight]);
    device->last_ended = device->frame;
    device->in_frame = false;
    device->frame_timing_active = false;
    if (lnv_gpu_lost_(device)) return lnv_gpu_fail_(device, LNV_ERR_DEVICE_LOST, "lnv_gpu_end_frame: the device is lost");
    if (discarded != 0 && r == LNV_OK) {
        r = lnv_gpu_fail_(device, LNV_ERR_PRECONDITION, "lnv_gpu_end_frame: %u command buffer(s) were not submitted and were discarded",
                          (unsigned)discarded);
    }
    return r;
}

void lnv_gpu_frame_completed(LnvGpuDevice *device, uint64_t frame)
{
    LNV_VERIFY_ARG_VOID(device != NULL);
    if (lnv_context_check_thread(device->ctx) != LNV_OK) return;
    if (frame > device->last_ended || frame <= device->host_completed) return;
    device->host_completed = frame;
    lnv_gpu_collect_(device);
}

LnvResult lnv_gpu_wait_idle(LnvGpuDevice *device)
{
    LnvResult r;
    LNV_VERIFY_ARG(device != NULL);
    r = lnv_gpu_enter_(device, "lnv_gpu_wait_idle");
    if (r != LNV_OK) return r;
    if (device->last_ended == 0) return LNV_OK;
    r = lnv_gpu_wait_frame_(device, device->last_ended);
    if (r == LNV_ERR_BUSY) {
        return lnv_gpu_fail_(device, LNV_ERR_BUSY, "lnv_gpu_wait_idle: completion is reported by the host and frame %llu is not",
                             (unsigned long long)device->last_ended);
    }
    if (r != LNV_OK) return r;
    lnv_gpu_collect_(device);
    return LNV_OK;
}

/* ==== Submission ============================================================================================== */

LnvResult lnv_gpu_submit(LnvGpuDevice *device, LnvGpuCommandBuffer *cmd)
{
    LnvResult r;
    LNV_VERIFY_ARG(device != NULL && cmd != NULL);
    LNV_VERIFY_ARG(cmd->device == device && cmd->in_use);
    r = lnv_gpu_enter_(device, "lnv_gpu_submit");
    if (r == LNV_OK && cmd->error == LNV_OK && cmd->in_pass) {
        r = lnv_gpu_fail_(device, LNV_ERR_PRECONDITION, "lnv_gpu_submit: the render pass was not ended");
    }
    if (r == LNV_OK && cmd->error == LNV_OK && cmd->in_compute) {
        r = lnv_gpu_fail_(device, LNV_ERR_PRECONDITION, "lnv_gpu_submit: the compute pass was not ended");
    }
    if (r == LNV_OK && cmd->error == LNV_OK && cmd->timing_depth != 0) {
        r = lnv_gpu_fail_(device, LNV_ERR_PRECONDITION, "lnv_gpu_submit: a timing scope was not ended");
    }
    if (r == LNV_OK && cmd->error != LNV_OK) r = cmd->error;   /* message recorded when the error happened */
    if (r == LNV_OK) {
        uint32_t scope_map[LNV_GPU_MAX_TIMING_SCOPES];
        LnvGpuTimingSlot_ *tslot = &device->timing_slots[device->frame % device->frames_in_flight];
        uint32_t prev_scope_count = tslot->scope_count;
        uint32_t prev_dropped = tslot->dropped_scopes;
        uint32_t s;
        size_t ci;
        if (device->frame_timing_active) {
            for (s = 0; s < cmd->timing_scope_count; ++s) {
                if (tslot->scope_count < LNV_GPU_MAX_TIMING_SCOPES) {
                    uint32_t gidx = tslot->scope_count++;
                    tslot->scopes[gidx] = cmd->timing_scopes[s];
                    scope_map[s] = 2u + 2u * gidx;
                } else {
                    tslot->dropped_scopes++;
                    scope_map[s] = UINT32_MAX;
                }
            }
            tslot->dropped_scopes += cmd->timing_dropped;
        }
        lnv_vec_clear(&device->scratch);
        if (lnv_vec_push_n(&device->scratch, device->pending.data, device->pending.count) != LNV_OK) {
            r = lnv_gpu_fail_(device, LNV_ERR_OUT_OF_MEMORY, "lnv_gpu_submit: out of memory");
        }
        if (r == LNV_OK && cmd->timing_scope_count == 0) {
            if (lnv_vec_push_n(&device->scratch, cmd->cmds.data, cmd->cmds.count) != LNV_OK) {
                r = lnv_gpu_fail_(device, LNV_ERR_OUT_OF_MEMORY, "lnv_gpu_submit: out of memory");
            }
        } else if (r == LNV_OK) {
            for (ci = 0; ci < cmd->cmds.count; ++ci) {
                LnvGpuCmd c = *LNV_VEC_AT(&cmd->cmds, LnvGpuCmd, ci);
                if (c.type == LNV_GPU_CMD_TIMESTAMP) {
                    uint32_t local_s = c.u.timestamp.index / 2u;
                    uint32_t is_end = c.u.timestamp.index & 1u;
                    if (!device->frame_timing_active || local_s >= cmd->timing_scope_count ||
                        scope_map[local_s] == UINT32_MAX) {
                        continue;
                    }
                    c.u.timestamp.index = scope_map[local_s] + is_end;
                }
                if (lnv_vec_push(&device->scratch, &c) != LNV_OK) {
                    r = lnv_gpu_fail_(device, LNV_ERR_OUT_OF_MEMORY, "lnv_gpu_submit: out of memory");
                    break;
                }
            }
        }
        if (r == LNV_OK) {
            r = lnv_gpu_execute_(device, (const LnvGpuCmd *)device->scratch.data, device->scratch.count);
            if (r == LNV_OK || r == LNV_ERR_DEVICE_LOST) {
                lnv_vec_clear(&device->pending);
            }
            if (r == LNV_OK) {
                size_t ri;
                for (ri = 0; ri < cmd->readback_writes.count; ++ri) {
                    LnvGpuBuffer rb_h = *LNV_VEC_AT(&cmd->readback_writes, LnvGpuBuffer, ri);
                    LnvGpuBufferRec_ *rb_rec = lnv_gpu_buffer_rec_(device, rb_h);
                    if (rb_rec != NULL) rb_rec->last_write_frame = device->frame;
                }
                if (device->diag_submits != 0) lnv_diag_counter_add(device->ctx, device->diag_submits, 1);
                if (device->diag_draws != 0 && cmd->draws != 0) lnv_diag_counter_add(device->ctx, device->diag_draws, cmd->draws);
            }
        }
        if (r != LNV_OK) {
            tslot->scope_count = prev_scope_count;
            tslot->dropped_scopes = prev_dropped;
        }
    }
    cmd->in_use = false;
    lnv_gpu_cmd_reset_(cmd);
    return r;
}
