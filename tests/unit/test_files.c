/*
 * Lunivect Core - tests: files and folders on the disk (RFC-0039 section 4).
 * SPDX-License-Identifier: MIT
 *
 * Every test works in a folder of its own among the temporary files, and makes and checks what is in it with its own
 * system calls (files_fixture.h), not with the functions under test.
 */
#include "files_faults.h"
#include "files_fixture.h"
#include "lnv_test.h"

#include "../../src/core/os_path.h"
#include "lunivect/core.h"

#include <stdio.h>
#include <string.h>
#if defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>
#else
#  include <errno.h>
#endif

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
    LnvSettingsLoadReport rep = lnv_settings_load_report_default();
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
    /* Seconds that do not fit into 64 bits of nanoseconds. Not every file system can store them. */
    if (files_set_seconds(files_in(&f, "a.txt"), 9300000000ll)) LNV_CHECK(tf_stat(files_in(&f, "a.txt"), 0u, LNV_OK).modified_ns == INT64_MAX);
    if (files_set_seconds(files_in(&f, "a.txt"), -9300000000ll)) LNV_CHECK(tf_stat(files_in(&f, "a.txt"), 0u, LNV_OK).modified_ns == INT64_MIN);
    if (files_set_seconds(files_in(&f, "a.txt"), 9223372035ll)) {
        LNV_CHECK(tf_stat(files_in(&f, "a.txt"), 0u, LNV_OK).modified_ns == 9223372035000000000ll);
    }
    if (files_set_seconds(files_in(&f, "a.txt"), -9223372035ll)) {
        LNV_CHECK(tf_stat(files_in(&f, "a.txt"), 0u, LNV_OK).modified_ns == -9223372035000000000ll);
    }
    LNV_CHECK(files_write(files_in(&f, "large"), "", 0u));
    if (files_set_size(files_in(&f, "large"), 5000000001ll)) {
        LNV_CHECK_EQ_U64(tf_stat(files_in(&f, "large"), 0u, LNV_OK).byte_size, 5000000001u);
    }
    LNV_CHECK(files_set_read_only(files_in(&f, "a.txt"), true));
    a = tf_stat(files_in(&f, "a.txt"), 0u, LNV_OK);
    LNV_CHECK_EQ_U64(a.attributes, LNV_FILE_ATTR_HAS_ID | LNV_FILE_ATTR_READ_ONLY);
    LNV_CHECK(files_set_read_only(files_in(&f, "a.txt"), false));
#if defined(_WIN32)
    a = tf_stat(files_in(&f, "folder/.dot"), 0u, LNV_OK);
    LNV_CHECK_EQ_U64(a.attributes, LNV_FILE_ATTR_HAS_ID);
    LNV_CHECK(files_set_hidden(files_in(&f, "folder/.dot")));
    /* Windows marks folders with a picture of their own as read-only; it means nothing. */
    LNV_CHECK(files_set_read_only(files_in(&f, "folder"), true));
    LNV_CHECK_EQ_U64(tf_stat(files_in(&f, "folder"), 0u, LNV_OK).attributes, LNV_FILE_ATTR_HAS_ID);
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
    LnvAllocator broken;
    LnvDir *dir = NULL;
    size_t i;
    LNV_CHECK_EQ_INT(lnv_fs_stat(".", 0u, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_fs_stat(NULL, 0u, &info), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_fs_stat(".", 0x2u, &info), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_fs_stat(".", 0x80000001u, &info), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_dir_open(NULL, ".", 0u, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_dir_open(NULL, NULL, 0u, &dir), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_dir_open(NULL, ".", 0x2u, &dir), LNV_ERR_INVALID_ARGUMENT);
    broken = *lnv_default_allocator();
    broken.size = 0u;
    LNV_CHECK_EQ_INT(lnv_dir_open(&broken, ".", 0u, &dir), LNV_ERR_INVALID_ARGUMENT);
    broken = *lnv_default_allocator();
    broken.alloc = NULL;
    LNV_CHECK_EQ_INT(lnv_dir_open(&broken, ".", 0u, &dir), LNV_ERR_INVALID_ARGUMENT);
    broken = *lnv_default_allocator();
    broken.free = NULL;
    LNV_CHECK_EQ_INT(lnv_dir_open(&broken, ".", 0u, &dir), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(dir == NULL);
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
    static char longest_path[1400];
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
    /* The longest name, and one that needs the most bytes. */
    {
        static char longest[256 * 3];
#if defined(_WIN32)
        const size_t count = 255u;          /* UTF-16 units */
#else
        const size_t count = 85u;           /* 255 bytes */
#endif
        for (i = 0u; i < count; ++i) memcpy(longest + 3u * i, "\xE4\xB8\xAD", 4u);
        LNV_CHECK(files_make_dir(files_in(&f, "long")));
        (void)snprintf(longest_path, sizeof(longest_path), "%s/long/%s", f.path, longest);
        LNV_CHECK(files_write(longest_path, "12", 2u));
        LNV_CHECK_EQ_U64(tf_stat(longest_path, 0u, LNV_OK).byte_size, 2u);
        LNV_CHECK_OK(lnv_dir_open(NULL, files_in(&f, "long"), 0u, &dir));
        LNV_CHECK(lnv_dir_next(dir, &e) == LNV_OK && e.name != NULL && e.name_len == 3u * count && strcmp(e.name, longest) == 0);
        LNV_CHECK(lnv_dir_next(dir, &e) == LNV_OK && e.name == NULL && lnv_dir_skipped(dir) == 0u);
        lnv_dir_close(dir);
    }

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
    if (files_exists("C:/System Volume Information")) {     /* only the system may look into it */
        info = tf_stat("C:/System Volume Information", 0u, LNV_OK);
        LNV_CHECK(info.type == LNV_FILE_TYPE_FOLDER && (info.attributes & LNV_FILE_ATTR_HIDDEN) != 0u);
    }
    /* Names that a new file may not have. The last name counts: the folder can be there already. */
    for (i = 0u; i < 7u; ++i) LNV_CHECK_EQ_INT(lnv_os_new_path_(files_in(&f, odd[i]), os), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_os_new_path_("NUL", os), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_os_new_path_("NUL/", os), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_os_new_path_("...", os), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_os_path_("C:/a\xFF", os), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_os_new_path_("NUL/a", os));
    LNV_CHECK_OK(lnv_os_new_path_(odd[7], os));
    LNV_CHECK_OK(lnv_os_new_path_(" a", os));
    LNV_CHECK_OK(lnv_os_new_path_("C:/", os));
    LNV_CHECK(wcscmp(os, L"\\\\?\\C:\\") == 0);
    LNV_CHECK_OK(lnv_os_new_path_("//server/share/x/../y", os));
    LNV_CHECK(wcscmp(os, L"\\\\?\\UNC\\server\\share\\y") == 0);
    LNV_CHECK_OK(lnv_os_path_("\\\\?\\UNC\\server\\share", os));
    LNV_CHECK(wcscmp(os, L"\\\\?\\UNC\\server\\share") == 0);
#else
    for (i = 0u; i < LNV_ARRAY_COUNT(odd); ++i) LNV_CHECK_OK(lnv_os_new_path_(odd[i], os));
    LNV_CHECK_OK(lnv_os_path_("///", os));
    LNV_CHECK(strcmp(os, "/") == 0);
    LNV_CHECK_OK(lnv_os_path_("a//", os));
    LNV_CHECK(strcmp(os, "a") == 0);
#endif
    files_folder_end(&f);
}

#if defined(_WIN32)
/* The text is too long to get the prefix. */
static void tf_not_prefixed(const LnvAllocator *alloc, const char *text)
{
    static LnvOsPath_ p;
    const size_t len = strlen(text);
    LNV_CHECK_OK(lnv_os_path_system_(alloc, text, false, &p));
    LNV_CHECK(wcsncmp(p.text, L"\\\\?\\", 4u) != 0 && p.len >= len && p.text[p.len] == 0 && p.text[p.len - 1u] == (wchar_t)text[len - 1u]);
    lnv_os_path_free_(&p);
    LNV_CHECK_EQ_INT(lnv_os_path_system_(alloc, text, true, &p), LNV_ERR_LIMIT_EXCEEDED);
    lnv_os_path_free_(&p);
}

/* The stable functions must open what Windows itself finds for the text, however long it is. */
static void test_system_paths(void)
{
    static const char *const texts[] = {"a.txt", "a.txt.", "a.txt ", "a.txt. .", "d/../a.txt", "d./a.txt", "d/./a.txt", "d//a.txt", "d\\a.txt", "none", "d/none",
                                        "d/", "d/a.txt:s", "d/NUL", "d/nul.txt", "x*", "d/..", ".../a.txt", "a.txt/x", "../d/a.txt"};
    static const char *const others[] = {"NUL", "//./NUL", "C:/Windows/win.ini", "C:/Windows/../Windows/win.ini", "C:/../../Windows/win.ini", "/Windows", "C:",
                                         "//?/C:/Windows/win.ini", "\\\\?\\C:\\Windows\\win.ini", "\\\\?\\C:\\Windows\\..\\Windows\\win.ini", ""};
    static LnvOsPath_ plain, full;
    static char text[33000 * 2];
    LnvTrackingAllocator tr;
    FilesFolder f;
    LnvResult with_separator;
    size_t i, n;
    LNV_REQUIRE(files_folder_begin(&f, "system"));
    lnv_tracking_allocator_init(&tr, lnv_default_allocator());
    LNV_CHECK(files_write(files_in(&f, "a.txt"), "1", 1u) && files_make_dir(files_in(&f, "d")) && files_write(files_in(&f, "d/a.txt"), "2", 1u) &&
              files_write(files_in(&f, "d/a.txt:s"), "3", 1u));
    for (i = 0u; i < LNV_ARRAY_COUNT(texts) + LNV_ARRAY_COUNT(others); ++i) {
        const char *path = i < LNV_ARRAY_COUNT(texts) ? files_in(&f, texts[i]) : others[i - LNV_ARRAY_COUNT(texts)];
        BY_HANDLE_FILE_INFORMATION a, b;
        wchar_t wide[600];
        HANDLE ha, hb;
        LnvResult r;
        memset(&a, 0, sizeof(a));
        memset(&b, 0, sizeof(b));
        (void)MultiByteToWideChar(CP_UTF8, 0, path, -1, wide, 600);
        LNV_CHECK_OK(lnv_os_path_system_(&tr.iface, path, false, &plain));
        LNV_CHECK(wcscmp(wide, plain.text) == 0 && plain.len == wcslen(wide));      /* short: not touched */
        r = lnv_os_path_system_(&tr.iface, path, true, &full);
        ha = CreateFileW(wide, 0u, 7u, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
        hb = r == LNV_OK ? CreateFileW(full.text, 0u, 7u, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL) : INVALID_HANDLE_VALUE;
        if (ha != INVALID_HANDLE_VALUE) (void)GetFileInformationByHandle(ha, &a);
        if (hb != INVALID_HANDLE_VALUE) (void)GetFileInformationByHandle(hb, &b);
        if ((ha == INVALID_HANDLE_VALUE) != (hb == INVALID_HANDLE_VALUE) || a.nFileIndexLow != b.nFileIndexLow || a.nFileIndexHigh != b.nFileIndexHigh) {
            lnv_test_failf(__FILE__, __LINE__, "'%s' and '%ls' are not the same", path, full.text);
        }
        if (ha != INVALID_HANDLE_VALUE) (void)CloseHandle(ha);
        if (hb != INVALID_HANDLE_VALUE) (void)CloseHandle(hb);
        lnv_os_path_free_(&plain);
        lnv_os_path_free_(&full);
    }
    /* Whether "a.txt/" is the file depends on the version of Windows; a long path must not change the answer. */
    with_separator = tf_read(lnv_native_file_system(), files_in(&f, "a.txt/"), "1");
    /* Exactly at the limit: Windows takes 259 characters, and counts those of the text too, even if ".." makes it shorter. */
    for (n = 255u; n <= 264u; ++n) {
        const size_t begin = strlen(f.path) + 1u;
        LNV_CHECK(n > begin);
        (void)snprintf(text, sizeof(text), "%s/", f.path);
        memset(text + begin, 'n', n - begin);
        text[n] = '\0';
        LNV_CHECK(files_write(text, "long", 4u));
        LNV_CHECK_OK(tf_read(lnv_native_file_system(), text, "long"));
        LNV_CHECK_OK(lnv_os_path_system_(&tr.iface, text, false, &plain));
        LNV_CHECK_EQ_INT(wcsncmp(plain.text, L"\\\\?\\", 4u) == 0, n >= 260u);
        LNV_CHECK_EQ_U64(tf_stat(text, 0u, LNV_OK).byte_size, 4u);
        memcpy(text + n, "/", 2u);
        LNV_CHECK_EQ_INT(tf_read(lnv_native_file_system(), text, "long"), with_separator);
        text[n] = '\0';
        memmove(text + begin + 5u, text + begin, n - begin + 1u);
        memcpy(text + begin, "d/../", 5u);
        LNV_CHECK_OK(tf_read(lnv_native_file_system(), text, "long"));
        LNV_CHECK_OK(lnv_os_path_system_(&tr.iface, text, false, &plain));
        LNV_CHECK_EQ_INT(wcsncmp(plain.text, L"\\\\?\\", 4u) == 0, n + 5u >= 260u);
        /* "//?/C:/..." is a path like any other; Windows shortens it first. */
        (void)snprintf(text, sizeof(text), "//?/%s/", f.path);
        memset(text + begin + 4u, 'n', n - begin);
        text[n + 4u] = '\0';
        LNV_CHECK_OK(tf_read(lnv_native_file_system(), text, "long"));
        /* The prefix of the kernel itself: Windows takes it like "\\?\", at any length. */
        for (i = 0u; i < n + 4u; ++i) text[i] = text[i] == '/' ? '\\' : text[i];
        text[1] = '?';
        LNV_CHECK_OK(tf_read(lnv_native_file_system(), text, "long"));
        text[begin + 3u] = '/';
        LNV_CHECK_OK(tf_read(lnv_native_file_system(), text, "long"));
    }
    /* With the prefix '/' would separate nothing; it cannot be a part of a name, so it separates here. */
    (void)snprintf(text, sizeof(text), "\\\\?\\%s/d/a.txt", f.path);
    LNV_CHECK_OK(tf_read(lnv_native_file_system(), text, "2"));

    /* Longer than what gets the prefix: the system is asked for the text itself, as before there was a prefix. A program with
     * "longPathAware" in its manifest can open that. */
    (void)snprintf(text, sizeof(text), "C:\\");
    memset(text + 3, 'n', LNV_OS_PATH_CHARS_);
    text[3u + LNV_OS_PATH_CHARS_] = '\0';
    tf_not_prefixed(&tr.iface, text);
    text[LNV_OS_PATH_CHARS_ - 4u] = '\0';       /* fits, but not with the prefix */
    tf_not_prefixed(&tr.iface, text);
    LNV_CHECK_EQ_INT(tf_read(lnv_native_file_system(), text, ""), LNV_ERR_NOT_FOUND);
    for (i = 0u; i < 3000u; ++i) memcpy(text + 3u + 2u * i, "./", 2u);      /* a short path, but GetFullPathNameW looks at the text first */
    memcpy(text + 6003u, "Windows", 8u);
    tf_not_prefixed(&tr.iface, text);
    memset(text + 3, 'n', LNV_OS_PATH_CHARS_);
    text[LNV_OS_PATH_CHARS_ - 5u] = '\0';
    LNV_CHECK_OK(lnv_os_path_system_(&tr.iface, text, false, &plain));
    LNV_CHECK_EQ_U64(plain.len, LNV_OS_PATH_CHARS_ - 1u);
    lnv_os_path_free_(&plain);
    memcpy(text, "\\\\?\\C:\\", 7u);
    for (i = 0u; i < 6u; ++i) {
        n = i < 3u ? LNV_OS_PATH_CHARS_ - 1u + i : 32765u + i - 3u;
        memset(text + 7, 'n', n - 7u);
        text[n] = '\0';
        LNV_CHECK_EQ_INT(lnv_os_path_system_(&tr.iface, text, false, &plain), n < 32767u ? LNV_OK : LNV_ERR_LIMIT_EXCEEDED);
        if (n < 32767u) LNV_CHECK(plain.len == n && plain.text[n] == 0 && plain.text[n - 1u] == L'n' && (plain.bytes != 0u) == (n >= LNV_OS_PATH_CHARS_));
        lnv_os_path_free_(&plain);
    }
    lnv_tracking_allocator_fail_after(&tr, 0);
    text[20000] = '\0';
    LNV_CHECK_EQ_INT(lnv_os_path_system_(&tr.iface, text, false, &plain), LNV_ERR_OUT_OF_MEMORY);
    lnv_os_path_free_(&plain);
    LNV_CHECK_EQ_INT(lnv_os_path_system_(&tr.iface, "a\xFF", false, &plain), LNV_ERR_INVALID_ARGUMENT);
    memset(text, 'n', 32767u);                  /* refused before anything is allocated */
    text[32767] = '\0';
    LNV_CHECK_EQ_INT(lnv_os_path_system_(&tr.iface, text, false, &plain), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_INT(lnv_os_path_system_(&tr.iface, "", true, &plain), LNV_ERR_INVALID_ARGUMENT);
    /* Fits, but not behind the current folder. */
    text[LNV_OS_PATH_CHARS_ - 1u] = '\0';
    tf_not_prefixed(&tr.iface, text);
    text[MAX_PATH - 2] = '\0';
    LNV_CHECK_OK(lnv_os_path_system_(&tr.iface, text, false, &plain));
    LNV_CHECK(wcsncmp(plain.text, L"\\\\?\\", 4u) == 0 && plain.len > MAX_PATH && plain.text[plain.len] == 0);
    /* What counts is the length together with the current folder: 259 characters are the most without the prefix. */
    {
        const DWORD here = GetCurrentDirectoryW(0u, NULL) - 1u;        /* without the zero; a root ends with '\\', but that is not where tests run */
        LNV_REQUIRE(here > 3u && here < 250u);
        for (n = 255u; n <= 265u; ++n) {
            memset(text, 'n', n - here - 1u);
            text[n - here - 1u] = '\0';
            LNV_CHECK_OK(lnv_os_path_system_(&tr.iface, text, false, &plain));
            LNV_CHECK_EQ_INT(wcsncmp(plain.text, L"\\\\?\\", 4u) == 0, n >= 260u);
            LNV_CHECK_EQ_U64(plain.len, n >= 260u ? n + 4u : n - here - 1u);
        }
    }
    {
        static const struct { const char *path; const wchar_t *full; } always[] = {
            {"//server/share/a/", L"\\\\?\\UNC\\server\\share\\a"}, {"C:/a//", L"\\\\?\\C:\\a"}, {"C:/", L"\\\\?\\C:\\"}, {"//?/C:/a", L"\\\\?\\C:\\a"},
            {"//./pipe/a", L"\\\\.\\pipe\\a"}, {"C:/a/../b.", L"\\\\?\\C:\\b"},
            /* Without the '\' at the end this would be the volume, not the folder in it. */
            {"//?/Volume{0a1b2c3d-0000-0000-0000-100000000000}/", L"\\\\?\\Volume{0a1b2c3d-0000-0000-0000-100000000000}\\"},
            {"//?/Volume{0a1b2c3d-0000-0000-0000-100000000000}/a/", L"\\\\?\\Volume{0a1b2c3d-0000-0000-0000-100000000000}\\a"}};
        for (i = 0u; i < LNV_ARRAY_COUNT(always); ++i) {
            LNV_CHECK_OK(lnv_os_path_system_(&tr.iface, always[i].path, true, &full));
            if (wcscmp(full.text, always[i].full) != 0 || full.len != wcslen(always[i].full)) lnv_test_failf(__FILE__, __LINE__, "'%s': '%ls'", always[i].path, full.text);
        }
    }
    LNV_CHECK_EQ_U64(lnv_tracking_allocator_report(&tr, NULL, NULL), 0u);
    lnv_tracking_allocator_destroy(&tr);
    files_folder_end(&f);
}
#endif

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
#if defined(_WIN32)
    /* The limit is for both together. */
    {
        static char text[LNV_FS_MAX_PATH_BYTES + 2u];
        static wchar_t here[LNV_FS_MAX_PATH_BYTES], inner[LNV_OS_PATH_CHARS_];
        const DWORD units = GetCurrentDirectoryW(LNV_FS_MAX_PATH_BYTES, here);
        const int bytes = WideCharToMultiByte(CP_UTF8, 0u, here, -1, NULL, 0, NULL, NULL) - 1;
        const size_t len = LNV_FS_MAX_PATH_BYTES - (size_t)bytes - 1u;
        size_t i;
        LNV_REQUIRE(units > 3u && bytes > 3 && len > 1000u);
        for (i = 0u; i <= len; ++i) text[i] = i % 100u == 99u && i + 1u < len ? '/' : 'n';
        text[len] = '\0';
        (void)tf_stat(text, 0u, LNV_ERR_NOT_FOUND);
        text[len] = 'n';
        text[len + 1u] = '\0';
        (void)tf_stat(text, 0u, LNV_ERR_LIMIT_EXCEEDED);

        /* A current folder whose name cannot be said in UTF-8. */
        _snwprintf_s(inner, LNV_ARRAY_COUNT(inner), _TRUNCATE, L"%ls\\lnv_here_%lu_\xD800", here, (unsigned long)GetCurrentProcessId());
        LNV_REQUIRE(CreateDirectoryW(inner, NULL));
        LNV_CHECK(SetCurrentDirectoryW(inner));
        LNV_CHECK_EQ_INT(lnv_os_path_("a", inner), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_U64(tf_stat("C:/", 0u, LNV_OK).type, LNV_FILE_TYPE_FOLDER);
        LNV_CHECK(SetCurrentDirectoryW(here));
        _snwprintf_s(inner, LNV_ARRAY_COUNT(inner), _TRUNCATE, L"%ls\\lnv_here_%lu_\xD800", here, (unsigned long)GetCurrentProcessId());
        LNV_CHECK(RemoveDirectoryW(inner));
    }
#endif
}

/* The table of RFC-0039 section 9.1. */
static void test_results(void)
{
    static const struct { uint32_t error; LnvResult result; } table[] = {
#if defined(_WIN32)
        {2u, LNV_ERR_NOT_FOUND}, {3u, LNV_ERR_NOT_FOUND}, {53u, LNV_ERR_NOT_FOUND}, {67u, LNV_ERR_NOT_FOUND}, {1921u, LNV_ERR_NOT_FOUND},
        {5u, LNV_ERR_ACCESS_DENIED}, {19u, LNV_ERR_ACCESS_DENIED},
        {32u, LNV_ERR_BUSY}, {33u, LNV_ERR_BUSY}, {303u, LNV_ERR_BUSY}, {1224u, LNV_ERR_BUSY},
        {80u, LNV_ERR_ALREADY_EXISTS}, {183u, LNV_ERR_ALREADY_EXISTS}, {145u, LNV_ERR_PRECONDITION}, {267u, LNV_ERR_PRECONDITION},
        {1u, LNV_ERR_UNSUPPORTED}, {17u, LNV_ERR_UNSUPPORTED}, {50u, LNV_ERR_UNSUPPORTED},
        {39u, LNV_ERR_NO_SPACE}, {112u, LNV_ERR_NO_SPACE}, {223u, LNV_ERR_NO_SPACE}, {1295u, LNV_ERR_NO_SPACE},
        {87u, LNV_ERR_INVALID_ARGUMENT}, {123u, LNV_ERR_INVALID_ARGUMENT}, {4u, LNV_ERR_LIMIT_EXCEEDED}, {206u, LNV_ERR_LIMIT_EXCEEDED},
        {8u, LNV_ERR_OUT_OF_MEMORY}, {14u, LNV_ERR_OUT_OF_MEMORY}, {1235u, LNV_ERR_CANCELLED}, {0u, LNV_ERR_IO}, {21u, LNV_ERR_IO}, {1117u, LNV_ERR_IO}
#else
        {ENOENT, LNV_ERR_NOT_FOUND}, {ENOTDIR, LNV_ERR_NOT_FOUND}, {ELOOP, LNV_ERR_NOT_FOUND},
        {EACCES, LNV_ERR_ACCESS_DENIED}, {EPERM, LNV_ERR_ACCESS_DENIED}, {EROFS, LNV_ERR_ACCESS_DENIED}, {EBUSY, LNV_ERR_BUSY}, {ETXTBSY, LNV_ERR_BUSY},
        {EEXIST, LNV_ERR_ALREADY_EXISTS}, {EISDIR, LNV_ERR_PRECONDITION}, {ENOTEMPTY, LNV_ERR_PRECONDITION},
        {EXDEV, LNV_ERR_UNSUPPORTED}, {ENOTSUP, LNV_ERR_UNSUPPORTED}, {EOPNOTSUPP, LNV_ERR_UNSUPPORTED},
        {ENOSPC, LNV_ERR_NO_SPACE}, {EDQUOT, LNV_ERR_NO_SPACE}, {EFBIG, LNV_ERR_NO_SPACE}, {EINVAL, LNV_ERR_INVALID_ARGUMENT}, {EILSEQ, LNV_ERR_INVALID_ARGUMENT},
        {ENAMETOOLONG, LNV_ERR_LIMIT_EXCEEDED}, {EMFILE, LNV_ERR_LIMIT_EXCEEDED}, {ENFILE, LNV_ERR_LIMIT_EXCEEDED}, {ENOMEM, LNV_ERR_OUT_OF_MEMORY},
        {0, LNV_ERR_IO}, {EIO, LNV_ERR_IO}
#endif
    };
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(table); ++i) {
        const LnvResult r = lnv_os_result_(table[i].error);
        if (r != table[i].result) lnv_test_failf(__FILE__, __LINE__, "%u: %s, not %s", (unsigned)table[i].error, lnv_result_name(r), lnv_result_name(table[i].result));
    }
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
    char path[700], name[260] = {0};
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
    /* A junction whose folder is a file now. */
    LNV_CHECK(files_junction(files_in(&f, "a"), files_in(&f, "j")));
    LNV_CHECK_EQ_U64(tf_stat(files_in(&f, "j"), 0u, LNV_OK).type, LNV_FILE_TYPE_LINK);
    (void)tf_stat(files_in(&f, "j"), T_FOLLOW, LNV_ERR_NOT_FOUND);
    (void)tf_stat(files_in(&f, "j/x"), 0u, LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(lnv_dir_open(NULL, files_in(&f, "j"), 0u, &dir), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_dir_open(NULL, files_in(&f, "j"), T_FOLLOW, &dir), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_dir_open(NULL, files_in(&f, "j/x"), T_FOLLOW, &dir), LNV_ERR_NOT_FOUND);
    LNV_CHECK(files_remove(files_in(&f, "j")));
    /* What was learned about a link is not said about the folder behind it. */
    LNV_CHECK(files_junction(files_in(&f, "d"), files_in(&f, "j")) && files_set_hidden(files_in(&f, "j")));
    LNV_CHECK_EQ_U64(tf_stat(files_in(&f, "j"), 0u, LNV_OK).attributes, LNV_FILE_ATTR_HAS_ID | LNV_FILE_ATTR_HIDDEN);
    LNV_CHECK_EQ_U64(tf_stat(files_in(&f, "j"), T_FOLLOW, LNV_OK).attributes, LNV_FILE_ATTR_HAS_ID);
    LNV_CHECK(files_remove(files_in(&f, "j")));
    /* Listing gets in nobody's way, and nobody who allows others to work gets in its way. */
    held = files_use(files_in(&f, "d"));
    LNV_CHECK(held != NULL);
    LNV_CHECK_OK(lnv_dir_open(NULL, files_in(&f, "d"), 0u, &dir));
    files_release(held);
    held = files_use(files_in(&f, "d"));
    LNV_CHECK(held != NULL);
    files_release(held);
    lnv_dir_close(dir);
    held = files_hold(files_in(&f, "d"));
    LNV_CHECK_EQ_U64(tf_stat(files_in(&f, "d"), 0u, LNV_OK).type, LNV_FILE_TYPE_FOLDER);
    LNV_CHECK_EQ_INT(lnv_dir_open(NULL, files_in(&f, "d"), 0u, &dir), LNV_ERR_BUSY);
    LNV_CHECK(dir == NULL);
    files_release(held);

    /* Files in the cloud are marked like this. Nobody here handles the mark, so opening them through it fails. */
    LNV_CHECK(files_write(files_in(&f, "d/in"), "1", 1u) && files_make_dir(files_in(&f, "marked")));
    if (files_mark(files_in(&f, "a"), true) && files_mark(files_in(&f, "marked"), true)) {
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
    if (files_can_make_pipe(f.path)) {
        LNV_CHECK(files_make_pipe(files_in(&f, "pipe")));
        LNV_CHECK_EQ_U64(tf_stat(files_in(&f, "pipe"), 0u, LNV_OK).type, LNV_FILE_TYPE_OTHER);
        LNV_CHECK_EQ_INT(lnv_dir_open(NULL, files_in(&f, "pipe"), 0u, &dir), LNV_ERR_PRECONDITION);    /* and does not wait */
        LNV_CHECK_OK(lnv_dir_open(NULL, f.path, 0u, &dir));
        LNV_CHECK_OK(lnv_dir_next(dir, &e));
        LNV_CHECK(e.name != NULL && e.type == LNV_FILE_TYPE_OTHER);
        LNV_CHECK_OK(lnv_dir_entry_info(dir, &info));
        LNV_CHECK(info.type == LNV_FILE_TYPE_OTHER && info.byte_size == 0u);
        lnv_dir_close(dir);
        dir = NULL;
    }
    LNV_CHECK_EQ_U64(tf_stat("/dev/null", 0u, LNV_OK).type, LNV_FILE_TYPE_OTHER);
    LNV_CHECK(files_make_dir(files_in(&f, "closed")) && files_set_mode(files_in(&f, "closed"), 0u));
    if (!files_is_root()) LNV_CHECK_EQ_INT(lnv_dir_open(NULL, files_in(&f, "closed"), 0u, &dir), LNV_ERR_ACCESS_DENIED);
    if (!files_is_root()) (void)tf_stat(files_in(&f, "closed/a"), 0u, LNV_ERR_ACCESS_DENIED);
    LNV_CHECK_EQ_U64(tf_stat(files_in(&f, "closed"), 0u, LNV_OK).attributes, LNV_FILE_ATTR_HAS_ID | LNV_FILE_ATTR_READ_ONLY);
    LNV_CHECK(files_set_mode(files_in(&f, "closed"), 0575u));       /* others may write, so it is not read-only */
    LNV_CHECK_EQ_U64(tf_stat(files_in(&f, "closed"), 0u, LNV_OK).attributes, LNV_FILE_ATTR_HAS_ID);
    LNV_CHECK(files_set_mode(files_in(&f, "closed"), 0700u));
    files_folder_end(&f);
}
#endif

/* ==== System calls that fail ========================================================= */

typedef enum TfWay { TF_STAT, TF_STAT_ONLY_LINK, TF_STAT_LINK, TF_LIST, TF_LIST_LINK, TF_OPEN_FILE, TF_LIST_MARKED, TF_WAYS } TfWay;

/* Does something with the folder that test_faults makes. Adds up what it learns; ids are not in the sum. */
static LnvResult tf_do(const FilesFolder *f, TfWay way, const LnvAllocator *allocator, uint64_t *sum, unsigned *ids)
{
    static const char *const names[TF_WAYS] = {"a", "link", "link", "", "link", "a", "marked"};
    const char *path = names[way][0] != '\0' ? files_in(f, names[way]) : f->path;
    LnvFileInfo info = lnv_file_info_default();
    LnvDir *dir = NULL;
    LnvDirEntry e;
    LnvResult r;
    *sum = 0u;
    *ids = 0u;
    if (way <= TF_STAT_LINK) {
        r = faulty_fs_stat(path, way == TF_STAT_LINK ? T_FOLLOW : 0u, &info);
        if (r == LNV_OK) *sum = info.type * 1000u + info.byte_size;
        if ((info.attributes & LNV_FILE_ATTR_HAS_ID) != 0u) ++*ids;
        LNV_CHECK_EQ_INT(info.id.volume != 0u, (info.attributes & LNV_FILE_ATTR_HAS_ID) != 0u);
        return r;
    }
    r = faulty_dir_open(allocator, path, way == TF_LIST_LINK ? T_FOLLOW : 0u, &dir);
    if (r != LNV_OK) {
        LNV_CHECK(dir == NULL);
        return r;
    }
    for (;;) {
        r = faulty_dir_next(dir, &e);
        if (r != LNV_OK) LNV_CHECK(e.name == NULL);
        if (r != LNV_OK || e.name == NULL) break;
        r = faulty_dir_entry_info(dir, &info);
        if (r != LNV_OK) break;
        LNV_CHECK(info.type == e.type || (e.type == 0u && strcmp(files_faults.failed, "fstatat") == 0));
        if ((info.attributes & LNV_FILE_ATTR_HAS_ID) != 0u) ++*ids;
        LNV_CHECK_EQ_INT(info.id.volume != 0u, (info.attributes & LNV_FILE_ATTR_HAS_ID) != 0u);
        *sum += 1000000u + info.type * 1000u + info.byte_size + (uint64_t)(unsigned char)e.name[0] * 10000u;
    }
    if (r != LNV_OK) {
        LNV_CHECK_EQ_INT(faulty_dir_next(dir, NULL), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(faulty_dir_next(dir, &e), LNV_OK);         /* one can go on after an error */
    } else {
        const int calls = files_faults.calls;
        LNV_CHECK_EQ_INT(faulty_dir_next(dir, &e), LNV_OK);
        LNV_CHECK(e.name == NULL && files_faults.calls == calls);   /* the end stays the end, and the disk is left alone */
        LNV_CHECK_EQ_INT(faulty_dir_entry_info(dir, &info), LNV_ERR_PRECONDITION);
    }
    LNV_CHECK_EQ_U64(faulty_dir_skipped(dir), 0u);
    faulty_dir_close(dir);
    return r;
}

#if defined(_WIN32)
/* When "marked" is opened a second time, it is another folder. */
static const FilesFolder *tf_swap_in;
static int tf_swapped, tf_swap_opens;

static void tf_swap(int call, const char *name)
{
    if (call == 1) tf_swap_opens = 0;
    if (strcmp(name, "CreateFileW") != 0 || ++tf_swap_opens != 2) return;
    if (files_rename(files_in(tf_swap_in, "marked"), files_in(tf_swap_in, "first")) &&
        files_rename(files_in(tf_swap_in, "other"), files_in(tf_swap_in, "marked"))) ++tf_swapped;
}
#else
static void tf_first_is_gone(int call, const char *name)
{
    if (files_faults.fail_at != 0 || strcmp(name, "fstatat") != 0) return;
    files_faults.fail_at = call;
    files_faults.error = ENOENT;
}
#endif

/* Lets each system call fail with each of these: nothing stays open, and the error comes out, or the call did not matter. */
static void test_faults(void)
{
#if defined(_WIN32)
    static const uint32_t errors[] = {ERROR_ACCESS_DENIED, ERROR_SHARING_VIOLATION, ERROR_NOT_ENOUGH_MEMORY, ERROR_INVALID_PARAMETER, ERROR_NO_SYSTEM_RESOURCES};
#else
    static const uint32_t errors[] = {EACCES, EIO, ENOMEM, EMFILE, EINTR};
#endif
    FilesFolder f;
    unsigned mode;
    int way;
    LNV_REQUIRE(files_folder_begin(&f, "faults"));
    LNV_CHECK(files_write(files_in(&f, "a"), "12345", 5u) && files_make_dir(files_in(&f, "d")) && files_make_dir(files_in(&f, "marked")));
    LNV_CHECK(files_write(files_in(&f, "d/x"), "1", 1u) && files_write(files_in(&f, "d/y"), "22", 2u) && files_write(files_in(&f, "marked/m"), "333", 3u));
    LNV_CHECK(files_junction(files_in(&f, "d"), files_in(&f, "link")));
#if defined(_WIN32)
    LNV_CHECK(files_mark(files_in(&f, "marked"), true));
#endif
    for (mode = 0u; mode < 2u; ++mode) {
        for (way = 0; way < TF_WAYS; ++way) {
            const LnvResult plain = way == TF_OPEN_FILE ? LNV_ERR_PRECONDITION : LNV_OK;
            uint64_t sum = 0u, other;
            unsigned ids = 0u, other_ids;
            int calls, at;
            size_t k;
            files_faults_reset(0, 0u);
            files_faults.no_types = files_faults.no_ids = mode != 0u;
            files_faults.marks_work = true;
            LNV_CHECK_EQ_INT(tf_do(&f, (TfWay)way, NULL, &sum, &ids), plain);
            LNV_CHECK_EQ_INT(files_faults.open, 0);
            LNV_CHECK(way == TF_OPEN_FILE || sum != 0u);
#if defined(_WIN32)
            LNV_CHECK(way == TF_OPEN_FILE || (ids != 0u) == (mode == 0u || way <= TF_STAT_LINK));
#endif
            calls = files_faults.calls;
            for (at = 1; at <= calls; ++at) {
                for (k = 0u; k < LNV_ARRAY_COUNT(errors); ++k) {
                    LnvResult r;
                    bool ok;
                    files_faults_reset(at, errors[k]);
                    files_faults.no_types = files_faults.no_ids = mode != 0u;
                    files_faults.marks_work = true;
                    r = tf_do(&f, (TfWay)way, NULL, &other, &other_ids);
                    ok = files_faults.failed != NULL && files_faults.open == 0;
                    if (r == plain) ok = ok && other == sum && other_ids <= ids;
                    else ok = ok && r == lnv_os_result_(errors[k]);
#if defined(_WIN32)
                    if (errors[k] == ERROR_SHARING_VIOLATION && way == TF_STAT_LINK && r == LNV_ERR_ACCESS_DENIED) ok = files_faults.open == 0;
                    if (way <= TF_STAT_LINK && files_faults.failed != NULL && strcmp(files_faults.failed, "CreateFileW") == 0) ok = ok && r != LNV_ERR_BUSY;
                    if (at == 1 && way == TF_OPEN_FILE && (errors[k] == ERROR_SHARING_VIOLATION || errors[k] == ERROR_ACCESS_DENIED)) ok = ok && r == plain;
                    /* The last call reads on after the first part: the other way to read could not go on from there. */
                    if (at == calls && (way == TF_LIST || way == TF_LIST_LINK || way == TF_LIST_MARKED)) ok = ok && r != plain;
#else
                    if (errors[k] == EINTR && strcmp(files_faults.failed, "fdopendir") != 0) ok = ok && r == plain && other_ids == ids;
                    else if (way == TF_OPEN_FILE && strcmp(files_faults.failed, "lstat") == 0) ok = files_faults.open == 0 && r == LNV_ERR_NOT_FOUND;
#endif
                    if (!ok) {
                        lnv_test_failf(__FILE__, __LINE__, "way %d, mode %u: call %d (%s) failed with %u: %s, %d open, sum %llu not %llu", way, mode, at,
                                       files_faults.failed != NULL ? files_faults.failed : "-", (unsigned)errors[k], lnv_result_name(r),
                                       files_faults.open, (unsigned long long)other, (unsigned long long)sum);
                    }
                }
            }
        }
    }
#if defined(_WIN32)
    /* pagefile.sys: only the folder knows about it. */
    {
        LnvFileInfo info = lnv_file_info_default();
        files_faults_reset(1, ERROR_SHARING_VIOLATION);
        LNV_CHECK_OK(faulty_fs_stat(files_in(&f, "a"), 0u, &info));
        LNV_CHECK(info.byte_size == 5u && info.type == LNV_FILE_TYPE_FILE && info.attributes == 0u && info.modified_ns > T_2026 / 2);
        files_faults_reset(1, ERROR_ACCESS_DENIED);         /* a file of somebody else */
        LNV_CHECK_OK(faulty_fs_stat(files_in(&f, "a"), 0u, &info));
        LNV_CHECK(info.byte_size == 5u && info.type == LNV_FILE_TYPE_FILE && info.attributes == 0u && info.modified_ns > T_2026 / 2);
        LNV_CHECK_EQ_INT(files_faults.open, 0);
        files_faults_reset(1, ERROR_ACCESS_DENIED);
        LNV_CHECK_EQ_INT(faulty_fs_stat(files_in(&f, "?"), 0u, &info), LNV_ERR_ACCESS_DENIED);     /* not: the first name that fits */
        files_faults_reset(1, ERROR_SHARING_VIOLATION);
        LNV_CHECK_OK(faulty_fs_stat(files_in(&f, "link"), 0u, &info));
        LNV_CHECK_EQ_U64(info.type, LNV_FILE_TYPE_LINK);
        files_faults_reset(1, ERROR_SHARING_VIOLATION);
        files_faults.then_fail_at = 2;
        files_faults.then_error = ERROR_ACCESS_DENIED;
        LNV_CHECK_EQ_INT(faulty_fs_stat(files_in(&f, "a"), 0u, &info), LNV_ERR_ACCESS_DENIED);
        LNV_CHECK_EQ_INT(files_faults.open, 0);
        /* A file that nobody here may open is still no folder. */
        for (mode = 0u; mode < 2u; ++mode) {
            LnvDir *dir = NULL;
            files_faults_reset(1, ERROR_ACCESS_DENIED);
            files_faults.then_fail_at = 2;
            files_faults.then_error = ERROR_ACCESS_DENIED;
            LNV_CHECK_EQ_INT(faulty_dir_open(NULL, files_in(&f, "a"), mode == 0u ? 0u : T_FOLLOW, &dir), LNV_ERR_PRECONDITION);
            files_faults_reset(1, ERROR_ACCESS_DENIED);
            files_faults.then_fail_at = 2;
            files_faults.then_error = ERROR_ACCESS_DENIED;
            LNV_CHECK_EQ_INT(faulty_dir_open(NULL, files_in(&f, "d"), mode == 0u ? 0u : T_FOLLOW, &dir), LNV_ERR_ACCESS_DENIED);
            LNV_CHECK(dir == NULL && files_faults.open == 0);
        }
        LNV_CHECK(files_write(files_in(&f, "large"), "", 0u));
        if (files_set_size(files_in(&f, "large"), 5000000001ll)) {
            files_faults_reset(1, ERROR_SHARING_VIOLATION);
            LNV_CHECK_OK(faulty_fs_stat(files_in(&f, "large"), 0u, &info));
            LNV_CHECK_EQ_U64(info.byte_size, 5000000001u);
        }
        LNV_CHECK(files_remove(files_in(&f, "large")));
    }
    /* File systems that have no ids, or not for this file. */
    {
        static const uint64_t halves[][2] = {{0u, 0u}, {UINT64_MAX, UINT64_MAX}, {7u, 0u}, {0u, 8u}, {7u, 7u}, {UINT64_MAX, 0u}};
        size_t i;
        for (i = 0u; i < LNV_ARRAY_COUNT(halves); ++i) {
            LnvFileInfo info = lnv_file_info_default();
            LnvDir *dir = NULL;
            LnvDirEntry e;
            files_faults_reset(0, 0u);
            files_faults.id = halves[i];
            LNV_CHECK_OK(faulty_fs_stat(files_in(&f, "a"), 0u, &info));
            LNV_CHECK_EQ_INT((info.attributes & LNV_FILE_ATTR_HAS_ID) != 0u, i >= 2u);
            LNV_CHECK(info.id.file[0] == (i >= 2u ? halves[i][0] : 0u) && info.id.file[1] == (i >= 2u ? halves[i][1] : 0u) && (info.id.volume != 0u) == (i >= 2u));
            LNV_CHECK_OK(faulty_dir_open(NULL, files_in(&f, "d"), 0u, &dir));
            LNV_CHECK_OK(faulty_dir_next(dir, &e));
            LNV_CHECK_OK(faulty_dir_entry_info(dir, &info));
            LNV_CHECK_EQ_INT((info.attributes & LNV_FILE_ATTR_HAS_ID) != 0u, i >= 2u);
            LNV_CHECK(info.id.file[1] == (i >= 2u ? halves[i][1] : 0u) && (info.id.volume != 0u) == (i >= 2u));
            faulty_dir_close(dir);
        }
    }
    /* The first part of a folder: the root of an empty volume has none; and both ways to read fail. */
    {
        LnvDir *dir = NULL;
        LnvDirEntry e;
        int i;
        files_faults_reset(0, 0u);
        LNV_CHECK_OK(faulty_dir_open(NULL, files_in(&f, "d"), 0u, &dir));
        files_faults.fail_at = files_faults.calls + 1;
        files_faults.error = ERROR_FILE_NOT_FOUND;
        for (i = 0; i < 2; ++i) {
            LNV_CHECK_OK(faulty_dir_next(dir, &e));
            LNV_CHECK(e.name == NULL);
        }
        faulty_dir_close(dir);
        LNV_CHECK_OK(faulty_dir_open(NULL, files_in(&f, "d"), 0u, &dir));
        files_faults.fail_at = files_faults.calls + 1;
        files_faults.error = ERROR_INVALID_PARAMETER;
        files_faults.then_fail_at = files_faults.calls + 2;
        files_faults.then_error = ERROR_ACCESS_DENIED;
        LNV_CHECK_EQ_INT(faulty_dir_next(dir, &e), LNV_ERR_ACCESS_DENIED);
        faulty_dir_close(dir);
    }
    /* A folder in the cloud is listed the way its driver expects. */
    {
        static const uint64_t none[2] = {0u, 0u};
        LnvDir *dir = NULL;
        LnvDirEntry e;
        files_faults_reset(0, 0u);
        files_faults.marks_work = true;
        LNV_CHECK_OK(faulty_dir_open(NULL, files_in(&f, "marked"), 0u, &dir));
        LNV_CHECK_EQ_INT(files_faults.open, 1);
        LNV_CHECK(files_faults.through != NULL);
        faulty_dir_close(dir);
        /* But not if nobody can say whether it still is the same folder, */
        files_faults_reset(0, 0u);
        files_faults.marks_work = true;
        files_faults.id = none;
        LNV_CHECK_OK(faulty_dir_open(NULL, files_in(&f, "marked"), 0u, &dir));
        LNV_CHECK(files_faults.open == 1 && files_faults.through == NULL);
        faulty_dir_close(dir);
        /* or if it is another one. */
        LNV_CHECK(files_make_dir(files_in(&f, "other")) && files_write(files_in(&f, "other/o"), "", 0u) && files_mark(files_in(&f, "other"), true));
        files_faults_reset(0, 0u);
        files_faults.marks_work = true;
        files_faults.before = tf_swap;
        tf_swap_in = &f;
        tf_swapped = 0;
        LNV_CHECK_OK(faulty_dir_open(NULL, files_in(&f, "marked"), 0u, &dir));
        LNV_CHECK_EQ_INT(tf_swapped, 1);
        LNV_CHECK(files_faults.open == 1 && files_faults.through == NULL);
        LNV_CHECK_OK(faulty_dir_next(dir, &e));
        LNV_CHECK(e.name != NULL && strcmp(e.name, "m") == 0);
        faulty_dir_close(dir);
        files_faults_reset(0, 0u);
    }
    LNV_CHECK(files_mark(files_in(&f, "marked"), false) && files_mark(files_in(&f, "first"), false));
#else
    /* A link that is not to be followed: ENOTDIR on Linux, ELOOP elsewhere. */
    {
        LnvDir *dir = NULL;
        LnvDirEntry e;
        unsigned n = 0u;
        files_faults_reset(1, ELOOP);
        LNV_CHECK_EQ_INT(faulty_dir_open(NULL, files_in(&f, "link"), 0u, &dir), LNV_ERR_PRECONDITION);
        LNV_CHECK(files_symlink("loop", files_in(&f, "loop"), true));
        LNV_CHECK_EQ_INT(faulty_dir_open(NULL, files_in(&f, "loop"), T_FOLLOW, &dir), LNV_ERR_NOT_FOUND);
        LNV_CHECK(files_remove(files_in(&f, "loop")));
        /* Deleted after its name was read, and before anybody asked what it is. */
        files_faults_reset(0, 0u);
        files_faults.no_types = true;
        LNV_CHECK_OK(faulty_dir_open(NULL, files_in(&f, "d"), 0u, &dir));
        files_faults.before = tf_first_is_gone;
        while (faulty_dir_next(dir, &e) == LNV_OK && e.name != NULL) ++n;
        faulty_dir_close(dir);
        LNV_CHECK(n == 1u && files_faults.fail_at != 0 && !files_faults.inherited);
        files_faults_reset(0, 0u);
    }
#endif
    /* No memory. */
    {
        LnvTrackingAllocator none;
        uint64_t sum;
        unsigned ids;
        files_faults_reset(0, 0u);
        lnv_tracking_allocator_init(&none, lnv_default_allocator());
        lnv_tracking_allocator_fail_after(&none, 0);
        LNV_CHECK_EQ_INT(tf_do(&f, TF_LIST, &none.iface, &sum, &ids), LNV_ERR_OUT_OF_MEMORY);
        LNV_CHECK_EQ_INT(files_faults.open, 0);
        lnv_tracking_allocator_destroy(&none);
    }
    files_folder_end(&f);
    LNV_CHECK(!files_exists(f.path));
}

/* ==== Random contents, compared with a list in memory ================================= */

#define TM_NODES 70
#define TM_PATH 2000
#if defined(__APPLE__)
#  define TM_LONGEST 1023u      /* what the system takes; also of a link in the path and what comes behind it together */
#else
#  define TM_LONGEST (TM_PATH - 1u)
#endif

typedef struct TmNode {
    LnvFileType type;           /* 0: free */
    int parent;                 /* -1: the folder of the test */
    char name[256];
    uint32_t bytes;
    int64_t time;
    bool read_only;
    char target[TM_PATH];       /* where a link leads to */
} TmNode;

static TmNode tm_nodes[TM_NODES];
static uint64_t tm_state;

static uint32_t tm_random(uint32_t below)
{
    tm_state = tm_state * 6364136223846793005ull + 1442695040888963407ull;
    return (uint32_t)((tm_state >> 33) % below);
}

static void tm_add(char *path, const char *more)
{
    const size_t n = strlen(path);
    (void)snprintf(path + n, TM_PATH - n, "%s", more);
}

static void tm_path(const FilesFolder *f, int node, char *out)
{
    if (node < 0) {
        out[0] = '\0';
        tm_add(out, f->path);
        return;
    }
    tm_path(f, tm_nodes[node].parent, out);
    tm_add(out, "/");
    tm_add(out, tm_nodes[node].name);
}

/* What is at this path, or -1. */
static int tm_find(const FilesFolder *f, const char *path)
{
    char other[TM_PATH];
    int i;
    for (i = 0; i < TM_NODES; ++i) {
        if (tm_nodes[i].type == 0u) continue;
        tm_path(f, i, other);
        if (strcmp(other, path) == 0) return i;
    }
    return -1;
}

static void tm_separator(char *path)
{
#if defined(_WIN32)
    static const char *const ways[] = {"/", "\\", "//", "/./", "\\.\\", "/", "\\/"};
#else
    static const char *const ways[] = {"/", "/", "//", "/./", "/"};
#endif
    tm_add(path, ways[tm_random((uint32_t)LNV_ARRAY_COUNT(ways))]);
}

/* A path to the node in some spelling: with "x/../", or through a link. */
static void tm_spell(const FilesFolder *f, int node, char *out)
{
    int i, start = (int)tm_random(TM_NODES);
    char path[TM_PATH];
    if (node < 0) {
        tm_path(f, node, out);
        return;
    }
    tm_path(f, tm_nodes[node].parent, path);
    out[0] = '\0';
    for (i = 0; i < TM_NODES && tm_random(3u) == 0u; ++i) {
        const int k = (start + i) % TM_NODES;
        if (tm_nodes[k].type == LNV_FILE_TYPE_LINK && strcmp(tm_nodes[k].target, path) == 0) {
            tm_path(f, k, out);
            break;
        }
    }
    if (out[0] == '\0') tm_spell(f, tm_nodes[node].parent, out);
    if (strlen(out) + 600u > TM_LONGEST) tm_path(f, tm_nodes[node].parent, out);
    tm_separator(out);
    for (i = 0; i < TM_NODES; ++i) {
        const int k = (start + i) % TM_NODES;
        if (tm_nodes[k].type == LNV_FILE_TYPE_FOLDER && tm_nodes[k].parent == tm_nodes[node].parent && tm_random(4u) == 0u) {
            tm_add(out, tm_nodes[k].name);
            tm_separator(out);
            tm_add(out, "..");
            tm_separator(out);
            break;
        }
    }
    tm_add(out, tm_nodes[node].name);
}

static void tm_compare(const TmNode *n, const LnvFileInfo *info, const char *where)
{
    LnvFileAttributes attributes = LNV_FILE_ATTR_HAS_ID;
    bool ok = info->type == n->type && info->byte_size == n->bytes;
    if (n->type == LNV_FILE_TYPE_FILE) ok = ok && info->modified_ns == n->time;
    if (n->read_only) attributes |= LNV_FILE_ATTR_READ_ONLY;
#if !defined(_WIN32)
    if (n->name[0] == '.') attributes |= LNV_FILE_ATTR_HIDDEN;
#endif
    if (!ok || info->attributes != attributes) {
        lnv_test_failf(__FILE__, __LINE__, "'%.300s': type %u not %u, %llu bytes not %u, time %lld not %lld, attributes %u not %u", where, (unsigned)info->type,
                       (unsigned)n->type, (unsigned long long)info->byte_size, (unsigned)n->bytes, (long long)info->modified_ns, (long long)n->time,
                       (unsigned)info->attributes, (unsigned)attributes);
    }
}

static void tm_check_node(const FilesFolder *f, int node)
{
    char path[TM_PATH];
    LnvFileInfo info;
    int target;
    tm_spell(f, node, path);
    if (tm_random(4u) == 0u) tm_add(path, "/");
    info = tf_stat(path, 0u, LNV_OK);
    tm_compare(&tm_nodes[node], &info, path);
    if (tm_nodes[node].type != LNV_FILE_TYPE_LINK) {
        info = tf_stat(path, T_FOLLOW, LNV_OK);
        tm_compare(&tm_nodes[node], &info, path);
        return;
    }
    target = tm_find(f, tm_nodes[node].target);
#if defined(_WIN32)
    if (target >= 0 && tm_nodes[target].type == LNV_FILE_TYPE_FILE) target = -1;    /* a junction leads only to folders */
#endif
    info = tf_stat(path, T_FOLLOW, target >= 0 ? LNV_OK : LNV_ERR_NOT_FOUND);
    if (target >= 0) LNV_CHECK(info.type == tm_nodes[target].type && info.byte_size == tm_nodes[target].bytes);
}

/* Lists a folder, sometimes through a link, and compares every entry. */
static void tm_check_folder(const FilesFolder *f, int node)
{
    char path[TM_PATH], full[TM_PATH];
    LnvDir *dir = NULL;
    LnvDirEntry e;
    LnvFileInfo info = lnv_file_info_default();
    int i, expected = 0, seen = 0;
    tm_spell(f, node, path);
    LNV_CHECK_OK(lnv_dir_open(NULL, path, tm_random(2u) != 0u ? T_FOLLOW : 0u, &dir));
    while (dir != NULL && lnv_dir_next(dir, &e) == LNV_OK && e.name != NULL) {
        tm_path(f, node, full);
        tm_add(full, "/");
        tm_add(full, e.name);
        i = tm_find(f, full);
        if (i < 0) {
            lnv_test_failf(__FILE__, __LINE__, "'%.300s' should not be there", full);
            continue;
        }
        LNV_CHECK_OK(lnv_dir_entry_info(dir, &info));
        LNV_CHECK(e.type == info.type);
        tm_compare(&tm_nodes[i], &info, full);
        ++seen;
    }
    lnv_dir_close(dir);
    for (i = 0; i < TM_NODES; ++i) {
        if (tm_nodes[i].type != 0u && tm_nodes[i].parent == node) ++expected;
    }
    LNV_CHECK_EQ_INT(seen, expected);
}

static int tm_random_node(LnvFileType type)
{
    const int start = (int)tm_random(TM_NODES);
    int i;
    for (i = 0; i < TM_NODES; ++i) {
        const int k = (start + i) % TM_NODES;
        if (tm_nodes[k].type != 0u && (type == 0u || tm_nodes[k].type == type)) return k;
    }
    return -1;
}

static void tm_forget(int node)
{
    int i;
    for (i = 0; i < TM_NODES; ++i) {
        if (tm_nodes[i].type != 0u && tm_nodes[i].parent == node) tm_forget(i);
    }
    memset(&tm_nodes[node], 0, sizeof(tm_nodes[node]));
}

static void tm_make(const FilesFolder *f)
{
    static const char *const names[] = {"a", "b.txt", ".c", "NUL", "d.", "e ", "\xE4\xB8\xAD\xE6\x96\x87", "\xF0\x9F\x8E\xB5 x", "a.b.c", "con.txt", "...", "~"};
    char path[TM_PATH], data[256];
    TmNode *n;
    int i, other;
    for (i = 0; i < TM_NODES && tm_nodes[i].type != 0u; ++i) {}
    if (i == TM_NODES) return;
    n = &tm_nodes[i];
    n->parent = tm_random(3u) == 0u ? -1 : tm_random_node(LNV_FILE_TYPE_FOLDER);
    (void)snprintf(n->name, sizeof(n->name), "%s", names[tm_random((uint32_t)LNV_ARRAY_COUNT(names))]);
    if (tm_random(8u) == 0u) {
        memset(n->name, 'L', 200u);
        n->name[200] = '\0';
    }
    tm_path(f, i, path);
    if (strlen(path) > 700u || tm_find(f, path) >= 0) return;
    switch (tm_random(5u)) {
    case 0:
    case 1:
        LNV_CHECK(files_make_dir(path));
        n->type = LNV_FILE_TYPE_FOLDER;
        break;
    case 2:
#if defined(_WIN32)
        other = tm_random_node(LNV_FILE_TYPE_FOLDER);       /* where junctions can lead to */
#else
        other = tm_random_node(tm_random(2u) != 0u ? LNV_FILE_TYPE_FOLDER : LNV_FILE_TYPE_FILE);
#endif
        if (other < 0 || tm_random(5u) == 0u) (void)snprintf(n->target, sizeof(n->target), "%s/nowhere", f->path);
        else tm_path(f, other, n->target);
        if (files_junction(n->target, path)) n->type = LNV_FILE_TYPE_LINK;
        break;
    default:
        n->bytes = tm_random(200u);
        memset(data, 'x', sizeof(data));
        n->time = T_2026 + (int64_t)tm_random(1000000000u) * 100;
        LNV_CHECK(files_write(path, data, n->bytes) && files_set_time(path, n->time));
        n->type = LNV_FILE_TYPE_FILE;
        break;
    }
}

static void test_random(void)
{
    static const uint64_t seeds[] = {1u, 20261224u, 0xC0FFEEu};
    FilesFolder f;
    char path[TM_PATH], data[256];
    size_t s;
    int step, node;
    memset(data, 'y', sizeof(data));
    for (s = 0u; s < LNV_ARRAY_COUNT(seeds); ++s) {
        LNV_REQUIRE(files_folder_begin(&f, "random"));
        memset(tm_nodes, 0, sizeof(tm_nodes));
        tm_state = seeds[s];
        for (step = 0; step < 500 && !lnv_test_current_failed(); ++step) {
            const uint32_t what = tm_random(20u);
            node = what < 12u ? -1 : tm_random_node(what < 14u ? 0u : LNV_FILE_TYPE_FILE);
            if (what < 12u) {
                tm_make(&f);
            } else if (node >= 0 && what < 14u) {
                tm_path(&f, node, path);
                LNV_CHECK(files_remove(path));
                tm_forget(node);
            } else if (node >= 0) {
                TmNode *n = &tm_nodes[node];
                tm_path(&f, node, path);
                if (n->read_only) LNV_CHECK(files_set_read_only(path, false));
                n->read_only = false;
                n->bytes = tm_random(200u);
                n->time = T_2026 - (int64_t)tm_random(1000000000u) * 100;
                LNV_CHECK(files_write(path, data, n->bytes) && files_set_time(path, n->time));
                if (tm_random(3u) == 0u) {
                    n->read_only = true;
                    LNV_CHECK(files_set_read_only(path, true));
                }
            }
            node = tm_random_node(0u);
            if (node >= 0) tm_check_node(&f, node);
            tm_check_folder(&f, tm_random(4u) == 0u ? -1 : tm_random_node(LNV_FILE_TYPE_FOLDER));
        }
        for (node = -1; node < TM_NODES; ++node) {
            if (node >= 0 && tm_nodes[node].type != 0u) tm_check_node(&f, node);
            if (node < 0 || tm_nodes[node].type == LNV_FILE_TYPE_FOLDER) tm_check_folder(&f, node);
        }
        files_folder_end(&f);
        LNV_CHECK(!files_exists(f.path));
    }
}

/* ==== Several threads ================================================================= */

typedef struct TfJob {
    const char *folder;
    const char *file;
    LnvAtomicU32 stop;
    uint32_t lists, wrong;
} TfJob;

static void tf_worker(void *user)
{
    TfJob *job = (TfJob *)user;
    while (lnv_atomic_load_u32(&job->stop, LNV_ORDER_ACQUIRE) == 0u) {
        LnvDir *dir = NULL;
        LnvDirEntry e;
        LnvFileInfo info = lnv_file_info_default();
        uint32_t steady = 0u;
        LnvResult r;
        if (lnv_fs_stat(job->file, 0u, &info) != LNV_OK || info.byte_size != 5u) ++job->wrong;
        if (lnv_dir_open(NULL, job->folder, 0u, &dir) != LNV_OK) {
            ++job->wrong;
            continue;
        }
        while ((r = lnv_dir_next(dir, &e)) == LNV_OK && e.name != NULL) {
            if (strncmp(e.name, "steady", 6u) == 0) ++steady;
            r = lnv_dir_entry_info(dir, &info);
            if (r != LNV_OK && r != LNV_ERR_NOT_FOUND) ++job->wrong;
        }
        lnv_dir_close(dir);
        if (r != LNV_OK || steady != 20u) ++job->wrong;     /* what does not change is there exactly once */
        ++job->lists;
    }
}

static void test_threads(void)
{
    enum { THREADS = 4 };
    FilesFolder f;
    TfJob jobs[THREADS];
    LnvThread *threads[THREADS];
    char folder[512], file[512], name[64];
    int i, round;
    LNV_REQUIRE(files_folder_begin(&f, "threads"));
    (void)snprintf(folder, sizeof(folder), "%s", f.path);
    (void)snprintf(file, sizeof(file), "%s/steady 0", f.path);
    for (i = 0; i < 20; ++i) {
        (void)snprintf(name, sizeof(name), "steady %d", i);
        LNV_CHECK(files_write(files_in(&f, name), "12345", 5u));
    }
    memset(jobs, 0, sizeof(jobs));
    for (i = 0; i < THREADS; ++i) {
        jobs[i].folder = folder;
        jobs[i].file = file;
        LNV_REQUIRE(lnv_thread_create(NULL, tf_worker, &jobs[i], "files", &threads[i]) == LNV_OK);
    }
    for (round = 0; round < 40; ++round) {
        for (i = 0; i < 20; ++i) {
            (void)snprintf(name, sizeof(name), "moving %d", i);
            if (round % 2 == 0) (void)files_write(files_in(&f, name), "1", 1u);
            else (void)files_remove(files_in(&f, name));
        }
    }
    for (i = 0; i < THREADS; ++i) {
        lnv_atomic_store_u32(&jobs[i].stop, 1u, LNV_ORDER_RELEASE);
        lnv_thread_join(threads[i]);
        LNV_CHECK_EQ_U64(jobs[i].wrong, 0u);
        LNV_CHECK(jobs[i].lists > 0u);
    }
    files_folder_end(&f);
}

LNV_TEST_SUITE(files) = {
    {"files.long_paths", test_long_paths},
    {"files.stat", test_stat},
    {"files.stat_arguments", test_stat_arguments},
    {"files.links", test_links},
    {"files.names", test_names},
    {"files.relative", test_relative},
    {"files.results", test_results},
    {"files.list", test_list},
    {"files.list_skips", test_list_skips},
    {"files.faults", test_faults},
    {"files.random", test_random},
    {"files.threads", test_threads},
#if defined(_WIN32)
    {"files.system_paths", test_system_paths},
    {"files.windows_special", test_windows_special},
#else
    {"files.posix_special", test_posix_special},
#endif
};
LNV_TEST_SUITE_COUNT(files);
