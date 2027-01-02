/* Uses the module Image, so that its notices have to come with the program. SPDX-License-Identifier: MIT */
#include "lunivect/image.h"

int app_smoke_late(void);

int app_smoke_late(void)
{
    static const unsigned char png[] = {0x89u, 'P', 'N', 'G', '\r', '\n', 0x1Au, '\n'};
    return lnv_image_detect(png, sizeof(png)) == LNV_IMAGE_FORMAT_PNG;
}
