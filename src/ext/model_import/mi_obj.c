/*
 * Lunivect Ext::ModelImport - lightweight, locale-independent Wavefront OBJ (+MTL) parser.
 * SPDX-License-Identifier: MIT
 */
#include "mi_internal.h"

#include <math.h>
#include <string.h>

typedef struct MiObjMtl_ {
    char name[128];
    LnvColor base_color;
    float roughness;
    char map_kd[512];
    char map_bump[512];
    bool has_map_kd;
    bool has_map_bump;
} MiObjMtl_;

typedef struct MiObjSubGroup_ {
    uint32_t index_offset;
    uint32_t index_count;
    int32_t mtl_index;
} MiObjSubGroup_;

typedef struct MiObjParsed_ {
    LnvVec v;    /* LnvVec3 */
    LnvVec vt;   /* LnvVec2 */
    LnvVec vn;   /* LnvVec3 */
    LnvVec pos;  /* LnvVec3 expanded vertices */
    LnvVec nrm;  /* LnvVec3 */
    LnvVec uv;   /* LnvVec2 */
    LnvVec idx;  /* uint32_t */
    LnvVec mtls; /* MiObjMtl_ */
    LnvVec groups; /* MiObjSubGroup_ */
    bool has_any_vn;
} MiObjParsed_;

static void mi_obj_parsed_init_(MiObjParsed_ *p, const LnvAllocator *alloc)
{
    memset(p, 0, sizeof(*p));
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
    if (len == 0u) return false;
    if (lnv_parse_f64(s, len, &d, &consumed) != LNV_OK || consumed != len) return false;
    if (!isfinite(d)) return false;
    *out_v = (float)d;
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

static LnvResult mi_parse_mtl_bytes_(MiObjParsed_ *p, const uint8_t *data, size_t len)
{
    size_t pos = 0u, lines = 0u;
    int32_t cur_idx = -1;
    while (pos < len) {
        size_t nl = pos;
        const char *s, *end, *t, *te;
        while (nl < len && data[nl] != '\n') nl++;
        if (nl - pos > LNV_MI_OBJ_MAX_LINE_BYTES_) return LNV_ERR_LIMIT_EXCEEDED;
        if (++lines > LNV_MI_OBJ_MAX_LINES_) return LNV_ERR_LIMIT_EXCEEDED;
        s = (const char *)(data + pos);
        end = (const char *)(data + nl);
        pos = (nl < len) ? nl + 1u : len;

        t = mi_next_tok_(s, end, &te);
        if (t == NULL || *t == '#') continue;

        if ((size_t)(te - t) == 6u && memcmp(t, "newmtl", 6) == 0) {
            const char *ns = mi_skip_ws_(te, end);
            const char *ne = end;
            MiObjMtl_ m;
            size_t nlen;
            while (ne > ns && (ne[-1] == ' ' || ne[-1] == '\t' || ne[-1] == '\r')) ne--;
            if (p->mtls.count >= LNV_MI_MAX_MATERIALS_) return LNV_ERR_LIMIT_EXCEEDED;
            memset(&m, 0, sizeof(m));
            m.base_color.r = 0.8f; m.base_color.g = 0.8f; m.base_color.b = 0.8f; m.base_color.a = 1.0f;
            m.roughness = 0.65f;
            nlen = (size_t)(ne - ns);
            if (nlen >= sizeof(m.name)) nlen = sizeof(m.name) - 1u;
            if (nlen > 0u) memcpy(m.name, ns, nlen);
            m.name[nlen] = '\0';
            if (lnv_vec_push(&p->mtls, &m) != LNV_OK) return LNV_ERR_OUT_OF_MEMORY;
            cur_idx = (int32_t)(p->mtls.count - 1u);
        } else if (cur_idx >= 0) {
            MiObjMtl_ *m = (MiObjMtl_ *)lnv_vec_at(&p->mtls, (size_t)cur_idx);
            size_t kwlen = (size_t)(te - t);
            if (kwlen == 2u && memcmp(t, "Kd", 2) == 0) {
                float r = 0.8f, g = 0.8f, b = 0.8f;
                const char *t1 = mi_next_tok_(te, end, &te);
                const char *t2 = t1 ? mi_next_tok_(te, end, &te) : NULL;
                const char *t3 = t2 ? mi_next_tok_(te, end, &te) : NULL;
                (void)t3;
                /* Re-parse cleanly from s after Kd. */
                {
                    const char *p1 = mi_next_tok_(t + 2, end, &te);
                    const char *p1e = te;
                    const char *p2 = p1 ? mi_next_tok_(te, end, &te) : NULL;
                    const char *p2e = te;
                    const char *p3 = p2 ? mi_next_tok_(te, end, &te) : NULL;
                    const char *p3e = te;
                    if (p1 && p2 && p3 && mi_parse_f32_tok_(p1, p1e, &r) &&
                        mi_parse_f32_tok_(p2, p2e, &g) && mi_parse_f32_tok_(p3, p3e, &b)) {
                        m->base_color.r = r; m->base_color.g = g; m->base_color.b = b;
                    }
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
                    float r = 1.0f - sqrtf(ns > 1000.0f ? 1.0f : ns / 1000.0f);
                    m->roughness = r < 0.04f ? 0.04f : (r > 1.0f ? 1.0f : r);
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
            } else if ((kwlen == 8u && memcmp(t, "map_Bump", 8) == 0) ||
                       (kwlen == 4u && memcmp(t, "bump", 4) == 0)) {
                /* Skip optional '-bm <val>' prefix if present; take last token as path. */
                const char *last_s = NULL, *last_e = NULL;
                const char *cur = te;
                while ((cur = mi_next_tok_(cur, end, &te)) != NULL) {
                    last_s = cur; last_e = te;
                    cur = te;
                }
                if (last_s != NULL && (size_t)(last_e - last_s) < sizeof(m->map_bump)) {
                    size_t plen = (size_t)(last_e - last_s);
                    memcpy(m->map_bump, last_s, plen);
                    m->map_bump[plen] = '\0';
                    m->has_map_bump = true;
                }
            }
        }
    }
    return LNV_OK;
}

static LnvResult mi_parse_obj_bytes_(MiObjParsed_ *p, const uint8_t *data, size_t len,
                                     const LnvMiResolvedOpts_ *opts,
                                     const LnvFileSystem *ext_fs, const char *base_dir,
                                     const LnvAllocator *alloc)
{
    size_t pos = 0u, lines = 0u;
    uint32_t mtllib_cnt = 0u;
    int32_t active_mtl = -1;
    MiObjSubGroup_ cur_group;
    memset(&cur_group, 0, sizeof(cur_group));
    cur_group.mtl_index = -1;

    while (pos < len) {
        size_t nl = pos;
        const char *s, *end, *t, *te;
        size_t kwlen;
        while (nl < len && data[nl] != '\n') nl++;
        if (nl - pos > LNV_MI_OBJ_MAX_LINE_BYTES_) return LNV_ERR_LIMIT_EXCEEDED;
        if (++lines > LNV_MI_OBJ_MAX_LINES_) return LNV_ERR_LIMIT_EXCEEDED;
        s = (const char *)(data + pos);
        end = (const char *)(data + nl);
        pos = (nl < len) ? nl + 1u : len;

        t = mi_next_tok_(s, end, &te);
        if (t == NULL || *t == '#') continue;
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
                return LNV_ERR_INVALID_DATA;
            }
            if (p4 && mi_parse_f32_tok_(p4, p4e, &w) && fabsf(w) > 1e-6f && w != 1.0f) {
                x /= w; y /= w; z /= w;
            }
            if (p->v.count >= opts->max_vertices) return LNV_ERR_LIMIT_EXCEEDED;
            v = lnv_vec3(x, y, z);
            if (lnv_vec_push(&p->v, &v) != LNV_OK) return LNV_ERR_OUT_OF_MEMORY;
        } else if (kwlen == 2u && memcmp(t, "vt", 2) == 0) {
            float u = 0.0f, v = 0.0f;
            const char *p1 = mi_next_tok_(te, end, &te), *p1e = te;
            const char *p2 = p1 ? mi_next_tok_(te, end, &te) : NULL, *p2e = te;
            LnvVec2 uv;
            if (!p1 || !p2 || !mi_parse_f32_tok_(p1, p1e, &u) || !mi_parse_f32_tok_(p2, p2e, &v)) {
                return LNV_ERR_INVALID_DATA;
            }
            uv = lnv_vec2(u, v);
            if (lnv_vec_push(&p->vt, &uv) != LNV_OK) return LNV_ERR_OUT_OF_MEMORY;
        } else if (kwlen == 2u && memcmp(t, "vn", 2) == 0) {
            float nx = 0.0f, ny = 1.0f, nz = 0.0f;
            const char *p1 = mi_next_tok_(te, end, &te), *p1e = te;
            const char *p2 = p1 ? mi_next_tok_(te, end, &te) : NULL, *p2e = te;
            const char *p3 = p2 ? mi_next_tok_(te, end, &te) : NULL, *p3e = te;
            LnvVec3 n;
            if (!p1 || !p2 || !p3 || !mi_parse_f32_tok_(p1, p1e, &nx) ||
                !mi_parse_f32_tok_(p2, p2e, &ny) || !mi_parse_f32_tok_(p3, p3e, &nz)) {
                return LNV_ERR_INVALID_DATA;
            }
            n = lnv_vec3(nx, ny, nz);
            if (lnv_vec_push(&p->vn, &n) != LNV_OK) return LNV_ERR_OUT_OF_MEMORY;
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
                if (fcnt >= LNV_MI_OBJ_MAX_FACE_VERTS_) return LNV_ERR_LIMIT_EXCEEDED;
                if (!mi_parse_i64_tok_(ft, sl1 ? sl1 : te, &rvi)) return LNV_ERR_INVALID_DATA;
                vi = mi_resolve_obj_index_(rvi, p->v.count);
                if (vi < 0) return LNV_ERR_INVALID_DATA;
                if (sl1 != NULL) {
                    const char *vt_end = sl2 ? sl2 : te;
                    if (vt_end > sl1 + 1) {
                        if (!mi_parse_i64_tok_(sl1 + 1, vt_end, &rvti)) return LNV_ERR_INVALID_DATA;
                        vti = mi_resolve_obj_index_(rvti, p->vt.count);
                        if (vti < 0) return LNV_ERR_INVALID_DATA;
                    }
                    if (sl2 != NULL && te > sl2 + 1) {
                        if (!mi_parse_i64_tok_(sl2 + 1, te, &rvni)) return LNV_ERR_INVALID_DATA;
                        vni = mi_resolve_obj_index_(rvni, p->vn.count);
                        if (vni < 0) return LNV_ERR_INVALID_DATA;
                    }
                }
                if (p->pos.count >= opts->max_vertices) return LNV_ERR_LIMIT_EXCEEDED;
                vp = *(const LnvVec3 *)lnv_vec_at(&p->v, (size_t)vi);
                if (vti >= 0) vt_val = *(const LnvVec2 *)lnv_vec_at(&p->vt, (size_t)vti);
                if (vni >= 0) vn_val = *(const LnvVec3 *)lnv_vec_at(&p->vn, (size_t)vni);
                out_vidx = (uint32_t)p->pos.count;
                if (lnv_vec_push(&p->pos, &vp) != LNV_OK ||
                    lnv_vec_push(&p->uv, &vt_val) != LNV_OK ||
                    lnv_vec_push(&p->nrm, &vn_val) != LNV_OK) {
                    return LNV_ERR_OUT_OF_MEMORY;
                }
                fverts[fcnt++] = out_vidx;
                ft = te;
            }
            if (fcnt < 3u) return LNV_ERR_INVALID_DATA;
            for (k = 1u; k + 1u < fcnt; ++k) {
                uint32_t tri[3] = {fverts[0], fverts[k], fverts[k + 1u]};
                uint32_t ti;
                if (p->idx.count + 3u > opts->max_indices) return LNV_ERR_LIMIT_EXCEEDED;
                for (ti = 0u; ti < 3u; ++ti) {
                    if (lnv_vec_push(&p->idx, &tri[ti]) != LNV_OK) return LNV_ERR_OUT_OF_MEMORY;
                }
                cur_group.index_count += 3u;
            }
        } else if (kwlen == 6u && memcmp(t, "mtllib", 6) == 0) {
            const char *ms = mi_skip_ws_(te, end);
            const char *me = end;
            char rel_path[512];
            char norm[1024];
            size_t mlen;
            if (++mtllib_cnt > LNV_MI_OBJ_MAX_MTLLIBS_) return LNV_ERR_LIMIT_EXCEEDED;
            while (me > ms && (me[-1] == ' ' || me[-1] == '\t' || me[-1] == '\r')) me--;
            mlen = (size_t)(me - ms);
            if (mlen == 0u || mlen >= sizeof(rel_path)) return LNV_ERR_INVALID_DATA;
            memcpy(rel_path, ms, mlen);
            rel_path[mlen] = '\0';
            if (lnv_mi_sanitize_uri_path_(base_dir, rel_path, norm, sizeof(norm)) != LNV_OK) {
                return LNV_ERR_INVALID_DATA;
            }
            if (opts->allow_external_files && ext_fs != NULL) {
                void *mdata = NULL;
                size_t msz = 0u;
                LnvResult mr = lnv_mi_read_sandbox_file_(ext_fs, norm, opts->max_file_bytes, alloc, &mdata, &msz);
                if (mr == LNV_OK) {
                    if (mdata != NULL) {
                        mr = mi_parse_mtl_bytes_(p, (const uint8_t *)mdata, msz);
                        lnv_free(alloc, mdata, msz, 16u);
                        if (mr != LNV_OK) return mr;
                    }
                } else if (mr != LNV_ERR_NOT_FOUND) {
                    return mr;
                }
            }
        } else if (kwlen == 6u && memcmp(t, "usemtl", 6) == 0) {
            const char *ms = mi_skip_ws_(te, end);
            const char *me = end;
            size_t mlen, mi;
            int32_t next_mtl = -1;
            while (me > ms && (me[-1] == ' ' || me[-1] == '\t' || me[-1] == '\r')) me--;
            mlen = (size_t)(me - ms);
            for (mi = 0u; mi < p->mtls.count; ++mi) {
                const MiObjMtl_ *m = (const MiObjMtl_ *)lnv_vec_at(&p->mtls, mi);
                if (strlen(m->name) == mlen && memcmp(m->name, ms, mlen) == 0) {
                    next_mtl = (int32_t)mi;
                    break;
                }
            }
            if (cur_group.index_count > 0u && next_mtl != active_mtl) {
                if (p->groups.count >= LNV_MI_MAX_PRIMITIVES_) return LNV_ERR_LIMIT_EXCEEDED;
                if (lnv_vec_push(&p->groups, &cur_group) != LNV_OK) return LNV_ERR_OUT_OF_MEMORY;
                cur_group.index_offset += cur_group.index_count;
                cur_group.index_count = 0u;
            }
            active_mtl = next_mtl;
            cur_group.mtl_index = active_mtl;
        }
    }

    if (cur_group.index_count > 0u) {
        if (p->groups.count >= LNV_MI_MAX_PRIMITIVES_) return LNV_ERR_LIMIT_EXCEEDED;
        if (lnv_vec_push(&p->groups, &cur_group) != LNV_OK) return LNV_ERR_OUT_OF_MEMORY;
    }
    if (p->pos.count == 0u || p->idx.count == 0u) return LNV_ERR_INVALID_DATA;
    return LNV_OK;
}

LnvResult lnv_model_import_obj_memory(LnvScene3D *scene, const void *data, size_t byte_len,
                                      const LnvFileSystem *external_fs, const char *base_dir,
                                      const LnvModelImportOptions *opts,
                                      LnvS3dAsset *out_asset, LnvModelImportStats *out_stats)
{
    LnvMiResolvedOpts_ ropts;
    LnvMiTracker_ tr;
    MiObjParsed_ parsed;
    LnvResult r;
    LnvR3dMaterial *mats = NULL;
    LnvR3dMaterial def_mat = {0};
    LnvR3dSubmesh *subs = NULL;
    LnvR3dMaterial *sub_mats = NULL;
    LnvR3dMesh mesh = {0};
    LnvS3dNode mesh_node = {0};
    uint32_t n_mtls, n_subs, i;

    if (out_asset != NULL) out_asset->id = 0u;
    if (scene == NULL || data == NULL || byte_len == 0u || out_asset == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_mi_resolve_opts_(opts, &ropts);
    if (r != LNV_OK) return r;
    if ((uint64_t)byte_len > ropts.max_file_bytes) return LNV_ERR_LIMIT_EXCEEDED;

    r = lnv_mi_tracker_init_(&tr, scene, &ropts);
    if (r != LNV_OK) return r;
    mi_obj_parsed_init_(&parsed, tr.alloc);

    r = mi_parse_obj_bytes_(&parsed, (const uint8_t *)data, byte_len, &ropts, external_fs, base_dir, tr.alloc);
    if (r != LNV_OK) goto fail;

    if (!parsed.has_any_vn && ropts.generate_missing_normals) {
        lnv_mi_compute_flat_normals_(
            (const LnvVec3 *)parsed.pos.data, (uint32_t)parsed.pos.count,
            (const uint32_t *)parsed.idx.data, (uint32_t)parsed.idx.count,
            (LnvVec3 *)parsed.nrm.data);
    }

    n_mtls = (uint32_t)parsed.mtls.count;
    if (n_mtls > 0u) {
        mats = (LnvR3dMaterial *)lnv_alloc(tr.alloc, (size_t)n_mtls * sizeof(LnvR3dMaterial), LNV_ALIGNOF(LnvR3dMaterial));
        if (!mats) { r = LNV_ERR_OUT_OF_MEMORY; goto fail; }
        memset(mats, 0, (size_t)n_mtls * sizeof(LnvR3dMaterial));
        for (i = 0u; i < n_mtls; ++i) {
            const MiObjMtl_ *om = (const MiObjMtl_ *)lnv_vec_at(&parsed.mtls, i);
            LnvR3dMaterialDesc md = lnv_r3d_material_desc_init();
            md.kind = LNV_R3D_MATERIAL_PBR;
            md.base_color_factor = om->base_color;
            md.metallic_factor = 0.0f;
            md.roughness_factor = om->roughness;
            if (om->has_map_kd && ropts.allow_external_files && external_fs != NULL) {
                char norm[1024];
                void *ib = NULL;
                size_t isz = 0u;
                if (lnv_mi_sanitize_uri_path_(base_dir, om->map_kd, norm, sizeof(norm)) == LNV_OK &&
                    lnv_mi_read_sandbox_file_(external_fs, norm, ropts.max_file_bytes, tr.alloc, &ib, &isz) == LNV_OK) {
                    (void)lnv_mi_upload_image_bytes_(&tr, ib, isz, true, &md.base_color_tex.texture);
                    if (ib) lnv_free(tr.alloc, ib, isz, 16u);
                }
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
    subs = (LnvR3dSubmesh *)lnv_alloc(tr.alloc, (size_t)n_subs * sizeof(LnvR3dSubmesh), LNV_ALIGNOF(LnvR3dSubmesh));
    sub_mats = (LnvR3dMaterial *)lnv_alloc(tr.alloc, (size_t)n_subs * sizeof(LnvR3dMaterial), LNV_ALIGNOF(LnvR3dMaterial));
    if (!subs || !sub_mats) { r = LNV_ERR_OUT_OF_MEMORY; goto fail; }

    for (i = 0u; i < n_subs; ++i) {
        const MiObjSubGroup_ *g = (const MiObjSubGroup_ *)lnv_vec_at(&parsed.groups, i);
        memset(&subs[i], 0, sizeof(subs[i]));
        subs[i].index_offset = g->index_offset;
        subs[i].index_count = g->index_count;
        subs[i].topology = LNV_GPU_TOPOLOGY_TRIANGLE_LIST;
        subs[i].bounds.min = lnv_vec3(1.0f, 1.0f, 1.0f);
        subs[i].bounds.max = lnv_vec3(-1.0f, -1.0f, -1.0f);
        sub_mats[i] = (g->mtl_index >= 0 && mats != NULL) ? mats[g->mtl_index] : (mats ? mats[0] : def_mat);
    }

    {
        LnvR3dMeshDesc md = lnv_r3d_mesh_desc_init();
        md.vertex_count = (uint32_t)parsed.pos.count;
        md.positions = (const LnvVec3 *)parsed.pos.data;
        md.normals = (const LnvVec3 *)parsed.nrm.data;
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

    lnv_free(tr.alloc, sub_mats, (size_t)n_subs * sizeof(LnvR3dMaterial), LNV_ALIGNOF(LnvR3dMaterial));
    lnv_free(tr.alloc, subs, (size_t)n_subs * sizeof(LnvR3dSubmesh), LNV_ALIGNOF(LnvR3dSubmesh));
    if (mats) lnv_free(tr.alloc, mats, (size_t)n_mtls * sizeof(LnvR3dMaterial), LNV_ALIGNOF(LnvR3dMaterial));
    mi_obj_parsed_destroy_(&parsed);
    return lnv_mi_tracker_finalize_(&tr, out_asset, out_stats);

fail:
    if (sub_mats) lnv_free(tr.alloc, sub_mats, parsed.groups.count * sizeof(LnvR3dMaterial), LNV_ALIGNOF(LnvR3dMaterial));
    if (subs) lnv_free(tr.alloc, subs, parsed.groups.count * sizeof(LnvR3dSubmesh), LNV_ALIGNOF(LnvR3dSubmesh));
    if (mats) lnv_free(tr.alloc, mats, parsed.mtls.count * sizeof(LnvR3dMaterial), LNV_ALIGNOF(LnvR3dMaterial));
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
    const char *slash;

    if (out_asset != NULL) out_asset->id = 0u;
    if (scene == NULL || fs == NULL || path == NULL || out_asset == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_mi_resolve_opts_(opts, &ropts);
    if (r != LNV_OK) return r;

    alloc = lnv_s3d_get_allocator_(scene);
    r = lnv_mi_read_sandbox_file_(fs, path, ropts.max_file_bytes, alloc, &data, &sz);
    if (r != LNV_OK) return r;

    base_dir[0] = '\0';
    slash = strrchr(path, '/');
    if (slash == NULL) slash = strrchr(path, '\\');
    if (slash != NULL && (size_t)(slash - path) < sizeof(base_dir)) {
        size_t bl = (size_t)(slash - path);
        memcpy(base_dir, path, bl);
        base_dir[bl] = '\0';
    }
    r = lnv_model_import_obj_memory(scene, data, sz, fs, base_dir, opts, out_asset, out_stats);
    if (data != NULL) lnv_free(alloc, data, sz, 16u);
    return r;
}

LnvResult lnv_mi_fuzz_validate_obj_fs_(const void *data, size_t byte_len,
                                       const LnvFileSystem *external_fs, const char *base_dir,
                                       const LnvAllocator *alloc)
{
    LnvMiResolvedOpts_ ropts;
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
    mi_obj_parsed_init_(&parsed, alloc);
    r = mi_parse_obj_bytes_(&parsed, (const uint8_t *)data, byte_len, &ropts, external_fs, base_dir, alloc);
    if (r == LNV_OK && !parsed.has_any_vn && parsed.pos.count > 0u && parsed.idx.count > 0u) {
        r = lnv_vec_resize(&parsed.nrm, parsed.pos.count);
        if (r == LNV_OK) {
            lnv_mi_compute_flat_normals_((const LnvVec3 *)parsed.pos.data, (uint32_t)parsed.pos.count,
                                         (const uint32_t *)parsed.idx.data, (uint32_t)parsed.idx.count,
                                         (LnvVec3 *)parsed.nrm.data);
        }
    }
    mi_obj_parsed_destroy_(&parsed);
    return r;
}

LnvResult lnv_mi_fuzz_validate_obj_(const void *data, size_t byte_len)
{
    return lnv_mi_fuzz_validate_obj_fs_(data, byte_len, NULL, NULL, lnv_default_allocator());
}
