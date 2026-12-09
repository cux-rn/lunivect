/*
 * libFuzzer target for Lunivect Layout v1 syntax (T3-LAY-01, RFC-0015).
 * SPDX-License-Identifier: MIT
 *
 * Verifies on arbitrary untrusted byte streams:
 * 1. Lexer & LL(2) parser never crash, OOB, stack-overflow, or leak;
 * 2. Lossless round-trip invariant: print(parse(data)) == data byte-for-byte;
 * 3. Incremental reparsing after single-byte edit matches full parse (tree hash & diagnostics);
 * 4. Formatter on error-free CSTs never crashes and is idempotent.
 */
#include "lnvl_syntax.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    const LnvAllocator *al = lnv_default_allocator();
    LnvlCst *cst = NULL;
    char *printed = NULL;
    size_t plen = 0u;

    /* Cap individual fuzz input to 64 KiB so every iteration runs well under 1 s. */
    if (size > 65536u) return 0;

    if (lnvl_parse(al, (const char *)data, size, LNVL_PARSE_DEFAULT, &cst) != LNV_OK || cst == NULL) {
        return 0;
    }

    /* Property 1: byte-exact lossless round-trip for ALL inputs (valid or invalid). */
    if (lnvl_cst_print(cst, al, &printed, &plen) == LNV_OK) {
        if (plen != size || (size > 0u && memcmp(printed, data, size) != 0)) {
            abort();
        }
        lnv_free(al, printed, plen + 1u, 1u);
    }

    /* Property 2: incremental single-byte edit == full parse. */
    if (size >= 4u) {
        LnvlTextEdit ed;
        LnvlCst *inc = NULL;
        LnvlCst *full = NULL;
        char ch = (char)data[0];
        ed.offset = ((uint32_t)data[1] * 257u + (uint32_t)data[2]) % (uint32_t)(size + 1u);
        ed.old_len = (ed.offset < (uint32_t)size && (data[3] & 1u) != 0u) ? 1u : 0u;
        ed.new_text = &ch;
        ed.new_len = (data[3] & 2u) != 0u ? 1u : 0u;

        if (lnvl_parse_incremental(cst, &ed, LNVL_PARSE_DEFAULT, &inc, NULL) == LNV_OK && inc != NULL) {
            LnvlStr s = lnvl_cst_source(inc);
            if (lnvl_parse(al, s.data, (size_t)s.len, LNVL_PARSE_DEFAULT, &full) == LNV_OK && full != NULL) {
                if (lnvl_cst_green_root(inc)->hash != lnvl_cst_green_root(full)->hash
                    || lnvl_cst_diag_count(inc) != lnvl_cst_diag_count(full)) {
                    abort();
                }
                lnvl_cst_destroy(full);
            }
            lnvl_cst_destroy(inc);
        }
    }

    /* Property 3: formatter idempotence on valid documents. */
    if (!lnvl_cst_has_errors(cst)) {
        char *f1 = NULL;
        size_t l1 = 0u;
        if (lnvl_format_cst(cst, NULL, al, &f1, &l1) == LNV_OK && f1 != NULL) {
            LnvlCst *c2 = NULL;
            if (lnvl_parse(al, f1, l1, LNVL_PARSE_DEFAULT, &c2) == LNV_OK && c2 != NULL) {
                if (!lnvl_cst_has_errors(c2)) {
                    char *f2 = NULL;
                    size_t l2 = 0u;
                    if (lnvl_format_cst(c2, NULL, al, &f2, &l2) == LNV_OK && f2 != NULL) {
                        if (l1 != l2 || (l1 > 0u && memcmp(f1, f2, l1) != 0)) {
                            abort();
                        }
                        lnv_free(al, f2, l2 + 1u, 1u);
                    }
                }
                lnvl_cst_destroy(c2);
            }
            lnv_free(al, f1, l1 + 1u, 1u);
        }
    }

    lnvl_cst_destroy(cst);
    return 0;
}
