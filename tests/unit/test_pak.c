/*
 * Lunivect Core - .lnvpak v1 archive reader, LnvFileSystem adapter (seek/map/streaming CRC),
 * and builder unit tests (RFC-0020 §7, specs/lnvpak-format.md).
 * SPDX-License-Identifier: MIT
 */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#  define _POSIX_C_SOURCE 200809L
#endif
#include "files_fixture.h"
#include "lnv_test.h"
#include "lunivect/core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#else
#  include <signal.h>
#  include <sys/resource.h>
#endif

/* ==== Helpers ============================================================================ */

static void wr_u16_(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void wr_u32_(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void wr_u64_(uint8_t *p, uint64_t v)
{
    wr_u32_(p, (uint32_t)(v & 0xFFFFFFFFu));
    wr_u32_(p + 4, (uint32_t)(v >> 32));
}

static uint32_t rd_u32_(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd_u64_(const uint8_t *p)
{
    return (uint64_t)rd_u32_(p) | ((uint64_t)rd_u32_(p + 4) << 32);
}

static void recompute_pak_crcs_(uint8_t *buf, size_t size)
{
    uint64_t toc_off, toc_sz;
    uint32_t toc_crc = 0u, hdr_crc;
    static const uint8_t zeros[4] = {0u, 0u, 0u, 0u};
    if (size < 64u) return;
    toc_off = rd_u64_(buf + 24);
    toc_sz = rd_u64_(buf + 32);
    if (toc_off <= size && toc_sz <= size - toc_off && toc_sz > 0u) {
        toc_crc = lnv_crc32c(buf + (size_t)toc_off, (size_t)toc_sz);
    }
    wr_u32_(buf + 12, toc_crc);
    hdr_crc = lnv_crc32c_update(0u, buf, 56u);
    hdr_crc = lnv_crc32c_update(hdr_crc, zeros, 4u);
    hdr_crc = lnv_crc32c_update(hdr_crc, buf + 60, 4u);
    wr_u32_(buf + 56, hdr_crc);
}

static LnvContext *make_tracked_ctx_(LnvTrackingAllocator *tr)
{
    LnvContextDesc cd;
    LnvContext *ctx = NULL;
    lnv_tracking_allocator_init(tr, lnv_default_allocator());
    memset(&cd, 0, sizeof(cd));
    cd.size = sizeof(cd);
    cd.allocator = &tr->iface;
    if (lnv_context_create(&cd, &ctx) != LNV_OK) {
        lnv_test_fail(__FILE__, __LINE__, "lnv_context_create failed");
        return NULL;
    }
    return ctx;
}

static void destroy_tracked_ctx_(LnvContext *ctx, LnvTrackingAllocator *tr)
{
    LnvAllocStats st;
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(tr, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(tr);
}

/* Custom in-memory LnvFileSystem for testing streaming-only (seek, no map) and forward-only (no seek, no map). */
typedef struct MemVfs_ {
    const uint8_t *data;
    size_t         size;
    LnvFileSystem  iface;
} MemVfs_;

typedef struct MemVfsFile_ {
    size_t pos;
} MemVfsFile_;

static LnvResult memvfs_open_(void *user, const char *path, LnvFile **out_file)
{
    MemVfsFile_ *f;
    LNV_UNUSED(user);
    LNV_UNUSED(path);
    f = (MemVfsFile_ *)lnv_alloc(lnv_default_allocator(), sizeof(MemVfsFile_), LNV_ALIGNOF(MemVfsFile_));
    if (f == NULL) return LNV_ERR_OUT_OF_MEMORY;
    f->pos = 0u;
    *out_file = (LnvFile *)(void *)f;
    return LNV_OK;
}

static LnvResult memvfs_read_(void *user, LnvFile *file, void *dst, size_t size, size_t *out_read)
{
    const MemVfs_ *v = (const MemVfs_ *)user;
    MemVfsFile_ *f = (MemVfsFile_ *)(void *)file;
    size_t avail = f->pos < v->size ? (v->size - f->pos) : 0u;
    size_t n = size < avail ? size : avail;
    if (n > 0u) {
        memcpy(dst, v->data + f->pos, n);
        f->pos += n;
    }
    *out_read = n;
    return LNV_OK;
}

static LnvResult memvfs_size_(void *user, LnvFile *file, uint64_t *out_size)
{
    const MemVfs_ *v = (const MemVfs_ *)user;
    LNV_UNUSED(file);
    *out_size = (uint64_t)v->size;
    return LNV_OK;
}

static void memvfs_close_(void *user, LnvFile *file)
{
    LNV_UNUSED(user);
    if (file != NULL) {
        lnv_free(lnv_default_allocator(), file, sizeof(MemVfsFile_), LNV_ALIGNOF(MemVfsFile_));
    }
}

static LnvResult memvfs_seek_(void *user, LnvFile *file, uint64_t offset)
{
    const MemVfs_ *v = (const MemVfs_ *)user;
    MemVfsFile_ *f = (MemVfsFile_ *)(void *)file;
    if (offset > (uint64_t)v->size) return LNV_ERR_INVALID_ARGUMENT;
    f->pos = (size_t)offset;
    return LNV_OK;
}

static void memvfs_init_(MemVfs_ *v, const uint8_t *data, size_t size, bool allow_seek)
{
    memset(v, 0, sizeof(*v));
    v->data = data;
    v->size = size;
    v->iface = lnv_file_system_init();
    v->iface.open_read = memvfs_open_;
    v->iface.read = memvfs_read_;
    v->iface.file_size = memvfs_size_;
    v->iface.close = memvfs_close_;
    v->iface.user = v;
    v->iface.seek = allow_seek ? memvfs_seek_ : NULL;
}

/* ==== Tests ============================================================================== */

static void test_pak_empty_archive(void)
{
    LnvTrackingAllocator tr;
    LnvContext *ctx = make_tracked_ctx_(&tr);
    LnvPakBuilder *b = NULL;
    LnvPak *pak = NULL;
    uint8_t *bytes = NULL;
    size_t sz = 0u;
    uint32_t idx = 0u;
    const char *tmp_path = "lnv_test_empty.lnvpak";

    LNV_CHECK_OK(lnv_pak_builder_create(ctx, &b));
    LNV_CHECK_OK(lnv_pak_builder_write_memory(b, &tr.iface, &bytes, &sz));
    LNV_CHECK_EQ_U64(sz, 64u);
    LNV_CHECK(memcmp(bytes, "LNVP", 4u) == 0);
    LNV_CHECK_OK(lnv_pak_open_memory(ctx, bytes, sz, NULL, &pak));
    LNV_CHECK_EQ_U64(lnv_pak_entry_count(pak), 0u);
    LNV_CHECK_EQ_INT(lnv_pak_find(pak, "any.txt", &idx), LNV_ERR_NOT_FOUND);
    lnv_pak_destroy(pak);
    lnv_free(&tr.iface, bytes, sz, 1u);

    /* File round-trip for empty archive */
    LNV_CHECK_OK(lnv_pak_builder_write_file(b, tmp_path));
    LNV_CHECK_OK(lnv_pak_open_fs(ctx, NULL, tmp_path, NULL, &pak));
    LNV_CHECK_EQ_U64(lnv_pak_entry_count(pak), 0u);
    lnv_pak_destroy(pak);
    (void)remove(tmp_path);

    lnv_pak_builder_destroy(b);
    destroy_tracked_ctx_(ctx, &tr);
}

static void test_pak_builder_and_roundtrip(void)
{
    LnvTrackingAllocator tr;
    LnvContext *ctx = make_tracked_ctx_(&tr);
    LnvPakBuilder *b = NULL;
    LnvPak *pak = NULL;
    LnvFileSystem *dfs = NULL;
    uint8_t *bytes = NULL;
    size_t sz = 0u;
    const char *tmp_path = "lnv_test_roundtrip.lnvpak";
    const char *utf8_path = "assets/\xE4\xB8\xAD\xE6\x96\x87/\xF0\x9F\x8E\xB5.bin";
    const char *payload_a = "Hello Lunivect Pak!";
    uint8_t payload_b[137];
    uint8_t out_buf[256];
    size_t got = 0u, i;
    uint32_t idx = 0u;
    LnvPakEntryInfo info;

    for (i = 0u; i < sizeof(payload_b); ++i) payload_b[i] = (uint8_t)((i * 37u + 13u) & 0xFFu);

    LNV_CHECK_OK(lnv_pak_builder_create(ctx, &b));
    LNV_CHECK_OK(lnv_pak_builder_add_bytes(b, "z/last.txt", LNV_PAK_ASSET_DATA, payload_a, strlen(payload_a)));
    LNV_CHECK_OK(lnv_pak_builder_add_bytes(b, "a/empty.dat", LNV_PAK_ASSET_RAW, NULL, 0u));
    LNV_CHECK_OK(lnv_pak_builder_add_bytes(b, "a/empty2.dat", 99u, NULL, 0u)); /* unknown kind -> RAW */
    LNV_CHECK_OK(lnv_pak_builder_add_bytes(b, utf8_path, LNV_PAK_ASSET_AUDIO, payload_b, sizeof(payload_b)));

    /* Memory round-trip (borrowed + copied) */
    LNV_CHECK_OK(lnv_pak_builder_write_memory(b, &tr.iface, &bytes, &sz));
    {
        LnvPakOpenDesc od;
        memset(&od, 0, sizeof(od));
        od.size = sizeof(od);
        od.copy_memory = true;
        LNV_CHECK_OK(lnv_pak_open_memory(ctx, bytes, sz, &od, &pak));
    }
    /* Free caller buffer early to prove copy_memory took ownership */
    lnv_free(&tr.iface, bytes, sz, 1u);
    bytes = NULL;

    LNV_CHECK_EQ_U64(lnv_pak_entry_count(pak), 4u);
    LNV_CHECK_OK(lnv_pak_find(pak, "z/last.txt", &idx));
    LNV_CHECK_OK(lnv_pak_entry_info(pak, idx, &info));
    LNV_CHECK_EQ_U64(info.unpacked_size, strlen(payload_a));
    LNV_CHECK_EQ_U64(info.crc32c, lnv_crc32c(payload_a, strlen(payload_a)));
    LNV_CHECK_EQ_U64(info.asset_kind, LNV_PAK_ASSET_DATA);
    LNV_CHECK_EQ_INT(lnv_pak_read_entry(pak, idx, out_buf, 4u, &got), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_OK(lnv_pak_read_entry(pak, idx, out_buf, sizeof(out_buf), &got));
    LNV_CHECK(got == strlen(payload_a) && memcmp(out_buf, payload_a, got) == 0);

    /* Case-sensitive lookup */
    LNV_CHECK_EQ_INT(lnv_pak_find(pak, "Z/LAST.TXT", &idx), LNV_ERR_NOT_FOUND);

    /* Unknown asset_kind normalized to LNV_PAK_ASSET_RAW */
    LNV_CHECK_OK(lnv_pak_find(pak, "a/empty2.dat", &idx));
    LNV_CHECK_OK(lnv_pak_entry_info(pak, idx, &info));
    LNV_CHECK_EQ_U64(info.asset_kind, LNV_PAK_ASSET_RAW);
    LNV_CHECK_EQ_U64(info.unpacked_size, 0u);
    LNV_CHECK_OK(lnv_pak_read_entry(pak, idx, NULL, 0u, &got));
    LNV_CHECK_EQ_U64(got, 0u);

    /* UTF-8 CJK + emoji path */
    LNV_CHECK_OK(lnv_pak_find(pak, utf8_path, &idx));
    LNV_CHECK_OK(lnv_pak_read_entry(pak, idx, out_buf, sizeof(out_buf), &got));
    LNV_CHECK(got == sizeof(payload_b) && memcmp(out_buf, payload_b, sizeof(payload_b)) == 0);
    lnv_pak_destroy(pak);

    /* Write to native file and open through directory-rooted file system */
    LNV_CHECK_OK(lnv_pak_builder_write_file(b, tmp_path));
    LNV_CHECK_OK(lnv_dir_file_system_create(&tr.iface, ".", &dfs));
    LNV_CHECK_OK(lnv_pak_open_fs(ctx, dfs, tmp_path, NULL, &pak));
    LNV_CHECK_EQ_U64(lnv_pak_entry_count(pak), 4u);
    LNV_CHECK_OK(lnv_pak_find(pak, utf8_path, &idx));
    LNV_CHECK_OK(lnv_pak_read_entry(pak, idx, out_buf, sizeof(out_buf), &got));
    LNV_CHECK(got == sizeof(payload_b) && memcmp(out_buf, payload_b, sizeof(payload_b)) == 0);
    lnv_pak_destroy(pak);
    lnv_dir_file_system_destroy(dfs);
    (void)remove(tmp_path);

    lnv_pak_builder_destroy(b);
    destroy_tracked_ctx_(ctx, &tr);
}

static void test_pak_builder_rejects_bad_paths_and_case_collision(void)
{
    LnvTrackingAllocator tr;
    LnvContext *ctx = make_tracked_ctx_(&tr);
    LnvPakBuilder *b = NULL;
    char long_path[LNV_PAK_MAX_PATH_LEN + 2u];
    const char *bad_paths[] = {
        "",
        "/leading.txt",
        "trailing/",
        "a//b.txt",
        ".",
        "..",
        "a/./b.txt",
        "a/../b.txt",
        "a\\b.txt",
        "C:/win.txt",
        "bad\x01" "ctrl.txt",
        "bad\x7F" "del.txt",
        "\xFF\xFE/bad_utf8.txt"
    };
    size_t i;

    LNV_CHECK_OK(lnv_pak_builder_create(ctx, &b));
    for (i = 0u; i < LNV_ARRAY_COUNT(bad_paths); ++i) {
        LNV_CHECK_EQ_INT(lnv_pak_builder_add_bytes(b, bad_paths[i], 0u, "x", 1u), LNV_ERR_INVALID_ARGUMENT);
    }
    memset(long_path, 'a', LNV_PAK_MAX_PATH_LEN + 1u);
    long_path[LNV_PAK_MAX_PATH_LEN + 1u] = '\0';
    LNV_CHECK_EQ_INT(lnv_pak_builder_add_bytes(b, long_path, 0u, "x", 1u), LNV_ERR_INVALID_ARGUMENT);

    /* Exact duplicate & ASCII case collision */
    LNV_CHECK_OK(lnv_pak_builder_add_bytes(b, "UI/Icon.png", LNV_PAK_ASSET_IMAGE, "abc", 3u));
    LNV_CHECK_EQ_INT(lnv_pak_builder_add_bytes(b, "UI/Icon.png", LNV_PAK_ASSET_IMAGE, "abc", 3u),
                     LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_pak_builder_add_bytes(b, "ui/icon.png", LNV_PAK_ASSET_IMAGE, "abc", 3u),
                     LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_pak_builder_add_bytes(b, "Ui/iCoN.PnG", LNV_PAK_ASSET_IMAGE, "abc", 3u),
                     LNV_ERR_INVALID_ARGUMENT);

    lnv_pak_builder_destroy(b);
    destroy_tracked_ctx_(ctx, &tr);
}

static void test_pak_vfs_streaming_crc_and_seek(void)
{
    LnvTrackingAllocator tr;
    LnvContext *ctx = make_tracked_ctx_(&tr);
    LnvPakBuilder *b = NULL;
    LnvPak *pak = NULL;
    const LnvFileSystem *pfs = NULL;
    LnvFile *fh = NULL;
    uint8_t *bytes = NULL;
    size_t sz = 0u, got = 0u;
    uint64_t fsz = 0u;
    const char *msg = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
    char buf[128];
    LnvPakOpenDesc skip_desc;

    LNV_CHECK_OK(lnv_pak_builder_create(ctx, &b));
    LNV_CHECK_OK(lnv_pak_builder_add_bytes(b, "stream/msg.txt", LNV_PAK_ASSET_DATA, msg, strlen(msg)));
    LNV_CHECK_OK(lnv_pak_builder_add_bytes(b, "stream/empty.txt", LNV_PAK_ASSET_DATA, NULL, 0u));
    LNV_CHECK_OK(lnv_pak_builder_write_memory(b, &tr.iface, &bytes, &sz));
    lnv_pak_builder_destroy(b);

    /* 1. Intact archive: sequential chunked read verifies CRC at exact EOF */
    LNV_CHECK_OK(lnv_pak_open_memory(ctx, bytes, sz, NULL, &pak));
    pfs = lnv_pak_as_file_system(pak);
    LNV_REQUIRE(pfs != NULL && pfs->seek != NULL && pfs->map != NULL);
    LNV_CHECK(!lnv_pak_file_crc_verified(NULL));

    LNV_CHECK_OK(pfs->open_read(pfs->user, "stream/msg.txt", &fh));
    LNV_CHECK_OK(pfs->file_size(pfs->user, fh, &fsz));
    LNV_CHECK_EQ_U64(fsz, strlen(msg));
    LNV_CHECK(!lnv_pak_file_crc_verified(fh));

    LNV_CHECK_OK(pfs->read(pfs->user, fh, buf, 10u, &got));
    LNV_CHECK(got == 10u && memcmp(buf, msg, 10u) == 0);
    LNV_CHECK(!lnv_pak_file_crc_verified(fh)); /* mid-stream */

    LNV_CHECK_OK(pfs->read(pfs->user, fh, buf + 10, 100u, &got));
    LNV_CHECK(got == strlen(msg) - 10u && memcmp(buf, msg, strlen(msg)) == 0);
    LNV_CHECK(lnv_pak_file_crc_verified(fh)); /* reached EOF sequentially and matched CRC */

    /* Calling seek at EOF immediately clears crc_verified */
    LNV_CHECK_OK(pfs->seek(pfs->user, fh, 5u));
    LNV_CHECK(!lnv_pak_file_crc_verified(fh));
    LNV_CHECK_OK(pfs->read(pfs->user, fh, buf, 5u, &got));
    LNV_CHECK(got == 5u && memcmp(buf, msg + 5, 5u) == 0);
    /* Seek out of range fails without moving cursor (currently at offset 10) */
    LNV_CHECK_EQ_INT(pfs->seek(pfs->user, fh, fsz + 1u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(pfs->read(pfs->user, fh, buf, 4u, &got));
    LNV_CHECK(got == 4u && memcmp(buf, msg + 10, 4u) == 0);
    pfs->close(pfs->user, fh);

    /* Empty entry sequential EOF verifies CRC */
    LNV_CHECK_OK(pfs->open_read(pfs->user, "stream/empty.txt", &fh));
    LNV_CHECK(!lnv_pak_file_crc_verified(fh));
    LNV_CHECK_OK(pfs->read(pfs->user, fh, buf, 8u, &got));
    LNV_CHECK_EQ_U64(got, 0u);
    LNV_CHECK(lnv_pak_file_crc_verified(fh));
    pfs->close(pfs->user, fh);
    lnv_pak_destroy(pak);

    /* 2. Corrupt 1 byte inside payload (offset 64 is first payload byte) without touching header/TOC */
    bytes[64 + 20] ^= 0xFFu;
    LNV_CHECK_OK(lnv_pak_open_memory(ctx, bytes, sz, NULL, &pak));
    pfs = lnv_pak_as_file_system(pak);

    /* open_read MUST NOT pre-read; first chunk succeeds; final chunk reaching EOF returns INVALID_DATA */
    LNV_CHECK_OK(pfs->open_read(pfs->user, "stream/msg.txt", &fh));
    LNV_CHECK_OK(pfs->read(pfs->user, fh, buf, 10u, &got));
    LNV_CHECK_EQ_U64(got, 10u);
    LNV_CHECK_EQ_INT(pfs->read(pfs->user, fh, buf + 10, 100u, &got), LNV_ERR_INVALID_DATA);
    LNV_CHECK(!lnv_pak_file_crc_verified(fh));
    pfs->close(pfs->user, fh);

    /* Seeking stops CRC tracking so reads succeed and honestly report crc_verified == false */
    LNV_CHECK_OK(pfs->open_read(pfs->user, "stream/msg.txt", &fh));
    LNV_CHECK_OK(pfs->seek(pfs->user, fh, 0u));
    LNV_CHECK_OK(pfs->read(pfs->user, fh, buf, 100u, &got));
    LNV_CHECK_EQ_U64(got, strlen(msg));
    LNV_CHECK(!lnv_pak_file_crc_verified(fh));
    pfs->close(pfs->user, fh);

    /* Full read_entry and map both detect corruption */
    {
        uint32_t msg_idx = 0u;
        LNV_CHECK_OK(lnv_pak_find(pak, "stream/msg.txt", &msg_idx));
        LNV_CHECK_EQ_INT(lnv_pak_read_entry(pak, msg_idx, buf, sizeof(buf), &got), LNV_ERR_INVALID_DATA);
    }
    {
        const void *mptr = NULL;
        uint64_t msz = 0u;
        LNV_CHECK_OK(pfs->open_read(pfs->user, "stream/msg.txt", &fh));
        LNV_CHECK_EQ_INT(pfs->map(pfs->user, fh, &mptr, &msz), LNV_ERR_INVALID_DATA);
        pfs->close(pfs->user, fh);
    }
    lnv_pak_destroy(pak);

    /* 3. LNV_PAK_SKIP_ENTRY_CRC allows corrupted payload reads/maps with crc_verified == false */
    memset(&skip_desc, 0, sizeof(skip_desc));
    skip_desc.size = sizeof(skip_desc);
    skip_desc.flags = LNV_PAK_SKIP_ENTRY_CRC;
    LNV_CHECK_OK(lnv_pak_open_memory(ctx, bytes, sz, &skip_desc, &pak));
    pfs = lnv_pak_as_file_system(pak);
    LNV_CHECK_OK(pfs->open_read(pfs->user, "stream/msg.txt", &fh));
    LNV_CHECK_OK(pfs->read(pfs->user, fh, buf, 100u, &got));
    LNV_CHECK_EQ_U64(got, strlen(msg));
    LNV_CHECK(!lnv_pak_file_crc_verified(fh));
    {
        const void *mptr = NULL;
        uint64_t msz = 0u;
        LNV_CHECK_OK(pfs->map(pfs->user, fh, &mptr, &msz));
        LNV_CHECK(mptr == bytes + 64 && msz == strlen(msg));
        pfs->unmap(pfs->user, mptr, msz);
    }
    pfs->close(pfs->user, fh);
    lnv_pak_destroy(pak);

    lnv_free(&tr.iface, bytes, sz, 1u);
    destroy_tracked_ctx_(ctx, &tr);
}

typedef struct StreamWorkerCtx_ {
    const LnvPak *pak;
    const char   *path;
    const uint8_t *expected;
    size_t        expected_len;
    int           ok;
} StreamWorkerCtx_;

static void stream_worker_fn_(void *user)
{
    StreamWorkerCtx_ *w = (StreamWorkerCtx_ *)user;
    const LnvFileSystem *pfs = lnv_pak_as_file_system(w->pak);
    uint8_t buf[256];
    int iter;
    w->ok = 1;
    for (iter = 0; iter < 64; ++iter) {
        LnvFile *fh = NULL;
        size_t pos = 0u, got = 0u;
        if (pfs->open_read(pfs->user, w->path, &fh) != LNV_OK) { w->ok = 0; return; }
        while (pos < w->expected_len) {
            size_t step = 17u;
            if (pfs->read(pfs->user, fh, buf + pos, step, &got) != LNV_OK) {
                pfs->close(pfs->user, fh);
                w->ok = 0;
                return;
            }
            if (got == 0u) break;
            pos += got;
        }
        if (pos != w->expected_len || memcmp(buf, w->expected, w->expected_len) != 0 ||
            !lnv_pak_file_crc_verified(fh)) {
            pfs->close(pfs->user, fh);
            w->ok = 0;
            return;
        }
        pfs->close(pfs->user, fh);
    }
}

static void test_pak_vfs_map_zero_copy_and_stream_fallback(void)
{
    LnvTrackingAllocator tr;
    LnvContext *ctx = make_tracked_ctx_(&tr);
    LnvPakBuilder *b = NULL;
    LnvPak *pak = NULL;
    uint8_t *bytes = NULL;
    size_t sz = 0u, i;
    uint8_t a_data[120], b_data[95];
    MemVfs_ stream_vfs, forward_vfs;
    LnvFileView view;

    for (i = 0u; i < sizeof(a_data); ++i) a_data[i] = (uint8_t)(i ^ 0x5Au);
    for (i = 0u; i < sizeof(b_data); ++i) b_data[i] = (uint8_t)(i * 7u + 3u);

    LNV_CHECK_OK(lnv_pak_builder_create(ctx, &b));
    LNV_CHECK_OK(lnv_pak_builder_add_bytes(b, "res/a.bin", LNV_PAK_ASSET_DATA, a_data, sizeof(a_data)));
    LNV_CHECK_OK(lnv_pak_builder_add_bytes(b, "res/b.bin", LNV_PAK_ASSET_DATA, b_data, sizeof(b_data)));
    LNV_CHECK_OK(lnv_pak_builder_add_bytes(b, "res/empty.bin", LNV_PAK_ASSET_RAW, NULL, 0u));
    LNV_CHECK_OK(lnv_pak_builder_write_memory(b, &tr.iface, &bytes, &sz));
    lnv_pak_builder_destroy(b);

    /* 1. Borrowed memory pak: map returns exact zero-copy pointer inside caller's buffer */
    LNV_CHECK_OK(lnv_pak_open_memory(ctx, bytes, sz, NULL, &pak));
    LNV_CHECK_OK(lnv_fs_view_open(lnv_pak_as_file_system(pak), "res/a.bin", LNV_FS_VIEW_MAP, &tr.iface, 4096u, &view));
    LNV_CHECK(view.mapped_ && view.size == sizeof(a_data));
    LNV_CHECK((const uint8_t *)view.data >= bytes + 64 && (const uint8_t *)view.data < bytes + sz);
    LNV_CHECK(memcmp(view.data, a_data, sizeof(a_data)) == 0);
    lnv_fs_view_close(&view);
    /* Empty entry map through lnv_fs_view_open */
    LNV_CHECK_OK(lnv_fs_view_open(lnv_pak_as_file_system(pak), "res/empty.bin", LNV_FS_VIEW_MAP, &tr.iface, 4096u, &view));
    LNV_CHECK(view.data != NULL && view.size == 0u);
    lnv_fs_view_close(&view);
    lnv_pak_destroy(pak);

    /* 2. Streaming-only FS (seek != NULL, map == NULL): pfs->map == NULL, view falls back to copy,
     *    and 4 concurrent threads read simultaneously without race (TSan). */
    memvfs_init_(&stream_vfs, bytes, sz, true);
    LNV_CHECK_OK(lnv_pak_open_fs(ctx, &stream_vfs.iface, "virtual.lnvpak", NULL, &pak));
    {
        const LnvFileSystem *pfs = lnv_pak_as_file_system(pak);
        LNV_CHECK(pfs->map == NULL && pfs->unmap == NULL && pfs->seek != NULL);

        /* lnv_fs_view_open falls back to heap copy cleanly */
        LNV_CHECK_OK(lnv_fs_view_open(pfs, "res/b.bin", LNV_FS_VIEW_MAP, &tr.iface, 4096u, &view));
        LNV_CHECK(!view.mapped_ && view.size == sizeof(b_data) && memcmp(view.data, b_data, sizeof(b_data)) == 0);
        lnv_fs_view_close(&view);

        /* 4 concurrent threads reading from the same streaming LnvPak */
        {
            LnvThread *threads[4];
            StreamWorkerCtx_ wctx[4];
            int t;
            for (t = 0; t < 4; ++t) {
                wctx[t].pak = pak;
                wctx[t].path = (t & 1) ? "res/b.bin" : "res/a.bin";
                wctx[t].expected = (t & 1) ? b_data : a_data;
                wctx[t].expected_len = (t & 1) ? sizeof(b_data) : sizeof(a_data);
                wctx[t].ok = 0;
                LNV_CHECK_OK(lnv_thread_create(&tr.iface, stream_worker_fn_, &wctx[t], "pak-worker", &threads[t]));
            }
            for (t = 0; t < 4; ++t) {
                lnv_thread_join(threads[t]);
                LNV_CHECK(wctx[t].ok == 1);
            }
        }
    }
    lnv_pak_destroy(pak);

    /* 3. Forward-only FS (map == NULL, seek == NULL): buffered into owned memory, zero-copy map works */
    memvfs_init_(&forward_vfs, bytes, sz, false);
    LNV_CHECK_OK(lnv_pak_open_fs(ctx, &forward_vfs.iface, "forward.lnvpak", NULL, &pak));
    LNV_CHECK_OK(lnv_fs_view_open(lnv_pak_as_file_system(pak), "res/a.bin", LNV_FS_VIEW_MAP, &tr.iface, 4096u, &view));
    LNV_CHECK(view.mapped_ && view.size == sizeof(a_data) && memcmp(view.data, a_data, sizeof(a_data)) == 0);
    lnv_fs_view_close(&view);
    lnv_pak_destroy(pak);

    lnv_free(&tr.iface, bytes, sz, 1u);
    destroy_tracked_ctx_(ctx, &tr);
}

static void test_pak_untrusted_rejection(void)
{
    LnvTrackingAllocator tr;
    LnvContext *ctx = make_tracked_ctx_(&tr);
    LnvPakBuilder *b = NULL;
    LnvPak *pak = NULL;
    uint8_t *base = NULL;
    uint8_t *mut = NULL;
    size_t sz = 0u;
    uint64_t toc_off, ppo;

    LNV_CHECK_OK(lnv_pak_builder_create(ctx, &b));
    LNV_CHECK_OK(lnv_pak_builder_add_bytes(b, "alpha/one.bin", LNV_PAK_ASSET_DATA, "0123456789", 10u));
    LNV_CHECK_OK(lnv_pak_builder_add_bytes(b, "beta/two.bin", LNV_PAK_ASSET_DATA, "abcdefghij", 10u));
    LNV_CHECK_OK(lnv_pak_builder_write_memory(b, &tr.iface, &base, &sz));
    lnv_pak_builder_destroy(b);

    toc_off = rd_u64_(base + 24);
    ppo = rd_u64_(base + 40);
    mut = (uint8_t *)lnv_alloc(&tr.iface, sz, 1u);
    LNV_REQUIRE(mut != NULL);

    /* Truncated < 64 B */
    LNV_CHECK_EQ_INT(lnv_pak_open_memory(ctx, base, 63u, NULL, &pak), LNV_ERR_INVALID_DATA);

    /* Bad magic */
    memcpy(mut, base, sz);
    mut[0] = 'X';
    LNV_CHECK_EQ_INT(lnv_pak_open_memory(ctx, mut, sz, NULL, &pak), LNV_ERR_INVALID_DATA);

    /* Unsupported version */
    memcpy(mut, base, sz);
    wr_u16_(mut + 4, 2u);
    LNV_CHECK_EQ_INT(lnv_pak_open_memory(ctx, mut, sz, NULL, &pak), LNV_ERR_UNSUPPORTED);

    /* Unsupported header flags */
    memcpy(mut, base, sz);
    wr_u16_(mut + 6, 1u);
    LNV_CHECK_EQ_INT(lnv_pak_open_memory(ctx, mut, sz, NULL, &pak), LNV_ERR_UNSUPPORTED);

    /* Non-zero header reserved */
    memcpy(mut, base, sz);
    wr_u32_(mut + 60, 1u);
    LNV_CHECK_EQ_INT(lnv_pak_open_memory(ctx, mut, sz, NULL, &pak), LNV_ERR_INVALID_DATA);

    /* Corrupted header CRC */
    memcpy(mut, base, sz);
    mut[56] ^= 1u;
    LNV_CHECK_EQ_INT(lnv_pak_open_memory(ctx, mut, sz, NULL, &pak), LNV_ERR_INVALID_DATA);

    /* Corrupted TOC CRC */
    memcpy(mut, base, sz);
    mut[12] ^= 1u;
    {
        static const uint8_t z[4] = {0u};
        uint32_t hc = lnv_crc32c_update(lnv_crc32c_update(lnv_crc32c_update(0u, mut, 56u), z, 4u), mut + 60, 4u);
        wr_u32_(mut + 56, hc);
    }
    LNV_CHECK_EQ_INT(lnv_pak_open_memory(ctx, mut, sz, NULL, &pak), LNV_ERR_INVALID_DATA);

    /* path_pool_offset != toc_offset + entry_count * 48 */
    memcpy(mut, base, sz);
    wr_u64_(mut + 40, ppo + 4u);
    wr_u64_(mut + 48, rd_u64_(mut + 48) - 4u);
    recompute_pak_crcs_(mut, sz);
    LNV_CHECK_EQ_INT(lnv_pak_open_memory(ctx, mut, sz, NULL, &pak), LNV_ERR_INVALID_DATA);

    /* Non-zero compression -> UNSUPPORTED */
    memcpy(mut, base, sz);
    mut[(size_t)toc_off + 44] = 1u;
    recompute_pak_crcs_(mut, sz);
    LNV_CHECK_EQ_INT(lnv_pak_open_memory(ctx, mut, sz, NULL, &pak), LNV_ERR_UNSUPPORTED);

    /* Non-zero TOC reserved -> INVALID_DATA */
    memcpy(mut, base, sz);
    wr_u16_(mut + (size_t)toc_off + 46, 1u);
    recompute_pak_crcs_(mut, sz);
    LNV_CHECK_EQ_INT(lnv_pak_open_memory(ctx, mut, sz, NULL, &pak), LNV_ERR_INVALID_DATA);

    /* stored_size != unpacked_size -> INVALID_DATA */
    memcpy(mut, base, sz);
    wr_u64_(mut + (size_t)toc_off + 32, 11u);
    recompute_pak_crcs_(mut, sz);
    LNV_CHECK_EQ_INT(lnv_pak_open_memory(ctx, mut, sz, NULL, &pak), LNV_ERR_INVALID_DATA);

    /* Unaligned data_offset -> INVALID_DATA */
    memcpy(mut, base, sz);
    wr_u64_(mut + (size_t)toc_off + 16, 65u);
    recompute_pak_crcs_(mut, sz);
    LNV_CHECK_EQ_INT(lnv_pak_open_memory(ctx, mut, sz, NULL, &pak), LNV_ERR_INVALID_DATA);

    /* Overlapping payloads: point entry 1 at entry 0's data_offset */
    memcpy(mut, base, sz);
    wr_u64_(mut + (size_t)toc_off + 48 + 16, rd_u64_(mut + (size_t)toc_off + 16));
    recompute_pak_crcs_(mut, sz);
    LNV_CHECK_EQ_INT(lnv_pak_open_memory(ctx, mut, sz, NULL, &pak), LNV_ERR_INVALID_DATA);

    /* Unsorted TOC entries: swap entry 0 and entry 1 */
    memcpy(mut, base, sz);
    {
        uint8_t tmp[48];
        memcpy(tmp, mut + (size_t)toc_off, 48u);
        memcpy(mut + (size_t)toc_off, mut + (size_t)toc_off + 48, 48u);
        memcpy(mut + (size_t)toc_off + 48, tmp, 48u);
    }
    recompute_pak_crcs_(mut, sz);
    LNV_CHECK_EQ_INT(lnv_pak_open_memory(ctx, mut, sz, NULL, &pak), LNV_ERR_INVALID_DATA);

    /* Duplicate TOC entries: copy entry 0 into entry 1 (with non-overlapping offset) */
    memcpy(mut, base, sz);
    {
        uint64_t off1 = rd_u64_(mut + (size_t)toc_off + 48 + 16);
        memcpy(mut + (size_t)toc_off + 48, mut + (size_t)toc_off, 48u);
        wr_u64_(mut + (size_t)toc_off + 48 + 16, off1);
    }
    recompute_pak_crcs_(mut, sz);
    LNV_CHECK_EQ_INT(lnv_pak_open_memory(ctx, mut, sz, NULL, &pak), LNV_ERR_INVALID_DATA);

    /* Wrong path_hash */
    memcpy(mut, base, sz);
    mut[(size_t)toc_off] ^= 1u;
    recompute_pak_crcs_(mut, sz);
    LNV_CHECK_EQ_INT(lnv_pak_open_memory(ctx, mut, sz, NULL, &pak), LNV_ERR_INVALID_DATA);

    /* Non-canonical path injected into path pool ("../.." with matching hash) */
    memcpy(mut, base, sz);
    {
        uint32_t poff0 = rd_u32_(mut + (size_t)toc_off + 8);
        uint32_t plen0 = rd_u32_(mut + (size_t)toc_off + 12);
        uint8_t *p0 = mut + (size_t)ppo + poff0;
        uint64_t h = UINT64_C(0xCBF29CE484222325);
        uint32_t k;
        LNV_REQUIRE(plen0 >= 5u);
        p0[0] = '.';
        p0[1] = '.';
        p0[2] = '/';
        for (k = 0u; k < plen0; ++k) {
            h ^= (uint64_t)p0[k];
            h *= UINT64_C(0x00000100000001B3);
        }
        wr_u64_(mut + (size_t)toc_off + 0, h);
    }
    recompute_pak_crcs_(mut, sz);
    LNV_CHECK_EQ_INT(lnv_pak_open_memory(ctx, mut, sz, NULL, &pak), LNV_ERR_INVALID_DATA);

    lnv_free(&tr.iface, mut, sz, 1u);
    lnv_free(&tr.iface, base, sz, 1u);
    destroy_tracked_ctx_(ctx, &tr);
}

static void test_pak_open_desc_forward_size(void)
{
    typedef struct GrownPakOpenDesc_ {
        LnvPakOpenDesc base;
        uint64_t future_field;
    } GrownPakOpenDesc_;

    LnvTrackingAllocator tr;
    LnvContext *ctx = make_tracked_ctx_(&tr);
    LnvPakBuilder *b = NULL;
    LnvPak *pak = NULL;
    uint8_t *bytes = NULL;
    size_t sz = 0u;
    GrownPakOpenDesc_ gd;
    LnvPakOpenDesc small_od;

    LNV_CHECK_OK(lnv_pak_builder_create(ctx, &b));
    LNV_CHECK_OK(lnv_pak_builder_add_bytes(b, "ok.txt", LNV_PAK_ASSET_DATA, "hi", 2u));
    LNV_CHECK_OK(lnv_pak_builder_write_memory(b, &tr.iface, &bytes, &sz));
    lnv_pak_builder_destroy(b);

    /* Smaller than frozen 1.0 minimum must fail. */
    memset(&small_od, 0, sizeof(small_od));
    small_od.size = LNV_PAK_OPEN_DESC_SIZE_1_0 - 1u;
    LNV_CHECK_EQ_INT(lnv_pak_open_memory(ctx, bytes, sz, &small_od, &pak), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(pak == NULL);

    /* Larger forward-compatible descriptor must be accepted (trailing bytes ignored). */
    memset(&gd, 0, sizeof(gd));
    gd.base.size = (uint32_t)sizeof(gd);
    gd.base.copy_memory = true;
    gd.future_field = UINT64_C(0xDEADBEEFCAFEBABE);
    LNV_CHECK_OK(lnv_pak_open_memory(ctx, bytes, sz, &gd.base, &pak));
    LNV_CHECK_EQ_U64(lnv_pak_entry_count(pak), 1u);
    lnv_pak_destroy(pak);

    lnv_free(&tr.iface, bytes, sz, 1u);
    destroy_tracked_ctx_(ctx, &tr);
}

/* ==== Writing fails in the middle ======================================================== */

#define PK_LARGE_ 262144u

#if defined(_WIN32)
/* The large block gets pages of its own, which can be taken away: then the system cannot write what is in it. In debug builds
 * the context puts a few bytes of its own in front. */
static void *pk_alloc_(void *user, size_t size, size_t align)
{
    void **large = (void **)user;
    if (size < PK_LARGE_ || *large != NULL) return lnv_alloc(lnv_default_allocator(), size, align);
    *large = VirtualAlloc(NULL, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    return *large;
}

static void *pk_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    LNV_UNUSED(user);
    return lnv_realloc(lnv_default_allocator(), ptr, old_size, new_size, align);       /* never of the large one */
}

static void pk_free_(void *user, void *ptr, size_t size, size_t align)
{
    void **large = (void **)user;
    if (ptr == NULL || ptr != *large) {
        lnv_free(lnv_default_allocator(), ptr, size, align);
        return;
    }
    (void)VirtualFree(ptr, 0u, MEM_RELEASE);
    *large = NULL;
}
#endif

/* An archive that could not be written completely leaves the old one as it was, and nothing else. And "" is no path. */
static void test_pak_write_file_fails(void)
{
    static const char path[] = "doc.lnvpak";
    static uint8_t data[PK_LARGE_];
    FilesFolder f;
    int old_one;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvPakBuilder *b = NULL;
#if defined(_WIN32)
    LnvAllocator alloc = lnv_allocator_init();
    void *large = NULL;
    DWORD before = 0u;
    alloc.alloc = pk_alloc_;
    alloc.realloc = pk_realloc_;
    alloc.free = pk_free_;
    alloc.user = &large;
    cd.allocator = &alloc;
#else
    struct rlimit old, small;
    void (*prev)(int);
#endif
    LNV_REQUIRE(files_folder_enter(&f, "pak"));
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_CHECK_OK(lnv_pak_builder_create(ctx, &b));
    LNV_CHECK_OK(lnv_pak_builder_add_bytes(b, "large", 0u, data, sizeof(data)));
    LNV_CHECK_EQ_INT(lnv_pak_builder_write_file(b, ""), LNV_ERR_INVALID_ARGUMENT);
    for (old_one = 0; old_one < 2; ++old_one) {
        LNV_CHECK(old_one == 0 || files_put(files_in(&f, path), "old"));
#if defined(_WIN32)
        before = 0u;
        LNV_REQUIRE(large != NULL && VirtualProtect((char *)large + PK_LARGE_ / 2u, PK_LARGE_ / 2u, PAGE_NOACCESS, &before));
        LNV_CHECK_EQ_INT(lnv_pak_builder_write_file(b, path), LNV_ERR_IO);
        LNV_CHECK(VirtualProtect((char *)large + PK_LARGE_ / 2u, PK_LARGE_ / 2u, before, &before));
#else
        prev = signal(SIGXFSZ, SIG_IGN);
        LNV_REQUIRE(getrlimit(RLIMIT_FSIZE, &old) == 0);
        small = old;
        small.rlim_cur = 1000u;
        LNV_CHECK(setrlimit(RLIMIT_FSIZE, &small) == 0);
        LNV_CHECK_EQ_INT(lnv_pak_builder_write_file(b, path), LNV_ERR_IO);
        LNV_CHECK(setrlimit(RLIMIT_FSIZE, &old) == 0);
        (void)signal(SIGXFSZ, prev);
#endif
        LNV_CHECK(old_one == 0 ? !files_exists(files_in(&f, path)) : files_has(files_in(&f, path), "old"));
        LNV_CHECK_EQ_INT(files_count(f.path), old_one);
    }
    /* And now it works. */
    LNV_CHECK_OK(lnv_pak_builder_write_file(b, path));
    LNV_CHECK(files_read(files_in(&f, path), NULL, 0u) > (int64_t)sizeof(data) && files_count(f.path) == 1);
    if (files_symlink("doc.lnvpak", files_in(&f, "link"), false)) {
        /* The link stays, and what it leads to is replaced. */
        LNV_CHECK(files_put(files_in(&f, path), "old"));
        LNV_CHECK_OK(lnv_pak_builder_write_file(b, "link"));
        LNV_CHECK(files_is_link(files_in(&f, "link")) && files_read(files_in(&f, path), NULL, 0u) > (int64_t)sizeof(data) && files_count(f.path) == 2);
    }
    LNV_CHECK(files_make_dir(files_in(&f, "dir")));
    LNV_CHECK_EQ_INT(lnv_pak_builder_write_file(b, "dir"), LNV_ERR_ACCESS_DENIED);
    LNV_CHECK_EQ_INT(lnv_pak_builder_write_file(b, "none/doc"), LNV_ERR_NOT_FOUND);
#if defined(_WIN32)
    /* The last step: somebody has the old file open, and does not let it be replaced. */
    {
        const int n = files_count(f.path);
        void *held;
        LNV_CHECK(files_put(files_in(&f, path), "old"));
        held = files_hold(files_in(&f, path));
        LNV_CHECK(held != NULL);
        LNV_CHECK_EQ_INT(lnv_pak_builder_write_file(b, path), LNV_ERR_ACCESS_DENIED);
        files_release(held);
        LNV_CHECK(files_has(files_in(&f, path), "old") && files_count(f.path) == n);
        /* A link that only another program can follow is not replaced. */
        LNV_CHECK(files_put(files_in(&f, "far"), "x"));
        if (files_mark_link(files_in(&f, "far"), true) && files_symlink("far", files_in(&f, "to_far"), false)) {
            LNV_CHECK(lnv_pak_builder_write_file(b, "far") != LNV_OK);
            LNV_CHECK_EQ_INT(lnv_pak_builder_write_file(b, "to_far"), LNV_ERR_ACCESS_DENIED);
            LNV_CHECK(files_is_link(files_in(&f, "far")) && files_is_link(files_in(&f, "to_far")) && files_count(f.path) == n + 2);
        }
    }
#endif
#if !defined(_WIN32)
    if (files_can_make_pipe(f.path)) {
        LNV_CHECK(files_make_pipe(files_in(&f, "pipe")));
        LNV_CHECK_EQ_INT(lnv_pak_builder_write_file(b, "pipe"), LNV_ERR_ACCESS_DENIED);
        LNV_CHECK(files_exists(files_in(&f, "pipe")));
    }
#endif
    lnv_pak_builder_destroy(b);
    lnv_context_destroy(ctx);
    LNV_CHECK(files_folder_leave(&f));
}

LNV_TEST_SUITE(pak) = {
    {"pak.write_file_fails", test_pak_write_file_fails},
    {"pak.empty_archive", test_pak_empty_archive},
    {"pak.builder_and_roundtrip", test_pak_builder_and_roundtrip},
    {"pak.builder_rejects_bad_paths_and_case_collision", test_pak_builder_rejects_bad_paths_and_case_collision},
    {"pak.vfs_streaming_crc_and_seek", test_pak_vfs_streaming_crc_and_seek},
    {"pak.vfs_map_zero_copy_and_stream_fallback", test_pak_vfs_map_zero_copy_and_stream_fallback},
    {"pak.untrusted_rejection", test_pak_untrusted_rejection},
    {"pak.open_desc_forward_size", test_pak_open_desc_forward_size},
};
LNV_TEST_SUITE_COUNT(pak);
