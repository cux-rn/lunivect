/*
 * Lunivect Ext::Svg - the part of XML that SVG files need (svg_xml.h, ADR-0023). Every step of every loop moves on in the file, and
 * what is open is in an array of a fixed size, so any file ends in time that is proportional to its size.
 * SPDX-License-Identifier: MIT
 */
#include "svg_xml.h"

#include "lunivect/ext/svg.h"

#include <string.h>

static SvgXmlToken sx_fail_(SvgXml *x, LnvResult result, const char *message, uint32_t at)
{
    x->result = result;
    x->message = message;
    x->error_at = at;
    return SVG_XML_ERROR;
}

static bool sx_bad_(SvgXml *x, LnvResult result, const char *message, uint32_t at)
{
    (void)sx_fail_(x, result, message, at);
    return false;
}

static bool sx_blank_(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

static bool sx_name_char_(char c, bool first)
{
    const unsigned char u = (unsigned char)c;
    const unsigned char low = (unsigned char)(u | 0x20u);
    if ((low >= 'a' && low <= 'z') || u == '_' || u == ':' || u >= 0x80u) return true;
    return !first && ((u >= '0' && u <= '9') || u == '-' || u == '.');
}

static bool sx_is_(const char *s, uint32_t len, uint32_t at, const char *what)
{
    const size_t n = strlen(what);
    return n <= len - at && memcmp(s + at, what, n) == 0;
}

/* Where `what` begins at or after `from`; len: nowhere. */
static uint32_t sx_find_(const char *s, uint32_t len, uint32_t from, const char *what)
{
    while (from < len) {
        const char *p = (const char *)memchr(s + from, what[0], len - from);
        if (p == NULL) break;
        from = (uint32_t)(p - s);
        if (sx_is_(s, len, from, what)) return from;
        ++from;
    }
    return len;
}

static void sx_skip_blanks_(SvgXml *x)
{
    while (x->pos < x->len && sx_blank_(x->s[x->pos])) x->pos++;
}

static bool sx_name_(SvgXml *x, SvgSlice *out)
{
    out->at = x->pos;
    while (x->pos < x->len && sx_name_char_(x->s[x->pos], x->pos == out->at)) x->pos++;
    out->len = x->pos - out->at;
    if (out->len == 0u) return sx_bad_(x, LNV_ERR_INVALID_DATA, "a name is missing", x->pos);
    if (out->len > SVG_XML_MAX_NAME) return sx_bad_(x, LNV_ERR_LIMIT_EXCEEDED, "a name is too long", out->at);
    return true;
}

static bool sx_same_(const SvgXml *x, SvgSlice a, SvgSlice b)
{
    return a.len == b.len && memcmp(x->s + a.at, x->s + b.at, a.len) == 0;
}

/* What `&#...;` is: s[at..end) is what stands between `&#` and `;`. 0: no character. */
static uint32_t sx_number_(const SvgXml *x, uint32_t at, uint32_t end)
{
    uint32_t base = 10u, v = 0u;
    if (at < end && x->s[at] == 'x') {
        base = 16u;
        ++at;
    }
    if (at == end) return 0u;
    for (; at < end; ++at) {
        const char c = x->s[at];
        const char low = (char)(c | 0x20);
        uint32_t digit = base;
        if (c >= '0' && c <= '9') digit = (uint32_t)(c - '0');
        else if (low >= 'a' && low <= 'f') digit = (uint32_t)(low - 'a') + 10u;
        if (digit >= base) return 0u;
        v = v * base + digit;
        if (v > 0x10FFFFu) return 0u;
    }
    if ((v < 0x20u && v != '\t' && v != '\n' && v != '\r') || (v >= 0xD800u && v < 0xE000u)) return 0u;
    return v;
}

/* Puts the characters where the `&...;` are. What comes out is never longer: the shortest way to write a character of n bytes has
 * more than n bytes. */
static bool sx_decode_(SvgXml *x, SvgSlice *v, bool *broken)
{
    static const char known[5][5] = {"lt", "gt", "amp", "quot", "apos"};
    const uint32_t end = v->at + v->len;
    const char *first = v->len != 0u ? (const char *)memchr(x->s + v->at, '&', v->len) : NULL;
    uint32_t in, out;
    if (first == NULL) return true;
    in = out = (uint32_t)(first - x->s);
    while (in < end) {
        uint32_t semi = in + 1u, i;
        SvgSlice name;
        if (x->s[in] != '&') {
            x->s[out++] = x->s[in++];
            continue;
        }
        while (semi < end && semi - in <= SVG_XML_MAX_NAME && x->s[semi] != ';') ++semi;
        name.at = in + 1u;
        name.len = semi - name.at;
        if (semi == end || x->s[semi] != ';' || name.len == 0u) return sx_bad_(x, LNV_ERR_INVALID_DATA, "a lone & (write &amp;)", in);
        if (x->s[name.at] == '#') {
            char utf8[4];
            const uint32_t c = sx_number_(x, name.at + 1u, semi);
            const size_t n = c != 0u ? lnv_utf8_encode(c, utf8) : 0u;
            if (n == 0u) return sx_bad_(x, LNV_ERR_INVALID_DATA, "&#...; is no character", in);
            memcpy(x->s + out, utf8, n);
            out += (uint32_t)n;
        } else {
            for (i = 0u; i < 5u; ++i) {
                if (strlen(known[i]) == name.len && memcmp(known[i], x->s + name.at, name.len) == 0) break;
            }
            if (i < 5u) {
                x->s[out++] = "<>&\"'"[i];
            } else {
                for (i = 0u; i < name.len; ++i) {
                    if (!sx_name_char_(x->s[name.at + i], i == 0u)) return sx_bad_(x, LNV_ERR_INVALID_DATA, "a lone & (write &amp;)", in);
                }
                *broken = true;
            }
        }
        in = semi + 1u;
    }
    v->len = out - v->at;
    return true;
}

/* The byte after <!DOCTYPE ... [ ... ]>, which begins at `at`; 0: it does not end. Quotes, comments and <?...?> may have any brackets in
 * them. */
static uint32_t sx_doctype_(const char *s, uint32_t len, uint32_t at)
{
    bool inside = false;
    at += 9u;
    while (at < len) {
        const char c = s[at];
        uint32_t end = at;
        if (c == '"' || c == '\'') {
            const char *p = (const char *)memchr(s + at + 1u, c, len - at - 1u);
            end = p != NULL ? (uint32_t)(p - s) : len;
        } else if (sx_is_(s, len, at, "<!--")) {
            end = sx_find_(s, len, at + 4u, "-->");
        } else if (sx_is_(s, len, at, "<?")) {
            end = sx_find_(s, len, at + 2u, "?>");
        } else if (c == '[') {
            inside = true;
        } else if (c == ']') {
            inside = false;
        } else if (c == '>' && !inside) {
            return at + 1u;
        }
        if (end == len) break;
        at = end + 1u;
    }
    return 0u;
}

bool lnv_svg_detect(const void *data, size_t size)
{
    const char *s = (const char *)data;
    const uint32_t len = size < INT32_MAX ? (uint32_t)size : (uint32_t)INT32_MAX;
    uint32_t at = 0u, name;
    if (data == NULL) return false;
    if (sx_is_(s, len, 0u, "\xEF\xBB\xBF")) at = 3u;
    for (;;) {
        while (at < len && sx_blank_(s[at])) ++at;
        if (sx_is_(s, len, at, "<!DOCTYPE")) {
            at = sx_doctype_(s, len, at);
            if (at == 0u) return false;
        } else if (sx_is_(s, len, at, "<!--") || sx_is_(s, len, at, "<?")) {
            const char *close = s[at + 1u] == '?' ? "?>" : "-->";
            at = sx_find_(s, len, at + 2u, close);
            if (at == len) return false;
            at += (uint32_t)strlen(close);
        } else {
            break;
        }
    }
    if (at == len || s[at] != '<') return false;
    name = ++at;
    while (at < len && !sx_blank_(s[at]) && s[at] != '>' && s[at] != '/') ++at;
    if (at == len || at - name < 3u) return false;
    return memcmp(s + at - 3u, "svg", 3u) == 0 && (at - name == 3u || s[at - 4u] == ':');
}

static bool sx_attribute_(SvgXml *x)
{
    SvgXmlAttr *a;
    uint32_t i;
    char quote;
    const char *p;
    if (x->attr_count == SVG_XML_MAX_ATTRS) return sx_bad_(x, LNV_ERR_LIMIT_EXCEEDED, "too many attributes", x->pos);
    a = &x->attrs[x->attr_count];
    a->broken = false;
    if (!sx_name_(x, &a->name)) return false;
    for (i = 0u; i < x->attr_count; ++i) {
        if (sx_same_(x, x->attrs[i].name, a->name)) return sx_bad_(x, LNV_ERR_INVALID_DATA, "an attribute is there twice", a->name.at);
    }
    sx_skip_blanks_(x);
    if (x->pos == x->len || x->s[x->pos] != '=') return sx_bad_(x, LNV_ERR_INVALID_DATA, "an attribute has no value", a->name.at);
    x->pos++;
    sx_skip_blanks_(x);
    quote = x->pos < x->len ? x->s[x->pos] : '\0';
    if (quote != '"' && quote != '\'') return sx_bad_(x, LNV_ERR_INVALID_DATA, "the value of an attribute is not in quotes", x->pos);
    a->value.at = x->pos + 1u;
    p = (const char *)memchr(x->s + a->value.at, quote, x->len - a->value.at);
    if (p == NULL) return sx_bad_(x, LNV_ERR_INVALID_DATA, "a quote does not end", x->pos);
    a->value.len = (uint32_t)(p - x->s) - a->value.at;
    x->pos = a->value.at + a->value.len + 1u;
    p = a->value.len != 0u ? (const char *)memchr(x->s + a->value.at, '<', a->value.len) : NULL;
    if (p != NULL) return sx_bad_(x, LNV_ERR_INVALID_DATA, "a < in the value of an attribute", (uint32_t)(p - x->s));
    if (!sx_decode_(x, &a->value, &a->broken)) return false;
    x->attr_count++;
    return true;
}

static SvgXmlToken sx_open_(SvgXml *x)
{
    const uint32_t begin = x->pos;
    if (x->depth == 0u && x->rooted) return sx_fail_(x, LNV_ERR_INVALID_DATA, "a second element outside of the first", begin);
    if (x->depth == SVG_XML_MAX_DEPTH) return sx_fail_(x, LNV_ERR_LIMIT_EXCEEDED, "too many elements in each other", begin);
    x->pos++;
    if (!sx_name_(x, &x->name)) return SVG_XML_ERROR;
    x->rooted = true;
    x->attr_count = 0u;
    for (;;) {
        const uint32_t before = x->pos;
        sx_skip_blanks_(x);
        if (x->pos < x->len && x->s[x->pos] == '>') {
            x->pos++;
            break;
        }
        if (sx_is_(x->s, x->len, x->pos, "/>")) {
            x->pos += 2u;
            x->closing = true;
            break;
        }
        if (x->pos == x->len) return sx_fail_(x, LNV_ERR_INVALID_DATA, "the file ends in an element", begin);
        if (x->pos == before) return sx_fail_(x, LNV_ERR_INVALID_DATA, "a character that does not belong there", x->pos);
        if (!sx_attribute_(x)) return SVG_XML_ERROR;
    }
    x->open[x->depth++] = x->name;
    return SVG_XML_OPEN;
}

static SvgXmlToken sx_close_(SvgXml *x)
{
    const uint32_t begin = x->pos;
    x->pos += 2u;
    if (!sx_name_(x, &x->name)) return SVG_XML_ERROR;
    if (x->depth == 0u || !sx_same_(x, x->name, x->open[x->depth - 1u])) return sx_fail_(x, LNV_ERR_INVALID_DATA, "it closes another element than the open one", begin);
    sx_skip_blanks_(x);
    if (x->pos == x->len || x->s[x->pos] != '>') return sx_fail_(x, LNV_ERR_INVALID_DATA, "a > is missing", x->pos);
    x->pos++;
    return SVG_XML_CLOSE;
}

static SvgXmlToken sx_text_(SvgXml *x)
{
    const char *p = (const char *)memchr(x->s + x->pos, '<', x->len - x->pos);
    const uint32_t end = p != NULL ? (uint32_t)(p - x->s) : x->len;
    bool broken = false;
    x->text.at = x->pos;
    x->text.len = end - x->pos;
    x->pos = end;
    if (x->depth == 0u) {
        uint32_t i;
        for (i = x->text.at; i < end; ++i) {
            if (!sx_blank_(x->s[i])) return sx_fail_(x, LNV_ERR_INVALID_DATA, "text outside of the elements", i);
        }
        return SVG_XML_TEXT;
    }
    if (!sx_decode_(x, &x->text, &broken)) return SVG_XML_ERROR;
    memset(x->s + x->text.at + x->text.len, ' ', end - x->text.at - x->text.len);
    x->text.len = end - x->text.at;
    return SVG_XML_TEXT;
}

SvgXmlToken lnv_svg_xml_next_(SvgXml *x)
{
    if (x->result != LNV_OK) return SVG_XML_ERROR;
    if (x->closing) {              /* <a/> */
        x->closing = false;
        x->name = x->open[--x->depth];
        return SVG_XML_CLOSE;
    }
    for (;;) {
        const uint32_t begin = x->pos;
        SvgXmlToken token;
        uint32_t end;
        if (begin == x->len) {
            if (x->depth != 0u) return sx_fail_(x, LNV_ERR_INVALID_DATA, "an element is not closed", x->open[x->depth - 1u].at - 1u);
            return x->rooted ? SVG_XML_END : sx_fail_(x, LNV_ERR_INVALID_DATA, "there is no element", begin);
        }
        if (x->s[begin] != '<') {
            token = sx_text_(x);
            if (token == SVG_XML_ERROR || x->depth != 0u) return token;
            continue;
        }
        if (sx_is_(x->s, x->len, begin, "</")) {
            token = sx_close_(x);
            if (token == SVG_XML_CLOSE) --x->depth;
            return token;
        }
        if (sx_is_(x->s, x->len, begin, "<!--")) {
            end = sx_find_(x->s, x->len, begin + 4u, "-->");
            if (end == x->len) return sx_fail_(x, LNV_ERR_INVALID_DATA, "a comment does not end", begin);
            x->pos = end + 3u;
        } else if (sx_is_(x->s, x->len, begin, "<?")) {
            end = sx_find_(x->s, x->len, begin + 2u, "?>");
            if (end == x->len) return sx_fail_(x, LNV_ERR_INVALID_DATA, "<? does not end", begin);
            x->pos = end + 2u;
        } else if (sx_is_(x->s, x->len, begin, "<![CDATA[") && x->depth != 0u) {
            end = sx_find_(x->s, x->len, begin + 9u, "]]>");
            if (end == x->len) return sx_fail_(x, LNV_ERR_INVALID_DATA, "<![CDATA[ does not end", begin);
            x->text.at = begin + 9u;
            x->text.len = end - x->text.at;
            x->pos = end + 3u;
            return SVG_XML_TEXT;
        } else if (sx_is_(x->s, x->len, begin, "<!DOCTYPE") && !x->rooted && !x->doctype) {
            x->doctype = true;
            x->pos = sx_doctype_(x->s, x->len, begin);
            if (x->pos == 0u) return sx_fail_(x, LNV_ERR_INVALID_DATA, "<!DOCTYPE does not end", begin);
        } else {
            return sx_open_(x);
        }
    }
}

/* What <?xml ... encoding="..."?> says: true for UTF-8, and if it says nothing. */
static bool sx_says_utf8_(SvgXml *x)
{
    static const char *const names[] = {"utf-8", "utf8", "us-ascii", "ascii"};
    uint32_t end, at, i;
    char quote;
    if (!sx_is_(x->s, x->len, x->pos, "<?xml") || x->len - x->pos == 5u || !sx_blank_(x->s[x->pos + 5u])) return true;
    end = sx_find_(x->s, x->len, x->pos, "?>");
    at = sx_find_(x->s, x->len, x->pos, "encoding");
    if (at >= end) return true;
    at += 8u;
    while (at < end && (sx_blank_(x->s[at]) || x->s[at] == '=')) ++at;
    if (at == end) return true;
    quote = x->s[at++];
    for (i = 0u; i < LNV_ARRAY_COUNT(names); ++i) {
        const uint32_t n = (uint32_t)strlen(names[i]);
        uint32_t k = 0u;
        if (n >= end - at) continue;
        while (k < n && (char)(x->s[at + k] >= 'A' && x->s[at + k] <= 'Z' ? x->s[at + k] | 0x20 : x->s[at + k]) == names[i][k]) ++k;
        if (k == n && x->s[at + n] == quote) return true;
    }
    return false;
}

LnvResult lnv_svg_xml_init_(SvgXml *x, char *s, uint32_t len)
{
    size_t bad = 0u;
    uint32_t i;
    bool ascii = true;
    memset(x, 0, sizeof(*x));
    x->s = s;
    x->len = len;
    if (len >= 2u) {
        const unsigned char a = (unsigned char)s[0], b = (unsigned char)s[1];
        if ((a == 0xFFu && b == 0xFEu) || (a == 0xFEu && b == 0xFFu) || (a == '<' && b == 0u) || (a == 0u && b == '<')) {
            (void)sx_fail_(x, LNV_ERR_UNSUPPORTED, "the file is in UTF-16; save it as UTF-8", 0u);
            return x->result;
        }
        if (a == 0x1Fu && b == 0x8Bu) {
            (void)sx_fail_(x, LNV_ERR_UNSUPPORTED, "the file is compressed (.svgz); save it as a plain .svg", 0u);
            return x->result;
        }
    }
    if (sx_is_(x->s, x->len, 0u, "\xEF\xBB\xBF")) x->pos = 3u;
    for (i = 0u; i < len; ++i) {
        const unsigned char c = (unsigned char)s[i];
        if (c >= 0x80u) ascii = false;
        if (c < 0x20u && !sx_blank_(s[i])) {
            (void)sx_fail_(x, LNV_ERR_INVALID_DATA, "a character that XML does not have", i);
            return x->result;
        }
    }
    if (!ascii) {
        if (!sx_says_utf8_(x)) (void)sx_fail_(x, LNV_ERR_UNSUPPORTED, "the file says that it is not in UTF-8; save it as UTF-8", 0u);
        else if (!lnv_utf8_validate(s, len, &bad)) (void)sx_fail_(x, LNV_ERR_INVALID_DATA, "the file is not in UTF-8", (uint32_t)bad);
    }
    return x->result;
}
