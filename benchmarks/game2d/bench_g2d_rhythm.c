/*
 * Lunivect Phase 4 benchmark B-G2D-RHYTHM (T4-BENCH-04, phase4-taskbook.md §4):
 *   240 Hz simulated high-density 4-lane rhythm workload using Lunivect::Game2D + Lunivect::Render2D
 *   (fixed-step 240 Hz loop, camera, sprite batch for 64 simultaneous falling tap/hold notes +
 *   receptors + glow, 4 CPU particle emitters bursting on hits, counting LnvTrackingAllocator).
 *   Outputs per-frame sim_ms, render_cpu_ms, frame_cpu_ms, gpu_time_ms, batches, instances, alloc_delta.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core/time.h"
#include "lunivect/game2d.h"
#include "lunivect/gpu.h"
#include "lunivect/render2d.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BENCH_LANES       4u
#define BENCH_NOTES       64u
#define BENCH_MAX_SPRITES 160u

typedef struct RhythmSimState_ {
    LnvG2dWorld   *world;
    LnvG2dEmitter  emitters[BENCH_LANES];
    float          receptor_flash[BENCH_LANES];
    double         song_time_s;
    uint32_t       hit_counter;
} RhythmSimState_;

static void rhythm_sim_step_(int64_t fixed_dt_ns, uint64_t tick_index, void *user)
{
    RhythmSimState_ *st = (RhythmSimState_ *)user;
    float dt_s = (float)((double)fixed_dt_ns / 1e9);
    uint32_t lane;

    st->song_time_s += (double)dt_s;
    /* High-density 16th-note stream @ 200 BPM (~13.3 hits/sec): trigger burst every 18 ticks @ 240 Hz. */
    if ((tick_index % 18ULL) == 0ULL) {
        uint32_t hit_lane = (uint32_t)((tick_index / 18ULL) % BENCH_LANES);
        st->receptor_flash[hit_lane] = 1.0f;
        (void)lnv_g2d_emitter_burst(st->world, st->emitters[hit_lane], 12u);
        st->hit_counter++;
    }
    for (lane = 0u; lane < BENCH_LANES; ++lane) {
        if (st->receptor_flash[lane] > 0.0f) {
            st->receptor_flash[lane] -= dt_s * 6.5f;
            if (st->receptor_flash[lane] < 0.0f) st->receptor_flash[lane] = 0.0f;
        }
        (void)lnv_g2d_emitter_step(st->world, st->emitters[lane], fixed_dt_ns);
    }
}

static int cmp_double_(const void *a, const void *b)
{
    double da = *(const double *)a;
    double db = *(const double *)b;
    return (da < db) ? -1 : ((da > db) ? 1 : 0);
}

int main(int argc, char **argv)
{
    uint32_t width = 1280u;
    uint32_t height = 720u;
    uint32_t warmup = 60u;
    uint32_t frames = 1200u;
    bool software = false;
    const char *csv_path = NULL;
    FILE *csv = NULL;
    int i;

    LnvTrackingAllocator tracker;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvGpuDevice *gpu = NULL;
    LnvRender2D *r2d = NULL;
    LnvG2dWorld *world = NULL;
    LnvGpuTexture rt = {0};
    LnvRender2DImage note_img = {0};
    LnvG2dLoop loop;
    LnvG2dCamera2D cam;
    RhythmSimState_ sim;
    LnvG2dSprite sprites[BENCH_MAX_SPRITES];
    double *frame_ms = NULL;
    uint64_t total_alloc_delta = 0u;
    uint32_t f, total_frames;
    const int64_t dt_240hz_ns = 4166667LL; /* 1/240 s */
    int64_t sim_clock_ns = 0;

    static const LnvColor8 k_lane_colors[BENCH_LANES] = {
        { 56, 210, 235, 255 },
        { 110, 224, 132, 255 },
        { 252, 198, 64, 255 },
        { 245, 102, 148, 255 },
    };

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--width") == 0 && i + 1 < argc) width = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--height") == 0 && i + 1 < argc) height = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--warmup") == 0 && i + 1 < argc) warmup = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) frames = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--software") == 0) software = true;
        else if (strcmp(argv[i], "--csv") == 0 && i + 1 < argc) csv_path = argv[++i];
    }
    if (frames < 1u) frames = 1u;

    frame_ms = (double *)malloc((size_t)frames * sizeof(double));
    if (frame_ms == NULL) {
        fprintf(stderr, "bench-g2d-rhythm: out of memory\n");
        return 1;
    }

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    cd.allocator = &tracker.iface;
    if (lnv_context_create(&cd, &ctx) != LNV_OK) {
        fprintf(stderr, "bench-g2d-rhythm: lnv_context_create failed\n");
        free(frame_ms);
        lnv_tracking_allocator_destroy(&tracker);
        return 1;
    }

#if defined(_WIN32)
    dd.backend = LNV_GPU_BACKEND_D3D11;
#elif defined(__APPLE__)
    dd.backend = LNV_GPU_BACKEND_METAL;
#else
    dd.backend = LNV_GPU_BACKEND_VULKAN;
#endif
    if (software) dd.flags |= LNV_GPU_DEVICE_SOFTWARE;

    if (lnv_gpu_device_create(ctx, &dd, &gpu) != LNV_OK) {
        fprintf(stderr, "bench-g2d-rhythm: lnv_gpu_device_create failed (%s)\n", lnv_context_last_error(ctx));
        goto fail;
    }
    if (lnv_render2d_create(gpu, NULL, &r2d) != LNV_OK) {
        fprintf(stderr, "bench-g2d-rhythm: lnv_render2d_create failed\n");
        goto fail;
    }
    if (lnv_g2d_world_create(ctx, r2d, &world) != LNV_OK) {
        fprintf(stderr, "bench-g2d-rhythm: lnv_g2d_world_create failed\n");
        goto fail;
    }

    /* Offscreen RGBA8 target + 16x16 white rounded sprite image. */
    {
        LnvGpuTextureDesc td;
        LnvRender2DImageDesc idesc;
        uint8_t px[16u * 16u * 4u];
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.width = width;
        td.height = height;
        td.mip_levels = 1u;
        td.sample_count = 1u;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
        if (lnv_gpu_texture_create(gpu, &td, NULL, &rt) != LNV_OK) {
            fprintf(stderr, "bench-g2d-rhythm: target texture create failed\n");
            goto fail;
        }
        memset(px, 255, sizeof(px));
        memset(&idesc, 0, sizeof(idesc));
        idesc.size = (uint32_t)sizeof(idesc);
        idesc.width = 16u;
        idesc.height = 16u;
        idesc.row_pitch = 16u * 4u;
        idesc.pixels = px;
        if (lnv_render2d_image_create(r2d, &idesc, &note_img) != LNV_OK) {
            fprintf(stderr, "bench-g2d-rhythm: sprite image create failed\n");
            goto fail;
        }
    }

    /* Fixed 240 Hz simulation loop + 4 lane particle emitters. */
    {
        LnvG2dLoopDesc ld;
        uint32_t lane;
        float lane_w = 88.0f;
        float field_x0 = ((float)width - lane_w * (float)BENCH_LANES) * 0.5f;
        float judge_y = (float)height - 108.0f;

        memset(&ld, 0, sizeof(ld));
        ld.size = (uint32_t)sizeof(ld);
        ld.fixed_dt_ns = dt_240hz_ns;
        ld.max_frame_dt_ns = 50000000LL;
        ld.max_steps_per_frame = 8u;
        if (lnv_g2d_loop_init(&loop, &ld) != LNV_OK) goto fail;
        lnv_g2d_loop_reset(&loop, 0);

        cam = lnv_g2d_camera_default(lnv_rect(0.0f, 0.0f, (float)width, (float)height));
        cam.position = lnv_vec2((float)width * 0.5f, (float)height * 0.5f);

        memset(&sim, 0, sizeof(sim));
        sim.world = world;
        for (lane = 0u; lane < BENCH_LANES; ++lane) {
            LnvG2dEmitterDesc ed;
            memset(&ed, 0, sizeof(ed));
            ed.size = (uint32_t)sizeof(ed);
            ed.max_particles = 128u;
            ed.seed = 0x52485954ULL + (uint64_t)lane;
            ed.blend = LNV_CANVAS_BLEND_NORMAL;
            ed.world_space = true;
            ed.rate_per_sec = 0.0f;
            ed.life_min_s = 0.14f;
            ed.life_max_s = 0.30f;
            ed.speed_min = 90.0f;
            ed.speed_max = 260.0f;
            ed.angle_rad = -1.5707963f;
            ed.spread_rad = 1.4f;
            ed.gravity = lnv_vec2(0.0f, 380.0f);
            ed.drag = 0.05f;
            ed.size_start = 8.0f;
            ed.size_end = 1.5f;
            ed.color_start = k_lane_colors[lane];
            ed.color_end = lnv_color8(k_lane_colors[lane].r, k_lane_colors[lane].g, k_lane_colors[lane].b, 0u);
            if (lnv_g2d_emitter_create(world, &ed, &sim.emitters[lane]) != LNV_OK) goto fail;
            (void)lnv_g2d_emitter_set_position(world, sim.emitters[lane],
                lnv_vec2(field_x0 + ((float)lane + 0.5f) * lane_w, judge_y));
        }
    }

    if (csv_path != NULL) {
        csv = fopen(csv_path, "wb");
        if (csv == NULL) {
            fprintf(stderr, "bench-g2d-rhythm: cannot open %s\n", csv_path);
            goto fail;
        }
        fprintf(csv, "frame,sim_ms,render_cpu_ms,frame_cpu_ms,gpu_time_ms,batches,instances,alloc_delta\n");
    }

    total_frames = warmup + frames;
    for (f = 0u; f < total_frames; ++f) {
        LnvAllocStats st_before, st_after;
        LnvG2dLoopResult lr;
        LnvRender2DTarget tgt;
        LnvRender2DStats rstats = lnv_render2d_stats_init();
        LnvCanvas *cv = NULL;
        LnvGpuFrameTiming timing;
        int64_t t0, t_sim, t_end;
        uint32_t sc = 0u;
        uint32_t lane, n;
        float lane_w = 88.0f;
        float field_x0 = ((float)width - lane_w * (float)BENCH_LANES) * 0.5f;
        float judge_y = (float)height - 108.0f;

        lnv_tracking_allocator_stats(&tracker, &st_before);
        t0 = lnv_time_now_ns();

        sim_clock_ns += dt_240hz_ns;
        (void)lnv_g2d_loop_advance(&loop, sim_clock_ns, rhythm_sim_step_, &sim, &lr);
        t_sim = lnv_time_now_ns();

        /* Populate 4 lane backdrops + 4 receptors + 64 simultaneous falling tap/hold notes. */
        for (lane = 0u; lane < BENCH_LANES; ++lane) {
            float lx = field_x0 + ((float)lane + 0.5f) * lane_w;
            LnvG2dSprite *sp = &sprites[sc++];
            memset(sp, 0, sizeof(*sp));
            sp->image = note_img;
            sp->position = lnv_vec2(lx, (float)height * 0.5f);
            sp->size = lnv_vec2(lane_w - 4.0f, (float)height);
            sp->pivot = lnv_vec2(0.5f, 0.5f);
            sp->tint = lnv_color8(20u, 24u, 38u, 255u);
            sp->layer = 0;

            sp = &sprites[sc++];
            memset(sp, 0, sizeof(*sp));
            sp->image = note_img;
            sp->position = lnv_vec2(lx, judge_y);
            sp->size = lnv_vec2(lane_w - 14.0f, 18.0f);
            sp->pivot = lnv_vec2(0.5f, 0.5f);
            sp->tint = lnv_color8(k_lane_colors[lane].r, k_lane_colors[lane].g, k_lane_colors[lane].b,
                                  (uint8_t)(120u + (uint32_t)(sim.receptor_flash[lane] * 135.0f)));
            sp->layer = 1;
        }
        for (n = 0u; n < BENCH_NOTES && sc < BENCH_MAX_SPRITES; ++n) {
            uint32_t ln = n % BENCH_LANES;
            float phase = fmodf((float)sim.song_time_s * 1.45f + (float)n * 0.0625f, 1.0f);
            float ny = phase * judge_y;
            bool is_hold = ((n % 5u) == 0u);
            LnvG2dSprite *sp = &sprites[sc++];
            memset(sp, 0, sizeof(*sp));
            sp->image = note_img;
            sp->position = lnv_vec2(field_x0 + ((float)ln + 0.5f) * lane_w, ny);
            sp->size = lnv_vec2(lane_w - 16.0f, is_hold ? 64.0f : 16.0f);
            sp->pivot = lnv_vec2(0.5f, 1.0f);
            sp->tint = k_lane_colors[ln];
            sp->layer = is_hold ? 2 : 3;
            sp->sort_key = n;
        }

        memset(&tgt, 0, sizeof(tgt));
        tgt.size = (uint32_t)sizeof(tgt);
        tgt.texture = rt;
        tgt.load = LNV_GPU_LOAD_CLEAR;
        tgt.clear_color = lnv_color8(12u, 14u, 22u, 255u);
        tgt.content_scale = 1.0f;
        rstats = lnv_render2d_stats_init();

        if (lnv_gpu_begin_frame(gpu, NULL) != LNV_OK ||
            lnv_render2d_begin(r2d, &tgt, &cv) != LNV_OK) {
            fprintf(stderr, "bench-g2d-rhythm: begin frame failed\n");
            goto fail;
        }
        (void)lnv_g2d_draw_sprites(world, cv, &cam, sprites, sc);
        for (lane = 0u; lane < BENCH_LANES; ++lane) {
            (void)lnv_g2d_emitter_draw(world, cv, &cam, sim.emitters[lane]);
        }
        if (lnv_render2d_end(r2d, cv, NULL) != LNV_OK ||
            lnv_gpu_end_frame(gpu) != LNV_OK) {
            fprintf(stderr, "bench-g2d-rhythm: end frame failed\n");
            goto fail;
        }
        lnv_render2d_stats(r2d, &rstats);

        t_end = lnv_time_now_ns();
        lnv_tracking_allocator_stats(&tracker, &st_after);

        if (f >= warmup) {
            uint32_t idx = f - warmup;
            double s_ms = (double)(t_sim - t0) / 1e6;
            double r_ms = (double)(t_end - t_sim) / 1e6;
            double tot_ms = (double)(t_end - t0) / 1e6;
            double gpu_ms = -1.0;
            uint64_t adelta = st_after.total_count - st_before.total_count;
            uint64_t comp = lnv_gpu_completed_frame(gpu);
            if (comp > 0u) {
                memset(&timing, 0, sizeof(timing));
                if (lnv_gpu_frame_timing(gpu, comp, &timing, NULL, 0u) == LNV_OK) {
                    gpu_ms = (double)timing.gpu_ns / 1e6;
                }
            }
            frame_ms[idx] = tot_ms;
            total_alloc_delta += adelta;
            if (csv != NULL) {
                fprintf(csv, "%u,%.6f,%.6f,%.6f,%.6f,%u,%u,%llu\n",
                        (unsigned)idx, s_ms, r_ms, tot_ms, gpu_ms,
                        (unsigned)rstats.batches, (unsigned)rstats.instances,
                        (unsigned long long)adelta);
            }
        }
    }

    (void)lnv_gpu_wait_idle(gpu);
    if (csv != NULL) fclose(csv);

    {
        double p50, p99, slow_sum = 0.0, low1_fps;
        uint32_t top1 = frames / 100u;
        uint32_t k;
        if (top1 < 1u) top1 = 1u;
        qsort(frame_ms, frames, sizeof(double), cmp_double_);
        p50 = frame_ms[frames / 2u];
        p99 = frame_ms[(size_t)((double)(frames - 1u) * 0.99)];
        for (k = frames - top1; k < frames; ++k) slow_sum += frame_ms[k];
        low1_fps = (slow_sum > 0.0) ? (1000.0 / (slow_sum / (double)top1)) : 0.0;
        printf("B-G2D-RHYTHM: frames=%u p50_ms=%.3f p99_ms=%.3f low1_fps=%.1f allocs=%llu\n",
               (unsigned)frames, p50, p99, low1_fps, (unsigned long long)total_alloc_delta);
    }

    lnv_g2d_world_destroy(world);
    lnv_render2d_image_destroy(r2d, note_img);
    lnv_gpu_texture_destroy(gpu, rt);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(gpu);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_destroy(&tracker);
    free(frame_ms);
    return 0;

fail:
    if (csv != NULL) fclose(csv);
    if (world != NULL) lnv_g2d_world_destroy(world);
    if (r2d != NULL && note_img.id != 0u) lnv_render2d_image_destroy(r2d, note_img);
    if (gpu != NULL && rt.id != 0u) lnv_gpu_texture_destroy(gpu, rt);
    if (r2d != NULL) lnv_render2d_destroy(r2d);
    if (gpu != NULL) lnv_gpu_device_destroy(gpu);
    if (ctx != NULL) lnv_context_destroy(ctx);
    lnv_tracking_allocator_destroy(&tracker);
    free(frame_ms);
    return 1;
}
