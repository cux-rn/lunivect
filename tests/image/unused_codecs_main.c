/*
 * Link-map check for the parts of Lunivect::Image that a program links only when it uses them: codecs
 * (RFC-0049 §6), main colors, and the colors that files describe (RFC-0055 §8.3).
 * Without LNV_TEST_USE_ALL_PARTS this program decodes only PNG/JPEG, and none of them may be in it. Nobody runs this binary.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core.h"
#include "lunivect/image.h"

int main(int argc, char **argv)
{
    int r = lnv_version() == 0u;
    LnvImageInfo info;
    LnvImage img;
    LnvImageDecodeDesc dd = lnv_image_decode_desc_default();
    LNV_UNUSED(argv);
    r += (int)lnv_image_detect(NULL, (size_t)argc);
    r += (int)lnv_image_info(NULL, NULL, 0u, &info);
#if defined(LNV_TEST_USE_ALL_PARTS)
    {
        const LnvImageCodec *codecs[2];
        LnvImageAnimation *anim = NULL;
        LnvImageAnimationDesc ad = lnv_image_animation_desc_default();
        codecs[0] = lnv_image_codec_gif();
        codecs[1] = lnv_image_codec_webp();
        dd.codecs = codecs;
        dd.codec_count = 2u;
        ad.codecs = codecs;
        ad.codec_count = 2u;
        r += (int)lnv_image_animation_create(NULL, NULL, 0u, &ad, &anim);
        lnv_image_animation_destroy(anim);
        {
            LnvImageColor c[2];
            uint32_t cnt = 0u;
            LnvColor8 acc;
            r += (int)lnv_image_main_colors(NULL, 0u, 0u, 0u, c, 2u, &cnt);
            r += (int)lnv_image_accent_color(c, cnt, lnv_color8(0u, 0u, 0u, 255u), &acc);
        }
        {
            LnvImageColorInfo ci = lnv_image_color_info_init();
            LnvWideImage wide = lnv_wide_image_init();
            r += (int)lnv_image_color_info(NULL, NULL, 0u, &ci);
            dd.color = lnv_image_color_wide();
            r += (int)lnv_image_decode_wide(NULL, NULL, 0u, &dd, &wide);
            lnv_wide_image_free(&wide);
            dd.color = lnv_image_color_srgb();
        }
    }
#endif
    r += (int)lnv_image_decode(NULL, NULL, 0u, &dd, &img);
    lnv_image_free(&img);
    return r;
}
