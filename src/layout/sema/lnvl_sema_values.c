/*
 * Lunivect Layout Sema - 20-type literal parser, intrinsics, selector & StyleSheet/Theme analysis
 * (T3-LAY-02, RFC-0015 §2.4-§2.6).
 * SPDX-License-Identifier: MIT
 */
#include "lnvl_sema_internal.h"

#include "lunivect/core/date.h"

#include <float.h>

/* ==== Value Type Name Helpers ================================================================ */

const char *lnvl_vtype_name(uint32_t vtype)
{
    static const char *const K_NAMES[23] = {
        "None", "Bool", "Int32", "Float", "Length", "Color", "String", "Enum", "Flags",
        "Thickness", "CornerRadii", "Size", "Point", "Transform2D", "ImageRef", "Brush",
        "Duration", "Easing", "NodeRef", "CommandRef", "Tracks", "Shadows", "Filters"
    };
    return vtype <= 22u ? K_NAMES[vtype] : "Unknown";
}

static bool ascii_ieq_(const char *a, size_t alen, const char *b)
{
    size_t i;
    if (strlen(b) != alen) return false;
    for (i = 0u; i < alen; i++) {
        unsigned char ca = (unsigned char)a[i];
        unsigned char cb = (unsigned char)b[i];
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb - 'A' + 'a');
        if (ca != cb) return false;
    }
    return true;
}

uint32_t lnvl_vtype_from_name(const char *name, size_t len)
{
    if (name == NULL || len == 0u) return LNVL_VTYPE_NONE;
    if (ascii_ieq_(name, len, "Bool") || ascii_ieq_(name, len, "BOOLEAN")) return LNVL_VTYPE_BOOL;
    if (ascii_ieq_(name, len, "Int32") || ascii_ieq_(name, len, "INT")) return LNVL_VTYPE_INT32;
    if (ascii_ieq_(name, len, "Float") || ascii_ieq_(name, len, "DOUBLE") || ascii_ieq_(name, len, "NUMBER")) return LNVL_VTYPE_FLOAT;
    if (ascii_ieq_(name, len, "Length")) return LNVL_VTYPE_LENGTH;
    if (ascii_ieq_(name, len, "Color")) return LNVL_VTYPE_COLOR;
    if (ascii_ieq_(name, len, "String")) return LNVL_VTYPE_STRING;
    if (ascii_ieq_(name, len, "Enum")) return LNVL_VTYPE_ENUM;
    if (ascii_ieq_(name, len, "Flags")) return LNVL_VTYPE_FLAGS;
    if (ascii_ieq_(name, len, "Thickness")) return LNVL_VTYPE_THICKNESS;
    if (ascii_ieq_(name, len, "CornerRadii")) return LNVL_VTYPE_CORNER_RADII;
    if (ascii_ieq_(name, len, "Size")) return LNVL_VTYPE_SIZE;
    if (ascii_ieq_(name, len, "Point")) return LNVL_VTYPE_POINT;
    if (ascii_ieq_(name, len, "Transform2D") || ascii_ieq_(name, len, "Transform")) return LNVL_VTYPE_TRANSFORM;
    if (ascii_ieq_(name, len, "ImageRef") || ascii_ieq_(name, len, "Image")) return LNVL_VTYPE_IMAGE;
    if (ascii_ieq_(name, len, "Brush")) return LNVL_VTYPE_BRUSH;
    if (ascii_ieq_(name, len, "Duration")) return LNVL_VTYPE_DURATION;
    if (ascii_ieq_(name, len, "Easing")) return LNVL_VTYPE_EASING;
    if (ascii_ieq_(name, len, "NodeRef") || ascii_ieq_(name, len, "Node")) return LNVL_VTYPE_NODE;
    if (ascii_ieq_(name, len, "CommandRef") || ascii_ieq_(name, len, "Command")) return LNVL_VTYPE_COMMAND;
    if (ascii_ieq_(name, len, "Tracks")) return LNVL_VTYPE_TRACKS;
    if (ascii_ieq_(name, len, "Shadows")) return LNVL_VTYPE_SHADOWS;
    if (ascii_ieq_(name, len, "Filters")) return LNVL_VTYPE_FILTERS;
    return LNVL_VTYPE_NONE;
}

/* ==== Edit Distance & Fuzzy Suggestions ====================================================== */

uint32_t sema_edit_distance_(const char *a, size_t alen, const char *b, size_t blen)
{
    uint32_t prev[65], curr[65];
    size_t i, j;
    if (alen > 64u || blen > 64u) return 99u;
    for (j = 0u; j <= blen; j++) prev[j] = (uint32_t)j;
    for (i = 1u; i <= alen; i++) {
        curr[0] = (uint32_t)i;
        for (j = 1u; j <= blen; j++) {
            unsigned char ca = (unsigned char)a[i - 1u];
            unsigned char cb = (unsigned char)b[j - 1u];
            uint32_t cost = (ca == cb) ? 0u : 1u;
            uint32_t d1 = prev[j] + 1u;
            uint32_t d2 = curr[j - 1u] + 1u;
            uint32_t d3 = prev[j - 1u] + cost;
            uint32_t m = d1 < d2 ? d1 : d2;
            curr[j] = m < d3 ? m : d3;
        }
        memcpy(prev, curr, (blen + 1u) * sizeof(uint32_t));
    }
    return prev[blen];
}

const char *sema_suggest_widget_(const SemaCtx_ *S, const char *name, size_t len)
{
    uint32_t i, best_d = 3u;
    const char *best = NULL;
    for (i = 0u; i < S->schema->widget_count; i++) {
        const LnvlSchemaWidget *w = &S->schema->widgets[i];
        uint32_t d;
        if (w->is_abstract) continue;
        d = sema_edit_distance_(name, len, w->name, strlen(w->name));
        if (d < best_d) { best_d = d; best = w->name; }
    }
    for (i = 0u; i < S->doc->comp_count; i++) {
        const char *cn = S->doc->strings[S->doc->comps[i].name_str];
        uint32_t d = sema_edit_distance_(name, len, cn, strlen(cn));
        if (d < best_d) { best_d = d; best = cn; }
    }
    return best;
}

const char *sema_suggest_prop_(const LnvlSchemaTable *sc, int32_t widx, const char *name, size_t len)
{
    uint32_t best_d = 3u;
    const char *best = NULL;
    int32_t cur = widx;
    while (cur >= 0 && (uint32_t)cur < sc->widget_count) {
        const LnvlSchemaWidget *w = &sc->widgets[cur];
        uint32_t i;
        for (i = 0u; i < w->own_prop_count; i++) {
            const LnvlSchemaProp *p = &sc->props[w->own_prop_start + i];
            uint32_t d;
            if ((p->flags & (LNVL_PROP_FLAG_ATTACHED | LNVL_PROP_FLAG_C_ONLY)) != 0u) continue;
            d = sema_edit_distance_(name, len, p->name, strlen(p->name));
            if (d < best_d) { best_d = d; best = p->name; }
        }
        cur = w->base_idx;
    }
    {
        /* Those that every widget can have; attached ones when the key contains '.' */
        const bool dotted = memchr(name, '.', len) != NULL;
        uint32_t i;
        for (i = 0u; i < sc->prop_count; i++) {
            const LnvlSchemaProp *p = &sc->props[i];
            uint32_t d;
            if ((p->flags & LNVL_PROP_FLAG_C_ONLY) != 0u) continue;
            if ((p->flags & LNVL_PROP_FLAG_ATTACHED) != 0u ? !dotted : !lnvl_schema_prop_is_for_all(sc, p)) continue;
            d = sema_edit_distance_(name, len, p->name, strlen(p->name));
            if (d < best_d) { best_d = d; best = p->name; }
        }
    }
    return best;
}

const char *sema_suggest_enum_(const LnvlSchemaProp *p, const char *name, size_t len)
{
    uint32_t i, best_d = 3u;
    const char *best = NULL;
    if (p == NULL || p->enum_names == NULL) return NULL;
    for (i = 0u; i < p->enum_count; i++) {
        uint32_t d = sema_edit_distance_(name, len, p->enum_names[i], strlen(p->enum_names[i]));
        if (d < best_d) { best_d = d; best = p->enum_names[i]; }
    }
    return best;
}

void sema_unknown_widget_(SemaCtx_ *S, LnvlRange span, const char *msg, const char *suggestion, bool allow_uses_hint)
{
    char hint[256]; /* LnvlSemaDiag.hint (224 B) has room for either hint with a suggestion up to 64 B */
    const bool has_app = lnvl_schema_first_app_widget(S->schema) < S->schema->widget_count;
    if (allow_uses_hint && S->uses_unloaded_no_resolver) {
        snprintf(hint, sizeof(hint),
                 "%s%.64s%suses files were not loaded without a resource root; pass LnvLayoutLoadDesc.fs, or --res-root to layoutc",
                 suggestion != NULL ? "did you mean '" : "",
                 suggestion != NULL ? suggestion : "",
                 suggestion != NULL ? "'? " : "");
    } else {
        snprintf(hint, sizeof(hint), "%s%.64s%sif it is a widget of the application, %s",
                 suggestion != NULL ? "did you mean '" : "",
                 suggestion != NULL ? suggestion : "",
                 suggestion != NULL ? "'? " : "",
                 has_app ? "register it before lnv_layout_schema_create, or export the file for --widgets again"
                         : "pass LnvLayoutLoadDesc.schema, or --widgets to layoutc");
    }
    sema_diag_(S, "LNVL3001", LNVL_SEMA_DIAG_ERROR, span, msg, hint);
}

bool sema_refuse_c_only_(SemaCtx_ *S, const LnvlSchemaProp *p, LnvlRange span)
{
    char msg[224];
    if ((p->flags & LNVL_PROP_FLAG_C_ONLY) == 0u) return false;
    snprintf(msg, sizeof(msg), "property '%.80s' of '%.80s' can only be set in C", p->name,
             S->schema->widgets[p->owner_widget_idx].name);
    sema_diag_(S, "LNVL3002", LNVL_SEMA_DIAG_ERROR, span, msg, NULL);
    return true;
}

/* ==== Primitive Literal Parsers ============================================================== */

static bool sema_borrow_str_view_(SemaCtx_ *S, LnvlValueView v,
                                  const char **out_s, size_t *out_len, char **out_owned)
{
    LnvlStr raw;
    *out_s = NULL;
    *out_len = 0u;
    *out_owned = NULL;
    if (lnvl_value_kind(v) != LNVL_VAL_STRING) return false;
    raw = lnvl_value_text(v);
    if (raw.len >= 2u && (raw.data[0] == '"' || raw.data[0] == '\'')
        && raw.data[raw.len - 1u] == raw.data[0]) {
        size_t blen = (size_t)(raw.len - 2u);
        if (blen == 0u || memchr(raw.data + 1u, '\\', blen) == NULL) {
            *out_s = raw.data + 1u;
            *out_len = blen;
            return true;
        }
    }
    if (!sema_decode_str_view_(S, v, out_owned, out_len)) return false;
    *out_s = *out_owned;
    return true;
}

bool sema_decode_str_view_(SemaCtx_ *S, LnvlValueView v, char **out_s, size_t *out_len)
{
    LnvlStr raw;
    LnvResult r;
    *out_s = NULL;
    *out_len = 0u;
    if (lnvl_value_kind(v) != LNVL_VAL_STRING) return false;
    raw = lnvl_value_text(v);
    r = lnvl_unescape_string(S->alloc, raw, out_s, out_len);
    if (r == LNV_ERR_OUT_OF_MEMORY) S->oom = true;
    return r == LNV_OK;
}

static bool sema_read_number_f64_(LnvlValueView v, double *out_val)
{
    LnvlStr t;
    if (lnvl_value_kind(v) != LNVL_VAL_NUMBER) return false;
    t = lnvl_value_text(v);
    return lnvl_parse_number_f64(t, lnvl_value_is_negative_number(v), out_val) && isfinite(*out_val);
}

/* Convert a finite double to float only when it fits in [-FLT_MAX, FLT_MAX] (avoiding C17 UB). */
static bool sema_f64_to_f32_(double d, float *out_val)
{
    if (!isfinite(d) || fabs(d) > (double)FLT_MAX) return false;
    *out_val = (float)d;
    return true;
}

static bool sema_read_number_f32_(LnvlValueView v, float *out_val)
{
    double d = 0.0;
    return sema_read_number_f64_(v, &d) && sema_f64_to_f32_(d, out_val);
}

static bool sema_read_number_i64_(LnvlValueView v, int64_t *out_val)
{
    LnvlStr t;
    if (lnvl_value_kind(v) != LNVL_VAL_NUMBER) return false;
    t = lnvl_value_text(v);
    return lnvl_parse_number_i64(t, lnvl_value_is_negative_number(v), out_val);
}

static int hex_nib_(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool sema_parse_color_str_(const char *s, size_t len, uint8_t out_rgba[4])
{
    if (s == NULL || len < 4u || s[0] != '#') return false;
    if (len == 4u || len == 5u) {
        int r = hex_nib_(s[1]), g = hex_nib_(s[2]), b = hex_nib_(s[3]);
        int a = (len == 5u) ? hex_nib_(s[4]) : 15;
        if (r < 0 || g < 0 || b < 0 || a < 0) return false;
        out_rgba[0] = (uint8_t)(r * 17);
        out_rgba[1] = (uint8_t)(g * 17);
        out_rgba[2] = (uint8_t)(b * 17);
        out_rgba[3] = (uint8_t)(a * 17);
        return true;
    }
    if (len == 7u || len == 9u) {
        int r1 = hex_nib_(s[1]), r2 = hex_nib_(s[2]);
        int g1 = hex_nib_(s[3]), g2 = hex_nib_(s[4]);
        int b1 = hex_nib_(s[5]), b2 = hex_nib_(s[6]);
        int a1 = (len == 9u) ? hex_nib_(s[7]) : 15;
        int a2 = (len == 9u) ? hex_nib_(s[8]) : 15;
        if (r1 < 0 || r2 < 0 || g1 < 0 || g2 < 0 || b1 < 0 || b2 < 0 || a1 < 0 || a2 < 0) return false;
        out_rgba[0] = (uint8_t)((r1 << 4) | r2);
        out_rgba[1] = (uint8_t)((g1 << 4) | g2);
        out_rgba[2] = (uint8_t)((b1 << 4) | b2);
        out_rgba[3] = (uint8_t)((a1 << 4) | a2);
        return true;
    }
    return false;
}

/* A color as written: the sRGB color, or the nearest one if `wide`; `lin` is set by sema_parse_css_color_ only. */
typedef struct SemaColor_ {
    uint8_t rgba[4];
    float   lin[4];     /* linear sRGB, straight alpha */
    bool    wide;
} SemaColor_;

static bool parse_f64_slice_(const char *s, size_t len, double *out)
{
    double d = 0.0;
    size_t consumed = 0u;
    if (s == NULL || len == 0u || len >= 64u) return false;
    if (lnv_parse_f64(s, len, &d, &consumed) != LNV_OK || consumed != len || !isfinite(d)) {
        return false;
    }
    *out = d;
    return true;
}

static bool css_space_(char c) { return c == ' ' || c == '\t'; }

/* One number of a CSS color at `*pos`, after spaces; it ends at a space, '/' or ')'. */
static bool css_number_(const char *s, size_t len, size_t *pos, float *out)
{
    size_t start, end;
    double d = 0.0;
    while (*pos < len && css_space_(s[*pos])) ++*pos;
    start = end = *pos;
    while (end < len && !css_space_(s[end]) && s[end] != '/' && s[end] != ')') ++end;
    *pos = end;
    return parse_f64_slice_(s + start, end - start, &d) && sema_f64_to_f32_(d, out);
}

/* "color(display-p3 r g b)" and "oklch(l c h)", both with " / alpha" or without: CSS Color 4 with numbers only, no percentages and
 * no `none` (RFC-0055 §4.6). Only here, in what compiles a layout: a string that comes from a binding is "#..." (layout_vm.c), so
 * that a program with compiled layouts does without the conversions. */
static bool sema_parse_css_color_(const char *s, size_t len, SemaColor_ *out)
{
    static const char p3[] = "color(display-p3 ", lch[] = "oklch(";
    bool is_p3 = len > sizeof(p3) - 1u && memcmp(s, p3, sizeof(p3) - 1u) == 0;
    size_t pos = is_p3 ? sizeof(p3) - 1u : sizeof(lch) - 1u;
    float n[3], alpha = 1.0f;
    LnvColor c;
    LnvColor8 near8;
    uint32_t i;
    if (!is_p3 && (len <= sizeof(lch) - 1u || memcmp(s, lch, sizeof(lch) - 1u) != 0)) return false;
    for (i = 0u; i < 3u; ++i) {
        if (!css_number_(s, len, &pos, &n[i]) || fabsf(n[i]) > 1000.0f) return false;   /* more is no color, and could overflow */
    }
    while (pos < len && css_space_(s[pos])) ++pos;
    if (pos < len && s[pos] == '/') {
        ++pos;
        if (!css_number_(s, len, &pos, &alpha) || alpha < 0.0f || alpha > 1.0f) return false;
        while (pos < len && css_space_(s[pos])) ++pos;
    }
    if (pos + 1u != len || s[pos] != ')') return false;
    if (is_p3) {
        c = lnv_color_p3(n[0], n[1], n[2], alpha);
    } else {
        LnvOklch o;
        if (n[0] < 0.0f || n[1] < 0.0f) return false;
        o.L = n[0];
        o.C = n[1];
        o.h_deg = n[2];
        o.alpha = alpha;
        c = lnv_oklch_to_linear(o);
    }
    near8 = lnv_color_fit_srgb8(c);
    out->rgba[0] = near8.r;
    out->rgba[1] = near8.g;
    out->rgba[2] = near8.b;
    out->rgba[3] = near8.a;
    out->lin[0] = c.r;
    out->lin[1] = c.g;
    out->lin[2] = c.b;
    out->lin[3] = c.a;
    /* Up to half a step of 8 bits outside of sRGB, the nearest sRGB color is that color. */
    out->wide = c.r < -0.00015f || c.g < -0.00015f || c.b < -0.00015f || c.r > 1.0044f || c.g > 1.0044f || c.b > 1.0044f;
    return true;
}

bool lnvl_sema_color(const char *s, size_t len, uint8_t out_rgba[4])
{
    SemaColor_ c;
    if (sema_parse_color_str_(s, len, out_rgba)) return true;
    if (s == NULL || !sema_parse_css_color_(s, len, &c)) return false;
    memcpy(out_rgba, c.rgba, sizeof(c.rgba));
    return true;
}

static bool sema_parse_color_val_(SemaCtx_ *S, LnvlValueView v, SemaColor_ *out)
{
    LnvlValueKind k = lnvl_value_kind(v);
    uint8_t *out_rgba = out->rgba;
    out->wide = false;
    if (k == LNVL_VAL_STRING) {
        char *s = NULL;
        size_t slen = 0u;
        bool ok;
        if (!sema_decode_str_view_(S, v, &s, &slen)) return false;
        ok = sema_parse_color_str_(s, slen, out_rgba) || sema_parse_css_color_(s, slen, out);
        lnv_free(S->alloc, s, slen + 1u, 1u);
        return ok;
    }
    if (k == LNVL_VAL_TABLE) {
        LnvlTableView tb = lnvl_value_as_table(v);
        uint32_t cnt = lnvl_table_item_count(tb);
        uint32_t i;
        if (cnt != 3u && cnt != 4u) return false;
        out_rgba[3] = 255u;
        for (i = 0u; i < cnt; i++) {
            int64_t iv = 0;
            if (lnvl_table_item_is_field(tb, i)) return false;
            if (!sema_read_number_i64_(lnvl_table_item_as_value(tb, i), &iv) || iv < 0 || iv > 255) return false;
            out_rgba[i] = (uint8_t)iv;
        }
        return true;
    }
    return false;
}

static bool parse_f32_slice_(const char *s, size_t len, float *out)
{
    double d = 0.0;
    return parse_f64_slice_(s, len, &d) && sema_f64_to_f32_(d, out);
}

bool sema_parse_length_val_(SemaCtx_ *S, LnvlValueView v, float *out_val, uint8_t *out_unit)
{
    LnvlValueKind k = lnvl_value_kind(v);
    if (k == LNVL_VAL_NUMBER) {
        float f = 0.0f;
        if (!sema_read_number_f32_(v, &f)) return false;
        *out_val = f;
        *out_unit = LNVL_UNIT_DP;
        return true;
    }
    if (k == LNVL_VAL_STRING) {
        char *s = NULL;
        size_t slen = 0u;
        bool ok = false;
        if (!sema_decode_str_view_(S, v, &s, &slen)) return false;
        if ((slen == 4u && memcmp(s, "auto", 4) == 0) || (slen == 4u && memcmp(s, "wrap", 4) == 0)) {
            *out_val = 0.0f;
            *out_unit = LNVL_UNIT_AUTO;
            ok = true;
        } else if (slen == 4u && memcmp(s, "fill", 4) == 0) {
            *out_val = 1.0f;
            *out_unit = LNVL_UNIT_FILL;
            ok = true;
        } else if (slen >= 2u) {
            float num = 0.0f;
            if (slen >= 3u && s[slen - 2u] == 'd' && s[slen - 1u] == 'p' && parse_f32_slice_(s, slen - 2u, &num)) {
                *out_val = num; *out_unit = LNVL_UNIT_DP; ok = true;
            } else if (slen >= 3u && s[slen - 2u] == 'p' && s[slen - 1u] == 'x' && parse_f32_slice_(s, slen - 2u, &num)) {
                *out_val = num; *out_unit = LNVL_UNIT_PX; ok = true;
            } else if (slen >= 3u && s[slen - 2u] == 'e' && s[slen - 1u] == 'm' && parse_f32_slice_(s, slen - 2u, &num)) {
                *out_val = num; *out_unit = LNVL_UNIT_EM; ok = true;
            } else if (s[slen - 1u] == '%' && parse_f32_slice_(s, slen - 1u, &num)) {
                *out_val = num; *out_unit = LNVL_UNIT_PERCENT; ok = true;
            } else if (s[slen - 1u] == '*' && parse_f32_slice_(s, slen - 1u, &num) && num > 0.0f) {
                *out_val = num; *out_unit = LNVL_UNIT_FILL; ok = true;
            } else if (parse_f32_slice_(s, slen, &num)) {
                *out_val = num; *out_unit = LNVL_UNIT_DP; ok = true;
            }
        } else if (slen == 1u && s[0] >= '0' && s[0] <= '9') {
            *out_val = (float)(s[0] - '0'); *out_unit = LNVL_UNIT_DP; ok = true;
        }
        lnv_free(S->alloc, s, slen + 1u, 1u);
        return ok;
    }
    return false;
}

bool sema_parse_duration_val_(SemaCtx_ *S, LnvlValueView v, int64_t *out_ns)
{
    LnvlValueKind k = lnvl_value_kind(v);
    if (k == LNVL_VAL_NUMBER) {
        double ms = 0.0;
        if (!sema_read_number_f64_(v, &ms) || ms < 0.0 || ms > 3.6e9) return false;
        *out_ns = (int64_t)(ms * 1000000.0 + 0.5);
        return true;
    }
    if (k == LNVL_VAL_STRING) {
        char *s = NULL;
        size_t slen = 0u;
        bool ok = false;
        double num = 0.0;
        if (!sema_decode_str_view_(S, v, &s, &slen)) return false;
        if (slen >= 3u && s[slen - 2u] == 'm' && s[slen - 1u] == 's' && parse_f64_slice_(s, slen - 2u, &num) && num >= 0.0 && num <= 3.6e9) {
            *out_ns = (int64_t)(num * 1000000.0 + 0.5);
            ok = true;
        } else if (slen >= 2u && s[slen - 1u] == 's' && parse_f64_slice_(s, slen - 1u, &num) && num >= 0.0 && num <= 3.6e6) {
            *out_ns = (int64_t)(num * 1000000000.0 + 0.5);
            ok = true;
        }
        lnv_free(S->alloc, s, slen + 1u, 1u);
        return ok;
    }
    return false;
}

bool sema_parse_easing_val_(SemaCtx_ *S, LnvlValueView v, uint8_t *out_kind,
                            uint8_t *out_jump, uint32_t *out_steps, float out_bezier[4])
{
    LnvlValueKind k = lnvl_value_kind(v);
    *out_kind = LNVL_EASE_LINEAR;
    *out_jump = LNVL_STEP_JUMP_END;
    *out_steps = 0u;
    out_bezier[0] = out_bezier[1] = out_bezier[2] = out_bezier[3] = 0.0f;

    if (k == LNVL_VAL_STRING) {
        static const struct { const char *n; uint8_t k; } K_PRESETS[] = {
            { "linear",     LNVL_EASE_LINEAR },
            { "ease",       LNVL_EASE_EASE },
            { "easeIn",     LNVL_EASE_EASE_IN },
            { "easeOut",    LNVL_EASE_EASE_OUT },
            { "easeInOut",  LNVL_EASE_EASE_IN_OUT },
            { "standard",   LNVL_EASE_STANDARD },
            { "emphasized", LNVL_EASE_EMPHASIZED },
            { "decelerate", LNVL_EASE_DECELERATE },
            { "accelerate", LNVL_EASE_ACCELERATE },
        };
        char *s = NULL;
        size_t slen = 0u;
        size_t i;
        bool ok = false;
        if (!sema_decode_str_view_(S, v, &s, &slen)) return false;
        for (i = 0u; i < sizeof(K_PRESETS) / sizeof(K_PRESETS[0]); i++) {
            if (strlen(K_PRESETS[i].n) == slen && memcmp(K_PRESETS[i].n, s, slen) == 0) {
                *out_kind = K_PRESETS[i].k;
                ok = true;
                break;
            }
        }
        lnv_free(S->alloc, s, slen + 1u, 1u);
        return ok;
    }
    if (k == LNVL_VAL_TABLE) {
        LnvlTableView tb = lnvl_value_as_table(v);
        uint32_t cnt = lnvl_table_item_count(tb);
        uint32_t i;
        bool has_bez = false, has_steps = false;
        for (i = 0u; i < cnt; i++) {
            LnvlFieldView fv;
            LnvlStr key;
            bool brk = false;
            if (!lnvl_table_item_is_field(tb, i)) return false;
            fv = lnvl_table_item_as_field(tb, i);
            key = lnvl_field_key(fv, &brk);
            if (brk) return false;
            if (key.len == 11u && memcmp(key.data, "cubicBezier", 11) == 0) {
                LnvlValueView bv = lnvl_field_value(fv);
                LnvlTableView btb;
                uint32_t j;
                if (lnvl_value_kind(bv) != LNVL_VAL_TABLE) return false;
                btb = lnvl_value_as_table(bv);
                if (lnvl_table_item_count(btb) != 4u) return false;
                for (j = 0u; j < 4u; j++) {
                    if (lnvl_table_item_is_field(btb, j)
                        || !sema_read_number_f32_(lnvl_table_item_as_value(btb, j), &out_bezier[j])) return false;
                }
                if (out_bezier[0] < 0.0f || out_bezier[0] > 1.0f || out_bezier[2] < 0.0f || out_bezier[2] > 1.0f) {
                    return false;
                }
                *out_kind = LNVL_EASE_CUBIC_BEZIER;
                has_bez = true;
            } else if (key.len == 5u && memcmp(key.data, "steps", 5) == 0) {
                int64_t sv = 0;
                if (!sema_read_number_i64_(lnvl_field_value(fv), &sv) || sv < 1 || sv > 10000) return false;
                *out_kind = LNVL_EASE_STEPS;
                *out_steps = (uint32_t)sv;
                has_steps = true;
            } else if (key.len == 4u && memcmp(key.data, "jump", 4) == 0) {
                char *js = NULL;
                size_t jlen = 0u;
                bool jok = false;
                if (!sema_decode_str_view_(S, lnvl_field_value(fv), &js, &jlen)) return false;
                if (jlen == 3u && memcmp(js, "end", 3) == 0)        { *out_jump = LNVL_STEP_JUMP_END; jok = true; }
                else if (jlen == 5u && memcmp(js, "start", 5) == 0) { *out_jump = LNVL_STEP_JUMP_START; jok = true; }
                else if (jlen == 4u && memcmp(js, "none", 4) == 0)  { *out_jump = LNVL_STEP_JUMP_NONE; jok = true; }
                else if (jlen == 4u && memcmp(js, "both", 4) == 0)  { *out_jump = LNVL_STEP_JUMP_BOTH; jok = true; }
                lnv_free(S->alloc, js, jlen + 1u, 1u);
                if (!jok) return false;
            } else {
                return false;
            }
        }
        if (has_bez && has_steps) return false;
        if (has_steps && *out_jump == LNVL_STEP_JUMP_NONE && *out_steps < 2u) return false;
        return has_bez || has_steps;
    }
    return false;
}

static bool sema_parse_vec2_(LnvlValueView v, bool allow_wh, float out[2])
{
    LnvlTableView tb;
    uint32_t cnt, i;
    bool has_field = false;
    if (lnvl_value_kind(v) != LNVL_VAL_TABLE) return false;
    tb = lnvl_value_as_table(v);
    cnt = lnvl_table_item_count(tb);
    if (cnt == 0u || cnt > 2u) return false;
    out[0] = 0.0f; out[1] = 0.0f;
    for (i = 0u; i < cnt; i++) {
        if (lnvl_table_item_is_field(tb, i)) has_field = true;
    }
    if (!has_field) {
        if (cnt != 2u) return false;
        if (!sema_read_number_f32_(lnvl_table_item_as_value(tb, 0u), &out[0])) return false;
        if (!sema_read_number_f32_(lnvl_table_item_as_value(tb, 1u), &out[1])) return false;
        return true;
    }
    for (i = 0u; i < cnt; i++) {
        LnvlFieldView fv;
        LnvlStr key;
        bool brk = false;
        float f = 0.0f;
        if (!lnvl_table_item_is_field(tb, i)) return false;
        fv = lnvl_table_item_as_field(tb, i);
        key = lnvl_field_key(fv, &brk);
        if (brk || !sema_read_number_f32_(lnvl_field_value(fv), &f)) return false;
        if ((key.len == 1u && key.data[0] == 'x') || (allow_wh && key.len == 5u && memcmp(key.data, "width", 5) == 0)) {
            out[0] = f;
        } else if ((key.len == 1u && key.data[0] == 'y') || (allow_wh && key.len == 6u && memcmp(key.data, "height", 6) == 0)) {
            out[1] = f;
        } else {
            return false;
        }
    }
    return true;
}

static bool sema_parse_quad_(LnvlValueView v, bool is_radii, float out[4])
{
    LnvlValueKind k = lnvl_value_kind(v);
    if (k == LNVL_VAL_NUMBER) {
        float f = 0.0f;
        if (!sema_read_number_f32_(v, &f)) return false;
        if (is_radii && f < 0.0f) return false;
        out[0] = out[1] = out[2] = out[3] = f;
        return true;
    }
    if (k == LNVL_VAL_TABLE) {
        LnvlTableView tb = lnvl_value_as_table(v);
        uint32_t cnt = lnvl_table_item_count(tb);
        uint32_t i;
        bool any_field = false, any_pos = false;
        out[0] = out[1] = out[2] = out[3] = 0.0f;
        for (i = 0u; i < cnt; i++) {
            if (lnvl_table_item_is_field(tb, i)) any_field = true;
            else any_pos = true;
        }
        if (any_field && any_pos) return false;
        if (!any_field) {
            if (!is_radii && cnt == 2u) {
                float h = 0.0f, vv = 0.0f;
                if (!sema_read_number_f32_(lnvl_table_item_as_value(tb, 0u), &h)
                    || !sema_read_number_f32_(lnvl_table_item_as_value(tb, 1u), &vv)) return false;
                out[0] = out[2] = h;
                out[1] = out[3] = vv;
                return true;
            }
            if (cnt == 4u) {
                for (i = 0u; i < 4u; i++) {
                    float f = 0.0f;
                    if (!sema_read_number_f32_(lnvl_table_item_as_value(tb, i), &f)) return false;
                    if (is_radii && f < 0.0f) return false;
                    out[i] = f;
                }
                return true;
            }
            return false;
        }
        for (i = 0u; i < cnt; i++) {
            LnvlFieldView fv = lnvl_table_item_as_field(tb, i);
            bool brk = false;
            LnvlStr key = lnvl_field_key(fv, &brk);
            float f = 0.0f;
            if (brk || !sema_read_number_f32_(lnvl_field_value(fv), &f)) return false;
            if (is_radii && f < 0.0f) return false;
            if (!is_radii) {
                if (key.len == 4u && memcmp(key.data, "left", 4) == 0)        out[0] = f;
                else if (key.len == 3u && memcmp(key.data, "top", 3) == 0)    out[1] = f;
                else if (key.len == 5u && memcmp(key.data, "right", 5) == 0)  out[2] = f;
                else if (key.len == 6u && memcmp(key.data, "bottom", 6) == 0) out[3] = f;
                else return false;
            } else {
                if (key.len == 7u && memcmp(key.data, "topLeft", 7) == 0)          out[0] = f;
                else if (key.len == 8u && memcmp(key.data, "topRight", 8) == 0)    out[1] = f;
                else if (key.len == 11u && memcmp(key.data, "bottomRight", 11) == 0) out[2] = f;
                else if (key.len == 10u && memcmp(key.data, "bottomLeft", 10) == 0)  out[3] = f;
                else return false;
            }
        }
        return true;
    }
    return false;
}

static bool sema_parse_transform_(LnvlValueView v, float out_m[6])
{
    LnvlTableView tb;
    uint32_t cnt, i;
    bool any_field = false;
    if (lnvl_value_kind(v) != LNVL_VAL_TABLE) return false;
    tb = lnvl_value_as_table(v);
    cnt = lnvl_table_item_count(tb);
    for (i = 0u; i < cnt; i++) {
        if (lnvl_table_item_is_field(tb, i)) any_field = true;
    }
    if (!any_field) {
        if (cnt != 6u) return false;
        for (i = 0u; i < 6u; i++) {
            if (!sema_read_number_f32_(lnvl_table_item_as_value(tb, i), &out_m[i])) return false;
        }
        return true;
    }
    {
        float tx = 0.0f, ty = 0.0f, sx = 1.0f, sy = 1.0f, deg = 0.0f;
        for (i = 0u; i < cnt; i++) {
            LnvlFieldView fv;
            bool brk = false;
            LnvlStr key;
            if (!lnvl_table_item_is_field(tb, i)) return false;
            fv = lnvl_table_item_as_field(tb, i);
            key = lnvl_field_key(fv, &brk);
            if (brk) return false;
            if (key.len == 9u && memcmp(key.data, "translate", 9) == 0) {
                float tv[2];
                if (!sema_parse_vec2_(lnvl_field_value(fv), false, tv)) return false;
                tx = tv[0]; ty = tv[1];
            } else if (key.len == 5u && memcmp(key.data, "scale", 5) == 0) {
                float sv[2];
                if (!sema_parse_vec2_(lnvl_field_value(fv), false, sv)) return false;
                sx = sv[0]; sy = sv[1];
            } else if (key.len == 6u && memcmp(key.data, "rotate", 6) == 0) {
                if (!sema_read_number_f32_(lnvl_field_value(fv), &deg)) return false;
            } else {
                return false;
            }
        }
        {
            double rad = (double)deg * 3.14159265358979323846 / 180.0;
            float c = (float)cos(rad), s = (float)sin(rad);
            out_m[0] = c * sx;
            out_m[1] = s * sx;
            out_m[2] = -s * sy;
            out_m[3] = c * sy;
            out_m[4] = tx;
            out_m[5] = ty;
        }
        return true;
    }
}

static bool sema_parse_brush_(SemaCtx_ *S, LnvlValueView v, LnvlSemaVal *out_val, bool *out_diagnosed)
{
    SemaColor_ color;
    *out_diagnosed = false;
    memset(out_val, 0, sizeof(*out_val));
    out_val->kind = LNVL_VALP_BRUSH;
    if (sema_parse_color_val_(S, v, &color)) {
        out_val->u.brush.brush_type = 0u; /* solid */
        memcpy(out_val->u.brush.rgba, color.rgba, 4u);
        if (color.wide) {
            out_val->u.brush.wide = true;
            memcpy(out_val->u.brush.p0, color.lin, sizeof(out_val->u.brush.p0));
            memcpy(out_val->u.brush.p1, color.lin + 2, sizeof(out_val->u.brush.p1));
        }
        return true;
    }
    if (lnvl_value_kind(v) == LNVL_VAL_TABLE) {
        LnvlTableView tb = lnvl_value_as_table(v);
        uint32_t cnt = lnvl_table_item_count(tb);
        uint32_t i;
        bool has_type = false, has_stops = false;
        LnvlSemaWideStop tmp_stops[LNVL_SEMA_MAX_GRAD_STOPS];
        uint32_t stop_n = 0u;
        bool wide = false;

        out_val->u.brush.p1[0] = 1.0f;
        out_val->u.brush.p1[1] = 0.0f;
        for (i = 0u; i < cnt; i++) {
            LnvlFieldView fv;
            bool brk = false;
            LnvlStr key;
            if (!lnvl_table_item_is_field(tb, i)) return false;
            fv = lnvl_table_item_as_field(tb, i);
            key = lnvl_field_key(fv, &brk);
            if (brk) return false;
            if (key.len == 4u && memcmp(key.data, "type", 4) == 0) {
                char *ts = NULL;
                size_t tl = 0u;
                bool ok = false;
                if (!sema_decode_str_view_(S, lnvl_field_value(fv), &ts, &tl)) return false;
                if (tl == 6u && memcmp(ts, "linear", 6) == 0)      { out_val->u.brush.brush_type = 1u; ok = true; }
                else if (tl == 6u && memcmp(ts, "radial", 6) == 0) { out_val->u.brush.brush_type = 2u; ok = true; }
                lnv_free(S->alloc, ts, tl + 1u, 1u);
                if (!ok) return false;
                has_type = true;
            } else if (key.len == 4u && memcmp(key.data, "from", 4) == 0) {
                if (!sema_parse_vec2_(lnvl_field_value(fv), false, out_val->u.brush.p0)) return false;
            } else if (key.len == 2u && memcmp(key.data, "to", 2) == 0) {
                if (!sema_parse_vec2_(lnvl_field_value(fv), false, out_val->u.brush.p1)) return false;
            } else if (key.len == 6u && memcmp(key.data, "center", 6) == 0) {
                if (!sema_parse_vec2_(lnvl_field_value(fv), false, out_val->u.brush.p0)) return false;
            } else if (key.len == 6u && memcmp(key.data, "radius", 6) == 0) {
                float rf = 0.0f;
                if (!sema_read_number_f32_(lnvl_field_value(fv), &rf) || rf < 0.0f) return false;
                out_val->u.brush.p1[0] = rf;
            } else if (key.len == 6u && memcmp(key.data, "spread", 6) == 0) {
                char *ss = NULL;
                size_t sl = 0u;
                bool ok = false;
                if (!sema_decode_str_view_(S, lnvl_field_value(fv), &ss, &sl)) return false;
                if (sl == 3u && memcmp(ss, "pad", 3) == 0)          { out_val->u.brush.spread = 0u; ok = true; }
                else if (sl == 6u && memcmp(ss, "repeat", 6) == 0)  { out_val->u.brush.spread = 1u; ok = true; }
                else if (sl == 7u && memcmp(ss, "reflect", 7) == 0) { out_val->u.brush.spread = 2u; ok = true; }
                lnv_free(S->alloc, ss, sl + 1u, 1u);
                if (!ok) return false;
            } else if (key.len == 5u && memcmp(key.data, "stops", 5) == 0) {
                LnvlValueView sv = lnvl_field_value(fv);
                LnvlTableView stb;
                uint32_t scnt, j;
                /* Reject duplicate 'stops' fields to prevent overflowing tmp_stops[64] (KI-077). */
                if (has_stops) return false;
                if (lnvl_value_kind(sv) != LNVL_VAL_TABLE) return false;
                stb = lnvl_value_as_table(sv);
                scnt = lnvl_table_item_count(stb);
                if (scnt < 2u || scnt > LNVL_SEMA_MAX_GRAD_STOPS) return false;
                for (j = 0u; j < scnt; j++) {
                    LnvlValueView item;
                    LnvlTableView ptb;
                    float off = 0.0f;
                    if (stop_n >= LNVL_SEMA_MAX_GRAD_STOPS) return false;
                    if (lnvl_table_item_is_field(stb, j)) return false;
                    item = lnvl_table_item_as_value(stb, j);
                    if (lnvl_value_kind(item) != LNVL_VAL_TABLE) return false;
                    ptb = lnvl_value_as_table(item);
                    if (lnvl_table_item_count(ptb) != 2u
                        || lnvl_table_item_is_field(ptb, 0u) || lnvl_table_item_is_field(ptb, 1u)) return false;
                    if (!sema_read_number_f32_(lnvl_table_item_as_value(ptb, 0u), &off) || off < 0.0f || off > 1.0f) return false;
                    if (stop_n > 0u && off < tmp_stops[stop_n - 1u].stop.offset) {
                        sema_diag_(S, "LNVL3004", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(item),
                                   "gradient stop offsets must be in ascending order (0.0 to 1.0)",
                                   "order stops from smallest offset to largest, e.g. { { 0, \"#000\" }, { 1, \"#fff\" } }");
                        *out_diagnosed = true;
                        return false;
                    }
                    if (!sema_parse_color_val_(S, lnvl_table_item_as_value(ptb, 1u), &color)) return false;
                    if (color.wide) {
                        wide = true;
                    } else {
                        LnvColor lin = lnv_color8_to_linear(lnv_color8(color.rgba[0], color.rgba[1], color.rgba[2], color.rgba[3]));
                        color.lin[0] = lin.r;
                        color.lin[1] = lin.g;
                        color.lin[2] = lin.b;
                        color.lin[3] = lin.a;
                    }
                    memcpy(tmp_stops[stop_n].stop.rgba, color.rgba, sizeof(color.rgba));
                    memcpy(tmp_stops[stop_n].lin, color.lin, sizeof(color.lin));
                    tmp_stops[stop_n].stop.offset = off;
                    stop_n++;
                }
                has_stops = true;
            } else {
                return false;
            }
        }
        if (!has_type || !has_stops) return false;
        out_val->u.brush.wide = wide;
        out_val->u.brush.stop_start = wide ? S->doc->wide_stop_count : S->doc->grad_stop_count;
        out_val->u.brush.stop_count = stop_n;
        for (i = 0u; i < stop_n; i++) {
            if (!(wide ? sema_push_wide_stop_(S->doc, &tmp_stops[i]) : sema_push_grad_stop_(S->doc, &tmp_stops[i].stop))) {
                S->oom = true;
                return false;
            }
        }
        return true;
    }
    return false;
}

static bool sema_parse_tracks_(SemaCtx_ *S, LnvlValueView v, LnvlSemaVal *out_val, bool *out_diagnosed)
{
    LnvlTableView tb;
    uint32_t cnt, i;
    LnvlSemaTrack tmp[LNVL_SEMA_MAX_TRACKS];
    *out_diagnosed = false;
    if (lnvl_value_kind(v) != LNVL_VAL_TABLE) return false;
    tb = lnvl_value_as_table(v);
    cnt = lnvl_table_item_count(tb);
    if (cnt > LNVL_SEMA_MAX_TRACKS) return false;
    for (i = 0u; i < cnt; i++) {
        LnvlValueView iv;
        LnvlSemaTrack tr;
        memset(&tr, 0, sizeof(tr));
        tr.max_size = -1.0f; /* unconstrained */
        if (lnvl_table_item_is_field(tb, i)) return false;
        iv = lnvl_table_item_as_value(tb, i);
        if (sema_parse_length_val_(S, iv, &tr.size_val, &tr.size_unit)) {
            tmp[i] = tr;
            continue;
        }
        if (lnvl_value_kind(iv) == LNVL_VAL_TABLE) {
            LnvlTableView ttb = lnvl_value_as_table(iv);
            uint32_t tcnt = lnvl_table_item_count(ttb), j;
            bool has_sz = false;
            for (j = 0u; j < tcnt; j++) {
                LnvlFieldView fv;
                bool brk = false;
                LnvlStr key;
                if (!lnvl_table_item_is_field(ttb, j)) return false;
                fv = lnvl_table_item_as_field(ttb, j);
                key = lnvl_field_key(fv, &brk);
                if (brk) return false;
                if (key.len == 4u && memcmp(key.data, "size", 4) == 0) {
                    if (!sema_parse_length_val_(S, lnvl_field_value(fv), &tr.size_val, &tr.size_unit)) return false;
                    has_sz = true;
                } else if (key.len == 3u && memcmp(key.data, "min", 3) == 0) {
                    float f = 0.0f;
                    if (!sema_read_number_f32_(lnvl_field_value(fv), &f) || f < 0.0f) return false;
                    tr.min_size = f;
                } else if (key.len == 3u && memcmp(key.data, "max", 3) == 0) {
                    float f = 0.0f;
                    if (!sema_read_number_f32_(lnvl_field_value(fv), &f) || f < 0.0f) return false;
                    tr.max_size = f;
                } else if (key.len == 5u && memcmp(key.data, "group", 5) == 0) {
                    char *gs = NULL;
                    size_t gl = 0u;
                    if (!sema_decode_str_view_(S, lnvl_field_value(fv), &gs, &gl)) return false;
                    if (gl > LNVL_BIND_MAX_STRING_BYTES) {
                        lnv_free(S->alloc, gs, gl + 1u, 1u);
                        sema_diag_(S, "LNVL3004", LNVL_SEMA_DIAG_ERROR, lnvl_field_range(fv),
                                   "track 'group' name exceeds 64 KiB limit",
                                   "use a shared group name of at most 65536 bytes");
                        *out_diagnosed = true;
                        return false;
                    }
                    if (!sema_intern_(S, gs, gl, &tr.group_str)) {
                        lnv_free(S->alloc, gs, gl + 1u, 1u);
                        return false;
                    }
                    lnv_free(S->alloc, gs, gl + 1u, 1u);
                } else {
                    return false;
                }
            }
            if (!has_sz) return false;
            if (tr.max_size >= 0.0f && tr.max_size < tr.min_size) {
                sema_diag_(S, "LNVL3004", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(iv),
                           "track 'max' must be greater than or equal to 'min'",
                           "increase 'max' or decrease 'min' so min <= max");
                *out_diagnosed = true;
                return false;
            }
            tmp[i] = tr;
            continue;
        }
        return false;
    }
    memset(out_val, 0, sizeof(*out_val));
    out_val->kind = LNVL_VALP_TRACKS;
    out_val->u.list.start = S->doc->track_count;
    out_val->u.list.count = cnt;
    for (i = 0u; i < cnt; i++) {
        if (!sema_push_track_(S->doc, &tmp[i])) { S->oom = true; return false; }
    }
    return true;
}

/* ==== Shadows & Filters (RFC-0029 §6.4.6) ==================================================== */

static const LnvlEffectKey k_shadow_keys_[] = {
    {"x", LNVL_EKEY_NUMBER, false, 0.0f},      {"y", LNVL_EKEY_NUMBER, false, 0.0f},
    {"blur", LNVL_EKEY_POSITIVE, false, 0.0f}, {"spread", LNVL_EKEY_NUMBER, false, 0.0f},
    {"color", LNVL_EKEY_COLOR, true, 0.0f},    {"inset", LNVL_EKEY_BOOL, false, 0.0f},
};
static const LnvlEffectKey k_blur_keys_[] = {{"sigma", LNVL_EKEY_POSITIVE, true, 0.0f}};
static const LnvlEffectKey k_amount_keys_[] = {{"amount", LNVL_EKEY_POSITIVE, true, 0.0f}};
static const LnvlEffectKey k_matrix_keys_[] = {{"m", LNVL_EKEY_MATRIX, true, 0.0f}};
static const LnvlEffectKey k_filter_shadow_keys_[] = {
    {"x", LNVL_EKEY_NUMBER, false, 0.0f},           {"y", LNVL_EKEY_NUMBER, false, 0.0f},
    {"sigma", LNVL_EKEY_POSITIVE, false, 0.0f},     {"spread", LNVL_EKEY_NUMBER, false, 0.0f},
    {"intensity", LNVL_EKEY_POSITIVE, false, 1.0f}, {"color", LNVL_EKEY_COLOR, true, 0.0f},
};
static const LnvlEffectKey k_outline_keys_[] = {
    {"outer", LNVL_EKEY_POSITIVE, false, 0.0f},
    {"inner", LNVL_EKEY_POSITIVE, false, 0.0f},
    {"color", LNVL_EKEY_COLOR, true, 0.0f},
};
static const LnvlEffectKey k_noise_keys_[] = {
    {"amount", LNVL_EKEY_UNIT, true, 0.0f},
    {"size", LNVL_EKEY_POSITIVE, false, 1.0f},
    {"seed", LNVL_EKEY_SEED, false, 0.0f},
    {"color", LNVL_EKEY_BOOL, false, 0.0f},
};
static const LnvlEffectKey k_bloom_keys_[] = {
    {"radius", LNVL_EKEY_POSITIVE, true, 0.0f}, {"intensity", LNVL_EKEY_POSITIVE, false, 1.0f},
    {"threshold", LNVL_EKEY_UNIT, false, 0.0f}, {"softKnee", LNVL_EKEY_UNIT, false, 0.5f},
    {"tint", LNVL_EKEY_COLOR, false, 1.0f},
};

#define LNVL_EFFECT_KEYS_(array_) (array_), (uint32_t)(sizeof(array_) / sizeof((array_)[0]))
static const struct {
    const char          *name;
    const LnvlEffectKey *keys;
    uint32_t             key_count;
} k_effect_types_[LNVL_EFFECT_TYPE_COUNT] = {
    {NULL, LNVL_EFFECT_KEYS_(k_shadow_keys_)},
    {"blur", LNVL_EFFECT_KEYS_(k_blur_keys_)},
    {"saturate", LNVL_EFFECT_KEYS_(k_amount_keys_)},
    {"brightness", LNVL_EFFECT_KEYS_(k_amount_keys_)},
    {"contrast", LNVL_EFFECT_KEYS_(k_amount_keys_)},
    {"matrix", LNVL_EFFECT_KEYS_(k_matrix_keys_)},
    {"dropShadow", LNVL_EFFECT_KEYS_(k_filter_shadow_keys_)},
    {"innerShadow", LNVL_EFFECT_KEYS_(k_filter_shadow_keys_)},
    {"outline", LNVL_EFFECT_KEYS_(k_outline_keys_)},
    {"noise", LNVL_EFFECT_KEYS_(k_noise_keys_)},
    {"bloom", LNVL_EFFECT_KEYS_(k_bloom_keys_)},
};
#undef LNVL_EFFECT_KEYS_

const LnvlEffectKey *lnvl_effect_keys(LnvlEffectType type, uint32_t *out_count)
{
    if (type >= LNVL_EFFECT_TYPE_COUNT) {
        *out_count = 0u;
        return NULL;
    }
    *out_count = k_effect_types_[type].key_count;
    return k_effect_types_[type].keys;
}

const char *lnvl_effect_type_name(LnvlEffectType type)
{
    return type < LNVL_EFFECT_TYPE_COUNT ? k_effect_types_[type].name : NULL;
}

/* Whether every number may be used; else `*out_key` is the first one that may not. Also for untrusted files. */
bool sema_effect_in_range_(const LnvlSemaEffect *e, uint32_t *out_key)
{
    uint32_t n = 0u, i, k;
    const LnvlEffectKey *keys = lnvl_effect_keys(e->type, &n);
    for (i = 0u; i < n; i++) {
        bool ok = true;
        *out_key = i;
        switch (keys[i].kind) {
        case LNVL_EKEY_NUMBER: ok = isfinite(e->num[i]); break;
        case LNVL_EKEY_POSITIVE: ok = isfinite(e->num[i]) && e->num[i] >= 0.0f; break;
        case LNVL_EKEY_UNIT: ok = isfinite(e->num[i]) && e->num[i] >= 0.0f && e->num[i] <= 1.0f; break;
        case LNVL_EKEY_MATRIX:
            for (k = 0u; k < 20u; k++) ok = ok && isfinite(e->num[k]);
            break;
        default: break;
        }
        if (!ok) return false;
    }
    return true;
}

/* Find and check `type`. Reports what is wrong with it. */
static bool sema_parse_effect_type_(SemaCtx_ *S, LnvlTableView tb, LnvlRange span, LnvlEffectType *out)
{
    uint32_t cnt = lnvl_table_item_count(tb), i, best = UINT32_MAX;
    for (i = 0u; i < cnt; i++) {
        LnvlFieldView fv;
        bool brk = false;
        LnvlStr key;
        char *s = NULL;
        size_t len = 0u;
        const char *near_name = NULL;
        char msg[224], hint[160];
        LnvlEffectType t;
        if (!lnvl_table_item_is_field(tb, i)) continue;
        fv = lnvl_table_item_as_field(tb, i);
        key = lnvl_field_key(fv, &brk);
        if (brk || key.len != 4u || memcmp(key.data, "type", 4) != 0) continue;
        if (!sema_decode_str_view_(S, lnvl_field_value(fv), &s, &len)) {
            sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(lnvl_field_value(fv)),
                       "the type of a filter is a String", NULL);
            return false;
        }
        for (t = 1u; t < LNVL_EFFECT_TYPE_COUNT; t++) {
            const char *name = k_effect_types_[t].name;
            uint32_t d;
            if (strlen(name) == len && memcmp(name, s, len) == 0) {
                lnv_free(S->alloc, s, len + 1u, 1u);
                *out = t;
                return true;
            }
            d = sema_edit_distance_(s, len, name, strlen(name));
            if (d < best) {
                best = d;
                near_name = name;
            }
        }
        (void)snprintf(msg, sizeof(msg), "unknown filter type '%.*s'", len > 80u ? 80 : (int)len, s);
        lnv_free(S->alloc, s, len + 1u, 1u);
        if (best <= 3u && near_name != NULL) {
            (void)snprintf(hint, sizeof(hint), "did you mean '%s'?", near_name);
        } else {
            (void)snprintf(hint, sizeof(hint), "expected blur, saturate, brightness, contrast, matrix, dropShadow, "
                           "innerShadow, outline, noise or bloom");
        }
        sema_diag_(S, "LNVL3005", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(lnvl_field_value(fv)), msg, hint);
        return false;
    }
    sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span, "a filter needs a 'type'",
               "for example { type = \"blur\", sigma = 8 }");
    return false;
}

static bool sema_parse_effect_value_(SemaCtx_ *S, LnvlValueView v, const LnvlEffectKey *key, uint32_t k,
                                     LnvlSemaEffect *e, bool *out_range)
{
    double d = 0.0;
    float f = 0.0f;
    int64_t n = 0;
    *out_range = false;
    switch (key->kind) {
    case LNVL_EKEY_COLOR: {
        SemaColor_ color;   /* shadows and filters are in sRGB colors (LnvColor8 in ui.h): the nearest one of a wide color */
        if (!sema_parse_color_val_(S, v, &color)) return false;
        memcpy(e->rgba, color.rgba, sizeof(e->rgba));
        return true;
    }
    case LNVL_EKEY_BOOL:
        if (lnvl_value_kind(v) != LNVL_VAL_BOOL) return false;
        e->on = lnvl_value_bool(v) ? 1u : 0u;
        return true;
    case LNVL_EKEY_SEED:
        if (!sema_read_number_i64_(v, &n) || n < 0 || n > (int64_t)UINT32_MAX) {
            if (sema_read_number_f64_(v, &d) && d == floor(d)) *out_range = true;
            return false;
        }
        e->seed = (uint32_t)n;
        return true;
    case LNVL_EKEY_MATRIX: {
        LnvlTableView tb;
        uint32_t i;
        bool overflow = false;
        if (lnvl_value_kind(v) != LNVL_VAL_TABLE) return false;
        tb = lnvl_value_as_table(v);
        if (lnvl_table_item_count(tb) != 20u) return false;
        for (i = 0u; i < 20u; i++) {
            LnvlValueView iv;
            if (lnvl_table_item_is_field(tb, i)) return false;
            iv = lnvl_table_item_as_value(tb, i);
            if (!sema_read_number_f64_(iv, &d)) return false;
            if (!sema_f64_to_f32_(d, &e->num[i])) overflow = true;
        }
        if (overflow) {
            *out_range = true;
            return false;
        }
        return true;
    }
    default:
        if (!sema_read_number_f32_(v, &f)) {
            if (sema_read_number_f64_(v, &d)) *out_range = true;
            return false;
        }
        e->num[k] = f;
        return true;
    }
}

/* { y = 4, blur = 12, color = "#00000066" } or { type = "blur", sigma = 20 }. Reports the first mistake where it is. */
static bool sema_parse_effect_(SemaCtx_ *S, LnvlValueView v, bool is_filter, LnvlSemaEffect *e)
{
    static const char *const expected[] = {"a finite number", "a number >= 0", "a number from 0 to 1", "a Color",
                                           "true or false", "a whole number from 0 to 4294967295", "a list of 20 numbers"};
    const LnvlEffectKey *keys;
    const char *what;
    LnvlRange span = lnvl_value_range(v);
    LnvlTableView tb;
    uint32_t key_count = 0u, cnt, i, k, seen = 0u;
    bool seen_type = false;
    char msg[224];

    memset(e, 0, sizeof(*e));
    if (lnvl_value_kind(v) != LNVL_VAL_TABLE) {
        sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span,
                   is_filter ? "a filter is a table such as { type = \"blur\", sigma = 8 }"
                             : "a shadow is a table such as { y = 4, blur = 12, color = \"#00000066\" }", NULL);
        return false;
    }
    tb = lnvl_value_as_table(v);
    cnt = lnvl_table_item_count(tb);
    if (is_filter && !sema_parse_effect_type_(S, tb, span, &e->type)) return false;
    keys = lnvl_effect_keys(e->type, &key_count);
    what = is_filter ? lnvl_effect_type_name(e->type) : "shadow";
    for (k = 0u; k < key_count; k++) {
        if (keys[k].kind == LNVL_EKEY_COLOR && keys[k].def > 0.0f) memset(e->rgba, 255, sizeof(e->rgba));
        else e->num[k] = keys[k].def;
    }

    for (i = 0u; i < cnt; i++) {
        LnvlFieldView fv;
        LnvlValueView fval;
        LnvlStr key;
        bool brk = false, dup;
        if (!lnvl_table_item_is_field(tb, i)) {
            (void)snprintf(msg, sizeof(msg), "'%s' takes key = value, not a value alone", what);
            sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(lnvl_table_item_as_value(tb, i)), msg, NULL);
            return false;
        }
        fv = lnvl_table_item_as_field(tb, i);
        fval = lnvl_field_value(fv);
        key = lnvl_field_key(fv, &brk);
        for (k = 0u; k < key_count; k++) {
            if (!brk && strlen(keys[k].name) == key.len && memcmp(keys[k].name, key.data, key.len) == 0) break;
        }
        if (is_filter && !brk && key.len == 4u && memcmp(key.data, "type", 4) == 0) {
            dup = seen_type;
            seen_type = true;
        } else if (k == key_count) {
            char hint[160];
            size_t at = 0u;
            for (k = 0u; k < key_count; k++) {
                int w = snprintf(hint + at, sizeof(hint) - at, "%s%s", k == 0u ? "expected " : ", ", keys[k].name);
                if (w < 0 || (size_t)w >= sizeof(hint) - at) break; /* cut, but not written past the end */
                at += (size_t)w;
            }
            (void)snprintf(msg, sizeof(msg), "unknown key '%.*s' of '%s'", key.len > 80u ? 80 : (int)key.len, key.data, what);
            sema_diag_(S, "LNVL3002", LNVL_SEMA_DIAG_ERROR, lnvl_field_range(fv), msg, hint);
            return false;
        } else {
            dup = (seen & (1u << k)) != 0u;
            seen |= 1u << k;
        }
        if (dup) {
            (void)snprintf(msg, sizeof(msg), "duplicate key '%.*s' of '%s'", (int)key.len, key.data, what);
            sema_diag_(S, "LNVL3006", LNVL_SEMA_DIAG_ERROR, lnvl_field_range(fv), msg, NULL);
            return false;
        }
        if (k < key_count) {
            bool range = false;
            if (!sema_parse_effect_value_(S, fval, &keys[k], k, e, &range)) {
                (void)snprintf(msg, sizeof(msg), "'%s' of '%s' expects %s", keys[k].name, what, expected[keys[k].kind]);
                sema_diag_(S, range ? "LNVL3004" : "LNVL3003", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(fval), msg, NULL);
                return false;
            }
        }
    }
    for (k = 0u; k < key_count; k++) {
        if (keys[k].required && (seen & (1u << k)) == 0u) {
            (void)snprintf(msg, sizeof(msg), "'%s' needs '%s'", what, keys[k].name);
            sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span, msg, NULL);
            return false;
        }
    }
    if (!sema_effect_in_range_(e, &k)) {
        (void)snprintf(msg, sizeof(msg), "'%s' of '%s' is out of range, expected %s", keys[k].name, what,
                       expected[keys[k].kind]);
        sema_diag_(S, "LNVL3004", LNVL_SEMA_DIAG_ERROR, span, msg, NULL);
        return false;
    }
    return true;
}

static bool sema_parse_effects_(SemaCtx_ *S, LnvlValueView v, bool is_filter, LnvlSemaVal *out_val)
{
    LnvlSemaEffect tmp[LNVL_SEMA_MAX_FILTERS];
    const uint32_t max = is_filter ? LNVL_SEMA_MAX_FILTERS : LNVL_SEMA_MAX_SHADOWS;
    LnvlRange span = lnvl_value_range(v);
    LnvlTableView tb;
    uint32_t cnt, i;
    if (lnvl_value_kind(v) != LNVL_VAL_TABLE) {
        sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span,
                   is_filter ? "expected a list of filters, { } for none" : "expected a list of shadows, { } for none", NULL);
        return false;
    }
    tb = lnvl_value_as_table(v);
    cnt = lnvl_table_item_count(tb);
    for (i = 0u; i < cnt; i++) {
        if (lnvl_table_item_is_field(tb, i)) {
            sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, lnvl_field_range(lnvl_table_item_as_field(tb, i)),
                       is_filter ? "expected a list of filters" : "expected a list of shadows",
                       is_filter ? "one filter is a list too: { { type = \"blur\", sigma = 8 } }"
                                 : "one shadow is a list too: { { y = 4, blur = 12, color = \"#00000066\" } }");
            return false;
        }
        if (i == max) {
            sema_diag_(S, "LNVL3004", LNVL_SEMA_DIAG_ERROR, span,
                       is_filter ? "more than 16 filters" : "more than 8 shadows", NULL);
            return false;
        }
        if (!sema_parse_effect_(S, lnvl_table_item_as_value(tb, i), is_filter, &tmp[i])) return false;
    }
    if (cnt > LNVL_SEMA_MAX_EFFECTS - S->doc->effect_count) {
        sema_diag_(S, "LNVL3004", LNVL_SEMA_DIAG_ERROR, span, "more than 65536 shadows and filters in a document", NULL);
        return false;
    }
    memset(out_val, 0, sizeof(*out_val));
    out_val->kind = is_filter ? LNVL_VALP_FILTERS : LNVL_VALP_SHADOWS;
    out_val->u.list.start = S->doc->effect_count;
    out_val->u.list.count = cnt;
    for (i = 0u; i < cnt; i++) {
        if (!sema_push_effect_(S->doc, &tmp[i])) { S->oom = true; return false; }
    }
    return true;
}

/* The type of a new token from its value: a list of tables, the first with a `type` or with a `color`. */
static uint8_t sema_guess_effects_(LnvlValueView v)
{
    LnvlTableView tb;
    uint32_t cnt, i;
    uint8_t guess = LNVL_VTYPE_NONE;
    if (lnvl_value_kind(v) != LNVL_VAL_TABLE) return LNVL_VTYPE_NONE;
    tb = lnvl_value_as_table(v);
    if (lnvl_table_item_count(tb) == 0u || lnvl_table_item_is_field(tb, 0u)) return LNVL_VTYPE_NONE;
    v = lnvl_table_item_as_value(tb, 0u);
    if (lnvl_value_kind(v) != LNVL_VAL_TABLE) return LNVL_VTYPE_NONE;
    tb = lnvl_value_as_table(v);
    cnt = lnvl_table_item_count(tb);
    for (i = 0u; i < cnt; i++) {
        bool brk = false;
        LnvlStr key;
        if (!lnvl_table_item_is_field(tb, i)) return LNVL_VTYPE_NONE;
        key = lnvl_field_key(lnvl_table_item_as_field(tb, i), &brk);
        if (key.len == 4u && memcmp(key.data, "type", 4) == 0) return LNVL_VTYPE_FILTERS;
        if (key.len == 5u && memcmp(key.data, "color", 5) == 0) guess = LNVL_VTYPE_SHADOWS;
    }
    return guess;
}

/* ==== Intrinsic Compilation (`bind`, `res`, `theme`, `tr`, `cmd`, `param`) =================== */

/* A fontFeatures literal (RFC-0038 §2.2): up to 16 of "abcd" or "abcd=0..65535", separated by commas, with spaces around
 * the parts. The parser that the UI uses at run time is lnv_uitext_parse_features_ (this library has only Core);
 * tests/unit/test_font_features_cases.h holds for both. */
static bool sema_font_features_ok_(const char *s, size_t len)
{
    size_t i = 0u;
    uint32_t items = 0u;
    while (i < len && s[i] == ' ') i++;
    if (i == len) return true;
    for (;;) {
        size_t start = i;
        if (++items > 16u) return false;
        while (i < len && ((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= 'a' && s[i] <= 'z'))) i++;
        if (i - start != 4u) return false;
        while (i < len && s[i] == ' ') i++;
        if (i < len && s[i] == '=') {
            uint32_t value = 0u;
            i++;
            while (i < len && s[i] == ' ') i++;
            start = i;
            while (i < len && s[i] >= '0' && s[i] <= '9') {
                value = value * 10u + (uint32_t)(s[i++] - '0');
                if (value > 65535u) return false;
            }
            if (i == start) return false;
            while (i < len && s[i] == ' ') i++;
        }
        if (i == len) return true;
        if (s[i++] != ',') return false;
        while (i < len && s[i] == ' ') i++;
    }
}

/* A literal of a property that is a date: all String properties that a Calendar and a DateTimePicker have of their own
 * (RFC-0041 §6.1, §7.1). Which parts a DateTimePicker needs depends on its `parts`, which it looks at itself. NULL: right. */
static const char *sema_date_expected_(const SemaCtx_ *S, const LnvlSchemaProp *prop_meta, const char *s, size_t len)
{
    const char *owner;
    LnvDateTime value;
    LnvDateParts parts = 0u;
    bool day_only;
    if (len == 0u || prop_meta->owner_widget_idx >= S->schema->widget_count) return NULL;
    owner = S->schema->widgets[prop_meta->owner_widget_idx].name;
    day_only = strcmp(owner, "Calendar") == 0;
    if (!day_only && strcmp(owner, "DateTimePicker") != 0) return NULL;
    if (strcmp(prop_meta->name, "today") == 0) day_only = true;
    if (lnv_date_time_parse(s, len, &value, &parts) == LNV_OK && (!day_only || parts == LNV_DATE_PARTS_DATE)) return NULL;
    return day_only ? "expected a day such as \"2026-12-25\"" : "expected a date or time such as \"2026-12-25T14:30\"";
}

static bool sema_compile_bind_intrinsic_(SemaCtx_ *S, LnvlIntrinsicView iv, uint8_t expected_vtype,
                                         const LnvlSchemaProp *prop_meta, const SemaScope_ *scope,
                                         uint32_t *out_bcod_idx)
{
    uint32_t argc = lnvl_intrinsic_arg_count(iv);
    LnvlValueView a0;
    const char *expr = NULL;
    char *expr_owned = NULL;
    size_t expr_len = 0u;
    LnvlBindMode mode = LNVL_BIND_MODE_ONEWAY;
    bool has_fallback = false;
    uint32_t fallback_val = 0u;
    LnvlBindCompileOpts copts;
    LnvlBindProg prog;
    LnvlBindError berr;
    LnvResult br;
    LnvlValueView iv_val = { iv.cst, iv.index };
    LnvlRange span = lnvl_value_range(iv_val);

    if (argc != 1u) {
        sema_diag_(S, "LNVL4001", LNVL_SEMA_DIAG_ERROR, span,
                   "bind expects a string expression or table { expr, mode=..., fallback=... }", NULL);
        return false;
    }
    a0 = lnvl_intrinsic_arg(iv, 0u);
    if (lnvl_value_kind(a0) == LNVL_VAL_STRING) {
        if (!sema_borrow_str_view_(S, a0, &expr, &expr_len, &expr_owned)) {
            sema_diag_(S, "LNVL4001", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(a0),
                       "failed to decode binding expression string", NULL);
            return false;
        }
    } else if (lnvl_value_kind(a0) == LNVL_VAL_TABLE) {
        LnvlTableView tb = lnvl_value_as_table(a0);
        uint32_t cnt = lnvl_table_item_count(tb), i;
        bool got_expr = false;
        for (i = 0u; i < cnt; i++) {
            if (!lnvl_table_item_is_field(tb, i)) {
                LnvlValueView ev = lnvl_table_item_as_value(tb, i);
                if (got_expr || !sema_borrow_str_view_(S, ev, &expr, &expr_len, &expr_owned)) {
                    if (expr_owned != NULL) lnv_free(S->alloc, expr_owned, expr_len + 1u, 1u);
                    sema_diag_(S, "LNVL4001", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(ev),
                               "bind table expects a single positional string expression", NULL);
                    return false;
                }
                got_expr = true;
            } else {
                LnvlFieldView fv = lnvl_table_item_as_field(tb, i);
                bool brk = false;
                LnvlStr key = lnvl_field_key(fv, &brk);
                if (!brk && key.len == 4u && memcmp(key.data, "mode", 4) == 0) {
                    const char *ms = NULL;
                    char *ms_owned = NULL;
                    size_t ml = 0u;
                    bool mok = false;
                    if (sema_borrow_str_view_(S, lnvl_field_value(fv), &ms, &ml, &ms_owned)) {
                        if (ml == 6u && memcmp(ms, "oneway", 6) == 0)       { mode = LNVL_BIND_MODE_ONEWAY; mok = true; }
                        else if (ml == 6u && memcmp(ms, "twoway", 6) == 0)  { mode = LNVL_BIND_MODE_TWOWAY; mok = true; }
                        else if (ml == 7u && memcmp(ms, "onetime", 7) == 0) { mode = LNVL_BIND_MODE_ONETIME; mok = true; }
                        if (ms_owned != NULL) lnv_free(S->alloc, ms_owned, ml + 1u, 1u);
                    }
                    if (!mok) {
                        if (expr_owned != NULL) lnv_free(S->alloc, expr_owned, expr_len + 1u, 1u);
                        sema_diag_(S, "LNVL4001", LNVL_SEMA_DIAG_ERROR, lnvl_field_range(fv),
                                   "invalid bind mode (expected \"oneway\", \"twoway\", or \"onetime\")", NULL);
                        return false;
                    }
                } else if (!brk && key.len == 8u && memcmp(key.data, "fallback", 8) == 0) {
                    bool dummy_bind = false;
                    if (!sema_parse_typed_value_(S, lnvl_field_value(fv), expected_vtype, prop_meta,
                                                 scope, false, &dummy_bind, &fallback_val)) {
                        if (expr_owned != NULL) lnv_free(S->alloc, expr_owned, expr_len + 1u, 1u);
                        return false;
                    }
                    has_fallback = true;
                } else {
                    if (expr_owned != NULL) lnv_free(S->alloc, expr_owned, expr_len + 1u, 1u);
                    sema_diag_(S, "LNVL4001", LNVL_SEMA_DIAG_ERROR, lnvl_field_range(fv),
                               "unknown field in bind table (expected mode or fallback)", NULL);
                    return false;
                }
            }
        }
        if (!got_expr) {
            sema_diag_(S, "LNVL4001", LNVL_SEMA_DIAG_ERROR, span,
                       "bind table is missing positional expression string", NULL);
            return false;
        }
    } else {
        sema_diag_(S, "LNVL4001", LNVL_SEMA_DIAG_ERROR, span,
                   "bind expects a string or table argument", NULL);
        return false;
    }

    memset(&copts, 0, sizeof(copts));
    copts.mode = mode;
    if (scope != NULL) {
        copts.data_context = scope->data_context;
        copts.in_repeat = scope->in_repeat;
        copts.repeat_items_path = scope->repeat_items_path;
        copts.in_component = scope->in_component;
        copts.param_names = scope->param_names;
        copts.param_count = scope->param_count;
    }

    br = lnvl_bind_compile(S->alloc, expr, expr_len, &copts, &prog, &berr);
    if (expr_owned != NULL) lnv_free(S->alloc, expr_owned, expr_len + 1u, 1u);
    if (br != LNV_OK) {
        if (br == LNV_ERR_OUT_OF_MEMORY) S->oom = true;
        sema_diag_(S, berr.code[0] != '\0' ? berr.code : "LNVL4001", LNVL_SEMA_DIAG_ERROR, span,
                   berr.message[0] != '\0' ? berr.message : "binding compilation failed",
                   berr.hint[0] != '\0' ? berr.hint : NULL);
        return false;
    }

    sema_check_model_schema_(S, &prog, expected_vtype, span);

    if (!sema_push_bcod_(S, &prog, mode, has_fallback, fallback_val, out_bcod_idx)) {
        lnvl_bind_prog_destroy(S->alloc, &prog);
        return false;
    }
    lnvl_bind_prog_destroy(S->alloc, &prog);
    return true;
}

/* ==== Unified 20-Type Value & Intrinsic Parser (RFC-0015 §2.4-§2.5) ========================== */

static int32_t sema_find_token_in_scope_(const SemaCtx_ *S, const char *name, size_t len, uint8_t *out_vtype)
{
    uint32_t i;
    if (!S->in_theme_tokens) return sema_find_token_(S, name, len, out_vtype);
    /* Inside Theme.tokens: only earlier tokens of THIS Theme, plus built-in tokens if Theme has a base. */
    for (i = S->doc->theme_token_count; i > S->theme_tok_start; i--) {
        const LnvlSemaThemeToken *tk = &S->doc->theme_tokens[i - 1u];
        if (S->doc->string_lens[tk->name_str] == len
            && memcmp(S->doc->strings[tk->name_str], name, len) == 0) {
            if (out_vtype != NULL) *out_vtype = tk->vtype;
            return (int32_t)(i - 1u);
        }
    }
    if (S->theme_has_base) {
        for (i = 0u; i < S->schema->token_count; i++) {
            if (strlen(S->schema->tokens[i].name) == len
                && memcmp(S->schema->tokens[i].name, name, len) == 0) {
                if (out_vtype != NULL) *out_vtype = S->schema->tokens[i].value_type;
                return (int32_t)i;
            }
        }
    }
    return -1;
}

static bool sema_token_defined_later_(SemaCtx_ *S, const char *name, size_t len)
{
    uint32_t cnt = lnvl_table_item_count(S->theme_tokens_tbl), j;
    for (j = S->theme_tok_cur_idx; j < cnt; j++) {
        LnvlFieldView tfv;
        bool tbrk = false;
        LnvlStr rk;
        if (!lnvl_table_item_is_field(S->theme_tokens_tbl, j)) continue;
        tfv = lnvl_table_item_as_field(S->theme_tokens_tbl, j);
        rk = lnvl_field_key(tfv, &tbrk);
        if (tbrk) {
            char *tk_alloc = NULL;
            size_t tlen = 0u;
            LnvResult ur = lnvl_unescape_string(S->alloc, rk, &tk_alloc, &tlen);
            if (ur == LNV_ERR_OUT_OF_MEMORY) { S->oom = true; return false; }
            if (ur == LNV_OK) {
                bool eq = (tlen == len && memcmp(tk_alloc, name, len) == 0);
                lnv_free(S->alloc, tk_alloc, tlen + 1u, 1u);
                if (eq) return true;
            }
        } else if (rk.len == len && memcmp(rk.data, name, len) == 0) {
            return true;
        }
    }
    return false;
}

static bool sema_is_builtin_token_(const LnvlSchemaTable *sc, const char *name, size_t len)
{
    uint32_t i;
    for (i = 0u; i < sc->token_count; i++) {
        if (strlen(sc->tokens[i].name) == len && memcmp(sc->tokens[i].name, name, len) == 0) return true;
    }
    return false;
}

bool sema_parse_typed_value_(SemaCtx_ *S, LnvlValueView v, uint8_t expected_vtype,
                             const LnvlSchemaProp *prop_meta, const SemaScope_ *scope,
                             bool allow_bind, bool *out_is_bind, uint32_t *out_idx)
{
    LnvlValueKind vk = lnvl_value_kind(v);
    LnvlRange span = lnvl_value_range(v);
    LnvlSemaVal sv;

    *out_is_bind = false;
    *out_idx = 0u;
    memset(&sv, 0, sizeof(sv));

    /* 1. `nil` clears any property (RFC-0015 §2.5). */
    if (vk == LNVL_VAL_NIL) {
        sv.kind = LNVL_VALP_NONE;
        return sema_ctx_push_val_(S, &sv, out_idx);
    }

    /* Built-in NodeRef properties (e.g. MenuItem.submenu) are not supported inline in 1.0 (KI-2176);
       `nil` is still accepted above to clear them. */
    if (expected_vtype == LNVL_VTYPE_NODE) {
        char msg[224];
        if (prop_meta != NULL && prop_meta->owner_widget_idx < S->schema->widget_count) {
            snprintf(msg, sizeof(msg),
                     "property '%.80s' of '%.80s' can only be set in C, or use LnvMenuModel",
                     prop_meta->name, S->schema->widgets[prop_meta->owner_widget_idx].name);
        } else {
            snprintf(msg, sizeof(msg),
                     "NodeRef property can only be set in C, or use LnvMenuModel");
        }
        sema_diag_(S, "LNVL3002", LNVL_SEMA_DIAG_ERROR, span, msg, NULL);
        return false;
    }

    /* 2. Intrinsics (`bind`, `res`, `theme`, `tr`, `cmd`, `param`, `style`) */
    if (vk == LNVL_VAL_INTRINSIC) {
        LnvlIntrinsicView iv = lnvl_value_as_intrinsic(v);
        LnvlIntrinsicKind ik = lnvl_intrinsic_kind(iv);
        if (ik == LNVL_INTRINSIC_BIND) {
            if (!allow_bind) {
                sema_diag_(S, "LNVL4001", LNVL_SEMA_DIAG_ERROR, span,
                           "bind is not allowed in this position", NULL);
                return false;
            }
            if (expected_vtype == LNVL_VTYPE_SHADOWS || expected_vtype == LNVL_VTYPE_FILTERS) {
                sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span, "Shadows and Filters cannot use bind",
                           "use a style class or a state of the theme to change them");
                return false;
            }
            *out_is_bind = true;
            return sema_compile_bind_intrinsic_(S, iv, expected_vtype, prop_meta, scope, out_idx);
        }
        if (ik == LNVL_INTRINSIC_THEME) {
            char *tname = NULL;
            size_t tlen = 0u;
            uint8_t tvt = LNVL_VTYPE_NONE;
            int32_t tidx;
            uint32_t sidx = 0u;
            if (lnvl_intrinsic_arg_count(iv) != 1u
                || !sema_decode_str_view_(S, lnvl_intrinsic_arg(iv, 0u), &tname, &tlen)) {
                sema_diag_(S, "LNVL5004", LNVL_SEMA_DIAG_ERROR, span,
                           "theme expects a single token name string", NULL);
                return false;
            }
            tidx = sema_find_token_in_scope_(S, tname, tlen, &tvt);
            if (tidx < 0) {
                char msg[224];
                if (S->in_theme_tokens && sema_token_defined_later_(S, tname, tlen)) {
                    snprintf(msg, sizeof(msg), "theme token '%.*s' is referenced before it is defined in this Theme",
                             (int)tlen, tname);
                    sema_diag_(S, "LNVL5004", LNVL_SEMA_DIAG_ERROR, span, msg,
                               "define the token earlier in 'tokens' before referencing it");
                } else if (S->in_theme_tokens && !S->theme_has_base
                           && sema_is_builtin_token_(S->schema, tname, tlen)) {
                    snprintf(msg, sizeof(msg), "theme token '%.*s' is a built-in token, but this Theme has no base",
                             (int)tlen, tname);
                    sema_diag_(S, "LNVL5004", LNVL_SEMA_DIAG_ERROR, span, msg,
                               "set base = \"light\", \"dark\", or \"high_contrast\", or define the token earlier in 'tokens'");
                } else {
                    snprintf(msg, sizeof(msg), "unknown theme token '%.*s'", (int)tlen, tname);
                    sema_diag_(S, "LNVL5004", LNVL_SEMA_DIAG_ERROR, span, msg, NULL);
                }
                lnv_free(S->alloc, tname, tlen + 1u, 1u);
                return false;
            }
            /* Color tokens are compatible with Brush properties (solid brush). */
            if (expected_vtype != LNVL_VTYPE_NONE && tvt != expected_vtype
                && !(tvt == LNVL_VTYPE_COLOR && expected_vtype == LNVL_VTYPE_BRUSH)) {
                char msg[224];
                snprintf(msg, sizeof(msg), "theme token '%.*s' has type %s, expected %s",
                         (int)tlen, tname, lnvl_vtype_name(tvt), lnvl_vtype_name(expected_vtype));
                sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span, msg, NULL);
                lnv_free(S->alloc, tname, tlen + 1u, 1u);
                return false;
            }
            if (!sema_intern_(S, tname, tlen, &sidx)) {
                lnv_free(S->alloc, tname, tlen + 1u, 1u);
                return false;
            }
            {
                uint32_t dummy_sym = 0u;
                (void)sema_intern_sym_(S, LNVL_SYM_TOKEN, tname, tlen, tvt, false, &dummy_sym);
            }
            lnv_free(S->alloc, tname, tlen + 1u, 1u);
            sv.kind = LNVL_VALP_THEME_TOKEN;
            sv.u.str_idx = sidx;
            return sema_ctx_push_val_(S, &sv, out_idx);
        }
        if (ik == LNVL_INTRINSIC_RES) {
            char *uri = NULL;
            size_t ulen = 0u;
            char rel[512];
            uint32_t sidx = 0u;
            if (expected_vtype != LNVL_VTYPE_IMAGE && expected_vtype != LNVL_VTYPE_STRING && expected_vtype != LNVL_VTYPE_NONE) {
                char msg[224];
                snprintf(msg, sizeof(msg), "res URI is incompatible with expected type %s", lnvl_vtype_name(expected_vtype));
                sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span, msg, NULL);
                return false;
            }
            if (lnvl_intrinsic_arg_count(iv) != 1u
                || !sema_decode_str_view_(S, lnvl_intrinsic_arg(iv, 0u), &uri, &ulen)) {
                sema_diag_(S, "LNVL5001", LNVL_SEMA_DIAG_ERROR, span, "res expects a single URI string", NULL);
                return false;
            }
            if (!lnvl_sema_validate_res_uri(uri, ulen, rel, sizeof(rel))) {
                char msg[224];
                snprintf(msg, sizeof(msg), "invalid or unsafe resource URI '%.*s'", (int)ulen, uri);
                sema_diag_(S, "LNVL5001", LNVL_SEMA_DIAG_ERROR, span, msg,
                           "use normalized res://path without '..' traversal");
                lnv_free(S->alloc, uri, ulen + 1u, 1u);
                return false;
            }
            if (S->opts != NULL && S->opts->res_resolver != NULL && S->opts->res_resolver->exists != NULL) {
                if (!S->opts->res_resolver->exists(S->opts->res_resolver->user, rel)) {
                    char msg[224];
                    int pu = (ulen > 80u) ? 80 : (int)ulen;
                    snprintf(msg, sizeof(msg), "resource file not found: '%.*s' (%.80s)", pu, uri, rel);
                    sema_diag_(S, "LNVL5003", LNVL_SEMA_DIAG_ERROR, span, msg, NULL);
                    lnv_free(S->alloc, uri, ulen + 1u, 1u);
                    return false;
                }
            }
            if (!sema_add_res_(S, uri, ulen, &sidx)) {
                lnv_free(S->alloc, uri, ulen + 1u, 1u);
                return false;
            }
            lnv_free(S->alloc, uri, ulen + 1u, 1u);
            sv.kind = (expected_vtype == LNVL_VTYPE_STRING) ? LNVL_VALP_STRING : LNVL_VALP_IMAGE;
            sv.u.str_idx = sidx;
            return sema_ctx_push_val_(S, &sv, out_idx);
        }
        if (ik == LNVL_INTRINSIC_TR) {
            uint32_t argc = lnvl_intrinsic_arg_count(iv);
            char *key_s = NULL;
            size_t key_len = 0u;
            uint32_t key_idx = 0u, arg_start, i;
            LnvlSemaTrArg tmp_args[16];
            bool prev_in_tr;
            if (S->in_tr) {
                sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span,
                           "nested tr(...) is not supported inside tr(...) arguments",
                           "pass plain values, param, or bind expressions as tr() arguments instead of another tr()");
                return false;
            }
            if (expected_vtype != LNVL_VTYPE_STRING && expected_vtype != LNVL_VTYPE_NONE) {
                sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span,
                           "tr(...) produces String, incompatible with target property type", NULL);
                return false;
            }
            if (argc < 1u || argc > 17u
                || !sema_decode_str_view_(S, lnvl_intrinsic_arg(iv, 0u), &key_s, &key_len) || key_len == 0u) {
                if (key_s != NULL) lnv_free(S->alloc, key_s, key_len + 1u, 1u);
                sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span,
                           "tr expects a static non-empty key string followed by 0..16 arguments", NULL);
                return false;
            }
            if (!sema_intern_(S, key_s, key_len, &key_idx)) {
                lnv_free(S->alloc, key_s, key_len + 1u, 1u);
                return false;
            }
            lnv_free(S->alloc, key_s, key_len + 1u, 1u);
            prev_in_tr = S->in_tr;
            S->in_tr = true;
            for (i = 1u; i < argc; i++) {
                LnvlValueView av = lnvl_intrinsic_arg(iv, i);
                bool ais_bind = false;
                uint32_t aidx = 0u;
                /* tr() args respect outer allow_bind and forbid nested tr() (KI-1321). */
                if (!sema_parse_typed_value_(S, av, LNVL_VTYPE_NONE, NULL, scope, allow_bind, &ais_bind, &aidx)) {
                    S->in_tr = prev_in_tr;
                    return false;
                }
                tmp_args[i - 1u].is_bind = ais_bind ? 1u : 0u;
                tmp_args[i - 1u].index = aidx;
            }
            S->in_tr = prev_in_tr;
            arg_start = S->doc->tr_arg_count;
            for (i = 0u; i + 1u < argc; i++) {
                if (!sema_push_tr_arg_(S->doc, &tmp_args[i])) { S->oom = true; return false; }
            }
            sv.kind = LNVL_VALP_TR;
            sv.u.tr.key_str = key_idx;
            sv.u.tr.arg_start = arg_start;
            sv.u.tr.arg_count = argc - 1u;
            return sema_ctx_push_val_(S, &sv, out_idx);
        }
        if (ik == LNVL_INTRINSIC_CMD) {
            char *cname = NULL;
            size_t clen = 0u;
            uint32_t sidx = 0u;
            if (expected_vtype != LNVL_VTYPE_COMMAND && expected_vtype != LNVL_VTYPE_NONE) {
                sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span,
                           "cmd \"...\" is only valid for CommandRef properties or events", NULL);
                return false;
            }
            if (lnvl_intrinsic_arg_count(iv) != 1u
                || !sema_decode_str_view_(S, lnvl_intrinsic_arg(iv, 0u), &cname, &clen) || clen == 0u) {
                if (cname != NULL) lnv_free(S->alloc, cname, clen + 1u, 1u);
                sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span, "cmd expects a non-empty command name string", NULL);
                return false;
            }
            if (!sema_intern_(S, cname, clen, &sidx)) {
                lnv_free(S->alloc, cname, clen + 1u, 1u);
                return false;
            }
            lnv_free(S->alloc, cname, clen + 1u, 1u);
            sv.kind = LNVL_VALP_COMMAND;
            sv.u.str_idx = sidx;
            return sema_ctx_push_val_(S, &sv, out_idx);
        }
        if (ik == LNVL_INTRINSIC_PARAM) {
            char *pname = NULL;
            size_t plen = 0u;
            uint32_t i;
            if (scope == NULL || !scope->in_component) {
                sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span,
                           "param \"...\" is only valid inside a Component template", NULL);
                return false;
            }
            if (lnvl_intrinsic_arg_count(iv) != 1u
                || !sema_decode_str_view_(S, lnvl_intrinsic_arg(iv, 0u), &pname, &plen) || plen == 0u) {
                if (pname != NULL) lnv_free(S->alloc, pname, plen + 1u, 1u);
                sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span, "param expects a single parameter name string", NULL);
                return false;
            }
            for (i = 0u; i < scope->param_count; i++) {
                if (strlen(scope->param_names[i]) == plen && memcmp(scope->param_names[i], pname, plen) == 0) {
                    uint8_t pt = scope->param_types != NULL ? scope->param_types[i] : LNVL_VTYPE_NONE;
                    lnv_free(S->alloc, pname, plen + 1u, 1u);
                    if (expected_vtype != LNVL_VTYPE_NONE && pt != LNVL_VTYPE_NONE && pt != expected_vtype
                        && !(pt == LNVL_VTYPE_COLOR && expected_vtype == LNVL_VTYPE_BRUSH)) {
                        char msg[224];
                        snprintf(msg, sizeof(msg), "component param has type %s, expected %s",
                                 lnvl_vtype_name(pt), lnvl_vtype_name(expected_vtype));
                        sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span, msg, NULL);
                        return false;
                    }
                    sv.kind = LNVL_VALP_PARAM;
                    sv.u.param_slot = (uint16_t)i;
                    return sema_ctx_push_val_(S, &sv, out_idx);
                }
            }
            {
                char msg[224];
                snprintf(msg, sizeof(msg), "unknown component parameter '%.*s'", (int)plen, pname);
                sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span, msg, NULL);
            }
            lnv_free(S->alloc, pname, plen + 1u, 1u);
            return false;
        }
        sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span, "unexpected intrinsic in property value", NULL);
        return false;
    }

    /* 3. Dynamic untyped literal (used for `tr()` arguments where expected_vtype == NONE) */
    if (expected_vtype == LNVL_VTYPE_NONE) {
        if (vk == LNVL_VAL_BOOL) {
            sv.kind = LNVL_VALP_BOOL; sv.u.b = lnvl_value_bool(v);
            return sema_ctx_push_val_(S, &sv, out_idx);
        }
        if (vk == LNVL_VAL_NUMBER) {
            int64_t iv = 0; float fv = 0.0f; double dv = 0.0;
            if (sema_read_number_i64_(v, &iv) && iv >= INT32_MIN && iv <= INT32_MAX) {
                sv.kind = LNVL_VALP_INT32; sv.u.i32 = (int32_t)iv;
                return sema_ctx_push_val_(S, &sv, out_idx);
            }
            if (sema_read_number_f32_(v, &fv)) {
                sv.kind = LNVL_VALP_FLOAT; sv.u.f32 = fv;
                return sema_ctx_push_val_(S, &sv, out_idx);
            }
            if (sema_read_number_f64_(v, &dv)) {
                sema_diag_(S, "LNVL3004", LNVL_SEMA_DIAG_ERROR, span, "Float value out of allowed range", NULL);
                return false;
            }
        }
        if (vk == LNVL_VAL_STRING) {
            char *s = NULL; size_t sl = 0u; uint32_t sidx = 0u;
            if (!sema_decode_str_view_(S, v, &s, &sl)) return false;
            if (!sema_intern_(S, s, sl, &sidx)) { lnv_free(S->alloc, s, sl + 1u, 1u); return false; }
            lnv_free(S->alloc, s, sl + 1u, 1u);
            sv.kind = LNVL_VALP_STRING; sv.u.str_idx = sidx;
            return sema_ctx_push_val_(S, &sv, out_idx);
        }
        sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span, "unsupported untyped literal value", NULL);
        return false;
    }

    /* 4. Strictly typed conversion across all LnvValueType kinds (RFC-0015 §2.5) */
    switch (expected_vtype) {
    case LNVL_VTYPE_BOOL:
        if (vk != LNVL_VAL_BOOL) {
            sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span, "expected Bool (true or false)", NULL);
            return false;
        }
        sv.kind = LNVL_VALP_BOOL;
        sv.u.b = lnvl_value_bool(v);
        return sema_ctx_push_val_(S, &sv, out_idx);

    case LNVL_VTYPE_INT32: {
        int64_t iv = 0;
        if (!sema_read_number_i64_(v, &iv)) {
            sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span, "expected integer Int32 literal", NULL);
            return false;
        }
        /* The UI has floats for the limits and for the number that it compares with them: 16777217 is within 16777216. */
        if (iv < INT32_MIN || iv > INT32_MAX
            || (prop_meta != NULL && prop_meta->has_min && (double)iv < prop_meta->min_val && (double)(float)iv < prop_meta->min_val)
            || (prop_meta != NULL && prop_meta->has_max && (double)iv > prop_meta->max_val && (double)(float)iv > prop_meta->max_val)) {
            sema_diag_(S, "LNVL3004", LNVL_SEMA_DIAG_ERROR, span, "Int32 value out of allowed range", NULL);
            return false;
        }
        sv.kind = LNVL_VALP_INT32;
        sv.u.i32 = (int32_t)iv;
        return sema_ctx_push_val_(S, &sv, out_idx);
    }

    case LNVL_VTYPE_FLOAT: {
        double dv = 0.0;
        float fv = 0.0f;
        if (!sema_read_number_f64_(v, &dv)) {
            sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span, "expected finite Float literal", NULL);
            return false;
        }
        if (!sema_f64_to_f32_(dv, &fv)
            || (prop_meta != NULL && prop_meta->has_min && dv < prop_meta->min_val)
            || (prop_meta != NULL && prop_meta->has_max && dv > prop_meta->max_val)) {
            sema_diag_(S, "LNVL3004", LNVL_SEMA_DIAG_ERROR, span, "Float value out of allowed range", NULL);
            return false;
        }
        sv.kind = LNVL_VALP_FLOAT;
        sv.u.f32 = fv;
        return sema_ctx_push_val_(S, &sv, out_idx);
    }

    case LNVL_VTYPE_LENGTH:
        if (!sema_parse_length_val_(S, v, &sv.u.length.value, &sv.u.length.unit)) {
            sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span,
                       "invalid Length literal (expected number or \"24dp\", \"2px\", \"50%\", \"1.5em\", \"fill\", \"2*\", \"wrap\", \"auto\")",
                       NULL);
            return false;
        }
        sv.kind = LNVL_VALP_LENGTH;
        return sema_ctx_push_val_(S, &sv, out_idx);

    case LNVL_VTYPE_COLOR: {
        SemaColor_ color;
        if (!sema_parse_color_val_(S, v, &color)) {
            sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span,
                       "invalid Color literal (expected \"#RRGGBB[AA]\", \"#RGB[A]\", { r, g, b [, a] }, "
                       "\"color(display-p3 r g b)\" or \"oklch(l c h)\", the last two with \" / alpha\" or without)", NULL);
            return false;
        }
        if (color.wide) {
            sv.kind = LNVL_VALP_COLOR_WIDE;
            memcpy(sv.u.wide.rgba, color.rgba, sizeof(sv.u.wide.rgba));
            memcpy(sv.u.wide.lin, color.lin, sizeof(sv.u.wide.lin));
        } else {
            sv.kind = LNVL_VALP_COLOR;
            memcpy(sv.u.rgba, color.rgba, sizeof(sv.u.rgba));
        }
        return sema_ctx_push_val_(S, &sv, out_idx);
    }

    case LNVL_VTYPE_STRING: {
        const char *s = NULL;
        char *s_owned = NULL;
        size_t slen = 0u;
        uint32_t sidx = 0u;
        if (vk != LNVL_VAL_STRING || !sema_borrow_str_view_(S, v, &s, &slen, &s_owned)) {
            sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span, "expected String literal", NULL);
            return false;
        }
        if (slen > LNVL_BIND_MAX_STRING_BYTES) {
            if (s_owned != NULL) lnv_free(S->alloc, s_owned, slen + 1u, 1u);
            sema_diag_(S, "LNVL3004", LNVL_SEMA_DIAG_ERROR, span, "String literal exceeds 64 KiB limit", NULL);
            return false;
        }
        if (prop_meta != NULL && strcmp(prop_meta->name, "fontFeatures") == 0 &&
            !sema_font_features_ok_(s, slen)) {
            if (s_owned != NULL) lnv_free(S->alloc, s_owned, slen + 1u, 1u);
            sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span, "invalid fontFeatures",
                       "expected up to 16 OpenType features such as \"tnum, ss01=2, liga=0\"");
            return false;
        }
        if (prop_meta != NULL) {
            const char *expected = sema_date_expected_(S, prop_meta, s, slen);
            if (expected != NULL) {
                char msg[96];
                if (s_owned != NULL) lnv_free(S->alloc, s_owned, slen + 1u, 1u);
                (void)snprintf(msg, sizeof(msg), "invalid %s", prop_meta->name);
                sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span, msg, expected);
                return false;
            }
        }
        if (!sema_intern_(S, s, slen, &sidx)) {
            if (s_owned != NULL) lnv_free(S->alloc, s_owned, slen + 1u, 1u);
            return false;
        }
        if (s_owned != NULL) lnv_free(S->alloc, s_owned, slen + 1u, 1u);
        sv.kind = LNVL_VALP_STRING;
        sv.u.str_idx = sidx;
        return sema_ctx_push_val_(S, &sv, out_idx);
    }

    case LNVL_VTYPE_ENUM: {
        char *s = NULL;
        size_t slen = 0u;
        uint32_t i, sidx = 0u;
        bool matched = false;
        if (vk != LNVL_VAL_STRING || !sema_decode_str_view_(S, v, &s, &slen)) {
            sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span, "expected Enum string literal", NULL);
            return false;
        }
        if (prop_meta != NULL && prop_meta->enum_names != NULL) {
            for (i = 0u; i < prop_meta->enum_count; i++) {
                if (strlen(prop_meta->enum_names[i]) == slen && memcmp(prop_meta->enum_names[i], s, slen) == 0) {
                    matched = true;
                    break;
                }
            }
            if (!matched) {
                const char *sug = sema_suggest_enum_(prop_meta, s, slen);
                char msg[224], hint[160], repl[96];
                snprintf(msg, sizeof(msg), "unknown enum value '%.*s' for property '%s'",
                         (int)slen, s, prop_meta->name);
                if (sug != NULL) {
                    snprintf(hint, sizeof(hint), "did you mean '%s'?", sug);
                    snprintf(repl, sizeof(repl), "\"%s\"", sug);
                    sema_diag_fix_(S, "LNVL3005", LNVL_SEMA_DIAG_ERROR, span, msg, hint, span, repl);
                } else {
                    sema_diag_(S, "LNVL3005", LNVL_SEMA_DIAG_ERROR, span, msg, NULL);
                }
                lnv_free(S->alloc, s, slen + 1u, 1u);
                return false;
            }
        }
        /* RFC-0015 §4.2: ENUM is stored by value-name string pool index, NOT numeric index! */
        if (!sema_intern_(S, s, slen, &sidx)) { lnv_free(S->alloc, s, slen + 1u, 1u); return false; }
        lnv_free(S->alloc, s, slen + 1u, 1u);
        sv.kind = LNVL_VALP_ENUM;
        sv.u.str_idx = sidx;
        return sema_ctx_push_val_(S, &sv, out_idx);
    }

    case LNVL_VTYPE_FLAGS: {
        uint32_t names[32];
        uint32_t ncnt = 0u;
        uint32_t i;
        if (vk == LNVL_VAL_STRING) {
            char *s = NULL; size_t sl = 0u; uint32_t sidx = 0u;
            bool matched = (prop_meta == NULL || prop_meta->enum_names == NULL);
            if (!sema_decode_str_view_(S, v, &s, &sl)) return false;
            if (!matched) {
                for (i = 0u; i < prop_meta->enum_count; i++) {
                    if (strlen(prop_meta->enum_names[i]) == sl && memcmp(prop_meta->enum_names[i], s, sl) == 0) {
                        matched = true; break;
                    }
                }
            }
            if (!matched) {
                const char *sug = sema_suggest_enum_(prop_meta, s, sl);
                char msg[224], hint[160], repl[96];
                snprintf(msg, sizeof(msg), "unknown flag '%.*s'", (int)sl, s);
                if (sug != NULL) {
                    snprintf(hint, sizeof(hint), "did you mean '%s'?", sug);
                    snprintf(repl, sizeof(repl), "\"%s\"", sug);
                    sema_diag_fix_(S, "LNVL3005", LNVL_SEMA_DIAG_ERROR, span, msg, hint, span, repl);
                } else {
                    sema_diag_(S, "LNVL3005", LNVL_SEMA_DIAG_ERROR, span, msg, NULL);
                }
                lnv_free(S->alloc, s, sl + 1u, 1u);
                return false;
            }
            if (!sema_intern_(S, s, sl, &sidx)) { lnv_free(S->alloc, s, sl + 1u, 1u); return false; }
            lnv_free(S->alloc, s, sl + 1u, 1u);
            names[ncnt++] = sidx;
        } else if (vk == LNVL_VAL_TABLE) {
            LnvlTableView tb = lnvl_value_as_table(v);
            uint32_t cnt = lnvl_table_item_count(tb);
            if (cnt > 32u) {
                sema_diag_(S, "LNVL3004", LNVL_SEMA_DIAG_ERROR, span, "too many flags in list (max 32)", NULL);
                return false;
            }
            for (i = 0u; i < cnt; i++) {
                LnvlValueView fv;
                char *s = NULL; size_t sl = 0u; uint32_t j, sidx = 0u;
                bool matched = (prop_meta == NULL || prop_meta->enum_names == NULL);
                if (lnvl_table_item_is_field(tb, i)) {
                    sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span, "expected list of flag strings", NULL);
                    return false;
                }
                fv = lnvl_table_item_as_value(tb, i);
                if (lnvl_value_kind(fv) != LNVL_VAL_STRING || !sema_decode_str_view_(S, fv, &s, &sl)) {
                    sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(fv), "expected flag string", NULL);
                    return false;
                }
                if (!matched) {
                    for (j = 0u; j < prop_meta->enum_count; j++) {
                        if (strlen(prop_meta->enum_names[j]) == sl && memcmp(prop_meta->enum_names[j], s, sl) == 0) {
                            matched = true; break;
                        }
                    }
                }
                if (!matched) {
                    const char *sug = sema_suggest_enum_(prop_meta, s, sl);
                    char msg[224], hint[160], repl[96];
                    snprintf(msg, sizeof(msg), "unknown flag '%.*s'", (int)sl, s);
                    if (sug != NULL) {
                        snprintf(hint, sizeof(hint), "did you mean '%s'?", sug);
                        snprintf(repl, sizeof(repl), "\"%s\"", sug);
                        sema_diag_fix_(S, "LNVL3005", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(fv), msg, hint,
                                       lnvl_value_range(fv), repl);
                    } else {
                        sema_diag_(S, "LNVL3005", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(fv), msg, NULL);
                    }
                    lnv_free(S->alloc, s, sl + 1u, 1u);
                    return false;
                }
                if (!sema_intern_(S, s, sl, &sidx)) { lnv_free(S->alloc, s, sl + 1u, 1u); return false; }
                lnv_free(S->alloc, s, sl + 1u, 1u);
                names[ncnt++] = sidx;
            }
        } else {
            sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span, "expected flag string or string list", NULL);
            return false;
        }
        /* RFC-0015 §4.2: FLAGS are stored as list of value-name string pool indices! */
        sv.kind = LNVL_VALP_FLAGS;
        sv.u.list.start = S->doc->u32_count;
        sv.u.list.count = ncnt;
        for (i = 0u; i < ncnt; i++) {
            uint32_t dummy = 0u;
            if (!sema_push_u32_(S->doc, names[i], &dummy)) { S->oom = true; return false; }
        }
        return sema_ctx_push_val_(S, &sv, out_idx);
    }

    case LNVL_VTYPE_THICKNESS:
        if (!sema_parse_quad_(v, false, sv.u.quad)) {
            sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span,
                       "invalid Thickness literal (expected number, { h, v }, { l, t, r, b }, or { left=..., top=... })", NULL);
            return false;
        }
        sv.kind = LNVL_VALP_THICKNESS;
        return sema_ctx_push_val_(S, &sv, out_idx);

    case LNVL_VTYPE_CORNER_RADII:
        if (!sema_parse_quad_(v, true, sv.u.quad)) {
            sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span,
                       "invalid CornerRadii literal (expected non-negative number, 4-tuple, or { topLeft=... })", NULL);
            return false;
        }
        sv.kind = LNVL_VALP_CORNER_RADII;
        return sema_ctx_push_val_(S, &sv, out_idx);

    case LNVL_VTYPE_SIZE:
    case LNVL_VTYPE_POINT:
        if (!sema_parse_vec2_(v, expected_vtype == LNVL_VTYPE_SIZE, sv.u.vec2)) {
            sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span, "invalid Size/Point literal", NULL);
            return false;
        }
        sv.kind = (expected_vtype == LNVL_VTYPE_SIZE) ? LNVL_VALP_SIZE : LNVL_VALP_POINT;
        return sema_ctx_push_val_(S, &sv, out_idx);

    case LNVL_VTYPE_TRANSFORM:
        if (!sema_parse_transform_(v, sv.u.mat6)) {
            sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span,
                       "invalid Transform2D literal (expected { translate=..., scale=..., rotate=... } or 6-float affine)", NULL);
            return false;
        }
        sv.kind = LNVL_VALP_TRANSFORM;
        return sema_ctx_push_val_(S, &sv, out_idx);

    case LNVL_VTYPE_IMAGE:
        sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span, "ImageRef property expects res \"res://...\" or nil", NULL);
        return false;

    case LNVL_VTYPE_BRUSH: {
        bool diagnosed = false;
        if (!sema_parse_brush_(S, v, &sv, &diagnosed)) {
            if (!diagnosed) {
                sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span,
                           "invalid Brush literal (expected Color or linear/radial gradient table with 2..64 stops)", NULL);
            }
            return false;
        }
        return sema_ctx_push_val_(S, &sv, out_idx);
    }

    case LNVL_VTYPE_DURATION:
        if (!sema_parse_duration_val_(S, v, &sv.u.duration_ns)) {
            sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span,
                       "invalid Duration literal (expected non-negative ms number or \"150ms\" / \"0.15s\")", NULL);
            return false;
        }
        sv.kind = LNVL_VALP_DURATION;
        return sema_ctx_push_val_(S, &sv, out_idx);

    case LNVL_VTYPE_EASING:
        if (!sema_parse_easing_val_(S, v, &sv.u.easing.ease_kind, &sv.u.easing.step_jump,
                                    &sv.u.easing.step_count, sv.u.easing.bezier)) {
            sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span,
                       "invalid Easing literal (expected preset name, { cubicBezier={...} }, or { steps=n, jump=... })", NULL);
            return false;
        }
        sv.kind = LNVL_VALP_EASING;
        return sema_ctx_push_val_(S, &sv, out_idx);

    case LNVL_VTYPE_NODE:
        /* Rejected above (KI-2176) before intrinsics and literals. */
        return false;

    case LNVL_VTYPE_COMMAND:
        sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span, "CommandRef property expects cmd \"...\" or nil", NULL);
        return false;

    case LNVL_VTYPE_TRACKS: {
        bool diagnosed = false;
        if (!sema_parse_tracks_(S, v, &sv, &diagnosed)) {
            if (!diagnosed) {
                sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span,
                           "invalid Tracks literal (expected list of <= 256 lengths or { size=..., min=..., max=..., group=... })", NULL);
            }
            return false;
        }
        return sema_ctx_push_val_(S, &sv, out_idx);
    }

    case LNVL_VTYPE_SHADOWS:
    case LNVL_VTYPE_FILTERS:
        if (!sema_parse_effects_(S, v, expected_vtype == LNVL_VTYPE_FILTERS, &sv)) return false;   /* has said why */
        return sema_ctx_push_val_(S, &sv, out_idx);

    default:
        sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, span, "unsupported property value type", NULL);
        return false;
    }
}

/* ==== Selector Parser & StyleSheet / Theme / Inline Style Analysis =========================== */

static bool sema_parse_selector_(const char *sel, size_t len,
                                 const char **out_w, size_t *out_wlen,
                                 const char **out_c, size_t *out_clen,
                                 uint32_t *out_state_mask)
{
    static const struct { const char *n; uint32_t bit; } K_STATES[] = {
        { "hover",        0x01u },
        { "pressed",      0x02u },
        { "focused",      0x04u },
        { "focusVisible", 0x08u },
        { "disabled",     0x10u },
        { "checked",      0x20u },
        { "selected",     0x40u },
        { "invalid",      0x80u },
        { "dropTarget",   0x100u },
        { "dragged",      0x200u },
    };
    size_t i = 0u;
    *out_w = NULL; *out_wlen = 0u;
    *out_c = NULL; *out_clen = 0u;
    *out_state_mask = 0u;
    if (len == 0u) return false;

    /* Optional WidgetName */
    if (sel[i] != '.' && sel[i] != ':') {
        size_t st = i;
        while (i < len && sel[i] != '.' && sel[i] != ':') i++;
        if (i == st) return false;
        *out_w = sel + st;
        *out_wlen = i - st;
    }
    /* Optional .styleClass */
    if (i < len && sel[i] == '.') {
        size_t st;
        i++;
        st = i;
        while (i < len && sel[i] != '.' && sel[i] != ':') i++;
        if (i == st) return false;
        *out_c = sel + st;
        *out_clen = i - st;
    }
    /* Optional :state1[:state2...] */
    while (i < len && sel[i] == ':') {
        size_t st, slen, k;
        bool matched = false;
        i++;
        st = i;
        while (i < len && sel[i] != ':') i++;
        slen = i - st;
        if (slen == 0u) return false;
        for (k = 0u; k < sizeof(K_STATES) / sizeof(K_STATES[0]); k++) {
            if (strlen(K_STATES[k].n) == slen && memcmp(K_STATES[k].n, sel + st, slen) == 0) {
                *out_state_mask |= K_STATES[k].bit;
                matched = true;
                break;
            }
        }
        if (!matched) return false;
    }
    return i == len;
}

static bool sema_push_style_setter_(LnvlSemaDoc *doc, const LnvlSemaStyleSetter *s)
{
    if (doc->style_setter_count == doc->style_setter_cap) {
        uint32_t nc = doc->style_setter_cap == 0u ? 16u : doc->style_setter_cap * 2u;
        LnvlSemaStyleSetter *nb = (LnvlSemaStyleSetter *)lnv_realloc(
            doc->alloc, doc->style_setters,
            (size_t)doc->style_setter_cap * sizeof(LnvlSemaStyleSetter),
            (size_t)nc * sizeof(LnvlSemaStyleSetter), LNV_ALIGNOF(LnvlSemaStyleSetter));
        if (nb == NULL) return false;
        doc->style_setters = nb;
        doc->style_setter_cap = nc;
    }
    doc->style_setters[doc->style_setter_count++] = *s;
    return true;
}

static bool sema_push_style_trans_(LnvlSemaDoc *doc, const LnvlSemaTransition *t)
{
    if (doc->style_transition_count == doc->style_transition_cap) {
        uint32_t nc = doc->style_transition_cap == 0u ? 8u : doc->style_transition_cap * 2u;
        LnvlSemaTransition *nb = (LnvlSemaTransition *)lnv_realloc(
            doc->alloc, doc->style_transitions,
            (size_t)doc->style_transition_cap * sizeof(LnvlSemaTransition),
            (size_t)nc * sizeof(LnvlSemaTransition), LNV_ALIGNOF(LnvlSemaTransition));
        if (nb == NULL) return false;
        doc->style_transitions = nb;
        doc->style_transition_cap = nc;
    }
    doc->style_transitions[doc->style_transition_count++] = *t;
    return true;
}

static bool sema_push_style_rule_(LnvlSemaDoc *doc, const LnvlSemaStyleRule *r)
{
    if (doc->style_rule_count == doc->style_rule_cap) {
        uint32_t nc = doc->style_rule_cap == 0u ? 8u : doc->style_rule_cap * 2u;
        LnvlSemaStyleRule *nb = (LnvlSemaStyleRule *)lnv_realloc(
            doc->alloc, doc->style_rules,
            (size_t)doc->style_rule_cap * sizeof(LnvlSemaStyleRule),
            (size_t)nc * sizeof(LnvlSemaStyleRule), LNV_ALIGNOF(LnvlSemaStyleRule));
        if (nb == NULL) return false;
        doc->style_rules = nb;
        doc->style_rule_cap = nc;
    }
    doc->style_rules[doc->style_rule_count++] = *r;
    return true;
}

static bool sema_push_theme_token_(LnvlSemaDoc *doc, const LnvlSemaThemeToken *tk)
{
    if (doc->theme_token_count == doc->theme_token_cap) {
        uint32_t nc = doc->theme_token_cap == 0u ? 16u : doc->theme_token_cap * 2u;
        LnvlSemaThemeToken *nb = (LnvlSemaThemeToken *)lnv_realloc(
            doc->alloc, doc->theme_tokens,
            (size_t)doc->theme_token_cap * sizeof(LnvlSemaThemeToken),
            (size_t)nc * sizeof(LnvlSemaThemeToken), LNV_ALIGNOF(LnvlSemaThemeToken));
        if (nb == NULL) return false;
        doc->theme_tokens = nb;
        doc->theme_token_cap = nc;
    }
    doc->theme_tokens[doc->theme_token_count++] = *tk;
    return true;
}

static bool sema_push_style_block_(LnvlSemaDoc *doc, const LnvlSemaStyleBlock *sb, uint32_t *out_idx)
{
    if (doc->style_count == doc->style_cap) {
        uint32_t nc = doc->style_cap == 0u ? 8u : doc->style_cap * 2u;
        LnvlSemaStyleBlock *nb = (LnvlSemaStyleBlock *)lnv_realloc(
            doc->alloc, doc->styles,
            (size_t)doc->style_cap * sizeof(LnvlSemaStyleBlock),
            (size_t)nc * sizeof(LnvlSemaStyleBlock), LNV_ALIGNOF(LnvlSemaStyleBlock));
        if (nb == NULL) return false;
        doc->styles = nb;
        doc->style_cap = nc;
    }
    *out_idx = doc->style_count;
    doc->styles[doc->style_count++] = *sb;
    return true;
}

static bool sema_parse_rule_body_(SemaCtx_ *S, LnvlTableView body, int32_t widget_idx,
                                  const SemaScope_ *scope, LnvlSemaStyleRule *io_rule,
                                  bool skip_state_subrules)
{
    uint32_t cnt = lnvl_table_item_count(body), i;
    io_rule->setter_start = S->doc->style_setter_count;
    io_rule->trans_start = S->doc->style_transition_count;

    for (i = 0u; i < cnt; i++) {
        LnvlFieldView fv;
        bool brk = false;
        LnvlStr raw_key;
        char *key_alloc = NULL;
        size_t key_len = 0u;
        const char *kptr;

        if (!lnvl_table_item_is_field(body, i)) {
            sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(lnvl_table_item_as_value(body, i)),
                       "style rule body expects property = value fields", NULL);
            continue;
        }
        fv = lnvl_table_item_as_field(body, i);
        raw_key = lnvl_field_key(fv, &brk);
        if (brk) {
            LnvResult ur = lnvl_unescape_string(S->alloc, raw_key, &key_alloc, &key_len);
            if (ur != LNV_OK) {
                if (ur == LNV_ERR_OUT_OF_MEMORY) { S->oom = true; return false; }
                continue;
            }
            kptr = key_alloc;
            if (skip_state_subrules && key_len > 0u && kptr[0] == ':') {
                lnv_free(S->alloc, key_alloc, key_len + 1u, 1u);
                continue;
            }
        } else {
            kptr = raw_key.data;
            key_len = raw_key.len;
        }

        if (key_len == 10u && memcmp(kptr, "transition", 10) == 0) {
            LnvlValueView tv = lnvl_field_value(fv);
            LnvlSemaTransition tr;
            memset(&tr, 0, sizeof(tr));
            tr.sym_prop = UINT32_MAX;
            tr.ease_kind = LNVL_EASE_STANDARD;
            if (lnvl_value_kind(tv) != LNVL_VAL_TABLE) {
                sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(tv),
                           "transition expects table { duration = ..., easing = ... }", NULL);
            } else {
                LnvlTableView ttb = lnvl_value_as_table(tv);
                uint32_t tcnt = lnvl_table_item_count(ttb), j;
                bool ok = true;
                for (j = 0u; j < tcnt; j++) {
                    LnvlFieldView tfv;
                    bool tbrk = false;
                    LnvlStr tk;
                    if (!lnvl_table_item_is_field(ttb, j)) { ok = false; break; }
                    tfv = lnvl_table_item_as_field(ttb, j);
                    tk = lnvl_field_key(tfv, &tbrk);
                    if (!tbrk && tk.len == 8u && memcmp(tk.data, "duration", 8) == 0) {
                        if (!sema_parse_duration_val_(S, lnvl_field_value(tfv), &tr.duration_ns)) ok = false;
                    } else if (!tbrk && tk.len == 6u && memcmp(tk.data, "easing", 6) == 0) {
                        if (!sema_parse_easing_val_(S, lnvl_field_value(tfv), &tr.ease_kind,
                                                    &tr.step_jump, &tr.step_count, tr.bezier)) ok = false;
                    } else {
                        ok = false;
                    }
                }
                if (!ok) {
                    sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(tv),
                               "invalid transition specification", NULL);
                } else if (!sema_push_style_trans_(S->doc, &tr)) {
                    S->oom = true;
                    if (key_alloc != NULL) lnv_free(S->alloc, key_alloc, key_len + 1u, 1u);
                    return false;
                }
            }
            if (key_alloc != NULL) lnv_free(S->alloc, key_alloc, key_len + 1u, 1u);
            continue;
        }

        {
            int32_t pidx = -1;
            if (brk) {
                pidx = sema_find_attached_prop_(S->schema, kptr, key_len);
            } else if (widget_idx >= 0) {
                pidx = sema_find_prop_for_widget_(S->schema, widget_idx, kptr, key_len);
            } else {
                /* Wildcard rule (e.g. `.primary`): any property that is not attached. */
                const LnvlSchemaProp *p = lnvl_schema_find_prop_any(S->schema, kptr, key_len);
                if (p != NULL && (p->flags & LNVL_PROP_FLAG_ATTACHED) == 0u) pidx = (int32_t)(p - S->schema->props);
            }
            if (pidx < 0) {
                const char *sug = sema_suggest_prop_(S->schema, widget_idx >= 0 ? widget_idx : 0, kptr, key_len);
                char msg[224], hint[160];
                snprintf(msg, sizeof(msg), "unknown style property '%.*s'", (int)key_len, kptr);
                if (sug != NULL) {
                    snprintf(hint, sizeof(hint), "did you mean '%s'?", sug);
                    sema_diag_fix_(S, "LNVL3002", LNVL_SEMA_DIAG_ERROR, lnvl_field_range(fv), msg, hint,
                                   lnvl_range_make_(lnvl_field_range(fv).offset, (uint32_t)raw_key.len), sug);
                } else {
                    sema_diag_(S, "LNVL3002", LNVL_SEMA_DIAG_ERROR, lnvl_field_range(fv), msg, NULL);
                }
            } else if (!sema_refuse_c_only_(S, &S->schema->props[pidx], lnvl_field_range(fv))) {
                const LnvlSchemaProp *pm = &S->schema->props[pidx];
                LnvlValueView fval = lnvl_field_value(fv);
                bool is_bind = false;
                uint32_t vidx = 0u;
                uint32_t psym = 0u;
                if (lnvl_value_kind(fval) == LNVL_VAL_NIL) {
                    sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(fval),
                               "style rule setter cannot be nil",
                               "omit the property from the style rule, or set it to nil directly on the widget");
                } else if (sema_parse_typed_value_(S, fval, pm->value_type, pm, scope,
                                            false, &is_bind, &vidx)) {
                    if (!sema_intern_sym_(S, LNVL_SYM_PROP, pm->name, strlen(pm->name),
                                          pm->value_type, (pm->flags & LNVL_PROP_FLAG_ATTACHED) != 0u, &psym)) {
                        if (key_alloc != NULL) lnv_free(S->alloc, key_alloc, key_len + 1u, 1u);
                        return false;
                    }
                    {
                        LnvlSemaStyleSetter ss = { psym, vidx };
                        if (!sema_push_style_setter_(S->doc, &ss)) {
                            S->oom = true;
                            if (key_alloc != NULL) lnv_free(S->alloc, key_alloc, key_len + 1u, 1u);
                            return false;
                        }
                    }
                }
            }
        }
        if (key_alloc != NULL) lnv_free(S->alloc, key_alloc, key_len + 1u, 1u);
    }

    io_rule->setter_count = S->doc->style_setter_count - io_rule->setter_start;
    io_rule->trans_count = S->doc->style_transition_count - io_rule->trans_start;
    return true;
}

bool sema_parse_inline_style_table_(SemaCtx_ *S, LnvlTableView tbl, int32_t widget_idx,
                                    const SemaScope_ *scope, uint32_t *out_style_idx)
{
    LnvlSemaStyleBlock sb;
    LnvlSemaStyleRule rule;
    uint32_t cnt = lnvl_table_item_count(tbl), i;
    memset(&sb, 0, sizeof(sb));
    memset(&rule, 0, sizeof(rule));
    sb.rule_start = S->doc->style_rule_count;
    if (!sema_parse_rule_body_(S, tbl, widget_idx, scope, &rule, true)) return false;
    if (!sema_push_style_rule_(S->doc, &rule)) { S->oom = true; return false; }

    /* Pass 2: optional bracketed state sub-rules such as [":hover"] = { ... }. */
    for (i = 0u; i < cnt; i++) {
        LnvlFieldView fv;
        bool brk = false;
        LnvlStr raw_key;
        char *key_alloc = NULL;
        size_t key_len = 0u;
        const char *wp = NULL, *cp = NULL;
        size_t wl = 0u, cl = 0u;
        uint32_t smask = 0u;
        LnvlValueView body_v;
        LnvlSemaStyleRule sub_rule;
        if (!lnvl_table_item_is_field(tbl, i)) continue;
        fv = lnvl_table_item_as_field(tbl, i);
        raw_key = lnvl_field_key(fv, &brk);
        if (!brk) continue;
        {
            LnvResult ur = lnvl_unescape_string(S->alloc, raw_key, &key_alloc, &key_len);
            if (ur != LNV_OK) {
                if (ur == LNV_ERR_OUT_OF_MEMORY) { S->oom = true; return false; }
                continue;
            }
        }
        if (key_len == 0u || key_alloc[0] != ':') {
            lnv_free(S->alloc, key_alloc, key_len + 1u, 1u);
            continue;
        }
        if (!sema_parse_selector_(key_alloc, key_len, &wp, &wl, &cp, &cl, &smask) ||
            wp != NULL || cp != NULL || smask == 0u) {
            char msg[224];
            snprintf(msg, sizeof(msg), "invalid inline style state selector '%.*s'", (int)key_len, key_alloc);
            sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, lnvl_field_range(fv), msg,
                       "expected state selector such as ':hover', ':pressed', ':focused', ':disabled'");
            lnv_free(S->alloc, key_alloc, key_len + 1u, 1u);
            continue;
        }
        lnv_free(S->alloc, key_alloc, key_len + 1u, 1u);
        body_v = lnvl_field_value(fv);
        if (lnvl_value_kind(body_v) == LNVL_VAL_INTRINSIC &&
            lnvl_intrinsic_kind(lnvl_value_as_intrinsic(body_v)) == LNVL_INTRINSIC_STYLE &&
            lnvl_intrinsic_arg_count(lnvl_value_as_intrinsic(body_v)) == 1u) {
            body_v = lnvl_intrinsic_arg(lnvl_value_as_intrinsic(body_v), 0u);
        }
        if (lnvl_value_kind(body_v) != LNVL_VAL_TABLE) {
            sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(body_v),
                       "inline style state rule expects a property table { ... }", NULL);
            continue;
        }
        memset(&sub_rule, 0, sizeof(sub_rule));
        sub_rule.state_mask = smask;
        if (!sema_parse_rule_body_(S, lnvl_value_as_table(body_v), widget_idx, scope, &sub_rule, false)) {
            return false;
        }
        if (!sema_push_style_rule_(S->doc, &sub_rule)) { S->oom = true; return false; }
    }

    sb.rule_count = S->doc->style_rule_count - sb.rule_start;
    if (!sema_push_style_block_(S->doc, &sb, out_style_idx)) { S->oom = true; return false; }
    return true;
}

bool sema_parse_style_block_(SemaCtx_ *S, LnvlNodeView node, bool is_theme,
                             const SemaScope_ *scope, uint32_t *out_style_idx)
{
    LnvlSemaStyleBlock sb;
    uint32_t fcnt = lnvl_node_field_count(node), i;
    LnvlValueView tokens_val, rules_val;
    bool has_tokens = false, has_rules = false;

    memset(&sb, 0, sizeof(sb));
    memset(&tokens_val, 0, sizeof(tokens_val));
    memset(&rules_val, 0, sizeof(rules_val));
    sb.is_theme = is_theme ? 1u : 0u;
    sb.token_start = S->doc->theme_token_count;

    if (lnvl_node_child_count(node) > 0u) {
        sema_diag_(S, "LNVL3007", LNVL_SEMA_DIAG_ERROR, lnvl_node_range(node),
                   is_theme ? "Theme cannot contain child nodes" : "StyleSheet cannot contain child nodes", NULL);
    }

    /* Pass 1a: collect name, base, tokens table, and rules table (order-independent so base is known for tokens). */
    for (i = 0u; i < fcnt; i++) {
        LnvlFieldView fv = lnvl_node_field(node, i);
        bool brk = false;
        LnvlStr key = lnvl_field_key(fv, &brk);
        if (brk) {
            sema_diag_(S, "LNVL3002", LNVL_SEMA_DIAG_ERROR, lnvl_field_range(fv),
                       "unexpected bracketed field on Theme/StyleSheet", NULL);
            continue;
        }
        if (is_theme && key.len == 4u && memcmp(key.data, "name", 4) == 0) {
            char *ns = NULL; size_t nl = 0u;
            if (!sema_decode_str_view_(S, lnvl_field_value(fv), &ns, &nl) || nl == 0u) {
                if (ns != NULL) lnv_free(S->alloc, ns, nl + 1u, 1u);
                sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, lnvl_field_range(fv), "Theme.name expects non-empty String", NULL);
            } else {
                (void)sema_intern_(S, ns, nl, &sb.name_str);
                lnv_free(S->alloc, ns, nl + 1u, 1u);
            }
        } else if (is_theme && key.len == 4u && memcmp(key.data, "base", 4) == 0) {
            LnvlValueView bv = lnvl_field_value(fv);
            if (lnvl_value_kind(bv) != LNVL_VAL_NIL) {
                char *bs = NULL; size_t bl = 0u;
                bool ok = false;
                if (sema_decode_str_view_(S, bv, &bs, &bl)) {
                    if ((bl == 5u && memcmp(bs, "light", 5) == 0)
                        || (bl == 4u && memcmp(bs, "dark", 4) == 0)
                        || (bl == 13u && memcmp(bs, "high_contrast", 13) == 0)) {
                        (void)sema_intern_(S, bs, bl, &sb.base_str);
                        ok = true;
                    }
                    lnv_free(S->alloc, bs, bl + 1u, 1u);
                }
                if (!ok) {
                    sema_diag_(S, "LNVL3005", LNVL_SEMA_DIAG_ERROR, lnvl_field_range(fv),
                               "Theme.base must be \"light\", \"dark\", \"high_contrast\", or nil", NULL);
                }
            }
        } else if (is_theme && key.len == 6u && memcmp(key.data, "tokens", 6) == 0) {
            tokens_val = lnvl_field_value(fv);
            has_tokens = true;
        } else if (key.len == 5u && memcmp(key.data, "rules", 5) == 0) {
            rules_val = lnvl_field_value(fv);
            has_rules = true;
        } else {
            char msg[224];
            snprintf(msg, sizeof(msg), "unknown field '%.*s' on %s",
                     (int)key.len, key.data, is_theme ? "Theme" : "StyleSheet");
            sema_diag_(S, "LNVL3002", LNVL_SEMA_DIAG_ERROR, lnvl_field_range(fv), msg, NULL);
        }
    }

    /* Pass 1b: parse Theme.tokens in declaration order so later tokens and rules can reference earlier ones. */
    if (is_theme && has_tokens) {
        if (lnvl_value_kind(tokens_val) != LNVL_VAL_TABLE) {
            sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(tokens_val), "Theme.tokens expects a table", NULL);
        } else {
            LnvlTableView ttb = lnvl_value_as_table(tokens_val);
            uint32_t tcnt = lnvl_table_item_count(ttb), j;
            S->in_theme_tokens = true;
            S->theme_has_base = (sb.base_str != 0u);
            S->theme_tok_start = sb.token_start;
            S->theme_tokens_tbl = ttb;
            for (j = 0u; j < tcnt; j++) {
                LnvlFieldView tfv;
                LnvlValueView val_v;
                bool tbrk = false;
                LnvlStr rk;
                char *tk_alloc = NULL;
                const char *tptr;
                size_t tlen = 0u;
                uint8_t tvt = LNVL_VTYPE_NONE;
                bool is_bind = false;
                uint32_t vidx = 0u, nidx = 0u;
                S->theme_tok_cur_idx = j;
                if (!lnvl_table_item_is_field(ttb, j)) {
                    sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(tokens_val), "Theme.tokens expects key = value", NULL);
                    continue;
                }
                tfv = lnvl_table_item_as_field(ttb, j);
                val_v = lnvl_field_value(tfv);
                if (lnvl_value_kind(val_v) == LNVL_VAL_NIL) {
                    sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(val_v),
                               "theme token value cannot be nil",
                               "provide a concrete value or remove this token entry");
                    continue;
                }
                rk = lnvl_field_key(tfv, &tbrk);
                if (tbrk) {
                    LnvResult ur = lnvl_unescape_string(S->alloc, rk, &tk_alloc, &tlen);
                    if (ur != LNV_OK) {
                        if (ur == LNV_ERR_OUT_OF_MEMORY) {
                            S->in_theme_tokens = false;
                            S->oom = true;
                            return false;
                        }
                        continue;
                    }
                    tptr = tk_alloc;
                } else {
                    tptr = rk.data;
                    tlen = rk.len;
                }
                if (sema_find_token_(S, tptr, tlen, &tvt) < 0) {
                    /* New custom token: infer type from literal or from a referenced earlier/base token. */
                    SemaColor_ dummy_color;
                    float dummy_f = 0.0f; uint8_t dummy_u = 0u;
                    if (lnvl_value_kind(val_v) == LNVL_VAL_INTRINSIC) {
                        LnvlIntrinsicView iv = lnvl_value_as_intrinsic(val_v);
                        if (lnvl_intrinsic_kind(iv) == LNVL_INTRINSIC_THEME && lnvl_intrinsic_arg_count(iv) == 1u) {
                            char *ref = NULL; size_t rlen = 0u;
                            if (sema_decode_str_view_(S, lnvl_intrinsic_arg(iv, 0u), &ref, &rlen)) {
                                (void)sema_find_token_in_scope_(S, ref, rlen, &tvt);
                                lnv_free(S->alloc, ref, rlen + 1u, 1u);
                            }
                        }
                    } else if (sema_parse_color_val_(S, val_v, &dummy_color)) tvt = LNVL_VTYPE_COLOR;
                    else if (lnvl_value_kind(val_v) == LNVL_VAL_BOOL) tvt = LNVL_VTYPE_BOOL;
                    else if (sema_parse_length_val_(S, val_v, &dummy_f, &dummy_u)) tvt = LNVL_VTYPE_LENGTH;
                    else if (lnvl_value_kind(val_v) == LNVL_VAL_STRING) tvt = LNVL_VTYPE_STRING;
                    else tvt = sema_guess_effects_(val_v);
                }
                if (sema_parse_typed_value_(S, val_v, tvt, NULL, scope, false, &is_bind, &vidx)
                    && sema_intern_(S, tptr, tlen, &nidx)) {
                    LnvlSemaThemeToken tk = { nidx, tvt, vidx };
                    if (!sema_push_theme_token_(S->doc, &tk)) {
                        S->in_theme_tokens = false;
                        S->oom = true;
                        if (tk_alloc != NULL) lnv_free(S->alloc, tk_alloc, tlen + 1u, 1u);
                        return false;
                    }
                }
                if (tk_alloc != NULL) lnv_free(S->alloc, tk_alloc, tlen + 1u, 1u);
            }
            S->in_theme_tokens = false;
        }
    }
    sb.token_count = S->doc->theme_token_count - sb.token_start;

    /* Pass 2: parse style rules */
    sb.rule_start = S->doc->style_rule_count;
    if (has_rules) {
        if (lnvl_value_kind(rules_val) != LNVL_VAL_TABLE) {
            sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(rules_val), "rules expects a table", NULL);
        } else {
            LnvlTableView rtb = lnvl_value_as_table(rules_val);
            uint32_t rcnt = lnvl_table_item_count(rtb), j;
            for (j = 0u; j < rcnt; j++) {
                LnvlFieldView rfv;
                bool rbrk = false;
                LnvlStr rkey;
                char *sel_alloc = NULL;
                const char *sel_p;
                size_t sel_l = 0u;
                const char *wp = NULL, *cp = NULL;
                size_t wl = 0u, cl = 0u;
                uint32_t smask = 0u;
                int32_t widx = -1;
                LnvlValueView body_v;
                LnvlSemaStyleRule rule;

                if (!lnvl_table_item_is_field(rtb, j)) {
                    sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(rules_val),
                               "rules table expects [\"Selector\"] = { ... } entries", NULL);
                    continue;
                }
                rfv = lnvl_table_item_as_field(rtb, j);
                rkey = lnvl_field_key(rfv, &rbrk);
                if (rbrk) {
                    LnvResult ur = lnvl_unescape_string(S->alloc, rkey, &sel_alloc, &sel_l);
                    if (ur != LNV_OK) {
                        if (ur == LNV_ERR_OUT_OF_MEMORY) { S->oom = true; return false; }
                        continue;
                    }
                    sel_p = sel_alloc;
                } else {
                    sel_p = rkey.data;
                    sel_l = rkey.len;
                }
                if (!sema_parse_selector_(sel_p, sel_l, &wp, &wl, &cp, &cl, &smask)) {
                    char msg[224];
                    snprintf(msg, sizeof(msg), "invalid style selector '%.*s'", (int)sel_l, sel_p);
                    sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, lnvl_field_range(rfv), msg,
                               "expected [WidgetName][.styleClass][:hover|:pressed|:focused|:disabled|:checked|:selected|:invalid]");
                    if (sel_alloc != NULL) lnv_free(S->alloc, sel_alloc, sel_l + 1u, 1u);
                    continue;
                }
                memset(&rule, 0, sizeof(rule));
                rule.state_mask = smask;
                if (wp != NULL) {
                    widx = sema_find_widget_(S->schema, wp, wl);
                    if (widx < 0) {
                        char msg[224];
                        snprintf(msg, sizeof(msg), "unknown widget '%.*s' in style selector", (int)wl, wp);
                        sema_unknown_widget_(S, lnvl_field_range(rfv), msg, sema_suggest_widget_(S, wp, wl), false);
                        if (sel_alloc != NULL) lnv_free(S->alloc, sel_alloc, sel_l + 1u, 1u);
                        continue;
                    }
                    (void)sema_intern_(S, wp, wl, &rule.widget_str);
                }
                if (cp != NULL) {
                    (void)sema_intern_(S, cp, cl, &rule.class_str);
                }
                body_v = lnvl_field_value(rfv);
                if (lnvl_value_kind(body_v) == LNVL_VAL_INTRINSIC
                    && lnvl_intrinsic_kind(lnvl_value_as_intrinsic(body_v)) == LNVL_INTRINSIC_STYLE
                    && lnvl_intrinsic_arg_count(lnvl_value_as_intrinsic(body_v)) == 1u) {
                    body_v = lnvl_intrinsic_arg(lnvl_value_as_intrinsic(body_v), 0u);
                }
                if (lnvl_value_kind(body_v) != LNVL_VAL_TABLE) {
                    sema_diag_(S, "LNVL3003", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(body_v),
                               "style rule value expects a property table { ... }", NULL);
                    if (sel_alloc != NULL) lnv_free(S->alloc, sel_alloc, sel_l + 1u, 1u);
                    continue;
                }
                if (!sema_parse_rule_body_(S, lnvl_value_as_table(body_v), widx, scope, &rule, false)) {
                    if (sel_alloc != NULL) lnv_free(S->alloc, sel_alloc, sel_l + 1u, 1u);
                    return false;
                }
                if (!sema_push_style_rule_(S->doc, &rule)) {
                    S->oom = true;
                    if (sel_alloc != NULL) lnv_free(S->alloc, sel_alloc, sel_l + 1u, 1u);
                    return false;
                }
                if (sel_alloc != NULL) lnv_free(S->alloc, sel_alloc, sel_l + 1u, 1u);
            }
        }
    }
    sb.rule_count = S->doc->style_rule_count - sb.rule_start;
    if (!sema_push_style_block_(S->doc, &sb, out_style_idx)) { S->oom = true; return false; }
    return true;
}
