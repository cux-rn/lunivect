/*
 * Lunivect Layout Binary - .lnvlb v1 field-by-field LE encoder & untrusted decoder/validator
 * (T3-LAY-02, RFC-0015 §4, specs/lnvlb-format.md).
 * SPDX-License-Identifier: MIT
 */
#include "lnvl_binary.h"
#include "../sema/lnvl_sema_internal.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* ==== Castagnoli CRC32C (delegated to Core lnv_crc32c, RFC-0020 §1) ========================= */

uint32_t lnvl_crc32c(const void *data, size_t len)
{
    return lnv_crc32c(data, len);
}

static uint32_t crc32c_file_with_zeroed_slot_(const uint8_t *buf, size_t len)
{
    static const uint8_t zeros[4] = {0u, 0u, 0u, 0u};
    uint32_t crc;
    if (len <= 24u) {
        return lnv_crc32c(buf, len);
    }
    crc = lnv_crc32c_update(0u, buf, 24u);
    if (len <= 28u) {
        return lnv_crc32c_update(crc, zeros, len - 24u);
    }
    crc = lnv_crc32c_update(crc, zeros, 4u);
    return lnv_crc32c_update(crc, buf + 28u, len - 28u);
}

/* ==== Byte Writer (Field-by-field LE, never memcpy'ing C structs) ============================ */

typedef struct BinBuf_ {
    const LnvAllocator *alloc;
    uint8_t            *data;
    size_t              len;
    size_t              cap;
    bool                oom;
    bool                too_large;
} BinBuf_;

static void bb_reserve_(BinBuf_ *B, size_t extra)
{
    if (B->oom || B->too_large) return;
    if (extra > LNVLB_MAX_FILE_BYTES || B->len > LNVLB_MAX_FILE_BYTES - extra) {
        B->too_large = true;
        return;
    }
    if (B->len + extra <= B->cap) return;
    {
        size_t need = B->len + extra;
        size_t nc = B->cap == 0u ? 256u : B->cap;
        uint8_t *nb;
        while (nc < need) {
            if (nc >= LNVLB_MAX_FILE_BYTES) { nc = LNVLB_MAX_FILE_BYTES; break; }
            nc = (nc > LNVLB_MAX_FILE_BYTES / 2u) ? LNVLB_MAX_FILE_BYTES : (nc * 2u);
        }
        nb = (uint8_t *)lnv_realloc(B->alloc, B->data, B->cap, nc, 1u);
        if (nb == NULL) { B->oom = true; return; }
        B->data = nb;
        B->cap = nc;
    }
}

static void bb_u8_(BinBuf_ *B, uint8_t v)
{
    bb_reserve_(B, 1u);
    if (!B->oom && !B->too_large) B->data[B->len++] = v;
}

static void bb_u16_(BinBuf_ *B, uint16_t v)
{
    bb_reserve_(B, 2u);
    if (!B->oom && !B->too_large) {
        B->data[B->len++] = (uint8_t)(v & 0xFFu);
        B->data[B->len++] = (uint8_t)((v >> 8) & 0xFFu);
    }
}

static void bb_u32_(BinBuf_ *B, uint32_t v)
{
    bb_reserve_(B, 4u);
    if (!B->oom && !B->too_large) {
        B->data[B->len++] = (uint8_t)(v & 0xFFu);
        B->data[B->len++] = (uint8_t)((v >> 8) & 0xFFu);
        B->data[B->len++] = (uint8_t)((v >> 16) & 0xFFu);
        B->data[B->len++] = (uint8_t)((v >> 24) & 0xFFu);
    }
}

static void bb_i32_(BinBuf_ *B, int32_t v) { bb_u32_(B, (uint32_t)v); }

static void bb_u64_(BinBuf_ *B, uint64_t v)
{
    bb_u32_(B, (uint32_t)(v & 0xFFFFFFFFULL));
    bb_u32_(B, (uint32_t)(v >> 32));
}

static void bb_i64_(BinBuf_ *B, int64_t v) { bb_u64_(B, (uint64_t)v); }

static void bb_f32_(BinBuf_ *B, float v)
{
    uint32_t bits = 0u;
    memcpy(&bits, &v, 4u);
    bb_u32_(B, bits);
}

static void bb_f64_(BinBuf_ *B, double v)
{
    uint64_t bits = 0u;
    memcpy(&bits, &v, 8u);
    bb_u64_(B, bits);
}

static void bb_bytes_(BinBuf_ *B, const void *p, size_t n)
{
    if (n == 0u) return;
    bb_reserve_(B, n);
    if (!B->oom && !B->too_large) {
        memcpy(B->data + B->len, p, n);
        B->len += n;
    }
}

static void bb_pad4_(BinBuf_ *B)
{
    while (!B->oom && !B->too_large && (B->len & 3u) != 0u) bb_u8_(B, 0u);
}

static void put_u32le_(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void bb_free_(BinBuf_ *B)
{
    if (B->data != NULL) lnv_free(B->alloc, B->data, B->cap, 1u);
    memset(B, 0, sizeof(*B));
}

/* ==== Byte Reader (Field-by-field LE with strict bounds checking) ============================ */

typedef struct BinRd_ {
    const uint8_t *data;
    size_t         len;
    size_t         pos;
} BinRd_;

static bool br_u8_(BinRd_ *R, uint8_t *out)
{
    if (R->pos + 1u > R->len) return false;
    *out = R->data[R->pos++];
    return true;
}

static bool br_u16_(BinRd_ *R, uint16_t *out)
{
    if (R->pos + 2u > R->len) return false;
    *out = (uint16_t)((uint16_t)R->data[R->pos] | ((uint16_t)R->data[R->pos + 1u] << 8));
    R->pos += 2u;
    return true;
}

static bool br_u32_(BinRd_ *R, uint32_t *out)
{
    if (R->pos + 4u > R->len) return false;
    *out = (uint32_t)R->data[R->pos]
         | ((uint32_t)R->data[R->pos + 1u] << 8)
         | ((uint32_t)R->data[R->pos + 2u] << 16)
         | ((uint32_t)R->data[R->pos + 3u] << 24);
    R->pos += 4u;
    return true;
}

static bool br_i32_(BinRd_ *R, int32_t *out)
{
    uint32_t u = 0u;
    if (!br_u32_(R, &u)) return false;
    *out = (int32_t)u;
    return true;
}

static bool br_u64_(BinRd_ *R, uint64_t *out)
{
    uint32_t lo = 0u, hi = 0u;
    if (!br_u32_(R, &lo) || !br_u32_(R, &hi)) return false;
    *out = (uint64_t)lo | ((uint64_t)hi << 32);
    return true;
}

static bool br_i64_(BinRd_ *R, int64_t *out)
{
    uint64_t u = 0u;
    if (!br_u64_(R, &u)) return false;
    *out = (int64_t)u;
    return true;
}

static bool br_f32_(BinRd_ *R, float *out)
{
    uint32_t u = 0u;
    if (!br_u32_(R, &u)) return false;
    memcpy(out, &u, 4u);
    return true;
}

static bool br_f64_(BinRd_ *R, double *out)
{
    uint64_t u = 0u;
    if (!br_u64_(R, &u)) return false;
    memcpy(out, &u, 8u);
    return true;
}

/* ==== Section Encoders ======================================================================= */

static void enc_strt_(const LnvlSemaDoc *doc, BinBuf_ *B)
{
    uint32_t i;
    bb_u32_(B, doc->string_count);
    for (i = 0u; i < doc->string_count; i++) {
        bb_u32_(B, doc->string_lens[i]);
        bb_bytes_(B, doc->strings[i], doc->string_lens[i]);
        bb_u8_(B, 0u);
    }
}

static void enc_symt_(const LnvlSemaDoc *doc, BinBuf_ *B)
{
    uint32_t i;
    bb_u32_(B, doc->sym_count);
    for (i = 0u; i < doc->sym_count; i++) {
        const LnvlSemaSym *sy = &doc->syms[i];
        bb_u8_(B, sy->kind);
        bb_u8_(B, sy->vtype);
        bb_u8_(B, sy->is_attached);
        bb_u8_(B, 0u);
        bb_u32_(B, sy->name_str);
    }
}

/* A filter starts with its type; then the keys in the order of lnvl_effect_keys. */
static void enc_effect_(const LnvlSemaEffect *e, BinBuf_ *B)
{
    uint32_t n = 0u, i, k;
    const LnvlEffectKey *keys = lnvl_effect_keys(e->type, &n);
    if (e->type != LNVL_EFFECT_SHADOW) bb_u8_(B, e->type);
    for (i = 0u; i < n; i++) {
        switch (keys[i].kind) {
        case LNVL_EKEY_COLOR: bb_bytes_(B, e->rgba, 4u); break;
        case LNVL_EKEY_BOOL: bb_u8_(B, e->on); break;
        case LNVL_EKEY_SEED: bb_u32_(B, e->seed); break;
        case LNVL_EKEY_MATRIX:
            for (k = 0u; k < 20u; k++) bb_f32_(B, e->num[k]);
            break;
        default: bb_f32_(B, e->num[i]); break;
        }
    }
}

static bool dec_effect_(BinRd_ *R, bool is_filter, LnvlSemaEffect *e)
{
    uint32_t n = 0u, i, k;
    const LnvlEffectKey *keys;
    memset(e, 0, sizeof(*e));
    if (is_filter && (!br_u8_(R, &e->type) || e->type == LNVL_EFFECT_SHADOW || e->type >= LNVL_EFFECT_TYPE_COUNT)) return false;
    keys = lnvl_effect_keys(e->type, &n);
    for (i = 0u; i < n; i++) {
        switch (keys[i].kind) {
        case LNVL_EKEY_COLOR:
            for (k = 0u; k < 4u; k++) {
                if (!br_u8_(R, &e->rgba[k])) return false;
            }
            break;
        case LNVL_EKEY_BOOL:
            if (!br_u8_(R, &e->on) || e->on > 1u) return false;
            break;
        case LNVL_EKEY_SEED:
            if (!br_u32_(R, &e->seed)) return false;
            break;
        case LNVL_EKEY_MATRIX:
            for (k = 0u; k < 20u; k++) {
                if (!br_f32_(R, &e->num[k])) return false;
            }
            break;
        default:
            if (!br_f32_(R, &e->num[i])) return false;
            break;
        }
    }
    return sema_effect_in_range_(e, &k);
}

/* The bit of brush_type for a brush with a color beyond sRGB. */
#define BRUSH_WIDE_ 0x80u

static bool uses_wide_colors_(const LnvlSemaDoc *doc)
{
    uint32_t i;
    for (i = 0u; i < doc->val_count; i++) {
        const LnvlSemaVal *v = &doc->vals[i];
        if (v->kind == LNVL_VALP_COLOR_WIDE || (v->kind == LNVL_VALP_BRUSH && v->u.brush.wide)) return true;
    }
    return false;
}

/* Linear sRGB with straight alpha. */
static bool dec_linear_(BinRd_ *R, float lin[4])
{
    uint32_t i;
    for (i = 0u; i < 4u; i++) {
        if (!br_f32_(R, &lin[i]) || !isfinite(lin[i])) return false;
    }
    return lin[3] >= 0.0f && lin[3] <= 1.0f;
}

static void enc_valp_(const LnvlSemaDoc *doc, BinBuf_ *B)
{
    uint32_t i, j;
    bb_u32_(B, doc->val_count);
    for (i = 0u; i < doc->val_count; i++) {
        const LnvlSemaVal *v = &doc->vals[i];
        bb_u8_(B, v->kind);
        switch (v->kind) {
        case LNVL_VALP_NONE: break;
        case LNVL_VALP_BOOL: bb_u8_(B, v->u.b ? 1u : 0u); break;
        case LNVL_VALP_INT32: bb_i32_(B, v->u.i32); break;
        case LNVL_VALP_FLOAT: bb_f32_(B, v->u.f32); break;
        case LNVL_VALP_LENGTH:
            bb_f32_(B, v->u.length.value);
            bb_u8_(B, v->u.length.unit);
            break;
        case LNVL_VALP_COLOR:
            bb_bytes_(B, v->u.rgba, 4u);
            break;
        case LNVL_VALP_COLOR_WIDE:
            bb_bytes_(B, v->u.wide.rgba, 4u);
            for (j = 0u; j < 4u; j++) bb_f32_(B, v->u.wide.lin[j]);
            break;
        case LNVL_VALP_STRING:
        case LNVL_VALP_ENUM:
        case LNVL_VALP_IMAGE:
        case LNVL_VALP_COMMAND:
        case LNVL_VALP_THEME_TOKEN:
            bb_u32_(B, v->u.str_idx);
            break;
        case LNVL_VALP_FLAGS:
            bb_u32_(B, v->u.list.count);
            for (j = 0u; j < v->u.list.count; j++) {
                bb_u32_(B, doc->u32_pool[v->u.list.start + j]);
            }
            break;
        case LNVL_VALP_THICKNESS:
        case LNVL_VALP_CORNER_RADII:
            for (j = 0u; j < 4u; j++) bb_f32_(B, v->u.quad[j]);
            break;
        case LNVL_VALP_SIZE:
        case LNVL_VALP_POINT:
            bb_f32_(B, v->u.vec2[0]);
            bb_f32_(B, v->u.vec2[1]);
            break;
        case LNVL_VALP_TRANSFORM:
            for (j = 0u; j < 6u; j++) bb_f32_(B, v->u.mat6[j]);
            break;
        case LNVL_VALP_BRUSH:
            bb_u8_(B, (uint8_t)(v->u.brush.brush_type | (v->u.brush.wide ? BRUSH_WIDE_ : 0u)));
            bb_u8_(B, v->u.brush.spread);
            bb_bytes_(B, v->u.brush.rgba, 4u);
            bb_f32_(B, v->u.brush.p0[0]); bb_f32_(B, v->u.brush.p0[1]);
            bb_f32_(B, v->u.brush.p1[0]); bb_f32_(B, v->u.brush.p1[1]);
            bb_u32_(B, v->u.brush.stop_count);
            for (j = 0u; j < v->u.brush.stop_count; j++) {
                const LnvlSemaWideStop *ws = v->u.brush.wide ? &doc->wide_stops[v->u.brush.stop_start + j] : NULL;
                const LnvlSemaGradStop *st = ws != NULL ? &ws->stop : &doc->grad_stops[v->u.brush.stop_start + j];
                bb_f32_(B, st->offset);
                bb_bytes_(B, st->rgba, 4u);
                if (ws != NULL) {
                    uint32_t k;
                    for (k = 0u; k < 4u; k++) bb_f32_(B, ws->lin[k]);
                }
            }
            break;
        case LNVL_VALP_DURATION:
            bb_i64_(B, v->u.duration_ns);
            break;
        case LNVL_VALP_EASING:
            bb_u8_(B, v->u.easing.ease_kind);
            bb_u8_(B, v->u.easing.step_jump);
            bb_u32_(B, v->u.easing.step_count);
            for (j = 0u; j < 4u; j++) bb_f32_(B, v->u.easing.bezier[j]);
            break;
        case LNVL_VALP_NODE:
            bb_u32_(B, v->u.node_idx);
            break;
        case LNVL_VALP_TRACKS:
            bb_u32_(B, v->u.list.count);
            for (j = 0u; j < v->u.list.count; j++) {
                const LnvlSemaTrack *tr = &doc->tracks[v->u.list.start + j];
                bb_f32_(B, tr->size_val);
                bb_u8_(B, tr->size_unit);
                bb_f32_(B, tr->min_size);
                bb_f32_(B, tr->max_size);
                bb_u32_(B, tr->group_str);
            }
            break;
        case LNVL_VALP_SHADOWS:
        case LNVL_VALP_FILTERS:
            bb_u32_(B, v->u.list.count);
            for (j = 0u; j < v->u.list.count; j++) enc_effect_(&doc->effects[v->u.list.start + j], B);
            break;
        case LNVL_VALP_TR:
            bb_u32_(B, v->u.tr.key_str);
            bb_u32_(B, v->u.tr.arg_count);
            for (j = 0u; j < v->u.tr.arg_count; j++) {
                const LnvlSemaTrArg *ta = &doc->tr_args[v->u.tr.arg_start + j];
                bb_u8_(B, ta->is_bind);
                bb_u32_(B, ta->index);
            }
            break;
        case LNVL_VALP_PARAM:
            bb_u16_(B, v->u.param_slot);
            break;
        default: break;
        }
    }
}

static void enc_bcod_(const LnvlSemaDoc *doc, BinBuf_ *B)
{
    uint32_t i, j;
    bb_u32_(B, doc->bcod_count);
    for (i = 0u; i < doc->bcod_count; i++) {
        const LnvlSemaBcod *b = &doc->bcods[i];
        bb_u8_(B, b->mode);
        bb_u8_(B, b->has_fallback);
        bb_u8_(B, b->is_pure_path);
        bb_u8_(B, b->flags);
        bb_u32_(B, b->fallback_val_idx);
        bb_u32_(B, b->i64_count);
        for (j = 0u; j < b->i64_count; j++) bb_i64_(B, doc->bcod_i64s[b->i64_start + j]);
        bb_u32_(B, b->f64_count);
        for (j = 0u; j < b->f64_count; j++) bb_f64_(B, doc->bcod_f64s[b->f64_start + j]);
        bb_u32_(B, b->str_count);
        for (j = 0u; j < b->str_count; j++) bb_u32_(B, doc->u32_pool[b->str_start + j]);
        bb_u32_(B, b->dep_count);
        for (j = 0u; j < b->dep_count; j++) bb_u32_(B, doc->u32_pool[b->dep_start + j]);
        bb_u32_(B, b->code_len);
        bb_bytes_(B, doc->bcod_bytes + b->code_start, b->code_len);
    }
}

static void enc_node_(const LnvlSemaDoc *doc, BinBuf_ *B)
{
    uint32_t i, j;
    bb_u32_(B, doc->root_node_idx);
    bb_u32_(B, doc->node_count);
    for (i = 0u; i < doc->node_count; i++) {
        const LnvlSemaNode *n = &doc->nodes[i];
        bb_u8_(B, n->kind);
        bb_u8_(B, n->has_when);
        bb_u8_(B, n->when_is_bind);
        bb_u8_(B, 0u);
        bb_u32_(B, n->parent_idx);
        bb_u32_(B, n->first_child_idx);
        bb_u32_(B, n->next_sibling_idx);
        bb_u32_(B, n->child_count);
        bb_u32_(B, n->sym_widget);
        bb_u32_(B, n->id_str);
        bb_u32_(B, n->slot_name_str);
        bb_u32_(B, n->data_context_str);
        bb_u32_(B, n->when_val_or_bcod);
        bb_u32_(B, n->repeat_items_bcod);
        bb_u32_(B, n->repeat_key_str);
        bb_u32_(B, n->inline_style_idx);
        bb_u32_(B, n->class_count);
        for (j = 0u; j < n->class_count; j++) bb_u32_(B, doc->u32_pool[n->class_start + j]);
        bb_u32_(B, n->prop_count);
        for (j = 0u; j < n->prop_count; j++) {
            const LnvlSemaPropAssign *pa = &doc->prop_assigns[n->prop_start + j];
            bb_u32_(B, pa->sym_prop);
            bb_u8_(B, pa->is_bind);
            bb_u32_(B, pa->val_or_bcod);
        }
        bb_u32_(B, n->event_count);
        for (j = 0u; j < n->event_count; j++) {
            const LnvlSemaEventAssign *ea = &doc->event_assigns[n->event_start + j];
            bb_u32_(B, ea->sym_event);
            bb_u8_(B, ea->is_cmd);
            bb_u32_(B, ea->target_str);
        }
    }
}

static void enc_comp_(const LnvlSemaDoc *doc, BinBuf_ *B)
{
    uint32_t i, j;
    bb_u32_(B, doc->comp_count);
    for (i = 0u; i < doc->comp_count; i++) {
        const LnvlSemaComp *c = &doc->comps[i];
        bb_u32_(B, c->name_str);
        bb_u32_(B, c->template_root_node);
        bb_u32_(B, c->param_count);
        for (j = 0u; j < c->param_count; j++) {
            const LnvlSemaCompParam *cp = &doc->comp_params[c->param_start + j];
            bb_u32_(B, cp->name_str);
            bb_u8_(B, cp->vtype);
            bb_u8_(B, cp->has_default);
            bb_u32_(B, cp->default_val_idx);
        }
    }
}

static void enc_styl_(const LnvlSemaDoc *doc, BinBuf_ *B)
{
    uint32_t i, j, k;
    bb_u32_(B, doc->style_count);
    for (i = 0u; i < doc->style_count; i++) {
        const LnvlSemaStyleBlock *sb = &doc->styles[i];
        bb_u8_(B, sb->is_theme);
        bb_u32_(B, sb->name_str);
        bb_u32_(B, sb->base_str);
        bb_u32_(B, sb->token_count);
        for (j = 0u; j < sb->token_count; j++) {
            const LnvlSemaThemeToken *tk = &doc->theme_tokens[sb->token_start + j];
            bb_u32_(B, tk->name_str);
            bb_u8_(B, tk->vtype);
            bb_u32_(B, tk->val_idx);
        }
        bb_u32_(B, sb->rule_count);
        for (j = 0u; j < sb->rule_count; j++) {
            const LnvlSemaStyleRule *r = &doc->style_rules[sb->rule_start + j];
            bb_u32_(B, r->widget_str);
            bb_u32_(B, r->class_str);
            bb_u32_(B, r->state_mask);
            bb_u32_(B, r->setter_count);
            for (k = 0u; k < r->setter_count; k++) {
                const LnvlSemaStyleSetter *ss = &doc->style_setters[r->setter_start + k];
                bb_u32_(B, ss->sym_prop);
                bb_u32_(B, ss->val_idx);
            }
            bb_u32_(B, r->trans_count);
            for (k = 0u; k < r->trans_count; k++) {
                const LnvlSemaTransition *tr = &doc->style_transitions[r->trans_start + k];
                bb_u32_(B, tr->sym_prop);
                bb_i64_(B, tr->duration_ns);
                bb_u8_(B, tr->ease_kind);
                bb_u8_(B, tr->step_jump);
                bb_u32_(B, tr->step_count);
                bb_f32_(B, tr->bezier[0]); bb_f32_(B, tr->bezier[1]);
                bb_f32_(B, tr->bezier[2]); bb_f32_(B, tr->bezier[3]);
            }
        }
    }
}

/* ==== MACH: state machines (RFC-0058 section 7.4) ============================================ */

static void enc_ease_(BinBuf_ *B, uint8_t kind, uint8_t jump, uint32_t steps, const float bezier[4])
{
    uint32_t i;
    bb_u8_(B, kind);
    bb_u8_(B, jump);
    bb_u32_(B, steps);
    for (i = 0u; i < 4u; i++) bb_f32_(B, bezier[i]);
}

static void enc_timing_(BinBuf_ *B, const LnvlSemaMachTiming *t)
{
    bb_u8_(B, t->use_spring);
    bb_i64_(B, t->delay_ns);
    bb_i64_(B, t->duration_ns);
    enc_ease_(B, t->ease_kind, t->step_jump, t->step_count, t->bezier);
    bb_f32_(B, t->ratio);
    bb_f32_(B, t->stiffness);
}

static void enc_part_timings_(const LnvlSemaDoc *doc, BinBuf_ *B, uint32_t start, uint32_t count)
{
    uint32_t i;
    bb_u32_(B, count);
    for (i = 0u; i < count; i++) {
        const LnvlSemaMachPartTiming *p = &doc->mach_part_timings[start + i];
        bb_u32_(B, p->target_str);
        bb_u32_(B, p->sym_prop);
        enc_timing_(B, &p->timing);
    }
}

static void enc_mach_(const LnvlSemaDoc *doc, BinBuf_ *B)
{
    uint32_t i, j, k, q;
    bb_u32_(B, doc->machine_count);
    for (i = 0u; i < doc->machine_count; i++) {
        const LnvlSemaMachine *m = &doc->machines[i];
        bb_u32_(B, m->node_idx);
        bb_u32_(B, m->initial);
        enc_timing_(B, &m->timing);
        bb_u32_(B, m->input_count);
        for (j = 0u; j < m->input_count; j++) {
            const LnvlSemaMachInput *in = &doc->mach_inputs[m->input_start + j];
            bb_u8_(B, in->kind);
            bb_u8_(B, in->is_bind);
            bb_u32_(B, in->sym_prop);
            bb_u32_(B, in->val_or_bcod);
        }
        bb_u32_(B, m->state_count);
        for (j = 0u; j < m->state_count; j++) {
            const LnvlSemaMachState *s = &doc->mach_states[m->state_start + j];
            bb_u32_(B, s->name_str);
            bb_u32_(B, s->enter_str);
            bb_u32_(B, s->leave_str);
            bb_u8_(B, s->enter_is_cmd);
            bb_u8_(B, s->leave_is_cmd);
            bb_u32_(B, s->set_count);
            for (k = 0u; k < s->set_count; k++) {
                const LnvlSemaMachSet *e = &doc->mach_sets[s->set_start + k];
                bb_u32_(B, e->target_str);
                bb_u32_(B, e->sym_prop);
                bb_u32_(B, e->input);
                bb_u32_(B, e->val_idx);
            }
            bb_u32_(B, s->play_count);
            for (k = 0u; k < s->play_count; k++) {
                const LnvlSemaMachPlay *p = &doc->mach_plays[s->play_start + k];
                bb_u32_(B, p->target_str);
                bb_u32_(B, p->sym_prop);
                bb_u32_(B, p->times);
                bb_i64_(B, p->delay_ns);
                bb_i64_(B, p->duration_ns);
                enc_ease_(B, p->ease_kind, p->step_jump, p->step_count, p->bezier);
                bb_u8_(B, p->essential);
                bb_u32_(B, p->key_count);
                for (q = 0u; q < p->key_count; q++) {
                    bb_f32_(B, doc->mach_keys[p->key_start + q].at);
                    bb_u32_(B, doc->mach_keys[p->key_start + q].val_idx);
                }
            }
        }
        enc_part_timings_(doc, B, m->part_start, m->part_count);
        bb_u32_(B, m->go_count);
        for (j = 0u; j < m->go_count; j++) {
            const LnvlSemaMachGo *g = &doc->mach_gos[m->go_start + j];
            bb_u32_(B, g->from);
            bb_u32_(B, g->to);
            bb_u32_(B, g->on_input);
            bb_u32_(B, g->when_input);
            bb_u32_(B, g->states);
            bb_i64_(B, g->after_ns);
            bb_u8_(B, g->has_timing);
            if (g->has_timing != 0u) enc_timing_(B, &g->timing);
            enc_part_timings_(doc, B, g->part_start, g->part_count);
        }
    }
}

static void enc_resr_(const LnvlSemaDoc *doc, BinBuf_ *B)
{
    uint32_t i;
    bb_u32_(B, doc->res_count);
    for (i = 0u; i < doc->res_count; i++) bb_u32_(B, doc->res_uris[i]);
}

static void enc_dbug_(const LnvlSemaDoc *doc, BinBuf_ *B)
{
    uint32_t i;
    bb_u32_(B, doc->node_count);
    for (i = 0u; i < doc->node_count; i++) {
        const LnvlSemaNode *n = &doc->nodes[i];
        bb_u32_(B, n->src_file_str);
        bb_u32_(B, n->src_off);
        bb_u32_(B, n->src_len);
        bb_u32_(B, n->src_line);
        bb_u32_(B, n->src_col);
    }
}

typedef struct LnvlBinSecBuild_ {
    char     tag[4];
    uint32_t flags;
    BinBuf_  buf;
} LnvlBinSecBuild_;

LnvResult lnvl_binary_encode(const LnvlSemaDoc *doc, bool strip_debug,
                             const LnvAllocator *alloc,
                             uint8_t **out_bytes, size_t *out_len)
{
    LnvlBinSecBuild_ secs[10];
    uint32_t scnt = 0u, i;
    bool emit_debug, has_theme = false;
    BinBuf_ file;
    uint32_t cur_off;

    if (out_bytes != NULL) *out_bytes = NULL;
    if (out_len != NULL) *out_len = 0u;
    if (doc == NULL || alloc == NULL || out_bytes == NULL || out_len == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    memset(secs, 0, sizeof(secs));
    memset(&file, 0, sizeof(file));
    file.alloc = alloc;

    for (i = 0u; i < doc->style_count; i++) {
        if (doc->styles[i].is_theme) { has_theme = true; break; }
    }
    emit_debug = (!strip_debug && doc->has_debug && doc->node_count > 0u);

#define ADD_SEC_(T0, T1, T2, T3, FL, FN) do { \
    LNV_ASSERT(scnt < (uint32_t)LNV_ARRAY_COUNT(secs)); \
    secs[scnt].tag[0] = (T0); secs[scnt].tag[1] = (T1); secs[scnt].tag[2] = (T2); secs[scnt].tag[3] = (T3); \
    secs[scnt].flags = (FL); secs[scnt].buf.alloc = alloc; \
    FN(doc, &secs[scnt].buf); \
    scnt++; \
} while (0)

    ADD_SEC_('S', 'T', 'R', 'T', LNVLB_SEC_REQUIRED, enc_strt_);
    ADD_SEC_('S', 'Y', 'M', 'T', LNVLB_SEC_REQUIRED, enc_symt_);
    ADD_SEC_('V', 'A', 'L', 'P', LNVLB_SEC_REQUIRED, enc_valp_);
    if (doc->bcod_count > 0u) ADD_SEC_('B', 'C', 'O', 'D', LNVLB_SEC_REQUIRED, enc_bcod_);
    if (doc->node_count > 0u || doc->doc_kind == LNVL_DOC_UI || doc->doc_kind == LNVL_DOC_COMPONENT) {
        ADD_SEC_('N', 'O', 'D', 'E', LNVLB_SEC_REQUIRED, enc_node_);
    }
    if (doc->comp_count > 0u) ADD_SEC_('C', 'O', 'M', 'P', LNVLB_SEC_REQUIRED, enc_comp_);
    if (doc->style_count > 0u || doc->doc_kind == LNVL_DOC_STYLE_SHEET || doc->doc_kind == LNVL_DOC_THEME) {
        ADD_SEC_('S', 'T', 'Y', 'L', LNVLB_SEC_REQUIRED, enc_styl_);
    }
    if (doc->machine_count > 0u) ADD_SEC_('M', 'A', 'C', 'H', LNVLB_SEC_REQUIRED, enc_mach_);
    if (doc->res_count > 0u) ADD_SEC_('R', 'E', 'S', 'R', 0u, enc_resr_);
    if (emit_debug) ADD_SEC_('D', 'B', 'U', 'G', 0u, enc_dbug_);
#undef ADD_SEC_

    for (i = 0u; i < scnt; i++) {
        if (secs[i].buf.too_large || secs[i].buf.oom) {
            LnvResult er = secs[i].buf.too_large ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_OUT_OF_MEMORY;
            uint32_t k;
            for (k = 0u; k < scnt; k++) bb_free_(&secs[k].buf);
            return er;
        }
    }

    /* Compute total size with 4-byte aligned section offsets */
    cur_off = LNVLB_HEADER_SIZE + scnt * LNVLB_SEC_ENTRY_SIZE;
    for (i = 0u; i < scnt; i++) {
        cur_off = (cur_off + 3u) & ~3u;
        if (secs[i].buf.len > LNVLB_MAX_FILE_BYTES || (size_t)cur_off + secs[i].buf.len > LNVLB_MAX_FILE_BYTES) {
            uint32_t k;
            for (k = 0u; k < scnt; k++) bb_free_(&secs[k].buf);
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        cur_off += (uint32_t)secs[i].buf.len;
    }

    /* Emit 64-byte header (bytes [24..28) zeroed until CRC32C patch) */
    bb_bytes_(&file, "LNVL", 4u);
    bb_u16_(&file, uses_wide_colors_(doc) ? LNVLB_FORMAT_VERSION_WIDE : LNVLB_FORMAT_VERSION);
    bb_u16_(&file, LNVLB_LANG_MAJOR);
    bb_u32_(&file, (emit_debug ? LNVLB_FLAG_HAS_DEBUG : 0u) | (has_theme ? LNVLB_FLAG_HAS_THEME : 0u));
    bb_u32_(&file, cur_off);
    bb_u64_(&file, doc->metadata_hash);
    bb_u32_(&file, 0u); /* CRC32C placeholder at offset 24 */
    bb_u16_(&file, doc->doc_kind);
    bb_u16_(&file, (uint16_t)scnt);
    for (i = 0u; i < 8u; i++) bb_u32_(&file, 0u);

    /* Emit section directory */
    cur_off = LNVLB_HEADER_SIZE + scnt * LNVLB_SEC_ENTRY_SIZE;
    for (i = 0u; i < scnt; i++) {
        cur_off = (cur_off + 3u) & ~3u;
        bb_bytes_(&file, secs[i].tag, 4u);
        bb_u32_(&file, secs[i].flags);
        bb_u32_(&file, cur_off);
        bb_u32_(&file, (uint32_t)secs[i].buf.len);
        cur_off += (uint32_t)secs[i].buf.len;
    }

    /* Emit aligned section bodies */
    for (i = 0u; i < scnt; i++) {
        bb_pad4_(&file);
        bb_bytes_(&file, secs[i].buf.data, secs[i].buf.len);
        bb_free_(&secs[i].buf);
    }

    if (file.oom || file.too_large) {
        const LnvResult er = file.oom ? LNV_ERR_OUT_OF_MEMORY : LNV_ERR_LIMIT_EXCEEDED;
        bb_free_(&file);
        return er;
    }

    /* Patch CRC32C over entire file with bytes [24..28) zeroed */
    {
        uint32_t crc = crc32c_file_with_zeroed_slot_(file.data, file.len);
        put_u32le_(file.data + 24u, crc);
    }

    /* Exact-sized allocation for clean caller lnv_free(alloc, *out_bytes, *out_len, 1) */
    {
        uint8_t *exact = (uint8_t *)lnv_alloc(alloc, file.len, 1u);
        if (exact == NULL) {
            bb_free_(&file);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        memcpy(exact, file.data, file.len);
        *out_bytes = exact;
        *out_len = file.len;
        bb_free_(&file);
    }
    return LNV_OK;
}

/* ==== Untrusted Input Decoder & Validator (RFC-0015 §4.3) ==================================== */

static void set_err_(char *buf, size_t cap, const char *msg)
{
    if (buf != NULL && cap > 0u) snprintf(buf, cap, "%s", msg);
}

static bool valid_str_idx_(const LnvlSemaDoc *doc, uint32_t idx)
{
    return idx < doc->string_count;
}

static bool validate_node_dag_(const LnvlSemaDoc *doc, const LnvAllocator *alloc, bool *out_oom)
{
    /* Verify every node has valid links, acyclic parent/child/sibling pointers, depth <= 256,
     * root node parent_idx == UINT32_MAX, and sum(child_count) == node_count - root_count
     * with every non-root node visited at most once in its parent's child chain. */
    uint32_t i;
    uint32_t root_count = 0u;
    uint64_t total_children = 0u;
    uint8_t *visited_child = NULL;
    bool ok = false;

    *out_oom = false;
    if (doc->root_node_idx != UINT32_MAX) {
        if (doc->root_node_idx >= doc->node_count
            || doc->nodes[doc->root_node_idx].parent_idx != UINT32_MAX) {
            return false;
        }
    }
    if (doc->node_count > 0u) {
        visited_child = (uint8_t *)lnv_alloc(alloc, doc->node_count, 1u);
        if (visited_child == NULL) {
            *out_oom = true;
            return false;
        }
        memset(visited_child, 0, doc->node_count);
    }

    for (i = 0u; i < doc->node_count; i++) {
        const LnvlSemaNode *n = &doc->nodes[i];
        uint32_t cur = n->parent_idx;
        uint32_t depth = 0u;
        if (n->parent_idx == UINT32_MAX) {
            root_count++;
        }
        total_children += (uint64_t)n->child_count;
        while (cur != UINT32_MAX) {
            if (cur >= doc->node_count || cur == i) goto done;
            depth++;
            if (depth > LNVL_MAX_NESTING_DEPTH) goto done;
            cur = doc->nodes[cur].parent_idx;
        }
        if (n->kind == LNVL_SNODE_REPEAT &&
            (n->child_count != 1u || n->first_child_idx == UINT32_MAX)) {
            goto done;
        }
        /* Check child chain matches child_count and has no cycle or duplicate child */
        {
            uint32_t ch = n->first_child_idx;
            uint32_t seen = 0u;
            while (ch != UINT32_MAX) {
                if (ch >= doc->node_count || seen >= n->child_count) goto done;
                if (doc->nodes[ch].parent_idx != i) goto done;
                if (visited_child[ch] != 0u) goto done;
                visited_child[ch] = 1u;
                seen++;
                ch = doc->nodes[ch].next_sibling_idx;
            }
            if (seen != n->child_count) goto done;
        }
    }
    if (total_children != (uint64_t)(doc->node_count - root_count)) goto done;
    ok = true;

done:
    if (visited_child != NULL) lnv_free(alloc, visited_child, doc->node_count, 1u);
    return ok;
}

static bool validate_comp_dag_(const LnvlSemaDoc *doc, const LnvAllocator *alloc, bool *out_oom)
{
    uint32_t *edge_start = NULL;
    uint32_t *edge_tgt = NULL;
    uint8_t  *troot_seen = NULL;
    uint8_t  *color = NULL;
    uint32_t *dfs_comp = NULL;
    uint32_t *dfs_edge = NULL;
    uint32_t  ci, total_edges = 0u, cursor = 0u;
    bool      ok = false;

    *out_oom = false;
    if (doc->comp_count == 0u || doc->node_count == 0u) return true;

    edge_start = (uint32_t *)lnv_alloc(alloc, (size_t)(doc->comp_count + 1u) * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    troot_seen = (uint8_t *)lnv_alloc(alloc, doc->node_count, 1u);
    if (edge_start == NULL || troot_seen == NULL) { *out_oom = true; goto done; }
    memset(troot_seen, 0, doc->node_count);

    /* Pass 1: verify each component owns a disjoint root template subtree and count COMP->COMP edges.
     * Uses stackless parent-pointer pre-order traversal (first_child -> next_sibling -> parent backtrack)
     * so arbitrarily wide subtrees (e.g. > 260 children under one node) never overflow a fixed stack. */
    for (ci = 0u; ci < doc->comp_count; ci++) {
        uint32_t root = doc->comps[ci].template_root_node;
        uint32_t u, visited = 0u;
        edge_start[ci] = total_edges;
        if (root == UINT32_MAX) continue;
        if (root >= doc->node_count) goto done;
        if (doc->nodes[root].parent_idx != UINT32_MAX) goto done;
        if (troot_seen[root] != 0u) goto done;
        troot_seen[root] = 1u;

        u = root;
        for (;;) {
            const LnvlSemaNode *un;
            if (u >= doc->node_count || ++visited > doc->node_count) goto done;
            un = &doc->nodes[u];
            if (un->kind == LNVL_SNODE_COMPONENT_REF) {
                if (un->sym_widget >= doc->comp_count) goto done;
                total_edges++;
            }
            if (un->first_child_idx != UINT32_MAX) {
                u = un->first_child_idx;
            } else {
                while (u != root && doc->nodes[u].next_sibling_idx == UINT32_MAX) {
                    u = doc->nodes[u].parent_idx;
                    if (u == UINT32_MAX || u >= doc->node_count) goto done;
                }
                if (u == root) break;
                u = doc->nodes[u].next_sibling_idx;
            }
        }
    }
    edge_start[doc->comp_count] = total_edges;

    if (total_edges > 0u) {
        edge_tgt = (uint32_t *)lnv_alloc(alloc, (size_t)total_edges * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
        if (edge_tgt == NULL) { *out_oom = true; goto done; }

        /* Pass 2: populate adjacency targets with the same stackless pre-order traversal. */
        for (ci = 0u; ci < doc->comp_count; ci++) {
            uint32_t root = doc->comps[ci].template_root_node;
            uint32_t u, visited = 0u;
            if (root == UINT32_MAX) continue;
            u = root;
            for (;;) {
                const LnvlSemaNode *un;
                if (u >= doc->node_count || ++visited > doc->node_count) goto done;
                un = &doc->nodes[u];
                if (un->kind == LNVL_SNODE_COMPONENT_REF) {
                    if (cursor >= total_edges) goto done;
                    edge_tgt[cursor++] = un->sym_widget;
                }
                if (un->first_child_idx != UINT32_MAX) {
                    u = un->first_child_idx;
                } else {
                    while (u != root && doc->nodes[u].next_sibling_idx == UINT32_MAX) {
                        u = doc->nodes[u].parent_idx;
                        if (u == UINT32_MAX || u >= doc->node_count) goto done;
                    }
                    if (u == root) break;
                    u = doc->nodes[u].next_sibling_idx;
                }
            }
        }
    }

    /* Pass 3: iterative 3-color DFS cycle detection over component reference graph. */
    color = (uint8_t *)lnv_alloc(alloc, doc->comp_count, 1u);
    dfs_comp = (uint32_t *)lnv_alloc(alloc, (size_t)doc->comp_count * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    dfs_edge = (uint32_t *)lnv_alloc(alloc, (size_t)doc->comp_count * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    if (color == NULL || dfs_comp == NULL || dfs_edge == NULL) { *out_oom = true; goto done; }
    memset(color, 0, doc->comp_count);

    for (ci = 0u; ci < doc->comp_count; ci++) {
        uint32_t top = 0u;
        if (color[ci] != 0u) continue;
        color[ci] = 1u;
        dfs_comp[0] = ci;
        dfs_edge[0] = edge_start[ci];
        top = 1u;
        while (top > 0u) {
            uint32_t u = dfs_comp[top - 1u];
            uint32_t ei = dfs_edge[top - 1u];
            if (ei < edge_start[u + 1u]) {
                uint32_t v = edge_tgt[ei];
                dfs_edge[top - 1u] = ei + 1u;
                if (color[v] == 1u) goto done; /* cycle detected! */
                if (color[v] == 0u) {
                    color[v] = 1u;
                    dfs_comp[top] = v;
                    dfs_edge[top] = edge_start[v];
                    top++;
                }
            } else {
                color[u] = 2u;
                top--;
            }
        }
    }
    ok = true;

done:
    if (dfs_edge != NULL) lnv_free(alloc, dfs_edge, (size_t)doc->comp_count * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    if (dfs_comp != NULL) lnv_free(alloc, dfs_comp, (size_t)doc->comp_count * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    if (color != NULL) lnv_free(alloc, color, doc->comp_count, 1u);
    if (edge_tgt != NULL) lnv_free(alloc, edge_tgt, (size_t)total_edges * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    if (troot_seen != NULL) lnv_free(alloc, troot_seen, doc->node_count, 1u);
    if (edge_start != NULL) lnv_free(alloc, edge_start, (size_t)(doc->comp_count + 1u) * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    return ok;
}

/* ==== Reading MACH ===========================================================================
 * Everything is in range afterwards. What belongs together (no circle, no state twice) is up to lnv_machine_create. */

#define MRD_MAX_NS_ 1000000000000000LL /* LNV_MACHINE_MAX_NS_ */

/* `*res` is LNV_ERR_OUT_OF_MEMORY if there was no memory; otherwise the file is wrong. */
typedef struct MachRd_ {
    BinRd_       R;
    LnvlSemaDoc *doc;
    LnvResult   *res;
    uint32_t     parts, keys;           /* of this machine */
} MachRd_;

static bool mrd_kept_(const MachRd_ *M, bool pushed)
{
    if (!pushed) *M->res = LNV_ERR_OUT_OF_MEMORY;
    return pushed;
}

static bool dec_time_(BinRd_ *R, int64_t *out) { return br_i64_(R, out) && *out >= 0 && *out <= MRD_MAX_NS_; }

static bool dec_ease_(BinRd_ *R, uint8_t *kind, uint8_t *jump, uint32_t *steps, float bezier[4])
{
    uint32_t i;
    if (!br_u8_(R, kind) || !br_u8_(R, jump) || !br_u32_(R, steps) || *kind > LNVL_EASE_STEPS || *jump > LNVL_STEP_JUMP_BOTH) return false;
    for (i = 0u; i < 4u; i++) {
        if (!br_f32_(R, &bezier[i]) || !isfinite(bezier[i])) return false;
    }
    return true;
}

static bool dec_timing_(BinRd_ *R, LnvlSemaMachTiming *t)
{
    return br_u8_(R, &t->use_spring) && t->use_spring <= 1u && dec_time_(R, &t->delay_ns) && dec_time_(R, &t->duration_ns) &&
           dec_ease_(R, &t->ease_kind, &t->step_jump, &t->step_count, t->bezier) && br_f32_(R, &t->ratio) && br_f32_(R, &t->stiffness) &&
           isfinite(t->ratio) && t->ratio > 0.0f && isfinite(t->stiffness) && t->stiffness > 0.0f;
}

/* The names of a node and of a property; one more of LNVL_SEMA_MAX_MACH_PARTS. */
static bool dec_part_(MachRd_ *M, uint32_t *out_target, uint32_t *out_sym)
{
    return br_u32_(&M->R, out_target) && br_u32_(&M->R, out_sym) && valid_str_idx_(M->doc, *out_target) && *out_sym < M->doc->sym_count &&
           M->doc->syms[*out_sym].kind == LNVL_SYM_PROP && ++M->parts <= LNVL_SEMA_MAX_MACH_PARTS;
}

static bool dec_part_timings_(MachRd_ *M, uint32_t *out_start, uint32_t *out_count)
{
    uint32_t i;
    *out_start = M->doc->mach_part_timing_count;
    if (!br_u32_(&M->R, out_count) || *out_count > LNVL_SEMA_MAX_MACH_PARTS) return false;
    for (i = 0u; i < *out_count; i++) {
        LnvlSemaMachPartTiming p;
        memset(&p, 0, sizeof(p));
        if (!dec_part_(M, &p.target_str, &p.sym_prop) || !dec_timing_(&M->R, &p.timing)) return false;
        if (!mrd_kept_(M, lnvl_sema_doc_push_mach_part_timing_(M->doc, &p))) return false;
    }
    return true;
}

/* An input of the machine that has this kind, or none. */
static bool mach_input_ok_(const LnvlSemaDoc *doc, const LnvlSemaMachine *m, uint32_t input, uint8_t kind)
{
    return input == LNVL_SEMA_MACH_NONE || (input < m->input_count && doc->mach_inputs[m->input_start + input].kind == kind);
}

static bool dec_mach_play_(MachRd_ *M)
{
    LnvlSemaDoc *doc = M->doc;
    LnvlSemaMachPlay p;
    uint32_t i;
    float last = 0.0f;
    memset(&p, 0, sizeof(p));
    p.key_start = doc->mach_key_count;
    if (!dec_part_(M, &p.target_str, &p.sym_prop) || !br_u32_(&M->R, &p.times) || p.times > 1000000u || !dec_time_(&M->R, &p.delay_ns) ||
        !dec_time_(&M->R, &p.duration_ns) || p.duration_ns == 0 || !dec_ease_(&M->R, &p.ease_kind, &p.step_jump, &p.step_count, p.bezier) ||
        !br_u8_(&M->R, &p.essential) || p.essential > 1u ||
        !br_u32_(&M->R, &p.key_count) || p.key_count < 2u || p.key_count > LNVL_SEMA_MAX_MACH_KEYS) return false;
    M->keys += p.key_count;
    if (M->keys > LNVL_SEMA_MAX_MACH_ALL_KEYS) return false;
    for (i = 0u; i < p.key_count; i++) {
        LnvlSemaMachKey k;
        if (!br_f32_(&M->R, &k.at) || !(k.at >= last && k.at <= 1.0f) || (i == 0u && k.at != 0.0f) ||
            (i + 1u == p.key_count && k.at != 1.0f) || !br_u32_(&M->R, &k.val_idx) || k.val_idx >= doc->val_count) return false;
        last = k.at;
        if (!mrd_kept_(M, lnvl_sema_doc_push_mach_key_(doc, &k))) return false;
    }
    return mrd_kept_(M, lnvl_sema_doc_push_mach_play_(doc, &p));
}

static bool dec_mach_state_(MachRd_ *M, const LnvlSemaMachine *m)
{
    LnvlSemaDoc *doc = M->doc;
    LnvlSemaMachState s;
    uint32_t i;
    memset(&s, 0, sizeof(s));
    s.set_start = doc->mach_set_count;
    s.play_start = doc->mach_play_count;
    if (!br_u32_(&M->R, &s.name_str) || !br_u32_(&M->R, &s.enter_str) || !br_u32_(&M->R, &s.leave_str) || !br_u8_(&M->R, &s.enter_is_cmd) ||
        !br_u8_(&M->R, &s.leave_is_cmd) || s.enter_is_cmd > 1u || s.leave_is_cmd > 1u || !valid_str_idx_(doc, s.name_str) || s.name_str == 0u ||
        !valid_str_idx_(doc, s.enter_str) || !valid_str_idx_(doc, s.leave_str)) return false;
    if (!br_u32_(&M->R, &s.set_count) || s.set_count > LNVL_SEMA_MAX_MACH_PARTS) return false;
    for (i = 0u; i < s.set_count; i++) {
        LnvlSemaMachSet e;
        if (!dec_part_(M, &e.target_str, &e.sym_prop) || !br_u32_(&M->R, &e.input) || !br_u32_(&M->R, &e.val_idx)) return false;
        if (e.val_idx >= doc->val_count && e.input == LNVL_SEMA_MACH_NONE) return false;
        if (!mach_input_ok_(doc, m, e.input, LNVL_MACH_INPUT_VALUE)) return false;
        if (e.input != LNVL_SEMA_MACH_NONE &&
            doc->syms[e.sym_prop].vtype != doc->syms[doc->mach_inputs[m->input_start + e.input].sym_prop].vtype) return false; /* not its value */
        if (!mrd_kept_(M, lnvl_sema_doc_push_mach_set_(doc, &e))) return false;
    }
    if (!br_u32_(&M->R, &s.play_count) || s.play_count > LNVL_SEMA_MAX_MACH_PARTS) return false;
    for (i = 0u; i < s.play_count; i++) {
        if (!dec_mach_play_(M)) return false;
    }
    return mrd_kept_(M, lnvl_sema_doc_push_mach_state_(doc, &s));
}

static bool dec_mach_go_(MachRd_ *M, const LnvlSemaMachine *m)
{
    LnvlSemaMachGo g;
    memset(&g, 0, sizeof(g));
    if (!br_u32_(&M->R, &g.from) || !br_u32_(&M->R, &g.to) || !br_u32_(&M->R, &g.on_input) || !br_u32_(&M->R, &g.when_input) ||
        !br_u32_(&M->R, &g.states) || !br_i64_(&M->R, &g.after_ns) || !br_u8_(&M->R, &g.has_timing) || g.has_timing > 1u) return false;
    if ((g.from != LNVL_SEMA_MACH_NONE && g.from >= m->state_count) || g.to >= m->state_count || g.states > 0x3FFu ||
        g.after_ns < LNVL_SEMA_MACH_NEVER || g.after_ns > MRD_MAX_NS_ || !mach_input_ok_(M->doc, m, g.on_input, LNVL_MACH_INPUT_TRIGGER) ||
        !mach_input_ok_(M->doc, m, g.when_input, LNVL_MACH_INPUT_CONDITION)) return false;
    g.timing = m->timing;
    if (g.has_timing != 0u && !dec_timing_(&M->R, &g.timing)) return false;
    return dec_part_timings_(M, &g.part_start, &g.part_count) && mrd_kept_(M, lnvl_sema_doc_push_mach_go_(M->doc, &g));
}

bool lnvl_binary_machines_(MachRd_ *M)
{
    LnvlSemaDoc *doc = M->doc;
    uint32_t count = 0u, i, j;
    if (!br_u32_(&M->R, &count) || count > doc->node_count) return false;
    for (i = 0u; i < count; i++) {
        LnvlSemaMachine m;
        memset(&m, 0, sizeof(m));
        M->parts = M->keys = 0u;
        if (!br_u32_(&M->R, &m.node_idx) || !br_u32_(&M->R, &m.initial) || !dec_timing_(&M->R, &m.timing)) return false;
        if (m.node_idx >= doc->node_count || doc->nodes[m.node_idx].kind != LNVL_SNODE_WIDGET || doc->nodes[m.node_idx].machine_idx != UINT32_MAX) return false;
        m.input_start = doc->mach_input_count;
        if (!br_u32_(&M->R, &m.input_count) || m.input_count > LNVL_SEMA_MAX_MACH_INPUTS) return false;
        for (j = 0u; j < m.input_count; j++) {
            LnvlSemaMachInput in;
            if (!br_u8_(&M->R, &in.kind) || !br_u8_(&M->R, &in.is_bind) || !br_u32_(&M->R, &in.sym_prop) || !br_u32_(&M->R, &in.val_or_bcod)) return false;
            if (in.kind > LNVL_MACH_INPUT_TRIGGER || in.is_bind > 1u) return false;
            if (in.kind == LNVL_MACH_INPUT_TRIGGER ? (in.is_bind != 0u || in.val_or_bcod == 0u || !valid_str_idx_(doc, in.val_or_bcod))
                                                   : in.val_or_bcod >= (in.is_bind != 0u ? doc->bcod_count : doc->val_count)) return false;
            if (in.kind == LNVL_MACH_INPUT_VALUE && (in.sym_prop >= doc->sym_count || doc->syms[in.sym_prop].kind != LNVL_SYM_PROP)) return false;
            if (!mrd_kept_(M, lnvl_sema_doc_push_mach_input_(doc, &in))) return false;
        }
        m.state_start = doc->mach_state_count;
        if (!br_u32_(&M->R, &m.state_count) || m.state_count == 0u || m.state_count > LNVL_SEMA_MAX_MACH_STATES || m.initial >= m.state_count) return false;
        for (j = 0u; j < m.state_count; j++) {
            if (!dec_mach_state_(M, &m)) return false;
        }
        if (!dec_part_timings_(M, &m.part_start, &m.part_count)) return false;
        m.go_start = doc->mach_go_count;
        if (!br_u32_(&M->R, &m.go_count) || m.go_count > LNVL_SEMA_MAX_MACH_GOS) return false;
        for (j = 0u; j < m.go_count; j++) {
            if (!dec_mach_go_(M, &m)) return false;
        }
        doc->nodes[m.node_idx].machine_idx = doc->machine_count;
        if (!mrd_kept_(M, lnvl_sema_doc_push_machine_(doc, &m))) return false;
    }
    return true;
}

typedef struct LnvlBinSecSpan_ {
    uint8_t  tag[4];
    uint32_t flags;
    uint32_t offset;
    uint32_t size;
} LnvlBinSecSpan_;

LnvResult lnvl_binary_decode(const void *bytes, size_t len,
                             const LnvAllocator *alloc,
                             LnvlSemaDoc **out_doc,
                             char *out_err_buf, size_t err_cap)
{
    return lnvl_binary_decode_with_(bytes, len, alloc, lnvl_binary_machines_, out_doc, out_err_buf, err_cap);
}

LnvResult lnvl_binary_decode_with_(const void *bytes, size_t len, const LnvAllocator *alloc, LnvlBinaryMachineFn_ machines_or_null,
                                   LnvlSemaDoc **out_doc, char *out_err_buf, size_t err_cap)
{
    const uint8_t *raw = (const uint8_t *)bytes;
    BinRd_ R;
    uint16_t fmt_ver = 0u, lang_maj = 0u, doc_kind = 0u, sec_cnt = 0u;
    uint32_t flags = 0u, total_sz = 0u, stored_crc = 0u, calc_crc = 0u;
    uint64_t mhash = 0u;
    uint32_t i, j, k;

    LnvlBinSecSpan_ secs[LNVLB_MAX_SECTIONS];
    int32_t idx_strt = -1, idx_symt = -1, idx_valp = -1, idx_bcod = -1;
    int32_t idx_node = -1, idx_comp = -1, idx_styl = -1, idx_resr = -1, idx_dbug = -1, idx_mach = -1;
    LnvlSemaDoc *doc = NULL;
    LnvResult res = LNV_ERR_INVALID_DATA;

    if (out_doc != NULL) *out_doc = NULL;
    if (out_err_buf != NULL && err_cap > 0u) out_err_buf[0] = '\0';
    if (bytes == NULL || alloc == NULL || out_doc == NULL) return LNV_ERR_INVALID_ARGUMENT;

    if (len < LNVLB_HEADER_SIZE) {
        set_err_(out_err_buf, err_cap, "lnvlb: file shorter than 64-byte header");
        return LNV_ERR_INVALID_DATA;
    }
    if (len > LNVLB_MAX_FILE_BYTES) {
        set_err_(out_err_buf, err_cap, "lnvlb: file exceeds 8 MiB limit");
        return LNV_ERR_LIMIT_EXCEEDED;
    }

    R.data = raw; R.len = len; R.pos = 0u;
    if (memcmp(raw, "LNVL", 4) != 0) {
        set_err_(out_err_buf, err_cap, "lnvlb: invalid magic (expected 'LNVL')");
        return LNV_ERR_INVALID_DATA;
    }
    R.pos = 4u;
    if (!br_u16_(&R, &fmt_ver) || !br_u16_(&R, &lang_maj) || !br_u32_(&R, &flags)
        || !br_u32_(&R, &total_sz) || !br_u64_(&R, &mhash) || !br_u32_(&R, &stored_crc)
        || !br_u16_(&R, &doc_kind) || !br_u16_(&R, &sec_cnt)) {
        return LNV_ERR_INVALID_DATA;
    }
    if ((fmt_ver != LNVLB_FORMAT_VERSION && fmt_ver != LNVLB_FORMAT_VERSION_WIDE) || lang_maj != LNVLB_LANG_MAJOR) {
        set_err_(out_err_buf, err_cap, "lnvlb: unsupported format_version or lang_major");
        return LNV_ERR_UNSUPPORTED;
    }
    if ((flags & ~(LNVLB_FLAG_HAS_DEBUG | LNVLB_FLAG_HAS_THEME)) != 0u) {
        set_err_(out_err_buf, err_cap, "lnvlb: non-zero reserved header flag bits");
        return LNV_ERR_INVALID_DATA;
    }
    if ((size_t)total_sz != len || doc_kind > LNVL_DOC_THEME || sec_cnt > LNVLB_MAX_SECTIONS) {
        set_err_(out_err_buf, err_cap, "lnvlb: invalid total_size, doc_kind, or section_count");
        return LNV_ERR_INVALID_DATA;
    }
    for (i = 0u; i < 8u; i++) {
        uint32_t rz = 0u;
        if (!br_u32_(&R, &rz) || rz != 0u) {
            set_err_(out_err_buf, err_cap, "lnvlb: non-zero reserved header words");
            return LNV_ERR_INVALID_DATA;
        }
    }

    calc_crc = crc32c_file_with_zeroed_slot_(raw, len);
    if (calc_crc != stored_crc) {
        set_err_(out_err_buf, err_cap, "lnvlb: CRC32C checksum mismatch");
        return LNV_ERR_INVALID_DATA;
    }

    /* Parse & validate section directory (bounds, 4-byte alignment, no overlap, no duplicate tags) */
    {
        uint32_t dir_end = LNVLB_HEADER_SIZE + (uint32_t)sec_cnt * LNVLB_SEC_ENTRY_SIZE;
        if (dir_end > len) return LNV_ERR_INVALID_DATA;
        for (i = 0u; i < sec_cnt; i++) {
            memcpy(secs[i].tag, raw + R.pos, 4u);
            R.pos += 4u;
            if (!br_u32_(&R, &secs[i].flags) || !br_u32_(&R, &secs[i].offset) || !br_u32_(&R, &secs[i].size)) {
                return LNV_ERR_INVALID_DATA;
            }
            if ((secs[i].offset & 3u) != 0u || secs[i].offset < dir_end
                || secs[i].offset > len || secs[i].size > len - secs[i].offset) {
                set_err_(out_err_buf, err_cap, "lnvlb: section offset/size out of bounds or unaligned");
                return LNV_ERR_INVALID_DATA;
            }
            for (j = 0u; j < i; j++) {
                uint32_t a0 = secs[i].offset, a1 = a0 + secs[i].size;
                uint32_t b0 = secs[j].offset, b1 = b0 + secs[j].size;
                if (memcmp(secs[i].tag, secs[j].tag, 4) == 0) {
                    set_err_(out_err_buf, err_cap, "lnvlb: duplicate section FourCC");
                    return LNV_ERR_INVALID_DATA;
                }
                if (a0 < b1 && b0 < a1) {
                    set_err_(out_err_buf, err_cap, "lnvlb: overlapping sections");
                    return LNV_ERR_INVALID_DATA;
                }
            }
            if (memcmp(secs[i].tag, "STRT", 4) == 0) idx_strt = (int32_t)i;
            else if (memcmp(secs[i].tag, "SYMT", 4) == 0) idx_symt = (int32_t)i;
            else if (memcmp(secs[i].tag, "VALP", 4) == 0) idx_valp = (int32_t)i;
            else if (memcmp(secs[i].tag, "BCOD", 4) == 0) idx_bcod = (int32_t)i;
            else if (memcmp(secs[i].tag, "NODE", 4) == 0) idx_node = (int32_t)i;
            else if (memcmp(secs[i].tag, "COMP", 4) == 0) idx_comp = (int32_t)i;
            else if (memcmp(secs[i].tag, "STYL", 4) == 0) idx_styl = (int32_t)i;
            else if (memcmp(secs[i].tag, "MACH", 4) == 0) idx_mach = (int32_t)i;
            else if (memcmp(secs[i].tag, "RESR", 4) == 0) idx_resr = (int32_t)i;
            else if (memcmp(secs[i].tag, "DBUG", 4) == 0) idx_dbug = (int32_t)i;
            else if ((secs[i].flags & LNVLB_SEC_REQUIRED) != 0u) {
                set_err_(out_err_buf, err_cap, "lnvlb: unknown REQUIRED section");
                return LNV_ERR_UNSUPPORTED;
            }
        }
    }

    if (idx_strt < 0 || idx_symt < 0 || idx_valp < 0) {
        set_err_(out_err_buf, err_cap, "lnvlb: missing mandatory STRT/SYMT/VALP section");
        return LNV_ERR_INVALID_DATA;
    }
    if ((doc_kind == LNVL_DOC_UI || doc_kind == LNVL_DOC_COMPONENT) && idx_node < 0) {
        set_err_(out_err_buf, err_cap, "lnvlb: UI/Component doc missing required NODE section");
        return LNV_ERR_INVALID_DATA;
    }
    if ((doc_kind == LNVL_DOC_STYLE_SHEET || doc_kind == LNVL_DOC_THEME) && idx_styl < 0) {
        set_err_(out_err_buf, err_cap, "lnvlb: StyleSheet/Theme doc missing required STYL section");
        return LNV_ERR_INVALID_DATA;
    }
    if (((flags & LNVLB_FLAG_HAS_DEBUG) != 0u) != (idx_dbug >= 0)) {
        set_err_(out_err_buf, err_cap, "lnvlb: HAS_DEBUG header flag disagrees with DBUG section presence");
        return LNV_ERR_INVALID_DATA;
    }

    doc = (LnvlSemaDoc *)lnv_alloc(alloc, sizeof(*doc), LNV_ALIGNOF(LnvlSemaDoc));
    if (doc == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(doc, 0, sizeof(*doc));
    doc->alloc = alloc;
    doc->doc_kind = doc_kind;
    doc->metadata_hash = mhash;
    doc->has_debug = (idx_dbug >= 0);
    doc->root_node_idx = UINT32_MAX;

    /* 1. Decode STRT (strict UTF-8 + NUL check) */
    {
        BinRd_ sr = { raw + secs[idx_strt].offset, secs[idx_strt].size, 0u };
        uint32_t cnt = 0u;
        if (!br_u32_(&sr, &cnt) || cnt == 0u || cnt > (secs[idx_strt].size / 5u) + 1u) goto fail;
        for (i = 0u; i < cnt; i++) {
            uint32_t sl = 0u, idx = 0u;
            uint8_t nul = 1u;
            const char *sp;
            if (!br_u32_(&sr, &sl) || sl > sr.len - sr.pos || sl > LNVL_BIND_MAX_STRING_BYTES) goto fail;
            sp = (const char *)(sr.data + sr.pos);
            sr.pos += sl;
            if (!br_u8_(&sr, &nul) || nul != 0u) goto fail;
            if (i == 0u && sl != 0u) goto fail;
            if (sl > 0u && memchr(sp, '\0', sl) != NULL) {
                set_err_(out_err_buf, err_cap, "lnvlb: embedded NUL in STRT");
                goto fail;
            }
            if (sl > 0u && !lnv_utf8_validate(sp, sl, NULL)) {
                set_err_(out_err_buf, err_cap, "lnvlb: invalid UTF-8 in STRT");
                goto fail;
            }
            if (!lnvl_sema_doc_intern_str_(doc, sp, sl, &idx)) { res = LNV_ERR_OUT_OF_MEMORY; goto fail; }
        }
    }

    /* 2. Decode SYMT */
    {
        BinRd_ sr = { raw + secs[idx_symt].offset, secs[idx_symt].size, 0u };
        uint32_t cnt = 0u;
        if (!br_u32_(&sr, &cnt) || cnt > (secs[idx_symt].size / 8u)) goto fail;
        if (cnt > 0u) {
            doc->syms = (LnvlSemaSym *)lnv_alloc(alloc, (size_t)cnt * sizeof(LnvlSemaSym), LNV_ALIGNOF(LnvlSemaSym));
            if (doc->syms == NULL) { res = LNV_ERR_OUT_OF_MEMORY; goto fail; }
            doc->sym_cap = cnt;
            for (i = 0u; i < cnt; i++) {
                LnvlSemaSym sy;
                if (!br_u8_(&sr, &sy.kind) || !br_u8_(&sr, &sy.vtype)
                    || !br_u8_(&sr, &sy.is_attached) || !br_u8_(&sr, &sy.reserved)
                    || !br_u32_(&sr, &sy.name_str)) goto fail;
                if (sy.kind > LNVL_SYM_TOKEN || sy.vtype > LNVL_VTYPE_FILTERS || sy.is_attached > 1u || sy.reserved != 0u
                    || !valid_str_idx_(doc, sy.name_str)) goto fail;
                doc->syms[doc->sym_count++] = sy;
            }
        }
    }

    /* 3. Decode VALP (ENUM & FLAGS validated as STRT indices!) */
    {
        BinRd_ vr = { raw + secs[idx_valp].offset, secs[idx_valp].size, 0u };
        uint32_t cnt = 0u;
        if (!br_u32_(&vr, &cnt) || cnt > secs[idx_valp].size) goto fail;
        for (i = 0u; i < cnt; i++) {
            LnvlSemaVal v;
            uint32_t vidx = 0u;
            memset(&v, 0, sizeof(v));
            if (!br_u8_(&vr, &v.kind) || v.kind > LNVL_VALP_COLOR_WIDE) goto fail;
            if (v.kind == LNVL_VALP_COLOR_WIDE && fmt_ver < LNVLB_FORMAT_VERSION_WIDE) goto fail;
            switch (v.kind) {
            case LNVL_VALP_NONE: break;
            case LNVL_VALP_BOOL: {
                uint8_t b = 0u;
                if (!br_u8_(&vr, &b) || b > 1u) goto fail;
                v.u.b = (b != 0u);
                break;
            }
            case LNVL_VALP_INT32:
                if (!br_i32_(&vr, &v.u.i32)) goto fail;
                break;
            case LNVL_VALP_FLOAT:
                if (!br_f32_(&vr, &v.u.f32) || !isfinite(v.u.f32)) goto fail;
                break;
            case LNVL_VALP_LENGTH:
                if (!br_f32_(&vr, &v.u.length.value) || !br_u8_(&vr, &v.u.length.unit)
                    || !isfinite(v.u.length.value) || v.u.length.unit > LNVL_UNIT_AUTO) goto fail;
                break;
            case LNVL_VALP_COLOR:
                if (vr.pos + 4u > vr.len) goto fail;
                memcpy(v.u.rgba, vr.data + vr.pos, 4u); vr.pos += 4u;
                break;
            case LNVL_VALP_COLOR_WIDE:
                if (vr.pos + 4u > vr.len) goto fail;
                memcpy(v.u.wide.rgba, vr.data + vr.pos, 4u); vr.pos += 4u;
                if (!dec_linear_(&vr, v.u.wide.lin)) goto fail;
                break;
            case LNVL_VALP_STRING:
            case LNVL_VALP_ENUM:
            case LNVL_VALP_COMMAND:
            case LNVL_VALP_THEME_TOKEN:
                if (!br_u32_(&vr, &v.u.str_idx) || !valid_str_idx_(doc, v.u.str_idx)) goto fail;
                break;
            case LNVL_VALP_IMAGE: {
                char rel[LNVL_BIND_MAX_PATH_BYTES + 1u];
                if (!br_u32_(&vr, &v.u.str_idx) || !valid_str_idx_(doc, v.u.str_idx)) goto fail;
                if (!lnvl_sema_validate_res_uri(doc->strings[v.u.str_idx], doc->string_lens[v.u.str_idx],
                                                rel, sizeof(rel))) {
                    goto fail;
                }
                break;
            }
            case LNVL_VALP_FLAGS: {
                uint32_t fc = 0u;
                if (!br_u32_(&vr, &fc) || fc > 32u) goto fail;
                v.u.list.start = doc->u32_count;
                v.u.list.count = fc;
                for (j = 0u; j < fc; j++) {
                    uint32_t si = 0u, dummy = 0u;
                    if (!br_u32_(&vr, &si) || !valid_str_idx_(doc, si)) goto fail;
                    if (!sema_push_u32_(doc, si, &dummy)) { res = LNV_ERR_OUT_OF_MEMORY; goto fail; }
                }
                break;
            }
            case LNVL_VALP_THICKNESS:
            case LNVL_VALP_CORNER_RADII:
                for (j = 0u; j < 4u; j++) {
                    if (!br_f32_(&vr, &v.u.quad[j]) || !isfinite(v.u.quad[j])) goto fail;
                    if (v.kind == LNVL_VALP_CORNER_RADII && v.u.quad[j] < 0.0f) goto fail;
                }
                break;
            case LNVL_VALP_SIZE:
            case LNVL_VALP_POINT:
                if (!br_f32_(&vr, &v.u.vec2[0]) || !br_f32_(&vr, &v.u.vec2[1])
                    || !isfinite(v.u.vec2[0]) || !isfinite(v.u.vec2[1])) goto fail;
                break;
            case LNVL_VALP_TRANSFORM:
                for (j = 0u; j < 6u; j++) {
                    if (!br_f32_(&vr, &v.u.mat6[j]) || !isfinite(v.u.mat6[j])) goto fail;
                }
                break;
            case LNVL_VALP_BRUSH: {
                uint32_t sc = 0u;
                float prev_off = -1.0f;
                if (!br_u8_(&vr, &v.u.brush.brush_type) || !br_u8_(&vr, &v.u.brush.spread)) goto fail;
                if (fmt_ver >= LNVLB_FORMAT_VERSION_WIDE && (v.u.brush.brush_type & BRUSH_WIDE_) != 0u) {
                    v.u.brush.wide = true;
                    v.u.brush.brush_type = (uint8_t)(v.u.brush.brush_type & ~BRUSH_WIDE_);
                }
                if (v.u.brush.brush_type > 2u || v.u.brush.spread > 2u) goto fail;
                if (vr.pos + 4u > vr.len) goto fail;
                memcpy(v.u.brush.rgba, vr.data + vr.pos, 4u); vr.pos += 4u;
                if (!br_f32_(&vr, &v.u.brush.p0[0]) || !br_f32_(&vr, &v.u.brush.p0[1])
                    || !br_f32_(&vr, &v.u.brush.p1[0]) || !br_f32_(&vr, &v.u.brush.p1[1])
                    || !br_u32_(&vr, &sc)) goto fail;
                if (!isfinite(v.u.brush.p0[0]) || !isfinite(v.u.brush.p0[1])
                    || !isfinite(v.u.brush.p1[0]) || !isfinite(v.u.brush.p1[1])) goto fail;
                if (v.u.brush.brush_type == 0u && sc != 0u) goto fail;
                if (v.u.brush.brush_type == 0u && v.u.brush.wide
                    && (v.u.brush.p1[1] < 0.0f || v.u.brush.p1[1] > 1.0f)) goto fail;   /* the alpha */
                if (v.u.brush.brush_type != 0u && (sc < 2u || sc > LNVL_SEMA_MAX_GRAD_STOPS)) goto fail;
                v.u.brush.stop_start = v.u.brush.wide ? doc->wide_stop_count : doc->grad_stop_count;
                v.u.brush.stop_count = sc;
                for (j = 0u; j < sc; j++) {
                    LnvlSemaWideStop ws;
                    LnvlSemaGradStop *st = &ws.stop;
                    if (!br_f32_(&vr, &st->offset) || !isfinite(st->offset) || st->offset < 0.0f || st->offset > 1.0f) goto fail;
                    if (j > 0u && st->offset < prev_off) goto fail;
                    prev_off = st->offset;
                    if (vr.pos + 4u > vr.len) goto fail;
                    memcpy(st->rgba, vr.data + vr.pos, 4u); vr.pos += 4u;
                    if (v.u.brush.wide && !dec_linear_(&vr, ws.lin)) goto fail;
                    if (!(v.u.brush.wide ? sema_push_wide_stop_(doc, &ws) : sema_push_grad_stop_(doc, st))) {
                        res = LNV_ERR_OUT_OF_MEMORY;
                        goto fail;
                    }
                }
                break;
            }
            case LNVL_VALP_DURATION:
                if (!br_i64_(&vr, &v.u.duration_ns) || v.u.duration_ns < 0) goto fail;
                break;
            case LNVL_VALP_EASING:
                if (!br_u8_(&vr, &v.u.easing.ease_kind) || !br_u8_(&vr, &v.u.easing.step_jump)
                    || !br_u32_(&vr, &v.u.easing.step_count)
                    || v.u.easing.ease_kind > LNVL_EASE_STEPS || v.u.easing.step_jump > LNVL_STEP_JUMP_BOTH) goto fail;
                for (j = 0u; j < 4u; j++) {
                    if (!br_f32_(&vr, &v.u.easing.bezier[j]) || !isfinite(v.u.easing.bezier[j])) goto fail;
                }
                break;
            case LNVL_VALP_NODE:
                if (!br_u32_(&vr, &v.u.node_idx)) goto fail;
                break;
            case LNVL_VALP_TRACKS: {
                uint32_t tc = 0u;
                if (!br_u32_(&vr, &tc) || tc > LNVL_SEMA_MAX_TRACKS) goto fail;
                v.u.list.start = doc->track_count;
                v.u.list.count = tc;
                for (j = 0u; j < tc; j++) {
                    LnvlSemaTrack tr;
                    if (!br_f32_(&vr, &tr.size_val) || !br_u8_(&vr, &tr.size_unit)
                        || !br_f32_(&vr, &tr.min_size) || !br_f32_(&vr, &tr.max_size)
                        || !br_u32_(&vr, &tr.group_str)
                        || !isfinite(tr.size_val) || !isfinite(tr.min_size) || !isfinite(tr.max_size)
                        || tr.size_unit > LNVL_UNIT_AUTO
                        || !valid_str_idx_(doc, tr.group_str)) goto fail;
                    if (!sema_push_track_(doc, &tr)) { res = LNV_ERR_OUT_OF_MEMORY; goto fail; }
                }
                break;
            }
            case LNVL_VALP_SHADOWS:
            case LNVL_VALP_FILTERS: {
                bool is_filter = v.kind == LNVL_VALP_FILTERS;
                uint32_t ec = 0u;
                if (!br_u32_(&vr, &ec) || ec > (is_filter ? LNVL_SEMA_MAX_FILTERS : LNVL_SEMA_MAX_SHADOWS)
                    || ec > LNVL_SEMA_MAX_EFFECTS - doc->effect_count) goto fail;
                v.u.list.start = doc->effect_count;
                v.u.list.count = ec;
                for (j = 0u; j < ec; j++) {
                    LnvlSemaEffect e;
                    if (!dec_effect_(&vr, is_filter, &e)) goto fail;
                    if (!sema_push_effect_(doc, &e)) { res = LNV_ERR_OUT_OF_MEMORY; goto fail; }
                }
                break;
            }
            case LNVL_VALP_TR: {
                uint32_t ac = 0u;
                if (!br_u32_(&vr, &v.u.tr.key_str) || !valid_str_idx_(doc, v.u.tr.key_str)
                    || !br_u32_(&vr, &ac) || ac > 16u) goto fail;
                v.u.tr.arg_start = doc->tr_arg_count;
                v.u.tr.arg_count = ac;
                for (j = 0u; j < ac; j++) {
                    LnvlSemaTrArg ta;
                    if (!br_u8_(&vr, &ta.is_bind) || !br_u32_(&vr, &ta.index) || ta.is_bind > 1u) goto fail;
                    if (!sema_push_tr_arg_(doc, &ta)) { res = LNV_ERR_OUT_OF_MEMORY; goto fail; }
                }
                break;
            }
            case LNVL_VALP_PARAM:
                if (!br_u16_(&vr, &v.u.param_slot)) goto fail;
                break;
            default: goto fail;
            }
            if (!sema_push_val_(doc, &v, &vidx)) { res = LNV_ERR_OUT_OF_MEMORY; goto fail; }
        }
    }

    /* 4. Decode & statically verify BCOD */
    if (idx_bcod >= 0) {
        BinRd_ br = { raw + secs[idx_bcod].offset, secs[idx_bcod].size, 0u };
        uint32_t cnt = 0u;
        if (!br_u32_(&br, &cnt) || cnt > secs[idx_bcod].size / 16u) goto fail;
        if (cnt > 0u) {
            doc->bcods = (LnvlSemaBcod *)lnv_alloc(alloc, (size_t)cnt * sizeof(LnvlSemaBcod), LNV_ALIGNOF(LnvlSemaBcod));
            if (doc->bcods == NULL) { res = LNV_ERR_OUT_OF_MEMORY; goto fail; }
            doc->bcod_cap = cnt;
            for (i = 0u; i < cnt; i++) {
                LnvlSemaBcod b;
                uint32_t ic = 0u, fc = 0u, sc = 0u, dc = 0u, cl = 0u;
                LnvResult vres;
                memset(&b, 0, sizeof(b));
                if (!br_u8_(&br, &b.mode) || !br_u8_(&br, &b.has_fallback)
                    || !br_u8_(&br, &b.is_pure_path) || !br_u8_(&br, &b.flags)
                    || !br_u32_(&br, &b.fallback_val_idx)) goto fail;
                if (b.mode > LNVL_BIND_MODE_ONETIME || b.has_fallback > 1u || b.is_pure_path > 1u || (b.flags & ~3u) != 0u) goto fail;
                if (b.has_fallback && b.fallback_val_idx >= doc->val_count) goto fail;

                if (!br_u32_(&br, &ic) || ic > (br.len - br.pos) / 8u) goto fail;
                b.i64_start = doc->bcod_i64_count;
                b.i64_count = ic;
                if (ic > 0u) {
                    if (doc->bcod_i64_count + ic > doc->bcod_i64_cap) {
                        uint32_t nc = doc->bcod_i64_cap == 0u ? 16u : doc->bcod_i64_cap * 2u;
                        int64_t *nb;
                        while (nc < doc->bcod_i64_count + ic) nc *= 2u;
                        nb = (int64_t *)lnv_realloc(alloc, doc->bcod_i64s,
                                                    (size_t)doc->bcod_i64_cap * sizeof(int64_t),
                                                    (size_t)nc * sizeof(int64_t), LNV_ALIGNOF(int64_t));
                        if (nb == NULL) { res = LNV_ERR_OUT_OF_MEMORY; goto fail; }
                        doc->bcod_i64s = nb; doc->bcod_i64_cap = nc;
                    }
                    for (j = 0u; j < ic; j++) {
                        if (!br_i64_(&br, &doc->bcod_i64s[doc->bcod_i64_count++])) goto fail;
                    }
                }

                if (!br_u32_(&br, &fc) || fc > (br.len - br.pos) / 8u) goto fail;
                b.f64_start = doc->bcod_f64_count;
                b.f64_count = fc;
                if (fc > 0u) {
                    if (doc->bcod_f64_count + fc > doc->bcod_f64_cap) {
                        uint32_t nc = doc->bcod_f64_cap == 0u ? 16u : doc->bcod_f64_cap * 2u;
                        double *nb;
                        while (nc < doc->bcod_f64_count + fc) nc *= 2u;
                        nb = (double *)lnv_realloc(alloc, doc->bcod_f64s,
                                                   (size_t)doc->bcod_f64_cap * sizeof(double),
                                                   (size_t)nc * sizeof(double), LNV_ALIGNOF(double));
                        if (nb == NULL) { res = LNV_ERR_OUT_OF_MEMORY; goto fail; }
                        doc->bcod_f64s = nb; doc->bcod_f64_cap = nc;
                    }
                    for (j = 0u; j < fc; j++) {
                        double dv = 0.0;
                        if (!br_f64_(&br, &dv) || !isfinite(dv)) goto fail;
                        doc->bcod_f64s[doc->bcod_f64_count++] = dv;
                    }
                }

                if (!br_u32_(&br, &sc) || sc > (br.len - br.pos) / 4u) goto fail;
                b.str_start = doc->u32_count;
                b.str_count = sc;
                for (j = 0u; j < sc; j++) {
                    uint32_t si = 0u, dummy = 0u;
                    if (!br_u32_(&br, &si) || !valid_str_idx_(doc, si)) goto fail;
                    if (!sema_push_u32_(doc, si, &dummy)) { res = LNV_ERR_OUT_OF_MEMORY; goto fail; }
                }

                if (!br_u32_(&br, &dc) || dc > LNVL_BIND_MAX_DEPS || dc > (br.len - br.pos) / 4u) goto fail;
                b.dep_start = doc->u32_count;
                b.dep_count = dc;
                for (j = 0u; j < dc; j++) {
                    uint32_t si = 0u, dummy = 0u;
                    if (!br_u32_(&br, &si) || !valid_str_idx_(doc, si)) goto fail;
                    if (!lnvl_bind_validate_path(doc->strings[si], doc->string_lens[si])) goto fail;
                    if (!sema_push_u32_(doc, si, &dummy)) { res = LNV_ERR_OUT_OF_MEMORY; goto fail; }
                }

                if (!br_u32_(&br, &cl) || cl == 0u || cl > LNVL_BIND_MAX_BYTECODE || cl > br.len - br.pos) goto fail;
                b.code_start = doc->bcod_byte_count;
                b.code_len = cl;
                if (doc->bcod_byte_count + cl > doc->bcod_byte_cap) {
                    uint32_t nc = doc->bcod_byte_cap == 0u ? 256u : doc->bcod_byte_cap * 2u;
                    uint8_t *nb;
                    while (nc < doc->bcod_byte_count + cl) nc *= 2u;
                    nb = (uint8_t *)lnv_realloc(alloc, doc->bcod_bytes, doc->bcod_byte_cap, nc, 1u);
                    if (nb == NULL) { res = LNV_ERR_OUT_OF_MEMORY; goto fail; }
                    doc->bcod_bytes = nb; doc->bcod_byte_cap = nc;
                }
                memcpy(doc->bcod_bytes + doc->bcod_byte_count, br.data + br.pos, cl);
                br.pos += cl;
                doc->bcod_byte_count += cl;

                /* Verify bytecode safety & stack height <= 64 (param_count upper bound 65535 checked against COMP below) */
                vres = lnvl_bind_verify_bytecode(doc->bcod_bytes + b.code_start, b.code_len,
                                                 b.i64_count, b.f64_count, b.str_count, b.dep_count,
                                                 65535u, &b.max_stack);
                if (vres != LNV_OK) {
                    set_err_(out_err_buf, err_cap, "lnvlb: BCOD bytecode failed static stack/bounds verification");
                    res = vres;
                    goto fail;
                }
                b.param_mask = lnvl_bind_param_mask(doc->bcod_bytes + b.code_start, b.code_len);
                doc->bcods[doc->bcod_count++] = b;
            }
        }
    }

    /* 5. Decode COMP (before NODE so COMPONENT_REF indices can be validated!) */
    if (idx_comp >= 0) {
        BinRd_ cr = { raw + secs[idx_comp].offset, secs[idx_comp].size, 0u };
        uint32_t cnt = 0u;
        if (!br_u32_(&cr, &cnt) || cnt > secs[idx_comp].size / 12u) goto fail;
        if (cnt > 0u) {
            doc->comps = (LnvlSemaComp *)lnv_alloc(alloc, (size_t)cnt * sizeof(LnvlSemaComp), LNV_ALIGNOF(LnvlSemaComp));
            if (doc->comps == NULL) { res = LNV_ERR_OUT_OF_MEMORY; goto fail; }
            doc->comp_cap = cnt;
            for (i = 0u; i < cnt; i++) {
                LnvlSemaComp c;
                uint32_t pc = 0u;
                memset(&c, 0, sizeof(c));
                if (!br_u32_(&cr, &c.name_str) || !br_u32_(&cr, &c.template_root_node) || !br_u32_(&cr, &pc)) goto fail;
                if (!valid_str_idx_(doc, c.name_str) || pc > 64u) goto fail;
                c.param_start = doc->comp_param_count;
                c.param_count = pc;
                for (j = 0u; j < pc; j++) {
                    LnvlSemaCompParam cp;
                    if (!br_u32_(&cr, &cp.name_str) || !br_u8_(&cr, &cp.vtype)
                        || !br_u8_(&cr, &cp.has_default) || !br_u32_(&cr, &cp.default_val_idx)) goto fail;
                    if (!valid_str_idx_(doc, cp.name_str) || cp.vtype > LNVL_VTYPE_FILTERS || cp.has_default > 1u) goto fail;
                    if (cp.has_default && cp.default_val_idx >= doc->val_count) goto fail;
                    if (doc->comp_param_count == doc->comp_param_cap) {
                        uint32_t nc = doc->comp_param_cap == 0u ? 16u : doc->comp_param_cap * 2u;
                        LnvlSemaCompParam *nb = (LnvlSemaCompParam *)lnv_realloc(
                            alloc, doc->comp_params, (size_t)doc->comp_param_cap * sizeof(LnvlSemaCompParam),
                            (size_t)nc * sizeof(LnvlSemaCompParam), LNV_ALIGNOF(LnvlSemaCompParam));
                        if (nb == NULL) { res = LNV_ERR_OUT_OF_MEMORY; goto fail; }
                        doc->comp_params = nb; doc->comp_param_cap = nc;
                    }
                    doc->comp_params[doc->comp_param_count++] = cp;
                }
                doc->comps[doc->comp_count++] = c;
            }
        }
    }

    /* 6. Decode STYL (before NODE so inline_style_idx can be validated!) */
    if (idx_styl >= 0) {
        BinRd_ sr = { raw + secs[idx_styl].offset, secs[idx_styl].size, 0u };
        uint32_t bcnt = 0u;
        if (!br_u32_(&sr, &bcnt) || bcnt > secs[idx_styl].size / 16u) goto fail;
        if (bcnt > 0u) {
            doc->styles = (LnvlSemaStyleBlock *)lnv_alloc(alloc, (size_t)bcnt * sizeof(LnvlSemaStyleBlock), LNV_ALIGNOF(LnvlSemaStyleBlock));
            if (doc->styles == NULL) { res = LNV_ERR_OUT_OF_MEMORY; goto fail; }
            doc->style_cap = bcnt;
            for (i = 0u; i < bcnt; i++) {
                LnvlSemaStyleBlock sb;
                uint32_t tc = 0u, rc = 0u;
                memset(&sb, 0, sizeof(sb));
                if (!br_u8_(&sr, &sb.is_theme) || !br_u32_(&sr, &sb.name_str)
                    || !br_u32_(&sr, &sb.base_str) || !br_u32_(&sr, &tc)) goto fail;
                if (sb.is_theme > 1u || !valid_str_idx_(doc, sb.name_str) || !valid_str_idx_(doc, sb.base_str)
                    || tc > (sr.len - sr.pos) / 9u) goto fail;
                sb.token_start = doc->theme_token_count;
                sb.token_count = tc;
                for (j = 0u; j < tc; j++) {
                    LnvlSemaThemeToken tk;
                    if (!br_u32_(&sr, &tk.name_str) || !br_u8_(&sr, &tk.vtype) || !br_u32_(&sr, &tk.val_idx)) goto fail;
                    if (!valid_str_idx_(doc, tk.name_str) || tk.vtype > LNVL_VTYPE_FILTERS || tk.val_idx >= doc->val_count) goto fail;
                    if (doc->theme_token_count == doc->theme_token_cap) {
                        uint32_t nc = doc->theme_token_cap == 0u ? 16u : doc->theme_token_cap * 2u;
                        LnvlSemaThemeToken *nb = (LnvlSemaThemeToken *)lnv_realloc(
                            alloc, doc->theme_tokens, (size_t)doc->theme_token_cap * sizeof(LnvlSemaThemeToken),
                            (size_t)nc * sizeof(LnvlSemaThemeToken), LNV_ALIGNOF(LnvlSemaThemeToken));
                        if (nb == NULL) { res = LNV_ERR_OUT_OF_MEMORY; goto fail; }
                        doc->theme_tokens = nb; doc->theme_token_cap = nc;
                    }
                    doc->theme_tokens[doc->theme_token_count++] = tk;
                }
                if (!br_u32_(&sr, &rc) || rc > (sr.len - sr.pos) / 16u) goto fail;
                sb.rule_start = doc->style_rule_count;
                sb.rule_count = rc;
                for (j = 0u; j < rc; j++) {
                    LnvlSemaStyleRule r;
                    uint32_t setc = 0u, trc = 0u;
                    memset(&r, 0, sizeof(r));
                    if (!br_u32_(&sr, &r.widget_str) || !br_u32_(&sr, &r.class_str)
                        || !br_u32_(&sr, &r.state_mask) || !br_u32_(&sr, &setc)) goto fail;
                    if (!valid_str_idx_(doc, r.widget_str) || !valid_str_idx_(doc, r.class_str)
                        || setc > (sr.len - sr.pos) / 8u) goto fail;
                    r.setter_start = doc->style_setter_count;
                    r.setter_count = setc;
                    for (k = 0u; k < setc; k++) {
                        LnvlSemaStyleSetter ss;
                        if (!br_u32_(&sr, &ss.sym_prop) || !br_u32_(&sr, &ss.val_idx)) goto fail;
                        if (ss.sym_prop >= doc->sym_count || ss.val_idx >= doc->val_count) goto fail;
                        if (doc->style_setter_count == doc->style_setter_cap) {
                            uint32_t nc = doc->style_setter_cap == 0u ? 16u : doc->style_setter_cap * 2u;
                            LnvlSemaStyleSetter *nb = (LnvlSemaStyleSetter *)lnv_realloc(
                                alloc, doc->style_setters, (size_t)doc->style_setter_cap * sizeof(LnvlSemaStyleSetter),
                                (size_t)nc * sizeof(LnvlSemaStyleSetter), LNV_ALIGNOF(LnvlSemaStyleSetter));
                            if (nb == NULL) { res = LNV_ERR_OUT_OF_MEMORY; goto fail; }
                            doc->style_setters = nb; doc->style_setter_cap = nc;
                        }
                        doc->style_setters[doc->style_setter_count++] = ss;
                    }
                    if (!br_u32_(&sr, &trc) || trc > (sr.len - sr.pos) / 30u) goto fail;
                    r.trans_start = doc->style_transition_count;
                    r.trans_count = trc;
                    for (k = 0u; k < trc; k++) {
                        LnvlSemaTransition tr;
                        if (!br_u32_(&sr, &tr.sym_prop) || !br_i64_(&sr, &tr.duration_ns)
                            || !br_u8_(&sr, &tr.ease_kind) || !br_u8_(&sr, &tr.step_jump)
                            || !br_u32_(&sr, &tr.step_count)
                            || !br_f32_(&sr, &tr.bezier[0]) || !br_f32_(&sr, &tr.bezier[1])
                            || !br_f32_(&sr, &tr.bezier[2]) || !br_f32_(&sr, &tr.bezier[3])) goto fail;
                        if ((tr.sym_prop != UINT32_MAX && tr.sym_prop >= doc->sym_count)
                            || tr.duration_ns < 0 || tr.ease_kind > LNVL_EASE_STEPS || tr.step_jump > LNVL_STEP_JUMP_BOTH
                            || !isfinite(tr.bezier[0]) || !isfinite(tr.bezier[1])
                            || !isfinite(tr.bezier[2]) || !isfinite(tr.bezier[3])) goto fail;
                        if (doc->style_transition_count == doc->style_transition_cap) {
                            uint32_t nc = doc->style_transition_cap == 0u ? 8u : doc->style_transition_cap * 2u;
                            LnvlSemaTransition *nb = (LnvlSemaTransition *)lnv_realloc(
                                alloc, doc->style_transitions, (size_t)doc->style_transition_cap * sizeof(LnvlSemaTransition),
                                (size_t)nc * sizeof(LnvlSemaTransition), LNV_ALIGNOF(LnvlSemaTransition));
                            if (nb == NULL) { res = LNV_ERR_OUT_OF_MEMORY; goto fail; }
                            doc->style_transitions = nb; doc->style_transition_cap = nc;
                        }
                        doc->style_transitions[doc->style_transition_count++] = tr;
                    }
                    if (doc->style_rule_count == doc->style_rule_cap) {
                        uint32_t nc = doc->style_rule_cap == 0u ? 8u : doc->style_rule_cap * 2u;
                        LnvlSemaStyleRule *nb = (LnvlSemaStyleRule *)lnv_realloc(
                            alloc, doc->style_rules, (size_t)doc->style_rule_cap * sizeof(LnvlSemaStyleRule),
                            (size_t)nc * sizeof(LnvlSemaStyleRule), LNV_ALIGNOF(LnvlSemaStyleRule));
                        if (nb == NULL) { res = LNV_ERR_OUT_OF_MEMORY; goto fail; }
                        doc->style_rules = nb; doc->style_rule_cap = nc;
                    }
                    doc->style_rules[doc->style_rule_count++] = r;
                }
                doc->styles[doc->style_count++] = sb;
            }
        }
    }

    /* 7. Decode NODE */
    if (idx_node >= 0) {
        BinRd_ nr = { raw + secs[idx_node].offset, secs[idx_node].size, 0u };
        uint32_t ncnt = 0u;
        if (!br_u32_(&nr, &doc->root_node_idx) || !br_u32_(&nr, &ncnt)) goto fail;
        if (ncnt > LNVL_SEMA_MAX_NODES) { res = LNV_ERR_LIMIT_EXCEEDED; goto fail; }
        if (ncnt > secs[idx_node].size / 48u) goto fail;
        if (doc->root_node_idx != UINT32_MAX && doc->root_node_idx >= ncnt) goto fail;
        if (ncnt > 0u) {
            doc->nodes = (LnvlSemaNode *)lnv_alloc(alloc, (size_t)ncnt * sizeof(LnvlSemaNode), LNV_ALIGNOF(LnvlSemaNode));
            if (doc->nodes == NULL) { res = LNV_ERR_OUT_OF_MEMORY; goto fail; }
            doc->node_cap = ncnt;
            for (i = 0u; i < ncnt; i++) {
                LnvlSemaNode n;
                uint32_t cc = 0u, pc = 0u, ec = 0u;
                memset(&n, 0, sizeof(n));
                n.machine_idx = UINT32_MAX;
                if (!br_u8_(&nr, &n.kind) || !br_u8_(&nr, &n.has_when)
                    || !br_u8_(&nr, &n.when_is_bind) || !br_u8_(&nr, &n.reserved)
                    || !br_u32_(&nr, &n.parent_idx) || !br_u32_(&nr, &n.first_child_idx)
                    || !br_u32_(&nr, &n.next_sibling_idx) || !br_u32_(&nr, &n.child_count)
                    || !br_u32_(&nr, &n.sym_widget) || !br_u32_(&nr, &n.id_str)
                    || !br_u32_(&nr, &n.slot_name_str) || !br_u32_(&nr, &n.data_context_str)
                    || !br_u32_(&nr, &n.when_val_or_bcod) || !br_u32_(&nr, &n.repeat_items_bcod)
                    || !br_u32_(&nr, &n.repeat_key_str) || !br_u32_(&nr, &n.inline_style_idx)) goto fail;
                if (n.kind > LNVL_SNODE_COMPONENT_REF || n.has_when > 1u || n.when_is_bind > 1u || n.reserved != 0u) goto fail;
                if (!valid_str_idx_(doc, n.id_str) || !valid_str_idx_(doc, n.slot_name_str)
                    || !valid_str_idx_(doc, n.data_context_str) || !valid_str_idx_(doc, n.repeat_key_str)) goto fail;
                if (n.kind == LNVL_SNODE_WIDGET && n.sym_widget >= doc->sym_count) goto fail;
                if (n.kind == LNVL_SNODE_COMPONENT_REF && n.sym_widget >= doc->comp_count) goto fail;
                if (n.inline_style_idx != UINT32_MAX && n.inline_style_idx >= doc->style_count) goto fail;
                if (n.has_when && ((n.when_is_bind && n.when_val_or_bcod >= doc->bcod_count)
                                   || (!n.when_is_bind && n.when_val_or_bcod >= doc->val_count))) goto fail;
                if (n.repeat_items_bcod != UINT32_MAX && n.repeat_items_bcod >= doc->bcod_count) goto fail;

                if (!br_u32_(&nr, &cc) || cc > LNVL_SEMA_MAX_CLASSES) goto fail;
                n.class_start = doc->u32_count;
                n.class_count = cc;
                for (j = 0u; j < cc; j++) {
                    uint32_t cs = 0u, dummy = 0u;
                    if (!br_u32_(&nr, &cs) || !valid_str_idx_(doc, cs)) goto fail;
                    if (!sema_push_u32_(doc, cs, &dummy)) { res = LNV_ERR_OUT_OF_MEMORY; goto fail; }
                }
                if (!br_u32_(&nr, &pc) || pc > (nr.len - nr.pos) / 9u) goto fail;
                n.prop_start = doc->prop_assign_count;
                n.prop_count = pc;
                for (j = 0u; j < pc; j++) {
                    LnvlSemaPropAssign pa;
                    memset(&pa, 0, sizeof(pa));
                    if (!br_u32_(&nr, &pa.sym_prop) || !br_u8_(&nr, &pa.is_bind) || !br_u32_(&nr, &pa.val_or_bcod)) goto fail;
                    if (pa.sym_prop >= doc->sym_count || pa.is_bind > 1u) goto fail;
                    if (pa.is_bind ? (pa.val_or_bcod >= doc->bcod_count) : (pa.val_or_bcod >= doc->val_count)) goto fail;
                    if (n.kind == LNVL_SNODE_COMPONENT_REF) {
                        if (doc->syms[pa.sym_prop].kind != LNVL_SYM_PROP || doc->syms[pa.sym_prop].name_str == 0u) goto fail;
                        if (pa.is_bind != 0u && doc->bcods[pa.val_or_bcod].mode == LNVL_BIND_MODE_TWOWAY) {
                            const LnvlSemaBcod *twb = &doc->bcods[pa.val_or_bcod];
                            const uint8_t *bc_bytes = doc->bcod_bytes + twb->code_start;
                            if (twb->is_pure_path != 1u || twb->dep_count != 1u || twb->code_len != 4u ||
                                bc_bytes[0] != LNVL_OP_LOAD_PATH || bc_bytes[1] != 0u ||
                                bc_bytes[2] != 0u || bc_bytes[3] != LNVL_OP_RET) {
                                set_err_(out_err_buf, err_cap, "lnvlb: twoway component parameter must be a pure static path");
                                goto fail;
                            }
                        }
                    }
                    if (doc->prop_assign_count == doc->prop_assign_cap) {
                        uint32_t nc = doc->prop_assign_cap == 0u ? 32u : doc->prop_assign_cap * 2u;
                        LnvlSemaPropAssign *nb = (LnvlSemaPropAssign *)lnv_realloc(
                            alloc, doc->prop_assigns, (size_t)doc->prop_assign_cap * sizeof(LnvlSemaPropAssign),
                            (size_t)nc * sizeof(LnvlSemaPropAssign), LNV_ALIGNOF(LnvlSemaPropAssign));
                        if (nb == NULL) { res = LNV_ERR_OUT_OF_MEMORY; goto fail; }
                        doc->prop_assigns = nb; doc->prop_assign_cap = nc;
                    }
                    doc->prop_assigns[doc->prop_assign_count++] = pa;
                }
                if (!br_u32_(&nr, &ec) || ec > (nr.len - nr.pos) / 9u) goto fail;
                n.event_start = doc->event_assign_count;
                n.event_count = ec;
                for (j = 0u; j < ec; j++) {
                    LnvlSemaEventAssign ea;
                    if (!br_u32_(&nr, &ea.sym_event) || !br_u8_(&nr, &ea.is_cmd) || !br_u32_(&nr, &ea.target_str)) goto fail;
                    if (ea.sym_event >= doc->sym_count || ea.is_cmd > 1u || !valid_str_idx_(doc, ea.target_str)) goto fail;
                    if (doc->event_assign_count == doc->event_assign_cap) {
                        uint32_t nc = doc->event_assign_cap == 0u ? 16u : doc->event_assign_cap * 2u;
                        LnvlSemaEventAssign *nb = (LnvlSemaEventAssign *)lnv_realloc(
                            alloc, doc->event_assigns, (size_t)doc->event_assign_cap * sizeof(LnvlSemaEventAssign),
                            (size_t)nc * sizeof(LnvlSemaEventAssign), LNV_ALIGNOF(LnvlSemaEventAssign));
                        if (nb == NULL) { res = LNV_ERR_OUT_OF_MEMORY; goto fail; }
                        doc->event_assigns = nb; doc->event_assign_cap = nc;
                    }
                    doc->event_assigns[doc->event_assign_count++] = ea;
                }
                doc->nodes[doc->node_count++] = n;
            }
        }
        {
            bool dag_oom = false;
            if (!validate_node_dag_(doc, alloc, &dag_oom)) {
                if (dag_oom) {
                    res = LNV_ERR_OUT_OF_MEMORY;
                } else {
                    set_err_(out_err_buf, err_cap, "lnvlb: NODE tree cycle, broken link, root/child_count mismatch, or depth > 256");
                }
                goto fail;
            }
        }
    }

    if (idx_mach >= 0) {
        MachRd_ mr;
        if (machines_or_null == NULL) {
            set_err_(out_err_buf, err_cap, "the layout has a state machine: call lnv_layout_enable_machines(ui) once, before it is loaded");
            res = LNV_ERR_PRECONDITION;
            goto fail;
        }
        memset(&mr, 0, sizeof(mr));
        mr.R.data = raw + secs[idx_mach].offset;
        mr.R.len = secs[idx_mach].size;
        mr.doc = doc;
        mr.res = &res;
        if (!machines_or_null(&mr)) goto fail;
    }

    /* Cross-section index validation: VALP(NODE/TR) & COMP(template_root_node) */
    for (i = 0u; i < doc->val_count; i++) {
        if (doc->vals[i].kind == LNVL_VALP_NODE && doc->vals[i].u.node_idx >= doc->node_count) goto fail;
        if (doc->vals[i].kind == LNVL_VALP_TR) {
            for (j = 0u; j < doc->vals[i].u.tr.arg_count; j++) {
                const LnvlSemaTrArg *ta = &doc->tr_args[doc->vals[i].u.tr.arg_start + j];
                if (ta->is_bind ? (ta->index >= doc->bcod_count) : (ta->index >= doc->val_count)) goto fail;
            }
        }
    }
    for (i = 0u; i < doc->comp_count; i++) {
        /* Every compiled Component must have a valid template root node (KI-079). */
        if (doc->comps[i].template_root_node >= doc->node_count) goto fail;
    }
    {
        bool comp_oom = false;
        if (!validate_comp_dag_(doc, alloc, &comp_oom)) {
            if (comp_oom) {
                res = LNV_ERR_OUT_OF_MEMORY;
            } else {
                set_err_(out_err_buf, err_cap, "lnvlb: cyclic or overlapping Component reference graph");
            }
            goto fail;
        }
    }

    /* 8. Decode RESR (validate normalized res:// URIs) */
    if (idx_resr >= 0) {
        BinRd_ rr = { raw + secs[idx_resr].offset, secs[idx_resr].size, 0u };
        uint32_t cnt = 0u;
        if (!br_u32_(&rr, &cnt) || cnt > (secs[idx_resr].size / 4u)) goto fail;
        if (cnt > 0u) {
            doc->res_uris = (uint32_t *)lnv_alloc(alloc, (size_t)cnt * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
            if (doc->res_uris == NULL) { res = LNV_ERR_OUT_OF_MEMORY; goto fail; }
            doc->res_cap = cnt;
            for (i = 0u; i < cnt; i++) {
                uint32_t si = 0u;
                char rel[512];
                if (!br_u32_(&rr, &si) || !valid_str_idx_(doc, si)) goto fail;
                if (!lnvl_sema_validate_res_uri(doc->strings[si], doc->string_lens[si], rel, sizeof(rel))) {
                    set_err_(out_err_buf, err_cap, "lnvlb: invalid/unsafe res:// URI in RESR");
                    goto fail;
                }
                doc->res_uris[doc->res_count++] = si;
            }
        }
    }

    /* 9. Decode DBUG (optional) */
    if (idx_dbug >= 0) {
        BinRd_ dr = { raw + secs[idx_dbug].offset, secs[idx_dbug].size, 0u };
        uint32_t cnt = 0u;
        if (!br_u32_(&dr, &cnt) || cnt != doc->node_count) goto fail;
        for (i = 0u; i < cnt; i++) {
            LnvlSemaNode *n = &doc->nodes[i];
            if (!br_u32_(&dr, &n->src_file_str) || !br_u32_(&dr, &n->src_off)
                || !br_u32_(&dr, &n->src_len) || !br_u32_(&dr, &n->src_line) || !br_u32_(&dr, &n->src_col)) goto fail;
            if (!valid_str_idx_(doc, n->src_file_str)) goto fail;
        }
    }

    *out_doc = doc;
    return LNV_OK;

fail:
    lnvl_sema_doc_destroy(doc);
    if (out_err_buf != NULL && err_cap > 0u && out_err_buf[0] == '\0') {
        set_err_(out_err_buf, err_cap, "lnvlb: malformed or truncated binary section");
    }
    return res;
}
