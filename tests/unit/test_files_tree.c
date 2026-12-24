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

#include "lunivect/core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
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
    "work_bait/dir", "work_bait",       /* folders */
    "work"                              /* the folder itself: a test does not delete that */
};
#define FT_WAYS ((int)LNV_ARRAY_COUNT(ft_ways))
enum { FT_TO_DOC = 2, FT_TO_NEW, FT_OUTSIDE, FT_NEW = 7, FT_FOLDERS };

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
    static const char wanted[] = "\nfiles_guard: stopped in front of ";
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
    links = files_symlink("../work_bait/doc", files_in(&f, "work/to_doc"), false);
    if (!links) printf("  SKIP: no right to make symbolic links\n");
    for (kind = 0; kind < FILES_GUARD_KINDS; ++kind) {
        for (way = 0; way <= FT_WAYS; ++way) {
            const int wanted = ft_guard_wanted(kind, way);
            int code;
            if ((way == FT_TO_DOC || way == FT_TO_NEW) && !links) continue;
            /* As it was before the first call. A link may have any of these names now. */
            for (i = 0u; i < LNV_ARRAY_COUNT(names); ++i) (void)files_remove(files_in(&f, names[i]));
            LNV_CHECK(!links || (files_symlink("../work_bait/doc", files_in(&f, "work/to_doc"), false) &&
                                 files_symlink("../work_bait/new", files_in(&f, "work/to_new"), false)));
            LNV_REQUIRE(files_put(files_in(&f, "work/doc"), "doc") && files_put(files_in(&f, "work/in/doc"), "in") && files_put(files_in(&f, "work/spare"), "spare"));
            code = ft_run_guard(kind * (FT_WAYS + 1) + way);
            if (wanted == -1 ? code != 0 && code != 1 : code != wanted) {
                lnv_test_failf(__FILE__, __LINE__, "kind %d, \"%s\": %d", kind, way < FT_WAYS ? ft_ways[way] : "nothing allowed", code);
            }
            LNV_REQUIRE(ft_bait_is_whole(&f));
            LNV_CHECK(!files_exists(files_in(&f, "work_new")) && !files_exists(files_in(&f, "work_new_d")) && files_is_link(files_in(&f, "work/away")));
            if (code != FILES_GUARD_EXIT) continue;
            ++stopped;
            LNV_CHECK(files_has(files_in(&f, "work/doc"), "doc") && files_has(files_in(&f, "work/spare"), "spare"));
        }
    }
    LNV_CHECK(stopped > 7 * FILES_GUARD_KINDS);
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

/* A folder "work/tree" with everything that can be in one; how many entries it has, itself included, or 0. */
static uint64_t ft_make_tree(const FilesFolder *f)
{
    uint64_t n = 0u;
    int i;
    char name[64];
    static const char *const folders[] = {"work/tree", "work/tree/empty", "work/tree/a", "work/tree/a/b", "work/tree/a/b/c", "work/tree/\xE5\x9B\xBE"};
    static const char *const files[] = {"work/tree/doc", "work/tree/a/doc", "work/tree/a/b/read_only", "work/tree/a/b/c/doc", "work/tree/\xE5\x9B\xBE/.x"};
    for (i = 0; i < (int)LNV_ARRAY_COUNT(folders); ++i) n += files_make_dir(files_in(f, folders[i]));
    for (i = 0; i < (int)LNV_ARRAY_COUNT(files); ++i) n += files_put(files_in(f, files[i]), "in the tree");
    if (n != LNV_ARRAY_COUNT(folders) + LNV_ARRAY_COUNT(files) || !files_set_read_only(files_in(f, files[2]), true)) return 0u;
    for (i = 0; i < 40; ++i) {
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
    n = ft_make_tree(&f);
    LNV_REQUIRE(n > 50u);
    memset(&p, 0, sizeof(p));
    LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", ft_progress, &p));
    LNV_CHECK(!files_exists(files_in(&f, "work/tree")) && files_count(files_in(&f, "work")) == 0);
    LNV_CHECK(p.calls == n && !p.wrong && files_faults.open == 0);
    LNV_CHECK(ft_bait_is_whole(&f));

    /* An absolute path, '/' at the end, no progress. An empty folder. */
    LNV_CHECK(ft_make_tree(&f) == n);
    LNV_CHECK_OK(lnv_fs_remove_tree(files_in(&f, "work/tree///"), NULL, NULL));
    LNV_CHECK(!files_exists(files_in(&f, "work/tree")));
    LNV_CHECK(files_make_dir(files_in(&f, "work/tree")));
    memset(&p, 0, sizeof(p));
    LNV_CHECK_OK(lnv_fs_remove_tree("work/tree", ft_progress, &p));
    LNV_CHECK(!files_exists(files_in(&f, "work/tree")) && p.calls == 1u && !p.wrong);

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
    LNV_CHECK(ft_make_tree(&f) > 50u);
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

LNV_TEST_SUITE(files_tree) = {
    {"files_tree.guard", test_guard},
    {"files_tree.guard_child", test_guard_child},
    {"files_tree.remove", test_remove},
    {"files_tree.refuses", test_refuses},
    {"files_tree.depth", test_depth},
};
LNV_TEST_SUITE_COUNT(files_tree);
