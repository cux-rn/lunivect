/*
 * A program that uses next to nothing of Core. core.unused_parts looks into its link map: what a program does not use must
 * not be in it (RFC-0039 section 10). With LNV_TEST_USE_ALL_PARTS it uses them, which proves that the check can see them.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core.h"

int main(int argc, char **argv)
{
    int r = lnv_version() == 0u;
#if defined(LNV_TEST_USE_ALL_PARTS)
    LnvJsonDoc *doc = NULL;
    LnvStrBuf text;
    LnvJsonWriter w;
    LnvFileInfo info = lnv_file_info_default();
    LnvDir *dir = NULL;
    LnvDirEntry entry;
    uint64_t available = 0u;
    LnvDateTime now;
    LnvDateParts parts;
    char date[32] = "";
    LnvUrl url;
    LnvStr query, name, value;
    const char *type;
    /* Not even with "": this program is without the guard that the tests have (tests/unit/files_faults.h). */
    LnvResult (*volatile remove_tree)(const char *, LnvFsProgressFn, void *) = lnv_fs_remove_tree;
    r += (int)lnv_json_parse(NULL, argv[0], argc > 0 ? 1u : 0u, NULL, &doc, NULL);
    lnv_json_doc_destroy(doc);
    lnv_strbuf_init(&text, NULL);
    r += (int)lnv_json_writer_init(&w, &text, 0u);
    r += (int)lnv_json_write_null(&w);
    r += (int)lnv_json_writer_finish(&w);
    r += (int)lnv_file_path_normalize(lnv_str_from_cstr(argv[0]), &text);
    r += lnv_str_cmp_natural(lnv_strbuf_view(&text), lnv_str_from_cstr("a"));
    if (lnv_date_time_now(&now) == LNV_OK) {
        r += (int)lnv_date_add_days(now.date, 1, &now.date);
        r += (int)lnv_date_add_months(now.date, 1, &now.date);
        r += (int)lnv_date_iso_week(now.date, NULL);
        r += (int)lnv_date_time_format(now, lnv_date_style_default()->full_date, NULL, date, sizeof(date), NULL);
        r += (int)lnv_date_time_to_iso(now, LNV_DATE_PARTS_DATE, date, sizeof(date), NULL);
        r += (int)lnv_date_time_parse(date, 10u, &now, &parts);
    }
    r += (int)lnv_url_parse(lnv_str_from_cstr(argv[0]), &url) + (int)lnv_url_scheme_is(&url, "file");
    r += (int)lnv_url_resolve(lnv_str_from_cstr(argv[0]), lnv_str_from_cstr("a"), &text);
    r += (int)lnv_url_append_encoded(&text, lnv_str_from_cstr(argv[0]), 0u);
    r += (int)lnv_url_decode(lnv_str_from_cstr(argv[0]), 0u, &text);
    query = url.query;
    r += (int)lnv_url_next_param(&query, &name, &value);
    r += (int)lnv_url_from_file_path(lnv_str_from_cstr(argv[0]), &text);
    r += (int)lnv_url_to_file_path(lnv_str_from_cstr(argv[0]), 0u, &text);
    type = lnv_mime_detect(lnv_str_from_cstr(argv[0]), argv[0], 1u);
    r += type != NULL ? type[0] : 0;
    /* Nobody runs this program, and it would change nothing: "" is no path. */
    r += (int)lnv_fs_make_dir("", 0u);
    r += (int)lnv_fs_rename("", "", 0u);
    r += (int)lnv_fs_remove("");
    r += remove_tree == NULL;
    r += (int)lnv_fs_write_all("", NULL, 0u, 0u);
    r += (int)lnv_fs_copy_file("", "", NULL);
    r += (int)lnv_fs_disk_space(".", &available, NULL);
    r += (int)lnv_fs_current_dir(&text);
    lnv_strbuf_destroy(&text);
    r += (int)lnv_fs_stat(".", 0u, &info);
    if (lnv_dir_open(NULL, ".", 0u, &dir) == LNV_OK && lnv_dir_next(dir, &entry) == LNV_OK) r += (int)lnv_dir_entry_info(dir, &info);
    r += (int)lnv_dir_skipped(dir);
    lnv_dir_close(dir);
#else
    LNV_UNUSED(argc);
    LNV_UNUSED(argv);
#endif
    return r;
}
