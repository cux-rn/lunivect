/*
 * Lunivect UI - interned UTF-8 string pool, typed value validation/deep-copy, and Animation value
 * conversion (T2-UI-01, RFC-0011 §4).
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"
#include "lunivect/ui_drag.h"

#include <math.h>
#include <string.h>

static uint64_t lnv_uival_fnv1a_(const char *s, size_t len)
{
    uint64_t h = 14695981039346656037ULL;
    size_t i;
    for (i = 0; i < len; ++i) {
        h ^= (uint64_t)(unsigned char)s[i];
        h *= 1099511628211ULL;
    }
    return h != 0u ? h : 1u;
}

static bool lnv_uival_finite_(float x)
{
    return !isnan(x) && !isinf(x);
}

char *lnv_uival_strdup_(const LnvAllocator *alloc, const char *s, size_t len)
{
    size_t bytes;
    char *copy;
    if (lnv_add_overflow_size(len, 1u, &bytes)) return NULL;
    copy = (char *)lnv_alloc(alloc, bytes, 1u);
    if (copy == NULL) return NULL;
    if (len > 0u) memcpy(copy, s, len);
    copy[len] = '\0';
    return copy;
}

void lnv_uival_strfree_(const LnvAllocator *alloc, char *s)
{
    if (s == NULL) return;
    lnv_free(alloc, s, strlen(s) + 1u, 1u);
}

/* ==== Interned String Pool =================================================================== */

LnvResult lnv_uival_pool_init_(LnvUiStrPool_ *pool, const LnvAllocator *alloc)
{
    memset(pool, 0, sizeof(*pool));
    pool->alloc = alloc;
    pool->entry_cap = 64u;
    pool->entries = (LnvUiInternStr_ *)lnv_alloc(alloc, (size_t)pool->entry_cap * sizeof(LnvUiInternStr_),
                                                 LNV_ALIGNOF(LnvUiInternStr_));
    if (pool->entries == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(pool->entries, 0, (size_t)pool->entry_cap * sizeof(LnvUiInternStr_));
    /* Slot 0 is reserved for the empty string "". */
    pool->entry_count = 1u;

    pool->bucket_cap = 128u;
    pool->buckets = (uint32_t *)lnv_alloc(alloc, (size_t)pool->bucket_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    if (pool->buckets == NULL) {
        lnv_free(alloc, pool->entries, (size_t)pool->entry_cap * sizeof(LnvUiInternStr_), LNV_ALIGNOF(LnvUiInternStr_));
        memset(pool, 0, sizeof(*pool));
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memset(pool->buckets, 0, (size_t)pool->bucket_cap * sizeof(uint32_t));
    return LNV_OK;
}

void lnv_uival_pool_destroy_(LnvUiStrPool_ *pool)
{
    uint32_t i;
    if (pool->entries != NULL) {
        for (i = 1u; i < pool->entry_count; ++i) {
            if (pool->entries[i].state == 1u && pool->entries[i].data != NULL) {
                lnv_free(pool->alloc, pool->entries[i].data, (size_t)pool->entries[i].len + 1u, 1u);
            }
        }
        lnv_free(pool->alloc, pool->entries, (size_t)pool->entry_cap * sizeof(LnvUiInternStr_), LNV_ALIGNOF(LnvUiInternStr_));
    }
    if (pool->buckets != NULL) {
        lnv_free(pool->alloc, pool->buckets, (size_t)pool->bucket_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    memset(pool, 0, sizeof(*pool));
}

/* The places of the strings that are gone are not free before this. Where they are half of the full ones or more the table keeps its size: text that
 * changes all the time would double it again and again (KI-2409). */
static LnvResult lnv_uival_pool_rehash_(LnvUiStrPool_ *pool)
{
    size_t bytes;
    uint32_t *nb;
    uint32_t i, mask, used = 0u, new_cap = pool->bucket_cap;
    for (i = 1u; i < pool->entry_count; ++i) used += pool->entries[i].state == 1u ? 1u : 0u;
    if (used >= new_cap / 20u * 7u) new_cap *= 2u;
    mask = new_cap - 1u;
    if (lnv_mul_overflow_size((size_t)new_cap, sizeof(uint32_t), &bytes)) return LNV_ERR_OUT_OF_MEMORY;
    nb = (uint32_t *)lnv_alloc(pool->alloc, bytes, LNV_ALIGNOF(uint32_t));
    if (nb == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(nb, 0, bytes);
    for (i = 1u; i < pool->entry_count; ++i) {
        if (pool->entries[i].state == 1u) {
            uint32_t b = (uint32_t)(pool->entries[i].hash & mask);
            while (nb[b] != 0u) b = (b + 1u) & mask;
            nb[b] = i;
        }
    }
    lnv_free(pool->alloc, pool->buckets, (size_t)pool->bucket_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    pool->buckets = nb;
    pool->bucket_cap = new_cap;
    pool->bucket_used = used;
    return LNV_OK;
}

LnvResult lnv_uival_intern_(LnvUiStrPool_ *pool, const char *s, size_t len, uint32_t *out_id)
{
    uint64_t hash;
    uint32_t mask, b, first_tomb = UINT32_MAX, idx;
    char *copy;
    *out_id = 0u;
    if (len == 0u || s == NULL) return LNV_OK;
    if (len > LNV_UI_MAX_STRING_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    if (!lnv_utf8_validate(s, len, NULL)) return LNV_ERR_INVALID_ARGUMENT;

    if ((pool->bucket_used + 1u) * 10u >= pool->bucket_cap * 7u) {
        LnvResult r = lnv_uival_pool_rehash_(pool);
        if (r != LNV_OK) return r;
    }

    hash = lnv_uival_fnv1a_(s, len);
    mask = pool->bucket_cap - 1u;
    b = (uint32_t)(hash & mask);
    for (;;) {
        uint32_t e = pool->buckets[b];
        if (e == 0u) break;
        if (e == UINT32_MAX) {
            if (first_tomb == UINT32_MAX) first_tomb = b;
        } else {
            LnvUiInternStr_ *ent = &pool->entries[e];
            if (ent->hash == hash && ent->len == (uint32_t)len && memcmp(ent->data, s, len) == 0) {
                ent->refcount++;
                *out_id = e;
                return LNV_OK;
            }
        }
        b = (b + 1u) & mask;
    }

    if (pool->total_bytes + len > LNV_UI_MAX_STRING_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    copy = lnv_uival_strdup_(pool->alloc, s, len);
    if (copy == NULL) return LNV_ERR_OUT_OF_MEMORY;

    if (pool->free_entry_head != 0u) {
        idx = pool->free_entry_head;
        pool->free_entry_head = pool->entries[idx].refcount;
    } else {
        if (pool->entry_count >= pool->entry_cap) {
            uint32_t new_cap = pool->entry_cap * 2u;
            size_t old_bytes, new_bytes;
            LnvUiInternStr_ *ne;
            if (lnv_mul_overflow_size((size_t)pool->entry_cap, sizeof(LnvUiInternStr_), &old_bytes) ||
                lnv_mul_overflow_size((size_t)new_cap, sizeof(LnvUiInternStr_), &new_bytes)) {
                lnv_free(pool->alloc, copy, len + 1u, 1u);
                return LNV_ERR_OUT_OF_MEMORY;
            }
            ne = (LnvUiInternStr_ *)lnv_realloc(pool->alloc, pool->entries, old_bytes, new_bytes,
                                                LNV_ALIGNOF(LnvUiInternStr_));
            if (ne == NULL) {
                lnv_free(pool->alloc, copy, len + 1u, 1u);
                return LNV_ERR_OUT_OF_MEMORY;
            }
            memset(ne + pool->entry_cap, 0, new_bytes - old_bytes);
            pool->entries = ne;
            pool->entry_cap = new_cap;
        }
        idx = pool->entry_count++;
    }

    pool->entries[idx].hash = hash;
    pool->entries[idx].data = copy;
    pool->entries[idx].len = (uint32_t)len;
    pool->entries[idx].refcount = 1u;
    pool->entries[idx].state = 1u;
    pool->total_bytes += len;
    if (first_tomb != UINT32_MAX) {
        pool->buckets[first_tomb] = idx;
    } else {
        pool->buckets[b] = idx;
        pool->bucket_used++;
    }
    *out_id = idx;
    return LNV_OK;
}

void lnv_uival_str_retain_(LnvUiStrPool_ *pool, uint32_t id)
{
    if (id == 0u || id >= pool->entry_count) return;
    if (pool->entries[id].state == 1u) pool->entries[id].refcount++;
}

void lnv_uival_str_release_(LnvUiStrPool_ *pool, uint32_t id)
{
    LnvUiInternStr_ *ent;
    uint32_t mask, b;
    if (id == 0u || id >= pool->entry_count) return;
    ent = &pool->entries[id];
    if (ent->state != 1u || ent->refcount == 0u) return;
    ent->refcount--;
    if (ent->refcount > 0u) return;

    mask = pool->bucket_cap - 1u;
    b = (uint32_t)(ent->hash & mask);
    while (pool->buckets[b] != 0u) {
        if (pool->buckets[b] == id) {
            pool->buckets[b] = UINT32_MAX;
            break;
        }
        b = (b + 1u) & mask;
    }
    if (pool->total_bytes >= ent->len) pool->total_bytes -= ent->len;
    lnv_free(pool->alloc, ent->data, (size_t)ent->len + 1u, 1u);
    ent->data = NULL;
    ent->len = 0u;
    ent->hash = 0u;
    ent->state = 2u;
    ent->refcount = pool->free_entry_head;
    pool->free_entry_head = id;
}

const char *lnv_uival_str_cstr_(const LnvUiStrPool_ *pool, uint32_t id, size_t *out_len)
{
    if (id == 0u || id >= pool->entry_count || pool->entries[id].state != 1u) {
        if (out_len != NULL) *out_len = 0u;
        return "";
    }
    if (out_len != NULL) *out_len = pool->entries[id].len;
    return pool->entries[id].data;
}

/* ==== Value Validation, Deep-Copy, Equality ================================================== */

#define LNV_UIVAL_BRUSH_KIND_(b) ((b)->kind & ~LNV_PAINT_WIDE)

/* The bytes of the first `count` stops: they are LnvWideStop if the kind has LNV_PAINT_WIDE. */
static size_t lnv_uival_stops_size_(const LnvPaint *b, uint32_t count)
{
    LNV_STATIC_ASSERT(LNV_ALIGNOF(LnvWideStop) == LNV_ALIGNOF(LnvGradientStop), "stops of both kinds are allocated alike");
    return (size_t)count * ((b->kind & LNV_PAINT_WIDE) != 0u ? sizeof(LnvWideStop) : sizeof(LnvGradientStop));
}

LnvResult lnv_uival_copy_brush_(const LnvAllocator *alloc, const LnvPaint *src, LnvPaint *dst)
{
    LnvGradientStop *stops;
    *dst = *src;
    dst->stops = NULL;
    dst->stop_count = 0u;
    if (LNV_UIVAL_BRUSH_KIND_(src) == LNV_PAINT_SOLID || src->stops == NULL || src->stop_count == 0u) return LNV_OK;
    LNV_ASSERT(src->stop_count <= LNV_CANVAS_MAX_GRADIENT_STOPS);
    stops = (LnvGradientStop *)lnv_alloc(alloc, lnv_uival_stops_size_(src, src->stop_count), LNV_ALIGNOF(LnvGradientStop));
    if (stops == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memcpy(stops, src->stops, lnv_uival_stops_size_(src, src->stop_count));
    dst->stops = stops;
    dst->stop_count = src->stop_count;
    return LNV_OK;
}

void lnv_uival_free_brush_(const LnvAllocator *alloc, LnvPaint *brush)
{
    if (brush->stops != NULL) {
        lnv_free(alloc, (void *)(uintptr_t)brush->stops, lnv_uival_stops_size_(brush, brush->stop_count), LNV_ALIGNOF(LnvGradientStop));
    }
    brush->stops = NULL;
    brush->stop_count = 0u;
}

static bool lnv_uival_same_brush_(const LnvPaint *a, const LnvPaint *b)
{
    if (a->kind != b->kind || a->spread != b->spread || a->stop_count != b->stop_count || a->color.r != b->color.r ||
        a->color.g != b->color.g || a->color.b != b->color.b || a->color.a != b->color.a) {
        return false;
    }
    if (a->kind == LNV_PAINT_SOLID) return true;
    return a->p0.x == b->p0.x && a->p0.y == b->p0.y && a->p1.x == b->p1.x && a->p1.y == b->p1.y && a->radius == b->radius &&
           a->angle == b->angle && (LNV_UIVAL_BRUSH_KIND_(a) == LNV_PAINT_SOLID || a->stop_count == 0u ||   /* a solid one may have any `stops` */
                                 memcmp(a->stops, b->stops, lnv_uival_stops_size_(a, a->stop_count)) == 0);
}

/* A BRUSH or a COLOR_WIDE. */
static LnvResult lnv_uival_validate_color_(const LnvValue *val)
{
    const LnvPaint *b = &val->u.brush;
    if (val->type == LNV_VALUE_COLOR_WIDE) {
        const LnvColor *c = &val->u.wide.color;
        return lnv_uival_finite_(c->r) && lnv_uival_finite_(c->g) && lnv_uival_finite_(c->b) && c->a >= 0.0f && c->a <= 1.0f
                   ? LNV_OK : LNV_ERR_INVALID_ARGUMENT;
    }
    if (LNV_UIVAL_BRUSH_KIND_(b) > LNV_PAINT_CONIC_GRADIENT || b->spread > LNV_GRADIENT_REFLECT || !lnv_uival_finite_(b->p0.x) ||
        !lnv_uival_finite_(b->p0.y) || !lnv_uival_finite_(b->p1.x) || !lnv_uival_finite_(b->p1.y) || !lnv_uival_finite_(b->radius) ||
        !lnv_uival_finite_(b->angle)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (LNV_UIVAL_BRUSH_KIND_(b) != LNV_PAINT_SOLID) {
        float last = 0.0f;
        uint32_t i;
        if (b->stop_count < 2u || b->stop_count > LNV_CANVAS_MAX_GRADIENT_STOPS || b->stops == NULL) return LNV_ERR_INVALID_ARGUMENT;
        for (i = 0u; i < b->stop_count; ++i) {   /* an LnvWideStop begins with an LnvGradientStop */
            const LnvGradientStop *stop = (const LnvGradientStop *)(const void *)((const uint8_t *)b->stops + lnv_uival_stops_size_(b, i));
            if (!(stop->offset >= last && stop->offset <= 1.0f)) return LNV_ERR_INVALID_ARGUMENT;
            last = stop->offset;
        }
    }
    return LNV_OK;
}

LnvColor8 lnv_uival_color8_(const LnvValue *v, LnvColor8 other)
{
    if (v->type == LNV_VALUE_COLOR) return v->u.color;
    if (v->type == LNV_VALUE_COLOR_WIDE) return v->u.wide.nearest;
    return v->type == LNV_VALUE_BRUSH && LNV_UIVAL_BRUSH_KIND_(&v->u.brush) == LNV_PAINT_SOLID ? v->u.brush.color : other;
}

/* Without lnv_paint_wide: it brings the search for the nearest color with it, and that has been done. */
void lnv_uival_wide_to_brush_(LnvValue *v)
{
    LnvPaint p;
    if (v->type != LNV_VALUE_COLOR_WIDE) return;
    p = lnv_paint_solid(v->u.wide.nearest);
    p.kind |= LNV_PAINT_WIDE;
    p.p0 = lnv_vec2(v->u.wide.color.r, v->u.wide.color.g);
    p.p1 = lnv_vec2(v->u.wide.color.b, v->u.wide.color.a);
    v->type = LNV_VALUE_BRUSH;
    v->u.brush = p;
}

LNV_STATIC_ASSERT(sizeof(((LnvValue *)0)->u) == sizeof(LnvPaint), "a new kind of value must not grow LnvValue");

LnvResult lnv_uival_refuse_(const LnvUi *ui, LnvResult r, const char *what, const LnvUiPropEntry_ *p, const LnvValue *v)
{
    if (r == LNV_ERR_OUT_OF_MEMORY) return r;
    if (v->type != p->type) {
        return lnv_ui_fail_(ui, r, "%s of property '%s' has the type %u, not %u (LNV_VALUE_*)", what, p->name, (unsigned)v->type,
                            (unsigned)p->type);
    }
    if (v->type == LNV_VALUE_SHADOWS || v->type == LNV_VALUE_FILTERS) return r; /* it has been said which one of them, and why */
    if (v->type == LNV_VALUE_INT32 || v->type == LNV_VALUE_FLOAT) {
        return lnv_ui_fail_(ui, r, "%s of property '%s' is %g, not within %g to %g", what, p->name,
                            v->type == LNV_VALUE_FLOAT ? (double)v->u.f : (double)v->u.i, (double)p->min_value, (double)p->max_value);
    }
    if (v->type == LNV_VALUE_ENUM || v->type == LNV_VALUE_FLAGS) {
        return lnv_ui_fail_(ui, r, "%s of property '%s' is 0x%x, but there are only %u value_names", what, p->name,
                            (unsigned)v->u.bits, (unsigned)p->value_name_count);
    }
    return lnv_ui_fail_(ui, r, "%s of property '%s' is not a valid value", what, p->name);
}

LnvResult lnv_uival_validate_(const LnvUi *ui, const LnvUiPropEntry_ *prop, const LnvValue *val)
{
    uint32_t i;
    if (val == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (val->type != prop->type && !(val->type == LNV_VALUE_COLOR_WIDE && (prop->type == LNV_VALUE_COLOR || prop->type == LNV_VALUE_BRUSH))) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    switch (val->type) {
    case LNV_VALUE_BOOL:
    case LNV_VALUE_COLOR:
    case LNV_VALUE_IMAGE:
    case LNV_VALUE_NODE:
    case LNV_VALUE_COMMAND:
        return LNV_OK;
    case LNV_VALUE_INT32:
        if ((float)val->u.i < prop->min_value || (float)val->u.i > prop->max_value) return LNV_ERR_INVALID_ARGUMENT;
        return LNV_OK;
    case LNV_VALUE_FLOAT:
        if (!lnv_uival_finite_(val->u.f)) return LNV_ERR_INVALID_ARGUMENT;
        if (val->u.f < prop->min_value || val->u.f > prop->max_value) return LNV_ERR_INVALID_ARGUMENT;
        return LNV_OK;
    case LNV_VALUE_LENGTH:
        if (val->u.length.unit > LNV_UNIT_AUTO) return LNV_ERR_INVALID_ARGUMENT;
        if (val->u.length.unit != LNV_UNIT_AUTO && !lnv_uival_finite_(val->u.length.value)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        if (prop->id == LNV_PROP_SPLIT_VIEW_MIN_SIZE) {
            if (val->u.length.unit == LNV_UNIT_FILL || val->u.length.unit == LNV_UNIT_AUTO ||
                val->u.length.value < 0.0f) {
                return LNV_ERR_INVALID_ARGUMENT;
            }
        } else if (prop->id == LNV_PROP_SPLIT_VIEW_MAX_SIZE) {
            if (val->u.length.unit == LNV_UNIT_FILL ||
                (val->u.length.unit != LNV_UNIT_AUTO && val->u.length.value < 0.0f)) {
                return LNV_ERR_INVALID_ARGUMENT;
            }
        }
        return LNV_OK;
    case LNV_VALUE_STRING:
        if (val->u.str.len > LNV_UI_MAX_STRING_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
        if (val->u.str.len > 0u && val->u.str.ptr == NULL) return LNV_ERR_INVALID_ARGUMENT;
        if (val->u.str.len > 0u && !lnv_utf8_validate(val->u.str.ptr, val->u.str.len, NULL)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        if (prop->id == LNV_PROP_FONT_FEATURES) {
            LnvFontFeature features[LNV_UI_MAX_FONT_FEATURES];
            uint32_t count = 0u;
            if (!lnv_uitext_parse_features_(val->u.str.ptr, val->u.str.len, features, &count)) {
                return LNV_ERR_INVALID_ARGUMENT;
            }
        } else if (prop->id == LNV_PROP_DROP_TYPES) {
            uint32_t entries = 1u, k = 0u;
            if (val->u.str.len > LNV_UI_MAX_DROP_TYPES_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
            while (k < (uint32_t)val->u.str.len) entries += val->u.str.ptr[k++] == ',';
            if (entries > LNV_UI_MAX_DROP_TYPES) return LNV_ERR_LIMIT_EXCEEDED;
        }
        return LNV_OK;
    case LNV_VALUE_ENUM:
        if (prop->value_name_count > 0u && val->u.bits >= prop->value_name_count) return LNV_ERR_INVALID_ARGUMENT;
        return LNV_OK;
    case LNV_VALUE_FLAGS:
        if (prop->value_name_count < 32u) {
            uint32_t valid_mask = (prop->value_name_count == 0u) ? 0u : ((1u << prop->value_name_count) - 1u);
            if ((val->u.bits & ~valid_mask) != 0u) return LNV_ERR_INVALID_ARGUMENT;
        }
        return LNV_OK;
    case LNV_VALUE_THICKNESS:
        if (!lnv_uival_finite_(val->u.thickness.left) || !lnv_uival_finite_(val->u.thickness.top) ||
            !lnv_uival_finite_(val->u.thickness.right) || !lnv_uival_finite_(val->u.thickness.bottom)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        return LNV_OK;
    case LNV_VALUE_CORNER_RADII:
        if (!lnv_uival_finite_(val->u.radii.top_left) || !lnv_uival_finite_(val->u.radii.top_right) ||
            !lnv_uival_finite_(val->u.radii.bottom_right) || !lnv_uival_finite_(val->u.radii.bottom_left)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        return LNV_OK;
    case LNV_VALUE_SIZE:
    case LNV_VALUE_POINT:
        if (!lnv_uival_finite_(val->u.vec2.x) || !lnv_uival_finite_(val->u.vec2.y)) return LNV_ERR_INVALID_ARGUMENT;
        return LNV_OK;
    case LNV_VALUE_TRANSFORM:
        for (i = 0u; i < 9u; ++i) {
            if (!lnv_uival_finite_(val->u.transform.m[i])) return LNV_ERR_INVALID_ARGUMENT;
        }
        return LNV_OK;
    case LNV_VALUE_COLOR_WIDE:
    case LNV_VALUE_BRUSH:
        return lnv_uival_validate_color_(val);
    case LNV_VALUE_DURATION:
        return val->u.duration_ns >= 0 ? LNV_OK : LNV_ERR_INVALID_ARGUMENT;
    case LNV_VALUE_EASING:
        return lnv_ease_validate(&val->u.easing);
    case LNV_VALUE_TRACKS:
        if (val->u.tracks.count > 262144u) return LNV_ERR_LIMIT_EXCEEDED;
        if (val->u.tracks.count > 0u && val->u.tracks.items == NULL) return LNV_ERR_INVALID_ARGUMENT;
        for (i = 0u; i < val->u.tracks.count; ++i) {
            const LnvGridTrack *t = &val->u.tracks.items[i];
            if (t->size.unit > LNV_UNIT_AUTO) return LNV_ERR_INVALID_ARGUMENT;
            if (t->size.unit != LNV_UNIT_AUTO && !lnv_uival_finite_(t->size.value)) return LNV_ERR_INVALID_ARGUMENT;
            if (isnan(t->min_size) || isnan(t->max_size) || t->min_size < 0.0f || t->max_size < t->min_size) {
                return LNV_ERR_INVALID_ARGUMENT;
            }
            if (t->shared_group != NULL) {
                size_t slen = strlen(t->shared_group);
                if (slen > LNV_UI_MAX_STRING_BYTES || !lnv_utf8_validate(t->shared_group, slen, NULL)) {
                    return LNV_ERR_INVALID_ARGUMENT;
                }
            }
        }
        return LNV_OK;
    case LNV_VALUE_SHADOWS:
    case LNV_VALUE_FILTERS:
        return lnv_uifx_validate_(ui, val);
    default:
        return LNV_ERR_INVALID_ARGUMENT;
    }
}

void lnv_uival_free_(LnvUi *ui, LnvUiStoredVal_ *v)
{
    uint32_t i;
    if (v == NULL) return;
    if (v->type == LNV_VALUE_STRING) {
        lnv_uival_str_release_(&ui->strings, v->u.str_id);
    } else if (v->type == LNV_VALUE_BRUSH) {
        lnv_uival_free_brush_(ui->alloc, &v->u.brush);
    } else if (v->type == LNV_VALUE_TRACKS) {
        if (v->u.tracks.items != NULL) {
            for (i = 0u; i < v->u.tracks.count; ++i) {
                lnv_uival_str_release_(&ui->strings, v->u.tracks.items[i].shared_group_str);
            }
            lnv_free(ui->alloc, v->u.tracks.items, (size_t)v->u.tracks.count * sizeof(LnvUiStoredTrack_),
                     LNV_ALIGNOF(LnvUiStoredTrack_));
        }
        if (v->u.tracks.view != NULL) {
            lnv_free(ui->alloc, v->u.tracks.view, (size_t)v->u.tracks.count * sizeof(LnvGridTrack),
                     LNV_ALIGNOF(LnvGridTrack));
        }
    } else if (v->type == LNV_VALUE_SHADOWS && v->u.shadows.items != NULL) {
        lnv_free(ui->alloc, v->u.shadows.items, (size_t)v->u.shadows.count * sizeof(LnvUiShadow), LNV_ALIGNOF(LnvUiShadow));
    } else if (v->type == LNV_VALUE_FILTERS && v->u.filters.items != NULL) {
        lnv_free(ui->alloc, v->u.filters.items, (size_t)v->u.filters.count * sizeof(LnvFilterOp), LNV_ALIGNOF(LnvFilterOp));
    }
    memset(v, 0, sizeof(*v));
}

LnvResult lnv_uival_copy_in_(LnvUi *ui, const LnvValue *src, LnvUiStoredVal_ *dst)
{
    LnvUiStoredVal_ tmp;
    uint32_t i;
    memset(&tmp, 0, sizeof(tmp));
    tmp.type = src->type;
    switch (src->type) {
    case LNV_VALUE_NONE: break;
    case LNV_VALUE_BOOL: tmp.u.b = src->u.b; break;
    case LNV_VALUE_INT32: tmp.u.i = src->u.i; break;
    case LNV_VALUE_FLOAT: tmp.u.f = src->u.f; break;
    case LNV_VALUE_LENGTH: tmp.u.length = src->u.length; break;
    case LNV_VALUE_COLOR: tmp.u.color = src->u.color; break;
    case LNV_VALUE_STRING: {
        LnvResult r = lnv_uival_intern_(&ui->strings, src->u.str.ptr, src->u.str.len, &tmp.u.str_id);
        if (r != LNV_OK) return r;
        break;
    }
    case LNV_VALUE_ENUM:
    case LNV_VALUE_FLAGS: tmp.u.bits = src->u.bits; break;
    case LNV_VALUE_THICKNESS: tmp.u.thickness = src->u.thickness; break;
    case LNV_VALUE_CORNER_RADII: tmp.u.radii = src->u.radii; break;
    case LNV_VALUE_SIZE:
    case LNV_VALUE_POINT: tmp.u.vec2 = src->u.vec2; break;
    case LNV_VALUE_TRANSFORM: tmp.u.transform = src->u.transform; break;
    case LNV_VALUE_IMAGE: tmp.u.image = src->u.image; break;
    case LNV_VALUE_BRUSH: {
        LnvResult r = lnv_uival_copy_brush_(ui->alloc, &src->u.brush, &tmp.u.brush);
        if (r != LNV_OK) return r;
        break;
    }
    case LNV_VALUE_COLOR_WIDE:
        tmp.u.wide.color = src->u.wide.color;
        tmp.u.wide.nearest = src->u.wide.nearest;
        ui->has_wide = true;
        break;
    case LNV_VALUE_DURATION: tmp.u.duration_ns = src->u.duration_ns; break;
    case LNV_VALUE_EASING: tmp.u.easing = src->u.easing; break;
    case LNV_VALUE_NODE: tmp.u.node = src->u.node; break;
    case LNV_VALUE_COMMAND: tmp.u.command = src->u.command; break;
    case LNV_VALUE_TRACKS:
        if (src->u.tracks.count > 0u) {
            size_t b_items, b_view;
            if (lnv_mul_overflow_size((size_t)src->u.tracks.count, sizeof(LnvUiStoredTrack_), &b_items) ||
                lnv_mul_overflow_size((size_t)src->u.tracks.count, sizeof(LnvGridTrack), &b_view)) {
                return LNV_ERR_OUT_OF_MEMORY;
            }
            tmp.u.tracks.items = (LnvUiStoredTrack_ *)lnv_alloc(ui->alloc, b_items, LNV_ALIGNOF(LnvUiStoredTrack_));
            tmp.u.tracks.view = (LnvGridTrack *)lnv_alloc(ui->alloc, b_view, LNV_ALIGNOF(LnvGridTrack));
            if (tmp.u.tracks.items == NULL || tmp.u.tracks.view == NULL) {
                if (tmp.u.tracks.items != NULL) lnv_free(ui->alloc, tmp.u.tracks.items, b_items, LNV_ALIGNOF(LnvUiStoredTrack_));
                if (tmp.u.tracks.view != NULL) lnv_free(ui->alloc, tmp.u.tracks.view, b_view, LNV_ALIGNOF(LnvGridTrack));
                return LNV_ERR_OUT_OF_MEMORY;
            }
            memset(tmp.u.tracks.items, 0, b_items);
            tmp.u.tracks.count = src->u.tracks.count;
            for (i = 0u; i < src->u.tracks.count; ++i) {
                const LnvGridTrack *st = &src->u.tracks.items[i];
                uint32_t gid = 0u;
                if (st->shared_group != NULL && st->shared_group[0] != '\0') {
                    LnvResult r = lnv_uival_intern_(&ui->strings, st->shared_group, strlen(st->shared_group), &gid);
                    if (r != LNV_OK) {
                        lnv_uival_free_(ui, &tmp);
                        return r;
                    }
                }
                tmp.u.tracks.items[i].size = st->size;
                tmp.u.tracks.items[i].min_size = st->min_size;
                tmp.u.tracks.items[i].max_size = st->max_size;
                tmp.u.tracks.items[i].shared_group_str = gid;
                tmp.u.tracks.view[i].size = st->size;
                tmp.u.tracks.view[i].min_size = st->min_size;
                tmp.u.tracks.view[i].max_size = st->max_size;
                tmp.u.tracks.view[i].shared_group = gid != 0u ? lnv_uival_str_cstr_(&ui->strings, gid, NULL) : NULL;
            }
        }
        break;
    case LNV_VALUE_SHADOWS:   /* the counts are small, see lnv_uifx_validate_ */
        if (src->u.shadows.count > 0u) {
            size_t bytes = (size_t)src->u.shadows.count * sizeof(LnvUiShadow);
            tmp.u.shadows.items = (LnvUiShadow *)lnv_alloc(ui->alloc, bytes, LNV_ALIGNOF(LnvUiShadow));
            if (tmp.u.shadows.items == NULL) return LNV_ERR_OUT_OF_MEMORY;
            memcpy(tmp.u.shadows.items, src->u.shadows.items, bytes);
            tmp.u.shadows.count = src->u.shadows.count;
        }
        break;
    case LNV_VALUE_FILTERS:
        if (src->u.filters.count > 0u) {
            size_t bytes = (size_t)src->u.filters.count * sizeof(LnvFilterOp);
            tmp.u.filters.items = (LnvFilterOp *)lnv_alloc(ui->alloc, bytes, LNV_ALIGNOF(LnvFilterOp));
            if (tmp.u.filters.items == NULL) return LNV_ERR_OUT_OF_MEMORY;
            memcpy(tmp.u.filters.items, src->u.filters.items, bytes);
            tmp.u.filters.count = src->u.filters.count;
        }
        break;
    default:
        return LNV_ERR_INVALID_ARGUMENT;
    }
    lnv_uival_free_(ui, dst);
    *dst = tmp;
    return LNV_OK;
}

void lnv_uival_materialize_(const LnvUi *ui, const LnvUiStoredVal_ *src, LnvValue *dst)
{
    memset(dst, 0, sizeof(*dst));
    dst->type = src->type;
    switch (src->type) {
    case LNV_VALUE_NONE: break;
    case LNV_VALUE_BOOL: dst->u.b = src->u.b; break;
    case LNV_VALUE_INT32: dst->u.i = src->u.i; break;
    case LNV_VALUE_FLOAT: dst->u.f = src->u.f; break;
    case LNV_VALUE_LENGTH: dst->u.length = src->u.length; break;
    case LNV_VALUE_COLOR: dst->u.color = src->u.color; break;
    case LNV_VALUE_STRING:
        dst->u.str.ptr = lnv_uival_str_cstr_(&ui->strings, src->u.str_id, &dst->u.str.len);
        break;
    case LNV_VALUE_ENUM:
    case LNV_VALUE_FLAGS: dst->u.bits = src->u.bits; break;
    case LNV_VALUE_THICKNESS: dst->u.thickness = src->u.thickness; break;
    case LNV_VALUE_CORNER_RADII: dst->u.radii = src->u.radii; break;
    case LNV_VALUE_SIZE:
    case LNV_VALUE_POINT: dst->u.vec2 = src->u.vec2; break;
    case LNV_VALUE_TRANSFORM: dst->u.transform = src->u.transform; break;
    case LNV_VALUE_IMAGE: dst->u.image = src->u.image; break;
    case LNV_VALUE_BRUSH: dst->u.brush = src->u.brush; break;
    case LNV_VALUE_COLOR_WIDE:
        dst->u.wide.color = src->u.wide.color;
        dst->u.wide.nearest = src->u.wide.nearest;
        break;
    case LNV_VALUE_DURATION: dst->u.duration_ns = src->u.duration_ns; break;
    case LNV_VALUE_EASING: dst->u.easing = src->u.easing; break;
    case LNV_VALUE_NODE: dst->u.node = src->u.node; break;
    case LNV_VALUE_COMMAND: dst->u.command = src->u.command; break;
    case LNV_VALUE_TRACKS:
        dst->u.tracks.items = src->u.tracks.view;
        dst->u.tracks.count = src->u.tracks.count;
        break;
    case LNV_VALUE_SHADOWS:
        dst->u.shadows.items = src->u.shadows.items;
        dst->u.shadows.count = src->u.shadows.count;
        break;
    case LNV_VALUE_FILTERS:
        dst->u.filters.items = src->u.filters.items;
        dst->u.filters.count = src->u.filters.count;
        break;
    default:
        break;
    }
}

bool lnv_uival_equals_(const LnvUiStoredVal_ *a, const LnvUiStoredVal_ *b)
{
    uint32_t i;
    if (a->type != b->type) return false;
    switch (a->type) {
    case LNV_VALUE_NONE: return true;
    case LNV_VALUE_BOOL: return a->u.b == b->u.b;
    case LNV_VALUE_INT32: return a->u.i == b->u.i;
    case LNV_VALUE_FLOAT: return a->u.f == b->u.f;
    case LNV_VALUE_LENGTH:
        if (a->u.length.unit != b->u.length.unit) return false;
        return a->u.length.unit == LNV_UNIT_AUTO || a->u.length.value == b->u.length.value;
    case LNV_VALUE_COLOR:
        return a->u.color.r == b->u.color.r && a->u.color.g == b->u.color.g &&
               a->u.color.b == b->u.color.b && a->u.color.a == b->u.color.a;
    case LNV_VALUE_STRING: return a->u.str_id == b->u.str_id;
    case LNV_VALUE_ENUM:
    case LNV_VALUE_FLAGS: return a->u.bits == b->u.bits;
    case LNV_VALUE_THICKNESS:
        return a->u.thickness.left == b->u.thickness.left && a->u.thickness.top == b->u.thickness.top &&
               a->u.thickness.right == b->u.thickness.right && a->u.thickness.bottom == b->u.thickness.bottom;
    case LNV_VALUE_CORNER_RADII:
        return a->u.radii.top_left == b->u.radii.top_left && a->u.radii.top_right == b->u.radii.top_right &&
               a->u.radii.bottom_right == b->u.radii.bottom_right && a->u.radii.bottom_left == b->u.radii.bottom_left;
    case LNV_VALUE_SIZE:
    case LNV_VALUE_POINT:
        return a->u.vec2.x == b->u.vec2.x && a->u.vec2.y == b->u.vec2.y;
    case LNV_VALUE_TRANSFORM:
        for (i = 0u; i < 9u; ++i) {
            if (a->u.transform.m[i] != b->u.transform.m[i]) return false;
        }
        return true;
    case LNV_VALUE_IMAGE: return a->u.image.id == b->u.image.id;
    case LNV_VALUE_BRUSH: return lnv_uival_same_brush_(&a->u.brush, &b->u.brush);
    case LNV_VALUE_COLOR_WIDE: return memcmp(&a->u.wide.color, &b->u.wide.color, sizeof(LnvColor)) == 0;
    case LNV_VALUE_DURATION: return a->u.duration_ns == b->u.duration_ns;
    case LNV_VALUE_EASING:
        return a->u.easing.kind == b->u.easing.kind && a->u.easing.x1 == b->u.easing.x1 &&
               a->u.easing.y1 == b->u.easing.y1 && a->u.easing.x2 == b->u.easing.x2 &&
               a->u.easing.y2 == b->u.easing.y2 && a->u.easing.step_count == b->u.easing.step_count &&
               a->u.easing.step_pos == b->u.easing.step_pos;
    case LNV_VALUE_NODE: return a->u.node.id == b->u.node.id;
    case LNV_VALUE_COMMAND: return a->u.command.id == b->u.command.id;
    case LNV_VALUE_TRACKS:
        if (a->u.tracks.count != b->u.tracks.count) return false;
        for (i = 0u; i < a->u.tracks.count; ++i) {
            const LnvUiStoredTrack_ *ta = &a->u.tracks.items[i];
            const LnvUiStoredTrack_ *tb = &b->u.tracks.items[i];
            if (ta->size.unit != tb->size.unit || ta->size.value != tb->size.value ||
                ta->min_size != tb->min_size || ta->max_size != tb->max_size ||
                ta->shared_group_str != tb->shared_group_str) {
                return false;
            }
        }
        return true;
    case LNV_VALUE_SHADOWS:
    case LNV_VALUE_FILTERS: {
        LnvValue va = a->type == LNV_VALUE_SHADOWS ? lnv_value_shadows(a->u.shadows.items, a->u.shadows.count)
                                                   : lnv_value_filters(a->u.filters.items, a->u.filters.count);
        LnvValue vb = b->type == LNV_VALUE_SHADOWS ? lnv_value_shadows(b->u.shadows.items, b->u.shadows.count)
                                                   : lnv_value_filters(b->u.filters.items, b->u.filters.count);
        return lnv_uifx_equals_(&va, &vb);
    }
    default:
        return false;
    }
}

bool lnv_uival_utf8_valid_(const char *s, size_t len)
{
    if (len == 0u) return true;
    if (s == NULL) return false;
    return lnv_utf8_validate(s, len, NULL);
}

LnvResult lnv_uival_validate_raw_(const LnvValue *val)
{
    uint32_t i;
    if (val == NULL) return LNV_ERR_INVALID_ARGUMENT;
    switch (val->type) {
    case LNV_VALUE_NONE:
    case LNV_VALUE_BOOL:
    case LNV_VALUE_INT32:
    case LNV_VALUE_COLOR:
    case LNV_VALUE_ENUM:
    case LNV_VALUE_FLAGS:
    case LNV_VALUE_IMAGE:
    case LNV_VALUE_NODE:
    case LNV_VALUE_COMMAND:
        return LNV_OK;
    case LNV_VALUE_FLOAT:
        return lnv_uival_finite_(val->u.f) ? LNV_OK : LNV_ERR_INVALID_ARGUMENT;
    case LNV_VALUE_LENGTH:
        if (val->u.length.unit > LNV_UNIT_AUTO) return LNV_ERR_INVALID_ARGUMENT;
        if (val->u.length.unit != LNV_UNIT_AUTO && !lnv_uival_finite_(val->u.length.value)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        return LNV_OK;
    case LNV_VALUE_STRING:
        if (val->u.str.len > LNV_UI_MAX_STRING_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
        if (val->u.str.len > 0u && val->u.str.ptr == NULL) return LNV_ERR_INVALID_ARGUMENT;
        if (!lnv_uival_utf8_valid_(val->u.str.ptr, val->u.str.len)) return LNV_ERR_INVALID_ARGUMENT;
        return LNV_OK;
    case LNV_VALUE_THICKNESS:
        if (!lnv_uival_finite_(val->u.thickness.left) || !lnv_uival_finite_(val->u.thickness.top) ||
            !lnv_uival_finite_(val->u.thickness.right) || !lnv_uival_finite_(val->u.thickness.bottom)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        return LNV_OK;
    case LNV_VALUE_CORNER_RADII:
        if (!lnv_uival_finite_(val->u.radii.top_left) || !lnv_uival_finite_(val->u.radii.top_right) ||
            !lnv_uival_finite_(val->u.radii.bottom_right) || !lnv_uival_finite_(val->u.radii.bottom_left)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        return LNV_OK;
    case LNV_VALUE_SIZE:
    case LNV_VALUE_POINT:
        return (lnv_uival_finite_(val->u.vec2.x) && lnv_uival_finite_(val->u.vec2.y)) ? LNV_OK
                                                                                       : LNV_ERR_INVALID_ARGUMENT;
    case LNV_VALUE_TRANSFORM:
        for (i = 0u; i < 9u; ++i) {
            if (!lnv_uival_finite_(val->u.transform.m[i])) return LNV_ERR_INVALID_ARGUMENT;
        }
        return LNV_OK;
    case LNV_VALUE_COLOR_WIDE:
    case LNV_VALUE_BRUSH:
        return lnv_uival_validate_color_(val);
    case LNV_VALUE_DURATION:
        return val->u.duration_ns >= 0 ? LNV_OK : LNV_ERR_INVALID_ARGUMENT;
    case LNV_VALUE_EASING:
        return lnv_ease_validate(&val->u.easing);
    case LNV_VALUE_TRACKS:
        if (val->u.tracks.count > 262144u) return LNV_ERR_LIMIT_EXCEEDED;
        if (val->u.tracks.count > 0u && val->u.tracks.items == NULL) return LNV_ERR_INVALID_ARGUMENT;
        for (i = 0u; i < val->u.tracks.count; ++i) {
            const LnvGridTrack *t = &val->u.tracks.items[i];
            if (t->size.unit > LNV_UNIT_AUTO) return LNV_ERR_INVALID_ARGUMENT;
            if (t->size.unit != LNV_UNIT_AUTO && !lnv_uival_finite_(t->size.value)) return LNV_ERR_INVALID_ARGUMENT;
            if (isnan(t->min_size) || isnan(t->max_size) || t->min_size < 0.0f || t->max_size < t->min_size) {
                return LNV_ERR_INVALID_ARGUMENT;
            }
            if (t->shared_group != NULL) {
                size_t slen = strlen(t->shared_group);
                if (slen > LNV_UI_MAX_STRING_BYTES || !lnv_utf8_validate(t->shared_group, slen, NULL)) {
                    return LNV_ERR_INVALID_ARGUMENT;
                }
            }
        }
        return LNV_OK;
    case LNV_VALUE_SHADOWS:
    case LNV_VALUE_FILTERS:
        return lnv_uifx_validate_(NULL, val);
    default:
        return LNV_ERR_INVALID_ARGUMENT;
    }
}

bool lnv_uival_pub_equals_(const LnvValue *a, const LnvValue *b)
{
    uint32_t i;
    if (a->type != b->type) return false;
    switch (a->type) {
    case LNV_VALUE_NONE: return true;
    case LNV_VALUE_BOOL: return a->u.b == b->u.b;
    case LNV_VALUE_INT32: return a->u.i == b->u.i;
    case LNV_VALUE_FLOAT: return a->u.f == b->u.f;
    case LNV_VALUE_LENGTH:
        if (a->u.length.unit != b->u.length.unit) return false;
        return a->u.length.unit == LNV_UNIT_AUTO || a->u.length.value == b->u.length.value;
    case LNV_VALUE_COLOR:
        return a->u.color.r == b->u.color.r && a->u.color.g == b->u.color.g &&
               a->u.color.b == b->u.color.b && a->u.color.a == b->u.color.a;
    case LNV_VALUE_STRING:
        if (a->u.str.len != b->u.str.len) return false;
        if (a->u.str.len == 0u) return true;
        return memcmp(a->u.str.ptr, b->u.str.ptr, a->u.str.len) == 0;
    case LNV_VALUE_ENUM:
    case LNV_VALUE_FLAGS: return a->u.bits == b->u.bits;
    case LNV_VALUE_THICKNESS:
        return a->u.thickness.left == b->u.thickness.left && a->u.thickness.top == b->u.thickness.top &&
               a->u.thickness.right == b->u.thickness.right && a->u.thickness.bottom == b->u.thickness.bottom;
    case LNV_VALUE_CORNER_RADII:
        return a->u.radii.top_left == b->u.radii.top_left && a->u.radii.top_right == b->u.radii.top_right &&
               a->u.radii.bottom_right == b->u.radii.bottom_right && a->u.radii.bottom_left == b->u.radii.bottom_left;
    case LNV_VALUE_SIZE:
    case LNV_VALUE_POINT:
        return a->u.vec2.x == b->u.vec2.x && a->u.vec2.y == b->u.vec2.y;
    case LNV_VALUE_TRANSFORM:
        for (i = 0u; i < 9u; ++i) {
            if (a->u.transform.m[i] != b->u.transform.m[i]) return false;
        }
        return true;
    case LNV_VALUE_IMAGE: return a->u.image.id == b->u.image.id;
    case LNV_VALUE_BRUSH: return lnv_uival_same_brush_(&a->u.brush, &b->u.brush);
    case LNV_VALUE_COLOR_WIDE: return memcmp(&a->u.wide.color, &b->u.wide.color, sizeof(LnvColor)) == 0;
    case LNV_VALUE_DURATION: return a->u.duration_ns == b->u.duration_ns;
    case LNV_VALUE_EASING:
        return a->u.easing.kind == b->u.easing.kind && a->u.easing.x1 == b->u.easing.x1 &&
               a->u.easing.y1 == b->u.easing.y1 && a->u.easing.x2 == b->u.easing.x2 &&
               a->u.easing.y2 == b->u.easing.y2 && a->u.easing.step_count == b->u.easing.step_count &&
               a->u.easing.step_pos == b->u.easing.step_pos;
    case LNV_VALUE_NODE: return a->u.node.id == b->u.node.id;
    case LNV_VALUE_COMMAND: return a->u.command.id == b->u.command.id;
    case LNV_VALUE_TRACKS:
        if (a->u.tracks.count != b->u.tracks.count) return false;
        for (i = 0u; i < a->u.tracks.count; ++i) {
            const LnvGridTrack *ta = &a->u.tracks.items[i];
            const LnvGridTrack *tb = &b->u.tracks.items[i];
            if (ta->size.unit != tb->size.unit || ta->size.value != tb->size.value ||
                ta->min_size != tb->min_size || ta->max_size != tb->max_size) {
                return false;
            }
            if ((ta->shared_group == NULL) != (tb->shared_group == NULL)) return false;
            if (ta->shared_group != NULL && strcmp(ta->shared_group, tb->shared_group) != 0) return false;
        }
        return true;
    case LNV_VALUE_SHADOWS:
    case LNV_VALUE_FILTERS:
        return lnv_uifx_equals_(a, b);
    default:
        return false;
    }
}

/* ==== Animation Value Conversion (RFC-0011 §4.4) ============================================= */

static LnvTransform2D lnv_uival_mat3_decompose_(const LnvMat3 *m)
{
    /* Column-major LnvMat3: col0=(m0,m1), col1=(m3,m4), col2=(m6,m7). */
    LnvTransform2D tr;
    float a = m->m[0], b = m->m[1], c = m->m[3], d = m->m[4];
    float sx = sqrtf(a * a + b * b);
    float det = a * d - b * c;
    tr.translate = lnv_vec2(m->m[6], m->m[7]);
    if (sx > 1e-6f) {
        float sy = det / sx;
        tr.rotation_rad = atan2f(b, a);
        tr.scale = lnv_vec2(sx, sy);
        tr.skew_x = (fabsf(sy) > 1e-6f) ? ((a * c + b * d) / (sx * sy)) : 0.0f;
    } else {
        tr.rotation_rad = 0.0f;
        tr.scale = lnv_vec2(0.0f, sqrtf(c * c + d * d));
        tr.skew_x = 0.0f;
    }
    return tr;
}

bool lnv_uival_to_anim_(const LnvValue *src, LnvAnimValue *out_anim, LnvLengthUnit *out_unit)
{
    if (out_unit != NULL) *out_unit = LNV_UNIT_DP;
    switch (src->type) {
    case LNV_VALUE_FLOAT:
        *out_anim = lnv_anim_value_f32(src->u.f);
        return true;
    case LNV_VALUE_LENGTH:
        if (src->u.length.unit != LNV_UNIT_DP && src->u.length.unit != LNV_UNIT_PX) return false;
        *out_anim = lnv_anim_value_f32(src->u.length.value);
        if (out_unit != NULL) *out_unit = src->u.length.unit;
        return true;
    case LNV_VALUE_COLOR:
        *out_anim = lnv_anim_value_color8(src->u.color);
        return true;
    case LNV_VALUE_COLOR_WIDE:
        *out_anim = lnv_anim_value_color(src->u.wide.color);
        return true;
    case LNV_VALUE_BRUSH: {
        const LnvPaint *b = &src->u.brush;
        LnvColor c;
        if (LNV_UIVAL_BRUSH_KIND_(b) != LNV_PAINT_SOLID) return false;
        c.r = b->p0.x;
        c.g = b->p0.y;
        c.b = b->p1.x;
        c.a = b->p1.y;
        *out_anim = b->kind == LNV_PAINT_SOLID ? lnv_anim_value_color8(b->color) : lnv_anim_value_color(c);
        return true;
    }
    case LNV_VALUE_THICKNESS:
        *out_anim = lnv_anim_value_vec4(lnv_vec4(src->u.thickness.left, src->u.thickness.top,
                                                 src->u.thickness.right, src->u.thickness.bottom));
        return true;
    case LNV_VALUE_CORNER_RADII:
        *out_anim = lnv_anim_value_vec4(lnv_vec4(src->u.radii.top_left, src->u.radii.top_right,
                                                 src->u.radii.bottom_right, src->u.radii.bottom_left));
        return true;
    case LNV_VALUE_SIZE:
    case LNV_VALUE_POINT:
        *out_anim = lnv_anim_value_vec2(src->u.vec2);
        return true;
    case LNV_VALUE_TRANSFORM:
        *out_anim = lnv_anim_value_transform2d(lnv_uival_mat3_decompose_(&src->u.transform));
        return true;
    default:
        return false;
    }
}

void lnv_uival_from_anim_(LnvValueType prop_type, LnvLengthUnit unit, const LnvAnimValue *src, LnvValue *dst)
{
    memset(dst, 0, sizeof(*dst));
    dst->type = prop_type;
    switch (prop_type) {
    case LNV_VALUE_FLOAT:
        dst->u.f = src->v.f32;
        break;
    case LNV_VALUE_LENGTH:
        dst->u.length = lnv_length(src->v.f32, unit);
        break;
    case LNV_VALUE_COLOR:
        dst->u.color = lnv_color_to_srgb8(src->v.color);
        break;
    case LNV_VALUE_BRUSH:
        dst->u.brush = lnv_paint_solid(lnv_color_to_srgb8(src->v.color));
        break;
    case LNV_VALUE_THICKNESS:
        dst->u.thickness = lnv_thickness(src->v.vec4.x, src->v.vec4.y, src->v.vec4.z, src->v.vec4.w);
        break;
    case LNV_VALUE_CORNER_RADII:
        dst->u.radii.top_left = src->v.vec4.x;
        dst->u.radii.top_right = src->v.vec4.y;
        dst->u.radii.bottom_right = src->v.vec4.z;
        dst->u.radii.bottom_left = src->v.vec4.w;
        break;
    case LNV_VALUE_SIZE:
    case LNV_VALUE_POINT:
        dst->u.vec2 = src->v.vec2;
        break;
    case LNV_VALUE_TRANSFORM:
        dst->u.transform = lnv_transform2d_to_mat3(src->v.transform2d);
        break;
    default:
        break;
    }
}
