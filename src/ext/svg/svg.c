/*
 * Lunivect Ext::Svg - lnv_svg_detect and lnv_svg_compile, and what the other parts need: memory with limits, errors, notes.
 * SPDX-License-Identifier: MIT
 */
#include "svg_internal.h"

#include <stdio.h>
#include <string.h>

static const char *const k_left_names_[] = {
    "text is not drawn (turn it into outlines)", "a filter is left out", "an image is not drawn", "something outside of the file is not read",
    "an animation is left out", "a script is left out", "a pattern is not drawn", "markers are not drawn", "a rule or a value is not read",
    "a gradient is not exact", "a way to blend or to paint is left out", "wrong, too large or not there"
};

bool lnv_svg_fail_(SvgDoc *d, LnvResult result, const char *what, uint32_t at)
{
    if (d->result != LNV_OK) return false;
    d->result = result;
    d->error = what;
    d->error_at = at;
    return false;
}

/* `about` behind `what`: on one line, and not cut in the middle of a character. */
static void sm_message_(SvgDoc *d, const char *what, SvgSlice about)
{
    char piece[49];
    uint32_t n = about.len < 48u ? about.len : 48u, i;
    if (n < about.len) {
        while (n != 0u && ((unsigned char)d->text[about.at + n] & 0xC0u) == 0x80u) --n;
    }
    for (i = 0u; i < n; ++i) {
        const char c = d->text[about.at + i];
        piece[i] = (unsigned char)c < 0x20u ? ' ' : c;
    }
    piece[n] = '\0';
    (void)snprintf(d->report.message, sizeof(d->report.message), n != 0u ? "%s: %s" : "%s", what, piece);
}

SvgSlice lnv_svg_begin_(const SvgDoc *d, uint32_t el)
{
    SvgSlice s = svg_slice(svg_el(d, el)->at, 1u);
    while (strchr(" \t\r\n/>", d->text[s.at + s.len]) == NULL) ++s.len;       /* a 0 is behind the text, and strchr finds that, too */
    return s;
}

void lnv_svg_note_(SvgDoc *d, uint32_t el, uint32_t left, SvgSlice about)
{
    uint32_t kind = 0u;
    if (d->result != LNV_OK) return;
    if (el != 0u) {
        SvgEl *e = svg_el(d, el);
        if ((e->noted & left) != 0u) return;
        e->noted = (uint16_t)(e->noted | left);
    }
    while (left >> kind != 1u) ++kind;
    d->report.left_out |= left;
    d->report.count++;
    if (about.at < d->kind_at[kind]) d->kind_at[kind] = about.at;
    if (about.at < d->note_at) {
        d->note_at = about.at;
        sm_message_(d, k_left_names_[kind], about);
    }
}

void *lnv_svg_add_(SvgDoc *d, LnvVec *v, size_t n)
{
    const size_t first = v->count;
    LnvResult r;
    if (d->result != LNV_OK) return NULL;
    r = lnv_vec_resize(v, first + n);
    if (r != LNV_OK) {
        (void)lnv_svg_fail_(d, r, "there is no memory left", SVG_NONE);
        return NULL;
    }
    return v->data != NULL ? (unsigned char *)v->data + first * v->elem_size : NULL; /* none of none has no address */
}

void *lnv_svg_keep_(SvgDoc *d, LnvVec *v, size_t n)
{
    d->memory += n * v->elem_size;
    if (d->memory > d->max_memory) {
        (void)lnv_svg_fail_(d, LNV_ERR_LIMIT_EXCEEDED, "reading it takes more than eight times its size and 1 MiB of memory", SVG_NONE);
        return NULL;
    }
    return lnv_svg_add_(d, v, n);
}

bool lnv_svg_step_(SvgDoc *d, uint32_t el)
{
    if (d->result != LNV_OK) return false;
    if (++d->steps <= d->limits.max_drawn) return true;
    return lnv_svg_fail_(d, LNV_ERR_LIMIT_EXCEEDED, "with every <use> there is more to draw than LnvSvgLimits::max_drawn", svg_el(d, el)->at);
}

/* From 1; columns in bytes. */
static void sm_place_(const SvgDoc *d, uint32_t at, uint32_t *line, uint32_t *column)
{
    uint32_t i, begin = 0u;
    *line = *column = 0u;
    if (at == SVG_NONE) return;
    if (at > d->size) at = d->size;
    *line = 1u;
    for (i = 0u; i < at; ++i) {
        if (d->file[i] != '\n') continue;
        ++*line;
        begin = i + 1u;
    }
    *column = at - begin + 1u;
}

/* The next byte of the file that is not blank, behind <?...?>, <!--...--> and <!DOCTYPE...>. */
bool lnv_svg_detect(const void *data, size_t size)
{
    const char *s = (const char *)data;
    size_t at = 0u;
    if (data == NULL) return false;
    if (size >= 3u && memcmp(s, "\xEF\xBB\xBF", 3u) == 0) at = 3u;
    for (;;) {
        const char *close = ">";
        size_t n;
        while (at < size && (s[at] == ' ' || s[at] == '\t' || s[at] == '\n' || s[at] == '\r')) ++at;
        if (at + 4u >= size || s[at] != '<') return false;
        if (s[at + 1u] == '?') close = "?>";
        else if (memcmp(s + at, "<!--", 4u) == 0) close = "-->";
        else if (s[at + 1u] != '!') break;
        n = strlen(close);
        if (s[at + 1u] == '!' && n == 1u) {   /* <!DOCTYPE svg [ ... ]>: a > in the brackets is not the end */
            const char *bracket = (const char *)memchr(s + at, '[', size - at);
            const char *end = (const char *)memchr(s + at, '>', size - at);
            if (bracket != NULL && end != NULL && bracket < end) {
                at = (size_t)(bracket - s);
                close = "]>";
                n = 2u;
            }
        }
        while (at + n <= size && memcmp(s + at, close, n) != 0) ++at;
        if (at + n > size) return false;
        at += n;
    }
    {
        size_t end = ++at;
        while (end < size && s[end] != ' ' && s[end] != '\t' && s[end] != '\n' && s[end] != '\r' && s[end] != '>' && s[end] != '/') ++end;
        if (end == size) return false;
        return end - at >= 3u && memcmp(s + end - 3u, "svg", 3u) == 0 && (end - at == 3u || s[end - 4u] == ':');
    }
}

static uint32_t sm_limit_(uint32_t wanted, uint32_t normal)
{
    if (wanted == 0u) return normal;
    return wanted < normal * 4u ? wanted : normal * 4u;
}

static LnvResult sm_run_(SvgDoc *d, const LnvSvgDesc *desc, uint8_t **out_data, size_t *out_size)
{
    uint32_t i;
    if (desc->data_size > d->limits.max_bytes) {
        (void)lnv_svg_fail_(d, LNV_ERR_LIMIT_EXCEEDED, "the file is larger than LnvSvgLimits::max_bytes", SVG_NONE);
        return d->result;
    }
    d->size = (uint32_t)desc->data_size;
    d->file = (const char *)desc->data;
    d->max_memory = (size_t)d->size * 8u + 1024u * 1024u;
    d->note_at = SVG_NONE;
    for (i = 0u; i < LNV_ARRAY_COUNT(d->kind_at); ++i) d->kind_at[i] = SVG_NONE;
    d->text = (char *)lnv_alloc(d->alloc, (size_t)d->size + 1u, 1u);
    if (d->text == NULL) {
        (void)lnv_svg_fail_(d, LNV_ERR_OUT_OF_MEMORY, "there is no memory left", SVG_NONE);
        return d->result;
    }
    memcpy(d->text, desc->data, d->size);
    d->text[d->size] = '\0';
    lnv_svg_doc_read_(d);
    if (d->result == LNV_OK) lnv_svg_draw_(d);
    if (d->result == LNV_OK && (desc->flags & LNV_SVG_STRICT) != 0u && d->report.left_out != 0u) {
        d->result = LNV_ERR_UNSUPPORTED;
        d->error = NULL;               /* what is in the report says it */
        d->error_at = d->note_at;
    }
    if (d->result == LNV_OK) lnv_svg_write_(d, out_data, out_size);
    return d->result;
}

LnvResult lnv_svg_compile(LnvContext *ctx, const LnvSvgDesc *desc, uint8_t **out_data, size_t *out_size, LnvSvgReport *report)
{
    SvgDoc d;
    LnvResult r;
    LnvVec *all[16];
    uint32_t i, n = 0u;
    if (out_data != NULL) *out_data = NULL;
    if (out_size != NULL) *out_size = 0u;
    if (ctx == NULL || desc == NULL || out_data == NULL || out_size == NULL || !LNV_DESC_HAS(desc, LnvSvgDesc, limits) || (desc->data == NULL && desc->data_size != 0u) ||
        (desc->flags & ~LNV_SVG_STRICT) != 0u || (report != NULL && !LNV_DESC_HAS(report, LnvSvgReport, lines))) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_svg_compile: an argument is missing, or a size is not set");
    }
    memset(&d, 0, sizeof(d));
    d.ctx = ctx;
    d.alloc = lnv_context_allocator(ctx);
    d.limits.max_bytes = sm_limit_(desc->limits.max_bytes, 4u * 1024u * 1024u);
    d.limits.max_elements = sm_limit_(desc->limits.max_elements, 16384u);
    d.limits.max_drawn = sm_limit_(desc->limits.max_drawn, 65536u);
    d.limits.max_points = sm_limit_(desc->limits.max_points, 262144u);
#define SVG_VEC_(name, type)                                                \
    do {                                                                    \
        lnv_vec_init(&d.name, d.alloc, sizeof(type), LNV_ALIGNOF(type));    \
        all[n++] = &d.name;                                                 \
    } while (0)
    SVG_VEC_(els, SvgEl);
    SVG_VEC_(attrs, SvgAttr);
    SVG_VEC_(ids, uint32_t);
    lnv_svg_css_init_(&d);
    all[n++] = &d.rules;
    all[n++] = &d.parts;
    all[n++] = &d.decls;
    SVG_VEC_(points, LnvVec2);
    SVG_VEC_(verbs, LnvPathVerb);
    SVG_VEC_(dashes, float);
    SVG_VEC_(paths, SvgPath);
    SVG_VEC_(strokes, SvgStroke);
    SVG_VEC_(xfs, SvgXf);
    SVG_VEC_(ops, SvgOp);
    SVG_VEC_(stops, SvgStop);
    SVG_VEC_(gradients, SvgGradient);
#undef SVG_VEC_
    r = sm_run_(&d, desc, out_data, out_size);
    d.report.size = (uint32_t)sizeof(LnvSvgReport);
    sm_place_(&d, r != LNV_OK ? d.error_at : d.note_at, &d.report.line, &d.report.column);
    for (i = 0u; i < LNV_ARRAY_COUNT(d.kind_at); ++i) {
        uint32_t column;
        if ((d.report.left_out >> i & 1u) != 0u) sm_place_(&d, d.kind_at[i], &d.report.lines[i], &column);
    }
    if (r != LNV_OK && d.error != NULL) (void)snprintf(d.report.message, sizeof(d.report.message), "%s", d.error);
    if (report != NULL) memcpy(report, &d.report, sizeof(*report));
    for (i = 0u; i < n; ++i) lnv_vec_destroy(all[i]);
    if (d.text != NULL) lnv_free(d.alloc, d.text, (size_t)d.size + 1u, 1u);
    if (r == LNV_OK) return LNV_OK;
    if (d.report.line == 0u) return lnv_context_fail(ctx, r, "lnv_svg_compile: %s", d.report.message);
    return lnv_context_fail(ctx, r, "lnv_svg_compile: line %u, column %u: %s", (unsigned)d.report.line, (unsigned)d.report.column, d.report.message);
}
