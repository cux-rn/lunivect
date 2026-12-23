/*
 * What fontFeatures accepts (RFC-0038 §2.2). The UI and the layout compiler each have a check of their own (the compiler
 * uses only Core), and both are run over this table.
 * SPDX-License-Identifier: MIT
 */
#ifndef LNV_TEST_FONT_FEATURES_CASES_H
#define LNV_TEST_FONT_FEATURES_CASES_H

typedef struct LnvFontFeaturesCase_ {
    const char *text;
    int count; /* of features, -1: an error */
} LnvFontFeaturesCase_;

static const LnvFontFeaturesCase_ lnv_font_features_cases_[] = {
    {"", 0},
    {"   ", 0},
    {"tnum", 1},
    {"tnum, ss01=2, liga=0", 3},
    {"  tnum  ,  ss01  =  2  ", 2},
    {"tnum=0,tnum=1", 1},
    {"cv01=65535", 1},
    {"cv01=00065535", 1},
    {"1234", 1},
    {"a001,a002,a003,a004,a005,a006,a007,a008,a009,a010,a011,a012,a013,a014,a015,a016", 16},
    {"a001,a002,a003,a004,a005,a006,a007,a008,a009,a010,a011,a012,a013,a014,a015,a016,a017", -1},
    {"a001,a002,a003,a004,a005,a006,a007,a008,a009,a010,a011,a012,a013,a014,a015,a016,a016", -1},
    {",", -1},
    {"tnum,", -1},
    {",tnum", -1},
    {"tnum,,liga", -1},
    {"tnu", -1},
    {"tnumb", -1},
    {"t num", -1},
    {"tn-m", -1},
    {"\"tnum\"", -1},
    {"tn\xC3\xA9", -1},
    {"tnum=", -1},
    {"tnum=,liga", -1},
    {"tnum=65536", -1},
    {"tnum=99999999999999999999", -1},
    {"tnum=-1", -1},
    {"tnum=+1", -1},
    {"tnum=1.5", -1},
    {"tnum=1 2", -1},
    {"tnum=on", -1},
    {"tnum 1", -1},
    {"tnum==1", -1},
    {"tnum=1=1", -1},
    {"=1", -1},
    {"tnum;liga", -1},
    {"tnum\tliga", -1},
};
#define LNV_FONT_FEATURES_CASE_COUNT_ (sizeof(lnv_font_features_cases_) / sizeof(lnv_font_features_cases_[0]))

#endif
