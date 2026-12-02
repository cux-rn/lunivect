// Public headers must be usable from C++17 with extern "C" linkage.
// SPDX-License-Identifier: MIT
#include <lunivect.h>
#if defined(LNV_HAS_GPU)
#  include <lunivect/backend/gpu.h>
#endif

#include <cstdio>
#include <cstring>

int main()
{
    LnvContext *ctx = nullptr;
    LnvContextDesc desc = lnv_context_desc_default();
    if (lnv_context_create(&desc, &ctx) != LNV_OK) return 1;
    LnvVec v;
    lnv_vec_init(&v, lnv_context_allocator(ctx), sizeof(int), alignof(int));
    for (int i = 0; i < 10; ++i) {
        if (lnv_vec_push(&v, &i) != LNV_OK) return 2;
    }
    int ok = *LNV_VEC_AT(&v, int, 9) == 9;
#if defined(LNV_HAS_GPU)
    {
        const LnvGpuFormatInfo *info = lnv_gpu_format_info(LNV_GPU_FORMAT_RGBA8_UNORM);
        LnvGpuDevice *dev = nullptr;
        ok = ok && info != nullptr && info->bytes_per_pixel == 4 && sizeof(LnvGpuCmd) <= 64;
        /* no backend is compiled in yet: an explicit error, never a fake device */
        ok = ok && lnv_gpu_device_create(ctx, nullptr, &dev) == LNV_ERR_NOT_IMPLEMENTED && dev == nullptr;
    }
#endif
    lnv_vec_destroy(&v);
    lnv_context_destroy(ctx);
    std::printf("%s\n", lnv_build_info());
    return ok ? 0 : 3;
}
