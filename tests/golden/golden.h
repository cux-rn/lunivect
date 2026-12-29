/*
 * Lunivect tests - Golden image comparison (task T1-GPU-05).
 * SPDX-License-Identifier: MIT
 *
 * Rule (docs/architecture/11-cross-platform.md §6): a pixel differs when any channel differs by
 * more than 2/255; a scene passes when at most 0.1% of its pixels differ.
 * References are PNG files under tests/golden/ref/<backend>/. They are written uncompressed by
 * this code (stored deflate blocks), and the reader accepts only that: re-saving a reference
 * with an image editor that compresses it makes the test fail with a clear message.
 */
#ifndef LUNIVECT_TESTS_GOLDEN_H
#define LUNIVECT_TESTS_GOLDEN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define GOLDEN_TOLERANCE 2u          /* per channel, out of 255 */
#define GOLDEN_MAX_RATIO 0.001       /* share of pixels allowed to differ */
#define GOLDEN_MAX_SIDE 4096u

typedef struct GoldenStats {
    uint32_t differing;   /* pixels with a channel difference above the tolerance */
    uint32_t max_delta;   /* largest channel difference */
    uint32_t allowed;     /* differing pixels allowed */
} GoldenStats;

/* PNG (8-bit RGBA, non-interlaced). Writer: stored deflate blocks. Reader: stored blocks only. */
bool golden_png_write(const char *path, const unsigned char *rgba, uint32_t w, uint32_t h);
/* On success *out_rgba is malloc'ed (free it). `err` receives a reason on failure. */
bool golden_png_read(const char *path, unsigned char **out_rgba, uint32_t *out_w, uint32_t *out_h, char *err, size_t err_cap);

/* LNV_GOLDEN_WIDE=1, see golden_wide.h. Output goes to <backend>-wide then. */
bool golden_wide_on(void);
/* LNV_GOLDEN_KEPT=1, see golden_wide.h. Output goes to <backend>-kept then. */
bool golden_kept_on(void);

GoldenStats golden_compare(const unsigned char *a, const unsigned char *b, uint32_t w, uint32_t h);
/* Differing pixels red, others the reference dimmed to a third (opaque). */
void golden_diff_image(const unsigned char *actual, const unsigned char *ref, uint32_t w, uint32_t h, unsigned char *out);

/*
 * Directories: the build defines the references (tests/golden/ref) and the output directory
 * (<build>/golden-out). The environment variables LNV_GOLDEN_REF_DIR and LNV_GOLDEN_OUT_DIR
 * override them, e.g. on an Android device (tools/android/adb_run.py sets both).
 */
/* Create <out>/<subdir>/ (and <out>) if needed. */
void golden_prepare_out_dir(const char *subdir);
/* <out>/<relative> into `buf`; false if it does not fit. */
bool golden_out_path(char *buf, size_t cap, const char *relative);

/*
 * Compare `rgba` with <ref>/<backend>/<name>.png and print one line with the difference.
 * With LNV_GOLDEN_UPDATE=1 the reference is (re)written instead and the check passes.
 * On mismatch <out>/<backend>/<name>-actual.png and -diff.png are written; with LNV_GOLDEN_KEEP=1
 * the -actual.png is written for a match too.
 * @return true if it matches (or was updated); otherwise false with an explanation in `msg`.
 */
bool golden_check(const char *backend, const char *name, const unsigned char *rgba, uint32_t w, uint32_t h, char *msg,
                  size_t msg_cap);

#endif
