/*
 * Lunivect Core - tests: making, renaming, deleting and saving files (RFC-0039 sections 4.5, 4.6, 4.8).
 * SPDX-License-Identifier: MIT
 *
 * As test_files.c: each test has a folder of its own among the temporary files, and looks at it with its own system calls.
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
#  include <fcntl.h>
#  include <limits.h>
#  include <sys/stat.h>
#  include <sys/wait.h>
#  include <unistd.h>
#  if defined(__linux__)
#    include <grp.h>
#    include <sys/xattr.h>
#  endif
#endif

#if defined(__APPLE__)
#  define FO_LONG 850u          /* the system takes paths of less than 1024 bytes */
#else
#  define FO_LONG 1000u
#endif

#define T_REPLACE LNV_FS_REPLACE
#define T_FOLLOW LNV_FS_FOLLOW_LINKS

/* ==== What goes wrong while a file is replaced ======================================= */

static const char fo_old[] = "the old text";
static const char fo_new[] = "a new and longer text";

/* What the file is that is saved to. */
typedef enum FoCase {
    FO_NEW,             /* not there */
    FO_FILE,
    FO_LINK,            /* a link to the file, followed */
    FO_LINK_ITSELF,     /* a link to the file, not followed */
    FO_LINK_NOWHERE,    /* a link to a file that is not there, followed */
    FO_READ_ONLY,
    FO_READ,            /* open in another program, which allows it to be deleted */
    FO_LOCKED,          /* open in another program, which does not */
    FO_NO_REPLACE,      /* not there, and nothing may be replaced */
    FO_CASES
} FoCase;

typedef struct FoPlace {
    FilesFolder f;
    FoCase what;
    void *held;
    int names;          /* in the folder, if nothing is left behind */
} FoPlace;

static bool fo_is_there(FoCase what) { return what != FO_NEW && what != FO_LINK_NOWHERE && what != FO_NO_REPLACE; }

static bool fo_begin(FoPlace *p, FoCase what)
{
    bool ok = true;
    p->what = what;
    p->held = NULL;
    p->names = 1;                                       /* the file; with a failure of the first save there is none */
    if (!files_folder_begin(&p->f, "save")) return false;
    if (fo_is_there(what)) ok = files_put(files_in(&p->f, "doc"), fo_old);
    if (what == FO_LINK || what == FO_LINK_ITSELF || what == FO_LINK_NOWHERE) {
        if (!files_symlink("doc", files_in(&p->f, "link"), false)) {
            printf("  SKIP: no right to make symbolic links\n");
            files_folder_end(&p->f);
            return false;
        }
        ++p->names;
    }
#if !defined(_WIN32)
    if (ok && fo_is_there(what)) ok = files_set_mode(files_in(&p->f, "doc"), 0640u);
#endif
    if (ok && what == FO_READ_ONLY) ok = files_set_read_only(files_in(&p->f, "doc"), true);
#if defined(_WIN32)
    if (ok && what == FO_READ) ok = (p->held = files_use(files_in(&p->f, "doc"))) != NULL;
    if (ok && what == FO_LOCKED) ok = (p->held = files_hold(files_in(&p->f, "doc"))) != NULL;
#endif
    LNV_CHECK(ok);
    files_faults_reset(0, 0u);
    return true;
}

static void fo_end(FoPlace *p)
{
#if defined(_WIN32)
    files_release(p->held);
#endif
    (void)files_set_read_only(files_in(&p->f, "doc"), false);
    files_folder_end(&p->f);
}

static void fo_set(int mode)
{
    files_faults.old_ways = mode == 1 || mode == 3;
    files_faults.no_links = mode == 3;
    files_faults.short_writes = mode == 2;
}

static LnvResult fo_save(const FoPlace *p)
{
    const bool link = p->what == FO_LINK || p->what == FO_LINK_ITSELF || p->what == FO_LINK_NOWHERE;
    const LnvFsFlags follow = p->what == FO_LINK || p->what == FO_LINK_NOWHERE ? T_FOLLOW : 0u;
    return faulty_fs_write_all(files_in(&p->f, link ? "link" : "doc"), fo_new, sizeof(fo_new) - 1u,
                               p->what == FO_NO_REPLACE ? 0u : T_REPLACE | follow);
}

/* The one thing that must never happen: the text is neither the old nor the new one. `left`: names that may be left behind;
 * 2 if two calls failed, so that something at a name that was free, which could not be undone, may be there as well. */
static bool fo_is_whole(FoPlace *p, LnvResult r, int left)
{
    const char *const doc = files_in(&p->f, "doc");
    const int names = files_count(p->f.path);
    const int expected = p->names - (r != LNV_OK && !fo_is_there(p->what) ? 1 : 0);
    bool ok = files_faults.open == 0;
#if defined(_WIN32)
    if (p->held != NULL && p->what == FO_LOCKED) {      /* nobody can read it now */
        files_release(p->held);
        p->held = NULL;
    }
#endif
    if (p->what == FO_LINK_ITSELF) {
        ok = ok && files_has(doc, fo_old) && files_has(files_in(&p->f, "link"), r == LNV_OK ? fo_new : fo_old);
        ok = ok && files_is_link(files_in(&p->f, "link")) == (r != LNV_OK);
    } else {
        ok = ok && (r == LNV_OK ? files_has(doc, fo_new) : fo_is_there(p->what) ? files_has(doc, fo_old) : !files_exists(doc) || (left == 2 && (files_has(doc, fo_new) || files_has(doc, ""))));
        if (p->what == FO_LINK || p->what == FO_LINK_NOWHERE) ok = ok && files_is_link(files_in(&p->f, "link"));
    }
    return ok && names >= expected && names <= expected + left;
}

/* Could the temporary file not be deleted? */
static int fo_left(void)
{
    const char *const name = files_faults.failed;
    return name != NULL && (strcmp(name, "delete") == 0 || strcmp(name, "unlink") == 0 || strcmp(name, "rmdir") == 0) ? 1 : 0;
}

/* Each system call fails, alone and together with each later one. */
static void test_save_faults(void)
{
#if defined(_WIN32)
    static const uint32_t errors[] = {ERROR_DISK_FULL, ERROR_ACCESS_DENIED, ERROR_SHARING_VIOLATION, ERROR_INVALID_PARAMETER};
    static const uint32_t broken = ERROR_GEN_FAILURE;
    enum { MODES = 3 };
#else
    static const uint32_t errors[] = {ENOSPC, EACCES, EIO, EINVAL, EINTR};
    static const uint32_t broken = EIO;
    enum { MODES = 4 };
#endif
    FoPlace p;
    int what, mode;
    for (what = 0; what < FO_CASES; ++what) {
#if !defined(_WIN32)
        if (what == FO_READ || what == FO_LOCKED) continue;     /* files are not locked here */
#endif
        for (mode = 0; mode < MODES; ++mode) {
            const bool pairs = mode == 0 || mode == 3;
            LnvResult plain, expected = LNV_OK;
            int calls, at, then;
            size_t k;
            if (!fo_begin(&p, (FoCase)what)) break;
            fo_set(mode);
            plain = fo_save(&p);
            calls = files_faults.calls;
#if defined(_WIN32)
            if (what == FO_READ_ONLY) expected = LNV_ERR_ACCESS_DENIED;
            if (what == FO_LOCKED) expected = files_faults.old_ways ? LNV_ERR_ACCESS_DENIED : LNV_ERR_BUSY;
            if (what == FO_READ && files_faults.old_ways) expected = LNV_ERR_ACCESS_DENIED;     /* only the new way can do it */
            LNV_CHECK_EQ_INT(files_faults.slept, expected != LNV_OK && what != FO_READ_ONLY ? 15 : 0);
#endif
            LNV_CHECK_EQ_INT(plain, expected);
            LNV_CHECK(!files_faults.renamed_unflushed && !files_faults.folder_unflushed && !files_faults.inherited && !files_faults.not_through);
            if (!fo_is_whole(&p, plain, 0)) lnv_test_failf(__FILE__, __LINE__, "case %d, mode %d: %s", what, mode, lnv_result_name(plain));
#if !defined(_WIN32)
            if (fo_is_there(p.what)) LNV_CHECK_EQ_U64(files_mode(files_in(&p.f, "doc")), what == FO_READ_ONLY ? 0444u : 0640u);
#endif
            fo_end(&p);
            if (calls > 14 && what == FO_LOCKED) calls = 14;        /* it waits: the later tries are like the first */
            for (at = 1; at <= calls; ++at) {
                for (k = 0u; k < LNV_ARRAY_COUNT(errors); k += mode == 0 ? 1u : 3u) {
                    LnvResult r;
                    if (!fo_begin(&p, (FoCase)what)) break;
                    files_faults_reset(at, errors[k]);
                    fo_set(mode);
                    r = fo_save(&p);
#if defined(_WIN32)
                    if (r == LNV_ERR_ACCESS_DENIED && (errors[k] == ERROR_SHARING_VIOLATION || what == FO_LOCKED)) r = lnv_os_result_(errors[k]);
#endif
                    if (!fo_is_whole(&p, r, fo_left()) || files_faults.renamed_unflushed || (r != plain && r != lnv_os_result_(errors[k]) && r != LNV_ERR_NOT_FOUND)) {
                        lnv_test_failf(__FILE__, __LINE__, "case %d, mode %d: call %d (%s) failed with %u: %s, %d open", what, mode, at,
                                       files_faults.failed != NULL ? files_faults.failed : "-", (unsigned)errors[k], lnv_result_name(r), files_faults.open);
                    }
                    fo_end(&p);
                }
                for (then = at + 1; pairs && then <= calls + 2; ++then) {
                    LnvResult r;
                    if (!fo_begin(&p, (FoCase)what)) break;
                    files_faults_reset(at, broken);
                    files_faults.then_fail_at = then;
                    files_faults.then_error = broken;
                    fo_set(mode);
                    r = fo_save(&p);
                    if (!fo_is_whole(&p, r, 2)) {
                        lnv_test_failf(__FILE__, __LINE__, "case %d, mode %d: calls %d and %d (%s) failed: %s, %d open", what, mode, at, then,
                                       files_faults.failed != NULL ? files_faults.failed : "-", lnv_result_name(r), files_faults.open);
                    }
                    fo_end(&p);
                }
            }
        }
    }
}

/* ==== A crash while saving =========================================================== */

static int fo_dies_at;

static void fo_die(int call, const char *name)
{
    LNV_UNUSED(name);
    if (call != fo_dies_at) return;
#if defined(_WIN32)
    (void)TerminateProcess(GetCurrentProcess(), 9u);
#else
    _exit(9);
#endif
}

/* Saves in the current folder, and ends without cleaning up in front of that system call. 7: it was not reached. */
static int fo_crash(int call, int what)
{
    files_faults_reset(0, 0u);
    files_faults.short_writes = true;
    files_faults.before = fo_die;
    fo_dies_at = call;
    return faulty_fs_write_all(what == 1 ? "link" : "doc", fo_new, 9u, what == 2 ? 0u : T_REPLACE | T_FOLLOW) == LNV_OK ? 7 : 1;
}

/* Does nothing, unless test_save_crash started this process on Windows: then the current folder is that of the test. */
static void test_crash_child(void)
{
    const char *const number = getenv("LNV_TEST_CHILD");
    const int n = number != NULL ? atoi(number) : 0;
    if (n <= 0) return;
    files_guard_only(".");
    exit(fo_crash(n / 3, n % 3));
}

static int fo_run_crash(int call, int what)
{
#if defined(_WIN32)
    return files_run_child("files_ops.crash_child", call * 3 + what);
#else
    int status = 0;
    const pid_t child = fork();
    if (child == 0) _exit(fo_crash(call, what));
    return child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
}

/* The process ends in front of every system call: the file is the old one or the new one, and it can be saved again. */
static void test_save_crash(void)
{
    FilesFolder f;
    int what, call, code = 0;
    LNV_REQUIRE(files_folder_enter(&f, "crash"));
    for (what = 0; what < 3; ++what) {
        const char *const doc = files_in(&f, "doc");
        bool renamed = false;
        if (what == 1 && !files_symlink("doc", files_in(&f, "link"), false)) {
            printf("  SKIP: no right to make symbolic links\n");
            continue;
        }
        code = 9;
        for (call = 1; code == 9 && call < 40; ++call) {
            bool is_new;
            LNV_CHECK(what == 2 ? !files_exists(doc) || files_remove(doc) : files_put(doc, fo_old));
            code = fo_run_crash(call, what);
            is_new = files_exists(doc) && files_has(doc, "a new and");
            LNV_CHECK(is_new || (what == 2 ? !files_exists(doc) : files_has(doc, fo_old)));
            LNV_CHECK(is_new || !renamed);              /* there is one step that changes it */
            LNV_CHECK(is_new || code == 9);
            renamed = is_new;
            /* What a crash has left is in nobody's way. */
            LNV_CHECK_OK(lnv_fs_write_all(files_in(&f, what == 1 ? "link" : "doc"), "again", 5u, T_REPLACE | T_FOLLOW));
            LNV_CHECK(files_has(doc, "again") && (what != 1 || files_is_link(files_in(&f, "link"))));
        }
        LNV_CHECK_EQ_INT(code, 7);
        LNV_CHECK(call > 8);
    }
    LNV_CHECK(files_folder_leave(&f));
}

/* ==== Making folders ================================================================= */

static bool fo_is_folder(const char *path) { return !files_is_link(path) && files_count(path) >= 0; }

static void test_make_dir(void)
{
    static char text[FILES_PATH_MAX];
    FilesFolder f;
    LNV_REQUIRE(files_folder_enter(&f, "mkdir"));
    LNV_CHECK_OK(lnv_fs_make_dir(files_in(&f, "a"), 0u));
    LNV_CHECK(fo_is_folder(files_in(&f, "a")));
    LNV_CHECK_EQ_INT(lnv_fs_make_dir(files_in(&f, "a"), 0u), LNV_ERR_ALREADY_EXISTS);
    LNV_CHECK_EQ_INT(lnv_fs_make_dir(files_in(&f, "a/"), LNV_FS_PRIVATE), LNV_ERR_ALREADY_EXISTS);
    LNV_CHECK_OK(lnv_fs_make_dir(files_in(&f, "a/"), LNV_FS_PARENTS));
    LNV_CHECK_EQ_INT(lnv_fs_make_dir(files_in(&f, "b/c"), 0u), LNV_ERR_NOT_FOUND);
    LNV_CHECK(!files_exists(files_in(&f, "b")));
    LNV_CHECK_OK(lnv_fs_make_dir(files_in(&f, "b/c/\xE5\x9B\xBE/d//"), LNV_FS_PARENTS));
    LNV_CHECK(fo_is_folder(files_in(&f, "b/c/\xE5\x9B\xBE/d")) && files_count(f.path) == 2 && files_count(files_in(&f, "b")) == 1);
    LNV_CHECK_OK(lnv_fs_make_dir(files_in(&f, "b/c/\xE5\x9B\xBE/e"), LNV_FS_PARENTS));
    LNV_CHECK_EQ_INT(files_count(files_in(&f, "b/c/\xE5\x9B\xBE")), 2);

    /* Something is in the way. */
    LNV_CHECK(files_put(files_in(&f, "file"), "x"));
    LNV_CHECK_EQ_INT(lnv_fs_make_dir(files_in(&f, "file"), 0u), LNV_ERR_ALREADY_EXISTS);
    LNV_CHECK_EQ_INT(lnv_fs_make_dir(files_in(&f, "file"), LNV_FS_PARENTS), LNV_ERR_ALREADY_EXISTS);
    LNV_CHECK_EQ_INT(lnv_fs_make_dir(files_in(&f, "file/a"), 0u), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(lnv_fs_make_dir(files_in(&f, "file/a/b"), LNV_FS_PARENTS), LNV_ERR_ALREADY_EXISTS);
    LNV_CHECK(files_has(files_in(&f, "file"), "x"));

    /* A link to a folder is as good as a folder, if it leads somewhere. */
    LNV_CHECK(files_junction(files_in(&f, "a"), files_in(&f, "to_a")));
    LNV_CHECK_EQ_INT(lnv_fs_make_dir(files_in(&f, "to_a"), 0u), LNV_ERR_ALREADY_EXISTS);
    LNV_CHECK_OK(lnv_fs_make_dir(files_in(&f, "to_a"), LNV_FS_PARENTS));
    LNV_CHECK_OK(lnv_fs_make_dir(files_in(&f, "to_a/x/y"), LNV_FS_PARENTS));
    LNV_CHECK(fo_is_folder(files_in(&f, "a/x/y")));
    LNV_CHECK(files_make_dir(files_in(&f, "gone")) && files_junction(files_in(&f, "gone"), files_in(&f, "to_gone")) && files_remove(files_in(&f, "gone")));
    LNV_CHECK_EQ_INT(lnv_fs_make_dir(files_in(&f, "to_gone"), LNV_FS_PARENTS), LNV_ERR_ALREADY_EXISTS);
    LNV_CHECK(!files_exists(files_in(&f, "gone")));

    /* Long, and the whole way at once. */
    LNV_CHECK(files_make_long(files_in(&f, "a"), FO_LONG, text, sizeof(text)));
    memcpy(text + strlen(f.path) + 1u, "c", 1u);
    LNV_CHECK_OK(lnv_fs_make_dir(text, LNV_FS_PARENTS));
    LNV_CHECK(fo_is_folder(text));

    LNV_CHECK_OK(lnv_fs_make_dir(".", LNV_FS_PARENTS));
    LNV_CHECK_EQ_INT(lnv_fs_make_dir(".", 0u), LNV_ERR_ALREADY_EXISTS);
    /* Not even the first folder can be made, and there is no name above it. */
#if defined(_WIN32)
    files_faults_reset(2, ERROR_PATH_NOT_FOUND);
#else
    files_faults_reset(2, ENOENT);
#endif
    LNV_CHECK_EQ_INT(faulty_fs_make_dir("here/there", LNV_FS_PARENTS), LNV_ERR_NOT_FOUND);
    files_faults_reset(0, 0u);
    LNV_CHECK_OK(lnv_fs_make_dir("here/there", LNV_FS_PARENTS));
    LNV_CHECK(fo_is_folder(files_in(&f, "here/there")));
    LNV_CHECK_EQ_INT(lnv_fs_make_dir(NULL, 0u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_fs_make_dir("", LNV_FS_PARENTS), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_fs_make_dir("\xFF", LNV_FS_PARENTS), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_fs_make_dir(files_in(&f, "z"), LNV_FS_REPLACE), LNV_ERR_INVALID_ARGUMENT);
    memset(text, 'a', 5000u);
    text[5000] = '\0';
    LNV_CHECK_EQ_INT(lnv_fs_make_dir(text, LNV_FS_PARENTS), LNV_ERR_LIMIT_EXCEEDED);
#if defined(_WIN32)
    LNV_CHECK_EQ_INT(lnv_fs_make_dir(files_in(&f, "n/NUL"), LNV_FS_PARENTS), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_fs_make_dir(files_in(&f, "n/COM1.x/a"), LNV_FS_PARENTS), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_fs_make_dir(files_in(&f, "n/a."), LNV_FS_PARENTS), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_fs_make_dir(files_in(&f, "a "), 0u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_fs_make_dir(files_in(&f, "a:b"), 0u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_fs_make_dir(files_in(&f, "a?b"), 0u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(!files_exists(files_in(&f, "n")));
#else
    LNV_CHECK_OK(lnv_fs_make_dir(files_in(&f, "NUL"), 0u));
    LNV_CHECK_OK(lnv_fs_make_dir(files_in(&f, "a."), 0u));
    LNV_CHECK_OK(lnv_fs_make_dir(files_in(&f, "p/q"), LNV_FS_PARENTS | LNV_FS_PRIVATE));
    LNV_CHECK_EQ_U64(files_mode(files_in(&f, "p")), 0700u);
    LNV_CHECK_EQ_U64(files_mode(files_in(&f, "p/q")), 0700u);
    {
        const mode_t mask = umask(022);
        LNV_CHECK_OK(lnv_fs_make_dir(files_in(&f, "open/q"), LNV_FS_PARENTS));
        (void)umask(mask);
        LNV_CHECK_EQ_U64(files_mode(files_in(&f, "open")), 0755u);
        LNV_CHECK_EQ_U64(files_mode(files_in(&f, "open/q")), 0755u);
    }
    if (!files_is_root()) {
        LNV_CHECK(files_set_mode(files_in(&f, "p"), 0500u));
        LNV_CHECK_EQ_INT(lnv_fs_make_dir(files_in(&f, "p/r"), LNV_FS_PARENTS), LNV_ERR_ACCESS_DENIED);
        LNV_CHECK_OK(lnv_fs_make_dir(files_in(&f, "p/q"), LNV_FS_PARENTS));
        LNV_CHECK(files_set_mode(files_in(&f, "p"), 0700u));
    }
#endif
    LNV_CHECK(files_folder_leave(&f));
}

#if defined(_WIN32)
/* [KI-1209] Windows: lnv_fs_make_dir(..., LNV_FS_PARENTS) collapses b/.. lexically before walking
 * up so eliminated segments (including reserved/trailing-dot names) are never created or rejected. */
static void test_make_dir_dotdot(void)
{
    FilesFolder f;
    LNV_REQUIRE(files_folder_enter(&f, "mkdd"));

    LNV_CHECK_OK(lnv_fs_make_dir(files_in(&f, "x/y/b/../c"), LNV_FS_PARENTS));
    LNV_CHECK(fo_is_folder(files_in(&f, "x/y/c")) && !files_exists(files_in(&f, "x/y/b")));

    LNV_CHECK_OK(lnv_fs_make_dir("rx/ry/rb/../rc", LNV_FS_PARENTS));
    LNV_CHECK(fo_is_folder(files_in(&f, "rx/ry/rc")) && !files_exists(files_in(&f, "rx/ry/rb")));

    LNV_CHECK_OK(lnv_fs_make_dir(files_in(&f, "p/q/NUL/../c"), LNV_FS_PARENTS));
    LNV_CHECK(fo_is_folder(files_in(&f, "p/q/c")) && !files_exists(files_in(&f, "p/q/NUL")));

    LNV_CHECK_OK(lnv_fs_make_dir(files_in(&f, "r/s/bad./../c"), LNV_FS_PARENTS));
    LNV_CHECK(fo_is_folder(files_in(&f, "r/s/c")) && !files_exists(files_in(&f, "r/s/bad.")));

    LNV_CHECK_OK(lnv_fs_make_dir(files_in(&f, "u/v/gone/.."), LNV_FS_PARENTS));
    LNV_CHECK(fo_is_folder(files_in(&f, "u/v")) && !files_exists(files_in(&f, "u/v/gone")));

    LNV_CHECK_OK(lnv_fs_make_dir("none/..", LNV_FS_PARENTS));
    LNV_CHECK(!files_exists(files_in(&f, "none")));

    LNV_CHECK(files_folder_leave(&f));
}
#endif

/* ==== Renaming ======================================================================= */

#if defined(_WIN32)
#  define FO_INTO_DEEPER LNV_ERR_ACCESS_DENIED
#else
#  define FO_INTO_DEEPER LNV_ERR_INVALID_ARGUMENT
#endif

typedef LnvResult (*FoRename)(const char *from, const char *to, LnvFsFlags flags);

/* The simulator of iOS has the disk of the Mac, for which "a" and "A" are one name, and tells its programs that they are two, as on an
 * iPhone. So a name in other letters is not there, and cannot be made either. Only the system's own rename gets past that. */
static bool fo_letters_lie_(FilesFolder *f)
{
#if defined(LNV_PLATFORM_IOS)
    if (files_exists(files_in(f, "EMPTY"))) return false;       /* `empty` is there */
    if (!files_make_dir(files_in(f, "EMPTY"))) return true;
    LNV_CHECK(files_remove(files_in(f, "EMPTY")));
    return false;
#else
    LNV_UNUSED(f);
    return false;
#endif
}

static LnvResult fo_other_letters_(FoRename rename_it, FilesFolder *f, const char *from, const char *to, LnvFsFlags flags)
{
    if (rename_it != lnv_fs_rename && fo_letters_lie_(f)) {
        const LnvResult r = rename_it(files_in(f, from), files_in(f, "between"), 0u);
        return r != LNV_OK ? r : rename_it(files_in(f, "between"), files_in(f, to), flags);
    }
    return rename_it(files_in(f, from), files_in(f, to), flags);
}

static void fo_rename(FoRename rename_it)
{
    static char text[FILES_PATH_MAX], other[FILES_PATH_MAX + 8];
    FilesFolder f;
    int i;
    LNV_REQUIRE(files_folder_enter(&f, "rename"));
    LNV_CHECK(files_put(files_in(&f, "a"), "a") && files_put(files_in(&f, "b"), "b") && files_make_dir(files_in(&f, "dir")) &&
              files_make_dir(files_in(&f, "empty")) && files_put(files_in(&f, "dir/x"), "x"));

    /* Nothing is replaced without being asked. */
    LNV_CHECK_EQ_INT(rename_it(files_in(&f, "a"), files_in(&f, "b"), 0u), LNV_ERR_ALREADY_EXISTS);
    LNV_CHECK_EQ_INT(rename_it(files_in(&f, "a"), files_in(&f, "empty"), 0u), LNV_ERR_ALREADY_EXISTS);
    LNV_CHECK(files_has(files_in(&f, "a"), "a") && files_has(files_in(&f, "b"), "b"));
    /* A folder is never replaced, and never replaces. */
    for (i = 0; i < 2; ++i) {
        const LnvFsFlags flags = i == 0 ? 0u : T_REPLACE;
        LNV_CHECK_EQ_INT(rename_it(files_in(&f, "a"), files_in(&f, "empty"), flags), LNV_ERR_ALREADY_EXISTS);
        LNV_CHECK_EQ_INT(rename_it(files_in(&f, "a"), files_in(&f, "dir"), flags), LNV_ERR_ALREADY_EXISTS);
        LNV_CHECK_EQ_INT(rename_it(files_in(&f, "dir/x"), files_in(&f, "dir"), flags), LNV_ERR_ALREADY_EXISTS);
        LNV_CHECK_EQ_INT(rename_it(files_in(&f, "dir"), files_in(&f, "empty"), flags), LNV_ERR_ALREADY_EXISTS);
        LNV_CHECK_EQ_INT(rename_it(files_in(&f, "dir"), files_in(&f, "a"), flags), LNV_ERR_ALREADY_EXISTS);
        LNV_CHECK_EQ_INT(rename_it(files_in(&f, "dir"), files_in(&f, "dir/y"), flags), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(rename_it(files_in(&f, "none"), files_in(&f, "c"), flags), LNV_ERR_NOT_FOUND);
        LNV_CHECK_EQ_INT(rename_it(files_in(&f, "a"), files_in(&f, "none/c"), flags), LNV_ERR_NOT_FOUND);
        LNV_CHECK_EQ_INT(rename_it(files_in(&f, "a"), files_in(&f, "b/c"), flags), LNV_ERR_NOT_FOUND);
        LNV_CHECK_EQ_INT(rename_it(files_in(&f, "dir"), files_in(&f, "b/c"), flags), LNV_ERR_NOT_FOUND);
        LNV_CHECK_EQ_INT(rename_it(files_in(&f, "a/c"), files_in(&f, "c"), flags), LNV_ERR_NOT_FOUND);
        LNV_CHECK_OK(rename_it(files_in(&f, "a"), files_in(&f, "a"), flags));
        LNV_CHECK_OK(rename_it(files_in(&f, "dir"), files_in(&f, "dir"), flags));
        LNV_CHECK(files_make_dir(files_in(&f, "dir/y")));
        LNV_CHECK_EQ_INT(rename_it(files_in(&f, "dir"), files_in(&f, "dir/y/z"), flags), FO_INTO_DEEPER);
#if defined(__linux__)
        /* The guard of files_faults.h does not let a name like this through. */
        if (rename_it == lnv_fs_rename) LNV_CHECK_EQ_INT(rename_it(files_in(&f, "dir/y/."), files_in(&f, "none"), flags), LNV_ERR_BUSY);
#endif
        LNV_CHECK(files_remove(files_in(&f, "dir/y")));
    }
    LNV_CHECK(files_has(files_in(&f, "a"), "a") && files_has(files_in(&f, "b"), "b") && files_has(files_in(&f, "dir/x"), "x"));
    LNV_CHECK_EQ_INT(files_count(f.path), 4);

    LNV_CHECK_OK(rename_it(files_in(&f, "a"), files_in(&f, "\xE5\x9B\xBE 1.txt"), 0u));
    LNV_CHECK(!files_exists(files_in(&f, "a")) && files_has(files_in(&f, "\xE5\x9B\xBE 1.txt"), "a"));
    LNV_CHECK_OK(rename_it(files_in(&f, "\xE5\x9B\xBE 1.txt"), files_in(&f, "b"), T_REPLACE));
    LNV_CHECK(!files_exists(files_in(&f, "\xE5\x9B\xBE 1.txt")) && files_has(files_in(&f, "b"), "a"));
    LNV_CHECK_OK(rename_it(files_in(&f, "dir/"), files_in(&f, "empty/dir2/"), 0u));
    LNV_CHECK(!files_exists(files_in(&f, "dir")) && files_has(files_in(&f, "empty/dir2/x"), "x"));
    LNV_CHECK_OK(rename_it(files_in(&f, "empty/dir2"), files_in(&f, "dir"), T_REPLACE));

    /* Only the case. */
    LNV_CHECK_OK(fo_other_letters_(rename_it, &f, "dir", "DIR", 0u));
    LNV_CHECK_OK(fo_other_letters_(rename_it, &f, "b", "B", 0u));
    LNV_CHECK_OK(fo_other_letters_(rename_it, &f, "B", "b", T_REPLACE));
    LNV_CHECK(files_has(files_in(&f, "DIR/x"), "x") && files_has(files_in(&f, "b"), "a") && files_count(f.path) == 3);

    /* Two names of one file: nothing can be lost, so the system may leave both and say that all is well. */
    if (files_can_hard_link(f.path)) {
        LNV_CHECK(files_hard_link(files_in(&f, "b"), files_in(&f, "b2")));
#if defined(_WIN32)
        LNV_CHECK_OK(rename_it(files_in(&f, "b"), files_in(&f, "b2"), 0u));
#else
        LNV_CHECK_EQ_INT(rename_it(files_in(&f, "b"), files_in(&f, "b2"), 0u), LNV_ERR_ALREADY_EXISTS);
        /* Same basename in different folders (KI-2106 #2): hard links in two directories are still two entries. */
        LNV_CHECK(files_hard_link(files_in(&f, "b"), files_in(&f, "DIR/b")));
        LNV_CHECK_EQ_INT(rename_it(files_in(&f, "b"), files_in(&f, "DIR/b"), 0u), LNV_ERR_ALREADY_EXISTS);
        LNV_CHECK(files_has(files_in(&f, "b"), "a") && files_has(files_in(&f, "DIR/b"), "a") && files_remove(files_in(&f, "DIR/b")));
#endif
        LNV_CHECK(files_has(files_in(&f, "b2"), "a") && files_has(files_in(&f, "b"), "a") && files_remove(files_in(&f, "b2")));
    }

    /* Links are renamed and replaced themselves. */
    if (files_symlink("b", files_in(&f, "link"), false)) {
        LNV_CHECK_OK(rename_it(files_in(&f, "link"), files_in(&f, "link2"), 0u));
        LNV_CHECK(files_is_link(files_in(&f, "link2")) && !files_exists(files_in(&f, "link")) && files_has(files_in(&f, "link2"), "a"));
        LNV_CHECK(files_put(files_in(&f, "c"), "c"));
        LNV_CHECK_EQ_INT(rename_it(files_in(&f, "c"), files_in(&f, "link2"), 0u), LNV_ERR_ALREADY_EXISTS);
        LNV_CHECK_OK(rename_it(files_in(&f, "c"), files_in(&f, "link2"), T_REPLACE));
        LNV_CHECK(!files_is_link(files_in(&f, "link2")) && files_has(files_in(&f, "link2"), "c") && files_has(files_in(&f, "b"), "a"));
        /* One that leads nowhere is there, too. */
        LNV_CHECK(files_symlink("none", files_in(&f, "link"), false));
        LNV_CHECK_EQ_INT(rename_it(files_in(&f, "link2"), files_in(&f, "link"), 0u), LNV_ERR_ALREADY_EXISTS);
        LNV_CHECK_OK(rename_it(files_in(&f, "link"), files_in(&f, "link2"), T_REPLACE));
        LNV_CHECK(files_is_link(files_in(&f, "link2")) && files_remove(files_in(&f, "link2")));
    } else {
        printf("  SKIP: no right to make symbolic links\n");
    }
    LNV_CHECK(files_junction(files_in(&f, "DIR"), files_in(&f, "j")));
    LNV_CHECK_OK(rename_it(files_in(&f, "j"), files_in(&f, "j2"), 0u));
    LNV_CHECK(files_is_link(files_in(&f, "j2")) && files_has(files_in(&f, "j2/x"), "x"));
    LNV_CHECK_EQ_INT(rename_it(files_in(&f, "b"), files_in(&f, "j2"), 0u), LNV_ERR_ALREADY_EXISTS);
    LNV_CHECK_OK(rename_it(files_in(&f, "b"), files_in(&f, "j2/b"), 0u));
    LNV_CHECK_OK(rename_it(files_in(&f, "j2/b"), files_in(&f, "b"), 0u));
#if defined(_WIN32)
    if (files_faults.old_ways) {        /* the old way takes a junction for a folder */
        LNV_CHECK_EQ_INT(rename_it(files_in(&f, "b"), files_in(&f, "j2"), T_REPLACE), LNV_ERR_ALREADY_EXISTS);
        LNV_CHECK(files_is_link(files_in(&f, "j2")) && files_remove(files_in(&f, "j2")));
    }
#endif
    LNV_CHECK_OK(rename_it(files_in(&f, "b"), files_in(&f, "j2"), T_REPLACE));
    LNV_CHECK(files_has(files_in(&f, "j2"), "a") && files_has(files_in(&f, "DIR/x"), "x"));

    /* A link to a folder is a link: it replaces files and other links, and what it leads to stays as it is. */
    for (i = 0; i < 12; ++i) {
        static const char *const targets[] = {"c", "to_c", "to_dir", "j3", "none", "empty"};
        const char *const target = targets[i / 2];
        const char *const link = i % 2 == 0 ? "j" : "sym";
        LnvResult r;
        LNV_CHECK(files_put(files_in(&f, "c"), "c") && files_junction(files_in(&f, "DIR"), files_in(&f, "j3")));
        if (!files_symlink("c", files_in(&f, "to_c"), false) || !files_symlink("DIR", files_in(&f, "to_dir"), true)) {
            LNV_CHECK(files_remove(files_in(&f, "j3")));
            break;
        }
        LNV_CHECK(i % 2 == 0 ? files_junction(files_in(&f, "DIR"), files_in(&f, "j")) : files_symlink("DIR", files_in(&f, "sym"), true));
        r = rename_it(files_in(&f, link), files_in(&f, target), T_REPLACE);
        if (strcmp(target, "empty") == 0) {
            LNV_CHECK_EQ_INT(r, LNV_ERR_ALREADY_EXISTS);
            LNV_CHECK(files_count(files_in(&f, "empty")) == 0);
#if defined(_WIN32)
        } else if (files_faults.old_ways && strcmp(target, "none") != 0) {
            LNV_CHECK(r == LNV_OK || r == LNV_ERR_ALREADY_EXISTS || r == LNV_ERR_ACCESS_DENIED);      /* the old way can do some of it: all or nothing */
#endif
        } else {
            LNV_CHECK_OK(r);
        }
        if (r == LNV_OK) LNV_CHECK(!files_exists(files_in(&f, link)) && files_is_link(files_in(&f, target)) && files_has(files_in(&f, "j3/x"), "x"));
        else LNV_CHECK(files_is_link(files_in(&f, link)) && files_exists(files_in(&f, target)));
        if (r == LNV_OK && i >= 2) LNV_CHECK(files_has(files_in(&f, "c"), "c"));
        LNV_CHECK(files_has(files_in(&f, "DIR/x"), "x") && files_count(files_in(&f, "DIR")) == 1);
        (void)files_remove(files_in(&f, link));
        (void)files_remove(files_in(&f, "to_c"));
        (void)files_remove(files_in(&f, "to_dir"));
        (void)files_remove(files_in(&f, "j3"));
        (void)files_remove(files_in(&f, "none"));
        (void)files_remove(files_in(&f, "c"));
    }

#if defined(_WIN32)
    /* A folder with a mark that is no link (cloud drives have such) is a folder. */
    LNV_CHECK(files_make_dir(files_in(&f, "marked")) && files_put(files_in(&f, "marked/x"), "y") && files_put(files_in(&f, "c"), "c"));
    if (files_mark(files_in(&f, "marked"), true)) {
        LNV_CHECK_EQ_INT(rename_it(files_in(&f, "marked"), files_in(&f, "c"), T_REPLACE), LNV_ERR_ALREADY_EXISTS);
        LNV_CHECK(files_has(files_in(&f, "c"), "c") && files_mark(files_in(&f, "marked"), false) && files_has(files_in(&f, "marked/x"), "y"));
    }
    LNV_CHECK(files_remove(files_in(&f, "marked")) && files_remove(files_in(&f, "c")));
#endif

    /* Long. */
    LNV_CHECK(files_make_long(files_in(&f, "DIR"), 600u, text, sizeof(text) - 10u));
    (void)snprintf(other, sizeof(other), "%s/new", text);
    LNV_CHECK_OK(rename_it(files_in(&f, "j2"), other, 0u));
    LNV_CHECK(files_has(other, "a"));
    LNV_CHECK(files_put(files_in(&f, "c"), "c"));
    LNV_CHECK_OK(rename_it(files_in(&f, "c"), other, T_REPLACE));
    LNV_CHECK(files_has(other, "c"));
    LNV_CHECK_OK(rename_it(other, files_in(&f, "c"), T_REPLACE));

    LNV_CHECK_EQ_INT(rename_it(NULL, files_in(&f, "d"), 0u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(rename_it(files_in(&f, "c"), NULL, 0u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(rename_it(files_in(&f, "c"), files_in(&f, "d"), T_FOLLOW), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(rename_it(files_in(&f, "c"), "", 0u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(files_has(files_in(&f, "c"), "c"));
#if defined(_WIN32)
    {
        static const char *const bad[] = {"NUL", "con.txt", "d.", "d ", "d:e", "d?", "com1"};
        void *h;
        for (i = 0; i < (int)LNV_ARRAY_COUNT(bad); ++i) {
            LNV_CHECK_EQ_INT(rename_it(files_in(&f, "c"), files_in(&f, bad[i]), 0u), LNV_ERR_INVALID_ARGUMENT);
            LNV_CHECK_EQ_INT(rename_it(files_in(&f, "c"), files_in(&f, bad[i]), T_REPLACE), LNV_ERR_INVALID_ARGUMENT);
        }
        /* But one that somebody has made can get a better name. */
        LNV_CHECK(files_put(files_in(&f, "nul"), "n") && files_put(files_in(&f, "e."), "e"));
        LNV_CHECK_OK(rename_it(files_in(&f, "nul"), files_in(&f, "n"), 0u));
        LNV_CHECK_OK(rename_it(files_in(&f, "e."), files_in(&f, "n"), T_REPLACE));
        LNV_CHECK(files_has(files_in(&f, "n"), "e"));

        /* In use. */
        LNV_CHECK((h = files_hold(files_in(&f, "n"))) != NULL);
        LNV_CHECK_EQ_INT(rename_it(files_in(&f, "n"), files_in(&f, "m"), 0u), LNV_ERR_BUSY);
        LNV_CHECK_EQ_INT(rename_it(files_in(&f, "n"), files_in(&f, "m"), T_REPLACE), LNV_ERR_BUSY);
        LNV_CHECK(rename_it(files_in(&f, "c"), files_in(&f, "n"), T_REPLACE) == (files_faults.old_ways ? LNV_ERR_ACCESS_DENIED : LNV_ERR_BUSY));
        LNV_CHECK_EQ_INT(rename_it(files_in(&f, "c"), files_in(&f, "n"), 0u), LNV_ERR_ALREADY_EXISTS);
        files_release(h);
        LNV_CHECK(files_has(files_in(&f, "n"), "e") && files_has(files_in(&f, "c"), "c"));
        LNV_CHECK((h = files_use(files_in(&f, "n"))) != NULL);
        LNV_CHECK(rename_it(files_in(&f, "c"), files_in(&f, "n"), T_REPLACE) == (files_faults.old_ways ? LNV_ERR_ACCESS_DENIED : LNV_OK));
        LNV_CHECK(files_faults.old_ways || files_has(files_in(&f, "n"), "c"));
        files_release(h);
        LNV_CHECK((h = files_use(files_in(&f, "DIR/x"))) != NULL);
        LNV_CHECK_EQ_INT(rename_it(files_in(&f, "DIR"), files_in(&f, "dir3"), 0u), LNV_ERR_ACCESS_DENIED);
        files_release(h);

        LNV_CHECK(files_put(files_in(&f, "r"), "r") && files_set_read_only(files_in(&f, "r"), true) && files_put(files_in(&f, "c"), "c"));
        LNV_CHECK_EQ_INT(rename_it(files_in(&f, "c"), files_in(&f, "r"), T_REPLACE), LNV_ERR_ACCESS_DENIED);
        LNV_CHECK_OK(rename_it(files_in(&f, "r"), files_in(&f, "c"), T_REPLACE));
        LNV_CHECK(files_has(files_in(&f, "c"), "r") && files_set_read_only(files_in(&f, "c"), false));
    }
#else
#  if defined(__linux__)
    /* A long name next to a long path. */
    LNV_CHECK(files_make_dir(files_in(&f, "long")) && files_make_long(files_in(&f, "long"), 3930u, text, sizeof(text) - 10u));
    (void)snprintf(other, sizeof(other), "%s/b", text);
    (void)snprintf(text, sizeof(text), "%s", files_in(&f, "n"));
    memset(text + strlen(text), 'n', 249u);
    text[strlen(files_in(&f, "n")) + 249u] = '\0';
    LNV_CHECK(files_put(other, "b") && files_put(text, "n"));
    LNV_CHECK_EQ_INT(rename_it(text, other, 0u), LNV_ERR_ALREADY_EXISTS);
    LNV_CHECK(files_has(other, "b") && files_has(text, "n") && files_remove(text) && files_remove(other));
    /* Up to the longest path that the system takes: there is no room for a temporary name next to it. */
    {
        static const size_t lengths[] = {4040u, 4058u, 4059u, 4060u, 4081u, 4085u, 4090u, 4095u};
        size_t k;
        *strrchr(other, '/') = '\0';
        for (k = 0u; k < 2u * LNV_ARRAY_COUNT(lengths); ++k) {
            const size_t folder = strlen(other), length = lengths[k / 2u];
            memcpy(text, other, folder);
            memset(text + folder, 'y', length - folder);
            text[folder] = '/';
            text[length] = '\0';
            LNV_CHECK(length - folder < 250u && files_put(files_in(&f, "short"), "s"));
            LNV_CHECK_OK(rename_it(files_in(&f, "short"), text, 0u));
            LNV_CHECK(files_has(text, "s") && !files_exists(files_in(&f, "short")) && files_count(other) == 1);
            LNV_CHECK(k % 2u == 0u || files_put(files_in(&f, "short"), "there"));
            LNV_CHECK_EQ_INT(rename_it(text, files_in(&f, "short"), 0u), k % 2u == 0u ? LNV_OK : LNV_ERR_ALREADY_EXISTS);
            LNV_CHECK(files_has(files_in(&f, "short"), k % 2u == 0u ? "s" : "there") && files_exists(text) == (k % 2u != 0u));
            LNV_CHECK(files_remove(files_in(&f, "short")) && (k % 2u == 0u || files_remove(text)) && files_count(other) == 0);
        }
        text[4095] = 'y';
        text[4096] = '\0';
        LNV_CHECK(files_put(files_in(&f, "short"), "s"));
        LNV_CHECK_EQ_INT(rename_it(files_in(&f, "short"), text, 0u), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK(files_has(files_in(&f, "short"), "s") && files_count(other) == 0);
    }
#  endif
    if (!files_is_root()) {
        LNV_CHECK(files_make_dir(files_in(&f, "p")) && files_set_mode(files_in(&f, "p"), 0500u));
        LNV_CHECK_EQ_INT(rename_it(files_in(&f, "c"), files_in(&f, "p/c"), 0u), LNV_ERR_ACCESS_DENIED);
        LNV_CHECK_EQ_INT(rename_it(files_in(&f, "c"), files_in(&f, "p/c"), T_REPLACE), LNV_ERR_ACCESS_DENIED);
        LNV_CHECK(files_set_mode(files_in(&f, "p"), 0700u) && files_has(files_in(&f, "c"), "c"));
    }
#endif
    LNV_CHECK(files_folder_leave(&f));
}

static void test_rename(void)
{
    files_faults_reset(0, 0u);
    fo_rename(lnv_fs_rename);
}

/* `to` is the name that the file has already, only written in another way. There is nothing to do, also if it has more names. */
static void test_rename_same_name(void)
{
    FilesFolder f;
    int mode, what;
    LNV_REQUIRE(files_folder_begin(&f, "same"));
    LNV_CHECK(files_junction(f.path, files_in(&f, "here")));
    for (mode = 0; mode < 2; ++mode) {
        for (what = 0; what < 3; ++what) {      /* one name, two names, a folder */
            const int before = what == 1 ? 3 : 2;
            LnvFsFlags flags;
            if (what == 1 && !files_can_hard_link(f.path)) continue;
            LNV_CHECK(what == 2 ? files_make_dir(files_in(&f, "b")) : files_put(files_in(&f, "b"), "b"));
            if (what == 1) LNV_CHECK(files_hard_link(files_in(&f, "b"), files_in(&f, "c")));
            files_faults_reset(0, 0u);
            files_faults.old_ways = mode == 1;
            for (flags = 0u;; flags = LNV_FS_REPLACE) {
                LnvResult r = faulty_fs_rename(files_in(&f, "b"), files_in(&f, "b"), flags);
                if (r == LNV_OK) r = faulty_fs_rename(files_in(&f, "here/b"), files_in(&f, "b"), flags);
                if (r == LNV_OK) r = faulty_fs_rename(files_in(&f, "b"), files_in(&f, "here/b"), flags);
                if (r != LNV_OK || files_count(f.path) != before || (what != 2 && !files_has(files_in(&f, "b"), "b"))) {
                    lnv_test_failf(__FILE__, __LINE__, "case %d, mode %d, flags %x: %s, %d names", what, mode, (unsigned)flags, lnv_result_name(r), files_count(f.path));
                }
                if (flags != 0u) break;
            }
            LNV_CHECK(files_remove(files_in(&f, "b")) && (what != 1 || files_remove(files_in(&f, "c"))) && files_faults.open == 0);
        }
    }
    files_faults_reset(0, 0u);
    LNV_CHECK(files_remove(files_in(&f, "here")));
    files_folder_end(&f);
}

/* On an old system, and on a file system that can do less. */
static void test_rename_old_ways(void)
{
#if !defined(_WIN32)
    FilesFolder f;
#endif
    files_faults_reset(0, 0u);
    files_faults.old_ways = true;
    fo_rename(faulty_fs_rename);
#if !defined(_WIN32)
    files_faults.no_links = true;
    fo_rename(faulty_fs_rename);
    /* A name without a folder in front of it. */
    {
        FilesFolder here;
        LNV_REQUIRE(files_folder_enter(&here, "here"));
        LNV_CHECK(files_put(files_in(&here, "a"), "a") && files_symlink(".", files_in(&here, "here"), true));
        files_faults_reset(0, 0u);
        files_faults.old_ways = true;
        LNV_CHECK_OK(faulty_fs_rename("here/a", "a", 0u));
        LNV_CHECK(files_has(files_in(&here, "a"), "a") && files_folder_leave(&here));
    }
    /* Some network file systems have links, but do not count them. */
    LNV_REQUIRE(files_folder_begin(&f, "count"));
    files_faults.no_links = false;
    files_faults.one_link = true;
    LNV_CHECK(files_put(files_in(&f, "a"), "a"));
    LNV_CHECK_OK(faulty_fs_rename(files_in(&f, "a"), files_in(&f, "b"), 0u));
    LNV_CHECK(files_has(files_in(&f, "b"), "a") && files_count(f.path) == 1);
    /* Two names of one file are two, all the same; one that is reached in two ways is one. */
    if (files_can_hard_link(f.path)) {
        int old_ways;
        for (old_ways = 0; old_ways < 2; ++old_ways) {
            files_faults_reset(0, 0u);
            files_faults.old_ways = old_ways != 0;
            files_faults.one_link = true;
            LNV_CHECK(files_hard_link(files_in(&f, "b"), files_in(&f, "c")) && files_symlink(".", files_in(&f, "here"), true));
            LNV_CHECK_EQ_INT(faulty_fs_rename(files_in(&f, "b"), files_in(&f, "c"), 0u), LNV_ERR_ALREADY_EXISTS);
            LNV_CHECK_EQ_INT(faulty_fs_rename(files_in(&f, "here/b"), files_in(&f, "c"), 0u), LNV_ERR_ALREADY_EXISTS);
            /* One name: there is nothing to do, however many others the file has. */
            LNV_CHECK_OK(faulty_fs_rename(files_in(&f, "here/b"), files_in(&f, "b"), 0u));
            files_faults.no_numbers = true;
            LNV_CHECK_EQ_INT(faulty_fs_rename(files_in(&f, "b"), files_in(&f, "c"), 0u), LNV_ERR_ALREADY_EXISTS);
            files_faults.no_numbers = false;
            /* If the folder cannot be read, nobody knows. */
            files_faults.fail_name = "opendir";
            files_faults.fail_nth = 1;
            files_faults.fail_error = EACCES;
            LNV_CHECK_EQ_INT(faulty_fs_rename(files_in(&f, "b"), files_in(&f, "c"), 0u), LNV_ERR_ALREADY_EXISTS);
            files_faults.fail_name = "readdir";
            files_faults.fail_nth = 1;
            files_faults.fail_error = EIO;
            LNV_CHECK_EQ_INT(faulty_fs_rename(files_in(&f, "b"), files_in(&f, "c"), 0u), LNV_ERR_ALREADY_EXISTS);
            files_faults.fail_name = NULL;
            LNV_CHECK(files_has(files_in(&f, "b"), "a") && files_has(files_in(&f, "c"), "a") && files_count(f.path) == 3);
            /* Names in another folder do not matter, whether they are counted or not. */
            LNV_CHECK(files_make_dir(files_in(&f, "dir")) && files_rename(files_in(&f, "c"), files_in(&f, "dir/c")));
            LNV_CHECK_OK(faulty_fs_rename(files_in(&f, "here/b"), files_in(&f, "b"), 0u));
            files_faults.one_link = false;
            LNV_CHECK_OK(faulty_fs_rename(files_in(&f, "here/b"), files_in(&f, "b"), 0u));
            LNV_CHECK(files_has(files_in(&f, "b"), "a") && files_remove(files_in(&f, "here")) && files_remove(files_in(&f, "dir")));
            LNV_CHECK(files_count(f.path) == 1 && files_faults.open == 0);
        }
    }
    /* A signal is no reason to stop. */
    {
        int with_links, at, creates = 0;
        for (with_links = 0; with_links < 2; ++with_links) {
            for (at = 1;; ++at) {
                LnvResult r;
                files_faults_reset(at, EINTR);
                files_faults.old_ways = true;
                files_faults.no_links = with_links == 0;
                r = faulty_fs_rename(files_in(&f, "b"), files_in(&f, "c"), 0u);
                if (files_faults.failed == NULL) break;
                if (strcmp(files_faults.failed, "create") == 0) {
                    ++creates;
                    LNV_CHECK_OK(r);
                }
                if (strcmp(files_faults.failed, "linkat") == 0) {
                    /* On another volume nothing else is tried, and nothing appears there. */
                    if (r == LNV_OK) LNV_CHECK(files_rename(files_in(&f, "c"), files_in(&f, "b")));
                    files_faults_reset(at, EXDEV);
                    files_faults.old_ways = true;
                    LNV_CHECK_EQ_INT(faulty_fs_rename(files_in(&f, "b"), files_in(&f, "c"), 0u), LNV_ERR_UNSUPPORTED);
                    LNV_CHECK(files_faults.calls == at);
                    r = LNV_ERR_UNSUPPORTED;
                }
                if (r == LNV_OK) LNV_CHECK(files_rename(files_in(&f, "c"), files_in(&f, "b")));
                LNV_CHECK(files_has(files_in(&f, "b"), "a") && files_count(f.path) == 1);
            }
            LNV_CHECK(files_rename(files_in(&f, "c"), files_in(&f, "b")));
        }
        LNV_CHECK_EQ_INT(creates, 2);
    }
    /* All temporary names are taken. Without hard links none is needed. */
    if (files_can_hard_link(f.path)) {
        char temp[LNV_OS_TEMP_CHARS_];
        unsigned long n;
        int i;
        faulty_os_temp_name_(temp, files_in(&f, "b"));
        n = strtoul(strrchr(temp, '.') + 1, NULL, 10);
        for (i = 1; i <= 64; ++i) {
            (void)snprintf(strrchr(temp, '.') + 1, 24u, "%lu", n + (unsigned long)i);
            LNV_CHECK(files_put(temp, "taken"));
        }
        files_faults_reset(0, 0u);
        files_faults.old_ways = true;
        LNV_CHECK_EQ_INT(faulty_fs_rename(files_in(&f, "b"), files_in(&f, "c"), 0u), LNV_ERR_BUSY);
        LNV_CHECK(files_has(files_in(&f, "b"), "a") && !files_exists(files_in(&f, "c")) && files_count(f.path) == 65);
        LNV_CHECK_OK(faulty_fs_rename(files_in(&f, "b"), files_in(&f, "c"), 0u));
        LNV_CHECK(files_has(files_in(&f, "c"), "a") && !files_exists(files_in(&f, "b")) && files_count(f.path) == 65);
    }
    files_folder_end(&f);
#  if defined(__linux__)
    /* One of the paths is so long that there is no room for a temporary name, and something fails: the file still has one name. */
    {
        static char far_away[FILES_PATH_MAX];
        size_t folder;
        int way, at;
        LNV_REQUIRE(files_folder_begin(&f, "long") && files_make_long(f.path, 3930u, far_away, sizeof(far_away)));
        folder = strlen(far_away);
        memset(far_away + folder, 'y', 4090u - folder);
        far_away[folder] = '/';
        far_away[4090] = '\0';
        for (way = 0; way < 2; ++way) {
            const char *const from = way == 0 ? files_in(&f, "a") : far_away, *const to = way == 0 ? far_away : files_in(&f, "a");
            for (at = 1;; ++at) {
                LnvResult r;
                (void)files_remove(to);
                LNV_CHECK(files_put(from, "a"));
                files_faults_reset(at, EIO);
                files_faults.old_ways = true;
                r = faulty_fs_rename(from, to, 0u);
                LNV_CHECK(r == LNV_OK ? files_has(to, "a") && !files_exists(from) : files_has(from, "a") && (!files_exists(to) || files_has(to, "")));
                LNV_CHECK(files_faults.open == 0);
                if (files_faults.failed == NULL) break;
            }
            LNV_CHECK(at > 3);
        }
        files_folder_end(&f);
    }
#  endif
#endif
    files_faults_reset(0, 0u);
}

static FilesFolder fo_folder;       /* for what is called in front of a system call */

#if !defined(_WIN32)
/* What somebody else does in front of the call `fo_other_at`. */
typedef enum FoOther { FO_NOBODY, FO_NEWER_FROM, FO_NEWER_TO, FO_WRITES_TO, FO_FOLDER_FROM, FO_NO_FROM, FO_MOVES, FO_OTHER_LINK, FO_OTHERS,
                       FO_WRITES_FROM, FO_NO_TO, FO_BACK } FoOther;
static FoOther fo_other;
static int fo_other_at;
static bool fo_other_done;
static bool fo_was_there;           /* "one/b", in front of the call that fails */

/* As programs save: a new file takes the place of the old one in one step. */
static bool fo_save_newer(const char *name)
{
    return files_put(files_in(&fo_folder, "new"), "newer") && files_rename(files_in(&fo_folder, "new"), files_in(&fo_folder, name));
}

static void fo_do_other(int call, const char *name)
{
    LNV_UNUSED(name);
    if (call == files_faults.fail_at) fo_was_there = files_exists(files_in(&fo_folder, "one/b"));
    if (call != fo_other_at) return;
    fo_other_done = true;
    switch (fo_other) {
    case FO_NEWER_FROM: LNV_CHECK(fo_save_newer("one/a")); break;
    case FO_NEWER_TO: LNV_CHECK(fo_save_newer("one/b")); break;
    case FO_WRITES_TO: LNV_CHECK(files_put(files_in(&fo_folder, "one/b"), "newer")); break;       /* into the file that is there */
    case FO_FOLDER_FROM:
        if (files_has(files_in(&fo_folder, "one/b"), "old")) (void)files_remove(files_in(&fo_folder, "one/a"));       /* it has another name already */
        else (void)files_rename(files_in(&fo_folder, "one/a"), files_in(&fo_folder, "one/moved"));
        LNV_CHECK(files_make_dir(files_in(&fo_folder, "one/a")) && files_put(files_in(&fo_folder, "one/a/x"), "newer"));
        break;
    case FO_NO_FROM: (void)files_rename(files_in(&fo_folder, "one/a"), files_in(&fo_folder, "one/moved")); break;
    case FO_MOVES:                  /* does the same as we do, and has a new "one/a" at once */
        (void)files_rename(files_in(&fo_folder, "one/a"), files_in(&fo_folder, "one/b"));
        LNV_CHECK(fo_save_newer("one/a"));
        break;
    case FO_OTHER_LINK:
        LNV_CHECK(files_symlink("two", files_in(&fo_folder, "new"), true) && files_rename(files_in(&fo_folder, "new"), files_in(&fo_folder, "link")));
        break;
    default: break;
    }
}

/* In how many files of the folder, and of the folders in it, is this text? */
static int fo_find(const char *folder, const char *text)
{
    LnvDir *d = NULL;
    LnvDirEntry e;
    char path[900];
    int n = 0;
    LNV_CHECK_OK(lnv_dir_open(NULL, folder, 0u, &d));
    while (d != NULL && lnv_dir_next(d, &e) == LNV_OK && e.name != NULL) {
        (void)snprintf(path, sizeof(path), "%s/%s", folder, e.name);
        if (e.type == LNV_FILE_TYPE_FOLDER) n += fo_find(path, text);
        else if (e.type == LNV_FILE_TYPE_FILE) n += files_has(path, text) ? 1 : 0;
    }
    lnv_dir_close(d);
    return n;
}

/* Files that others have left with the names that would come next here: what a program with the same number left when it crashed,
 * or writes now, in a container of its own. 1: they have contents of their own. 2: they are more names of "one/a". */
#define FO_LEFT 3
static char fo_left_names[2 * FO_LEFT][64];

static void fo_leave_names(int how)
{
    char temp[LNV_OS_TEMP_CHARS_];
    unsigned long n;
    int i;
    faulty_os_temp_name_(temp, "a");
    n = strtoul(strrchr(temp, '.') + 1, NULL, 10);
    *strrchr(temp, '.') = '\0';
    for (i = 0; i < 2 * FO_LEFT; ++i) {
        char *const name = fo_left_names[i];
        const char *path;
        (void)snprintf(name, sizeof(fo_left_names[i]), "one/%c%.40s.%lu", i < FO_LEFT ? 'a' : 'b', temp + 1, n + 1ul + (unsigned long)(i % FO_LEFT));
        path = files_in(&fo_folder, name);
        LNV_CHECK(how == 1 ? files_put(path, "left") : files_hard_link(files_in(&fo_folder, "one/a"), path));
    }
}

/* What must still be there after such a renaming; NULL, or what is wrong. */
static const char *fo_what_is_lost(int mode, int kind, int left, LnvResult r)
{
    const bool taken = fo_other_done && (fo_other == FO_NEWER_TO || fo_other == FO_WRITES_TO || fo_other == FO_MOVES);
    const bool failed = files_faults.failed != NULL;
    const char *const names = fo_folder.path;
    if (files_faults.open != 0) return "something is still open";
    if (fo_find(names, "two") < 1) return "a file that has nothing to do with it";
    /* The other one has replaced our file, at its old place or at its new one. */
    if (fo_find(names, "old") < 1 && !(fo_other_done && (fo_other == FO_NEWER_FROM || fo_other == FO_NEWER_TO || fo_other == FO_WRITES_TO))) return "the file";
    if (kind == 3 && !taken && !files_has(files_in(&fo_folder, "one/b"), "there")) return "what has the name already";
    if (fo_other_done && fo_other >= FO_NEWER_FROM && fo_other <= FO_FOLDER_FROM && fo_find(names, "newer") < 1) return "the newer file";
    if (fo_other_done && fo_other == FO_MOVES && fo_find(names, "newer") < 1) return "the newer file";
    if (fo_other_done && fo_other == FO_NEWER_TO && (!failed || fo_was_there) && !files_has(files_in(&fo_folder, "one/b"), "newer") && (mode != 2 || r != LNV_OK)) return "the name of the newer file";
    if (fo_other == FO_NOBODY && kind != 3) {
        if (r == LNV_OK && kind != 2 && files_exists(files_in(&fo_folder, "one/a"))) return "nothing, but it has two names";
        if (r != LNV_OK && !files_has(files_in(&fo_folder, "one/a"), "old")) return "the name of the file";
        if (r != LNV_OK && r != lnv_os_result_(files_faults.error) && (kind != 2 || r != LNV_ERR_ALREADY_EXISTS)) return "the reason";
        if (files_count(files_in(&fo_folder, "one")) != (left != 0 ? 1 + 2 * FO_LEFT : 1)) return "nothing, but something is left behind";
    }
    if (left == 1 && fo_find(names, "left") != 2 * FO_LEFT) return "what others have left there";
    if (!failed && r == LNV_OK && kind < 2 && fo_other != FO_OTHER_LINK) {      /* the link leads to another file now */
        const char *const from = files_in(&fo_folder, "one/a"), *const to = files_in(&fo_folder, "one/b");
        if ((files_has(from, "old") && files_has(to, "old")) || (files_has(from, "newer") && files_has(to, "newer"))) return "nothing, but it says that it is done, and it is not";
        if (fo_other_done && (fo_other == FO_NEWER_TO || fo_other == FO_WRITES_TO) && files_exists(from)) return "nothing, but it says that it is done, and somebody else has the name";
    }
    if (!failed && r != LNV_OK && kind == 0 && (fo_other == FO_NEWER_TO || fo_other == FO_WRITES_TO)) {
        if (r != LNV_ERR_ALREADY_EXISTS || !files_has(files_in(&fo_folder, "one/a"), "old")) return "nothing, but the reason is another one";
    }
    if (!failed && r != LNV_OK && kind == 0 && fo_other == FO_FOLDER_FROM && files_exists(files_in(&fo_folder, "one/b"))) return "nothing, but it says that it is not done, and it is";
    return NULL;
}

/* Renaming without LNV_FS_REPLACE never loses anything, whatever others do meanwhile, and whatever fails after that. `kind` 0:
 * "one/a" to "one/b"; 1: the same, "a" through a link; 2: "one/a" to itself, through the link; 3: "one/b" is there already. */
static void test_rename_others(void)
{
    static const uint32_t errors[] = {EACCES, EIO};
    int mode, kind, other, fails, left, round;
    size_t k;
    for (round = 0; round < 9; ++round) {
        mode = round % 3;
        left = round / 3;
        if (mode == 0 && left != 0) continue;       /* needs no temporary names */
        for (kind = 0; kind < 4; ++kind) {
            if (left != 0 && kind != 0) continue;
            for (other = 0; other < FO_OTHERS; ++other) {
                for (k = left != 0 ? 1u : 0u; k < LNV_ARRAY_COUNT(errors); ++k) {
                    bool reached = true;
                    for (fo_other_at = 1; reached; ++fo_other_at) {
                        for (fails = fo_other_at - 1; fails < fo_other_at + 7; ++fails) {
                            const char *lost;
                            LnvResult r;
                            LNV_REQUIRE(files_folder_begin(&fo_folder, "others"));
                            /* If this system gives no file a second name, that is mode 2. */
                            if ((mode == 1 || left == 2) && !files_can_hard_link(fo_folder.path)) {
                                files_folder_end(&fo_folder);
                                reached = false;
                                break;
                            }
                            LNV_CHECK(files_make_dir(files_in(&fo_folder, "one")) && files_make_dir(files_in(&fo_folder, "two")));
                            LNV_CHECK(files_put(files_in(&fo_folder, "one/a"), "old") && files_put(files_in(&fo_folder, "two/a"), "two"));
                            LNV_CHECK(files_symlink("one", files_in(&fo_folder, "link"), true) && (kind != 3 || files_put(files_in(&fo_folder, "one/b"), "there")));
                            if (left != 0) fo_leave_names(left);
                            files_faults_reset(fails >= fo_other_at ? fails : 0, errors[k]);        /* the first time nothing fails */
                            files_faults.old_ways = mode > 0;
                            files_faults.no_links = mode == 2;
                            files_faults.before = fo_do_other;
                            fo_other = (FoOther)other;
                            fo_other_done = fo_was_there = false;
                            r = faulty_fs_rename(files_in(&fo_folder, kind == 1 || kind == 2 ? "link/a" : "one/a"), files_in(&fo_folder, kind == 2 ? "one/a" : "one/b"), 0u);
                            files_faults.before = NULL;
                            if (fails < fo_other_at) reached = fo_other_done;
                            lost = fo_what_is_lost(mode, kind, left, r);
                            /* Without links, and without a way that never replaces, one gap is left (RFC-0039 section 4.5). */
                            if (lost != NULL && mode == 2 && r == LNV_OK && (other == FO_NEWER_TO || other == FO_WRITES_TO || other == FO_MOVES)) lost = NULL;
                            if (lost != NULL) {
                                lnv_test_failf(__FILE__, __LINE__, "mode %d, left %d, kind %d, other %d in front of call %d, call %d (%s) fails: %s, lost: %s", mode, left, kind, other,
                                               fo_other_at, fails, files_faults.failed != NULL ? files_faults.failed : "none", lnv_result_name(r), lost);
                            }
                            files_folder_end(&fo_folder);
                            if (!reached) break;
                        }
                    }
                }
            }
        }
    }
    files_faults_reset(0, 0u);
}

/* ---- Others twice ---- */

typedef struct FoAct {
    int at;             /* in front of this call */
    int what;           /* as FoOther */
    const char *text;
} FoAct;

static FoAct fo_acts[2];
static bool fo_may_go[4];           /* others have replaced or deleted this text themselves, or it is in a known gap; see fo_texts */
static bool fo_acts_reached;
static const char *const fo_texts[4] = {"old", "newer1", "newer2", "two"};
static const char *fo_acts_log[2];
static bool fo_gap_from, fo_gap_to;

/* Does "one" have a file with this name and this text? By the list of the folder: once in some hundred runs macOS still finds a name for a
 * moment after unlink(), and the list does not have it any more. */
static bool fo_listed(const char *path, const char *text)
{
    const char *const name = strrchr(path, '/') + 1;
    char folder[900];
    LnvDir *d = NULL;
    LnvDirEntry e;
    bool there = false;
    (void)snprintf(folder, sizeof(folder), "%s/one", fo_folder.path);
    LNV_CHECK_OK(lnv_dir_open(NULL, folder, 0u, &d));
    while (d != NULL && !there && lnv_dir_next(d, &e) == LNV_OK && e.name != NULL) there = strcmp(e.name, name) == 0;
    lnv_dir_close(d);
    return there && files_has(path, text);
}

static void fo_act(const FoAct *act)
{
    const char *const from = files_in(&fo_folder, "one/a"), *const to = files_in(&fo_folder, "one/b"), *const fresh = files_in(&fo_folder, "new");
    /* An empty file is what we have put there to keep the name: rename() replaces it next, and nothing can say "only if it is still
     * that". So what somebody puts in its place just now is lost (RFC-0039 section 4.5). */
    const char *const place = act->what == FO_NEWER_FROM || act->what == FO_WRITES_FROM || act->what == FO_BACK ? from : act->what == FO_NO_FROM ? files_in(&fo_folder, "none") : to;
    bool before[4], replaced[4];
    int i;
    fo_gap_from = fo_gap_from || files_has(from, "");
    fo_gap_to = fo_gap_to || files_has(to, "");
    for (i = 0; i < 4; ++i) {
        before[i] = fo_find(fo_folder.path, fo_texts[i]) > 0;
        replaced[i] = files_has(place, fo_texts[i]);
    }
    switch (act->what) {
    case FO_NEWER_FROM: LNV_CHECK(files_put(fresh, act->text) && files_rename(fresh, from)); break;
    case FO_NEWER_TO: LNV_CHECK(files_put(fresh, act->text) && files_rename(fresh, to)); break;
    case FO_WRITES_TO: LNV_CHECK(files_put(to, act->text)); break;
    case FO_WRITES_FROM: LNV_CHECK(files_put(from, act->text)); break;
    case FO_NO_FROM: (void)files_rename(from, files_in(&fo_folder, "one/moved")); break;
    case FO_NO_TO: (void)files_remove(to); break;
    case FO_BACK: (void)files_rename(to, from); break;
    case FO_MOVES: (void)files_rename(from, to); break;
    default: break;
    }
    for (i = 0; i < 4; ++i) {
        const bool there = fo_find(fo_folder.path, fo_texts[i]) > 0;
        if (there != before[i]) fo_may_go[i] = !there;
        /* They have replaced it, and it only has a name that we have given it for a moment. */
        if (replaced[i] && !fo_listed(from, fo_texts[i]) && !fo_listed(to, fo_texts[i]) && !fo_listed(files_in(&fo_folder, "one/moved"), fo_texts[i])) fo_may_go[i] = true;
        if ((fo_gap_from && files_has(from, fo_texts[i])) || (fo_gap_to && files_has(to, fo_texts[i]))) fo_may_go[i] = true;
    }
}

static void fo_do_acts(int call, const char *name)
{
    int i;
    for (i = 0; i < 2; ++i) {
        if (call != fo_acts[i].at) continue;
        fo_act(&fo_acts[i]);
        fo_acts_log[i] = name;
        if (i == 1) fo_acts_reached = true;
    }
    if (strcmp(name, "rename") == 0) fo_gap_from = fo_gap_to = false;
}

/* Somebody else does two things, at any two moments: nothing that anybody has written is lost, but for the gaps that the RFC names. */
static void test_rename_others_twice(void)
{
    static const FoOther acts[] = {FO_NEWER_FROM, FO_NEWER_TO, FO_WRITES_TO, FO_WRITES_FROM, FO_NO_FROM, FO_NO_TO, FO_BACK, FO_MOVES};
    int mode, i, first, second;
    /* Links; none; links that are not counted; the same, and "one/b" is another name of the file already, also on a new system. */
    for (mode = 0; mode < 5; ++mode) {
        for (i = 0; i < (int)(LNV_ARRAY_COUNT(acts) * LNV_ARRAY_COUNT(acts)); ++i) {
            for (first = 1; first < 40; ++first) {
                for (second = first;; ++second) {
                    LnvResult r;
                    int k;
                    LNV_REQUIRE(files_folder_begin(&fo_folder, "twice"));
                    if (mode >= 3 && !files_can_hard_link(fo_folder.path)) {
                        files_folder_end(&fo_folder);
                        files_faults_reset(0, 0u);
                        return;
                    }
                    LNV_CHECK(files_make_dir(files_in(&fo_folder, "one")) && files_put(files_in(&fo_folder, "one/a"), "old"));
                    LNV_CHECK(mode < 3 || files_hard_link(files_in(&fo_folder, "one/a"), files_in(&fo_folder, "one/b")));
                    files_faults_reset(0, 0u);
                    files_faults.old_ways = mode != 4;
                    files_faults.no_links = mode == 1;
                    files_faults.one_link = mode >= 2;
                    files_faults.before = fo_do_acts;
                    memset(fo_may_go, 0, sizeof(fo_may_go));
                    fo_may_go[1] = fo_may_go[2] = fo_may_go[3] = true;
                    fo_acts[0].at = first;
                    fo_acts[0].what = (int)acts[(size_t)i / LNV_ARRAY_COUNT(acts)];
                    fo_acts[0].text = fo_texts[1];
                    fo_acts[1].at = second;
                    fo_acts[1].what = (int)acts[(size_t)i % LNV_ARRAY_COUNT(acts)];
                    fo_acts[1].text = fo_texts[2];
                    fo_acts_reached = fo_gap_from = fo_gap_to = false;
                    fo_acts_log[0] = fo_acts_log[1] = "-";
                    r = faulty_fs_rename(files_in(&fo_folder, "one/a"), files_in(&fo_folder, "one/b"), 0u);
                    files_faults.before = NULL;
                    for (k = 0; k < 4; ++k) {
                        if (!fo_may_go[k] && fo_find(fo_folder.path, fo_texts[k]) == 0) {
                            lnv_test_failf(__FILE__, __LINE__, "mode %d: %d in front of call %d (%s), %d in front of %d (%s): %s, lost: %s", mode, fo_acts[0].what, first,
                                           fo_acts_log[0], fo_acts[1].what, second, fo_acts_log[1], lnv_result_name(r), fo_texts[k]);
                        }
                    }
                    LNV_CHECK(files_faults.open == 0);
                    files_folder_end(&fo_folder);
                    if (!fo_acts_reached) break;
                }
                if (second == first) break;
            }
        }
    }
    files_faults_reset(0, 0u);
}

/* [KI-1203] files_rename_by_steps_ rollback after files_look_(to, &now) succeeds must target `now`, not stale `file`. */
static int fo_rb_phase;
static bool fo_rb_put_a;

static void fo_rb_before(int call, const char *name)
{
    LNV_UNUSED(call);
    if (fo_rb_phase == 0 && strcmp(name, "linkat") == 0) {
        fo_rb_phase = 1;
        /* Replace `from` (inode A) with a fresh file (inode B) right before linkat(from, to). */
        LNV_CHECK(files_put(files_in(&fo_folder, "new"), "new_b") &&
                  files_rename(files_in(&fo_folder, "new"), files_in(&fo_folder, "one/a")));
    } else if (fo_rb_put_a && fo_rb_phase == 1 && strcmp(name, "create") == 0) {
        fo_rb_phase = 2;
        /* Path A: another process places inode A (still kept via keep_a, nlink >= 2) at `to`. */
        LNV_CHECK(files_hard_link(files_in(&fo_folder, "one/keep_a"), files_in(&fo_folder, "one/put_a")) &&
                  files_rename(files_in(&fo_folder, "one/put_a"), files_in(&fo_folder, "one/b")));
    }
}

static void test_rename_rollback_newer(void)
{
    LnvResult r;

    /* Path A: must not delete inode A that another process put at `to`. */
    LNV_REQUIRE(files_folder_begin(&fo_folder, "rb_a"));
    if (!files_can_hard_link(fo_folder.path)) {
        files_folder_end(&fo_folder);
        return;
    }
    LNV_CHECK(files_make_dir(files_in(&fo_folder, "one")));
    LNV_CHECK(files_put(files_in(&fo_folder, "one/a"), "old_a") &&
              files_hard_link(files_in(&fo_folder, "one/a"), files_in(&fo_folder, "one/keep_a")));
    files_faults_reset(0, 0u);
    files_faults.old_ways = true;
    files_faults.before = fo_rb_before;
    fo_rb_phase = 0;
    fo_rb_put_a = true;
    r = faulty_fs_rename(files_in(&fo_folder, "one/a"), files_in(&fo_folder, "one/b"), 0u);
    files_faults.before = NULL;
    LNV_CHECK_EQ_INT(fo_rb_phase, 2);
    LNV_CHECK_EQ_INT(r, LNV_ERR_ALREADY_EXISTS);
    LNV_CHECK(files_has(files_in(&fo_folder, "one/a"), "new_b"));
    LNV_CHECK(files_has(files_in(&fo_folder, "one/b"), "old_a"));
    LNV_CHECK(files_has(files_in(&fo_folder, "one/keep_a"), "old_a"));
    LNV_CHECK_EQ_INT(files_faults.open, 0);
    files_folder_end(&fo_folder);

    /* Path B: when unlinking `from` (inode B) fails, rollback must remove the duplicate link at `to`. */
    LNV_REQUIRE(files_folder_begin(&fo_folder, "rb_b"));
    LNV_CHECK(files_make_dir(files_in(&fo_folder, "one")));
    LNV_CHECK(files_put(files_in(&fo_folder, "one/a"), "old_a"));
    files_faults_reset(0, 0u);
    files_faults.old_ways = true;
    files_faults.before = fo_rb_before;
    files_faults.fail_name = "rename";
    files_faults.fail_nth = 1;
    files_faults.fail_error = EIO;
    fo_rb_phase = 0;
    fo_rb_put_a = false;
    r = faulty_fs_rename(files_in(&fo_folder, "one/a"), files_in(&fo_folder, "one/b"), 0u);
    files_faults.before = NULL;
    LNV_CHECK_EQ_INT(fo_rb_phase, 1);
    LNV_CHECK_EQ_INT(r, LNV_ERR_IO);
    LNV_CHECK(files_has(files_in(&fo_folder, "one/a"), "new_b"));
    LNV_CHECK(!files_exists(files_in(&fo_folder, "one/b")));
    LNV_CHECK_EQ_INT(files_count(files_in(&fo_folder, "one")), 1);
    LNV_CHECK_EQ_INT(files_faults.open, 0);
    files_folder_end(&fo_folder);

    /* Path C: when files_look_(to, &now) itself fails, rollback still uses `&file` to undo `to`. */
    LNV_REQUIRE(files_folder_begin(&fo_folder, "rb_c"));
    LNV_CHECK(files_make_dir(files_in(&fo_folder, "one")));
    LNV_CHECK(files_put(files_in(&fo_folder, "one/a"), "old_a"));
    files_faults_reset(0, 0u);
    files_faults.old_ways = true;
    files_faults.fail_name = "lstat";
    files_faults.fail_nth = 2;
    files_faults.fail_error = EIO;
    r = faulty_fs_rename(files_in(&fo_folder, "one/a"), files_in(&fo_folder, "one/b"), 0u);
    LNV_CHECK_EQ_INT(r, LNV_ERR_IO);
    LNV_CHECK(files_has(files_in(&fo_folder, "one/a"), "old_a"));
    LNV_CHECK(!files_exists(files_in(&fo_folder, "one/b")));
    LNV_CHECK_EQ_INT(files_count(files_in(&fo_folder, "one")), 1);
    LNV_CHECK_EQ_INT(files_faults.open, 0);
    files_folder_end(&fo_folder);
    files_faults_reset(0, 0u);
}
#endif

/* From one volume to another. Windows: only with LNV_TEST_WSL, because this starts the Linux that the tests run in elsewhere. */
static void test_other_volume(void)
{
#if defined(_WIN32)
    const char *const other = getenv("LNV_TEST_WSL") != NULL ? "//wsl.localhost/Lunivect-CI/tmp" : NULL;
#else
    const char *const other = "/dev/shm";
#endif
    char there[600];
    LnvFileInfo a = lnv_file_info_default(), b = lnv_file_info_default();
    FilesFolder f;
    int i;
    LNV_REQUIRE(files_folder_begin(&f, "volume"));
    if (other == NULL || lnv_fs_stat(other, T_FOLLOW, &a) != LNV_OK || lnv_fs_stat(f.path, 0u, &b) != LNV_OK || a.id.volume == b.id.volume) {
        printf("  SKIP: no second volume\n");
    } else {
        char folder[500];
        uint64_t available = 0u, total = 0u, again = 0u;
        (void)snprintf(folder, sizeof(folder), "%s/%s", other, strrchr(f.path, '/') + 1);
        LNV_REQUIRE(files_make_dir(folder));
        files_guard_also(folder);
        (void)snprintf(there, sizeof(there), "%s/x", folder);
        LNV_CHECK(files_put(files_in(&f, "a"), "a") && files_make_dir(files_in(&f, "dir")));
        for (i = 0; i < 4; ++i) {
            const LnvFsFlags flags = (i & 1) != 0 ? T_REPLACE : 0u;
            files_faults_reset(0, 0u);
            files_faults.old_ways = i >= 2;
            LNV_CHECK_EQ_INT(faulty_fs_rename(files_in(&f, "a"), there, flags), LNV_ERR_UNSUPPORTED);
            LNV_CHECK_EQ_INT(faulty_fs_rename(files_in(&f, "dir"), there, flags), LNV_ERR_UNSUPPORTED);
            LNV_CHECK(!files_exists(there) && files_has(files_in(&f, "a"), "a") && files_exists(files_in(&f, "dir")));
        }
        LNV_CHECK_OK(lnv_fs_write_all(there, "b", 1u, 0u));
        LNV_CHECK(lnv_fs_rename(files_in(&f, "a"), there, 0u) != LNV_OK && files_has(there, "b") && files_has(files_in(&f, "a"), "a"));
        LNV_CHECK_OK(lnv_fs_write_all(there, "c", 1u, T_REPLACE));
        LNV_CHECK(files_has(there, "c"));
        /* The space is that of the volume the file is on, not of the one the link is on. */
        LNV_CHECK_OK(lnv_fs_disk_space(there, &available, &total));
        if (files_symlink(there, files_in(&f, "link"), false)) {
            LNV_CHECK_OK(lnv_fs_disk_space(files_in(&f, "link"), &available, &again));
            LNV_CHECK_EQ_U64(again, total);
        }
        LNV_CHECK_OK(lnv_fs_remove(there));
        LNV_CHECK_OK(lnv_fs_make_dir(there, 0u));
        LNV_CHECK_OK(lnv_fs_remove(there));
        LNV_CHECK(!files_exists(there) && files_count(folder) == 0);
        LNV_CHECK(files_remove(folder));
    }
    files_folder_end(&f);
}

/* ==== Deleting ======================================================================= */

static void fo_remove(LnvResult (*remove_it)(const char *path))
{
    static char text[FILES_PATH_MAX];
    FilesFolder f;
    LNV_REQUIRE(files_folder_enter(&f, "remove"));
    LNV_CHECK(files_put(files_in(&f, "a"), "a") && files_make_dir(files_in(&f, "dir")) && files_make_dir(files_in(&f, "empty")) && files_put(files_in(&f, "dir/x"), "x"));
    LNV_CHECK_OK(remove_it(files_in(&f, "a")));
    LNV_CHECK_EQ_INT(remove_it(files_in(&f, "a")), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(remove_it(files_in(&f, "a/b")), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(remove_it(files_in(&f, "dir/x/y")), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(remove_it(files_in(&f, "dir")), LNV_ERR_PRECONDITION);
    LNV_CHECK(files_has(files_in(&f, "dir/x"), "x"));
    LNV_CHECK_OK(remove_it(files_in(&f, "empty/")));
    LNV_CHECK_EQ_INT(files_count(f.path), 1);

    /* A link, and never what it leads to. */
    LNV_CHECK(files_junction(files_in(&f, "dir"), files_in(&f, "j")));
    LNV_CHECK_OK(remove_it(files_in(&f, "j/")));
    LNV_CHECK(!files_exists(files_in(&f, "j")) && files_has(files_in(&f, "dir/x"), "x"));
    if (files_symlink("dir/x", files_in(&f, "link"), false) && files_symlink("nothing", files_in(&f, "link2"), false)) {
        LNV_CHECK_OK(remove_it(files_in(&f, "link")));
        LNV_CHECK_OK(remove_it(files_in(&f, "link2")));
        LNV_CHECK(files_has(files_in(&f, "dir/x"), "x") && files_count(f.path) == 1);
    } else {
        printf("  SKIP: no right to make symbolic links\n");
    }
    LNV_CHECK(files_make_long(files_in(&f, "dir"), 600u, text, sizeof(text)));
    LNV_CHECK_OK(remove_it(text));
    LNV_CHECK(!files_exists(text));
    LNV_CHECK_EQ_INT(remove_it(NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(remove_it(""), LNV_ERR_INVALID_ARGUMENT);
#if defined(_WIN32)
    {
        void *h;
        LNV_CHECK(files_put(files_in(&f, "NUL"), "n") && files_put(files_in(&f, "e."), "e") && files_put(files_in(&f, "e"), "f"));
        LNV_CHECK_OK(remove_it(files_in(&f, "NUL")));
        LNV_CHECK_OK(remove_it(files_in(&f, "e.")));
        LNV_CHECK(files_has(files_in(&f, "e"), "f") && files_count(f.path) == 2);
        LNV_CHECK(files_set_read_only(files_in(&f, "e"), true));
        LNV_CHECK_EQ_INT(remove_it(files_in(&f, "e")), LNV_ERR_ACCESS_DENIED);
        LNV_CHECK(files_set_read_only(files_in(&f, "e"), false));
        LNV_CHECK((h = files_hold(files_in(&f, "e"))) != NULL);
        LNV_CHECK_EQ_INT(remove_it(files_in(&f, "e")), LNV_ERR_BUSY);
        files_release(h);
        /* Open, but it may go: then the name is free at once, not only when the last one closes the file. */
        LNV_CHECK((h = files_use(files_in(&f, "e"))) != NULL);
        LNV_CHECK_OK(remove_it(files_in(&f, "e")));
        LNV_CHECK(files_faults.old_ways || (!files_exists(files_in(&f, "e")) && files_put(files_in(&f, "e"), "g")));
        files_release(h);
        LNV_CHECK(files_exists(files_in(&f, "e")) == !files_faults.old_ways);
    }
#else
    if (!files_is_root()) {
        LNV_CHECK(files_make_dir(files_in(&f, "p")) && files_put(files_in(&f, "p/x"), "x") && files_make_dir(files_in(&f, "p/d")));
        LNV_CHECK(files_set_mode(files_in(&f, "p"), 0500u));
        LNV_CHECK_EQ_INT(remove_it(files_in(&f, "p/x")), LNV_ERR_ACCESS_DENIED);
        LNV_CHECK_EQ_INT(remove_it(files_in(&f, "p/d")), LNV_ERR_ACCESS_DENIED);
        LNV_CHECK(files_set_mode(files_in(&f, "p"), 0700u));
    }
#endif
    LNV_CHECK(files_folder_leave(&f));
}

static void test_remove(void)
{
    files_faults_reset(0, 0u);
    fo_remove(lnv_fs_remove);
    files_faults.old_ways = true;
    fo_remove(faulty_fs_remove);
    files_faults_reset(0, 0u);
}

/* ==== Saving ========================================================================= */

static const char *fo_target_folder;
static int fo_temps;

/* When the temporary file gets its name: is its own name valid, and is it in the same folder? And others may read it, because
 * for a moment it is open under its new name, too. */
static void fo_look_at_temp(int call, const char *name)
{
    static char path[FILES_PATH_MAX];
    char first;
    LnvDir *d = NULL;
    LnvDirEntry e;
    LNV_UNUSED(call);
    if (strncmp(name, "rename", 6u) != 0) return;
    LNV_CHECK_OK(lnv_dir_open(NULL, fo_target_folder, 0u, &d));
    while (d != NULL && lnv_dir_next(d, &e) == LNV_OK && e.name != NULL) {
        if (strstr(e.name, ".tmp.") == NULL) continue;
        ++fo_temps;
        (void)snprintf(path, sizeof(path), "%s/%s", fo_target_folder, e.name);
        LNV_CHECK(files_read(path, &first, 1u) >= 0);
    }
    LNV_CHECK_EQ_U64(lnv_dir_skipped(d), 0u);
    lnv_dir_close(d);
}

static char fo_last_temp[600];
#if defined(_WIN32)
static int fo_tried;
#else
static unsigned fo_last_mode;
#endif

/* The name of the temporary file, and its permissions when they are about to be changed. */
static void fo_note_temp(int call, const char *name)
{
    LnvDir *d = NULL;
    LnvDirEntry e;
    LNV_UNUSED(call);
    if (strncmp(name, "rename", 6u) != 0 && strcmp(name, "fchmod") != 0 && strcmp(name, "FlushFileBuffers") != 0) return;
    LNV_CHECK_OK(lnv_dir_open(NULL, fo_folder.path, 0u, &d));
    while (d != NULL && lnv_dir_next(d, &e) == LNV_OK && e.name != NULL) {
        if (strncmp(e.name, "doc.tmp.", 8u) == 0) (void)snprintf(fo_last_temp, sizeof(fo_last_temp), "%s", e.name);
    }
    lnv_dir_close(d);
#if defined(_WIN32)
    if (strcmp(name, "FlushFileBuffers") == 0) {        /* nobody else can write into it, or delete it and make another one */
        LNV_CHECK(files_use(files_in(&fo_folder, fo_last_temp)) == NULL && files_exists(files_in(&fo_folder, fo_last_temp)));
        ++fo_tried;
    }
#else
    if (strcmp(name, "fchmod") == 0) fo_last_mode = files_mode(files_in(&fo_folder, fo_last_temp));
#endif
}

/* Somebody else is quicker: something gets the name just before the last step. */
static bool fo_quick_folder;

static void fo_be_quick(int call, const char *name)
{
    LNV_UNUSED(call);
    if (strncmp(name, "rename", 6u) != 0) return;
    files_faults.before = NULL;
    LNV_CHECK(fo_quick_folder ? files_make_dir(files_in(&fo_folder, "doc")) : files_put(files_in(&fo_folder, "doc"), "mine"));
}

static void test_write_race(void)
{
    int i;
    for (i = 0; i < 8; ++i) {
        LNV_REQUIRE(files_folder_begin(&fo_folder, "quick"));
        files_faults_reset(0, 0u);
        files_faults.before = fo_be_quick;
        files_faults.old_ways = (i & 1) != 0;
        files_faults.no_links = (i & 2) != 0;
        fo_quick_folder = (i & 4) != 0;
        LNV_CHECK_EQ_INT(faulty_fs_write_all(files_in(&fo_folder, "doc"), "yours", 5u, fo_quick_folder ? T_REPLACE : 0u), LNV_ERR_ALREADY_EXISTS);
        LNV_CHECK(files_faults.before == NULL && files_count(fo_folder.path) == 1);
        LNV_CHECK(fo_quick_folder ? files_count(files_in(&fo_folder, "doc")) == 0 : files_has(files_in(&fo_folder, "doc"), "mine"));
        files_faults_reset(0, 0u);
        files_folder_end(&fo_folder);
    }
}

/* Files with the last name and those that would come next, perhaps of a program that crashed with the same number. */
static void test_write_temp(void)
{
    char *number;
    unsigned long n;
    int i;
    LNV_REQUIRE(files_folder_begin(&fo_folder, "temp"));
    files_faults_reset(0, 0u);
    files_faults.before = fo_note_temp;
    fo_last_temp[0] = '\0';
    LNV_CHECK_OK(faulty_fs_write_all(files_in(&fo_folder, "doc"), "1", 1u, 0u));
#if defined(_WIN32)
    LNV_CHECK_EQ_INT(fo_tried, 1);
#endif
    number = strrchr(fo_last_temp, '.');
    LNV_REQUIRE(number != NULL && strncmp(fo_last_temp, "doc.tmp.", 8u) == 0);
    n = strtoul(number + 1, NULL, 10);
    for (i = 0; i <= 3; ++i) {
        (void)snprintf(number + 1, 24u, "%lu", n + (unsigned long)i);
        LNV_CHECK(files_put(files_in(&fo_folder, fo_last_temp), "not yours"));
    }
    LNV_CHECK_OK(faulty_fs_write_all(files_in(&fo_folder, "doc"), "2", 1u, T_REPLACE));
    LNV_CHECK(files_has(files_in(&fo_folder, "doc"), "2") && files_count(fo_folder.path) == 5);
    (void)snprintf(strrchr(fo_last_temp, '.') + 1, 24u, "%lu", n + 2ul);
    LNV_CHECK(files_has(files_in(&fo_folder, fo_last_temp), "not yours"));

    for (i = 0; i <= 3; ++i) {
        (void)snprintf(strrchr(fo_last_temp, '.') + 1, 24u, "%lu", n + (unsigned long)i);
        LNV_CHECK(files_remove(files_in(&fo_folder, fo_last_temp)));
    }

    /* A disk that takes nothing and does not say why. */
    files_faults_reset(0, 0u);
    files_faults.no_writes = true;
    LNV_CHECK_EQ_INT(faulty_fs_write_all(files_in(&fo_folder, "doc"), "3", 1u, T_REPLACE), LNV_ERR_NO_SPACE);
    LNV_CHECK(files_has(files_in(&fo_folder, "doc"), "2") && files_count(fo_folder.path) == 1);
#if !defined(_WIN32)
    {
        const mode_t mask = umask(0);
        struct stat doc;
        int at;
        /* Until it has the owner and the permissions of the old file nobody else may read it. */
        LNV_CHECK(files_set_mode(files_in(&fo_folder, "doc"), 0644u));
        files_faults_reset(0, 0u);
        files_faults.before = fo_note_temp;
        fo_last_mode = 0u;
        LNV_CHECK_OK(faulty_fs_write_all(files_in(&fo_folder, "doc"), "4", 1u, T_REPLACE));
        LNV_CHECK_EQ_U64(fo_last_mode, 0600u);
        LNV_CHECK_EQ_U64(files_mode(files_in(&fo_folder, "doc")), 0644u);
        (void)umask(mask);
        /* A signal is no reason to stop. */
        for (at = 1;; ++at) {
            LnvResult r;
            files_faults_reset(at, EINTR);
            r = faulty_fs_write_all(files_in(&fo_folder, "doc"), "5", 1u, T_REPLACE);
            if (files_faults.failed == NULL) break;
            if (strcmp(files_faults.failed, "create") == 0 || strcmp(files_faults.failed, "write") == 0 || strcmp(files_faults.failed, "close") == 0) LNV_CHECK_OK(r);
        }
        LNV_CHECK(at > 6);
        /* Some network drives say only when it is closed that something went wrong. */
        for (at = 1;; ++at) {
            LnvResult r;
            files_faults_reset(at, EIO);
            r = faulty_fs_write_all(files_in(&fo_folder, "doc"), "5", 1u, T_REPLACE);
            LNV_REQUIRE(files_faults.failed != NULL);
            if (strcmp(files_faults.failed, "close") != 0) continue;
            LNV_CHECK_EQ_INT(r, LNV_ERR_IO);
            break;
        }
        /* What group a new file gets is up to the system: that of the process, or (macOS) that of the folder. The old file has
         * the same here, and that is what counts. */
        LNV_REQUIRE(stat(files_in(&fo_folder, "doc"), &doc) == 0);
        /* The old file belongs to somebody else: the new one shall, too. If that is not allowed, then at least to the group;
         * and if that is not allowed either, this group may do no more than everybody. */
        for (at = 1;; ++at) {
            LNV_CHECK(files_set_mode(files_in(&fo_folder, "doc"), 0664u));
            files_faults_reset(at, EPERM);
            files_faults.other_owner = true;
            LNV_CHECK(faulty_fs_write_all(files_in(&fo_folder, "doc"), "6", 1u, T_REPLACE) == LNV_OK || strcmp(files_faults.failed, "fchown") != 0);
            LNV_REQUIRE(files_faults.failed != NULL);
            if (strcmp(files_faults.failed, "fchown") == 0) break;
        }
        LNV_CHECK(files_faults.owner == -1 && files_faults.group == (long)(int)doc.st_gid);
        LNV_CHECK_EQ_U64(files_mode(files_in(&fo_folder, "doc")), 0664u);
        files_faults_reset(at, EPERM);
        files_faults.other_owner = true;
        files_faults.then_fail_at = at + 1;
        files_faults.then_error = EPERM;
        LNV_CHECK_OK(faulty_fs_write_all(files_in(&fo_folder, "doc"), "7", 1u, T_REPLACE));
        LNV_CHECK_EQ_U64(files_mode(files_in(&fo_folder, "doc")), 0644u);
        LNV_CHECK(files_set_mode(files_in(&fo_folder, "doc"), 0604u));      /* the members of the old group are everybody now, and may no more than before */
        files_faults_reset(at, EPERM);
        files_faults.other_owner = true;
        files_faults.then_fail_at = at + 1;
        files_faults.then_error = EPERM;
        LNV_CHECK_OK(faulty_fs_write_all(files_in(&fo_folder, "doc"), "7", 1u, T_REPLACE));
        LNV_CHECK_EQ_U64(files_mode(files_in(&fo_folder, "doc")), 0600u);
        /* Of another user, but in the same group: that is all it takes. */
        LNV_CHECK(files_set_mode(files_in(&fo_folder, "doc"), 0664u));
        files_faults_reset(0, 0u);
        files_faults.other_user = files_faults.no_chown = true;
        LNV_CHECK_OK(faulty_fs_write_all(files_in(&fo_folder, "doc"), "7", 1u, T_REPLACE));
        LNV_CHECK_EQ_U64(files_mode(files_in(&fo_folder, "doc")), 0664u);
        /* Of the same user, but in another group. */
        LNV_CHECK(files_set_mode(files_in(&fo_folder, "doc"), 0664u));
        files_faults_reset(0, 0u);
        files_faults.other_group = files_faults.no_chown = true;
        LNV_CHECK_OK(faulty_fs_write_all(files_in(&fo_folder, "doc"), "7", 1u, T_REPLACE));
        LNV_CHECK_EQ_U64(files_mode(files_in(&fo_folder, "doc")), 0644u);
        /* If nobody knows whose the new file is, it is as if it were in another group. */
        {
            int less = 0;
            for (at = 1;; ++at) {
                LnvResult r;
                LNV_CHECK(files_set_mode(files_in(&fo_folder, "doc"), 0664u));
                files_faults_reset(at, EIO);
                r = faulty_fs_write_all(files_in(&fo_folder, "doc"), "7", 1u, T_REPLACE);
                if (files_faults.failed == NULL) break;
                if (strcmp(files_faults.failed, "fstat") == 0 && r == LNV_OK && files_mode(files_in(&fo_folder, "doc")) == 0644u) ++less;
            }
            LNV_CHECK_EQ_INT(less, 1);
        }
        files_faults_reset(0, 0u);
        files_faults.other_owner = true;
        LNV_CHECK_OK(faulty_fs_write_all(files_in(&fo_folder, "doc"), "8", 1u, T_REPLACE));
        LNV_CHECK(files_faults.owner == (long)(int)doc.st_uid && files_faults.group == (long)(int)doc.st_gid);
    }
#endif
    /* A large file goes to the system in parts: Windows and macOS do not take any size at once. */
    {
        static unsigned char large[2500000], got[2500000];
        size_t k;
        for (k = 0u; k < sizeof(large); ++k) large[k] = (unsigned char)(k * 7u + (k >> 11));
        files_faults_reset(0, 0u);
        LNV_CHECK_OK(faulty_fs_write_all(files_in(&fo_folder, "large"), large, sizeof(large), 0u));
        LNV_CHECK(files_faults.most_written == 1048576u);
        LNV_CHECK(files_read(files_in(&fo_folder, "large"), got, sizeof(got)) == (int64_t)sizeof(large) && memcmp(got, large, sizeof(large)) == 0);
        /* What cannot work is said before anything is written. */
        files_faults_reset(0, 0u);
        LNV_CHECK_EQ_INT(faulty_fs_write_all(files_in(&fo_folder, "large"), large, sizeof(large), 0u), LNV_ERR_ALREADY_EXISTS);
        LNV_CHECK(files_make_dir(files_in(&fo_folder, "taken")));
        LNV_CHECK_EQ_INT(faulty_fs_write_all(files_in(&fo_folder, "taken"), large, sizeof(large), T_REPLACE), LNV_ERR_ALREADY_EXISTS);
        LNV_CHECK(files_faults.most_written == 0u);
    }
    files_faults_reset(0, 0u);
    files_folder_end(&fo_folder);
}

#if defined(__linux__)
/* A POSIX access list as the system stores it: a version, then tag, permissions, id. */
typedef struct FoAce {
    uint16_t tag;       /* 1 owner, 2 a user, 4 the group, 8 another group, 16 the most for all but the owner and everybody, 32 everybody */
    uint16_t may;
    uint32_t id;
} FoAce;

typedef struct FoList {
    uint32_t version;
    FoAce entries[8];
} FoList;

static const char fo_list[] = "system.posix_acl_access", fo_folder_list[] = "system.posix_acl_default";

static bool fo_set_list(const char *path, const char *which, const FoAce *entries, size_t n)
{
    FoList list;
    size_t i;
    list.version = 2u;
    for (i = 0u; i < n; ++i) {
        list.entries[i] = entries[i];
        if (entries[i].tag != 2u && entries[i].tag != 8u) list.entries[i].id = 0xFFFFFFFFu;
    }
    return setxattr(path, which, &list, 4u + n * sizeof(FoAce), 0) == 0;
}

/* How many entries? */
static size_t fo_get_list(const char *path, FoList *out)
{
    const ssize_t n = getxattr(path, fo_list, out, sizeof(*out));
    return n > 4 ? ((size_t)n - 4u) / sizeof(FoAce) : 0u;
}

/* The file itself belongs to them from now on, whatever has this name by then. */
static bool fo_give(const char *path, uid_t user, gid_t group)
{
    const int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    const bool ok = fd >= 0 && fchown(fd, user, group) == 0;
    if (fd >= 0) (void)close(fd);
    return ok;
}

/* What this user may do with the file, as the system decides it; `group2`: another group of the user, or -1. */
static unsigned fo_may(const char *path, long user, long group, long group2)
{
    FoList list;
    struct stat st;
    const size_t n = fo_get_list(path, &list);
    unsigned mask = 7u, groups = 0u;
    bool in_group = false;
    size_t i;
    if (stat(path, &st) != 0) return 0u;
    for (i = 0u; i < n; ++i) {
        if (list.entries[i].tag == 16u) mask = list.entries[i].may;
    }
    if (n == 0u || mask == 0u) {        /* the system does not look at the list then */
        const bool member = (long)st.st_gid == group || (long)st.st_gid == group2;
        return ((unsigned)st.st_mode >> ((long)st.st_uid == user ? 6 : member ? 3 : 0)) & 7u;
    }
    if ((long)st.st_uid == user) return list.entries[0].may;
    for (i = 0u; i < n; ++i) {
        const FoAce *const e = &list.entries[i];
        const long id = e->tag == 4u ? (long)st.st_gid : (long)e->id;
        if (e->tag == 2u && id == user) return e->may & mask;
        if ((e->tag == 4u || e->tag == 8u) && (id == group || id == group2)) {
            groups |= e->may;
            in_group = true;
        }
        if (e->tag == 32u) return in_group ? groups & mask : e->may;
    }
    return 0u;
}

/* The users that are looked at: the owner of the file; the one in the list; a member of its group; one of the group in the list;
 * and one who has nothing to do with it. */
static const struct { long user, group, group2; } fo_users[] = {{1234, 1234, -1}, {2001, 2001, -1}, {2002, 2002, 3000}, {2003, 2003, 4000}, {2005, 2005, -1}};
#define FO_USERS 5

/* Really: opens the file as this user. Only root can do that. */
static unsigned fo_can(const char *path, int who)
{
    int status = 0;
    const pid_t child = fork();
    if (child == 0) {
        const gid_t group2 = (gid_t)fo_users[who].group2;
        unsigned may = 0u;
        int fd;
        if (setgroups(fo_users[who].group2 >= 0 ? 1u : 0u, &group2) != 0 || setgid((gid_t)fo_users[who].group) != 0 || setuid((uid_t)fo_users[who].user) != 0) _exit(99);
        if ((fd = open(path, O_RDONLY | O_CLOEXEC)) >= 0) may |= 4u;
        if (fd >= 0) (void)close(fd);
        if ((fd = open(path, O_WRONLY | O_CLOEXEC)) >= 0) may |= 2u;        /* changes nothing */
        if (fd >= 0) (void)close(fd);
        _exit((int)may);
    }
    LNV_CHECK(child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) != 99);
    return (unsigned)WEXITSTATUS(status);
}

/* Saves as user 2005, who may change what is in the folder, and is in none of the groups. */
static int fo_save_as_other(const char *path)
{
    int status = 0;
    const pid_t child = fork();
    if (child == 0) {
        if (setgroups(0u, NULL) != 0 || setgid(2005) != 0 || setuid(2005) != 0) _exit(99);
        _exit(lnv_fs_write_all(path, "other", 5u, T_REPLACE) == LNV_OK ? 0 : 1);
    }
    return child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

/* Saving a file never gives anybody a right that he did not have; and if nothing is in the way, all of them stay. */
static void test_write_lists(void)
{
    static const struct { unsigned mode; FoAce list[7]; } files[] = {
        {0600u, {{1u, 6u, 0u}, {2u, 4u, 2001u}, {4u, 0u, 0u}, {16u, 4u, 0u}, {32u, 0u, 0u}}},                       /* one user more may read it */
        {0600u, {{1u, 6u, 0u}, {2u, 6u, 2001u}, {4u, 0u, 0u}, {16u, 6u, 0u}, {32u, 0u, 0u}}},
        {0600u, {{1u, 6u, 0u}, {2u, 0u, 2001u}, {4u, 6u, 0u}, {8u, 4u, 4000u}, {16u, 6u, 0u}, {32u, 4u, 0u}}},      /* everybody but this one */
        {0600u, {{1u, 6u, 0u}, {2u, 6u, 2001u}, {4u, 4u, 0u}, {8u, 6u, 4000u}, {16u, 4u, 0u}, {32u, 4u, 0u}}},
        {0600u, {{1u, 4u, 0u}, {4u, 4u, 0u}, {8u, 4u, 4000u}, {16u, 0u, 0u}, {32u, 4u, 0u}}},
        {0600u, {{1u, 4u, 0u}, {2u, 6u, 2001u}, {4u, 6u, 0u}, {16u, 6u, 0u}, {32u, 6u, 0u}}},                       /* the owner less than anybody */
        {0640u, {{0u, 0u, 0u}}},
        {0664u, {{0u, 0u, 0u}}},
        {0604u, {{0u, 0u, 0u}}},                                                                                /* the group may less than everybody */
        {0600u, {{0u, 0u, 0u}}}};
    static const FoAce folder[] = {{1u, 7u, 0u}, {2u, 7u, 2001u}, {4u, 7u, 0u}, {16u, 7u, 0u}, {32u, 4u, 0u}};   /* for all new files */
    FilesFolder f;
    size_t i, n, k;
    int with_folder, at, who;
    LNV_REQUIRE(files_folder_begin(&f, "lists"));
    LNV_CHECK(files_set_mode(f.path, 0777u) && files_put(files_in(&f, "doc"), fo_old));
    if (!fo_set_list(files_in(&f, "doc"), fo_list, files[0].list, 5u)) {
        printf("  SKIP: no access lists here\n");
        files_folder_end(&f);
        return;
    }
    for (with_folder = 0; with_folder < 2; ++with_folder) {
        for (i = 0u; i < LNV_ARRAY_COUNT(files); ++i) {
            const char *const doc = files_in(&f, "doc");
            unsigned before[FO_USERS], can[FO_USERS], all = (files[i].mode >> 3) & files[i].mode & 7u;
            FoList old_list, new_list;
            struct stat old, now;
            for (n = 0u; n < 7u && files[i].list[n].tag != 0u; ++n) {}
            /* What the group and everybody get if the list cannot stay: nothing that any of those in it may not do. */
            for (k = 1u, all = n > 0u ? 7u : all; k < n; ++k) all &= files[i].list[k].may;
            /* -3: everything works; -2: as root, saved by somebody else; -1: the new file is in another group, and that cannot be
             * changed; then each call fails, with two errors. */
            for (at = -3; ; ++at) {
                LnvResult r = LNV_OK;
                (void)removexattr(f.path, fo_folder_list);
                (void)files_remove(doc);
                LNV_CHECK(files_put(doc, fo_old) && files_set_mode(doc, files[i].mode) && (!files_is_root() || fo_give(doc, 1234u, 3000u)));
                LNV_CHECK(n == 0u || fo_set_list(doc, fo_list, files[i].list, n));
                LNV_CHECK(with_folder == 0 || fo_set_list(f.path, fo_folder_list, folder, 5u));
                LNV_CHECK(stat(doc, &old) == 0 && fo_get_list(doc, &old_list) == n);
                for (who = 0; who < FO_USERS; ++who) {
                    before[who] = fo_may(doc, fo_users[who].user, fo_users[who].group, fo_users[who].group2);
                    can[who] = files_is_root() && at < 0 ? fo_can(doc, who) : before[who] & 6u;
                    LNV_CHECK_EQ_U64(can[who], before[who] & 6u);
                }
                files_faults_reset(at >= 0 ? at / 2 + 1 : 0, at % 2 == 0 ? EPERM : ERANGE);
                if (at == -2) {
                    if (!files_is_root()) continue;
                    LNV_CHECK_EQ_INT(fo_save_as_other(doc), 0);
                } else {
                    files_faults.other_owner = files_faults.no_chown = at == -1;
                    r = faulty_fs_write_all(doc, fo_new, sizeof(fo_new) - 1u, T_REPLACE);
                }
                LNV_CHECK(stat(doc, &now) == 0 && files_has(doc, r != LNV_OK ? fo_old : at == -2 ? "other" : fo_new));
                k = fo_get_list(doc, &new_list);
                if (at == -1 || (files_faults.failed != NULL && strcmp(files_faults.failed, "fsetxattr") == 0)) {
                    LNV_CHECK_OK(r);
                    LNV_CHECK(k == 0u && (now.st_mode & 0777u) == ((old.st_mode & 0700u) | (all << 3) | all));
                }
                if (at == -3) {
                    LNV_CHECK_OK(r);
                    LNV_CHECK(now.st_mode == old.st_mode && now.st_uid == old.st_uid && now.st_gid == old.st_gid);
                    LNV_CHECK(k == n && memcmp(&new_list, &old_list, n == 0u ? 0u : 4u + n * sizeof(FoAce)) == 0);
                }
                for (who = 0; who < FO_USERS; ++who) {
                    const unsigned after = fo_may(doc, fo_users[who].user, fo_users[who].group, fo_users[who].group2);
                    /* The old owner could have changed the permissions at any time. */
                    if ((after & ~before[who]) != 0u && (long)now.st_uid != fo_users[who].user && (long)old.st_uid != fo_users[who].user) {
                        lnv_test_failf(__FILE__, __LINE__, "file %u, folder %d, step %d (%s failed): user %d had %o and has %o", (unsigned)i, with_folder, at,
                                       files_faults.failed != NULL ? files_faults.failed : "nothing", who, before[who], after);
                    }
                    if (files_is_root() && at < 0) LNV_CHECK_EQ_U64(fo_can(doc, who), after & 6u);
                }
                if (at >= 0 && files_faults.failed == NULL) break;
            }
        }
    }
    /* A list that has no room, or that cannot be read: only the owner is left. */
    (void)removexattr(f.path, fo_folder_list);
    for (at = 1;; ++at) {
        const char *const doc = files_in(&f, "doc");
        LnvResult saved;
        (void)files_remove(doc);
        LNV_CHECK(files_put(doc, fo_old) && files_set_mode(doc, 0644u) && fo_set_list(doc, fo_list, files[2].list, 6u));
        files_faults_reset(at, ERANGE);
        saved = faulty_fs_write_all(doc, fo_new, 1u, T_REPLACE);
        LNV_REQUIRE(files_faults.failed != NULL);
        if (strcmp(files_faults.failed, "lgetxattr") != 0) continue;
        LNV_CHECK_OK(saved);
        LNV_CHECK_EQ_U64(files_mode(doc), 0600u);
        break;
    }
    /* On a file system without lists nothing is taken away. */
    for (i = 0u; i < 3u; ++i) {
        static const struct { int error; const char *call; } none[] = {{ENOTSUP, "lgetxattr"}, {ENOSYS, "lgetxattr"}, {ENODATA, "fremovexattr"}};
        for (at = 1;; ++at) {
            const char *const doc = files_in(&f, "doc");
            LnvResult saved;
            (void)files_remove(doc);
            LNV_CHECK(files_put(doc, fo_old) && files_set_mode(doc, 0664u));
            files_faults_reset(at, (uint32_t)none[i].error);
            saved = faulty_fs_write_all(doc, fo_new, 1u, T_REPLACE);
            LNV_REQUIRE(files_faults.failed != NULL);
            if (strcmp(files_faults.failed, none[i].call) != 0) continue;
            LNV_CHECK_OK(saved);
            LNV_CHECK_EQ_U64(files_mode(doc), 0664u);
            break;
        }
    }
    /* A new file gets what the folder says, unless it is private. */
    LNV_CHECK(fo_set_list(f.path, fo_folder_list, folder, 5u));
    LNV_CHECK_OK(lnv_fs_write_all(files_in(&f, "open"), "1", 1u, 0u));
    LNV_CHECK_OK(lnv_fs_write_all(files_in(&f, "private"), "1", 1u, LNV_FS_PRIVATE));
    LNV_CHECK_EQ_U64(fo_may(files_in(&f, "open"), 2001, 2001, -1), 6u);
    LNV_CHECK_EQ_U64(fo_may(files_in(&f, "private"), 2001, 2001, -1), 0u);
    files_faults_reset(0, 0u);
    files_folder_end(&f);
}
#endif

/* As in os_path.h; see files_faults.h. */
LnvResult faulty_file_save_open_(LnvFileSave_ *save, const LnvOsChar_ *target, unsigned mode);
void faulty_file_save_write_(LnvFileSave_ *save, const void *data, size_t size);
LnvResult faulty_file_save_written_(LnvFileSave_ *save);
LnvResult faulty_file_save_end_(LnvFileSave_ *save, const LnvOsChar_ *target, bool replace);

/* Saving in parts, for what is not in memory in one piece. The first error counts, and nothing after it makes that good. */
static void test_write_parts(void)
{
    static const LnvResult results[] = {LNV_ERR_NO_SPACE, LNV_ERR_IO};
#if defined(_WIN32)
    static const uint32_t full = ERROR_DISK_FULL, broken = ERROR_GEN_FAILURE;
    static const char write_name[] = "WriteFile";
#else
    static const uint32_t full = ENOSPC, broken = EIO;
    static const char write_name[] = "write";
#endif
    static LnvOsChar_ target[LNV_OS_PATH_CHARS_];
    LnvFileSave_ save;
    FilesFolder f;
    int nth, at, both = 0;
    LNV_REQUIRE(files_folder_begin(&f, "parts"));
    LNV_REQUIRE(lnv_os_path_(files_in(&f, "doc"), target) == LNV_OK);
    files_faults_reset(0, 0u);
    LNV_CHECK_OK(faulty_file_save_open_(&save, target, 0600u));
    LNV_CHECK_OK(faulty_file_save_written_(&save));
    LNV_CHECK(!files_exists(files_in(&f, "doc")) && files_count(f.path) == 1);
    LNV_CHECK_OK(faulty_file_save_end_(&save, target, false));
    LNV_CHECK(files_has(files_in(&f, "doc"), ""));
    for (nth = 0; nth < 4; ++nth) {         /* this part cannot be written, or, 0, all of them can; and then something else fails */
        for (at = 0;; ++at) {
            LnvResult r;
            LNV_CHECK(files_put(files_in(&f, "doc"), "old"));
            files_faults_reset(at, broken);
            files_faults.fail_name = nth > 0 ? write_name : NULL;
            files_faults.fail_nth = nth;
            files_faults.fail_error = full;
            r = faulty_file_save_open_(&save, target, 0600u);
            if (r == LNV_OK) {
                const bool later = nth > 0 && at > files_faults.calls + nth;        /* after that part */
                faulty_file_save_write_(&save, "one", 3u);
                faulty_file_save_write_(&save, "", 0u);
                faulty_file_save_write_(&save, "two", 3u);
                faulty_file_save_write_(&save, "three", 5u);
                r = faulty_file_save_written_(&save);
                LNV_CHECK(nth == 0 || (at != 0 && !later) || r == LNV_ERR_NO_SPACE);
                LNV_CHECK(r == LNV_OK || r == results[0] || r == results[1]);
                if (nth > 0 && r == LNV_ERR_NO_SPACE && at > 0) ++both;
                LNV_CHECK(files_has(files_in(&f, "doc"), "old") && files_count(f.path) >= (r == LNV_OK ? 2 : 1));
                LNV_CHECK(files_count(f.path) <= (r == LNV_OK ? 2 : 1 + fo_left()));
                if (r == LNV_OK) r = faulty_file_save_end_(&save, target, true);
                LNV_CHECK(files_has(files_in(&f, "doc"), r == LNV_OK ? "onetwothree" : "old") || files_faults.failed != NULL);
            }
            LNV_CHECK(files_faults.open == 0 && (at > 0 || nth > 0 || r == LNV_OK));
            if (at > files_faults.calls) break;
            if (files_count(f.path) != 1) LNV_CHECK(files_faults.failed != NULL && files_remove(f.path) && files_make_dir(f.path));      /* it could not be deleted */
        }
    }
    LNV_CHECK(both > 0);
    files_faults_reset(0, 0u);
    files_folder_end(&f);
}

static void test_write_all(void)
{
    static char text[FILES_PATH_MAX], other[FILES_PATH_MAX], name[1100], big[3u << 20], back[3u << 20];
    FilesFolder f;
    size_t i;
    LNV_REQUIRE(files_folder_enter(&f, "write"));
    LNV_CHECK_OK(lnv_fs_write_all(files_in(&f, "a"), "one", 3u, 0u));
    LNV_CHECK(files_has(files_in(&f, "a"), "one"));
    LNV_CHECK_EQ_INT(lnv_fs_write_all(files_in(&f, "a"), "two", 3u, 0u), LNV_ERR_ALREADY_EXISTS);
    LNV_CHECK(files_has(files_in(&f, "a"), "one"));
    LNV_CHECK_OK(lnv_fs_write_all(files_in(&f, "a"), "two", 3u, T_REPLACE));
    LNV_CHECK_OK(lnv_fs_write_all(files_in(&f, "a"), "two+", 4u, T_REPLACE | T_FOLLOW));
    LNV_CHECK(files_has(files_in(&f, "a"), "two+"));
    LNV_CHECK_OK(lnv_fs_write_all(files_in(&f, "a"), NULL, 0u, T_REPLACE));
    LNV_CHECK(files_has(files_in(&f, "a"), ""));
    LNV_CHECK(files_make_dir(files_in(&f, "dir")));
    LNV_CHECK_EQ_INT(lnv_fs_write_all(files_in(&f, "dir"), "x", 1u, T_REPLACE | T_FOLLOW), LNV_ERR_ALREADY_EXISTS);
    LNV_CHECK_EQ_INT(lnv_fs_write_all(files_in(&f, "no/b"), "x", 1u, T_REPLACE), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(lnv_fs_write_all(files_in(&f, "a/b"), "x", 1u, T_REPLACE), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(files_count(f.path), 2);

    /* More than one piece. */
    for (i = 0u; i < sizeof(big); ++i) big[i] = (char)(i * 2654435761u >> 24);
    LNV_CHECK_OK(lnv_fs_write_all(files_in(&f, "big"), big, sizeof(big), T_REPLACE));
    LNV_CHECK(files_read(files_in(&f, "big"), back, sizeof(back)) == (int64_t)sizeof(big) && memcmp(big, back, sizeof(big)) == 0);

    /* Long paths. */
    LNV_CHECK(files_make_long(files_in(&f, "dir"), 600u, text, sizeof(text) - 10u));
    memcpy(name, text, strlen(text) + 1u);
    (void)snprintf(text + strlen(text), 10u, "/new");
    files_faults_reset(0, 0u);
    files_faults.before = fo_look_at_temp;
    fo_target_folder = name;
    fo_temps = 0;
    LNV_CHECK_OK(faulty_fs_write_all(text, "1", 1u, 0u));
    LNV_CHECK_EQ_INT(fo_temps, 1);
    files_faults_reset(0, 0u);
    LNV_CHECK_OK(lnv_fs_write_all(text, "22", 2u, T_REPLACE | T_FOLLOW));
    LNV_CHECK(files_has(text, "22"));

    /* The longest names there are. That of the temporary file is not longer, and not cut inside a character. */
    LNV_CHECK(files_make_dir(files_in(&f, "names")));
    (void)snprintf(text, sizeof(text), "%s", files_in(&f, "names"));
    memcpy(other, text, strlen(text) + 1u);
    fo_target_folder = other;
    fo_temps = 0;
    for (i = 0u; i < 4u; ++i) {
        /* 255 UTF-16 units on Windows, 255 bytes elsewhere: x..., then characters of 4 bytes (or 2 units). */
#if defined(_WIN32)
        const size_t limit = 255u, unit = 2u;
#else
        const size_t limit = 255u, unit = 4u;
#endif
        size_t used = 0u, n = 0u;
        for (; used < limit - unit * 60u + i; ++used) name[n++] = 'x';
        for (; used + unit <= limit; used += unit) {
            memcpy(name + n, "\xF0\x9F\x8E\xB5", 4u);
            n += 4u;
        }
        name[n] = '\0';
        (void)snprintf(text, sizeof(text), "%s/names/%s", f.path, name);
        files_faults_reset(0, 0u);
        files_faults.before = fo_look_at_temp;
        LNV_CHECK_OK(faulty_fs_write_all(text, "a", 1u, 0u));
        LNV_CHECK_OK(faulty_fs_write_all(text, "ab", 2u, T_REPLACE));
        LNV_CHECK(files_has(text, "ab"));
    }
    LNV_CHECK_EQ_INT(fo_temps, 8);
    LNV_CHECK_EQ_INT(files_count(files_in(&f, "names")), 4);
    files_faults_reset(0, 0u);
    /* A few bytes more. Not every file system counts bytes (APFS: characters), so it can work; then as always. */
    (void)snprintf(text, sizeof(text), "%s/names/%sxxxxx", f.path, name);
    if (lnv_fs_write_all(text, "a", 1u, 0u) == LNV_OK) {
        LNV_CHECK_OK(lnv_fs_write_all(text, "ab", 2u, T_REPLACE));
        LNV_CHECK(files_has(text, "ab") && files_remove(text));
    }
    LNV_CHECK_EQ_INT(files_count(files_in(&f, "names")), 4);
    /* And far too long. */
    memset(name, 'x', 300u);
    name[300] = '\0';
    (void)snprintf(text, sizeof(text), "%s/names/%s", f.path, name);
    LNV_CHECK(lnv_fs_write_all(text, "a", 1u, 0u) != LNV_OK && files_count(files_in(&f, "names")) == 4);

    LNV_CHECK_EQ_INT(lnv_fs_write_all(NULL, "x", 1u, 0u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_fs_write_all("", "x", 1u, 0u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_fs_write_all(files_in(&f, "z"), NULL, 1u, 0u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_fs_write_all(files_in(&f, "z"), "x", 1u, LNV_FS_PARENTS), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(!files_exists(files_in(&f, "z")));
#if defined(_WIN32)
    LNV_CHECK_EQ_INT(lnv_fs_write_all(files_in(&f, "NUL"), "x", 1u, T_REPLACE), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_fs_write_all(files_in(&f, "a:b"), "x", 1u, T_REPLACE), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_fs_write_all(files_in(&f, "a."), "x", 1u, T_REPLACE), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(files_set_hidden(files_in(&f, "a")));
    LNV_CHECK_OK(lnv_fs_write_all(files_in(&f, "a"), "h", 1u, T_REPLACE));
    LNV_CHECK(files_has(files_in(&f, "a"), "h") && files_is_hidden(files_in(&f, "a")));
    LNV_CHECK_OK(lnv_fs_write_all(files_in(&f, "big"), "h", 1u, T_REPLACE));
    LNV_CHECK(!files_is_hidden(files_in(&f, "big")));
#else
    {
        const mode_t mask = umask(027);
        LNV_CHECK_OK(lnv_fs_write_all(files_in(&f, "m"), "x", 1u, 0u));
        LNV_CHECK_EQ_U64(files_mode(files_in(&f, "m")), 0640u);
        LNV_CHECK_OK(lnv_fs_write_all(files_in(&f, "p"), "x", 1u, LNV_FS_PRIVATE));
        LNV_CHECK_EQ_U64(files_mode(files_in(&f, "p")), 0600u);
        LNV_CHECK(files_set_mode(files_in(&f, "m"), 0666u));
        LNV_CHECK_OK(lnv_fs_write_all(files_in(&f, "m"), "y", 1u, T_REPLACE | LNV_FS_PRIVATE));
        LNV_CHECK_EQ_U64(files_mode(files_in(&f, "m")), 0666u);
        LNV_CHECK(files_set_mode(files_in(&f, "p"), 04755u));       /* writing takes this one away, unless root does it */
        (void)files_set_mode(files_in(&f, "p"), 05755u);            /* but not this one; some systems do not let everybody set it */
        LNV_CHECK_OK(lnv_fs_write_all(files_in(&f, "p"), "y", 1u, T_REPLACE));
        LNV_CHECK_EQ_U64(files_mode(files_in(&f, "p")), 0755u);     /* it was allowed to run as its owner; not with new contents */
        (void)umask(mask);
        if (files_can_make_pipe(f.path)) {
            LNV_CHECK(files_make_pipe(files_in(&f, "pipe")));
            LNV_CHECK_EQ_INT(lnv_fs_write_all(files_in(&f, "pipe"), "x", 1u, T_REPLACE), LNV_ERR_ALREADY_EXISTS);
        }
        LNV_CHECK_OK(lnv_fs_write_all(files_in(&f, "NUL"), "x", 1u, 0u));
    }
#endif
    LNV_CHECK(files_folder_leave(&f));
}

#if !defined(_WIN32)
/* Where the link "to_real" leads, there is another link all at once. */
static void fo_link_comes(int call, const char *name)
{
    LNV_UNUSED(name);
    if (call != fo_other_at) return;
    LNV_CHECK(files_symlink("other", files_in(&fo_folder, "new"), false) && files_rename(files_in(&fo_folder, "new"), files_in(&fo_folder, "real")));
}
#endif

static void test_write_links(void)
{
    static char text[FILES_PATH_MAX];
    FilesFolder f;
    LNV_REQUIRE(files_folder_enter(&f, "links"));
    LNV_CHECK(files_make_dir(files_in(&f, "dir")) && files_make_dir(files_in(&f, "dir/in")) && files_put(files_in(&f, "dir/doc"), fo_old));
    (void)snprintf(text, sizeof(text), "%s/dir/doc", f.path);
    if (!files_symlink(text, files_in(&f, "abs"), false)) {
        printf("  SKIP: no right to make symbolic links\n");
        LNV_CHECK(files_folder_leave(&f));
        return;
    }
    LNV_CHECK(files_symlink("../doc", files_in(&f, "dir/in/rel"), false) && files_symlink("dir/in/rel", files_in(&f, "chain"), false));
    LNV_CHECK_OK(lnv_fs_write_all(files_in(&f, "abs"), "1", 1u, T_REPLACE | T_FOLLOW));
    LNV_CHECK(files_has(files_in(&f, "dir/doc"), "1") && files_is_link(files_in(&f, "abs")));
    LNV_CHECK_OK(lnv_fs_write_all(files_in(&f, "chain"), "2", 1u, T_REPLACE | T_FOLLOW));
    LNV_CHECK(files_has(files_in(&f, "dir/doc"), "2") && files_is_link(files_in(&f, "chain")) && files_is_link(files_in(&f, "dir/in/rel")));
    LNV_CHECK_EQ_INT(lnv_fs_write_all(files_in(&f, "chain"), "3", 1u, T_FOLLOW), LNV_ERR_ALREADY_EXISTS);
    LNV_CHECK_EQ_INT(lnv_fs_write_all(files_in(&f, "chain"), "3", 1u, 0u), LNV_ERR_ALREADY_EXISTS);
    LNV_CHECK_EQ_INT(files_count(files_in(&f, "dir")), 2);

    /* The file is gone, the links are not: it is made where they lead. */
    LNV_CHECK(files_remove(files_in(&f, "dir/doc")));
    LNV_CHECK_OK(lnv_fs_write_all(files_in(&f, "chain"), "4", 1u, T_FOLLOW));
    LNV_CHECK(files_has(files_in(&f, "dir/doc"), "4") && files_is_link(files_in(&f, "chain")) && files_is_link(files_in(&f, "dir/in/rel")));
    /* The same through a folder that is a link: ".." goes up from where the link is. */
    LNV_CHECK(files_make_dir(files_in(&f, "far")) && files_make_dir(files_in(&f, "far/away")));
    LNV_CHECK(files_symlink("../../dir/in", files_in(&f, "far/away/in"), true) && files_remove(files_in(&f, "dir/doc")));
    LNV_CHECK_OK(lnv_fs_write_all(files_in(&f, "far/away/in/rel"), "5", 1u, T_FOLLOW));
    LNV_CHECK(files_has(files_in(&f, "dir/doc"), "5") && files_count(files_in(&f, "far/away")) == 1);

    /* To a folder; in a circle; to a folder that is missing. The links stay. */
    LNV_CHECK(files_symlink("dir", files_in(&f, "to_dir"), true));
    LNV_CHECK_EQ_INT(lnv_fs_write_all(files_in(&f, "to_dir"), "6", 1u, T_REPLACE | T_FOLLOW), LNV_ERR_ALREADY_EXISTS);
    LNV_CHECK(files_symlink("c2", files_in(&f, "c1"), false) && files_symlink("c1", files_in(&f, "c2"), false));
    LNV_CHECK_EQ_INT(lnv_fs_write_all(files_in(&f, "c1"), "6", 1u, T_REPLACE | T_FOLLOW), LNV_ERR_NOT_FOUND);
    LNV_CHECK(files_symlink("no/doc", files_in(&f, "lost"), false));
    LNV_CHECK_EQ_INT(lnv_fs_write_all(files_in(&f, "lost"), "6", 1u, T_REPLACE | T_FOLLOW), LNV_ERR_NOT_FOUND);
    LNV_CHECK(files_is_link(files_in(&f, "to_dir")) && files_is_link(files_in(&f, "c1")) && files_is_link(files_in(&f, "c2")) && files_is_link(files_in(&f, "lost")));
#if !defined(__APPLE__)
    /* A target that is too long together with the folder it starts from. */
    {
        static char target[4041], link[FILES_PATH_MAX];
        size_t i;
        memset(target, 'x', sizeof(target) - 1u);
        for (i = 40u; i < sizeof(target) - 1u; i += 40u) target[i] = '/';
        LNV_CHECK(files_make_dir(files_in(&f, "long")) && files_make_long(files_in(&f, "long"), strlen(f.path) + 100u, link, sizeof(link) - 6u));
        (void)snprintf(link + strlen(link), 6u, "/link");
        LNV_CHECK(files_symlink(target, link, false));
        LNV_CHECK_EQ_INT(lnv_fs_write_all(link, "6", 1u, T_REPLACE | T_FOLLOW), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK(files_is_link(link));
    }
#endif
    LNV_CHECK_OK(lnv_fs_write_all(files_in(&f, "c1"), "7", 1u, T_REPLACE));
    LNV_CHECK(!files_is_link(files_in(&f, "c1")) && files_has(files_in(&f, "c1"), "7"));
    {
        /* The settings store asks this directly. */
        static char longer[LNV_FS_MAX_PATH_BYTES + 2u], real[LNV_FS_MAX_PATH_BYTES + 1u];
        bool is_link = true;
        memset(longer, 'n', sizeof(longer) - 1u);
        LNV_CHECK_EQ_INT(lnv_os_resolve_(longer, lnv_os_path_, real, &is_link), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK(!is_link);
        LNV_CHECK_OK(lnv_os_resolve_(files_in(&f, "dir/doc"), lnv_os_path_, real, &is_link));
        LNV_CHECK(!is_link && strcmp(real, files_in(&f, "dir/doc")) == 0);
    }
#if !defined(_WIN32)
    LNV_CHECK_EQ_U64(files_mode(files_in(&f, "c1")) & 0111u, 0u);       /* a link may do everything, this is a new file */
#endif
#if defined(_WIN32)
    {
        /* Nothing is there, and the target names the volume by its id. Without what is in front it would be a relative path. */
        WCHAR root[8], volume[64];
        char utf8[64], target[600];
        LnvContext *ctx = NULL;
        LnvSettings *s = NULL;
        size_t i;
        for (i = 0u; i < 2u; ++i) root[i] = (WCHAR)(unsigned char)f.path[i];
        root[2] = L'\\';
        root[3] = 0;
        LNV_REQUIRE(f.path[1] == ':' && GetVolumeNameForVolumeMountPointW(root, volume, 64u));
        LNV_REQUIRE(WideCharToMultiByte(CP_UTF8, 0, volume, -1, utf8, 64, NULL, NULL) > 5);
        (void)snprintf(target, sizeof(target), "\\??\\%s%s/dir/by_id", utf8 + 4, f.path + 3);       /* "\\?\Volume{...}\" */
        for (i = 0u; target[i] != '\0'; ++i) {
            if (target[i] == '/') target[i] = '\\';
        }
        LNV_CHECK(files_symlink_raw(target, false, files_in(&f, "by_id")));
        LNV_CHECK_EQ_INT(lnv_fs_write_all(files_in(&f, "by_id"), "8", 1u, T_REPLACE | T_FOLLOW), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(files_is_link(files_in(&f, "by_id")) && !files_exists(files_in(&f, "dir/by_id")));
        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_settings_create(ctx, NULL, &s) == LNV_OK);
        LNV_CHECK_OK(lnv_settings_set_i64(s, LNV_SETTINGS_LAYER_USER, "a", 1));
        LNV_CHECK_OK(lnv_settings_save_file(s, LNV_SETTINGS_LAYER_USER, files_in(&f, "by_id")));
        LNV_CHECK(files_is_link(files_in(&f, "by_id")) && files_exists(files_in(&f, "dir/by_id")));
        LNV_CHECK_EQ_INT(files_count(files_in(&f, "dir")), 3);
        lnv_settings_destroy(s);
        lnv_context_destroy(ctx);
        /* Now that it is there, the system knows a better name. */
        LNV_CHECK_OK(lnv_fs_write_all(files_in(&f, "by_id"), "8", 1u, T_REPLACE | T_FOLLOW));
        LNV_CHECK(files_has(files_in(&f, "dir/by_id"), "8") && files_is_link(files_in(&f, "by_id")));
        /* Some drivers do not know the final path of a file. Then the links are followed one by one. */
        files_faults_reset(0, 0u);
        files_faults.no_final_paths = true;
        LNV_CHECK_OK(faulty_fs_write_all(files_in(&f, "abs"), "9", 1u, T_REPLACE | T_FOLLOW));
        LNV_CHECK(files_is_link(files_in(&f, "abs")) && files_has(files_in(&f, "dir/doc"), "9"));
        LNV_CHECK_OK(faulty_fs_write_all(files_in(&f, "far/away/in/rel"), "10", 2u, T_REPLACE | T_FOLLOW));
        LNV_CHECK(files_is_link(files_in(&f, "dir/in/rel")) && files_has(files_in(&f, "dir/doc"), "10"));
        LNV_CHECK(files_faults.open == 0);
        /* A junction is no link to a file, even if it leads nowhere: it is not replaced. */
        LNV_CHECK(files_make_dir(files_in(&f, "gone")) && files_junction(files_in(&f, "gone"), files_in(&f, "jun")));
        LNV_CHECK_EQ_INT(lnv_fs_write_all(files_in(&f, "jun"), "9", 1u, T_REPLACE | T_FOLLOW), LNV_ERR_ALREADY_EXISTS);
        LNV_CHECK(files_remove(files_in(&f, "gone")));
        LNV_CHECK_EQ_INT(lnv_fs_write_all(files_in(&f, "jun"), "9", 1u, T_REPLACE | T_FOLLOW), LNV_ERR_NOT_FOUND);
        LNV_CHECK(files_is_link(files_in(&f, "jun")) && !files_exists(files_in(&f, "gone")));
        /* The same if a link leads there, or to a link that only some other program can follow. */
        LNV_CHECK(files_junction(files_in(&f, "dir"), files_in(&f, "jun2")) && files_put(files_in(&f, "marked"), "marked"));
        LNV_CHECK(files_mark_link(files_in(&f, "marked"), true) && files_is_link(files_in(&f, "marked")));
        LNV_CHECK(files_symlink(".", files_in(&f, "dir/here"), false) && files_symlink("..\\jun2", files_in(&f, "dir/back"), false));
        for (i = 0u; i < 16u; ++i) {
            static const struct { const char *target, *link, *there; } ways[] = {
                {"jun", "to_link", "jun"}, {"jun2", "to_link", "jun2"}, {"marked", "to_link", "marked"}, {NULL, "jun2/here", "jun2"}, {NULL, "jun2/back", "jun2"}};
            const size_t way = i / 3u;
            LnvResult saved;
            int names;
            if (i == 15u) break;
            if (ways[way].target != NULL) LNV_CHECK(files_symlink(ways[way].target, files_in(&f, "to_link"), i % 3u == 1u));
            names = files_count(f.path);
            if (i % 3u != 2u) {
                saved = lnv_fs_write_all(files_in(&f, ways[way].link), "9", 1u, T_REPLACE | T_FOLLOW);
                if (saved != LNV_ERR_ALREADY_EXISTS) lnv_test_failf(__FILE__, __LINE__, "way %u: %s", (unsigned)way, lnv_result_name(saved));
            } else {
                LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
                LNV_REQUIRE(lnv_settings_create(ctx, NULL, &s) == LNV_OK);
                LNV_CHECK_OK(lnv_settings_set_i64(s, LNV_SETTINGS_LAYER_USER, "a", 1));
                LNV_CHECK_EQ_INT(lnv_settings_save_file(s, LNV_SETTINGS_LAYER_USER, files_in(&f, ways[way].link)), LNV_ERR_IO);
                lnv_settings_destroy(s);
                lnv_context_destroy(ctx);
            }
            LNV_CHECK(files_is_link(files_in(&f, ways[way].there)) && files_is_link(files_in(&f, ways[way].link)) && files_count(f.path) == names);
            if (ways[way].target != NULL) LNV_CHECK(files_remove(files_in(&f, "to_link")));
        }
        LNV_CHECK(files_mark_link(files_in(&f, "marked"), false) && files_has(files_in(&f, "marked"), "marked"));
        LNV_CHECK(files_has(files_in(&f, "dir/doc"), "10") && files_remove(files_in(&f, "jun2")));
        files_faults_reset(0, 0u);
    }
#else
    /* That link may be somebody else's: it stays if we see it, and what it leads to stays in any case. */
    {
        int seen = 0, i;
        for (i = 1; i < 40; ++i) {
            LnvResult r;
            LNV_REQUIRE(files_folder_begin(&fo_folder, "comes"));
            LNV_CHECK(files_put(files_in(&fo_folder, "real"), "real") && files_put(files_in(&fo_folder, "other"), "other"));
            LNV_CHECK(files_symlink("real", files_in(&fo_folder, "to_real"), false));
            files_faults_reset(0, 0u);
            files_faults.before = fo_link_comes;
            fo_other_at = i;
            r = faulty_fs_write_all(files_in(&fo_folder, "to_real"), "new", 3u, T_REPLACE | T_FOLLOW);
            files_faults.before = NULL;
            if (r == LNV_ERR_ALREADY_EXISTS) {
                LNV_CHECK(files_is_link(files_in(&fo_folder, "real")) && files_has(files_in(&fo_folder, "other"), "other"));
                ++seen;
            } else {
                LNV_CHECK_OK(r);
            }
            LNV_CHECK(files_has(files_in(&fo_folder, "to_real"), "other") || (r == LNV_OK && files_has(files_in(&fo_folder, "to_real"), "new")));
            files_folder_end(&fo_folder);
            if (files_faults.calls < i) break;
        }
        LNV_CHECK(seen > 0 && i < 40);
        files_faults_reset(0, 0u);
    }
#endif
    LNV_CHECK(files_folder_leave(&f));
}

/* [KI-1208] Replacing directory symlinks and junctions with LNV_FS_REPLACE (without FOLLOW_LINKS)
 * replaces only the link itself, leaving the target folder and its contents untouched; real folders
 * (including non-link reparse folders on Windows) still return LNV_ERR_ALREADY_EXISTS. */
static void test_write_replace_dir_links(void)
{
    static const char k_doc[] = "keep every byte intact!";
    static const char k_inner[] = "nested bytes";
    FilesFolder f;
    char buf[64];

    LNV_REQUIRE(files_folder_enter(&f, "repdirl"));
    LNV_REQUIRE(files_make_dir(files_in(&f, "dir")) &&
                files_make_dir(files_in(&f, "dir/sub")) &&
                files_write(files_in(&f, "dir/doc"), k_doc, sizeof(k_doc) - 1u) &&
                files_write(files_in(&f, "dir/sub/inner"), k_inner, sizeof(k_inner) - 1u));

    /* 1. Junction (POSIX: symlink) to dir. */
    LNV_REQUIRE(files_junction(files_in(&f, "dir"), files_in(&f, "jun")));
    LNV_CHECK_EQ_INT(lnv_fs_write_all(files_in(&f, "jun"), "no", 2u, 0u), LNV_ERR_ALREADY_EXISTS);
    LNV_CHECK_EQ_INT(lnv_fs_write_all(files_in(&f, "jun"), "no", 2u, T_REPLACE | T_FOLLOW), LNV_ERR_ALREADY_EXISTS);
    LNV_CHECK(files_is_link(files_in(&f, "jun")));
    LNV_CHECK_OK(lnv_fs_write_all(files_in(&f, "jun"), "replaced_j", 10u, T_REPLACE));
    LNV_CHECK(!files_is_link(files_in(&f, "jun")) && files_has(files_in(&f, "jun"), "replaced_j"));
    LNV_CHECK_EQ_INT(files_count(files_in(&f, "dir")), 2);
    LNV_CHECK_EQ_INT((int)files_read(files_in(&f, "dir/doc"), buf, sizeof(buf)), (int)(sizeof(k_doc) - 1u));
    LNV_CHECK(memcmp(buf, k_doc, sizeof(k_doc) - 1u) == 0);
    LNV_CHECK_EQ_INT((int)files_read(files_in(&f, "dir/sub/inner"), buf, sizeof(buf)), (int)(sizeof(k_inner) - 1u));
    LNV_CHECK(memcmp(buf, k_inner, sizeof(k_inner) - 1u) == 0);

    /* 2. Directory symbolic link to dir. */
    if (files_symlink("dir", files_in(&f, "sym_dir"), true)) {
        LNV_CHECK_EQ_INT(lnv_fs_write_all(files_in(&f, "sym_dir"), "no", 2u, 0u), LNV_ERR_ALREADY_EXISTS);
        LNV_CHECK_EQ_INT(lnv_fs_write_all(files_in(&f, "sym_dir"), "no", 2u, T_REPLACE | T_FOLLOW), LNV_ERR_ALREADY_EXISTS);
        LNV_CHECK(files_is_link(files_in(&f, "sym_dir")));
        LNV_CHECK_OK(lnv_fs_write_all(files_in(&f, "sym_dir"), "replaced_s", 10u, T_REPLACE));
        LNV_CHECK(!files_is_link(files_in(&f, "sym_dir")) && files_has(files_in(&f, "sym_dir"), "replaced_s"));
        LNV_CHECK_EQ_INT(files_count(files_in(&f, "dir")), 2);
        LNV_CHECK_EQ_INT((int)files_read(files_in(&f, "dir/doc"), buf, sizeof(buf)), (int)(sizeof(k_doc) - 1u));
        LNV_CHECK(memcmp(buf, k_doc, sizeof(k_doc) - 1u) == 0);
        LNV_CHECK_EQ_INT((int)files_read(files_in(&f, "dir/sub/inner"), buf, sizeof(buf)), (int)(sizeof(k_inner) - 1u));
        LNV_CHECK(memcmp(buf, k_inner, sizeof(k_inner) - 1u) == 0);
    }

    /* 3. Dangling junction. */
    LNV_REQUIRE(files_make_dir(files_in(&f, "gone")) &&
                files_junction(files_in(&f, "gone"), files_in(&f, "jun_gone")) &&
                files_remove(files_in(&f, "gone")));
    LNV_CHECK_OK(lnv_fs_write_all(files_in(&f, "jun_gone"), "replaced_d", 10u, T_REPLACE));
    LNV_CHECK(!files_is_link(files_in(&f, "jun_gone")) && files_has(files_in(&f, "jun_gone"), "replaced_d"));
    LNV_CHECK(!files_exists(files_in(&f, "gone")));

    /* 4. Real folder still fails with LNV_ERR_ALREADY_EXISTS. */
    LNV_CHECK_EQ_INT(lnv_fs_write_all(files_in(&f, "dir"), "nope", 4u, T_REPLACE), LNV_ERR_ALREADY_EXISTS);
    LNV_CHECK_EQ_INT(files_count(files_in(&f, "dir")), 2);
    LNV_CHECK_EQ_INT((int)files_read(files_in(&f, "dir/doc"), buf, sizeof(buf)), (int)(sizeof(k_doc) - 1u));
    LNV_CHECK(memcmp(buf, k_doc, sizeof(k_doc) - 1u) == 0);

#if defined(_WIN32)
    /* 5. Real folder with a non-link reparse tag (e.g. cloud folder) is still a real folder. */
    LNV_REQUIRE(files_make_dir(files_in(&f, "marked")) && files_put(files_in(&f, "marked/keep"), "k"));
    if (files_mark(files_in(&f, "marked"), true)) {
        LNV_CHECK_EQ_INT(lnv_fs_write_all(files_in(&f, "marked"), "nope", 4u, T_REPLACE), LNV_ERR_ALREADY_EXISTS);
        LNV_CHECK(files_mark(files_in(&f, "marked"), false) && files_has(files_in(&f, "marked/keep"), "k"));
    }

    /* 6. Retry branch in lnv_file_save_end_: transient sharing violation on junction retries and succeeds. */
    LNV_REQUIRE(files_junction(files_in(&f, "dir"), files_in(&f, "jun_retry")));
    files_faults_reset(0, 0u);
    files_faults.fail_name = "rename";
    files_faults.fail_nth = 1;
    files_faults.fail_error = ERROR_SHARING_VIOLATION;
    LNV_CHECK_OK(faulty_fs_write_all(files_in(&f, "jun_retry"), "retried", 7u, T_REPLACE));
    LNV_CHECK_EQ_INT(files_faults.slept, 1);
    LNV_CHECK_EQ_INT(files_faults.open, 0);
    LNV_CHECK(!files_is_link(files_in(&f, "jun_retry")) && files_has(files_in(&f, "jun_retry"), "retried"));
    LNV_CHECK_EQ_INT((int)files_read(files_in(&f, "dir/doc"), buf, sizeof(buf)), (int)(sizeof(k_doc) - 1u));
    LNV_CHECK(memcmp(buf, k_doc, sizeof(k_doc) - 1u) == 0);
    files_faults_reset(0, 0u);
#endif

    LNV_CHECK(files_folder_leave(&f));
}

#if defined(_WIN32)
static LnvResult fo_resolve(const char *link, char *out)
{
    bool is_link = false;
    const LnvResult r = lnv_os_resolve_(link, lnv_os_path_, out, &is_link);
    LNV_CHECK(is_link);
    return r;
}

/* Where Windows itself makes the file if it is opened through the link: "\\\\?\\...", or "" if it does not take the link. */
static void fo_let_system_make(const char *link, char *out, size_t cap)
{
    static WCHAR wide[FILES_PATH_MAX];
    FILE_DISPOSITION_INFO gone;
    DWORD n = 0u;
    HANDLE h;
    out[0] = '\0';
    (void)lnv_os_path_(link, wide);
    h = CreateFileW(wide, GENERIC_WRITE | DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_ALWAYS, 0u, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    n = GetFinalPathNameByHandleW(h, wide, FILES_PATH_MAX, 0u);
    gone.DeleteFile = TRUE;
    LNV_CHECK(n > 0u && n < FILES_PATH_MAX && WideCharToMultiByte(CP_UTF8, 0, wide, -1, out, (int)cap, NULL, NULL) > 0);
    LNV_CHECK(SetFileInformationByHandle(h, FileDispositionInfo, &gone, (DWORD)sizeof(gone)));
    LNV_CHECK(CloseHandle(h));
}

/* `path` with the name of its folder as the system writes it: the same file has only one such path. */
static bool fo_real_folder(char *path, size_t cap)
{
    static WCHAR wide[FILES_PATH_MAX];
    char *const name = strrchr(path, '\\');
    char last[80];
    DWORD n;
    HANDLE h;
    if (name == NULL || strlen(name) >= sizeof(last)) return false;
    memcpy(last, name, strlen(name) + 1u);
    name[0] = '\0';
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wide, FILES_PATH_MAX) == 0) return false;
    h = CreateFileW(wide, 0u, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    n = GetFinalPathNameByHandleW(h, wide, FILES_PATH_MAX, 0u);
    (void)CloseHandle(h);
    if (n == 0u || n >= FILES_PATH_MAX || WideCharToMultiByte(CP_UTF8, 0, wide, -1, path, (int)(cap - sizeof(last)), NULL, NULL) == 0) return false;
    memcpy(path + strlen(path), last, strlen(last) + 1u);
    return true;
}

/* All forms of targets, for files that are not there: a file is saved where Windows itself would make it. Only Windows makes
 * files here, in the folder of the test. '$' stands for this folder, '%' for the same with '/', '~' without the drive. */
static void test_link_forms(void)
{
    static const struct { const char *folder, *target; bool relative; const char *wanted; } forms[] = {
        {"dir", "x", true, NULL},
        {"dir", "x.", true, NULL},              /* another file than "x" */
        {"dir", "x ", true, NULL},
        {"dir", "NUL", true, NULL},             /* a file, too */
        {"dir", ".\\x", true, NULL},
        {"dir", "..\\x", true, NULL},
        {"dir", "..\\no\\..\\x", true, NULL},
        {"dir", "in\\..\\x", true, NULL},       /* the text counts, not where "in" leads */
        {"dir", "..\\far\\in\\..\\x", true, NULL},
        {"dir", "in\\\\x", true, NULL},
        {"dir", "in\\...", true, NULL},
        {"dir", "x\\", true, NULL},
        {"dir", "x\\.", true, NULL},
        {"dir", "x\1z", true, NULL},
        {"dir", "~\\x", true, NULL},
        {"dir", "\\~\\dir\\..\\x.", true, NULL},
        {"dir/in", "..\\x", true, NULL},
        {"far/in", "..\\x", true, NULL},        /* "far/in" is a junction: up from there is "far" */
        {"far/in", "..\\..\\x", true, NULL},
        {"far/rel", "..\\x", true, NULL},       /* a link to "dir/in": up from there is "dir" */
        {"far/rel", "..\\..\\x", true, NULL},
        {"far/abs", "..\\x", true, NULL},
        {"far/in/deep", "..\\x", true, NULL},   /* "dir/in/deep", another junction */
        {"far/in/up", "..\\x", true, NULL},     /* a link to "..\\far" there: as it is reached through "far/in", not the same */
        {"dir", "..\\far\\rel\\x", true, NULL},
        {"dir", "~\\far\\abs\\x", true, NULL},
        {"dir", "\\??\\$\\x", false, NULL},
        {"dir", "\\??\\$\\x.", false, NULL},
        {"dir", "\\??\\$\\x\\", false, NULL},
        /* Windows does not take these; what they mean is clear. */
        {"dir", "../x", true, "$\\x"},
        {"dir", "\\??\\$/dir/./x", false, "$\\dir\\x"},
        {"dir", "\\??\\%/dir/x", false, "$\\dir\\x"},
        {"dir", "\\\\?\\$\\x", false, "$\\x"},
        {"dir", "\\\\.\\$\\x", false, "$\\x"},
        {"dir", "\\\\.\\$\\x.", false, "$\\x."},
        /* And here it is not. */
        {"dir", "\\??\\$\\dir\\..\\x", false, ""},
        {"dir", "\\??\\$\\far\\rel\\..\\x", false, "?"},    /* the system goes up from where "rel" leads; we do not follow that */
        {"dir", "\\??\\$/dir/../x", false, ""},
        {"dir", "\\??\\$\\dir\\in\\..", false, ""},
        {"dir", "..\\..\\..\\..\\..\\..\\..\\..\\..\\..\\..\\..\\..\\..\\..\\..\\..\\..\\..\\..\\x", true, ""},
        {"dir", "\\??\\$\\..\\..\\..\\..\\..\\..\\..\\..\\..\\..\\..\\..\\..\\..\\..\\..\\..\\..\\x", false, ""},
        {"dir", "$\\x", false, ""}};
    static char base[1200], slashes[1200], target[1400], link[FILES_PATH_MAX], real[LNV_FS_MAX_PATH_BYTES + 1u], made[FILES_PATH_MAX];
    static WCHAR wide[LNV_OS_PATH_CHARS_];
    FilesFolder f;
    HANDLE h;
    size_t i, k, n;
    LNV_REQUIRE(files_folder_enter(&f, "forms"));
    LNV_CHECK(files_make_dir(files_in(&f, "dir")) && files_make_dir(files_in(&f, "dir/in")) && files_make_dir(files_in(&f, "far")));
    LNV_CHECK(files_make_dir(files_in(&f, "far/far")) && files_junction(files_in(&f, "dir/in"), files_in(&f, "far/in")));
    LNV_CHECK(files_junction(files_in(&f, "far"), files_in(&f, "dir/in/deep")));
    /* The name of the folder as Windows writes it, which "..." from the environment need not be: "D:\\...". */
    h = CreateFileW(L".", 0u, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    LNV_REQUIRE(h != INVALID_HANDLE_VALUE && GetFinalPathNameByHandleW(h, wide, 1200u, 0u) - 7u < 1000u && wide[5] == L':');
    LNV_CHECK(CloseHandle(h) && WideCharToMultiByte(CP_UTF8, 0, wide + 4, -1, base, (int)sizeof(base), NULL, NULL) > 0);
    for (i = 0u; i == 0u || base[i - 1u] != '\0'; ++i) slashes[i] = base[i] == '\\' ? '/' : base[i];
    if (!files_symlink("x", files_in(&f, "try"), false)) {
        printf("  SKIP: no right to make symbolic links\n");
        LNV_CHECK(files_folder_leave(&f));
        return;
    }
    LNV_CHECK(files_symlink("../dir/in", files_in(&f, "far/rel"), true) && files_symlink("../far", files_in(&f, "dir/in/up"), true));
    LNV_CHECK(files_symlink(files_in(&f, "dir/in"), files_in(&f, "far/abs"), true));
    for (i = 0u; i < LNV_ARRAY_COUNT(forms); ++i) {
        const char *in = forms[i].target;
        LnvResult r;
        for (k = 0u; *in != '\0'; ++in) {
            const char *const add = *in == '%' ? slashes : base + (*in == '~' ? 2 : 0);
            const size_t more = *in == '$' || *in == '%' || *in == '~' ? strlen(add) : 1u;
            LNV_REQUIRE(more < sizeof(target) - k);
            memcpy(target + k, more == 1u ? in : add, more);
            k += more;
        }
        target[k] = '\0';
        (void)snprintf(link, sizeof(link), "%s/%s/link%u", f.path, forms[i].folder, (unsigned)i);
        LNV_REQUIRE(files_symlink_raw(target, forms[i].relative, link));
        n = (size_t)files_count(files_in(&f, "dir")) + (size_t)files_count(f.path);
        r = fo_resolve(link, real);
        LNV_CHECK_EQ_U64((size_t)files_count(files_in(&f, "dir")) + (size_t)files_count(f.path), n);        /* only looks */
        fo_let_system_make(link, made, sizeof(made));
        /* With a separator at the end, Windows 11 26300 makes the file, and the older Windows Server of the CI does not. */
        if (made[0] == '\0' && target[k - 1u] == '\\') (void)snprintf(made, sizeof(made), "\\\\?\\%s%s", base, forms[i].relative ? "\\dir\\x" : "\\x");
        if (forms[i].wanted != NULL && forms[i].wanted[0] == '?') {
            LNV_CHECK(r == LNV_ERR_NOT_FOUND && made[0] != '\0');
            continue;
        }
        LNV_CHECK((made[0] == '\0') == (forms[i].wanted != NULL));
        if (forms[i].wanted != NULL && forms[i].wanted[0] != '\0') (void)snprintf(made, sizeof(made), "\\\\?\\%s%s", base, forms[i].wanted + 1);
        if (made[0] == '\0' ? r == LNV_OK : r != LNV_OK || strncmp(real, "\\\\?\\", 4u) != 0 || !fo_real_folder(real, sizeof(real)) || strcmp(real, made) != 0) {
            lnv_test_failf(__FILE__, __LINE__, "'%s' in %s: %d, '%s' instead of '%s'", target, forms[i].folder, (int)r, r == LNV_OK ? real : "", made);
        }
    }
    LNV_CHECK_EQ_INT(files_count(f.path), 3);         /* "dir", "far", "try" */
    (void)snprintf(target, sizeof(target), "\\\\.\\%s\\y", base);
    LNV_REQUIRE(files_symlink_raw(target, false, files_in(&f, "dotted")));
    LNV_CHECK_OK(lnv_fs_write_all(files_in(&f, "dotted"), "y", 1u, T_REPLACE | T_FOLLOW));
    LNV_CHECK(files_has(files_in(&f, "y"), "y") && files_is_link(files_in(&f, "dotted")) && files_count(f.path) == 5);
    LNV_REQUIRE(files_symlink_raw("x\2", true, files_in(&f, "odd")));        /* a name that has no UTF-8 */
    LNV_CHECK_EQ_INT(fo_resolve(files_in(&f, "odd"), real), LNV_ERR_INVALID_ARGUMENT);
    LNV_REQUIRE(files_symlink_raw("\\??\\C:\\lnv_none\2", false, files_in(&f, "odd2")));
    LNV_CHECK_EQ_INT(fo_resolve(files_in(&f, "odd2"), real), LNV_ERR_INVALID_ARGUMENT);
    LNV_REQUIRE(files_symlink_raw(".\\odder", true, files_in(&f, "odder")) && files_symlink_raw("odder\\x", true, files_in(&f, "oddest")));
    LNV_CHECK_EQ_INT(fo_resolve(files_in(&f, "odder"), real), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(fo_resolve(files_in(&f, "oddest"), real), LNV_ERR_NOT_FOUND);

    /* The link seems to be somewhere else: directly in a root, on a share. Nothing is made. */
    {
        static const struct { const wchar_t *link; const char *target, *wanted; } places[] = {
            {L"\\\\?\\C:\\lnv_link", "lnv_none", "\\\\?\\C:\\lnv_none"},
            {L"\\\\?\\C:\\lnv_link", ".", "\\\\?\\C:\\"},
            {L"\\\\?\\C:\\lnv_link", "..\\lnv_none", NULL},
            {L"\\\\?\\C:\\lnv_a\\link", "..\\lnv_none", "\\\\?\\C:\\lnv_none"},
            {L"\\\\?\\C:\\lnv_a\\link", "\\lnv_none", "\\\\?\\C:\\lnv_none"},
            {L"\\\\?\\UNC\\localhost\\lnv_none\\a\\link", "\\x", "\\\\?\\UNC\\localhost\\lnv_none\\x"},
            {L"\\\\?\\UNC\\localhost\\lnv_none\\a\\link", "..\\x", "\\\\?\\UNC\\localhost\\lnv_none\\x"},
            {L"\\\\?\\UNC\\localhost\\lnv_none\\a\\link", "..\\..\\x", NULL}};
        for (i = 0u; i < LNV_ARRAY_COUNT(places); ++i) {
            LnvResult r;
            bool is_link = false;
            (void)snprintf(link, sizeof(link), "%s/place%u", f.path, (unsigned)i);
            LNV_REQUIRE(files_symlink_raw(places[i].target, true, link) && lnv_os_path_(link, wide) == LNV_OK);
            LNV_REQUIRE(WideCharToMultiByte(CP_UTF8, 0, places[i].link, -1, target, (int)sizeof(target), NULL, NULL) > 0);
            files_faults_reset(0, 0u);
            files_faults.at = places[i].link;
            files_faults.really = wide;
            files_faults.no_final_paths = true;
            r = faulty_os_resolve_(target, lnv_os_path_, real, &is_link);
            LNV_CHECK(is_link && files_faults.open == 0);
            if (places[i].wanted == NULL ? r != LNV_ERR_NOT_FOUND : r != LNV_OK || strcmp(real, places[i].wanted) != 0) {
                lnv_test_failf(__FILE__, __LINE__, "place %u: %d, '%s'", (unsigned)i, (int)r, real);
            }
        }
    }
    /* The longest path, and one more character. */
    for (i = 0u; i < 2u; ++i) {
        static WCHAR at[LNV_FS_MAX_PATH_BYTES + 1u];
        static char far_away[LNV_FS_MAX_PATH_BYTES + 1u];
        bool is_link = false;
        for (k = 0u; k < LNV_FS_MAX_PATH_BYTES - 6u; ++k) far_away[k] = k < 7u ? "\\\\?\\C:\\"[k] : k % 100u == 0u ? '\\' : 'n';
        memcpy(far_away + k, "\\l", 3u);
        for (k = 0u; k <= strlen(far_away); ++k) at[k] = (WCHAR)far_away[k];
        (void)snprintf(link, sizeof(link), "%s/long%u", f.path, (unsigned)i);
        LNV_REQUIRE(files_symlink_raw(i == 0u ? "12345" : "123456", true, link) && lnv_os_path_(link, wide) == LNV_OK);
        files_faults_reset(0, 0u);
        files_faults.at = at;
        files_faults.really = wide;
        LNV_CHECK_EQ_INT(faulty_os_resolve_(far_away, lnv_os_path_, real, &is_link), i == 0u ? LNV_OK : LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK(i == 1u || strlen(real) == LNV_FS_MAX_PATH_BYTES);
    }
    files_faults_reset(0, 0u);
    /* A junction is no symbolic link, and leads to something. */
    {
        bool is_link = true;
        LNV_CHECK_OK(lnv_os_resolve_(files_in(&f, "far/in"), lnv_os_path_, real, &is_link));
        (void)snprintf(made, sizeof(made), "\\\\?\\%s\\dir\\in", base);
        LNV_CHECK(!is_link && strcmp(real, made) == 0);
    }
    /* There is no room for the target of a folder and all that comes behind it. */
    {
        bool is_link = false;
        for (k = 0u; k < 900u; k += 2u) memcpy(target + k, ".\\", 2u);
        memcpy(target + k, "dir", 4u);
        LNV_CHECK(files_symlink("dir", files_in(&f, "wide"), true) && files_symlink_raw(target, true, files_in(&f, "wide")));
        LNV_CHECK(files_make_long(files_in(&f, "wide"), 3400u, link, sizeof(link) - 6u));
        memcpy(link + strlen(link), "/link", 6u);
        LNV_CHECK(files_symlink("none", link, false));
        LNV_CHECK_EQ_INT(lnv_os_resolve_(link, lnv_os_path_, real, &is_link), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK(is_link);
    }
    LNV_CHECK(files_folder_leave(&f));
}
#endif

/* Only if somebody has mounted a volume with less than 8 MiB in this place, made for this. Never a real disk. */
static void test_no_space(void)
{
    static const char small[] = "/tmp/lnv_small_volume";
    const size_t size = (size_t)8u << 20;
    uint64_t available = 0u, total = 0u;
    char folder[500], path[600];
    char *data;
    if (lnv_fs_disk_space(small, &available, &total) != LNV_OK || total >= size) {
        printf("  SKIP: no small volume at %s\n", small);
        return;
    }
    LNV_REQUIRE((data = (char *)calloc(size, 1u)) != NULL);
#if defined(_WIN32)
    (void)snprintf(folder, sizeof(folder), "%s/lnv_small_%lu", small, (unsigned long)GetCurrentProcessId());
#else
    (void)snprintf(folder, sizeof(folder), "%s/lnv_small_%ld", small, (long)getpid());
#endif
    LNV_REQUIRE(files_make_dir(folder));
    (void)snprintf(path, sizeof(path), "%s/doc", folder);
    LNV_CHECK_OK(lnv_fs_write_all(path, fo_old, sizeof(fo_old) - 1u, T_REPLACE));
    LNV_CHECK_EQ_INT(lnv_fs_write_all(path, data, size, T_REPLACE), LNV_ERR_NO_SPACE);
    LNV_CHECK(files_has(path, fo_old) && files_count(folder) == 1);
    LNV_CHECK_OK(lnv_fs_remove(path));
    LNV_CHECK_EQ_INT(lnv_fs_write_all(path, data, size, 0u), LNV_ERR_NO_SPACE);
    LNV_CHECK(files_count(folder) == 0 && files_remove(folder));
    free(data);
}

/* ==== Space and the current folder =================================================== */

static void test_disk_space(void)
{
    uint64_t available = 7u, total = 7u, again = 7u;
    static char text[FILES_PATH_MAX];
    FilesFolder f;
    LNV_REQUIRE(files_folder_begin(&f, "space"));
    LNV_CHECK(files_put(files_in(&f, "a"), "a"));
    LNV_CHECK_OK(lnv_fs_disk_space(f.path, &available, &total));
    LNV_CHECK(total > 0u && available <= total);
    /* A file, a link to one, a long path: the same volume. */
    LNV_CHECK_OK(lnv_fs_disk_space(files_in(&f, "a"), &available, &again));
    LNV_CHECK_EQ_U64(again, total);
    LNV_CHECK_OK(lnv_fs_disk_space(files_in(&f, "a/"), &available, NULL));
    if (files_symlink("a", files_in(&f, "link"), false)) {
        LNV_CHECK_OK(lnv_fs_disk_space(files_in(&f, "link"), &available, &again));
        LNV_CHECK_EQ_U64(again, total);
    }
    LNV_CHECK(files_make_long(f.path, 600u, text, sizeof(text)));
    LNV_CHECK_OK(lnv_fs_disk_space(text, &available, &again));
    LNV_CHECK_EQ_U64(again, total);
    available = again = 7u;
    LNV_CHECK_EQ_INT(lnv_fs_disk_space(files_in(&f, "b"), &available, &again), LNV_ERR_NOT_FOUND);
    LNV_CHECK(available == 0u && again == 0u);
    available = again = 7u;
    LNV_CHECK_EQ_INT(lnv_fs_disk_space(NULL, &available, &again), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(available == 0u && again == 0u);
    LNV_CHECK_EQ_INT(lnv_fs_disk_space(f.path, NULL, &again), LNV_ERR_INVALID_ARGUMENT);
    files_folder_end(&f);
}

#if defined(_WIN32)
/* [KI-1212] Windows: lnv_fs_disk_space returns LNV_ERR_LIMIT_EXCEEDED and leaves outputs zeroed
 * when GetFinalPathNameByHandleW needs >= LNV_OS_PATH_CHARS_. */
static void test_disk_space_long_final(void)
{
    static const struct { uint32_t need, err; } cases[] = {
        {LNV_OS_PATH_CHARS_, 0u},
        {LNV_OS_PATH_CHARS_ + 10u, 0u},
        {LNV_OS_PATH_CHARS_, ERROR_NOT_ENOUGH_MEMORY},
        {LNV_OS_PATH_CHARS_ + 64u, ERROR_DIRECTORY}
    };
    FilesFolder f;
    size_t i;

    LNV_REQUIRE(files_folder_begin(&f, "spclong"));
    LNV_REQUIRE(files_put(files_in(&f, "a"), "a"));
    for (i = 0u; i < LNV_ARRAY_COUNT(cases); ++i) {
        uint64_t available = 7u, total = 9u;
        files_faults_reset(0, 0u);
        files_faults.final_path_need = cases[i].need;
        files_faults.final_path_error = cases[i].err;
        LNV_CHECK_EQ_INT(faulty_fs_disk_space(files_in(&f, "a"), &available, &total), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_U64(available, 0u);
        LNV_CHECK_EQ_U64(total, 0u);
        LNV_CHECK_EQ_INT(files_faults.open, 0);
    }
    files_faults_reset(0, 0u);
    files_folder_end(&f);
}
/* [KI-2055] Windows: GetFinalPathNameByHandleW returning a mangled path (either garbage or another existing file)
 * must be detected by reopening and comparing file identity, retried up to a limit, and return LNV_ERR_BUSY rather
 * than writing to the wrong location. */
static void test_write_links_mangled_final(void)
{
    wchar_t other_final[LNV_OS_PATH_CHARS_];
    uint64_t avail = 0u, total = 0u;
    FilesFolder f;
    HANDLE h;
    DWORD n;

    LNV_REQUIRE(files_folder_enter(&f, "mangled_final"));
    LNV_CHECK(files_make_dir(files_in(&f, "dir_a")) && files_make_dir(files_in(&f, "dir_b")));
    LNV_CHECK(files_put(files_in(&f, "dir_a/doc"), "old-a") && files_put(files_in(&f, "dir_b/doc"), "old-b"));
    if (!files_symlink("dir_a/doc", files_in(&f, "link"), false)) {
        printf("  SKIP: no right to make symbolic links\n");
        LNV_CHECK(files_folder_leave(&f));
        return;
    }
    LNV_REQUIRE(lnv_os_path_(files_in(&f, "dir_b/doc"), other_final) == LNV_OK);
    h = CreateFileW(other_final, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                    OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    LNV_REQUIRE(h != INVALID_HANDLE_VALUE);
    n = GetFinalPathNameByHandleW(h, other_final, LNV_OS_PATH_CHARS_, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    (void)CloseHandle(h);
    LNV_REQUIRE(n > 0u && n < LNV_OS_PATH_CHARS_);

    /* 1. Persistently mangled to a DIFFERENT existing file: must return LNV_ERR_BUSY and NEVER touch dir_b/doc. */
    files_faults_reset(0, 0u);
    files_faults.final_path_bad = other_final;
    files_faults.final_path_bad_times = 99;
    LNV_CHECK_EQ_INT(faulty_fs_write_all(files_in(&f, "link"), "NEW", 3u, T_REPLACE | T_FOLLOW), LNV_ERR_BUSY);
    LNV_CHECK(files_has(files_in(&f, "dir_b/doc"), "old-b") && files_has(files_in(&f, "dir_a/doc"), "old-a"));
    LNV_CHECK(files_faults.final_path_calls > 1 && files_faults.open == 0);

    /* 2. Transiently mangled to dir_b/doc twice, then real path: retries and saves to dir_a/doc. */
    files_faults_reset(0, 0u);
    files_faults.final_path_bad = other_final;
    files_faults.final_path_bad_times = 2;
    LNV_CHECK_OK(faulty_fs_write_all(files_in(&f, "link"), "NEW1", 4u, T_REPLACE | T_FOLLOW));
    LNV_CHECK(files_has(files_in(&f, "dir_a/doc"), "NEW1") && files_has(files_in(&f, "dir_b/doc"), "old-b"));
    LNV_CHECK_EQ_INT(files_faults.final_path_calls, 3);
    LNV_CHECK_EQ_INT(files_faults.open, 0);

    /* 3. Mangled to a broken non-existent path (\Device\HarddiskVolu\...): transient succeeds, persistent -> LNV_ERR_BUSY. */
    files_faults_reset(0, 0u);
    files_faults.final_path_bad = L"\\Device\\HarddiskVolu\\LnvBuild\\broken";
    files_faults.final_path_bad_times = 2;
    LNV_CHECK_OK(faulty_fs_write_all(files_in(&f, "link"), "NEW2", 4u, T_REPLACE | T_FOLLOW));
    LNV_CHECK(files_has(files_in(&f, "dir_a/doc"), "NEW2"));
    LNV_CHECK_EQ_INT(files_faults.final_path_calls, 3);

    files_faults_reset(0, 0u);
    files_faults.final_path_bad = L"\\Device\\HarddiskVolu\\LnvBuild\\broken";
    files_faults.final_path_bad_times = 99;
    LNV_CHECK_EQ_INT(faulty_fs_write_all(files_in(&f, "link"), "NEW3", 4u, T_REPLACE | T_FOLLOW), LNV_ERR_BUSY);
    LNV_CHECK(files_has(files_in(&f, "dir_a/doc"), "NEW2") && files_faults.final_path_calls > 1 && files_faults.open == 0);

    /* 3b. The path may not be opened again: that is no reason to refuse for ever. The link is followed by hand. */
    files_faults_reset(0, 0u);
    files_faults.final_path_shut = true;
    LNV_CHECK_OK(faulty_fs_write_all(files_in(&f, "link"), "NEW4", 4u, T_REPLACE | T_FOLLOW));
    LNV_CHECK(files_has(files_in(&f, "dir_a/doc"), "NEW4") && files_has(files_in(&f, "dir_b/doc"), "old-b"));
    LNV_CHECK(files_faults.final_path_calls > 0 && files_faults.open == 0);

    /* 4. lnv_fs_disk_space also verifies GetFinalPathNameByHandleW. */
    files_faults_reset(0, 0u);
    files_faults.final_path_bad = other_final;
    files_faults.final_path_bad_times = 99;
    LNV_CHECK_EQ_INT(faulty_fs_disk_space(files_in(&f, "dir_a/doc"), &avail, &total), LNV_ERR_BUSY);
    LNV_CHECK(files_faults.final_path_calls > 1 && files_faults.open == 0);

    files_faults_reset(0, 0u);
    files_faults.final_path_bad = other_final;
    files_faults.final_path_bad_times = 2;
    LNV_CHECK_OK(faulty_fs_disk_space(files_in(&f, "dir_a/doc"), &avail, &total));
    LNV_CHECK(total > 0u && files_faults.final_path_calls == 3 && files_faults.open == 0);

    files_faults_reset(0, 0u);
    LNV_CHECK(files_folder_leave(&f));
}
#endif

static void test_current_dir(void)
{
    LnvFileInfo a = lnv_file_info_default(), b = lnv_file_info_default();
    LnvStrBuf before, now;
    FilesFolder f;
    LNV_REQUIRE(files_folder_begin(&f, "current"));
    lnv_strbuf_init(&before, NULL);
    lnv_strbuf_init(&now, NULL);
    LNV_CHECK_OK(lnv_fs_current_dir(&before));
    LNV_CHECK(before.len > 0u && strchr(lnv_strbuf_cstr(&before), '\\') == NULL && lnv_file_path_is_absolute(lnv_strbuf_view(&before)));
    LNV_CHECK(files_make_dir(files_in(&f, "\xE5\x9B\xBE")) && files_chdir(files_in(&f, "\xE5\x9B\xBE")));
    LNV_CHECK_OK(lnv_strbuf_append(&now, lnv_str_from_cstr("old text")));
    LNV_CHECK_OK(lnv_fs_current_dir(&now));
    LNV_CHECK_OK(lnv_fs_stat(lnv_strbuf_cstr(&now), 0u, &a));
    LNV_CHECK_OK(lnv_fs_stat(files_in(&f, "\xE5\x9B\xBE"), 0u, &b));
    LNV_CHECK(a.id.volume == b.id.volume && a.id.file[0] == b.id.file[0] && a.id.file[1] == b.id.file[1]);
    /* Its name is not Unicode. */
#if defined(_WIN32)
    if (CreateDirectoryW(L"x\xD800", NULL) && SetCurrentDirectoryW(L"x\xD800")) {
        LNV_CHECK_EQ_INT(lnv_fs_current_dir(&now), LNV_ERR_INVALID_DATA);
        LNV_CHECK(now.len == 0u && SetCurrentDirectoryW(L"..") && RemoveDirectoryW(L"x\xD800"));
    }
#else
    if (mkdir("x\xFF", 0700) == 0 && chdir("x\xFF") == 0) {
        LNV_CHECK_EQ_INT(lnv_fs_current_dir(&now), LNV_ERR_INVALID_DATA);
        LNV_CHECK(now.len == 0u && chdir("..") == 0 && rmdir("x\xFF") == 0);
    }
    LNV_CHECK(files_remove(files_in(&f, "\xE5\x9B\xBE")));
    LNV_CHECK_EQ_INT(lnv_fs_current_dir(&now), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_U64(now.len, 0u);
    LNV_CHECK_EQ_INT(lnv_fs_make_dir("a/b", LNV_FS_PARENTS), LNV_ERR_NOT_FOUND);
#endif
    LNV_CHECK(files_chdir(lnv_strbuf_cstr(&before)));
    LNV_CHECK_OK(lnv_fs_current_dir(&now));
    LNV_CHECK(lnv_str_eq(lnv_strbuf_view(&now), lnv_strbuf_view(&before)));
    LNV_CHECK_EQ_INT(lnv_fs_current_dir(NULL), LNV_ERR_INVALID_ARGUMENT);
    lnv_strbuf_destroy(&before);
    lnv_strbuf_destroy(&now);
    files_folder_end(&f);
}

/* ==== Everything at random, against a model ========================================== */

/* The places are the paths of up to three names, "a" or "b" each; and "l0" to "l3", where links lead: never a folder. */
#define FM_TREE 14
#define FM_PLACES 18

typedef enum FmType { FM_NONE, FM_FILE, FM_FOLDER, FM_LINK } FmType;

typedef struct FmModel {
    uint8_t type[FM_PLACES];
    uint8_t value[FM_PLACES];       /* a file: its text; a link: the place it leads to */
} FmModel;

static uint32_t fm_state;

static uint32_t fm_random(uint32_t below)
{
    fm_state = fm_state * 1664525u + 1013904223u;
    return (fm_state >> 8) % below;
}

/* 0 "a", 1 "b", 2 "a/a", 3 "a/b", ..., 13 "b/b/b". -1: the folder of the test. */
static int fm_parent(int place) { return place < 2 || place >= FM_TREE ? -1 : (place - 2) / 2; }

static bool fm_is_in(int place, int folder)
{
    while (place > folder) place = fm_parent(place);
    return place == folder;
}

static const char *fm_path(const FilesFolder *f, int place)
{
    char name[16];
    size_t n = sizeof(name) - 1u;
    if (place >= FM_TREE) {
        (void)snprintf(name, sizeof(name), "l%d", place - FM_TREE);
        return files_in(f, name);
    }
    name[n] = '\0';
    for (; place >= 0; place = fm_parent(place)) {
        name[--n] = (place & 1) != 0 ? 'b' : 'a';
        if (fm_parent(place) >= 0) name[--n] = '/';
    }
    return files_in(f, name + n);
}

static bool fm_has_parent(const FmModel *m, int place)
{
    const int p = fm_parent(place);
    return p < 0 || m->type[p] == FM_FOLDER;
}

static void fm_move(FmModel *m, int from, int to)
{
    int i;
    m->type[to] = m->type[from];
    m->value[to] = m->value[from];
    m->type[from] = FM_NONE;
    for (i = 0; from < FM_TREE && from < 6 && i < 2; ++i) {
        const int child = from * 2 + 2 + i;
        if (m->type[child] != FM_NONE) fm_move(m, child, to * 2 + 2 + i);
    }
}

static int fm_depth(int place) { return place < 2 || place >= FM_TREE ? 1 : place < 6 ? 2 : 3; }

/* How many levels are below. */
static int fm_height(const FmModel *m, int place)
{
    int i, h = 0;
    for (i = 0; place < 6 && i < 2; ++i) {
        const int child = place * 2 + 2 + i;
        const int below = m->type[child] != FM_NONE ? 1 + fm_height(m, child) : 0;
        if (below > h) h = below;
    }
    return h;
}

static LnvResult fm_make_dir(FmModel *m, int place, bool parents)
{
    if (!fm_has_parent(m, place)) {
        LnvResult r;
        if (!parents) return LNV_ERR_NOT_FOUND;
        r = fm_make_dir(m, fm_parent(place), true);
        if (r != LNV_OK) return r;
    }
    if (m->type[place] != FM_NONE) return parents && m->type[place] == FM_FOLDER ? LNV_OK : LNV_ERR_ALREADY_EXISTS;
    m->type[place] = FM_FOLDER;
    return LNV_OK;
}

/* `other`: what may be said as well, because two things are wrong at once. */
static LnvResult fm_rename(FmModel *m, int from, int to, bool replace, LnvResult *other)
{
    if (!fm_has_parent(m, from) || m->type[from] == FM_NONE) return LNV_ERR_NOT_FOUND;
    if (from != to && fm_is_in(to, from)) {
        if (m->type[from] != FM_FOLDER || !fm_has_parent(m, to)) *other = LNV_ERR_INVALID_ARGUMENT;
        if (m->type[from] != FM_FOLDER) return LNV_ERR_NOT_FOUND;
        if (m->type[to] != FM_NONE) *other = LNV_ERR_ALREADY_EXISTS;
        return fm_has_parent(m, to) ? LNV_ERR_INVALID_ARGUMENT : LNV_ERR_NOT_FOUND;
    }
    if (!fm_has_parent(m, to)) return LNV_ERR_NOT_FOUND;
    if (from == to) return LNV_OK;
    if (m->type[to] != FM_NONE && (!replace || m->type[from] == FM_FOLDER || m->type[to] == FM_FOLDER)) return LNV_ERR_ALREADY_EXISTS;
    fm_move(m, from, to);
    return LNV_OK;
}

static LnvResult fm_remove(FmModel *m, int place)
{
    if (!fm_has_parent(m, place) || m->type[place] == FM_NONE) return LNV_ERR_NOT_FOUND;
    if (m->type[place] == FM_FOLDER && fm_height(m, place) > 0) return LNV_ERR_PRECONDITION;
    m->type[place] = FM_NONE;
    return LNV_OK;
}

/* *out_place: which file it is in the end. */
static LnvResult fm_write(FmModel *m, int place, uint8_t value, LnvFsFlags flags, int *out_place)
{
    int hops;
    *out_place = place;
    if (!fm_has_parent(m, place)) return LNV_ERR_NOT_FOUND;
    for (hops = 0; (flags & T_FOLLOW) != 0u && m->type[place] == FM_LINK; ++hops) {
        if (hops > FM_PLACES) return LNV_ERR_NOT_FOUND;
        place = m->value[place];
    }
    if (m->type[place] == FM_FOLDER || (m->type[place] != FM_NONE && (flags & T_REPLACE) == 0u)) return LNV_ERR_ALREADY_EXISTS;
    m->type[place] = FM_FILE;
    m->value[place] = value;
    *out_place = place;
    return LNV_OK;
}

static void fm_text(uint8_t value, char out[16]) { (void)snprintf(out, 16u, "text %u", (unsigned)value); }

/* Is the folder exactly like the model, except for `left` names more in it? Reads only the files at `a` and `b` and what is in
 * them, or all if `a` is negative: reading takes most of the time. */
static bool fm_is_like(const FilesFolder *f, const FmModel *m, int left, int a, int b)
{
    char text[16];
    int place, names[FM_TREE + 1];
    memset(names, 0, sizeof(names));
    for (place = 0; place < FM_PLACES; ++place) {
        const char *const path = fm_path(f, place);
        const bool there = fm_has_parent(m, place) && m->type[place] != FM_NONE;
        if (files_exists(path) != there) return false;
        if (!there) continue;
        ++names[fm_parent(place) + 1];
        if (files_is_link(path) != (m->type[place] == FM_LINK)) return false;
        fm_text(m->value[place], text);
        if (m->type[place] == FM_FILE && (a < 0 || fm_is_in(place, a) || fm_is_in(place, b)) && !files_has(path, text)) return false;
        if (m->type[place] == FM_FOLDER && files_count(path) < 0) return false;
    }
    for (place = -1; place < 6; ++place) {
        const int count = place < 0 ? files_count(f->path) : m->type[place] == FM_FOLDER && fm_has_parent(m, place) ? files_count(fm_path(f, place)) : 0;
        if (count != names[place + 1]) {
            if (count != names[place + 1] + left) return false;
            left = 0;
        }
    }
    return true;
}

static void fm_run(uint32_t seed, int steps, bool links)
{
    static const char *const names[] = {"make_dir", "rename", "remove", "write_all", "link"};
#if defined(_WIN32)
    static const uint32_t errors[] = {ERROR_GEN_FAILURE, ERROR_ACCESS_DENIED, ERROR_DISK_FULL};
#else
    static const uint32_t errors[] = {EIO, EACCES, ENOSPC};
#endif
    FmModel m, next;
    FilesFolder f;
    int step, failures = 0;
    memset(&m, 0, sizeof(m));
    fm_state = seed;
    LNV_REQUIRE(files_folder_begin(&f, "model"));
    for (step = 0; step < steps && failures < 5; ++step) {
        const uint32_t what = fm_random(20u);
        const int a = (int)fm_random(FM_PLACES), b = (int)fm_random(fm_random(4u) != 0u ? FM_PLACES : 6u);
        const LnvFsFlags replace = fm_random(2u) != 0u ? T_REPLACE : 0u;
        const uint8_t value = (uint8_t)fm_random(250u);
        const bool fails = fm_random(4u) == 0u;
        char text[16];
        LnvResult r, expected, other;
        int kind, left, read_a = step % 10 == 0 ? -1 : a, read_b = b;
        bool changed;
        next = m;
        files_faults_reset(fails ? 1 + (int)fm_random(14u) : 0, errors[fm_random(3u)]);
        files_faults.old_ways = fm_random(4u) == 0u;
        other = LNV_OK;
        if (what < 6u) {
            const LnvFsFlags parents = fm_random(2u) != 0u ? LNV_FS_PARENTS : 0u;
            if (a >= FM_TREE) continue;
            kind = 0;
            expected = fm_make_dir(&next, a, parents != 0u);
            r = faulty_fs_make_dir(fm_path(&f, a), parents);
        } else if (what < 11u) {
            if ((b >= FM_TREE && m.type[a] == FM_FOLDER) || (m.type[a] == FM_FOLDER && fm_has_parent(&m, a) && fm_depth(b) + fm_height(&m, a) > 3)) continue;
            kind = 1;
            expected = fm_rename(&next, a, b, replace != 0u, &other);
            r = faulty_fs_rename(fm_path(&f, a), fm_path(&f, b), replace);
        } else if (what < 14u) {
            kind = 2;
            expected = fm_remove(&next, a);
            r = faulty_fs_remove(fm_path(&f, a));
        } else if (what < 18u) {
            const LnvFsFlags flags = replace | (fm_random(2u) != 0u ? T_FOLLOW : 0u);
            kind = 3;
            expected = fm_write(&next, a, value, flags, &read_b);
            fm_text(value, text);
            r = faulty_fs_write_all(fm_path(&f, a), text, strlen(text), flags);
        } else {
            const int to = FM_TREE + (int)fm_random(4u);
            char target[FILES_PATH_MAX];
            if (!links || !fm_has_parent(&m, a) || m.type[a] != FM_NONE) continue;
            kind = 4;
            (void)snprintf(target, sizeof(target), "%s", fm_path(&f, to));
            next.type[a] = FM_LINK;
            next.value[a] = (uint8_t)to;
            expected = LNV_OK;
            r = files_symlink(target, fm_path(&f, a), false) ? LNV_OK : LNV_ERR_IO;
        }
        left = files_faults.failed != NULL ? fo_left() : 0;
        if (files_faults.failed == NULL) {
            changed = true;
            if (r != expected && (other == LNV_OK || r != other)) changed = false;
            if (!changed || !fm_is_like(&f, &next, 0, read_a, read_b)) {
                lnv_test_failf(__FILE__, __LINE__, "seed %u, step %d: %s %d %d, flags %u: %s, expected %s", (unsigned)seed, step, names[kind], a, b,
                               (unsigned)replace, lnv_result_name(r), lnv_result_name(expected));
                ++failures;
                break;
            }
            if (expected == LNV_OK) m = next;
            else if (kind == 0) m = next;       /* the folders above can be there now */
        } else if (kind == 0) {
            /* Some of the folders can be there. All that exists is a folder that was wanted. */
            int i;
            FmModel some = m;
            for (i = 0; i < FM_TREE; ++i) {
                if (next.type[i] != m.type[i] && files_exists(fm_path(&f, i))) some.type[i] = next.type[i];
            }
            LNV_CHECK(r != LNV_OK || memcmp(&some, &next, sizeof(some)) == 0);
            LNV_CHECK(fm_is_like(&f, &some, 0, read_a, read_b));
            m = some;
        } else {
            /* All or nothing. */
            if (r == LNV_OK && expected == LNV_OK) m = next;
            if ((r == LNV_OK && expected != LNV_OK) || !fm_is_like(&f, &m, left, read_a, read_b)) {
                lnv_test_failf(__FILE__, __LINE__, "seed %u, step %d: %s %d %d, call %d (%s) failed: %s, expected %s", (unsigned)seed, step, names[kind], a, b,
                               files_faults.fail_at, files_faults.failed, lnv_result_name(r), lnv_result_name(expected));
                ++failures;
                break;
            }
            if (left != 0 && !fm_is_like(&f, &m, 0, read_a, read_b)) break;     /* a temporary file could not be deleted: a new start */
        }
        LNV_CHECK_EQ_INT(files_faults.open, 0);
    }
    files_faults_reset(0, 0u);
    files_folder_end(&f);
}

static void test_random(void)
{
    FilesFolder f;
    uint32_t seed;
    bool links;
    LNV_REQUIRE(files_folder_begin(&f, "canlink"));
    links = files_symlink("a", files_in(&f, "b"), false);
    files_folder_end(&f);
    if (!links) printf("  SKIP: no right to make symbolic links\n");
#if defined(_WIN32)
    for (seed = 1u; seed <= 8u; ++seed) fm_run(seed, 150, links);       /* files are slow there */
#else
    for (seed = 1u; seed <= 24u; ++seed) fm_run(seed, 150, links);
#endif
}

/* ==== The small ones, with failures ================================================== */

static void test_small_faults(void)
{
    FilesFolder f;
    LnvStrBuf now;
    uint64_t available, total;
    int at;
    LNV_REQUIRE(files_folder_begin(&f, "small"));
    LNV_CHECK(files_put(files_in(&f, "a"), "a"));
    for (at = 1;; ++at) {
        LnvResult r;
        available = total = 7u;
#if defined(_WIN32)
        files_faults_reset(at, ERROR_GEN_FAILURE);
#else
        files_faults_reset(at, EIO);
#endif
        r = faulty_fs_disk_space(files_in(&f, "a"), &available, &total);
        LNV_CHECK_EQ_INT(files_faults.open, 0);
        if (files_faults.failed == NULL) {
            LNV_CHECK(r == LNV_OK && total > 0u);
            break;
        }
        LNV_CHECK(r == LNV_ERR_IO && available == 0u && total == 0u);
    }
    LNV_CHECK(at > 1);
#if !defined(_WIN32)
    /* A signal, and the call is made again. */
    files_faults_reset(1, EINTR);
    LNV_CHECK_OK(faulty_fs_disk_space(files_in(&f, "a"), &available, &total));
    /* A folder without the right to change it, on a system that says EPERM; and one with something in it that says EEXIST. */
    LNV_CHECK(files_make_dir(files_in(&f, "d")));
    files_faults_reset(1, EPERM);
    files_faults.then_fail_at = 2;
    files_faults.then_error = EEXIST;
    LNV_CHECK_EQ_INT(faulty_fs_remove(files_in(&f, "d")), LNV_ERR_PRECONDITION);
    files_faults_reset(1, EPERM);
    LNV_CHECK_OK(faulty_fs_remove(files_in(&f, "d")));
    files_faults_reset(1, EPERM);
    LNV_CHECK_EQ_INT(faulty_fs_remove(files_in(&f, "a")), LNV_ERR_ACCESS_DENIED);
    LNV_CHECK(files_has(files_in(&f, "a"), "a"));
#endif
    /* A folder that is there, whatever else the system would say first: the root on Windows, a volume that cannot be changed. */
#if defined(_WIN32)
    files_faults_reset(1, ERROR_ACCESS_DENIED);
#else
    files_faults_reset(1, EROFS);
#endif
    LNV_CHECK_EQ_INT(faulty_fs_make_dir(f.path, 0u), LNV_ERR_ALREADY_EXISTS);
#if defined(_WIN32)
    files_faults_reset(1, ERROR_ACCESS_DENIED);
#else
    files_faults_reset(1, EROFS);
#endif
    LNV_CHECK_OK(faulty_fs_make_dir(f.path, LNV_FS_PARENTS));
    /* No memory for the text. */
    files_faults_reset(0, 0u);
    {
        LnvTrackingAllocator t;
        LNV_REQUIRE(lnv_tracking_allocator_init(&t, NULL) == LNV_OK);
        lnv_tracking_allocator_fail_after(&t, 0);
        lnv_strbuf_init(&now, &t.iface);
        LNV_CHECK_EQ_INT(lnv_fs_current_dir(&now), LNV_ERR_OUT_OF_MEMORY);
        LNV_CHECK_EQ_U64(now.len, 0u);
        lnv_strbuf_destroy(&now);
        lnv_tracking_allocator_destroy(&t);
    }
    files_folder_end(&f);
}

/* ==== Several threads ================================================================ */

#define FO_THREADS 4
#define FO_ROUNDS 40

typedef struct FoWorker {
    const FilesFolder *f;
    LnvAtomicU32 *go;           /* the round; each thread adds itself to `done` at its end */
    LnvAtomicU32 *done;
    int index;
    LnvResult made[FO_ROUNDS], parents[FO_ROUNDS], renamed[FO_ROUNDS], saved[FO_ROUNDS];
} FoWorker;

static void fo_worker(void *user)
{
    FoWorker *const w = (FoWorker *)user;
    char from[600], to[600], dir[600], deep[600], doc[600], text[64];
    int round;
    (void)snprintf(from, sizeof(from), "%s/from%d", w->f->path, w->index);
    (void)snprintf(doc, sizeof(doc), "%s/doc", w->f->path);
    for (round = 0; round < FO_ROUNDS; ++round) {
        (void)snprintf(to, sizeof(to), "%s/to%d", w->f->path, round);
        (void)snprintf(dir, sizeof(dir), "%s/dir%d", w->f->path, round);
        (void)snprintf(deep, sizeof(deep), "%s/deep%d/a/b", w->f->path, round);
        memset(text, 'a' + w->index, sizeof(text));
        (void)lnv_atomic_fetch_add_u32(w->done, 1u, LNV_ORDER_ACQ_REL);
        while (lnv_atomic_load_u32(w->go, LNV_ORDER_ACQUIRE) <= (uint32_t)round) lnv_thread_yield();
        w->made[round] = lnv_fs_make_dir(dir, 0u);
        w->parents[round] = lnv_fs_make_dir(deep, LNV_FS_PARENTS);
        w->saved[round] = lnv_fs_write_all(doc, text, sizeof(text), T_REPLACE);
        w->renamed[round] = lnv_fs_write_all(from, text, 1u, T_REPLACE);
        if (w->renamed[round] == LNV_OK) w->renamed[round] = lnv_fs_rename(from, to, 0u);
    }
    (void)lnv_atomic_fetch_add_u32(w->done, 1u, LNV_ORDER_ACQ_REL);
}

/* Of those who make or name the same thing at the same time, one wins; and a file that is being saved is always whole. */
static void test_race(void)
{
    static FoWorker workers[FO_THREADS];
    LnvThread *threads[FO_THREADS];
    LnvAtomicU32 go = {0u}, done = {0u};
    FilesFolder f;
    int i, round, reads = 0, gone = 0;
    LNV_REQUIRE(files_folder_begin(&f, "race"));
    LNV_CHECK_OK(lnv_fs_write_all(files_in(&f, "doc"), "0000000000000000000000000000000000000000000000000000000000000000", 64u, 0u));
    for (i = 0; i < FO_THREADS; ++i) {
        workers[i].f = &f;
        workers[i].go = &go;
        workers[i].done = &done;
        workers[i].index = i;
        threads[i] = NULL;
        LNV_REQUIRE(lnv_thread_create(NULL, fo_worker, &workers[i], NULL, &threads[i]) == LNV_OK);
    }
    for (round = 0; round < FO_ROUNDS; ++round) {
        while (lnv_atomic_load_u32(&done, LNV_ORDER_ACQUIRE) < (uint32_t)(FO_THREADS * (round + 1))) lnv_thread_yield();
        lnv_atomic_store_u32(&go, (uint32_t)round + 1u, LNV_ORDER_RELEASE);
        do {
            char got[64];
            int64_t n = files_read(files_in(&f, "doc"), got, sizeof(got));
            bool whole;
#if defined(_WIN32)
            /* Windows can say for a moment that it cannot be opened, or is not there (KI-2146). Very rarely: if the old one were deleted
             * before the new one gets its name, this would happen all the time. */
            if (n < 0 && GetLastError() == ERROR_FILE_NOT_FOUND) ++gone;
            for (i = 0; n < 0 && i < 1000; ++i) {
                const DWORD error = GetLastError();
                if (error != ERROR_SHARING_VIOLATION && error != ERROR_ACCESS_DENIED && error != ERROR_FILE_NOT_FOUND) break;
                lnv_thread_yield();
                n = files_read(files_in(&f, "doc"), got, sizeof(got));
            }
            if (n != 64) printf("  %d bytes, error %u\n", (int)n, (unsigned)GetLastError());
#endif
            whole = n == 64;
            for (i = 1; whole && i < 64; ++i) whole = got[i] == got[0];
            LNV_CHECK(whole);
            ++reads;
        } while (lnv_atomic_load_u32(&done, LNV_ORDER_ACQUIRE) < (uint32_t)(FO_THREADS * (round + 2)));
    }
    for (i = 0; i < FO_THREADS; ++i) lnv_thread_join(threads[i]);
    LNV_CHECK(reads >= FO_ROUNDS);
    if (gone > 2) printf("  missed %d of %d times\n", gone, reads);
    LNV_CHECK(gone <= 2);
    for (round = 0; round < FO_ROUNDS; ++round) {
        int made = 0, renamed = 0;
        for (i = 0; i < FO_THREADS; ++i) {
            const FoWorker *const w = &workers[i];
            made += w->made[round] == LNV_OK ? 1 : 0;
            renamed += w->renamed[round] == LNV_OK ? 1 : 0;
            LNV_CHECK(w->made[round] == LNV_OK || w->made[round] == LNV_ERR_ALREADY_EXISTS);
            LNV_CHECK(w->renamed[round] == LNV_OK || w->renamed[round] == LNV_ERR_ALREADY_EXISTS);
            LNV_CHECK_OK(w->parents[round]);
            LNV_CHECK_OK(w->saved[round]);
        }
        LNV_CHECK_EQ_INT(made, 1);
        LNV_CHECK_EQ_INT(renamed, 1);
    }
    files_folder_end(&f);
}

LNV_TEST_SUITE(files_ops) = {
    {"files_ops.save_faults", test_save_faults},
    {"files_ops.crash_child", test_crash_child},
    {"files_ops.save_crash", test_save_crash},
    {"files_ops.make_dir", test_make_dir},
#if defined(_WIN32)
    {"files_ops.make_dir_dotdot", test_make_dir_dotdot},
#endif
    {"files_ops.rename", test_rename},
    {"files_ops.rename_same_name", test_rename_same_name},
    {"files_ops.rename_old_ways", test_rename_old_ways},
#if !defined(_WIN32)
    {"files_ops.rename_others", test_rename_others},
    {"files_ops.rename_others_twice", test_rename_others_twice},
    {"files_ops.rename_rollback_newer", test_rename_rollback_newer},
#endif
    {"files_ops.other_volume", test_other_volume},
    {"files_ops.remove", test_remove},
    {"files_ops.write_parts", test_write_parts},
    {"files_ops.write_all", test_write_all},
    {"files_ops.write_temp", test_write_temp},
#if defined(__linux__)
    {"files_ops.write_lists", test_write_lists},
#endif
    {"files_ops.write_race", test_write_race},
    {"files_ops.write_links", test_write_links},
    {"files_ops.write_replace_dir_links", test_write_replace_dir_links},
#if defined(_WIN32)
    {"files_ops.link_forms", test_link_forms},
#endif
    {"files_ops.no_space", test_no_space},
    {"files_ops.disk_space", test_disk_space},
#if defined(_WIN32)
    {"files_ops.disk_space_long_final", test_disk_space_long_final},
    {"files_ops.write_links_mangled_final", test_write_links_mangled_final},
#endif
    {"files_ops.current_dir", test_current_dir},
    {"files_ops.random", test_random},
    {"files_ops.small_faults", test_small_faults},
    {"files_ops.race", test_race},
};
LNV_TEST_SUITE_COUNT(files_ops);
