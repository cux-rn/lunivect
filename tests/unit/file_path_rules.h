/*
 * Lunivect - lnv_file_path_* with the rules of Windows and with those of the other systems, both on every system.
 * SPDX-License-Identifier: MIT
 *
 * The rules are fixed when src/core/file_path.c is compiled. file_path_rules_windows.c and file_path_rules_posix.c
 * compile it once more each, with other names for the functions.
 */
#ifndef LUNIVECT_TESTS_FILE_PATH_RULES_H
#define LUNIVECT_TESTS_FILE_PATH_RULES_H

#if defined(FILE_PATH_RULES_PREFIX_)
#  define FILE_PATH_JOIN2_(a, b) a##b
#  define FILE_PATH_JOIN_(a, b) FILE_PATH_JOIN2_(a, b)
#  define lnv_file_path_name        FILE_PATH_JOIN_(FILE_PATH_RULES_PREFIX_, name)
#  define lnv_file_path_extension   FILE_PATH_JOIN_(FILE_PATH_RULES_PREFIX_, extension)
#  define lnv_file_path_stem        FILE_PATH_JOIN_(FILE_PATH_RULES_PREFIX_, stem)
#  define lnv_file_path_parent      FILE_PATH_JOIN_(FILE_PATH_RULES_PREFIX_, parent)
#  define lnv_file_path_is_absolute FILE_PATH_JOIN_(FILE_PATH_RULES_PREFIX_, is_absolute)
#  define lnv_file_path_append      FILE_PATH_JOIN_(FILE_PATH_RULES_PREFIX_, append)
#  define lnv_file_path_normalize   FILE_PATH_JOIN_(FILE_PATH_RULES_PREFIX_, normalize)
#  define lnv_file_path_relative    FILE_PATH_JOIN_(FILE_PATH_RULES_PREFIX_, relative)
#  define lnv_file_path_to_native   FILE_PATH_JOIN_(FILE_PATH_RULES_PREFIX_, to_native)
#  define lnv_file_path_write_      FILE_PATH_JOIN_(FILE_PATH_RULES_PREFIX_, write_)
#endif

#include "lunivect/core/file_path.h"

typedef struct FilePathRules {
    bool windows;
    LnvStr (*name)(LnvStr);
    LnvStr (*extension)(LnvStr);
    LnvStr (*stem)(LnvStr);
    LnvStr (*parent)(LnvStr);
    bool (*is_absolute)(LnvStr);
    LnvResult (*append)(LnvStrBuf *, LnvStr);
    LnvResult (*normalize)(LnvStr, LnvStrBuf *);
    LnvResult (*relative)(LnvStr, LnvStr, LnvStrBuf *);
    void (*to_native)(LnvStrBuf *);
} FilePathRules;

extern const FilePathRules file_path_rules_windows, file_path_rules_posix;

#define FILE_PATH_RULES_TABLE_(is_windows)                                                                             \
    {is_windows, lnv_file_path_name, lnv_file_path_extension, lnv_file_path_stem, lnv_file_path_parent,                \
     lnv_file_path_is_absolute, lnv_file_path_append, lnv_file_path_normalize, lnv_file_path_relative,                 \
     lnv_file_path_to_native}

#endif /* LUNIVECT_TESTS_FILE_PATH_RULES_H */
