/*
 * Lunivect Core - three-layer versioned atomic settings store (RFC-0028 §7).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core/settings.h"
#include "lunivect/core/json.h"
#include "lunivect/core/overflow.h"
#include "lunivect/core/time.h"
#include "os_path.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#else
#  include <fcntl.h>
#  include <sys/stat.h>
#  include <sys/types.h>
#  include <unistd.h>
#endif

#define ST_LAYER_COUNT_       3u
#define ST_FORMAT_VERSION_    1u
#define ST_JSON_MAX_DEPTH_    8u
#define ST_JSON_MAX_VALUES_   (LNV_SETTINGS_MAX_KEYS * (LNV_SETTINGS_MAX_ARRAY_ITEMS + 2u) + 16u)   /* with the keys */

typedef struct StStr_ {
    char *data;
    size_t len;
} StStr_;

/* Used only for transient stack StEntry_ passed into read-only compare/clone helpers. */
static char *st_borrowed_ptr_(const char *p)
{
    return (char *)(uintptr_t)p;
}

typedef struct StEntry_ {
    char *key;
    size_t key_len;
    LnvSettingType type;
    union {
        bool b;
        int64_t i64;
        double f64;
        StStr_ str;
        struct {
            StStr_ *items;
            uint32_t count;
        } arr;
    } v;
} StEntry_;

typedef struct StDirty_ {
    char *key;
    size_t key_len;
    bool tombstone;
} StDirty_;

enum {
    ST_SAVE_CHANGES_ = 0, /* changed keys only */
    ST_SAVE_ALL_KEYS_,    /* every key of the layer, keys only on disk stay */
    ST_SAVE_REPLACE_      /* the layer replaces the file (after clear_layer / load_json) */
};

typedef struct StLayer_ {
    StEntry_ *entries;
    uint32_t count;
    uint32_t cap;
    StDirty_ *dirty;
    uint32_t dirty_count;
    uint32_t dirty_cap;
    char *bound_path;
    size_t bound_path_len;
    uint32_t loaded_schema_version;
    bool read_only;
    uint8_t save_mode; /* ST_SAVE_*_: what the next save to the bound path writes */
    bool migrate_failed;
} StLayer_;

typedef struct StListener_ {
    LnvSettingsListenerId id;
    char *prefix;
    size_t prefix_len;
    LnvSettingsListenerFn fn;
    void *user;
} StListener_;

typedef struct StMigrateFrame_ {
    char *const *keys;
    const size_t *lens;
    uint32_t count;
    struct StMigrateFrame_ *prev;
} StMigrateFrame_;

struct LnvSettings {
    LnvContext *ctx;
    const LnvAllocator *alloc;
    uint32_t schema_version;
    LnvSettingsMigrateFn migrate;
    void *migrate_user;
    StLayer_ layers[ST_LAYER_COUNT_];
    StListener_ listeners[LNV_SETTINGS_MAX_LISTENERS];
    uint64_t next_listener_id;
    uint32_t dispatch_depth;
    bool destroy_pending;
    bool in_load_migrate;
    StMigrateFrame_ *migrate_frame;
};

/* ==== Small helpers ================================================================= */

static void st_copy_cstr_trunc_(char *dst, size_t cap, const char *src)
{
    size_t n;
    if (dst == NULL || cap == 0u) return;
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    n = strlen(src);
    if (n >= cap) n = cap - 1u;
    if (n > 0u) memcpy(dst, src, n);
    dst[n] = '\0';
}

static void st_write_report_(LnvSettingsLoadReport *dst, const LnvSettingsLoadReport *src)
{
    uint32_t dsz;
    size_t copy_n;
    if (dst == NULL || src == NULL) return;
    dsz = dst->size;
    if (dsz < (uint32_t)sizeof(uint32_t)) return;
    copy_n = (dsz < (uint32_t)sizeof(*src)) ? (size_t)dsz : sizeof(*src);
    if (copy_n > sizeof(uint32_t)) {
        memcpy((unsigned char *)dst + sizeof(uint32_t),
               (const unsigned char *)src + sizeof(uint32_t),
               copy_n - sizeof(uint32_t));
    }
    dst->size = dsz;
}

static char *st_dup_bytes_(const LnvAllocator *alloc, const char *src, size_t len)
{
    char *p;
    if (len == SIZE_MAX) return NULL;
    p = (char *)lnv_alloc(alloc, len + 1u, 1u);
    if (p == NULL) return NULL;
    if (len > 0u && src != NULL) memcpy(p, src, len);
    p[len] = '\0';
    return p;
}

static void st_free_bytes_(const LnvAllocator *alloc, char *p, size_t len)
{
    if (p != NULL) lnv_free(alloc, p, len + 1u, 1u);
}

static bool st_validate_key_(const char *key, size_t *out_len)
{
    size_t len;
    if (key == NULL) return false;
    len = 0u;
    while (len <= LNV_SETTINGS_MAX_KEY_BYTES && key[len] != '\0') {
        ++len;
    }
    if (len == 0u || len > LNV_SETTINGS_MAX_KEY_BYTES) return false;
    if (!lnv_utf8_validate(key, len, NULL)) return false;
    if (out_len != NULL) *out_len = len;
    return true;
}

static bool st_validate_key_slice_(const char *key, size_t len)
{
    if (key == NULL || len == 0u || len > LNV_SETTINGS_MAX_KEY_BYTES) return false;
    if (memchr(key, '\0', len) != NULL) return false;
    return lnv_utf8_validate(key, len, NULL);
}

static bool st_validate_utf8_slice_(const char *s, size_t len)
{
    if (len > LNV_SETTINGS_MAX_STRING_BYTES) return false;
    if (len == 0u) return true;
    if (s == NULL) return false;
    if (memchr(s, '\0', len) != NULL) return false;
    return lnv_utf8_validate(s, len, NULL);
}

static LnvResult st_copy_truncated_(const char *src, size_t src_len,
                                    char *out_buf, size_t cap, size_t *out_len)
{
    if (out_len != NULL) *out_len = src_len;
    if (out_buf == NULL || cap == 0u) {
        return (src_len == 0u && cap > 0u) ? LNV_OK : LNV_ERR_LIMIT_EXCEEDED;
    }
    if (src_len >= cap) {
        size_t copy_n = cap - 1u;
        if (copy_n > 0u && src != NULL) memcpy(out_buf, src, copy_n);
        out_buf[copy_n] = '\0';
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    if (src_len > 0u && src != NULL) memcpy(out_buf, src, src_len);
    out_buf[src_len] = '\0';
    return LNV_OK;
}

/* ==== Entry & layer memory ========================================================== */

static void st_entry_free_value_(const LnvAllocator *alloc, StEntry_ *e)
{
    if (e->type == LNV_SETTING_STRING) {
        st_free_bytes_(alloc, e->v.str.data, e->v.str.len);
        e->v.str.data = NULL;
        e->v.str.len = 0u;
    } else if (e->type == LNV_SETTING_STRING_ARRAY) {
        uint32_t i;
        if (e->v.arr.items != NULL) {
            for (i = 0u; i < e->v.arr.count; ++i) {
                st_free_bytes_(alloc, e->v.arr.items[i].data, e->v.arr.items[i].len);
            }
            lnv_free(alloc, e->v.arr.items,
                     (size_t)e->v.arr.count * sizeof(StStr_), LNV_ALIGNOF(StStr_));
            e->v.arr.items = NULL;
            e->v.arr.count = 0u;
        }
    }
    e->type = LNV_SETTING_NONE;
}

static void st_entry_destroy_(const LnvAllocator *alloc, StEntry_ *e)
{
    st_entry_free_value_(alloc, e);
    st_free_bytes_(alloc, e->key, e->key_len);
    e->key = NULL;
    e->key_len = 0u;
}

static bool st_entry_values_equal_(const StEntry_ *a, const StEntry_ *b)
{
    if (a == NULL && b == NULL) return true;
    if (a == NULL || b == NULL) return false;
    if (a->type != b->type) return false;
    switch (a->type) {
    case LNV_SETTING_NONE:
        return true;
    case LNV_SETTING_BOOL:
        return a->v.b == b->v.b;
    case LNV_SETTING_INT64:
        return a->v.i64 == b->v.i64;
    case LNV_SETTING_DOUBLE: {
        uint64_t ba = 0u, bb = 0u;
        memcpy(&ba, &a->v.f64, sizeof(ba));
        memcpy(&bb, &b->v.f64, sizeof(bb));
        return ba == bb;
    }
    case LNV_SETTING_STRING:
        return a->v.str.len == b->v.str.len &&
               (a->v.str.len == 0u || memcmp(a->v.str.data, b->v.str.data, a->v.str.len) == 0);
    case LNV_SETTING_STRING_ARRAY: {
        uint32_t i;
        if (a->v.arr.count != b->v.arr.count) return false;
        for (i = 0u; i < a->v.arr.count; ++i) {
            if (a->v.arr.items[i].len != b->v.arr.items[i].len) return false;
            if (a->v.arr.items[i].len > 0u &&
                memcmp(a->v.arr.items[i].data, b->v.arr.items[i].data, a->v.arr.items[i].len) != 0) {
                return false;
            }
        }
        return true;
    }
    default:
        return false;
    }
}

static LnvResult st_entry_clone_value_(const LnvAllocator *alloc, const StEntry_ *src, StEntry_ *dst)
{
    memset(&dst->v, 0, sizeof(dst->v));
    dst->type = LNV_SETTING_NONE;
    switch (src->type) {
    case LNV_SETTING_BOOL:
        dst->v.b = src->v.b;
        dst->type = LNV_SETTING_BOOL;
        return LNV_OK;
    case LNV_SETTING_INT64:
        dst->v.i64 = src->v.i64;
        dst->type = LNV_SETTING_INT64;
        return LNV_OK;
    case LNV_SETTING_DOUBLE:
        dst->v.f64 = src->v.f64;
        dst->type = LNV_SETTING_DOUBLE;
        return LNV_OK;
    case LNV_SETTING_STRING: {
        char *copy = st_dup_bytes_(alloc, src->v.str.data, src->v.str.len);
        if (copy == NULL) return LNV_ERR_OUT_OF_MEMORY;
        dst->v.str.data = copy;
        dst->v.str.len = src->v.str.len;
        dst->type = LNV_SETTING_STRING;
        return LNV_OK;
    }
    case LNV_SETTING_STRING_ARRAY: {
        uint32_t i;
        StStr_ *items = NULL;
        if (src->v.arr.count > 0u) {
            size_t bytes = 0u;
            if (lnv_mul_overflow_size((size_t)src->v.arr.count, sizeof(StStr_), &bytes)) {
                return LNV_ERR_OVERFLOW;
            }
            items = (StStr_ *)lnv_alloc(alloc, bytes, LNV_ALIGNOF(StStr_));
            if (items == NULL) return LNV_ERR_OUT_OF_MEMORY;
            memset(items, 0, bytes);
            for (i = 0u; i < src->v.arr.count; ++i) {
                items[i].data = st_dup_bytes_(alloc, src->v.arr.items[i].data, src->v.arr.items[i].len);
                if (items[i].data == NULL) {
                    uint32_t j;
                    for (j = 0u; j < i; ++j) {
                        st_free_bytes_(alloc, items[j].data, items[j].len);
                    }
                    lnv_free(alloc, items, bytes, LNV_ALIGNOF(StStr_));
                    return LNV_ERR_OUT_OF_MEMORY;
                }
                items[i].len = src->v.arr.items[i].len;
            }
        }
        dst->v.arr.items = items;
        dst->v.arr.count = src->v.arr.count;
        dst->type = LNV_SETTING_STRING_ARRAY;
        return LNV_OK;
    }
    default:
        return LNV_ERR_INVALID_DATA;
    }
}

static int32_t st_layer_find_idx_(const StLayer_ *L, const char *key, size_t key_len)
{
    uint32_t i;
    for (i = 0u; i < L->count; ++i) {
        if (L->entries[i].key_len == key_len &&
            memcmp(L->entries[i].key, key, key_len) == 0) {
            return (int32_t)i;
        }
    }
    return -1;
}

static LnvResult st_layer_reserve_(const LnvAllocator *alloc, StLayer_ *L, uint32_t need)
{
    uint32_t new_cap;
    size_t old_bytes, new_bytes;
    StEntry_ *p;
    if (need <= L->cap) return LNV_OK;
    if (need > LNV_SETTINGS_MAX_KEYS) return LNV_ERR_LIMIT_EXCEEDED;
    new_cap = (L->cap == 0u) ? 16u : L->cap;
    while (new_cap < need) {
        if (new_cap > LNV_SETTINGS_MAX_KEYS / 2u) {
            new_cap = LNV_SETTINGS_MAX_KEYS;
            break;
        }
        new_cap *= 2u;
    }
    if (lnv_mul_overflow_size((size_t)L->cap, sizeof(StEntry_), &old_bytes) ||
        lnv_mul_overflow_size((size_t)new_cap, sizeof(StEntry_), &new_bytes)) {
        return LNV_ERR_OVERFLOW;
    }
    p = (StEntry_ *)lnv_realloc(alloc, L->entries, old_bytes, new_bytes, LNV_ALIGNOF(StEntry_));
    if (p == NULL) return LNV_ERR_OUT_OF_MEMORY;
    L->entries = p;
    L->cap = new_cap;
    return LNV_OK;
}

static void st_layer_clear_dirty_(const LnvAllocator *alloc, StLayer_ *L)
{
    uint32_t i;
    for (i = 0u; i < L->dirty_count; ++i) {
        st_free_bytes_(alloc, L->dirty[i].key, L->dirty[i].key_len);
    }
    if (L->dirty != NULL) {
        lnv_free(alloc, L->dirty, (size_t)L->dirty_cap * sizeof(StDirty_), LNV_ALIGNOF(StDirty_));
        L->dirty = NULL;
    }
    L->dirty_count = 0u;
    L->dirty_cap = 0u;
}

static void st_layer_clear_entries_(const LnvAllocator *alloc, StLayer_ *L)
{
    uint32_t i;
    for (i = 0u; i < L->count; ++i) {
        st_entry_destroy_(alloc, &L->entries[i]);
    }
    if (L->entries != NULL) {
        lnv_free(alloc, L->entries, (size_t)L->cap * sizeof(StEntry_), LNV_ALIGNOF(StEntry_));
        L->entries = NULL;
    }
    L->count = 0u;
    L->cap = 0u;
}

static void st_layer_destroy_(const LnvAllocator *alloc, StLayer_ *L)
{
    st_layer_clear_entries_(alloc, L);
    st_layer_clear_dirty_(alloc, L);
    st_free_bytes_(alloc, L->bound_path, L->bound_path_len);
    L->bound_path = NULL;
    L->bound_path_len = 0u;
    L->loaded_schema_version = 0u;
    L->read_only = false;
    L->save_mode = ST_SAVE_CHANGES_;
    L->migrate_failed = false;
}

static LnvResult st_layer_prepare_dirty_(const LnvAllocator *alloc, StLayer_ *L,
                                         const char *key, size_t key_len, uint32_t *out_idx)
{
    uint32_t i;
    for (i = 0u; i < L->dirty_count; ++i) {
        if (L->dirty[i].key_len == key_len && memcmp(L->dirty[i].key, key, key_len) == 0) {
            *out_idx = i;
            return LNV_OK;
        }
    }
    if (L->dirty_count >= LNV_SETTINGS_MAX_KEYS) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    if (L->dirty_count == L->dirty_cap) {
        uint32_t new_cap = (L->dirty_cap == 0u) ? 16u : L->dirty_cap * 2u;
        size_t old_bytes, new_bytes;
        StDirty_ *p;
        if (new_cap > LNV_SETTINGS_MAX_KEYS) new_cap = LNV_SETTINGS_MAX_KEYS;
        if (lnv_mul_overflow_size((size_t)L->dirty_cap, sizeof(StDirty_), &old_bytes) ||
            lnv_mul_overflow_size((size_t)new_cap, sizeof(StDirty_), &new_bytes)) {
            return LNV_ERR_OVERFLOW;
        }
        p = (StDirty_ *)lnv_realloc(alloc, L->dirty, old_bytes, new_bytes, LNV_ALIGNOF(StDirty_));
        if (p == NULL) return LNV_ERR_OUT_OF_MEMORY;
        L->dirty = p;
        L->dirty_cap = new_cap;
    }
    L->dirty[L->dirty_count].key = st_dup_bytes_(alloc, key, key_len);
    if (L->dirty[L->dirty_count].key == NULL) return LNV_ERR_OUT_OF_MEMORY;
    L->dirty[L->dirty_count].key_len = key_len;
    L->dirty[L->dirty_count].tombstone = false;
    *out_idx = L->dirty_count;
    return LNV_OK;
}

static void st_layer_commit_dirty_(StLayer_ *L, uint32_t idx, bool tombstone)
{
    L->dirty[idx].tombstone = tombstone;
    if (idx == L->dirty_count) {
        L->dirty_count++;
    }
}

static void st_layer_abort_dirty_(const LnvAllocator *alloc, StLayer_ *L, uint32_t idx)
{
    if (idx == L->dirty_count) {
        st_free_bytes_(alloc, L->dirty[idx].key, L->dirty[idx].key_len);
        L->dirty[idx].key = NULL;
        L->dirty[idx].key_len = 0u;
    }
}

static LnvResult st_layer_upsert_raw_(const LnvAllocator *alloc, StLayer_ *L,
                                      const char *key, size_t key_len, const StEntry_ *val_src)
{
    int32_t idx = st_layer_find_idx_(L, key, key_len);
    StEntry_ cloned;
    LnvResult r = st_entry_clone_value_(alloc, val_src, &cloned);
    if (r != LNV_OK) return r;
    if (idx >= 0) {
        st_entry_free_value_(alloc, &L->entries[idx]);
        L->entries[idx].type = cloned.type;
        L->entries[idx].v = cloned.v;
        return LNV_OK;
    }
    if (L->count >= LNV_SETTINGS_MAX_KEYS) {
        st_entry_free_value_(alloc, &cloned);
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    r = st_layer_reserve_(alloc, L, L->count + 1u);
    if (r != LNV_OK) {
        st_entry_free_value_(alloc, &cloned);
        return r;
    }
    cloned.key = st_dup_bytes_(alloc, key, key_len);
    if (cloned.key == NULL) {
        st_entry_free_value_(alloc, &cloned);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    cloned.key_len = key_len;
    L->entries[L->count++] = cloned;
    return LNV_OK;
}

static bool st_layer_remove_(const LnvAllocator *alloc, StLayer_ *L, const char *key, size_t key_len)
{
    int32_t idx = st_layer_find_idx_(L, key, key_len);
    if (idx < 0) return false;
    st_entry_destroy_(alloc, &L->entries[idx]);
    if ((uint32_t)idx + 1u < L->count) {
        L->entries[idx] = L->entries[L->count - 1u];
    }
    L->count--;
    return true;
}

/* ==== Effective lookup & listener dispatch ========================================== */

static const StEntry_ *st_effective_find_(const LnvSettings *s, const char *key, size_t key_len,
                                          LnvSettingsLayer *out_origin)
{
    int li;
    for (li = (int)ST_LAYER_COUNT_ - 1; li >= 0; --li) {
        int32_t idx = st_layer_find_idx_(&s->layers[li], key, key_len);
        if (idx >= 0) {
            if (out_origin != NULL) *out_origin = (LnvSettingsLayer)li;
            return &s->layers[li].entries[idx];
        }
    }
    return NULL;
}

typedef struct StListenerSnap_ {
    LnvSettingsListenerId id;
    LnvSettingsListenerFn fn;
    void *user;
} StListenerSnap_;

static bool st_listener_still_active_(const LnvSettings *s, LnvSettingsListenerId id)
{
    uint32_t i;
    for (i = 0u; i < LNV_SETTINGS_MAX_LISTENERS; ++i) {
        if (s->listeners[i].id == id) return true;
    }
    return false;
}

static void st_settings_free_now_(LnvSettings *settings)
{
    uint32_t i;
    LnvContext *ctx = settings->ctx;
    const LnvAllocator *alloc = settings->alloc;
    for (i = 0u; i < ST_LAYER_COUNT_; ++i) {
        st_layer_destroy_(alloc, &settings->layers[i]);
    }
    for (i = 0u; i < LNV_SETTINGS_MAX_LISTENERS; ++i) {
        st_free_bytes_(alloc, settings->listeners[i].prefix, settings->listeners[i].prefix_len);
        settings->listeners[i].prefix = NULL;
        settings->listeners[i].prefix_len = 0u;
    }
    lnv_free(alloc, settings, sizeof(*settings), LNV_ALIGNOF(LnvSettings));
    lnv_context_object_destroyed(ctx);
}

static bool st_key_in_migrate_list_(const LnvSettings *s, const char *key, size_t key_len)
{
    const StMigrateFrame_ *f;
    for (f = s->migrate_frame; f != NULL; f = f->prev) {
        uint32_t i;
        for (i = 0u; i < f->count; ++i) {
            if (f->lens[i] == key_len &&
                memcmp(f->keys[i], key, key_len) == 0) {
                return true;
            }
        }
    }
    return false;
}

static void st_notify_key_(LnvSettings *s, const char *key, size_t key_len,
                           LnvSettingsLayer effective_layer)
{
    StListenerSnap_ snap[LNV_SETTINGS_MAX_LISTENERS];
    uint32_t snap_count = 0u;
    uint32_t i;
    if (s->destroy_pending) return;
    for (i = 0u; i < LNV_SETTINGS_MAX_LISTENERS; ++i) {
        const StListener_ *ln = &s->listeners[i];
        if (ln->id == 0u || ln->fn == NULL) continue;
        if (ln->prefix_len > 0u) {
            if (key_len < ln->prefix_len || memcmp(key, ln->prefix, ln->prefix_len) != 0) {
                continue;
            }
        }
        snap[snap_count].id = ln->id;
        snap[snap_count].fn = ln->fn;
        snap[snap_count].user = ln->user;
        snap_count++;
    }
    s->dispatch_depth++;
    for (i = 0u; i < snap_count; ++i) {
        if (s->destroy_pending) break;
        if (!st_listener_still_active_(s, snap[i].id)) continue;
        snap[i].fn(s, key, effective_layer, snap[i].user);
    }
    s->dispatch_depth--;
    if (s->dispatch_depth == 0u && s->destroy_pending) {
        st_settings_free_now_(s);
    }
}

static bool st_effective_changed_at_(const LnvSettings *s, LnvSettingsLayer layer,
                                     const char *key, size_t key_len)
{
    /* A write/remove on `layer` changes the effective value iff no higher layer shadows it. */
    uint32_t hi;
    for (hi = layer + 1u; hi < ST_LAYER_COUNT_; ++hi) {
        if (st_layer_find_idx_(&s->layers[hi], key, key_len) >= 0) {
            return false;
        }
    }
    return true;
}

static LnvResult st_set_entry_(LnvSettings *s, LnvSettingsLayer layer, const char *key,
                               const StEntry_ *val_src)
{
    size_t key_len = 0u;
    int32_t cur_idx;
    bool changed = true;
    uint32_t dirty_idx = 0u;
    bool track_dirty;
    LnvResult r;

    if (s == NULL || layer >= ST_LAYER_COUNT_ || !st_validate_key_(key, &key_len)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    r = lnv_context_check_thread(s->ctx);
    if (r != LNV_OK) return r;
    if (s->destroy_pending) return LNV_ERR_STALE_HANDLE;

    /* Setting an identical value in the same layer is a no-op (keeps dirty set & listeners quiet). */
    cur_idx = st_layer_find_idx_(&s->layers[layer], key, key_len);
    if (cur_idx >= 0 && st_entry_values_equal_(&s->layers[layer].entries[cur_idx], val_src)) {
        return LNV_OK;
    }
    changed = st_effective_changed_at_(s, layer, key, key_len);

    /* Reserve the dirty slot before mutating entries so failure leaves state intact; DEFAULT skips dirty. */
    track_dirty = (layer != LNV_SETTINGS_LAYER_DEFAULT);
    if (track_dirty) {
        r = st_layer_prepare_dirty_(s->alloc, &s->layers[layer], key, key_len, &dirty_idx);
        if (r != LNV_OK) return r;
    }
    r = st_layer_upsert_raw_(s->alloc, &s->layers[layer], key, key_len, val_src);
    if (r != LNV_OK) {
        if (track_dirty) st_layer_abort_dirty_(s->alloc, &s->layers[layer], dirty_idx);
        return r;
    }
    if (track_dirty) {
        st_layer_commit_dirty_(&s->layers[layer], dirty_idx, false);
    }
    if (changed && !(s->in_load_migrate && st_key_in_migrate_list_(s, key, key_len))) {
        LnvSettingsLayer eff_layer = layer;
        (void)st_effective_find_(s, key, key_len, &eff_layer);
        st_notify_key_(s, key, key_len, eff_layer);
    }
    return LNV_OK;
}

/* ==== JSON serialization & parsing ================================================== */

static LnvResult st_serialize_layer_(const StLayer_ *L, uint32_t app_schema_version, LnvStrBuf *out_json)
{
    uint32_t out_sv = L->migrate_failed
                          ? L->loaded_schema_version
                          : ((L->loaded_schema_version > app_schema_version)
                                 ? L->loaded_schema_version
                                 : app_schema_version);
    const size_t start_len = out_json->len;
    LnvJsonWriter w;
    uint32_t i, j;
    LnvResult r = lnv_json_writer_init(&w, out_json, 0u);
    if (r != LNV_OK) return r;
    (void)lnv_json_begin_object(&w);
    (void)lnv_json_write_key(&w, "version");
    (void)lnv_json_write_u64(&w, ST_FORMAT_VERSION_);
    (void)lnv_json_write_key(&w, "schema_version");
    (void)lnv_json_write_u64(&w, out_sv != 0u ? out_sv : 1u);
    (void)lnv_json_write_key(&w, "values");
    (void)lnv_json_begin_object(&w);
    for (i = 0u; i < L->count && r == LNV_OK; ++i) {
        const StEntry_ *e = &L->entries[i];
        (void)lnv_json_write_key_n(&w, lnv_str_make(e->key, e->key_len));
        switch (e->type) {
        case LNV_SETTING_BOOL:   (void)lnv_json_write_bool(&w, e->v.b); break;
        case LNV_SETTING_INT64:  (void)lnv_json_write_i64(&w, e->v.i64); break;
        case LNV_SETTING_DOUBLE: (void)lnv_json_write_f64(&w, e->v.f64); break;
        case LNV_SETTING_STRING: (void)lnv_json_write_string_n(&w, lnv_str_make(e->v.str.data, e->v.str.len)); break;
        case LNV_SETTING_STRING_ARRAY:
            (void)lnv_json_begin_array(&w);
            for (j = 0u; j < e->v.arr.count; ++j) {
                (void)lnv_json_write_string_n(&w, lnv_str_make(e->v.arr.items[j].data, e->v.arr.items[j].len));
            }
            (void)lnv_json_end_array(&w);
            break;
        default: r = LNV_ERR_INVALID_DATA; break;
        }
        if (r == LNV_OK && out_json->len - start_len > LNV_SETTINGS_MAX_JSON_BYTES) r = LNV_ERR_LIMIT_EXCEEDED;
    }
    if (r == LNV_OK) {
        (void)lnv_json_end_object(&w);
        (void)lnv_json_end_object(&w);
        r = lnv_json_writer_finish(&w);
        if (r == LNV_OK) r = lnv_strbuf_append_char(out_json, '\n');
        if (r == LNV_OK && out_json->len - start_len > LNV_SETTINGS_MAX_JSON_BYTES) r = LNV_ERR_LIMIT_EXCEEDED;
    }
    if (r != LNV_OK && out_json->len > start_len) {
        out_json->len = start_len;
        out_json->data[start_len] = '\0';
    }
    return r;
}

/* Streaming zero-allocation probe for top-level `"version"` > 1 (handles >1 MiB, deep nesting,
 * fractional versions like 2.5, and huge integers like 99999999999999999999). */
typedef enum StVpState_ {
    ST_VP_ROOT_START_ = 0,
    ST_VP_OBJ_EXPECT_KEY_,
    ST_VP_KEY_STR_,
    ST_VP_EXPECT_COLON_,
    ST_VP_VAL_START_,
    ST_VP_VER_NUM_,
    ST_VP_VER_FRAC_,
    ST_VP_SKIP_STR_,
    ST_VP_SKIP_VAL_,
    ST_VP_DONE_,
    ST_VP_STOP_
} StVpState_;

typedef struct StVerProbe_ {
    StVpState_ st;
    uint32_t bom_pos;
    bool bom_active;
    uint32_t depth;
    bool in_str;
    bool esc;
    bool key_is_ver;
    char key_buf[16];
    uint32_t key_len;
    bool key_overflow;
    bool ver_neg;
    bool ver_overflow;
    bool ver_has_digit;
    bool ver_lead_zero;
    bool ver_frac_digits;
    bool ver_frac_nonzero;
    uint64_t ver_int;
    bool is_future;
    bool unclear;
    uint32_t future_ver;
} StVerProbe_;

static void st_vp_init_(StVerProbe_ *vp)
{
    memset(vp, 0, sizeof(*vp));
    vp->st = ST_VP_ROOT_START_;
    vp->bom_active = true;
}

static bool st_vp_ws_(unsigned char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static void st_vp_finish_ver_(StVerProbe_ *vp)
{
    if (!vp->ver_neg && vp->ver_has_digit) {
        if (vp->ver_overflow || vp->ver_int > (uint64_t)ST_FORMAT_VERSION_ ||
            (vp->ver_int == (uint64_t)ST_FORMAT_VERSION_ && vp->ver_frac_nonzero)) {
            vp->is_future = true;
            vp->future_ver = (vp->ver_overflow || vp->ver_int > (uint64_t)UINT32_MAX)
                                 ? UINT32_MAX
                                 : (uint32_t)vp->ver_int;
        }
    }
    /* Top-level "version" has been read; valid settings JSON only carries one. */
    vp->st = ST_VP_DONE_;
}

static void st_vp_feed_(StVerProbe_ *vp, const char *data, size_t len)
{
    size_t i;
    for (i = 0u; i < len && vp->st != ST_VP_DONE_ && vp->st != ST_VP_STOP_; ++i) {
        unsigned char c = (unsigned char)data[i];
        if (vp->bom_active) {
            static const unsigned char k_bom[3] = {0xEFu, 0xBBu, 0xBFu};
            if (vp->bom_pos < 3u && c == k_bom[vp->bom_pos]) {
                vp->bom_pos++;
                if (vp->bom_pos == 3u) vp->bom_active = false;
                continue;
            }
            vp->bom_active = false;
            if (vp->bom_pos > 0u) {
                vp->st = ST_VP_STOP_;
                return;
            }
        }
        switch (vp->st) {
        case ST_VP_ROOT_START_:
            if (st_vp_ws_(c)) break;
            if (c == '{') {
                vp->depth = 1u;
                vp->st = ST_VP_OBJ_EXPECT_KEY_;
            } else {
                vp->st = ST_VP_STOP_;
            }
            break;
        case ST_VP_OBJ_EXPECT_KEY_:
            if (st_vp_ws_(c) || c == ',') break;
            if (c == '}') {
                vp->st = ST_VP_DONE_;
            } else if (c == '"') {
                vp->key_len = 0u;
                vp->key_overflow = false;
                vp->esc = false;
                vp->st = ST_VP_KEY_STR_;
            } else {
                vp->st = ST_VP_STOP_;
            }
            break;
        case ST_VP_KEY_STR_:
            if (vp->esc) {
                vp->esc = false;
                vp->key_overflow = true; /* escaped key won't match plain check; keep simple */
                break;
            }
            if (c == '\\') {
                vp->esc = true;
                break;
            }
            if (c == '"') {
                vp->key_is_ver = (!vp->key_overflow && vp->key_len == 7u &&
                                  memcmp(vp->key_buf, "version", 7u) == 0);
                vp->st = ST_VP_EXPECT_COLON_;
                break;
            }
            if (vp->key_len < sizeof(vp->key_buf)) {
                vp->key_buf[vp->key_len++] = (char)c;
            } else {
                vp->key_overflow = true;
            }
            break;
        case ST_VP_EXPECT_COLON_:
            if (st_vp_ws_(c)) break;
            if (c == ':') {
                vp->st = ST_VP_VAL_START_;
            } else {
                vp->st = ST_VP_STOP_;
            }
            break;
        case ST_VP_VAL_START_:
            if (st_vp_ws_(c)) break;
            if (vp->key_is_ver) {
                vp->ver_neg = false;
                vp->ver_overflow = false;
                vp->ver_has_digit = false;
                vp->ver_lead_zero = false;
                vp->ver_frac_digits = false;
                vp->ver_frac_nonzero = false;
                vp->ver_int = 0u;
                if (c == '-') {
                    vp->ver_neg = true;
                    vp->st = ST_VP_VER_NUM_;
                    break;
                }
                if (c >= '0' && c <= '9') {
                    vp->ver_has_digit = true;
                    vp->ver_lead_zero = (c == '0');
                    vp->ver_int = (uint64_t)(c - '0');
                    vp->st = ST_VP_VER_NUM_;
                    break;
                }
                vp->key_is_ver = false;
            }
            if (c == '"') {
                vp->esc = false;
                vp->st = ST_VP_SKIP_STR_;
            } else if (c == '{' || c == '[') {
                if (vp->depth == UINT32_MAX) {
                    vp->unclear = true;
                    vp->st = ST_VP_STOP_;
                    return;
                }
                vp->depth++;
                vp->st = ST_VP_SKIP_VAL_;
            } else if (c == ',' || c == '}') {
                if (c == '}') vp->st = ST_VP_DONE_;
                else vp->st = ST_VP_OBJ_EXPECT_KEY_;
            } else {
                vp->st = ST_VP_SKIP_VAL_;
            }
            break;
        case ST_VP_VER_NUM_:
            if (c >= '0' && c <= '9') {
                uint64_t d = (uint64_t)(c - '0');
                if (vp->ver_has_digit && vp->ver_lead_zero) {
                    /* Leading zero before another digit is invalid JSON; let the parser decide or mark unclear. */
                    vp->unclear = true;
                    vp->st = ST_VP_STOP_;
                    break;
                }
                if (!vp->ver_has_digit) vp->ver_lead_zero = (c == '0');
                vp->ver_has_digit = true;
                if (!vp->ver_overflow) {
                    if (vp->ver_int > (UINT64_MAX - d) / 10u) {
                        vp->ver_overflow = true;
                    } else {
                        vp->ver_int = vp->ver_int * 10u + d;
                    }
                }
            } else if (c == '.' && vp->ver_has_digit) {
                vp->ver_frac_digits = false;
                vp->st = ST_VP_VER_FRAC_;
            } else if (vp->ver_has_digit && (st_vp_ws_(c) || c == ',' || c == '}')) {
                st_vp_finish_ver_(vp);
                if (vp->st == ST_VP_OBJ_EXPECT_KEY_ && c == '}') vp->st = ST_VP_DONE_;
            } else {
                /* Exponents (e/E) or malformed syntax are not decided by the streaming probe. */
                vp->unclear = true;
                vp->st = ST_VP_STOP_;
            }
            break;
        case ST_VP_VER_FRAC_:
            if (c >= '0' && c <= '9') {
                vp->ver_frac_digits = true;
                if (c != '0') vp->ver_frac_nonzero = true;
            } else if (vp->ver_frac_digits && (st_vp_ws_(c) || c == ',' || c == '}')) {
                st_vp_finish_ver_(vp);
                if (vp->st == ST_VP_OBJ_EXPECT_KEY_ && c == '}') vp->st = ST_VP_DONE_;
            } else {
                /* Exponents, extra dots/signs, or missing fraction digits mark the probe unclear. */
                vp->unclear = true;
                vp->st = ST_VP_STOP_;
            }
            break;
        case ST_VP_SKIP_STR_:
            if (vp->esc) {
                vp->esc = false;
            } else if (c == '\\') {
                vp->esc = true;
            } else if (c == '"') {
                vp->st = (vp->depth == 1u) ? ST_VP_OBJ_EXPECT_KEY_ : ST_VP_SKIP_VAL_;
            }
            break;
        case ST_VP_SKIP_VAL_:
            if (c == '"') {
                vp->esc = false;
                vp->st = ST_VP_SKIP_STR_;
            } else if (c == '{' || c == '[') {
                if (vp->depth == UINT32_MAX) {
                    vp->unclear = true;
                    vp->st = ST_VP_STOP_;
                    return;
                }
                vp->depth++;
            } else if (c == '}' || c == ']') {
                if (vp->depth <= 1u) {
                    vp->st = ST_VP_DONE_;
                } else {
                    vp->depth--;
                    if (vp->depth == 1u) vp->st = ST_VP_OBJ_EXPECT_KEY_;
                }
            } else if (c == ',' && vp->depth == 1u) {
                vp->st = ST_VP_OBJ_EXPECT_KEY_;
            }
            break;
        default:
            break;
        }
    }
}

static bool st_probe_future_version_(const char *json, size_t len, uint32_t *out_ver)
{
    StVerProbe_ vp;
    if (json == NULL || len == 0u) return false;
    st_vp_init_(&vp);
    st_vp_feed_(&vp, json, len);
    if (vp.st == ST_VP_VER_NUM_ && vp.ver_has_digit) {
        st_vp_finish_ver_(&vp);
    } else if (vp.st == ST_VP_VER_FRAC_ && vp.ver_frac_digits) {
        st_vp_finish_ver_(&vp);
    }
    if (!vp.unclear && vp.is_future) {
        if (out_ver != NULL) *out_ver = vp.future_ver;
        return true;
    }
    return false;
}

/* Finalizes a bounded streaming file probe. Reaching the scan cap, depth limit, or unclear version
 * syntax without deciding returns LNV_ERR_IO so the caller neither renames nor overwrites the file. */
static LnvResult st_vp_finish_file_(StVerProbe_ *vp, bool eof, bool *out_future, uint32_t *out_ver)
{
    if (vp->unclear) return LNV_ERR_IO;
    if (eof) {
        if (vp->st == ST_VP_VER_NUM_) {
            if (!vp->ver_has_digit) return LNV_ERR_IO;
            st_vp_finish_ver_(vp);
        } else if (vp->st == ST_VP_VER_FRAC_) {
            if (!vp->ver_frac_digits) return LNV_ERR_IO;
            st_vp_finish_ver_(vp);
        }
    }
    if (vp->unclear) return LNV_ERR_IO;
    if (!eof && vp->st != ST_VP_DONE_ && vp->st != ST_VP_STOP_) {
        return LNV_ERR_IO;
    }
    if (vp->is_future) {
        if (out_ver != NULL) *out_ver = vp->future_ver;
        *out_future = true;
    }
    return LNV_OK;
}

/* The text cannot be used; `why` goes into the report. */
static LnvResult st_corrupt_(LnvSettingsLoadReport *report, const char *why)
{
    report->corrupt = true;
    st_copy_cstr_trunc_(report->diagnostic, sizeof(report->diagnostic), why);
    return LNV_ERR_INVALID_DATA;
}

/* Written by a later version of the framework: not wrong, but nothing that can be read or overwritten. */
static LnvResult st_newer_(LnvSettingsLoadReport *report, uint32_t version)
{
    report->loaded_format_version = version;
    report->newer_version = true;
    report->read_only = true;
    report->corrupt = false;
    report->fell_back_to_defaults = true;
    st_copy_cstr_trunc_(report->diagnostic, sizeof(report->diagnostic), "newer settings format version");
    return LNV_ERR_UNSUPPORTED;
}

/* A version: 1, but not 1.0. */
static bool st_get_version_(const LnvJsonValue *value, int64_t *out)
{
    return lnv_json_type(value) == LNV_JSON_INTEGER && lnv_json_get_i64(value, out) == LNV_OK && *out >= 1;
}

static bool st_get_text_(const LnvJsonValue *value, StStr_ *out)
{
    LnvStr s;
    if (lnv_json_get_string(value, &s) != LNV_OK || !st_validate_utf8_slice_(s.ptr, s.len)) return false;
    out->data = st_borrowed_ptr_(s.ptr);
    out->len = s.len;
    return true;
}

static LnvResult st_read_entry_(const LnvAllocator *alloc, LnvStr key, const LnvJsonValue *value,
                                StLayer_ *out_layer, LnvSettingsLoadReport *report)
{
    StEntry_ tmp;
    memset(&tmp, 0, sizeof(tmp));
    if (!st_validate_key_slice_(key.ptr, key.len)) return st_corrupt_(report, "invalid setting key");
    switch (lnv_json_type(value)) {
    case LNV_JSON_BOOL:
        tmp.type = LNV_SETTING_BOOL;
        (void)lnv_json_get_bool(value, &tmp.v.b);
        break;
    case LNV_JSON_INTEGER:
    case LNV_JSON_DOUBLE:
        tmp.type = LNV_SETTING_INT64;
        if (lnv_json_type(value) == LNV_JSON_DOUBLE || lnv_json_get_i64(value, &tmp.v.i64) != LNV_OK) {   /* above INT64_MAX */
            tmp.type = LNV_SETTING_DOUBLE;
            (void)lnv_json_get_f64(value, &tmp.v.f64);
        }
        break;
    case LNV_JSON_STRING:
        tmp.type = LNV_SETTING_STRING;
        if (!st_get_text_(value, &tmp.v.str)) return st_corrupt_(report, "invalid or oversized string");
        break;
    case LNV_JSON_ARRAY: {
        const uint32_t count = lnv_json_count(value);
        uint32_t j;
        LnvResult r = LNV_OK;
        tmp.type = LNV_SETTING_STRING_ARRAY;
        if (count > LNV_SETTINGS_MAX_ARRAY_ITEMS) return st_corrupt_(report, "string array exceeds limit");
        if (count > 0u) {
            tmp.v.arr.items = (StStr_ *)lnv_alloc(alloc, (size_t)count * sizeof(StStr_), LNV_ALIGNOF(StStr_));
            if (tmp.v.arr.items == NULL) return LNV_ERR_OUT_OF_MEMORY;
        }
        tmp.v.arr.count = count;
        for (j = 0u; j < count && r == LNV_OK; ++j) {
            if (!st_get_text_(lnv_json_at(value, j), &tmp.v.arr.items[j])) r = st_corrupt_(report, "array item must be valid string");
        }
        if (r == LNV_OK) r = st_layer_upsert_raw_(alloc, out_layer, key.ptr, key.len, &tmp);
        if (count > 0u) lnv_free(alloc, tmp.v.arr.items, (size_t)count * sizeof(StStr_), LNV_ALIGNOF(StStr_));
        return r;
    }
    default:
        return st_corrupt_(report, "unsupported value type");
    }
    return st_layer_upsert_raw_(alloc, out_layer, key.ptr, key.len, &tmp);
}

static LnvResult st_read_root_(const LnvAllocator *alloc, const LnvJsonValue *root,
                               StLayer_ *out_layer, LnvSettingsLoadReport *report)
{
    const LnvJsonValue *values;
    int64_t n = 0;
    uint32_t i;
    LnvResult r = LNV_OK;
    if (lnv_json_type(root) != LNV_JSON_OBJECT) return st_corrupt_(report, "root must be an object");
    {
        const LnvJsonValue *ver_val = lnv_json_find(root, "version");
        const LnvJsonType vt = lnv_json_type(ver_val);
        if (vt == LNV_JSON_INTEGER) {
            if (lnv_json_get_i64(ver_val, &n) == LNV_OK) {
                if (n < 1) return st_corrupt_(report, "missing or invalid format version");
                report->loaded_format_version = n > (int64_t)UINT32_MAX ? UINT32_MAX : (uint32_t)n;
                if (n > (int64_t)ST_FORMAT_VERSION_) return st_newer_(report, report->loaded_format_version);
            } else {
                double d = 0.0;
                if (lnv_json_get_f64(ver_val, &d) == LNV_OK && isfinite(d) && d > (double)ST_FORMAT_VERSION_) {
                    return st_newer_(report, UINT32_MAX);
                }
                return st_corrupt_(report, "missing or invalid format version");
            }
        } else if (vt == LNV_JSON_DOUBLE) {
            /* Numeric versions > 1 (e.g. 0.5e1) are newer format versions; all other non-integers are corrupt. */
            double d = 0.0;
            if (lnv_json_get_f64(ver_val, &d) == LNV_OK && isfinite(d) && d > (double)ST_FORMAT_VERSION_) {
                uint32_t fv = (d >= (double)UINT32_MAX) ? UINT32_MAX : (uint32_t)d;
                return st_newer_(report, fv);
            }
            return st_corrupt_(report, "missing or invalid format version");
        } else {
            return st_corrupt_(report, "missing or invalid format version");
        }
    }
    if (!st_get_version_(lnv_json_find(root, "schema_version"), &n) || n > (int64_t)UINT32_MAX) {
        return st_corrupt_(report, "missing or invalid schema_version");
    }
    report->loaded_schema_version = (uint32_t)n;
    out_layer->loaded_schema_version = (uint32_t)n;
    values = lnv_json_find(root, "values");
    if (lnv_json_type(values) != LNV_JSON_OBJECT) return st_corrupt_(report, "missing or invalid values object");
    if (lnv_json_count(values) > LNV_SETTINGS_MAX_KEYS) return st_corrupt_(report, "too many setting keys");
    for (i = 0u; i < lnv_json_count(values) && r == LNV_OK; ++i) {
        r = st_read_entry_(alloc, lnv_json_key_at(values, i), lnv_json_at(values, i), out_layer, report);
    }
    return r;
}

static LnvResult st_parse_json_to_layer_(const LnvAllocator *alloc, const char *json, size_t len,
                                         StLayer_ *out_layer, LnvSettingsLoadReport *report)
{
    LnvJsonParseDesc desc = lnv_json_parse_desc_default();
    LnvJsonError error;
    LnvJsonDoc *doc = NULL;
    uint32_t future_ver = 0u;
    LnvResult r;

    memset(out_layer, 0, sizeof(*out_layer));
    if (json == NULL && len > 0u) return st_corrupt_(report, "null JSON buffer");
    if (len == 0u) return st_corrupt_(report, "empty JSON document");
    /* Probe future format version before enforcing v1 size, depth, or integer limits. */
    if (st_probe_future_version_(json, len, &future_ver)) return st_newer_(report, future_ver);
    if (len > LNV_SETTINGS_MAX_JSON_BYTES) return st_corrupt_(report, "JSON exceeds 1 MiB limit");

    desc.flags = LNV_JSON_REJECT_DUPLICATE_KEYS;
    desc.max_bytes = LNV_SETTINGS_MAX_JSON_BYTES;
    desc.max_depth = ST_JSON_MAX_DEPTH_;
    desc.max_values = ST_JSON_MAX_VALUES_;
    r = lnv_json_parse(alloc, json, len, &desc, &doc, &error);
    if (r == LNV_ERR_OUT_OF_MEMORY) return r;
    if (r != LNV_OK) {
        (void)snprintf(report->diagnostic, sizeof(report->diagnostic), "line %u, column %u: %s",
                       (unsigned)error.line, (unsigned)error.column, error.message);
        report->corrupt = true;
        return LNV_ERR_INVALID_DATA;
    }
    r = st_read_root_(alloc, lnv_json_root(doc), out_layer, report);
    lnv_json_doc_destroy(doc);
    if (r != LNV_OK) st_layer_destroy_(alloc, out_layer);
    return r;
}

static void st_free_notify_list_(const LnvAllocator *alloc, char **keys, size_t *lens,
                                 uint32_t count, uint32_t cap)
{
    uint32_t i;
    for (i = 0u; i < count; ++i) st_free_bytes_(alloc, keys[i], lens[i]);
    if (keys != NULL) lnv_free(alloc, keys, (size_t)cap * sizeof(char *), LNV_ALIGNOF(char *));
    if (lens != NULL) lnv_free(alloc, lens, (size_t)cap * sizeof(size_t), LNV_ALIGNOF(size_t));
}

static LnvResult st_collect_and_swap_layer_(LnvSettings *s, LnvSettingsLayer layer,
                                            StLayer_ *replacement, uint8_t save_mode,
                                            char **bound, size_t bound_len, bool *out_swapped)
{
    const LnvAllocator *alloc = s->alloc;
    uint32_t i, notify_count = 0u;
    uint32_t notify_cap = s->layers[layer].count + replacement->count;
    char **notify_keys = NULL;
    size_t *notify_lens = NULL;
    LnvResult mig_res = LNV_OK;

    *out_swapped = false;

    /* Pre-allocate the notification list before swapping so OOM leaves the old layer untouched. */
    if (notify_cap > 0u) {
        notify_keys = (char **)lnv_alloc(alloc, (size_t)notify_cap * sizeof(char *), LNV_ALIGNOF(char *));
        notify_lens = (size_t *)lnv_alloc(alloc, (size_t)notify_cap * sizeof(size_t), LNV_ALIGNOF(size_t));
        if (notify_keys == NULL || notify_lens == NULL) {
            st_free_notify_list_(alloc, notify_keys, notify_lens, 0u, notify_cap);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        for (i = 0u; i < s->layers[layer].count; ++i) {
            const StEntry_ *old_e = &s->layers[layer].entries[i];
            int32_t new_idx = st_layer_find_idx_(replacement, old_e->key, old_e->key_len);
            bool eq = (new_idx >= 0) && st_entry_values_equal_(old_e, &replacement->entries[new_idx]);
            if (!eq && st_effective_changed_at_(s, layer, old_e->key, old_e->key_len)) {
                char *k = st_dup_bytes_(alloc, old_e->key, old_e->key_len);
                if (k == NULL) goto oom_notify;
                notify_keys[notify_count] = k;
                notify_lens[notify_count++] = old_e->key_len;
            }
        }
        for (i = 0u; i < replacement->count; ++i) {
            const StEntry_ *new_e = &replacement->entries[i];
            if (st_layer_find_idx_(&s->layers[layer], new_e->key, new_e->key_len) < 0 &&
                st_effective_changed_at_(s, layer, new_e->key, new_e->key_len)) {
                char *k = st_dup_bytes_(alloc, new_e->key, new_e->key_len);
                if (k == NULL) goto oom_notify;
                notify_keys[notify_count] = k;
                notify_lens[notify_count++] = new_e->key_len;
            }
        }
    }

    replacement->save_mode = save_mode;
    replacement->bound_path = *bound;
    replacement->bound_path_len = bound_len;
    *bound = NULL;
    st_layer_destroy_(alloc, &s->layers[layer]);
    s->layers[layer] = *replacement;
    memset(replacement, 0, sizeof(*replacement));
    *out_swapped = true;

    /* Run migration before notifications so listeners observe final values once. */
    if (s->migrate != NULL &&
        s->layers[layer].loaded_schema_version > 0u &&
        s->layers[layer].loaded_schema_version < s->schema_version) {
        const bool prev_in_migrate = s->in_load_migrate;
        StMigrateFrame_ frame;
        frame.keys = notify_keys;
        frame.lens = notify_lens;
        frame.count = notify_count;
        frame.prev = s->migrate_frame;
        s->in_load_migrate = true;
        s->migrate_frame = &frame;
        s->dispatch_depth++;
        mig_res = s->migrate(s->layers[layer].loaded_schema_version, layer, s, s->migrate_user);
        s->dispatch_depth--;
        s->in_load_migrate = prev_in_migrate;
        s->migrate_frame = frame.prev;
        if (s->dispatch_depth == 0u && s->destroy_pending) {
            st_settings_free_now_(s);
            goto done;
        }
        if (mig_res != LNV_OK) {
            s->layers[layer].read_only = true;
            s->layers[layer].migrate_failed = true;
        }
    }

    /* Notify loaded keys even if migration failed, because memory now holds the new layer. */
    s->dispatch_depth++;
    for (i = 0u; i < notify_count && !s->destroy_pending; ++i) {
        LnvSettingsLayer eff_layer = layer;
        (void)st_effective_find_(s, notify_keys[i], notify_lens[i], &eff_layer);
        st_notify_key_(s, notify_keys[i], notify_lens[i], eff_layer);
    }
    s->dispatch_depth--;
    if (s->dispatch_depth == 0u && s->destroy_pending) st_settings_free_now_(s);
done:
    st_free_notify_list_(alloc, notify_keys, notify_lens, notify_count, notify_cap);
    return mig_res;

oom_notify:
    st_free_notify_list_(alloc, notify_keys, notify_lens, notify_count, notify_cap);
    return LNV_ERR_OUT_OF_MEMORY;
}

/* Empties `layer` without allocating, so it cannot fail: a layer that could not be loaded never
 * keeps the previous project's keys. Takes ownership of `bound`. Listeners may destroy `s`. */
static void st_reset_layer_(LnvSettings *s, LnvSettingsLayer layer, bool read_only,
                            uint8_t save_mode, char *bound, size_t bound_len)
{
    const LnvAllocator *alloc = s->alloc;
    StLayer_ old = s->layers[layer];
    uint32_t i;
    memset(&s->layers[layer], 0, sizeof(s->layers[layer]));
    s->layers[layer].read_only = read_only;
    s->layers[layer].save_mode = save_mode;
    s->layers[layer].bound_path = bound;
    s->layers[layer].bound_path_len = bound_len;
    s->dispatch_depth++;
    for (i = 0u; i < old.count && !s->destroy_pending; ++i) {
        const StEntry_ *e = &old.entries[i];
        LnvSettingsLayer eff_layer = layer;
        if (!st_effective_changed_at_(s, layer, e->key, e->key_len)) continue;
        (void)st_effective_find_(s, e->key, e->key_len, &eff_layer);
        st_notify_key_(s, e->key, e->key_len, eff_layer);
    }
    s->dispatch_depth--;
    st_layer_destroy_(alloc, &old);
    if (s->dispatch_depth == 0u && s->destroy_pending) st_settings_free_now_(s);
}

/* ==== Filesystem, symlink resolution & atomic write ================================= */

/* In this file LNV_ERR_LIMIT_EXCEEDED says that the contents are too large. A path that is too long cannot be opened, that is all. */
static LnvResult st_path_result_(LnvResult r)
{
    return r == LNV_OK || r == LNV_ERR_INVALID_ARGUMENT || r == LNV_ERR_OUT_OF_MEMORY ? r : LNV_ERR_IO;
}

static LnvResult st_resolve_real_path_(const LnvAllocator *alloc, const char *path_utf8,
                                       char **out_real, bool *out_is_symlink)
{
    char real[LNV_FS_MAX_PATH_BYTES + 1u];
    const char *found = path_utf8;
    *out_real = NULL;
    *out_is_symlink = false;
    /* Windows can read some files with longer paths, so that is for the system to judge. Nothing is saved there. */
    if (strlen(path_utf8) <= LNV_FS_MAX_PATH_BYTES) {
        const LnvResult r = lnv_os_resolve_(path_utf8, lnv_os_system_path_, real, out_is_symlink);
        if (r != LNV_OK) return st_path_result_(r);
        found = real;
    }
    *out_real = st_dup_bytes_(alloc, found, strlen(found));
    return *out_real != NULL ? LNV_OK : LNV_ERR_OUT_OF_MEMORY;
}

typedef struct StFileStamp_ {
    bool valid;
    uint64_t size;
    int64_t mtime_sec;
    int64_t mtime_nsec;
    uint64_t vol;
    uint64_t id_lo;
    uint64_t id_hi;
} StFileStamp_;

static bool st_stamp_same_time_(const StFileStamp_ *a, const StFileStamp_ *b)
{
    return a->valid && b->valid && a->size == b->size &&
           a->mtime_sec == b->mtime_sec && a->mtime_nsec == b->mtime_nsec && a->vol == b->vol;
}

static bool st_stamp_same_(const StFileStamp_ *a, const StFileStamp_ *b)
{
    return st_stamp_same_time_(a, b) && a->id_lo == b->id_lo && a->id_hi == b->id_hi;
}

#if defined(_WIN32)
#define ST_WIN_OPEN_TRIES_ 4u

static void st_stamp_from_handle_(HANDLE h, StFileStamp_ *out)
{
    BY_HANDLE_FILE_INFORMATION bi;
    FILE_ID_INFO id;
    memset(out, 0, sizeof(*out));
    if (!GetFileInformationByHandle(h, &bi)) return;
    out->valid = true;
    out->size = ((uint64_t)bi.nFileSizeHigh << 32) | bi.nFileSizeLow;
    out->mtime_sec = (int64_t)(((uint64_t)bi.ftLastWriteTime.dwHighDateTime << 32) | bi.ftLastWriteTime.dwLowDateTime);
    out->mtime_nsec = 0;
    out->vol = bi.dwVolumeSerialNumber;
    out->id_lo = ((uint64_t)bi.nFileIndexHigh << 32) | bi.nFileIndexLow;
    if (GetFileInformationByHandleEx(h, FileIdInfo, &id, (DWORD)sizeof(id))) {
        uint64_t part[2];
        memcpy(part, &id.FileId, sizeof(part));
        if (!(part[0] == part[1] && (part[0] == 0u || part[0] == UINT64_MAX))) {
            out->vol = id.VolumeSerialNumber;
            out->id_lo = part[0];
            out->id_hi = part[1];
        }
    }
}

static void st_stat_stamp_(const char *real_path, StFileStamp_ *out)
{
    LnvOsPath_ os;
    HANDLE h;
    memset(out, 0, sizeof(*out));
    if (lnv_os_path_system_(lnv_default_allocator(), real_path, false, &os) != LNV_OK) return;
    h = CreateFileW(os.text, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    lnv_os_path_free_(&os);
    if (h == INVALID_HANDLE_VALUE) return;
    if (GetFileType(h) == FILE_TYPE_DISK) st_stamp_from_handle_(h, out);
    CloseHandle(h);
}

/* To read it. While another program, or another instance of this one, puts a new file in the place of the old one, Windows can say for
 * a moment that there is none, or that nobody may open it (KI-2146). Whoever believes that saves without what is in the file. */
static LnvResult st_win_open_(const LnvAllocator *alloc, const char *path, HANDLE *out, DWORD *out_error)
{
    LnvOsPath_ os;
    LnvResult r = st_path_result_(lnv_os_path_system_(alloc, path, false, &os));
    DWORD error = 0u;
    uint32_t i;
    *out = INVALID_HANDLE_VALUE;
    for (i = 0u; i < ST_WIN_OPEN_TRIES_ && r == LNV_OK && *out == INVALID_HANDLE_VALUE; ++i) {
        /* First only to let others run: when the program starts for the first time there is no file, and this waits for nothing. */
        if (i > 0u) lnv_sleep_ns(i + 1u < ST_WIN_OPEN_TRIES_ ? 0 : LNV_NS_PER_MS);      /* Sleep(1) can take 16 ms */
        *out = CreateFileW(os.text, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, NULL);
        if (*out != INVALID_HANDLE_VALUE && GetFileType(*out) != FILE_TYPE_DISK) {
            CloseHandle(*out);
            *out = INVALID_HANDLE_VALUE;
            error = ERROR_INVALID_FUNCTION;
            break;
        }
        error = *out == INVALID_HANDLE_VALUE ? GetLastError() : 0u;
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_ACCESS_DENIED && error != ERROR_SHARING_VIOLATION) break;
    }
    if (r == LNV_OK && *out == INVALID_HANDLE_VALUE) r = LNV_ERR_IO;
    *out_error = error;
    lnv_os_path_free_(&os);
    return r;
}

/* Whether a file that is too large to be read is of a newer version. Scans at most
 * LNV_SETTINGS_MAX_JSON_BYTES; after an error or unclear cap nobody knows, so it must not be touched. */
static LnvResult st_probe_future_version_file_(const LnvAllocator *alloc, const char *path_utf8,
                                               bool *out_future, uint32_t *out_ver, StFileStamp_ *out_stamp)
{
    HANDLE h;
    DWORD err;
    char buf[4096];
    StVerProbe_ vp;
    size_t scanned = 0u;
    bool eof = false;
    LnvResult r = st_win_open_(alloc, path_utf8, &h, &err);
    *out_future = false;
    if (out_stamp != NULL) memset(out_stamp, 0, sizeof(*out_stamp));
    if (r != LNV_OK) return r;
    if (out_stamp != NULL) st_stamp_from_handle_(h, out_stamp);
    st_vp_init_(&vp);
    while (vp.st != ST_VP_DONE_ && vp.st != ST_VP_STOP_ && scanned < LNV_SETTINGS_MAX_JSON_BYTES) {
        size_t want = (size_t)LNV_SETTINGS_MAX_JSON_BYTES - scanned;
        DWORD rd = 0u;
        if (want > sizeof(buf)) want = sizeof(buf);
        if (!ReadFile(h, buf, (DWORD)want, &rd, NULL)) {
            r = LNV_ERR_IO;
            break;
        }
        if (rd == 0u) {
            eof = true;
            break;
        }
        scanned += (size_t)rd;
        st_vp_feed_(&vp, buf, (size_t)rd);
    }
    CloseHandle(h);
    if (r != LNV_OK) return r;
    return st_vp_finish_file_(&vp, eof, out_future, out_ver);
}

static LnvResult st_read_file_bounded_(const LnvAllocator *alloc, const char *path_utf8,
                                       char **out_data, size_t *out_len, size_t *out_alloc_len,
                                       bool *out_missing, StFileStamp_ *out_stamp)
{
    HANDLE h;
    DWORD err = 0u;
    LARGE_INTEGER fsz;
    char *buf = NULL;
    size_t total = 0u;
    LnvResult r;

    *out_data = NULL;
    *out_len = 0u;
    *out_alloc_len = 0u;
    *out_missing = false;
    if (out_stamp != NULL) memset(out_stamp, 0, sizeof(*out_stamp));
    r = st_win_open_(alloc, path_utf8, &h, &err);
    if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
        *out_missing = true;
        return LNV_OK;
    }
    if (r != LNV_OK) return r;
    if (out_stamp != NULL) st_stamp_from_handle_(h, out_stamp);
    if (!GetFileSizeEx(h, &fsz) || fsz.QuadPart < 0) {
        CloseHandle(h);
        return LNV_ERR_IO;
    }
    if (fsz.QuadPart > (LONGLONG)LNV_SETTINGS_MAX_JSON_BYTES) {
        CloseHandle(h);
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    total = (size_t)fsz.QuadPart;
    buf = (char *)lnv_alloc(alloc, total + 1u, 1u);
    if (buf == NULL) {
        CloseHandle(h);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    {
        size_t got = 0u;
        while (got < total) {
            DWORD chunk = (DWORD)((total - got) > 65536u ? 65536u : (total - got));
            DWORD rd = 0u;
            if (!ReadFile(h, buf + got, chunk, &rd, NULL)) {
                st_free_bytes_(alloc, buf, total);
                CloseHandle(h);
                return LNV_ERR_IO;
            }
            if (rd == 0u) break;
            got += (size_t)rd;
        }
        CloseHandle(h);
        buf[got] = '\0';
        *out_data = buf;
        *out_len = got;
        *out_alloc_len = total;
        return LNV_OK;
    }
}

#else /* POSIX */

static void st_stamp_from_stat_(const struct stat *st, StFileStamp_ *out)
{
    memset(out, 0, sizeof(*out));
    out->valid = true;
    out->size = (uint64_t)st->st_size;
#if defined(__APPLE__)
    out->mtime_sec = (int64_t)st->st_mtimespec.tv_sec;
    out->mtime_nsec = (int64_t)st->st_mtimespec.tv_nsec;
#else
    out->mtime_sec = (int64_t)st->st_mtim.tv_sec;
    out->mtime_nsec = (int64_t)st->st_mtim.tv_nsec;
#endif
    out->vol = (uint64_t)st->st_dev;
    out->id_lo = (uint64_t)st->st_ino;
}

static void st_stat_stamp_(const char *real_path, StFileStamp_ *out)
{
    struct stat st;
    memset(out, 0, sizeof(*out));
    if (stat(real_path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size >= 0) {
        st_stamp_from_stat_(&st, out);
    }
}

/* Opens a regular file without blocking on FIFOs or acquiring a controlling terminal. */
static LnvResult st_posix_open_reg_(const char *path_utf8, int *out_fd, struct stat *out_st,
                                    bool *out_missing)
{
    int fd;
    struct stat st;
    *out_fd = -1;
    if (out_missing != NULL) *out_missing = false;
    do {
        fd = open(path_utf8, O_RDONLY | O_NONBLOCK | O_NOCTTY | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        if (out_missing != NULL && errno == ENOENT) {
            *out_missing = true;
            return LNV_OK;
        }
        return LNV_ERR_IO;
    }
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
        close(fd);
        return LNV_ERR_IO;
    }
    *out_fd = fd;
    if (out_st != NULL) *out_st = st;
    return LNV_OK;
}

/* Whether a file that is too large to be read is of a newer version. Scans at most
 * LNV_SETTINGS_MAX_JSON_BYTES; after an error or unclear cap nobody knows, so it must not be touched. */
static LnvResult st_probe_future_version_file_(const LnvAllocator *alloc, const char *path_utf8,
                                               bool *out_future, uint32_t *out_ver, StFileStamp_ *out_stamp)
{
    LnvResult r = LNV_OK;
    int fd = -1;
    struct stat st;
    char buf[4096];
    StVerProbe_ vp;
    size_t scanned = 0u;
    bool eof = false;
    LNV_UNUSED(alloc);
    *out_future = false;
    if (out_stamp != NULL) memset(out_stamp, 0, sizeof(*out_stamp));
    r = st_posix_open_reg_(path_utf8, &fd, &st, NULL);
    if (r != LNV_OK) return r;
    if (out_stamp != NULL) st_stamp_from_stat_(&st, out_stamp);
    st_vp_init_(&vp);
    while (vp.st != ST_VP_DONE_ && vp.st != ST_VP_STOP_ && scanned < LNV_SETTINGS_MAX_JSON_BYTES) {
        size_t want = (size_t)LNV_SETTINGS_MAX_JSON_BYTES - scanned;
        ssize_t rd;
        if (want > sizeof(buf)) want = sizeof(buf);
        rd = read(fd, buf, want);
        if (rd < 0) {
            if (errno == EINTR) continue;
            r = LNV_ERR_IO;
            break;
        }
        if (rd == 0) {
            eof = true;
            break;
        }
        scanned += (size_t)rd;
        st_vp_feed_(&vp, buf, (size_t)rd);
    }
    close(fd);
    if (r != LNV_OK) return r;
    return st_vp_finish_file_(&vp, eof, out_future, out_ver);
}

static LnvResult st_read_file_bounded_(const LnvAllocator *alloc, const char *path_utf8,
                                       char **out_data, size_t *out_len, size_t *out_alloc_len,
                                       bool *out_missing, StFileStamp_ *out_stamp)
{
    int fd = -1;
    struct stat st;
    char *buf;
    size_t got = 0u;
    size_t alloc_sz;
    LnvResult r;

    *out_data = NULL;
    *out_len = 0u;
    *out_alloc_len = 0u;
    *out_missing = false;
    if (out_stamp != NULL) memset(out_stamp, 0, sizeof(*out_stamp));
    r = st_posix_open_reg_(path_utf8, &fd, &st, out_missing);
    if (r != LNV_OK || *out_missing) return r;
    if (out_stamp != NULL) st_stamp_from_stat_(&st, out_stamp);
    if ((uint64_t)st.st_size > (uint64_t)LNV_SETTINGS_MAX_JSON_BYTES) {
        close(fd);
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    alloc_sz = (size_t)st.st_size;
    buf = (char *)lnv_alloc(alloc, alloc_sz + 1u, 1u);
    if (buf == NULL) {
        close(fd);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    while (got < alloc_sz) {
        ssize_t rd = read(fd, buf + got, alloc_sz - got);
        if (rd < 0) {
            if (errno == EINTR) continue;
            st_free_bytes_(alloc, buf, alloc_sz);
            close(fd);
            return LNV_ERR_IO;
        }
        if (rd == 0) break;
        got += (size_t)rd;
    }
    close(fd);
    buf[got] = '\0';
    *out_data = buf;
    *out_len = got;
    *out_alloc_len = alloc_sz;
    return LNV_OK;
}

#endif

/* Replaces nothing (LNV_ERR_ALREADY_EXISTS). Neither path is longer than LNV_FS_MAX_PATH_BYTES, so nothing is allocated. */
static LnvResult st_move_(const char *from, const char *to)
{
#if defined(_WIN32)
    LnvOsPath_ a, b;
    uint32_t attempt;
    DWORD err = 0u;
    if (lnv_os_path_system_(lnv_default_allocator(), from, false, &a) != LNV_OK ||
        lnv_os_path_system_(lnv_default_allocator(), to, false, &b) != LNV_OK) return LNV_ERR_IO;
    /* A program that looks at new files, such as a virus scanner, is done soon. */
    for (attempt = 0u; attempt < 16u; ++attempt) {
        if (MoveFileExW(a.text, b.text, 0u)) return LNV_OK;
        err = GetLastError();
        if (err != ERROR_SHARING_VIOLATION && err != ERROR_ACCESS_DENIED) break;
        Sleep(5u);
    }
    return lnv_os_result_(err);
#else
    const int err = lnv_os_rename_new_(from, to);
    return err == 0 ? LNV_OK : lnv_os_result_((uint32_t)err);
#endif
}

/* Gives a broken file another name. It does not take that of one that was kept in the same second. */
static bool st_rename_corrupt_file_(const char *real_path, char *out_backup, size_t out_cap)
{
    int64_t sec = (int64_t)time(NULL);
    char backup[LNV_FS_MAX_PATH_BYTES + 1u];
    LnvResult r = LNV_ERR_ALREADY_EXISTS;
    int number;
    if (sec < 0) sec = 0;
    for (number = 1; number < 100 && r == LNV_ERR_ALREADY_EXISTS; ++number) {
        const int n = number == 1 ? snprintf(backup, sizeof(backup), "%s.corrupt.%lld", real_path, (long long)sec)
                                  : snprintf(backup, sizeof(backup), "%s.corrupt.%lld.%d", real_path, (long long)sec, number);
        if (n <= 0 || (size_t)n >= sizeof(backup)) return false;
        r = st_move_(real_path, backup);
    }
    if (r != LNV_OK) return false;
    st_copy_cstr_trunc_(out_backup, out_cap, backup);
    return true;
}

/* The new contents are on the disk before the broken file is renamed, so a full disk never loses it. `is_new`: there was no file. If
 * there is one now, it stays as it is, and the result is LNV_ERR_ALREADY_EXISTS. `expected`: if valid, re-checked right before
 * renaming (and before any .corrupt move) so concurrent saves re-merge instead of overwriting or backing up a newer file (KI-2147). */
static LnvResult st_write_file_(const char *real_path, const char *data, size_t len, bool backup_corrupt, bool is_new,
                                const StFileStamp_ *expected)
{
    LnvResult r;
    LnvFileSave_ save;
    char backup[LNV_FS_MAX_PATH_BYTES + 1u];
    const LnvOsChar_ *target;
#if defined(_WIN32)
    LnvOsPath_ os;
#endif
    if (strlen(real_path) > LNV_FS_MAX_PATH_BYTES) return LNV_ERR_IO;       /* there is no room for the name of the new file */
#if defined(_WIN32)
    if (lnv_os_path_system_(lnv_default_allocator(), real_path, true, &os) != LNV_OK) return LNV_ERR_IO;     /* allocates nothing */
    target = os.text;
#else
    target = real_path;
#endif
    backup[0] = '\0';
    if (lnv_file_save_begin_(&save, target, data, len, 0644u) != LNV_OK) return LNV_ERR_IO;
    if (expected != NULL && expected->valid) {
        StFileStamp_ now_stamp;
        bool same;
        st_stat_stamp_(real_path, &now_stamp);
        same = st_stamp_same_(expected, &now_stamp);
        if (!same && st_stamp_same_time_(expected, &now_stamp)) {
            /* Only the number is another one. Some volumes (over the network, of other systems) make up a new one each time
             * somebody asks: nothing could ever be saved there. */
            StFileStamp_ again;
            st_stat_stamp_(real_path, &again);
            same = st_stamp_same_time_(&now_stamp, &again) && !st_stamp_same_(&now_stamp, &again);
        }
        if (!same) {
            (void)lnv_file_save_end_(&save, NULL, false);
            return LNV_ERR_ALREADY_EXISTS;
        }
    }
    if (backup_corrupt && !st_rename_corrupt_file_(real_path, backup, sizeof(backup))) target = NULL;
    r = lnv_file_save_end_(&save, target, !is_new);
    if (r == LNV_OK || (is_new && r == LNV_ERR_ALREADY_EXISTS)) return r;
    /* Never leave the settings file missing: put the broken one back, unless somebody has saved a good one by now. */
    if (backup[0] != '\0') (void)st_move_(backup, real_path);
    return LNV_ERR_IO;
}

/* ==== Public API ==================================================================== */

LnvResult lnv_settings_create(LnvContext *ctx, const LnvSettingsDesc *desc,
                              LnvSettings **out_settings)
{
    const LnvAllocator *alloc;
    LnvSettings *s;
    uint32_t sv = 1u;
    LnvResult r;

    if (out_settings != NULL) *out_settings = NULL;
    if (ctx == NULL || out_settings == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(ctx);
    if (r != LNV_OK) return r;
    if (desc != NULL) {
        if (desc->size < (uint32_t)LNV_SIZE_THROUGH(LnvSettingsDesc, schema_version)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        sv = (desc->schema_version == 0u) ? 1u : desc->schema_version;
    }
    alloc = lnv_context_allocator(ctx);
    s = (LnvSettings *)lnv_alloc(alloc, sizeof(*s), LNV_ALIGNOF(LnvSettings));
    if (s == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(s, 0, sizeof(*s));
    s->ctx = ctx;
    s->alloc = alloc;
    s->schema_version = sv;
    if (desc != NULL) {
        if (LNV_DESC_HAS(desc, LnvSettingsDesc, migrate)) s->migrate = desc->migrate;
        if (LNV_DESC_HAS(desc, LnvSettingsDesc, migrate_user)) s->migrate_user = desc->migrate_user;
    }
    lnv_context_object_created(ctx);
    *out_settings = s;
    return LNV_OK;
}

void lnv_settings_destroy(LnvSettings *settings)
{
    if (settings == NULL) return;
    if (lnv_context_check_thread(settings->ctx) != LNV_OK) {
        LNV_ASSERT(false);
        return;
    }
    if (settings->dispatch_depth > 0u) {
        settings->destroy_pending = true;
        return;
    }
    st_settings_free_now_(settings);
}

LnvResult lnv_settings_set_bool(LnvSettings *s, LnvSettingsLayer layer, const char *key, bool v)
{
    StEntry_ e;
    memset(&e, 0, sizeof(e));
    e.type = LNV_SETTING_BOOL;
    e.v.b = v;
    return st_set_entry_(s, layer, key, &e);
}

LnvResult lnv_settings_set_i64(LnvSettings *s, LnvSettingsLayer layer, const char *key, int64_t v)
{
    StEntry_ e;
    memset(&e, 0, sizeof(e));
    e.type = LNV_SETTING_INT64;
    e.v.i64 = v;
    return st_set_entry_(s, layer, key, &e);
}

LnvResult lnv_settings_set_f64(LnvSettings *s, LnvSettingsLayer layer, const char *key, double v)
{
    StEntry_ e;
    if (!isfinite(v)) return LNV_ERR_INVALID_ARGUMENT;
    memset(&e, 0, sizeof(e));
    e.type = LNV_SETTING_DOUBLE;
    e.v.f64 = v;
    return st_set_entry_(s, layer, key, &e);
}

LnvResult lnv_settings_set_string(LnvSettings *s, LnvSettingsLayer layer, const char *key,
                                  const char *utf8)
{
    StEntry_ e;
    size_t slen;
    if (utf8 == NULL) return LNV_ERR_INVALID_ARGUMENT;
    slen = strlen(utf8);
    if (slen > LNV_SETTINGS_MAX_STRING_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    if (!lnv_utf8_validate(utf8, slen, NULL)) return LNV_ERR_INVALID_ARGUMENT;
    memset(&e, 0, sizeof(e));
    e.type = LNV_SETTING_STRING;
    e.v.str.data = st_borrowed_ptr_(utf8);
    e.v.str.len = slen;
    return st_set_entry_(s, layer, key, &e);
}

LnvResult lnv_settings_set_string_array(LnvSettings *s, LnvSettingsLayer layer, const char *key,
                                        const char *const *items, uint32_t count)
{
    const LnvAllocator *alloc;
    StEntry_ e;
    StStr_ *arr = NULL;
    size_t bytes = 0u;
    uint32_t i;
    LnvResult r;

    if (s == NULL || layer >= ST_LAYER_COUNT_ || !st_validate_key_(key, NULL)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    r = lnv_context_check_thread(s->ctx);
    if (r != LNV_OK) return r;
    if (s->destroy_pending) return LNV_ERR_STALE_HANDLE;
    if (count > LNV_SETTINGS_MAX_ARRAY_ITEMS) return LNV_ERR_LIMIT_EXCEEDED;
    if (count > 0u && items == NULL) return LNV_ERR_INVALID_ARGUMENT;
    /* Capture allocator before st_set_entry_ because a listener may destroy s. */
    alloc = s->alloc;
    memset(&e, 0, sizeof(e));
    e.type = LNV_SETTING_STRING_ARRAY;
    if (count > 0u) {
        if (lnv_mul_overflow_size((size_t)count, sizeof(StStr_), &bytes)) {
            return LNV_ERR_OVERFLOW;
        }
        arr = (StStr_ *)lnv_alloc(alloc, bytes, LNV_ALIGNOF(StStr_));
        if (arr == NULL) return LNV_ERR_OUT_OF_MEMORY;
        for (i = 0u; i < count; ++i) {
            size_t slen;
            if (items[i] == NULL) {
                lnv_free(alloc, arr, bytes, LNV_ALIGNOF(StStr_));
                return LNV_ERR_INVALID_ARGUMENT;
            }
            slen = strlen(items[i]);
            if (slen > LNV_SETTINGS_MAX_STRING_BYTES) {
                lnv_free(alloc, arr, bytes, LNV_ALIGNOF(StStr_));
                return LNV_ERR_LIMIT_EXCEEDED;
            }
            if (!lnv_utf8_validate(items[i], slen, NULL)) {
                lnv_free(alloc, arr, bytes, LNV_ALIGNOF(StStr_));
                return LNV_ERR_INVALID_ARGUMENT;
            }
            arr[i].data = st_borrowed_ptr_(items[i]);
            arr[i].len = slen;
        }
        e.v.arr.items = arr;
        e.v.arr.count = count;
    }
    r = st_set_entry_(s, layer, key, &e);
    if (arr != NULL) lnv_free(alloc, arr, bytes, LNV_ALIGNOF(StStr_));
    return r;
}

LnvResult lnv_settings_unset(LnvSettings *s, LnvSettingsLayer layer, const char *key)
{
    size_t key_len = 0u;
    bool removed;
    bool notify;
    bool track_dirty;
    uint32_t dirty_idx = 0u;
    LnvResult r;
    if (s == NULL || layer >= ST_LAYER_COUNT_ || !st_validate_key_(key, &key_len)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    r = lnv_context_check_thread(s->ctx);
    if (r != LNV_OK) return r;
    if (s->destroy_pending) return LNV_ERR_STALE_HANDLE;

    track_dirty = (layer != LNV_SETTINGS_LAYER_DEFAULT);
    if (track_dirty) {
        r = st_layer_prepare_dirty_(s->alloc, &s->layers[layer], key, key_len, &dirty_idx);
        if (r != LNV_OK) return r;
    }
    notify = st_effective_changed_at_(s, layer, key, key_len);
    removed = st_layer_remove_(s->alloc, &s->layers[layer], key, key_len);
    if (track_dirty) {
        st_layer_commit_dirty_(&s->layers[layer], dirty_idx, true);
    }
    if (removed && notify && !(s->in_load_migrate && st_key_in_migrate_list_(s, key, key_len))) {
        LnvSettingsLayer eff_layer = LNV_SETTINGS_LAYER_DEFAULT;
        (void)st_effective_find_(s, key, key_len, &eff_layer);
        st_notify_key_(s, key, key_len, eff_layer);
    }
    return LNV_OK;
}

LnvResult lnv_settings_clear_layer(LnvSettings *s, LnvSettingsLayer layer)
{
    char *bound;
    LnvResult r;
    if (s == NULL || layer >= ST_LAYER_COUNT_) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(s->ctx);
    if (r != LNV_OK) return r;
    if (s->destroy_pending) return LNV_ERR_STALE_HANDLE;
    /* The binding stays, so a later export to another file does not end the pending replacement. */
    bound = s->layers[layer].bound_path;
    s->layers[layer].bound_path = NULL;
    st_reset_layer_(s, layer, false, ST_SAVE_REPLACE_, bound, s->layers[layer].bound_path_len);
    return LNV_OK;
}

LnvSettingType lnv_settings_get_type(const LnvSettings *s, const char *key,
                                     LnvSettingsLayer *out_origin)
{
    size_t key_len = 0u;
    const StEntry_ *e;
    if (s == NULL || lnv_context_check_thread(s->ctx) != LNV_OK || !st_validate_key_(key, &key_len)) {
        return LNV_SETTING_NONE;
    }
    e = st_effective_find_(s, key, key_len, out_origin);
    return (e != NULL) ? e->type : LNV_SETTING_NONE;
}

LnvResult lnv_settings_get_bool(const LnvSettings *s, const char *key, bool *out_v)
{
    size_t key_len = 0u;
    const StEntry_ *e;
    LnvResult r;
    if (s == NULL || out_v == NULL || !st_validate_key_(key, &key_len)) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(s->ctx);
    if (r != LNV_OK) return r;
    e = st_effective_find_(s, key, key_len, NULL);
    if (e == NULL) return LNV_ERR_NOT_FOUND;
    if (e->type != LNV_SETTING_BOOL) return LNV_ERR_INVALID_DATA;
    *out_v = e->v.b;
    return LNV_OK;
}

LnvResult lnv_settings_get_i64(const LnvSettings *s, const char *key, int64_t *out_v)
{
    size_t key_len = 0u;
    const StEntry_ *e;
    LnvResult r;
    if (s == NULL || out_v == NULL || !st_validate_key_(key, &key_len)) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(s->ctx);
    if (r != LNV_OK) return r;
    e = st_effective_find_(s, key, key_len, NULL);
    if (e == NULL) return LNV_ERR_NOT_FOUND;
    if (e->type != LNV_SETTING_INT64) return LNV_ERR_INVALID_DATA;
    *out_v = e->v.i64;
    return LNV_OK;
}

LnvResult lnv_settings_get_f64(const LnvSettings *s, const char *key, double *out_v)
{
    size_t key_len = 0u;
    const StEntry_ *e;
    LnvResult r;
    if (s == NULL || out_v == NULL || !st_validate_key_(key, &key_len)) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(s->ctx);
    if (r != LNV_OK) return r;
    e = st_effective_find_(s, key, key_len, NULL);
    if (e == NULL) return LNV_ERR_NOT_FOUND;
    if (e->type == LNV_SETTING_DOUBLE) {
        *out_v = e->v.f64;
        return LNV_OK;
    }
    if (e->type == LNV_SETTING_INT64) {
        *out_v = (double)e->v.i64;
        return LNV_OK;
    }
    return LNV_ERR_INVALID_DATA;
}

LnvResult lnv_settings_get_string(const LnvSettings *s, const char *key,
                                  char *out_buf, size_t cap, size_t *out_len)
{
    size_t key_len = 0u;
    const StEntry_ *e;
    LnvResult r;
    if (out_len != NULL) *out_len = 0u;
    if (out_buf != NULL && cap > 0u) out_buf[0] = '\0';
    if (s == NULL || !st_validate_key_(key, &key_len)) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(s->ctx);
    if (r != LNV_OK) return r;
    e = st_effective_find_(s, key, key_len, NULL);
    if (e == NULL) return LNV_ERR_NOT_FOUND;
    if (e->type != LNV_SETTING_STRING) return LNV_ERR_INVALID_DATA;
    return st_copy_truncated_(e->v.str.data, e->v.str.len, out_buf, cap, out_len);
}

LnvResult lnv_settings_get_string_array_count(const LnvSettings *s, const char *key,
                                              uint32_t *out_count)
{
    size_t key_len = 0u;
    const StEntry_ *e;
    LnvResult r;
    if (s == NULL || out_count == NULL || !st_validate_key_(key, &key_len)) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(s->ctx);
    if (r != LNV_OK) return r;
    e = st_effective_find_(s, key, key_len, NULL);
    if (e == NULL) return LNV_ERR_NOT_FOUND;
    if (e->type != LNV_SETTING_STRING_ARRAY) return LNV_ERR_INVALID_DATA;
    *out_count = e->v.arr.count;
    return LNV_OK;
}

LnvResult lnv_settings_get_string_array_item(const LnvSettings *s, const char *key, uint32_t index,
                                             char *out_buf, size_t cap, size_t *out_len)
{
    size_t key_len = 0u;
    const StEntry_ *e;
    LnvResult r;
    if (out_len != NULL) *out_len = 0u;
    if (out_buf != NULL && cap > 0u) out_buf[0] = '\0';
    if (s == NULL || !st_validate_key_(key, &key_len)) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(s->ctx);
    if (r != LNV_OK) return r;
    e = st_effective_find_(s, key, key_len, NULL);
    if (e == NULL) return LNV_ERR_NOT_FOUND;
    if (e->type != LNV_SETTING_STRING_ARRAY) return LNV_ERR_INVALID_DATA;
    if (index >= e->v.arr.count) return LNV_ERR_NOT_FOUND;
    return st_copy_truncated_(e->v.arr.items[index].data, e->v.arr.items[index].len,
                              out_buf, cap, out_len);
}

LnvResult lnv_settings_load_json(LnvSettings *s, LnvSettingsLayer layer,
                                 const char *json, size_t len, LnvSettingsLoadReport *out_report)
{
    const LnvAllocator *alloc;
    LnvSettingsLoadReport rep = lnv_settings_load_report_default();
    StLayer_ parsed;
    bool swapped = false;
    LnvResult r, sr;

    if (out_report != NULL && out_report->size < (uint32_t)sizeof(uint32_t)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    st_write_report_(out_report, &rep);
    if (s == NULL || (layer != LNV_SETTINGS_LAYER_USER && layer != LNV_SETTINGS_LAYER_WORKSPACE)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    r = lnv_context_check_thread(s->ctx);
    if (r != LNV_OK) return r;
    if (s->destroy_pending) return LNV_ERR_STALE_HANDLE;

    alloc = s->alloc;
    memset(&parsed, 0, sizeof(parsed));
    r = st_parse_json_to_layer_(alloc, json, len, &parsed, &rep);
    if (r != LNV_OK) {
        /* Failed load_json changes nothing in the layer. */
        rep.fell_back_to_defaults = false;
        if (r == LNV_ERR_UNSUPPORTED) rep.read_only = false;
        st_write_report_(out_report, &rep);
        return r;
    }
    sr = st_collect_and_swap_layer_(s, layer, &parsed, ST_SAVE_REPLACE_, &s->layers[layer].bound_path,
                                    s->layers[layer].bound_path_len, &swapped);
    if (!swapped) {
        st_layer_destroy_(alloc, &parsed);
    } else if (sr != LNV_OK) {
        rep.read_only = true;
    }
    st_write_report_(out_report, &rep);
    return sr;
}

LnvResult lnv_settings_save_json(const LnvSettings *s, LnvSettingsLayer layer, LnvStrBuf *out_json)
{
    LnvResult r;
    if (s == NULL || out_json == NULL ||
        (layer != LNV_SETTINGS_LAYER_USER && layer != LNV_SETTINGS_LAYER_WORKSPACE)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    r = lnv_context_check_thread(s->ctx);
    if (r != LNV_OK) return r;
    return st_serialize_layer_(&s->layers[layer], s->schema_version, out_json);
}

LnvResult lnv_settings_load_file(LnvSettings *s, LnvSettingsLayer layer,
                                 const char *path_utf8, LnvSettingsLoadReport *out_report)
{
    const LnvAllocator *alloc;
    LnvSettingsLoadReport rep = lnv_settings_load_report_default();
    char *real_path = NULL;
    bool is_symlink = false;
    bool same_path = false;
    char *bound = NULL;
    size_t path_len = 0u;
    char *data = NULL;
    size_t data_len = 0u;
    size_t data_alloc_len = 0u;
    bool missing = false;
    StLayer_ parsed;
    bool swapped = false;
    LnvResult r = LNV_OK;

    if (out_report != NULL && out_report->size < (uint32_t)sizeof(uint32_t)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    st_write_report_(out_report, &rep);
    if (s == NULL || path_utf8 == NULL || path_utf8[0] == '\0' ||
        (layer != LNV_SETTINGS_LAYER_USER && layer != LNV_SETTINGS_LAYER_WORKSPACE)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    r = lnv_context_check_thread(s->ctx);
    if (r != LNV_OK) return r;
    if (s->destroy_pending) return LNV_ERR_STALE_HANDLE;

    /* Capture allocator upfront because migrate/listener callbacks may destroy s. */
    alloc = s->alloc;
    same_path = (s->layers[layer].bound_path != NULL &&
                 strcmp(s->layers[layer].bound_path, path_utf8) == 0);
    memset(&parsed, 0, sizeof(parsed));
    path_len = strlen(path_utf8);
    bound = st_dup_bytes_(alloc, path_utf8, path_len);

    r = (bound != NULL) ? st_resolve_real_path_(alloc, path_utf8, &real_path, &is_symlink)
                        : LNV_ERR_OUT_OF_MEMORY;
    if (r == LNV_OK) {
        r = st_read_file_bounded_(alloc, real_path, &data, &data_len, &data_alloc_len, &missing, NULL);
    }
    if (r == LNV_ERR_LIMIT_EXCEEDED) {
        uint32_t future_ver = 0u;
        bool future = false;
        /* Probe >1 MiB files before treating them as corrupt. */
        r = st_probe_future_version_file_(alloc, real_path, &future, &future_ver, NULL);
        if (r != LNV_OK) {
            /* not read, as if it could not be opened the first time */
        } else if (future) {
            rep.loaded_format_version = future_ver;
            rep.newer_version = true;
            st_copy_cstr_trunc_(rep.diagnostic, sizeof(rep.diagnostic), "newer settings format version");
            r = LNV_ERR_UNSUPPORTED;
        } else {
            rep.corrupt = true;
            st_copy_cstr_trunc_(rep.diagnostic, sizeof(rep.diagnostic), "file exceeds 1 MiB limit");
            r = LNV_ERR_INVALID_DATA;
        }
    } else if (r == LNV_OK && !missing) {
        r = st_parse_json_to_layer_(alloc, data, data_len, &parsed, &rep);
    }

    if (r == LNV_OK && !missing) {
        r = st_collect_and_swap_layer_(s, layer, &parsed, ST_SAVE_CHANGES_, &bound, path_len, &swapped);
    }
    if (swapped) {
        rep.read_only = (r != LNV_OK); /* the migrate callback failed */
    } else if (missing || r == LNV_ERR_UNSUPPORTED || r == LNV_ERR_INVALID_DATA) {
        /* The file has nothing to offer. Broken link targets and newer files are never touched. */
        rep.file_missing = missing;
        rep.fell_back_to_defaults = !missing;
        rep.read_only = !missing && (r == LNV_ERR_UNSUPPORTED || is_symlink);
        if (r == LNV_ERR_INVALID_DATA && !is_symlink) {
            (void)st_rename_corrupt_file_(real_path, rep.backup_path, sizeof(rep.backup_path));
        }
        st_reset_layer_(s, layer, rep.read_only, ST_SAVE_CHANGES_, bound, path_len);
        bound = NULL;
    } else if (!same_path) {
        /* Not read: the previous project's keys must not reach the new file. */
        rep.fell_back_to_defaults = true;
        st_reset_layer_(s, layer, false, ST_SAVE_CHANGES_, bound, path_len);
        bound = NULL;
    } else if (s->layers[layer].save_mode == ST_SAVE_REPLACE_) {
        /* The unread file may hold keys this layer has never seen: merge instead of replacing. */
        s->layers[layer].save_mode = ST_SAVE_ALL_KEYS_;
    }

    st_layer_destroy_(alloc, &parsed);
    st_free_bytes_(alloc, bound, path_len);
    if (data != NULL) st_free_bytes_(alloc, data, data_alloc_len);
    if (real_path != NULL) st_free_bytes_(alloc, real_path, strlen(real_path));
    st_write_report_(out_report, &rep);
    return r;
}

LnvResult lnv_settings_save_file(LnvSettings *s, LnvSettingsLayer layer, const char *path_utf8)
{
    const LnvAllocator *alloc;
    char *real_path = NULL;
    char *new_bound = NULL;
    size_t path_len = 0u;
    bool same_bound = false;
    bool is_symlink = false;
    char *disk_data = NULL;
    size_t disk_len = 0u;
    size_t disk_alloc_len = 0u;
    bool missing = false;
    StLayer_ merged;
    LnvSettingsLoadReport disk_rep = lnv_settings_load_report_default();
    LnvStrBuf sb;
    uint32_t i;
    uint32_t merged_sv = 0u;
    LnvResult r;
    bool merged_active = false;
    bool all_keys = false;
    bool keeps_state = false;
    bool need_corrupt_backup = false;
    StFileStamp_ disk_stamp;
    uint32_t reads = 0u;

    if (s == NULL || path_utf8 == NULL || path_utf8[0] == '\0' ||
        (layer != LNV_SETTINGS_LAYER_USER && layer != LNV_SETTINGS_LAYER_WORKSPACE)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    r = lnv_context_check_thread(s->ctx);
    if (r != LNV_OK) return r;
    if (s->destroy_pending) return LNV_ERR_STALE_HANDLE;
    if (s->in_load_migrate || s->layers[layer].read_only) {
        return LNV_ERR_PRECONDITION;
    }

    alloc = s->alloc;
    path_len = strlen(path_utf8);
    /* Compare caller-passed strings verbatim so path spelling differences never drop disk keys. */
    same_bound = (s->layers[layer].bound_path != NULL &&
                  strcmp(s->layers[layer].bound_path, path_utf8) == 0);
    all_keys = !same_bound || s->layers[layer].save_mode == ST_SAVE_ALL_KEYS_;
    /* Saving to another file is an export: the bound file still needs these changes. */
    keeps_state = !same_bound && s->layers[layer].bound_path != NULL;
    if (s->layers[layer].bound_path == NULL) {
        /* Pre-allocate bound path copy before touching disk so post-write state cannot desync on OOM. */
        new_bound = st_dup_bytes_(alloc, path_utf8, path_len);
        if (new_bound == NULL) return LNV_ERR_OUT_OF_MEMORY;
    }

    r = st_resolve_real_path_(alloc, path_utf8, &real_path, &is_symlink);
    if (r != LNV_OK) {
        st_free_bytes_(alloc, new_bound, path_len);
        return r;
    }

read_again:
    memset(&merged, 0, sizeof(merged));
    disk_rep = lnv_settings_load_report_default();
    memset(&disk_stamp, 0, sizeof(disk_stamp));
    merged_active = false;
    merged_sv = 0u;
    need_corrupt_backup = false;
    missing = false;
    r = st_read_file_bounded_(alloc, real_path, &disk_data, &disk_len, &disk_alloc_len, &missing, &disk_stamp);
    if (r == LNV_ERR_LIMIT_EXCEEDED) {
        /* Never overwrite a >1 MiB future-version file or corrupt symlink; do not alter layer state. */
        bool future = false;
        r = st_probe_future_version_file_(alloc, real_path, &future, NULL, &disk_stamp);
        if (r == LNV_OK && (future || is_symlink)) r = LNV_ERR_PRECONDITION;
        if (r != LNV_OK) goto fail;
        need_corrupt_backup = true;
    } else if (r != LNV_OK) {
        goto fail;
    } else if (missing) {
        if (is_symlink && layer == LNV_SETTINGS_LAYER_WORKSPACE) {
            r = LNV_ERR_PRECONDITION;
            goto fail;
        }
    } else {
        LnvResult pr = st_parse_json_to_layer_(alloc, disk_data, disk_len, &merged, &disk_rep);
        st_free_bytes_(alloc, disk_data, disk_alloc_len);
        disk_data = NULL;
        disk_alloc_len = 0u;
        if (pr == LNV_ERR_UNSUPPORTED) {
            /* A rejected save to a future-version file must not lock or modify the in-memory layer. */
            r = LNV_ERR_PRECONDITION;
            goto fail;
        }
        if (pr == LNV_ERR_OUT_OF_MEMORY) {
            r = LNV_ERR_OUT_OF_MEMORY;
            goto fail;
        }
        if (pr == LNV_ERR_INVALID_DATA) {
            st_layer_destroy_(alloc, &merged);
            if (is_symlink) {
                r = LNV_ERR_PRECONDITION;
                goto fail;
            }
            need_corrupt_backup = true;
        } else if (pr == LNV_OK) {
            /* Whole-layer replacement applies only to the bound path (or first save when unbound);
             * exports to another file always merge so existing keys there are preserved. */
            if (s->layers[layer].save_mode != ST_SAVE_REPLACE_ || keeps_state) {
                merged_active = true;
            } else {
                st_layer_destroy_(alloc, &merged);
            }
        } else {
            r = pr;
            goto fail;
        }
    }

    if (merged_active) {
        if (s->layers[layer].loaded_schema_version > merged.loaded_schema_version) {
            merged.loaded_schema_version = s->layers[layer].loaded_schema_version;
        }
        merged_sv = merged.loaded_schema_version;
        /* Removed keys go from any file; values: every key, or only the changed ones. */
        for (i = 0u; i < s->layers[layer].dirty_count; ++i) {
            const StDirty_ *d = &s->layers[layer].dirty[i];
            int32_t idx = st_layer_find_idx_(&s->layers[layer], d->key, d->key_len);
            if (d->tombstone) {
                (void)st_layer_remove_(alloc, &merged, d->key, d->key_len);
            } else if (!all_keys && idx >= 0) {
                r = st_layer_upsert_raw_(alloc, &merged, d->key, d->key_len,
                                         &s->layers[layer].entries[idx]);
                if (r != LNV_OK) goto fail;
            }
        }
        for (i = 0u; all_keys && i < s->layers[layer].count; ++i) {
            const StEntry_ *e = &s->layers[layer].entries[i];
            r = st_layer_upsert_raw_(alloc, &merged, e->key, e->key_len, e);
            if (r != LNV_OK) goto fail;
        }
    }

    lnv_strbuf_init(&sb, alloc);
    r = st_serialize_layer_(merged_active ? &merged : &s->layers[layer], s->schema_version, &sb);
    st_layer_destroy_(alloc, &merged);
    if (r != LNV_OK) {
        /* Preserve dirty set, save mode, and disk file on size limit / OOM. */
        lnv_strbuf_destroy(&sb);
        goto fail;
    }

    r = st_write_file_(real_path, lnv_strbuf_cstr(&sb), sb.len, need_corrupt_backup, missing, &disk_stamp);
    lnv_strbuf_destroy(&sb);
    if (r == LNV_ERR_ALREADY_EXISTS) {
        /* Another program saved or replaced the file while we merged/wrote (KI-2146, KI-2147). */
        if (++reads < 8u) goto read_again;
        r = LNV_ERR_IO;
    }
    if (r == LNV_OK && !keeps_state) {
        if (merged_active && merged_sv > s->layers[layer].loaded_schema_version) {
            s->layers[layer].loaded_schema_version = merged_sv;
        }
        st_layer_clear_dirty_(alloc, &s->layers[layer]);
        s->layers[layer].save_mode = ST_SAVE_CHANGES_;
        if (new_bound != NULL) {
            s->layers[layer].bound_path = new_bound;
            s->layers[layer].bound_path_len = path_len;
            new_bound = NULL;
        }
    }

fail:
    if (disk_data != NULL) st_free_bytes_(alloc, disk_data, disk_alloc_len);
    st_layer_destroy_(alloc, &merged);
    if (real_path != NULL) st_free_bytes_(alloc, real_path, strlen(real_path));
    if (new_bound != NULL) st_free_bytes_(alloc, new_bound, path_len);
    return r;
}

LnvResult lnv_settings_add_listener(LnvSettings *s, const char *key_prefix,
                                    LnvSettingsListenerFn fn, void *user,
                                    LnvSettingsListenerId *out_id)
{
    size_t plen = 0u;
    uint32_t i;
    LnvResult r;
    if (out_id != NULL) *out_id = 0u;
    if (s == NULL || fn == NULL || out_id == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(s->ctx);
    if (r != LNV_OK) return r;
    if (s->destroy_pending) return LNV_ERR_STALE_HANDLE;
    if (key_prefix != NULL && key_prefix[0] != '\0') {
        if (!st_validate_key_(key_prefix, &plen)) return LNV_ERR_INVALID_ARGUMENT;
    }
    for (i = 0u; i < LNV_SETTINGS_MAX_LISTENERS; ++i) {
        if (s->listeners[i].id == 0u) {
            char *pcopy = NULL;
            if (plen > 0u) {
                pcopy = st_dup_bytes_(s->alloc, key_prefix, plen);
                if (pcopy == NULL) return LNV_ERR_OUT_OF_MEMORY;
            }
            s->next_listener_id++;
            s->listeners[i].id = s->next_listener_id;
            s->listeners[i].prefix = pcopy;
            s->listeners[i].prefix_len = plen;
            s->listeners[i].fn = fn;
            s->listeners[i].user = user;
            *out_id = s->listeners[i].id;
            return LNV_OK;
        }
    }
    return LNV_ERR_LIMIT_EXCEEDED;
}

void lnv_settings_remove_listener(LnvSettings *s, LnvSettingsListenerId id)
{
    uint32_t i;
    if (s == NULL || id == 0u) return;
    if (lnv_context_check_thread(s->ctx) != LNV_OK) return;
    for (i = 0u; i < LNV_SETTINGS_MAX_LISTENERS; ++i) {
        if (s->listeners[i].id == id) {
            st_free_bytes_(s->alloc, s->listeners[i].prefix,
                           s->listeners[i].prefix_len);
            s->listeners[i].id = 0u;
            s->listeners[i].prefix = NULL;
            s->listeners[i].prefix_len = 0u;
            s->listeners[i].fn = NULL;
            s->listeners[i].user = NULL;
            return;
        }
    }
}
