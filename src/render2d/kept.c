/*
 * Lunivect Render2D - what the canvas keeps of shapes from one frame to the next (TD-035).
 *
 * SPDX-License-Identifier: MIT
 *
 * A path that comes again as it was is not worked out again. One of the size of an icon becomes pixels in the atlas and is drawn as one
 * quad, in one batch with the text around it; a larger one, or one with a gradient, keeps its triangles, and so does a translucent line that
 * crosses itself, whose parts are drawn over each other; a long dashed line keeps its geometry in a buffer (stroke.c). "As it was" is: the same points, the same line, the same transform but for whole pixels. The part of a
 * pixel is never rounded away: that would blur what was sharp.
 *
 * Nothing is kept before it comes in a second frame. What changes all the time, like an icon that grows, costs next to nothing here and does
 * not push out what stays.
 *
 * Memory: LNV_R2D_KEPT_BYTES for the triangles, the copies of the paths and the buffers together, half a megabyte for the table, and one
 * layer of the A8 atlas, which is in video memory only. Text comes first: where the atlas has fewer than four layers, or text runs out of
 * them, shapes get none, and small ones keep triangles instead.
 */
#include "render2d_internal.h"

#define R2D_KEPT_MOST 4096u        /* entries */
#define R2D_KEPT_FRAMES 8u         /* triangles and buffers that are not used for longer are let go */
#define R2D_KEPT_AWAY 1024u        /* frames that text has the layer to itself after it ran out of space */
#define R2D_SHAPE_PLAIN 0x10u      /* of LnvR2dShapeHead_::kind, with the fill rule in the lowest bits */
#define R2D_SHAPE_LINE 0x20u
#define R2D_SHAPE_THROUGH 0x40u
#define R2D_SPRITE_MOST 4096.0     /* square pixels: an icon of 32 x 32 at 200 % */

/* ---- The table ------------------------------------------------------------------------------- */

void lnv_r2d_key_add_(LnvR2dShapeKey_ *h, const void *data, size_t size)
{
    const unsigned char *p = (const unsigned char *)data;
    while (size > 0u) {
        uint64_t w = 0u;
        size_t n = size < 8u ? size : 8u;
        memcpy(&w, p, n);
        h->a = (h->a ^ w) * 0x9E3779B97F4A7C15ULL;
        h->a ^= h->a >> 32;
        h->b = (h->b + w) * 0xC2B2AE3D27D4EB4FULL;
        h->b ^= h->b >> 29;
        p += n;
        size -= n;
    }
}

static void r2d_kept_drop(LnvRender2D *r, uint32_t index)
{
    LnvR2dKept_ *k = r->kept;
    LnvR2dKeptShape_ *e = &k->shapes[index];
    uint32_t *at = &k->buckets[e->key.a & (k->cap - 1u)];
    while (*at != index + 1u) at = &k->shapes[*at - 1u].next;
    *at = e->next;
    if (e->buffer.id != 0u) lnv_gpu_buffer_destroy(r->device, e->buffer);
    else if (e->mem != NULL) lnv_free(r->alloc, e->mem, e->bytes, LNV_R2D_ALIGNOF(LnvR2dShapeHead_));
    k->bytes -= e->bytes;
    k->live--;
    memset(e, 0, sizeof(*e));
    e->next = k->unused;
    k->unused = index + 1u;
}

static void r2d_kept_destroy(LnvRender2D *r)
{
    LnvR2dKept_ *k = r->kept;
    uint32_t i;
    for (i = 0u; i < k->used; ++i) {
        if (k->shapes[i].state != LNV_R2D_SHAPE_NONE) r2d_kept_drop(r, i);
    }
    lnv_free(r->alloc, k->shapes, (size_t)k->cap * sizeof(k->shapes[0]), LNV_R2D_ALIGNOF(LnvR2dKeptShape_));
    lnv_free(r->alloc, k->buckets, (size_t)k->cap * sizeof(k->buckets[0]), LNV_R2D_ALIGNOF(uint32_t));
    lnv_free(r->alloc, k, sizeof(*k), LNV_R2D_ALIGNOF(LnvR2dKept_));
    r->kept = NULL;
}

static void r2d_sheets_begin(LnvRender2D *r, LnvR2dKept_ *k, uint64_t now)
{
    const uint64_t done = lnv_gpu_completed_frame(r->device);
    uint32_t i;
    if (!k->give_up || !k->has_page) return;
    for (i = 0u; i < LNV_R2D_SHEETS; ++i) {
        if (k->sheets[i].frame > done) return;
    }
    lnv_r2d_atlas_give_page_(r, k->page_array, k->page_layer);
    k->has_page = false;
    k->give_up = false;
    k->page_after = now + R2D_KEPT_AWAY;
}

static void r2d_kept_begin(LnvRender2D *r)
{
    LnvR2dKept_ *k = r->kept;
    const uint64_t now = lnv_gpu_current_frame(r->device);
    const bool lost = k->device_gen != r->device_gen;   /* what was on that device is gone */
    const bool full = k->live > R2D_KEPT_MOST / 2u || k->bytes > LNV_R2D_KEPT_BYTES / 2u;
    uint32_t i;
    if (k->looked == now + 1u && !lost && !k->give_up) return;   /* for another canvas of this frame */
    k->looked = now + 1u;
    for (i = 0u; i < k->used; ++i) {
        const LnvR2dKeptShape_ *e = &k->shapes[i];
        const bool sprite = e->state == LNV_R2D_SHAPE_SPRITE;   /* it stays for as long as its sheet does */
        if (e->state == LNV_R2D_SHAPE_NONE) continue;
        if (lost || (sprite && k->give_up) || (full ? e->frame + 1u < now : !sprite && e->frame + R2D_KEPT_FRAMES < now)) r2d_kept_drop(r, i);
    }
    if (lost) {
        memset(k->sheets, 0, sizeof(k->sheets));
        k->closed = false;
        k->device_gen = r->device_gen;
    }
    r2d_sheets_begin(r, k, now);
}

static bool r2d_kept_grow(LnvRender2D *r, LnvR2dKept_ *k)
{
    const uint32_t cap = k->cap == 0u ? 64u : k->cap * 2u;
    uint32_t *buckets, i;
    LnvR2dKeptShape_ *shapes;
    if (cap > R2D_KEPT_MOST) return false;
    buckets = (uint32_t *)lnv_r2d_alloc_zero_(r->alloc, (size_t)cap * sizeof(buckets[0]), LNV_R2D_ALIGNOF(uint32_t));
    if (buckets == NULL) return false;
    shapes = (LnvR2dKeptShape_ *)lnv_realloc(r->alloc, k->shapes, (size_t)k->cap * sizeof(shapes[0]), (size_t)cap * sizeof(shapes[0]),
                                             LNV_R2D_ALIGNOF(LnvR2dKeptShape_));
    if (shapes == NULL) {
        lnv_free(r->alloc, buckets, (size_t)cap * sizeof(buckets[0]), LNV_R2D_ALIGNOF(uint32_t));
        return false;
    }
    if (k->buckets != NULL) lnv_free(r->alloc, k->buckets, (size_t)k->cap * sizeof(buckets[0]), LNV_R2D_ALIGNOF(uint32_t));
    for (i = 0u; i < k->used; ++i) {   /* it grows only when none is free */
        uint32_t *at = &buckets[shapes[i].key.a & (cap - 1u)];
        shapes[i].next = *at;
        *at = i + 1u;
    }
    k->shapes = shapes;
    k->buckets = buckets;
    k->cap = cap;
    return true;
}

LnvR2dKeptShape_ *lnv_r2d_kept_get_(LnvRender2D *r, const LnvR2dShapeKey_ *key)
{
    const LnvR2dKept_ *k = r->kept;
    uint32_t i;
    for (i = k != NULL && k->cap != 0u ? k->buckets[key->a & (k->cap - 1u)] : 0u; i != 0u; i = k->shapes[i - 1u].next) {
        LnvR2dKeptShape_ *e = &k->shapes[i - 1u];
        if (e->key.a == key->a && e->key.b == key->b) return e;
    }
    return NULL;
}

LnvR2dKeptShape_ *lnv_r2d_kept_find_(LnvRender2D *r, const LnvR2dShapeKey_ *key, uint64_t *out_before)
{
    LnvR2dKept_ *k = r->kept;
    LnvR2dKeptShape_ *e = lnv_r2d_kept_get_(r, key);
    uint32_t i;
    *out_before = e != NULL ? e->frame : 0u;
    if (e != NULL) {
        e->frame = lnv_gpu_current_frame(r->device);
        return e;
    }
    if (k == NULL) {
        k = (LnvR2dKept_ *)lnv_r2d_alloc_zero_(r->alloc, sizeof(*k), LNV_R2D_ALIGNOF(LnvR2dKept_));
        if (k == NULL) return NULL;
        k->begin = r2d_kept_begin;
        k->destroy = r2d_kept_destroy;
        k->device_gen = r->device_gen;
        r->kept = k;
    }
    if (k->unused != 0u) {
        i = k->unused;
        k->unused = k->shapes[i - 1u].next;
    } else {
        if (k->used == k->cap && !r2d_kept_grow(r, k)) return NULL;
        i = ++k->used;
    }
    e = &k->shapes[i - 1u];
    memset(e, 0, sizeof(*e));
    e->key = *key;
    e->next = k->buckets[key->a & (k->cap - 1u)];
    k->buckets[key->a & (k->cap - 1u)] = i;
    e->frame = lnv_gpu_current_frame(r->device);
    e->state = LNV_R2D_SHAPE_SEEN;
    k->live++;
    return e;
}

bool lnv_r2d_kept_fits_(const LnvRender2D *r, size_t bytes)
{
    return bytes <= LNV_R2D_KEPT_BYTES && r->kept->bytes <= LNV_R2D_KEPT_BYTES - bytes;
}

/* ---- Pixels in the atlas ---------------------------------------------------------------------- */

/* The layer is cut into four sheets, which are filled one after the other. When the last one is full the oldest is closed: nothing on it is
 * drawn any more, and when the GPU is done with it it begins anew. What was on it and still comes is put on the new one.
 * LNV_ERR_BUSY: that takes a few frames. LNV_ERR_LIMIT_EXCEEDED: it is too large, or text needs the layer, which is for long. */
static LnvResult r2d_sheet_room(LnvRender2D *r, uint32_t w, uint32_t h, uint16_t *out_x, uint16_t *out_y)
{
    LnvR2dKept_ *k = r->kept;
    const uint32_t side = r->atlas_page_size / 2u;
    LnvR2dSheet_ *s = &k->sheets[k->sheet];
    uint32_t i, next = (k->sheet + 1u) % LNV_R2D_SHEETS;
    if (k->give_up || w > side || h > side) return LNV_ERR_LIMIT_EXCEEDED;
    if (!k->has_page) {
        if (lnv_gpu_current_frame(r->device) < k->page_after || !lnv_r2d_atlas_take_page_(r, &k->page_array, &k->page_layer)) {
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        k->has_page = true;
        k->sheet = 0u;
        k->closed = false;
        memset(k->sheets, 0, sizeof(k->sheets));
        s = &k->sheets[0];
    }
    if (s->x + w > side ? s->y + s->high + h > side : s->y + h > side) {
        if (!k->closed) {
            for (i = 0u; i < k->used; ++i) {
                if (k->shapes[i].state == LNV_R2D_SHAPE_SPRITE && k->shapes[i].sheet == next) r2d_kept_drop(r, i);
            }
            k->closed = true;
        }
        s = &k->sheets[next];
        if (s->frame > lnv_gpu_completed_frame(r->device)) return LNV_ERR_BUSY;
        memset(s, 0, sizeof(*s));
        k->sheet = next;
        k->closed = false;
    } else if (s->x + w > side) {
        s->y += s->high;
        s->x = s->high = 0u;
    }
    *out_x = (uint16_t)((k->sheet & 1u) * side + s->x);
    *out_y = (uint16_t)((k->sheet >> 1) * side + s->y);
    s->x += w;
    if (h > s->high) s->high = h;
    return LNV_OK;
}

/* A triangle the way a GPU draws it: its corners are rounded to 1/256 of a pixel, the middle of a pixel decides, and one that lies on an
 * edge belongs to the triangle to the right of it or below. True: there was something already where it lies. */
static bool r2d_sprite_triangle(float *acc, int64_t w, int64_t h, const LnvR2dTessVert_ *v, double left, double top)
{
    int64_t x[3], y[3], area, x0, y0, x1, y1, px, py;
    double cov[3];
    bool twice = false;
    uint32_t i;
    for (i = 0u; i < 3u; ++i) {
        x[i] = (int64_t)floor(((double)v[i].px - left) * 256.0 + 0.5);
        y[i] = (int64_t)floor(((double)v[i].py - top) * 256.0 + 0.5);
        cov[i] = (double)v[i].cov;
    }
    area = (x[1] - x[0]) * (y[2] - y[0]) - (y[1] - y[0]) * (x[2] - x[0]);
    if (area == 0) return false;
    if (area < 0) {
        const int64_t tx = x[1], ty = y[1];
        const double tc = cov[1];
        x[1] = x[2]; y[1] = y[2]; cov[1] = cov[2];
        x[2] = tx; y[2] = ty; cov[2] = tc;
        area = -area;
    }
    x0 = x1 = x[0];
    y0 = y1 = y[0];
    for (i = 1u; i < 3u; ++i) {
        if (x[i] < x0) x0 = x[i];
        if (x[i] > x1) x1 = x[i];
        if (y[i] < y0) y0 = y[i];
        if (y[i] > y1) y1 = y[i];
    }
    x0 = x0 < 0 ? 0 : x0 / 256;
    y0 = y0 < 0 ? 0 : y0 / 256;
    x1 = x1 / 256 >= w ? w - 1 : x1 / 256;
    y1 = y1 / 256 >= h ? h - 1 : y1 / 256;
    for (py = y0; py <= y1; ++py) {
        for (px = x0; px <= x1; ++px) {
            double c = 0.0;
            for (i = 0u; i < 3u; ++i) {
                const uint32_t a = (i + 1u) % 3u, b = (i + 2u) % 3u;
                const int64_t dx = x[b] - x[a], dy = y[b] - y[a];
                const int64_t e = dx * (py * 256 + 128 - y[a]) - dy * (px * 256 + 128 - x[a]);
                if (e < 0 || (e == 0 && !(dy < 0 || (dy == 0 && dx > 0)))) break;
                c += cov[i] * (double)e;
            }
            if (i == 3u) {
                float *at = &acc[py * w + px];
                const float now = (float)(c / (double)area);
                twice = twice || now * *at > 1.0f / 128.0f;
                *at += now * (1.0f - *at);   /* one after the other, like the GPU blends them */
            }
        }
    }
    return twice;
}

static LnvResult r2d_make_sprite(LnvRender2D *r, LnvR2dKeep_ *keep, const LnvR2dTessMesh_ *mesh)
{
    LnvR2dKept_ *k = r->kept;
    LnvR2dKeptShape_ *e = keep->shape;
    const double left = floor((double)mesh->min_px), top = floor((double)mesh->min_py);
    const double wide = ceil((double)mesh->max_px) - left, high = ceil((double)mesh->max_py) - top;
    const LnvArenaMark mark = lnv_arena_mark(&r->frame_arena);
    uint32_t w, h, i, row;
    uint8_t *pixels;
    size_t bytes;
    float *acc;
    bool twice = false;
    LnvResult res;
    if (!(wide * high <= R2D_SPRITE_MOST)) return LNV_ERR_LIMIT_EXCEEDED;
    w = (uint32_t)wide;
    h = (uint32_t)high;
    res = r2d_sheet_room(r, w + 2u, h + 2u, &e->x, &e->y);
    if (res != LNV_OK) return res;
    acc = (float *)lnv_arena_alloc(&r->frame_arena, (size_t)w * h * sizeof(float), LNV_R2D_ALIGNOF(float));
    bytes = (size_t)(w + 2u) * (h + 2u);
    pixels = (uint8_t *)lnv_r2d_alloc_zero_(r->alloc, bytes, 16u);
    if (acc == NULL || pixels == NULL) {
        if (pixels != NULL) lnv_free(r->alloc, pixels, bytes, 16u);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memset(acc, 0, (size_t)w * h * sizeof(float));
    for (i = 0u; i < mesh->tri_count; ++i) twice = r2d_sprite_triangle(acc, (int64_t)w, (int64_t)h, &mesh->verts[(size_t)i * 3u], left, top) || twice;
    if (twice && (keep->head.kind & R2D_SHAPE_THROUGH) != 0u) {   /* a line that crosses itself is darker there; it has to stay so */
        lnv_free(r->alloc, pixels, bytes, 16u);
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    for (row = 0u; row < h; ++row) {
        for (i = 0u; i < w; ++i) pixels[(size_t)(row + 1u) * (w + 2u) + i + 1u] = (uint8_t)(acc[(size_t)row * w + i] * 255.0f + 0.5f);
    }
    lnv_arena_rewind(&r->frame_arena, mark);
    if (lnv_r2d_atlas_send_shape_(r, k->page_array, k->page_layer, e->x, e->y, w + 2u, h + 2u, pixels, bytes) != LNV_OK) return LNV_ERR_OUT_OF_MEMORY;
    e->x++;
    e->y++;
    e->w = (uint16_t)w;
    e->h = (uint16_t)h;
    e->left = (float)(left - keep->at[0]);
    e->top = (float)(top - keep->at[1]);
    e->sheet = (uint8_t)k->sheet;
    return LNV_OK;
}

/* ---- Waves under text ------------------------------------------------------------------------- */

/* The middle of the wave, from the start of the line: half a wave is three widths long, and goes from one width above to one below. */
static float r2d_wave_y(float x, float width)
{
    const float q = x / (3.0f * width), n = floorf(q), u = q - n;
    const float y = width * (2.0f * u * u * (3.0f - 2.0f * u) - 1.0f);
    return fmodf(n, 2.0f) != 0.0f ? -y : y;
}

const LnvR2dKeptShape_ *lnv_r2d_kept_wave_(LnvRender2D *r, float width, int32_t part, uint32_t at, uint32_t down)
{
    enum { WAVE_STEPS = 128, HALF_DISC = 8, PER_PIXEL = 8 };
    LnvR2dShapeKey_ key = {0xA4093822299F31D0ULL, 0x082EFA98EC4E6C89ULL};
    const int32_t top = LNV_R2D_WAVE_TOP(width), what[3] = {part, (int32_t)at, (int32_t)down};
    const uint32_t w = (uint32_t)LNV_R2D_WAVE_W, h = (uint32_t)(2 * top + 1);
    const float turn = 6.0f * width, half = 0.5f * width, mid = (float)top + (float)down / (float)LNV_R2D_WAVE_FRACTIONS;
    const size_t bytes = (size_t)(w + 2u) * (h + 2u);
    LnvR2dKeptShape_ *e;
    uint64_t before;
    float low[WAVE_STEPS + 1], column[2 * (int32_t)(1.5f * LNV_R2D_WAVE_WIDTH_MOST) + 1];
    uint8_t *pixels;
    uint32_t i, k, row;
    lnv_r2d_key_add_(&key, &width, sizeof(width));
    lnv_r2d_key_add_(&key, what, sizeof(what));
    e = lnv_r2d_kept_find_(r, &key, &before);
    if (e == NULL || (e->state != LNV_R2D_SHAPE_SPRITE && e->state != LNV_R2D_SHAPE_SEEN)) return NULL;
    if (e->state == LNV_R2D_SHAPE_SPRITE) {
        r->kept->sheets[e->sheet].frame = e->frame;
        return e;
    }
    if (r2d_sheet_room(r, w + 2u, h + 2u, &e->x, &e->y) != LNV_OK) return NULL;
    pixels = (uint8_t *)lnv_r2d_alloc_zero_(r->alloc, bytes, 16u);
    if (pixels == NULL) return NULL;
    /* A stroke is what a disc covers that goes along the line: its lower edge over one whole wave. The upper one is the same, half a wave on. */
    for (i = 0u; i <= WAVE_STEPS; ++i) {
        const float x = turn * (float)i / (float)WAVE_STEPS;
        low[i] = -width;
        for (k = 0u; k <= 2u * HALF_DISC; ++k) {
            const float s = half * ((float)k / (float)HALF_DISC - 1.0f), y = r2d_wave_y(x + s, width) + sqrtf(half * half - s * s);
            if (y > low[i]) low[i] = y;
        }
    }
    for (i = 0u; i < w; ++i) {
        memset(column, 0, sizeof(column));
        for (k = 0u; k < PER_PIXEL; ++k) {
            float y[2];
            uint32_t side;
            for (side = 0u; side < 2u; ++side) {
                const float x = (float)(part * LNV_R2D_WAVE_W + (int32_t)i) + ((float)k + 0.5f) / (float)PER_PIXEL -
                                (float)at / (float)LNV_R2D_WAVE_FRACTIONS;
                const float q = x / turn + 0.5f * (float)side, p = (q - floorf(q)) * (float)WAVE_STEPS;
                const uint32_t n = p < (float)(WAVE_STEPS - 1) ? (uint32_t)p : WAVE_STEPS - 1u;
                y[side] = low[n] + (low[n + 1u] - low[n]) * (p - (float)n);
            }
            y[0] = mid + y[0];
            y[1] = mid - y[1];
            for (row = y[1] > 0.0f ? (uint32_t)y[1] : 0u; row < h && (float)row < y[0]; ++row) {
                const float from = y[1] > (float)row ? y[1] : (float)row, to = y[0] < (float)(row + 1u) ? y[0] : (float)(row + 1u);
                if (to > from) column[row] += (to - from) / (float)PER_PIXEL;
            }
        }
        for (row = 0u; row < h; ++row) pixels[(size_t)(row + 1u) * (w + 2u) + i + 1u] = (uint8_t)(column[row] * 255.0f + 0.5f);
    }
    if (lnv_r2d_atlas_send_shape_(r, r->kept->page_array, r->kept->page_layer, e->x, e->y, w + 2u, h + 2u, pixels, bytes) != LNV_OK) return NULL;
    e->x++;
    e->y++;
    e->w = (uint16_t)w;
    e->h = (uint16_t)h;
    e->sheet = (uint8_t)r->kept->sheet;
    e->state = LNV_R2D_SHAPE_SPRITE;
    r->kept->sheets[e->sheet].frame = e->frame;
    return e;
}

/* ---- Paths ------------------------------------------------------------------------------------ */

/* What is kept begins with what it was made of: the head, the points, the verbs. The triangles come behind. */
static size_t r2d_shape_tris_at(const LnvR2dShapeHead_ *h)
{
    return (sizeof(*h) + (size_t)h->points * sizeof(LnvVec2) + (size_t)h->verbs * sizeof(LnvPathVerb) + 3u) & ~(size_t)3u;
}

bool lnv_r2d_kept_path_(LnvRender2D *r, const LnvPathData *path, LnvFillRule rule, const LnvStroke *stroke, LnvR2dInk_ ink, const LnvMat3 *mp,
                        LnvR2dKeep_ *out)
{
    LnvR2dShapeHead_ *h = &out->head;
    LnvR2dShapeKey_ key = {0x243F6A8885A308D3ULL, 0x13198A2E03707344ULL};
    LnvR2dKeptShape_ *e;
    const unsigned char *mem;
    uint64_t before;
    uint32_t i;
    out->shape = NULL;
    out->again = false;
    for (i = 0u; i < 2u; ++i) {
        double at = (double)mp->m[6u + i];
        if (!(fabs(at) < 1e6)) return false;
        at = floor(at * 4096.0 + 0.5) / 4096.0;   /* what scrolling by whole pixels does to the last places of a float is nothing new */
        out->at[i] = floor(at);
        h->m[4u + i] = (float)(at - out->at[i]);
    }
    h->m[0] = mp->m[0];
    h->m[1] = mp->m[1];
    h->m[2] = mp->m[3];
    h->m[3] = mp->m[4];
    h->width = stroke != NULL ? stroke->width : 0.0f;
    h->miter = stroke != NULL ? stroke->miter_limit : 0.0f;
    h->kind = (uint32_t)rule | (ink != LNV_R2D_INK_FADES ? R2D_SHAPE_PLAIN : 0u) | (ink == LNV_R2D_INK_THROUGH ? R2D_SHAPE_THROUGH : 0u);
    if (stroke != NULL) h->kind |= R2D_SHAPE_LINE | (uint32_t)stroke->align << 8 | (uint32_t)stroke->cap << 16 | (uint32_t)stroke->join << 24;
    h->verbs = path->verb_count;
    h->points = path->point_count;
    lnv_r2d_key_add_(&key, h, sizeof(*h));
    lnv_r2d_key_add_(&key, path->points, (size_t)h->points * sizeof(LnvVec2));
    lnv_r2d_key_add_(&key, path->verbs, (size_t)h->verbs * sizeof(LnvPathVerb));
    out->shape = e = lnv_r2d_kept_find_(r, &key, &before);
    if (e == NULL) return false;
    out->again = (before != 0u && before != e->frame) || r->keep_at_once;
    if (e->state == LNV_R2D_SHAPE_FAILED) return true;
    if (e->state != LNV_R2D_SHAPE_SPRITE && e->state != LNV_R2D_SHAPE_MESH) return false;
    mem = (const unsigned char *)e->mem;
    if (memcmp(mem, h, sizeof(*h)) != 0 || memcmp(mem + sizeof(*h), path->points, (size_t)h->points * sizeof(LnvVec2)) != 0 ||
        memcmp(mem + sizeof(*h) + (size_t)h->points * sizeof(LnvVec2), path->verbs, (size_t)h->verbs * sizeof(LnvPathVerb)) != 0) {
        out->shape = NULL;   /* another path with the same key: whoever made it so gets it drawn right, but not fast */
        return false;
    }
    if (e->state == LNV_R2D_SHAPE_SPRITE) r->kept->sheets[e->sheet].frame = e->frame;
    return true;
}

void lnv_r2d_kept_mesh_(const LnvR2dKeep_ *k, LnvR2dTessMesh_ *out_mesh)
{
    const LnvR2dKeptShape_ *e = k->shape;
    out_mesh->verts = (LnvR2dTessVert_ *)(void *)((unsigned char *)e->mem + r2d_shape_tris_at(&k->head));
    out_mesh->tri_count = e->count;
    out_mesh->min_px = e->box[0];
    out_mesh->min_py = e->box[1];
    out_mesh->max_px = e->box[2];
    out_mesh->max_py = e->box[3];
}

bool lnv_r2d_keep_path_(LnvRender2D *r, LnvR2dKeep_ *k, const LnvPathData *path, const LnvR2dTessMesh_ *mesh)
{
    LnvR2dKeptShape_ *e = k->shape;
    const LnvR2dShapeHead_ *h = &k->head;
    const size_t at = r2d_shape_tris_at(h);
    LnvResult res = LNV_ERR_LIMIT_EXCEEDED;
    LnvR2dTessVert_ *v;
    unsigned char *mem;
    size_t bytes = at;
    uint32_t i;
    if (e == NULL || !k->again || e->state != LNV_R2D_SHAPE_SEEN) return false;
    if (at > LNV_R2D_KEPT_BYTES / 8u) {
        e->state = LNV_R2D_SHAPE_NEVER;
        return false;
    }
    if (!lnv_r2d_kept_fits_(r, at)) return false;
    if ((h->kind & R2D_SHAPE_PLAIN) != 0u) res = r2d_make_sprite(r, k, mesh);
    if (res == LNV_ERR_OUT_OF_MEMORY || res == LNV_ERR_BUSY) return false;   /* the next frame asks again */
    if (res != LNV_OK) {
        if ((size_t)mesh->tri_count > (LNV_R2D_KEPT_BYTES / 8u) / (3u * sizeof(*v))) {
            e->state = LNV_R2D_SHAPE_NEVER;
            return false;
        }
        bytes += (size_t)mesh->tri_count * 3u * sizeof(*v);
        if (!lnv_r2d_kept_fits_(r, bytes)) return false;
    }
    mem = (unsigned char *)lnv_alloc(r->alloc, bytes, LNV_R2D_ALIGNOF(LnvR2dShapeHead_));
    if (mem == NULL) return false;
    memcpy(mem, h, sizeof(*h));
    memcpy(mem + sizeof(*h), path->points, (size_t)h->points * sizeof(LnvVec2));
    memcpy(mem + sizeof(*h) + (size_t)h->points * sizeof(LnvVec2), path->verbs, (size_t)h->verbs * sizeof(LnvPathVerb));
    e->mem = mem;
    e->bytes = bytes;
    r->kept->bytes += bytes;
    if (res == LNV_OK) {
        e->state = LNV_R2D_SHAPE_SPRITE;
        r->kept->sheets[e->sheet].frame = e->frame;
        return true;
    }
    v = (LnvR2dTessVert_ *)(void *)(mem + at);
    memcpy(v, mesh->verts, (size_t)mesh->tri_count * 3u * sizeof(*v));
    for (i = 0u; i < mesh->tri_count * 3u; ++i) {
        v[i].px = (float)((double)v[i].px - k->at[0]);
        v[i].py = (float)((double)v[i].py - k->at[1]);
    }
    e->count = mesh->tri_count;
    e->box[0] = mesh->min_px - (float)k->at[0];
    e->box[1] = mesh->min_py - (float)k->at[1];
    e->box[2] = mesh->max_px - (float)k->at[0];
    e->box[3] = mesh->max_py - (float)k->at[1];
    e->state = LNV_R2D_SHAPE_MESH;
    return r->keep_at_once;
}

void lnv_r2d_keep_failed_(LnvRender2D *r, LnvR2dKeep_ *k)
{
    (void)r;
    if (k->shape != NULL && k->shape->state == LNV_R2D_SHAPE_SEEN) {
        k->shape->state = LNV_R2D_SHAPE_FAILED;
    }
}
