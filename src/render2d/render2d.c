/*
 * Lunivect Render2D - lifecycle, pipelines, gradient ramp cache, batching and submission.
 * SPDX-License-Identifier: MIT
 */
#include "render2d_internal.h"
#include "pass_plan.h"
#include "shaders/generated/render2d.h"

#include "lunivect/core/overflow.h"
#include "../core/context_internal.h"

#include <math.h>
#include <stdlib.h>

/* ---- Error reporting ------------------------------------------------------------------------- */

void *lnv_r2d_alloc_zero_(const LnvAllocator *alloc, size_t size, size_t align)
{
    void *p = lnv_alloc(alloc, size, align);
    if (p != NULL) memset(p, 0, size);
    return p;
}

uint32_t lnv_r2d_canvas_layer_depth_(const LnvCanvas *c)
{
    return c->layer_depth;
}

void lnv_r2d_canvas_filter_box_(LnvCanvas *c, LnvRect box) { c->filter_box = box; }

bool lnv_r2d_has_filters_(void)
{
    return LNV_RENDER2D_HAS_FILTERS != 0;
}

LnvGpuDevice *lnv_r2d_device_(const LnvRender2D *r)
{
    return r != NULL ? r->device : NULL;
}

bool lnv_r2d_is_news_(LnvRender2D *r, const char *text)
{
    uint64_t now = lnv_gpu_current_frame(r->device);
    uint32_t h = 2166136261u, i, oldest = 0u;
    for (; *text != '\0'; ++text) {
        if (*text < '0' || *text > '9') h = (h ^ (uint8_t)*text) * 16777619u;
    }
    for (i = 0u; i < LNV_R2D_SEEN_COUNT; ++i) {
        LnvR2dSeen_ *s = &r->seen[i];
        if (s->frame != 0u && s->hash == h) {
            bool news = now > s->frame + 600u;
            s->frame = now;
            return news;
        }
        if (s->frame < r->seen[oldest].frame) oldest = i;
    }
    r->seen[oldest].hash = h;
    r->seen[oldest].frame = now;
    return true;
}

/* While a canvas is open, the same error may come in every frame: it is logged once. For canvas commands the last
 * error of the context stays the first one of the canvas; non-canvas Render2D failures still update it (KI-2232). */
static void r2d_report(LnvRender2D *r, LnvResult err, const char *text, bool from_canvas)
{
    bool news;
    if (r == NULL || r->ctx == NULL) return;
    news = !r->canvas_open || lnv_r2d_is_news_(r, text);
    if (from_canvas && r->canvas_open && r->canvas.first_error != LNV_OK) {
        if (news) lnv_context_log(r->ctx, LNV_LOG_ERROR, "render2d", __FILE__, __LINE__, "%s: %s", lnv_result_name(err), text);
    } else if (news) {
        (void)lnv_context_fail(r->ctx, err, "%s", text);
    } else {
        lnv_context_note_error_(r->ctx, text);
    }
}

LnvResult lnv_r2d_fail_(LnvRender2D *r, LnvResult err, const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    r2d_report(r, err, buf, false);
    return err;
}

void lnv_r2d_canvas_fail_(LnvCanvas *c, LnvResult err, const char *fmt, ...)
{
    char buf[320];
    int n = 0;
    va_list ap;
    if (c == NULL || c->error != LNV_OK) return;
    if (c->guard.who != NULL) n = snprintf(buf, sizeof(buf), "%.60s: ", c->guard.who);
    if (n < 0) n = 0;
    va_start(ap, fmt);
    vsnprintf(buf + n, sizeof(buf) - (size_t)n, fmt, ap);
    va_end(ap);
    r2d_report(c->r2d, err, buf, true);
    lnv_r2d_canvas_note_(c, err);
}

void lnv_r2d_canvas_note_(LnvCanvas *c, LnvResult err)
{
    if (c->error != LNV_OK) return;
    if (c->first_error == LNV_OK) c->first_error = err;
    c->failed++;
    /* A command that cannot be drawn is left out. Without memory, a device or a stack that fits, the picture would be anything. */
    if (err == LNV_ERR_OUT_OF_MEMORY || err == LNV_ERR_DEVICE_LOST || err == LNV_ERR_PRECONDITION) c->error = err;
}

bool lnv_r2d_push_begin_(LnvCanvas *c, LnvR2dPushMark_ *out)
{
    if (lnv_r2d_canvas_usable_(c)) {
        out->depth = c->stack_depth;
        out->failed = c->failed;
        return true;
    }
    if (c != NULL && c->r2d != NULL && c->r2d->canvas_open && c == &c->r2d->canvas && c->error == LNV_OK) c->lost_depth++;
    return false;
}

void lnv_r2d_push_end_(LnvCanvas *c, LnvR2dPushMark_ mark)
{
    if (c->error != LNV_OK || c->failed == mark.failed) return;
    c->lost_depth = 0u;
    while (c->error == LNV_OK && c->stack_depth > mark.depth) lnv_canvas_pop(c);
    c->lost_depth = 1u;
}

/* ---- One canvas, many authors ------------------------------------------------------------------ */

void lnv_canvas_push_guard(LnvCanvas *c, const char *who)
{
    LnvR2dStackEntry_ *e;
    if (c == NULL || c->r2d == NULL || !c->r2d->canvas_open || c != &c->r2d->canvas || c->error != LNV_OK) return;
    if (c->lost_guards > 0u || c->guards == LNV_R2D_MAX_GUARDS) {   /* as a push that fails: nothing is drawn until its pop */
        if (c->lost_guards++ > 0u) return;
        if (c->lost_depth == 0u) lnv_r2d_canvas_fail_(c, LNV_ERR_LIMIT_EXCEEDED, "lnv_canvas_push_guard: more than %u guards", (unsigned)LNV_R2D_MAX_GUARDS);
        c->lost_at = c->lost_depth++;
        return;
    }
    e = &c->stack[c->stack_depth++];
    e->kind = LNV_R2D_STACK_GUARD;
    e->u.prev_guard = c->guard;
    c->guards++;
    c->guard.who = who;
    c->guard.at = c->stack_depth;
    c->guard.lost = c->lost_depth;
    c->guard.extra_pops = 0u;
}

bool lnv_r2d_at_guard_(const LnvCanvas *c)
{
    if (c->lost_guards > 0u) return c->lost_depth == c->lost_at + 1u;
    return c->guard.at != 0u && c->stack_depth == c->guard.at && c->lost_depth == c->guard.lost;
}

static void r2d_guard_report(LnvCanvas *c, uint32_t n, const char *what)
{
    char buf[160];
    if (n == 0u) return;
    (void)snprintf(buf, sizeof(buf), "%.60s: %u %s", c->guard.who != NULL ? c->guard.who : "canvas", (unsigned)n, what);
    r2d_report(c->r2d, LNV_ERR_PRECONDITION, buf, true);
    if (c->first_error == LNV_OK) c->first_error = LNV_ERR_PRECONDITION;   /* not `error`: everything is in order again */
}

void lnv_canvas_pop_guard(LnvCanvas *c)
{
    uint32_t left = 0u;
    if (c == NULL || c->r2d == NULL || !c->r2d->canvas_open || c != &c->r2d->canvas || c->error != LNV_OK) return;
    if (c->lost_guards > 0u) {
        if (--c->lost_guards == 0u) c->lost_depth = c->lost_at;
        return;
    }
    if (c->guard.at == 0u) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_PRECONDITION, "lnv_canvas_pop_guard: there is no guard");
        return;
    }
    for (; !lnv_r2d_at_guard_(c); ++left) {
        lnv_canvas_pop(c);
        if (c->error != LNV_OK) return;
    }
    r2d_guard_report(c, left, "lnv_canvas_push_* without lnv_canvas_pop");   /* two messages: each of them is in the log once */
    r2d_guard_report(c, c->guard.extra_pops, "lnv_canvas_pop too many");
    c->guard = c->stack[--c->stack_depth].u.prev_guard;
    c->guards--;
}

/* ---- Format & pipeline helpers --------------------------------------------------------------- */

static bool r2d_is_pow2_u32(uint32_t v)
{
    return v != 0u && (v & (v - 1u)) == 0u;
}

int lnv_r2d_target_format_index_(LnvGpuFormat fmt)
{
    switch (fmt) {
    case LNV_GPU_FORMAT_RGBA8_UNORM:      return 0;
    case LNV_GPU_FORMAT_BGRA8_UNORM:      return 1;
    case LNV_GPU_FORMAT_RGBA8_UNORM_SRGB: return 2;
    case LNV_GPU_FORMAT_BGRA8_UNORM_SRGB: return 3;
    case LNV_GPU_FORMAT_RGBA16_FLOAT:     return 4;
    case LNV_GPU_FORMAT_R8_UNORM:         return 5;
    default:                              return -1;
    }
}

static bool r2d_is_user_target_format(LnvGpuFormat fmt)
{
    int fi = lnv_r2d_target_format_index_(fmt);
    return fi >= 0 && fi < 5;
}

bool lnv_r2d_is_linear_(const LnvCanvas *c, LnvGpuFormat fmt)
{
    return fmt == LNV_GPU_FORMAT_RGBA8_UNORM_SRGB ||
           fmt == LNV_GPU_FORMAT_BGRA8_UNORM_SRGB ||
           (fmt == LNV_GPU_FORMAT_RGBA16_FLOAT && !c->extended);
}

bool lnv_r2d_is_stored_(const LnvCanvas *c, LnvGpuFormat target, LnvGpuFormat texture)
{
    if (c->extended) return texture == LNV_GPU_FORMAT_RGBA16_FLOAT;
    return lnv_r2d_is_linear_(c, target) && lnv_r2d_is_linear_(c, texture);
}

LnvGpuBlendState lnv_r2d_blend_state_(LnvCanvasBlend blend)
{
    LnvGpuBlendState b;
    memset(&b, 0, sizeof(b));
    b.enabled = true;
    b.color_op = LNV_GPU_BLEND_OP_ADD;
    b.alpha_op = LNV_GPU_BLEND_OP_ADD;
    switch (blend) {
    case LNV_R2D_BLEND_ERASE:
        b.src_color = LNV_GPU_BLEND_ZERO;
        b.dst_color = LNV_GPU_BLEND_ONE_MINUS_SRC_ALPHA;
        b.src_alpha = LNV_GPU_BLEND_ZERO;
        b.dst_alpha = LNV_GPU_BLEND_ONE_MINUS_SRC_ALPHA;
        break;
    case LNV_CANVAS_BLEND_ADD:
        b.src_color = LNV_GPU_BLEND_ONE;
        b.dst_color = LNV_GPU_BLEND_ONE;
        b.src_alpha = LNV_GPU_BLEND_ONE;
        b.dst_alpha = LNV_GPU_BLEND_ONE;
        break;
    case LNV_CANVAS_BLEND_SCREEN:
        b.src_color = LNV_GPU_BLEND_ONE;
        b.dst_color = LNV_GPU_BLEND_ONE_MINUS_SRC_COLOR;
        b.src_alpha = LNV_GPU_BLEND_ONE;
        b.dst_alpha = LNV_GPU_BLEND_ONE_MINUS_SRC_ALPHA;
        break;
    case LNV_CANVAS_BLEND_MULTIPLY:
        b.src_color = LNV_GPU_BLEND_DST_COLOR;
        b.dst_color = LNV_GPU_BLEND_ONE_MINUS_SRC_ALPHA;
        b.src_alpha = LNV_GPU_BLEND_ONE;
        b.dst_alpha = LNV_GPU_BLEND_ONE_MINUS_SRC_ALPHA;
        break;
    case LNV_CANVAS_BLEND_NORMAL:
    default:
        b.src_color = LNV_GPU_BLEND_ONE;
        b.dst_color = LNV_GPU_BLEND_ONE_MINUS_SRC_ALPHA;
        b.src_alpha = LNV_GPU_BLEND_ONE;
        b.dst_alpha = LNV_GPU_BLEND_ONE_MINUS_SRC_ALPHA;
        break;
    }
    return b;
}

static LnvResult r2d_get_pipeline(LnvRender2D *r, LnvGpuFormat fmt, LnvCanvasBlend blend, LnvGpuPipeline *out_pipe)
{
    int fi = lnv_r2d_target_format_index_(fmt);
    LnvGpuVertexBufferLayout vbl;
    LnvGpuVertexAttribute attrs[8];
    LnvGpuColorTarget ct;
    LnvGpuPipelineDesc pd;
    uint32_t i;
    LnvResult res;
    if (fi < 0 || blend >= LNV_R2D_BLEND_STATE_COUNT) {
        return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT, "render2d: unsupported target format or blend mode");
    }
    if (r->pipelines[fi][blend].id != 0u) {
        *out_pipe = r->pipelines[fi][blend];
        return LNV_OK;
    }
    vbl.stride = (uint32_t)sizeof(LnvR2dInstance_);
    vbl.step = LNV_GPU_STEP_INSTANCE;
    for (i = 0u; i < 8u; ++i) {
        attrs[i].location = i;
        attrs[i].format = LNV_GPU_VERTEX_FLOAT4;
        attrs[i].offset = i * 16u;
        attrs[i].buffer = 0u;
    }
    memset(&ct, 0, sizeof(ct));
    ct.format = fmt;
    ct.blend = lnv_r2d_blend_state_(blend);
    ct.write_mask = 0u;

    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = r->vs;
    pd.fragment_shader = r->ps;
    pd.vertex_buffers = &vbl;
    pd.vertex_buffer_count = 1u;
    pd.attributes = attrs;
    pd.attribute_count = 8u;
    pd.topology = LNV_GPU_TOPOLOGY_TRIANGLE_STRIP;
    pd.cull_mode = LNV_GPU_CULL_NONE;
    pd.front_face = LNV_GPU_FRONT_CCW;
    pd.color_targets = &ct;
    pd.color_target_count = 1u;
    pd.sample_count = 1u;
    pd.debug_name = "render2d.uber";

    res = lnv_gpu_pipeline_create(r->device, &pd, &r->pipelines[fi][blend]);
    if (res != LNV_OK) return res;
    *out_pipe = r->pipelines[fi][blend];
    return LNV_OK;
}

static LnvResult r2d_get_path_pipeline(LnvRender2D *r, LnvGpuFormat fmt, LnvCanvasBlend blend, LnvGpuPipeline *out_pipe)
{
    int fi = lnv_r2d_target_format_index_(fmt);
    LnvGpuVertexBufferLayout vbl;
    LnvGpuVertexAttribute attrs[4];
    LnvGpuColorTarget ct;
    LnvGpuPipelineDesc pd;
    uint32_t i;
    LnvResult res;
    if (fi < 0 || blend >= LNV_R2D_BLEND_STATE_COUNT) {
        return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT, "render2d: unsupported path target format or blend mode");
    }
    if (r->path_pipelines[fi][blend].id != 0u) {
        *out_pipe = r->path_pipelines[fi][blend];
        return LNV_OK;
    }
    vbl.stride = (uint32_t)sizeof(LnvR2dPathVertex_);
    vbl.step = LNV_GPU_STEP_VERTEX;
    for (i = 0u; i < 4u; ++i) {
        attrs[i].location = i;
        attrs[i].format = LNV_GPU_VERTEX_FLOAT4;
        attrs[i].offset = i * 16u;
        attrs[i].buffer = 0u;
    }
    memset(&ct, 0, sizeof(ct));
    ct.format = fmt;
    ct.blend = lnv_r2d_blend_state_(blend);
    ct.write_mask = 0u;

    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = r->path_vs;
    pd.fragment_shader = r->path_ps;
    pd.vertex_buffers = &vbl;
    pd.vertex_buffer_count = 1u;
    pd.attributes = attrs;
    pd.attribute_count = 4u;
    pd.topology = LNV_GPU_TOPOLOGY_TRIANGLE_LIST;
    pd.cull_mode = LNV_GPU_CULL_NONE;
    pd.front_face = LNV_GPU_FRONT_CCW;
    pd.color_targets = &ct;
    pd.color_target_count = 1u;
    pd.sample_count = 1u;
    pd.debug_name = "render2d.path";

    res = lnv_gpu_pipeline_create(r->device, &pd, &r->path_pipelines[fi][blend]);
    if (res != LNV_OK) return res;
    *out_pipe = r->path_pipelines[fi][blend];
    return LNV_OK;
}

/* The pipeline of an item with a shader record of its own, behind the vertex shader that goes with its kind. */
static LnvResult r2d_get_custom_pipeline(LnvRender2D *r, LnvR2dShaderRec_ *rec, uint32_t draw_kind, LnvGpuFormat fmt,
                                         LnvCanvasBlend blend, LnvGpuPipeline *out_pipe)
{
    int fi = lnv_r2d_target_format_index_(fmt);
    LnvGpuVertexBufferLayout vbl;
    LnvGpuVertexAttribute attrs[8];
    LnvGpuColorTarget ct;
    LnvGpuPipelineDesc pd;
    uint32_t i, attr_count = rec->attr_count != 0u ? rec->attr_count : draw_kind == LNV_R2D_DRAW_CUSTOM || draw_kind == LNV_R2D_DRAW_PATH ? 4u : 8u;
    LnvResult res;
    if (fi < 0 || blend >= LNV_R2D_BLEND_STATE_COUNT) {
        return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT, "render2d: unsupported custom target format or blend mode");
    }
    if (rec->pipelines[fi][blend].id != 0u) {
        *out_pipe = rec->pipelines[fi][blend];
        return LNV_OK;
    }
    vbl.stride = attr_count * 16u;   /* LnvR2dCustomInst_, LnvR2dPathVertex_, LnvR2dInstance_ */
    vbl.step = draw_kind == LNV_R2D_DRAW_PATH ? LNV_GPU_STEP_VERTEX : LNV_GPU_STEP_INSTANCE;
    for (i = 0u; i < attr_count; ++i) {
        attrs[i].location = i;
        attrs[i].format = LNV_GPU_VERTEX_FLOAT4;
        attrs[i].offset = i * 16u;
        attrs[i].buffer = 0u;
    }
    memset(&ct, 0, sizeof(ct));
    ct.format = fmt;
    ct.blend = lnv_r2d_blend_state_(blend);
    ct.write_mask = 0u;

    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = rec->vs.id != 0u ? rec->vs
                     : draw_kind == LNV_R2D_DRAW_CUSTOM ? r->custom_vs : draw_kind == LNV_R2D_DRAW_PATH ? r->path_vs : r->vs;
    pd.fragment_shader = rec->ps;
    pd.vertex_buffers = &vbl;
    pd.vertex_buffer_count = 1u;
    pd.attributes = attrs;
    pd.attribute_count = attr_count;
    pd.topology = draw_kind == LNV_R2D_DRAW_PATH ? LNV_GPU_TOPOLOGY_TRIANGLE_LIST : LNV_GPU_TOPOLOGY_TRIANGLE_STRIP;
    pd.cull_mode = LNV_GPU_CULL_NONE;
    pd.front_face = LNV_GPU_FRONT_CCW;
    pd.color_targets = &ct;
    pd.color_target_count = 1u;
    pd.sample_count = 1u;
    pd.debug_name = rec->debug_name[0] != '\0' ? rec->debug_name : "render2d.custom";

    res = lnv_gpu_pipeline_create(r->device, &pd, &rec->pipelines[fi][blend]);
    if (res != LNV_OK) return res;
    *out_pipe = rec->pipelines[fi][blend];
    return LNV_OK;
}

LnvR2dShaderRec_ *lnv_r2d_shader_get_(LnvRender2D *r, LnvRender2DShader shader)
{
    if (r == NULL || !r->shaders_init || shader.id == 0u) return NULL;
    return (LnvR2dShaderRec_ *)lnv_handle_table_get(&r->shaders, shader.id);
}

void lnv_r2d_shader_release_gpu_(LnvRender2D *r, LnvR2dShaderRec_ *rec)
{
    uint32_t fi, bi;
    for (fi = 0u; fi < LNV_R2D_TARGET_FMT_COUNT; ++fi) {
        for (bi = 0u; bi < LNV_R2D_BLEND_STATE_COUNT; ++bi) {
            if (rec->pipelines[fi][bi].id != 0u) {
                lnv_gpu_pipeline_destroy(r->device, rec->pipelines[fi][bi]);
                rec->pipelines[fi][bi].id = 0u;
            }
        }
    }
    if (rec->ps.id != 0u) {
        lnv_gpu_shader_destroy(r->device, rec->ps);
        rec->ps.id = 0u;
    }
}

LnvResult lnv_render2d_shader_create(LnvRender2D *r, const LnvRender2DShaderDesc *desc, LnvRender2DShader *out_shader)
{
    uint32_t i;
    const LnvGpuShaderDesc *match = NULL;
    LnvGpuShader ps;
    uint64_t hid = 0u;
    void *payload = NULL;
    LnvR2dShaderRec_ *rec;
    LnvResult res;

    if (out_shader != NULL) out_shader->id = 0u;
    if (r == NULL || desc == NULL || out_shader == NULL) {
        return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT, "lnv_render2d_shader_create: NULL argument");
    }
    if (!LNV_DESC_HAS(desc, LnvRender2DShaderDesc, debug_name)) {
        return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT, "lnv_render2d_shader_create: desc->size %u is too small",
                             (unsigned)desc->size);
    }
    if (desc->fragment == NULL || desc->fragment_count == 0u) {
        return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT, "lnv_render2d_shader_create: fragment list is empty");
    }
    if (desc->uniform_size > LNV_CANVAS_MAX_CUSTOM_UNIFORM_SIZE) {
        return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT,
                             "lnv_render2d_shader_create: uniform_size %u exceeds %u",
                             (unsigned)desc->uniform_size, (unsigned)LNV_CANVAS_MAX_CUSTOM_UNIFORM_SIZE);
    }
    if (lnv_gpu_device_is_lost(r->device)) {
        return lnv_r2d_fail_(r, LNV_ERR_DEVICE_LOST, "lnv_render2d_shader_create: GPU device is lost");
    }

    for (i = 0u; i < desc->fragment_count; ++i) {
        if (desc->fragment[i].stage == LNV_GPU_STAGE_FRAGMENT &&
            desc->fragment[i].format == r->caps.shader_format) {
            match = &desc->fragment[i];
            break;
        }
    }
    if (match == NULL) {
        return lnv_r2d_fail_(r, LNV_ERR_UNSUPPORTED,
                             "lnv_render2d_shader_create: no fragment shader matching device format %u",
                             (unsigned)r->caps.shader_format);
    }
    if (match->bindings == NULL && match->binding_count > 0u) {
        return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT,
                             "lnv_render2d_shader_create: bindings is NULL with binding_count %u",
                             (unsigned)match->binding_count);
    }
    for (i = 0u; i < match->binding_count; ++i) {
        const LnvGpuBindingDecl *b = &match->bindings[i];
        if (b->kind != LNV_GPU_BINDING_UNIFORM_BUFFER || b->group != 0u) continue;
        if (b->binding == 0u && b->min_size != (uint32_t)sizeof(LnvR2dFrameParams_)) {
            return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT,
                                 "lnv_render2d_shader_create: FrameParams binding size %u does not match expected %u; recompile with current include/lunivect/shaders/render2d_custom.hlsli",
                                 (unsigned)b->min_size, (unsigned)sizeof(LnvR2dFrameParams_));
        }
        if (b->binding == 1u && b->min_size != LNV_R2D_CLIP_BUF_BYTES) {
            return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT,
                                 "lnv_render2d_shader_create: ClipTable binding size %u does not match expected %u; recompile with current include/lunivect/shaders/render2d_custom.hlsli",
                                 (unsigned)b->min_size, (unsigned)LNV_R2D_CLIP_BUF_BYTES);
        }
    }

    res = lnv_gpu_shader_create(r->device, match, &ps);
    if (res != LNV_OK) return res;

    res = lnv_handle_table_create(&r->shaders, &hid, &payload);
    if (res != LNV_OK) {
        lnv_gpu_shader_destroy(r->device, ps);
        return res;
    }
    rec = (LnvR2dShaderRec_ *)payload;
    memset(rec, 0, sizeof(*rec));
    rec->ps = ps;
    rec->uniform_size = desc->uniform_size;
    if (desc->debug_name != NULL) {
        (void)snprintf(rec->debug_name, sizeof(rec->debug_name), "%s", desc->debug_name);
    }
    out_shader->id = hid;
    return LNV_OK;
}

void lnv_render2d_shader_destroy(LnvRender2D *r, LnvRender2DShader shader)
{
    LnvR2dShaderRec_ *rec;
    if (r == NULL || !r->shaders_init || shader.id == 0u) return;
    if (r->canvas_open) {
        LNV_LOG_ERRORF(r->ctx, "render2d",
                       "lnv_render2d_shader_destroy: cannot destroy shader while a canvas is open");
        return;
    }
    rec = (LnvR2dShaderRec_ *)lnv_handle_table_get(&r->shaders, shader.id);
    if (rec == NULL) return;
    lnv_r2d_shader_release_gpu_(r, rec);
    (void)lnv_handle_table_release(&r->shaders, shader.id);
}

/* ---- Growable reusable buffers --------------------------------------------------------------- */

/* Whether all corners have places. Numbers that are finite in DIP can become infinite in pixels, and a software device never ends
 * with such a triangle (WARP). */
static bool r2d_item_is_finite(const LnvR2dDrawItem_ *it)
{
    const float *m = it->inst.xform_m, *t = it->inst.xform_t_size, *q = it->inst.quad;
    float hx, hy;
    if (it->draw_kind == LNV_R2D_DRAW_PATH) return true;                                /* r2d_emit_path_mesh has looked at it */
    if (it->draw_kind == LNV_R2D_DRAW_RUN) return isfinite(q[0]) && isfinite(q[1]) && isfinite(q[2]) && isfinite(q[3]);   /* a box */
    if (it->draw_kind == LNV_R2D_DRAW_CUSTOM) {
        m = it->custom_inst.xform_m;
        t = it->custom_inst.xform_t_size;
        hx = it->custom_inst.quad_pad[0];
        hy = it->custom_inst.quad_pad[1];
    } else if (it->draw_kind == LNV_R2D_DRAW_YUV) {
        LnvR2dYuvInst_ yuv;
        memcpy(&yuv, &it->inst, sizeof(yuv));
        return isfinite(fabsf(yuv.xform_t_size[0]) + (fabsf(yuv.xform_m[0]) + fabsf(yuv.xform_m[1])) * (yuv.xform_t_size[2] + yuv.meta[0]) +
                        fabsf(yuv.xform_t_size[1]) + (fabsf(yuv.xform_m[2]) + fabsf(yuv.xform_m[3])) * (yuv.xform_t_size[3] + yuv.meta[1]));
    } else {
        hx = fabsf(q[0]) + q[2];
        hy = fabsf(q[1]) + q[3];
    }
    return isfinite(fabsf(t[0]) + fabsf(t[1]) + (fabsf(m[0]) + fabsf(m[1])) * hx + (fabsf(m[2]) + fabsf(m[3])) * hy);
}

LnvResult lnv_r2d_push_item_(LnvRender2D *r, const LnvR2dDrawItem_ *item)
{
    if (!r2d_item_is_finite(item)) return LNV_ERR_LIMIT_EXCEEDED;
    if (r->item_count == r->item_capacity) {
        uint32_t new_cap = r->item_capacity == 0u ? 256u : r->item_capacity * 2u;
        size_t bytes = 0;
        LnvR2dDrawItem_ *grown;
        if (new_cap < r->item_capacity || lnv_mul_overflow_size((size_t)new_cap, sizeof(LnvR2dDrawItem_), &bytes)) {
            return LNV_ERR_OUT_OF_MEMORY;
        }
        grown = (LnvR2dDrawItem_ *)lnv_realloc(r->alloc, r->items, (size_t)r->item_capacity * sizeof(LnvR2dDrawItem_),
                                               bytes, LNV_R2D_ALIGNOF(LnvR2dDrawItem_));
        if (grown == NULL) return LNV_ERR_OUT_OF_MEMORY;
        r->items = grown;
        r->item_capacity = new_cap;
    }
    if (r->pass_count > 1u && (LNV_R2D_IS_PASS_TEX_(item->extra_tex_id) || LNV_R2D_IS_PASS_TEX_(item->mask_tex_id) ||
                               LNV_R2D_IS_PASS_TEX_(item->custom_tex0_id) || LNV_R2D_IS_PASS_TEX_(item->custom_tex1_id))) {
        LnvR2dPassItem_ *pi = (LnvR2dPassItem_ *)lnv_arena_alloc(&r->frame_arena, sizeof(*pi), LNV_R2D_ALIGNOF(LnvR2dPassItem_));
        if (pi == NULL) return LNV_ERR_OUT_OF_MEMORY;
        pi->next = NULL;
        pi->item = r->item_count;
        pi->nth = item->pass_idx < r->pass_count ? r->passes[item->pass_idx].item_count : 0u;
        *r->pass_items_end = pi;
        r->pass_items_end = &pi->next;
    }
    r->items[r->item_count++] = *item;
    if (item->pass_idx < r->pass_count) {
        r->passes[item->pass_idx].item_count++;
        if (item->blend != LNV_CANVAS_BLEND_NORMAL) r->passes[item->pass_idx].blends = true;
        if (item->draw_kind == LNV_R2D_DRAW_PATH) {
            r->passes[item->pass_idx].path_vtx_count += item->path_vtx_count;
        }
    }
    return LNV_OK;
}

LnvResult lnv_r2d_push_path_verts_(LnvRender2D *r, const LnvR2dPathVertex_ *verts, uint32_t count, uint32_t *out_first)
{
    uint32_t need;
    *out_first = r->path_vert_count;
    if (count == 0u) return LNV_OK;
    if (count > UINT32_MAX - r->path_vert_count) return LNV_ERR_OUT_OF_MEMORY;
    need = r->path_vert_count + count;
    if (need > r->path_vert_capacity) {
        uint32_t nc = r->path_vert_capacity == 0u ? 1024u : r->path_vert_capacity * 2u;
        size_t ob = (size_t)r->path_vert_capacity * sizeof(LnvR2dPathVertex_);
        size_t nb = 0u;
        LnvR2dPathVertex_ *grown;
        while (nc < need) {
            if (nc > UINT32_MAX / 2u) {
                nc = need;
                break;
            }
            nc *= 2u;
        }
        if (lnv_mul_overflow_size((size_t)nc, sizeof(LnvR2dPathVertex_), &nb)) return LNV_ERR_OUT_OF_MEMORY;
        grown = (LnvR2dPathVertex_ *)lnv_realloc(r->alloc, r->path_verts, ob, nb, LNV_R2D_ALIGNOF(LnvR2dPathVertex_));
        if (grown == NULL) return LNV_ERR_OUT_OF_MEMORY;
        r->path_verts = grown;
        r->path_vert_capacity = nc;
    }
    if (verts != NULL) memcpy(r->path_verts + r->path_vert_count, verts, (size_t)count * sizeof(LnvR2dPathVertex_));
    r->path_vert_count += count;
    return LNV_OK;
}

/* KI-2233: shrink oversized reusable CPU buffers after consecutive low-usage passes so a one-off huge path does not hold
 * hundreds of megabytes indefinitely. */
#define R2D_BUF_SHRINK_FRAMES 60u
#define R2D_PATH_VERT_BASE_CAP 16384u
#define R2D_ITEM_BASE_CAP 4096u
#define R2D_ARENA_SHRINK_THRESHOLD (4u * 1024u * 1024u)

static uint32_t r2d_next_pow2_u32(uint32_t v, uint32_t floor_cap)
{
    uint32_t c = floor_cap;
    while (c < v && c <= (UINT32_MAX / 2u)) c *= 2u;
    return c < v ? v : c;
}

/* Updates per-GPU-frame high-water mark and returns a shrink target (> 0) after R2D_BUF_SHRINK_FRAMES
 * consecutive GPU frames whose peak single-pass usage stayed <= cap / 4 (KI-2233). */
static size_t r2d_idle_check(LnvR2dIdleTrack_ *tr, size_t used, size_t cap, size_t threshold,
                             size_t floor_cap, bool new_frame, bool had_frame)
{
    size_t want = 0u;
    if (used > tr->frame_peak) tr->frame_peak = used;
    if (!new_frame) return 0u;
    if (had_frame && cap > threshold && tr->frame_peak <= cap / 4u) {
        if (tr->frame_peak > tr->idle_peak) tr->idle_peak = tr->frame_peak;
        if (++tr->idle_frames >= R2D_BUF_SHRINK_FRAMES) {
            want = tr->idle_peak * 2u;
            if (want < floor_cap) want = floor_cap;
            tr->idle_frames = 0u;
            tr->idle_peak = 0u;
        }
    } else {
        tr->idle_frames = 0u;
        tr->idle_peak = 0u;
    }
    tr->frame_peak = 0u;
    return want;
}

static void r2d_reclaim_array(const LnvAllocator *alloc, LnvR2dIdleTrack_ *tr, void **buf,
                              uint32_t *cap, uint32_t used, uint32_t base_cap, size_t elem_size,
                              size_t elem_align, bool new_frame, bool had_frame)
{
    size_t want_sz = r2d_idle_check(tr, (size_t)used, (size_t)(*cap), (size_t)base_cap, (size_t)base_cap,
                                    new_frame, had_frame);
    if (want_sz > 0u) {
        uint32_t want = r2d_next_pow2_u32(want_sz > UINT32_MAX ? UINT32_MAX : (uint32_t)want_sz, base_cap);
        if (want < *cap) {
            void *shrunk = lnv_realloc(alloc, *buf, (size_t)(*cap) * elem_size, (size_t)want * elem_size, elem_align);
            if (shrunk != NULL) {
                *buf = shrunk;
                *cap = want;
            }
        }
    }
}

static void r2d_reclaim_idle_buffers(LnvRender2D *r)
{
    uint64_t cur_frame = lnv_gpu_current_frame(r->device);
    bool new_frame = (cur_frame != r->reclaim_frame);
    bool had_frame = (r->reclaim_frame != 0u);
    void *buf;
    size_t arena_want;

    buf = r->path_verts;
    r2d_reclaim_array(r->alloc, &r->path_vert_idle, &buf, &r->path_vert_capacity, r->path_vert_count,
                      R2D_PATH_VERT_BASE_CAP, sizeof(LnvR2dPathVertex_), LNV_R2D_ALIGNOF(LnvR2dPathVertex_),
                      new_frame, had_frame);
    r->path_verts = (LnvR2dPathVertex_ *)buf;

    buf = r->items;
    r2d_reclaim_array(r->alloc, &r->item_idle, &buf, &r->item_capacity, r->item_count,
                      R2D_ITEM_BASE_CAP, sizeof(LnvR2dDrawItem_), LNV_R2D_ALIGNOF(LnvR2dDrawItem_),
                      new_frame, had_frame);
    r->items = (LnvR2dDrawItem_ *)buf;

    arena_want = r2d_idle_check(&r->arena_idle, lnv_arena_used(&r->frame_arena), lnv_arena_reserved(&r->frame_arena),
                                R2D_ARENA_SHRINK_THRESHOLD, 65536u, new_frame, had_frame);
    if (arena_want > 0u) {
        if (arena_want > R2D_ARENA_SHRINK_THRESHOLD) arena_want = R2D_ARENA_SHRINK_THRESHOLD;
        lnv_arena_destroy(&r->frame_arena);
        lnv_arena_init(&r->frame_arena, r->alloc, arena_want, 0u);
    }

    if (new_frame) r->reclaim_frame = cur_frame;
}

/* ---- Size-bucketed offscreen layer texture pool & pass graph (T2-R2D-02, RFC-0007 §6) -------- */

static uint32_t r2d_bucket_dim(uint32_t v, uint32_t max_dim)
{
    uint32_t b;
    if (v <= 64u) {
        b = 64u;
    } else if (v <= 256u) {
        b = (v + 63u) & ~63u; /* 64, 128, 192, 256 */
    } else {
        b = 256u;
        while (b < v && b < max_dim && b <= (UINT32_MAX / 2u)) {
            b *= 2u;
        }
        if (b < v) b = v;
    }
    if (b > max_dim) b = max_dim;
    return b;
}

static void r2d_layer_pool_reclaim_idle(LnvRender2D *r)
{
    uint64_t cur_frame = lnv_gpu_current_frame(r->device);
    uint64_t done_frame = lnv_gpu_completed_frame(r->device);
    uint32_t i = 0u;
    while (i < r->layer_pool_count) {
        LnvR2dLayerTex_ *lt = &r->layer_pool[i];
        if (!lt->in_use_in_canvas && lt->last_used_frame <= done_frame &&
            cur_frame >= lt->last_used_frame + (uint64_t)LNV_R2D_LAYER_POOL_IDLE_FRAMES) {
            if (lt->tex.id != 0u) {
                lnv_gpu_texture_destroy(r->device, lt->tex);
            }
            r->layer_pool_count--;
            if (i < r->layer_pool_count) {
                r->layer_pool[i] = r->layer_pool[r->layer_pool_count];
            }
            continue;
        }
        ++i;
    }
}

/* What the canvas that is finished took from the pool. */
static void r2d_layer_pool_count_(const LnvRender2D *r, LnvRender2DStats *stats)
{
    uint32_t i;
    for (i = 0u; i < r->layer_pool_count; ++i) {
        const LnvR2dLayerTex_ *lt = &r->layer_pool[i];
        const LnvGpuFormatInfo *fi = lnv_gpu_format_info(lt->format);
        if (!lt->in_use_in_canvas || fi == NULL) continue;
        stats->layer_textures++;
        stats->layer_bytes += (uint64_t)lt->width * lt->height * fi->bytes_per_pixel;
    }
}

static void r2d_layer_pool_finish_canvas(LnvRender2D *r, bool aborted)
{
    uint32_t i;
    for (i = 0u; i < r->layer_pool_count; ++i) {
        if (r->layer_pool[i].in_use_in_canvas) {
            if (aborted) {
                r->layer_pool[i].last_used_frame = r->layer_pool[i].prev_used_frame;
            }
            r->layer_pool[i].in_use_in_canvas = false;
        }
    }
    if (aborted) {
        lnv_r2d_atlas_flush_dedicated_destroys_(r);
    }
}

static LnvResult r2d_ensure_pass_cap(LnvRender2D *r, uint32_t need)
{
    if (need <= r->pass_cap) return LNV_OK;
    {
        uint32_t nc = r->pass_cap == 0u ? 8u : r->pass_cap * 2u;
        size_t ob = (size_t)r->pass_cap * sizeof(LnvR2dPass_);
        size_t nb = 0u;
        LnvR2dPass_ *grown;
        while (nc < need) {
            if (nc > UINT32_MAX / 2u) return LNV_ERR_OUT_OF_MEMORY;
            nc *= 2u;
        }
        if (lnv_mul_overflow_size((size_t)nc, sizeof(LnvR2dPass_), &nb)) return LNV_ERR_OUT_OF_MEMORY;
        grown = (LnvR2dPass_ *)lnv_realloc(r->alloc, r->passes, ob, nb, LNV_R2D_ALIGNOF(LnvR2dPass_));
        if (grown == NULL) return LNV_ERR_OUT_OF_MEMORY;
        r->passes = grown;
        r->pass_cap = nc;
    }
    return LNV_OK;
}

LnvResult lnv_r2d_pass_acquire_(LnvRender2D *r, LnvGpuFormat fmt, bool is_mask, int32_t origin_x, int32_t origin_y,
                                uint32_t w, uint32_t h, uint32_t *out_pass_idx)
{
    uint32_t pidx;
    LnvR2dPass_ *p;
    LnvResult res;

    *out_pass_idx = 0u;
    if (w == 0u || h == 0u) return LNV_ERR_INVALID_ARGUMENT;

    res = r2d_ensure_pass_cap(r, r->pass_count + 1u);
    if (res != LNV_OK) return res;

    pidx = r->pass_count++;
    p = &r->passes[pidx];
    memset(p, 0, sizeof(*p));
    p->tex.id = LNV_R2D_PASS_TEX_(pidx);
    p->format = fmt;
    p->origin_x = origin_x;
    p->origin_y = origin_y;
    p->width = w;
    p->height = h;
    p->tex_w = r2d_bucket_dim(w, r->caps.max_texture_2d);
    p->tex_h = r2d_bucket_dim(h, r->caps.max_texture_2d);
    p->item_count = 0u;
    p->path_vtx_count = 0u;
    p->is_mask = is_mask;
    p->active = true;

    *out_pass_idx = pidx;
    return LNV_OK;
}

void lnv_r2d_pass_complete_(LnvRender2D *r, uint32_t pass_idx)
{
    if (r->pass_last_run != 0u) r->passes[r->pass_last_run].next_run = pass_idx;
    else r->pass_first_run = pass_idx;
    r->pass_last_run = pass_idx;
}

void lnv_r2d_pass_discard_empty_(LnvRender2D *r, uint32_t pass_idx)
{
    if (r == NULL || pass_idx == 0u || pass_idx >= r->pass_count) return;
    r->passes[pass_idx].active = false;
}

LnvResult lnv_r2d_push_clip_(LnvRender2D *r, const LnvR2dClipEntry_ *clip, uint32_t *out_chunk, uint32_t *out_index)
{
    uint32_t id;
    if (r->clip_count == r->clip_capacity) {
        uint32_t new_cap = r->clip_capacity == 0u ? 32u : r->clip_capacity * 2u;
        size_t bytes = 0;
        LnvR2dClipEntry_ *grown;
        if (new_cap < r->clip_capacity || lnv_mul_overflow_size((size_t)new_cap, sizeof(LnvR2dClipEntry_), &bytes)) {
            return LNV_ERR_OUT_OF_MEMORY;
        }
        grown = (LnvR2dClipEntry_ *)lnv_realloc(r->alloc, r->clips, (size_t)r->clip_capacity * sizeof(LnvR2dClipEntry_),
                                                bytes, LNV_R2D_ALIGNOF(LnvR2dClipEntry_));
        if (grown == NULL) return LNV_ERR_OUT_OF_MEMORY;
        r->clips = grown;
        r->clip_capacity = new_cap;
    }
    id = r->clip_count++;
    r->clips[id] = *clip;
    *out_chunk = id / LNV_R2D_CLIPS_PER_CHUNK;
    *out_index = (id % LNV_R2D_CLIPS_PER_CHUNK) + 1u; /* 1..203 */
    return LNV_OK;
}

/* ---- Gradient ramp cache --------------------------------------------------------------------- */

static uint64_t r2d_grad_hash(const uint8_t *key, uint32_t size, uint32_t spread)
{
    uint64_t h = (14695981039346656037ULL ^ (uint64_t)spread) * 1099511628211ULL;
    uint32_t i;
    for (i = 0u; i < size; ++i) h = (h ^ (uint64_t)key[i]) * 1099511628211ULL;
    return h;
}

static uint8_t r2d_float_to_u8(float v)
{
    int iv;
    if (v <= 0.0f) return 0u;
    if (v >= 1.0f) return 255u;
    iv = (int)(v * 255.0f + 0.5f);
    if (iv < 0) iv = 0;
    if (iv > 255) iv = 255;
    return (uint8_t)iv;
}

uint16_t lnv_r2d_half_(float v)
{
    uint32_t b, m;
    memcpy(&b, &v, sizeof(b));
    m = b & 0x7FFFFFFFu;
    if (m >= 0x477FE000u) m = 0x7BFFu;   /* the largest there is, for NaN too */
    else if (m < 0x38800000u) m = (uint32_t)(fabsf(v) * 16777216.0f + 0.5f);
    else m = (m - 0x38000000u + 0x1000u) >> 13;
    return (uint16_t)(((b >> 16) & 0x8000u) | m);
}

static void r2d_rasterize_ramp_row(LnvCanvas *c, uint8_t *dst, const LnvPaint *p)
{
    const uint32_t count = p->stop_count;
    uint32_t x, k, seg = 0u;
    float col[LNV_CANVAS_MAX_GRADIENT_STOPS][4], v[4];
    for (k = 0u; k < count; ++k) lnv_r2d_paint_color_(c, p, k, 1.0f, col[k]);
    for (x = 0u; x < LNV_R2D_RAMP_WIDTH; ++x) {
        float t = (float)x / (float)(LNV_R2D_RAMP_WIDTH - 1u);
        if (t <= lnv_r2d_stop_(p, 0u)->offset) {
            memcpy(v, col[0], sizeof(v));
        } else if (t >= lnv_r2d_stop_(p, count - 1u)->offset) {
            memcpy(v, col[count - 1u], sizeof(v));
        } else {
            float span, frac;
            while (seg + 1u < count - 1u && lnv_r2d_stop_(p, seg + 1u)->offset < t) ++seg;
            span = lnv_r2d_stop_(p, seg + 1u)->offset - lnv_r2d_stop_(p, seg)->offset;
            frac = span > 1e-6f ? lnv_clampf((t - lnv_r2d_stop_(p, seg)->offset) / span, 0.0f, 1.0f) : 1.0f;
            /* Interpolate in premultiplied sRGB space (CSS Color 4 / RFC-0007). */
            for (k = 0u; k < 4u; ++k) v[k] = col[seg][k] + (col[seg + 1u][k] - col[seg][k]) * frac;
        }
        for (k = 0u; k < 4u; ++k) {
            if (c->extended) {
                const uint16_t h = lnv_r2d_half_(v[k]);
                memcpy(dst + x * 8u + k * 2u, &h, sizeof(h));
            } else {
                dst[x * 4u + k] = r2d_float_to_u8(v[k]);
            }
        }
    }
}

#define LNV_R2D_GRAD_EMPTY UINT32_MAX
#define R2D_GRAD_KEY_MAX (LNV_CANVAS_MAX_GRADIENT_STOPS * (uint32_t)sizeof(LnvWideStop))

static void r2d_ramps_index(const LnvRender2D *r, LnvR2dRamps_ *t)
{
    const uint32_t mask = r->grad_hash_cap - 1u;
    uint32_t i;
    for (i = 0u; i < r->grad_hash_cap; ++i) t->slots[i] = LNV_R2D_GRAD_EMPTY;
    for (i = 0u; i < t->used; ++i) {
        uint32_t slot = (uint32_t)t->entries[i].hash & mask;
        if (t->entries[i].key_size == 0u) continue;
        while (t->slots[slot] != LNV_R2D_GRAD_EMPTY) slot = (slot + 1u) & mask;
        t->slots[slot] = i;
    }
}

static LnvResult r2d_ramps_create(LnvRender2D *r, LnvR2dRamps_ *t, bool wide)
{
    const uint32_t pitch = LNV_R2D_RAMP_WIDTH * (wide ? 8u : 4u);
    size_t rows = 0u, index = 0u, bytes = 0u;
    LnvGpuTextureDesc td;
    LnvGpuTextureData tdata;
    LnvResult res;
    if (t->pixels == NULL) {
        if (lnv_mul_overflow_size((size_t)r->grad_capacity, pitch + sizeof(LnvR2dGradEntry_) + R2D_GRAD_KEY_MAX, &rows) ||
            lnv_mul_overflow_size((size_t)r->grad_hash_cap, sizeof(uint32_t), &index) || lnv_add_overflow_size(rows, index, &bytes)) {
            return LNV_ERR_OUT_OF_MEMORY;
        }
        t->pixels = (uint8_t *)lnv_r2d_alloc_zero_(r->alloc, bytes, 16u);
        if (t->pixels == NULL) return LNV_ERR_OUT_OF_MEMORY;
        t->bytes = bytes;
        t->entries = (LnvR2dGradEntry_ *)(void *)(t->pixels + (size_t)r->grad_capacity * pitch);
        t->slots = (uint32_t *)(void *)(t->entries + r->grad_capacity);
        t->keys = (uint8_t *)(t->slots + r->grad_hash_cap);
        r2d_ramps_index(r, t);
    }
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = wide ? LNV_GPU_FORMAT_RGBA16_FLOAT : LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = LNV_R2D_RAMP_WIDTH;
    td.height = r->grad_capacity;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST;
    td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
    td.array_layers = 1u;
    td.debug_name = "render2d.ramp";
    tdata.data = t->pixels;
    tdata.row_pitch = pitch;
    res = lnv_gpu_texture_create(r->device, &td, &tdata, &t->tex);
    if (res == LNV_OK) t->pitch = pitch;
    return res;
}

/* For src/app, which declares them too: */
LNV_EXTERN_C_BEGIN
float lnv_r2d_take_light_(LnvRender2D *r);
uint64_t lnv_r2d_take_plain_(LnvRender2D *r);
LNV_EXTERN_C_END

/* The brightest since the last call. App decides with it whether the screen needs light above white. */
float lnv_r2d_take_light_(LnvRender2D *r)
{
    const float light = r->light;
    r->light = 0.0f;
    return light;
}

#if defined(LNV_DEBUG)
/* The floating-point texture that was drawn into last as if its values were linear, or 0. App warns with it when a frame callback
 * forgets LnvAppFrame::encoding. */
uint64_t lnv_r2d_take_plain_(LnvRender2D *r)
{
    const uint64_t id = r->plain_target;
    r->plain_target = 0u;
    return id;
}
#endif

LnvResult lnv_r2d_grad_acquire_(LnvRender2D *r, const LnvPaint *paint, uint32_t *out_row)
{
    LnvR2dRamps_ *t = &r->ramps[r->canvas.extended ? 1 : 0];
    const uint32_t mask = r->grad_hash_cap - 1u;
    uint8_t key[R2D_GRAD_KEY_MAX];
    LnvR2dGradEntry_ now, *e;
    float light = r->light;
    uint32_t slot, row, i;

    if (t->pitch == 0u) {
        LnvResult res = r2d_ramps_create(r, t, r->canvas.extended);
        if (res != LNV_OK) return res;
    }
    now.stride = (paint->kind & LNV_PAINT_WIDE) != 0u ? (uint32_t)sizeof(LnvWideStop) : (uint32_t)sizeof(LnvGradientStop);
    now.key_size = paint->stop_count * now.stride;
    now.spread = paint->spread;
    now.last_pass_seq = r->pass_seq;
    now.headroom = now.stride == (uint32_t)sizeof(LnvWideStop) ? r->canvas.headroom : 1.0f;
    now.light = 0.0f;
    memcpy(key, paint->stops, now.key_size);
    now.hash = r2d_grad_hash(key, now.key_size, now.spread);

    /* O(1) open-addressing lookup (zero tombstones; load factor <= 0.5). */
    for (slot = (uint32_t)now.hash & mask; t->slots[slot] != LNV_R2D_GRAD_EMPTY; slot = (slot + 1u) & mask) {
        row = t->slots[slot];
        e = &t->entries[row];
        if (e->hash == now.hash && e->spread == now.spread && e->stride == now.stride && e->key_size == now.key_size && e->headroom == now.headroom &&
            memcmp(t->keys + (size_t)row * R2D_GRAD_KEY_MAX, key, now.key_size) == 0) {
            if (e->last_pass_seq != r->pass_seq) {
                e->last_pass_seq = r->pass_seq;
                r->pass_grad_used++;
            }
            r->light = lnv_maxf(light, e->light);
            *out_row = row;
            return LNV_OK;
        }
    }

    row = t->used;
    if (row >= r->grad_capacity) {   /* the one that has not been drawn for the longest time */
        uint64_t oldest_seq = r->pass_seq;
        for (i = 0u; i < r->grad_capacity; ++i) {
            if (t->entries[i].last_pass_seq < oldest_seq) {
                oldest_seq = t->entries[i].last_pass_seq;
                row = i;
            }
        }
        if (row >= r->grad_capacity) return LNV_ERR_LIMIT_EXCEEDED;
        t->entries[row] = now;
        r2d_ramps_index(r, t);
    } else {
        t->used++;
        t->entries[row] = now;
        t->slots[slot] = row;
    }
    memcpy(t->keys + (size_t)row * R2D_GRAD_KEY_MAX, key, now.key_size);
    r->pass_grad_used++;
    r->light = 0.0f;
    r2d_rasterize_ramp_row(&r->canvas, t->pixels + (size_t)row * t->pitch, paint);
    t->entries[row].light = r->light;
    r->light = lnv_maxf(light, r->light);
    if (t->dirty_lo >= t->dirty_hi) {
        t->dirty_lo = row;
        t->dirty_hi = row + 1u;
    } else {
        if (row < t->dirty_lo) t->dirty_lo = row;
        if (row + 1u > t->dirty_hi) t->dirty_hi = row + 1u;
    }
    *out_row = row;
    return LNV_OK;
}

/* ---- Lifecycle ------------------------------------------------------------------------------- */

static void r2d_clear_caches_on_recovery(LnvRender2D *r)
{
    uint32_t i;
    for (i = 0u; i < 2u; ++i) {
        LnvR2dRamps_ *t = &r->ramps[i];
        if (t->pixels == NULL) continue;
        memset(t->pixels, 0, (size_t)r->grad_capacity * t->pitch);
        memset(t->entries, 0, (size_t)r->grad_capacity * sizeof(t->entries[0]));
        t->used = 0u;
        t->dirty_lo = t->dirty_hi = 0u;
        r2d_ramps_index(r, t);
    }
    r->dummy_dirty = true;
    for (i = 0u; i < r->layer_pool_count; ++i) {
        r->layer_pool[i].last_used_frame = 0u;
        r->layer_pool[i].prev_used_frame = 0u;
        r->layer_pool[i].in_use_in_canvas = false;
    }
#if defined(LNV_HAS_TEXT)
    lnv_r2d_glyph_on_recovery_(r);
#endif
}

LnvResult lnv_render2d_create(LnvGpuDevice *device, const LnvRender2DDesc *desc, LnvRender2D **out_render2d)
{
    LnvContext *ctx;
    const LnvAllocator *alloc;
    LnvGpuCaps caps;
    LnvRender2DDesc d;
    LnvRender2D *r;
    uint32_t page_size, layers_a8, layers_rgba, max_arrays, grad_cap, need_layers;
    LnvGpuShaderDesc vs_desc, ps_desc, path_vs_desc, path_ps_desc, custom_vs_desc;
    LnvGpuSamplerDesc sd;
    LnvGpuTextureDesc td;
    LnvGpuTextureData tdata;
    LnvGpuBufferDesc bd;
    uint8_t zero4[4] = {0u, 0u, 0u, 0u};
    uint8_t zero256[LNV_CANVAS_MAX_CUSTOM_UNIFORM_SIZE];
    uint8_t ff1[1] = {255u};
    uint8_t *zero_clip = NULL;
    LnvResult res;

    if (out_render2d != NULL) *out_render2d = NULL;
    if (device == NULL || out_render2d == NULL) return LNV_ERR_INVALID_ARGUMENT;

    ctx = lnv_gpu_device_context(device);
    alloc = lnv_context_allocator(ctx);

    if (lnv_gpu_device_is_lost(device)) {
        return lnv_context_fail(ctx, LNV_ERR_DEVICE_LOST, "lnv_render2d_create: GPU device is lost");
    }

    memset(&d, 0, sizeof(d));
    if (desc != NULL) {
        if (!LNV_DESC_HAS(desc, LnvRender2DDesc, flags)) {
            return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_render2d_create: desc->size %u is too small", (unsigned)desc->size);
        }
        d = *desc;
    }
    if (d.flags != 0u) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_render2d_create: flags must be 0");
    }

    caps = lnv_gpu_caps_init();
    res = lnv_gpu_device_caps(device, &caps);
    if (res != LNV_OK) return lnv_context_fail(ctx, res, "lnv_render2d_create: failed to query GPU caps");

    page_size = d.atlas_page_size == 0u ? 1024u : d.atlas_page_size;
    if (!r2d_is_pow2_u32(page_size) || page_size < 256u || page_size > 4096u || page_size > caps.max_texture_2d) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_render2d_create: atlas_page_size must be a power of two in 256..4096");
    }
    layers_a8 = d.atlas_layers == 0u ? 4u : d.atlas_layers;
    layers_rgba = d.atlas_layers == 0u ? 2u : d.atlas_layers;
    need_layers = layers_a8 > layers_rgba ? layers_a8 : layers_rgba;
    if (caps.max_texture_array_layers < need_layers) {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                "lnv_render2d_create: device max_texture_array_layers (%u) < %u",
                                (unsigned)caps.max_texture_array_layers, (unsigned)need_layers);
    }
    max_arrays = d.atlas_max_arrays == 0u ? 2u : d.atlas_max_arrays;
    if (max_arrays < 1u || max_arrays > 2u) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_render2d_create: atlas_max_arrays must be 1..2");
    }
    grad_cap = d.gradient_cache_size == 0u ? 256u : d.gradient_cache_size;
    if (grad_cap < 1u || grad_cap > 4096u || grad_cap > caps.max_texture_2d) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_render2d_create: gradient_cache_size must be in 1..4096");
    }

    if (!lnv_shader_render2d_vs_main(caps.shader_format, &vs_desc) ||
        !lnv_shader_render2d_ps_main(caps.shader_format, &ps_desc) ||
        !lnv_shader_render2d_vs_path(caps.shader_format, &path_vs_desc) ||
        !lnv_shader_render2d_ps_path(caps.shader_format, &path_ps_desc) ||
        !lnv_shader_render2d_vs_custom(caps.shader_format, &custom_vs_desc)) {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                "lnv_render2d_create: no built-in shaders for device shader format %u",
                                (unsigned)caps.shader_format);
    }

    r = (LnvRender2D *)lnv_r2d_alloc_zero_(alloc, sizeof(LnvRender2D), LNV_R2D_ALIGNOF(LnvRender2D));
    if (r == NULL) return LNV_ERR_OUT_OF_MEMORY;
    lnv_context_object_created(ctx);

    r->device = device;
    r->ctx = ctx;
    r->alloc = alloc;
    r->caps = caps;
    r->device_gen = lnv_gpu_device_generation(device);
    r->atlas_page_size = page_size;
    r->atlas_layers_a8 = layers_a8;
    r->atlas_layers_rgba = layers_rgba;
    r->atlas_max_arrays = max_arrays;
    r->grad_capacity = grad_cap;
    lnv_arena_init(&r->frame_arena, alloc, 65536u, 0u);

    res = lnv_r2d_atlas_init_(r);
    if (res != LNV_OK) {
        lnv_render2d_destroy(r);
        return res;
    }

    res = lnv_handle_table_init(&r->shaders, alloc, sizeof(LnvR2dShaderRec_), LNV_R2D_ALIGNOF(LnvR2dShaderRec_),
                                LNV_HANDLE_TAG_RENDER2D_SHADER, LNV_R2D_MAX_SHADERS);
    if (res != LNV_OK) {
        lnv_render2d_destroy(r);
        return res;
    }
    r->shaders_init = true;

    r->grad_hash_cap = 16u;
    while (r->grad_hash_cap < grad_cap * 2u) r->grad_hash_cap <<= 1u;

    res = lnv_gpu_shader_create(device, &vs_desc, &r->vs);
    if (res != LNV_OK) { lnv_render2d_destroy(r); return res; }
    res = lnv_gpu_shader_create(device, &ps_desc, &r->ps);
    if (res != LNV_OK) { lnv_render2d_destroy(r); return res; }
    res = lnv_gpu_shader_create(device, &path_vs_desc, &r->path_vs);
    if (res != LNV_OK) { lnv_render2d_destroy(r); return res; }
    res = lnv_gpu_shader_create(device, &path_ps_desc, &r->path_ps);
    if (res != LNV_OK) { lnv_render2d_destroy(r); return res; }
    res = lnv_gpu_shader_create(device, &custom_vs_desc, &r->custom_vs);
    if (res != LNV_OK) { lnv_render2d_destroy(r); return res; }

    memset(&sd, 0, sizeof(sd));
    sd.size = (uint32_t)sizeof(sd);
    sd.min_filter = LNV_GPU_FILTER_LINEAR;
    sd.mag_filter = LNV_GPU_FILTER_LINEAR;
    sd.mip_filter = LNV_GPU_FILTER_NEAREST;
    sd.address_u = LNV_GPU_ADDRESS_CLAMP_TO_EDGE;
    sd.address_v = LNV_GPU_ADDRESS_CLAMP_TO_EDGE;
    sd.address_w = LNV_GPU_ADDRESS_CLAMP_TO_EDGE;
    sd.debug_name = "render2d.smp_linear";
    res = lnv_gpu_sampler_create(device, &sd, &r->smp_linear);
    if (res != LNV_OK) { lnv_render2d_destroy(r); return res; }

    sd.min_filter = LNV_GPU_FILTER_NEAREST;
    sd.mag_filter = LNV_GPU_FILTER_NEAREST;
    sd.debug_name = "render2d.smp_nearest";
    res = lnv_gpu_sampler_create(device, &sd, &r->smp_nearest);
    if (res != LNV_OK) { lnv_render2d_destroy(r); return res; }

    res = r2d_ramps_create(r, &r->ramps[0], false);
    if (res != LNV_OK) { lnv_render2d_destroy(r); return res; }

    /* Dummy 1x1x1 A8 and RGBA8 texture arrays + 1x1 2D texture for unbound slots. */
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_R8_UNORM;
    td.width = 1u;
    td.height = 1u;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST;
    td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY;
    td.array_layers = 1u;
    td.debug_name = "render2d.dummy_a8_arr";
    tdata.data = zero4;
    tdata.row_pitch = 1u;
    res = lnv_gpu_texture_create(device, &td, &tdata, &r->dummy_a8_arr);
    if (res != LNV_OK) { lnv_render2d_destroy(r); return res; }

    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.debug_name = "render2d.dummy_rgba_arr";
    tdata.row_pitch = 4u;
    res = lnv_gpu_texture_create(device, &td, &tdata, &r->dummy_rgba_arr);
    if (res != LNV_OK) { lnv_render2d_destroy(r); return res; }

    td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
    td.debug_name = "render2d.dummy_rgba_2d";
    res = lnv_gpu_texture_create(device, &td, &tdata, &r->dummy_rgba_2d);
    if (res != LNV_OK) { lnv_render2d_destroy(r); return res; }

    td.format = LNV_GPU_FORMAT_R8_UNORM;
    td.debug_name = "render2d.dummy_r8_2d";
    tdata.data = ff1;
    tdata.row_pitch = 1u;
    res = lnv_gpu_texture_create(device, &td, &tdata, &r->dummy_r8_2d);
    if (res != LNV_OK) { lnv_render2d_destroy(r); return res; }

    /* Persistent zeroed ClipTable uniform buffer for clip-free passes. */
    zero_clip = (uint8_t *)lnv_r2d_alloc_zero_(alloc, LNV_R2D_CLIP_BUF_BYTES, 16u);
    if (zero_clip == NULL) {
        lnv_render2d_destroy(r);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = LNV_R2D_CLIP_BUF_BYTES;
    bd.usage = LNV_GPU_BUFFER_UNIFORM | LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_GPU;
    bd.debug_name = "render2d.empty_clips";
    res = lnv_gpu_buffer_create(device, &bd, zero_clip, &r->empty_clip_buf);
    lnv_free(alloc, zero_clip, LNV_R2D_CLIP_BUF_BYTES, 16u);
    if (res != LNV_OK) { lnv_render2d_destroy(r); return res; }

    memset(zero256, 0, sizeof(zero256));
    bd.byte_size = LNV_CANVAS_MAX_CUSTOM_UNIFORM_SIZE;
    bd.debug_name = "render2d.empty_custom_ubuf";
    res = lnv_gpu_buffer_create(device, &bd, zero256, &r->empty_custom_ubuf);
    if (res != LNV_OK) { lnv_render2d_destroy(r); return res; }

    *out_render2d = r;
    return LNV_OK;
}

void lnv_render2d_destroy(LnvRender2D *r)
{
    uint32_t fi, bi;
    const LnvAllocator *alloc;
    if (r == NULL) return;
    alloc = r->alloc;

    if (r->kept != NULL) r->kept->destroy(r);
    if (r->fx != NULL) r->fx->destroy(r);
    if (r->output != NULL) r->output_destroy(r);
    lnv_r2d_atlas_destroy_(r);
    if (r->shaders_init) {
        uint32_t cursor = 0u;
        uint64_t h = 0u;
        void *payload = NULL;
        while (lnv_handle_table_next(&r->shaders, &cursor, &h, &payload)) {
            lnv_r2d_shader_release_gpu_(r, (LnvR2dShaderRec_ *)payload);
        }
        lnv_handle_table_destroy(&r->shaders);
        r->shaders_init = false;
    }
    for (fi = 0u; fi < r->layer_pool_count; ++fi) {
        if (r->layer_pool[fi].tex.id != 0u) {
            lnv_gpu_texture_destroy(r->device, r->layer_pool[fi].tex);
        }
    }
    if (r->layer_pool != NULL) {
        lnv_free(alloc, r->layer_pool, (size_t)r->layer_pool_cap * sizeof(LnvR2dLayerTex_),
                 LNV_R2D_ALIGNOF(LnvR2dLayerTex_));
    }
    if (r->passes != NULL) {
        lnv_free(alloc, r->passes, (size_t)r->pass_cap * sizeof(LnvR2dPass_), LNV_R2D_ALIGNOF(LnvR2dPass_));
    }
    for (fi = 0u; fi < LNV_R2D_TARGET_FMT_COUNT; ++fi) {
        for (bi = 0u; bi < LNV_R2D_BLEND_STATE_COUNT; ++bi) {
            if (r->pipelines[fi][bi].id != 0u) {
                lnv_gpu_pipeline_destroy(r->device, r->pipelines[fi][bi]);
            }
            if (r->path_pipelines[fi][bi].id != 0u) {
                lnv_gpu_pipeline_destroy(r->device, r->path_pipelines[fi][bi]);
            }
            if (r->yuv_pipelines[fi][bi].id != 0u) {
                lnv_gpu_pipeline_destroy(r->device, r->yuv_pipelines[fi][bi]);
            }
        }
    }
    if (r->empty_custom_ubuf.id != 0u) lnv_gpu_buffer_destroy(r->device, r->empty_custom_ubuf);
    if (r->empty_clip_buf.id != 0u) lnv_gpu_buffer_destroy(r->device, r->empty_clip_buf);
    if (r->dummy_r8_2d.id != 0u) lnv_gpu_texture_destroy(r->device, r->dummy_r8_2d);
    if (r->dummy_rgba_2d.id != 0u) lnv_gpu_texture_destroy(r->device, r->dummy_rgba_2d);
    if (r->dummy_rgba_arr.id != 0u) lnv_gpu_texture_destroy(r->device, r->dummy_rgba_arr);
    if (r->dummy_a8_arr.id != 0u) lnv_gpu_texture_destroy(r->device, r->dummy_a8_arr);
    for (fi = 0u; fi < 2u; ++fi) {
        if (r->ramps[fi].tex.id != 0u) lnv_gpu_texture_destroy(r->device, r->ramps[fi].tex);
        if (r->ramps[fi].pixels != NULL) lnv_free(alloc, r->ramps[fi].pixels, r->ramps[fi].bytes, 16u);
    }
    if (r->smp_nearest.id != 0u) lnv_gpu_sampler_destroy(r->device, r->smp_nearest);
    if (r->smp_linear.id != 0u) lnv_gpu_sampler_destroy(r->device, r->smp_linear);
#if LNV_RENDER2D_HAS_FILTERS
    lnv_r2d_filter_destroy_(r);
    lnv_r2d_shader_release_gpu_(r, &r->backdrop_shader);
    lnv_r2d_shader_release_gpu_(r, &r->glass_shader);
#endif
    if (r->filter_vs.id != 0u) lnv_gpu_shader_destroy(r->device, r->filter_vs);
    if (r->yuv_ps.id != 0u) lnv_gpu_shader_destroy(r->device, r->yuv_ps);
    if (r->yuv_vs.id != 0u) lnv_gpu_shader_destroy(r->device, r->yuv_vs);
    if (r->custom_vs.id != 0u) lnv_gpu_shader_destroy(r->device, r->custom_vs);
    if (r->path_ps.id != 0u) lnv_gpu_shader_destroy(r->device, r->path_ps);
    if (r->path_vs.id != 0u) lnv_gpu_shader_destroy(r->device, r->path_vs);
    if (r->ps.id != 0u) lnv_gpu_shader_destroy(r->device, r->ps);
    if (r->vs.id != 0u) lnv_gpu_shader_destroy(r->device, r->vs);

    if (r->clips != NULL) {
        lnv_free(alloc, r->clips, (size_t)r->clip_capacity * sizeof(LnvR2dClipEntry_), LNV_R2D_ALIGNOF(LnvR2dClipEntry_));
    }
    if (r->path_verts != NULL) {
        lnv_free(alloc, r->path_verts, (size_t)r->path_vert_capacity * sizeof(LnvR2dPathVertex_),
                 LNV_R2D_ALIGNOF(LnvR2dPathVertex_));
    }
    if (r->items != NULL) {
        lnv_free(alloc, r->items, (size_t)r->item_capacity * sizeof(LnvR2dDrawItem_), LNV_R2D_ALIGNOF(LnvR2dDrawItem_));
    }
    lnv_arena_destroy(&r->frame_arena);
#if defined(LNV_HAS_TEXT)
    lnv_r2d_glyph_destroy_(r);
#endif
    lnv_context_object_destroyed(r->ctx);
    lnv_free(alloc, r, sizeof(LnvRender2D), LNV_R2D_ALIGNOF(LnvRender2D));
}

/* ---- Begin / End ----------------------------------------------------------------------------- */

LnvResult lnv_render2d_begin(LnvRender2D *r, const LnvRender2DTarget *target, LnvCanvas **out_canvas)
{
    LnvGpuTextureDesc td;
    float scale;
    uint64_t gen;
    LnvGpuEncoding encoding = LNV_GPU_ENCODING_FROM_FORMAT;
    float white_nits = LNV_R2D_WHITE_NITS, headroom = 1.0f;
    LnvResult res;

    if (out_canvas != NULL) *out_canvas = NULL;
    if (r == NULL || target == NULL || out_canvas == NULL) {
        return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT, "lnv_render2d_begin: NULL argument");
    }
    if (!LNV_DESC_HAS(target, LnvRender2DTarget, time_ns)) {
        return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT, "lnv_render2d_begin: target->size %u is too small",
                             (unsigned)target->size);
    }
    if (r->canvas_open) {
        return lnv_r2d_fail_(r, LNV_ERR_PRECONDITION, "lnv_render2d_begin: a canvas is already open");
    }
    if (target->load != LNV_GPU_LOAD_CLEAR && target->load != LNV_GPU_LOAD_LOAD &&
        target->load != LNV_GPU_LOAD_DONT_CARE) {
        return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT, "lnv_render2d_begin: invalid load op %u",
                             (unsigned)target->load);
    }
    scale = target->content_scale == 0.0f ? 1.0f : target->content_scale;
    if (!isfinite(scale) || scale <= 0.0f) {
        return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT, "lnv_render2d_begin: content_scale must be finite and > 0");
    }

    if (LNV_DESC_HAS(target, LnvRender2DTarget, encoding)) encoding = target->encoding;
    if (encoding > LNV_GPU_ENCODING_EXTENDED_SRGB) {
        return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT, "lnv_render2d_begin: unknown encoding %u", (unsigned)encoding);
    }
    if (LNV_DESC_HAS(target, LnvRender2DTarget, white_nits) && target->white_nits > 0.0f) {   /* false for NaN */
        white_nits = lnv_clampf(target->white_nits, 1.0f, 10000.0f);
    }
    if (LNV_DESC_HAS(target, LnvRender2DTarget, headroom) && encoding == LNV_GPU_ENCODING_EXTENDED_SRGB &&
        target->headroom > 1.0f && isfinite(target->headroom)) {
        headroom = lnv_minf(target->headroom, 50.0f);
    }

    /* Validate device state, owner thread, and open GPU frame through RFC-0009 frame queries. */
    if (lnv_gpu_device_is_lost(r->device)) {
        return lnv_r2d_fail_(r, LNV_ERR_DEVICE_LOST, "lnv_render2d_begin: GPU device is lost");
    }
    if (lnv_gpu_current_frame(r->device) == 0u) {
        return lnv_r2d_fail_(r, LNV_ERR_PRECONDITION,
                             "lnv_render2d_begin: no open GPU frame (or called off owner thread)");
    }

    res = lnv_gpu_texture_desc(r->device, target->texture, &td);
    if (res != LNV_OK) return res;
    if (td.dimension != LNV_GPU_TEXTURE_DIMENSION_2D || (td.usage & LNV_GPU_TEXTURE_RENDER_TARGET) == 0u ||
        !r2d_is_user_target_format(td.format)) {
        return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT,
                             "lnv_render2d_begin: target texture must be 2D RENDER_TARGET in RGBA8/BGRA8/RGBA16F");
    }
    if (encoding == LNV_GPU_ENCODING_EXTENDED_SRGB && td.format != LNV_GPU_FORMAT_RGBA16_FLOAT) {
        return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT,
                             "lnv_render2d_begin: LNV_GPU_ENCODING_EXTENDED_SRGB needs a target in RGBA16_FLOAT");
    }

    lnv_r2d_atlas_reclaim_retired_(r);
    r2d_layer_pool_reclaim_idle(r);

    /* Detect device loss recovery via generation change (RFC-0001, RFC-0007).
     * Commit r->device_gen only after atlas recovery succeeds so OOM retries cleanly (08#3 / 28#22). */
    gen = lnv_gpu_device_generation(r->device);
    if (gen != r->device_gen) {
        res = lnv_gpu_device_caps(r->device, &r->caps);   /* it may be another adapter now */
        if (res != LNV_OK) return res;
        r2d_clear_caches_on_recovery(r);
        res = lnv_r2d_atlas_on_recovery_(r, gen);
        if (res != LNV_OK) return res;
        r->device_gen = gen;
    }

    /* Flush image uploads queued outside or inside GPU frames (RFC-0007 §5). */
    r->pending_upload_bytes_for_pass = 0u;
    res = lnv_r2d_atlas_flush_uploads_(r, false, &r->pending_upload_bytes_for_pass);
    if (res != LNV_OK) return res;

    r2d_reclaim_idle_buffers(r);
    lnv_arena_reset(&r->frame_arena);
    r->pass_items = NULL;
    r->pass_items_end = &r->pass_items;
    r->item_count = 0u;
    r->path_vert_count = 0u;
    r->clip_count = 0u;
    r->pass_count = 0u;
    r->pass_first_run = r->pass_last_run = 0u;
    r->pass_seq++;
    r->pass_grad_used = 0u;
    r->pass_approximated_gradients = 0u;
    r->pass_glyph_hits = 0u;
    r->pass_glyph_misses = 0u;
    r->pass_glyph_paths = 0u;
    if (r->kept != NULL) r->kept->begin(r);
    if (r->fx != NULL) r->fx->begin(r);

    res = r2d_ensure_pass_cap(r, 1u);
    if (res != LNV_OK) return res;
    r->pass_count = 1u;
    memset(&r->passes[0], 0, sizeof(LnvR2dPass_));
    r->passes[0].tex = target->texture;
    r->passes[0].format = td.format;
    r->passes[0].width = td.width;
    r->passes[0].height = td.height;
    r->passes[0].tex_w = td.width;
    r->passes[0].tex_h = td.height;
    r->passes[0].active = true;

    memset(&r->canvas, 0, sizeof(r->canvas));
    r->canvas.r2d = r;
    r->canvas.target_tex = target->texture;
    r->canvas.target_format = td.format;
    r->canvas.target_w = td.width;
    r->canvas.target_h = td.height;
    r->canvas.load = target->load;
    r->canvas.clear_color = target->clear_color;
    r->canvas.content_scale = scale;
    r->canvas.time_ns = target->time_ns;
    r->canvas.extended = encoding == LNV_GPU_ENCODING_EXTENDED_SRGB;
#if defined(LNV_DEBUG)
    if (!r->canvas.extended && td.format == LNV_GPU_FORMAT_RGBA16_FLOAT) r->plain_target = target->texture.id;
#endif
    r->canvas.white_nits = white_nits;
    r->canvas.headroom = headroom;
    r->canvas.current = lnv_color8(0u, 0u, 0u, 255u);
    r->canvas.error = LNV_OK;
    r->canvas.current_pass = 0u;
    r->canvas.pass_origin_x = 0;
    r->canvas.pass_origin_y = 0;
    r->canvas.pass_w = td.width;
    r->canvas.pass_h = td.height;
    r->canvas.layer_depth = 0u;
    r->canvas.mask_pass = UINT32_MAX;
    r->canvas.transform = lnv_mat3_identity();
    r->canvas.scissor[0] = 0u;
    r->canvas.scissor[1] = 0u;
    r->canvas.scissor[2] = td.width;
    r->canvas.scissor[3] = td.height;
    r->canvas.scissor_empty = (td.width == 0u || td.height == 0u);
    r->canvas.opacity = 1.0f;
    r->canvas.blend = LNV_CANVAS_BLEND_NORMAL;
    r->canvas.snapping = true;
    r->canvas.filter_box.w = 0.0f;

    r->canvas_open = true;
    *out_canvas = &r->canvas;
    return LNV_OK;
}

static LnvResult r2d_reinit_dummies_after_recovery(LnvRender2D *r)
{
    uint8_t zero4[4] = {0u, 0u, 0u, 0u};
    uint8_t ff1[1] = {255u};
    uint8_t zero256[LNV_CANVAS_MAX_CUSTOM_UNIFORM_SIZE];
    uint8_t *zero_clip;
    LnvGpuTextureRegion reg;
    LnvResult res;
    memset(&reg, 0, sizeof(reg));
    reg.width = 1u;
    reg.height = 1u;
    res = lnv_gpu_texture_update(r->device, r->dummy_a8_arr, &reg, zero4, 1u);
    if (res != LNV_OK) return res;
    res = lnv_gpu_texture_update(r->device, r->dummy_rgba_arr, &reg, zero4, 4u);
    if (res != LNV_OK) return res;
    res = lnv_gpu_texture_update(r->device, r->dummy_rgba_2d, &reg, zero4, 4u);
    if (res != LNV_OK) return res;
    res = lnv_gpu_texture_update(r->device, r->dummy_r8_2d, &reg, ff1, 1u);
    if (res != LNV_OK) return res;
    /* Re-zero GPU-resident empty uniform buffers recreated without initial data on device recovery. */
    zero_clip = (uint8_t *)lnv_r2d_alloc_zero_(r->alloc, LNV_R2D_CLIP_BUF_BYTES, 16u);
    if (zero_clip == NULL) return LNV_ERR_OUT_OF_MEMORY;
    res = lnv_gpu_buffer_update(r->device, r->empty_clip_buf, 0u, zero_clip, LNV_R2D_CLIP_BUF_BYTES);
    lnv_free(r->alloc, zero_clip, LNV_R2D_CLIP_BUF_BYTES, 16u);
    if (res != LNV_OK) return res;
    memset(zero256, 0, sizeof(zero256));
    res = lnv_gpu_buffer_update(r->device, r->empty_custom_ubuf, 0u, zero256, sizeof(zero256));
    if (res != LNV_OK) return res;
    r->dummy_dirty = false;
    return LNV_OK;
}

/* What lnv_render2d_end has uploaded and created for drawing the recorded items. */
typedef struct LnvR2dExec_ {
    LnvRender2D *r;
    LnvGpuCommandBuffer *cmd;
    LnvR2dDrawItem_ *items;
    const uint32_t *gpu_off;              /* per item: its first instance or vertex; which part of the upload, and where in it */
    const LnvGpuTransient *inst, *path;   /* the parts */
    uint32_t inst_part, path_part;        /* their size, in instances and vertices */
    LnvGpuTransient custom_inst;
    const LnvGpuTransient *custom_ubufs;
    const LnvGpuTransient *clips;
    uint32_t clip_chunk_count;
    LnvGpuPipeline (*pipes)[LNV_R2D_BLEND_STATE_COUNT];
    LnvGpuPipeline (*path_pipes)[LNV_R2D_BLEND_STATE_COUNT];
    LnvGpuPipeline (*yuv_pipes)[LNV_R2D_BLEND_STATE_COUNT];
    LnvRender2DStats *stats;
} LnvR2dExec_;

/* The frame parameters of a w x h pixel pass whose pixel (0, 0) shows position (x, y) of what is drawn into it. */
static LnvResult r2d_frame_params(LnvRender2D *r, const LnvR2dPass_ *p, int32_t x, int32_t y, LnvGpuTransient *out,
                                  uint64_t *upload_bytes)
{
    LnvR2dFrameParams_ fp;
    LnvResult res;
    fp.viewport_inv[0] = 2.0f / (float)p->width;
    fp.viewport_inv[1] = -2.0f / (float)p->height;
    fp.viewport_inv[2] = -1.0f - (float)x * fp.viewport_inv[0];
    fp.viewport_inv[3] = 1.0f - (float)y * fp.viewport_inv[1];
    fp.target_info[0] = r->canvas.content_scale;
    fp.target_info[1] = lnv_r2d_is_linear_(&r->canvas, p->format) ? 1.0f : 0.0f;
    fp.target_info[2] = 1.0f / (float)r->grad_capacity;
    fp.target_info[3] = 0.0f;
    res = lnv_gpu_frame_alloc(r->device, sizeof(fp), r->caps.uniform_offset_alignment, out);
    if (res != LNV_OK) return res;
    memcpy(out->data, &fp, sizeof(fp));
    *upload_bytes += sizeof(fp);
    return LNV_OK;
}

/* The clear colour of the main target, as it is stored. */
static void r2d_clear_color(const LnvCanvas *c, float out[4])
{
    float ca = (float)c->clear_color.a / 255.0f;
    out[0] = (float)c->clear_color.r / 255.0f;
    out[1] = (float)c->clear_color.g / 255.0f;
    out[2] = (float)c->clear_color.b / 255.0f;
    if (lnv_r2d_is_linear_(c, c->target_format)) {
        out[0] = lnv_srgb_to_linear(out[0]);
        out[1] = lnv_srgb_to_linear(out[1]);
        out[2] = lnv_srgb_to_linear(out[2]);
    }
    out[0] *= ca;
    out[1] *= ca;
    out[2] *= ca;
    out[3] = ca;
}

/* The part of `scissor` that a pass showing `from` sees under `seg`, in its pixels. */
static bool r2d_replay_scissor(const LnvR2dPass_ *replay, const LnvR2dPass_ *from, const uint32_t scissor[4],
                               const LnvR2dReplaySeg_ *seg, uint32_t out[4])
{
    int64_t sx = seg != NULL ? (int64_t)seg->shift_x : 0;
    int64_t sy = seg != NULL ? (int64_t)seg->shift_y : 0;
    int64_t c0 = (seg != NULL && seg->has_clip) ? (int64_t)seg->clip[0] : 0;
    int64_t c1 = (seg != NULL && seg->has_clip) ? (int64_t)seg->clip[1] : 0;
    int64_t c2 = (seg != NULL && seg->has_clip) ? (int64_t)seg->clip[0] + (int64_t)seg->clip[2] : (int64_t)replay->width;
    int64_t c3 = (seg != NULL && seg->has_clip) ? (int64_t)seg->clip[1] + (int64_t)seg->clip[3] : (int64_t)replay->height;
    int64_t x0 = (int64_t)scissor[0] + from->origin_x - sx - replay->origin_x, x1 = x0 + scissor[2];
    int64_t y0 = (int64_t)scissor[1] + from->origin_y - sy - replay->origin_y, y1 = y0 + scissor[3];
    if (x0 < c0) x0 = c0;
    if (y0 < c1) y0 = c1;
    if (x1 > c2) x1 = c2;
    if (y1 > c3) y1 = c3;
    if (x1 <= x0 || y1 <= y0) return false;
    out[0] = (uint32_t)x0;
    out[1] = (uint32_t)y0;
    out[2] = (uint32_t)(x1 - x0);
    out[3] = (uint32_t)(y1 - y0);
    return true;
}

/* Whether `it`, recorded for pass `from`, may show in `replay` under `seg`. Conservative: compares its bounding box. */
static bool r2d_replay_sees(const LnvRender2D *r, LnvR2dDrawItem_ *it, const LnvR2dPass_ *from, const LnvR2dPass_ *replay,
                            const LnvR2dReplaySeg_ *seg)
{
    const float *m = it->inst.xform_m, *t = it->inst.xform_t_size;
    float dx = (float)(from->origin_x - (seg != NULL ? seg->shift_x : 0) - replay->origin_x);
    float dy = (float)(from->origin_y - (seg != NULL ? seg->shift_y : 0) - replay->origin_y);
    float c0 = (seg != NULL && seg->has_clip) ? (float)seg->clip[0] : 0.0f;
    float c1 = (seg != NULL && seg->has_clip) ? (float)seg->clip[1] : 0.0f;
    float c2 = (seg != NULL && seg->has_clip) ? (float)(seg->clip[0] + seg->clip[2]) : (float)replay->width;
    float c3 = (seg != NULL && seg->has_clip) ? (float)(seg->clip[1] + seg->clip[3]) : (float)replay->height;
    float x0, y0, x1, y1, cx = 0.0f, cy = 0.0f, hx, hy;
    LnvR2dYuvInst_ yuv;
    if (it->draw_kind == LNV_R2D_DRAW_PATH || it->draw_kind == LNV_R2D_DRAW_RUN) {
        /* They do not use `inst`: it keeps the box of the vertices of a path for the next replay, and a run comes with its own. */
        float *box = it->inst.quad;
        if (it->draw_kind == LNV_R2D_DRAW_PATH && it->path_vtx_count == 0u) return false;
        if (it->inst.xform_m[0] == 0.0f) {
            const LnvR2dPathVertex_ *v = r->path_verts + it->path_vtx_first;
            uint32_t i;
            box[0] = box[2] = v[0].pos[0];
            box[1] = box[3] = v[0].pos[1];
            for (i = 1u; i < it->path_vtx_count; ++i) {
                if (v[i].pos[0] < box[0]) box[0] = v[i].pos[0];
                if (v[i].pos[0] > box[2]) box[2] = v[i].pos[0];
                if (v[i].pos[1] < box[1]) box[1] = v[i].pos[1];
                if (v[i].pos[1] > box[3]) box[3] = v[i].pos[1];
            }
            it->inst.xform_m[0] = 1.0f;
        }
        x0 = box[0];
        y0 = box[1];
        x1 = box[2];
        y1 = box[3];
    } else {   /* as in the vertex shaders */
        if (it->draw_kind == LNV_R2D_DRAW_CUSTOM) {
            m = it->custom_inst.xform_m;
            t = it->custom_inst.xform_t_size;
            hx = it->custom_inst.quad_pad[0];
            hy = it->custom_inst.quad_pad[1];
        } else if (it->draw_kind == LNV_R2D_DRAW_YUV) {
            memcpy(&yuv, &it->inst, sizeof(yuv));   /* stored there, but laid out differently */
            m = yuv.xform_m;
            t = yuv.xform_t_size;
            hx = t[2] + yuv.meta[0];
            hy = t[3] + yuv.meta[1];
        } else {
            cx = it->inst.quad[0];
            cy = it->inst.quad[1];
            hx = it->inst.quad[2];
            hy = it->inst.quad[3];
        }
        x0 = t[0] + m[0] * cx + m[2] * cy;
        y0 = t[1] + m[1] * cx + m[3] * cy;
        x1 = fabsf(m[0] * hx) + fabsf(m[2] * hy);
        y1 = fabsf(m[1] * hx) + fabsf(m[3] * hy);
        cx = x0;
        cy = y0;
        x0 = cx - x1;
        x1 = cx + x1;
        y0 = cy - y1;
        y1 = cy + y1;
    }
    /* Written so that NaN counts as visible; one pixel for rounding. */
    return !(x1 + dx < c0 - 1.0f || y1 + dy < c1 - 1.0f || x0 + dx > c2 + 1.0f || y0 + dy > c3 + 1.0f);
}

bool lnv_r2d_replay_shows_(const LnvRender2D *r, LnvR2dDrawItem_ *it, const LnvR2dPass_ *from, const LnvR2dPass_ *replay,
                           const LnvR2dReplaySeg_ *seg)
{
    uint32_t unused[4];
    return r2d_replay_scissor(replay, from, it->scissor, seg, unused) && r2d_replay_sees(r, it, from, replay, seg);
}

/* What fits into one lnv_gpu_frame_alloc is limited. Not what fits into a frame: 128 MiB of instances and of vertices in a part. */
uint32_t lnv_r2d_part_for_test_ = 0u;
#define R2D_INST_PART (1u << 20)
#define R2D_PATH_PART (1u << 21)

/* The part of the upload that an item is in. */
static uint32_t r2d_item_part(const LnvR2dExec_ *x, uint32_t i)
{
    return x->gpu_off[i] / (x->items[i].draw_kind == LNV_R2D_DRAW_PATH ? x->path_part : x->inst_part);
}

static LnvResult r2d_alloc_parts(LnvRender2D *r, uint32_t total, uint32_t part, uint32_t size, LnvGpuTransient **out)
{
    uint32_t i, n = total / part + (total % part != 0u ? 1u : 0u);
    LnvResult res = LNV_OK;
    *out = (LnvGpuTransient *)lnv_arena_alloc(&r->frame_arena, (size_t)n * sizeof(LnvGpuTransient), LNV_R2D_ALIGNOF(LnvGpuTransient));
    if (*out == NULL) return LNV_ERR_OUT_OF_MEMORY;
    /* From the last to the first: a draw that went on into the next part would find something else there, and tests would see it. */
    for (i = n; i > 0u && res == LNV_OK; --i) {
        res = lnv_gpu_frame_alloc(r->device, (uint64_t)(i < n ? part : total - (i - 1u) * part) * size, 16u, &(*out)[i - 1u]);
    }
    return res;
}

/* Draw items [first, end), recorded for pass `from`, into the open render pass `into`: the same one, or a replay. */
static void r2d_draw_items(const LnvR2dExec_ *x, uint32_t first, uint32_t end, const LnvR2dPass_ *from,
                           const LnvR2dPass_ *into, const LnvR2dReplaySeg_ *seg, const LnvGpuTransient *fp)
{
    int pfi = lnv_r2d_target_format_index_(into->format);
    LnvRender2D *r = x->r;
    uint32_t i;
    uint32_t cur_pipe_mode = 0u; /* 0 = unset, 1 = uber SDF, 2 = path, 3 = custom, 4 = YUV */
    const LnvR2dShaderRec_ *cur_shader = NULL;
    uint32_t cur_blend = UINT32_MAX;
    uint32_t cur_clip_chunk = UINT32_MAX;
    uint64_t cur_extra_tex = UINT64_MAX;
    uint64_t cur_mask_tex = UINT64_MAX;
    uint64_t cur_yuv_p0 = UINT64_MAX;
    uint64_t cur_yuv_p1 = UINT64_MAX;
    uint64_t cur_yuv_p2 = UINT64_MAX;
    uint64_t cur_yuv_mask = UINT64_MAX;
    uint32_t cur_scissor[4] = {UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX};
    uint32_t cur_part = 0u;

    i = first;
    while (i < end) {
        LnvR2dDrawItem_ *head = &x->items[i];
        if (head->draw_kind == LNV_R2D_DRAW_NOTHING || (from != into && !r2d_replay_sees(r, head, from, into, seg))) {
            ++i;
            continue;
        }
        uint32_t want_mode = (head->draw_kind == LNV_R2D_DRAW_PATH) ? 2u
                           : (head->draw_kind == LNV_R2D_DRAW_CUSTOM ? 3u
                           : (head->draw_kind == LNV_R2D_DRAW_YUV ? 4u : 1u));
        bool run = head->draw_kind == LNV_R2D_DRAW_RUN;
        uint32_t j = i + 1u, next = i + 1u;   /* draw [i, j), go on at `next`: what lies between is not visible */
        uint32_t batch_path_verts = (head->draw_kind == LNV_R2D_DRAW_PATH) ? head->path_vtx_count : 0u;
        uint32_t scissor[4], part = want_mode == 3u || run ? 0u : r2d_item_part(x, i);

        if (want_mode != 3u && !run) {
            while (j < end) {
                const LnvR2dDrawItem_ *nx = &x->items[j];
                if (nx->draw_kind != head->draw_kind ||
                    nx->blend != head->blend ||
                    nx->clip_chunk != head->clip_chunk ||
                    nx->mask_tex_id != head->mask_tex_id ||
                    nx->custom_shader != head->custom_shader ||
                    nx->fx.table_off != head->fx.table_off || nx->fx.table_buf != head->fx.table_buf ||   /* 0 without a shader of fx.c */
                    nx->extra_tex_id != head->extra_tex_id ||
                    (head->draw_kind == LNV_R2D_DRAW_YUV &&
                     (nx->custom_tex0_id != head->custom_tex0_id ||
                      nx->custom_tex1_id != head->custom_tex1_id)) ||
                    nx->scissor[0] != head->scissor[0] ||
                    nx->scissor[1] != head->scissor[1] ||
                    nx->scissor[2] != head->scissor[2] ||
                    nx->scissor[3] != head->scissor[3] || r2d_item_part(x, j) != part) {
                    break;
                }
                if (nx->draw_kind == LNV_R2D_DRAW_PATH) batch_path_verts += nx->path_vtx_count;
                ++j;
            }
            next = j;
            while (from != into && j > i + 1u && !r2d_replay_sees(r, &x->items[j - 1u], from, into, seg)) {
                --j;
                if (head->draw_kind == LNV_R2D_DRAW_PATH) batch_path_verts -= x->items[j].path_vtx_count;
            }
        }

        if (from == into) {
            memcpy(scissor, head->scissor, sizeof(scissor));
        } else if (!r2d_replay_scissor(into, from, head->scissor, seg, scissor)) {
            i = next;
            continue;
        }

        scissor[0] += into->cell_x;
        scissor[1] += into->cell_y;

        if (want_mode == 3u) {
            if (cur_pipe_mode != 3u) {
                lnv_gpu_cmd_set_vertex_buffer(x->cmd, 0u, x->custom_inst.buffer, x->custom_inst.offset);
            }
            cur_pipe_mode = 3u;
            cur_shader = head->custom_shader;
            cur_blend = head->blend;
            lnv_gpu_cmd_set_pipeline(x->cmd, head->custom_shader->pipelines[pfi][cur_blend]);
            /* Force Group 1 rebind after switching between custom and built-in layouts. */
            cur_extra_tex = UINT64_MAX;
            cur_mask_tex = UINT64_MAX;
            cur_yuv_p0 = UINT64_MAX;
        } else if (want_mode != cur_pipe_mode || head->blend != cur_blend || head->custom_shader != cur_shader || part != cur_part) {
            if (want_mode != cur_pipe_mode || part != cur_part) {
                if (cur_pipe_mode == 3u || cur_pipe_mode == 4u || want_mode == 4u) {
                    cur_extra_tex = UINT64_MAX;
                    cur_mask_tex = UINT64_MAX;
                    cur_yuv_p0 = UINT64_MAX;
                    cur_yuv_p1 = UINT64_MAX;
                    cur_yuv_p2 = UINT64_MAX;
                    cur_yuv_mask = UINT64_MAX;
                }
                if (want_mode == 2u) {
                    lnv_gpu_cmd_set_vertex_buffer(x->cmd, 0u, x->path[part].buffer, x->path[part].offset);
                } else if (!run) {
                    lnv_gpu_cmd_set_vertex_buffer(x->cmd, 0u, x->inst[part].buffer, x->inst[part].offset);
                }
                cur_part = part;
            }
            cur_pipe_mode = want_mode;
            cur_blend = head->blend;
            cur_shader = head->custom_shader;
            if (cur_shader != NULL) {
                lnv_gpu_cmd_set_pipeline(x->cmd, cur_shader->pipelines[pfi][cur_blend]);
            } else if (want_mode == 1u) {
                lnv_gpu_cmd_set_pipeline(x->cmd, x->pipes[pfi][cur_blend]);
            } else if (want_mode == 4u) {
                lnv_gpu_cmd_set_pipeline(x->cmd, x->yuv_pipes[pfi][cur_blend]);
            } else {
                lnv_gpu_cmd_set_pipeline(x->cmd, x->path_pipes[pfi][cur_blend]);
            }
        }
        if (head->clip_chunk != cur_clip_chunk) {
            LnvGpuBindGroupEntry g0[2];
            LnvGpuBindGroupDesc g0d;
            cur_clip_chunk = head->clip_chunk;
            memset(g0, 0, sizeof(g0));
            g0[0].binding = 0u;
            g0[0].buffer = fp->buffer;
            g0[0].offset = fp->offset;
            g0[0].range = sizeof(LnvR2dFrameParams_);

            g0[1].binding = 1u;
            if (x->clip_chunk_count > 0u && cur_clip_chunk < x->clip_chunk_count) {
                g0[1].buffer = x->clips[cur_clip_chunk].buffer;
                g0[1].offset = x->clips[cur_clip_chunk].offset;
                g0[1].range = LNV_R2D_CLIP_BUF_BYTES;
            } else {
                g0[1].buffer = r->empty_clip_buf;
                g0[1].offset = 0u;
                g0[1].range = LNV_R2D_CLIP_BUF_BYTES;
            }
            g0d.entries = g0;
            g0d.entry_count = 2u;
            lnv_gpu_cmd_set_bind_group(x->cmd, 0u, &g0d);
        }

        if (want_mode == 3u) {
            LnvGpuBindGroupEntry g1[5];
            LnvGpuBindGroupDesc g1d;
            LnvGpuBindGroupEntry g2[1];
            LnvGpuBindGroupDesc g2d;
            LnvGpuTexture t0, t1, mask_t;
            uint32_t cus_slot = x->gpu_off[i];

            t0.id = head->custom_tex0_id != 0u ? head->custom_tex0_id : r->dummy_rgba_2d.id;
            t1.id = head->custom_tex1_id != 0u ? head->custom_tex1_id : r->dummy_rgba_2d.id;
            mask_t.id = head->mask_tex_id != 0u ? head->mask_tex_id : r->dummy_r8_2d.id;
            memset(g1, 0, sizeof(g1));
            g1[0].binding = 0u; g1[0].texture = t0;
            g1[1].binding = 1u; g1[1].texture = t1;
            g1[2].binding = 2u; g1[2].texture = mask_t;
            g1[3].binding = 3u; g1[3].sampler = r->smp_linear;
            g1[4].binding = 4u; g1[4].sampler = r->smp_nearest;
            g1d.entries = g1;
            g1d.entry_count = 5u;
            lnv_gpu_cmd_set_bind_group(x->cmd, 1u, &g1d);
            x->stats->texture_binds++;

            memset(g2, 0, sizeof(g2));
            g2[0].binding = 0u;
            if (head->custom_uniform_size > 0u) {
                uint32_t pad_sz = (head->custom_uniform_size + 15u) & ~15u;
                if (pad_sz < 16u) pad_sz = 16u;
                g2[0].buffer = x->custom_ubufs[cus_slot].buffer;
                g2[0].offset = x->custom_ubufs[cus_slot].offset;
                g2[0].range = pad_sz;
            } else {
                g2[0].buffer = r->empty_custom_ubuf;
                g2[0].offset = 0u;
                g2[0].range = LNV_CANVAS_MAX_CUSTOM_UNIFORM_SIZE;
            }
            g2d.entries = g2;
            g2d.entry_count = 1u;
            lnv_gpu_cmd_set_bind_group(x->cmd, 2u, &g2d);
        } else if (want_mode == 4u) {
            if (head->extra_tex_id != cur_yuv_p0 || head->custom_tex0_id != cur_yuv_p1 ||
                head->custom_tex1_id != cur_yuv_p2 || head->mask_tex_id != cur_yuv_mask) {
                LnvGpuBindGroupEntry g1[6];
                LnvGpuBindGroupDesc g1d;
                LnvGpuTexture p0_t, p1_t, p2_t, mask_t;
                cur_yuv_p0 = head->extra_tex_id;
                cur_yuv_p1 = head->custom_tex0_id;
                cur_yuv_p2 = head->custom_tex1_id;
                cur_yuv_mask = head->mask_tex_id;
                p0_t.id = cur_yuv_p0 != 0u ? cur_yuv_p0 : r->dummy_rgba_2d.id;
                p1_t.id = cur_yuv_p1 != 0u ? cur_yuv_p1 : r->dummy_r8_2d.id;
                p2_t.id = cur_yuv_p2 != 0u ? cur_yuv_p2 : r->dummy_r8_2d.id;
                mask_t.id = cur_yuv_mask != 0u ? cur_yuv_mask : r->dummy_r8_2d.id;
                memset(g1, 0, sizeof(g1));
                g1[0].binding = 0u; g1[0].texture = p0_t;
                g1[1].binding = 1u; g1[1].texture = p1_t;
                g1[2].binding = 2u; g1[2].texture = p2_t;
                g1[3].binding = 3u; g1[3].texture = mask_t;
                g1[4].binding = 4u; g1[4].sampler = r->smp_linear;
                g1[5].binding = 5u; g1[5].sampler = r->smp_nearest;
                g1d.entries = g1;
                g1d.entry_count = 6u;
                lnv_gpu_cmd_set_bind_group(x->cmd, 1u, &g1d);
                x->stats->texture_binds++;
            }
        } else {
            uint64_t want_extra = head->extra_tex_id;   /* a path has one only with a shader of fx.c */
            if (want_extra != cur_extra_tex || head->mask_tex_id != cur_mask_tex) {
                LnvGpuBindGroupEntry g1[9];
                LnvGpuBindGroupDesc g1d;
                LnvGpuTexture extra, mask_t;
                LnvGpuTexture a8_0 = r->atlases[LNV_R2D_ATLAS_FMT_A8].array_count > 0u
                                         ? r->atlases[LNV_R2D_ATLAS_FMT_A8].arrays[0].tex : r->dummy_a8_arr;
                LnvGpuTexture a8_1 = r->atlases[LNV_R2D_ATLAS_FMT_A8].array_count > 1u
                                         ? r->atlases[LNV_R2D_ATLAS_FMT_A8].arrays[1].tex : r->dummy_a8_arr;
                LnvGpuTexture rgba_0 = r->atlases[LNV_R2D_ATLAS_FMT_RGBA8].array_count > 0u
                                           ? r->atlases[LNV_R2D_ATLAS_FMT_RGBA8].arrays[0].tex : r->dummy_rgba_arr;
                LnvGpuTexture rgba_1 = r->atlases[LNV_R2D_ATLAS_FMT_RGBA8].array_count > 1u
                                           ? r->atlases[LNV_R2D_ATLAS_FMT_RGBA8].arrays[1].tex : r->dummy_rgba_arr;
                cur_extra_tex = want_extra;
                cur_mask_tex = head->mask_tex_id;
                extra.id = cur_extra_tex != 0u ? cur_extra_tex : r->dummy_rgba_2d.id;
                mask_t.id = cur_mask_tex != 0u ? cur_mask_tex : r->dummy_r8_2d.id;
                memset(g1, 0, sizeof(g1));
                g1[0].binding = 0u; g1[0].texture = r->ramps[r->canvas.extended && r->ramps[1].tex.id != 0u ? 1 : 0].tex;
                g1[1].binding = 1u; g1[1].texture = a8_0;
                g1[2].binding = 2u; g1[2].texture = a8_1;
                g1[3].binding = 3u; g1[3].texture = rgba_0;
                g1[4].binding = 4u; g1[4].texture = rgba_1;
                g1[5].binding = 5u; g1[5].texture = extra;
                g1[6].binding = 6u; g1[6].sampler = r->smp_linear;
                g1[7].binding = 7u; g1[7].sampler = r->smp_nearest;
                g1[8].binding = 8u; g1[8].texture = mask_t;
                g1d.entries = g1;
                g1d.entry_count = 9u;
                lnv_gpu_cmd_set_bind_group(x->cmd, 1u, &g1d);
                x->stats->texture_binds++;
            }
        }
        if (memcmp(scissor, cur_scissor, sizeof(scissor)) != 0) {
            memcpy(cur_scissor, scissor, sizeof(scissor));
            lnv_gpu_cmd_set_scissor(x->cmd, cur_scissor[0], cur_scissor[1], cur_scissor[2], cur_scissor[3]);
        }

        if (want_mode != 3u && head->custom_shader != NULL) r->fx->bind(x->cmd, head);
        if (run) {
            cur_pipe_mode = 0u;   /* it has bound its own vertices and drawn; what comes next needs the common ones again */
        } else if (want_mode == 1u || want_mode == 4u) {
            lnv_gpu_cmd_draw(x->cmd, 4u, j - i, 0u, x->gpu_off[i] % x->inst_part);
        } else if (want_mode == 2u) {
            if (batch_path_verts > 0u) {
                lnv_gpu_cmd_draw(x->cmd, batch_path_verts, 1u, x->gpu_off[i] % x->path_part, 0u);
            }
        } else {
            lnv_gpu_cmd_draw(x->cmd, 4u, 1u, 0u, x->gpu_off[i]);
        }
        x->stats->batches++;
        i = next;
    }
}

LnvResult lnv_render2d_end(LnvRender2D *r, LnvCanvas *canvas, LnvGpuCommandBuffer *cmd)
{
    const int64_t begun_ns = lnv_time_now_ns();
    LnvCanvas *c;
    bool own_cmd = false;
    LnvGpuCommandBuffer *use_cmd = cmd;
    LnvGpuPipeline used_pipes[LNV_R2D_TARGET_FMT_COUNT][LNV_R2D_BLEND_STATE_COUNT];
    LnvGpuPipeline used_path_pipes[LNV_R2D_TARGET_FMT_COUNT][LNV_R2D_BLEND_STATE_COUNT];
    LnvGpuPipeline used_yuv_pipes[LNV_R2D_TARGET_FMT_COUNT][LNV_R2D_BLEND_STATE_COUNT];
    bool uber_used[LNV_R2D_TARGET_FMT_COUNT][LNV_R2D_BLEND_STATE_COUNT];
    bool path_used[LNV_R2D_TARGET_FMT_COUNT][LNV_R2D_BLEND_STATE_COUNT];
    bool yuv_used[LNV_R2D_TARGET_FMT_COUNT][LNV_R2D_BLEND_STATE_COUNT];
    uint32_t i, pi, po, fi, bi;
    LnvGpuTransient *inst_trs = NULL;
    LnvGpuTransient *path_trs = NULL;
    uint32_t inst_part = lnv_r2d_part_for_test_ != 0u ? lnv_r2d_part_for_test_ : R2D_INST_PART;
    uint32_t path_part = lnv_r2d_part_for_test_ != 0u ? lnv_r2d_part_for_test_ * 1024u : R2D_PATH_PART;
    LnvGpuTransient custom_inst_tr;
    LnvGpuTransient *custom_ubuf_trs = NULL;
    LnvGpuTransient *clip_trs = NULL;
    LnvGpuTransient *fp_trs = NULL;
    uint32_t clip_chunk_count = 0u;
    uint32_t *pass_order = NULL;
    uint32_t active_pass_count = 0u;
    LnvR2dPlan_ plan;
    uint32_t *pass_item_off = NULL;
    uint32_t *item_gpu_off = NULL;
    LnvR2dDrawItem_ *exec_items = NULL;
    uint32_t exec_count = 0u;
    uint32_t total_sdf_items = 0u;
    uint32_t total_path_verts = 0u;
    uint32_t total_custom_items = 0u;
    uint32_t total_run_instances = 0u;
    LnvRender2DStats stats;
    LnvR2dExec_ exec;
    LnvResult res = LNV_OK;

    if (r == NULL || canvas == NULL || !r->canvas_open || canvas != &r->canvas) {
        return lnv_r2d_fail_(r, LNV_ERR_PRECONDITION, "lnv_render2d_end: canvas is not this Render2D's open canvas");
    }
    c = &r->canvas;
    r->canvas_open = false;

    if (c->error != LNV_OK) {
        r2d_layer_pool_finish_canvas(r, true);
        return c->error;
    }
    if (c->stack_depth + c->lost_depth != 0u) {
        r->canvas_open = true;   /* it can happen in every frame, too */
        lnv_r2d_canvas_fail_(c, LNV_ERR_PRECONDITION, "lnv_render2d_end: %u state push(es) left on stack", (unsigned)(c->stack_depth + c->lost_depth));
        r->canvas_open = false;
        r2d_layer_pool_finish_canvas(r, true);
        return LNV_ERR_PRECONDITION;
    }

    memset(&stats, 0, sizeof(stats));
    stats.size = (uint32_t)sizeof(stats);
    stats.gradients = r->pass_grad_used;
    stats.dropped_commands = c->failed;
    stats.approximated_gradients = r->pass_approximated_gradients;
    stats.upload_bytes = r->pending_upload_bytes_for_pass;
    stats.glyph_cache_hits = r->pass_glyph_hits;
    stats.glyph_cache_misses = r->pass_glyph_misses;
    stats.glyph_paths = r->pass_glyph_paths;

    if (r->dummy_dirty) {
        res = r2d_reinit_dummies_after_recovery(r);
        if (res != LNV_OK) { r2d_layer_pool_finish_canvas(r, true); return res; }
    }

    /* Batch-upload all newly rasterized glyph pages once before recording any render pass. */
    res = lnv_r2d_atlas_flush_glyph_pages_(r, &stats.upload_bytes);
    if (res == LNV_OK) res = lnv_r2d_atlas_flush_uploads_(r, true, &stats.upload_bytes);
    if (res != LNV_OK) { r2d_layer_pool_finish_canvas(r, true); return res; }
    stats.atlas_layers_used[0] = r->atlases[LNV_R2D_ATLAS_FMT_A8].layers_used;
    stats.atlas_layers_used[1] = r->atlases[LNV_R2D_ATLAS_FMT_RGBA8].layers_used;

    /* Upload dirty gradient ramp rows once before recording any render pass. */
    {
        LnvR2dRamps_ *t = &r->ramps[c->extended ? 1 : 0];
        if (t->dirty_lo < t->dirty_hi) {
            LnvGpuTextureRegion reg;
            memset(&reg, 0, sizeof(reg));
            reg.y = t->dirty_lo;
            reg.width = LNV_R2D_RAMP_WIDTH;
            reg.height = t->dirty_hi - t->dirty_lo;
            res = lnv_gpu_texture_update(r->device, t->tex, &reg, t->pixels + (size_t)t->dirty_lo * t->pitch, t->pitch);
            if (res != LNV_OK) { r2d_layer_pool_finish_canvas(r, true); return res; }
            stats.upload_bytes += (uint64_t)reg.height * t->pitch;
            t->dirty_lo = t->dirty_hi = 0u;
        }
    }

    pass_order = (uint32_t *)lnv_arena_alloc(&r->frame_arena, (size_t)r->pass_count * sizeof(uint32_t),
                                             LNV_R2D_ALIGNOF(uint32_t));
    pass_item_off = (uint32_t *)lnv_arena_alloc(&r->frame_arena, (size_t)r->pass_count * sizeof(uint32_t),
                                                LNV_R2D_ALIGNOF(uint32_t));
    fp_trs = (LnvGpuTransient *)lnv_arena_alloc(&r->frame_arena, (size_t)r->pass_count * sizeof(LnvGpuTransient),
                                                LNV_R2D_ALIGNOF(LnvGpuTransient));
    if (pass_order == NULL || pass_item_off == NULL || fp_trs == NULL) {
        r2d_layer_pool_finish_canvas(r, true);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memset(pass_item_off, 0, (size_t)r->pass_count * sizeof(uint32_t));
    memset(fp_trs, 0, (size_t)r->pass_count * sizeof(LnvGpuTransient));

    /* What the offscreen passes draw into. In the plan they are in the order in which they run, side by side where they can. */
    memset(&plan, 0, sizeof(plan));
    if (r->pass_count > 1u) {
        uint32_t lost;
        res = lnv_r2d_place_passes_(r, &plan, &lost);
        if (res != LNV_OK) { r2d_layer_pool_finish_canvas(r, true); return res; }
        stats.dropped_commands += lost;
    }
    for (i = 0u; i < plan.group_count; ++i) {
        for (pi = 0u; pi < plan.groups[i].count; ++pi) pass_order[active_pass_count++] = plan.order[plan.groups[i].first + pi];
    }
    pass_order[active_pass_count++] = 0u;

    /* Lazily create any uber, path, YUV, or custom pipelines needed across all active passes BEFORE opening passes. */
    memset(uber_used, 0, sizeof(uber_used));
    memset(path_used, 0, sizeof(path_used));
    memset(yuv_used, 0, sizeof(yuv_used));
    memset(used_pipes, 0, sizeof(used_pipes));
    memset(used_path_pipes, 0, sizeof(used_path_pipes));
    memset(used_yuv_pipes, 0, sizeof(used_yuv_pipes));
    for (i = 0u; i < r->item_count; ++i) {
        const LnvR2dDrawItem_ *it = &r->items[i];
        int pfi;
        if (it->pass_idx >= r->pass_count || !r->passes[it->pass_idx].active) continue;
        pfi = lnv_r2d_target_format_index_(r->passes[it->pass_idx].format);
        if (pfi < 0 || it->blend >= LNV_R2D_BLEND_STATE_COUNT) continue;
        if (it->draw_kind == LNV_R2D_DRAW_NOTHING) {   /* it keeps its place among the others */
            total_sdf_items++;
            continue;
        }
        if (it->custom_shader != NULL) {
            LnvGpuPipeline cp;
            res = r2d_get_custom_pipeline(r, it->custom_shader, it->draw_kind, r->passes[it->pass_idx].format,
                                          (LnvCanvasBlend)it->blend, &cp);
            if (res != LNV_OK) { r2d_layer_pool_finish_canvas(r, true); return res; }
        }
        if (it->draw_kind == LNV_R2D_DRAW_PATH) {
            path_used[pfi][it->blend] |= it->custom_shader == NULL;
            total_path_verts += it->path_vtx_count;
        } else if (it->draw_kind == LNV_R2D_DRAW_CUSTOM) {
            total_custom_items++;
        } else if (it->draw_kind == LNV_R2D_DRAW_RUN) {
            total_run_instances += it->fx.inst_count;
        } else if (it->draw_kind == LNV_R2D_DRAW_YUV) {
            yuv_used[pfi][it->blend] = true;
            total_sdf_items++;
        } else {
            uber_used[pfi][it->blend] |= it->custom_shader == NULL;
            total_sdf_items++;
        }
    }
    for (fi = 0u; fi < LNV_R2D_TARGET_FMT_COUNT; ++fi) {
        LnvGpuFormat fmt = LNV_GPU_FORMAT_RGBA8_UNORM;
        if (fi == 0u) fmt = LNV_GPU_FORMAT_RGBA8_UNORM;
        else if (fi == 1u) fmt = LNV_GPU_FORMAT_BGRA8_UNORM;
        else if (fi == 2u) fmt = LNV_GPU_FORMAT_RGBA8_UNORM_SRGB;
        else if (fi == 3u) fmt = LNV_GPU_FORMAT_BGRA8_UNORM_SRGB;
        else if (fi == 4u) fmt = LNV_GPU_FORMAT_RGBA16_FLOAT;
        else fmt = LNV_GPU_FORMAT_R8_UNORM;
        for (bi = 0u; bi < LNV_R2D_BLEND_STATE_COUNT; ++bi) {
            if (uber_used[fi][bi]) {
                res = r2d_get_pipeline(r, fmt, (LnvCanvasBlend)bi, &used_pipes[fi][bi]);
                if (res != LNV_OK) { r2d_layer_pool_finish_canvas(r, true); return res; }
            }
            if (path_used[fi][bi]) {
                res = r2d_get_path_pipeline(r, fmt, (LnvCanvasBlend)bi, &used_path_pipes[fi][bi]);
                if (res != LNV_OK) { r2d_layer_pool_finish_canvas(r, true); return res; }
            }
            if (yuv_used[fi][bi]) {
                res = r->yuv_pipeline(r, fmt, (LnvCanvasBlend)bi, &used_yuv_pipes[fi][bi]);
                if (res != LNV_OK) { r2d_layer_pool_finish_canvas(r, true); return res; }
            }
        }
    }

#if LNV_RENDER2D_HAS_FILTERS
    res = lnv_r2d_filter_prepare_(r, &stats.upload_bytes);
    if (res != LNV_OK) { r2d_layer_pool_finish_canvas(r, true); return res; }
#endif

    stats.instances = total_sdf_items + total_custom_items + total_run_instances;
    stats.path_triangles = total_path_verts / 3u;

    /* Bucket items by pass (zero-overhead direct path only when every recorded item belongs to pass 0;
     * discarded empty clip-path passes may leave inactive items in r->items, 08#1). */
    if (active_pass_count <= 1u && r->passes[0].item_count == r->item_count) {
        exec_items = r->items;
        exec_count = r->passes[0].item_count;
    } else if (r->item_count > 0u) {
        LnvR2dDrawItem_ *sorted;
        uint32_t *cursor;
        uint32_t running = 0u;
        for (po = 0u; po < active_pass_count; ++po) {
            uint32_t pidx = pass_order[po];
            pass_item_off[pidx] = running;
            running += r->passes[pidx].item_count;
        }
        for (i = 1u; i < r->pass_count; ++i) {
            if (r->passes[i].active && r->passes[i].replay_only) {
                pass_item_off[i] = running;
                running += r->passes[i].item_count;
            }
        }
        exec_count = running;
        if (exec_count > 0u) {
            sorted = (LnvR2dDrawItem_ *)lnv_arena_alloc(&r->frame_arena, (size_t)exec_count * sizeof(LnvR2dDrawItem_),
                                                        LNV_R2D_ALIGNOF(LnvR2dDrawItem_));
            cursor = (uint32_t *)lnv_arena_alloc(&r->frame_arena, (size_t)r->pass_count * sizeof(uint32_t),
                                                 LNV_R2D_ALIGNOF(uint32_t));
            if (sorted == NULL || cursor == NULL) {
                r2d_layer_pool_finish_canvas(r, true);
                return LNV_ERR_OUT_OF_MEMORY;
            }
            memcpy(cursor, pass_item_off, (size_t)r->pass_count * sizeof(uint32_t));
            for (i = 0u; i < r->item_count; ++i) {
                uint32_t pidx = r->items[i].pass_idx;
                if (pidx < r->pass_count && r->passes[pidx].active) {
                    sorted[cursor[pidx]++] = r->items[i];
                }
            }
            exec_items = sorted;
        }
    }

    /* Allocate and fill per-frame instance upload buffers (SDF, custom) and path vertex buffer. */
    memset(&custom_inst_tr, 0, sizeof(custom_inst_tr));
    if (exec_count > 0u) {
        LnvR2dCustomInst_ *custom_dst = NULL;
        uint32_t sdf_cur = 0u;
        uint32_t cus_cur = 0u;

        item_gpu_off = (uint32_t *)lnv_arena_alloc(&r->frame_arena, (size_t)exec_count * sizeof(uint32_t),
                                                   LNV_R2D_ALIGNOF(uint32_t));
        if (item_gpu_off == NULL) {
            r2d_layer_pool_finish_canvas(r, true);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        if (total_sdf_items > 0u) {
            uint64_t inst_bytes = (uint64_t)total_sdf_items * (uint64_t)sizeof(LnvR2dInstance_);
            res = r2d_alloc_parts(r, total_sdf_items, inst_part, (uint32_t)sizeof(LnvR2dInstance_), &inst_trs);
            if (res != LNV_OK) { r2d_layer_pool_finish_canvas(r, true); return res; }
            stats.upload_bytes += inst_bytes;
        }
        if (total_path_verts > 0u) {
            /* An item lies in one part: where the next one does not fit, the rest of the part stays empty. */
            uint32_t end = 0u;
            for (i = 0u; i < exec_count; ++i) {
                uint32_t vc = exec_items[i].draw_kind == LNV_R2D_DRAW_PATH ? exec_items[i].path_vtx_count : 0u;
                uint32_t rem;
                if (vc > path_part) {
                    r2d_layer_pool_finish_canvas(r, true);
                    return lnv_r2d_fail_(r, LNV_ERR_LIMIT_EXCEEDED, "lnv_render2d_end: path draw item exceeds part capacity");
                }
                rem = end % path_part;
                if (rem != 0u && rem + vc > path_part) {
                    uint32_t pad = path_part - rem;
                    if (end > UINT32_MAX - pad) {
                        r2d_layer_pool_finish_canvas(r, true);
                        return lnv_r2d_fail_(r, LNV_ERR_LIMIT_EXCEEDED, "lnv_render2d_end: path vertex count overflow");
                    }
                    end += pad;
                }
                if (vc > 0u) {
                    if (end > UINT32_MAX - vc) {
                        r2d_layer_pool_finish_canvas(r, true);
                        return lnv_r2d_fail_(r, LNV_ERR_LIMIT_EXCEEDED, "lnv_render2d_end: path vertex count overflow");
                    }
                    item_gpu_off[i] = end;
                    end += vc;
                }
            }
            res = r2d_alloc_parts(r, end, path_part, (uint32_t)sizeof(LnvR2dPathVertex_), &path_trs);
            if (res != LNV_OK) { r2d_layer_pool_finish_canvas(r, true); return res; }
            stats.upload_bytes += (uint64_t)end * (uint64_t)sizeof(LnvR2dPathVertex_);
        }
        if (total_custom_items > 0u) {
            uint64_t cus_bytes = (uint64_t)total_custom_items * (uint64_t)sizeof(LnvR2dCustomInst_);
            res = lnv_gpu_frame_alloc(r->device, cus_bytes, 16u, &custom_inst_tr);
            if (res != LNV_OK) { r2d_layer_pool_finish_canvas(r, true); return res; }
            custom_dst = (LnvR2dCustomInst_ *)custom_inst_tr.data;
            stats.upload_bytes += cus_bytes;
            custom_ubuf_trs = (LnvGpuTransient *)lnv_arena_alloc(
                &r->frame_arena, (size_t)total_custom_items * sizeof(LnvGpuTransient),
                LNV_R2D_ALIGNOF(LnvGpuTransient));
            if (custom_ubuf_trs == NULL) { r2d_layer_pool_finish_canvas(r, true); return LNV_ERR_OUT_OF_MEMORY; }
            memset(custom_ubuf_trs, 0, (size_t)total_custom_items * sizeof(LnvGpuTransient));
        }
        for (i = 0u; i < exec_count; ++i) {
            if (exec_items[i].draw_kind == LNV_R2D_DRAW_PATH) {
                uint32_t vc = exec_items[i].path_vtx_count, at = item_gpu_off[i];
                if (vc > 0u) {
                    memcpy((LnvR2dPathVertex_ *)path_trs[at / path_part].data + at % path_part,
                           r->path_verts + exec_items[i].path_vtx_first, (size_t)vc * sizeof(LnvR2dPathVertex_));
                } else {
                    item_gpu_off[i] = 0u;
                }
            } else if (exec_items[i].draw_kind == LNV_R2D_DRAW_CUSTOM) {
                item_gpu_off[i] = cus_cur;
                custom_dst[cus_cur] = exec_items[i].custom_inst;
                if (exec_items[i].custom_uniform_size > 0u) {
                    uint32_t pad_sz = (exec_items[i].custom_uniform_size + 15u) & ~15u;
                    if (pad_sz < 16u) pad_sz = 16u;
                    res = lnv_gpu_frame_alloc(r->device, (uint64_t)pad_sz, r->caps.uniform_offset_alignment,
                                              &custom_ubuf_trs[cus_cur]);
                    if (res != LNV_OK) { r2d_layer_pool_finish_canvas(r, true); return res; }
                    memset(custom_ubuf_trs[cus_cur].data, 0, pad_sz);
                    memcpy(custom_ubuf_trs[cus_cur].data, exec_items[i].custom_uniforms,
                           exec_items[i].custom_uniform_size);
                    stats.upload_bytes += pad_sz;
                }
                cus_cur++;
            } else if (exec_items[i].draw_kind == LNV_R2D_DRAW_RUN) {
                item_gpu_off[i] = 0u;   /* it has a buffer already */
            } else {
                item_gpu_off[i] = sdf_cur;
                ((LnvR2dInstance_ *)inst_trs[sdf_cur / inst_part].data)[sdf_cur % inst_part] = exec_items[i].inst;
                sdf_cur++;
            }
        }
    }

    /* Allocate per-pass FrameParams uniform blocks before recording any render pass. */
    for (po = 0u; po < active_pass_count; ++po) {
        uint32_t pidx = pass_order[po];
        const LnvR2dPass_ *p = &r->passes[pidx];
        if (p->item_count > 0u) {
            res = r2d_frame_params(r, p, 0, 0, &fp_trs[pidx], &stats.upload_bytes);
            if (res != LNV_OK) { r2d_layer_pool_finish_canvas(r, true); return res; }
        }
        for (i = 0u; p->replay != NULL && i < p->replay->count; ++i) {
            const LnvR2dReplaySeg_ *seg = &p->replay->segs[i];
            const LnvR2dPass_ *from = &r->passes[seg->pass];
            res = r2d_frame_params(r, p, p->origin_x - from->origin_x + seg->shift_x,
                                   p->origin_y - from->origin_y + seg->shift_y,
                                   &p->replay->segs[i].fp, &stats.upload_bytes);
            if (res != LNV_OK) { r2d_layer_pool_finish_canvas(r, true); return res; }
        }
    }

    /* Allocate and fill per-frame ClipTable chunks only when analytical/mask clips were used. */
    if (r->clip_count > 0u) {
        uint32_t ch;
        clip_chunk_count = (r->clip_count + LNV_R2D_CLIPS_PER_CHUNK - 1u) / LNV_R2D_CLIPS_PER_CHUNK;
        clip_trs = (LnvGpuTransient *)lnv_arena_alloc(&r->frame_arena,
                                                      (size_t)clip_chunk_count * sizeof(LnvGpuTransient),
                                                      LNV_R2D_ALIGNOF(LnvGpuTransient));
        if (clip_trs == NULL) { r2d_layer_pool_finish_canvas(r, true); return LNV_ERR_OUT_OF_MEMORY; }
        for (ch = 0u; ch < clip_chunk_count; ++ch) {
            uint32_t first = ch * LNV_R2D_CLIPS_PER_CHUNK;
            uint32_t count = r->clip_count - first;
            LnvR2dClipEntry_ *dst_clips;
            if (count > LNV_R2D_CLIPS_PER_CHUNK) count = LNV_R2D_CLIPS_PER_CHUNK;
            res = lnv_gpu_frame_alloc(r->device, LNV_R2D_CLIP_BUF_BYTES,
                                      r->caps.uniform_offset_alignment, &clip_trs[ch]);
            if (res != LNV_OK) { r2d_layer_pool_finish_canvas(r, true); return res; }
            dst_clips = (LnvR2dClipEntry_ *)clip_trs[ch].data;
            memset(dst_clips, 0, sizeof(LnvR2dClipEntry_)); /* index 0 unused */
            memcpy(dst_clips + 1, r->clips + first, (size_t)count * sizeof(LnvR2dClipEntry_));
            if (count < LNV_R2D_CLIPS_PER_CHUNK) {
                memset(dst_clips + 1 + count, 0,
                       (size_t)(LNV_R2D_CLIPS_PER_CHUNK - count) * sizeof(LnvR2dClipEntry_));
            }
            stats.upload_bytes += LNV_R2D_CLIP_BUF_BYTES;
        }
    }

    if (use_cmd == NULL) {
        res = lnv_gpu_acquire_command_buffer(r->device, &use_cmd);
        if (res != LNV_OK) { r2d_layer_pool_finish_canvas(r, true); return res; }
        own_cmd = true;
    }

    exec.r = r;
    exec.cmd = use_cmd;
    exec.items = exec_items;
    exec.gpu_off = item_gpu_off;
    exec.inst = inst_trs;
    exec.path = path_trs;
    exec.inst_part = inst_part;
    exec.path_part = path_part;
    exec.custom_inst = custom_inst_tr;
    exec.custom_ubufs = custom_ubuf_trs;
    exec.clips = clip_trs;
    exec.clip_chunk_count = clip_chunk_count;
    exec.pipes = used_pipes;
    exec.path_pipes = used_path_pipes;
    exec.yuv_pipes = used_yuv_pipes;
    exec.stats = &stats;

    /* Record all active render passes in dependency order (offscreen masks/layers -> main target). */
    for (po = 0u; po < active_pass_count; po += bi) {
        const uint32_t gi = r->passes[pass_order[po]].group;
        const LnvR2dPass_ *p = &r->passes[pass_order[po]];
        const bool is_main = pass_order[po] == 0u;
        LnvGpuColorAttachment att;
        LnvGpuRenderPassDesc rp;

        bi = is_main ? 1u : plan.groups[gi].count;   /* that many side by side */
        memset(&att, 0, sizeof(att));   /* cleared to transparent */
        att.texture = p->tex;
        att.store = LNV_GPU_STORE_STORE;
        att.load = is_main ? c->load : LNV_GPU_LOAD_CLEAR;
        if (is_main || (p->replay != NULL && p->replay->clear_to_canvas)) {
            r2d_clear_color(c, att.clear);
        } else if (p->filter != NULL && !p->shares && p->format != LNV_GPU_FORMAT_RGBA16_FLOAT) {
            /* The pass writes its whole region. A bilinear read at the region's edge still touches the texel
             * outside with weight 0, which must be finite: recycled memory seen as floats may hold NaN. */
            att.load = LNV_GPU_LOAD_DONT_CARE;
        }
        rp = lnv_gpu_render_pass_desc_default();
        rp.color = &att;
        rp.color_count = 1u;

        lnv_gpu_cmd_begin_render_pass(use_cmd, &rp);
        stats.render_passes++;
        for (fi = 0u; fi < bi; ++fi) {
            const uint32_t pidx = pass_order[po + fi];
            p = &r->passes[pidx];
            if (p->filter != NULL || p->replay != NULL) stats.filter_passes++;
            else if (!is_main) stats.layers++;
            lnv_gpu_cmd_set_viewport(use_cmd, (float)p->cell_x, (float)p->cell_y, (float)p->width, (float)p->height, 0.0f, 1.0f);

#if LNV_RENDER2D_HAS_FILTERS
            if (p->filter != NULL) {
                if (p->shares) lnv_gpu_cmd_set_scissor(use_cmd, p->cell_x, p->cell_y, p->width, p->height);   /* items may have left another */
                lnv_r2d_filter_draw_(r, p->filter, use_cmd);
                stats.batches++;
                stats.texture_binds++;
            }
            for (i = 0u; p->replay != NULL && i < p->replay->count; ++i) {
                const LnvR2dReplaySeg_ *seg = &p->replay->segs[i];
                uint32_t from = seg->pass;
                r2d_draw_items(&exec, pass_item_off[from], pass_item_off[from] + seg->item_count,
                               &r->passes[from], p, seg, &seg->fp);
            }
#endif
            if (p->item_count > 0u) {
                r2d_draw_items(&exec, pass_item_off[pidx], pass_item_off[pidx] + p->item_count, p, p, NULL, &fp_trs[pidx]);
            }
        }
        lnv_gpu_cmd_end_render_pass(use_cmd);
    }

    r2d_layer_pool_count_(r, &stats);
    r2d_layer_pool_finish_canvas(r, false);

    if (own_cmd) {
        res = lnv_gpu_submit(r->device, use_cmd);
        lnv_r2d_atlas_flush_dedicated_destroys_(r);
        if (res != LNV_OK) return res;
    } else {
        res = lnv_gpu_cmd_error(use_cmd);
        lnv_r2d_atlas_flush_dedicated_destroys_(r);
        if (res != LNV_OK) return res;
    }

    stats.end_ns = lnv_time_now_ns() - begun_ns;
    r->last_stats = stats;
    return LNV_OK;
}

/* ---- Queries & stats ------------------------------------------------------------------------- */

LnvVec2 lnv_canvas_size(const LnvCanvas *c)
{
    if (c == NULL || c->content_scale <= 0.0f) return lnv_vec2(0.0f, 0.0f);
    return lnv_vec2((float)c->target_w / c->content_scale, (float)c->target_h / c->content_scale);
}

float lnv_canvas_content_scale(const LnvCanvas *c)
{
    return c != NULL ? c->content_scale : 0.0f;
}

LnvResult lnv_canvas_error(const LnvCanvas *c)
{
    if (c == NULL) return LNV_ERR_INVALID_ARGUMENT;
    return c->error != LNV_OK ? c->error : c->first_error;
}

void lnv_render2d_stats(const LnvRender2D *r, LnvRender2DStats *out_stats)
{
    uint32_t cap, written;
    LnvRender2DStats zero;
    const LnvRender2DStats *src;
    if (out_stats == NULL) return;
    cap = out_stats->size;
    LNV_ASSERT(cap >= sizeof(uint32_t));
    if (LNV_UNLIKELY(cap < sizeof(uint32_t))) return;
    written = cap < (uint32_t)sizeof(zero) ? cap : (uint32_t)sizeof(zero);
    if (r == NULL) {
        memset(&zero, 0, sizeof(zero));
        src = &zero;
    } else {
        src = &r->last_stats;
    }
    memcpy(out_stats, src, written);
    out_stats->size = written;
}
