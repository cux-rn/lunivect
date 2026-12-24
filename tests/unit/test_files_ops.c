/*
 * Lunivect Core - tests: making, renaming, deleting and saving files (RFC-0039 sections 4.5, 4.6, 4.8).
 * SPDX-License-Identifier: MIT
 *
 * As test_files.c: each test has a folder of its own among the temporary files, and looks at it with its own system calls.
 */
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
#  include <sys/wait.h>
#  include <unistd.h>
#endif

#define T_REPLACE LNV_FS_REPLACE
#define T_FOLLOW LNV_FS_FOLLOW_LINKS

/* Is this the whole content of the file? */
static bool fo_has(const char *path, const char *text)
{
    char got[64];
    const size_t n = strlen(text);
    return n <= sizeof(got) && files_read(path, got, sizeof(got)) == (int64_t)n && memcmp(got, text, n) == 0;
}

static bool fo_put(const char *path, const char *text) { return files_write(path, text, strlen(text)); }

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
    if (fo_is_there(what)) ok = fo_put(files_in(&p->f, "doc"), fo_old);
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
 * 2 if two calls failed, so that a link to the new file, which could not be undone, may be there as well. */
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
        ok = ok && fo_has(doc, fo_old) && fo_has(files_in(&p->f, "link"), r == LNV_OK ? fo_new : fo_old);
        ok = ok && files_is_link(files_in(&p->f, "link")) == (r != LNV_OK);
    } else {
        ok = ok && (r == LNV_OK ? fo_has(doc, fo_new) : fo_is_there(p->what) ? fo_has(doc, fo_old) : !files_exists(doc) || (left == 2 && fo_has(doc, fo_new)));
        if (p->what == FO_LINK || p->what == FO_LINK_NOWHERE) ok = ok && files_is_link(files_in(&p->f, "link"));
    }
    return ok && names >= expected && names <= expected + left;
}

/* Could the temporary file not be deleted? */
static int fo_left(void)
{
    const char *const name = files_faults.failed;
    return name != NULL && (strcmp(name, "delete") == 0 || strcmp(name, "unlink") == 0) ? 1 : 0;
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
            LNV_CHECK(!files_faults.renamed_unflushed && !files_faults.inherited);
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

LNV_TEST_SUITE(files_ops) = {
    {"files_ops.save_faults", test_save_faults},
};
LNV_TEST_SUITE_COUNT(files_ops);
