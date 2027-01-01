/*
 * Lunivect Text - CSS font matching, variable instantiation, cluster coverage & fallback cache.
 * SPDX-License-Identifier: MIT
 */
#include "text_internal.h"
#include "emoji_data_gen.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- ASCII case-insensitive helpers & CSS family-list parser --------------------------------- */

static int ascii_icmp(const char *a, const char *b)
{
    if (a == NULL) a = "";
    if (b == NULL) b = "";
    while (*a != '\0' && *b != '\0') {
        unsigned char ca = (unsigned char)tolower((unsigned char)*a);
        unsigned char cb = (unsigned char)tolower((unsigned char)*b);
        if (ca != cb) return (int)ca - (int)cb;
        ++a;
        ++b;
    }
    return (int)(unsigned char)tolower((unsigned char)*a) - (int)(unsigned char)tolower((unsigned char)*b);
}

static bool is_generic_family(const char *name)
{
    return ascii_icmp(name, "system-ui") == 0 || ascii_icmp(name, "sans-serif") == 0 ||
           ascii_icmp(name, "serif") == 0 || ascii_icmp(name, "monospace") == 0 ||
           ascii_icmp(name, "emoji") == 0;
}

/* Advance through a CSS comma-separated family list (`"Inter, \"Noto Sans\", sans-serif"`). */
static bool next_css_family(const char **cursor, char *out, size_t cap)
{
    const char *p = *cursor;
    char quote = '\0';
    size_t len = 0u;

    if (p == NULL) return false;
    while (*p != '\0' && (*p == ' ' || *p == '\t' || *p == ',')) ++p;
    if (*p == '\0') {
        *cursor = p;
        return false;
    }

    if (*p == '"' || *p == '\'') {
        quote = *p++;
        while (*p != '\0' && *p != quote) {
            if (*p == '\\' && p[1] != '\0') ++p;
            if (len + 1u < cap) out[len++] = *p;
            ++p;
        }
        if (*p == quote) ++p;
        while (*p != '\0' && *p != ',') ++p;
    } else {
        while (*p != '\0' && *p != ',') {
            if (len + 1u < cap) out[len++] = *p;
            ++p;
        }
        while (len > 0u && (out[len - 1u] == ' ' || out[len - 1u] == '\t')) --len;
    }
    if (*p == ',') ++p;
    *cursor = p;
    out[len] = '\0';
    return len > 0u;
}

/* ---- CSS Fonts Level 4 distance scoring (stretch -> style -> weight) ------------------------- */

static uint32_t css_stretch_dist(float want, float have)
{
    float d = fabsf(want - have);
    uint32_t base;
    if (d < 0.01f) return 0u;
    /* Saturate before converting: callers pass any finite stretch (up to FLT_MAX), and a float
     * outside the uint32_t range is undefined behaviour to convert. Faces differ by < 1000%. */
    if (!(d < 100000.0f)) d = 100000.0f;
    base = (uint32_t)(d * 10.0f + 0.5f);
    if (want <= 100.0f) return have < want ? base : base + 10000u;
    return have > want ? base : base + 10000u;
}

static uint32_t css_style_dist(LnvFontStyle want, LnvFontStyle have)
{
    if (want == have) return 0u;
    if (want == LNV_FONT_STYLE_ITALIC) return have == LNV_FONT_STYLE_OBLIQUE ? 1u : 2u;
    if (want == LNV_FONT_STYLE_OBLIQUE) return have == LNV_FONT_STYLE_ITALIC ? 1u : 2u;
    return have == LNV_FONT_STYLE_OBLIQUE ? 1u : 2u;
}

static uint32_t css_weight_dist(uint16_t want, uint16_t have)
{
    if (want == have) return 0u;
    if (want >= 400u && want <= 500u) {
        if (have >= want && have <= 500u) return (uint32_t)(have - want);
        if (have < want) return 200u + (uint32_t)(want - have);
        return 1000u + (uint32_t)(have - want);
    }
    if (want < 400u) {
        if (have < want) return (uint32_t)(want - have);
        return 1000u + (uint32_t)(have - want);
    }
    /* want > 500 */
    if (have > want) return (uint32_t)(have - want);
    return 1000u + (uint32_t)(want - have);
}

static bool face_score_better(const LnvFontFace *cand, const LnvFontFace *best,
                              uint16_t want_weight, LnvFontStyle want_style, float want_stretch)
{
    uint32_t cs, bs, cst, bst, cw, bw;
    if (best == NULL) return true;
    cs = css_stretch_dist(want_stretch, cand->stretch);
    bs = css_stretch_dist(want_stretch, best->stretch);
    if (cs != bs) return cs < bs;
    cst = css_style_dist(want_style, cand->style);
    bst = css_style_dist(want_style, best->style);
    if (cst != bst) return cst < bst;
    cw = css_weight_dist(want_weight, cand->weight);
    bw = css_weight_dist(want_weight, best->weight);
    return cw < bw;
}

/* ---- Variable font instantiation & synthesis flags ------------------------------------------- */

static void var_list_set(LnvFontVariation *list, uint32_t *count, uint32_t cap, uint32_t tag, float val)
{
    uint32_t i;
    for (i = 0u; i < *count; ++i) {
        if (list[i].tag == tag) {
            list[i].value = val;
            return;
        }
    }
    if (*count < cap) {
        list[*count].tag = tag;
        list[*count].value = val;
        (*count)++;
    }
}

static bool base_find_var(const LnvFontFace *base, uint32_t tag, float *out_val)
{
    uint32_t i;
    if (base == NULL || base->variations == NULL) return false;
    for (i = 0u; i < base->variation_count; ++i) {
        if (base->variations[i].tag == tag) {
            *out_val = base->variations[i].value;
            return true;
        }
    }
    return false;
}

static LnvTextMatchResult_ finalize_face_match(LnvFontCollection *col, const LnvFontFace *base,
                                               const LnvFontQuery *query, float size_dip)
{
    LnvTextMatchResult_ out = {base, 0u};
    uint16_t want_w = (query != NULL && query->weight != 0u) ? query->weight : 400u;
    LnvFontStyle want_style = query != NULL ? query->style : LNV_FONT_STYLE_NORMAL;
    float want_stretch = (query != NULL && query->stretch > 0.0f) ? query->stretch : 100.0f;
    bool var_has_wght = false, var_has_ital_or_slnt = false;

    if (base == NULL) return out;
    if (want_w > 1000u) want_w = 1000u;

    /* Instantiate variable axes (wght, wdth, slnt, ital, opsz + OS instance axes + explicit variations). */
    if (base->is_variable) {
        hb_ot_var_axis_info_t axes[16];
        unsigned int axis_count = 16u;
        LnvFontVariation vars[32];
        uint32_t var_count = 0u;
        unsigned int i;

        (void)hb_ot_var_get_axis_infos(base->hb_face, 0u, &axis_count, axes);
        for (i = 0u; i < axis_count; ++i) {
            hb_tag_t tag = axes[i].tag;
            float base_val = axes[i].default_value;
            bool has_base = base_find_var(base, (uint32_t)tag, &base_val);
            float val = axes[i].default_value;
            bool apply = false;
            if (tag == HB_TAG('w', 'g', 'h', 't')) {
                val = (query != NULL && query->weight != 0u) ? (float)want_w : (has_base ? base_val : (float)want_w);
                apply = true;
                var_has_wght = true;
            } else if (tag == HB_TAG('w', 'd', 't', 'h')) {
                val = (query != NULL && query->stretch > 0.0f) ? want_stretch : (has_base ? base_val : want_stretch);
                apply = true;
            } else if (tag == HB_TAG('i', 't', 'a', 'l')) {
                val = (query != NULL && query->style != LNV_FONT_STYLE_NORMAL)
                          ? ((want_style == LNV_FONT_STYLE_ITALIC) ? 1.0f : 0.0f)
                          : (has_base ? base_val : 0.0f);
                apply = true;
                var_has_ital_or_slnt = true;
            } else if (tag == HB_TAG('s', 'l', 'n', 't')) {
                val = (query != NULL && query->style != LNV_FONT_STYLE_NORMAL) ? -12.0f
                                                                                : (has_base ? base_val : 0.0f);
                apply = true;
                var_has_ital_or_slnt = true;
            } else if (tag == HB_TAG('o', 'p', 's', 'z')) {
                /* Lock opsz to the OS named-instance value only when the OS split the file into a
                 * different family name; single-family variable fonts keep automatic size-based opsz (KI-2121). */
                if (has_base && base->fixed_opsz) {
                    val = base_val;
                    apply = true;
                } else if (size_dip > 0.0f) {
                    val = size_dip;
                    apply = true;
                }
            } else if (has_base) {
                val = base_val;
                apply = true;
            }
            if (apply) {
                if (val < axes[i].min_value) val = axes[i].min_value;
                if (val > axes[i].max_value) val = axes[i].max_value;
                var_list_set(vars, &var_count, 32u, (uint32_t)tag, val);
            }
        }
        if (query != NULL && query->variations != NULL && query->variation_count > 0u) {
            uint32_t vi;
            for (vi = 0u; vi < query->variation_count; ++vi) {
                var_list_set(vars, &var_count, 32u, query->variations[vi].tag, query->variations[vi].value);
            }
        }
        if (var_count > 0u) {
            LnvFontCollection *cache_col = (col->system_ref != NULL && col->app_face_count == 0u) ? col->system_ref : col;
            const LnvFontFace *inst = lnv_text_collection_cache_face_(cache_col, base->blob, base->face_index,
                                                                      base->family, vars, var_count);
            if (inst != NULL) out.face = inst;
        }
    }

    /* Synthesis flags (RFC-0008 §3): synthetic bold/italic when matched face lacks them. */
    if (!var_has_wght && want_w >= 600u && out.face->weight < 600u &&
        (uint32_t)out.face->weight + 150u <= (uint32_t)want_w) {
        out.synthesis |= LNV_FONT_SYNTHETIC_BOLD;
    }
    if (!var_has_ital_or_slnt && want_style != LNV_FONT_STYLE_NORMAL &&
        out.face->style == LNV_FONT_STYLE_NORMAL) {
        out.synthesis |= LNV_FONT_SYNTHETIC_ITALIC;
    }
    return out;
}

/* ---- Grapheme cluster coverage check --------------------------------------------------------- */

static bool is_variation_selector(uint32_t cp)
{
    return cp == 0xFE0Eu || cp == 0xFE0Fu || (cp >= 0xE0100u && cp <= 0xE01EFu);
}

static bool is_ignorable_cluster_control(uint32_t cp)
{
    return cp == 0x200Du || cp == 0x200Cu || cp == 0xFEFFu;
}

uint32_t lnv_text_classify_cluster_presentation_(const uint32_t *codepoints, uint32_t cp_count)
{
    uint32_t i;
    bool has_zwj = false;
    bool has_ext_pict = false;
    uint32_t ri_count = 0u;

    if (codepoints == NULL || cp_count == 0u) return LNV_TEXT_PRES_DEFAULT;

    for (i = 0u; i < cp_count; ++i) {
        uint32_t cp = codepoints[i];
        if (cp == 0xFE0Fu) return LNV_TEXT_PRES_EMOJI;
        if (cp >= 0x1F3FBu && cp <= 0x1F3FFu) return LNV_TEXT_PRES_EMOJI;
        if (cp == 0x20E3u) return LNV_TEXT_PRES_EMOJI;
        if (cp >= 0x1F1E6u && cp <= 0x1F1FFu) ri_count++;
        if (cp == 0x200Du) has_zwj = true;
        if (lnv_cp_is_extended_pictographic_(cp)) has_ext_pict = true;
    }
    if (ri_count >= 2u) return LNV_TEXT_PRES_EMOJI;
    if (has_zwj && has_ext_pict) return LNV_TEXT_PRES_EMOJI;
    if (cp_count >= 2u && codepoints[1] == 0xFE0Eu) return LNV_TEXT_PRES_TEXT;
    if (lnv_cp_is_emoji_presentation_(codepoints[0])) return LNV_TEXT_PRES_EMOJI;
    return LNV_TEXT_PRES_DEFAULT;
}

#if !defined(LNV_HAS_IMAGE)
static void fm_draw_move_to(hb_draw_funcs_t *dfuncs, void *draw_data, hb_draw_state_t *st, float x, float y,
                            void *user_data)
{
    (void)dfuncs;
    (void)st;
    (void)x;
    (void)y;
    (void)user_data;
    *(bool *)draw_data = true;
}

static bool face_glyph_is_bitmap_color_only(const LnvFontFace *face, hb_codepoint_t gid)
{
    hb_draw_funcs_t *df;
    bool has_outline = false;
    hb_font_t *sub;
    hb_blob_t *png;
    unsigned int png_len;

    if (!face->has_bitmap_color || face->has_colr) return false;

    df = hb_draw_funcs_create();
    if (df != NULL) {
        hb_draw_funcs_set_move_to_func(df, fm_draw_move_to, NULL, NULL);
        hb_font_draw_glyph(face->hb_font, gid, df, &has_outline);
        hb_draw_funcs_destroy(df);
    }
    if (has_outline) return false;

    /* Check whether the glyph has a CBDT/sbix PNG strike on a sub-font (never mutate shared hb_font). */
    sub = hb_font_create_sub_font(face->hb_font);
    if (sub == NULL) return false;
    hb_font_set_ppem(sub, 128u, 128u);
    png = hb_ot_color_glyph_reference_png(sub, gid);
    png_len = hb_blob_get_length(png);
    hb_blob_destroy(png);
    hb_font_destroy(sub);
    return png_len > 0u;
}
#endif

bool lnv_text_face_covers_cluster_(const LnvFontFace *face, const uint32_t *codepoints, uint32_t cp_count)
{
    uint32_t i;
    bool saw_visible = false;
    if (face == NULL || face->hb_font == NULL || codepoints == NULL || cp_count == 0u) return false;

    for (i = 0u; i < cp_count; ++i) {
        uint32_t cp = codepoints[i];
        hb_codepoint_t gid = 0u;
        bool matched_vs = false;

        if (is_ignorable_cluster_control(cp) || is_variation_selector(cp)) continue;
        saw_visible = true;

        /* Check variation selector immediately following `cp`, if present. */
        if (i + 1u < cp_count && is_variation_selector(codepoints[i + 1u])) {
            if (hb_font_get_variation_glyph(face->hb_font, cp, codepoints[i + 1u], &gid) && gid != 0u) {
                matched_vs = true;
            }
        }
        if (!matched_vs) {
            if (!hb_font_get_nominal_glyph(face->hb_font, cp, &gid) || gid == 0u) {
                return false;
            }
        }
#if !defined(LNV_HAS_IMAGE)
        /* ADR-0005 decision 14: without Image, bitmap-only color glyphs count as uncovered. */
        if (face->has_bitmap_color && face_glyph_is_bitmap_color_only(face, gid)) {
            return false;
        }
#endif
        if (matched_vs) ++i;
    }
    if (!saw_visible) {
        /* Control/joiner-only cluster: any valid face is acceptable. */
        return true;
    }
    return true;
}

/* ---- Family matching inside app faces & OS system fonts -------------------------------------- */

static bool face_matches_color_filter(const LnvFontFace *face, int color_filter)
{
    if (face == NULL) return false;
    if (color_filter > 0) return face->has_color;
    if (color_filter < 0) return !face->has_color;
    return true;
}

static const LnvFontFace *match_app_family_filtered(const LnvFontCollection *col, const char *family,
                                                    uint16_t weight, LnvFontStyle style, float stretch,
                                                    int color_filter)
{
    const LnvFontFace *best = NULL;
    uint32_t i;
    for (i = 0u; i < col->app_face_count; ++i) {
        const LnvFontFace *f = col->app_faces[i];
        if (face_matches_color_filter(f, color_filter) && ascii_icmp(f->family, family) == 0) {
            if (face_score_better(f, best, weight, style, stretch)) best = f;
        }
    }
    return best;
}

static const LnvFontFace *match_app_family(const LnvFontCollection *col, const char *family,
                                           uint16_t weight, LnvFontStyle style, float stretch)
{
    return match_app_family_filtered(col, family, weight, style, stretch, 0);
}

static const LnvFontFace *match_system_family(LnvFontCollection *col, const char *family,
                                              uint16_t weight, LnvFontStyle style, float stretch, const char *lang)
{
    LnvTextBlob_ *blob = NULL;
    uint32_t face_idx = 0u;
    char resolved_family[128];
    LnvFontCollection *sys_col;
    const LnvFontFace *cached;

    if (col->no_system || col->engine->plat == NULL) return NULL;
    resolved_family[0] = '\0';
#if defined(LNV_TEXT_PLAT_HAS_VARS_)
    {
        LnvFontVariation plat_vars[LNV_TEXT_PLAT_MAX_VARS_];
        uint32_t plat_var_count = 0u;
        if (!lnv_text_plat_match_family_vars_(col->engine->plat, col->engine->alloc, family, weight, style, stretch,
                                              lang, &blob, &face_idx, resolved_family, sizeof(resolved_family),
                                              plat_vars, LNV_TEXT_PLAT_MAX_VARS_, &plat_var_count)) {
            return NULL;
        }
        sys_col = col->system_ref != NULL ? col->system_ref : col;
        cached = lnv_text_collection_cache_face_(sys_col, blob, face_idx,
                                                 resolved_family[0] != '\0' ? resolved_family : NULL,
                                                 plat_var_count > 0u ? plat_vars : NULL, plat_var_count);
    }
#else
    if (!lnv_text_plat_match_family_(col->engine->plat, col->engine->alloc, family, weight, style, stretch, lang,
                                     &blob, &face_idx, resolved_family, sizeof(resolved_family))) {
        return NULL;
    }
    sys_col = col->system_ref != NULL ? col->system_ref : col;
    cached = lnv_text_collection_cache_face_(sys_col, blob, face_idx,
                                             resolved_family[0] != '\0' ? resolved_family : NULL, NULL, 0u);
#endif
    lnv_text_blob_release_(blob);
    return cached;
}

LnvTextMatchResult_ lnv_text_match_font_(LnvFontCollection *col, const LnvFontQuery *query, const char *lang,
                                         float size_dip)
{
    const char *fam_list = (query != NULL && query->family != NULL && query->family[0] != '\0')
                               ? query->family
                               : "system-ui";
    uint16_t weight = (query != NULL && query->weight != 0u) ? query->weight : 400u;
    LnvFontStyle style = query != NULL ? query->style : LNV_FONT_STYLE_NORMAL;
    float stretch = (query != NULL && query->stretch > 0.0f) ? query->stretch : 100.0f;
    const char *eff_lang = (lang != NULL && lang[0] != '\0') ? lang : (col != NULL ? col->engine->default_lang : "en");
    const char *cursor = fam_list;
    char token[128];
    const LnvFontFace *found = NULL;

    if (col == NULL) {
        LnvTextMatchResult_ none = {NULL, 0u};
        return none;
    }

    while (next_css_family(&cursor, token, sizeof(token))) {
        if (!is_generic_family(token)) {
            found = match_app_family(col, token, weight, style, stretch);
            if (found != NULL) break;
        }
        found = match_system_family(col, token, weight, style, stretch, eff_lang);
        if (found != NULL) break;
    }

    /* Final fallback: first best-scoring app face, or system-ui. */
    if (found == NULL && col->app_face_count > 0u) {
        uint32_t i;
        for (i = 0u; i < col->app_face_count; ++i) {
            if (face_score_better(col->app_faces[i], found, weight, style, stretch)) {
                found = col->app_faces[i];
            }
        }
    }
    if (found == NULL && !col->no_system) {
        found = match_system_family(col, "system-ui", weight, style, stretch, eff_lang);
    }

    return finalize_face_match(col, found, query, size_dip);
}

/* ---- Fallback LRU cache (ADR-0005 decision 11) ----------------------------------------------- */

static uint64_t hash_cluster(const uint32_t *cps, uint32_t n)
{
    uint64_t h = 0x434C555354455231ull ^ (uint64_t)n;
    uint32_t i;
    for (i = 0u; i < n; ++i) h = lnv_hash_u64(h ^ (uint64_t)cps[i]);
    return h;
}

static uint64_t hash_query_and_lang(const LnvFontQuery *q, const char *lang, float size_dip)
{
    const char *fam = (q != NULL && q->family != NULL) ? q->family : "system-ui";
    uint16_t w = (q != NULL && q->weight != 0u) ? q->weight : 400u;
    LnvFontStyle st = q != NULL ? q->style : LNV_FONT_STYLE_NORMAL;
    float str = (q != NULL && q->stretch > 0.0f) ? q->stretch : 100.0f;
    uint32_t str_bits = 0u, sz_bits = 0u;
    uint64_t h;
    uint32_t i;

    memcpy(&str_bits, &str, sizeof(str_bits));
    /* Bucket optical size to 0.5 DIP so nearby sizes reuse fallback entries. */
    {
        float opsz_bucket = floorf(size_dip * 2.0f + 0.5f);
        memcpy(&sz_bits, &opsz_bucket, sizeof(sz_bits));
    }
    h = lnv_hash_bytes(fam, strlen(fam), 0x46414D494C593131ull);
    h ^= lnv_hash_bytes(lang, strlen(lang), 0x4C414E4731313131ull);
    h = lnv_hash_u64(h ^ ((uint64_t)w << 32) ^ ((uint64_t)st << 16) ^ (uint64_t)str_bits ^ ((uint64_t)sz_bits << 32));
    if (q != NULL && q->variations != NULL) {
        for (i = 0u; i < q->variation_count; ++i) {
            uint32_t vb = 0u;
            memcpy(&vb, &q->variations[i].value, sizeof(vb));
            h = lnv_hash_u64(h ^ ((uint64_t)q->variations[i].tag << 32) ^ (uint64_t)vb);
        }
    }
    return h;
}

static void fb_lru_touch(LnvTextEngine *e, uint32_t idx)
{
    LnvTextFallbackNode_ *n = &e->fb_nodes[idx];
    if (e->fb_lru_head == idx) return;
    /* Unlink */
    if (n->prev != UINT32_MAX) e->fb_nodes[n->prev].next = n->next;
    if (n->next != UINT32_MAX) e->fb_nodes[n->next].prev = n->prev;
    if (e->fb_lru_tail == idx) e->fb_lru_tail = n->prev;
    /* Insert at head */
    n->prev = UINT32_MAX;
    n->next = e->fb_lru_head;
    if (e->fb_lru_head != UINT32_MAX) e->fb_nodes[e->fb_lru_head].prev = idx;
    else e->fb_lru_tail = idx;
    e->fb_lru_head = idx;
}

static uint64_t fb_key_hash(const LnvTextFallbackKey_ *k)
{
    return lnv_hash_u64(k->collection_id ^ k->cluster_hash ^ k->query_hash ^
                        ((uint64_t)k->presentation * 0x9E3779B97F4A7C15ull));
}

static bool fb_key_equal(const LnvTextFallbackKey_ *a, const LnvTextFallbackKey_ *b)
{
    return a->collection_id == b->collection_id && a->cluster_hash == b->cluster_hash &&
           a->query_hash == b->query_hash && a->presentation == b->presentation;
}

static void fb_buckets_rebuild(LnvTextEngine *e)
{
    uint32_t mask = e->fb_bucket_cap - 1u;
    uint32_t i;
    for (i = 0u; i < e->fb_bucket_cap; ++i) e->fb_buckets[i] = UINT32_MAX;
    for (i = 0u; i < e->fb_node_used; ++i) {
        const LnvTextFallbackNode_ *n = &e->fb_nodes[i];
        uint64_t h;
        uint32_t s;
        if (!n->occupied) continue;
        h = fb_key_hash(&n->key);
        s = (uint32_t)h & mask;
        while (e->fb_buckets[s] != UINT32_MAX) s = (s + 1u) & mask;
        e->fb_buckets[s] = i;
    }
}

static bool fb_cache_get(LnvTextEngine *e, const LnvTextFallbackKey_ *key, LnvTextMatchResult_ *out)
{
    uint32_t mask = e->fb_bucket_cap - 1u;
    uint64_t h = fb_key_hash(key);
    uint32_t s = (uint32_t)h & mask;

    lnv_mutex_lock(&e->lock);
    while (e->fb_buckets[s] != UINT32_MAX) {
        uint32_t idx = e->fb_buckets[s];
        const LnvTextFallbackNode_ *n = &e->fb_nodes[idx];
        if (n->occupied && fb_key_equal(&n->key, key)) {
            out->face = n->face;
            out->synthesis = n->synthesis;
            fb_lru_touch(e, idx);
            lnv_mutex_unlock(&e->lock);
            return true;
        }
        s = (s + 1u) & mask;
    }
    lnv_mutex_unlock(&e->lock);
    return false;
}

static void fb_cache_put(LnvTextEngine *e, const LnvTextFallbackKey_ *key, LnvTextMatchResult_ val)
{
    uint32_t mask = e->fb_bucket_cap - 1u;
    uint64_t h = fb_key_hash(key);
    uint32_t s = (uint32_t)h & mask;
    uint32_t idx;
    bool evicted = false;

    lnv_mutex_lock(&e->lock);
    while (e->fb_buckets[s] != UINT32_MAX) {
        idx = e->fb_buckets[s];
        if (e->fb_nodes[idx].occupied && fb_key_equal(&e->fb_nodes[idx].key, key)) {
            e->fb_nodes[idx].face = val.face;
            e->fb_nodes[idx].synthesis = val.synthesis;
            fb_lru_touch(e, idx);
            lnv_mutex_unlock(&e->lock);
            return;
        }
        s = (s + 1u) & mask;
    }

    if (e->fb_free_head != UINT32_MAX) {
        /* Reuse a slot freed by engine_purge_fallback_for_collection. */
        idx = e->fb_free_head;
        e->fb_free_head = e->fb_nodes[idx].next;
        e->fb_nodes[idx].prev = UINT32_MAX;
        e->fb_nodes[idx].next = UINT32_MAX;
    } else if (e->fb_node_used < e->fb_node_cap) {
        idx = e->fb_node_used++;
        e->fb_nodes[idx].prev = UINT32_MAX;
        e->fb_nodes[idx].next = UINT32_MAX;
    } else {
        idx = e->fb_lru_tail;
        if (idx == UINT32_MAX) idx = 0u;
        evicted = true;
    }

    e->fb_nodes[idx].key = *key;
    e->fb_nodes[idx].face = val.face;
    e->fb_nodes[idx].synthesis = val.synthesis;
    e->fb_nodes[idx].occupied = true;
    fb_lru_touch(e, idx);

    if (evicted) {
        fb_buckets_rebuild(e);
    } else {
        e->fb_buckets[s] = idx;
    }
    lnv_mutex_unlock(&e->lock);
}

static const LnvFontFace *search_css_families_for_cluster(LnvFontCollection *col, const char *fam_list,
                                                          uint16_t weight, LnvFontStyle style, float stretch,
                                                          const char *eff_lang, const uint32_t *codepoints,
                                                          uint32_t cp_count, int color_filter,
                                                          char *out_first_fam, size_t first_fam_cap)
{
    const char *cursor = fam_list;
    char token[128];

    if (out_first_fam != NULL && first_fam_cap > 0u) out_first_fam[0] = '\0';
    while (next_css_family(&cursor, token, sizeof(token))) {
        const LnvFontFace *cand = NULL;
        if (out_first_fam != NULL && first_fam_cap > 0u && out_first_fam[0] == '\0') {
            (void)snprintf(out_first_fam, first_fam_cap, "%s", token);
        }
        if (!is_generic_family(token)) {
            cand = match_app_family_filtered(col, token, weight, style, stretch, color_filter);
            if (cand != NULL && lnv_text_face_covers_cluster_(cand, codepoints, cp_count)) {
                return cand;
            }
        }
        cand = match_system_family(col, token, weight, style, stretch, eff_lang);
        if (cand != NULL && face_matches_color_filter(cand, color_filter) &&
            lnv_text_face_covers_cluster_(cand, codepoints, cp_count)) {
            return cand;
        }
    }
    return NULL;
}

static const LnvFontFace *search_remaining_app_faces(const LnvFontCollection *col, uint16_t weight,
                                                     LnvFontStyle style, float stretch, const uint32_t *codepoints,
                                                     uint32_t cp_count, int color_filter)
{
    const LnvFontFace *best_app = NULL;
    uint32_t i;
    for (i = 0u; i < col->app_face_count; ++i) {
        const LnvFontFace *f = col->app_faces[i];
        if (face_matches_color_filter(f, color_filter) &&
            lnv_text_face_covers_cluster_(f, codepoints, cp_count) &&
            face_score_better(f, best_app, weight, style, stretch)) {
            best_app = f;
        }
    }
    return best_app;
}

static const LnvFontFace *search_platform_fallback(LnvFontCollection *col, const char *first_fam, uint16_t weight,
                                                   LnvFontStyle style, float stretch, const char *eff_lang,
                                                   const uint32_t *codepoints, uint32_t cp_count, int color_filter)
{
    LnvTextBlob_ *blob = NULL;
    uint32_t face_idx = 0u;
    char resolved_fam[128];

    if (col->no_system || col->engine->plat == NULL) return NULL;
    resolved_fam[0] = '\0';
#if defined(LNV_TEXT_PLAT_HAS_VARS_)
    {
        LnvFontVariation plat_vars[LNV_TEXT_PLAT_MAX_VARS_];
        uint32_t plat_var_count = 0u;
        if (lnv_text_plat_fallback_cluster_vars_(col->engine->plat, col->engine->alloc, codepoints, cp_count,
                                                 (first_fam != NULL && first_fam[0] != '\0') ? first_fam : NULL,
                                                 weight, style, stretch, eff_lang, color_filter < 0, &blob, &face_idx,
                                                 resolved_fam, sizeof(resolved_fam), plat_vars,
                                                 LNV_TEXT_PLAT_MAX_VARS_, &plat_var_count)) {
            LnvFontCollection *sys_col = col->system_ref != NULL ? col->system_ref : col;
            const LnvFontFace *fb_face = lnv_text_collection_cache_face_(
                sys_col, blob, face_idx, resolved_fam[0] != '\0' ? resolved_fam : NULL,
                plat_var_count > 0u ? plat_vars : NULL, plat_var_count);
            lnv_text_blob_release_(blob);
            if (fb_face != NULL && face_matches_color_filter(fb_face, color_filter) &&
                lnv_text_face_covers_cluster_(fb_face, codepoints, cp_count)) {
                return fb_face;
            }
        }
    }
#else
    if (lnv_text_plat_fallback_cluster_(col->engine->plat, col->engine->alloc, codepoints, cp_count,
                                        (first_fam != NULL && first_fam[0] != '\0') ? first_fam : NULL, weight, style,
                                        stretch, eff_lang, color_filter < 0, &blob, &face_idx, resolved_fam,
                                        sizeof(resolved_fam))) {
        LnvFontCollection *sys_col = col->system_ref != NULL ? col->system_ref : col;
        const LnvFontFace *fb_face = lnv_text_collection_cache_face_(
            sys_col, blob, face_idx, resolved_fam[0] != '\0' ? resolved_fam : NULL, NULL, 0u);
        lnv_text_blob_release_(blob);
        if (fb_face != NULL && face_matches_color_filter(fb_face, color_filter) &&
            lnv_text_face_covers_cluster_(fb_face, codepoints, cp_count)) {
            return fb_face;
        }
    }
#endif
    return NULL;
}

LnvTextMatchResult_ lnv_text_resolve_cluster_font_(LnvFontCollection *col, const LnvFontQuery *query, const char *lang,
                                                   float size_dip, const uint32_t *codepoints, uint32_t cp_count)
{
    LnvTextMatchResult_ res = {NULL, 0u};
    LnvTextFallbackKey_ key;
    const char *fam_list = (query != NULL && query->family != NULL && query->family[0] != '\0')
                               ? query->family
                               : "system-ui";
    uint16_t weight = (query != NULL && query->weight != 0u) ? query->weight : 400u;
    LnvFontStyle style = query != NULL ? query->style : LNV_FONT_STYLE_NORMAL;
    float stretch = (query != NULL && query->stretch > 0.0f) ? query->stretch : 100.0f;
    const char *eff_lang;
    char first_fam[128];
    const LnvFontFace *found = NULL;
    uint32_t pres;

    if (col == NULL || codepoints == NULL || cp_count == 0u) return res;
    eff_lang = (lang != NULL && lang[0] != '\0') ? lang : col->engine->default_lang;
    pres = lnv_text_classify_cluster_presentation_(codepoints, cp_count);

    key.collection_id = col->collection_id;
    key.cluster_hash = hash_cluster(codepoints, cp_count);
    key.query_hash = hash_query_and_lang(query, eff_lang, size_dip);
    key.presentation = pres;

    if (fb_cache_get(col->engine, &key, &res)) {
        return res;
    }

    first_fam[0] = '\0';

    /* UTS #51 Emoji presentation (RFC-0008 §4): prefer color fonts first (style family list ->
     * system Emoji font -> remaining app color fonts), then fall through to normal fallback. */
    if (pres == LNV_TEXT_PRES_EMOJI) {
        found = search_css_families_for_cluster(col, fam_list, weight, style, stretch, eff_lang, codepoints, cp_count,
                                                1, first_fam, sizeof(first_fam));
        if (found == NULL && !col->no_system) {
            const LnvFontFace *emoji = match_system_family(col, "emoji", weight, style, stretch, eff_lang);
            if (emoji != NULL && emoji->has_color && lnv_text_face_covers_cluster_(emoji, codepoints, cp_count)) {
                found = emoji;
            }
        }
        if (found == NULL) {
            found = search_remaining_app_faces(col, weight, style, stretch, codepoints, cp_count, 1);
        }
        if (found != NULL) {
            res = finalize_face_match(col, found, query, size_dip);
            fb_cache_put(col->engine, &key, res);
            return res;
        }
    }

    /* UTS #51 Text presentation (U+FE0E): prefer non-color faces when any covers the cluster. */
    if (pres == LNV_TEXT_PRES_TEXT) {
        found = search_css_families_for_cluster(col, fam_list, weight, style, stretch, eff_lang, codepoints, cp_count,
                                                -1, first_fam, sizeof(first_fam));
        if (found == NULL) {
            found = search_remaining_app_faces(col, weight, style, stretch, codepoints, cp_count, -1);
        }
        if (found == NULL) {
            found = search_platform_fallback(col, first_fam, weight, style, stretch, eff_lang, codepoints, cp_count, -1);
        }
        if (found != NULL) {
            res = finalize_face_match(col, found, query, size_dip);
            fb_cache_put(col->engine, &key, res);
            return res;
        }
    }

    /* Normal fallback chain: 1. CSS family list, 2. remaining app fonts, 3. platform fallback, 4. system Emoji. */
    found = search_css_families_for_cluster(col, fam_list, weight, style, stretch, eff_lang, codepoints, cp_count,
                                            0, first_fam, sizeof(first_fam));
    if (found == NULL) {
        found = search_remaining_app_faces(col, weight, style, stretch, codepoints, cp_count, 0);
    }
    if (found == NULL) {
        found = search_platform_fallback(col, first_fam, weight, style, stretch, eff_lang, codepoints, cp_count, 0);
    }
    if (found == NULL && !col->no_system && col->engine->plat != NULL) {
        const LnvFontFace *emoji = match_system_family(col, "emoji", weight, style, stretch, eff_lang);
        if (emoji != NULL && lnv_text_face_covers_cluster_(emoji, codepoints, cp_count)) {
            found = emoji;
        }
    }
    if (found != NULL) {
        res = finalize_face_match(col, found, query, size_dip);
        fb_cache_put(col->engine, &key, res);
        return res;
    }

    /* Exhausted: cache the miss (face = NULL -> caller draws .notdef and counts missing_glyphs). */
    if ((col->engine->flags & LNV_TEXT_ENGINE_REPORT_MISSING) != 0u && col->engine->ctx != NULL) {
        lnv_log_write(lnv_context_log_sink(col->engine->ctx), LNV_LOG_DEBUG, "text", __FILE__, __LINE__,
                      "missing glyph for U+%04X (cluster len %u, lang '%s', family '%s')",
                      (unsigned)codepoints[0], (unsigned)cp_count, eff_lang, fam_list);
    }
    fb_cache_put(col->engine, &key, res);
    return res;
}
