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

LNV_TEST_SUITE(files_tree) = {
    {"files_tree.guard", test_guard},
    {"files_tree.guard_child", test_guard_child},
};
LNV_TEST_SUITE_COUNT(files_tree);
