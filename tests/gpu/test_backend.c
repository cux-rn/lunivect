/*
 * Lunivect tests - CPU backend for the GPU common layer (see test_backend.h).
 * SPDX-License-Identifier: MIT
 */
#include "test_backend.h"

#include <stdlib.h>
#include <string.h>

const uint32_t tb_spirv_stub[5] = {0x07230203u, 0x00010000u, 0u, 1u, 0u};

TbObject *tb_obj(TestBackend *tb, LnvGpuNative native)
{
    if (native == 0 || native > tb->count) return NULL;
    return &tb->objects[native - 1u];
}

/* Returns the new object (NULL on out of memory); its native is the new tb->count. */
static TbObject *tb_new_(TestBackend *tb, LnvGpuObjectType type, LnvGpuNative *out_native)
{
    TbObject *o;
    if (!tb->device_alive) tb->created_while_released++;
    if (tb->count == tb->capacity) {
        uint32_t cap = tb->capacity ? tb->capacity * 2u : 64u;
        TbObject *n = (TbObject *)realloc(tb->objects, cap * sizeof(TbObject));
        if (n == NULL) return NULL;
        tb->objects = n;
        tb->capacity = cap;
    }
    o = &tb->objects[tb->count++];
    memset(o, 0, sizeof(*o));
    o->type = type;
    o->alive = true;
    tb->live[type]++;
    *out_native = (LnvGpuNative)tb->count;
    return o;
}

/* Natives are never reused, so a destroyed object stays recognizable. */
static void tb_destroy_(TestBackend *tb, LnvGpuNative native, LnvGpuObjectType type)
{
    TbObject *o = tb_obj(tb, native);
    if (o == NULL || o->type != type || !o->alive) {
        tb->double_destroys++;
        return;
    }
    if (o->last_use_frame > tb->completed && !tb->gpu_lost) tb->premature_destroys++;
    o->alive = false;
    free(o->data);
    o->data = NULL;
    tb->live[type]--;
}

/* Note a use by frame `frame`; count uses of destroyed objects. */
static TbObject *tb_use_(TestBackend *tb, LnvGpuNative native, uint64_t frame)
{
    TbObject *o = tb_obj(tb, native);
    if (o == NULL || !o->alive) {
        tb->use_after_free++;
        return NULL;
    }
    if (frame > o->last_use_frame) o->last_use_frame = frame;
    return o;
}

static TestBackend *tb_(void *self) { return (TestBackend *)self; }

static void tb_destroy(void *self) { tb_(self)->destroyed = true; }
static void tb_caps(void *self, LnvGpuCaps *out) { *out = tb_(self)->caps; }

static LnvResult tb_take_create_result_(TestBackend *tb)
{
    LnvResult r = tb->next_create_result;
    tb->next_create_result = LNV_OK;
    return r;
}

static LnvResult tb_buffer_create(void *self, const LnvGpuBufferDesc *desc, const void *initial, LnvGpuNative *out)
{
    TestBackend *tb = tb_(self);
    LnvResult r = tb_take_create_result_(tb);
    LnvGpuNative n = 0;
    TbObject *o;
    if (r != LNV_OK) return r;
    o = tb_new_(tb, LNV_GPU_OBJECT_BUFFER, &n);
    if (o == NULL) return LNV_ERR_OUT_OF_MEMORY;
    o->size = desc->byte_size;
    o->data = (unsigned char *)calloc(1, (size_t)desc->byte_size);
    if (initial != NULL && o->data != NULL) memcpy(o->data, initial, (size_t)desc->byte_size);
    *out = n;
    return LNV_OK;
}

static LnvResult tb_upload_create(void *self, uint64_t size, LnvGpuNative *out, void **out_mapped)
{
    TestBackend *tb = tb_(self);
    LnvGpuNative n = 0;
    TbObject *o = tb_new_(tb, LNV_GPU_OBJECT_BUFFER, &n);
    if (o == NULL) return LNV_ERR_OUT_OF_MEMORY;
    o->size = size;
    o->data = (unsigned char *)calloc(1, (size_t)size);
    if (o->data == NULL) return LNV_ERR_OUT_OF_MEMORY;
    *out = n;
    *out_mapped = o->data;
    return LNV_OK;
}

static void tb_buffer_destroy(void *self, LnvGpuNative n) { tb_destroy_(tb_(self), n, LNV_GPU_OBJECT_BUFFER); }

static void tb_upload_flush(void *self, LnvGpuNative n, uint64_t offset, uint64_t size)
{
    (void)n;
    (void)offset;
    (void)size;
    tb_(self)->flushes++;
}

static LnvResult tb_buffer_read(void *self, LnvGpuNative n, uint64_t offset, void *dst, uint64_t size)
{
    TbObject *o = tb_obj(tb_(self), n);
    if (o == NULL || !o->alive || o->data == NULL) return LNV_ERR_INVALID_DATA;
    memcpy(dst, o->data + offset, (size_t)size);
    return LNV_OK;
}

static TbObject *tb_texture_new_(TestBackend *tb, LnvGpuFormat format, uint32_t w, uint32_t h, LnvGpuNative *out_native)
{
    const LnvGpuFormatInfo *info = lnv_gpu_format_info(format);
    TbObject *o;
    if (info == NULL) return NULL;
    o = tb_new_(tb, LNV_GPU_OBJECT_TEXTURE, out_native);
    if (o == NULL) return NULL;
    o->format = format;
    o->width = w;
    o->height = h;
    o->bpp = info->bytes_per_pixel;
    o->size = (uint64_t)w * h * o->bpp;
    o->data = (unsigned char *)calloc(1, (size_t)o->size);
    return o;
}

static LnvResult tb_texture_create(void *self, const LnvGpuTextureDesc *desc, const LnvGpuTextureData *initial,
                                   LnvGpuNative *out)
{
    TestBackend *tb = tb_(self);
    LnvResult r = tb_take_create_result_(tb);
    LnvGpuNative n = 0;
    TbObject *o;
    uint32_t y;
    if (r != LNV_OK) return r;
    o = tb_texture_new_(tb, desc->format, desc->width, desc->height, &n);
    if (o == NULL) return LNV_ERR_OUT_OF_MEMORY;
    if (initial != NULL && o->data != NULL) {
        for (y = 0; y < o->height; ++y) {
            memcpy(o->data + (size_t)y * o->width * o->bpp, (const unsigned char *)initial->data + (size_t)y * initial->row_pitch,
                   (size_t)o->width * o->bpp);
        }
    }
    *out = n;
    return LNV_OK;
}

static void tb_texture_destroy(void *self, LnvGpuNative n) { tb_destroy_(tb_(self), n, LNV_GPU_OBJECT_TEXTURE); }

static LnvResult tb_simple_create_(TestBackend *tb, LnvGpuObjectType type, LnvGpuNative *out)
{
    LnvResult r = tb_take_create_result_(tb);
    if (r != LNV_OK) return r;
    return tb_new_(tb, type, out) != NULL ? LNV_OK : LNV_ERR_OUT_OF_MEMORY;
}

static LnvResult tb_sampler_create(void *self, const LnvGpuSamplerDesc *desc, LnvGpuNative *out)
{
    tb_(self)->last_sampler_max_anisotropy = desc->max_anisotropy;
    tb_(self)->last_sampler_compare = desc->compare;
    return tb_simple_create_(tb_(self), LNV_GPU_OBJECT_SAMPLER, out);
}
static void tb_sampler_destroy(void *self, LnvGpuNative n) { tb_destroy_(tb_(self), n, LNV_GPU_OBJECT_SAMPLER); }
static LnvResult tb_shader_create(void *self, const LnvGpuShaderDesc *desc, LnvGpuNative *out)
{
    (void)desc;
    return tb_simple_create_(tb_(self), LNV_GPU_OBJECT_SHADER, out);
}
static void tb_shader_destroy(void *self, LnvGpuNative n) { tb_destroy_(tb_(self), n, LNV_GPU_OBJECT_SHADER); }
static LnvResult tb_pipeline_create(void *self, const LnvGpuPipelineDesc *desc, LnvGpuNative vs, LnvGpuNative fs,
                                    LnvGpuNative *out)
{
    TestBackend *tb = tb_(self);
    const TbObject *v = tb_obj(tb, vs), *f = fs != 0 ? tb_obj(tb, fs) : NULL;
    (void)desc;
    if (v == NULL || !v->alive || (fs != 0 && (f == NULL || !f->alive))) tb->use_after_free++;
    return tb_simple_create_(tb, LNV_GPU_OBJECT_PIPELINE, out);
}
static void tb_pipeline_destroy(void *self, LnvGpuNative n) { tb_destroy_(tb_(self), n, LNV_GPU_OBJECT_PIPELINE); }
static LnvResult tb_compute_pipeline_create(void *self, const LnvGpuComputePipelineDesc *desc, LnvGpuNative cs,
                                            LnvGpuNative *out)
{
    TestBackend *tb = tb_(self);
    const TbObject *c = tb_obj(tb, cs);
    (void)desc;
    if (c == NULL || !c->alive) tb->use_after_free++;
    return tb_simple_create_(tb, LNV_GPU_OBJECT_COMPUTE_PIPELINE, out);
}
static void tb_compute_pipeline_destroy(void *self, LnvGpuNative n)
{
    tb_destroy_(tb_(self), n, LNV_GPU_OBJECT_COMPUTE_PIPELINE);
}

static void tb_set_debug_name(void *self, LnvGpuObjectType type, LnvGpuNative n, const char *name)
{
    TbObject *o = tb_obj(tb_(self), n);
    size_t len = strlen(name);
    (void)type;
    if (o == NULL) return;
    if (len >= sizeof(o->name)) len = sizeof(o->name) - 1u;
    memcpy(o->name, name, len);
    o->name[len] = '\0';
}

/* ---- timeline ------------------------------------------------------------------------------ */

static void tb_queue_(TestBackend *tb, uint64_t frame, const LnvGpuCmd *c)
{
    TbPendingOp *op;
    if (tb->op_count == tb->op_capacity) {
        size_t cap = tb->op_capacity ? tb->op_capacity * 2u : 64u;
        TbPendingOp *n = (TbPendingOp *)realloc(tb->ops, cap * sizeof(TbPendingOp));
        if (n == NULL) return;
        tb->ops = n;
        tb->op_capacity = cap;
    }
    op = &tb->ops[tb->op_count++];
    memset(op, 0, sizeof(*op));
    op->frame = frame;
    op->cmd = *c;
    if (c->type == LNV_GPU_CMD_BEGIN_PASS) {
        if (c->u.begin_pass.count != 0u) {
            memcpy(op->atts, c->u.begin_pass.attachments, c->u.begin_pass.count * sizeof(LnvGpuPassAttachment));
        }
        op->cmd.u.begin_pass.attachments = NULL;
        op->cmd.u.begin_pass.depth = NULL;
    } else if (c->type == LNV_GPU_CMD_COPY_TEXTURE) {
        op->copy_tex = *c->u.copy_tex_to_tex;
        op->cmd.u.copy_tex_to_tex = NULL;
    }
}

static unsigned char tb_unorm8_(float v)
{
    if (!(v > 0.0f)) return 0;
    if (v >= 1.0f) return 255;
    return (unsigned char)(v * 255.0f + 0.5f);
}

static void tb_run_(TestBackend *tb, TbPendingOp *op)
{
    const LnvGpuCmd *c = &op->cmd;
    uint32_t i, x, y;
    switch (c->type) {
    case LNV_GPU_CMD_BEGIN_PASS:
        for (i = 0; i < c->u.begin_pass.count; ++i) {
            TbObject *t = tb_use_(tb, op->atts[i].texture, op->frame);
            unsigned char px[4];
            if (t == NULL || op->atts[i].load != LNV_GPU_LOAD_CLEAR || t->bpp != 4u || t->data == NULL) continue;
            px[0] = tb_unorm8_(op->atts[i].clear[0]);
            px[1] = tb_unorm8_(op->atts[i].clear[1]);
            px[2] = tb_unorm8_(op->atts[i].clear[2]);
            px[3] = tb_unorm8_(op->atts[i].clear[3]);
            if (t->format == LNV_GPU_FORMAT_BGRA8_UNORM || t->format == LNV_GPU_FORMAT_BGRA8_UNORM_SRGB) {
                unsigned char tmp = px[0];
                px[0] = px[2];
                px[2] = tmp;
            }
            for (x = 0; x < t->width * t->height; ++x) memcpy(t->data + (size_t)x * 4u, px, 4);
        }
        break;
    case LNV_GPU_CMD_COPY_BUFFER: {
        TbObject *s = tb_use_(tb, c->u.copy_buffer.src, op->frame);
        TbObject *d = tb_use_(tb, c->u.copy_buffer.dst, op->frame);
        if (s != NULL && d != NULL && s->data != NULL && d->data != NULL) {
            memcpy(d->data + c->u.copy_buffer.dst_offset, s->data + c->u.copy_buffer.src_offset, (size_t)c->u.copy_buffer.size);
        }
        break;
    }
    case LNV_GPU_CMD_COPY_BUFFER_TO_TEXTURE:
    case LNV_GPU_CMD_COPY_TEXTURE_TO_BUFFER: {
        TbObject *b = tb_use_(tb, c->u.copy_texture.buffer, op->frame);
        TbObject *t = tb_use_(tb, c->u.copy_texture.texture, op->frame);
        const LnvGpuTextureRegion *r = &c->u.copy_texture.region;
        if (b == NULL || t == NULL || b->data == NULL || t->data == NULL || r->mip != 0) break;   /* mip 0 only */
        for (y = 0; y < r->height; ++y) {
            unsigned char *tex = t->data + ((size_t)(r->y + y) * t->width + r->x) * t->bpp;
            unsigned char *buf = b->data + c->u.copy_texture.buffer_offset + (size_t)y * c->u.copy_texture.row_pitch;
            if (c->type == LNV_GPU_CMD_COPY_BUFFER_TO_TEXTURE) memcpy(tex, buf, (size_t)r->width * t->bpp);
            else memcpy(buf, tex, (size_t)r->width * t->bpp);
        }
        break;
    }
    case LNV_GPU_CMD_COPY_TEXTURE: {
        TbObject *s = tb_use_(tb, op->copy_tex.src, op->frame);
        TbObject *d = tb_use_(tb, op->copy_tex.dst, op->frame);
        const LnvGpuTextureRegion *sr = &op->copy_tex.src_region;
        const LnvGpuTextureRegion *dr = &op->copy_tex.dst_region;
        if (s == NULL || d == NULL || s->data == NULL || d->data == NULL || sr->mip != 0 || dr->mip != 0) break;
        for (y = 0; y < sr->height; ++y) {
            const unsigned char *sp = s->data + ((size_t)(sr->y + y) * s->width + sr->x) * s->bpp;
            unsigned char *dp = d->data + ((size_t)(dr->y + y) * d->width + dr->x) * d->bpp;
            memmove(dp, sp, (size_t)sr->width * s->bpp);
        }
        break;
    }
    default: break;
    }
}

void tb_complete(TestBackend *tb, uint64_t frame)
{
    if (frame > tb->ended) frame = tb->ended;
    while (tb->op_head < tb->op_count && tb->ops[tb->op_head].frame <= frame) {
        tb_run_(tb, &tb->ops[tb->op_head]);
        tb->op_head++;
    }
    if (tb->op_head == tb->op_count) tb->op_head = tb->op_count = 0;
    if (frame > tb->completed) tb->completed = frame;
}

static LnvResult tb_execute(void *self, uint64_t frame, const LnvGpuCmd *cmds, size_t count)
{
    TestBackend *tb = tb_(self);
    size_t i;
    uint32_t k;
    LnvResult r = tb->next_execute_result;
    tb->next_execute_result = LNV_OK;
    if (r == LNV_ERR_DEVICE_LOST) tb->gpu_lost = true;   /* a real loss: queued work never runs */
    if (r != LNV_OK) return r;
    tb->executes++;
    tb->last_stream_count = count < TB_MAX_STREAM ? count : TB_MAX_STREAM;
    for (i = 0; i < count; ++i) {
        const LnvGpuCmd *c = &cmds[i];
        if (i < TB_MAX_STREAM) tb->last_stream[i] = c->type;
        switch (c->type) {
        case LNV_GPU_CMD_BEGIN_PASS:
            for (k = 0; k < c->u.begin_pass.count; ++k) {
                (void)tb_use_(tb, c->u.begin_pass.attachments[k].texture, frame);
                if (c->u.begin_pass.attachments[k].resolve_texture != 0) {
                    (void)tb_use_(tb, c->u.begin_pass.attachments[k].resolve_texture, frame);
                }
            }
            if (c->u.begin_pass.depth != NULL) (void)tb_use_(tb, c->u.begin_pass.depth->texture, frame);
            tb_queue_(tb, frame, c);
            break;
        case LNV_GPU_CMD_SET_STENCIL_REF:
            tb->last_stencil_ref = c->u.stencil_ref.reference;
            break;
        case LNV_GPU_CMD_SET_PIPELINE: (void)tb_use_(tb, c->u.set_pipeline.pipeline, frame); break;
        case LNV_GPU_CMD_SET_VERTEX_BUFFER: (void)tb_use_(tb, c->u.vertex_buffer.buffer, frame); break;
        case LNV_GPU_CMD_SET_INDEX_BUFFER: (void)tb_use_(tb, c->u.index_buffer.buffer, frame); break;
        case LNV_GPU_CMD_SET_BIND_GROUP:
            for (k = 0; k < c->u.bind_group.count; ++k) (void)tb_use_(tb, c->u.bind_group.bindings[k].object, frame);
            break;
        case LNV_GPU_CMD_DRAW:
        case LNV_GPU_CMD_DRAW_INDEXED:
            tb->draws++;
            tb->timing_clock_ns += 500u;
            break;
        case LNV_GPU_CMD_DRAW_INDIRECT:
        case LNV_GPU_CMD_DRAW_INDEXED_INDIRECT:
            (void)tb_use_(tb, c->u.indirect.buffer, frame);
            tb->draws++;
            tb->indirect_draws++;
            tb->timing_clock_ns += 500u;
            break;
        case LNV_GPU_CMD_SET_COMPUTE_PIPELINE:
            (void)tb_use_(tb, c->u.set_pipeline.pipeline, frame);
            break;
        case LNV_GPU_CMD_DISPATCH:
            tb->dispatches++;
            break;
        case LNV_GPU_CMD_DISPATCH_INDIRECT:
            (void)tb_use_(tb, c->u.indirect.buffer, frame);
            tb->dispatches++;
            tb->indirect_dispatches++;
            break;
        case LNV_GPU_CMD_TIMESTAMP: {
            uint32_t sidx = (uint32_t)(frame % LNV_GPU_MAX_FRAMES_IN_FLIGHT);
            uint32_t idx = c->u.timestamp.index;
            tb->timing_stamps++;
            if (!tb->timing_allocated || !tb->timing_slots[sidx].active || tb->timing_slots[sidx].frame != frame ||
                idx >= tb->timing_count || idx >= 2u + 2u * LNV_GPU_MAX_TIMING_SCOPES ||
                tb->timing_slots[sidx].written[idx]) {
                tb->timing_bad_calls++;
            } else {
                tb->timing_clock_ns += 100u;
                tb->timing_slots[sidx].ts[idx] = tb->timing_clock_ns;
                tb->timing_slots[sidx].written[idx] = true;
            }
            break;
        }
        case LNV_GPU_CMD_COPY_BUFFER:
            (void)tb_use_(tb, c->u.copy_buffer.src, frame);
            (void)tb_use_(tb, c->u.copy_buffer.dst, frame);
            tb_queue_(tb, frame, c);
            break;
        case LNV_GPU_CMD_COPY_BUFFER_TO_TEXTURE:
        case LNV_GPU_CMD_COPY_TEXTURE_TO_BUFFER:
            (void)tb_use_(tb, c->u.copy_texture.buffer, frame);
            (void)tb_use_(tb, c->u.copy_texture.texture, frame);
            tb_queue_(tb, frame, c);
            break;
        case LNV_GPU_CMD_COPY_TEXTURE:
            (void)tb_use_(tb, c->u.copy_tex_to_tex->src, frame);
            (void)tb_use_(tb, c->u.copy_tex_to_tex->dst, frame);
            tb->copy_textures++;
            tb_queue_(tb, frame, c);
            break;
        default: break;
        }
    }
    return LNV_OK;
}

static LnvResult tb_end_frame(void *self, uint64_t frame)
{
    tb_(self)->ended = frame;
    return LNV_OK;
}

static uint64_t tb_completed_frame(void *self) { return tb_(self)->completed; }

static LnvResult tb_wait_frame(void *self, uint64_t frame)
{
    TestBackend *tb = tb_(self);
    tb->wait_calls++;
    tb_complete(tb, frame);
    return LNV_OK;
}

/* ---- swapchains ----------------------------------------------------------------------------- */

static LnvResult tb_swapchain_create(void *self, const LnvGpuSwapchainDesc *desc, LnvGpuNative *out,
                                     LnvGpuFormat *out_format)
{
    TestBackend *tb = tb_(self);
    LnvGpuFormat chosen = desc->format != LNV_GPU_FORMAT_UNDEFINED
                              ? desc->format
                              : (tb->preferred_swapchain_format != LNV_GPU_FORMAT_UNDEFINED
                                     ? tb->preferred_swapchain_format
                                     : LNV_GPU_FORMAT_BGRA8_UNORM);
    LnvGpuNative n = 0, a = 0, b = 0;
    TbObject *o;
    if (tb_texture_new_(tb, chosen, desc->width, desc->height, &a) == NULL ||
        tb_texture_new_(tb, chosen, desc->width, desc->height, &b) == NULL) {
        return LNV_ERR_OUT_OF_MEMORY;
    }
    o = tb_new_(tb, LNV_GPU_OBJECT_SWAPCHAIN, &n);   /* last: earlier pointers may move on realloc */
    if (o == NULL) return LNV_ERR_OUT_OF_MEMORY;
    o->width = desc->width;
    o->height = desc->height;
    o->format = chosen;
    o->images[0] = a;
    o->images[1] = b;
    *out = n;
    if (out_format != NULL) *out_format = chosen;
    return LNV_OK;
}

static void tb_swapchain_destroy(void *self, LnvGpuNative n)
{
    TestBackend *tb = tb_(self);
    TbObject *o = tb_obj(tb, n);
    if (o != NULL && o->alive) {
        tb_destroy_(tb, o->images[0], LNV_GPU_OBJECT_TEXTURE);
        tb_destroy_(tb, o->images[1], LNV_GPU_OBJECT_TEXTURE);
    }
    tb_destroy_(tb, n, LNV_GPU_OBJECT_SWAPCHAIN);
}

static LnvResult tb_swapchain_resize(void *self, LnvGpuNative n, uint32_t w, uint32_t h)
{
    TestBackend *tb = tb_(self);
    TbObject *o = tb_obj(tb, n);
    if (o == NULL) return LNV_ERR_INVALID_DATA;
    tb->swapchain_resizes++;
    if (tb->next_resize_result != LNV_OK) {
        LnvResult r = tb->next_resize_result;
        tb->next_resize_result = LNV_OK;
        if (r == LNV_ERR_DEVICE_LOST) tb->gpu_lost = true;
        return r;
    }
    o->width = w;
    o->height = h;
    return LNV_OK;
}

static LnvResult tb_swapchain_acquire(void *self, LnvGpuNative n, LnvGpuNative *out_texture, uint32_t *out_w, uint32_t *out_h)
{
    TbObject *o = tb_obj(tb_(self), n);
    if (o == NULL) return LNV_ERR_INVALID_DATA;
    if (o->width == 0) return LNV_ERR_BUSY;
    *out_texture = o->images[o->next_image];
    o->next_image ^= 1u;
    *out_w = o->width;
    *out_h = o->height;
    return LNV_OK;
}

static LnvResult tb_swapchain_present(void *self, LnvGpuNative n)
{
    TestBackend *tb = tb_(self);
    LnvResult r = tb->next_present_result;
    (void)n;
    tb->next_present_result = LNV_OK;
    if (r == LNV_ERR_DEVICE_LOST) tb->gpu_lost = true;
    if (r != LNV_OK) return r;
    tb->presents++;
    return LNV_OK;
}

static LnvResult tb_swapchain_set_present_feedback(void *self, LnvGpuNative n, bool enabled,
                                                   uint64_t present_count)
{
    TestBackend *tb = tb_(self);
    (void)n;
    tb->feedback_set_calls++;
    tb->feedback_last_present_count = present_count;
    if (enabled && tb->feedback_enable_result != LNV_OK) {
        LnvResult r = tb->feedback_enable_result;
        tb->feedback_enable_result = LNV_OK;
        return r;
    }
    tb->feedback_enabled = enabled;
    if (!enabled) tb->feedback_queue_count = 0u;
    return LNV_OK;
}

static uint32_t tb_swapchain_poll_present_feedback(void *self, LnvGpuNative n,
                                                   LnvGpuPresentFeedback *out, uint32_t capacity)
{
    TestBackend *tb = tb_(self);
    uint32_t take;
    (void)n;
    if (!tb->feedback_enabled || out == NULL || capacity == 0u || tb->feedback_queue_count == 0u) return 0u;
    take = (tb->feedback_queue_count < capacity) ? tb->feedback_queue_count : capacity;
    memcpy(out, tb->feedback_queue, (size_t)take * sizeof(out[0]));
    if (take < tb->feedback_queue_count) {
        memmove(tb->feedback_queue, &tb->feedback_queue[take],
                (size_t)(tb->feedback_queue_count - take) * sizeof(out[0]));
    }
    tb->feedback_queue_count -= take;
    return take;
}

static uint32_t tb_surface_color_spaces(void *self, const LnvNativeSurface *surface, LnvGpuNative swapchain)
{
    TestBackend *tb = tb_(self);
    (void)surface;
    tb->color_spaces_asked_with = swapchain;
    return tb->color_spaces;
}

static LnvResult tb_swapchain_set_color_space(void *self, LnvGpuNative n, LnvGpuFormat format, LnvGpuColorSpace color_space,
                                              LnvGpuFormat *out_format)
{
    TestBackend *tb = tb_(self);
    LnvResult r = tb->next_color_space_result;
    TbObject *o = tb_obj(tb, n);
    uint32_t i;
    tb->color_space_calls++;
    tb->next_color_space_result = LNV_OK;
    if (r != LNV_OK) return r;
    if (o == NULL || !o->alive) return LNV_ERR_INVALID_DATA;
    if (color_space != LNV_GPU_COLOR_SPACE_SRGB && (tb->color_spaces & (1u << color_space)) == 0u) return LNV_ERR_UNSUPPORTED;
    if (format == LNV_GPU_FORMAT_UNDEFINED) {
        format = tb->preferred_swapchain_format != LNV_GPU_FORMAT_UNDEFINED ? tb->preferred_swapchain_format
                                                                            : LNV_GPU_FORMAT_BGRA8_UNORM;
    }
    o->format = format;
    for (i = 0; i < 2u; ++i) {
        TbObject *img = tb_obj(tb, o->images[i]);
        if (img != NULL) img->format = format;
    }
    tb->color_space = color_space;
    tb->color_space_changes++;
    *out_format = format;
    return LNV_OK;
}

static LnvResult tb_swapchain_wait(void *self, LnvGpuNative n, int64_t timeout_ns)
{
    TestBackend *tb = tb_(self);
    LnvResult r = tb->next_wait_result;
    (void)n;
    (void)timeout_ns;
    tb->swapchain_waits++;
    tb->next_wait_result = LNV_OK;
    return r;
}

/* ---- GPU timing (RFC-0005) ------------------------------------------------------------------ */

static LnvResult tb_timing_create(void *self, uint32_t count)
{
    TestBackend *tb = tb_(self);
    if (count == 0 || count > 2u + 2u * LNV_GPU_MAX_TIMING_SCOPES) {
        tb->timing_bad_calls++;
        return LNV_ERR_INVALID_ARGUMENT;
    }
    tb->timing_creates++;
    tb->timing_allocated = true;
    tb->timing_count = count;
    memset(tb->timing_slots, 0, sizeof(tb->timing_slots));
    return LNV_OK;
}

static void tb_timing_destroy(void *self)
{
    TestBackend *tb = tb_(self);
    tb->timing_destroys++;
    tb->timing_allocated = false;
    tb->timing_count = 0;
    memset(tb->timing_slots, 0, sizeof(tb->timing_slots));
}

static LnvResult tb_timing_begin_frame(void *self, uint64_t frame)
{
    TestBackend *tb = tb_(self);
    uint32_t sidx = (uint32_t)(frame % LNV_GPU_MAX_FRAMES_IN_FLIGHT);
    tb->timing_begins++;
    if (!tb->timing_allocated) {
        tb->timing_bad_calls++;
        return LNV_ERR_PRECONDITION;
    }
    memset(&tb->timing_slots[sidx], 0, sizeof(tb->timing_slots[sidx]));
    tb->timing_slots[sidx].frame = frame;
    tb->timing_slots[sidx].active = true;
    tb->timing_slots[sidx].disjoint = tb->timing_next_disjoint;
    tb->timing_next_disjoint = false;
    tb->timing_clock_ns += 1000u;
    tb->timing_slots[sidx].ts[0] = tb->timing_clock_ns;
    tb->timing_slots[sidx].written[0] = true;
    return LNV_OK;
}

static LnvResult tb_timing_end_frame(void *self, uint64_t frame)
{
    TestBackend *tb = tb_(self);
    uint32_t sidx = (uint32_t)(frame % LNV_GPU_MAX_FRAMES_IN_FLIGHT);
    tb->timing_ends++;
    if (!tb->timing_allocated || !tb->timing_slots[sidx].active || tb->timing_slots[sidx].frame != frame ||
        tb->timing_slots[sidx].ended || tb->timing_slots[sidx].written[1]) {
        tb->timing_bad_calls++;
        return LNV_ERR_PRECONDITION;
    }
    tb->timing_clock_ns += 1000u;
    tb->timing_slots[sidx].ts[1] = tb->timing_clock_ns;
    tb->timing_slots[sidx].written[1] = true;
    tb->timing_slots[sidx].ended = true;
    return LNV_OK;
}

static LnvResult tb_timing_read(void *self, uint64_t frame, uint64_t *out_ns, uint32_t count, bool *out_valid)
{
    TestBackend *tb = tb_(self);
    uint32_t sidx = (uint32_t)(frame % LNV_GPU_MAX_FRAMES_IN_FLIGHT);
    uint32_t i;
    tb->timing_reads++;
    *out_valid = false;
    if (tb->iface.completed_frame != NULL && frame > tb->completed && !tb->gpu_lost) tb->timing_bad_calls++;
    if (!tb->timing_allocated || !tb->timing_slots[sidx].active || tb->timing_slots[sidx].frame != frame ||
        !tb->timing_slots[sidx].ended || count > tb->timing_count) {
        tb->timing_bad_calls++;
        return LNV_OK;
    }
    for (i = 0; i < count; ++i) {
        if (!tb->timing_slots[sidx].written[i]) tb->timing_bad_calls++;
    }
    if (tb->timing_slots[sidx].disjoint) return LNV_OK;
    memcpy(out_ns, tb->timing_slots[sidx].ts, (size_t)count * sizeof(uint64_t));
    *out_valid = true;
    return LNV_OK;
}

/* ---- device loss recovery ------------------------------------------------------------------- */

static void tb_device_release(void *self)
{
    TestBackend *tb = tb_(self);
    uint32_t t, live = 0;
    for (t = 0; t < 8u; ++t) live += tb->live[t];
    if (live != 0) tb->released_with_live++;
    tb->device_alive = false;
    tb->device_releases++;
    tb->op_head = tb->op_count = 0;   /* the lost GPU runs nothing more */
}

static LnvResult tb_device_recreate(void *self, const void *import, uint64_t completed)
{
    TestBackend *tb = tb_(self);
    (void)import;
    if (tb->next_recreate_result != LNV_OK) {
        LnvResult r = tb->next_recreate_result;
        tb->next_recreate_result = LNV_OK;
        return r;
    }
    tb->device_alive = true;
    tb->gpu_lost = false;
    tb->device_recreates++;
    tb->completed = tb->ended = completed;
    return LNV_OK;
}

static LnvGpuFormatFeatures tb_format_features(void *self, LnvGpuFormat format)
{
    TestBackend *tb = tb_(self);
    const LnvGpuFormatInfo *info;
    LnvGpuFormatFeatures bits = 0u;
    if (format == LNV_GPU_FORMAT_UNDEFINED || format >= 20u) return 0u;
    if (tb->has_format_features_override) return tb->format_features_table[format];
    info = lnv_gpu_format_info(format);
    if (info == NULL) return 0u;
    if (format >= LNV_GPU_FORMAT_D16_UNORM && format <= LNV_GPU_FORMAT_D32_FLOAT_S8_UINT) {
        bits |= LNV_GPU_FORMAT_FEATURE_DEPTH_STENCIL | LNV_GPU_FORMAT_FEATURE_SAMPLED | LNV_GPU_FORMAT_FEATURE_FILTERABLE;
        if (tb->caps.max_msaa_samples > 1u) bits |= LNV_GPU_FORMAT_FEATURE_MSAA;
        return bits;
    }
    bits |= LNV_GPU_FORMAT_FEATURE_SAMPLED;
    if (info->filterable) bits |= LNV_GPU_FORMAT_FEATURE_FILTERABLE;
    if (info->renderable) bits |= LNV_GPU_FORMAT_FEATURE_RENDER_TARGET;
    if (info->blendable) bits |= LNV_GPU_FORMAT_FEATURE_BLENDABLE;
    if (tb->iface.swapchain_create != NULL &&
        (format == LNV_GPU_FORMAT_BGRA8_UNORM || format == LNV_GPU_FORMAT_BGRA8_UNORM_SRGB ||
         format == LNV_GPU_FORMAT_RGBA8_UNORM || format == LNV_GPU_FORMAT_RGBA8_UNORM_SRGB ||
         format == LNV_GPU_FORMAT_RGBA16_FLOAT)) {
        bits |= LNV_GPU_FORMAT_FEATURE_SWAPCHAIN;
    }
    if (info->renderable && tb->caps.max_msaa_samples > 1u) {
        bits |= LNV_GPU_FORMAT_FEATURE_MSAA;
        if (format != LNV_GPU_FORMAT_R32_UINT) bits |= LNV_GPU_FORMAT_FEATURE_MSAA_RESOLVE;
    }
    if (!info->srgb && (tb->caps.features & LNV_GPU_FEATURE_STORAGE_TEXTURES) != 0u) {
        bits |= LNV_GPU_FORMAT_FEATURE_STORAGE;
    }
    return bits;
}

void tb_init(TestBackend *tb, bool host_completion)
{
    memset(tb, 0, sizeof(*tb));
    tb->iface.size = (uint32_t)sizeof(LnvGpuBackendInterface);
    tb->iface.kind = LNV_GPU_BACKEND_CUSTOM;
    tb->iface.name = "test";
    tb->iface.destroy = tb_destroy;
    tb->iface.caps = tb_caps;
    tb->iface.buffer_create = tb_buffer_create;
    tb->iface.upload_buffer_create = tb_upload_create;
    tb->iface.buffer_destroy = tb_buffer_destroy;
    tb->iface.upload_flush = tb_upload_flush;
    tb->iface.buffer_read = tb_buffer_read;
    tb->iface.texture_create = tb_texture_create;
    tb->iface.texture_destroy = tb_texture_destroy;
    tb->iface.sampler_create = tb_sampler_create;
    tb->iface.sampler_destroy = tb_sampler_destroy;
    tb->iface.shader_create = tb_shader_create;
    tb->iface.shader_destroy = tb_shader_destroy;
    tb->iface.pipeline_create = tb_pipeline_create;
    tb->iface.pipeline_destroy = tb_pipeline_destroy;
    tb->iface.set_debug_name = tb_set_debug_name;
    tb->iface.execute = tb_execute;
    tb->iface.end_frame = tb_end_frame;
    if (!host_completion) {
        tb->iface.completed_frame = tb_completed_frame;
        tb->iface.wait_frame = tb_wait_frame;
    }
    tb->iface.swapchain_create = tb_swapchain_create;
    tb->iface.swapchain_destroy = tb_swapchain_destroy;
    tb->iface.swapchain_resize = tb_swapchain_resize;
    tb->iface.swapchain_acquire = tb_swapchain_acquire;
    tb->iface.swapchain_present = tb_swapchain_present;
    tb->iface.swapchain_wait = tb_swapchain_wait;
    tb->iface.device_release = tb_device_release;
    tb->iface.device_recreate = tb_device_recreate;
    tb->iface.timing_create = tb_timing_create;
    tb->iface.timing_destroy = tb_timing_destroy;
    tb->iface.timing_begin_frame = tb_timing_begin_frame;
    tb->iface.timing_end_frame = tb_timing_end_frame;
    tb->iface.timing_read = tb_timing_read;
    tb->iface.format_features = tb_format_features;
    tb->iface.compute_pipeline_create = tb_compute_pipeline_create;
    tb->iface.compute_pipeline_destroy = tb_compute_pipeline_destroy;
    tb->device_alive = true;

    tb->caps.size = (uint32_t)sizeof(LnvGpuCaps);
    tb->caps.backend = LNV_GPU_BACKEND_CUSTOM;
    tb->caps.shader_format = LNV_GPU_SHADER_SPIRV;
    tb->caps.max_texture_2d = 8192;
    tb->caps.max_texture_array_layers = 256;
    tb->caps.max_msaa_samples = 1;
    tb->caps.uniform_offset_alignment = 256;
    tb->caps.present_modes = (1u << LNV_GPU_PRESENT_FIFO) | (1u << LNV_GPU_PRESENT_MAILBOX);
    tb->caps.timestamp_queries = true;
    tb->caps.software = true;
    tb->caps.features = LNV_GPU_FEATURE_INDEPENDENT_BLEND | LNV_GPU_FEATURE_DRAW_BASE_VERTEX |
                        LNV_GPU_FEATURE_ANISOTROPY | LNV_GPU_FEATURE_DEPTH_CLIP_ZERO_TO_ONE |
                        LNV_GPU_FEATURE_TEXTURE_CUBE_ARRAY | LNV_GPU_FEATURE_TEXTURE_2D_ARRAY_RENDER_TARGET |
                        LNV_GPU_FEATURE_MSAA_RESOLVE | LNV_GPU_FEATURE_DEPTH_BIAS_CLAMP |
                        LNV_GPU_FEATURE_COMPUTE | LNV_GPU_FEATURE_STORAGE_BUFFERS |
                        LNV_GPU_FEATURE_STORAGE_TEXTURES | LNV_GPU_FEATURE_INDIRECT_DRAW |
                        LNV_GPU_FEATURE_VERTEX_STORAGE_BUFFERS;
    tb->caps.max_uniform_block_size = LNV_GPU_MAX_UNIFORM_SIZE;
    tb->caps.max_uniform_blocks_per_stage = LNV_GPU_MAX_UNIFORM_SLOTS;
    tb->caps.max_sampled_textures_per_stage = LNV_GPU_MAX_TEXTURE_SLOTS;
    tb->caps.max_samplers_per_stage = LNV_GPU_MAX_SAMPLER_SLOTS;
    tb->caps.max_anisotropy = 16u;
    tb->caps.storage_offset_alignment = 16u;
    tb->caps.max_storage_buffers_per_stage = LNV_GPU_MAX_STORAGE_SLOTS;
    tb->caps.max_storage_textures_per_stage = LNV_GPU_MAX_STORAGE_SLOTS;
    tb->caps.max_compute_workgroup_size[0] = 1024u;
    tb->caps.max_compute_workgroup_size[1] = 1024u;
    tb->caps.max_compute_workgroup_size[2] = 64u;
    tb->caps.max_compute_workgroup_invocations = 1024u;
    tb->caps.max_compute_workgroups[0] = 65535u;
    tb->caps.max_compute_workgroups[1] = 65535u;
    tb->caps.max_compute_workgroups[2] = 65535u;
    memcpy(tb->caps.device_name, "Lunivect test backend", sizeof("Lunivect test backend"));
}

void tb_disable_timing(TestBackend *tb)
{
    tb->iface.timing_create = NULL;
    tb->iface.timing_destroy = NULL;
    tb->iface.timing_begin_frame = NULL;
    tb->iface.timing_end_frame = NULL;
    tb->iface.timing_read = NULL;
    tb->caps.timestamp_queries = false;
}

void tb_enable_present_feedback(TestBackend *tb)
{
    tb->iface.swapchain_set_present_feedback = tb_swapchain_set_present_feedback;
    tb->iface.swapchain_poll_present_feedback = tb_swapchain_poll_present_feedback;
}

void tb_enable_color_spaces(TestBackend *tb, uint32_t bits)
{
    tb->iface.surface_color_spaces = tb_surface_color_spaces;
    tb->iface.swapchain_set_color_space = tb_swapchain_set_color_space;
    tb->color_spaces = bits;
    tb->caps.features |= LNV_GPU_FEAT_WIDE_SWAPCHAIN;
}

static void tb_pipeline_cache_key(void *self, LnvGpuPipelineCacheKey *out) { *out = tb_(self)->cache_key; }

static LnvResult tb_pipeline_cache_get(void *self, void *buf, size_t cap, size_t *out_len)
{
    TestBackend *tb = tb_(self);
    const LnvResult r = tb->next_cache_result;
    size_t i;
    tb->cache_gets++;
    tb->next_cache_result = LNV_OK;
    *out_len = tb->made_size;
    if (r != LNV_OK || buf == NULL) return r;
    if (*out_len > cap) *out_len = cap;
    for (i = 0u; i < *out_len; ++i) ((uint8_t *)buf)[i] = (uint8_t)(i * 7u + 1u);
    return LNV_OK;
}

static LnvResult tb_pipeline_cache_set(void *self, const void *data, size_t size)
{
    TestBackend *tb = tb_(self);
    const LnvResult r = tb->next_cache_result;
    size_t i;
    tb->cache_sets++;
    tb->next_cache_result = LNV_OK;
    if (r != LNV_OK) return r;
    for (i = 0u; i < size; ++i) {
        if (((const uint8_t *)data)[i] != (uint8_t)(i * 7u + 1u)) return LNV_ERR_INVALID_DATA;
    }
    tb->given_size = size;
    return LNV_OK;
}

void tb_enable_pipeline_cache(TestBackend *tb, size_t made_size)
{
    uint32_t i;
    tb->iface.pipeline_cache_key = tb_pipeline_cache_key;
    tb->iface.pipeline_cache_get = tb_pipeline_cache_get;
    tb->iface.pipeline_cache_set = tb_pipeline_cache_set;
    tb->made_size = made_size;
    tb->cache_key.vendor_id = 0x5143u;
    tb->cache_key.device_id = 0x43051401u;
    tb->cache_key.driver_version = 0x801EA000u;
    for (i = 0u; i < 16u; ++i) tb->cache_key.uuid[i] = (uint8_t)(0xA0u + i);
}

void tb_free(TestBackend *tb)
{
    uint32_t i;
    for (i = 0; i < tb->count; ++i) free(tb->objects[i].data);
    free(tb->objects);
    free(tb->ops);
    tb->objects = NULL;
    tb->ops = NULL;
    tb->count = tb->capacity = 0;
    tb->op_head = tb->op_count = tb->op_capacity = 0;
}
