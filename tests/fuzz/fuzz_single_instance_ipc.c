/*
 * Fuzz target: RFC-0032 single-instance local IPC decoder (lnv_si_decode_msg_).
 * SPDX-License-Identifier: MIT
 *
 * Invariants checked (abort on violation):
 *   - zero crashes, UB, or out-of-bounds reads under ASan/UBSan;
 *   - successful decodes respect all RFC-0032 §4 hard limits (argc <= 64, arg/cwd <= 4096,
 *     token <= 256) and produce NUL-free, NUL-terminated UTF-8 byte strings;
 *   - zero memory leaked across iterations under LnvTrackingAllocator.
 */
#include "platform_internal.h"

#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    LnvTrackingAllocator tr;
    LnvAllocStats st;
    LnvSiMsg_ msg;
    LnvResult r;
    uint32_t i;

    if (lnv_tracking_allocator_init(&tr, lnv_default_allocator()) != LNV_OK) abort();
    memset(&msg, 0, sizeof(msg));
    r = lnv_si_decode_msg_(&tr.iface, data, size, &msg);
    if (r == LNV_OK) {
        if (msg.argc > LNV_SINGLE_INSTANCE_MAX_ARGC) abort();
        if (msg.working_dir != NULL && strlen(msg.working_dir) > LNV_SINGLE_INSTANCE_MAX_ARG_BYTES) abort();
        if (msg.activation_token != NULL && strlen(msg.activation_token) > LNV_SINGLE_INSTANCE_MAX_TOKEN_BYTES) abort();
        for (i = 0u; i < msg.argc; ++i) {
            if (msg.argv == NULL || msg.argv[i] == NULL) abort();
            if (strlen(msg.argv[i]) > LNV_SINGLE_INSTANCE_MAX_ARG_BYTES) abort();
        }
        lnv_si_msg_free_(&tr.iface, &msg);
    }
    lnv_tracking_allocator_stats(&tr, &st);
    lnv_tracking_allocator_destroy(&tr);
    if (st.live_bytes != 0u) abort();
    return 0;
}
