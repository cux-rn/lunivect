/*
 * Tests: files that the user has chosen (T7-IOS-01, RFC-0025 §7), on the host backend, whose dialogs would give paths.
 * SPDX-License-Identifier: MIT
 */
#include "files_fixture.h"
#include "lnv_test.h"
#include "lunivect/core.h"
#include "platform_internal.h"

#include <stdio.h>
#include <string.h>
#if !defined(_WIN32)
#  include <fcntl.h>
#endif

#define PF_SAVE_ (LNV_PLATFORM_FILE_WRITE | LNV_PLATFORM_FILE_TRUNCATE)

typedef struct Pf_ {
    LnvTrackingAllocator tr;
    LnvLogSink log;
    LnvContext *ctx;
    LnvPlatform *p;
    FilesFolder dir;
    uint32_t leaks;
} Pf_;

static void pf_log(void *user, const LnvLogRecord *rec)
{
    Pf_ *f = (Pf_ *)user;
    if (strstr(rec->message, "leak: 1 file(s)") != NULL) f->leaks += 1u;
}

static bool pf_begin(Pf_ *f, const char *tag)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvPlatformDesc pd = lnv_platform_desc_default();
    memset(f, 0, sizeof(*f));
    if (lnv_tracking_allocator_init(&f->tr, NULL) != LNV_OK) return false;
    f->log = lnv_log_sink_init();
    f->log.write = pf_log;
    f->log.user = f;
    cd.allocator = &f->tr.iface;
    cd.log = &f->log;
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    return lnv_context_create(&cd, &f->ctx) == LNV_OK && lnv_platform_create(f->ctx, &pd, &f->p) == LNV_OK && files_folder_begin(&f->dir, tag);
}

static void pf_end(Pf_ *f)
{
    LnvAllocStats stats;
    files_folder_end(&f->dir);
    lnv_platform_destroy(f->p);
    lnv_context_destroy(f->ctx);
    lnv_tracking_allocator_stats(&f->tr, &stats);
    LNV_CHECK_EQ_U64(stats.live_count, 0u);
    lnv_tracking_allocator_destroy(&f->tr);
}

static void pf_save(Pf_ *f, const char *path, uint32_t flags, const char *text)
{
    LnvPlatformFile *file = NULL;
    size_t n = 0u;
    LNV_REQUIRE(lnv_platform_file_open_uri(f->p, path, flags, &file) == LNV_OK);
    LNV_CHECK_OK(lnv_platform_file_write(file, text, strlen(text), &n));
    LNV_CHECK_EQ_U64(n, strlen(text));
    LNV_CHECK_OK(lnv_platform_file_close(file));
}

static void test_save_and_read(void)
{
    Pf_ f;
    char path[512], text[32] = {0};
    LnvPlatformFile *file = NULL;
    uint64_t at = 0u, size = 0u;
    size_t n = 99u;
    LNV_REQUIRE(pf_begin(&f, "pf_save"));
    (void)snprintf(path, sizeof(path), "%s", files_in(&f.dir, "\xe6\x96\x87 1.txt"));

    LNV_CHECK_EQ_INT(lnv_platform_file_open_uri(f.p, path, LNV_PLATFORM_FILE_READ, &file), LNV_ERR_NOT_FOUND);
    LNV_CHECK(file == NULL);
    LNV_CHECK_EQ_INT(lnv_platform_file_open_uri(f.p, path, LNV_PLATFORM_FILE_WRITE, &file), LNV_ERR_NOT_FOUND);
    LNV_CHECK(!files_exists(path));
    pf_save(&f, path, PF_SAVE_, "a longer text");
    LNV_CHECK(files_has(path, "a longer text"));
    /* What is left of the longer text goes with TRUNCATE only. */
    pf_save(&f, path, LNV_PLATFORM_FILE_WRITE, "A");
    LNV_CHECK(files_has(path, "A longer text"));
    pf_save(&f, path, PF_SAVE_, "short");
    LNV_CHECK(files_has(path, "short"));
    pf_save(&f, path, PF_SAVE_, "");
    LNV_CHECK(files_has(path, ""));

    LNV_REQUIRE(lnv_platform_file_open_uri(f.p, path, PF_SAVE_ | LNV_PLATFORM_FILE_READ, &file) == LNV_OK);
    LNV_CHECK_OK(lnv_platform_file_write(file, "0123456789", 10u, NULL));
    LNV_CHECK_OK(lnv_platform_file_size(file, &size));
    LNV_CHECK_EQ_U64(size, 10u);
    LNV_CHECK_OK(lnv_platform_file_seek(file, -3, LNV_SEEK_END, &at));
    LNV_CHECK_EQ_U64(at, 7u);
    LNV_CHECK_OK(lnv_platform_file_read(file, text, sizeof(text), &n));
    LNV_CHECK(n == 3u && memcmp(text, "789", 3u) == 0);
    LNV_CHECK_OK(lnv_platform_file_read(file, text, sizeof(text), &n));
    LNV_CHECK_EQ_U64(n, 0u);
    LNV_CHECK_OK(lnv_platform_file_seek(file, -4, LNV_SEEK_CUR, &at));
    LNV_CHECK_EQ_U64(at, 6u);
    LNV_CHECK_EQ_INT(lnv_platform_file_seek(file, -1, LNV_SEEK_SET, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_platform_file_write(file, "x", 1u, NULL));                 /* and it has not moved */
    LNV_CHECK_OK(lnv_platform_file_read(file, NULL, 0u, &n));
    LNV_CHECK_OK(lnv_platform_file_close(file));
    LNV_CHECK(files_has(path, "012345x789"));

    LNV_REQUIRE(lnv_platform_file_open_uri(f.p, path, LNV_PLATFORM_FILE_READ, &file) == LNV_OK);
    n = 7u;
    LNV_CHECK_EQ_INT(lnv_platform_file_write(file, "y", 1u, &n), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_U64(n, 0u);
    LNV_CHECK_OK(lnv_platform_file_close(file));
    LNV_REQUIRE(lnv_platform_file_open_uri(f.p, path, LNV_PLATFORM_FILE_WRITE, &file) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_platform_file_read(file, text, 1u, &n), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_OK(lnv_platform_file_close(file));
    LNV_CHECK_OK(lnv_platform_file_close(NULL));
    LNV_CHECK(files_has(path, "012345x789"));
    pf_end(&f);
}

static void test_refused(void)
{
    static const uint32_t k_flags[] = {0u, LNV_PLATFORM_FILE_TRUNCATE, LNV_PLATFORM_FILE_READ | LNV_PLATFORM_FILE_TRUNCATE, LNV_PLATFORM_FILE_READ | 8u};
    static char longer[LNV_PLATFORM_MAX_URI_BYTES + 2u];
    Pf_ f;
    LnvPlatformFile *file = NULL;
    LnvStrBuf b;
    char path[512];
    uint32_t i;
    LNV_REQUIRE(pf_begin(&f, "pf_no"));
    lnv_strbuf_init(&b, lnv_context_allocator(f.ctx));
    (void)snprintf(path, sizeof(path), "%s", files_in(&f.dir, "a"));
    LNV_REQUIRE(files_put(path, "a"));
    for (i = 0; i < LNV_ARRAY_COUNT(k_flags); ++i) {
        LNV_CHECK_EQ_INT(lnv_platform_file_open_uri(f.p, path, k_flags[i], &file), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_platform_file_persist_uri(f.p, path, k_flags[i], &b), LNV_ERR_INVALID_ARGUMENT);
    }
    LNV_CHECK_EQ_INT(lnv_platform_file_open_uri(f.p, "", LNV_PLATFORM_FILE_READ, &file), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_file_open_uri(f.p, "a\xff", LNV_PLATFORM_FILE_READ, &file), LNV_ERR_INVALID_ARGUMENT);
    memset(longer, 'a', sizeof(longer) - 1u);
    LNV_CHECK_EQ_INT(lnv_platform_file_open_uri(f.p, longer, LNV_PLATFORM_FILE_READ, &file), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_INT(lnv_platform_file_display_name(f.p, longer, &b), LNV_ERR_LIMIT_EXCEEDED);
    /* A folder is no file, however it is opened. */
    LNV_CHECK_EQ_INT(lnv_platform_file_open_uri(f.p, f.dir.path, LNV_PLATFORM_FILE_READ, &file), LNV_ERR_ACCESS_DENIED);
    LNV_CHECK_EQ_INT(lnv_platform_file_open_uri(f.p, f.dir.path, PF_SAVE_, &file), LNV_ERR_ACCESS_DENIED);
    LNV_CHECK(file == NULL && b.len == 0u);
#if !defined(_WIN32)
    if (!files_is_root())
#endif
    {
        LNV_REQUIRE(files_set_read_only(path, true));
        LNV_CHECK_EQ_INT(lnv_platform_file_open_uri(f.p, path, PF_SAVE_, &file), LNV_ERR_ACCESS_DENIED);
        LNV_CHECK(files_has(path, "a"));
        LNV_REQUIRE(files_set_read_only(path, false));
    }
#if defined(_WIN32)
    LNV_REQUIRE(files_set_hidden(path));                 /* which CREATE_ALWAYS would refuse */
    pf_save(&f, path, PF_SAVE_, "b");
    LNV_CHECK(files_has(path, "b") && files_is_hidden(path));
#endif
    LNV_CHECK_EQ_INT(lnv_platform_file_seek(NULL, 0, LNV_SEEK_SET, NULL), LNV_ERR_INVALID_ARGUMENT);
    lnv_strbuf_destroy(&b);
    pf_end(&f);
}

static void test_names(void)
{
    Pf_ f;
    LnvStrBuf b;
    char path[512];
    LNV_REQUIRE(pf_begin(&f, "pf_name"));
    lnv_strbuf_init(&b, lnv_context_allocator(f.ctx));
    LNV_CHECK_OK(lnv_platform_file_display_name(f.p, "/not/there/\xe6\x96\x87 1.txt", &b));
    LNV_CHECK(strcmp(lnv_strbuf_cstr(&b), "\xe6\x96\x87 1.txt") == 0);
    LNV_CHECK_EQ_INT(lnv_platform_file_display_name(f.p, "/", &b), LNV_ERR_INVALID_ARGUMENT);

    /* What is stored opens the same file. */
    (void)snprintf(path, sizeof(path), "%s", files_in(&f.dir, "x/../b.txt"));
    lnv_strbuf_clear(&b);
    LNV_CHECK_OK(lnv_platform_file_persist_uri(f.p, path, PF_SAVE_, &b));
    LNV_CHECK(strstr(lnv_strbuf_cstr(&b), "..") == NULL && lnv_file_path_is_absolute(lnv_strbuf_view(&b)));
    pf_save(&f, lnv_strbuf_cstr(&b), PF_SAVE_, "same");
    LNV_CHECK(files_has(files_in(&f.dir, "b.txt"), "same"));
    lnv_strbuf_clear(&b);
    LNV_CHECK_OK(lnv_platform_file_persist_uri(f.p, "relative.txt", LNV_PLATFORM_FILE_READ, &b));
    LNV_CHECK(lnv_file_path_is_absolute(lnv_strbuf_view(&b)) && lnv_str_ends_with(lnv_strbuf_view(&b), lnv_str_from_cstr("/relative.txt")));
    lnv_strbuf_destroy(&b);
    pf_end(&f);
}

/* The application may close a file after the platform; it is told, and nothing is read that is gone. */
static void test_after_platform(void)
{
    Pf_ f;
    LnvPlatformFile *file = NULL;
    char path[512];
    LNV_REQUIRE(pf_begin(&f, "pf_late"));
    (void)snprintf(path, sizeof(path), "%s", files_in(&f.dir, "a"));
    LNV_REQUIRE(lnv_platform_file_open_uri(f.p, path, PF_SAVE_, &file) == LNV_OK);
    lnv_platform_destroy(f.p);
    f.p = NULL;
    LNV_CHECK_EQ_U64(f.leaks, 1u);
    LNV_CHECK_OK(lnv_platform_file_write(file, "late", 4u, NULL));
    LNV_CHECK_OK(lnv_platform_file_close(file));
    LNV_CHECK(files_has(path, "late"));
    pf_end(&f);
    LNV_CHECK_EQ_U64(f.leaks, 1u);
}

static void test_no_memory(void)
{
    Pf_ f;
    LnvPlatformFile *file = NULL;
    char path[512];
    LnvStrBuf b;
    int64_t n;
    LnvResult r = LNV_ERR_OUT_OF_MEMORY;
    LNV_REQUIRE(pf_begin(&f, "pf_oom"));
    lnv_strbuf_init(&b, lnv_context_allocator(f.ctx));
    (void)snprintf(path, sizeof(path), "%s", files_in(&f.dir, "a"));
    LNV_REQUIRE(files_put(path, "a"));
    for (n = 0; n < 20 && r != LNV_OK; ++n) {
        lnv_tracking_allocator_fail_after(&f.tr, n);
        r = lnv_platform_file_open_uri(f.p, path, PF_SAVE_, &file);
        lnv_tracking_allocator_fail_after(&f.tr, -1);
        if (r != LNV_OK) LNV_CHECK(r == LNV_ERR_OUT_OF_MEMORY && file == NULL && files_has(path, "a"));
    }
    LNV_CHECK(r == LNV_OK && n > 1);
    LNV_CHECK_OK(lnv_platform_file_close(file));
    for (n = 0, r = LNV_ERR_OUT_OF_MEMORY; n < 20 && r != LNV_OK; ++n) {
        lnv_strbuf_destroy(&b);
        lnv_strbuf_init(&b, lnv_context_allocator(f.ctx));
        lnv_tracking_allocator_fail_after(&f.tr, n);
        r = lnv_platform_file_persist_uri(f.p, path, LNV_PLATFORM_FILE_READ, &b);
        lnv_tracking_allocator_fail_after(&f.tr, -1);
        if (r != LNV_OK) LNV_CHECK(r == LNV_ERR_OUT_OF_MEMORY && b.len == 0u);
    }
    LNV_CHECK(r == LNV_OK && n > 1);
    lnv_strbuf_destroy(&b);
    pf_end(&f);
}

/* ---- A backend that opens files itself ---------------------------------------------------------- */

typedef struct PfBackend_ {
    LnvPlatformBackendIface iface;
    char path[512];
    uint32_t closed, good;
    LnvResult says;
} PfBackend_;

static PfBackend_ g_pf_backend;

static LnvResult pf_part_close(void *state, bool good)
{
    PfBackend_ *b = (PfBackend_ *)state;
    b->closed += 1u;
    b->good += good ? 1u : 0u;
    return b->says;
}

static LnvResult pf_part_open(LnvPlatform *p, const char *uri, uint32_t flags, LnvFilePart_ *out)
{
    LNV_UNUSED(p);
    LNV_UNUSED(flags);
    if (strcmp(uri, "x:busy") == 0) return LNV_ERR_BUSY;
    out->close = pf_part_close;
    out->state = &g_pf_backend;
#if defined(_WIN32)
    out->handle = files_hold(g_pf_backend.path);          /* reads only, so that a write fails */
    return LNV_OK;
#else
    out->fd = open(g_pf_backend.path, O_RDONLY);
    return out->fd >= 0 ? LNV_OK : LNV_ERR_IO;
#endif
}

static void test_backend(void)
{
    Pf_ f;
    LnvPlatformFile *file = NULL;
    LNV_REQUIRE(pf_begin(&f, "pf_be"));
    memset(&g_pf_backend, 0, sizeof(g_pf_backend));
    g_pf_backend.iface = *f.p->be;
    g_pf_backend.iface.file_open = pf_part_open;
    (void)snprintf(g_pf_backend.path, sizeof(g_pf_backend.path), "%s", files_in(&f.dir, "a"));
    LNV_REQUIRE(files_put(g_pf_backend.path, "abc"));
    f.p->be = &g_pf_backend.iface;

    LNV_CHECK_EQ_INT(lnv_platform_file_open_uri(f.p, "x:busy", LNV_PLATFORM_FILE_READ, &file), LNV_ERR_BUSY);
    /* Nothing written: nothing to put where the user wants it. */
    LNV_REQUIRE(lnv_platform_file_open_uri(f.p, "x:read", LNV_PLATFORM_FILE_READ | LNV_PLATFORM_FILE_WRITE, &file) == LNV_OK);
    LNV_CHECK_OK(lnv_platform_file_close(file));
    LNV_CHECK(g_pf_backend.closed == 1u && g_pf_backend.good == 0u);
    /* TRUNCATE is something, also without a byte. What the backend says is what the application hears. */
    g_pf_backend.says = LNV_ERR_ACCESS_DENIED;
    LNV_REQUIRE(lnv_platform_file_open_uri(f.p, "x:read", PF_SAVE_, &file) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_platform_file_close(file), LNV_ERR_ACCESS_DENIED);
    LNV_CHECK(g_pf_backend.closed == 2u && g_pf_backend.good == 1u);
    /* A write that failed keeps the old file, and closing says so again. */
    g_pf_backend.says = LNV_OK;
    LNV_REQUIRE(lnv_platform_file_open_uri(f.p, "x:read", PF_SAVE_, &file) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_platform_file_write(file, "z", 1u, NULL), LNV_ERR_IO);
    LNV_CHECK_EQ_INT(lnv_platform_file_close(file), LNV_ERR_IO);
    LNV_CHECK(g_pf_backend.closed == 3u && g_pf_backend.good == 1u);
    pf_end(&f);
}

LNV_TEST_SUITE(platform_file) = {
    {"platform.file.save_and_read", test_save_and_read},
    {"platform.file.refused", test_refused},
    {"platform.file.names", test_names},
    {"platform.file.after_platform", test_after_platform},
    {"platform.file.no_memory", test_no_memory},
    {"platform.file.backend", test_backend},
};
LNV_TEST_SUITE_COUNT(platform_file);
