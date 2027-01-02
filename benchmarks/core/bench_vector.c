/*
 * Lunivect vector-instruction benchmark B-VECTOR (T7-WIN-01): the work that can be done with SSE2 or NEON, one line for each kind.
 *   Matrices have both versions in one program. For the others build a second time with what docs/performance/03-vector-instructions.md says,
 *   and compare the two.
 *     bench-vector [--ms 200] [picture.png picture.jpg ...]
 * SPDX-License-Identifier: MIT
 */
#include "audio_internal.h"
#include "lunivect/audio.h"
#include "lunivect/core.h"
#include "lunivect/image.h"
#include "lunivect/image_provider.h"
#include "math_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct Work {
    LnvContext *ctx;
    LnvMat4 m[64];
    LnvVec4 v[64];
    float sink;
    LnvAudioResampler_ *resampler, *half;
    LnvAudioOutput *out;
    LnvAudioStream streams[8];
    float *in, *pcm;                    /* 512 frames of stereo, and room for twice that */
    uint8_t *pixels;                    /* 512 x 512 */
    const void *file;
    size_t file_size;
} Work;

typedef void (*WorkFn)(Work *w);

static int by_size(const void *a, const void *b)
{
    const double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y ? 1 : 0;
}

/* The median of 9 times of ms / 9 each, in nanoseconds for one call. */
static double median_ns(WorkFn fn, Work *w, uint32_t ms)
{
    double t[9];
    const int64_t each = (int64_t)ms * LNV_NS_PER_MS / 9;
    uint32_t i;
    fn(w);
    for (i = 0u; i < 9u; ++i) {
        uint64_t calls = 0u;
        const int64_t start = lnv_time_now_ns();
        int64_t now;
        do {
            fn(w);
            ++calls;
            now = lnv_time_now_ns();
        } while (now - start < each);
        t[i] = (double)(now - start) / (double)calls;
    }
    qsort(t, 9u, sizeof(t[0]), by_size);
    return t[4];
}

#define MATRIX_WORK(name, expr)                                                       \
    static void name(Work *w)                                                         \
    {                                                                                 \
        uint32_t i, k;                                                                \
        for (k = 0u; k < 16u; ++k) {                                                  \
            for (i = 0u; i < 63u; ++i) expr;                                          \
        }                                                                             \
        w->sink += w->v[3].x + w->m[3].m[5];                                          \
    }
static LnvMat4 g_mat[64];
static LnvVec4 g_vec[64];
MATRIX_WORK(mat_mul, g_mat[i] = lnv_mat4_mul(w->m[i], w->m[i + 1u]))
MATRIX_WORK(mat_mul_scalar, g_mat[i] = lnv_math_mat4_mul_scalar_(w->m[i], w->m[i + 1u]))
MATRIX_WORK(mat_transform, g_vec[i] = lnv_mat4_transform(w->m[i], w->v[i + 1u]))
MATRIX_WORK(mat_transform_scalar, g_vec[i] = lnv_math_mat4_transform_scalar_(w->m[i], w->v[i + 1u]))

static void resample(Work *w)
{
    uint32_t in_frames = 512u, out_frames = 1024u;
    lnv_audio_resampler_process_(w->resampler, w->in, &in_frames, w->pcm, &out_frames);
}

static void resample_half(Work *w)
{
    uint32_t in_frames = 512u, out_frames = 1024u;
    lnv_audio_resampler_process_(w->half, w->in, &in_frames, w->pcm, &out_frames);
}

static void mix(Work *w)
{
    uint32_t i, written;
    for (i = 0u; i < 8u; ++i) (void)lnv_audio_stream_write_pcm(w->out, w->streams[i], w->in, 512u, &written);
    (void)lnv_audio_output_render_offline(w->out, w->pcm, 512u);
}

static void premultiply(Work *w) { lnv_image_premultiply_rgba8(w->pixels, 512u * 512u); }

static void decode(Work *w)
{
    LnvImage im;
    const LnvImageDecodeDesc d = lnv_image_decode_desc_default();
    memset(&im, 0, sizeof(im));
    if (lnv_image_decode(w->ctx, w->file, w->file_size, &d, &im) == LNV_OK) lnv_image_free(&im);
}

/* What the image provider takes to decode a picture and make it `side` large; 0: as large as it is. In milliseconds, the median of 9; < 0: no. */
static double provider_ms(LnvContext *ctx, LnvFileSystem *here, const char *name, uint32_t side)
{
    double t[9];
    uint32_t i;
    for (i = 0u; i < 9u; ++i) {
        LnvImageProviderDesc pd = lnv_image_provider_desc_default();
        LnvImageSchemeDesc sd = lnv_image_scheme_desc_default();
        LnvImageRequestDesc rd = lnv_image_request_desc_default();
        LnvImageProviderStats st = lnv_image_provider_stats_init();
        LnvImageReadyView v = lnv_image_ready_view_init();
        LnvImageProvider *p = NULL;
        LnvImageReqId id = 0u;
        char uri[300];
        bool ok;
        pd.worker_count = 1u;
        sd.scheme = "file";
        sd.fetch = lnv_image_fetch_file;
        sd.user = here;
        (void)snprintf(uri, sizeof(uri), "file:///%s", name);
        rd.uri = uri;
        rd.target_width = side;
        rd.target_height = side;
        ok = lnv_image_provider_create(ctx, &pd, &p) == LNV_OK && lnv_image_provider_register_scheme(p, &sd) == LNV_OK &&
             lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK;
        while (ok && !lnv_image_provider_poll_ready(p, &v)) lnv_sleep_ns(LNV_NS_PER_MS);
        ok = ok && v.status == LNV_IMAGE_STATUS_READY && lnv_image_provider_get_stats(p, &st) == LNV_OK;
        if (ok) lnv_image_provider_release(p, id);
        lnv_image_provider_destroy(p);
        if (!ok) return -1.0;
        t[i] = (double)st.total_decode_ns / 1e6;
    }
    qsort(t, 9u, sizeof(t[0]), by_size);
    return t[4];
}

static bool setup(Work *w)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvAudioEngine *engine = NULL;
    uint32_t i;
    for (i = 0u; i < 64u; ++i) {
        uint32_t k;
        for (k = 0u; k < 16u; ++k) w->m[i].m[k] = (float)((i * 7u + k * 3u) % 11u) * 0.125f - 0.5f;
        w->v[i] = lnv_vec4((float)i, 1.0f, (float)(i % 5u), 1.0f);
    }
    w->in = (float *)calloc(1024u, sizeof(float));
    w->pcm = (float *)calloc(2048u, sizeof(float));
    w->pixels = (uint8_t *)malloc(512u * 512u * 4u);
    if (w->in == NULL || w->pcm == NULL || w->pixels == NULL) return false;
    for (i = 0u; i < 1024u; ++i) w->in[i] = (float)((i * 37u) % 200u) * 0.001f - 0.1f;
    for (i = 0u; i < 512u * 512u * 4u; ++i) w->pixels[i] = (uint8_t)(i * 31u >> 3);
    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    od.mode = LNV_AUDIO_MODE_STANDARD;
    od.spec.format = LNV_AUDIO_FMT_F32;
    od.spec.sample_rate = 48000u;
    od.spec.channels = 2u;
    od.desired_period_frames = 512u;
    if (lnv_context_create(&cd, &w->ctx) != LNV_OK || lnv_audio_engine_create(w->ctx, &ed, &engine) != LNV_OK ||
        lnv_audio_output_open(engine, &od, &w->out) != LNV_OK ||
        lnv_audio_resampler_create_(lnv_default_allocator(), 2u, 44100u, 48000u, 8, &w->resampler) != LNV_OK ||
        lnv_audio_resampler_create_(lnv_default_allocator(), 2u, 96000u, 48000u, 8, &w->half) != LNV_OK) {
        return false;
    }
    sd.source_spec = od.spec;
    sd.ring_capacity_frames = 4096u;
    for (i = 0u; i < 8u; ++i) {
        if (lnv_audio_stream_create(w->out, &sd, &w->streams[i]) != LNV_OK || lnv_audio_stream_play(w->out, w->streams[i]) != LNV_OK) return false;
    }
    return true;
}

int main(int argc, char **argv)
{
    static Work w;
    uint32_t ms = 200u;
    int i, first = 1;
    LnvFileSystem *here = NULL;
    double a, b;
    if (argc > 2 && strcmp(argv[1], "--ms") == 0) {
        ms = (uint32_t)strtoul(argv[2], NULL, 10);
        first = 3;
    }
    if (ms < 9u || ms > 10000u) ms = 200u;
    if (!setup(&w)) {
        fprintf(stderr, "bench-vector: could not set up\n");
        return 1;
    }
    printf("matrices use %s\n", lnv_math_simd_name_());
    a = median_ns(mat_mul, &w, ms);
    b = median_ns(mat_mul_scalar, &w, ms);
    printf("matrix x matrix     %8.2f ns, scalar %8.2f ns, %.2f times\n", a / 1008.0, b / 1008.0, b / a);
    a = median_ns(mat_transform, &w, ms);
    b = median_ns(mat_transform_scalar, &w, ms);
    printf("matrix x vector     %8.2f ns, scalar %8.2f ns, %.2f times\n", a / 1008.0, b / 1008.0, b / a);
    printf("resample 44.1 to 48 %8.2f us for 512 frames of stereo\n", median_ns(resample, &w, ms) / 1e3);
    printf("resample 96 to 48   %8.2f us for 512 frames of stereo\n", median_ns(resample_half, &w, ms) / 1e3);
    printf("mix 8 streams       %8.2f us for 512 frames of stereo\n", median_ns(mix, &w, ms) / 1e3);
    printf("premultiply         %8.2f us for 512 x 512\n", median_ns(premultiply, &w, ms) / 1e3);
    /* The pictures are in the folder that the program is started in. */
    if (lnv_dir_file_system_create(lnv_default_allocator(), ".", &here) != LNV_OK) return 1;
    for (i = first; i < argc; ++i) {
        void *data = NULL;
        size_t size = 0u;
        const char *name = strrchr(argv[i], '/');
        if (lnv_fs_read_all(here, argv[i], lnv_default_allocator(), 64u << 20, &data, &size) != LNV_OK) {
            fprintf(stderr, "bench-vector: cannot read \"%s\"\n", argv[i]);
            return 1;
        }
        w.file = data;
        w.file_size = size;
        printf("decode %-24s %8.3f ms\n", name != NULL ? name + 1 : argv[i], median_ns(decode, &w, ms) / 1e6);
        lnv_free(lnv_default_allocator(), data, size + 1u, 1u);
        a = provider_ms(w.ctx, here, argv[i], 0u);
        b = provider_ms(w.ctx, here, argv[i], 256u);
        printf("the same, in the provider   %8.3f ms, and made 256 large %8.3f ms\n", a, b);
    }
    return w.sink != w.sink ? 1 : 0;
}
