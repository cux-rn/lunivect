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
     LNV_STATE_DISABLED | LNV_STATE_DROP_TARGET | LNV_STATE_DRAGGED)
#define LNV_UI_RESERVED_STATES_ 0xFF00u

/* ==== Immutable LnvTheme Storage (Any-Thread, Self-Owned Memory) ============================= */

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
    bool of_class;               /* one of LnvWidgetClassDesc.default_rules of class_slot, and not of the theme */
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
    uint32_t of_class[3];        /* 1 + the class that win[] is a default rule of; 0: it is of the theme */
} LnvUiStyleAccum_;

typedef struct LnvUiStyleDiff_ {
    uint32_t prop_slot;
    LnvValue old_disp;
    LnvValue old_base;
    const LnvUiStylePropEntry_ *new_entry;
    uint32_t kept_list;          /* 1 + where the items of old_disp are in style_diff_lists; 0: not there */
} LnvUiStyleDiff_;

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

void lnv_theme_val_free_(const LnvAllocator *alloc, LnvThemeOwnedVal_ *ov)
{
    uint32_t i;
    if (ov->str_buf != NULL) {
        lnv_free(alloc, ov->str_buf, ov->str_cap, 1u);
        ov->str_buf = NULL;
        ov->str_cap = 0u;
    }
    if (ov->stops != NULL) {
        lnv_uival_free_brush_(alloc, &ov->val.u.brush);
        ov->stops = NULL;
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
    if (ov->list != NULL) {
        lnv_free(alloc, ov->list, ov->list_bytes, LNV_ALIGNOF(LnvFilterOp));
        ov->list = NULL;
        ov->list_bytes = 0u;
    }
    memset(&ov->val, 0, sizeof(ov->val));
}

LnvResult lnv_theme_val_copy_(const LnvAllocator *alloc, const LnvValue *src, LnvThemeOwnedVal_ *dst)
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
        r = lnv_uival_copy_brush_(alloc, &src->u.brush, &dst->val.u.brush);
        if (r != LNV_OK) return r;
        dst->stops = dst->val.u.brush.stops;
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
    } else if (src->type == LNV_VALUE_SHADOWS || src->type == LNV_VALUE_FILTERS) {   /* checked: the counts are small */
        bool shadows = src->type == LNV_VALUE_SHADOWS;
        const void *items = shadows ? (const void *)src->u.shadows.items : (const void *)src->u.filters.items;
        dst->list_bytes = shadows ? (size_t)src->u.shadows.count * sizeof(LnvUiShadow)
                                  : (size_t)src->u.filters.count * sizeof(LnvFilterOp);
        if (dst->list_bytes > 0u) {
            dst->list = lnv_alloc(alloc, dst->list_bytes, LNV_ALIGNOF(LnvFilterOp));
            if (dst->list == NULL) return LNV_ERR_OUT_OF_MEMORY;
            memcpy(dst->list, items, dst->list_bytes);
        }
        if (shadows) dst->val.u.shadows.items = (const LnvUiShadow *)dst->list;
        else dst->val.u.filters.items = (const LnvFilterOp *)dst->list;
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

/* `both`: a setter can have a value for when its token is missing. In a theme such a value is not looked at, and can be anything. */
static LnvResult lnv_theme_create_internal_(LnvContext *ctx, const LnvThemeDesc *desc, bool is_builtin, bool both,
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
                const char *cp = sr->style_class;
                uint32_t class_cnt = 0u;
                if (!lnv_uival_utf8_valid_(sr->style_class, clen)) {
                    r = lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_theme_create: invalid style_class UTF-8");
                    goto fail;
                }
                while (*cp != '\0') {
                    while (*cp == '.' || *cp == ' ' || *cp == '\t') cp++;
                    if (*cp == '\0') break;
                    while (*cp != '\0' && *cp != '.' && *cp != ' ' && *cp != '\t') cp++;
                    class_cnt++;
                    if (class_cnt > 32u) {
                        r = lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED,
                                             "lnv_theme_create: rule %u exceeds 32 style classes", (unsigned)i);
                        goto fail;
                    }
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
                    }
                    if (ds->token == NULL || (both && ss->value.type != LNV_VALUE_NONE)) {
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
    return lnv_theme_create_internal_(ctx, desc, false, false, out_theme);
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
        size_t copy_n;
        if (options->size < sizeof(opts)) {
            return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_theme_create_builtin: invalid options");
        }
        copy_n = options->size < sizeof(opts) ? options->size : sizeof(opts);
        memcpy(&opts, options, copy_n);
        opts.size = (uint32_t)sizeof(opts);
        if (opts.density > LNV_DENSITY_COMFORTABLE) {
            return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_theme_create_builtin: invalid options");
        }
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
    return lnv_theme_create_internal_(ctx, &td, true, false, out_theme);
}

LnvResult lnv_theme_create_rules_(LnvContext *ctx, const LnvStyleRule *rules, uint32_t count, LnvTheme **out_theme)
{
    LnvThemeDesc td = lnv_theme_desc_default();
    td.rules = rules;
    td.rule_count = count;
    return lnv_theme_create_internal_(ctx, &td, false, true, out_theme);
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

/* ==== Compiled Theme Cache & Cached Style Sets (Owner-Thread) ================================ */

static void lnv_uistyle_free_rule_(LnvUi *ui, LnvUiCompiledRule_ *cr)
{
    uint32_t j;
    if (cr->class_str_ids != NULL) {
        for (j = 0u; j < cr->class_str_count; ++j) lnv_uival_str_release_(&ui->strings, cr->class_str_ids[j]);
        lnv_free(ui->alloc, cr->class_str_ids, (size_t)cr->class_str_count * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    if (cr->setters != NULL) {
        for (j = 0u; j < cr->setter_count; ++j) lnv_uival_free_(ui, &cr->setters[j].value);
        lnv_free(ui->alloc, cr->setters, (size_t)cr->setter_cap * sizeof(LnvUiCompiledSetter_),
                 LNV_ALIGNOF(LnvUiCompiledSetter_));
    }
    memset(cr, 0, sizeof(*cr));
}

static void lnv_uistyle_free_compiled_(LnvUi *ui, LnvUiCompiledTheme_ *ct)
{
    uint32_t i;
    if (ct == NULL) return;
    if (ct->rules != NULL) {
        for (i = 0u; i < ct->rule_count; ++i) lnv_uistyle_free_rule_(ui, &ct->rules[i]);
        lnv_free(ui->alloc, ct->rules, (size_t)ct->rule_cap * sizeof(LnvUiCompiledRule_),
                 LNV_ALIGNOF(LnvUiCompiledRule_));
    }
    lnv_free(ui->alloc, ct, sizeof(LnvUiCompiledTheme_), LNV_ALIGNOF(LnvUiCompiledTheme_));
}

static void lnv_uistyle_free_set_(LnvUi *ui, LnvUiStyleSet_ *ss)
{
    uint32_t i;
    if (ss == NULL) return;
    if (ss->class_str_ids != NULL) {
        for (i = 0u; i < ss->class_str_count; ++i) {
            lnv_uival_str_release_(&ui->strings, ss->class_str_ids[i]);
        }
        lnv_free(ui->alloc, ss->class_str_ids, (size_t)ss->class_str_count * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    if (ss->entries != NULL) {
        lnv_free(ui->alloc, ss->entries, (size_t)ss->entry_cap * sizeof(LnvUiStylePropEntry_),
                 LNV_ALIGNOF(LnvUiStylePropEntry_));
    }
    lnv_free(ui->alloc, ss, sizeof(LnvUiStyleSet_), LNV_ALIGNOF(LnvUiStyleSet_));
}

LnvResult lnv_uistyle_init_(LnvUi *ui)
{
    lnv_vec_init(&ui->compiled_themes, ui->alloc, sizeof(LnvUiCompiledTheme_ *), LNV_ALIGNOF(LnvUiCompiledTheme_ *));
    lnv_vec_init(&ui->style_sets, ui->alloc, sizeof(LnvUiStyleSet_ *), LNV_ALIGNOF(LnvUiStyleSet_ *));
    ui->style_set_buckets = NULL;
    ui->style_set_bucket_cap = 0u;
    lnv_vec_init(&ui->style_scratch, ui->alloc, sizeof(LnvUiStyleAccum_), LNV_ALIGNOF(LnvUiStyleAccum_));
    lnv_vec_init(&ui->style_diff_scratch, ui->alloc, sizeof(LnvUiStyleDiff_), LNV_ALIGNOF(LnvUiStyleDiff_));
    lnv_vec_init(&ui->style_diff_lists, ui->alloc, sizeof(LnvFilterOp), LNV_ALIGNOF(LnvFilterOp));
    (void)lnv_vec_reserve(&ui->style_scratch, 32u);
    (void)lnv_vec_reserve(&ui->style_diff_scratch, 32u);
    return LNV_OK;
}

void lnv_uistyle_destroy_(LnvUi *ui)
{
    size_t i;
    for (i = 0u; i < ui->style_sets.count; ++i) {
        LnvUiStyleSet_ *ss = *LNV_VEC_AT(&ui->style_sets, LnvUiStyleSet_ *, i);
        lnv_uistyle_free_set_(ui, ss);
    }
    lnv_vec_destroy(&ui->style_sets);
    if (ui->style_set_buckets != NULL) {
        lnv_free(ui->alloc, ui->style_set_buckets, (size_t)ui->style_set_bucket_cap * sizeof(uint32_t),
                 LNV_ALIGNOF(uint32_t));
        ui->style_set_buckets = NULL;
        ui->style_set_bucket_cap = 0u;
    }
    for (i = 0u; i < ui->compiled_themes.count; ++i) {
        LnvUiCompiledTheme_ *ct = *LNV_VEC_AT(&ui->compiled_themes, LnvUiCompiledTheme_ *, i);
        lnv_uistyle_free_compiled_(ui, ct);
    }
    lnv_vec_destroy(&ui->compiled_themes);
    lnv_vec_destroy(&ui->style_scratch);
    lnv_vec_destroy(&ui->style_diff_scratch);
    lnv_vec_destroy(&ui->style_diff_lists);
}

static void lnv_uistyle_set_node_style_(LnvUi *ui, LnvUiNode_ *n, LnvUiStyleSet_ *next)
{
    LnvUiStyleSet_ *prev = n->style_set;
    if (prev == next) return;
    if (next != NULL) next->ref_count++;
    if (prev != NULL) {
        if (prev->ref_count > 0u) prev->ref_count--;
        if (prev->ref_count == 0u && prev->registry_version != ui->registry_version) {
            ui->style_gc_needed = true;
        }
    }
    n->style_set = next;
}

void lnv_uistyle_free_node_(LnvUi *ui, LnvUiNode_ *n)
{
    uint32_t i;
    if (n->theme != NULL) {
        lnv_theme_release(n->theme);
        n->theme = NULL;
        if (ui->subtree_theme_node_count > 0u) ui->subtree_theme_node_count--;
        ui->style_gc_needed = true;
    }
    if (n->style_classes != NULL) {
        for (i = 0u; i < (uint32_t)n->style_class_count; ++i) {
            lnv_uival_str_release_(&ui->strings, n->style_classes[i]);
        }
        lnv_free(ui->alloc, n->style_classes, (size_t)n->style_class_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
        n->style_classes = NULL;
        n->style_class_count = 0u;
        n->style_class_cap = 0u;
    }
    lnv_uistyle_set_node_style_(ui, n, NULL);
}

void lnv_uistyle_mark_subtree_dirty_(LnvUi *ui, LnvNode root)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, root);
    LnvUiNode_ *anc;
    LnvNode child;
    if (n == NULL) return;
    n->dirty |= (uint16_t)(LNV_UI_DIRTY_STYLE | LNV_UI_DIRTY_SUBTREE_STYLE);
    ui->tree_dirty |= LNV_UI_DIRTY_STYLE;
    /* Bubble SUBTREE_STYLE up to ancestors so dirty-path pruning reaches this subtree. */
    anc = n;
    while (anc->parent.id != 0u) {
        LnvUiNode_ *p = lnv_ui_get_node_(ui, anc->parent);
        if (p == NULL || (p->dirty & LNV_UI_DIRTY_SUBTREE_STYLE) != 0u) break;
        p->dirty |= (uint16_t)LNV_UI_DIRTY_SUBTREE_STYLE;
        anc = p;
    }
    child = n->first_child;
    while (child.id != 0u) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, child);
        if (cn == NULL) break;
        lnv_uistyle_mark_subtree_dirty_(ui, child);
        child = cn->next_sibling;
    }
}

void lnv_uistyle_mark_all_dirty_(LnvUi *ui)
{
    size_t i;
    lnv_uistyle_mark_subtree_dirty_(ui, ui->root);
    for (i = 0u; i < ui->popups.count; ++i) {
        lnv_uistyle_mark_subtree_dirty_(ui, LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, i)->content);
    }
    for (i = 0u; i < LNV_UI_MAX_VIEWPORTS; ++i) {
        const LnvUiNode_ *vn = ui->viewports[i].active ? lnv_ui_get_node_(ui, ui->viewports[i].root) : NULL;
        if (vn != NULL && vn->parent.id == 0u) lnv_uistyle_mark_subtree_dirty_(ui, ui->viewports[i].root);
    }
}

/* ==== Text as large as the user wants it ====================================================== */

LnvResult lnv_ui_set_font_scale(LnvUi *ui, float scale)
{
    uint32_t cursor = 0u;
    uint64_t raw = 0u;
    void *payload = NULL;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL && isfinite(scale) && scale > 0.0f);
    r = lnv_ui_check_mutable_(ui, "lnv_ui_set_font_scale");
    if (r != LNV_OK) return r;
    scale = lnv_clampf(scale, 0.5f, 3.0f);
    if (scale == ui->font_scale) return LNV_OK;
    /* The nodes have the new size at once, so that the next pass over the styles finds no property that has changed. */
    while (lnv_handle_table_next(&ui->nodes, &cursor, &raw, &payload)) {
        LnvUiNode_ *n = (LnvUiNode_ *)payload;
        if (n == NULL) continue;
        n->inherit_cache.font_size = n->inherit_cache.font_size / ui->font_scale * scale;
        lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    }
    ui->font_scale = scale;
    lnv_uistyle_mark_all_dirty_(ui);
    return LNV_OK;
}

float lnv_ui_font_scale(const LnvUi *ui)
{
    if (ui == NULL || lnv_ui_enter_(ui, "lnv_ui_font_scale") != LNV_OK) return 1.0f;
    return ui->font_scale;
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
        if (len == 0u) break;
        if (cnt >= 32u) {
            uint32_t k;
            for (k = 0u; k < cnt; ++k) lnv_uival_str_release_(&ui->strings, ids_tmp[k]);
            return LNV_ERR_LIMIT_EXCEEDED;
        }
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

/* Is `io_value` a value for the property? A color is one for a brush. */
static bool lnv_uistyle_fits_(const LnvUi *ui, const LnvUiPropEntry_ *pe, LnvValue *io_value)
{
    if (pe->type == LNV_VALUE_BRUSH) lnv_uival_wide_to_brush_(io_value);
    if (pe->type == LNV_VALUE_BRUSH && io_value->type == LNV_VALUE_COLOR) {
        *io_value = lnv_theme_make_brush_(lnv_paint_solid(io_value->u.color));
    }
    return lnv_uival_validate_(ui, pe, io_value) == LNV_OK;
}

/* Makes the next rule of `ct` out of `sr`, which is one of `layer_th`, or one of the default rules of `cls`; none if nothing of it is
 * of use. LNV_ERR_OUT_OF_MEMORY: `ct` is to be freed, with what the rule has already (interned class names, setters). */
static LnvResult lnv_uistyle_compile_rule_(LnvUi *ui, LnvUiCompiledTheme_ *ct, const LnvTheme *theme, const LnvTheme *layer_th,
                                           const LnvUiClassEntry_ *cls, const LnvThemeOwnedRule_ *sr)
{
    LnvUiCompiledRule_ *dr = &ct->rules[ct->rule_count];
    uint32_t si;
    size_t sbytes;

    dr->class_slot = UINT32_MAX;
    dr->of_class = cls != NULL;
    if (cls != NULL) {
        dr->class_slot = cls->slot;
    } else if (sr->widget != NULL) {
        const LnvUiClassEntry_ *of = lnv_uireg_class_by_name_(ui, sr->widget);
        if (of == NULL) {
            if (!layer_th->is_builtin) {
                lnv_log_write(lnv_context_log_sink(ui->ctx), LNV_LOG_WARN, "ui", NULL, 0,
                              "style rule references unregistered widget '%s'; rule skipped", sr->widget);
            }
            return LNV_OK;
        }
        dr->class_slot = of->slot;
    }
    if (sr->setter_count == 0u) return LNV_OK;

    ct->rule_count++;
    if (sr->style_class != NULL &&
        lnv_uistyle_parse_classes_(ui, sr->style_class, &dr->class_str_ids, &dr->class_str_count) != LNV_OK) {
        return LNV_ERR_OUT_OF_MEMORY;
    }
    dr->states = sr->states;
    if (sr->states != 0u) dr->layer = LNV_SOURCE_STYLE_STATE;
    else if (dr->class_str_count > 0u) dr->layer = LNV_SOURCE_STYLE_CLASS;
    else dr->layer = LNV_SOURCE_STYLE_TYPE;

    if (lnv_mul_overflow_size((size_t)sr->setter_count, sizeof(LnvUiCompiledSetter_), &sbytes)) return LNV_ERR_OUT_OF_MEMORY;
    dr->setters = (LnvUiCompiledSetter_ *)lnv_alloc(ui->alloc, sbytes, LNV_ALIGNOF(LnvUiCompiledSetter_));
    if (dr->setters == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(dr->setters, 0, sbytes);
    dr->setter_cap = sr->setter_count;

    for (si = 0u; si < sr->setter_count; ++si) {
        const LnvThemeOwnedSetter_ *ss = &sr->setters[si];
        const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_name_(ui, ss->property);
        const char *of = cls != NULL ? cls->name : "", *dot = cls != NULL ? "." : "";
        LnvUiCompiledSetter_ *ds = &dr->setters[dr->setter_count];
        LnvValue raw;
        bool missing = false, fits = false;
        if (pe == NULL) {
            lnv_log_write(lnv_context_log_sink(ui->ctx), LNV_LOG_WARN, "ui", NULL, 0,
                          "style setter references unknown property '%s'; skipped", ss->property);
            continue;
        }
        if (ss->token != NULL) {
            missing = lnv_theme_token(theme, ss->token, &raw) != LNV_OK;
            fits = !missing && lnv_uistyle_fits_(ui, pe, &raw);
        }
        if (!fits && (ss->token == NULL || ss->owned.val.type != LNV_VALUE_NONE)) {
            raw = ss->owned.val;
            missing = false;
            fits = lnv_uistyle_fits_(ui, pe, &raw);
        }
        if (missing) {
            lnv_log_write(lnv_context_log_sink(ui->ctx), LNV_LOG_WARN, "ui", NULL, 0,
                          "style setter for '%s%s%s' references missing token '%s'; skipped", of, dot, ss->property, ss->token);
            continue;
        }
        if (!fits) {
            lnv_log_write(lnv_context_log_sink(ui->ctx), LNV_LOG_WARN, "ui", NULL, 0,
                          "style setter for '%s%s%s' has mismatched/invalid value; skipped", of, dot, ss->property);
            continue;
        }
        ds->prop_slot = pe->slot;
        ds->prop_id = pe->id;
        if (lnv_uival_copy_in_(ui, &raw, &ds->value) != LNV_OK) return LNV_ERR_OUT_OF_MEMORY;
        if (pe->id == LNV_PROP_ACCESSIBLE_HIDDEN && raw.type == LNV_VALUE_ENUM &&
            raw.u.bits != LNV_PROP_ACCESSIBLE_HIDDEN_NONE) {
            ui->sem_any_hidden = true;
        }
        ds->transition_ns = ss->transition_ns;
        ds->transition_easing = ss->transition_easing;
        dr->setter_count++;
    }
    if (dr->setter_count == 0u) {
        lnv_uistyle_free_rule_(ui, dr);
        ct->rule_count--;
    }
    return LNV_OK;
}

static const LnvUiCompiledTheme_ *lnv_uistyle_compile_theme_(LnvUi *ui, const LnvTheme *theme)
{
    size_t i, rbytes = 0u;
    const LnvTheme *chain[LNV_THEME_MAX_BASE_DEPTH + 1u];
    uint32_t chain_len = 0u, total_rules = ui->default_rules, ri;
    const LnvTheme *cur = theme;
    LnvUiCompiledTheme_ *ct;

    /* Check pointer-stable cache for exact (theme_id, registry_version). */
    for (i = 0u; i < ui->compiled_themes.count; ++i) {
        LnvUiCompiledTheme_ *e = *LNV_VEC_AT(&ui->compiled_themes, LnvUiCompiledTheme_ *, i);
        if (e->theme_id == theme->theme_id && e->registry_version == ui->registry_version) {
            return e;
        }
    }

    /* Collect inheritance chain [0]=derived .. [chain_len-1]=oldest ancestor. */
    while (cur != NULL && chain_len <= LNV_THEME_MAX_BASE_DEPTH) {
        chain[chain_len++] = cur;
        total_rules += cur->rule_count;
        cur = cur->base;
    }

    ct = (LnvUiCompiledTheme_ *)lnv_alloc(ui->alloc, sizeof(LnvUiCompiledTheme_), LNV_ALIGNOF(LnvUiCompiledTheme_));
    if (ct == NULL) return NULL;
    memset(ct, 0, sizeof(*ct));
    ct->theme_id = theme->theme_id;
    ct->registry_version = ui->registry_version;

    if (total_rules > 0u) {
        if (lnv_mul_overflow_size((size_t)total_rules, sizeof(LnvUiCompiledRule_), &rbytes)) goto fail;
        ct->rules = (LnvUiCompiledRule_ *)lnv_alloc(ui->alloc, rbytes, LNV_ALIGNOF(LnvUiCompiledRule_));
        if (ct->rules == NULL) goto fail;
        memset(ct->rules, 0, rbytes);
        ct->rule_cap = total_rules;

        /* First what the classes say themselves, a base before what is based on it: lnv_uistyle_get_or_build_set_ needs that order. */
        for (i = 0u; ui->default_rules > 0u && i < ui->classes.count; ++i) {
            const LnvUiClassEntry_ *c = *LNV_VEC_AT(&ui->classes, LnvUiClassEntry_ *, i);
            for (ri = 0u; c->default_rules != NULL && ri < c->default_rules->rule_count; ++ri) {
                if (lnv_uistyle_compile_rule_(ui, ct, theme, theme, c, &c->default_rules->rules[ri]) != LNV_OK) goto fail;
            }
        }
        /* Walk oldest ancestor -> derived so derived rules appear later and win ties (RFC-0011 §8). */
        while (chain_len > 0u) {
            const LnvTheme *layer_th = chain[--chain_len];
            for (ri = 0u; ri < layer_th->rule_count; ++ri) {
                if (lnv_uistyle_compile_rule_(ui, ct, theme, layer_th, NULL, &layer_th->rules[ri]) != LNV_OK) goto fail;
            }
        }
        if (ct->rule_count == 0u) {
            lnv_free(ui->alloc, ct->rules, rbytes, LNV_ALIGNOF(LnvUiCompiledRule_));
            ct->rules = NULL;
            ct->rule_cap = 0u;
        }
    }

    if (lnv_vec_push(&ui->compiled_themes, &ct) == LNV_OK) return ct;
fail:
    lnv_uistyle_free_compiled_(ui, ct);
    return NULL;
}

/* ==== Resolved Style-Set Cache Keyed by (theme, reg_ver, class, classes[], states) =========== */

static uint64_t lnv_uistyle_hash_key_(uint64_t theme_id, uint32_t reg_ver, uint32_t class_slot, LnvStates states,
                                      const uint32_t *class_ids, uint32_t class_count)
{
    uint64_t h = 14695981039346656037ULL;
    uint32_t i;
    h = (h ^ theme_id) * 1099511628211ULL;
    h = (h ^ (uint64_t)reg_ver) * 1099511628211ULL;
    h = (h ^ (uint64_t)class_slot) * 1099511628211ULL;
    h = (h ^ (uint64_t)states) * 1099511628211ULL;
    h = (h ^ (uint64_t)class_count) * 1099511628211ULL;
    for (i = 0u; i < class_count; ++i) {
        h = (h ^ (uint64_t)class_ids[i]) * 1099511628211ULL;
    }
    return h != 0u ? h : 1u;
}

static bool lnv_uistyle_key_eq_(const LnvUiStyleSet_ *ss, uint64_t key_hash, uint64_t theme_id, uint32_t reg_ver,
                                uint32_t class_slot, LnvStates states, const uint32_t *class_ids, uint32_t class_count)
{
    if (ss->key_hash != key_hash || ss->theme_id != theme_id || ss->registry_version != reg_ver ||
        ss->class_slot != class_slot || ss->states != states || ss->class_str_count != class_count) {
        return false;
    }
    if (class_count > 0u && memcmp(ss->class_str_ids, class_ids, (size_t)class_count * sizeof(uint32_t)) != 0) {
        return false;
    }
    return true;
}

static bool lnv_uistyle_classes_match_(const uint32_t *node_ids, uint32_t node_count, const LnvUiCompiledRule_ *rule)
{
    uint32_t i, j;
    for (i = 0u; i < rule->class_str_count; ++i) {
        uint32_t want = rule->class_str_ids[i];
        bool found = false;
        for (j = 0u; j < node_count; ++j) {
            if (node_ids[j] == want) {
                found = true;
                break;
            }
        }
        if (!found) return false;
    }
    return true;
}

static LnvResult lnv_uistyle_rehash_sets_(LnvUi *ui, uint32_t new_cap)
{
    size_t bytes;
    uint32_t *nb;
    size_t i;
    if (lnv_mul_overflow_size((size_t)new_cap, sizeof(uint32_t), &bytes)) return LNV_ERR_OUT_OF_MEMORY;
    nb = (uint32_t *)lnv_alloc(ui->alloc, bytes, LNV_ALIGNOF(uint32_t));
    if (nb == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(nb, 0, bytes);
    for (i = 0u; i < ui->style_sets.count; ++i) {
        const LnvUiStyleSet_ *ss = *LNV_VEC_AT(&ui->style_sets, LnvUiStyleSet_ *, i);
        uint32_t mask = new_cap - 1u;
        uint32_t slot = (uint32_t)ss->key_hash & mask;
        while (nb[slot] != 0u) slot = (slot + 1u) & mask;
        nb[slot] = (uint32_t)(i + 1u);
    }
    if (ui->style_set_buckets != NULL) {
        lnv_free(ui->alloc, ui->style_set_buckets, (size_t)ui->style_set_bucket_cap * sizeof(uint32_t),
                 LNV_ALIGNOF(uint32_t));
    }
    ui->style_set_buckets = nb;
    ui->style_set_bucket_cap = new_cap;
    return LNV_OK;
}

static LnvUiStyleSet_ *lnv_uistyle_get_or_build_set_(LnvUi *ui, const LnvTheme *eff_theme, uint32_t class_slot,
                                                     const uint32_t *class_ids, uint32_t class_count,
                                                     LnvStates states)
{
    uint64_t kh = lnv_uistyle_hash_key_(eff_theme->theme_id, ui->registry_version, class_slot, states, class_ids,
                                        class_count);
    const LnvUiCompiledTheme_ *ct;
    LnvUiStyleSet_ *ss;
    uint32_t i, j, k;

    /* 1. O(1) hash lookup in style-set cache (ZERO allocations on warm hit). */
    if (ui->style_set_buckets != NULL && ui->style_set_bucket_cap > 0u) {
        uint32_t mask = ui->style_set_bucket_cap - 1u;
        uint32_t slot = (uint32_t)kh & mask;
        while (ui->style_set_buckets[slot] != 0u) {
            LnvUiStyleSet_ *cand =
                *LNV_VEC_AT(&ui->style_sets, LnvUiStyleSet_ *, (size_t)(ui->style_set_buckets[slot] - 1u));
            if (lnv_uistyle_key_eq_(cand, kh, eff_theme->theme_id, ui->registry_version, class_slot, states, class_ids,
                                    class_count)) {
                return cand;
            }
            slot = (slot + 1u) & mask;
        }
    }

    /* 2. Cache miss: compile theme (cached) and scan rules ONCE for this combination. */
    ct = lnv_uistyle_compile_theme_(ui, eff_theme);
    if (ct == NULL) return NULL;

    ui->style_scratch.count = 0u;
    for (i = 0u; i < ct->rule_count; ++i) {
        const LnvUiCompiledRule_ *cr = &ct->rules[i];
        uint32_t layer_idx;
        if (cr->class_slot != UINT32_MAX && !lnv_uireg_class_is_a_(ui, class_slot, cr->class_slot)) continue;
        if (cr->states != 0u && (states & cr->states) != cr->states) continue;
        if (cr->class_str_count > 0u && !lnv_uistyle_classes_match_(class_ids, class_count, cr)) continue;

        layer_idx = (uint32_t)(cr->layer - LNV_SOURCE_STYLE_TYPE);
        for (j = 0u; j < cr->setter_count; ++j) {
            const LnvUiCompiledSetter_ *cs = &cr->setters[j];
            const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_slot_(ui, cs->prop_slot);
            LnvUiStyleAccum_ *acc = NULL;
            if (pe == NULL) continue;
            if (!lnv_uireg_class_has_prop_(ui, class_slot, pe->id) && (pe->flags & LNV_PROP_INHERITS) == 0u) continue;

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
                if (lnv_vec_push(&ui->style_scratch, &fresh) != LNV_OK) return NULL;
                acc = LNV_VEC_AT(&ui->style_scratch, LnvUiStyleAccum_, ui->style_scratch.count - 1u);
            }
            /* What a class says itself comes first, and stays against a rule that is for more than this class: one for its base, or
             * for any widget. Once there is a better one everything is as if the class had said nothing. */
            if (cr->of_class) {
                acc->of_class[layer_idx] = cr->class_slot + 1u;
            } else if (acc->of_class[layer_idx] != 0u) {
                if (cr->class_str_count == 0u &&
                    (cr->class_slot == UINT32_MAX || !lnv_uireg_class_is_a_(ui, cr->class_slot, acc->of_class[layer_idx] - 1u))) {
                    continue;
                }
                acc->of_class[layer_idx] = 0u;
            }
            acc->has_layer[layer_idx] = true;
            acc->win[layer_idx] = cs;
        }
    }

    /* 3. Materialize immutable pointer-stable LnvUiStyleSet_ referencing compiled theme values (ZERO copy). */
    ss = (LnvUiStyleSet_ *)lnv_alloc(ui->alloc, sizeof(LnvUiStyleSet_), LNV_ALIGNOF(LnvUiStyleSet_));
    if (ss == NULL) return NULL;
    memset(ss, 0, sizeof(*ss));
    ss->key_hash = kh;
    ss->theme_id = eff_theme->theme_id;
    ss->registry_version = ui->registry_version;
    ss->class_slot = class_slot;
    ss->states = states;

    if (class_count > 0u) {
        size_t cbytes;
        if (lnv_mul_overflow_size((size_t)class_count, sizeof(uint32_t), &cbytes)) {
            lnv_uistyle_free_set_(ui, ss);
            return NULL;
        }
        ss->class_str_ids = (uint32_t *)lnv_alloc(ui->alloc, cbytes, LNV_ALIGNOF(uint32_t));
        if (ss->class_str_ids == NULL) {
            lnv_uistyle_free_set_(ui, ss);
            return NULL;
        }
        for (i = 0u; i < class_count; ++i) {
            ss->class_str_ids[i] = class_ids[i];
            lnv_uival_str_retain_(&ui->strings, class_ids[i]);
        }
        ss->class_str_count = class_count;
    }

    if (ui->style_scratch.count > 0u) {
        uint32_t n_ent = (uint32_t)ui->style_scratch.count;
        size_t ebytes;
        if (lnv_mul_overflow_size((size_t)n_ent, sizeof(LnvUiStylePropEntry_), &ebytes)) {
            lnv_uistyle_free_set_(ui, ss);
            return NULL;
        }
        ss->entries = (LnvUiStylePropEntry_ *)lnv_alloc(ui->alloc, ebytes, LNV_ALIGNOF(LnvUiStylePropEntry_));
        if (ss->entries == NULL) {
            lnv_uistyle_free_set_(ui, ss);
            return NULL;
        }
        ss->entry_cap = n_ent;
        ss->entry_count = 0u;

        for (i = 0u; i < n_ent; ++i) {
            const LnvUiStyleAccum_ *acc = LNV_VEC_AT(&ui->style_scratch, LnvUiStyleAccum_, i);
            const LnvUiCompiledSetter_ *win = NULL;
            LnvValueSource src = LNV_SOURCE_STYLE_TYPE;
            LnvUiStylePropEntry_ ent;
            uint32_t ins;
            /* Highest layer wins: STYLE_STATE (2) > STYLE_CLASS (1) > STYLE_TYPE (0). */
            if (acc->has_layer[2] && acc->win[2] != NULL) {
                win = acc->win[2];
                src = LNV_SOURCE_STYLE_STATE;
            } else if (acc->has_layer[1] && acc->win[1] != NULL) {
                win = acc->win[1];
                src = LNV_SOURCE_STYLE_CLASS;
            } else if (acc->has_layer[0] && acc->win[0] != NULL) {
                win = acc->win[0];
                src = LNV_SOURCE_STYLE_TYPE;
            }
            if (win == NULL) continue;
            memset(&ent, 0, sizeof(ent));
            ent.prop_id = acc->prop_id;
            ent.prop_slot = acc->prop_slot;
            ent.val = &win->value; /* BORROWED pointer into compiled theme: ZERO copy! */
            ent.source = src;
            ent.transition_ns = win->transition_ns;
            ent.transition_easing = win->transition_easing;

            /* Insertion-sort by prop_id ascending for O(log k) lookup and linear merge diffs. */
            ins = ss->entry_count;
            while (ins > 0u && ss->entries[ins - 1u].prop_id > ent.prop_id) {
                ss->entries[ins] = ss->entries[ins - 1u];
                ins--;
            }
            ss->entries[ins] = ent;
            ss->entry_count++;
        }
    }

    if (ui->style_set_bucket_cap == 0u || (ui->style_sets.count + 1u) * 10u >= (size_t)ui->style_set_bucket_cap * 6u) {
        uint32_t new_cap = ui->style_set_bucket_cap == 0u ? 64u : ui->style_set_bucket_cap * 2u;
        if (lnv_uistyle_rehash_sets_(ui, new_cap) != LNV_OK) {
            lnv_uistyle_free_set_(ui, ss);
            return NULL;
        }
    }
    if (lnv_vec_push(&ui->style_sets, &ss) != LNV_OK) {
        lnv_uistyle_free_set_(ui, ss);
        return NULL;
    }
    {
        uint32_t mask = ui->style_set_bucket_cap - 1u;
        uint32_t slot = (uint32_t)kh & mask;
        while (ui->style_set_buckets[slot] != 0u) slot = (slot + 1u) & mask;
        ui->style_set_buckets[slot] = (uint32_t)ui->style_sets.count;
    }
    return ss;
}

/* The items of an animated list belong to the animation, which the diff may replace or end: keep a copy. */
static LnvResult lnv_uistyle_keep_list_(LnvUi *ui, LnvUiStyleDiff_ *diff)
{
    const LnvValue *v = &diff->old_disp;
    bool shadows = v->type == LNV_VALUE_SHADOWS;
    const void *items = shadows ? (const void *)v->u.shadows.items : (const void *)v->u.filters.items;
    size_t bytes = shadows ? (size_t)v->u.shadows.count * sizeof(LnvUiShadow)
                           : (size_t)v->u.filters.count * sizeof(LnvFilterOp);
    size_t at = ui->style_diff_lists.count;
    LnvResult r;
    if (bytes == 0u) return LNV_OK;
    r = lnv_vec_resize(&ui->style_diff_lists, at + (bytes + sizeof(LnvFilterOp) - 1u) / sizeof(LnvFilterOp));
    if (r != LNV_OK) return r;
    memcpy(LNV_VEC_AT(&ui->style_diff_lists, LnvFilterOp, at), items, bytes);
    diff->kept_list = (uint32_t)at + 1u;
    return LNV_OK;
}

static LnvResult lnv_uistyle_apply_node_(LnvUi *ui, LnvNode node_h, LnvNode parent_h, const LnvTheme *eff_theme)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, node_h);
    const LnvUiNode_ *parent = parent_h.id != 0u ? lnv_ui_get_node_(ui, parent_h) : NULL;
    LnvUiStyleSet_ *old_set;
    LnvUiStyleSet_ *new_set;
    bool states_changed;
    bool tell_all; /* the widget has missed something the last time */
    uint32_t oi = 0u, ni = 0u;
    uint32_t oc;
    uint32_t nc = 0u;
    size_t i;

    if (n == NULL) return LNV_OK;
    old_set = n->style_set;
    states_changed = (old_set != NULL) && (n->states != n->styled_states);
    tell_all = (n->flags & LNV_UI_NODE_FLAG_TELL_STYLE) != 0u;
    oc = old_set != NULL ? old_set->entry_count : 0u;

    new_set = lnv_uistyle_get_or_build_set_(ui, eff_theme, n->class_slot, n->style_classes, (uint32_t)n->style_class_count,
                                            n->states);
    if (new_set == NULL) return LNV_ERR_OUT_OF_MEMORY;

    if (new_set == old_set && !tell_all) {
        n->styled_states = n->states;
        n->dirty &= (uint16_t)(0xFFFFu ^ LNV_UI_DIRTY_STYLE);
        lnv_uiprop_refresh_node_caches_(ui, n, parent);
        return LNV_OK;
    }

    /* Diff sorted old_set vs new_set in linear time (reusing style_diff_scratch -> ZERO allocs). */
    ui->style_diff_scratch.count = 0u;
    ui->style_diff_lists.count = 0u;
    nc = new_set->entry_count;
    while (oi < oc || ni < nc) {
        const LnvUiStylePropEntry_ *oe = oi < oc ? &old_set->entries[oi] : NULL;
        const LnvUiStylePropEntry_ *ne = ni < nc ? &new_set->entries[ni] : NULL;
        LnvPropId pid;
        uint32_t pslot;
        const LnvUiStylePropEntry_ *matched_ne = NULL;
        bool same = false;

        if (oe != NULL && (ne == NULL || oe->prop_id < ne->prop_id)) {
            pid = oe->prop_id;
            pslot = oe->prop_slot;
            matched_ne = NULL;
            oi++;
        } else if (ne != NULL && (oe == NULL || ne->prop_id < oe->prop_id)) {
            pid = ne->prop_id;
            pslot = ne->prop_slot;
            matched_ne = ne;
            ni++;
        } else if (oe != NULL && ne != NULL) {
            pid = oe->prop_id;
            pslot = oe->prop_slot;
            matched_ne = ne;
            same = (oe->val == ne->val && oe->source == ne->source);
            oi++;
            ni++;
        } else {
            break;
        }

        if (same && !tell_all) continue;
        if (lnv_uiprop_has_own_(n, pid)) continue;

        {
            const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_slot_(ui, pslot);
            LnvUiStyleDiff_ diff;
            if (pe == NULL) continue;
            memset(&diff, 0, sizeof(diff));
            diff.prop_slot = pslot;
            diff.new_entry = matched_ne;
            (void)lnv_uiprop_eval_(ui, n, pe, &diff.old_disp);
            (void)lnv_uiprop_eval_base_(ui, n, pe, &diff.old_base);
            if (n->first_anim_slot != LNV_UI_ANIM_SLOT_NONE &&
                (pe->type == LNV_VALUE_SHADOWS || pe->type == LNV_VALUE_FILTERS) &&
                lnv_uistyle_keep_list_(ui, &diff) != LNV_OK) {
                return LNV_ERR_OUT_OF_MEMORY;
            }
            if (lnv_vec_push(&ui->style_diff_scratch, &diff) != LNV_OK) return LNV_ERR_OUT_OF_MEMORY;
        }
    }

    for (i = 0u; ui->style_diff_lists.count > 0u && i < ui->style_diff_scratch.count; ++i) {
        LnvUiStyleDiff_ *diff = LNV_VEC_AT(&ui->style_diff_scratch, LnvUiStyleDiff_, i);
        const LnvFilterOp *kept;
        if (diff->kept_list == 0u) continue;
        kept = LNV_VEC_AT(&ui->style_diff_lists, LnvFilterOp, diff->kept_list - 1u);
        if (diff->old_disp.type == LNV_VALUE_SHADOWS) diff->old_disp.u.shadows.items = (const LnvUiShadow *)(const void *)kept;
        else diff->old_disp.u.filters.items = kept;
    }

    /* Capture semantic states before style swap so style-driven enabled/visibility/etc. changes emit accurate diffs. */
    {
        uint32_t old_sem = 0u;
        bool had_old_sem = lnv_uisem_capture_states_(ui, node_h, &old_sem);

        /* Semantics callback may have destroyed `n` or grown `ui->nodes`: re-lookup before mutating. */
        n = lnv_ui_get_node_(ui, node_h);
        if (n == NULL) return LNV_OK;

        /* Atomic pointer swap with refcount update — ZERO value copies (even for multi-stop gradient brushes)! */
        lnv_uistyle_set_node_style_(ui, n, new_set);
        n->styled_states = n->states;
        n->dirty &= (uint16_t)(0xFFFFu ^ LNV_UI_DIRTY_STYLE);
        n->flags &= (uint16_t)(0xFFFFu ^ LNV_UI_NODE_FLAG_TELL_STYLE);

        /* Trigger transitions where states changed and notify widgets of effective value changes. */
        for (i = 0u; i < ui->style_diff_scratch.count; ++i) {
            const LnvUiStyleDiff_ *diff = LNV_VEC_AT(&ui->style_diff_scratch, LnvUiStyleDiff_, i);
            const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_slot_(ui, diff->prop_slot);
            LnvValue new_base, new_disp;
            LnvValueSource new_base_src;
            bool changed;
            if (pe == NULL) continue;

            new_base_src = lnv_uiprop_eval_base_(ui, n, pe, &new_base);
            if (states_changed && !lnv_uival_pub_equals_(&diff->old_base, &new_base)) {
                if (diff->new_entry != NULL && diff->new_entry->transition_ns > 0 &&
                    new_base_src >= LNV_SOURCE_STYLE_TYPE && new_base_src <= LNV_SOURCE_STYLE_STATE) {
                    lnv_uianim_start_transition_(ui, n, pe, &diff->old_disp, &new_base, diff->new_entry->transition_ns,
                                                 diff->new_entry->transition_easing);
                } else {
                    lnv_uianim_cancel_transition_(ui, node_h, pe->id);
                }
            }

            (void)lnv_uiprop_eval_(ui, n, pe, &new_disp);
            changed = !lnv_uival_pub_equals_(&diff->old_disp, &new_disp);
            if (changed || tell_all) {
                if (changed && (n->flags & LNV_UI_NODE_FLAG_HAS_PROP_SUB) != 0u) {
                    lnv_uiev_record_prop_change_(ui, node_h, pe->id, &diff->old_disp);
                }
                /* property_changed may destroy `n` or grow `ui->nodes`: re-lookup by handle. */
                if (!lnv_uiprop_notify_styled_(ui, n, pe)) return LNV_OK;
                n = lnv_ui_get_node_(ui, node_h);
                if (n == NULL) return LNV_OK;
            }
        }

        n = lnv_ui_get_node_(ui, node_h);
        if (n == NULL) return LNV_OK;
        parent = parent_h.id != 0u ? lnv_ui_get_node_(ui, parent_h) : NULL;
        lnv_uiprop_refresh_node_caches_(ui, n, parent);
        if (had_old_sem) {
            lnv_uisem_notify_state_from_old_(ui, node_h, true, old_sem);
        }
    }
    return LNV_OK;
}

bool lnv_uistyle_command_disabled_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *p = lnv_uireg_prop_by_id_(ui, LNV_PROP_COMMAND);
    LnvValue v;
    if (p == NULL || !lnv_uiprop_is_applicable_(ui, n, p)) return false;
    (void)lnv_uiprop_eval_(ui, n, p, &v);
    return v.type == LNV_VALUE_COMMAND && v.u.command.id != 0u && lnv_uiev_is_command_disabled_(ui, v.u.command);
}

static LnvResult lnv_uistyle_reconcile_rec_(LnvUi *ui, LnvNode self_h, LnvNode parent_h,
                                            const LnvTheme *inherited_theme, bool parent_disabled,
                                            bool cascade_inherit)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, self_h);
    const LnvUiNode_ *parent;
    const LnvTheme *eff_theme;
    const LnvUiPropEntry_ *p_enabled;
    LnvUiHotInherited_ prev_inh;
    LnvNode place;
    uint8_t prev_dir;
    uint16_t prev_ext;
    bool track_inh_prop;
    LnvValue ev;
    bool self_disabled = false;
    bool cmd_disabled = false;
    bool eff_disabled;
    LnvStates desired_disabled_bit;
    bool need_style;
    bool child_cascade;
    bool subtree_dirty;
    bool disabled_mismatch;
    LnvNode child;
    LnvResult r = LNV_OK;

    if (n == NULL) return LNV_OK;
    eff_theme = n->theme != NULL ? n->theme : inherited_theme;
    place = n->parent;
    prev_inh = n->inherit_cache;
    prev_dir = n->layout_cache.direction;
    track_inh_prop = (n->flags & LNV_UI_NODE_FLAG_HAS_PROP_SUB) != 0u;
    child_cascade = cascade_inherit || ((n->dirty & LNV_UI_DIRTY_INHERIT) != 0u);
    subtree_dirty = (n->dirty & LNV_UI_DIRTY_SUBTREE_STYLE) != 0u;
    disabled_mismatch = parent_disabled && ((n->states & LNV_STATE_DISABLED) == 0u);

    need_style = eff_theme != NULL &&
                 ((n->dirty & LNV_UI_DIRTY_STYLE) != 0u || n->style_set == NULL ||
                  n->style_set->theme_id != eff_theme->theme_id ||
                  n->style_set->registry_version != ui->registry_version);

    /* Dirty-path pruning: skip completely clean subtrees (PR #84 review #3). */
    if (!need_style && !child_cascade && !subtree_dirty && !disabled_mismatch) {
        return LNV_OK;
    }

    /* Held, so that no other pair can get the number in the meantime. */
    prev_ext = n->layout_cache.text_ext;
    lnv_uitext_ext_retain_(ui, prev_ext);
    if (track_inh_prop) {
        lnv_uival_str_retain_(&ui->strings, prev_inh.font_family_str);
        lnv_uival_str_retain_(&ui->strings, prev_inh.lang_str);
    }

    p_enabled = lnv_uireg_prop_by_id_(ui, LNV_PROP_ENABLED);
    /* 1. Sync LNV_STATE_DISABLED from parent disabled state, node's `enabled` property, and bound command (RFC §7.4). */
    if (p_enabled != NULL) {
        (void)lnv_uiprop_eval_(ui, n, p_enabled, &ev);
        if (ev.type == LNV_VALUE_BOOL && !ev.u.b) self_disabled = true;
    }
    if (!self_disabled) self_disabled = cmd_disabled = lnv_uistyle_command_disabled_(ui, n);
    eff_disabled = parent_disabled || self_disabled;
    desired_disabled_bit = eff_disabled ? LNV_STATE_DISABLED : 0u;
    if ((n->states & LNV_STATE_DISABLED) != desired_disabled_bit) {
        uint32_t old_sem = 0u;
        bool had_old = lnv_uisem_capture_states_(ui, self_h, &old_sem);
        n = lnv_ui_get_node_(ui, self_h);
        if (n == NULL) goto release_inh;
        n->states = (n->states & ~LNV_STATE_DISABLED) | desired_disabled_bit;
        if (ui->machines != NULL) ui->machines->hooks->states(ui, n);
        n->dirty |= (uint16_t)(LNV_UI_DIRTY_STYLE | LNV_UI_DIRTY_INHERIT); /* for the children, should this fail */
        need_style = (eff_theme != NULL);
        child_cascade = true;
        if (had_old) {
            lnv_uisem_notify_state_from_old_(ui, self_h, true, old_sem);
            n = lnv_ui_get_node_(ui, self_h);
            if (n == NULL) goto release_inh;
        }
    }

    /* 2. Apply cached style set on `n` if dirty, never styled, theme changed, or registry updated. */
    if (need_style) {
        r = lnv_uistyle_apply_node_(ui, self_h, parent_h, eff_theme);
        n = lnv_ui_get_node_(ui, self_h);
        if (r != LNV_OK || n == NULL) goto release_inh;

        /* If a style rule changed `enabled` on `n`, sync LNV_STATE_DISABLED once more. */
        p_enabled = lnv_uireg_prop_by_id_(ui, LNV_PROP_ENABLED);
        if (p_enabled != NULL) {
            bool new_self_disabled = cmd_disabled;
            bool new_eff_disabled;
            (void)lnv_uiprop_eval_(ui, n, p_enabled, &ev);
            if (ev.type == LNV_VALUE_BOOL && !ev.u.b) new_self_disabled = true;
            new_eff_disabled = parent_disabled || new_self_disabled;
            if (new_eff_disabled != eff_disabled) {
                uint32_t old_sem = 0u;
                bool had_old = lnv_uisem_capture_states_(ui, self_h, &old_sem);
                n = lnv_ui_get_node_(ui, self_h);
                if (n == NULL) goto release_inh;
                eff_disabled = new_eff_disabled;
                n->states = (n->states & ~LNV_STATE_DISABLED) | (eff_disabled ? LNV_STATE_DISABLED : 0u);
                if (ui->machines != NULL) ui->machines->hooks->states(ui, n);
                n->dirty |= (uint16_t)(LNV_UI_DIRTY_STYLE | LNV_UI_DIRTY_INHERIT);
                child_cascade = true;
                if (had_old) {
                    lnv_uisem_notify_state_from_old_(ui, self_h, true, old_sem);
                    n = lnv_ui_get_node_(ui, self_h);
                    if (n == NULL) goto release_inh;
                }
                r = lnv_uistyle_apply_node_(ui, self_h, parent_h, eff_theme);
                n = lnv_ui_get_node_(ui, self_h);
                if (r != LNV_OK || n == NULL) goto release_inh;
            }
        }
    } else if (child_cascade) {
        parent = parent_h.id != 0u ? lnv_ui_get_node_(ui, parent_h) : NULL;
        lnv_uiprop_refresh_node_caches_(ui, n, parent);
    }
    /* If a callback has moved it, the marks from that stay: another round does it and its children, with the values of the
     * new place. */
    if (n->parent.id == place.id) n->dirty &= (uint16_t)(0xFFFFu ^ (LNV_UI_DIRTY_INHERIT | LNV_UI_DIRTY_SUBTREE_STYLE));

    {
        bool ext_changed = prev_ext != n->layout_cache.text_ext || prev_ext == LNV_UI_TEXT_EXT_LOST;
        bool font_changed = ext_changed || prev_inh.font_size != n->inherit_cache.font_size ||
                            prev_inh.font_family_str != n->inherit_cache.font_family_str ||
                            prev_inh.font_weight != n->inherit_cache.font_weight ||
                            prev_inh.font_style != n->inherit_cache.font_style ||
                            prev_inh.lang_str != n->inherit_cache.lang_str;
        bool dir_changed = prev_dir != n->layout_cache.direction;
        bool fg_changed = prev_inh.foreground.r != n->inherit_cache.foreground.r ||
                          prev_inh.foreground.g != n->inherit_cache.foreground.g ||
                          prev_inh.foreground.b != n->inherit_cache.foreground.b ||
                          prev_inh.foreground.a != n->inherit_cache.foreground.a;
        if (font_changed) {
            lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
            child_cascade = true;
        } else if (dir_changed) {
            lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
            child_cascade = true;
        } else if (fg_changed) {
            lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_RENDER);
            child_cascade = true;
        }
        /* Emit deferred LNV_UI_EVENT_PROPERTY_CHANGED when effective inherited values change (#86 review #3). */
        if ((n->flags & LNV_UI_NODE_FLAG_HAS_PROP_SUB) != 0u && (font_changed || dir_changed || fg_changed)) {
            LnvValue ov;
            if (fg_changed) {
                memset(&ov, 0, sizeof(ov));
                ov.type = LNV_VALUE_COLOR;
                ov.u.color = prev_inh.foreground;
                lnv_uiev_record_prop_change_(ui, n->self_handle, LNV_PROP_FOREGROUND, &ov);
            }
            if (fabsf(prev_inh.font_size - n->inherit_cache.font_size) > 1e-4f * prev_inh.font_size) {      /* more than lnv_ui_set_font_scale rounds */
                memset(&ov, 0, sizeof(ov));
                ov.type = LNV_VALUE_FLOAT;
                ov.u.f = prev_inh.font_size / ui->font_scale;
                lnv_uiev_record_prop_change_(ui, n->self_handle, LNV_PROP_FONT_SIZE, &ov);
            }
            if (prev_inh.font_weight != n->inherit_cache.font_weight) {
                memset(&ov, 0, sizeof(ov));
                ov.type = LNV_VALUE_INT32;
                ov.u.i = prev_inh.font_weight;
                lnv_uiev_record_prop_change_(ui, n->self_handle, LNV_PROP_FONT_WEIGHT, &ov);
            }
            if (prev_inh.font_style != n->inherit_cache.font_style) {
                memset(&ov, 0, sizeof(ov));
                ov.type = LNV_VALUE_ENUM;
                ov.u.bits = prev_inh.font_style;
                lnv_uiev_record_prop_change_(ui, n->self_handle, LNV_PROP_FONT_STYLE, &ov);
            }
            if (prev_inh.font_family_str != n->inherit_cache.font_family_str) {
                size_t slen = 0u;
                memset(&ov, 0, sizeof(ov));
                ov.type = LNV_VALUE_STRING;
                ov.u.str.ptr = lnv_uival_str_cstr_(&ui->strings, prev_inh.font_family_str, &slen);
                ov.u.str.len = slen;
                lnv_uiev_record_prop_change_(ui, n->self_handle, LNV_PROP_FONT_FAMILY, &ov);
            }
            if (prev_inh.lang_str != n->inherit_cache.lang_str) {
                size_t slen = 0u;
                memset(&ov, 0, sizeof(ov));
                ov.type = LNV_VALUE_STRING;
                ov.u.str.ptr = lnv_uival_str_cstr_(&ui->strings, prev_inh.lang_str, &slen);
                ov.u.str.len = slen;
                lnv_uiev_record_prop_change_(ui, n->self_handle, LNV_PROP_LANG, &ov);
            }
            if (ext_changed) lnv_uitext_ext_record_changes_(ui, n, prev_ext);
            if (dir_changed) {
                memset(&ov, 0, sizeof(ov));
                ov.type = LNV_VALUE_ENUM;
                ov.u.bits = prev_dir;
                lnv_uiev_record_prop_change_(ui, n->self_handle, LNV_PROP_DIRECTION, &ov);
            }
        }
        lnv_uitext_ext_release_(ui, prev_ext);
        if (track_inh_prop) {
            lnv_uival_str_release_(&ui->strings, prev_inh.font_family_str);
            lnv_uival_str_release_(&ui->strings, prev_inh.lang_str);
        }
    }

    /* 2b. Propagate inherited/disabled changes on this node to any open popup anchored here (RFC-0011 §10). */
    if (child_cascade && ui->popups.count > 0u) {
        lnv_uipop_mark_children_dirty_(ui, n->self_handle);
    }

    /* 3. Recurse into children top-down. A child's callbacks may destroy that child or grow ui->nodes:
       re-lookup by handle after each child, and stop if `self_h` itself was destroyed. */
    child = n->first_child;
    while (child.id != 0u) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, child);
        LnvNode next, after;
        if (cn == NULL || cn->parent.id != self_h.id) {
            /* Moved or destroyed by a callback: the children after it have not had their turn, another round is needed. */
            lnv_ui_mark_node_dirty_(ui, lnv_ui_get_node_(ui, self_h),
                                    LNV_UI_DIRTY_SUBTREE_STYLE | (child_cascade ? LNV_UI_DIRTY_INHERIT : 0u));
            break;
        }
        next = after = cn->next_sibling;
        r = lnv_uistyle_reconcile_rec_(ui, child, self_h, eff_theme, eff_disabled, child_cascade);
        if (r != LNV_OK) {
            /* Restore subtree/inherit dirty flags on ancestors so the next update retries the failed child (N1). */
            LnvUiNode_ *self_n = lnv_ui_get_node_(ui, self_h);
            if (self_n != NULL) {
                self_n->dirty |= (uint16_t)(LNV_UI_DIRTY_SUBTREE_STYLE | (child_cascade ? LNV_UI_DIRTY_INHERIT : 0u));
            }
            return r;
        }
        if (lnv_ui_get_node_(ui, self_h) == NULL) return LNV_OK;
        cn = lnv_ui_get_node_(ui, child);
        if (cn != NULL) next = cn->parent.id == self_h.id ? cn->next_sibling : child;
        if (cn != NULL && cn->parent.id == self_h.id && next.id != after.id) {
            /* It may have been put behind the children after it. */
            lnv_ui_mark_node_dirty_(ui, lnv_ui_get_node_(ui, self_h),
                                    LNV_UI_DIRTY_SUBTREE_STYLE | (child_cascade ? LNV_UI_DIRTY_INHERIT : 0u));
        }
        child = next;
    }
    return LNV_OK;

release_inh:
    lnv_uitext_ext_release_(ui, prev_ext);
    if (track_inh_prop) {
        lnv_uival_str_release_(&ui->strings, prev_inh.font_family_str);
        lnv_uival_str_release_(&ui->strings, prev_inh.lang_str);
    }
    return r;
}

static const LnvTheme *lnv_uistyle_effective_theme_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiNode_ *cur = n;
    uint32_t guard = 0u;
    while (cur != NULL && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
        if (cur->theme != NULL) return cur->theme;
        if (cur->parent.id != 0u) {
            cur = lnv_ui_get_node_(ui, cur->parent);
        } else if ((cur->flags & LNV_UI_NODE_FLAG_POPUP_ROOT) != 0u) {
            LnvNode ip = lnv_uipop_inherit_parent_(ui, cur->self_handle);
            cur = ip.id != 0u ? lnv_ui_get_node_(ui, ip) : NULL;
        } else {
            break;
        }
    }
    return ui->theme;
}

const LnvTheme *lnv_uistyle_effective_theme_ext_(const LnvUi *ui, const LnvUiNode_ *n)
{
    return lnv_uistyle_effective_theme_(ui, n);
}

LnvResult lnv_uistyle_reconcile_node_ext_(LnvUi *ui, LnvNode node)
{
    const uint32_t layout_depth = ui->in_layout_depth;
    LnvResult r = LNV_OK;
    uint32_t round;
    /* Keep callback_depth raised across style recursion so borrowed `eff_theme` pointers cannot be released
     * early when a callback swaps the theme and a subsequent semantic query flushes deferred destroys (KI-1257). */
    ui->callback_depth++;
    ui->in_layout_depth = 0u;
    for (round = 0u; r == LNV_OK && round < LNV_UI_STYLE_ROUNDS_; ++round) {
        const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
        const LnvUiNode_ *parent;
        LnvNode parent_h;
        if (n == NULL || (n->dirty & (LNV_UI_DIRTY_STYLE | LNV_UI_DIRTY_INHERIT | LNV_UI_DIRTY_SUBTREE_STYLE)) == 0u) break;
        parent_h = n->parent;
        parent = parent_h.id != 0u ? lnv_ui_get_node_(ui, parent_h) : NULL;
        ui->style_refused = LNV_OK;
        r = lnv_uistyle_reconcile_rec_(ui, node, parent_h, lnv_uistyle_effective_theme_(ui, parent),
                                       parent != NULL && (parent->states & LNV_STATE_DISABLED) != 0u, false);
        if (r == LNV_OK) r = ui->style_refused;
    }
    ui->in_layout_depth = layout_depth;
    ui->callback_depth--;
    lnv_ui_flush_deferred_destroys_(ui);
    if (r != LNV_OK) { /* the update says so, and the next one goes on here */
        LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
        if (n != NULL) lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_SUBTREE_STYLE);
        ui->layout_error = r;
    }
    return r;
}

LnvResult lnv_uistyle_reconcile_root_(LnvUi *ui, LnvNode node, LnvNode from)
{
    const LnvUiNode_ *fn = from.id != 0u ? lnv_ui_get_node_(ui, from) : NULL;
    bool disabled = fn != NULL && (fn->states & LNV_STATE_DISABLED) != 0u;
    LnvResult r;
    ui->callback_depth++;
    r = lnv_uistyle_reconcile_rec_(ui, node, from, lnv_uistyle_effective_theme_(ui, fn), disabled, false);
    ui->callback_depth--;
    lnv_ui_flush_deferred_destroys_(ui);
    return r;
}

LnvResult lnv_uistyle_reconcile_(LnvUi *ui)
{
    LnvNode no_parent = {0u};
    LnvResult r = LNV_OK;
    size_t i;
    /* Defer node/theme reclamation until the whole reconcile walk drops its borrowed `eff_theme` pointers (KI-1257). */
    ui->callback_depth++;
    if (lnv_ui_get_node_(ui, ui->root) != NULL) {
        r = lnv_uistyle_reconcile_rec_(ui, ui->root, no_parent, ui->theme, false, false);
    }
    for (i = 0u; r == LNV_OK && i < ui->popups.count; ++i) {
        LnvNode ph = LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, i)->content;
        if (lnv_ui_get_node_(ui, ph) != NULL) {
            r = lnv_uistyle_reconcile_root_(ui, ph, lnv_uipop_inherit_parent_(ui, ph));
        }
    }
    /* Reconcile detached secondary viewport roots (attached ones are already visited from ui->root). */
    for (i = 0u; r == LNV_OK && i < LNV_UI_MAX_VIEWPORTS; ++i) {
        if (!ui->viewports[i].active) continue;
        {
            LnvNode vr = ui->viewports[i].root;
            const LnvUiNode_ *vn = lnv_ui_get_node_(ui, vr);
            if (vn != NULL && vn->parent.id == 0u) r = lnv_uistyle_reconcile_root_(ui, vr, ui->root);
        }
    }
    ui->callback_depth--;
    lnv_ui_flush_deferred_destroys_(ui);
    return r;
}

static bool lnv_uistyle_id_in_list_(const uint64_t *ids, size_t count, uint64_t id)
{
    size_t i;
    for (i = 0u; i < count; ++i) {
        if (ids[i] == id) return true;
    }
    return false;
}

void lnv_uistyle_gc_(LnvUi *ui)
{
    uint64_t stack_themes[64];
    uint64_t *active_themes = stack_themes;
    size_t active_count = 0u, active_cap = 64u;
    bool heap_themes = false;
    size_t i, write_idx;
    bool sets_changed = false;

    ui->style_gc_needed = false;

    /* 1. Collect active theme IDs (ui->theme + any live node->theme). */
    if (ui->theme != NULL) {
        active_themes[active_count++] = ui->theme->theme_id;
    }
    if (ui->subtree_theme_node_count > 0u) {
        uint32_t cursor = 0u;
        uint64_t raw = 0u;
        void *payload = NULL;
        while (lnv_handle_table_next(&ui->nodes, &cursor, &raw, &payload)) {
            const LnvUiNode_ *n = (const LnvUiNode_ *)payload;
            if (n->theme != NULL && !lnv_uistyle_id_in_list_(active_themes, active_count, n->theme->theme_id)) {
                if (active_count >= active_cap) {
                    size_t new_cap = active_cap * 2u;
                    size_t new_bytes;
                    uint64_t *nb;
                    if (lnv_mul_overflow_size(new_cap, sizeof(uint64_t), &new_bytes)) {
                        /* Conservatively abort GC on OOM rather than freeing an active theme. */
                        goto cleanup;
                    }
                    nb = (uint64_t *)lnv_alloc(ui->alloc, new_bytes, LNV_ALIGNOF(uint64_t));
                    if (nb == NULL) goto cleanup;
                    memcpy(nb, active_themes, active_count * sizeof(uint64_t));
                    if (heap_themes) {
                        lnv_free(ui->alloc, active_themes, active_cap * sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
                    }
                    active_themes = nb;
                    active_cap = new_cap;
                    heap_themes = true;
                }
                active_themes[active_count++] = n->theme->theme_id;
            }
        }
    }

    /* 2. Reclaim style sets with ref_count == 0 whose theme is no longer active OR registry_version is outdated.
          Keep ref_count == 0 sets belonging to active themes at current registry_version so hover stays zero-alloc,
          and NEVER free any style set with ref_count > 0. */
    write_idx = 0u;
    for (i = 0u; i < ui->style_sets.count; ++i) {
        LnvUiStyleSet_ *ss = *LNV_VEC_AT(&ui->style_sets, LnvUiStyleSet_ *, i);
        bool active_theme = lnv_uistyle_id_in_list_(active_themes, active_count, ss->theme_id);
        bool keep = (ss->ref_count > 0u) || (ss->registry_version == ui->registry_version && active_theme);
        if (keep) {
            *LNV_VEC_AT(&ui->style_sets, LnvUiStyleSet_ *, write_idx) = ss;
            write_idx++;
        } else {
            lnv_uistyle_free_set_(ui, ss);
            sets_changed = true;
        }
    }
    ui->style_sets.count = write_idx;

    if (sets_changed && ui->style_set_buckets != NULL && ui->style_set_bucket_cap > 0u) {
        memset(ui->style_set_buckets, 0, (size_t)ui->style_set_bucket_cap * sizeof(uint32_t));
        for (i = 0u; i < ui->style_sets.count; ++i) {
            const LnvUiStyleSet_ *ss = *LNV_VEC_AT(&ui->style_sets, LnvUiStyleSet_ *, i);
            uint32_t mask = ui->style_set_bucket_cap - 1u;
            uint32_t slot = (uint32_t)ss->key_hash & mask;
            while (ui->style_set_buckets[slot] != 0u) slot = (slot + 1u) & mask;
            ui->style_set_buckets[slot] = (uint32_t)(i + 1u);
        }
    }

    /* 3. Reclaim compiled themes that are neither active at current registry_version nor referenced by any surviving style set. */
    write_idx = 0u;
    for (i = 0u; i < ui->compiled_themes.count; ++i) {
        LnvUiCompiledTheme_ *ct = *LNV_VEC_AT(&ui->compiled_themes, LnvUiCompiledTheme_ *, i);
        bool keep = (ct->registry_version == ui->registry_version) &&
                    lnv_uistyle_id_in_list_(active_themes, active_count, ct->theme_id);
        if (!keep) {
            size_t j;
            for (j = 0u; j < ui->style_sets.count; ++j) {
                const LnvUiStyleSet_ *ss = *LNV_VEC_AT(&ui->style_sets, LnvUiStyleSet_ *, j);
                if (ss->theme_id == ct->theme_id && ss->registry_version == ct->registry_version) {
                    keep = true;
                    break;
                }
            }
        }
        if (keep) {
            *LNV_VEC_AT(&ui->compiled_themes, LnvUiCompiledTheme_ *, write_idx) = ct;
            write_idx++;
        } else {
            lnv_uistyle_free_compiled_(ui, ct);
        }
    }
    ui->compiled_themes.count = write_idx;

cleanup:
    if (heap_themes) {
        lnv_free(ui->alloc, active_themes, active_cap * sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    }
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
    r = lnv_ui_check_mutable_(ui, "lnv_node_set_state");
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
        LnvStates prev = n->states;
        bool sem_relevant = ((prev ^ next) & (LNV_STATE_CHECKED | LNV_STATE_SELECTED | LNV_STATE_INVALID)) != 0u;
        uint32_t old_sem = 0u;
        bool had_old = sem_relevant && lnv_uisem_capture_states_(ui, node, &old_sem);
        if (sem_relevant) {
            /* Semantics callback may destroy `node` or grow `ui->nodes`: re-lookup by handle. */
            n = lnv_ui_get_node_(ui, node);
            if (n == NULL) {
                lnv_ui_flush_deferred_destroys_(ui);
                return LNV_OK;
            }
            next = on ? (n->states | states) : (n->states & ~states);
        }
        n->states = next;
        if (ui->machines != NULL) ui->machines->hooks->states(ui, n);
        lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_STYLE | LNV_UI_DIRTY_SEMANTICS);
        if (had_old) {
            lnv_uisem_notify_state_from_old_(ui, node, true, old_sem);
        }
        lnv_ui_flush_deferred_destroys_(ui);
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
    r = lnv_ui_check_mutable_(ui, "lnv_node_add_class");
    if (r != LNV_OK) return r;
    if (!lnv_uistyle_valid_class_name_(style_class, &len)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_node_add_class: invalid style class name");
    }
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;

    r = lnv_uival_intern_(&ui->strings, style_class, len, &sid);
    if (r != LNV_OK) return r;
    for (i = 0u; i < (uint32_t)n->style_class_count; ++i) {
        if (n->style_classes[i] == sid) {
            lnv_uival_str_release_(&ui->strings, sid);
            return LNV_OK;
        }
    }
    if (n->style_class_count >= n->style_class_cap) {
        uint32_t new_cap = n->style_class_cap == 0u ? 2u : (uint32_t)n->style_class_cap * 2u;
        size_t old_b = (size_t)n->style_class_cap * sizeof(uint32_t);
        size_t new_b;
        uint32_t *nc;
        if (new_cap > 0xFFFFu || lnv_mul_overflow_size((size_t)new_cap, sizeof(uint32_t), &new_b)) {
            lnv_uival_str_release_(&ui->strings, sid);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        nc = (uint32_t *)lnv_realloc(ui->alloc, n->style_classes, old_b, new_b, LNV_ALIGNOF(uint32_t));
        if (nc == NULL) {
            lnv_uival_str_release_(&ui->strings, sid);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        n->style_classes = nc;
        n->style_class_cap = (uint16_t)new_cap;
    }
    /* Keep style_classes sorted ascending so class sets share canonical LnvUiStyleSet_ keys. */
    {
        uint32_t ins = (uint32_t)n->style_class_count;
        while (ins > 0u && n->style_classes[ins - 1u] > sid) {
            n->style_classes[ins] = n->style_classes[ins - 1u];
            ins--;
        }
        n->style_classes[ins] = sid;
        n->style_class_count++;
    }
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
    r = lnv_ui_check_mutable_(ui, "lnv_node_remove_class");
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

/* A callback of the application can take a theme away while a widget still has a name out of it: then the theme goes when the
 * nodes go that were destroyed in there. If that cannot be noted down, the old one stays set. Takes `next` over. */
static LnvResult lnv_uistyle_swap_theme_(LnvUi *ui, LnvTheme **theme, LnvTheme *next)
{
    if (*theme != NULL && ui->callback_depth > 0u) {
        const LnvResult r = lnv_vec_push(&ui->old_themes, theme);
        if (r != LNV_OK) {
            if (next != NULL) lnv_theme_release(next);
            return r;
        }
    } else if (*theme != NULL) {
        lnv_theme_release(*theme);
    }
    *theme = next;
    return LNV_OK;
}

LnvResult lnv_ui_set_theme(LnvUi *ui, LnvTheme *theme)
{
    LnvTheme *next = NULL;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_ui_set_theme");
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
    r = lnv_uistyle_swap_theme_(ui, &ui->theme, next);
    if (r != LNV_OK) return r;
    ui->style_gc_needed = true;
    lnv_uistyle_mark_subtree_dirty_(ui, ui->root);
    return LNV_OK;
}

LnvResult lnv_node_set_theme(LnvUi *ui, LnvNode node, LnvTheme *theme)
{
    LnvUiNode_ *n;
    bool had_theme;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_node_set_theme");
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    if (theme != NULL) {
        if (theme->ctx != ui->ctx) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_node_set_theme: theme belongs to different LnvContext");
        }
        lnv_theme_retain(theme);
    }
    had_theme = (n->theme != NULL);
    r = lnv_uistyle_swap_theme_(ui, &n->theme, theme);
    if (r != LNV_OK) return r;
    if (!had_theme && theme != NULL) ui->subtree_theme_node_count++;
    else if (had_theme && theme == NULL && ui->subtree_theme_node_count > 0u) ui->subtree_theme_node_count--;
    ui->style_gc_needed = true;
    lnv_uistyle_mark_subtree_dirty_(ui, node);
    return LNV_OK;
}

LnvTheme *lnv_ui_effective_theme_(const LnvUi *ui, LnvNode node)
{
    LnvNode cur;
    uint32_t guard = 0u;
    if (ui == NULL || lnv_context_check_thread(ui->ctx) != LNV_OK) return NULL;
    cur = node.id != 0u ? node : ui->root;
    while (cur.id != 0u && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
        const LnvUiNode_ *n = lnv_ui_get_node_(ui, cur);
        if (n == NULL) break;
        if (n->theme != NULL) return n->theme;
        cur = n->parent;
    }
    return ui->theme;
}
