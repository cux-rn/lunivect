/*
 * Lunivect Ext::Svg - what stands in attributes and properties: numbers, lengths, colors, transforms, path data. All of it is read
 * from the front to the back; a function that says false has not understood, and then the value counts as not written.
 * SPDX-License-Identifier: MIT
 */
#include "svg_internal.h"

#include <math.h>
#include <string.h>

#define SVG_PI 3.14159265358979323846
/* The names of CSS Color 4, in the order of the alphabet, and what they are. */
static const char k_color_names_[] =
    "aliceblue antiquewhite aqua aquamarine azure beige bisque black blanchedalmond blue blueviolet brown burlywood cadetblue "
    "chartreuse chocolate coral cornflowerblue cornsilk crimson cyan darkblue darkcyan darkgoldenrod darkgray darkgreen "
    "darkgrey darkkhaki darkmagenta darkolivegreen darkorange darkorchid darkred darksalmon darkseagreen darkslateblue "
    "darkslategray darkslategrey darkturquoise darkviolet deeppink deepskyblue dimgray dimgrey dodgerblue firebrick "
    "floralwhite forestgreen fuchsia gainsboro ghostwhite gold goldenrod gray green greenyellow grey honeydew hotpink "
    "indianred indigo ivory khaki lavender lavenderblush lawngreen lemonchiffon lightblue lightcoral lightcyan "
    "lightgoldenrodyellow lightgray lightgreen lightgrey lightpink lightsalmon lightseagreen lightskyblue lightslategray "
    "lightslategrey lightsteelblue lightyellow lime limegreen linen magenta maroon mediumaquamarine mediumblue mediumorchid "
    "mediumpurple mediumseagreen mediumslateblue mediumspringgreen mediumturquoise mediumvioletred midnightblue mintcream "
    "mistyrose moccasin navajowhite navy oldlace olive olivedrab orange orangered orchid palegoldenrod palegreen "
    "paleturquoise palevioletred papayawhip peachpuff peru pink plum powderblue purple rebeccapurple red rosybrown royalblue "
    "saddlebrown salmon sandybrown seagreen seashell sienna silver skyblue slateblue slategray slategrey snow springgreen "
    "steelblue tan teal thistle tomato turquoise violet wheat white whitesmoke yellow yellowgreen ";
static const uint8_t k_color_values_[148][3] = {
    {240u, 248u, 255u}, {250u, 235u, 215u}, {0u, 255u, 255u}, {127u, 255u, 212u}, {240u, 255u, 255u}, {245u, 245u, 220u}, {255u, 228u,
    196u}, {0u, 0u, 0u}, {255u, 235u, 205u}, {0u, 0u, 255u}, {138u, 43u, 226u}, {165u, 42u, 42u}, {222u, 184u, 135u}, {95u, 158u, 160u},
    {127u, 255u, 0u}, {210u, 105u, 30u}, {255u, 127u, 80u}, {100u, 149u, 237u}, {255u, 248u, 220u}, {220u, 20u, 60u}, {0u, 255u, 255u},
    {0u, 0u, 139u}, {0u, 139u, 139u}, {184u, 134u, 11u}, {169u, 169u, 169u}, {0u, 100u, 0u}, {169u, 169u, 169u}, {189u, 183u, 107u},
    {139u, 0u, 139u}, {85u, 107u, 47u}, {255u, 140u, 0u}, {153u, 50u, 204u}, {139u, 0u, 0u}, {233u, 150u, 122u}, {143u, 188u, 143u}, {72u,
    61u, 139u}, {47u, 79u, 79u}, {47u, 79u, 79u}, {0u, 206u, 209u}, {148u, 0u, 211u}, {255u, 20u, 147u}, {0u, 191u, 255u}, {105u, 105u,
    105u}, {105u, 105u, 105u}, {30u, 144u, 255u}, {178u, 34u, 34u}, {255u, 250u, 240u}, {34u, 139u, 34u}, {255u, 0u, 255u}, {220u, 220u,
    220u}, {248u, 248u, 255u}, {255u, 215u, 0u}, {218u, 165u, 32u}, {128u, 128u, 128u}, {0u, 128u, 0u}, {173u, 255u, 47u}, {128u, 128u,
    128u}, {240u, 255u, 240u}, {255u, 105u, 180u}, {205u, 92u, 92u}, {75u, 0u, 130u}, {255u, 255u, 240u}, {240u, 230u, 140u}, {230u, 230u,
    250u}, {255u, 240u, 245u}, {124u, 252u, 0u}, {255u, 250u, 205u}, {173u, 216u, 230u}, {240u, 128u, 128u}, {224u, 255u, 255u}, {250u,
    250u, 210u}, {211u, 211u, 211u}, {144u, 238u, 144u}, {211u, 211u, 211u}, {255u, 182u, 193u}, {255u, 160u, 122u}, {32u, 178u, 170u},
    {135u, 206u, 250u}, {119u, 136u, 153u}, {119u, 136u, 153u}, {176u, 196u, 222u}, {255u, 255u, 224u}, {0u, 255u, 0u}, {50u, 205u, 50u},
    {250u, 240u, 230u}, {255u, 0u, 255u}, {128u, 0u, 0u}, {102u, 205u, 170u}, {0u, 0u, 205u}, {186u, 85u, 211u}, {147u, 112u, 219u}, {60u,
    179u, 113u}, {123u, 104u, 238u}, {0u, 250u, 154u}, {72u, 209u, 204u}, {199u, 21u, 133u}, {25u, 25u, 112u}, {245u, 255u, 250u}, {255u,
    228u, 225u}, {255u, 228u, 181u}, {255u, 222u, 173u}, {0u, 0u, 128u}, {253u, 245u, 230u}, {128u, 128u, 0u}, {107u, 142u, 35u}, {255u,
    165u, 0u}, {255u, 69u, 0u}, {218u, 112u, 214u}, {238u, 232u, 170u}, {152u, 251u, 152u}, {175u, 238u, 238u}, {219u, 112u, 147u}, {255u,
    239u, 213u}, {255u, 218u, 185u}, {205u, 133u, 63u}, {255u, 192u, 203u}, {221u, 160u, 221u}, {176u, 224u, 230u}, {128u, 0u, 128u},
    {102u, 51u, 153u}, {255u, 0u, 0u}, {188u, 143u, 143u}, {65u, 105u, 225u}, {139u, 69u, 19u}, {250u, 128u, 114u}, {244u, 164u, 96u},
    {46u, 139u, 87u}, {255u, 245u, 238u}, {160u, 82u, 45u}, {192u, 192u, 192u}, {135u, 206u, 235u}, {106u, 90u, 205u}, {112u, 128u, 144u},
    {112u, 128u, 144u}, {255u, 250u, 250u}, {0u, 255u, 127u}, {70u, 130u, 180u}, {210u, 180u, 140u}, {0u, 128u, 128u}, {216u, 191u, 216u},
    {255u, 99u, 71u}, {64u, 224u, 208u}, {238u, 130u, 238u}, {245u, 222u, 179u}, {255u, 255u, 255u}, {245u, 245u, 245u}, {255u, 255u, 0u},
    {154u, 205u, 50u}
};

static char sv_low_(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c | 0x20) : c;
}

static bool sv_blank_(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

static void sv_skip_(SvgSlice *s, uint32_t n)
{
    s->at += n;
    s->len -= n;
}

static void sv_blanks_(const SvgDoc *d, SvgSlice *s)
{
    while (s->len != 0u && sv_blank_(d->text[s->at])) sv_skip_(s, 1u);
}

SvgSlice lnv_svg_trim_(const SvgDoc *d, SvgSlice s)
{
    sv_blanks_(d, &s);
    while (s.len != 0u && sv_blank_(d->text[s.at + s.len - 1u])) --s.len;
    return s;
}

void lnv_svg_commas_(const SvgDoc *d, SvgSlice *s)
{
    sv_blanks_(d, s);
    if (s->len != 0u && d->text[s->at] == ',') {
        sv_skip_(s, 1u);
        sv_blanks_(d, s);
    }
}

/* Is `lower` at the beginning, in any case? Then it is behind it. */
static bool sv_take_(const SvgDoc *d, SvgSlice *s, const char *lower)
{
    const uint32_t n = (uint32_t)strlen(lower);
    uint32_t i;
    if (s->len < n) return false;
    for (i = 0u; i < n; ++i) {
        if (sv_low_(d->text[s->at + i]) != lower[i]) return false;
    }
    sv_skip_(s, n);
    return true;
}

bool lnv_svg_same_(const SvgDoc *d, SvgSlice s, const char *lower)
{
    s = lnv_svg_trim_(d, s);
    return sv_take_(d, &s, lower) && s.len == 0u;
}

uint32_t lnv_svg_word_(const SvgDoc *d, SvgSlice s, const char *words, uint32_t none)
{
    uint32_t index;
    s = lnv_svg_trim_(d, s);
    for (index = 0u; *words != '\0'; ++index) {
        const uint32_t n = (uint32_t)(strchr(words, ' ') - words);
        uint32_t i = 0u;
        while (i < n && n == s.len && sv_low_(d->text[s.at + i]) == words[i]) ++i;
        if (i == n) return index;
        words += n + 1u;
    }
    return none;
}

/* ==== Numbers and lengths ====================================================================== */

bool lnv_svg_number_(const SvgDoc *d, SvgSlice *s, double *out)
{
    size_t n = 0u;
    const char *p;
    sv_blanks_(d, s);
    p = d->text + s->at;
    (void)lnv_parse_f64(p, s->len, out, &n);
    if (n == 0u) return false;
    /* "5." is no number in the grammar, but it is in files. */
    if (n < s->len && p[n] == '.' && memchr(p, '.', n) == NULL && memchr(p, 'e', n) == NULL && memchr(p, 'E', n) == NULL) ++n;
    sv_skip_(s, (uint32_t)n);
    return true;
}

bool lnv_svg_length_(const SvgDoc *d, SvgSlice *s, double whole, double *out)
{
    static const char *const units[] = {"px", "pt", "pc", "mm", "cm", "in", "em", "rem", "ex"};
    static const double sizes[] = {1.0, 96.0 / 72.0, 16.0, 96.0 / 25.4, 96.0 / 2.54, 96.0, 16.0, 16.0, 8.0};
    uint32_t i;
    if (!lnv_svg_number_(d, s, out)) return false;
    if (sv_take_(d, s, "%")) {
        *out *= whole / 100.0;
        return true;
    }
    if (s->len == 0u || sv_low_(d->text[s->at]) < 'a' || sv_low_(d->text[s->at]) > 'z') return true;
    for (i = 0u; i < LNV_ARRAY_COUNT(units); ++i) {
        if (sv_take_(d, s, units[i])) {
            *out *= sizes[i];
            return s->len == 0u || sv_low_(d->text[s->at]) < 'a' || sv_low_(d->text[s->at]) > 'z';
        }
    }
    return false;
}

bool lnv_svg_share_(const SvgDoc *d, SvgSlice s, float *out)
{
    double v;
    if (!lnv_svg_number_(d, &s, &v)) return false;
    if (sv_take_(d, &s, "%")) v /= 100.0;
    sv_blanks_(d, &s);
    if (s.len != 0u) return false;
    *out = v >= 1.0 ? 1.0f : v > 0.0 ? (float)v : 0.0f;
    return true;
}

/* ==== Colors ================================================================================== */

static float sv_unit_(double v)
{
    return v >= 1.0 ? 1.0f : v > 0.0 ? (float)v : 0.0f;
}

static uint8_t sv_byte_(double v)
{
    return (uint8_t)(sv_unit_(v) * 255.0f + 0.5f);
}

static bool sv_hex_(const SvgDoc *d, SvgSlice s, SvgColor *out)
{
    uint8_t v[8];
    uint32_t i;
    if (s.len != 3u && s.len != 4u && s.len != 6u && s.len != 8u) return false;
    for (i = 0u; i < s.len; ++i) {
        const char c = sv_low_(d->text[s.at + i]);
        if (c >= '0' && c <= '9') v[i] = (uint8_t)(c - '0');
        else if (c >= 'a' && c <= 'f') v[i] = (uint8_t)(c - 'a' + 10);
        else return false;
    }
    if (s.len <= 4u) {
        for (i = 0u; i < 3u; ++i) out->rgb[i] = (uint8_t)(v[i] * 17u);
        if (s.len == 4u) out->alpha = (float)v[3] / 15.0f;
    } else {
        for (i = 0u; i < 3u; ++i) out->rgb[i] = (uint8_t)(v[i * 2u] * 16u + v[i * 2u + 1u]);
        if (s.len == 8u) out->alpha = (float)(v[6] * 16u + v[7]) / 255.0f;
    }
    return true;
}

/* CSS Color 4 §7.1 */
static double sv_hue_(double h, double s, double l, double n)
{
    const double k = fmod(n + h / 30.0, 12.0);
    const double a = s * (l < 0.5 ? l : 1.0 - l);
    const double least = k - 3.0 < 9.0 - k ? k - 3.0 : 9.0 - k;
    return l - a * (least < -1.0 ? -1.0 : least > 1.0 ? 1.0 : least);
}

/* The unit of an angle: `v` becomes degrees. */
static void sv_angle_(const SvgDoc *d, SvgSlice *s, double *v)
{
    static const char *const units[] = {"deg", "grad", "rad", "turn"};
    static const double sizes[] = {1.0, 0.9, 180.0 / SVG_PI, 360.0};
    uint32_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(units); ++i) {
        if (!sv_take_(d, s, units[i])) continue;
        *v *= sizes[i];
        return;
    }
}

/* What stands behind `rgb(`, `hsl(` and the two with an a. */
static bool sv_function_(const SvgDoc *d, SvgSlice s, bool hsl, SvgColor *out)
{
    double v[4] = {0.0, 0.0, 0.0, 1.0};
    uint32_t n = 0u, i;
    for (;;) {
        if (n == 4u || !lnv_svg_number_(d, &s, &v[n])) return false;
        if (hsl && n == 0u) sv_angle_(d, &s, &v[n]);
        else if (sv_take_(d, &s, "%")) v[n] /= 100.0;
        else if (n < 3u) v[n] /= hsl ? 100.0 : 255.0;
        ++n;
        sv_blanks_(d, &s);
        if (sv_take_(d, &s, ")")) break;
        if (!sv_take_(d, &s, ",")) (void)sv_take_(d, &s, "/");
    }
    if (n < 3u || s.len != 0u) return false;
    if (hsl) {
        const double sat = (double)sv_unit_(v[1]), light = (double)sv_unit_(v[2]);
        double hue = fmod(v[0], 360.0);
        if (!(hue >= 0.0)) hue = hue + 360.0;   /* no number: caught below, sv_unit_ makes it 0 */
        v[0] = sv_hue_(hue, sat, light, 0.0);
        v[1] = sv_hue_(hue, sat, light, 8.0);
        v[2] = sv_hue_(hue, sat, light, 4.0);
    }
    for (i = 0u; i < 3u; ++i) out->rgb[i] = sv_byte_(v[i]);
    out->alpha = sv_unit_(v[3]);
    return true;
}

bool lnv_svg_color_(const SvgDoc *d, SvgSlice s, SvgColor *out)
{
    uint32_t i;
    s = lnv_svg_trim_(d, s);
    memset(out, 0, sizeof(*out));
    out->alpha = 1.0f;
    if (sv_take_(d, &s, "#")) return sv_hex_(d, s, out);
    if (sv_take_(d, &s, "rgba(") || sv_take_(d, &s, "rgb(")) return sv_function_(d, s, false, out);
    if (sv_take_(d, &s, "hsla(") || sv_take_(d, &s, "hsl(")) return sv_function_(d, s, true, out);
    if (lnv_svg_same_(d, s, "currentcolor")) {
        out->current = true;
        return true;
    }
    if (lnv_svg_same_(d, s, "transparent")) {
        out->alpha = 0.0f;
        return true;
    }
    i = lnv_svg_word_(d, s, k_color_names_, SVG_NONE);
    if (i == SVG_NONE) return false;
    memcpy(out->rgb, k_color_values_[i], 3u);
    return true;
}

/* ==== Transforms and boxes ==================================================================== */

SvgXf lnv_svg_xf_make_(double a, double b, double c, double dd, double e, double f)
{
    SvgXf xf;
    xf.m[0] = a;
    xf.m[1] = b;
    xf.m[2] = c;
    xf.m[3] = dd;
    xf.m[4] = e;
    xf.m[5] = f;
    return xf;
}

SvgXf lnv_svg_xf_mul_(const SvgXf *o, const SvgXf *i)
{
    const double *p = o->m, *q = i->m;
    return lnv_svg_xf_make_(p[0] * q[0] + p[2] * q[1], p[1] * q[0] + p[3] * q[1], p[0] * q[2] + p[2] * q[3], p[1] * q[2] + p[3] * q[3],
                       p[0] * q[4] + p[2] * q[5] + p[4], p[1] * q[4] + p[3] * q[5] + p[5]);
}

LnvVec2 lnv_svg_xf_point_(const SvgXf *xf, double x, double y)
{
    LnvVec2 v;
    v.x = (float)(xf->m[0] * x + xf->m[2] * y + xf->m[4]);
    v.y = (float)(xf->m[1] * x + xf->m[3] * y + xf->m[5]);
    return v;
}

bool lnv_svg_xf_fits_(const SvgXf *xf)
{
    uint32_t i;
    for (i = 0u; i < 6u; ++i) {
        if (!(fabs(xf->m[i]) <= (double)LNV_LNVD_MAX_COORD)) return false;
    }
    return true;
}

void lnv_svg_box_add_(SvgBox *b, SvgBox more)
{
    if (more.x0 > more.x1 || more.y0 > more.y1) return;
    b->x0 = lnv_minf(b->x0, more.x0);
    b->y0 = lnv_minf(b->y0, more.y0);
    b->x1 = lnv_maxf(b->x1, more.x1);
    b->y1 = lnv_maxf(b->y1, more.y1);
}

SvgBox lnv_svg_box_common_(SvgBox a, SvgBox b)
{
    a.x0 = lnv_maxf(a.x0, b.x0);
    a.y0 = lnv_maxf(a.y0, b.y0);
    a.x1 = lnv_minf(a.x1, b.x1);
    a.y1 = lnv_minf(a.y1, b.y1);
    return a.x0 < a.x1 && a.y0 < a.y1 ? a : svg_box_none();
}

static void sv_box_point_(SvgBox *b, LnvVec2 p)
{
    SvgBox one;
    one.x0 = one.x1 = p.x;
    one.y0 = one.y1 = p.y;
    lnv_svg_box_add_(b, one);
}

SvgBox lnv_svg_xf_box_(const SvgXf *xf, SvgBox box)
{
    SvgBox out = svg_box_none();
    if (box.x0 > box.x1) return out;
    sv_box_point_(&out, lnv_svg_xf_point_(xf, (double)box.x0, (double)box.y0));
    sv_box_point_(&out, lnv_svg_xf_point_(xf, (double)box.x1, (double)box.y0));
    sv_box_point_(&out, lnv_svg_xf_point_(xf, (double)box.x0, (double)box.y1));
    sv_box_point_(&out, lnv_svg_xf_point_(xf, (double)box.x1, (double)box.y1));
    return out;
}

bool lnv_svg_transform_(const SvgDoc *d, SvgSlice s, SvgXf *out)
{
    static const uint8_t least[] = {6u, 1u, 1u, 1u, 1u, 1u}, most[] = {6u, 2u, 2u, 3u, 1u, 1u};
    SvgXf all = lnv_svg_xf_make_(1.0, 0.0, 0.0, 1.0, 0.0, 0.0);
    s = lnv_svg_trim_(d, s);
    if (lnv_svg_same_(d, s, "none")) s.len = 0u;
    while (s.len != 0u) {
        double v[6] = {0.0, 0.0, 0.0, 0.0, 0.0, 0.0};
        SvgSlice name = s;
        SvgXf one;
        uint32_t kind, n = 0u;
        const char *open = (const char *)memchr(d->text + s.at, '(', s.len);
        if (open == NULL) return false;
        name.len = (uint32_t)(open - (d->text + s.at));
        kind = lnv_svg_word_(d, name, "matrix translate scale rotate skewx skewy ", SVG_NONE);
        if (kind == SVG_NONE) return false;
        sv_skip_(&s, name.len + 1u);
        for (;;) {
            sv_blanks_(d, &s);
            if (sv_take_(d, &s, ")")) break;
            if (n == most[kind] || !lnv_svg_number_(d, &s, &v[n])) return false;
            if (kind == 1u || (kind == 3u && n != 0u)) (void)sv_take_(d, &s, "px");
            if (kind >= 4u || (kind == 3u && n == 0u)) sv_angle_(d, &s, &v[n]);
            ++n;
            lnv_svg_commas_(d, &s);
        }
        if (n < least[kind] || (kind == 3u && n == 2u)) return false;
        if (kind == 0u) {
            one = lnv_svg_xf_make_(v[0], v[1], v[2], v[3], v[4], v[5]);
        } else if (kind == 1u) {
            one = lnv_svg_xf_make_(1.0, 0.0, 0.0, 1.0, v[0], v[1]);
        } else if (kind == 2u) {
            one = lnv_svg_xf_make_(v[0], 0.0, 0.0, n == 1u ? v[0] : v[1], 0.0, 0.0);
        } else if (kind == 3u) {
            const double turn = fmod(v[0], 360.0) * (SVG_PI / 180.0);
            const double co = cos(turn), si = sin(turn);
            one = lnv_svg_xf_make_(co, si, -si, co, v[1] - co * v[1] + si * v[2], v[2] - si * v[1] - co * v[2]);
        } else {
            const double lean = tan(fmod(v[0], 180.0) * (SVG_PI / 180.0));
            one = lnv_svg_xf_make_(1.0, kind == 5u ? lean : 0.0, kind == 4u ? lean : 0.0, 1.0, 0.0, 0.0);
        }
        all = lnv_svg_xf_mul_(&all, &one);
        lnv_svg_commas_(d, &s);
    }
    *out = all;
    return true;
}

/* ==== Paths =================================================================================== */

void lnv_svg_pen_begin_(SvgDoc *d, SvgPen *p)
{
    memset(p, 0, sizeof(*p));
    p->path.verb = (uint32_t)d->verbs.count;
    p->path.point = (uint32_t)d->points.count;
    p->path.box = svg_box_none();
}

/* `n` points, x y x y: a verb of the path. */
static void sv_put_(SvgDoc *d, SvgPen *p, LnvPathVerb verb, const double *xy, uint32_t n)
{
    LnvVec2 *points;
    LnvPathVerb *v;
    uint32_t i;
    for (i = 0u; i < n * 2u; ++i) {
        if (!(fabs(xy[i]) <= (double)LNV_LNVD_MAX_COORD)) p->bad = true;
        if (xy[i] != ((i & 1u) == 0u ? p->sx : p->sy)) p->moved = true;
    }
    if (p->path.points + n > SVG_MAX_PATH_POINTS || p->path.verbs >= SVG_MAX_PATH_POINTS) p->bad = true;
    if (p->bad || d->result != LNV_OK) return;
    if (d->points.count + n > d->limits.max_points || d->verbs.count >= (size_t)d->limits.max_points * 2u) {
        (void)lnv_svg_fail_(d, LNV_ERR_LIMIT_EXCEEDED, "there are more points than LnvSvgLimits::max_points", SVG_NONE);
        return;
    }
    v = (LnvPathVerb *)lnv_svg_add_(d, &d->verbs, 1u);
    if (v == NULL) return;
    *v = verb;
    p->path.verbs++;
    if (n == 0u) return;
    points = (LnvVec2 *)lnv_svg_add_(d, &d->points, n);
    if (points == NULL) return;
    for (i = 0u; i < n; ++i) {
        points[i].x = (float)xy[i * 2u];
        points[i].y = (float)xy[i * 2u + 1u];
    }
    p->path.points += n;
    sv_box_point_(&p->path.box, points[n - 1u]);
}

static void sv_begin_(SvgDoc *d, SvgPen *p)
{
    double at[2];
    if (p->open) return;
    at[0] = p->sx = p->x;
    at[1] = p->sy = p->y;
    p->moved = false;
    p->open = true;
    sv_put_(d, p, LNV_PATH_MOVE_TO, at, 1u);
}

static void sv_at_(SvgPen *p, double x, double y)
{
    p->x = x;
    p->y = y;
}

void lnv_svg_pen_move_(SvgPen *p, double x, double y)
{
    sv_at_(p, x, y);
    p->sx = x;
    p->sy = y;
    p->open = false;
}

void lnv_svg_pen_line_(SvgDoc *d, SvgPen *p, double x, double y)
{
    double to[2];
    sv_begin_(d, p);
    to[0] = x;
    to[1] = y;
    sv_put_(d, p, LNV_PATH_LINE_TO, to, 1u);
    sv_at_(p, x, y);
}

static double sv_cubic_at_(const double *v, double t)
{
    const double u = 1.0 - t;
    return u * u * u * v[0] + 3.0 * u * u * t * v[2] + 3.0 * u * t * t * v[4] + t * t * t * v[6];
}

/* The box around a curve is where it turns back: both roots of the derivative, for x and for y. v: x y of four points. */
static void sv_curve_box_(SvgBox *box, const double *v)
{
    uint32_t axis, i;
    for (axis = 0u; axis < 2u; ++axis) {
        const double *w = v + axis;
        const double a = w[6] - 3.0 * w[4] + 3.0 * w[2] - w[0], b = 2.0 * (w[4] - 2.0 * w[2] + w[0]), c = w[2] - w[0];
        const double q = b * b - 4.0 * a * c;
        double t[2] = {-1.0, -1.0};
        if (fabs(a) < 1e-12) {
            if (b != 0.0) t[0] = -c / b;
        } else if (q >= 0.0) {
            t[0] = (-b + sqrt(q)) / (2.0 * a);
            t[1] = (-b - sqrt(q)) / (2.0 * a);
        }
        for (i = 0u; i < 2u; ++i) {
            if (t[i] > 0.0 && t[i] < 1.0) {
                LnvVec2 at;
                at.x = (float)sv_cubic_at_(v, t[i]);
                at.y = (float)sv_cubic_at_(v + 1, t[i]);
                sv_box_point_(box, at);
            }
        }
    }
}

void lnv_svg_pen_cubic_(SvgDoc *d, SvgPen *p, double ax, double ay, double bx, double by, double x, double y)
{
    double v[8];
    sv_begin_(d, p);
    v[0] = p->x;
    v[1] = p->y;
    v[2] = ax;
    v[3] = ay;
    v[4] = bx;
    v[5] = by;
    v[6] = x;
    v[7] = y;
    sv_put_(d, p, LNV_PATH_CUBIC_TO, v + 2, 3u);
    if (!p->bad) sv_curve_box_(&p->path.box, v);
    sv_at_(p, x, y);
}

void lnv_svg_pen_quad_(SvgDoc *d, SvgPen *p, double cx, double cy, double x, double y)
{
    double v[8];
    sv_begin_(d, p);
    v[0] = p->x;
    v[1] = p->y;
    v[2] = cx;
    v[3] = cy;
    v[4] = x;
    v[5] = y;
    sv_put_(d, p, LNV_PATH_QUAD_TO, v + 2, 2u);
    v[2] = v[0] + (cx - v[0]) * 2.0 / 3.0;
    v[3] = v[1] + (cy - v[1]) * 2.0 / 3.0;
    v[4] = x + (cx - x) * 2.0 / 3.0;
    v[5] = y + (cy - y) * 2.0 / 3.0;
    v[6] = x;
    v[7] = y;
    if (!p->bad) sv_curve_box_(&p->path.box, v);
    sv_at_(p, x, y);
}

/* SVG 2 §B.2.4 and §B.2.5: from the two ends to the center, and then a cubic for at most a quarter of the ellipse each. */
void lnv_svg_pen_arc_(SvgDoc *d, SvgPen *p, double rx, double ry, double degrees, bool large, bool sweep, double x, double y)
{
    const double turn = fmod(degrees, 360.0) * (SVG_PI / 180.0), co = cos(turn), si = sin(turn);
    const double hx = (p->x - x) / 2.0, hy = (p->y - y) / 2.0;
    const double px = co * hx + si * hy, py = co * hy - si * hx;
    double over, root, cx, cy, first, whole, step, k;
    uint32_t i, n;
    if (p->x == x && p->y == y) return;
    rx = fabs(rx);
    ry = fabs(ry);
    if (!(rx > 1e-9) || !(ry > 1e-9) || !(rx <= (double)LNV_LNVD_MAX_COORD) || !(ry <= (double)LNV_LNVD_MAX_COORD) || !(fabs(x) + fabs(y) < 1e9) || !(fabs(p->x) + fabs(p->y) < 1e9)) {
        lnv_svg_pen_line_(d, p, x, y);
        return;
    }
    over = (px * px) / (rx * rx) + (py * py) / (ry * ry);
    if (over > 1.0) {
        rx *= sqrt(over);
        ry *= sqrt(over);
        over = 1.0;
    }
    root = sqrt((1.0 - over) / over) * (large == sweep ? -1.0 : 1.0);
    cx = root * rx * py / ry;
    cy = -root * ry * px / rx;
    first = atan2((py - cy) / ry, (px - cx) / rx);
    whole = atan2((-py - cy) / ry, (-px - cx) / rx) - first;
    if (sweep && whole < 0.0) whole += 2.0 * SVG_PI;
    if (!sweep && whole > 0.0) whole -= 2.0 * SVG_PI;
    if (!(fabs(whole) < 7.0)) {        /* not a number: ends so close to each other that the square of the distance is 0 */
        lnv_svg_pen_line_(d, p, x, y);
        return;
    }
    n = (uint32_t)ceil(fabs(whole) / (SVG_PI / 2.0) - 1e-6);
    if (n == 0u) n = 1u;
    if (n > 4u) n = 4u;
    step = whole / (double)n;
    k = 4.0 / 3.0 * tan(step / 4.0);
    {
        const SvgXf to = lnv_svg_xf_make_(co * rx, si * rx, -si * ry, co * ry, co * cx - si * cy + (p->x + x) / 2.0, si * cx + co * cy + (p->y + y) / 2.0);
        const double *m = to.m;
        for (i = 0u; i < n; ++i) {
            const double a = first + step * (double)i, b = a + step;
            const double ux = cos(a) - k * sin(a), uy = sin(a) + k * cos(a), vx = cos(b) + k * sin(b), vy = sin(b) - k * cos(b);
            const bool last = i + 1u == n;
            lnv_svg_pen_cubic_(d, p, m[0] * ux + m[2] * uy + m[4], m[1] * ux + m[3] * uy + m[5], m[0] * vx + m[2] * vy + m[4], m[1] * vx + m[3] * vy + m[5],
                          last ? x : m[0] * cos(b) + m[2] * sin(b) + m[4], last ? y : m[1] * cos(b) + m[3] * sin(b) + m[5]);
        }
    }
}

void lnv_svg_pen_close_(SvgDoc *d, SvgPen *p)
{
    if (!p->open) return;
    if (p->moved) sv_put_(d, p, LNV_PATH_CLOSE, NULL, 0u);      /* else it is a dot, if the ends of the line are round or square */
    lnv_svg_pen_move_(p, p->sx, p->sy);
}

uint32_t lnv_svg_pen_end_(SvgDoc *d, SvgPen *p)
{
    SvgPath *out = NULL;
    if (d->result == LNV_OK && !p->bad && p->path.verbs != 0u) out = (SvgPath *)lnv_svg_add_(d, &d->paths, 1u);
    if (out == NULL) {
        d->verbs.count = p->path.verb;
        d->points.count = p->path.point;
        return 0u;
    }
    *out = p->path;
    return (uint32_t)d->paths.count;
}

bool lnv_svg_path_data_(SvgDoc *d, SvgPen *p, SvgSlice s)
{
    static const char commands[] = "mlhvcsqtaz";
    static const uint8_t numbers[] = {2u, 2u, 1u, 1u, 6u, 4u, 4u, 2u, 7u, 0u};
    double hx = 0.0, hy = 0.0;         /* the last control point, for s and t */
    char kind = '\0', last = '\0';     /* small letters */
    bool relative = false;
    for (;;) {
        double v[7] = {0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0};
        const double x = p->x, y = p->y;
        const char *found;
        char c;
        uint32_t i, n;
        lnv_svg_commas_(d, &s);
        if (s.len == 0u) return true;
        if (d->result != LNV_OK || p->bad) return true;
        c = sv_low_(d->text[s.at]);
        found = (const char *)memchr(commands, c, sizeof(commands) - 1u);
        if (found != NULL) {
            if (kind == '\0' && c != 'm') return false;
            kind = c;
            relative = d->text[s.at] == c;
            sv_skip_(&s, 1u);
        } else {
            if (kind == '\0' || kind == 'z') return false;
            if (kind == 'm') kind = 'l';
            found = (const char *)memchr(commands, kind, sizeof(commands) - 1u);
        }
        n = numbers[found - commands];
        for (i = 0u; i < n; ++i) {
            if (i != 0u) lnv_svg_commas_(d, &s);
            if (kind == 'a' && (i == 3u || i == 4u)) {   /* "a1 1 0 01 5 5": the flags need nothing between them */
                sv_blanks_(d, &s);
                if (s.len == 0u || (d->text[s.at] != '0' && d->text[s.at] != '1')) return false;
                v[i] = d->text[s.at] == '1' ? 1.0 : 0.0;
                sv_skip_(&s, 1u);
            } else if (!lnv_svg_number_(d, &s, &v[i])) {
                return false;
            }
        }
        if (relative) {
            if (kind == 'v') {
                v[0] += y;
            } else if (kind == 'a') {
                v[5] += x;
                v[6] += y;
            } else {
                for (i = 0u; i < n; ++i) v[i] += (i & 1u) == 0u ? x : y;
            }
        }
        if (kind == 'm') {
            lnv_svg_pen_move_(p, v[0], v[1]);
        } else if (kind == 'l') {
            lnv_svg_pen_line_(d, p, v[0], v[1]);
        } else if (kind == 'h') {
            lnv_svg_pen_line_(d, p, v[0], y);
        } else if (kind == 'v') {
            lnv_svg_pen_line_(d, p, x, v[0]);
        } else if (kind == 'c') {
            lnv_svg_pen_cubic_(d, p, v[0], v[1], v[2], v[3], v[4], v[5]);
            hx = v[2];
            hy = v[3];
        } else if (kind == 's') {
            const bool smooth = last == 'c' || last == 's';
            lnv_svg_pen_cubic_(d, p, smooth ? 2.0 * x - hx : x, smooth ? 2.0 * y - hy : y, v[0], v[1], v[2], v[3]);
            hx = v[0];
            hy = v[1];
        } else if (kind == 'q') {
            lnv_svg_pen_quad_(d, p, v[0], v[1], v[2], v[3]);
            hx = v[0];
            hy = v[1];
        } else if (kind == 't') {
            const bool smooth = last == 'q' || last == 't';
            hx = smooth ? 2.0 * x - hx : x;
            hy = smooth ? 2.0 * y - hy : y;
            lnv_svg_pen_quad_(d, p, hx, hy, v[0], v[1]);
        } else if (kind == 'a') {
            lnv_svg_pen_arc_(d, p, v[0], v[1], v[2], v[3] != 0.0, v[4] != 0.0, v[5], v[6]);
        } else {
            if (last == 'm') lnv_svg_pen_line_(d, p, x, y);
            lnv_svg_pen_close_(d, p);
        }
        last = kind;
    }
}
