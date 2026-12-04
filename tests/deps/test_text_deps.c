/* Link and run check for the vendored text stack (T2-DEP-01): FreeType, HarfBuzz, SheenBidi and
 * libunibreak build with the project's compilers and sanitizers, link into a C program and give
 * the expected answers for a few small inputs. The Text module's own tests (T2-TEXT-01) test them
 * properly; this only shows that the build and the configuration in third_party/ are sound.
 * SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <string.h>

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_MODULE_H

#include <hb.h>

#include <SheenBidi/SheenBidi.h>

#include <graphemebreak.h>
#include <linebreak.h>
#include <wordbreak.h>

/* The build must use the vendored headers (third_party/MANIFEST.json), not a system copy. */
_Static_assert(FREETYPE_MAJOR == 2 && FREETYPE_MINOR == 15 && FREETYPE_PATCH == 0, "expected FreeType 2.15.0");
_Static_assert(HB_VERSION_MAJOR == 15 && HB_VERSION_MINOR == 2 && HB_VERSION_MICRO == 0, "expected HarfBuzz 15.2.0");
_Static_assert(SHEENBIDI_VERSION_MAJOR == 3 && SHEENBIDI_VERSION_MINOR == 0, "expected SheenBidi 3.0");
_Static_assert(UNIBREAK_VERSION == 0x0800, "expected libunibreak 8.0");

static int failures;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            printf("deps.text: FAILED: %s (line %d)\n", #cond, __LINE__);        \
            failures++;                                                          \
        }                                                                        \
    } while (0)

static void test_freetype(void)
{
    FT_Library lib = NULL;
    FT_Face face = NULL;
    FT_Int major = 0, minor = 0, patch = 0;
    static const unsigned char not_a_font[64] = {0x00, 0x01, 0x00, 0x00, 0x00};

    CHECK(FT_Init_FreeType(&lib) == 0);
    if (lib == NULL) return;
    FT_Library_Version(lib, &major, &minor, &patch);
    printf("deps.text: FreeType %d.%d.%d\n", (int)major, (int)minor, (int)patch);
    CHECK(major == 2 && minor == 15 && patch == 0);

    /* lnv_ftmodule.h took effect: the TrueType and CFF drivers are in, Type 1 and PCF are not. */
    CHECK(FT_Get_Module(lib, "truetype") != NULL);
    CHECK(FT_Get_Module(lib, "cff") != NULL);
    CHECK(FT_Get_Module(lib, "smooth") != NULL);
    CHECK(FT_Get_Module(lib, "type1") == NULL);
    CHECK(FT_Get_Module(lib, "pcf") == NULL);

    /* A truncated sfnt header is rejected, not read past its end. */
    CHECK(FT_New_Memory_Face(lib, not_a_font, (FT_Long)sizeof not_a_font, 0, &face) != 0);
    CHECK(face == NULL);
    CHECK(FT_Done_FreeType(lib) == 0);
}

static void test_harfbuzz(void)
{
    static const char arabic[] = "\xD8\xB3\xD9\x84\xD8\xA7\xD9\x85"; /* U+0633 U+0644 U+0627 U+0645 */
    hb_buffer_t *buf = hb_buffer_create();
    hb_font_t *font = hb_font_create(hb_face_get_empty());
    unsigned int n = 0;

    printf("deps.text: HarfBuzz %s\n", hb_version_string());
    CHECK(strcmp(hb_version_string(), "15.2.0") == 0);
    CHECK(hb_buffer_allocation_successful(buf));

    hb_buffer_add_utf8(buf, "abc", -1, 0, -1);
    hb_buffer_guess_segment_properties(buf);
    CHECK(hb_buffer_get_script(buf) == HB_SCRIPT_LATIN);
    CHECK(hb_buffer_get_direction(buf) == HB_DIRECTION_LTR);
    hb_shape(font, buf, NULL, 0);
    (void)hb_buffer_get_glyph_infos(buf, &n);
    CHECK(n == 3);   /* the empty face maps every character to glyph 0 */

    hb_buffer_reset(buf);
    hb_buffer_add_utf8(buf, arabic, -1, 0, -1);
    hb_buffer_guess_segment_properties(buf);
    CHECK(hb_buffer_get_script(buf) == HB_SCRIPT_ARABIC);
    CHECK(hb_buffer_get_direction(buf) == HB_DIRECTION_RTL);
    hb_shape(font, buf, NULL, 0);
    (void)hb_buffer_get_glyph_infos(buf, &n);
    CHECK(n == 4);

    hb_font_destroy(font);
    hb_buffer_destroy(buf);
}

static void test_sheenbidi(void)
{
    /* "abc " followed by three Hebrew letters (U+05D0..U+05D2): levels 0 0 0 0 1 1 1 in UTF-8 units. */
    static const char text[] = "abc \xD7\x90\xD7\x91\xD7\x92";
    SBCodepointSequence seq = {SBStringEncodingUTF8, text, sizeof text - 1};
    SBAlgorithmRef algo = SBAlgorithmCreate(&seq);
    SBParagraphRef para = NULL;

    printf("deps.text: SheenBidi %s\n", SBVersionGetString());
    CHECK(algo != NULL);
    if (algo == NULL) return;
    para = SBAlgorithmCreateParagraph(algo, 0, sizeof text - 1, SBLevelDefaultLTR);
    CHECK(para != NULL);
    if (para != NULL) {
        const SBLevel *levels = SBParagraphGetLevelsPtr(para);
        CHECK(SBParagraphGetLength(para) == sizeof text - 1);
        CHECK(SBParagraphGetBaseLevel(para) == 0);
        CHECK(levels[0] == 0 && levels[3] == 0);
        CHECK(levels[4] == 1 && levels[sizeof text - 2] == 1);
        SBParagraphRelease(para);
    }
    SBAlgorithmRelease(algo);
}

static void test_unibreak(void)
{
    static const char words[] = "hello world";
    static const char combining[] = "e\xCC\x81x";   /* e, U+0301 COMBINING ACUTE ACCENT, x */
    char brks[sizeof words];

    init_linebreak();
    init_graphemebreak();
    init_wordbreak();
    printf("deps.text: libunibreak %d.%d\n", UNIBREAK_VERSION >> 8, UNIBREAK_VERSION & 0xFF);

    /* brks[i] describes the position after code unit i. */
    set_linebreaks_utf8((const utf8_t *)words, sizeof words - 1, "en", brks);
    CHECK(brks[0] == LINEBREAK_NOBREAK);
    CHECK(brks[4] == LINEBREAK_NOBREAK);
    CHECK(brks[5] == LINEBREAK_ALLOWBREAK);   /* after the space */

    set_graphemebreaks_utf8((const utf8_t *)combining, sizeof combining - 1, "en", brks);
    CHECK(brks[0] == GRAPHEMEBREAK_NOBREAK);   /* e + combining accent is one cluster */
    CHECK(brks[1] == GRAPHEMEBREAK_INSIDEACHAR);
    CHECK(brks[2] == GRAPHEMEBREAK_BREAK);

    set_wordbreaks_utf8((const utf8_t *)words, sizeof words - 1, "en", brks);
    CHECK(brks[0] == WORDBREAK_NOBREAK);
    CHECK(brks[4] == WORDBREAK_BREAK);   /* between "hello" and the space */
}

int main(void)
{
    test_freetype();
    test_harfbuzz();
    test_sheenbidi();
    test_unibreak();
    if (failures != 0) {
        printf("deps.text: %d check(s) failed\n", failures);
        return 1;
    }
    printf("deps.text: ok\n");
    return 0;
}
