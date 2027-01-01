/*
 * Lunivect UI - shadows, filters and frosted glass of controls (T6-FX-10a, RFC-0029 §6.4): checking and comparing
 * the two list values, what lies between two of them, and drawing them. ui_draw.c calls in here only for nodes whose hot flags say so.
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"

#include <float.h>
#include <math.h>
#include <string.h>

/* ==== Values ================================================================================== */

LnvResult lnv_uifx_validate_(const LnvUi *ui, const LnvValue *val)
{
    uint32_t i = 0u;
    if (val->type == LNV_VALUE_SHADOWS) {
        const LnvUiShadow *s = val->u.shadows.items;
        if (val->u.shadows.count > LNV_UI_MAX_SHADOWS) {
            return ui == NULL ? LNV_ERR_LIMIT_EXCEEDED
                              : lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "%u shadows, at most %u are allowed",
                                             (unsigned)val->u.shadows.count, (unsigned)LNV_UI_MAX_SHADOWS);
        }
        if (val->u.shadows.count > 0u && s == NULL) return LNV_ERR_INVALID_ARGUMENT;
        for (i = 0u; i < val->u.shadows.count; ++i) {
            if (!isfinite(s[i].offset.x) || !isfinite(s[i].offset.y) || !isfinite(s[i].blur) || s[i].blur < 0.0f ||
                !isfinite(s[i].spread) || (s[i].flags & ~LNV_UI_SHADOW_INSET) != 0u) {
                return ui == NULL ? LNV_ERR_INVALID_ARGUMENT
                                  : lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "shadow %u has invalid parameters", (unsigned)i);
            }
        }
        return LNV_OK;
    } else {
        const char *why = NULL;
        LnvResult r = lnv_r2d_filter_check_(ui != NULL ? ui->render2d : NULL, val->u.filters.items, val->u.filters.count,
                                            &i, &why);
        if (r == LNV_OK || ui == NULL) return r;
        if (why != NULL) return lnv_ui_fail_(ui, r, "filter %u: %s", (unsigned)i, why);
        return lnv_ui_fail_(ui, r, "%u filters, at most %u are allowed", (unsigned)val->u.filters.count,
                            (unsigned)LNV_CANVAS_MAX_LAYER_FILTERS);
    }
}

/* The parameters of a kind: what is behind them in the union has no meaning and may differ, and an LnvFilterCode has one address in the
 * library and another in a program that uses it as a DLL. */
static size_t lnv_uifx_param_bytes_(LnvFilterKind kind)
{
    switch (kind) {
    case LNV_FILTER_GAUSSIAN_BLUR: return sizeof(LnvFilterBlur);
    case LNV_FILTER_DROP_SHADOW:
    case LNV_FILTER_INNER_SHADOW: return sizeof(LnvFilterShadow);
    case LNV_FILTER_COLOR_MATRIX: return sizeof(LnvFilterColorMatrix);
    case LNV_FILTER_MORPHOLOGY: return sizeof(LnvFilterMorphology);
    case LNV_FILTER_COLOR_LUT: return offsetof(LnvFilterLut, code);
    case LNV_FILTER_OUTLINE: return offsetof(LnvFilterOutline, code);
    case LNV_FILTER_FADE: return sizeof(LnvFilterFade);
    case LNV_FILTER_NOISE: return sizeof(LnvFilterNoise);
    case LNV_FILTER_BLOOM: return offsetof(LnvFilterBloom, code);
    case LNV_FILTER_CUSTOM: return offsetof(LnvFilterCustom, params) + sizeof(((const LnvFilterCustom *)NULL)->params);
    default: return 0u;
    }
}

bool lnv_uifx_equals_(const LnvValue *a, const LnvValue *b)
{
    uint32_t i;
    if (a->type != b->type) return false;
    if (a->type == LNV_VALUE_SHADOWS) {
        if (a->u.shadows.count != b->u.shadows.count) return false;
        return a->u.shadows.count == 0u || a->u.shadows.items == b->u.shadows.items ||
               memcmp(a->u.shadows.items, b->u.shadows.items, (size_t)a->u.shadows.count * sizeof(LnvUiShadow)) == 0;
    }
    if (a->u.filters.count != b->u.filters.count) return false;
    if (a->u.filters.items == b->u.filters.items) return true;
    for (i = 0u; i < a->u.filters.count; ++i) {
        const LnvFilterOp *x = &a->u.filters.items[i], *y = &b->u.filters.items[i];
        if (x->kind != y->kind || memcmp(&x->u, &y->u, lnv_uifx_param_bytes_(x->kind)) != 0) return false;
    }
    return true;
}

/* ==== Animation =============================================================================== */

/* Fill in the layers that a change of shadows goes through; UINT32_MAX: too many of them. */
static uint32_t lnv_uifx_pair_shadows_(const LnvValue *from, const LnvValue *to, LnvUiShadow *f, LnvUiShadow *t)
{
    uint32_t n = 0u, i, k;
    for (i = 0u; i < from->u.shadows.count || i < to->u.shadows.count; ++i) {
        const LnvUiShadow *end[2];
        end[0] = i < from->u.shadows.count ? &from->u.shadows.items[i] : NULL;
        end[1] = i < to->u.shadows.count ? &to->u.shadows.items[i] : NULL;
        if (end[0] != NULL && end[1] != NULL && ((end[0]->flags ^ end[1]->flags) & LNV_UI_SHADOW_INSET) == 0u) {
            if (n == LNV_UI_MAX_SHADOWS) return UINT32_MAX;
            f[n] = *end[0];
            t[n++] = *end[1];
            continue;
        }
        /* Each of the two fades by itself, where it is. An invisible one is left out: it may be what an earlier
         * change of mind has left behind. */
        for (k = 0u; k < 2u; ++k) {
            if (end[k] == NULL || end[k]->color.a == 0u) continue;
            if (n == LNV_UI_MAX_SHADOWS) return UINT32_MAX;
            f[n] = t[n] = *end[k];
            if (k == 0u) t[n].color.a = 0u;
            else f[n].color.a = 0u;
            n++;
        }
    }
    return n;
}

/* The same kind of step with parameters that leave a picture as it is. */
static LnvFilterOp lnv_uifx_neutral_(const LnvFilterOp *op)
{
    LnvFilterOp n = *op;
    uint32_t i;
    switch (op->kind) {
    case LNV_FILTER_GAUSSIAN_BLUR: n.u.blur.sigma_x = n.u.blur.sigma_y = 0.0f; break;
    case LNV_FILTER_DROP_SHADOW:
    case LNV_FILTER_INNER_SHADOW: n.u.shadow.color.a = 0u; break;
    case LNV_FILTER_COLOR_MATRIX:
        for (i = 0u; i < 20u; ++i) n.u.matrix.m[i] = i % 6u == 0u ? 1.0f : 0.0f;
        break;
    case LNV_FILTER_MORPHOLOGY: n.u.morphology.radius_x = n.u.morphology.radius_y = 0.0f; break;
    case LNV_FILTER_COLOR_LUT: n.u.lut.amount = 0.0f; break;
    case LNV_FILTER_OUTLINE: n.u.outline.color.a = 0u; break;
    case LNV_FILTER_FADE: n.u.fade.from_opacity = n.u.fade.to_opacity = 1.0f; break;
    case LNV_FILTER_NOISE: n.u.noise.amount = 0.0f; break;
    case LNV_FILTER_BLOOM: n.u.bloom.intensity = 0.0f; break;
    case LNV_FILTER_CUSTOM: memset(n.u.custom.params, 0, sizeof(n.u.custom.params)); break;   /* what LnvFilterCustom asks of a shader */
    default: break;
    }
    return n;
}

/* As above; UINT32_MAX: the two do different things. */
static uint32_t lnv_uifx_pair_filters_(const LnvValue *from, const LnvValue *to, LnvFilterOp *f, LnvFilterOp *t)
{
    uint32_t fc = from->u.filters.count, tc = to->u.filters.count, n = fc > 0u ? fc : tc, i;
    if (fc > 0u && tc > 0u && fc != tc) return UINT32_MAX;
    for (i = 0u; i < n; ++i) {
        if (fc > 0u && tc > 0u) {
            const LnvFilterOp *a = &from->u.filters.items[i], *b = &to->u.filters.items[i];
            if (a->kind != b->kind) return UINT32_MAX;
            if (a->kind == LNV_FILTER_CUSTOM && (a->u.custom.effect != b->u.custom.effect ||
                                                 a->u.custom.texture.id != b->u.custom.texture.id)) return UINT32_MAX;
        }
        f[i] = fc > 0u ? from->u.filters.items[i] : lnv_uifx_neutral_(&to->u.filters.items[i]);
        t[i] = tc > 0u ? to->u.filters.items[i] : lnv_uifx_neutral_(&from->u.filters.items[i]);
    }
    return n;
}

LnvResult lnv_uifx_anim_create_(LnvUi *ui, const LnvValue *from, const LnvValue *to, LnvUiFxAnim_ **out,
                                LnvUiStoredVal_ *out_val)
{
    LnvUiShadow sf[LNV_UI_MAX_SHADOWS], st[LNV_UI_MAX_SHADOWS];
    LnvFilterOp ff[LNV_CANVAS_MAX_LAYER_FILTERS], ft[LNV_CANVAS_MAX_LAYER_FILTERS];
    LnvUiFxAnim_ *fx;
    LnvValue vf, vt;
    LnvResult r;
    uint32_t n;
    *out = NULL;
    memset(out_val, 0, sizeof(*out_val));
    if (from->type != to->type) return LNV_ERR_INVALID_ARGUMENT;
    if (to->type == LNV_VALUE_SHADOWS) {
        n = lnv_uifx_pair_shadows_(from, to, sf, st);
        vf = lnv_value_shadows(sf, n);
        vt = lnv_value_shadows(st, n);
    } else {
        n = lnv_uifx_pair_filters_(from, to, ff, ft);
        vf = lnv_value_filters(ff, n);
        vt = lnv_value_filters(ft, n);
    }
    if (n == UINT32_MAX) return LNV_ERR_UNSUPPORTED;
    fx = (LnvUiFxAnim_ *)lnv_alloc(ui->alloc, sizeof(*fx), LNV_ALIGNOF(LnvUiFxAnim_));
    if (fx == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(fx, 0, sizeof(*fx));
    r = lnv_uival_copy_in_(ui, &vf, &fx->from);
    if (r == LNV_OK) r = lnv_uival_copy_in_(ui, &vt, &fx->to);
    if (r == LNV_OK) r = lnv_uival_copy_in_(ui, &vf, out_val);
    if (r != LNV_OK) {
        lnv_uifx_anim_free_(ui, fx);
        return r;
    }
    *out = fx;
    return LNV_OK;
}

void lnv_uifx_anim_free_(LnvUi *ui, LnvUiFxAnim_ *fx)
{
    if (fx == NULL) return;
    lnv_uival_free_(ui, &fx->from);
    lnv_uival_free_(ui, &fx->to);
    lnv_free(ui->alloc, fx, sizeof(*fx), LNV_ALIGNOF(LnvUiFxAnim_));
}

/* `t` may lie outside of 0..1 (an easing that overshoots). The result is always a value that could have been set. */
static float lnv_uifx_mix_(float a, float b, float t)
{
    double v = (double)a + ((double)b - (double)a) * (double)t;
    if (v > (double)FLT_MAX) return FLT_MAX;
    return v < -(double)FLT_MAX ? -FLT_MAX : (float)v;
}

static float lnv_uifx_mix_size_(float a, float b, float t)
{
    float v = lnv_uifx_mix_(a, b, t);
    return v > 0.0f ? v : 0.0f;
}

static LnvColor8 lnv_uifx_mix_color_(LnvColor8 a, LnvColor8 b, float t)
{
    LnvAnimValue va = lnv_anim_value_color8(a), vb = lnv_anim_value_color8(b);
    if (t == 0.0f) return a;
    if (t == 1.0f) return b;
    va = lnv_anim_value_lerp(&va, &vb, t, LNV_ANIM_COLOR_OKLAB);   /* what `Color` properties use */
    return lnv_color_to_srgb8(va.v.color);
}

/* `out` holds a copy of `b`: whole numbers, enumerations and flags are those of the end. */
static void lnv_uifx_mix_filter_(const LnvFilterOp *a, const LnvFilterOp *b, float t, LnvFilterOp *out)
{
    uint32_t i;
    switch (b->kind) {
    case LNV_FILTER_GAUSSIAN_BLUR:
        out->u.blur.sigma_x = lnv_uifx_mix_size_(a->u.blur.sigma_x, b->u.blur.sigma_x, t);
        out->u.blur.sigma_y = lnv_uifx_mix_size_(a->u.blur.sigma_y, b->u.blur.sigma_y, t);
        break;
    case LNV_FILTER_DROP_SHADOW:
    case LNV_FILTER_INNER_SHADOW:
        out->u.shadow.offset.x = lnv_uifx_mix_(a->u.shadow.offset.x, b->u.shadow.offset.x, t);
        out->u.shadow.offset.y = lnv_uifx_mix_(a->u.shadow.offset.y, b->u.shadow.offset.y, t);
        out->u.shadow.sigma = lnv_uifx_mix_size_(a->u.shadow.sigma, b->u.shadow.sigma, t);
        out->u.shadow.spread = lnv_uifx_mix_(a->u.shadow.spread, b->u.shadow.spread, t);
        out->u.shadow.intensity = lnv_uifx_mix_size_(a->u.shadow.intensity, b->u.shadow.intensity, t);
        out->u.shadow.color = lnv_uifx_mix_color_(a->u.shadow.color, b->u.shadow.color, t);
        break;
    case LNV_FILTER_COLOR_MATRIX:
        for (i = 0u; i < 20u; ++i) out->u.matrix.m[i] = lnv_uifx_mix_(a->u.matrix.m[i], b->u.matrix.m[i], t);
        break;
    case LNV_FILTER_MORPHOLOGY: {
        float x = lnv_uifx_mix_(a->u.morphology.radius_x, b->u.morphology.radius_x, t);
        float y = lnv_uifx_mix_(a->u.morphology.radius_y, b->u.morphology.radius_y, t);
        if ((x < 0.0f && y > 0.0f) || (x > 0.0f && y < 0.0f)) {   /* no filter grows one way and shrinks the other */
            if (fabsf(x) < fabsf(y)) x = 0.0f;
            else y = 0.0f;
        }
        out->u.morphology.radius_x = x;
        out->u.morphology.radius_y = y;
        break;
    }
    case LNV_FILTER_COLOR_LUT: out->u.lut.amount = lnv_uifx_mix_(a->u.lut.amount, b->u.lut.amount, t); break;
    case LNV_FILTER_OUTLINE:
        out->u.outline.outer = lnv_uifx_mix_size_(a->u.outline.outer, b->u.outline.outer, t);
        out->u.outline.inner = lnv_uifx_mix_size_(a->u.outline.inner, b->u.outline.inner, t);
        out->u.outline.color = lnv_uifx_mix_color_(a->u.outline.color, b->u.outline.color, t);
        break;
    case LNV_FILTER_FADE:
        out->u.fade.from.x = lnv_uifx_mix_(a->u.fade.from.x, b->u.fade.from.x, t);
        out->u.fade.from.y = lnv_uifx_mix_(a->u.fade.from.y, b->u.fade.from.y, t);
        out->u.fade.to.x = lnv_uifx_mix_(a->u.fade.to.x, b->u.fade.to.x, t);
        out->u.fade.to.y = lnv_uifx_mix_(a->u.fade.to.y, b->u.fade.to.y, t);
        out->u.fade.from_opacity = lnv_uifx_mix_(a->u.fade.from_opacity, b->u.fade.from_opacity, t);
        out->u.fade.to_opacity = lnv_uifx_mix_(a->u.fade.to_opacity, b->u.fade.to_opacity, t);
        break;
    case LNV_FILTER_NOISE:
        out->u.noise.amount = lnv_uifx_mix_(a->u.noise.amount, b->u.noise.amount, t);
        out->u.noise.size = lnv_uifx_mix_size_(a->u.noise.size, b->u.noise.size, t);
        break;
    case LNV_FILTER_BLOOM:
        out->u.bloom.radius = lnv_uifx_mix_size_(a->u.bloom.radius, b->u.bloom.radius, t);
        out->u.bloom.intensity = lnv_uifx_mix_size_(a->u.bloom.intensity, b->u.bloom.intensity, t);
        out->u.bloom.threshold = lnv_uifx_mix_(a->u.bloom.threshold, b->u.bloom.threshold, t);
        out->u.bloom.soft_knee = lnv_uifx_mix_(a->u.bloom.soft_knee, b->u.bloom.soft_knee, t);
        out->u.bloom.tint = lnv_uifx_mix_color_(a->u.bloom.tint, b->u.bloom.tint, t);
        break;
    case LNV_FILTER_CUSTOM:
        out->u.custom.outset = lnv_uifx_mix_size_(a->u.custom.outset, b->u.custom.outset, t);
        if (out->u.custom.outset > LNV_FILTER_CUSTOM_MAX_OUTSET) out->u.custom.outset = LNV_FILTER_CUSTOM_MAX_OUTSET;
        out->u.custom.blur = lnv_uifx_mix_size_(a->u.custom.blur, b->u.custom.blur, t);
        for (i = 0u; i < 16u; ++i) out->u.custom.params[i] = lnv_uifx_mix_(a->u.custom.params[i], b->u.custom.params[i], t);
        break;
    default:
        break;
    }
}

void lnv_uifx_anim_step_(const LnvUiFxAnim_ *fx, float t, LnvUiStoredVal_ *val)
{
    uint32_t i;
    if (fx->to.type == LNV_VALUE_SHADOWS) {
        for (i = 0u; i < fx->to.u.shadows.count; ++i) {
            const LnvUiShadow *a = &fx->from.u.shadows.items[i], *b = &fx->to.u.shadows.items[i];
            LnvUiShadow *s = &val->u.shadows.items[i];
            *s = *b;
            s->offset.x = lnv_uifx_mix_(a->offset.x, b->offset.x, t);
            s->offset.y = lnv_uifx_mix_(a->offset.y, b->offset.y, t);
            s->blur = lnv_uifx_mix_size_(a->blur, b->blur, t);
            s->spread = lnv_uifx_mix_(a->spread, b->spread, t);
            s->color = lnv_uifx_mix_color_(a->color, b->color, t);
        }
    } else {
        for (i = 0u; i < fx->to.u.filters.count; ++i) {
            val->u.filters.items[i] = fx->to.u.filters.items[i];
            lnv_uifx_mix_filter_(&fx->from.u.filters.items[i], &fx->to.u.filters.items[i], t, &val->u.filters.items[i]);
        }
    }
}

/* ==== Drawing ================================================================================= */

#define LNV_UIFX_LOGGED_DEPTH 0x1u
#define LNV_UIFX_LOGGED_FILTER 0x2u
#define LNV_UIFX_LOGGED_BACKDROP 0x4u
#define LNV_UIFX_LOGGED_TEXTURE 0x8u

#define LNV_UIFX_MAX_FILTER_DEPTH 6u      /* the other layers are for round clips inside of each other */
#define LNV_UIFX_BOX_LIMIT 1.0e7f         /* DIP; the canvas refuses bounds that are not finite */
#define LNV_UIFX_OVERDRAW 16.0f           /* what a control may draw outside of its border box, such as a focus ring */

static void lnv_uifx_log_once_(LnvUi *ui, uint8_t bit, LnvLogLevel level, const char *message)
{
    if ((ui->fx_logged & bit) != 0u) return;
    ui->fx_logged |= bit;
    lnv_log_write(lnv_context_log_sink(ui->ctx), level, "ui", NULL, 0, "%s", message);
}

typedef struct LnvUiFxBox_ {
    float x0, y0, x1, y1;                 /* x1 < x0: empty */
} LnvUiFxBox_;

static float lnv_uifx_limit_(float v)
{
    if (!(v > -LNV_UIFX_BOX_LIMIT)) return -LNV_UIFX_BOX_LIMIT;   /* NaN too */
    return v < LNV_UIFX_BOX_LIMIT ? v : LNV_UIFX_BOX_LIMIT;
}

static void lnv_uifx_box_add_(LnvUiFxBox_ *box, const LnvMat3 *xf, float x0, float y0, float x1, float y1)
{
    uint32_t i;
    for (i = 0u; i < 4u; ++i) {
        LnvVec2 p = lnv_mat3_transform_point(*xf, lnv_vec2((i & 1u) != 0u ? x1 : x0, (i & 2u) != 0u ? y1 : y0));
        p.x = lnv_uifx_limit_(p.x);
        p.y = lnv_uifx_limit_(p.y);
        if (box->x1 < box->x0) {
            box->x0 = box->x1 = p.x;
            box->y0 = box->y1 = p.y;
        } else {
            box->x0 = p.x < box->x0 ? p.x : box->x0;
            box->x1 = p.x > box->x1 ? p.x : box->x1;
            box->y0 = p.y < box->y0 ? p.y : box->y0;
            box->y1 = p.y > box->y1 ? p.y : box->y1;
        }
    }
}

/* How far the filters of a node inside carry its picture outwards, in DIP. */
static float lnv_uifx_filter_reach_(const LnvValue *v)
{
    float reach = 0.0f;
    uint32_t i;
    for (i = 0u; i < v->u.filters.count; ++i) {
        const LnvFilterOp *op = &v->u.filters.items[i];
        if (op->kind == LNV_FILTER_GAUSSIAN_BLUR) {
            reach += 3.0f * fmaxf(op->u.blur.sigma_x, op->u.blur.sigma_y);
        } else if (op->kind == LNV_FILTER_DROP_SHADOW) {
            reach += fmaxf(fabsf(op->u.shadow.offset.x), fabsf(op->u.shadow.offset.y)) + 3.0f * op->u.shadow.sigma +
                     fmaxf(op->u.shadow.spread, 0.0f);
        } else if (op->kind == LNV_FILTER_MORPHOLOGY) {
            reach += fmaxf(fmaxf(op->u.morphology.radius_x, op->u.morphology.radius_y), 0.0f);
        } else if (op->kind == LNV_FILTER_OUTLINE) {
            reach += op->u.outline.outer;
        } else if (op->kind == LNV_FILTER_BLOOM) {
            reach += 6.0f * (op->u.bloom.radius + 1.0f);      /* where even its widest blur ends */
        } else if (op->kind == LNV_FILTER_CUSTOM) {
            reach += op->u.custom.outset + 3.0f * op->u.custom.blur;
        }
    }
    return lnv_uifx_limit_(reach);
}

static bool lnv_uifx_list_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId id, LnvValue *out)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, id);
    if (pe == NULL || !lnv_uiprop_is_applicable_(ui, n, pe)) return false;
    (void)lnv_uiprop_eval_(ui, n, pe, out);
    return true;
}

bool lnv_uifx_textures_there_(LnvUi *ui, const LnvValue *v)
{
    uint32_t i, at = 0u;
    const char *why = NULL;
    for (i = 0u; i < v->u.filters.count; ++i) {
        if (v->u.filters.items[i].kind != LNV_FILTER_COLOR_LUT && v->u.filters.items[i].kind != LNV_FILTER_CUSTOM) continue;
        if (lnv_r2d_filter_check_(ui->render2d, v->u.filters.items, v->u.filters.count, &at, &why) == LNV_OK) return true;
        lnv_uifx_log_once_(ui, LNV_UIFX_LOGGED_TEXTURE, LNV_LOG_WARN,
                           "a filter is left out: a texture in it has been destroyed. Give the control other filters before that");
        return false;
    }
    return true;
}

static void lnv_uifx_children_add_(const LnvUi *ui, const LnvUiNode_ *n, const LnvMat3 *xf, LnvUiFxBox_ *box);

/* Add the border boxes of `n` and of everything visible in it, with their shadows. `xf` leads to the layer's
 * coordinates. A node that clips its children ends at its own box. */
static void lnv_uifx_subtree_box_(const LnvUi *ui, const LnvUiNode_ *n, const LnvMat3 *xf, bool is_top, LnvUiFxBox_ *box)
{
    const LnvUiClassEntry_ *cls;
    const LnvUiClassHooks_ *hooks;
    float w = n->layout.bounds.w, h = n->layout.bounds.h, grow = 0.0f;
    LnvValue v;
    LnvRect area;
    LnvMat3 project;
    uint32_t i;

    if (!is_top && (n->layout_cache.flags & LNV_UI_HOT_FLAG_FILTER) != 0u &&
        lnv_uifx_list_(ui, n, LNV_PROP_FILTER, &v)) {
        /* Its own layer ends where the visible part of it does, so that this much is enough. */
        LnvUiFxBox_ in = {0.0f, 0.0f, -1.0f, -1.0f};
        LnvMat3 identity = lnv_mat3_identity();
        lnv_uifx_subtree_box_(ui, n, &identity, true, &in);
        grow = lnv_uifx_filter_reach_(&v);
        lnv_uifx_box_add_(box, xf, in.x0 - grow, in.y0 - grow, in.x1 + grow, in.y1 + grow);
        return;
    }
    lnv_uifx_box_add_(box, xf, 0.0f, 0.0f, w, h);
    if (lnv_ui_kind_(ui, n) == LNV_WIDGET_TEXT) {   /* EffectText: outlines go beyond the box, and letters come up from below it */
        if (lnv_uifx_list_(ui, n, LNV_PROP_TEXT_OUTLINE_WIDTH, &v) && v.u.f > 0.0f) grow = v.u.f;
        if (lnv_uifx_list_(ui, n, LNV_PROP_TEXT_REVEAL, &v) && v.u.f < 1.0f && lnv_uifx_list_(ui, n, LNV_PROP_TEXT_REVEAL_MODE, &v) &&
            v.u.bits == LNV_PROP_TEXT_REVEAL_MODE_RISE) {
            grow += 0.5f * n->inherit_cache.font_size + 2.0f;
        }
        grow = lnv_uifx_limit_(grow);
        if (grow > 0.0f) lnv_uifx_box_add_(box, xf, -grow, -grow, w + grow, h + grow);
        grow = 0.0f;
    }
    if ((n->layout_cache.flags & LNV_UI_HOT_FLAG_SHADOW) != 0u && lnv_uifx_list_(ui, n, LNV_PROP_BOX_SHADOW, &v)) {
        for (i = 0u; i < v.u.shadows.count; ++i) {
            const LnvUiShadow *s = &v.u.shadows.items[i];
            grow = s->spread + 1.5f * s->blur;      /* 3 sigma */
            if ((s->flags & LNV_UI_SHADOW_INSET) != 0u || s->color.a == 0u) continue;
            if (w + 2.0f * grow <= 0.0f || h + 2.0f * grow <= 0.0f) continue;
            lnv_uifx_box_add_(box, xf, s->offset.x - grow, s->offset.y - grow, s->offset.x + w + grow, s->offset.y + h + grow);
        }
    }
    if ((n->child_count == 0u && (n->layout.motion_flags & LNV_UI_MOT_HAS_EXITS) == 0u) || (n->layout_cache.flags & LNV_UI_HOT_FLAG_CLIP) != 0u) return;
    cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
    hooks = cls != NULL ? cls->hooks : NULL;
    if (hooks != NULL && hooks->clips_children) return;
    /* What is left of a widget that is leaving may have no state any more; it is drawn without this as well. */
    if ((n->layout.motion_flags & (LNV_UI_MOT_EXITING | LNV_UI_MOT_EXIT_KEEP_STATE)) != LNV_UI_MOT_EXITING && hooks != NULL &&
        hooks->child_area != NULL && hooks->child_area(ui, n, &area)) {
        return;
    }
    if (cls != NULL && cls->project != NULL && cls->project->matrix(ui, n, &project)) {
        if (!lnv_uifx_children_box_(ui, n, &area)) return;
        for (i = 0u; i < 4u; ++i) {
            const float x = area.x + ((i & 1u) != 0u ? area.w : 0.0f), y = area.y + ((i & 2u) != 0u ? area.h : 0.0f);
            const float away = fmaxf(project.m[2] * x + project.m[5] * y + project.m[8], 0.01f);
            const float px = (project.m[0] * x + project.m[3] * y + project.m[6]) / away, py = (project.m[1] * x + project.m[4] * y + project.m[7]) / away;
            lnv_uifx_box_add_(box, xf, px, py, px, py);
        }
        return;
    }
    lnv_uifx_children_add_(ui, n, xf, box);
}

/* A child of a node with the coordinates `xf`, as it is drawn: in `at`, with `around` around that. */
static void lnv_uifx_child_add_(const LnvUi *ui, const LnvUiNode_ *cn, const LnvMat3 *xf, const LnvMat3 *around, LnvRect at, LnvUiFxBox_ *box)
{
    LnvMat3 m;
    (void)lnv_uidraw_node_xform_at_(ui, cn, at, &m);
    m = lnv_mat3_mul(*xf, lnv_mat3_mul(*around, m));
    lnv_uifx_subtree_box_(ui, cn, &m, false, box);
    lnv_uifx_box_add_(box, &m, 0.0f, 0.0f, at.w, at.h);   /* on its way it may have another size */
}

/* What is visible of the children, and those that are leaving. */
static void lnv_uifx_children_add_(const LnvUi *ui, const LnvUiNode_ *n, const LnvMat3 *xf, LnvUiFxBox_ *box)
{
    LnvUiMotionHead_ *mo = ui->motion;
    LnvMat3 around = lnv_mat3_identity();
    LnvNode ch;
    for (ch = n->first_child; ch.id != 0u;) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        LnvRect at;
        if (cn == NULL) break;
        ch = cn->next_sibling;
        if (!cn->layout.has_arranged || cn->layout_cache.visibility != 0u ||
            (cn->flags & (LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT | LNV_UI_NODE_FLAG_VIEWPORT_ROOT)) != 0u) {
            continue;
        }
        at = cn->layout.bounds;
        around = lnv_mat3_identity();
        if (mo != NULL && (cn->layout.motion_flags & LNV_UI_MOT_ACTIVE) != 0u) mo->hooks->pose(ui, cn, &at, &around);
        lnv_uifx_child_add_(ui, cn, xf, &around, at, box);
    }
    if (mo != NULL && !mo->draw_exiting && (n->layout.motion_flags & LNV_UI_MOT_HAS_EXITS) != 0u) {
        const LnvUiNode_ *gone;
        size_t cursor = 0u;
        LnvRect at;
        while ((gone = mo->hooks->next_exit(ui->self_mut, n, &cursor, &at, &around)) != NULL) lnv_uifx_child_add_(ui, gone, xf, &around, at, box);
    }
}

bool lnv_uifx_children_box_(const LnvUi *ui, const LnvUiNode_ *n, LnvRect *out)
{
    LnvUiFxBox_ box = {0.0f, 0.0f, -1.0f, -1.0f};
    const LnvMat3 identity = lnv_mat3_identity();
    lnv_uifx_children_add_(ui, n, &identity, &box);
    *out = lnv_rect(box.x0 - LNV_UIFX_OVERDRAW, box.y0 - LNV_UIFX_OVERDRAW, box.x1 - box.x0 + 2.0f * LNV_UIFX_OVERDRAW,
                    box.y1 - box.y0 + 2.0f * LNV_UIFX_OVERDRAW);
    return box.x1 > box.x0 && box.y1 > box.y0;
}

bool lnv_uifx_push_filter_(LnvUi *ui, LnvCanvas *canvas, const LnvUiNode_ *n, float opacity)
{
    LnvCanvasLayer layer = lnv_canvas_layer_default();
    LnvUiFxBox_ box = {0.0f, 0.0f, -1.0f, -1.0f};
    LnvMat3 identity = lnv_mat3_identity();
    LnvValue v;
    if (!lnv_r2d_has_filters_()) {
        lnv_uifx_log_once_(ui, LNV_UIFX_LOGGED_FILTER, LNV_LOG_INFO,
                           "`filter` has no effect: built with LNV_RENDER2D_FILTERS=OFF");
        return false;
    }
    if (lnv_r2d_canvas_layer_depth_(canvas) >= LNV_UIFX_MAX_FILTER_DEPTH) {
        lnv_uifx_log_once_(ui, LNV_UIFX_LOGGED_DEPTH, LNV_LOG_WARN,
                           "`filter` is ignored on nodes inside of more than 6 layers; their content is drawn without it");
        return false;
    }
    if (!lnv_uifx_list_(ui, n, LNV_PROP_FILTER, &v) || !lnv_uifx_textures_there_(ui, &v)) return false;
    lnv_uifx_subtree_box_(ui, n, &identity, true, &box);
    layer.bounds = lnv_rect(box.x0 - LNV_UIFX_OVERDRAW, box.y0 - LNV_UIFX_OVERDRAW,
                            box.x1 - box.x0 + 2.0f * LNV_UIFX_OVERDRAW, box.y1 - box.y0 + 2.0f * LNV_UIFX_OVERDRAW);
    layer.opacity = opacity < 1.0f ? opacity : 1.0f;
    layer.filters = v.u.filters.items;
    layer.filter_count = v.u.filters.count;
    lnv_r2d_canvas_filter_box_(canvas, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
    lnv_canvas_push_layer(canvas, &layer);
    return true;
}

static void lnv_uifx_shadow_list_(LnvCanvas *canvas, const LnvValue *v, LnvRect box, LnvCornerRadii radii, bool inset)
{
    uint32_t i;
    for (i = v->u.shadows.count; i-- > 0u;) {      /* the first one lies on top */
        const LnvUiShadow *s = &v->u.shadows.items[i];
        LnvBoxShadow sh;
        if (((s->flags & LNV_UI_SHADOW_INSET) != 0u) != inset || s->color.a == 0u) continue;
        sh.offset = s->offset;
        sh.blur = s->blur;
        sh.spread = s->spread;
        sh.color = s->color;
        if (inset) lnv_canvas_draw_inset_shadow(canvas, box, radii, &sh);
        else lnv_canvas_draw_box_shadow(canvas, box, radii, &sh);
    }
}

void lnv_uifx_draw_shadows_(LnvUi *ui, LnvCanvas *canvas, const LnvUiNode_ *n, LnvRect box, LnvCornerRadii radii, bool inset)
{
    LnvValue v;
    if (lnv_uifx_list_(ui, n, LNV_PROP_BOX_SHADOW, &v)) lnv_uifx_shadow_list_(canvas, &v, box, radii, inset);
}

void lnv_uifx_opaque_ground_(LnvUi *ui, LnvCanvas *canvas, const LnvUiNode_ *n, LnvRect box, LnvCornerRadii radii)
{
    const LnvTheme *th = lnv_uistyle_effective_theme_ext_(ui, n);
    LnvColor8 fg = n->inherit_cache.foreground;
    bool dark_text = (uint32_t)fg.r * 2u + (uint32_t)fg.g * 5u + fg.b < 1024u;
    LnvColor8 ground = dark_text ? lnv_color8(255u, 255u, 255u, 255u) : lnv_color8(0u, 0u, 0u, 255u);
    LnvPaint paint;
    LnvValue tv;
    if (th != NULL && lnv_theme_token(th, "color.surface", &tv) == LNV_OK) ground = lnv_uival_color8_(&tv, ground);
    ground.a = 255u;
    paint = lnv_paint_solid(ground);
    lnv_canvas_fill_rounded_rect(canvas, box, radii, &paint);
}

static void lnv_uifx_glass_(LnvUi *ui, LnvCanvas *canvas, const LnvUiNode_ *n, const LnvValue *v, LnvRect box,
                            LnvCornerRadii radii)
{
    if (!ui->reduced_transparency && lnv_r2d_has_filters_() && lnv_uifx_textures_there_(ui, v)) {
        LnvCanvasBackdrop b = lnv_canvas_backdrop_default();
        b.rect = box;
        b.radii = radii;
        b.filters = v->u.filters.items;
        b.filter_count = v->u.filters.count;
        lnv_canvas_draw_backdrop(canvas, &b);
    } else {
        /* The background that follows is made for glass: give it an opaque ground, or text runs into what is behind. */
        lnv_uifx_opaque_ground_(ui, canvas, n, box, radii);
        if (!lnv_r2d_has_filters_()) {
            lnv_uifx_log_once_(ui, LNV_UIFX_LOGGED_BACKDROP, LNV_LOG_INFO,
                               "`backdropFilter` is drawn as an opaque ground: built with LNV_RENDER2D_FILTERS=OFF");
        }
    }
}

void lnv_uifx_draw_backdrop_(LnvUi *ui, LnvCanvas *canvas, const LnvUiNode_ *n, LnvRect box, LnvCornerRadii radii)
{
    LnvValue v;
    if (box.w <= 0.0f || box.h <= 0.0f || !lnv_uifx_list_(ui, n, LNV_PROP_BACKDROP_FILTER, &v)) return;
    lnv_uifx_glass_(ui, canvas, n, &v, box, radii);
}

void lnv_uifx_draw_card_ground_(LnvUi *ui, LnvCanvas *canvas, const LnvUiNode_ *n, const char *shadow, const char *material,
                                LnvRect box, LnvCornerRadii radii)
{
    const LnvTheme *th = lnv_uistyle_effective_theme_ext_(ui, n);
    LnvValue v;
    if (th == NULL || box.w <= 0.0f || box.h <= 0.0f) return;
    if (shadow != NULL && lnv_theme_token(th, shadow, &v) == LNV_OK && v.type == LNV_VALUE_SHADOWS) {
        lnv_uifx_shadow_list_(canvas, &v, box, radii, false);
    }
    if (material != NULL && lnv_theme_token(th, material, &v) == LNV_OK && v.type == LNV_VALUE_FILTERS && v.u.filters.count > 0u) {
        lnv_uifx_glass_(ui, canvas, n, &v, box, radii);
    }
}

/* ==== Less transparency ======================================================================= */

LnvResult lnv_ui_set_reduced_transparency(LnvUi *ui, bool reduced)
{
    LnvResult r;
    uint32_t i;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_ui_set_reduced_transparency");
    if (r != LNV_OK || ui->reduced_transparency == reduced) return r;
    ui->reduced_transparency = reduced;
    lnv_ui_mark_node_dirty_handle_(ui, ui->root, LNV_UI_DIRTY_RENDER);
    for (i = 0u; i < LNV_UI_MAX_VIEWPORTS; ++i) {
        if (ui->viewports[i].active) lnv_ui_mark_node_dirty_handle_(ui, ui->viewports[i].root, LNV_UI_DIRTY_RENDER);
    }
    return LNV_OK;
}

bool lnv_ui_reduced_transparency(const LnvUi *ui)
{
    if (ui == NULL || lnv_ui_enter_(ui, "lnv_ui_reduced_transparency") != LNV_OK) return false;
    return ui->reduced_transparency;
}

/* ==== A window with a ground of its own ======================================================= */

LnvResult lnv_ui_set_window_ground(LnvUi *ui, bool has_ground)
{
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_ui_set_window_ground");
    if (r != LNV_OK || ui->window_ground == has_ground) return r;
    ui->window_ground = has_ground;
    lnv_ui_mark_node_dirty_handle_(ui, ui->root, LNV_UI_DIRTY_RENDER);
    return LNV_OK;
}

bool lnv_ui_window_ground(const LnvUi *ui)
{
    if (ui == NULL || lnv_ui_enter_(ui, "lnv_ui_window_ground") != LNV_OK) return false;
    return ui->window_ground;
}
