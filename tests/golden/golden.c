/*
 * Lunivect tests - Golden image comparison and minimal PNG I/O (see golden.h).
 * SPDX-License-Identifier: MIT
 */
#include "golden.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#  include <direct.h>
#  define GOLDEN_MKDIR(p) _mkdir(p)
#else
#  include <sys/stat.h>
#  define GOLDEN_MKDIR(p) mkdir((p), 0755)
#endif

#ifndef LNV_GOLDEN_REF_DIR
#  error "LNV_GOLDEN_REF_DIR must be defined by the build"
#endif
#ifndef LNV_GOLDEN_OUT_DIR
#  error "LNV_GOLDEN_OUT_DIR must be defined by the build"
#endif

/* The build bakes in the source tree's reference directory and <build>/golden-out. A run on
 * another machine (an Android device through tools/android/adb_run.py) overrides them with the
 * environment variables of the same names. */
static const char *golden_env_or(const char *name, const char *fallback)
{
    const char *v = getenv(name);
    return (v != NULL && v[0] != '\0') ? v : fallback;
}

static const char *golden_ref_dir(void) { return golden_env_or("LNV_GOLDEN_REF_DIR", LNV_GOLDEN_REF_DIR); }
static const char *golden_out_dir(void) { return golden_env_or("LNV_GOLDEN_OUT_DIR", LNV_GOLDEN_OUT_DIR); }

static bool golden_env_on(const char *name)
{
    const char *v = getenv(name);
    return v != NULL && v[0] == '1';
}

/* ---- checksums ---------------------------------------------------------------------------------- */

static uint32_t golden_crc32(uint32_t crc, const unsigned char *p, size_t n)
{
    static uint32_t table[256];
    static bool ready;
    size_t i;
    if (!ready) {
        uint32_t k, c;
        int j;
        for (k = 0; k < 256; ++k) {
            c = k;
            for (j = 0; j < 8; ++j) c = (c & 1u) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[k] = c;
        }
        ready = true;
    }
    crc = ~crc;
    for (i = 0; i < n; ++i) crc = table[(crc ^ p[i]) & 0xFFu] ^ (crc >> 8);
    return ~crc;
}

static uint32_t golden_adler32(const unsigned char *p, size_t n)
{
    uint32_t a = 1, b = 0;
    size_t i;
    for (i = 0; i < n; ++i) {
        a = (a + p[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16) | a;
}

static void put32(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v >> 24);
    p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);
    p[3] = (unsigned char)v;
}

static uint32_t get32(const unsigned char *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/* ---- PNG writer ------------------------------------------------------------------------------------ */

static bool golden_chunk(FILE *f, const char *type, const unsigned char *data, uint32_t len)
{
    unsigned char hdr[8], crc_be[4];
    uint32_t crc;
    put32(hdr, len);
    memcpy(hdr + 4, type, 4);
    crc = golden_crc32(0, hdr + 4, 4);
    crc = golden_crc32(crc, data, len);
    put32(crc_be, crc);
    return fwrite(hdr, 1, 8, f) == 8 && (len == 0 || fwrite(data, 1, len, f) == len) && fwrite(crc_be, 1, 4, f) == 4;
}

bool golden_png_write(const char *path, const unsigned char *rgba, uint32_t w, uint32_t h)
{
    static const unsigned char sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    unsigned char ihdr[13];
    size_t row = (size_t)w * 4u, raw_size = (row + 1u) * h, blocks, zsize, i, o = 0;
    unsigned char *raw, *z;
    FILE *f;
    bool ok;
    if (w == 0 || h == 0 || w > GOLDEN_MAX_SIDE || h > GOLDEN_MAX_SIDE) return false;
    raw = (unsigned char *)malloc(raw_size);
    blocks = (raw_size + 65534u) / 65535u;
    zsize = 2u + raw_size + blocks * 5u + 4u;
    z = (unsigned char *)malloc(zsize);
    if (raw == NULL || z == NULL) {
        free(raw);
        free(z);
        return false;
    }
    for (i = 0; i < h; ++i) {   /* filter type 0 (None) for every row */
        raw[i * (row + 1u)] = 0;
        memcpy(raw + i * (row + 1u) + 1u, rgba + i * row, row);
    }
    z[o++] = 0x78;   /* deflate, 32K window */
    z[o++] = 0x01;   /* no dictionary, fastest; (0x78 * 256 + 0x01) % 31 == 0 */
    for (i = 0; i < raw_size; i += 65535u) {
        size_t n = raw_size - i < 65535u ? raw_size - i : 65535u;
        z[o++] = (unsigned char)(i + n == raw_size ? 1u : 0u);   /* BFINAL, BTYPE = 00 (stored) */
        z[o++] = (unsigned char)(n & 0xFFu);
        z[o++] = (unsigned char)(n >> 8);
        z[o++] = (unsigned char)(~n & 0xFFu);
        z[o++] = (unsigned char)((~n >> 8) & 0xFFu);
        memcpy(z + o, raw + i, n);
        o += n;
    }
    put32(z + o, golden_adler32(raw, raw_size));
    o += 4;
    put32(ihdr, w);
    put32(ihdr + 4, h);
    ihdr[8] = 8;    /* bit depth */
    ihdr[9] = 6;    /* RGBA */
    ihdr[10] = 0;   /* deflate */
    ihdr[11] = 0;   /* adaptive filtering */
    ihdr[12] = 0;   /* no interlace */
    f = fopen(path, "wb");
    ok = f != NULL && fwrite(sig, 1, 8, f) == 8 && golden_chunk(f, "IHDR", ihdr, 13) &&
         golden_chunk(f, "IDAT", z, (uint32_t)o) && golden_chunk(f, "IEND", NULL, 0);
    if (f != NULL && fclose(f) != 0) ok = false;
    free(raw);
    free(z);
    return ok;
}

/* ---- PNG reader --------------------------------------------------------------------------------------- */

static bool golden_fail(char *err, size_t cap, const char *msg)
{
    if (err != NULL && cap != 0) (void)snprintf(err, cap, "%s", msg);
    return false;
}

static int golden_paeth(int a, int b, int c)
{
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
}

bool golden_png_read(const char *path, unsigned char **out_rgba, uint32_t *out_w, uint32_t *out_h, char *err, size_t err_cap)
{
    static const unsigned char sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    unsigned char *file = NULL, *idat = NULL, *raw = NULL, *rgba = NULL;
    size_t size = 0, pos = 8, idat_len = 0, raw_len = 0, zp = 2, row, y, x, need;
    uint32_t w = 0, h = 0;
    bool ok = false, ended = false, have_ihdr = false;
    long fsize;
    FILE *f = fopen(path, "rb");
    *out_rgba = NULL;
    *out_w = *out_h = 0;
    if (f == NULL) return golden_fail(err, err_cap, "cannot open file");
    fsize = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1L;
    if (fsize > 0 && fsize < (64L << 20) && fseek(f, 0, SEEK_SET) == 0) {
        size = (size_t)fsize;
        file = (unsigned char *)malloc(size);
        if (file != NULL && fread(file, 1, size, f) != size) {
            free(file);
            file = NULL;
        }
    }
    fclose(f);
    if (file == NULL) return golden_fail(err, err_cap, "cannot read file");
    idat = (unsigned char *)malloc(size);
    if (idat == NULL || size < 8 || memcmp(file, sig, 8) != 0) {
        golden_fail(err, err_cap, "not a PNG file");
        goto done;
    }
    while (!ended) {   /* chunks */
        uint32_t len;
        const unsigned char *type, *data;
        if (pos + 12 > size) { golden_fail(err, err_cap, "truncated PNG"); goto done; }
        len = get32(file + pos);
        type = file + pos + 4;
        data = file + pos + 8;
        if (len > size - pos - 12) { golden_fail(err, err_cap, "truncated PNG chunk"); goto done; }
        if (golden_crc32(0, type, (size_t)len + 4u) != get32(data + len)) { golden_fail(err, err_cap, "PNG chunk CRC mismatch"); goto done; }
        if (memcmp(type, "IHDR", 4) == 0 && len == 13) {
            w = get32(data);
            h = get32(data + 4);
            if (data[8] != 8 || data[9] != 6 || data[10] != 0 || data[11] != 0 || data[12] != 0 || w == 0 || h == 0 ||
                w > GOLDEN_MAX_SIDE || h > GOLDEN_MAX_SIDE) {
                golden_fail(err, err_cap, "only 8-bit RGBA, non-interlaced PNG is supported");
                goto done;
            }
            have_ihdr = true;
        } else if (memcmp(type, "IDAT", 4) == 0) {
            memcpy(idat + idat_len, data, len);
            idat_len += len;
        } else if (memcmp(type, "IEND", 4) == 0) {
            ended = true;
        }
        pos += (size_t)len + 12u;
    }
    if (!have_ihdr || idat_len < 6) { golden_fail(err, err_cap, "PNG without IHDR or image data"); goto done; }
    if ((idat[0] & 0x0Fu) != 8u || ((unsigned)idat[0] * 256u + idat[1]) % 31u != 0 || (idat[1] & 0x20u)) {
        golden_fail(err, err_cap, "bad zlib header");
        goto done;
    }
    row = (size_t)w * 4u;
    need = (row + 1u) * h;
    raw = (unsigned char *)malloc(need);
    if (raw == NULL) { golden_fail(err, err_cap, "out of memory"); goto done; }
    for (;;) {   /* stored deflate blocks only */
        unsigned hdr;
        size_t n;
        if (zp + 5 > idat_len) { golden_fail(err, err_cap, "truncated deflate stream"); goto done; }
        hdr = idat[zp];
        if (((hdr >> 1) & 3u) != 0) {
            golden_fail(err, err_cap, "compressed PNG: references must be written by the Golden tool (LNV_GOLDEN_UPDATE=1)");
            goto done;
        }
        n = (size_t)idat[zp + 1] | ((size_t)idat[zp + 2] << 8);
        if ((n ^ 0xFFFFu) != ((size_t)idat[zp + 3] | ((size_t)idat[zp + 4] << 8)) || zp + 5 + n > idat_len || raw_len + n > need) {
            golden_fail(err, err_cap, "corrupt stored block");
            goto done;
        }
        memcpy(raw + raw_len, idat + zp + 5, n);
        raw_len += n;
        zp += 5 + n;
        if (hdr & 1u) break;
    }
    if (raw_len != need || zp + 4 > idat_len || get32(idat + zp) != golden_adler32(raw, raw_len)) {
        golden_fail(err, err_cap, "image data size or Adler-32 mismatch");
        goto done;
    }
    rgba = (unsigned char *)malloc(row * h);
    if (rgba == NULL) { golden_fail(err, err_cap, "out of memory"); goto done; }
    for (y = 0; y < h; ++y) {   /* undo the per-row filters (all five, for robustness) */
        const unsigned char *src = raw + y * (row + 1u) + 1u;
        unsigned char *dst = rgba + y * row;
        const unsigned char *up = y > 0 ? rgba + (y - 1u) * row : NULL;
        unsigned filter = raw[y * (row + 1u)];
        for (x = 0; x < row; ++x) {
            int a = x >= 4 ? dst[x - 4] : 0, b = up != NULL ? up[x] : 0, c = (x >= 4 && up != NULL) ? up[x - 4] : 0, v;
            switch (filter) {
            case 0: v = src[x]; break;
            case 1: v = src[x] + a; break;
            case 2: v = src[x] + b; break;
            case 3: v = src[x] + (a + b) / 2; break;
            case 4: v = src[x] + golden_paeth(a, b, c); break;
            default: golden_fail(err, err_cap, "unknown PNG filter"); goto done;
            }
            dst[x] = (unsigned char)(v & 0xFF);
        }
    }
    *out_rgba = rgba;
    rgba = NULL;
    *out_w = w;
    *out_h = h;
    ok = true;
done:
    free(file);
    free(idat);
    free(raw);
    free(rgba);
    return ok;
}

/* ---- comparison ----------------------------------------------------------------------------------------- */

bool golden_wide_on(void) { return golden_env_on("LNV_GOLDEN_WIDE"); }
bool golden_kept_on(void) { return golden_env_on("LNV_GOLDEN_KEPT"); }

/*
 * Scenes where the target of eight bits is the less exact one, by more than the usual share. It rounds after every pass, and these filters
 * multiply that rounding: the relief of `convolve` by up to 9 (the sum of the absolute weights of its kernel), `sharpen` and `bevel` by
 * less; an outline finds its edge by comparing a rounded alpha with a limit. Half floats have nothing to multiply.
 */
static const struct {
    const char *name;
    double ratio;
} golden_wide_ratio[] = {
    {"r2d_effects_100", 0.016},
    {"ui_effects_light_100", 0.0015},
};

static uint32_t golden_allowed(const char *name, uint32_t w, uint32_t h)
{
    double ratio = GOLDEN_MAX_RATIO;
    size_t i;
    if (golden_wide_on()) {
        for (i = 0; i < sizeof(golden_wide_ratio) / sizeof(golden_wide_ratio[0]); ++i) {
            if (strcmp(golden_wide_ratio[i].name, name) == 0) ratio = golden_wide_ratio[i].ratio;
        }
    }
    return (uint32_t)((double)w * (double)h * ratio);
}

GoldenStats golden_compare(const unsigned char *a, const unsigned char *b, uint32_t w, uint32_t h)
{
    GoldenStats s;
    size_t i, n = (size_t)w * h;
    memset(&s, 0, sizeof(s));
    for (i = 0; i < n; ++i) {
        uint32_t worst = 0;
        int c;
        for (c = 0; c < 4; ++c) {
            int d = (int)a[i * 4u + (size_t)c] - (int)b[i * 4u + (size_t)c];
            uint32_t ad = (uint32_t)(d < 0 ? -d : d);
            if (ad > worst) worst = ad;
        }
        if (worst > s.max_delta) s.max_delta = worst;
        if (worst > GOLDEN_TOLERANCE) s.differing++;
    }
    s.allowed = (uint32_t)((double)n * GOLDEN_MAX_RATIO);
    return s;
}

void golden_diff_image(const unsigned char *actual, const unsigned char *ref, uint32_t w, uint32_t h, unsigned char *out)
{
    size_t i, n = (size_t)w * h;
    for (i = 0; i < n; ++i) {
        const unsigned char *pa = actual + i * 4u, *pr = ref + i * 4u;
        unsigned char *po = out + i * 4u;
        int c, worst = 0;
        for (c = 0; c < 4; ++c) {
            int d = pa[c] - pr[c];
            if (d < 0) d = -d;
            if (d > worst) worst = d;
        }
        if (worst > (int)GOLDEN_TOLERANCE) {
            po[0] = 255;
            po[1] = 0;
            po[2] = 0;
        } else {
            unsigned char g = (unsigned char)((pr[0] + pr[1] + pr[2]) / 9);
            po[0] = po[1] = po[2] = g;
        }
        po[3] = 255;
    }
}

void golden_prepare_out_dir(const char *subdir)
{
    char path[1024];
    (void)GOLDEN_MKDIR(golden_out_dir());
    (void)snprintf(path, sizeof(path), "%s/%s", golden_out_dir(), subdir);
    (void)GOLDEN_MKDIR(path);
}

bool golden_out_path(char *buf, size_t cap, const char *relative)
{
    int n = snprintf(buf, cap, "%s/%s", golden_out_dir(), relative);
    return n > 0 && (size_t)n < cap;
}

bool golden_check(const char *backend, const char *name, const unsigned char *rgba, uint32_t w, uint32_t h, char *msg,
                  size_t msg_cap)
{
    char ref_path[1024], out_path[1024], err[256], sub[64];
    unsigned char *ref = NULL, *diff;
    uint32_t rw = 0, rh = 0;
    GoldenStats s;
    (void)snprintf(ref_path, sizeof(ref_path), "%s/%s/%s.png", golden_ref_dir(), backend, name);
    (void)snprintf(sub, sizeof(sub), "%s%s", backend, golden_wide_on() ? "-wide" : golden_kept_on() ? "-kept" : "");
    if (golden_env_on("LNV_GOLDEN_UPDATE") && !golden_wide_on() && !golden_kept_on()) {
        if (!golden_png_write(ref_path, rgba, w, h)) {
            (void)snprintf(msg, msg_cap, "cannot write reference %s", ref_path);
            return false;
        }
        printf("  golden: updated %s (review it before committing)\n", ref_path);
        return true;
    }
    (void)snprintf(out_path, sizeof(out_path), "%s/%s/%s-actual.png", golden_out_dir(), sub, name);
    if (!golden_png_read(ref_path, &ref, &rw, &rh, err, sizeof(err))) {
        golden_prepare_out_dir(sub);
        (void)golden_png_write(out_path, rgba, w, h);
        (void)snprintf(msg, msg_cap, "reference %s: %s (run with LNV_GOLDEN_UPDATE=1 to create it; output in %s)", ref_path, err,
                       out_path);
        return false;
    }
    if (rw != w || rh != h) {
        free(ref);
        (void)snprintf(msg, msg_cap, "reference is %ux%u, rendering is %ux%u", (unsigned)rw, (unsigned)rh, (unsigned)w, (unsigned)h);
        return false;
    }
    s = golden_compare(rgba, ref, w, h);
    s.allowed = golden_allowed(name, w, h);
    /* One line per scene, so a log shows how close a run came, not only that it passed. */
    printf("  golden %s/%s: %u pixels differ by more than %u/255 (allowed %u), largest difference %u/255\n", backend, name,
           (unsigned)s.differing, (unsigned)GOLDEN_TOLERANCE, (unsigned)s.allowed, (unsigned)s.max_delta);
    if (s.differing <= s.allowed) {
        free(ref);
        /* LNV_GOLDEN_KEEP=1 writes every rendering, e.g. to inspect a device run. */
        if (golden_env_on("LNV_GOLDEN_KEEP")) {
            golden_prepare_out_dir(sub);
            if (!golden_png_write(out_path, rgba, w, h)) {
                (void)snprintf(msg, msg_cap, "cannot write %s", out_path);
                return false;
            }
        }
        return true;
    }
    golden_prepare_out_dir(sub);
    diff = (unsigned char *)malloc((size_t)w * h * 4u);
    (void)golden_png_write(out_path, rgba, w, h);
    if (diff != NULL) {
        golden_diff_image(rgba, ref, w, h, diff);
        (void)snprintf(out_path, sizeof(out_path), "%s/%s/%s-diff.png", golden_out_dir(), sub, name);
        (void)golden_png_write(out_path, diff, w, h);
        free(diff);
    }
    free(ref);
    (void)snprintf(msg, msg_cap, "%u pixels differ by more than %u/255 (allowed %u, largest difference %u); see %s/%s/",
                   (unsigned)s.differing, (unsigned)GOLDEN_TOLERANCE, (unsigned)s.allowed, (unsigned)s.max_delta,
                   golden_out_dir(), sub);
    return false;
}
