/*
 * Lunivect Ext::ModelImport - lightweight, locale-independent Wavefront OBJ (+MTL) parser.
 * SPDX-License-Identifier: MIT
 */
#include "mi_internal.h"

#include <math.h>
#include <string.h>

typedef struct MiObjMtl_ {
    char name[128];
    size_t name_len;
    LnvColor base_color;
    float roughness;
    float normal_scale;
    float norm_scale;
    char map_kd[512];
    char map_bump[512];
    char map_norm[512];
    bool has_map_kd;
    bool has_map_bump;
    bool has_map_norm;
} MiObjMtl_;

typedef struct MiObjMtlSlot_ {
    uint64_t hash;
    uint32_t mtl_index_plus1; /* 0 = empty */
} MiObjMtlSlot_;

typedef struct MiObjSubGroup_ {
    uint32_t index_offset;
    uint32_t index_count;
    int32_t mtl_index;
} MiObjSubGroup_;

typedef struct MiObjParsed_ {
    const LnvAllocator *alloc;
    LnvVec v;      /* LnvVec3 */
    LnvVec vt;     /* LnvVec2 */
    LnvVec vn;     /* LnvVec3 */
    LnvVec pos;    /* LnvVec3 expanded vertices */
    LnvVec nrm;    /* LnvVec3 */
    LnvVec uv;     /* LnvVec2 */
    LnvVec idx;    /* uint32_t */
    LnvVec mtls;   /* MiObjMtl_ */
    LnvVec groups; /* MiObjSubGroup_ */
    MiObjMtlSlot_ *mtl_ht;
    size_t mtl_ht_cap;
    bool has_any_vn;
} MiObjParsed_;

static void mi_obj_parsed_init_(MiObjParsed_ *p, const LnvAllocator *alloc)
{
    memset(p, 0, sizeof(*p));
    p->alloc = alloc;
    lnv_vec_init(&p->v, alloc, sizeof(LnvVec3), LNV_ALIGNOF(LnvVec3));
    lnv_vec_init(&p->vt, alloc, sizeof(LnvVec2), LNV_ALIGNOF(LnvVec2));
    lnv_vec_init(&p->vn, alloc, sizeof(LnvVec3), LNV_ALIGNOF(LnvVec3));
    lnv_vec_init(&p->pos, alloc, sizeof(LnvVec3), LNV_ALIGNOF(LnvVec3));
    lnv_vec_init(&p->nrm, alloc, sizeof(LnvVec3), LNV_ALIGNOF(LnvVec3));
    lnv_vec_init(&p->uv, alloc, sizeof(LnvVec2), LNV_ALIGNOF(LnvVec2));
    lnv_vec_init(&p->idx, alloc, sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    lnv_vec_init(&p->mtls, alloc, sizeof(MiObjMtl_), LNV_ALIGNOF(MiObjMtl_));
    lnv_vec_init(&p->groups, alloc, sizeof(MiObjSubGroup_), LNV_ALIGNOF(MiObjSubGroup_));
}

static void mi_obj_parsed_destroy_(MiObjParsed_ *p)
{
    if (p->mtl_ht != NULL && p->alloc != NULL) {
        lnv_free(p->alloc, p->mtl_ht, p->mtl_ht_cap * sizeof(MiObjMtlSlot_), LNV_ALIGNOF(MiObjMtlSlot_));
        p->mtl_ht = NULL;
        p->mtl_ht_cap = 0u;
    }
    lnv_vec_destroy(&p->v);
    lnv_vec_destroy(&p->vt);
    lnv_vec_destroy(&p->vn);
    lnv_vec_destroy(&p->pos);
    lnv_vec_destroy(&p->nrm);
    lnv_vec_destroy(&p->uv);
    lnv_vec_destroy(&p->idx);
    lnv_vec_destroy(&p->mtls);
    lnv_vec_destroy(&p->groups);
}

static uint64_t mi_obj_fnv1a_(const char *s, size_t len)
{
    uint64_t h = 14695981039346656037ULL;
    size_t i;
    for (i = 0u; i < len; ++i) {
        h ^= (uint64_t)(unsigned char)s[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static int32_t mi_obj_mtl_ht_find_(const MiObjParsed_ *p, const char *name, size_t len)
{
    uint64_t h;
    size_t mask, slot;
    if (p->mtl_ht == NULL || p->mtl_ht_cap == 0u) return -1;
    h = mi_obj_fnv1a_(name, len);
    mask = p->mtl_ht_cap - 1u;
    slot = (size_t)(h & (uint64_t)mask);
    for (;;) {
        const MiObjMtlSlot_ *e = &p->mtl_ht[slot];
        if (e->mtl_index_plus1 == 0u) return -1;
        if (e->hash == h) {
            const MiObjMtl_ *m = (const MiObjMtl_ *)lnv_vec_at(&p->mtls, (size_t)(e->mtl_index_plus1 - 1u));
            if (m->name_len == len && (len == 0u || memcmp(m->name, name, len) == 0)) {
                return (int32_t)(e->mtl_index_plus1 - 1u);
            }
        }
        slot = (slot + 1u) & mask;
    }
}

static void mi_obj_mtl_ht_put_no_dup_(MiObjMtlSlot_ *table, size_t cap, const LnvVec *mtls,
                                      uint64_t hash, uint32_t mtl_index)
{
    const MiObjMtl_ *nm = (const MiObjMtl_ *)lnv_vec_at(mtls, (size_t)mtl_index);
    size_t mask = cap - 1u;
    size_t slot = (size_t)(hash & (uint64_t)mask);
    for (;;) {
        MiObjMtlSlot_ *e = &table[slot];
        if (e->mtl_index_plus1 == 0u) {
            e->hash = hash;
            e->mtl_index_plus1 = mtl_index + 1u;
            return;
        }
        if (e->hash == hash) {
            const MiObjMtl_ *em = (const MiObjMtl_ *)lnv_vec_at(mtls, (size_t)(e->mtl_index_plus1 - 1u));
            if (em->name_len == nm->name_len &&
                (nm->name_len == 0u || memcmp(em->name, nm->name, nm->name_len) == 0)) {
                return; /* Preserve first-match semantics for duplicate newmtl names. */
            }
        }
        slot = (slot + 1u) & mask;
    }
}

static LnvResult mi_obj_mtl_ht_insert_(MiObjParsed_ *p, uint32_t mtl_index, LnvMiBudget_ *budget)
{
    const MiObjMtl_ *m = (const MiObjMtl_ *)lnv_vec_at(&p->mtls, (size_t)mtl_index);
    if (p->mtl_ht_cap == 0u || (p->mtls.count * 2u) > p->mtl_ht_cap) {
        size_t new_cap = (p->mtl_ht_cap == 0u) ? 32u : p->mtl_ht_cap * 2u;
        size_t bytes = 0u;
        MiObjMtlSlot_ *nt;
        uint32_t i;
        if (new_cap < p->mtl_ht_cap || lnv_mul_overflow_size(new_cap, sizeof(MiObjMtlSlot_), &bytes)) {
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        nt = (MiObjMtlSlot_ *)lnv_alloc(p->alloc, bytes, LNV_ALIGNOF(MiObjMtlSlot_));
        if (nt == NULL) return lnv_mi_budget_oom_err_(budget);
        memset(nt, 0, bytes);
        for (i = 0u; i < mtl_index; ++i) {
            const MiObjMtl_ *prev = (const MiObjMtl_ *)lnv_vec_at(&p->mtls, (size_t)i);
            mi_obj_mtl_ht_put_no_dup_(nt, new_cap, &p->mtls, mi_obj_fnv1a_(prev->name, prev->name_len), i);
        }
        if (p->mtl_ht != NULL) {
            lnv_free(p->alloc, p->mtl_ht, p->mtl_ht_cap * sizeof(MiObjMtlSlot_), LNV_ALIGNOF(MiObjMtlSlot_));
        }
        p->mtl_ht = nt;
        p->mtl_ht_cap = new_cap;
    }
    mi_obj_mtl_ht_put_no_dup_(p->mtl_ht, p->mtl_ht_cap, &p->mtls, mi_obj_fnv1a_(m->name, m->name_len), mtl_index);
    return LNV_OK;
}

static bool mi_obj_is_name_path_kw_(const uint8_t *data, size_t start, size_t end)
{
    size_t p = start, ke, klen;
    while (p < end && (data[p] == ' ' || data[p] == '\t')) p++;
    ke = p;
    while (ke < end && data[ke] != ' ' && data[ke] != '\t') ke++;
    klen = ke - p;
    if (klen == 1u && (data[p] == 'o' || data[p] == 'g')) return true;
    if (klen == 4u && (memcmp(data + p, "bump", 4) == 0 || memcmp(data + p, "norm", 4) == 0)) return true;
    if (klen == 6u && (memcmp(data + p, "newmtl", 6) == 0 ||
                       memcmp(data + p, "usemtl", 6) == 0 ||
                       memcmp(data + p, "mtllib", 6) == 0)) return true;
    if (klen >= 4u && memcmp(data + p, "map_", 4) == 0) return true;
    return false;
}

static LnvResult mi_obj_next_logical_line_(const uint8_t *data, size_t len, size_t *io_pos, size_t *io_lines,
                                           char **io_scratch, size_t *io_scratch_cap, const LnvAllocator *alloc,
                                           LnvMiBudget_ *budget,
                                           const char **out_s, const char **out_end, bool *out_eof)
{
    size_t buf_len = 0u;
    bool continued = false;
    bool preserve_hash = false;

    if (*io_pos >= len) {
        *out_s = NULL;
        *out_end = NULL;
        *out_eof = true;
        return LNV_OK;
    }

    for (;;) {
        size_t start = *io_pos;
        size_t nl = start;
        size_t line_end, p, seg_len, need_sep, need;
        bool has_comment = false, has_cont;

        while (nl < len && data[nl] != '\n') nl++;
        if (nl - start > LNV_MI_OBJ_MAX_LINE_BYTES_) return LNV_ERR_LIMIT_EXCEEDED;
        if (++(*io_lines) > LNV_MI_OBJ_MAX_LINES_) return LNV_ERR_LIMIT_EXCEEDED;
        *io_pos = (nl < len) ? (nl + 1u) : len;

        line_end = nl;
        if (line_end > start && data[line_end - 1u] == '\r') line_end--;

        p = start;
        while (p < line_end && (data[p] == ' ' || data[p] == '\t')) p++;
        if (p < line_end && data[p] == '#') {
            /* Leading '#' starts a full-line comment. */
            line_end = start;
            has_comment = true;
        } else {
            if (!continued) {
                preserve_hash = mi_obj_is_name_path_kw_(data, p, line_end);
            }
            if (!preserve_hash) {
                /* Outside name/path statements, only whitespace-preceded '#' starts a comment. */
                size_t q;
                for (q = p + 1u; q < line_end; ++q) {
                    if (data[q] == '#' && (data[q - 1u] == ' ' || data[q - 1u] == '\t')) {
                        line_end = q;
                        has_comment = true;
                        break;
                    }
                }
            }
        }

        /* Trailing backslash continues only when not inside a '#' comment. */
        has_cont = (!has_comment && line_end > start && data[line_end - 1u] == '\\');
        if (has_cont) line_end--;
        seg_len = line_end - start;

        if (!continued && !has_cont) {
            *out_s = (const char *)(data + start);
            *out_end = (const char *)(data + line_end);
            *out_eof = false;
            return LNV_OK;
        }

        need_sep = (buf_len > 0u && seg_len > 0u &&
                    (*io_scratch)[buf_len - 1u] != ' ' && (*io_scratch)[buf_len - 1u] != '\t' &&
                    data[start] != ' ' && data[start] != '\t') ? 1u : 0u;
        if (seg_len > LNV_MI_OBJ_MAX_LINE_BYTES_ ||
            need_sep > LNV_MI_OBJ_MAX_LINE_BYTES_ - seg_len ||
            buf_len > LNV_MI_OBJ_MAX_LINE_BYTES_ - seg_len - need_sep) {
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        need = buf_len + need_sep + seg_len;
        if (need > *io_scratch_cap) {
            size_t new_cap = (*io_scratch_cap == 0u) ? 256u : *io_scratch_cap;
            char *nb;
            while (new_cap < need) {
                if (new_cap >= LNV_MI_OBJ_MAX_LINE_BYTES_) { new_cap = LNV_MI_OBJ_MAX_LINE_BYTES_; break; }
                new_cap = (new_cap > LNV_MI_OBJ_MAX_LINE_BYTES_ / 2u) ? LNV_MI_OBJ_MAX_LINE_BYTES_ : new_cap * 2u;
            }
            if (*io_scratch == NULL) {
                nb = (char *)lnv_alloc(alloc, new_cap, 1u);
            } else {
                nb = (char *)lnv_realloc(alloc, *io_scratch, *io_scratch_cap, new_cap, 1u);
            }
            if (nb == NULL) return lnv_mi_budget_oom_err_(budget);
            *io_scratch = nb;
            *io_scratch_cap = new_cap;
        }
        if (need_sep != 0u) (*io_scratch)[buf_len++] = ' ';
        if (seg_len > 0u) {
            memcpy((*io_scratch) + buf_len, data + start, seg_len);
            buf_len += seg_len;
        }
        continued = has_cont;
        if (!has_cont || *io_pos >= len) {
            static const char k_empty_[] = "";
            if (*io_scratch == NULL) {
                *out_s = k_empty_;
                *out_end = k_empty_;
            } else {
                *out_s = *io_scratch;
                *out_end = *io_scratch + buf_len;
            }
            *out_eof = false;
            return LNV_OK;
        }
    }
}

static const char *mi_skip_ws_(const char *s, const char *end)
{
    while (s < end && (*s == ' ' || *s == '\t' || *s == '\r')) s++;
    return s;
}

static const char *mi_next_tok_(const char *s, const char *end, const char **tok_end)
{
    s = mi_skip_ws_(s, end);
    if (s >= end) {
        *tok_end = s;
        return NULL;
    }
    {
        const char *e = s;
        while (e < end && *e != ' ' && *e != '\t' && *e != '\r') e++;
        *tok_end = e;
        return s;
    }
}

static bool mi_parse_f32_tok_(const char *s, const char *e, float *out_v)
{
    double d = 0.0;
    size_t consumed = 0u;
    size_t len = (size_t)(e - s);
    float f;
    if (len == 0u) return false;
    if (lnv_parse_f64(s, len, &d, &consumed) != LNV_OK || consumed != len) return false;
    if (!isfinite(d)) return false;
    f = (float)d;
    if (!isfinite(f)) return false;
    *out_v = f;
    return true;
}

static bool mi_parse_i64_tok_(const char *s, const char *e, int64_t *out_v)
{
    int64_t sign = 1, acc = 0;
    const char *p = s;
    if (p >= e) return false;
    if (*p == '-') { sign = -1; p++; }
    else if (*p == '+') { p++; }
    if (p >= e) return false;
    while (p < e) {
        if (*p < '0' || *p > '9') return false;
        if (acc > 1000000000LL) return false;
        acc = acc * 10 + (*p - '0');
        p++;
    }
    *out_v = acc * sign;
    return true;
}

static int32_t mi_resolve_obj_index_(int64_t raw, size_t count)
{
    if (raw > 0) {
        if ((uint64_t)raw > (uint64_t)count) return -1;
        return (int32_t)(raw - 1);
    }
    if (raw < 0) {
        int64_t idx = (int64_t)count + raw;
        if (idx < 0 || (uint64_t)idx >= (uint64_t)count) return -1;
        return (int32_t)idx;
    }
    return -1;
}

static LnvResult mi_parse_mtl_bytes_(MiObjParsed_ *p, const uint8_t *data, size_t len,
                                     const LnvMiResolvedOpts_ *opts, LnvMiBudget_ *budget)
{
    size_t pos = 0u, lines = 0u;
    int32_t cur_idx = -1;
    char *scratch = NULL;
    size_t scratch_cap = 0u;
    LnvResult r = LNV_OK;

    for (;;) {
        const char *s = NULL, *end = NULL, *t, *te;
        bool eof = false;
        r = mi_obj_next_logical_line_(data, len, &pos, &lines, &scratch, &scratch_cap, p->alloc, budget,
                                      &s, &end, &eof);
        if (r != LNV_OK) goto out;
        if (eof) break;

        t = mi_next_tok_(s, end, &te);
        if (t == NULL) continue;

        if ((size_t)(te - t) == 6u && memcmp(t, "newmtl", 6) == 0) {
            const char *ns = mi_skip_ws_(te, end);
            const char *ne = end;
            MiObjMtl_ m;
            size_t nlen;
            while (ne > ns && (ne[-1] == ' ' || ne[-1] == '\t' || ne[-1] == '\r')) ne--;
            if (p->mtls.count >= (size_t)opts->max_materials) { r = LNV_ERR_LIMIT_EXCEEDED; goto out; }
            memset(&m, 0, sizeof(m));
            m.base_color.r = 0.8f; m.base_color.g = 0.8f; m.base_color.b = 0.8f; m.base_color.a = 1.0f;
            m.roughness = 0.65f;
            m.normal_scale = 1.0f;
            m.norm_scale = 1.0f;
            nlen = (size_t)(ne - ns);
            if (nlen >= sizeof(m.name)) nlen = sizeof(m.name) - 1u;
            if (nlen > 0u) memcpy(m.name, ns, nlen);
            m.name[nlen] = '\0';
            m.name_len = nlen;
            if (lnv_vec_push(&p->mtls, &m) != LNV_OK) { r = lnv_mi_budget_oom_err_(budget); goto out; }
            cur_idx = (int32_t)(p->mtls.count - 1u);
            r = mi_obj_mtl_ht_insert_(p, (uint32_t)cur_idx, budget);
            if (r != LNV_OK) goto out;
        } else if (cur_idx >= 0) {
            MiObjMtl_ *m = (MiObjMtl_ *)lnv_vec_at(&p->mtls, (size_t)cur_idx);
            size_t kwlen = (size_t)(te - t);
            if (kwlen == 2u && memcmp(t, "Kd", 2) == 0) {
                float cr = 0.8f, cg = 0.8f, cb = 0.8f;
                const char *p1 = mi_next_tok_(te, end, &te), *p1e = te;
                const char *p2 = p1 ? mi_next_tok_(te, end, &te) : NULL, *p2e = te;
                const char *p3 = p2 ? mi_next_tok_(te, end, &te) : NULL, *p3e = te;
                if (p1 && p2 && p3 && mi_parse_f32_tok_(p1, p1e, &cr) &&
                    mi_parse_f32_tok_(p2, p2e, &cg) && mi_parse_f32_tok_(p3, p3e, &cb)) {
                    m->base_color.r = cr; m->base_color.g = cg; m->base_color.b = cb;
                }
            } else if ((kwlen == 1u && *t == 'd') || (kwlen == 2u && memcmp(t, "Tr", 2) == 0)) {
                float val = 1.0f;
                const char *p1 = mi_next_tok_(te, end, &te);
                if (p1 && mi_parse_f32_tok_(p1, te, &val)) {
                    m->base_color.a = (*t == 'd') ? val : (1.0f - val);
                }
            } else if (kwlen == 2u && memcmp(t, "Ns", 2) == 0) {
                float ns = 0.0f;
                const char *p1 = mi_next_tok_(te, end, &te);
                if (p1 && mi_parse_f32_tok_(p1, te, &ns) && ns >= 0.0f) {
                    float rough = 1.0f - sqrtf(ns > 1000.0f ? 1.0f : ns / 1000.0f);
                    m->roughness = rough < 0.04f ? 0.04f : (rough > 1.0f ? 1.0f : rough);
                }
            } else if (kwlen == 6u && memcmp(t, "map_Kd", 6) == 0) {
                const char *ps = mi_skip_ws_(te, end);
                const char *pe = end;
                size_t plen;
                while (pe > ps && (pe[-1] == ' ' || pe[-1] == '\t' || pe[-1] == '\r')) pe--;
                plen = (size_t)(pe - ps);
                if (plen > 0u && plen < sizeof(m->map_kd)) {
                    memcpy(m->map_kd, ps, plen);
                    m->map_kd[plen] = '\0';
                    m->has_map_kd = true;
                }
            } else if ((kwlen == 4u && memcmp(t, "norm", 4) == 0) ||
                       (kwlen == 8u && memcmp(t, "map_Bump", 8) == 0) ||
                       (kwlen == 4u && memcmp(t, "bump", 4) == 0)) {
                /* Parse optional '-bm <scale>' and take remaining/last token as texture path.
                 * 'norm' takes priority over 'map_Bump'/'bump' regardless of order. */
                bool is_norm = (kwlen == 4u && memcmp(t, "norm", 4) == 0);
                float parsed_scale = 1.0f;
                const char *last_s = NULL, *last_e = NULL;
                const char *cur = te;
                while ((cur = mi_next_tok_(cur, end, &te)) != NULL) {
                    if ((size_t)(te - cur) == 3u && memcmp(cur, "-bm", 3) == 0) {
                        const char *vs = mi_next_tok_(te, end, &te);
                        float bm = 1.0f;
                        if (vs != NULL) {
                            if (!mi_parse_f32_tok_(vs, te, &bm)) { r = LNV_ERR_INVALID_DATA; goto out; }
                            parsed_scale = bm;
                        }
                        cur = te;
                        continue;
                    }
                    last_s = cur; last_e = te;
                    cur = te;
                }
                if (last_s != NULL) {
                    size_t plen = (size_t)(last_e - last_s);
                    if (is_norm && plen < sizeof(m->map_norm)) {
                        memcpy(m->map_norm, last_s, plen);
                        m->map_norm[plen] = '\0';
                        m->norm_scale = parsed_scale;
                        m->has_map_norm = true;
                    } else if (!is_norm && plen < sizeof(m->map_bump)) {
                        memcpy(m->map_bump, last_s, plen);
                        m->map_bump[plen] = '\0';
                        m->normal_scale = parsed_scale;
                        m->has_map_bump = true;
                    }
                }
            }
        }
    }

out:
    if (scratch != NULL) lnv_free(p->alloc, scratch, scratch_cap, 1u);
    return r;
}

static LnvResult mi_parse_obj_bytes_(MiObjParsed_ *p, const uint8_t *data, size_t len,
                                     const LnvMiResolvedOpts_ *opts,
                                     const LnvFileSystem *ext_fs, const char *base_dir,
                                     LnvMiBudget_ *budget)
{
    size_t pos = 0u, lines = 0u;
    uint32_t mtllib_cnt = 0u;
    int32_t active_mtl = -1;
    MiObjSubGroup_ cur_group;
    char *scratch = NULL;
    size_t scratch_cap = 0u;
    LnvResult r = LNV_OK;

    memset(&cur_group, 0, sizeof(cur_group));
    cur_group.mtl_index = -1;

    for (;;) {
        const char *s = NULL, *end = NULL, *t, *te;
        size_t kwlen;
        bool eof = false;
        r = mi_obj_next_logical_line_(data, len, &pos, &lines, &scratch, &scratch_cap, p->alloc, budget,
                                      &s, &end, &eof);
        if (r != LNV_OK) goto out;
        if (eof) break;

        t = mi_next_tok_(s, end, &te);
        if (t == NULL) continue;
        kwlen = (size_t)(te - t);

        if (kwlen == 1u && *t == 'v') {
            float x = 0.0f, y = 0.0f, z = 0.0f, w = 1.0f;
            const char *p1 = mi_next_tok_(te, end, &te), *p1e = te;
            const char *p2 = p1 ? mi_next_tok_(te, end, &te) : NULL, *p2e = te;
            const char *p3 = p2 ? mi_next_tok_(te, end, &te) : NULL, *p3e = te;
            const char *p4 = p3 ? mi_next_tok_(te, end, &te) : NULL, *p4e = te;
            LnvVec3 v;
            if (!p1 || !p2 || !p3 || !mi_parse_f32_tok_(p1, p1e, &x) ||
                !mi_parse_f32_tok_(p2, p2e, &y) || !mi_parse_f32_tok_(p3, p3e, &z)) {
                r = LNV_ERR_INVALID_DATA;
                goto out;
            }
            if (p4) {
                if (!mi_parse_f32_tok_(p4, p4e, &w)) { r = LNV_ERR_INVALID_DATA; goto out; }
                if (fabsf(w) > 1e-6f && w != 1.0f) {
                    x /= w; y /= w; z /= w;
                    if (!isfinite(x) || !isfinite(y) || !isfinite(z)) {
                        r = LNV_ERR_INVALID_DATA;
                        goto out;
                    }
                }
            }
            if (p->v.count >= (size_t)opts->max_vertices) { r = LNV_ERR_LIMIT_EXCEEDED; goto out; }
            v = lnv_vec3(x, y, z);
            if (lnv_vec_push(&p->v, &v) != LNV_OK) { r = lnv_mi_budget_oom_err_(budget); goto out; }
        } else if (kwlen == 2u && memcmp(t, "vt", 2) == 0) {
            float u = 0.0f, v = 0.0f;
            const char *p1 = mi_next_tok_(te, end, &te), *p1e = te;
            const char *p2 = p1 ? mi_next_tok_(te, end, &te) : NULL, *p2e = te;
            LnvVec2 uv;
            if (!p1 || !p2 || !mi_parse_f32_tok_(p1, p1e, &u) || !mi_parse_f32_tok_(p2, p2e, &v)) {
                r = LNV_ERR_INVALID_DATA;
                goto out;
            }
            if (p->vt.count >= (size_t)opts->max_vertices) { r = LNV_ERR_LIMIT_EXCEEDED; goto out; }
            /* OBJ V originates at bottom-left; flip to top-left to match uploaded image rows and glTF. */
            uv = lnv_vec2(u, 1.0f - v);
            if (lnv_vec_push(&p->vt, &uv) != LNV_OK) { r = lnv_mi_budget_oom_err_(budget); goto out; }
        } else if (kwlen == 2u && memcmp(t, "vn", 2) == 0) {
            float nx = 0.0f, ny = 1.0f, nz = 0.0f;
            const char *p1 = mi_next_tok_(te, end, &te), *p1e = te;
            const char *p2 = p1 ? mi_next_tok_(te, end, &te) : NULL, *p2e = te;
            const char *p3 = p2 ? mi_next_tok_(te, end, &te) : NULL, *p3e = te;
            LnvVec3 n;
            if (!p1 || !p2 || !p3 || !mi_parse_f32_tok_(p1, p1e, &nx) ||
                !mi_parse_f32_tok_(p2, p2e, &ny) || !mi_parse_f32_tok_(p3, p3e, &nz)) {
                r = LNV_ERR_INVALID_DATA;
                goto out;
            }
            if (p->vn.count >= (size_t)opts->max_vertices) { r = LNV_ERR_LIMIT_EXCEEDED; goto out; }
            n = lnv_vec3(nx, ny, nz);
            if (lnv_vec_push(&p->vn, &n) != LNV_OK) { r = lnv_mi_budget_oom_err_(budget); goto out; }
            p->has_any_vn = true;
        } else if (kwlen == 1u && *t == 'f') {
            uint32_t fverts[LNV_MI_OBJ_MAX_FACE_VERTS_];
            uint32_t fcnt = 0u, k;
            const char *ft = te;
            while ((ft = mi_next_tok_(ft, end, &te)) != NULL) {
                const char *sl1 = (const char *)memchr(ft, '/', (size_t)(te - ft));
                const char *sl2 = sl1 ? (const char *)memchr(sl1 + 1, '/', (size_t)(te - (sl1 + 1))) : NULL;
                int64_t rvi = 0, rvti = 0, rvni = 0;
                int32_t vi, vti = -1, vni = -1;
                LnvVec3 vp, vn_val = lnv_vec3(0.0f, 1.0f, 0.0f);
                LnvVec2 vt_val = lnv_vec2(0.0f, 0.0f);
                uint32_t out_vidx;
                if (fcnt >= LNV_MI_OBJ_MAX_FACE_VERTS_) { r = LNV_ERR_LIMIT_EXCEEDED; goto out; }
                if (!mi_parse_i64_tok_(ft, sl1 ? sl1 : te, &rvi)) { r = LNV_ERR_INVALID_DATA; goto out; }
                vi = mi_resolve_obj_index_(rvi, p->v.count);
                if (vi < 0) { r = LNV_ERR_INVALID_DATA; goto out; }
                if (sl1 != NULL) {
                    const char *vt_end = sl2 ? sl2 : te;
                    if (vt_end > sl1 + 1) {
                        if (!mi_parse_i64_tok_(sl1 + 1, vt_end, &rvti)) { r = LNV_ERR_INVALID_DATA; goto out; }
                        vti = mi_resolve_obj_index_(rvti, p->vt.count);
                        if (vti < 0) { r = LNV_ERR_INVALID_DATA; goto out; }
                    }
                    if (sl2 != NULL && te > sl2 + 1) {
                        if (!mi_parse_i64_tok_(sl2 + 1, te, &rvni)) { r = LNV_ERR_INVALID_DATA; goto out; }
                        vni = mi_resolve_obj_index_(rvni, p->vn.count);
                        if (vni < 0) { r = LNV_ERR_INVALID_DATA; goto out; }
                    }
                }
                if (p->pos.count >= (size_t)opts->max_vertices) { r = LNV_ERR_LIMIT_EXCEEDED; goto out; }
                vp = *(const LnvVec3 *)lnv_vec_at(&p->v, (size_t)vi);
                if (vti >= 0) vt_val = *(const LnvVec2 *)lnv_vec_at(&p->vt, (size_t)vti);
                if (vni >= 0) vn_val = *(const LnvVec3 *)lnv_vec_at(&p->vn, (size_t)vni);
                out_vidx = (uint32_t)p->pos.count;
                if (lnv_vec_push(&p->pos, &vp) != LNV_OK ||
                    lnv_vec_push(&p->uv, &vt_val) != LNV_OK ||
                    lnv_vec_push(&p->nrm, &vn_val) != LNV_OK) {
                    r = lnv_mi_budget_oom_err_(budget);
                    goto out;
                }
                fverts[fcnt++] = out_vidx;
                ft = te;
            }
            if (fcnt < 3u) { r = LNV_ERR_INVALID_DATA; goto out; }
            for (k = 1u; k + 1u < fcnt; ++k) {
                uint32_t tri[3] = {fverts[0], fverts[k], fverts[k + 1u]};
                uint32_t ti;
                if (p->idx.count + 3u > (size_t)opts->max_indices) { r = LNV_ERR_LIMIT_EXCEEDED; goto out; }
                for (ti = 0u; ti < 3u; ++ti) {
                    if (lnv_vec_push(&p->idx, &tri[ti]) != LNV_OK) {
                        r = lnv_mi_budget_oom_err_(budget);
                        goto out;
                    }
                }
                cur_group.index_count += 3u;
            }
        } else if (kwlen == 6u && memcmp(t, "mtllib", 6) == 0) {
            const char *ms = mi_skip_ws_(te, end);
            const char *me = end;
            char rel_path[512];
            char norm[1024];
            size_t mlen;
            if (++mtllib_cnt > LNV_MI_OBJ_MAX_MTLLIBS_) { r = LNV_ERR_LIMIT_EXCEEDED; goto out; }
            while (me > ms && (me[-1] == ' ' || me[-1] == '\t' || me[-1] == '\r')) me--;
            mlen = (size_t)(me - ms);
            if (mlen == 0u || mlen >= sizeof(rel_path)) { r = LNV_ERR_INVALID_DATA; goto out; }
            memcpy(rel_path, ms, mlen);
            rel_path[mlen] = '\0';
            if (lnv_mi_sanitize_uri_path_(base_dir, rel_path, norm, sizeof(norm)) != LNV_OK) {
                r = LNV_ERR_INVALID_DATA;
                goto out;
            }
            if (opts->allow_external_files && ext_fs != NULL) {
                void *mdata = NULL;
                size_t msz = 0u;
                uint64_t ext_rem, max_read;
                LnvResult mr;
                if (budget->ext_read_bytes >= budget->ext_budget_bytes) { r = LNV_ERR_LIMIT_EXCEEDED; goto out; }
                ext_rem = budget->ext_budget_bytes - budget->ext_read_bytes;
                max_read = ext_rem < opts->max_file_bytes ? ext_rem : opts->max_file_bytes;
                mr = lnv_mi_read_sandbox_file_(ext_fs, norm, max_read, p->alloc, &mdata, &msz);
                if (mr == LNV_OK) {
                    budget->ext_read_bytes += (uint64_t)msz;
                    if (mdata != NULL) {
                        mr = mi_parse_mtl_bytes_(p, (const uint8_t *)mdata, msz, opts, budget);
                        lnv_free(p->alloc, mdata, msz, 16u);
                        if (mr != LNV_OK) { r = mr; goto out; }
                    }
                } else if (mr != LNV_ERR_NOT_FOUND) {
                    r = (mr == LNV_ERR_OUT_OF_MEMORY) ? lnv_mi_budget_oom_err_(budget) : mr;
                    goto out;
                }
            }
        } else if (kwlen == 6u && memcmp(t, "usemtl", 6) == 0) {
            const char *ms = mi_skip_ws_(te, end);
            const char *me = end;
            size_t mlen;
            int32_t next_mtl;
            while (me > ms && (me[-1] == ' ' || me[-1] == '\t' || me[-1] == '\r')) me--;
            mlen = (size_t)(me - ms);
            next_mtl = mi_obj_mtl_ht_find_(p, ms, mlen);
            if (cur_group.index_count > 0u && next_mtl != active_mtl) {
                if (p->groups.count >= LNV_MI_MAX_PRIMITIVES_) { r = LNV_ERR_LIMIT_EXCEEDED; goto out; }
                if (lnv_vec_push(&p->groups, &cur_group) != LNV_OK) {
                    r = lnv_mi_budget_oom_err_(budget);
                    goto out;
                }
                cur_group.index_offset += cur_group.index_count;
                cur_group.index_count = 0u;
            }
            active_mtl = next_mtl;
            cur_group.mtl_index = active_mtl;
        }
    }

    if (cur_group.index_count > 0u) {
        if (p->groups.count >= LNV_MI_MAX_PRIMITIVES_) { r = LNV_ERR_LIMIT_EXCEEDED; goto out; }
        if (lnv_vec_push(&p->groups, &cur_group) != LNV_OK) { r = lnv_mi_budget_oom_err_(budget); goto out; }
    }
    if (p->pos.count == 0u || p->idx.count == 0u) { r = LNV_ERR_INVALID_DATA; goto out; }

out:
    if (scratch != NULL) lnv_free(p->alloc, scratch, scratch_cap, 1u);
    return r;
}

static LnvResult mi_obj_load_tex_(LnvMiTracker_ *tr, LnvMiBudget_ *budget,
                                  const LnvFileSystem *ext_fs, const char *base_dir,
                                  const char *rel_path, bool srgb, LnvGpuTexture *out_tex)
{
    char norm[1024];
    void *ib = NULL;
    size_t isz = 0u;
    uint64_t ext_rem, max_read;
    LnvResult mr;

    mr = lnv_mi_sanitize_uri_path_(base_dir, rel_path, norm, sizeof(norm));
    if (mr != LNV_OK) return mr;
    if (budget->ext_read_bytes >= budget->ext_budget_bytes) return LNV_ERR_LIMIT_EXCEEDED;
    ext_rem = budget->ext_budget_bytes - budget->ext_read_bytes;
    max_read = ext_rem < tr->opts.max_file_bytes ? ext_rem : tr->opts.max_file_bytes;
    mr = lnv_mi_read_sandbox_file_(ext_fs, norm, max_read, &budget->iface, &ib, &isz);
    if (mr == LNV_ERR_NOT_FOUND) {
        LNV_LOG_WARNF(lnv_s3d_get_context_(tr->scene), "model_import",
                      "OBJ texture '%s' not found in sandbox; continuing without texture", norm);
        return LNV_OK; /* Optional missing texture tolerance (matches mtllib / KI-285). */
    }
    if (mr != LNV_OK) return (mr == LNV_ERR_OUT_OF_MEMORY) ? lnv_mi_budget_oom_err_(budget) : mr;

    budget->ext_read_bytes += (uint64_t)isz;
    if (isz == 0u) {
        if (ib != NULL) lnv_free(&budget->iface, ib, isz, 16u);
        return LNV_ERR_INVALID_DATA;
    }
    mr = lnv_mi_upload_image_bytes_(tr, ib, isz, srgb, out_tex);
    if (ib != NULL) lnv_free(&budget->iface, ib, isz, 16u);
    return mr;
}

LnvResult lnv_model_import_obj_memory(LnvScene3D *scene, const void *data, size_t byte_len,
                                      const LnvFileSystem *external_fs, const char *base_dir,
                                      const LnvModelImportOptions *opts,
                                      LnvS3dAsset *out_asset, LnvModelImportStats *out_stats)
{
    LnvMiResolvedOpts_ ropts;
    LnvMiTracker_ tr;
    LnvMiBudget_ budget;
    MiObjParsed_ parsed;
    LnvResult r;
    LnvR3dMaterial *mats = NULL;
    bool *mat_has_norm = NULL;
    LnvR3dMaterial def_mat = {0};
    LnvR3dSubmesh *subs = NULL;
    LnvR3dMaterial *sub_mats = NULL;
    LnvVec4 *tangents = NULL;
    size_t mats_bytes = 0u, mhn_bytes = 0u, subs_bytes = 0u, sm_bytes = 0u, tan_bytes = 0u;
    LnvR3dMesh mesh = {0};
    LnvS3dNode mesh_node = {0};
    uint32_t n_mtls, n_subs, i;
    bool any_used_norm = false;

    if (out_asset != NULL) out_asset->id = 0u;
    if (scene == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (lnv_mi_check_thread_(scene) != LNV_OK) return LNV_ERR_WRONG_THREAD;
    if (data == NULL || byte_len == 0u || out_asset == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_mi_resolve_opts_(opts, &ropts);
    if (r != LNV_OK) return r;
    if ((uint64_t)byte_len > ropts.max_file_bytes) return LNV_ERR_LIMIT_EXCEEDED;

    r = lnv_mi_tracker_init_(&tr, scene, &ropts);
    if (r != LNV_OK) return r;
    lnv_mi_budget_init_(&budget, tr.alloc, ropts.max_memory_budget_bytes, LNV_MI_MAX_EXT_BYTES_);
    mi_obj_parsed_init_(&parsed, &budget.iface);

    r = mi_parse_obj_bytes_(&parsed, (const uint8_t *)data, byte_len, &ropts, external_fs, base_dir, &budget);
    if (r != LNV_OK) goto fail;

    if (!parsed.has_any_vn && ropts.generate_missing_normals) {
        lnv_mi_compute_flat_normals_(
            (const LnvVec3 *)parsed.pos.data, (uint32_t)parsed.pos.count,
            (const uint32_t *)parsed.idx.data, (uint32_t)parsed.idx.count,
            (LnvVec3 *)parsed.nrm.data);
    }

    n_mtls = (uint32_t)parsed.mtls.count;
    if (n_mtls > 0u) {
        if (lnv_mul_overflow_size((size_t)n_mtls, sizeof(LnvR3dMaterial), &mats_bytes) ||
            lnv_mul_overflow_size((size_t)n_mtls, sizeof(bool), &mhn_bytes)) {
            r = LNV_ERR_LIMIT_EXCEEDED;
            goto fail;
        }
        mats = (LnvR3dMaterial *)lnv_alloc(&budget.iface, mats_bytes, LNV_ALIGNOF(LnvR3dMaterial));
        mat_has_norm = (bool *)lnv_alloc(&budget.iface, mhn_bytes, LNV_ALIGNOF(bool));
        if (!mats || !mat_has_norm) { r = lnv_mi_budget_oom_err_(&budget); goto fail; }
        memset(mats, 0, mats_bytes);
        memset(mat_has_norm, 0, mhn_bytes);
        for (i = 0u; i < n_mtls; ++i) {
            const MiObjMtl_ *om = (const MiObjMtl_ *)lnv_vec_at(&parsed.mtls, i);
            LnvR3dMaterialDesc md = lnv_r3d_material_desc_init();
            md.kind = LNV_R3D_MATERIAL_PBR;
            md.base_color_factor = om->base_color;
            md.metallic_factor = 0.0f;
            md.roughness_factor = om->roughness;
            const char *norm_path = om->has_map_norm ? om->map_norm : (om->has_map_bump ? om->map_bump : NULL);
            md.normal_scale = om->has_map_norm ? om->norm_scale : om->normal_scale;
            if (om->has_map_kd && ropts.allow_external_files && external_fs != NULL) {
                r = mi_obj_load_tex_(&tr, &budget, external_fs, base_dir, om->map_kd, true,
                                     &md.base_color_tex.texture);
                if (r != LNV_OK) goto fail;
            }
            if (norm_path != NULL && ropts.allow_external_files && external_fs != NULL) {
                r = mi_obj_load_tex_(&tr, &budget, external_fs, base_dir, norm_path, false,
                                     &md.normal_tex.texture);
                if (r != LNV_OK) goto fail;
                if (md.normal_tex.texture.id != 0u) mat_has_norm[i] = true;
            }
            r = lnv_r3d_material_create(tr.r3d, &md, &mats[i]);
            if (r != LNV_OK) goto fail;
            r = lnv_mi_push_material_(&tr, mats[i]);
            if (r != LNV_OK) { lnv_r3d_material_destroy(tr.r3d, mats[i]); goto fail; }
        }
    } else {
        LnvR3dMaterialDesc md = lnv_r3d_material_desc_init();
        r = lnv_r3d_material_create(tr.r3d, &md, &def_mat);
        if (r != LNV_OK) goto fail;
        r = lnv_mi_push_material_(&tr, def_mat);
        if (r != LNV_OK) { lnv_r3d_material_destroy(tr.r3d, def_mat); goto fail; }
    }

    n_subs = (uint32_t)parsed.groups.count;
    if (lnv_mul_overflow_size((size_t)n_subs, sizeof(LnvR3dSubmesh), &subs_bytes) ||
        lnv_mul_overflow_size((size_t)n_subs, sizeof(LnvR3dMaterial), &sm_bytes)) {
        r = LNV_ERR_LIMIT_EXCEEDED;
        goto fail;
    }
    subs = (LnvR3dSubmesh *)lnv_alloc(&budget.iface, subs_bytes, LNV_ALIGNOF(LnvR3dSubmesh));
    sub_mats = (LnvR3dMaterial *)lnv_alloc(&budget.iface, sm_bytes, LNV_ALIGNOF(LnvR3dMaterial));
    if (!subs || !sub_mats) { r = lnv_mi_budget_oom_err_(&budget); goto fail; }

    for (i = 0u; i < n_subs; ++i) {
        const MiObjSubGroup_ *g = (const MiObjSubGroup_ *)lnv_vec_at(&parsed.groups, i);
        memset(&subs[i], 0, sizeof(subs[i]));
        subs[i].index_offset = g->index_offset;
        subs[i].index_count = g->index_count;
        subs[i].topology = LNV_GPU_TOPOLOGY_TRIANGLE_LIST;
        subs[i].bounds.min = lnv_vec3(1.0f, 1.0f, 1.0f);
        subs[i].bounds.max = lnv_vec3(-1.0f, -1.0f, -1.0f);
        if (mats != NULL) {
            uint32_t midx = (g->mtl_index >= 0) ? (uint32_t)g->mtl_index : 0u;
            sub_mats[i] = mats[midx];
            if (mat_has_norm[midx]) any_used_norm = true;
        } else {
            sub_mats[i] = def_mat;
        }
    }

    if (any_used_norm && ropts.generate_missing_tangents) {
        if (lnv_mul_overflow_size(parsed.pos.count, sizeof(LnvVec4), &tan_bytes)) {
            r = LNV_ERR_LIMIT_EXCEEDED;
            goto fail;
        }
        tangents = (LnvVec4 *)lnv_alloc(&budget.iface, tan_bytes, LNV_ALIGNOF(LnvVec4));
        if (tangents == NULL) { r = lnv_mi_budget_oom_err_(&budget); goto fail; }
        r = lnv_mi_compute_tangents_(
            (const LnvVec3 *)parsed.pos.data, (const LnvVec3 *)parsed.nrm.data, (const LnvVec2 *)parsed.uv.data,
            (uint32_t)parsed.pos.count, 0u,
            (const uint32_t *)parsed.idx.data, (uint32_t)parsed.idx.count,
            tangents, &budget.iface);
        if (r != LNV_OK) {
            r = (r == LNV_ERR_OUT_OF_MEMORY) ? lnv_mi_budget_oom_err_(&budget) : r;
            goto fail;
        }
    }

    {
        LnvR3dMeshDesc md = lnv_r3d_mesh_desc_init();
        md.vertex_count = (uint32_t)parsed.pos.count;
        md.positions = (const LnvVec3 *)parsed.pos.data;
        md.normals = (const LnvVec3 *)parsed.nrm.data;
        md.tangents = tangents;
        md.uv0 = (const LnvVec2 *)parsed.uv.data;
        md.index_format = LNV_R3D_INDEX_UINT32;
        md.indices = parsed.idx.data;
        md.index_count = (uint32_t)parsed.idx.count;
        md.submeshes = subs;
        md.submesh_count = n_subs;
        md.flags = ropts.retain_mesh_cpu_copy ? LNV_R3D_MESH_RETAIN_CPU_COPY : 0u;
        r = lnv_r3d_mesh_create(tr.r3d, &md, &mesh);
        if (r != LNV_OK) goto fail;
        r = lnv_mi_push_mesh_(&tr, mesh);
        if (r != LNV_OK) { lnv_r3d_mesh_destroy(tr.r3d, mesh); goto fail; }
        tr.vertices_total = md.vertex_count;
        tr.triangles_total = md.index_count / 3u;
    }

    r = lnv_s3d_node_create(scene, ropts.parent_node, "obj_root", &tr.root_node);
    if (r != LNV_OK) goto fail;
    r = lnv_s3d_node_create(scene, tr.root_node, "obj_mesh", &mesh_node);
    if (r != LNV_OK) goto fail;
    r = lnv_mi_push_node_(&tr, mesh_node);
    if (r != LNV_OK) { lnv_s3d_node_destroy(scene, mesh_node); goto fail; }
    r = lnv_s3d_node_set_mesh(scene, mesh_node, mesh, sub_mats, n_subs);
    if (r != LNV_OK) goto fail;

    if (tangents) lnv_free(&budget.iface, tangents, tan_bytes, LNV_ALIGNOF(LnvVec4));
    lnv_free(&budget.iface, sub_mats, sm_bytes, LNV_ALIGNOF(LnvR3dMaterial));
    lnv_free(&budget.iface, subs, subs_bytes, LNV_ALIGNOF(LnvR3dSubmesh));
    if (mat_has_norm) lnv_free(&budget.iface, mat_has_norm, mhn_bytes, LNV_ALIGNOF(bool));
    if (mats) lnv_free(&budget.iface, mats, mats_bytes, LNV_ALIGNOF(LnvR3dMaterial));
    mi_obj_parsed_destroy_(&parsed);
    return lnv_mi_tracker_finalize_(&tr, out_asset, out_stats);

fail:
    if (tangents) lnv_free(&budget.iface, tangents, tan_bytes, LNV_ALIGNOF(LnvVec4));
    if (sub_mats) lnv_free(&budget.iface, sub_mats, sm_bytes, LNV_ALIGNOF(LnvR3dMaterial));
    if (subs) lnv_free(&budget.iface, subs, subs_bytes, LNV_ALIGNOF(LnvR3dSubmesh));
    if (mat_has_norm) lnv_free(&budget.iface, mat_has_norm, mhn_bytes, LNV_ALIGNOF(bool));
    if (mats) lnv_free(&budget.iface, mats, mats_bytes, LNV_ALIGNOF(LnvR3dMaterial));
    mi_obj_parsed_destroy_(&parsed);
    lnv_mi_tracker_rollback_(&tr);
    return r;
}

LnvResult lnv_model_import_obj_fs(LnvScene3D *scene, const LnvFileSystem *fs, const char *path,
                                  const LnvModelImportOptions *opts,
                                  LnvS3dAsset *out_asset, LnvModelImportStats *out_stats)
{
    LnvMiResolvedOpts_ ropts;
    void *data = NULL;
    size_t sz = 0u;
    const LnvAllocator *alloc;
    LnvResult r;
    char base_dir[1024];

    if (out_asset != NULL) out_asset->id = 0u;
    if (scene == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (lnv_mi_check_thread_(scene) != LNV_OK) return LNV_ERR_WRONG_THREAD;
    if (fs == NULL || path == NULL || out_asset == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_mi_resolve_opts_(opts, &ropts);
    if (r != LNV_OK) return r;

    r = lnv_mi_extract_base_dir_(path, base_dir, sizeof(base_dir));
    if (r != LNV_OK) return r;

    alloc = lnv_s3d_get_allocator_(scene);
    r = lnv_mi_read_sandbox_file_(fs, path, ropts.max_file_bytes, alloc, &data, &sz);
    if (r != LNV_OK) return r;

    r = lnv_model_import_obj_memory(scene, data, sz, fs, base_dir, opts, out_asset, out_stats);
    if (data != NULL) lnv_free(alloc, data, sz, 16u);
    return r;
}

LnvResult lnv_mi_fuzz_validate_obj_fs_(const void *data, size_t byte_len,
                                       const LnvFileSystem *external_fs, const char *base_dir,
                                       const LnvAllocator *alloc)
{
    LnvMiResolvedOpts_ ropts;
    LnvMiBudget_ budget;
    MiObjParsed_ parsed;
    LnvResult r;
    if (data == NULL || byte_len == 0u) return LNV_ERR_INVALID_ARGUMENT;
    if (alloc == NULL) alloc = lnv_default_allocator();
    lnv_mi_resolve_opts_(NULL, &ropts);
    ropts.allow_external_files = (external_fs != NULL);
    ropts.max_memory_budget_bytes = 16ULL * 1024ULL * 1024ULL;
    ropts.max_vertices = 65536u;
    ropts.max_indices = 196608u;
    if ((uint64_t)byte_len > ropts.max_file_bytes) return LNV_ERR_LIMIT_EXCEEDED;
    lnv_mi_budget_init_(&budget, alloc, ropts.max_memory_budget_bytes, LNV_MI_MAX_EXT_BYTES_);
    mi_obj_parsed_init_(&parsed, &budget.iface);
    r = mi_parse_obj_bytes_(&parsed, (const uint8_t *)data, byte_len, &ropts, external_fs, base_dir, &budget);
    if (r == LNV_OK && !parsed.has_any_vn && parsed.pos.count > 0u && parsed.idx.count > 0u) {
        r = lnv_vec_resize(&parsed.nrm, parsed.pos.count);
        if (r == LNV_OK) {
            lnv_mi_compute_flat_normals_((const LnvVec3 *)parsed.pos.data, (uint32_t)parsed.pos.count,
                                         (const uint32_t *)parsed.idx.data, (uint32_t)parsed.idx.count,
                                         (LnvVec3 *)parsed.nrm.data);
        } else {
            r = lnv_mi_budget_oom_err_(&budget);
        }
    }
    mi_obj_parsed_destroy_(&parsed);
    return r;
}

LnvResult lnv_mi_fuzz_validate_obj_(const void *data, size_t byte_len)
{
    return lnv_mi_fuzz_validate_obj_fs_(data, byte_len, NULL, NULL, lnv_default_allocator());
}
