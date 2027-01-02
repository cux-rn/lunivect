/*
 * Lunivect Text - paragraph layout pipeline (stages 1-8, RFC-0008 §4-§5, ADR-0005).
 * SPDX-License-Identifier: MIT
 */
#include "text_internal.h"

#include <SheenBidi/SheenBidi.h>
#include <graphemebreak.h>
#include <linebreak.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Small helpers --------------------------------------------------------------------------- */

static bool ly_is_bad_float(float v)
{
    return isnan(v) || isinf(v);
}

static bool ly_is_default_ignorable(uint32_t cp)
{
    if (cp == 0x00ADu || cp == 0x034Fu || cp == 0x061Cu || cp == 0x115Fu || cp == 0x1160u ||
        cp == 0x17B4u || cp == 0x17B5u || cp == 0x180Eu || cp == 0xFEFFu) {
        return true;
    }
    if (cp >= 0x200Bu && cp <= 0x200Fu) return true;
    if (cp >= 0x202Au && cp <= 0x202Eu) return true;
    if (cp >= 0x2060u && cp <= 0x206Fu) return true;
    if (cp >= 0xFE00u && cp <= 0xFE0Fu) return true;
    if (cp >= 0xE0100u && cp <= 0xE01EFu) return true;
    return false;
}

static bool ly_is_hard_line_break_cp(uint32_t cp)
{
    return cp == 0x000Au || cp == 0x000Bu || cp == 0x000Cu || cp == 0x000Du || cp == 0x0085u ||
           cp == 0x2028u || cp == 0x2029u;
}

static bool ly_is_whitespace_cp(uint32_t cp)
{
    return cp == 0x0020u || cp == 0x0009u || ly_is_hard_line_break_cp(cp) || cp == 0x1680u ||
           (cp >= 0x2000u && cp <= 0x200Au) || cp == 0x205Fu || cp == 0x3000u;
}

static bool ly_is_collapsible_space_cp(uint32_t cp)
{
    return cp == 0x0020u || cp == 0x0009u;
}

static bool ly_is_justify_space_cp(uint32_t cp)
{
    return cp == 0x0020u || cp == 0x00A0u || cp == 0x1361u;
}

static bool ly_is_cjk_justify_cp(uint32_t cp)
{
    return (cp >= 0x3000u && cp <= 0x30FFu) || (cp >= 0x31F0u && cp <= 0x31FFu) ||
           (cp >= 0x3400u && cp <= 0x4DBFu) || (cp >= 0x4E00u && cp <= 0x9FFFu) ||
           (cp >= 0xF900u && cp <= 0xFAFFu) || (cp >= 0xFE10u && cp <= 0xFE1Fu) ||
           (cp >= 0xFE30u && cp <= 0xFE4Fu) || (cp >= 0xFF01u && cp <= 0xFF60u) ||
           (cp >= 0xFFE0u && cp <= 0xFFE6u) || (cp >= 0x20000u && cp <= 0x323AFu);
}

static bool ly_is_sa_script(SBScript s)
{
    return s == SBScriptTHAI || s == SBScriptLAOO || s == SBScriptKHMR || s == SBScriptMYMR;
}

static bool ly_is_cursive_hb_script(hb_script_t s)
{
    return s == HB_SCRIPT_ARABIC || s == HB_SCRIPT_SYRIAC || s == HB_SCRIPT_NKO || s == HB_SCRIPT_MANDAIC ||
           s == HB_SCRIPT_MONGOLIAN || s == HB_SCRIPT_HANIFI_ROHINGYA || s == HB_SCRIPT_ADLAM;
}

static hb_script_t ly_sb_script_to_hb(SBScript s)
{
    SBUInt32 tag = SBScriptGetUnicodeTag(s);
    if (tag == 0u) return HB_SCRIPT_COMMON;
    return hb_script_from_iso15924_tag((hb_tag_t)tag);
}

/* ---- UAX #14 line break helper (also directly tested against official LineBreakTest.txt) ----- */

void lnv_text_compute_uax14_breaks_(const uint32_t *cps, size_t cp_count, const char *lang,
                                    LnvTextLineBreak mode, char *out_breaks)
{
    char eff_lang[96];
    size_t len = 0u;

    if (cp_count == 0u || cps == NULL || out_breaks == NULL) return;
    lnv_text_init_unibreak_once_();

    eff_lang[0] = '\0';
    if (lang != NULL && lang[0] != '\0') {
        len = strlen(lang);
        if (len >= sizeof(eff_lang) - 8u) len = sizeof(eff_lang) - 8u;
        memcpy(eff_lang, lang, len);
        eff_lang[len] = '\0';
        /* Strip caller-supplied "-strict" so `mode` is the single source of truth (RFC-0008 §3). */
        if (len >= 7u && strcmp(eff_lang + len - 7u, "-strict") == 0) {
            len -= 7u;
            eff_lang[len] = '\0';
        }
    }
    if (mode == LNV_TEXT_LINE_BREAK_STRICT) {
        if (len == 0u) {
            (void)snprintf(eff_lang, sizeof(eff_lang), "xx-strict");
        } else {
            (void)snprintf(eff_lang + len, sizeof(eff_lang) - len, "-strict");
        }
    }

    set_linebreaks_utf32((const utf32_t *)cps, cp_count, eff_lang[0] != '\0' ? eff_lang : NULL, out_breaks);
}

/* ---- Engine LRU shaping cache (Text §8, default 4 MiB, upem-unit HarfBuzz output) ------------ */

static uint64_t ly_hash_features(const LnvFontFeature *feats, uint32_t count)
{
    uint64_t h = 0x5348415045465431ull;
    uint32_t i;
    for (i = 0u; i < count; ++i) {
        h ^= lnv_hash_u64(((uint64_t)feats[i].tag << 32) | (uint64_t)feats[i].value);
        h = lnv_hash_u64(h ^ (uint64_t)i);
    }
    return h;
}

static void ly_shape_lru_unlink(LnvTextEngine *e, LnvTextShapeEntry_ *en)
{
    if (en->lru_prev != NULL) en->lru_prev->lru_next = en->lru_next;
    else e->shape_head = en->lru_next;
    if (en->lru_next != NULL) en->lru_next->lru_prev = en->lru_prev;
    else e->shape_tail = en->lru_prev;
    en->lru_prev = NULL;
    en->lru_next = NULL;
}

static void ly_shape_lru_push_front(LnvTextEngine *e, LnvTextShapeEntry_ *en)
{
    en->lru_prev = NULL;
    en->lru_next = e->shape_head;
    if (e->shape_head != NULL) e->shape_head->lru_prev = en;
    else e->shape_tail = en;
    e->shape_head = en;
}

static void ly_shape_evict_one(LnvTextEngine *e)
{
    LnvTextShapeEntry_ *v = e->shape_tail;
    uint32_t b;
    LnvTextShapeEntry_ **pp;
    if (v == NULL) return;

    ly_shape_lru_unlink(e, v);
    b = (uint32_t)v->hash & (e->shape_bucket_cap - 1u);
    pp = &e->shape_buckets[b];
    while (*pp != NULL) {
        if (*pp == v) {
            *pp = v->bucket_next;
            break;
        }
        pp = &(*pp)->bucket_next;
    }
    if (e->shape_bytes_used >= v->mem_bytes) e->shape_bytes_used -= v->mem_bytes;
    else e->shape_bytes_used = 0u;

    if (v->text_bytes != NULL && v->text_len > 0u) {
        lnv_free(e->alloc, v->text_bytes, (size_t)v->text_len, 1u);
    }
    if (v->glyphs != NULL && v->glyph_count > 0u) {
        lnv_free(e->alloc, v->glyphs, (size_t)v->glyph_count * sizeof(LnvTextShapedGlyph_),
                 LNV_TEXT_ALIGNOF(LnvTextShapedGlyph_));
    }
    lnv_free(e->alloc, v, sizeof(LnvTextShapeEntry_), LNV_TEXT_ALIGNOF(LnvTextShapeEntry_));
}

static bool ly_shape_cache_lookup(LnvTextEngine *e, uint64_t hash, uint32_t face_id, uint32_t hb_script,
                                  uint32_t hb_dir, uint64_t lang_hash, uint64_t feat_hash, uint32_t pre_len,
                                  uint32_t slice_len, const uint8_t *text_bytes, uint32_t text_len,
                                  const LnvAllocator *alloc, LnvTextShapedGlyph_ **out_glyphs, uint32_t *out_count)
{
    uint32_t b;
    LnvTextShapeEntry_ *cur;
    bool hit = false;

    *out_glyphs = NULL;
    *out_count = 0u;
    if (e->shape_buckets == NULL || e->shape_bucket_cap == 0u || e->shape_bytes_limit < 1024u) return false;

    lnv_mutex_lock(&e->shape_lock);
    b = (uint32_t)hash & (e->shape_bucket_cap - 1u);
    for (cur = e->shape_buckets[b]; cur != NULL; cur = cur->bucket_next) {
        if (cur->hash == hash && cur->face_id == face_id && cur->hb_script == hb_script && cur->hb_dir == hb_dir &&
            cur->lang_hash == lang_hash && cur->feat_hash == feat_hash && cur->pre_len == pre_len &&
            cur->slice_len == slice_len && cur->text_len == text_len &&
            (text_len == 0u || memcmp(cur->text_bytes, text_bytes, text_len) == 0)) {
            ly_shape_lru_unlink(e, cur);
            ly_shape_lru_push_front(e, cur);
            if (cur->glyph_count > 0u) {
                size_t bytes = (size_t)cur->glyph_count * sizeof(LnvTextShapedGlyph_);
                LnvTextShapedGlyph_ *copy =
                    (LnvTextShapedGlyph_ *)lnv_alloc(alloc, bytes, LNV_TEXT_ALIGNOF(LnvTextShapedGlyph_));
                if (copy != NULL) {
                    memcpy(copy, cur->glyphs, bytes);
                    *out_glyphs = copy;
                    *out_count = cur->glyph_count;
                    hit = true;
                }
            } else {
                hit = true;
            }
            break;
        }
    }
    lnv_mutex_unlock(&e->shape_lock);
    return hit;
}

static void ly_shape_cache_insert(LnvTextEngine *e, uint64_t hash, uint32_t face_id, uint32_t hb_script,
                                  uint32_t hb_dir, uint64_t lang_hash, uint64_t feat_hash, uint32_t pre_len,
                                  uint32_t slice_len, const uint8_t *text_bytes, uint32_t text_len,
                                  const LnvTextShapedGlyph_ *glyphs, uint32_t glyph_count)
{
    size_t gbytes = (size_t)glyph_count * sizeof(LnvTextShapedGlyph_);
    size_t mem_bytes = sizeof(LnvTextShapeEntry_) + (size_t)text_len + gbytes;
    uint32_t b;
    LnvTextShapeEntry_ *cur;
    LnvTextShapeEntry_ *en;

    if (e->shape_buckets == NULL || e->shape_bucket_cap == 0u || mem_bytes > e->shape_bytes_limit) return;

    lnv_mutex_lock(&e->shape_lock);
    b = (uint32_t)hash & (e->shape_bucket_cap - 1u);
    for (cur = e->shape_buckets[b]; cur != NULL; cur = cur->bucket_next) {
        if (cur->hash == hash && cur->face_id == face_id && cur->hb_script == hb_script && cur->hb_dir == hb_dir &&
            cur->lang_hash == lang_hash && cur->feat_hash == feat_hash && cur->pre_len == pre_len &&
            cur->slice_len == slice_len && cur->text_len == text_len &&
            (text_len == 0u || memcmp(cur->text_bytes, text_bytes, text_len) == 0)) {
            ly_shape_lru_unlink(e, cur);
            ly_shape_lru_push_front(e, cur);
            lnv_mutex_unlock(&e->shape_lock);
            return;
        }
    }

    while (e->shape_tail != NULL && e->shape_bytes_used + mem_bytes > e->shape_bytes_limit) {
        ly_shape_evict_one(e);
    }

    en = (LnvTextShapeEntry_ *)lnv_text_alloc_zero_(e->alloc, sizeof(LnvTextShapeEntry_),
                                                    LNV_TEXT_ALIGNOF(LnvTextShapeEntry_));
    if (en == NULL) {
        lnv_mutex_unlock(&e->shape_lock);
        return;
    }
    if (text_len > 0u) {
        en->text_bytes = (uint8_t *)lnv_alloc(e->alloc, text_len, 1u);
        if (en->text_bytes == NULL) {
            lnv_free(e->alloc, en, sizeof(LnvTextShapeEntry_), LNV_TEXT_ALIGNOF(LnvTextShapeEntry_));
            lnv_mutex_unlock(&e->shape_lock);
            return;
        }
        memcpy(en->text_bytes, text_bytes, text_len);
    }
    if (glyph_count > 0u) {
        en->glyphs = (LnvTextShapedGlyph_ *)lnv_alloc(e->alloc, gbytes, LNV_TEXT_ALIGNOF(LnvTextShapedGlyph_));
        if (en->glyphs == NULL) {
            if (en->text_bytes != NULL) lnv_free(e->alloc, en->text_bytes, text_len, 1u);
            lnv_free(e->alloc, en, sizeof(LnvTextShapeEntry_), LNV_TEXT_ALIGNOF(LnvTextShapeEntry_));
            lnv_mutex_unlock(&e->shape_lock);
            return;
        }
        memcpy(en->glyphs, glyphs, gbytes);
    }
    en->hash = hash;
    en->face_id = face_id;
    en->hb_script = hb_script;
    en->hb_dir = hb_dir;
    en->lang_hash = lang_hash;
    en->feat_hash = feat_hash;
    en->pre_len = pre_len;
    en->slice_len = slice_len;
    en->text_len = text_len;
    en->glyph_count = glyph_count;
    en->mem_bytes = mem_bytes;
    en->bucket_next = e->shape_buckets[b];
    e->shape_buckets[b] = en;
    ly_shape_lru_push_front(e, en);
    e->shape_bytes_used += mem_bytes;
    lnv_mutex_unlock(&e->shape_lock);
}

/* HarfBuzz reads up to CONTEXT_LENGTH (5) codepoints of pre-/post-context around a shaped item. */
#define LY_SHAPE_CTX_CP 5u

/* Shape codepoints[cp_start..cp_end) with surrounding paragraph/line context [ctx_start..ctx_end)
 * into upem-unit LnvTextShapedGlyph_ array (caller frees). */
#define LY_NO_LIGATURES_COUNT 2u

/* letter_spacing separates the characters of a style, so the ligatures that are only for looks have to go (CSS Text 3
 * §8.2): one glyph for "fi" has no place for the space between them. Joined scripts have no spacing and keep theirs. */
static bool ly_style_is_spaced(const LnvTextStyle *st, hb_script_t hb_script)
{
    return st->letter_spacing != 0.0f && !ly_is_cursive_hb_script(hb_script);
}

static LnvResult ly_shape_slice(LnvTextEngine *engine, hb_buffer_t *hb_buf, const LnvFontFace *face,
                                const char *orig_text, const uint32_t *cps, const size_t *byte_starts,
                                size_t ctx_start, size_t ctx_end, size_t cp_start, size_t cp_end,
                                hb_script_t hb_script, hb_direction_t hb_dir, const char *lang,
                                const LnvFontFeature *features, uint32_t feature_count, bool no_ligatures,
                                LnvTextShapedGlyph_ **out_glyphs, uint32_t *out_count)
{
    size_t pre_start, post_end;
    size_t pre_byte, base_byte, end_byte, post_byte;
    size_t pre_len, raw_len, total_len;
    bool use_cache = false;
    uint64_t lang_h = 0u, feat_h = 0u, key_h = 0u;
    size_t i;
    hb_feature_t stack_feats[LY_NO_LIGATURES_COUNT + 16u];
    hb_feature_t *hb_feats = NULL;
    uint32_t hb_feat_count = 0u;
    unsigned int ng = 0u;
    hb_glyph_info_t *infos;
    hb_glyph_position_t *pos;
    LnvTextShapedGlyph_ *out = NULL;

    *out_glyphs = NULL;
    *out_count = 0u;
    if (face == NULL || cp_start >= cp_end) return LNV_OK;

    if (ctx_start > cp_start) ctx_start = cp_start;
    if (ctx_end < cp_end) ctx_end = cp_end;
    pre_start = (cp_start - ctx_start > LY_SHAPE_CTX_CP) ? (cp_start - LY_SHAPE_CTX_CP) : ctx_start;
    post_end = (ctx_end - cp_end > LY_SHAPE_CTX_CP) ? (cp_end + LY_SHAPE_CTX_CP) : ctx_end;

    pre_byte = byte_starts[pre_start];
    base_byte = byte_starts[cp_start];
    end_byte = byte_starts[cp_end];
    post_byte = byte_starts[post_end];
    pre_len = base_byte - pre_byte;
    raw_len = end_byte - base_byte;
    total_len = post_byte - pre_byte;

    if (raw_len > 0u && raw_len <= LNV_TEXT_SHAPE_CACHE_MAX_INPUT_BYTES &&
        total_len <= (LNV_TEXT_SHAPE_CACHE_MAX_INPUT_BYTES + LY_SHAPE_CTX_CP * 8u) && orig_text != NULL) {
        use_cache = true;
        for (i = pre_start; i < post_end; ++i) {
            if (cps[i] == LNV_REPLACEMENT_CHAR) {
                use_cache = false;
                break;
            }
        }
    }
    if (use_cache) {
        const char *lstr = lang != NULL ? lang : "";
        lang_h = lnv_hash_bytes(lstr, strlen(lstr), 0x4C414E4748415348ull);
        feat_h = ly_hash_features(features, feature_count);
        if (no_ligatures) feat_h = lnv_hash_u64(feat_h);
        key_h = lnv_hash_bytes(orig_text + pre_byte, total_len, 0x53484150454B4559ull);
        key_h = lnv_hash_u64(key_h ^ ((uint64_t)pre_len << 32) ^ (uint64_t)raw_len);
        key_h = lnv_hash_u64(key_h ^ ((uint64_t)face->id << 32) ^ (uint64_t)hb_script ^ ((uint64_t)hb_dir << 56));
        key_h = lnv_hash_u64(key_h ^ lang_h ^ feat_h);

        if (ly_shape_cache_lookup(engine, key_h, face->id, (uint32_t)hb_script, (uint32_t)hb_dir, lang_h, feat_h,
                                  (uint32_t)pre_len, (uint32_t)raw_len, (const uint8_t *)(orig_text + pre_byte),
                                  (uint32_t)total_len, engine->alloc, out_glyphs, out_count)) {
            return LNV_OK;
        }
    }

    hb_buffer_clear_contents(hb_buf);
    hb_buffer_set_direction(hb_buf, hb_dir);
    hb_buffer_set_script(hb_buf, hb_script);
    if (lang != NULL && lang[0] != '\0') {
        hb_buffer_set_language(hb_buf, hb_language_from_string(lang, -1));
    }
    hb_buffer_set_cluster_level(hb_buf, HB_BUFFER_CLUSTER_LEVEL_MONOTONE_GRAPHEMES);

    hb_buffer_add_codepoints(hb_buf, (const hb_codepoint_t *)(cps + pre_start), (int)(post_end - pre_start),
                             (unsigned int)(cp_start - pre_start), (int)(cp_end - cp_start));

    if (features == NULL) feature_count = 0u;
    if (feature_count > 0u || no_ligatures) {
        uint32_t fi;
        if (feature_count <= 16u) {
            hb_feats = stack_feats;
        } else {
            size_t fb = 0u;
            if (lnv_add_overflow_size((size_t)feature_count, LY_NO_LIGATURES_COUNT, &fb) ||
                lnv_mul_overflow_size(fb, sizeof(hb_feature_t), &fb)) {
                return LNV_ERR_OUT_OF_MEMORY;
            }
            hb_feats = (hb_feature_t *)lnv_alloc(engine->alloc, fb, LNV_TEXT_ALIGNOF(hb_feature_t));
            if (hb_feats == NULL) return LNV_ERR_OUT_OF_MEMORY;
        }
        /* The features of the style come last, so one that names a ligature has its way. */
        if (no_ligatures) {
            hb_feats[0].tag = HB_TAG('l', 'i', 'g', 'a');
            hb_feats[1].tag = HB_TAG('c', 'l', 'i', 'g');
            hb_feats[0].value = hb_feats[1].value = 0u;
            hb_feat_count = LY_NO_LIGATURES_COUNT;
        }
        for (fi = 0u; fi < feature_count; ++fi) {
            hb_feats[hb_feat_count].tag = (hb_tag_t)features[fi].tag;
            hb_feats[hb_feat_count].value = features[fi].value;
            hb_feat_count++;
        }
        for (fi = 0u; fi < hb_feat_count; ++fi) {
            hb_feats[fi].start = 0u;
            hb_feats[fi].end = (unsigned int)-1;
        }
    }

    hb_shape(face->hb_font, hb_buf, hb_feats, hb_feat_count);

    if (hb_feats != NULL && hb_feats != stack_feats) {
        lnv_free(engine->alloc, hb_feats, ((size_t)feature_count + LY_NO_LIGATURES_COUNT) * sizeof(hb_feature_t),
                 LNV_TEXT_ALIGNOF(hb_feature_t));
    }

    infos = hb_buffer_get_glyph_infos(hb_buf, &ng);
    pos = hb_buffer_get_glyph_positions(hb_buf, &ng);
    if (ng > 0u) {
        size_t ob = 0u;
        unsigned int gi;
        if (lnv_mul_overflow_size((size_t)ng, sizeof(LnvTextShapedGlyph_), &ob)) return LNV_ERR_OUT_OF_MEMORY;
        out = (LnvTextShapedGlyph_ *)lnv_alloc(engine->alloc, ob, LNV_TEXT_ALIGNOF(LnvTextShapedGlyph_));
        if (out == NULL) return LNV_ERR_OUT_OF_MEMORY;
        for (gi = 0u; gi < ng; ++gi) {
            size_t cp_idx = pre_start + (size_t)infos[gi].cluster;
            if (cp_idx < cp_start) cp_idx = cp_start;
            if (cp_idx >= cp_end) cp_idx = cp_end - 1u;
            out[gi].glyph_id = (uint32_t)infos[gi].codepoint;
            out[gi].x_advance = (int32_t)pos[gi].x_advance;
            out[gi].y_advance = (int32_t)pos[gi].y_advance;
            out[gi].x_offset = (int32_t)pos[gi].x_offset;
            out[gi].y_offset = (int32_t)pos[gi].y_offset;
            out[gi].cluster_delta = (uint32_t)(byte_starts[cp_idx] - base_byte);
        }
    }

    if (use_cache) {
        ly_shape_cache_insert(engine, key_h, face->id, (uint32_t)hb_script, (uint32_t)hb_dir, lang_h, feat_h,
                              (uint32_t)pre_len, (uint32_t)raw_len, (const uint8_t *)(orig_text + pre_byte),
                              (uint32_t)total_len, out, (uint32_t)ng);
    }

    *out_glyphs = out;
    *out_count = (uint32_t)ng;
    return LNV_OK;
}

/* ---- What of a style is only for drawing ------------------------------------------------------ */

static bool ly_same_text(const char *a, const char *b)
{
    return a == b || strcmp(a != NULL ? a : "", b != NULL ? b : "") == 0;
}

/* True if text in the one has the glyphs of text in the other, in the same places: they differ in colours and lines at most. Such a
 * change does not cut a word (KI-072); who emits the glyphs looks up the style of each (LyParaEmitCtx_.cp_styles). */
static bool ly_same_shape(const LnvTextStyle *styles, uint32_t ia, uint32_t ib)
{
    const LnvTextStyle *a = &styles[ia], *b = &styles[ib];
    uint32_t i;
    if (ia == ib) return true;
    if (a->size != b->size || a->letter_spacing != b->letter_spacing || a->feature_count != b->feature_count ||
        a->font.weight != b->font.weight || a->font.style != b->font.style || a->font.stretch != b->font.stretch ||
        a->font.variation_count != b->font.variation_count || !ly_same_text(a->font.family, b->font.family) ||
        !ly_same_text(a->lang, b->lang)) {
        return false;
    }
    for (i = 0u; i < a->feature_count; ++i) {
        if (a->features[i].tag != b->features[i].tag || a->features[i].value != b->features[i].value) return false;
    }
    for (i = 0u; i < a->font.variation_count; ++i) {
        if (a->font.variations[i].tag != b->font.variations[i].tag || a->font.variations[i].value != b->font.variations[i].value) return false;
    }
    return true;
}

/* ---- Growable internal builders -------------------------------------------------------------- */

typedef struct LyCluster_ {
    size_t cp_start;
    size_t cp_end;
    uint32_t style_idx;
    uint32_t item_idx;
    float advance;
    uint8_t break_after; /* 0 = none, 1 = allow, 2 = must */
    bool is_space;
    bool is_tab;
    bool is_hard_break;
    bool is_ignorable;
} LyCluster_;

typedef struct LyItemRun_ {
    size_t cp_start;
    size_t cp_end;
    uint32_t style_idx;          /* of its first character; the others may have other colours (ly_same_shape) */
    const LnvFontFace *face;
    uint32_t synthesis;
    uint8_t bidi_level;
    hb_script_t hb_script;
    bool is_tab;
    bool is_hard_break;
    LnvTextShapedGlyph_ *glyphs; /* pre-shaped upem glyphs for the full item run */
    uint32_t glyph_count;
} LyItemRun_;

typedef struct LyLineDraft_ {
    size_t cp_start;
    size_t cp_end;       /* full logical end (incl. trailing separator) */
    size_t vis_cp_end;   /* visual shaping end (excl. trailing separator / trimmed for ellipsis) */
    size_t c0;           /* first cluster index in paragraph */
    size_t vis_c1;       /* exclusive cluster index of visual end */
    float raw_width;     /* sum of cluster advances in [c0, vis_c1) */
    uint32_t para_index;
    bool rtl;
    bool soft_wrapped;
    bool has_ellipsis;
    uint32_t ellipsis_style;
} LyLineDraft_;

typedef struct LyBuilder_ {
    const LnvAllocator *alloc;
    LnvTextLine *lines;
    uint32_t line_count;
    uint32_t line_cap;

    LnvTextRunInternal_ *runs;
    uint32_t run_count;
    uint32_t run_cap;

    uint32_t *glyphs;
    LnvVec2 *positions;
    size_t *glyph_clusters;
    float *glyph_advances;
    uint32_t glyph_count;
    uint32_t glyph_cap;

    LnvTextDecorationRect *decs;
    uint32_t *dec_lines;
    uint32_t dec_count;
    uint32_t dec_cap;
    uint64_t perf_scan_steps;
} LyBuilder_;

static void ly_builder_free(LyBuilder_ *b)
{
    if (b->perf_scan_steps > 0u) {
        lnv_text_perf_add_layout_scan_steps_(b->perf_scan_steps);
    }
    if (b->lines != NULL) {
        lnv_free(b->alloc, b->lines, (size_t)b->line_cap * sizeof(LnvTextLine), LNV_TEXT_ALIGNOF(LnvTextLine));
    }
    if (b->runs != NULL) {
        lnv_free(b->alloc, b->runs, (size_t)b->run_cap * sizeof(LnvTextRunInternal_),
                 LNV_TEXT_ALIGNOF(LnvTextRunInternal_));
    }
    if (b->glyphs != NULL) {
        lnv_free(b->alloc, b->glyphs, (size_t)b->glyph_cap * sizeof(uint32_t), LNV_TEXT_ALIGNOF(uint32_t));
    }
    if (b->positions != NULL) {
        lnv_free(b->alloc, b->positions, (size_t)b->glyph_cap * sizeof(LnvVec2), LNV_TEXT_ALIGNOF(LnvVec2));
    }
    if (b->glyph_clusters != NULL) {
        lnv_free(b->alloc, b->glyph_clusters, (size_t)b->glyph_cap * sizeof(size_t), LNV_TEXT_ALIGNOF(size_t));
    }
    if (b->glyph_advances != NULL) {
        lnv_free(b->alloc, b->glyph_advances, (size_t)b->glyph_cap * sizeof(float), LNV_TEXT_ALIGNOF(float));
    }
    if (b->decs != NULL) {
        lnv_free(b->alloc, b->decs, (size_t)b->dec_cap * sizeof(LnvTextDecorationRect),
                 LNV_TEXT_ALIGNOF(LnvTextDecorationRect));
    }
    if (b->dec_lines != NULL) {
        lnv_free(b->alloc, b->dec_lines, (size_t)b->dec_cap * sizeof(uint32_t), LNV_TEXT_ALIGNOF(uint32_t));
    }
    memset(b, 0, sizeof(*b));
}

static LnvResult ly_builder_reserve_glyphs(LyBuilder_ *b, uint32_t add)
{
    uint32_t need, nc;
    uint32_t *ng;
    LnvVec2 *np;
    size_t *ncl;
    float *na;
    size_t og, ngb, op, npb, ocl, nclb, oa, nab;

    if (add == 0u) return LNV_OK;
    if (b->glyph_count > UINT32_MAX - add) return LNV_ERR_OUT_OF_MEMORY;
    need = b->glyph_count + add;
    if (need <= b->glyph_cap) return LNV_OK;

    nc = b->glyph_cap == 0u ? 64u : b->glyph_cap;
    while (nc < need) {
        if (nc > UINT32_MAX / 2u) {
            nc = need;
            break;
        }
        nc *= 2u;
    }

    if (lnv_mul_overflow_size((size_t)nc, sizeof(uint32_t), &ngb) ||
        lnv_mul_overflow_size((size_t)nc, sizeof(LnvVec2), &npb) ||
        lnv_mul_overflow_size((size_t)nc, sizeof(size_t), &nclb) ||
        lnv_mul_overflow_size((size_t)nc, sizeof(float), &nab)) {
        return LNV_ERR_OUT_OF_MEMORY;
    }

    ng = (uint32_t *)lnv_alloc(b->alloc, ngb, LNV_TEXT_ALIGNOF(uint32_t));
    np = (LnvVec2 *)lnv_alloc(b->alloc, npb, LNV_TEXT_ALIGNOF(LnvVec2));
    ncl = (size_t *)lnv_alloc(b->alloc, nclb, LNV_TEXT_ALIGNOF(size_t));
    na = (float *)lnv_alloc(b->alloc, nab, LNV_TEXT_ALIGNOF(float));
    if (ng == NULL || np == NULL || ncl == NULL || na == NULL) {
        if (ng != NULL) lnv_free(b->alloc, ng, ngb, LNV_TEXT_ALIGNOF(uint32_t));
        if (np != NULL) lnv_free(b->alloc, np, npb, LNV_TEXT_ALIGNOF(LnvVec2));
        if (ncl != NULL) lnv_free(b->alloc, ncl, nclb, LNV_TEXT_ALIGNOF(size_t));
        if (na != NULL) lnv_free(b->alloc, na, nab, LNV_TEXT_ALIGNOF(float));
        return LNV_ERR_OUT_OF_MEMORY;
    }

    og = (size_t)b->glyph_cap * sizeof(uint32_t);
    op = (size_t)b->glyph_cap * sizeof(LnvVec2);
    ocl = (size_t)b->glyph_cap * sizeof(size_t);
    oa = (size_t)b->glyph_cap * sizeof(float);
    if (b->glyph_count > 0u) {
        memcpy(ng, b->glyphs, (size_t)b->glyph_count * sizeof(uint32_t));
        memcpy(np, b->positions, (size_t)b->glyph_count * sizeof(LnvVec2));
        memcpy(ncl, b->glyph_clusters, (size_t)b->glyph_count * sizeof(size_t));
        memcpy(na, b->glyph_advances, (size_t)b->glyph_count * sizeof(float));
    }
    if (b->glyphs != NULL) lnv_free(b->alloc, b->glyphs, og, LNV_TEXT_ALIGNOF(uint32_t));
    if (b->positions != NULL) lnv_free(b->alloc, b->positions, op, LNV_TEXT_ALIGNOF(LnvVec2));
    if (b->glyph_clusters != NULL) lnv_free(b->alloc, b->glyph_clusters, ocl, LNV_TEXT_ALIGNOF(size_t));
    if (b->glyph_advances != NULL) lnv_free(b->alloc, b->glyph_advances, oa, LNV_TEXT_ALIGNOF(float));

    b->glyphs = ng;
    b->positions = np;
    b->glyph_clusters = ncl;
    b->glyph_advances = na;
    b->glyph_cap = nc;
    return LNV_OK;
}

static LnvResult ly_builder_push_line(LyBuilder_ *b, const LnvTextLine *line, uint32_t *out_idx)
{
    if (b->line_count == b->line_cap) {
        uint32_t nc = b->line_cap == 0u ? 8u : b->line_cap * 2u;
        size_t ob = (size_t)b->line_cap * sizeof(LnvTextLine);
        size_t nb = 0u;
        LnvTextLine *na;
        if (lnv_mul_overflow_size((size_t)nc, sizeof(LnvTextLine), &nb)) return LNV_ERR_OUT_OF_MEMORY;
        na = (LnvTextLine *)lnv_alloc(b->alloc, nb, LNV_TEXT_ALIGNOF(LnvTextLine));
        if (na == NULL) return LNV_ERR_OUT_OF_MEMORY;
        if (b->lines != NULL) {
            memcpy(na, b->lines, ob);
            lnv_free(b->alloc, b->lines, ob, LNV_TEXT_ALIGNOF(LnvTextLine));
        }
        b->lines = na;
        b->line_cap = nc;
    }
    if (out_idx != NULL) *out_idx = b->line_count;
    b->lines[b->line_count++] = *line;
    return LNV_OK;
}

static LnvResult ly_builder_push_run(LyBuilder_ *b, const LnvTextRunInternal_ *run)
{
    if (b->run_count == b->run_cap) {
        uint32_t nc = b->run_cap == 0u ? 16u : b->run_cap * 2u;
        size_t ob = (size_t)b->run_cap * sizeof(LnvTextRunInternal_);
        size_t nb = 0u;
        LnvTextRunInternal_ *na;
        if (lnv_mul_overflow_size((size_t)nc, sizeof(LnvTextRunInternal_), &nb)) return LNV_ERR_OUT_OF_MEMORY;
        na = (LnvTextRunInternal_ *)lnv_alloc(b->alloc, nb, LNV_TEXT_ALIGNOF(LnvTextRunInternal_));
        if (na == NULL) return LNV_ERR_OUT_OF_MEMORY;
        if (b->runs != NULL) {
            memcpy(na, b->runs, ob);
            lnv_free(b->alloc, b->runs, ob, LNV_TEXT_ALIGNOF(LnvTextRunInternal_));
        }
        b->runs = na;
        b->run_cap = nc;
    }
    b->runs[b->run_count++] = *run;
    return LNV_OK;
}

static LnvResult ly_builder_push_dec(LyBuilder_ *b, uint32_t line_idx, const LnvTextDecorationRect *dec)
{
    /* Merge adjacent identical-style decorations on the same line (RFC-0008 §5). */
    if (b->dec_count > 0u && b->dec_lines[b->dec_count - 1u] == line_idx) {
        LnvTextDecorationRect *prev = &b->decs[b->dec_count - 1u];
        if (prev->style == dec->style && prev->color.r == dec->color.r && prev->color.g == dec->color.g &&
            prev->color.b == dec->color.b && prev->color.a == dec->color.a &&
            fabsf(prev->rect.y - dec->rect.y) < 0.05f && fabsf(prev->rect.h - dec->rect.h) < 0.05f &&
            fabsf(prev->thickness - dec->thickness) < 0.05f &&
            fabsf((prev->rect.x + prev->rect.w) - dec->rect.x) < 0.25f) {
            prev->rect.w = (dec->rect.x + dec->rect.w) - prev->rect.x;
            return LNV_OK;
        }
    }
    if (b->dec_count == b->dec_cap) {
        uint32_t nc = b->dec_cap == 0u ? 8u : b->dec_cap * 2u;
        size_t ob = (size_t)b->dec_cap * sizeof(LnvTextDecorationRect);
        size_t ol = (size_t)b->dec_cap * sizeof(uint32_t);
        size_t nb = 0u, nl = 0u;
        LnvTextDecorationRect *na;
        uint32_t *nli;
        if (lnv_mul_overflow_size((size_t)nc, sizeof(LnvTextDecorationRect), &nb) ||
            lnv_mul_overflow_size((size_t)nc, sizeof(uint32_t), &nl)) {
            return LNV_ERR_OUT_OF_MEMORY;
        }
        na = (LnvTextDecorationRect *)lnv_alloc(b->alloc, nb, LNV_TEXT_ALIGNOF(LnvTextDecorationRect));
        nli = (uint32_t *)lnv_alloc(b->alloc, nl, LNV_TEXT_ALIGNOF(uint32_t));
        if (na == NULL || nli == NULL) {
            if (na != NULL) lnv_free(b->alloc, na, nb, LNV_TEXT_ALIGNOF(LnvTextDecorationRect));
            if (nli != NULL) lnv_free(b->alloc, nli, nl, LNV_TEXT_ALIGNOF(uint32_t));
            return LNV_ERR_OUT_OF_MEMORY;
        }
        if (b->decs != NULL) {
            memcpy(na, b->decs, ob);
            lnv_free(b->alloc, b->decs, ob, LNV_TEXT_ALIGNOF(LnvTextDecorationRect));
        }
        if (b->dec_lines != NULL) {
            memcpy(nli, b->dec_lines, ol);
            lnv_free(b->alloc, b->dec_lines, ol, LNV_TEXT_ALIGNOF(uint32_t));
        }
        b->decs = na;
        b->dec_lines = nli;
        b->dec_cap = nc;
    }
    b->dec_lines[b->dec_count] = line_idx;
    b->decs[b->dec_count++] = *dec;
    return LNV_OK;
}

/* ---- Ellipsis shaping helper ----------------------------------------------------------------- */

static LnvResult ly_shape_ellipsis(LnvTextEngine *engine, LnvFontCollection *fonts, hb_buffer_t *hb_buf,
                                   const LnvTextStyle *st, const char *lang, bool rtl, const LnvFontFace **out_face,
                                   uint32_t *out_synth, LnvTextShapedGlyph_ **out_glyphs, uint32_t *out_count,
                                   float *out_width)
{
    static const uint32_t cp_ellipsis[1] = {0x2026u};
    static const size_t bs_ellipsis[2] = {0u, 3u};
    static const char utf8_ellipsis[4] = "\xE2\x80\xA6";
    static const uint32_t cp_dots[3] = {'.', '.', '.'};
    static const size_t bs_dots[4] = {0u, 1u, 2u, 3u};
    static const char utf8_dots[4] = "...";
    LnvTextMatchResult_ m;
    hb_codepoint_t gid = 0u;
    bool has_u2026 = false;
    LnvResult r;
    float scale, w = 0.0f;
    uint32_t i;

    *out_face = NULL;
    *out_synth = 0u;
    *out_glyphs = NULL;
    *out_count = 0u;
    *out_width = 0.0f;

    m = lnv_text_match_font_(fonts, &st->font, lang, st->size);
    if (m.face != NULL && hb_font_get_nominal_glyph(m.face->hb_font, 0x2026u, &gid) != 0 && gid != 0u) {
        has_u2026 = true;
    } else {
        /* Try fallback for U+2026 first; if unavailable, fall back to "..." in primary font (RFC-0008 §4). */
        LnvTextMatchResult_ fb = lnv_text_resolve_cluster_font_(fonts, &st->font, lang, st->size, cp_ellipsis, 1u);
        if (fb.face != NULL && hb_font_get_nominal_glyph(fb.face->hb_font, 0x2026u, &gid) != 0 && gid != 0u) {
            m = fb;
            has_u2026 = true;
        }
    }
    if (m.face == NULL) return LNV_OK;

    if (has_u2026) {
        r = ly_shape_slice(engine, hb_buf, m.face, utf8_ellipsis, cp_ellipsis, bs_ellipsis, 0u, 1u, 0u, 1u,
                           HB_SCRIPT_COMMON, rtl ? HB_DIRECTION_RTL : HB_DIRECTION_LTR, lang, st->features,
                           st->feature_count, false, out_glyphs, out_count);
    } else {
        r = ly_shape_slice(engine, hb_buf, m.face, utf8_dots, cp_dots, bs_dots, 0u, 3u, 0u, 3u, HB_SCRIPT_COMMON,
                           rtl ? HB_DIRECTION_RTL : HB_DIRECTION_LTR, lang, st->features, st->feature_count,
                           false, out_glyphs, out_count);
    }
    if (r != LNV_OK) return r;

    scale = st->size / (float)m.face->upem;
    for (i = 0u; i < *out_count; ++i) {
        w += (float)(*out_glyphs)[i].x_advance * scale;
    }
    *out_face = m.face;
    *out_synth = m.synthesis;
    *out_width = w;
    return LNV_OK;
}

/* ---- Space advance helper for tab stops ------------------------------------------------------ */

static float ly_compute_tab_stop(LnvFontCollection *fonts, const LnvTextStyle *st0, const char *lang,
                                 uint32_t tab_size)
{
    uint32_t spaces = tab_size == 0u ? 8u : tab_size;
    float sp_w = st0->size * 0.25f;
    LnvTextMatchResult_ m = lnv_text_match_font_(fonts, &st0->font, lang, st0->size);
    if (m.face != NULL) {
        hb_codepoint_t gid = 0u;
        if (hb_font_get_nominal_glyph(m.face->hb_font, (hb_codepoint_t)' ', &gid) != 0) {
            hb_position_t adv = hb_font_get_glyph_h_advance(m.face->hb_font, gid);
            if (adv > 0) sp_w = (float)adv * (st0->size / (float)m.face->upem);
        }
    }
    if (sp_w < 1.0f) sp_w = 1.0f;
    return sp_w * (float)spaces;
}

/* ---- Emit a shaped run + accumulate line metrics & decorations ------------------------------- */

static LnvResult ly_emit_shaped_run(LyBuilder_ *b, uint32_t line_idx, const LnvFontFace *face, uint32_t synthesis,
                                    uint32_t style_idx, const LnvTextStyle *st, uint8_t bidi_level,
                                    hb_script_t hb_script, bool is_ellipsis, size_t run_byte_start,
                                    size_t run_byte_end, size_t shaped_byte_start, const LnvTextShapedGlyph_ *sg,
                                    uint32_t ng, float *io_pen_x, uint32_t *io_missing_glyphs, const uint32_t *cps, const size_t *byte_starts,
                                    size_t cp_start, size_t cp_end)
{
    LnvResult r;
    float scale, pen_x, x_min, x_max;
    uint32_t gi, g_off;
    bool apply_ls = !is_ellipsis && ly_style_is_spaced(st, hb_script);
    LnvTextRunInternal_ run;

    if (face == NULL || ng == 0u) return LNV_OK;

    r = ly_builder_reserve_glyphs(b, ng);
    if (r != LNV_OK) return r;

    scale = st->size / (float)face->upem;
    g_off = b->glyph_count;
    pen_x = *io_pen_x;
    x_min = pen_x;

    for (gi = 0u; gi < ng; ++gi) {
        float adv = (float)sg[gi].x_advance * scale;
        float xoff = (float)sg[gi].x_offset * scale;
        float yoff = (float)sg[gi].y_offset * scale;
        size_t cl_byte = is_ellipsis ? run_byte_start : (shaped_byte_start + (size_t)sg[gi].cluster_delta);

        /* Letter spacing: DIP after each grapheme cluster (skip inside cursive joins, RFC-0008 §3). */
        if (apply_ls) {
            bool is_cluster_last = (gi + 1u == ng) || (sg[gi + 1u].cluster_delta != sg[gi].cluster_delta);
            if (is_cluster_last) adv += st->letter_spacing;
        }

        b->glyphs[g_off + gi] = sg[gi].glyph_id;
        /* Store baseline-relative y offset (-yoff) here; baseline is added once line height is finalized. */
        b->positions[g_off + gi] = lnv_vec2(pen_x + xoff, -yoff);
        b->glyph_clusters[g_off + gi] = cl_byte;
        b->glyph_advances[g_off + gi] = adv;
        pen_x += adv;

        /* Count drawn .notdef glyphs for non-whitespace/non-ignorable codepoints (RFC-0008 §5). */
        if (!is_ellipsis && sg[gi].glyph_id == 0u && io_missing_glyphs != NULL && cps != NULL && byte_starts != NULL) {
            size_t lo = cp_start, hi = cp_end;
            bool visible = false;
            while (lo < hi) {
                size_t mid = lo + (hi - lo) / 2u;
                b->perf_scan_steps++;
                if (byte_starts[mid] < cl_byte) lo = mid + 1u;
                else hi = mid;
            }
            if (lo < cp_end && byte_starts[lo] == cl_byte) {
                if (!ly_is_whitespace_cp(cps[lo]) && !ly_is_default_ignorable(cps[lo])) visible = true;
            }
            if (visible) (*io_missing_glyphs)++;
        }
    }
    b->glyph_count += ng;
    x_max = pen_x;
    *io_pen_x = pen_x;

    memset(&run, 0, sizeof(run));
    run.pub.face = face;
    run.pub.size = st->size;
    run.pub.synthesis = synthesis;
    run.pub.style = style_idx;
    run.pub.color = st->color;
    run.pub.bidi_level = bidi_level;
    run.pub.line = line_idx;
    run.pub.glyph_count = ng;
    run.pub.text_start = run_byte_start;
    run.pub.text_end = run_byte_end;
    run.glyph_offset = g_off;
    run.x_min = x_min;
    run.x_max = x_max;
    run.is_ellipsis = is_ellipsis;
    return ly_builder_push_run(b, &run);
}

/* ---- Main paragraph layout entry point (RFC-0008 §4) ----------------------------------------- */

static LnvResult ly_validate_desc(LnvTextEngine *engine, const LnvTextLayoutDesc *desc, size_t *out_text_len)
{
    size_t tlen;
    uint32_t i;

    if (engine == NULL || desc == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!LNV_DESC_HAS(desc, LnvTextLayoutDesc, tab_size)) {
        return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT, "lnv_text_layout_create: desc->size %u is too small",
                              (unsigned)desc->size);
    }
    if (desc->fonts != NULL && desc->fonts->engine != engine) {
        return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT,
                              "lnv_text_layout_create: font collection belongs to a different LnvTextEngine");
    }
    if (desc->text_len == SIZE_MAX) {
        const char *nul;
        if (desc->text == NULL) {
            return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT,
                                  "lnv_text_layout_create: text is NULL with text_len=SIZE_MAX");
        }
        nul = (const char *)memchr(desc->text, '\0', (size_t)LNV_TEXT_MAX_LAYOUT_BYTES + 1u);
        if (nul == NULL) {
            return lnv_text_fail_(engine, LNV_ERR_LIMIT_EXCEEDED,
                                  "lnv_text_layout_create: text exceeds LNV_TEXT_MAX_LAYOUT_BYTES");
        }
        tlen = (size_t)(nul - desc->text);
    } else {
        tlen = desc->text_len;
        if (tlen > 0u && desc->text == NULL) {
            return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT,
                                  "lnv_text_layout_create: text is NULL with text_len > 0");
        }
        if (tlen > (size_t)LNV_TEXT_MAX_LAYOUT_BYTES) {
            return lnv_text_fail_(engine, LNV_ERR_LIMIT_EXCEEDED,
                                  "lnv_text_layout_create: text_len %zu exceeds LNV_TEXT_MAX_LAYOUT_BYTES", tlen);
        }
    }

    if (desc->styles == NULL || desc->style_count == 0u || desc->style_count > LNV_TEXT_MAX_STYLES) {
        return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT, "lnv_text_layout_create: invalid style_count %u",
                              (unsigned)desc->style_count);
    }
    for (i = 0u; i < desc->style_count; ++i) {
        const LnvTextStyle *st = &desc->styles[i];
        if (ly_is_bad_float(st->size) || !(st->size > 0.0f)) {
            return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT,
                                  "lnv_text_layout_create: styles[%u].size must be finite and > 0", (unsigned)i);
        }
        if (ly_is_bad_float(st->letter_spacing)) {
            return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT,
                                  "lnv_text_layout_create: styles[%u].letter_spacing is NaN/Inf", (unsigned)i);
        }
        if (ly_is_bad_float(st->font.stretch) || st->font.stretch < 0.0f) {
            return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT,
                                  "lnv_text_layout_create: styles[%u].font.stretch is invalid", (unsigned)i);
        }
        if (st->font.style > LNV_FONT_STYLE_OBLIQUE) {
            return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT,
                                  "lnv_text_layout_create: styles[%u].font.style %u is invalid", (unsigned)i,
                                  (unsigned)st->font.style);
        }
        if (st->font.variation_count > 0u && st->font.variations == NULL) {
            return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT,
                                  "lnv_text_layout_create: styles[%u].font.variations is NULL", (unsigned)i);
        }
        {
            uint32_t vi;
            for (vi = 0u; vi < st->font.variation_count; ++vi) {
                if (ly_is_bad_float(st->font.variations[vi].value)) {
                    return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT,
                                          "lnv_text_layout_create: styles[%u].font.variations[%u] is NaN/Inf",
                                          (unsigned)i, (unsigned)vi);
                }
            }
        }
        if (st->feature_count > 0u && st->features == NULL) {
            return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT,
                                  "lnv_text_layout_create: styles[%u].features is NULL", (unsigned)i);
        }
        if ((st->decoration & ~(uint32_t)(LNV_TEXT_UNDERLINE | LNV_TEXT_STRIKETHROUGH | LNV_TEXT_OVERLINE)) != 0u) {
            return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT,
                                  "lnv_text_layout_create: styles[%u].decoration 0x%x is invalid", (unsigned)i,
                                  (unsigned)st->decoration);
        }
        if (st->decoration_style > LNV_TEXT_DECORATION_DOUBLE) {
            return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT,
                                  "lnv_text_layout_create: styles[%u].decoration_style %u is invalid", (unsigned)i,
                                  (unsigned)st->decoration_style);
        }
        if (ly_is_bad_float(st->decoration_thickness) || st->decoration_thickness < 0.0f) {
            return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT,
                                  "lnv_text_layout_create: styles[%u].decoration_thickness is invalid", (unsigned)i);
        }
        if (ly_is_bad_float(st->decoration_offset)) {
            return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT,
                                  "lnv_text_layout_create: styles[%u].decoration_offset is NaN/Inf", (unsigned)i);
        }
    }

    if (desc->runs != NULL) {
        if (tlen == 0u) {
            if (desc->run_count > 1u) {
                return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT,
                                      "lnv_text_layout_create: too many runs for empty text");
            }
            if (desc->run_count == 1u &&
                (desc->runs[0].start != 0u || desc->runs[0].end != 0u || desc->runs[0].style >= desc->style_count)) {
                return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT,
                                      "lnv_text_layout_create: invalid run for empty text");
            }
        } else {
            size_t cursor = 0u;
            if (desc->run_count == 0u) {
                return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT,
                                      "lnv_text_layout_create: runs non-NULL with run_count 0");
            }
            for (i = 0u; i < desc->run_count; ++i) {
                const LnvTextStyleRun *rr = &desc->runs[i];
                if (rr->start != cursor || rr->end < rr->start || rr->end > tlen || rr->style >= desc->style_count) {
                    return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT,
                                          "lnv_text_layout_create: runs[%u] [%zu,%zu) style=%u invalid", (unsigned)i,
                                          rr->start, rr->end, (unsigned)rr->style);
                }
                cursor = rr->end;
            }
            if (cursor != tlen) {
                return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT,
                                      "lnv_text_layout_create: runs do not cover whole text (%zu != %zu)", cursor,
                                      tlen);
            }
        }
    } else if (desc->run_count > 0u) {
        return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT,
                              "lnv_text_layout_create: runs is NULL with run_count > 0");
    }

    if (ly_is_bad_float(desc->max_width) || desc->max_width < 0.0f) {
        return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT, "lnv_text_layout_create: invalid max_width");
    }
    if (ly_is_bad_float(desc->line_height) || desc->line_height < 0.0f) {
        return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT, "lnv_text_layout_create: invalid line_height");
    }
    if (desc->direction > LNV_TEXT_DIRECTION_RTL || desc->align > LNV_TEXT_ALIGN_JUSTIFY ||
        desc->wrap > LNV_TEXT_WRAP_NONE || desc->line_break > LNV_TEXT_LINE_BREAK_STRICT ||
        desc->overflow > LNV_TEXT_OVERFLOW_ELLIPSIS_MIDDLE) {
        return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT, "lnv_text_layout_create: invalid layout enum value");
    }

    *out_text_len = tlen;
    return LNV_OK;
}

static void ly_finalize_line_metrics(LnvFontCollection *fonts, const LnvTextStyle *styles, const char *default_lang,
                                     const LnvTextLayoutDesc *desc, LyBuilder_ *b, uint32_t line_idx,
                                     uint32_t run_begin, uint32_t run_end, uint32_t fallback_style, float *io_y)
{
    LnvTextLine *ln = &b->lines[line_idx];
    float max_asc = 0.0f, max_desc = 0.0f, max_gap = 0.0f;
    bool have_font = false;
    uint32_t ri;
    float leading, half_leading, line_h;

    for (ri = run_begin; ri < run_end; ++ri) {
        const LnvFontFace *f = b->runs[ri].pub.face;
        if (f != NULL) {
            LnvFontMetrics fm;
            lnv_font_face_metrics(f, b->runs[ri].pub.size, &fm);
            if (!have_font || fm.ascent > max_asc) max_asc = fm.ascent;
            if (!have_font || fm.descent > max_desc) max_desc = fm.descent;
            if (!have_font || fm.line_gap > max_gap) max_gap = fm.line_gap;
            have_font = true;
        }
    }
    if (!have_font) {
        const LnvTextStyle *st = &styles[fallback_style];
        const char *lang = (st->lang != NULL && st->lang[0] != '\0') ? st->lang : default_lang;
        LnvTextMatchResult_ m = lnv_text_match_font_(fonts, &st->font, lang, st->size);
        if (m.face != NULL) {
            LnvFontMetrics fm;
            lnv_font_face_metrics(m.face, st->size, &fm);
            max_asc = fm.ascent;
            max_desc = fm.descent;
            max_gap = fm.line_gap;
        } else {
            /* NO_SYSTEM with zero app faces: deterministic synthetic fallback proportional to size. */
            max_asc = st->size * 0.8f;
            max_desc = st->size * 0.2f;
            max_gap = 0.0f;
        }
    }

    if (desc->line_height > 0.0f) {
        line_h = desc->line_height * styles[0].size;
        leading = line_h - (max_asc + max_desc);
    } else {
        leading = max_gap;
        line_h = max_asc + max_desc + leading;
    }
    half_leading = leading * 0.5f;

    ln->ascent = max_asc;
    ln->descent = max_desc;
    ln->gap = leading;
    ln->baseline = *io_y + half_leading + max_asc;
    *io_y += line_h;

    /* Stamp baseline into every glyph's y position on this line. */
    for (ri = run_begin; ri < run_end; ++ri) {
        uint32_t g0 = b->runs[ri].glyph_offset;
        uint32_t gn = b->runs[ri].pub.glyph_count;
        uint32_t gi;
        for (gi = 0u; gi < gn; ++gi) {
            b->positions[g0 + gi].y += ln->baseline;
        }
    }
}

static LnvResult ly_emit_line_decorations(const LnvTextStyle *styles, LyBuilder_ *b, uint32_t line_idx,
                                          uint32_t run_begin, uint32_t run_end)
{
    static const uint32_t k_flags[3] = {LNV_TEXT_UNDERLINE, LNV_TEXT_STRIKETHROUGH, LNV_TEXT_OVERLINE};
    const LnvTextLine *ln = &b->lines[line_idx];
    uint32_t pass; /* 0 = underline, 1 = strikethrough, 2 = overline */

    for (pass = 0u; pass < 3u; ++pass) {
        uint32_t flag = k_flags[pass];
        uint32_t ri;
        for (ri = run_begin; ri < run_end; ++ri) {
            const LnvTextRunInternal_ *run = &b->runs[ri];
            const LnvTextStyle *st = &styles[run->pub.style];
            LnvFontMetrics fm;
            LnvColor8 col;
            float base_t, mult, thick, box_h, y_top;
            LnvTextDecorationRect dec;
            LnvResult r;

            if ((st->decoration & flag) == 0u || run->pub.face == NULL || run->x_max <= run->x_min) continue;
            lnv_font_face_metrics(run->pub.face, run->pub.size, &fm);
            col = (st->decoration_color.a != 0u) ? st->decoration_color : st->color;
            mult = (st->decoration_style == LNV_TEXT_DECORATION_THICK) ? 2.0f : 1.0f;

            if (st->decoration_thickness > 0.0f) {
                base_t = st->decoration_thickness;
            } else if (pass == 1u) {
                base_t = fm.strikeout_thickness > 0.0f ? fm.strikeout_thickness : run->pub.size * 0.06f;
            } else {
                base_t = fm.underline_thickness > 0.0f ? fm.underline_thickness : run->pub.size * 0.06f;
            }
            thick = base_t * mult;
            box_h = (st->decoration_style == LNV_TEXT_DECORATION_DOUBLE ||
                     st->decoration_style == LNV_TEXT_DECORATION_WAVY)
                        ? (3.0f * thick)
                        : thick;

            if (pass == 0u) {
                /* OpenType post.underlinePosition is y-up (typically negative); underline grows downward. */
                y_top = (ln->baseline - fm.underline_position) + st->decoration_offset;
            } else if (pass == 1u) {
                /* Strikethrough stays centered on the font's strikeout band; decoration_offset does not apply. */
                y_top = (ln->baseline - fm.strikeout_position) + 0.5f * (thick - box_h);
            } else {
                /* Overline grows upward from the font's ascent; positive offset moves further up. */
                y_top = (ln->baseline - fm.ascent) - box_h - st->decoration_offset;
            }

            dec.rect = lnv_rect(run->x_min, y_top, run->x_max - run->x_min, box_h);
            dec.style = st->decoration_style;
            dec.color = col;
            dec.thickness = thick;
            r = ly_builder_push_dec(b, line_idx | (st->decoration_color.a != 0u ? LNV_TEXT_DEC_EXPLICIT_COLOR_ : 0u),
                                    &dec);
            if (r != LNV_OK) return r;
        }
    }
    return LNV_OK;
}

typedef struct LyEllSeg_ {
    size_t cp0;
    size_t cp1;
    uint8_t level;
    bool is_ellipsis;
    bool is_suffix;
} LyEllSeg_;

typedef struct LyParaEmitCtx_ {
    LnvTextEngine *engine;
    const LnvAllocator *alloc;
    const LnvTextLayoutDesc *desc;
    hb_buffer_t *hb_buf;
    const char *text_copy;
    const uint32_t *cps;
    const size_t *byte_starts;
    const uint32_t *cp_styles;   /* of each codepoint; the same in all of a grapheme cluster */
    const LyItemRun_ *items;
    size_t nitems;
    float tab_stop;
    LyBuilder_ *b;
    uint32_t *missing_glyphs;
} LyParaEmitCtx_;

static bool ly_is_l1_ws_or_iso(SBBidiType bt)
{
    return bt == SBBidiTypeWS || bt == SBBidiTypeFSI || bt == SBBidiTypeLRI || bt == SBBidiTypeRLI ||
           bt == SBBidiTypePDI;
}

/* Looked through by UAX #9 L1, and takes the level of the white space before it, as in SBParagraphCreateLine. */
static bool ly_is_l1_passed(SBBidiType bt)
{
    return bt == SBBidiTypeBN || bt == SBBidiTypeLRE || bt == SBBidiTypeRLE || bt == SBBidiTypeLRO ||
           bt == SBBidiTypeRLO || bt == SBBidiTypePDF;
}

/* The glyphs of [s0, s1) in `it`, one run for each colour. A glyph that stands for several characters has the style of the first. */
static LnvResult ly_emit_painted(const LyParaEmitCtx_ *ec, uint32_t line_idx, const LyItemRun_ *it, uint8_t rlevel, size_t s0,
                                 size_t s1, const LnvTextShapedGlyph_ *sg, uint32_t ng, float *io_pen_x)
{
    const bool rtl = (rlevel & 1u) != 0u;
    const size_t base = ec->byte_starts[s0], end = ec->byte_starts[s1];
    size_t cp = rtl ? s1 - 1u : s0, done = rtl ? end : base; /* the bytes before (behind) `done` are in the runs so far */
    uint32_t from = 0u, gi, style = 0u;

    for (gi = 0u; gi < ng; ++gi) {
        const size_t at = base + (size_t)sg[gi].cluster_delta;
        uint32_t here;
        /* Clusters go one way only, so this walks over the range once. */
        if (rtl) {
            while (cp > s0 && ec->byte_starts[cp] > at) cp--;
        } else {
            while (cp + 1u < s1 && ec->byte_starts[cp + 1u] <= at) cp++;
        }
        here = ec->cp_styles[cp];
        if (gi != 0u && here != style) {
            const size_t edge = rtl ? base + (size_t)sg[gi - 1u].cluster_delta : at;
            const LnvResult r = ly_emit_shaped_run(ec->b, line_idx, it->face, it->synthesis, style, &ec->desc->styles[style],
                                                   rlevel, it->hb_script, false, rtl ? edge : done, rtl ? done : edge, base,
                                                   sg + from, gi - from, io_pen_x, ec->missing_glyphs, ec->cps, ec->byte_starts,
                                                   s0, s1);
            if (r != LNV_OK) return r;
            done = edge;
            from = gi;
        }
        style = here;
    }
    if (ng == 0u) return LNV_OK;
    return ly_emit_shaped_run(ec->b, line_idx, it->face, it->synthesis, style, &ec->desc->styles[style], rlevel, it->hb_script,
                              false, rtl ? base : done, rtl ? done : end, base, sg + from, ng - from, io_pen_x,
                              ec->missing_glyphs, ec->cps, ec->byte_starts, s0, s1);
}

static LnvResult ly_emit_item_range(const LyParaEmitCtx_ *ec, uint32_t line_idx, size_t r0, size_t r1, uint8_t rlevel,
                                    size_t ctx_start, size_t ctx_end, float *io_pen_x, uint32_t *io_after_tab_run)
{
    bool run_rtl = (rlevel & 1u) != 0u;
    size_t lo = 0u, hi = ec->nitems, first_it, last_it, span, k;

    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        ec->b->perf_scan_steps++;
        if (ec->items[mid].cp_end <= r0) lo = mid + 1u;
        else hi = mid;
    }
    first_it = lo;
    hi = ec->nitems;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        ec->b->perf_scan_steps++;
        if (ec->items[mid].cp_start < r1) lo = mid + 1u;
        else hi = mid;
    }
    last_it = lo;
    span = last_it - first_it;

    for (k = 0u; k < span; ++k) {
        size_t it_idx = run_rtl ? (last_it - 1u - k) : (first_it + k);
        const LyItemRun_ *it = &ec->items[it_idx];
        size_t s0 = it->cp_start > r0 ? it->cp_start : r0;
        size_t s1 = it->cp_end < r1 ? it->cp_end : r1;
        const LnvTextStyle *st;
        LnvResult res;

        ec->b->perf_scan_steps++;
        if (s0 >= s1 || it->is_hard_break) continue;
        st = &ec->desc->styles[it->style_idx];

        if (it->is_tab) {
            *io_pen_x = (floorf(*io_pen_x / ec->tab_stop) + 1.0f) * ec->tab_stop;
            if (io_after_tab_run != NULL) *io_after_tab_run = ec->b->run_count;
            continue;
        }
        if (it->face == NULL) {
            size_t z;
            for (z = s0; z < s1; ++z) {
                if (!ly_is_whitespace_cp(ec->cps[z]) && !ly_is_default_ignorable(ec->cps[z])) {
                    (*ec->missing_glyphs)++;
                }
            }
            continue;
        }

        if (s0 == it->cp_start && s1 == it->cp_end && rlevel == it->bidi_level) {
            res = ly_emit_painted(ec, line_idx, it, rlevel, s0, s1, it->glyphs, it->glyph_count, io_pen_x);
        } else {
            const char *lang = (st->lang != NULL && st->lang[0] != '\0') ? st->lang : ec->engine->default_lang;
            LnvTextShapedGlyph_ *sub_g = NULL;
            uint32_t sub_ng = 0u;
            res = ly_shape_slice(ec->engine, ec->hb_buf, it->face, ec->text_copy, ec->cps, ec->byte_starts, ctx_start,
                                 ctx_end, s0, s1, it->hb_script, run_rtl ? HB_DIRECTION_RTL : HB_DIRECTION_LTR, lang,
                                 st->features, st->feature_count, ly_style_is_spaced(st, it->hb_script), &sub_g,
                                 &sub_ng);
            if (res == LNV_OK) {
                res = ly_emit_painted(ec, line_idx, it, rlevel, s0, s1, sub_g, sub_ng, io_pen_x);
            }
            if (sub_g != NULL) {
                lnv_free(ec->alloc, sub_g, (size_t)sub_ng * sizeof(LnvTextShapedGlyph_),
                         LNV_TEXT_ALIGNOF(LnvTextShapedGlyph_));
            }
        }
        if (res != LNV_OK) return res;
    }
    return LNV_OK;
}

static bool ly_ell_push_seg(const LnvAllocator *alloc, LyEllSeg_ **segs, uint32_t *cnt, uint32_t *cap,
                            LyEllSeg_ *stack_buf, const LyEllSeg_ *s)
{
    if (*cnt == *cap) {
        uint32_t nc = (*cap) * 2u;
        size_t nb = 0u;
        LyEllSeg_ *na;
        if (lnv_mul_overflow_size((size_t)nc, sizeof(LyEllSeg_), &nb)) return false;
        na = (LyEllSeg_ *)lnv_alloc(alloc, nb, LNV_TEXT_ALIGNOF(LyEllSeg_));
        if (na == NULL) return false;
        memcpy(na, *segs, (size_t)(*cnt) * sizeof(LyEllSeg_));
        if (*segs != stack_buf) {
            lnv_free(alloc, *segs, (size_t)(*cap) * sizeof(LyEllSeg_), LNV_TEXT_ALIGNOF(LyEllSeg_));
        }
        *segs = na;
        *cap = nc;
    }
    (*segs)[(*cnt)++] = *s;
    return true;
}

/* Append codepoint range [cp0, cp1) split into contiguous bidi-level runs with UAX #9 L1 applied. */
static bool ly_ell_append_range(LyBuilder_ *b, const LnvAllocator *alloc, LyEllSeg_ **segs, uint32_t *cnt, uint32_t *cap,
                                LyEllSeg_ *stack_buf, size_t para_cp, const SBLevel *levels,
                                const SBBidiType *bidi_types, uint8_t base_lvl, size_t cp0, size_t cp1,
                                bool is_suffix, size_t l1_tail_start)
{
    size_t cp = cp0, look = cp0; /* [cp, look) is all white space, isolates, and what is looked through */
    bool after_ws = false;       /* and has begun with one of the former */
    while (cp < cp1) {
        uint8_t lvl = (uint8_t)levels[cp - para_cp];
        SBBidiType bt = bidi_types[cp];
        if (cp >= l1_tail_start || bt == SBBidiTypeS || bt == SBBidiTypeB) {
            lvl = base_lvl;
        } else if (ly_is_l1_ws_or_iso(bt) || ly_is_l1_passed(bt)) {
            /* UAX #9 L1: whitespace/isolate immediately preceding S or B resets to base level. */
            if (look <= cp) {
                look = cp + 1u;
                after_ws = false;
            }
            if (ly_is_l1_ws_or_iso(bt)) after_ws = true;
            while (look < cp1 && (ly_is_l1_ws_or_iso(bidi_types[look]) || ly_is_l1_passed(bidi_types[look]))) {
                look++;
                b->perf_scan_steps++;
            }
            if (after_ws && look < cp1 && (bidi_types[look] == SBBidiTypeS || bidi_types[look] == SBBidiTypeB)) {
                lvl = base_lvl;
            }
        }
        if (*cnt > 0u && !(*segs)[*cnt - 1u].is_ellipsis && (*segs)[*cnt - 1u].is_suffix == is_suffix &&
            (*segs)[*cnt - 1u].level == lvl && (*segs)[*cnt - 1u].cp1 == cp) {
            (*segs)[*cnt - 1u].cp1 = cp + 1u;
        } else {
            LyEllSeg_ seg;
            seg.cp0 = cp;
            seg.cp1 = cp + 1u;
            seg.level = lvl;
            seg.is_ellipsis = false;
            seg.is_suffix = is_suffix;
            if (!ly_ell_push_seg(alloc, segs, cnt, cap, stack_buf, &seg)) return false;
        }
        cp++;
    }
    return true;
}

/* `dropped` beside `cl` has gone and the line is still too wide. */
static bool ly_drop_at_ellipsis(const LyCluster_ *cl, const LyCluster_ *dropped)
{
    return cl->is_space || dropped->advance <= 0.0f;
}

static LnvResult ly_emit_ellipsized_line(const LyParaEmitCtx_ *ec, uint32_t line_idx, const LyLineDraft_ *dr,
                                         LnvTextOverflow eff_ov, const LyCluster_ *clusters, size_t c_lo, size_t c_hi,
                                         size_t para_cp, size_t para_vis_end, const SBLevel *levels,
                                         const SBBidiType *bidi_types, const LnvFontFace *ell_face, uint32_t ell_synth,
                                         const LnvTextShapedGlyph_ *ell_glyphs, uint32_t ell_ng, float ell_w,
                                         float *out_pen_x)
{
    size_t p_end = c_lo, s_start = c_hi;
    uint8_t base_lvl = dr->rtl ? 1u : 0u;
    bool shrink_prefix_turn = true;
    LnvResult res = LNV_OK;

    /* Pick kept prefix [c_lo, p_end) and suffix [s_start, c_hi) in O(visible clusters). */
    if (ec->desc->max_width <= 0.0f) {
        p_end = c_hi;
        while (p_end > c_lo && clusters[p_end - 1u].is_space) {
            ec->b->perf_scan_steps++;
            p_end--;
        }
    } else {
        float avail = ec->desc->max_width - ell_w;
        if (avail > 0.0f) {
            if (eff_ov == LNV_TEXT_OVERFLOW_ELLIPSIS) {
                float acc = 0.0f;
                size_t c;
                for (c = c_lo; c < c_hi; ++c) {
                    ec->b->perf_scan_steps++;
                    if (acc + clusters[c].advance > avail + 1e-4f) break;
                    acc += clusters[c].advance;
                    if (!clusters[c].is_space) p_end = c + 1u;
                }
            } else if (eff_ov == LNV_TEXT_OVERFLOW_ELLIPSIS_START) {
                float acc = 0.0f;
                size_t c;
                for (c = c_hi; c > c_lo; --c) {
                    ec->b->perf_scan_steps++;
                    if (acc + clusters[c - 1u].advance > avail + 1e-4f) break;
                    acc += clusters[c - 1u].advance;
                    if (!clusters[c - 1u].is_space) s_start = c - 1u;
                }
            } else {
                float half = avail * 0.5f, p_raw = 0.0f, p_used = 0.0f;
                float s_raw = 0.0f, s_used = 0.0f, rem;
                size_t c;
                for (c = c_lo; c < c_hi; ++c) {
                    ec->b->perf_scan_steps++;
                    if (p_raw + clusters[c].advance > half + 1e-4f) break;
                    p_raw += clusters[c].advance;
                    if (!clusters[c].is_space) { p_end = c + 1u; p_used = p_raw; }
                }
                rem = avail - p_used;
                for (c = c_hi; c > p_end; --c) {
                    ec->b->perf_scan_steps++;
                    if (s_raw + clusters[c - 1u].advance > rem + 1e-4f) break;
                    s_raw += clusters[c - 1u].advance;
                    if (!clusters[c - 1u].is_space) { s_start = c - 1u; s_used = s_raw; }
                }
                rem = avail - s_used;
                p_raw = p_used;
                for (c = p_end; c < s_start; ++c) {
                    ec->b->perf_scan_steps++;
                    if (p_raw + clusters[c].advance > rem + 1e-4f) break;
                    p_raw += clusters[c].advance;
                    if (!clusters[c].is_space) { p_end = c + 1u; p_used = p_raw; }
                }
            }
        }
    }
    if (p_end > s_start) s_start = p_end;

    /* Emit with UAX #9 L1/L2 visual ordering; if post-shape width exceeds max_width (Rule 6), shrink adjacent to "...". */
    for (;;) {
        LyEllSeg_ stack_segs[64];
        LyEllSeg_ *segs = stack_segs;
        uint32_t nsegs = 0u, seg_cap = 64u, si;
        size_t p_cp0 = dr->cp_start;
        size_t p_cp1 = (p_end > c_lo) ? clusters[p_end - 1u].cp_end : dr->cp_start;
        size_t s_cp0 = (s_start < c_hi) ? clusters[s_start].cp_start : para_vis_end;
        size_t s_cp1 = (s_start < c_hi) ? clusters[c_hi - 1u].cp_end : para_vis_end;
        uint8_t ell_lvl = base_lvl;
        size_t l1_tail_start = s_cp1;
        uint32_t b_run0 = ec->b->run_count;
        uint32_t b_glyph0 = ec->b->glyph_count;
        uint32_t saved_missing = *ec->missing_glyphs;
        float pen_x = 0.0f;
        uint8_t max_lvl = 0u, min_odd = 255u;

        if (p_cp1 > p_cp0 && s_cp1 > s_cp0) {
            uint8_t ll = (uint8_t)levels[p_cp1 - 1u - para_cp];
            uint8_t lr = (uint8_t)levels[s_cp0 - para_cp];
            ell_lvl = (ll == lr) ? ll : base_lvl;
        }
        /* UAX #9 L1 trailing whitespace/isolate reset at logical end of kept suffix (ellipsis is ON, stops L1). */
        if (s_cp1 > s_cp0) {
            size_t q;
            for (q = s_cp1; q > s_cp0; --q) {
                SBBidiType bt = bidi_types[q - 1u];
                if (ly_is_l1_ws_or_iso(bt) || bt == SBBidiTypeS || bt == SBBidiTypeB) l1_tail_start = q - 1u;
                else if (!ly_is_l1_passed(bt)) break;
            }
        }

        if (!ly_ell_append_range(ec->b, ec->alloc, &segs, &nsegs, &seg_cap, stack_segs, para_cp, levels, bidi_types, base_lvl,
                                 p_cp0, p_cp1, false, p_cp1)) {
            res = LNV_ERR_OUT_OF_MEMORY;
        }
        if (res == LNV_OK) {
            LyEllSeg_ es;
            es.cp0 = p_cp1;
            es.cp1 = (eff_ov == LNV_TEXT_OVERFLOW_ELLIPSIS) ? p_cp1 : s_cp0;
            es.level = ell_lvl;
            es.is_ellipsis = true;
            es.is_suffix = false;
            if (!ly_ell_push_seg(ec->alloc, &segs, &nsegs, &seg_cap, stack_segs, &es)) {
                res = LNV_ERR_OUT_OF_MEMORY;
            }
        }
        if (res == LNV_OK &&
            !ly_ell_append_range(ec->b, ec->alloc, &segs, &nsegs, &seg_cap, stack_segs, para_cp, levels, bidi_types, base_lvl,
                                 s_cp0, s_cp1, true, l1_tail_start)) {
            res = LNV_ERR_OUT_OF_MEMORY;
        }

        if (res == LNV_OK) {
            /* UAX #9 Rule L2: reverse maximal contiguous runs at level >= lvl, from max_lvl down to min_odd. */
            for (si = 0u; si < nsegs; ++si) {
                if (segs[si].level > max_lvl) max_lvl = segs[si].level;
                if ((segs[si].level & 1u) != 0u && segs[si].level < min_odd) min_odd = segs[si].level;
            }
            if (min_odd <= max_lvl) {
                uint8_t lvl;
                for (lvl = max_lvl; lvl >= min_odd; --lvl) {
                    uint32_t a = 0u;
                    while (a < nsegs) {
                        uint32_t b_idx;
                        if (segs[a].level < lvl) { a++; continue; }
                        b_idx = a + 1u;
                        while (b_idx < nsegs && segs[b_idx].level >= lvl) b_idx++;
                        {
                            uint32_t l = a, r = b_idx - 1u;
                            while (l < r) {
                                LyEllSeg_ tmp = segs[l];
                                segs[l] = segs[r];
                                segs[r] = tmp;
                                l++;
                                r--;
                            }
                        }
                        a = b_idx;
                    }
                    if (lvl == 0u) break;
                }
            }

            for (si = 0u; si < nsegs && res == LNV_OK; ++si) {
                if (segs[si].is_ellipsis) {
                    if (ell_face != NULL && ell_ng > 0u) {
                        res = ly_emit_shaped_run(ec->b, line_idx, ell_face, ell_synth, dr->ellipsis_style,
                                                 &ec->desc->styles[dr->ellipsis_style], segs[si].level,
                                                 HB_SCRIPT_COMMON, true, ec->byte_starts[segs[si].cp0],
                                                 ec->byte_starts[segs[si].cp1], 0u, ell_glyphs, ell_ng, &pen_x, NULL,
                                                 NULL, NULL, 0u, 0u);
                    }
                } else {
                    size_t c0_ctx = segs[si].is_suffix ? s_cp0 : p_cp0;
                    size_t c1_ctx = segs[si].is_suffix ? s_cp1 : p_cp1;
                    res = ly_emit_item_range(ec, line_idx, segs[si].cp0, segs[si].cp1, segs[si].level, c0_ctx, c1_ctx,
                                             &pen_x, NULL);
                }
            }
        }

        if (segs != stack_segs) {
            lnv_free(ec->alloc, segs, (size_t)seg_cap * sizeof(LyEllSeg_), LNV_TEXT_ALIGNOF(LyEllSeg_));
        }
        if (res != LNV_OK) return res;

        /* Rule 6: if re-shaping widened past max_width, drop one cluster adjacent to "..." and retry. One without a width
         * goes with the next: a long run of them would be shaped again for each. */
        if (ec->desc->max_width > 0.0f && pen_x > ec->desc->max_width + 1e-4f &&
            (p_end > c_lo || s_start < c_hi)) {
            ec->b->perf_scan_steps += ec->b->glyph_count - b_glyph0;
            ec->b->run_count = b_run0;
            ec->b->glyph_count = b_glyph0;
            *ec->missing_glyphs = saved_missing;
            if (p_end > c_lo && (s_start >= c_hi || eff_ov == LNV_TEXT_OVERFLOW_ELLIPSIS || shrink_prefix_turn)) {
                p_end--;
                while (p_end > c_lo && ly_drop_at_ellipsis(&clusters[p_end - 1u], &clusters[p_end])) p_end--;
            } else if (s_start < c_hi) {
                s_start++;
                while (s_start < c_hi && ly_drop_at_ellipsis(&clusters[s_start], &clusters[s_start - 1u])) s_start++;
            }
            shrink_prefix_turn = !shrink_prefix_turn;
            continue;
        }

        *out_pen_x = pen_x;
        return LNV_OK;
    }
}

typedef enum LyJustify_ {
    LY_JUSTIFY_OTHER_,
    LY_JUSTIFY_SPACE_,
    LY_JUSTIFY_CJK_,
    LY_JUSTIFY_NONE_         /* not seen (U+200B, U+2060, ...): its neighbours are neighbours of each other */
} LyJustify_;

static LyJustify_ ly_justify_kind(const char *text, size_t text_len, size_t off)
{
    uint32_t cp = (off < text_len) ? lnv_utf8_decode(text, text_len, &off) : 0u;
    if (ly_is_justify_space_cp(cp)) return LY_JUSTIFY_SPACE_;
    if (ly_is_cjk_justify_cp(cp)) return LY_JUSTIFY_CJK_;
    return ly_is_default_ignorable(cp) ? LY_JUSTIFY_NONE_ : LY_JUSTIFY_OTHER_;
}

/* Distribute `max_width - *io_pen_x` evenly across word spaces and CJK/fullwidth cluster boundaries
 * in visual runs [run_start, run_end) (RFC-0045 §3). Zero heap allocations; updates glyph advances,
 * glyph positions, run bounds, and *io_pen_x in place so caret/selection/decorations follow automatically. */
static void ly_justify_line(LyBuilder_ *b, const char *text_copy, size_t text_len, uint32_t run_start,
                            uint32_t run_end, float max_width, float *io_pen_x)
{
    float extra = max_width - *io_pen_x;
    uint32_t first_ns_g = UINT32_MAX, last_ns_g = 0u, n_opp = 0u, ri;
    float delta, shift = 0.0f;
    bool has_prev = false, prev_space = false, prev_cjk = false;
    uint32_t prev_ri = 0u, prev_g_last = 0u;

    if (extra <= 1e-4f || run_start >= run_end) return;

    /* Pass 1: find first and last non-space visual clusters so leading/trailing spaces never stretch. */
    for (ri = run_start; ri < run_end; ++ri) {
        const LnvTextRunInternal_ *run = &b->runs[ri];
        uint32_t g = run->glyph_offset, g_end = g + run->pub.glyph_count;
        while (g < g_end) {
            size_t cl = b->glyph_clusters[g];
            LyJustify_ kind = ly_justify_kind(text_copy, text_len, cl);
            uint32_t g_next = g + 1u;
            while (g_next < g_end && b->glyph_clusters[g_next] == cl) g_next++;
            if (kind == LY_JUSTIFY_OTHER_ || kind == LY_JUSTIFY_CJK_) {
                if (first_ns_g == UINT32_MAX) first_ns_g = g;
                last_ns_g = g;
            }
            g = g_next;
        }
    }
    if (first_ns_g == UINT32_MAX || first_ns_g == last_ns_g) return;

    /* Pass 2: count expansion points strictly within [first_ns_g, last_ns_g]. */
    for (ri = run_start; ri < run_end; ++ri) {
        const LnvTextRunInternal_ *run = &b->runs[ri];
        uint32_t g = run->glyph_offset, g_end = g + run->pub.glyph_count;
        while (g < g_end) {
            size_t cl = b->glyph_clusters[g];
            uint32_t g_next = g + 1u;
            while (g_next < g_end && b->glyph_clusters[g_next] == cl) g_next++;
            if (g >= first_ns_g && g <= last_ns_g) {
                LyJustify_ kind = ly_justify_kind(text_copy, text_len, cl);
                bool is_cjk = kind == LY_JUSTIFY_CJK_;
                if (kind == LY_JUSTIFY_SPACE_) {
                    n_opp++;
                    has_prev = true;
                    prev_space = true;
                } else if (kind != LY_JUSTIFY_NONE_) {
                    if (has_prev && !prev_space && (prev_cjk || is_cjk)) n_opp++;
                    has_prev = true;
                    prev_space = false;
                    prev_cjk = is_cjk;
                }
            }
            g = g_next;
        }
    }
    if (n_opp == 0u) return;

    /* Pass 3: add `delta` to each expansion cluster's trailing glyph advance and shift subsequent glyphs/runs. */
    delta = extra / (float)n_opp;
    has_prev = false;
    prev_space = false;
    prev_cjk = false;
    for (ri = run_start; ri < run_end; ++ri) {
        LnvTextRunInternal_ *run = &b->runs[ri];
        uint32_t g = run->glyph_offset, g_end = g + run->pub.glyph_count;
        bool first_in_run = true;
        while (g < g_end) {
            size_t cl = b->glyph_clusters[g];
            uint32_t g_next = g + 1u, gi;
            while (g_next < g_end && b->glyph_clusters[g_next] == cl) g_next++;
            if (g >= first_ns_g && g <= last_ns_g) {
                LyJustify_ kind = ly_justify_kind(text_copy, text_len, cl);
                bool is_sp = kind == LY_JUSTIFY_SPACE_;
                bool is_cjk = kind == LY_JUSTIFY_CJK_;
                if (!is_sp && kind != LY_JUSTIFY_NONE_ && has_prev && !prev_space && (prev_cjk || is_cjk)) {
                    b->glyph_advances[prev_g_last] += delta;
                    if (prev_ri != ri) b->runs[prev_ri].x_max += delta;
                    shift += delta;
                }
                if (first_in_run) {
                    run->x_min += shift;
                    first_in_run = false;
                }
                if (shift != 0.0f) {
                    for (gi = g; gi < g_next; ++gi) b->positions[gi].x += shift;
                }
                if (is_sp) {
                    b->glyph_advances[g_next - 1u] += delta;
                    shift += delta;
                    has_prev = true;
                    prev_space = true;
                } else {
                    if (kind != LY_JUSTIFY_NONE_) {
                        has_prev = true;
                        prev_space = false;
                        prev_cjk = is_cjk;
                    }
                    prev_ri = ri; /* the room goes right before the next character that is seen */
                    prev_g_last = g_next - 1u;
                }
            } else {
                if (first_in_run) {
                    run->x_min += shift;
                    first_in_run = false;
                }
                if (shift != 0.0f) {
                    for (gi = g; gi < g_next; ++gi) b->positions[gi].x += shift;
                }
            }
            g = g_next;
        }
        if (first_in_run) run->x_min += shift;
        run->x_max += shift;
    }
    *io_pen_x += shift;
}

LnvResult lnv_text_layout_create(LnvTextEngine *engine, const LnvTextLayoutDesc *desc, LnvTextLayout **out_layout)
{
    const LnvAllocator *alloc;
    LnvFontCollection *fonts;
    size_t text_len = 0u;
    LnvResult res;
    LnvTextLayout *layout = NULL;
    char *text_copy = NULL;
    uint32_t *cps = NULL;
    size_t *byte_starts = NULL;
    uint32_t *cp_styles = NULL;
    size_t ncp = 0u;
    hb_buffer_t *hb_buf = NULL;
    void *script_loc_v = NULL;
    SBAlgorithmRef algo = NULL;
    LyBuilder_ b;
    float tab_stop;
    float cur_y = 0.0f;
    uint32_t missing_glyphs = 0u;
    bool truncated = false;

    if (out_layout != NULL) *out_layout = NULL;
    if (out_layout == NULL) return LNV_ERR_INVALID_ARGUMENT;

    res = ly_validate_desc(engine, desc, &text_len);
    if (res != LNV_OK) return res;

    alloc = engine->alloc;
    fonts = desc->fonts != NULL ? desc->fonts : engine->system_fonts;
    if (fonts == NULL) {
        return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT, "lnv_text_layout_create: no font collection available");
    }

    memset(&b, 0, sizeof(b));
    b.alloc = alloc;

    /* Copy original UTF-8 text (NUL-terminated) so byte offsets stay exact even with invalid bytes. */
    text_copy = (char *)lnv_alloc(alloc, text_len + 1u, 1u);
    if (text_copy == NULL) return LNV_ERR_OUT_OF_MEMORY;
    if (text_len > 0u) memcpy(text_copy, desc->text, text_len);
    text_copy[text_len] = '\0';

    tab_stop = ly_compute_tab_stop(
        fonts, &desc->styles[0],
        (desc->styles[0].lang != NULL && desc->styles[0].lang[0] != '\0') ? desc->styles[0].lang : engine->default_lang,
        desc->tab_size);

    /* Fast path for empty text: produce 1 empty line with styles[0] metrics. */
    if (text_len == 0u) {
        LnvTextLine ln;
        uint32_t li = 0u;
        memset(&ln, 0, sizeof(ln));
        ln.rtl = (desc->direction == LNV_TEXT_DIRECTION_RTL);
        res = ly_builder_push_line(&b, &ln, &li);
        if (res != LNV_OK) goto fail;
        ly_finalize_line_metrics(fonts, desc->styles, engine->default_lang, desc, &b, li, 0u, 0u, 0u, &cur_y);
        goto assemble;
    }

    /* Decode UTF-8 -> sanitized UTF-32 codepoints (invalid sequences -> U+FFFD) + exact byte map. */
    {
        size_t off = 0u, cap_cp = text_len;
        size_t cur_run = 0u;
        size_t cb_cp = 0u, cb_bs = 0u, cb_st = 0u;
        if (lnv_mul_overflow_size(cap_cp, sizeof(uint32_t), &cb_cp) ||
            lnv_mul_overflow_size(cap_cp + 1u, sizeof(size_t), &cb_bs) ||
            lnv_mul_overflow_size(cap_cp, sizeof(uint32_t), &cb_st)) {
            res = LNV_ERR_OUT_OF_MEMORY;
            goto fail;
        }
        cps = (uint32_t *)lnv_alloc(alloc, cb_cp, LNV_TEXT_ALIGNOF(uint32_t));
        byte_starts = (size_t *)lnv_alloc(alloc, cb_bs, LNV_TEXT_ALIGNOF(size_t));
        cp_styles = (uint32_t *)lnv_alloc(alloc, cb_st, LNV_TEXT_ALIGNOF(uint32_t));
        if (cps == NULL || byte_starts == NULL || cp_styles == NULL) {
            res = LNV_ERR_OUT_OF_MEMORY;
            goto fail;
        }
        while (off < text_len) {
            size_t start_off = off;
            uint32_t cp = lnv_utf8_decode(text_copy, text_len, &off);
            uint32_t st_idx = 0u;
            if (desc->runs != NULL) {
                while (cur_run + 1u < desc->run_count && desc->runs[cur_run].end <= start_off) {
                    cur_run++;
                }
                st_idx = desc->runs[cur_run].style;
            }
            cps[ncp] = cp;
            byte_starts[ncp] = start_off;
            cp_styles[ncp] = st_idx;
            ncp++;
        }
        byte_starts[ncp] = text_len;
    }

    lnv_text_scratch_acquire_(engine, &hb_buf, &script_loc_v);
    if (hb_buf == NULL || script_loc_v == NULL) {
        res = LNV_ERR_OUT_OF_MEMORY;
        goto fail;
    }

    /* Stage 1 & 2: Paragraph splitting & UAX #9 bidi analysis (SheenBidi). */
    {
        SBCodepointSequence seq;
        size_t para_cp = 0u;
        bool last_had_sep = false;

        seq.stringEncoding = SBStringEncodingUTF32;
        seq.stringBuffer = cps;
        seq.stringLength = (SBUInteger)ncp;
        algo = SBAlgorithmCreate(&seq);
        if (algo == NULL) {
            res = LNV_ERR_OUT_OF_MEMORY;
            goto fail;
        }

        while (para_cp < ncp) {
            SBUInteger para_len_sb = 0u, sep_len_sb = 0u;
            size_t para_len, sep_len, content_len;
            SBLevel req_level;
            SBParagraphRef para = NULL;
            const SBLevel *levels;
            bool para_rtl;
            SBScript *scripts = NULL;
            char *gbreaks = NULL;
            char *lbreaks = NULL;
            LyCluster_ *clusters = NULL;
            size_t nclusters = 0u;
            LyItemRun_ *items = NULL;
            size_t nitems = 0u, items_cap = 0u;
            LyLineDraft_ *drafts = NULL;
            size_t ndrafts = 0u, drafts_cap = 0u;
            size_t i;

            if (desc->max_lines > 0u && b.line_count >= desc->max_lines) {
                truncated = true;
                break;
            }

            SBAlgorithmGetParagraphBoundary(algo, (SBUInteger)para_cp, (SBUInteger)(ncp - para_cp), &para_len_sb,
                                            &sep_len_sb);
            para_len = (size_t)para_len_sb;
            sep_len = (size_t)sep_len_sb;
            if (para_len == 0u) break;
            content_len = para_len - sep_len;
            last_had_sep = (sep_len > 0u);

            if (desc->direction == LNV_TEXT_DIRECTION_LTR) req_level = 0u;
            else if (desc->direction == LNV_TEXT_DIRECTION_RTL) req_level = 1u;
            else req_level = SBLevelDefaultLTR;

            para = SBAlgorithmCreateParagraph(algo, (SBUInteger)para_cp, (SBUInteger)para_len, req_level);
            if (para == NULL) {
                res = LNV_ERR_OUT_OF_MEMORY;
                goto fail;
            }
            para_rtl = (SBParagraphGetBaseLevel(para) & 1u) != 0u;
            levels = SBParagraphGetLevelsPtr(para);

            /* Empty paragraph (e.g. blank line "\n"): emit one empty line and advance. */
            if (content_len == 0u) {
                LnvTextLine ln;
                uint32_t li = 0u;
                memset(&ln, 0, sizeof(ln));
                ln.start = byte_starts[para_cp];
                ln.end = byte_starts[para_cp + para_len];
                ln.rtl = para_rtl;
                res = ly_builder_push_line(&b, &ln, &li);
                if (res == LNV_OK) {
                    ly_finalize_line_metrics(fonts, desc->styles, engine->default_lang, desc, &b, li, b.run_count,
                                             b.run_count, cp_styles[para_cp], &cur_y);
                }
                SBParagraphRelease(para);
                if (res != LNV_OK) goto fail;
                para_cp += para_len;
                continue;
            }

            /* Stage 3: Script itemization (SheenBidi SBScriptLocator, UAX #24). */
            scripts = (SBScript *)lnv_text_alloc_zero_(alloc, content_len * sizeof(SBScript), LNV_TEXT_ALIGNOF(SBScript));
            gbreaks = (char *)lnv_alloc(alloc, content_len, 1u);
            lbreaks = (char *)lnv_alloc(alloc, content_len, 1u);
            clusters = (LyCluster_ *)lnv_text_alloc_zero_(alloc, content_len * sizeof(LyCluster_),
                                                          LNV_TEXT_ALIGNOF(LyCluster_));
            if (scripts == NULL || gbreaks == NULL || lbreaks == NULL || clusters == NULL) {
                res = LNV_ERR_OUT_OF_MEMORY;
                goto para_cleanup;
            }

            {
                SBCodepointSequence pseq;
                SBScriptLocatorRef sl = (SBScriptLocatorRef)script_loc_v;
                pseq.stringEncoding = SBStringEncodingUTF32;
                pseq.stringBuffer = cps + para_cp;
                pseq.stringLength = (SBUInteger)content_len;
                SBScriptLocatorReset(sl);
                SBScriptLocatorLoadCodepoints(sl, &pseq);
                while (SBScriptLocatorMoveNext(sl)) {
                    const SBScriptAgent *ag = SBScriptLocatorGetAgent(sl);
                    size_t k;
                    for (k = 0u; k < (size_t)ag->length && (size_t)ag->offset + k < content_len; ++k) {
                        scripts[(size_t)ag->offset + k] = ag->script;
                    }
                }
            }

            /* Grapheme clusters (UAX #29) and line-break opportunities (UAX #14 + platform SA). */
            {
                const LnvTextStyle *pstyle = &desc->styles[cp_styles[para_cp]];
                const char *plang = (pstyle->lang != NULL && pstyle->lang[0] != '\0') ? pstyle->lang : engine->default_lang;
                lnv_text_init_unibreak_once_();
                set_graphemebreaks_utf32((const utf32_t *)(cps + para_cp), content_len, plang, gbreaks);
                lnv_text_compute_uax14_breaks_(cps + para_cp, content_len, plang, desc->line_break, lbreaks);

                /* Upgrade SA-script (Thai/Lao/Khmer/Myanmar) break opportunities via platform API (ADR-0005 #7). */
                i = 0u;
                while (i < content_len) {
                    if (ly_is_sa_script(scripts[i])) {
                        size_t sa0 = i;
                        size_t sa_len;
                        uint8_t *sa_brks;
                        while (i < content_len && ly_is_sa_script(scripts[i])) i++;
                        sa_len = i - sa0;
                        sa_brks = (uint8_t *)lnv_text_alloc_zero_(alloc, sa_len, 1u);
                        if (sa_brks != NULL) {
                            if (lnv_text_plat_sa_line_breaks_(engine->plat, cps + para_cp + sa0, (uint32_t)sa_len,
                                                              plang, sa_brks)) {
                                size_t k;
                                for (k = 0u; k + 1u < sa_len; ++k) {
                                    if (sa_brks[k] != 0u && lbreaks[sa0 + k] == LINEBREAK_NOBREAK) {
                                        lbreaks[sa0 + k] = LINEBREAK_ALLOWBREAK;
                                    }
                                }
                            }
                            lnv_free(alloc, sa_brks, sa_len, 1u);
                        }
                    } else {
                        i++;
                    }
                }
            }

            /* Build grapheme cluster list for this paragraph. */
            {
                size_t c0 = 0u;
                while (c0 < content_len) {
                    size_t c1 = c0;
                    uint32_t st0 = cp_styles[para_cp + c0];
                    uint32_t first_cp = cps[para_cp + c0];
                    char lb;
                    LyCluster_ *cl;

                    while (c1 + 1u < content_len && gbreaks[c1] == GRAPHEMEBREAK_NOBREAK &&
                           ly_same_shape(desc->styles, cp_styles[para_cp + c1 + 1u], st0)) {
                        c1++;
                        cp_styles[para_cp + c1] = st0;      /* a letter and its marks have one colour */
                    }
                    c1++; /* exclusive */

                    cl = &clusters[nclusters++];
                    cl->cp_start = para_cp + c0;
                    cl->cp_end = para_cp + c1;
                    cl->style_idx = st0;
                    cl->is_tab = (first_cp == 0x0009u && (c1 - c0) == 1u);
                    cl->is_hard_break = (ly_is_hard_line_break_cp(first_cp) && (c1 - c0) == 1u);
                    cl->is_space = (ly_is_collapsible_space_cp(first_cp) && (c1 - c0) == 1u);
                    cl->is_ignorable = (ly_is_default_ignorable(first_cp) && (c1 - c0) == 1u);
                    lb = lbreaks[c1 - 1u];
                    if (cl->is_hard_break || lb == LINEBREAK_MUSTBREAK) cl->break_after = 2u;
                    else if (lb == LINEBREAK_ALLOWBREAK) cl->break_after = 1u;
                    else cl->break_after = 0u;

                    c0 = c1;
                }
            }

            /* Stage 4: Font selection & per-cluster fallback + coalescing into Item Runs. */
            for (i = 0u; i < nclusters; ++i) {
                LyCluster_ *cl = &clusters[i];
                const LnvTextStyle *st = &desc->styles[cl->style_idx];
                const char *lang = (st->lang != NULL && st->lang[0] != '\0') ? st->lang : engine->default_lang;
                uint8_t blevel = levels[cl->cp_start - para_cp];
                hb_script_t hbs = ly_sb_script_to_hb(scripts[cl->cp_start - para_cp]);
                LnvTextMatchResult_ match;
                bool can_merge = false;

                match.face = NULL;
                match.synthesis = 0u;

                if (cl->is_tab || cl->is_hard_break) {
                    /* Separate item run for tab or hard break. */
                } else if (cl->is_ignorable) {
                    /* Keep default-ignorables with the previous run's font if same style/bidi/script,
                     * otherwise primary matched font. */
                    if (nitems > 0u && !items[nitems - 1u].is_tab && !items[nitems - 1u].is_hard_break &&
                        items[nitems - 1u].bidi_level == blevel &&
                        ly_same_shape(desc->styles, items[nitems - 1u].style_idx, cl->style_idx)) {
                        match.face = items[nitems - 1u].face;
                        match.synthesis = items[nitems - 1u].synthesis;
                        hbs = items[nitems - 1u].hb_script;
                    } else {
                        match = lnv_text_match_font_(fonts, &st->font, lang, st->size);
                    }
                } else {
                    match = lnv_text_resolve_cluster_font_(fonts, &st->font, lang, st->size, cps + cl->cp_start,
                                                           (uint32_t)(cl->cp_end - cl->cp_start));
                    if (match.face == NULL) {
                        /* Fallback chain exhausted: shape .notdef with primary font (RFC-0008 §4). */
                        match = lnv_text_match_font_(fonts, &st->font, lang, st->size);
                    }
                }

                if (nitems > 0u && !cl->is_tab && !cl->is_hard_break) {
                    const LyItemRun_ *prev = &items[nitems - 1u];
                    if (!prev->is_tab && !prev->is_hard_break && prev->face == match.face &&
                        prev->synthesis == match.synthesis && prev->bidi_level == blevel && prev->hb_script == hbs &&
                        ly_same_shape(desc->styles, prev->style_idx, cl->style_idx)) {
                        can_merge = true;
                    }
                }

                if (can_merge) {
                    items[nitems - 1u].cp_end = cl->cp_end;
                    cl->item_idx = (uint32_t)(nitems - 1u);
                } else {
                    LyItemRun_ *it;
                    if (nitems == items_cap) {
                        size_t nc = items_cap == 0u ? 16u : items_cap * 2u;
                        size_t ob = items_cap * sizeof(LyItemRun_);
                        size_t nb = 0u;
                        LyItemRun_ *na;
                        if (lnv_mul_overflow_size(nc, sizeof(LyItemRun_), &nb)) {
                            res = LNV_ERR_OUT_OF_MEMORY;
                            goto para_cleanup;
                        }
                        na = (LyItemRun_ *)lnv_alloc(alloc, nb, LNV_TEXT_ALIGNOF(LyItemRun_));
                        if (na == NULL) {
                            res = LNV_ERR_OUT_OF_MEMORY;
                            goto para_cleanup;
                        }
                        if (items != NULL) {
                            memcpy(na, items, ob);
                            lnv_free(alloc, items, ob, LNV_TEXT_ALIGNOF(LyItemRun_));
                        }
                        items = na;
                        items_cap = nc;
                    }
                    it = &items[nitems];
                    memset(it, 0, sizeof(*it));
                    it->cp_start = cl->cp_start;
                    it->cp_end = cl->cp_end;
                    it->style_idx = cl->style_idx;
                    it->face = match.face;
                    it->synthesis = match.synthesis;
                    it->bidi_level = blevel;
                    it->hb_script = hbs;
                    it->is_tab = cl->is_tab;
                    it->is_hard_break = cl->is_hard_break;
                    cl->item_idx = (uint32_t)nitems;
                    nitems++;
                }
            }

            /* Stage 5: Initial shaping of paragraph item runs (HarfBuzz hb-ot + engine shaping cache). */
            for (i = 0u; i < nitems; ++i) {
                LyItemRun_ *it = &items[i];
                const LnvTextStyle *st = &desc->styles[it->style_idx];
                const char *lang = (st->lang != NULL && st->lang[0] != '\0') ? st->lang : engine->default_lang;
                if (it->is_tab || it->is_hard_break || it->face == NULL) continue;
                res = ly_shape_slice(engine, hb_buf, it->face, text_copy, cps, byte_starts, para_cp,
                                     para_cp + content_len, it->cp_start, it->cp_end, it->hb_script,
                                     (it->bidi_level & 1u) != 0u ? HB_DIRECTION_RTL : HB_DIRECTION_LTR, lang,
                                     st->features, st->feature_count, ly_style_is_spaced(st, it->hb_script),
                                     &it->glyphs, &it->glyph_count);
                if (res != LNV_OK) goto para_cleanup;
            }

            /* Map shaped glyph advances back onto grapheme clusters for Stage 6 line breaking. */
            {
                size_t ci = 0u;
                for (i = 0u; i < nitems; ++i) {
                    const LyItemRun_ *it = &items[i];
                    size_t c_begin = ci;
                    size_t c_end;
                    while (ci < nclusters && clusters[ci].item_idx == (uint32_t)i) ci++;
                    c_end = ci;
                    if (it->is_tab || it->is_hard_break || it->face == NULL || it->glyph_count == 0u) continue;
                    {
                        const LnvTextStyle *st = &desc->styles[it->style_idx];
                        float scale = st->size / (float)it->face->upem;
                        bool apply_ls = ly_style_is_spaced(st, it->hb_script);
                        size_t base_byte = byte_starts[it->cp_start];
                        uint32_t gi;
                        for (gi = 0u; gi < it->glyph_count; ++gi) {
                            size_t gbyte = base_byte + (size_t)it->glyphs[gi].cluster_delta;
                            float adv = (float)it->glyphs[gi].x_advance * scale;
                            /* Binary search cluster in [c_begin, c_end) whose byte range contains gbyte. */
                            size_t lo = c_begin, hi = c_end;
                            if (apply_ls) {
                                bool is_last = (gi + 1u == it->glyph_count) ||
                                               (it->glyphs[gi + 1u].cluster_delta != it->glyphs[gi].cluster_delta);
                                if (is_last) adv += st->letter_spacing;
                            }
                            while (lo + 1u < hi) {
                                size_t mid = lo + (hi - lo) / 2u;
                                if (byte_starts[clusters[mid].cp_start] <= gbyte) lo = mid;
                                else hi = mid;
                            }
                            clusters[lo].advance += adv;
                        }
                    }
                }
            }

            /* Stage 6: Line breaking & wrapping. */
            {
                size_t line_c0 = 0u;
                bool do_wrap = (desc->wrap != LNV_TEXT_WRAP_NONE) && (desc->max_width > 0.0f);

                while (line_c0 < nclusters) {
                    size_t c = line_c0;
                    size_t last_break_c = line_c0;
                    float cur_w = 0.0f;
                    bool soft_wrapped = false;
                    size_t line_c1 = nclusters;
                    size_t vis_end_c;
                    LyLineDraft_ dr;

                    while (c < nclusters) {
                        const LyCluster_ *cl = &clusters[c];
                        float adv = cl->advance;

                        if (cl->is_hard_break) {
                            line_c1 = c + 1u;
                            break;
                        }
                        if (cl->is_tab) {
                            float next_stop = (floorf(cur_w / tab_stop) + 1.0f) * tab_stop;
                            adv = next_stop - cur_w;
                            clusters[c].advance = adv;
                        }

                        if (do_wrap && !cl->is_space && (cur_w + adv > desc->max_width + 1e-4f)) {
                            if (last_break_c > line_c0) {
                                line_c1 = last_break_c;
                            } else if (c > line_c0) {
                                /* Over-wide word: break at grapheme boundary (RFC-0008 §4). */
                                line_c1 = c;
                            } else {
                                /* Always make progress: take at least 1 cluster. */
                                line_c1 = c + 1u;
                            }
                            soft_wrapped = true;
                            break;
                        }

                        cur_w += adv;
                        if (desc->wrap == LNV_TEXT_WRAP_CHAR || cl->break_after == 1u) {
                            last_break_c = c + 1u;
                        }
                        c++;
                    }

                    /* Exclude trailing hard-break cluster from visual shaping range. */
                    vis_end_c = line_c1;
                    if (vis_end_c > line_c0 && clusters[vis_end_c - 1u].is_hard_break) {
                        vis_end_c--;
                    }

                    memset(&dr, 0, sizeof(dr));
                    dr.cp_start = clusters[line_c0].cp_start;
                    dr.cp_end = (line_c1 < nclusters) ? clusters[line_c1].cp_start : (para_cp + para_len);
                    dr.vis_cp_end = (vis_end_c > line_c0) ? clusters[vis_end_c - 1u].cp_end : dr.cp_start;
                    dr.c0 = line_c0;
                    dr.vis_c1 = vis_end_c;
                    dr.raw_width = cur_w;
                    dr.rtl = para_rtl;
                    dr.soft_wrapped = soft_wrapped;
                    dr.ellipsis_style =
                        (vis_end_c > line_c0) ? clusters[vis_end_c - 1u].style_idx : clusters[line_c0].style_idx;

                    if (ndrafts == drafts_cap) {
                        size_t nc = drafts_cap == 0u ? 8u : drafts_cap * 2u;
                        size_t ob = drafts_cap * sizeof(LyLineDraft_);
                        size_t nb = 0u;
                        LyLineDraft_ *na;
                        if (lnv_mul_overflow_size(nc, sizeof(LyLineDraft_), &nb)) {
                            res = LNV_ERR_OUT_OF_MEMORY;
                            goto para_cleanup;
                        }
                        na = (LyLineDraft_ *)lnv_alloc(alloc, nb, LNV_TEXT_ALIGNOF(LyLineDraft_));
                        if (na == NULL) {
                            res = LNV_ERR_OUT_OF_MEMORY;
                            goto para_cleanup;
                        }
                        if (drafts != NULL) {
                            memcpy(na, drafts, ob);
                            lnv_free(alloc, drafts, ob, LNV_TEXT_ALIGNOF(LyLineDraft_));
                        }
                        drafts = na;
                        drafts_cap = nc;
                    }
                    drafts[ndrafts++] = dr;
                    line_c0 = line_c1;

                    /* If max_lines would be exceeded by remaining lines in this paragraph or next paragraphs: */
                    if (desc->max_lines > 0u && (b.line_count + (uint32_t)ndrafts) >= desc->max_lines) {
                        if (line_c0 < nclusters || (para_cp + para_len < ncp) || sep_len > 0u) {
                            truncated = true;
                            if (desc->overflow != LNV_TEXT_OVERFLOW_CLIP) {
                                drafts[ndrafts - 1u].has_ellipsis = true;
                            }
                        }
                        break;
                    }
                }
            }

            /* Stage 7 & 8: For each finalized line, handle ellipsis trimming, UAX #9 L1-L2 visual
             * reordering, re-shaping split runs, positioning, line height, and decorations. */
            {
                LyParaEmitCtx_ ec;
                const SBBidiType *bidi_types = SBAlgorithmGetBidiTypesPtr(algo);

                ec.engine = engine;
                ec.alloc = alloc;
                ec.desc = desc;
                ec.hb_buf = hb_buf;
                ec.text_copy = text_copy;
                ec.cps = cps;
                ec.byte_starts = byte_starts;
                ec.cp_styles = cp_styles;
                ec.items = items;
                ec.nitems = nitems;
                ec.tab_stop = tab_stop;
                ec.b = &b;
                ec.missing_glyphs = &missing_glyphs;

                for (i = 0u; i < ndrafts; ++i) {
                    LyLineDraft_ *dr = &drafts[i];
                    uint32_t line_idx = 0u;
                    uint32_t run_begin = b.run_count;
                    LnvTextLine ln;
                    float pen_x = 0.0f;
                    LnvTextOverflow eff_ov = desc->overflow;
                    /* Up to here goes the text that this line has or stands for: to its own end, and that of the last line shown, if it
                     * is shortened at the start or in the middle, to the end of the paragraph. */
                    size_t tail_c1 = dr->vis_c1, tail_vis_end = dr->vis_cp_end, tail_end = dr->cp_end;

                    /* Check WRAP_NONE + max_width overflow (CLIP sets truncated; ELLIPSIS* trims with "..."). */
                    if (!dr->has_ellipsis && desc->wrap == LNV_TEXT_WRAP_NONE && desc->max_width > 0.0f &&
                        dr->raw_width > desc->max_width + 1e-4f) {
                        truncated = true;
                        if (desc->overflow != LNV_TEXT_OVERFLOW_CLIP) {
                            dr->has_ellipsis = true;
                        }
                    }

                    if (dr->has_ellipsis) {
                        bool cut_by_max_lines = (desc->max_lines > 0u &&
                                                 (b.line_count + (uint32_t)ndrafts) >= desc->max_lines &&
                                                 i + 1u == ndrafts);
                        bool has_hidden_paras = cut_by_max_lines && ((para_cp + para_len < ncp) || sep_len > 0u);
                        /* U+2028, VT and FF end a line that somebody wrote, as the end of a paragraph does. */
                        if (cut_by_max_lines && eff_ov > LNV_TEXT_OVERFLOW_ELLIPSIS) {
                            size_t ci;
                            for (ci = dr->vis_c1; ci < nclusters && !has_hidden_paras; ++ci) has_hidden_paras = clusters[ci].is_hard_break;
                        }
                        if (eff_ov > LNV_TEXT_OVERFLOW_ELLIPSIS && (desc->max_width <= 0.0f || has_hidden_paras)) {
                            eff_ov = LNV_TEXT_OVERFLOW_ELLIPSIS;
                        }
                        if (eff_ov > LNV_TEXT_OVERFLOW_ELLIPSIS && cut_by_max_lines) {
                            tail_c1 = nclusters;
                            tail_vis_end = tail_end = para_cp + para_len;
                        }
                    }

                    memset(&ln, 0, sizeof(ln));
                    ln.start = byte_starts[dr->cp_start];
                    ln.end = byte_starts[tail_end];
                    ln.rtl = dr->rtl;
                    res = ly_builder_push_line(&b, &ln, &line_idx);
                    if (res != LNV_OK) goto para_cleanup;

                    if (dr->has_ellipsis) {
                        const LnvTextStyle *est = &desc->styles[dr->ellipsis_style];
                        const char *elang =
                            (est->lang != NULL && est->lang[0] != '\0') ? est->lang : engine->default_lang;
                        const LnvFontFace *ell_face = NULL;
                        uint32_t ell_synth = 0u;
                        LnvTextShapedGlyph_ *ell_glyphs = NULL;
                        uint32_t ell_ng = 0u;
                        float ell_w = 0.0f;

                        res = ly_shape_ellipsis(engine, fonts, hb_buf, est, elang, dr->rtl, &ell_face, &ell_synth,
                                                &ell_glyphs, &ell_ng, &ell_w);
                        if (res == LNV_OK) {
                            res = ly_emit_ellipsized_line(&ec, line_idx, dr, eff_ov, clusters, dr->c0, tail_c1, para_cp,
                                                          tail_vis_end, levels, bidi_types, ell_face, ell_synth,
                                                          ell_glyphs, ell_ng, ell_w, &pen_x);
                        }
                        if (ell_glyphs != NULL) {
                            lnv_free(alloc, ell_glyphs, (size_t)ell_ng * sizeof(LnvTextShapedGlyph_),
                                     LNV_TEXT_ALIGNOF(LnvTextShapedGlyph_));
                        }
                        if (res != LNV_OK) goto para_cleanup;
                    } else {
                        size_t trim_vis_end = dr->vis_cp_end;
                        if (dr->soft_wrapped) {
                            size_t ci = dr->vis_c1;
                            while (ci > dr->c0) {
                                ci--;
                                b.perf_scan_steps++;
                                if (clusters[ci].is_space) trim_vis_end = clusters[ci].cp_start;
                                else break;
                            }
                        }

                        /* Stage 7: SheenBidi in-line visual reordering (UAX #9 L1-L2). */
                        {
                            uint32_t after_tab_run = run_begin;
                            if (trim_vis_end > dr->cp_start) {
                                SBLineRef sb_line = SBParagraphCreateLine(para, (SBUInteger)dr->cp_start,
                                                                          (SBUInteger)(trim_vis_end - dr->cp_start));
                                if (sb_line == NULL) {
                                    res = LNV_ERR_OUT_OF_MEMORY;
                                    goto para_cleanup;
                                }
                                {
                                    SBUInteger rc = SBLineGetRunCount(sb_line);
                                    const SBRun *sbruns = SBLineGetRunsPtr(sb_line);
                                    SBUInteger ridx;
                                    for (ridx = 0u; ridx < rc; ++ridx) {
                                        size_t r0 = (size_t)sbruns[ridx].offset;
                                        size_t r1 = r0 + (size_t)sbruns[ridx].length;
                                        res = ly_emit_item_range(&ec, line_idx, r0, r1, (uint8_t)sbruns[ridx].level,
                                                                 dr->cp_start, trim_vis_end, &pen_x, &after_tab_run);
                                        if (res != LNV_OK) break;
                                    }
                                }
                                SBLineRelease(sb_line);
                                if (res != LNV_OK) goto para_cleanup;
                            }
                            if (desc->align == LNV_TEXT_ALIGN_JUSTIFY && desc->max_width > 0.0f &&
                                desc->wrap != LNV_TEXT_WRAP_NONE && dr->soft_wrapped) {
                                ly_justify_line(&b, text_copy, text_len, after_tab_run, b.run_count, desc->max_width,
                                                &pen_x);
                            }
                        }
                    }

                    b.lines[line_idx].width = pen_x;
                    ly_finalize_line_metrics(fonts, desc->styles, engine->default_lang, desc, &b, line_idx, run_begin,
                                             b.run_count, dr->ellipsis_style, &cur_y);
                    res = ly_emit_line_decorations(desc->styles, &b, line_idx, run_begin, b.run_count);
                    if (res != LNV_OK) goto para_cleanup;
                }
            }

        para_cleanup:
            if (items != NULL) {
                for (i = 0u; i < nitems; ++i) {
                    if (items[i].glyphs != NULL && items[i].glyph_count > 0u) {
                        lnv_free(alloc, items[i].glyphs, (size_t)items[i].glyph_count * sizeof(LnvTextShapedGlyph_),
                                 LNV_TEXT_ALIGNOF(LnvTextShapedGlyph_));
                    }
                }
                lnv_free(alloc, items, items_cap * sizeof(LyItemRun_), LNV_TEXT_ALIGNOF(LyItemRun_));
            }
            if (drafts != NULL) {
                lnv_free(alloc, drafts, drafts_cap * sizeof(LyLineDraft_), LNV_TEXT_ALIGNOF(LyLineDraft_));
            }
            if (clusters != NULL) lnv_free(alloc, clusters, content_len * sizeof(LyCluster_), LNV_TEXT_ALIGNOF(LyCluster_));
            if (lbreaks != NULL) lnv_free(alloc, lbreaks, content_len, 1u);
            if (gbreaks != NULL) lnv_free(alloc, gbreaks, content_len, 1u);
            if (scripts != NULL) lnv_free(alloc, scripts, content_len * sizeof(SBScript), LNV_TEXT_ALIGNOF(SBScript));
            SBParagraphRelease(para);
            if (res != LNV_OK) goto fail;

            para_cp += para_len;
        }

        /* If text ended with a paragraph separator ("\n", "\r\n", U+2029), emit trailing empty line
         * (unless max_lines already cut us off). */
        if (last_had_sep) {
            if (desc->max_lines > 0u && b.line_count >= desc->max_lines) {
                truncated = true;
            } else {
                LnvTextLine ln;
                uint32_t li = 0u;
                memset(&ln, 0, sizeof(ln));
                ln.start = text_len;
                ln.end = text_len;
                ln.rtl = (desc->direction == LNV_TEXT_DIRECTION_RTL);
                res = ly_builder_push_line(&b, &ln, &li);
                if (res != LNV_OK) goto fail;
                ly_finalize_line_metrics(fonts, desc->styles, engine->default_lang, desc, &b, li, b.run_count,
                                         b.run_count, cp_styles[ncp - 1u], &cur_y);
            }
        }
    }

assemble:
    /* Horizontal alignment pass (RFC-0008 §4: when max_width == 0, align against widest line). */
    {
        float max_line_w = 0.0f;
        float align_w;
        uint32_t li, ri, di;

        for (li = 0u; li < b.line_count; ++li) {
            if (b.lines[li].width > max_line_w) max_line_w = b.lines[li].width;
        }
        align_w = (desc->max_width > 0.0f) ? desc->max_width : max_line_w;

        for (li = 0u; li < b.line_count; ++li) {
            LnvTextAlign eff = desc->align;
            float dx = 0.0f;
            if (eff == LNV_TEXT_ALIGN_START || eff == LNV_TEXT_ALIGN_JUSTIFY) {
                eff = b.lines[li].rtl ? LNV_TEXT_ALIGN_RIGHT : LNV_TEXT_ALIGN_LEFT;
            } else if (eff == LNV_TEXT_ALIGN_END) {
                eff = b.lines[li].rtl ? LNV_TEXT_ALIGN_LEFT : LNV_TEXT_ALIGN_RIGHT;
            }

            if (eff == LNV_TEXT_ALIGN_RIGHT) dx = align_w - b.lines[li].width;
            else if (eff == LNV_TEXT_ALIGN_CENTER) dx = (align_w - b.lines[li].width) * 0.5f;
            b.lines[li].x = dx;
        }

        /* Apply line.x to every run, glyph position, and decoration rectangle. */
        for (ri = 0u; ri < b.run_count; ++ri) {
            LnvTextRunInternal_ *run = &b.runs[ri];
            float dx = b.lines[run->pub.line].x;
            uint32_t g0 = run->glyph_offset;
            uint32_t gn = run->pub.glyph_count;
            uint32_t gi;
            run->x_min += dx;
            run->x_max += dx;
            run->pub.glyphs = b.glyphs + g0;
            run->pub.positions = b.positions + g0;
            if (dx != 0.0f) {
                for (gi = 0u; gi < gn; ++gi) {
                    b.positions[g0 + gi].x += dx;
                }
            }
        }
        /* Shift each decoration by its exact owning line's alignment offset. */
        for (di = 0u; di < b.dec_count; ++di) {
            b.decs[di].rect.x += b.lines[b.dec_lines[di] & ~LNV_TEXT_DEC_EXPLICIT_COLOR_].x;
        }

        /* Build final immutable LnvTextLayout object. */
        layout = (LnvTextLayout *)lnv_text_alloc_zero_(alloc, sizeof(LnvTextLayout), LNV_TEXT_ALIGNOF(LnvTextLayout));
        if (layout == NULL) {
            res = LNV_ERR_OUT_OF_MEMORY;
            goto fail;
        }
        layout->alloc = alloc;
        layout->fonts = fonts;
        lnv_font_collection_retain(fonts);
        layout->text = text_copy;
        text_copy = NULL;
        layout->text_len = text_len;
        layout->max_width = desc->max_width;
        layout->align = desc->align;

        layout->metrics.width = max_line_w;
        layout->metrics.height = cur_y;
        layout->metrics.first_baseline = b.line_count > 0u ? b.lines[0].baseline : 0.0f;
        layout->metrics.line_count = b.line_count;
        layout->metrics.missing_glyphs = missing_glyphs;
        layout->metrics.truncated = truncated;

        /* Shrink/transfer builder arrays to layout (store exact capacities by realloc-trimming or exact size). */
        if (b.line_count > 0u) {
            size_t sz = (size_t)b.line_count * sizeof(LnvTextLine);
            layout->lines = (LnvTextLine *)lnv_alloc(alloc, sz, LNV_TEXT_ALIGNOF(LnvTextLine));
            if (layout->lines == NULL) {
                res = LNV_ERR_OUT_OF_MEMORY;
                goto fail;
            }
            memcpy(layout->lines, b.lines, sz);
            layout->line_count = b.line_count;
        }
        if (b.glyph_count > 0u) {
            size_t sg = (size_t)b.glyph_count * sizeof(uint32_t);
            size_t sp = (size_t)b.glyph_count * sizeof(LnvVec2);
            size_t sc = (size_t)b.glyph_count * sizeof(size_t);
            size_t sa = (size_t)b.glyph_count * sizeof(float);
            /* Set first: lnv_text_layout_destroy frees each non-NULL array by total_glyphs, which
             * must already be right when only some of the four allocations succeed. */
            layout->total_glyphs = b.glyph_count;
            layout->glyphs = (uint32_t *)lnv_alloc(alloc, sg, LNV_TEXT_ALIGNOF(uint32_t));
            layout->positions = (LnvVec2 *)lnv_alloc(alloc, sp, LNV_TEXT_ALIGNOF(LnvVec2));
            layout->glyph_clusters = (size_t *)lnv_alloc(alloc, sc, LNV_TEXT_ALIGNOF(size_t));
            layout->glyph_advances = (float *)lnv_alloc(alloc, sa, LNV_TEXT_ALIGNOF(float));
            if (layout->glyphs == NULL || layout->positions == NULL || layout->glyph_clusters == NULL ||
                layout->glyph_advances == NULL) {
                res = LNV_ERR_OUT_OF_MEMORY;
                goto fail;
            }
            memcpy(layout->glyphs, b.glyphs, sg);
            memcpy(layout->positions, b.positions, sp);
            memcpy(layout->glyph_clusters, b.glyph_clusters, sc);
            memcpy(layout->glyph_advances, b.glyph_advances, sa);
        }
        if (b.run_count > 0u) {
            size_t sr = (size_t)b.run_count * sizeof(LnvTextRunInternal_);
            layout->runs = (LnvTextRunInternal_ *)lnv_alloc(alloc, sr, LNV_TEXT_ALIGNOF(LnvTextRunInternal_));
            if (layout->runs == NULL) {
                res = LNV_ERR_OUT_OF_MEMORY;
                goto fail;
            }
            memcpy(layout->runs, b.runs, sr);
            layout->run_count = b.run_count;
            for (ri = 0u; ri < layout->run_count; ++ri) {
                layout->runs[ri].pub.glyphs = layout->glyphs + layout->runs[ri].glyph_offset;
                layout->runs[ri].pub.positions = layout->positions + layout->runs[ri].glyph_offset;
            }
        }
        if (b.dec_count > 0u) {
            size_t sd = (size_t)b.dec_count * sizeof(LnvTextDecorationRect);
            size_t sl = (size_t)b.dec_count * sizeof(uint32_t);
            layout->decoration_count = b.dec_count;
            layout->decorations =
                (LnvTextDecorationRect *)lnv_alloc(alloc, sd, LNV_TEXT_ALIGNOF(LnvTextDecorationRect));
            layout->dec_lines = (uint32_t *)lnv_alloc(alloc, sl, LNV_TEXT_ALIGNOF(uint32_t));
            if (layout->decorations == NULL || layout->dec_lines == NULL) {
                res = LNV_ERR_OUT_OF_MEMORY;
                goto fail;
            }
            memcpy(layout->decorations, b.decs, sd);
            memcpy(layout->dec_lines, b.dec_lines, sl);
        }
    }

    if (algo != NULL) SBAlgorithmRelease(algo);
    if (hb_buf != NULL || script_loc_v != NULL) lnv_text_scratch_release_(engine, hb_buf, script_loc_v);
    if (cp_styles != NULL) lnv_free(alloc, cp_styles, text_len * sizeof(uint32_t), LNV_TEXT_ALIGNOF(uint32_t));
    if (byte_starts != NULL) lnv_free(alloc, byte_starts, (text_len + 1u) * sizeof(size_t), LNV_TEXT_ALIGNOF(size_t));
    if (cps != NULL) lnv_free(alloc, cps, text_len * sizeof(uint32_t), LNV_TEXT_ALIGNOF(uint32_t));
    ly_builder_free(&b);

    *out_layout = layout;
    return LNV_OK;

fail:
    if (layout != NULL) lnv_text_layout_destroy(layout);
    if (algo != NULL) SBAlgorithmRelease(algo);
    if (hb_buf != NULL || script_loc_v != NULL) lnv_text_scratch_release_(engine, hb_buf, script_loc_v);
    if (cp_styles != NULL) lnv_free(alloc, cp_styles, text_len * sizeof(uint32_t), LNV_TEXT_ALIGNOF(uint32_t));
    if (byte_starts != NULL) lnv_free(alloc, byte_starts, (text_len + 1u) * sizeof(size_t), LNV_TEXT_ALIGNOF(size_t));
    if (cps != NULL) lnv_free(alloc, cps, text_len * sizeof(uint32_t), LNV_TEXT_ALIGNOF(uint32_t));
    if (text_copy != NULL) lnv_free(alloc, text_copy, text_len + 1u, 1u);
    ly_builder_free(&b);
    return res;
}

void lnv_text_layout_destroy(LnvTextLayout *layout)
{
    const LnvAllocator *alloc;
    if (layout == NULL) return;
    alloc = layout->alloc;

    if (layout->dec_lines != NULL && layout->decoration_count > 0u) {
        lnv_free(alloc, layout->dec_lines, (size_t)layout->decoration_count * sizeof(uint32_t),
                 LNV_TEXT_ALIGNOF(uint32_t));
    }
    if (layout->decorations != NULL && layout->decoration_count > 0u) {
        lnv_free(alloc, layout->decorations, (size_t)layout->decoration_count * sizeof(LnvTextDecorationRect),
                 LNV_TEXT_ALIGNOF(LnvTextDecorationRect));
    }
    if (layout->runs != NULL && layout->run_count > 0u) {
        lnv_free(alloc, layout->runs, (size_t)layout->run_count * sizeof(LnvTextRunInternal_),
                 LNV_TEXT_ALIGNOF(LnvTextRunInternal_));
    }
    if (layout->glyphs != NULL && layout->total_glyphs > 0u) {
        lnv_free(alloc, layout->glyphs, (size_t)layout->total_glyphs * sizeof(uint32_t), LNV_TEXT_ALIGNOF(uint32_t));
    }
    if (layout->positions != NULL && layout->total_glyphs > 0u) {
        lnv_free(alloc, layout->positions, (size_t)layout->total_glyphs * sizeof(LnvVec2), LNV_TEXT_ALIGNOF(LnvVec2));
    }
    if (layout->glyph_clusters != NULL && layout->total_glyphs > 0u) {
        lnv_free(alloc, layout->glyph_clusters, (size_t)layout->total_glyphs * sizeof(size_t),
                 LNV_TEXT_ALIGNOF(size_t));
    }
    if (layout->glyph_advances != NULL && layout->total_glyphs > 0u) {
        lnv_free(alloc, layout->glyph_advances, (size_t)layout->total_glyphs * sizeof(float), LNV_TEXT_ALIGNOF(float));
    }
    if (layout->lines != NULL && layout->line_count > 0u) {
        lnv_free(alloc, layout->lines, (size_t)layout->line_count * sizeof(LnvTextLine),
                 LNV_TEXT_ALIGNOF(LnvTextLine));
    }
    if (layout->text != NULL) {
        lnv_free(alloc, layout->text, layout->text_len + 1u, 1u);
    }
    if (layout->fonts != NULL) {
        lnv_font_collection_release(layout->fonts);
    }
    lnv_free(alloc, layout, sizeof(LnvTextLayout), LNV_TEXT_ALIGNOF(LnvTextLayout));
}

/* ---- Result queries (RFC-0008 §5) ------------------------------------------------------------ */

LnvTextEngine *lnv_text_layout_engine(const LnvTextLayout *layout)
{
    return (layout != NULL && layout->fonts != NULL) ? layout->fonts->engine : NULL;
}

void lnv_text_layout_metrics(const LnvTextLayout *layout, LnvTextMetrics *out_metrics)
{
    if (out_metrics == NULL) return;
    if (layout == NULL) {
        memset(out_metrics, 0, sizeof(*out_metrics));
        return;
    }
    *out_metrics = layout->metrics;
}

bool lnv_text_layout_line(const LnvTextLayout *layout, uint32_t index, LnvTextLine *out_line)
{
    if (layout == NULL || out_line == NULL || index >= layout->line_count) return false;
    *out_line = layout->lines[index];
    return true;
}

uint32_t lnv_text_layout_run_count(const LnvTextLayout *layout)
{
    return layout != NULL ? layout->run_count : 0u;
}

bool lnv_text_layout_run(const LnvTextLayout *layout, uint32_t index, LnvGlyphRun *out_run)
{
    if (layout == NULL || out_run == NULL || index >= layout->run_count) return false;
    *out_run = layout->runs[index].pub;
    return true;
}

uint32_t lnv_text_layout_decoration_count(const LnvTextLayout *layout)
{
    return layout != NULL ? layout->decoration_count : 0u;
}

bool lnv_text_layout_decoration(const LnvTextLayout *layout, uint32_t index, LnvTextDecorationRect *out_rect)
{
    if (layout == NULL || out_rect == NULL || index >= layout->decoration_count) return false;
    *out_rect = layout->decorations[index];
    return true;
}

uint32_t lnv_text_layout_decoration_line_(const LnvTextLayout *layout, uint32_t index)
{
    if (layout == NULL || layout->dec_lines == NULL || index >= layout->decoration_count) return 0u;
    return layout->dec_lines[index] & ~LNV_TEXT_DEC_EXPLICIT_COLOR_;
}
