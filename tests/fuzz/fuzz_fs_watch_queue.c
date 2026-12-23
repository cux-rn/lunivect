/*
 * Fuzz target: event queue of LnvFsWatch (RFC-0035 §4).
 * SPDX-License-Identifier: MIT
 *
 * The input is a list of file operations in a model file system, together with when their events reach the queue and
 * when the application polls and reads (tests/platform/fsw_model.h; the first byte selects debounce, queue limit,
 * IGNORE_HIDDEN and the events of Windows with and without types).
 *
 * Invariant (abort on violation): an application that only follows the events ends up with what is in the model file
 * system, and nothing stays in the queue.
 */
#include "fsw_model.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    LnvContext *ctx = NULL;
    int differences;
    if (size > 2048u) size = 2048u;
    if (lnv_context_create(NULL, &ctx) != LNV_OK) return 0;
    differences = fsw_model_run_(ctx, data, size, false, NULL);
    if (differences > 0) {
        (void)fsw_model_run_(ctx, data, size, true, NULL);
        abort();
    }
    lnv_context_destroy(ctx);
    return 0;
}
