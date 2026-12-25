/*
 * Lunivect - lnv_url_from_file_path and lnv_url_to_file_path with the rules of the systems that are not Windows, on every system.
 * SPDX-License-Identifier: MIT
 */
#define FILE_PATH_RULES_PREFIX_ file_path_posix_
#define LNV_FILE_PATH_WINDOWS_ 0
#include "url_rules.h"

#include "../../src/core/url.c"

const UrlRules url_rules_posix = {&file_path_rules_posix, lnv_url_from_file_path, lnv_url_to_file_path};
