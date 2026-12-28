/* Fuzz target: APNG animation decoding (RFC-0049 §8). SPDX-License-Identifier: MIT */
#include "fuzz_image_anim.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    return lnv_fuzz_image_anim_(data, size, LNV_IMAGE_FORMAT_PNG, NULL);
}
