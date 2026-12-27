/*
 * Lunivect UI - letterSpacing and fontFeatures (RFC-0038 §2.1, §2.2): the parser of the feature list and the table that
 * the nodes share their values in (see LnvUiTextExt_).
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"

#include <string.h>

/* ==== The feature list ======================================================================= */

/* The layout compiler checks literals with a parser of its own, because it does not use the UI
 * (lnvl_sema_values.c); tests/unit/test_font_features_cases.h holds for both. */

static size_t lnv_uitext_skip_spaces_(const char *s, size_t len, size_t i)
{
    while (i < len && s[i] == ' ') i++;
    return i;
}

bool lnv_uitext_parse_features_(const char *text, size_t len, LnvFontFeature *out, uint32_t *out_count)
{
    size_t i = lnv_uitext_skip_spaces_(text, len, 0u);
    uint32_t items = 0u, count = 0u;
    *out_count = 0u;
    if (i == len) return true;
    for (;;) {
        uint32_t tag = 0u, value = 1u, k;
        if (++items > LNV_UI_MAX_FONT_FEATURES) return false;
        if (len - i < 4u) return false;
        for (k = 0u; k < 4u; ++k, ++i) {
            char c = text[i];
            if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))) return false;
            tag = (tag << 8) | (uint32_t)(uint8_t)c;
        }
        i = lnv_uitext_skip_spaces_(text, len, i);
        if (i < len && text[i] == '=') {
            i = lnv_uitext_skip_spaces_(text, len, i + 1u);
            if (i == len || text[i] < '0' || text[i] > '9') return false;
            for (value = 0u; i < len && text[i] >= '0' && text[i] <= '9'; ++i) {
                value = value * 10u + (uint32_t)(text[i] - '0');
                if (value > 65535u) return false;
            }
            i = lnv_uitext_skip_spaces_(text, len, i);
        }
        for (k = 0u; k < count && out[k].tag != tag; ++k) { }
        if (k == count) count++;
        out[k].tag = tag;
        out[k].value = value;
        if (i == len) break;
        if (text[i] != ',') return false;
        i = lnv_uitext_skip_spaces_(text, len, i + 1u);
    }
    *out_count = count;
    return true;
}

/* Bridge for the layout runtime (layout_internal.h): a binding that yields a mistake is an error of the binding. */
bool lnv_ui_text_ok_(const LnvUi *ui, LnvNode node, LnvPropId prop, const char *text, size_t len);
bool lnv_ui_text_ok_(const LnvUi *ui, LnvNode node, LnvPropId prop, const char *text, size_t len)
{
    const LnvUiNode_ *n;
    const LnvUiClassEntry_ *cls;
    if (text == NULL) {
        text = "";
        len = 0u;
    }
    if (prop == LNV_PROP_FONT_FEATURES) {
        LnvFontFeature features[LNV_UI_MAX_FONT_FEATURES];
        uint32_t count = 0u;
        return lnv_uitext_parse_features_(text, len, features, &count);
    }
    n = lnv_ui_get_node_(ui, node);
    cls = n != NULL ? lnv_uireg_class_by_id_(ui, n->widget_id) : NULL;
    return cls == NULL || cls->hooks == NULL || cls->hooks->text_ok == NULL || cls->hooks->text_ok(ui, n, prop, text, len);
}

/* ==== The table ============================================================================== */

static uint32_t lnv_uitext_ext_hash_(float letter_spacing, uint32_t features_str)
{
    uint32_t bits = 0u;
    memcpy(&bits, &letter_spacing, sizeof(bits));
    return (uint32_t)lnv_hash_u64(((uint64_t)features_str << 32) | bits);
}

static bool lnv_uitext_ext_grow_(LnvUi *ui)
{
    LnvUiTextExtTable_ *t = &ui->text_exts;
    uint32_t ncap = t->cap == 0u ? 8u : t->cap * 2u;
    LnvUiTextExt_ *ne;
    uint16_t *nb;
    uint32_t i;
    if (ncap > 0x10000u) return false;
    nb = (uint16_t *)lnv_alloc(ui->alloc, (size_t)ncap * sizeof(uint16_t), LNV_ALIGNOF(uint16_t));
    if (nb == NULL) return false;
    memset(nb, 0, (size_t)ncap * sizeof(uint16_t));
    ne = (LnvUiTextExt_ *)lnv_realloc(ui->alloc, t->entries, (size_t)t->cap * sizeof(LnvUiTextExt_),
                                      (size_t)ncap * sizeof(LnvUiTextExt_), LNV_ALIGNOF(LnvUiTextExt_));
    if (ne == NULL) {
        lnv_free(ui->alloc, nb, (size_t)ncap * sizeof(uint16_t), LNV_ALIGNOF(uint16_t));
        return false;
    }
    if (t->count == 0u) {
        memset(&ne[0], 0, sizeof(ne[0]));
        t->count = 1u;
    }
    /* Only called when no entry is free, so each of them belongs in a bucket. */
    for (i = 1u; i < t->count; ++i) {
        uint32_t b = lnv_uitext_ext_hash_(ne[i].letter_spacing, ne[i].features_str) & (ncap - 1u);
        ne[i].next = nb[b];
        nb[b] = (uint16_t)i;
    }
    if (t->buckets != NULL) {
        lnv_free(ui->alloc, t->buckets, (size_t)t->cap * sizeof(uint16_t), LNV_ALIGNOF(uint16_t));
    }
    t->entries = ne;
    t->buckets = nb;
    t->cap = ncap;
    return true;
}

/* The features of `features_str`, which every value that got as far as here has been checked for. */
static bool lnv_uitext_ext_fill_features_(LnvUi *ui, LnvUiTextExt_ *e)
{
    LnvUiTextExtTable_ *t = &ui->text_exts;
    LnvFontFeature parsed[LNV_UI_MAX_FONT_FEATURES];
    const LnvFontFeature *src = parsed;
    uint32_t count = 0u, i;
    if (e->features_str == 0u) return true;
    /* While only the spacing changes, for example in an animation, the list need not be read again. */
    for (i = 1u; i < t->count; ++i) {
        const LnvUiTextExt_ *o = &t->entries[i];
        if (o != e && o->refcount > 0u && o->features_str == e->features_str) {
            src = o->features;
            count = o->feature_count;
            break;
        }
    }
    if (i == t->count) {
        size_t len = 0u;
        const char *s = lnv_uival_str_cstr_(&ui->strings, e->features_str, &len);
        t->parses_for_test++;
        if (!lnv_uitext_parse_features_(s, len, parsed, &count)) count = 0u;
    }
    if (count == 0u) return true;
    e->features = (LnvFontFeature *)lnv_alloc(ui->alloc, (size_t)count * sizeof(LnvFontFeature),
                                              LNV_ALIGNOF(LnvFontFeature));
    if (e->features == NULL) return false;
    memcpy(e->features, src, (size_t)count * sizeof(LnvFontFeature));
    e->feature_count = (uint16_t)count;
    return true;
}

uint16_t lnv_uitext_ext_acquire_(LnvUi *ui, float letter_spacing, uint32_t features_str)
{
    LnvUiTextExtTable_ *t = &ui->text_exts;
    LnvUiTextExt_ *e;
    uint32_t b;
    uint16_t id;
    if (letter_spacing == 0.0f) {
        letter_spacing = 0.0f; /* not -0 */
        if (features_str == 0u) return LNV_UI_TEXT_EXT_NONE;
    }
    if (t->cap != 0u) {
        id = t->buckets[lnv_uitext_ext_hash_(letter_spacing, features_str) & (t->cap - 1u)];
        for (; id != 0u; id = t->entries[id].next) {
            e = &t->entries[id];
            if (e->letter_spacing == letter_spacing && e->features_str == features_str) {
                e->refcount++;
                return id;
            }
        }
    }
    id = t->free_head;
    if (id == 0u) {
        if (t->count == t->cap && !lnv_uitext_ext_grow_(ui)) return LNV_UI_TEXT_EXT_LOST;
        if (t->count >= LNV_UI_TEXT_EXT_LOST) return LNV_UI_TEXT_EXT_LOST;
        id = (uint16_t)t->count;
    }
    e = &t->entries[id];
    b = id == t->free_head ? e->next : 0u;
    memset(e, 0, sizeof(*e));
    e->letter_spacing = letter_spacing;
    e->features_str = features_str;
    if (!lnv_uitext_ext_fill_features_(ui, e)) {
        if (id == t->free_head) e->next = (uint16_t)b;
        return LNV_UI_TEXT_EXT_LOST;
    }
    if (id == t->free_head) t->free_head = (uint16_t)b;
    else t->count++;
    lnv_uival_str_retain_(&ui->strings, features_str);
    e->refcount = 1u;
    if (++t->last_key == LNV_UI_TEXT_KEY_LOST) t->last_key = 1u;
    e->key = t->last_key;
    b = lnv_uitext_ext_hash_(letter_spacing, features_str) & (t->cap - 1u);
    e->next = t->buckets[b];
    t->buckets[b] = id;
    return id;
}

void lnv_uitext_ext_retain_(LnvUi *ui, uint16_t ext)
{
    if (ext != LNV_UI_TEXT_EXT_NONE && ext != LNV_UI_TEXT_EXT_LOST) ui->text_exts.entries[ext].refcount++;
}

void lnv_uitext_ext_release_(LnvUi *ui, uint16_t ext)
{
    LnvUiTextExtTable_ *t = &ui->text_exts;
    LnvUiTextExt_ *e;
    uint16_t *link;
    if (ext == LNV_UI_TEXT_EXT_NONE || ext == LNV_UI_TEXT_EXT_LOST) return;
    e = &t->entries[ext];
    if (--e->refcount > 0u) return;
    link = &t->buckets[lnv_uitext_ext_hash_(e->letter_spacing, e->features_str) & (t->cap - 1u)];
    while (*link != ext) link = &t->entries[*link].next;
    *link = e->next;
    if (e->features != NULL) {
        lnv_free(ui->alloc, e->features, (size_t)e->feature_count * sizeof(LnvFontFeature),
                 LNV_ALIGNOF(LnvFontFeature));
        e->features = NULL;
    }
    lnv_uival_str_release_(&ui->strings, e->features_str);
    e->feature_count = 0u;
    e->features_str = 0u;
    e->next = t->free_head;
    t->free_head = ext;
}

void lnv_uitext_ext_table_destroy_(LnvUi *ui)
{
    LnvUiTextExtTable_ *t = &ui->text_exts;
    uint32_t i;
    for (i = 1u; i < t->count; ++i) {
        LnvUiTextExt_ *e = &t->entries[i];
        if (e->features != NULL) {
            lnv_free(ui->alloc, e->features, (size_t)e->feature_count * sizeof(LnvFontFeature),
                     LNV_ALIGNOF(LnvFontFeature));
        }
    }
    if (t->entries != NULL) {
        lnv_free(ui->alloc, t->entries, (size_t)t->cap * sizeof(LnvUiTextExt_), LNV_ALIGNOF(LnvUiTextExt_));
        lnv_free(ui->alloc, t->buckets, (size_t)t->cap * sizeof(uint16_t), LNV_ALIGNOF(uint16_t));
    }
    memset(t, 0, sizeof(*t));
}

/* ==== For whoever makes a text layout ======================================================== */

static float lnv_uitext_eval_spacing_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_LETTER_SPACING);
    LnvValue v;
    if (pe == NULL) return 0.0f;
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    return v.type == LNV_VALUE_FLOAT ? v.u.f : 0.0f;
}

float lnv_uitext_letter_spacing_(const LnvUi *ui, const LnvUiNode_ *n)
{
    uint16_t ext = n->layout_cache.text_ext;
    if (ext == LNV_UI_TEXT_EXT_NONE) return 0.0f;
    return ext != LNV_UI_TEXT_EXT_LOST ? ui->text_exts.entries[ext].letter_spacing : lnv_uitext_eval_spacing_(ui, n);
}

uint32_t lnv_uitext_key_(const LnvUi *ui, const LnvUiNode_ *n)
{
    uint16_t ext = n->layout_cache.text_ext;
    if (ext == LNV_UI_TEXT_EXT_NONE) return LNV_UI_TEXT_KEY_NONE;
    return ext != LNV_UI_TEXT_EXT_LOST ? ui->text_exts.entries[ext].key : LNV_UI_TEXT_KEY_LOST;
}

bool lnv_uitext_key_hit_(uint32_t cached, uint32_t now) { return cached == now && now != LNV_UI_TEXT_KEY_LOST; }

void lnv_uitext_ext_record_changes_(LnvUi *ui, const LnvUiNode_ *n, uint16_t prev_ext)
{
    uint16_t ext = n->layout_cache.text_ext;
    float spacing = 0.0f;
    uint32_t features = 0u;
    LnvValue ov;
    if (prev_ext == LNV_UI_TEXT_EXT_LOST) return; /* the old values are not known */
    if (prev_ext != LNV_UI_TEXT_EXT_NONE) {
        spacing = ui->text_exts.entries[prev_ext].letter_spacing;
        features = ui->text_exts.entries[prev_ext].features_str;
    }
    if (lnv_uitext_letter_spacing_(ui, n) != spacing) {
        memset(&ov, 0, sizeof(ov));
        ov.type = LNV_VALUE_FLOAT;
        ov.u.f = spacing;
        lnv_uiev_record_prop_change_(ui, n->self_handle, LNV_PROP_LETTER_SPACING, &ov);
    }
    if (ext == LNV_UI_TEXT_EXT_LOST ||
        (ext != LNV_UI_TEXT_EXT_NONE ? ui->text_exts.entries[ext].features_str : 0u) != features) {
        size_t len = 0u;
        memset(&ov, 0, sizeof(ov));
        ov.type = LNV_VALUE_STRING;
        ov.u.str.ptr = lnv_uival_str_cstr_(&ui->strings, features, &len);
        ov.u.str.len = len;
        lnv_uiev_record_prop_change_(ui, n->self_handle, LNV_PROP_FONT_FEATURES, &ov);
    }
}

void lnv_uitext_ext_view_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiTextExtView_ *out)
{
    uint16_t ext = n->layout_cache.text_ext;
    out->letter_spacing = 0.0f;
    out->feature_count = 0u;
    out->features = NULL;
    if (ext == LNV_UI_TEXT_EXT_NONE) return;
    if (ext != LNV_UI_TEXT_EXT_LOST) {
        const LnvUiTextExt_ *e = &ui->text_exts.entries[ext];
        out->letter_spacing = e->letter_spacing;
        out->feature_count = e->feature_count;
        out->features = e->features;
        return;
    }
    out->letter_spacing = lnv_uitext_eval_spacing_(ui, n);
    {
        const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_FONT_FEATURES);
        LnvValue v;
        if (pe == NULL) return;
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_STRING && v.u.str.len > 0u &&
            lnv_uitext_parse_features_(v.u.str.ptr, v.u.str.len, out->own, &out->feature_count) &&
            out->feature_count > 0u) {
            out->features = out->own;
        }
    }
}
