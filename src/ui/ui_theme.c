/*
 * Lunivect UI - immutable reference-counted themes, built-in themes, selector compilation,
 * 3-layer style evaluation, state/class APIs, and style transitions (T2-UI-01 PR 2, RFC-0011 §8).
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"

#include <limits.h>
#include <math.h>
#include <string.h>

#define LNV_THEME_MAX_BASE_DEPTH 64u
#define LNV_UI_MAX_CLASS_NAME_LEN 128u
#define LNV_UI_MANAGED_STATES_                                                                    \
    (LNV_STATE_HOVER | LNV_STATE_PRESSED | LNV_STATE_FOCUSED | LNV_STATE_FOCUS_VISIBLE |          \
     LNV_STATE_DISABLED)
#define LNV_UI_RESERVED_STATES_ 0xFF00u

/* ==== Immutable LnvTheme Storage (Any-Thread, Self-Owned Memory) ============================= */

typedef struct LnvThemeOwnedVal_ {
    LnvValue val;
    char *str_buf;
    size_t str_cap;
    LnvGradientStop *stops;
    uint32_t stop_count;
    LnvGridTrack *tracks;
    char **track_groups;
    uint32_t track_count;
} LnvThemeOwnedVal_;

typedef struct LnvThemeOwnedToken_ {
    char *name;
    uint64_t hash;
    LnvThemeOwnedVal_ owned;
} LnvThemeOwnedToken_;

typedef struct LnvThemeOwnedSetter_ {
    char *property;
    char *token;
    LnvThemeOwnedVal_ owned;
    int64_t transition_ns;
    LnvEasing transition_easing;
} LnvThemeOwnedSetter_;

typedef struct LnvThemeOwnedRule_ {
    char *widget;
    char *style_class;
    LnvStates states;
    LnvThemeOwnedSetter_ *setters;
    uint32_t setter_count;
} LnvThemeOwnedRule_;

struct LnvTheme {
    LnvContext *ctx;
    const LnvAllocator *alloc;
    LnvAtomicU32 refcount;
    uint64_t theme_id;
    LnvTheme *base;
    uint32_t base_depth;
    bool is_builtin;

    LnvThemeOwnedToken_ *tokens;
    uint32_t token_count;
    uint32_t token_cap;
    uint32_t total_tokens;
    uint32_t *token_buckets;     /* 0 = empty, else index + 1 */
    uint32_t token_bucket_cap;

    LnvThemeOwnedRule_ *rules;
    uint32_t rule_count;
    uint32_t total_rules;
};

/* ==== Per-UI Compiled Theme Cache ============================================================ */

typedef struct LnvUiCompiledSetter_ {
    uint32_t prop_slot;
    LnvPropId prop_id;
    LnvUiStoredVal_ value;
    int64_t transition_ns;
    LnvEasing transition_easing;
} LnvUiCompiledSetter_;

typedef struct LnvUiCompiledRule_ {
    uint32_t class_slot;         /* UINT32_MAX = any widget */
    uint32_t *class_str_ids;     /* interned IDs in ui->strings */
    uint32_t class_str_count;
    LnvStates states;
    LnvValueSource layer;        /* STYLE_TYPE, STYLE_CLASS, or STYLE_STATE */
    LnvUiCompiledSetter_ *setters;
    uint32_t setter_count;
    uint32_t setter_cap;
} LnvUiCompiledRule_;

typedef struct LnvUiCompiledTheme_ {
    uint64_t theme_id;
    uint32_t registry_version;
    LnvUiCompiledRule_ *rules;
    uint32_t rule_count;
    uint32_t rule_cap;
} LnvUiCompiledTheme_;

typedef struct LnvUiStyleAccum_ {
    uint32_t prop_slot;
    LnvPropId prop_id;
    bool has_layer[3];           /* 0=STYLE_TYPE, 1=STYLE_CLASS, 2=STYLE_STATE */
    const LnvUiCompiledSetter_ *win[3];
} LnvUiStyleAccum_;

/* ==== Hashing & Color Helpers ================================================================ */

static uint64_t lnv_theme_fnv1a_(const char *s, size_t len)
{
    uint64_t h = 14695981039346656037ULL;
    size_t i;
    for (i = 0u; i < len; ++i) {
        h ^= (uint64_t)(unsigned char)s[i];
        h *= 1099511628211ULL;
    }
    return h != 0u ? h : 1u;
}

static uint8_t lnv_theme_clamp_u8_(float x)
{
    if (x <= 0.0f) return 0u;
    if (x >= 255.0f) return 255u;
    return (uint8_t)(x + 0.5f);
}

static LnvColor8 lnv_theme_blend_color_(LnvColor8 c, uint8_t tr, uint8_t tg, uint8_t tb, float t)
{
    LnvColor8 out;
    out.r = lnv_theme_clamp_u8_((float)c.r + ((float)tr - (float)c.r) * t);
    out.g = lnv_theme_clamp_u8_((float)c.g + ((float)tg - (float)c.g) * t);
    out.b = lnv_theme_clamp_u8_((float)c.b + ((float)tb - (float)c.b) * t);
    out.a = c.a;
    return out;
}

static LnvColor8 lnv_theme_contrast_text_(LnvColor8 bg)
{
    float lum = 0.2126f * (float)bg.r + 0.7152f * (float)bg.g + 0.0722f * (float)bg.b;
    return lum >= 145.0f ? lnv_color8(0u, 0u, 0u, 255u) : lnv_color8(255u, 255u, 255u, 255u);
}

static LnvValue lnv_theme_make_color_(LnvColor8 c)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_COLOR;
    v.u.color = c;
    return v;
}

static LnvValue lnv_theme_make_brush_(LnvPaint p)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_BRUSH;
    v.u.brush = p;
    return v;
}

/* ==== Self-Contained Value Deep Copy for LnvTheme ============================================ */

static void lnv_theme_val_free_(const LnvAllocator *alloc, LnvThemeOwnedVal_ *ov)
{
    uint32_t i;
    if (ov->str_buf != NULL) {
        lnv_free(alloc, ov->str_buf, ov->str_cap, 1u);
        ov->str_buf = NULL;
        ov->str_cap = 0u;
    }
    if (ov->stops != NULL) {
        lnv_free(alloc, ov->stops, (size_t)ov->stop_count * sizeof(LnvGradientStop), LNV_ALIGNOF(LnvGradientStop));
        ov->stops = NULL;
        ov->stop_count = 0u;
    }
    if (ov->track_groups != NULL) {
        for (i = 0u; i < ov->track_count; ++i) {
            lnv_uival_strfree_(alloc, ov->track_groups[i]);
        }
        lnv_free(alloc, ov->track_groups, (size_t)ov->track_count * sizeof(char *), LNV_ALIGNOF(char *));
        ov->track_groups = NULL;
    }
    if (ov->tracks != NULL) {
        lnv_free(alloc, ov->tracks, (size_t)ov->track_count * sizeof(LnvGridTrack), LNV_ALIGNOF(LnvGridTrack));
        ov->tracks = NULL;
    }
    ov->track_count = 0u;
    memset(&ov->val, 0, sizeof(ov->val));
}

static LnvResult lnv_theme_val_copy_(const LnvAllocator *alloc, const LnvValue *src, LnvThemeOwnedVal_ *dst)
{
    LnvResult r;
    uint32_t i;
    memset(dst, 0, sizeof(*dst));
    r = lnv_uival_validate_raw_(src);
    if (r != LNV_OK) return r;
    dst->val = *src;

    if (src->type == LNV_VALUE_STRING) {
        size_t bytes;
        if (lnv_add_overflow_size(src->u.str.len, 1u, &bytes)) return LNV_ERR_OUT_OF_MEMORY;
        dst->str_buf = (char *)lnv_alloc(alloc, bytes, 1u);
        if (dst->str_buf == NULL) return LNV_ERR_OUT_OF_MEMORY;
        if (src->u.str.len > 0u) memcpy(dst->str_buf, src->u.str.ptr, src->u.str.len);
        dst->str_buf[src->u.str.len] = '\0';
        dst->str_cap = bytes;
        dst->val.u.str.ptr = dst->str_buf;
        dst->val.u.str.len = src->u.str.len;
    } else if (src->type == LNV_VALUE_BRUSH) {
        if (src->u.brush.kind != LNV_PAINT_SOLID && src->u.brush.stop_count > 0u) {
            size_t bytes;
            if (lnv_mul_overflow_size((size_t)src->u.brush.stop_count, sizeof(LnvGradientStop), &bytes)) {
                return LNV_ERR_OUT_OF_MEMORY;
            }
            dst->stops = (LnvGradientStop *)lnv_alloc(alloc, bytes, LNV_ALIGNOF(LnvGradientStop));
            if (dst->stops == NULL) return LNV_ERR_OUT_OF_MEMORY;
            memcpy(dst->stops, src->u.brush.stops, bytes);
            dst->stop_count = src->u.brush.stop_count;
            dst->val.u.brush.stops = dst->stops;
        } else {
            dst->val.u.brush.stops = NULL;
            dst->val.u.brush.stop_count = 0u;
        }
    } else if (src->type == LNV_VALUE_TRACKS) {
        if (src->u.tracks.count > 0u) {
            size_t b_tracks, b_groups;
            if (lnv_mul_overflow_size((size_t)src->u.tracks.count, sizeof(LnvGridTrack), &b_tracks) ||
                lnv_mul_overflow_size((size_t)src->u.tracks.count, sizeof(char *), &b_groups)) {
                return LNV_ERR_OUT_OF_MEMORY;
            }
            dst->tracks = (LnvGridTrack *)lnv_alloc(alloc, b_tracks, LNV_ALIGNOF(LnvGridTrack));
            dst->track_groups = (char **)lnv_alloc(alloc, b_groups, LNV_ALIGNOF(char *));
            if (dst->tracks == NULL || dst->track_groups == NULL) {
                if (dst->tracks != NULL) lnv_free(alloc, dst->tracks, b_tracks, LNV_ALIGNOF(LnvGridTrack));
                if (dst->track_groups != NULL) lnv_free(alloc, dst->track_groups, b_groups, LNV_ALIGNOF(char *));
                dst->tracks = NULL;
                dst->track_groups = NULL;
                return LNV_ERR_OUT_OF_MEMORY;
            }
            memset(dst->track_groups, 0, b_groups);
            dst->track_count = src->u.tracks.count;
            for (i = 0u; i < src->u.tracks.count; ++i) {
                dst->tracks[i] = src->u.tracks.items[i];
                if (src->u.tracks.items[i].shared_group != NULL) {
                    size_t glen = strlen(src->u.tracks.items[i].shared_group);
                    dst->track_groups[i] = lnv_uival_strdup_(alloc, src->u.tracks.items[i].shared_group, glen);
                    if (dst->track_groups[i] == NULL) {
                        lnv_theme_val_free_(alloc, dst);
                        return LNV_ERR_OUT_OF_MEMORY;
                    }
                    dst->tracks[i].shared_group = dst->track_groups[i];
                }
            }
            dst->val.u.tracks.items = dst->tracks;
        } else {
            dst->val.u.tracks.items = NULL;
        }
    }
    return LNV_OK;
}

static void lnv_theme_free_impl_(LnvTheme *th)
{
    const LnvAllocator *alloc;
    LnvContext *ctx;
    uint32_t i, j;
    if (th == NULL) return;
    alloc = th->alloc;
    ctx = th->ctx;

    if (th->tokens != NULL) {
        for (i = 0u; i < th->token_count; ++i) {
            lnv_uival_strfree_(alloc, th->tokens[i].name);
            lnv_theme_val_free_(alloc, &th->tokens[i].owned);
        }
        lnv_free(alloc, th->tokens, (size_t)th->token_cap * sizeof(LnvThemeOwnedToken_),
                 LNV_ALIGNOF(LnvThemeOwnedToken_));
    }
    if (th->token_buckets != NULL) {
        lnv_free(alloc, th->token_buckets, (size_t)th->token_bucket_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    if (th->rules != NULL) {
        for (i = 0u; i < th->rule_count; ++i) {
            LnvThemeOwnedRule_ *rule = &th->rules[i];
            lnv_uival_strfree_(alloc, rule->widget);
            lnv_uival_strfree_(alloc, rule->style_class);
            if (rule->setters != NULL) {
                for (j = 0u; j < rule->setter_count; ++j) {
                    lnv_uival_strfree_(alloc, rule->setters[j].property);
                    lnv_uival_strfree_(alloc, rule->setters[j].token);
                    lnv_theme_val_free_(alloc, &rule->setters[j].owned);
                }
                lnv_free(alloc, rule->setters, (size_t)rule->setter_count * sizeof(LnvThemeOwnedSetter_),
                         LNV_ALIGNOF(LnvThemeOwnedSetter_));
            }
        }
        lnv_free(alloc, th->rules, (size_t)th->rule_count * sizeof(LnvThemeOwnedRule_), LNV_ALIGNOF(LnvThemeOwnedRule_));
    }
    if (th->base != NULL) {
        lnv_theme_release(th->base);
        th->base = NULL;
    }
    lnv_free(alloc, th, sizeof(LnvTheme), LNV_ALIGNOF(LnvTheme));
    lnv_context_object_destroyed(ctx);
}

static LnvResult lnv_theme_build_token_index_(LnvTheme *th)
{
    uint32_t cap = 16u;
    uint32_t i;
    size_t bytes;
    if (th->token_count == 0u) return LNV_OK;
    while (cap < th->token_count * 2u && cap < (1u << 20)) cap <<= 1u;
    if (lnv_mul_overflow_size((size_t)cap, sizeof(uint32_t), &bytes)) return LNV_ERR_OUT_OF_MEMORY;
    th->token_buckets = (uint32_t *)lnv_alloc(th->alloc, bytes, LNV_ALIGNOF(uint32_t));
    if (th->token_buckets == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(th->token_buckets, 0, bytes);
    th->token_bucket_cap = cap;

    for (i = 0u; i < th->token_count; ++i) {
        uint32_t mask = cap - 1u;
        uint32_t slot = (uint32_t)th->tokens[i].hash & mask;
        while (th->token_buckets[slot] != 0u) {
            slot = (slot + 1u) & mask;
        }
        th->token_buckets[slot] = i + 1u;
    }
    return LNV_OK;
}

static LnvResult lnv_theme_create_internal_(LnvContext *ctx, const LnvThemeDesc *desc, bool is_builtin,
                                            LnvTheme **out_theme)
{
    const LnvAllocator *alloc;
    LnvTheme *th;
    uint32_t base_tokens = 0u, base_rules = 0u, base_depth = 0u;
    uint32_t i, j;
    LnvResult r = LNV_OK;

    LNV_VERIFY_ARG(ctx != NULL && desc != NULL && out_theme != NULL);
    *out_theme = NULL;
    if (desc->size < sizeof(LnvThemeDesc)) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_theme_create: invalid desc size");
    }
    if (desc->token_count > 0u && desc->tokens == NULL) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_theme_create: tokens pointer is NULL");
    }
    if (desc->rule_count > 0u && desc->rules == NULL) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_theme_create: rules pointer is NULL");
    }
    if (desc->base != NULL) {
        if (desc->base->ctx != ctx) {
            return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_theme_create: base theme belongs to different LnvContext");
        }
        base_tokens = desc->base->total_tokens;
        base_rules = desc->base->total_rules;
        base_depth = desc->base->base_depth + 1u;
        if (base_depth > LNV_THEME_MAX_BASE_DEPTH) {
            return lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED, "lnv_theme_create: base theme chain too deep");
        }
    }
    if (desc->token_count > LNV_THEME_MAX_TOKENS || base_tokens > LNV_THEME_MAX_TOKENS - desc->token_count) {
        return lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED, "lnv_theme_create: max tokens (%u) exceeded",
                                (unsigned)LNV_THEME_MAX_TOKENS);
    }
    if (desc->rule_count > LNV_THEME_MAX_RULES || base_rules > LNV_THEME_MAX_RULES - desc->rule_count) {
        return lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED, "lnv_theme_create: max rules (%u) exceeded",
                                (unsigned)LNV_THEME_MAX_RULES);
    }

    alloc = lnv_context_allocator(ctx);
    th = (LnvTheme *)lnv_alloc(alloc, sizeof(LnvTheme), LNV_ALIGNOF(LnvTheme));
    if (th == NULL) return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_theme_create: out of memory");
    memset(th, 0, sizeof(*th));
    th->ctx = ctx;
    th->alloc = alloc;
    lnv_atomic_store_u32(&th->refcount, 1u, LNV_ORDER_RELAXED);
    th->theme_id = lnv_context_next_id(ctx);
    th->base_depth = base_depth;
    th->is_builtin = is_builtin;
    if (desc->base != NULL) {
        lnv_theme_retain(desc->base);
        th->base = desc->base;
    }
    lnv_context_object_created(ctx);

    /* Copy tokens (deduplicating repeated names: last definition wins). */
    if (desc->token_count > 0u) {
        size_t tbytes;
        if (lnv_mul_overflow_size((size_t)desc->token_count, sizeof(LnvThemeOwnedToken_), &tbytes)) {
            r = LNV_ERR_OUT_OF_MEMORY;
            goto fail;
        }
        th->tokens = (LnvThemeOwnedToken_ *)lnv_alloc(alloc, tbytes, LNV_ALIGNOF(LnvThemeOwnedToken_));
        if (th->tokens == NULL) {
            r = LNV_ERR_OUT_OF_MEMORY;
            goto fail;
        }
        memset(th->tokens, 0, tbytes);
        th->token_cap = desc->token_count;
        th->token_count = 0u;

        {
            for (i = 0u; i < desc->token_count; ++i) {
                const LnvThemeToken *tk = &desc->tokens[i];
                size_t nlen;
                uint64_t h;
                uint32_t existing = UINT32_MAX;
                if (tk->name == NULL || tk->name[0] == '\0') {
                    r = lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_theme_create: empty token name");
                    goto fail;
                }
                nlen = strlen(tk->name);
                if (!lnv_uival_utf8_valid_(tk->name, nlen)) {
                    r = lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_theme_create: invalid UTF-8 token name");
                    goto fail;
                }
                if (tk->value.type == LNV_VALUE_NONE) {
                    r = lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_theme_create: token '%s' has NONE value", tk->name);
                    goto fail;
                }
                h = lnv_theme_fnv1a_(tk->name, nlen);
                for (j = 0u; j < th->token_count; ++j) {
                    if (th->tokens[j].hash == h && strcmp(th->tokens[j].name, tk->name) == 0) {
                        existing = j;
                        break;
                    }
                }
                if (existing != UINT32_MAX) {
                    LnvThemeOwnedVal_ fresh;
                    r = lnv_theme_val_copy_(alloc, &tk->value, &fresh);
                    if (r != LNV_OK) goto fail;
                    lnv_theme_val_free_(alloc, &th->tokens[existing].owned);
                    th->tokens[existing].owned = fresh;
                } else {
                    uint32_t idx = th->token_count;
                    th->tokens[idx].name = lnv_uival_strdup_(alloc, tk->name, nlen);
                    if (th->tokens[idx].name == NULL) {
                        r = LNV_ERR_OUT_OF_MEMORY;
                        goto fail;
                    }
                    th->tokens[idx].hash = h;
                    r = lnv_theme_val_copy_(alloc, &tk->value, &th->tokens[idx].owned);
                    if (r != LNV_OK) {
                        lnv_uival_strfree_(alloc, th->tokens[idx].name);
                        th->tokens[idx].name = NULL;
                        goto fail;
                    }
                    th->token_count++;
                }
            }
        }
        r = lnv_theme_build_token_index_(th);
        if (r != LNV_OK) goto fail;
    }
    th->total_tokens = base_tokens + th->token_count;

    /* Copy rules and setters. */
    if (desc->rule_count > 0u) {
        size_t rbytes;
        if (lnv_mul_overflow_size((size_t)desc->rule_count, sizeof(LnvThemeOwnedRule_), &rbytes)) {
            r = LNV_ERR_OUT_OF_MEMORY;
            goto fail;
        }
        th->rules = (LnvThemeOwnedRule_ *)lnv_alloc(alloc, rbytes, LNV_ALIGNOF(LnvThemeOwnedRule_));
        if (th->rules == NULL) {
            r = LNV_ERR_OUT_OF_MEMORY;
            goto fail;
        }
        memset(th->rules, 0, rbytes);
        th->rule_count = desc->rule_count;

        for (i = 0u; i < desc->rule_count; ++i) {
            const LnvStyleRule *sr = &desc->rules[i];
            LnvThemeOwnedRule_ *dr = &th->rules[i];
            if (sr->setter_count > 0u && sr->setters == NULL) {
                r = lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_theme_create: rule %u setters NULL", (unsigned)i);
                goto fail;
            }
            if (sr->widget != NULL && sr->widget[0] != '\0') {
                size_t wlen = strlen(sr->widget);
                if (!lnv_uival_utf8_valid_(sr->widget, wlen)) {
                    r = lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_theme_create: invalid widget UTF-8");
                    goto fail;
                }
                dr->widget = lnv_uival_strdup_(alloc, sr->widget, wlen);
                if (dr->widget == NULL) {
                    r = LNV_ERR_OUT_OF_MEMORY;
                    goto fail;
                }
            }
            if (sr->style_class != NULL && sr->style_class[0] != '\0') {
                size_t clen = strlen(sr->style_class);
                if (!lnv_uival_utf8_valid_(sr->style_class, clen)) {
                    r = lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_theme_create: invalid style_class UTF-8");
                    goto fail;
                }
                dr->style_class = lnv_uival_strdup_(alloc, sr->style_class, clen);
                if (dr->style_class == NULL) {
                    r = LNV_ERR_OUT_OF_MEMORY;
                    goto fail;
                }
            }
            dr->states = sr->states;
            if (sr->setter_count > 0u) {
                size_t sbytes;
                if (lnv_mul_overflow_size((size_t)sr->setter_count, sizeof(LnvThemeOwnedSetter_), &sbytes)) {
                    r = LNV_ERR_OUT_OF_MEMORY;
                    goto fail;
                }
                dr->setters = (LnvThemeOwnedSetter_ *)lnv_alloc(alloc, sbytes, LNV_ALIGNOF(LnvThemeOwnedSetter_));
                if (dr->setters == NULL) {
                    r = LNV_ERR_OUT_OF_MEMORY;
                    goto fail;
                }
                memset(dr->setters, 0, sbytes);
                dr->setter_count = sr->setter_count;

                for (j = 0u; j < sr->setter_count; ++j) {
                    const LnvStyleSetter *ss = &sr->setters[j];
                    LnvThemeOwnedSetter_ *ds = &dr->setters[j];
                    if (ss->property == NULL || ss->property[0] == '\0') {
                        r = lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_theme_create: empty setter property");
                        goto fail;
                    }
                    if (ss->transition_ns < 0) {
                        r = lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_theme_create: negative transition_ns");
                        goto fail;
                    }
                    if (ss->transition_ns > 0 && lnv_ease_validate(&ss->transition_easing) != LNV_OK) {
                        r = lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_theme_create: invalid transition_easing");
                        goto fail;
                    }
                    ds->property = lnv_uival_strdup_(alloc, ss->property, strlen(ss->property));
                    if (ds->property == NULL) {
                        r = LNV_ERR_OUT_OF_MEMORY;
                        goto fail;
                    }
                    if (ss->token != NULL && ss->token[0] != '\0') {
                        ds->token = lnv_uival_strdup_(alloc, ss->token, strlen(ss->token));
                        if (ds->token == NULL) {
                            r = LNV_ERR_OUT_OF_MEMORY;
                            goto fail;
                        }
                    } else {
                        r = lnv_theme_val_copy_(alloc, &ss->value, &ds->owned);
                        if (r != LNV_OK) goto fail;
                    }
                    ds->transition_ns = ss->transition_ns;
                    ds->transition_easing = ss->transition_easing;
                }
            }
        }
    }
    th->total_rules = base_rules + th->rule_count;

    *out_theme = th;
    return LNV_OK;

fail:
    lnv_theme_free_impl_(th);
    return r;
}

/* ==== Public Theme APIs (Any-Thread, RFC-0011 §8) ============================================ */

LnvResult lnv_theme_create(LnvContext *ctx, const LnvThemeDesc *desc, LnvTheme **out_theme)
{
    return lnv_theme_create_internal_(ctx, desc, false, out_theme);
}

LnvResult lnv_theme_create_builtin(LnvContext *ctx, LnvBuiltinTheme which, const LnvBuiltinThemeOptions *options,
                                   LnvTheme **out_theme)
{
    const LnvMetaBuiltinTheme_ *meta = NULL;
    LnvBuiltinThemeOptions opts = lnv_builtin_theme_options_default();
    LnvThemeToken merged[64];
    uint32_t merged_count = 0u;
    uint32_t i;
    LnvThemeDesc td;

    LNV_VERIFY_ARG(ctx != NULL && out_theme != NULL);
    *out_theme = NULL;
    if (options != NULL) {
        if (options->size < sizeof(LnvBuiltinThemeOptions) || options->density > LNV_DENSITY_COMFORTABLE) {
            return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_theme_create_builtin: invalid options");
        }
        opts = *options;
    }

    for (i = 0u; i < lnv_meta_builtin_theme_count_; ++i) {
        if (lnv_meta_builtin_themes_[i].id == which) {
            meta = &lnv_meta_builtin_themes_[i];
            break;
        }
    }
    if (meta == NULL) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_theme_create_builtin: unknown built-in theme %u",
                                (unsigned)which);
    }

    /* Merge base tokens + density tokens + optional custom accent override. */
    if (meta->token_count + meta->density_token_counts[opts.density] + 5u >
        (uint32_t)(sizeof(merged) / sizeof(merged[0]))) {
        return lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED, "lnv_theme_create_builtin: token buffer exceeded");
    }
    for (i = 0u; i < meta->token_count; ++i) {
        merged[merged_count++] = meta->tokens[i];
    }
    for (i = 0u; i < meta->density_token_counts[opts.density]; ++i) {
        merged[merged_count++] = meta->density_tokens[opts.density][i];
    }
    if (opts.accent.a != 0u) {
        LnvColor8 acc = opts.accent;
        LnvColor8 hover, pressed, focus;
        if (which == LNV_BUILTIN_THEME_DARK) {
            hover = lnv_theme_blend_color_(acc, 255u, 255u, 255u, 0.20f);
            pressed = lnv_theme_blend_color_(acc, 0u, 0u, 0u, 0.20f);
            focus = lnv_theme_blend_color_(acc, 255u, 255u, 255u, 0.25f);
        } else if (which == LNV_BUILTIN_THEME_HIGH_CONTRAST) {
            hover = lnv_theme_blend_color_(acc, 255u, 255u, 255u, 0.15f);
            pressed = lnv_theme_blend_color_(acc, 0u, 0u, 0u, 0.15f);
            focus = acc;
        } else {
            hover = lnv_theme_blend_color_(acc, 0u, 0u, 0u, 0.12f);
            pressed = lnv_theme_blend_color_(acc, 0u, 0u, 0u, 0.24f);
            focus = acc;
        }
        merged[merged_count].name = "color.accent";
        merged[merged_count].value = lnv_theme_make_color_(acc);
        merged_count++;
        merged[merged_count].name = "color.accentHover";
        merged[merged_count].value = lnv_theme_make_color_(hover);
        merged_count++;
        merged[merged_count].name = "color.accentPressed";
        merged[merged_count].value = lnv_theme_make_color_(pressed);
        merged_count++;
        merged[merged_count].name = "color.accentText";
        merged[merged_count].value = lnv_theme_make_color_(lnv_theme_contrast_text_(acc));
        merged_count++;
        merged[merged_count].name = "color.focusRing";
        merged[merged_count].value = lnv_theme_make_color_(focus);
        merged_count++;
    }

    td = lnv_theme_desc_default();
    td.tokens = merged;
    td.token_count = merged_count;
    td.rules = meta->rules;
    td.rule_count = meta->rule_count;
    return lnv_theme_create_internal_(ctx, &td, true, out_theme);
}

void lnv_theme_retain(LnvTheme *theme)
{
    if (theme == NULL) return;
    (void)lnv_atomic_fetch_add_u32(&theme->refcount, 1u, LNV_ORDER_RELAXED);
}

void lnv_theme_release(LnvTheme *theme)
{
    uint32_t prev;
    if (theme == NULL) return;
    prev = lnv_atomic_fetch_sub_u32(&theme->refcount, 1u, LNV_ORDER_ACQ_REL);
    LNV_ASSERT(prev > 0u);
    if (prev == 1u) {
        lnv_theme_free_impl_(theme);
    }
}

LnvResult lnv_theme_token(const LnvTheme *theme, const char *name, LnvValue *out_value)
{
    const LnvTheme *cur = theme;
    size_t nlen;
    uint64_t h;
    uint32_t guard = 0u;
    LNV_VERIFY_ARG(theme != NULL && name != NULL && name[0] != '\0' && out_value != NULL);
    nlen = strlen(name);
    h = lnv_theme_fnv1a_(name, nlen);

    while (cur != NULL && guard++ <= LNV_THEME_MAX_BASE_DEPTH) {
        if (cur->token_buckets != NULL && cur->token_bucket_cap > 0u) {
            uint32_t mask = cur->token_bucket_cap - 1u;
            uint32_t slot = (uint32_t)h & mask;
            while (cur->token_buckets[slot] != 0u) {
                const LnvThemeOwnedToken_ *tk = &cur->tokens[cur->token_buckets[slot] - 1u];
                if (tk->hash == h && strcmp(tk->name, name) == 0) {
                    *out_value = tk->owned.val;
                    return LNV_OK;
                }
                slot = (slot + 1u) & mask;
            }
        }
        cur = cur->base;
    }
    return LNV_ERR_NOT_FOUND;
}

LnvContext *lnv_theme_context_(const LnvTheme *theme)
{
    return theme != NULL ? theme->ctx : NULL;
}

uint64_t lnv_theme_id_(const LnvTheme *theme)
{
    return theme != NULL ? theme->theme_id : 0u;
}

/* ==== Compiled Theme Cache & Style Evaluation (Owner-Thread) ================================= */

static void lnv_uistyle_free_compiled_(LnvUi *ui, LnvUiCompiledTheme_ *ct)
{
    uint32_t i, j;
    if (ct->rules != NULL) {
        for (i = 0u; i < ct->rule_count; ++i) {
            LnvUiCompiledRule_ *cr = &ct->rules[i];
            if (cr->class_str_ids != NULL) {
                for (j = 0u; j < cr->class_str_count; ++j) {
                    lnv_uival_str_release_(&ui->strings, cr->class_str_ids[j]);
                }
                lnv_free(ui->alloc, cr->class_str_ids, (size_t)cr->class_str_count * sizeof(uint32_t),
                         LNV_ALIGNOF(uint32_t));
            }
            if (cr->setters != NULL) {
                for (j = 0u; j < cr->setter_count; ++j) {
                    lnv_uival_free_(ui, &cr->setters[j].value);
                }
                lnv_free(ui->alloc, cr->setters, (size_t)cr->setter_cap * sizeof(LnvUiCompiledSetter_),
                         LNV_ALIGNOF(LnvUiCompiledSetter_));
            }
        }
        lnv_free(ui->alloc, ct->rules, (size_t)ct->rule_cap * sizeof(LnvUiCompiledRule_),
                 LNV_ALIGNOF(LnvUiCompiledRule_));
    }
    memset(ct, 0, sizeof(*ct));
}

LnvResult lnv_uistyle_init_(LnvUi *ui)
{
    lnv_vec_init(&ui->compiled_themes, ui->alloc, sizeof(LnvUiCompiledTheme_), LNV_ALIGNOF(LnvUiCompiledTheme_));
    lnv_vec_init(&ui->style_scratch, ui->alloc, sizeof(LnvUiStyleAccum_), LNV_ALIGNOF(LnvUiStyleAccum_));
    lnv_vec_init(&ui->style_prop_scratch, ui->alloc, sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    (void)lnv_vec_reserve(&ui->style_scratch, 32u);
    (void)lnv_vec_reserve(&ui->style_prop_scratch, 32u);
    return LNV_OK;
}

void lnv_uistyle_destroy_(LnvUi *ui)
{
    size_t i;
    for (i = 0u; i < ui->compiled_themes.count; ++i) {
        LnvUiCompiledTheme_ *ct = LNV_VEC_AT(&ui->compiled_themes, LnvUiCompiledTheme_, i);
        lnv_uistyle_free_compiled_(ui, ct);
    }
    lnv_vec_destroy(&ui->compiled_themes);
    lnv_vec_destroy(&ui->style_scratch);
    lnv_vec_destroy(&ui->style_prop_scratch);
}

void lnv_uistyle_free_node_(LnvUi *ui, LnvUiNode_ *n)
{
    uint32_t i;
    if (n->theme != NULL) {
        lnv_theme_release(n->theme);
        n->theme = NULL;
    }
    if (n->style_classes != NULL) {
        for (i = 0u; i < n->style_class_count; ++i) {
            lnv_uival_str_release_(&ui->strings, n->style_classes[i]);
        }
        lnv_free(ui->alloc, n->style_classes, (size_t)n->style_class_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
        n->style_classes = NULL;
        n->style_class_count = 0u;
        n->style_class_cap = 0u;
    }
}

void lnv_uistyle_mark_subtree_dirty_(LnvUi *ui, LnvNode root)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, root);
    LnvNode child;
    if (n == NULL) return;
    n->dirty |= LNV_UI_DIRTY_STYLE;
    ui->tree_dirty |= LNV_UI_DIRTY_STYLE;
    child = n->first_child;
    while (child.id != 0u) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, child);
        if (cn == NULL) break;
        lnv_uistyle_mark_subtree_dirty_(ui, child);
        child = cn->next_sibling;
    }
}

/* Split rule->style_class on '.' or ' ' so both "primary" and "primary.large" work. */
static LnvResult lnv_uistyle_parse_classes_(LnvUi *ui, const char *spec, uint32_t **out_ids, uint32_t *out_count)
{
    uint32_t ids_tmp[32];
    uint32_t cnt = 0u;
    const char *p = spec;
    *out_ids = NULL;
    *out_count = 0u;
    if (spec == NULL || spec[0] == '\0') return LNV_OK;

    while (*p != '\0') {
        const char *start;
        size_t len;
        uint32_t sid = 0u;
        LnvResult r;
        while (*p == '.' || *p == ' ' || *p == '\t') p++;
        if (*p == '\0') break;
        start = p;
        while (*p != '\0' && *p != '.' && *p != ' ' && *p != '\t') p++;
        len = (size_t)(p - start);
        if (len == 0u || cnt >= 32u) break;
        r = lnv_uival_intern_(&ui->strings, start, len, &sid);
        if (r != LNV_OK) {
            uint32_t k;
            for (k = 0u; k < cnt; ++k) lnv_uival_str_release_(&ui->strings, ids_tmp[k]);
            return r;
        }
        ids_tmp[cnt++] = sid;
    }
    if (cnt > 0u) {
        uint32_t *arr = (uint32_t *)lnv_alloc(ui->alloc, (size_t)cnt * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
        if (arr == NULL) {
            uint32_t k;
            for (k = 0u; k < cnt; ++k) lnv_uival_str_release_(&ui->strings, ids_tmp[k]);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        memcpy(arr, ids_tmp, (size_t)cnt * sizeof(uint32_t));
        *out_ids = arr;
        *out_count = cnt;
    }
    return LNV_OK;
}

static const LnvUiCompiledTheme_ *lnv_uistyle_compile_theme_(LnvUi *ui, const LnvTheme *theme)
{
    size_t i;
    const LnvTheme *chain[LNV_THEME_MAX_BASE_DEPTH + 1u];
    uint32_t chain_len = 0u;
    const LnvTheme *cur = theme;
    uint32_t total_rules = 0u;
    LnvUiCompiledTheme_ ct;
    LnvUiCompiledTheme_ *slot_ptr = NULL;
    uint32_t out_rule_idx = 0u;
    int32_t ci;

    /* Check cache for exact (theme_id, registry_version). */
    for (i = 0u; i < ui->compiled_themes.count; ++i) {
        LnvUiCompiledTheme_ *e = LNV_VEC_AT(&ui->compiled_themes, LnvUiCompiledTheme_, i);
        if (e->theme_id == theme->theme_id) {
            if (e->registry_version == ui->registry_version) return e;
            lnv_uistyle_free_compiled_(ui, e);
            slot_ptr = e;
            break;
        }
    }

    /* Collect inheritance chain [0]=derived .. [chain_len-1]=oldest ancestor. */
    while (cur != NULL && chain_len <= LNV_THEME_MAX_BASE_DEPTH) {
        chain[chain_len++] = cur;
        total_rules += cur->rule_count;
        cur = cur->base;
    }

    memset(&ct, 0, sizeof(ct));
    ct.theme_id = theme->theme_id;
    ct.registry_version = ui->registry_version;

    if (total_rules > 0u) {
        size_t rbytes;
        if (lnv_mul_overflow_size((size_t)total_rules, sizeof(LnvUiCompiledRule_), &rbytes)) return NULL;
        ct.rules = (LnvUiCompiledRule_ *)lnv_alloc(ui->alloc, rbytes, LNV_ALIGNOF(LnvUiCompiledRule_));
        if (ct.rules == NULL) return NULL;
        memset(ct.rules, 0, rbytes);
        ct.rule_cap = total_rules;
        ct.rule_count = 0u;

        /* Walk oldest ancestor -> derived so derived rules appear later and win ties (RFC-0011 §8). */
        for (ci = (int32_t)chain_len - 1; ci >= 0; --ci) {
            const LnvTheme *layer_th = chain[ci];
            uint32_t ri;
            for (ri = 0u; ri < layer_th->rule_count; ++ri) {
                const LnvThemeOwnedRule_ *sr = &layer_th->rules[ri];
                LnvUiCompiledRule_ *dr = &ct.rules[out_rule_idx];
                uint32_t si, valid_setters = 0u;

                dr->class_slot = UINT32_MAX;
                if (sr->widget != NULL) {
                    const LnvUiClassEntry_ *cls = lnv_uireg_class_by_name_(ui, sr->widget);
                    if (cls == NULL) {
                        if (!layer_th->is_builtin) {
                            lnv_log_write(lnv_context_log_sink(ui->ctx), LNV_LOG_WARN, "ui", NULL, 0,
                                          "style rule references unregistered widget '%s'; rule skipped", sr->widget);
                        }
                        continue;
                    }
                    dr->class_slot = cls->slot;
                }

                if (sr->style_class != NULL) {
                    if (lnv_uistyle_parse_classes_(ui, sr->style_class, &dr->class_str_ids, &dr->class_str_count) !=
                        LNV_OK) {
                        lnv_uistyle_free_compiled_(ui, &ct);
                        return NULL;
                    }
                }
                dr->states = sr->states;
                if (sr->states != 0u) dr->layer = LNV_SOURCE_STYLE_STATE;
                else if (dr->class_str_count > 0u) dr->layer = LNV_SOURCE_STYLE_CLASS;
                else dr->layer = LNV_SOURCE_STYLE_TYPE;

                if (sr->setter_count > 0u) {
                    size_t sbytes;
                    if (lnv_mul_overflow_size((size_t)sr->setter_count, sizeof(LnvUiCompiledSetter_), &sbytes)) {
                        lnv_uistyle_free_compiled_(ui, &ct);
                        return NULL;
                    }
                    dr->setters = (LnvUiCompiledSetter_ *)lnv_alloc(ui->alloc, sbytes, LNV_ALIGNOF(LnvUiCompiledSetter_));
                    if (dr->setters == NULL) {
                        lnv_uistyle_free_compiled_(ui, &ct);
                        return NULL;
                    }
                    memset(dr->setters, 0, sbytes);
                    dr->setter_cap = sr->setter_count;
                    dr->setter_count = 0u;

                    for (si = 0u; si < sr->setter_count; ++si) {
                        const LnvThemeOwnedSetter_ *ss = &sr->setters[si];
                        const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_name_(ui, ss->property);
                        LnvValue raw;
                        LnvUiCompiledSetter_ *ds;
                        if (pe == NULL) {
                            lnv_log_write(lnv_context_log_sink(ui->ctx), LNV_LOG_WARN, "ui", NULL, 0,
                                          "style setter references unknown property '%s'; skipped", ss->property);
                            continue;
                        }
                        if (ss->token != NULL) {
                            /* Resolve tokens against the final derived theme (RFC-0011 §8). */
                            if (lnv_theme_token(theme, ss->token, &raw) != LNV_OK) {
                                lnv_log_write(lnv_context_log_sink(ui->ctx), LNV_LOG_WARN, "ui", NULL, 0,
                                              "style setter for '%s' references missing token '%s'; skipped",
                                              ss->property, ss->token);
                                continue;
                            }
                        } else {
                            raw = ss->owned.val;
                        }
                        /* Coerce COLOR token/literal to solid BRUSH when property expects BRUSH. */
                        if (pe->type == LNV_VALUE_BRUSH && raw.type == LNV_VALUE_COLOR) {
                            raw = lnv_theme_make_brush_(lnv_paint_solid(raw.u.color));
                        }
                        if (lnv_uival_validate_(pe, &raw) != LNV_OK) {
                            lnv_log_write(lnv_context_log_sink(ui->ctx), LNV_LOG_WARN, "ui", NULL, 0,
                                          "style setter for '%s' has mismatched/invalid value; skipped", ss->property);
                            continue;
                        }
                        ds = &dr->setters[valid_setters];
                        ds->prop_slot = pe->slot;
                        ds->prop_id = pe->id;
                        if (lnv_uival_copy_in_(ui, &raw, &ds->value) != LNV_OK) {
                            dr->setter_count = valid_setters;
                            ct.rule_count = out_rule_idx + 1u;
                            lnv_uistyle_free_compiled_(ui, &ct);
                            return NULL;
                        }
                        ds->transition_ns = ss->transition_ns;
                        ds->transition_easing = ss->transition_easing;
                        valid_setters++;
                    }
                    dr->setter_count = valid_setters;
                    if (valid_setters == 0u) {
                        lnv_free(ui->alloc, dr->setters, (size_t)dr->setter_cap * sizeof(LnvUiCompiledSetter_),
                                 LNV_ALIGNOF(LnvUiCompiledSetter_));
                        dr->setters = NULL;
                        dr->setter_cap = 0u;
                    }
                }
                if (dr->setter_count > 0u) {
                    out_rule_idx++;
                    ct.rule_count = out_rule_idx;
                } else {
                    /* Release class strings for skipped/empty rule slot. */
                    if (dr->class_str_ids != NULL) {
                        uint32_t k;
                        for (k = 0u; k < dr->class_str_count; ++k) {
                            lnv_uival_str_release_(&ui->strings, dr->class_str_ids[k]);
                        }
                        lnv_free(ui->alloc, dr->class_str_ids, (size_t)dr->class_str_count * sizeof(uint32_t),
                                 LNV_ALIGNOF(uint32_t));
                        dr->class_str_ids = NULL;
                        dr->class_str_count = 0u;
                    }
                }
            }
        }
        ct.rule_count = out_rule_idx;
        if (out_rule_idx == 0u) {
            lnv_free(ui->alloc, ct.rules, (size_t)ct.rule_cap * sizeof(LnvUiCompiledRule_),
                     LNV_ALIGNOF(LnvUiCompiledRule_));
            ct.rules = NULL;
            ct.rule_cap = 0u;
        }
    }

    if (slot_ptr != NULL) {
        *slot_ptr = ct;
        return slot_ptr;
    }
    if (lnv_vec_push(&ui->compiled_themes, &ct) != LNV_OK) {
        lnv_uistyle_free_compiled_(ui, &ct);
        return NULL;
    }
    return LNV_VEC_AT(&ui->compiled_themes, LnvUiCompiledTheme_, ui->compiled_themes.count - 1u);
}

static bool lnv_uistyle_node_matches_classes_(const LnvUiNode_ *n, const LnvUiCompiledRule_ *rule)
{
    uint32_t i, j;
    for (i = 0u; i < rule->class_str_count; ++i) {
        uint32_t want = rule->class_str_ids[i];
        bool found = false;
        for (j = 0u; j < n->style_class_count; ++j) {
            if (n->style_classes[j] == want) {
                found = true;
                break;
            }
        }
        if (!found) return false;
    }
    return true;
}

static LnvResult lnv_uistyle_apply_node_(LnvUi *ui, LnvUiNode_ *n, const LnvTheme *eff_theme)
{
    const LnvUiCompiledTheme_ *ct;
    uint32_t i, j, k;
    bool states_changed = n->has_styled_once && (n->states != n->styled_states);

    ct = lnv_uistyle_compile_theme_(ui, eff_theme);
    if (ct == NULL) return LNV_ERR_OUT_OF_MEMORY;

    ui->style_scratch.count = 0u;

    /* 1. Seed scratch with every property currently carrying any STYLE_* layer on `n` so removed
          rules cleanly clear stale style layers. */
    for (i = 0u; i < n->prop_count; ++i) {
        const LnvUiPropSlot_ *ps = &n->props[i];
        if ((ps->present_mask &
             (LNV_UI_LAYER_HAS_STYLE_TYPE | LNV_UI_LAYER_HAS_STYLE_CLASS | LNV_UI_LAYER_HAS_STYLE_STATE)) != 0u) {
            const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, ps->prop_id);
            if (pe != NULL) {
                LnvUiStyleAccum_ acc;
                memset(&acc, 0, sizeof(acc));
                acc.prop_slot = pe->slot;
                acc.prop_id = pe->id;
                if (lnv_vec_push(&ui->style_scratch, &acc) != LNV_OK) return LNV_ERR_OUT_OF_MEMORY;
            }
        }
    }

    /* 2. Match rules in order (base -> derived); later rule in same layer overwrites earlier. */
    for (i = 0u; i < ct->rule_count; ++i) {
        const LnvUiCompiledRule_ *cr = &ct->rules[i];
        uint32_t layer_idx;
        if (cr->class_slot != UINT32_MAX && !lnv_uireg_class_is_a_(ui, n->class_slot, cr->class_slot)) continue;
        if (cr->states != 0u && (n->states & cr->states) != cr->states) continue;
        if (cr->class_str_count > 0u && !lnv_uistyle_node_matches_classes_(n, cr)) continue;

        layer_idx = (uint32_t)(cr->layer - LNV_SOURCE_STYLE_TYPE);
        for (j = 0u; j < cr->setter_count; ++j) {
            const LnvUiCompiledSetter_ *cs = &cr->setters[j];
            const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_slot_(ui, cs->prop_slot);
            LnvUiStyleAccum_ *acc = NULL;
            if (pe == NULL || !lnv_uiprop_is_applicable_(ui, n, pe)) continue;

            for (k = 0u; k < (uint32_t)ui->style_scratch.count; ++k) {
                LnvUiStyleAccum_ *e = LNV_VEC_AT(&ui->style_scratch, LnvUiStyleAccum_, k);
                if (e->prop_id == cs->prop_id) {
                    acc = e;
                    break;
                }
            }
            if (acc == NULL) {
                LnvUiStyleAccum_ fresh;
                memset(&fresh, 0, sizeof(fresh));
                fresh.prop_slot = cs->prop_slot;
                fresh.prop_id = cs->prop_id;
                if (lnv_vec_push(&ui->style_scratch, &fresh) != LNV_OK) return LNV_ERR_OUT_OF_MEMORY;
                acc = LNV_VEC_AT(&ui->style_scratch, LnvUiStyleAccum_, ui->style_scratch.count - 1u);
            }
            acc->has_layer[layer_idx] = true;
            acc->win[layer_idx] = cs;
        }
    }

    /* 3. Apply winning style layers to `n`, trigger state transitions where declared, and notify
          widgets if effective values changed. */
    for (i = 0u; i < (uint32_t)ui->style_scratch.count; ++i) {
        const LnvUiStyleAccum_ *acc = LNV_VEC_AT(&ui->style_scratch, LnvUiStyleAccum_, i);
        const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_slot_(ui, acc->prop_slot);
        LnvValue old_disp, old_base, new_base, new_disp;
        LnvValueSource new_base_src;
        if (pe == NULL) continue;

        (void)lnv_uiprop_eval_(ui, n, pe, &old_disp);
        (void)lnv_uiprop_eval_base_(ui, n, pe, &old_base);

        for (k = 0u; k < 3u; ++k) {
            LnvValueSource layer = (LnvValueSource)(LNV_SOURCE_STYLE_TYPE + k);
            if (acc->has_layer[k] && acc->win[k] != NULL) {
                LnvValue mv;
                LnvResult r;
                lnv_uival_materialize_(ui, &acc->win[k]->value, &mv);
                r = lnv_uiprop_set_layer_(ui, n, pe, layer, &mv, false);
                if (r != LNV_OK) return r;
            } else {
                lnv_uiprop_clear_layer_(ui, n, pe, layer, false);
            }
        }

        new_base_src = lnv_uiprop_eval_base_(ui, n, pe, &new_base);

        if (states_changed && !lnv_uival_pub_equals_(&old_base, &new_base)) {
            const LnvUiCompiledSetter_ *win_setter = NULL;
            if (new_base_src >= LNV_SOURCE_STYLE_TYPE && new_base_src <= LNV_SOURCE_STYLE_STATE) {
                uint32_t widx = (uint32_t)(new_base_src - LNV_SOURCE_STYLE_TYPE);
                if (acc->has_layer[widx]) win_setter = acc->win[widx];
            }
            if (win_setter != NULL && win_setter->transition_ns > 0) {
                lnv_uianim_start_transition_(ui, n, pe, &old_disp, &new_base, win_setter->transition_ns,
                                             win_setter->transition_easing);
            } else {
                lnv_uianim_cancel_transition_(ui, n->self_handle, pe->id);
            }
        }

        (void)lnv_uiprop_eval_(ui, n, pe, &new_disp);
        if (!lnv_uival_pub_equals_(&old_disp, &new_disp)) {
            lnv_uiprop_notify_change_(ui, n, pe);
        }
    }

    n->styled_states = n->states;
    n->styled_theme_id = eff_theme->theme_id;
    n->styled_reg_version = ui->registry_version;
    n->has_styled_once = true;
    n->dirty &= ~LNV_UI_DIRTY_STYLE;
    return LNV_OK;
}

static LnvResult lnv_uistyle_reconcile_rec_(LnvUi *ui, LnvUiNode_ *n, LnvUiNode_ *parent,
                                            const LnvTheme *inherited_theme, bool parent_disabled)
{
    const LnvTheme *eff_theme = n->theme != NULL ? n->theme : inherited_theme;
    const LnvUiPropEntry_ *p_enabled = lnv_uireg_prop_by_id_(ui, LNV_PROP_ENABLED);
    LnvValue ev;
    bool self_disabled = false;
    bool eff_disabled;
    LnvStates desired_disabled_bit;
    LnvNode child;
    LnvResult r;

    /* 1. Reconcile inherited properties from parent (whose styles are already finalized). */
    if (parent != NULL) {
        r = lnv_uiprop_reconcile_node_inherited_(ui, parent, n);
        if (r != LNV_OK) return r;
    } else {
        n->dirty &= ~LNV_UI_DIRTY_INHERIT;
    }

    /* 2. Sync LNV_STATE_DISABLED from parent disabled state and node's own `enabled` property. */
    if (p_enabled != NULL) {
        (void)lnv_uiprop_eval_(ui, n, p_enabled, &ev);
        if (ev.type == LNV_VALUE_BOOL && !ev.u.b) self_disabled = true;
    }
    eff_disabled = parent_disabled || self_disabled;
    desired_disabled_bit = eff_disabled ? LNV_STATE_DISABLED : 0u;
    if ((n->states & LNV_STATE_DISABLED) != desired_disabled_bit) {
        n->states = (n->states & ~LNV_STATE_DISABLED) | desired_disabled_bit;
        n->dirty |= LNV_UI_DIRTY_STYLE;
    }

    /* 3. Evaluate styles on `n` if dirty, never styled, theme changed, or registry updated. */
    if (eff_theme != NULL &&
        ((n->dirty & LNV_UI_DIRTY_STYLE) != 0u || !n->has_styled_once ||
         n->styled_theme_id != eff_theme->theme_id || n->styled_reg_version != ui->registry_version)) {
        r = lnv_uistyle_apply_node_(ui, n, eff_theme);
        if (r != LNV_OK) return r;

        /* If a style rule changed `enabled` on `n`, sync LNV_STATE_DISABLED once more. */
        if (p_enabled != NULL) {
            bool new_self_disabled = false;
            bool new_eff_disabled;
            (void)lnv_uiprop_eval_(ui, n, p_enabled, &ev);
            if (ev.type == LNV_VALUE_BOOL && !ev.u.b) new_self_disabled = true;
            new_eff_disabled = parent_disabled || new_self_disabled;
            if (new_eff_disabled != eff_disabled) {
                eff_disabled = new_eff_disabled;
                n->states = (n->states & ~LNV_STATE_DISABLED) | (eff_disabled ? LNV_STATE_DISABLED : 0u);
                r = lnv_uistyle_apply_node_(ui, n, eff_theme);
                if (r != LNV_OK) return r;
            }
        }
    }

    /* 4. Recurse into children top-down. */
    child = n->first_child;
    while (child.id != 0u) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, child);
        if (cn == NULL) break;
        r = lnv_uistyle_reconcile_rec_(ui, cn, n, eff_theme, eff_disabled);
        if (r != LNV_OK) return r;
        child = cn->next_sibling;
    }
    return LNV_OK;
}

LnvResult lnv_uistyle_reconcile_(LnvUi *ui)
{
    LnvUiNode_ *root = lnv_ui_get_node_(ui, ui->root);
    if (root == NULL) return LNV_OK;
    return lnv_uistyle_reconcile_rec_(ui, root, NULL, ui->theme, false);
}

/* ==== Public Node State, Style Class & Theme Scope APIs (RFC-0011 §8) ======================== */

LnvStates lnv_node_states(const LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n;
    if (ui == NULL || lnv_context_check_thread(ui->ctx) != LNV_OK) return 0u;
    n = lnv_ui_get_node_(ui, node);
    return n != NULL ? n->states : 0u;
}

LnvResult lnv_node_set_state(LnvUi *ui, LnvNode node, LnvStates states, bool on)
{
    LnvUiNode_ *n;
    LnvStates next;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_enter_(ui, "lnv_node_set_state");
    if (r != LNV_OK) return r;
    if ((states & (LNV_UI_MANAGED_STATES_ | LNV_UI_RESERVED_STATES_)) != 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                            "lnv_node_set_state: cannot directly modify UI-managed or reserved state bits (0x%x)",
                            (unsigned)states);
    }
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    next = on ? (n->states | states) : (n->states & ~states);
    if (next != n->states) {
        n->states = next;
        lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_STYLE | LNV_UI_DIRTY_SEMANTICS);
    }
    return LNV_OK;
}

static bool lnv_uistyle_valid_class_name_(const char *s, size_t *out_len)
{
    size_t i, len;
    if (s == NULL || s[0] == '\0') return false;
    len = strlen(s);
    if (len > LNV_UI_MAX_CLASS_NAME_LEN) return false;
    if (!lnv_uival_utf8_valid_(s, len)) return false;
    for (i = 0u; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c <= 0x20u || c == (unsigned char)'.') return false;
    }
    *out_len = len;
    return true;
}

LnvResult lnv_node_add_class(LnvUi *ui, LnvNode node, const char *style_class)
{
    LnvUiNode_ *n;
    size_t len = 0u;
    uint32_t sid = 0u, i;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_enter_(ui, "lnv_node_add_class");
    if (r != LNV_OK) return r;
    if (!lnv_uistyle_valid_class_name_(style_class, &len)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_node_add_class: invalid style class name");
    }
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;

    r = lnv_uival_intern_(&ui->strings, style_class, len, &sid);
    if (r != LNV_OK) return r;
    for (i = 0u; i < n->style_class_count; ++i) {
        if (n->style_classes[i] == sid) {
            lnv_uival_str_release_(&ui->strings, sid);
            return LNV_OK;
        }
    }
    if (n->style_class_count >= n->style_class_cap) {
        uint32_t new_cap = n->style_class_cap == 0u ? 4u : n->style_class_cap * 2u;
        size_t old_b = (size_t)n->style_class_cap * sizeof(uint32_t);
        size_t new_b;
        uint32_t *nc;
        if (lnv_mul_overflow_size((size_t)new_cap, sizeof(uint32_t), &new_b)) {
            lnv_uival_str_release_(&ui->strings, sid);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        nc = (uint32_t *)lnv_realloc(ui->alloc, n->style_classes, old_b, new_b, LNV_ALIGNOF(uint32_t));
        if (nc == NULL) {
            lnv_uival_str_release_(&ui->strings, sid);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        n->style_classes = nc;
        n->style_class_cap = new_cap;
    }
    n->style_classes[n->style_class_count++] = sid;
    lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_STYLE);
    return LNV_OK;
}

LnvResult lnv_node_remove_class(LnvUi *ui, LnvNode node, const char *style_class)
{
    LnvUiNode_ *n;
    size_t len = 0u;
    uint32_t i;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_enter_(ui, "lnv_node_remove_class");
    if (r != LNV_OK) return r;
    if (!lnv_uistyle_valid_class_name_(style_class, &len)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_node_remove_class: invalid style class name");
    }
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;

    for (i = 0u; i < n->style_class_count; ++i) {
        size_t slen = 0u;
        const char *s = lnv_uival_str_cstr_(&ui->strings, n->style_classes[i], &slen);
        if (s != NULL && slen == len && memcmp(s, style_class, len) == 0) {
            lnv_uival_str_release_(&ui->strings, n->style_classes[i]);
            if (i + 1u < n->style_class_count) {
                memmove(&n->style_classes[i], &n->style_classes[i + 1u],
                        (size_t)(n->style_class_count - i - 1u) * sizeof(uint32_t));
            }
            n->style_class_count--;
            lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_STYLE);
            return LNV_OK;
        }
    }
    return LNV_OK;
}

bool lnv_node_has_class(const LnvUi *ui, LnvNode node, const char *style_class)
{
    const LnvUiNode_ *n;
    size_t len;
    uint32_t i;
    if (ui == NULL || style_class == NULL || style_class[0] == '\0') return false;
    if (lnv_context_check_thread(ui->ctx) != LNV_OK) return false;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return false;
    len = strlen(style_class);
    for (i = 0u; i < n->style_class_count; ++i) {
        size_t slen = 0u;
        const char *s = lnv_uival_str_cstr_(&ui->strings, n->style_classes[i], &slen);
        if (s != NULL && slen == len && memcmp(s, style_class, len) == 0) return true;
    }
    return false;
}

LnvResult lnv_ui_set_theme(LnvUi *ui, LnvTheme *theme)
{
    LnvTheme *next = NULL;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_enter_(ui, "lnv_ui_set_theme");
    if (r != LNV_OK) return r;
    if (theme != NULL) {
        if (theme->ctx != ui->ctx) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_set_theme: theme belongs to different LnvContext");
        }
        lnv_theme_retain(theme);
        next = theme;
    } else {
        r = lnv_theme_create_builtin(ui->ctx, LNV_BUILTIN_THEME_LIGHT, NULL, &next);
        if (r != LNV_OK) return r;
    }
    if (ui->theme != NULL) lnv_theme_release(ui->theme);
    ui->theme = next;
    lnv_uistyle_mark_subtree_dirty_(ui, ui->root);
    return LNV_OK;
}

LnvResult lnv_node_set_theme(LnvUi *ui, LnvNode node, LnvTheme *theme)
{
    LnvUiNode_ *n;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_enter_(ui, "lnv_node_set_theme");
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    if (theme != NULL) {
        if (theme->ctx != ui->ctx) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_node_set_theme: theme belongs to different LnvContext");
        }
        lnv_theme_retain(theme);
    }
    if (n->theme != NULL) lnv_theme_release(n->theme);
    n->theme = theme;
    lnv_uistyle_mark_subtree_dirty_(ui, node);
    return LNV_OK;
}
