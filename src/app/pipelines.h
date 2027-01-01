/*
 * What the driver has made of the pipelines, kept in a file for the next start (RFC-0060 section 5). App does it on Android with
 * Vulkan, where it is the longest part of the first frame; the tests compile it on every system.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_APP_PIPELINES_H
#define LUNIVECT_APP_PIPELINES_H

#include "lunivect/core.h"
#include "lunivect/gpu.h"

typedef struct LnvAppPipelines_ {
    LnvContext *ctx;
    LnvGpuDevice *device;       /* NULL: nothing is kept */
    LnvStrBuf folder;
    size_t known;               /* what the device had when it was last read or written */
    bool trying;                /* the mark is there: read, and no frame has been shown since */
} LnvAppPipelines_;

LNV_EXTERN_C_BEGIN
/* After the device, before its first pipeline. Reads <folder>/pipelines.bin if the last try with it has shown a frame. What fails
 * here costs time and nothing else: nobody has to look. All zero is closed. */
void lnv_app_pipelines_open_(LnvAppPipelines_ *p, LnvContext *ctx, LnvGpuDevice *device, const char *folder);
/* A frame has been given to the screen. */
void lnv_app_pipelines_shown_(LnvAppPipelines_ *p);
/* On the way to the background, with the GPU idle: writes the file if there are new pipelines. */
void lnv_app_pipelines_keep_(LnvAppPipelines_ *p);
void lnv_app_pipelines_close_(LnvAppPipelines_ *p);
LNV_EXTERN_C_END

#endif /* LUNIVECT_APP_PIPELINES_H */
