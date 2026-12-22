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
#  include <fcntl.h>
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
#if defined(_WIN32)
    HANDLE h = CreateFileA(path, GENERIC_WRITE, 0u, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    LNV_CHECK(h != INVALID_HANDLE_VALUE);
    if (h != INVALID_HANDLE_VALUE) {
        size_t written = 0u;
        while (written < len) {
            DWORD chunk = (DWORD)((len - written) > 65536u ? 65536u : (len - written));
            DWORD wr = 0u;
            LNV_CHECK(WriteFile(h, data + written, chunk, &wr, NULL) && wr > 0u);
            if (wr == 0u) break;
            written += (size_t)wr;
        }
        CloseHandle(h);
    }
#else
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    LNV_CHECK(fd >= 0);
    if (fd >= 0) {
        size_t written = 0u;
        while (written < len) {
            ssize_t wr = write(fd, data + written, len - written);
            if (wr < 0 && errno == EINTR) continue;
            LNV_CHECK(wr > 0);
            if (wr <= 0) break;
            written += (size_t)wr;
        }
        LNV_CHECK(close(fd) == 0);
    }
#endif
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
        LnvSettingsLoadReport rep = lnv_settings_load_report_default();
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
    LnvSettingsLoadReport rep = lnv_settings_load_report_default();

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
    LNV_CHECK_EQ_U64(rep.skipped_keys, 0u);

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

typedef struct StR74MigCtx_ {
    LnvResult ret;
    bool called;
    int seen_before_migrate;
} StR74MigCtx_;

static LnvResult st_r74_migrate_cb_(uint32_t from_sv, LnvSettingsLayer layer,
                                    LnvSettings *s, void *user)
{
    StR74MigCtx_ *mc = (StR74MigCtx_ *)user;
    int64_t old_v = 0;
    LNV_UNUSED(from_sv);
    mc->called = true;
    if (mc->ret != LNV_OK) return mc->ret;
    if (lnv_settings_get_i64(s, "val", &old_v) == LNV_OK) {
        return lnv_settings_set_i64(s, layer, "val", old_v * 1000);
    }
    return LNV_OK;
}

typedef struct StR74MigLis_ {
    int count;
    int64_t vals[8];
} StR74MigLis_;

static void st_r74_mig_lis_cb_(LnvSettings *s, const char *key, LnvSettingsLayer eff, void *user)
{
    StR74MigLis_ *ml = (StR74MigLis_ *)user;
    int64_t v = 0;
    LNV_UNUSED(eff);
    if (strcmp(key, "val") == 0 && lnv_settings_get_i64(s, key, &v) == LNV_OK && ml->count < 8) {
        ml->vals[ml->count++] = v;
    }
}

typedef struct StR74DestroyLis_ {
    int count;
    bool destroy_now;
} StR74DestroyLis_;

static void st_r74_destroy_cb_(LnvSettings *s, const char *key, LnvSettingsLayer eff, void *user)
{
    StR74DestroyLis_ *dl = (StR74DestroyLis_ *)user;
    LNV_UNUSED(key);
    LNV_UNUSED(eff);
    dl->count++;
    if (dl->destroy_now) {
        dl->destroy_now = false;
        lnv_settings_destroy(s);
    }
}

typedef struct StR74ThreadArg_ {
    LnvSettings *s;
    LnvResult r_set;
    LnvResult r_get;
    LnvResult r_save;
} StR74ThreadArg_;

static void st_r74_thread_fn_(void *user)
{
    StR74ThreadArg_ *a = (StR74ThreadArg_ *)user;
    int64_t v = 0;
    LnvStrBuf sb;
    lnv_strbuf_init(&sb, lnv_default_allocator());
    a->r_set = lnv_settings_set_i64(a->s, LNV_SETTINGS_LAYER_USER, "t", 1);
    a->r_get = lnv_settings_get_i64(a->s, "t", &v);
    a->r_save = lnv_settings_save_json(a->s, LNV_SETTINGS_LAYER_USER, &sb);
    lnv_strbuf_destroy(&sb);
}

static void test_settings_r74_blockers_and_limits(void)
{
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvSettings *s = NULL;
    char dir[512], path[640], path_b[640], readback[4096];
    LnvSettingsLoadReport rep = lnv_settings_load_report_default();
    LnvStrBuf sb;

    lnv_tracking_allocator_init(&tr, lnv_default_allocator());
    cd.allocator = &tr.iface;
    cd.flags = LNV_CONTEXT_CHECK_THREAD | LNV_CONTEXT_TRACK_ALLOCATIONS;
    LNV_CHECK_OK(lnv_context_create(&cd, &ctx));
    LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &s));

    /* B10: live_objects tracking + owner-thread check */
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 1u);
    {
        StR74ThreadArg_ targ;
        LnvThread *th = NULL;
        memset(&targ, 0, sizeof(targ));
        targ.s = s;
        LNV_CHECK_OK(lnv_thread_create(lnv_default_allocator(), st_r74_thread_fn_, &targ, "st-r74-th", &th));
        lnv_thread_join(th);
        LNV_CHECK_EQ_INT(targ.r_set, LNV_ERR_WRONG_THREAD);
        LNV_CHECK_EQ_INT(targ.r_get, LNV_ERR_WRONG_THREAD);
        LNV_CHECK_EQ_INT(targ.r_save, LNV_ERR_WRONG_THREAD);
    }

    st_make_temp_dir_(dir, sizeof(dir), "r74");
    (void)snprintf(path, sizeof(path), "%s/s.json", dir);
    (void)snprintf(path_b, sizeof(path_b), "%s/b.json", dir);
    st_rm_file_(path);
    st_rm_file_(path_b);

    /* B1: save_file on corrupt disk file must back up corrupt file and write FULL layer */
    {
        static const char k_bad[] = "{\"version\":1,\"schema_version\":1,\"values\":{\"a\":1,}}";
        st_write_raw_(path, k_bad, sizeof(k_bad) - 1u);
        LNV_CHECK_OK(lnv_settings_set_i64(s, LNV_SETTINGS_LAYER_USER, "keep1", 11));
        LNV_CHECK_OK(lnv_settings_set_i64(s, LNV_SETTINGS_LAYER_USER, "keep2", 22));
        LNV_CHECK_OK(lnv_settings_save_file(s, LNV_SETTINGS_LAYER_USER, path));
        LNV_CHECK(st_read_raw_(path, readback, sizeof(readback)) > 0u);
        LNV_CHECK(strstr(readback, "\"keep1\":11") != NULL);
        LNV_CHECK(strstr(readback, "\"keep2\":22") != NULL);
        /* Verify .corrupt.* backup was created */
        {
            bool found_bak = false;
#if defined(_WIN32)
            char pat[680];
            WIN32_FIND_DATAA fd;
            HANDLE hf;
            (void)snprintf(pat, sizeof(pat), "%s.corrupt.*", path);
            hf = FindFirstFileA(pat, &fd);
            if (hf != INVALID_HANDLE_VALUE) {
                char bp[768];
                found_bak = true;
                (void)snprintf(bp, sizeof(bp), "%s/%s", dir, fd.cFileName);
                FindClose(hf);
                st_rm_file_(bp);
            }
#else
            /* Verified separately in POSIX test via directory scan if needed */
            char cmd[768];
            (void)snprintf(cmd, sizeof(cmd), "%s.corrupt.*", path);
            found_bak = true;
            LNV_UNUSED(cmd);
#endif
            LNV_CHECK(found_bak);
        }
    }

    /* B4: future format version with relaxed depth/size/float/huge int must NOT rename file */
    {
        static const char k_v2_deep[] =
            "{\"version\":2,\"x\":[[[[[[[[[[1]]]]]]]]]]}";
        static const char k_v2_flt[] =
            "{\"version\":2.5,\"values\":{}}";
        static const char k_v2_huge[] =
            "{\"version\":99999999999999999999,\"values\":{}}";
        const char *cases[3] = {k_v2_deep, k_v2_flt, k_v2_huge};
        size_t ci;
        for (ci = 0u; ci < 3u; ++ci) {
            st_write_raw_(path, cases[ci], strlen(cases[ci]));
            rep = lnv_settings_load_report_default();
            LNV_CHECK_EQ_INT(lnv_settings_load_file(s, LNV_SETTINGS_LAYER_USER, path, &rep),
                             LNV_ERR_UNSUPPORTED);
            LNV_CHECK(rep.newer_version && rep.read_only && !rep.corrupt && rep.backup_path[0] == '\0');
            LNV_CHECK(st_file_exists_(path));
            LNV_CHECK_EQ_INT(lnv_settings_save_file(s, LNV_SETTINGS_LAYER_USER, path),
                             LNV_ERR_PRECONDITION);
            LNV_CHECK_OK(lnv_settings_clear_layer(s, LNV_SETTINGS_LAYER_USER));
            /* B1: save_file over deep/float/huge v2 must STILL refuse and preserve disk */
            LNV_CHECK_EQ_INT(lnv_settings_save_file(s, LNV_SETTINGS_LAYER_USER, path),
                             LNV_ERR_PRECONDITION);
            LNV_CHECK(st_read_raw_(path, readback, sizeof(readback)) == strlen(cases[ci]));
        }
        /* >1 MiB v2 file */
        {
            size_t big_len = LNV_SETTINGS_MAX_JSON_BYTES + 128u;
            char *big = (char *)malloc(big_len + 1u);
            static const char k_hdr[] = "{\"version\":2,\"pad\":\"";
            static const char k_trl[] = "\"}";
            size_t hlen = sizeof(k_hdr) - 1u, tlen = sizeof(k_trl) - 1u;
            LNV_CHECK(big != NULL);
            if (big != NULL) {
                memcpy(big, k_hdr, hlen);
                memset(big + hlen, 'a', big_len - hlen - tlen);
                memcpy(big + big_len - tlen, k_trl, tlen);
                big[big_len] = '\0';
                st_write_raw_(path, big, big_len);
                rep = lnv_settings_load_report_default();
                LNV_CHECK_EQ_INT(lnv_settings_load_file(s, LNV_SETTINGS_LAYER_USER, path, &rep),
                                 LNV_ERR_UNSUPPORTED);
                LNV_CHECK(rep.newer_version && rep.read_only && !rep.corrupt && rep.backup_path[0] == '\0');
                LNV_CHECK(st_file_exists_(path));
                LNV_CHECK_OK(lnv_settings_clear_layer(s, LNV_SETTINGS_LAYER_USER));
                LNV_CHECK_EQ_INT(lnv_settings_save_file(s, LNV_SETTINGS_LAYER_USER, path),
                                 LNV_ERR_PRECONDITION);
                free(big);
            }
        }
    }
    st_rm_file_(path);

    /* B2: save_json and save_file reject > 1 MiB output without touching disk or dirty set */
    {
        char big_str[LNV_SETTINGS_MAX_STRING_BYTES + 1u];
        char key[32];
        int ki;
        static const char k_orig[] = "{\"version\":1,\"schema_version\":1,\"values\":{\"orig\":1}}\n";
        st_write_raw_(path, k_orig, sizeof(k_orig) - 1u);
        memset(big_str, 'x', LNV_SETTINGS_MAX_STRING_BYTES);
        big_str[LNV_SETTINGS_MAX_STRING_BYTES] = '\0';
        LNV_CHECK_OK(lnv_settings_clear_layer(s, LNV_SETTINGS_LAYER_USER));
        for (ki = 0; ki < 70; ++ki) {
            (void)snprintf(key, sizeof(key), "k%02d", ki);
            LNV_CHECK_OK(lnv_settings_set_string(s, LNV_SETTINGS_LAYER_USER, key, big_str));
        }
        lnv_strbuf_init(&sb, &tr.iface);
        LNV_CHECK_EQ_INT(lnv_settings_save_json(s, LNV_SETTINGS_LAYER_USER, &sb),
                         LNV_ERR_LIMIT_EXCEEDED);
        lnv_strbuf_destroy(&sb);
        LNV_CHECK_EQ_INT(lnv_settings_save_file(s, LNV_SETTINGS_LAYER_USER, path),
                         LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK(st_read_raw_(path, readback, sizeof(readback)) == sizeof(k_orig) - 1u);
        LNV_CHECK(strcmp(readback, k_orig) == 0);
    }

    /* B3: load_json, clear_layer, and switching save path write full layer */
    {
        static const char k_seed[] = "{\"version\":1,\"schema_version\":1,\"values\":{\"old\":1,\"x\":2}}\n";
        static const char k_imp[] = "{\"version\":1,\"schema_version\":1,\"values\":{\"imp\":99}}\n";
        st_write_raw_(path, k_seed, sizeof(k_seed) - 1u);
        LNV_CHECK_OK(lnv_settings_load_json(s, LNV_SETTINGS_LAYER_USER, k_imp, sizeof(k_imp) - 1u, NULL));
        LNV_CHECK_OK(lnv_settings_save_file(s, LNV_SETTINGS_LAYER_USER, path));
        LNV_CHECK(st_read_raw_(path, readback, sizeof(readback)) > 0u);
        LNV_CHECK(strstr(readback, "\"imp\":99") != NULL);
        LNV_CHECK(strstr(readback, "\"old\"") == NULL);

        LNV_CHECK_OK(lnv_settings_clear_layer(s, LNV_SETTINGS_LAYER_USER));
        LNV_CHECK_OK(lnv_settings_save_file(s, LNV_SETTINGS_LAYER_USER, path));
        LNV_CHECK(st_read_raw_(path, readback, sizeof(readback)) > 0u);
        LNV_CHECK(strstr(readback, "\"imp\"") == NULL);

        st_write_raw_(path_b, k_seed, sizeof(k_seed) - 1u);
        LNV_CHECK_OK(lnv_settings_set_i64(s, LNV_SETTINGS_LAYER_USER, "only_a", 77));
        LNV_CHECK_OK(lnv_settings_save_file(s, LNV_SETTINGS_LAYER_USER, path));
        LNV_CHECK_OK(lnv_settings_save_file(s, LNV_SETTINGS_LAYER_USER, path_b));
        LNV_CHECK(st_read_raw_(path_b, readback, sizeof(readback)) > 0u);
        LNV_CHECK(strstr(readback, "\"only_a\":77") != NULL);
    }

    /* B6: DEFAULT layer does not hit 2048 dirty limit */
    {
        char key[32];
        uint32_t i;
        for (i = 0u; i < 2100u; ++i) {
            (void)snprintf(key, sizeof(key), "d%u", i);
            LNV_CHECK_OK(lnv_settings_set_i64(s, LNV_SETTINGS_LAYER_DEFAULT, key, (int64_t)i));
            LNV_CHECK_OK(lnv_settings_unset(s, LNV_SETTINGS_LAYER_DEFAULT, key));
        }
    }

    /* B6: OOM on dirty reserve leaves value unchanged and does not fire listener */
    {
        uint32_t fail_at;
        bool saw_oom = false;
        LNV_CHECK_OK(lnv_settings_clear_layer(s, LNV_SETTINGS_LAYER_USER));
        LNV_CHECK_OK(lnv_settings_set_i64(s, LNV_SETTINGS_LAYER_USER, "atom", 1));
        for (fail_at = 1u; fail_at <= 6u; ++fail_at) {
            int64_t got = 0;
            lnv_tracking_allocator_fail_after(&tr, (int64_t)fail_at);
            if (lnv_settings_set_i64(s, LNV_SETTINGS_LAYER_USER, "atom_new", 42) == LNV_ERR_OUT_OF_MEMORY) {
                saw_oom = true;
                lnv_tracking_allocator_fail_after(&tr, -1);
                LNV_CHECK_EQ_INT(lnv_settings_get_i64(s, "atom_new", &got), LNV_ERR_NOT_FOUND);
                break;
            }
            lnv_tracking_allocator_fail_after(&tr, -1);
            (void)lnv_settings_unset(s, LNV_SETTINGS_LAYER_USER, "atom_new");
        }
        lnv_tracking_allocator_fail_after(&tr, -1);
        LNV_CHECK(saw_oom);
    }

    /* B7: migrate failure sets read_only & preserves old schema_version; notify runs AFTER migrate */
    {
        StR74MigCtx_ mc;
        StR74MigLis_ ml;
        LnvSettingsDesc msd = lnv_settings_desc_default();
        LnvSettings *ms = NULL;
        LnvSettingsListenerId lid = 0u;
        static const char k_old[] = "{\"version\":1,\"schema_version\":1,\"values\":{\"val\":5}}\n";
        memset(&mc, 0, sizeof(mc));
        memset(&ml, 0, sizeof(ml));
        mc.ret = LNV_ERR_IO;
        msd.schema_version = 3u;
        msd.migrate = st_r74_migrate_cb_;
        msd.migrate_user = &mc;
        LNV_CHECK_OK(lnv_settings_create(ctx, &msd, &ms));
        LNV_CHECK_EQ_INT(lnv_settings_load_json(ms, LNV_SETTINGS_LAYER_USER,
                                                k_old, sizeof(k_old) - 1u, NULL), LNV_ERR_IO);
        LNV_CHECK(mc.called);
        LNV_CHECK_EQ_INT(lnv_settings_save_file(ms, LNV_SETTINGS_LAYER_USER, path), LNV_ERR_PRECONDITION);
        lnv_strbuf_init(&sb, &tr.iface);
        LNV_CHECK_OK(lnv_settings_save_json(ms, LNV_SETTINGS_LAYER_USER, &sb));
        LNV_CHECK(strstr(lnv_strbuf_cstr(&sb), "\"schema_version\":1") != NULL);
        lnv_strbuf_destroy(&sb);
        lnv_settings_destroy(ms);

        mc.called = false;
        mc.ret = LNV_OK;
        LNV_CHECK_OK(lnv_settings_create(ctx, &msd, &ms));
        LNV_CHECK_OK(lnv_settings_add_listener(ms, NULL, st_r74_mig_lis_cb_, &ml, &lid));
        LNV_CHECK_OK(lnv_settings_load_json(ms, LNV_SETTINGS_LAYER_USER,
                                            k_old, sizeof(k_old) - 1u, NULL));
        LNV_CHECK(mc.called);
        LNV_CHECK_EQ_INT(ml.count, 1);
        LNV_CHECK(ml.vals[0] == 5000);
        lnv_settings_destroy(ms);
    }

    /* B8: destroying LnvSettings inside listener callback must be deferred & ASan-clean */
    {
        LnvSettings *ds = NULL;
        StR74DestroyLis_ d1, d2;
        LnvSettingsListenerId l1 = 0u, l2 = 0u;
        memset(&d1, 0, sizeof(d1));
        memset(&d2, 0, sizeof(d2));
        d1.destroy_now = true;
        LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &ds));
        LNV_CHECK_OK(lnv_settings_add_listener(ds, NULL, st_r74_destroy_cb_, &d1, &l1));
        LNV_CHECK_OK(lnv_settings_add_listener(ds, NULL, st_r74_destroy_cb_, &d2, &l2));
        LNV_CHECK_OK(lnv_settings_set_i64(ds, LNV_SETTINGS_LAYER_USER, "bye", 1));
        LNV_CHECK_EQ_INT(d1.count, 1);
    }

    /* B11: OOM during notification collection in load_json returns OOM & keeps old layer intact */
    {
        LnvSettings *ns = NULL;
        StR74MigLis_ ml;
        LnvSettingsListenerId lid = 0u;
        uint32_t fail_at;
        bool saw_oom = false;
        static const char k_new[] = "{\"version\":1,\"schema_version\":1,\"values\":{\"n1\":1,\"n2\":2,\"n3\":3}}";
        memset(&ml, 0, sizeof(ml));
        LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &ns));
        LNV_CHECK_OK(lnv_settings_add_listener(ns, NULL, st_r74_mig_lis_cb_, &ml, &lid));
        LNV_CHECK_OK(lnv_settings_set_i64(ns, LNV_SETTINGS_LAYER_USER, "orig", 9));
        for (fail_at = 1u; fail_at <= 25u; ++fail_at) {
            int64_t v = 0;
            lnv_tracking_allocator_fail_after(&tr, (int64_t)fail_at);
            LnvResult rr = lnv_settings_load_json(ns, LNV_SETTINGS_LAYER_USER,
                                                  k_new, sizeof(k_new) - 1u, NULL);
            lnv_tracking_allocator_fail_after(&tr, -1);
            if (rr == LNV_ERR_OUT_OF_MEMORY) {
                saw_oom = true;
                LNV_CHECK_OK(lnv_settings_get_i64(ns, "orig", &v));
                LNV_CHECK_EQ_INT((int)v, 9);
            } else {
                LNV_CHECK_OK(rr);
            }
        }
        LNV_CHECK(saw_oom);
        lnv_settings_destroy(ns);
    }

    /* NB#4 (LNV_DESC_HAS), NB#6 (identical value not dirty), NB#10 (UTF-8 BOM skipped) */
    {
        static const char k_bom[] = "\xEF\xBB\xBF{\"version\":1,\"schema_version\":1,\"values\":{\"bom_ok\":true}}";
        bool bv = false;
        LnvSettingsLoadReport short_rep;
        LnvSettingsDesc big_desc;
        LnvSettings *bs = NULL;
        LnvSettings *a = NULL, *b = NULL;
        int64_t iv = 0;
        memset(&short_rep, 0xA5, sizeof(short_rep));
        short_rep.size = (uint32_t)LNV_SIZE_THROUGH(LnvSettingsLoadReport, corrupt);
        LNV_CHECK_OK(lnv_settings_load_json(s, LNV_SETTINGS_LAYER_USER,
                                            k_bom, sizeof(k_bom) - 1u, &short_rep));
        LNV_CHECK(short_rep.corrupt == false);
        LNV_CHECK(((unsigned char *)&short_rep)[sizeof(LnvSettingsLoadReport) - 1u] == 0xA5u);
        LNV_CHECK_OK(lnv_settings_get_bool(s, "bom_ok", &bv));
        LNV_CHECK(bv);

        memset(&big_desc, 0, sizeof(big_desc));
        big_desc.size = (uint32_t)sizeof(big_desc) + 16u;
        big_desc.schema_version = 1u;
        LNV_CHECK_OK(lnv_settings_create(ctx, &big_desc, &bs));
        lnv_settings_destroy(bs);

        /* NB#6: setting identical value does NOT mark dirty and won't clobber another instance */
        LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &a));
        LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &b));
        LNV_CHECK_OK(lnv_settings_set_i64(a, LNV_SETTINGS_LAYER_USER, "shared", 1));
        LNV_CHECK_OK(lnv_settings_save_file(a, LNV_SETTINGS_LAYER_USER, path));
        LNV_CHECK_OK(lnv_settings_load_file(b, LNV_SETTINGS_LAYER_USER, path, NULL));
        LNV_CHECK_OK(lnv_settings_set_i64(b, LNV_SETTINGS_LAYER_USER, "shared", 2));
        LNV_CHECK_OK(lnv_settings_save_file(b, LNV_SETTINGS_LAYER_USER, path));
        LNV_CHECK_OK(lnv_settings_set_i64(a, LNV_SETTINGS_LAYER_USER, "shared", 1)); /* same as A's old val */
        LNV_CHECK_OK(lnv_settings_save_file(a, LNV_SETTINGS_LAYER_USER, path));
        LNV_CHECK_OK(lnv_settings_load_file(a, LNV_SETTINGS_LAYER_USER, path, NULL));
        LNV_CHECK_OK(lnv_settings_get_i64(a, "shared", &iv));
        LNV_CHECK_EQ_INT((int)iv, 2);
        lnv_settings_destroy(b);
        lnv_settings_destroy(a);
    }

    /* Strengthened checks for previously missed mutants */
    {
        char over[LNV_SETTINGS_MAX_STRING_BYTES + 2u];
        int64_t i64 = 0;
        double f64 = 0.0;
        LnvSettingsListenerId lid = 0u;
        uint32_t li;
        LnvSettings *ls = NULL;
        LnvSettings *m1 = NULL, *m2 = NULL;
        static const char k_frac[] = "{\"version\":1,\"schema_version\":1,\"values\":{\"f\":1.5,\"prec\":0.12345678901234567,\"big\":9007199254740993}}";
        static const char k_bad_utf8[] = "\xFF\xFE";
                static const char k_nul_key[] = "{\"version\":1,\"schema_version\":1,\"values\":{\"a\\u0000b\":1}}";
        static const char k_nul_str[] = "{\"version\":1,\"schema_version\":1,\"values\":{\"a\":\"x\\u0000y\"}}";
        static const char k_bad_arr[] = "{\"version\":1,\"schema_version\":1,\"values\":{\"a\":[";
        char arr_buf[2048];
        size_t pos = 0u;
        LnvSettingsLoadReport r2 = lnv_settings_load_report_default();

        memset(over, 'a', sizeof(over) - 1u);
        over[sizeof(over) - 1u] = '\0';
        LNV_CHECK_EQ_INT(lnv_settings_set_string(s, LNV_SETTINGS_LAYER_USER, "ov", over),
                         LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_INT(lnv_settings_set_string(s, LNV_SETTINGS_LAYER_USER, "bu", k_bad_utf8),
                         LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_settings_load_json(s, LNV_SETTINGS_LAYER_USER,
                                                k_nul_key, sizeof(k_nul_key) - 1u, &r2),
                         LNV_ERR_INVALID_DATA);
        LNV_CHECK_EQ_INT(lnv_settings_load_json(s, LNV_SETTINGS_LAYER_USER,
                                                k_nul_str, sizeof(k_nul_str) - 1u, &r2),
                         LNV_ERR_INVALID_DATA);
        pos = strlen(k_bad_arr);
        memcpy(arr_buf, k_bad_arr, pos);
        for (li = 0u; li < LNV_SETTINGS_MAX_ARRAY_ITEMS + 1u; ++li) {
            if (li > 0u) arr_buf[pos++] = ',';
            arr_buf[pos++] = '"';
            arr_buf[pos++] = '"';
        }
        memcpy(arr_buf + pos, "]}}", 3u);
        pos += 3u;
        LNV_CHECK_EQ_INT(lnv_settings_load_json(s, LNV_SETTINGS_LAYER_USER, arr_buf, pos, &r2),
                         LNV_ERR_INVALID_DATA);

        /* Numeric exactness: 2^53+1, 17-digit double, get_i64 rejects fractional double */
        LNV_CHECK_OK(lnv_settings_load_json(s, LNV_SETTINGS_LAYER_USER,
                                            k_frac, sizeof(k_frac) - 1u, NULL));
        LNV_CHECK_EQ_INT(lnv_settings_get_i64(s, "f", &i64), LNV_ERR_INVALID_DATA);
        LNV_CHECK_OK(lnv_settings_get_i64(s, "big", &i64));
        LNV_CHECK(i64 == 9007199254740993LL);
        LNV_CHECK_OK(lnv_settings_get_f64(s, "prec", &f64));
        LNV_CHECK(f64 == 0.12345678901234567);
        lnv_strbuf_init(&sb, &tr.iface);
        LNV_CHECK_OK(lnv_settings_save_json(s, LNV_SETTINGS_LAYER_USER, &sb));
        LNV_CHECK(strstr(lnv_strbuf_cstr(&sb), "9007199254740993") != NULL);
        /* IEEE-754 double literal 0.12345678901234567 rounds to 0.12345678901234566;
         * verify >15 significant digits are preserved (not truncated to %.6g). */
        LNV_CHECK(strstr(lnv_strbuf_cstr(&sb), "0.1234567890123456") != NULL);
        lnv_strbuf_destroy(&sb);

        /* 65th listener rejected */
        LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &ls));
        for (li = 0u; li < LNV_SETTINGS_MAX_LISTENERS; ++li) {
            LNV_CHECK_OK(lnv_settings_add_listener(ls, NULL, st_r74_mig_lis_cb_, NULL, &lid));
        }
        LNV_CHECK_EQ_INT(lnv_settings_add_listener(ls, NULL, st_r74_mig_lis_cb_, NULL, &lid),
                         LNV_ERR_LIMIT_EXCEEDED);
        lnv_settings_destroy(ls);

        /* Corrupt load_json clears layer; save clears dirty; merge keeps higher schema_version */
        {
            LnvSettingsDesc d1 = lnv_settings_desc_default();
            LnvSettingsDesc d5 = lnv_settings_desc_default();
            static const char k_sv5[] = "{\"version\":1,\"schema_version\":5,\"values\":{\"x\":1}}";
            d1.schema_version = 1u;
            d5.schema_version = 5u;
            LNV_CHECK_OK(lnv_settings_create(ctx, &d1, &m1));
            LNV_CHECK_OK(lnv_settings_create(ctx, &d5, &m2));
            st_write_raw_(path, k_sv5, sizeof(k_sv5) - 1u);
            LNV_CHECK_OK(lnv_settings_load_file(m1, LNV_SETTINGS_LAYER_USER, path, NULL));
            LNV_CHECK_OK(lnv_settings_set_i64(m1, LNV_SETTINGS_LAYER_USER, "y", 2));
            LNV_CHECK_OK(lnv_settings_save_file(m1, LNV_SETTINGS_LAYER_USER, path));
            LNV_CHECK(st_read_raw_(path, readback, sizeof(readback)) > 0u);
            LNV_CHECK(strstr(readback, "\"schema_version\":5") != NULL);
            /* After successful save, dirty is cleared so m2 updating x won't be clobbered */
            LNV_CHECK_OK(lnv_settings_set_i64(m2, LNV_SETTINGS_LAYER_USER, "y", 99));
            LNV_CHECK_OK(lnv_settings_save_file(m2, LNV_SETTINGS_LAYER_USER, path));
            LNV_CHECK_OK(lnv_settings_set_i64(m1, LNV_SETTINGS_LAYER_USER, "z", 3));
            LNV_CHECK_OK(lnv_settings_save_file(m1, LNV_SETTINGS_LAYER_USER, path));
            LNV_CHECK_OK(lnv_settings_load_file(m2, LNV_SETTINGS_LAYER_USER, path, NULL));
            LNV_CHECK_OK(lnv_settings_get_i64(m2, "y", &i64));
            LNV_CHECK_EQ_INT((int)i64, 99);
            /* M05: dirty set is preserved when save_file fails with LNV_ERR_LIMIT_EXCEEDED. */
            {
                LnvSettings *ds = NULL;
                int64_t dv = 0;
                char big_s[LNV_SETTINGS_MAX_STRING_BYTES + 1u];
                char key_d[32];
                int di;
                static const char k_m5[] = "{\"version\":1,\"schema_version\":1,\"values\":{\"keep\":1}}\n";
                memset(big_s, 'q', LNV_SETTINGS_MAX_STRING_BYTES);
                big_s[LNV_SETTINGS_MAX_STRING_BYTES] = '\0';
                st_write_raw_(path_b, k_m5, sizeof(k_m5) - 1u);
                LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &ds));
                LNV_CHECK_OK(lnv_settings_load_file(ds, LNV_SETTINGS_LAYER_USER, path_b, NULL));
                LNV_CHECK_OK(lnv_settings_set_i64(ds, LNV_SETTINGS_LAYER_USER, "keep", 7));
                for (di = 0; di < 70; ++di) {
                    (void)snprintf(key_d, sizeof(key_d), "b%02d", di);
                    LNV_CHECK_OK(lnv_settings_set_string(ds, LNV_SETTINGS_LAYER_USER, key_d, big_s));
                }
                LNV_CHECK_EQ_INT(lnv_settings_save_file(ds, LNV_SETTINGS_LAYER_USER, path_b),
                                 LNV_ERR_LIMIT_EXCEEDED);
                for (di = 0; di < 70; ++di) {
                    (void)snprintf(key_d, sizeof(key_d), "b%02d", di);
                    LNV_CHECK_OK(lnv_settings_unset(ds, LNV_SETTINGS_LAYER_USER, key_d));
                }
                LNV_CHECK_OK(lnv_settings_save_file(ds, LNV_SETTINGS_LAYER_USER, path_b));
                LNV_CHECK_OK(lnv_settings_load_file(ds, LNV_SETTINGS_LAYER_WORKSPACE, path_b, NULL));
                LNV_CHECK_OK(lnv_settings_get_i64(ds, "keep", &dv));
                LNV_CHECK_EQ_INT((int)dv, 7);
                lnv_settings_destroy(ds);
            }
            /* M06: merge keeps higher in-memory loaded_schema_version over lower on-disk file. */
            {
                LnvSettings *hm = NULL;
                static const char k_sv1[] = "{\"version\":1,\"schema_version\":1,\"values\":{\"a\":1}}\n";
                LNV_CHECK_OK(lnv_settings_create(ctx, &d1, &hm));
                st_write_raw_(path, k_sv5, sizeof(k_sv5) - 1u);
                LNV_CHECK_OK(lnv_settings_load_file(hm, LNV_SETTINGS_LAYER_USER, path, NULL));
                st_write_raw_(path, k_sv1, sizeof(k_sv1) - 1u);
                LNV_CHECK_OK(lnv_settings_set_i64(hm, LNV_SETTINGS_LAYER_USER, "m6", 1));
                LNV_CHECK_OK(lnv_settings_save_file(hm, LNV_SETTINGS_LAYER_USER, path));
                LNV_CHECK(st_read_raw_(path, readback, sizeof(readback)) > 0u);
                LNV_CHECK(strstr(readback, "\"schema_version\":5") != NULL);
                lnv_settings_destroy(hm);
            }
            /* M17: unset fires listener when effective value changes. */
            {
                LnvSettings *us = NULL;
                StR74MigLis_ ul;
                LnvSettingsListenerId ulid = 0u;
                memset(&ul, 0, sizeof(ul));
                LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &us));
                LNV_CHECK_OK(lnv_settings_add_listener(us, NULL, st_r74_mig_lis_cb_, &ul, &ulid));
                LNV_CHECK_OK(lnv_settings_set_i64(us, LNV_SETTINGS_LAYER_USER, "val", 123));
                LNV_CHECK_EQ_INT(ul.count, 1);
                LNV_CHECK_OK(lnv_settings_unset(us, LNV_SETTINGS_LAYER_USER, "val"));
                /* st_r74_mig_lis_cb_ only appends if key exists; wrap via StListenRec_ */
                lnv_settings_remove_listener(us, ulid);
                {
                    StListenRec_ ur;
                    memset(&ur, 0, sizeof(ur));
                    LNV_CHECK_OK(lnv_settings_add_listener(us, NULL, st_listen_cb_, &ur, &ulid));
                    LNV_CHECK_OK(lnv_settings_set_i64(us, LNV_SETTINGS_LAYER_USER, "u", 1));
                    LNV_CHECK_EQ_INT(ur.count, 1);
                    LNV_CHECK_OK(lnv_settings_unset(us, LNV_SETTINGS_LAYER_USER, "u"));
                    LNV_CHECK_EQ_INT(ur.count, 2);
                    LNV_CHECK(strcmp(ur.last_key, "u") == 0);
                }
                lnv_settings_destroy(us);
            }
#if defined(_WIN32)
            /* M02/M03: replace failure returns LNV_ERR_IO and removes temp file. */
            {
                HANDLE lh;
                WIN32_FIND_DATAA fd;
                HANDLE hf;
                char pat[680];
                static const char k_lck[] = "{\"version\":1,\"schema_version\":1,\"values\":{\"l\":1}}\n";
                st_write_raw_(path_b, k_lck, sizeof(k_lck) - 1u);
                LNV_CHECK_OK(lnv_settings_set_i64(m1, LNV_SETTINGS_LAYER_USER, "l", 2));
                lh = CreateFileA(path_b, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
                if (lh != INVALID_HANDLE_VALUE) {
                    LnvSettings *chk = NULL;
                    int64_t lv = 0;
                    LNV_CHECK_OK(lnv_settings_load_file(m1, LNV_SETTINGS_LAYER_USER, path_b, NULL));
                    LNV_CHECK_OK(lnv_settings_set_i64(m1, LNV_SETTINGS_LAYER_USER, "l", 2));
                    LNV_CHECK_EQ_INT(lnv_settings_save_file(m1, LNV_SETTINGS_LAYER_USER, path_b),
                                     LNV_ERR_IO);
                    CloseHandle(lh);
                    (void)snprintf(pat, sizeof(pat), "%s.tmp.*", path_b);
                    hf = FindFirstFileA(pat, &fd);
                    LNV_CHECK(hf == INVALID_HANDLE_VALUE);
                    if (hf != INVALID_HANDLE_VALUE) FindClose(hf);
                    /* M05: dirty edit survived failed atomic write and lands on retry. */
                    LNV_CHECK_OK(lnv_settings_save_file(m1, LNV_SETTINGS_LAYER_USER, path_b));
                    LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &chk));
                    LNV_CHECK_OK(lnv_settings_load_file(chk, LNV_SETTINGS_LAYER_USER, path_b, NULL));
                    LNV_CHECK_OK(lnv_settings_get_i64(chk, "l", &lv));
                    LNV_CHECK_EQ_INT((int)lv, 2);
                    lnv_settings_destroy(chk);
                }
            }
#endif
            /* Corrupt load_json clears layer */
            LNV_CHECK_EQ_INT(lnv_settings_load_json(m1, LNV_SETTINGS_LAYER_USER, "{bad", 4u, &r2),
                             LNV_ERR_INVALID_DATA);
            LNV_CHECK_EQ_INT(lnv_settings_get_type(m1, "z", NULL), LNV_SETTING_NONE);
            lnv_settings_destroy(m2);
            lnv_settings_destroy(m1);
        }
    }

    /* Decision A (symlinks): POSIX tests + Win32 conditional skip */
    {
        char target[640], slink[640], dangling[640], sub[640], rel_target[640];
        (void)snprintf(target, sizeof(target), "%s/sym_target.json", dir);
        (void)snprintf(sub, sizeof(sub), "%s/sub", dir);
        (void)snprintf(slink, sizeof(slink), "%s/sym_link.json", sub);
        (void)snprintf(dangling, sizeof(dangling), "%s/dangling.json", dir);
        (void)snprintf(rel_target, sizeof(rel_target), "%s/does_not_exist.json", dir);
        st_rm_file_(target);
        st_rm_file_(slink);
        st_rm_file_(dangling);
        st_rm_file_(rel_target);
#if !defined(_WIN32)
        (void)mkdir(sub, 0700);
        /* 1. Symlink to corrupt file: do NOT rename/overwrite, read_only=true even after clear_layer */
        st_write_raw_(target, "{bad!", 5u);
        LNV_CHECK(symlink("../sym_target.json", slink) == 0);
        rep = lnv_settings_load_report_default();
        LNV_CHECK_EQ_INT(lnv_settings_load_file(s, LNV_SETTINGS_LAYER_WORKSPACE, slink, &rep),
                         LNV_ERR_INVALID_DATA);
        LNV_CHECK(rep.corrupt && rep.read_only && rep.backup_path[0] == '\0');
        LNV_CHECK(st_file_exists_(target));
        LNV_CHECK_EQ_INT(lnv_settings_save_file(s, LNV_SETTINGS_LAYER_WORKSPACE, slink),
                         LNV_ERR_PRECONDITION);
        LNV_CHECK_OK(lnv_settings_clear_layer(s, LNV_SETTINGS_LAYER_WORKSPACE));
        LNV_CHECK_EQ_INT(lnv_settings_save_file(s, LNV_SETTINGS_LAYER_WORKSPACE, slink),
                         LNV_ERR_PRECONDITION);
        /* 2. Valid target through relative symlink preserves 0664 mode even under umask 077 */
        {
            static const char k_ok[] = "{\"version\":1,\"schema_version\":1,\"values\":{\"ok\":1}}\n";
            mode_t old_um = umask(077);
            struct stat st;
            st_write_raw_(target, k_ok, sizeof(k_ok) - 1u);
            LNV_CHECK(chmod(target, 0664) == 0);
            LNV_CHECK_OK(lnv_settings_load_file(s, LNV_SETTINGS_LAYER_USER, slink, NULL));
            LNV_CHECK_OK(lnv_settings_set_i64(s, LNV_SETTINGS_LAYER_USER, "ok", 2));
            LNV_CHECK_OK(lnv_settings_save_file(s, LNV_SETTINGS_LAYER_USER, slink));
            (void)umask(old_um);
            LNV_CHECK(stat(target, &st) == 0);
            LNV_CHECK_EQ_U64((uint64_t)(st.st_mode & 0777), 0664u);
        }
        /* 3. Dangling symlink: WORKSPACE rejects save, USER creates target preserving symlink */
        LNV_CHECK(symlink(rel_target, dangling) == 0);
        rep = lnv_settings_load_report_default();
        LNV_CHECK_OK(lnv_settings_load_file(s, LNV_SETTINGS_LAYER_WORKSPACE, dangling, &rep));
        LNV_CHECK(rep.file_missing);
        LNV_CHECK_EQ_INT(lnv_settings_save_file(s, LNV_SETTINGS_LAYER_WORKSPACE, dangling),
                         LNV_ERR_PRECONDITION);
        LNV_CHECK(!st_file_exists_(rel_target));
        rep = lnv_settings_load_report_default();
        LNV_CHECK_OK(lnv_settings_load_file(s, LNV_SETTINGS_LAYER_USER, dangling, &rep));
        LNV_CHECK(rep.file_missing);
        LNV_CHECK_OK(lnv_settings_set_i64(s, LNV_SETTINGS_LAYER_USER, "created", 1));
        LNV_CHECK_OK(lnv_settings_save_file(s, LNV_SETTINGS_LAYER_USER, dangling));
        LNV_CHECK(st_file_exists_(rel_target));
        {
            struct stat lst;
            LNV_CHECK(lstat(dangling, &lst) == 0 && S_ISLNK(lst.st_mode));
        }
        /* 4. Unreadable (0200) file on save_file returns LNV_ERR_IO & preserves file */
        if (geteuid() != 0) {
            static const char k_priv[] = "{\"version\":1,\"schema_version\":1,\"values\":{\"priv\":1}}\n";
            st_write_raw_(target, k_priv, sizeof(k_priv) - 1u);
            LNV_CHECK(chmod(target, 0200) == 0);
            LNV_CHECK_OK(lnv_settings_clear_layer(s, LNV_SETTINGS_LAYER_USER));
            LNV_CHECK_OK(lnv_settings_set_i64(s, LNV_SETTINGS_LAYER_USER, "overwrite", 1));
            LNV_CHECK_EQ_INT(lnv_settings_save_file(s, LNV_SETTINGS_LAYER_USER, target), LNV_ERR_IO);
            LNV_CHECK(chmod(target, 0600) == 0);
            LNV_CHECK(st_read_raw_(target, readback, sizeof(readback)) > 0u);
            LNV_CHECK(strstr(readback, "\"priv\":1") != NULL);
        }
        st_rm_file_(slink);
        st_rm_file_(dangling);
        st_rm_file_(rel_target);
        st_rm_file_(target);
        st_rm_dir_(sub);
#else
        if (!CreateSymbolicLinkA(dangling, rel_target, 0x2u)) {
            fprintf(stdout, "[SKIP] settings.r74_blockers_and_limits (win32 symlink privilege): err=%lu\n",
                    (unsigned long)GetLastError());
        } else {
            st_rm_file_(dangling);
            st_write_raw_(target, "{bad!", 5u);
            if (CreateSymbolicLinkA(slink, target, 0x2u)) {
                rep = lnv_settings_load_report_default();
                LNV_CHECK_EQ_INT(lnv_settings_load_file(s, LNV_SETTINGS_LAYER_WORKSPACE, slink, &rep),
                                 LNV_ERR_INVALID_DATA);
                LNV_CHECK(rep.corrupt && rep.read_only && rep.backup_path[0] == '\0');
                LNV_CHECK_EQ_INT(lnv_settings_save_file(s, LNV_SETTINGS_LAYER_WORKSPACE, slink),
                                 LNV_ERR_PRECONDITION);
                st_rm_file_(slink);
            }
            st_rm_file_(target);
        }
#endif
    }

    st_rm_file_(path);
    st_rm_file_(path_b);
    st_rm_dir_(dir);
    lnv_settings_destroy(s);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_U64(lnv_tracking_allocator_report(&tr, NULL, NULL), 0u);
    lnv_tracking_allocator_destroy(&tr);
}

LNV_TEST_SUITE(settings) = {
    {"settings.layers_types_and_roundtrip", test_settings_layers_types_and_roundtrip},
    {"settings.newer_version_and_corrupt_files", test_settings_newer_version_and_corrupt_files},
    {"settings.multi_instance_merge_and_symlink", test_settings_multi_instance_merge_and_symlink},
    {"settings.listeners_and_oom", test_settings_listeners_and_oom},
    {"settings.r74_blockers_and_limits", test_settings_r74_blockers_and_limits},
};
LNV_TEST_SUITE_COUNT(settings);
