/*
 * Lunivect tests - Ext::Svg: files that are not as they should be. XML (ADR-0023), limits, what is left out and where, memory that is
 * not there (RFC-0056 §3.2, §5, §9).
 * SPDX-License-Identifier: MIT
 */
#include "svg_test.h"

#include <stdio.h>
#include <string.h>

#define NS "xmlns='http://www.w3.org/2000/svg'"
#define SVG "<svg " NS " width='200' height='100'>"
#define DOT "<rect width='1' height='1'/>"
#define DOTTED "rect 0 0 1 1 #000000\n"

/* ==== XML ===================================================================================== */

static void test_xml(void)
{
    static const struct {
        const char *file, *text;
        uint32_t left;
    } rows[] = {
        {"<svg " NS ">" DOT "</svg>", DOTTED, 0u},
        {"\xEF\xBB\xBF<?xml version='1.0' encoding='UTF-8' standalone='no'?>\r\n<!-- a - b -->\n" SVG DOT "</svg>\n<!-- z -->\n<?x y?>\n", DOTTED, 0u},
        {"<?xml version='1.0' encoding='iso-8859-1'?>" SVG DOT "</svg>", DOTTED, 0u},             /* it is ASCII: the same */
        {"<svg\n\t" NS "\r\n>" "<rect\twidth = \"1\"\nheight\r\n=\r\n'1'\n/></svg >", DOTTED, 0u},
        /* names and prefixes */
        {"<s:svg xmlns:s='http://www.w3.org/2000/svg'><s:rect width='1' height='1'/></s:svg>", DOTTED, 0u},
        {"<svg " NS " xmlns:i='http://ns.adobe.com/AdobeIllustrator/10.0/'><i:rect width='2' height='1'/><rect i:width='7' width='1' height='1'/></svg>", DOTTED, 0u},
        {"<svg " NS "><g xmlns='http://example.com'><rect width='2' height='1'/></g>" DOT "</svg>", DOTTED, 0u},
        {"<svg>" DOT "</svg>", DOTTED, 0u},                                                      /* no xmlns: many pasted icons */
        {"<svg " NS "><sodipodi:namedview/><rect sodipodi:x='1' width='1' height='1'/></svg>", DOTTED, 0u},                       /* a prefix that nobody declared */
        /* characters */
        {SVG "<rect width='&#49;' height='&#x31;' fill='&#114;ed'/></svg>", "rect 0 0 1 1 #ff0000\n", 0u},
        {SVG "<style>.a&gt;b, .c{fill:red}</style><rect class='c' width='1' height='1'/></svg>", "rect 0 0 1 1 #ff0000\n", LNV_SVG_LEFT_STYLE},
        {SVG "<desc>&lt;&gt;&amp;&quot;&apos;&#x4e2d;\xE4\xB8\xAD</desc>" DOT "</svg>", DOTTED, 0u},
        {SVG "<g id='&#x4e2d;'>" DOT "</g><use href='#\xE4\xB8\xAD' x='5'/></svg>", DOTTED "transform 1 0 0 1 5 0\n" DOTTED "pop\n", 0u},
        /* <!DOCTYPE> is skipped with all that is in it; what it would have said is not there */
        {"<!DOCTYPE svg PUBLIC '-//W3C//DTD SVG 1.1//EN' 'http://www.w3.org/Graphics/SVG/1.1/DTD/svg11.dtd'>" SVG DOT "</svg>", DOTTED, 0u},
        {"<!DOCTYPE svg [<!ENTITY a '1'><!-- ]> ' --><?x ]> ?><!ENTITY b \"]>\">]>" SVG "<rect width='&a;' height='1'/>" DOT "</svg>", DOTTED, LNV_SVG_LEFT_STYLE},
        {"<!DOCTYPE svg [<!ENTITY ns_svg 'http://www.w3.org/2000/svg'><!ENTITY x SYSTEM 'file:///etc/passwd'>]><svg xmlns='&ns_svg;'><desc>&x;</desc>" DOT "</svg>", DOTTED, 0u},
        {SVG "<![CDATA[ <rect> ]]>" DOT "</svg>", DOTTED, 0u},
    };
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(rows); ++i) svg_file(rows[i].file, false, rows[i].text, rows[i].left);
}

static void test_xml_errors(void)
{
    static const struct {
        const char *file;
        uint32_t line, column;
        const char *about;
        LnvResult want;
    } rows[] = {
        {"", 1u, 1u, "there is no element", LNV_ERR_INVALID_DATA},
        {"  \n ", 2u, 2u, "there is no element", LNV_ERR_INVALID_DATA},
        {"x" SVG "</svg>", 1u, 1u, "text outside", LNV_ERR_INVALID_DATA},
        {SVG "</svg>\n x", 2u, 2u, "text outside", LNV_ERR_INVALID_DATA},
        {SVG "</svg>\n<svg/>", 2u, 1u, "a second element", LNV_ERR_INVALID_DATA},
        {"<svg " NS ">\n<g>\n</svg>", 3u, 1u, "closes another element", LNV_ERR_INVALID_DATA},
        {"<svg " NS ">\n<g>", 2u, 1u, "not closed", LNV_ERR_INVALID_DATA},
        {"<svg " NS ">\n<g", 2u, 1u, "ends in an element", LNV_ERR_INVALID_DATA},
        {"<svg " NS ">\n<g a='1'b='2'/></svg>", 2u, 9u, "does not belong", LNV_ERR_INVALID_DATA},
        {"<svg " NS ">\n<g a='1' a='2'/></svg>", 2u, 10u, "twice", LNV_ERR_INVALID_DATA},
        {"<svg " NS ">\n<g a/></svg>", 2u, 4u, "has no value", LNV_ERR_INVALID_DATA},
        {"<svg " NS ">\n<g a=1/></svg>", 2u, 6u, "not in quotes", LNV_ERR_INVALID_DATA},
        {"<svg " NS ">\n<g a='1/></svg>", 2u, 6u, "a quote does not end", LNV_ERR_INVALID_DATA},
        {"<svg " NS ">\n<g a='<'/></svg>", 2u, 7u, "a < in the value", LNV_ERR_INVALID_DATA},
        {"<svg " NS ">\n<g a='a&b'/></svg>", 2u, 8u, "a lone &", LNV_ERR_INVALID_DATA},
        {"<svg " NS ">\n<g a='&;'/></svg>", 2u, 7u, "a lone &", LNV_ERR_INVALID_DATA},
        {"<svg " NS ">\n<g a='& ;'/></svg>", 2u, 7u, "a lone &", LNV_ERR_INVALID_DATA},
        {"<svg " NS ">\na &#0; b</svg>", 2u, 3u, "is no character", LNV_ERR_INVALID_DATA},
        {"<svg " NS ">\n&#xD800;</svg>", 2u, 1u, "is no character", LNV_ERR_INVALID_DATA},
        {"<svg " NS ">\n&#x110000;</svg>", 2u, 1u, "is no character", LNV_ERR_INVALID_DATA},
        {"<svg " NS ">\n&#99999999999999999999;</svg>", 2u, 1u, "is no character", LNV_ERR_INVALID_DATA},
        {"<svg " NS ">\n&#x;</svg>", 2u, 1u, "is no character", LNV_ERR_INVALID_DATA},
        {"<svg " NS ">\n< g/></svg>", 2u, 2u, "a name is missing", LNV_ERR_INVALID_DATA},
        {"<svg " NS ">\n<1/></svg>", 2u, 2u, "a name is missing", LNV_ERR_INVALID_DATA},
        {"<svg " NS ">\n<!-- a</svg>", 2u, 1u, "a comment", LNV_ERR_INVALID_DATA},
        {"<svg " NS ">\n<![CDATA[ a</svg>", 2u, 1u, "<![CDATA[", LNV_ERR_INVALID_DATA},
        {"<svg " NS ">\n<?a</svg>", 2u, 1u, "<? does not end", LNV_ERR_INVALID_DATA},
        {"<svg " NS ">\n</svg", 2u, 6u, "a > is missing", LNV_ERR_INVALID_DATA},
        {"\n<!DOCTYPE svg [ ' ]><svg/>", 2u, 1u, "<!DOCTYPE does not end", LNV_ERR_INVALID_DATA},
        {"<svg " NS ">\n\x01</svg>", 2u, 1u, "a character that XML does not have", LNV_ERR_INVALID_DATA},
        {"<svg " NS ">\n<desc>\xFF</desc></svg>", 2u, 7u, "not in UTF-8", LNV_ERR_INVALID_DATA},
        {"<svg:svg " NS "/>", 1u, 1u, "not <svg>", LNV_ERR_INVALID_DATA},      /* a prefix that nobody declared */
        {"<html/>", 1u, 1u, "not <svg>", LNV_ERR_INVALID_DATA},
        {"<svg xmlns='http://example.com'/>", 1u, 1u, "not <svg>", LNV_ERR_INVALID_DATA},
        {"<?xml version='1.0' encoding='iso-8859-1'?><svg " NS "><desc>\xE4</desc></svg>", 1u, 1u, "save it as UTF-8", LNV_ERR_UNSUPPORTED},
        {"\xFF\xFE<", 1u, 1u, "UTF-16", LNV_ERR_UNSUPPORTED},
        {"\xFE\xFF", 1u, 1u, "UTF-16", LNV_ERR_UNSUPPORTED},
        {"\x1F\x8B\x08", 1u, 1u, ".svgz", LNV_ERR_UNSUPPORTED},
    };
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(rows); ++i) svg_error(rows[i].file, 0u, rows[i].want, rows[i].line, rows[i].column, rows[i].about);
}

/* A file with something of everything. */
static const char k_all_[] =
    "<?xml version='1.0'?>\n<!DOCTYPE svg [<!ENTITY a 'b'>]>\n<svg xmlns='http://www.w3.org/2000/svg' xmlns:xlink='http://www.w3.org/1999/xlink' viewBox='0 0 50 40'>\n"
    "<style><![CDATA[ .a, #q { fill: red; stroke-width: 2 } rect { opacity: .5 !important } ]]></style>\n"
    "<defs><linearGradient id='l'><stop offset='0' stop-color='#fff'/><stop offset='1' stop-color='#000000' stop-opacity='.5'/></linearGradient>\n"
    "<radialGradient id='r' xlink:href='#l' gradientTransform='scale(2 1)'/><symbol id='s' viewBox='0 0 9 9'><path d='M0 0C1 2 3 4 5 6S9 9 1 9A5 5 0 01 9 9z'/></symbol>\n"
    "<clipPath id='c'><circle cx='20' cy='20' r='10'/><circle cx='25' cy='20' r='10'/></clipPath><mask id='m'><rect width='30' height='30' fill='url(#l)'/></mask></defs>\n"
    "<g class='a' clip-path='url(#c)'><use xlink:href='#s' width='30' height='30'/><rect id='q' x='5' width='9' height='9' rx='2' stroke='url(#r)'/></g>\n"
    "<path d='M0 0L20 20V0L0 20z' transform='rotate(20)' mask='url(#m)' stroke='currentColor' stroke-dasharray='1 2 3'/><text>hi</text>\n"
    "<g opacity='.5'><ellipse cx='9' cy='9' rx='5' ry='4'/><polygon points='1,2 3,4 9,1'/></g><!-- end --></svg>\n";

static LnvResult load(LnvContext *ctx, const void *data, size_t size, LnvSvgFlags flags, LnvSvgReport *report)
{
    LnvSvgDesc desc = lnv_svg_desc_default();
    LnvDrawing *drawing = NULL;
    LnvResult r;
    desc.data = data;
    desc.data_size = size;
    desc.flags = flags;
    r = lnv_svg_load(ctx, &desc, &drawing, report);
    LNV_CHECK((r == LNV_OK) == (drawing != NULL));
    lnv_drawing_release(drawing);
    return r;
}

/* Cut off at every byte: refused, and nothing is read behind the end (the piece is in memory of its own size). */
static void test_truncated(void)
{
    const size_t whole = sizeof(k_all_) - 1u, end = whole - 1u;      /* the last byte is a line break */
    LnvContext *ctx = NULL;
    LnvSvgReport report = lnv_svg_report_init();
    size_t n;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_CHECK_OK(load(ctx, k_all_, whole, 0u, &report));
    LNV_CHECK_EQ_INT(report.left_out, LNV_SVG_LEFT_TEXT);
    for (n = 0u; n < end; ++n) {
        char *piece = (char *)lnv_alloc(lnv_context_allocator(ctx), n + 1u, 1u);
        LNV_REQUIRE(piece != NULL);
        memcpy(piece + 1u, k_all_, n);                               /* and not aligned */
        if (load(ctx, piece + 1u, n, 0u, &report) != LNV_ERR_INVALID_DATA) lnv_test_failf(__FILE__, __LINE__, "%u bytes are taken", (unsigned)n);
        lnv_free(lnv_context_allocator(ctx), piece, n + 1u, 1u);
    }
    lnv_context_destroy(ctx);
}

static void test_out_of_memory(void)
{
    LnvTrackingAllocator t;
    LnvAllocStats before, after;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvResult r = LNV_ERR_OUT_OF_MEMORY;
    int64_t n;
    LNV_REQUIRE(lnv_tracking_allocator_init(&t, NULL) == LNV_OK);
    cd.allocator = &t.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    lnv_tracking_allocator_stats(&t, &before);
    for (n = 0; n < 1000 && r == LNV_ERR_OUT_OF_MEMORY; ++n) {
        LnvSvgReport report = lnv_svg_report_init();
        lnv_tracking_allocator_fail_after(&t, n);
        r = load(ctx, k_all_, sizeof(k_all_) - 1u, 0u, &report);
        lnv_tracking_allocator_fail_after(&t, -1);
        LNV_CHECK(r == LNV_OK || r == LNV_ERR_OUT_OF_MEMORY);
        lnv_tracking_allocator_stats(&t, &after);
        LNV_CHECK_EQ_U64(after.live_bytes, before.live_bytes);
    }
    LNV_CHECK_OK(r);
    LNV_CHECK(n > 20 && n < 1000);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&t, &after);
    LNV_CHECK_EQ_U64(after.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&t);
}

static void test_detect(void)
{
    static const struct {
        const char *s;
        bool is;
    } rows[] = {
        {"<svg>", true}, {"<svg/>", true}, {" \r\n\t<svg xmlns=''", true}, {"\xEF\xBB\xBF<svg ", true}, {"<s:svg ", true},
        {"<?xml version='1.0'?><!-- <html> --><!DOCTYPE svg><svg>", true}, {"<!DOCTYPE svg [ <!ENTITY a '>'> ]>\n<svg>", true},
        {"<!DOCTYPE svg [ <!ENTITY a ']>'> <!-- ]> --> ] ><svg>", true}, {"<!DOCTYPE svg [ > <svg>", false}, {"<!DOCTYPE svg [ '<svg>", false},
        {"", false}, {"<", false}, {"<svg", false}, {"<svgx>", false}, {"<xsvg>", false}, {"<html><svg>", false}, {"svg", false}, {"<!-- <svg> ", false},
        {"<?xml", false}, {"\x89PNG\r\n\x1a\n", false}, {"{\"a\":1}", false},
    };
    size_t i, n;
    for (i = 0u; i < LNV_ARRAY_COUNT(rows); ++i) {
        if (lnv_svg_detect(rows[i].s, strlen(rows[i].s)) != rows[i].is) lnv_test_failf(__FILE__, __LINE__, "%s: not %d", rows[i].s, (int)rows[i].is);
        for (n = 0u; n < strlen(rows[i].s); ++n) (void)lnv_svg_detect(rows[i].s, n);
    }
    LNV_CHECK(!lnv_svg_detect(NULL, 0u) && !lnv_svg_detect(NULL, 9u));
}

/* ==== What is left out ======================================================================== */

static void test_left_out(void)
{
    static const struct {
        const char *body;              /* begins in line 2, column 1 */
        uint32_t left, line, column;
        const char *about, *text;
    } rows[] = {                       /* the lines of the table in RFC-0056 §3.2 */
        {DOT "\n <text x='1'>a</text>", LNV_SVG_LEFT_TEXT, 3u, 2u, "text is not drawn", DOTTED},
        {DOT "\n <image href='a.png'/>", LNV_SVG_LEFT_IMAGE, 3u, 2u, "an image is not drawn", DOTTED},
        {DOT "\n <foreignObject><p/></foreignObject>", LNV_SVG_LEFT_IMAGE, 3u, 2u, "an image is not drawn", DOTTED},
        {"<rect width='1' height='1' filter='url(#f)'/>", LNV_SVG_LEFT_FILTER, 2u, 36u, "a filter is left out: url(#f)", DOTTED},
        {"<rect width='1' height='1' style='mix-blend-mode:multiply'/>", LNV_SVG_LEFT_BLEND, 2u, 50u, "multiply", DOTTED},
        {"<path fill='none' marker-start='url(#f)' d='M5 5L6 6' stroke='red'/>", LNV_SVG_LEFT_MARKER, 2u, 33u, "markers are not drawn", "stroke M5,5 L6,6 | 1 butt miter 4 #ff0000\n"},
        {"<pattern id='p'/><rect width='1' height='1' fill='url(#p) red'/>", LNV_SVG_LEFT_PATTERN, 2u, 55u, "a pattern is not drawn: #p", "rect 0 0 1 1 #ff0000\n"},
        {"<rect width='1' height='1'><animate attributeName='x'/></rect>", LNV_SVG_LEFT_ANIMATION, 2u, 28u, "an animation", DOTTED},
        {"<rect width='1' height='1'/><script>alert(1)</script>", LNV_SVG_LEFT_SCRIPT, 2u, 29u, "a script is left out", DOTTED},
        {"<rect width='1' height='1' onclick='x()'/>", LNV_SVG_LEFT_SCRIPT, 2u, 28u, "onclick", DOTTED},
        {DOT "<use href='http://example.com/a.svg#b'/>", LNV_SVG_LEFT_EXTERNAL, 2u, 40u, "outside of the file is not read: http://example.com/a.svg#b", DOTTED},
        {DOT "<use href='file:///etc/passwd'/>", LNV_SVG_LEFT_EXTERNAL, 2u, 40u, "file:///etc/passwd", DOTTED},
        {DOT "<use href='data:image/svg+xml,a'/>", LNV_SVG_LEFT_EXTERNAL, 2u, 40u, "data:", DOTTED},
        {"<rect width='1' height='1' clip-path='url(a.svg#b)'/>", LNV_SVG_LEFT_EXTERNAL, 2u, 43u, "a.svg#b", DOTTED},
        {DOT "<use href='#x'/>", LNV_SVG_LEFT_BROKEN, 2u, 40u, "not there: #x", DOTTED},
        {"<rect width='1' height='1' clip-path='url(#x)'/>", LNV_SVG_LEFT_BROKEN, 2u, 43u, "#x", DOTTED},
        {DOT "<rect width='2' height='1' mask='url(#x)'/>", LNV_SVG_LEFT_BROKEN, 2u, 66u, "#x", DOTTED},
        {"<path d='M0 0h9v9z L1' width='1'/>", LNV_SVG_LEFT_BROKEN, 2u, 10u, "M0 0h9v9z L1", "fill M0,0 L9,0 L9,9 Z #000000\n"},
        {"<rect width='1' height='1' fill='bluish'/>", LNV_SVG_LEFT_STYLE, 2u, 34u, "bluish", DOTTED},
        {DOT "<rect width='1' height='1' x='1e7'/>", LNV_SVG_LEFT_BROKEN, 2u, 29u, "wrong, too large or not there: <rect", DOTTED},
    };
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(rows); ++i) {
        LnvContext *ctx = NULL;
        LnvSvgReport report = lnv_svg_report_init();
        char file[1024];
        uint32_t k;
        (void)snprintf(file, sizeof(file), "<svg xmlns='http://www.w3.org/2000/svg'>\n%s</svg>", rows[i].body);
        svg_file(file, false, rows[i].text, rows[i].left);
        svg_error(file, LNV_SVG_STRICT, LNV_ERR_UNSUPPORTED, rows[i].line, rows[i].column, rows[i].about);
        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_CHECK_OK(load(ctx, file, strlen(file), 0u, &report));
        if (report.line != rows[i].line || report.column != rows[i].column || strstr(report.message, rows[i].about) == NULL || report.count != 1u) {
            lnv_test_failf(__FILE__, __LINE__, "%s: %u at %u:%u \"%s\"", rows[i].body, (unsigned)report.count, (unsigned)report.line, (unsigned)report.column, report.message);
        }
        for (k = 0u; k < 16u; ++k) LNV_CHECK_EQ_INT(report.lines[k], (rows[i].left >> k & 1u) != 0u ? rows[i].line : 0u);
        lnv_context_destroy(ctx);
    }
}

static void test_report(void)
{
    static const char file[] = SVG "\n<text>a</text><image/>\n<use href='#x'/><text>b</text>\n<rect width='1' height='1' fill='url(#x)' onload='a'/><text/></svg>";
    LnvContext *ctx = NULL;
    LnvSvgReport report = lnv_svg_report_init();
    LnvDrawing *drawing = NULL;
    LnvSvgDesc desc = lnv_svg_desc_default();
    uint8_t *data = NULL;
    size_t n = 0u;
    char longer[512];
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_CHECK_OK(load(ctx, file, sizeof(file) - 1u, 0u, &report));
    LNV_CHECK_EQ_INT(report.left_out, LNV_SVG_LEFT_TEXT | LNV_SVG_LEFT_IMAGE | LNV_SVG_LEFT_BROKEN | LNV_SVG_LEFT_SCRIPT);
    LNV_CHECK_EQ_INT(report.count, 6);                               /* <text/> has nothing in it */
    LNV_CHECK(report.line == 2u && report.column == 1u);
    LNV_CHECK(report.lines[0] == 2u && report.lines[2] == 2u && report.lines[11] == 3u && report.lines[5] == 4u);

    /* a long name is cut between characters, and has no line breaks */
    (void)snprintf(longer, sizeof(longer), SVG "<use href='#%s\n'/></svg>", "\xE4\xB8\xAD\xE4\xB8\xAD\xE4\xB8\xAD\xE4\xB8\xAD\xE4\xB8\xAD\xE4\xB8\xAD\xE4\xB8\xAD\xE4\xB8\xAD"
                   "\xE4\xB8\xAD\xE4\xB8\xAD\xE4\xB8\xAD\xE4\xB8\xAD\xE4\xB8\xAD\xE4\xB8\xAD\xE4\xB8\xAD\xE4\xB8\xAD\xE4\xB8\xAD\xE4\xB8\xAD");
    LNV_CHECK_OK(load(ctx, longer, strlen(longer), 0u, &report));
    LNV_CHECK(strlen(report.message) > 40u && strlen(report.message) < 80u && strchr(report.message, '\n') == NULL);
    LNV_CHECK(lnv_utf8_validate(report.message, strlen(report.message), NULL));

    /* nobody has to ask */
    LNV_CHECK_OK(load(ctx, file, sizeof(file) - 1u, 0u, NULL));

    /* arguments */
    desc.data = file;
    desc.data_size = sizeof(file) - 1u;
    LNV_CHECK(lnv_svg_compile(NULL, &desc, &data, &n, NULL) == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(lnv_svg_compile(ctx, NULL, &data, &n, NULL) == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(lnv_svg_compile(ctx, &desc, NULL, &n, NULL) == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(lnv_svg_compile(ctx, &desc, &data, NULL, NULL) == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(lnv_svg_load(ctx, &desc, NULL, NULL) == LNV_ERR_INVALID_ARGUMENT);
    report.size = 0u;
    LNV_CHECK(lnv_svg_compile(ctx, &desc, &data, &n, &report) == LNV_ERR_INVALID_ARGUMENT);
    desc.flags = 2u;
    LNV_CHECK(lnv_svg_load(ctx, &desc, &drawing, NULL) == LNV_ERR_INVALID_ARGUMENT);
    desc.flags = 0u;
    desc.data = NULL;
    LNV_CHECK(lnv_svg_load(ctx, &desc, &drawing, NULL) == LNV_ERR_INVALID_ARGUMENT);
    desc.data_size = 0u;
    LNV_CHECK(lnv_svg_load(ctx, &desc, &drawing, NULL) == LNV_ERR_INVALID_DATA);
    LNV_CHECK(drawing == NULL && data == NULL && n == 0u);
    lnv_context_destroy(ctx);
}

/* ==== Limits ================================================================================== */

typedef struct Limit {
    LnvContext *ctx;
    LnvStrBuf b;
    LnvSvgLimits limits;
} Limit;

static bool limit_begin(Limit *l)
{
    memset(l, 0, sizeof(*l));
    if (lnv_context_create(NULL, &l->ctx) != LNV_OK) return false;
    lnv_strbuf_init(&l->b, lnv_context_allocator(l->ctx));
    return lnv_strbuf_append_cstr(&l->b, SVG) == LNV_OK;
}

static void limit_times(Limit *l, const char *s, uint32_t n)
{
    uint32_t i;
    for (i = 0u; i < n; ++i) (void)lnv_strbuf_append_cstr(&l->b, s);
}

static void limit_end(Limit *l, LnvResult want, const char *about)
{
    LnvSvgDesc desc = lnv_svg_desc_default();
    LnvSvgReport report = lnv_svg_report_init();
    LnvDrawing *drawing = NULL;
    LnvResult r;
    limit_times(l, "</svg>", 1u);
    desc.data = lnv_strbuf_cstr(&l->b);
    desc.data_size = strlen(lnv_strbuf_cstr(&l->b));
    desc.limits = l->limits;
    r = lnv_svg_load(l->ctx, &desc, &drawing, &report);
    if (r != want || strstr(report.message, about) == NULL) lnv_test_failf(__FILE__, __LINE__, "%.200s\n  gives %d, \"%s\" and not %d, \"%s\"", lnv_strbuf_cstr(&l->b), (int)r, report.message, (int)want, about);
    lnv_drawing_release(drawing);
    lnv_strbuf_destroy(&l->b);
    lnv_context_destroy(l->ctx);
}

static void test_limits(void)
{
    Limit l;
    uint32_t i, over;
    for (over = 0u; over < 2u; ++over) {
        const LnvResult want = over != 0u ? LNV_ERR_LIMIT_EXCEEDED : LNV_OK;
        /* elements */
        LNV_REQUIRE(limit_begin(&l));
        limit_times(&l, "<g/>", 16383u + over);
        limit_end(&l, want, over != 0u ? "max_elements" : "");
        LNV_REQUIRE(limit_begin(&l));
        l.limits.max_elements = 10u;
        limit_times(&l, "<g/>", 9u + over);
        limit_end(&l, want, over != 0u ? "max_elements" : "");
        /* elements in each other */
        LNV_REQUIRE(limit_begin(&l));
        limit_times(&l, "<g>", 63u + over);
        limit_times(&l, "</g>", 63u + over);
        limit_end(&l, want, over != 0u ? "in each other" : "");
        /* attributes */
        LNV_REQUIRE(limit_begin(&l));
        limit_times(&l, "<g", 1u);
        for (i = 0u; i < 64u + over; ++i) (void)lnv_strbuf_appendf(&l.b, " a%u=''", (unsigned)i);
        limit_times(&l, "/>", 1u);
        limit_end(&l, want, over != 0u ? "too many attributes" : "");
        /* a name */
        LNV_REQUIRE(limit_begin(&l));
        limit_times(&l, "<", 1u);
        limit_times(&l, "a", 256u + over);
        limit_times(&l, "/>", 1u);
        limit_end(&l, want, over != 0u ? "a name is too long" : "");
        /* what is drawn */
        LNV_REQUIRE(limit_begin(&l));
        l.limits.max_drawn = 10u;
        limit_times(&l, DOT, 9u + over);                             /* <svg> is one, too */
        limit_end(&l, want, over != 0u ? "max_drawn" : "");
        /* points */
        LNV_REQUIRE(limit_begin(&l));
        l.limits.max_points = 10u;
        limit_times(&l, "<path d='M0 0L9 0 9 9 0 9 0 5'/>", 2u);
        if (over != 0u) limit_times(&l, "<path d='M0 0L9 0 9 9 0 9 0 5'/>", 1u);
        limit_end(&l, want, over != 0u ? "max_points" : "");
        /* bytes */
        LNV_REQUIRE(limit_begin(&l));
        l.limits.max_bytes = (uint32_t)strlen(SVG "</svg>");
        limit_times(&l, " ", over);
        limit_end(&l, want, over != 0u ? "max_bytes" : "");
        /* rules */
        LNV_REQUIRE(limit_begin(&l));
        limit_times(&l, "<style>", 1u);
        limit_times(&l, ".a{fill:red}", 1024u + over);
        limit_times(&l, "</style>", 1u);
        limit_end(&l, want, over != 0u ? "too many rules" : "");
        /* the text of <style> */
        LNV_REQUIRE(limit_begin(&l));
        limit_times(&l, "<style>", 1u);
        limit_times(&l, "                ", 4096u);
        limit_times(&l, " ", over);
        limit_times(&l, "</style>", 1u);
        limit_end(&l, want, over != 0u ? "too much in <style>" : "");
    }
    /* a file cannot ask for more than four times the default */
    LNV_REQUIRE(limit_begin(&l));
    l.limits.max_elements = 0xFFFFFFFFu;
    limit_times(&l, "<g/>", 65536u);
    limit_end(&l, LNV_ERR_LIMIT_EXCEEDED, "max_elements");
}

/* What has the id a0 100 times, with <use> in <use>: 221 elements, so that max_drawn = 1000 is far away. `before`, `piece` so often,
 * `after`: more attributes of the outermost <use>, that all of them inherit. */
static void repeat_end(Limit *l, const char *before, const char *piece, uint32_t pieces, const char *after, LnvResult want, const char *about)
{
    uint32_t i, k;
    for (i = 1u; i <= 2u; ++i) {
        (void)lnv_strbuf_appendf(&l->b, "<g id='a%u'>", (unsigned)i);
        for (k = 0u; k < 10u; ++k) (void)lnv_strbuf_appendf(&l->b, "<use href='#a%u'/>", (unsigned)(i - 1u));
        limit_times(l, "</g>", 1u);
    }
    limit_times(l, "</defs><use href='#a2'", 1u);
    limit_times(l, before, 1u);
    limit_times(l, piece, pieces);
    limit_times(l, after, 1u);
    limit_times(l, "/>", 1u);
    l->limits.max_drawn = 1000u;
    limit_end(l, want, about);
}

/* Files within every limit in which something long is read again and again. What is counted is the reading: no test looks at a clock. */
static void test_repeated_reading(void)
{
    static const struct {
        const char *before, *piece, *after;
    } k_rows[] = {
        {"<rect id='a0' width='1' height='1' transform='", "translate(0)", "'/>"},
        {"<rect id='a0' width='1' height='1' paint-order='", "xxxxxxxxxxxx", "'/>"},
        {"<rect id='a0' width='1' height='1' stroke='red' stroke-dasharray='1", "            ", "2'/>"},
        {"<linearGradient id='g' gradientTransform='", "translate(0)", "'><stop/><stop offset='1'/></linearGradient><rect id='a0' width='1' height='1' fill='url(#g)'/>"},
        {"<clipPath id='c'><path d='M0 0h1v1", "            ", "z'/></clipPath><rect id='a0' width='1' height='1' clip-path='url(#c)'/>"},
        {"<clipPath id='c'><polygon points='0 0 1 0", "            ", "1 1'/></clipPath><rect id='a0' width='1' height='1' clip-path='url(#c)'/>"},
        {"<path id='s' d='M0 0h1v1", "            ", "z'/><clipPath id='c'><use href='#s'/></clipPath><rect id='a0' width='1' height='1' clip-path='url(#c)'/>"},
    }, k_inherited[] = {
        {" stroke='red' stroke-dasharray='1", "            ", "2'"},
        {" fill='url(#", "aaaaaaaaaaaa", ")'"},
    };
    static const char k_often[] = "it takes too long";
    Limit l;
    uint32_t i, k;
    for (i = 0u; i < LNV_ARRAY_COUNT(k_inherited); ++i) {
        for (k = 0u; k < 2u; ++k) {
            LNV_REQUIRE(limit_begin(&l));
            limit_times(&l, "<defs><rect id='a0' width='1' height='1'/>", 1u);
            repeat_end(&l, k_inherited[i].before, k_inherited[i].piece, k == 0u ? 3500u : 800u, k_inherited[i].after, k == 0u ? LNV_ERR_LIMIT_EXCEEDED : LNV_OK,
                       k == 0u ? k_often : "");
        }
    }
    for (i = 0u; i < LNV_ARRAY_COUNT(k_rows); ++i) {
        for (k = 0u; k < 2u; ++k) {                  /* 100 times 42000 characters, and 100 times 9600 */
            LNV_REQUIRE(limit_begin(&l));
            limit_times(&l, "<defs>", 1u);
            limit_times(&l, k_rows[i].before, 1u);
            limit_times(&l, k_rows[i].piece, k == 0u ? 3500u : 800u);
            limit_times(&l, k_rows[i].after, 1u);
            repeat_end(&l, "", "", 0u, "", k == 0u ? LNV_ERR_LIMIT_EXCEEDED : LNV_OK, k == 0u ? k_often : "");
        }
    }
    /* The outline of a shape is read once: a long one may be used often */
    LNV_REQUIRE(limit_begin(&l));
    limit_times(&l, "<defs><path id='a0' d='M0 0h1v1", 1u);
    limit_times(&l, "            ", 3500u);
    limit_times(&l, "z'/>", 1u);
    repeat_end(&l, "", "", 0u, "", LNV_OK, "");

    /* <style>: one group of declarations for many selectors, and one selector of many parts */
    for (k = 0u; k < 3u; ++k) {
        LNV_REQUIRE(limit_begin(&l));
        limit_times(&l, "<style>", 1u);
        if (k == 0u) {
            limit_times(&l, "*,", 999u);
            limit_times(&l, "*{", 1u);
            limit_times(&l, "r:1;", 10000u);
        } else {
            limit_times(&l, k == 1u ? ".a" : "g", 1u);
            limit_times(&l, ".a", 20000u);
            limit_times(&l, "{r:1", 1u);
        }
        limit_times(&l, "}</style>", 1u);
        limit_times(&l, "<g class='a'/>", k == 0u ? 100u : 10000u);
        limit_end(&l, LNV_ERR_LIMIT_EXCEEDED, "too many rules in <style>");
    }
    /* Lines close to each other in many paths: when there have been enough pairs the rest stays as it is */
    {
        LnvSvgReport report = lnv_svg_report_init();
        LNV_REQUIRE(limit_begin(&l));
        for (i = 0u; i < 20u; ++i) {
            limit_times(&l, "<path d='M0 0", 1u);
            limit_times(&l, "h9v.001h-9v.001", 1000u);
            limit_times(&l, "'/>", 1u);
        }
        limit_times(&l, "</svg>", 1u);
        LNV_CHECK_EQ_INT(load(l.ctx, lnv_strbuf_cstr(&l.b), strlen(lnv_strbuf_cstr(&l.b)), 0u, &report), LNV_OK);
        LNV_CHECK(report.left_out == LNV_SVG_LEFT_BROKEN && report.count < 20u);
        lnv_strbuf_destroy(&l.b);
        lnv_context_destroy(l.ctx);
    }
}

/* Numbers from everywhere, at every place where there can be one: what comes out is always something that lnv_drawing_create takes. */
static void test_extreme_numbers(void)
{
    static const char *const k_numbers[] = {"0", "-1", "1e-300", "-1e-45", "1048576", "1048577", "-1e10", "1e10", "3e38", "1e39", "-1e300", "1e300", "1e999", "-1e999", "1e10%"};
    static const char *const k_bodies[] = {
        "<rect x='#' y='2' width='30' height='20' stroke='red'/>",
        "<rect width='#' height='20' rx='#' stroke='red'/>",
        "<rect width='30' height='20' rx='3' ry='#' stroke='red' stroke-width='#'/>",
        "<circle cx='#' cy='20' r='9' stroke='red'/>",
        "<ellipse cx='20' cy='20' rx='#' ry='5' stroke='red'/>",
        "<line x1='#' y1='0' x2='9' y2='#' stroke='red'/>",
        "<polygon points='0,0 9,# #,9' stroke='red'/>",
        "<path d='M# 0A1 1 0 0 0 5 5L9 9z' stroke='red'/>",
        "<path d='M0 0A# 1 # 0 1 5 #L9 9z' stroke='red'/>",
        "<path d='M0 0A9 9 0 1 1 # 0L9 9z' stroke='red'/>",
        "<path d='M0 0C# 1 2 # 9 9S3 # 9 0Q# 9 0 9' stroke='red'/>",
        "<path d='M0 0l# 1h#v#z' stroke='red'/>",
        "<path d='M0 0L90 9' stroke='red' stroke-dasharray='1 2' stroke-dashoffset='#'/>",
        "<path d='M0 0L90 9' stroke='red' stroke-dasharray='1048576 1000000 1048576' stroke-dashoffset='#'/>",
        "<path d='M0 0L90 9' stroke='red' stroke-dasharray='#' stroke-dashoffset='2000000'/>",
        "<path d='M0 0L90 9L0 9' fill='none' stroke='red' stroke-miterlimit='#' stroke-opacity='#'/>",
        "<g transform='translate(#)'><rect width='30' height='20' stroke='red'/></g>",
        "<g transform='scale(#)'><rect width='30' height='20' stroke='red'/></g>",
        "<g transform='rotate(#)'><path d='M0 0L90 9L0 9' stroke='red'/></g>",
        "<g transform='scale(1e5)'><g transform='scale(#)'><path d='M0 0L90 9L0 9' stroke='red'/></g></g>",
        "<g transform='matrix(1 # # 1 0 0) skewX(#)' opacity='.5'><rect width='30' height='20'/><rect width='20' height='30'/></g>",
        "<linearGradient id='g' x1='#' x2='1'><stop offset='#' stop-color='red'/><stop offset='1'/></linearGradient><rect width='30' height='20' fill='url(#g)' stroke='url(#g)'/>",
        "<linearGradient id='g' gradientUnits='userSpaceOnUse' x1='#' x2='9' gradientTransform='scale(#)'><stop stop-color='red'/><stop offset='1'/></linearGradient><rect width='30' height='20' fill='url(#g)'/>",
        "<radialGradient id='g' r='#' fx='#'><stop stop-color='red'/><stop offset='1'/></radialGradient><rect width='30' height='20' fill='url(#g)' stroke='url(#g)'/>",
        "<radialGradient id='g' gradientUnits='userSpaceOnUse' cx='#' cy='1' r='9' gradientTransform='matrix(1 0 # 1 0 #)'><stop stop-color='red'/><stop offset='1'/></radialGradient><rect width='30' height='20' fill='url(#g)'/>",
        "<clipPath id='c'><rect x='#' width='9' height='9'/><circle r='#'/></clipPath><rect width='30' height='20' clip-path='url(#c)'/>",
        "<mask id='m' x='#' width='#'><rect width='9' height='9' fill='#fff'/></mask><rect width='30' height='20' mask='url(#m)'/>",
        "<symbol id='s' viewBox='0 0 # 9'><rect width='9' height='9'/></symbol><use href='#s' x='#' width='#' height='9'/>",
        "<svg x='#' width='#' height='9' viewBox='# 0 9 9'><rect width='9' height='9' stroke='red'/></svg>",
    };
    LnvContext *ctx = NULL;
    uint32_t i, k, drawn = 0u;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    for (i = 0u; i < LNV_ARRAY_COUNT(k_bodies); ++i) {
        for (k = 0u; k < LNV_ARRAY_COUNT(k_numbers); ++k) {
            LnvSvgDesc desc = lnv_svg_desc_default();
            LnvSvgReport report = lnv_svg_report_init();
            LnvDrawing *drawing = NULL;
            const char *s;
            LnvStrBuf b;
            LnvResult r;
            lnv_strbuf_init(&b, lnv_context_allocator(ctx));
            (void)lnv_strbuf_append_cstr(&b, SVG);
            for (s = k_bodies[i]; *s != '\0'; ++s) {
                const bool name = s[0] == '#' && ((s[1] >= 'a' && s[1] <= 'z') || s[1] == 'f');      /* #g, #fff */
                if (*s == '#' && !name) (void)lnv_strbuf_append_cstr(&b, k_numbers[k]);
                else (void)lnv_strbuf_append_char(&b, *s);
            }
            (void)lnv_strbuf_append_cstr(&b, "</svg>");
            desc.data = lnv_strbuf_cstr(&b);
            desc.data_size = strlen(lnv_strbuf_cstr(&b));
            r = lnv_svg_load(ctx, &desc, &drawing, &report);     /* reads it, and gives the result to lnv_drawing_create */
            if (r != LNV_OK) lnv_test_failf(__FILE__, __LINE__, "%s\n  %s: %s", lnv_strbuf_cstr(&b), lnv_result_name(r), lnv_context_last_error(ctx));
            else drawn++;
            lnv_drawing_release(drawing);
            lnv_strbuf_destroy(&b);
        }
    }
    LNV_CHECK_EQ_INT(drawn, LNV_ARRAY_COUNT(k_bodies) * LNV_ARRAY_COUNT(k_numbers));
    lnv_context_destroy(ctx);
}

/* Small files that would become very much. */
static void test_bombs(void)
{
    Limit l;
    uint32_t i, k;
    /* ten in ten in ten ... */
    LNV_REQUIRE(limit_begin(&l));
    limit_times(&l, "<defs><rect id='a0' width='1' height='1'/>", 1u);
    for (i = 1u; i <= 10u; ++i) {
        (void)lnv_strbuf_appendf(&l.b, "<g id='a%u'>", (unsigned)i);
        for (k = 0u; k < 10u; ++k) (void)lnv_strbuf_appendf(&l.b, "<use href='#a%u'/>", (unsigned)(i - 1u));
        limit_times(&l, "</g>", 1u);
    }
    limit_times(&l, "</defs><use href='#a10'/>", 1u);
    limit_end(&l, LNV_ERR_LIMIT_EXCEEDED, "max_drawn");
    /* a large path often */
    LNV_REQUIRE(limit_begin(&l));
    limit_times(&l, "<path id='p' d='M0 0", 1u);
    limit_times(&l, " 9 9 0 5", 10000u);
    limit_times(&l, "' fill='none' stroke='red'/>", 1u);
    limit_times(&l, "<use href='#p'/>", 200u);
    limit_end(&l, LNV_ERR_LIMIT_EXCEEDED, "too many points to draw");
    /* 16 uses in each other, and one more */
    for (k = 16u; k <= 17u; ++k) {
        LnvSvgReport report = lnv_svg_report_init();
        LNV_REQUIRE(limit_begin(&l));
        limit_times(&l, "<defs><rect id='a0' width='1' height='1'/>", 1u);
        for (i = 1u; i < k; ++i) (void)lnv_strbuf_appendf(&l.b, "<use id='a%u' href='#a%u'/>", (unsigned)i, (unsigned)(i - 1u));
        (void)lnv_strbuf_appendf(&l.b, "</defs><use href='#a%u'/></svg>", (unsigned)(k - 1u));
        LNV_CHECK_OK(load(l.ctx, lnv_strbuf_cstr(&l.b), strlen(lnv_strbuf_cstr(&l.b)), 0u, &report));
        LNV_CHECK_EQ_INT(report.left_out, k == 16u ? 0u : LNV_SVG_LEFT_BROKEN);
        lnv_strbuf_destroy(&l.b);
        lnv_context_destroy(l.ctx);
    }
    /* lines that cross 200000 times: to find out what they cover takes seconds. They stay as they are. */
    {
        LnvSvgReport report = lnv_svg_report_init();
        uint32_t seed = 5u;
        LNV_REQUIRE(limit_begin(&l));
        limit_times(&l, "<path d='M0 0", 1u);
        for (i = 0u; i < 1000u; ++i) {
            seed = seed * 1664525u + 1013904223u;
            (void)lnv_strbuf_appendf(&l.b, "L%u %u", (unsigned)(seed >> 25), (unsigned)(seed >> 16 & 127u));
        }
        limit_times(&l, "'/></svg>", 1u);
        LNV_CHECK_OK(load(l.ctx, lnv_strbuf_cstr(&l.b), strlen(lnv_strbuf_cstr(&l.b)), 0u, &report));
        LNV_CHECK_EQ_INT(report.left_out, LNV_SVG_LEFT_BROKEN);
        lnv_strbuf_destroy(&l.b);
        lnv_context_destroy(l.ctx);
    }
    /* entities in entities: nobody reads them */
    LNV_REQUIRE(limit_begin(&l));
    lnv_strbuf_clear(&l.b);
    limit_times(&l, "<!DOCTYPE svg [", 1u);
    for (i = 0u; i < 10000u; ++i) (void)lnv_strbuf_appendf(&l.b, "<!ENTITY a%u '&a%u;&a%u;'>", (unsigned)(i + 1u), (unsigned)i, (unsigned)i);
    limit_times(&l, "]>" SVG "<desc>&a10000;</desc>", 1u);
    limit_end(&l, LNV_OK, "");
    /* gradients that lead to each other, eight of them, and one more */
    for (k = 8u; k <= 9u; ++k) {
        LnvSvgReport report = lnv_svg_report_init();
        LNV_REQUIRE(limit_begin(&l));
        limit_times(&l, "<rect width='9' height='9' fill='url(#g0)'/>", 1u);
        for (i = 0u; i < k; ++i) (void)lnv_strbuf_appendf(&l.b, "<linearGradient id='g%u' href='#g%u'/>", (unsigned)i, (unsigned)(i + 1u));
        (void)lnv_strbuf_appendf(&l.b, "<linearGradient id='g%u'><stop/></linearGradient></svg>", (unsigned)k);
        LNV_CHECK_OK(load(l.ctx, lnv_strbuf_cstr(&l.b), strlen(lnv_strbuf_cstr(&l.b)), 0u, &report));
        LNV_CHECK_EQ_INT(report.left_out, k == 8u ? 0u : LNV_SVG_LEFT_BROKEN);
        lnv_strbuf_destroy(&l.b);
        lnv_context_destroy(l.ctx);
    }
}

LNV_TEST_SUITE(svg_files) = {
    {"ext.svg.xml", test_xml},
    {"ext.svg.xml_errors", test_xml_errors},
    {"ext.svg.truncated", test_truncated},
    {"ext.svg.out_of_memory", test_out_of_memory},
    {"ext.svg.detect", test_detect},
    {"ext.svg.left_out", test_left_out},
    {"ext.svg.report", test_report},
    {"ext.svg.limits", test_limits},
    {"ext.svg.bombs", test_bombs},
    {"ext.svg.repeated_reading", test_repeated_reading},
    {"ext.svg.extreme_numbers", test_extreme_numbers},
};
LNV_TEST_SUITE_COUNT(svg_files);
