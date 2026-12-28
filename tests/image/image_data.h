/*
 * Lunivect Image tests - reads the files in tests/image/data.
 * SPDX-License-Identifier: MIT
 *
 * The folder is known when the tests are built. The names in the lists of references (refs*.txt) are only looked up here, never made
 * into a path.
 */
#ifndef LNV_TEST_IMAGE_DATA_H
#define LNV_TEST_IMAGE_DATA_H

#include "lnv_test.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct LnvImageTestFile_ {
    const char *name;
    const char *path;
} LnvImageTestFile_;

#define LNV_IMAGE_TEST_FILE_(name) {name, LNV_IMAGE_TEST_DATA_DIR "/" name}

/* The contents in memory of their own, for free(). NULL: the test has failed. */
static unsigned char *lnv_image_test_data_(const char *name, size_t *len)
{
    static const LnvImageTestFile_ files[] = {
        LNV_IMAGE_TEST_FILE_("anim_apng_4billion.png"),
        LNV_IMAGE_TEST_FILE_("anim_apng_corrupt_f2.png"),
        LNV_IMAGE_TEST_FILE_("anim_apng_forever.png"),
        LNV_IMAGE_TEST_FILE_("anim_apng_forever_f0.rgba"),
        LNV_IMAGE_TEST_FILE_("anim_apng_forever_f1.rgba"),
        LNV_IMAGE_TEST_FILE_("anim_apng_ops.png"),
        LNV_IMAGE_TEST_FILE_("anim_apng_ops_f0.rgba"),
        LNV_IMAGE_TEST_FILE_("anim_apng_ops_f1.rgba"),
        LNV_IMAGE_TEST_FILE_("anim_apng_ops_f2.rgba"),
        LNV_IMAGE_TEST_FILE_("anim_apng_ops_f3.rgba"),
        LNV_IMAGE_TEST_FILE_("anim_gif_corrupt_f2.gif"),
        LNV_IMAGE_TEST_FILE_("anim_gif_disposals.gif"),
        LNV_IMAGE_TEST_FILE_("anim_gif_forever.gif"),
        LNV_IMAGE_TEST_FILE_("anim_gif_once.gif"),
        LNV_IMAGE_TEST_FILE_("anim_webp_corrupt_f2.webp"),
        LNV_IMAGE_TEST_FILE_("anim_webp_lossy_alpha.webp"),
        LNV_IMAGE_TEST_FILE_("anim_webp_lossy_alpha_f0.rgba"),
        LNV_IMAGE_TEST_FILE_("anim_webp_lossy_alpha_f1.rgba"),
        LNV_IMAGE_TEST_FILE_("anim_webp_oob_frame.webp"),
        LNV_IMAGE_TEST_FILE_("anim_webp_ops.webp"),
        LNV_IMAGE_TEST_FILE_("color/adobe_curv1.png"),
        LNV_IMAGE_TEST_FILE_("color/all.png"),
        LNV_IMAGE_TEST_FILE_("color/bomb.png"),
        LNV_IMAGE_TEST_FILE_("color/chrm.png"),
        LNV_IMAGE_TEST_FILE_("color/cicp_2020.png"),
        LNV_IMAGE_TEST_FILE_("color/cicp_hlg.png"),
        LNV_IMAGE_TEST_FILE_("color/cicp_linear.png"),
        LNV_IMAGE_TEST_FILE_("color/cicp_p3.png"),
        LNV_IMAGE_TEST_FILE_("color/cicp_pq.png"),
        LNV_IMAGE_TEST_FILE_("color/cicp_pq8.png"),
        LNV_IMAGE_TEST_FILE_("color/cmyk.png"),
        LNV_IMAGE_TEST_FILE_("color/deep.png"),
        LNV_IMAGE_TEST_FILE_("color/deep_p3.png"),
        LNV_IMAGE_TEST_FILE_("color/gama18.png"),
        LNV_IMAGE_TEST_FILE_("color/gama22.png"),
        LNV_IMAGE_TEST_FILE_("color/gama_srgb.png"),
        LNV_IMAGE_TEST_FILE_("color/gray.jpg"),
        LNV_IMAGE_TEST_FILE_("color/gray_in_rgb.png"),
        LNV_IMAGE_TEST_FILE_("color/gray_lab.png"),
        LNV_IMAGE_TEST_FILE_("color/gray_xyz.png"),
        LNV_IMAGE_TEST_FILE_("color/huge.png"),
        LNV_IMAGE_TEST_FILE_("color/icc_cicp.png"),
        LNV_IMAGE_TEST_FILE_("color/lut_mab.png"),
        LNV_IMAGE_TEST_FILE_("color/lut_mft1.png"),
        LNV_IMAGE_TEST_FILE_("color/lut_mft2.png"),
        LNV_IMAGE_TEST_FILE_("color/none.png"),
        LNV_IMAGE_TEST_FILE_("color/p3.jpg"),
        LNV_IMAGE_TEST_FILE_("color/p3.webp"),
        LNV_IMAGE_TEST_FILE_("color/p3_anim.png"),
        LNV_IMAGE_TEST_FILE_("color/p3_curv0.png"),
        LNV_IMAGE_TEST_FILE_("color/p3_half.png"),
        LNV_IMAGE_TEST_FILE_("color/p3_para0.png"),
        LNV_IMAGE_TEST_FILE_("color/p3_para1.png"),
        LNV_IMAGE_TEST_FILE_("color/p3_para2.png"),
        LNV_IMAGE_TEST_FILE_("color/p3_para3.png"),
        LNV_IMAGE_TEST_FILE_("color/p3_para4.png"),
        LNV_IMAGE_TEST_FILE_("color/p3_parts.jpg"),
        LNV_IMAGE_TEST_FILE_("color/p3_table.png"),
        LNV_IMAGE_TEST_FILE_("color/p3_three.png"),
        LNV_IMAGE_TEST_FILE_("color/p3_white.png"),
        LNV_IMAGE_TEST_FILE_("color/rgb_in_gray.png"),
        LNV_IMAGE_TEST_FILE_("color/small.png"),
        LNV_IMAGE_TEST_FILE_("color/srgb_chunk.png"),
        LNV_IMAGE_TEST_FILE_("color/srgb_para.png"),
        LNV_IMAGE_TEST_FILE_("color/srgb_table.png"),
        LNV_IMAGE_TEST_FILE_("gray.jpg"),
        LNV_IMAGE_TEST_FILE_("gray16.png"),
        LNV_IMAGE_TEST_FILE_("gray8.png"),
        LNV_IMAGE_TEST_FILE_("graya8.png"),
        LNV_IMAGE_TEST_FILE_("huge.gif"),
        LNV_IMAGE_TEST_FILE_("huge.png"),
        LNV_IMAGE_TEST_FILE_("huge.webp"),
        LNV_IMAGE_TEST_FILE_("interlaced_rgba8.png"),
        LNV_IMAGE_TEST_FILE_("not_an_image.bin"),
        LNV_IMAGE_TEST_FILE_("odd_size.jpg"),
        LNV_IMAGE_TEST_FILE_("palette.png"),
        LNV_IMAGE_TEST_FILE_("palette4.png"),
        LNV_IMAGE_TEST_FILE_("palette_trns.png"),
        LNV_IMAGE_TEST_FILE_("progressive.jpg"),
        LNV_IMAGE_TEST_FILE_("q75_422.jpg"),
        LNV_IMAGE_TEST_FILE_("q90_420.jpg"),
        LNV_IMAGE_TEST_FILE_("q90_444.jpg"),
        LNV_IMAGE_TEST_FILE_("refs.txt"),
        LNV_IMAGE_TEST_FILE_("refs_anim.txt"),
        LNV_IMAGE_TEST_FILE_("refs_extra.txt"),
        LNV_IMAGE_TEST_FILE_("rgb8.png"),
        LNV_IMAGE_TEST_FILE_("rgba16.png"),
        LNV_IMAGE_TEST_FILE_("rgba8.png"),
        LNV_IMAGE_TEST_FILE_("still_alpha.gif"),
        LNV_IMAGE_TEST_FILE_("still_lossless.webp"),
        LNV_IMAGE_TEST_FILE_("still_lossless_rgb.webp"),
        LNV_IMAGE_TEST_FILE_("still_lossy.webp"),
        LNV_IMAGE_TEST_FILE_("still_lossy.webp.rgba"),
        LNV_IMAGE_TEST_FILE_("still_lossy_alpha.webp"),
        LNV_IMAGE_TEST_FILE_("still_lossy_alpha.webp.rgba"),
        LNV_IMAGE_TEST_FILE_("still_opaque.gif"),
        LNV_IMAGE_TEST_FILE_("truncated.gif"),
        LNV_IMAGE_TEST_FILE_("truncated.jpg"),
        LNV_IMAGE_TEST_FILE_("truncated.png"),
        LNV_IMAGE_TEST_FILE_("truncated.webp"),
        LNV_IMAGE_TEST_FILE_("unwritten_pixels.jpg"),
    };
    unsigned char *d;
    FILE *f;
    size_t i;
    long n;
    *len = 0u;
    for (i = 0u; i < sizeof(files) / sizeof(files[0]) && strcmp(files[i].name, name) != 0; ++i) {}
    if (i == sizeof(files) / sizeof(files[0])) {
        lnv_test_failf(__FILE__, __LINE__, "%s is not in the list in image_data.h", name);
        return NULL;
    }
    f = fopen(files[i].path, "rb");
    if (f == NULL) {
        lnv_test_failf(__FILE__, __LINE__, "cannot open %s", files[i].path);
        return NULL;
    }
    (void)fseek(f, 0, SEEK_END);
    n = ftell(f);
    (void)fseek(f, 0, SEEK_SET);
    d = (unsigned char *)malloc(n > 0 ? (size_t)n : 1u);
    if (d != NULL && n > 0 && fread(d, 1u, (size_t)n, f) != (size_t)n) {
        free(d);
        d = NULL;
    }
    fclose(f);
    if (d == NULL) lnv_test_failf(__FILE__, __LINE__, "cannot read %s", files[i].path);
    else *len = (size_t)n;
    return d;
}

#endif /* LNV_TEST_IMAGE_DATA_H */
