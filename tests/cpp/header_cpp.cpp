// Public headers must be usable from C++17 with extern "C" linkage.
// SPDX-License-Identifier: MIT
#include <lunivect.h>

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
    lnv_vec_destroy(&v);
    lnv_context_destroy(ctx);
    std::printf("%s\n", lnv_build_info());
    return ok ? 0 : 3;
}
