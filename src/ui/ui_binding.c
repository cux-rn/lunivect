/*
 * Lunivect UI - Data binding, LnvModel integration, and standard LnvStore
 * (T2-UI-01 PR 5/5, RFC-0011 §9, §14).
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"

#include <string.h>

#define LNV_UI_MAX_BINDING_SEGMENTS 16u

/* ==== Path Validation & Prefix Matching (RFC-0011 §9) ======================================== */

static LnvResult lnv_uibind_validate_path_(const char *path, size_t *out_len)
{
    size_t len = 0u;
    uint32_t segs = 0u;
    const char *p;
    if (path == NULL || path[0] == '\0') return LNV_ERR_INVALID_ARGUMENT;
    p = path;
    /* First segment must be an identifier: [A-Za-z_][A-Za-z0-9_]* (RFC-0011 §9, RFC-0015 §2.6). */
    while (*p != '\0') {
        size_t seg_len = 0u;
        char c = *p;
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_')) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        while (*p != '\0' && *p != '.' && *p != '[') {
            c = *p;
            if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) {
                return LNV_ERR_INVALID_ARGUMENT;
            }
            p++;
            len++;
            seg_len++;
            if (len > LNV_UI_MAX_BINDING_PATH) return LNV_ERR_LIMIT_EXCEEDED;
        }
        if (seg_len == 0u) return LNV_ERR_INVALID_ARGUMENT;
        segs++;
        if (segs > LNV_UI_MAX_BINDING_SEGMENTS) return LNV_ERR_LIMIT_EXCEEDED;

        /* Optional consecutive [index] segments immediately following an identifier or another [index]. */
        while (*p == '[') {
            uint64_t idx_val = 0u;
            size_t digits = 0u;
            p++;
            len++;
            if (len > LNV_UI_MAX_BINDING_PATH) return LNV_ERR_LIMIT_EXCEEDED;
            if (*p == '\0' || *p == ']') return LNV_ERR_INVALID_ARGUMENT;
            if (*p == '0' && p[1] != ']') return LNV_ERR_INVALID_ARGUMENT; /* no leading zeros */
            while (*p != '\0' && *p != ']') {
                if (*p < '0' || *p > '9') return LNV_ERR_INVALID_ARGUMENT;
                idx_val = idx_val * 10u + (uint64_t)(*p - '0');
                if (idx_val > (uint64_t)INT32_MAX) return LNV_ERR_INVALID_ARGUMENT;
                p++;
                len++;
                digits++;
                if (len > LNV_UI_MAX_BINDING_PATH) return LNV_ERR_LIMIT_EXCEEDED;
            }
            if (digits == 0u || *p != ']') return LNV_ERR_INVALID_ARGUMENT;
            p++;
            len++;
            if (len > LNV_UI_MAX_BINDING_PATH) return LNV_ERR_LIMIT_EXCEEDED;
            segs++;
            if (segs > LNV_UI_MAX_BINDING_SEGMENTS) return LNV_ERR_LIMIT_EXCEEDED;
        }

        if (*p == '.') {
            p++;
            len++;
            if (len > LNV_UI_MAX_BINDING_PATH) return LNV_ERR_LIMIT_EXCEEDED;
            if (*p == '\0') return LNV_ERR_INVALID_ARGUMENT; /* trailing dot */
        } else if (*p != '\0') {
            return LNV_ERR_INVALID_ARGUMENT;
        }
    }
    if (out_len != NULL) *out_len = len;
    return LNV_OK;
}

/* ==== Self-Contained Value Deep Copy for LnvStore (Independent of Any LnvUi) ================= */

typedef struct LnvStoreVal_ {
    LnvValueType type;
    union {
        bool b;
        int32_t i;
        float f;
        LnvLength length;
        LnvColor8 color;
        struct {
            char *ptr;
            size_t len;
        } str;
        uint32_t bits;
        LnvThickness thickness;
        LnvCornerRadii radii;
        LnvVec2 vec2;
        LnvMat3 transform;
        LnvRender2DImage image;
        struct {
            LnvPaintKind kind;
            LnvColor8 color;
            LnvVec2 p0;
            LnvVec2 p1;
            float radius;
            float angle;
            LnvGradientStop *stops;
            uint32_t stop_count;
            LnvGradientSpread spread;
        } brush;
        int64_t duration_ns;
        LnvEasing easing;
        LnvNode node;
        LnvCommand command;
        struct {
            LnvGridTrack *items;
            char **groups;
            uint32_t count;
        } tracks;
    } u;
} LnvStoreVal_;

static void lnv_store_val_free_(const LnvAllocator *alloc, LnvStoreVal_ *sv)
{
    uint32_t i;
    if (sv == NULL) return;
    if (sv->type == LNV_VALUE_STRING) {
        /* Allocated by lnv_uival_strdup_ with len + 1 bytes; the text may contain NUL bytes, so not strlen(). */
        if (sv->u.str.ptr != NULL) lnv_free(alloc, sv->u.str.ptr, (size_t)sv->u.str.len + 1u, 1u);
        sv->u.str.ptr = NULL;
        sv->u.str.len = 0u;
    } else if (sv->type == LNV_VALUE_BRUSH) {
        if (sv->u.brush.stops != NULL && sv->u.brush.stop_count > 0u) {
            lnv_free(alloc, sv->u.brush.stops, (size_t)sv->u.brush.stop_count * sizeof(LnvGradientStop),
                     LNV_ALIGNOF(LnvGradientStop));
        }
        sv->u.brush.stops = NULL;
        sv->u.brush.stop_count = 0u;
    } else if (sv->type == LNV_VALUE_TRACKS) {
        if (sv->u.tracks.groups != NULL) {
            for (i = 0u; i < sv->u.tracks.count; ++i) {
                lnv_uival_strfree_(alloc, sv->u.tracks.groups[i]);
            }
            lnv_free(alloc, sv->u.tracks.groups, (size_t)sv->u.tracks.count * sizeof(char *), LNV_ALIGNOF(char *));
        }
        if (sv->u.tracks.items != NULL && sv->u.tracks.count > 0u) {
            lnv_free(alloc, sv->u.tracks.items, (size_t)sv->u.tracks.count * sizeof(LnvGridTrack),
                     LNV_ALIGNOF(LnvGridTrack));
        }
        sv->u.tracks.items = NULL;
        sv->u.tracks.groups = NULL;
        sv->u.tracks.count = 0u;
    }
    sv->type = LNV_VALUE_NONE;
}

static LnvResult lnv_store_val_copy_(const LnvAllocator *alloc, const LnvValue *src, LnvStoreVal_ *dst)
{
    LnvStoreVal_ tmp;
    LnvResult r = lnv_uival_validate_raw_(src);
    if (r != LNV_OK) return r;

    memset(&tmp, 0, sizeof(tmp));
    tmp.type = src->type;
    switch (src->type) {
    case LNV_VALUE_NONE: break;
    case LNV_VALUE_BOOL: tmp.u.b = src->u.b; break;
    case LNV_VALUE_INT32: tmp.u.i = src->u.i; break;
    case LNV_VALUE_FLOAT: tmp.u.f = src->u.f; break;
    case LNV_VALUE_LENGTH: tmp.u.length = src->u.length; break;
    case LNV_VALUE_COLOR: tmp.u.color = src->u.color; break;
    case LNV_VALUE_STRING:
        if (src->u.str.len > 0u) {
            tmp.u.str.ptr = lnv_uival_strdup_(alloc, src->u.str.ptr, src->u.str.len);
            if (tmp.u.str.ptr == NULL) return LNV_ERR_OUT_OF_MEMORY;
            tmp.u.str.len = src->u.str.len;
        }
        break;
    case LNV_VALUE_ENUM:
    case LNV_VALUE_FLAGS: tmp.u.bits = src->u.bits; break;
    case LNV_VALUE_THICKNESS: tmp.u.thickness = src->u.thickness; break;
    case LNV_VALUE_CORNER_RADII: tmp.u.radii = src->u.radii; break;
    case LNV_VALUE_SIZE:
    case LNV_VALUE_POINT: tmp.u.vec2 = src->u.vec2; break;
    case LNV_VALUE_TRANSFORM: tmp.u.transform = src->u.transform; break;
    case LNV_VALUE_IMAGE: tmp.u.image = src->u.image; break;
    case LNV_VALUE_BRUSH:
        tmp.u.brush.kind = src->u.brush.kind;
        tmp.u.brush.color = src->u.brush.color;
        tmp.u.brush.p0 = src->u.brush.p0;
        tmp.u.brush.p1 = src->u.brush.p1;
        tmp.u.brush.radius = src->u.brush.radius;
        tmp.u.brush.angle = src->u.brush.angle;
        tmp.u.brush.spread = src->u.brush.spread;
        if (src->u.brush.stop_count > 0u) {
            size_t bytes = 0u;
            if (lnv_mul_overflow_size((size_t)src->u.brush.stop_count, sizeof(LnvGradientStop), &bytes)) {
                return LNV_ERR_OVERFLOW;
            }
            tmp.u.brush.stops = (LnvGradientStop *)lnv_alloc(alloc, bytes, LNV_ALIGNOF(LnvGradientStop));
            if (tmp.u.brush.stops == NULL) return LNV_ERR_OUT_OF_MEMORY;
            memcpy(tmp.u.brush.stops, src->u.brush.stops, bytes);
            tmp.u.brush.stop_count = src->u.brush.stop_count;
        }
        break;
    case LNV_VALUE_DURATION: tmp.u.duration_ns = src->u.duration_ns; break;
    case LNV_VALUE_EASING: tmp.u.easing = src->u.easing; break;
    case LNV_VALUE_NODE: tmp.u.node = src->u.node; break;
    case LNV_VALUE_COMMAND: tmp.u.command = src->u.command; break;
    case LNV_VALUE_TRACKS:
        if (src->u.tracks.count > 0u) {
            size_t ib = 0u, gb = 0u;
            uint32_t i;
            if (lnv_mul_overflow_size((size_t)src->u.tracks.count, sizeof(LnvGridTrack), &ib) ||
                lnv_mul_overflow_size((size_t)src->u.tracks.count, sizeof(char *), &gb)) {
                return LNV_ERR_OVERFLOW;
            }
            tmp.u.tracks.items = (LnvGridTrack *)lnv_alloc(alloc, ib, LNV_ALIGNOF(LnvGridTrack));
            tmp.u.tracks.groups = (char **)lnv_alloc(alloc, gb, LNV_ALIGNOF(char *));
            if (tmp.u.tracks.items == NULL || tmp.u.tracks.groups == NULL) {
                if (tmp.u.tracks.items != NULL) lnv_free(alloc, tmp.u.tracks.items, ib, LNV_ALIGNOF(LnvGridTrack));
                if (tmp.u.tracks.groups != NULL) lnv_free(alloc, tmp.u.tracks.groups, gb, LNV_ALIGNOF(char *));
                return LNV_ERR_OUT_OF_MEMORY;
            }
            memset(tmp.u.tracks.groups, 0, gb);
            tmp.u.tracks.count = src->u.tracks.count;
            for (i = 0u; i < src->u.tracks.count; ++i) {
                tmp.u.tracks.items[i] = src->u.tracks.items[i];
                if (src->u.tracks.items[i].shared_group != NULL && src->u.tracks.items[i].shared_group[0] != '\0') {
                    tmp.u.tracks.groups[i] =
                        lnv_uival_strdup_(alloc, src->u.tracks.items[i].shared_group, strlen(src->u.tracks.items[i].shared_group));
                    if (tmp.u.tracks.groups[i] == NULL) {
                        lnv_store_val_free_(alloc, &tmp);
                        return LNV_ERR_OUT_OF_MEMORY;
                    }
                    tmp.u.tracks.items[i].shared_group = tmp.u.tracks.groups[i];
                } else {
                    tmp.u.tracks.items[i].shared_group = NULL;
                }
            }
        }
        break;
    default:
        return LNV_ERR_INVALID_ARGUMENT;
    }
    *dst = tmp;
    return LNV_OK;
}

static void lnv_store_val_materialize_(const LnvStoreVal_ *sv, LnvValue *dst)
{
    memset(dst, 0, sizeof(*dst));
    dst->type = sv->type;
    switch (sv->type) {
    case LNV_VALUE_NONE: break;
    case LNV_VALUE_BOOL: dst->u.b = sv->u.b; break;
    case LNV_VALUE_INT32: dst->u.i = sv->u.i; break;
    case LNV_VALUE_FLOAT: dst->u.f = sv->u.f; break;
    case LNV_VALUE_LENGTH: dst->u.length = sv->u.length; break;
    case LNV_VALUE_COLOR: dst->u.color = sv->u.color; break;
    case LNV_VALUE_STRING:
        dst->u.str.ptr = sv->u.str.ptr != NULL ? sv->u.str.ptr : "";
        dst->u.str.len = sv->u.str.len;
        break;
    case LNV_VALUE_ENUM:
    case LNV_VALUE_FLAGS: dst->u.bits = sv->u.bits; break;
    case LNV_VALUE_THICKNESS: dst->u.thickness = sv->u.thickness; break;
    case LNV_VALUE_CORNER_RADII: dst->u.radii = sv->u.radii; break;
    case LNV_VALUE_SIZE:
    case LNV_VALUE_POINT: dst->u.vec2 = sv->u.vec2; break;
    case LNV_VALUE_TRANSFORM: dst->u.transform = sv->u.transform; break;
    case LNV_VALUE_IMAGE: dst->u.image = sv->u.image; break;
    case LNV_VALUE_BRUSH:
        dst->u.brush.kind = sv->u.brush.kind;
        dst->u.brush.color = sv->u.brush.color;
        dst->u.brush.p0 = sv->u.brush.p0;
        dst->u.brush.p1 = sv->u.brush.p1;
        dst->u.brush.radius = sv->u.brush.radius;
        dst->u.brush.angle = sv->u.brush.angle;
        dst->u.brush.stops = sv->u.brush.stops;
        dst->u.brush.stop_count = sv->u.brush.stop_count;
        dst->u.brush.spread = sv->u.brush.spread;
        break;
    case LNV_VALUE_DURATION: dst->u.duration_ns = sv->u.duration_ns; break;
    case LNV_VALUE_EASING: dst->u.easing = sv->u.easing; break;
    case LNV_VALUE_NODE: dst->u.node = sv->u.node; break;
    case LNV_VALUE_COMMAND: dst->u.command = sv->u.command; break;
    case LNV_VALUE_TRACKS:
        dst->u.tracks.items = sv->u.tracks.items;
        dst->u.tracks.count = sv->u.tracks.count;
        break;
    default: break;
    }
}

static uint64_t lnv_store_hash_path_(const char *s, size_t len)
{
    uint64_t h = 14695981039346656037ULL;
    size_t i;
    for (i = 0u; i < len; ++i) {
        h ^= (uint8_t)s[i];
        h *= 1099511628211ULL;
    }
    return h != 0u ? h : 1u;
}

static uint64_t lnv_store_hash_u64_(uint64_t x)
{
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebULL;
    x ^= x >> 31;
    return x != 0u ? x : 1u;
}

/* ==== LnvStore Standard Observable Store (RFC-0011 §9) ======================================= */

#define LNV_STORE_SUB_NONE UINT32_MAX

typedef struct LnvStoreItem_ {
    char *path;
    size_t path_len;
    uint64_t hash;
    LnvStoreVal_ val;
} LnvStoreItem_;

typedef struct LnvStoreSub_ {
    uint64_t token;
    char *path;
    size_t path_len;
    uint64_t path_hash;
    LnvModelChangedFn fn;
    void *user;
    uint32_t next_path;          /* bucket chain in sub_path_buckets (LNV_STORE_SUB_NONE = end) */
    uint32_t next_tok;           /* bucket chain in sub_tok_buckets OR free-slot chain */
    bool alive;
} LnvStoreSub_;

struct LnvStore {
    LnvModel model;              /* MUST be first member (RFC-0011 §9) */
    LnvContext *ctx;
    const LnvAllocator *alloc;
    LnvVec items;                /* LnvStoreItem_ */
    uint32_t *item_buckets;      /* open-addressing index into items (0 = empty, else idx + 1) */
    uint32_t item_bucket_cap;
    LnvVec subs;                 /* LnvStoreSub_ (slot-stable with free-list) */
    uint32_t sub_alive_count;
    uint32_t sub_free_head;      /* LNV_STORE_SUB_NONE = none */
    uint32_t *sub_path_buckets;  /* chained bucket heads by path (LNV_STORE_SUB_NONE = empty) */
    uint32_t sub_path_cap;
    uint32_t *sub_tok_buckets;   /* chained bucket heads by token (LNV_STORE_SUB_NONE = empty) */
    uint32_t sub_tok_cap;
    LnvVec notify_scratch;       /* uint64_t tokens snapshot */
    uint64_t next_token;
};

static LnvResult lnv_store_rehash_items_(LnvStore *st, uint32_t new_cap)
{
    uint32_t *nb;
    size_t bytes = 0u, i;
    if (lnv_mul_overflow_size((size_t)new_cap, sizeof(uint32_t), &bytes)) return LNV_ERR_OVERFLOW;
    nb = (uint32_t *)lnv_alloc(st->alloc, bytes, LNV_ALIGNOF(uint32_t));
    if (nb == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(nb, 0, bytes);
    for (i = 0u; i < st->items.count; ++i) {
        const LnvStoreItem_ *it = LNV_VEC_AT(&st->items, LnvStoreItem_, i);
        uint32_t mask = new_cap - 1u;
        uint32_t slot = (uint32_t)(it->hash & mask);
        while (nb[slot] != 0u) slot = (slot + 1u) & mask;
        nb[slot] = (uint32_t)(i + 1u);
    }
    if (st->item_buckets != NULL) {
        lnv_free(st->alloc, st->item_buckets, (size_t)st->item_bucket_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    st->item_buckets = nb;
    st->item_bucket_cap = new_cap;
    return LNV_OK;
}

static size_t lnv_store_find_item_(const LnvStore *st, const char *path, size_t plen, uint64_t hash)
{
    uint32_t mask, slot;
    if (st->item_bucket_cap == 0u) return SIZE_MAX;
    mask = st->item_bucket_cap - 1u;
    slot = (uint32_t)(hash & mask);
    while (st->item_buckets[slot] != 0u) {
        size_t idx = (size_t)(st->item_buckets[slot] - 1u);
        const LnvStoreItem_ *it = LNV_VEC_AT(&st->items, LnvStoreItem_, idx);
        if (it->hash == hash && it->path_len == plen && memcmp(it->path, path, plen) == 0) return idx;
        slot = (slot + 1u) & mask;
    }
    return SIZE_MAX;
}

static LnvResult lnv_store_rehash_subs_(LnvStore *st, uint32_t new_cap)
{
    uint32_t *pb = NULL, *tb = NULL;
    size_t bytes = 0u, i;
    if (lnv_mul_overflow_size((size_t)new_cap, sizeof(uint32_t), &bytes)) return LNV_ERR_OVERFLOW;
    pb = (uint32_t *)lnv_alloc(st->alloc, bytes, LNV_ALIGNOF(uint32_t));
    tb = (uint32_t *)lnv_alloc(st->alloc, bytes, LNV_ALIGNOF(uint32_t));
    if (pb == NULL || tb == NULL) {
        if (pb != NULL) lnv_free(st->alloc, pb, bytes, LNV_ALIGNOF(uint32_t));
        if (tb != NULL) lnv_free(st->alloc, tb, bytes, LNV_ALIGNOF(uint32_t));
        return LNV_ERR_OUT_OF_MEMORY;
    }
    for (i = 0u; i < (size_t)new_cap; ++i) {
        pb[i] = LNV_STORE_SUB_NONE;
        tb[i] = LNV_STORE_SUB_NONE;
    }
    for (i = 0u; i < st->subs.count; ++i) {
        LnvStoreSub_ *s = LNV_VEC_AT(&st->subs, LnvStoreSub_, i);
        uint32_t mask = new_cap - 1u;
        uint32_t pslot, tslot;
        if (!s->alive) continue;
        pslot = (uint32_t)(s->path_hash & mask);
        s->next_path = pb[pslot];
        pb[pslot] = (uint32_t)i;
        tslot = (uint32_t)(lnv_store_hash_u64_(s->token) & mask);
        s->next_tok = tb[tslot];
        tb[tslot] = (uint32_t)i;
    }
    if (st->sub_path_buckets != NULL) {
        lnv_free(st->alloc, st->sub_path_buckets, (size_t)st->sub_path_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    if (st->sub_tok_buckets != NULL) {
        lnv_free(st->alloc, st->sub_tok_buckets, (size_t)st->sub_tok_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    st->sub_path_buckets = pb;
    st->sub_path_cap = new_cap;
    st->sub_tok_buckets = tb;
    st->sub_tok_cap = new_cap;
    return LNV_OK;
}

static LnvResult lnv_store_model_get_(LnvModel *model, const char *path, LnvValue *out_value)
{
    return lnv_store_get((LnvStore *)model, path, out_value);
}

static LnvResult lnv_store_model_set_(LnvModel *model, const char *path, const LnvValue *value)
{
    return lnv_store_set((LnvStore *)model, path, value);
}

static LnvResult lnv_store_model_subscribe_(LnvModel *model, const char *path, LnvModelChangedFn fn, void *user,
                                            uint64_t *out_token)
{
    LnvStore *st = (LnvStore *)model;
    LnvStoreSub_ *s;
    size_t plen = 0u;
    uint32_t idx, pslot, tslot;
    uint64_t phash;
    char *pcopy;
    LnvResult r;
    LNV_VERIFY_ARG(st != NULL && path != NULL && fn != NULL && out_token != NULL);
    *out_token = 0u;
    r = lnv_context_check_thread(st->ctx);
    if (r != LNV_OK) return r;
    r = lnv_uibind_validate_path_(path, &plen);
    if (r != LNV_OK) return r;

    if (st->sub_path_cap == 0u || (st->sub_alive_count + 1u) * 10u >= st->sub_path_cap * 7u) {
        uint32_t new_cap = st->sub_path_cap == 0u ? 16u : st->sub_path_cap * 2u;
        r = lnv_store_rehash_subs_(st, new_cap);
        if (r != LNV_OK) return r;
    }

    pcopy = lnv_uival_strdup_(st->alloc, path, plen);
    if (pcopy == NULL) return LNV_ERR_OUT_OF_MEMORY;

    if (st->sub_free_head != LNV_STORE_SUB_NONE) {
        idx = st->sub_free_head;
        s = LNV_VEC_AT(&st->subs, LnvStoreSub_, idx);
        st->sub_free_head = s->next_tok;
    } else {
        LnvStoreSub_ empty;
        memset(&empty, 0, sizeof(empty));
        r = lnv_vec_push(&st->subs, &empty);
        if (r != LNV_OK) {
            lnv_uival_strfree_(st->alloc, pcopy);
            return r;
        }
        idx = (uint32_t)(st->subs.count - 1u);
        s = LNV_VEC_AT(&st->subs, LnvStoreSub_, idx);
    }

    phash = lnv_store_hash_path_(pcopy, plen);
    s->token = ++st->next_token;
    s->path = pcopy;
    s->path_len = plen;
    s->path_hash = phash;
    s->fn = fn;
    s->user = user;
    s->alive = true;

    pslot = (uint32_t)(phash & (st->sub_path_cap - 1u));
    s->next_path = st->sub_path_buckets[pslot];
    st->sub_path_buckets[pslot] = idx;

    tslot = (uint32_t)(lnv_store_hash_u64_(s->token) & (st->sub_tok_cap - 1u));
    s->next_tok = st->sub_tok_buckets[tslot];
    st->sub_tok_buckets[tslot] = idx;

    st->sub_alive_count++;
    *out_token = s->token;
    return LNV_OK;
}

static void lnv_store_model_unsubscribe_(LnvModel *model, uint64_t token)
{
    LnvStore *st = (LnvStore *)model;
    uint32_t tslot, pslot, *pp, idx = LNV_STORE_SUB_NONE;
    LnvStoreSub_ *s = NULL;
    if (st == NULL || token == 0u || st->sub_tok_cap == 0u) return;
    if (lnv_context_check_thread(st->ctx) != LNV_OK) return;

    tslot = (uint32_t)(lnv_store_hash_u64_(token) & (st->sub_tok_cap - 1u));
    pp = &st->sub_tok_buckets[tslot];
    while (*pp != LNV_STORE_SUB_NONE) {
        idx = *pp;
        s = LNV_VEC_AT(&st->subs, LnvStoreSub_, idx);
        if (s->token == token && s->alive) {
            *pp = s->next_tok;
            break;
        }
        pp = &s->next_tok;
        s = NULL;
    }
    if (s == NULL) return;

    pslot = (uint32_t)(s->path_hash & (st->sub_path_cap - 1u));
    pp = &st->sub_path_buckets[pslot];
    while (*pp != LNV_STORE_SUB_NONE) {
        if (*pp == idx) {
            *pp = s->next_path;
            break;
        }
        pp = &LNV_VEC_AT(&st->subs, LnvStoreSub_, *pp)->next_path;
    }

    lnv_uival_strfree_(st->alloc, s->path);
    s->path = NULL;
    s->path_len = 0u;
    s->alive = false;
    s->next_path = LNV_STORE_SUB_NONE;
    s->next_tok = st->sub_free_head;
    st->sub_free_head = idx;
    if (st->sub_alive_count > 0u) st->sub_alive_count--;
}

static const LnvModelVtbl lnv_store_vtbl_ = {
    (uint32_t)sizeof(LnvModelVtbl),
    lnv_store_model_get_,
    lnv_store_model_set_,
    lnv_store_model_subscribe_,
    lnv_store_model_unsubscribe_,
};

LnvResult lnv_store_create(LnvContext *ctx, const LnvStoreDesc *desc, LnvStore **out_store)
{
    LnvStoreDesc d = lnv_store_desc_default();
    const LnvAllocator *alloc;
    LnvStore *st;
    LnvResult r;

    LNV_VERIFY_ARG(ctx != NULL && out_store != NULL);
    *out_store = NULL;
    r = lnv_context_check_thread(ctx);
    if (r != LNV_OK) return r;
    if (desc != NULL) {
        if (desc->size < sizeof(LnvStoreDesc)) {
            return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_store_create: invalid desc size");
        }
        d = *desc;
    }

    alloc = lnv_context_allocator(ctx);
    st = (LnvStore *)lnv_alloc(alloc, sizeof(LnvStore), LNV_ALIGNOF(LnvStore));
    if (st == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(st, 0, sizeof(*st));
    st->model.vtbl = &lnv_store_vtbl_;
    st->ctx = ctx;
    st->alloc = alloc;
    st->sub_free_head = LNV_STORE_SUB_NONE;
    lnv_vec_init(&st->items, alloc, sizeof(LnvStoreItem_), LNV_ALIGNOF(LnvStoreItem_));
    lnv_vec_init(&st->subs, alloc, sizeof(LnvStoreSub_), LNV_ALIGNOF(LnvStoreSub_));
    lnv_vec_init(&st->notify_scratch, alloc, sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    if (d.initial_capacity > 0u) {
        r = lnv_vec_reserve(&st->items, (size_t)d.initial_capacity);
        if (r != LNV_OK) {
            lnv_vec_destroy(&st->items);
            lnv_vec_destroy(&st->subs);
            lnv_vec_destroy(&st->notify_scratch);
            lnv_free(alloc, st, sizeof(LnvStore), LNV_ALIGNOF(LnvStore));
            return r;
        }
    }
    lnv_context_object_created(ctx);
    *out_store = st;
    return LNV_OK;
}

void lnv_store_destroy(LnvStore *store)
{
    size_t i;
    LnvContext *ctx;
    const LnvAllocator *alloc;
    if (store == NULL) return;
    ctx = store->ctx;
    alloc = store->alloc;
    for (i = 0u; i < store->items.count; ++i) {
        LnvStoreItem_ *it = LNV_VEC_AT(&store->items, LnvStoreItem_, i);
        lnv_uival_strfree_(alloc, it->path);
        lnv_store_val_free_(alloc, &it->val);
    }
    for (i = 0u; i < store->subs.count; ++i) {
        LnvStoreSub_ *s = LNV_VEC_AT(&store->subs, LnvStoreSub_, i);
        if (s->alive) lnv_uival_strfree_(alloc, s->path);
    }
    if (store->item_buckets != NULL) {
        lnv_free(alloc, store->item_buckets, (size_t)store->item_bucket_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    if (store->sub_path_buckets != NULL) {
        lnv_free(alloc, store->sub_path_buckets, (size_t)store->sub_path_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    if (store->sub_tok_buckets != NULL) {
        lnv_free(alloc, store->sub_tok_buckets, (size_t)store->sub_tok_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    lnv_vec_destroy(&store->items);
    lnv_vec_destroy(&store->subs);
    lnv_vec_destroy(&store->notify_scratch);
    lnv_free(alloc, store, sizeof(LnvStore), LNV_ALIGNOF(LnvStore));
    lnv_context_object_destroyed(ctx);
}

LnvModel *lnv_store_model(LnvStore *store)
{
    return store != NULL ? &store->model : NULL;
}

static void lnv_store_collect_path_subs_(LnvStore *st, const char *prefix, size_t prefix_len)
{
    uint64_t h;
    uint32_t idx;
    if (st->sub_path_cap == 0u) return;
    h = lnv_store_hash_path_(prefix, prefix_len);
    idx = st->sub_path_buckets[(uint32_t)(h & (st->sub_path_cap - 1u))];
    while (idx != LNV_STORE_SUB_NONE) {
        const LnvStoreSub_ *s = LNV_VEC_AT(&st->subs, LnvStoreSub_, idx);
        if (s->alive && s->path_hash == h && s->path_len == prefix_len && memcmp(s->path, prefix, prefix_len) == 0) {
            uint64_t tok = s->token;
            /* Cannot fail: lnv_store_set reserved one entry per live subscription. */
            (void)lnv_vec_push(&st->notify_scratch, &tok);
        }
        idx = s->next_path;
    }
}

LnvResult lnv_store_set(LnvStore *store, const char *path, const LnvValue *value)
{
    size_t plen = 0u, i, mark, idx;
    uint64_t hash;
    LnvStoreVal_ copy;
    LnvResult r;

    LNV_VERIFY_ARG(store != NULL && path != NULL && value != NULL);
    r = lnv_context_check_thread(store->ctx);
    if (r != LNV_OK) return r;
    r = lnv_uibind_validate_path_(path, &plen);
    if (r != LNV_OK) return r;
    /* Room for every notification before anything changes: a subscription matches at most one prefix, so the
       collection below cannot fail and drop notifications for a value that was already stored. */
    if (store->sub_alive_count > 0u) {
        r = lnv_vec_reserve(&store->notify_scratch, store->notify_scratch.count + (size_t)store->sub_alive_count);
        if (r != LNV_OK) return r;
    }

    memset(&copy, 0, sizeof(copy));
    r = lnv_store_val_copy_(store->alloc, value, &copy);
    if (r != LNV_OK) return r;

    hash = lnv_store_hash_path_(path, plen);
    idx = lnv_store_find_item_(store, path, plen, hash);
    if (idx != SIZE_MAX) {
        LnvStoreItem_ *it = LNV_VEC_AT(&store->items, LnvStoreItem_, idx);
        lnv_store_val_free_(store->alloc, &it->val);
        it->val = copy;
    } else {
        LnvStoreItem_ ni;
        uint32_t mask, slot;
        if (store->item_bucket_cap == 0u || (store->items.count + 1u) * 10u >= (size_t)store->item_bucket_cap * 7u) {
            uint32_t new_cap = store->item_bucket_cap == 0u ? 16u : store->item_bucket_cap * 2u;
            r = lnv_store_rehash_items_(store, new_cap);
            if (r != LNV_OK) {
                lnv_store_val_free_(store->alloc, &copy);
                return r;
            }
        }
        ni.path = lnv_uival_strdup_(store->alloc, path, plen);
        if (ni.path == NULL) {
            lnv_store_val_free_(store->alloc, &copy);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        ni.path_len = plen;
        ni.hash = hash;
        ni.val = copy;
        r = lnv_vec_push(&store->items, &ni);
        if (r != LNV_OK) {
            lnv_uival_strfree_(store->alloc, ni.path);
            lnv_store_val_free_(store->alloc, &ni.val);
            return r;
        }
        mask = store->item_bucket_cap - 1u;
        slot = (uint32_t)(hash & mask);
        while (store->item_buckets[slot] != 0u) slot = (slot + 1u) & mask;
        store->item_buckets[slot] = (uint32_t)store->items.count;
    }

    /* Notify exact AND all segment-prefix subscribers in O(segments + matches) via path hash table!
     * Both '.' and '[' act as segment boundaries (RFC-0011 §9, RFC-0015 §2.6). */
    mark = store->notify_scratch.count;
    if (store->sub_alive_count > 0u) {
        for (i = 0u; i < plen; ++i) {
            if (path[i] == '.' || path[i] == '[') lnv_store_collect_path_subs_(store, path, i);
        }
        lnv_store_collect_path_subs_(store, path, plen);
    }
    for (i = mark; i < store->notify_scratch.count; ++i) {
        uint64_t tok = *LNV_VEC_AT(&store->notify_scratch, uint64_t, i);
        LnvModelChangedFn fn = NULL;
        void *user = NULL;
        if (store->sub_tok_cap > 0u) {
            uint32_t sidx = store->sub_tok_buckets[(uint32_t)(lnv_store_hash_u64_(tok) & (store->sub_tok_cap - 1u))];
            while (sidx != LNV_STORE_SUB_NONE) {
                const LnvStoreSub_ *s = LNV_VEC_AT(&store->subs, LnvStoreSub_, sidx);
                if (s->alive && s->token == tok) {
                    fn = s->fn;
                    user = s->user;
                    break;
                }
                sidx = s->next_tok;
            }
        }
        if (fn != NULL) fn(user, path);
    }
    store->notify_scratch.count = mark;
    return LNV_OK;
}

LnvResult lnv_store_get(const LnvStore *store, const char *path, LnvValue *out_value)
{
    size_t plen = 0u, idx;
    LnvResult r;
    LNV_VERIFY_ARG(store != NULL && path != NULL && out_value != NULL);
    memset(out_value, 0, sizeof(*out_value));
    r = lnv_context_check_thread(store->ctx);
    if (r != LNV_OK) return r;
    r = lnv_uibind_validate_path_(path, &plen);
    if (r != LNV_OK) return r;
    idx = lnv_store_find_item_(store, path, plen, lnv_store_hash_path_(path, plen));
    if (idx != SIZE_MAX) {
        lnv_store_val_materialize_(&LNV_VEC_AT(&store->items, LnvStoreItem_, idx)->val, out_value);
        return LNV_OK;
    }
    return LNV_ERR_NOT_FOUND;
}

/* ==== UI Node Property Bindings (RFC-0011 §9) ================================================ */

typedef struct LnvUiBindEntry_ {
    LnvUi *ui;
    LnvSubscription self_handle;
    LnvSubscription next_node_bind; /* intrusive per-node singly-linked list */
    LnvNode node;
    LnvPropId prop_id;
    LnvModel *model;
    char *path;
    LnvBindingMode mode;
    LnvBindingConvertFn convert;
    void *user;
    uint64_t model_token;
    uint32_t retry_flush_gen;
    bool subscribed;
    bool dirty;
    bool retry_write;
    bool suppress_echo;
    bool echo_seen;
    bool cycle_reported;
} LnvUiBindEntry_;

static uint64_t lnv_uibind_encode_(const LnvUi *ui, uint64_t raw)
{
    return raw == 0u ? 0u : (raw ^ ((uint64_t)ui->handle_salt << 8));
}

static uint64_t lnv_uibind_decode_(const LnvUi *ui, uint64_t pub)
{
    if (pub == 0u || lnv_handle_type_tag(pub) != LNV_HANDLE_TAG_UI_BINDING_) return 0u;
    return pub ^ ((uint64_t)ui->handle_salt << 8);
}

static LnvUiBindEntry_ *lnv_uibind_get_(const LnvUi *ui, LnvSubscription h)
{
    uint64_t raw = lnv_uibind_decode_(ui, h.id);
    LnvUiBindEntry_ **slot;
    if (raw == 0u) return NULL;
    slot = (LnvUiBindEntry_ **)lnv_handle_table_get(&ui->bindings, raw);
    return slot != NULL ? *slot : NULL;
}

static void lnv_uibind_set_retry_(LnvUi *ui, LnvUiBindEntry_ *be, bool on)
{
    if (be->retry_write == on) return;
    be->retry_write = on;
    if (on) ui->bind_retry_count++;
    else if (ui->bind_retry_count > 0u) ui->bind_retry_count--;
}

static void lnv_uibind_mark_dirty_(LnvUi *ui, LnvUiBindEntry_ *be)
{
    if (!be->dirty) {
        /* If it cannot be queued, the next flush looks through all bindings for the dirty ones. */
        be->dirty = true;
        if (lnv_vec_push(&ui->dirty_bindings, &be->self_handle) != LNV_OK) ui->bind_overflow = true;
    }
}

static void lnv_uibind_model_changed_cb_(void *user, const char *path)
{
    LnvUiBindEntry_ *be = (LnvUiBindEntry_ *)user;
    LNV_UNUSED(path);
    if (be == NULL || be->ui == NULL) return;
    if (be->suppress_echo) {
        be->echo_seen = true;
        return;
    }
    /* RFC-0011 §9 Rule 3 (KI-2165): external model change supersedes any pending OOM write-back. */
    lnv_uibind_set_retry_(be->ui, be, false);
    lnv_uibind_mark_dirty_(be->ui, be);
}

/* Asks the model and then the converter. True: `*out_val` is there to be set; else `*out_r` says what the caller is to return. Both
 * are code of the application: they may cancel the binding (freeing it and its path) or destroy the node, so the caller looks both up
 * again (ui_internal.h, re-entrancy rules). `bh` has no id while the binding is being made: then `ui->bind_init_cancelled` tells. */
static LNV_UI_NOINLINE_ bool lnv_uibind_fetch_(LnvUi *ui, LnvSubscription bh, LnvModel *model, const char *bound_path,
                                               LnvBindingConvertFn convert, void *conv_user, LnvValue *out_val, LnvResult *out_r)
{
    char path[LNV_UI_MAX_BINDING_PATH + 1u]; /* the model may still need it when the binding is gone */
    LnvValue raw_val;
    LnvResult r;
    memcpy(path, bound_path, strlen(bound_path) + 1u);
    *out_r = LNV_OK;
    memset(out_val, 0, sizeof(*out_val));
    ui->callback_depth++;
    r = model->vtbl->get(model, path, out_val);
    ui->callback_depth--;
    if (bh.id != 0u ? lnv_uibind_get_(ui, bh) == NULL : ui->bind_init_cancelled) return false;
    if (r != LNV_OK) {
        if (r != LNV_ERR_NOT_FOUND) *out_r = r;
        return false;
    }
    if (convert == NULL) return true;

    raw_val = *out_val;
    memset(out_val, 0, sizeof(*out_val));
    ui->callback_depth++;
    r = convert(conv_user, &raw_val, out_val, false);
    ui->callback_depth--;
    if (bh.id != 0u ? lnv_uibind_get_(ui, bh) == NULL : ui->bind_init_cancelled) return false;
    if (r == LNV_OK) return true;
    /* RFC-0011 §9: converter failure logs warning, skips this update, keeps binding alive. */
    LNV_LOG_WARNF(ui->ctx, "ui", "binding convert(to_prop) failed for path '%s' (err=%d); skipping update", path, (int)r);
    return false;
}

static LNV_UI_NOINLINE_ LnvResult lnv_uibind_pull_and_apply_(LnvUi *ui, const LnvUiBindEntry_ *be)
{
    const LnvNode node = be->node, saved_node = ui->binding_apply_node;
    const LnvPropId prop_id = be->prop_id, saved_prop = ui->binding_apply_prop;
    LnvModel *model = be->model;
    const char *path = be->path;
    LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, prop_id);
    LnvValue val;
    LnvResult r;

    if (n == NULL || pe == NULL || model == NULL || model->vtbl == NULL || model->vtbl->get == NULL) return LNV_OK;
    if (!lnv_uibind_fetch_(ui, be->self_handle, model, path, be->convert, be->user, &val, &r)) return r;
    n = lnv_ui_get_node_(ui, node);
    pe = lnv_uireg_prop_by_id_(ui, prop_id); /* the registry may have grown */
    if (n == NULL || pe == NULL) return LNV_OK;
    if (val.type != pe->type) {
        LNV_LOG_WARNF(ui->ctx, "ui", "binding value type mismatch for path '%s'; skipping update", path);
        return LNV_OK;
    }
    ui->binding_apply_node = node;
    ui->binding_apply_prop = prop_id;
    r = lnv_uiprop_set_own_(ui, n, pe, LNV_SOURCE_BINDING, &val, true);
    ui->binding_apply_node = saved_node;
    ui->binding_apply_prop = saved_prop;
    return r;
}

static void lnv_uibind_release_raw_(LnvUi *ui, uint64_t raw)
{
    LnvUiBindEntry_ **slot = (LnvUiBindEntry_ **)lnv_handle_table_get(&ui->bindings, raw);
    LnvUiBindEntry_ *be;
    LnvNode owner_node;
    LnvSubscription self_h;
    LnvSubscription next_h;
    if (slot == NULL || *slot == NULL) return;
    be = *slot;
    owner_node = be->node;
    self_h = be->self_handle;
    next_h = be->next_node_bind;

    /* Unlink from owner node's intrusive binding list in O(node bindings). */
    {
        uint64_t nraw = lnv_ui_decode_handle_(ui, owner_node.id);
        LnvUiNode_ *n = nraw != 0u ? (LnvUiNode_ *)lnv_handle_table_get(&ui->nodes, nraw) : NULL;
        if (n != NULL) {
            if (n->first_bind.id == self_h.id) {
                n->first_bind = next_h;
            } else {
                LnvSubscription cur = n->first_bind;
                while (cur.id != 0u) {
                    LnvUiBindEntry_ *ce = lnv_uibind_get_(ui, cur);
                    if (ce == NULL) break;
                    if (ce->next_node_bind.id == self_h.id) {
                        ce->next_node_bind = next_h;
                        break;
                    }
                    cur = ce->next_node_bind;
                }
            }
            if (n->first_bind.id == 0u) {
                n->flags &= (uint16_t)(0xFFFFu ^ LNV_UI_NODE_FLAG_HAS_BINDING);
            }
        }
    }

    /* Invalidate the handle before calling the model's unsubscribe (user code), so a re-entrant cancel of the
       same binding is a no-op instead of a double free. */
    lnv_uibind_set_retry_(ui, be, false);
    *slot = NULL;
    (void)lnv_handle_table_release(&ui->bindings, raw);
    if (be->subscribed && be->model != NULL && be->model->vtbl != NULL && be->model->vtbl->unsubscribe != NULL) {
        ui->callback_depth++;
        be->model->vtbl->unsubscribe(be->model, be->model_token);
        ui->callback_depth--;
        be->subscribed = false;
    }
    lnv_uival_strfree_(ui->alloc, be->path);
    lnv_free(ui->alloc, be, sizeof(LnvUiBindEntry_), LNV_ALIGNOF(LnvUiBindEntry_));
}

LnvResult lnv_uibind_init_(LnvUi *ui)
{
    LnvResult r = lnv_handle_table_init(&ui->bindings, ui->alloc, sizeof(LnvUiBindEntry_ *),
                                        LNV_ALIGNOF(LnvUiBindEntry_ *), LNV_HANDLE_TAG_UI_BINDING_, 65536u);
    if (r != LNV_OK) return r;
    lnv_vec_init(&ui->dirty_bindings, ui->alloc, sizeof(LnvSubscription), LNV_ALIGNOF(LnvSubscription));
    return LNV_OK;
}

void lnv_uibind_destroy_(LnvUi *ui)
{
    uint32_t cursor = 0u;
    uint64_t raw = 0u;
    void *payload = NULL;
    while (lnv_handle_table_next(&ui->bindings, &cursor, &raw, &payload)) {
        LnvUiBindEntry_ *be = *(LnvUiBindEntry_ **)payload;
        if (be != NULL) {
            if (be->subscribed && be->model != NULL && be->model->vtbl != NULL && be->model->vtbl->unsubscribe != NULL) {
                be->model->vtbl->unsubscribe(be->model, be->model_token);
            }
            lnv_uival_strfree_(ui->alloc, be->path);
            lnv_free(ui->alloc, be, sizeof(LnvUiBindEntry_), LNV_ALIGNOF(LnvUiBindEntry_));
            *(LnvUiBindEntry_ **)payload = NULL;
        }
    }
    lnv_handle_table_destroy(&ui->bindings);
    lnv_vec_destroy(&ui->dirty_bindings);
}

static LNV_UI_NOINLINE_ LnvResult lnv_uibind_push_entry_(LnvUi *ui, LnvSubscription bh, const LnvValue *val);

static LNV_UI_NOINLINE_ LnvResult lnv_uibind_flush_dirty_(LnvUi *ui)
{
    LnvResult r = LNV_OK;
    size_t i = 0u, kept = 0u; /* the first `kept` ones in the queue are those whose value did not arrive */
    if (ui->bind_overflow) {
        /* A change could not be queued (OOM): look for the dirty ones. */
        uint32_t cursor = 0u;
        uint64_t raw = 0u;
        void *payload = NULL;
        ui->bind_overflow = false;
        while (lnv_handle_table_next(&ui->bindings, &cursor, &raw, &payload)) {
            LnvUiBindEntry_ *be = *(LnvUiBindEntry_ **)payload;
            if (be != NULL && be->subscribed && be->dirty) {
                const LnvSubscription sh = be->self_handle;
                be->dirty = false;
                if (lnv_uibind_pull_and_apply_(ui, be) != LNV_ERR_OUT_OF_MEMORY) continue;
                be = lnv_uibind_get_(ui, sh);
                if (be == NULL || be->dirty) continue;
                be->dirty = true; /* once more below */
                if (lnv_vec_push(&ui->dirty_bindings, &sh) != LNV_OK) {
                    ui->bind_overflow = true;
                    r = LNV_ERR_OUT_OF_MEMORY;
                }
            }
        }
    }
    /* Apply all dirty bindings in rounds (capped at 8 to prevent non-converging cycles from hanging update). */
    {
        uint32_t round;
        for (round = 0u; round < 8u && i < ui->dirty_bindings.count; ++round) {
            size_t round_end = ui->dirty_bindings.count;
            while (i < round_end) {
                LnvSubscription sh = *LNV_VEC_AT(&ui->dirty_bindings, LnvSubscription, i);
                LnvUiBindEntry_ *be = lnv_uibind_get_(ui, sh);
                i++;
                if (be != NULL && be->dirty) {
                    be->dirty = false;
                    if (lnv_uibind_pull_and_apply_(ui, be) != LNV_ERR_OUT_OF_MEMORY) continue;
                    /* The next update asks for this one again, and for no other: a field with a one-way binding can have a
                     * text by now that the user has typed. */
                    r = LNV_ERR_OUT_OF_MEMORY;
                    be = lnv_uibind_get_(ui, sh);
                    if (be != NULL && !be->dirty) {
                        be->dirty = true;
                        *LNV_VEC_AT(&ui->dirty_bindings, LnvSubscription, kept) = sh; /* kept < i: that place is free */
                        kept++;
                    }
                }
            }
        }
        if (i < ui->dirty_bindings.count) {
            size_t rem = ui->dirty_bindings.count - i;
            LnvSubscription first_sh = *LNV_VEC_AT(&ui->dirty_bindings, LnvSubscription, i);
            LnvUiBindEntry_ *first_be = lnv_uibind_get_(ui, first_sh);
            if (first_be != NULL && !first_be->cycle_reported) {
                first_be->cycle_reported = true; /* once: a cycle that never settles comes here in every frame */
                LNV_LOG_WARNF(ui->ctx, "ui",
                              "binding flush hit 8-round limit (path='%s', %u remaining); deferring to next frame",
                              first_be->path != NULL ? first_be->path : "?", (unsigned)rem);
            }
            memmove(LNV_VEC_AT(&ui->dirty_bindings, LnvSubscription, kept),
                    LNV_VEC_AT(&ui->dirty_bindings, LnvSubscription, i),
                    rem * sizeof(LnvSubscription));
            ui->dirty_bindings.count = kept + rem;
        } else {
            ui->dirty_bindings.count = kept;
        }
    }
    return r;
}

LnvResult lnv_uibind_flush_(LnvUi *ui)
{
    LnvResult r = lnv_uibind_flush_dirty_(ui);
    if (ui->bind_retry_count > 0u) {
        /* RFC-0011 §9 Rule 3 (KI-2165): retry OOM write-backs once per update with current widget value. */
        uint32_t gen = ++ui->bind_retry_gen;
        uint32_t cursor = 0u;
        uint64_t raw = 0u;
        void *payload = NULL;
        while (lnv_handle_table_next(&ui->bindings, &cursor, &raw, &payload)) {
            LnvUiBindEntry_ *be = *(LnvUiBindEntry_ **)payload;
            if (be != NULL && be->mode == LNV_BINDING_TWO_WAY && be->retry_write && !be->dirty &&
                be->retry_flush_gen != gen) {
                LnvSubscription sh = be->self_handle;
                LnvNode bnode = be->node;
                LnvPropId bprop = be->prop_id;
                LnvValue cur_val;
                LnvUiStoredVal_ held; /* the converter may change the property, and it still has the value then */
                LnvResult gr;
                memset(&held, 0, sizeof(held));
                be->retry_flush_gen = gen;
                lnv_uibind_set_retry_(ui, be, false);
                memset(&cur_val, 0, sizeof(cur_val));
                gr = lnv_node_get(ui, bnode, bprop, &cur_val);
                if (gr == LNV_OK) {
                    const LnvResult cr = lnv_uival_copy_in_(ui, &cur_val, &held);
                    if (cr == LNV_OK) lnv_uival_materialize_(ui, &held, &cur_val);
                    else if (cr == LNV_ERR_OUT_OF_MEMORY) gr = cr;
                }
                if (gr == LNV_ERR_OUT_OF_MEMORY) {
                    be = lnv_uibind_get_(ui, sh);
                    if (be != NULL && !be->dirty) lnv_uibind_set_retry_(ui, be, true);
                    r = LNV_ERR_OUT_OF_MEMORY;
                } else if (gr == LNV_OK) {
                    if (lnv_uibind_push_entry_(ui, sh, &cur_val) == LNV_ERR_OUT_OF_MEMORY) {
                        r = LNV_ERR_OUT_OF_MEMORY;
                    }
                    lnv_uival_free_(ui, &held);
                }
            }
        }
        if (ui->dirty_bindings.count > 0u || ui->bind_overflow) {
            LnvResult r2 = lnv_uibind_flush_dirty_(ui);
            if (r == LNV_OK) r = r2;
        }
    }
    lnv_ui_flush_deferred_destroys_(ui);
    return r;
}

bool lnv_uibind_needs_frame_(const LnvUi *ui)
{
    return ui->dirty_bindings.count > 0u || ui->bind_overflow || ui->bind_retry_count > 0u;
}

bool lnv_uibind_unsubscribe_(LnvUi *ui, LnvSubscription sub)
{
    uint64_t raw = lnv_uibind_decode_(ui, sub.id);
    if (raw == 0u) return false;
    lnv_uibind_release_raw_(ui, raw);
    return true;
}

void lnv_uibind_on_prop_cleared_(LnvUi *ui, LnvNode node, LnvPropId prop_id)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    LnvSubscription cur;
    if (n == NULL) return;
    cur = n->first_bind;
    while (cur.id != 0u) {
        LnvUiBindEntry_ *be = lnv_uibind_get_(ui, cur);
        LnvSubscription next;
        if (be == NULL) break;
        next = be->next_node_bind;
        if (be->prop_id == prop_id) {
            lnv_uibind_release_raw_(ui, lnv_uibind_decode_(ui, cur.id));
            return;
        }
        cur = next;
    }
}

static LNV_UI_NOINLINE_ const LnvUiBindEntry_ *lnv_uibind_find_prop_(const LnvUi *ui, const LnvUiNode_ *n,
                                                                     LnvPropId prop_id)
{
    LnvSubscription cur;
    if (ui == NULL || n == NULL || (n->flags & LNV_UI_NODE_FLAG_HAS_BINDING) == 0u) return NULL;
    cur = n->first_bind;
    while (cur.id != 0u) {
        const LnvUiBindEntry_ *be = lnv_uibind_get_(ui, cur);
        if (be == NULL) break;
        if (be->prop_id == prop_id) return be;
        cur = be->next_node_bind;
    }
    return NULL;
}

bool lnv_uibind_has_two_way_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId prop_id)
{
    const LnvUiBindEntry_ *be = lnv_uibind_find_prop_(ui, n, prop_id);
    return be != NULL && be->mode == LNV_BINDING_TWO_WAY;
}

bool lnv_uibind_is_dirty_(const LnvUi *ui, LnvNode node, LnvPropId prop_id)
{
    const LnvUiBindEntry_ *be = lnv_uibind_find_prop_(ui, lnv_ui_get_node_(ui, node), prop_id);
    return be != NULL && be->dirty;
}

static LNV_UI_NOINLINE_ LnvResult lnv_uibind_push_entry_(LnvUi *ui, LnvSubscription bh, const LnvValue *val)
{
    LnvUiBindEntry_ *be = lnv_uibind_get_(ui, bh);
    char path[LNV_UI_MAX_BINDING_PATH + 1u]; /* the model may still need it when `be` is gone */
    LnvValue conv_val, written_v;
    const LnvValue *out_v = val;
    LnvUiStoredVal_ saved_sv;
    LnvResult sr;
    bool has_saved = false;
    bool echo;

    if (be == NULL || be->model == NULL || be->model->vtbl == NULL || be->model->vtbl->set == NULL) {
        return LNV_OK;
    }
    /* The converter and model->set are user code and may cancel this binding (freeing `be`): look it
       up again by handle after each call (ui_internal.h, re-entrancy rules). */
    if (be->convert != NULL) {
        LnvResult cr;
        memset(&conv_val, 0, sizeof(conv_val));
        ui->callback_depth++;
        cr = be->convert(be->user, val, &conv_val, true);
        ui->callback_depth--;
        be = lnv_uibind_get_(ui, bh);
        if (be == NULL) return LNV_OK;
        if (cr != LNV_OK) {
            if (cr == LNV_ERR_OUT_OF_MEMORY) {
                if (!be->dirty) lnv_uibind_set_retry_(ui, be, true);
                return LNV_ERR_OUT_OF_MEMORY;
            }
            LNV_LOG_WARNF(ui->ctx, "ui", "binding convert(to_model) failed for path '%s' (err=%d)",
                          be->path, (int)cr);
            return LNV_OK;
        }
        out_v = &conv_val;
    }

    memset(&saved_sv, 0, sizeof(saved_sv));
    sr = lnv_uival_copy_in_(ui, out_v, &saved_sv);
    if (sr == LNV_OK) {
        has_saved = true;
        lnv_uival_materialize_(ui, &saved_sv, &written_v);
        out_v = &written_v;
    } else if (sr == LNV_ERR_OUT_OF_MEMORY) {
        /* RFC-0011 §9 Rule 3 (KI-2165): OOM while preparing the value to write retries on next update. */
        if (!be->dirty) lnv_uibind_set_retry_(ui, be, true);
        return LNV_ERR_OUT_OF_MEMORY;
    } /* else the converter has made something that no property can hold: the model gets it as it is */

    lnv_uibind_set_retry_(ui, be, false);
    be->dirty = false;
    be->suppress_echo = true;
    be->echo_seen = false;
    memcpy(path, be->path, strlen(be->path) + 1u);
    ui->callback_depth++;
    sr = be->model->vtbl->set(be->model, path, out_v);
    ui->callback_depth--;
    be = lnv_uibind_get_(ui, bh);
    if (be == NULL) {
        if (has_saved) lnv_uival_free_(ui, &saved_sv);
        return LNV_OK;
    }
    echo = be->echo_seen;
    be->suppress_echo = false;
    be->echo_seen = false;

    if (sr == LNV_ERR_OUT_OF_MEMORY) {
        /* RFC-0011 §9 Rule 3 (KI-2165): OOM is not a rejection; retry with current value on next update. */
        if (!be->dirty) lnv_uibind_set_retry_(ui, be, true);
    } else if (sr != LNV_OK) {
        /* RFC-0011 §9 Rule 2 (KI-2138): model rejected set -> restore model's value on next update. */
        lnv_uibind_mark_dirty_(ui, be);
    } else if (echo && be->model != NULL && be->model->vtbl != NULL && be->model->vtbl->get != NULL) {
        /* Model notified during set: verify get() matches what was written, else restore on next update. */
        LnvValue got_val;
        LnvResult gr;
        memset(&got_val, 0, sizeof(got_val));
        ui->callback_depth++;
        gr = be->model->vtbl->get(be->model, path, &got_val);
        ui->callback_depth--;
        be = lnv_uibind_get_(ui, bh);
        if (be != NULL && gr == LNV_OK && has_saved) {
            lnv_uival_materialize_(ui, &saved_sv, &written_v);
            if (!lnv_uival_pub_equals_(&got_val, &written_v)) {
                lnv_uibind_mark_dirty_(ui, be);
            }
        }
    }
    if (has_saved) lnv_uival_free_(ui, &saved_sv);
    return sr;
}

static LNV_UI_NOINLINE_ LnvUiBindEntry_ *lnv_uibind_find_two_way_(const LnvUi *ui, LnvNode node, LnvPropId prop_id)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    LnvSubscription cur = {0u};
    if (n != NULL) cur = n->first_bind;
    while (cur.id != 0u) {
        LnvUiBindEntry_ *be = lnv_uibind_get_(ui, cur);
        if (be == NULL) break;
        if (be->prop_id == prop_id && be->mode == LNV_BINDING_TWO_WAY) return be;
        cur = be->next_node_bind;
    }
    return NULL;
}

void lnv_uibind_on_prop_set_(LnvUi *ui, LnvNode node, LnvPropId prop_id, const LnvValue *val)
{
    const LnvUiBindEntry_ *be = lnv_uibind_find_two_way_(ui, node, prop_id);
    /* RFC-0011 §9 Rule 4 (KI-2002): while update is delivering model values to widgets,
     * do not write back to a binding that already has a newer model value waiting. */
    if (be == NULL || (ui->bind_flushing && be->dirty)) return;
    (void)lnv_uibind_push_entry_(ui, be->self_handle, val);
}

void lnv_uibind_mark_write_retry_(LnvUi *ui, LnvNode node, LnvPropId prop_id)
{
    LnvUiBindEntry_ *be = lnv_uibind_find_two_way_(ui, node, prop_id);
    if (be != NULL && !be->dirty) lnv_uibind_set_retry_(ui, be, true);
}

void lnv_uibind_on_node_destroy_(LnvUi *ui, LnvUiNode_ *n)
{
    if ((n->flags & LNV_UI_NODE_FLAG_HAS_BINDING) == 0u && n->first_bind.id == 0u) return;
    while (n->first_bind.id != 0u) {
        uint64_t raw = lnv_uibind_decode_(ui, n->first_bind.id);
        if (raw == 0u) {
            n->first_bind.id = 0u;
            break;
        }
        lnv_uibind_release_raw_(ui, raw);
    }
    n->flags &= (uint16_t)(0xFFFFu ^ LNV_UI_NODE_FLAG_HAS_BINDING);
}

static LNV_UI_NOINLINE_ LnvSubscription lnv_uibind_of_prop_(const LnvUi *ui, LnvNode node, LnvPropId prop_id)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    LnvSubscription cur = {0u};
    const LnvUiBindEntry_ *be;
    if (n != NULL) cur = n->first_bind;
    while ((be = lnv_uibind_get_(ui, cur)) != NULL && be->prop_id != prop_id) cur = be->next_node_bind;
    return cur;
}

/* A binding is made in the place of `was`. What it calls until then can bind the property again: that one stays, being the later one. */
static LNV_UI_NOINLINE_ bool lnv_uibind_bound_again_(const LnvUi *ui, LnvNode node, LnvPropId prop_id, LnvSubscription was)
{
    const LnvSubscription now = lnv_uibind_of_prop_(ui, node, prop_id);
    return now.id != 0u && now.id != was.id;
}

/* The first value of a binding that is being made: checked, and a copy of it, so that nothing has changed yet if it is refused. */
static LNV_UI_NOINLINE_ LnvResult lnv_uibind_fetch_initial_(LnvUi *ui, LnvNode node, LnvPropId prop_id, LnvModel *model,
                                                            const char *path, LnvBindingConvertFn convert, void *conv_user,
                                                            LnvUiStoredVal_ *out_val, bool *out_has_val, bool *out_cancelled)
{
    const LnvSubscription none = {0u};
    const LnvNode saved_init_node = ui->bind_init_node;
    const LnvPropId saved_init_prop = ui->bind_init_prop;
    const bool saved_init_cancelled = ui->bind_init_cancelled;
    LnvValue val;
    LnvResult r;

    memset(out_val, 0, sizeof(*out_val));
    *out_has_val = false;
    ui->bind_init_node = node;
    ui->bind_init_prop = prop_id;
    ui->bind_init_cancelled = false;
    if (lnv_uibind_fetch_(ui, none, model, path, convert, conv_user, &val, &r)) {
        const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
        const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, prop_id);
        if (n != NULL && pe != NULL) {
            r = val.type == pe->type ? lnv_uival_validate_(ui, pe, &val) : LNV_ERR_INVALID_ARGUMENT;
            if (r == LNV_OK) {
                r = lnv_uival_copy_in_(ui, &val, out_val);
                *out_has_val = r == LNV_OK;
            } else if (val.type == pe->type) {
                r = lnv_uival_refuse_(ui, r, "the value", pe, &val);
            }
        }
    }
    *out_cancelled = ui->bind_init_cancelled;
    ui->bind_init_node = saved_init_node;
    ui->bind_init_prop = saved_init_prop;
    ui->bind_init_cancelled = saved_init_cancelled;
    return r;
}

/* The binding that the property has had until now is still there, for the case that this fails. It hears nothing of the value. */
static LNV_UI_NOINLINE_ LnvResult lnv_uibind_apply_stored_(LnvUi *ui, LnvNode node, LnvPropId prop_id, LnvUiStoredVal_ *sv, bool *out_cancelled)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, prop_id);
    LnvNode saved_node = ui->binding_apply_node, saved_init_node = ui->bind_init_node;
    LnvPropId saved_prop = ui->binding_apply_prop, saved_init_prop = ui->bind_init_prop;
    const bool saved_cancelled = ui->bind_init_cancelled;
    LnvValue mat;
    LnvResult r;
    if (n == NULL || pe == NULL) {
        lnv_uival_free_(ui, sv);
        return LNV_OK;
    }
    lnv_uival_materialize_(ui, sv, &mat);
    ui->binding_apply_node = ui->bind_init_node = node;
    ui->binding_apply_prop = ui->bind_init_prop = prop_id;
    ui->bind_init_cancelled = false;
    r = lnv_uiprop_set_own_(ui, n, pe, LNV_SOURCE_BINDING, &mat, true);
    *out_cancelled = ui->bind_init_cancelled;
    ui->binding_apply_node = saved_node;
    ui->binding_apply_prop = saved_prop;
    ui->bind_init_node = saved_init_node;
    ui->bind_init_prop = saved_init_prop;
    ui->bind_init_cancelled = saved_cancelled;
    lnv_uival_free_(ui, sv);
    return r;
}

LnvResult lnv_node_bind(LnvUi *ui, LnvNode node, LnvPropId prop, const LnvBindingDesc *desc, LnvSubscription *out_sub)
{
    LnvUiNode_ *n;
    const LnvUiPropEntry_ *pe;
    size_t plen = 0u;
    LnvResult r;
    LnvUiBindEntry_ *be = NULL;
    uint64_t raw = 0u;
    LnvUiBindEntry_ **slot = NULL;
    LnvUiStoredVal_ init_val;
    LnvSubscription was;
    bool has_val = false;
    bool cancelled = false;

    LNV_VERIFY_ARG(ui != NULL && desc != NULL);
    if (out_sub != NULL) out_sub->id = 0u;
    r = lnv_ui_check_mutable_(ui, "lnv_node_bind");
    if (r != LNV_OK) return r;
    if (desc->size < sizeof(LnvBindingDesc) || desc->model == NULL || desc->model->vtbl == NULL ||
        desc->model->vtbl->get == NULL || desc->mode > LNV_BINDING_ONE_TIME) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_node_bind: invalid binding desc or model");
    }
    if (desc->mode == LNV_BINDING_TWO_WAY && desc->model->vtbl->set == NULL) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_node_bind: TWO_WAY binding requires model->vtbl->set");
    }
    r = lnv_uibind_validate_path_(desc->path, &plen);
    if (r != LNV_OK) return r;

    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    pe = lnv_uireg_prop_by_id_(ui, prop);
    if (pe == NULL || !lnv_uiprop_is_applicable_(ui, n, pe)) {
        return lnv_uiprop_not_here_(ui, n, prop, "lnv_node_bind");
    }

    was = lnv_uibind_of_prop_(ui, node, prop);

    /* ONE_TIME pulls and validates BEFORE tearing down any existing binding (RFC-0011 §9 Rule 5, KI-361). */
    if (desc->mode == LNV_BINDING_ONE_TIME) {
        r = lnv_uibind_fetch_initial_(ui, node, prop, desc->model, desc->path, desc->convert, desc->user,
                                      &init_val, &has_val, &cancelled);
        if (r != LNV_OK || cancelled || lnv_uibind_bound_again_(ui, node, prop, was)) {
            if (has_val) lnv_uival_free_(ui, &init_val);
            lnv_ui_flush_deferred_destroys_(ui);
            return r;
        }
        if (has_val) r = lnv_uibind_apply_stored_(ui, node, prop, &init_val, &cancelled);
        if (r == LNV_OK) lnv_uibind_release_raw_(ui, lnv_uibind_decode_(ui, was.id));
        lnv_ui_flush_deferred_destroys_(ui);
        return r;
    }

    /* Subscribe, pull, and validate BEFORE tearing down any existing binding (RFC-0011 §9 Rule 5, KI-361). */
    if (desc->model->vtbl->subscribe == NULL) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_node_bind: model->vtbl->subscribe is NULL");
    }

    be = (LnvUiBindEntry_ *)lnv_alloc(ui->alloc, sizeof(LnvUiBindEntry_), LNV_ALIGNOF(LnvUiBindEntry_));
    if (be == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(be, 0, sizeof(*be));
    be->path = lnv_uival_strdup_(ui->alloc, desc->path, plen);
    if (be->path == NULL) {
        lnv_free(ui->alloc, be, sizeof(LnvUiBindEntry_), LNV_ALIGNOF(LnvUiBindEntry_));
        return LNV_ERR_OUT_OF_MEMORY;
    }
    r = lnv_handle_table_create(&ui->bindings, &raw, (void **)&slot);
    if (r != LNV_OK) {
        lnv_uival_strfree_(ui->alloc, be->path);
        lnv_free(ui->alloc, be, sizeof(LnvUiBindEntry_), LNV_ALIGNOF(LnvUiBindEntry_));
        return r;
    }
    *slot = be;
    be->ui = ui;
    be->self_handle.id = lnv_uibind_encode_(ui, raw);
    be->node = node;
    be->prop_id = prop;
    be->model = desc->model;
    be->mode = desc->mode;
    be->convert = desc->convert;
    be->user = desc->user;

    ui->callback_depth++;
    r = desc->model->vtbl->subscribe(desc->model, be->path, lnv_uibind_model_changed_cb_, be, &be->model_token);
    ui->callback_depth--;
    n = lnv_ui_get_node_(ui, node);
    if (r != LNV_OK || n == NULL) {
        if (r == LNV_OK) be->subscribed = true; /* node destroyed by subscribe(): undo the subscription */
        lnv_uibind_release_raw_(ui, raw);
        lnv_ui_flush_deferred_destroys_(ui);
        return r != LNV_OK ? r : LNV_ERR_STALE_HANDLE;
    }
    be->subscribed = true;

    {
        LnvSubscription bh = be->self_handle;
        r = lnv_uibind_fetch_initial_(ui, node, prop, desc->model, be->path, desc->convert, desc->user,
                                      &init_val, &has_val, &cancelled);
        n = lnv_ui_get_node_(ui, node);
        be = lnv_uibind_get_(ui, bh);
        if (r != LNV_OK || cancelled || be == NULL || n == NULL || lnv_uibind_bound_again_(ui, node, prop, was)) {
            if (has_val) lnv_uival_free_(ui, &init_val);
            lnv_uibind_release_raw_(ui, raw);
            lnv_ui_flush_deferred_destroys_(ui);
            return r;
        }
        if (has_val) {
            r = lnv_uibind_apply_stored_(ui, node, prop, &init_val, &cancelled);
            n = lnv_ui_get_node_(ui, node);
            if (r != LNV_OK || cancelled || n == NULL || lnv_uibind_bound_again_(ui, node, prop, was)) {
                lnv_uibind_release_raw_(ui, raw);
                lnv_ui_flush_deferred_destroys_(ui);
                return r;
            }
        }
        be->next_node_bind = n->first_bind;
        n->first_bind = bh;
        n->flags |= (uint16_t)LNV_UI_NODE_FLAG_HAS_BINDING;
        /* `unsubscribe` of the old model comes last: what it does to the property is done to the new binding. */
        lnv_uibind_release_raw_(ui, lnv_uibind_decode_(ui, was.id));
        r = lnv_ui_get_node_(ui, node) == NULL ? LNV_ERR_STALE_HANDLE : LNV_OK;
        if (r == LNV_OK && out_sub != NULL && lnv_uibind_get_(ui, bh) != NULL) *out_sub = bh;
    }
    lnv_ui_flush_deferred_destroys_(ui);
    return r;
}

/* ==== Bridges for lnv_layout_instance_retranslate (layout_internal.h) ======================== */

LnvResult lnv_ui_mutable_(LnvUi *ui, const char *what);
LnvResult lnv_ui_binding_refresh_(LnvUi *ui, LnvSubscription binding);
bool lnv_ui_text_is_being_edited_(const LnvUi *ui, LnvNode node);
bool lnv_ui_text_was_typed_(const LnvUi *ui, LnvNode node, LnvPropId prop);

LnvResult lnv_ui_mutable_(LnvUi *ui, const char *what) { return lnv_ui_check_mutable_(ui, what); }

/* Sets the property from the model now and not in the next update, so that the caller learns what became of it. */
LnvResult lnv_ui_binding_refresh_(LnvUi *ui, LnvSubscription binding)
{
    LnvUiBindEntry_ *be = lnv_uibind_get_(ui, binding);
    LnvResult r;
    if (be == NULL) return LNV_OK;
    be->dirty = false;
    r = lnv_uibind_pull_and_apply_(ui, be);
    lnv_ui_flush_deferred_destroys_(ui);
    return r;
}

bool lnv_uibind_follow_text_(LnvUi *ui, const LnvUiNode_ *n, size_t *io_len)
{
    const size_t was = *io_len;
    const LnvUiBindEntry_ *be;
    char path[LNV_UI_MAX_BINDING_PATH + 1u]; /* as in lnv_uibind_fetch_ */
    LnvSubscription h = n->first_bind;
    LnvValue v;
    while ((be = lnv_uibind_get_(ui, h)) == NULL || be->prop_id != LNV_PROP_TEXT) {
        if (be != NULL) {
            h = be->next_node_bind;
        } else { /* what is around the field of a ComboBox shows the same */
            n = lnv_ui_get_node_(ui, n->parent);
            if (lnv_ui_kind_(ui, n) != LNV_WIDGET_COMBO_BOX) return true;
            h = n->first_bind;
        }
    }
    v.type = LNV_VALUE_NONE;
    memcpy(path, be->path, strlen(be->path) + 1u);
    ui->callback_depth++;
    *io_len = be->model->vtbl->get(be->model, path, &v) == LNV_OK && v.type == LNV_VALUE_STRING ? v.u.str.len : 0u;
    ui->callback_depth--;
    return *io_len == was || was == SIZE_MAX || lnv_ui_binding_refresh_(ui, h) == LNV_OK;
}

/* The user is in the middle of something that a new text would throw away: an input method is composing in `node` or in the
 * field of a ComboBox, or that field has a text that has not been taken over yet. */
bool lnv_ui_text_is_being_edited_(const LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *own = lnv_ui_get_node_(ui, node);
    const LnvUiClassEntry_ *cls;
    LnvNode at = ui->ime_composing_node;
    while (ui->ime_composing && at.id != 0u) {
        const LnvUiNode_ *n;
        if (at.id == node.id) return true;
        n = lnv_ui_get_node_(ui, at);
        if (n == NULL) break;
        at = n->parent;
    }
    if (own == NULL) return false;
    cls = lnv_uireg_class_by_id_(ui, own->widget_id);
    return cls != NULL && cls->hooks != NULL && cls->hooks->text_pending != NULL && cls->hooks->text_pending(ui, own);
}

/* The property is the text of an input, and what is in there now has not come from the binding of the property. */
bool lnv_ui_text_was_typed_(const LnvUi *ui, LnvNode node, LnvPropId prop)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    if (n == NULL || prop != LNV_PROP_TEXT ||
        (n->widget_id != LNV_WIDGET_TEXT_FIELD && n->widget_id != LNV_WIDGET_TEXT_AREA &&
         n->widget_id != LNV_WIDGET_COMBO_BOX)) {
        return false;
    }
    return lnv_node_value_source(ui, node, prop) == LNV_SOURCE_LOCAL || lnv_ui_text_is_being_edited_(ui, node) ||
           (n->widget_id == LNV_WIDGET_TEXT_AREA && ui->text_area_prop_text_stale != NULL &&
            ui->text_area_prop_text_stale(ui, n));
}

const char *lnv_ui_inspect_binding_path_(const LnvUi *ui, LnvNode node, LnvPropId prop_id);
const char *lnv_ui_inspect_binding_path_(const LnvUi *ui, LnvNode node, LnvPropId prop_id)
{
    const LnvUiBindEntry_ *be = lnv_uibind_find_prop_(ui, lnv_ui_get_node_(ui, node), prop_id);
    return be != NULL ? be->path : NULL;
}
