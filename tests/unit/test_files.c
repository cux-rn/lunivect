/*
 * Lunivect Core - tests: files and folders on the disk (RFC-0039 section 4).
 * SPDX-License-Identifier: MIT
 *
 * Every test works in a folder of its own among the temporary files, and makes and checks what is in it with its own
 * system calls (files_fixture.h), not with the functions under test.
 */
#include "files_fixture.h"
#include "lnv_test.h"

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

LNV_TEST_SUITE(files) = {
    {"files.long_paths", test_long_paths},
};
LNV_TEST_SUITE_COUNT(files);
