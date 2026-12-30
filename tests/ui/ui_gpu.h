/*
 * Lunivect UI tests: the device for tests that look at pixels. One of the backends of this build, in software where there is one.
 * SPDX-License-Identifier: MIT
 */
#ifndef LNV_TESTS_UI_GPU_H
#define LNV_TESTS_UI_GPU_H

#include "lunivect/gpu.h"

/* Creating it fails where nothing can draw, and the test has nothing to look at. */
LNV_INLINE LnvGpuDeviceDesc ui_test_gpu_desc(void)
{
    LnvGpuDeviceDesc d = lnv_gpu_device_desc_default();
#if defined(LNV_GPU_HAS_D3D11)
    d.backend = LNV_GPU_BACKEND_D3D11;
    d.flags = LNV_GPU_DEVICE_SOFTWARE;
#elif defined(LNV_GPU_HAS_METAL)
    d.backend = LNV_GPU_BACKEND_METAL;   /* has no software device */
#elif defined(__ANDROID__)
    d.backend = LNV_GPU_BACKEND_AUTO;    /* nor has a phone, and it may have GLES 3 only */
#else
    d.backend = LNV_GPU_BACKEND_VULKAN;
    d.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
    return d;
}

#endif
