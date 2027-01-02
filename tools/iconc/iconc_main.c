/*
 * iconc - Makes the icons of a program out of one picture (docs/adr/0024-what-1.0-promises.md, section 5).
 * SPDX-License-Identifier: MIT
 *
 * lnv_add_app (cmake/LunivectApp.cmake) calls it while a program is built. By hand: iconc --help.
 */
#include "iconc.h"

#include "lunivect/core/files.h"
#include "lunivect/core/fs.h"
#include "lunivect/ext/svg.h"
#include "lunivect/image.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#endif

#define IC_LEAST 1024u             /* pixels of a picture that is not drawn for every size */
#define IC_MOST 2048u              /* of an icon */
#define IC_KEPT 24u
#define IC_ANDROID_MARGIN 20u

enum { IC_FINE = 0, IC_BAD_PICTURE = 1, IC_USAGE = 2 };

typedef struct IcKept {
    uint32_t size, margin;
    unsigned char *rgba;
} IcKept;

typedef struct IcRun {
    LnvContext *ctx;
    const char *path;
    uint8_t *drawing;              /* of an .svg file */
    size_t drawing_size;
    float *square;                 /* of a .png file: premultiplied, `side` pixels each way */
    uint32_t side;
    uint32_t margin;               /* percent that stay empty on each side, for what is written next */
    bool opaque;
    unsigned char back[3];
    IcKept kept[IC_KEPT];
    uint32_t kept_count;
} IcRun;

/* ==== The picture ============================================================================= */

/* Each pixel is the average of what it covers in the large one. */
static void ic_smaller(const IcRun *run, uint32_t size, unsigned char *out)
{
    const double step = (double)run->side / size;
    uint32_t x, y, k;
    for (y = 0u; y < size; ++y) {
        const double top = y * step, bottom = top + step;
        for (x = 0u; x < size; ++x) {
            const double left = x * step, right = left + step;
            double sum[4] = {0.0, 0.0, 0.0, 0.0}, all = 0.0;
            uint32_t sx, sy;
            for (sy = (uint32_t)top; sy < run->side && sy < bottom; ++sy) {
                const double h = (sy + 1.0 < bottom ? sy + 1.0 : bottom) - (sy > top ? sy : top);
                for (sx = (uint32_t)left; sx < run->side && sx < right; ++sx) {
                    const double a = h * ((sx + 1.0 < right ? sx + 1.0 : right) - (sx > left ? sx : left));
                    const float *p = run->square + ((size_t)sy * run->side + sx) * 4u;
                    for (k = 0u; k < 4u; ++k) sum[k] += a * (double)p[k];
                    all += a;
                }
            }
            for (k = 0u; k < 4u; ++k) {
                const double v = k < 3u ? (sum[3] > 0.0 ? sum[k] / sum[3] : 0.0) : sum[3] / all;
                out[((size_t)y * size + x) * 4u + k] = (unsigned char)(v * 255.0 + 0.5);
            }
        }
    }
}

/* IcPicture: each size is drawn once. */
static const unsigned char *ic_picture(void *user, uint32_t size)
{
    IcRun *run = (IcRun *)user;
    const uint32_t empty = (size * run->margin + 50u) / 100u, inner = size - 2u * empty;
    unsigned char *rgba, *small;
    uint32_t i;
    for (i = 0u; i < run->kept_count; ++i) {
        if (run->kept[i].size == size && run->kept[i].margin == run->margin) return run->kept[i].rgba;
    }
    rgba = (unsigned char *)calloc((size_t)size * size, 4u);
    small = (unsigned char *)malloc((size_t)inner * inner * 4u);
    if (rgba == NULL || small == NULL || run->kept_count == IC_KEPT || (run->drawing != NULL && !iconc_draw(run->drawing, inner, small))) {
        free(rgba);
        free(small);
        return NULL;
    }
    if (run->drawing == NULL) ic_smaller(run, inner, small);
    for (i = 0u; i < inner; ++i) memcpy(rgba + ((size_t)(empty + i) * size + empty) * 4u, small + (size_t)i * inner * 4u, (size_t)inner * 4u);
    free(small);
    run->kept[run->kept_count].size = size;
    run->kept[run->kept_count].margin = run->margin;
    run->kept[run->kept_count++].rgba = rgba;
    return rgba;
}

static int ic_read_svg(IcRun *run, const void *data, size_t size, bool allow)
{
    LnvSvgDesc desc = lnv_svg_desc_default();
    LnvSvgReport report = lnv_svg_report_init();
    LnvResult r;
    desc.data = data;
    desc.data_size = size;
    r = lnv_svg_compile(run->ctx, &desc, &run->drawing, &run->drawing_size, &report);
    if (r != LNV_OK || (report.left_out != 0u && !allow)) {
        fprintf(stderr, "%s:%u:%u: %s: %s\n", run->path, (unsigned)report.line, (unsigned)report.column, r != LNV_OK ? "error" : "not drawn",
                report.message[0] != '\0' ? report.message : lnv_result_name(r));
        if (r == LNV_OK) fprintf(stderr, "iconc: the icon would not be whole; --allow makes it without that\n");
        return IC_BAD_PICTURE;
    }
    return IC_FINE;
}

static int ic_read_image(IcRun *run, const void *data, size_t size)
{
    LnvImageDecodeDesc desc = lnv_image_decode_desc_default();
    LnvImage image;
    LnvResult r;
    uint32_t side, x, y, k;
    desc.color = lnv_image_color_srgb();
    r = lnv_image_decode(run->ctx, data, size, &desc, &image);
    if (r != LNV_OK) {
        fprintf(stderr, "iconc: %s: neither an .svg nor a .png file that can be read (%s)\n", run->path, lnv_result_name(r));
        return IC_BAD_PICTURE;
    }
    side = image.width > image.height ? image.width : image.height;
    if (side < IC_LEAST || side > 16384u) {
        fprintf(stderr, "iconc: %s has %u x %u pixels; a picture for an icon needs %u to 16384, or take an .svg file\n", run->path, (unsigned)image.width,
                (unsigned)image.height, IC_LEAST);
        lnv_image_free(&image);
        return IC_BAD_PICTURE;
    }
    run->side = side;
    run->square = (float *)calloc((size_t)side * side, 4u * sizeof(float));
    if (run->square != NULL) {
        for (y = 0u; y < image.height; ++y) {
            float *to = run->square + ((size_t)(y + (side - image.height) / 2u) * side + (side - image.width) / 2u) * 4u;
            const uint8_t *from = image.pixels + (size_t)y * image.stride;
            for (x = 0u; x < image.width; ++x, to += 4, from += 4) {
                const float a = (float)from[3] / 255.0f;
                for (k = 0u; k < 3u; ++k) to[k] = (float)from[k] / 255.0f * a;
                to[3] = a;
            }
        }
    }
    lnv_image_free(&image);
    if (run->square == NULL) {
        fprintf(stderr, "iconc: %s: there is not enough memory\n", run->path);
        return IC_BAD_PICTURE;
    }
    return IC_FINE;
}

static int ic_read(IcRun *run, bool allow)
{
    void *data = NULL;
    size_t size = 0u;
    int code;
    const LnvResult r = lnv_fs_read_all(lnv_native_file_system(), run->path, NULL, (size_t)256u << 20, &data, &size);
    if (r != LNV_OK) {
        fprintf(stderr, "iconc: %s cannot be read: %s\n", run->path, lnv_result_name(r));
        return IC_BAD_PICTURE;
    }
    code = lnv_svg_detect(data, size) ? ic_read_svg(run, data, size, allow) : ic_read_image(run, data, size);
    lnv_free(lnv_default_allocator(), data, size + 1u, 1u);
    return code;
}

/* ==== What is written ========================================================================= */

/* With the color behind it, where the picture can be seen through. */
static bool ic_png(IcRun *run, IcBytes *b, uint32_t size)
{
    const unsigned char *rgba = ic_picture(run, size);
    unsigned char *flat;
    size_t i;
    uint32_t k;
    if (rgba == NULL || !run->opaque) {
        if (rgba != NULL) iconc_png(b, rgba, size, false);
        return rgba != NULL;
    }
    flat = (unsigned char *)malloc((size_t)size * size * 4u);
    if (flat == NULL) return false;
    for (i = 0u; i < (size_t)size * size; ++i) {
        const uint32_t a = rgba[i * 4u + 3u];
        for (k = 0u; k < 3u; ++k) flat[i * 4u + k] = (unsigned char)((rgba[i * 4u + k] * a + run->back[k] * (255u - a) + 127u) / 255u);
        flat[i * 4u + 3u] = 255u;
    }
    iconc_png(b, flat, size, true);
    free(flat);
    return true;
}

static int ic_too_long(const char *path)
{
    fprintf(stderr, "iconc: %s: the name is too long\n", path);
    return IC_BAD_PICTURE;
}

static int ic_write(const char *path, const IcBytes *b)
{
    char folder[1024];
    size_t n = strlen(path);
    LnvResult r = LNV_OK;
    if (b->failed) {
        fprintf(stderr, "iconc: %s: there is not enough memory\n", path);
        return IC_BAD_PICTURE;
    }
    while (n > 0u && path[n - 1u] != '/' && path[n - 1u] != '\\') --n;
    if (n > 1u && n <= sizeof(folder)) {
        memcpy(folder, path, n - 1u);
        folder[n - 1u] = '\0';
        r = lnv_fs_make_dir(folder, LNV_FS_PARENTS);
    }
    if (r == LNV_OK) r = lnv_fs_write_all(path, b->data, b->count, LNV_FS_REPLACE);
    if (r != LNV_OK) {
        fprintf(stderr, "iconc: %s cannot be written: %s\n", path, lnv_result_name(r));
        return IC_BAD_PICTURE;
    }
    return IC_FINE;
}

static int ic_write_text(const char *folder, const char *name, const char *text)
{
    char path[1024];
    IcBytes b;
    int code;
    const int n = snprintf(path, sizeof(path), "%s/%s", folder, name);
    if (n < 0 || n >= (int)sizeof(path)) return ic_too_long(folder);
    memset(&b, 0, sizeof(b));
    iconc_put(&b, text, strlen(text));
    code = ic_write(path, &b);
    iconc_bytes_free(&b);
    return code;
}

/* An icon that the launcher cuts into its own shape: the picture on a color, in pictures for five kinds of screens. Of 108 units in each
 * direction, 66 in the middle are seen everywhere. Android 8 is the oldest one that Lunivect runs on, and knows nothing older than this. */
static int ic_android(IcRun *run, const char *folder)
{
    static const struct { const char *name; uint16_t size; } k_screens[] = {{"mdpi", 108u}, {"hdpi", 162u}, {"xhdpi", 216u}, {"xxhdpi", 324u}, {"xxxhdpi", 432u}};
    const uint32_t margin = run->margin;
    char text[512];
    uint32_t i;
    int code = IC_FINE;
    if (run->margin < IC_ANDROID_MARGIN) run->margin = IC_ANDROID_MARGIN;
    for (i = 0u; i < LNV_ARRAY_COUNT(k_screens) && code == IC_FINE; ++i) {
        char path[1024];
        IcBytes b;
        const unsigned char *rgba = ic_picture(run, k_screens[i].size);
        const int n = snprintf(path, sizeof(path), "%s/mipmap-%s/ic_launcher_foreground.png", folder, k_screens[i].name);
        if (n < 0 || n >= (int)sizeof(path)) return ic_too_long(folder);
        memset(&b, 0, sizeof(b));
        if (rgba != NULL) iconc_png(&b, rgba, k_screens[i].size, false);
        else b.failed = true;
        code = ic_write(path, &b);
        iconc_bytes_free(&b);
    }
    run->margin = margin;
    if (code == IC_FINE) {
        code = ic_write_text(folder, "mipmap-anydpi-v26/ic_launcher.xml",
                             "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
                             "<!-- Made by iconc, together with values/ic_launcher_background.xml and the ic_launcher_foreground.png files. -->\n"
                             "<adaptive-icon xmlns:android=\"http://schemas.android.com/apk/res/android\">\n"
                             "    <background android:drawable=\"@color/ic_launcher_background\" />\n"
                             "    <foreground android:drawable=\"@mipmap/ic_launcher_foreground\" />\n"
                             "</adaptive-icon>\n");
    }
    (void)snprintf(text, sizeof(text), "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<resources>\n    <color name=\"ic_launcher_background\">#%02x%02x%02x</color>\n</resources>\n",
                   run->back[0], run->back[1], run->back[2]);
    if (code == IC_FINE) code = ic_write_text(folder, "values/ic_launcher_background.xml", text);
    return code;
}

/* A number with nothing else, up to `most`. */
static bool ic_number(const char *text, uint32_t most, uint32_t *out)
{
    uint32_t v = 0u;
    const char *p;
    for (p = text; *p >= '0' && *p <= '9' && v <= most; ++p) v = v * 10u + (uint32_t)(*p - '0');
    *out = v;
    return p != text && *p == '\0' && v <= most;
}

static bool ic_color(const char *text, unsigned char out[3])
{
    uint32_t v = 0u, i;
    if (*text == '#') ++text;
    for (i = 0u; i < 6u; ++i) {
        const char c = text[i];
        const int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (digit < 0) return false;
        v = v << 4 | (uint32_t)digit;
    }
    out[0] = (unsigned char)(v >> 16);
    out[1] = (unsigned char)(v >> 8);
    out[2] = (unsigned char)v;
    return text[6] == '\0';
}

static int ic_usage(FILE *to)
{
    fprintf(to, "iconc makes the icons of a program out of one picture (Lunivect %d.%d.%d)\n\n"
                "  iconc PICTURE [--ico app.ico] [--icns app.icns] [--android res] [--png PIXELS app.png]... [--margin PERCENT] [--opaque COLOR]\n\n"
                "  PICTURE            an .svg file, or a .png file with at least %u pixels; one that is not a square stands in the middle\n"
                "  --ico FILE         for Windows: 16 20 24 32 40 48 64 256 pixels\n"
                "  --icns FILE        for macOS: 16 to 1024 pixels\n"
                "  --android FOLDER   for the folder res of an Android project: the icon is @mipmap/ic_launcher then, on the color of --opaque\n"
                "  --png PIXELS FILE  one size, as Linux and iOS take it\n"
                "  --margin PERCENT   for the files after it: so much stays empty on each side (0 to 45)\n"
                "  --opaque COLOR     for the .png files after it: #rrggbb behind the picture, and nothing to see through\n"
                "  --allow            an .svg file may have something in it that is not drawn, text for example\n\n"
                "Folders are made where they are missing. It returns 0, or 1 if the picture cannot be used or a file not be written, or 2 if\n"
                "it was called in a wrong way.\n",
            LNV_VERSION_MAJOR, LNV_VERSION_MINOR, LNV_VERSION_PATCH, IC_LEAST);
    return to == stdout ? IC_FINE : IC_USAGE;
}

/* First only whether it can be understood, then (`write`) what it says. */
static int ic_options(IcRun *run, int argc, char **argv, bool write, bool *out_allow)
{
    int i, code = IC_FINE, files = 0;
    run->margin = 0u;
    run->opaque = false;
    memset(run->back, 0xFF, sizeof(run->back));
    for (i = 2; i < argc && code == IC_FINE; ++i) {
        const char *a = argv[i];
        const bool android = strcmp(a, "--android") == 0, ico = strcmp(a, "--ico") == 0, icns = strcmp(a, "--icns") == 0, png = strcmp(a, "--png") == 0;
        const int values = android || ico || icns || strcmp(a, "--margin") == 0 || strcmp(a, "--opaque") == 0 ? 1 : png ? 2 : 0;
        uint32_t size = 0u;
        IcBytes b;
        if (strcmp(a, "--allow") == 0) {
            *out_allow = true;
            continue;
        }
        if (values == 0 || i + values >= argc) {
            fprintf(stderr, "iconc: %s %s\n", values == 0 ? "there is no option" : "something is missing after", a);
            return IC_USAGE;
        }
        i += values;
        if (strcmp(a, "--margin") == 0) {
            if (!ic_number(argv[i], 45u, &run->margin)) {
                fprintf(stderr, "iconc: --margin %s: a number from 0 to 45\n", argv[i]);
                return IC_USAGE;
            }
            continue;
        }
        if (strcmp(a, "--opaque") == 0) {
            run->opaque = true;
            if (!ic_color(argv[i], run->back)) {
                fprintf(stderr, "iconc: --opaque %s: a color like #ffffff\n", argv[i]);
                return IC_USAGE;
            }
            continue;
        }
        if (png && (!ic_number(argv[i - 1], IC_MOST, &size) || size == 0u)) {
            fprintf(stderr, "iconc: --png %s: how many pixels, 1 to %u\n", argv[i - 1], IC_MOST);
            return IC_USAGE;
        }
        files++;
        if (!write) continue;
        if (android) {
            code = ic_android(run, argv[i]);
            continue;
        }
        memset(&b, 0, sizeof(b));
        if (ico) iconc_ico(&b, ic_picture, run);
        else if (icns) iconc_icns(&b, ic_picture, run);
        else if (!ic_png(run, &b, size)) b.failed = true;
        code = ic_write(argv[i], &b);
        iconc_bytes_free(&b);
    }
    if (files == 0) {
        fprintf(stderr, "iconc: which files? --ico, --icns, --android or --png\n");
        return IC_USAGE;
    }
    return code;
}

static int ic_run(IcRun *run, int argc, char **argv)
{
    const char *first = argc > 1 ? argv[1] : "";
    bool allow = false;
    int code;
    if (strcmp(first, "--help") == 0 || strcmp(first, "-h") == 0) return ic_usage(stdout);
    if (strcmp(first, "--version") == 0) {
        printf("iconc %d.%d.%d\n", LNV_VERSION_MAJOR, LNV_VERSION_MINOR, LNV_VERSION_PATCH);
        return IC_FINE;
    }
    if (first[0] == '\0' || first[0] == '-') return ic_usage(stderr);
    run->path = first;
    code = ic_options(run, argc, argv, false, &allow);
    if (code == IC_FINE) code = ic_read(run, allow);
    if (code == IC_FINE) code = ic_options(run, argc, argv, true, &allow);
    return code;
}

/* Errors are said once, with the name of the file. */
static void ic_quiet(void *user, const LnvLogRecord *record)
{
    LNV_UNUSED(user);
    LNV_UNUSED(record);
}

static int ic_main(int argc, char **argv)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvLogSink quiet = lnv_log_sink_init();
    IcRun run;
    uint32_t i;
    int code;
    memset(&run, 0, sizeof(run));
    quiet.write = ic_quiet;
    cd.log = &quiet;
    if (lnv_context_create(&cd, &run.ctx) != LNV_OK) return IC_USAGE;
    code = ic_run(&run, argc, argv);
    if (run.drawing != NULL) lnv_free(lnv_context_allocator(run.ctx), run.drawing, run.drawing_size, 4u);
    for (i = 0u; i < run.kept_count; ++i) free(run.kept[i].rgba);
    free(run.square);
    lnv_context_destroy(run.ctx);
    return code;
}

#if defined(_WIN32)
/* A folder may have a name that the code page of this computer has no letters for. */
int main(void)
{
    int argc = 0, i, code = IC_USAGE;
    wchar_t **wide = CommandLineToArgvW(GetCommandLineW(), &argc);
    char **argv = wide != NULL ? (char **)calloc((size_t)argc + 1u, sizeof(char *)) : NULL;
    if (argv != NULL) {
        for (i = 0; i < argc; ++i) {
            const int n = WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, NULL, 0, NULL, NULL);
            argv[i] = n > 0 ? (char *)malloc((size_t)n) : NULL;
            if (argv[i] == NULL || WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, argv[i], n, NULL, NULL) != n) break;
        }
        if (i == argc) code = ic_main(argc, argv);
        for (i = 0; i < argc; ++i) free(argv[i]);
        free(argv);
    }
    if (wide != NULL) (void)LocalFree(wide);
    return code;
}
#else
int main(int argc, char **argv) { return ic_main(argc, argv); }
#endif
