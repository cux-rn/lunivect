/*
 * Lunivect - tests: the trash (RFC-0039 section 8.2).
 * SPDX-License-Identifier: MIT
 *
 * Linux: the home of the user is a folder of the test, so nothing gets into the real trash. Windows and macOS: further down.
 * trash_faults.c has the guard.
 * Whatever goes wrong, the file must be where it was or in the trash, once.
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1
#endif
#include "lnv_test.h"

#include "trash_faults.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__linux__) && !defined(__ANDROID__)
#  include <errno.h>
#  include <fcntl.h>
#  include <poll.h>
#  include <pthread.h>
#  include <sched.h>
#  include <sys/mount.h>
#  include <sys/socket.h>
#  include <sys/stat.h>
#  include <sys/un.h>
#  include <sys/wait.h>
#  include <time.h>
#  include <unistd.h>
#elif defined(LNV_PLATFORM_MACOS)
#  include <errno.h>
#  include <limits.h>
#  include <pwd.h>
#  include <sys/stat.h>
#  include <unistd.h>
#elif defined(_WIN32)
#  include "../../src/core/os.h"
#  include <objbase.h>
#  include <sddl.h>
#  include <sherrors.h>
#endif

static void test_args(void)
{
    LNV_CHECK_EQ_INT(lnv_move_to_trash(NULL), LNV_ERR_INVALID_ARGUMENT);
#if defined(__ANDROID__)
    {
        FilesFolder f;
        LNV_REQUIRE(files_folder_begin(&f, "trash"));
        LNV_CHECK(files_put(files_in(&f, "a"), "a"));
        LNV_CHECK_EQ_INT(lnv_move_to_trash(files_in(&f, "a")), LNV_ERR_UNSUPPORTED);
        LNV_CHECK(files_has(files_in(&f, "a"), "a") && files_count(f.path) == 1);
        files_folder_end(&f);
    }
#endif
}

#if defined(__linux__) && !defined(__ANDROID__)

#define TR_HOME "home/.local/share/Trash"
#define TR_VOLUME "work/volume"

static const char *const tr_names[] = {"HOME", "XDG_DATA_HOME", "SNAP", "DBUS_SESSION_BUS_ADDRESS", "XDG_RUNTIME_DIR"};
static char *tr_old[LNV_ARRAY_COUNT(tr_names)];
static FilesFolder tr_folder;

/* A new folder with "home", which is that of the user now, and "work", which is the current one. */
static bool tr_enter(const char *tag)
{
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(tr_names); ++i) {
        const char *const now = getenv(tr_names[i]);
        tr_old[i] = now != NULL ? strdup(now) : NULL;
        LNV_CHECK(unsetenv(tr_names[i]) == 0);
    }
    trash_faults_reset(0, 0u);
    return files_folder_enter(&tr_folder, tag) && files_make_dir(files_in(&tr_folder, "home")) && files_make_dir(files_in(&tr_folder, "work")) &&
           setenv("HOME", files_in(&tr_folder, "home"), 1) == 0;
}

static void tr_leave(void)
{
    size_t i;
    trash_faults_reset(0, 0u);
    for (i = 0u; i < LNV_ARRAY_COUNT(tr_names); ++i) {
        LNV_CHECK((tr_old[i] != NULL ? setenv(tr_names[i], tr_old[i], 1) : unsetenv(tr_names[i])) == 0);
        free(tr_old[i]);
        tr_old[i] = NULL;
    }
    LNV_CHECK(files_folder_leave(&tr_folder));
}

static const char *tr_in(const char *name) { return files_in(&tr_folder, name); }

/* "<trash>/<part>/<name><ending>" */
static const char *tr_at(const char *trash, const char *part, const char *name, const char *ending)
{
    static char text[1200];
    (void)snprintf(text, sizeof(text), "%s/%s/%s%s", trash, part, name, ending);
    return tr_in(text);
}

/* The path that the text of `name` says, without decoding it; "" if the text is not as it has to be. */
static const char *tr_was(const char *trash, const char *name)
{
    static char text[16000];
    const int64_t n = files_read(tr_at(trash, "info", name, ".trashinfo"), text, sizeof(text) - 1u);
    struct tm t;
    char again[60];
    char *end, *date;
    if (n <= 0 || n >= (int64_t)sizeof(text) - 1) return "";
    text[n] = '\0';
    if (strncmp(text, "[Trash Info]\nPath=", 18u) != 0) return "";
    end = strchr(text + 18, '\n');
    if (end == NULL) return "";
    *end = '\0';
    date = end + 1;
    memset(&t, 0, sizeof(t));
    if (sscanf(date, "DeletionDate=%4d-%2d-%2dT%2d:%2d:%2d", &t.tm_year, &t.tm_mon, &t.tm_mday, &t.tm_hour, &t.tm_min, &t.tm_sec) != 6) return "";
    (void)snprintf(again, sizeof(again), "DeletionDate=%04d-%02d-%02dT%02d:%02d:%02d\n", t.tm_year, t.tm_mon, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);
    if (strcmp(date, again) != 0) return "";
    t.tm_year -= 1900;
    t.tm_mon -= 1;
    t.tm_isdst = -1;
    return labs((long)(time(NULL) - mktime(&t))) < 100l ? text + 18 : "";
}

static bool tr_was_here(const char *trash, const char *name, const char *behind)
{
    const char *const was = tr_was(trash, name);
    const size_t n = strlen(tr_folder.path);
    return strncmp(was, tr_folder.path, n) == 0 && was[n] == '/' && strcmp(was + n + 1u, behind) == 0;
}

static int tr_count(const char *trash, const char *part)
{
    char text[600];
    (void)snprintf(text, sizeof(text), "%s/%s", trash, part);
    return files_count(tr_in(text));
}

static bool tr_holds(const char *trash, int n) { return tr_count(trash, "files") == n && tr_count(trash, "info") == n; }

static void test_moves(void)
{
    LNV_REQUIRE(tr_enter("trash"));
    LNV_CHECK(files_put(tr_in("work/a.txt"), "a"));
    LNV_CHECK_OK(faulty_trash(tr_in("work/a.txt")));
    LNV_CHECK(!files_exists(tr_in("work/a.txt")) && files_has(tr_at(TR_HOME, "files", "a.txt", ""), "a") && tr_was_here(TR_HOME, "a.txt", "work/a.txt"));
    LNV_CHECK(tr_holds(TR_HOME, 1) && files_count(tr_in(TR_HOME)) == 2 && files_mode(tr_in(TR_HOME)) == 0700u);
    LNV_CHECK(files_mode(tr_in(TR_HOME "/files")) == 0700u && files_mode(tr_in(TR_HOME "/info")) == 0700u);
    LNV_CHECK_EQ_INT(files_mode(tr_at(TR_HOME, "info", "a.txt", ".trashinfo")) & 077u, 0u);
    /* A folder, with '/' at the end, relative. What is in it comes along. */
    LNV_CHECK(files_make_dir(tr_in("work/d")) && files_make_dir(tr_in("work/d/e")) && files_put(tr_in("work/d/e/doc"), "doc") && files_chdir(tr_in("work")));
    LNV_CHECK_OK(faulty_trash("d//"));
    LNV_CHECK(!files_exists(tr_in("work/d")) && files_has(tr_in(TR_HOME "/files/d/e/doc"), "doc") && tr_was_here(TR_HOME, "d", "work/d"));
    LNV_CHECK(files_put(tr_in("work/b"), "b") && files_make_dir(tr_in("work/d")));
    LNV_CHECK_OK(faulty_trash("d/.././b"));
    LNV_CHECK(tr_was_here(TR_HOME, "b", "work/b"));
    /* Through a link: the text says where the file really was. */
    LNV_CHECK(files_symlink("d", tr_in("work/link"), true) && files_put(tr_in("work/d/c"), "c"));
    LNV_CHECK_OK(faulty_trash("link/c"));
    LNV_CHECK(tr_was_here(TR_HOME, "c", "work/d/c") && files_is_link(tr_in("work/link")) && tr_holds(TR_HOME, 4));
    /* $XDG_DATA_HOME. */
    LNV_CHECK(setenv("XDG_DATA_HOME", tr_in("data"), 1) == 0 && files_put(tr_in("work/x"), "x"));
    LNV_CHECK_OK(faulty_trash("x"));
    LNV_CHECK(files_has(tr_in("data/Trash/files/x"), "x") && tr_was_here("data/Trash", "x", "work/x") && tr_holds(TR_HOME, 4));
    LNV_CHECK_EQ_INT(trash_faults.open, 0);
    LNV_CHECK(files_chdir(tr_folder.path));
    tr_leave();
}

/* The function itself, not the one with the guard. */
static void test_public(void)
{
    LNV_REQUIRE(tr_enter("public"));
    LNV_CHECK(files_put(tr_in("work/a.txt"), "a"));
    LNV_CHECK_OK(lnv_move_to_trash(tr_in("work/a.txt")));
    LNV_CHECK(!files_exists(tr_in("work/a.txt")) && files_has(tr_at(TR_HOME, "files", "a.txt", ""), "a") && tr_was_here(TR_HOME, "a.txt", "work/a.txt"));
    LNV_CHECK_EQ_INT(lnv_move_to_trash(tr_in("work/a.txt")), LNV_ERR_NOT_FOUND);
    tr_leave();
}

/* A link goes there itself; what it leads to stays. */
static void test_links(void)
{
    LNV_REQUIRE(tr_enter("links"));
    LNV_CHECK(files_make_dir(tr_in("work/d")) && files_put(tr_in("work/d/doc"), "doc"));
    LNV_CHECK(files_symlink("d", tr_in("work/to_folder"), true) && files_symlink("d/doc", tr_in("work/to_file"), false) && files_symlink("none", tr_in("work/to_nothing"), false));
    LNV_CHECK_OK(faulty_trash(tr_in("work/to_folder")));
    LNV_CHECK_OK(faulty_trash(tr_in("work/to_file")));
    LNV_CHECK_OK(faulty_trash(tr_in("work/to_nothing")));
    LNV_CHECK(files_count(tr_in("work")) == 1 && files_has(tr_in("work/d/doc"), "doc") && tr_holds(TR_HOME, 3));
    LNV_CHECK(files_is_link(tr_at(TR_HOME, "files", "to_folder", "")) && files_is_link(tr_at(TR_HOME, "files", "to_file", "")) && files_is_link(tr_at(TR_HOME, "files", "to_nothing", "")));
    /* With '/' at the end it is the link all the same, as in files.h. */
    LNV_CHECK(files_symlink("d", tr_in("work/again"), true));
    LNV_CHECK_OK(faulty_trash(tr_in("work/again/")));
    LNV_CHECK(files_has(tr_in("work/d/doc"), "doc") && files_is_link(tr_at(TR_HOME, "files", "again", "")));
    tr_leave();
}

/* Names that are there already get a number, in front of the ending. Everything can be found again. */
static void test_names(void)
{
    static const struct { const char *name, *second, *encoded; } rows[] = {
        {"a.txt", "a.2.txt", "a.txt"}, {"a", "a.2", "a"}, {".profile", ".profile.2", ".profile"}, {"a.tar.gz", "a.tar.2.gz", "a.tar.gz"}, {"a.", "a.2.", "a."},
        {"100% a b", "100% a b.2", "100%25%20a%20b"}, {"\xE4\xB8\xAD.m", "\xE4\xB8\xAD.2.m", "%E4%B8%AD.m"}, {"a\nb=[x]", "a\nb=[x].2", "a%0Ab%3D%5Bx%5D"},
        {"a.no ending, too long", "a.no ending, too long.2", "a.no%20ending%2C%20too%20long"}, {"..a", "..2.a", "..a"}, {"~-_.x", "~-_.2.x", "~-_.x"}};
    char name[300], path[600], was[1200];
    LnvDir *dir = NULL;
    LnvDirEntry entry;
    size_t i;
    int k, listed = 0, as_long = 0;
    LNV_REQUIRE(tr_enter("names"));
    for (i = 0u; i < LNV_ARRAY_COUNT(rows); ++i) {
        (void)snprintf(path, sizeof(path), "work/%s", rows[i].name);
        (void)snprintf(was, sizeof(was), "work/%s", rows[i].encoded);
        for (k = 1; k <= 2; ++k) {
            const char *const there = k == 1 ? rows[i].name : rows[i].second;
            LNV_CHECK(files_put(tr_in(path), k == 1 ? "first" : "second"));
            LNV_CHECK_OK(faulty_trash(tr_in(path)));
            if (!files_has(tr_at(TR_HOME, "files", there, ""), k == 1 ? "first" : "second") || !tr_was_here(TR_HOME, there, was)) {
                lnv_test_failf(__FILE__, __LINE__, "row %u, %d: \"%s\"", (unsigned)i, k, tr_was(TR_HOME, there));
            }
        }
    }
    LNV_CHECK(tr_holds(TR_HOME, 2 * (int)LNV_ARRAY_COUNT(rows)));
    /* The longest name: the text needs ten more bytes. Cut between two characters, and not in the ending. */
    for (k = 0; k < 8; ++k) {
        const size_t stem = k < 6 ? 251u : k == 6 ? 246u : 242u;
        memset(name, 'n', sizeof(name));
        for (i = (size_t)(k % 3); i + 3u <= stem; i += 3u) memcpy(name + i, "\xE4\xB8\xAD", 3u);
        memcpy(name + stem, ".txt", 5u);
        (void)snprintf(path, sizeof(path), "work/%s", name);
        LNV_CHECK(files_put(tr_in(path), "long"));
        LNV_CHECK_OK(faulty_trash(tr_in(path)));
        LNV_CHECK(!files_exists(tr_in(path)));
    }
    LNV_CHECK(tr_holds(TR_HOME, 2 * (int)LNV_ARRAY_COUNT(rows) + 8));
    LNV_CHECK_OK(lnv_dir_open(NULL, tr_in(TR_HOME "/files"), 0u, &dir));
    while (lnv_dir_next(dir, &entry) == LNV_OK && entry.name != NULL) {
        ++listed;
        if (entry.name_len >= 240u && entry.name_len <= 245u && strcmp(entry.name + entry.name_len - 4u, ".txt") == 0) ++as_long;
    }
    LNV_CHECK(lnv_dir_skipped(dir) == 0u && listed == 2 * (int)LNV_ARRAY_COUNT(rows) + 8 && as_long == 8);     /* skipped: not UTF-8 any more */
    lnv_dir_close(dir);
    /* The same name very often. */
    for (k = 0; k < 110; ++k) {
        LNV_CHECK(files_put(tr_in("work/same.txt"), "same"));
        LNV_CHECK_OK(faulty_trash(tr_in("work/same.txt")));
    }
    LNV_CHECK(tr_holds(TR_HOME, 2 * (int)LNV_ARRAY_COUNT(rows) + 118) && files_exists(tr_at(TR_HOME, "files", "same.20.txt", "")));
    /* Where names can only be shorter. */
    trash_faults.short_names = 143u;
    LNV_CHECK(files_put(tr_in(path), "long"));
    LNV_CHECK_OK(faulty_trash(tr_in(path)));
    LNV_CHECK(tr_holds(TR_HOME, 2 * (int)LNV_ARRAY_COUNT(rows) + 119));
    trash_faults.short_names = 20u;
    LNV_CHECK(files_put(tr_in(path), "long"));
    LNV_CHECK_EQ_INT(faulty_trash(tr_in(path)), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(files_has(tr_in(path), "long"));
    tr_leave();
}

/* Left by a program that did not get to the end: a file without a text, a text without a file. */
static void test_half(void)
{
    LNV_REQUIRE(tr_enter("half"));
    LNV_CHECK(files_put(tr_in("work/a"), "0"));
    LNV_CHECK_OK(faulty_trash(tr_in("work/a")));
    LNV_CHECK(files_remove(tr_at(TR_HOME, "info", "a", ".trashinfo")) && files_put(tr_at(TR_HOME, "info", "b", ".trashinfo"), "x"));
    LNV_CHECK(files_put(tr_in("work/a"), "1") && files_put(tr_in("work/b"), "2"));
    LNV_CHECK_OK(faulty_trash(tr_in("work/a")));
    LNV_CHECK_OK(faulty_trash(tr_in("work/b")));
    LNV_CHECK(files_has(tr_at(TR_HOME, "files", "a", ""), "0") && !files_exists(tr_at(TR_HOME, "info", "a", ".trashinfo")));
    LNV_CHECK(files_has(tr_at(TR_HOME, "files", "a.2", ""), "1") && tr_was_here(TR_HOME, "a.2", "work/a"));
    LNV_CHECK(files_has(tr_at(TR_HOME, "info", "b", ".trashinfo"), "x") && !files_exists(tr_at(TR_HOME, "files", "b", "")));
    LNV_CHECK(files_has(tr_at(TR_HOME, "files", "b.2", ""), "2") && tr_was_here(TR_HOME, "b.2", "work/b"));
    /* Hard link to an orphaned entry in files/ with the same basename (KI-2106 #2): source must actually move to h.2. */
    LNV_CHECK(files_put(tr_in("work/h"), "hard") && files_hard_link(tr_in("work/h"), tr_at(TR_HOME, "files", "h", "")));
    LNV_CHECK_OK(faulty_trash(tr_in("work/h")));
    LNV_CHECK(!files_exists(tr_in("work/h")) && files_has(tr_at(TR_HOME, "files", "h", ""), "hard") && !files_exists(tr_at(TR_HOME, "info", "h", ".trashinfo")));
    LNV_CHECK(files_has(tr_at(TR_HOME, "files", "h.2", ""), "hard") && tr_was_here(TR_HOME, "h.2", "work/h"));
    /* Rename succeeded on the server before returning EIO (KI-2106 #1): keep .trashinfo and report LNV_OK. */
    LNV_CHECK(files_put(tr_in("work/nfs"), "net"));
    trash_faults.rename_moved = true;
    LNV_CHECK_OK(faulty_trash(tr_in("work/nfs")));
    trash_faults.rename_moved = false;
    LNV_CHECK(!files_exists(tr_in("work/nfs")) && files_has(tr_at(TR_HOME, "files", "nfs", ""), "net") && tr_was_here(TR_HOME, "nfs", "work/nfs"));
    tr_leave();
}

static void test_refused(void)
{
    char *const big = (char *)malloc(LNV_FS_MAX_PATH_BYTES + 3u);
    LNV_REQUIRE(big != NULL && tr_enter("refused"));
    LNV_CHECK(files_put(tr_in("work/a"), "a") && files_make_dir(tr_in("work/d")) && files_chdir(tr_in("work")));
    LNV_CHECK_EQ_INT(faulty_trash("none"), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(faulty_trash("none/none"), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(faulty_trash("a/none"), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(faulty_trash(""), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(faulty_trash("."), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(faulty_trash("d/."), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(faulty_trash("d/.."), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(faulty_trash("a\xFF"), LNV_ERR_INVALID_ARGUMENT);
    memset(big, 'a', LNV_FS_MAX_PATH_BYTES + 3u);
    big[LNV_FS_MAX_PATH_BYTES + 1u] = '\0';
    LNV_CHECK_EQ_INT(faulty_trash(big), LNV_ERR_LIMIT_EXCEEDED);
    big[256] = '\0';
    LNV_CHECK_EQ_INT(faulty_trash(big), LNV_ERR_LIMIT_EXCEEDED);
    /* Nothing of the trash has been made for these. */
    LNV_CHECK(files_count(tr_in("home")) == 0 && files_count(tr_in("work")) == 2);
    /* What is in there already, and the trash itself with the folders around it. */
    LNV_CHECK_OK(faulty_trash("a"));
    LNV_CHECK_EQ_INT(faulty_trash(tr_at(TR_HOME, "files", "a", "")), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(faulty_trash(tr_in(TR_HOME "/files")), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(faulty_trash(tr_in(TR_HOME)), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(faulty_trash(tr_in("home")), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(tr_holds(TR_HOME, 1) && files_has(tr_at(TR_HOME, "files", "a", ""), "a"));
    /* A folder with that name that is no trash. */
    LNV_CHECK(files_make_dir(tr_in("work/files")) && files_put(tr_in("work/files/a"), "2"));
    LNV_CHECK_OK(faulty_trash("files/a"));
    LNV_CHECK(tr_holds(TR_HOME, 2));
    LNV_CHECK(files_make_dir(tr_in("work/other")) && files_make_dir(tr_in("work/info")) && files_put(tr_in("work/other/b"), "3") && files_put(tr_in("work/info/b.trashinfo"), "x"));
    LNV_CHECK_OK(faulty_trash("other/b"));
    LNV_CHECK(tr_holds(TR_HOME, 3));
    /* Where it really is, the path is too long. */
    LNV_CHECK(files_make_long(tr_in("work/d"), 3990u, big, LNV_FS_MAX_PATH_BYTES + 3u) && files_symlink(big, tr_in("work/short"), true));
    memcpy(big, "short/", 6u);
    memset(big + 6, 'z', 200u);
    big[206] = '\0';
    LNV_CHECK(files_put(big, "far"));
    LNV_CHECK_EQ_INT(faulty_trash(big), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(files_has(big, "far") && files_remove(big) && files_remove(tr_in("work/d")) && files_make_dir(tr_in("work/d")));
    LNV_CHECK(files_chdir(tr_folder.path));
    if (files_is_root()) {
        printf("  SKIP: everything is allowed to root\n");
    } else {
        LNV_CHECK(files_put(tr_in("work/d/a"), "3") && files_set_mode(tr_in("work/d"), 0500u));
        LNV_CHECK_EQ_INT(faulty_trash(tr_in("work/d/a")), LNV_ERR_ACCESS_DENIED);
        LNV_CHECK_EQ_INT(faulty_trash(tr_in("work/d")), LNV_ERR_ACCESS_DENIED);        /* to move a folder is to change its ".." */
        LNV_CHECK(files_has(tr_in("work/d/a"), "3") && tr_holds(TR_HOME, 3));
        LNV_CHECK(files_set_mode(tr_in("work/d"), 0700u) && files_set_mode(tr_in("work/d/a"), 0u));
        LNV_CHECK_OK(faulty_trash(tr_in("work/d/a")));      /* what is in the file does not matter */
    }
    tr_leave();
    free(big);
}

static void test_boxed(void)
{
    LNV_REQUIRE(tr_enter("boxed"));
    LNV_CHECK(files_put(tr_in("work/a"), "a"));
    LNV_CHECK(setenv("SNAP", "/snap/player/1", 1) == 0);
    LNV_CHECK_EQ_INT(faulty_trash(tr_in("work/a")), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(setenv("SNAP", "", 1) == 0);
    trash_faults.flatpak = true;
    LNV_CHECK_EQ_INT(faulty_trash(tr_in("work/a")), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(faulty_trash(tr_in("work/b")), LNV_ERR_NOT_FOUND);
    LNV_CHECK(files_has(tr_in("work/a"), "a") && files_count(tr_in("home")) == 0 && files_count(tr_in("work")) == 1);
    trash_faults.flatpak = false;
    LNV_CHECK_OK(faulty_trash(tr_in("work/a")));
    tr_leave();
}

/* ---- Fake org.freedesktop.portal.Trash D-Bus server (KI-2056) ------------------------ */

typedef enum TrPortalMode_ {
    TR_PORTAL_OK_ = 0,
    TR_PORTAL_RESULT_0_ = 1,
    TR_PORTAL_RESULT_2_ = 2,
    TR_PORTAL_DBUS_ERR_ = 3,
    TR_PORTAL_HANG_ = 4,
    TR_PORTAL_NO_UNIX_FD_ = 5
} TrPortalMode_;

typedef struct TrPortalSrv_ {
    int listen_fd;
    int stop_pipe[2];
    pthread_t thread;
    bool started;
    pthread_mutex_t mu;
    TrPortalMode_ mode;
    const char *remove_path;
    bool remove_is_dir;
    uint32_t calls;
    bool saw_iface_and_method;
    int last_fd_count;
    int last_fd_flags;
    mode_t last_st_mode;
    dev_t last_st_dev;
    ino_t last_st_ino;
} TrPortalSrv_;

static void tr_portal_write_all_(int fd, const void *buf, size_t len)
{
    const unsigned char *p = (const unsigned char *)buf;
    while (len > 0u) {
        ssize_t n = send(fd, p, len, MSG_NOSIGNAL);
        if (n > 0) {
            p += (size_t)n;
            len -= (size_t)n;
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            break;
        }
    }
}

static bool tr_portal_read_line_(int fd, int stop_fd, char *out, size_t cap)
{
    size_t len = 0u;
    for (;;) {
        struct pollfd pfds[2];
        unsigned char ch = 0u;
        ssize_t n;
        pfds[0].fd = stop_fd;
        pfds[0].events = POLLIN;
        pfds[0].revents = 0;
        pfds[1].fd = fd;
        pfds[1].events = POLLIN;
        pfds[1].revents = 0;
        if (poll(pfds, 2u, 2000) <= 0) return false;
        if ((pfds[0].revents & POLLIN) != 0) return false;
        n = recv(fd, &ch, 1u, 0);
        if (n <= 0) return false;
        if (len == 0u && ch == 0u) continue; /* leading NUL credential byte */
        if (ch == '\n') {
            if (len > 0u && out[len - 1u] == '\r') len--;
            out[len] = '\0';
            return true;
        }
        if (len + 1u < cap) out[len++] = (char)ch;
    }
}

static bool tr_portal_recv_exact_(int fd, int stop_fd, unsigned char *buf, size_t need, int *fds, int *fd_count,
                                  int fd_cap)
{
    size_t got = 0u;
    while (got < need) {
        struct pollfd pfds[2];
        struct msghdr msg;
        struct iovec iov;
        union {
            struct cmsghdr align;
            unsigned char bytes[CMSG_SPACE(sizeof(int) * 8)];
        } ctrl;
        ssize_t n;
        pfds[0].fd = stop_fd;
        pfds[0].events = POLLIN;
        pfds[0].revents = 0;
        pfds[1].fd = fd;
        pfds[1].events = POLLIN;
        pfds[1].revents = 0;
        if (poll(pfds, 2u, 2000) <= 0) return false;
        if ((pfds[0].revents & POLLIN) != 0) return false;
        memset(&msg, 0, sizeof(msg));
        memset(&ctrl, 0, sizeof(ctrl));
        iov.iov_base = buf + got;
        iov.iov_len = need - got;
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1u;
        msg.msg_control = ctrl.bytes;
        msg.msg_controllen = sizeof(ctrl.bytes);
        n = recvmsg(fd, &msg, MSG_CMSG_CLOEXEC);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        got += (size_t)n;
        if (fds != NULL && fd_count != NULL) {
            struct cmsghdr *cm;
            for (cm = CMSG_FIRSTHDR(&msg); cm != NULL; cm = CMSG_NXTHDR(&msg, cm)) {
                if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS) {
                    size_t data_len = (size_t)(cm->cmsg_len - CMSG_LEN(0));
                    size_t count = data_len / sizeof(int), i;
                    for (i = 0u; i < count; ++i) {
                        int rfd = -1;
                        memcpy(&rfd, CMSG_DATA(cm) + i * sizeof(int), sizeof(int));
                        if (*fd_count < fd_cap) fds[(*fd_count)++] = rfd;
                        else (void)close(rfd);
                    }
                }
            }
        }
    }
    return true;
}

static uint32_t tr_u32_le_(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void tr_put_u32_le_(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v & 0xFFu);
    p[1] = (unsigned char)((v >> 8) & 0xFFu);
    p[2] = (unsigned char)((v >> 16) & 0xFFu);
    p[3] = (unsigned char)((v >> 24) & 0xFFu);
}

static bool tr_mem_contains_(const unsigned char *hay, size_t hlen, const char *needle)
{
    size_t nlen = strlen(needle), i;
    if (nlen == 0u || nlen > hlen) return false;
    for (i = 0u; i + nlen <= hlen; ++i) {
        if (memcmp(hay + i, needle, nlen) == 0) return true;
    }
    return false;
}

static bool tr_portal_recv_dbus_(int fd, int stop_fd, unsigned char *buf, size_t cap, size_t *out_len,
                                 uint32_t *out_serial, int *fds, int *fd_count, int fd_cap)
{
    uint32_t body_len, hdr_len;
    size_t padded_hdr, total;
    if (!tr_portal_recv_exact_(fd, stop_fd, buf, 16u, fds, fd_count, fd_cap)) return false;
    body_len = tr_u32_le_(buf + 4u);
    *out_serial = tr_u32_le_(buf + 8u);
    hdr_len = tr_u32_le_(buf + 12u);
    padded_hdr = 16u + (((size_t)hdr_len + 7u) & ~7u);
    total = padded_hdr + (size_t)body_len;
    if (total > cap) return false;
    if (total > 16u && !tr_portal_recv_exact_(fd, stop_fd, buf + 16u, total - 16u, fds, fd_count, fd_cap)) return false;
    *out_len = total;
    return true;
}

static void tr_portal_send_hello_reply_(int fd, uint32_t reply_serial, uint32_t srv_serial)
{
    unsigned char pkt[41];
    memset(pkt, 0, sizeof(pkt));
    pkt[0] = (unsigned char)'l';
    pkt[1] = 2u; /* METHOD_RETURN */
    pkt[3] = 1u; /* protocol version */
    tr_put_u32_le_(pkt + 4u, 9u); /* body_len: u32(4) + ":1.1\0" */
    tr_put_u32_le_(pkt + 8u, srv_serial);
    tr_put_u32_le_(pkt + 12u, 15u); /* header fields array len */
    /* Field 5: REPLY_SERIAL */
    pkt[16] = 5u; pkt[17] = 1u; pkt[18] = (unsigned char)'u'; pkt[19] = 0u;
    tr_put_u32_le_(pkt + 20u, reply_serial);
    /* Field 8: SIGNATURE = "s" */
    pkt[24] = 8u; pkt[25] = 1u; pkt[26] = (unsigned char)'g'; pkt[27] = 0u;
    pkt[28] = 1u; pkt[29] = (unsigned char)'s'; pkt[30] = 0u;
    /* Body: string ":1.1" */
    tr_put_u32_le_(pkt + 32u, 4u);
    memcpy(pkt + 36u, ":1.1", 5u);
    tr_portal_write_all_(fd, pkt, sizeof(pkt));
}

static void tr_portal_send_u32_reply_(int fd, uint32_t reply_serial, uint32_t srv_serial, uint32_t val)
{
    unsigned char pkt[36];
    memset(pkt, 0, sizeof(pkt));
    pkt[0] = (unsigned char)'l';
    pkt[1] = 2u; /* METHOD_RETURN */
    pkt[3] = 1u;
    tr_put_u32_le_(pkt + 4u, 4u);
    tr_put_u32_le_(pkt + 8u, srv_serial);
    tr_put_u32_le_(pkt + 12u, 15u);
    pkt[16] = 5u; pkt[17] = 1u; pkt[18] = (unsigned char)'u'; pkt[19] = 0u;
    tr_put_u32_le_(pkt + 20u, reply_serial);
    pkt[24] = 8u; pkt[25] = 1u; pkt[26] = (unsigned char)'g'; pkt[27] = 0u;
    pkt[28] = 1u; pkt[29] = (unsigned char)'u'; pkt[30] = 0u;
    tr_put_u32_le_(pkt + 32u, val);
    tr_portal_write_all_(fd, pkt, sizeof(pkt));
}

static void tr_portal_send_error_(int fd, uint32_t reply_serial, uint32_t srv_serial, const char *err_name)
{
    unsigned char pkt[160];
    size_t nlen = strlen(err_name);
    size_t f4_end = 16u + 4u + 4u + nlen + 1u;
    size_t f5_off = (f4_end + 7u) & ~7u;
    size_t hdr_arr_len = (f5_off + 8u) - 16u;
    size_t total = 16u + ((hdr_arr_len + 7u) & ~7u);
    memset(pkt, 0, sizeof(pkt));
    pkt[0] = (unsigned char)'l';
    pkt[1] = 3u; /* ERROR */
    pkt[3] = 1u;
    tr_put_u32_le_(pkt + 4u, 0u);
    tr_put_u32_le_(pkt + 8u, srv_serial);
    tr_put_u32_le_(pkt + 12u, (uint32_t)hdr_arr_len);
    /* Field 4: ERROR_NAME */
    pkt[16] = 4u; pkt[17] = 1u; pkt[18] = (unsigned char)'s'; pkt[19] = 0u;
    tr_put_u32_le_(pkt + 20u, (uint32_t)nlen);
    memcpy(pkt + 24u, err_name, nlen + 1u);
    /* Field 5: REPLY_SERIAL */
    pkt[f5_off] = 5u; pkt[f5_off + 1u] = 1u; pkt[f5_off + 2u] = (unsigned char)'u'; pkt[f5_off + 3u] = 0u;
    tr_put_u32_le_(pkt + f5_off + 4u, reply_serial);
    tr_portal_write_all_(fd, pkt, total);
}

static void tr_portal_handle_client_(TrPortalSrv_ *s, int cfd)
{
    char line[256];
    unsigned char msg[4096];
    size_t mlen = 0u;
    uint32_t serial = 0u, srv_serial = 1u;
    int fds[8], fd_count = 0, i;
    TrPortalMode_ mode;
    const char *rm_path;
    bool rm_dir;

    pthread_mutex_lock(&s->mu);
    mode = s->mode;
    rm_path = s->remove_path;
    rm_dir = s->remove_is_dir;
    pthread_mutex_unlock(&s->mu);

    if (mode == TR_PORTAL_HANG_) {
        struct pollfd pfd;
        pfd.fd = s->stop_pipe[0];
        pfd.events = POLLIN;
        pfd.revents = 0;
        (void)poll(&pfd, 1u, 1500);
        return;
    }

    while (tr_portal_read_line_(cfd, s->stop_pipe[0], line, sizeof(line))) {
        if (strncmp(line, "AUTH", 4u) == 0) {
            const char *ok = "OK 0123456789abcdef0123456789abcdef\r\n";
            tr_portal_write_all_(cfd, ok, strlen(ok));
        } else if (strcmp(line, "NEGOTIATE_UNIX_FD") == 0) {
            const char *ans = mode == TR_PORTAL_NO_UNIX_FD_ ? "ERROR\r\n" : "AGREE_UNIX_FD\r\n";
            tr_portal_write_all_(cfd, ans, strlen(ans));
        } else if (strcmp(line, "BEGIN") == 0) {
            break;
        } else {
            const char *rej = "REJECTED EXTERNAL\r\n";
            tr_portal_write_all_(cfd, rej, strlen(rej));
        }
    }

    /* 1. Hello */
    if (!tr_portal_recv_dbus_(cfd, s->stop_pipe[0], msg, sizeof(msg), &mlen, &serial, fds, &fd_count, 8)) goto out;
    for (i = 0; i < fd_count; ++i) (void)close(fds[i]);
    fd_count = 0;
    tr_portal_send_hello_reply_(cfd, serial, srv_serial++);

    if (mode == TR_PORTAL_NO_UNIX_FD_) goto out;

    /* 2. TrashFile */
    if (!tr_portal_recv_dbus_(cfd, s->stop_pipe[0], msg, sizeof(msg), &mlen, &serial, fds, &fd_count, 8)) goto out;
    {
        bool ok_names = tr_mem_contains_(msg, mlen, "org.freedesktop.portal.Trash") &&
                        tr_mem_contains_(msg, mlen, "TrashFile") &&
                        tr_mem_contains_(msg, mlen, "/org/freedesktop/portal/desktop");
        int fl = -1;
        struct stat st;
        memset(&st, 0, sizeof(st));
        if (fd_count >= 1) {
            fl = fcntl(fds[0], F_GETFL);
            (void)fstat(fds[0], &st);
        }
        pthread_mutex_lock(&s->mu);
        s->calls++;
        s->saw_iface_and_method = ok_names;
        s->last_fd_count = fd_count;
        s->last_fd_flags = fl;
        s->last_st_mode = st.st_mode;
        s->last_st_dev = st.st_dev;
        s->last_st_ino = st.st_ino;
        pthread_mutex_unlock(&s->mu);
    }
    for (i = 0; i < fd_count; ++i) (void)close(fds[i]);
    fd_count = 0;

    if (mode == TR_PORTAL_OK_) {
        if (rm_path != NULL) {
            if (rm_dir) (void)rmdir(rm_path);
            else (void)unlink(rm_path);
        }
        tr_portal_send_u32_reply_(cfd, serial, srv_serial++, 1u);
    } else if (mode == TR_PORTAL_RESULT_0_) {
        tr_portal_send_u32_reply_(cfd, serial, srv_serial++, 0u);
    } else if (mode == TR_PORTAL_RESULT_2_) {
        tr_portal_send_u32_reply_(cfd, serial, srv_serial++, 2u);
    } else if (mode == TR_PORTAL_DBUS_ERR_) {
        tr_portal_send_error_(cfd, serial, srv_serial++, "org.freedesktop.DBus.Error.ServiceUnknown");
    }

out:
    for (i = 0; i < fd_count; ++i) (void)close(fds[i]);
}

static void *tr_portal_thread_(void *arg)
{
    TrPortalSrv_ *s = (TrPortalSrv_ *)arg;
    for (;;) {
        struct pollfd pfds[2];
        int cfd;
        pfds[0].fd = s->stop_pipe[0];
        pfds[0].events = POLLIN;
        pfds[0].revents = 0;
        pfds[1].fd = s->listen_fd;
        pfds[1].events = POLLIN;
        pfds[1].revents = 0;
        if (poll(pfds, 2u, 2000) < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if ((pfds[0].revents & POLLIN) != 0) break;
        if ((pfds[1].revents & POLLIN) == 0) continue;
        cfd = accept4(s->listen_fd, NULL, NULL, SOCK_CLOEXEC);
        if (cfd < 0) continue;
        tr_portal_handle_client_(s, cfd);
        (void)close(cfd);
    }
    return NULL;
}

static bool tr_portal_start_(TrPortalSrv_ *s, const char *sock_path)
{
    struct sockaddr_un sa;
    size_t plen = strlen(sock_path);
    memset(s, 0, sizeof(*s));
    s->listen_fd = -1;
    s->stop_pipe[0] = s->stop_pipe[1] = -1;
    if (plen >= sizeof(sa.sun_path)) return false;
    if (pipe2(s->stop_pipe, O_CLOEXEC) != 0) return false;
    s->listen_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s->listen_fd < 0) return false;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    memcpy(sa.sun_path, sock_path, plen + 1u);
    (void)unlink(sock_path);
    if (bind(s->listen_fd, (const struct sockaddr *)&sa, (socklen_t)sizeof(sa)) != 0 ||
        listen(s->listen_fd, 4) != 0) {
        return false;
    }
    if (pthread_mutex_init(&s->mu, NULL) != 0) return false;
    if (pthread_create(&s->thread, NULL, tr_portal_thread_, s) != 0) {
        pthread_mutex_destroy(&s->mu);
        return false;
    }
    s->started = true;
    return true;
}

static void tr_portal_stop_(TrPortalSrv_ *s)
{
    if (s->started) {
        char b = 'q';
        if (write(s->stop_pipe[1], &b, 1u) < 0) {
            /* best-effort wake */
        }
        (void)pthread_join(s->thread, NULL);
        pthread_mutex_destroy(&s->mu);
        s->started = false;
    }
    if (s->listen_fd >= 0) (void)close(s->listen_fd);
    if (s->stop_pipe[0] >= 0) (void)close(s->stop_pipe[0]);
    if (s->stop_pipe[1] >= 0) (void)close(s->stop_pipe[1]);
    s->listen_fd = s->stop_pipe[0] = s->stop_pipe[1] = -1;
}

/* KI-2056: Flatpak / Snap trash via org.freedesktop.portal.Trash.TrashFile over a private fake bus. */
static void test_portal(void)
{
    TrPortalSrv_ srv;
    char sock_path[512];
    char addr[600];
    char rm_buf[600];
    struct stat st;
    int n;

    LNV_REQUIRE(tr_enter("portal"));
    n = snprintf(sock_path, sizeof(sock_path), "%s/portal.sock", tr_folder.path);
    LNV_REQUIRE(n > 0 && (size_t)n < sizeof(sock_path));
    n = snprintf(addr, sizeof(addr), "unix:path=%s", sock_path);
    LNV_REQUIRE(n > 0 && (size_t)n < sizeof(addr));
    LNV_REQUIRE(tr_portal_start_(&srv, sock_path));
    LNV_CHECK(setenv("DBUS_SESSION_BUS_ADDRESS", addr, 1) == 0);
    trash_faults.flatpak = true;

    /* 1. Regular file in Flatpak: opened O_RDWR (no O_PATH), fd inode matches, result 1 -> LNV_OK. */
    LNV_CHECK(files_put(tr_in("work/reg.txt"), "hello"));
    LNV_CHECK(lstat(tr_in("work/reg.txt"), &st) == 0);
    n = snprintf(rm_buf, sizeof(rm_buf), "%s", tr_in("work/reg.txt"));
    LNV_REQUIRE(n > 0 && (size_t)n < sizeof(rm_buf));
    pthread_mutex_lock(&srv.mu);
    srv.mode = TR_PORTAL_OK_;
    srv.remove_path = rm_buf;
    srv.remove_is_dir = false;
    pthread_mutex_unlock(&srv.mu);
    LNV_CHECK_OK(faulty_trash(tr_in("work/reg.txt")));
    LNV_CHECK(!files_exists(tr_in("work/reg.txt")));
    LNV_CHECK_EQ_INT(trash_faults.open, 0);
    pthread_mutex_lock(&srv.mu);
    LNV_CHECK_EQ_U64(srv.calls, 1u);
    LNV_CHECK(srv.saw_iface_and_method);
    LNV_CHECK_EQ_INT(srv.last_fd_count, 1);
    LNV_CHECK_EQ_INT(srv.last_fd_flags & O_ACCMODE, O_RDWR);
#if defined(O_PATH)
    LNV_CHECK_EQ_INT(srv.last_fd_flags & O_PATH, 0);
#endif
    LNV_CHECK(S_ISREG(srv.last_st_mode) && srv.last_st_dev == st.st_dev && srv.last_st_ino == st.st_ino);
    pthread_mutex_unlock(&srv.mu);

    /* 2. Regular file in Snap also uses the Trash portal. */
    trash_faults.flatpak = false;
    LNV_CHECK(setenv("SNAP", "/snap/app/1", 1) == 0);
    LNV_CHECK(files_put(tr_in("work/snap.txt"), "snap"));
    n = snprintf(rm_buf, sizeof(rm_buf), "%s", tr_in("work/snap.txt"));
    LNV_REQUIRE(n > 0 && (size_t)n < sizeof(rm_buf));
    pthread_mutex_lock(&srv.mu);
    srv.mode = TR_PORTAL_OK_;
    srv.remove_path = rm_buf;
    srv.remove_is_dir = false;
    pthread_mutex_unlock(&srv.mu);
    LNV_CHECK_OK(faulty_trash(tr_in("work/snap.txt")));
    LNV_CHECK(!files_exists(tr_in("work/snap.txt")));
    LNV_CHECK(unsetenv("SNAP") == 0);
    trash_faults.flatpak = true;

    /* 3. Directory in Flatpak: opened O_PATH | O_RDONLY WITHOUT O_NOFOLLOW (required by xdp_app_info_get_path_for_fd). */
    LNV_CHECK(files_make_dir(tr_in("work/dir")));
    LNV_CHECK(lstat(tr_in("work/dir"), &st) == 0);
    n = snprintf(rm_buf, sizeof(rm_buf), "%s", tr_in("work/dir"));
    LNV_REQUIRE(n > 0 && (size_t)n < sizeof(rm_buf));
    pthread_mutex_lock(&srv.mu);
    srv.mode = TR_PORTAL_OK_;
    srv.remove_path = rm_buf;
    srv.remove_is_dir = true;
    pthread_mutex_unlock(&srv.mu);
    LNV_CHECK_OK(faulty_trash(tr_in("work/dir")));
    LNV_CHECK(!files_exists(tr_in("work/dir")));
    LNV_CHECK_EQ_INT(trash_faults.open, 0);
    pthread_mutex_lock(&srv.mu);
    LNV_CHECK_EQ_INT(srv.last_fd_count, 1);
#if defined(O_PATH)
    LNV_CHECK_EQ_INT(srv.last_fd_flags & O_PATH, O_PATH);
#endif
    LNV_CHECK_EQ_INT(srv.last_fd_flags & O_NOFOLLOW, 0);
    LNV_CHECK(S_ISDIR(srv.last_st_mode) && srv.last_st_dev == st.st_dev && srv.last_st_ino == st.st_ino);
    pthread_mutex_unlock(&srv.mu);

    /* 4. Symlinks (valid and dangling): never followed, never sent to portal, LNV_ERR_UNSUPPORTED, target untouched. */
    {
        uint32_t calls_before;
        LNV_CHECK(files_put(tr_in("work/target.txt"), "keep"));
        LNV_CHECK(symlink(tr_in("work/target.txt"), tr_in("work/link_ok")) == 0);
        LNV_CHECK(symlink(tr_in("work/no_such"), tr_in("work/link_bad")) == 0);
        pthread_mutex_lock(&srv.mu);
        calls_before = srv.calls;
        pthread_mutex_unlock(&srv.mu);
        LNV_CHECK_EQ_INT(faulty_trash(tr_in("work/link_ok")), LNV_ERR_UNSUPPORTED);
        LNV_CHECK_EQ_INT(faulty_trash(tr_in("work/link_bad")), LNV_ERR_UNSUPPORTED);
        LNV_CHECK(files_has(tr_in("work/target.txt"), "keep"));
        LNV_CHECK(lstat(tr_in("work/link_ok"), &st) == 0 && S_ISLNK(st.st_mode));
        LNV_CHECK(lstat(tr_in("work/link_bad"), &st) == 0 && S_ISLNK(st.st_mode));
        pthread_mutex_lock(&srv.mu);
        LNV_CHECK_EQ_U64(srv.calls, calls_before);
        pthread_mutex_unlock(&srv.mu);
    }

    /* 5. Read-only regular file (unless root): O_RDWR denied -> LNV_ERR_ACCESS_DENIED, portal not called. */
    if (geteuid() != 0u) {
        uint32_t calls_before;
        LNV_CHECK(files_put(tr_in("work/ro.txt"), "ro"));
        LNV_CHECK(chmod(tr_in("work/ro.txt"), 0444) == 0);
        pthread_mutex_lock(&srv.mu);
        calls_before = srv.calls;
        pthread_mutex_unlock(&srv.mu);
        LNV_CHECK_EQ_INT(faulty_trash(tr_in("work/ro.txt")), LNV_ERR_ACCESS_DENIED);
        LNV_CHECK(files_has(tr_in("work/ro.txt"), "ro"));
        pthread_mutex_lock(&srv.mu);
        LNV_CHECK_EQ_U64(srv.calls, calls_before);
        pthread_mutex_unlock(&srv.mu);
        LNV_CHECK(chmod(tr_in("work/ro.txt"), 0644) == 0);
    }

    /* 6. Portal returns result == 0, unknown result == 2, D-Bus error, or refuses Unix FD -> LNV_ERR_UNSUPPORTED. */
    LNV_CHECK(files_put(tr_in("work/fail.txt"), "stay"));
    {
        static const TrPortalMode_ modes[] = {
            TR_PORTAL_RESULT_0_, TR_PORTAL_RESULT_2_, TR_PORTAL_DBUS_ERR_, TR_PORTAL_NO_UNIX_FD_
        };
        size_t i;
        for (i = 0u; i < LNV_ARRAY_COUNT(modes); ++i) {
            pthread_mutex_lock(&srv.mu);
            srv.mode = modes[i];
            srv.remove_path = NULL;
            pthread_mutex_unlock(&srv.mu);
            LNV_CHECK_EQ_INT(faulty_trash(tr_in("work/fail.txt")), LNV_ERR_UNSUPPORTED);
            LNV_CHECK(files_has(tr_in("work/fail.txt"), "stay"));
            LNV_CHECK_EQ_INT(trash_faults.open, 0);
        }
    }

    /* 7. Hanging portal (accepts without replying) times out promptly instead of blocking forever. */
    {
        struct timespec t0, t1;
        int64_t elapsed_ms;
        trash_faults.portal_timeout_ms = 150;
        pthread_mutex_lock(&srv.mu);
        srv.mode = TR_PORTAL_HANG_;
        pthread_mutex_unlock(&srv.mu);
        (void)clock_gettime(CLOCK_MONOTONIC, &t0);
        LNV_CHECK_EQ_INT(faulty_trash(tr_in("work/fail.txt")), LNV_ERR_UNSUPPORTED);
        (void)clock_gettime(CLOCK_MONOTONIC, &t1);
        elapsed_ms = ((int64_t)t1.tv_sec - (int64_t)t0.tv_sec) * 1000 +
                     ((int64_t)t1.tv_nsec - (int64_t)t0.tv_nsec) / 1000000L;
        LNV_CHECK(elapsed_ms < 1000);
        LNV_CHECK_EQ_INT(trash_faults.open, 0);
        trash_faults.portal_timeout_ms = 0;
    }

    /* 8. Missing file returns LNV_ERR_NOT_FOUND without contacting portal. */
    LNV_CHECK_EQ_INT(faulty_trash(tr_in("work/missing.txt")), LNV_ERR_NOT_FOUND);

    tr_portal_stop_(&srv);
    (void)unlink(sock_path);
    trash_faults.flatpak = false;
    tr_leave();
}

/* ---- Another volume ------------------------------------------------------------------ */

static char tr_own[2][40];      /* ".Trash-<user>", ".Trash/<user>", behind TR_VOLUME */

static void tr_volume(void)
{
    static char path[600];
    (void)snprintf(tr_own[0], sizeof(tr_own[0]), TR_VOLUME "/.Trash-%lu", (unsigned long)getuid());
    (void)snprintf(tr_own[1], sizeof(tr_own[1]), TR_VOLUME "/.Trash/%lu", (unsigned long)getuid());
    (void)snprintf(path, sizeof(path), "%s", tr_in(TR_VOLUME));
    trash_faults.volume = path;
}

/* A file at the top of the volume and one further down. */
static void tr_check_volume(const char *trash, int before)
{
    LNV_CHECK((files_exists(tr_in(TR_VOLUME "/d")) || files_make_dir(tr_in(TR_VOLUME "/d"))) && files_put(tr_in(TR_VOLUME "/top 1"), "top") && files_put(tr_in(TR_VOLUME "/d/deep"), "deep"));
    LNV_CHECK_OK(faulty_trash(tr_in(TR_VOLUME "/top 1")));
    LNV_CHECK_OK(faulty_trash(tr_in(TR_VOLUME "/d/deep")));
    LNV_CHECK(files_count(tr_in(TR_VOLUME "/d")) == 0 && !files_exists(tr_in(TR_VOLUME "/top 1")) && tr_holds(trash, before + 2));
    if (before == 0) {
        LNV_CHECK(files_has(tr_at(trash, "files", "top 1", ""), "top") && files_has(tr_at(trash, "files", "deep", ""), "deep"));
        LNV_CHECK(strcmp(tr_was(trash, "top 1"), "top%201") == 0 && strcmp(tr_was(trash, "deep"), "d/deep") == 0);
    }
    LNV_CHECK(!files_exists(tr_in("home/.local")));
}

static void test_other_volume(void)
{
    LNV_REQUIRE(tr_enter("volume"));
    LNV_CHECK(files_make_dir(tr_in(TR_VOLUME)));
    tr_volume();
    tr_check_volume(tr_own[0], 0);
    LNV_CHECK_EQ_INT(files_mode(tr_in(tr_own[0])), 0700u);
    /* Is in there already. */
    LNV_CHECK_EQ_INT(faulty_trash(tr_at(tr_own[0], "files", "deep", "")), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(tr_holds(tr_own[0], 2));
    /* ".Trash" for everybody: only with the sticky bit, and only if it is a folder. */
    LNV_CHECK(files_make_dir(tr_in(TR_VOLUME "/.Trash")) && files_set_mode(tr_in(TR_VOLUME "/.Trash"), 0777u));
    tr_check_volume(tr_own[0], 2);
    LNV_CHECK(files_count(tr_in(TR_VOLUME "/.Trash")) == 0 && files_set_mode(tr_in(TR_VOLUME "/.Trash"), 01777u));
    tr_check_volume(tr_own[1], 0);
    LNV_CHECK_EQ_INT(files_mode(tr_in(tr_own[1])), 0700u);
    LNV_CHECK(tr_holds(tr_own[0], 4));
    LNV_CHECK(files_rename(tr_in(TR_VOLUME "/.Trash"), tr_in(TR_VOLUME "/elsewhere")) && files_symlink("elsewhere", tr_in(TR_VOLUME "/.Trash"), true));
    tr_check_volume(tr_own[0], 4);
    /* With the sticky bit, but owned by another non-root user (KI-1233): ignored in favor of .Trash-<uid>. */
    LNV_CHECK(files_remove(tr_in(TR_VOLUME "/.Trash")) && files_make_dir(tr_in(TR_VOLUME "/.Trash")) && files_set_mode(tr_in(TR_VOLUME "/.Trash"), 01777u));
    trash_faults.shared_other = true;
    tr_check_volume(tr_own[0], 6);
    trash_faults.shared_other = false;
    LNV_CHECK_EQ_INT(files_count(tr_in(TR_VOLUME "/.Trash")), 0);
    /* Owned by root (uid 0) with the sticky bit: accepted even for non-root callers. */
    trash_faults.shared_root = true;
    tr_check_volume(tr_own[1], 0);
    trash_faults.shared_root = false;
    LNV_CHECK(files_remove(tr_in(tr_own[1])));
    /* With the sticky bit, but what is in there with our number is no folder of ours, or group/other writable (KI-2106 #3), or has symlinked info/files (KI-1233). */
    LNV_CHECK(files_make_dir(tr_in(TR_VOLUME "/trap")) && files_symlink("../trap", tr_in(tr_own[1]), true));
    tr_check_volume(tr_own[0], 8);
    LNV_CHECK_EQ_INT(files_count(tr_in(TR_VOLUME "/trap")), 0);
    LNV_CHECK(files_remove(tr_in(tr_own[1])) && files_make_dir(tr_in(tr_own[1])) && files_set_mode(tr_in(tr_own[1]), 0770u));
    tr_check_volume(tr_own[0], 10);
    LNV_CHECK_EQ_INT(files_count(tr_in(tr_own[1])), 0);
    LNV_CHECK(files_set_mode(tr_in(tr_own[1]), 0700u));
    {
        char sub[128];
        (void)snprintf(sub, sizeof(sub), "%s/files", tr_own[1]);
        LNV_CHECK(files_symlink("../../trap", tr_in(sub), true));
        tr_check_volume(tr_own[0], 12);
        LNV_CHECK_EQ_INT(files_count(tr_in(TR_VOLUME "/trap")), 0);
        LNV_CHECK(files_remove(tr_in(tr_own[1])) && files_make_dir(tr_in(tr_own[1])) && files_set_mode(tr_in(tr_own[1]), 0700u));
        (void)snprintf(sub, sizeof(sub), "%s/info", tr_own[1]);
        LNV_CHECK(files_symlink("../../trap", tr_in(sub), true));
        tr_check_volume(tr_own[0], 14);
        LNV_CHECK_EQ_INT(files_count(tr_in(TR_VOLUME "/trap")), 0);
    }
    tr_leave();
}

/* All is open to everybody, also the top of the volume, so the trash protects nothing less than the files did where they were. */
static void test_volume_without_modes(void)
{
    LNV_REQUIRE(tr_enter("modes"));
    LNV_CHECK(files_make_dir(tr_in(TR_VOLUME)));
    tr_volume();
    trash_faults.no_modes = true;
    tr_check_volume(tr_own[0], 0);
    tr_check_volume(tr_own[0], 2);
    trash_faults.no_modes = false;
    /* Open to everybody in a folder that is not: refused. */
    LNV_CHECK(files_set_mode(tr_in(tr_own[0]), 0777u) && files_put(tr_in(TR_VOLUME "/a"), "a"));
    LNV_CHECK_EQ_INT(faulty_trash(tr_in(TR_VOLUME "/a")), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(files_set_mode(tr_in(TR_VOLUME), 01777u));       /* the sticky bit: nobody else can put another one there */
    LNV_CHECK_EQ_INT(faulty_trash(tr_in(TR_VOLUME "/a")), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(files_set_mode(tr_in(TR_VOLUME), 0777u));
    LNV_CHECK_OK(faulty_trash(tr_in(TR_VOLUME "/a")));
    tr_leave();
}

/* The trash in the home cannot be used, and the file is on the same volume: no other one is made for it, least of all in "/". The
 * guard would end the process. */
static void test_home_unusable(void)
{
    int what;
    LNV_REQUIRE(tr_enter("home"));
    LNV_CHECK(files_put(tr_in("work/a"), "a") && files_make_dir(tr_in("home/.local")) && files_make_dir(tr_in("home/.local/share")));
    for (what = 0; what < 5; ++what) {
        const char *const trash = tr_in(TR_HOME);
        if (what == 0) LNV_CHECK(files_put(trash, "x"));
        if (what == 1) LNV_CHECK(files_make_dir(trash) && files_put(tr_in(TR_HOME "/info"), "x"));
        if (what == 2) LNV_CHECK(files_make_dir(trash) && files_put(tr_in(TR_HOME "/files"), "x"));
        if (what == 3) LNV_CHECK(files_symlink("none", trash, false));
        if (what == 4 && (files_is_root() || !files_set_mode(tr_in("home/.local/share"), 0500u))) break;
        LNV_CHECK_EQ_INT(faulty_trash(tr_in("work/a")), LNV_ERR_UNSUPPORTED);
        LNV_CHECK(files_has(tr_in("work/a"), "a") && files_count(tr_in("work")) == 1 && files_count(tr_folder.path) == 2);
        LNV_CHECK(files_set_mode(tr_in("home/.local/share"), 0700u) && (what == 4 || files_remove(trash)));
    }
    LNV_CHECK_OK(faulty_trash(tr_in("work/a")));
    LNV_CHECK(tr_holds(TR_HOME, 1));
    /* User's own home trash allows symlinked info/files on the same volume, but refuses files pointing to another volume (KI-1233). */
    LNV_CHECK(files_remove(tr_in(TR_HOME "/files")) && files_make_dir(tr_in("work/real_files")) && files_symlink(tr_in("work/real_files"), tr_in(TR_HOME "/files"), true));
    LNV_CHECK(files_put(tr_in("work/b"), "b"));
    LNV_CHECK_OK(faulty_trash(tr_in("work/b")));
    LNV_CHECK(!files_exists(tr_in("work/b")) && files_has(tr_in("work/real_files/b"), "b") && tr_was_here(TR_HOME, "b", "work/b"));
    LNV_CHECK(files_make_dir(tr_in(TR_VOLUME)) && files_make_dir(tr_in(TR_VOLUME "/ext_files")));
    LNV_CHECK(files_remove(tr_in(TR_HOME "/files")) && files_symlink(tr_in(TR_VOLUME "/ext_files"), tr_in(TR_HOME "/files"), true));
    tr_volume();
    LNV_CHECK(files_put(tr_in("work/c"), "c"));
    LNV_CHECK_EQ_INT(faulty_trash(tr_in("work/c")), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(files_has(tr_in("work/c"), "c") && !files_exists(tr_at(TR_HOME, "info", "c", ".trashinfo")) && files_count(tr_in(TR_VOLUME "/ext_files")) == 0);
    tr_leave();
}

/* No trash can be used there: the file stays. */
static void test_no_trash(void)
{
    int what;
    LNV_REQUIRE(tr_enter("none"));
    LNV_CHECK(files_make_dir(tr_in(TR_VOLUME)) && files_make_dir(tr_in(TR_VOLUME "/trap")) && files_put(tr_in(TR_VOLUME "/a"), "a"));
    tr_volume();
    for (what = 0; what < 8; ++what) {
        const char *const own = tr_in(tr_own[0]);
        char sub[128];
        if (what == 0) LNV_CHECK(files_put(own, "x"));
        if (what == 1) LNV_CHECK(files_symlink("trap", own, true));
        if (what == 2) trash_faults.others = true;
        if (what == 3) {
            LNV_CHECK(files_make_dir(own));
            if (files_is_root() || !files_set_mode(own, 0500u)) {
                LNV_CHECK(files_remove(own));
                continue;
            }
        }
        if (what == 4) LNV_CHECK(files_make_dir(own) && files_set_mode(own, 0770u));
        if (what == 5) LNV_CHECK(files_make_dir(own) && files_set_mode(own, 0702u));
        if (what == 6) {
            (void)snprintf(sub, sizeof(sub), "%s/files", tr_own[0]);
            LNV_CHECK(files_make_dir(own) && files_symlink("../trap", tr_in(sub), true));
        }
        if (what == 7) {
            (void)snprintf(sub, sizeof(sub), "%s/info", tr_own[0]);
            LNV_CHECK(files_make_dir(own) && files_symlink("../trap", tr_in(sub), true));
        }
        LNV_CHECK_EQ_INT(faulty_trash(tr_in(TR_VOLUME "/a")), LNV_ERR_UNSUPPORTED);
        LNV_CHECK(files_has(tr_in(TR_VOLUME "/a"), "a") && files_count(tr_in(TR_VOLUME "/trap")) == 0 && files_count(tr_in(TR_VOLUME)) == 3);
        LNV_CHECK(tr_count(TR_HOME, "files") <= 0);
        trash_faults.others = false;
        if (what == 3) (void)files_set_mode(own, 0700u);
        if (files_exists(own)) LNV_CHECK(files_remove(own));
    }
    LNV_CHECK(!files_exists(tr_in(tr_own[0])) || files_remove(tr_in(tr_own[0])));
    LNV_CHECK_OK(faulty_trash(tr_in(TR_VOLUME "/a")));
    /* Without a home it goes to the volume, as far as there is one. */
    LNV_CHECK(unsetenv("HOME") == 0 && files_put(tr_in(TR_VOLUME "/a"), "a"));
    LNV_CHECK_OK(faulty_trash(tr_in(TR_VOLUME "/a")));
    LNV_CHECK(tr_holds(tr_own[0], 2));
    tr_leave();
}

/* ---- Failures ------------------------------------------------------------------------ */

/* Where is the file, with all that is in it? 0: where it was, and there is nothing about it in the trash; 1: in the trash, with the
 * text about it; -1: something else. */
static int tr_where(const char *item, const char *trash)
{
    const int files = tr_count(trash, "files"), texts = tr_count(trash, "info");
    const bool here = files_has(tr_in(item), "doc");
    if (here && files <= 0 && texts <= 0) return 0;
    if (here && files <= 0 && texts == 1 && strcmp(trash_faults.failed != NULL ? trash_faults.failed : "", "unlink") == 0) return 0;
    if (!here && files == 1 && texts == 1) {
        const char *const name = files_exists(tr_at(trash, "files", "doc", "")) ? "doc" : "doc.2";     /* told that there is a "doc" already */
        if (files_has(tr_at(trash, "files", name, ""), "doc") && tr_was(trash, name)[0] != '\0') return 1;
    }
    return -1;
}

static void tr_empty(const char *trash)
{
    if (files_exists(tr_in(trash))) LNV_CHECK(files_remove(tr_in(trash)));
    LNV_CHECK((!files_exists(tr_in("home/.local")) || files_remove(tr_in("home/.local"))) && files_count(tr_in("home")) == 0);
}

/* What the caller has to know when one of the last steps has failed with this. 1: that it has worked all the same. */
static LnvResult tr_expected(const char *failed, int error)
{
    if (strcmp(failed, "open") != 0 && strcmp(failed, "write") != 0 && strcmp(failed, "close") != 0 && strcmp(failed, "rename") != 0) return 0;
    if (error == EINTR && strcmp(failed, "rename") != 0) return 1;
    if (error == 0 || error == ENOSPC || error == EDQUOT) return LNV_ERR_NO_SPACE;
    return error == ENOMEM ? LNV_ERR_OUT_OF_MEMORY : error == EIO ? LNV_ERR_IO : 0;
}

/* Each system call fails once, with each of these. */
static void test_faults(void)
{
    static const int errors[] = {EIO, EACCES, EPERM, ENOSPC, EDQUOT, ENOENT, ENOTDIR, EEXIST, EMFILE, ENOMEM, EROFS, EXDEV, EINVAL, EBUSY, EINTR, 0};
    size_t e;
    int volume, at, failures = 0, successes = 0;
    LNV_REQUIRE(tr_enter("faults"));
    LNV_CHECK(files_make_dir(tr_in(TR_VOLUME)));
    for (volume = 0; volume < 3; ++volume) {        /* in the home; .Trash-<user>; .Trash/<user>, where the other one must not be tried after every error */
        const char *const item = volume != 0 ? TR_VOLUME "/doc" : "work/doc";
        if (volume == 2) LNV_CHECK(files_make_dir(tr_in(TR_VOLUME "/.Trash")) && files_set_mode(tr_in(TR_VOLUME "/.Trash"), 01777u));
        for (e = 0u; e < LNV_ARRAY_COUNT(errors); ++e) {
            for (at = 1;; ++at) {
                const char *trash;
                LnvResult r;
                bool reached;
                int where, expected;
                LNV_CHECK(files_put(tr_in(item), "doc"));
                trash_faults_reset(at, (uint32_t)errors[e]);
                if (volume != 0) tr_volume();
                trash = volume != 0 ? tr_own[volume - 1] : TR_HOME;
                r = faulty_trash(tr_in(item));
                reached = trash_faults.calls >= at;
                if (volume == 2 && files_exists(tr_in(tr_own[0]))) trash = tr_own[0];
                where = tr_where(item, trash);
                expected = trash_faults.failed != NULL ? tr_expected(trash_faults.failed, errors[e]) : 0;
                if (expected != 0 && r != (expected == 1 ? LNV_OK : expected)) {
                    lnv_test_failf(__FILE__, __LINE__, "volume %d, call %d (%s), error %d: %s", volume, at, trash_faults.failed, errors[e], lnv_result_name(r));
                }
                if (where != (r == LNV_OK ? 1 : 0) || trash_faults.open != 0) {
                    lnv_test_failf(__FILE__, __LINE__, "volume %d, call %d (%s), error %d: %s, but %d, %d open", volume, at, trash_faults.failed, errors[e], lnv_result_name(r), where, trash_faults.open);
                    if (where != 0 && files_exists(tr_in(item))) LNV_REQUIRE(files_remove(tr_in(item)));
                }
                LNV_CHECK(reached || r == LNV_OK);
                failures += r != LNV_OK;
                successes += r == LNV_OK;
                /* These are for the caller: they do not mean that there is no trash. */
                if (r != LNV_OK && (errors[e] == ENOSPC || errors[e] == ENOMEM)) LNV_CHECK_EQ_INT(r, errors[e] == ENOSPC ? LNV_ERR_NO_SPACE : LNV_ERR_OUT_OF_MEMORY);
                trash_faults_reset(0, 0u);
                if (volume != 0) tr_volume();
                tr_empty(trash);
                if (volume == 2 && files_exists(tr_in(tr_own[1]))) LNV_CHECK(files_remove(tr_in(tr_own[1])));
                if (!reached) break;
            }
            LNV_CHECK(at > (volume != 0 ? 20 : 12));
        }
    }
    LNV_CHECK(failures > 100 && successes > 20);
    tr_leave();
}

/* The process ends in front of each system call. The file is where it was, or in the trash; there, the text is there, too. */
static int tr_end_at;

static void tr_end(int call, const char *name)
{
    LNV_UNUSED(name);
    if (call == tr_end_at) _exit(9);
}

static void test_ends(void)
{
    int at, volume, ended = 0;
    LNV_REQUIRE(tr_enter("ends"));
    LNV_CHECK(files_make_dir(tr_in(TR_VOLUME)));
    for (volume = 0; volume < 2; ++volume) {
        const char *const item = volume != 0 ? TR_VOLUME "/doc" : "work/doc";
        for (at = 1; at < 100; ++at) {
            const char *trash;
            pid_t child;
            int status = 0;
            bool here;
            LNV_CHECK(files_put(tr_in(item), "doc"));
            trash_faults_reset(0, 0u);
            if (volume != 0) tr_volume();
            trash = volume != 0 ? tr_own[0] : TR_HOME;
            tr_end_at = at;
            trash_faults.before = tr_end;
            child = fork();
            if (child == 0) _exit(faulty_trash(tr_in(item)) == LNV_OK ? 0 : 1);
            LNV_REQUIRE(child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status));
            LNV_CHECK(WEXITSTATUS(status) == 9 || WEXITSTATUS(status) == 0);
            here = files_has(tr_in(item), "doc");
            LNV_CHECK(here ? tr_count(trash, "files") <= 0 : files_has(tr_at(trash, "files", "doc", ""), "doc") && tr_was(trash, "doc")[0] != '\0');
            trash_faults.before = NULL;
            if (here) LNV_CHECK_OK(faulty_trash(tr_in(item)));      /* what is left does not matter to the next one */
            LNV_CHECK(tr_count(trash, "files") == 1);
            tr_empty(trash);
            if (WEXITSTATUS(status) == 0) break;
            ++ended;
        }
    }
    LNV_CHECK(ended > 30);
    tr_leave();
}

/* Somebody else puts a file with the same name into the trash, or another one in the place of ours, in front of each system call. */
static int tr_other_at, tr_other_what;

static void tr_other(int call, const char *name)
{
    LNV_UNUSED(name);
    if (call != tr_other_at) return;
    if (tr_other_what == 2) {
        LNV_CHECK(!files_exists(tr_in("work/doc")) || files_rename(tr_in("work/doc"), tr_in("work/kept")));
        LNV_CHECK(files_put(tr_in("work/doc"), "new"));
        return;
    }
    if (tr_count(TR_HOME, "info") < 0 || tr_count(TR_HOME, "files") < 0) return;
    if (tr_other_what == 0 && !files_exists(tr_at(TR_HOME, "info", "doc", ".trashinfo"))) LNV_CHECK(files_put(tr_at(TR_HOME, "info", "doc", ".trashinfo"), "theirs"));
    if (!files_exists(tr_at(TR_HOME, "files", "doc", ""))) LNV_CHECK(files_put(tr_at(TR_HOME, "files", "doc", ""), "theirs"));
}

static void test_others(void)
{
    LNV_REQUIRE(tr_enter("others"));
    for (tr_other_what = 0; tr_other_what < 3; ++tr_other_what) {
        for (tr_other_at = 1; tr_other_at < 100; ++tr_other_at) {
            bool ours, theirs, reached;
            LnvResult r;
            LNV_CHECK(files_put(tr_in("work/doc"), "doc"));
            trash_faults_reset(0, 0u);
            trash_faults.before = tr_other;
            r = faulty_trash(tr_in("work/doc"));
            reached = trash_faults.calls >= tr_other_at;
            trash_faults.before = NULL;
            LNV_CHECK_OK(r);
            ours = files_has(tr_at(TR_HOME, "files", "doc", ""), "doc") || files_has(tr_at(TR_HOME, "files", "doc.2", ""), "doc") || files_has(tr_in("work/kept"), "doc");
            theirs = files_has(tr_at(TR_HOME, "files", "doc", ""), "theirs") || files_has(tr_at(TR_HOME, "files", "doc", ""), "new") || files_has(tr_in("work/doc"), "new");
            if (!ours || (tr_other_what == 2 && reached && !theirs)) lnv_test_failf(__FILE__, __LINE__, "case %d, call %d: %d %d", tr_other_what, tr_other_at, (int)ours, (int)theirs);
            if (files_has(tr_at(TR_HOME, "files", "doc", ""), "theirs")) LNV_CHECK(files_has(tr_at(TR_HOME, "files", "doc.2", ""), "doc") && tr_was_here(TR_HOME, "doc.2", "work/doc"));
            if (files_exists(tr_in("work/kept"))) LNV_CHECK(files_remove(tr_in("work/kept")));
            if (files_exists(tr_in("work/doc"))) LNV_CHECK(files_remove(tr_in("work/doc")));
            tr_empty(TR_HOME);
            if (!reached) break;
        }
        LNV_CHECK(tr_other_at > 12 && tr_other_at < 100);
    }
    tr_leave();
}

/* ---- Real mounts --------------------------------------------------------------------- */

static bool tr_tell_system(const char *path, const char *text)
{
    const int fd = open(path, O_WRONLY | O_CLOEXEC);
    const bool ok = fd >= 0 && write(fd, text, strlen(text)) == (ssize_t)strlen(text);
    if (fd >= 0) (void)close(fd);
    return ok;
}

/* Mounts that only this process sees, and the folder of the test as the root. For somebody who is not root, together with a view of
 * its own of the users, where it is root; not every system allows that. */
static bool tr_jail(void)
{
    if (unshare(CLONE_NEWNS) != 0) {
        char users[40], groups[40];
        (void)snprintf(users, sizeof(users), "0 %u 1", (unsigned)geteuid());
        (void)snprintf(groups, sizeof(groups), "0 %u 1", (unsigned)getegid());
        if (unshare(CLONE_NEWUSER | CLONE_NEWNS) != 0 || !tr_tell_system("/proc/self/uid_map", users)) return false;
        if (!tr_tell_system("/proc/self/setgroups", "deny") || !tr_tell_system("/proc/self/gid_map", groups)) return false;
    }
    if (mount("none", "/", NULL, MS_REC | MS_PRIVATE, NULL) != 0) return false;
    return mount("lnv_test", tr_in(TR_VOLUME), "tmpfs", 0u, "size=64k") == 0 && mount(tr_in("home/shown"), tr_in("work/shown"), NULL, MS_BIND, NULL) == 0 &&
           chroot(tr_folder.path) == 0 && chdir("/") == 0;
}

/* 0; 2: no right to do this; otherwise the line where something is wrong. */
static int tr_mounted_child(void)
{
    static char full[70000];
    if (!tr_jail()) return 2;
    trash_faults_reset(0, 0u);
    trash_faults.in_jail = true;
    tr_folder.path[0] = '\0';
    tr_volume();
    trash_faults.volume = NULL;
#define TR_NEED(x) do { if (!(x)) return __LINE__ % 200 + 10; } while (0)
    TR_NEED(setenv("HOME", "/home", 1) == 0 && setenv("TZ", "UTC0", 1) == 0);       /* the file with the time zone is not in here */
    tzset();
    TR_NEED(files_make_dir("/work/volume/d") && files_put("/work/volume/d/a", "a"));
    TR_NEED(faulty_trash("/work/volume/d/a") == LNV_OK && files_count("/work/volume/d") == 0);
    TR_NEED(files_has(tr_at(tr_own[0], "files", "a", ""), "a") && strcmp(tr_was(tr_own[0], "a"), "d/a") == 0 && tr_count(TR_HOME, "files") <= 0);
    /* The root, and what something is mounted on. */
    TR_NEED(faulty_trash("/") == LNV_ERR_INVALID_ARGUMENT);
    TR_NEED(files_put("/r", "r") && faulty_trash("/r") == LNV_OK && strcmp(tr_was(TR_HOME, "r"), "/r") == 0 && tr_holds(TR_HOME, 1));
    TR_NEED(faulty_trash("/work/volume") == LNV_ERR_BUSY && files_exists("/work/volume/d"));
    /* A folder of the same volume that is mounted at another place: a rename does not go across. */
    TR_NEED(files_put("/work/shown/b", "b"));
    TR_NEED(faulty_trash("/work/shown/b") == LNV_ERR_UNSUPPORTED && files_has("/work/shown/b", "b") && tr_holds(TR_HOME, 1));
    /* No room for the text. */
    TR_NEED(files_put("/work/volume/c", "c"));
    (void)files_write("/work/volume/full", full, sizeof(full));
    TR_NEED(faulty_trash("/work/volume/c") == LNV_ERR_NO_SPACE && files_has("/work/volume/c", "c") && tr_holds(tr_own[0], 1));
    /* Nothing can be changed there. */
    TR_NEED(mount(NULL, "/work/volume", NULL, MS_REMOUNT | MS_RDONLY, NULL) == 0);
    TR_NEED(faulty_trash("/work/volume/c") == LNV_ERR_UNSUPPORTED && files_has("/work/volume/c", "c"));
#undef TR_NEED
    return trash_faults.open == 0 ? 0 : 3;
}

static void test_mounted(void)
{
    int status = 0;
    pid_t child;
    LNV_REQUIRE(tr_enter("mounted"));
    LNV_CHECK(files_make_dir(tr_in(TR_VOLUME)) && files_make_dir(tr_in("home/shown")) && files_make_dir(tr_in("work/shown")));
    child = fork();
    if (child == 0) _exit(tr_mounted_child());
    LNV_REQUIRE(child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status));
    if (WEXITSTATUS(status) == 2) printf("  SKIP: no right to mount something\n");
    else LNV_CHECK_EQ_INT(WEXITSTATUS(status), 0);
    tr_leave();
}

/* The guard itself, tried in processes of their own: a path outside ends them before anything happens. */
static void test_guard(void)
{
    int what;
    LNV_REQUIRE(tr_enter("guard"));
    LNV_CHECK(files_make_dir(tr_in("other")) && files_put(tr_in("work/a"), "a"));
    for (what = 0; what < 3; ++what) {
        int status = 0;
        const pid_t child = fork();
        if (child == 0) {
            if (freopen("/dev/null", "w", stderr) == NULL) _exit(5);
            /* Only "other" is allowed: the home, the file and the volume are outside of it. */
            (void)snprintf(files_folder_now, sizeof(files_folder_now), "%s", tr_in(what == 0 ? "other" : what == 1 ? "work" : "home"));
            _exit(faulty_trash(tr_in("work/a")) == LNV_OK ? 0 : 1);
        }
        LNV_REQUIRE(child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status));
        LNV_CHECK_EQ_INT(WEXITSTATUS(status), TRASH_GUARD_EXIT);
        LNV_CHECK(files_has(tr_in("work/a"), "a") && files_count(tr_in("other")) == 0);
    }
    tr_leave();
}

#endif

#if defined(_WIN32)

/*
 * This is the real recycle bin of the user. Each test puts only files there that it has just made, with the number of the process and
 * a random one in the path, and then deletes exactly these: a record "$I..." says where the file "$R..." next to it was. Nothing
 * else in the bin is touched, and it is never emptied.
 */
typedef struct TwBin {
    wchar_t folder[MAX_PATH + 200];     /* "C:\$RECYCLE.BIN\<SID>" */
    wchar_t mine[2][MAX_PATH + 100];    /* the folder of this test, as given and with long names */
    FilesFolder f;
    char work[400];
} TwBin;
static TwBin tw;

static bool tw_bin_folder(void)
{
    BYTE user[200];
    DWORD size = 0u;
    HANDLE token = NULL;
    wchar_t *sid = NULL, volume[MAX_PATH + 2];
    bool ok = OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token) != FALSE;
    ok = ok && GetTokenInformation(token, TokenUser, user, (DWORD)sizeof(user), &size) != FALSE && ConvertSidToStringSidW(((TOKEN_USER *)(void *)user)->User.Sid, &sid) != FALSE;
    ok = ok && GetVolumePathNameW(tw.mine[0], volume, MAX_PATH + 2) != FALSE;
    if (ok) ok = swprintf_s(tw.folder, LNV_ARRAY_COUNT(tw.folder), L"%ls$RECYCLE.BIN\\%ls", volume, sid) > 0;
    if (sid != NULL) (void)LocalFree(sid);
    if (token != NULL) (void)CloseHandle(token);
    return ok;
}

static const char *tw_in(const char *name)
{
    static char text[4][700];
    static unsigned next;
    char *const p = text[++next % 4u];
    (void)snprintf(p, sizeof(text[0]), "%s/%s", tw.work, name);
    return p;
}

static bool tw_enter(const char *tag)
{
    LARGE_INTEGER now;
    wchar_t *p;
    trash_faults_reset(0, 0u);
    if (!files_folder_begin(&tw.f, tag)) return false;
    (void)QueryPerformanceCounter(&now);
    (void)snprintf(tw.work, sizeof(tw.work), "%s/%08lx", tw.f.path, (unsigned long)now.LowPart * 2654435761ul);
    if (!files_make_dir(tw.work) || MultiByteToWideChar(CP_UTF8, 0, tw.work, -1, tw.mine[0], MAX_PATH) <= 0) return false;
    for (p = tw.mine[0]; *p != 0; ++p) {
        if (*p == L'/') *p = L'\\';
    }
    return GetLongPathNameW(tw.mine[0], tw.mine[1], MAX_PATH) > 0u && tw_bin_folder();
}

/* Is this the record of a file that was in the folder of this test? Then `name` is what it was called there. */
static bool tw_is_mine(const wchar_t *record, wchar_t *name, size_t cap)
{
    static BYTE data[2u * 40000u];
    const wchar_t *was;
    DWORD n = 0u;
    size_t i, len;
    HANDLE h = CreateFileW(record, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0u, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    memset(data, 0, sizeof(data));
    (void)ReadFile(h, data, (DWORD)sizeof(data) - 2u, &n, NULL);
    (void)CloseHandle(h);
    if (n < 30u || (data[0] != 1u && data[0] != 2u)) return false;
    was = (const wchar_t *)(const void *)(data + (data[0] == 2u ? 28 : 24));
    if (wcsncmp(was, L"\\\\?\\", 4u) == 0) was += 4;      /* a long path, on a volume with short names */
    for (i = 0u; i < 2u; ++i) {
        len = wcslen(tw.mine[i]);
        if (len > 20u && _wcsnicmp(was, tw.mine[i], len) == 0 && was[len] == L'\\' && wcslen(was + len + 1u) < cap) {
            (void)wcscpy_s(name, cap, was + len + 1u);
            return true;
        }
    }
    return false;
}

/* What is in the bin from this test: how many. The first with this name, if it is not NULL, is looked at and deleted: a file, or a
 * folder with nothing but the file "doc" in it. `*content` says whether the text of it was "doc". */
static int tw_find(const wchar_t *name, bool *content)
{
    WIN32_FIND_DATAW fd;
    wchar_t record[700], item[700], inside[720], was[600];
    int n = 0;
    HANDLE h;
    (void)swprintf_s(record, LNV_ARRAY_COUNT(record), L"%ls\\$I*", tw.folder);
    h = FindFirstFileW(record, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (wcslen(fd.cFileName) > 200u) continue;
        (void)swprintf_s(record, LNV_ARRAY_COUNT(record), L"%ls\\%ls", tw.folder, fd.cFileName);
        if (!tw_is_mine(record, was, LNV_ARRAY_COUNT(was))) continue;
        ++n;
        if (name != NULL && wcscmp(was, name) == 0) {
            DWORD attributes;
            char text[8];
            DWORD got = 0u;
            HANDLE file;
            name = NULL;
            (void)wcscpy_s(item, LNV_ARRAY_COUNT(item), record);
            item[wcslen(tw.folder) + 2u] = L'R';
            attributes = GetFileAttributesW(item);
            if (attributes == INVALID_FILE_ATTRIBUTES) continue;
            (void)swprintf_s(inside, LNV_ARRAY_COUNT(inside), (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0u ? L"%ls\\doc" : L"%ls", item);
            file = (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0u ? INVALID_HANDLE_VALUE
                                                                     : CreateFileW(inside, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0u, NULL);
            if (file != INVALID_HANDLE_VALUE) {
                *content = ReadFile(file, text, (DWORD)sizeof(text), &got, NULL) != FALSE && got == 3u && memcmp(text, "doc", 3u) == 0;
                (void)CloseHandle(file);
            } else if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0u) {
                *content = true;
            }
            if ((attributes & FILE_ATTRIBUTE_READONLY) != 0u) (void)SetFileAttributesW(item, attributes & ~(DWORD)FILE_ATTRIBUTE_READONLY);
            if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0u) {
                if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0u) (void)DeleteFileW(inside);
                if (RemoveDirectoryW(item) == FALSE) continue;
            } else if (DeleteFileW(item) == FALSE) {
                continue;
            }
            LNV_CHECK(DeleteFileW(record) != FALSE);
        }
    } while (FindNextFileW(h, &fd) != FALSE);
    (void)FindClose(h);
    return n;
}

/* Is exactly this one there, with the right content? Then it is no more. */
static bool tw_take(const wchar_t *name)
{
    bool content = false;
    return tw_find(name, &content) == 1 && content && tw_find(NULL, NULL) == 0;
}

static void tw_leave(void)
{
    trash_faults_reset(0, 0u);
    if (tw_find(NULL, NULL) != 0) lnv_test_failf(__FILE__, __LINE__, "something of %s is still in the recycle bin", tw.work);
    files_folder_end(&tw.f);
}

static void test_windows(void)
{
    LNV_REQUIRE(tw_enter("trash"));
    LNV_CHECK_EQ_INT(tw_find(NULL, NULL), 0);
    LNV_CHECK(files_put(tw_in("a.txt"), "doc"));
    LNV_CHECK_OK(faulty_trash(tw_in("a.txt")));
    LNV_CHECK(!files_exists(tw_in("a.txt")) && tw_take(L"a.txt"));
    LNV_CHECK(files_make_dir(tw_in("d")) && files_put(tw_in("d/doc"), "doc"));
    LNV_CHECK_OK(faulty_trash(tw_in("d//")));
    LNV_CHECK(!files_exists(tw_in("d")) && tw_take(L"d"));
    /* Read-only, hidden, without an ending, with one of a link of Windows, other letters. */
    LNV_CHECK(files_put(tw_in("ro"), "doc") && files_set_read_only(tw_in("ro"), true) && files_set_hidden(tw_in("ro")));
    LNV_CHECK_OK(faulty_trash(tw_in("ro")));
    LNV_CHECK(!files_exists(tw_in("ro")) && tw_take(L"ro"));
    LNV_CHECK(files_put(tw_in("a.lnk"), "doc") && files_put(tw_in("\xE4\xB8\xAD %41;,.txt"), "doc"));
    LNV_CHECK_OK(faulty_trash(tw_in("a.lnk")));
    LNV_CHECK(!files_exists(tw_in("a.lnk")) && tw_take(L"a.lnk"));
    LNV_CHECK_OK(faulty_trash(tw_in("\xE4\xB8\xAD %41;,.txt")));
    LNV_CHECK(tw_take(L"\x4E2D %41;,.txt") && files_count(tw.work) == 0);
    tw_leave();
}

/* The function itself, relative, and on a thread that has other plans with COM. */
static void test_public(void)
{
    LNV_REQUIRE(tw_enter("public"));
    LNV_REQUIRE(files_put(tw_in("a"), "doc") && files_put(tw_in("b"), "doc") && files_chdir(tw.work));      /* no guard here */
    LNV_CHECK_OK(lnv_move_to_trash("a"));
    LNV_CHECK(tw_take(L"a"));
    LNV_CHECK(SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED)));
    LNV_CHECK_OK(lnv_move_to_trash("./b"));
    CoUninitialize();
    LNV_CHECK(tw_take(L"b") && files_count(tw.work) == 0);
    LNV_CHECK_EQ_INT(lnv_move_to_trash("b"), LNV_ERR_NOT_FOUND);
    LNV_CHECK(files_chdir("../.."));
    tw_leave();
}

/* A link goes there itself; what it leads to stays. */
static void test_links(void)
{
    LNV_REQUIRE(tw_enter("links"));
    LNV_CHECK(files_make_dir(tw_in("d")) && files_put(tw_in("d/doc"), "doc") && files_junction(tw_in("d"), tw_in("junction")));
    LNV_CHECK_OK(faulty_trash(tw_in("junction")));
    LNV_CHECK(!files_exists(tw_in("junction")) && files_has(tw_in("d/doc"), "doc") && tw_take(L"junction"));
    if (files_symlink("d", tw_in("link"), true)) {
        LNV_CHECK_OK(faulty_trash(tw_in("link")));
        LNV_CHECK(!files_exists(tw_in("link")) && files_has(tw_in("d/doc"), "doc") && tw_take(L"link"));
        LNV_CHECK(files_symlink("d\\doc", tw_in("link"), false));
        LNV_CHECK_OK(faulty_trash(tw_in("link")));
        LNV_CHECK(!files_exists(tw_in("link")) && files_has(tw_in("d/doc"), "doc") && tw_take(L"link"));
    }
    LNV_CHECK(files_count(tw.work) == 1 && files_count(tw_in("d")) == 1);
    tw_leave();
}

/* Whether the bin takes a path as long as this is different from volume to volume. In the bin, or where it was. The name in the folder
 * of the test is at path + skip. */
static void tw_check_long(const char *path, size_t skip, bool must_go)
{
    wchar_t name[700];
    bool content = false;
    size_t i;
    LnvResult r;
    LNV_CHECK(files_put(path, "doc"));
    r = faulty_trash(path);
    LNV_CHECK(r == LNV_OK || (r == LNV_ERR_UNSUPPORTED && !must_go));
    if (r != LNV_OK) {
        LNV_CHECK(files_has(path, "doc") && tw_find(NULL, NULL) == 0);
        return;
    }
    LNV_CHECK(!files_exists(path) && MultiByteToWideChar(CP_UTF8, 0, path + skip, -1, name, 700) > 0);
    for (i = 0u; name[i] != 0; ++i) {
        if (name[i] == L'/') name[i] = L'\\';
    }
    LNV_CHECK(tw_find(name, &content) == 1 && content && tw_find(NULL, NULL) == 0);
}

static void test_refused(void)
{
    char big[1200], full[700];
    size_t n;
    LnvResult r;
    void *held;
    LNV_REQUIRE(tw_enter("refused"));
    LNV_CHECK_EQ_INT(faulty_trash(""), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(faulty_trash("."), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(faulty_trash("C:"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(faulty_trash("C:/"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(faulty_trash("//server/share"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(faulty_trash(tw_in("..")), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(faulty_trash(tw_in("a\xFF")), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(faulty_trash(tw_in("none")), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(faulty_trash(tw_in("none/none")), LNV_ERR_NOT_FOUND);
    /* The shell would take "d" for these. */
    LNV_CHECK(files_put(tw_in("d"), "doc") && files_put(tw_in("d."), "x") && files_put(tw_in("d "), "x") && files_put(tw_in("e."), "x"));
    LNV_CHECK_EQ_INT(faulty_trash(tw_in("d.")), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(faulty_trash(tw_in("d ")), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(faulty_trash(tw_in("e.")), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(files_has(tw_in("d"), "doc") && files_has(tw_in("d."), "x") && files_has(tw_in("d "), "x") && files_has(tw_in("e."), "x") && files_count(tw.work) == 4);
    /* Also if both are names of one file, and for a folder on the way to it. */
    LNV_CHECK(files_remove(tw_in("d.")) && files_remove(tw_in("d ")) && files_remove(tw_in("e.")));
    LNV_CHECK(files_hard_link(tw_in("d"), tw_in("d.")) && files_hard_link(tw_in("d"), tw_in("d ")));
    LNV_CHECK_EQ_INT(faulty_trash(tw_in("d.")), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(faulty_trash(tw_in("d ")), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(files_has(tw_in("d"), "doc") && files_remove(tw_in("d.")) && files_remove(tw_in("d ")));
    LNV_CHECK(files_make_dir(tw_in("f")) && files_make_dir(tw_in("f.")) && files_hard_link(tw_in("d"), tw_in("f/a")) && files_hard_link(tw_in("d"), tw_in("f./a")));
    LNV_CHECK_EQ_INT(faulty_trash(tw_in("f./a")), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(files_exists(tw_in("f/a")) && files_exists(tw_in("f./a")) && files_remove(tw_in("f")) && files_remove(tw_in("f.")) && files_count(tw.work) == 1);
    /* Another program has it. */
    held = files_hold(tw_in("d"));
    LNV_CHECK(held != NULL);
    LNV_CHECK_EQ_INT(faulty_trash(tw_in("d")), LNV_ERR_BUSY);
    files_release(held);
    LNV_CHECK(files_make_dir(tw_in("folder")) && files_put(tw_in("folder/doc"), "doc"));
    held = files_hold(tw_in("folder/doc"));
    LNV_CHECK(held != NULL);
    r = faulty_trash(tw_in("folder"));
    LNV_CHECK(r == LNV_ERR_BUSY || r == LNV_ERR_ACCESS_DENIED);
    files_release(held);
    LNV_CHECK(files_has(tw_in("d"), "doc") && files_has(tw_in("folder/doc"), "doc"));
    /* Paths around 260 characters, counted with long names. */
    LNV_CHECK(WideCharToMultiByte(CP_UTF8, 0, tw.mine[1], -1, full, (int)sizeof(full), NULL, NULL) > 0);
    for (n = 0u; full[n] != '\0'; ++n) {
        if (full[n] == '\\') full[n] = '/';
    }
    LNV_CHECK(files_make_long(full, 160u, big, sizeof(big)));
    n = strlen(big);
    LNV_CHECK(n < 230u);
    if (n < 230u) {
        static const size_t lengths[] = {240u, 258u, 259u, 260u, 261u, 300u};
        size_t i;
        big[n] = '/';
        for (i = 0u; i < LNV_ARRAY_COUNT(lengths); ++i) {
            memset(big + n + 1u, 'x', lengths[i] - n - 1u);
            big[lengths[i]] = '\0';
            tw_check_long(big, strlen(full) + 1u, lengths[i] < 250u);
        }
    }
    tw_leave();
}

/* Larger than the whole bin. This is what IFileOperation deletes for good. */
static void test_too_large(void)
{
    LNV_REQUIRE(tw_enter("large"));
    LNV_CHECK(files_put(tw_in("big"), "doc"));
    if (!files_set_size(tw_in("big"), (int64_t)8 << 40)) {
        printf("  SKIP: no file of 8 TB can be made here\n");
    } else {
        LNV_CHECK_EQ_INT(faulty_trash(tw_in("big")), LNV_ERR_UNSUPPORTED);
        LNV_CHECK(files_exists(tw_in("big")) && files_count(tw.work) == 1);
    }
    tw_leave();
}

/* The user wants no recycle bin, or the volume is removable: Explorer would delete for good. */
static void test_off(void)
{
    int off;
    LnvResult r;
    LNV_REQUIRE(tw_enter("off"));
    LNV_CHECK(files_put(tw_in("a"), "doc"));
    for (off = 1; off <= 3; ++off) {
        trash_faults_reset(0, 0u);
        trash_faults.off = off;
        LNV_CHECK_EQ_INT(faulty_trash(tw_in("a")), LNV_ERR_UNSUPPORTED);
        LNV_CHECK(files_has(tw_in("a"), "doc") && tw_find(NULL, NULL) == 0);
    }
    trash_faults_reset(0, 0u);
    trash_faults.removable = true;
    r = faulty_trash(tw_in("a"));
    LNV_CHECK_EQ_INT(r, LNV_ERR_UNSUPPORTED);
    if (r == LNV_OK) LNV_CHECK(tw_take(L"a") && files_put(tw_in("a"), "doc"));
    LNV_CHECK(files_has(tw_in("a"), "doc") && tw_find(NULL, NULL) == 0);
    LNV_CHECK(wcsncmp(trash_faults.drive_root, L"\\\\?\\Volume{", 11u) == 0 && wcslen(trash_faults.drive_root) == 49u &&
              trash_faults.drive_root[47] == L'}' && trash_faults.drive_root[48] == L'\\');
    /* Through a junction/mount point: the check still inspects the target volume GUID, not the path's drive letter. */
    LNV_CHECK(files_make_dir(tw_in("target")) && files_put(tw_in("target/b"), "doc") && files_junction(tw_in("target"), tw_in("mnt")));
    trash_faults_reset(0, 0u);
    trash_faults.removable = true;
    r = faulty_trash(tw_in("mnt/b"));
    LNV_CHECK_EQ_INT(r, LNV_ERR_UNSUPPORTED);
    if (r == LNV_OK) LNV_CHECK(tw_take(L"mnt\\b") && files_put(tw_in("target/b"), "doc"));
    LNV_CHECK(files_has(tw_in("target/b"), "doc") && tw_find(NULL, NULL) == 0);
    LNV_CHECK(wcsncmp(trash_faults.drive_root, L"\\\\?\\Volume{", 11u) == 0 && wcslen(trash_faults.drive_root) == 49u &&
              trash_faults.drive_root[47] == L'}' && trash_faults.drive_root[48] == L'\\');
    tw_leave();
}

static bool tw_env_is(const wchar_t *name, const wchar_t *value)
{
    wchar_t text[64];
    const DWORD n = GetEnvironmentVariableW(name, text, 64u);
    return n > 0u && n < 64u && wcscmp(text, value) == 0;
}

/*
 * The same with the real setting. It belongs to the user, so this is done only on a computer that GitHub throws away afterwards. The
 * setting is put back whatever happens in between.
 */
static void test_off_for_real(void)
{
    wchar_t volume[MAX_PATH + 2], name[60], key[200];
    DWORD before = 0u, size = (DWORD)sizeof(before), on = 1u;
    LSTATUS there;
    if (!tw_env_is(L"GITHUB_ACTIONS", L"true") || !tw_env_is(L"RUNNER_ENVIRONMENT", L"github-hosted")) {
        printf("  SKIP: changes a setting of the user, only on a runner of GitHub\n");
        return;
    }
    LNV_REQUIRE(tw_enter("real"));
    LNV_REQUIRE(GetVolumePathNameW(tw.mine[1], volume, MAX_PATH + 2) != FALSE && GetVolumeNameForVolumeMountPointW(volume, name, 60) != FALSE && wcslen(name) == 49u);
    name[48] = 0;
    (void)swprintf_s(key, LNV_ARRAY_COUNT(key), L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\BitBucket\\Volume\\%ls", name + 10);
    there = RegGetValueW(HKEY_CURRENT_USER, key, L"NukeOnDelete", RRF_RT_REG_DWORD, NULL, &before, &size);
    LNV_CHECK(files_put(tw_in("a"), "doc") && files_put(tw_in("b"), "doc"));
    if (RegSetKeyValueW(HKEY_CURRENT_USER, key, L"NukeOnDelete", REG_DWORD, &on, (DWORD)sizeof(on)) == ERROR_SUCCESS) {
        LnvResult r = lnv_move_to_trash(tw_in("a"));
        LNV_CHECK_EQ_INT(r, LNV_ERR_UNSUPPORTED);
        LNV_CHECK(files_has(tw_in("a"), "doc"));
        /* What would the system have done? Nobody has seen it yet (RFC-0039 section 8.2), so it is only told. */
        trash_faults_reset(0, 0u);
        trash_faults.off = -1;
        r = faulty_trash(tw_in("b"));
        printf("  NOTE: RecycleItem with NukeOnDelete: %s, the file is %s\n", lnv_result_name(r), files_has(tw_in("b"), "doc") ? "where it was" : tw_take(L"b") ? "in the bin" : "gone");
    } else {
        printf("  SKIP: the setting cannot be changed\n");
    }
    if (there == ERROR_SUCCESS) LNV_CHECK(RegSetKeyValueW(HKEY_CURRENT_USER, key, L"NukeOnDelete", REG_DWORD, &before, (DWORD)sizeof(before)) == ERROR_SUCCESS);
    else (void)RegDeleteKeyValueW(HKEY_CURRENT_USER, key, L"NukeOnDelete");
    size = (DWORD)sizeof(on);
    LNV_CHECK(RegGetValueW(HKEY_CURRENT_USER, key, L"NukeOnDelete", RRF_RT_REG_DWORD, NULL, &on, &size) == there && (there != ERROR_SUCCESS || on == before));
    tw_leave();
}

/* Each step fails once, with each of these. The file is where it was, or in the bin. */
static void test_faults(void)
{
    static const struct { HRESULT hr; LnvResult result; } rows[] = {
        {COPYENGINE_E_RECYCLE_SIZE_TOO_BIG, LNV_ERR_UNSUPPORTED}, {COPYENGINE_E_RECYCLE_PATH_TOO_LONG, LNV_ERR_UNSUPPORTED},
        {COPYENGINE_E_RECYCLE_BIN_NOT_FOUND, LNV_ERR_UNSUPPORTED}, {COPYENGINE_E_RECYCLE_FORCE_NUKE, LNV_ERR_UNSUPPORTED},
        {COPYENGINE_E_ACCESS_DENIED_SRC, LNV_ERR_ACCESS_DENIED}, {COPYENGINE_E_REQUIRES_ELEVATION, LNV_ERR_ACCESS_DENIED},
        {COPYENGINE_E_ACCESSDENIED_READONLY, LNV_ERR_ACCESS_DENIED}, {E_ACCESSDENIED, LNV_ERR_ACCESS_DENIED}, {COPYENGINE_E_SHARING_VIOLATION_SRC, LNV_ERR_BUSY},
        {COPYENGINE_E_PATH_NOT_FOUND_SRC, LNV_ERR_NOT_FOUND}, {COPYENGINE_E_DISK_FULL, LNV_ERR_NO_SPACE}, {E_OUTOFMEMORY, LNV_ERR_OUT_OF_MEMORY},
        {COPYENGINE_E_USER_CANCELLED, LNV_ERR_IO}, {E_FAIL, LNV_ERR_IO}, {S_OK, LNV_ERR_IO}};
    size_t i;
    int at, recycled = 0;
    LNV_REQUIRE(tw_enter("faults"));
    LNV_CHECK(files_put(tw_in("a"), "doc"));
    for (i = 0u; i < LNV_ARRAY_COUNT(rows); ++i) {
        for (at = 1; at < 40; ++at) {
            LnvResult r;
            trash_faults_reset(at, (uint32_t)rows[i].hr);
            r = faulty_trash(tw_in("a"));
            if (trash_faults.failed == NULL) {
                LNV_CHECK_OK(r);
                LNV_CHECK(!files_exists(tw_in("a")) && tw_take(L"a") && files_put(tw_in("a"), "doc"));
                if (rows[i].hr != S_OK || trash_faults.calls < at) break;
                continue;
            }
            LNV_CHECK(r != LNV_OK && files_has(tw_in("a"), "doc"));
            if (strcmp(trash_faults.failed, "RecycleItem") == 0) {
                ++recycled;
                LNV_CHECK_EQ_INT(r, rows[i].result);
            }
            /* It must not look as if there were no memory problem, and no other way than to delete the file. */
            if (rows[i].hr == E_OUTOFMEMORY && strcmp(trash_faults.failed, "CreateFileW") != 0 && strcmp(trash_faults.failed, "GetFinalPathNameByHandleW") != 0 &&
                strcmp(trash_faults.failed, "lnv_fs_stat") != 0) LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
        }
        LNV_CHECK(at > 10 && at < 40);
    }
    LNV_CHECK_EQ_INT(recycled, (int)LNV_ARRAY_COUNT(rows));
    LNV_CHECK_EQ_INT(tw_find(NULL, NULL), 0);
    tw_leave();
}

/* The guard itself, in a process of its own. */
static void test_guard(void)
{
    if (getenv("LNV_TEST_CHILD") != NULL) {
        trash_faults_reset(0, 0u);
        (void)snprintf(files_folder_now, sizeof(files_folder_now), "C:/another/folder");
        (void)faulty_trash("a");
        LNV_CHECK(false);       /* not reached */
        return;
    }
    LNV_REQUIRE(tw_enter("guard"));
    LNV_CHECK(files_put(tw_in("a"), "doc") && files_chdir(tw.work));
    LNV_CHECK_EQ_INT(files_run_child("platform.trash.guard", 1), TRASH_GUARD_EXIT);
    LNV_CHECK(files_has(tw_in("a"), "doc") && tw_find(NULL, NULL) == 0 && files_chdir("../.."));
    tw_leave();
}

#endif

#if defined(LNV_PLATFORM_MACOS)

/* The real trash. The names have something random in them, and nothing else in it is looked at or deleted. */
static FilesFolder tm_folder;

/* "<the folder of the test, or the trash>/<something random>-<name>" */
static const char *tm_at(bool in_trash, const char *name)
{
    static char texts[4][1000];
    static unsigned next;
    char *const text = texts[next++ % 4u];
    const struct passwd *const user = getpwuid(getuid());
    (void)snprintf(text, sizeof(texts[0]), "%s%s/%s-%s", !in_trash ? tm_folder.path : user != NULL ? user->pw_dir : "", in_trash ? "/.Trash" : "", strrchr(tm_folder.path, '/') + 1, name);
    return text;
}

static void test_macos(void)
{
    static const char *const names[] = {"a.txt", "d", "link", "broken"};
    struct stat st;
    size_t i;
    LNV_REQUIRE(files_folder_begin(&tm_folder, "trash"));
    LNV_CHECK(files_put(files_in(&tm_folder, "stays"), "doc"));
    LNV_CHECK(files_put(tm_at(false, "a.txt"), "doc") && files_make_dir(tm_at(false, "d")) && files_put(tm_at(false, "d/doc"), "doc"));
    LNV_CHECK(files_symlink(files_in(&tm_folder, "stays"), tm_at(false, "link"), false) && files_symlink("nothing", tm_at(false, "broken"), false));
    LNV_CHECK_EQ_INT(lnv_move_to_trash(tm_at(false, "none")), LNV_ERR_NOT_FOUND);
    for (i = 0u; i < LNV_ARRAY_COUNT(names); ++i) {
        const LnvResult r = lnv_move_to_trash(tm_at(false, names[i]));
        if (r != LNV_OK || files_exists(tm_at(false, names[i]))) lnv_test_failf(__FILE__, __LINE__, "%s: %d", names[i], (int)r);
    }
    /* KI-1239: an ordinary subdirectory named ".Trash" outside the real Trash must be trashable. */
    {
        char subdir[1024], sample[1024];
        (void)snprintf(subdir, sizeof(subdir), "%s/.Trash", tm_folder.path);
        (void)snprintf(sample, sizeof(sample), "%s/.Trash/%s-sub.txt", tm_folder.path, strrchr(tm_folder.path, '/') + 1);
        LNV_CHECK(files_make_dir(subdir) && files_put(sample, "doc"));
        LNV_CHECK_OK(lnv_move_to_trash(sample));
        LNV_CHECK(!files_exists(sample));
        LNV_CHECK(files_remove(subdir));
    }
    /* A link goes there itself; what it leads to stays. */
    LNV_CHECK(files_has(files_in(&tm_folder, "stays"), "doc") && files_count(tm_folder.path) == 1);
    if (lstat(tm_at(true, "a.txt"), &st) != 0 && (errno == EPERM || errno == EACCES)) {
        printf("NOTE: this program may not look into the trash; %s and 4 others stay there\n", tm_at(true, "a.txt"));
    } else {
        char cwd[PATH_MAX], trash_dir[1024], lower_path[1024];
        const struct passwd *const user = getpwuid(getuid());
        LNV_CHECK(files_has(tm_at(true, "a.txt"), "doc") && files_has(tm_at(true, "d/doc"), "doc"));
        LNV_CHECK(files_is_link(tm_at(true, "link")) && files_is_link(tm_at(true, "broken")));
        LNV_CHECK_EQ_INT(lnv_move_to_trash(tm_at(true, "a.txt")), LNV_ERR_UNSUPPORTED);
        LNV_CHECK_EQ_INT(lnv_move_to_trash(tm_at(true, "d/doc")), LNV_ERR_UNSUPPORTED);
        /* KI-1239: relative path inside ~/.Trash and lowercase /.trash/ on case-insensitive volumes must still be refused. */
        if (user != NULL && getcwd(cwd, sizeof(cwd)) != NULL) {
            (void)snprintf(trash_dir, sizeof(trash_dir), "%s/.Trash", user->pw_dir);
            if (chdir(trash_dir) == 0) {
                char rel[256];
                (void)snprintf(rel, sizeof(rel), "%s-a.txt", strrchr(tm_folder.path, '/') + 1);
                LNV_CHECK_EQ_INT(lnv_move_to_trash(rel), LNV_ERR_UNSUPPORTED);
                (void)chdir(cwd);
            }
            (void)snprintf(lower_path, sizeof(lower_path), "%s/.trash/%s-a.txt", user->pw_dir, strrchr(tm_folder.path, '/') + 1);
            if (lstat(lower_path, &st) == 0) {
                LNV_CHECK_EQ_INT(lnv_move_to_trash(lower_path), LNV_ERR_UNSUPPORTED);
            }
        }
        LNV_CHECK(files_has(tm_at(true, "a.txt"), "doc") && files_has(tm_at(true, "d/doc"), "doc"));
        for (i = 0u; i < LNV_ARRAY_COUNT(names); ++i) LNV_CHECK(files_remove(tm_at(true, names[i])));
        LNV_CHECK(files_remove(tm_at(true, "sub.txt")));
    }
    files_folder_end(&tm_folder);
}

#endif

LNV_TEST_SUITE(platform_trash) = {
    {"platform.trash.args", test_args},
#if defined(__linux__) && !defined(__ANDROID__)
    {"platform.trash.guard", test_guard},
    {"platform.trash.moves", test_moves},
    {"platform.trash.public", test_public},
    {"platform.trash.links", test_links},
    {"platform.trash.names", test_names},
    {"platform.trash.half", test_half},
    {"platform.trash.refused", test_refused},
    {"platform.trash.boxed", test_boxed},
    {"platform.trash.portal", test_portal},
    {"platform.trash.other_volume", test_other_volume},
    {"platform.trash.volume_without_modes", test_volume_without_modes},
    {"platform.trash.home_unusable", test_home_unusable},
    {"platform.trash.no_trash", test_no_trash},
    {"platform.trash.faults", test_faults},
    {"platform.trash.ends", test_ends},
    {"platform.trash.others", test_others},
    {"platform.trash.mounted", test_mounted},
#elif defined(LNV_PLATFORM_MACOS)
    {"platform.trash.moves", test_macos},
#elif defined(_WIN32)
    {"platform.trash.guard", test_guard},
    {"platform.trash.moves", test_windows},
    {"platform.trash.public", test_public},
    {"platform.trash.links", test_links},
    {"platform.trash.refused", test_refused},
    {"platform.trash.too_large", test_too_large},
    {"platform.trash.off", test_off},
    {"platform.trash.off_for_real", test_off_for_real},
    {"platform.trash.faults", test_faults},
#endif
};
LNV_TEST_SUITE_COUNT(platform_trash);
