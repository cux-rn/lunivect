/*
 * Lunivect Render2D - drawings (RFC-0056 §2): what lnv_drawing_create checks, and how it is played on a canvas. Playing believes
 * all of the data, so whatever is not checked here is a hole.
 * SPDX-License-Identifier: MIT
 */
#include "drawing_internal.h"
#include "render2d_internal.h"

#include <math.h>
#include <string.h>

static uint32_t lnvd_u32_(const uint8_t *base, uint32_t at)
{
    uint32_t v;
    memcpy(&v, base + at, sizeof(v));
    return v;
}

static float lnvd_float_(uint32_t bits)
{
    float f;
    memcpy(&f, &bits, sizeof(f));
    return f;
}

static LnvRect lnvd_rect_(const uint32_t *w)
{
    return lnv_rect(lnvd_float_(w[0]), lnvd_float_(w[1]), lnvd_float_(w[2]), lnvd_float_(w[3]));
}

/* ==== Checking ================================================================================ */

typedef struct LnvdCheck_ {
    LnvDrawingData_ *d;
    uint32_t points, verbs, stops, dashes;   /* how many there are */
    uint32_t walk;                           /* points and verbs of all commands so far */
    uint32_t needs;
    bool current;
    uint32_t at;                             /* the word that is looked at */
} LnvdCheck_;

static LnvResult lnvd_bad_(const LnvdCheck_ *k, const char *what)
{
    return lnv_context_fail(k->d->ctx, LNV_ERR_INVALID_DATA, "lnv_drawing_create: broken data: %s in the command at word %u", what, (unsigned)k->at);
}

/* No sum: `first + count` could wrap around. */
static bool lnvd_inside_(uint32_t first, uint32_t count, uint32_t total)
{
    return count <= total && first <= total - count;
}

/* false for NaN too */
static bool lnvd_numbers_(const uint32_t *w, uint32_t count, float least)
{
    uint32_t i;
    for (i = 0u; i < count; ++i) {
        float v = lnvd_float_(w[i]);
        if (!(v >= least && v <= LNV_LNVD_MAX_COORD)) return false;
    }
    return true;
}

static bool lnvd_box_(const uint32_t *w)
{
    return lnvd_numbers_(w, 2u, -LNV_LNVD_MAX_COORD) && lnvd_numbers_(w + 2, 2u, 0.0f);
}

static LnvPathData lnvd_path_(const LnvDrawingData_ *d, const uint32_t *w)
{
    LnvPathData p;
    p.verbs = d->verbs + w[0];
    p.verb_count = w[1];
    p.points = d->points + w[2];
    p.point_count = w[3];
    return p;
}

static LnvResult lnvd_check_path_(LnvdCheck_ *k, const uint32_t *w)
{
    LnvPathData path;
    uint32_t i;
    if (w[1] == 0u || !lnvd_inside_(w[0], w[1], k->verbs) || !lnvd_inside_(w[2], w[3], k->points)) return lnvd_bad_(k, "a path that is not there");
    if (w[3] > LNV_CANVAS_MAX_PATH_POINTS || w[1] > LNV_CANVAS_MAX_PATH_POINTS * 2u) {   /* the canvas takes no more of either */
        return lnv_context_fail(k->d->ctx, LNV_ERR_LIMIT_EXCEEDED, "lnv_drawing_create: a path with %u points and %u verbs (at most %u points)", (unsigned)w[3],
                                (unsigned)w[1], (unsigned)LNV_CANVAS_MAX_PATH_POINTS);
    }
    /* Before the path is read: a few bytes can name a large path many thousand times */
    if (w[1] > LNV_LNVD_MAX_WALK - k->walk || w[3] > LNV_LNVD_MAX_WALK - k->walk - w[1]) {
        return lnv_context_fail(k->d->ctx, LNV_ERR_LIMIT_EXCEEDED, "lnv_drawing_create: all paths together have more than %u points and verbs",
                                (unsigned)LNV_LNVD_MAX_WALK);
    }
    k->walk += w[1] + w[3];
    path = lnvd_path_(k->d, w);
    if (path.verbs[0] != LNV_PATH_MOVE_TO || lnv_path_validate(&path) != LNV_OK) return lnvd_bad_(k, "a path that is no path");
    for (i = 0u; i < path.point_count; ++i) {
        if (!(fabsf(path.points[i].x) <= LNV_LNVD_MAX_COORD && fabsf(path.points[i].y) <= LNV_LNVD_MAX_COORD)) return lnvd_bad_(k, "a point that is too far away");
    }
    return LNV_OK;
}

/* The words of a paint of this kind; 0: there is no such kind. */
static uint32_t lnvd_paint_words_(uint32_t kind)
{
    static const uint8_t k_words[LNV_LNVD_PAINT_COUNT] = {2u, 2u, 8u, 13u};
    return kind < LNV_LNVD_PAINT_COUNT ? k_words[kind] : 0u;
}

static bool lnvd_is_identity_(const uint32_t *w)
{
    static const float k_is[6] = {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
    uint32_t i;
    for (i = 0u; i < 6u; ++i) {
        if (lnvd_float_(w[i]) != k_is[i]) return false;
    }
    return true;
}

/* `part`: what a stretched radial gradient needs, LNV_LNVD_NEEDS_FILLS or _STROKES. */
static LnvResult lnvd_check_paint_(LnvdCheck_ *k, const uint32_t *w, uint32_t part)
{
    uint32_t count, i;
    float last = 0.0f;
    if (w[0] == LNV_LNVD_PAINT_COLOR) return LNV_OK;
    if (w[0] == LNV_LNVD_PAINT_CURRENT) {
        k->current = true;
        return w[1] <= 255u ? LNV_OK : lnvd_bad_(k, "a wrong color");
    }
    count = w[2] & 0xFFu;
    if (count < 2u || count > LNV_CANVAS_MAX_GRADIENT_STOPS || w[2] >> 8 > LNV_GRADIENT_REFLECT || !lnvd_inside_(w[1], count, k->stops) || w[3] >> count != 0u) {
        return lnvd_bad_(k, "a wrong gradient");
    }
    for (i = 0u; i < count; ++i) {
        float offset = k->d->stops[w[1] + i].offset;
        if (!(offset >= last && offset <= 1.0f)) return lnvd_bad_(k, "a gradient whose stops are out of order");
        last = offset;
    }
    if (w[3] != 0u) k->current = true;
    if (w[0] == LNV_LNVD_PAINT_LINEAR) return lnvd_numbers_(w + 4, 4u, -LNV_LNVD_MAX_COORD) ? LNV_OK : lnvd_bad_(k, "a wrong number");
    if (!lnvd_numbers_(w + 4, 3u, -LNV_LNVD_MAX_COORD) || !(lnvd_float_(w[6]) > 0.0f) || !lnvd_numbers_(w + 7, 6u, -LNV_LNVD_MAX_COORD)) {
        return lnvd_bad_(k, "a wrong number");
    }
    if (!lnvd_is_identity_(w + 7)) k->needs |= part;
    return LNV_OK;
}

/* Words of a command without its paint; bit 7: a paint follows. */
static const uint8_t k_lnvd_words_[LNV_LNVD_OP_COUNT] = {0u, 7u, 5u, 6u, 6u, 5u, 2u, 1u, 0x80u | 6u, 0x80u | 8u, 0x80u | 11u, 0x80u | 9u, 0x80u | 5u};

static LnvResult lnvd_check_stroke_(LnvdCheck_ *k, const uint32_t *w, bool dashed)
{
    if (!lnvd_numbers_(w, 1u, 0.0f) || (w[1] & 0xFFu) > LNV_STROKE_CAP_SQUARE || w[1] >> 8 > LNV_STROKE_JOIN_BEVEL || !lnvd_numbers_(w + 2, 1u, 0.0f)) {
        return lnvd_bad_(k, "a wrong line");
    }
    if (dashed) {
        uint32_t i;
        bool some = false;
        if (w[4] == 0u || w[4] > LNV_CANVAS_MAX_DASHES || !lnvd_inside_(w[3], w[4], k->dashes) || !lnvd_numbers_(w + 5, 1u, -LNV_LNVD_MAX_COORD)) {
            return lnvd_bad_(k, "wrong dashes");
        }
        for (i = 0u; i < w[4]; ++i) {
            float dash = k->d->dashes[w[3] + i];
            if (!(dash >= 0.0f && dash <= LNV_LNVD_MAX_COORD)) return lnvd_bad_(k, "wrong dashes");
            if (dash > 0.0f) some = true;
        }
        if (!some) return lnvd_bad_(k, "wrong dashes");
        k->needs |= LNV_LNVD_NEEDS_STROKES;
    }
    return LNV_OK;
}

/* One command of the right length. */
static LnvResult lnvd_check_command_(LnvdCheck_ *k, uint32_t op, const uint32_t *w)
{
    LnvResult r = LNV_OK;
    switch (op) {
    case LNV_LNVD_TRANSFORM: return lnvd_numbers_(w + 1, 6u, -LNV_LNVD_MAX_COORD) ? LNV_OK : lnvd_bad_(k, "a wrong number");
    case LNV_LNVD_LAYER:
        if (!(lnvd_numbers_(w + 5, 1u, 0.0f) && lnvd_float_(w[5]) <= 1.0f)) return lnvd_bad_(k, "a wrong opacity");
        return lnvd_box_(w + 1) ? LNV_OK : lnvd_bad_(k, "a wrong rectangle");
    case LNV_LNVD_CLIP_RECT:
    case LNV_LNVD_MASKED:
    case LNV_LNVD_FILL_ELLIPSE: return lnvd_box_(w + 1) ? LNV_OK : lnvd_bad_(k, "a wrong rectangle");
    case LNV_LNVD_FILL_RECT:
        return lnvd_box_(w + 1) && lnvd_numbers_(w + 5, 4u, 0.0f) ? LNV_OK : lnvd_bad_(k, "a wrong rectangle");
    case LNV_LNVD_MASK: return w[1] <= 1u ? LNV_OK : lnvd_bad_(k, "a wrong mask");
    case LNV_LNVD_CLIP_PATH:
    case LNV_LNVD_FILL_PATH:
        if (w[5] > LNV_FILL_EVEN_ODD) return lnvd_bad_(k, "a wrong fill rule");
        return lnvd_check_path_(k, w + 1);
    case LNV_LNVD_STROKE_PATH:
    case LNV_LNVD_STROKE_DASHED:
        r = lnvd_check_stroke_(k, w + 5, op == LNV_LNVD_STROKE_DASHED);
        return r == LNV_OK ? lnvd_check_path_(k, w + 1) : r;
    default: return LNV_OK;
    }
}

static LnvResult lnvd_check_commands_(LnvdCheck_ *k)
{
    LnvDrawingData_ *d = k->d;
    uint8_t open[LNV_LNVD_MAX_DEPTH];
    uint32_t depth = 0u, layers = 0u, places = 0u;   /* `places` on the stack: MASK takes one that is not in `open` */
    uint32_t words;
    for (k->at = 0u; k->at < d->command_words; k->at += words) {
        const uint32_t *w = d->commands + k->at;
        const uint32_t left = d->command_words - k->at, op = w[0] & 0xFFu;
        uint32_t paint = 0u;
        LnvResult r;
        words = w[0] >> 8;
        if (op == 0u || op >= LNV_LNVD_OP_COUNT) return lnvd_bad_(k, "nothing that is known");
        paint = k_lnvd_words_[op] & 0x7Fu;
        if ((k_lnvd_words_[op] & 0x80u) != 0u) {
            uint32_t more = paint < left ? lnvd_paint_words_(w[paint]) : 0u;
            if (more == 0u || words != paint + more) return lnvd_bad_(k, "a wrong length");
        } else if (words != paint) {
            return lnvd_bad_(k, "a wrong length");
        }
        if (words > left) return lnvd_bad_(k, "a wrong length");
        r = lnvd_check_command_(k, op, w);
        if (r == LNV_OK && (k_lnvd_words_[op] & 0x80u) != 0u) r = lnvd_check_paint_(k, w + paint, op == LNV_LNVD_STROKE_PATH || op == LNV_LNVD_STROKE_DASHED ? LNV_LNVD_NEEDS_STROKES : LNV_LNVD_NEEDS_FILLS);
        if (r != LNV_OK) return r;

        if (op == LNV_LNVD_POP) {
            if (depth == 0u || open[depth - 1u] == LNV_LNVD_MASKED) return lnvd_bad_(k, "an end without a beginning");
            --depth;
            --places;
            if (open[depth] == LNV_LNVD_MASK) {
                --places;
                layers -= 2u;
            } else if (open[depth] == LNV_LNVD_CLIP_PATH || open[depth] == LNV_LNVD_LAYER) {
                --layers;
            }
        } else if (op < LNV_LNVD_POP) {
            if (op == LNV_LNVD_MASK) {
                if (depth == 0u || open[depth - 1u] != LNV_LNVD_MASKED) return lnvd_bad_(k, "a mask for nothing");
                open[depth - 1u] = LNV_LNVD_MASK;
                k->needs |= LNV_LNVD_NEEDS_MASKS;
            } else {
                if (depth == LNV_LNVD_MAX_DEPTH) return lnv_context_fail(d->ctx, LNV_ERR_LIMIT_EXCEEDED, "lnv_drawing_create: nested too deep");
                open[depth++] = (uint8_t)op;
            }
            ++places;
            if (op >= LNV_LNVD_CLIP_PATH) ++layers;
            if (layers > LNV_LNVD_MAX_LAYERS || places > LNV_LNVD_MAX_DEPTH) {
                return lnv_context_fail(d->ctx, LNV_ERR_LIMIT_EXCEEDED, "lnv_drawing_create: nested too deep");
            }
            if (places > d->depth) d->depth = places;
            if (layers > d->layers) d->layers = layers;
        }
    }
    if (depth != 0u) return lnvd_bad_(k, "a beginning without an end");
    return LNV_OK;
}

/* The header, and then what it says is there. `data` is aligned. */
static LnvResult lnvd_check_(LnvDrawingData_ *d, const uint8_t *data, size_t size, uint32_t parts)
{
    static const char *const k_what[5] = {"commands", "points", "verbs", "gradient stops", "dashes"};
    static const uint32_t k_size[5] = {4u, 8u, 1u, 8u, 4u};
    uint32_t count[5], version = lnvd_u32_(data, LNV_LNVD_AT_VERSION), needs = version >> 16, flags = lnvd_u32_(data, LNV_LNVD_AT_FLAGS), i;
    uint64_t total = LNV_LNVD_HEADER_SIZE;
    size_t at = LNV_LNVD_HEADER_SIZE;
    LnvdCheck_ k;
    LnvResult r;

    version &= 0xFFFFu;
    if (lnvd_u32_(data, 0u) != LNV_LNVD_MAGIC || version == 0u) return lnv_context_fail(d->ctx, LNV_ERR_INVALID_DATA, "lnv_drawing_create: this is no drawing");
    if (version > LNV_LNVD_VERSION) {
        return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "lnv_drawing_create: version %u of the format; this program knows %u", (unsigned)version,
                                (unsigned)LNV_LNVD_VERSION);
    }
    d->base.size.x = lnvd_float_(lnvd_u32_(data, LNV_LNVD_AT_WIDTH));
    d->base.size.y = lnvd_float_(lnvd_u32_(data, LNV_LNVD_AT_HEIGHT));
    if (!(d->base.size.x >= LNV_LNVD_MIN_SIZE && d->base.size.x <= LNV_LNVD_MAX_COORD && d->base.size.y >= LNV_LNVD_MIN_SIZE && d->base.size.y <= LNV_LNVD_MAX_COORD)) {
        return lnv_context_fail(d->ctx, LNV_ERR_INVALID_DATA, "lnv_drawing_create: broken data: a wrong size of the drawing");
    }
    for (i = 0u; i < 5u; ++i) {
        count[i] = lnvd_u32_(data, LNV_LNVD_AT_COUNTS + i * 4u);
        if (count[i] > size / k_size[i]) return lnv_context_fail(d->ctx, LNV_ERR_INVALID_DATA, "lnv_drawing_create: broken data: more %s than data", k_what[i]);
        total += (uint64_t)count[i] * k_size[i];   /* each is at most `size`, which is at most LNV_LNVD_MAX_SIZE */
        if (lnvd_u32_(data, LNV_LNVD_AT_COUNTS + (i + 5u) * 4u) != 0u) needs = 0xFFFFu;
    }
    total = (total + 3u) & ~(uint64_t)3u;
    if ((needs & ~(uint32_t)LNV_LNVD_NEEDS_ALL) != 0u || flags > 1u) {
        return lnv_context_fail(d->ctx, LNV_ERR_INVALID_DATA, "lnv_drawing_create: broken data: something in the header that version 1 does not have");
    }
    if (total != size || lnvd_u32_(data, LNV_LNVD_AT_SIZE) != size) {
        return lnv_context_fail(d->ctx, LNV_ERR_INVALID_DATA, "lnv_drawing_create: broken data: %u bytes, and there should be %u", (unsigned)size, (unsigned)total);
    }
    d->points = (const LnvVec2 *)(const void *)(data + at);
    at += (size_t)count[1] * 8u;
    d->stops = (const LnvGradientStop *)(const void *)(data + at);
    at += (size_t)count[3] * 8u;
    d->dashes = (const float *)(const void *)(data + at);
    at += (size_t)count[4] * 4u;
    d->commands = (const uint32_t *)(const void *)(data + at);
    at += (size_t)count[0] * 4u;
    d->command_words = count[0];
    d->verbs = data + at;
    for (at += count[2]; at < size; ++at) {
        if (data[at] != 0u) return lnv_context_fail(d->ctx, LNV_ERR_INVALID_DATA, "lnv_drawing_create: broken data: something behind the end");
    }

    memset(&k, 0, sizeof(k));
    k.d = d;
    k.points = count[1];
    k.verbs = count[2];
    k.stops = count[3];
    k.dashes = count[4];
    r = lnvd_check_commands_(&k);
    if (r != LNV_OK) return r;
    if (k.needs != needs || (k.current ? 1u : 0u) != flags) {
        return lnv_context_fail(d->ctx, LNV_ERR_INVALID_DATA, "lnv_drawing_create: broken data: the header does not say what the commands need");
    }
    if ((needs & ~parts) != 0u) {
        return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "lnv_drawing_create: this drawing needs %s in LnvDrawingDesc::parts",
                                (needs & ~parts & LNV_LNVD_NEEDS_FILLS) != 0u     ? "lnv_drawing_part_fills()"
                                : (needs & ~parts & LNV_LNVD_NEEDS_STROKES) != 0u ? "lnv_drawing_part_strokes()"
                                                                                  : "lnv_drawing_part_masks()");
    }
    d->base.uses_current = k.current;
    return LNV_OK;
}

/* ==== Playing ================================================================================= */

typedef struct LnvdPlay_ {
    LnvCanvas *c;
    const LnvDrawingData_ *d;
    LnvColor8 current, tint;
    bool recolor;
    uint32_t in_masks;                       /* the colors in there are not to be seen: they are as they are written */
    LnvPaint paint;
    LnvMat3 paint_transform;
    bool paint_transformed;
    LnvGradientStop stops[LNV_CANVAS_MAX_GRADIENT_STOPS];
} LnvdPlay_;

static uint8_t lnvd_mul8_(uint32_t a, uint32_t b) { return (uint8_t)((a * b + 127u) / 255u); }

static LnvColor8 lnvd_color_(const LnvdPlay_ *p, LnvColor8 col, bool current)
{
    if (current || (p->recolor && p->in_masks == 0u)) {
        uint8_t a = lnvd_mul8_(col.a, p->current.a);
        col = p->current;
        col.a = a;
    }
    if (p->in_masks == 0u) {
        col.r = lnvd_mul8_(col.r, p->tint.r);
        col.g = lnvd_mul8_(col.g, p->tint.g);
        col.b = lnvd_mul8_(col.b, p->tint.b);
        col.a = lnvd_mul8_(col.a, p->tint.a);
    }
    return col;
}

static LnvMat3 lnvd_matrix_(const uint32_t *w)
{
    LnvMat3 m;
    m.m[0] = lnvd_float_(w[0]);
    m.m[1] = lnvd_float_(w[1]);
    m.m[2] = 0.0f;
    m.m[3] = lnvd_float_(w[2]);
    m.m[4] = lnvd_float_(w[3]);
    m.m[5] = 0.0f;
    m.m[6] = lnvd_float_(w[4]);
    m.m[7] = lnvd_float_(w[5]);
    m.m[8] = 1.0f;
    return m;
}

static void lnvd_paint_(LnvdPlay_ *p, const uint32_t *w)
{
    LnvColor8 col;
    uint32_t i, count;
    p->paint_transformed = false;
    if (w[0] <= LNV_LNVD_PAINT_CURRENT) {
        col.r = (uint8_t)(w[1] & 0xFFu);
        col.g = (uint8_t)(w[1] >> 8 & 0xFFu);
        col.b = (uint8_t)(w[1] >> 16 & 0xFFu);
        col.a = (uint8_t)(w[0] == LNV_LNVD_PAINT_CURRENT ? w[1] : w[1] >> 24);
        p->paint = lnv_paint_solid(lnvd_color_(p, col, w[0] == LNV_LNVD_PAINT_CURRENT));
        return;
    }
    count = w[2] & 0xFFu;
    for (i = 0u; i < count; ++i) {
        p->stops[i] = p->d->stops[w[1] + i];
        p->stops[i].color = lnvd_color_(p, p->stops[i].color, (w[3] >> i & 1u) != 0u);
    }
    memset(&p->paint, 0, sizeof(p->paint));
    p->paint.stops = p->stops;
    p->paint.stop_count = count;
    p->paint.spread = w[2] >> 8;
    p->paint.p0.x = lnvd_float_(w[4]);
    p->paint.p0.y = lnvd_float_(w[5]);
    if (w[0] == LNV_LNVD_PAINT_LINEAR) {
        p->paint.kind = LNV_PAINT_LINEAR_GRADIENT;
        p->paint.p1.x = lnvd_float_(w[6]);
        p->paint.p1.y = lnvd_float_(w[7]);
    } else {
        p->paint.kind = LNV_PAINT_RADIAL_GRADIENT;
        p->paint.radius = lnvd_float_(w[6]);
        p->paint_transformed = !lnvd_is_identity_(w + 7);
        if (p->paint_transformed) p->paint_transform = lnvd_matrix_(w + 7);
    }
}

static LnvDrawingShape_ lnvd_shape_(const LnvdPlay_ *p, LnvCanvasShape shape)
{
    LnvDrawingShape_ s;
    s.shape = shape;
    s.paint = &p->paint;
    s.paint_transform = p->paint_transformed ? &p->paint_transform : NULL;
    return s;
}

static void lnvd_play_path_(LnvdPlay_ *p, uint32_t op, const uint32_t *w)
{
    LnvPathData path = lnvd_path_(p->d, w + 1);
    LnvStroke stroke;
    if (op == LNV_LNVD_FILL_PATH) {
        lnvd_paint_(p, w + 6);
        if (p->paint_transformed) {
            LnvCanvasShape shape = lnv_canvas_shape_path(&path);
            LnvDrawingShape_ s;
            shape.fill_rule = w[5];
            s = lnvd_shape_(p, shape);
            p->d->fills->fill(p->c, &s);
        } else {
            lnv_canvas_fill_path(p->c, &path, w[5], &p->paint);
        }
        return;
    }
    memset(&stroke, 0, sizeof(stroke));
    stroke.width = lnvd_float_(w[5]);
    stroke.align = LNV_STROKE_CENTER;
    stroke.cap = w[6] & 0xFFu;
    stroke.join = w[6] >> 8;
    stroke.miter_limit = lnvd_float_(w[7]);
    if (stroke.width <= 0.0f) return;
    lnvd_paint_(p, w + (op == LNV_LNVD_STROKE_DASHED ? 11 : 8));
    if (op == LNV_LNVD_STROKE_DASHED || p->paint_transformed) {
        LnvDrawingShape_ s = lnvd_shape_(p, lnv_canvas_shape_path(&path));
        bool dashed = op == LNV_LNVD_STROKE_DASHED;
        p->d->strokes->stroke(p->c, &s, &stroke, dashed ? p->d->dashes + w[8] : NULL, dashed ? w[9] : 0u, dashed ? lnvd_float_(w[10]) : 0.0f);
    } else {
        lnv_canvas_stroke_path(p->c, &path, &stroke, &p->paint);
    }
}

static void lnvd_play_box_(LnvdPlay_ *p, uint32_t op, const uint32_t *w)
{
    LnvRect r = lnvd_rect_(w + 1);
    LnvCornerRadii radii;
    memset(&radii, 0, sizeof(radii));
    if (op == LNV_LNVD_FILL_RECT) {
        radii.top_left = lnvd_float_(w[5]);
        radii.top_right = lnvd_float_(w[6]);
        radii.bottom_right = lnvd_float_(w[7]);
        radii.bottom_left = lnvd_float_(w[8]);
    }
    lnvd_paint_(p, w + (op == LNV_LNVD_FILL_RECT ? 9 : 5));
    if (p->paint_transformed) {
        LnvDrawingShape_ s = lnvd_shape_(p, op == LNV_LNVD_FILL_RECT ? lnv_canvas_shape_rounded_rect(r, radii) : lnv_canvas_shape_ellipse(r));
        p->d->fills->fill(p->c, &s);
    } else if (op == LNV_LNVD_FILL_RECT) {
        lnv_canvas_fill_rounded_rect(p->c, r, radii, &p->paint);
    } else {
        lnv_canvas_fill_ellipse(p->c, r, &p->paint);
    }
}

static void lnvd_play_(LnvdPlay_ *p)
{
    const uint32_t *open[LNV_LNVD_MAX_DEPTH];    /* the command that is open, of a mask its MASKED */
    const uint32_t *w = p->d->commands, *end = w + p->d->command_words;
    uint32_t depth = 0u;
    for (; w < end && p->c->error == LNV_OK; w += w[0] >> 8) {
        const uint32_t op = w[0] & 0xFFu;
        LnvMat3 m;
        LnvPathData path;
        LnvCanvasLayer layer;
        if (op < LNV_LNVD_MASK) open[depth++] = w;
        switch (op) {
        case LNV_LNVD_TRANSFORM:
            m = lnvd_matrix_(w + 1);
            lnv_canvas_push_transform(p->c, &m);
            break;
        case LNV_LNVD_CLIP_RECT: lnv_canvas_push_clip_rect(p->c, lnvd_rect_(w + 1)); break;
        case LNV_LNVD_CLIP_PATH:
            path = lnvd_path_(p->d, w + 1);
            lnv_canvas_push_clip_path(p->c, &path, w[5]);
            break;
        case LNV_LNVD_LAYER:
        case LNV_LNVD_MASKED:
            layer = lnv_canvas_layer_default();
            layer.bounds = lnvd_rect_(w + 1);
            if (op == LNV_LNVD_LAYER) layer.opacity = lnvd_float_(w[5]);
            lnv_canvas_push_layer(p->c, &layer);
            break;
        case LNV_LNVD_MASK:
            p->d->masks->push_mask(p->c, lnvd_rect_(open[depth - 1u] + 1), w[1] != 0u);
            p->in_masks++;
            break;
        case LNV_LNVD_POP:
            lnv_canvas_pop(p->c);
            if ((open[--depth][0] & 0xFFu) == LNV_LNVD_MASKED) {
                lnv_canvas_pop(p->c);
                p->in_masks--;
            }
            break;
        case LNV_LNVD_FILL_RECT:
        case LNV_LNVD_FILL_ELLIPSE: lnvd_play_box_(p, op, w); break;
        default: lnvd_play_path_(p, op, w); break;
        }
    }
}

static void lnvd_draw_(LnvCanvas *c, const LnvDrawing *drawing, LnvRect dst, const LnvDrawingDrawDesc *desc)
{
    const LnvDrawingData_ *d = (const LnvDrawingData_ *)drawing;
    const LnvDrawingDrawDesc plain = lnv_drawing_draw_desc_default();
    LnvdPlay_ p;
    LnvMat3 m;
    if (desc == NULL) desc = &plain;
    if (!LNV_DESC_HAS(desc, LnvDrawingDrawDesc, flags) || (desc->flags & ~LNV_DRAWING_RECOLOR) != 0u) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_drawing: a wrong size or flag in LnvDrawingDrawDesc");
        return;
    }
    if (!isfinite(dst.x) || !isfinite(dst.y) || !isfinite(dst.w) || !isfinite(dst.h)) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_drawing: a rectangle that is not finite");
        return;
    }
    if (dst.w <= 0.0f || dst.h <= 0.0f || c->scissor_empty || c->opacity <= 0.0f || desc->tint.a == 0u) return;
    if (c->stack_depth - c->guards + d->depth + 2u > LNV_CANVAS_MAX_STACK_DEPTH || c->layer_depth + d->layers > LNV_CANVAS_MAX_LAYER_DEPTH) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_LIMIT_EXCEEDED, "lnv_canvas_draw_drawing: it takes %u places of the state stack and %u layers", (unsigned)d->depth + 2u,
                             (unsigned)d->layers);
        return;
    }
    if (c->snapping) {
        m = lnv_r2d_canvas_phys_transform_(c);
        if (m.m[1] == 0.0f && m.m[3] == 0.0f && m.m[0] > 0.0f && m.m[4] > 0.0f) {
            float x = m.m[0] * dst.x + m.m[6], y = m.m[4] * dst.y + m.m[7];
            dst.x += (floorf(x + 0.5f) - x) / m.m[0];
            dst.y += (floorf(y + 0.5f) - y) / m.m[4];
        }
    }
    memset(&p, 0, sizeof(p));
    p.c = c;
    p.d = d;
    p.current = desc->current;
    p.tint = desc->tint;
    p.recolor = (desc->flags & LNV_DRAWING_RECOLOR) != 0u;
    memset(&m, 0, sizeof(m));
    m.m[0] = dst.w / d->base.size.x;
    m.m[4] = dst.h / d->base.size.y;
    m.m[6] = dst.x;
    m.m[7] = dst.y;
    m.m[8] = 1.0f;
    /* Not one thing of the drawing by itself: rectangles would move and the curves beside them would not */
    lnv_canvas_push_snapping(c, false);
    lnv_canvas_push_transform(c, &m);
    lnvd_play_(&p);
    lnv_canvas_pop(c);
    lnv_canvas_pop(c);
}

void lnv_canvas_draw_drawing(LnvCanvas *c, const LnvDrawing *drawing, LnvRect dst, const LnvDrawingDrawDesc *desc)
{
    if (!lnv_r2d_canvas_usable_(c)) return;
    if (drawing == NULL) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_drawing: no drawing");
        return;
    }
    lnvd_draw_(c, drawing, dst, desc);
}

/* ==== The object ============================================================================== */

void lnv_drawing_retain(LnvDrawing *drawing)
{
    if (drawing != NULL) (void)lnv_atomic_fetch_add_u32(&((LnvDrawingData_ *)drawing)->refs, 1u, LNV_ORDER_RELAXED);
}

void lnv_drawing_release(LnvDrawing *drawing)
{
    LnvDrawingData_ *d = (LnvDrawingData_ *)drawing;
    LnvContext *ctx;
    if (d == NULL || lnv_atomic_fetch_sub_u32(&d->refs, 1u, LNV_ORDER_ACQ_REL) != 1u) return;
    ctx = d->ctx;
    lnv_free(lnv_context_allocator(ctx), d, d->alloc_size, 8u);
    lnv_context_object_destroyed(ctx);
}

static const LnvDrawingOps_ k_lnvd_ops_ = {lnv_drawing_retain, lnv_drawing_release, lnvd_draw_};

LnvResult lnv_drawing_create(LnvContext *ctx, const LnvDrawingDesc *desc, LnvDrawing **out_drawing)
{
    size_t head = (sizeof(LnvDrawingData_) + 7u) & ~(size_t)7u, bytes = head;
    const LnvDrawingPart *fills = NULL, *strokes = NULL, *masks = NULL;
    LnvDrawingData_ *d;
    const uint8_t *data;
    uint32_t i;
    LnvResult r;

    if (out_drawing != NULL) *out_drawing = NULL;
    if (ctx == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (desc == NULL || out_drawing == NULL || !LNV_DESC_HAS(desc, LnvDrawingDesc, part_count) || desc->data == NULL || desc->part_count > 8u ||
        (desc->part_count > 0u && desc->parts == NULL)) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_drawing_create: a NULL argument, or a wrong LnvDrawingDesc::size or part_count");
    }
    for (i = 0u; i < desc->part_count; ++i) {
        const LnvDrawingPart *part = desc->parts[i];
        if (part == NULL) return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_drawing_create: LnvDrawingDesc::parts[%u] is NULL", (unsigned)i);
        if (part->bit == LNV_LNVD_NEEDS_FILLS) fills = part;
        else if (part->bit == LNV_LNVD_NEEDS_STROKES) strokes = part;
        else masks = part;
    }
    if (desc->data_size < LNV_LNVD_HEADER_SIZE) return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA, "lnv_drawing_create: this is no drawing");
    if (desc->data_size > LNV_LNVD_MAX_SIZE) {
        return lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED, "lnv_drawing_create: more than %u bytes", (unsigned)LNV_LNVD_MAX_SIZE);
    }
    if (desc->borrow && ((uintptr_t)desc->data & 3u) != 0u) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_drawing_create: borrowed data has to be aligned to 4 bytes");
    }
    if (!desc->borrow && lnv_add_overflow_size(bytes, desc->data_size, &bytes)) return LNV_ERR_OUT_OF_MEMORY;
    d = (LnvDrawingData_ *)lnv_r2d_alloc_zero_(lnv_context_allocator(ctx), bytes, 8u);
    if (d == NULL) return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_drawing_create: out of memory");
    data = (const uint8_t *)desc->data;
    if (!desc->borrow) {   /* first the copy, then the check, so that nobody can change it between the two */
        memcpy((uint8_t *)d + head, desc->data, desc->data_size);
        data = (const uint8_t *)d + head;
    }
    d->ctx = ctx;
    d->alloc_size = bytes;
    d->base.ops = &k_lnvd_ops_;
    d->fills = fills;
    d->strokes = strokes;
    d->masks = masks;
    lnv_atomic_store_u32(&d->refs, 1u, LNV_ORDER_RELAXED);
    r = lnvd_check_(d, data, desc->data_size, (fills != NULL ? LNV_LNVD_NEEDS_FILLS : 0u) | (strokes != NULL ? LNV_LNVD_NEEDS_STROKES : 0u) | (masks != NULL ? LNV_LNVD_NEEDS_MASKS : 0u));
    if (r != LNV_OK) {
        lnv_free(lnv_context_allocator(ctx), d, bytes, 8u);
        return r;
    }
    lnv_context_object_created(ctx);
    *out_drawing = &d->base;
    return LNV_OK;
}

LnvVec2 lnv_drawing_size(const LnvDrawing *drawing)
{
    return drawing != NULL ? drawing->size : lnv_vec2(0.0f, 0.0f);
}

bool lnv_drawing_uses_current_color(const LnvDrawing *drawing)
{
    return drawing != NULL && drawing->uses_current;
}
