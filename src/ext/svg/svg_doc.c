/*
 * Lunivect Ext::Svg - the file becomes a tree: elements that point to each other by index, and their attributes. What is not SVG
 * (metadata, the notes of drawing programs) is gone after this; what is SVG and cannot be drawn is noted.
 * SPDX-License-Identifier: MIT
 */
#include "svg_internal.h"

#include <string.h>

#define SVG_MAX_NAMESPACES 64u

/* The order of SVG_A_*, and of the bytes. */
static const char *const k_attr_names_[SVG_A_NAMED] = {
    "class", "clip-path", "clip-rule", "clipPathUnits", "color", "cx", "cy", "d", "display", "fill", "fill-opacity", "fill-rule", "filter",
    "fx", "fy", "gradientTransform", "gradientUnits", "height", "href", "id", "marker", "marker-end", "marker-mid", "marker-start", "mask",
    "mask-type", "maskContentUnits", "maskUnits", "mix-blend-mode", "offset", "opacity", "overflow", "paint-order", "points",
    "preserveAspectRatio", "r", "requiredExtensions", "requiredFeatures", "rx", "ry", "spreadMethod", "stop-color", "stop-opacity",
    "stroke", "stroke-dasharray", "stroke-dashoffset", "stroke-linecap", "stroke-linejoin", "stroke-miterlimit", "stroke-opacity",
    "stroke-width", "style", "systemLanguage", "transform", "transform-origin", "vector-effect", "viewBox", "visibility", "width", "x",
    "x1", "x2", "y", "y1", "y2"
};

typedef struct SvgElementName_ {
    const char *name;
    uint32_t tag;
} SvgElementName_;

static const SvgElementName_ k_element_names_[] = {
    {"path", SVG_E_PATH}, {"g", SVG_E_GROUP}, {"rect", SVG_E_RECT}, {"circle", SVG_E_CIRCLE}, {"line", SVG_E_LINE}, {"use", SVG_E_USE},
    {"polygon", SVG_E_POLYGON}, {"polyline", SVG_E_POLYLINE}, {"ellipse", SVG_E_ELLIPSE}, {"stop", SVG_E_STOP}, {"svg", SVG_E_SVG},
    {"defs", SVG_E_DEFS}, {"linearGradient", SVG_E_LINEAR}, {"radialGradient", SVG_E_RADIAL}, {"clipPath", SVG_E_CLIP_PATH},
    {"mask", SVG_E_MASK}, {"symbol", SVG_E_SYMBOL}, {"style", SVG_E_STYLE}, {"a", SVG_E_GROUP}, {"switch", SVG_E_SWITCH},
    {"text", SVG_E_TEXT}, {"flowRoot", SVG_E_TEXT}, {"image", SVG_E_IMAGE}, {"foreignObject", SVG_E_IMAGE}, {"video", SVG_E_IMAGE},
    {"canvas", SVG_E_IMAGE}, {"iframe", SVG_E_IMAGE}, {"pattern", SVG_E_PATTERN}, {"hatch", SVG_E_PATTERN}, {"meshgradient", SVG_E_PATTERN},
    {"meshGradient", SVG_E_PATTERN}, {"mesh", SVG_E_IMAGE}, {"animate", SVG_E_ANIMATE}, {"animateMotion", SVG_E_ANIMATE},
    {"animateTransform", SVG_E_ANIMATE}, {"animateColor", SVG_E_ANIMATE}, {"set", SVG_E_ANIMATE}, {"script", SVG_E_SCRIPT}
};

uint32_t lnv_svg_attr_name_(const char *s, uint32_t len)
{
    uint32_t lo = 0u, hi = SVG_A_NAMED;
    while (lo < hi) {
        const uint32_t mid = (lo + hi) / 2u;
        const char *name = k_attr_names_[mid];
        int order = strncmp(name, s, len);
        if (order == 0 && name[len] != '\0') order = 1;
        if (order == 0) return mid;
        if (order < 0) lo = mid + 1u;
        else hi = mid;
    }
    return SVG_A_COUNT;
}

uint32_t lnv_svg_element_name_(const char *s, uint32_t len)
{
    uint32_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(k_element_names_); ++i) {
        const char *name = k_element_names_[i].name;
        if (strncmp(name, s, len) == 0 && name[len] == '\0') return k_element_names_[i].tag;
    }
    return SVG_E_OTHER;
}

/* ==== Ids ===================================================================================== */

static SvgSlice sd_id_(const SvgDoc *d, uint32_t el)
{
    SvgSlice id = {0u, 0u};
    (void)lnv_svg_find_(d, el, SVG_A_ID, &id);
    return id;
}

static int sd_order_ids_(const SvgDoc *d, SvgSlice a, SvgSlice b)
{
    if (a.len != b.len) return a.len < b.len ? -1 : 1;
    return a.len == 0u ? 0 : memcmp(d->text + a.at, d->text + b.at, a.len);
}

/* Is the id of element `a` before that of `b`? Of equal ones the first in the file is. */
static bool sd_before_(const void *user, uint32_t a, uint32_t b)
{
    const SvgDoc *d = (const SvgDoc *)user;
    const int order = sd_order_ids_(d, sd_id_(d, a), sd_id_(d, b));
    return order != 0 ? order < 0 : a < b;
}

/* Heap sort: no order makes it slow, which cannot be said of qsort. */
void lnv_svg_sort_(uint32_t *v, size_t n, SvgBefore before, const void *user)
{
    size_t start = n / 2u;
    while (n > 1u) {
        size_t at;
        uint32_t moved;
        if (start > 0u) {
            --start;
        } else {
            --n;
            moved = v[0];
            v[0] = v[n];
            v[n] = moved;
        }
        at = start;
        for (;;) {
            size_t child = at * 2u + 1u;
            if (child >= n) break;
            if (child + 1u < n && before(user, v[child], v[child + 1u])) ++child;
            if (!before(user, v[at], v[child])) break;
            moved = v[at];
            v[at] = v[child];
            v[child] = moved;
            at = child;
        }
    }
}

uint32_t lnv_svg_target_(SvgDoc *d, uint32_t el, SvgSlice ref)
{
    const uint32_t *ids = (const uint32_t *)d->ids.data;
    size_t lo = 0u, hi = d->ids.count;
    SvgSlice id;
    if (!lnv_svg_work_(d, ref.len)) return 0u;       /* it may be the paint of a <g> around many shapes */
    ref = lnv_svg_trim_(d, ref);
    if (ref.len == 0u || d->text[ref.at] != '#') {
        lnv_svg_note_(d, el, ref.len == 0u ? LNV_SVG_LEFT_BROKEN : LNV_SVG_LEFT_EXTERNAL, ref);
        return 0u;
    }
    id = svg_slice(ref.at + 1u, ref.len - 1u);
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2u;
        if (sd_order_ids_(d, sd_id_(d, ids[mid]), id) < 0) lo = mid + 1u;
        else hi = mid;
    }
    if (lo < d->ids.count && sd_order_ids_(d, sd_id_(d, ids[lo]), id) == 0) return ids[lo];
    lnv_svg_note_(d, el, LNV_SVG_LEFT_BROKEN, ref);
    return 0u;
}

bool lnv_svg_find_(const SvgDoc *d, uint32_t el, uint32_t attr, SvgSlice *out)
{
    const SvgEl *e = svg_el(d, el);
    uint32_t i;
    for (i = 0u; i < e->attrs; ++i) {
        const SvgAttr *a = LNV_VEC_AT(&d->attrs, SvgAttr, e->attr + i);
        if (a->id_len >> 24 == attr) {
            *out = svg_slice(a->at, a->id_len & 0xFFFFFFu);
            return true;
        }
    }
    return false;
}

/* ==== The tree ================================================================================ */

enum { SVG_NS_OTHER_, SVG_NS_SVG_, SVG_NS_XLINK_, SVG_NS_XMLNS_ };

typedef struct SvgNs_ {
    SvgSlice prefix;           /* empty: what has none */
    uint32_t depth;            /* of the element that says it */
    uint32_t kind;
} SvgNs_;

typedef struct SvgReader_ {
    SvgXml xml;
    SvgNs_ ns[SVG_MAX_NAMESPACES];
    uint32_t ns_count;
    uint32_t cur;              /* the element that is open; 0: none yet */
    uint32_t skip;             /* so many elements inside of it that nobody wants are open */
    uint32_t elements;
    uint32_t sheet, sheet_end; /* text of the <style> that is open; SVG_NONE: none yet */
} SvgReader_;

static bool sd_is_(const SvgDoc *d, SvgSlice s, const char *what)
{
    return s.len == strlen(what) && memcmp(d->text + s.at, what, s.len) == 0;
}

/* Cuts "xlink:" off `name`, and says what it means. */
static uint32_t sd_namespace_(const SvgDoc *d, const SvgReader_ *r, SvgSlice *name)
{
    const char *colon = (const char *)memchr(d->text + name->at, ':', name->len);
    SvgSlice prefix = {0u, 0u};
    uint32_t i;
    if (colon != NULL) {
        prefix = svg_slice(name->at, (uint32_t)(colon - (d->text + name->at)));
        name->at += prefix.len + 1u;
        name->len -= prefix.len + 1u;
        if (sd_is_(d, prefix, "xmlns")) return SVG_NS_XMLNS_;
    }
    for (i = r->ns_count; i-- > 0u;) {
        if (r->ns[i].prefix.len == prefix.len && memcmp(d->text + r->ns[i].prefix.at, d->text + prefix.at, prefix.len) == 0) return r->ns[i].kind;
    }
    if (sd_is_(d, prefix, "xlink")) return SVG_NS_XLINK_;
    return colon == NULL ? SVG_NS_SVG_ : SVG_NS_OTHER_;
}

/* xmlns="..." and xmlns:x="..." of the element that begins */
static void sd_declare_(SvgDoc *d, SvgReader_ *r)
{
    uint32_t i;
    for (i = 0u; i < r->xml.attr_count; ++i) {
        const SvgXmlAttr *a = &r->xml.attrs[i];
        SvgSlice prefix = svg_slice(a->name.at, 0u);
        SvgNs_ *ns;
        if (!sd_is_(d, a->name, "xmlns")) {
            if (a->name.len < 7u || memcmp(d->text + a->name.at, "xmlns:", 6u) != 0) continue;
            prefix = svg_slice(a->name.at + 6u, a->name.len - 6u);
        }
        if (r->ns_count == SVG_MAX_NAMESPACES) {
            (void)lnv_svg_fail_(d, LNV_ERR_LIMIT_EXCEEDED, "too many namespaces", a->name.at);
            return;
        }
        ns = &r->ns[r->ns_count++];
        ns->prefix = prefix;
        ns->depth = r->xml.depth;
        if (a->broken) {               /* xmlns="&ns_svg;" is how old files from Illustrator say it */
            ns->kind = prefix.len == 0u || sd_is_(d, prefix, "svg") ? SVG_NS_SVG_ : sd_is_(d, prefix, "xlink") ? SVG_NS_XLINK_ : SVG_NS_OTHER_;
        } else if (sd_is_(d, a->value, "http://www.w3.org/2000/svg") || (prefix.len == 0u && a->value.len == 0u)) {
            ns->kind = SVG_NS_SVG_;
        } else {
            ns->kind = sd_is_(d, a->value, "http://www.w3.org/1999/xlink") ? SVG_NS_XLINK_ : SVG_NS_OTHER_;
        }
    }
}

static void sd_attributes_(SvgDoc *d, const SvgReader_ *r, uint32_t el)
{
    uint32_t i;
    for (i = 0u; i < r->xml.attr_count && d->result == LNV_OK; ++i) {
        const SvgXmlAttr *a = &r->xml.attrs[i];
        SvgSlice name = a->name;
        const bool prefixed = memchr(d->text + name.at, ':', name.len) != NULL;
        const uint32_t kind = sd_namespace_(d, r, &name);
        uint32_t id = SVG_A_COUNT;
        SvgAttr *out;
        if (sd_is_(d, a->name, "xmlns")) continue;
        if (!prefixed || kind == SVG_NS_SVG_) id = lnv_svg_attr_name_(d->text + name.at, name.len);
        else if (kind == SVG_NS_XLINK_ && sd_is_(d, name, "href")) id = SVG_A_XLINK_HREF;
        if (id == SVG_A_COUNT) {
            if (!prefixed && name.len > 2u && d->text[name.at] == 'o' && d->text[name.at + 1u] == 'n') lnv_svg_note_(d, el, LNV_SVG_LEFT_SCRIPT, name);
            continue;
        }
        if (id == SVG_A_REQUIRED_EXTENSIONS || id == SVG_A_REQUIRED_FEATURES || id == SVG_A_SYSTEM_LANGUAGE) {
            svg_el(d, el)->flags |= SVG_EL_CONDITION;
            continue;
        }
        if (a->broken) {
            lnv_svg_note_(d, el, LNV_SVG_LEFT_STYLE, a->name);
            continue;
        }
        out = (SvgAttr *)lnv_svg_keep_(d, &d->attrs, 1u);
        if (out == NULL) return;
        out->at = a->value.at;
        out->id_len = id << 24 | a->value.len;
        svg_el(d, el)->attrs++;
        if (id == SVG_A_ID && a->value.len != 0u) {
            uint32_t *index = (uint32_t *)lnv_svg_keep_(d, &d->ids, 1u);
            if (index != NULL) *index = el;
        }
    }
}

static void sd_open_(SvgDoc *d, SvgReader_ *r)
{
    const uint32_t parent = r->cur;
    SvgSlice name = r->xml.name;
    const uint32_t at = name.at - 1u;
    uint32_t index, tag;
    SvgEl *e;
    if (++r->elements > d->limits.max_elements) {
        (void)lnv_svg_fail_(d, LNV_ERR_LIMIT_EXCEEDED, "there are more elements than LnvSvgLimits::max_elements", at);
        return;
    }
    if (r->skip != 0u) {
        ++r->skip;
        return;
    }
    sd_declare_(d, r);
    if (d->result != LNV_OK) return;
    tag = sd_namespace_(d, r, &name) == SVG_NS_SVG_ ? lnv_svg_element_name_(d->text + name.at, name.len) : SVG_E_OTHER;
    if (parent == 0u && tag != SVG_E_SVG) {
        (void)lnv_svg_fail_(d, LNV_ERR_INVALID_DATA, "the outermost element is not <svg>", at);
        return;
    }
    if (parent != 0u) {
        const uint32_t outer = svg_el(d, parent)->tag;
        if (outer == SVG_E_TEXT || outer == SVG_E_IMAGE || outer == SVG_E_PATTERN || outer == SVG_E_STYLE) tag = SVG_E_OTHER;
    }
    if (tag == SVG_E_ANIMATE || tag == SVG_E_SCRIPT) {
        lnv_svg_note_(d, 0u, tag == SVG_E_ANIMATE ? LNV_SVG_LEFT_ANIMATION : LNV_SVG_LEFT_SCRIPT, svg_slice(at, r->xml.name.len + 1u));
        tag = SVG_E_OTHER;
    }
    if (tag == SVG_E_OTHER) {
        r->skip = 1u;
        return;
    }
    e = (SvgEl *)lnv_svg_keep_(d, &d->els, 1u);
    if (e == NULL) return;
    index = (uint32_t)d->els.count - 1u;
    e->at = at;
    e->parent = parent;
    e->attr = (uint32_t)d->attrs.count;
    e->tag = (uint8_t)tag;
    if (parent != 0u) {
        SvgEl *p = svg_el(d, parent);
        if (p->last != 0u) svg_el(d, p->last)->next = index;
        else p->child = index;
        p->last = index;
    }
    sd_attributes_(d, r, index);
    r->cur = index;
}

static void sd_text_(SvgDoc *d, SvgReader_ *r)
{
    SvgEl *e = svg_el(d, r->cur);
    const SvgSlice s = r->xml.text;
    if (e->tag == SVG_E_TEXT) {
        if (lnv_svg_trim_(d, s).len != 0u) e->flags |= SVG_EL_FULL;
    } else if (e->tag == SVG_E_STYLE && r->skip == 0u) {
        /* A comment or the beginning of <![CDATA[ between two pieces becomes blanks: then the sheet is one piece, and what stands where
         * in the file can still be said. */
        if (r->sheet == SVG_NONE) r->sheet = s.at;
        else memset(d->text + r->sheet_end, ' ', s.at - r->sheet_end);
        r->sheet_end = s.at + s.len;
    }
}

static void sd_close_(SvgDoc *d, SvgReader_ *r)
{
    while (r->ns_count != 0u && r->ns[r->ns_count - 1u].depth > r->xml.depth) --r->ns_count;
    if (r->skip != 0u) {
        --r->skip;
        return;
    }
    if (r->sheet != SVG_NONE) lnv_svg_css_sheet_(d, svg_slice(r->sheet, r->sheet_end - r->sheet));
    r->sheet = SVG_NONE;
    r->cur = svg_el(d, r->cur)->parent;
}

void lnv_svg_doc_read_(SvgDoc *d)
{
    SvgReader_ r;
    memset(&r, 0, sizeof(r));
    r.sheet = SVG_NONE;
    (void)lnv_svg_keep_(d, &d->els, 1u); /* element 0 */
    if (lnv_svg_xml_init_(&r.xml, d->text, d->size) != LNV_OK) (void)lnv_svg_fail_(d, r.xml.result, r.xml.message, r.xml.error_at);
    while (d->result == LNV_OK) {
        const SvgXmlToken token = lnv_svg_xml_next_(&r.xml);
        if (token == SVG_XML_ERROR) (void)lnv_svg_fail_(d, r.xml.result, r.xml.message, r.xml.error_at);
        else if (token == SVG_XML_OPEN) sd_open_(d, &r);
        else if (token == SVG_XML_CLOSE) sd_close_(d, &r);
        else if (token == SVG_XML_TEXT) sd_text_(d, &r);
        else break;
    }
    if (d->result != LNV_OK) return;
    lnv_svg_sort_((uint32_t *)d->ids.data, d->ids.count, sd_before_, d);
    lnv_svg_css_apply_(d);
}
