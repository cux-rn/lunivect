/*
 * Lunivect tests - Ext::Svg: from an SVG file to the commands of a drawing (RFC-0056 §3). The commands are written down here, and are
 * read from the data by lnvd_text.h, which does not know src. Every result has to be one that lnv_drawing_create takes.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lnvd_text.h"
#include "svg_test.h"

#include "lunivect/ext/svg.h"

#include <stdio.h>
#include <string.h>

/* ==== Shapes and paths ======================================================================== */

static void test_shapes(void)
{
    static const SvgRow rows[] = {
        {"<rect x='10' y='20' width='30' height='40'/>", "rect 10 20 30 40 #000000\n", 0u},
        {"<rect width='30' height='40' rx='5'/>", "rect 0 0 30 40 r5 #000000\n", 0u},
        {"<rect width='30' height='40' ry='5'/>", "rect 0 0 30 40 r5 #000000\n", 0u},
        {"<rect width='30' height='40' rx='5' ry='auto'/>", "rect 0 0 30 40 r5 #000000\n", 0u},
        {"<rect width='30' height='40' rx='15' ry='99'/>",      /* no more than half; and then it is not round */
         "fill M15,0 C23.2843,0 30,8.9543 30,20 C30,31.0457 23.2843,40 15,40 C6.7157,40 0,31.0457 0,20 C0,8.9543 6.7157,0 15,0 Z #000000\n", 0u},
        {"<rect width='30' height='40' rx='0' ry='7'/>", "rect 0 0 30 40 #000000\n", 0u},
        {"<rect width='0' height='40'/>", "", 0u},
        {"<rect width='30'/>", "", 0u},
        {"<rect width='30' height='-4'/>", "", 0u},
        {"<circle cx='50' cy='40' r='10'/>", "ellipse 40 30 20 20 #000000\n", 0u},
        {"<circle r='0'/>", "", 0u},
        {"<ellipse cx='50' cy='40' rx='10' ry='20'/>", "ellipse 40 20 20 40 #000000\n", 0u},
        {"<ellipse cx='50' cy='40' rx='10'/>", "ellipse 40 30 20 20 #000000\n", 0u},
        {"<line x1='1' y1='2' x2='3' y2='4'/>", "", 0u},
        {"<line x1='1' y1='2' x2='3' y2='4' stroke='#123'/>", "stroke M1,2 L3,4 | 1 butt miter 4 #112233\n", 0u},
        {"<polyline points='1,2 3,4,5 6'/>", "fill M1,2 L3,4 L5,6 #000000\n", 0u},
        {"<polygon points=' 1 2 3 4 5-6 '/>", "fill M1,2 L3,4 L5,-6 Z #000000\n", 0u},
        {"<polygon points='1 2 3 4 5 9 7'/>", "fill M1,2 L3,4 L5,9 Z #000000\n", LNV_SVG_LEFT_BROKEN},
        {"<polygon points='1 2 3 4 5 9 x'/>", "fill M1,2 L3,4 L5,9 Z #000000\n", LNV_SVG_LEFT_BROKEN},
        {"<polygon points=''/>", "", 0u},
        {"<rect width='10' height='20' stroke='red' stroke-width='2'/>",
         "rect 0 0 10 20 #000000\nstroke M0,0 L10,0 L10,20 L0,20 Z | 2 butt miter 4 #ff0000\n", 0u},
        {"<circle cx='10' cy='10' r='10' fill='none' stroke='red'/>",
         "stroke M20,10 C20,15.5228 15.5228,20 10,20 C4.4772,20 0,15.5228 0,10 C0,4.4772 4.4772,0 10,0 C15.5228,0 20,4.4772 20,10 Z | 1 butt miter 4 #ff0000\n", 0u},
        {"<title>a</title><desc>b</desc><metadata><x/></metadata><rect width='1' height='1'/>", "rect 0 0 1 1 #000000\n", 0u},
        {"<unknown><rect width='1' height='1'/></unknown><rect width='2' height='1'/>", "rect 0 0 2 1 #000000\n", 0u},
    };
    svg_rows(rows, LNV_ARRAY_COUNT(rows));
}

static void test_path_data(void)
{
    static const SvgRow rows[] = {
        {"M1 2L3 4", "stroke M1,2 L3,4", 0u},
        {"M1-2.5.5 6", "stroke M1,-2.5 L0.5,6", 0u},                       /* 1 -2.5 .5 6: more points are lines */
        {"m1 1 2 2 3 3z m1 1 1 0", "stroke M1,1 L3,3 L6,6 Z M2,2 L3,2", 0u},
        {"M1 1h2v3H0V0z", "stroke M1,1 L3,1 L3,4 L0,4 L0,0 Z", 0u},
        {"M1 1h2 3v1 1", "stroke M1,1 L3,1 L6,1 L6,2 L6,3", 0u},
        {"M1e1,1E-1l+1.5e+0-.5", "stroke M10,0.1 L11.5,-0.4", 0u},
        {"M0 0C1 2 3 4 5 6S9 8 10 10", "stroke M0,0 C1,2 3,4 5,6 C7,8 9,8 10,10", 0u},
        {"M1 1c1 2 3 4 5 6s4 2 5 4", "stroke M1,1 C2,3 4,5 6,7 C8,9 10,9 11,11", 0u},
        {"M1 1S4 2 5 4", "stroke M1,1 C1,1 4,2 5,4", 0u},                  /* nothing to reflect */
        {"M0 0Q1 2 3 4T9 8t1 1", "stroke M0,0 Q1,2 3,4 Q5,6 9,8 Q13,10 10,9", 0u},
        {"M1 1T5 5", "stroke M1,1 Q1,1 5,5", 0u},
        {"M1 1q1 2 3 4", "stroke M1,1 Q2,3 4,5", 0u},
        {"M0 0L5 5zL9 0", "stroke M0,0 L5,5 Z M0,0 L9,0", 0u},             /* goes on where the closed one began */
        {"M0 0zM1 1L2 2", "stroke M0,0 L0,0 M1,1 L2,2", 0u},    /* no length: a dot, if the ends are not flat */
        {"M0 0M1 1M2 2L3 3", "stroke M2,2 L3,3", 0u},
        {"M10 0A10 10 0 0 1 20 10", "stroke M10,0 C15.5228,0 20,4.4772 20,10", 0u},
        {"M10 0a10 10 0 0110 10", "stroke M10,0 C15.5228,0 20,4.4772 20,10", 0u},                    /* flags without a blank */
        {"M10 0a10 10 0 01.5.5", "stroke M10,0 C10.1725,0.1607 10.3393,0.3275 10.5,0.5", 0u},
        {"M10 0A0 10 0 0 1 20 10", "stroke M10,0 L20,10", 0u},             /* SVG 2 §9.5.1 */
        {"M10 0A10 10 0 0 1 10 0L1 1", "stroke M10,0 L1,1", 0u},
        {"M0 0A1 1 0 0 1 20 0", "stroke M0,0 C0,-5.5228 4.4772,-10 10,-10 C15.5228,-10 20,-5.5228 20,0", 0u},   /* radii that are too small grow */
        {"M10 0A-10 10 0 0 1 20 10", "stroke M10,0 C15.5228,0 20,4.4772 20,10", 0u},
        {"M0 0L1 1L2", "stroke M0,0 L1,1", LNV_SVG_LEFT_BROKEN},
        {"M0 0L1 1X2 2", "stroke M0,0 L1,1", LNV_SVG_LEFT_BROKEN},
        {"M0 0L1 1 2 2 3", "stroke M0,0 L1,1 L2,2", LNV_SVG_LEFT_BROKEN},
        {"M10 0a10 10 0 2 1 10 10", "", LNV_SVG_LEFT_BROKEN},
        {"L1 1", "", LNV_SVG_LEFT_BROKEN},
        {"M0 0 L1 1 2,,3", "stroke M0,0 L1,1", LNV_SVG_LEFT_BROKEN},
        {"M0 0L1 1 ,", "stroke M0,0 L1,1", 0u},
        {"M0 0L1e999 1", "", LNV_SVG_LEFT_BROKEN},
        {"M0 0L1048576 1", "stroke M0,0 L1048576,1", 0u},
        {"M0 0L1048577 1", "", LNV_SVG_LEFT_BROKEN},
        {"  ", "", 0u},
        {"none", "", 0u},
        {"M5 5", "", 0u},
    };
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(rows); ++i) {
        char body[256], want[256];
        SvgRow row;
        (void)snprintf(body, sizeof(body), "<path fill='none' stroke='red' d='%s'/>", rows[i].body);
        (void)snprintf(want, sizeof(want), rows[i].text[0] != '\0' ? "%s | 1 butt miter 4 #ff0000\n" : "%s", rows[i].text);
        row.body = body;
        row.text = want;
        row.left = rows[i].left;
        svg_rows(&row, 1u);
    }
}

static void test_strokes(void)
{
    static const SvgRow rows[] = {
        {"stroke-width:3;stroke-linecap:round;stroke-linejoin:round", "stroke M0,0 L9,9 | 3 round round #ff0000\n", 0u},
        {"stroke-linecap:square;stroke-linejoin:bevel", "stroke M0,0 L9,9 | 1 square bevel #ff0000\n", 0u},
        {"stroke-miterlimit:7", "stroke M0,0 L9,9 | 1 butt miter 7 #ff0000\n", 0u},
        {"stroke-miterlimit:0", "stroke M0,0 L9,9 | 1 butt miter 4 #ff0000\n", 0u},
        {"stroke-width:0", "", 0u},
        {"stroke-width:-1", "stroke M0,0 L9,9 | 1 butt miter 4 #ff0000\n", LNV_SVG_LEFT_STYLE},
        {"stroke-width:10%", "stroke M0,0 L9,9 | 15.8114 butt miter 4 #ff0000\n", 0u},
        {"stroke-opacity:.5", "stroke M0,0 L9,9 | 1 butt miter 4 #ff0000/128\n", 0u},        /* one line cannot cover itself */
        {"stroke-dasharray:2 3", "dashed M0,0 L9,9 | 1 butt miter 4 [2 3] + 0 #ff0000\n", 0u},
        {"stroke-dasharray:2,3 4px;stroke-dashoffset:1", "dashed M0,0 L9,9 | 1 butt miter 4 [2 3 4 2 3 4] + 1 #ff0000\n", 0u},
        {"stroke-dasharray:2 3;stroke-dashoffset:-1", "dashed M0,0 L9,9 | 1 butt miter 4 [2 3] + -1 #ff0000\n", 0u},
        {"stroke-dasharray:10%", "dashed M0,0 L9,9 | 1 butt miter 4 [15.8114 15.8114] + 0 #ff0000\n", 0u},
        {"stroke-dasharray:none", "stroke M0,0 L9,9 | 1 butt miter 4 #ff0000\n", 0u},
        {"stroke-dasharray:0 0", "stroke M0,0 L9,9 | 1 butt miter 4 #ff0000\n", 0u},
        {"stroke-dasharray:2 -3", "stroke M0,0 L9,9 | 1 butt miter 4 #ff0000\n", LNV_SVG_LEFT_STYLE},
        {"stroke-dasharray:1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31 32 33",
         "stroke M0,0 L9,9 | 1 butt miter 4 #ff0000\n", LNV_SVG_LEFT_STYLE},                   /* 66 of them */
        {"stroke:none", "", 0u},
        {"stroke:transparent", "", 0u},
        {"vector-effect:non-scaling-stroke", "stroke M0,0 L9,9 | 1 butt miter 4 #ff0000\n", LNV_SVG_LEFT_BLEND},
        {"marker-end:url(#m)", "stroke M0,0 L9,9 | 1 butt miter 4 #ff0000\n", LNV_SVG_LEFT_MARKER},
    };
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(rows); ++i) {
        char body[512];
        SvgRow row = rows[i];
        (void)snprintf(body, sizeof(body), "<path stroke='red' d='M0 0 9 9' style='fill:none;%s'/>", rows[i].body);
        row.body = body;
        svg_rows(&row, 1u);
    }
    {
        static const SvgRow both[] = {
            {"<path d='M0 0h9v9z' fill='red' stroke='#00f'/>", "fill M0,0 L9,0 L9,9 Z #ff0000\nstroke M0,0 L9,0 L9,9 Z | 1 butt miter 4 #0000ff\n", 0u},
            {"<path d='M0 0h9v9z' fill='red' stroke='#00f' paint-order='stroke'/>",
             "stroke M0,0 L9,0 L9,9 Z | 1 butt miter 4 #0000ff\nfill M0,0 L9,0 L9,9 Z #ff0000\n", 0u},
            {"<path d='M0 0h9v9z' fill='red' stroke='#00f' paint-order='markers fill'/>",
             "fill M0,0 L9,0 L9,9 Z #ff0000\nstroke M0,0 L9,0 L9,9 Z | 1 butt miter 4 #0000ff\n", 0u},
            {"<path d='M0 0h9v9z' fill-rule='evenodd'/>", "fill M0,0 L9,0 L9,9 Z evenodd #000000\n", 0u},
            /* An outline that goes nowhere is a dot where the ends are round, which a closed one has not: resvg and browsers agree. */
            {"<path d='M4 4z' fill='none' stroke='#00f' stroke-linecap='round'/>", "stroke M4,4 L4,4 | 1 round miter 4 #0000ff\n", 0u},
            {"<path d='M4 4h0zzl5 0' fill='none' stroke='#00f' stroke-linecap='round'/>", "stroke M4,4 L4,4 M4,4 L9,4 | 1 round miter 4 #0000ff\n", 0u},
            {"<path d='M4 4M5 5' fill='none' stroke='#00f' stroke-linecap='round'/>", "", 0u},
        };
        svg_rows(both, LNV_ARRAY_COUNT(both));
    }
}

/* ==== Values ================================================================================== */

static void test_colors(void)
{
    static const SvgRow rows[] = {
        {"#123", "#112233", 0u}, {"#1238", "#112233/136", 0u}, {"#102030", "#102030", 0u}, {"#10203040", "#102030/64", 0u},
        {"#AbCdEf", "#abcdef", 0u}, {"rgb(1,2,3)", "#010203", 0u}, {"rgb( 1 , 2 , 3 )", "#010203", 0u}, {"rgb(1 2 3)", "#010203", 0u},
        {"rgb(1 2 3 / 50%)", "#010203/128", 0u}, {"rgb(300,-5,3.6)", "#ff0004", 0u}, {"rgb(100%,50%,0%)", "#ff8000", 0u},
        {"rgba(1,2,3,.5)", "#010203/128", 0u}, {"rgba(1,2,3,2)", "#010203", 0u}, {"RGB(1,2,3)", "#010203", 0u},
        {"hsl(0,100%,50%)", "#ff0000", 0u}, {"hsl(120deg 100% 25%)", "#008000", 0u}, {"hsla(240,100%,50%,.5)", "#0000ff/128", 0u},
        {"hsl(-120,100%,50%)", "#0000ff", 0u}, {"hsl(0.5turn 100% 50%)", "#00ffff", 0u}, {"hsl(30,0%,100%)", "#ffffff", 0u},
        {"red", "#ff0000", 0u}, {"Red", "#ff0000", 0u}, {" red ", "#ff0000", 0u}, {"rebeccapurple", "#663399", 0u},
        {"aliceblue", "#f0f8ff", 0u}, {"yellowgreen", "#9acd32", 0u}, {"lightgoldenrodyellow", "#fafad2", 0u}, {"grey", "#808080", 0u},
        {"currentColor", "current", 0u}, {"currentcolor", "current", 0u},
        {"var(--x, #123)", "#112233", 0u}, {"var(--x,var(--y , red))", "#ff0000", 0u},
        {"url(#none) red", "#ff0000", LNV_SVG_LEFT_BROKEN},
        {"#12", "#000000", LNV_SVG_LEFT_STYLE}, {"#12345", "#000000", LNV_SVG_LEFT_STYLE}, {"#12g", "#000000", LNV_SVG_LEFT_STYLE},
        {"reddish", "#000000", LNV_SVG_LEFT_STYLE}, {"rgb(1,2)", "#000000", LNV_SVG_LEFT_STYLE}, {"rgb(1,2,3", "#000000", LNV_SVG_LEFT_STYLE},
        {"rgb(1,2,3)x", "#000000", LNV_SVG_LEFT_STYLE}, {"var(--x)", "#000000", LNV_SVG_LEFT_STYLE}, {"lab(50% 1 2)", "#000000", LNV_SVG_LEFT_STYLE},
        {"", "#000000", 0u}, {"hsl(3.14159265rad 100% 50%)", "#00ffff", 0u}, {"hsl(200grad 100% 50%)", "#00ffff", 0u},
    };
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(rows); ++i) {
        char body[256], want[128];
        SvgRow row;
        (void)snprintf(body, sizeof(body), "<rect width='1' height='1' fill='%s'/>", rows[i].body);
        (void)snprintf(want, sizeof(want), "rect 0 0 1 1 %s\n", rows[i].text);
        row.body = body;
        row.text = want;
        row.left = rows[i].left;
        svg_rows(&row, 1u);
    }
}

static void test_lengths(void)
{
    static const SvgRow rows[] = {
        {"7", "7", 0u}, {"7px", "7", 0u}, {"3pt", "4", 0u}, {"2pc", "32", 0u}, {"25.4mm", "96", 0u}, {"2.54cm", "96", 0u}, {"1in", "96", 0u},
        {"2em", "32", 0u}, {"2rem", "32", 0u}, {"1ex", "8", 0u}, {"50%", "100", 0u}, {"+7", "7", 0u}, {".5e1", "5", 0u}, {" 7 ", "7", 0u}, {"7PX", "7", 0u},
        {"7 px", NULL, LNV_SVG_LEFT_STYLE}, {"7q", NULL, LNV_SVG_LEFT_STYLE}, {"7px8", NULL, LNV_SVG_LEFT_STYLE}, {"", NULL, 0u},
        {"calc(1px)", NULL, LNV_SVG_LEFT_STYLE}, {"auto", NULL, 0u}, {"0x10", NULL, LNV_SVG_LEFT_STYLE}, {"inf", NULL, LNV_SVG_LEFT_STYLE},
        {"1e99", NULL, LNV_SVG_LEFT_BROKEN},
    };
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(rows); ++i) {
        char body[256], want[128];
        SvgRow row;
        (void)snprintf(body, sizeof(body), "<rect width='%s' height='1'/>", rows[i].body);
        (void)snprintf(want, sizeof(want), "rect 0 0 %s 1 #000000\n", rows[i].text != NULL ? rows[i].text : "");
        row.body = body;
        row.text = rows[i].text != NULL ? want : "";
        row.left = rows[i].left;
        svg_rows(&row, 1u);
    }
}

static void test_transforms(void)
{
    static const SvgRow rows[] = {
        {"translate(3)", "1 0 0 1 3 0", 0u}, {"translate(3,4)", "1 0 0 1 3 4", 0u}, {"translate(3 -4)", "1 0 0 1 3 -4", 0u},
        {"scale(2)", "2 0 0 2 0 0", 0u}, {"scale(2 3)", "2 0 0 3 0 0", 0u}, {"rotate(45)", "0.7071 0.7071 -0.7071 0.7071 0 0", 0u},
        {"rotate(90 10 20)", "0 1 -1 0 30 10", 0u}, {"skewX(45)", "1 0 1 1 0 0", 0u}, {"skewY(45)", "1 1 0 1 0 0", 0u},
        {"matrix(1 2 3 4 5 6)", "1 2 3 4 5 6", 0u}, {"translate(3,4) scale(2)", "2 0 0 2 3 4", 0u}, {"translate(3,4),scale(2)", "2 0 0 2 3 4", 0u},
        {"scale(2)translate(3,4)", "2 0 0 2 6 8", 0u}, {"translate ( 3 , 4 )", "1 0 0 1 3 4", 0u}, {"translate(3px, 4px)", "1 0 0 1 3 4", 0u},
        {"rotate(45deg)", "0.7071 0.7071 -0.7071 0.7071 0 0", 0u}, {"rotate(.125turn 0 0)", "0.7071 0.7071 -0.7071 0.7071 0 0", 0u},
        {"rotate(90)", "", 0u},                                 /* over the edge of the picture */
        {"none", NULL, 0u}, {"", NULL, 0u}, {"translate(0)", NULL, 0u},
        {"translate(3,4) scale(", NULL, LNV_SVG_LEFT_STYLE}, {"scale(1,2,3)", NULL, LNV_SVG_LEFT_STYLE}, {"rotate(1 2)", NULL, LNV_SVG_LEFT_STYLE},
        {"perspective(3)", NULL, LNV_SVG_LEFT_STYLE}, {"matrix(1 2 3 4 5)", NULL, LNV_SVG_LEFT_STYLE},
    };
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(rows); ++i) {
        char body[256], want[256];
        SvgRow row;
        (void)snprintf(body, sizeof(body), "<path d='M1 1 5 1 5 5' transform='%s'/>", rows[i].body);
        (void)snprintf(want, sizeof(want), rows[i].text != NULL && rows[i].text[0] == '\0' ? "%s" : rows[i].text != NULL ? "transform %s\nfill M1,1 L5,1 L5,5 #000000\npop\n" : "fill M1,1 L5,1 L5,5 #000000\n",
                       rows[i].text != NULL ? rows[i].text : "");
        row.body = body;
        row.text = want;
        row.left = rows[i].left;
        svg_rows(&row, 1u);
    }
    {
        static const SvgRow more[] = {
            {"<g transform='scale(2)'><g transform='translate(1 2)'><path d='M1 1 5 1 5 5'/></g></g>", "transform 2 0 0 2 2 4\nfill M1,1 L5,1 L5,5 #000000\npop\n", 0u},
            {"<path d='M1 1 5 1 5 5' style='transform:scale(2)'/>", "transform 2 0 0 2 0 0\nfill M1,1 L5,1 L5,5 #000000\npop\n", 0u},
            {"<path d='M1 1 5 1 5 5' transform='rotate(90)' transform-origin='10 20'/>", "transform 0 1 -1 0 30 10\nfill M1,1 L5,1 L5,5 #000000\npop\n", 0u},
            {"<path d='M1 1 5 1 5 5' transform='scale(0)'/>", "", 0u},
            {"<path d='M1 1 5 1 5 5' transform='scale(1 0)'/>", "", 0u},
            {"<path d='M1 1 5 1 5 5' transform='scale(1e30)'/>", "", LNV_SVG_LEFT_BROKEN},
        };
        svg_rows(more, LNV_ARRAY_COUNT(more));
    }
}

/* ==== Size, viewBox and what is in what ======================================================= */

static void test_natural_size(void)
{
    static const SvgRow rows[] = {                              /* attributes of <svg>; its size, and where 0 0 and 10 10 are */
        {"", "300x150\nrect 0 0 10 10 #000000\n", 0u},
        {"width='40' height='20'", "40x20\nrect 0 0 10 10 #000000\n", 0u},
        {"width='1in' height='48pt'", "96x64\nrect 0 0 10 10 #000000\n", 0u},
        {"viewBox='0 0 40 20'", "40x20\nrect 0 0 10 10 #000000\n", 0u},
        {"width='100%' height='100%' viewBox='0 0 40 20'", "40x20\nrect 0 0 10 10 #000000\n", 0u},
        {"width='80' viewBox='0 0 40 20'", "80x40\ntransform 2 0 0 2 0 0\nrect 0 0 10 10 #000000\npop\n", 0u},
        {"height='80' viewBox='0 0 40 20'", "160x80\ntransform 4 0 0 4 0 0\nrect 0 0 10 10 #000000\npop\n", 0u},
        {"width='80'", "80x150\nrect 0 0 10 10 #000000\n", 0u},
        {"viewBox='-5 -5 40 20'", "40x20\ntransform 1 0 0 1 5 5\nrect 0 0 10 10 #000000\npop\n", 0u},
        {"viewBox='-5,-5,40,20'", "40x20\ntransform 1 0 0 1 5 5\nrect 0 0 10 10 #000000\npop\n", 0u},
        {"viewBox='0 0 40 20' transform='rotate(90)'", "40x20\ntransform 0 1 -1 0 30 -10\nrect 0 0 10 10 #000000\npop\n", 0u},     /* about its middle */
        {"viewBox='0 0 40 20' width='80' transform='scale(-1 1)'", "80x40\ntransform -2 0 0 2 80 0\nrect 0 0 10 10 #000000\npop\n", 0u},
        {"viewBox='0 0 40 20' transform-origin='0 0' transform='scale(2)'", "40x20\ntransform 2 0 0 2 0 0\nrect 0 0 10 10 #000000\npop\n", 0u},
        {"viewBox='0 0 40'", "300x150\nrect 0 0 10 10 #000000\n", LNV_SVG_LEFT_STYLE},
        {"viewBox='0 0 0 20'", "300x150\n", 0u},                /* nothing is drawn */
        {"width='0' height='20'", NULL, 0u},
        {"style='width:40px;height:20px'", "40x20\nrect 0 0 10 10 #000000\n", 0u},
        {"width='1048577' height='1'", NULL, 0u},
    };
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(rows); ++i) {
        char file[512];
        (void)snprintf(file, sizeof(file), "<svg xmlns='http://www.w3.org/2000/svg' %s><rect width='10' height='10'/></svg>", rows[i].body);
        if (rows[i].text != NULL) svg_file(file, true, rows[i].text, rows[i].left);
        else svg_error(file, 0u, LNV_ERR_LIMIT_EXCEEDED, 1u, 1u, "a picture is");
    }
}

static void test_aspect_ratio(void)
{
    static const SvgRow rows[] = {                              /* 10 x 20 in 100 x 100; 1: it reaches over the edge */
        {"", "5 0 0 5 25 0", 0u}, {"none", "10 0 0 5 0 0", 0u},
        {"xMinYMin", "5 0 0 5 0 0", 0u}, {"xMidYMin meet", "5 0 0 5 25 0", 0u}, {"xMaxYMin", "5 0 0 5 50 0", 0u},
        {"xMinYMid", "5 0 0 5 0 0", 0u}, {"xMidYMid", "5 0 0 5 25 0", 0u}, {"xMaxYMid", "5 0 0 5 50 0", 0u},
        {"xMinYMax", "5 0 0 5 0 0", 0u}, {"xMidYMax", "5 0 0 5 25 0", 0u}, {"xMaxYMax", "5 0 0 5 50 0", 0u},
        {"xMinYMin slice", "10 0 0 10 0 0", 1u}, {"xMidYMid slice", "10 0 0 10 0 -50", 0u}, {"xMaxYMax slice", "10 0 0 10 0 -100", 1u},
        {"defer xMaxYMax", "5 0 0 5 25 0", LNV_SVG_LEFT_STYLE}, {"xMidYMiddle", "5 0 0 5 25 0", LNV_SVG_LEFT_STYLE}, {"xMinYMin cut", "5 0 0 5 25 0", LNV_SVG_LEFT_STYLE},
    };
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(rows); ++i) {
        char file[512], want[256];
        (void)snprintf(file, sizeof(file),
                       "<svg xmlns='http://www.w3.org/2000/svg' width='100' height='100' viewBox='0 0 10 20' %s%s%s><circle cx='5' cy='10' r='5'/></svg>",
                       i != 0u ? "preserveAspectRatio='" : "", rows[i].body, i != 0u ? "'" : "");
        (void)snprintf(want, sizeof(want), rows[i].left == 1u ? "clip-rect 0 0 100 100\ntransform %s\nellipse 0 5 10 10 #000000\npop\npop\n" : "transform %s\nellipse 0 5 10 10 #000000\npop\n",
                       rows[i].text);
        svg_file(file, false, want, rows[i].left == 1u ? 0u : rows[i].left);
    }
}

static void test_structure(void)
{
    static const SvgRow rows[] = {
        {"<g><a><rect width='1' height='1'/></a></g>", "rect 0 0 1 1 #000000\n", 0u},
        {"<defs><rect width='1' height='1'/></defs><symbol><rect width='1' height='1'/></symbol>", "", 0u},
        {"<switch><rect width='1' height='1' systemLanguage='de'/><rect width='2' height='1'/><rect width='3' height='1'/></switch>", "rect 0 0 2 1 #000000\n", 0u},
        {"<rect width='1' height='1' display='none'/><rect width='2' height='1' visibility='hidden'/><rect width='3' height='1' visibility='collapse'/>", "", 0u},
        {"<g display='none'><rect width='1' height='1' display='inline'/></g>", "", 0u},
        {"<g visibility='hidden'><rect width='1' height='1' visibility='visible'/><rect width='2' height='1'/></g>", "rect 0 0 1 1 #000000\n", 0u},
        {"<rect id='a' width='1' height='1'/><use href='#a' x='5' y='6'/>", "rect 0 0 1 1 #000000\ntransform 1 0 0 1 5 6\nrect 0 0 1 1 #000000\npop\n", 0u},
        {"<use xlink:href='#a' transform='scale(2)' x='5' y='6'/><defs><rect id='a' width='1' height='1' transform='translate(1)'/></defs>",
         "transform 2 0 0 2 12 12\nrect 0 0 1 1 #000000\npop\n", 0u},
        {"<use href='#a' xlink:href='#b'/><defs><rect id='a' width='1' height='1'/><rect id='b' width='2' height='1'/></defs>", "rect 0 0 1 1 #000000\n", 0u},
        {"<use href='#a' fill='red'/><defs><rect id='a' width='1' height='1'/></defs>", "rect 0 0 1 1 #ff0000\n", 0u},      /* it is inherited from where it is used */
        {"<g fill='red'><defs><rect id='a' width='1' height='1'/></defs></g><use href='#a'/>", "rect 0 0 1 1 #000000\n", 0u},
        {"<use href='#a' x='10' y='20' width='20' height='20'/><symbol id='a' viewBox='0 0 10 10'><rect x='1' y='1' width='8' height='8'/></symbol>",
         "transform 2 0 0 2 10 20\nrect 1 1 8 8 #000000\npop\n", 0u},
        {"<use href='#a' x='10' y='20' width='20' height='20'/><symbol id='a' viewBox='0 0 10 10'><rect x='1' y='1' width='80' height='8'/></symbol>",
         "clip-rect 10 20 20 20\ntransform 2 0 0 2 10 20\nrect 1 1 80 8 #000000\npop\npop\n", 0u},
        {"<use href='#a' x='10' y='20' width='20' height='20'/><symbol id='a' viewBox='0 0 10 10' overflow='visible'><rect x='1' y='1' width='80' height='8'/></symbol>",
         "transform 2 0 0 2 10 20\nrect 1 1 80 8 #000000\npop\n", 0u},
        {"<svg x='10' y='20' width='20' height='20' viewBox='0 0 10 10'><circle cx='5' cy='5' r='5'/></svg>", "transform 2 0 0 2 10 20\nellipse 0 0 10 10 #000000\npop\n", 0u},
        {"<svg width='50%' height='50%'><rect width='50%' height='100%'/></svg>", "rect 0 0 50 50 #000000\n", 0u},            /* of 200 x 100 */
        {"<svg width='0' height='20'><rect width='50' height='10'/></svg>", "", 0u},
        {"<use/>", "", 0u}, {"<use href='#none'/>", "", LNV_SVG_LEFT_BROKEN}, {"<use href=''/>", "", 0u},
        {"<g id='a'><rect width='1' height='1'/><use href='#a'/></g>", "rect 0 0 1 1 #000000\n", LNV_SVG_LEFT_BROKEN},       /* itself */
        {"<use id='a' href='#b'/><use id='b' href='#a'/>", "", LNV_SVG_LEFT_BROKEN},
        {"<g id='x:y'/><rect id='a' width='1' height='1'/><rect id='a' width='2' height='1'/><use href='#a' x='1'/>",        /* the first one of two */
         "rect 0 0 1 1 #000000\nrect 0 0 2 1 #000000\ntransform 1 0 0 1 1 0\nrect 0 0 1 1 #000000\npop\n", 0u},
        {"<rect x='-300' width='100' height='10'/><rect x='150' y='101' width='10' height='100'/><rect x='201' y='130' width='10' height='100'/>",
         "", 0u},                                               /* what is outside of the picture is not in it */
        {"<rect x='150' y='90' width='100' height='100'/>", "rect 150 90 100 100 #000000\n", 0u},
    };
    svg_rows(rows, LNV_ARRAY_COUNT(rows));
}

/* ==== Styles ================================================================================== */

static void test_styles(void)
{
    static const SvgRow rows[] = {
        /* what is stronger: the attribute < the sheet < style="" < !important */
        {"<rect width='1' height='1' fill='red' style='fill:blue'/>", "#0000ff", 0u},
        {"<style>rect{fill:lime}</style><rect width='1' height='1' fill='red'/>", "#00ff00", 0u},
        {"<style>rect{fill:lime}</style><rect width='1' height='1' style='fill:blue'/>", "#0000ff", 0u},
        {"<style>rect{fill:lime!important}</style><rect width='1' height='1' style='fill:blue'/>", "#00ff00", 0u},
        {"<style>rect{fill:lime ! important}</style><rect width='1' height='1' style='fill:blue !important'/>", "#0000ff", 0u},
        /* in the sheet: element < class < id; then the later one */
        {"<style>#a{fill:red}.b{fill:lime}rect{fill:blue}</style><rect id='a' class='b' width='1' height='1'/>", "#ff0000", 0u},
        {"<style>.b{fill:lime}rect{fill:blue}</style><rect class='b' width='1' height='1'/>", "#00ff00", 0u},
        {"<style>.b{fill:lime}.c{fill:blue}</style><rect class='c b' width='1' height='1'/>", "#0000ff", 0u},
        {"<style>.b.c{fill:lime}.c{fill:blue}</style><rect class='c b' width='1' height='1'/>", "#00ff00", 0u},
        {"<style>rect.b{fill:lime}.b{fill:blue}</style><rect class='b' width='1' height='1'/>", "#00ff00", 0u},
        {"<style>*{fill:lime}</style><rect width='1' height='1'/>", "#00ff00", 0u},     /* a selector without parts */
        {"<style>.a,.b , rect{fill:lime}</style><rect width='1' height='1'/>", "#00ff00", 0u},
        {"<style>.a{fill:lime}</style><rect class='A' width='1' height='1'/>", "#000000", 0u},
        {"<rect class='b' width='1' height='1'/><style>.b{fill:lime}</style>", "#00ff00", 0u},                               /* a sheet that comes later */
        {"<style>/* a } */.b{/*x*/fill:/**/lime/**/;}</style><rect class='b' width='1' height='1'/>", "#00ff00", 0u},
        {"<style><![CDATA[.b{fill:lime}]]></style><rect class='b' width='1' height='1'/>", "#00ff00", 0u},
        {"<style>.b<!-- x -->{fill:lime}</style><rect class='b' width='1' height='1'/>", "#00ff00", 0u},
        {"<style type='text/css'>.b{FILL:LIME}</style><rect class='b' width='1' height='1'/>", "#00ff00", 0u},
        /* inherited, and not */
        {"<g fill='red'><g><rect width='1' height='1'/></g></g>", "#ff0000", 0u},
        {"<g fill='red'><rect width='1' height='1' fill='inherit'/></g>", "#ff0000", 0u},
        {"<g fill='red'><rect width='1' height='1' fill='initial'/></g>", "#ff0000", LNV_SVG_LEFT_STYLE},
        {"<g fill='red'><rect width='1' height='1' fill='nonsense'/></g>", "#ff0000", LNV_SVG_LEFT_STYLE},
        {"<g color='red'><rect width='1' height='1' fill='currentColor'/></g>", "#ff0000", 0u},
        {"<g color='red' fill='currentColor'><rect width='1' height='1' color='blue'/></g>", "#0000ff", 0u},                 /* the keyword is inherited */
        {"<rect width='1' height='1' color='currentColor' fill='currentColor'/>", "current", 0u},
        {"<g fill-opacity='.5'><rect width='1' height='1' fill='#ff000080'/></g>", "#ff0000/64", 0u},
        {"<rect width='1' height='1' fill-opacity='50%'/>", "#000000/128", 0u},
        {"<rect width='1' height='1' fill='currentColor' fill-opacity='.5'/>", "current/128", 0u},
        {"<rect width='1' height='1' fill='red' style='fill:'/>", "#ff0000", 0u},
        {"<rect width='1' height='1' style='fill:red;;fill-rule'/>", "#ff0000", 0u},
        {"<rect width='1' height='1' style='-x-foo:1;fill:red'/>", "#ff0000", 0u},
        {"<rect width='1' height='1' style='fill:red;fill:blue'/>", "#0000ff", 0u},                                          /* the later one */
        {"<style>rect{fill:red;fill:blue}</style><rect width='1' height='1'/>", "#0000ff", 0u},
        /* what is not read */
        {"<style>g rect{fill:red}</style><rect width='1' height='1'/>", "#000000", LNV_SVG_LEFT_STYLE},
        {"<style>rect:hover{fill:red}</style><rect width='1' height='1'/>", "#000000", LNV_SVG_LEFT_STYLE},
        {"<style>rect[x]{fill:red}rect{fill:lime}</style><rect width='1' height='1'/>", "#00ff00", LNV_SVG_LEFT_STYLE},
        {"<style>@media print{rect{fill:red}}rect{fill:lime}</style><rect width='1' height='1'/>", "#00ff00", LNV_SVG_LEFT_STYLE},
        {"<style>@import url(a.css);rect{fill:lime}</style><rect width='1' height='1'/>", "#00ff00", LNV_SVG_LEFT_EXTERNAL},
        {"<style>@font-face{font-family:x}rect{fill:lime}</style><rect width='1' height='1'/>", "#00ff00", 0u},
        {"<style>@keyframes a{from{fill:red}to{fill:blue}}rect{fill:lime}</style><rect width='1' height='1'/>", "#00ff00", LNV_SVG_LEFT_ANIMATION},
        {"<style>.x .y{font-size:1px}rect{fill:lime}</style><rect width='1' height='1'/>", "#00ff00", 0u},                   /* nothing in it that is known */
        {"<style>rect{fill:lime</style><rect width='1' height='1'/>", "#00ff00", 0u},
        {"<style>}} rect{fill:lime}</style><rect width='1' height='1'/>", "#00ff00", 0u},
        {"<style>rect{fill:red</style><style>}rect{fill:lime}</style><rect width='1' height='1'/>", "#00ff00", 0u},
    };
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(rows); ++i) {
        char want[128];
        SvgRow row = rows[i];
        (void)snprintf(want, sizeof(want), "rect 0 0 1 1 %s\n", rows[i].text);
        row.text = want;
        svg_rows(&row, 1u);
    }
}

LNV_TEST_SUITE(svg) = {
    {"ext.svg.shapes", test_shapes},
    {"ext.svg.path_data", test_path_data},
    {"ext.svg.strokes", test_strokes},
    {"ext.svg.colors", test_colors},
    {"ext.svg.lengths", test_lengths},
    {"ext.svg.transforms", test_transforms},
    {"ext.svg.natural_size", test_natural_size},
    {"ext.svg.aspect_ratio", test_aspect_ratio},
    {"ext.svg.structure", test_structure},
    {"ext.svg.styles", test_styles},
};
LNV_TEST_SUITE_COUNT(svg);
