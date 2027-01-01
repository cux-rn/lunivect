/*
 * Lunivect Core - tests: copying a file (RFC-0039 section 4.6).
 * SPDX-License-Identifier: MIT
 *
 * Whatever happens, there is a whole copy or none: every system call fails here, also two of them, the caller cancels, the
 * process ends, and the file changes while it is copied.
 */
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1
#endif
#include "files_faults.h"
#include "files_fixture.h"
#include "lnv_test.h"

#include "../../src/core/os_path.h"
#include "lunivect/core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>
#else
#  include <dirent.h>
#  include <errno.h>
#  include <fcntl.h>
#  include <sys/stat.h>
#  include <sys/wait.h>
#  if defined(__linux__)
#    include <sys/xattr.h>
#  endif
#  include <unistd.h>
#endif

#define FC_MIB 1048576u

static unsigned char fc_data[3u * FC_MIB + 5u], fc_got[3u * FC_MIB + 64u];

static void fc_fill(void)
{
    uint32_t x = 2463534242u;
    size_t i;
    for (i = 0u; i < sizeof(fc_data); ++i) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        fc_data[i] = (unsigned char)(x >> 11);
    }
}

/* Are these the first `size` bytes of fc_data, and nothing else? */
static bool fc_has(const char *path, size_t size) { return files_read(path, fc_got, sizeof(fc_got)) == (int64_t)size && memcmp(fc_got, fc_data, size) == 0; }

typedef struct FcProgress {
    uint64_t calls, last, total;
    uint64_t stop_at;                   /* the call that says no */
    void (*meanwhile)(uint64_t call);
    bool wrong, ended;
} FcProgress;

static bool fc_progress(void *user, uint64_t done, uint64_t total)
{
    FcProgress *const p = (FcProgress *)user;
    ++p->calls;
    /* It grows, in steps of 4 MiB at most, and only the last call says that this is all. */
    if (p->ended || done > total || (done <= p->last && done != total) || done - p->last > 4u * FC_MIB || (p->calls > 1u && total != p->total)) p->wrong = true;
    p->ended = done == total;
    p->last = done;
    p->total = total;
    if (p->meanwhile != NULL) p->meanwhile(p->calls);
    return p->calls != p->stop_at;
}

static LnvResult fc_copy(const char *from, const char *to, LnvFsFlags flags, FcProgress *p)
{
    LnvFileCopyDesc desc = lnv_file_copy_desc_default();
    desc.flags = flags;
    desc.progress = p != NULL ? fc_progress : NULL;
    desc.user = p;
    return faulty_fs_copy_file(from, to, &desc);
}

/* The ways that systems and file systems do it. */
#if defined(_WIN32)
enum { FC_MODES = 2 };
#else
enum { FC_MODES = 7 };
#endif

static void fc_set(int mode)
{
#if defined(_WIN32)
    files_faults.old_ways = mode == 1;
    files_faults.halfway = mode == 1;
#else
    files_faults.range = mode == 1 || mode == 4 ? 1 : mode == 2 ? 2 : mode == 3 ? 3 : 0;
    files_faults.short_writes = mode == 4;
    files_faults.no_holes = mode == 4 || mode == 5;
    files_faults.clones = mode == 6;
    files_faults.old_ways = mode == 5 || mode == 1;
    files_faults.no_links = mode == 5;
#endif
}

/* ==== What is copied ================================================================= */

static void test_contents(void)
{
    static const size_t sizes[] = {0u, 1u, 4095u, 32768u, 32769u, FC_MIB - 1u, FC_MIB, FC_MIB + 1u, 3u * FC_MIB + 5u};
    static const int64_t then = 1234567890123456700;
    FilesFolder f;
    size_t i;
    int mode;
    fc_fill();
    LNV_REQUIRE(files_folder_enter(&f, "contents"));
    for (i = 0u; i < LNV_ARRAY_COUNT(sizes); ++i) {
        LNV_CHECK(files_write(files_in(&f, "a"), fc_data, sizes[i]) && files_set_time(files_in(&f, "a"), then));
        for (mode = 0; mode < FC_MODES; ++mode) {
            LnvFileInfo a = lnv_file_info_default(), b = lnv_file_info_default();
            FcProgress p;
            LnvResult r;
            if (sizes[i] > 32769u && mode == 4) continue;           /* a few bytes at a time */
            memset(&p, 0, sizeof(p));
            files_faults_reset(0, 0u);
            fc_set(mode);
            r = fc_copy(mode == 0 ? "a" : files_in(&f, "a"), files_in(&f, "\xE5\x9B\xBE 1.png"), 0u, &p);
            if (r != LNV_OK || !fc_has(files_in(&f, "\xE5\x9B\xBE 1.png"), sizes[i]) || files_faults.open != 0 || files_faults.inherited) {
                lnv_test_failf(__FILE__, __LINE__, "%u bytes, mode %d: %s", (unsigned)sizes[i], mode, lnv_result_name(r));
            }
            LNV_CHECK(!p.wrong && p.ended && p.total == sizes[i] && p.calls >= 1u + (sizes[i] > FC_MIB && mode != 6 ? 1u : 0u));
            LNV_CHECK_OK(lnv_fs_stat("a", 0u, &a));
            LNV_CHECK_OK(lnv_fs_stat(files_in(&f, "\xE5\x9B\xBE 1.png"), 0u, &b));
            LNV_CHECK(a.modified_ns == b.modified_ns && a.byte_size == b.byte_size && a.attributes == b.attributes);
            LNV_CHECK(memcmp(&a.id, &b.id, sizeof(a.id)) != 0 && fc_has(files_in(&f, "a"), sizes[i]) && files_count(f.path) == 2);
            LNV_CHECK(files_remove(files_in(&f, "\xE5\x9B\xBE 1.png")));
        }
    }
    /* Without a description, and to a place whose path has more than 260 characters. */
    {
        static char deep[FILES_PATH_MAX];
        LNV_CHECK(files_write(files_in(&f, "a"), fc_data, 5u));
        files_faults_reset(0, 0u);
        LNV_CHECK_OK(lnv_fs_copy_file("a", files_in(&f, "b"), NULL));
        LNV_CHECK(fc_has(files_in(&f, "b"), 5u));
        LNV_CHECK(files_make_dir(files_in(&f, "long")) && files_make_long(files_in(&f, "long"), 900u, deep, sizeof(deep) - 8u));
        memcpy(deep + strlen(deep), "/copy", 6u);
        LNV_CHECK_OK(fc_copy("a", deep, 0u, NULL));
        LNV_CHECK(fc_has(deep, 5u));
        LNV_CHECK_OK(fc_copy(deep, "c", 0u, NULL));
        LNV_CHECK(fc_has(files_in(&f, "c"), 5u) && files_count(f.path) == 4);
    }
    LNV_CHECK(files_folder_leave(&f));
}

/* What belongs to the file besides its contents. */
static void test_properties(void)
{
    FilesFolder f;
    fc_fill();
    LNV_REQUIRE(files_folder_enter(&f, "properties"));
    files_faults_reset(0, 0u);
#if defined(_WIN32)
    LNV_CHECK(files_put(files_in(&f, "a"), "abc") && files_put(files_in(&f, "a:Zone.Identifier"), "[ZoneTransfer]\r\nZoneId=3\r\n") && files_set_hidden(files_in(&f, "a")));
    LNV_CHECK_OK(fc_copy("a", "b", 0u, NULL));
    LNV_CHECK(files_has(files_in(&f, "b"), "abc") && files_has(files_in(&f, "b:Zone.Identifier"), "[ZoneTransfer]\r\nZoneId=3\r\n") && files_is_hidden(files_in(&f, "b")));
    /* A hidden file and a visible one take each other's place. */
    LNV_CHECK(files_put(files_in(&f, "c"), "c"));
    LNV_CHECK_OK(fc_copy("b", "c", LNV_FS_REPLACE, NULL));
    LNV_CHECK(files_is_hidden(files_in(&f, "c")) && files_has(files_in(&f, "c"), "abc") && files_put(files_in(&f, "d"), "d"));
    LNV_CHECK_OK(fc_copy("d", "c", LNV_FS_REPLACE, NULL));
    LNV_CHECK(!files_is_hidden(files_in(&f, "c")) && files_has(files_in(&f, "c"), "d") && !files_exists(files_in(&f, "c:Zone.Identifier")));
    /* Only the contents, not the stream, are what the caller named. */
    LNV_CHECK_EQ_INT(fc_copy("a", "e:Zone.Identifier", 0u, NULL), LNV_ERR_INVALID_ARGUMENT);
#else
    {
        const mode_t old = umask(022);
        static const struct { unsigned from, to; } modes[] = {{0600u, 0600u}, {0644u, 0644u}, {0755u, 0755u}, {0666u, 0644u}, {0777u, 0755u}, {0444u, 0444u}, {04755u, 0755u}};
        size_t i;
        for (i = 0u; i < 2u * LNV_ARRAY_COUNT(modes); ++i) {
            const size_t k = i / 2u;
            files_faults.clones = i % 2u != 0u;
            LNV_CHECK(files_put(files_in(&f, "a"), "abc") && files_set_mode(files_in(&f, "a"), modes[k].from));
            LNV_CHECK_OK(fc_copy("a", "b", LNV_FS_REPLACE, NULL));
            LNV_CHECK(files_has(files_in(&f, "b"), "abc"));
            LNV_CHECK_EQ_U64(files_mode(files_in(&f, "b")), modes[k].to);
#if defined(__APPLE__)
            /* A clone has all the permissions of the file from the beginning, so there is none if the copy may have less. */
            LNV_CHECK_EQ_INT(files_faults.cloned, i % 2u != 0u && modes[k].from == modes[k].to ? 1 : 0);
#elif defined(LNV_PLATFORM_LINUX)
            LNV_CHECK_EQ_INT(files_faults.cloned, i % 2u != 0u ? 1 : 0);
#else
            LNV_CHECK_EQ_INT(files_faults.cloned, 0);           /* Android: not even tried */
#endif
            files_faults.cloned = 0;
            LNV_CHECK(files_set_mode(files_in(&f, "a"), 0600u));
        }
        files_faults.clones = false;
        (void)umask(old);
    }
#endif
    /* Read-only: the copy too, and it can be replaced and deleted as any other of that kind. */
    LNV_CHECK(files_put(files_in(&f, "r"), "r") && files_set_read_only(files_in(&f, "r"), true));
    LNV_CHECK_OK(fc_copy("r", "r2", 0u, NULL));
    LNV_CHECK(files_has(files_in(&f, "r2"), "r") && files_put(files_in(&f, "w"), "w"));
#if defined(_WIN32)
    LNV_CHECK_EQ_INT(fc_copy("w", "r2", LNV_FS_REPLACE, NULL), LNV_ERR_ACCESS_DENIED);
    LNV_CHECK(files_has(files_in(&f, "r2"), "r") && files_set_read_only(files_in(&f, "r2"), false));
#endif
    LNV_CHECK_OK(fc_copy("w", "r2", LNV_FS_REPLACE, NULL));
    LNV_CHECK(files_has(files_in(&f, "r2"), "w") && files_faults.open == 0);
    LNV_CHECK(files_set_read_only(files_in(&f, "r"), false));
    LNV_CHECK(files_folder_leave(&f));
}

#if !defined(_WIN32)
/* The copy is in another group than the file, as if this user had it from somebody else. */
static bool fc_wrong_mode;
static int fc_seen, fc_early = -1, fc_earlies;
static const FilesFolder *fc_group_folder;
static unsigned fc_group_mode;

static void fc_other_group(int call, const char *name)
{
    struct dirent *e;
    DIR *dir;
    LNV_UNUSED(call);
    if (strcmp(name, "create") == 0) files_faults.other_group = true;       /* what fstat says from now on, so not about "a" */
    /* As soon as there is something in the new file nobody else may read that. */
    dir = opendir(fc_group_folder->path);
    while (dir != NULL && (e = readdir(dir)) != NULL) {
        struct stat st;
        if (strcmp(e->d_name, "a") == 0 || strcmp(e->d_name, "b") == 0 || e->d_name[0] == '.' ||
            fstatat(dirfd(dir), e->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
        if (st.st_size == 0) {          /* empty, but who opens it now can read what is written later */
            if ((st.st_mode & 0777u) != fc_group_mode && fc_early < 0) fc_early = openat(dirfd(dir), e->d_name, O_RDONLY | O_CLOEXEC);
            continue;
        }
        ++fc_seen;
        if ((st.st_mode & 0777u) != fc_group_mode) fc_wrong_mode = true;
    }
    if (dir != NULL) (void)closedir(dir);
}

static void test_groups(void)
{
    static const struct { unsigned from, to; } modes[] = {{0640u, 0600u}, {0664u, 0644u}, {0604u, 0600u}, {0600u, 0600u}, {0755u, 0755u}, {0777u, 0755u}, {0660u, 0600u}, {0444u, 0444u}, {0474u, 0444u}};
    const mode_t old = umask(022);
    FilesFolder f;
    size_t i;
    int mode;
    LNV_REQUIRE(files_folder_enter(&f, "groups"));
    fc_group_folder = &f;
    for (i = 0u; i < LNV_ARRAY_COUNT(modes); ++i) {
        for (mode = 0; mode < 2; ++mode) {
            LNV_CHECK(files_put(files_in(&f, "a"), "abc") && files_set_mode(files_in(&f, "a"), modes[i].from));
            files_faults_reset(0, 0u);
            files_faults.clones = mode == 1;
            files_faults.before = fc_other_group;
            fc_group_mode = modes[i].to;
            LNV_CHECK_OK(fc_copy("a", "b", LNV_FS_REPLACE, NULL));
            LNV_CHECK(files_has(files_in(&f, "b"), "abc") && files_count(f.path) == 2 && files_faults.open == 0);
            LNV_CHECK_EQ_U64(files_mode(files_in(&f, "b")), modes[i].to);
            if (fc_early >= 0) {
                char one;
                LNV_CHECK(read(fc_early, &one, 1u) == 0 && close(fc_early) == 0);
                fc_early = -1;
                ++fc_earlies;
            }
            /* In the same group nothing is taken away but what umask says. */
            files_faults_reset(0, 0u);
            files_faults.clones = mode == 1;
            LNV_CHECK_OK(fc_copy("a", "b", LNV_FS_REPLACE, NULL));
            LNV_CHECK_EQ_U64(files_mode(files_in(&f, "b")), modes[i].from & ~022u);
            LNV_CHECK(files_set_mode(files_in(&f, "a"), 0600u));
        }
    }
    /* Nobody can say which group it is: better too little. */
    LNV_CHECK(files_set_mode(files_in(&f, "a"), 0640u));
    files_faults_reset(0, 0u);
    files_faults.fail_name = "fstat";
    files_faults.fail_nth = 2;
    files_faults.fail_error = EIO;
    LNV_CHECK_OK(fc_copy("a", "b", LNV_FS_REPLACE, NULL));
    LNV_CHECK(files_faults.failed != NULL && files_mode(files_in(&f, "b")) == 0600u);
    /* And with a real one. */
    files_faults_reset(0, 0u);
    if (files_is_root()) {
        LNV_CHECK(chown(files_in(&f, "a"), (uid_t)-1, 12345) == 0 && files_set_mode(files_in(&f, "a"), 0640u));
        LNV_CHECK_OK(fc_copy("a", "b", LNV_FS_REPLACE, NULL));
        LNV_CHECK_EQ_U64(files_mode(files_in(&f, "b")), 0600u);
    }
    LNV_CHECK(!fc_wrong_mode && fc_earlies > 4 && fc_seen >= 2 * (int)LNV_ARRAY_COUNT(modes));
    (void)umask(old);
    LNV_CHECK(files_folder_leave(&f));
}
#endif

#if defined(__APPLE__)
/* A file that is locked. The system would give the lock to a clone, and then nobody could rename or delete it. */
static void test_locked(void)
{
    static const unsigned flags[] = {UF_IMMUTABLE, UF_APPEND};
    FilesFolder f;
    size_t i;
    int mode;
    LNV_REQUIRE(files_folder_enter(&f, "locked"));
    for (i = 0u; i < 2u * LNV_ARRAY_COUNT(flags); ++i) {
        for (mode = 0; mode < 2; ++mode) {
            struct stat st;
            LNV_CHECK(files_put(files_in(&f, "a"), "abc"));
            if (mode == 1) LNV_CHECK(files_put(files_in(&f, "b"), "old"));
            LNV_CHECK(chflags(files_in(&f, "a"), flags[i / 2u]) == 0);
            files_faults_reset(0, 0u);
            files_faults.clones = i % 2u != 0u;
            LNV_CHECK_OK(fc_copy("a", "b", mode == 1 ? LNV_FS_REPLACE : 0u, NULL));
            LNV_CHECK(stat(files_in(&f, "a"), &st) == 0 && (st.st_flags & flags[i / 2u]) != 0u);
            LNV_CHECK(stat(files_in(&f, "b"), &st) == 0 && (st.st_flags & (UF_IMMUTABLE | UF_APPEND)) == 0u);
            LNV_CHECK(files_has(files_in(&f, "b"), "abc") && files_count(f.path) == 2 && files_faults.open == 0);
            LNV_CHECK(chflags(files_in(&f, "a"), 0u) == 0 && files_remove(files_in(&f, "a")) && files_remove(files_in(&f, "b")));
        }
    }
    files_faults_reset(0, 0u);
    LNV_CHECK(files_folder_leave(&f));
}
#endif

#if defined(__linux__)
/* A file with an access list: its permissions of the group are the most that anybody in the list may, and not what the group
 * may. The copy has no list, so the group and everybody get only what all of them may. */
static void test_lists(void)
{
    /* What the owner, one user, the group, the most and everybody may; and what the copy gets. */
    static const struct { unsigned char may[5]; unsigned mode; } files[] = {
        {{6, 4, 0, 4, 0}, 0600u}, {{6, 6, 4, 6, 4}, 0644u}, {{6, 0, 6, 6, 4}, 0600u}, {{4, 6, 6, 6, 6}, 0466u}, {{7, 5, 7, 7, 5}, 0755u}};
    const mode_t old = umask(0);
    FilesFolder f;
    size_t i, k;
    int at, error, unread = 0;
    LNV_REQUIRE(files_folder_enter(&f, "lists"));
    for (i = 0u; i < LNV_ARRAY_COUNT(files); ++i) {
        unsigned char list[44] = {2, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0, 0xD1, 7, 0, 0, 4, 0, 0, 0, 0, 0, 0, 0, 16, 0, 0, 0, 0, 0, 0, 0, 32, 0, 0, 0, 0, 0, 0, 0};
        for (k = 0u; k < 5u; ++k) list[6u + 8u * k] = files[i].may[k];
        LNV_CHECK(files_put(files_in(&f, "a"), "abc"));
        if (setxattr(files_in(&f, "a"), "system.posix_acl_access", list, sizeof(list), 0) != 0) {
            printf("  SKIP: no access lists here\n");
            break;
        }
        /* Nothing fails; then each call, with an error that says nothing about lists. */
        for (at = 0;; ++at) {
            files_faults_reset(at, ERANGE);
            LNV_CHECK(files_put(files_in(&f, "b"), "old"));
            error = (int)fc_copy("a", "b", LNV_FS_REPLACE, NULL);
            if (at == 0) LNV_CHECK_OK((LnvResult)error);
            if (error == LNV_OK && files_faults.failed != NULL && strcmp(files_faults.failed, "fgetxattr") == 0) {
                ++unread;
                LNV_CHECK_EQ_U64(files_mode(files_in(&f, "b")), files[i].mode & 0700u);        /* nobody knows what is in it */
            } else if (error == LNV_OK) {
                LNV_CHECK_EQ_U64(files_mode(files_in(&f, "b")), files[i].mode);
            }
            LNV_CHECK(files_remove(files_in(&f, "b")));
            if (at > 0 && files_faults.failed == NULL) break;
        }
        LNV_CHECK(files_remove(files_in(&f, "a")));
    }
    LNV_CHECK(i < LNV_ARRAY_COUNT(files) || unread == (int)LNV_ARRAY_COUNT(files));
    /* A file system without lists. */
    for (k = 0u; k < 3u; ++k) {
        static const int none[] = {ENOTSUP, ENOSYS, ENODATA};
        LNV_CHECK(files_put(files_in(&f, "a"), "abc") && files_set_mode(files_in(&f, "a"), 0664u));
        for (at = 1;; ++at) {
            files_faults_reset(at, (uint32_t)none[k]);
            error = (int)fc_copy("a", "b", LNV_FS_REPLACE, NULL);
            LNV_REQUIRE(files_faults.failed != NULL);
            if (strcmp(files_faults.failed, "fgetxattr") != 0) continue;
            LNV_CHECK_OK((LnvResult)error);
            LNV_CHECK_EQ_U64(files_mode(files_in(&f, "b")), 0664u);
            break;
        }
    }
    (void)umask(old);
    files_faults_reset(0, 0u);
    LNV_CHECK(files_folder_leave(&f));
}
#endif

#if !defined(_WIN32)
/* "a" is something else all at once, in front of the first call of this name. */
static const FilesFolder *fc_now;
static const char *fc_when;
static int fc_becomes;

static void fc_change(int call, const char *name)
{
    if (fc_when == NULL || strcmp(name, fc_when) != 0) return;
    fc_when = NULL;
    if (fc_becomes == 0) LNV_CHECK(files_remove(files_in(fc_now, "a")) && files_symlink("other", files_in(fc_now, "a"), false));
    if (fc_becomes == 1) LNV_CHECK(files_remove(files_in(fc_now, "a")) && files_make_pipe(files_in(fc_now, "a")));
    if (fc_becomes == 2) {          /* longer, and the new part has something in it */
        const int fd = open(files_in(fc_now, "a"), O_WRONLY | O_CLOEXEC);
        LNV_CHECK(fd >= 0 && pwrite(fd, "new", 3u, 3 * (off_t)FC_MIB) == 3 && close(fd) == 0);
    }
    if (fc_becomes == 3) {          /* this call fails, and an earlier one has already */
        files_faults.fail_at = call;
        files_faults.error = EIO;
    }
}

static void fc_fail(const char *name, int nth, int many, int error)
{
    files_faults.fail_name = name;
    files_faults.fail_nth = nth;
    files_faults.fail_many = many;
    files_faults.fail_error = (uint32_t)error;
}

/* The space that it takes. */
static int64_t fc_occupied(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 ? (int64_t)st.st_blocks * 512 : -1;
}

static int64_t fc_size(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 ? (int64_t)st.st_size : -1;
}

/* One certain call fails, or something happens in front of it, where that must have a certain result. */
static void test_steps(void)
{
    static const char *const again[] = {"open", "create", "pread", "pwrite", "close"};
    static const struct { const char *call; int many, error; LnvResult fresh, replaces; } steps[] = {
        {"ftruncate", 1, EIO, LNV_ERR_IO, LNV_ERR_IO}, {"close", 1, EIO, LNV_ERR_IO, LNV_ERR_IO},    /* some network drives say only then that it did not work */
#if defined(__APPLE__)
        {"fsync", 1, ENOTSUP, LNV_OK, LNV_OK},          /* F_FULLFSYNC, which not every disk can do: then fsync() */
#endif
        {"fsync", 2, EIO, LNV_OK, LNV_ERR_IO}, {"futimens", 1, EPERM, LNV_OK, LNV_OK}};
    FilesFolder f;
    struct stat st;
    size_t i;
    int k;
    bool pipes;
    fc_fill();
    LNV_REQUIRE(files_folder_enter(&f, "steps"));
    pipes = files_can_make_pipe(f.path);
    fc_now = &f;
    LNV_CHECK(files_put(files_in(&f, "other"), "other"));
    /* A link or a pipe has taken the place of the file since it was looked at. Nothing is copied, and nobody waits for the pipe. */
    for (k = 0; k < (pipes ? 2 : 1); ++k) {
        LNV_CHECK(files_put(files_in(&f, "a"), "abc"));
        files_faults_reset(0, 0u);
        files_faults.before = fc_change;
        fc_when = "open";
        fc_becomes = k;
        LNV_CHECK_EQ_INT(fc_copy("a", "b", 0u, NULL), LNV_ERR_PRECONDITION);
        LNV_CHECK(fc_when == NULL && !files_exists(files_in(&f, "b")) && files_faults.open == 0 && files_remove(files_in(&f, "a")));
    }
    /* What is no file is not opened at all: for a device that could do something. And if the target cannot be replaced, nothing is copied. */
    LNV_CHECK((!pipes || files_make_pipe(files_in(&f, "pipe"))) && files_make_dir(files_in(&f, "dir")) && files_put(files_in(&f, "a"), "abc"));
    files_faults_reset(0, 0u);
    fc_fail("open", 1, 99, EIO);
    if (pipes) LNV_CHECK_EQ_INT(fc_copy("pipe", "b", 0u, NULL), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(fc_copy("dir", "b", 0u, NULL), LNV_ERR_PRECONDITION);
    fc_fail("create", 1, 99, EIO);
    if (pipes) LNV_CHECK_EQ_INT(fc_copy("a", "pipe", LNV_FS_REPLACE, NULL), LNV_ERR_ALREADY_EXISTS);
    LNV_CHECK_EQ_INT(fc_copy("a", "dir", LNV_FS_REPLACE, NULL), LNV_ERR_ALREADY_EXISTS);
    LNV_CHECK((!pipes || files_remove(files_in(&f, "pipe"))) && files_remove(files_in(&f, "dir")));
    /* A signal is no reason to stop. */
    for (i = 0u; i < LNV_ARRAY_COUNT(again); ++i) {
        LNV_CHECK(files_write(files_in(&f, "a"), fc_data, 70000u));
        files_faults_reset(0, 0u);
        fc_set(1);
        fc_fail(again[i], 1, 1, EINTR);
        LNV_CHECK_OK(fc_copy("a", "b", 0u, NULL));
        LNV_CHECK(files_faults.failed != NULL && fc_has(files_in(&f, "b"), 70000u) && files_remove(files_in(&f, "b")));
    }
    for (i = 0u; i < LNV_ARRAY_COUNT(steps); ++i) {
        for (k = 0; k < 2; ++k) {
            const LnvResult wanted = k == 0 ? steps[i].fresh : steps[i].replaces;
            LNV_CHECK(k == 0 || files_put(files_in(&f, "b"), "old"));
            files_faults_reset(0, 0u);
            fc_fail(steps[i].call, 1, steps[i].many, steps[i].error);
            LNV_CHECK_EQ_INT(fc_copy("a", "b", LNV_FS_REPLACE, NULL), wanted);
            LNV_CHECK(!files_faults.renamed_unflushed || k == 0);
            if (wanted == LNV_OK) LNV_CHECK(fc_has(files_in(&f, "b"), 70000u) && files_remove(files_in(&f, "b")));
            else LNV_CHECK(k == 0 ? !files_exists(files_in(&f, "b")) : files_has(files_in(&f, "b"), "old"));
            LNV_CHECK(k == 0 || files_remove(files_in(&f, "b")) || wanted == LNV_OK);
            LNV_CHECK(files_count(f.path) == 2 && files_faults.open == 0);
        }
    }
    /* A part of what was read is written. */
    files_faults_reset(0, 0u);
    fc_set(1);
    files_faults.half_writes = true;
    LNV_CHECK_OK(fc_copy("a", "b", 0u, NULL));
    LNV_CHECK(fc_has(files_in(&f, "b"), 70000u) && files_remove(files_in(&f, "b")));
    /* Writing that writes nothing. The first reason counts, not what happens when the file is closed after that. */
    files_faults_reset(0, 0u);
    fc_set(1);
    files_faults.no_writes = true;
    LNV_CHECK_EQ_INT(fc_copy("a", "b", 0u, NULL), LNV_ERR_NO_SPACE);
    files_faults_reset(0, 0u);
    fc_set(1);
    fc_fail("pwrite", 1, 1, ENOSPC);
    files_faults.before = fc_change;
    fc_when = "close";
    fc_becomes = 3;
    LNV_CHECK_EQ_INT(fc_copy("a", "b", 0u, NULL), LNV_ERR_NO_SPACE);
    LNV_CHECK(fc_when == NULL && files_count(f.path) == 2 && files_faults.open == 0);
#if defined(__linux__) && !defined(__ANDROID__)
    /* A file system that can clone does nothing else. */
    for (k = 0; k < 2; ++k) {
        files_faults_reset(0, 0u);
        fc_set(6);
        fc_fail(k == 0 ? "copy_file_range" : "pread", 1, 99, EIO);
        LNV_CHECK_OK(fc_copy("a", "b", 0u, NULL));
        LNV_CHECK(files_faults.failed == NULL && fc_has(files_in(&f, "b"), 70000u) && files_remove(files_in(&f, "b")));
    }
#endif
    /* Not more rights than the permissions can say, and the time of the last use is now. */
    LNV_CHECK(chmod(files_in(&f, "a"), 04755) == 0);
    files_faults_reset(0, 0u);
    LNV_CHECK_OK(fc_copy("a", "b", 0u, NULL));
    LNV_CHECK(stat(files_in(&f, "b"), &st) == 0 && (st.st_mode & 07000u) == 0u && st.st_mtime > 1000000000 && st.st_atime > 1000000000);
    LNV_CHECK(files_remove(files_in(&f, "b")));
    /* 8 MiB, of which 4 KiB are there: at the start, in the middle, at the end. */
    for (k = 0; k < 3; ++k) {
        const int fd = open(files_in(&f, "a"), O_WRONLY | O_TRUNC | O_CLOEXEC);
        LNV_CHECK(fd >= 0 && ftruncate(fd, 8 * (off_t)FC_MIB) == 0 && pwrite(fd, fc_data, 4096u, k * 4 * (off_t)FC_MIB - (k == 2 ? 4096 : 0)) == 4096 && close(fd) == 0);
        LNV_CHECK_OK(fc_copy("a", "b", 0u, NULL));
        LNV_CHECK(fc_size(files_in(&f, "b")) == 8 * (int64_t)FC_MIB);
        if (fc_occupied(files_in(&f, "a")) >= FC_MIB) printf("  SKIP: no holes in files here\n");
        else LNV_CHECK(fc_occupied(files_in(&f, "b")) < FC_MIB);
        LNV_CHECK(files_remove(files_in(&f, "b")));
    }
    /* Only a hole; and while it is copied something is added behind it. */
    LNV_CHECK(truncate(files_in(&f, "a"), 0) == 0 && truncate(files_in(&f, "a"), 2 * (off_t)FC_MIB) == 0);
    files_faults_reset(0, 0u);
    files_faults.before = fc_change;
    fc_when = "lseek";
    fc_becomes = 2;
    LNV_CHECK_OK(fc_copy("a", "b", 0u, NULL));
    LNV_CHECK(fc_when == NULL && fc_size(files_in(&f, "b")) == 2 * (int64_t)FC_MIB && files_faults.open == 0);
    files_faults_reset(0, 0u);
    LNV_CHECK(files_folder_leave(&f));
}
#endif

/* ==== What is refused ================================================================ */

static void test_refuses(void)
{
    LnvFileCopyDesc desc = lnv_file_copy_desc_default();
    FilesFolder f;
    int i;
    bool links;
    LNV_REQUIRE(files_folder_enter(&f, "refuse"));
    links = files_can_hard_link(f.path);
    files_faults_reset(0, 0u);
    LNV_CHECK(files_put(files_in(&f, "a"), "a") && files_put(files_in(&f, "b"), "b") && files_make_dir(files_in(&f, "dir")) && files_put(files_in(&f, "dir/x"), "x"));
    LNV_CHECK(files_junction(files_in(&f, "dir"), files_in(&f, "j")) && (links ? files_hard_link(files_in(&f, "a"), files_in(&f, "a2")) : files_put(files_in(&f, "a2"), "a")));
    LNV_CHECK_EQ_INT(lnv_fs_copy_file(NULL, "c", NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_fs_copy_file("a", NULL, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_fs_copy_file("a", "", NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_fs_copy_file("", "c", NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(fc_copy("a", "c", LNV_FS_PRIVATE, NULL), LNV_ERR_INVALID_ARGUMENT);
    desc.size = 8u;
    LNV_CHECK_EQ_INT(lnv_fs_copy_file("a", "c", &desc), LNV_ERR_INVALID_ARGUMENT);
#if defined(_WIN32)
    LNV_CHECK_EQ_INT(fc_copy("a", "NUL", 0u, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(fc_copy("a", "c.", LNV_FS_REPLACE, NULL), LNV_ERR_INVALID_ARGUMENT);
    /* But a file with such a name can be saved with a better one. */
    LNV_CHECK(files_put(files_in(&f, "nul"), "n"));
    LNV_CHECK_OK(fc_copy(files_in(&f, "nul"), "n", 0u, NULL));
    LNV_CHECK(files_has(files_in(&f, "n"), "n") && files_remove(files_in(&f, "n")) && files_remove(files_in(&f, "nul")));
#else
    if (files_can_make_pipe(f.path)) {
        LNV_CHECK(files_make_pipe(files_in(&f, "pipe")));
        LNV_CHECK_EQ_INT(fc_copy("pipe", "c", 0u, NULL), LNV_ERR_PRECONDITION);
        LNV_CHECK_EQ_INT(fc_copy("a", "pipe", LNV_FS_REPLACE, NULL), LNV_ERR_ALREADY_EXISTS);
        LNV_CHECK(files_remove(files_in(&f, "pipe")));
    }
#endif
    for (i = 0; i < 4; ++i) {
        const LnvFsFlags follow = (i & 1) != 0 ? LNV_FS_FOLLOW_LINKS : 0u, flags = follow | ((i & 2) != 0 ? LNV_FS_REPLACE : 0u);
        const LnvResult same = (i & 2) != 0 ? LNV_ERR_PRECONDITION : LNV_ERR_ALREADY_EXISTS;
        LNV_CHECK_EQ_INT(fc_copy("dir", "c", flags, NULL), LNV_ERR_PRECONDITION);
        LNV_CHECK_EQ_INT(fc_copy("j", "c", flags, NULL), LNV_ERR_PRECONDITION);
        LNV_CHECK_EQ_INT(fc_copy("j/", "c", flags, NULL), LNV_ERR_PRECONDITION);
        LNV_CHECK_EQ_INT(fc_copy("none", "c", flags, NULL), LNV_ERR_NOT_FOUND);
        LNV_CHECK_EQ_INT(fc_copy("none", "b", flags, NULL), LNV_ERR_NOT_FOUND);
        LNV_CHECK_EQ_INT(fc_copy("a/x", "c", flags, NULL), LNV_ERR_NOT_FOUND);
        LNV_CHECK_EQ_INT(fc_copy("a", "none/c", flags, NULL), LNV_ERR_NOT_FOUND);
        LNV_CHECK_EQ_INT(fc_copy("a", "b/c", flags, NULL), LNV_ERR_NOT_FOUND);
        LNV_CHECK_EQ_INT(fc_copy("a", "dir", flags, NULL), LNV_ERR_ALREADY_EXISTS);
        /* To itself, by another spelling and by another name. */
        LNV_CHECK_EQ_INT(fc_copy("a", "a", flags, NULL), same);
        LNV_CHECK_EQ_INT(fc_copy("dir/../a", files_in(&f, "a"), flags, NULL), same);
        LNV_CHECK_EQ_INT(fc_copy("dir/x", "j/x", flags, NULL), same);
        if (links) LNV_CHECK_EQ_INT(fc_copy("a", "a2", flags, NULL), same);
#if defined(_WIN32)
        LNV_CHECK_EQ_INT(fc_copy("a", "A", flags, NULL), same);
#endif
    }
    LNV_CHECK_EQ_INT(fc_copy("a", "b", 0u, NULL), LNV_ERR_ALREADY_EXISTS);
    LNV_CHECK(files_has(files_in(&f, "a"), "a") && files_has(files_in(&f, "a2"), "a") && files_has(files_in(&f, "b"), "b") && files_has(files_in(&f, "dir/x"), "x"));
    LNV_CHECK(files_count(f.path) == 5 && files_faults.open == 0);
#if defined(_WIN32)
    {
        void *held = files_hold(files_in(&f, "b"));
        LNV_CHECK(held != NULL);
        LNV_CHECK_EQ_INT(fc_copy("b", "c", 0u, NULL), LNV_ERR_BUSY);
        LNV_CHECK_EQ_INT(fc_copy("a", "b", LNV_FS_REPLACE, NULL), LNV_ERR_BUSY);
        files_release(held);
        LNV_CHECK(files_has(files_in(&f, "b"), "b") && files_count(f.path) == 5);
    }
#else
    if (!files_is_root()) {
        LNV_CHECK(files_set_mode(files_in(&f, "b"), 0200u));
        LNV_CHECK_EQ_INT(fc_copy("b", "c", 0u, NULL), LNV_ERR_ACCESS_DENIED);
        LNV_CHECK(files_set_mode(files_in(&f, "b"), 0600u) && files_set_mode(files_in(&f, "dir"), 0500u));
        LNV_CHECK_EQ_INT(fc_copy("b", "dir/c", 0u, NULL), LNV_ERR_ACCESS_DENIED);
        LNV_CHECK(files_set_mode(files_in(&f, "dir"), 0700u) && files_count(f.path) == 5);
    }
#endif
    LNV_CHECK(files_folder_leave(&f));
}

static void test_links(void)
{
    FilesFolder f;
    LNV_REQUIRE(files_folder_enter(&f, "links"));
    files_faults_reset(0, 0u);
    LNV_CHECK(files_put(files_in(&f, "a"), "a") && files_put(files_in(&f, "b"), "b") && files_make_dir(files_in(&f, "dir")));
    if (!files_symlink("../a", files_in(&f, "dir/link"), false)) {
        printf("  SKIP: no right to make symbolic links\n");
        LNV_CHECK(files_folder_leave(&f));
        return;
    }
    LNV_CHECK(files_symlink("none", files_in(&f, "nowhere"), false) && files_symlink("link", files_in(&f, "dir/link2"), false));
    LNV_CHECK_EQ_INT(fc_copy("dir/link", "c", 0u, NULL), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(fc_copy("nowhere", "c", 0u, NULL), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(fc_copy("nowhere", "c", LNV_FS_FOLLOW_LINKS, NULL), LNV_ERR_NOT_FOUND);
    LNV_CHECK_OK(fc_copy("dir/link2", "c", LNV_FS_FOLLOW_LINKS, NULL));
    LNV_CHECK(files_has(files_in(&f, "c"), "a") && !files_is_link(files_in(&f, "c")));
    /* The file and a link to it are the same if links are followed; and never is anything written through a link. */
    LNV_CHECK_EQ_INT(fc_copy("dir/link", "a", LNV_FS_FOLLOW_LINKS | LNV_FS_REPLACE, NULL), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(fc_copy("b", "dir/link", 0u, NULL), LNV_ERR_ALREADY_EXISTS);
    LNV_CHECK_EQ_INT(fc_copy("b", "nowhere", LNV_FS_FOLLOW_LINKS, NULL), LNV_ERR_ALREADY_EXISTS);
    LNV_CHECK(!files_exists(files_in(&f, "none")));
    LNV_CHECK_OK(fc_copy("b", "dir/link", LNV_FS_REPLACE, NULL));
    LNV_CHECK(!files_is_link(files_in(&f, "dir/link")) && files_has(files_in(&f, "dir/link"), "b") && files_has(files_in(&f, "a"), "a"));
    LNV_CHECK_OK(fc_copy("a", "nowhere", LNV_FS_REPLACE | LNV_FS_FOLLOW_LINKS, NULL));
    LNV_CHECK(!files_is_link(files_in(&f, "nowhere")) && files_has(files_in(&f, "nowhere"), "a"));
    /* A link to the file that is copied. */
    LNV_CHECK(files_symlink("a", files_in(&f, "to_a"), false));
    LNV_CHECK_OK(fc_copy("a", "to_a", LNV_FS_REPLACE, NULL));
    LNV_CHECK(!files_is_link(files_in(&f, "to_a")) && files_has(files_in(&f, "to_a"), "a") && files_has(files_in(&f, "a"), "a"));
    LNV_CHECK(files_count(f.path) == 6 && files_faults.open == 0);
    LNV_CHECK(files_folder_leave(&f));
}

/* ==== What goes wrong ================================================================ */

/* FC_STREAMS: FC_OLD, and on Windows the file has two more streams, as a file from the internet has one. */
enum { FC_NEW, FC_OLD, FC_STREAMS, FC_READ_ONLY, FC_CASES };
#define FC_REPLACES(what) ((what) == FC_OLD || (what) == FC_STREAMS)

/* "a", and "b", if that is to be replaced. */
static bool fc_begin(FilesFolder *f, int what, size_t size)
{
    return files_folder_begin(f, "copy") && files_write(files_in(f, "a"), fc_data, size) && (what != FC_READ_ONLY || files_set_read_only(files_in(f, "a"), true)) &&
#if defined(_WIN32)
           (what != FC_STREAMS || (files_put(files_in(f, "a:Zone.Identifier"), "ZoneId=3") && files_put(files_in(f, "a:empty"), ""))) &&
#endif
           (!FC_REPLACES(what) || files_put(files_in(f, "b"), "old"));
}

/* NULL, or what is wrong after a copy from "a" to "b". `left`: 1: a file that could not be deleted may be there; 2: two calls
 * have failed, so what was done to take the name, and could not be undone, may be there as well. */
static const char *fc_what_is_wrong(const FilesFolder *f, int what, size_t size, LnvResult r, int left)
{
    const int names = files_count(f->path), expected = 1 + (r == LNV_OK || FC_REPLACES(what) ? 1 : 0);
    if (files_faults.open != 0) return "something is still open";
    if (!fc_has(files_in(f, "a"), size)) return "the file itself";
    if (r == LNV_OK && !fc_has(files_in(f, "b"), size)) return "the copy";
    if (r != LNV_OK && FC_REPLACES(what) && !files_has(files_in(f, "b"), "old")) return "what was there";
    if (r != LNV_OK && !FC_REPLACES(what) && files_exists(files_in(f, "b")) && (left < 2 || !(fc_has(files_in(f, "b"), size) || fc_has(files_in(f, "b"), 0u)))) return "what was not there";
    if (names < expected || names > expected + left) return "something is left behind";
#if defined(_WIN32)
    if (r == LNV_OK && what == FC_STREAMS && !files_has(files_in(f, "b:Zone.Identifier"), "ZoneId=3")) return "the mark of the internet";
#endif
    if (FC_REPLACES(what) && files_faults.renamed_unflushed) return "it was replaced before the new file was on the disk";
    return NULL;
}

static int fc_left(void)
{
    const char *const name = files_faults.failed;
    return name != NULL && (strcmp(name, "delete") == 0 || strcmp(name, "unlink") == 0) ? 1 : 0;
}

static void test_copy_faults(void)
{
#if defined(_WIN32)
    static const uint32_t errors[] = {ERROR_DISK_FULL, ERROR_ACCESS_DENIED, ERROR_SHARING_VIOLATION, ERROR_GEN_FAILURE};
#else
    static const uint32_t errors[] = {ENOSPC, EACCES, EIO, EINTR, EINVAL};
#endif
    const size_t size = 40u;
    int what, mode, failures = 0, successes = 0;
    fc_fill();
    for (what = 0; what < FC_CASES; ++what) {
        const LnvFsFlags flags = FC_REPLACES(what) ? LNV_FS_REPLACE : 0u;
        for (mode = 0; mode < FC_MODES; ++mode) {
            FilesFolder f;
            FcProgress p;
            const char *wrong;
            int calls, at, then;
            size_t k;
            LnvResult r;
            LNV_REQUIRE(fc_begin(&f, what, size));
            files_faults_reset(0, 0u);
            fc_set(mode);
            LNV_CHECK_OK(r = fc_copy(files_in(&f, "a"), files_in(&f, "b"), flags, NULL));
            calls = files_faults.calls;
            LNV_CHECK((wrong = fc_what_is_wrong(&f, what, size, r, 0)) == NULL);
            LNV_CHECK(!files_faults.folder_unflushed || !FC_REPLACES(what));
            files_folder_end(&f);
            for (at = 1; at <= calls; ++at) {
                for (k = 0u; k < LNV_ARRAY_COUNT(errors); ++k) {
                    LNV_REQUIRE(fc_begin(&f, what, size));
                    memset(&p, 0, sizeof(p));
                    files_faults_reset(at, errors[k]);
                    fc_set(mode);
                    r = fc_copy(files_in(&f, "a"), files_in(&f, "b"), flags, &p);
                    wrong = fc_what_is_wrong(&f, what, size, r, fc_left());
#if defined(_WIN32)
                    /* What cannot be opened is looked up in its folder, and "b" is not there. */
                    if (r == LNV_ERR_ACCESS_DENIED && errors[k] == ERROR_SHARING_VIOLATION && !FC_REPLACES(what)) r = LNV_ERR_BUSY;
#endif
                    if (wrong == NULL && r != LNV_OK && r != lnv_os_result_(errors[k])) wrong = "the reason";
                    if (wrong == NULL && (p.wrong || p.calls > (what == FC_STREAMS ? 3u : 1u) || (r == LNV_OK && p.calls < 1u))) wrong = "the progress";
                    if (wrong != NULL) {
                        lnv_test_failf(__FILE__, __LINE__, "case %d, mode %d: call %d (%s) failed with %u: %s; %s", what, mode, at,
                                       files_faults.failed != NULL ? files_faults.failed : "-", (unsigned)errors[k], lnv_result_name(r), wrong);
                    }
                    failures += r != LNV_OK;
                    successes += r == LNV_OK;
                    files_folder_end(&f);
                }
                for (then = at + 1; mode < 2 && then <= calls + 2; ++then) {
                    LNV_REQUIRE(fc_begin(&f, what, size));
                    files_faults_reset(at, errors[2]);
                    files_faults.then_fail_at = then;
                    files_faults.then_error = errors[2];
                    fc_set(mode);
                    r = fc_copy(files_in(&f, "a"), files_in(&f, "b"), flags, NULL);
                    wrong = fc_what_is_wrong(&f, what, size, r, 2);
                    if (wrong != NULL) {
                        lnv_test_failf(__FILE__, __LINE__, "case %d, mode %d: calls %d and %d (%s) failed: %s; %s", what, mode, at, then,
                                       files_faults.failed != NULL ? files_faults.failed : "-", lnv_result_name(r), wrong);
                    }
                    files_folder_end(&f);
                }
            }
        }
    }
    LNV_CHECK(failures > 50 && successes > 0);
    files_faults_reset(0, 0u);
}

/* The caller says no, at each time that it is asked. */
static void test_cancel(void)
{
    int what, mode;
    uint64_t stop;
    fc_fill();
    for (what = 0; what < FC_CASES; ++what) {
        for (mode = 0; mode < FC_MODES; ++mode) {
            if (mode == 4) continue;            /* a few bytes at a time */
            for (stop = 1u;; ++stop) {
                FilesFolder f;
                FcProgress p;
                LnvResult r;
                LNV_REQUIRE(fc_begin(&f, what, sizeof(fc_data)));
                memset(&p, 0, sizeof(p));
                p.stop_at = stop;
                files_faults_reset(0, 0u);
                fc_set(mode);
                r = fc_copy(files_in(&f, "a"), files_in(&f, "b"), FC_REPLACES(what) ? LNV_FS_REPLACE : 0u, &p);
                LNV_CHECK_EQ_INT(r, p.calls >= stop ? LNV_ERR_CANCELLED : LNV_OK);
                LNV_CHECK(fc_what_is_wrong(&f, what, sizeof(fc_data), r, 0) == NULL && !p.wrong);
                files_folder_end(&f);
                if (r != LNV_ERR_CANCELLED) break;
            }
            LNV_CHECK(stop > (mode == 6 ? 1u : 3u));
        }
    }
    files_faults_reset(0, 0u);
}

/* The process ends in front of a system call, or (from 1000 on) while the caller is told how far it is. */
static int fc_dies_at;

static void fc_die_now(void)
{
#if defined(_WIN32)
    (void)TerminateProcess(GetCurrentProcess(), 9u);
#else
    _exit(9);
#endif
}

static void fc_die(int call, const char *name)
{
    LNV_UNUSED(name);
    if (call == fc_dies_at) fc_die_now();
}

static void fc_die_meanwhile(uint64_t call)
{
    if ((int)call == fc_dies_at - 1000) fc_die_now();
}

static int fc_crash(int at, bool replace)
{
    FcProgress p;
    memset(&p, 0, sizeof(p));
    p.meanwhile = fc_die_meanwhile;
    files_faults_reset(0, 0u);
    files_faults.before = fc_die;
    fc_dies_at = at;
    return fc_copy("a", "b", replace ? LNV_FS_REPLACE : 0u, &p) == LNV_OK ? 7 : 1;
}

/* Does nothing, unless test_copy_crash started this process on Windows: then the current folder is that of the test. */
static void test_crash_child(void)
{
    const char *const number = getenv("LNV_TEST_CHILD");
    const int n = number != NULL ? atoi(number) : 0;
    if (n <= 0) return;
    files_guard_only(".");              /* in the folder of the test that started this */
    exit(fc_crash(n / 2, n % 2 != 0));
}

static int fc_run_crash(int at, bool replace)
{
#if defined(_WIN32)
    return files_run_child("files_copy.crash_child", at * 2 + (replace ? 1 : 0));
#else
    int status = 0;
    const pid_t child = fork();
    if (child == 0) _exit(fc_crash(at, replace));
    return child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
}

static void test_copy_crash(void)
{
    static const int starts[] = {1, 1001};
    FilesFolder f;
    int replace, at, code;
    size_t i;
    fc_fill();
    LNV_REQUIRE(files_folder_enter(&f, "crash"));
    LNV_CHECK(files_write(files_in(&f, "a"), fc_data, sizeof(fc_data)));
    for (replace = 0; replace < 2; ++replace) {
        for (i = 0u; i < LNV_ARRAY_COUNT(starts); ++i) {
            code = 9;
            for (at = starts[i]; code == 9 && at < starts[i] + 1000; ++at) {       /* where the system copies nothing by itself, there are hundreds of steps */
                const char *const b = files_in(&f, "b");
                LNV_CHECK(replace != 0 ? files_put(b, "old") : !files_exists(b) || files_remove(b));
                code = fc_run_crash(at, replace != 0);
                if (!fc_has(b, sizeof(fc_data)) && (code != 9 || (replace != 0 ? !files_has(b, "old") : files_exists(b)))) {
                    lnv_test_failf(__FILE__, __LINE__, "replace %d, ended at %d (code %d): half a file", replace, at, code);
                }
                LNV_CHECK(fc_has(files_in(&f, "a"), sizeof(fc_data)));
            }
            LNV_CHECK_EQ_INT(code, 7);
            LNV_CHECK(at > starts[i] + 3);
        }
    }
    /* What was left is in nobody's way. */
    LNV_CHECK_OK(fc_copy("a", "b", LNV_FS_REPLACE, NULL));
    LNV_CHECK(fc_has(files_in(&f, "b"), sizeof(fc_data)));
    LNV_CHECK(files_folder_leave(&f));
}

/* ==== The file changes meanwhile ===================================================== */

static int64_t fc_new_size;

/* The file "a" in the current folder gets another length, by somebody who had it open before. */
static void fc_resize(uint64_t call)
{
    if (call != 1u) return;
#if defined(_WIN32)
    {
        LARGE_INTEGER to;
        const HANDLE h = CreateFileW(L"a", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0u, NULL);
        to.QuadPart = fc_new_size;
        LNV_CHECK(h != INVALID_HANDLE_VALUE && SetFilePointerEx(h, to, NULL, FILE_BEGIN) && SetEndOfFile(h));
        (void)CloseHandle(h);
    }
#else
    LNV_CHECK(files_set_size("a", fc_new_size));
#endif
}

static void test_changes(void)
{
    static const int64_t sizes[] = {3 * (int64_t)FC_MIB + 4, 2 * (int64_t)FC_MIB, 1, 0, 3 * (int64_t)FC_MIB + 6, 20 * (int64_t)FC_MIB};
    FilesFolder f;
    size_t i;
    int mode;
#if defined(_WIN32)
    HANDLE writer;
#endif
    fc_fill();
    LNV_REQUIRE(files_folder_enter(&f, "changes"));
    for (mode = 0; mode < FC_MODES; ++mode) {
        if (mode == 4 || mode == 6) continue;                       /* a few bytes at a time; and what is cloned does not change */
        for (i = 0u; i < LNV_ARRAY_COUNT(sizes); ++i) {
            const bool shorter = sizes[i] < (int64_t)sizeof(fc_data);
            FcProgress p;
            LnvResult r;
            LNV_CHECK(files_write(files_in(&f, "a"), fc_data, sizeof(fc_data)) && files_put(files_in(&f, "b"), "old"));
#if defined(_WIN32)
            /* Without somebody who writes already, nobody can begin to while it is copied. */
            writer = CreateFileW(L"a", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0u, NULL);
            LNV_CHECK(writer != INVALID_HANDLE_VALUE);
#endif
            memset(&p, 0, sizeof(p));
            p.meanwhile = fc_resize;
            fc_new_size = sizes[i];
            files_faults_reset(0, 0u);
            fc_set(mode);
            r = fc_copy("a", "b", LNV_FS_REPLACE, &p);
#if defined(_WIN32)
            (void)CloseHandle(writer);
#endif
            LNV_CHECK_EQ_INT(r, shorter ? LNV_ERR_BUSY : LNV_OK);
            LNV_CHECK(shorter ? files_has(files_in(&f, "b"), "old") : fc_has(files_in(&f, "b"), sizeof(fc_data)));
            LNV_CHECK(files_count(f.path) == 2 && files_faults.open == 0);
        }
    }
    files_faults_reset(0, 0u);
    LNV_CHECK(files_folder_leave(&f));
}

/* Somebody else takes the name just before the copy gets it. */
static const FilesFolder *fc_folder;

static void fc_be_quick(int call, const char *name)
{
    LNV_UNUSED(call);
    if (strncmp(name, "rename", 6u) != 0) return;
    files_faults.before = NULL;
    LNV_CHECK(files_put(files_in(fc_folder, "b"), "mine"));
}

/* The name of the new file before it is complete. */
static char fc_temp[80];

static void fc_note_temp(int call, const char *name)
{
    LnvDir *dir = NULL;
    LnvDirEntry e;
    LNV_UNUSED(call);
    LNV_UNUSED(name);
    LNV_CHECK_OK(lnv_dir_open(NULL, fc_folder->path, 0u, &dir));
    while (lnv_dir_next(dir, &e) == LNV_OK && e.name != NULL) {
        if (strstr(e.name, ".tmp.") != NULL) (void)snprintf(fc_temp, sizeof(fc_temp), "%s", e.name);
    }
    lnv_dir_close(dir);
}

/* The names that come next are taken: by what a crash has left, or by the same program in another container. */
static void test_taken(void)
{
    FilesFolder f;
    int mode, i;
    fc_fill();
    for (mode = 0; mode < FC_MODES; ++mode) {
        unsigned long n;
        char *number;
        LNV_REQUIRE(fc_begin(&f, FC_NEW, 20u));
        fc_folder = &f;
        fc_temp[0] = '\0';
        files_faults_reset(0, 0u);
        fc_set(mode);
        files_faults.before = fc_note_temp;
        LNV_CHECK_OK(fc_copy(files_in(&f, "a"), files_in(&f, "b"), 0u, NULL));
        files_faults.before = NULL;
        number = strrchr(fc_temp, '.');
        LNV_REQUIRE(number != NULL && strncmp(fc_temp, "b.tmp.", 6u) == 0);
        n = strtoul(number + 1, NULL, 10);
        for (i = 1; i <= 4; ++i) {
            (void)snprintf(number + 1, 24u, "%lu", n + (unsigned long)i);
            LNV_CHECK(files_put(files_in(&f, fc_temp), "not yours"));
        }
        LNV_CHECK_OK(fc_copy(files_in(&f, "a"), files_in(&f, "b"), LNV_FS_REPLACE, NULL));
        LNV_CHECK(fc_has(files_in(&f, "b"), 20u) && files_count(f.path) == 6 && files_faults.open == 0);
        for (i = 1; i <= 4; ++i) {
            (void)snprintf(number + 1, 24u, "%lu", n + (unsigned long)i);
            LNV_CHECK(files_has(files_in(&f, fc_temp), "not yours"));
        }
        files_folder_end(&f);
    }
    files_faults_reset(0, 0u);
}

#if defined(_WIN32)
/* Nor can anybody give the file that was looked at another name, or put something else there, before the system copies it. */
static int fc_attempts;

static void fc_take_source(int call, const char *name)
{
    LNV_UNUSED(call);
    if (strcmp(name, "CopyFileExW") != 0) return;
    ++fc_attempts;
    LNV_CHECK(!files_rename(files_in(fc_folder, "a"), files_in(fc_folder, "taken")) && !files_rename(files_in(fc_folder, "other"), files_in(fc_folder, "a")));
}
#endif

static void test_others(void)
{
    FilesFolder f;
    int mode;
    fc_fill();
    for (mode = 0; mode < FC_MODES; ++mode) {
        LNV_REQUIRE(fc_begin(&f, FC_NEW, 20u));
        fc_folder = &f;
        files_faults_reset(0, 0u);
        fc_set(mode);
        files_faults.before = fc_be_quick;
        LNV_CHECK_EQ_INT(fc_copy(files_in(&f, "a"), files_in(&f, "b"), 0u, NULL), LNV_ERR_ALREADY_EXISTS);
        LNV_CHECK(files_has(files_in(&f, "b"), "mine") && files_count(f.path) == 2 && files_faults.open == 0);
        files_faults.before = fc_be_quick;
        LNV_CHECK(files_remove(files_in(&f, "b")));
        LNV_CHECK_OK(fc_copy(files_in(&f, "a"), files_in(&f, "b"), LNV_FS_REPLACE, NULL));
        LNV_CHECK(fc_has(files_in(&f, "b"), 20u) && files_count(f.path) == 2);
#if defined(_WIN32)
        files_faults.before = fc_take_source;
        fc_attempts = 0;
        LNV_CHECK(files_remove(files_in(&f, "b")) && files_put(files_in(&f, "other"), "other"));
        LNV_CHECK_OK(fc_copy(files_in(&f, "a"), files_in(&f, "b"), 0u, NULL));
        LNV_CHECK(fc_attempts == 1 && fc_has(files_in(&f, "b"), 20u) && fc_has(files_in(&f, "a"), 20u) && files_count(f.path) == 3);
#endif
        files_folder_end(&f);
    }
    files_faults_reset(0, 0u);
}

/* In front of the call `fc_swap_at`, and back in front of the one `fc_swap_back`, a link takes the place of the file, or of the
 * folder that it is in: somebody wants us to copy "secret". (Windows does not let them as long as we have the file open.) */
static int fc_swap_at, fc_swap_back, fc_swaps;
static bool fc_swap_folder;

static void fc_swap(int call, const char *name)
{
    const char *const place = files_in(fc_folder, fc_swap_folder ? "in" : "in/a"), *const aside = files_in(fc_folder, "aside"), *const link = files_in(fc_folder, "link");
    LNV_UNUSED(name);
    if (call == fc_swap_at && files_rename(place, aside)) {
        LNV_CHECK(files_rename(link, place));
        ++fc_swaps;
    }
    if (call == fc_swap_back && files_exists(aside) && files_rename(place, link)) LNV_CHECK(files_rename(aside, place));
}

static void test_swapped(void)
{
    FilesFolder f;
    int mode, folder, stay;
    fc_fill();
    for (mode = 0; mode < FC_MODES; ++mode) {
        for (folder = 0; folder < 2; ++folder) {
            for (stay = 1; stay < 4; ++stay) {
                fc_swaps = 0;
                for (fc_swap_at = 1;; ++fc_swap_at) {
                    bool reached;
                    LnvResult r;
                    LNV_REQUIRE(files_folder_begin(&f, "swap"));
                    fc_folder = &f;
                    fc_swap_folder = folder != 0;
                    fc_swap_back = fc_swap_at + stay;
                    LNV_CHECK(files_make_dir(files_in(&f, "in")) && files_write(files_in(&f, "in/a"), fc_data, 40u) && files_make_dir(files_in(&f, "out")));
                    LNV_CHECK(files_put(files_in(&f, "out/a"), "secret"));
                    if (folder != 0 ? !files_junction(files_in(&f, "out"), files_in(&f, "link")) : !files_symlink(files_in(&f, "out/a"), files_in(&f, "link"), false)) {
                        printf("  SKIP: no right to make symbolic links\n");
                        files_folder_end(&f);
                        break;
                    }
                    files_faults_reset(0, 0u);
                    fc_set(mode);
                    files_faults.before = fc_swap;
                    r = fc_copy(files_in(&f, "in/a"), files_in(&f, "b"), 0u, NULL);
                    files_faults.before = NULL;
                    reached = files_faults.calls >= fc_swap_at;
                    /* Through a folder that has become a link the system leads there, as for every program. But what is copied is one of
                     * the files, never a part of each; and a link itself is not followed. */
                    if (r == LNV_OK ? !fc_has(files_in(&f, "b"), 40u) && !(folder != 0 && files_has(files_in(&f, "b"), "secret")) : files_exists(files_in(&f, "b"))) {
                        lnv_test_failf(__FILE__, __LINE__, "mode %d, folder %d: link from call %d to %d: %s, and a wrong copy", mode, folder, fc_swap_at, fc_swap_back, lnv_result_name(r));
                    }
                    LNV_CHECK(files_has(files_in(&f, "out/a"), "secret") && files_faults.open == 0);
                    files_folder_end(&f);
                    if (!reached) break;
                }
                LNV_CHECK(fc_swaps > 0 || fc_swap_at == 1);
            }
        }
    }
    files_faults_reset(0, 0u);
}

/* ==== Large files, holes, other volumes ============================================== */

/* 5 GiB that are not on the disk. */
static void test_large(void)
{
    const int64_t size = (int64_t)5 << 30;
    FilesFolder f;
    FcProgress p;
    memset(&p, 0, sizeof(p));
    LNV_REQUIRE(files_folder_enter(&f, "large"));
    files_faults_reset(0, 0u);
    LNV_CHECK(files_put(files_in(&f, "a"), "start"));
    if (!files_set_size(files_in(&f, "a"), size)) {
        printf("  SKIP: no large files here\n");
        LNV_CHECK(files_folder_leave(&f));
        return;
    }
#if defined(_WIN32)
    /* The system would write all of it. So only the beginning. */
    p.stop_at = 4u;
    LNV_CHECK_EQ_INT(fc_copy("a", "b", 0u, &p), LNV_ERR_CANCELLED);
    LNV_CHECK(p.total == (uint64_t)size && !p.wrong && p.calls == 4u && files_count(f.path) == 1);
#else
    {
        struct stat a, b;
        const int fd = open("a", O_WRONLY | O_CLOEXEC);
        LNV_CHECK(fd >= 0 && pwrite(fd, "end", 3u, (off_t)(size - 3)) == 3 && close(fd) == 0);
        LNV_CHECK(stat("a", &a) == 0);
        if (a.st_blocks > 100000) {
            printf("  SKIP: the file system has no holes\n");
        } else {
            int i;
            for (i = 0; i < 2; ++i) {
                char text[8] = "";
                int copy;
                fc_set(i);
                LNV_CHECK_OK(fc_copy("a", "b", 0u, NULL));
                LNV_CHECK(stat("b", &b) == 0 && b.st_size == (off_t)size && b.st_blocks <= a.st_blocks + 2048);
                copy = open("b", O_RDONLY | O_CLOEXEC);
                LNV_CHECK(copy >= 0 && pread(copy, text, 6u, 0) == 6 && memcmp(text, "start", 6u) == 0);
                LNV_CHECK(pread(copy, text, 6u, (off_t)(size - 5)) == 5 && memcmp(text, "\0\0end", 5u) == 0 && close(copy) == 0);
                LNV_CHECK(files_remove("b"));
            }
        }
    }
#endif
    LNV_CHECK(files_folder_leave(&f));
}

#if !defined(_WIN32)
static uint32_t fc_state;

static uint32_t fc_random(uint32_t below)
{
    fc_state ^= fc_state << 13;
    fc_state ^= fc_state >> 17;
    fc_state ^= fc_state << 5;
    return below != 0u ? fc_state % below : 0u;
}
#endif

/* Files with data here and there. LNV_TEST_SEEDS: so many instead of 60. */
static void test_holes(void)
{
#if !defined(_WIN32)
    const char *const text = getenv("LNV_TEST_SEEDS");
    const uint32_t seeds = text != NULL && atoi(text) > 0 ? (uint32_t)atoi(text) : 60u;
    static unsigned char wanted[2u * FC_MIB];
    uint32_t seed;
    FilesFolder f;
    fc_fill();
    LNV_REQUIRE(files_folder_enter(&f, "holes"));
    for (seed = 1u; seed <= seeds && !lnv_test_current_failed(); ++seed) {
        const int fd = open("a", O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        size_t size;
        uint32_t parts;
        int mode;
        fc_state = seed * 2654435761u;
        size = 1u + fc_random(sizeof(wanted) - 1u);
        parts = fc_random(5u);
        memset(wanted, 0, size);
        LNV_REQUIRE(fd >= 0 && ftruncate(fd, (off_t)size) == 0);
        while (parts-- > 0u) {
            const size_t at = fc_random(2u) == 0u ? fc_random((uint32_t)size) : fc_random((uint32_t)size) & ~4095u, n = 1u + fc_random((uint32_t)(size - at) < 200000u ? (uint32_t)(size - at) : 200000u);
            LNV_CHECK(pwrite(fd, fc_data + n, n, (off_t)at) == (ssize_t)n);
            memcpy(wanted + at, fc_data + n, n);
        }
        LNV_CHECK(close(fd) == 0);
        mode = (int)fc_random(FC_MODES);
        if (mode == 4 && size > 40000u) mode = 5;
        files_faults_reset(0, 0u);
        fc_set(mode);
        LNV_CHECK_OK(fc_copy("a", "b", LNV_FS_REPLACE, NULL));
        if (files_read(files_in(&f, "b"), fc_got, sizeof(fc_got)) != (int64_t)size || memcmp(fc_got, wanted, size) != 0) {
            lnv_test_failf(__FILE__, __LINE__, "seed %u, mode %d, %u bytes", (unsigned)seed, mode, (unsigned)size);
        }
        LNV_CHECK(files_count(f.path) == 2 && files_faults.open == 0);
    }
    files_faults_reset(0, 0u);
    LNV_CHECK(files_folder_leave(&f));
#endif
}

#if defined(__linux__)
/* Files that the system makes up when they are read: "0 bytes", or a page although there is less. */
static void test_made_up(void)
{
    static const char *const names[] = {"/proc/version", "/proc/self/status", "/sys/class/net/lo/mtu", "/sys/kernel/mm/transparent_hugepage/enabled"};
    static char wanted[70000], got[70000];
    FilesFolder f;
    size_t i;
    int mode, copied = 0;
    LNV_REQUIRE(files_folder_enter(&f, "made_up"));
    for (i = 0u; i < LNV_ARRAY_COUNT(names); ++i) {
        const int fd = open(names[i], O_RDONLY | O_CLOEXEC);
        const ssize_t n = fd >= 0 ? read(fd, wanted, sizeof(wanted)) : -1;
        if (fd >= 0) (void)close(fd);
        if (n <= 0) continue;
        for (mode = 0; mode < FC_MODES; ++mode) {
            FcProgress p;
            if (mode == 6) continue;                    /* nobody can clone these */
            memset(&p, 0, sizeof(p));
            files_faults_reset(0, 0u);
            fc_set(mode);
            files_faults.short_writes = false;          /* their text can change from one read to the next */
            LNV_CHECK_OK(fc_copy(names[i], "b", LNV_FS_REPLACE, &p));
            memset(got, 0, sizeof(got));
            LNV_CHECK(files_read(files_in(&f, "b"), got, sizeof(got)) > 0 && memcmp(got, wanted, 5u) == 0);
            if (i != 1u) LNV_CHECK(files_read(files_in(&f, "b"), got, sizeof(got)) == n && memcmp(got, wanted, (size_t)n) == 0 && p.total == (uint64_t)n);
            LNV_CHECK(p.calls == 1u && p.ended);
            ++copied;
        }
    }
    LNV_CHECK(copied > 0);
    files_faults_reset(0, 0u);
    LNV_CHECK(files_folder_leave(&f));
}
#endif

/* Windows: only with LNV_TEST_WSL, because this starts the Linux that the tests run in elsewhere. */
static void test_other_volume(void)
{
#if defined(_WIN32)
    const char *const other = getenv("LNV_TEST_WSL") != NULL ? "//wsl.localhost/Lunivect-CI/tmp" : NULL;
#else
    const char *const other = "/dev/shm";
#endif
    LnvFileInfo a = lnv_file_info_default(), b = lnv_file_info_default();
    char there[600], folder[500];
    FilesFolder f;
    int mode;
    fc_fill();
    LNV_REQUIRE(files_folder_begin(&f, "volume"));
    if (other == NULL || lnv_fs_stat(other, LNV_FS_FOLLOW_LINKS, &a) != LNV_OK || lnv_fs_stat(f.path, 0u, &b) != LNV_OK || a.id.volume == b.id.volume) {
        printf("  SKIP: no second volume\n");
        files_folder_end(&f);
        return;
    }
    (void)snprintf(folder, sizeof(folder), "%s/%s", other, strrchr(f.path, '/') + 1);
    LNV_REQUIRE(files_make_dir(folder));
    files_guard_also(folder);
    (void)snprintf(there, sizeof(there), "%s/x", folder);
    LNV_CHECK(files_write(files_in(&f, "a"), fc_data, sizeof(fc_data)) && files_set_time(files_in(&f, "a"), 1234567890000000000));
    for (mode = 0; mode < FC_MODES; ++mode) {
        FcProgress p;
        if (mode == 4) continue;
        memset(&p, 0, sizeof(p));
        files_faults_reset(0, 0u);
        fc_set(mode);
        LNV_CHECK_OK(fc_copy(files_in(&f, "a"), there, LNV_FS_REPLACE, &p));
        LNV_CHECK(fc_has(there, sizeof(fc_data)) && !p.wrong && files_count(folder) == 1);
        LNV_CHECK_OK(lnv_fs_stat(there, 0u, &b));
        LNV_CHECK(b.modified_ns == 1234567890000000000);
        LNV_CHECK_OK(fc_copy(there, files_in(&f, "b"), LNV_FS_REPLACE, NULL));
        LNV_CHECK(fc_has(files_in(&f, "b"), sizeof(fc_data)) && files_count(f.path) == 2);
    }
    files_faults_reset(0, 0u);
    LNV_CHECK(files_remove(there) && files_remove(folder));
    files_folder_end(&f);
}

/* On a volume of 4 MB that somebody has mounted for this. */
static void test_no_space(void)
{
    static const char small[] = "/tmp/lnv_small_volume";
    uint64_t available = 0u, total = 0u;
    char folder[500], doc[600], big[600];
    FilesFolder f;
    int mode;
    if (lnv_fs_disk_space(small, &available, &total) != LNV_OK || total >= ((uint64_t)8u << 20)) {
        printf("  SKIP: no small volume at %s\n", small);
        return;
    }
    fc_fill();
    LNV_REQUIRE(files_folder_begin(&f, "small"));
    (void)snprintf(folder, sizeof(folder), "%s/%s", small, strrchr(f.path, '/') + 1);
    LNV_REQUIRE(files_make_dir(folder));
    files_guard_also(folder);
    (void)snprintf(doc, sizeof(doc), "%s/doc", folder);
    (void)snprintf(big, sizeof(big), "%s/big", folder);
    LNV_CHECK(files_write(files_in(&f, "a"), fc_data, sizeof(fc_data)) && files_write(big, fc_data, 2u * FC_MIB) && files_put(doc, "old"));
    for (mode = 0; mode < FC_MODES; ++mode) {
        if (mode == 4 || mode == 6) continue;
        files_faults_reset(0, 0u);
        fc_set(mode);
        LNV_CHECK_EQ_INT(fc_copy(files_in(&f, "a"), doc, LNV_FS_REPLACE, NULL), LNV_ERR_NO_SPACE);
        LNV_CHECK(files_has(doc, "old") && files_count(folder) == 2 && files_faults.open == 0);
    }
    files_faults_reset(0, 0u);
    LNV_CHECK(files_remove(doc) && files_remove(big) && files_remove(folder));
    files_folder_end(&f);
}

#if defined(_WIN32)
/* KI-1207: retarget the source symlink as soon as the copy has opened its target handle. */
static const char *fc_retarget_to;
static bool fc_retargeted;

static void fc_retarget_link(int call, const char *name)
{
    LNV_UNUSED(call);
    LNV_UNUSED(name);
    if (fc_retargeted || files_faults.open <= 0) return;
    fc_retargeted = true;
    LNV_CHECK(files_remove(files_in(fc_folder, "link")) && files_symlink(fc_retarget_to, files_in(fc_folder, "link"), false));
}

static void test_symlink_retargeted(void)
{
    FilesFolder f;
    LNV_REQUIRE(files_folder_enter(&f, "retarget"));
    fc_folder = &f;
    LNV_CHECK(files_put(files_in(&f, "a"), "alpha-12345") && files_put(files_in(&f, "a:Zone.Identifier"), "from-a"));
    LNV_CHECK(files_put(files_in(&f, "b"), "BRAVO-98765") && files_put(files_in(&f, "b:Zone.Identifier"), "from-b"));
    LNV_CHECK(files_put(files_in(&f, "c_long"), "CHARLIE-longer-content"));
    if (!files_symlink("a", files_in(&f, "link"), false)) {
        printf("  SKIP: no right to make symbolic links\n");
        LNV_CHECK(files_folder_leave(&f));
        return;
    }

    /* 1. Same-size retarget to another file: both main stream and ADS must come from `a`. */
    files_faults_reset(0, 0u);
    fc_retarget_to = "b";
    fc_retargeted = false;
    files_faults.before = fc_retarget_link;
    LNV_CHECK_OK(fc_copy("link", "out1", LNV_FS_FOLLOW_LINKS, NULL));
    files_faults.before = NULL;
    LNV_CHECK(fc_retargeted && files_has(files_in(&f, "out1"), "alpha-12345") &&
              files_has(files_in(&f, "out1:Zone.Identifier"), "from-a") && files_faults.open == 0);

    /* 2. Retarget to a larger file: must still copy `a` instead of reporting LNV_ERR_BUSY. */
    LNV_CHECK(files_remove(files_in(&f, "link")) && files_symlink("a", files_in(&f, "link"), false));
    files_faults_reset(0, 0u);
    fc_retarget_to = "c_long";
    fc_retargeted = false;
    files_faults.before = fc_retarget_link;
    LNV_CHECK_OK(fc_copy("link", "out2", LNV_FS_FOLLOW_LINKS, NULL));
    files_faults.before = NULL;
    LNV_CHECK(fc_retargeted && files_has(files_in(&f, "out2"), "alpha-12345") && files_faults.open == 0);

    /* 3. Retarget to the destination itself while replacing: must still copy the opened `a`. */
    LNV_CHECK(files_put(files_in(&f, "dst"), "old-dst"));
    LNV_CHECK(files_remove(files_in(&f, "link")) && files_symlink("a", files_in(&f, "link"), false));
    files_faults_reset(0, 0u);
    fc_retarget_to = "dst";
    fc_retargeted = false;
    files_faults.before = fc_retarget_link;
    LNV_CHECK_OK(fc_copy("link", "dst", LNV_FS_FOLLOW_LINKS | LNV_FS_REPLACE, NULL));
    files_faults.before = NULL;
    LNV_CHECK(fc_retargeted && files_has(files_in(&f, "dst"), "alpha-12345") && files_faults.open == 0);

    /* 4. Unverifiable final path returns LNV_ERR_BUSY rather than falling back to the path. */
    files_faults_reset(0, 0u);
    files_faults.final_path_bad = L"\\\\?\\Z:\\nonexistent_ki1207\\bad";
    files_faults.final_path_bad_times = 8;
    LNV_CHECK_EQ_INT(fc_copy("a", "out_busy", 0u, NULL), LNV_ERR_BUSY);
    LNV_CHECK(!files_exists(files_in(&f, "out_busy")) && files_faults.open == 0);

    /* 5. Volumes that do not support final paths (LNV_ERR_IO) fall back to the original path. */
    files_faults_reset(0, 0u);
    files_faults.no_final_paths = true;
    LNV_CHECK_OK(fc_copy("a", "out_fallback", 0u, NULL));
    LNV_CHECK(files_has(files_in(&f, "out_fallback"), "alpha-12345") &&
              files_has(files_in(&f, "out_fallback:Zone.Identifier"), "from-a") && files_faults.open == 0);

    /* 6. So does a path that this user may not open. */
    files_faults_reset(0, 0u);
    files_faults.final_path_shut = true;
    LNV_CHECK_OK(fc_copy("a", "out_shut", 0u, NULL));
    LNV_CHECK(files_faults.final_path_calls > 0 && files_has(files_in(&f, "out_shut"), "alpha-12345") && files_faults.open == 0);

    files_faults_reset(0, 0u);
    LNV_CHECK(files_folder_leave(&f));
}
#endif

LNV_TEST_SUITE(files_copy) = {
    {"files_copy.contents", test_contents},
    {"files_copy.properties", test_properties},
#if !defined(_WIN32)
    {"files_copy.groups", test_groups},
#endif
#if defined(__APPLE__)
    {"files_copy.locked", test_locked},
#endif
#if defined(__linux__)
    {"files_copy.lists", test_lists},
#endif
#if !defined(_WIN32)
    {"files_copy.steps", test_steps},
#endif
    {"files_copy.refuses", test_refuses},
    {"files_copy.links", test_links},
    {"files_copy.faults", test_copy_faults},
    {"files_copy.cancel", test_cancel},
    {"files_copy.crash_child", test_crash_child},
    {"files_copy.crash", test_copy_crash},
    {"files_copy.changes", test_changes},
    {"files_copy.others", test_others},
    {"files_copy.taken", test_taken},
    {"files_copy.swapped", test_swapped},
#if defined(_WIN32)
    {"files_copy.symlink_retargeted", test_symlink_retargeted},
#endif
    {"files_copy.large", test_large},
    {"files_copy.holes", test_holes},
#if defined(__linux__)
    {"files_copy.made_up", test_made_up},
#endif
    {"files_copy.other_volume", test_other_volume},
    {"files_copy.no_space", test_no_space},
};
LNV_TEST_SUITE_COUNT(files_copy);
