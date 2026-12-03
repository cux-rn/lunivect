/*
 * Fuzz target: lnv_image_info / lnv_image_decode on JPEG input (invariants in fuzz_image.h).
 * SPDX-License-Identifier: MIT
 */
#include "fuzz_image.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    return lnv_fuzz_image_(data, size, LNV_IMAGE_FORMAT_JPEG);
}
