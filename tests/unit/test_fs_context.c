/*
 * Tests: path normalization, file systems, context.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"

#include <stdio.h>
#include <string.h>

typedef struct PathCase {
    const char *in;
    LnvResult expected;
    const char *out;
} PathCase;

static void test_path_normalize(void)
{
    static const PathCase cases[] = {
        {"a/b/c.png", LNV_OK, "a/b/c.png"},
        {"./a//b/./c", LNV_OK, "a/b/c"},
        {"a/b/../c", LNV_OK, "a/c"},
        {"a/../b", LNV_OK, "b"},
        {"ui/\xE4\xB8\xAD\xE6\x96\x87.lnvl", LNV_OK, "ui/\xE4\xB8\xAD\xE6\x96\x87.lnvl"},
        {"a/", LNV_OK, "a"},
        {"..", LNV_ERR_ACCESS_DENIED, ""},
        {"a/../../b", LNV_ERR_ACCESS_DENIED, ""},
        {"a/..", LNV_ERR_INVALID_ARGUMENT, ""},            /* resolves to the root itself */
        {"/etc/passwd", LNV_ERR_INVALID_ARGUMENT, ""},
        {"C:/Windows", LNV_ERR_INVALID_ARGUMENT, ""},
        {"a\\b", LNV_ERR_INVALID_ARGUMENT, ""},
        {"\\\\?\\C:\\x", LNV_ERR_INVALID_ARGUMENT, ""},
        {"con", LNV_ERR_INVALID_ARGUMENT, ""},
        {"dir/NUL.txt", LNV_ERR_INVALID_ARGUMENT, ""},
        {"COM1", LNV_ERR_INVALID_ARGUMENT, ""},
        {"lpt9.log", LNV_ERR_INVALID_ARGUMENT, ""},
        {"COM\xC2\xB9", LNV_ERR_INVALID_ARGUMENT, ""},
        {"console", LNV_OK, "console"},
        {"com10", LNV_OK, "com10"},
        {"a./b", LNV_ERR_INVALID_ARGUMENT, ""},
        {"a /b", LNV_ERR_INVALID_ARGUMENT, ""},
        {"a:b", LNV_ERR_INVALID_ARGUMENT, ""},
        {"a*b", LNV_ERR_INVALID_ARGUMENT, ""},
        {"a\tb", LNV_ERR_INVALID_ARGUMENT, ""},
        {"bad\xC3(", LNV_ERR_INVALID_ARGUMENT, ""},
        {"", LNV_ERR_INVALID_ARGUMENT, ""},
    };
    size_t i;
    for (i = 0; i < LNV_ARRAY_COUNT(cases); ++i) {
        char out[64];
        size_t out_len = 99;
        LnvResult r = lnv_path_normalize(cases[i].in, strlen(cases[i].in), out, sizeof(out), &out_len);
        if (r != cases[i].expected) {
            lnv_test_failf(__FILE__, __LINE__, "normalize('%s') = %s, expected %s", cases[i].in, lnv_result_name(r),
                           lnv_result_name(cases[i].expected));
            continue;
        }
        if (r == LNV_OK) {
            LNV_CHECK(strcmp(out, cases[i].out) == 0);
            LNV_CHECK_EQ_U64(out_len, strlen(cases[i].out));
        } else {
            LNV_CHECK_EQ_U64(out_len, 0);
        }
    }
    {
        char small[4], out[16];
        size_t n;
        LNV_CHECK_EQ_INT(lnv_path_normalize("abcdef", 6, small, sizeof(small), &n), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_INT(lnv_path_normalize("abcd", 4, small, sizeof(small), &n), LNV_ERR_LIMIT_EXCEEDED); /* no room for NUL */
        LNV_CHECK_OK(lnv_res_uri_to_path("res://ui/x", 10, out, sizeof(out), &n));
        LNV_CHECK(strcmp(out, "ui/x") == 0);
        LNV_CHECK_EQ_INT(lnv_res_uri_to_path("file:///x", 9, out, sizeof(out), &n), LNV_ERR_INVALID_ARGUMENT);
    }
}

static const char *write_temp_file(const char *name, const char *content, char *path_out, size_t cap)
{
    FILE *f;
    (void)snprintf(path_out, cap, "%s", name);
    f = fopen(path_out, "wb");
    if (f == NULL) return NULL;
    (void)fwrite(content, 1, strlen(content), f);
    fclose(f);
    return path_out;
}

static void test_read_all(void)
{
    char path[256];
    void *data = NULL;
    size_t size = 0;
    const LnvFileSystem *fs = lnv_native_file_system();
    LNV_REQUIRE(write_temp_file("lnv_test_read_all.txt", "hello file", path, sizeof(path)) != NULL);
    LNV_CHECK_OK(lnv_fs_read_all(fs, path, NULL, 1024, &data, &size));
    LNV_CHECK_EQ_U64(size, 10);
    LNV_CHECK(data != NULL && memcmp(data, "hello file", 10) == 0 && ((char *)data)[10] == '\0');
    lnv_free(lnv_default_allocator(), data, size + 1, 1);
    LNV_CHECK_EQ_INT(lnv_fs_read_all(fs, path, NULL, 5, &data, &size), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(data == NULL && size == 0);
    LNV_CHECK_EQ_INT(lnv_fs_read_all(fs, "does/not/exist.bin", NULL, 1024, &data, &size), LNV_ERR_NOT_FOUND);
    (void)remove(path);
}

static void test_dir_file_system(void)
{
    char path[256];
    LnvDirFileSystem dfs;
    void *data = NULL;
    size_t size = 0;
    LNV_REQUIRE(write_temp_file("lnv_test_dirfs.txt", "rooted", path, sizeof(path)) != NULL);
    LNV_CHECK_OK(lnv_dir_file_system_init(&dfs, "."));
    LNV_CHECK_OK(lnv_fs_read_all(&dfs.iface, "lnv_test_dirfs.txt", NULL, 1024, &data, &size));
    LNV_CHECK(size == 6 && memcmp(data, "rooted", 6) == 0);
    lnv_free(lnv_default_allocator(), data, size + 1, 1);
    LNV_CHECK_EQ_INT(lnv_fs_read_all(&dfs.iface, "../lnv_test_dirfs.txt", NULL, 1024, &data, &size),
                     LNV_ERR_ACCESS_DENIED);
    LNV_CHECK_EQ_INT(lnv_fs_read_all(&dfs.iface, "/lnv_test_dirfs.txt", NULL, 1024, &data, &size),
                     LNV_ERR_INVALID_ARGUMENT);
    (void)remove(path);
}

static void test_file_view(void)
{
    char path[256], empty_path[256];
    LnvFileView v;
    const LnvFileSystem *fs = lnv_native_file_system();
    LnvDirFileSystem dfs;
    LNV_REQUIRE(write_temp_file("lnv_test_view.bin", "mapped bytes", path, sizeof(path)) != NULL);
    LNV_REQUIRE(write_temp_file("lnv_test_view_empty.bin", "", empty_path, sizeof(empty_path)) != NULL);
    LNV_REQUIRE(fs->map != NULL && fs->unmap != NULL);

    LNV_CHECK_OK(lnv_fs_view_open(fs, path, LNV_FS_VIEW_MAP, NULL, 1024, &v));
    LNV_CHECK(v.mapped_ && v.size == 12 && memcmp(v.data, "mapped bytes", 12) == 0);
    lnv_fs_view_close(&v);
    LNV_CHECK(v.data == NULL && v.size == 0);
    lnv_fs_view_close(&v);   /* closing twice is harmless */

    LNV_CHECK_OK(lnv_fs_view_open(fs, path, 0, NULL, 1024, &v));   /* copy */
    LNV_CHECK(!v.mapped_ && v.size == 12 && memcmp(v.data, "mapped bytes", 13) == 0);
    lnv_fs_view_close(&v);

    LNV_CHECK_EQ_INT(lnv_fs_view_open(fs, path, LNV_FS_VIEW_MAP, NULL, 11, &v), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(v.data == NULL);
    LNV_CHECK_EQ_INT(lnv_fs_view_open(fs, path, 0, NULL, 11, &v), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_INT(lnv_fs_view_open(fs, "does/not/exist.bin", LNV_FS_VIEW_MAP, NULL, 1024, &v), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(lnv_fs_view_open(fs, path, 0x80u, NULL, 1024, &v), LNV_ERR_INVALID_ARGUMENT);

    LNV_CHECK_OK(lnv_fs_view_open(fs, empty_path, LNV_FS_VIEW_MAP, NULL, 1024, &v));
    LNV_CHECK(v.data != NULL && v.size == 0);
    lnv_fs_view_close(&v);
    LNV_CHECK_OK(lnv_fs_view_open(fs, empty_path, 0, NULL, 1024, &v));
    LNV_CHECK(v.data != NULL && v.size == 0);
    lnv_fs_view_close(&v);

    /* through a rooted file system */
    LNV_CHECK_OK(lnv_dir_file_system_init(&dfs, "."));
    LNV_CHECK_OK(lnv_fs_view_open(&dfs.iface, "lnv_test_view.bin", LNV_FS_VIEW_MAP, NULL, 1024, &v));
    LNV_CHECK(v.mapped_ && v.size == 12 && memcmp(v.data, "mapped bytes", 12) == 0);
    lnv_fs_view_close(&v);
    (void)remove(path);
    (void)remove(empty_path);
}

/* res:// names must behave the same on case-insensitive (NTFS) and case-sensitive file systems. */
static void test_dir_exact_names(void)
{
    char path[256];
    LnvDirFileSystem dfs;
    void *data = NULL;
    size_t size = 0;
    LnvResult r;
    LNV_REQUIRE(write_temp_file("lnv_Case_Test.txt", "case", path, sizeof(path)) != NULL);
    LNV_CHECK_OK(lnv_dir_file_system_init(&dfs, "."));
    LNV_CHECK_OK(lnv_fs_read_all(&dfs.iface, "lnv_Case_Test.txt", NULL, 1024, &data, &size));
    lnv_free(lnv_default_allocator(), data, size + 1, 1);
    r = lnv_fs_read_all(&dfs.iface, "lnv_case_test.txt", NULL, 1024, &data, &size);
#if defined(LNV_PLATFORM_APPLE)
    LNV_CHECK(r == LNV_OK || r == LNV_ERR_NOT_FOUND);   /* not enforced on Apple yet (feature matrix) */
    if (r == LNV_OK) lnv_free(lnv_default_allocator(), data, size + 1, 1);
#else
    LNV_CHECK_EQ_INT(r, LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(lnv_fs_read_all(&dfs.iface, "LNV_CASE_TEST.TXT", NULL, 1024, &data, &size), LNV_ERR_NOT_FOUND);
#endif
    /* the native file system is not a resource file system: it follows the OS rules */
    r = lnv_fs_read_all(lnv_native_file_system(), "lnv_case_test.txt", NULL, 1024, &data, &size);
    if (r == LNV_OK) lnv_free(lnv_default_allocator(), data, size + 1, 1);
#if defined(LNV_PLATFORM_WINDOWS)
    LNV_CHECK_OK(r);
#endif
    (void)remove(path);
}

static void test_fs_seek(void)
{
    char path[256];
    const LnvFileSystem *nfs = lnv_native_file_system();
    LnvDirFileSystem dfs;
    LnvFile *f = NULL;
    char buf[16];
    size_t got = 0;

    LNV_REQUIRE(write_temp_file("lnv_test_seek.bin", "0123456789ABCDEF", path, sizeof(path)) != NULL);
    LNV_REQUIRE(nfs->seek != NULL);

    /* Native file system seek */
    LNV_CHECK_OK(nfs->open_read(nfs->user, path, &f));
    LNV_CHECK_OK(nfs->seek(nfs->user, f, 6u));
    LNV_CHECK_OK(nfs->read(nfs->user, f, buf, 4u, &got));
    LNV_CHECK(got == 4u && memcmp(buf, "6789", 4u) == 0);
    /* Seek past EOF must fail without moving current position (still at offset 10) */
    LNV_CHECK_EQ_INT(nfs->seek(nfs->user, f, 17u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(nfs->read(nfs->user, f, buf, 2u, &got));
    LNV_CHECK(got == 2u && memcmp(buf, "AB", 2u) == 0);
    /* Seek to exact EOF is valid and reads 0 bytes */
    LNV_CHECK_OK(nfs->seek(nfs->user, f, 16u));
    LNV_CHECK_OK(nfs->read(nfs->user, f, buf, 4u, &got));
    LNV_CHECK_EQ_U64(got, 0u);
    /* Seek back to 0 */
    LNV_CHECK_OK(nfs->seek(nfs->user, f, 0u));
    LNV_CHECK_OK(nfs->read(nfs->user, f, buf, 3u, &got));
    LNV_CHECK(got == 3u && memcmp(buf, "012", 3u) == 0);
    nfs->close(nfs->user, f);

    /* Directory-rooted file system seek */
    LNV_CHECK_OK(lnv_dir_file_system_init(&dfs, "."));
    LNV_REQUIRE(dfs.iface.seek != NULL);
    LNV_CHECK_OK(dfs.iface.open_read(dfs.iface.user, "lnv_test_seek.bin", &f));
    LNV_CHECK_OK(dfs.iface.seek(dfs.iface.user, f, 10u));
    LNV_CHECK_OK(dfs.iface.read(dfs.iface.user, f, buf, 6u, &got));
    LNV_CHECK(got == 6u && memcmp(buf, "ABCDEF", 6u) == 0);
    LNV_CHECK_EQ_INT(dfs.iface.seek(dfs.iface.user, f, 99u), LNV_ERR_INVALID_ARGUMENT);
    dfs.iface.close(dfs.iface.user, f);

    (void)remove(path);
}

LNV_TEST_SUITE(fs) = {
    {"fs.path_normalize", test_path_normalize},
    {"fs.read_all", test_read_all},
    {"fs.dir_file_system", test_dir_file_system},
    {"fs.file_view", test_file_view},
    {"fs.dir_exact_names", test_dir_exact_names},
    {"fs.seek", test_fs_seek},
};
LNV_TEST_SUITE_COUNT(fs);

/* ---- context --------------------------------------------------------------------- */

typedef struct CapturedLog {
    int count;
    LnvLogLevel last_level;
    char last_message[256];
    int truncated_seen;
} CapturedLog;

static void capture_write(void *user, const LnvLogRecord *rec)
{
    CapturedLog *c = (CapturedLog *)user;
    c->count++;
    c->last_level = rec->level;
    (void)snprintf(c->last_message, sizeof(c->last_message), "%s", rec->message);
    if (rec->truncated) c->truncated_seen = 1;
}

/* Test-only parent allocator that remembers live blocks so an intentional leak can be reclaimed
   after the context (and its tracking layer) is gone. Alignment <= 16 only. */
typedef struct Bucket { void *blocks[64]; } Bucket;
static void *bucket_alloc(void *user, size_t size, size_t align)
{
    Bucket *b = (Bucket *)user;
    size_t i;
    void *p;
    if (align > 16) return NULL;
    p = lnv_alloc(lnv_default_allocator(), size, 16);
    for (i = 0; p != NULL && i < 64; ++i) {
        if (b->blocks[i] == NULL) { b->blocks[i] = p; return p; }
    }
    if (p != NULL) lnv_free(lnv_default_allocator(), p, size, 16);
    return NULL;
}
static void bucket_free(void *user, void *ptr, size_t size, size_t align)
{
    Bucket *b = (Bucket *)user;
    size_t i;
    (void)align;
    for (i = 0; i < 64; ++i) {
        if (b->blocks[i] == ptr) b->blocks[i] = NULL;
    }
    lnv_free(lnv_default_allocator(), ptr, size, 16);
}
static void *bucket_realloc(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    void *p = bucket_alloc(user, new_size, align);
    if (p == NULL) return NULL;
    memcpy(p, ptr, old_size < new_size ? old_size : new_size);
    bucket_free(user, ptr, old_size, align);
    return p;
}
static void bucket_release_all(Bucket *b)
{
    size_t i;
    for (i = 0; i < 64; ++i) {
        if (b->blocks[i] != NULL) lnv_free(lnv_default_allocator(), b->blocks[i], 0, 16);
        b->blocks[i] = NULL;
    }
}

static void test_context_lifecycle(void)
{
    LnvContext *ctx = NULL, *ctx2 = NULL;
    CapturedLog cap;
    LnvLogSink sink;
    LnvContextDesc d = lnv_context_desc_default();
    static Bucket bucket;
    LnvAllocator parent;
    void *p;
    memset(&cap, 0, sizeof(cap));
    memset(&bucket, 0, sizeof(bucket));
    parent.alloc = bucket_alloc;
    parent.realloc = bucket_realloc;
    parent.free = bucket_free;
    parent.user = &bucket;
    sink.write = capture_write;
    sink.user = &cap;
    sink.min_level = LNV_LOG_INFO;
    d.allocator = &parent;
    d.log = &sink;
    d.flags = LNV_CONTEXT_TRACK_ALLOCATIONS | LNV_CONTEXT_CHECK_THREAD;
    LNV_CHECK_OK(lnv_context_create(&d, &ctx));
    LNV_REQUIRE(ctx != NULL);
    LNV_CHECK_OK(lnv_context_create(NULL, &ctx2));   /* several contexts coexist */
    LNV_CHECK(lnv_context_allocator(ctx) != lnv_context_allocator(ctx2));
    LNV_CHECK_OK(lnv_context_check_thread(ctx));

    LNV_LOG_DEBUGF(ctx, "test", "filtered %d", 1);
    LNV_CHECK_EQ_INT(cap.count, 0);
    LNV_LOG_INFOF(ctx, "test", "hello %s", "log");
    LNV_CHECK_EQ_INT(cap.count, 1);
    LNV_CHECK(strcmp(cap.last_message, "hello log") == 0);

    LNV_CHECK_EQ_INT(lnv_context_fail(ctx, LNV_ERR_IO, "cannot open %s", "x.png"), LNV_ERR_IO);
    LNV_CHECK(strcmp(lnv_context_last_error(ctx), "cannot open x.png") == 0);
    LNV_CHECK(strcmp(lnv_context_last_error(ctx2), "") == 0);
    lnv_context_clear_error(ctx);
    LNV_CHECK(strcmp(lnv_context_last_error(ctx), "") == 0);

    /* leak detection: one object and one allocation left behind */
    lnv_context_object_created(ctx);
    p = lnv_alloc(lnv_context_allocator(ctx), 64, 16);
    LNV_CHECK(p != NULL);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 1);
    cap.count = 0;
    lnv_context_destroy(ctx);
    LNV_CHECK(cap.count >= 2);                 /* "live objects" + "leaked allocations" (+ block detail) */
    LNV_CHECK_EQ_U64(cap.last_level, LNV_LOG_ERROR);
    bucket_release_all(&bucket);   /* reclaim the intentionally leaked block */
    lnv_context_destroy(ctx2);
}

static void wrong_thread_probe(void *user)
{
    LnvContext *ctx = (LnvContext *)user;
    LNV_CHECK_EQ_INT(lnv_context_check_thread(ctx), LNV_ERR_WRONG_THREAD);
}

static void test_context_wrong_thread(void)
{
    LnvContext *ctx;
    LnvThread *t;
    LnvContextDesc d = lnv_context_desc_default();
    d.flags = LNV_CONTEXT_CHECK_THREAD;
    LNV_CHECK_OK(lnv_context_create(&d, &ctx));
    LNV_CHECK_OK(lnv_thread_create(NULL, wrong_thread_probe, ctx, NULL, &t));
    lnv_thread_join(t);
    lnv_context_destroy(ctx);
}

static void test_context_bad_desc(void)
{
    LnvContext *ctx = (LnvContext *)(uintptr_t)1;
    LnvContextDesc d = lnv_context_desc_default();
    d.size = 4;
    LNV_CHECK_EQ_INT(lnv_context_create(&d, &ctx), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(ctx == NULL);
    LNV_CHECK_EQ_INT(lnv_context_create(NULL, NULL), LNV_ERR_INVALID_ARGUMENT);
    d = lnv_context_desc_default();
    d.job_threads = LNV_JOB_POOL_MAX_THREADS + 1u;
    LNV_CHECK_EQ_INT(lnv_context_create(&d, &ctx), LNV_ERR_INVALID_ARGUMENT);
    lnv_context_destroy(NULL);
}

/* A program compiled against the first header version (no job fields) keeps working. */
static void test_context_old_desc(void)
{
    LnvContext *ctx = NULL;
    LnvContextDesc d = lnv_context_desc_default();
    d.size = (uint32_t)(offsetof(LnvContextDesc, flags) + sizeof(d.flags));
    d.flags = 0;
    d.jobs = (const LnvJobExecutor *)(uintptr_t)0x10;   /* garbage beyond `size`: must not be read */
    d.job_threads = 12345;
    LNV_CHECK_OK(lnv_context_create(&d, &ctx));
    LNV_REQUIRE(ctx != NULL);
    LNV_CHECK(lnv_context_jobs(ctx) == lnv_job_inline_executor());
    lnv_context_destroy(ctx);
}

static LnvAtomicU64 g_ctx_job_runs;

static void ctx_job(void *user)
{
    LnvContext *ctx = (LnvContext *)user;
    void *p = lnv_alloc(lnv_context_allocator(ctx), 32, 16);   /* jobs may allocate from the context */
    if (p != NULL) lnv_free(lnv_context_allocator(ctx), p, 32, 16);
    (void)lnv_atomic_fetch_add_u64(&g_ctx_job_runs, 1u, LNV_ORDER_RELAXED);
}

static void test_context_jobs(void)
{
    LnvContext *ctx = NULL;
    LnvContextDesc d = lnv_context_desc_default();
    const LnvJobExecutor *ex;
    static LnvJob jobs[256];
    LnvJobGroup g;
    size_t i;
    /* default: no threads */
    LNV_CHECK_OK(lnv_context_create(NULL, &ctx));
    LNV_REQUIRE(ctx != NULL);
    LNV_CHECK(lnv_context_jobs(ctx) == lnv_job_inline_executor());
    lnv_context_destroy(ctx);
    /* owned worker pool */
    d.flags |= LNV_CONTEXT_JOB_THREADS | LNV_CONTEXT_TRACK_ALLOCATIONS;
    d.job_threads = 2;
    LNV_CHECK_OK(lnv_context_create(&d, &ctx));
    LNV_REQUIRE(ctx != NULL);
    ex = lnv_context_jobs(ctx);
    LNV_CHECK(ex != lnv_job_inline_executor() && ex->concurrency == 2 && ex->help != NULL);
    LNV_CHECK_OK(lnv_job_group_init(&g));
    for (i = 0; i < 256; ++i) jobs[i] = lnv_job_make(ctx_job, ctx, LNV_JOB_PRIORITY_NORMAL);
    LNV_CHECK_OK(lnv_job_submit(ex, &g, jobs, 128));
    lnv_job_group_wait(&g, ex);
    lnv_job_group_destroy(&g);
    LNV_CHECK_OK(lnv_job_submit(ex, NULL, jobs + 128, 128));   /* still queued at destroy: drained first */
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_U64(lnv_atomic_load_u64(&g_ctx_job_runs, LNV_ORDER_RELAXED), 256);
}

static void test_native_surface(void)
{
    LnvNativeSurface s;
    int dummy = 0;
    memset(&s, 0, sizeof(s));
    LNV_CHECK(!lnv_native_surface_is_valid(NULL));
    LNV_CHECK(!lnv_native_surface_is_valid(&s));   /* kind NONE */
    s.kind = LNV_NATIVE_SURFACE_WIN32;
    LNV_CHECK(!lnv_native_surface_is_valid(&s));
    s.window = &dummy;
    LNV_CHECK(lnv_native_surface_is_valid(&s));
    s.kind = LNV_NATIVE_SURFACE_WAYLAND;            /* needs display too */
    LNV_CHECK(!lnv_native_surface_is_valid(&s));
    s.display = &dummy;
    LNV_CHECK(lnv_native_surface_is_valid(&s));
    s.kind = LNV_NATIVE_SURFACE_XLIB;               /* window id, not pointer */
    LNV_CHECK(!lnv_native_surface_is_valid(&s));
    s.window_id = 0x400001u;
    LNV_CHECK(lnv_native_surface_is_valid(&s));
    s.kind = LNV_NATIVE_SURFACE_KIND_COUNT;
    LNV_CHECK(!lnv_native_surface_is_valid(&s));
    LNV_CHECK(strcmp(lnv_native_surface_kind_name(LNV_NATIVE_SURFACE_ANDROID), "android") == 0);
    LNV_CHECK(strcmp(lnv_native_surface_kind_name(99), "invalid") == 0);
}

typedef struct NextIdArgs {
    LnvContext *ctx;
    uint32_t *out;
    uint32_t count;
} NextIdArgs;

static void next_id_worker(void *arg)
{
    NextIdArgs *a = (NextIdArgs *)arg;
    uint32_t i;
    for (i = 0u; i < a->count; ++i) {
        a->out[i] = lnv_context_next_id(a->ctx);
    }
}

static void test_context_next_id(void)
{
    LnvContext *ctx = NULL;
    uint32_t a, b, c;
    uint32_t ids[4][256];
    uint8_t seen[1028];
    NextIdArgs args[4];
    LnvThread *threads[4];
    uint32_t t, i;

    LNV_CHECK_EQ_INT(lnv_context_next_id(NULL), 0u);
    LNV_CHECK_OK(lnv_context_create(NULL, &ctx));
    LNV_REQUIRE(ctx != NULL);

    a = lnv_context_next_id(ctx);
    b = lnv_context_next_id(ctx);
    c = lnv_context_next_id(ctx);
    LNV_CHECK_EQ_INT(a, 1u);
    LNV_CHECK_EQ_INT(b, 2u);
    LNV_CHECK_EQ_INT(c, 3u);

    memset(seen, 0, sizeof(seen));
    for (t = 0u; t < 4u; ++t) {
        args[t].ctx = ctx;
        args[t].out = ids[t];
        args[t].count = 256u;
        LNV_REQUIRE(lnv_thread_create(NULL, next_id_worker, &args[t], "next-id", &threads[t]) == LNV_OK);
    }
    for (t = 0u; t < 4u; ++t) {
        lnv_thread_join(threads[t]);
    }
    for (t = 0u; t < 4u; ++t) {
        for (i = 0u; i < 256u; ++i) {
            uint32_t v = ids[t][i];
            LNV_CHECK(v >= 4u && v < 1028u);
            if (v >= 4u && v < 1028u) {
                LNV_CHECK_EQ_INT(seen[v], 0u);
                seen[v] = 1u;
            }
        }
    }
    lnv_context_destroy(ctx);
}

LNV_TEST_SUITE(context) = {
    {"context.lifecycle", test_context_lifecycle},
    {"context.native_surface", test_native_surface},
    {"context.wrong_thread", test_context_wrong_thread},
    {"context.bad_desc", test_context_bad_desc},
    {"context.old_desc", test_context_old_desc},
    {"context.jobs", test_context_jobs},
    {"context.next_id", test_context_next_id},
};
LNV_TEST_SUITE_COUNT(context);
