/*
 * Lunivect Core - tests: files and folders on the disk (RFC-0039 section 4).
 * SPDX-License-Identifier: MIT
 *
 * Every test works in a folder of its own among the temporary files, and makes and checks what is in it with its own
 * system calls (files_fixture.h), not with the functions under test.
 */
#include "files_fixture.h"
#include "lnv_test.h"

#include "../../src/core/os_path.h"
#include "lunivect/core.h"

#include <stdio.h>
#include <string.h>

#define S(text) lnv_str_from_cstr(text)

/* Reads a small file with `fs` and compares it. */
static LnvResult tf_read(const LnvFileSystem *fs, const char *path, const char *expected)
{
    void *data = NULL;
    size_t size = 0u;
    const LnvResult r = lnv_fs_read_all(fs, path, NULL, 65536u, &data, &size);
    if (r != LNV_OK) return r;
    if (size != strlen(expected) || memcmp(data, expected, size) != 0) lnv_test_failf(__FILE__, __LINE__, "'%s' has other contents", path);
    lnv_free(lnv_default_allocator(), data, size + 1u, 1u);
    return LNV_OK;
}

/* ==== Long paths ===================================================================== */

/* [KI-2050] Windows takes paths that do not fit into 260 characters only with "\\?\" in front. */
static void test_long_paths(void)
{
    FilesFolder f;
    LnvContext *ctx = NULL;
    LnvSettings *s = NULL;
    LnvSettingsLoadReport rep;
    LnvPakBuilder *b = NULL;
    LnvPak *pak = NULL;
    LnvFileSystem *dfs = NULL;
    LnvStrBuf text;
    char folder[1200], path[1300], other[1400];
    int64_t value = 0;
    LNV_REQUIRE(files_folder_begin(&f, "long"));
    LNV_REQUIRE(files_make_long(f.path, 335u, folder, sizeof(folder)));
    (void)snprintf(path, sizeof(path), "%s/a.txt", folder);
    LNV_REQUIRE(files_write(path, "long", 4u));

    LNV_CHECK_OK(tf_read(lnv_native_file_system(), path, "long"));
    (void)snprintf(other, sizeof(other), "%s/b/../a.txt", folder);
    LNV_CHECK(files_make_dir(files_in(&f, "b")));
#if defined(_WIN32)
    LNV_CHECK_OK(tf_read(lnv_native_file_system(), other, "long"));     /* "b" does not matter: only the text counts there */
#endif
    LNV_CHECK_EQ_INT(tf_read(lnv_native_file_system(), folder, ""), LNV_ERR_NOT_FOUND);
    (void)snprintf(other, sizeof(other), "%s/none.txt", folder);
    LNV_CHECK_EQ_INT(tf_read(lnv_native_file_system(), other, ""), LNV_ERR_NOT_FOUND);
#if defined(_WIN32)
    /* With the prefix it always worked; it must also work with the same path after lnv_file_path_normalize. */
    (void)snprintf(other, sizeof(other), "\\\\?\\%s/a.txt", folder);
    {
        size_t i;
        for (i = 0u; other[i] != '\0'; ++i) other[i] = other[i] == '/' ? '\\' : other[i];
    }
    LNV_CHECK_OK(tf_read(lnv_native_file_system(), other, "long"));
    lnv_strbuf_init(&text, NULL);
    LNV_CHECK_OK(lnv_file_path_normalize(S(other), &text));
    LNV_CHECK_OK(tf_read(lnv_native_file_system(), lnv_strbuf_cstr(&text), "long"));
    lnv_strbuf_destroy(&text);
#else
    LNV_UNUSED(text);
#endif

    /* A folder as a file system: a long root, and a short root with a long name in it. */
    LNV_CHECK_OK(lnv_dir_file_system_create(NULL, folder, &dfs));
    LNV_CHECK_OK(tf_read(dfs, "a.txt", "long"));
    LNV_CHECK_EQ_INT(tf_read(dfs, "A.txt", ""), LNV_ERR_NOT_FOUND);
    lnv_dir_file_system_destroy(dfs);
    LNV_CHECK_OK(lnv_dir_file_system_create(NULL, f.path, &dfs));
    LNV_CHECK_OK(tf_read(dfs, path + strlen(f.path) + 1u, "long"));
    lnv_dir_file_system_destroy(dfs);

    LNV_CHECK_OK(lnv_context_create(NULL, &ctx));
    LNV_REQUIRE(ctx != NULL);
    LNV_CHECK_OK(lnv_pak_builder_create(ctx, &b));
    LNV_CHECK_OK(lnv_pak_builder_add_bytes(b, "x", LNV_PAK_ASSET_DATA, "1", 1u));
    (void)snprintf(other, sizeof(other), "%s/a.lnvpak", folder);
    LNV_CHECK_OK(lnv_pak_builder_write_file(b, other));
    LNV_CHECK_OK(lnv_pak_open_fs(ctx, NULL, other, NULL, &pak));
    if (pak != NULL) LNV_CHECK_EQ_U64(lnv_pak_entry_count(pak), 1u);
    lnv_pak_destroy(pak);
    lnv_pak_builder_destroy(b);

    /* Settings: a new file, a replaced one, one that is broken and is put aside. */
    LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &s));
    (void)snprintf(other, sizeof(other), "%s/settings.json", folder);
    LNV_CHECK_OK(lnv_settings_set_i64(s, LNV_SETTINGS_LAYER_USER, "n", 7));
    LNV_CHECK_OK(lnv_settings_save_file(s, LNV_SETTINGS_LAYER_USER, other));
    LNV_CHECK_OK(lnv_settings_set_i64(s, LNV_SETTINGS_LAYER_USER, "n", 8));
    LNV_CHECK_OK(lnv_settings_save_file(s, LNV_SETTINGS_LAYER_USER, other));
    LNV_CHECK_OK(lnv_settings_clear_layer(s, LNV_SETTINGS_LAYER_USER));
    LNV_CHECK_OK(lnv_settings_load_file(s, LNV_SETTINGS_LAYER_USER, other, &rep));
    LNV_CHECK(!rep.file_missing);
    LNV_CHECK(lnv_settings_get_i64(s, "n", &value) == LNV_OK && value == 8);
    LNV_CHECK(files_write(other, "{", 1u));
    LNV_CHECK_EQ_INT(lnv_settings_load_file(s, LNV_SETTINGS_LAYER_USER, other, &rep), LNV_ERR_INVALID_DATA);
    LNV_CHECK(rep.corrupt && rep.backup_path[0] != '\0' && files_exists(rep.backup_path));
    LNV_CHECK(!files_exists(other));
    lnv_settings_destroy(s);
    LNV_CHECK_EQ_INT(files_count(folder), 3);       /* a.txt, a.lnvpak, settings.json.corrupt.* */
    lnv_context_destroy(ctx);
    files_folder_end(&f);
    LNV_CHECK(!files_exists(f.path));
}

/* ==== Information about one file ====================================================== */

#define T_FOLLOW LNV_FS_FOLLOW_LINKS
#define T_2026 1782000000000000000ll        /* nanoseconds since 1970 */

static LnvFileInfo tf_stat(const char *path, LnvFsFlags flags, LnvResult expected)
{
    LnvFileInfo info = lnv_file_info_default();
    const LnvResult r = lnv_fs_stat(path, flags, &info);
    if (r != expected) lnv_test_failf(__FILE__, __LINE__, "stat('%.80s') is %s, not %s", path, lnv_result_name(r), lnv_result_name(expected));
    if (r != LNV_OK && (info.type != 0u || info.attributes != 0u || info.byte_size != 0u || info.modified_ns != 0 || info.id.volume != 0u)) {
        lnv_test_failf(__FILE__, __LINE__, "stat('%.80s') failed and left something", path);
    }
    return info;
}

static bool tf_same_id(const LnvFileInfo *a, const LnvFileInfo *b)
{
    return (a->attributes & b->attributes & LNV_FILE_ATTR_HAS_ID) != 0u && memcmp(&a->id, &b->id, sizeof(a->id)) == 0;
}

static void test_stat(void)
{
    static const int64_t times[] = {T_2026 + 123456700, 0, 1000000000, -1000000100, 4102444800000000000ll};
    FilesFolder f;
    LnvFileInfo a, b;
    size_t i;
    LNV_REQUIRE(files_folder_begin(&f, "stat"));
    LNV_CHECK(files_write(files_in(&f, "a.txt"), "12345", 5u));
    LNV_CHECK(files_make_dir(files_in(&f, "folder")));
    LNV_CHECK(files_write(files_in(&f, "folder/.dot"), "", 0u));

    a = tf_stat(files_in(&f, "a.txt"), 0u, LNV_OK);
    LNV_CHECK_EQ_U64(a.size, sizeof(LnvFileInfo));
    LNV_CHECK_EQ_U64(a.type, LNV_FILE_TYPE_FILE);
    LNV_CHECK_EQ_U64(a.byte_size, 5u);
    LNV_CHECK_EQ_U64(a.attributes, LNV_FILE_ATTR_HAS_ID);
    b = tf_stat(files_in(&f, "folder"), 0u, LNV_OK);
    LNV_CHECK_EQ_U64(b.type, LNV_FILE_TYPE_FOLDER);
    LNV_CHECK_EQ_U64(b.byte_size, 0u);
    LNV_CHECK(!tf_same_id(&a, &b) && a.id.volume == b.id.volume);

    /* The same file by other ways. */
    b = tf_stat(files_in(&f, "folder/../a.txt"), 0u, LNV_OK);
    LNV_CHECK(tf_same_id(&a, &b));
    b = tf_stat(files_in(&f, ".//folder//..//./a.txt"), T_FOLLOW, LNV_OK);      /* not a link: the flag changes nothing */
    LNV_CHECK(tf_same_id(&a, &b) && b.type == LNV_FILE_TYPE_FILE);
    a = tf_stat(files_in(&f, "folder"), 0u, LNV_OK);
    b = tf_stat(files_in(&f, "folder//"), 0u, LNV_OK);
    LNV_CHECK(tf_same_id(&a, &b));
    b = tf_stat(files_in(&f, "folder/."), 0u, LNV_OK);
    LNV_CHECK(tf_same_id(&a, &b));

    for (i = 0u; i < LNV_ARRAY_COUNT(times); ++i) {
        LNV_CHECK(files_set_time(files_in(&f, "a.txt"), times[i]));
        a = tf_stat(files_in(&f, "a.txt"), 0u, LNV_OK);
        if (a.modified_ns != times[i]) lnv_test_failf(__FILE__, __LINE__, "time %lld, not %lld", (long long)a.modified_ns, (long long)times[i]);
    }
    LNV_CHECK(files_set_read_only(files_in(&f, "a.txt"), true));
    a = tf_stat(files_in(&f, "a.txt"), 0u, LNV_OK);
    LNV_CHECK_EQ_U64(a.attributes, LNV_FILE_ATTR_HAS_ID | LNV_FILE_ATTR_READ_ONLY);
    LNV_CHECK(files_set_read_only(files_in(&f, "a.txt"), false));
#if defined(_WIN32)
    a = tf_stat(files_in(&f, "folder/.dot"), 0u, LNV_OK);
    LNV_CHECK_EQ_U64(a.attributes, LNV_FILE_ATTR_HAS_ID);
    LNV_CHECK(files_set_hidden(files_in(&f, "folder/.dot")));
#endif
    a = tf_stat(files_in(&f, "folder/.dot"), 0u, LNV_OK);
    LNV_CHECK_EQ_U64(a.attributes, LNV_FILE_ATTR_HAS_ID | LNV_FILE_ATTR_HIDDEN);
    a = tf_stat(files_in(&f, "folder/."), 0u, LNV_OK);
    LNV_CHECK_EQ_U64(a.attributes, LNV_FILE_ATTR_HAS_ID);
    a = tf_stat(files_in(&f, "folder/.."), 0u, LNV_OK);
    LNV_CHECK_EQ_U64(a.attributes, LNV_FILE_ATTR_HAS_ID);

    (void)tf_stat(files_in(&f, "none"), 0u, LNV_ERR_NOT_FOUND);
    (void)tf_stat(files_in(&f, "none"), T_FOLLOW, LNV_ERR_NOT_FOUND);
    (void)tf_stat(files_in(&f, "none/a"), 0u, LNV_ERR_NOT_FOUND);
    (void)tf_stat(files_in(&f, "a.txt/a"), 0u, LNV_ERR_NOT_FOUND);
    files_folder_end(&f);
}

static void test_stat_arguments(void)
{
    static char text[LNV_FS_MAX_PATH_BYTES + 2u];
    struct { LnvFileInfo info; unsigned char behind[32]; } large;
    LnvFileInfo info = lnv_file_info_default();
    size_t i;
    LNV_CHECK_EQ_INT(lnv_fs_stat(".", 0u, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_fs_stat(NULL, 0u, &info), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_fs_stat(".", 0x2u, &info), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_fs_stat(".", 0x80000001u, &info), LNV_ERR_INVALID_ARGUMENT);
    info.size = 0u;
    LNV_CHECK_EQ_INT(lnv_fs_stat(".", 0u, &info), LNV_ERR_INVALID_ARGUMENT);
    info.size = (uint32_t)sizeof(info) - 1u;
    LNV_CHECK_EQ_INT(lnv_fs_stat(".", 0u, &info), LNV_ERR_INVALID_ARGUMENT);
    /* A program that was compiled with a later version, with more fields. */
    memset(&large, 0xA5, sizeof(large));
    large.info.size = (uint32_t)sizeof(large);
    LNV_CHECK_OK(lnv_fs_stat(".", 0u, &large.info));
    LNV_CHECK_EQ_U64(large.info.size, sizeof(LnvFileInfo));
    LNV_CHECK_EQ_U64(large.info.type, LNV_FILE_TYPE_FOLDER);
    for (i = 0u; i < sizeof(large.behind); ++i) LNV_CHECK(large.behind[i] == 0xA5u);

    (void)tf_stat("", 0u, LNV_ERR_INVALID_ARGUMENT);
    (void)tf_stat("a\xFF" "b", 0u, LNV_ERR_INVALID_ARGUMENT);
    (void)tf_stat("a\xED\xA0\x80", 0u, LNV_ERR_INVALID_ARGUMENT);     /* half a pair */
    /* 4096 bytes are allowed, whatever the system says to them; one more is not, with '/' at the end too. */
    memset(text, '/', sizeof(text) - 1u);
    text[0] = '.';
    text[LNV_FS_MAX_PATH_BYTES] = '\0';
    LNV_CHECK_EQ_U64(tf_stat(text, 0u, LNV_OK).type, LNV_FILE_TYPE_FOLDER);
    text[LNV_FS_MAX_PATH_BYTES] = '/';
    (void)tf_stat(text, 0u, LNV_ERR_LIMIT_EXCEEDED);
}

static void test_links(void)
{
    FilesFolder f;
    LnvFileInfo a, b, link;
    LnvDir *dir = NULL;
    LnvDirEntry e;
    bool symlinks;
    LNV_REQUIRE(files_folder_begin(&f, "links"));
    LNV_CHECK(files_write(files_in(&f, "a.txt"), "12345", 5u));
    LNV_CHECK(files_make_dir(files_in(&f, "folder")));
    LNV_CHECK(files_write(files_in(&f, "folder/in"), "1", 1u));
    a = tf_stat(files_in(&f, "folder"), 0u, LNV_OK);

    /* A junction needs no right on Windows. */
    LNV_CHECK(files_junction(files_in(&f, "folder"), files_in(&f, "junction")));
    LNV_CHECK(files_junction(files_in(&f, "gone"), files_in(&f, "broken")));
    link = tf_stat(files_in(&f, "junction"), 0u, LNV_OK);
    LNV_CHECK_EQ_U64(link.type, LNV_FILE_TYPE_LINK);
    LNV_CHECK_EQ_U64(link.byte_size, 0u);
    LNV_CHECK(!tf_same_id(&a, &link));
    b = tf_stat(files_in(&f, "junction/"), 0u, LNV_OK);         /* Linux would follow it */
    LNV_CHECK(tf_same_id(&link, &b) && b.type == LNV_FILE_TYPE_LINK);
    b = tf_stat(files_in(&f, "junction"), T_FOLLOW, LNV_OK);
    LNV_CHECK(tf_same_id(&a, &b) && b.type == LNV_FILE_TYPE_FOLDER);
    b = tf_stat(files_in(&f, "junction/in"), 0u, LNV_OK);       /* in the middle of a path it is always followed */
    LNV_CHECK_EQ_U64(b.byte_size, 1u);
    LNV_CHECK_EQ_U64(tf_stat(files_in(&f, "broken"), 0u, LNV_OK).type, LNV_FILE_TYPE_LINK);
    (void)tf_stat(files_in(&f, "broken"), T_FOLLOW, LNV_ERR_NOT_FOUND);

    LNV_CHECK_EQ_INT(lnv_dir_open(NULL, files_in(&f, "junction"), 0u, &dir), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_dir_open(NULL, files_in(&f, "junction//"), 0u, &dir), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_dir_open(NULL, files_in(&f, "broken"), 0u, &dir), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_dir_open(NULL, files_in(&f, "broken"), T_FOLLOW, &dir), LNV_ERR_NOT_FOUND);
    LNV_CHECK(dir == NULL);
    LNV_CHECK_OK(lnv_dir_open(NULL, files_in(&f, "junction"), T_FOLLOW, &dir));
    LNV_CHECK_OK(lnv_dir_next(dir, &e));
    LNV_CHECK(e.name != NULL && strcmp(e.name, "in") == 0);
    lnv_dir_close(dir);

    symlinks = files_symlink("a.txt", files_in(&f, "file link"), false);
    if (symlinks) {
        a = tf_stat(files_in(&f, "a.txt"), 0u, LNV_OK);
        link = tf_stat(files_in(&f, "file link"), 0u, LNV_OK);
        LNV_CHECK(link.type == LNV_FILE_TYPE_LINK && link.byte_size == 0u && !tf_same_id(&a, &link));
        b = tf_stat(files_in(&f, "file link"), T_FOLLOW, LNV_OK);
        LNV_CHECK(tf_same_id(&a, &b) && b.type == LNV_FILE_TYPE_FILE && b.byte_size == 5u);
        LNV_CHECK_EQ_INT(lnv_dir_open(NULL, files_in(&f, "file link"), 0u, &dir), LNV_ERR_PRECONDITION);
        LNV_CHECK_EQ_INT(lnv_dir_open(NULL, files_in(&f, "file link"), T_FOLLOW, &dir), LNV_ERR_PRECONDITION);
        LNV_CHECK(files_symlink("folder", files_in(&f, "folder link"), true));
        LNV_CHECK_EQ_U64(tf_stat(files_in(&f, "folder link"), 0u, LNV_OK).type, LNV_FILE_TYPE_LINK);
        LNV_CHECK_EQ_U64(tf_stat(files_in(&f, "folder link"), T_FOLLOW, LNV_OK).type, LNV_FILE_TYPE_FOLDER);
        /* Two links in a row, a circle, and one that leads through a file. */
        LNV_CHECK(files_symlink("file link", files_in(&f, "second"), false));
        b = tf_stat(files_in(&f, "second"), T_FOLLOW, LNV_OK);
        LNV_CHECK(tf_same_id(&a, &b));
        LNV_CHECK(files_symlink("circle b", files_in(&f, "circle a"), false) && files_symlink("circle a", files_in(&f, "circle b"), false));
        LNV_CHECK_EQ_U64(tf_stat(files_in(&f, "circle a"), 0u, LNV_OK).type, LNV_FILE_TYPE_LINK);
        (void)tf_stat(files_in(&f, "circle a"), T_FOLLOW, LNV_ERR_NOT_FOUND);
        LNV_CHECK_EQ_INT(lnv_dir_open(NULL, files_in(&f, "circle a"), 0u, &dir), LNV_ERR_PRECONDITION);
        LNV_CHECK_EQ_INT(lnv_dir_open(NULL, files_in(&f, "circle a"), T_FOLLOW, &dir), LNV_ERR_NOT_FOUND);
        (void)tf_stat(files_in(&f, "circle a/x"), 0u, LNV_ERR_NOT_FOUND);
        LNV_CHECK(files_symlink("a.txt/x", files_in(&f, "through"), false));
        (void)tf_stat(files_in(&f, "through"), T_FOLLOW, LNV_ERR_NOT_FOUND);
        LNV_CHECK_EQ_INT(lnv_dir_open(NULL, files_in(&f, "through"), T_FOLLOW, &dir), LNV_ERR_NOT_FOUND);
    } else {
        printf("  SKIP: this user may not make symbolic links (junctions were tested)\n");
    }
    files_folder_end(&f);
    LNV_CHECK(!files_exists(f.path));
}

/* ==== Names ========================================================================== */

/* What Windows does with special names, and what the functions do with them. */
static void test_names(void)
{
#if defined(_WIN32)
    static const char *const odd[] = {"a.", "a ", "a.txt. . ", "NUL", "con.txt", "COM1", "aux.", "\xE4\xB8\xAD\xE6\x96\x87.txt", "...", " a", "conin$"};
    static const char *const refused[] = {"a:b", "a.txt:b", "a.txt::$DATA", "folder/a:b", "folder:x/a"};
    static const char *const impossible[] = {"a*", "a?", "<", "a\"b", "a|b", "a\tb"};
    static const char *const devices[] = {"\\\\.\\C:", "\\\\.\\NUL", "//./NUL", "\\\\?\\NUL", "\\\\?\\Volume{0}\\a", "\\??\\C:\\", "//server/pipe/a",
                                          "\\\\?\\GLOBALROOT\\Device\\Null", "//server", "C:", "C:a", "\\\\?\\C:", "\\\\?\\C:\\..\\Windows"};
    static const char *const system_files[] = {"C:/pagefile.sys", "C:/swapfile.sys", "D:/pagefile.sys"};
#else
    static const char *const odd[] = {"a.", "a ", "NUL", "a:b", "a\\b", "a*?\"<>|", "\n", "...", "\xE4\xB8\xAD\xE6\x96\x87.txt", "C:"};
#endif
    FilesFolder f;
    LnvFileInfo info;
    LnvDir *dir = NULL;
    LnvDirEntry e;
    LnvOsChar_ os[LNV_OS_PATH_CHARS_];
    size_t i, found = 0u;
    LNV_REQUIRE(files_folder_begin(&f, "names"));
    for (i = 0u; i < LNV_ARRAY_COUNT(odd); ++i) {
        const char *path = files_in(&f, odd[i]);
        if (!files_write(path, "123456789012", i + 1u)) lnv_test_failf(__FILE__, __LINE__, "cannot make '%s'", odd[i]);
    }
    /* Every one is found under its own name, and under no other. */
    for (i = 0u; i < LNV_ARRAY_COUNT(odd); ++i) {
        info = tf_stat(files_in(&f, odd[i]), 0u, LNV_OK);
        LNV_CHECK(info.type == LNV_FILE_TYPE_FILE && info.byte_size == i + 1u);
    }
    (void)tf_stat(files_in(&f, "a"), 0u, LNV_ERR_NOT_FOUND);
    (void)tf_stat(files_in(&f, "con"), 0u, LNV_ERR_NOT_FOUND);
    LNV_CHECK_OK(lnv_dir_open(NULL, f.path, 0u, &dir));
    while (lnv_dir_next(dir, &e) == LNV_OK && e.name != NULL) {
        for (i = 0u; i < LNV_ARRAY_COUNT(odd) && strcmp(odd[i], e.name) != 0; ++i) {}
        if (i == LNV_ARRAY_COUNT(odd)) lnv_test_failf(__FILE__, __LINE__, "'%s' is not one of them", e.name);
        LNV_CHECK_EQ_U64(e.name_len, strlen(e.name));
        ++found;
    }
    LNV_CHECK_EQ_U64(found, LNV_ARRAY_COUNT(odd));
    lnv_dir_close(dir);

#if defined(_WIN32)
    LNV_CHECK(files_make_dir(files_in(&f, "folder")));
    LNV_CHECK(files_write(files_in(&f, "a.txt"), "1", 1u));
    for (i = 0u; i < LNV_ARRAY_COUNT(refused); ++i) (void)tf_stat(files_in(&f, refused[i]), 0u, LNV_ERR_INVALID_ARGUMENT);
    for (i = 0u; i < LNV_ARRAY_COUNT(impossible); ++i) (void)tf_stat(files_in(&f, impossible[i]), 0u, LNV_ERR_INVALID_ARGUMENT);
    for (i = 0u; i < LNV_ARRAY_COUNT(devices); ++i) (void)tf_stat(devices[i], 0u, LNV_ERR_INVALID_ARGUMENT);
    /* "\\?\" in front changes nothing: names are literal anyway. */
    {
        char text[600];
        size_t k;
        (void)snprintf(text, sizeof(text), "\\\\?\\%s\\a.txt. . ", f.path);
        LNV_CHECK_EQ_U64(tf_stat(text, 0u, LNV_OK).byte_size, 3u);
        (void)snprintf(text, sizeof(text), "//?/%s/folder/../a.", f.path);
        LNV_CHECK_EQ_U64(tf_stat(text, 0u, LNV_OK).byte_size, 1u);
        (void)snprintf(text, sizeof(text), "%s\\folder\\..\\a.txt", f.path);
        for (k = 0u; text[k] != '\0'; ++k) text[k] = text[k] == '/' ? '\\' : text[k];
        LNV_CHECK_EQ_U64(tf_stat(text, 0u, LNV_OK).byte_size, 1u);
    }
    for (i = 0u; i < LNV_ARRAY_COUNT(system_files); ++i) {
        if (!files_exists(system_files[i])) continue;       /* it says so for files that nobody can open too */
        info = tf_stat(system_files[i], 0u, LNV_OK);
        LNV_CHECK(info.type == LNV_FILE_TYPE_FILE && info.byte_size > 0u && (info.attributes & LNV_FILE_ATTR_HIDDEN) != 0u);
    }
    /* Names that a new file may not have. The last name counts: the folder can be there already. */
    for (i = 0u; i < 7u; ++i) LNV_CHECK_EQ_INT(lnv_os_path_(files_in(&f, odd[i]), true, os), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_os_path_("NUL", true, os), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_os_path_("NUL/", true, os), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_os_path_("...", true, os), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_os_path_("NUL/a", true, os));
    LNV_CHECK_OK(lnv_os_path_(odd[7], true, os));
    LNV_CHECK_OK(lnv_os_path_(" a", true, os));
    LNV_CHECK_OK(lnv_os_path_("C:/", true, os));
    LNV_CHECK(wcscmp(os, L"\\\\?\\C:\\") == 0);
    LNV_CHECK_OK(lnv_os_path_("//server/share/x/../y", true, os));
    LNV_CHECK(wcscmp(os, L"\\\\?\\UNC\\server\\share\\y") == 0);
    LNV_CHECK_OK(lnv_os_path_("\\\\?\\UNC\\server\\share", false, os));
    LNV_CHECK(wcscmp(os, L"\\\\?\\UNC\\server\\share") == 0);
#else
    for (i = 0u; i < LNV_ARRAY_COUNT(odd); ++i) LNV_CHECK_OK(lnv_os_path_(odd[i], true, os));
    LNV_CHECK_OK(lnv_os_path_("///", false, os));
    LNV_CHECK(strcmp(os, "/") == 0);
    LNV_CHECK_OK(lnv_os_path_("a//", false, os));
    LNV_CHECK(strcmp(os, "a") == 0);
#endif
    files_folder_end(&f);
}

/* Paths from the current folder. Other tests rely on that folder too, so it is not changed. */
static void test_relative(void)
{
    LnvFileInfo a, b;
    LNV_CHECK(files_make_dir_here("lnv_files_here"));
    a = tf_stat("lnv_files_here", 0u, LNV_OK);
    b = tf_stat("./lnv_files_here/../lnv_files_here/", 0u, LNV_OK);
    LNV_CHECK(tf_same_id(&a, &b) && a.type == LNV_FILE_TYPE_FOLDER);
    LNV_CHECK_EQ_U64(tf_stat(".", 0u, LNV_OK).type, LNV_FILE_TYPE_FOLDER);
    LNV_CHECK_EQ_U64(tf_stat("..", 0u, LNV_OK).type, LNV_FILE_TYPE_FOLDER);
    LNV_CHECK_EQ_U64(tf_stat("/", 0u, LNV_OK).type, LNV_FILE_TYPE_FOLDER);
    a = tf_stat("/", 0u, LNV_OK);
    b = tf_stat("../../../../../../../../../../../../../../../../../../../../../..", 0u, LNV_OK);
    LNV_CHECK(tf_same_id(&a, &b));
    LNV_CHECK(files_remove_here("lnv_files_here"));
    (void)tf_stat("lnv_files_here", 0u, LNV_ERR_NOT_FOUND);
}

/* ==== Listing ======================================================================== */

static void test_list(void)
{
    enum { COUNT = 3000 };
    static bool seen[COUNT];
    FilesFolder f;
    LnvTrackingAllocator tr;
    LnvDir *dir = NULL;
    LnvDirEntry e;
    LnvFileInfo info = lnv_file_info_default(), direct;
    char path[600], name[260];
    size_t i, folders = 0u, files = 0u;
    LNV_REQUIRE(files_folder_begin(&f, "list"));
    lnv_tracking_allocator_init(&tr, lnv_default_allocator());

    /* Empty. */
    LNV_CHECK_OK(lnv_dir_open(&tr.iface, f.path, 0u, &dir));
    LNV_REQUIRE(dir != NULL);
    LNV_CHECK_EQ_INT(lnv_dir_entry_info(dir, &info), LNV_ERR_PRECONDITION);     /* nothing returned yet */
    for (i = 0u; i < 3u; ++i) {
        memset(&e, 0xA5, sizeof(e));
        LNV_CHECK_OK(lnv_dir_next(dir, &e));
        LNV_CHECK(e.name == NULL && e.name_len == 0u && e.type == 0u);
    }
    LNV_CHECK_EQ_U64(lnv_dir_skipped(dir), 0u);
    lnv_dir_close(dir);

    /* More than fits into the memory at once, with names of very different lengths. */
    for (i = 0u; i < COUNT; ++i) {
        const int pad = (int)(i % 11u == 0u ? 240u : i % 50u);
        (void)snprintf(path, sizeof(path), "%s/%0*u", f.path, pad + 5, (unsigned)i);
        if (i % 7u == 0u) LNV_CHECK(files_make_dir(path));
        else LNV_CHECK(files_write(path, name, i % 100u));
    }
    LNV_CHECK_OK(lnv_dir_open(&tr.iface, f.path, 0u, &dir));
    memset(seen, 0, sizeof(seen));
    for (;;) {
        unsigned n = COUNT;
        LNV_CHECK_OK(lnv_dir_next(dir, &e));
        if (e.name == NULL) break;
        LNV_CHECK_EQ_U64(e.name_len, strlen(e.name));
        if (sscanf(e.name, "%u", &n) != 1 || n >= COUNT || seen[n]) {
            lnv_test_failf(__FILE__, __LINE__, "'%s' is unexpected", e.name);
            break;
        }
        seen[n] = true;
        LNV_CHECK_EQ_U64(e.type, n % 7u == 0u ? LNV_FILE_TYPE_FOLDER : LNV_FILE_TYPE_FILE);
        if (e.type == LNV_FILE_TYPE_FOLDER) ++folders;
        else ++files;
        memset(&info, 0xA5, sizeof(info));
        info.size = (uint32_t)sizeof(info);
        LNV_CHECK_OK(lnv_dir_entry_info(dir, &info));
        LNV_CHECK_EQ_U64(info.byte_size, n % 7u == 0u ? 0u : n % 100u);
        if (n % 97u == 0u) {
            (void)snprintf(path, sizeof(path), "%s/%s", f.path, e.name);
            direct = tf_stat(path, 0u, LNV_OK);
            LNV_CHECK(memcmp(&direct, &info, sizeof(info)) == 0);
            LNV_CHECK_OK(lnv_dir_entry_info(dir, &info));       /* as often as one likes */
        }
    }
    LNV_CHECK_EQ_U64(files + folders, COUNT);
    LNV_CHECK_EQ_INT(lnv_dir_entry_info(dir, &info), LNV_ERR_PRECONDITION);     /* at the end */
    LNV_CHECK(info.type == 0u && info.size == sizeof(info));
    lnv_dir_close(dir);

    LNV_CHECK_EQ_INT(lnv_dir_open(&tr.iface, files_in(&f, "none"), 0u, &dir), LNV_ERR_NOT_FOUND);
    LNV_CHECK(dir == NULL);
    LNV_CHECK_EQ_INT(lnv_dir_open(&tr.iface, files_in(&f, "000001"), 0u, &dir), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_dir_open(&tr.iface, files_in(&f, "000001"), T_FOLLOW, &dir), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_dir_open(&tr.iface, files_in(&f, "000001/a"), 0u, &dir), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(lnv_dir_open(&tr.iface, f.path, 0u, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_dir_open(&tr.iface, NULL, 0u, &dir), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_dir_open(&tr.iface, f.path, 4u, &dir), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_dir_open(&tr.iface, "", 0u, &dir), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_dir_next(NULL, &e), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_dir_entry_info(NULL, &info), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_U64(lnv_dir_skipped(NULL), 0u);
    lnv_dir_close(NULL);
    LNV_CHECK_OK(lnv_dir_open(&tr.iface, f.path, 0u, &dir));
    LNV_CHECK_EQ_INT(lnv_dir_next(dir, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_dir_entry_info(dir, NULL), LNV_ERR_INVALID_ARGUMENT);
    lnv_dir_close(dir);         /* in the middle */

    /* The root of a drive, or of the system: it has no "." and ".." on Windows. */
    LNV_CHECK_OK(lnv_dir_open(NULL, "/", T_FOLLOW, &dir));
    i = 0u;
    while (dir != NULL && lnv_dir_next(dir, &e) == LNV_OK && e.name != NULL) ++i;
    LNV_CHECK(i > 0u);
    lnv_dir_close(dir);
    LNV_CHECK_EQ_U64(lnv_tracking_allocator_report(&tr, NULL, NULL), 0u);
    lnv_tracking_allocator_destroy(&tr);
    files_folder_end(&f);
}

/* Names that are not valid Unicode are counted, not returned; and a folder that changes while it is listed. */
static void test_list_skips(void)
{
    FilesFolder f;
    LnvDir *dir = NULL;
    LnvDirEntry e;
    LnvFileInfo info = lnv_file_info_default();
    int made, seen = 0;
    LNV_REQUIRE(files_folder_begin(&f, "skips"));
    LNV_CHECK(files_write(files_in(&f, "good"), "1", 1u));
    made = files_write_bad_names(f.path);
    LNV_CHECK(files_write(files_in(&f, "good 2"), "1", 1u));
    if (made == 0) printf("  SKIP: this file system takes no names that are not Unicode\n");
    LNV_CHECK_OK(lnv_dir_open(NULL, f.path, 0u, &dir));
    while (lnv_dir_next(dir, &e) == LNV_OK && e.name != NULL) {
        LNV_CHECK(strncmp(e.name, "good", 4u) == 0);
        ++seen;
    }
    LNV_CHECK_EQ_INT(seen, 2);
    LNV_CHECK_EQ_U64(lnv_dir_skipped(dir), made);
    lnv_dir_close(dir);

    /* An entry that is gone when it is asked for. */
    LNV_CHECK_OK(lnv_dir_open(NULL, f.path, 0u, &dir));
    do {
        LNV_CHECK_OK(lnv_dir_next(dir, &e));
    } while (e.name != NULL && strcmp(e.name, "good") != 0);
    LNV_CHECK(files_remove(files_in(&f, "good")));
#if defined(_WIN32)
    LNV_CHECK_OK(lnv_dir_entry_info(dir, &info));       /* came with the name */
#else
    LNV_CHECK_EQ_INT(lnv_dir_entry_info(dir, &info), LNV_ERR_NOT_FOUND);
#endif
    LNV_CHECK_OK(lnv_dir_next(dir, &e));
    lnv_dir_close(dir);
    files_folder_end(&f);
    LNV_CHECK(!files_exists(f.path));
}

#if defined(_WIN32)
/* A file or folder that another program has for itself, and a reparse point that is no link. */
static void test_windows_special(void)
{
    FilesFolder f;
    LnvDir *dir = NULL;
    LnvDirEntry e;
    void *held;
    LNV_REQUIRE(files_folder_begin(&f, "special"));
    LNV_CHECK(files_write(files_in(&f, "a"), "123", 3u) && files_make_dir(files_in(&f, "d")));
    held = files_hold(files_in(&f, "a"));
    LNV_CHECK_EQ_U64(tf_stat(files_in(&f, "a"), 0u, LNV_OK).byte_size, 3u);
    LNV_CHECK_EQ_INT(lnv_dir_open(NULL, files_in(&f, "a"), 0u, &dir), LNV_ERR_PRECONDITION);
    files_release(held);
    held = files_hold(files_in(&f, "d"));
    LNV_CHECK_EQ_U64(tf_stat(files_in(&f, "d"), 0u, LNV_OK).type, LNV_FILE_TYPE_FOLDER);
    LNV_CHECK_EQ_INT(lnv_dir_open(NULL, files_in(&f, "d"), 0u, &dir), LNV_ERR_BUSY);
    LNV_CHECK(dir == NULL);
    files_release(held);

    /* Files in the cloud are marked like this. Nobody here handles the mark, so opening them through it fails. */
    LNV_CHECK(files_write(files_in(&f, "d/in"), "1", 1u) && files_make_dir(files_in(&f, "marked")));
    if (files_mark(files_in(&f, "a")) && files_mark(files_in(&f, "marked"))) {
        LNV_CHECK_EQ_U64(tf_stat(files_in(&f, "a"), 0u, LNV_OK).type, LNV_FILE_TYPE_FILE);
        LNV_CHECK_EQ_U64(tf_stat(files_in(&f, "a"), T_FOLLOW, LNV_OK).byte_size, 3u);
        LNV_CHECK_EQ_U64(tf_stat(files_in(&f, "marked"), T_FOLLOW, LNV_OK).type, LNV_FILE_TYPE_FOLDER);
        LNV_CHECK_OK(lnv_dir_open(NULL, files_in(&f, "marked"), 0u, &dir));
        LNV_CHECK_OK(lnv_dir_next(dir, &e));
        LNV_CHECK(e.name == NULL);
        lnv_dir_close(dir);
        LNV_CHECK_OK(lnv_dir_open(NULL, f.path, 0u, &dir));
        while (lnv_dir_next(dir, &e) == LNV_OK && e.name != NULL) LNV_CHECK(e.type != LNV_FILE_TYPE_LINK);
        lnv_dir_close(dir);
    } else {
        printf("  SKIP: this file system has no reparse points\n");
    }
    files_folder_end(&f);
    LNV_CHECK(!files_exists(f.path));
}
#else
static void test_posix_special(void)
{
    FilesFolder f;
    LnvDir *dir = NULL;
    LnvDirEntry e;
    LnvFileInfo info = lnv_file_info_default();
    LNV_REQUIRE(files_folder_begin(&f, "special"));
    LNV_CHECK(files_make_pipe(files_in(&f, "pipe")));
    LNV_CHECK_EQ_U64(tf_stat(files_in(&f, "pipe"), 0u, LNV_OK).type, LNV_FILE_TYPE_OTHER);
    LNV_CHECK_EQ_INT(lnv_dir_open(NULL, files_in(&f, "pipe"), 0u, &dir), LNV_ERR_PRECONDITION);    /* and does not wait */
    LNV_CHECK_OK(lnv_dir_open(NULL, f.path, 0u, &dir));
    LNV_CHECK_OK(lnv_dir_next(dir, &e));
    LNV_CHECK(e.name != NULL && e.type == LNV_FILE_TYPE_OTHER);
    LNV_CHECK_OK(lnv_dir_entry_info(dir, &info));
    LNV_CHECK(info.type == LNV_FILE_TYPE_OTHER && info.byte_size == 0u);
    lnv_dir_close(dir);
    LNV_CHECK_EQ_U64(tf_stat("/dev/null", 0u, LNV_OK).type, LNV_FILE_TYPE_OTHER);
    LNV_CHECK(files_make_dir(files_in(&f, "closed")) && files_set_mode(files_in(&f, "closed"), 0u));
    if (!files_is_root()) LNV_CHECK_EQ_INT(lnv_dir_open(NULL, files_in(&f, "closed"), 0u, &dir), LNV_ERR_ACCESS_DENIED);
    if (!files_is_root()) (void)tf_stat(files_in(&f, "closed/a"), 0u, LNV_ERR_ACCESS_DENIED);
    LNV_CHECK_EQ_U64(tf_stat(files_in(&f, "closed"), 0u, LNV_OK).attributes, LNV_FILE_ATTR_HAS_ID | LNV_FILE_ATTR_READ_ONLY);
    files_folder_end(&f);
}
#endif

LNV_TEST_SUITE(files) = {
    {"files.long_paths", test_long_paths},
    {"files.stat", test_stat},
    {"files.stat_arguments", test_stat_arguments},
    {"files.links", test_links},
    {"files.names", test_names},
    {"files.relative", test_relative},
    {"files.list", test_list},
    {"files.list_skips", test_list_skips},
#if defined(_WIN32)
    {"files.windows_special", test_windows_special},
#else
    {"files.posix_special", test_posix_special},
#endif
};
LNV_TEST_SUITE_COUNT(files);
