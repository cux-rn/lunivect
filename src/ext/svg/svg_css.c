/*
 * Lunivect Ext::Svg - <style> and style="...": which value of each property an element gets (CSS Cascading 4 §6). Selectors of one
 * element are read (`path.a`, `#b`, `*`, and several with commas); a rule with others is left out, and noted.
 * SPDX-License-Identifier: MIT
 */
#include "svg_internal.h"

#include <string.h>

#define SVG_MAX_CLASSES 32u            /* of one element */

enum { SVG_PART_TAG_, SVG_PART_CLASS_, SVG_PART_ID_ };

typedef struct SvgPart_ {
    uint32_t kind, hash;
    SvgSlice name;
} SvgPart_;

typedef struct SvgDecl_ {
    uint32_t at, id_len;               /* as SvgAttr */
    uint32_t important;
} SvgDecl_;

typedef struct SvgRule_ {              /* one selector: "a, b {}" is two */
    uint32_t part, parts;
    uint32_t decl, decls;
    uint32_t weight;                   /* the larger one wins */
} SvgRule_;

/* How values win over each other: !important, then style="...", then the selector, then the later one. 1: a plain attribute. */
#define SVG_WEIGHT_IMPORTANT_ 0x80000000u
#define SVG_WEIGHT_INLINE_ 0x40000000u
#define SVG_WEIGHT_ID_ 0x04000000u
#define SVG_WEIGHT_CLASS_ 0x00040000u
#define SVG_WEIGHT_TAG_ 0x00020000u

static bool sc_blank_(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

static bool sc_ident_(char c)
{
    const unsigned char u = (unsigned char)c;
    return (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9') || u == '-' || u == '_' || u >= 0x80u;
}

/* The first of `stops` in s[from..] that is not in quotes or in brackets that open after `from`; the end if there is none. */
static uint32_t sc_until_(const SvgDoc *d, uint32_t from, uint32_t end, const char *stops)
{
    uint32_t deep = 0u;
    char quote = '\0';
    for (; from < end; ++from) {
        const char c = d->text[from];
        if (quote != '\0') {
            if (c == '\\') ++from;
            else if (c == quote) quote = '\0';
        } else if (deep == 0u && strchr(stops, c) != NULL) {
            return from;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '(' || c == '[' || c == '{') {
            ++deep;
        } else if ((c == ')' || c == ']' || c == '}') && deep != 0u) {
            --deep;
        }
    }
    return end;
}

/* Comments become blanks. */
static void sc_blank_comments_(SvgDoc *d, SvgSlice s)
{
    const uint32_t end = s.at + s.len;
    uint32_t i = s.at;
    while (i + 1u < end) {
        if (d->text[i] != '/' || d->text[i + 1u] != '*') {
            ++i;
            continue;
        }
        d->text[i] = d->text[i + 1u] = ' ';
        for (i += 2u; i < end; ++i) {
            const bool last = d->text[i] == '*' && i + 1u < end && d->text[i + 1u] == '/';
            if (last) d->text[i + 1u] = ' ';
            if (d->text[i] != '\n') d->text[i] = ' ';
            if (last) break;
        }
    }
}

/* What only an attribute has: in a style it means nothing. */
static bool sc_property_(uint32_t id)
{
    switch (id) {
    case SVG_A_CLASS: case SVG_A_CLIP_UNITS: case SVG_A_FX: case SVG_A_FY: case SVG_A_GRADIENT_TRANSFORM: case SVG_A_GRADIENT_UNITS:
    case SVG_A_HREF: case SVG_A_ID: case SVG_A_MASK_CONTENT_UNITS: case SVG_A_MASK_UNITS: case SVG_A_OFFSET: case SVG_A_POINTS:
    case SVG_A_PRESERVE_ASPECT: case SVG_A_REQUIRED_EXTENSIONS: case SVG_A_REQUIRED_FEATURES: case SVG_A_SPREAD: case SVG_A_STYLE:
    case SVG_A_SYSTEM_LANGUAGE: case SVG_A_VIEW_BOX: case SVG_A_X1: case SVG_A_X2: case SVG_A_Y1: case SVG_A_Y2: case SVG_A_COUNT:
        return false;
    default:
        return true;
    }
}

/* "name: value; name: value": the ones that are known, at the end of SvgDoc::decls. */
static void sc_declarations_(SvgDoc *d, uint32_t el, uint32_t from, uint32_t end)
{
    while (from < end && d->result == LNV_OK) {
        const uint32_t stop = sc_until_(d, from, end, ";");
        const uint32_t colon = sc_until_(d, from, stop, ":");
        const SvgSlice name = lnv_svg_trim_(d, svg_slice(from, colon - from));
        uint32_t id, i;
        from = stop + 1u;
        if (colon == stop) continue;
        if (name.len > 2u && d->text[name.at] == '-' && d->text[name.at + 1u] == '-') {
            d->own_variables = true;
            continue;
        }
        for (i = 0u; i < name.len; ++i) {          /* in CSS, FILL is fill */
            char *c = d->text + name.at + i;
            if (*c >= 'A' && *c <= 'Z') *c = (char)(*c | 0x20);
        }
        id = lnv_svg_attr_name_(d->text + name.at, name.len);
        if (id == SVG_A_D) {
            lnv_svg_note_(d, el, LNV_SVG_LEFT_STYLE, name);
        } else if (sc_property_(id)) {
            SvgSlice value = lnv_svg_trim_(d, svg_slice(colon + 1u, stop - colon - 1u));
            SvgDecl_ *decl;
            if (value.len == 0u) continue;
            decl = (SvgDecl_ *)lnv_svg_add_(d, &d->decls, 1u);
            if (decl == NULL) return;
            if (value.len > 9u && lnv_svg_same_(d, svg_slice(value.at + value.len - 9u, 9u), "important")) {
                const SvgSlice before = lnv_svg_trim_(d, svg_slice(value.at, value.len - 9u));
                if (before.len != 0u && d->text[before.at + before.len - 1u] == '!') {
                    value = lnv_svg_trim_(d, svg_slice(before.at, before.len - 1u));
                    decl->important = SVG_WEIGHT_IMPORTANT_;
                }
            }
            decl->at = value.at;
            decl->id_len = id << 24 | value.len;
        }
    }
}

/* One selector without its commas. False: it is of a kind that is not read. */
static bool sc_selector_(SvgDoc *d, SvgSlice s, uint32_t decl, uint32_t decls)
{
    const size_t first = d->parts.count;
    uint32_t weight = (uint32_t)d->rules.count + 2u, i = 0u;
    SvgRule_ *rule;
    if (s.len == 0u) return false;
    while (i < s.len) {
        const char c = d->text[s.at + i];
        const uint32_t kind = c == '.' ? SVG_PART_CLASS_ : c == '#' ? SVG_PART_ID_ : SVG_PART_TAG_;
        SvgSlice name;
        SvgPart_ *part;
        if (kind == SVG_PART_TAG_ && i != 0u) goto unknown;
        if (c == '*') {
            ++i;
            continue;
        }
        if (kind != SVG_PART_TAG_) ++i;
        name = svg_slice(s.at + i, 0u);
        while (i < s.len && sc_ident_(d->text[s.at + i])) ++i;
        name.len = s.at + i - name.at;
        if (name.len == 0u) goto unknown;
        part = (SvgPart_ *)lnv_svg_keep_(d, &d->parts, 1u);
        if (part == NULL) return true;
        part->kind = kind;
        part->name = name;
        part->hash = (uint32_t)lnv_hash_bytes(d->text + name.at, name.len, 0u);
        /* More than 15 ids or 255 classes count as that many. */
        if (kind == SVG_PART_TAG_) weight += SVG_WEIGHT_TAG_;
        else if (kind == SVG_PART_ID_ && (weight & 0x3C000000u) != 0x3C000000u) weight += SVG_WEIGHT_ID_;
        else if (kind == SVG_PART_CLASS_ && (weight & 0x03FC0000u) != 0x03FC0000u) weight += SVG_WEIGHT_CLASS_;
    }
    if (d->rules.count == SVG_MAX_RULES) {
        (void)lnv_svg_fail_(d, LNV_ERR_LIMIT_EXCEEDED, "too many rules in <style>", s.at);
        return true;
    }
    rule = (SvgRule_ *)lnv_svg_keep_(d, &d->rules, 1u);
    if (rule == NULL) return true;
    rule->part = (uint32_t)first;
    rule->parts = (uint32_t)(d->parts.count - first);
    rule->decl = decl;
    rule->decls = decls;
    rule->weight = weight;
    return true;
unknown:
    d->parts.count = first;
    return false;
}

void lnv_svg_css_init_(SvgDoc *d)
{
    lnv_vec_init(&d->rules, d->alloc, sizeof(SvgRule_), LNV_ALIGNOF(SvgRule_));
    lnv_vec_init(&d->parts, d->alloc, sizeof(SvgPart_), LNV_ALIGNOF(SvgPart_));
    lnv_vec_init(&d->decls, d->alloc, sizeof(SvgDecl_), LNV_ALIGNOF(SvgDecl_));
}

void lnv_svg_css_sheet_(SvgDoc *d, SvgSlice text)
{
    const uint32_t end = text.at + text.len;
    uint32_t at = text.at;
    d->style_bytes += text.len;
    if (d->style_bytes > SVG_MAX_STYLE_BYTES) {
        (void)lnv_svg_fail_(d, LNV_ERR_LIMIT_EXCEEDED, "there is too much in <style>", text.at);
        return;
    }
    sc_blank_comments_(d, text);
    while (d->result == LNV_OK) {
        uint32_t brace, close, decl, decls;
        while (at < end && (sc_blank_(d->text[at]) || d->text[at] == ';' || d->text[at] == '}')) ++at;
        if (at == end) return;
        brace = sc_until_(d, at, end, d->text[at] == '@' ? ";{" : "{");
        if (d->text[at] == '@') {
            SvgSlice name = svg_slice(at, 1u);
            close = brace < end && d->text[brace] == '{' ? sc_until_(d, brace + 1u, end, "}") : brace;
            while (name.at + name.len < end && sc_ident_(d->text[name.at + name.len])) ++name.len;
            if (lnv_svg_word_(d, name, "@keyframes @-webkit-keyframes ", SVG_NONE) != SVG_NONE) lnv_svg_note_(d, 0u, LNV_SVG_LEFT_ANIMATION, name);
            else if (lnv_svg_same_(d, name, "@import")) lnv_svg_note_(d, 0u, LNV_SVG_LEFT_EXTERNAL, svg_slice(at, close - at));
            /* @font-face is about text, and that is noted where it stands. */
            else if (lnv_svg_word_(d, name, "@font-face @charset @namespace ", SVG_NONE) == SVG_NONE) lnv_svg_note_(d, 0u, LNV_SVG_LEFT_STYLE, name);
            at = close;
            continue;
        }
        if (brace == end) {
            lnv_svg_note_(d, 0u, LNV_SVG_LEFT_STYLE, svg_slice(at, end - at));
            return;
        }
        close = sc_until_(d, brace + 1u, end, "}");
        decl = (uint32_t)d->decls.count;
        sc_declarations_(d, 0u, brace + 1u, close);
        decls = (uint32_t)d->decls.count - decl;
        while (decls != 0u && at < brace && d->result == LNV_OK) {   /* nothing in it that is known: then the selector does not matter */
            const uint32_t comma = sc_until_(d, at, brace, ",");
            const SvgSlice selector = lnv_svg_trim_(d, svg_slice(at, comma - at));
            if (!sc_selector_(d, selector, decl, decls)) lnv_svg_note_(d, 0u, LNV_SVG_LEFT_STYLE, selector.len != 0u ? selector : svg_slice(at, 0u));
            at = comma + 1u;
        }
        at = close;
    }
}

/* ==== Which rule wins ========================================================================= */

typedef struct SvgWinner_ {
    SvgSlice value[SVG_A_COUNT];
    uint32_t weight[SVG_A_COUNT];      /* 0: nobody says anything */
    SvgSlice name, id;                 /* of the element */
    SvgSlice classes[SVG_MAX_CLASSES];
    uint32_t hashes[SVG_MAX_CLASSES];
    uint32_t class_count;
} SvgWinner_;

static void sc_say_(SvgWinner_ *w, uint32_t id_len, uint32_t at, uint32_t weight)
{
    const uint32_t id = id_len >> 24;
    if (weight < w->weight[id]) return;
    w->weight[id] = weight;
    w->value[id] = svg_slice(at, id_len & 0xFFFFFFu);
}

static void sc_say_all_(const SvgDoc *d, SvgWinner_ *w, uint32_t decl, uint32_t decls, uint32_t weight)
{
    uint32_t i;
    for (i = 0u; i < decls; ++i) {
        const SvgDecl_ *a = LNV_VEC_AT(&d->decls, SvgDecl_, decl + i);
        sc_say_(w, a->id_len, a->at, a->important | weight);
    }
}

static bool sc_equal_(const SvgDoc *d, SvgSlice a, SvgSlice b)
{
    return a.len == b.len && memcmp(d->text + a.at, d->text + b.at, a.len) == 0;
}

static bool sc_matches_(SvgDoc *d, const SvgWinner_ *w, const SvgRule_ *rule)
{
    uint32_t i, k;
    ++d->matches;
    for (i = 0u; i < rule->parts; ++i) {   /* none: `*` */
        const SvgPart_ *part = LNV_VEC_AT(&d->parts, SvgPart_, rule->part + i);
        if (part->kind == SVG_PART_CLASS_) {
            d->matches += w->class_count;
            for (k = 0u; k < w->class_count; ++k) {
                if (w->hashes[k] == part->hash && sc_equal_(d, w->classes[k], part->name)) break;
            }
            if (k == w->class_count) return false;
        } else {
            ++d->matches;
            if (!sc_equal_(d, part->kind == SVG_PART_ID_ ? w->id : w->name, part->name)) return false;
        }
    }
    d->matches += rule->decls;             /* all of them are said to it */
    return true;
}

static void sc_describe_(SvgDoc *d, uint32_t el, SvgWinner_ *w)
{
    const SvgEl *e = svg_el(d, el);
    SvgSlice all = w->value[SVG_A_CLASS];
    const uint32_t end = all.at + all.len;
    uint32_t at = all.at;
    w->id = w->value[SVG_A_ID];
    w->name = svg_slice(e->at + 1u, 0u);
    while (sc_ident_(d->text[w->name.at + w->name.len]) || d->text[w->name.at + w->name.len] == ':') {
        if (d->text[w->name.at + w->name.len] == ':') w->name = svg_slice(w->name.at + w->name.len + 1u, 0u);
        else ++w->name.len;
    }
    w->class_count = 0u;
    for (;;) {
        SvgSlice one;
        while (at < end && sc_blank_(d->text[at])) ++at;
        if (at == end) return;
        one = svg_slice(at, 0u);
        while (at < end && !sc_blank_(d->text[at])) ++at;
        one.len = at - one.at;
        if (w->class_count == SVG_MAX_CLASSES) {
            lnv_svg_note_(d, el, LNV_SVG_LEFT_STYLE, one);
            return;
        }
        w->classes[w->class_count] = one;
        w->hashes[w->class_count++] = (uint32_t)lnv_hash_bytes(d->text + one.at, one.len, 0u);
    }
}

void lnv_svg_css_apply_(SvgDoc *d)
{
    const uint32_t rules = (uint32_t)d->rules.count;
    SvgWinner_ w;
    uint32_t el, i;
    for (el = 1u; el < d->els.count && d->result == LNV_OK; ++el) {
        const SvgEl e = *svg_el(d, el);
        SvgSlice style = {0u, 0u};
        const bool styled = lnv_svg_find_(d, el, SVG_A_STYLE, &style);
        uint32_t count = 0u;
        if (!styled && rules == 0u) continue;
        memset(&w, 0, sizeof(w));
        for (i = 0u; i < e.attrs; ++i) {
            const SvgAttr *a = (const SvgAttr *)d->attrs.data + e.attr + i;
            sc_say_(&w, a->id_len, a->at, 1u);
        }
        if (rules != 0u) {
            sc_describe_(d, el, &w);
            for (i = 0u; i < rules; ++i) {
                const SvgRule_ *rule = (const SvgRule_ *)d->rules.data + i;
                if (sc_matches_(d, &w, rule)) sc_say_all_(d, &w, rule->decl, rule->decls, rule->weight);
                if (d->matches > SVG_MAX_MATCHES) {       /* one rule adds at most what is in SVG_MAX_STYLE_BYTES, times the classes */
                    (void)lnv_svg_fail_(d, LNV_ERR_LIMIT_EXCEEDED, "too many rules in <style> for so many elements", e.at);
                    return;
                }
            }
        }
        if (styled) {
            const uint32_t first = (uint32_t)d->decls.count;
            sc_blank_comments_(d, style);
            sc_declarations_(d, el, style.at, style.at + style.len);
            sc_say_all_(d, &w, first, (uint32_t)d->decls.count - first, SVG_WEIGHT_INLINE_);
            d->decls.count = first;
        }
        w.weight[SVG_A_STYLE] = w.weight[SVG_A_CLASS] = 0u;
        for (i = 0u; i < SVG_A_COUNT; ++i) count += w.weight[i] != 0u ? 1u : 0u;
        if (count != 0u) {
            const uint32_t first = (uint32_t)d->attrs.count;
            SvgAttr *out = (SvgAttr *)lnv_svg_keep_(d, &d->attrs, count);
            if (out == NULL) return;
            for (i = 0u; i < SVG_A_COUNT; ++i) {
                if (w.weight[i] == 0u) continue;
                out->at = w.value[i].at;
                out->id_len = i << 24 | w.value[i].len;
                ++out;
            }
            svg_el(d, el)->attr = first;
        }
        svg_el(d, el)->attrs = (uint8_t)count;
    }
}
