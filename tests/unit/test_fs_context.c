/*
 * Tests: path normalization, file systems, context.
 * SPDX-License-Identifier: MIT
 */
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(_POSIX_C_SOURCE)
#  define _POSIX_C_SOURCE 200809L
#endif
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(_DEFAULT_SOURCE)
#  define _DEFAULT_SOURCE 1   /* syscall */
#endif
#include "files_fixture.h"
#include "lnv_test.h"
#include "lunivect/core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(LNV_PLATFORM_WINDOWS)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <sddl.h>
#  include <direct.h>
#else
#  include <fcntl.h>
#  include <sys/socket.h>
#  include <sys/stat.h>
#  include <sys/un.h>
#  include <unistd.h>
#endif
#if defined(LNV_PLATFORM_LINUX)
#  include <signal.h>
#  ifndef F_SETLEASE   /* needs _GNU_SOURCE */
#    define F_SETLEASE 1024
#  endif
#endif
#if defined(LNV_PLATFORM_LINUX) || defined(LNV_PLATFORM_ANDROID)
#  include <errno.h>
#  include <linux/filter.h>
#  include <linux/seccomp.h>
#  include <signal.h>
#  include <stddef.h>
#  include <sys/prctl.h>
#  include <sys/syscall.h>
#  include <sys/wait.h>
#endif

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
        {"CONIN$", LNV_ERR_INVALID_ARGUMENT, ""},
        {"conout$.txt", LNV_ERR_INVALID_ARGUMENT, ""},
        {"dir/NUL.txt", LNV_ERR_INVALID_ARGUMENT, ""},
        {"COM0", LNV_ERR_INVALID_ARGUMENT, ""},
        {"LPT0.log", LNV_ERR_INVALID_ARGUMENT, ""},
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
    (void)snprintf(path_out, cap, "%s", name);
    return lnv_fs_write_all(path_out, content, strlen(content), LNV_FS_REPLACE) == LNV_OK ? path_out : NULL;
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
    LnvFileSystem *dfs = NULL;
    void *data = NULL;
    size_t size = 0;
    LNV_REQUIRE(write_temp_file("lnv_test_dirfs.txt", "rooted", path, sizeof(path)) != NULL);
    LNV_CHECK_OK(lnv_dir_file_system_create(NULL, ".", &dfs));
    LNV_CHECK_OK(lnv_fs_read_all(dfs, "lnv_test_dirfs.txt", NULL, 1024, &data, &size));
    LNV_CHECK(size == 6 && memcmp(data, "rooted", 6) == 0);
    lnv_free(lnv_default_allocator(), data, size + 1, 1);
    LNV_CHECK_EQ_INT(lnv_fs_read_all(dfs, "../lnv_test_dirfs.txt", NULL, 1024, &data, &size),
                     LNV_ERR_ACCESS_DENIED);
    LNV_CHECK_EQ_INT(lnv_fs_read_all(dfs, "/lnv_test_dirfs.txt", NULL, 1024, &data, &size),
                     LNV_ERR_INVALID_ARGUMENT);
    lnv_dir_file_system_destroy(dfs);
    (void)remove(path);
}

/* [KI-383] Only regular files are resources. Opening a FIFO waits for somebody to write to it: that must not happen. */
static void test_dir_opens_regular_files_only(void)
{
    static const char folder[] = "lnv_test_dirfs.d";
    LnvFileSystem *dfs = NULL;
    LnvFile *file = NULL;
#if !defined(LNV_PLATFORM_WINDOWS)
    static const char name[] = "lnv_test_dirfs.fifo", sock[] = "lnv_test_dirfs.sock";
    struct sockaddr_un addr;
    LnvResult r;
    int other_end, s;
#endif
    LNV_CHECK_OK(lnv_dir_file_system_create(NULL, ".", &dfs));
#if defined(LNV_PLATFORM_WINDOWS)
    (void)_mkdir(folder);
#else
    (void)mkdir(folder, 0700);
#endif
    LNV_CHECK_EQ_INT(dfs->open_read(dfs->user, folder, &file), LNV_ERR_NOT_FOUND);
    LNV_CHECK(file == NULL);
    LNV_CHECK_EQ_INT(lnv_native_file_system()->open_read(NULL, folder, &file), LNV_ERR_NOT_FOUND);
    LNV_CHECK(file == NULL);
#if defined(LNV_PLATFORM_WINDOWS)
    (void)_rmdir(folder);
#else
    (void)rmdir(folder);

    (void)unlink(sock);
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, sock, sizeof(sock));
    s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (s >= 0 && bind(s, (const struct sockaddr *)(const void *)&addr, (socklen_t)sizeof(addr)) == 0) {
        LNV_CHECK_EQ_INT(dfs->open_read(dfs->user, sock, &file), LNV_ERR_NOT_FOUND);
        LNV_CHECK(file == NULL);
    } else {
        printf("  SKIP: no sockets in this directory\n");
    }
    if (s >= 0) (void)close(s);
    (void)unlink(sock);

    (void)unlink(name);
    if (files_can_make_pipe(".")) {
        LNV_REQUIRE(files_make_pipe(name));
        other_end = open(name, O_RDWR | O_NONBLOCK);   /* so that a wrong open returns, and the test fails and does not hang */
        LNV_CHECK(other_end >= 0);
        r = dfs->open_read(dfs->user, name, &file);
        LNV_CHECK_EQ_INT(r, LNV_ERR_NOT_FOUND);
        LNV_CHECK(file == NULL);
        if (r == LNV_OK) dfs->close(dfs->user, file);
        if (other_end >= 0) (void)close(other_end);
        if (r == LNV_ERR_NOT_FOUND) LNV_CHECK_EQ_INT(dfs->open_read(dfs->user, name, &file), LNV_ERR_NOT_FOUND);
        (void)unlink(name);
    }
#endif
    lnv_dir_file_system_destroy(dfs);
}

#if defined(LNV_PLATFORM_LINUX)
typedef struct LeaseJob {
    int  fd;
    bool swap;
} LeaseJob;

static void lease_thread(void *user)
{
    const LeaseJob *job = (const LeaseJob *)user;
    lnv_sleep_ns(60 * LNV_NS_PER_MS);
    if (job->swap) {
        LNV_CHECK(rename("lnv_test_lease.fifo", "lnv_test_lease.txt") == 0);
        lnv_sleep_ns(300 * LNV_NS_PER_MS);
    }
    (void)fcntl(job->fd, F_SETLEASE, F_UNLCK);
}

/* [KI-383] A file server may hold a lease on a file: it is asked to give it up, and the open waits for that. If a FIFO takes the
 * name meanwhile, there must be no waiting for that one. */
static void test_dir_waits_for_a_lease(void)
{
    static const char name[] = "lnv_test_lease.txt", fifo[] = "lnv_test_lease.fifo";
    void (*old_handler)(int) = signal(SIGIO, SIG_IGN); /* tells the holder; it would end the process */
    LnvFileSystem *dfs = NULL;
    int k;
    LNV_CHECK_OK(lnv_dir_file_system_create(NULL, ".", &dfs));
    for (k = 0; k < 2; ++k) {
        LeaseJob job;
        LnvThread *thread = NULL;
        LnvFile *file = NULL;
        char path[256];
        (void)unlink(name);
        (void)unlink(fifo);
        LNV_REQUIRE(write_temp_file(name, "leased", path, sizeof(path)) != NULL);
        LNV_REQUIRE(mkfifo(fifo, 0600) == 0);
        job.swap = k == 1;
        job.fd = open(name, O_RDWR);
        LNV_REQUIRE(job.fd >= 0);
        if (fcntl(job.fd, F_SETLEASE, F_WRLCK) != 0) {
            printf("  SKIP: no leases on this file system\n");
        } else if (lnv_thread_create(NULL, lease_thread, &job, "lease", &thread) == LNV_OK) {
            LNV_CHECK_EQ_INT(dfs->open_read(dfs->user, name, &file), k == 0 ? LNV_OK : LNV_ERR_NOT_FOUND);
            if (file != NULL) dfs->close(dfs->user, file);
            lnv_thread_join(thread);
        }
        (void)close(job.fd);
    }
    (void)unlink(name);
    (void)unlink(fifo);
    lnv_dir_file_system_destroy(dfs);
    (void)signal(SIGIO, old_handler);
}
#endif

static void test_file_view(void)
{
    char path[256], empty_path[256];
    LnvFileView v;
    const LnvFileSystem *fs = lnv_native_file_system();
    LnvFileSystem *dfs = NULL;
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
    LNV_CHECK_OK(lnv_dir_file_system_create(NULL, ".", &dfs));
    LNV_CHECK_OK(lnv_fs_view_open(dfs, "lnv_test_view.bin", LNV_FS_VIEW_MAP, NULL, 1024, &v));
    LNV_CHECK(v.mapped_ && v.size == 12 && memcmp(v.data, "mapped bytes", 12) == 0);
    lnv_fs_view_close(&v);
    lnv_dir_file_system_destroy(dfs);
    (void)remove(path);
    (void)remove(empty_path);
}

/* res:// names must behave the same on case-insensitive (NTFS, APFS) and case-sensitive file systems. */
static void test_dir_exact_names(void)
{
    char path[256];
    char sub_path[256];
    LnvFileSystem *dfs = NULL;
    void *data = NULL;
    size_t size = 0;
    LnvResult r;
    LNV_REQUIRE(write_temp_file("lnv_Case_Test.txt", "case", path, sizeof(path)) != NULL);
    LNV_CHECK_OK(lnv_dir_file_system_create(NULL, ".", &dfs));
    LNV_CHECK_OK(lnv_fs_read_all(dfs, "lnv_Case_Test.txt", NULL, 1024, &data, &size));
    lnv_free(lnv_default_allocator(), data, size + 1, 1);
    r = lnv_fs_read_all(dfs, "lnv_case_test.txt", NULL, 1024, &data, &size);
    LNV_CHECK_EQ_INT(r, LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(lnv_fs_read_all(dfs, "LNV_CASE_TEST.TXT", NULL, 1024, &data, &size), LNV_ERR_NOT_FOUND);

    /* Nested directory and file casing must both match strictly (verifies directory component on NTFS/APFS). */
#if defined(LNV_PLATFORM_WINDOWS)
    (void)_mkdir("lnv_CaseSub");
#else
    (void)mkdir("lnv_CaseSub", 0755);
#endif
    LNV_REQUIRE(write_temp_file("lnv_CaseSub/Nested_Case.txt", "nested", sub_path, sizeof(sub_path)) != NULL);
    LNV_CHECK_OK(lnv_fs_read_all(dfs, "lnv_CaseSub/Nested_Case.txt", NULL, 1024, &data, &size));
    lnv_free(lnv_default_allocator(), data, size + 1, 1);
    LNV_CHECK_EQ_INT(lnv_fs_read_all(dfs, "lnv_casesub/Nested_Case.txt", NULL, 1024, &data, &size),
                     LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(lnv_fs_read_all(dfs, "lnv_CaseSub/nested_case.txt", NULL, 1024, &data, &size),
                     LNV_ERR_NOT_FOUND);
    lnv_dir_file_system_destroy(dfs);
    (void)remove(sub_path);
#if defined(LNV_PLATFORM_WINDOWS)
    (void)_rmdir("lnv_CaseSub");
#else
    (void)rmdir("lnv_CaseSub");
#endif

    /* the native file system is not a resource file system: it follows the OS rules */
    r = lnv_fs_read_all(lnv_native_file_system(), "lnv_case_test.txt", NULL, 1024, &data, &size);
    if (r == LNV_OK) lnv_free(lnv_default_allocator(), data, size + 1, 1);
#if defined(LNV_PLATFORM_WINDOWS)
    LNV_CHECK_OK(r);
#endif
    (void)remove(path);
}

#if defined(LNV_PLATFORM_MACOS)
/* Cold-cache APFS case-sensitivity test (T4S-MAC-02): create a case-insensitive APFS disk image
 * via hdiutil, populate files, detach to evict every vnode/name-cache entry, re-attach, and
 * perform the VERY FIRST lookup with wrong casing. Must return LNV_ERR_NOT_FOUND. */
static void test_dir_exact_names_apfs_cold_cache(void)
{
    char base[128], dmg[192], mnt[192], sub_dir[256], f1[256], f2[256], cmd[640];
    unsigned long pid = (unsigned long)getpid();
    LnvFileSystem *dfs = NULL;
    void *data = NULL;
    size_t size = 0;
    LnvResult r;
    int rc;

    (void)snprintf(base, sizeof(base), "/tmp/lnv_apfs_cold_%lu", pid);
    (void)snprintf(dmg, sizeof(dmg), "%s/case.dmg", base);
    (void)snprintf(mnt, sizeof(mnt), "%s/mnt", base);
    (void)snprintf(sub_dir, sizeof(sub_dir), "%s/lnv_CaseSub", mnt);
    (void)snprintf(f1, sizeof(f1), "%s/lnv_Case_Test.txt", mnt);
    (void)snprintf(f2, sizeof(f2), "%s/lnv_CaseSub/Nested_Case.txt", mnt);

    (void)mkdir(base, 0755);
    (void)mkdir(mnt, 0755);

    (void)snprintf(cmd, sizeof(cmd),
                   "hdiutil create -size 16m -fs APFS -volname LnvCase%lu -ov -quiet \"%s\"", pid, dmg);
    rc = system(cmd);
    LNV_REQUIRE(rc == 0);

    (void)snprintf(cmd, sizeof(cmd),
                   "hdiutil attach -nobrowse -mountpoint \"%s\" -quiet \"%s\"", mnt, dmg);
    rc = system(cmd);
    if (rc != 0) {
        (void)remove(dmg);
        (void)rmdir(mnt);
        (void)rmdir(base);
        LNV_REQUIRE(rc == 0);
    }

    {
        char tmp_out[256];
        bool ok_write = write_temp_file(f1, "cold_case", tmp_out, sizeof(tmp_out)) != NULL
                        && mkdir(sub_dir, 0755) == 0
                        && write_temp_file(f2, "cold_nested", tmp_out, sizeof(tmp_out)) != NULL;
        LNV_CHECK(ok_write);
    }

    /* Detach completely to evict all vnode and name-cache entries for this volume. */
    (void)snprintf(cmd, sizeof(cmd), "hdiutil detach -quiet \"%s\"", mnt);
    rc = system(cmd);
    if (rc != 0) {
        (void)snprintf(cmd, sizeof(cmd), "hdiutil detach -force -quiet \"%s\"", mnt);
        rc = system(cmd);
    }
    if (rc != 0) {
        (void)remove(dmg);
        (void)rmdir(mnt);
        (void)rmdir(base);
        LNV_REQUIRE(rc == 0);
    }

    /* Re-attach cold and immediately test wrong-case lookups FIRST before any exact-case lookup. */
    (void)snprintf(cmd, sizeof(cmd),
                   "hdiutil attach -nobrowse -mountpoint \"%s\" -quiet \"%s\"", mnt, dmg);
    rc = system(cmd);
    if (rc != 0) {
        (void)remove(dmg);
        (void)rmdir(mnt);
        (void)rmdir(base);
        LNV_REQUIRE(rc == 0);
    }

    LNV_CHECK_OK(lnv_dir_file_system_create(NULL, mnt, &dfs));

    r = lnv_fs_read_all(dfs, "lnv_case_test.txt", NULL, 1024, &data, &size);
    if (r == LNV_OK) lnv_free(lnv_default_allocator(), data, size + 1u, 1u);
    LNV_CHECK_EQ_INT(r, LNV_ERR_NOT_FOUND);

    r = lnv_fs_read_all(dfs, "lnv_casesub/Nested_Case.txt", NULL, 1024, &data, &size);
    if (r == LNV_OK) lnv_free(lnv_default_allocator(), data, size + 1u, 1u);
    LNV_CHECK_EQ_INT(r, LNV_ERR_NOT_FOUND);

    r = lnv_fs_read_all(dfs, "lnv_CaseSub/nested_case.txt", NULL, 1024, &data, &size);
    if (r == LNV_OK) lnv_free(lnv_default_allocator(), data, size + 1u, 1u);
    LNV_CHECK_EQ_INT(r, LNV_ERR_NOT_FOUND);

    /* Prove the mounted APFS volume is actually case-insensitive via native OS open. */
    {
        char native_wrong[256];
        (void)snprintf(native_wrong, sizeof(native_wrong), "%s/lnv_case_test.txt", mnt);
        r = lnv_fs_read_all(lnv_native_file_system(), native_wrong, NULL, 1024, &data, &size);
        LNV_CHECK_OK(r);
        if (r == LNV_OK) lnv_free(lnv_default_allocator(), data, size + 1u, 1u);
    }

    /* Exact casing still succeeds on the same cold-mounted volume. */
    r = lnv_fs_read_all(dfs, "lnv_Case_Test.txt", NULL, 1024, &data, &size);
    LNV_CHECK_OK(r);
    if (r == LNV_OK) {
        LNV_CHECK(size == 9u && memcmp(data, "cold_case", 9u) == 0);
        lnv_free(lnv_default_allocator(), data, size + 1u, 1u);
    }
    r = lnv_fs_read_all(dfs, "lnv_CaseSub/Nested_Case.txt", NULL, 1024, &data, &size);
    LNV_CHECK_OK(r);
    if (r == LNV_OK) {
        LNV_CHECK(size == 11u && memcmp(data, "cold_nested", 11u) == 0);
        lnv_free(lnv_default_allocator(), data, size + 1u, 1u);
    }
    lnv_dir_file_system_destroy(dfs);

    (void)snprintf(cmd, sizeof(cmd), "hdiutil detach -quiet \"%s\"", mnt);
    if (system(cmd) != 0) {
        (void)snprintf(cmd, sizeof(cmd), "hdiutil detach -force -quiet \"%s\"", mnt);
        (void)system(cmd);
    }
    (void)remove(dmg);
    (void)rmdir(mnt);
    (void)rmdir(base);
    printf("  fs.dir_exact_names_apfs_cold_cache: verified cold APFS mount via hdiutil\n");
}
#endif

static void test_fs_seek(void)
{
    char path[256];
    const LnvFileSystem *nfs = lnv_native_file_system();
    LnvFileSystem *dfs = NULL;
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
    LNV_CHECK_OK(lnv_dir_file_system_create(NULL, ".", &dfs));
    LNV_REQUIRE(dfs->seek != NULL);
    LNV_CHECK_OK(dfs->open_read(dfs->user, "lnv_test_seek.bin", &f));
    LNV_CHECK_OK(dfs->seek(dfs->user, f, 10u));
    LNV_CHECK_OK(dfs->read(dfs->user, f, buf, 6u, &got));
    LNV_CHECK(got == 6u && memcmp(buf, "ABCDEF", 6u) == 0);
    LNV_CHECK_EQ_INT(dfs->seek(dfs->user, f, 99u), LNV_ERR_INVALID_ARGUMENT);
    dfs->close(dfs->user, f);
    lnv_dir_file_system_destroy(dfs);

    (void)remove(path);
}

/* KI-008: POSIX LnvDirFileSystem must refuse symlink escape, intra-root links, multi-hop and loops. */
static void test_dir_symlink_escape(void)
{
#if defined(LNV_PLATFORM_WINDOWS)
    /* Windows final-path verification is covered by test_dir_exact_names; creating symlinks
     * on Windows requires SeCreateSymbolicLinkPrivilege or Developer Mode. */
    printf("  fs.dir_symlink_escape: POSIX symlink cases skipped on Windows (final-path check tested in fs.dir_exact_names)\n");
#else
    char base[128], root[192], sub[224], root_alias[192];
    char outside[224], ok_file[224], inner_file[256];
    char lnk_escape_file[256], lnk_escape_dir[256], lnk_inside[256];
    char lnk_hop1[256], lnk_chain_dir[256], lnk_loop_a[256], lnk_loop_b[256];
    LnvFileSystem *dfs = NULL;
    void *data = NULL;
    size_t size = 0;
    unsigned long pid = (unsigned long)getpid();

    (void)snprintf(base, sizeof(base), "lnv_test_ki008_%lu", pid);
    (void)snprintf(root, sizeof(root), "%s/root", base);
    (void)snprintf(sub, sizeof(sub), "%s/sub", root);
    (void)snprintf(root_alias, sizeof(root_alias), "%s/root_alias", base);
    (void)snprintf(outside, sizeof(outside), "%s/outside.txt", base);
    (void)snprintf(ok_file, sizeof(ok_file), "%s/ok.txt", root);
    (void)snprintf(inner_file, sizeof(inner_file), "%s/inner.txt", sub);
    (void)snprintf(lnk_escape_file, sizeof(lnk_escape_file), "%s/escape_file.txt", root);
    (void)snprintf(lnk_escape_dir, sizeof(lnk_escape_dir), "%s/escape_dir", root);
    (void)snprintf(lnk_inside, sizeof(lnk_inside), "%s/inside.txt", root);
    (void)snprintf(lnk_hop1, sizeof(lnk_hop1), "%s/hop1.txt", sub);
    (void)snprintf(lnk_chain_dir, sizeof(lnk_chain_dir), "%s/chain_dir", root);
    (void)snprintf(lnk_loop_a, sizeof(lnk_loop_a), "%s/loop_a", root);
    (void)snprintf(lnk_loop_b, sizeof(lnk_loop_b), "%s/loop_b", root);

    LNV_REQUIRE(mkdir(base, 0700) == 0);
    LNV_REQUIRE(mkdir(root, 0700) == 0);
    LNV_REQUIRE(mkdir(sub, 0700) == 0);
    {
        char tmp_out[256];
        LNV_REQUIRE(write_temp_file(outside, "SECRET", tmp_out, sizeof(tmp_out)) != NULL);
        LNV_REQUIRE(write_temp_file(ok_file, "OK", tmp_out, sizeof(tmp_out)) != NULL);
        LNV_REQUIRE(write_temp_file(inner_file, "INNER", tmp_out, sizeof(tmp_out)) != NULL);
    }
    LNV_REQUIRE(symlink("../outside.txt", lnk_escape_file) == 0);
    LNV_REQUIRE(symlink("..", lnk_escape_dir) == 0);
    LNV_REQUIRE(symlink("ok.txt", lnk_inside) == 0);
    LNV_REQUIRE(symlink("../escape_file.txt", lnk_hop1) == 0);
    LNV_REQUIRE(symlink("sub", lnk_chain_dir) == 0);
    LNV_REQUIRE(symlink("loop_b", lnk_loop_a) == 0);
    LNV_REQUIRE(symlink("loop_a", lnk_loop_b) == 0);
    LNV_REQUIRE(symlink("root", root_alias) == 0);

    LNV_CHECK_OK(lnv_dir_file_system_create(NULL, root, &dfs));

    /* Legitimate files inside root and nested subdirectories succeed. */
    LNV_CHECK_OK(lnv_fs_read_all(dfs, "ok.txt", NULL, 1024, &data, &size));
    LNV_CHECK(size == 2u && memcmp(data, "OK", 2u) == 0);
    lnv_free(lnv_default_allocator(), data, size + 1u, 1u);
    data = NULL;
    LNV_CHECK_OK(lnv_fs_read_all(dfs, "sub/inner.txt", NULL, 1024, &data, &size));
    LNV_CHECK(size == 5u && memcmp(data, "INNER", 5u) == 0);
    lnv_free(lnv_default_allocator(), data, size + 1u, 1u);
    data = NULL;

    /* Symlink escape (file and directory), intra-root link, multi-hop, and loops must be rejected. */
    LNV_CHECK_EQ_INT(lnv_fs_read_all(dfs, "escape_file.txt", NULL, 1024, &data, &size), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(lnv_fs_read_all(dfs, "escape_dir/outside.txt", NULL, 1024, &data, &size), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(lnv_fs_read_all(dfs, "inside.txt", NULL, 1024, &data, &size), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(lnv_fs_read_all(dfs, "sub/hop1.txt", NULL, 1024, &data, &size), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(lnv_fs_read_all(dfs, "chain_dir/inner.txt", NULL, 1024, &data, &size), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(lnv_fs_read_all(dfs, "loop_a", NULL, 1024, &data, &size), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(lnv_fs_read_all(dfs, "loop_a/x", NULL, 1024, &data, &size), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(lnv_fs_read_all(dfs, "sub", NULL, 1024, &data, &size), LNV_ERR_NOT_FOUND);
    lnv_dir_file_system_destroy(dfs);
    dfs = NULL;

    /* Root itself accessed through a symlink (like macOS /tmp -> /private/tmp) must still work
     * for real files while still rejecting links below the root. */
    LNV_CHECK_OK(lnv_dir_file_system_create(NULL, root_alias, &dfs));
    LNV_CHECK_OK(lnv_fs_read_all(dfs, "ok.txt", NULL, 1024, &data, &size));
    LNV_CHECK(size == 2u && memcmp(data, "OK", 2u) == 0);
    lnv_free(lnv_default_allocator(), data, size + 1u, 1u);
    LNV_CHECK_EQ_INT(lnv_fs_read_all(dfs, "escape_file.txt", NULL, 1024, &data, &size), LNV_ERR_NOT_FOUND);
    lnv_dir_file_system_destroy(dfs);

    (void)unlink(root_alias);
    (void)unlink(lnk_loop_b);
    (void)unlink(lnk_loop_a);
    (void)unlink(lnk_chain_dir);
    (void)unlink(lnk_hop1);
    (void)unlink(lnk_inside);
    (void)unlink(lnk_escape_dir);
    (void)unlink(lnk_escape_file);
    (void)unlink(inner_file);
    (void)unlink(ok_file);
    (void)unlink(outside);
    (void)rmdir(sub);
    (void)rmdir(root);
    (void)rmdir(base);
#endif
}

/* KI-008 contract lock: on POSIX, even symlinks whose target stays strictly inside `root`
 * (file link, sibling link, or directory link to an intra-root subdir) must be rejected with
 * LNV_ERR_NOT_FOUND, matching the documented platform difference in include/lunivect/core/fs.h. */
static void test_dir_symlink_intra_root_rejected(void)
{
#if defined(LNV_PLATFORM_WINDOWS)
    printf("  fs.dir_symlink_intra_root_rejected: POSIX-only contract test skipped on Windows (see fs.h KI-008)\n");
#else
    char base[128], root[192], sub[224];
    char target_file[224], sub_file[256];
    char lnk_same_dir[256], lnk_to_sub_file[256], lnk_from_sub_up[256], lnk_sub_dir[256];
    LnvFileSystem *dfs = NULL;
    void *data = NULL;
    size_t size = 0;
    unsigned long pid = (unsigned long)getpid();

    (void)snprintf(base, sizeof(base), "lnv_test_ki008_intra_%lu", pid);
    (void)snprintf(root, sizeof(root), "%s/root", base);
    (void)snprintf(sub, sizeof(sub), "%s/sub", root);
    (void)snprintf(target_file, sizeof(target_file), "%s/real.txt", root);
    (void)snprintf(sub_file, sizeof(sub_file), "%s/nested.txt", sub);
    (void)snprintf(lnk_same_dir, sizeof(lnk_same_dir), "%s/same_dir_link.txt", root);
    (void)snprintf(lnk_to_sub_file, sizeof(lnk_to_sub_file), "%s/to_sub_file.txt", root);
    (void)snprintf(lnk_from_sub_up, sizeof(lnk_from_sub_up), "%s/up_within_root.txt", sub);
    (void)snprintf(lnk_sub_dir, sizeof(lnk_sub_dir), "%s/sub_link", root);

    LNV_REQUIRE(mkdir(base, 0700) == 0);
    LNV_REQUIRE(mkdir(root, 0700) == 0);
    LNV_REQUIRE(mkdir(sub, 0700) == 0);
    {
        char tmp_out[256];
        LNV_REQUIRE(write_temp_file(target_file, "REAL", tmp_out, sizeof(tmp_out)) != NULL);
        LNV_REQUIRE(write_temp_file(sub_file, "NESTED", tmp_out, sizeof(tmp_out)) != NULL);
    }
    LNV_REQUIRE(symlink("real.txt", lnk_same_dir) == 0);
    LNV_REQUIRE(symlink("sub/nested.txt", lnk_to_sub_file) == 0);
    LNV_REQUIRE(symlink("../real.txt", lnk_from_sub_up) == 0);
    LNV_REQUIRE(symlink("sub", lnk_sub_dir) == 0);

    LNV_CHECK_OK(lnv_dir_file_system_create(NULL, root, &dfs));

    /* Real targets are readable directly. */
    LNV_CHECK_OK(lnv_fs_read_all(dfs, "real.txt", NULL, 1024, &data, &size));
    LNV_CHECK(size == 4u && memcmp(data, "REAL", 4u) == 0);
    lnv_free(lnv_default_allocator(), data, size + 1u, 1u);
    data = NULL;
    LNV_CHECK_OK(lnv_fs_read_all(dfs, "sub/nested.txt", NULL, 1024, &data, &size));
    LNV_CHECK(size == 6u && memcmp(data, "NESTED", 6u) == 0);
    lnv_free(lnv_default_allocator(), data, size + 1u, 1u);
    data = NULL;

    /* Every intra-root symlink form must be rejected on POSIX. */
    LNV_CHECK_EQ_INT(lnv_fs_read_all(dfs, "same_dir_link.txt", NULL, 1024, &data, &size), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(lnv_fs_read_all(dfs, "to_sub_file.txt", NULL, 1024, &data, &size), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(lnv_fs_read_all(dfs, "sub/up_within_root.txt", NULL, 1024, &data, &size), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(lnv_fs_read_all(dfs, "sub_link/nested.txt", NULL, 1024, &data, &size), LNV_ERR_NOT_FOUND);
    lnv_dir_file_system_destroy(dfs);

    (void)unlink(lnk_sub_dir);
    (void)unlink(lnk_from_sub_up);
    (void)unlink(lnk_to_sub_file);
    (void)unlink(lnk_same_dir);
    (void)unlink(sub_file);
    (void)unlink(target_file);
    (void)rmdir(sub);
    (void)rmdir(root);
    (void)rmdir(base);
#endif
}

#if !defined(LNV_PLATFORM_WINDOWS)
typedef struct SwapJob {
    char dir[256], link[256], spare[256];
    LnvAtomicU32 stop;
} SwapJob;

/* Takes turns at giving the name `dir` to a folder and to a link that leads out of the root. */
static void swap_thread(void *user)
{
    SwapJob *job = (SwapJob *)user;
    while (lnv_atomic_load_u32(&job->stop, LNV_ORDER_ACQUIRE) == 0u) {
        (void)rename(job->dir, job->spare);
        (void)rename(job->link, job->dir);
        (void)rename(job->dir, job->link);
        (void)rename(job->spare, job->dir);
    }
}

/* KI-008, KI-2053: a folder that turns into a link while a file in it is opened must not lead out of the root either. */
static void test_dir_symlink_swapped(void)
{
    enum { READS = 4000 };
    char base[128], root[160], out[160], in_file[288], out_file[192], tmp_out[288];
    uint32_t i, inside = 0, missing = 0, outside = 0;
    LnvFileSystem *dfs = NULL;
    LnvThread *thread = NULL;
    SwapJob job;
    memset(&job, 0, sizeof(job));
    (void)snprintf(base, sizeof(base), "lnv_test_swap_%lu", (unsigned long)getpid());
    (void)snprintf(root, sizeof(root), "%s/root", base);
    (void)snprintf(out, sizeof(out), "%s/out", base);
    (void)snprintf(job.dir, sizeof(job.dir), "%s/d", root);
    (void)snprintf(job.link, sizeof(job.link), "%s/link", root);
    (void)snprintf(job.spare, sizeof(job.spare), "%s/spare", root);
    (void)snprintf(in_file, sizeof(in_file), "%s/f", job.dir);
    (void)snprintf(out_file, sizeof(out_file), "%s/f", out);
    LNV_REQUIRE(mkdir(base, 0700) == 0 && mkdir(root, 0700) == 0 && mkdir(out, 0700) == 0 && mkdir(job.dir, 0700) == 0);
    LNV_REQUIRE(write_temp_file(in_file, "in", tmp_out, sizeof(tmp_out)) != NULL);
    LNV_REQUIRE(write_temp_file(out_file, "SECRET", tmp_out, sizeof(tmp_out)) != NULL);
    LNV_REQUIRE(symlink("../out", job.link) == 0);
    LNV_CHECK_OK(lnv_dir_file_system_create(NULL, root, &dfs));
    LNV_CHECK_OK(lnv_thread_create(NULL, swap_thread, &job, "swap", &thread));
    /* On a busy machine the other thread may not run for a while: until both states have been seen. */
    for (i = 0; i < READS || ((inside == 0u || missing == 0u) && i < 500u * READS); ++i) {
        void *data = NULL;
        size_t size = 0;
        LnvResult r = lnv_fs_read_all(dfs, "d/f", NULL, 1024, &data, &size);
        if (r == LNV_OK) {
            if (size == 2u && memcmp(data, "in", 2u) == 0) ++inside;
            else ++outside;
            lnv_free(lnv_default_allocator(), data, size + 1u, 1u);
        } else {
            LNV_CHECK_EQ_INT(r, LNV_ERR_NOT_FOUND);
            ++missing;
        }
    }
    lnv_atomic_store_u32(&job.stop, 1u, LNV_ORDER_RELEASE);
    lnv_thread_join(thread);
    LNV_CHECK(inside > 0u && missing > 0u);
    LNV_CHECK_EQ_U64(outside, 0u);
    lnv_dir_file_system_destroy(dfs);
    (void)unlink(in_file);
    (void)unlink(out_file);
    (void)unlink(job.link);
    (void)rmdir(job.dir);
    (void)rmdir(out);
    (void)rmdir(root);
    (void)rmdir(base);
}
#endif

#if (defined(LNV_PLATFORM_LINUX) || defined(LNV_PLATFORM_ANDROID)) && defined(SYS_openat2)
static volatile sig_atomic_t trapped_calls;

static void on_sigsys(int sig)
{
    LNV_UNUSED(sig);
    ++trapped_calls;
}

/* From now on openat2 does not reach the kernel in this process; everything else works as before. */
static bool block_openat2(uint32_t action)
{
    struct sock_filter code[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, (uint32_t)offsetof(struct seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (uint32_t)SYS_openat2, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW)
    };
    struct sock_fprog prog;
    code[2].k = action;
    prog.len = (unsigned short)LNV_ARRAY_COUNT(code);
    prog.filter = code;
    return prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == 0 && prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog, 0, 0) == 0;
}

enum { CHILD_OK = 0, CHILD_FAILED = 1, CHILD_NO_FILTER = 2 };

static int child_without_openat2(uint32_t action)
{
    (void)alarm(60); /* the parent waits for it */
    if (action == SECCOMP_RET_TRAP) {
        (void)signal(SIGSYS, on_sigsys);
        if (!block_openat2(action)) return CHILD_NO_FILTER;
        (void)syscall(SYS_openat2, -1, "", NULL, (size_t)0);
        LNV_CHECK(trapped_calls == 1);   /* the filter works */
        trapped_calls = 0;
    } else {
        long r;
        if (!block_openat2(action)) return CHILD_NO_FILTER;
        errno = 0;
        r = syscall(SYS_openat2, -1, "", NULL, (size_t)0);
        LNV_CHECK(r == -1 && errno == (int)(action & SECCOMP_RET_DATA));
    }
    test_dir_file_system();
    test_dir_opens_regular_files_only();
    test_dir_exact_names();
    test_dir_symlink_escape();
    test_dir_symlink_intra_root_rejected();
    test_dir_symlink_swapped();
    LNV_CHECK(trapped_calls == 0);
    return lnv_test_current_failed() != 0 ? CHILD_FAILED : CHILD_OK;
}

/* [KI-2053] The cases above, where openat2 cannot be used. Containers and old kernels let it fail. In every process of an
 * Android application the system answers it with SIGSYS, which ends the process: there it must not be tried at all. */
static void test_dir_without_openat2(void)
{
#if defined(LNV_PLATFORM_ANDROID)
    static const uint32_t actions[] = {SECCOMP_RET_TRAP};
#else
    static const uint32_t actions[] = {SECCOMP_RET_ERRNO | ENOSYS, SECCOMP_RET_ERRNO | EPERM};
#endif
    uint32_t i;
    for (i = 0; i < LNV_ARRAY_COUNT(actions); ++i) {
        int status = 0;
        pid_t pid;
        (void)fflush(NULL);
        pid = fork();
        LNV_REQUIRE(pid >= 0);
        if (pid == 0) {
            int code = child_without_openat2(actions[i]);
            (void)fflush(NULL);
            _exit(code);
        }
        LNV_REQUIRE(waitpid(pid, &status, 0) == pid);
        if (WIFEXITED(status) && WEXITSTATUS(status) == CHILD_NO_FILTER) {
            printf("  SKIP: no seccomp filters here\n");
            return;
        }
        LNV_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == CHILD_OK);
    }
}
#endif

#if defined(LNV_PLATFORM_WINDOWS)
static void read_all_free_(void *data, size_t size)
{
    if (data != NULL) lnv_free(lnv_default_allocator(), data, size + 1, 1);
}

/* KI-080: a junction under the root whose target ends in the requested name (root\data -> X:\...\data)
 * passed the old suffix-only final path check. The whole final path must sit under the root's own. */
static void test_dir_junction_escape(void)
{
    char outside_abs[_MAX_PATH], root_abs[_MAX_PATH], cmd[3 * _MAX_PATH], path[256];
    LnvFileSystem *dfs = NULL;
    void *data = NULL;
    size_t size = 0;
    LnvResult r;
    (void)_rmdir("lnv_jx\\root_alias");   /* leftovers of an interrupted run */
    (void)_rmdir("lnv_jx\\root\\data");
    (void)_mkdir("lnv_jx");
    (void)_mkdir("lnv_jx\\root");
    (void)_mkdir("lnv_jx\\outside");
    (void)_mkdir("lnv_jx\\outside\\data");
    LNV_REQUIRE(write_temp_file("lnv_jx\\outside\\data\\secret.txt", "secret", path, sizeof(path)) != NULL);
    LNV_REQUIRE(write_temp_file("lnv_jx\\root\\inside.txt", "inside", path, sizeof(path)) != NULL);
    LNV_REQUIRE(_fullpath(outside_abs, "lnv_jx\\outside\\data", sizeof(outside_abs)) != NULL);
    LNV_REQUIRE(_fullpath(root_abs, "lnv_jx\\root", sizeof(root_abs)) != NULL);
    /* Directory junctions need no privilege, unlike symbolic links. */
    (void)snprintf(cmd, sizeof(cmd), "mklink /J \"lnv_jx\\root\\data\" \"%s\" >NUL", outside_abs);
    LNV_REQUIRE(system(cmd) == 0);
    (void)snprintf(cmd, sizeof(cmd), "mklink /J \"lnv_jx\\root_alias\" \"%s\" >NUL", root_abs);
    LNV_REQUIRE(system(cmd) == 0);

    LNV_CHECK_OK(lnv_dir_file_system_create(NULL, "lnv_jx/root", &dfs));
    r = lnv_fs_read_all(dfs, "data/secret.txt", NULL, 1024, &data, &size);
    if (r == LNV_OK) read_all_free_(data, size);
    LNV_CHECK_EQ_INT(r, LNV_ERR_NOT_FOUND);
    LNV_CHECK_OK(lnv_fs_read_all(dfs, "inside.txt", NULL, 1024, &data, &size));
    read_all_free_(data, size);
    lnv_dir_file_system_destroy(dfs);
    dfs = NULL;

    /* The root itself may be reached through a link (as on POSIX). */
    LNV_CHECK_OK(lnv_dir_file_system_create(NULL, "lnv_jx/root_alias", &dfs));
    LNV_CHECK_OK(lnv_fs_read_all(dfs, "inside.txt", NULL, 1024, &data, &size));
    read_all_free_(data, size);
    r = lnv_fs_read_all(dfs, "data/secret.txt", NULL, 1024, &data, &size);
    if (r == LNV_OK) read_all_free_(data, size);
    LNV_CHECK_EQ_INT(r, LNV_ERR_NOT_FOUND);
    lnv_dir_file_system_destroy(dfs);

    (void)_rmdir("lnv_jx\\root_alias");   /* removes the junctions, not their targets */
    (void)_rmdir("lnv_jx\\root\\data");
    (void)remove("lnv_jx\\outside\\data\\secret.txt");
    (void)remove("lnv_jx\\root\\inside.txt");
    (void)_rmdir("lnv_jx\\outside\\data");
    (void)_rmdir("lnv_jx\\outside");
    (void)_rmdir("lnv_jx\\root");
    (void)_rmdir("lnv_jx");
}
/* [KI-385] Windows LnvDirFileSystem must walk components with FILE_OPEN_REPARSE_POINT and reject
 * junctions/symlinks BEFORE opening their targets, while still reading non-surrogate reparse points
 * such as WOF / OneDrive cloud placeholders (KI-008). */
static void test_dir_no_open_link_target(void)
{
    FilesFolder f;
    LnvFileSystem *dfs = NULL;
    LnvFile *file = NULL;
    void *held = NULL;
    void *data = NULL;
    size_t size = 0u;
    bool have_flnk = false;

    LNV_REQUIRE(files_folder_begin(&f, "ki385"));
    LNV_CHECK(files_make_dir(files_in(&f, "root")) && files_make_dir(files_in(&f, "outside")));
    LNV_CHECK(files_put(files_in(&f, "root/ok.txt"), "ok"));
    LNV_CHECK(files_put(files_in(&f, "outside/secret.txt"), "secret"));
    LNV_CHECK(files_junction(files_in(&f, "outside"), files_in(&f, "root/j")));
    have_flnk = files_symlink(files_in(&f, "outside/secret.txt"), files_in(&f, "root/flnk"), false);

    LNV_REQUIRE(lnv_dir_file_system_create(NULL, files_in(&f, "root"), &dfs) == LNV_OK);

    /* Hold outside/secret.txt exclusively (dwShareMode = 0): if open_read opens the link target
     * before checking the link, CreateFileW fails with ERROR_SHARING_VIOLATION -> LNV_ERR_ACCESS_DENIED
     * instead of LNV_ERR_NOT_FOUND. */
    held = files_hold(files_in(&f, "outside/secret.txt"));
    LNV_REQUIRE(held != NULL);
    LNV_CHECK_EQ_INT(dfs->open_read(dfs->user, "j/secret.txt", &file), LNV_ERR_NOT_FOUND);
    LNV_CHECK(file == NULL);
    if (have_flnk) {
        LNV_CHECK_EQ_INT(dfs->open_read(dfs->user, "flnk", &file), LNV_ERR_NOT_FOUND);
        LNV_CHECK(file == NULL);
    }
    files_release(held);

    /* Normal file still readable. */
    LNV_CHECK_OK(lnv_fs_read_all(dfs, "ok.txt", NULL, 1024u, &data, &size));
    LNV_CHECK(size == 2u && memcmp(data, "ok", 2u) == 0);
    read_all_free_(data, size);

    /* A folder that this user has no right to pass through. Everybody has the privilege to do it all the same. */
    {
        SECURITY_ATTRIBUTES shut;
        wchar_t wide[FILES_PATH_MAX];
        memset(&shut, 0, sizeof(shut));
        LNV_CHECK(files_make_dir(files_in(&f, "root/shut")) && files_put(files_in(&f, "root/shut/in.txt"), "in"));
        LNV_REQUIRE(MultiByteToWideChar(CP_UTF8, 0, files_in(&f, "root/shut"), -1, wide, FILES_PATH_MAX) > 0);
        LNV_REQUIRE(ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(D;;0x20;;;WD)(A;;FA;;;WD)", SDDL_REVISION_1,
                                                                         &shut.lpSecurityDescriptor, NULL));
        LNV_CHECK(SetFileSecurityW(wide, DACL_SECURITY_INFORMATION, shut.lpSecurityDescriptor));
        (void)LocalFree(shut.lpSecurityDescriptor);
        held = CreateFileW(wide, FILE_TRAVERSE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS, NULL);
        LNV_CHECK(held == INVALID_HANDLE_VALUE && GetLastError() == ERROR_ACCESS_DENIED);
        if (held != INVALID_HANDLE_VALUE) (void)CloseHandle(held);
        LNV_CHECK_OK(lnv_fs_read_all(dfs, "shut/in.txt", NULL, 1024u, &data, &size));
        LNV_CHECK(size == 2u && memcmp(data, "in", 2u) == 0);
        read_all_free_(data, size);
    }

    /* Non-surrogate reparse point (WOF compressed file, same class as OneDrive placeholders, KI-008):
     * compact /c /exe:xpress4k attaches IO_REPARSE_TAG_WOF (non-surrogate; visible via FILE_OPEN_REPARSE_POINT). */
    {
        char wof_buf[8192];
        char cmd[FILES_PATH_MAX + 64];
        size_t i;
        for (i = 0u; i < sizeof(wof_buf); ++i) wof_buf[i] = (char)('A' + (i % 26u));
        LNV_CHECK(files_write(files_in(&f, "root/wof.txt"), wof_buf, sizeof(wof_buf)));
        (void)snprintf(cmd, sizeof(cmd), "compact /c /exe:xpress4k \"%s\" >NUL 2>&1", files_in(&f, "root/wof.txt"));
        (void)system(cmd);
        data = NULL;
        size = 0u;
        LNV_CHECK_OK(lnv_fs_read_all(dfs, "wof.txt", NULL, 16384u, &data, &size));
        LNV_CHECK(size == sizeof(wof_buf) && data != NULL && memcmp(data, wof_buf, sizeof(wof_buf)) == 0);
        read_all_free_(data, size);
    }

    /* Surrogate reparse point (files_mark_link) must be refused with LNV_ERR_NOT_FOUND. */
    LNV_CHECK(files_put(files_in(&f, "root/surrogate.txt"), "x"));
    if (files_mark_link(files_in(&f, "root/surrogate.txt"), true)) {
        LNV_CHECK_EQ_INT(dfs->open_read(dfs->user, "surrogate.txt", &file), LNV_ERR_NOT_FOUND);
        LNV_CHECK(file == NULL);
        LNV_CHECK(files_mark_link(files_in(&f, "root/surrogate.txt"), false));
    }

    lnv_dir_file_system_destroy(dfs);
    files_folder_end(&f);
}
#endif

LNV_TEST_SUITE(fs) = {
    {"fs.path_normalize", test_path_normalize},
    {"fs.read_all", test_read_all},
    {"fs.dir_file_system", test_dir_file_system},
    {"fs.dir_opens_regular_files_only", test_dir_opens_regular_files_only},
#if defined(LNV_PLATFORM_LINUX)
    {"fs.dir_waits_for_a_lease", test_dir_waits_for_a_lease},
#endif
    {"fs.file_view", test_file_view},
    {"fs.dir_exact_names", test_dir_exact_names},
#if defined(LNV_PLATFORM_MACOS)
    {"fs.dir_exact_names_apfs_cold_cache", test_dir_exact_names_apfs_cold_cache},
#endif
    {"fs.seek", test_fs_seek},
    {"fs.dir_symlink_escape", test_dir_symlink_escape},
    {"fs.dir_symlink_intra_root_rejected", test_dir_symlink_intra_root_rejected},
#if !defined(LNV_PLATFORM_WINDOWS)
    {"fs.dir_symlink_swapped", test_dir_symlink_swapped},
#endif
#if (defined(LNV_PLATFORM_LINUX) || defined(LNV_PLATFORM_ANDROID)) && defined(SYS_openat2)
    {"fs.dir_without_openat2", test_dir_without_openat2},
#endif
#if defined(LNV_PLATFORM_WINDOWS)
    {"fs.dir_junction_escape", test_dir_junction_escape},
    {"fs.dir_no_open_link_target", test_dir_no_open_link_target},
#endif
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
    parent = lnv_allocator_init();
    parent.alloc = bucket_alloc;
    parent.realloc = bucket_realloc;
    parent.free = bucket_free;
    parent.user = &bucket;
    sink = lnv_log_sink_init();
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
    s.kind = 8u; /* past last known surface kind (LNV_NATIVE_SURFACE_KIND_COUNT removed in RFC-0022 B-03) */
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

LNV_DEPRECATED("RFC-0021 C17 deprecation attribute syntax check")
extern int rfc0021_deprecated_decl_only_(void);

extern int lnv_test_rfc0021_call_deprecated_c(void);
extern int lnv_test_rfc0021_smaller_baseline_compat_c(void);

static void *rfc0021_trap_alloc_(void *u, size_t sz, size_t al) { (void)u; (void)sz; (void)al; LNV_CHECK(0); return NULL; }
static void *rfc0021_trap_realloc_(void *u, void *p, size_t o, size_t n, size_t a) { (void)u; (void)p; (void)o; (void)n; (void)a; LNV_CHECK(0); return NULL; }
static void rfc0021_trap_free_(void *u, void *p, size_t sz, size_t a) { (void)u; (void)p; (void)sz; (void)a; LNV_CHECK(0); }
static LnvResult rfc0021_trap_submit_(void *s, LnvJob *j, size_t c) { (void)s; (void)j; (void)c; LNV_CHECK(0); return LNV_ERR_IO; }
static LnvResult rfc0021_trap_open_(void *u, const char *p, LnvFile **o) { (void)u; (void)p; (void)o; LNV_CHECK(0); return LNV_ERR_IO; }
static LnvResult rfc0021_trap_read_(void *u, LnvFile *f, void *d, size_t s, size_t *r) { (void)u; (void)f; (void)d; (void)s; (void)r; LNV_CHECK(0); return LNV_ERR_IO; }
static LnvResult rfc0021_trap_fsize_(void *u, LnvFile *f, uint64_t *o) { (void)u; (void)f; (void)o; LNV_CHECK(0); return LNV_ERR_IO; }
static void rfc0021_trap_close_(void *u, LnvFile *f) { (void)u; (void)f; LNV_CHECK(0); }
static void rfc0021_noop_job_(void *u) { (void)u; }
static void rfc0021_noop_range_(void *u, size_t a, size_t b) { (void)u; (void)a; (void)b; }
static void rfc0021_noop_log_(void *u, const LnvLogRecord *r) { (void)u; (void)r; }

static void test_rfc0021_host_interface_versioning(void)
{
    LnvContext *ctx = NULL;
    LnvContextDesc cd;
    LnvTrackingAllocator trk;
    LnvLogRing lring;
    LnvJob job = lnv_job_make(rfc0021_noop_job_, NULL, LNV_JOB_PRIORITY_NORMAL);
    LnvPak *pak = NULL;
    void *data = NULL;
    size_t dsz = 0u;
    LnvFileView fv;
    LNV_CHECK_EQ_INT(lnv_test_rfc0021_call_deprecated_c(), 42);

    /* 1. Default init helpers and built-in singletons carry exact 1.0 sizeof(T). */
    {
        LnvAllocator al = lnv_allocator_init();
        LnvFileSystem fs = lnv_file_system_init();
        LnvJobExecutor ex = lnv_job_executor_init();
        LnvLogSink sk = lnv_log_sink_init();
        LNV_CHECK_EQ_U64(al.size, sizeof(LnvAllocator));
        LNV_CHECK_EQ_U64(fs.size, sizeof(LnvFileSystem));
        LNV_CHECK_EQ_U64(ex.size, sizeof(LnvJobExecutor));
        LNV_CHECK_EQ_U64(sk.size, sizeof(LnvLogSink));
        LNV_CHECK_EQ_U64(lnv_default_allocator()->size, sizeof(LnvAllocator));
        LNV_CHECK_EQ_U64(lnv_native_file_system()->size, sizeof(LnvFileSystem));
        LNV_CHECK_EQ_U64(lnv_job_inline_executor()->size, sizeof(LnvJobExecutor));
        LNV_CHECK_EQ_U64(lnv_log_default_sink()->size, sizeof(LnvLogSink));
    }

    /* 2. size == 0 rejected with LNV_ERR_INVALID_ARGUMENT and zero callback calls. */
    {
        LnvAllocator z_al = lnv_allocator_init();
        LnvFileSystem z_fs = lnv_file_system_init();
        LnvJobExecutor z_ex = lnv_job_executor_init();
        LnvLogSink z_sk = lnv_log_sink_init();
        z_al.size = 0u; z_al.alloc = rfc0021_trap_alloc_; z_al.realloc = rfc0021_trap_realloc_; z_al.free = rfc0021_trap_free_;
        z_fs.size = 0u; z_fs.open_read = rfc0021_trap_open_; z_fs.read = rfc0021_trap_read_; z_fs.file_size = rfc0021_trap_fsize_; z_fs.close = rfc0021_trap_close_;
        z_ex.size = 0u; z_ex.submit = rfc0021_trap_submit_; z_ex.concurrency = 1u;
        z_sk.size = 0u; z_sk.write = rfc0021_noop_log_;

        cd = lnv_context_desc_default(); cd.allocator = &z_al;
        LNV_CHECK_EQ_INT(lnv_context_create(&cd, &ctx), LNV_ERR_INVALID_ARGUMENT);
        cd = lnv_context_desc_default(); cd.fs = &z_fs;
        LNV_CHECK_EQ_INT(lnv_context_create(&cd, &ctx), LNV_ERR_INVALID_ARGUMENT);
        cd = lnv_context_desc_default(); cd.jobs = &z_ex;
        LNV_CHECK_EQ_INT(lnv_context_create(&cd, &ctx), LNV_ERR_INVALID_ARGUMENT);
        cd = lnv_context_desc_default(); cd.log = &z_sk;
        LNV_CHECK_EQ_INT(lnv_context_create(&cd, &ctx), LNV_ERR_INVALID_ARGUMENT);

        LNV_CHECK_EQ_INT(lnv_tracking_allocator_init(&trk, &z_al), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_log_ring_init(&lring, &z_al, 8u, "test"), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_fs_read_all(&z_fs, "x", NULL, 1024u, &data, &dsz), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_fs_view_open(&z_fs, "x", LNV_FS_VIEW_MAP, NULL, 1024u, &fv), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_job_submit(&z_ex, NULL, &job, 1u), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_job_parallel_for(&z_ex, 16u, 4u, rfc0021_noop_range_, NULL), LNV_ERR_INVALID_ARGUMENT);

        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_pak_open_fs(ctx, &z_fs, "x.lnvpak", NULL, &pak), LNV_ERR_INVALID_ARGUMENT);
        lnv_context_destroy(ctx);
        ctx = NULL;
    }

    /* 3. size == LNV_*_SIZE_1_0 - 1 in exact-sized heap buffers bordering ASan redzone: rejected with zero OOB reads. */
    {
        uint32_t bad_sz;
        void *p_al = malloc(LNV_ALLOCATOR_SIZE_1_0 - 1u);
        void *p_fs = malloc(LNV_FILE_SYSTEM_SIZE_1_0 - 1u);
        void *p_ex = malloc(LNV_JOB_EXECUTOR_SIZE_1_0 - 1u);
        void *p_sk = malloc(LNV_LOG_SINK_SIZE_1_0 - 1u);
        LNV_REQUIRE(p_al != NULL && p_fs != NULL && p_ex != NULL && p_sk != NULL);
        memset(p_al, 0xA5, LNV_ALLOCATOR_SIZE_1_0 - 1u);
        memset(p_fs, 0xA5, LNV_FILE_SYSTEM_SIZE_1_0 - 1u);
        memset(p_ex, 0xA5, LNV_JOB_EXECUTOR_SIZE_1_0 - 1u);
        memset(p_sk, 0xA5, LNV_LOG_SINK_SIZE_1_0 - 1u);
        bad_sz = (uint32_t)(LNV_ALLOCATOR_SIZE_1_0 - 1u);    memcpy(p_al, &bad_sz, sizeof(bad_sz));
        bad_sz = (uint32_t)(LNV_FILE_SYSTEM_SIZE_1_0 - 1u);  memcpy(p_fs, &bad_sz, sizeof(bad_sz));
        bad_sz = (uint32_t)(LNV_JOB_EXECUTOR_SIZE_1_0 - 1u); memcpy(p_ex, &bad_sz, sizeof(bad_sz));
        bad_sz = (uint32_t)(LNV_LOG_SINK_SIZE_1_0 - 1u);     memcpy(p_sk, &bad_sz, sizeof(bad_sz));

        cd = lnv_context_desc_default(); cd.allocator = (const LnvAllocator *)p_al;
        LNV_CHECK_EQ_INT(lnv_context_create(&cd, &ctx), LNV_ERR_INVALID_ARGUMENT);
        cd = lnv_context_desc_default(); cd.fs = (const LnvFileSystem *)p_fs;
        LNV_CHECK_EQ_INT(lnv_context_create(&cd, &ctx), LNV_ERR_INVALID_ARGUMENT);
        cd = lnv_context_desc_default(); cd.jobs = (const LnvJobExecutor *)p_ex;
        LNV_CHECK_EQ_INT(lnv_context_create(&cd, &ctx), LNV_ERR_INVALID_ARGUMENT);
        cd = lnv_context_desc_default(); cd.log = (const LnvLogSink *)p_sk;
        LNV_CHECK_EQ_INT(lnv_context_create(&cd, &ctx), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_fs_read_all((const LnvFileSystem *)p_fs, "x", NULL, 64u, &data, &dsz), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_job_submit((const LnvJobExecutor *)p_ex, NULL, &job, 1u), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_tracking_allocator_init(&trk, (const LnvAllocator *)p_al), LNV_ERR_INVALID_ARGUMENT);

        free(p_al); free(p_fs); free(p_ex); free(p_sk);
    }

    /* 4. Exact LNV_*_SIZE_1_0 heap buffers bordering ASan redzone work cleanly (note: on 64-bit
     *    LNV_LOG_SINK_SIZE_1_0 == 28 < sizeof(LnvLogSink) == 32, directly proving real compiled
     *    src/core/context.c + log.c accept a table smaller than sizeof(LnvLogSink) with zero OOB reads). */
    {
        LnvFileSystem *hfs = (LnvFileSystem *)malloc(LNV_FILE_SYSTEM_SIZE_1_0);
        LnvJobExecutor *hex = (LnvJobExecutor *)malloc(LNV_JOB_EXECUTOR_SIZE_1_0);
        void *hsk_raw = malloc(LNV_LOG_SINK_SIZE_1_0);
        LnvLogSink sk_src = lnv_log_sink_init();
        LNV_REQUIRE(hfs != NULL && hex != NULL && hsk_raw != NULL);
        *hfs = *lnv_native_file_system();
        hfs->size = LNV_FILE_SYSTEM_SIZE_1_0;
        hfs->map = NULL; hfs->unmap = NULL; hfs->seek = NULL;
        *hex = *lnv_job_inline_executor();
        hex->size = LNV_JOB_EXECUTOR_SIZE_1_0;
        hex->help = NULL;
        sk_src.size = LNV_LOG_SINK_SIZE_1_0;
        sk_src.write = rfc0021_noop_log_;
        memcpy(hsk_raw, &sk_src, LNV_LOG_SINK_SIZE_1_0);

        cd = lnv_context_desc_default();
        cd.fs = hfs;
        cd.jobs = hex;
        cd.log = (const LnvLogSink *)hsk_raw;
        LNV_CHECK_EQ_INT(lnv_context_create(&cd, &ctx), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_job_submit(hex, NULL, &job, 1u), LNV_OK);
        lnv_log_write((const LnvLogSink *)hsk_raw, LNV_LOG_INFO, "test", __FILE__, __LINE__, "exact 1.0 sink ok");
        lnv_context_destroy(ctx);
        ctx = NULL;
        free(hfs);
        free(hex);
        free(hsk_raw);
    }

    /* 5. Forward larger size (future 1.x wrapper struct) accepted; trailing fields ignored. */
    {
        typedef struct GrownAllocator_ { LnvAllocator base; void *future_hook; } GrownAllocator_;
        typedef struct GrownFileSystem_ { LnvFileSystem base; void *future_stat; } GrownFileSystem_;
        typedef struct GrownJobExecutor_ { LnvJobExecutor base; void *future_cancel; } GrownJobExecutor_;
        typedef struct GrownLogSink_ { LnvLogSink base; void *future_flush; } GrownLogSink_;
        GrownAllocator_ big_al;
        GrownFileSystem_ big_fs;
        GrownJobExecutor_ big_ex;
        GrownLogSink_ big_sk;

        /* 6. Simulated 1.1+ library (sizeof(Grown*) > LNV_*_SIZE_1_0) receiving a 1.0 table:
         *    - frozen 1.0 constant equals LNV_SIZE_THROUGH of the grown struct's last 1.0 field;
         *    - a 1.0 table (size == LNV_*_SIZE_1_0) passes validation while LNV_DESC_HAS for future fields is false;
         *    - separate TU with LNV_ALLOCATOR_SIZE_1_0 < sizeof(LnvAllocator) proves inline alloc/realloc/free obey the constant. */
        LNV_STATIC_ASSERT(LNV_SIZE_THROUGH(GrownAllocator_, base.user) == LNV_ALLOCATOR_SIZE_1_0, "frozen 1.0 alloc size");
        LNV_STATIC_ASSERT(LNV_SIZE_THROUGH(GrownFileSystem_, base.seek) == LNV_FILE_SYSTEM_SIZE_1_0, "frozen 1.0 fs size");
        LNV_STATIC_ASSERT(LNV_SIZE_THROUGH(GrownJobExecutor_, base.self) == LNV_JOB_EXECUTOR_SIZE_1_0, "frozen 1.0 job size");
        LNV_STATIC_ASSERT(LNV_SIZE_THROUGH(GrownLogSink_, base.min_level) == LNV_LOG_SINK_SIZE_1_0, "frozen 1.0 log size");
        LNV_STATIC_ASSERT(LNV_ALLOCATOR_SIZE_1_0 < sizeof(GrownAllocator_), "grown alloc larger than 1.0");
        LNV_STATIC_ASSERT(LNV_FILE_SYSTEM_SIZE_1_0 < sizeof(GrownFileSystem_), "grown fs larger than 1.0");
        LNV_STATIC_ASSERT(LNV_JOB_EXECUTOR_SIZE_1_0 < sizeof(GrownJobExecutor_), "grown job larger than 1.0");
        LNV_STATIC_ASSERT(LNV_LOG_SINK_SIZE_1_0 < sizeof(GrownLogSink_), "grown log larger than 1.0");
        LNV_CHECK_EQ_INT(lnv_test_rfc0021_smaller_baseline_compat_c(), 0);

        big_al.base = *lnv_default_allocator();
        big_al.base.size = LNV_ALLOCATOR_SIZE_1_0;
        LNV_CHECK(!LNV_DESC_HAS(&big_al.base, GrownAllocator_, future_hook));
        big_al.base.size = (uint32_t)sizeof(big_al);
        LNV_CHECK(LNV_DESC_HAS(&big_al.base, GrownAllocator_, future_hook));
        big_al.future_hook = (void *)(uintptr_t)0xDEADBEEFu;

        big_fs.base = *lnv_native_file_system();
        big_fs.base.size = LNV_FILE_SYSTEM_SIZE_1_0;
        LNV_CHECK(!LNV_DESC_HAS(&big_fs.base, GrownFileSystem_, future_stat));
        big_fs.base.size = (uint32_t)sizeof(big_fs);
        LNV_CHECK(LNV_DESC_HAS(&big_fs.base, GrownFileSystem_, future_stat));
        big_fs.future_stat = (void *)(uintptr_t)0xDEADBEEFu;

        big_ex.base = *lnv_job_inline_executor();
        big_ex.base.size = LNV_JOB_EXECUTOR_SIZE_1_0;
        LNV_CHECK(!LNV_DESC_HAS(&big_ex.base, GrownJobExecutor_, future_cancel));
        big_ex.base.size = (uint32_t)sizeof(big_ex);
        LNV_CHECK(LNV_DESC_HAS(&big_ex.base, GrownJobExecutor_, future_cancel));
        big_ex.future_cancel = (void *)(uintptr_t)0xDEADBEEFu;

        big_sk.base = lnv_log_sink_init();
        big_sk.base.size = LNV_LOG_SINK_SIZE_1_0;
        LNV_CHECK(!LNV_DESC_HAS(&big_sk.base, GrownLogSink_, future_flush));
        big_sk.base.size = (uint32_t)sizeof(big_sk);
        LNV_CHECK(LNV_DESC_HAS(&big_sk.base, GrownLogSink_, future_flush));
        big_sk.base.write = rfc0021_noop_log_;
        big_sk.future_flush = (void *)(uintptr_t)0xDEADBEEFu;

        cd = lnv_context_desc_default();
        cd.allocator = &big_al.base;
        cd.fs = &big_fs.base;
        cd.jobs = &big_ex.base;
        cd.log = &big_sk.base;
        LNV_CHECK_EQ_INT(lnv_context_create(&cd, &ctx), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_job_submit(&big_ex.base, NULL, &job, 1u), LNV_OK);
        lnv_log_write(&big_sk.base, LNV_LOG_INFO, "test", __FILE__, __LINE__, "forward-size ok");
        lnv_context_destroy(ctx);
        ctx = NULL;
    }
}

static LnvResult helper_failv_(const LnvContext *ctx, LnvResult r, const char *fmt, ...) LNV_PRINTF_FORMAT(3, 4);
static LnvResult helper_failv_(const LnvContext *ctx, LnvResult r, const char *fmt, ...)
{
    va_list args;
    LnvResult out;
    va_start(args, fmt);
    out = lnv_context_failv(ctx, r, fmt, args);
    va_end(args);
    return out;
}

static void helper_logv_(const LnvContext *ctx, LnvLogLevel level, const char *fmt, ...) LNV_PRINTF_FORMAT(3, 4);
static void helper_logv_(const LnvContext *ctx, LnvLogLevel level, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    lnv_context_logv(ctx, level, "test", __FILE__, __LINE__, fmt, args);
    va_end(args);
}

static void test_context_failv_and_dir_fs_create(void)
{
    LnvTrackingAllocator tr;
    LnvAllocStats st;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvFileSystem *dfs = NULL;
    LnvAllocator bad_alloc = lnv_allocator_init();

    LNV_CHECK_OK(lnv_tracking_allocator_init(&tr, NULL));
    cd.allocator = &tr.iface;
    LNV_CHECK_OK(lnv_context_create(&cd, &ctx));
    LNV_CHECK_EQ_INT(helper_failv_(ctx, LNV_ERR_IO, "code=%d msg=%s", 42, "boom"), LNV_ERR_IO);
    LNV_CHECK(strcmp(lnv_context_last_error(ctx), "code=42 msg=boom") == 0);
    helper_logv_(ctx, LNV_LOG_DEBUG, "hello %d", 7);
    helper_logv_(NULL, LNV_LOG_DEBUG, "ignored %d", 1);

    bad_alloc.size = 0u;
    LNV_CHECK_EQ_INT(lnv_dir_file_system_create(&bad_alloc, ".", &dfs), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(dfs == NULL);
    LNV_CHECK_EQ_INT(lnv_dir_file_system_create(&tr.iface, "", &dfs), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(dfs == NULL);
    LNV_CHECK_OK(lnv_dir_file_system_create(&tr.iface, ".", &dfs));
    LNV_CHECK(dfs != NULL);
    lnv_dir_file_system_destroy(dfs);
    lnv_dir_file_system_destroy(NULL);

    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

/* On Android a real Java is needed: the device test uses it there. Elsewhere it says that there is none, and looks at nothing it is given. */
static void test_context_android_java(void)
{
#if !defined(__ANDROID__)
    int not_java = 0;
    LNV_CHECK_EQ_INT(lnv_android_set_java(&not_java, &not_java), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(not_java, 0);
#endif
    LNV_CHECK_EQ_INT(lnv_android_set_java(NULL, NULL), LNV_ERR_INVALID_ARGUMENT);
}

LNV_TEST_SUITE(context) = {
    {"context.lifecycle", test_context_lifecycle},
    {"context.native_surface", test_native_surface},
    {"context.wrong_thread", test_context_wrong_thread},
    {"context.bad_desc", test_context_bad_desc},
    {"context.old_desc", test_context_old_desc},
    {"context.jobs", test_context_jobs},
    {"context.next_id", test_context_next_id},
    {"context.rfc0021_host_interface_versioning", test_rfc0021_host_interface_versioning},
    {"context.failv_and_dir_fs_create", test_context_failv_and_dir_fs_create},
    {"context.android_java", test_context_android_java},
};
LNV_TEST_SUITE_COUNT(context);
