/*
 * Lunivect tests - Ext::Svg: gradients, clips, masks, opacities, and paths that cross themselves (RFC-0056 §3.3).
 * SPDX-License-Identifier: MIT
 */
#include "svg_test.h"

#include <stdio.h>
#include <string.h>

#define STOPS "<stop stop-color='red'/><stop offset='1' stop-color='blue'/>"
#define ENDS ", 0 #ff0000, 1 #0000ff )\n"

static void test_linear(void)
{
    static const SvgRow rows[] = {                              /* attributes of the gradient; what fills a rectangle at 10 20, 40 x 20 */
        {"", "linear( 10 20 50 20" ENDS, 0u},
        {"x2='0' y2='1'", "linear( 10 20 10 40" ENDS, 0u},
        {"x1='25%' x2='75%'", "linear( 20 20 40 20" ENDS, 0u},
        {"x2='1' y2='1'", "linear( 10 20 26 52" ENDS, 0u},      /* the lines of one color go from corner to corner */
        {"gradientUnits='userSpaceOnUse' x1='1' y1='2' x2='3' y2='4'", "linear( 1 2 3 4" ENDS, 0u},
        {"gradientUnits='userSpaceOnUse'", "linear( 0 0 200 0" ENDS, 0u},
        {"gradientUnits='userSpaceOnUse' x1='10%' y1='10%' x2='20%' y2='50%'", "linear( 20 10 40 50" ENDS, 0u},
        {"gradientUnits='userSpaceOnUse' x1='1' y1='2' x2='3' y2='2' gradientTransform='translate(5) scale(2)'", "linear( 7 4 11 4" ENDS, 0u},
        {"gradientUnits='userSpaceOnUse' x1='0' y1='0' x2='10' y2='0' gradientTransform='skewX(45)'", "linear( 0 0 5 -5" ENDS, 0u},
        {"spreadMethod='repeat'", "linear( 10 20 50 20 repeat" ENDS, 0u},
        {"spreadMethod='reflect'", "linear( 10 20 50 20 reflect" ENDS, 0u},
        {"spreadMethod='often'", "linear( 10 20 50 20" ENDS, LNV_SVG_LEFT_STYLE},
        {"x1='1' x2='1'", "#0000ff\n", 0u},                     /* the last color */
        {"gradientTransform='scale(0)'", "#0000ff\n", 0u},
        {"x1='a'", "linear( 10 20 50 20" ENDS, LNV_SVG_LEFT_STYLE},
        {"href='#h'", "linear( 10 20 50 20" ENDS, 0u},          /* has stops of its own */
        {"xlink:href='#h' x2='.5'", "linear( 10 20 30 20" ENDS, 0u},
        {"href='#nothing'", "linear( 10 20 50 20" ENDS, LNV_SVG_LEFT_BROKEN},
        {"href='#g'", "linear( 10 20 50 20" ENDS, LNV_SVG_LEFT_BROKEN},
    };
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(rows); ++i) {
        char body[1024], want[256];
        SvgRow row = rows[i];
        (void)snprintf(body, sizeof(body),
                       "<rect x='10' y='20' width='40' height='20' fill='url(#g)'/><linearGradient id='g' %s>" STOPS "</linearGradient><linearGradient id='h'/>", rows[i].body);
        (void)snprintf(want, sizeof(want), "rect 10 20 40 20 %s", rows[i].text);
        row.body = body;
        row.text = want;
        svg_rows(&row, 1u);
    }
}

static void test_radial(void)
{
    static const SvgRow rows[] = {                              /* the same rectangle */
        {"gradientUnits='userSpaceOnUse' cx='30' cy='30' r='10'", "radial( 30 30 10 1 0 0 1 0 0" ENDS, 0u},
        {"gradientUnits='userSpaceOnUse' cx='30' cy='30' r='10' gradientTransform='translate(1 2) rotate(30) scale(2)'",
         "radial( 22.9615 83.9615 20 1 0 0 1 0 0" ENDS, 0u},    /* it stays a circle */
        {"gradientUnits='userSpaceOnUse' cx='1' cy='2' r='10' gradientTransform='scale(2 3)'", "radial( 0 0 1 20 0 0 30 2 6" ENDS, 0u},
        {"", "radial( 0 0 1 20 0 0 10 30 30" ENDS, 0u},
        {"r='0'", "#0000ff\n", 0u},
        {"fx='.5' fy='50%'", "radial( 0 0 1 20 0 0 10 30 30" ENDS, 0u},
        {"fx='.2'", "radial( 0 0 1 20 0 0 10 30 30" ENDS, LNV_SVG_LEFT_GRADIENT},
        {"gradientUnits='userSpaceOnUse' cx='1e6' cy='0' r='10' gradientTransform='scale(9)'", NULL, LNV_SVG_LEFT_BROKEN},
    };
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(rows); ++i) {
        char body[1024], want[256];
        SvgRow row = rows[i];
        (void)snprintf(body, sizeof(body), "<rect x='10' y='20' width='40' height='20' fill='url(#g)'/><radialGradient id='g' %s>" STOPS "</radialGradient>", rows[i].body);
        (void)snprintf(want, sizeof(want), rows[i].text != NULL ? "rect 10 20 40 20 %s" : "%s", rows[i].text != NULL ? rows[i].text : "");
        row.body = body;
        row.text = want;
        svg_rows(&row, 1u);
    }
}

static void test_stops(void)
{
    static const SvgRow rows[] = {
        {"", NULL, 0u},                                         /* no stops: nothing */
        {"<stop offset='.5' stop-color='red'/>", "#ff0000", 0u},
        {"<stop offset='20%' stop-color='red'/><stop offset='.8'/>", "linear( 0 0 10 0, 0.2 #ff0000, 0.8 #000000 )", 0u},
        {"<stop offset='.6' stop-color='red'/><stop offset='.4'/>", "linear( 0 0 10 0, 0.6 #ff0000, 0.6 #000000 )", 0u},     /* never back */
        {"<stop offset='-1' stop-color='red'/><stop offset='7'/>", "linear( 0 0 10 0, 0 #ff0000, 1 #000000 )", 0u},
        {"<stop stop-color='red' stop-opacity='.5'/><stop offset='1' stop-color='#ff000000'/>", "linear( 0 0 10 0, 0 #ff0000/128, 1 #ff0000/0 )", 0u},
        {"<stop stop-color='red'/><stop offset='1' stop-color='#0000ff00'/>",                                                  /* both change */
         "linear( 0 0 10 0, 0 #ff0000, 0.25 #bf0040/191, 0.5 #800080/128, 0.75 #4000bf/64, 1 #0000ff/0 )", 0u},
        {"<stop stop-color='currentColor'/><stop offset='1' stop-color='currentColor' stop-opacity='0'/>", "linear( 0 0 10 0, 0 current, 1 current/0 )", 0u},
        {"<stop style='stop-color:red'/><stop offset='1' class='b'/><style>.b{stop-color:blue}</style>", "linear( 0 0 10 0, 0 #ff0000, 1 #0000ff )", 0u},
        {"<stop stop-color='nonsense'/><stop offset='x' stop-color='red'/>", "linear( 0 0 10 0, 0 #000000, 0 #ff0000 )", LNV_SVG_LEFT_STYLE},
    };
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(rows); ++i) {
        char body[1024], want[256];
        SvgRow row = rows[i];
        (void)snprintf(body, sizeof(body), "<rect width='10' height='20' fill='url(#g)'/><linearGradient id='g'>%s</linearGradient>", rows[i].body);
        (void)snprintf(want, sizeof(want), rows[i].text != NULL ? "rect 0 0 10 20 %s\n" : "%s", rows[i].text != NULL ? rows[i].text : "");
        row.body = body;
        row.text = want;
        svg_rows(&row, 1u);
    }
    {
        static const SvgRow more[] = {
            {"<linearGradient id='h'>" STOPS "</linearGradient><linearGradient id='g' href='#h' x2='.5'/><rect width='10' height='20' fill='url(#g)'/>",
             "rect 0 0 10 20 linear( 0 0 5 0" ENDS, 0u},
            {"<radialGradient id='h' r='99' x1='.5'>" STOPS "</radialGradient><linearGradient id='g' href='#h'/><rect width='10' height='20' fill='url(#g)'/>",
             "rect 0 0 10 20 linear( 5 0 10 0" ENDS, 0u},       /* what a <radialGradient> has no use for is inherited all the same */
            {"<linearGradient id='g'>" STOPS "</linearGradient><path d='M0 5h10' stroke='url(#g)'/>", "", 0u},                 /* a box without height */
            {"<linearGradient id='g'>" STOPS "</linearGradient><path d='M0 0h10v10' fill='none' stroke='url(#g) lime' opacity='.5'/>",
             "layer 0 0 12 12 0.5\nstroke M0,0 L10,0 L10,10 | 1 butt miter 4 linear( 0 0 10 0" ENDS "pop\n", 0u},
            {"<pattern id='g'/><rect width='1' height='1' fill='url(#g) lime'/><rect width='2' height='1' fill='url(#g)'/>", "rect 0 0 1 1 #00ff00\n", LNV_SVG_LEFT_PATTERN},
            {"<g id='g'/><rect width='1' height='1' fill='url(#g) lime'/>", "rect 0 0 1 1 #00ff00\n", LNV_SVG_LEFT_BROKEN},
            {"<rect width='1' height='1' fill='url(a.svg#g) lime'/>", "rect 0 0 1 1 #00ff00\n", LNV_SVG_LEFT_EXTERNAL},
            {"<rect width='1' height='1' fill='url(&quot;#g&quot;)'/><linearGradient id='g'><stop/></linearGradient>", "rect 0 0 1 1 #000000\n", 0u},
        };
        svg_rows(more, LNV_ARRAY_COUNT(more));
    }
    {   /* 17 of them: the one in the middle of a straight stretch goes */
        char body[4096], want[1024];
        LnvStrBuf b, t;
        LnvContext *ctx = NULL;
        SvgRow row;
        int k;
        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        lnv_strbuf_init(&b, lnv_context_allocator(ctx));
        lnv_strbuf_init(&t, lnv_context_allocator(ctx));
        for (k = 0; k <= 16; ++k) {
            const char *color = k == 7 ? "#7f7f7f" : k % 2 == 0 ? "#000000" : "#ffffff";
            if (k == 6) color = "#000000";
            if (k == 8) color = "#fefefe";
            if (k == 9) color = "#000000";
            if (k > 9) color = k % 2 == 0 ? "#ffffff" : "#000000";
            (void)lnv_strbuf_appendf(&b, "<stop offset='%g' stop-color='%s'/>", (double)k / 16.0, color);
            if (k != 7) (void)lnv_strbuf_appendf(&t, ", %g %s", (double)(int)((double)k * 625.0 + 0.5) / 10000.0, color);
        }
        (void)snprintf(body, sizeof(body), "<rect width='16' height='20' fill='url(#g)'/><linearGradient id='g'>%s</linearGradient>", lnv_strbuf_cstr(&b));
        (void)snprintf(want, sizeof(want), "rect 0 0 16 20 linear( 0 0 16 0%s )\n", lnv_strbuf_cstr(&t));
        row.body = body;
        row.text = want;
        row.left = LNV_SVG_LEFT_GRADIENT;
        svg_rows(&row, 1u);
        lnv_strbuf_destroy(&b);
        lnv_strbuf_destroy(&t);
        lnv_context_destroy(ctx);
    }
}

static void test_opacity(void)
{
    static const SvgRow rows[] = {
        {"<rect width='9' height='9' opacity='.5'/>", "rect 0 0 9 9 #000000/128\n", 0u},
        {"<rect width='9' height='9' opacity='0'/>", "", 0u},
        {"<rect width='9' height='9' opacity='7'/>", "rect 0 0 9 9 #000000\n", 0u},
        {"<rect width='9' height='9' opacity='50%' fill='#ff000080'/>", "rect 0 0 9 9 #ff0000/64\n", 0u},
        /* a fill and a stroke: one lies on the other */
        {"<rect width='8' height='8' opacity='.5' stroke='red'/>",
         "layer 0 0 8.7071 8.7071 0.5\nrect 0 0 8 8 #000000\nstroke M0,0 L8,0 L8,8 L0,8 Z | 1 butt miter 4 #ff0000\npop\n", 0u},
        /* apart from each other: each by itself; together: a layer */
        {"<g opacity='.5'><rect width='9' height='9'/><rect x='10' width='9' height='9'/></g>", "rect 0 0 9 9 #000000/128\nrect 10 0 9 9 #000000/128\n", 0u},
        {"<g opacity='.5'><rect width='9' height='9'/><rect x='8' width='9' height='9'/></g>", "layer 0 0 17 9 0.5\nrect 0 0 9 9 #000000\nrect 8 0 9 9 #000000\npop\n", 0u},
        {"<g opacity='.5'><rect width='9' height='9'/><rect x='9' width='9' height='9'/></g>", "layer 0 0 18 9 0.5\nrect 0 0 9 9 #000000\nrect 9 0 9 9 #000000\npop\n", 0u},
        {"<g opacity='.5'><g opacity='.5'><rect width='9' height='9'/></g></g>", "rect 0 0 9 9 #000000/64\n", 0u},
        {"<g opacity='.5'><g opacity='.5'><rect width='9' height='9'/><rect x='8' width='9' height='9'/></g></g>",
         "layer 0 0 17 9 0.25\nrect 0 0 9 9 #000000\nrect 8 0 9 9 #000000\npop\n", 0u},
        {"<g opacity='.5'><rect width='9' height='9' opacity='.5'/><rect x='8' width='9' height='9'/></g>", "layer 0 0 17 9 0.5\nrect 0 0 9 9 #000000/128\nrect 8 0 9 9 #000000\npop\n", 0u},
        {"<g opacity='.5'/>", "", 0u},
        /* a stroke that can lie on itself */
        {"<path d='M0 0 9 0 9 9' fill='none' stroke='red' stroke-opacity='.5'/>", "layer 0 0 11 11 0.5\nstroke M0,0 L9,0 L9,9 | 1 butt miter 4 #ff0000\npop\n", 0u},
    };
    svg_rows(rows, LNV_ARRAY_COUNT(rows));
}

static void test_clips(void)
{
#define UNDER "<rect width='50' height='50'/>"
    static const SvgRow rows[] = {
        {"<clipPath id='c'><rect x='10' y='10' width='20' height='20'/></clipPath><g clip-path='url(#c)'>" UNDER "</g>", "clip-rect 10 10 20 20\nrect 0 0 50 50 #000000\npop\n", 0u},
        {"<clipPath id='c'><rect width='60' height='60'/></clipPath><g clip-path='url(#c)'>" UNDER "</g>", "rect 0 0 50 50 #000000\n", 0u},      /* cuts nothing */
        {"<clipPath id='c'><rect x='60' width='60' height='60'/></clipPath><g clip-path='url(#c)'>" UNDER "</g>", "", 0u},
        {"<clipPath id='c'/><g clip-path='url(#c)'>" UNDER "</g>", "", 0u},
        {"<g clip-path='url(#c)'>" UNDER "</g>", "rect 0 0 50 50 #000000\n", LNV_SVG_LEFT_BROKEN},
        {"<g clip-path='none'>" UNDER "</g>", "rect 0 0 50 50 #000000\n", 0u},
        {"<clipPath id='c'><path d='M10 10h20v20z'/></clipPath><g clip-path='url(#c)'>" UNDER "</g>", "clip-path M10,10 L30,10 L30,30 Z\nrect 0 0 50 50 #000000\npop\n", 0u},
        {"<clipPath id='c'><path d='M10 10h20v20z' clip-rule='evenodd' fill-rule='nonzero'/></clipPath><g clip-path='url(#c)'>" UNDER "</g>",
         "clip-path M10,10 L30,10 L30,30 Z evenodd\nrect 0 0 50 50 #000000\npop\n", 0u},
        {"<clipPath id='c' transform='translate(5)'><rect x='10' y='10' width='20' height='20' transform='scale(.5)'/></clipPath><g transform='translate(1 1)' clip-path='url(#c)'>" UNDER "</g>",
         "clip-rect 11 6 10 10\ntransform 1 0 0 1 1 1\nrect 0 0 50 50 #000000\npop\npop\n", 0u},
        {"<clipPath id='c' clipPathUnits='objectBoundingBox'><rect width='.5' height='.5'/></clipPath><rect x='10' y='10' width='40' height='20' clip-path='url(#c)'/>",
         "clip-rect 10 10 20 10\nrect 10 10 40 20 #000000\npop\n", 0u},
        /* two that are apart are one path; two that overlap, or have other rules, are drawn */
        {"<clipPath id='c'><path d='M10 10h9v9z'/><path d='M30 10h9v9z'/></clipPath><g clip-path='url(#c)'>" UNDER "</g>",
         "clip-path M10,10 L19,10 L19,19 Z M30,10 L39,10 L39,19 Z\nrect 0 0 50 50 #000000\npop\n", 0u},
        {"<clipPath id='c'><rect x='10' y='10' width='9' height='9'/><rect x='15' y='10' width='9' height='9'/></clipPath><g clip-path='url(#c)'>" UNDER "</g>",
         "masked 0 0 50 50\nrect 0 0 50 50 #000000\nmask alpha\nrect 10 10 9 9 #ffffff\nrect 15 10 9 9 #ffffff\npop\n", 0u},
        /* what is in a clip has no color, no stroke and no opacity */
        {"<clipPath id='c'><rect x='10' y='10' width='9' height='9' fill='none' stroke='red' opacity='.1'/></clipPath><g clip-path='url(#c)'>" UNDER "</g>",
         "clip-rect 10 10 9 9\nrect 0 0 50 50 #000000\npop\n", 0u},
        {"<clipPath id='c'><rect x='10' y='10' width='9' height='9' visibility='hidden'/></clipPath><g clip-path='url(#c)'>" UNDER "</g>", "", 0u},
        {"<rect id='r' x='10' y='10' width='9' height='9' display='inline'/><clipPath id='c'><use href='#r' x='1'/></clipPath><g clip-path='url(#c)'>" UNDER "</g>",
         "rect 10 10 9 9 #000000\nclip-rect 11 10 9 9\nrect 0 0 50 50 #000000\npop\n", 0u},
        {"<clipPath id='c'><g><rect width='9' height='9'/></g></clipPath><g clip-path='url(#c)'>" UNDER "</g>", "", 0u},      /* not allowed there */
        /* a clip that is clipped */
        {"<clipPath id='c' clip-path='url(#d)'><rect x='10' y='10' width='20' height='20'/></clipPath><clipPath id='d'><rect x='20' y='20' width='20' height='20'/></clipPath><g clip-path='url(#c)'>" UNDER "</g>",
         "clip-rect 10 10 20 20\nclip-rect 20 20 20 20\nrect 0 0 50 50 #000000\npop\npop\n", 0u},
        {"<clipPath id='c' clip-path='url(#c)'><rect x='10' y='10' width='20' height='20'/></clipPath><g clip-path='url(#c)'>" UNDER "</g>",
         "clip-rect 10 10 20 20\nrect 0 0 50 50 #000000\npop\n", LNV_SVG_LEFT_BROKEN},
        {"<clipPath id='c'><rect x='10' y='10' width='20' height='20' transform='rotate(45 20 20)'/></clipPath><g clip-path='url(#c)'>" UNDER "</g>",
         "clip-path M20,5.8579 L34.1421,20 L20,34.1421 L5.8579,20 Z\nrect 0 0 50 50 #000000\npop\n", 0u},
    };
    svg_rows(rows, LNV_ARRAY_COUNT(rows));
}

static void test_masks(void)
{
    static const SvgRow rows[] = {
        {"<mask id='m'><rect width='20' height='20' fill='#fff'/></mask><g mask='url(#m)'>" UNDER "</g>",
         "masked 0 0 50 50\nrect 0 0 50 50 #000000\nmask bright\nrect 0 0 20 20 #ffffff\npop\n", 0u},
        {"<mask id='m' mask-type='alpha'><rect width='20' height='20'/></mask><g mask='url(#m)'>" UNDER "</g>",
         "masked 0 0 50 50\nrect 0 0 50 50 #000000\nmask alpha\nrect 0 0 20 20 #000000\npop\n", 0u},
        {"<mask id='m' style='mask-type:alpha'><rect width='20' height='20'/></mask><g mask='url(#m)'>" UNDER "</g>",
         "masked 0 0 50 50\nrect 0 0 50 50 #000000\nmask alpha\nrect 0 0 20 20 #000000\npop\n", 0u},
        /* its region: 10 percent more on each side, or what it says */
        {"<mask id='m' width='.5' height='.5' x='0' y='0'><rect width='99' height='99' fill='#fff'/></mask><g mask='url(#m)'>" UNDER "</g>",
         "clip-rect 0 0 25 25\nmasked 0 0 25 25\nrect 0 0 50 50 #000000\nmask bright\nrect 0 0 99 99 #ffffff\npop\npop\n", 0u},
        {"<mask id='m' maskUnits='userSpaceOnUse' width='20' height='30' x='5' y='6'><rect width='99' height='99' fill='#fff'/></mask><g mask='url(#m)'>" UNDER "</g>",
         "clip-rect 5 6 20 30\nmasked 5 6 20 30\nrect 0 0 50 50 #000000\nmask bright\nrect 0 0 99 99 #ffffff\npop\npop\n", 0u},
        {"<mask id='m' maskContentUnits='objectBoundingBox'><path d='M0 0h1v1z' fill='#fff'/></mask><rect x='10' y='10' width='40' height='20' mask='url(#m)'/>",
         "masked 10 10 40 20\nrect 10 10 40 20 #000000\nmask bright\ntransform 40 0 0 20 10 10\nfill M0,0 L1,0 L1,1 Z #ffffff\npop\npop\n", 0u},
        {"<mask id='m'><rect width='99' height='99' fill='#fff'/></mask><rect x='10' y='10' width='40' height='20' stroke='red' stroke-width='20' mask='url(#m)'/>",
         "clip-rect 6 8 48 24\nmasked 6 8 48 24\nrect 10 10 40 20 #000000\nstroke M10,10 L50,10 L50,30 L10,30 Z | 20 butt miter 4 #ff0000\nmask bright\nrect 0 0 99 99 #ffffff\npop\npop\n", 0u},
        {"<mask id='m'/><g mask='url(#m)'>" UNDER "</g>", "", 0u},
        {"<g mask='url(#m)'>" UNDER "</g>", "", LNV_SVG_LEFT_BROKEN},
        {"<g mask='none'>" UNDER "</g>", "rect 0 0 50 50 #000000\n", 0u},
        {"<mask id='m'><rect width='20' height='20' fill='#fff' mask='url(#m)'/></mask><g mask='url(#m)'>" UNDER "</g>", "", LNV_SVG_LEFT_BROKEN},
        /* the mask uses what is masked: not a circle */
        {"<defs><path id='p' d='M0 0h9v9z'/></defs><mask id='m' fill='#fff'><use href='#p'/></mask><use href='#p' mask='url(#m)'/>",
         "masked 0 0 9 9\nfill M0,0 L9,0 L9,9 Z #000000\nmask bright\nfill M0,0 L9,0 L9,9 Z #ffffff\npop\n", 0u},
        /* all of them at one element: clip, mask, opacity, from the outside in */
        {"<clipPath id='c'><rect x='10' y='10' width='20' height='20'/></clipPath><mask id='m'><rect width='20' height='20' fill='#fff'/></mask>"
         "<g clip-path='url(#c)' mask='url(#m)' opacity='.5'>" UNDER "</g>",
         "clip-rect 10 10 20 20\nmasked 10 10 20 20\nrect 0 0 50 50 #000000/128\nmask bright\nrect 0 0 20 20 #ffffff\npop\npop\n", 0u},
    };
    svg_rows(rows, LNV_ARRAY_COUNT(rows));
}

/* Seven layers in each other: the drawing may have six (RFC-0056 §2.1). */
static void test_deep_groups(void)
{
#define G7 "<g opacity='.5'>" UNDER
#define E7 "</g>"
    char body[2048];
    LnvContext *ctx = NULL;
    LnvSvgDesc desc = lnv_svg_desc_default();
    LnvSvgReport report = lnv_svg_report_init();
    LnvStrBuf got;
    uint8_t *data = NULL;
    size_t n = 0u, layers = 0u, i;
    const char *s;
    (void)snprintf(body, sizeof(body), "<svg xmlns='http://www.w3.org/2000/svg' width='200' height='100'>%s%s</svg>",
                   G7 G7 G7 G7 G7 G7 G7 "<rect width='9' height='9'/>", E7 E7 E7 E7 E7 E7 E7);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    lnv_strbuf_init(&got, lnv_context_allocator(ctx));
    desc.data = body;
    desc.data_size = strlen(body);
    LNV_CHECK_OK(lnv_svg_compile(ctx, &desc, &data, &n, &report));
    LNV_CHECK_EQ_INT(report.left_out, LNV_SVG_LEFT_BLEND);
    if (data != NULL) lnvd_text(data, false, &got);
    for (s = lnv_strbuf_cstr(&got); (s = strstr(s, "layer")) != NULL; ++s) ++layers;
    LNV_CHECK_EQ_INT(layers, 6);
    lnv_free(lnv_context_allocator(ctx), data, n, 4u);
    lnv_strbuf_destroy(&got);

    /* Six masks in each other are too many layers, seven outlines as well, and forty rectangles too many open commands. */
    for (i = 0u; i < 3u; ++i) {
        const size_t count = i == 0u ? 6u : i == 1u ? 7u : 40u;
        size_t k;
        LnvStrBuf file;
        lnv_strbuf_init(&file, lnv_context_allocator(ctx));
        LNV_CHECK_OK(lnv_strbuf_append_cstr(&file, "<svg xmlns='http://www.w3.org/2000/svg' width='200' height='100'>"));
        for (k = 0u; k < count; ++k) {
            LNV_CHECK_OK(i == 0u   ? lnv_strbuf_appendf(&file, "<mask id='m%u'><circle cx='9' cy='9' r='%u' fill='#fff'/></mask><g mask='url(#m%u)'>", (unsigned)k, 60u + (unsigned)k, (unsigned)k)
                         : i == 1u ? lnv_strbuf_appendf(&file, "<clipPath id='m%u'><circle cx='9' cy='9' r='%u'/></clipPath><g clip-path='url(#m%u)'>", (unsigned)k, 9u + (unsigned)k, (unsigned)k)
                                   : lnv_strbuf_appendf(&file, "<clipPath id='m%u'><rect width='%u' height='9'/></clipPath><g clip-path='url(#m%u)'>", (unsigned)k, 9u + (unsigned)k, (unsigned)k));
        }
        LNV_CHECK_OK(lnv_strbuf_append_cstr(&file, UNDER));
        for (k = 0u; k < count; ++k) LNV_CHECK_OK(lnv_strbuf_append_cstr(&file, "</g>"));
        LNV_CHECK_OK(lnv_strbuf_append_cstr(&file, "</svg>"));
        desc.data = lnv_strbuf_cstr(&file);
        desc.data_size = strlen(lnv_strbuf_cstr(&file));
        LNV_CHECK_OK(lnv_svg_compile(ctx, &desc, &data, &n, &report));
        LNV_CHECK_EQ_INT(report.left_out, LNV_SVG_LEFT_BLEND);
        lnv_free(lnv_context_allocator(ctx), data, n, 4u);
        lnv_strbuf_destroy(&file);
    }

    /* 64 elements in each other at most: 40 transforms and clips fit, because only one transform is open at a time */
    body[0] = '\0';
    (void)snprintf(body, sizeof(body), "<svg xmlns='http://www.w3.org/2000/svg' width='200' height='100'>");
    for (i = 0u; i < 40u; ++i) (void)snprintf(body + strlen(body), sizeof(body) - strlen(body), "<g transform='translate(1)'>");
    (void)snprintf(body + strlen(body), sizeof(body) - strlen(body), "<circle cx='9' cy='9' r='5'/>");
    for (i = 0u; i < 40u; ++i) (void)snprintf(body + strlen(body), sizeof(body) - strlen(body), "</g>");
    (void)snprintf(body + strlen(body), sizeof(body) - strlen(body), "</svg>");
    svg_file(body, false, "transform 1 0 0 1 40 0\nellipse 4 4 10 10 #000000\npop\n", 0u);
    lnv_context_destroy(ctx);
}

static void test_crossing_paths(void)
{
    static const SvgRow rows[] = {
        /* it stays as it is: curves, holes in either direction, outlines side by side */
        {"<path d='M0 0h20v20h-20zM5 5h10v10h-10z'/>", "fill M0,0 L20,0 L20,20 L0,20 Z M5,5 L15,5 L15,15 L5,15 Z #000000\n", 0u},
        {"<path d='M0 0h20v20h-20zM5 5v10h10v-10z'/>", "fill M0,0 L20,0 L20,20 L0,20 Z M5,5 L5,15 L15,15 L15,5 Z #000000\n", 0u},
        {"<path d='M0 0Q9 0 9 9zM20 0Q29 0 29 9z'/>", "fill M0,0 Q9,0 9,9 Z M20,0 Q29,0 29,9 Z #000000\n", 0u},
        /* a bow tie: two triangles; an outline far from it keeps its curve */
        {"<path d='M0 0L10 10V0L0 10zM20 0Q29 0 29 9z'/>", "fill M0,0 L5,5 L0,10 Z M10,0 L10,10 L5,5 Z M20,0 Q29,0 29,9 Z #000000\n", 0u},
        /* two squares that overlap: one outline, or two with a hole between them */
        {"<path d='M0 0h10v10h-10zM5 5h10v10h-10z'/>", "fill M0,0 L10,0 L10,5 L15,5 L15,15 L5,15 L5,10 L0,10 Z #000000\n", 0u},
        /* the same square twice: once, or nothing */
        {"<path d='M0 0h10v10h-10zM0 0h10v10h-10z'/>", "fill M0,0 L10,0 L10,10 L0,10 Z #000000\n", 0u},
        {"<path fill-rule='evenodd' d='M0 0h10v10h-10zM0 0h10v10h-10z'/>", "", 0u},
        /* two at a corner, a little into each other: no neck between them; along a side they are one */
        {"<path d='M0 0h10v10h-10zM9.99 9.99h10v10h-10z'/>", "fill M0,0 L10,0 L10,10 L0,10 Z M9.99,9.99 L19.99,9.99 L19.99,19.99 L9.99,19.99 Z #000000\n", 0u},
        {"<path d='M0 0h10v10h-10zM10 10h10v10h-10z'/>", "fill M0,0 L10,0 L10,10 L0,10 Z M10,10 L20,10 L20,20 L10,20 Z #000000\n", 0u},
        {"<path d='M0 0h10v10h-10zM9.99 0h10v10h-10z'/>", "fill M0,0 L19.99,0 L19.99,10 L0,10 Z #000000\n", 0u},
        /* strokes cross as they like */
        {"<path fill='none' stroke='red' d='M0 0L10 10V0L0 10z'/>", "stroke M0,0 L10,10 L10,0 L0,10 Z | 1 butt miter 4 #ff0000\n", 0u},
    };
    svg_rows(rows, LNV_ARRAY_COUNT(rows));
}

LNV_TEST_SUITE(svg_paint) = {
    {"ext.svg.linear_gradients", test_linear},
    {"ext.svg.radial_gradients", test_radial},
    {"ext.svg.stops", test_stops},
    {"ext.svg.opacity", test_opacity},
    {"ext.svg.clips", test_clips},
    {"ext.svg.masks", test_masks},
    {"ext.svg.deep_groups", test_deep_groups},
    {"ext.svg.crossing_paths", test_crossing_paths},
};
LNV_TEST_SUITE_COUNT(svg_paint);
