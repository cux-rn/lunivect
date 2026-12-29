/*
 * Lunivect - tests: well-known folders (RFC-0039 section 8.1). Nothing is made or changed outside of a folder of its own.
 * SPDX-License-Identifier: MIT
 */
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1
#endif
#include "lnv_test.h"

#include "files_fixture.h"
#include "folders_internal.h"

#include "lunivect/core/file_path.h"
#include "lunivect/core/memory.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>
#  include <shlobj.h>
#endif

#define APP "com.example.player"

static LnvStr dir_str(const LnvStrBuf *b) { return lnv_strbuf_view(b); }
static bool dir_is(const LnvStrBuf *b, const char *text) { return strcmp(lnv_strbuf_cstr(b), text) == 0; }

static void test_args(void)
{
    static const uint32_t unknown[] = {0u, LNV_FOLDER_PROGRAM + 1u, 0x80000000u, UINT32_MAX};
    LnvStrBuf out;
    size_t i;
    lnv_strbuf_init(&out, NULL);
    LNV_CHECK_EQ_INT(lnv_folder_path(NULL, LNV_FOLDER_HOME, NULL, NULL), LNV_ERR_INVALID_ARGUMENT);
    for (i = 0u; i < LNV_ARRAY_COUNT(unknown); ++i) {
        LNV_CHECK_OK(lnv_strbuf_append_cstr(&out, "before"));
        LNV_CHECK_EQ_INT(lnv_folder_path(NULL, unknown[i], APP, &out), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(dir_is(&out, ""));
    }
    lnv_strbuf_destroy(&out);
}

/* The same names are refused on every system: what works on one of them works everywhere. */
static void test_app_ids(void)
{
#if !defined(__ANDROID__)
    static const char *const good[] = {"a", APP, "A-b_9", "x.con", "console", "com", "com10", ".hidden", "a..b", "-", "_"};
#endif
    static const char *const bad[] = {"", ".", "..", "a.", "a/b", "a\\b", "/a", "a:b", "a b", " a", "a ", "a\n", "a*", "caf\xC3\xA9", "con", "CON", "nul", "con.x",
                                      "Aux.example", "com1", "COM1.player", "lpt9.a.b", "prn", "../a"};
    char longest[130];
    LnvStrBuf out;
    LnvFolder folder;
    size_t i;
    lnv_strbuf_init(&out, NULL);
    memset(longest, 'a', sizeof(longest));
    longest[129] = '\0';
    for (folder = LNV_FOLDER_CONFIG; folder <= LNV_FOLDER_CACHE; ++folder) {
        LNV_CHECK_EQ_INT(lnv_folder_path(NULL, folder, NULL, &out), LNV_ERR_INVALID_ARGUMENT);
        for (i = 0u; i < LNV_ARRAY_COUNT(bad); ++i) {
            LNV_CHECK_OK(lnv_strbuf_append_cstr(&out, "before"));
            if (lnv_folder_path(NULL, folder, bad[i], &out) != LNV_ERR_INVALID_ARGUMENT || out.len != 0u) lnv_test_failf(__FILE__, __LINE__, "\"%s\" is accepted", bad[i]);
        }
        LNV_CHECK_EQ_INT(lnv_folder_path(NULL, folder, longest, &out), LNV_ERR_INVALID_ARGUMENT);
#if !defined(__ANDROID__)
        for (i = 0u; i < LNV_ARRAY_COUNT(good); ++i) {
            char part[40];
            (void)snprintf(part, sizeof(part), "/%s", good[i]);
            if (lnv_folder_path(NULL, folder, good[i], &out) != LNV_OK || strstr(lnv_strbuf_cstr(&out), part) == NULL) lnv_test_failf(__FILE__, __LINE__, "\"%s\" is refused", good[i]);
        }
        LNV_CHECK_OK(lnv_folder_path(NULL, folder, longest + 1, &out));      /* 128 */
#endif
    }
    lnv_strbuf_destroy(&out);
}

/* Whatever this computer says, it is an absolute path in the one spelling of lnv_file_path_normalize. */
static void test_form(void)
{
    LnvStrBuf out, same;
    LnvFolder folder;
    lnv_strbuf_init(&out, NULL);
    lnv_strbuf_init(&same, NULL);
    for (folder = LNV_FOLDER_CONFIG; folder <= LNV_FOLDER_PROGRAM; ++folder) {
        const LnvResult r = lnv_folder_path(NULL, folder, folder <= LNV_FOLDER_CACHE ? APP : NULL, &out);
#if defined(__ANDROID__)
        LNV_CHECK_EQ_INT(r, folder <= LNV_FOLDER_TEMP ? LNV_ERR_INVALID_ARGUMENT : LNV_ERR_UNSUPPORTED);
#else
#  if defined(LNV_PLATFORM_IOS)
        const bool none = folder == LNV_FOLDER_DESKTOP || (folder >= LNV_FOLDER_DOWNLOADS && folder <= LNV_FOLDER_VIDEOS);
        LNV_CHECK_EQ_INT(r, none ? LNV_ERR_UNSUPPORTED : LNV_OK);
#  else
        const bool of_user = folder > LNV_FOLDER_HOME && folder < LNV_FOLDER_PROGRAM;
        if (r != LNV_OK && !(of_user && r == LNV_ERR_NOT_FOUND)) lnv_test_failf(__FILE__, __LINE__, "folder %u: %s", (unsigned)folder, lnv_result_name(r));
#  endif
#endif
        if (r != LNV_OK) {
            LNV_CHECK(dir_is(&out, ""));
            continue;
        }
        LNV_CHECK(lnv_file_path_is_absolute(dir_str(&out)));
        LNV_CHECK_OK(lnv_file_path_normalize(dir_str(&out), &same));
        LNV_CHECK(dir_is(&same, lnv_strbuf_cstr(&out)));
        /* Not needed, and said for others: nobody looks at it. */
        if (folder > LNV_FOLDER_CACHE) {
            LNV_CHECK_OK(lnv_folder_path(NULL, folder, "no/name:", &same));
            LNV_CHECK(dir_is(&same, lnv_strbuf_cstr(&out)));
        }
    }
    lnv_strbuf_destroy(&out);
    lnv_strbuf_destroy(&same);
}

#if !defined(__ANDROID__)
static void test_program(void)
{
    LnvStrBuf out;
    lnv_strbuf_init(&out, NULL);
    LNV_CHECK_OK(lnv_folder_path(NULL, LNV_FOLDER_PROGRAM, NULL, &out));
#if defined(_WIN32)
    LNV_CHECK_OK(lnv_file_path_append(&out, LNV_STR("lnv_platform_tests.exe")));
#else
    LNV_CHECK_OK(lnv_file_path_append(&out, LNV_STR("lnv_platform_tests")));
#endif
    LNV_CHECK(files_exists(lnv_strbuf_cstr(&out)));
    lnv_strbuf_destroy(&out);
}

/* Every allocation fails once: the answer is that, or the right one. */
static void dir_check_no_memory(LnvFolder folder)
{
    LnvTrackingAllocator t;
    LnvAllocStats st;
    LnvStrBuf wanted;
    LnvResult expected;
    int fail;
    LNV_CHECK_OK(lnv_tracking_allocator_init(&t, lnv_default_allocator()));
    lnv_strbuf_init(&wanted, NULL);
    expected = lnv_folder_path(NULL, folder, APP, &wanted);
    for (fail = 0; fail < 12; ++fail) {
        LnvStrBuf out;
        LnvResult r;
        lnv_strbuf_init(&out, &t.iface);
        lnv_tracking_allocator_fail_after(&t, fail);
        r = lnv_folder_path(NULL, folder, APP, &out);
        lnv_tracking_allocator_fail_after(&t, -1);
        if ((r != expected && r != LNV_ERR_OUT_OF_MEMORY) || !dir_is(&out, r == LNV_OK ? lnv_strbuf_cstr(&wanted) : "")) {
            lnv_test_failf(__FILE__, __LINE__, "folder %u, allocation %d: %s, not %s", (unsigned)folder, fail, lnv_result_name(r), lnv_result_name(expected));
        }
        lnv_strbuf_destroy(&out);
        if (r == expected) break;
    }
    LNV_CHECK(fail < 12 && (fail > 0 || expected != LNV_OK));
    lnv_strbuf_destroy(&wanted);
    lnv_tracking_allocator_stats(&t, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&t);
}

static void test_no_memory(void)
{
    LnvFolder folder;
    for (folder = LNV_FOLDER_CONFIG; folder <= LNV_FOLDER_PROGRAM; ++folder) dir_check_no_memory(folder);
}
#endif

#if defined(_WIN32)

static void dir_utf8(const wchar_t *wide, char *out, int cap)
{
    char *p;
    if (WideCharToMultiByte(CP_UTF8, 0, wide, -1, out, cap, NULL, NULL) <= 0) out[0] = '\0';
    for (p = out; *p != '\0'; ++p) {
        if (*p == '\\') *p = '/';
    }
    if (p > out + 3 && p[-1] == '/') p[-1] = '\0';
}

/* The functions from before Windows Vista say the same. */
static void test_as_before(void)
{
    static const struct { LnvFolder folder; int csidl; const char *behind; } rows[] = {
        {LNV_FOLDER_CONFIG, CSIDL_APPDATA, "/" APP}, {LNV_FOLDER_DATA, CSIDL_LOCAL_APPDATA, "/" APP "/data"}, {LNV_FOLDER_CACHE, CSIDL_LOCAL_APPDATA, "/" APP "/cache"},
        {LNV_FOLDER_HOME, CSIDL_PROFILE, ""}, {LNV_FOLDER_DESKTOP, CSIDL_DESKTOPDIRECTORY, ""}, {LNV_FOLDER_DOCUMENTS, CSIDL_PERSONAL, ""},
        {LNV_FOLDER_MUSIC, CSIDL_MYMUSIC, ""}, {LNV_FOLDER_PICTURES, CSIDL_MYPICTURES, ""}, {LNV_FOLDER_VIDEOS, CSIDL_MYVIDEO, ""}};
    wchar_t wide[MAX_PATH + 2];
    char text[4 * MAX_PATH + 100];
    LnvStrBuf out;
    size_t i;
    lnv_strbuf_init(&out, NULL);
    for (i = 0u; i < LNV_ARRAY_COUNT(rows); ++i) {
        if (SHGetFolderPathW(NULL, rows[i].csidl | CSIDL_FLAG_DONT_VERIFY, NULL, SHGFP_TYPE_CURRENT, wide) != S_OK) continue;
        dir_utf8(wide, text, (int)sizeof(text) - 100);
        (void)strcat_s(text, sizeof(text), rows[i].behind);
        LNV_CHECK_OK(lnv_folder_path(NULL, rows[i].folder, APP, &out));
        if (!dir_is(&out, text)) lnv_test_failf(__FILE__, __LINE__, "folder %u is another one", (unsigned)rows[i].folder);
    }
    LNV_CHECK(GetTempPathW(MAX_PATH + 1, wide) > 0u);
    dir_utf8(wide, text, (int)sizeof(text) - 100);
    LNV_CHECK_OK(lnv_folder_path(NULL, LNV_FOLDER_TEMP, NULL, &out));
    LNV_CHECK(dir_is(&out, text));
    LNV_CHECK_OK(lnv_folder_path(NULL, LNV_FOLDER_DOWNLOADS, NULL, &out));
    lnv_strbuf_destroy(&out);
}

#elif defined(__APPLE__)

static void test_in_home(void)
{
    static const struct { LnvFolder folder; const char *behind; } rows[] = {
        {LNV_FOLDER_CONFIG, "/Library/Application Support/" APP}, {LNV_FOLDER_DATA, "/Library/Application Support/" APP}, {LNV_FOLDER_CACHE, "/Library/Caches/" APP},
#  if !defined(LNV_PLATFORM_IOS)
        {LNV_FOLDER_DESKTOP, "/Desktop"}, {LNV_FOLDER_DOWNLOADS, "/Downloads"},
        {LNV_FOLDER_MUSIC, "/Music"}, {LNV_FOLDER_PICTURES, "/Pictures"}, {LNV_FOLDER_VIDEOS, "/Movies"},
#  endif
        {LNV_FOLDER_HOME, ""}, {LNV_FOLDER_DOCUMENTS, "/Documents"}};
    LnvStrBuf home, out;
    size_t i;
    lnv_strbuf_init(&home, NULL);
    lnv_strbuf_init(&out, NULL);
    LNV_CHECK_OK(lnv_folder_path(NULL, LNV_FOLDER_HOME, NULL, &home));
    for (i = 0u; i < LNV_ARRAY_COUNT(rows); ++i) {
        LNV_CHECK_OK(lnv_folder_path(NULL, rows[i].folder, APP, &out));
        if (strncmp(lnv_strbuf_cstr(&out), lnv_strbuf_cstr(&home), home.len) != 0 || strcmp(lnv_strbuf_cstr(&out) + home.len, rows[i].behind) != 0) {
            lnv_test_failf(__FILE__, __LINE__, "folder %u: %s", (unsigned)rows[i].folder, lnv_strbuf_cstr(&out));
        }
    }
    LNV_CHECK_OK(lnv_folder_path(NULL, LNV_FOLDER_TEMP, NULL, &out));
    LNV_CHECK(files_count(lnv_strbuf_cstr(&out)) >= 0);
    lnv_strbuf_destroy(&home);
    lnv_strbuf_destroy(&out);
}

#elif defined(__linux__) && !defined(__ANDROID__)

static const char *const dir_names[] = {"HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "TMPDIR"};
static char *dir_old[LNV_ARRAY_COUNT(dir_names)];

static void dir_set(const char *name, const char *value)
{
    LNV_CHECK((value != NULL ? setenv(name, value, 1) : unsetenv(name)) == 0);
}

/* All of them unset; and as they were. */
static void dir_begin(void)
{
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(dir_names); ++i) {
        const char *const now = getenv(dir_names[i]);
        dir_old[i] = now != NULL ? strdup(now) : NULL;
        dir_set(dir_names[i], NULL);
    }
}

static void dir_end(void)
{
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(dir_names); ++i) {
        dir_set(dir_names[i], dir_old[i]);
        free(dir_old[i]);
        dir_old[i] = NULL;
    }
}

static void test_variables(void)
{
    static const struct { LnvFolder folder; const char *name, *value, *path; } rows[] = {
        {LNV_FOLDER_CONFIG, "XDG_CONFIG_HOME", NULL, "/home/u/.config/" APP}, {LNV_FOLDER_CONFIG, "XDG_CONFIG_HOME", "/c", "/c/" APP},
        {LNV_FOLDER_CONFIG, "XDG_CONFIG_HOME", "", "/home/u/.config/" APP}, {LNV_FOLDER_CONFIG, "XDG_CONFIG_HOME", "c", "/home/u/.config/" APP},
        {LNV_FOLDER_CONFIG, "XDG_CONFIG_HOME", "./c", "/home/u/.config/" APP}, {LNV_FOLDER_CONFIG, "XDG_CONFIG_HOME", "/c//d/", "/c/d/" APP},
        {LNV_FOLDER_DATA, "XDG_DATA_HOME", NULL, "/home/u/.local/share/" APP}, {LNV_FOLDER_DATA, "XDG_DATA_HOME", "/d", "/d/" APP},
        {LNV_FOLDER_CACHE, "XDG_CACHE_HOME", NULL, "/home/u/.cache/" APP}, {LNV_FOLDER_CACHE, "XDG_CACHE_HOME", "/", "/" APP},
        {LNV_FOLDER_TEMP, "TMPDIR", NULL, "/tmp"}, {LNV_FOLDER_TEMP, "TMPDIR", "/t/", "/t"}, {LNV_FOLDER_TEMP, "TMPDIR", "t", "/tmp"},
        {LNV_FOLDER_HOME, "HOME", "/home/u/", "/home/u"}, {LNV_FOLDER_HOME, "HOME", "/", "/"},
        {LNV_FOLDER_HOME, "HOME", "/h\xC3\xA9", "/h\xC3\xA9"}};
    static const LnvFolder in_home[] = {LNV_FOLDER_CONFIG, LNV_FOLDER_DATA, LNV_FOLDER_CACHE, LNV_FOLDER_HOME, LNV_FOLDER_DESKTOP, LNV_FOLDER_DOCUMENTS};
    static const char *const no_home[] = {NULL, "", "u", "~"};
    char *const big = (char *)malloc(LNV_FS_MAX_PATH_BYTES + 100u);
    LnvStrBuf out;
    size_t i, k;
    LNV_REQUIRE(big != NULL);
    lnv_strbuf_init(&out, NULL);
    dir_begin();
    for (i = 0u; i < LNV_ARRAY_COUNT(rows); ++i) {
        LnvResult r;
        dir_set("HOME", "/home/u");
        dir_set(rows[i].name, rows[i].value);
        r = lnv_folder_path(NULL, rows[i].folder, APP, &out);
        if (r != LNV_OK || !dir_is(&out, rows[i].path)) lnv_test_failf(__FILE__, __LINE__, "row %u: %s, %s", (unsigned)i, lnv_result_name(r), lnv_strbuf_cstr(&out));
        dir_set(rows[i].name, NULL);
    }
    for (i = 0u; i < LNV_ARRAY_COUNT(in_home); ++i) {
        for (k = 0u; k < LNV_ARRAY_COUNT(no_home); ++k) {
            dir_set("HOME", no_home[k]);
            LNV_CHECK_EQ_INT(lnv_folder_path(NULL, in_home[i], APP, &out), LNV_ERR_NOT_FOUND);
        }
        dir_set("HOME", "/h\xFF");
        LNV_CHECK_EQ_INT(lnv_folder_path(NULL, in_home[i], APP, &out), i == LNV_ARRAY_COUNT(in_home) - 1u ? LNV_ERR_NOT_FOUND : LNV_ERR_INVALID_DATA);
        LNV_CHECK(dir_is(&out, ""));
    }
    /* No home is needed for these. */
    dir_set("HOME", NULL);
    dir_set("XDG_DATA_HOME", "/d");
    LNV_CHECK_OK(lnv_folder_path(NULL, LNV_FOLDER_DATA, APP, &out));
    LNV_CHECK_OK(lnv_folder_path(NULL, LNV_FOLDER_TEMP, NULL, &out));
    /* The longest path, and one byte more. */
    memset(big, 'a', LNV_FS_MAX_PATH_BYTES + 100u);
    big[0] = '/';
    big[LNV_FS_MAX_PATH_BYTES + 1u] = '\0';
    dir_set("HOME", big);
    LNV_CHECK_EQ_INT(lnv_folder_path(NULL, LNV_FOLDER_HOME, NULL, &out), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(dir_is(&out, ""));
    big[1] = '/';
    dir_set("HOME", big + 1);
    LNV_CHECK_OK(lnv_folder_path(NULL, LNV_FOLDER_HOME, NULL, &out));
    LNV_CHECK_EQ_U64(out.len, LNV_FS_MAX_PATH_BYTES);
    LNV_CHECK_EQ_INT(lnv_folder_path(NULL, LNV_FOLDER_CONFIG, APP, &out), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(dir_is(&out, ""));
    dir_end();
    lnv_strbuf_destroy(&out);
    free(big);
}

/* The rules of xdg-user-dir-lookup.c, one by one. */
static void test_user_dirs_text(void)
{
    static const struct { const char *text, *path; } rows[] = {
        {"XDG_MUSIC_DIR=\"$HOME/Music\"\n", "/home/u/Music"}, {"XDG_MUSIC_DIR=\"/mnt/music\"", "/mnt/music"}, {"", NULL}, {"\n\n", NULL},
        {"# XDG_MUSIC_DIR=\"$HOME/no\"\n", NULL}, {"  \tXDG_MUSIC_DIR \t= \t\"$HOME/a\"  # more\n", "/home/u/a"},
        {"XDG_MUSIC_DIR=$HOME/Music\n", NULL}, {"XDG_MUSIC_DIR='$HOME/Music'\n", NULL}, {"XDG_MUSIC_DIR=\"Music\"\n", NULL}, {"XDG_MUSIC_DIR=\"~/Music\"\n", NULL},
        {"XDG_MUSIC_DIR=\"$HOMES/Music\"\n", NULL}, {"XDG_MUSIC_DIR=\"\"\n", NULL}, {"XDG_MUSIC_DIR\n", NULL}, {"XDG_MUSIC_DIR=\n", NULL}, {"XDG_MUSIC_DIR=\"", NULL},
        {"XDG_MUSIC_DIR=\"/tmp/$HOME\"\n", "/tmp/$HOME"}, {"XDG_MUSIC_DIR=\"$HOME/$(touch x)`y`\"\n", "/home/u/$(touch x)`y`"},
        {"XDG_MUSIC_DIR=\"$HOME/a b\"\n", "/home/u/a b"}, {"XDG_MUSIC_DIR=\"$HOME/a\\\"b\\\\c\\d\"\n", "/home/u/a\"b\\cd"}, {"XDG_MUSIC_DIR=\"$HOME/a\\\\\"\n", "/home/u/a\\"},
        {"XDG_MUSIC_DIR=\"$HOME/a", NULL}, {"XDG_MUSIC_DIR=\"$HOME/a\nXDG_VIDEOS_DIR=\"/v\"\n", NULL}, {"XDG_MUSIC_DIR=\"$HOME/a\\\nb\"\n", NULL},
        {"XDG_MUSIC_DIR=\"/a\"\nXDG_MUSIC_DIR=\"$HOME/unclosed\n", "/a"}, {"XDG_MUSIC_DIR=\"/a\"\nXDG_MUSIC_DIR=\"$HOME/unclosed\\\"\n", "/a"},
        {"XDG_MUSIC_DIR=\"/a\"\nXDG_MUSIC_DIR=\"/b\"\n", "/b"}, {"XDG_MUSIC_DIR=\"/a\"\nXDG_MUSIC_DIR=\"b\"\n", "/a"},
        {"XDG_MUSICS_DIR=\"/a\"\nXDG_MUSI_DIR=\"/b\"\nXDG_MUSIC_DIRS=\"/c\"\nMUSIC_DIR=\"/d\"\nxdg_music_dir=\"/e\"\nexport XDG_MUSIC_DIR=\"/f\"\n", NULL},
        /* "": the home itself, so the user wants none. */
        {"XDG_MUSIC_DIR=\"$HOME/\"\n", ""}, {"XDG_MUSIC_DIR=\"$HOME\"\n", ""}, {"XDG_MUSIC_DIR=\"$HOME\"\r\n", ""}, {"XDG_MUSIC_DIR=\"/home/u\"\n", ""}, {"XDG_MUSIC_DIR=\"/home/u/\"\n", ""},
        {"XDG_MUSIC_DIR=\"$HOME//\"\n", ""}, {"XDG_MUSIC_DIR=\"/a\"\nXDG_MUSIC_DIR=\"$HOME/\"\n", ""}, {"XDG_MUSIC_DIR=\"/a\"\nXDG_MUSIC_DIR=\"$HOME\"\n", ""},
        {"XDG_MUSIC_DIR=\"$HOME/\"\nXDG_MUSIC_DIR=\"/a\"\n", "/a"}, {"XDG_MUSIC_DIR=\"$HOME\"\nXDG_MUSIC_DIR=\"/a\"\n", "/a"},
        {"XDG_MUSIC_DIR=\"/home/user\"\n", "/home/user"}, {"XDG_MUSIC_DIR=\"/\"\n", "/"}, {"XDG_MUSIC_DIR=\"$HOME/a\"\r\n", "/home/u/a"}};
    LnvStrBuf out;
    size_t i;
    lnv_strbuf_init(&out, NULL);
    for (i = 0u; i < LNV_ARRAY_COUNT(rows); ++i) {
        const size_t len = strlen(rows[i].text);
        char *const copy = (char *)malloc(len > 0u ? len : 1u);        /* its own block: nothing behind it may be read */
        LnvResult r;
        LNV_REQUIRE(copy != NULL);
        memcpy(copy, rows[i].text, len);
        r = lnv_user_dir_(lnv_str_make(copy, len), "MUSIC", LNV_STR("/home/u"), &out);
        if (r != (rows[i].path != NULL ? LNV_OK : LNV_ERR_NOT_FOUND) || !dir_is(&out, rows[i].path != NULL ? rows[i].path : "")) {
            lnv_test_failf(__FILE__, __LINE__, "line %u: %s, %s", (unsigned)i, lnv_result_name(r), lnv_strbuf_cstr(&out));
        }
        free(copy);
    }
    /* A home that ends with '/', and the root as home. */
    LNV_CHECK_OK(lnv_user_dir_(LNV_STR("XDG_A_DIR=\"$HOME/x\""), "A", LNV_STR("/home/u/"), &out));
    LNV_CHECK(dir_is(&out, "/home/u//x") || dir_is(&out, "/home/u/x"));
    LNV_CHECK_OK(lnv_user_dir_(LNV_STR("XDG_A_DIR=\"$HOME/\""), "A", LNV_STR("/home/u/"), &out));
    LNV_CHECK(dir_is(&out, ""));
    LNV_CHECK_OK(lnv_user_dir_(LNV_STR("XDG_A_DIR=\"$HOME\""), "A", LNV_STR("/home/u/"), &out));
    LNV_CHECK(dir_is(&out, ""));
    LNV_CHECK_OK(lnv_user_dir_(LNV_STR("XDG_A_DIR=\"$HOME/\""), "A", LNV_STR("/"), &out));
    LNV_CHECK(dir_is(&out, ""));
    LNV_CHECK_OK(lnv_user_dir_(LNV_STR("XDG_A_DIR=\"$HOME\""), "A", LNV_STR("/"), &out));
    LNV_CHECK(dir_is(&out, ""));
    lnv_strbuf_destroy(&out);
}

static void test_user_dirs(void)
{
    static const struct { LnvFolder folder; const char *behind; } rows[] = {
        {LNV_FOLDER_DESKTOP, "/Schreibtisch"}, {LNV_FOLDER_DOCUMENTS, "/Dok"}, {LNV_FOLDER_DOWNLOADS, "/\xE4\xB8\x8B\xE8\xBD\xBD"},
        {LNV_FOLDER_MUSIC, "/a/Musik"}, {LNV_FOLDER_PICTURES, NULL}, {LNV_FOLDER_VIDEOS, NULL}};
    static const char text[] = "XDG_DESKTOP_DIR=\"$HOME/Schreibtisch\"\nXDG_DOWNLOAD_DIR=\"$HOME/\xE4\xB8\x8B\xE8\xBD\xBD\"\nXDG_DOCUMENTS_DIR=\"$HOME/Dok/\"\n"
                               "XDG_MUSIC_DIR=\"$HOME/a//Musik\"\nXDG_PICTURES_DIR=\"$HOME/\"\n";
    FilesFolder f;
    LnvStrBuf out;
    size_t i;
    int place;
    char *big;
    LNV_REQUIRE(files_folder_begin(&f, "dirs"));
    lnv_strbuf_init(&out, NULL);
    dir_begin();
    dir_set("HOME", f.path);
    /* Without the file. */
    LNV_CHECK_OK(lnv_folder_path(NULL, LNV_FOLDER_DESKTOP, NULL, &out));
    LNV_CHECK(dir_is(&out, files_in(&f, "Desktop")));
    LNV_CHECK_EQ_INT(lnv_folder_path(NULL, LNV_FOLDER_MUSIC, NULL, &out), LNV_ERR_NOT_FOUND);
    LNV_CHECK(files_make_dir(files_in(&f, ".config")) && files_make_dir(files_in(&f, "conf")));
    for (place = 0; place < 2; ++place) {
        const char *const file = place == 0 ? ".config/user-dirs.dirs" : "conf/user-dirs.dirs";
        LNV_CHECK(files_write(files_in(&f, file), text, sizeof(text) - 1u));
        if (place == 1) dir_set("XDG_CONFIG_HOME", files_in(&f, "conf"));
        for (i = 0u; i < LNV_ARRAY_COUNT(rows); ++i) {
            const LnvResult r = lnv_folder_path(NULL, rows[i].folder, NULL, &out);
            char path[600] = "";
            if (rows[i].behind != NULL) (void)snprintf(path, sizeof(path), "%s%s", f.path, rows[i].behind);
            if (r != (rows[i].behind != NULL ? LNV_OK : LNV_ERR_NOT_FOUND) || !dir_is(&out, path)) {
                lnv_test_failf(__FILE__, __LINE__, "folder %u: %s, %s", (unsigned)rows[i].folder, lnv_result_name(r), lnv_strbuf_cstr(&out));
            }
        }
        dir_check_no_memory(LNV_FOLDER_MUSIC);
        dir_check_no_memory(LNV_FOLDER_DESKTOP);
        LNV_CHECK(files_remove(files_in(&f, file)));
    }
    /* The file is there, but no home that it could mean. */
    LNV_CHECK(files_put(files_in(&f, "conf/user-dirs.dirs"), "XDG_MUSIC_DIR=\"$HOME/a\"\n") && unsetenv("HOME") == 0);
    LNV_CHECK_EQ_INT(lnv_folder_path(NULL, LNV_FOLDER_MUSIC, NULL, &out), LNV_ERR_NOT_FOUND);
    dir_set("HOME", f.path);
    /* The user wants no desktop: that is not the same as not having said it. */
    LNV_CHECK(files_put(files_in(&f, "conf/user-dirs.dirs"), "XDG_DESKTOP_DIR=\"$HOME/\"\n"));
    LNV_CHECK_EQ_INT(lnv_folder_path(NULL, LNV_FOLDER_DESKTOP, NULL, &out), LNV_ERR_NOT_FOUND);
    LNV_CHECK(files_put(files_in(&f, "conf/user-dirs.dirs"), "XDG_DESKTOP_DIR=\"$HOME\"\n"));
    LNV_CHECK_EQ_INT(lnv_folder_path(NULL, LNV_FOLDER_DESKTOP, NULL, &out), LNV_ERR_NOT_FOUND);
    for (place = 0; place < 2; ++place) {
        LNV_CHECK(files_put(files_in(&f, "conf/user-dirs.dirs"), place == 0 ? "" : "XDG_MUSIC_DIR=\"$HOME/a\"\n"));
        LNV_CHECK_OK(lnv_folder_path(NULL, LNV_FOLDER_DESKTOP, NULL, &out));
        LNV_CHECK(dir_is(&out, files_in(&f, "Desktop")));
        LNV_CHECK_EQ_INT(lnv_folder_path(NULL, LNV_FOLDER_VIDEOS, NULL, &out), LNV_ERR_NOT_FOUND);
        dir_check_no_memory(LNV_FOLDER_DESKTOP);
    }
    LNV_CHECK(files_put(files_in(&f, "conf/user-dirs.dirs"), "XDG_MUSIC_DIR=\"/a\xFF\"\n"));
    LNV_CHECK_EQ_INT(lnv_folder_path(NULL, LNV_FOLDER_MUSIC, NULL, &out), LNV_ERR_INVALID_DATA);
    LNV_CHECK(dir_is(&out, ""));
    LNV_CHECK(files_write(files_in(&f, "conf/user-dirs.dirs"), "XDG_MUSIC_DIR=\"/a\0b\"\n", 21u));
    LNV_CHECK_EQ_INT(lnv_folder_path(NULL, LNV_FOLDER_MUSIC, NULL, &out), LNV_ERR_INVALID_DATA);
    /* 64 KiB are read, more is taken for no file. */
    big = (char *)malloc(LNV_USER_DIRS_MAX_BYTES_ + 1u);
    LNV_REQUIRE(big != NULL);
    memset(big, '\n', LNV_USER_DIRS_MAX_BYTES_ + 1u);
    memcpy(big + LNV_USER_DIRS_MAX_BYTES_ - 18u, "XDG_MUSIC_DIR=\"/a\"", 18u);
    LNV_CHECK(files_write(files_in(&f, "conf/user-dirs.dirs"), big, LNV_USER_DIRS_MAX_BYTES_));
    LNV_CHECK_OK(lnv_folder_path(NULL, LNV_FOLDER_MUSIC, NULL, &out));
    LNV_CHECK(dir_is(&out, "/a"));
    LNV_CHECK(files_write(files_in(&f, "conf/user-dirs.dirs"), big, LNV_USER_DIRS_MAX_BYTES_ + 1u));
    LNV_CHECK_EQ_INT(lnv_folder_path(NULL, LNV_FOLDER_MUSIC, NULL, &out), LNV_ERR_NOT_FOUND);
    free(big);
    /* A folder in its place. */
    LNV_CHECK(files_remove(files_in(&f, "conf/user-dirs.dirs")) && files_make_dir(files_in(&f, "conf/user-dirs.dirs")));
    LNV_CHECK_EQ_INT(lnv_folder_path(NULL, LNV_FOLDER_MUSIC, NULL, &out), LNV_ERR_NOT_FOUND);
    dir_end();
    lnv_strbuf_destroy(&out);
    files_folder_end(&f);
}

#endif

LNV_TEST_SUITE(platform_folders) = {
    {"platform.folders.args", test_args},
    {"platform.folders.app_ids", test_app_ids},
    {"platform.folders.form", test_form},
#if !defined(__ANDROID__)
    {"platform.folders.program", test_program},
    {"platform.folders.no_memory", test_no_memory},
#endif
#if defined(_WIN32)
    {"platform.folders.as_before", test_as_before},
#elif defined(__APPLE__)
    {"platform.folders.in_home", test_in_home},
#elif defined(__linux__) && !defined(__ANDROID__)
    {"platform.folders.variables", test_variables},
    {"platform.folders.user_dirs_text", test_user_dirs_text},
    {"platform.folders.user_dirs", test_user_dirs},
#endif
};
LNV_TEST_SUITE_COUNT(platform_folders);
