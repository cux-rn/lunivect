/*
 * Fuzz target: BCP-47 locale text-direction helper.
 * The helper accepts a NUL-terminated string while libFuzzer provides (data, size), so the harness
 * copies at most 256 bytes into a bounded local array and appends a terminator.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/platform.h"

#include <stdlib.h>
#include <string.h>

#define LNV_LOCALE_FUZZ_MAX_INPUT 256u

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    char tag[LNV_LOCALE_FUZZ_MAX_INPUT + 1u];
    size_t copy_size = size;
    LnvLocaleTextDirection first;
    LnvLocaleTextDirection second;

    if (copy_size > LNV_LOCALE_FUZZ_MAX_INPUT) {
        copy_size = LNV_LOCALE_FUZZ_MAX_INPUT;
    }
    if (copy_size != 0u) {
        memcpy(tag, data, copy_size);
    }
    tag[copy_size] = '\0';

    first = lnv_locale_text_direction(tag);
    second = lnv_locale_text_direction(tag);
    if (first != second ||
        (first != LNV_LOCALE_DIRECTION_LTR && first != LNV_LOCALE_DIRECTION_RTL)) {
        abort();
    }
    return 0;
}
