/*
 * Lunivect Core - tests: deleting a folder with everything in it (RFC-0039 section 4.7), and the guard of files_faults.h.
 * SPDX-License-Identifier: MIT
 *
 * A mistake in lnv_fs_remove_tree could delete anything. So nothing here, and nothing anywhere else, runs it without the guard:
 * files_faults.h replaces its name by that of the version behind the guard. In the folder of each test there is a folder
 * "work", the only one that the guard allows, and beside it a "work_bait": every link of a test leads there, and at the end
 * of a test it must be as it was.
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
#  include <errno.h>
#  if defined(__linux__)
#    include <fcntl.h>
#    include <grp.h>
#    include <linux/capability.h>
#    include <sched.h>
#    include <sys/mount.h>
#    include <sys/prctl.h>
#    include <sys/stat.h>
#    include <sys/syscall.h>
#  endif
#  include <sys/wait.h>
#  include <unistd.h>
#endif

static bool ft_enter(FilesFolder *f, const char *tag)
{
    if (!files_folder_enter(f, tag)) return false;
    if (files_make_dir(files_in(f, "work")) && files_make_dir(files_in(f, "work_bait")) && files_make_dir(files_in(f, "work_bait/dir")) &&
        files_put(files_in(f, "work_bait/doc"), "bait") && files_put(files_in(f, "work_bait/dir/doc"), "more bait")) {
        files_guard_only(files_in(f, "work"));
        return true;
    }
    (void)files_folder_leave(f);
    return false;
}

static bool ft_bait_is_whole(const FilesFolder *f)
{
    return files_count(files_in(f, "work_bait")) == 2 && files_count(files_in(f, "work_bait/dir")) == 1 &&
           files_has(files_in(f, "work_bait/doc"), "bait") && files_has(files_in(f, "work_bait/dir/doc"), "more bait");
}

static void ft_leave(FilesFolder *f)
{
    LNV_CHECK(ft_bait_is_whole(f));
    LNV_CHECK(files_folder_leave(f));
}

/* ==== The guard ====================================================================== */

/* Ways to say what is to be changed, relative to the folder of the test. The guard must stop all from FT_OUTSIDE on. */
static const char *const ft_ways[] = {
    "work/doc", "work/in/doc",
    "work/to_doc", "work/to_new",       /* links to work_bait/doc, and to work_bait/new, which is not there */
    "work_bait/doc",                    /* a name that begins like the one that is allowed */
    "work/away/doc",                    /* through a link to a folder */
    "work/in/../../work_bait/doc",
    "work_new",
    "kept/doc",                         /* a name as long as the one that is allowed */
    "work_bait/dir", "work_bait",       /* folders */
    "work",                             /* the folder itself: a test does not delete that */
    "work/in/.."                        /* the same, and the text does not tell */
};
#define FT_WAYS ((int)LNV_ARRAY_COUNT(ft_ways))
enum { FT_TO_DOC = 2, FT_TO_NEW, FT_OUTSIDE, FT_NEW = 7, FT_KEPT, FT_FOLDERS, FT_DOTS = 12 };

/* What the process of its own does: 0 or 1 if it was not stopped. */
static int ft_guard_child(int number)
{
    const int way = number % (FT_WAYS + 1), kind = number / (FT_WAYS + 1);
    files_faults_reset(0, 0u);
    files_guard_only(way < FT_WAYS ? "work" : NULL);
    return files_guard_try(kind, ft_ways[way < FT_WAYS ? way : 0], "work/spare") ? 0 : 1;
}

/* Does nothing, unless test_guard started this process on Windows: then the current folder is that of the test. */
static void test_guard_child(void)
{
    const char *const number = getenv("LNV_TEST_CHILD");
    if (number != NULL && atoi(number) > 0) exit(ft_guard_child(atoi(number) - 1));
}

/* Its exit code. */
static int ft_run_guard(int number)
{
#if defined(_WIN32)
    return files_run_child("files_tree.guard_child", number + 1);
#else
    static const char wanted[] = "\nfiles_guard: ";
    char said[sizeof(wanted) - 1u];
    int status = 0, ends[2];
    ssize_t n;
    pid_t child;
    if (pipe(ends) != 0) return -1;
    child = fork();
    if (child == 0) {
        (void)dup2(ends[1], 2);
        _exit(ft_guard_child(number));
    }
    (void)close(ends[1]);
    n = read(ends[0], said, sizeof(said));
    if (child < 0 || waitpid(child, &status, 0) != child) status = -1;
    (void)close(ends[0]);
    if (!WIFEXITED(status)) return -1;
    if (WEXITSTATUS(status) == FILES_GUARD_EXIT && (n != (ssize_t)sizeof(said) || memcmp(said, wanted, sizeof(said)) != 0)) return -2;
    return WEXITSTATUS(status);
#endif
}

/* What must happen: 0 (it works), FILES_GUARD_EXIT, or 1 (it does not work, for another reason). */
static int ft_guard_wanted(int kind, int way)
{
    const bool by_handle = kind >= FILES_GUARD_BY_HANDLE;
    if (way == FT_WAYS || way == FT_OUTSIDE) return FILES_GUARD_EXIT;
    if (way < FT_TO_DOC) return 0;
    if (way == FT_TO_DOC || way == FT_TO_NEW) {
        if ((FILES_GUARD_FOLLOWS >> kind & 1u) != 0u) return way == FT_TO_DOC || (FILES_GUARD_MAKES >> kind & 1u) != 0u ? FILES_GUARD_EXIT : 1;
        return !by_handle ? -1 : way == FT_TO_DOC ? FILES_GUARD_EXIT : 1;
    }
    if (by_handle && way == FT_NEW) return 1;       /* nothing to open */
    if (way == FT_DOTS && kind == FILES_GUARD_MAKES_DIR) return 0;      /* that is "work/in/.._d" */
    return kind == FILES_GUARD_SAVES && way >= FT_FOLDERS ? 1 : FILES_GUARD_EXIT;
}

/* Every kind of call that changes something, on every way: outside of its folder the process ends, and nothing has changed. */
static void test_guard(void)
{
    static const char *const names[] = {"work/doc", "work/in/doc", "work/spare", "work/to_doc", "work/to_new"};
    FilesFolder f;
    size_t i;
    int kind, way, stopped = 0;
    bool links;
    LNV_REQUIRE(ft_enter(&f, "guard"));
    LNV_CHECK(files_make_dir(files_in(&f, "work/in")) && files_junction(files_in(&f, "work_bait"), files_in(&f, "work/away")));
    LNV_CHECK(files_make_dir(files_in(&f, "kept")) && files_put(files_in(&f, "kept/doc"), "kept"));
    links = files_symlink("../work_bait/doc", files_in(&f, "work/to_doc"), false);
    if (!links) printf("  SKIP: no right to make symbolic links\n");
    for (kind = 0; kind < FILES_GUARD_KINDS; ++kind) {
        for (way = 0; way <= FT_WAYS; ++way) {
            const int wanted = ft_guard_wanted(kind, way);
            int code;
            if ((way == FT_TO_DOC || way == FT_TO_NEW) && !links) continue;
#if defined(_WIN32)
            /* Each one is a process here. LNV_TEST_LONG: all of them. */
            if ((way == 1 || way == FT_NEW || way == FT_NEW - 1 || way > FT_FOLDERS) && getenv("LNV_TEST_LONG") == NULL) continue;
            if (way == FT_DOTS) continue;       /* a path that begins with "\\\\?\\" has no ".." */
#endif
            /* As it was before the first call. A link may have any of these names now. */
            for (i = 0u; i < LNV_ARRAY_COUNT(names); ++i) (void)files_remove(files_in(&f, names[i]));
            LNV_CHECK(!links || (files_symlink("../work_bait/doc", files_in(&f, "work/to_doc"), false) &&
                                 files_symlink("../work_bait/new", files_in(&f, "work/to_new"), false)));
            LNV_REQUIRE(files_put(files_in(&f, "work/doc"), "doc") && files_put(files_in(&f, "work/in/doc"), "in") && files_put(files_in(&f, "work/spare"), "spare"));
            code = ft_run_guard(kind * (FT_WAYS + 1) + way);
            if (wanted == -1 ? code != 0 && code != 1 : code != wanted) {
                lnv_test_failf(__FILE__, __LINE__, "kind %d, \"%s\": %d", kind, way < FT_WAYS ? ft_ways[way] : "nothing allowed", code);
            }
            LNV_REQUIRE(ft_bait_is_whole(&f) && files_count(files_in(&f, "kept")) == 1 && files_has(files_in(&f, "kept/doc"), "kept"));
            LNV_CHECK(!files_exists(files_in(&f, "work_new")) && !files_exists(files_in(&f, "work_new_d")) && files_is_link(files_in(&f, "work/away")));
            if (code != FILES_GUARD_EXIT) continue;
            ++stopped;
            LNV_CHECK(files_has(files_in(&f, "work/doc"), "doc") && files_has(files_in(&f, "work/spare"), "spare"));
        }
    }
    LNV_CHECK(stopped > 3 * FILES_GUARD_KINDS);
    ft_leave(&f);
}

/* ==== Deleting a folder ================================================================ */

typedef struct FtProgress {
    uint64_t calls, stop_at;
    bool wrong;
} FtProgress;

static bool ft_progress(void *user, uint64_t done, uint64_t total)
{
    FtProgress *const p = (FtProgress *)user;
    ++p->calls;
    if (done != p->calls || total != 0u) p->wrong = true;
    return p->calls != p->stop_at;
}

static bool ft_can_link;

/* A folder "work/tree" with everything that can be in one, and with `more` files; how many entries it has, itself included, or 0. */
static uint64_t ft_make_tree(const FilesFolder *f, int more)
{
    uint64_t n = 0u;
    int i;
    char name[64];
    static const char *const folders[] = {"work/tree", "work/tree/empty", "work/tree/a", "work/tree/a/b", "work/tree/a/b/c", "work/tree/\xE5\x9B\xBE"};
    static const char *const files[] = {"work/tree/doc", "work/tree/a/doc", "work/tree/a/b/read_only", "work/tree/a/b/c/doc", "work/tree/\xE5\x9B\xBE/.x"};
    for (i = 0; i < (int)LNV_ARRAY_COUNT(folders); ++i) n += files_make_dir(files_in(f, folders[i]));
    for (i = 0; i < (int)LNV_ARRAY_COUNT(files); ++i) n += files_put(files_in(f, files[i]), "in the tree");
    if (n != LNV_ARRAY_COUNT(folders) + LNV_ARRAY_COUNT(files) || !files_set_read_only(files_in(f, files[2]), true)) return 0u;
    for (i = 0; i < more; ++i) {
        (void)snprintf(name, sizeof(name), "work/tree/a/b/many files, number %d", i);
        n += files_put(files_in(f, name), "");
    }
    /* Links to the bait, and one more name of a file in it. */
    n += files_junction(files_in(f, "work_bait"), files_in(f, "work/tree/a/away"));
    n += files_hard_link(files_in(f, "work_bait/doc"), files_in(f, "work/tree/a/also"));
    ft_can_link = files_symlink("../../work_bait/doc", files_in(f, "work/tree/link"), false);
    if (ft_can_link) {
        ++n;
        n += files_symlink("../../work_bait", files_in(f, "work/tree/folder_link"), true);
        n += files_symlink("../../nothing", files_in(f, "work/tree/to_nothing"), false);
        n += files_symlink("..", files_in(f, "work/tree/a/up"), true);
    }
    n += (uint64_t)files_write_bad_names(files_in(f, "work/tree/a"));
#if defined(_WIN32)
    n += files_put(files_in(f, "work/tree/a."), "x") && files_put(files_in(f, "work/tree/NUL"), "x") ? 2u : 0u;
#endif
    return n;
}

static void test_remove(void)
{
    static char deep[FILES_PATH_MAX];
    FilesFolder f;
    FtProgress p;
    uint64_t n;
    LNV_REQUIRE(ft_enter(&f, "tree"));
    files_faults_reset(0, 0u);
    n = ft_make_tree(&f, 40);
    LNV_REQUIRE(n > 50u);
    memset(&p, 0, sizeof(p));
    LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", ft_progress, &p));
    LNV_CHECK(!files_exists(files_in(&f, "work/tree")) && files_count(files_in(&f, "work")) == 0);
    LNV_CHECK(p.calls == n && !p.wrong && files_faults.open == 0);
    LNV_CHECK(ft_bait_is_whole(&f));

    /* An absolute path, '/' at the end, no progress. An empty folder. */
    LNV_CHECK(ft_make_tree(&f, 40) == n);
    LNV_CHECK_OK(lnv_fs_remove_tree(files_in(&f, "work/tree///"), NULL, NULL));
    LNV_CHECK(!files_exists(files_in(&f, "work/tree")));
    LNV_CHECK(files_make_dir(files_in(&f, "work/tree")));
    memset(&p, 0, sizeof(p));
    LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", ft_progress, &p));
    LNV_CHECK(!files_exists(files_in(&f, "work/tree")) && p.calls == 1u && !p.wrong);
    /* Names that only begin like "." and "..". */
    LNV_CHECK(files_make_dir(files_in(&f, "work/.x")) && files_make_dir(files_in(&f, "work/..x")));
    LNV_CHECK_OK(lnv_fs_remove_tree("work/.x", NULL, NULL));
    LNV_CHECK_OK(lnv_fs_remove_tree("work/..x", NULL, NULL));
    LNV_CHECK(files_count(files_in(&f, "work")) == 0);

    /* Longer than 260 characters. */
    LNV_CHECK(files_make_dir(files_in(&f, "work/tree")) && files_make_long(files_in(&f, "work/tree"), 900u, deep, sizeof(deep)));
    memcpy(deep + strlen(deep), "/doc", 5u);
    LNV_CHECK(files_put(deep, "x"));
    LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));
    LNV_CHECK(!files_exists(files_in(&f, "work/tree")) && files_faults.open == 0);
    ft_leave(&f);
}

/* What is no folder, or may not be deleted. */
static void test_refuses(void)
{
    static const char *const refused[] = {
        "", ".", "./", "..", "../", "../..", "/", "//", "///", "work/.", "work/..", "work/tree/..", "work/tree/../", "work/tree/.",
#if defined(_WIN32)
        "\\", "C:", "C:/", "c:\\", "C:/..", "C:\\work\\..", "//server/share", "\\\\server\\share\\", "//server", "\\\\?\\C:\\", "\\\\?\\UNC\\server\\share",
        "\\\\.\\C:", "\\\\.\\PhysicalDrive0", "work\\tree\\..", "work\\."
#endif
    };
    FilesFolder f;
    size_t i;
    LNV_REQUIRE(ft_enter(&f, "refuse"));
    LNV_CHECK(ft_make_tree(&f, 40) > 50u);
    for (i = 0u; i < LNV_ARRAY_COUNT(refused); ++i) {
        files_faults_reset(0, 0u);
        LNV_CHECK_EQ_INT(lnv_fs_remove_tree(refused[i], NULL, NULL), LNV_ERR_INVALID_ARGUMENT);
        if (files_faults.calls != 0) lnv_test_failf(__FILE__, __LINE__, "\"%s\": %d system calls", refused[i], files_faults.calls);
    }
    files_faults_reset(0, 0u);
    LNV_CHECK_EQ_INT(lnv_fs_remove_tree(NULL, NULL, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(files_faults.calls == 0);
    LNV_CHECK_EQ_INT(lnv_fs_remove_tree("work/nothing", NULL, NULL), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(lnv_fs_remove_tree("work/nothing/at/all", NULL, NULL), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(lnv_fs_remove_tree("work/tree/doc", NULL, NULL), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_fs_remove_tree("work/tree/doc/a", NULL, NULL), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(lnv_fs_remove_tree("work/tree/a/away", NULL, NULL), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_fs_remove_tree("work/tree/a/away/", NULL, NULL), LNV_ERR_PRECONDITION);
    LNV_CHECK(files_is_link(files_in(&f, "work/tree/a/away")) && files_has(files_in(&f, "work/tree/doc"), "in the tree"));
    if (ft_can_link) {
        LNV_CHECK_EQ_INT(lnv_fs_remove_tree("work/tree/folder_link", NULL, NULL), LNV_ERR_PRECONDITION);
        LNV_CHECK_EQ_INT(lnv_fs_remove_tree("work/tree/link", NULL, NULL), LNV_ERR_PRECONDITION);
        LNV_CHECK_EQ_INT(lnv_fs_remove_tree("work/tree/to_nothing", NULL, NULL), LNV_ERR_PRECONDITION);
        LNV_CHECK(files_is_link(files_in(&f, "work/tree/folder_link")) && files_is_link(files_in(&f, "work/tree/link")));
    }
    LNV_CHECK(files_faults.open == 0);
    ft_leave(&f);
}

/* A chain of folders with names of one letter, and a file in the last one. */
static bool ft_make_chain(const FilesFolder *f, int folders)
{
    static char path[1000];
    size_t n = (size_t)snprintf(path, sizeof(path), "%s/work/tree", f->path);
    int i;
    if (n >= sizeof(path) - 2u * (size_t)folders - 5u || !files_make_dir(path)) return false;
    for (i = 1; i < folders; ++i) {
        memcpy(path + n, "/d", 3u);
        n += 2u;
        if (!files_make_dir(path)) return false;
    }
    memcpy(path + n, "/x", 3u);
    return files_put(path, "x");
}

static void test_depth(void)
{
    FilesFolder f;
    LNV_REQUIRE(ft_enter(&f, "depth"));
    files_faults_reset(0, 0u);
    LNV_CHECK(ft_make_chain(&f, (int)LNV_FS_MAX_TREE_DEPTH));
    LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));
    LNV_CHECK(files_count(files_in(&f, "work")) == 0);
    /* One more: the rest is deleted, and that stays. */
    LNV_CHECK(ft_make_chain(&f, (int)LNV_FS_MAX_TREE_DEPTH + 1) && files_put(files_in(&f, "work/tree/doc"), "x"));
    LNV_CHECK_EQ_INT(lnv_fs_remove_tree("work/tree", NULL, NULL), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(files_count(files_in(&f, "work/tree")) == 1 && files_exists(files_in(&f, "work/tree/d/d/d")));
    LNV_CHECK_OK(lnv_fs_remove_tree("work/tree/d", NULL, NULL));
    LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));
    LNV_CHECK(files_count(files_in(&f, "work")) == 0 && files_faults.open == 0);
    ft_leave(&f);
}

/* A chain of any length, made from its end: no path to it has to be longer than what the system takes. */
static bool ft_make_deep(const FilesFolder *f, int folders, const char *name)
{
    char inner[256];
    int i;
    (void)snprintf(inner, sizeof(inner), "work/next/%s", name);
    if (!files_make_dir(files_in(f, "work/tree")) || !files_put(files_in(f, "work/tree/x"), "x")) return false;
    for (i = 1; i < folders; ++i) {
        if (!files_make_dir(files_in(f, "work/next")) || !files_rename(files_in(f, "work/tree"), files_in(f, inner)) ||
            !files_rename(files_in(f, "work/next"), files_in(f, "work/tree"))) return false;
    }
    return true;
}

/* "work/tree", and `levels` folders further down. */
static const char *ft_further_down(int levels, const char *name)
{
    static char path[LNV_FS_MAX_PATH_BYTES + 1u];
    const size_t len = strlen(name);
    size_t n = strlen("work/tree");
    memcpy(path, "work/tree", n + 1u);
    for (; levels > 0 && n + len + 2u < sizeof(path); --levels) {
        path[n] = '/';
        memcpy(path + n + 1u, name, len + 1u);
        n += len + 1u;
    }
    return path;
}

/* What files.h says about folders that are deeper. */
static void test_deeper(void)
{
    static const struct { int folders, step; size_t name; } chains[] = {
        {300, 100, 1u},
#if defined(_WIN32)
        {200, 30, 100u}         /* elsewhere the guard cannot tell where something is whose path has more than 4096 bytes */
#endif
    };
    FilesFolder f;
    size_t i;
    LNV_REQUIRE(ft_enter(&f, "deeper"));
    files_faults_reset(0, 0u);
    for (i = 0u; i < LNV_ARRAY_COUNT(chains); ++i) {
        char name[101];
        int calls = 0, level = 0;
        LnvResult r;
        memset(name, 'd', chains[i].name);
        name[chains[i].name] = '\0';
        /* First a folder further down, then this one. That needs a path to the other one. */
        if (chains[i].name == 1u) {
            LNV_REQUIRE(ft_make_deep(&f, chains[i].folders, name));
            while ((r = lnv_fs_remove_tree(ft_further_down(level, name), NULL, NULL)) == LNV_ERR_LIMIT_EXCEEDED && ++calls < 20) level += chains[i].step;
            LNV_CHECK_OK(r);
            LNV_CHECK(calls == 2 && files_exists(files_in(&f, "work/tree")));
            while (level > 0 && r == LNV_OK) {
                level -= chains[i].step;
                r = lnv_fs_remove_tree(ft_further_down(level, name), NULL, NULL);
            }
            LNV_CHECK_OK(r);
            LNV_CHECK(files_count(files_in(&f, "work")) == 0);
        }
        /* Or the other one is moved up. */
        LNV_REQUIRE(ft_make_deep(&f, chains[i].folders, name));
        for (calls = 0; (r = lnv_fs_remove_tree("work/tree", NULL, NULL)) == LNV_ERR_LIMIT_EXCEEDED && calls < 20; ++calls) {
            LNV_CHECK_OK(faulty_fs_rename(ft_further_down(chains[i].step, name), "work/up", 0u));
            LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));
            LNV_CHECK_OK(faulty_fs_rename("work/up", "work/tree", 0u));
        }
        LNV_CHECK_OK(r);
        LNV_CHECK(calls == (chains[i].folders - (int)LNV_FS_MAX_TREE_DEPTH + chains[i].step - 1) / chains[i].step);
        LNV_CHECK(files_count(files_in(&f, "work")) == 0 && files_faults.open == 0);
        LNV_CHECK(ft_bait_is_whole(&f));
    }
    ft_leave(&f);
}

/* Every attempt to delete something fails, but for the first `ft_skip`; the first one that fails with an error of its own. If that
 * is EACCES it is asked a second time, whether it is a folder, and gets the same answer. */
static uint32_t ft_first_error, ft_other_error;
static int ft_skip, ft_first_times;

static void ft_fail_all(int call, const char *name)
{
#if defined(_WIN32)
    if (strcmp(name, "delete") != 0) return;
#else
    if (strcmp(name, "unlinkat") != 0) return;
#endif
    if (ft_skip-- > 0) return;
    files_faults.fail_at = call;
    files_faults.error = ft_first_times > 0 ? ft_first_error : ft_other_error;
    --ft_first_times;
}

/* Of several errors the first one is returned, whatever the others are; and nothing is left without an error. */
static void test_first_error(void)
{
#if defined(_WIN32)
    static const uint32_t errors[] = {ERROR_ACCESS_DENIED, ERROR_SHARING_VIOLATION, ERROR_GEN_FAILURE};
#else
    static const uint32_t errors[] = {EACCES, EBUSY, EIO};
#endif
    FilesFolder f;
    size_t i, k;
    LNV_REQUIRE(ft_enter(&f, "first"));
    LNV_CHECK(files_make_dir(files_in(&f, "work/tree")) && files_put(files_in(&f, "work/tree/a"), "a") && files_put(files_in(&f, "work/tree/b"), "b"));
    for (i = 0u; i < LNV_ARRAY_COUNT(errors); ++i) {
        for (k = 0u; k < LNV_ARRAY_COUNT(errors); ++k) {
            files_faults_reset(0, 0u);
            files_faults.before = ft_fail_all;
            ft_first_error = errors[i];
            ft_other_error = errors[k];
#if defined(_WIN32)
            ft_skip = 0;
            ft_first_times = 1;
#else
            ft_skip = 1;            /* the folder itself: that it is not empty is no error yet */
            ft_first_times = errors[i] == EACCES ? 3 : 1;      /* it could be a folder: rmdir, then once more */
#endif
            LNV_CHECK_EQ_INT(lnv_fs_remove_tree("work/tree", NULL, NULL), lnv_os_result_(errors[i]));
            LNV_CHECK(ft_first_times < 0 && files_count(files_in(&f, "work/tree")) == 2 && files_faults.open == 0);
        }
    }
    files_faults_reset(0, 0u);
    LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));
    ft_leave(&f);
}

/* The caller stops after every number of entries: exactly so many are gone. */
static void test_cancel(void)
{
    FilesFolder f;
    FtProgress p;
    uint64_t n = 0u, stop;
    LNV_REQUIRE(ft_enter(&f, "cancel"));
    files_faults_reset(0, 0u);
    for (stop = 1u; stop < 100u; stop += stop < 20u ? 1u : 7u) {
        uint64_t left;
        n = ft_make_tree(&f, 40);
        LNV_REQUIRE(n > 50u);
        memset(&p, 0, sizeof(p));
        p.stop_at = stop < n ? stop : n;
        /* Nothing is left after the last one: that is no cancellation. */
        LNV_CHECK_EQ_INT(lnv_fs_remove_tree("work/tree", ft_progress, &p), stop < n ? LNV_ERR_CANCELLED : LNV_OK);
        LNV_CHECK(p.calls == p.stop_at && !p.wrong && files_faults.open == 0);
        left = n - p.calls;
        memset(&p, 0, sizeof(p));
        LNV_CHECK_EQ_INT(lnv_fs_remove_tree("work/tree", ft_progress, &p), left > 0u ? LNV_OK : LNV_ERR_NOT_FOUND);
        LNV_CHECK_EQ_U64(p.calls, left);
        LNV_CHECK(ft_bait_is_whole(&f));
    }
    ft_leave(&f);
}

/* Every system call fails once, with several errors. What can be deleted is, the bait stays, and nothing stays open. */
static void test_tree_faults(void)
{
#if defined(_WIN32)
    static const uint32_t errors[] = {ERROR_ACCESS_DENIED, ERROR_FILE_NOT_FOUND, ERROR_INVALID_PARAMETER, ERROR_SHARING_VIOLATION, ERROR_GEN_FAILURE};
    const size_t kinds = getenv("LNV_TEST_LONG") != NULL ? 5u : 2u;
    const int modes = 2;
#else
    static const uint32_t errors[] = {EACCES, EBUSY, ENOENT, EIO, EPERM, ENOTDIR, ENOTEMPTY, EMFILE};
    const size_t kinds = LNV_ARRAY_COUNT(errors);
    const int modes = 2;
#endif
    FilesFolder f;
    size_t k;
    int at, mode, failures = 0, successes = 0;
    LNV_REQUIRE(ft_enter(&f, "fails"));
    for (mode = 0; mode < modes; ++mode) {
        for (k = 0u; k < kinds; ++k) {
            for (at = 1;; ++at) {
                const uint64_t n = ft_make_tree(&f, 1);
                FtProgress p;
                LnvResult r;
                bool reached;
                LNV_REQUIRE(n > 13u);
                memset(&p, 0, sizeof(p));
                files_faults_reset(at, errors[k]);
                files_faults.old_ways = files_faults.folder_is_eperm = mode == 1;
                r = lnv_fs_remove_tree("work/tree", ft_progress, &p);
                reached = files_faults.failed != NULL;
                LNV_CHECK(files_faults.open == 0 && !files_faults.inherited && !p.wrong);
                LNV_REQUIRE(ft_bait_is_whole(&f));
                if (r == LNV_OK && files_count(files_in(&f, "work/tree")) == 0 && lnv_os_result_(errors[k]) == LNV_ERR_NOT_FOUND) {
                    LNV_CHECK(files_remove(files_in(&f, "work/tree")));         /* the last step was told that somebody else has done it */
                }
                LNV_CHECK((r == LNV_OK) == !files_exists(files_in(&f, "work/tree")));
                LNV_CHECK(reached || r == LNV_OK);
                failures += r != LNV_OK;
                successes += r == LNV_OK;
                if (r != LNV_OK) {
                    const LnvResult wanted = lnv_os_result_(errors[k]);
                    /* What does not work is said, as what it means for the caller. */
                    if (r != wanted && r != LNV_ERR_BUSY && !((r == LNV_ERR_NOT_FOUND || r == LNV_ERR_PRECONDITION) && p.calls == 0u)) {
                        lnv_test_failf(__FILE__, __LINE__, "call %d (%s), error %u: %d", at, files_faults.failed, (unsigned)errors[k], (int)r);
                    }
                    files_faults_reset(0, 0u);
                    LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));
                }
                if (!reached) break;
            }
            LNV_CHECK(at > 25);
        }
    }
    /* Most of what fails once works in the next pass. */
    LNV_CHECK(failures > 10 && successes > failures);
    files_faults_reset(0, 0u);
    ft_leave(&f);
}

/* "work/tree" with one file, or with a folder that has one in it. */
static bool ft_make_small(const FilesFolder *f, bool folder)
{
    return files_make_dir(files_in(f, "work/tree")) && (!folder || files_make_dir(files_in(f, "work/tree/s"))) &&
           files_put(files_in(f, folder ? "work/tree/s/doc" : "work/tree/doc"), "x");
}

/* One certain call fails, where that must have a certain result. */
static void test_steps(void)
{
    /* With one file, unlinkat is called for the folder, the file, the folder. With a folder: for the outer one, the inner one twice,
     * the file, the inner one, the outer one. `many` as in files_faults.h. */
    static const struct { bool folder; const char *call; int nth, many, error; LnvResult result; } steps[] = {
#if defined(_WIN32)
        /* Here a folder is deleted once before and once after what is in it, too, and GetFileInformationByHandleEx is called for the
         * kind of the outer one, then to begin and to end each list. */
        {false, "GetFileInformationByHandleEx", 1, 1, ERROR_GEN_FAILURE, LNV_ERR_IO},
        {false, "GetFileInformationByHandleEx", 2, 1, ERROR_GEN_FAILURE, LNV_ERR_IO},                       /* and not only that something is left */
        {false, "GetFileInformationByHandleEx", 3, 1, ERROR_GEN_FAILURE, LNV_OK},                           /* there was nothing more */
        {true, "NtCreateFile", 1, 1, ERROR_FILE_NOT_FOUND, LNV_OK},                                         /* somebody else has deleted it, so look again */
        {true, "NtCreateFile", 1, 1, ERROR_SHARING_VIOLATION, LNV_ERR_BUSY},
        {true, "delete", 1, 1, ERROR_GEN_FAILURE, LNV_ERR_IO},
        {true, "delete", 3, 1, ERROR_ACCESS_DENIED, LNV_ERR_ACCESS_DENIED},
        {false, "delete", 2, 1, ERROR_ACCESS_DENIED, LNV_ERR_ACCESS_DENIED}
#else
        {false, "open", 1, 1, EINTR, LNV_OK}, {false, "openat", 1, 1, EINTR, LNV_OK}, {false, "readdir", 1, 1, EINTR, LNV_OK},
        {false, "readdir", 1, 1, EIO, LNV_ERR_IO},                      /* and not only that something is left */
        {true, "openat", 2, 1, ENOTDIR, LNV_OK}, {true, "openat", 2, 1, ELOOP, LNV_OK},     /* not a folder any more: look again */
        {true, "unlinkat", 2, 1, EPERM, LNV_OK},                        /* how other systems say that it is a folder */
        {true, "unlinkat", 4, 3, EPERM, LNV_ERR_ACCESS_DENIED}, {true, "unlinkat", 4, 3, EACCES, LNV_ERR_ACCESS_DENIED},       /* a file that may not be deleted */
        {false, "unlinkat", 1, 1, EEXIST, LNV_OK}, {false, "unlinkat", 3, 1, EEXIST, LNV_OK},           /* the other way to say "not empty" */
        {false, "unlinkat", 2, 1, ENOENT, LNV_OK},                      /* somebody else has deleted it, so look again */
        {false, "unlinkat", 3, 1, ENOENT, LNV_OK}                       /* also the folder itself; not true here, so it is still there */
#endif
    };
    FilesFolder f;
    size_t i;
    LNV_REQUIRE(ft_enter(&f, "steps"));
    for (i = 0u; i < 2u * LNV_ARRAY_COUNT(steps); ++i) {
        const size_t k = i / 2u;
        LnvResult r;
        LNV_REQUIRE(ft_make_small(&f, steps[k].folder));
        files_faults_reset(0, 0u);
        files_faults.folder_is_eperm = i % 2u != 0u;
        files_faults.fail_name = steps[k].call;
        files_faults.fail_nth = steps[k].nth;
        files_faults.fail_many = steps[k].many;
        files_faults.fail_error = (uint32_t)steps[k].error;
        r = lnv_fs_remove_tree("work/tree", NULL, NULL);
        if (r != steps[k].result || files_faults.failed == NULL || (r != LNV_OK && !files_exists(files_in(&f, "work/tree")))) {
            lnv_test_failf(__FILE__, __LINE__, "step %u: %s", (unsigned)k, lnv_result_name(r));
        }
        LNV_CHECK(files_faults.open == 0 && files_faults.calls < 40);
        files_faults_reset(0, 0u);
        if (files_exists(files_in(&f, "work/tree"))) LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));
    }
#if !defined(_WIN32)
    /* A file that really may not be deleted. That it could have been a folder is no reason to look again and again. */
    for (i = 0u; i < 2u; ++i) {
        LNV_CHECK(ft_make_small(&f, true));
        files_faults_reset(0, 0u);
        files_faults.folder_is_eperm = i != 0u;
        files_faults.keeps_files = true;
        LNV_CHECK_EQ_INT(lnv_fs_remove_tree("work/tree", NULL, NULL), LNV_ERR_ACCESS_DENIED);
        LNV_CHECK(files_has(files_in(&f, "work/tree/s/doc"), "x") && files_faults.calls < 40 && files_faults.open == 0);
        files_faults_reset(0, 0u);
        LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));
    }
    /* One of two files stays. That is no reason to go through the folder again and again. */
    LNV_CHECK(ft_make_small(&f, false) && files_put(files_in(&f, "work/tree/doc2"), "x"));
    files_faults_reset(0, 0u);
    files_faults.fail_name = "unlinkat";
    files_faults.fail_nth = 3;
    files_faults.fail_many = 1000;
    files_faults.fail_error = ENOTEMPTY;
    LNV_CHECK_EQ_INT(lnv_fs_remove_tree("work/tree", NULL, NULL), LNV_ERR_BUSY);
    LNV_CHECK(files_count(files_in(&f, "work/tree")) == 1 && files_faults.calls < 40);
    files_faults_reset(0, 0u);
    LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));
#endif
    ft_leave(&f);
}

#if !defined(_WIN32)
/* In each folder something new appears once. More of them than the times that one folder is gone through. */
static int ft_unlinks, ft_all_unlinks;

static void ft_not_empty_once(int call, const char *name)
{
    if (strcmp(name, "openat") == 0) ft_unlinks = 0;
    ft_all_unlinks += strcmp(name, "unlinkat") == 0;
    if (strcmp(name, "unlinkat") != 0 || ++ft_unlinks != 2) return;
    files_faults.fail_at = call;
    files_faults.error = ENOTEMPTY;
}

static void test_passes(void)
{
    FilesFolder f;
    char name[64];
    int i;
    LNV_REQUIRE(ft_enter(&f, "passes"));
    ft_all_unlinks = 0;
    LNV_CHECK(files_make_dir(files_in(&f, "work/tree")));
    for (i = 0; i < 150; ++i) {
        (void)snprintf(name, sizeof(name), "work/tree/%d", i);
        LNV_CHECK(files_make_dir(files_in(&f, name)));
        (void)snprintf(name, sizeof(name), "work/tree/%d/doc", i);
        LNV_CHECK(files_put(files_in(&f, name), "x"));
    }
    files_faults_reset(0, 0u);
    files_faults.before = ft_not_empty_once;
    LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));
    LNV_CHECK(files_count(files_in(&f, "work")) == 0 && files_faults.open == 0);
    /* No folder is given up and tried again from the one above: that would be two more calls each. */
    LNV_CHECK_EQ_INT(ft_all_unlinks, 2 + 150 * 5);
    files_faults_reset(0, 0u);
    ft_leave(&f);
}
#endif

/* Something is done to the folder at the moment when it is about to be deleted. */
static const FilesFolder *ft_folder;
static int ft_times;
static bool ft_removes;

static bool ft_is_last_step(const char *name)
{
#if defined(_WIN32)
    return strcmp(name, "delete") == 0 && files_count(files_in(ft_folder, "work/tree")) == 0;
#else
    return strcmp(name, "unlinkat") == 0 && files_count(files_in(ft_folder, "work/tree")) == 0;
#endif
}

static void ft_put_more(int call, const char *name)
{
    LNV_UNUSED(call);
    if (ft_times <= 0 || !ft_is_last_step(name)) return;
    --ft_times;
    LNV_CHECK(files_put(files_in(ft_folder, "work/tree/new"), "new"));
}

static void ft_be_quicker(int call, const char *name)
{
    LNV_UNUSED(call);
    if (!ft_removes || files_count(files_in(ft_folder, "work/tree/a")) < 0) return;
#if defined(_WIN32)
    if (strcmp(name, "NtCreateFile") != 0) return;
#else
    if (strcmp(name, "unlinkat") != 0) return;
#endif
    ft_removes = files_remove(files_in(ft_folder, "work/tree/doc"));
}

static void test_others_meanwhile(void)
{
    FilesFolder f;
    uint64_t n;
    LNV_REQUIRE(ft_enter(&f, "others"));
    ft_folder = &f;
    n = ft_make_tree(&f, 40);
    LNV_CHECK(n > 50u);
    files_faults_reset(0, 0u);
    files_faults.before = ft_put_more;
    ft_times = 5;
    LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));
    LNV_CHECK(ft_times == 0 && files_count(files_in(&f, "work")) == 0);
    /* Also if there were only folders in it. */
    LNV_CHECK(ft_make_small(&f, true));
    ft_times = 1;
    LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));
    LNV_CHECK(ft_times == 0 && files_count(files_in(&f, "work")) == 0);
    /* Without end: it gives up, and says that others are at work there. */
    LNV_CHECK(files_make_dir(files_in(&f, "work/tree")) && files_put(files_in(&f, "work/tree/doc"), "x"));
    ft_times = 100000;
    LNV_CHECK_EQ_INT(lnv_fs_remove_tree("work/tree", NULL, NULL), LNV_ERR_BUSY);
    LNV_CHECK(ft_times > 99000 && files_faults.open == 0);
    files_faults_reset(0, 0u);
    LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));
    /* Somebody else deletes it, too. */
    LNV_CHECK(ft_make_tree(&f, 40) == n);
    files_faults.before = ft_be_quicker;
    ft_removes = true;
    LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));
    LNV_CHECK(files_count(files_in(&f, "work")) == 0 && files_faults.open == 0);
    files_faults_reset(0, 0u);
    ft_leave(&f);
}

/* The number of the call that deletes the first of the files in "tree/s"; before that: "tree", "s" and "tree", "s" by its name, "s". */
#if defined(_WIN32)
#  define FT_FIRST_FILE 2
#else
#  define FT_FIRST_FILE 4
#endif

/* Something could not be deleted, and then the caller stops it: that is what the caller hears. */
static void test_cancel_after_error(void)
{
    FilesFolder f;
    FtProgress p;
    LNV_REQUIRE(ft_enter(&f, "stop"));
    LNV_REQUIRE(ft_make_small(&f, true) && files_put(files_in(&f, "work/tree/s/doc2"), "x"));
    files_faults_reset(0, 0u);
#if defined(_WIN32)
    files_faults.fail_name = "delete";
    files_faults.fail_error = ERROR_SHARING_VIOLATION;
#else
    files_faults.fail_name = "unlinkat";
    files_faults.fail_error = EBUSY;
#endif
    files_faults.fail_nth = FT_FIRST_FILE;
    memset(&p, 0, sizeof(p));
    p.stop_at = 1u;
    LNV_CHECK_EQ_INT(lnv_fs_remove_tree("work/tree", ft_progress, &p), LNV_ERR_CANCELLED);
    LNV_CHECK(files_faults.failed != NULL && p.calls == 1u && files_count(files_in(&f, "work/tree/s")) == 1 && files_faults.open == 0);
    files_faults_reset(0, 0u);
    LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));
    ft_leave(&f);
}

#if !defined(_WIN32)
/* The folder in it is a file all at once, in front of any one call. It is deleted all the same. */
static int ft_file_at;

static void ft_become_file(int call, const char *name)
{
    LNV_UNUSED(name);
    if (call != ft_file_at || files_count(files_in(ft_folder, "work/tree/s")) < 0) return;
    LNV_CHECK(files_remove(files_in(ft_folder, "work/tree/s/doc")) || files_count(files_in(ft_folder, "work/tree/s")) == 0);
    LNV_CHECK(files_remove(files_in(ft_folder, "work/tree/s")) && files_put(files_in(ft_folder, "work/tree/s"), "a file now"));
}

static void test_became_file(void)
{
    FilesFolder f;
    int mode, reached = 0;
    LNV_REQUIRE(ft_enter(&f, "became"));
    ft_folder = &f;
    for (mode = 0; mode < 2; ++mode) {
        for (ft_file_at = 1;; ++ft_file_at) {
            FtProgress p;
            LnvResult r;
            bool more;
            memset(&p, 0, sizeof(p));
            LNV_REQUIRE(ft_make_small(&f, true));
            files_faults_reset(0, 0u);
            files_faults.folder_is_eperm = mode == 1;
            files_faults.before = ft_become_file;
            r = lnv_fs_remove_tree("work/tree", ft_progress, &p);
            more = files_faults.calls >= ft_file_at;
            reached += more;
            LNV_CHECK(p.calls >= 2u && !p.wrong);       /* "s" and "tree" */
            if (r != LNV_OK || files_faults.open != 0 || files_count(files_in(&f, "work")) != 0) {
                lnv_test_failf(__FILE__, __LINE__, "mode %d, in front of call %d: %s, %d are open, %d left", mode, ft_file_at, lnv_result_name(r), files_faults.open, files_count(files_in(&f, "work")));
                files_faults_reset(0, 0u);
                (void)lnv_fs_remove_tree("work/tree", NULL, NULL);
            }
            if (!more) break;
        }
    }
    LNV_CHECK(reached > 20);
    files_faults_reset(0, 0u);
    ft_leave(&f);
}
#endif

/* Somebody else deletes all of it, or the folder in it, in front of any one call. */
static int ft_gone_at;
static bool ft_gone_whole;

static void ft_delete_first(int call, const char *name)
{
    static const char *const names[] = {"work/tree/s/doc", "work/tree/s", "work/tree/doc", "work/tree"};
    size_t i;
    LNV_UNUSED(name);
    if (call != ft_gone_at) return;
    for (i = 0u; i < (ft_gone_whole ? 4u : 2u); ++i) (void)files_remove(files_in(ft_folder, names[i]));
}

static void test_others_first(void)
{
    FilesFolder f;
    int mode, reached = 0;
    LNV_REQUIRE(ft_enter(&f, "first"));
    ft_folder = &f;
    for (mode = 0; mode < 4; ++mode) {
        ft_gone_whole = mode % 2 == 0;
        for (ft_gone_at = 1;; ++ft_gone_at) {
            LnvResult r;
            bool more;
            LNV_REQUIRE(ft_make_small(&f, true) && files_put(files_in(&f, "work/tree/s/doc"), "x") && files_put(files_in(&f, "work/tree/doc"), "x"));
            files_faults_reset(0, 0u);
            files_faults.old_ways = mode >= 2;
            files_faults.before = ft_delete_first;
            r = lnv_fs_remove_tree("work/tree", NULL, NULL);
            more = files_faults.calls >= ft_gone_at;
            reached += more;
            /* Before the folder was opened there is none, and nobody knows that there was one. */
            if ((r != LNV_OK && (r != LNV_ERR_NOT_FOUND || !ft_gone_whole || ft_gone_at > 3)) || files_faults.open != 0 || files_count(files_in(&f, "work")) != 0) {
                lnv_test_failf(__FILE__, __LINE__, "mode %d, in front of call %d: %s, %d are open, %d left", mode, ft_gone_at, lnv_result_name(r), files_faults.open, files_count(files_in(&f, "work")));
                files_faults_reset(0, 0u);
                (void)lnv_fs_remove_tree("work/tree", NULL, NULL);
            }
            if (!more) break;
        }
    }
    LNV_CHECK(reached > 40);
    files_faults_reset(0, 0u);
    ft_leave(&f);
}

/* A read-only file with another name elsewhere: there it stays as it was. */
static void test_other_names(void)
{
    FilesFolder f;
    int mode;
    LNV_REQUIRE(ft_enter(&f, "names"));
    if (!files_can_hard_link(f.path)) {
        ft_leave(&f);
        return;
    }
    for (mode = 0; mode < 2; ++mode) {
        const char *const other = files_in(&f, "work_bait/other");
        LnvFileInfo before = lnv_file_info_default(), after = lnv_file_info_default();
        LNV_REQUIRE(ft_make_small(&f, true) && files_put(other, "other") && files_set_time(other, 1700000000ll * 1000000000ll) &&
                    files_hard_link(other, files_in(&f, "work/tree/s/other")) && files_set_read_only(other, true));
        (void)files_set_hidden(other);
        LNV_CHECK_OK(lnv_fs_stat(other, 0u, &before));
        files_faults_reset(0, 0u);
        files_faults.old_ways = mode == 1;
        LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));
        LNV_CHECK_OK(lnv_fs_stat(other, 0u, &after));
        if ((before.attributes & LNV_FILE_ATTR_READ_ONLY) == 0u || after.attributes != before.attributes || after.modified_ns != before.modified_ns) {
            lnv_test_failf(__FILE__, __LINE__, "mode %d: attributes %x, before %x; time %lld, before %lld", mode, (unsigned)after.attributes, (unsigned)before.attributes,
                           (long long)after.modified_ns, (long long)before.modified_ns);
        }
        LNV_CHECK(files_has(other, "other") && files_count(files_in(&f, "work")) == 0 && files_faults.open == 0);
        LNV_CHECK(files_set_read_only(other, false) && files_remove(other));
    }
    files_faults_reset(0, 0u);
    ft_leave(&f);
}

#if defined(_WIN32)
/* "tree" is a read-only folder, with another one in it, which has a read-only file and such a folder. */
static bool ft_make_read_only(const FilesFolder *f)
{
    static const char *const names[] = {"work/tree", "work/tree/d", "work/tree/d/e", "work/tree/d/e/x", "work/tree/d/x"};
    size_t i;
    bool done = true;
    for (i = 0u; i < LNV_ARRAY_COUNT(names); ++i) done = done && (i < 3u ? files_make_dir(files_in(f, names[i])) : files_put(files_in(f, names[i]), "x"));
    for (i = 0u; i < LNV_ARRAY_COUNT(names); ++i) done = done && files_set_read_only(files_in(f, names[i]), true) && files_set_hidden(files_in(f, names[i]));
    return done;
}

/* Windows: a folder can have the read-only attribute, too; one with a picture of its own has it. That protects nothing in it. */
static void test_read_only_folders(void)
{
    FilesFolder f;
    int mode;
    LNV_REQUIRE(ft_enter(&f, "folders"));
    for (mode = 0; mode < 2; ++mode) {
        void *held;
        LNV_REQUIRE(ft_make_read_only(&f));
        files_faults_reset(0, 0u);
        files_faults.old_ways = mode == 1;
        LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));
        LNV_CHECK(files_count(files_in(&f, "work")) == 0 && files_faults.open == 0);
        if (files_exists(files_in(&f, "work/tree"))) LNV_REQUIRE(files_remove(files_in(&f, "work/tree")));
        /* What has to stay keeps its attributes. */
        LNV_REQUIRE(ft_make_read_only(&f));
        held = files_hold(files_in(&f, "work/tree/d/e/x"));
        LNV_CHECK(held != NULL);
        LNV_CHECK_EQ_INT(lnv_fs_remove_tree("work/tree", NULL, NULL), LNV_ERR_BUSY);
        files_release(held);
        LNV_CHECK(files_count(files_in(&f, "work/tree")) == 1 && files_count(files_in(&f, "work/tree/d")) == 1 && files_count(files_in(&f, "work/tree/d/e")) == 1);
        LNV_CHECK(files_is_read_only(files_in(&f, "work/tree")) && files_is_hidden(files_in(&f, "work/tree")));
        LNV_CHECK(files_is_read_only(files_in(&f, "work/tree/d")) && files_is_hidden(files_in(&f, "work/tree/d")));
        LNV_CHECK(files_is_read_only(files_in(&f, "work/tree/d/e")) && files_is_hidden(files_in(&f, "work/tree/d/e")));
        LNV_CHECK(files_is_read_only(files_in(&f, "work/tree/d/e/x")) && files_is_hidden(files_in(&f, "work/tree/d/e/x")));
        LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));
        LNV_CHECK(files_count(files_in(&f, "work")) == 0 && files_faults.open == 0);
        if (files_exists(files_in(&f, "work/tree"))) LNV_REQUIRE(files_remove(files_in(&f, "work/tree")));
    }
    files_faults_reset(0, 0u);
    ft_leave(&f);
}

/* [KI-1206] Windows: an entry enumerated as a file is replaced by a non-empty folder before being
 * opened; remove_tree reopens with FILE_LIST_DIRECTORY and still clears the subtree safely. */
static int ft_nt_opens;
static bool ft_swap_to_junction;

static void ft_before_file_to_folder(int call, const char *name)
{
    LNV_UNUSED(call);
    if (strcmp(name, "NtCreateFile") != 0) return;
    ++ft_nt_opens;
    if (ft_nt_opens == 1) {
        /* 1: right after GetFileInformationByHandleEx cached `x` as a file, replace it with a non-empty folder. */
        LNV_CHECK(files_remove(files_in(ft_folder, "work/tree/x")) &&
                  files_make_dir(files_in(ft_folder, "work/tree/x")) &&
                  files_put(files_in(ft_folder, "work/tree/x/child"), "in"));
    } else if (ft_swap_to_junction && ft_nt_opens == 2) {
        /* 2: right before reopening with FILE_LIST_DIRECTORY, swap the folder to a junction to work_bait. */
        LNV_CHECK(files_remove(files_in(ft_folder, "work/tree/x/child")) &&
                  files_remove(files_in(ft_folder, "work/tree/x")) &&
                  files_junction(files_in(ft_folder, "work_bait"), files_in(ft_folder, "work/tree/x")));
    }
}

static void test_file_became_folder(void)
{
    FilesFolder f;
    LNV_REQUIRE(ft_enter(&f, "became_dir"));
    ft_folder = &f;

    /* 1. Normal race: sole entry `x` replaced by non-empty folder between directory read and open. */
    LNV_REQUIRE(files_make_dir(files_in(&f, "work/tree")) &&
                files_put(files_in(&f, "work/tree/x"), "x"));
    files_faults_reset(0, 0u);
    ft_nt_opens = 0;
    ft_swap_to_junction = false;
    files_faults.before = ft_before_file_to_folder;
    LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));
    files_faults.before = NULL;
    LNV_CHECK_EQ_INT(ft_nt_opens, 3); /* 1: x (no list), 2: reopen x (with list), 3: child */
    LNV_CHECK(!files_exists(files_in(&f, "work/tree")) && files_count(files_in(&f, "work")) == 0);
    LNV_CHECK_EQ_INT(files_faults.open, 0);
    if (files_exists(files_in(&f, "work/tree"))) {
        files_faults_reset(0, 0u);
        LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));
    }

    /* 2. Reopen fails: reports the reopen error cleanly without leaking handles. */
    LNV_REQUIRE(files_make_dir(files_in(&f, "work/tree")) &&
                files_put(files_in(&f, "work/tree/x"), "x"));
    files_faults_reset(0, 0u);
    ft_nt_opens = 0;
    ft_swap_to_junction = false;
    files_faults.before = ft_before_file_to_folder;
    files_faults.fail_name = "NtCreateFile";
    files_faults.fail_nth = 2;
    files_faults.fail_error = ERROR_SHARING_VIOLATION;
    LNV_CHECK_EQ_INT(lnv_fs_remove_tree("work/tree", NULL, NULL), LNV_ERR_BUSY);
    files_faults.before = NULL;
    LNV_CHECK(files_faults.failed != NULL && files_faults.open == 0);
    files_faults_reset(0, 0u);
    LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));
    LNV_CHECK(files_count(files_in(&f, "work")) == 0);

    /* 3. Double swap: folder swapped to a junction to work_bait right before reopen; bait stays intact. */
    LNV_REQUIRE(files_make_dir(files_in(&f, "work/tree")) &&
                files_put(files_in(&f, "work/tree/x"), "x"));
    files_faults_reset(0, 0u);
    ft_nt_opens = 0;
    ft_swap_to_junction = true;
    files_faults.before = ft_before_file_to_folder;
    LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));
    files_faults.before = NULL;
    ft_swap_to_junction = false;
    LNV_CHECK_EQ_INT(ft_nt_opens, 2); /* 1: x (no list), 2: reopen junction and delete immediately */
    LNV_CHECK(!files_exists(files_in(&f, "work/tree")) && files_count(files_in(&f, "work")) == 0);
    LNV_CHECK(files_faults.open == 0 && ft_bait_is_whole(&f));

    files_faults_reset(0, 0u);
    ft_leave(&f);
}
#endif

/* Something in there cannot be deleted: everything else is. */
static void test_in_use(void)
{
    FilesFolder f;
    LNV_REQUIRE(ft_enter(&f, "use"));
    files_faults_reset(0, 0u);
    LNV_CHECK(ft_make_tree(&f, 40) > 50u);
#if defined(_WIN32)
    {
        void *held = files_hold(files_in(&f, "work/tree/a/b/c/doc"));
        void *used = files_use(files_in(&f, "work/tree/a/doc"));
        LNV_CHECK(held != NULL && used != NULL);
        LNV_CHECK_EQ_INT(lnv_fs_remove_tree("work/tree", NULL, NULL), LNV_ERR_BUSY);
        LNV_CHECK(files_count(files_in(&f, "work/tree")) == 1 && files_count(files_in(&f, "work/tree/a")) == 1 && files_count(files_in(&f, "work/tree/a/b")) == 1);
        files_release(held);
        LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));      /* the other one lets it be deleted */
        files_release(used);
        LNV_CHECK(ft_make_small(&f, true));
        used = files_use(files_in(&f, "work/tree"));                    /* a program that shows it, for example */
        LNV_CHECK(used != NULL);
        LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));
        LNV_CHECK(!files_exists(files_in(&f, "work/tree")));
        files_release(used);
    }
    /* A folder of a program that keeps its files elsewhere, as OneDrive does, has a mark, but is no link. */
    LNV_CHECK(ft_make_small(&f, true) && files_mark(files_in(&f, "work/tree/s"), true) && files_mark(files_in(&f, "work/tree"), true));
    LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));
    LNV_CHECK(!files_exists(files_in(&f, "work/tree")));
    /* A folder that another program does not let us open is passed over, with everything in it. That is an error, too. */
    LNV_CHECK(ft_make_tree(&f, 40) > 50u);
    {
        const int inside = files_count(files_in(&f, "work/tree/a"));
        void *held = files_hold(files_in(&f, "work/tree/a"));
        LNV_CHECK(held != NULL && inside > 3);
        LNV_CHECK_EQ_INT(lnv_fs_remove_tree("work/tree", NULL, NULL), LNV_ERR_BUSY);
        LNV_CHECK(files_count(files_in(&f, "work/tree")) == 1);
        files_release(held);
        LNV_CHECK(files_count(files_in(&f, "work/tree/a")) == inside && files_has(files_in(&f, "work/tree/a/b/c/doc"), "in the tree"));
        LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));
    }
    /* A name that would lead out of the folder: no file system of this computer has one, but a network drive can say anything. */
    LNV_CHECK(ft_make_tree(&f, 40) > 50u);
    files_faults_reset(0, 0u);
    files_faults.name = L"..\\..\\work_bait\\doc";
    LNV_CHECK_EQ_INT(lnv_fs_remove_tree("work/tree", NULL, NULL), LNV_ERR_INVALID_ARGUMENT);
    files_faults_reset(0, 0u);
    LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));
#else
    /* A folder that may not be written to, and one that may not be looked at. */
    LNV_CHECK(files_set_mode(files_in(&f, "work/tree/a/b"), 0500u) && files_set_mode(files_in(&f, "work/tree/a/b/c"), 0u) &&
              files_set_mode(files_in(&f, "work/tree/empty"), 0u));
    if (files_is_root()) {
        printf("  SKIP: everything is allowed to root\n");
    } else {
        LNV_CHECK_EQ_INT(lnv_fs_remove_tree("work/tree", NULL, NULL), LNV_ERR_ACCESS_DENIED);
        LNV_CHECK(files_count(files_in(&f, "work/tree")) == 1 && files_count(files_in(&f, "work/tree/a")) == 1 && files_count(files_in(&f, "work/tree/a/b")) == 42);
        LNV_CHECK(files_set_mode(files_in(&f, "work/tree/a/b"), 0700u) && files_set_mode(files_in(&f, "work/tree/a/b/c"), 0700u));
        LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));
        /* What is in a folder that may not be deleted itself may still be. */
        LNV_CHECK(ft_make_small(&f, true) && files_put(files_in(&f, "work/tree/doc"), "x") && files_set_mode(files_in(&f, "work/tree"), 0500u));
        files_faults_reset(0, 0u);
        LNV_CHECK_EQ_INT(lnv_fs_remove_tree("work/tree", NULL, NULL), LNV_ERR_ACCESS_DENIED);
        LNV_CHECK(files_count(files_in(&f, "work/tree")) == 2 && files_count(files_in(&f, "work/tree/s")) == 0 && files_faults.calls < 40);
        LNV_CHECK(files_set_mode(files_in(&f, "work/tree"), 0700u));
#  if defined(__linux__)
        /* The folder above only lets one in, and does not show what is there. */
        LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));
        LNV_CHECK(ft_make_tree(&f, 1) > 13u && files_set_mode(files_in(&f, "work"), 0300u));
        files_faults_reset(0, 0u);
        LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));
        LNV_CHECK(files_set_mode(files_in(&f, "work"), 0700u) && files_count(files_in(&f, "work")) == 0 && files_make_dir(files_in(&f, "work/tree")));
#  endif
    }
    LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));
#endif
    LNV_CHECK(files_count(files_in(&f, "work")) == 0 && files_faults.open == 0);
    ft_leave(&f);
}

#if defined(__linux__)
static bool ft_tell_system(const char *path, const char *text)
{
    const int fd = open(path, O_WRONLY | O_CLOEXEC);
    const bool ok = fd >= 0 && write(fd, text, strlen(text)) == (ssize_t)strlen(text);
    if (fd >= 0) (void)close(fd);
    return ok;
}

/* Mounts that only this process sees. For somebody who is not root, together with a view of its own of the users, where it is
 * root; not every system allows that. */
static bool ft_own_mounts(void)
{
    if (unshare(CLONE_NEWNS) != 0) {
        const unsigned user = (unsigned)geteuid(), group = (unsigned)getegid();
        char users[40], groups[40];
        (void)snprintf(users, sizeof(users), "0 %u 1", user);
        (void)snprintf(groups, sizeof(groups), "0 %u 1", group);
        if (unshare(CLONE_NEWUSER | CLONE_NEWNS) != 0 || !ft_tell_system("/proc/self/uid_map", users)) return false;
        if (!ft_tell_system("/proc/self/setgroups", "deny") || !ft_tell_system("/proc/self/gid_map", groups)) return false;
    }
    return mount("none", "/", NULL, MS_REC | MS_PRIVATE, NULL) == 0;
}

/* In a process of its own, whose mounts nobody else sees. 0; 1: something is wrong; 2: no right to do this. */
static int ft_mount_child(const FilesFolder *f)
{
    LnvResult r;
    if (!ft_own_mounts()) return 2;
    if (mount("work_bait", "work/tree/a/bound", NULL, MS_BIND, NULL) != 0 || mount("lnv_test", "work/tree/a/other", "tmpfs", 0u, "size=64k") != 0) return 2;
    if (!files_put(files_in(f, "work/tree/a/other/doc"), "other")) return 1;
    r = lnv_fs_remove_tree("work/tree", NULL, NULL);
    if (r != LNV_ERR_BUSY || !ft_bait_is_whole(f) || !files_has(files_in(f, "work/tree/a/other/doc"), "other")) return 1;
    if (files_count("work/tree") != 1 || files_count("work/tree/a") != 2) return 1;        /* all the rest is gone */
    /* The folder itself is one. */
    return lnv_fs_remove_tree("work/tree/a/bound", NULL, NULL) == LNV_ERR_BUSY && ft_bait_is_whole(f) ? 0 : 1;
}
#endif

/* What is mounted in the folder does not belong to it: not even the contents of another folder of the same volume. */
static void test_mounted(void)
{
#if defined(__linux__)
    FilesFolder f;
    int status = 0;
    pid_t child;
    LNV_REQUIRE(ft_enter(&f, "mount"));
    files_faults_reset(0, 0u);
    LNV_CHECK(ft_make_tree(&f, 1) > 13u && files_make_dir(files_in(&f, "work/tree/a/bound")) && files_make_dir(files_in(&f, "work/tree/a/other")));
    child = fork();
    if (child == 0) _exit(ft_mount_child(&f));
    LNV_REQUIRE(child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status));
    if (WEXITSTATUS(status) == 2) printf("  SKIP: no right to mount something\n");
    else LNV_CHECK_EQ_INT(WEXITSTATUS(status), 0);
    LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));
    ft_leave(&f);
#endif
}

/*
 * The same where the folder above a mount may not be written to: the system says that first (EACCES, EPERM, EROFS), and not that
 * something is mounted there. Everything is on volumes that this process makes for itself, and that go away with it.
 */
#if defined(__linux__)
#define FT_NOBODY 65534

typedef struct FtMount {
    const char *name;
    bool itself;            /* the mounted folder is what is to be deleted, else the one that has it in it */
    bool foreign;           /* the folder above belongs to somebody else */
    unsigned mode;          /* of the folder above; without `foreign` or if there is nobody else: 0555 */
    char kind;              /* 'v': a volume, 'r': likewise, and the folder above is on one that is read-only, 'b': another folder of the same volume */
} FtMount;
static const FtMount ft_mounts[] = {
    {"plain", false, false, 0755u, 'v'}, {"foreign", false, true, 0755u, 'v'}, {"stick", true, true, 0755u, 'v'}, {"sticky", false, true, 01777u, 'v'},
    {"mine", false, false, 0555u, 'v'}, {"read_only", true, false, 0755u, 'r'}, {"bound", false, true, 0755u, 'b'}, {"bound_itself", true, true, 0755u, 'b'}};

static const char *ft_mount_name(const FtMount *m, const char *more)
{
    static char text[16][96];                /* the text is good until the 16th call after this one */
    static unsigned next;
    char *const out = text[next++ % 16u];
    (void)snprintf(out, sizeof(text[0]), "work/tree/%s%s", m->name, more);
    return out;
}

static bool ft_fill_volume(const FtMount *m)
{
    return files_put(ft_mount_name(m, "/in/v/doc"), "on the volume") && files_make_dir(ft_mount_name(m, "/in/v/sub")) && files_set_mode(ft_mount_name(m, "/in/v/sub"), 0777u) &&
           files_set_mode(ft_mount_name(m, "/in/v"), 0777u);
}
static bool ft_volume_is_whole(const FtMount *m)
{
    return files_count(ft_mount_name(m, "/in/v")) == 2 && files_has(ft_mount_name(m, "/in/v/doc"), "on the volume");
}

static bool ft_give_away(const char *folder)
{
    const int fd = open(folder, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    const bool ok = fd >= 0 && fchown(fd, FT_NOBODY, FT_NOBODY) == 0;
    if (fd >= 0) (void)close(fd);
    return ok;
}

static bool ft_make_mount(const FtMount *m, bool root)
{
    const char *const in = ft_mount_name(m, "/in");
    if (!files_make_dir(ft_mount_name(m, "")) || !files_make_dir(in)) return false;
    if (m->kind == 'r' && mount("lnv_test", in, "tmpfs", 0u, "size=64k") != 0) return false;
    if (!files_make_dir(ft_mount_name(m, "/in/v")) || !files_put(ft_mount_name(m, "/doc"), "x")) return false;
    if (m->kind == 'b') {
        if (!files_make_dir(ft_mount_name(m, "_else")) || mount(ft_mount_name(m, "_else"), ft_mount_name(m, "/in/v"), NULL, MS_BIND, NULL) != 0) return false;
    } else if (mount("lnv_test", ft_mount_name(m, "/in/v"), "tmpfs", 0u, "size=64k") != 0) {
        return false;
    }
    if (!ft_fill_volume(m)) return false;
    if (root && (!ft_give_away(ft_mount_name(m, "")) || (!m->foreign && !ft_give_away(in)))) return false;
    if (!files_set_mode(in, m->foreign && !root ? 0555u : m->mode)) return false;
    return m->kind != 'r' || mount(NULL, in, NULL, MS_REMOUNT | MS_BIND | MS_RDONLY, NULL) == 0;
}

/* From now on the permissions count. */
static bool ft_give_up_rights(bool root)
{
    struct __user_cap_header_struct head;
    struct __user_cap_data_struct none[2];
    if (root && (setgroups(0u, NULL) != 0 || setresgid(FT_NOBODY, FT_NOBODY, FT_NOBODY) != 0 || setresuid(FT_NOBODY, FT_NOBODY, FT_NOBODY) != 0)) return false;
    memset(&head, 0, sizeof(head));
    memset(none, 0, sizeof(none));
    head.version = _LINUX_CAPABILITY_VERSION_3;
    return syscall(SYS_capset, &head, none) == 0 && prctl(PR_SET_DUMPABLE, 1L, 0L, 0L, 0L) == 0;    /* the second: to be let into /proc/self */
}

/* In a process of its own. 0; 1: something is wrong; 2: no right to do this. */
static int ft_mounts_child(void)
{
    const bool root = files_is_root();
    int bad = 0, how;
    size_t i;
    if (!ft_own_mounts() || mount("lnv_test", "work/tree", "tmpfs", 0u, "size=1m") != 0 || !files_set_mode("work/tree", 0777u)) return 2;
    for (i = 0u; i < LNV_ARRAY_COUNT(ft_mounts); ++i) {
        if (!ft_make_mount(&ft_mounts[i], root)) {
            printf("  cannot make \"%s\"\n", ft_mounts[i].name);
            return 1;
        }
    }
    if (!ft_give_up_rights(root)) return 1;
    /* 0: as this system does it; 1: without statx; 2: without /proc either, and then another folder of the same volume is not told
     * apart; 3: statx does not know it. */
    for (how = 0; how < 4; ++how) {
        for (i = 0u; i < LNV_ARRAY_COUNT(ft_mounts); ++i) {
            const FtMount *const m = &ft_mounts[i];
            LnvResult r;
            if ((how == 2 && m->kind == 'b') || (m->mode == 01777u && !root)) continue;
            if (m->mode != 01777u && strcmp(m->name, "plain") != 0 && files_make_dir(ft_mount_name(m, "/in/new"))) {
                printf("  \"%s\" can be written to\n", m->name);
                ++bad;
            }
            files_faults_reset(0, 0u);
            files_faults.no_statx = how == 1 || how == 2;
            files_faults.no_proc = how == 2;
            files_faults.silent_statx = how == 3;
            r = lnv_fs_remove_tree(ft_mount_name(m, m->itself ? "/in/v" : ""), NULL, NULL);
            if (r != LNV_ERR_BUSY || !ft_volume_is_whole(m) || files_faults.open != 0 || (!m->itself && files_count(ft_mount_name(m, "")) != 1)) {
                printf("  \"%s\", way %d: %s; on the volume are %d of 2\n", m->name, how, lnv_result_name(r), files_count(ft_mount_name(m, "/in/v")));
                ++bad;
            }
        }
    }
    (void)fflush(stdout);
    return bad != 0;
}
#endif

/* Which volume a folder is on is asked in three ways; where nothing is mounted all of them delete everything. */
static void test_which_mount(void)
{
#if !defined(_WIN32)
    FilesFolder f;
    int how;
    LNV_REQUIRE(ft_enter(&f, "which"));
    for (how = 0; how < 3; ++how) {
        LNV_CHECK(ft_make_tree(&f, 40) > 50u);
        files_faults_reset(0, 0u);
        files_faults.no_statx = how > 0;
        files_faults.no_proc = how > 1;
        LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));
#  if defined(__linux__)
        if (how == 0) printf("  asked %s\n", files_faults.by_statx > 0 ? "statx" : files_faults.by_proc > 0 ? "/proc" : "for the volume only");
        LNV_CHECK(how == 2 ? files_faults.by_statx + files_faults.by_proc == 0 : how == 1 ? files_faults.by_statx == 0 && files_faults.by_proc > 0 : files_faults.by_statx == 0 || files_faults.by_proc == 0);
#  endif
        LNV_CHECK(files_count(files_in(&f, "work")) == 0 && files_faults.open == 0);
    }
#  if defined(__linux__)
    {
        /* What /proc says about the folder above, and about this one. If that is not a number, the volume is compared. */
        static char longer[600] = "pos:\t0\nflags:\t02\nmnt_id:\t31\n";
        static const struct { const char *above, *in; bool same; } texts[] = {
            {"pos:\t0\nflags:\t02\nmnt_id:\t31\nino:\t7\n", "pos:\t0\nflags:\t02\nmnt_id:\t31\nino:\t8\n", true},
            {"mnt_id:\t31\n", "mnt_id:\t41\n", false}, {"mnt_id:\t31\n", "mnt_id:\t32\n", false}, {"mnt_id:\t31\n", "mnt_id:\t310\n", false},
            {"mnt_id:\t31\n", longer, true}, {"mnt_id:\t32\n", longer, false}, {"pos:\t0\n", "mnt_id:\t31\n", true}, {"mnt_id:\t31\n", "pos:\t0\n", true},
            {"mnt_id:\t\n", "mnt_id:\t31\n", true}, {"mnt_id:\t31\n", "mnt_id:\tx\n", true}, {"mnt_id:\t3", "mnt_id:\t31\n", true}, {"", "mnt_id:\t31\n", true}};
        size_t i;
        memset(longer + strlen(longer), 'x', sizeof(longer) - 1u - strlen(longer));
        for (i = 0u; i < LNV_ARRAY_COUNT(texts); ++i) {
            LnvResult r;
            LNV_CHECK(ft_make_small(&f, false));
            files_faults_reset(0, 0u);
            files_faults.no_statx = true;
            files_faults.proc_text[0] = texts[i].above;
            files_faults.proc_text[1] = texts[i].in;
            r = lnv_fs_remove_tree("work/tree", NULL, NULL);
            if (r != (texts[i].same ? LNV_OK : LNV_ERR_BUSY) || files_faults.open != 0 || files_faults.by_proc < 1) {
                lnv_test_failf(__FILE__, __LINE__, "text %d: %s, asked %d times", (int)i, lnv_result_name(r), files_faults.by_proc);
            }
            files_faults_reset(0, 0u);
            if (r != LNV_OK) LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));
        }
    }
#  endif
    /* None of them has an answer: better not. Folders that are empty are deleted without a question. */
    LNV_CHECK(ft_make_small(&f, true) && files_put(files_in(&f, "work/tree/s/doc"), "x"));
    for (how = 1; how <= 4; ++how) {            /* the folder above, this one; then the same for the folder in it */
        files_faults_reset(0, 0u);
        files_faults.no_statx = files_faults.no_proc = true;
        files_faults.fail_name = "fstat";
        files_faults.fail_nth = how;
        files_faults.fail_many = 1;
        files_faults.fail_error = EIO;
        LNV_CHECK_EQ_INT(lnv_fs_remove_tree("work/tree", NULL, NULL), LNV_ERR_BUSY);
        LNV_CHECK(files_has(files_in(&f, "work/tree/s/doc"), "x") && files_count(files_in(&f, "work/tree")) == 1 && files_faults.open == 0);
    }
    files_faults_reset(0, 0u);
    LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));
    ft_leave(&f);
#endif
}

static void test_mounted_read_only(void)
{
#if defined(__linux__)
    FilesFolder f;
    int status = 0;
    pid_t child;
    LNV_REQUIRE(ft_enter(&f, "mounts"));
    files_faults_reset(0, 0u);
    LNV_CHECK(files_make_dir(files_in(&f, "work/tree")) && files_set_mode(f.path, 0755u) && files_set_mode(files_in(&f, "work"), 0755u));   /* for nobody, too */
    (void)fflush(stdout);
    child = fork();
    if (child == 0) _exit(ft_mounts_child());
    LNV_REQUIRE(child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status));
    if (WEXITSTATUS(status) == 2) printf("  SKIP: no right to mount something\n");
    else LNV_CHECK_EQ_INT(WEXITSTATUS(status), 0);
    LNV_CHECK(files_count(files_in(&f, "work/tree")) == 0);     /* it was all on the volumes of the other process */
    LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", NULL, NULL));
    ft_leave(&f);
#endif
}

/* ==== A link takes the place of a folder ============================================== */

/* With calls of its own, because the functions of files_fixture.h keep texts in static memory. */
#if defined(_WIN32)
typedef WCHAR FtChar;
static bool ft_rename(const FtChar *from, const FtChar *to) { return MoveFileExW(from, to, 0u) != FALSE; }
#else
typedef char FtChar;
static bool ft_rename(const FtChar *from, const FtChar *to) { return rename(from, to) == 0; }
#endif

static LnvMutex ft_guard_lock;

static bool ft_move(const FtChar *from, const FtChar *to)
{
    bool ok;
    lnv_mutex_lock(&ft_guard_lock);
    ok = ft_rename(from, to);
    lnv_mutex_unlock(&ft_guard_lock);
    return ok;
}

typedef struct FtSwap {
    LnvMutex lock;                  /* held during one swap there and back, and while the folder is made again */
    LnvAtomicU32 wanted;            /* the other thread waits for it: some mutexes would let it wait for long */
    bool on, stop;
    FtChar place[600], aside[600], link[600];
    uint64_t swaps;
} FtSwap;

static void ft_text(const FilesFolder *f, const char *name, FtChar *out)
{
#if defined(_WIN32)
    int i;
    out[0] = 0;
    (void)MultiByteToWideChar(CP_UTF8, 0, files_in(f, name), -1, out, 600);
    for (i = 0; out[i] != 0; ++i) {
        if (out[i] == L'/') out[i] = L'\\';
    }
#else
    (void)snprintf(out, 600u, "%s", files_in(f, name));
#endif
}

static void ft_swap(void *user)
{
    FtSwap *const s = (FtSwap *)user;
    uint32_t some = 1u, i;
    bool stop = false;
    while (!stop) {
        while (lnv_atomic_load_u32(&s->wanted, LNV_ORDER_ACQUIRE) != 0u) lnv_thread_yield();
        lnv_mutex_lock(&s->lock);
        stop = s->stop;
        if (s->on && ft_move(s->place, s->aside)) {
            if (ft_move(s->link, s->place)) {
                ++s->swaps;
                some = some * 1103515245u + 12345u;
                for (i = some >> 26; i > 0u; --i) lnv_thread_yield();
                (void)ft_move(s->place, s->link);
            }
            (void)ft_move(s->aside, s->place);
        }
        lnv_mutex_unlock(&s->lock);
        lnv_thread_yield();
    }
}

static const char *const ft_places[] = {"work/tree/a", "work/tree/a/b", "work/tree"};
static FtSwap ft_once;
static int ft_once_at;

static void ft_swap_once(int call, const char *name)
{
    LNV_UNUSED(name);
    if (call == ft_once_at && ft_rename(ft_once.place, ft_once.aside) && ft_rename(ft_once.link, ft_once.place)) ++ft_once.swaps;
}

/* A link to the bait takes the place of a folder in front of each system call. */
static void test_swapped_once(void)
{
    FilesFolder f;
    size_t i;
    int not_followed = 0;
    LNV_REQUIRE(ft_enter(&f, "once"));
    ft_text(&f, "work/aside", ft_once.aside);
    ft_text(&f, "work/link", ft_once.link);
    for (i = 0u; i < LNV_ARRAY_COUNT(ft_places); ++i) {
        ft_text(&f, ft_places[i], ft_once.place);
        ft_once.swaps = 0u;
        for (ft_once_at = 1;; ++ft_once_at) {
            bool reached;
            LNV_REQUIRE(ft_make_tree(&f, 1) > 13u && files_junction(files_in(&f, "work_bait"), files_in(&f, "work/link")));
            files_faults_reset(0, 0u);
            files_faults.before = ft_swap_once;
            (void)lnv_fs_remove_tree("work/tree", NULL, NULL);
            reached = files_faults.calls >= ft_once_at;
            not_followed += files_faults.not_followed;
            LNV_CHECK(files_faults.open == 0);
            LNV_REQUIRE(ft_bait_is_whole(&f));
            (void)files_remove(files_in(&f, "work/tree"));
            (void)files_remove(files_in(&f, "work/aside"));
            (void)files_remove(files_in(&f, "work/link"));
            LNV_REQUIRE(files_count(files_in(&f, "work")) == 0);
            if (!reached) break;
        }
        LNV_CHECK(ft_once.swaps > 1u);
    }
#if !defined(_WIN32)
    LNV_CHECK(not_followed >= (int)LNV_ARRAY_COUNT(ft_places));
#endif
    LNV_UNUSED(not_followed);
    files_faults_reset(0, 0u);
    ft_leave(&f);
}

static void ft_swap_lock(FtSwap *s)
{
    lnv_atomic_store_u32(&s->wanted, 1u, LNV_ORDER_RELEASE);
    lnv_mutex_lock(&s->lock);
    lnv_atomic_store_u32(&s->wanted, 0u, LNV_ORDER_RELEASE);
}

/* Another thread puts a link to the bait in the place of a folder and takes it away again, all the time, while the folder is
 * deleted. LNV_TEST_SECONDS: for so long, instead of a moment. */
static void test_swapped(void)
{
    static FtSwap s;
    const char *const text = getenv("LNV_TEST_SECONDS");
    const int64_t ns = text != NULL && atoi(text) > 0 ? (int64_t)atoi(text) * 1000000000 : 600000000;
    const int64_t begin = lnv_time_now_ns();
    uint64_t rounds = 0u, links = 0u, whole = 0u;
    int not_followed = 0;
    FilesFolder f;
    LnvThread *thread = NULL;
    LNV_REQUIRE(ft_enter(&f, "swap"));
    memset(&s, 0, sizeof(s));
    ft_text(&f, "work/aside", s.aside);
    ft_text(&f, "work/link", s.link);
    LNV_REQUIRE(lnv_mutex_init(&s.lock) == LNV_OK && lnv_mutex_init(&ft_guard_lock) == LNV_OK);
    files_guard_lock = &ft_guard_lock;
    LNV_REQUIRE(lnv_thread_create(NULL, ft_swap, &s, "swap", &thread) == LNV_OK);
    while (lnv_time_now_ns() - begin < ns && !lnv_test_current_failed()) {
        LnvResult r;
        ft_swap_lock(&s);
        ft_text(&f, ft_places[rounds % LNV_ARRAY_COUNT(ft_places)], s.place);
        LNV_CHECK(ft_make_tree(&f, 5) > 17u && files_junction(files_in(&f, "work_bait"), files_in(&f, "work/link")));
        s.on = true;
        lnv_mutex_unlock(&s.lock);
        files_faults_reset(0, 0u);
        r = lnv_fs_remove_tree("work/tree", NULL, NULL);
        ft_swap_lock(&s);
        s.on = false;
        LNV_CHECK(files_faults.open == 0 && ft_bait_is_whole(&f));
        whole += r == LNV_OK;
        not_followed += files_faults.not_followed;
        links += !files_exists(files_in(&f, "work/link"));      /* it was in the folder when that was deleted */
        (void)files_remove(files_in(&f, "work/tree"));
        (void)files_remove(files_in(&f, "work/aside"));
        (void)files_remove(files_in(&f, "work/link"));
        LNV_CHECK(files_count(files_in(&f, "work")) == 0);
        ++rounds;
        lnv_mutex_unlock(&s.lock);
    }
    ft_swap_lock(&s);
    s.stop = true;
    lnv_mutex_unlock(&s.lock);
    lnv_thread_join(thread);
    files_guard_lock = NULL;
    lnv_mutex_destroy(&ft_guard_lock);
    lnv_mutex_destroy(&s.lock);
    printf("  %llu rounds, %llu swaps; the link was deleted in %llu, and not followed in %d; %llu left nothing\n", (unsigned long long)rounds,
           (unsigned long long)s.swaps, (unsigned long long)links, not_followed, (unsigned long long)whole);
    LNV_CHECK(rounds > 0u);
    ft_leave(&f);
}

LNV_TEST_SUITE(files_tree) = {
    {"files_tree.guard", test_guard},
    {"files_tree.guard_child", test_guard_child},
    {"files_tree.remove", test_remove},
    {"files_tree.refuses", test_refuses},
    {"files_tree.depth", test_depth},
    {"files_tree.deeper", test_deeper},
    {"files_tree.first_error", test_first_error},
    {"files_tree.cancel", test_cancel},
    {"files_tree.faults", test_tree_faults},
    {"files_tree.steps", test_steps},
#if !defined(_WIN32)
    {"files_tree.passes", test_passes},
#endif
    {"files_tree.others_meanwhile", test_others_meanwhile},
    {"files_tree.cancel_after_error", test_cancel_after_error},
#if !defined(_WIN32)
    {"files_tree.became_file", test_became_file},
#endif
    {"files_tree.others_first", test_others_first},
    {"files_tree.other_names", test_other_names},
#if defined(_WIN32)
    {"files_tree.read_only_folders", test_read_only_folders},
    {"files_tree.file_became_folder", test_file_became_folder},
#endif
    {"files_tree.in_use", test_in_use},
    {"files_tree.mounted", test_mounted},
    {"files_tree.mounted_read_only", test_mounted_read_only},
    {"files_tree.which_mount", test_which_mount},
    {"files_tree.swapped_once", test_swapped_once},
    {"files_tree.swapped", test_swapped},
};
LNV_TEST_SUITE_COUNT(files_tree);
