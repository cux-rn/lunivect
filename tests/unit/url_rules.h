/*
 * Lunivect - lnv_url_from_file_path and lnv_url_to_file_path with the rules of Windows and with those of the other systems, both
 * on every system. As file_path_rules.h: url_rules_windows.c and url_rules_posix.c compile src/core/url.c once more each.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_TESTS_URL_RULES_H
#define LUNIVECT_TESTS_URL_RULES_H

#include "file_path_rules.h"

#if defined(FILE_PATH_RULES_PREFIX_)
#  define lnv_url_parse           FILE_PATH_JOIN_(FILE_PATH_RULES_PREFIX_, url_parse)
#  define lnv_url_scheme_is       FILE_PATH_JOIN_(FILE_PATH_RULES_PREFIX_, url_scheme_is)
#  define lnv_url_resolve         FILE_PATH_JOIN_(FILE_PATH_RULES_PREFIX_, url_resolve)
#  define lnv_url_append_encoded  FILE_PATH_JOIN_(FILE_PATH_RULES_PREFIX_, url_append_encoded)
#  define lnv_url_decode          FILE_PATH_JOIN_(FILE_PATH_RULES_PREFIX_, url_decode)
#  define lnv_url_next_param      FILE_PATH_JOIN_(FILE_PATH_RULES_PREFIX_, url_next_param)
#  define lnv_url_from_file_path  FILE_PATH_JOIN_(FILE_PATH_RULES_PREFIX_, url_from_file_path)
#  define lnv_url_to_file_path    FILE_PATH_JOIN_(FILE_PATH_RULES_PREFIX_, url_to_file_path)
#  define lnv_url_encode_         FILE_PATH_JOIN_(FILE_PATH_RULES_PREFIX_, url_encode_)
#  define lnv_url_hex_byte_       FILE_PATH_JOIN_(FILE_PATH_RULES_PREFIX_, url_hex_byte_)
#endif

#include "lunivect/core/url.h"

typedef struct UrlRules {
    const FilePathRules *paths;
    LnvResult (*from_file_path)(LnvStr, LnvStrBuf *);
    LnvResult (*to_file_path)(LnvStr, uint32_t, LnvStrBuf *);
} UrlRules;

extern const UrlRules url_rules_windows, url_rules_posix;

#endif /* LUNIVECT_TESTS_URL_RULES_H */
