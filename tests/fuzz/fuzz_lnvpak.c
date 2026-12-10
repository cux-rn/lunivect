/*
 * libFuzzer target: fuzz_lnvpak (T4-G2D-01, RFC-0020 §7, specs/lnvpak-format.md).
 *
 * Feeds arbitrary untrusted bytes to `lnv_pak_open_memory` (both raw and with header/TOC CRC +
 * total_size repaired so mutations penetrate deep into TOC parsing, canonical path validation,
 * overlap detection, lookup, sequential CRC streaming, seek, and zero-copy map). Asserts zero
 * memory leaks per input via LnvTrackingAllocator.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static uint32_t fuzz_rd_u32_(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t fuzz_rd_u64_(const uint8_t *p)
{
    return (uint64_t)fuzz_rd_u32_(p) | ((uint64_t)fuzz_rd_u32_(p + 4) << 32);
}

static void fuzz_wr_u32_(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void fuzz_wr_u64_(uint8_t *p, uint64_t v)
{
    fuzz_wr_u32_(p, (uint32_t)(v & 0xFFFFFFFFu));
    fuzz_wr_u32_(p + 4, (uint32_t)(v >> 32));
}

static void fuzz_exercise_pak_(LnvContext *ctx, const uint8_t *buf, size_t len)
{
    LnvPak *pak = NULL;
    if (lnv_pak_open_memory(ctx, buf, len, NULL, &pak) == LNV_OK && pak != NULL) {
        const LnvFileSystem *pfs = lnv_pak_as_file_system(pak);
        uint32_t n = lnv_pak_entry_count(pak);
        uint32_t cap = n < 8u ? n : 8u;
        uint32_t i;
        uint8_t scratch[512];
        for (i = 0u; i < cap; ++i) {
            LnvPakEntryInfo info;
            uint32_t found = 0u;
            size_t got = 0u;
            if (lnv_pak_entry_info(pak, i, &info) != LNV_OK) continue;
            (void)lnv_pak_find(pak, info.path, &found);
            if (info.unpacked_size <= sizeof(scratch)) {
                (void)lnv_pak_read_entry(pak, i, scratch, sizeof(scratch), &got);
            }
            if (pfs != NULL) {
                LnvFile *fh = NULL;
                if (pfs->open_read(pfs->user, info.path, &fh) == LNV_OK && fh != NULL) {
                    const void *mptr = NULL;
                    uint64_t msz = 0u;
                    if (pfs->map(pfs->user, fh, &mptr, &msz) == LNV_OK) {
                        pfs->unmap(pfs->user, mptr, msz);
                    }
                    (void)pfs->read(pfs->user, fh, scratch, 64u, &got);
                    (void)lnv_pak_file_crc_verified(fh);
                    if (info.unpacked_size > 0u) {
                        (void)pfs->seek(pfs->user, fh, info.unpacked_size / 2u);
                        (void)pfs->read(pfs->user, fh, scratch, 64u, &got);
                    }
                    pfs->close(pfs->user, fh);
                }
            }
        }
        lnv_pak_destroy(pak);
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    LnvTrackingAllocator tr;
    LnvContextDesc cd;
    LnvContext *ctx = NULL;
    LnvAllocStats st;

    if (size > 131072u) return 0;

    if (lnv_tracking_allocator_init(&tr, lnv_default_allocator()) != LNV_OK) return 0;
    memset(&cd, 0, sizeof(cd));
    cd.size = sizeof(cd);
    cd.allocator = &tr.iface;
    if (lnv_context_create(&cd, &ctx) != LNV_OK) {
        lnv_tracking_allocator_destroy(&tr);
        return 0;
    }

    /* 1. Exercise raw untrusted bytes directly. */
    fuzz_exercise_pak_(ctx, data, size);

    /* 2. Repair magic/total_size/toc_crc32c/header_crc32c on a copy so libFuzzer penetrates past
     *    the header CRC gate into TOC parsing, path validation, overlap checks, and VFS paths. */
    if (size >= 64u) {
        uint8_t *copy = (uint8_t *)malloc(size);
        if (copy != NULL) {
            static const uint8_t zeros[4] = {0u, 0u, 0u, 0u};
            uint64_t toc_off, toc_sz;
            uint32_t toc_crc = 0u, hdr_crc;
            memcpy(copy, data, size);
            copy[0] = 'L';
            copy[1] = 'N';
            copy[2] = 'V';
            copy[3] = 'P';
            copy[4] = 1u;
            copy[5] = 0u;
            copy[6] = 0u;
            copy[7] = 0u;
            fuzz_wr_u64_(copy + 16, (uint64_t)size);
            fuzz_wr_u32_(copy + 60, 0u);
            toc_off = fuzz_rd_u64_(copy + 24);
            toc_sz = fuzz_rd_u64_(copy + 32);
            if (toc_off <= (uint64_t)size && toc_sz <= (uint64_t)size - toc_off && toc_sz > 0u) {
                toc_crc = lnv_crc32c(copy + (size_t)toc_off, (size_t)toc_sz);
            }
            fuzz_wr_u32_(copy + 12, toc_crc);
            hdr_crc = lnv_crc32c_update(0u, copy, 56u);
            hdr_crc = lnv_crc32c_update(hdr_crc, zeros, 4u);
            hdr_crc = lnv_crc32c_update(hdr_crc, copy + 60, 4u);
            fuzz_wr_u32_(copy + 56, hdr_crc);
            fuzz_exercise_pak_(ctx, copy, size);
            free(copy);
        }
    }

    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &st);
    lnv_tracking_allocator_destroy(&tr);
    if (st.live_bytes != 0u || st.live_count != 0u) {
        abort();
    }
    return 0;
}
