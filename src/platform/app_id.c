/*
 * Lunivect Platform - the identifier of an application (RFC-0032 section 2.1, RFC-0042 section 3.1).
 * SPDX-License-Identifier: MIT
 */
#include "platform_internal.h"

bool lnv_platform_is_app_id_(const char *app_id, size_t *out_len)
{
    size_t i = 0u;
    if (app_id == NULL) return false;
    while (i <= LNV_SINGLE_INSTANCE_MAX_APP_ID_BYTES && app_id[i] != '\0') {
        unsigned char c = (unsigned char)app_id[i];
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                  (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (!ok) return false;
        i++;
    }
    if (i == 0u || i > LNV_SINGLE_INSTANCE_MAX_APP_ID_BYTES) return false;
    if (out_len != NULL) *out_len = i;
    return true;
}
