/*
 * libFuzzer target for Lunivect Layout v1 binding compiler & bytecode verifier (T3-LAY-02, RFC-0015).
 * SPDX-License-Identifier: MIT
 *
 * Exercises three untrusted-input surfaces with zero crashes, OOB, timeouts, or leaks:
 * 1. Binding expression sub-parser + bytecode compiler (`lnvl_bind_compile`) under Repeat/Component scopes;
 * 2. Static bytecode verifier (`lnvl_bind_verify_bytecode`) on raw fuzzed bytecode slices;
 * 3. `.lnvlb` binary decoder (`lnvl_binary_decode`) on raw inputs AND on CRC/size-fixed copies so
 *    fuzzer mutations actually reach all section decoders and cross-section validators.
 */
#include "lnvl_binary.h"
#include "lnvl_bind.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static void put_u32le_(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    const LnvAllocator *al = lnv_default_allocator();
    const char *params[2] = { "title", "count" };
    LnvlBindCompileOpts opts;
    LnvlBindProg prog;
    LnvlBindError err;
    uint16_t max_stack = 0u;
    LnvlSemaDoc *bdoc = NULL;

    if (size > 65536u) return 0;

    /* 1. Fuzz binding expression compiler (oneway + twoway, Repeat + Component scope). */
    opts.mode = (size > 0u && (data[0] & 1u) != 0u) ? LNVL_BIND_MODE_TWOWAY : LNVL_BIND_MODE_ONEWAY;
    opts.data_context = (size > 0u && (data[0] & 2u) != 0u) ? "ctx" : NULL;
    opts.in_repeat = (size > 0u && (data[0] & 4u) != 0u);
    opts.repeat_items_path = opts.in_repeat ? "tracks" : NULL;
    opts.in_component = (size > 0u && (data[0] & 8u) != 0u);
    opts.param_names = params;
    opts.param_count = 2u;

    if (lnvl_bind_compile(al, (const char *)data, size, &opts, &prog, &err) == LNV_OK) {
        /* Every compiled program MUST pass the static verifier with stack <= 64! */
        if (lnvl_bind_verify_bytecode(prog.code, prog.code_len,
                                      prog.i64_count, prog.f64_count,
                                      prog.str_count, prog.dep_count,
                                      opts.in_component ? 2u : 0u, &max_stack) != LNV_OK
            || max_stack > LNVL_BIND_MAX_VM_STACK) {
            abort();
        }
        lnvl_bind_prog_destroy(al, &prog);
    }

    /* 2. Fuzz static bytecode verifier directly on arbitrary raw bytes. */
    if (size <= LNVL_BIND_MAX_BYTECODE) {
        (void)lnvl_bind_verify_bytecode(data, (uint32_t)size, 8u, 8u, 8u, 8u, 4u, &max_stack);
    }

    /* 3a. Fuzz untrusted .lnvlb binary decoder directly on raw bytes. */
    if (lnvl_binary_decode(data, size, al, &bdoc, NULL, 0u) == LNV_OK && bdoc != NULL) {
        lnvl_sema_doc_destroy(bdoc);
        bdoc = NULL;
    }

    /* 3b. Fix total_size [12..16) and CRC32C [24..28) on a copy so mutations penetrate section decoders. */
    if (size >= LNVLB_HEADER_SIZE) {
        uint8_t *copy = (uint8_t *)malloc(size);
        if (copy != NULL) {
            uint32_t crc;
            memcpy(copy, data, size);
            put_u32le_(copy + 12u, (uint32_t)size);
            memset(copy + 24u, 0, 4u);
            crc = lnvl_crc32c(copy, size);
            put_u32le_(copy + 24u, crc);
            if (lnvl_binary_decode(copy, size, al, &bdoc, NULL, 0u) == LNV_OK && bdoc != NULL) {
                lnvl_sema_doc_destroy(bdoc);
            }
            free(copy);
        }
    }

    return 0;
}
