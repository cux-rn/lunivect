/*
 * Lunivect Game2D - Camera2D, World, Atlas, FrameAnim, Parallax Scene, and Sprite Batching
 * (T4-G2D-01, RFC-0020 §5).
 * SPDX-License-Identifier: MIT
 */
#include "g2d_internal.h"
#include "lunivect/core/overflow.h"

/* ==== 1. Camera2D ======================================================================== */

static float g2d_noise1d_(uint64_t seed, uint64_t channel, double t)
{
    int64_t i0 = (int64_t)floor(t);
    double frac = t - (double)i0;
    double u = frac * frac * (3.0 - 2.0 * frac);
    uint64_t h0 = lnv_hash_u64(seed ^ (channel * UINT64_C(0x9E3779B97F4A7C15)) ^ (uint64_t)i0);
    uint64_t h1 = lnv_hash_u64(seed ^ (channel * UINT64_C(0x9E3779B97F4A7C15)) ^ (uint64_t)(i0 + 1));
    double v0 = ((double)(h0 >> 40) * (2.0 / 16777215.0)) - 1.0;
    double v1 = ((double)(h1 >> 40) * (2.0 / 16777215.0)) - 1.0;
    return (float)(v0 + (v1 - v0) * u);
}

LnvG2dCamera2D lnv_g2d_camera_default(LnvRect viewport)
{
    LnvG2dCamera2D cam;
    memset(&cam, 0, sizeof(cam));
    cam.zoom = 1.0f;
    cam.viewport = viewport;
    cam.shake_max_offset = 16.0f;
    cam.shake_max_angle = 0.05f;
    cam.shake_decay = 1.5f;
    cam.shake_seed = UINT64_C(0x4C4E5643414D3244);
    return cam;
}

LnvMat3 lnv_g2d_camera_view_matrix(const LnvG2dCamera2D *cam, float parallax_x, float parallax_y)
{
    float zoom, vx, vy, cx, cy, angle;
    LnvMat3 m;
    if (cam == NULL) return lnv_mat3_identity();
    zoom = cam->zoom > 1e-6f ? cam->zoom : 1.0f;
    vx = cam->viewport.x + cam->viewport.w * 0.5f + cam->shake_offset_.x;
    vy = cam->viewport.y + cam->viewport.h * 0.5f + cam->shake_offset_.y;
    cx = cam->position.x * parallax_x;
    cy = cam->position.y * parallax_y;
    angle = -(cam->rotation_rad + cam->shake_angle_);

    m = lnv_mat3_translate(vx, vy);
    if (angle != 0.0f) {
        m = lnv_mat3_mul(m, lnv_mat3_rotate(angle));
    }
    if (zoom != 1.0f) {
        m = lnv_mat3_mul(m, lnv_mat3_scale(zoom, zoom));
    }
    m = lnv_mat3_mul(m, lnv_mat3_translate(-cx, -cy));
    return m;
}

LnvVec2 lnv_g2d_camera_world_to_screen(const LnvG2dCamera2D *cam, LnvVec2 world_pt)
{
    if (cam == NULL) return world_pt;
    return lnv_mat3_transform_point(lnv_g2d_camera_view_matrix(cam, 1.0f, 1.0f), world_pt);
}

LnvVec2 lnv_g2d_camera_screen_to_world(const LnvG2dCamera2D *cam, LnvVec2 screen_pt)
{
    LnvMat3 view, inv;
    if (cam == NULL) return screen_pt;
    view = lnv_g2d_camera_view_matrix(cam, 1.0f, 1.0f);
    if (!lnv_mat3_invert(view, &inv)) return lnv_vec2(0.0f, 0.0f);
    return lnv_mat3_transform_point(inv, screen_pt);
}

LnvRect lnv_g2d_camera_visible_bounds(const LnvG2dCamera2D *cam, float parallax_x, float parallax_y)
{
    LnvMat3 view, inv;
    LnvVec2 c[4];
    float min_x, min_y, max_x, max_y;
    int i;
    if (cam == NULL) return lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
    view = lnv_g2d_camera_view_matrix(cam, parallax_x, parallax_y);
    if (!lnv_mat3_invert(view, &inv)) return lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);

    c[0] = lnv_mat3_transform_point(inv, lnv_vec2(cam->viewport.x, cam->viewport.y));
    c[1] = lnv_mat3_transform_point(inv, lnv_vec2(cam->viewport.x + cam->viewport.w, cam->viewport.y));
    c[2] = lnv_mat3_transform_point(inv, lnv_vec2(cam->viewport.x, cam->viewport.y + cam->viewport.h));
    c[3] = lnv_mat3_transform_point(inv, lnv_vec2(cam->viewport.x + cam->viewport.w, cam->viewport.y + cam->viewport.h));

    min_x = max_x = c[0].x;
    min_y = max_y = c[0].y;
    for (i = 1; i < 4; ++i) {
        if (c[i].x < min_x) min_x = c[i].x;
        if (c[i].x > max_x) max_x = c[i].x;
        if (c[i].y < min_y) min_y = c[i].y;
        if (c[i].y > max_y) max_y = c[i].y;
    }
    return lnv_rect(min_x, min_y, max_x - min_x, max_y - min_y);
}

void lnv_g2d_camera_follow(LnvG2dCamera2D *cam, LnvVec2 target, float stiffness, float dt_s)
{
    float alpha;
    if (cam == NULL || dt_s <= 0.0f || stiffness <= 0.0f) return;
    alpha = 1.0f - expf(-stiffness * dt_s);
    cam->position.x = lnv_lerpf(cam->position.x, target.x, alpha);
    cam->position.y = lnv_lerpf(cam->position.y, target.y, alpha);
}

void lnv_g2d_camera_add_trauma(LnvG2dCamera2D *cam, float amount)
{
    if (cam == NULL || amount <= 0.0f) return;
    cam->trauma = lnv_clampf(cam->trauma + amount, 0.0f, 1.0f);
}

void lnv_g2d_camera_step_shake(LnvG2dCamera2D *cam, float dt_s)
{
    float shake;
    uint64_t seed;
    double freq_t;
    if (cam == NULL) return;
    if (dt_s > 0.0f) {
        cam->shake_time_s += (double)dt_s;
        if (cam->shake_decay > 0.0f) {
            cam->trauma = lnv_clampf(cam->trauma - cam->shake_decay * dt_s, 0.0f, 1.0f);
        }
    }
    if (cam->trauma <= 0.0f) {
        cam->shake_offset_ = lnv_vec2(0.0f, 0.0f);
        cam->shake_angle_ = 0.0f;
        return;
    }
    shake = cam->trauma * cam->trauma;
    seed = cam->shake_seed != 0u ? cam->shake_seed : UINT64_C(0x4C4E5643414D3244);
    freq_t = cam->shake_time_s * 18.0;
    cam->shake_offset_.x = g2d_noise1d_(seed, 1u, freq_t) * cam->shake_max_offset * shake;
    cam->shake_offset_.y = g2d_noise1d_(seed, 2u, freq_t) * cam->shake_max_offset * shake;
    cam->shake_angle_ = g2d_noise1d_(seed, 3u, freq_t) * cam->shake_max_angle * shake;
}

void lnv_g2d_camera_push(LnvCanvas *canvas, const LnvG2dCamera2D *cam,
                         float parallax_x, float parallax_y)
{
    LnvMat3 m;
    if (canvas == NULL || cam == NULL) return;
    lnv_canvas_push_clip_rect(canvas, cam->viewport);
    m = lnv_g2d_camera_view_matrix(cam, parallax_x, parallax_y);
    lnv_canvas_push_transform(canvas, &m);
}

/* ==== 2. World Lifecycle ================================================================= */

static void g2d_atlas_free_rec_(const LnvAllocator *alloc, G2dAtlasRec_ *a)
{
    uint32_t i;
    if (a == NULL) return;
    if (a->names != NULL) {
        for (i = 0u; i < a->count; ++i) {
            if (a->names[i] != NULL) {
                lnv_free(alloc, a->names[i], (size_t)a->name_lens[i] + 1u, 1u);
            }
        }
        lnv_free(alloc, a->names, (size_t)a->count * sizeof(char *), LNV_ALIGNOF(char *));
    }
    if (a->name_lens != NULL) {
        lnv_free(alloc, a->name_lens, (size_t)a->count * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    if (a->rects != NULL) {
        lnv_free(alloc, a->rects, (size_t)a->count * sizeof(LnvRect), LNV_ALIGNOF(LnvRect));
    }
    memset(a, 0, sizeof(*a));
}

static void g2d_anim_free_rec_(const LnvAllocator *alloc, G2dAnimRec_ *an)
{
    if (an == NULL) return;
    if (an->frames != NULL) {
        lnv_free(alloc, an->frames, (size_t)an->count * sizeof(LnvG2dAnimFrame), LNV_ALIGNOF(LnvG2dAnimFrame));
    }
    memset(an, 0, sizeof(*an));
}

LnvResult lnv_g2d_world_create(LnvContext *ctx, LnvRender2D *render2d, LnvG2dWorld **out_world)
{
    const LnvAllocator *alloc;
    LnvG2dWorld *w;
    LnvResult r;
    if (out_world != NULL) *out_world = NULL;
    if (ctx == NULL || render2d == NULL || out_world == NULL) return LNV_ERR_INVALID_ARGUMENT;

    alloc = lnv_context_allocator(ctx);
    w = (LnvG2dWorld *)lnv_alloc(alloc, sizeof(LnvG2dWorld), LNV_ALIGNOF(LnvG2dWorld));
    if (w == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(w, 0, sizeof(*w));
    w->ctx = ctx;
    w->alloc = alloc;
    w->render2d = render2d;

    r = lnv_handle_table_init(&w->atlases, alloc, sizeof(G2dAtlasRec_), LNV_ALIGNOF(G2dAtlasRec_),
                              LNV_HANDLE_TAG_G2D_ATLAS, 0u);
    if (r != LNV_OK) goto fail;
    r = lnv_handle_table_init(&w->anims, alloc, sizeof(G2dAnimRec_), LNV_ALIGNOF(G2dAnimRec_),
                              LNV_HANDLE_TAG_G2D_ANIM, 0u);
    if (r != LNV_OK) goto fail;
    r = lnv_handle_table_init(&w->tilemaps, alloc, sizeof(G2dTileMapRec_), LNV_ALIGNOF(G2dTileMapRec_),
                              LNV_HANDLE_TAG_G2D_TILEMAP, 0u);
    if (r != LNV_OK) goto fail;
    r = lnv_handle_table_init(&w->emitters, alloc, sizeof(G2dEmitterRec_), LNV_ALIGNOF(G2dEmitterRec_),
                              LNV_HANDLE_TAG_G2D_EMITTER, 0u);
    if (r != LNV_OK) goto fail;
    r = lnv_handle_table_init(&w->scenes, alloc, sizeof(G2dSceneRec_), LNV_ALIGNOF(G2dSceneRec_),
                              LNV_HANDLE_TAG_G2D_SCENE, 0u);
    if (r != LNV_OK) goto fail;

    *out_world = w;
    return LNV_OK;

fail:
    lnv_g2d_world_destroy(w);
    return r;
}

void lnv_g2d_world_destroy(LnvG2dWorld *world)
{
    uint32_t cur;
    uint64_t h;
    void *p;
    const LnvAllocator *alloc;
    if (world == NULL) return;
    alloc = world->alloc;

    cur = 0u;
    while (lnv_handle_table_next(&world->atlases, &cur, &h, &p)) {
        g2d_atlas_free_rec_(alloc, (G2dAtlasRec_ *)p);
    }
    cur = 0u;
    while (lnv_handle_table_next(&world->anims, &cur, &h, &p)) {
        g2d_anim_free_rec_(alloc, (G2dAnimRec_ *)p);
    }
    cur = 0u;
    while (lnv_handle_table_next(&world->tilemaps, &cur, &h, &p)) {
        g2d_tilemap_free_rec_(alloc, (G2dTileMapRec_ *)p);
    }
    cur = 0u;
    while (lnv_handle_table_next(&world->emitters, &cur, &h, &p)) {
        g2d_emitter_free_rec_(alloc, (G2dEmitterRec_ *)p);
    }

    lnv_handle_table_destroy(&world->atlases);
    lnv_handle_table_destroy(&world->anims);
    lnv_handle_table_destroy(&world->tilemaps);
    lnv_handle_table_destroy(&world->emitters);
    lnv_handle_table_destroy(&world->scenes);

    if (world->sort_a != NULL) {
        lnv_free(alloc, world->sort_a, (size_t)world->sort_cap * sizeof(G2dSpriteSortItem_),
                 LNV_ALIGNOF(G2dSpriteSortItem_));
    }
    if (world->sort_b != NULL) {
        lnv_free(alloc, world->sort_b, (size_t)world->sort_cap * sizeof(G2dSpriteSortItem_),
                 LNV_ALIGNOF(G2dSpriteSortItem_));
    }
    lnv_free(alloc, world, sizeof(LnvG2dWorld), LNV_ALIGNOF(LnvG2dWorld));
}

/* ==== 3. Atlas & FrameAnim =============================================================== */

LnvResult lnv_g2d_atlas_create(LnvG2dWorld *world, LnvRender2DImage image,
                               const LnvG2dAtlasRegion *regions, uint32_t region_count,
                               LnvG2dAtlas *out_atlas)
{
    uint64_t h = 0u;
    void *slot = NULL;
    G2dAtlasRec_ *rec;
    uint32_t i;
    LnvResult r;

    if (out_atlas != NULL) out_atlas->id = 0u;
    if (world == NULL || regions == NULL || region_count == 0u || out_atlas == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (region_count > 65536u) return LNV_ERR_LIMIT_EXCEEDED;

    r = lnv_handle_table_create(&world->atlases, &h, &slot);
    if (r != LNV_OK) return r;
    rec = (G2dAtlasRec_ *)slot;
    rec->image = image;
    rec->count = region_count;
    rec->rects = (LnvRect *)lnv_alloc_array(world->alloc, region_count, sizeof(LnvRect), LNV_ALIGNOF(LnvRect));
    rec->names = (char **)lnv_alloc_array(world->alloc, region_count, sizeof(char *), LNV_ALIGNOF(char *));
    rec->name_lens = (uint32_t *)lnv_alloc_array(world->alloc, region_count, sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    if (rec->rects == NULL || rec->names == NULL || rec->name_lens == NULL) {
        g2d_atlas_free_rec_(world->alloc, rec);
        (void)lnv_handle_table_release(&world->atlases, h);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memset(rec->names, 0, (size_t)region_count * sizeof(char *));
    memset(rec->name_lens, 0, (size_t)region_count * sizeof(uint32_t));

    for (i = 0u; i < region_count; ++i) {
        rec->rects[i] = regions[i].rect_px;
        if (regions[i].name != NULL && regions[i].name[0] != '\0') {
            size_t len = strlen(regions[i].name);
            char *cp = (char *)lnv_alloc(world->alloc, len + 1u, 1u);
            if (cp == NULL) {
                g2d_atlas_free_rec_(world->alloc, rec);
                (void)lnv_handle_table_release(&world->atlases, h);
                return LNV_ERR_OUT_OF_MEMORY;
            }
            memcpy(cp, regions[i].name, len + 1u);
            rec->names[i] = cp;
            rec->name_lens[i] = (uint32_t)len;
        }
    }

    out_atlas->id = h;
    return LNV_OK;
}

LnvResult lnv_g2d_atlas_create_grid(LnvG2dWorld *world, LnvRender2DImage image,
                                    uint32_t cell_w, uint32_t cell_h, uint32_t cols, uint32_t rows,
                                    LnvG2dAtlas *out_atlas)
{
    uint64_t total64;
    uint32_t total, r_idx, c_idx;
    uint64_t h = 0u;
    void *slot = NULL;
    G2dAtlasRec_ *rec;
    LnvResult r;

    if (out_atlas != NULL) out_atlas->id = 0u;
    if (world == NULL || cell_w == 0u || cell_h == 0u || cols == 0u || rows == 0u || out_atlas == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (lnv_mul_overflow_u64((uint64_t)cols, (uint64_t)rows, &total64) || total64 > 65536u) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    total = (uint32_t)total64;

    r = lnv_handle_table_create(&world->atlases, &h, &slot);
    if (r != LNV_OK) return r;
    rec = (G2dAtlasRec_ *)slot;
    rec->image = image;
    rec->count = total;
    rec->rects = (LnvRect *)lnv_alloc_array(world->alloc, total, sizeof(LnvRect), LNV_ALIGNOF(LnvRect));
    if (rec->rects == NULL) {
        (void)lnv_handle_table_release(&world->atlases, h);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    for (r_idx = 0u; r_idx < rows; ++r_idx) {
        for (c_idx = 0u; c_idx < cols; ++c_idx) {
            rec->rects[r_idx * cols + c_idx] = lnv_rect(
                (float)(c_idx * cell_w), (float)(r_idx * cell_h), (float)cell_w, (float)cell_h);
        }
    }
    out_atlas->id = h;
    return LNV_OK;
}

void lnv_g2d_atlas_destroy(LnvG2dWorld *world, LnvG2dAtlas atlas)
{
    G2dAtlasRec_ *rec;
    if (world == NULL || atlas.id == 0u) return;
    rec = (G2dAtlasRec_ *)lnv_handle_table_get(&world->atlases, atlas.id);
    if (rec == NULL) return;
    g2d_atlas_free_rec_(world->alloc, rec);
    (void)lnv_handle_table_release(&world->atlases, atlas.id);
}

LnvResult lnv_g2d_atlas_region(const LnvG2dWorld *world, LnvG2dAtlas atlas,
                               uint32_t index, LnvRect *out_rect_px)
{
    const G2dAtlasRec_ *rec;
    if (world == NULL || out_rect_px == NULL) return LNV_ERR_INVALID_ARGUMENT;
    rec = (const G2dAtlasRec_ *)lnv_handle_table_get(&world->atlases, atlas.id);
    if (rec == NULL) return LNV_ERR_STALE_HANDLE;
    if (index >= rec->count) return LNV_ERR_INVALID_ARGUMENT;
    *out_rect_px = rec->rects[index];
    return LNV_OK;
}

LnvResult lnv_g2d_atlas_find(const LnvG2dWorld *world, LnvG2dAtlas atlas,
                             const char *name, LnvRect *out_rect_px)
{
    const G2dAtlasRec_ *rec;
    uint32_t i;
    if (world == NULL || name == NULL || out_rect_px == NULL) return LNV_ERR_INVALID_ARGUMENT;
    rec = (const G2dAtlasRec_ *)lnv_handle_table_get(&world->atlases, atlas.id);
    if (rec == NULL) return LNV_ERR_STALE_HANDLE;
    if (rec->names != NULL) {
        for (i = 0u; i < rec->count; ++i) {
            if (rec->names[i] != NULL && strcmp(rec->names[i], name) == 0) {
                *out_rect_px = rec->rects[i];
                return LNV_OK;
            }
        }
    }
    return LNV_ERR_NOT_FOUND;
}

LnvResult lnv_g2d_anim_create(LnvG2dWorld *world, LnvRender2DImage image,
                              const LnvG2dAnimFrame *frames, uint32_t frame_count,
                              LnvG2dAnimPlayMode mode, LnvG2dAnim *out_anim)
{
    uint64_t h = 0u;
    void *slot = NULL;
    G2dAnimRec_ *rec;
    int64_t total = 0;
    uint32_t i;
    LnvResult r;

    if (out_anim != NULL) out_anim->id = 0u;
    if (world == NULL || frames == NULL || frame_count == 0u || out_anim == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (mode > LNV_G2D_ANIM_PING_PONG) return LNV_ERR_INVALID_ARGUMENT;
    if (frame_count > 4096u) return LNV_ERR_LIMIT_EXCEEDED;
    for (i = 0u; i < frame_count; ++i) {
        if (frames[i].duration_ns <= 0) return LNV_ERR_INVALID_ARGUMENT;
        if (total > INT64_MAX - frames[i].duration_ns) return LNV_ERR_OVERFLOW;
        total += frames[i].duration_ns;
    }

    r = lnv_handle_table_create(&world->anims, &h, &slot);
    if (r != LNV_OK) return r;
    rec = (G2dAnimRec_ *)slot;
    rec->image = image;
    rec->count = frame_count;
    rec->total_duration_ns = total;
    rec->mode = mode;
    rec->frames = (LnvG2dAnimFrame *)lnv_alloc_array(world->alloc, frame_count, sizeof(LnvG2dAnimFrame),
                                                     LNV_ALIGNOF(LnvG2dAnimFrame));
    if (rec->frames == NULL) {
        (void)lnv_handle_table_release(&world->anims, h);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memcpy(rec->frames, frames, (size_t)frame_count * sizeof(LnvG2dAnimFrame));
    out_anim->id = h;
    return LNV_OK;
}

void lnv_g2d_anim_destroy(LnvG2dWorld *world, LnvG2dAnim anim)
{
    G2dAnimRec_ *rec;
    if (world == NULL || anim.id == 0u) return;
    rec = (G2dAnimRec_ *)lnv_handle_table_get(&world->anims, anim.id);
    if (rec == NULL) return;
    g2d_anim_free_rec_(world->alloc, rec);
    (void)lnv_handle_table_release(&world->anims, anim.id);
}

LnvResult lnv_g2d_anim_sample(const LnvG2dWorld *world, LnvG2dAnim anim, int64_t elapsed_ns,
                              LnvRender2DImage *out_image, LnvRect *out_src_px, bool *out_finished)
{
    const G2dAnimRec_ *rec;
    int64_t t;
    uint32_t i, chosen;
    bool finished = false;

    if (world == NULL || out_src_px == NULL) return LNV_ERR_INVALID_ARGUMENT;
    rec = (const G2dAnimRec_ *)lnv_handle_table_get(&world->anims, anim.id);
    if (rec == NULL) return LNV_ERR_STALE_HANDLE;

    if (elapsed_ns < 0) elapsed_ns = 0;
    if (rec->mode == LNV_G2D_ANIM_ONCE) {
        if (elapsed_ns >= rec->total_duration_ns) {
            chosen = rec->count - 1u;
            finished = true;
            goto emit;
        }
        t = elapsed_ns;
    } else if (rec->mode == LNV_G2D_ANIM_LOOP) {
        t = elapsed_ns % rec->total_duration_ns;
    } else {
        /* PING_PONG: forward [0..total), backward [total..2*total) */
        int64_t cycle = rec->total_duration_ns;
        int64_t iter = elapsed_ns / cycle;
        int64_t rem = elapsed_ns % cycle;
        t = (iter & 1) ? (cycle - 1 - rem) : rem;
    }

    chosen = rec->count - 1u;
    for (i = 0u; i < rec->count; ++i) {
        if (t < rec->frames[i].duration_ns) {
            chosen = i;
            break;
        }
        t -= rec->frames[i].duration_ns;
    }

emit:
    if (out_image != NULL) *out_image = rec->image;
    *out_src_px = rec->frames[chosen].src_px;
    if (out_finished != NULL) *out_finished = finished;
    return LNV_OK;
}

/* ==== 4. Parallax Scene ================================================================== */

LnvResult lnv_g2d_scene_create(LnvG2dWorld *world, LnvG2dScene *out_scene)
{
    uint64_t h = 0u;
    void *slot = NULL;
    LnvResult r;
    if (out_scene != NULL) out_scene->id = 0u;
    if (world == NULL || out_scene == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_handle_table_create(&world->scenes, &h, &slot);
    if (r != LNV_OK) return r;
    out_scene->id = h;
    return LNV_OK;
}

void lnv_g2d_scene_destroy(LnvG2dWorld *world, LnvG2dScene scene)
{
    if (world == NULL || scene.id == 0u) return;
    (void)lnv_handle_table_release(&world->scenes, scene.id);
}

LnvResult lnv_g2d_scene_add_layer(LnvG2dWorld *world, LnvG2dScene scene,
                                  const LnvG2dSceneLayerDesc *desc, uint32_t *out_layer_index)
{
    G2dSceneRec_ *rec;
    uint32_t idx;
    if (world == NULL || desc == NULL) return LNV_ERR_INVALID_ARGUMENT;
    rec = (G2dSceneRec_ *)lnv_handle_table_get(&world->scenes, scene.id);
    if (rec == NULL) return LNV_ERR_STALE_HANDLE;
    if (rec->layer_count >= LNV_G2D_MAX_SCENE_LAYERS) return LNV_ERR_LIMIT_EXCEEDED;
    idx = rec->layer_count++;
    rec->layers[idx] = *desc;
    rec->layers[idx].opacity = lnv_clampf(desc->opacity, 0.0f, 1.0f);
    if (out_layer_index != NULL) *out_layer_index = idx;
    return LNV_OK;
}

LnvResult lnv_g2d_scene_layer_push(LnvG2dWorld *world, LnvG2dScene scene, uint32_t layer_index,
                                   LnvCanvas *canvas, const LnvG2dCamera2D *cam)
{
    const G2dSceneRec_ *rec;
    const LnvG2dSceneLayerDesc *layer;
    if (world == NULL || canvas == NULL || cam == NULL) return LNV_ERR_INVALID_ARGUMENT;
    rec = (const G2dSceneRec_ *)lnv_handle_table_get(&world->scenes, scene.id);
    if (rec == NULL) return LNV_ERR_STALE_HANDLE;
    if (layer_index >= rec->layer_count) return LNV_ERR_INVALID_ARGUMENT;
    layer = &rec->layers[layer_index];
    lnv_g2d_camera_push(canvas, cam, layer->parallax_x, layer->parallax_y);
    lnv_canvas_push_opacity(canvas, layer->visible ? layer->opacity : 0.0f);
    return LNV_OK;
}

void lnv_g2d_scene_layer_pop(LnvCanvas *canvas)
{
    if (canvas == NULL) return;
    lnv_canvas_pop(canvas); /* opacity */
    lnv_canvas_pop(canvas); /* transform */
    lnv_canvas_pop(canvas); /* viewport clip */
}

/* ==== 5. Frustum-Culled Stable-Sorted Sprite Batching (Zero Steady-State Alloc) ========== */

static bool g2d_sort_item_le_(const G2dSpriteSortItem_ *a, const G2dSpriteSortItem_ *b)
{
    if (a->layer != b->layer) return a->layer < b->layer;
    if (a->sort_key != b->sort_key) return a->sort_key < b->sort_key;
    return a->index <= b->index;
}

static void g2d_stable_mergesort_(G2dSpriteSortItem_ *a, G2dSpriteSortItem_ *b, uint32_t n)
{
    uint32_t width;
    G2dSpriteSortItem_ *src = a;
    G2dSpriteSortItem_ *dst = b;
    if (n < 2u) return;
    for (width = 1u; width < n; width *= 2u) {
        uint32_t i;
        for (i = 0u; i < n; i += 2u * width) {
            uint32_t left = i;
            uint32_t mid = i + width < n ? i + width : n;
            uint32_t right = i + 2u * width < n ? i + 2u * width : n;
            uint32_t p = left, q = mid, k = left;
            while (p < mid && q < right) {
                if (g2d_sort_item_le_(&src[p], &src[q])) {
                    dst[k++] = src[p++];
                } else {
                    dst[k++] = src[q++];
                }
            }
            while (p < mid) dst[k++] = src[p++];
            while (q < right) dst[k++] = src[q++];
        }
        {
            G2dSpriteSortItem_ *tmp = src;
            src = dst;
            dst = tmp;
        }
    }
    if (src != a) {
        memcpy(a, src, (size_t)n * sizeof(G2dSpriteSortItem_));
    }
}

static bool g2d_sprite_visible_(const LnvG2dSprite *s, LnvRect vis)
{
    float w = fabsf(s->size.x);
    float h = fabsf(s->size.y);
    float min_x, min_y, max_x, max_y;
    if (w <= 0.0f || h <= 0.0f) return false;
    if (s->rotation_rad == 0.0f) {
        min_x = s->position.x - s->pivot.x * w;
        min_y = s->position.y - s->pivot.y * h;
        max_x = min_x + w;
        max_y = min_y + h;
    } else {
        float rx = lnv_maxf(fabsf(s->pivot.x), fabsf(1.0f - s->pivot.x)) * w;
        float ry = lnv_maxf(fabsf(s->pivot.y), fabsf(1.0f - s->pivot.y)) * h;
        float rad = sqrtf(rx * rx + ry * ry);
        min_x = s->position.x - rad;
        min_y = s->position.y - rad;
        max_x = s->position.x + rad;
        max_y = s->position.y + rad;
    }
    return !(max_x < vis.x || min_x > vis.x + vis.w || max_y < vis.y || min_y > vis.y + vis.h);
}

static void g2d_draw_nine_patch_subrect_(LnvCanvas *canvas, const LnvG2dSprite *s, LnvRect dst)
{
    float sl = s->nine_src_px.left > 0.0f ? s->nine_src_px.left : 0.0f;
    float sr = s->nine_src_px.right > 0.0f ? s->nine_src_px.right : 0.0f;
    float st = s->nine_src_px.top > 0.0f ? s->nine_src_px.top : 0.0f;
    float sb = s->nine_src_px.bottom > 0.0f ? s->nine_src_px.bottom : 0.0f;
    float dl = s->nine_dst.left > 0.0f ? s->nine_dst.left : 0.0f;
    float dr = s->nine_dst.right > 0.0f ? s->nine_dst.right : 0.0f;
    float dt = s->nine_dst.top > 0.0f ? s->nine_dst.top : 0.0f;
    float db = s->nine_dst.bottom > 0.0f ? s->nine_dst.bottom : 0.0f;
    float sx[4], sy[4], dx[4], dy[4];
    int row, col;

    if (sl + sr > s->src_px.w && sl + sr > 0.0f) {
        float k = s->src_px.w / (sl + sr);
        sl *= k;
        sr *= k;
    }
    if (st + sb > s->src_px.h && st + sb > 0.0f) {
        float k = s->src_px.h / (st + sb);
        st *= k;
        sb *= k;
    }
    if (dl + dr > dst.w && dl + dr > 0.0f) {
        float k = dst.w / (dl + dr);
        dl *= k;
        dr *= k;
    }
    if (dt + db > dst.h && dt + db > 0.0f) {
        float k = dst.h / (dt + db);
        dt *= k;
        db *= k;
    }

    sx[0] = s->src_px.x;
    sx[1] = s->src_px.x + sl;
    sx[2] = s->src_px.x + s->src_px.w - sr;
    sx[3] = s->src_px.x + s->src_px.w;
    sy[0] = s->src_px.y;
    sy[1] = s->src_px.y + st;
    sy[2] = s->src_px.y + s->src_px.h - sb;
    sy[3] = s->src_px.y + s->src_px.h;

    dx[0] = dst.x;
    dx[1] = dst.x + dl;
    dx[2] = dst.x + dst.w - dr;
    dx[3] = dst.x + dst.w;
    dy[0] = dst.y;
    dy[1] = dst.y + dt;
    dy[2] = dst.y + dst.h - db;
    dy[3] = dst.y + dst.h;

    for (row = 0; row < 3; ++row) {
        float sh = sy[row + 1] - sy[row];
        float dh = dy[row + 1] - dy[row];
        if (sh <= 0.0f || dh <= 0.0f) continue;
        for (col = 0; col < 3; ++col) {
            float sw = sx[col + 1] - sx[col];
            float dw = dx[col + 1] - dx[col];
            if (sw <= 0.0f || dw <= 0.0f) continue;
            {
                LnvRect sub_src = lnv_rect(sx[col], sy[row], sw, sh);
                LnvRect sub_dst = lnv_rect(dx[col], dy[row], dw, dh);
                lnv_canvas_draw_image(canvas, s->image, &sub_src, sub_dst, s->tint, s->sampling);
            }
        }
    }
}

LnvResult lnv_g2d_draw_sprites(LnvG2dWorld *world, LnvCanvas *canvas,
                               const LnvG2dCamera2D *cam,
                               const LnvG2dSprite *sprites, uint32_t count)
{
    LnvRect vis = lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
    bool do_cull = (cam != NULL);
    uint32_t vis_count = 0u, i;

    if (world == NULL || canvas == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (count == 0u) return LNV_OK;
    if (sprites == NULL) return LNV_ERR_INVALID_ARGUMENT;

    if (world->sort_cap < count) {
        uint32_t new_cap = world->sort_cap == 0u ? 256u : world->sort_cap;
        G2dSpriteSortItem_ *na, *nb;
        while (new_cap < count) {
            if (new_cap > (UINT32_MAX / 2u)) { new_cap = count; break; }
            new_cap *= 2u;
        }
        na = (G2dSpriteSortItem_ *)lnv_alloc_array(world->alloc, new_cap, sizeof(G2dSpriteSortItem_),
                                                   LNV_ALIGNOF(G2dSpriteSortItem_));
        nb = (G2dSpriteSortItem_ *)lnv_alloc_array(world->alloc, new_cap, sizeof(G2dSpriteSortItem_),
                                                   LNV_ALIGNOF(G2dSpriteSortItem_));
        if (na == NULL || nb == NULL) {
            if (na != NULL) lnv_free(world->alloc, na, (size_t)new_cap * sizeof(G2dSpriteSortItem_), LNV_ALIGNOF(G2dSpriteSortItem_));
            if (nb != NULL) lnv_free(world->alloc, nb, (size_t)new_cap * sizeof(G2dSpriteSortItem_), LNV_ALIGNOF(G2dSpriteSortItem_));
            return LNV_ERR_OUT_OF_MEMORY;
        }
        if (world->sort_a != NULL) {
            lnv_free(world->alloc, world->sort_a, (size_t)world->sort_cap * sizeof(G2dSpriteSortItem_), LNV_ALIGNOF(G2dSpriteSortItem_));
        }
        if (world->sort_b != NULL) {
            lnv_free(world->alloc, world->sort_b, (size_t)world->sort_cap * sizeof(G2dSpriteSortItem_), LNV_ALIGNOF(G2dSpriteSortItem_));
        }
        world->sort_a = na;
        world->sort_b = nb;
        world->sort_cap = new_cap;
    }

    if (do_cull) {
        vis = lnv_g2d_camera_visible_bounds(cam, 1.0f, 1.0f);
    }

    for (i = 0u; i < count; ++i) {
        if (sprites[i].image.id == 0u) continue;
        if (do_cull && !g2d_sprite_visible_(&sprites[i], vis)) continue;
        world->sort_a[vis_count].index = i;
        world->sort_a[vis_count].layer = sprites[i].layer;
        world->sort_a[vis_count].sort_key = sprites[i].sort_key;
        ++vis_count;
    }

    g2d_stable_mergesort_(world->sort_a, world->sort_b, vis_count);

    for (i = 0u; i < vis_count; ++i) {
        const LnvG2dSprite *s = &sprites[world->sort_a[i].index];
        bool has_src = (s->src_px.w > 0.0f && s->src_px.h > 0.0f);
        const LnvRect *src_ptr = has_src ? &s->src_px : NULL;
        bool flip_x = (s->flags & LNV_G2D_SPRITE_FLIP_X) != 0u;
        bool flip_y = (s->flags & LNV_G2D_SPRITE_FLIP_Y) != 0u;
        bool nine = (s->flags & LNV_G2D_SPRITE_NINE_PATCH) != 0u;
        bool need_xform = (s->rotation_rad != 0.0f) || flip_x || flip_y;
        LnvRect dst;

        if (!need_xform) {
            dst = lnv_rect(s->position.x - s->pivot.x * s->size.x,
                           s->position.y - s->pivot.y * s->size.y,
                           s->size.x, s->size.y);
            if (nine) {
                if (has_src) {
                    g2d_draw_nine_patch_subrect_(canvas, s, dst);
                } else {
                    lnv_canvas_draw_nine_patch(canvas, s->image, s->nine_src_px, dst, s->nine_dst, s->tint);
                }
            } else {
                lnv_canvas_draw_image(canvas, s->image, src_ptr, dst, s->tint, s->sampling);
            }
        } else {
            LnvMat3 m = lnv_mat3_translate(s->position.x, s->position.y);
            if (s->rotation_rad != 0.0f) {
                m = lnv_mat3_mul(m, lnv_mat3_rotate(s->rotation_rad));
            }
            if (flip_x || flip_y) {
                m = lnv_mat3_mul(m, lnv_mat3_scale(flip_x ? -1.0f : 1.0f, flip_y ? -1.0f : 1.0f));
            }
            lnv_canvas_push_transform(canvas, &m);
            dst = lnv_rect(-s->pivot.x * s->size.x, -s->pivot.y * s->size.y, s->size.x, s->size.y);
            if (nine) {
                if (has_src) {
                    g2d_draw_nine_patch_subrect_(canvas, s, dst);
                } else {
                    lnv_canvas_draw_nine_patch(canvas, s->image, s->nine_src_px, dst, s->nine_dst, s->tint);
                }
            } else {
                lnv_canvas_draw_image(canvas, s->image, src_ptr, dst, s->tint, s->sampling);
            }
            lnv_canvas_pop(canvas);
        }
    }
    return LNV_OK;
}
