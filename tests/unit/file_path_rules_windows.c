/*
 * Lunivect - lnv_file_path_* with the rules of Windows, on every system.
 * SPDX-License-Identifier: MIT
 */
#define FILE_PATH_RULES_PREFIX_ file_path_windows_
#define LNV_FILE_PATH_WINDOWS_ 1
#include "file_path_rules.h"

#include "../../src/core/file_path.c"

const FilePathRules file_path_rules_windows = FILE_PATH_RULES_TABLE_(true);
