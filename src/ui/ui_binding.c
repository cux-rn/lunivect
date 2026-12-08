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
    while (*p != '\0') {
        size_t seg_len = 0u;
        char c = *p;
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_')) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        while (*p != '\0' && *p != '.') {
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
        if (*p == '.') {
            p++;
            len++;
            if (len > LNV_UI_MAX_BINDING_PATH) return LNV_ERR_LIMIT_EXCEEDED;
            if (*p == '\0') return LNV_ERR_INVALID_ARGUMENT; /* trailing dot */
        }
    }
    if (out_len != NULL) *out_len = len;
    return LNV_OK;
}

static bool lnv_store_path_matches_(const char *sub_path, size_t sub_len, const char *changed_path, size_t chg_len)
{
    if (chg_len < sub_len) return false;
    if (memcmp(changed_path, sub_path, sub_len) != 0) return false;
    return chg_len == sub_len || changed_path[sub_len] == '.';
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
        lnv_uival_strfree_(alloc, sv->u.str.ptr);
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

/* ==== LnvStore Standard Observable Store (RFC-0011 §9) ======================================= */

typedef struct LnvStoreItem_ {
    char *path;
    size_t path_len;
    LnvStoreVal_ val;
} LnvStoreItem_;

typedef struct LnvStoreSub_ {
    uint64_t token;
    char *path;
    size_t path_len;
    LnvModelChangedFn fn;
    void *user;
} LnvStoreSub_;

struct LnvStore {
    LnvModel model;              /* MUST be first member (RFC-0011 §9) */
    LnvContext *ctx;
    const LnvAllocator *alloc;
    LnvVec items;                /* LnvStoreItem_ */
    LnvVec subs;                 /* LnvStoreSub_ */
    LnvVec notify_scratch;       /* uint64_t tokens snapshot */
    uint64_t next_token;
};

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
    LnvStoreSub_ sub;
    size_t plen = 0u;
    LnvResult r;
    LNV_VERIFY_ARG(st != NULL && path != NULL && fn != NULL && out_token != NULL);
    *out_token = 0u;
    r = lnv_context_check_thread(st->ctx);
    if (r != LNV_OK) return r;
    r = lnv_uibind_validate_path_(path, &plen);
    if (r != LNV_OK) return r;

    memset(&sub, 0, sizeof(sub));
    sub.path = lnv_uival_strdup_(st->alloc, path, plen);
    if (sub.path == NULL) return LNV_ERR_OUT_OF_MEMORY;
    sub.path_len = plen;
    sub.token = ++st->next_token;
    sub.fn = fn;
    sub.user = user;
    r = lnv_vec_push(&st->subs, &sub);
    if (r != LNV_OK) {
        lnv_uival_strfree_(st->alloc, sub.path);
        return r;
    }
    *out_token = sub.token;
    return LNV_OK;
}

static void lnv_store_model_unsubscribe_(LnvModel *model, uint64_t token)
{
    LnvStore *st = (LnvStore *)model;
    size_t i;
    if (st == NULL || token == 0u) return;
    if (lnv_context_check_thread(st->ctx) != LNV_OK) return;
    for (i = 0u; i < st->subs.count; ++i) {
        LnvStoreSub_ *s = LNV_VEC_AT(&st->subs, LnvStoreSub_, i);
        if (s->token == token) {
            lnv_uival_strfree_(st->alloc, s->path);
            if (i + 1u < st->subs.count) {
                *s = *LNV_VEC_AT(&st->subs, LnvStoreSub_, st->subs.count - 1u);
            }
            st->subs.count--;
            return;
        }
    }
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
        lnv_uival_strfree_(alloc, s->path);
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

LnvResult lnv_store_set(LnvStore *store, const char *path, const LnvValue *value)
{
    size_t plen = 0u, i, mark;
    LnvStoreVal_ copy;
    LnvResult r;
    bool updated = false;

    LNV_VERIFY_ARG(store != NULL && path != NULL && value != NULL);
    r = lnv_context_check_thread(store->ctx);
    if (r != LNV_OK) return r;
    r = lnv_uibind_validate_path_(path, &plen);
    if (r != LNV_OK) return r;

    memset(&copy, 0, sizeof(copy));
    r = lnv_store_val_copy_(store->alloc, value, &copy);
    if (r != LNV_OK) return r;

    for (i = 0u; i < store->items.count; ++i) {
        LnvStoreItem_ *it = LNV_VEC_AT(&store->items, LnvStoreItem_, i);
        if (it->path_len == plen && memcmp(it->path, path, plen) == 0) {
            lnv_store_val_free_(store->alloc, &it->val);
            it->val = copy;
            updated = true;
            break;
        }
    }
    if (!updated) {
        LnvStoreItem_ ni;
        ni.path = lnv_uival_strdup_(store->alloc, path, plen);
        if (ni.path == NULL) {
            lnv_store_val_free_(store->alloc, &copy);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        ni.path_len = plen;
        ni.val = copy;
        r = lnv_vec_push(&store->items, &ni);
        if (r != LNV_OK) {
            lnv_uival_strfree_(store->alloc, ni.path);
            lnv_store_val_free_(store->alloc, &ni.val);
            return r;
        }
    }

    /* Notify exact AND prefix subscribers safely via monotonic token snapshot (RFC-0011 §9). */
    mark = store->notify_scratch.count;
    for (i = 0u; i < store->subs.count; ++i) {
        const LnvStoreSub_ *s = LNV_VEC_AT(&store->subs, LnvStoreSub_, i);
        if (lnv_store_path_matches_(s->path, s->path_len, path, plen)) {
            uint64_t tok = s->token;
            (void)lnv_vec_push(&store->notify_scratch, &tok);
        }
    }
    for (i = mark; i < store->notify_scratch.count; ++i) {
        uint64_t tok = *LNV_VEC_AT(&store->notify_scratch, uint64_t, i);
        size_t j;
        LnvModelChangedFn fn = NULL;
        void *user = NULL;
        for (j = 0u; j < store->subs.count; ++j) {
            const LnvStoreSub_ *s = LNV_VEC_AT(&store->subs, LnvStoreSub_, j);
            if (s->token == tok) {
                fn = s->fn;
                user = s->user;
                break;
            }
        }
        if (fn != NULL) fn(user, path);
    }
    store->notify_scratch.count = mark;
    return LNV_OK;
}

LnvResult lnv_store_get(LnvStore *store, const char *path, LnvValue *out_value)
{
    size_t plen = 0u, i;
    LnvResult r;
    LNV_VERIFY_ARG(store != NULL && path != NULL && out_value != NULL);
    memset(out_value, 0, sizeof(*out_value));
    r = lnv_context_check_thread(store->ctx);
    if (r != LNV_OK) return r;
    r = lnv_uibind_validate_path_(path, &plen);
    if (r != LNV_OK) return r;
    for (i = 0u; i < store->items.count; ++i) {
        const LnvStoreItem_ *it = LNV_VEC_AT(&store->items, LnvStoreItem_, i);
        if (it->path_len == plen && memcmp(it->path, path, plen) == 0) {
            lnv_store_val_materialize_(&it->val, out_value);
            return LNV_OK;
        }
    }
    return LNV_ERR_NOT_FOUND;
}

/* ==== UI Node Property Bindings (RFC-0011 §9) ================================================ */

typedef struct LnvUiBindEntry_ {
    LnvUi *ui;
    LnvSubscription self_handle;
    LnvNode node;
    LnvPropId prop_id;
    LnvModel *model;
    char *path;
    LnvBindingMode mode;
    LnvBindingConvertFn convert;
    void *user;
    uint64_t model_token;
    bool subscribed;
    bool dirty;
    bool suppress_echo;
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

static void lnv_uibind_model_changed_cb_(void *user, const char *path)
{
    LnvUiBindEntry_ *be = (LnvUiBindEntry_ *)user;
    LNV_UNUSED(path);
    if (be == NULL || be->ui == NULL) return;
    if (be->suppress_echo) {
        be->suppress_echo = false;
        return;
    }
    if (!be->dirty) {
        be->dirty = true;
        (void)lnv_vec_push(&be->ui->dirty_bindings, &be->self_handle);
    }
}

static LnvResult lnv_uibind_pull_and_apply_(LnvUi *ui, LnvUiBindEntry_ *be, const char *path_override, bool is_initial)
{
    const char *path = path_override != NULL ? path_override : be->path;
    LnvUiNode_ *n = lnv_ui_get_node_(ui, be->node);
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, be->prop_id);
    LnvValue raw_val, conv_val;
    const LnvValue *apply_val;
    LnvResult r;

    if (n == NULL || pe == NULL || be->model == NULL || be->model->vtbl == NULL || be->model->vtbl->get == NULL) {
        return LNV_OK;
    }
    memset(&raw_val, 0, sizeof(raw_val));
    r = be->model->vtbl->get(be->model, path, &raw_val);
    if (r == LNV_ERR_NOT_FOUND) return LNV_OK;
    if (r != LNV_OK) return r;

    apply_val = &raw_val;
    if (be->convert != NULL) {
        memset(&conv_val, 0, sizeof(conv_val));
        r = be->convert(be->user, &raw_val, &conv_val, false);
        if (r != LNV_OK) {
            /* RFC-0011 §9: converter failure logs warning, skips this update, keeps binding alive. */
            LNV_LOG_WARNF(ui->ctx, "ui", "binding convert(to_prop) failed for path '%s' (err=%d); skipping update",
                          path, (int)r);
            return LNV_OK;
        }
        apply_val = &conv_val;
    }

    if (apply_val->type != pe->type) {
        if (!is_initial) {
            LNV_LOG_WARNF(ui->ctx, "ui", "binding value type mismatch for path '%s'; skipping update", path);
            return LNV_OK;
        }
        return LNV_ERR_INVALID_ARGUMENT;
    }

    ui->in_binding_apply = true;
    r = lnv_uiprop_set_own_(ui, n, pe, LNV_SOURCE_BINDING, apply_val, true);
    ui->in_binding_apply = false;
    return r;
}

static void lnv_uibind_release_raw_(LnvUi *ui, uint64_t raw)
{
    LnvUiBindEntry_ **slot = (LnvUiBindEntry_ **)lnv_handle_table_get(&ui->bindings, raw);
    LnvUiBindEntry_ *be;
    LnvNode owner_node;
    if (slot == NULL || *slot == NULL) return;
    be = *slot;
    owner_node = be->node;
    if (be->subscribed && be->model != NULL && be->model->vtbl != NULL && be->model->vtbl->unsubscribe != NULL) {
        be->model->vtbl->unsubscribe(be->model, be->model_token);
        be->subscribed = false;
    }
    lnv_uival_strfree_(ui->alloc, be->path);
    lnv_free(ui->alloc, be, sizeof(LnvUiBindEntry_), LNV_ALIGNOF(LnvUiBindEntry_));
    *slot = NULL;
    (void)lnv_handle_table_release(&ui->bindings, raw);

    /* Update HAS_BINDING flag on owner node if no bindings remain on it. */
    {
        LnvUiNode_ *n = lnv_ui_get_node_(ui, owner_node);
        if (n != NULL) {
            uint32_t cur = 0u;
            uint64_t r2 = 0u;
            void *p2 = NULL;
            bool any = false;
            while (lnv_handle_table_next(&ui->bindings, &cur, &r2, &p2)) {
                LnvUiBindEntry_ *e2 = *(LnvUiBindEntry_ **)p2;
                if (e2 != NULL && e2->node.id == owner_node.id) {
                    any = true;
                    break;
                }
            }
            if (!any) n->flags &= (uint16_t)(0xFFFFu ^ LNV_UI_NODE_FLAG_HAS_BINDING);
        }
    }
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

void lnv_uibind_flush_(LnvUi *ui)
{
    size_t i = 0u;
    /* Apply all dirty bindings in batch; multiple changes to same path in one frame pull once (RFC-0011 §9). */
    while (i < ui->dirty_bindings.count) {
        LnvSubscription sh = *LNV_VEC_AT(&ui->dirty_bindings, LnvSubscription, i);
        LnvUiBindEntry_ *be = lnv_uibind_get_(ui, sh);
        i++;
        if (be != NULL && be->dirty) {
            be->dirty = false;
            (void)lnv_uibind_pull_and_apply_(ui, be, NULL, false);
        }
    }
    ui->dirty_bindings.count = 0u;
}

bool lnv_uibind_needs_frame_(const LnvUi *ui)
{
    return ui->dirty_bindings.count > 0u;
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
    uint32_t cursor = 0u;
    uint64_t raw = 0u;
    void *payload = NULL;
    while (lnv_handle_table_next(&ui->bindings, &cursor, &raw, &payload)) {
        LnvUiBindEntry_ *be = *(LnvUiBindEntry_ **)payload;
        if (be != NULL && be->node.id == node.id && be->prop_id == prop_id) {
            lnv_uibind_release_raw_(ui, raw);
            return;
        }
    }
}

void lnv_uibind_on_prop_set_(LnvUi *ui, LnvNode node, LnvPropId prop_id, const LnvValue *val)
{
    uint32_t cursor = 0u;
    uint64_t raw = 0u;
    void *payload = NULL;
    if (ui->in_binding_apply) return;
    while (lnv_handle_table_next(&ui->bindings, &cursor, &raw, &payload)) {
        LnvUiBindEntry_ *be = *(LnvUiBindEntry_ **)payload;
        if (be != NULL && be->node.id == node.id && be->prop_id == prop_id && be->mode == LNV_BINDING_TWO_WAY) {
            if (be->model != NULL && be->model->vtbl != NULL && be->model->vtbl->set != NULL) {
                LnvValue conv_val;
                const LnvValue *out_v = val;
                if (be->convert != NULL) {
                    LnvResult cr;
                    memset(&conv_val, 0, sizeof(conv_val));
                    cr = be->convert(be->user, val, &conv_val, true);
                    if (cr != LNV_OK) {
                        LNV_LOG_WARNF(ui->ctx, "ui", "binding convert(to_model) failed for path '%s' (err=%d)",
                                      be->path, (int)cr);
                        return;
                    }
                    out_v = &conv_val;
                }
                be->suppress_echo = true;
                (void)be->model->vtbl->set(be->model, be->path, out_v);
                be->suppress_echo = false;
            }
            return;
        }
    }
}

void lnv_uibind_on_node_destroy_(LnvUi *ui, LnvUiNode_ *n)
{
    uint32_t cursor = 0u;
    uint64_t raw = 0u;
    void *payload = NULL;
    if ((n->flags & LNV_UI_NODE_FLAG_HAS_BINDING) == 0u) return;
    while (lnv_handle_table_next(&ui->bindings, &cursor, &raw, &payload)) {
        LnvUiBindEntry_ *be = *(LnvUiBindEntry_ **)payload;
        if (be != NULL && be->node.id == n->self_handle.id) {
            lnv_uibind_release_raw_(ui, raw);
        }
    }
    n->flags &= (uint16_t)(0xFFFFu ^ LNV_UI_NODE_FLAG_HAS_BINDING);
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
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_node_bind: property %u not applicable to node",
                            (unsigned)prop);
    }

    /* Replace any existing binding on (node, prop). */
    if ((n->flags & LNV_UI_NODE_FLAG_HAS_BINDING) != 0u) {
        lnv_uibind_on_prop_cleared_(ui, node, prop);
    }

    /* ONE_TIME pulls once without subscribing. */
    if (desc->mode == LNV_BINDING_ONE_TIME) {
        LnvUiBindEntry_ tmp;
        memset(&tmp, 0, sizeof(tmp));
        tmp.ui = ui;
        tmp.node = node;
        tmp.prop_id = prop;
        tmp.model = desc->model;
        tmp.mode = LNV_BINDING_ONE_TIME;
        tmp.convert = desc->convert;
        tmp.user = desc->user;
        return lnv_uibind_pull_and_apply_(ui, &tmp, desc->path, true);
    }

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

    r = desc->model->vtbl->subscribe(desc->model, be->path, lnv_uibind_model_changed_cb_, be, &be->model_token);
    if (r != LNV_OK) {
        lnv_uibind_release_raw_(ui, raw);
        return r;
    }
    be->subscribed = true;
    n->flags |= (uint16_t)LNV_UI_NODE_FLAG_HAS_BINDING;

    r = lnv_uibind_pull_and_apply_(ui, be, NULL, true);
    if (r != LNV_OK) {
        lnv_uibind_release_raw_(ui, raw);
        return r;
    }
    if (out_sub != NULL) *out_sub = be->self_handle;
    return LNV_OK;
}
