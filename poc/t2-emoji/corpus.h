/* PoC-T2: Emoji test corpus covering COLRv1 gradients, skin tones, ZWJ, flags and objects.
 * Experimental PoC code -- must not be referenced or copied by src/.
 * SPDX-License-Identifier: MIT */

#ifndef POC_T2_CORPUS_H
#define POC_T2_CORPUS_H

#include <cstddef>

struct PocEmojiSample {
    const char *id;
    const char *category;
    const char *utf8;
};

static const PocEmojiSample kPocEmojiCorpus[] = {
    /* Faces & expressions (multi-stop linear/radial gradients, highlights, shadows) */
    {"grinning",       "face",    "\xF0\x9F\x98\x80"}, /* U+1F600 grinning face */
    {"joy",            "face",    "\xF0\x9F\x98\x82"}, /* U+1F602 face with tears of joy */
    {"smiling_hearts", "face",    "\xF0\x9F\xA5\xB0"}, /* U+1F970 smiling face with hearts */
    {"sunglasses",     "face",    "\xF0\x9F\x98\x8E"}, /* U+1F60E smiling face with sunglasses */
    {"exploding_head", "face",    "\xF0\x9F\xA4\xAF"}, /* U+1F92F exploding head */
    {"cold_face",      "face",    "\xF0\x9F\xA5\xB6"}, /* U+1F976 cold face */
    {"cowboy",         "face",    "\xF0\x9F\xA4\xA0"}, /* U+1F920 cowboy hat face */
    {"pleading",       "face",    "\xF0\x9F\xA5\xBA"}, /* U+1F97A pleading face */
    {"melting",        "face",    "\xF0\x9F\xAB\xA0"}, /* U+1FAE0 melting face */
    {"smiling_horns",  "face",    "\xF0\x9F\x98\x88"}, /* U+1F608 smiling face with horns */

    /* Gestures & Fitzpatrick skin-tone modifiers */
    {"thumbs_up",      "skin",    "\xF0\x9F\x91\x8D"},                     /* U+1F44D */
    {"thumbs_up_t1",   "skin",    "\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBB"},     /* U+1F44D U+1F3FB */
    {"thumbs_up_t3",   "skin",    "\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD"},     /* U+1F44D U+1F3FD */
    {"thumbs_up_t5",   "skin",    "\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBF"},     /* U+1F44D U+1F3FF */
    {"waving",         "skin",    "\xF0\x9F\x91\x8B"},                     /* U+1F44B */
    {"waving_t4",      "skin",    "\xF0\x9F\x91\x8B\xF0\x9F\x8F\xBE"},     /* U+1F44B U+1F3FE */
    {"folded_hands",   "skin",    "\xF0\x9F\x99\x8F"},                     /* U+1F64F */
    {"folded_t2",      "skin",    "\xF0\x9F\x99\x8F\xF0\x9F\x8F\xBC"},     /* U+1F64F U+1F3FC */

    /* ZWJ sequences (families, professions, flags, hearts, animals) */
    {"family_mwgb",    "zwj",     "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7\xE2\x80\x8D\xF0\x9F\x91\xA6"},
    {"woman_tech",     "zwj",     "\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x92\xBB"},
    {"astronaut",      "zwj",     "\xF0\x9F\xA7\x91\xE2\x80\x8D\xF0\x9F\x9A\x80"},
    {"rainbow_flag",   "zwj",     "\xF0\x9F\x8F\xB3\xEF\xB8\x8F\xE2\x80\x8D\xF0\x9F\x8C\x88"},
    {"trans_flag",     "zwj",     "\xF0\x9F\x8F\xB3\xEF\xB8\x8F\xE2\x80\x8D\xE2\x9A\xA7\xEF\xB8\x8F"},
    {"black_cat",      "zwj",     "\xF0\x9F\x90\x88\xE2\x80\x8D\xE2\xAC\x9B"},
    {"heart_fire",     "zwj",     "\xE2\x9D\xA4\xEF\xB8\x8F\xE2\x80\x8D\xF0\x9F\x94\xA5"},
    {"exhaling",       "zwj",     "\xF0\x9F\x98\xAE\xE2\x80\x8D\xF0\x9F\x92\xA8"},

    /* Regional indicator flags (Windows seguiemj renders two-letter ISO tags; included for honesty) */
    {"flag_us",        "flag",    "\xF0\x9F\x87\xBA\xF0\x9F\x87\xB8"},
    {"flag_jp",        "flag",    "\xF0\x9F\x87\xAF\xF0\x9F\x87\xB5"},
    {"flag_cn",        "flag",    "\xF0\x9F\x87\xA8\xF0\x9F\x87\xB3"},
    {"flag_gb",        "flag",    "\xF0\x9F\x87\xAC\xF0\x9F\x87\xA7"},
    {"flag_de",        "flag",    "\xF0\x9F\x87\xA9\xF0\x9F\x87\xAA"},
    {"flag_fr",        "flag",    "\xF0\x9F\x87\xAB\xF0\x9F\x87\xB7"},

    /* Complex objects, nature & shading */
    {"rainbow",        "object",  "\xF0\x9F\x8C\x88"}, /* U+1F308 */
    {"fire",           "object",  "\xF0\x9F\x94\xA5"}, /* U+1F525 */
    {"gem",            "object",  "\xF0\x9F\x92\x8E"}, /* U+1F48E */
    {"palette",        "object",  "\xF0\x9F\x8E\xA8"}, /* U+1F3A8 */
    {"rocket",         "object",  "\xF0\x9F\x9A\x80"}, /* U+1F680 */
    {"guitar",         "object",  "\xF0\x9F\x8E\xB8"}, /* U+1F3B8 */
    {"cherry_blossom", "object",  "\xF0\x9F\x8C\xB8"}, /* U+1F338 */
    {"pizza",          "object",  "\xF0\x9F\x8D\x95"}, /* U+1F355 */
    {"soccer",         "object",  "\xE2\x9A\xBD"},     /* U+26BD */
    {"trophy",         "object",  "\xF0\x9F\x8F\x86"}, /* U+1F3C6 */
    {"party_popper",   "object",  "\xF0\x9F\x8E\x89"}, /* U+1F389 */
    {"crystal_ball",   "object",  "\xF0\x9F\x94\xAE"}, /* U+1F52E */
    {"butterfly",      "object",  "\xF0\x9F\xA6\x8B"}, /* U+1F98B */
    {"globe_europe",   "object",  "\xF0\x9F\x8C\x8D"}, /* U+1F30D */
    {"sun",            "object",  "\xE2\x98\x80\xEF\xB8\x8F"}, /* U+2600 U+FE0F */
    {"crescent_moon",  "object",  "\xF0\x9F\x8C\x99"}, /* U+1F319 */
};

static const size_t kPocEmojiCorpusCount = sizeof(kPocEmojiCorpus) / sizeof(kPocEmojiCorpus[0]);

#endif /* POC_T2_CORPUS_H */
