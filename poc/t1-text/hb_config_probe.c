/* PoC-T1: HarfBuzz slimming & hb-ft feature/size probe (pure C17).
 * Built with various HB_* macros and /O2 or /O1, linked with lld-link /MAP to measure
 * exact per-library binary size and verify which features remain functional.
 * Experimental PoC code -- must not be referenced or copied by src/.
 * SPDX-License-Identifier: MIT */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <ft2build.h>
#include FT_FREETYPE_H

#include <hb.h>
#include <hb-ot.h>
#ifdef HAVE_FREETYPE
#include <hb-ft.h>
#endif

#include <SheenBidi/SheenBidi.h>
#include <graphemebreak.h>
#include <linebreak.h>
#include <wordbreak.h>

static uint8_t *read_all(const char *path, size_t *out_len)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return NULL;
    }
    long sz = ftell(fp);
    if (sz <= 0) {
        fclose(fp);
        return NULL;
    }
    rewind(fp);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) {
        fclose(fp);
        return NULL;
    }
    size_t n = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    if (n != (size_t)sz) {
        free(buf);
        return NULL;
    }
    *out_len = n;
    return buf;
}

static hb_face_t *load_hb_face(const char *path, unsigned int index, uint8_t **out_bytes)
{
    size_t len = 0;
    uint8_t *bytes = read_all(path, &len);
    if (!bytes) return NULL;
    hb_blob_t *blob = hb_blob_create((const char *)bytes, (unsigned int)len,
                                     HB_MEMORY_MODE_READONLY, NULL, NULL);
    hb_face_t *face = hb_face_create(blob, index);
    hb_blob_destroy(blob);
    *out_bytes = bytes;
    return face;
}

static uint32_t shape_checksum(hb_font_t *font, const char *utf8, hb_direction_t dir,
                               hb_script_t script, const char *lang, unsigned int *out_count)
{
    hb_buffer_t *buf = hb_buffer_create();
    hb_buffer_add_utf8(buf, utf8, -1, 0, -1);
    hb_buffer_set_direction(buf, dir);
    hb_buffer_set_script(buf, script);
    if (lang) hb_buffer_set_language(buf, hb_language_from_string(lang, -1));
    hb_shape(font, buf, NULL, 0);

    unsigned int n = 0;
    const hb_glyph_info_t *info = hb_buffer_get_glyph_infos(buf, &n);
    const hb_glyph_position_t *pos = hb_buffer_get_glyph_positions(buf, &n);
    uint32_t h = 2166136261u;
    for (unsigned int i = 0; i < n; i++) {
        h = (h ^ info[i].codepoint) * 16777619u;
        h = (h ^ info[i].cluster) * 16777619u;
        h = (h ^ (uint32_t)pos[i].x_advance) * 16777619u;
        h = (h ^ (uint32_t)pos[i].x_offset) * 16777619u;
        h = (h ^ (uint32_t)pos[i].y_offset) * 16777619u;
    }
    if (out_count) *out_count = n;
    hb_buffer_destroy(buf);
    return h;
}

int main(void)
{
    /* Exercise all 4 libraries so linker keeps the real text pipeline footprint. */
    FT_Library ft = NULL;
    FT_Init_FreeType(&ft);

    static const char bidi_sample[] = "abc \xD8\xB3\xD9\x84\xD8\xA7\xD9\x85 123";
    SBCodepointSequence seq = {SBStringEncodingUTF8, bidi_sample, sizeof(bidi_sample) - 1};
    SBAlgorithmRef algo = SBAlgorithmCreate(&seq);
    SBParagraphRef para = SBAlgorithmCreateParagraph(algo, 0, sizeof(bidi_sample) - 1, SBLevelDefaultLTR);
    SBLineRef line = SBParagraphCreateLine(para, 0, sizeof(bidi_sample) - 1);
    volatile SBUInteger rcnt = SBLineGetRunCount(line);
    (void)rcnt;
    SBLineRelease(line);
    SBParagraphRelease(para);
    SBAlgorithmRelease(algo);

    char brks[sizeof(bidi_sample)];
    init_linebreak();
    init_graphemebreak();
    init_wordbreak();
    set_linebreaks_utf8((const utf8_t *)bidi_sample, sizeof(bidi_sample) - 1, "en", brks);
    set_graphemebreaks_utf8((const utf8_t *)bidi_sample, sizeof(bidi_sample) - 1, "en", brks);
    set_wordbreaks_utf8((const utf8_t *)bidi_sample, sizeof(bidi_sample) - 1, "en", brks);

    /* 1. Multi-script OpenType shaping checksums (Latin, Arabic, Devanagari, Thai, Emoji). */
    uint8_t *b_segoe = NULL, *b_nirmala = NULL, *b_leela = NULL, *b_var = NULL, *b_emj = NULL, *b_cambria = NULL;
    hb_face_t *f_segoe = load_hb_face("C:/Windows/Fonts/segoeui.ttf", 0, &b_segoe);
    hb_face_t *f_nirmala = load_hb_face("C:/Windows/Fonts/Nirmala.ttc", 0, &b_nirmala);
    hb_face_t *f_leela = load_hb_face("C:/Windows/Fonts/leelawui.ttf", 0, &b_leela);
    hb_face_t *f_var = load_hb_face("C:/Windows/Fonts/SegUIVar.ttf", 0, &b_var);
    hb_face_t *f_emj = load_hb_face("C:/Windows/Fonts/seguiemj.ttf", 0, &b_emj);
    hb_face_t *f_cambria = load_hb_face("C:/Windows/Fonts/cambria.ttc", 1, &b_cambria);

    hb_font_t *fn_segoe = hb_font_create(f_segoe);
    hb_font_set_scale(fn_segoe, 20 * 64, 20 * 64);

#ifdef HAVE_FREETYPE
    /* Exercise hb-ft path so its code is linked into the binary when testing hb-ft footprint. */
    FT_Face ft_segoe = NULL;
    if (ft && b_segoe) {
        size_t slen = 0;
        uint8_t *tmp = read_all("C:/Windows/Fonts/segoeui.ttf", &slen);
        if (tmp) {
            if (FT_New_Memory_Face(ft, tmp, (FT_Long)slen, 0, &ft_segoe) == 0 && ft_segoe) {
                FT_Set_Char_Size(ft_segoe, 0, 20 * 64, 72, 72);
                hb_font_t *fn_ft = hb_ft_font_create(ft_segoe, NULL);
                hb_ft_font_set_load_flags(fn_ft, FT_LOAD_NO_HINTING);
                unsigned int ft_n = 0;
                volatile uint32_t ft_ck = shape_checksum(fn_ft, "office", HB_DIRECTION_LTR, HB_SCRIPT_LATIN, "en", &ft_n);
                (void)ft_ck;
                hb_font_destroy(fn_ft);
                FT_Done_Face(ft_segoe);
            }
            free(tmp);
        }
    }
#endif

    unsigned int n_lat = 0, n_ara = 0, n_dev = 0, n_tha = 0, n_emj = 0;
    uint32_t ck_lat = shape_checksum(fn_segoe, "Office waffles fi fl", HB_DIRECTION_LTR, HB_SCRIPT_LATIN, "en", &n_lat);
    uint32_t ck_ara = shape_checksum(fn_segoe, "\xD8\xA7\xD9\x84\xD8\xB3\xD9\x84\xD8\xA7\xD9\x85 \xD8\xB9\xD9\x84\xD9\x8A\xD9\x83\xD9\x85",
                                     HB_DIRECTION_RTL, HB_SCRIPT_ARABIC, "ar", &n_ara);

    hb_font_t *fn_nirmala = hb_font_create(f_nirmala);
    hb_font_set_scale(fn_nirmala, 20 * 64, 20 * 64);
    uint32_t ck_dev = shape_checksum(fn_nirmala, "\xE0\xA4\x95\xE0\xA5\x8D\xE0\xA4\xB7\xE0\xA4\xA4\xE0\xA5\x8D\xE0\xA4\xB0\xE0\xA4\xBF\xE0\xA4\xAF",
                                     HB_DIRECTION_LTR, HB_SCRIPT_DEVANAGARI, "hi", &n_dev);

    hb_font_t *fn_leela = hb_font_create(f_leela);
    hb_font_set_scale(fn_leela, 20 * 64, 20 * 64);
    uint32_t ck_tha = shape_checksum(fn_leela, "\xE0\xB8\x99\xE0\xB9\x89\xE0\xB8\xB3\xE0\xB8\x8D\xE0\xB8\xB5\xE0\xB9\x88\xE0\xB8\x9B\xE0\xB8\xB8\xE0\xB9\x88\xE0\xB8\x99",
                                     HB_DIRECTION_LTR, HB_SCRIPT_THAI, "th", &n_tha);

    hb_font_t *fn_emj = hb_font_create(f_emj);
    hb_font_set_scale(fn_emj, 20 * 64, 20 * 64);
    uint32_t ck_emj = shape_checksum(fn_emj, "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7\xE2\x80\x8D\xF0\x9F\x91\xA6",
                                     HB_DIRECTION_LTR, HB_SCRIPT_COMMON, "en", &n_emj);

    /* 2. Variable font test (SegUIVar.ttf: wght 400 vs 700). */
    int var_has_data = 0;
    int var_adv_changes = 0;
#if !defined(HB_LEAN) && !defined(HB_NO_VAR)
    var_has_data = f_var ? (int)hb_ot_var_has_data(f_var) : 0;
    if (f_var) {
        hb_font_t *fv = hb_font_create(f_var);
        hb_font_set_scale(fv, 20 * 64, 20 * 64);
        hb_variation_t w400 = {HB_TAG('w', 'g', 'h', 't'), 400.0f};
        hb_variation_t w700 = {HB_TAG('w', 'g', 'h', 't'), 700.0f};
        hb_font_set_variations(fv, &w400, 1);
        hb_codepoint_t gid = 0;
        hb_font_get_nominal_glyph(fv, 'M', &gid);
        hb_position_t adv400 = hb_font_get_glyph_h_advance(fv, gid);
        hb_font_set_variations(fv, &w700, 1);
        hb_position_t adv700 = hb_font_get_glyph_h_advance(fv, gid);
        var_adv_changes = (adv400 != adv700) ? 1 : 0;
        hb_font_destroy(fv);
    }
#endif

    /* 3. Metrics API test. */
    int ot_metrics_ok = 0;
#if !defined(HB_LEAN) && !defined(HB_NO_METRICS)
    {
        hb_position_t strikeout_pos = 0;
        ot_metrics_ok = (int)hb_ot_metrics_get_position(fn_segoe, HB_OT_METRICS_TAG_STRIKEOUT_OFFSET, &strikeout_pos);
    }
#endif
    hb_font_extents_t fext = {0};
    int h_extents_ok = (int)hb_font_get_h_extents(fn_segoe, &fext);

    /* 4. Color / Math / Buffer serialize tests. */
    int color_layers = 0;
    int color_paint = 0;
#if !defined(HB_LEAN) && !defined(HB_NO_COLOR)
    color_layers = f_emj ? (int)hb_ot_color_has_layers(f_emj) : 0;
#if !defined(HB_NO_PAINT) && !defined(HB_NO_DRAW)
    color_paint = f_emj ? (int)hb_ot_color_has_paint(f_emj) : 0;
#endif
#endif

    int math_data = 0;
#if !defined(HB_LEAN) && !defined(HB_NO_MATH)
    math_data = f_cambria ? (int)hb_ot_math_has_data(f_cambria) : 0;
#endif

    int serialize_ok = 0;
#if !defined(HB_LEAN) && !defined(HB_NO_BUFFER_SERIALIZE)
    {
        hb_buffer_t *sbuf = hb_buffer_create();
        hb_buffer_add_utf8(sbuf, "ab", -1, 0, -1);
        hb_buffer_guess_segment_properties(sbuf);
        hb_shape(fn_segoe, sbuf, NULL, 0);
        char ser[128];
        unsigned int ser_len = 0;
        hb_buffer_serialize_glyphs(sbuf, 0, 2, ser, sizeof(ser), &ser_len, fn_segoe,
                                   HB_BUFFER_SERIALIZE_FORMAT_TEXT, HB_BUFFER_SERIALIZE_FLAG_DEFAULT);
        serialize_ok = (ser_len > 0) ? 1 : 0;
        hb_buffer_destroy(sbuf);
    }
#endif

    /* Also exercise FreeType glyph rasterization so FreeType footprint matches real usage. */
    if (ft && b_segoe) {
        FT_Face ftf = NULL;
        size_t slen = 0;
        uint8_t *tmp = read_all("C:/Windows/Fonts/segoeui.ttf", &slen);
        if (tmp && FT_New_Memory_Face(ft, tmp, (FT_Long)slen, 0, &ftf) == 0 && ftf) {
            FT_Set_Char_Size(ftf, 0, 20 * 64, 72, 72);
            FT_Load_Char(ftf, 'A', FT_LOAD_NO_HINTING | FT_LOAD_RENDER);
            FT_Done_Face(ftf);
        }
        free(tmp);
    }

    printf("{\"lat_ck\":\"%08x\",\"lat_n\":%u,\"ara_ck\":\"%08x\",\"ara_n\":%u,"
           "\"dev_ck\":\"%08x\",\"dev_n\":%u,\"tha_ck\":\"%08x\",\"tha_n\":%u,"
           "\"emj_ck\":\"%08x\",\"emj_n\":%u,"
           "\"var_has_data\":%d,\"var_adv_changes\":%d,"
           "\"h_extents_ok\":%d,\"ot_metrics_ok\":%d,"
           "\"color_layers\":%d,\"color_paint\":%d,"
           "\"math_data\":%d,\"serialize_ok\":%d}\n",
           ck_lat, n_lat, ck_ara, n_ara, ck_dev, n_dev, ck_tha, n_tha, ck_emj, n_emj,
           var_has_data, var_adv_changes, h_extents_ok, ot_metrics_ok,
           color_layers, color_paint, math_data, serialize_ok);

    hb_font_destroy(fn_segoe);
    hb_font_destroy(fn_nirmala);
    hb_font_destroy(fn_leela);
    hb_font_destroy(fn_emj);
    if (f_segoe) hb_face_destroy(f_segoe);
    if (f_nirmala) hb_face_destroy(f_nirmala);
    if (f_leela) hb_face_destroy(f_leela);
    if (f_var) hb_face_destroy(f_var);
    if (f_emj) hb_face_destroy(f_emj);
    if (f_cambria) hb_face_destroy(f_cambria);
    free(b_segoe); free(b_nirmala); free(b_leela); free(b_var); free(b_emj); free(b_cambria);
    if (ft) FT_Done_FreeType(ft);
    return 0;
}
