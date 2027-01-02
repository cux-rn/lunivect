/*
 * Lunivect Layout Sema - semantic analyzer, uses static linker, model-schema check & lint pass
 * (T3-LAY-02, RFC-0015 §2-§4, §7).
 * SPDX-License-Identifier: MIT
 */
#include "lnvl_sema_internal.h"

/* ==== Diagnostics ============================================================================ */

static LnvlSemaDiagList *sema_diag_list_new_(const LnvAllocator *alloc)
{
    LnvlSemaDiagList *l = (LnvlSemaDiagList *)lnv_alloc(alloc, sizeof(*l), LNV_ALIGNOF(LnvlSemaDiagList));
    if (l != NULL) {
        memset(l, 0, sizeof(*l));
        l->alloc = alloc;
    }
    return l;
}

void lnvl_sema_diag_list_destroy(LnvlSemaDiagList *list)
{
    const LnvAllocator *al;
    if (list == NULL) return;
    al = list->alloc;
    if (list->items != NULL) {
        lnv_free(al, list->items, (size_t)list->cap * sizeof(LnvlSemaDiag), LNV_ALIGNOF(LnvlSemaDiag));
    }
    lnv_free(al, list, sizeof(*list), LNV_ALIGNOF(LnvlSemaDiagList));
}

static void sema_push_diag_list_(SemaCtx_ *S, LnvlSemaDiagList *l, const LnvlSemaDiag *d)
{
    if (l == NULL) return;
    if (d->severity == LNVL_SEMA_DIAG_ERROR) l->error_count++;
    else if (d->severity == LNVL_SEMA_DIAG_WARNING) l->warning_count++;
    if (l->count >= LNVL_MAX_DIAGNOSTICS) return;
    if (l->count == l->cap) {
        uint32_t nc = l->cap == 0u ? 16u : l->cap * 2u;
        LnvlSemaDiag *nb = (LnvlSemaDiag *)lnv_realloc(
            l->alloc, l->items, (size_t)l->cap * sizeof(LnvlSemaDiag),
            (size_t)nc * sizeof(LnvlSemaDiag), LNV_ALIGNOF(LnvlSemaDiag));
        if (nb == NULL) { S->oom = true; return; }
        l->items = nb;
        l->cap = nc;
    }
    l->items[l->count++] = *d;
}

static void sema_push_diag_raw_(SemaCtx_ *S, const LnvlSemaDiag *d)
{
    sema_push_diag_list_(S, S->diags, d);
}

void sema_diag_fix_(SemaCtx_ *S, const char *code, LnvlSemaSeverity sev, LnvlRange span,
                    const char *msg, const char *hint, LnvlRange fix_span, const char *fix_repl)
{
    LnvlSemaDiag d;
    memset(&d, 0, sizeof(d));
    snprintf(d.code, sizeof(d.code), "%s", code != NULL ? code : "LNVL3000");
    d.severity = sev;
    snprintf(d.file, sizeof(d.file), "%s", S->cur_file != NULL ? S->cur_file : "<memory>");
    d.offset = span.offset;
    d.length = span.length;
    if (S->cur_cst != NULL) {
        lnvl_cst_offset_to_line_col(S->cur_cst, span.offset, &d.start_line, &d.start_col);
        lnvl_cst_offset_to_line_col(S->cur_cst, span.offset + span.length, &d.end_line, &d.end_col);
    } else {
        d.start_line = d.start_col = d.end_line = d.end_col = 1u;
    }
    snprintf(d.message, sizeof(d.message), "%s", msg != NULL ? msg : "");
    if (hint != NULL && hint[0] != '\0') {
        snprintf(d.hint, sizeof(d.hint), "%s", hint);
    }
    if (fix_repl != NULL) {
        d.has_fix = true;
        d.fix_offset = fix_span.offset;
        d.fix_length = fix_span.length;
        snprintf(d.fix_replacement, sizeof(d.fix_replacement), "%s", fix_repl);
    }
    sema_push_diag_raw_(S, &d);
}

void sema_diag_(SemaCtx_ *S, const char *code, LnvlSemaSeverity sev, LnvlRange span,
                const char *msg, const char *hint)
{
    sema_diag_fix_(S, code, sev, span, msg, hint, lnvl_range_make_(0u, 0u), NULL);
}

/* ==== SemaDoc Pool Allocation & String Interning ============================================= */

static uint64_t fnv1a_bytes_(const char *s, size_t len)
{
    uint64_t h = 0xCBF29CE484222325ULL;
    size_t i;
    for (i = 0u; i < len; i++) {
        h ^= (unsigned char)s[i];
        h *= 0x100000001B3ULL;
    }
    return h;
}

LnvlSemaDoc *lnvl_sema_doc_new_(const LnvAllocator *alloc)
{
    LnvlSemaDoc *doc = (LnvlSemaDoc *)lnv_alloc(alloc, sizeof(*doc), LNV_ALIGNOF(LnvlSemaDoc));
    uint32_t empty_idx = 0u;
    if (doc == NULL) return NULL;
    memset(doc, 0, sizeof(*doc));
    doc->alloc = alloc;
    doc->root_node_idx = UINT32_MAX;
    doc->has_debug = true;
    if (!lnvl_sema_doc_intern_str_(doc, "", 0u, &empty_idx)) {
        lnvl_sema_doc_destroy(doc);
        return NULL;
    }
    return doc;
}

bool lnvl_sema_doc_intern_str_(LnvlSemaDoc *doc, const char *s, size_t len, uint32_t *out_idx)
{
    char *cp;
    if (doc->string_count == doc->string_cap) {
        uint32_t nc = doc->string_cap == 0u ? 32u : doc->string_cap * 2u;
        size_t old_s_bytes = (size_t)doc->string_cap * sizeof(char *);
        size_t new_s_bytes = (size_t)nc * sizeof(char *);
        size_t old_l_bytes = (size_t)doc->string_cap * sizeof(uint32_t);
        size_t new_l_bytes = (size_t)nc * sizeof(uint32_t);
        char **ns = (char **)lnv_alloc(doc->alloc, new_s_bytes, LNV_ALIGNOF(char *));
        uint32_t *nl = (uint32_t *)lnv_alloc(doc->alloc, new_l_bytes, LNV_ALIGNOF(uint32_t));
        if (ns == NULL || nl == NULL) {
            if (ns != NULL) lnv_free(doc->alloc, ns, new_s_bytes, LNV_ALIGNOF(char *));
            if (nl != NULL) lnv_free(doc->alloc, nl, new_l_bytes, LNV_ALIGNOF(uint32_t));
            return false;
        }
        if (doc->string_count > 0u) {
            memcpy(ns, doc->strings, (size_t)doc->string_count * sizeof(char *));
            memcpy(nl, doc->string_lens, (size_t)doc->string_count * sizeof(uint32_t));
        }
        if (doc->strings != NULL) lnv_free(doc->alloc, doc->strings, old_s_bytes, LNV_ALIGNOF(char *));
        if (doc->string_lens != NULL) lnv_free(doc->alloc, doc->string_lens, old_l_bytes, LNV_ALIGNOF(uint32_t));
        doc->strings = ns;
        doc->string_lens = nl;
        doc->string_cap = nc;
    }
    cp = (char *)lnv_alloc(doc->alloc, len + 1u, 1u);
    if (cp == NULL) return false;
    if (len > 0u) memcpy(cp, s, len);
    cp[len] = '\0';
    doc->strings[doc->string_count] = cp;
    doc->string_lens[doc->string_count] = (uint32_t)len;
    *out_idx = doc->string_count++;
    return true;
}

static bool sema_str_hash_grow_(SemaCtx_ *S)
{
    uint32_t nc = S->str_hash.cap == 0u ? 128u : S->str_hash.cap * 2u;
    uint32_t *nb = (uint32_t *)lnv_alloc(S->alloc, (size_t)nc * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    uint32_t i, mask = nc - 1u;
    if (nb == NULL) { S->oom = true; return false; }
    memset(nb, 0, (size_t)nc * sizeof(uint32_t));
    for (i = 0u; i < S->doc->string_count; i++) {
        uint64_t h = fnv1a_bytes_(S->doc->strings[i], S->doc->string_lens[i]);
        uint32_t slot = (uint32_t)(h & mask);
        while (nb[slot] != 0u) slot = (slot + 1u) & mask;
        nb[slot] = i + 1u;
    }
    if (S->str_hash.buckets != NULL) {
        lnv_free(S->alloc, S->str_hash.buckets, (size_t)S->str_hash.cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    S->str_hash.buckets = nb;
    S->str_hash.cap = nc;
    return true;
}

bool sema_intern_(SemaCtx_ *S, const char *s, size_t len, uint32_t *out_idx)
{
    uint64_t h;
    uint32_t mask, slot;
    if (len == 0u) { *out_idx = 0u; return true; }
    if (S->str_hash.cap == 0u || (S->doc->string_count + 1u) * 2u >= S->str_hash.cap) {
        if (!sema_str_hash_grow_(S)) return false;
    }
    h = fnv1a_bytes_(s, len);
    mask = S->str_hash.cap - 1u;
    slot = (uint32_t)(h & mask);
    while (S->str_hash.buckets[slot] != 0u) {
        uint32_t idx = S->str_hash.buckets[slot] - 1u;
        if (S->doc->string_lens[idx] == len && memcmp(S->doc->strings[idx], s, len) == 0) {
            *out_idx = idx;
            return true;
        }
        slot = (slot + 1u) & mask;
    }
    if (!lnvl_sema_doc_intern_str_(S->doc, s, len, out_idx)) {
        S->oom = true;
        return false;
    }
    S->str_hash.buckets[slot] = *out_idx + 1u;
    return true;
}

static uint32_t sema_sym_key_hash_(uint8_t kind, uint32_t name_str, uint8_t vtype, uint8_t is_attached)
{
    uint32_t h = name_str * 2654435761u;
    h ^= ((uint32_t)kind << 16) | ((uint32_t)vtype << 8) | (uint32_t)is_attached;
    h ^= h >> 16;
    h *= 0x7FEB352Du;
    h ^= h >> 15;
    return h;
}

static bool sema_sym_hash_grow_(SemaCtx_ *S)
{
    uint32_t nc = S->sym_hash.cap == 0u ? 128u : S->sym_hash.cap * 2u;
    uint32_t *nb = (uint32_t *)lnv_alloc(S->alloc, (size_t)nc * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    uint32_t i, mask = nc - 1u;
    if (nb == NULL) { S->oom = true; return false; }
    memset(nb, 0, (size_t)nc * sizeof(uint32_t));
    for (i = 0u; i < S->doc->sym_count; i++) {
        const LnvlSemaSym *sy = &S->doc->syms[i];
        uint32_t slot = sema_sym_key_hash_(sy->kind, sy->name_str, sy->vtype, sy->is_attached) & mask;
        while (nb[slot] != 0u) slot = (slot + 1u) & mask;
        nb[slot] = i + 1u;
    }
    if (S->sym_hash.buckets != NULL) {
        lnv_free(S->alloc, S->sym_hash.buckets, (size_t)S->sym_hash.cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    S->sym_hash.buckets = nb;
    S->sym_hash.cap = nc;
    return true;
}

bool sema_intern_sym_(SemaCtx_ *S, LnvlSymKind kind, const char *name, size_t len,
                      uint8_t vtype, bool is_attached, uint32_t *out_sym)
{
    uint32_t sidx = 0u, mask, slot;
    uint8_t att = is_attached ? 1u : 0u;
    if (!sema_intern_(S, name, len, &sidx)) return false;
    if (S->sym_hash.cap == 0u || (S->doc->sym_count + 1u) * 2u >= S->sym_hash.cap) {
        if (!sema_sym_hash_grow_(S)) return false;
    }
    mask = S->sym_hash.cap - 1u;
    slot = sema_sym_key_hash_(kind, sidx, vtype, att) & mask;
    while (S->sym_hash.buckets[slot] != 0u) {
        uint32_t idx = S->sym_hash.buckets[slot] - 1u;
        const LnvlSemaSym *sy = &S->doc->syms[idx];
        if (sy->kind == kind && sy->name_str == sidx && sy->vtype == vtype && sy->is_attached == att) {
            *out_sym = idx;
            return true;
        }
        slot = (slot + 1u) & mask;
    }
    if (S->doc->sym_count == S->doc->sym_cap) {
        uint32_t nc = S->doc->sym_cap == 0u ? 32u : S->doc->sym_cap * 2u;
        LnvlSemaSym *nb = (LnvlSemaSym *)lnv_realloc(S->alloc, S->doc->syms,
                                                     (size_t)S->doc->sym_cap * sizeof(LnvlSemaSym),
                                                     (size_t)nc * sizeof(LnvlSemaSym), LNV_ALIGNOF(LnvlSemaSym));
        if (nb == NULL) { S->oom = true; return false; }
        S->doc->syms = nb;
        S->doc->sym_cap = nc;
    }
    {
        LnvlSemaSym sy;
        sy.kind = kind;
        sy.vtype = vtype;
        sy.is_attached = att;
        sy.reserved = 0u;
        sy.name_str = sidx;
        *out_sym = S->doc->sym_count;
        S->doc->syms[S->doc->sym_count++] = sy;
        S->sym_hash.buckets[slot] = *out_sym + 1u;
    }
    return true;
}

bool sema_add_res_(SemaCtx_ *S, const char *uri, size_t len, uint32_t *out_str_idx)
{
    uint32_t sidx = 0u, i;
    if (!sema_intern_(S, uri, len, &sidx)) return false;
    *out_str_idx = sidx;
    for (i = 0u; i < S->doc->res_count; i++) {
        if (S->doc->res_uris[i] == sidx) return true;
    }
    if (S->doc->res_count == S->doc->res_cap) {
        uint32_t nc = S->doc->res_cap == 0u ? 8u : S->doc->res_cap * 2u;
        uint32_t *nb = (uint32_t *)lnv_realloc(S->alloc, S->doc->res_uris,
                                               (size_t)S->doc->res_cap * sizeof(uint32_t),
                                               (size_t)nc * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
        if (nb == NULL) { S->oom = true; return false; }
        S->doc->res_uris = nb;
        S->doc->res_cap = nc;
    }
    S->doc->res_uris[S->doc->res_count++] = sidx;
    return true;
}

bool sema_push_u32_(LnvlSemaDoc *doc, uint32_t v, uint32_t *out_pos)
{
    if (doc->u32_count == doc->u32_cap) {
        uint32_t nc = doc->u32_cap == 0u ? 32u : doc->u32_cap * 2u;
        uint32_t *nb = (uint32_t *)lnv_realloc(doc->alloc, doc->u32_pool,
                                               (size_t)doc->u32_cap * sizeof(uint32_t),
                                               (size_t)nc * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
        if (nb == NULL) return false;
        doc->u32_pool = nb;
        doc->u32_cap = nc;
    }
    *out_pos = doc->u32_count;
    doc->u32_pool[doc->u32_count++] = v;
    return true;
}

bool sema_push_val_(LnvlSemaDoc *doc, const LnvlSemaVal *v, uint32_t *out_idx)
{
    if (doc->val_count == doc->val_cap) {
        uint32_t nc = doc->val_cap == 0u ? 32u : doc->val_cap * 2u;
        LnvlSemaVal *nb = (LnvlSemaVal *)lnv_realloc(doc->alloc, doc->vals,
                                                     (size_t)doc->val_cap * sizeof(LnvlSemaVal),
                                                     (size_t)nc * sizeof(LnvlSemaVal), LNV_ALIGNOF(LnvlSemaVal));
        if (nb == NULL) return false;
        doc->vals = nb;
        doc->val_cap = nc;
    }
    *out_idx = doc->val_count;
    doc->vals[doc->val_count++] = *v;
    return true;
}

bool sema_push_grad_stop_(LnvlSemaDoc *doc, const LnvlSemaGradStop *st)
{
    if (doc->grad_stop_count == doc->grad_stop_cap) {
        uint32_t nc = doc->grad_stop_cap == 0u ? 16u : doc->grad_stop_cap * 2u;
        LnvlSemaGradStop *nb = (LnvlSemaGradStop *)lnv_realloc(
            doc->alloc, doc->grad_stops, (size_t)doc->grad_stop_cap * sizeof(LnvlSemaGradStop),
            (size_t)nc * sizeof(LnvlSemaGradStop), LNV_ALIGNOF(LnvlSemaGradStop));
        if (nb == NULL) return false;
        doc->grad_stops = nb;
        doc->grad_stop_cap = nc;
    }
    doc->grad_stops[doc->grad_stop_count++] = *st;
    return true;
}

bool sema_push_wide_stop_(LnvlSemaDoc *doc, const LnvlSemaWideStop *st)
{
    if (doc->wide_stop_count == doc->wide_stop_cap) {
        uint32_t nc = doc->wide_stop_cap == 0u ? 16u : doc->wide_stop_cap * 2u;
        LnvlSemaWideStop *nb = (LnvlSemaWideStop *)lnv_realloc(
            doc->alloc, doc->wide_stops, (size_t)doc->wide_stop_cap * sizeof(LnvlSemaWideStop),
            (size_t)nc * sizeof(LnvlSemaWideStop), LNV_ALIGNOF(LnvlSemaWideStop));
        if (nb == NULL) return false;
        doc->wide_stops = nb;
        doc->wide_stop_cap = nc;
    }
    doc->wide_stops[doc->wide_stop_count++] = *st;
    return true;
}

bool sema_push_track_(LnvlSemaDoc *doc, const LnvlSemaTrack *tr)
{
    if (doc->track_count == doc->track_cap) {
        uint32_t nc = doc->track_cap == 0u ? 16u : doc->track_cap * 2u;
        LnvlSemaTrack *nb = (LnvlSemaTrack *)lnv_realloc(
            doc->alloc, doc->tracks, (size_t)doc->track_cap * sizeof(LnvlSemaTrack),
            (size_t)nc * sizeof(LnvlSemaTrack), LNV_ALIGNOF(LnvlSemaTrack));
        if (nb == NULL) return false;
        doc->tracks = nb;
        doc->track_cap = nc;
    }
    doc->tracks[doc->track_count++] = *tr;
    return true;
}

bool sema_push_effect_(LnvlSemaDoc *doc, const LnvlSemaEffect *e)
{
    if (doc->effect_count == doc->effect_cap) {
        uint32_t nc = doc->effect_cap == 0u ? 8u : doc->effect_cap * 2u;
        LnvlSemaEffect *nb = (LnvlSemaEffect *)lnv_realloc(
            doc->alloc, doc->effects, (size_t)doc->effect_cap * sizeof(LnvlSemaEffect),
            (size_t)nc * sizeof(LnvlSemaEffect), LNV_ALIGNOF(LnvlSemaEffect));
        if (nb == NULL) return false;
        doc->effects = nb;
        doc->effect_cap = nc;
    }
    doc->effects[doc->effect_count++] = *e;
    return true;
}

bool sema_push_tr_arg_(LnvlSemaDoc *doc, const LnvlSemaTrArg *ta)
{
    if (doc->tr_arg_count == doc->tr_arg_cap) {
        uint32_t nc = doc->tr_arg_cap == 0u ? 16u : doc->tr_arg_cap * 2u;
        LnvlSemaTrArg *nb = (LnvlSemaTrArg *)lnv_realloc(
            doc->alloc, doc->tr_args, (size_t)doc->tr_arg_cap * sizeof(LnvlSemaTrArg),
            (size_t)nc * sizeof(LnvlSemaTrArg), LNV_ALIGNOF(LnvlSemaTrArg));
        if (nb == NULL) return false;
        doc->tr_args = nb;
        doc->tr_arg_cap = nc;
    }
    doc->tr_args[doc->tr_arg_count++] = *ta;
    return true;
}

bool sema_push_bcod_(SemaCtx_ *S, const LnvlBindProg *prog, LnvlBindMode mode,
                     bool has_fallback, uint32_t fallback_val, uint32_t *out_idx)
{
    LnvlSemaDoc *doc = S->doc;
    LnvlSemaBcod b;
    uint32_t i;
    memset(&b, 0, sizeof(b));
    b.mode = mode;
    b.has_fallback = has_fallback ? 1u : 0u;
    b.is_pure_path = prog->is_pure_path ? 1u : 0u;
    b.flags = (uint8_t)((prog->uses_repeat_item ? 1u : 0u) | (prog->uses_repeat_index ? 2u : 0u));
    b.max_stack = prog->max_stack;
    b.fallback_val_idx = fallback_val;
    b.param_mask = lnvl_bind_param_mask(prog->code, prog->code_len);

    /* Append bytecode bytes */
    b.code_start = doc->bcod_byte_count;
    b.code_len = prog->code_len;
    if (doc->bcod_byte_count + prog->code_len > doc->bcod_byte_cap) {
        uint32_t nc = doc->bcod_byte_cap == 0u ? 256u : doc->bcod_byte_cap * 2u;
        uint8_t *nb;
        while (nc < doc->bcod_byte_count + prog->code_len) nc *= 2u;
        nb = (uint8_t *)lnv_realloc(doc->alloc, doc->bcod_bytes, doc->bcod_byte_cap, nc, 1u);
        if (nb == NULL) { S->oom = true; return false; }
        doc->bcod_bytes = nb;
        doc->bcod_byte_cap = nc;
    }
    memcpy(doc->bcod_bytes + doc->bcod_byte_count, prog->code, prog->code_len);
    doc->bcod_byte_count += prog->code_len;

    /* Append i64 constants */
    b.i64_start = doc->bcod_i64_count;
    b.i64_count = prog->i64_count;
    if (prog->i64_count > 0u) {
        if (doc->bcod_i64_count + prog->i64_count > doc->bcod_i64_cap) {
            uint32_t nc = doc->bcod_i64_cap == 0u ? 16u : doc->bcod_i64_cap * 2u;
            int64_t *nb;
            while (nc < doc->bcod_i64_count + prog->i64_count) nc *= 2u;
            nb = (int64_t *)lnv_realloc(doc->alloc, doc->bcod_i64s,
                                        (size_t)doc->bcod_i64_cap * sizeof(int64_t),
                                        (size_t)nc * sizeof(int64_t), LNV_ALIGNOF(int64_t));
            if (nb == NULL) { S->oom = true; return false; }
            doc->bcod_i64s = nb;
            doc->bcod_i64_cap = nc;
        }
        memcpy(doc->bcod_i64s + doc->bcod_i64_count, prog->i64_consts, (size_t)prog->i64_count * sizeof(int64_t));
        doc->bcod_i64_count += prog->i64_count;
    }

    /* Append f64 constants */
    b.f64_start = doc->bcod_f64_count;
    b.f64_count = prog->f64_count;
    if (prog->f64_count > 0u) {
        if (doc->bcod_f64_count + prog->f64_count > doc->bcod_f64_cap) {
            uint32_t nc = doc->bcod_f64_cap == 0u ? 16u : doc->bcod_f64_cap * 2u;
            double *nb;
            while (nc < doc->bcod_f64_count + prog->f64_count) nc *= 2u;
            nb = (double *)lnv_realloc(doc->alloc, doc->bcod_f64s,
                                       (size_t)doc->bcod_f64_cap * sizeof(double),
                                       (size_t)nc * sizeof(double), LNV_ALIGNOF(double));
            if (nb == NULL) { S->oom = true; return false; }
            doc->bcod_f64s = nb;
            doc->bcod_f64_cap = nc;
        }
        memcpy(doc->bcod_f64s + doc->bcod_f64_count, prog->f64_consts, (size_t)prog->f64_count * sizeof(double));
        doc->bcod_f64_count += prog->f64_count;
    }

    /* Intern str constants into doc->strings and record in u32_pool */
    b.str_start = doc->u32_count;
    b.str_count = prog->str_count;
    for (i = 0u; i < prog->str_count; i++) {
        uint32_t sidx = 0u, dummy = 0u;
        if (!sema_intern_(S, prog->str_consts[i], prog->str_lens[i], &sidx)) return false;
        if (!sema_push_u32_(doc, sidx, &dummy)) { S->oom = true; return false; }
    }

    /* Intern dep paths into doc->strings and record in u32_pool */
    b.dep_start = doc->u32_count;
    b.dep_count = prog->dep_count;
    for (i = 0u; i < prog->dep_count; i++) {
        uint32_t sidx = 0u, dummy = 0u;
        if (!sema_intern_(S, prog->dep_paths[i], strlen(prog->dep_paths[i]), &sidx)) return false;
        if (!sema_push_u32_(doc, sidx, &dummy)) { S->oom = true; return false; }
    }

    if (doc->bcod_count == doc->bcod_cap) {
        uint32_t nc = doc->bcod_cap == 0u ? 16u : doc->bcod_cap * 2u;
        LnvlSemaBcod *nb = (LnvlSemaBcod *)lnv_realloc(doc->alloc, doc->bcods,
                                                       (size_t)doc->bcod_cap * sizeof(LnvlSemaBcod),
                                                       (size_t)nc * sizeof(LnvlSemaBcod), LNV_ALIGNOF(LnvlSemaBcod));
        if (nb == NULL) { S->oom = true; return false; }
        doc->bcods = nb;
        doc->bcod_cap = nc;
    }
    *out_idx = doc->bcod_count;
    doc->bcods[doc->bcod_count++] = b;
    return true;
}

void lnvl_sema_doc_destroy(LnvlSemaDoc *doc)
{
    const LnvAllocator *al;
    uint32_t i;
    if (doc == NULL) return;
    al = doc->alloc;
    if (doc->strings != NULL) {
        for (i = 0u; i < doc->string_count; i++) {
            if (doc->strings[i] != NULL) lnv_free(al, doc->strings[i], (size_t)doc->string_lens[i] + 1u, 1u);
        }
        lnv_free(al, doc->strings, (size_t)doc->string_cap * sizeof(char *), LNV_ALIGNOF(char *));
    }
    if (doc->string_lens != NULL) lnv_free(al, doc->string_lens, (size_t)doc->string_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    if (doc->u32_pool != NULL) lnv_free(al, doc->u32_pool, (size_t)doc->u32_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    if (doc->syms != NULL) lnv_free(al, doc->syms, (size_t)doc->sym_cap * sizeof(LnvlSemaSym), LNV_ALIGNOF(LnvlSemaSym));
    if (doc->vals != NULL) lnv_free(al, doc->vals, (size_t)doc->val_cap * sizeof(LnvlSemaVal), LNV_ALIGNOF(LnvlSemaVal));
    if (doc->grad_stops != NULL) lnv_free(al, doc->grad_stops, (size_t)doc->grad_stop_cap * sizeof(LnvlSemaGradStop), LNV_ALIGNOF(LnvlSemaGradStop));
    if (doc->wide_stops != NULL) lnv_free(al, doc->wide_stops, (size_t)doc->wide_stop_cap * sizeof(LnvlSemaWideStop), LNV_ALIGNOF(LnvlSemaWideStop));
    if (doc->tracks != NULL) lnv_free(al, doc->tracks, (size_t)doc->track_cap * sizeof(LnvlSemaTrack), LNV_ALIGNOF(LnvlSemaTrack));
    if (doc->effects != NULL) lnv_free(al, doc->effects, (size_t)doc->effect_cap * sizeof(LnvlSemaEffect), LNV_ALIGNOF(LnvlSemaEffect));
    if (doc->ui_effects != NULL) lnv_free(al, doc->ui_effects, doc->ui_effects_bytes, 16u);
    if (doc->tr_args != NULL) lnv_free(al, doc->tr_args, (size_t)doc->tr_arg_cap * sizeof(LnvlSemaTrArg), LNV_ALIGNOF(LnvlSemaTrArg));
    if (doc->bcods != NULL) lnv_free(al, doc->bcods, (size_t)doc->bcod_cap * sizeof(LnvlSemaBcod), LNV_ALIGNOF(LnvlSemaBcod));
    if (doc->bcod_bytes != NULL) lnv_free(al, doc->bcod_bytes, doc->bcod_byte_cap, 1u);
    if (doc->bcod_i64s != NULL) lnv_free(al, doc->bcod_i64s, (size_t)doc->bcod_i64_cap * sizeof(int64_t), LNV_ALIGNOF(int64_t));
    if (doc->bcod_f64s != NULL) lnv_free(al, doc->bcod_f64s, (size_t)doc->bcod_f64_cap * sizeof(double), LNV_ALIGNOF(double));
    if (doc->nodes != NULL) lnv_free(al, doc->nodes, (size_t)doc->node_cap * sizeof(LnvlSemaNode), LNV_ALIGNOF(LnvlSemaNode));
    if (doc->prop_assigns != NULL) lnv_free(al, doc->prop_assigns, (size_t)doc->prop_assign_cap * sizeof(LnvlSemaPropAssign), LNV_ALIGNOF(LnvlSemaPropAssign));
    if (doc->event_assigns != NULL) lnv_free(al, doc->event_assigns, (size_t)doc->event_assign_cap * sizeof(LnvlSemaEventAssign), LNV_ALIGNOF(LnvlSemaEventAssign));
    if (doc->comps != NULL) lnv_free(al, doc->comps, (size_t)doc->comp_cap * sizeof(LnvlSemaComp), LNV_ALIGNOF(LnvlSemaComp));
    if (doc->comp_params != NULL) lnv_free(al, doc->comp_params, (size_t)doc->comp_param_cap * sizeof(LnvlSemaCompParam), LNV_ALIGNOF(LnvlSemaCompParam));
    if (doc->styles != NULL) lnv_free(al, doc->styles, (size_t)doc->style_cap * sizeof(LnvlSemaStyleBlock), LNV_ALIGNOF(LnvlSemaStyleBlock));
    if (doc->theme_tokens != NULL) lnv_free(al, doc->theme_tokens, (size_t)doc->theme_token_cap * sizeof(LnvlSemaThemeToken), LNV_ALIGNOF(LnvlSemaThemeToken));
    if (doc->style_rules != NULL) lnv_free(al, doc->style_rules, (size_t)doc->style_rule_cap * sizeof(LnvlSemaStyleRule), LNV_ALIGNOF(LnvlSemaStyleRule));
    if (doc->style_setters != NULL) lnv_free(al, doc->style_setters, (size_t)doc->style_setter_cap * sizeof(LnvlSemaStyleSetter), LNV_ALIGNOF(LnvlSemaStyleSetter));
    if (doc->style_transitions != NULL) lnv_free(al, doc->style_transitions, (size_t)doc->style_transition_cap * sizeof(LnvlSemaTransition), LNV_ALIGNOF(LnvlSemaTransition));
    if (doc->machines != NULL) lnv_free(al, doc->machines, (size_t)doc->machine_cap * sizeof(LnvlSemaMachine), LNV_ALIGNOF(LnvlSemaMachine));
    if (doc->mach_states != NULL) lnv_free(al, doc->mach_states, (size_t)doc->mach_state_cap * sizeof(LnvlSemaMachState), LNV_ALIGNOF(LnvlSemaMachState));
    if (doc->mach_sets != NULL) lnv_free(al, doc->mach_sets, (size_t)doc->mach_set_cap * sizeof(LnvlSemaMachSet), LNV_ALIGNOF(LnvlSemaMachSet));
    if (doc->mach_plays != NULL) lnv_free(al, doc->mach_plays, (size_t)doc->mach_play_cap * sizeof(LnvlSemaMachPlay), LNV_ALIGNOF(LnvlSemaMachPlay));
    if (doc->mach_keys != NULL) lnv_free(al, doc->mach_keys, (size_t)doc->mach_key_cap * sizeof(LnvlSemaMachKey), LNV_ALIGNOF(LnvlSemaMachKey));
    if (doc->mach_gos != NULL) lnv_free(al, doc->mach_gos, (size_t)doc->mach_go_cap * sizeof(LnvlSemaMachGo), LNV_ALIGNOF(LnvlSemaMachGo));
    if (doc->mach_inputs != NULL) lnv_free(al, doc->mach_inputs, (size_t)doc->mach_input_cap * sizeof(LnvlSemaMachInput), LNV_ALIGNOF(LnvlSemaMachInput));
    if (doc->mach_part_timings != NULL) {
        lnv_free(al, doc->mach_part_timings, (size_t)doc->mach_part_timing_cap * sizeof(LnvlSemaMachPartTiming), LNV_ALIGNOF(LnvlSemaMachPartTiming));
    }
    if (doc->res_uris != NULL) lnv_free(al, doc->res_uris, (size_t)doc->res_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    lnv_free(al, doc, sizeof(*doc), LNV_ALIGNOF(LnvlSemaDoc));
}

/* ==== Schema Lookups & Resource URI Validation =============================================== */

bool lnvl_sema_validate_res_uri(const char *uri, size_t uri_len, char *out_rel_path, size_t rel_cap)
{
    size_t out_len = 0u;
    if (uri == NULL || uri_len < 7u || memcmp(uri, "res://", 6) != 0) return false;
    /* Reject explicit '..' or backslash traversal before and via lnv_res_uri_to_path. */
    if (memchr(uri, '\\', uri_len) != NULL) return false;
    if (lnv_res_uri_to_path(uri, uri_len, out_rel_path, rel_cap, &out_len) != LNV_OK) return false;
    return out_len > 0u;
}

int32_t sema_find_widget_(const LnvlSchemaTable *sc, const char *name, size_t len)
{
    uint32_t i;
    if (len == 0u) return -1;
    for (i = 0u; i < sc->widget_count; i++) {
        const char *wn = sc->widgets[i].name;
        if (wn[0] == name[0] && strlen(wn) == len && memcmp(wn, name, len) == 0) {
            return (int32_t)i;
        }
    }
    return -1;
}

int32_t sema_find_prop_for_widget_(const LnvlSchemaTable *sc, int32_t widx, const char *name, size_t len)
{
    int32_t cur = widx;
    if (len == 0u) return -1;
    while (cur >= 0 && (uint32_t)cur < sc->widget_count) {
        const LnvlSchemaWidget *w = &sc->widgets[cur];
        uint32_t i;
        for (i = 0u; i < w->own_prop_count; i++) {
            const LnvlSchemaProp *p = &sc->props[w->own_prop_start + i];
            if ((p->flags & LNVL_PROP_FLAG_ATTACHED) != 0u) continue;
            if (p->name[0] == name[0] && strlen(p->name) == len && memcmp(p->name, name, len) == 0) {
                return (int32_t)(w->own_prop_start + i);
            }
        }
        cur = w->base_idx;
    }
    if (widx >= 0) {
        const LnvlSchemaProp *p = lnvl_schema_find_prop_any(sc, name, len);
        if (p != NULL && lnvl_schema_prop_is_for_all(sc, p)) return (int32_t)(p - sc->props);
    }
    return -1;
}

int32_t sema_find_attached_prop_(const LnvlSchemaTable *sc, const char *name, size_t len)
{
    uint32_t i;
    for (i = 0u; i < sc->prop_count; i++) {
        const LnvlSchemaProp *p = &sc->props[i];
        if ((p->flags & LNVL_PROP_FLAG_ATTACHED) == 0u) continue;
        if (strlen(p->name) == len && memcmp(p->name, name, len) == 0) return (int32_t)i;
    }
    return -1;
}

int32_t sema_find_event_for_widget_(const LnvlSchemaTable *sc, int32_t widx, const char *name, size_t len)
{
    int32_t cur = widx;
    while (cur >= 0 && (uint32_t)cur < sc->widget_count) {
        const LnvlSchemaWidget *w = &sc->widgets[cur];
        uint32_t i;
        for (i = 0u; i < w->own_event_count; i++) {
            const LnvlSchemaEvent *ev = &sc->events[w->own_event_start + i];
            if (strlen(ev->name) == len && memcmp(ev->name, name, len) == 0) {
                return (int32_t)(w->own_event_start + i);
            }
        }
        cur = w->base_idx;
    }
    return -1;
}

int32_t sema_find_token_(const SemaCtx_ *S, const char *name, size_t len, uint8_t *out_vtype)
{
    uint32_t i;
    /* Check custom Theme tokens defined in doc / imported uses first. */
    for (i = 0u; i < S->doc->theme_token_count; i++) {
        const LnvlSemaThemeToken *tk = &S->doc->theme_tokens[i];
        if (S->doc->string_lens[tk->name_str] == len
            && memcmp(S->doc->strings[tk->name_str], name, len) == 0) {
            if (out_vtype != NULL) *out_vtype = tk->vtype;
            return (int32_t)i;
        }
    }
    /* Built-in schema tokens */
    for (i = 0u; i < S->schema->token_count; i++) {
        if (strlen(S->schema->tokens[i].name) == len
            && memcmp(S->schema->tokens[i].name, name, len) == 0) {
            if (out_vtype != NULL) *out_vtype = S->schema->tokens[i].value_type;
            return (int32_t)i;
        }
    }
    return -1;
}

int32_t sema_find_comp_(const SemaCtx_ *S, const char *name, size_t len)
{
    uint32_t i;
    for (i = 0u; i < S->doc->comp_count; i++) {
        uint32_t si = S->doc->comps[i].name_str;
        if (S->doc->string_lens[si] == len && memcmp(S->doc->strings[si], name, len) == 0) {
            return (int32_t)i;
        }
    }
    return -1;
}

/* ==== Model Schema Matching (LNVL4005) ======================================================= */

/* Match concrete path like "tracks[3].name" against pattern "tracks[].name" or exact "tracks[3].name". */
static bool sema_path_matches_pattern_(const char *path, const char *pat)
{
    const char *p = path;
    const char *q = pat;
    while (*p != '\0' && *q != '\0') {
        if (*q == '[' && q[1] == ']') {
            if (*p != '[') return false;
            p++;
            while (*p >= '0' && *p <= '9') p++;
            if (*p != ']') return false;
            p++;
            q += 2;
        } else {
            if (*p != *q) return false;
            p++; q++;
        }
    }
    return *p == '\0' && *q == '\0';
}

void sema_check_model_schema_(SemaCtx_ *S, const LnvlBindProg *prog, uint8_t expected_vtype, LnvlRange span)
{
    uint32_t i, j;
    if (S->opts == NULL || S->opts->model_schema == NULL || S->opts->model_schema_count == 0u) return;
    for (i = 0u; i < prog->dep_count; i++) {
        const char *dep = prog->dep_paths[i];
        bool matched = false;
        uint8_t found_vtype = LNVL_VTYPE_NONE;
        /* Inside Repeat, `item.foo` maps conceptually to `<items_path>[].foo` */
        if (strncmp(dep, "item.", 5) == 0 || strcmp(dep, "item") == 0) {
            continue;
        }
        for (j = 0u; j < S->opts->model_schema_count; j++) {
            if (sema_path_matches_pattern_(dep, S->opts->model_schema[j].path_pattern)) {
                matched = true;
                found_vtype = S->opts->model_schema[j].vtype;
                break;
            }
        }
        if (!matched) {
            char msg[224];
            snprintf(msg, sizeof(msg), "binding path '%s' is not declared in --model-schema", dep);
            sema_diag_(S, "LNVL4005", LNVL_SEMA_DIAG_ERROR, span, msg, NULL);
        } else if (prog->is_pure_path && expected_vtype != LNVL_VTYPE_NONE && found_vtype != LNVL_VTYPE_NONE
                   && found_vtype != expected_vtype
                   && !(found_vtype == LNVL_VTYPE_INT32 && expected_vtype == LNVL_VTYPE_FLOAT)
                   && !(found_vtype == LNVL_VTYPE_COLOR && expected_vtype == LNVL_VTYPE_BRUSH)) {
            char msg[224];
            snprintf(msg, sizeof(msg), "binding path '%s' has model type %s, incompatible with property type %s",
                     dep, lnvl_vtype_name(found_vtype), lnvl_vtype_name(expected_vtype));
            sema_diag_(S, "LNVL4005", LNVL_SEMA_DIAG_ERROR, span, msg, NULL);
        }
    }
}

/* ==== Node / Component / Uses Analysis ======================================================= */

static bool sema_push_node_(SemaCtx_ *S, const LnvlSemaNode *n, uint32_t *out_idx)
{
    LnvlSemaDoc *doc = S->doc;
    if (doc->node_count >= LNVL_SEMA_MAX_NODES) {
        sema_diag_(S, "LNVL2004", LNVL_SEMA_DIAG_ERROR, lnvl_range_make_(n->src_off, n->src_len),
                   "document exceeds maximum of 200,000 nodes", NULL);
        return false;
    }
    if (doc->node_count == doc->node_cap) {
        uint32_t nc = doc->node_cap == 0u ? 32u : doc->node_cap * 2u;
        LnvlSemaNode *nb = (LnvlSemaNode *)lnv_realloc(doc->alloc, doc->nodes,
                                                       (size_t)doc->node_cap * sizeof(LnvlSemaNode),
                                                       (size_t)nc * sizeof(LnvlSemaNode), LNV_ALIGNOF(LnvlSemaNode));
        if (nb == NULL) { S->oom = true; return false; }
        doc->nodes = nb;
        doc->node_cap = nc;
    }
    *out_idx = doc->node_count;
    doc->nodes[doc->node_count++] = *n;
    return true;
}

static bool sema_push_prop_assign_(SemaCtx_ *S, const LnvlSemaPropAssign *pa)
{
    LnvlSemaDoc *doc = S->doc;
    if (doc->prop_assign_count == doc->prop_assign_cap) {
        uint32_t nc = doc->prop_assign_cap == 0u ? 64u : doc->prop_assign_cap * 2u;
        LnvlSemaPropAssign *nb = (LnvlSemaPropAssign *)lnv_realloc(
            doc->alloc, doc->prop_assigns, (size_t)doc->prop_assign_cap * sizeof(LnvlSemaPropAssign),
            (size_t)nc * sizeof(LnvlSemaPropAssign), LNV_ALIGNOF(LnvlSemaPropAssign));
        if (nb == NULL) { S->oom = true; return false; }
        doc->prop_assigns = nb;
        doc->prop_assign_cap = nc;
    }
    doc->prop_assigns[doc->prop_assign_count++] = *pa;
    return true;
}

static bool sema_push_event_assign_(SemaCtx_ *S, const LnvlSemaEventAssign *ea)
{
    LnvlSemaDoc *doc = S->doc;
    if (doc->event_assign_count == doc->event_assign_cap) {
        uint32_t nc = doc->event_assign_cap == 0u ? 16u : doc->event_assign_cap * 2u;
        LnvlSemaEventAssign *nb = (LnvlSemaEventAssign *)lnv_realloc(
            doc->alloc, doc->event_assigns, (size_t)doc->event_assign_cap * sizeof(LnvlSemaEventAssign),
            (size_t)nc * sizeof(LnvlSemaEventAssign), LNV_ALIGNOF(LnvlSemaEventAssign));
        if (nb == NULL) { S->oom = true; return false; }
        doc->event_assigns = nb;
        doc->event_assign_cap = nc;
    }
    doc->event_assigns[doc->event_assign_count++] = *ea;
    return true;
}

static bool sema_check_valid_id_(const char *s, size_t len)
{
    size_t i;
    if (len == 0u || len > 128u) return false;
    for (i = 0u; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '/' || c <= 0x20u || c == 0x7Fu) return false;
    }
    return true;
}

static bool sema_record_scope_id_(SemaCtx_ *S, SemaScope_ *scope, uint32_t id_str, LnvlRange span)
{
    uint32_t mask, slot;
    if (scope->seen_id_cap == 0u || (scope->seen_id_cnt + 1u) * 2u >= scope->seen_id_cap) {
        uint32_t nc = scope->seen_id_cap == 0u ? 32u : scope->seen_id_cap * 2u;
        uint32_t *nb = (uint32_t *)lnv_alloc(S->alloc, (size_t)nc * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
        uint32_t i, nmask = nc - 1u;
        if (nb == NULL) { S->oom = true; return false; }
        memset(nb, 0, (size_t)nc * sizeof(uint32_t));
        for (i = 0u; i < scope->seen_id_cap; i++) {
            uint32_t v = scope->seen_ids[i];
            if (v != 0u) {
                uint32_t s = (v * 2654435761u) & nmask;
                while (nb[s] != 0u) s = (s + 1u) & nmask;
                nb[s] = v;
            }
        }
        if (scope->seen_ids != NULL) {
            lnv_free(S->alloc, scope->seen_ids, (size_t)scope->seen_id_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
        }
        scope->seen_ids = nb;
        scope->seen_id_cap = nc;
    }
    mask = scope->seen_id_cap - 1u;
    slot = (id_str * 2654435761u) & mask;
    while (scope->seen_ids[slot] != 0u) {
        if (scope->seen_ids[slot] == id_str) {
            char msg[224];
            snprintf(msg, sizeof(msg), "duplicate id '%s' in the same document/component scope",
                     S->doc->strings[id_str]);
            sema_diag_(S, "LNVL3006", LNVL_SEMA_DIAG_ERROR, span, msg, "each node id must be unique in scope");
            S->inc_had_dup_id = true;
            return false;
        }
        slot = (slot + 1u) & mask;
    }
    scope->seen_ids[slot] = id_str;
    scope->seen_id_cnt++;
    if (S->inc_new != NULL && scope == S->inc_root_scope) {
        if (S->inc_rec_id_cnt == S->inc_rec_id_cap) {
            uint32_t nc = S->inc_rec_id_cap == 0u ? 32u : S->inc_rec_id_cap * 2u;
            uint32_t *nb = (uint32_t *)lnv_realloc(
                S->alloc, S->inc_rec_ids,
                (size_t)S->inc_rec_id_cap * sizeof(uint32_t),
                (size_t)nc * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
            if (nb == NULL) { S->oom = true; return false; }
            S->inc_rec_ids = nb;
            S->inc_rec_id_cap = nc;
        }
        S->inc_rec_ids[S->inc_rec_id_cnt++] = id_str;
    }
    return true;
}

static bool sema_analyze_component_def_(SemaCtx_ *S, LnvlNodeView node);
static bool sema_load_uses_table_(SemaCtx_ *S, LnvlValueView uses_val);

static bool sema_import_uses_file_(SemaCtx_ *S, const char *uri, size_t ulen, LnvlRange span)
{
    char rel[512];
    uint32_t i;
    char *src = NULL;
    size_t slen = 0u;
    LnvlCst *cst = NULL;
    LnvlNodeView root;
    LnvlStr rtype;
    const char *prev_file;
    uint32_t prev_file_str;
    const LnvlCst *prev_cst;

    if (!lnvl_sema_validate_res_uri(uri, ulen, rel, sizeof(rel))) {
        char msg[224];
        snprintf(msg, sizeof(msg), "invalid or unsafe uses URI '%.*s'", (int)ulen, uri);
        sema_diag_(S, "LNVL5001", LNVL_SEMA_DIAG_ERROR, span, msg, "use normalized res://path");
        return false;
    }

    /* Cycle & depth > 16 check (LNVL5002). */
    for (i = 0u; i < S->uses_depth; i++) {
        if (strcmp(S->uses_stack[i], rel) == 0) {
            char msg[224];
            snprintf(msg, sizeof(msg), "cyclic uses import detected involving '%.128s'", rel);
            sema_diag_(S, "LNVL5002", LNVL_SEMA_DIAG_ERROR, span, msg, NULL);
            return false;
        }
    }
    if (S->uses_depth >= LNVL_SEMA_MAX_USES_DEPTH) {
        sema_diag_(S, "LNVL5002", LNVL_SEMA_DIAG_ERROR, span,
                   "uses import recursion depth exceeds maximum of 16", NULL);
        return false;
    }

    /* Record in RESR manifest. */
    {
        uint32_t dummy = 0u;
        if (!sema_add_res_(S, uri, ulen, &dummy)) return false;
    }

    /* Already imported via diamond dependency? Skip cleanly. */
    for (i = 0u; i < S->loaded_uses_cnt; i++) {
        if (strcmp(S->loaded_uses[i], rel) == 0) return true;
    }

    if (S->opts == NULL || S->opts->res_resolver == NULL || S->opts->res_resolver->read_all == NULL) {
        /* Without a resolver, we validate URI syntax (LNVL5001) and skip external file I/O.
         * Record that `uses` was skipped so LNVL3001 can hint about --res-root / fs (KI-2239). */
        S->uses_unloaded_no_resolver = true;
        return true;
    }

    {
        LnvResult rr = S->opts->res_resolver->read_all(S->opts->res_resolver->user, rel, S->alloc, &src, &slen);
        if (rr == LNV_ERR_OUT_OF_MEMORY) {
            if (src != NULL) lnv_free(S->alloc, src, slen + 1u, 1u);
            S->oom = true;
            return false;
        }
        if (rr != LNV_OK || src == NULL) {
            char msg[224];
            int pu = (ulen > 80u) ? 80 : (int)ulen;
            if (rr == LNV_ERR_NOT_FOUND || rr == LNV_OK) {
                snprintf(msg, sizeof(msg), "imported uses file not found: '%.*s' (%.80s)", pu, uri, rel);
            } else {
                snprintf(msg, sizeof(msg), "failed to read imported uses file '%.*s' (%.80s): %s", pu, uri, rel,
                         lnv_result_name(rr));
            }
            sema_diag_(S, "LNVL5003", LNVL_SEMA_DIAG_ERROR, span, msg, NULL);
            return false;
        }
    }
    if (slen > LNVL_SEMA_MAX_FILE_BYTES) {
        lnv_free(S->alloc, src, slen + 1u, 1u);
        sema_diag_(S, "LNVL2004", LNVL_SEMA_DIAG_ERROR, span, "imported file exceeds 8 MiB limit", NULL);
        return false;
    }

    {
        LnvResult pr = lnvl_parse(S->alloc, src, slen, LNVL_PARSE_DEFAULT, &cst);
        lnv_free(S->alloc, src, slen + 1u, 1u);
        if (pr == LNV_ERR_OUT_OF_MEMORY) {
            if (cst != NULL) lnvl_cst_destroy(cst);
            S->oom = true;
            return false;
        }
        if (pr != LNV_OK || cst == NULL) {
            sema_diag_(S, "LNVL2001", LNVL_SEMA_DIAG_ERROR, span, "failed to parse imported uses file", NULL);
            return false;
        }
    }

    /* Push onto uses stack & loaded list */
    S->uses_stack[S->uses_depth++] = rel;
    prev_file = S->cur_file;
    prev_file_str = S->cur_file_str;
    prev_cst = S->cur_cst;
    S->cur_file = uri;
    (void)sema_intern_(S, uri, strlen(uri), &S->cur_file_str);
    S->cur_cst = cst;

    /* Forward any syntax errors from imported file */
    for (i = 0u; i < lnvl_cst_diag_count(cst); i++) {
        const LnvlDiag *d = lnvl_cst_diag(cst, i);
        if (d->severity == LNVL_DIAG_ERROR) {
            sema_diag_(S, d->code, LNVL_SEMA_DIAG_ERROR, lnvl_range_make_(d->offset, d->length), d->message, d->hint);
        }
    }

    if (!lnvl_cst_has_errors(cst)) {
        root = lnvl_cst_root_node(cst);
        rtype = lnvl_node_type_name(root);
        if (rtype.len == 7u && memcmp(rtype.data, "Library", 7) == 0) {
            uint32_t fi, ci;
            for (fi = 0u; fi < lnvl_node_field_count(root); fi++) {
                LnvlFieldView fv = lnvl_node_field(root, fi);
                bool brk = false;
                LnvlStr k = lnvl_field_key(fv, &brk);
                if (!brk && k.len == 4u && memcmp(k.data, "uses", 4) == 0) {
                    (void)sema_load_uses_table_(S, lnvl_field_value(fv));
                }
            }
            for (ci = 0u; ci < lnvl_node_child_count(root) && !S->oom; ci++) {
                LnvlNodeView ch = lnvl_node_child(root, ci);
                LnvlStr ct = lnvl_node_type_name(ch);
                uint32_t sidx = 0u;
                if (ct.len == 9u && memcmp(ct.data, "Component", 9) == 0) {
                    (void)sema_analyze_component_def_(S, ch);
                } else if (ct.len == 10u && memcmp(ct.data, "StyleSheet", 10) == 0) {
                    (void)sema_parse_style_block_(S, ch, false, NULL, &sidx);
                } else if (ct.len == 5u && memcmp(ct.data, "Theme", 5) == 0) {
                    (void)sema_parse_style_block_(S, ch, true, NULL, &sidx);
                } else {
                    sema_diag_(S, "LNVL3007", LNVL_SEMA_DIAG_ERROR, lnvl_node_range(ch),
                               "Library may only contain Component, StyleSheet, or Theme children", NULL);
                }
            }
        } else if (rtype.len == 9u && memcmp(rtype.data, "Component", 9) == 0) {
            (void)sema_analyze_component_def_(S, root);
        } else if (rtype.len == 10u && memcmp(rtype.data, "StyleSheet", 10) == 0) {
            uint32_t sidx = 0u;
            (void)sema_parse_style_block_(S, root, false, NULL, &sidx);
        } else if (rtype.len == 5u && memcmp(rtype.data, "Theme", 5) == 0) {
            uint32_t sidx = 0u;
            (void)sema_parse_style_block_(S, root, true, NULL, &sidx);
        } else {
            sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, lnvl_node_range(root),
                       "uses target must be a Library, Component, StyleSheet, or Theme document", NULL);
        }
    }

    S->cur_file = prev_file;
    S->cur_file_str = prev_file_str;
    S->cur_cst = prev_cst;
    S->uses_depth--;
    lnvl_cst_destroy(cst);
    if (S->oom) return false;

    /* Remember rel path as loaded */
    if (S->loaded_uses_cnt == S->loaded_uses_cap) {
        uint32_t nc = S->loaded_uses_cap == 0u ? 8u : S->loaded_uses_cap * 2u;
        char **nb = (char **)lnv_realloc(S->alloc, S->loaded_uses,
                                         (size_t)S->loaded_uses_cap * sizeof(char *),
                                         (size_t)nc * sizeof(char *), LNV_ALIGNOF(char *));
        if (nb == NULL) { S->oom = true; return false; }
        S->loaded_uses = nb;
        S->loaded_uses_cap = nc;
    }
    {
        size_t rl = strlen(rel);
        char *cp = (char *)lnv_alloc(S->alloc, rl + 1u, 1u);
        if (cp == NULL) { S->oom = true; return false; }
        memcpy(cp, rel, rl + 1u);
        S->loaded_uses[S->loaded_uses_cnt++] = cp;
    }
    return true;
}

static bool sema_load_uses_table_(SemaCtx_ *S, LnvlValueView uses_val)
{
    LnvlTableView tb;
    uint32_t cnt, i;
    if (lnvl_value_kind(uses_val) != LNVL_VAL_TABLE) {
        sema_diag_(S, "LNVL5001", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(uses_val),
                   "uses expects a list of res:// URI strings", NULL);
        return false;
    }
    tb = lnvl_value_as_table(uses_val);
    cnt = lnvl_table_item_count(tb);
    for (i = 0u; i < cnt && !S->oom; i++) {
        LnvlValueView iv;
        char *u = NULL;
        size_t ul = 0u;
        if (lnvl_table_item_is_field(tb, i)) {
            sema_diag_(S, "LNVL5001", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(uses_val),
                       "uses list expects positional res:// URI strings", NULL);
            continue;
        }
        iv = lnvl_table_item_as_value(tb, i);
        if (lnvl_value_kind(iv) == LNVL_VAL_INTRINSIC
            && lnvl_intrinsic_kind(lnvl_value_as_intrinsic(iv)) == LNVL_INTRINSIC_RES
            && lnvl_intrinsic_arg_count(lnvl_value_as_intrinsic(iv)) == 1u) {
            iv = lnvl_intrinsic_arg(lnvl_value_as_intrinsic(iv), 0u);
        }
        if (!sema_decode_str_view_(S, iv, &u, &ul)) {
            if (S->oom) return false;
            sema_diag_(S, "LNVL5001", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(iv),
                       "uses item must be a res:// URI string", NULL);
            continue;
        }
        (void)sema_import_uses_file_(S, u, ul, lnvl_value_range(iv));
        lnv_free(S->alloc, u, ul + 1u, 1u);
    }
    return true;
}

static bool sema_analyze_component_def_(SemaCtx_ *S, LnvlNodeView node)
{
    uint32_t fcnt = lnvl_node_field_count(node), i;
    uint32_t ccnt = lnvl_node_child_count(node);
    LnvlSemaComp comp;
    uint32_t comp_idx;
    const char *pnames[64];
    uint8_t ptypes[64];
    LnvlSemaCompParam local_params[64];
    uint32_t pcnt = 0u;
    SemaScope_ cscope;

    memset(&comp, 0, sizeof(comp));
    comp.template_root_node = UINT32_MAX;

    for (i = 0u; i < fcnt; i++) {
        LnvlFieldView fv = lnvl_node_field(node, i);
        bool brk = false;
        LnvlStr key = lnvl_field_key(fv, &brk);
        if (brk) continue;
        if (key.len == 4u && memcmp(key.data, "name", 4) == 0) {
            char *ns = NULL; size_t nl = 0u;
            bool ok_ident = false;
            if (sema_decode_str_view_(S, lnvl_field_value(fv), &ns, &nl) && nl > 0u
                && ns[0] >= 'A' && ns[0] <= 'Z') {
                size_t k;
                ok_ident = true;
                for (k = 1u; k < nl; ++k) {
                    unsigned char c = (unsigned char)ns[k];
                    if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) {
                        ok_ident = false;
                        break;
                    }
                }
            }
            if (!ok_ident) {
                if (ns != NULL) lnv_free(S->alloc, ns, nl + 1u, 1u);
                sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, lnvl_field_range(fv),
                           "Component.name must be a PascalCase identifier string", NULL);
            } else if (sema_find_widget_(S->schema, ns, nl) >= 0) {
                char msg[224];
                snprintf(msg, sizeof(msg), "Component name '%.*s' conflicts with %s widget", (int)nl, ns,
                         (uint32_t)sema_find_widget_(S->schema, ns, nl) < lnvl_schema_first_app_widget(S->schema)
                             ? "built-in" : "the application's");
                sema_diag_(S, "LNVL3006", LNVL_SEMA_DIAG_ERROR, lnvl_field_range(fv), msg, NULL);
                lnv_free(S->alloc, ns, nl + 1u, 1u);
            } else {
                (void)sema_intern_(S, ns, nl, &comp.name_str);
                lnv_free(S->alloc, ns, nl + 1u, 1u);
            }
        } else if (key.len == 6u && memcmp(key.data, "params", 6) == 0) {
            LnvlValueView pv = lnvl_field_value(fv);
            if (lnvl_value_kind(pv) != LNVL_VAL_TABLE) {
                sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(pv),
                           "Component.params expects a table { paramName = \"Type\" | { type = \"...\", default = ... } }", NULL);
            } else {
                LnvlTableView ptb = lnvl_value_as_table(pv);
                uint32_t tcnt = lnvl_table_item_count(ptb), j;
                for (j = 0u; j < tcnt; j++) {
                    LnvlFieldView pfv;
                    bool pbrk = false;
                    LnvlStr pk;
                    LnvlValueView pval;
                    LnvlSemaCompParam cp;
                    memset(&cp, 0, sizeof(cp));
                    if (!lnvl_table_item_is_field(ptb, j)) continue;
                    pfv = lnvl_table_item_as_field(ptb, j);
                    pk = lnvl_field_key(pfv, &pbrk);
                    if (pbrk || pk.len == 0u) continue;
                    if (pcnt >= 64u) {
                        sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(lnvl_field_value(pfv)),
                                   "a Component can have at most 64 parameters", NULL);
                        break;
                    }
                    if (!sema_intern_(S, pk.data, pk.len, &cp.name_str)) return false;
                    pval = lnvl_field_value(pfv);
                    if (lnvl_value_kind(pval) == LNVL_VAL_STRING) {
                        char *ts = NULL; size_t tl = 0u;
                        if (sema_decode_str_view_(S, pval, &ts, &tl)) {
                            cp.vtype = (uint8_t)lnvl_vtype_from_name(ts, tl);
                            lnv_free(S->alloc, ts, tl + 1u, 1u);
                        }
                        if (cp.vtype == LNVL_VTYPE_NONE) {
                            sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(pval),
                                       "unknown Component parameter type", NULL);
                        }
                    } else if (lnvl_value_kind(pval) == LNVL_VAL_TABLE) {
                        LnvlTableView dtb = lnvl_value_as_table(pval);
                        uint32_t dcnt = lnvl_table_item_count(dtb), k;
                        LnvlValueView def_v;
                        bool has_def = false;
                        memset(&def_v, 0, sizeof(def_v));
                        for (k = 0u; k < dcnt; k++) {
                            LnvlFieldView dfv; bool dbrk = false; LnvlStr dk;
                            if (!lnvl_table_item_is_field(dtb, k)) continue;
                            dfv = lnvl_table_item_as_field(dtb, k);
                            dk = lnvl_field_key(dfv, &dbrk);
                            if (!dbrk && dk.len == 4u && memcmp(dk.data, "type", 4) == 0) {
                                char *ts = NULL; size_t tl = 0u;
                                if (sema_decode_str_view_(S, lnvl_field_value(dfv), &ts, &tl)) {
                                    cp.vtype = (uint8_t)lnvl_vtype_from_name(ts, tl);
                                    lnv_free(S->alloc, ts, tl + 1u, 1u);
                                }
                            } else if (!dbrk && dk.len == 7u && memcmp(dk.data, "default", 7) == 0) {
                                def_v = lnvl_field_value(dfv);
                                has_def = true;
                            }
                        }
                        if (cp.vtype == LNVL_VTYPE_NONE) {
                            sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(pval),
                                       "Component param table missing valid 'type'", NULL);
                        } else if (has_def) {
                            bool dummy_b = false;
                            if (sema_parse_typed_value_(S, def_v, cp.vtype, NULL, NULL, false, &dummy_b, &cp.default_val_idx)) {
                                cp.has_default = 1u;
                            }
                        }
                    } else {
                        sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(pval),
                                   "Component param expects type string or { type=..., default=... }", NULL);
                    }
                    local_params[pcnt] = cp;
                    pnames[pcnt] = S->doc->strings[cp.name_str];
                    ptypes[pcnt] = cp.vtype;
                    pcnt++;
                }
            }
        } else if (key.len == 4u && memcmp(key.data, "uses", 4) == 0) {
            (void)sema_load_uses_table_(S, lnvl_field_value(fv));
            if (S->oom) return false;
        } else {
            char msg[224];
            snprintf(msg, sizeof(msg), "unknown field '%.*s' on Component", (int)key.len, key.data);
            sema_diag_(S, "LNVL3002", LNVL_SEMA_DIAG_ERROR, lnvl_field_range(fv), msg, NULL);
        }
    }
    /* Append parameters contiguously after processing all fields so an earlier `uses` import
     * appending its own parameters cannot shift comp.param_start. */
    comp.param_start = S->doc->comp_param_count;
    comp.param_count = pcnt;
    if (pcnt > 0u) {
        if (S->doc->comp_param_count + pcnt > S->doc->comp_param_cap) {
            uint32_t nc = S->doc->comp_param_cap == 0u ? 16u : S->doc->comp_param_cap * 2u;
            LnvlSemaCompParam *nb;
            while (nc < S->doc->comp_param_count + pcnt) nc *= 2u;
            nb = (LnvlSemaCompParam *)lnv_realloc(
                S->alloc, S->doc->comp_params,
                (size_t)S->doc->comp_param_cap * sizeof(LnvlSemaCompParam),
                (size_t)nc * sizeof(LnvlSemaCompParam), LNV_ALIGNOF(LnvlSemaCompParam));
            if (nb == NULL) { S->oom = true; return false; }
            S->doc->comp_params = nb;
            S->doc->comp_param_cap = nc;
        }
        memcpy(&S->doc->comp_params[S->doc->comp_param_count], local_params,
               (size_t)pcnt * sizeof(LnvlSemaCompParam));
        S->doc->comp_param_count += pcnt;
    }

    if (comp.name_str == 0u) {
        sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, lnvl_node_range(node),
                   "Component is missing required 'name' field", NULL);
    }

    /* Register component slot BEFORE analyzing template so self-recursion is caught as LNVL3009!
     * Keep comps and comp_info capacity checks independent so partial OOM never leaves
     * comp_cap > comp_info_cap (KI-121). */
    if (S->doc->comp_count == S->doc->comp_cap) {
        uint32_t nc = S->doc->comp_cap == 0u ? 8u : S->doc->comp_cap * 2u;
        LnvlSemaComp *nb = (LnvlSemaComp *)lnv_realloc(S->alloc, S->doc->comps,
                                                       (size_t)S->doc->comp_cap * sizeof(LnvlSemaComp),
                                                       (size_t)nc * sizeof(LnvlSemaComp), LNV_ALIGNOF(LnvlSemaComp));
        if (nb == NULL) { S->oom = true; return false; }
        S->doc->comps = nb;
        S->doc->comp_cap = nc;
    }
    if (S->doc->comp_count >= S->comp_info_cap) {
        uint32_t nc = S->doc->comp_cap;
        SemaCompInfo_ *nv = (SemaCompInfo_ *)lnv_realloc(S->alloc, S->comp_info,
                                                         (size_t)S->comp_info_cap * sizeof(SemaCompInfo_),
                                                         (size_t)nc * sizeof(SemaCompInfo_), LNV_ALIGNOF(SemaCompInfo_));
        if (nv == NULL) { S->oom = true; return false; }
        memset(nv + S->comp_info_cap, 0, (size_t)(nc - S->comp_info_cap) * sizeof(SemaCompInfo_));
        S->comp_info = nv;
        S->comp_info_cap = nc;
    }
    comp_idx = S->doc->comp_count++;
    S->doc->comps[comp_idx] = comp;
    S->comp_info[comp_idx].visiting = true;
    S->comp_info[comp_idx].slot_start = S->slot_name_count;

    if (ccnt != 1u) {
        sema_diag_(S, "LNVL3007", LNVL_SEMA_DIAG_ERROR, lnvl_node_range(node),
                   "Component must contain exactly one template child node", NULL);
    } else {
        memset(&cscope, 0, sizeof(cscope));
        cscope.in_component = true;
        cscope.param_names = pnames;
        cscope.param_types = ptypes;
        cscope.param_count = pcnt;
        (void)sema_analyze_ui_node_(S, lnvl_node_child(node, 0u), UINT32_MAX, &cscope,
                                    &S->doc->comps[comp_idx].template_root_node);
        if (cscope.seen_ids != NULL) {
            lnv_free(S->alloc, cscope.seen_ids, (size_t)cscope.seen_id_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
        }
    }

    S->comp_info[comp_idx].visiting = false;
    return true;
}

static void sema_free_comp_info_(SemaCtx_ *S)
{
    if (S->comp_info != NULL) {
        lnv_free(S->alloc, S->comp_info, (size_t)S->comp_info_cap * sizeof(SemaCompInfo_), LNV_ALIGNOF(SemaCompInfo_));
        S->comp_info = NULL;
    }
    if (S->slot_names != NULL) {
        lnv_free(S->alloc, S->slot_names, (size_t)S->slot_name_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
        S->slot_names = NULL;
    }
}

static bool sema_comp_has_slot_(const SemaCtx_ *S, uint32_t comp_idx, uint32_t name_str)
{
    const SemaCompInfo_ *ci = &S->comp_info[comp_idx];
    uint32_t i;
    for (i = 0u; i < ci->slot_count; i++) {
        if (S->slot_names[ci->slot_start + i] == name_str) return true;
    }
    return false;
}

/* A Slot in the template that is being read: that of the newest component. */
static void sema_note_slot_(SemaCtx_ *S, uint32_t name_str, LnvlRange nrange)
{
    uint32_t comp_idx = S->doc->comp_count - 1u;
    SemaCompInfo_ *ci = &S->comp_info[comp_idx];
    if (sema_comp_has_slot_(S, comp_idx, name_str)) return;
    if (ci->slot_count >= LNVL_SEMA_MAX_SLOT_NAMES) {
        sema_diag_(S, "LNVL3007", LNVL_SEMA_DIAG_ERROR, nrange, "a Component can have Slots with at most 64 different names",
                   NULL);
        return;
    }
    if (S->slot_name_count == S->slot_name_cap) {
        uint32_t nc = S->slot_name_cap == 0u ? 8u : S->slot_name_cap * 2u;
        uint32_t *nn = (uint32_t *)lnv_realloc(S->alloc, S->slot_names, (size_t)S->slot_name_cap * sizeof(uint32_t),
                                               (size_t)nc * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
        if (nn == NULL) { S->oom = true; return; }
        S->slot_names = nn;
        S->slot_name_cap = nc;
    }
    S->slot_names[S->slot_name_count++] = name_str;
    ci->slot_count++;
}

/* A child of a component call goes into a Slot of the template. Without one it would be missing without a word. */
static void sema_check_slot_target_(SemaCtx_ *S, const LnvlSemaNode *sn, uint32_t comp_idx, LnvlRange nrange)
{
    const SemaCompInfo_ *ci = &S->comp_info[comp_idx];
    const char *comp = S->doc->strings[S->doc->comps[comp_idx].name_str];
    char msg[224], hint[160];
    if (ci->visiting) return;   /* it calls itself, which is reported */
    if (sema_comp_has_slot_(S, comp_idx, sn->slot_name_str)) return;
    /* A named Slot that is passed on to a component without one of that name goes into the default Slot. */
    if (sn->kind == LNVL_SNODE_SLOT && sema_comp_has_slot_(S, comp_idx, 0u)) return;
    if (ci->slot_count == 0u) {
        (void)snprintf(msg, sizeof(msg), "'%.80s' does not accept child nodes: its template has no Slot", comp);
        (void)snprintf(hint, sizeof(hint), "add { Slot; } inside the template of '%.80s'", comp);
    } else {
        const uint32_t first = S->slot_names[ci->slot_start];
        if (sn->slot_name_str != 0u) {
            (void)snprintf(msg, sizeof(msg), "'%.80s' has no Slot named '%.80s'", comp, S->doc->strings[sn->slot_name_str]);
        } else {
            (void)snprintf(msg, sizeof(msg), "'%.80s' has no default Slot", comp);
        }
        if (first != 0u) {
            (void)snprintf(hint, sizeof(hint), "set slot = \"%.80s\"", S->doc->strings[first]);
        } else {
            (void)snprintf(hint, sizeof(hint), "leave out 'slot' for the default Slot");
        }
    }
    sema_diag_(S, "LNVL3007", LNVL_SEMA_DIAG_ERROR, nrange, msg, hint);
}

static bool sema_check_handler_allowed_(const SemaCtx_ *S, const char *name, size_t len)
{
    uint32_t i;
    if (S->opts == NULL || S->opts->handlers == NULL) return true;
    for (i = 0u; i < S->opts->handler_count; i++) {
        if (strlen(S->opts->handlers[i]) == len && memcmp(S->opts->handlers[i], name, len) == 0) {
            return true;
        }
    }
    return false;
}

bool sema_parse_handler_(SemaCtx_ *S, LnvlValueView v, uint32_t *out_name, uint8_t *out_is_cmd)
{
    char *s = NULL;
    size_t len = 0u;
    bool ok;
    *out_name = 0u;
    *out_is_cmd = 0u;
    if (lnvl_value_kind(v) == LNVL_VAL_STRING) {
        if (!sema_decode_str_view_(S, v, &s, &len) || len == 0u || len > 128u) {
            if (s != NULL) lnv_free(S->alloc, s, len + 1u, 1u);
            sema_diag_(S, "LNVL3008", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(v),
                       "event handler must be a non-empty identifier string or cmd \"...\"", NULL);
            return false;
        }
        if (!sema_check_handler_allowed_(S, s, len)) {
            char msg[224];
            snprintf(msg, sizeof(msg), "event handler '%.*s' is not declared in --handlers", (int)len, s);
            sema_diag_(S, "LNVL3008", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(v), msg, NULL);
            lnv_free(S->alloc, s, len + 1u, 1u);
            return false;
        }
    } else if (lnvl_value_kind(v) == LNVL_VAL_INTRINSIC
               && lnvl_intrinsic_kind(lnvl_value_as_intrinsic(v)) == LNVL_INTRINSIC_CMD
               && lnvl_intrinsic_arg_count(lnvl_value_as_intrinsic(v)) == 1u) {
        if (!sema_decode_str_view_(S, lnvl_intrinsic_arg(lnvl_value_as_intrinsic(v), 0u), &s, &len) || len == 0u) {
            if (s != NULL) lnv_free(S->alloc, s, len + 1u, 1u);
            sema_diag_(S, "LNVL3008", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(v), "cmd expects non-empty name", NULL);
            return false;
        }
        *out_is_cmd = 1u;
    } else {
        sema_diag_(S, "LNVL3008", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(v),
                   "event field expects handler name string or cmd \"...\"", NULL);
        return false;
    }
    ok = sema_intern_(S, s, len, out_name);
    lnv_free(S->alloc, s, len + 1u, 1u);
    return ok;
}

/* ==== Incremental Diagnostics Cache Data Structures ========================================== */

typedef struct SemaIncIdRef_ {
    uint32_t str_off;
    uint32_t str_len;
} SemaIncIdRef_;

typedef struct SemaIncEntry_ {
    const LnvlGreenNode *green;
    uint64_t             green_hash;
    uint32_t             owner_store_id;
    uint8_t              ctx_flags; /* bit 0: in_scroll_view, bit 1: parent_w_auto, bit 2: parent_h_auto */
    uint8_t              pad_[3];
    uint32_t             sema_diag_start;
    uint32_t             sema_diag_count;
    uint32_t             lint_diag_start;
    uint32_t             lint_diag_count;
    uint32_t             id_start;
    uint32_t             id_count;
    uint32_t             subtree_nodes;
} SemaIncEntry_;

typedef struct SemaIncTable_ {
    const LnvAllocator *alloc;
    SemaIncEntry_      *entries;
    uint32_t            entry_count;
    uint32_t            entry_cap;
    uint32_t           *buckets; /* 1-based entry index, 0 = empty */
    uint32_t            bucket_cap;
    LnvlSemaDiag       *diags;
    uint32_t            diag_count;
    uint32_t            diag_cap;
    LnvlSemaDiag       *lint_diags;
    uint32_t            lint_count;
    uint32_t            lint_cap;
    SemaIncIdRef_      *ids;
    uint32_t            id_count;
    uint32_t            id_cap;
    char               *id_chars;
    uint32_t            id_char_len;
    uint32_t            id_char_cap;
} SemaIncTable_;

struct LnvlSemaDiagCache {
    const LnvAllocator *alloc;
    SemaIncTable_      *table;
    uint64_t            schema_hash;
    char                source_name[256];
    bool                disable_lint;
    bool                valid;
};

static uint64_t sema_inc_key_hash_(const LnvlGreenNode *g, uint32_t store_id, uint64_t ghash, uint8_t ctx)
{
    uint64_t h = (uint64_t)(uintptr_t)g;
    h ^= ghash * 0x9E3779B97F4A7C15ULL;
    h ^= ((uint64_t)store_id << 32) | (uint64_t)ctx;
    h ^= h >> 33;
    h *= 0xFF51AFD7ED558CCDULL;
    h ^= h >> 33;
    return h;
}

static SemaIncTable_ *sema_inc_table_new_(const LnvAllocator *alloc, uint32_t hint_entries)
{
    SemaIncTable_ *t = (SemaIncTable_ *)lnv_alloc(alloc, sizeof(*t), LNV_ALIGNOF(SemaIncTable_));
    uint32_t bcap = 64u;
    if (t == NULL) return NULL;
    memset(t, 0, sizeof(*t));
    t->alloc = alloc;
    while (bcap < hint_entries * 2u && bcap < (1u << 22)) bcap *= 2u;
    t->buckets = (uint32_t *)lnv_alloc(alloc, (size_t)bcap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    if (t->buckets == NULL) {
        lnv_free(alloc, t, sizeof(*t), LNV_ALIGNOF(SemaIncTable_));
        return NULL;
    }
    memset(t->buckets, 0, (size_t)bcap * sizeof(uint32_t));
    t->bucket_cap = bcap;
    return t;
}

static void sema_inc_table_destroy_(SemaIncTable_ *t)
{
    const LnvAllocator *al;
    if (t == NULL) return;
    al = t->alloc;
    if (t->entries != NULL) lnv_free(al, t->entries, (size_t)t->entry_cap * sizeof(SemaIncEntry_), LNV_ALIGNOF(SemaIncEntry_));
    if (t->buckets != NULL) lnv_free(al, t->buckets, (size_t)t->bucket_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    if (t->diags != NULL) lnv_free(al, t->diags, (size_t)t->diag_cap * sizeof(LnvlSemaDiag), LNV_ALIGNOF(LnvlSemaDiag));
    if (t->lint_diags != NULL) lnv_free(al, t->lint_diags, (size_t)t->lint_cap * sizeof(LnvlSemaDiag), LNV_ALIGNOF(LnvlSemaDiag));
    if (t->ids != NULL) lnv_free(al, t->ids, (size_t)t->id_cap * sizeof(SemaIncIdRef_), LNV_ALIGNOF(SemaIncIdRef_));
    if (t->id_chars != NULL) lnv_free(al, t->id_chars, (size_t)t->id_char_cap, 1u);
    lnv_free(al, t, sizeof(*t), LNV_ALIGNOF(SemaIncTable_));
}

static const SemaIncEntry_ *sema_inc_find_(const SemaIncTable_ *t, const LnvlGreenNode *g,
                                           uint32_t store_id, uint64_t ghash, uint8_t ctx)
{
    uint32_t mask, slot;
    if (t == NULL || t->bucket_cap == 0u || t->entry_count == 0u) return NULL;
    mask = t->bucket_cap - 1u;
    slot = (uint32_t)(sema_inc_key_hash_(g, store_id, ghash, ctx) & mask);
    while (t->buckets[slot] != 0u) {
        const SemaIncEntry_ *e = &t->entries[t->buckets[slot] - 1u];
        if (e->green == g && e->owner_store_id == store_id && e->green_hash == ghash && e->ctx_flags == ctx) {
            return e;
        }
        slot = (slot + 1u) & mask;
    }
    return NULL;
}

static bool sema_inc_push_diags_(SemaIncTable_ *t, bool is_lint, const LnvlSemaDiag *src, uint32_t cnt,
                                 uint32_t base_off, uint32_t *out_start)
{
    LnvlSemaDiag **arr = is_lint ? &t->lint_diags : &t->diags;
    uint32_t *cur = is_lint ? &t->lint_count : &t->diag_count;
    uint32_t *cap = is_lint ? &t->lint_cap : &t->diag_cap;
    uint32_t i;
    *out_start = *cur;
    if (cnt == 0u) return true;
    if (*cur + cnt > *cap) {
        uint32_t nc = *cap == 0u ? 16u : *cap * 2u;
        LnvlSemaDiag *nb;
        while (nc < *cur + cnt) nc *= 2u;
        nb = (LnvlSemaDiag *)lnv_realloc(t->alloc, *arr, (size_t)(*cap) * sizeof(LnvlSemaDiag),
                                         (size_t)nc * sizeof(LnvlSemaDiag), LNV_ALIGNOF(LnvlSemaDiag));
        if (nb == NULL) return false;
        *arr = nb;
        *cap = nc;
    }
    for (i = 0u; i < cnt; i++) {
        LnvlSemaDiag d = src[i];
        d.offset = (d.offset >= base_off) ? (d.offset - base_off) : 0u;
        if (d.has_fix) {
            d.fix_offset = (d.fix_offset >= base_off) ? (d.fix_offset - base_off) : 0u;
        }
        (*arr)[(*cur)++] = d;
    }
    return true;
}

static bool sema_inc_push_id_str_(SemaIncTable_ *t, const char *s, uint32_t len)
{
    if (t->id_count == t->id_cap) {
        uint32_t nc = t->id_cap == 0u ? 32u : t->id_cap * 2u;
        SemaIncIdRef_ *nb = (SemaIncIdRef_ *)lnv_realloc(
            t->alloc, t->ids, (size_t)t->id_cap * sizeof(SemaIncIdRef_),
            (size_t)nc * sizeof(SemaIncIdRef_), LNV_ALIGNOF(SemaIncIdRef_));
        if (nb == NULL) return false;
        t->ids = nb;
        t->id_cap = nc;
    }
    if (t->id_char_len + len > t->id_char_cap) {
        uint32_t nc = t->id_char_cap == 0u ? 256u : t->id_char_cap * 2u;
        char *nb;
        while (nc < t->id_char_len + len) nc *= 2u;
        nb = (char *)lnv_realloc(t->alloc, t->id_chars, (size_t)t->id_char_cap, (size_t)nc, 1u);
        if (nb == NULL) return false;
        t->id_chars = nb;
        t->id_char_cap = nc;
    }
    t->ids[t->id_count].str_off = t->id_char_len;
    t->ids[t->id_count].str_len = len;
    if (len > 0u) memcpy(t->id_chars + t->id_char_len, s, len);
    t->id_char_len += len;
    t->id_count++;
    return true;
}

static bool sema_inc_insert_(SemaIncTable_ *t, const SemaIncEntry_ *entry)
{
    uint32_t mask, slot, idx;
    if ((t->entry_count + 1u) * 2u >= t->bucket_cap) {
        uint32_t nc = t->bucket_cap == 0u ? 64u : t->bucket_cap * 2u;
        uint32_t *nb = (uint32_t *)lnv_alloc(t->alloc, (size_t)nc * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
        uint32_t i, nmask = nc - 1u;
        if (nb == NULL) return false;
        memset(nb, 0, (size_t)nc * sizeof(uint32_t));
        for (i = 0u; i < t->entry_count; i++) {
            const SemaIncEntry_ *e = &t->entries[i];
            uint32_t s = (uint32_t)(sema_inc_key_hash_(e->green, e->owner_store_id, e->green_hash, e->ctx_flags) & nmask);
            while (nb[s] != 0u) s = (s + 1u) & nmask;
            nb[s] = i + 1u;
        }
        lnv_free(t->alloc, t->buckets, (size_t)t->bucket_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
        t->buckets = nb;
        t->bucket_cap = nc;
    }
    mask = t->bucket_cap - 1u;
    slot = (uint32_t)(sema_inc_key_hash_(entry->green, entry->owner_store_id, entry->green_hash, entry->ctx_flags) & mask);
    while (t->buckets[slot] != 0u) {
        const SemaIncEntry_ *e = &t->entries[t->buckets[slot] - 1u];
        if (e->green == entry->green && e->owner_store_id == entry->owner_store_id
            && e->green_hash == entry->green_hash && e->ctx_flags == entry->ctx_flags) {
            return true; /* already stored */
        }
        slot = (slot + 1u) & mask;
    }
    if (t->entry_count == t->entry_cap) {
        uint32_t nc = t->entry_cap == 0u ? 64u : t->entry_cap * 2u;
        SemaIncEntry_ *nb = (SemaIncEntry_ *)lnv_realloc(
            t->alloc, t->entries, (size_t)t->entry_cap * sizeof(SemaIncEntry_),
            (size_t)nc * sizeof(SemaIncEntry_), LNV_ALIGNOF(SemaIncEntry_));
        if (nb == NULL) return false;
        t->entries = nb;
        t->entry_cap = nc;
    }
    idx = t->entry_count++;
    t->entries[idx] = *entry;
    t->buckets[slot] = idx + 1u;
    return true;
}

static bool sema_scope_has_id_(const SemaScope_ *scope, uint32_t id_str)
{
    uint32_t mask, slot;
    if (scope->seen_id_cap == 0u || scope->seen_id_cnt == 0u) return false;
    mask = scope->seen_id_cap - 1u;
    slot = (id_str * 2654435761u) & mask;
    while (scope->seen_ids[slot] != 0u) {
        if (scope->seen_ids[slot] == id_str) return true;
        slot = (slot + 1u) & mask;
    }
    return false;
}

static void sema_emit_lint_diag_inc_(SemaCtx_ *S, const char *code, LnvlRange span,
                                     const char *msg, const char *hint)
{
    LnvlSemaDiag d;
    memset(&d, 0, sizeof(d));
    snprintf(d.code, sizeof(d.code), "%s", code);
    d.severity = LNVL_SEMA_DIAG_WARNING;
    snprintf(d.file, sizeof(d.file), "%s", S->cur_file != NULL ? S->cur_file : "<memory>");
    d.offset = span.offset;
    d.length = span.length;
    if (S->cur_cst != NULL) {
        lnvl_cst_offset_to_line_col(S->cur_cst, span.offset, &d.start_line, &d.start_col);
        lnvl_cst_offset_to_line_col(S->cur_cst, span.offset + span.length, &d.end_line, &d.end_col);
    } else {
        d.start_line = d.start_col = d.end_line = d.end_col = 1u;
    }
    snprintf(d.message, sizeof(d.message), "%s", msg);
    if (hint != NULL && hint[0] != '\0') snprintf(d.hint, sizeof(d.hint), "%s", hint);
    sema_push_diag_list_(S, S->inc_lint_diags, &d);
}

static bool sema_inc_try_hit_(SemaCtx_ *S, const LnvlRedNode *rnode, LnvlRange nrange,
                              SemaScope_ *scope, uint8_t ctx_flags)
{
    const SemaIncEntry_ *hit;
    uint32_t i;
    SemaIncEntry_ fwd;
    uint32_t fwd_diag_start = 0u, fwd_lint_start = 0u, fwd_id_start = 0u;

    if (S->inc_old == NULL || S->inc_new == NULL) return false;
    hit = sema_inc_find_(S->inc_old, rnode->green, rnode->green->owner_store_id, rnode->green->hash, ctx_flags);
    if (hit == NULL) return false;
    if (S->inc_total_nodes + hit->subtree_nodes >= LNVL_SEMA_MAX_NODES) return false;
    if (S->diags->count + hit->sema_diag_count >= LNVL_MAX_DIAGNOSTICS) return false;

    /* Check for cross-subtree duplicate ID collisions before committing cache hit. */
    for (i = 0u; i < hit->id_count; i++) {
        const SemaIncIdRef_ *ir = &S->inc_old->ids[hit->id_start + i];
        uint32_t sidx = 0u;
        if (!sema_intern_(S, S->inc_old->id_chars + ir->str_off, ir->str_len, &sidx)) return false;
        if (sema_scope_has_id_(scope, sidx)) return false; /* collision -> re-analyze for exact LNVL3006 */
    }

    /* Commit hit: replay IDs, shifted sema diagnostics, shifted lint diagnostics, and copy entry forward. */
    fwd_id_start = S->inc_new->id_count;
    for (i = 0u; i < hit->id_count; i++) {
        const SemaIncIdRef_ *ir = &S->inc_old->ids[hit->id_start + i];
        uint32_t sidx = 0u;
        (void)sema_intern_(S, S->inc_old->id_chars + ir->str_off, ir->str_len, &sidx);
        (void)sema_record_scope_id_(S, scope, sidx, nrange);
        if (!sema_inc_push_id_str_(S->inc_new, S->inc_old->id_chars + ir->str_off, ir->str_len)) {
            S->oom = true;
            return true;
        }
    }

    for (i = 0u; i < hit->sema_diag_count; i++) {
        LnvlSemaDiag d = S->inc_old->diags[hit->sema_diag_start + i];
        d.offset += nrange.offset;
        if (d.has_fix) d.fix_offset += nrange.offset;
        if (S->cur_cst != NULL) {
            lnvl_cst_offset_to_line_col(S->cur_cst, d.offset, &d.start_line, &d.start_col);
            lnvl_cst_offset_to_line_col(S->cur_cst, d.offset + d.length, &d.end_line, &d.end_col);
        }
        sema_push_diag_raw_(S, &d);
    }

    for (i = 0u; i < hit->lint_diag_count; i++) {
        LnvlSemaDiag d = S->inc_old->lint_diags[hit->lint_diag_start + i];
        d.offset += nrange.offset;
        if (S->cur_cst != NULL) {
            lnvl_cst_offset_to_line_col(S->cur_cst, d.offset, &d.start_line, &d.start_col);
            lnvl_cst_offset_to_line_col(S->cur_cst, d.offset + d.length, &d.end_line, &d.end_col);
        }
        sema_push_diag_list_(S, S->inc_lint_diags, &d);
    }

    if (!sema_inc_push_diags_(S->inc_new, false,
                              hit->sema_diag_count > 0u ? &S->inc_old->diags[hit->sema_diag_start] : NULL,
                              hit->sema_diag_count, 0u, &fwd_diag_start)
        || !sema_inc_push_diags_(S->inc_new, true,
                                 hit->lint_diag_count > 0u ? &S->inc_old->lint_diags[hit->lint_diag_start] : NULL,
                                 hit->lint_diag_count, 0u, &fwd_lint_start)) {
        S->oom = true;
        return true;
    }

    fwd = *hit;
    fwd.sema_diag_start = fwd_diag_start;
    fwd.lint_diag_start = fwd_lint_start;
    fwd.id_start = fwd_id_start;
    if (!sema_inc_insert_(S->inc_new, &fwd)) {
        S->oom = true;
    }
    S->inc_total_nodes += hit->subtree_nodes;
    return true;
}

static uint64_t sema_comp_twoway_writable_mask_(SemaCtx_ *S, uint32_t comp_idx, uint32_t depth, bool *out_trunc);

static uint64_t sema_comp_writable_walk_(SemaCtx_ *S, uint32_t node_idx, uint32_t depth, bool *out_trunc)
{
    const LnvlSemaDoc *doc = S->doc;
    const LnvlSemaNode *n;
    uint64_t mask = 0ull;
    uint32_t i, ch;
    if (node_idx >= doc->node_count) return 0ull;
    if (depth >= LNVL_MAX_NESTING_DEPTH) {
        if (out_trunc != NULL) *out_trunc = true;
        return 0ull;
    }
    n = &doc->nodes[node_idx];
    if (n->kind == LNVL_SNODE_WIDGET && n->sym_widget < doc->sym_count) {
        uint32_t ws = doc->syms[n->sym_widget].name_str;
        int32_t widx = sema_find_widget_(S->schema, doc->strings[ws], doc->string_lens[ws]);
        for (i = 0u; i < n->prop_count; ++i) {
            const LnvlSemaPropAssign *pa = &doc->prop_assigns[n->prop_start + i];
            uint32_t slot;
            if (pa->is_bind != 0u || pa->val_or_bcod >= doc->val_count) continue;
            if (doc->vals[pa->val_or_bcod].kind != LNVL_VALP_PARAM) continue;
            slot = doc->vals[pa->val_or_bcod].u.param_slot;
            if (slot < 64u && pa->sym_prop < doc->sym_count) {
                const LnvlSemaSym *psym = &doc->syms[pa->sym_prop];
                const char *pn = doc->strings[psym->name_str];
                size_t pl = doc->string_lens[psym->name_str];
                int32_t pidx = psym->is_attached ? sema_find_attached_prop_(S->schema, pn, pl)
                                                 : (widx >= 0 ? sema_find_prop_for_widget_(S->schema, widx, pn, pl) : -1);
                if (pidx >= 0) {
                    const LnvlSchemaProp *pm = &S->schema->props[pidx];
                    if ((pm->flags & LNVL_PROP_FLAG_BINDABLE) != 0u &&
                        pm->value_type != LNVL_VTYPE_NODE &&
                        pm->value_type != LNVL_VTYPE_SHADOWS &&
                        pm->value_type != LNVL_VTYPE_FILTERS) {
                        mask |= (1ull << slot);
                    }
                }
            }
        }
    } else if (n->kind == LNVL_SNODE_COMPONENT_REF && n->sym_widget < doc->comp_count) {
        uint64_t imask = sema_comp_twoway_writable_mask_(S, n->sym_widget, depth + 1u, out_trunc);
        const LnvlSemaComp *icomp = &doc->comps[n->sym_widget];
        if (imask != 0ull) {
            for (i = 0u; i < n->prop_count; ++i) {
                const LnvlSemaPropAssign *pa = &doc->prop_assigns[n->prop_start + i];
                uint32_t slot;
                if (pa->is_bind != 0u || pa->val_or_bcod >= doc->val_count) continue;
                if (doc->vals[pa->val_or_bcod].kind != LNVL_VALP_PARAM) continue;
                slot = doc->vals[pa->val_or_bcod].u.param_slot;
                if (slot < 64u && pa->sym_prop < doc->sym_count) {
                    uint32_t pname_s = doc->syms[pa->sym_prop].name_str;
                    uint32_t ip;
                    for (ip = 0u; ip < icomp->param_count && ip < 64u; ++ip) {
                        const LnvlSemaCompParam *icp = &doc->comp_params[icomp->param_start + ip];
                        if (doc->string_lens[icp->name_str] == doc->string_lens[pname_s] &&
                            memcmp(doc->strings[icp->name_str], doc->strings[pname_s], doc->string_lens[pname_s]) == 0) {
                            if ((imask & (1ull << ip)) != 0ull) mask |= (1ull << slot);
                            break;
                        }
                    }
                }
            }
        }
    }
    for (ch = n->first_child_idx; ch != UINT32_MAX; ch = doc->nodes[ch].next_sibling_idx) {
        mask |= sema_comp_writable_walk_(S, ch, depth + 1u, out_trunc);
    }
    return mask;
}

static uint64_t sema_comp_twoway_writable_mask_(SemaCtx_ *S, uint32_t comp_idx, uint32_t depth, bool *out_trunc)
{
    LnvlSemaComp *c;
    uint64_t mask;
    bool trunc = false;
    if (comp_idx >= S->doc->comp_count) return 0ull;
    if (depth >= LNVL_MAX_NESTING_DEPTH) {
        if (out_trunc != NULL) *out_trunc = true;
        return 0ull;
    }
    c = &S->doc->comps[comp_idx];
    if (c->template_root_node == UINT32_MAX) return 0ull;
    if (c->twoway_writable_state == 2u) return c->twoway_writable_mask;
    if (c->twoway_writable_state == 1u) return 0ull;
    c->twoway_writable_state = 1u;
    mask = sema_comp_writable_walk_(S, c->template_root_node, depth, &trunc);
    if (trunc) {
        S->doc->comps[comp_idx].twoway_writable_state = 0u;
        if (out_trunc != NULL) *out_trunc = true;
    } else {
        S->doc->comps[comp_idx].twoway_writable_mask = mask;
        S->doc->comps[comp_idx].twoway_writable_state = 2u;
    }
    return mask;
}

static bool sema_comp_param_is_twoway_writable_(SemaCtx_ *S, uint32_t comp_idx, uint32_t param_slot)
{
    if (param_slot >= 64u) return false;
    return (sema_comp_twoway_writable_mask_(S, comp_idx, 0u, NULL) & (1ull << param_slot)) != 0ull;
}

bool sema_analyze_ui_node_(SemaCtx_ *S, LnvlNodeView node, uint32_t parent_idx,
                           SemaScope_ *scope, uint32_t *out_node_idx)
{
    LnvlStr tname = { NULL, 0u };
    LnvlRange nrange = lnvl_node_range(node);
    LnvlSemaNode sn;
    uint32_t nidx = UINT32_MAX;
    int32_t widx = -1, cidx = -1;
    LnvlRedNode rnode = lnvl_node_as_red(node);
    uint32_t rcnt = lnvl_red_child_count(rnode);
    uint32_t fcnt = 0u;
    uint32_t ccnt = 0u;
    uint32_t first_f = rcnt, last_f = 0u;
    uint32_t first_c = rcnt, last_c = 0u;
    bool has_dc_field = false;
    uint32_t i;
    char *composed_dc = NULL;
    size_t composed_dc_len = 0u;
    const char *prev_dc = scope->data_context;
    bool prev_in_repeat = scope->in_repeat;
    const char *prev_rep_items = scope->repeat_items_path;
    uint32_t tmp_classes[LNVL_SEMA_MAX_CLASSES];
    uint32_t tmp_class_cnt = 0u;
    bool inc_eligible = false;
    uint8_t inc_ctx_flags = 0u;
    uint32_t inc_diag_mark = 0u, inc_lint_mark = 0u, inc_id_mark = 0u, inc_total_mark = 0u;
    bool inc_prev_dup = false;
    bool inc_prev_scroll = S->inc_in_scroll_view;
    bool inc_prev_pw_auto = S->inc_parent_w_auto;
    bool inc_prev_ph_auto = S->inc_parent_h_auto;

    /* Per-node temporary arrays so prop/event assigns stay contiguous even when NODE-typed props recurse.
     * Small stack fast-path (<= 8 fields) avoids per-node heap allocs without bloating recursion frames. */
    LnvlSemaPropAssign   stack_props[8];
    LnvlSemaEventAssign  stack_events[8];
    LnvlSemaPropAssign  *local_props = NULL;
    uint32_t             local_prop_cnt = 0u;
    LnvlSemaEventAssign *local_events = NULL;
    uint32_t             local_event_cnt = 0u;
    bool                 heap_locals = false;
    bool                 slot_target_bad = false;
    const bool           in_comp_call = parent_idx != UINT32_MAX && S->doc->nodes[parent_idx].kind == LNVL_SNODE_COMPONENT_REF;

    if (S->inc_new != NULL && parent_idx != UINT32_MAX && scope == S->inc_root_scope
        && !scope->in_component && !scope->in_repeat && scope->data_context == NULL
        && rnode.green != NULL && rnode.green->kind == LNVL_CST_NODE
        && S->doc->comp_count == 0u) {
        inc_eligible = true;
        inc_ctx_flags = (uint8_t)((S->inc_in_scroll_view ? 1u : 0u)
                                | (S->inc_parent_w_auto ? 2u : 0u)
                                | (S->inc_parent_h_auto ? 4u : 0u));
        if (sema_inc_try_hit_(S, &rnode, nrange, scope, inc_ctx_flags)) {
            if (out_node_idx != NULL) *out_node_idx = UINT32_MAX;
            return !S->oom;
        }
        inc_diag_mark = S->diags->count;
        inc_lint_mark = S->inc_lint_diags != NULL ? S->inc_lint_diags->count : 0u;
        inc_id_mark = S->inc_rec_id_cnt;
        inc_total_mark = S->inc_total_nodes;
        inc_prev_dup = S->inc_had_dup_id;
        S->inc_had_dup_id = false;
    }

    for (i = 0u; i < rcnt; i++) {
        LnvlRedNode rc = lnvl_red_child(rnode, i);
        if (lnvl_red_is_null(rc)) continue;
        if (rc.green->kind == LNVL_CST_TYPE_NAME && tname.data == NULL) {
            tname = lnvl_red_text(rc);
        } else if (rc.green->kind == LNVL_CST_FIELD) {
            if (fcnt == 0u) first_f = i;
            last_f = i + 1u;
            fcnt++;
            if (!has_dc_field && rc.green->text_len >= 12u) {
                LnvlFieldView fv = lnvl_red_as_field(rc);
                bool brk = false;
                LnvlStr key = lnvl_field_key(fv, &brk);
                if (!brk && key.len == 11u && memcmp(key.data, "dataContext", 11) == 0) {
                    has_dc_field = true;
                }
            }
        } else if (rc.green->kind == LNVL_CST_NODE) {
            if (ccnt == 0u) first_c = i;
            last_c = i + 1u;
            ccnt++;
        }
    }

    memset(&sn, 0, sizeof(sn));
    sn.parent_idx = parent_idx;
    sn.first_child_idx = UINT32_MAX;
    sn.next_sibling_idx = UINT32_MAX;
    sn.sym_widget = UINT32_MAX;
    sn.repeat_items_bcod = UINT32_MAX;
    sn.inline_style_idx = UINT32_MAX;
    sn.machine_idx = UINT32_MAX;
    sn.src_off = nrange.offset;
    sn.src_len = nrange.length;
    sn.src_file_str = S->cur_file_str;
    if (S->cur_cst != NULL) lnvl_cst_offset_to_line_col(S->cur_cst, nrange.offset, &sn.src_line, &sn.src_col);

    /* Determine node kind: Repeat / Slot / built-in Widget / Component ref */
    if (tname.len == 6u && memcmp(tname.data, "Repeat", 6) == 0) {
        sn.kind = LNVL_SNODE_REPEAT;
    } else if (tname.len == 4u && memcmp(tname.data, "Slot", 4) == 0) {
        sn.kind = LNVL_SNODE_SLOT;
        if (!scope->in_component) {
            sema_diag_(S, "LNVL3001", LNVL_SEMA_DIAG_ERROR, nrange,
                       "Slot is only valid inside a Component template",
                       "move Slot inside a { Component; ... } template");
        } else if (parent_idx == UINT32_MAX) {
            sema_diag_(S, "LNVL3007", LNVL_SEMA_DIAG_ERROR, nrange,
                       "Slot cannot be the root node of a Component template",
                       "wrap Slot inside a container widget such as { Panel; { Slot; }; } or { Column; { Slot; }; }");
        } else if (S->doc->nodes[parent_idx].kind == LNVL_SNODE_REPEAT) {
            sema_diag_(S, "LNVL3007", LNVL_SEMA_DIAG_ERROR, nrange,
                       "Slot cannot be the direct item template of Repeat",
                       "wrap Slot inside a container widget such as { Column; { Slot; }; }");
        }
    } else {
        widx = sema_find_widget_(S->schema, tname.data, tname.len);
        if (widx >= 0) {
            if (S->schema->widgets[widx].is_abstract) {
                char msg[224];
                snprintf(msg, sizeof(msg), "abstract widget '%.*s' cannot be instantiated directly",
                         (int)tname.len, tname.data);
                sema_diag_(S, "LNVL3001", LNVL_SEMA_DIAG_ERROR, nrange, msg, NULL);
            }
            sn.kind = LNVL_SNODE_WIDGET;
            if (!sema_intern_sym_(S, LNVL_SYM_WIDGET, tname.data, tname.len, LNVL_VTYPE_NONE, false, &sn.sym_widget)) {
                return false;
            }
        } else {
            cidx = sema_find_comp_(S, tname.data, tname.len);
            if (cidx >= 0) {
                if (S->comp_info[cidx].visiting) {
                    char msg[224];
                    snprintf(msg, sizeof(msg), "cyclic component reference to '%.*s' (RFC-0015 §2.6)",
                             (int)tname.len, tname.data);
                    sema_diag_(S, "LNVL3009", LNVL_SEMA_DIAG_ERROR, nrange, msg, NULL);
                }
                sn.kind = LNVL_SNODE_COMPONENT_REF;
                sn.sym_widget = (uint32_t)cidx;
            } else {
                const char *sug = sema_suggest_widget_(S, tname.data, tname.len);
                char msg[224];
                snprintf(msg, sizeof(msg), "unknown widget or component '%.*s'", (int)tname.len, tname.data);
                sema_unknown_widget_(S, nrange, msg, sug, true);
                sn.kind = LNVL_SNODE_WIDGET;
                (void)sema_intern_sym_(S, LNVL_SYM_WIDGET, tname.data, tname.len, LNVL_VTYPE_NONE, false, &sn.sym_widget);
            }
        }
    }

    /* Pre-scan dataContext so bindings on this node & its children see it! */
    if (has_dc_field) {
        for (i = first_f; i < last_f; i++) {
            LnvlFieldView fv = lnvl_red_as_field(lnvl_red_child(rnode, i));
            bool brk = false;
            LnvlStr key;
            if (lnvl_field_is_null(fv)) continue;
            key = lnvl_field_key(fv, &brk);
        if (!brk && key.len == 11u && memcmp(key.data, "dataContext", 11) == 0) {
            char *dc = NULL;
            size_t dcl = 0u;
            if (!sema_decode_str_view_(S, lnvl_field_value(fv), &dc, &dcl) || !lnvl_bind_validate_path(dc, dcl)) {
                if (dc != NULL) lnv_free(S->alloc, dc, dcl + 1u, 1u);
                if (S->oom) {
                    scope->data_context = prev_dc;
                    if (composed_dc != NULL) lnv_free(S->alloc, composed_dc, composed_dc_len + 1u, 1u);
                    return false;
                }
                sema_diag_(S, "LNVL4001", LNVL_SEMA_DIAG_ERROR, lnvl_field_range(fv),
                           "dataContext must be a valid static model path string", NULL);
            } else {
                if (composed_dc != NULL) {
                    lnv_free(S->alloc, composed_dc, composed_dc_len + 1u, 1u);
                    composed_dc = NULL;
                    composed_dc_len = 0u;
                }
                if (prev_dc != NULL && prev_dc[0] != '\0') {
                    size_t pl = strlen(prev_dc);
                    composed_dc_len = pl + 1u + dcl;
                    composed_dc = (char *)lnv_alloc(S->alloc, composed_dc_len + 1u, 1u);
                    if (composed_dc == NULL) {
                        lnv_free(S->alloc, dc, dcl + 1u, 1u);
                        S->oom = true;
                        scope->data_context = prev_dc;
                        return false;
                    }
                    memcpy(composed_dc, prev_dc, pl);
                    composed_dc[pl] = '.';
                    memcpy(composed_dc + pl + 1u, dc, dcl);
                    composed_dc[composed_dc_len] = '\0';
                    lnv_free(S->alloc, dc, dcl + 1u, 1u);
                    scope->data_context = composed_dc;
                    if (!sema_intern_(S, composed_dc, composed_dc_len, &sn.data_context_str)) {
                        scope->data_context = prev_dc;
                        lnv_free(S->alloc, composed_dc, composed_dc_len + 1u, 1u);
                        return false;
                    }
                } else {
                    composed_dc = dc;
                    composed_dc_len = dcl;
                    scope->data_context = composed_dc;
                    if (!sema_intern_(S, composed_dc, composed_dc_len, &sn.data_context_str)) {
                        scope->data_context = prev_dc;
                        lnv_free(S->alloc, composed_dc, composed_dc_len + 1u, 1u);
                        return false;
                    }
                }
            }
        }
        }
    }

    /* Reserve preorder slot in doc->nodes NOW so children point to our exact parent_idx! */
    if (S->inc_new != NULL && S->inc_total_nodes >= LNVL_SEMA_MAX_NODES) {
        sema_diag_(S, "LNVL3000", LNVL_SEMA_DIAG_ERROR, nrange, "document exceeds maximum node count (200000)", NULL);
        scope->data_context = prev_dc;
        if (composed_dc != NULL) lnv_free(S->alloc, composed_dc, composed_dc_len + 1u, 1u);
        return false;
    }
    if (!sema_push_node_(S, &sn, &nidx)) {
        scope->data_context = prev_dc;
        if (composed_dc != NULL) lnv_free(S->alloc, composed_dc, composed_dc_len + 1u, 1u);
        return false;
    }
    if (S->inc_new != NULL) S->inc_total_nodes++;
    if (out_node_idx != NULL) *out_node_idx = nidx;

    if (fcnt > 0u) {
        if (fcnt <= 8u) {
            local_props = stack_props;
            local_events = stack_events;
        } else {
            heap_locals = true;
            local_props = (LnvlSemaPropAssign *)lnv_alloc(S->alloc, (size_t)fcnt * sizeof(LnvlSemaPropAssign),
                                                          LNV_ALIGNOF(LnvlSemaPropAssign));
            local_events = (LnvlSemaEventAssign *)lnv_alloc(S->alloc, (size_t)fcnt * sizeof(LnvlSemaEventAssign),
                                                            LNV_ALIGNOF(LnvlSemaEventAssign));
            if (local_props == NULL || local_events == NULL) {
                S->oom = true;
                if (local_props != NULL) lnv_free(S->alloc, local_props, (size_t)fcnt * sizeof(LnvlSemaPropAssign), LNV_ALIGNOF(LnvlSemaPropAssign));
                if (local_events != NULL) lnv_free(S->alloc, local_events, (size_t)fcnt * sizeof(LnvlSemaEventAssign), LNV_ALIGNOF(LnvlSemaEventAssign));
                scope->data_context = prev_dc;
                if (composed_dc != NULL) lnv_free(S->alloc, composed_dc, composed_dc_len + 1u, 1u);
                return false;
            }
        }
    }

    /* Analyze fields (single O(rcnt) pass over red children) */
    if (fcnt > 0u) for (i = first_f; i < last_f; i++) {
        LnvlFieldView fv = lnvl_red_as_field(lnvl_red_child(rnode, i));
        bool brk = false;
        LnvlStr raw_key;
        LnvlValueView fval;
        LnvlRange frange;
        if (lnvl_field_is_null(fv)) continue;
        raw_key = lnvl_field_key(fv, &brk);
        fval = lnvl_field_value(fv);
        frange = lnvl_field_range(fv);

        /* Named slot target on direct children of a Component invocation (KI-1310). A Slot has a name of its own there. */
        if (in_comp_call && sn.kind != LNVL_SNODE_SLOT && !brk && raw_key.len == 4u && memcmp(raw_key.data, "slot", 4) == 0) {
            char *ss = NULL; size_t sl = 0u;
            if (!sema_decode_str_view_(S, fval, &ss, &sl) || sl == 0u) {
                if (ss != NULL) lnv_free(S->alloc, ss, sl + 1u, 1u);
                sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(fval),
                           "slot target expects a non-empty String",
                           "set slot = \"slotName\" matching a named { Slot; name = \"slotName\"; } in the Component");
                slot_target_bad = true;
            } else {
                (void)sema_intern_(S, ss, sl, &sn.slot_name_str);
                lnv_free(S->alloc, ss, sl + 1u, 1u);
            }
            continue;
        }

        /* Handle Repeat fields */
        if (sn.kind == LNVL_SNODE_REPEAT) {
            if (!brk && raw_key.len == 5u && memcmp(raw_key.data, "items", 5) == 0) {
                bool is_b = false;
                uint32_t bidx = 0u;
                if (lnvl_value_kind(fval) != LNVL_VAL_INTRINSIC
                    || lnvl_intrinsic_kind(lnvl_value_as_intrinsic(fval)) != LNVL_INTRINSIC_BIND) {
                    sema_diag_(S, "LNVL4001", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(fval),
                               "Repeat.items must be a pure static path bind \"...\"", NULL);
                } else if (sema_parse_typed_value_(S, fval, LNVL_VTYPE_NONE, NULL, scope, true, &is_b, &bidx) && is_b) {
                    if (!S->doc->bcods[bidx].is_pure_path) {
                        sema_diag_(S, "LNVL4003", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(fval),
                                   "Repeat.items must be a pure static model path", NULL);
                    } else {
                        sn.repeat_items_bcod = bidx;
                        if (S->doc->bcods[bidx].dep_count > 0u) {
                            uint32_t ds = S->doc->u32_pool[S->doc->bcods[bidx].dep_start];
                            scope->repeat_items_path = S->doc->strings[ds];
                        }
                    }
                }
            } else if (!brk && raw_key.len == 3u && memcmp(raw_key.data, "key", 3) == 0) {
                char *ks = NULL; size_t kl = 0u;
                if (!sema_decode_str_view_(S, fval, &ks, &kl) || kl == 0u) {
                    if (ks != NULL) lnv_free(S->alloc, ks, kl + 1u, 1u);
                    sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(fval), "Repeat.key expects non-empty String", NULL);
                } else {
                    (void)sema_intern_(S, ks, kl, &sn.repeat_key_str);
                    lnv_free(S->alloc, ks, kl + 1u, 1u);
                }
            } else {
                sema_diag_(S, "LNVL3002", LNVL_SEMA_DIAG_ERROR, frange, "unknown field on Repeat (expected items or key)", NULL);
            }
            continue;
        }

        /* Handle Slot fields */
        if (sn.kind == LNVL_SNODE_SLOT) {
            if (!brk && raw_key.len == 4u && memcmp(raw_key.data, "name", 4) == 0) {
                char *ss = NULL; size_t sl = 0u;
                if (!sema_decode_str_view_(S, fval, &ss, &sl) || sl == 0u) {
                    if (ss != NULL) lnv_free(S->alloc, ss, sl + 1u, 1u);
                    sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(fval), "Slot.name expects non-empty String", NULL);
                    slot_target_bad = true;
                } else {
                    (void)sema_intern_(S, ss, sl, &sn.slot_name_str);
                    lnv_free(S->alloc, ss, sl + 1u, 1u);
                }
            } else {
                sema_diag_(S, "LNVL3002", LNVL_SEMA_DIAG_ERROR, frange, "unknown field on Slot (expected name)",
                           in_comp_call ? "a Slot goes into the Slot of the same name; for another one, put it in a container: "
                                          "{ Column; slot = \"other\"; { Slot; name = \"mine\"; }; }"
                                        : NULL);
            }
            continue;
        }

        /* Skip root-only `uses`/`model` (already processed at document level) and `dataContext`. */
        if (!brk && raw_key.len == 11u && memcmp(raw_key.data, "dataContext", 11) == 0) continue;
        if (!brk && parent_idx == UINT32_MAX && ((raw_key.len == 4u && memcmp(raw_key.data, "uses", 4) == 0)
                                                 || (raw_key.len == 5u && memcmp(raw_key.data, "model", 5) == 0))) {
            continue;
        }

        /* Universal fields: id, class, when, style */
        if (!brk && raw_key.len == 2u && memcmp(raw_key.data, "id", 2) == 0) {
            char *ids = NULL; size_t idl = 0u;
            if (!sema_decode_str_view_(S, fval, &ids, &idl) || !sema_check_valid_id_(ids, idl)) {
                if (ids != NULL) lnv_free(S->alloc, ids, idl + 1u, 1u);
                sema_diag_(S, "LNVL3010", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(fval),
                           "id must be a non-empty string without '/' or whitespace (RFC-0015 §2.6)", NULL);
            } else {
                uint32_t sidx = 0u;
                if (sema_intern_(S, ids, idl, &sidx)) {
                    (void)sema_record_scope_id_(S, scope, sidx, lnvl_value_range(fval));
                    sn.id_str = sidx;
                }
                lnv_free(S->alloc, ids, idl + 1u, 1u);
            }
            continue;
        }
        if (!brk && raw_key.len == 5u && memcmp(raw_key.data, "class", 5) == 0) {
            if (lnvl_value_kind(fval) == LNVL_VAL_STRING) {
                char *cs = NULL; size_t cl = 0u; uint32_t sidx = 0u;
                if (sema_decode_str_view_(S, fval, &cs, &cl) && cl > 0u) {
                    if (tmp_class_cnt < LNVL_SEMA_MAX_CLASSES && sema_intern_(S, cs, cl, &sidx)) {
                        tmp_classes[tmp_class_cnt++] = sidx;
                    }
                    lnv_free(S->alloc, cs, cl + 1u, 1u);
                } else {
                    if (cs != NULL) lnv_free(S->alloc, cs, cl + 1u, 1u);
                    sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(fval), "class expects non-empty String or list", NULL);
                }
            } else if (lnvl_value_kind(fval) == LNVL_VAL_TABLE) {
                LnvlTableView ctb = lnvl_value_as_table(fval);
                uint32_t kcnt = lnvl_table_item_count(ctb), j;
                if (kcnt > LNVL_SEMA_MAX_CLASSES) {
                    sema_diag_(S, "LNVL3004", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(fval),
                               "node exceeds maximum of 32 style classes", NULL);
                }
                for (j = 0u; j < kcnt && tmp_class_cnt < LNVL_SEMA_MAX_CLASSES; j++) {
                    char *cs = NULL; size_t cl = 0u; uint32_t sidx = 0u;
                    if (!lnvl_table_item_is_field(ctb, j)
                        && sema_decode_str_view_(S, lnvl_table_item_as_value(ctb, j), &cs, &cl) && cl > 0u) {
                        if (sema_intern_(S, cs, cl, &sidx)) tmp_classes[tmp_class_cnt++] = sidx;
                        lnv_free(S->alloc, cs, cl + 1u, 1u);
                    } else {
                        if (cs != NULL) lnv_free(S->alloc, cs, cl + 1u, 1u);
                        sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(fval), "class list items must be non-empty Strings", NULL);
                    }
                }
            } else {
                sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(fval), "class expects String or String list", NULL);
            }
            continue;
        }
        if (!brk && raw_key.len == 4u && memcmp(raw_key.data, "when", 4) == 0) {
            bool is_b = false;
            uint32_t wv = 0u;
            if (sema_parse_typed_value_(S, fval, LNVL_VTYPE_BOOL, NULL, scope, true, &is_b, &wv)) {
                sn.has_when = 1u;
                sn.when_is_bind = is_b ? 1u : 0u;
                sn.when_val_or_bcod = wv;
            }
            continue;
        }
        if (!brk && raw_key.len == 5u && memcmp(raw_key.data, "style", 5) == 0) {
            LnvlValueView sv = fval;
            if (lnvl_value_kind(sv) == LNVL_VAL_INTRINSIC
                && lnvl_intrinsic_kind(lnvl_value_as_intrinsic(sv)) == LNVL_INTRINSIC_STYLE
                && lnvl_intrinsic_arg_count(lnvl_value_as_intrinsic(sv)) == 1u) {
                sv = lnvl_intrinsic_arg(lnvl_value_as_intrinsic(sv), 0u);
            }
            if (lnvl_value_kind(sv) != LNVL_VAL_TABLE) {
                sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(fval),
                           "style expects style { ... }", NULL);
            } else {
                (void)sema_parse_inline_style_table_(S, lnvl_value_as_table(sv), widx, scope, &sn.inline_style_idx);
            }
            continue;
        }

        if (!brk && raw_key.len == 7u && memcmp(raw_key.data, "machine", 7) == 0) {
            if (sn.kind == LNVL_SNODE_COMPONENT_REF) {
                sema_diag_(S, "LNVL3002", LNVL_SEMA_DIAG_ERROR, frange, "the use of a component cannot have a state machine",
                           "write it into the component, or on a container around it");
            } else if (S->machine == NULL) {
                sema_diag_(S, "LNVL3015", LNVL_SEMA_DIAG_ERROR, frange, "this program has not enabled state machines",
                           "call lnv_layout_enable_machines(ui) once, before the layout is loaded");
            } else if (!S->machine(S, node, nidx, fval, scope, &sn.machine_idx)) {
                break;
            }
            continue;
        }

        /* Component invocation parameters */
        if (sn.kind == LNVL_SNODE_COMPONENT_REF && !brk) {
            const LnvlSemaComp *comp = &S->doc->comps[cidx];
            uint32_t p;
            bool matched_param = false;
            for (p = 0u; p < comp->param_count; p++) {
                const LnvlSemaCompParam *cp = &S->doc->comp_params[comp->param_start + p];
                if (S->doc->string_lens[cp->name_str] == raw_key.len
                    && memcmp(S->doc->strings[cp->name_str], raw_key.data, raw_key.len) == 0) {
                    bool is_b = false;
                    uint32_t vidx = 0u, psym = 0u;
                    if (sema_parse_typed_value_(S, fval, cp->vtype, NULL, scope, true, &is_b, &vidx)
                        && sema_intern_sym_(S, LNVL_SYM_PROP, raw_key.data, raw_key.len, cp->vtype, false, &psym)) {
                        if (is_b && vidx < S->doc->bcod_count
                            && S->doc->bcods[vidx].mode == LNVL_BIND_MODE_TWOWAY
                            && (S->opts == NULL || !S->opts->disable_lint)
                            && !sema_comp_param_is_twoway_writable_(S, (uint32_t)cidx, p)) {
                            char msg[224], hint[224];
                            snprintf(msg, sizeof(msg),
                                     "twoway parameter '%.*s' of '%.*s' is read-only (never assigned directly to a writable property)",
                                     (int)raw_key.len, raw_key.data, (int)tname.len, tname.data);
                            snprintf(hint, sizeof(hint),
                                     "assign param \"%.*s\" directly to a bindable property in '%.*s', or use mode = \"oneway\"",
                                     (int)raw_key.len, raw_key.data, (int)tname.len, tname.data);
                            sema_diag_(S, "LNVL6007", LNVL_SEMA_DIAG_WARNING, frange, msg, hint);
                        }
                        local_props[local_prop_cnt].sym_prop = psym;
                        local_props[local_prop_cnt].is_bind = is_b ? 1u : 0u;
                        local_props[local_prop_cnt].val_or_bcod = vidx;
                        local_props[local_prop_cnt].src_off = frange.offset;
                        local_props[local_prop_cnt].src_len = frange.length;
                        local_prop_cnt++;
                    }
                    matched_param = true;
                    break;
                }
            }
            if (matched_param) continue;
            /* Also allow Node base properties on Component root (e.g. width/margin) */
            widx = sema_find_widget_(S->schema, "Node", 4u);
        }

        /* Attached property `["Grid.row"] = 1` (RFC-0015 §2.1 & RFC-0011 §4.2) */
        if (brk) {
            char *ak = NULL;
            size_t akl = 0u;
            int32_t pidx;
            LnvResult ur = lnvl_unescape_string(S->alloc, raw_key, &ak, &akl);
            if (ur != LNV_OK) {
                if (ur == LNV_ERR_OUT_OF_MEMORY) { S->oom = true; break; }
                continue;
            }
            pidx = sema_find_attached_prop_(S->schema, ak, akl);
            if (pidx < 0) {
                const char *sug = sema_suggest_prop_(S->schema, widx >= 0 ? widx : 0, ak, akl);
                char msg[224], hint[160], repl[96];
                snprintf(msg, sizeof(msg), "unknown attached property '%.*s'", (int)akl, ak);
                if (sug != NULL) {
                    snprintf(hint, sizeof(hint), "did you mean '[\"%s\"]'?", sug);
                    snprintf(repl, sizeof(repl), "[\"%s\"]", sug);
                    sema_diag_fix_(S, "LNVL3002", LNVL_SEMA_DIAG_ERROR, frange, msg, hint,
                                   lnvl_range_make_(frange.offset, (uint32_t)raw_key.len + 2u), repl);
                } else {
                    sema_diag_(S, "LNVL3002", LNVL_SEMA_DIAG_ERROR, frange, msg, NULL);
                }
                lnv_free(S->alloc, ak, akl + 1u, 1u);
                continue;
            }
            if (!sema_refuse_c_only_(S, &S->schema->props[pidx], frange)) {
                const LnvlSchemaProp *pm = &S->schema->props[pidx];
                bool is_b = false;
                uint32_t vidx = 0u, psym = 0u;
                if ((pm->flags & LNVL_PROP_FLAG_DEPRECATED) != 0u && (S->opts == NULL || !S->opts->disable_lint)) {
                    char msg[224];
                    snprintf(msg, sizeof(msg), "property '%s' is deprecated", pm->name);
                    sema_diag_(S, "LNVL6006", LNVL_SEMA_DIAG_WARNING, frange, msg, NULL);
                }
                if (sema_parse_typed_value_(S, fval, pm->value_type, pm, scope, true, &is_b, &vidx)
                    && sema_intern_sym_(S, LNVL_SYM_PROP, pm->name, strlen(pm->name), pm->value_type, true, &psym)) {
                    local_props[local_prop_cnt].sym_prop = psym;
                    local_props[local_prop_cnt].is_bind = is_b ? 1u : 0u;
                    local_props[local_prop_cnt].val_or_bcod = vidx;
                    local_props[local_prop_cnt].src_off = frange.offset;
                    local_props[local_prop_cnt].src_len = frange.length;
                    local_prop_cnt++;
                }
            }
            lnv_free(S->alloc, ak, akl + 1u, 1u);
            continue;
        }

        /* Events (`on*` prefix) */
        if (raw_key.len >= 3u && raw_key.data[0] == 'o' && raw_key.data[1] == 'n'
            && raw_key.data[2] >= 'A' && raw_key.data[2] <= 'Z') {
            int32_t eidx = (widx >= 0) ? sema_find_event_for_widget_(S->schema, widx, raw_key.data, raw_key.len) : -1;
            if (widx < 0 && sn.kind == LNVL_SNODE_WIDGET) continue; /* nobody knows the widget: LNVL3001 has said so */
            if (eidx < 0) {
                char msg[224];
                snprintf(msg, sizeof(msg), "'%.*s' has no event '%.*s'",
                         (int)tname.len, tname.data, (int)raw_key.len, raw_key.data);
                sema_diag_(S, "LNVL3008", LNVL_SEMA_DIAG_ERROR, frange, msg, NULL);
                continue;
            }
            {
                const LnvlSchemaEvent *em = &S->schema->events[eidx];
                uint32_t esym = 0u, tstr = 0u;
                uint8_t is_cmd = 0u;
                if (!sema_parse_handler_(S, fval, &tstr, &is_cmd)) {
                    if (S->oom) break;
                    continue;
                }
                /* LNVL6005: suggest `command = cmd "..."` on controls that declare a `command` property */
                if (is_cmd != 0u && (S->opts == NULL || !S->opts->disable_lint)
                    && widx >= 0 && sema_find_prop_for_widget_(S->schema, widx, "command", 7u) >= 0) {
                    sema_diag_(S, "LNVL6005", LNVL_SEMA_DIAG_HINT, frange,
                               "prefer setting command = cmd \"...\" directly instead of onClick = cmd \"...\"",
                               "command property automatically syncs disabled state and shortcut hint");
                }
                if (sema_intern_sym_(S, LNVL_SYM_EVENT, em->name, strlen(em->name), LNVL_VTYPE_NONE, false, &esym)) {
                    local_events[local_event_cnt].sym_event = esym;
                    local_events[local_event_cnt].is_cmd = is_cmd;
                    local_events[local_event_cnt].target_str = tstr;
                    local_event_cnt++;
                }
            }
            continue;
        }

        /* Standard own/inherited property */
        if (widx >= 0) {
            int32_t pidx = sema_find_prop_for_widget_(S->schema, widx, raw_key.data, raw_key.len);
            if (pidx < 0) {
                const char *sug = sema_suggest_prop_(S->schema, widx, raw_key.data, raw_key.len);
                char msg[224], hint[160];
                snprintf(msg, sizeof(msg), "'%.*s' has no property '%.*s'",
                         (int)tname.len, tname.data, (int)raw_key.len, raw_key.data);
                if (sug != NULL) {
                    snprintf(hint, sizeof(hint), "did you mean '%s'?", sug);
                    sema_diag_fix_(S, "LNVL3002", LNVL_SEMA_DIAG_ERROR, frange, msg, hint,
                                   lnvl_range_make_(frange.offset, raw_key.len), sug);
                } else {
                    sema_diag_(S, "LNVL3002", LNVL_SEMA_DIAG_ERROR, frange, msg, NULL);
                }
                continue;
            }
            if (!sema_refuse_c_only_(S, &S->schema->props[pidx], frange)) {
                const LnvlSchemaProp *pm = &S->schema->props[pidx];
                bool is_b = false;
                uint32_t vidx = 0u, psym = 0u;
                if ((pm->flags & LNVL_PROP_FLAG_DEPRECATED) != 0u && (S->opts == NULL || !S->opts->disable_lint)) {
                    char msg[224];
                    snprintf(msg, sizeof(msg), "property '%s' is deprecated", pm->name);
                    sema_diag_(S, "LNVL6006", LNVL_SEMA_DIAG_WARNING, frange, msg, NULL);
                }
                if (sema_parse_typed_value_(S, fval, pm->value_type, pm, scope, true, &is_b, &vidx)
                    && sema_intern_sym_(S, LNVL_SYM_PROP, pm->name, strlen(pm->name), pm->value_type, false, &psym)) {
                    local_props[local_prop_cnt].sym_prop = psym;
                    local_props[local_prop_cnt].is_bind = is_b ? 1u : 0u;
                    local_props[local_prop_cnt].val_or_bcod = vidx;
                    local_props[local_prop_cnt].src_off = frange.offset;
                    local_props[local_prop_cnt].src_len = frange.length;
                    local_prop_cnt++;
                }
            }
        }
    }

    /* Validate Repeat required `items` field */
    if (sn.kind == LNVL_SNODE_REPEAT && sn.repeat_items_bcod == UINT32_MAX) {
        sema_diag_(S, "LNVL4001", LNVL_SEMA_DIAG_ERROR, nrange,
                   "Repeat is missing required 'items = bind \"...\"' field", NULL);
    }

    if (!slot_target_bad && !S->oom) {
        if (sn.kind == LNVL_SNODE_SLOT && scope->in_component) sema_note_slot_(S, sn.slot_name_str, nrange);
        if (in_comp_call) sema_check_slot_target_(S, &sn, S->doc->nodes[parent_idx].sym_widget, nrange);
    }

    /* Content model check (LNVL3007) */
    if (sn.kind == LNVL_SNODE_REPEAT) {
        if (ccnt != 1u) {
            sema_diag_(S, "LNVL3007", LNVL_SEMA_DIAG_ERROR, nrange,
                       "Repeat must contain exactly one item template child node", NULL);
        }
        scope->in_repeat = true;
    } else if (sn.kind == LNVL_SNODE_SLOT) {
        if (ccnt > 0u) {
            sema_diag_(S, "LNVL3007", LNVL_SEMA_DIAG_ERROR, nrange, "Slot cannot contain child nodes", NULL);
        }
    } else if (sn.kind == LNVL_SNODE_WIDGET && widx >= 0) {
        LnvlSchemaContentModel cm = S->schema->widgets[widx].content_model;
        if (cm == LNVL_CONTENT_NONE && ccnt > 0u) {
            char msg[224];
            snprintf(msg, sizeof(msg), "'%.*s' does not accept child nodes (content model: none)",
                     (int)tname.len, tname.data);
            sema_diag_(S, "LNVL3007", LNVL_SEMA_DIAG_ERROR, nrange, msg, NULL);
        } else if (cm == LNVL_CONTENT_SINGLE && ccnt > 1u) {
            char msg[224];
            snprintf(msg, sizeof(msg), "'%.*s' accepts at most 1 child node (content model: single), got %u",
                     (int)tname.len, tname.data, ccnt);
            sema_diag_(S, "LNVL3007", LNVL_SEMA_DIAG_ERROR, nrange, msg, NULL);
        }
    }

    /* Commit classes, props, events contiguously into S->doc pools */
    if (tmp_class_cnt > 0u) {
        sn.class_start = S->doc->u32_count;
        sn.class_count = tmp_class_cnt;
        for (i = 0u; i < tmp_class_cnt; i++) {
            uint32_t dummy = 0u;
            if (!sema_push_u32_(S->doc, tmp_classes[i], &dummy)) { S->oom = true; break; }
        }
    }
    if (local_prop_cnt > 0u) {
        sn.prop_start = S->doc->prop_assign_count;
        sn.prop_count = local_prop_cnt;
        for (i = 0u; i < local_prop_cnt; i++) {
            if (!sema_push_prop_assign_(S, &local_props[i])) break;
        }
    }
    if (local_event_cnt > 0u) {
        sn.event_start = S->doc->event_assign_count;
        sn.event_count = local_event_cnt;
        for (i = 0u; i < local_event_cnt; i++) {
            if (!sema_push_event_assign_(S, &local_events[i])) break;
        }
    }

    if (heap_locals) {
        if (local_props != NULL) lnv_free(S->alloc, local_props, (size_t)fcnt * sizeof(LnvlSemaPropAssign), LNV_ALIGNOF(LnvlSemaPropAssign));
        if (local_events != NULL) lnv_free(S->alloc, local_events, (size_t)fcnt * sizeof(LnvlSemaEventAssign), LNV_ALIGNOF(LnvlSemaEventAssign));
    }

    /* Write back node header BEFORE recursing into children */
    S->doc->nodes[nidx] = sn;

    /* In incremental diagnostics mode, run local lint in pre-order (matching sema_run_lint_) and
     * propagate ScrollView / auto-size parent context down to children. */
    if (S->inc_new != NULL) {
        bool my_w_auto = false, my_h_auto = false;
        bool my_w_fill = false, my_h_fill = false;
        bool has_text_prop = false, has_acc_prop = false, has_tip_prop = false;
        bool do_lint = !(S->opts != NULL && S->opts->disable_lint);
        uint32_t pi;

        for (pi = 0u; pi < sn.prop_count; pi++) {
            const LnvlSemaPropAssign *pa = &S->doc->prop_assigns[sn.prop_start + pi];
            uint32_t pstr = S->doc->syms[pa->sym_prop].name_str;
            const char *pn_s = S->doc->strings[pstr];
            size_t pn_l = S->doc->string_lens[pstr];
            if (pn_l == 5u && memcmp(pn_s, "width", 5) == 0) {
                if (pa->is_bind == 0u && pa->val_or_bcod < S->doc->val_count
                    && S->doc->vals[pa->val_or_bcod].kind == LNVL_VALP_LENGTH) {
                    uint8_t u = S->doc->vals[pa->val_or_bcod].u.length.unit;
                    if (u == LNVL_UNIT_AUTO) my_w_auto = true;
                    else if (u == LNVL_UNIT_FILL) my_w_fill = true;
                }
            } else if (pn_l == 6u && memcmp(pn_s, "height", 6) == 0) {
                if (pa->is_bind == 0u && pa->val_or_bcod < S->doc->val_count
                    && S->doc->vals[pa->val_or_bcod].kind == LNVL_VALP_LENGTH) {
                    uint8_t u = S->doc->vals[pa->val_or_bcod].u.length.unit;
                    if (u == LNVL_UNIT_AUTO) my_h_auto = true;
                    else if (u == LNVL_UNIT_FILL) my_h_fill = true;
                }
            } else if (pn_l == 4u && memcmp(pn_s, "text", 4) == 0) {
                has_text_prop = true;
            } else if (pn_l == 14u && memcmp(pn_s, "accessibleName", 14) == 0) {
                has_acc_prop = true;
            } else if (pn_l == 7u && memcmp(pn_s, "toolTip", 7) == 0) {
                has_tip_prop = true;
            }
        }

        if (do_lint) {
            if (sn.kind == LNVL_SNODE_REPEAT) {
                if (inc_prev_scroll) {
                    sema_emit_lint_diag_inc_(S, "LNVL6004", nrange,
                                             "Repeat inside ScrollView materializes all items at once",
                                             "consider ListView + LnvListModel for large or scrollable lists");
                }
            } else if (sn.kind == LNVL_SNODE_WIDGET) {
                if (tname.len == 5u && memcmp(tname.data, "Image", 5) == 0) {
                    if (!has_acc_prop && !has_tip_prop) {
                        sema_emit_lint_diag_inc_(S, "LNVL6002", nrange,
                                                 "Image is missing an accessible name",
                                                 "set accessibleName = \"...\" or toolTip = \"...\"");
                    }
                } else if (tname.len == 6u && memcmp(tname.data, "Button", 6) == 0) {
                    bool has_txt = has_text_prop || has_acc_prop || has_tip_prop;
                    if (!has_txt && ccnt > 0u) {
                        for (i = first_c; i < last_c; i++) {
                            LnvlNodeView ch = lnvl_red_as_node(lnvl_red_child(rnode, i));
                            if (!lnvl_node_is_null(ch)) {
                                LnvlStr ct = lnvl_node_type_name(ch);
                                if (ct.len == 4u && memcmp(ct.data, "Text", 4) == 0) {
                                    has_txt = true;
                                    break;
                                }
                            }
                        }
                    }
                    if (!has_txt) {
                        sema_emit_lint_diag_inc_(S, "LNVL6002", nrange,
                                                 "Button has no text or accessible label",
                                                 "set text = \"...\" or accessibleName = \"...\"");
                    }
                }
                if (parent_idx != UINT32_MAX) {
                    if (my_w_fill && inc_prev_pw_auto) {
                        sema_emit_lint_diag_inc_(S, "LNVL6003", nrange,
                                                 "child width = \"fill\" inside a parent with width = \"wrap\"/\"auto\"",
                                                 "give the parent a definite/fill width or change child width to \"wrap\"");
                    }
                    if (my_h_fill && inc_prev_ph_auto) {
                        sema_emit_lint_diag_inc_(S, "LNVL6003", nrange,
                                                 "child height = \"fill\" inside a parent with height = \"wrap\"/\"auto\"",
                                                 "give the parent a definite/fill height or change child height to \"wrap\"");
                    }
                }
            }
        }

        if (sn.kind == LNVL_SNODE_WIDGET && tname.len == 10u && memcmp(tname.data, "ScrollView", 10) == 0) {
            S->inc_in_scroll_view = true;
        }
        S->inc_parent_w_auto = (sn.kind == LNVL_SNODE_WIDGET) && my_w_auto;
        S->inc_parent_h_auto = (sn.kind == LNVL_SNODE_WIDGET) && my_h_auto;
    }

    /* Analyze children and link sibling chain (single O(rcnt) pass over red children) */
    if (ccnt > 0u) {
        uint32_t prev_child = UINT32_MAX;
        for (i = first_c; i < last_c; i++) {
            LnvlNodeView ch = lnvl_red_as_node(lnvl_red_child(rnode, i));
            uint32_t ch_idx = UINT32_MAX;
            if (lnvl_node_is_null(ch)) continue;
            if (!sema_analyze_ui_node_(S, ch, nidx, scope, &ch_idx)) break;
            if (ch_idx != UINT32_MAX) {
                if (prev_child == UINT32_MAX) {
                    S->doc->nodes[nidx].first_child_idx = ch_idx;
                } else {
                    S->doc->nodes[prev_child].next_sibling_idx = ch_idx;
                }
                prev_child = ch_idx;
            }
            S->doc->nodes[nidx].child_count++;
        }
    }

    if (S->inc_new != NULL) {
        S->inc_in_scroll_view = inc_prev_scroll;
        S->inc_parent_w_auto = inc_prev_pw_auto;
        S->inc_parent_h_auto = inc_prev_ph_auto;

        if (inc_eligible) {
            bool sub_dup = S->inc_had_dup_id;
            S->inc_had_dup_id = inc_prev_dup || sub_dup;
            if (!S->oom && !sub_dup && !has_dc_field && S->doc->comp_count == 0u
                && (sn.kind == LNVL_SNODE_WIDGET || sn.kind == LNVL_SNODE_REPEAT)
                && S->diags->count < LNVL_MAX_DIAGNOSTICS
                && (S->inc_lint_diags == NULL || S->inc_lint_diags->count < LNVL_MAX_DIAGNOSTICS)) {
                uint32_t dcnt = S->diags->count - inc_diag_mark;
                uint32_t lcnt = (S->inc_lint_diags != NULL) ? (S->inc_lint_diags->count - inc_lint_mark) : 0u;
                uint32_t icnt = S->inc_rec_id_cnt - inc_id_mark;
                bool spans_local = true;
                uint32_t k;
                for (k = 0u; k < dcnt; k++) {
                    const LnvlSemaDiag *d = &S->diags->items[inc_diag_mark + k];
                    if (d->offset < nrange.offset || d->offset > nrange.offset + nrange.length) {
                        spans_local = false; break;
                    }
                    if (d->has_fix && (d->fix_offset < nrange.offset || d->fix_offset > nrange.offset + nrange.length)) {
                        spans_local = false; break;
                    }
                }
                for (k = 0u; spans_local && k < lcnt; k++) {
                    const LnvlSemaDiag *d = &S->inc_lint_diags->items[inc_lint_mark + k];
                    if (d->offset < nrange.offset || d->offset > nrange.offset + nrange.length) {
                        spans_local = false; break;
                    }
                }
                if (spans_local) {
                    SemaIncEntry_ ent;
                    uint32_t dstart = 0u, lstart = 0u, istart = S->inc_new->id_count;
                    bool ok = sema_inc_push_diags_(S->inc_new, false,
                                                   dcnt > 0u ? &S->diags->items[inc_diag_mark] : NULL,
                                                   dcnt, nrange.offset, &dstart)
                           && sema_inc_push_diags_(S->inc_new, true,
                                                   lcnt > 0u ? &S->inc_lint_diags->items[inc_lint_mark] : NULL,
                                                   lcnt, nrange.offset, &lstart);
                    for (k = 0u; ok && k < icnt; k++) {
                        uint32_t sidx = S->inc_rec_ids[inc_id_mark + k];
                        ok = sema_inc_push_id_str_(S->inc_new, S->doc->strings[sidx],
                                                   (uint32_t)S->doc->string_lens[sidx]);
                    }
                    if (ok) {
                        memset(&ent, 0, sizeof(ent));
                        ent.green = rnode.green;
                        ent.green_hash = rnode.green->hash;
                        ent.owner_store_id = rnode.green->owner_store_id;
                        ent.ctx_flags = inc_ctx_flags;
                        ent.sema_diag_start = dstart;
                        ent.sema_diag_count = dcnt;
                        ent.lint_diag_start = lstart;
                        ent.lint_diag_count = lcnt;
                        ent.id_start = istart;
                        ent.id_count = icnt;
                        ent.subtree_nodes = S->inc_total_nodes - inc_total_mark;
                        if (!sema_inc_insert_(S->inc_new, &ent)) S->oom = true;
                    } else {
                        S->oom = true;
                    }
                }
            }
        }
    }

    scope->in_repeat = prev_in_repeat;
    scope->repeat_items_path = prev_rep_items;
    scope->data_context = prev_dc;
    if (composed_dc != NULL) lnv_free(S->alloc, composed_dc, composed_dc_len + 1u, 1u);
    return !S->oom;
}

/* ==== Lint Pass (LNVL6002 / LNVL6003 / LNVL6004) ============================================= */

static uint32_t sema_lookup_str_(const SemaCtx_ *S, const char *s, size_t len)
{
    uint64_t h;
    uint32_t mask, slot;
    if (S->str_hash.cap == 0u || len == 0u) return UINT32_MAX;
    h = fnv1a_bytes_(s, len);
    mask = S->str_hash.cap - 1u;
    slot = (uint32_t)(h & mask);
    while (S->str_hash.buckets[slot] != 0u) {
        uint32_t idx = S->str_hash.buckets[slot] - 1u;
        if (S->doc->string_lens[idx] == len && memcmp(S->doc->strings[idx], s, len) == 0) {
            return idx;
        }
        slot = (slot + 1u) & mask;
    }
    return UINT32_MAX;
}

static const LnvlSemaPropAssign *sema_node_find_prop_sidx_(const LnvlSemaDoc *doc, const LnvlSemaNode *n, uint32_t sidx)
{
    uint32_t i;
    if (sidx == UINT32_MAX) return NULL;
    for (i = 0u; i < n->prop_count; i++) {
        const LnvlSemaPropAssign *pa = &doc->prop_assigns[n->prop_start + i];
        if (doc->syms[pa->sym_prop].name_str == sidx) {
            return pa;
        }
    }
    return NULL;
}

static bool sema_prop_is_unit_(const LnvlSemaDoc *doc, const LnvlSemaPropAssign *pa, uint8_t unit)
{
    if (pa == NULL || pa->is_bind != 0u) return false;
    if (pa->val_or_bcod >= doc->val_count) return false;
    return doc->vals[pa->val_or_bcod].kind == LNVL_VALP_LENGTH
        && doc->vals[pa->val_or_bcod].u.length.unit == unit;
}

static void sema_run_lint_(SemaCtx_ *S)
{
    const LnvlSemaDoc *doc = S->doc;
    uint32_t i;
    uint32_t s_scroll, s_image, s_button, s_text, s_text_prop, s_acc, s_tip, s_width, s_height;
    if (S->opts != NULL && S->opts->disable_lint) return;

    s_scroll    = sema_lookup_str_(S, "ScrollView", 10u);
    s_image     = sema_lookup_str_(S, "Image", 5u);
    s_button    = sema_lookup_str_(S, "Button", 6u);
    s_text      = sema_lookup_str_(S, "Text", 4u);
    s_text_prop = sema_lookup_str_(S, "text", 4u);
    s_acc       = sema_lookup_str_(S, "accessibleName", 14u);
    s_tip       = sema_lookup_str_(S, "toolTip", 7u);
    s_width     = sema_lookup_str_(S, "width", 5u);
    s_height    = sema_lookup_str_(S, "height", 6u);

    for (i = 0u; i < doc->node_count; i++) {
        const LnvlSemaNode *n = &doc->nodes[i];
        LnvlRange sp = { n->src_off, n->src_len };

        /* LNVL6004: Repeat inside ScrollView -> suggest ListView */
        if (n->kind == LNVL_SNODE_REPEAT) {
            if (s_scroll != UINT32_MAX) {
                uint32_t p = n->parent_idx;
                while (p != UINT32_MAX) {
                    const LnvlSemaNode *pn = &doc->nodes[p];
                    if (pn->kind == LNVL_SNODE_WIDGET && pn->sym_widget < doc->sym_count
                        && doc->syms[pn->sym_widget].name_str == s_scroll) {
                        sema_diag_(S, "LNVL6004", LNVL_SEMA_DIAG_WARNING, sp,
                                   "Repeat inside ScrollView materializes all items at once",
                                   "consider ListView + LnvListModel for large or scrollable lists");
                        break;
                    }
                    p = pn->parent_idx;
                }
            }
            continue;
        }

        if (n->kind != LNVL_SNODE_WIDGET || n->sym_widget >= doc->sym_count) continue;
        {
            uint32_t wn_str = doc->syms[n->sym_widget].name_str;

            /* LNVL6002: accessible name check for Image and textless Button */
            if (wn_str == s_image) {
                if (sema_node_find_prop_sidx_(doc, n, s_acc) == NULL
                    && sema_node_find_prop_sidx_(doc, n, s_tip) == NULL) {
                    sema_diag_(S, "LNVL6002", LNVL_SEMA_DIAG_WARNING, sp,
                               "Image is missing an accessible name",
                               "set accessibleName = \"...\" or toolTip = \"...\"");
                }
            } else if (wn_str == s_button) {
                bool has_text = (sema_node_find_prop_sidx_(doc, n, s_text_prop) != NULL
                                 || sema_node_find_prop_sidx_(doc, n, s_acc) != NULL
                                 || sema_node_find_prop_sidx_(doc, n, s_tip) != NULL);
                if (!has_text && s_text != UINT32_MAX) {
                    uint32_t ch = n->first_child_idx;
                    while (ch != UINT32_MAX) {
                        const LnvlSemaNode *cn = &doc->nodes[ch];
                        if (cn->kind == LNVL_SNODE_WIDGET && cn->sym_widget < doc->sym_count
                            && doc->syms[cn->sym_widget].name_str == s_text) {
                            has_text = true;
                            break;
                        }
                        ch = cn->next_sibling_idx;
                    }
                }
                if (!has_text) {
                    sema_diag_(S, "LNVL6002", LNVL_SEMA_DIAG_WARNING, sp,
                               "Button has no text or accessible label",
                               "set text = \"...\" or accessibleName = \"...\"");
                }
            }

            /* LNVL6003: fill child inside wrap/auto parent along the same axis */
            if (n->parent_idx != UINT32_MAX && (s_width != UINT32_MAX || s_height != UINT32_MAX)) {
                const LnvlSemaNode *pn = &doc->nodes[n->parent_idx];
                if (pn->kind == LNVL_SNODE_WIDGET) {
                    if (s_width != UINT32_MAX
                        && sema_prop_is_unit_(doc, sema_node_find_prop_sidx_(doc, n, s_width), LNVL_UNIT_FILL)
                        && sema_prop_is_unit_(doc, sema_node_find_prop_sidx_(doc, pn, s_width), LNVL_UNIT_AUTO)) {
                        sema_diag_(S, "LNVL6003", LNVL_SEMA_DIAG_WARNING, sp,
                                   "child width = \"fill\" inside a parent with width = \"wrap\"/\"auto\"",
                                   "give the parent a definite/fill width or change child width to \"wrap\"");
                    }
                    if (s_height != UINT32_MAX
                        && sema_prop_is_unit_(doc, sema_node_find_prop_sidx_(doc, n, s_height), LNVL_UNIT_FILL)
                        && sema_prop_is_unit_(doc, sema_node_find_prop_sidx_(doc, pn, s_height), LNVL_UNIT_AUTO)) {
                        sema_diag_(S, "LNVL6003", LNVL_SEMA_DIAG_WARNING, sp,
                                   "child height = \"fill\" inside a parent with height = \"wrap\"/\"auto\"",
                                   "give the parent a definite/fill height or change child height to \"wrap\"");
                    }
                }
            }
        }
    }
}

/* ==== Public Semantic Analysis Entry Point =================================================== */

/* What every check begins with, a whole one and one of what has changed: they have to say the same. */
static void sema_begin_(SemaCtx_ *S, const LnvAllocator *alloc, const LnvlCst *cst, const LnvlSemaOptions *opts,
                        LnvlSemaMachineFn_ machine_or_null)
{
    memset(S, 0, sizeof(*S));
    S->alloc = alloc;
    S->opts = opts;
    S->machine = machine_or_null;
    S->schema = (opts != NULL && opts->schema != NULL) ? opts->schema : lnvl_builtin_schema();
    S->cur_file = (opts != NULL && opts->source_name != NULL) ? opts->source_name : "<memory>";
    S->cur_cst = cst;
    S->diags = sema_diag_list_new_(alloc);
    S->doc = lnvl_sema_doc_new_(alloc);
}

LnvResult lnvl_sema_analyze(const LnvAllocator *alloc, const LnvlCst *cst,
                            const LnvlSemaOptions *opts,
                            LnvlSemaDoc **out_doc, LnvlSemaDiagList **out_diags)
{
    return lnvl_sema_analyze_with_(alloc, cst, opts, sema_parse_machine_, out_doc, out_diags);
}

LnvResult lnvl_sema_analyze_with_(const LnvAllocator *alloc, const LnvlCst *cst, const LnvlSemaOptions *opts,
                                  LnvlSemaMachineFn_ machine_or_null, LnvlSemaDoc **out_doc, LnvlSemaDiagList **out_diags)
{
    SemaCtx_ S;
    LnvlNodeView root;
    LnvlStr rtype;
    uint32_t i;
    LnvResult res = LNV_OK;

    if (out_doc != NULL) *out_doc = NULL;
    if (out_diags != NULL) *out_diags = NULL;
    if (alloc == NULL || cst == NULL) return LNV_ERR_INVALID_ARGUMENT;

    sema_begin_(&S, alloc, cst, opts, machine_or_null);
    if (S.diags == NULL || S.doc == NULL) {
        if (S.diags != NULL) lnvl_sema_diag_list_destroy(S.diags);
        if (S.doc != NULL) lnvl_sema_doc_destroy(S.doc);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    S.doc->metadata_hash = S.schema->metadata_hash;
    if (S.cur_file != NULL) (void)sema_intern_(&S, S.cur_file, strlen(S.cur_file), &S.cur_file_str);

    /* Forward all CST lexer/parser diagnostics (including LNVL6001 unless --no-lint). */
    for (i = 0u; i < lnvl_cst_diag_count(cst); i++) {
        const LnvlDiag *d = lnvl_cst_diag(cst, i);
        LnvlSemaSeverity sev = (d->severity == LNVL_DIAG_ERROR) ? LNVL_SEMA_DIAG_ERROR
                             : (d->severity == LNVL_DIAG_WARNING) ? LNVL_SEMA_DIAG_WARNING
                             : LNVL_SEMA_DIAG_INFO;
        if (sev == LNVL_SEMA_DIAG_INFO && opts != NULL && opts->disable_lint
            && strcmp(d->code, "LNVL6001") == 0) {
            continue;
        }
        sema_diag_(&S, d->code, sev, lnvl_range_make_(d->offset, d->length), d->message, d->hint);
    }

    if (lnvl_cst_has_errors(cst)) {
        res = LNV_ERR_PARSE;
        goto finish;
    }

    root = lnvl_cst_root_node(cst);
    if (lnvl_node_is_null(root)) {
        sema_diag_(&S, "LNVL2001", LNVL_SEMA_DIAG_ERROR, lnvl_range_make_(0u, 0u), "missing root node", NULL);
        res = LNV_ERR_PARSE;
        goto finish;
    }
    rtype = lnvl_node_type_name(root);

    /* Process root `uses` first so imported Components, StyleSheets & Themes are visible! */
    for (i = 0u; i < lnvl_node_field_count(root) && !S.oom; i++) {
        LnvlFieldView fv = lnvl_node_field(root, i);
        bool brk = false;
        LnvlStr k = lnvl_field_key(fv, &brk);
        if (!brk && k.len == 4u && memcmp(k.data, "uses", 4) == 0) {
            (void)sema_load_uses_table_(&S, lnvl_field_value(fv));
        } else if (!brk && k.len == 5u && memcmp(k.data, "model", 5) == 0) {
            char *ms = NULL; size_t ml = 0u; char rel[512];
            if (!sema_decode_str_view_(&S, lnvl_field_value(fv), &ms, &ml)
                || !lnvl_sema_validate_res_uri(ms, ml, rel, sizeof(rel))) {
                if (ms != NULL) lnv_free(alloc, ms, ml + 1u, 1u);
                if (!S.oom) {
                    sema_diag_(&S, "LNVL5001", LNVL_SEMA_DIAG_ERROR, lnvl_field_range(fv),
                               "model field expects a valid res:// URI string", NULL);
                }
            } else {
                uint32_t dummy = 0u;
                (void)sema_add_res_(&S, ms, ml, &dummy);
                lnv_free(alloc, ms, ml + 1u, 1u);
            }
        }
    }
    if (S.oom) {
        res = LNV_ERR_OUT_OF_MEMORY;
        goto finish;
    }

    if (rtype.len == 7u && memcmp(rtype.data, "Library", 7) == 0) {
        S.doc->doc_kind = LNVL_DOC_LIBRARY;
        for (i = 0u; i < lnvl_node_child_count(root) && !S.oom; i++) {
            LnvlNodeView ch = lnvl_node_child(root, i);
            LnvlStr ct = lnvl_node_type_name(ch);
            uint32_t sidx = 0u;
            if (ct.len == 9u && memcmp(ct.data, "Component", 9) == 0) {
                (void)sema_analyze_component_def_(&S, ch);
            } else if (ct.len == 10u && memcmp(ct.data, "StyleSheet", 10) == 0) {
                (void)sema_parse_style_block_(&S, ch, false, NULL, &sidx);
            } else if (ct.len == 5u && memcmp(ct.data, "Theme", 5) == 0) {
                (void)sema_parse_style_block_(&S, ch, true, NULL, &sidx);
            } else {
                sema_diag_(&S, "LNVL3007", LNVL_SEMA_DIAG_ERROR, lnvl_node_range(ch),
                           "Library may only contain Component, StyleSheet, or Theme children", NULL);
            }
        }
    } else if (rtype.len == 9u && memcmp(rtype.data, "Component", 9) == 0) {
        S.doc->doc_kind = LNVL_DOC_COMPONENT;
        (void)sema_analyze_component_def_(&S, root);
        if (S.doc->comp_count > 0u) {
            S.doc->root_node_idx = S.doc->comps[S.doc->comp_count - 1u].template_root_node;
        }
    } else if (rtype.len == 10u && memcmp(rtype.data, "StyleSheet", 10) == 0) {
        uint32_t sidx = 0u;
        S.doc->doc_kind = LNVL_DOC_STYLE_SHEET;
        (void)sema_parse_style_block_(&S, root, false, NULL, &sidx);
    } else if (rtype.len == 5u && memcmp(rtype.data, "Theme", 5) == 0) {
        uint32_t sidx = 0u;
        S.doc->doc_kind = LNVL_DOC_THEME;
        (void)sema_parse_style_block_(&S, root, true, NULL, &sidx);
    } else {
        SemaScope_ root_scope;
        S.doc->doc_kind = LNVL_DOC_UI;
        memset(&root_scope, 0, sizeof(root_scope));
        (void)sema_analyze_ui_node_(&S, root, UINT32_MAX, &root_scope, &S.doc->root_node_idx);
        if (root_scope.seen_ids != NULL) {
            lnv_free(alloc, root_scope.seen_ids, (size_t)root_scope.seen_id_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
        }
        if (!S.oom) sema_run_lint_(&S);
    }

    if (S.oom) res = LNV_ERR_OUT_OF_MEMORY;
    else if (S.diags->error_count > 0u) res = LNV_ERR_PARSE;

finish:
    if (S.str_hash.buckets != NULL) {
        lnv_free(alloc, S.str_hash.buckets, (size_t)S.str_hash.cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    if (S.sym_hash.buckets != NULL) {
        lnv_free(alloc, S.sym_hash.buckets, (size_t)S.sym_hash.cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    if (S.loaded_uses != NULL) {
        for (i = 0u; i < S.loaded_uses_cnt; i++) {
            lnv_free(alloc, S.loaded_uses[i], strlen(S.loaded_uses[i]) + 1u, 1u);
        }
        lnv_free(alloc, S.loaded_uses, (size_t)S.loaded_uses_cap * sizeof(char *), LNV_ALIGNOF(char *));
    }
    sema_free_comp_info_(&S);

    if (res == LNV_OK && out_doc != NULL) {
        *out_doc = S.doc;
    } else {
        lnvl_sema_doc_destroy(S.doc);
    }
    if (out_diags != NULL) {
        *out_diags = S.diags;
    } else {
        lnvl_sema_diag_list_destroy(S.diags);
    }
    return res;
}

/* ==== Incremental Diagnostics Cache Public API =============================================== */

LnvlSemaDiagCache *lnvl_sema_diag_cache_create(const LnvAllocator *alloc)
{
    LnvlSemaDiagCache *c;
    if (alloc == NULL) return NULL;
    c = (LnvlSemaDiagCache *)lnv_alloc(alloc, sizeof(*c), LNV_ALIGNOF(LnvlSemaDiagCache));
    if (c == NULL) return NULL;
    memset(c, 0, sizeof(*c));
    c->alloc = alloc;
    return c;
}

void lnvl_sema_diag_cache_destroy(LnvlSemaDiagCache *cache)
{
    const LnvAllocator *al;
    if (cache == NULL) return;
    al = cache->alloc;
    sema_inc_table_destroy_(cache->table);
    lnv_free(al, cache, sizeof(*cache), LNV_ALIGNOF(LnvlSemaDiagCache));
}

LnvResult lnvl_sema_analyze_incremental(const LnvAllocator *alloc, const LnvlCst *cst,
                                        const LnvlSemaOptions *opts,
                                        LnvlSemaDiagCache *cache,
                                        LnvlSemaDiagList **out_diags)
{
    SemaCtx_ S;
    LnvlNodeView root;
    LnvlStr rtype;
    uint32_t i;
    bool has_uses = false;
    bool disable_lint = (opts != NULL && opts->disable_lint);
    const char *src_name = (opts != NULL && opts->source_name != NULL) ? opts->source_name : "<memory>";
    const LnvlSchemaTable *schema = (opts != NULL && opts->schema != NULL) ? opts->schema : lnvl_builtin_schema();
    LnvResult res = LNV_OK;

    if (out_diags != NULL) *out_diags = NULL;
    if (alloc == NULL || cst == NULL) return LNV_ERR_INVALID_ARGUMENT;

    /* Fall back to full analysis when cache is absent, custom resolvers/schemas/handlers are provided,
     * CST has syntax errors, or document is not a plain LNVL_DOC_UI without `uses`. */
    if (cache == NULL
        || (opts != NULL && (opts->res_resolver != NULL || opts->handlers != NULL || opts->model_schema != NULL))
        || lnvl_cst_has_errors(cst)) {
        LnvlSemaDoc *tmp = NULL;
        LnvResult r = lnvl_sema_analyze(alloc, cst, opts, &tmp, out_diags);
        if (tmp != NULL) lnvl_sema_doc_destroy(tmp);
        if (cache != NULL) {
            sema_inc_table_destroy_(cache->table);
            cache->table = NULL;
            cache->valid = false;
        }
        return r;
    }

    root = lnvl_cst_root_node(cst);
    if (lnvl_node_is_null(root)) {
        LnvlSemaDoc *tmp = NULL;
        LnvResult r = lnvl_sema_analyze(alloc, cst, opts, &tmp, out_diags);
        if (tmp != NULL) lnvl_sema_doc_destroy(tmp);
        sema_inc_table_destroy_(cache->table);
        cache->table = NULL;
        cache->valid = false;
        return r;
    }

    rtype = lnvl_node_type_name(root);
    if ((rtype.len == 7u && memcmp(rtype.data, "Library", 7) == 0)
        || (rtype.len == 9u && memcmp(rtype.data, "Component", 9) == 0)
        || (rtype.len == 10u && memcmp(rtype.data, "StyleSheet", 10) == 0)
        || (rtype.len == 5u && memcmp(rtype.data, "Theme", 5) == 0)) {
        LnvlSemaDoc *tmp = NULL;
        LnvResult r = lnvl_sema_analyze(alloc, cst, opts, &tmp, out_diags);
        if (tmp != NULL) lnvl_sema_doc_destroy(tmp);
        sema_inc_table_destroy_(cache->table);
        cache->table = NULL;
        cache->valid = false;
        return r;
    }

    for (i = 0u; i < lnvl_node_field_count(root); i++) {
        LnvlFieldView fv = lnvl_node_field(root, i);
        bool brk = false;
        LnvlStr k = lnvl_field_key(fv, &brk);
        if (!brk && k.len == 4u && memcmp(k.data, "uses", 4) == 0) {
            has_uses = true;
            break;
        }
    }
    if (has_uses) {
        LnvlSemaDoc *tmp = NULL;
        LnvResult r = lnvl_sema_analyze(alloc, cst, opts, &tmp, out_diags);
        if (tmp != NULL) lnvl_sema_doc_destroy(tmp);
        sema_inc_table_destroy_(cache->table);
        cache->table = NULL;
        cache->valid = false;
        return r;
    }

    /* Check cache compatibility with schema / lint / source_name. */
    if (!cache->valid || cache->schema_hash != schema->metadata_hash
        || cache->disable_lint != disable_lint
        || strncmp(cache->source_name, src_name, sizeof(cache->source_name) - 1u) != 0) {
        sema_inc_table_destroy_(cache->table);
        cache->table = NULL;
        cache->valid = false;
    }

    sema_begin_(&S, alloc, cst, opts, sema_parse_machine_);
    S.inc_lint_diags = sema_diag_list_new_(alloc);
    S.inc_old = cache->valid ? cache->table : NULL;
    S.inc_new = sema_inc_table_new_(alloc, (S.inc_old != NULL && S.inc_old->entry_count > 32u)
                                               ? S.inc_old->entry_count : 64u);
    if (S.diags == NULL || S.inc_lint_diags == NULL || S.doc == NULL || S.inc_new == NULL) {
        lnvl_sema_diag_list_destroy(S.diags);
        lnvl_sema_diag_list_destroy(S.inc_lint_diags);
        lnvl_sema_doc_destroy(S.doc);
        sema_inc_table_destroy_(S.inc_new);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    S.doc->metadata_hash = schema->metadata_hash;
    S.doc->doc_kind = LNVL_DOC_UI;
    (void)sema_intern_(&S, S.cur_file, strlen(S.cur_file), &S.cur_file_str);

    /* Forward non-error CST diagnostics (warnings / LNVL6001). */
    for (i = 0u; i < lnvl_cst_diag_count(cst); i++) {
        const LnvlDiag *d = lnvl_cst_diag(cst, i);
        LnvlSemaSeverity sev = (d->severity == LNVL_DIAG_ERROR) ? LNVL_SEMA_DIAG_ERROR
                             : (d->severity == LNVL_DIAG_WARNING) ? LNVL_SEMA_DIAG_WARNING
                             : LNVL_SEMA_DIAG_INFO;
        if (sev == LNVL_SEMA_DIAG_INFO && disable_lint && strcmp(d->code, "LNVL6001") == 0) {
            continue;
        }
        sema_diag_(&S, d->code, sev, lnvl_range_make_(d->offset, d->length), d->message, d->hint);
    }

    /* Validate root `model` field identically to lnvl_sema_analyze. */
    for (i = 0u; i < lnvl_node_field_count(root); i++) {
        LnvlFieldView fv = lnvl_node_field(root, i);
        bool brk = false;
        LnvlStr k = lnvl_field_key(fv, &brk);
        if (!brk && k.len == 5u && memcmp(k.data, "model", 5) == 0) {
            char *ms = NULL; size_t ml = 0u; char rel[512];
            if (!sema_decode_str_view_(&S, lnvl_field_value(fv), &ms, &ml)
                || !lnvl_sema_validate_res_uri(ms, ml, rel, sizeof(rel))) {
                if (ms != NULL) lnv_free(alloc, ms, ml + 1u, 1u);
                sema_diag_(&S, "LNVL5001", LNVL_SEMA_DIAG_ERROR, lnvl_field_range(fv),
                           "model field expects a valid res:// URI string", NULL);
            } else {
                uint32_t dummy = 0u;
                (void)sema_add_res_(&S, ms, ml, &dummy);
                lnv_free(alloc, ms, ml + 1u, 1u);
            }
        }
    }

    {
        SemaScope_ root_scope;
        memset(&root_scope, 0, sizeof(root_scope));
        S.inc_root_scope = &root_scope;
        (void)sema_analyze_ui_node_(&S, root, UINT32_MAX, &root_scope, &S.doc->root_node_idx);
        if (root_scope.seen_ids != NULL) {
            lnv_free(alloc, root_scope.seen_ids, (size_t)root_scope.seen_id_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
        }
    }

    /* Append pre-order lint diagnostics after semantic diagnostics (exact lnvl_sema_analyze order). */
    for (i = 0u; i < S.inc_lint_diags->count && !S.oom; i++) {
        sema_push_diag_raw_(&S, &S.inc_lint_diags->items[i]);
    }
    lnvl_sema_diag_list_destroy(S.inc_lint_diags);

    if (S.oom) res = LNV_ERR_OUT_OF_MEMORY;
    else if (S.diags->error_count > 0u) res = LNV_ERR_PARSE;

    if (S.inc_rec_ids != NULL) {
        lnv_free(alloc, S.inc_rec_ids, (size_t)S.inc_rec_id_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    if (S.str_hash.buckets != NULL) {
        lnv_free(alloc, S.str_hash.buckets, (size_t)S.str_hash.cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    if (S.sym_hash.buckets != NULL) {
        lnv_free(alloc, S.sym_hash.buckets, (size_t)S.sym_hash.cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    if (S.loaded_uses != NULL) {
        for (i = 0u; i < S.loaded_uses_cnt; i++) {
            lnv_free(alloc, S.loaded_uses[i], strlen(S.loaded_uses[i]) + 1u, 1u);
        }
        lnv_free(alloc, S.loaded_uses, (size_t)S.loaded_uses_cap * sizeof(char *), LNV_ALIGNOF(char *));
    }
    sema_free_comp_info_(&S);
    lnvl_sema_doc_destroy(S.doc);

    if (!S.oom) {
        sema_inc_table_destroy_(cache->table);
        cache->table = S.inc_new;
        cache->schema_hash = schema->metadata_hash;
        cache->disable_lint = disable_lint;
        snprintf(cache->source_name, sizeof(cache->source_name), "%s", src_name);
        cache->valid = true;
    } else {
        sema_inc_table_destroy_(S.inc_new);
    }

    if (out_diags != NULL) {
        *out_diags = S.diags;
    } else {
        lnvl_sema_diag_list_destroy(S.diags);
    }
    return res;
}
