/*
 * Lunivect unit tests - LnvSettings three-layer atomic settings store (RFC-0028 §7).
 * SPDX-License-Identifier: MIT
 */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#  define _POSIX_C_SOURCE 200809L
#endif
#include "lnv_test.h"
#include "lunivect/core.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#else
#  include <errno.h>
#  include <sys/stat.h>
#  include <unistd.h>
#endif

static void st_make_temp_dir_(char *out, size_t cap, const char *tag)
{
#if defined(_WIN32)
    char base[MAX_PATH];
    DWORD n = GetTempPathA((DWORD)sizeof(base), base);
    LNV_CHECK(n > 0u && n < sizeof(base));
    (void)snprintf(out, cap, "%slnv_settings_%s_%lu", base, tag, (unsigned long)GetCurrentProcessId());
    (void)CreateDirectoryA(out, NULL);
#else
    (void)snprintf(out, cap, "/tmp/lnv_settings_%s_%ld", tag, (long)getpid());
    (void)mkdir(out, 0700);
#endif
}

static void st_rm_file_(const char *path)
{
#if defined(_WIN32)
    (void)DeleteFileA(path);
#else
    (void)unlink(path);
#endif
}

static void st_rm_dir_(const char *path)
{
#if defined(_WIN32)
    (void)RemoveDirectoryA(path);
#else
    (void)rmdir(path);
#endif
}

static void st_write_raw_(const char *path, const char *data, size_t len)
{
    FILE *fp = fopen(path, "wb");
    LNV_CHECK(fp != NULL);
    if (fp != NULL) {
        LNV_CHECK(fwrite(data, 1u, len, fp) == len);
        fclose(fp);
    }
}

static size_t st_read_raw_(const char *path, char *buf, size_t cap)
{
    FILE *fp = fopen(path, "rb");
    size_t n = 0u;
    if (fp == NULL) return 0u;
    n = fread(buf, 1u, cap - 1u, fp);
    buf[n] = '\0';
    fclose(fp);
    return n;
}

static bool st_file_exists_(const char *path)
{
#if defined(_WIN32)
    return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
#else
    struct stat st;
    return lstat(path, &st) == 0;
#endif
}

typedef struct StMigState_ {
    bool called;
    uint32_t from_sv;
    LnvSettingsLayer layer;
} StMigState_;

static LnvResult st_migrate_cb_(uint32_t from_schema_version, LnvSettingsLayer layer,
                                LnvSettings *settings, void *user)
{
    StMigState_ *m = (StMigState_ *)user;
    char buf[64];
    size_t len = 0u;
    m->called = true;
    m->from_sv = from_schema_version;
    m->layer = layer;
    if (lnv_settings_get_string(settings, "old_theme", buf, sizeof(buf), &len) == LNV_OK) {
        LnvResult r = lnv_settings_set_string(settings, layer, "theme", buf);
        if (r != LNV_OK) return r;
        return lnv_settings_unset(settings, layer, "old_theme");
    }
    return LNV_OK;
}

static void test_settings_layers_types_and_roundtrip(void)
{
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvSettingsDesc sd = lnv_settings_desc_default();
    LnvSettings *s = NULL;
    LnvSettingsLayer origin = LNV_SETTINGS_LAYER_DEFAULT;
    LnvStrBuf sb;
    bool b = false;
    int64_t i64 = 0;
    double f64 = 0.0;
    char buf[64];
    size_t out_len = 0u;
    uint32_t acount = 0u;
    const char *items[2] = {"alpha", "beta"};

    lnv_tracking_allocator_init(&tr, lnv_default_allocator());
    cd.allocator = &tr.iface;
    LNV_CHECK_OK(lnv_context_create(&cd, &ctx));
    sd.schema_version = 2u;
    LNV_CHECK_OK(lnv_settings_create(ctx, &sd, &s));

    /* Layer validation */
    LNV_CHECK_EQ_INT(lnv_settings_load_json(s, LNV_SETTINGS_LAYER_DEFAULT, "{}", 2u, NULL),
                     LNV_ERR_INVALID_ARGUMENT);
    lnv_strbuf_init(&sb, &tr.iface);
    LNV_CHECK_EQ_INT(lnv_settings_save_json(s, LNV_SETTINGS_LAYER_DEFAULT, &sb),
                     LNV_ERR_INVALID_ARGUMENT);

    /* Three-layer precedence: WORKSPACE > USER > DEFAULT */
    LNV_CHECK_OK(lnv_settings_set_bool(s, LNV_SETTINGS_LAYER_DEFAULT, "wrap", false));
    LNV_CHECK_OK(lnv_settings_set_i64(s, LNV_SETTINGS_LAYER_DEFAULT, "tab_size", 4));
    LNV_CHECK_OK(lnv_settings_set_f64(s, LNV_SETTINGS_LAYER_DEFAULT, "scale", 4.0));
    LNV_CHECK_OK(lnv_settings_set_string(s, LNV_SETTINGS_LAYER_DEFAULT, "theme", "light"));
    LNV_CHECK_OK(lnv_settings_set_string_array(s, LNV_SETTINGS_LAYER_DEFAULT, "recent", items, 2u));

    LNV_CHECK_OK(lnv_settings_set_string(s, LNV_SETTINGS_LAYER_USER, "theme", "dark"));
    LNV_CHECK_OK(lnv_settings_set_f64(s, LNV_SETTINGS_LAYER_USER, "scale", 4.0));
    LNV_CHECK_OK(lnv_settings_set_i64(s, LNV_SETTINGS_LAYER_USER, "zoom_int", 2));
    LNV_CHECK_OK(lnv_settings_set_string(s, LNV_SETTINGS_LAYER_WORKSPACE, "theme", "solarized"));

    LNV_CHECK_EQ_INT(lnv_settings_get_type(s, "theme", &origin), LNV_SETTING_STRING);
    LNV_CHECK_EQ_U64(origin, LNV_SETTINGS_LAYER_WORKSPACE);
    LNV_CHECK_OK(lnv_settings_get_string(s, "theme", buf, sizeof(buf), &out_len));
    LNV_CHECK(strcmp(buf, "solarized") == 0);
    LNV_CHECK_EQ_U64(out_len, 9u);

    /* Truncated copy check */
    LNV_CHECK_EQ_INT(lnv_settings_get_string(s, "theme", buf, 5u, &out_len), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_U64(out_len, 9u);
    LNV_CHECK(strcmp(buf, "sola") == 0);

    /* Unset reveals lower layers */
    LNV_CHECK_OK(lnv_settings_unset(s, LNV_SETTINGS_LAYER_WORKSPACE, "theme"));
    LNV_CHECK_EQ_INT(lnv_settings_get_type(s, "theme", &origin), LNV_SETTING_STRING);
    LNV_CHECK_EQ_U64(origin, LNV_SETTINGS_LAYER_USER);
    LNV_CHECK_OK(lnv_settings_get_string(s, "theme", buf, sizeof(buf), &out_len));
    LNV_CHECK(strcmp(buf, "dark") == 0);

    LNV_CHECK_OK(lnv_settings_get_bool(s, "wrap", &b));
    LNV_CHECK(!b);
    LNV_CHECK_OK(lnv_settings_get_i64(s, "tab_size", &i64));
    LNV_CHECK_EQ_INT((int)i64, 4);
    /* get_f64 transparently widens INT64 */
    LNV_CHECK_OK(lnv_settings_get_f64(s, "zoom_int", &f64));
    LNV_CHECK(f64 == 2.0);
    /* NaN / Inf rejected */
    LNV_CHECK_EQ_INT(lnv_settings_set_f64(s, LNV_SETTINGS_LAYER_USER, "bad", (double)NAN),
                     LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_settings_set_f64(s, LNV_SETTINGS_LAYER_USER, "bad", (double)INFINITY),
                     LNV_ERR_INVALID_ARGUMENT);

    LNV_CHECK_OK(lnv_settings_get_string_array_count(s, "recent", &acount));
    LNV_CHECK_EQ_U64(acount, 2u);
    LNV_CHECK_OK(lnv_settings_get_string_array_item(s, "recent", 1u, buf, sizeof(buf), &out_len));
    LNV_CHECK(strcmp(buf, "beta") == 0);

    /* Double 4.0 must keep decimal point in serialized JSON and reload as LNV_SETTING_DOUBLE */
    LNV_CHECK_OK(lnv_settings_save_json(s, LNV_SETTINGS_LAYER_USER, &sb));
    LNV_CHECK(strstr(lnv_strbuf_cstr(&sb), "\"scale\":4.0") != NULL);
    LNV_CHECK_OK(lnv_settings_load_json(s, LNV_SETTINGS_LAYER_WORKSPACE,
                                        lnv_strbuf_cstr(&sb), sb.len, NULL));
    LNV_CHECK_EQ_INT(lnv_settings_get_type(s, "scale", &origin), LNV_SETTING_DOUBLE);
    LNV_CHECK_EQ_U64(origin, LNV_SETTINGS_LAYER_WORKSPACE);
    LNV_CHECK_OK(lnv_settings_get_f64(s, "scale", &f64));
    LNV_CHECK(f64 == 4.0);
    lnv_strbuf_destroy(&sb);

    /* Higher schema_version preserves unknown keys and never downgrades schema_version */
    {
        static const char k_hi[] =
            "{\"version\":1,\"schema_version\":7,\"values\":{\"future_key\":\"keep\",\"zoom\":3}}";
        LnvSettingsLoadReport rep = lnv_settings_load_report_default();
        LnvStrBuf sb2;
        LNV_CHECK_OK(lnv_settings_load_json(s, LNV_SETTINGS_LAYER_USER,
                                            k_hi, sizeof(k_hi) - 1u, &rep));
        LNV_CHECK_EQ_U64(rep.loaded_format_version, 1u);
        LNV_CHECK_EQ_U64(rep.loaded_schema_version, 7u);
        lnv_strbuf_init(&sb2, &tr.iface);
        LNV_CHECK_OK(lnv_settings_save_json(s, LNV_SETTINGS_LAYER_USER, &sb2));
        LNV_CHECK(strstr(lnv_strbuf_cstr(&sb2), "\"schema_version\":7") != NULL);
        LNV_CHECK(strstr(lnv_strbuf_cstr(&sb2), "\"future_key\":\"keep\"") != NULL);
        lnv_strbuf_destroy(&sb2);
    }

    /* Duplicate keys & unsupported types rejected */
    {
        static const char k_dup[] =
            "{\"version\":1,\"schema_version\":1,\"values\":{\"a\":1,\"a\":2}}";
        static const char k_obj[] =
            "{\"version\":1,\"schema_version\":1,\"values\":{\"a\":{\"x\":1}}}";
        LnvSettingsLoadReport rep;
        LNV_CHECK_EQ_INT(lnv_settings_load_json(s, LNV_SETTINGS_LAYER_USER,
                                                k_dup, sizeof(k_dup) - 1u, &rep),
                         LNV_ERR_INVALID_DATA);
        LNV_CHECK(rep.corrupt && rep.fell_back_to_defaults && !rep.newer_version);
        LNV_CHECK_EQ_INT(lnv_settings_load_json(s, LNV_SETTINGS_LAYER_USER,
                                                k_obj, sizeof(k_obj) - 1u, &rep),
                         LNV_ERR_INVALID_DATA);
        LNV_CHECK(rep.corrupt && rep.fell_back_to_defaults);
    }

    lnv_settings_destroy(s);

    /* Migration callback invoked when schema_version < app_schema_version */
    {
        StMigState_ ms;
        LnvSettingsDesc msd = lnv_settings_desc_default();
        static const char k_old[] =
            "{\"version\":1,\"schema_version\":1,\"values\":{\"old_theme\":\"dracula\"}}";
        memset(&ms, 0, sizeof(ms));
        msd.schema_version = 3u;
        msd.migrate = st_migrate_cb_;
        msd.migrate_user = &ms;
        LNV_CHECK_OK(lnv_settings_create(ctx, &msd, &s));
        LNV_CHECK_OK(lnv_settings_load_json(s, LNV_SETTINGS_LAYER_USER,
                                            k_old, sizeof(k_old) - 1u, NULL));
        LNV_CHECK(ms.called);
        LNV_CHECK_EQ_U64(ms.from_sv, 1u);
        LNV_CHECK_EQ_U64(ms.layer, LNV_SETTINGS_LAYER_USER);
        LNV_CHECK_OK(lnv_settings_get_string(s, "theme", buf, sizeof(buf), &out_len));
        LNV_CHECK(strcmp(buf, "dracula") == 0);
        LNV_CHECK_EQ_INT(lnv_settings_get_type(s, "old_theme", NULL), LNV_SETTING_NONE);
        lnv_settings_destroy(s);
    }

    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_U64(lnv_tracking_allocator_report(&tr, NULL, NULL), 0u);
    lnv_tracking_allocator_destroy(&tr);
}

static void test_settings_newer_version_and_corrupt_files(void)
{
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvSettings *s = NULL;
    char dir[512], path[640], readback[1024];
    LnvSettingsLoadReport rep;

    lnv_tracking_allocator_init(&tr, lnv_default_allocator());
    cd.allocator = &tr.iface;
    LNV_CHECK_OK(lnv_context_create(&cd, &ctx));
    LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &s));

    st_make_temp_dir_(dir, sizeof(dir), "files");
    (void)snprintf(path, sizeof(path), "%s/settings.json", dir);
    st_rm_file_(path);

    /* Missing file -> LNV_OK + file_missing */
    LNV_CHECK_OK(lnv_settings_load_file(s, LNV_SETTINGS_LAYER_USER, path, &rep));
    LNV_CHECK(rep.file_missing && !rep.corrupt && !rep.newer_version);

    /* Future format version > 1 -> file UNTOUCHED, layer read-only, save returns PRECONDITION */
    {
        static const char k_v2[] = "{\"version\":2,\"schema_version\":5,\"values\":{\"x\":1}}";
        st_write_raw_(path, k_v2, sizeof(k_v2) - 1u);
        LNV_CHECK_OK(lnv_settings_set_i64(s, LNV_SETTINGS_LAYER_DEFAULT, "x", 99));
        LNV_CHECK_OK(lnv_settings_set_i64(s, LNV_SETTINGS_LAYER_USER, "x", 42));
        LNV_CHECK_EQ_INT(lnv_settings_load_file(s, LNV_SETTINGS_LAYER_USER, path, &rep),
                         LNV_ERR_UNSUPPORTED);
        LNV_CHECK(rep.newer_version && rep.read_only && !rep.corrupt && rep.fell_back_to_defaults);
        LNV_CHECK(rep.backup_path[0] == '\0');
        LNV_CHECK(st_file_exists_(path));
        LNV_CHECK(st_read_raw_(path, readback, sizeof(readback)) == sizeof(k_v2) - 1u);
        LNV_CHECK(strcmp(readback, k_v2) == 0);
        LNV_CHECK_EQ_INT(lnv_settings_save_file(s, LNV_SETTINGS_LAYER_USER, path),
                         LNV_ERR_PRECONDITION);
        /* clear_layer lifts in-memory lock: saving to a fresh path succeeds, saving over on-disk v2 still refuses */
        LNV_CHECK_OK(lnv_settings_clear_layer(s, LNV_SETTINGS_LAYER_USER));
        {
            char path_new[640];
            (void)snprintf(path_new, sizeof(path_new), "%s/settings_fresh.json", dir);
            st_rm_file_(path_new);
            LNV_CHECK_OK(lnv_settings_save_file(s, LNV_SETTINGS_LAYER_USER, path_new));
            st_rm_file_(path_new);
        }
        LNV_CHECK_EQ_INT(lnv_settings_save_file(s, LNV_SETTINGS_LAYER_USER, path),
                         LNV_ERR_PRECONDITION);
    }

    /* Corrupt file -> renamed to .corrupt.* and layer falls back to defaults */
    {
        static const char k_bad[] = "{not valid json";
        st_write_raw_(path, k_bad, sizeof(k_bad) - 1u);
        LNV_CHECK_EQ_INT(lnv_settings_load_file(s, LNV_SETTINGS_LAYER_USER, path, &rep),
                         LNV_ERR_INVALID_DATA);
        LNV_CHECK(rep.corrupt && rep.fell_back_to_defaults && !rep.newer_version);
        LNV_CHECK(rep.backup_path[0] != '\0');
        LNV_CHECK(st_file_exists_(rep.backup_path));
        LNV_CHECK(st_read_raw_(rep.backup_path, readback, sizeof(readback)) == sizeof(k_bad) - 1u);
        LNV_CHECK(strcmp(readback, k_bad) == 0);
        st_rm_file_(rep.backup_path);
    }

    st_rm_file_(path);
    st_rm_dir_(dir);
    lnv_settings_destroy(s);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_U64(lnv_tracking_allocator_report(&tr, NULL, NULL), 0u);
    lnv_tracking_allocator_destroy(&tr);
}

static void test_settings_multi_instance_merge_and_symlink(void)
{
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvSettings *a = NULL, *b = NULL, *c = NULL;
    char dir[512], real_path[640], link_path[640];
    int64_t v_a = 0, v_b = 0;
    char buf[64];
    size_t len = 0u;

    lnv_tracking_allocator_init(&tr, lnv_default_allocator());
    cd.allocator = &tr.iface;
    LNV_CHECK_OK(lnv_context_create(&cd, &ctx));
    LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &a));
    LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &b));
    LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &c));

    st_make_temp_dir_(dir, sizeof(dir), "merge");
    (void)snprintf(real_path, sizeof(real_path), "%s/real_settings.json", dir);
    (void)snprintf(link_path, sizeof(link_path), "%s/link_settings.json", dir);
    st_rm_file_(link_path);
    st_rm_file_(real_path);

    /* Initial file shared by both instances */
    LNV_CHECK_OK(lnv_settings_set_i64(a, LNV_SETTINGS_LAYER_USER, "a", 1));
    LNV_CHECK_OK(lnv_settings_set_i64(a, LNV_SETTINGS_LAYER_USER, "b", 2));
    LNV_CHECK_OK(lnv_settings_set_string(a, LNV_SETTINGS_LAYER_USER, "drop_me", "yes"));
    LNV_CHECK_OK(lnv_settings_save_file(a, LNV_SETTINGS_LAYER_USER, real_path));
    LNV_CHECK_OK(lnv_settings_load_file(b, LNV_SETTINGS_LAYER_USER, real_path, NULL));

    /* Instance A updates "a" and unsets "drop_me"; Instance B updates "b" */
    LNV_CHECK_OK(lnv_settings_set_i64(a, LNV_SETTINGS_LAYER_USER, "a", 10));
    LNV_CHECK_OK(lnv_settings_unset(a, LNV_SETTINGS_LAYER_USER, "drop_me"));
    LNV_CHECK_OK(lnv_settings_set_i64(b, LNV_SETTINGS_LAYER_USER, "b", 20));
    LNV_CHECK_OK(lnv_settings_save_file(a, LNV_SETTINGS_LAYER_USER, real_path));
    LNV_CHECK_OK(lnv_settings_save_file(b, LNV_SETTINGS_LAYER_USER, real_path));

    /* Reload merged result: A's edit, A's unset tombstone, and B's edit must all survive */
    LNV_CHECK_OK(lnv_settings_load_file(c, LNV_SETTINGS_LAYER_USER, real_path, NULL));
    LNV_CHECK_OK(lnv_settings_get_i64(c, "a", &v_a));
    LNV_CHECK_OK(lnv_settings_get_i64(c, "b", &v_b));
    LNV_CHECK_EQ_INT((int)v_a, 10);
    LNV_CHECK_EQ_INT((int)v_b, 20);
    LNV_CHECK_EQ_INT(lnv_settings_get_type(c, "drop_me", NULL), LNV_SETTING_NONE);

#if !defined(_WIN32)
    /* POSIX: preserve mode bits (0600) and keep symlink intact across atomic save */
    LNV_CHECK(chmod(real_path, 0600) == 0);
    LNV_CHECK(symlink(real_path, link_path) == 0);
    LNV_CHECK_OK(lnv_settings_load_file(a, LNV_SETTINGS_LAYER_USER, link_path, NULL));
    LNV_CHECK_OK(lnv_settings_set_string(a, LNV_SETTINGS_LAYER_USER, "via_link", "ok"));
    LNV_CHECK_OK(lnv_settings_save_file(a, LNV_SETTINGS_LAYER_USER, link_path));
    {
        struct stat lst, rst;
        LNV_CHECK(lstat(link_path, &lst) == 0);
        LNV_CHECK(S_ISLNK(lst.st_mode));
        LNV_CHECK(stat(real_path, &rst) == 0);
        LNV_CHECK_EQ_U64((uint64_t)(rst.st_mode & 0777), 0600u);
    }
    LNV_CHECK_OK(lnv_settings_load_file(c, LNV_SETTINGS_LAYER_USER, real_path, NULL));
    LNV_CHECK_OK(lnv_settings_get_string(c, "via_link", buf, sizeof(buf), &len));
    LNV_CHECK(strcmp(buf, "ok") == 0);

    /* Symlink loop detection returns LNV_ERR_IO */
    {
        char loop1[640], loop2[640];
        (void)snprintf(loop1, sizeof(loop1), "%s/loop1.json", dir);
        (void)snprintf(loop2, sizeof(loop2), "%s/loop2.json", dir);
        st_rm_file_(loop1);
        st_rm_file_(loop2);
        LNV_CHECK(symlink(loop2, loop1) == 0);
        LNV_CHECK(symlink(loop1, loop2) == 0);
        LNV_CHECK_EQ_INT(lnv_settings_save_file(a, LNV_SETTINGS_LAYER_USER, loop1), LNV_ERR_IO);
        st_rm_file_(loop1);
        st_rm_file_(loop2);
    }
#else
    LNV_UNUSED(buf);
    LNV_UNUSED(len);
    /* Windows: test symlink preservation when unprivileged symlink creation is enabled. */
    if (CreateSymbolicLinkA(link_path, real_path, 0x2u /* SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE */)) {
        DWORD attr;
        LNV_CHECK_OK(lnv_settings_load_file(a, LNV_SETTINGS_LAYER_USER, link_path, NULL));
        LNV_CHECK_OK(lnv_settings_set_string(a, LNV_SETTINGS_LAYER_USER, "via_link", "ok"));
        LNV_CHECK_OK(lnv_settings_save_file(a, LNV_SETTINGS_LAYER_USER, link_path));
        attr = GetFileAttributesA(link_path);
        LNV_CHECK(attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0u);
        LNV_CHECK_OK(lnv_settings_load_file(c, LNV_SETTINGS_LAYER_USER, real_path, NULL));
        LNV_CHECK_OK(lnv_settings_get_string(c, "via_link", buf, sizeof(buf), &len));
        LNV_CHECK(strcmp(buf, "ok") == 0);
    } else {
        fprintf(stdout, "[SKIP] settings.multi_instance_merge_and_symlink (win32 symlink): err=%lu\n",
                (unsigned long)GetLastError());
    }
#endif

    st_rm_file_(link_path);
    st_rm_file_(real_path);
    st_rm_dir_(dir);
    lnv_settings_destroy(c);
    lnv_settings_destroy(b);
    lnv_settings_destroy(a);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_U64(lnv_tracking_allocator_report(&tr, NULL, NULL), 0u);
    lnv_tracking_allocator_destroy(&tr);
}

typedef struct StListenRec_ {
    int count;
    LnvSettingsListenerId remove_other;
    LnvSettingsListenerId self_id;
    LnvSettingsLayer last_layer;
    char last_key[64];
} StListenRec_;

static void st_listen_cb_(LnvSettings *s, const char *key, LnvSettingsLayer eff, void *user)
{
    StListenRec_ *rec = (StListenRec_ *)user;
    rec->count++;
    rec->last_layer = eff;
    (void)snprintf(rec->last_key, sizeof(rec->last_key), "%s", key);
    if (rec->remove_other != 0u) {
        LnvSettingsListenerId t = rec->remove_other;
        rec->remove_other = 0u;
        lnv_settings_remove_listener(s, t);
    }
    if (rec->self_id != 0u) {
        LnvSettingsListenerId t = rec->self_id;
        rec->self_id = 0u;
        lnv_settings_remove_listener(s, t);
    }
}

static void test_settings_listeners_and_oom(void)
{
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvSettings *s = NULL;
    StListenRec_ r_all, r_pref, r_other;
    LnvSettingsListenerId id_all = 0u, id_pref = 0u, id_other = 0u;
    uint32_t fail_at;

    lnv_tracking_allocator_init(&tr, lnv_default_allocator());
    cd.allocator = &tr.iface;
    LNV_CHECK_OK(lnv_context_create(&cd, &ctx));
    LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &s));

    memset(&r_all, 0, sizeof(r_all));
    memset(&r_pref, 0, sizeof(r_pref));
    memset(&r_other, 0, sizeof(r_other));
    LNV_CHECK_OK(lnv_settings_add_listener(s, NULL, st_listen_cb_, &r_all, &id_all));
    LNV_CHECK_OK(lnv_settings_add_listener(s, "ui.", st_listen_cb_, &r_pref, &id_pref));
    LNV_CHECK_OK(lnv_settings_add_listener(s, NULL, st_listen_cb_, &r_other, &id_other));

    LNV_CHECK_OK(lnv_settings_set_i64(s, LNV_SETTINGS_LAYER_DEFAULT, "ui.font", 12));
    LNV_CHECK_EQ_INT(r_all.count, 1);
    LNV_CHECK_EQ_INT(r_pref.count, 1);
    LNV_CHECK_EQ_INT(r_other.count, 1);

    /* Setting identical value does not notify */
    LNV_CHECK_OK(lnv_settings_set_i64(s, LNV_SETTINGS_LAYER_DEFAULT, "ui.font", 12));
    LNV_CHECK_EQ_INT(r_all.count, 1);

    /* Override on USER notifies; changing shadowed DEFAULT does not notify */
    LNV_CHECK_OK(lnv_settings_set_i64(s, LNV_SETTINGS_LAYER_USER, "ui.font", 16));
    LNV_CHECK_EQ_INT(r_all.count, 2);
    LNV_CHECK_EQ_U64(r_all.last_layer, LNV_SETTINGS_LAYER_USER);
    LNV_CHECK_OK(lnv_settings_set_i64(s, LNV_SETTINGS_LAYER_DEFAULT, "ui.font", 14));
    LNV_CHECK_EQ_INT(r_all.count, 2);

    /* Non-matching prefix ignored */
    LNV_CHECK_OK(lnv_settings_set_bool(s, LNV_SETTINGS_LAYER_USER, "editor.wrap", true));
    LNV_CHECK_EQ_INT(r_pref.count, 2);
    LNV_CHECK_EQ_INT(r_all.count, 3);

    /* Re-entrant removal of sibling and self skips removed sibling safely */
    r_all.remove_other = id_other;
    r_all.self_id = id_all;
    LNV_CHECK_OK(lnv_settings_set_bool(s, LNV_SETTINGS_LAYER_USER, "editor.wrap", false));
    LNV_CHECK_EQ_INT(r_all.count, 4);
    LNV_CHECK_EQ_INT(r_other.count, 3); /* skipped because removed by r_all */

    lnv_settings_remove_listener(s, id_pref);
    lnv_settings_destroy(s);

    /* OOM sweep with zero leaks */
    for (fail_at = 1u; fail_at <= 40u; ++fail_at) {
        LnvTrackingAllocator ftr;
        LnvContextDesc fcd = lnv_context_desc_default();
        LnvContext *fctx = NULL;
        LnvSettings *fs = NULL;
        LNV_CHECK_OK(lnv_tracking_allocator_init(&ftr, lnv_default_allocator()));
        lnv_tracking_allocator_fail_after(&ftr, (int64_t)fail_at);
        fcd.allocator = &ftr.iface;
        if (lnv_context_create(&fcd, &fctx) == LNV_OK) {
            if (lnv_settings_create(fctx, NULL, &fs) == LNV_OK) {
                static const char k_doc[] =
                    "{\"version\":1,\"schema_version\":1,\"values\":{\"k\":\"v\",\"a\":[\"x\",\"y\"]}}";
                (void)lnv_settings_load_json(fs, LNV_SETTINGS_LAYER_USER, k_doc, sizeof(k_doc) - 1u, NULL);
                (void)lnv_settings_set_string(fs, LNV_SETTINGS_LAYER_USER, "s2", "hello");
                lnv_settings_destroy(fs);
            }
            lnv_context_destroy(fctx);
        }
        LNV_CHECK_EQ_U64(lnv_tracking_allocator_report(&ftr, NULL, NULL), 0u);
        lnv_tracking_allocator_destroy(&ftr);
    }

    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_U64(lnv_tracking_allocator_report(&tr, NULL, NULL), 0u);
    lnv_tracking_allocator_destroy(&tr);
}

LNV_TEST_SUITE(settings) = {
    {"settings.layers_types_and_roundtrip", test_settings_layers_types_and_roundtrip},
    {"settings.newer_version_and_corrupt_files", test_settings_newer_version_and_corrupt_files},
    {"settings.multi_instance_merge_and_symlink", test_settings_multi_instance_merge_and_symlink},
    {"settings.listeners_and_oom", test_settings_listeners_and_oom},
};
LNV_TEST_SUITE_COUNT(settings);
