/*
 * Lunivect Core - three-layer versioned atomic settings store (RFC-0028 §7).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core/settings.h"
#include "lunivect/core/atomic.h"
#include "lunivect/core/overflow.h"
#include "lunivect/core/time.h"
#include "core_json_internal.h"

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
#  include <winioctl.h>
#else
#  include <fcntl.h>
#  include <sys/stat.h>
#  include <sys/types.h>
#  include <unistd.h>
#endif

#define ST_LAYER_COUNT_       3u
#define ST_FORMAT_VERSION_    1u
#define ST_MAX_SYMLINK_HOPS_  32u
#define ST_JSON_MAX_DEPTH_    8u
#define ST_JSON_MAX_NODES_    (LNV_SETTINGS_MAX_KEYS * (LNV_SETTINGS_MAX_ARRAY_ITEMS + 1u) + 16u)
#define ST_JSON_MAX_ARENA_    (16u * 1024u * 1024u)
#define ST_MAX_PATH_BYTES_    4096u

static LnvAtomicU64 g_st_tmp_counter_ = {0u};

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
    bool replace_on_save;
    bool migrate_failed;
} StLayer_;

typedef struct StListener_ {
    LnvSettingsListenerId id;
    char *prefix;
    size_t prefix_len;
    LnvSettingsListenerFn fn;
    void *user;
} StListener_;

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
    char *const *migrate_keys;
    const size_t *migrate_lens;
    uint32_t migrate_key_count;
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

static uint64_t st_fnv1a_(const char *s, size_t len)
{
    uint64_t h = 14695981039346656037ULL;
    size_t i;
    for (i = 0u; i < len; ++i) {
        h ^= (uint64_t)(unsigned char)s[i];
        h *= 1099511628211ULL;
    }
    return h;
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

static void st_layer_set_bound_path_(const LnvAllocator *alloc, StLayer_ *L, const char *path)
{
    size_t len = (path != NULL) ? strlen(path) : 0u;
    char *copy = NULL;
    if (len > 0u) {
        copy = st_dup_bytes_(alloc, path, len);
        if (copy == NULL) return;
    }
    st_free_bytes_(alloc, L->bound_path, L->bound_path_len);
    L->bound_path = copy;
    L->bound_path_len = (copy != NULL) ? len : 0u;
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
    L->replace_on_save = false;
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
    uint32_t i;
    for (i = 0u; i < s->migrate_key_count; ++i) {
        if (s->migrate_lens[i] == key_len &&
            memcmp(s->migrate_keys[i], key, key_len) == 0) {
            return true;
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

    /* NB#6: setting an identical value in the same layer is a no-op (not dirty, no notify). */
    cur_idx = st_layer_find_idx_(&s->layers[layer], key, key_len);
    if (cur_idx >= 0 && st_entry_values_equal_(&s->layers[layer].entries[cur_idx], val_src)) {
        return LNV_OK;
    }
    changed = st_effective_changed_at_(s, layer, key, key_len);

    /* Blocker #6: pre-reserve dirty slot before mutating entries; DEFAULT never tracks dirty. */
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

static LnvResult st_write_f64_(LnvStrBuf *buf, double v)
{
    char tmp[64];
    size_t len = 0u;
    bool has_dot_or_exp = false;
    size_t i;
    LnvResult r;
    if (!isfinite(v)) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_format_f64(v, 17, tmp, sizeof(tmp), &len);
    if (r != LNV_OK) return r;
    for (i = 0u; i < len; ++i) {
        if (tmp[i] == '.' || tmp[i] == 'e' || tmp[i] == 'E') {
            has_dot_or_exp = true;
            break;
        }
    }
    r = lnv_strbuf_append(buf, lnv_str_make(tmp, len));
    if (r != LNV_OK) return r;
    if (!has_dot_or_exp) {
        r = lnv_strbuf_append_cstr(buf, ".0");
    }
    return r;
}

static LnvResult st_serialize_layer_(const StLayer_ *L, uint32_t app_schema_version, LnvStrBuf *out_json)
{
    uint32_t out_sv = L->migrate_failed
                          ? L->loaded_schema_version
                          : ((L->loaded_schema_version > app_schema_version)
                                 ? L->loaded_schema_version
                                 : app_schema_version);
    size_t start_len = out_json->len;
    uint32_t i;
    LnvResult r;
    if (out_sv == 0u) out_sv = 1u;
    r = lnv_strbuf_append_cstr(out_json, "{\"version\":");
    if (r != LNV_OK) goto fail;
    r = lnv_json_write_u64(out_json, ST_FORMAT_VERSION_);
    if (r != LNV_OK) goto fail;
    r = lnv_strbuf_append_cstr(out_json, ",\"schema_version\":");
    if (r != LNV_OK) goto fail;
    r = lnv_json_write_u64(out_json, out_sv);
    if (r != LNV_OK) goto fail;
    r = lnv_strbuf_append_cstr(out_json, ",\"values\":{");
    if (r != LNV_OK) goto fail;
    for (i = 0u; i < L->count; ++i) {
        const StEntry_ *e = &L->entries[i];
        if (i > 0u) {
            r = lnv_strbuf_append_cstr(out_json, ",");
            if (r != LNV_OK) goto fail;
        }
        r = lnv_json_write_str(out_json, e->key, e->key_len);
        if (r != LNV_OK) goto fail;
        r = lnv_strbuf_append_cstr(out_json, ":");
        if (r != LNV_OK) goto fail;
        switch (e->type) {
        case LNV_SETTING_BOOL:
            r = lnv_strbuf_append_cstr(out_json, e->v.b ? "true" : "false");
            break;
        case LNV_SETTING_INT64:
            r = lnv_json_write_i64(out_json, e->v.i64);
            break;
        case LNV_SETTING_DOUBLE:
            r = st_write_f64_(out_json, e->v.f64);
            break;
        case LNV_SETTING_STRING:
            r = lnv_json_write_str(out_json, e->v.str.data, e->v.str.len);
            break;
        case LNV_SETTING_STRING_ARRAY: {
            uint32_t j;
            r = lnv_strbuf_append_cstr(out_json, "[");
            if (r != LNV_OK) goto fail;
            for (j = 0u; j < e->v.arr.count; ++j) {
                if (j > 0u) {
                    r = lnv_strbuf_append_cstr(out_json, ",");
                    if (r != LNV_OK) goto fail;
                }
                r = lnv_json_write_str(out_json, e->v.arr.items[j].data, e->v.arr.items[j].len);
                if (r != LNV_OK) goto fail;
            }
            r = lnv_strbuf_append_cstr(out_json, "]");
            break;
        }
        default:
            r = LNV_ERR_INVALID_DATA;
            goto fail;
        }
        if (r != LNV_OK) goto fail;
        if (out_json->len - start_len > LNV_SETTINGS_MAX_JSON_BYTES) {
            r = LNV_ERR_LIMIT_EXCEEDED;
            goto fail;
        }
    }
    r = lnv_strbuf_append_cstr(out_json, "}}\n");
    if (r != LNV_OK) goto fail;
    if (out_json->len - start_len > LNV_SETTINGS_MAX_JSON_BYTES) {
        r = LNV_ERR_LIMIT_EXCEEDED;
        goto fail;
    }
    return LNV_OK;

fail:
    if (out_json->data != NULL && start_len < out_json->capacity) {
        out_json->len = start_len;
        out_json->data[start_len] = '\0';
    }
    return r;
}

typedef struct StKeySlot_ {
    const char *key;
    uint32_t key_len;
    bool used;
} StKeySlot_;

/* O(N) duplicate-key check for JSON objects up to LNV_SETTINGS_MAX_KEYS. */
static LnvResult st_obj_has_dup_keys_fast_(const LnvAllocator *alloc, const LnvJsonVal *obj,
                                           bool *out_dup)
{
    uint32_t cap = 16u;
    uint32_t mask;
    size_t bytes = 0u;
    StKeySlot_ *slots;
    uint32_t i;

    *out_dup = false;
    if (obj == NULL || obj->kind != LNV_JSON_OBJECT || obj->u.obj.count <= 1u) {
        return LNV_OK;
    }
    while (cap < obj->u.obj.count * 2u) {
        if (cap > (1u << 20)) return LNV_ERR_LIMIT_EXCEEDED;
        cap *= 2u;
    }
    if (lnv_mul_overflow_size((size_t)cap, sizeof(StKeySlot_), &bytes)) {
        return LNV_ERR_OVERFLOW;
    }
    slots = (StKeySlot_ *)lnv_alloc(alloc, bytes, LNV_ALIGNOF(StKeySlot_));
    if (slots == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(slots, 0, bytes);
    mask = cap - 1u;
    for (i = 0u; i < obj->u.obj.count; ++i) {
        const LnvJsonMember *m = &obj->u.obj.members[i];
        uint32_t idx = (uint32_t)(st_fnv1a_(m->key, m->key_len) & (uint64_t)mask);
        while (slots[idx].used) {
            if (slots[idx].key_len == m->key_len &&
                (m->key_len == 0u || memcmp(slots[idx].key, m->key, m->key_len) == 0)) {
                *out_dup = true;
                lnv_free(alloc, slots, bytes, LNV_ALIGNOF(StKeySlot_));
                return LNV_OK;
            }
            idx = (idx + 1u) & mask;
        }
        slots[idx].used = true;
        slots[idx].key = m->key;
        slots[idx].key_len = m->key_len;
    }
    lnv_free(alloc, slots, bytes, LNV_ALIGNOF(StKeySlot_));
    return LNV_OK;
}

static void st_skip_utf8_bom_(const char **p_json, size_t *p_len)
{
    if (*p_json != NULL && *p_len >= 3u &&
        (unsigned char)(*p_json)[0] == 0xEFu &&
        (unsigned char)(*p_json)[1] == 0xBBu &&
        (unsigned char)(*p_json)[2] == 0xBFu) {
        *p_json += 3u;
        *p_len -= 3u;
    }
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
    bool ver_frac_nonzero;
    uint64_t ver_int;
    bool is_future;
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
            vp->st = ST_VP_DONE_;
            return;
        }
    }
    vp->st = (vp->depth == 1u) ? ST_VP_OBJ_EXPECT_KEY_ : ST_VP_SKIP_VAL_;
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
                vp->ver_frac_nonzero = false;
                vp->ver_int = 0u;
                if (c == '-') {
                    vp->ver_neg = true;
                    vp->st = ST_VP_VER_NUM_;
                    break;
                }
                if (c >= '0' && c <= '9') {
                    vp->ver_has_digit = true;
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
                vp->ver_has_digit = true;
                if (!vp->ver_overflow) {
                    if (vp->ver_int > (UINT64_MAX - d) / 10u) {
                        vp->ver_overflow = true;
                    } else {
                        vp->ver_int = vp->ver_int * 10u + d;
                    }
                }
            } else if (c == '.' || c == 'e' || c == 'E') {
                vp->st = ST_VP_VER_FRAC_;
            } else if (st_vp_ws_(c) || c == ',' || c == '}') {
                st_vp_finish_ver_(vp);
                if (vp->st == ST_VP_OBJ_EXPECT_KEY_ && c == '}') vp->st = ST_VP_DONE_;
            } else {
                vp->ver_has_digit = false;
                vp->st = ST_VP_STOP_;
            }
            break;
        case ST_VP_VER_FRAC_:
            if (c >= '1' && c <= '9') {
                vp->ver_frac_nonzero = true;
            } else if (c == '0' || c == '+' || c == '-' || c == 'e' || c == 'E' || c == '.') {
                /* continue scanning exponent/fraction digits */
            } else if (st_vp_ws_(c) || c == ',' || c == '}') {
                st_vp_finish_ver_(vp);
                if (vp->st == ST_VP_OBJ_EXPECT_KEY_ && c == '}') vp->st = ST_VP_DONE_;
            } else {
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
    if (vp.st == ST_VP_VER_NUM_ || vp.st == ST_VP_VER_FRAC_) {
        st_vp_finish_ver_(&vp);
    }
    if (vp.is_future) {
        if (out_ver != NULL) *out_ver = vp.future_ver;
        return true;
    }
    return false;
}

static LnvResult st_parse_json_to_layer_(const LnvAllocator *alloc, const char *json, size_t len,
                                         StLayer_ *out_layer, LnvSettingsLoadReport *report)
{
    LnvJsonLimits lim;
    LnvJsonDoc doc;
    const LnvJsonVal *ver_v, *sv_v, *vals_v;
    uint32_t future_ver = 0u;
    bool dup = false;
    uint32_t i;
    LnvResult r;

    memset(out_layer, 0, sizeof(*out_layer));
    memset(&doc, 0, sizeof(doc));
    if (json == NULL && len > 0u) {
        report->corrupt = true;
        st_copy_cstr_trunc_(report->diagnostic, sizeof(report->diagnostic), "null JSON buffer");
        return LNV_ERR_INVALID_DATA;
    }
    st_skip_utf8_bom_(&json, &len);
    if (len == 0u) {
        report->corrupt = true;
        st_copy_cstr_trunc_(report->diagnostic, sizeof(report->diagnostic), "empty JSON document");
        return LNV_ERR_INVALID_DATA;
    }
    /* Blocker #4: probe future format version BEFORE enforcing v1 size/depth/number limits. */
    if (st_probe_future_version_(json, len, &future_ver)) {
        report->loaded_format_version = future_ver;
        report->newer_version = true;
        report->read_only = true;
        report->corrupt = false;
        report->fell_back_to_defaults = true;
        st_copy_cstr_trunc_(report->diagnostic, sizeof(report->diagnostic), "newer settings format version");
        return LNV_ERR_UNSUPPORTED;
    }
    if (len > LNV_SETTINGS_MAX_JSON_BYTES) {
        report->corrupt = true;
        st_copy_cstr_trunc_(report->diagnostic, sizeof(report->diagnostic), "JSON exceeds 1 MiB limit");
        return LNV_ERR_INVALID_DATA;
    }
    if (!lnv_utf8_validate(json, len, NULL) || memchr(json, '\0', len) != NULL) {
        report->corrupt = true;
        st_copy_cstr_trunc_(report->diagnostic, sizeof(report->diagnostic), "invalid UTF-8 or NUL byte");
        return LNV_ERR_INVALID_DATA;
    }

    lim.max_bytes = LNV_SETTINGS_MAX_JSON_BYTES;
    lim.max_depth = ST_JSON_MAX_DEPTH_;
    lim.max_nodes = ST_JSON_MAX_NODES_;
    lim.max_arena = ST_JSON_MAX_ARENA_;
    r = lnv_json_parse_ex(alloc, json, len, &lim, &doc);
    if (r == LNV_ERR_OUT_OF_MEMORY) return r;
    if (r != LNV_OK) {
        report->corrupt = true;
        st_copy_cstr_trunc_(report->diagnostic, sizeof(report->diagnostic), "JSON syntax or limit error");
        return LNV_ERR_INVALID_DATA;
    }
    if (doc.root == NULL || doc.root->kind != LNV_JSON_OBJECT) {
        lnv_json_doc_destroy(&doc);
        report->corrupt = true;
        st_copy_cstr_trunc_(report->diagnostic, sizeof(report->diagnostic), "root must be an object");
        return LNV_ERR_INVALID_DATA;
    }
    r = st_obj_has_dup_keys_fast_(alloc, doc.root, &dup);
    if (r == LNV_ERR_OUT_OF_MEMORY) {
        lnv_json_doc_destroy(&doc);
        return r;
    }
    if (r != LNV_OK || dup) {
        lnv_json_doc_destroy(&doc);
        report->corrupt = true;
        st_copy_cstr_trunc_(report->diagnostic, sizeof(report->diagnostic), "duplicate root key");
        return LNV_ERR_INVALID_DATA;
    }

    ver_v = lnv_json_obj_get(doc.root, "version");
    if (ver_v == NULL || ver_v->kind != LNV_JSON_INT64 || ver_v->u.i64 < 1) {
        lnv_json_doc_destroy(&doc);
        report->corrupt = true;
        st_copy_cstr_trunc_(report->diagnostic, sizeof(report->diagnostic), "missing or invalid format version");
        return LNV_ERR_INVALID_DATA;
    }
    report->loaded_format_version = (ver_v->u.i64 > (int64_t)UINT32_MAX)
                                        ? UINT32_MAX
                                        : (uint32_t)ver_v->u.i64;
    if (ver_v->u.i64 > (int64_t)ST_FORMAT_VERSION_) {
        lnv_json_doc_destroy(&doc);
        report->newer_version = true;
        report->read_only = true;
        report->corrupt = false;
        report->fell_back_to_defaults = true;
        st_copy_cstr_trunc_(report->diagnostic, sizeof(report->diagnostic), "newer settings format version");
        return LNV_ERR_UNSUPPORTED;
    }

    sv_v = lnv_json_obj_get(doc.root, "schema_version");
    if (sv_v == NULL || sv_v->kind != LNV_JSON_INT64 || sv_v->u.i64 < 1 || sv_v->u.i64 > (int64_t)UINT32_MAX) {
        lnv_json_doc_destroy(&doc);
        report->corrupt = true;
        st_copy_cstr_trunc_(report->diagnostic, sizeof(report->diagnostic), "missing or invalid schema_version");
        return LNV_ERR_INVALID_DATA;
    }
    report->loaded_schema_version = (uint32_t)sv_v->u.i64;
    out_layer->loaded_schema_version = (uint32_t)sv_v->u.i64;

    vals_v = lnv_json_obj_get(doc.root, "values");
    if (vals_v == NULL || vals_v->kind != LNV_JSON_OBJECT) {
        lnv_json_doc_destroy(&doc);
        report->corrupt = true;
        st_copy_cstr_trunc_(report->diagnostic, sizeof(report->diagnostic), "missing or invalid values object");
        return LNV_ERR_INVALID_DATA;
    }
    if (vals_v->u.obj.count > LNV_SETTINGS_MAX_KEYS) {
        lnv_json_doc_destroy(&doc);
        report->corrupt = true;
        st_copy_cstr_trunc_(report->diagnostic, sizeof(report->diagnostic), "too many setting keys");
        return LNV_ERR_INVALID_DATA;
    }
    r = st_obj_has_dup_keys_fast_(alloc, vals_v, &dup);
    if (r == LNV_ERR_OUT_OF_MEMORY) {
        lnv_json_doc_destroy(&doc);
        return r;
    }
    if (r != LNV_OK || dup) {
        lnv_json_doc_destroy(&doc);
        report->corrupt = true;
        st_copy_cstr_trunc_(report->diagnostic, sizeof(report->diagnostic), "duplicate setting key");
        return LNV_ERR_INVALID_DATA;
    }

    for (i = 0u; i < vals_v->u.obj.count; ++i) {
        const LnvJsonMember *m = &vals_v->u.obj.members[i];
        StEntry_ tmp;
        memset(&tmp, 0, sizeof(tmp));
        if (!st_validate_key_slice_(m->key, m->key_len)) {
            st_layer_destroy_(alloc, out_layer);
            lnv_json_doc_destroy(&doc);
            report->corrupt = true;
            st_copy_cstr_trunc_(report->diagnostic, sizeof(report->diagnostic), "invalid setting key");
            return LNV_ERR_INVALID_DATA;
        }
        switch (m->val->kind) {
        case LNV_JSON_BOOL:
            tmp.type = LNV_SETTING_BOOL;
            tmp.v.b = m->val->u.b;
            break;
        case LNV_JSON_INT64:
            tmp.type = LNV_SETTING_INT64;
            tmp.v.i64 = m->val->u.i64;
            break;
        case LNV_JSON_DOUBLE:
            if (!isfinite(m->val->u.f64)) {
                st_layer_destroy_(alloc, out_layer);
                lnv_json_doc_destroy(&doc);
                report->corrupt = true;
                st_copy_cstr_trunc_(report->diagnostic, sizeof(report->diagnostic), "non-finite double value");
                return LNV_ERR_INVALID_DATA;
            }
            tmp.type = LNV_SETTING_DOUBLE;
            tmp.v.f64 = m->val->u.f64;
            break;
        case LNV_JSON_STRING:
            if (!st_validate_utf8_slice_(m->val->u.str.data, m->val->u.str.len)) {
                st_layer_destroy_(alloc, out_layer);
                lnv_json_doc_destroy(&doc);
                report->corrupt = true;
                st_copy_cstr_trunc_(report->diagnostic, sizeof(report->diagnostic), "invalid or oversized string");
                return LNV_ERR_INVALID_DATA;
            }
            tmp.type = LNV_SETTING_STRING;
            tmp.v.str.data = st_borrowed_ptr_(m->val->u.str.data);
            tmp.v.str.len = m->val->u.str.len;
            break;
        case LNV_JSON_ARRAY: {
            uint32_t j;
            StStr_ *arr_items = NULL;
            size_t arr_bytes = 0u;
            if (m->val->u.arr.count > LNV_SETTINGS_MAX_ARRAY_ITEMS) {
                st_layer_destroy_(alloc, out_layer);
                lnv_json_doc_destroy(&doc);
                report->corrupt = true;
                st_copy_cstr_trunc_(report->diagnostic, sizeof(report->diagnostic), "string array exceeds limit");
                return LNV_ERR_INVALID_DATA;
            }
            if (m->val->u.arr.count > 0u) {
                if (lnv_mul_overflow_size((size_t)m->val->u.arr.count, sizeof(StStr_), &arr_bytes)) {
                    st_layer_destroy_(alloc, out_layer);
                    lnv_json_doc_destroy(&doc);
                    report->corrupt = true;
                    return LNV_ERR_INVALID_DATA;
                }
                arr_items = (StStr_ *)lnv_alloc(alloc, arr_bytes, LNV_ALIGNOF(StStr_));
                if (arr_items == NULL) {
                    st_layer_destroy_(alloc, out_layer);
                    lnv_json_doc_destroy(&doc);
                    return LNV_ERR_OUT_OF_MEMORY;
                }
                for (j = 0u; j < m->val->u.arr.count; ++j) {
                    const LnvJsonVal *el = m->val->u.arr.items[j];
                    if (el->kind != LNV_JSON_STRING ||
                        !st_validate_utf8_slice_(el->u.str.data, el->u.str.len)) {
                        lnv_free(alloc, arr_items, arr_bytes, LNV_ALIGNOF(StStr_));
                        st_layer_destroy_(alloc, out_layer);
                        lnv_json_doc_destroy(&doc);
                        report->corrupt = true;
                        st_copy_cstr_trunc_(report->diagnostic, sizeof(report->diagnostic),
                                            "array item must be valid string");
                        return LNV_ERR_INVALID_DATA;
                    }
                    arr_items[j].data = st_borrowed_ptr_(el->u.str.data);
                    arr_items[j].len = el->u.str.len;
                }
            }
            tmp.type = LNV_SETTING_STRING_ARRAY;
            tmp.v.arr.items = arr_items;
            tmp.v.arr.count = m->val->u.arr.count;
            r = st_layer_upsert_raw_(alloc, out_layer, m->key, m->key_len, &tmp);
            if (arr_items != NULL) lnv_free(alloc, arr_items, arr_bytes, LNV_ALIGNOF(StStr_));
            if (r != LNV_OK) {
                st_layer_destroy_(alloc, out_layer);
                lnv_json_doc_destroy(&doc);
                return r;
            }
            continue;
        }
        default:
            st_layer_destroy_(alloc, out_layer);
            lnv_json_doc_destroy(&doc);
            report->corrupt = true;
            st_copy_cstr_trunc_(report->diagnostic, sizeof(report->diagnostic), "unsupported value type");
            return LNV_ERR_INVALID_DATA;
        }
        r = st_layer_upsert_raw_(alloc, out_layer, m->key, m->key_len, &tmp);
        if (r != LNV_OK) {
            st_layer_destroy_(alloc, out_layer);
            lnv_json_doc_destroy(&doc);
            return r;
        }
    }

    lnv_json_doc_destroy(&doc);
    return LNV_OK;
}

static LnvResult st_collect_and_swap_layer_(LnvSettings *s, LnvSettingsLayer layer,
                                            StLayer_ *replacement, bool new_read_only,
                                            bool run_migrate, bool replace_on_save,
                                            const char *bound_path)
{
    uint32_t i;
    char **notify_keys = NULL;
    size_t *notify_lens = NULL;
    uint32_t notify_count = 0u;
    uint32_t notify_cap = s->layers[layer].count + replacement->count;
    char *new_bound = NULL;
    size_t new_bound_len = 0u;
    LnvResult mig_res = LNV_OK;

    if (bound_path != NULL && bound_path[0] != '\0') {
        new_bound_len = strlen(bound_path);
        new_bound = st_dup_bytes_(s->alloc, bound_path, new_bound_len);
        if (new_bound == NULL) return LNV_ERR_OUT_OF_MEMORY;
    }

    /* Blocker #11: pre-allocate entire notification list BEFORE swapping layers so OOM
     * returns LNV_ERR_OUT_OF_MEMORY cleanly with the old layer completely intact. */
    if (notify_cap > 0u) {
        notify_keys = (char **)lnv_alloc(s->alloc, (size_t)notify_cap * sizeof(char *), LNV_ALIGNOF(char *));
        notify_lens = (size_t *)lnv_alloc(s->alloc, (size_t)notify_cap * sizeof(size_t), LNV_ALIGNOF(size_t));
        if (notify_keys == NULL || notify_lens == NULL) {
            if (notify_keys != NULL) {
                lnv_free(s->alloc, notify_keys, (size_t)notify_cap * sizeof(char *), LNV_ALIGNOF(char *));
            }
            if (notify_lens != NULL) {
                lnv_free(s->alloc, notify_lens, (size_t)notify_cap * sizeof(size_t), LNV_ALIGNOF(size_t));
            }
            st_free_bytes_(s->alloc, new_bound, new_bound_len);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        for (i = 0u; i < s->layers[layer].count; ++i) {
            const StEntry_ *old_e = &s->layers[layer].entries[i];
            int32_t new_idx = st_layer_find_idx_(replacement, old_e->key, old_e->key_len);
            bool eq = (new_idx >= 0) && st_entry_values_equal_(old_e, &replacement->entries[new_idx]);
            if (!eq && st_effective_changed_at_(s, layer, old_e->key, old_e->key_len)) {
                char *k = st_dup_bytes_(s->alloc, old_e->key, old_e->key_len);
                if (k == NULL) goto oom_notify;
                notify_keys[notify_count] = k;
                notify_lens[notify_count] = old_e->key_len;
                notify_count++;
            }
        }
        for (i = 0u; i < replacement->count; ++i) {
            const StEntry_ *new_e = &replacement->entries[i];
            if (st_layer_find_idx_(&s->layers[layer], new_e->key, new_e->key_len) < 0 &&
                st_effective_changed_at_(s, layer, new_e->key, new_e->key_len)) {
                char *k = st_dup_bytes_(s->alloc, new_e->key, new_e->key_len);
                if (k == NULL) goto oom_notify;
                notify_keys[notify_count] = k;
                notify_lens[notify_count] = new_e->key_len;
                notify_count++;
            }
        }
    }

    st_layer_destroy_(s->alloc, &s->layers[layer]);
    s->layers[layer] = *replacement;
    s->layers[layer].read_only = new_read_only;
    s->layers[layer].replace_on_save = replace_on_save;
    s->layers[layer].migrate_failed = false;
    s->layers[layer].bound_path = new_bound;
    s->layers[layer].bound_path_len = new_bound_len;
    memset(replacement, 0, sizeof(*replacement));

    /* Blocker #7: run migration BEFORE firing load notifications so listeners observe final
     * migrated values once; if migrate fails, lock layer read-only and keep old schema_version. */
    if (run_migrate && s->migrate != NULL &&
        s->layers[layer].loaded_schema_version > 0u &&
        s->layers[layer].loaded_schema_version < s->schema_version) {
        s->in_load_migrate = true;
        s->migrate_keys = notify_keys;
        s->migrate_lens = notify_lens;
        s->migrate_key_count = notify_count;
        s->dispatch_depth++;
        mig_res = s->migrate(s->layers[layer].loaded_schema_version, layer, s, s->migrate_user);
        s->dispatch_depth--;
        s->in_load_migrate = false;
        s->migrate_keys = NULL;
        s->migrate_lens = NULL;
        s->migrate_key_count = 0u;
        if (s->dispatch_depth == 0u && s->destroy_pending) {
            for (i = 0u; i < notify_count; ++i) {
                st_free_bytes_(s->alloc, notify_keys[i], notify_lens[i]);
            }
            if (notify_keys != NULL) {
                lnv_free(s->alloc, notify_keys, (size_t)notify_cap * sizeof(char *), LNV_ALIGNOF(char *));
            }
            if (notify_lens != NULL) {
                lnv_free(s->alloc, notify_lens, (size_t)notify_cap * sizeof(size_t), LNV_ALIGNOF(size_t));
            }
            st_settings_free_now_(s);
            return mig_res;
        }
        if (mig_res != LNV_OK) {
            s->layers[layer].read_only = true;
            s->layers[layer].migrate_failed = true;
        }
    }

    s->dispatch_depth++;
    for (i = 0u; i < notify_count; ++i) {
        if (s->destroy_pending) break;
        if (mig_res == LNV_OK) {
            LnvSettingsLayer eff_layer = layer;
            (void)st_effective_find_(s, notify_keys[i], notify_lens[i], &eff_layer);
            st_notify_key_(s, notify_keys[i], notify_lens[i], eff_layer);
        }
    }
    s->dispatch_depth--;

    for (i = 0u; i < notify_count; ++i) {
        st_free_bytes_(s->alloc, notify_keys[i], notify_lens[i]);
    }
    if (notify_keys != NULL) {
        lnv_free(s->alloc, notify_keys, (size_t)notify_cap * sizeof(char *), LNV_ALIGNOF(char *));
    }
    if (notify_lens != NULL) {
        lnv_free(s->alloc, notify_lens, (size_t)notify_cap * sizeof(size_t), LNV_ALIGNOF(size_t));
    }
    if (s->dispatch_depth == 0u && s->destroy_pending) {
        st_settings_free_now_(s);
    }
    return mig_res;

oom_notify:
    for (i = 0u; i < notify_count; ++i) {
        st_free_bytes_(s->alloc, notify_keys[i], notify_lens[i]);
    }
    lnv_free(s->alloc, notify_keys, (size_t)notify_cap * sizeof(char *), LNV_ALIGNOF(char *));
    lnv_free(s->alloc, notify_lens, (size_t)notify_cap * sizeof(size_t), LNV_ALIGNOF(size_t));
    st_free_bytes_(s->alloc, new_bound, new_bound_len);
    return LNV_ERR_OUT_OF_MEMORY;
}

/* ==== Filesystem, symlink resolution & atomic write ================================= */

#if defined(_WIN32)
static LnvResult st_utf8_to_wide_(const LnvAllocator *alloc, const char *utf8,
                                  wchar_t **out_w, size_t *out_chars)
{
    size_t len = strlen(utf8);
    size_t wlen = 0u;
    LnvResult r = lnv_utf8_to_utf16(utf8, len, NULL, 0u, &wlen);
    wchar_t *w;
    if (r != LNV_OK) return LNV_ERR_INVALID_ARGUMENT;
    w = (wchar_t *)lnv_alloc(alloc, (wlen + 1u) * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
    if (w == NULL) return LNV_ERR_OUT_OF_MEMORY;
    r = lnv_utf8_to_utf16(utf8, len, (uint16_t *)w, wlen + 1u, &wlen);
    if (r != LNV_OK) {
        lnv_free(alloc, w, (wlen + 1u) * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
        return r;
    }
    w[wlen] = L'\0';
    *out_w = w;
    if (out_chars != NULL) *out_chars = wlen;
    return LNV_OK;
}

static LnvResult st_wide_to_utf8_(const LnvAllocator *alloc, const wchar_t *w, size_t wlen,
                                  char **out_utf8, size_t *out_len)
{
    size_t ulen = 0u;
    LnvResult r = lnv_utf16_to_utf8((const uint16_t *)w, wlen, NULL, 0u, &ulen);
    char *u;
    if (r != LNV_OK) return LNV_ERR_IO;
    u = (char *)lnv_alloc(alloc, ulen + 1u, 1u);
    if (u == NULL) return LNV_ERR_OUT_OF_MEMORY;
    r = lnv_utf16_to_utf8((const uint16_t *)w, wlen, u, ulen + 1u, &ulen);
    if (r != LNV_OK) {
        lnv_free(alloc, u, ulen + 1u, 1u);
        return r;
    }
    u[ulen] = '\0';
    *out_utf8 = u;
    if (out_len != NULL) *out_len = ulen;
    return LNV_OK;
}

static LnvResult st_win_strip_ext_prefix_(const LnvAllocator *alloc, wchar_t *raw, DWORD raw_len,
                                          char **out_utf8)
{
    const wchar_t *p = raw;
    size_t n = (size_t)raw_len;
    if (n >= 8u && wcsncmp(p, L"\\\\?\\UNC\\", 8u) == 0) {
        size_t need = n - 6u;
        wchar_t *unc = (wchar_t *)lnv_alloc(alloc, (need + 1u) * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
        LnvResult r;
        if (unc == NULL) return LNV_ERR_OUT_OF_MEMORY;
        unc[0] = L'\\';
        unc[1] = L'\\';
        memcpy(unc + 2u, p + 8u, (n - 8u) * sizeof(wchar_t));
        unc[need] = L'\0';
        r = st_wide_to_utf8_(alloc, unc, need, out_utf8, NULL);
        lnv_free(alloc, unc, (need + 1u) * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
        return r;
    }
    if (n >= 4u && wcsncmp(p, L"\\\\?\\", 4u) == 0) {
        p += 4u;
        n -= 4u;
    }
    return st_wide_to_utf8_(alloc, p, n, out_utf8, NULL);
}

static LnvResult st_win_handle_final_path_(const LnvAllocator *alloc, HANDLE h, char **out_utf8)
{
    DWORD cap = GetFinalPathNameByHandleW(h, NULL, 0u, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    wchar_t *buf;
    DWORD got;
    LnvResult r;
    if (cap == 0u) return LNV_ERR_IO;
    buf = (wchar_t *)lnv_alloc(alloc, ((size_t)cap + 1u) * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
    if (buf == NULL) return LNV_ERR_OUT_OF_MEMORY;
    got = GetFinalPathNameByHandleW(h, buf, cap + 1u, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (got == 0u || got > cap) {
        lnv_free(alloc, buf, ((size_t)cap + 1u) * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
        return LNV_ERR_IO;
    }
    r = st_win_strip_ext_prefix_(alloc, buf, got, out_utf8);
    lnv_free(alloc, buf, ((size_t)cap + 1u) * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
    return r;
}

typedef struct StWinReparseSymlink_ {
    ULONG ReparseTag;
    USHORT ReparseDataLength;
    USHORT Reserved;
    USHORT SubstituteNameOffset;
    USHORT SubstituteNameLength;
    USHORT PrintNameOffset;
    USHORT PrintNameLength;
    ULONG Flags;
    WCHAR PathBuffer[1];
} StWinReparseSymlink_;

static bool st_win_is_sep_(wchar_t c)
{
    return c == L'\\' || c == L'/';
}

static LnvResult st_win_join_parent_leaf_(const LnvAllocator *alloc, const wchar_t *parent,
                                          size_t parent_len, const wchar_t *leaf, size_t leaf_len,
                                          wchar_t **out_w, size_t *out_len)
{
    bool need_sep = (parent_len > 0u && !st_win_is_sep_(parent[parent_len - 1u]));
    size_t total = parent_len + (need_sep ? 1u : 0u) + leaf_len;
    wchar_t *p = (wchar_t *)lnv_alloc(alloc, (total + 1u) * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
    if (p == NULL) return LNV_ERR_OUT_OF_MEMORY;
    if (parent_len > 0u) memcpy(p, parent, parent_len * sizeof(wchar_t));
    if (need_sep) p[parent_len] = L'\\';
    if (leaf_len > 0u) memcpy(p + parent_len + (need_sep ? 1u : 0u), leaf, leaf_len * sizeof(wchar_t));
    p[total] = L'\0';
    *out_w = p;
    *out_len = total;
    return LNV_OK;
}

static LnvResult st_resolve_real_path_(const LnvAllocator *alloc, const char *path_utf8,
                                       char **out_real, bool *out_exists)
{
    wchar_t *cur = NULL;
    size_t cur_len = 0u;
    uint32_t hop;
    LnvResult r;

    *out_real = NULL;
    *out_exists = false;
    if (path_utf8 == NULL || path_utf8[0] == '\0') return LNV_ERR_INVALID_ARGUMENT;
    r = st_utf8_to_wide_(alloc, path_utf8, &cur, &cur_len);
    if (r != LNV_OK) return r;

    for (hop = 0u; hop <= ST_MAX_SYMLINK_HOPS_; ++hop) {
        DWORD attr = GetFileAttributesW(cur);
        if (attr != INVALID_FILE_ATTRIBUTES) {
            HANDLE h = CreateFileW(cur, 0u,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
            if (h != INVALID_HANDLE_VALUE) {
                r = st_win_handle_final_path_(alloc, h, out_real);
                CloseHandle(h);
                lnv_free(alloc, cur, (cur_len + 1u) * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
                if (r == LNV_OK) *out_exists = true;
                return r;
            }
            if ((attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0u) {
                /* Follow dangling symlink via FSCTL_GET_REPARSE_POINT. */
                HANDLE hl = CreateFileW(cur, 0u,
                                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                        NULL, OPEN_EXISTING,
                                        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
                if (hl != INVALID_HANDLE_VALUE && hop < ST_MAX_SYMLINK_HOPS_) {
                    unsigned char rbuf[MAXIMUM_REPARSE_DATA_BUFFER_SIZE];
                    DWORD got = 0u;
                    BOOL ok = DeviceIoControl(hl, FSCTL_GET_REPARSE_POINT, NULL, 0u,
                                              rbuf, sizeof(rbuf), &got, NULL);
                    CloseHandle(hl);
                    if (ok && got >= sizeof(StWinReparseSymlink_)) {
                        const StWinReparseSymlink_ *rp = (const StWinReparseSymlink_ *)rbuf;
                        if (rp->ReparseTag == IO_REPARSE_TAG_SYMLINK) {
                            const wchar_t *sub = (const wchar_t *)((const unsigned char *)rp->PathBuffer +
                                                                    rp->SubstituteNameOffset);
                            size_t sub_len = rp->SubstituteNameLength / sizeof(wchar_t);
                            wchar_t *next = NULL;
                            size_t next_len = 0u;
                            if (rp->Flags == 1u) { /* SYMLINK_FLAG_RELATIVE */
                                size_t sep = cur_len;
                                while (sep > 0u && !st_win_is_sep_(cur[sep - 1u])) --sep;
                                r = st_win_join_parent_leaf_(alloc, cur, sep, sub, sub_len, &next, &next_len);
                            } else {
                                if (sub_len >= 4u && wcsncmp(sub, L"\\??\\", 4u) == 0) {
                                    sub += 4u;
                                    sub_len -= 4u;
                                }
                                next = (wchar_t *)lnv_alloc(alloc, (sub_len + 1u) * sizeof(wchar_t),
                                                            LNV_ALIGNOF(wchar_t));
                                if (next == NULL) {
                                    r = LNV_ERR_OUT_OF_MEMORY;
                                } else {
                                    memcpy(next, sub, sub_len * sizeof(wchar_t));
                                    next[sub_len] = L'\0';
                                    next_len = sub_len;
                                    r = LNV_OK;
                                }
                            }
                            lnv_free(alloc, cur, (cur_len + 1u) * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
                            if (r != LNV_OK) return r;
                            cur = next;
                            cur_len = next_len;
                            continue;
                        }
                    }
                } else if (hl != INVALID_HANDLE_VALUE) {
                    CloseHandle(hl);
                }
                lnv_free(alloc, cur, (cur_len + 1u) * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
                return LNV_ERR_IO;
            }
            /* File exists but handle couldn't open for query: use original path. */
            r = st_wide_to_utf8_(alloc, cur, cur_len, out_real, NULL);
            lnv_free(alloc, cur, (cur_len + 1u) * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
            if (r == LNV_OK) *out_exists = true;
            return r;
        }
        /* Path does not exist yet: resolve parent directory if present. */
        {
            size_t sep = cur_len;
            while (sep > 0u && !st_win_is_sep_(cur[sep - 1u])) --sep;
            if (sep > 0u) {
                size_t pdir_len = (sep > 1u && cur[sep - 2u] != L':') ? sep - 1u : sep;
                wchar_t *pdir = (wchar_t *)lnv_alloc(alloc, (pdir_len + 1u) * sizeof(wchar_t),
                                                     LNV_ALIGNOF(wchar_t));
                if (pdir != NULL) {
                    HANDLE hp;
                    memcpy(pdir, cur, pdir_len * sizeof(wchar_t));
                    pdir[pdir_len] = L'\0';
                    hp = CreateFileW(pdir, 0u,
                                     FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                     NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
                    lnv_free(alloc, pdir, (pdir_len + 1u) * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
                    if (hp != INVALID_HANDLE_VALUE) {
                        char *pdir_real = NULL;
                        r = st_win_handle_final_path_(alloc, hp, &pdir_real);
                        CloseHandle(hp);
                        if (r == LNV_OK) {
                            char *leaf_utf8 = NULL;
                            r = st_wide_to_utf8_(alloc, cur + sep, cur_len - sep, &leaf_utf8, NULL);
                            if (r == LNV_OK) {
                                size_t plen = strlen(pdir_real);
                                size_t llen = strlen(leaf_utf8);
                                bool need_sep = (plen > 0u && pdir_real[plen - 1u] != '\\' && pdir_real[plen - 1u] != '/');
                                size_t tot = plen + (need_sep ? 1u : 0u) + llen;
                                char *joined = (char *)lnv_alloc(alloc, tot + 1u, 1u);
                                if (joined == NULL) {
                                    r = LNV_ERR_OUT_OF_MEMORY;
                                } else {
                                    memcpy(joined, pdir_real, plen);
                                    if (need_sep) joined[plen] = '\\';
                                    memcpy(joined + plen + (need_sep ? 1u : 0u), leaf_utf8, llen);
                                    joined[tot] = '\0';
                                    *out_real = joined;
                                    r = LNV_OK;
                                }
                                st_free_bytes_(alloc, leaf_utf8, llen);
                            }
                            st_free_bytes_(alloc, pdir_real, strlen(pdir_real));
                            lnv_free(alloc, cur, (cur_len + 1u) * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
                            return r;
                        }
                    }
                }
            }
            r = st_wide_to_utf8_(alloc, cur, cur_len, out_real, NULL);
            lnv_free(alloc, cur, (cur_len + 1u) * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
            return r;
        }
    }
    lnv_free(alloc, cur, (cur_len + 1u) * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
    return LNV_ERR_IO;
}

static bool st_is_last_component_symlink_(const LnvAllocator *alloc, const char *path_utf8)
{
    wchar_t *wpath = NULL;
    size_t wlen = 0u;
    DWORD attr;
    bool is_sym = false;
    if (st_utf8_to_wide_(alloc, path_utf8, &wpath, &wlen) != LNV_OK) return false;
    attr = GetFileAttributesW(wpath);
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0u) {
        HANDLE hl = CreateFileW(wpath, 0u,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                NULL, OPEN_EXISTING,
                                FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
        if (hl != INVALID_HANDLE_VALUE) {
            unsigned char rbuf[MAXIMUM_REPARSE_DATA_BUFFER_SIZE];
            DWORD got = 0u;
            if (DeviceIoControl(hl, FSCTL_GET_REPARSE_POINT, NULL, 0u,
                                rbuf, sizeof(rbuf), &got, NULL) &&
                got >= sizeof(ULONG)) {
                ULONG tag = 0u;
                memcpy(&tag, rbuf, sizeof(tag));
                if (tag == IO_REPARSE_TAG_SYMLINK) is_sym = true;
            }
            CloseHandle(hl);
        }
    }
    lnv_free(alloc, wpath, (wlen + 1u) * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
    return is_sym;
}

static bool st_probe_future_version_file_(const LnvAllocator *alloc, const char *path_utf8,
                                          uint32_t *out_ver)
{
    wchar_t *wpath = NULL;
    size_t wlen = 0u;
    HANDLE h;
    char buf[4096];
    StVerProbe_ vp;
    if (st_utf8_to_wide_(alloc, path_utf8, &wpath, &wlen) != LNV_OK) return false;
    h = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    lnv_free(alloc, wpath, (wlen + 1u) * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
    if (h == INVALID_HANDLE_VALUE) return false;
    st_vp_init_(&vp);
    while (vp.st != ST_VP_DONE_ && vp.st != ST_VP_STOP_) {
        DWORD rd = 0u;
        if (!ReadFile(h, buf, (DWORD)sizeof(buf), &rd, NULL) || rd == 0u) break;
        st_vp_feed_(&vp, buf, (size_t)rd);
    }
    CloseHandle(h);
    if (vp.st == ST_VP_VER_NUM_ || vp.st == ST_VP_VER_FRAC_) {
        st_vp_finish_ver_(&vp);
    }
    if (vp.is_future) {
        if (out_ver != NULL) *out_ver = vp.future_ver;
        return true;
    }
    return false;
}

static LnvResult st_read_file_bounded_(const LnvAllocator *alloc, const char *path_utf8,
                                       char **out_data, size_t *out_len, size_t *out_alloc_len,
                                       bool *out_missing)
{
    wchar_t *wpath = NULL;
    size_t wlen = 0u;
    HANDLE h;
    LARGE_INTEGER fsz;
    char *buf = NULL;
    size_t total = 0u;
    LnvResult r;

    *out_data = NULL;
    *out_len = 0u;
    *out_alloc_len = 0u;
    *out_missing = false;
    r = st_utf8_to_wide_(alloc, path_utf8, &wpath, &wlen);
    if (r != LNV_OK) return r;
    h = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    lnv_free(alloc, wpath, (wlen + 1u) * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
    if (h == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
            *out_missing = true;
            return LNV_OK;
        }
        return LNV_ERR_IO;
    }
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

static bool st_rename_corrupt_file_(const LnvAllocator *alloc, const char *real_path,
                                    char *out_backup, size_t out_cap)
{
    int64_t sec = (int64_t)time(NULL);
    char backup[ST_MAX_PATH_BYTES_];
    wchar_t *wsrc = NULL, *wdst = NULL;
    size_t slen = 0u, dlen = 0u;
    int n;
    if (sec < 0) sec = 0;
    n = snprintf(backup, sizeof(backup), "%s.corrupt.%lld", real_path, (long long)sec);
    if (n <= 0 || (size_t)n >= sizeof(backup)) return false;
    if (st_utf8_to_wide_(alloc, real_path, &wsrc, &slen) != LNV_OK) return false;
    if (st_utf8_to_wide_(alloc, backup, &wdst, &dlen) != LNV_OK) {
        lnv_free(alloc, wsrc, (slen + 1u) * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
        return false;
    }
    {
        BOOL ok = MoveFileExW(wsrc, wdst, MOVEFILE_REPLACE_EXISTING);
        lnv_free(alloc, wsrc, (slen + 1u) * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
        lnv_free(alloc, wdst, (dlen + 1u) * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
        if (ok) {
            st_copy_cstr_trunc_(out_backup, out_cap, backup);
            return true;
        }
    }
    return false;
}

static LnvResult st_atomic_write_file_(const LnvAllocator *alloc, const char *real_path,
                                       const char *data, size_t len)
{
    char tmp_path[ST_MAX_PATH_BYTES_];
    DWORD pid = GetCurrentProcessId();
    wchar_t *wtmp = NULL, *wdst = NULL;
    size_t wtlen = 0u, wdlen = 0u;
    HANDLE h = INVALID_HANDLE_VALUE;
    size_t written = 0u;
    uint32_t attempt;
    LnvResult r;

    r = st_utf8_to_wide_(alloc, real_path, &wdst, &wdlen);
    if (r != LNV_OK) return r;

    /* NB#1: retry temp filename collision up to 64 times. */
    for (attempt = 0u; attempt < 64u; ++attempt) {
        uint64_t ctr = lnv_atomic_fetch_add_u64(&g_st_tmp_counter_, 1u, LNV_ORDER_RELAXED) + 1u;
        int n = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%lu.%llu",
                         real_path, (unsigned long)pid, (unsigned long long)ctr);
        if (n <= 0 || (size_t)n >= sizeof(tmp_path)) {
            lnv_free(alloc, wdst, (wdlen + 1u) * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
            return LNV_ERR_IO;
        }
        r = st_utf8_to_wide_(alloc, tmp_path, &wtmp, &wtlen);
        if (r != LNV_OK) {
            lnv_free(alloc, wdst, (wdlen + 1u) * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
            return r;
        }
        h = CreateFileW(wtmp, GENERIC_WRITE, 0u, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) break;
        {
            DWORD err = GetLastError();
            lnv_free(alloc, wtmp, (wtlen + 1u) * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
            wtmp = NULL;
            wtlen = 0u;
            if (err != ERROR_FILE_EXISTS && err != ERROR_ALREADY_EXISTS) {
                lnv_free(alloc, wdst, (wdlen + 1u) * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
                return LNV_ERR_IO;
            }
        }
    }
    if (h == INVALID_HANDLE_VALUE) {
        lnv_free(alloc, wdst, (wdlen + 1u) * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
        return LNV_ERR_IO;
    }
    while (written < len) {
        DWORD chunk = (DWORD)((len - written) > 65536u ? 65536u : (len - written));
        DWORD wr = 0u;
        if (!WriteFile(h, data + written, chunk, &wr, NULL) || wr == 0u) {
            CloseHandle(h);
            DeleteFileW(wtmp);
            lnv_free(alloc, wtmp, (wtlen + 1u) * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
            lnv_free(alloc, wdst, (wdlen + 1u) * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
            return LNV_ERR_IO;
        }
        written += (size_t)wr;
    }
    if (!FlushFileBuffers(h)) {
        CloseHandle(h);
        DeleteFileW(wtmp);
        lnv_free(alloc, wtmp, (wtlen + 1u) * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
        lnv_free(alloc, wdst, (wdlen + 1u) * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
        return LNV_ERR_IO;
    }
    CloseHandle(h);
    /* NB#2: retry briefly when another reader transiently holds the file open. */
    {
        BOOL moved = FALSE;
        for (attempt = 0u; attempt < 16u; ++attempt) {
            if (MoveFileExW(wtmp, wdst, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                moved = TRUE;
                break;
            }
            {
                DWORD err = GetLastError();
                if (err != ERROR_SHARING_VIOLATION && err != ERROR_ACCESS_DENIED) break;
                Sleep(5u);
            }
        }
        if (!moved) {
            DeleteFileW(wtmp);
            lnv_free(alloc, wtmp, (wtlen + 1u) * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
            lnv_free(alloc, wdst, (wdlen + 1u) * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
            return LNV_ERR_IO;
        }
    }
    lnv_free(alloc, wtmp, (wtlen + 1u) * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
    lnv_free(alloc, wdst, (wdlen + 1u) * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
    return LNV_OK;
}

#else /* POSIX */

static LnvResult st_posix_join_(const LnvAllocator *alloc, const char *dir, size_t dir_len,
                                const char *leaf, size_t leaf_len, char **out_path)
{
    bool need_sep = (dir_len > 0u && dir[dir_len - 1u] != '/');
    size_t tot = dir_len + (need_sep ? 1u : 0u) + leaf_len;
    char *p = (char *)lnv_alloc(alloc, tot + 1u, 1u);
    if (p == NULL) return LNV_ERR_OUT_OF_MEMORY;
    if (dir_len > 0u) memcpy(p, dir, dir_len);
    if (need_sep) p[dir_len] = '/';
    if (leaf_len > 0u) memcpy(p + dir_len + (need_sep ? 1u : 0u), leaf, leaf_len);
    p[tot] = '\0';
    *out_path = p;
    return LNV_OK;
}

static LnvResult st_resolve_real_path_(const LnvAllocator *alloc, const char *path_utf8,
                                       char **out_real, bool *out_exists)
{
    char *cur = NULL;
    char *visited[ST_MAX_SYMLINK_HOPS_ + 1u];
    uint32_t vis_count = 0u;
    uint32_t hop;
    LnvResult res = LNV_OK;

    *out_real = NULL;
    *out_exists = false;
    if (path_utf8 == NULL || path_utf8[0] == '\0') return LNV_ERR_INVALID_ARGUMENT;
    cur = st_dup_bytes_(alloc, path_utf8, strlen(path_utf8));
    if (cur == NULL) return LNV_ERR_OUT_OF_MEMORY;

    for (hop = 0u; hop <= ST_MAX_SYMLINK_HOPS_; ++hop) {
        struct stat lst;
        uint32_t vi;
        if (lstat(cur, &lst) != 0) {
            if (errno == ENOENT) {
                /* Resolve existing parent directory for new/dangling target. */
                const char *slash = strrchr(cur, '/');
                if (slash != NULL) {
                    size_t dlen = (slash == cur) ? 1u : (size_t)(slash - cur);
                    char *dir = st_dup_bytes_(alloc, cur, dlen);
                    if (dir != NULL) {
                        char *dir_real = realpath(dir, NULL);
                        st_free_bytes_(alloc, dir, dlen);
                        if (dir_real != NULL) {
                            res = st_posix_join_(alloc, dir_real, strlen(dir_real),
                                                 slash + 1, strlen(slash + 1), out_real);
                            free(dir_real);
                            goto cleanup;
                        }
                    }
                }
                *out_real = st_dup_bytes_(alloc, cur, strlen(cur));
                res = (*out_real != NULL) ? LNV_OK : LNV_ERR_OUT_OF_MEMORY;
                goto cleanup;
            }
            res = LNV_ERR_IO;
            goto cleanup;
        }
        if (S_ISLNK(lst.st_mode)) {
            char linkbuf[ST_MAX_PATH_BYTES_];
            ssize_t llen;
            char *next = NULL;
            if (hop == ST_MAX_SYMLINK_HOPS_) {
                res = LNV_ERR_IO;
                goto cleanup;
            }
            for (vi = 0u; vi < vis_count; ++vi) {
                if (strcmp(visited[vi], cur) == 0) {
                    res = LNV_ERR_IO; /* symlink loop */
                    goto cleanup;
                }
            }
            visited[vis_count++] = cur;
            llen = readlink(cur, linkbuf, sizeof(linkbuf) - 1u);
            if (llen < 0) {
                res = LNV_ERR_IO;
                goto cleanup;
            }
            linkbuf[llen] = '\0';
            if (linkbuf[0] == '/') {
                next = st_dup_bytes_(alloc, linkbuf, (size_t)llen);
                if (next == NULL) {
                    res = LNV_ERR_OUT_OF_MEMORY;
                    goto cleanup;
                }
            } else {
                const char *slash = strrchr(cur, '/');
                size_t dlen = (slash == NULL) ? 0u : ((slash == cur) ? 1u : (size_t)(slash - cur));
                res = st_posix_join_(alloc, cur, dlen, linkbuf, (size_t)llen, &next);
                if (res != LNV_OK) goto cleanup;
            }
            cur = next;
            continue;
        }
        {
            char *rp = realpath(cur, NULL);
            if (rp != NULL) {
                *out_real = st_dup_bytes_(alloc, rp, strlen(rp));
                free(rp);
            } else {
                *out_real = st_dup_bytes_(alloc, cur, strlen(cur));
            }
            res = (*out_real != NULL) ? LNV_OK : LNV_ERR_OUT_OF_MEMORY;
            if (res == LNV_OK) *out_exists = true;
            goto cleanup;
        }
    }
    res = LNV_ERR_IO;

cleanup:
    {
        uint32_t vi;
        bool cur_in_visited = false;
        for (vi = 0u; vi < vis_count; ++vi) {
            if (visited[vi] == cur) cur_in_visited = true;
            st_free_bytes_(alloc, visited[vi], strlen(visited[vi]));
        }
        if (!cur_in_visited && cur != NULL) {
            st_free_bytes_(alloc, cur, strlen(cur));
        }
    }
    return res;
}

static bool st_is_last_component_symlink_(const LnvAllocator *alloc, const char *path_utf8)
{
    struct stat lst;
    LNV_UNUSED(alloc);
    return lstat(path_utf8, &lst) == 0 && S_ISLNK(lst.st_mode);
}

static bool st_probe_future_version_file_(const LnvAllocator *alloc, const char *path_utf8,
                                          uint32_t *out_ver)
{
    int fd;
    char buf[4096];
    StVerProbe_ vp;
    LNV_UNUSED(alloc);
    fd = open(path_utf8, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    st_vp_init_(&vp);
    while (vp.st != ST_VP_DONE_ && vp.st != ST_VP_STOP_) {
        ssize_t rd = read(fd, buf, sizeof(buf));
        if (rd < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (rd == 0) break;
        st_vp_feed_(&vp, buf, (size_t)rd);
    }
    close(fd);
    if (vp.st == ST_VP_VER_NUM_ || vp.st == ST_VP_VER_FRAC_) {
        st_vp_finish_ver_(&vp);
    }
    if (vp.is_future) {
        if (out_ver != NULL) *out_ver = vp.future_ver;
        return true;
    }
    return false;
}

static LnvResult st_read_file_bounded_(const LnvAllocator *alloc, const char *path_utf8,
                                       char **out_data, size_t *out_len, size_t *out_alloc_len,
                                       bool *out_missing)
{
    int fd;
    struct stat st;
    char *buf;
    size_t got = 0u;
    size_t alloc_sz;

    *out_data = NULL;
    *out_len = 0u;
    *out_alloc_len = 0u;
    *out_missing = false;
    fd = open(path_utf8, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT) {
            *out_missing = true;
            return LNV_OK;
        }
        return LNV_ERR_IO;
    }
    if (fstat(fd, &st) != 0 || S_ISDIR(st.st_mode) || st.st_size < 0) {
        close(fd);
        return LNV_ERR_IO;
    }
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

static bool st_rename_corrupt_file_(const LnvAllocator *alloc, const char *real_path,
                                    char *out_backup, size_t out_cap)
{
    int64_t sec = (int64_t)time(NULL);
    char backup[ST_MAX_PATH_BYTES_];
    int n;
    LNV_UNUSED(alloc);
    if (sec < 0) sec = 0;
    n = snprintf(backup, sizeof(backup), "%s.corrupt.%lld", real_path, (long long)sec);
    if (n <= 0 || (size_t)n >= sizeof(backup)) return false;
    if (rename(real_path, backup) == 0) {
        st_copy_cstr_trunc_(out_backup, out_cap, backup);
        return true;
    }
    return false;
}

static void st_fsync_parent_dir_(const char *real_path)
{
    const char *slash = strrchr(real_path, '/');
    char dir_buf[ST_MAX_PATH_BYTES_];
    int dfd;
    if (slash == NULL) {
        dfd = open(".", O_RDONLY | O_CLOEXEC);
    } else if (slash == real_path) {
        dfd = open("/", O_RDONLY | O_CLOEXEC);
    } else {
        size_t dlen = (size_t)(slash - real_path);
        if (dlen >= sizeof(dir_buf)) return;
        memcpy(dir_buf, real_path, dlen);
        dir_buf[dlen] = '\0';
        dfd = open(dir_buf, O_RDONLY | O_CLOEXEC);
    }
    if (dfd >= 0) {
        (void)fsync(dfd);
        close(dfd);
    }
}

static LnvResult st_atomic_write_file_(const LnvAllocator *alloc, const char *real_path,
                                       const char *data, size_t len)
{
    char tmp_path[ST_MAX_PATH_BYTES_];
    struct stat orig_st;
    bool has_mode = false;
    mode_t mode = 0644;
    int fd = -1;
    size_t written = 0u;
    uint32_t attempt;
    LNV_UNUSED(alloc);

    if (stat(real_path, &orig_st) == 0) {
        has_mode = true;
        mode = orig_st.st_mode & 07777;
    }
    /* NB#1: retry temp filename collision up to 64 times. */
    for (attempt = 0u; attempt < 64u; ++attempt) {
        uint64_t ctr = lnv_atomic_fetch_add_u64(&g_st_tmp_counter_, 1u, LNV_ORDER_RELAXED) + 1u;
        int n = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%ld.%llu",
                         real_path, (long)getpid(), (unsigned long long)ctr);
        if (n <= 0 || (size_t)n >= sizeof(tmp_path)) return LNV_ERR_IO;
        fd = open(tmp_path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, has_mode ? mode : 0644);
        if (fd >= 0) break;
        if (errno != EEXIST) return LNV_ERR_IO;
    }
    if (fd < 0) return LNV_ERR_IO;
    if (has_mode) {
        (void)fchmod(fd, mode);
    }
    while (written < len) {
        ssize_t wr = write(fd, data + written, len - written);
        if (wr < 0) {
            if (errno == EINTR) continue;
            close(fd);
            unlink(tmp_path);
            return LNV_ERR_IO;
        }
        written += (size_t)wr;
    }
    if (fsync(fd) != 0) {
        close(fd);
        unlink(tmp_path);
        return LNV_ERR_IO;
    }
    if (close(fd) != 0) {
        unlink(tmp_path);
        return LNV_ERR_IO;
    }
    if (rename(tmp_path, real_path) != 0) {
        unlink(tmp_path);
        return LNV_ERR_IO;
    }
    st_fsync_parent_dir_(real_path);
    return LNV_OK;
}
#endif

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
    StEntry_ e;
    StStr_ *arr = NULL;
    size_t bytes = 0u;
    uint32_t i;
    LnvResult r;

    if (s == NULL || layer >= ST_LAYER_COUNT_) return LNV_ERR_INVALID_ARGUMENT;
    if (count > LNV_SETTINGS_MAX_ARRAY_ITEMS) return LNV_ERR_LIMIT_EXCEEDED;
    if (count > 0u && items == NULL) return LNV_ERR_INVALID_ARGUMENT;
    memset(&e, 0, sizeof(e));
    e.type = LNV_SETTING_STRING_ARRAY;
    if (count > 0u) {
        if (lnv_mul_overflow_size((size_t)count, sizeof(StStr_), &bytes)) {
            return LNV_ERR_OVERFLOW;
        }
        arr = (StStr_ *)lnv_alloc(s->alloc, bytes, LNV_ALIGNOF(StStr_));
        if (arr == NULL) return LNV_ERR_OUT_OF_MEMORY;
        for (i = 0u; i < count; ++i) {
            size_t slen;
            if (items[i] == NULL) {
                lnv_free(s->alloc, arr, bytes, LNV_ALIGNOF(StStr_));
                return LNV_ERR_INVALID_ARGUMENT;
            }
            slen = strlen(items[i]);
            if (slen > LNV_SETTINGS_MAX_STRING_BYTES) {
                lnv_free(s->alloc, arr, bytes, LNV_ALIGNOF(StStr_));
                return LNV_ERR_LIMIT_EXCEEDED;
            }
            if (!lnv_utf8_validate(items[i], slen, NULL)) {
                lnv_free(s->alloc, arr, bytes, LNV_ALIGNOF(StStr_));
                return LNV_ERR_INVALID_ARGUMENT;
            }
            arr[i].data = st_borrowed_ptr_(items[i]);
            arr[i].len = slen;
        }
        e.v.arr.items = arr;
        e.v.arr.count = count;
    }
    r = st_set_entry_(s, layer, key, &e);
    if (arr != NULL) lnv_free(s->alloc, arr, bytes, LNV_ALIGNOF(StStr_));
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
    StLayer_ empty;
    LnvResult r;
    if (s == NULL || layer >= ST_LAYER_COUNT_) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(s->ctx);
    if (r != LNV_OK) return r;
    if (s->destroy_pending) return LNV_ERR_STALE_HANDLE;
    memset(&empty, 0, sizeof(empty));
    /* Decision B: clear_layer marks layer for full replacement on next save_file.
     * Decision D: only lifts in-memory read_only; saving over on-disk v2 is still rejected. */
    return st_collect_and_swap_layer_(s, layer, &empty, false, false, true, NULL);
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
    LnvSettingsLoadReport rep = lnv_settings_load_report_default();
    StLayer_ parsed;
    LnvResult r, sr;

    st_write_report_(out_report, &rep);
    if (s == NULL || (layer != LNV_SETTINGS_LAYER_USER && layer != LNV_SETTINGS_LAYER_WORKSPACE)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    r = lnv_context_check_thread(s->ctx);
    if (r != LNV_OK) return r;
    if (s->destroy_pending) return LNV_ERR_STALE_HANDLE;

    r = st_parse_json_to_layer_(s->alloc, json, len, &parsed, &rep);
    if (r == LNV_ERR_UNSUPPORTED) {
        StLayer_ empty;
        memset(&empty, 0, sizeof(empty));
        (void)st_collect_and_swap_layer_(s, layer, &empty, true, false, false, NULL);
        st_write_report_(out_report, &rep);
        return LNV_ERR_UNSUPPORTED;
    }
    if (r == LNV_ERR_INVALID_DATA) {
        StLayer_ empty;
        memset(&empty, 0, sizeof(empty));
        rep.fell_back_to_defaults = true;
        (void)st_collect_and_swap_layer_(s, layer, &empty, false, false, true, NULL);
        st_write_report_(out_report, &rep);
        return LNV_ERR_INVALID_DATA;
    }
    if (r != LNV_OK) {
        st_write_report_(out_report, &rep);
        return r;
    }
    /* Decision B: load_json marks layer for full replacement on next save_file. */
    sr = st_collect_and_swap_layer_(s, layer, &parsed, false, true, true, NULL);
    if (sr == LNV_ERR_OUT_OF_MEMORY) {
        st_layer_destroy_(s->alloc, &parsed);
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
    LnvSettingsLoadReport rep = lnv_settings_load_report_default();
    char *real_path = NULL;
    bool exists = false;
    bool is_symlink = false;
    char *data = NULL;
    size_t data_len = 0u;
    size_t data_alloc_len = 0u;
    bool missing = false;
    StLayer_ parsed;
    LnvResult r, sr;

    st_write_report_(out_report, &rep);
    if (s == NULL || path_utf8 == NULL || path_utf8[0] == '\0' ||
        (layer != LNV_SETTINGS_LAYER_USER && layer != LNV_SETTINGS_LAYER_WORKSPACE)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    r = lnv_context_check_thread(s->ctx);
    if (r != LNV_OK) return r;
    if (s->destroy_pending) return LNV_ERR_STALE_HANDLE;

    is_symlink = st_is_last_component_symlink_(s->alloc, path_utf8);
    r = st_resolve_real_path_(s->alloc, path_utf8, &real_path, &exists);
    if (r != LNV_OK) return r;
    r = st_read_file_bounded_(s->alloc, real_path, &data, &data_len, &data_alloc_len, &missing);
    if (r == LNV_ERR_LIMIT_EXCEEDED) {
        uint32_t future_ver = 0u;
        StLayer_ empty;
        memset(&empty, 0, sizeof(empty));
        /* Blocker #4: probe >1 MiB files before treating them as corrupt. */
        if (st_probe_future_version_file_(s->alloc, real_path, &future_ver)) {
            rep.loaded_format_version = future_ver;
            rep.newer_version = true;
            rep.read_only = true;
            rep.corrupt = false;
            rep.fell_back_to_defaults = true;
            st_copy_cstr_trunc_(rep.diagnostic, sizeof(rep.diagnostic), "newer settings format version");
            (void)st_collect_and_swap_layer_(s, layer, &empty, true, false, false, real_path);
            st_free_bytes_(s->alloc, real_path, strlen(real_path));
            st_write_report_(out_report, &rep);
            return LNV_ERR_UNSUPPORTED;
        }
        rep.corrupt = true;
        rep.fell_back_to_defaults = true;
        st_copy_cstr_trunc_(rep.diagnostic, sizeof(rep.diagnostic), "file exceeds 1 MiB limit");
        if (is_symlink) {
            /* Decision A: corrupt symlink target is never renamed or overwritten. */
            rep.read_only = true;
            rep.backup_path[0] = '\0';
            (void)st_collect_and_swap_layer_(s, layer, &empty, true, false, false, real_path);
        } else {
            (void)st_rename_corrupt_file_(s->alloc, real_path, rep.backup_path, sizeof(rep.backup_path));
            (void)st_collect_and_swap_layer_(s, layer, &empty, false, false, true, real_path);
        }
        st_free_bytes_(s->alloc, real_path, strlen(real_path));
        st_write_report_(out_report, &rep);
        return LNV_ERR_INVALID_DATA;
    }
    if (r != LNV_OK) {
        st_free_bytes_(s->alloc, real_path, strlen(real_path));
        return r;
    }
    if (missing) {
        StLayer_ empty;
        memset(&empty, 0, sizeof(empty));
        rep.file_missing = true;
        (void)st_collect_and_swap_layer_(s, layer, &empty, false, false, false, real_path);
        st_free_bytes_(s->alloc, real_path, strlen(real_path));
        st_write_report_(out_report, &rep);
        return LNV_OK;
    }
    r = st_parse_json_to_layer_(s->alloc, data, data_len, &parsed, &rep);
    st_free_bytes_(s->alloc, data, data_alloc_len);
    if (r == LNV_ERR_UNSUPPORTED) {
        /* Future format version: NEVER rename/backup/touch disk file! */
        StLayer_ empty;
        memset(&empty, 0, sizeof(empty));
        (void)st_collect_and_swap_layer_(s, layer, &empty, true, false, false, real_path);
        st_free_bytes_(s->alloc, real_path, strlen(real_path));
        st_write_report_(out_report, &rep);
        return LNV_ERR_UNSUPPORTED;
    }
    if (r == LNV_ERR_INVALID_DATA) {
        StLayer_ empty;
        memset(&empty, 0, sizeof(empty));
        rep.fell_back_to_defaults = true;
        if (is_symlink) {
            /* Decision A: corrupt symlink target is never renamed or overwritten. */
            rep.read_only = true;
            rep.backup_path[0] = '\0';
            (void)st_collect_and_swap_layer_(s, layer, &empty, true, false, false, real_path);
        } else {
            (void)st_rename_corrupt_file_(s->alloc, real_path, rep.backup_path, sizeof(rep.backup_path));
            (void)st_collect_and_swap_layer_(s, layer, &empty, false, false, true, real_path);
        }
        st_free_bytes_(s->alloc, real_path, strlen(real_path));
        st_write_report_(out_report, &rep);
        return LNV_ERR_INVALID_DATA;
    }
    if (r != LNV_OK) {
        st_free_bytes_(s->alloc, real_path, strlen(real_path));
        st_write_report_(out_report, &rep);
        return r;
    }
    sr = st_collect_and_swap_layer_(s, layer, &parsed, false, true, false, real_path);
    if (sr == LNV_ERR_OUT_OF_MEMORY) {
        st_layer_destroy_(s->alloc, &parsed);
    }
    st_free_bytes_(s->alloc, real_path, strlen(real_path));
    st_write_report_(out_report, &rep);
    return sr;
}

LnvResult lnv_settings_save_file(LnvSettings *s, LnvSettingsLayer layer, const char *path_utf8)
{
    char *real_path = NULL;
    bool exists = false;
    bool is_symlink = false;
    char *disk_data = NULL;
    size_t disk_len = 0u;
    size_t disk_alloc_len = 0u;
    bool missing = false;
    StLayer_ merged;
    LnvSettingsLoadReport disk_rep = lnv_settings_load_report_default();
    LnvStrBuf sb;
    uint32_t i;
    LnvResult r;
    bool merged_active = false;
    bool write_full = false;
    bool need_corrupt_backup = false;

    if (s == NULL || path_utf8 == NULL || path_utf8[0] == '\0' ||
        (layer != LNV_SETTINGS_LAYER_USER && layer != LNV_SETTINGS_LAYER_WORKSPACE)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    r = lnv_context_check_thread(s->ctx);
    if (r != LNV_OK) return r;
    if (s->destroy_pending) return LNV_ERR_STALE_HANDLE;
    if (s->layers[layer].read_only) {
        return LNV_ERR_PRECONDITION;
    }
    is_symlink = st_is_last_component_symlink_(s->alloc, path_utf8);
    r = st_resolve_real_path_(s->alloc, path_utf8, &real_path, &exists);
    if (r != LNV_OK) return r;

    write_full = s->layers[layer].replace_on_save ||
                 s->layers[layer].bound_path == NULL ||
                 strcmp(s->layers[layer].bound_path, real_path) != 0;

    memset(&merged, 0, sizeof(merged));
    r = st_read_file_bounded_(s->alloc, real_path, &disk_data, &disk_len, &disk_alloc_len, &missing);
    if (r == LNV_ERR_LIMIT_EXCEEDED) {
        /* Blocker #4: never overwrite >1 MiB future-version file. */
        if (st_probe_future_version_file_(s->alloc, real_path, NULL)) {
            s->layers[layer].read_only = true;
            st_free_bytes_(s->alloc, real_path, strlen(real_path));
            return LNV_ERR_PRECONDITION;
        }
        /* Decision A: corrupt symlink target is never renamed or overwritten. */
        if (is_symlink) {
            st_free_bytes_(s->alloc, real_path, strlen(real_path));
            return LNV_ERR_PRECONDITION;
        }
        need_corrupt_backup = true;
        write_full = true;
        r = LNV_OK;
    } else if (r != LNV_OK) {
        /* Blocker #1 / Decision C: propagate IO/OOM errors verbatim! */
        st_free_bytes_(s->alloc, real_path, strlen(real_path));
        return r;
    } else if (missing) {
        /* Decision A: WORKSPACE dangling symlink cannot create a new file. */
        if (is_symlink && layer == LNV_SETTINGS_LAYER_WORKSPACE) {
            st_free_bytes_(s->alloc, real_path, strlen(real_path));
            return LNV_ERR_PRECONDITION;
        }
        write_full = true;
    } else {
        LnvResult pr = st_parse_json_to_layer_(s->alloc, disk_data, disk_len, &merged, &disk_rep);
        st_free_bytes_(s->alloc, disk_data, disk_alloc_len);
        disk_data = NULL;
        disk_alloc_len = 0u;
        if (pr == LNV_ERR_UNSUPPORTED) {
            /* Decision D: never overwrite an on-disk future-version file (even after clear_layer). */
            s->layers[layer].read_only = true;
            st_free_bytes_(s->alloc, real_path, strlen(real_path));
            return LNV_ERR_PRECONDITION;
        }
        if (pr == LNV_ERR_OUT_OF_MEMORY) {
            /* Blocker #1 / Decision C: propagate OOM verbatim! */
            st_layer_destroy_(s->alloc, &merged);
            st_free_bytes_(s->alloc, real_path, strlen(real_path));
            return LNV_ERR_OUT_OF_MEMORY;
        }
        if (pr == LNV_ERR_INVALID_DATA) {
            st_layer_destroy_(s->alloc, &merged);
            /* Decision A: corrupt symlink target is never renamed or overwritten. */
            if (is_symlink) {
                st_free_bytes_(s->alloc, real_path, strlen(real_path));
                return LNV_ERR_PRECONDITION;
            }
            need_corrupt_backup = true;
            write_full = true;
        } else if (pr == LNV_OK) {
            if (!write_full) {
                merged_active = true;
            } else {
                st_layer_destroy_(s->alloc, &merged);
            }
        } else {
            st_layer_destroy_(s->alloc, &merged);
            st_free_bytes_(s->alloc, real_path, strlen(real_path));
            return pr;
        }
    }

    if (merged_active) {
        /* Apply only this instance's dirty changes on top of the current on-disk state. */
        if (s->layers[layer].loaded_schema_version > merged.loaded_schema_version) {
            merged.loaded_schema_version = s->layers[layer].loaded_schema_version;
        }
        for (i = 0u; i < s->layers[layer].dirty_count; ++i) {
            const StDirty_ *d = &s->layers[layer].dirty[i];
            if (d->tombstone) {
                (void)st_layer_remove_(s->alloc, &merged, d->key, d->key_len);
            } else {
                int32_t idx = st_layer_find_idx_(&s->layers[layer], d->key, d->key_len);
                if (idx >= 0) {
                    r = st_layer_upsert_raw_(s->alloc, &merged, d->key, d->key_len,
                                             &s->layers[layer].entries[idx]);
                    if (r != LNV_OK) {
                        st_layer_destroy_(s->alloc, &merged);
                        st_free_bytes_(s->alloc, real_path, strlen(real_path));
                        return r;
                    }
                }
            }
        }
    }

    lnv_strbuf_init(&sb, s->alloc);
    r = st_serialize_layer_(merged_active ? &merged : &s->layers[layer], s->schema_version, &sb);
    if (merged_active) {
        if (r == LNV_OK && merged.loaded_schema_version > s->layers[layer].loaded_schema_version) {
            s->layers[layer].loaded_schema_version = merged.loaded_schema_version;
        }
        st_layer_destroy_(s->alloc, &merged);
    }
    if (r != LNV_OK) {
        /* Blocker #2: preserve dirty set & disk file on LNV_ERR_LIMIT_EXCEEDED / OOM. */
        lnv_strbuf_destroy(&sb);
        st_free_bytes_(s->alloc, real_path, strlen(real_path));
        return r;
    }

    /* Decision C: back up corrupt on-disk file BEFORE replacing; abort if backup fails. */
    if (need_corrupt_backup) {
        char bak_path[512];
        bak_path[0] = '\0';
        if (!st_rename_corrupt_file_(s->alloc, real_path, bak_path, sizeof(bak_path))) {
            lnv_strbuf_destroy(&sb);
            st_free_bytes_(s->alloc, real_path, strlen(real_path));
            return LNV_ERR_IO;
        }
    }

    r = st_atomic_write_file_(s->alloc, real_path, lnv_strbuf_cstr(&sb), sb.len);
    lnv_strbuf_destroy(&sb);
    if (r == LNV_OK) {
        st_layer_clear_dirty_(s->alloc, &s->layers[layer]);
        s->layers[layer].replace_on_save = false;
        st_layer_set_bound_path_(s->alloc, &s->layers[layer], real_path);
    }
    st_free_bytes_(s->alloc, real_path, strlen(real_path));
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
