/*
 * Lunivect Scene3D - 3D animation clips (Translation, Rotation slerp, Scale, Morph Weights;
 * Linear, Step, CubicSpline Hermite) and multi-clip blending (T6-S3D-01, RFC-0024 §3.3).
 * SPDX-License-Identifier: MIT
 */
#include "s3d_internal.h"
#include <float.h>

static uint32_t s3d_path_components_(LnvS3dAnimPath path, uint32_t morph_count)
{
    switch (path) {
    case LNV_S3D_ANIM_TRANSLATION:
    case LNV_S3D_ANIM_SCALE:
        return 3u;
    case LNV_S3D_ANIM_ROTATION:
        return 4u;
    case LNV_S3D_ANIM_WEIGHTS:
        return morph_count;
    default:
        return 0u;
    }
}

void lnv_s3d_clip_free_payload_(LnvScene3D *scene, LnvS3dClip_ *c)
{
    uint32_t i;
    if (c == NULL) return;
    if (c->channels != NULL) {
        for (i = 0u; i < c->channel_count; ++i) {
            LnvS3dAnimChannel_ *ch = &c->channels[i];
            if (ch->times_sec != NULL) {
                lnv_free(scene->allocator, ch->times_sec, (size_t)ch->keyframe_count * sizeof(float),
                         LNV_ALIGNOF(float));
            }
            if (ch->values != NULL) {
                size_t stride = (size_t)ch->components * (ch->interpolation == LNV_S3D_INTERP_CUBICSPLINE ? 3u : 1u);
                lnv_free(scene->allocator, ch->values, (size_t)ch->keyframe_count * stride * sizeof(float),
                         LNV_ALIGNOF(float));
            }
        }
        lnv_free(scene->allocator, c->channels, (size_t)c->channel_count * sizeof(LnvS3dAnimChannel_),
                 LNV_ALIGNOF(LnvS3dAnimChannel_));
        c->channels = NULL;
        c->channel_count = 0u;
    }
    if (c->name != NULL) {
        lnv_free(scene->allocator, c->name, c->name_bytes, 1u);
        c->name = NULL;
        c->name_bytes = 0u;
    }
}

static LnvQuat s3d_quat_slerp_shortest_(LnvQuat a, LnvQuat b, float t)
{
    float dot = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    if (dot < 0.0f) {
        b.x = -b.x; b.y = -b.y; b.z = -b.z; b.w = -b.w;
        dot = -dot;
    }
    if (dot > 0.9995f) {
        LnvQuat q = {
            a.x + (b.x - a.x) * t,
            a.y + (b.y - a.y) * t,
            a.z + (b.z - a.z) * t,
            a.w + (b.w - a.w) * t,
        };
        return lnv_s3d_quat_normalize_safe_(q);
    }
    {
        float theta0 = acosf(dot < -1.0f ? -1.0f : (dot > 1.0f ? 1.0f : dot));
        float theta = theta0 * t;
        float sin0 = sinf(theta0);
        float s0 = cosf(theta) - dot * sinf(theta) / sin0;
        float s1 = sinf(theta) / sin0;
        LnvQuat q = {
            s0 * a.x + s1 * b.x,
            s0 * a.y + s1 * b.y,
            s0 * a.z + s1 * b.z,
            s0 * a.w + s1 * b.w,
        };
        return lnv_s3d_quat_normalize_safe_(q);
    }
}

static void s3d_sample_channel_(const LnvS3dAnimChannel_ *ch, double time_sec, float *out_vals)
{
    uint32_t comp = ch->components;
    uint32_t kcount = ch->keyframe_count;
    uint32_t stride = comp * (ch->interpolation == LNV_S3D_INTERP_CUBICSPLINE ? 3u : 1u);
    uint32_t val_off = (ch->interpolation == LNV_S3D_INTERP_CUBICSPLINE) ? comp : 0u;
    uint32_t lo, hi, k;
    float t_f = (float)time_sec;

    if (kcount == 1u || t_f <= ch->times_sec[0]) {
        memcpy(out_vals, &ch->values[val_off], (size_t)comp * sizeof(float));
        return;
    }
    if (t_f >= ch->times_sec[kcount - 1u]) {
        memcpy(out_vals, &ch->values[(size_t)(kcount - 1u) * stride + val_off], (size_t)comp * sizeof(float));
        return;
    }

    lo = 0u;
    hi = kcount - 1u;
    while (lo + 1u < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (ch->times_sec[mid] <= t_f) lo = mid;
        else hi = mid;
    }

    {
        double t0 = (double)ch->times_sec[lo];
        double t1 = (double)ch->times_sec[hi];
        double dt = t1 - t0;
        double u = (dt > 1e-7) ? (((double)t_f - t0) / dt) : 0.0;
        if (u < 0.0 || !isfinite(u)) u = 0.0;
        else if (u > 1.0) u = 1.0;

        if (ch->interpolation == LNV_S3D_INTERP_STEP || dt <= 1e-7) {
            memcpy(out_vals, &ch->values[(size_t)lo * stride + val_off], (size_t)comp * sizeof(float));
            return;
        }
        if (ch->interpolation == LNV_S3D_INTERP_LINEAR) {
            const float *v0 = &ch->values[(size_t)lo * stride];
            const float *v1 = &ch->values[(size_t)hi * stride];
            if (ch->path == LNV_S3D_ANIM_ROTATION) {
                LnvQuat qa = {v0[0], v0[1], v0[2], v0[3]};
                LnvQuat qb = {v1[0], v1[1], v1[2], v1[3]};
                LnvQuat qr = s3d_quat_slerp_shortest_(lnv_s3d_quat_normalize_safe_(qa),
                                                      lnv_s3d_quat_normalize_safe_(qb), (float)u);
                out_vals[0] = qr.x; out_vals[1] = qr.y; out_vals[2] = qr.z; out_vals[3] = qr.w;
            } else {
                for (k = 0u; k < comp; ++k) {
                    /* Compute in double as (1-u)*v0 + u*v1 so opposing near-FLT_MAX keyframes never overflow. */
                    double v = (1.0 - u) * (double)v0[k] + u * (double)v1[k];
                    if (!isfinite(v)) out_vals[k] = v0[k];
                    else if (v > (double)FLT_MAX) out_vals[k] = FLT_MAX;
                    else if (v < -(double)FLT_MAX) out_vals[k] = -FLT_MAX;
                    else out_vals[k] = (float)v;
                }
            }
            return;
        }
        /* LNV_S3D_INTERP_CUBICSPLINE (glTF 2.0 Hermite: [in_tangent, value, out_tangent]) */
        {
            double u2 = u * u;
            double u3 = u2 * u;
            double h00 = 2.0 * u3 - 3.0 * u2 + 1.0;
            double h10 = u3 - 2.0 * u2 + u;
            double h01 = -2.0 * u3 + 3.0 * u2;
            double h11 = u3 - u2;
            const float *p0 = &ch->values[(size_t)lo * stride + comp];
            const float *b0 = &ch->values[(size_t)lo * stride + 2u * comp];
            const float *a1 = &ch->values[(size_t)hi * stride + 0u];
            const float *p1 = &ch->values[(size_t)hi * stride + comp];
            for (k = 0u; k < comp; ++k) {
                double t_b0 = (h10 != 0.0) ? (h10 * dt * (double)b0[k]) : 0.0;
                double t_a1 = (h11 != 0.0) ? (h11 * dt * (double)a1[k]) : 0.0;
                double v = h00 * (double)p0[k] + t_b0 + h01 * (double)p1[k] + t_a1;
                if (!isfinite(v)) out_vals[k] = p0[k];
                else if (v > (double)FLT_MAX) out_vals[k] = FLT_MAX;
                else if (v < -(double)FLT_MAX) out_vals[k] = -FLT_MAX;
                else out_vals[k] = (float)v;
            }
            if (ch->path == LNV_S3D_ANIM_ROTATION) {
                LnvQuat qr = {out_vals[0], out_vals[1], out_vals[2], out_vals[3]};
                qr = lnv_s3d_quat_normalize_safe_(qr);
                out_vals[0] = qr.x; out_vals[1] = qr.y; out_vals[2] = qr.z; out_vals[3] = qr.w;
            }
        }
    }
}

static LnvResult s3d_accumulate_node_channel_(LnvScene3D *scene, LnvS3dNode_ *n, const LnvS3dAnimChannel_ *ch,
                                              double time_sec, float blend_w)
{
    float vals[LNV_R3D_MAX_MORPH_TARGETS];
    uint32_t k;
    if (blend_w <= 0.0f) return LNV_OK;

    if (n->anim_tw == 0.0f && n->anim_rw == 0.0f && n->anim_sw == 0.0f && n->anim_ww == 0.0f) {
        /* Fail before touching weights so OOM never leaves a node stranded out of anim_touched_nodes (31#13). */
        if (lnv_vec_push(&scene->anim_touched_nodes, &n->self_id) != LNV_OK) {
            return LNV_ERR_OUT_OF_MEMORY;
        }
    }

    s3d_sample_channel_(ch, time_sec, vals);

    if (ch->path == LNV_S3D_ANIM_TRANSLATION) {
        n->anim_t.x += vals[0] * blend_w;
        n->anim_t.y += vals[1] * blend_w;
        n->anim_t.z += vals[2] * blend_w;
        n->anim_tw += blend_w;
    } else if (ch->path == LNV_S3D_ANIM_ROTATION) {
        LnvQuat q = {vals[0], vals[1], vals[2], vals[3]};
        q = lnv_s3d_quat_normalize_safe_(q);
        if (n->anim_rw > 0.0f) {
            float dot = n->anim_r.x * q.x + n->anim_r.y * q.y + n->anim_r.z * q.z + n->anim_r.w * q.w;
            if (dot < 0.0f) {
                q.x = -q.x; q.y = -q.y; q.z = -q.z; q.w = -q.w;
            }
        }
        n->anim_r.x += q.x * blend_w;
        n->anim_r.y += q.y * blend_w;
        n->anim_r.z += q.z * blend_w;
        n->anim_r.w += q.w * blend_w;
        n->anim_rw += blend_w;
    } else if (ch->path == LNV_S3D_ANIM_SCALE) {
        n->anim_s.x += vals[0] * blend_w;
        n->anim_s.y += vals[1] * blend_w;
        n->anim_s.z += vals[2] * blend_w;
        n->anim_sw += blend_w;
    } else if (ch->path == LNV_S3D_ANIM_WEIGHTS) {
        if (ch->morph_count > n->anim_w_count) n->anim_w_count = ch->morph_count;
        for (k = 0u; k < ch->morph_count; ++k) {
            n->anim_w[k] += vals[k] * blend_w;
        }
        n->anim_ww += blend_w;
    }
    return LNV_OK;
}

static void s3d_commit_touched_nodes_(LnvScene3D *scene)
{
    size_t i;
    for (i = 0u; i < scene->anim_touched_nodes.count; ++i) {
        uint64_t id = *LNV_VEC_AT(&scene->anim_touched_nodes, uint64_t, i);
        LnvS3dNode_ *n = (LnvS3dNode_ *)lnv_handle_table_get(&scene->nodes, id);
        bool trs_changed = false;
        bool weights_changed = false;
        LnvS3dTransform before;
        uint32_t k;
        if (n == NULL) continue;
        before = n->trs;
        if (n->anim_tw > 0.0f) {
            if (n->anim_tw < 1.0f) {
                n->trs.translation = lnv_vec3_add(lnv_vec3_scale(n->trs.translation, 1.0f - n->anim_tw), n->anim_t);
            } else {
                n->trs.translation = lnv_vec3_scale(n->anim_t, 1.0f / n->anim_tw);
            }
            trs_changed = true;
        }
        if (n->anim_rw > 0.0f) {
            LnvQuat q = lnv_s3d_quat_normalize_safe_(n->anim_r);
            if (n->anim_rw < 1.0f) {
                q = s3d_quat_slerp_shortest_(lnv_s3d_quat_normalize_safe_(n->trs.rotation), q, n->anim_rw);
            }
            n->trs.rotation = q;
            trs_changed = true;
        }
        if (n->anim_sw > 0.0f) {
            if (n->anim_sw < 1.0f) {
                n->trs.scale = lnv_vec3_add(lnv_vec3_scale(n->trs.scale, 1.0f - n->anim_sw), n->anim_s);
            } else {
                n->trs.scale = lnv_vec3_scale(n->anim_s, 1.0f / n->anim_sw);
            }
            trs_changed = true;
        }
        if (n->anim_ww > 0.0f) {
            float inv = (n->anim_ww < 1.0f) ? 1.0f : (1.0f / n->anim_ww);
            for (k = 0u; k < n->anim_w_count; ++k) {
                float was = n->morph_weights[k];
                if (n->anim_ww < 1.0f) {
                    n->morph_weights[k] = n->morph_weights[k] * (1.0f - n->anim_ww) + n->anim_w[k];
                } else {
                    n->morph_weights[k] = n->anim_w[k] * inv;
                }
                if (n->morph_weights[k] != was) weights_changed = true;
            }
            if (n->anim_w_count > n->morph_count) {
                n->morph_count = n->anim_w_count;
                weights_changed = true;
            }
        }
        /* A clip that only holds its last values comes here in every step, and changes nothing. */
        if (weights_changed) lnv_watch_tell_(scene->watching);
        if (trs_changed && memcmp(&before, &n->trs, sizeof(before)) != 0) {
            n->local_dirty = true;
            lnv_s3d_mark_dirty_subtree_(scene, n);
        }
        memset(&n->anim_t, 0, sizeof(n->anim_t));
        memset(&n->anim_r, 0, sizeof(n->anim_r));
        memset(&n->anim_s, 0, sizeof(n->anim_s));
        memset(n->anim_w, 0, sizeof(n->anim_w));
        n->anim_tw = 0.0f;
        n->anim_rw = 0.0f;
        n->anim_sw = 0.0f;
        n->anim_ww = 0.0f;
        n->anim_w_count = 0u;
    }
    lnv_vec_clear(&scene->anim_touched_nodes);
}

static double s3d_eval_clip_time_(const LnvS3dClip_ *c, bool *out_active)
{
    double dur = c->duration_sec;
    double raw = c->elapsed_sec;
    double t;
    bool odd_iter = false;
    *out_active = true;
    if (dur <= 0.0) return 0.0;

    if (c->loop) {
        double iter = floor(raw / dur);
        double parity = fmod(iter, 2.0);
        if (parity < 0.0) parity += 2.0;
        odd_iter = (parity >= 0.5);
        t = fmod(raw, dur);
        if (t < 0.0) t += dur;
    } else if (c->speed < 0.0f) {
        /* Negative speed starts at `dur` and counts down toward 0 (31#8). */
        if (raw <= 0.0) {
            if (c->fill_mode == LNV_ANIM_FILL_NONE || c->fill_mode == LNV_ANIM_FILL_BACKWARDS) {
                *out_active = false;
            }
            t = 0.0;
        } else if (raw >= dur) {
            t = dur;
        } else {
            t = raw;
        }
    } else {
        if (raw >= dur) {
            if (c->fill_mode == LNV_ANIM_FILL_NONE || c->fill_mode == LNV_ANIM_FILL_BACKWARDS) {
                *out_active = false;
            }
            t = dur;
        } else if (raw <= 0.0) {
            t = 0.0;
        } else {
            t = raw;
        }
    }

    if (c->direction == LNV_ANIM_DIR_REVERSE) {
        t = dur - t;
    } else if (c->direction == LNV_ANIM_DIR_ALTERNATE) {
        /* Non-looping single pass holds its final frame instead of flipping back to 0 (31#8). */
        if (c->loop && odd_iter) t = dur - t;
    } else if (c->direction == LNV_ANIM_DIR_ALTERNATE_REVERSE) {
        if (!c->loop || !odd_iter) t = dur - t;
    }
    return t;
}

LnvResult lnv_s3d_clip_create(LnvScene3D *scene, const LnvS3dClipDesc *desc, LnvS3dClip *out_clip)
{
    uint32_t i, j;
    uint64_t handle = 0u;
    void *payload = NULL;
    LnvS3dClip_ *c;
    double max_t = 0.0;
    LnvResult r;

    if (out_clip != NULL) out_clip->id = 0u;
    if (scene == NULL || desc == NULL || out_clip == NULL || desc->size < (uint32_t)sizeof(LnvS3dClipDesc)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    r = lnv_s3d_check_thread_(scene);
    if (r != LNV_OK) return r;
    if (desc->channel_count > LNV_S3D_MAX_CLIP_CHANNELS) {
        return lnv_context_fail(scene->ctx, LNV_ERR_LIMIT_EXCEEDED,
                                "lnv_s3d_clip_create: channel_count %u exceeds %u",
                                desc->channel_count, LNV_S3D_MAX_CLIP_CHANNELS);
    }
    if (desc->channel_count > 0u && desc->channels == NULL) {
        return lnv_context_fail(scene->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_s3d_clip_create: channels is NULL");
    }

    for (i = 0u; i < desc->channel_count; ++i) {
        const LnvS3dAnimChannelDesc *ch = &desc->channels[i];
        uint32_t comp;
        if (lnv_handle_table_get(&scene->nodes, ch->target_node.id) == NULL) {
            return lnv_context_fail(scene->ctx, LNV_ERR_STALE_HANDLE,
                                    "lnv_s3d_clip_create: channel %u has stale target_node", i);
        }
        if (ch->path == LNV_S3D_ANIM_WEIGHTS &&
            (ch->morph_count == 0u || ch->morph_count > LNV_R3D_MAX_MORPH_TARGETS)) {
            return lnv_context_fail(scene->ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_s3d_clip_create: WEIGHTS morph_count must be 1..%u",
                                    LNV_R3D_MAX_MORPH_TARGETS);
        }
        comp = s3d_path_components_(ch->path, ch->morph_count);
        if (comp == 0u || ch->interpolation > LNV_S3D_INTERP_CUBICSPLINE ||
            ch->keyframe_count == 0u || ch->times_sec == NULL || ch->values == NULL) {
            return lnv_context_fail(scene->ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_s3d_clip_create: invalid channel %u parameters", i);
        }
        for (j = 0u; j < ch->keyframe_count; ++j) {
            if (!isfinite(ch->times_sec[j]) || ch->times_sec[j] < 0.0f ||
                (j > 0u && ch->times_sec[j] < ch->times_sec[j - 1u])) {
                return lnv_context_fail(scene->ctx, LNV_ERR_INVALID_ARGUMENT,
                                        "lnv_s3d_clip_create: channel %u times must be finite & non-decreasing", i);
            }
            if ((double)ch->times_sec[j] > max_t) max_t = (double)ch->times_sec[j];
        }
        {
            size_t stride = (size_t)comp * (ch->interpolation == LNV_S3D_INTERP_CUBICSPLINE ? 3u : 1u);
            size_t vcount = 0u, vbytes = 0u, vk;
            if (lnv_mul_overflow_size((size_t)ch->keyframe_count, stride, &vcount) ||
                lnv_mul_overflow_size(vcount, sizeof(float), &vbytes)) {
                return lnv_context_fail(scene->ctx, LNV_ERR_LIMIT_EXCEEDED,
                                        "lnv_s3d_clip_create: channel %u values size overflow", i);
            }
            for (vk = 0u; vk < vcount; ++vk) {
                if (!isfinite(ch->values[vk])) {
                    return lnv_context_fail(scene->ctx, LNV_ERR_INVALID_ARGUMENT,
                                            "lnv_s3d_clip_create: channel %u values contain non-finite float", i);
                }
            }
        }
    }

    r = lnv_handle_table_create(&scene->clips, &handle, &payload);
    if (r != LNV_OK) return r;
    c = (LnvS3dClip_ *)payload;
    memset(c, 0, sizeof(*c));
    c->duration_sec = max_t;
    c->speed = 1.0f;
    c->weight = 1.0f;
    c->fill_mode = LNV_ANIM_FILL_BOTH;

    if (desc->name != NULL && desc->name[0] != '\0') {
        size_t len = strlen(desc->name);
        if (len >= LNV_S3D_MAX_NAME_LEN) len = LNV_S3D_MAX_NAME_LEN - 1u;
        c->name = (char *)lnv_alloc(scene->allocator, len + 1u, 1u);
        if (c->name == NULL) {
            (void)lnv_handle_table_release(&scene->clips, handle);
            return lnv_context_fail(scene->ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_s3d_clip_create: OOM");
        }
        memcpy(c->name, desc->name, len);
        c->name[len] = '\0';
        c->name_bytes = len + 1u;
    }

    if (desc->channel_count > 0u) {
        size_t cbytes = 0u;
        if (lnv_mul_overflow_size((size_t)desc->channel_count, sizeof(LnvS3dAnimChannel_), &cbytes)) {
            lnv_s3d_clip_free_payload_(scene, c);
            (void)lnv_handle_table_release(&scene->clips, handle);
            return lnv_context_fail(scene->ctx, LNV_ERR_LIMIT_EXCEEDED, "lnv_s3d_clip_create: overflow");
        }
        c->channels = (LnvS3dAnimChannel_ *)lnv_alloc(scene->allocator, cbytes, LNV_ALIGNOF(LnvS3dAnimChannel_));
        if (c->channels == NULL) {
            lnv_s3d_clip_free_payload_(scene, c);
            (void)lnv_handle_table_release(&scene->clips, handle);
            return lnv_context_fail(scene->ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_s3d_clip_create: OOM");
        }
        memset(c->channels, 0, cbytes);
        c->channel_count = desc->channel_count;

        for (i = 0u; i < desc->channel_count; ++i) {
            const LnvS3dAnimChannelDesc *src = &desc->channels[i];
            LnvS3dAnimChannel_ *dst = &c->channels[i];
            uint32_t comp = s3d_path_components_(src->path, src->morph_count);
            size_t stride = (size_t)comp * (src->interpolation == LNV_S3D_INTERP_CUBICSPLINE ? 3u : 1u);
            size_t tbytes = 0u;
            size_t vcount = 0u;
            size_t vbytes = 0u;
            if (lnv_mul_overflow_size((size_t)src->keyframe_count, sizeof(float), &tbytes) ||
                lnv_mul_overflow_size((size_t)src->keyframe_count, stride, &vcount) ||
                lnv_mul_overflow_size(vcount, sizeof(float), &vbytes)) {
                lnv_s3d_clip_free_payload_(scene, c);
                (void)lnv_handle_table_release(&scene->clips, handle);
                return lnv_context_fail(scene->ctx, LNV_ERR_LIMIT_EXCEEDED, "lnv_s3d_clip_create: overflow");
            }
            dst->target_node = src->target_node;
            dst->path = src->path;
            dst->interpolation = src->interpolation;
            dst->keyframe_count = src->keyframe_count;
            dst->morph_count = src->morph_count;
            dst->components = comp;
            dst->times_sec = (float *)lnv_alloc(scene->allocator, tbytes, LNV_ALIGNOF(float));
            dst->values = (float *)lnv_alloc(scene->allocator, vbytes, LNV_ALIGNOF(float));
            if (dst->times_sec == NULL || dst->values == NULL) {
                lnv_s3d_clip_free_payload_(scene, c);
                (void)lnv_handle_table_release(&scene->clips, handle);
                return lnv_context_fail(scene->ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_s3d_clip_create: OOM");
            }
            memcpy(dst->times_sec, src->times_sec, tbytes);
            memcpy(dst->values, src->values, vbytes);
        }
    }

    out_clip->id = handle;
    return LNV_OK;
}

void lnv_s3d_clip_destroy(LnvScene3D *scene, LnvS3dClip clip)
{
    LnvS3dClip_ *c;
    if (scene == NULL || clip.id == 0u) return;
    if (lnv_s3d_check_thread_(scene) != LNV_OK) return;
    c = (LnvS3dClip_ *)lnv_handle_table_get(&scene->clips, clip.id);
    if (c == NULL) return;
    lnv_s3d_clip_free_payload_(scene, c);
    (void)lnv_handle_table_release(&scene->clips, clip.id);
}

LnvResult lnv_s3d_clip_duration(const LnvScene3D *scene, LnvS3dClip clip, double *out_duration_sec)
{
    const LnvS3dClip_ *c;
    LnvResult r;
    if (out_duration_sec != NULL) *out_duration_sec = 0.0;
    if (scene == NULL || out_duration_sec == NULL || clip.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_s3d_check_thread_(scene);
    if (r != LNV_OK) return r;
    c = (const LnvS3dClip_ *)lnv_handle_table_get(&((LnvScene3D *)(uintptr_t)scene)->clips, clip.id);
    if (c == NULL) return lnv_context_fail(scene->ctx, LNV_ERR_STALE_HANDLE, "lnv_s3d_clip_duration: stale clip");
    *out_duration_sec = c->duration_sec;
    return LNV_OK;
}

LnvResult lnv_s3d_clip_play(LnvScene3D *scene, LnvS3dClip clip, const LnvS3dClipPlayDesc *desc)
{
    LnvS3dClip_ *c;
    LnvS3dClipPlayDesc d;
    LnvResult r;
    if (scene == NULL || clip.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_s3d_check_thread_(scene);
    if (r != LNV_OK) return r;
    c = (LnvS3dClip_ *)lnv_handle_table_get(&scene->clips, clip.id);
    if (c == NULL) return lnv_context_fail(scene->ctx, LNV_ERR_STALE_HANDLE, "lnv_s3d_clip_play: stale clip");

    d = lnv_s3d_clip_play_desc_init();
    if (desc != NULL) {
        if (desc->size < (uint32_t)sizeof(LnvS3dClipPlayDesc)) {
            return lnv_context_fail(scene->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_s3d_clip_play: invalid desc size");
        }
        d = *desc;
    }
    c->playing = true;
    c->clock = d.clock;
    c->direction = d.direction;
    c->fill_mode = d.fill_mode;
    c->speed = (d.speed != 0.0f && isfinite(d.speed)) ? d.speed : 1.0f;
    c->weight = (d.weight > 0.0f && isfinite(d.weight)) ? (d.weight > 1.0f ? 1.0f : d.weight) : 1.0f;
    c->loop = d.loop;
    c->elapsed_sec = (!c->loop && c->speed < 0.0f) ? c->duration_sec : 0.0;
    c->has_clock_base = false;
    c->shown = false;
    lnv_watch_tell_(scene->watching);
    return LNV_OK;
}

LnvResult lnv_s3d_clip_stop(LnvScene3D *scene, LnvS3dClip clip)
{
    LnvS3dClip_ *c;
    LnvResult r;
    if (scene == NULL || clip.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_s3d_check_thread_(scene);
    if (r != LNV_OK) return r;
    c = (LnvS3dClip_ *)lnv_handle_table_get(&scene->clips, clip.id);
    if (c == NULL) return lnv_context_fail(scene->ctx, LNV_ERR_STALE_HANDLE, "lnv_s3d_clip_stop: stale clip");
    c->playing = false;
    return LNV_OK;
}

LnvResult lnv_s3d_clip_sample(LnvScene3D *scene, LnvS3dClip clip, double time_sec, float blend_weight)
{
    const LnvS3dClip_ *c;
    uint32_t i;
    LnvResult r;
    if (scene == NULL || clip.id == 0u || !isfinite(time_sec) || !isfinite(blend_weight)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    r = lnv_s3d_check_thread_(scene);
    if (r != LNV_OK) return r;
    c = (const LnvS3dClip_ *)lnv_handle_table_get(&scene->clips, clip.id);
    if (c == NULL) return lnv_context_fail(scene->ctx, LNV_ERR_STALE_HANDLE, "lnv_s3d_clip_sample: stale clip");
    if (blend_weight <= 0.0f) return LNV_OK;
    if (blend_weight > 1.0f) blend_weight = 1.0f;

    lnv_vec_clear(&scene->anim_touched_nodes);
    for (i = 0u; i < c->channel_count; ++i) {
        const LnvS3dAnimChannel_ *ch = &c->channels[i];
        LnvS3dNode_ *n = (LnvS3dNode_ *)lnv_handle_table_get(&scene->nodes, ch->target_node.id);
        if (n != NULL) {
            r = s3d_accumulate_node_channel_(scene, n, ch, time_sec, blend_weight);
            if (r != LNV_OK) {
                s3d_commit_touched_nodes_(scene);
                return r;
            }
        }
    }
    s3d_commit_touched_nodes_(scene);
    return LNV_OK;
}

LnvResult lnv_s3d_apply_playing_clips_(LnvScene3D *scene, double dt_sec, bool use_clock,
                                       LnvAnimClock clock, int64_t time_ns)
{
    uint32_t cursor = 0u;
    uint64_t h = 0u;
    void *payload = NULL;

    lnv_vec_clear(&scene->anim_touched_nodes);
    while (lnv_handle_table_next(&scene->clips, &cursor, &h, &payload)) {
        LnvS3dClip_ *c = (LnvS3dClip_ *)payload;
        bool active = false;
        double eval_t;
        uint32_t i;
        if (!c->playing) continue;
        if (use_clock) {
            if (c->clock != clock) continue;
            if (!c->has_clock_base) {
                c->last_clock_ns = time_ns;
                c->has_clock_base = true;
            } else if (time_ns > c->last_clock_ns) {
                /* Unsigned difference prevents int64 overflow; ignore backward timestamps without resetting base (31#12). */
                uint64_t diff_ns = (uint64_t)time_ns - (uint64_t)c->last_clock_ns;
                double d = (double)diff_ns * 1e-9;
                c->elapsed_sec += d * (double)c->speed;
                c->last_clock_ns = time_ns;
            }
        } else {
            if (c->clock == LNV_ANIM_CLOCK_MANUAL) continue;
            c->elapsed_sec += dt_sec * (double)c->speed;
        }

        eval_t = s3d_eval_clip_time_(c, &active);
        c->shown = true;
        if (!active) {
            c->playing = false;
            continue;
        }
        for (i = 0u; i < c->channel_count; ++i) {
            const LnvS3dAnimChannel_ *ch = &c->channels[i];
            LnvS3dNode_ *n = (LnvS3dNode_ *)lnv_handle_table_get(&scene->nodes, ch->target_node.id);
            if (n != NULL) {
                LnvResult ar = s3d_accumulate_node_channel_(scene, n, ch, eval_t, c->weight);
                if (ar != LNV_OK) {
                    s3d_commit_touched_nodes_(scene);
                    return ar;
                }
            }
        }
    }
    s3d_commit_touched_nodes_(scene);
    return lnv_s3d_flush_transforms_(scene);
}

LnvResult lnv_s3d_update(LnvScene3D *scene, double dt_sec)
{
    LnvResult r;
    if (scene == NULL || !isfinite(dt_sec) || dt_sec < 0.0) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_s3d_check_thread_(scene);
    if (r != LNV_OK) return r;
    return lnv_s3d_apply_playing_clips_(scene, dt_sec, false, LNV_ANIM_CLOCK_CONTENT, 0);
}

LnvResult lnv_s3d_update_clock(LnvScene3D *scene, LnvAnimClock clock, int64_t time_ns)
{
    LnvResult r;
    if (scene == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_s3d_check_thread_(scene);
    if (r != LNV_OK) return r;
    return lnv_s3d_apply_playing_clips_(scene, 0.0, true, clock, time_ns);
}

bool lnv_s3d_is_playing(const LnvScene3D *scene, LnvAnimClock clock)
{
    uint32_t cursor = 0u;
    uint64_t h = 0u;
    void *payload = NULL;
    if (scene == NULL || lnv_s3d_check_thread_(scene) != LNV_OK) return false;
    while (lnv_handle_table_next(&((LnvScene3D *)(uintptr_t)scene)->clips, &cursor, &h, &payload)) {
        const LnvS3dClip_ *c = (const LnvS3dClip_ *)payload;
        if (!c->playing || c->clock != clock) continue;
        if (!c->shown) return true;
        if (c->duration_sec <= 0.0) continue;
        if (c->loop || (c->speed < 0.0f ? c->elapsed_sec > 0.0 : c->elapsed_sec < c->duration_sec)) return true;
    }
    return false;
}
