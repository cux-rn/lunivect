/*
 * Lunivect unit tests - LnvSettings three-layer atomic settings store (RFC-0028 §7).
 * SPDX-License-Identifier: MIT
 */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#  define _POSIX_C_SOURCE 200809L
#endif
#include "files_fixture.h"
#include "lnv_test.h"
#include "settings_faults.h"
#include "lunivect/core.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#else
#  include <dirent.h>
#  include <errno.h>
#  include <fcntl.h>
#  include <signal.h>
#  include <sys/resource.h>
#  include <sys/stat.h>
#  include <sys/wait.h>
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
    (void)snprintf(out, cap, LNV_TEST_TEMP "/lnv_settings_%s_%ld", tag, (long)getpid());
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

/* Removes the directory and the backups (`*.corrupt.*`) that were left in it. */
static void st_rm_dir_(const char *path)
{
    char file[1024];
#if defined(_WIN32)
    WIN32_FIND_DATAA fd;
    HANDLE h;
    (void)snprintf(file, sizeof(file), "%s\\*.corrupt.*", path);
    h = FindFirstFileA(file, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            (void)snprintf(file, sizeof(file), "%s\\%s", path, fd.cFileName);
            (void)DeleteFileA(file);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    (void)RemoveDirectoryA(path);
#else
    DIR *d = opendir(path);
    if (d != NULL) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            if (strstr(e->d_name, ".corrupt.") == NULL) continue;
            (void)snprintf(file, sizeof(file), "%s/%s", path, e->d_name);
            (void)unlink(file);
        }
        closedir(d);
    }
    (void)rmdir(path);
#endif
}

static void st_mk_dir_(const char *path)
{
#if defined(_WIN32)
    LNV_CHECK(CreateDirectoryA(path, NULL));
#else
    LNV_CHECK(mkdir(path, 0700) == 0);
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

static bool st_has_(const char *path, const char *text)
{
    char raw[4096];
    return st_read_raw_(path, raw, sizeof(raw)) > 0u && strstr(raw, text) != NULL;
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
        LNV_CHECK(rep.corrupt && !rep.fell_back_to_defaults && !rep.newer_version);
        LNV_CHECK_EQ_INT(lnv_settings_load_json(s, LNV_SETTINGS_LAYER_USER,
                                                k_obj, sizeof(k_obj) - 1u, &rep),
                         LNV_ERR_INVALID_DATA);
        LNV_CHECK(rep.corrupt && !rep.fell_back_to_defaults);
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

static void st_r77_count_cb_(LnvSettings *s, const char *key, LnvSettingsLayer eff, void *user)
{
    LNV_UNUSED(s);
    LNV_UNUSED(key);
    LNV_UNUSED(eff);
    (*(int *)user)++;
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
            DIR *dp = opendir(dir);
            if (dp != NULL) {
                struct dirent *de;
                while ((de = readdir(dp)) != NULL) {
                    if (strncmp(de->d_name, "s.json.corrupt.", 15u) == 0) {
                        char bp[768];
                        char bdata[128];
                        size_t bn;
                        static const char k_exp[] = "{\"version\":1,\"schema_version\":1,\"values\":{\"a\":1,}}";
                        (void)snprintf(bp, sizeof(bp), "%s/%s", dir, de->d_name);
                        bn = st_read_raw_(bp, bdata, sizeof(bdata));
                        if (bn == sizeof(k_exp) - 1u && memcmp(bdata, k_exp, sizeof(k_exp) - 1u) == 0) {
                            found_bak = true;
                        }
                        st_rm_file_(bp);
                    }
                }
                closedir(dp);
            }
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
        /* B2: saving to another path merges live keys without dropping existing keys on disk. */
        LNV_CHECK(strstr(readback, "\"old\":1") != NULL);
        LNV_CHECK(strstr(readback, "\"x\":2") != NULL);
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
        int ncnt = 0;
        LnvSettingsListenerId lid = 0u;
        uint32_t fail_at;
        bool saw_oom = false;
        static const char k_new[] = "{\"version\":1,\"schema_version\":1,\"values\":{\"n1\":1,\"n2\":2,\"n3\":3}}";
        LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &ns));
        LNV_CHECK_OK(lnv_settings_add_listener(ns, NULL, st_r77_count_cb_, &ncnt, &lid));
        LNV_CHECK_OK(lnv_settings_set_i64(ns, LNV_SETTINGS_LAYER_USER, "orig", 9));
        for (fail_at = 1u; fail_at <= 25u; ++fail_at) {
            int64_t v = 0;
            int prev_cnt = ncnt;
            lnv_tracking_allocator_fail_after(&tr, (int64_t)fail_at);
            LnvResult rr = lnv_settings_load_json(ns, LNV_SETTINGS_LAYER_USER,
                                                  k_new, sizeof(k_new) - 1u, NULL);
            lnv_tracking_allocator_fail_after(&tr, -1);
            if (rr == LNV_ERR_OUT_OF_MEMORY) {
                saw_oom = true;
                LNV_CHECK_OK(lnv_settings_get_i64(ns, "orig", &v));
                LNV_CHECK_EQ_INT((int)v, 9);
                LNV_CHECK_EQ_INT(ncnt, prev_cnt);
            } else {
                LNV_CHECK_OK(rr);
                /* Must notify all 4 effective changes (orig removed + n1, n2, n3 added). */
                LNV_CHECK_EQ_INT(ncnt - prev_cnt, 4);
                LNV_CHECK_OK(lnv_settings_clear_layer(ns, LNV_SETTINGS_LAYER_USER));
                LNV_CHECK_OK(lnv_settings_set_i64(ns, LNV_SETTINGS_LAYER_USER, "orig", 9));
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
        { /* the look at the version of a format that cannot be read passes the byte order mark as well */
            static const char k_v2[] = "\xEF\xBB\xBF{\"version\":2,\"x\":[[[[[[[[[[1]]]]]]]]]]}";
            LnvSettingsLoadReport rep2 = lnv_settings_load_report_default();
            LNV_CHECK_EQ_INT(lnv_settings_load_json(s, LNV_SETTINGS_LAYER_USER, k_v2, sizeof(k_v2) - 1u, &rep2), LNV_ERR_UNSUPPORTED);
            LNV_CHECK(rep2.newer_version && !rep2.corrupt);
            LNV_CHECK_OK(lnv_settings_load_json(s, LNV_SETTINGS_LAYER_USER, k_bom, sizeof(k_bom) - 1u, NULL));
        }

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
            /* B2: failed load_json leaves existing in-memory keys untouched. */
            LNV_CHECK_OK(lnv_settings_set_i64(m1, LNV_SETTINGS_LAYER_USER, "keep_after_bad", 99));
            LNV_CHECK_EQ_INT(lnv_settings_load_json(m1, LNV_SETTINGS_LAYER_USER, "{bad", 4u, &r2),
                             LNV_ERR_INVALID_DATA);
            LNV_CHECK_EQ_INT(lnv_settings_get_type(m1, "keep_after_bad", NULL), LNV_SETTING_INT64);
            lnv_settings_destroy(m2);
            lnv_settings_destroy(m1);
        }
    }

    /* Decision A (symlinks): POSIX tests + Win32 conditional skip */
    {
        char target[640], slink[768], dangling[640], sub[640], rel_target[640];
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
        (void)CreateDirectoryA(sub, NULL);
        if (!CreateSymbolicLinkA(dangling, rel_target, 0x2u)) {
            fprintf(stdout, "[SKIP] settings.r74_blockers_and_limits (win32 symlink privilege): err=%lu\n",
                    (unsigned long)GetLastError());
        } else {
            int way;
            /* WORKSPACE dangling symlink cannot create target file. */
            rep = lnv_settings_load_report_default();
            LNV_CHECK_OK(lnv_settings_load_file(s, LNV_SETTINGS_LAYER_WORKSPACE, dangling, &rep));
            LNV_CHECK(rep.file_missing);
            LNV_CHECK_EQ_INT(lnv_settings_save_file(s, LNV_SETTINGS_LAYER_WORKSPACE, dangling),
                             LNV_ERR_PRECONDITION);
            LNV_CHECK(!st_file_exists_(rel_target));
            st_rm_file_(dangling);
            /* USER: the target is made where the link says, and the link stays one; written absolute, and from the folder of the link. */
            for (way = 0; way < 2; ++way) {
                LNV_CHECK(CreateSymbolicLinkA(dangling, way == 0 ? rel_target : strrchr(rel_target, '/') + 1, 0x2u));
                rep = lnv_settings_load_report_default();
                LNV_CHECK_OK(lnv_settings_load_file(s, LNV_SETTINGS_LAYER_USER, dangling, &rep));
                LNV_CHECK(rep.file_missing);
                LNV_CHECK_OK(lnv_settings_set_i64(s, LNV_SETTINGS_LAYER_USER, "created", 1));
                LNV_CHECK_OK(lnv_settings_save_file(s, LNV_SETTINGS_LAYER_USER, dangling));
                LNV_CHECK(st_file_exists_(rel_target));
                LNV_CHECK((GetFileAttributesA(dangling) & FILE_ATTRIBUTE_REPARSE_POINT) != 0u);
                st_rm_file_(dangling);
                st_rm_file_(rel_target);
            }
            /* Corrupt target through symlink in subdir: never rename/overwrite. */
            st_write_raw_(target, "{bad!", 5u);
            LNV_CHECK(CreateSymbolicLinkA(slink, target, 0x2u));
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
            st_rm_file_(slink);
            st_rm_file_(target);
        }
        st_rm_dir_(sub);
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

typedef struct R77DestroyCtx_ {
    LnvSettings *target;
    bool armed;
    bool try_save;
    LnvResult save_res;
    uint32_t notify_count;
} R77DestroyCtx_;

static void r77_destroy_listener_(LnvSettings *s, const char *key, LnvSettingsLayer layer, void *user)
{
    R77DestroyCtx_ *c = (R77DestroyCtx_ *)user;
    LNV_UNUSED(key);
    LNV_UNUSED(layer);
    c->notify_count++;
    if (c->armed && c->target == s) {
        c->armed = false;
        lnv_settings_destroy(s);
    }
}

static LnvResult r77_destroy_migrate_(uint32_t from_v, LnvSettingsLayer layer, LnvSettings *s, void *user)
{
    R77DestroyCtx_ *c = (R77DestroyCtx_ *)user;
    LNV_UNUSED(from_v);
    LNV_UNUSED(layer);
    if (c->try_save) {
        c->save_res = lnv_settings_save_file(s, layer, "unused_during_migrate.json");
        return LNV_ERR_INVALID_DATA;
    }
    if (c->armed && c->target == s) {
        c->armed = false;
        lnv_settings_destroy(s);
    }
    return LNV_OK;
}

static void test_settings_r77_b2_regressions(void)
{
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvContextDesc cd;
    char dir[512], p_a[640], p_b[640], p_v2[640], raw[4096];
    LnvSettings *s = NULL;
    LnvSettingsLoadReport rep = lnv_settings_load_report_default();
    static const char k_base[] = "{\"version\":1,\"schema_version\":1,\"values\":{\"theme\":\"dark\",\"font\":14,\"zoom\":2}}\n";
    static const char k_repaired[] = "{\"version\":1,\"schema_version\":1,\"values\":{\"repaired\":123,\"keep\":true}}\n";
    static const char k_v2[] = "{\"version\":2,\"values\":{\"future\":1}}\n";

    lnv_tracking_allocator_init(&tr, NULL);
    cd = lnv_context_desc_default();
    cd.allocator = &tr.iface;
    LNV_CHECK_OK(lnv_context_create(&cd, &ctx));
    st_make_temp_dir_(dir, sizeof(dir), "lnv_st_r77");
    (void)snprintf(p_a, sizeof(p_a), "%s/a.json", dir);
    (void)snprintf(p_b, sizeof(p_b), "%s/b.json", dir);
    (void)snprintf(p_v2, sizeof(p_v2), "%s/v2.json", dir);

    /* 1. Load failure (IO) -> recover -> save merges without wiping disk! */
    st_write_raw_(p_a, k_base, sizeof(k_base) - 1u);
    LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &s));
#if defined(_WIN32)
    {
        HANDLE hlock = CreateFileA(p_a, GENERIC_READ, 0u, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (hlock != INVALID_HANDLE_VALUE) {
            LNV_CHECK_EQ_INT(lnv_settings_load_file(s, LNV_SETTINGS_LAYER_USER, p_a, NULL), LNV_ERR_IO);
            CloseHandle(hlock);
        }
    }
#else
    if (geteuid() != 0) {
        LNV_CHECK(chmod(p_a, 0200) == 0);
        LNV_CHECK_EQ_INT(lnv_settings_load_file(s, LNV_SETTINGS_LAYER_USER, p_a, NULL), LNV_ERR_IO);
        LNV_CHECK(chmod(p_a, 0600) == 0);
    }
#endif
    LNV_CHECK_OK(lnv_settings_set_i64(s, LNV_SETTINGS_LAYER_USER, "window_w", 1280));
    LNV_CHECK_OK(lnv_settings_save_file(s, LNV_SETTINGS_LAYER_USER, p_a));
    LNV_CHECK(st_read_raw_(p_a, raw, sizeof(raw)) > 0u);
    LNV_CHECK(strstr(raw, "\"theme\":\"dark\"") != NULL);
    LNV_CHECK(strstr(raw, "\"font\":14") != NULL);
    LNV_CHECK(strstr(raw, "\"window_w\":1280") != NULL);
    lnv_settings_destroy(s);

    /* 2. Load corrupt file -> user repairs file on disk -> save merges instead of wiping repaired file! */
    st_write_raw_(p_a, "{corrupt!", 9u);
    LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &s));
    LNV_CHECK_EQ_INT(lnv_settings_load_file(s, LNV_SETTINGS_LAYER_USER, p_a, &rep), LNV_ERR_INVALID_DATA);
    st_write_raw_(p_a, k_repaired, sizeof(k_repaired) - 1u);
    LNV_CHECK_OK(lnv_settings_set_i64(s, LNV_SETTINGS_LAYER_USER, "extra", 7));
    LNV_CHECK_OK(lnv_settings_save_file(s, LNV_SETTINGS_LAYER_USER, p_a));
    LNV_CHECK(st_read_raw_(p_a, raw, sizeof(raw)) > 0u);
    LNV_CHECK(strstr(raw, "\"repaired\":123") != NULL);
    LNV_CHECK(strstr(raw, "\"extra\":7") != NULL);
    lnv_settings_destroy(s);

    /* 3. Failed load_json leaves memory layer intact and does NOT replace disk file! */
    st_write_raw_(p_a, k_base, sizeof(k_base) - 1u);
    LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &s));
    LNV_CHECK_OK(lnv_settings_load_file(s, LNV_SETTINGS_LAYER_USER, p_a, NULL));
    LNV_CHECK_EQ_INT(lnv_settings_load_json(s, LNV_SETTINGS_LAYER_USER, "{oops", 5u, NULL), LNV_ERR_INVALID_DATA);
    {
        int64_t fz = 0;
        LNV_CHECK_OK(lnv_settings_get_i64(s, "font", &fz));
        LNV_CHECK_EQ_U64((uint64_t)fz, 14u);
    }
    LNV_CHECK_OK(lnv_settings_save_file(s, LNV_SETTINGS_LAYER_USER, p_a));
    LNV_CHECK(st_read_raw_(p_a, raw, sizeof(raw)) > 0u);
    LNV_CHECK(strstr(raw, "\"theme\":\"dark\"") != NULL);
    lnv_settings_destroy(s);

    /* 4. Decision D: rejected save to v2 file MUST NOT lock layer read-only! */
    st_write_raw_(p_a, k_base, sizeof(k_base) - 1u);
    st_write_raw_(p_v2, k_v2, sizeof(k_v2) - 1u);
    LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &s));
    LNV_CHECK_OK(lnv_settings_load_file(s, LNV_SETTINGS_LAYER_USER, p_a, NULL));
    LNV_CHECK_OK(lnv_settings_set_i64(s, LNV_SETTINGS_LAYER_USER, "x", 9));
    LNV_CHECK_EQ_INT(lnv_settings_save_file(s, LNV_SETTINGS_LAYER_USER, p_v2), LNV_ERR_PRECONDITION);
    LNV_CHECK_OK(lnv_settings_save_file(s, LNV_SETTINGS_LAYER_USER, p_a));
    LNV_CHECK_OK(lnv_settings_save_file(s, LNV_SETTINGS_LAYER_USER, p_b));
    LNV_CHECK(st_read_raw_(p_a, raw, sizeof(raw)) > 0u);
    LNV_CHECK(strstr(raw, "\"x\":9") != NULL);
    lnv_settings_destroy(s);

    /* 5. Load v2 -> clear_layer -> rejected save to v2 -> save to new path b STILL succeeds! */
    LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &s));
    LNV_CHECK_EQ_INT(lnv_settings_load_file(s, LNV_SETTINGS_LAYER_USER, p_v2, NULL), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_OK(lnv_settings_clear_layer(s, LNV_SETTINGS_LAYER_USER));
    LNV_CHECK_OK(lnv_settings_set_i64(s, LNV_SETTINGS_LAYER_USER, "y", 5));
    LNV_CHECK_EQ_INT(lnv_settings_save_file(s, LNV_SETTINGS_LAYER_USER, p_v2), LNV_ERR_PRECONDITION);
    LNV_CHECK_OK(lnv_settings_save_file(s, LNV_SETTINGS_LAYER_USER, p_b));
    lnv_settings_destroy(s);

    /* 6. Destroy inside callbacks (ASan checks no UAF on s->alloc after callback returns). */
    {
        R77DestroyCtx_ dctx;
        LnvSettingsListenerId lid = 0u;
        const char *arr[1] = {"hello"};
        memset(&dctx, 0, sizeof(dctx));
        LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &s));
        dctx.target = s;
        dctx.armed = true;
        LNV_CHECK_OK(lnv_settings_add_listener(s, NULL, r77_destroy_listener_, &dctx, &lid));
        LNV_CHECK_OK(lnv_settings_set_string_array(s, LNV_SETTINGS_LAYER_USER, "arr", arr, 1u));

        memset(&dctx, 0, sizeof(dctx));
        st_write_raw_(p_a, k_base, sizeof(k_base) - 1u);
        LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &s));
        dctx.target = s;
        dctx.armed = true;
        LNV_CHECK_OK(lnv_settings_add_listener(s, NULL, r77_destroy_listener_, &dctx, &lid));
        LNV_CHECK_OK(lnv_settings_load_file(s, LNV_SETTINGS_LAYER_USER, p_a, NULL));

        /* Destroy inside migrate callback */
        {
            LnvSettingsDesc md = lnv_settings_desc_default();
            memset(&dctx, 0, sizeof(dctx));
            md.schema_version = 2u;
            md.migrate = r77_destroy_migrate_;
            md.migrate_user = &dctx;
            LNV_CHECK_OK(lnv_settings_create(ctx, &md, &s));
            dctx.target = s;
            dctx.armed = true;
            LNV_CHECK_OK(lnv_settings_load_file(s, LNV_SETTINGS_LAYER_USER, p_a, NULL));
        }

        /* save_file inside migrate returns LNV_ERR_PRECONDITION; failed migrate sets report.read_only
         * AND still fires listener notifications for loaded keys. */
        {
            LnvSettingsDesc md = lnv_settings_desc_default();
            int ncnt = 0;
            LnvSettingsListenerId mlid = 0u;
            memset(&dctx, 0, sizeof(dctx));
            dctx.try_save = true;
            md.schema_version = 2u;
            md.migrate = r77_destroy_migrate_;
            md.migrate_user = &dctx;
            LNV_CHECK_OK(lnv_settings_create(ctx, &md, &s));
            LNV_CHECK_OK(lnv_settings_add_listener(s, "font", st_r77_count_cb_, &ncnt, &mlid));
            rep = lnv_settings_load_report_default();
            LNV_CHECK_EQ_INT(lnv_settings_load_file(s, LNV_SETTINGS_LAYER_USER, p_a, &rep),
                             LNV_ERR_INVALID_DATA);
            LNV_CHECK_EQ_INT(dctx.save_res, LNV_ERR_PRECONDITION);
            LNV_CHECK(rep.read_only);
            LNV_CHECK_EQ_INT(ncnt, 1);
            lnv_settings_destroy(s);
        }
    }

    /* 7. Extra B2 / R77 edge checks: out_report->size == 0, unset OOM, merge OOM, missing-dir + slash, rel path. */
    {
        LnvSettingsLoadReport zero_rep;
        LnvSettings *a = NULL, *b = NULL;
        char ndir[640], np_slash[704], np_norm[704];
        int64_t iv = 0;
        uint32_t fa;
        bool saw_unset_oom = false, saw_merge_oom = false;
        memset(&zero_rep, 0, sizeof(zero_rep));
        LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &a));
        LNV_CHECK_EQ_INT(lnv_settings_load_json(a, LNV_SETTINGS_LAYER_USER, "{}", 2u, &zero_rep),
                         LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_settings_load_file(a, LNV_SETTINGS_LAYER_USER, p_a, &zero_rep),
                         LNV_ERR_INVALID_ARGUMENT);

        /* unset OOM leaves key intact (load_json starts with empty dirty table so unset allocates). */
        {
            static const char k_u[] = "{\"version\":1,\"schema_version\":1,\"values\":{\"keep_u\":42}}";
            LNV_CHECK_OK(lnv_settings_load_json(a, LNV_SETTINGS_LAYER_USER, k_u, sizeof(k_u) - 1u, NULL));
        }
        for (fa = 1u; fa <= 6u; ++fa) {
            lnv_tracking_allocator_fail_after(&tr, (int64_t)fa);
            LnvResult ur = lnv_settings_unset(a, LNV_SETTINGS_LAYER_USER, "keep_u");
            lnv_tracking_allocator_fail_after(&tr, -1);
            if (ur == LNV_ERR_OUT_OF_MEMORY) {
                saw_unset_oom = true;
                LNV_CHECK_OK(lnv_settings_get_i64(a, "keep_u", &iv));
                LNV_CHECK_EQ_INT((int)iv, 42);
                break;
            }
        }
        LNV_CHECK(saw_unset_oom);
        lnv_settings_destroy(a);

        /* merge OOM on save_file returns OOM and leaves disk file untouched */
        st_write_raw_(p_a, k_base, sizeof(k_base) - 1u);
        LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &a));
        LNV_CHECK_OK(lnv_settings_load_file(a, LNV_SETTINGS_LAYER_USER, p_a, NULL));
        LNV_CHECK_OK(lnv_settings_set_i64(a, LNV_SETTINGS_LAYER_USER, "m_add", 100));
        for (fa = 1u; fa <= 24u; ++fa) {
            lnv_tracking_allocator_fail_after(&tr, (int64_t)fa);
            LnvResult sr = lnv_settings_save_file(a, LNV_SETTINGS_LAYER_USER, p_a);
            lnv_tracking_allocator_fail_after(&tr, -1);
            if (sr == LNV_ERR_OUT_OF_MEMORY) {
                saw_merge_oom = true;
                LNV_CHECK(st_read_raw_(p_a, raw, sizeof(raw)) > 0u);
                LNV_CHECK(strstr(raw, "\"theme\":\"dark\"") != NULL);
                LNV_CHECK(strstr(raw, "\"m_add\"") == NULL);
            } else {
                LNV_CHECK_OK(sr);
                break;
            }
        }
        LNV_CHECK(saw_merge_oom);
        lnv_settings_destroy(a);

        /* Missing directory at load -> create directory -> 2 instances save with mixed slash spelling */
        (void)snprintf(ndir, sizeof(ndir), "%s/late_dir", dir);
        (void)snprintf(np_slash, sizeof(np_slash), "%s/late.json", ndir);
        (void)snprintf(np_norm, sizeof(np_norm), "%s/./late.json", ndir);
        st_rm_file_(np_slash);
        st_rm_dir_(ndir);
        LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &a));
        LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &b));
        LNV_CHECK_OK(lnv_settings_load_file(a, LNV_SETTINGS_LAYER_USER, np_slash, NULL));
        LNV_CHECK_OK(lnv_settings_load_file(b, LNV_SETTINGS_LAYER_USER, np_norm, NULL));
#if defined(_WIN32)
        (void)CreateDirectoryA(ndir, NULL);
#else
        (void)mkdir(ndir, 0700);
#endif
        LNV_CHECK_OK(lnv_settings_set_i64(a, LNV_SETTINGS_LAYER_USER, "ka", 1));
        LNV_CHECK_OK(lnv_settings_save_file(a, LNV_SETTINGS_LAYER_USER, np_slash));
        LNV_CHECK_OK(lnv_settings_set_i64(b, LNV_SETTINGS_LAYER_USER, "kb", 2));
        LNV_CHECK_OK(lnv_settings_save_file(b, LNV_SETTINGS_LAYER_USER, np_norm));
        LNV_CHECK(st_read_raw_(np_slash, raw, sizeof(raw)) > 0u);
        LNV_CHECK(strstr(raw, "\"ka\":1") != NULL);
        LNV_CHECK(strstr(raw, "\"kb\":2") != NULL);
        lnv_settings_destroy(b);
        lnv_settings_destroy(a);
        st_rm_file_(np_slash);
        st_rm_dir_(ndir);

        /* Load-file OOM on missing file MUST return OOM rather than LNV_OK. */
        {
            bool saw_miss_oom = false;
            LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &a));
            for (fa = 1u; fa <= 8u; ++fa) {
                LnvSettingsLoadReport mr = lnv_settings_load_report_default();
                lnv_tracking_allocator_fail_after(&tr, (int64_t)fa);
                LnvResult lr = lnv_settings_load_file(a, LNV_SETTINGS_LAYER_USER, p_b, &mr);
                lnv_tracking_allocator_fail_after(&tr, -1);
                if (lr == LNV_ERR_OUT_OF_MEMORY) {
                    saw_miss_oom = true;
                    LNV_CHECK(!mr.file_missing);
                }
            }
            LNV_CHECK(saw_miss_oom);
            lnv_settings_destroy(a);
        }
    }

    st_rm_file_(p_a);
    st_rm_file_(p_b);
    st_rm_file_(p_v2);
    st_rm_dir_(dir);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_U64(lnv_tracking_allocator_report(&tr, NULL, NULL), 0u);
    lnv_tracking_allocator_destroy(&tr);
}

/* Randomized model test: without clear_layer/load_json, NO disk key disappears except via unset! */
static uint64_t r77_rng_(uint64_t *st)
{
    uint64_t x = *st;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    *st = x;
    return x * 2685821657736338717ULL;
}

static void test_settings_r77_b2_randomized_model(void)
{
#if defined(_WIN32)
    enum { NKEYS = 16, STEPS = 1000 }; /* flushing and renaming files is slow there: 20,000 take 76 s */
#else
    enum { NKEYS = 16, STEPS = 20000 };
#endif
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvContextDesc cd;
    char dir[512], p_main[640], p_main_dot[640], p_alt[640];
    LnvSettings *inst[2] = {NULL, NULL};
    /* Model of key presence on p_main (non-corrupted epoch) and explicit unset tombstones. */
    bool disk_has[NKEYS];
    bool saved_has[NKEYS];
    bool unset_on_main[2][NKEYS];
    char bound_tag[2]; /* 'm' = p_main, 'd' = p_main_dot, 'a' = p_alt, 0 = none */
    char key_names[NKEYS][16];
    uint64_t rng = 0xC0FFEE123456789BULL;
    uint32_t step;
    char saved_good[4096];
    size_t saved_good_len = 0u;
    bool disk_corrupt = false;
    bool disk_exists = false;
    uint32_t k;

    memset(disk_has, 0, sizeof(disk_has));
    memset(saved_has, 0, sizeof(saved_has));
    memset(unset_on_main, 0, sizeof(unset_on_main));
    bound_tag[0] = 0;
    bound_tag[1] = 0;
    for (k = 0u; k < NKEYS; ++k) {
        (void)snprintf(key_names[k], sizeof(key_names[k]), "k%u", (unsigned)k);
    }

    lnv_tracking_allocator_init(&tr, NULL);
    cd = lnv_context_desc_default();
    cd.allocator = &tr.iface;
    LNV_CHECK_OK(lnv_context_create(&cd, &ctx));
    st_make_temp_dir_(dir, sizeof(dir), "lnv_st_b2m");
    (void)snprintf(p_main, sizeof(p_main), "%s/main.json", dir);
    (void)snprintf(p_main_dot, sizeof(p_main_dot), "%s/./main.json", dir);
    (void)snprintf(p_alt, sizeof(p_alt), "%s/alt.json", dir);

    LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &inst[0]));
    LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &inst[1]));

    for (step = 0u; step < STEPS; ++step) {
        uint32_t who = (uint32_t)(r77_rng_(&rng) & 1u);
        uint32_t op = (uint32_t)(r77_rng_(&rng) % 100u);
        uint32_t ki = (uint32_t)(r77_rng_(&rng) % NKEYS);
        uint32_t pk = (uint32_t)(r77_rng_(&rng) % 10u);
        const char *use_path = (pk == 0u) ? p_alt : ((pk == 1u) ? p_main_dot : p_main);
        char use_tag = (pk == 0u) ? 'a' : ((pk == 1u) ? 'd' : 'm');
        bool is_main = (use_tag != 'a');

        if (op < 34u) {
            int64_t val = (int64_t)(r77_rng_(&rng) & 0xFFFFu);
            LNV_CHECK_OK(lnv_settings_set_i64(inst[who], LNV_SETTINGS_LAYER_USER, key_names[ki], val));
            unset_on_main[who][ki] = false;
        } else if (op < 44u) {
            LNV_CHECK_OK(lnv_settings_unset(inst[who], LNV_SETTINGS_LAYER_USER, key_names[ki]));
            unset_on_main[who][ki] = true;
        } else if (op < 68u) {
            bool was_corrupt = disk_corrupt;
            bool same_str = (bound_tag[who] == use_tag);
            LnvResult sr = lnv_settings_save_file(inst[who], LNV_SETTINGS_LAYER_USER, use_path);
            if (sr == LNV_OK) {
                if (is_main) {
                    LnvSettings *chk = NULL;
                    saved_good_len = st_read_raw_(p_main, saved_good, sizeof(saved_good));
                    disk_corrupt = false;
                    disk_exists = true;
                    LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &chk));
                    LNV_CHECK_OK(lnv_settings_load_file(chk, LNV_SETTINGS_LAYER_USER, p_main, NULL));
                    for (k = 0u; k < NKEYS; ++k) {
                        int64_t v = 0;
                        bool now_on_disk = (lnv_settings_get_i64(chk, key_names[k], &v) == LNV_OK);
                        if (!was_corrupt && disk_has[k] && !unset_on_main[who][k]) {
                            LNV_CHECK(now_on_disk);
                        }
                        disk_has[k] = now_on_disk;
                        saved_has[k] = now_on_disk;
                    }
                    lnv_settings_destroy(chk);
                }
                if (bound_tag[who] == 0 || same_str) {   /* anything else is an export */
                    bound_tag[who] = use_tag;
                    memset(unset_on_main[who], 0, sizeof(unset_on_main[who]));
                }
            }
        } else if (op < 84u) {
            bool was_corrupt = disk_corrupt;
            LnvResult lr = lnv_settings_load_file(inst[who], LNV_SETTINGS_LAYER_USER, use_path, NULL);
            if (is_main && was_corrupt && lr == LNV_ERR_INVALID_DATA) {
                disk_exists = false;
                disk_corrupt = false;
                memset(disk_has, 0, sizeof(disk_has));
            }
            if (bound_tag[who] != use_tag || lr == LNV_OK || lr == LNV_ERR_INVALID_DATA || lr == LNV_ERR_UNSUPPORTED) {
                memset(unset_on_main[who], 0, sizeof(unset_on_main[who]));
            }
            bound_tag[who] = use_tag;
        } else if (op < 88u && disk_exists && !disk_corrupt) {
            /* Move main -> alt -> main (simulate rename) and confirm no keys vanish. */
            if (rename(p_main, p_alt) == 0 && rename(p_alt, p_main) == 0) {
                saved_good_len = st_read_raw_(p_main, saved_good, sizeof(saved_good));
            }
        } else if (op < 93u && disk_exists && !disk_corrupt) {
            st_write_raw_(p_main, "{broken", 7u);
            disk_corrupt = true;
        } else if (op < 97u && disk_corrupt && saved_good_len > 0u) {
            st_write_raw_(p_main, saved_good, saved_good_len);
            disk_corrupt = false;
            memcpy(disk_has, saved_has, sizeof(disk_has));
        } else if (disk_exists && !disk_corrupt) {
#if defined(_WIN32)
            HANDLE hlock = CreateFileA(p_main, GENERIC_READ, 0u, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
            if (hlock != INVALID_HANDLE_VALUE) {
                (void)lnv_settings_load_file(inst[who], LNV_SETTINGS_LAYER_USER, use_path, NULL);
                CloseHandle(hlock);
                bound_tag[who] = use_tag;
            }
#else
            if (geteuid() != 0) {
                (void)chmod(p_main, 0200);
                (void)lnv_settings_load_file(inst[who], LNV_SETTINGS_LAYER_USER, use_path, NULL);
                (void)chmod(p_main, 0600);
                bound_tag[who] = use_tag;
            }
#endif
        }
    }

    lnv_settings_destroy(inst[0]);
    lnv_settings_destroy(inst[1]);
    st_rm_file_(p_main);
    st_rm_file_(p_alt);
    st_rm_dir_(dir);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_U64(lnv_tracking_allocator_report(&tr, NULL, NULL), 0u);
    lnv_tracking_allocator_destroy(&tr);
}

/* Saving to another file is an export: what was changed or unset still reaches the bound file. */
static void test_settings_export_keeps_changes(void)
{
    static const char k_a[] =
        "{\"version\":1,\"schema_version\":1,\"values\":{\"build_cmd\":\"make one\",\"keep\":1}}\n";
    static const char k_a2[] =
        "{\"version\":1,\"schema_version\":1,\"values\":{\"build_cmd\":\"make one\",\"keep\":2,\"other\":3}}\n";
    static const char k_b[] = "{\"version\":1,\"schema_version\":1,\"values\":{\"mine\":5}}\n";
    const LnvSettingsLayer U = LNV_SETTINGS_LAYER_USER;
    LnvContext *ctx = NULL;
    LnvSettings *s = NULL;
    char dir[512], p_a[640], p_dot[640], p_b[640];
    int mode;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    st_make_temp_dir_(dir, sizeof(dir), "export");
    (void)snprintf(p_a, sizeof(p_a), "%s/a.json", dir);
    (void)snprintf(p_dot, sizeof(p_dot), "%s/./a.json", dir);
    (void)snprintf(p_b, sizeof(p_b), "%s/b.json", dir);
    for (mode = 0; mode < 3; ++mode) {
        st_write_raw_(p_a, k_a, sizeof(k_a) - 1u);
        st_write_raw_(p_b, k_b, sizeof(k_b) - 1u);
        LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &s));
        LNV_CHECK_OK(lnv_settings_load_file(s, U, p_a, NULL));
        if (mode == 0) LNV_CHECK_OK(lnv_settings_save_file(s, U, p_b));   /* export, then reset a setting */
        LNV_CHECK_OK(lnv_settings_unset(s, U, "build_cmd"));
        if (mode == 1) LNV_CHECK_OK(lnv_settings_save_file(s, U, p_b));   /* reset it, then export */
        if (mode == 2) {                                                  /* the same file, spelled differently */
            LNV_CHECK_OK(lnv_settings_save_file(s, U, p_dot));
            LNV_CHECK(!st_has_(p_a, "build_cmd"));
        } else {
            LNV_CHECK(st_has_(p_b, "\"mine\":5") && st_has_(p_b, "\"keep\":1"));
            LNV_CHECK(st_has_(p_b, "build_cmd") == (mode == 0));
            st_write_raw_(p_a, k_a2, sizeof(k_a2) - 1u);                  /* another instance saves meanwhile */
        }
        LNV_CHECK_OK(lnv_settings_save_file(s, U, p_a));
        LNV_CHECK(!st_has_(p_a, "build_cmd"));
        /* Only the change was written: the export did not turn it into a save of every key. */
        if (mode != 2) LNV_CHECK(st_has_(p_a, "\"keep\":2") && st_has_(p_a, "\"other\":3"));
        lnv_settings_destroy(s);
    }
    /* A pending replacement survives an export, too, and ends with the save to the bound file. */
    st_write_raw_(p_a, k_a, sizeof(k_a) - 1u);
    LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &s));
    LNV_CHECK_OK(lnv_settings_load_file(s, U, p_a, NULL));
    LNV_CHECK_OK(lnv_settings_clear_layer(s, U));
    LNV_CHECK_OK(lnv_settings_set_i64(s, U, "fresh", 1));
    LNV_CHECK_OK(lnv_settings_save_file(s, U, p_b));
    LNV_CHECK_OK(lnv_settings_save_file(s, U, p_a));
    LNV_CHECK(st_has_(p_a, "fresh") && !st_has_(p_a, "keep"));
    st_write_raw_(p_a, k_a2, sizeof(k_a2) - 1u);
    LNV_CHECK_OK(lnv_settings_set_i64(s, U, "fresh", 2));
    LNV_CHECK_OK(lnv_settings_save_file(s, U, p_a));
    LNV_CHECK(st_has_(p_a, "\"fresh\":2") && st_has_(p_a, "other"));
    lnv_settings_destroy(s);

    st_rm_file_(p_a);
    st_rm_file_(p_b);
    st_rm_dir_(dir);
    lnv_context_destroy(ctx);
}

/* [KI-1202] Whole-layer replacement applies only to the bound path (or the first save when
 * unbound); exporting to another file always merges, keeping its other keys and higher schema_version. */
static void test_settings_export_merges_after_replace(void)
{
    static const char k_a[] =
        "{\"version\":1,\"schema_version\":1,\"values\":{\"old_a\":1,\"keep\":2}}\n";
    static const char k_b_hi[] =
        "{\"version\":1,\"schema_version\":5,\"values\":{\"mine\":5,\"drop_me\":9,\"fresh\":0}}\n";
    static const char k_b_lo[] =
        "{\"version\":1,\"schema_version\":2,\"values\":{\"mine\":5,\"drop_me\":9}}\n";
    static const char k_imp[] =
        "{\"version\":1,\"schema_version\":4,\"values\":{\"from_json\":7}}\n";
    const LnvSettingsLayer U = LNV_SETTINGS_LAYER_USER;
    LnvContext *ctx = NULL;
    LnvSettings *s = NULL;
    FilesFolder f;
    const char *p_a, *p_b;

    LNV_REQUIRE(files_folder_begin(&f, "expmrg"));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    p_a = files_in(&f, "a.json");
    p_b = files_in(&f, "b.json");

    /* 1. Bound to a.json -> clear_layer -> export to b.json merges; later save to a.json still replaces. */
    LNV_CHECK(files_write(p_a, k_a, sizeof(k_a) - 1u));
    LNV_CHECK(files_write(p_b, k_b_hi, sizeof(k_b_hi) - 1u));
    LNV_REQUIRE(lnv_settings_create(ctx, NULL, &s) == LNV_OK);
    LNV_CHECK_OK(lnv_settings_load_file(s, U, p_a, NULL));
    LNV_CHECK_OK(lnv_settings_clear_layer(s, U));
    LNV_CHECK_OK(lnv_settings_set_i64(s, U, "fresh", 1));
    LNV_CHECK_OK(lnv_settings_unset(s, U, "drop_me"));
    LNV_CHECK_OK(lnv_settings_save_file(s, U, p_b));
    LNV_CHECK(st_has_(p_b, "\"mine\":5"));
    LNV_CHECK(st_has_(p_b, "\"fresh\":1"));
    LNV_CHECK(!st_has_(p_b, "drop_me"));
    LNV_CHECK(st_has_(p_b, "\"schema_version\":5"));
    /* Pending replace on a.json survived export, and a.json did not inherit b.json's schema_version. */
    LNV_CHECK_OK(lnv_settings_save_file(s, U, p_a));
    LNV_CHECK(st_has_(p_a, "\"fresh\":1") && !st_has_(p_a, "old_a") && !st_has_(p_a, "keep"));
    LNV_CHECK(st_has_(p_a, "\"schema_version\":1"));
    lnv_settings_destroy(s);

    /* 2. Bound to a.json -> load_json (schema_version 4) -> export to b.json (schema_version 2) merges and keeps max(4, 2). */
    LNV_CHECK(files_write(p_a, k_a, sizeof(k_a) - 1u));
    LNV_CHECK(files_write(p_b, k_b_lo, sizeof(k_b_lo) - 1u));
    LNV_REQUIRE(lnv_settings_create(ctx, NULL, &s) == LNV_OK);
    LNV_CHECK_OK(lnv_settings_load_file(s, U, p_a, NULL));
    LNV_CHECK_OK(lnv_settings_load_json(s, U, k_imp, sizeof(k_imp) - 1u, NULL));
    LNV_CHECK_OK(lnv_settings_unset(s, U, "drop_me"));
    LNV_CHECK_OK(lnv_settings_save_file(s, U, p_b));
    LNV_CHECK(st_has_(p_b, "\"mine\":5"));
    LNV_CHECK(st_has_(p_b, "\"from_json\":7"));
    LNV_CHECK(!st_has_(p_b, "drop_me"));
    LNV_CHECK(st_has_(p_b, "\"schema_version\":4"));
    /* Saving to bound a.json replaces it with the imported layer. */
    LNV_CHECK_OK(lnv_settings_save_file(s, U, p_a));
    LNV_CHECK(st_has_(p_a, "\"from_json\":7") && !st_has_(p_a, "old_a") && !st_has_(p_a, "keep"));
    LNV_CHECK(st_has_(p_a, "\"schema_version\":4"));
    lnv_settings_destroy(s);

    /* 3. Unbound layer -> clear_layer / load_json -> first save counts as bound path and replaces target. */
    LNV_CHECK(files_write(p_b, k_b_hi, sizeof(k_b_hi) - 1u));
    LNV_REQUIRE(lnv_settings_create(ctx, NULL, &s) == LNV_OK);
    LNV_CHECK_OK(lnv_settings_clear_layer(s, U));
    LNV_CHECK_OK(lnv_settings_set_i64(s, U, "only", 3));
    LNV_CHECK_OK(lnv_settings_save_file(s, U, p_b));
    LNV_CHECK(st_has_(p_b, "\"only\":3") && !st_has_(p_b, "mine") && st_has_(p_b, "\"schema_version\":1"));
    lnv_settings_destroy(s);

    LNV_CHECK(files_write(p_b, k_b_hi, sizeof(k_b_hi) - 1u));
    LNV_REQUIRE(lnv_settings_create(ctx, NULL, &s) == LNV_OK);
    LNV_CHECK_OK(lnv_settings_load_json(s, U, k_imp, sizeof(k_imp) - 1u, NULL));
    LNV_CHECK_OK(lnv_settings_save_file(s, U, p_b));
    LNV_CHECK(st_has_(p_b, "\"from_json\":7") && !st_has_(p_b, "mine") && st_has_(p_b, "\"schema_version\":4"));
    lnv_settings_destroy(s);

    lnv_context_destroy(ctx);
    files_folder_end(&f);
}

/* A file that could not be read: a failed reload keeps the layer, another project's file empties it. */
static void test_settings_unread_file(void)
{
    static const char k_one[] =
        "{\"version\":1,\"schema_version\":1,\"values\":{\"build_cmd\":\"make one\",\"project\":\"one\"}}\n";
    static const char k_one2[] =
        "{\"version\":1,\"schema_version\":1,\"values\":{\"project\":\"one\",\"late\":7}}\n";
    static const char k_two[] = "{\"version\":1,\"schema_version\":1,\"values\":{\"project\":\"two\",\"own\":2}}\n";
    const LnvSettingsLayer W = LNV_SETTINGS_LAYER_WORKSPACE;
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvSettings *s = NULL;
    LnvSettingsListenerId lid = 0u;
    LnvSettingsLoadReport rep;
    char dir[512], p_a[640], p_b[640], buf[32];
    int count = 0, cleared;

    lnv_tracking_allocator_init(&tr, NULL);
    cd.allocator = &tr.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    st_make_temp_dir_(dir, sizeof(dir), "unread");
    (void)snprintf(p_a, sizeof(p_a), "%s/a.json", dir);
    (void)snprintf(p_b, sizeof(p_b), "%s/b.json", dir);

    /* Reading a directory fails on every system, for every user. */
    st_write_raw_(p_a, k_one, sizeof(k_one) - 1u);
    st_mk_dir_(p_b);
    LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &s));
    LNV_CHECK_OK(lnv_settings_load_file(s, W, p_a, NULL));
    LNV_CHECK_OK(lnv_settings_add_listener(s, NULL, st_r77_count_cb_, &count, &lid));
    st_rm_file_(p_a);
    st_mk_dir_(p_a);
    rep = lnv_settings_load_report_default();
    LNV_CHECK_EQ_INT(lnv_settings_load_file(s, W, p_a, &rep), LNV_ERR_IO);
    LNV_CHECK(!rep.fell_back_to_defaults && count == 0);
    LNV_CHECK_OK(lnv_settings_get_string(s, "project", buf, sizeof(buf), NULL));
    LNV_CHECK_EQ_INT(lnv_settings_load_file(s, W, p_b, &rep), LNV_ERR_IO);
    LNV_CHECK(rep.fell_back_to_defaults && count == 2);
    LNV_CHECK_EQ_INT(lnv_settings_get_string(s, "project", buf, sizeof(buf), NULL), LNV_ERR_NOT_FOUND);
    st_rm_dir_(p_b);
    st_write_raw_(p_b, k_two, sizeof(k_two) - 1u);
    LNV_CHECK_OK(lnv_settings_set_i64(s, W, "tab", 2));
    LNV_CHECK_OK(lnv_settings_save_file(s, W, p_b));
    LNV_CHECK(st_has_(p_b, "\"two\"") && st_has_(p_b, "own") && st_has_(p_b, "tab") && !st_has_(p_b, "build_cmd"));
    lnv_settings_destroy(s);
    st_rm_dir_(p_a);

    /* Cleared, then reloading the same file fails: its keys were never seen, so they must stay. */
    st_write_raw_(p_a, k_one, sizeof(k_one) - 1u);
    LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &s));
    LNV_CHECK_OK(lnv_settings_load_file(s, W, p_a, NULL));
    LNV_CHECK_OK(lnv_settings_clear_layer(s, W));
    st_rm_file_(p_a);
    st_mk_dir_(p_a);
    LNV_CHECK_EQ_INT(lnv_settings_load_file(s, W, p_a, NULL), LNV_ERR_IO);
    st_rm_dir_(p_a);
    st_write_raw_(p_a, k_one2, sizeof(k_one2) - 1u);
    LNV_CHECK_OK(lnv_settings_set_i64(s, W, "tab", 2));
    LNV_CHECK_OK(lnv_settings_save_file(s, W, p_a));
    LNV_CHECK(st_has_(p_a, "late") && st_has_(p_a, "tab"));
    lnv_settings_destroy(s);

    /* A document that cannot be imported does not turn the next save into a replacement. */
    st_write_raw_(p_a, k_one, sizeof(k_one) - 1u);
    LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &s));
    LNV_CHECK_OK(lnv_settings_load_file(s, W, p_a, NULL));
    st_write_raw_(p_a, k_one2, sizeof(k_one2) - 1u);
    LNV_CHECK_EQ_INT(lnv_settings_load_json(s, W, "{oops", 5u, NULL), LNV_ERR_INVALID_DATA);
    LNV_CHECK_OK(lnv_settings_save_file(s, W, p_a));
    LNV_CHECK(st_has_(p_a, "late"));
    lnv_settings_destroy(s);

    /* Out of memory at every point of opening another project. */
    for (cleared = 0; cleared < 2; ++cleared) {
        LnvResult r = LNV_ERR_OUT_OF_MEMORY;
        int64_t n;
        for (n = 0; n < 200 && r != LNV_OK; ++n) {
            st_write_raw_(p_a, k_one, sizeof(k_one) - 1u);
            st_write_raw_(p_b, k_two, sizeof(k_two) - 1u);
            LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &s));
            LNV_CHECK_OK(lnv_settings_load_file(s, W, p_a, NULL));
            if (cleared != 0) LNV_CHECK_OK(lnv_settings_clear_layer(s, W));
            lnv_tracking_allocator_fail_after(&tr, n);
            r = lnv_settings_load_file(s, W, p_b, NULL);
            lnv_tracking_allocator_fail_after(&tr, -1);
            if (r != LNV_OK) {
                LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
                LNV_CHECK_EQ_INT(lnv_settings_get_string(s, "project", buf, sizeof(buf), NULL), LNV_ERR_NOT_FOUND);
            }
            LNV_CHECK_OK(lnv_settings_set_i64(s, W, "tab", 2));
            LNV_CHECK_OK(lnv_settings_save_file(s, W, p_b));
            LNV_CHECK(st_has_(p_b, "\"two\"") && st_has_(p_b, "own") && st_has_(p_b, "tab") &&
                      !st_has_(p_b, "build_cmd"));
            lnv_settings_destroy(s);
        }
        LNV_CHECK_OK(r);
        LNV_CHECK(n > 10);
    }

    st_rm_file_(p_a);
    st_rm_file_(p_b);
    st_rm_dir_(dir);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_U64(lnv_tracking_allocator_report(&tr, NULL, NULL), 0u);
    lnv_tracking_allocator_destroy(&tr);
}

/* Saving over a corrupt file: until the new content is safe on disk, the old one keeps its name. */
static void test_settings_corrupt_file_stays_until_written(void)
{
    static const char k_ok[] = "{\"version\":1,\"schema_version\":1,\"values\":{\"a\":1}}\n";
    const LnvSettingsLayer U = LNV_SETTINGS_LAYER_USER;
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvSettings *s = NULL;
    LnvResult r = LNV_ERR_OUT_OF_MEMORY;
    char dir[512], p_a[640];
    int64_t n;

    lnv_tracking_allocator_init(&tr, NULL);
    cd.allocator = &tr.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    st_make_temp_dir_(dir, sizeof(dir), "corrupt");
    (void)snprintf(p_a, sizeof(p_a), "%s/a.json", dir);
    st_write_raw_(p_a, k_ok, sizeof(k_ok) - 1u);
    LNV_CHECK_OK(lnv_settings_create(ctx, NULL, &s));
    LNV_CHECK_OK(lnv_settings_load_file(s, U, p_a, NULL));
    LNV_CHECK_OK(lnv_settings_set_i64(s, U, "b", 2));
    st_write_raw_(p_a, "{bad!", 5u);
#if !defined(_WIN32)
    {   /* a full disk: the temporary file cannot be written */
        struct rlimit old, tiny;
        void (*prev)(int) = signal(SIGXFSZ, SIG_IGN);
        LNV_CHECK(getrlimit(RLIMIT_FSIZE, &old) == 0);
        tiny = old;
        tiny.rlim_cur = 1u;
        LNV_CHECK(setrlimit(RLIMIT_FSIZE, &tiny) == 0);
        r = lnv_settings_save_file(s, U, p_a);
        LNV_CHECK(setrlimit(RLIMIT_FSIZE, &old) == 0);
        (void)signal(SIGXFSZ, prev);
        LNV_CHECK_EQ_INT(r, LNV_ERR_IO);
        LNV_CHECK(st_has_(p_a, "{bad!"));
    }
#endif
    r = LNV_ERR_OUT_OF_MEMORY;
    for (n = 0; n < 200 && r != LNV_OK; ++n) {
        lnv_tracking_allocator_fail_after(&tr, n);
        r = lnv_settings_save_file(s, U, p_a);
        lnv_tracking_allocator_fail_after(&tr, -1);
        LNV_CHECK(st_has_(p_a, r == LNV_OK ? "\"b\":2" : "{bad!"));
    }
    LNV_CHECK_OK(r);
    LNV_CHECK(n > 5);
    LNV_CHECK(st_has_(p_a, "\"a\":1"));
    lnv_settings_destroy(s);
    st_rm_file_(p_a);
    st_rm_dir_(dir);
    LNV_CHECK(!st_file_exists_(dir));   /* no temporary file was left behind */
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_U64(lnv_tracking_allocator_report(&tr, NULL, NULL), 0u);
    lnv_tracking_allocator_destroy(&tr);
}

/* The names for broken files, in one second: "<file>.corrupt.<now>", then with ".2" to ".99" behind it. */
#define ST_NOW 1700000000
static const char *st_backup_(const FilesFolder *f, int number)
{
    char name[64];
    if (number == 1) (void)snprintf(name, sizeof(name), "s.json.corrupt.%d", ST_NOW);
    else (void)snprintf(name, sizeof(name), "s.json.corrupt.%d.%d", ST_NOW, number);
    return files_in(f, name);
}

static bool st_is_(const char *path, const char *text)
{
    char got[64];
    const size_t n = strlen(text);
    return files_read(path, got, sizeof(got)) == (int64_t)n && memcmp(got, text, n) == 0;
}

/* A broken file never replaces another one that was kept before. If it cannot get another name, it is not replaced. */
static void test_settings_corrupt_file_keeps_all(void)
{
    const LnvSettingsLayer U = LNV_SETTINGS_LAYER_USER;
    LnvContext *ctx = NULL;
    LnvSettings *s = NULL;
    LnvSettingsLoadReport rep = lnv_settings_load_report_default();
    FilesFolder f;
    int i;
    LNV_REQUIRE(files_folder_begin(&f, "corrupt"));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(faulty_settings_create(ctx, NULL, &s) == LNV_OK);
    memset(&settings_faults, 0, sizeof(settings_faults));
    settings_faults.now = ST_NOW;
    for (i = 1; i <= 3; ++i) {
        const char bad[] = {'{', (char)('0' + i), '\0'};
        LNV_CHECK(files_write(files_in(&f, "s.json"), bad, 2u));
        if (i < 3) {
            LNV_CHECK_EQ_INT(faulty_settings_load_file(s, U, files_in(&f, "s.json"), &rep), LNV_ERR_INVALID_DATA);
            LNV_CHECK(!files_exists(files_in(&f, "s.json")) && st_is_(rep.backup_path, bad));
        } else {
            LNV_CHECK_OK(faulty_settings_set_i64(s, U, "a", 1));
            LNV_CHECK_OK(faulty_settings_save_file(s, U, files_in(&f, "s.json")));
        }
    }
    LNV_CHECK(st_is_(st_backup_(&f, 1), "{1") && st_is_(st_backup_(&f, 2), "{2") && st_is_(st_backup_(&f, 3), "{3") && files_count(f.path) == 4);

    /* All names are taken, by a folder too. */
    LNV_CHECK(files_write(files_in(&f, "s.json"), "{4", 2u) && files_make_dir(st_backup_(&f, 4)));
    for (i = 5; i <= 99; ++i) LNV_CHECK(files_write(st_backup_(&f, i), "x", 1u));
    LNV_CHECK_EQ_INT(faulty_settings_save_file(s, U, files_in(&f, "s.json")), LNV_ERR_IO);
    LNV_CHECK(st_is_(files_in(&f, "s.json"), "{4") && files_count(f.path) == 100);
    LNV_CHECK_EQ_INT(faulty_settings_load_file(s, U, files_in(&f, "s.json"), &rep), LNV_ERR_INVALID_DATA);
    LNV_CHECK(st_is_(files_in(&f, "s.json"), "{4") && files_count(f.path) == 100 && rep.backup_path[0] == '\0');
    LNV_CHECK(files_remove(st_backup_(&f, 99)));
    LNV_CHECK_OK(faulty_settings_save_file(s, U, files_in(&f, "s.json")));
    LNV_CHECK(st_is_(st_backup_(&f, 99), "{4") && files_count(f.path) == 100);
    /* Other reasons than that a name is taken do not go away with the next one. */
    LNV_CHECK(files_write(files_in(&f, "s.json"), "{5", 2u));
    settings_faults.no_moves = true;
    settings_faults.moves = 0;
    LNV_CHECK_EQ_INT(faulty_settings_save_file(s, U, files_in(&f, "s.json")), LNV_ERR_IO);
    LNV_CHECK(settings_faults.moves == 1 && st_is_(files_in(&f, "s.json"), "{5") && files_count(f.path) == 100);

    memset(&settings_faults, 0, sizeof(settings_faults));
    faulty_settings_destroy(s);
    lnv_context_destroy(ctx);
    files_folder_end(&f);
}

static FilesFolder st_folder_;
static bool st_quick_;

static void st_somebody_saves_(void)
{
    LNV_CHECK(!files_exists(files_in(&st_folder_, "s.json")) && st_is_(st_backup_(&st_folder_, 1), "{broken"));
    if (st_quick_) LNV_CHECK(files_write(files_in(&st_folder_, "s.json"), "good", 4u));
}

/* The new file does not get its name, after the broken one has given that up: it gets it back, unless somebody was quicker. */
static void test_settings_corrupt_file_comes_back(void)
{
    const LnvSettingsLayer U = LNV_SETTINGS_LAYER_USER;
    LnvContext *ctx = NULL;
    LnvSettings *s = NULL;
    int i;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(faulty_settings_create(ctx, NULL, &s) == LNV_OK);
    LNV_CHECK_OK(faulty_settings_set_i64(s, U, "a", 1));
    for (i = 0; i < 2; ++i) {
        LNV_REQUIRE(files_folder_begin(&st_folder_, "back"));
        LNV_CHECK(files_write(files_in(&st_folder_, "s.json"), "{broken", 7u));
        memset(&settings_faults, 0, sizeof(settings_faults));
        settings_faults.now = ST_NOW;
        settings_faults.before_last_step = st_somebody_saves_;
        settings_faults.last_step_fails = true;
        st_quick_ = i == 1;
        LNV_CHECK_EQ_INT(faulty_settings_save_file(s, U, files_in(&st_folder_, "s.json")), LNV_ERR_IO);
        LNV_CHECK(st_is_(files_in(&st_folder_, "s.json"), i == 1 ? "good" : "{broken"));
        LNV_CHECK(files_exists(st_backup_(&st_folder_, 1)) == (i == 1) && files_count(st_folder_.path) == 1 + i);
        files_folder_end(&st_folder_);
    }
    memset(&settings_faults, 0, sizeof(settings_faults));
    faulty_settings_destroy(s);
    lnv_context_destroy(ctx);
}

#if defined(_WIN32)
/* While another program puts a new file in the place of the old one, Windows can say for a moment that there is none, or that nobody
 * may open it (KI-2146). What is in the file is not lost by that. */
static void test_settings_read_while_replaced(void)
{
    static const uint32_t errors[] = { ERROR_FILE_NOT_FOUND, ERROR_ACCESS_DENIED, ERROR_SHARING_VIOLATION };
    const LnvSettingsLayer U = LNV_SETTINGS_LAYER_USER;
    LnvContext *ctx = NULL;
    FilesFolder f;
    uint32_t i;
    LNV_REQUIRE(files_folder_begin(&f, "replaced"));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    for (i = 0u; i < 3u; ++i) {
        LnvSettings *mine = NULL, *now = NULL;
        LnvSettingsLoadReport rep = lnv_settings_load_report_default();
        int64_t a = 0, b = 0;
        LNV_REQUIRE(lnv_settings_create(ctx, NULL, &now) == LNV_OK && faulty_settings_create(ctx, NULL, &mine) == LNV_OK);
        LNV_CHECK_OK(lnv_settings_set_i64(now, U, "a", 1));
        LNV_CHECK_OK(lnv_settings_save_file(now, U, files_in(&f, "s.json")));
        LNV_CHECK_OK(faulty_settings_set_i64(mine, U, "b", 2));
        memset(&settings_faults, 0, sizeof(settings_faults));
        settings_faults.no_opens = 1;
        settings_faults.no_open_error = errors[i];
        LNV_CHECK_OK(faulty_settings_save_file(mine, U, files_in(&f, "s.json")));
        LNV_CHECK_OK(lnv_settings_load_file(now, U, files_in(&f, "s.json"), &rep));
        LNV_CHECK(lnv_settings_get_i64(now, "a", &a) == LNV_OK && lnv_settings_get_i64(now, "b", &b) == LNV_OK && a == 1 && b == 2);
        settings_faults.no_opens = 1;
        LNV_CHECK_OK(faulty_settings_load_file(mine, U, files_in(&f, "s.json"), &rep));
        LNV_CHECK(!rep.file_missing);
        lnv_settings_destroy(now);
        faulty_settings_destroy(mine);
        LNV_CHECK(files_remove(files_in(&f, "s.json")));
    }
    /* Longer than we try, as on a network share that remembers for some seconds that there was no file. */
    {
        LnvSettings *mine = NULL, *now = NULL;
        LnvSettingsLoadReport rep = lnv_settings_load_report_default();
        int64_t a = 0, b = 0;
        LNV_REQUIRE(lnv_settings_create(ctx, NULL, &now) == LNV_OK && faulty_settings_create(ctx, NULL, &mine) == LNV_OK);
        LNV_CHECK_OK(lnv_settings_set_i64(now, U, "a", 1));
        LNV_CHECK_OK(lnv_settings_save_file(now, U, files_in(&f, "s.json")));
        LNV_CHECK_OK(faulty_settings_set_i64(mine, U, "b", 2));
        memset(&settings_faults, 0, sizeof(settings_faults));
        settings_faults.no_opens = 1000;
        settings_faults.no_open_error = ERROR_FILE_NOT_FOUND;
        LNV_CHECK_EQ_INT(faulty_settings_save_file(mine, U, files_in(&f, "s.json")), LNV_ERR_IO);
        settings_faults.no_opens = 10;
        LNV_CHECK_OK(faulty_settings_save_file(mine, U, files_in(&f, "s.json")));
        LNV_CHECK_OK(lnv_settings_load_file(now, U, files_in(&f, "s.json"), &rep));
        LNV_CHECK(lnv_settings_get_i64(now, "a", &a) == LNV_OK && lnv_settings_get_i64(now, "b", &b) == LNV_OK && a == 1 && b == 2);
        lnv_settings_destroy(now);
        faulty_settings_destroy(mine);
        LNV_CHECK(files_remove(files_in(&f, "s.json")));
    }
    /* A large file that can be opened once, but not a second time to look for its version: it could be of a newer one, so it stays. */
    {
        static const char head[] = "{\"version\":2,\"pad\":\"";
        const size_t size = (size_t)LNV_SETTINGS_MAX_JSON_BYTES + 100u;
        char *big = (char *)malloc(size);
        LnvSettings *s = NULL;
        LnvSettingsLoadReport rep = lnv_settings_load_report_default();
        LNV_REQUIRE(big != NULL && faulty_settings_create(ctx, NULL, &s) == LNV_OK);
        memset(big, 'a', size);
        memcpy(big, head, sizeof(head) - 1u);
        memcpy(big + size - 2u, "\"}", 2u);
        LNV_CHECK_OK(lnv_fs_write_all(files_in(&f, "s.json"), big, size, 0u));
        for (i = 0u; i < 2u; ++i) {
            memset(&settings_faults, 0, sizeof(settings_faults));
            settings_faults.good_opens = 1;
            settings_faults.no_opens = 4;
            settings_faults.no_open_error = ERROR_SHARING_VIOLATION;
            if (i == 0u) LNV_CHECK_EQ_INT(faulty_settings_save_file(s, U, files_in(&f, "s.json")), LNV_ERR_IO);
            else LNV_CHECK_EQ_INT(faulty_settings_load_file(s, U, files_in(&f, "s.json"), &rep), LNV_ERR_IO);
            LNV_CHECK(settings_faults.no_opens == 0 && !rep.corrupt && rep.backup_path[0] == '\0');
            LNV_CHECK_EQ_INT(files_read(files_in(&f, "s.json"), big, size), (int64_t)size);
        }
        free(big);
        faulty_settings_destroy(s);
        LNV_CHECK(files_remove(files_in(&f, "s.json")));
    }
    /* A file that is not there is found not to be there, and soon. */
    {
        LnvSettings *s = NULL;
        LnvSettingsLoadReport rep = lnv_settings_load_report_default();
        LNV_REQUIRE(faulty_settings_create(ctx, NULL, &s) == LNV_OK);
        memset(&settings_faults, 0, sizeof(settings_faults));
        LNV_CHECK_OK(faulty_settings_load_file(s, U, files_in(&f, "s.json"), &rep));
        LNV_CHECK(rep.file_missing && settings_faults.opens > 1 && settings_faults.opens <= 4);
        settings_faults.opens = 0;
        LNV_CHECK_OK(faulty_settings_load_file(s, U, files_in(&f, "no/s.json"), &rep));    /* no folder: nobody is saving there */
        LNV_CHECK(rep.file_missing && settings_faults.opens == 1);
        faulty_settings_destroy(s);
    }
    memset(&settings_faults, 0, sizeof(settings_faults));
    lnv_context_destroy(ctx);
    files_folder_end(&f);
}

/* "n:s" is a stream of the file "n". Settings cannot be saved there, and then no empty "n" is left either. */
static void test_settings_no_streams(void)
{
    const LnvSettingsLayer U = LNV_SETTINGS_LAYER_USER;
    LnvContext *ctx = NULL;
    LnvSettings *s = NULL;
    FilesFolder f;
    LNV_REQUIRE(files_folder_begin(&f, "stream"));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_settings_create(ctx, NULL, &s) == LNV_OK);
    LNV_CHECK_OK(lnv_settings_set_i64(s, U, "a", 1));
    LNV_CHECK_EQ_INT(lnv_settings_save_file(s, U, files_in(&f, "n:s")), LNV_ERR_IO);
    LNV_CHECK_EQ_INT(files_count(f.path), 0);
    if (files_symlink_raw("n:s", true, files_in(&f, "link"))) {
        LNV_CHECK_EQ_INT(lnv_settings_save_file(s, U, files_in(&f, "link")), LNV_ERR_IO);
        LNV_CHECK(files_count(f.path) == 1 && files_is_link(files_in(&f, "link")));
    }
    {
        /* The name in a link counts as it is, whatever the beginning says: "x." is not "x". */
        static WCHAR wide[1300];
        static char target[1300];
        HANDLE h;
        LNV_REQUIRE(MultiByteToWideChar(CP_UTF8, 0, f.path, -1, wide, 1200) > 0);
        h = CreateFileW(wide, 0u, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
        LNV_REQUIRE(h != INVALID_HANDLE_VALUE && GetFinalPathNameByHandleW(h, wide, 1200u, 0u) - 7u < 1000u);
        LNV_CHECK(CloseHandle(h) && WideCharToMultiByte(CP_UTF8, 0, wide, -1, target, (int)sizeof(target) - 4, NULL, NULL) > 0);
        target[2] = '.';
        memcpy(target + strlen(target), "\\x.", 4u);
        if (files_symlink_raw(target, false, files_in(&f, "dotted"))) {
            const int before = files_count(f.path);
            LNV_CHECK(files_write(files_in(&f, "x"), "other", 5u));
            LNV_CHECK_OK(lnv_settings_save_file(s, U, files_in(&f, "dotted")));
            LNV_CHECK(st_is_(files_in(&f, "x"), "other") && files_is_link(files_in(&f, "dotted")) && files_count(f.path) == before + 2);
        }
    }
    lnv_settings_destroy(s);
    lnv_context_destroy(ctx);
    files_folder_end(&f);
}
#else
/* A new file is for everybody to read, and for nobody else to write, whatever the program allows; one that was made private stays private. */
static void test_settings_modes(void)
{
    const LnvSettingsLayer U = LNV_SETTINGS_LAYER_USER;
    LnvContext *ctx = NULL;
    LnvSettings *s = NULL;
    FilesFolder f;
    mode_t mask;
    LNV_REQUIRE(files_folder_begin(&f, "modes"));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_settings_create(ctx, NULL, &s) == LNV_OK);
    LNV_CHECK_OK(lnv_settings_set_i64(s, U, "a", 1));
    mask = umask(0);
    LNV_CHECK_OK(lnv_settings_save_file(s, U, files_in(&f, "a")));
    LNV_CHECK_EQ_U64(files_mode(files_in(&f, "a")), 0644u);
    (void)umask(027);
    LNV_CHECK_OK(lnv_settings_save_file(s, U, files_in(&f, "b")));
    LNV_CHECK_EQ_U64(files_mode(files_in(&f, "b")), 0640u);
    LNV_CHECK(files_set_mode(files_in(&f, "a"), 0600u));
    LNV_CHECK_OK(lnv_settings_save_file(s, U, files_in(&f, "a")));
    LNV_CHECK_EQ_U64(files_mode(files_in(&f, "a")), 0600u);
    (void)umask(mask);
    lnv_settings_destroy(s);
    lnv_context_destroy(ctx);
    files_folder_end(&f);
}

/* [KI-1204] POSIX settings load/save must open with O_NONBLOCK | O_NOCTTY, reject non-regular
 * files (FIFOs, devices) with LNV_ERR_IO, and never block, rename, or overwrite them. */
static const char *st_fifo_swap_path_;

static void st_fifo_swap_on_probe_(const char *path, int call)
{
    LNV_UNUSED(path);
    if (call == 2 && st_fifo_swap_path_ != NULL) {
        (void)unlink(st_fifo_swap_path_);
        (void)files_make_pipe(st_fifo_swap_path_);
    }
}

static bool st_is_fifo_(const char *path)
{
    struct stat st;
    return lstat(path, &st) == 0 && S_ISFIFO(st.st_mode);
}

static int st_fifo_run_child_(int mode, const char *path, const char *sym)
{
    const LnvSettingsLayer W = LNV_SETTINGS_LAYER_WORKSPACE;
    LnvContext *ctx = NULL;
    LnvSettings *s = NULL;
    LnvSettingsLoadReport rep = lnv_settings_load_report_default();
    int rc = 0;

    (void)alarm(2u);
    if (lnv_context_create(NULL, &ctx) != LNV_OK) return 10;
    if (mode == 0) {
        /* Direct load/save against a no-writer FIFO and a symlink to it. */
        if (lnv_settings_create(ctx, NULL, &s) != LNV_OK) { rc = 11; goto out; }
        if (lnv_settings_load_file(s, W, path, &rep) != LNV_ERR_IO) rc = 12;
        else if (rep.corrupt || rep.newer_version || rep.backup_path[0] != '\0') rc = 13;
        else if (lnv_settings_set_i64(s, W, "k", 1) != LNV_OK) rc = 14;
        else if (lnv_settings_save_file(s, W, path) != LNV_ERR_IO) rc = 15;
        else if (lnv_settings_load_file(s, W, sym, &rep) != LNV_ERR_IO) rc = 16;
        else if (lnv_settings_save_file(s, W, sym) != LNV_ERR_IO) rc = 17;
        lnv_settings_destroy(s);
    } else if (mode == 1) {
        /* Fault-hooked load/save against FIFO checks O_NONBLOCK | O_NOCTTY on first open. */
        memset(&settings_faults, 0, sizeof(settings_faults));
        if (faulty_settings_create(ctx, NULL, &s) != LNV_OK) { rc = 21; goto out; }
        if (faulty_settings_load_file(s, W, path, &rep) != LNV_ERR_IO) rc = 22;
        else if (settings_faults.opens != 1 || settings_faults.open_missing_flags != 0) rc = 23;
        else if (faulty_settings_set_i64(s, W, "k", 1) != LNV_OK) rc = 24;
        else if (faulty_settings_save_file(s, W, path) != LNV_ERR_IO) rc = 25;
        else if (settings_faults.opens != 2 || settings_faults.open_missing_flags != 0) rc = 26;
        faulty_settings_destroy(s);
    } else {
        /* Mode 2 (load) & Mode 3 (save): >1 MiB file swapped to FIFO right before probe open(). */
        memset(&settings_faults, 0, sizeof(settings_faults));
        st_fifo_swap_path_ = path;
        settings_faults.before_open = st_fifo_swap_on_probe_;
        if (faulty_settings_create(ctx, NULL, &s) != LNV_OK) { rc = 31; goto out; }
        if (mode == 2) {
            if (faulty_settings_load_file(s, W, path, &rep) != LNV_ERR_IO) rc = 32;
            else if (rep.corrupt || rep.newer_version || rep.backup_path[0] != '\0') rc = 33;
            else if (settings_faults.opens != 2 || settings_faults.open_missing_flags != 0) rc = 34;
        } else {
            if (faulty_settings_set_i64(s, W, "k", 1) != LNV_OK) rc = 35;
            else if (faulty_settings_save_file(s, W, path) != LNV_ERR_IO) rc = 36;
            else if (settings_faults.opens != 2 || settings_faults.open_missing_flags != 0) rc = 37;
        }
        settings_faults.before_open = NULL;
        st_fifo_swap_path_ = NULL;
        faulty_settings_destroy(s);
    }
out:
    lnv_context_destroy(ctx);
    return rc;
}

static void test_settings_pipes_and_special_files(void)
{
    FilesFolder f;
    char p_fifo[512], p_sym[512], p_big[512];
    int mode;

    LNV_REQUIRE(files_folder_begin(&f, "fifo"));
    if (!files_can_make_pipe(f.path)) {
        files_folder_end(&f);
        return;
    }
    (void)snprintf(p_fifo, sizeof(p_fifo), "%s/pipe.json", f.path);
    (void)snprintf(p_sym, sizeof(p_sym), "%s/sym.json", f.path);
    (void)snprintf(p_big, sizeof(p_big), "%s/big.json", f.path);
    LNV_REQUIRE(files_make_pipe(p_fifo));
    LNV_REQUIRE(files_symlink("pipe.json", p_sym, false));

    for (mode = 0; mode < 4; ++mode) {
        pid_t pid;
        int status = 0;
        const char *target = (mode < 2) ? p_fifo : p_big;
        if (mode >= 2) {
            static const char k_hdr[] = "{\"version\":2,\"pad\":\"";
            const size_t sz = (size_t)LNV_SETTINGS_MAX_JSON_BYTES + 128u;
            char *big = (char *)malloc(sz);
            LNV_REQUIRE(big != NULL);
            memset(big, 'a', sz);
            memcpy(big, k_hdr, sizeof(k_hdr) - 1u);
            memcpy(big + sz - 2u, "\"}", 2u);
            (void)unlink(p_big);
            LNV_REQUIRE(files_write(p_big, big, sz));
            free(big);
        }
        (void)fflush(stdout);
        pid = fork();
        LNV_REQUIRE(pid >= 0);
        if (pid == 0) {
            _exit(st_fifo_run_child_(mode, target, p_sym));
        }
        LNV_REQUIRE(waitpid(pid, &status, 0) == pid);
        LNV_CHECK(WIFEXITED(status));
        if (WIFEXITED(status)) LNV_CHECK_EQ_INT(WEXITSTATUS(status), 0);
        LNV_CHECK(st_is_fifo_(p_fifo));
        LNV_CHECK(files_is_link(p_sym));
        if (mode >= 2) {
            LNV_CHECK(st_is_fifo_(p_big));
            LNV_CHECK_EQ_INT(files_count(f.path), 3);
            (void)unlink(p_big);
        } else {
            LNV_CHECK_EQ_INT(files_count(f.path), 2);
        }
    }

    /* Also verify a FIFO with a writer open (non-blocking EOF if writer closes) is never renamed. */
    {
        const LnvSettingsLayer W = LNV_SETTINGS_LAYER_WORKSPACE;
        LnvContext *ctx = NULL;
        LnvSettings *s = NULL;
        LnvSettingsLoadReport rep = lnv_settings_load_report_default();
        int rw_fd = open(p_fifo, O_RDWR | O_NONBLOCK | O_CLOEXEC);
        LNV_REQUIRE(rw_fd >= 0);
        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_settings_create(ctx, NULL, &s) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_settings_load_file(s, W, p_fifo, &rep), LNV_ERR_IO);
        LNV_CHECK(!rep.corrupt && rep.backup_path[0] == '\0');
        LNV_CHECK(st_is_fifo_(p_fifo));
        LNV_CHECK_EQ_INT(files_count(f.path), 2);
        lnv_settings_destroy(s);
        lnv_context_destroy(ctx);
        (void)close(rw_fd);
    }

    files_folder_end(&f);
}
#endif

#if defined(_WIN32)
static void st_release_soon_(void *file)
{
    Sleep(25u);
    CloseHandle((HANDLE)file);
}

/* [KI-2052] Another program reads the file while it is saved. */
static void test_settings_save_while_open(void)
{
    const LnvSettingsLayer U = LNV_SETTINGS_LAYER_USER;
    LnvContext *ctx = NULL;
    LnvSettings *s = NULL;
    LnvThread *t = NULL;
    HANDLE h;
    DWORD got = 0u;
    char dir[512], p_a[640], text[8];
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_settings_create(ctx, NULL, &s) == LNV_OK);
    st_make_temp_dir_(dir, sizeof(dir), "open");
    (void)snprintf(p_a, sizeof(p_a), "%s/a.json", dir);
    LNV_CHECK_OK(lnv_settings_set_i64(s, U, "a", 1));
    LNV_CHECK_OK(lnv_settings_save_file(s, U, p_a));

    /* It lets others delete the file, as backup programs do. It may take as long as it likes, and goes on reading the old text. */
    h = CreateFileA(p_a, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0u, NULL);
    LNV_REQUIRE(h != INVALID_HANDLE_VALUE);
    LNV_CHECK_OK(lnv_settings_set_i64(s, U, "b", 2));
    LNV_CHECK_OK(lnv_settings_save_file(s, U, p_a));
    LNV_CHECK(st_has_(p_a, "\"b\":2"));
    LNV_CHECK(SetFilePointer(h, -8, NULL, FILE_END) != INVALID_SET_FILE_POINTER && ReadFile(h, text, 8u, &got, NULL));
    LNV_CHECK(got == 8u && memcmp(text, "\"a\":1}}\n", 8u) == 0);
    CloseHandle(h);

    /* It does not: then it is waited for a little, */
    h = CreateFileA(p_a, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0u, NULL);
    LNV_REQUIRE(h != INVALID_HANDLE_VALUE);
    LNV_CHECK_OK(lnv_settings_set_i64(s, U, "c", 3));
    LNV_CHECK_OK(lnv_thread_create(NULL, st_release_soon_, h, NULL, &t));
    LNV_CHECK_OK(lnv_settings_save_file(s, U, p_a));
    lnv_thread_join(t);
    LNV_CHECK(st_has_(p_a, "\"c\":3"));
    /* and then the old file stays, and the change is not forgotten. */
    h = CreateFileA(p_a, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0u, NULL);
    LNV_REQUIRE(h != INVALID_HANDLE_VALUE);
    LNV_CHECK_OK(lnv_settings_set_i64(s, U, "d", 4));
    LNV_CHECK_EQ_INT(lnv_settings_save_file(s, U, p_a), LNV_ERR_IO);
    LNV_CHECK(st_has_(p_a, "\"c\":3") && !st_has_(p_a, "\"d\""));
    CloseHandle(h);
    LNV_CHECK_OK(lnv_settings_save_file(s, U, p_a));
    LNV_CHECK(st_has_(p_a, "\"d\":4"));
    /* The same if the file is broken and has to get another name first. */
    st_write_raw_(p_a, "{broken", 7u);
    h = CreateFileA(p_a, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0u, NULL);
    LNV_REQUIRE(h != INVALID_HANDLE_VALUE);
    LNV_CHECK_OK(lnv_settings_set_i64(s, U, "e", 5));
    LNV_CHECK_OK(lnv_thread_create(NULL, st_release_soon_, h, NULL, &t));
    LNV_CHECK_OK(lnv_settings_save_file(s, U, p_a));
    lnv_thread_join(t);
    LNV_CHECK(st_has_(p_a, "\"e\":5"));

    lnv_settings_destroy(s);
    lnv_context_destroy(ctx);
    st_rm_file_(p_a);
    st_rm_dir_(dir);
    LNV_CHECK(!st_file_exists_(dir));   /* no temporary file was left behind */
}
#endif

#if defined(_WIN32)
/* Loads and saves through the link: only `file`, where Windows itself would look, is read and made or changed. */
static void st_check_through_(const FilesFolder *f, const char *link, const char *file, int64_t old)
{
    const LnvSettingsLayer U = LNV_SETTINGS_LAYER_USER;
    LnvSettingsLoadReport rep = lnv_settings_load_report_default();
    LnvContextDesc cd = lnv_context_desc_default();
    LnvTrackingAllocator tr;
    LnvAllocStats stats;
    LnvContext *ctx = NULL;
    LnvSettings *s = NULL;
    char text[200];
    int64_t v = 0;
    lnv_tracking_allocator_init(&tr, lnv_default_allocator());
    cd.allocator = &tr.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK && lnv_settings_create(ctx, NULL, &s) == LNV_OK);
    if (old != 0) {
        (void)snprintf(text, sizeof(text), "{\"version\":1,\"schema_version\":1,\"values\":{\"a\":%d}}", (int)old);
        LNV_CHECK(files_write(files_in(f, file), text, strlen(text)));
    }
    LNV_CHECK_OK(lnv_settings_load_file(s, U, files_in(f, link), &rep));
    LNV_CHECK(rep.file_missing == (old == 0));
    LNV_CHECK(old == 0 || (lnv_settings_get_i64(s, "a", &v) == LNV_OK && v == old));
    LNV_CHECK_OK(lnv_settings_set_i64(s, U, "b", 7));
    if (lnv_settings_save_file(s, U, files_in(f, link)) != LNV_OK) lnv_test_failf(__FILE__, __LINE__, "'%s' was not saved", link);
    memset(text, 0, sizeof(text));
    if (files_read(files_in(f, file), text, sizeof(text) - 1u) <= 0 || strstr(text, "\"b\":7") == NULL) {
        lnv_test_failf(__FILE__, __LINE__, "'%s' was not saved to '%s'", link, file);
    }
    LNV_CHECK(files_is_link(files_in(f, link)));
    lnv_settings_destroy(s);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &stats);
    LNV_CHECK_EQ_U64(stats.live_count, 0u);
    lnv_tracking_allocator_destroy(&tr);
    LNV_CHECK(files_remove(files_in(f, file)));
}

/* The settings file is a link. Its target can have any form, and need not be there. */
static void test_settings_through_links(void)
{
    const LnvSettingsLayer U = LNV_SETTINGS_LAYER_USER;
    static char text[3000];
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvSettings *s = NULL;
    FilesFolder f;
    LnvResult r = LNV_ERR_OUT_OF_MEMORY;
    static const size_t lengths[] = {4000u, 4090u, 4096u, 4097u, 20000u, 32700u};
    size_t i, n;
    int left;
    LNV_REQUIRE(files_folder_begin(&f, "through"));
    if (f.path[1] != ':' || !files_symlink("none", files_in(&f, "try"), false)) {
        printf("  SKIP: no right to make symbolic links\n");
        files_folder_end(&f);
        return;
    }
    LNV_CHECK(files_remove(files_in(&f, "try")) && files_make_dir(files_in(&f, "dir")) && files_make_dir(files_in(&f, "dir/in")));

    /* "x." is another file than "x", which stays as it is. */
    LNV_CHECK(files_write(files_in(&f, "x"), "other", 5u) && files_symlink_raw("x.", true, files_in(&f, "dot")));
    st_check_through_(&f, "dot", "x.", 5);
    st_check_through_(&f, "dot", "x.", 0);
    LNV_CHECK(files_read(files_in(&f, "x"), text, 5u) == 5 && memcmp(text, "other", 5u) == 0);
    /* From the root of the volume. */
    (void)snprintf(text, sizeof(text), "%s/dir/rooted", f.path + 2);
    for (i = 0u; text[i] != '\0'; ++i) text[i] = text[i] == '/' ? '\\' : text[i];
    LNV_CHECK(files_symlink_raw(text, true, files_in(&f, "rooted")));
    st_check_through_(&f, "rooted", "dir/rooted", 5);
    st_check_through_(&f, "rooted", "dir/rooted", 0);
    /* The link is in a folder that is reached through a link, and through a junction: only the first one changes where ".." leads. */
    LNV_CHECK(files_make_dir(files_in(&f, "far")) && files_junction(files_in(&f, "dir/in"), files_in(&f, "far/jun")));
    LNV_CHECK(files_symlink("../dir/in", files_in(&f, "far/sym"), true) && files_symlink("../up", files_in(&f, "dir/in/link"), false));
    st_check_through_(&f, "far/sym/link", "dir/up", 5);
    st_check_through_(&f, "far/sym/link", "dir/up", 0);
    st_check_through_(&f, "far/jun/link", "far/up", 5);
    st_check_through_(&f, "far/jun/link", "far/up", 0);
    /* The system takes nothing behind a zero. */
    LNV_CHECK(files_symlink_raw("dir\\zero\1more", true, files_in(&f, "zero")));
    st_check_through_(&f, "zero", "dir/zero", 5);
    st_check_through_(&f, "zero", "dir/zero", 0);
    /* A link to a link to a link. */
    LNV_CHECK(files_symlink("dir/two", files_in(&f, "one"), false) && files_symlink("in/three", files_in(&f, "dir/two"), false));
    LNV_CHECK(files_symlink("../last", files_in(&f, "dir/in/three"), false));
    st_check_through_(&f, "one", "dir/last", 5);
    st_check_through_(&f, "one", "dir/last", 0);
    LNV_CHECK(files_is_link(files_in(&f, "dir/two")) && files_is_link(files_in(&f, "dir/in/three")));

    /* The path itself begins with "\\\\?\\", and the target has "..". */
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK && lnv_settings_create(ctx, NULL, &s) == LNV_OK);
    LNV_CHECK_OK(lnv_settings_set_i64(s, U, "a", 1));
    (void)snprintf(text, sizeof(text), "\\\\?\\%s/dir/in/link", f.path);
    for (i = 0u; text[i] != '\0'; ++i) text[i] = text[i] == '/' ? '\\' : text[i];
    LNV_CHECK_OK(lnv_settings_save_file(s, U, text));
    LNV_CHECK(files_exists(files_in(&f, "dir/up")) && files_is_link(files_in(&f, "dir/in/link")) && files_remove(files_in(&f, "dir/up")));
    /* Windows finds "dot" for "dot." here: that is the link. */
    LNV_CHECK_OK(lnv_settings_save_file(s, U, files_in(&f, "dot.")));
    LNV_CHECK(files_is_link(files_in(&f, "dot")) && files_exists(files_in(&f, "x.")) && files_remove(files_in(&f, "x.")));
    /* In a circle, to a name that is none, to a folder: nothing is saved, and nothing is replaced. */
    LNV_CHECK(files_symlink("c2", files_in(&f, "c1"), false) && files_symlink("c1", files_in(&f, "c2"), false));
    LNV_CHECK(files_symlink("in", files_in(&f, "dir/folder"), true) && files_junction(files_in(&f, "dir/in"), files_in(&f, "junction")));
    left = files_count(f.path) + files_count(files_in(&f, "dir")) + files_count(files_in(&f, "dir/in"));
    LNV_CHECK_EQ_INT(lnv_settings_save_file(s, U, files_in(&f, "c1")), LNV_ERR_IO);
    LNV_CHECK_EQ_INT(lnv_settings_save_file(s, U, files_in(&f, "dir/folder")), LNV_ERR_IO);
    LNV_CHECK_EQ_INT(lnv_settings_save_file(s, U, files_in(&f, "junction")), LNV_ERR_IO);
    LNV_CHECK(files_is_link(files_in(&f, "c1")) && files_is_link(files_in(&f, "dir/folder")) && files_is_link(files_in(&f, "junction")));
    LNV_CHECK_EQ_INT(files_count(f.path) + files_count(files_in(&f, "dir")) + files_count(files_in(&f, "dir/in")), left);
    lnv_settings_destroy(s);
    lnv_context_destroy(ctx);

    /* Longer than anything that is saved to; with "\\\\?\\" the system would take it. The folders are not there. */
    for (n = 0u; n < LNV_ARRAY_COUNT(lengths); ++n) {
        static char far_away[32767];
        LnvSettingsLoadReport rep = lnv_settings_load_report_default();
        size_t k = strlen(f.path) + 5u;
        (void)snprintf(far_away, sizeof(far_away), "\\\\?\\%s\\", f.path);        /* f.path is short */
        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK && lnv_settings_create(ctx, NULL, &s) == LNV_OK);
        for (; k < lengths[n]; ++k) far_away[k] = k % 100u == 0u && k + 1u < lengths[n] ? '\\' : 'n';
        far_away[k] = '\0';
        for (k = 0u; far_away[k] != '\0'; ++k) far_away[k] = far_away[k] == '/' ? '\\' : far_away[k];
        LNV_CHECK_OK(lnv_settings_load_file(s, U, far_away, &rep));
        LNV_CHECK(rep.file_missing);
        LNV_CHECK_OK(lnv_settings_set_i64(s, U, "a", 1));
        LNV_CHECK_EQ_INT(lnv_settings_save_file(s, U, far_away), LNV_ERR_IO);
        lnv_settings_destroy(s);
        lnv_context_destroy(ctx);
    }

    /* No memory at any point: it says so, and the file is there completely or not at all. */
    lnv_tracking_allocator_init(&tr, lnv_default_allocator());
    cd.allocator = &tr.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK && lnv_settings_create(ctx, NULL, &s) == LNV_OK);
    LNV_CHECK_OK(lnv_settings_set_i64(s, U, "a", 1));
    for (i = 0u; r != LNV_OK; ++i) {
        LNV_REQUIRE(i < 100u);
        lnv_tracking_allocator_fail_after(&tr, (int64_t)i);
        r = lnv_settings_save_file(s, U, files_in(&f, "one"));
        lnv_tracking_allocator_fail_after(&tr, -1);
        LNV_CHECK(r == LNV_OK || r == LNV_ERR_OUT_OF_MEMORY);
        LNV_CHECK(files_exists(files_in(&f, "dir/last")) == (r == LNV_OK) && files_is_link(files_in(&f, "one")));
    }
    LNV_CHECK(i > 3u);
    lnv_settings_destroy(s);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_destroy(&tr);
    files_folder_end(&f);
    LNV_CHECK(!files_exists(f.path));
}
#endif

/* T5-PAR-03 changed the code that reads and writes JSON. Files of before mean the same; decimals are written shorter. */
static void test_settings_text_of_before(void)
{
    static const char before[] =
        "{\"version\":1,\"schema_version\":3,\"values\":{\"a.bool\":true,\"a.int\":-9223372036854775808,\"a.big\":9007199254740993,"
        "\"a.whole\":1280.0,\"a.tenth\":0.10000000000000001,\"a.sum\":0.30000000000000004,\"a.small\":4.9406564584124654e-324,"
        "\"a.unsigned\":18446744073709551615,\"a.text\":\"\xE4\xBD\xA0\\n\\u0001\\\"/\",\"a.list\":[\"x\",\"\"],\"a.none\":[]}}\n";
    static const char after[] =
        "{\"version\":1,\"schema_version\":3,\"values\":{\"a.bool\":true,\"a.int\":-9223372036854775808,\"a.big\":9007199254740993,"
        "\"a.whole\":1280.0,\"a.tenth\":0.1,\"a.sum\":0.30000000000000004,\"a.small\":4.94065645841247e-324,"
        "\"a.unsigned\":1.8446744073709552e+19,\"a.text\":\"\xE4\xBD\xA0\\n\\u0001\\\"/\",\"a.list\":[\"x\",\"\"],\"a.none\":[]}}\n";
    static const char *const refused[] = {
        "{\"version\":1.0,\"schema_version\":1,\"values\":{}}", "{\"version\":1,\"schema_version\":1.0,\"values\":{}}",
        "{\"version\":0,\"schema_version\":1,\"values\":{}}", "{\"version\":1,\"schema_version\":0,\"values\":{}}",
        "{\"version\":-1,\"schema_version\":1,\"values\":{}}", "{\"version\":1,\"schema_version\":4294967296,\"values\":{}}",
        "{\"version\":1,\"schema_version\":1,\"values\":{\"a\":1,\"a\":1}}", "{\"version\":1,\"schema_version\":1,\"values\":{\"a\":1e999}}",
        "{\"version\":1,\"schema_version\":1,\"values\":{\"a\":null}}", "{\"version\":1,\"schema_version\":1,\"values\":{\"a\":{}}}",
        "{\"version\":1,\"schema_version\":1,\"values\":{\"a\":\"x\\u0000\"}}", "{\"version\":1,\"schema_version\":1,\"values\":{\"a\\u0000\":1}}",
        "{\"version\":1,\"schema_version\":1,\"values\":{},}", "{\"version\":1,\"schema_version\":1,/**/\"values\":{}}"};
    LnvContext *ctx = NULL;
    LnvSettings *s = NULL;
    LnvSettingsLoadReport rep;
    LnvStrBuf out;
    double d = 0.0;
    uint32_t i;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_settings_create(ctx, NULL, &s) == LNV_OK);
    memset(&rep, 0, sizeof(rep));
    rep.size = (uint32_t)sizeof(rep);
    lnv_strbuf_init(&out, NULL);
    LNV_CHECK_OK(lnv_settings_load_json(s, LNV_SETTINGS_LAYER_USER, before, sizeof(before) - 1u, &rep));
    LNV_CHECK_EQ_U64(rep.loaded_schema_version, 3u);
    LNV_CHECK_OK(lnv_settings_get_f64(s, "a.unsigned", &d));   /* no signed integer holds it: a double, as always */
    LNV_CHECK(d == 18446744073709551615.0);
    LNV_CHECK_OK(lnv_settings_get_f64(s, "a.small", &d));
    LNV_CHECK(d == 4.9406564584124654e-324);
    LNV_CHECK_OK(lnv_settings_save_json(s, LNV_SETTINGS_LAYER_USER, &out));
    LNV_CHECK(strcmp(lnv_strbuf_cstr(&out), after) == 0);
    for (i = 0; i < LNV_ARRAY_COUNT(refused); ++i) {
        LNV_CHECK_EQ_INT(lnv_settings_load_json(s, LNV_SETTINGS_LAYER_USER, refused[i], strlen(refused[i]), &rep), LNV_ERR_INVALID_DATA);
        LNV_CHECK(rep.corrupt && rep.diagnostic[0] != '\0');
    }
    LNV_CHECK_EQ_INT(lnv_settings_load_json(s, LNV_SETTINGS_LAYER_USER, "{\n \"version\":1,\n \"x\" 5}", 23u, &rep), LNV_ERR_INVALID_DATA);
    LNV_CHECK(strstr(rep.diagnostic, "line 3, column 6") != NULL);   /* where to look */
    lnv_strbuf_clear(&out);
    LNV_CHECK_OK(lnv_settings_save_json(s, LNV_SETTINGS_LAYER_USER, &out));
    LNV_CHECK(strcmp(lnv_strbuf_cstr(&out), after) == 0);   /* none of them changed anything */
    for (i = 0; i < 2u; ++i) {   /* one key too many, and as many as possible */
        const uint32_t count = LNV_SETTINGS_MAX_KEYS + 1u - i;
        uint32_t k;
        lnv_strbuf_clear(&out);
        LNV_CHECK_OK(lnv_strbuf_append_cstr(&out, "{\"version\":1,\"schema_version\":1,\"values\":{"));
        for (k = 0; k < count; ++k) (void)lnv_strbuf_appendf(&out, "%s\"k%u\":%u", k == 0u ? "" : ",", k, k);
        LNV_CHECK_OK(lnv_strbuf_append_cstr(&out, "}}"));
        LNV_CHECK_EQ_INT(lnv_settings_load_json(s, LNV_SETTINGS_LAYER_USER, out.data, out.len, &rep), i == 0u ? LNV_ERR_INVALID_DATA : LNV_OK);
        LNV_CHECK(rep.corrupt == (i == 0u));
    }
    lnv_strbuf_destroy(&out);
    lnv_settings_destroy(s);
    lnv_context_destroy(ctx);
}

/* No system can open such a path, and 32767 characters are the most that Windows can be asked for. Nothing is loaded, and nothing is mistaken for a file that is too large. */
static void test_settings_path_too_long(void)
{
    const LnvSettingsLayer U = LNV_SETTINGS_LAYER_USER;
    static char path[40001];
    LnvContext *ctx = NULL;
    LnvSettings *s = NULL;
    LnvSettingsLoadReport rep = lnv_settings_load_report_default();
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_settings_create(ctx, NULL, &s) == LNV_OK);
    memset(path, 'a', sizeof(path) - 1u);
    LNV_CHECK_EQ_INT(lnv_settings_load_file(s, U, path, &rep), LNV_ERR_IO);
    LNV_CHECK(!rep.corrupt && !rep.newer_version && !rep.file_missing);
    LNV_CHECK_OK(lnv_settings_set_i64(s, U, "a", 1));
    LNV_CHECK_EQ_INT(lnv_settings_save_file(s, U, path), LNV_ERR_IO);
    lnv_settings_destroy(s);
    lnv_context_destroy(ctx);
}

/* [KI-1205] Streaming future-version probe caps scanned bytes at LNV_SETTINGS_MAX_JSON_BYTES,
 * treats undecided-at-cap files as unclear (LNV_ERR_IO, untouched), and never wraps depth. */
static void test_settings_probe_bounded_and_depth_guard(void)
{
    const LnvSettingsLayer U = LNV_SETTINGS_LAYER_USER;
    LnvContext *ctx = NULL;
    LnvSettings *s = NULL;
    LnvSettingsLoadReport rep = lnv_settings_load_report_default();
    FilesFolder f;
    const char *p_sparse, *p_late_v2, *p_v1_big, *p_v2_big;
    const int64_t sparse_sz = (int64_t)(8u * 1024u * 1024u);
    const size_t over_sz = (size_t)LNV_SETTINGS_MAX_JSON_BYTES + 256u;
    char *big = NULL;

    LNV_CHECK(faulty_settings_vp_depth_clamped());

    LNV_REQUIRE(files_folder_begin(&f, "probelim"));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(faulty_settings_create(ctx, NULL, &s) == LNV_OK);
    p_sparse = files_in(&f, "sparse.json");
    p_late_v2 = files_in(&f, "late_v2.json");
    p_v1_big = files_in(&f, "v1_big.json");
    p_v2_big = files_in(&f, "v2_big.json");

    /* 1. 8 MiB sparse file starting with {"a":" must stop at 1 MiB and be treated as unclear (LNV_ERR_IO, untouched). */
    LNV_REQUIRE(files_write(p_sparse, "{\"a\":\"", 6u) && files_set_size(p_sparse, sparse_sz));
    memset(&settings_faults, 0, sizeof(settings_faults));
    rep = lnv_settings_load_report_default();
    LNV_CHECK_EQ_INT(faulty_settings_load_file(s, U, p_sparse, &rep), LNV_ERR_IO);
    LNV_CHECK(!rep.corrupt && !rep.newer_version && rep.backup_path[0] == '\0');
    LNV_CHECK_EQ_U64((uint64_t)settings_faults.bytes_read, (uint64_t)LNV_SETTINGS_MAX_JSON_BYTES);
    LNV_CHECK(files_exists(p_sparse) && files_count(f.path) == 1);

    LNV_CHECK_OK(faulty_settings_set_i64(s, U, "k", 1));
    memset(&settings_faults, 0, sizeof(settings_faults));
    LNV_CHECK_EQ_INT(faulty_settings_save_file(s, U, p_sparse), LNV_ERR_IO);
    LNV_CHECK_EQ_U64((uint64_t)settings_faults.bytes_read, (uint64_t)LNV_SETTINGS_MAX_JSON_BYTES);
    LNV_CHECK(files_exists(p_sparse) && files_count(f.path) == 1);
    LNV_CHECK(files_remove(p_sparse));

    /* 2. File with "version":2 placed past 1 MiB must be treated as unclear (LNV_ERR_IO, not renamed/overwritten). */
    big = (char *)malloc(over_sz);
    LNV_REQUIRE(big != NULL);
    memset(big, 'a', over_sz);
    memcpy(big, "{\"a\":\"", 6u);
    memcpy(big + over_sz - 15u, "\",\"version\":2}", 15u);
    LNV_REQUIRE(files_write(p_late_v2, big, over_sz - 1u));
    memset(&settings_faults, 0, sizeof(settings_faults));
    rep = lnv_settings_load_report_default();
    LNV_CHECK_EQ_INT(faulty_settings_load_file(s, U, p_late_v2, &rep), LNV_ERR_IO);
    LNV_CHECK(!rep.corrupt && !rep.newer_version && rep.backup_path[0] == '\0');
    LNV_CHECK_EQ_U64((uint64_t)settings_faults.bytes_read, (uint64_t)LNV_SETTINGS_MAX_JSON_BYTES);
    LNV_CHECK(files_exists(p_late_v2) && files_count(f.path) == 1);
    memset(&settings_faults, 0, sizeof(settings_faults));
    LNV_CHECK_EQ_INT(faulty_settings_save_file(s, U, p_late_v2), LNV_ERR_IO);
    LNV_CHECK_EQ_U64((uint64_t)settings_faults.bytes_read, (uint64_t)LNV_SETTINGS_MAX_JSON_BYTES);
    LNV_CHECK(files_exists(p_late_v2) && files_count(f.path) == 1);
    LNV_CHECK(files_remove(p_late_v2));

    /* 3. >1 MiB file with "version":2 at front is still recognized quickly as newer_version. */
    memset(big, 'a', over_sz);
    memcpy(big, "{\"version\":2,\"pad\":\"", 20u);
    memcpy(big + over_sz - 2u, "\"}", 2u);
    LNV_REQUIRE(files_write(p_v2_big, big, over_sz));
    memset(&settings_faults, 0, sizeof(settings_faults));
    rep = lnv_settings_load_report_default();
    LNV_CHECK_EQ_INT(faulty_settings_load_file(s, U, p_v2_big, &rep), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(rep.newer_version && !rep.corrupt && rep.backup_path[0] == '\0');
    LNV_CHECK(settings_faults.bytes_read <= 4096u);
    LNV_CHECK(files_remove(p_v2_big));

    /* 4. >1 MiB file with "version":1 at front stops quickly and is treated as corrupt (>1 MiB v1). */
    memset(big, 'a', over_sz);
    memcpy(big, "{\"version\":1,\"pad\":\"", 20u);
    memcpy(big + over_sz - 2u, "\"}", 2u);
    LNV_REQUIRE(files_write(p_v1_big, big, over_sz));
    memset(&settings_faults, 0, sizeof(settings_faults));
    rep = lnv_settings_load_report_default();
    LNV_CHECK_EQ_INT(faulty_settings_load_file(s, U, p_v1_big, &rep), LNV_ERR_INVALID_DATA);
    LNV_CHECK(rep.corrupt && !rep.newer_version && rep.backup_path[0] != '\0');
    LNV_CHECK(settings_faults.bytes_read <= 4096u);

    free(big);
    memset(&settings_faults, 0, sizeof(settings_faults));
    faulty_settings_destroy(s);
    lnv_context_destroy(ctx);
    files_folder_end(&f);
}

/* [KI-1210] Re-entrant load of another layer inside a migrate callback preserves outer
 * in_load_migrate and migrate_keys during and after the inner load, and handles destroy safely. */
typedef struct StMigReentCtx_ {
    const char *p_user;
    const char *p_ws;
    int u_notify_count;
    int ws_notify_count;
    int64_t u_seen_val;
    int mode; /* 0: nested v1->v1 migrate, 1: nested v1->v2 listener, 2: destroy in inner migrate (ok),
               * 3: destroy in inner migrate (fail), 4: destroy in inner load_file migrate */
    LnvResult inner_save_u;
    LnvResult inner_save_ws;
    LnvResult after_save_u;
    LnvResult inner_load_r;
} StMigReentCtx_;

static void st_mig_reent_lis_(LnvSettings *s, const char *key, LnvSettingsLayer eff, void *user)
{
    StMigReentCtx_ *c = (StMigReentCtx_ *)user;
    LNV_UNUSED(eff);
    if (strcmp(key, "u_k") == 0) {
        c->u_notify_count++;
        (void)lnv_settings_get_i64(s, "u_k", &c->u_seen_val);
    } else if (strcmp(key, "ws_k") == 0) {
        c->ws_notify_count++;
        if (c->mode == 1) {
            c->inner_save_u = lnv_settings_save_file(s, LNV_SETTINGS_LAYER_USER, c->p_user);
            (void)lnv_settings_set_i64(s, LNV_SETTINGS_LAYER_USER, "u_k", 55);
        }
    }
}

static LnvResult st_mig_reent_cb_(uint32_t from_sv, LnvSettingsLayer layer,
                                  LnvSettings *s, void *user)
{
    static const char k_ws_v1[] = "{\"version\":1,\"schema_version\":1,\"values\":{\"ws_k\":10}}";
    static const char k_ws_v2[] = "{\"version\":1,\"schema_version\":2,\"values\":{\"ws_k\":20}}";
    StMigReentCtx_ *c = (StMigReentCtx_ *)user;
    LNV_UNUSED(from_sv);

    if (layer == LNV_SETTINGS_LAYER_USER) {
        if (c->mode == 0) {
            c->inner_load_r = lnv_settings_load_json(s, LNV_SETTINGS_LAYER_WORKSPACE,
                                                     k_ws_v1, sizeof(k_ws_v1) - 1u, NULL);
            c->after_save_u = lnv_settings_save_file(s, LNV_SETTINGS_LAYER_USER, c->p_user);
            (void)lnv_settings_set_i64(s, LNV_SETTINGS_LAYER_USER, "u_k", 300);
        } else if (c->mode == 1) {
            c->inner_load_r = lnv_settings_load_json(s, LNV_SETTINGS_LAYER_WORKSPACE,
                                                     k_ws_v2, sizeof(k_ws_v2) - 1u, NULL);
            c->after_save_u = lnv_settings_save_file(s, LNV_SETTINGS_LAYER_USER, c->p_user);
            (void)lnv_settings_set_i64(s, LNV_SETTINGS_LAYER_USER, "u_k", 66);
        } else if (c->mode == 2 || c->mode == 3) {
            c->inner_load_r = lnv_settings_load_json(s, LNV_SETTINGS_LAYER_WORKSPACE,
                                                     k_ws_v1, sizeof(k_ws_v1) - 1u, NULL);
        } else if (c->mode == 4) {
            c->inner_load_r = lnv_settings_load_file(s, LNV_SETTINGS_LAYER_WORKSPACE,
                                                     c->p_ws, NULL);
        }
        return LNV_OK;
    }

    /* Inner WORKSPACE migrate callback. */
    if (c->mode == 0) {
        c->inner_save_ws = lnv_settings_save_file(s, LNV_SETTINGS_LAYER_WORKSPACE, c->p_ws);
        c->inner_save_u = lnv_settings_save_file(s, LNV_SETTINGS_LAYER_USER, c->p_user);
        (void)lnv_settings_set_i64(s, LNV_SETTINGS_LAYER_WORKSPACE, "ws_k", 11);
        /* Mutating outer USER's migrating key during inner migrate must not notify prematurely. */
        (void)lnv_settings_set_i64(s, LNV_SETTINGS_LAYER_USER, "u_k", 200);
        return LNV_OK;
    }
    if (c->mode == 2 || c->mode == 4) {
        lnv_settings_destroy(s);
        return LNV_OK;
    }
    if (c->mode == 3) {
        lnv_settings_destroy(s);
        return LNV_ERR_IO;
    }
    return LNV_OK;
}

static void test_settings_migrate_reentrant_load(void)
{
    static const char k_u_v1[] = "{\"version\":1,\"schema_version\":1,\"values\":{\"u_k\":1}}";
    static const char k_ws_v1[] = "{\"version\":1,\"schema_version\":1,\"values\":{\"ws_k\":10}}";
    const LnvSettingsLayer U = LNV_SETTINGS_LAYER_USER;
    LnvTrackingAllocator tr;
    LnvAllocStats stats;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    FilesFolder f;
    char p_u[512], p_ws[512];
    int mode;

    LNV_REQUIRE(files_folder_begin(&f, "migre"));
    (void)snprintf(p_u, sizeof(p_u), "%s/u.json", f.path);
    (void)snprintf(p_ws, sizeof(p_ws), "%s/ws.json", f.path);
    LNV_REQUIRE(files_write(p_u, k_u_v1, sizeof(k_u_v1) - 1u));
    LNV_REQUIRE(files_write(p_ws, k_ws_v1, sizeof(k_ws_v1) - 1u));

    LNV_REQUIRE(lnv_tracking_allocator_init(&tr, NULL) == LNV_OK);
    cd.allocator = &tr.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    for (mode = 0; mode < 5; ++mode) {
        StMigReentCtx_ mc;
        LnvSettingsDesc sd = lnv_settings_desc_default();
        LnvSettings *s = NULL;
        LnvSettingsListenerId lid = 0u;
        memset(&mc, 0, sizeof(mc));
        mc.p_user = p_u;
        mc.p_ws = p_ws;
        mc.mode = mode;
        sd.schema_version = 2u;
        sd.migrate = st_mig_reent_cb_;
        sd.migrate_user = &mc;

        LNV_REQUIRE(lnv_settings_create(ctx, &sd, &s) == LNV_OK);
        LNV_CHECK_OK(lnv_settings_add_listener(s, NULL, st_mig_reent_lis_, &mc, &lid));
        if (mode == 4) {
            LNV_CHECK_OK(lnv_settings_load_file(s, U, p_u, NULL));
        } else {
            LNV_CHECK_OK(lnv_settings_load_json(s, U, k_u_v1, sizeof(k_u_v1) - 1u, NULL));
        }
        if (mode == 0) {
            LNV_CHECK_OK(mc.inner_load_r);
            LNV_CHECK_EQ_INT(mc.inner_save_ws, LNV_ERR_PRECONDITION);
            LNV_CHECK_EQ_INT(mc.inner_save_u, LNV_ERR_PRECONDITION);
            LNV_CHECK_EQ_INT(mc.after_save_u, LNV_ERR_PRECONDITION);
            LNV_CHECK_EQ_INT(mc.u_notify_count, 1);
            LNV_CHECK_EQ_INT(mc.ws_notify_count, 1);
            LNV_CHECK_EQ_INT((int)mc.u_seen_val, 300);
            /* Saving works again once outer migrate has returned. */
            LNV_CHECK_OK(lnv_settings_save_file(s, U, p_u));
            LNV_CHECK(st_has_(p_u, "\"u_k\":300"));
            LNV_REQUIRE(files_write(p_u, k_u_v1, sizeof(k_u_v1) - 1u));
            lnv_settings_destroy(s);
        } else if (mode == 1) {
            LNV_CHECK_OK(mc.inner_load_r);
            LNV_CHECK_EQ_INT(mc.inner_save_u, LNV_ERR_PRECONDITION);
            LNV_CHECK_EQ_INT(mc.after_save_u, LNV_ERR_PRECONDITION);
            LNV_CHECK_EQ_INT(mc.u_notify_count, 1);
            LNV_CHECK_EQ_INT(mc.ws_notify_count, 1);
            LNV_CHECK_EQ_INT((int)mc.u_seen_val, 66);
            lnv_settings_destroy(s);
        } else if (mode == 2 || mode == 4) {
            /* s was already destroyed inside inner migrate. */
            LNV_CHECK_OK(mc.inner_load_r);
            LNV_CHECK_EQ_INT(mc.u_notify_count, 0);
            LNV_CHECK_EQ_INT(mc.ws_notify_count, 0);
        } else {
            LNV_CHECK_EQ_INT(mc.inner_load_r, LNV_ERR_IO);
            LNV_CHECK_EQ_INT(mc.u_notify_count, 0);
            LNV_CHECK_EQ_INT(mc.ws_notify_count, 0);
        }
    }

    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &stats);
    LNV_CHECK_EQ_U64(stats.live_count, 0u);
    lnv_tracking_allocator_destroy(&tr);
    files_folder_end(&f);
}

/* [KI-1211] lnv_settings_set_string_array must check key, owner thread, and destroy_pending
 * before allocating its temporary array, matching all other lnv_settings_set_* entry points. */
typedef struct StArrThreadCtx_ {
    LnvSettings *s;
    LnvResult res;
} StArrThreadCtx_;

static void st_arr_wrong_thread_fn_(void *user)
{
    static const char *const k_items[] = {"one", "two"};
    StArrThreadCtx_ *c = (StArrThreadCtx_ *)user;
    c->res = lnv_settings_set_string_array(c->s, LNV_SETTINGS_LAYER_USER, "k", k_items, 2u);
}

typedef struct StArrDestroyCtx_ {
    LnvTrackingAllocator *tr;
    LnvResult arr_res;
    LnvResult i64_res;
    uint64_t alloc_before;
    uint64_t alloc_after;
} StArrDestroyCtx_;

static void st_arr_destroy_lis_(LnvSettings *s, const char *key, LnvSettingsLayer eff, void *user)
{
    static const char *const k_items[] = {"a"};
    StArrDestroyCtx_ *c = (StArrDestroyCtx_ *)user;
    LnvAllocStats st;
    LNV_UNUSED(key);
    LNV_UNUSED(eff);
    lnv_settings_destroy(s);
    lnv_tracking_allocator_stats(c->tr, &st);
    c->alloc_before = st.total_count + st.failed_count;
    lnv_tracking_allocator_fail_after(c->tr, 0);
    c->arr_res = lnv_settings_set_string_array(s, LNV_SETTINGS_LAYER_USER, "k2", k_items, 1u);
    c->i64_res = lnv_settings_set_i64(s, LNV_SETTINGS_LAYER_USER, "k2", 1);
    lnv_tracking_allocator_fail_after(c->tr, -1);
    lnv_tracking_allocator_stats(c->tr, &st);
    c->alloc_after = st.total_count + st.failed_count;
}

static void test_settings_set_string_array_preconditions(void)
{
    static const char *const k_items[] = {"alpha", "beta"};
    const LnvSettingsLayer U = LNV_SETTINGS_LAYER_USER;
    LnvTrackingAllocator tr;
    LnvAllocStats before, after;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvSettings *s = NULL;
    LnvThread *th = NULL;
    StArrThreadCtx_ tc;
    StArrDestroyCtx_ dc;
    LnvSettingsListenerId lid = 0u;

    LNV_REQUIRE(lnv_tracking_allocator_init(&tr, NULL) == LNV_OK);
    cd.allocator = &tr.iface;
    cd.flags |= LNV_CONTEXT_CHECK_THREAD;   /* a release build does not check it by itself */
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_settings_create(ctx, NULL, &s) == LNV_OK);

    /* 1. Invalid keys (NULL, empty, invalid UTF-8) fail before any allocation. */
    lnv_tracking_allocator_stats(&tr, &before);
    lnv_tracking_allocator_fail_after(&tr, 0);
    LNV_CHECK_EQ_INT(lnv_settings_set_string_array(s, U, NULL, k_items, 2u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_settings_set_string_array(s, U, "", k_items, 2u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_settings_set_string_array(s, U, "\xFF", k_items, 2u), LNV_ERR_INVALID_ARGUMENT);
    lnv_tracking_allocator_fail_after(&tr, -1);
    lnv_tracking_allocator_stats(&tr, &after);
    LNV_CHECK_EQ_U64(after.total_count + after.failed_count, before.total_count + before.failed_count);

    /* 2. Wrong thread fails with LNV_ERR_WRONG_THREAD without touching s->alloc. */
    lnv_tracking_allocator_stats(&tr, &before);
    lnv_tracking_allocator_fail_after(&tr, 0);
    tc.s = s;
    tc.res = LNV_OK;
    LNV_REQUIRE(lnv_thread_create(NULL, st_arr_wrong_thread_fn_, &tc, NULL, &th) == LNV_OK);
    lnv_thread_join(th);
    lnv_tracking_allocator_fail_after(&tr, -1);
    lnv_tracking_allocator_stats(&tr, &after);
    LNV_CHECK_EQ_INT(tc.res, LNV_ERR_WRONG_THREAD);
    LNV_CHECK_EQ_U64(after.total_count + after.failed_count, before.total_count + before.failed_count);

    /* 3. destroy_pending fails with LNV_ERR_STALE_HANDLE (same as set_i64) without allocating. */
    memset(&dc, 0, sizeof(dc));
    dc.tr = &tr;
    LNV_CHECK_OK(lnv_settings_add_listener(s, NULL, st_arr_destroy_lis_, &dc, &lid));
    LNV_CHECK_OK(lnv_settings_set_i64(s, U, "trigger", 1));
    LNV_CHECK_EQ_INT(dc.i64_res, LNV_ERR_STALE_HANDLE);
    LNV_CHECK_EQ_INT(dc.arr_res, dc.i64_res);
    LNV_CHECK_EQ_U64(dc.alloc_after, dc.alloc_before);

    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &after);
    LNV_CHECK_EQ_U64(after.live_count, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

/* KI-1213: streaming version probe only accepts JSON integer + optional decimal fraction;
 * exponents and malformed syntax mark unclear (LNV_ERR_IO on >1 MiB, JSON parser decides on <=1 MiB). */
static void test_settings_version_probe_exponents_and_malformed(void)
{
    char dir[512], path[576], readback[256];
    LnvContext *ctx = NULL;
    LnvSettings *s = NULL;
    LnvSettingsLoadReport rep;
    const LnvSettingsLayer U = LNV_SETTINGS_LAYER_USER;
    size_t i;
    st_make_temp_dir_(dir, sizeof(dir), "vprobe");
    (void)snprintf(path, sizeof(path), "%s/settings.json", dir);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_settings_create(ctx, NULL, &s) == LNV_OK);

    /* Small corrupt cases: negative exponents, <= 1.0 floats/exponents, malformed syntax. */
    {
        static const char *const k_corrupt[] = {
            "{\"version\":1e-5,\"schema_version\":1,\"values\":{}}",
            "{\"version\":2e-1,\"schema_version\":1,\"values\":{}}",
            "{\"version\":2..--,\"schema_version\":1,\"values\":{}}",
            "{\"version\":2.,\"schema_version\":1,\"values\":{}}",
            "{\"version\":01,\"schema_version\":1,\"values\":{}}",
            "{\"version\":1.0,\"schema_version\":1,\"values\":{}}",
            "{\"version\":1e0,\"schema_version\":1,\"values\":{}}",
            "{\"version\":0.5,\"schema_version\":1,\"values\":{}}",
        };
        for (i = 0u; i < sizeof(k_corrupt) / sizeof(k_corrupt[0]); ++i) {
            st_write_raw_(path, k_corrupt[i], strlen(k_corrupt[i]));
            rep = lnv_settings_load_report_default();
            LNV_CHECK_EQ_INT(lnv_settings_load_file(s, U, path, &rep), LNV_ERR_INVALID_DATA);
            LNV_CHECK(rep.corrupt && !rep.newer_version && !rep.read_only);
            if (rep.backup_path[0] != '\0') st_rm_file_(rep.backup_path);
            LNV_CHECK_OK(lnv_settings_clear_layer(s, U));
        }
    }

    /* Small newer-version cases: decimal > 1 (2.5) and exponent > 1 (0.5e1 == 5, 1e2 == 100). */
    {
        static const struct {
            const char *json;
            uint32_t want_ver;
        } k_newer[] = {
            {"{\"version\":2.5,\"schema_version\":1,\"values\":{}}", 2u},
            {"{\"version\":0.5e1,\"schema_version\":1,\"values\":{}}", 5u},
            {"{\"version\":1e2,\"schema_version\":1,\"values\":{}}", 100u},
        };
        for (i = 0u; i < sizeof(k_newer) / sizeof(k_newer[0]); ++i) {
            st_write_raw_(path, k_newer[i].json, strlen(k_newer[i].json));
            rep = lnv_settings_load_report_default();
            LNV_CHECK_EQ_INT(lnv_settings_load_file(s, U, path, &rep), LNV_ERR_UNSUPPORTED);
            LNV_CHECK(rep.newer_version && rep.read_only && !rep.corrupt && rep.backup_path[0] == '\0');
            LNV_CHECK_EQ_U64(rep.loaded_format_version, k_newer[i].want_ver);
            LNV_CHECK(st_file_exists_(path));
            LNV_CHECK_EQ_INT(lnv_settings_save_file(s, U, path), LNV_ERR_PRECONDITION);
            LNV_CHECK_OK(lnv_settings_clear_layer(s, U));
            LNV_CHECK_EQ_INT(lnv_settings_save_file(s, U, path), LNV_ERR_PRECONDITION);
            LNV_CHECK(st_read_raw_(path, readback, sizeof(readback)) == strlen(k_newer[i].json));
        }
    }

    /* Oversized (>1 MiB) files with exponent or malformed version: probe is unclear -> LNV_ERR_IO, untouched. */
    {
        static const char *const k_unclear_hdr[] = {
            "{\"version\":1e-5,\"pad\":\"",
            "{\"version\":0.5e1,\"pad\":\"",
            "{\"version\":2..--,\"pad\":\"",
            "{\"version\":2.,\"pad\":\"",
        };
        const size_t big_len = LNV_SETTINGS_MAX_JSON_BYTES + 128u;
        char *big = (char *)malloc(big_len + 1u);
        LNV_REQUIRE(big != NULL);
        for (i = 0u; i < sizeof(k_unclear_hdr) / sizeof(k_unclear_hdr[0]); ++i) {
            const size_t hlen = strlen(k_unclear_hdr[i]);
            memcpy(big, k_unclear_hdr[i], hlen);
            memset(big + hlen, 'a', big_len - hlen - 2u);
            memcpy(big + big_len - 2u, "\"}", 2u);
            big[big_len] = '\0';
            st_write_raw_(path, big, big_len);
            rep = lnv_settings_load_report_default();
            LNV_CHECK_EQ_INT(lnv_settings_load_file(s, U, path, &rep), LNV_ERR_IO);
            LNV_CHECK(!rep.corrupt && !rep.newer_version && rep.backup_path[0] == '\0');
            LNV_CHECK(st_file_exists_(path));
            LNV_CHECK_OK(lnv_settings_clear_layer(s, U));
            LNV_CHECK_EQ_INT(lnv_settings_save_file(s, U, path), LNV_ERR_IO);
            LNV_CHECK(st_file_exists_(path));
        }
        free(big);
    }

    lnv_settings_destroy(s);
    lnv_context_destroy(ctx);
    st_rm_file_(path);
    st_rm_dir_(dir);
}

/* [KI-2147] Two instances saving within milliseconds: detect disk change before writeback and re-merge,
 * including when a corrupt file was replaced by a valid one before .corrupt rename, with bounded retries. */
static LnvSettings *st_peer_;
static const char *st_peer_path_;
static int st_peer_mode_; /* 1: once on call 1, 2: every call */

static void st_peer_intervenes_(int call)
{
    const LnvSettingsLayer U = LNV_SETTINGS_LAYER_USER;
    if (st_peer_mode_ == 1 && call != 1) return;
    if (st_peer_mode_ == 2) {
        LNV_CHECK_OK(lnv_settings_set_i64(st_peer_, U, "peer", (int64_t)call));
    }
    LNV_CHECK_OK(lnv_settings_save_file(st_peer_, U, st_peer_path_));
}

static void test_settings_concurrent_save_remerge(void)
{
    const LnvSettingsLayer U = LNV_SETTINGS_LAYER_USER;
    LnvContext *ctx = NULL;
    FilesFolder f;
    char path[FILES_PATH_MAX];

    LNV_REQUIRE(files_folder_begin(&f, "ki2147"));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    (void)snprintf(path, sizeof(path), "%s/s.json", f.path);
    st_peer_path_ = path;

    /* 1. Existing valid file: A and B both loaded base=0; B saves b=2 while A is about to write a=1. */
    {
        LnvSettings *a = NULL, *b = NULL, *v = NULL;
        LnvSettingsLoadReport rep = lnv_settings_load_report_default();
        int64_t vb = -1, va = -1, vbase = -1;
        LNV_REQUIRE(lnv_settings_create(ctx, NULL, &v) == LNV_OK);
        LNV_CHECK_OK(lnv_settings_set_i64(v, U, "base", 0));
        LNV_CHECK_OK(lnv_settings_save_file(v, U, path));

        LNV_REQUIRE(faulty_settings_create(ctx, NULL, &a) == LNV_OK && lnv_settings_create(ctx, NULL, &b) == LNV_OK);
        LNV_CHECK_OK(faulty_settings_load_file(a, U, path, &rep));
        LNV_CHECK_OK(lnv_settings_load_file(b, U, path, &rep));
        LNV_CHECK_OK(faulty_settings_set_i64(a, U, "a", 1));
        LNV_CHECK_OK(lnv_settings_set_i64(b, U, "b", 2));

        memset(&settings_faults, 0, sizeof(settings_faults));
        st_peer_ = b;
        st_peer_mode_ = 1;
        settings_faults.after_save_begin = st_peer_intervenes_;
        LNV_CHECK_OK(faulty_settings_save_file(a, U, path));
        LNV_CHECK_EQ_INT(settings_faults.save_begins, 2);
        LNV_CHECK_EQ_INT(files_count(f.path), 1);

        LNV_CHECK_OK(lnv_settings_load_file(v, U, path, &rep));
        LNV_CHECK(lnv_settings_get_i64(v, "base", &vbase) == LNV_OK && vbase == 0);
        LNV_CHECK(lnv_settings_get_i64(v, "a", &va) == LNV_OK && va == 1);
        LNV_CHECK(lnv_settings_get_i64(v, "b", &vb) == LNV_OK && vb == 2);

        faulty_settings_destroy(a);
        lnv_settings_destroy(b);
        lnv_settings_destroy(v);
        LNV_CHECK(files_remove(path));
    }

    /* 2. Corrupt file fixed by B between A's read and A's .corrupt rename: must NOT move B's good file to .corrupt. */
    {
        LnvSettings *a = NULL, *b = NULL, *v = NULL;
        LnvSettingsLoadReport rep = lnv_settings_load_report_default();
        int64_t va = -1, vb = -1;
        LNV_CHECK(files_write(path, "{broken", 7u));
        LNV_REQUIRE(faulty_settings_create(ctx, NULL, &a) == LNV_OK && lnv_settings_create(ctx, NULL, &b) == LNV_OK &&
                    lnv_settings_create(ctx, NULL, &v) == LNV_OK);
        LNV_CHECK_OK(faulty_settings_set_i64(a, U, "a", 11));
        LNV_CHECK_OK(lnv_settings_set_i64(b, U, "b", 22));

        memset(&settings_faults, 0, sizeof(settings_faults));
        st_peer_ = b;
        st_peer_mode_ = 1;
        settings_faults.after_save_begin = st_peer_intervenes_;
        LNV_CHECK_OK(faulty_settings_save_file(a, U, path));
        LNV_CHECK_EQ_INT(settings_faults.save_begins, 2);
        /* Only s.json and B's single .corrupt backup of "{broken" (not a second backup of B's valid file). */
        LNV_CHECK_EQ_INT(settings_faults.moves, 0);
        LNV_CHECK_OK(lnv_settings_load_file(v, U, path, &rep));
        LNV_CHECK(!rep.corrupt);
        LNV_CHECK(lnv_settings_get_i64(v, "a", &va) == LNV_OK && va == 11);
        LNV_CHECK(lnv_settings_get_i64(v, "b", &vb) == LNV_OK && vb == 22);

        faulty_settings_destroy(a);
        lnv_settings_destroy(b);
        lnv_settings_destroy(v);
    }

    /* Clean folder for cases 3 and 4. */
    files_folder_end(&f);
    LNV_REQUIRE(files_folder_begin(&f, "ki2147b"));
    (void)snprintf(path, sizeof(path), "%s/s.json", f.path);
    st_peer_path_ = path;

    /* 3. Oversized (>1 MiB) corrupt file replaced by B before .corrupt rename: A re-merges, no .corrupt by A. */
    {
        const size_t big_len = (size_t)LNV_SETTINGS_MAX_JSON_BYTES + 64u;
        char *big = (char *)malloc(big_len);
        LnvSettings *a = NULL, *b = NULL, *v = NULL;
        LnvSettingsLoadReport rep = lnv_settings_load_report_default();
        int64_t va = -1, vb = -1;
        LNV_REQUIRE(big != NULL);
        memset(big, 'x', big_len);
        LNV_CHECK(files_write(path, big, big_len));
        free(big);

        LNV_REQUIRE(faulty_settings_create(ctx, NULL, &a) == LNV_OK && lnv_settings_create(ctx, NULL, &b) == LNV_OK &&
                    lnv_settings_create(ctx, NULL, &v) == LNV_OK);
        LNV_CHECK_OK(faulty_settings_set_i64(a, U, "a", 31));
        LNV_CHECK_OK(lnv_settings_set_i64(b, U, "b", 32));

        memset(&settings_faults, 0, sizeof(settings_faults));
        st_peer_ = b;
        st_peer_mode_ = 1;
        settings_faults.after_save_begin = st_peer_intervenes_;
        LNV_CHECK_OK(faulty_settings_save_file(a, U, path));
        LNV_CHECK_EQ_INT(settings_faults.save_begins, 2);
        LNV_CHECK_EQ_INT(settings_faults.moves, 0);
        LNV_CHECK_OK(lnv_settings_load_file(v, U, path, &rep));
        LNV_CHECK(lnv_settings_get_i64(v, "a", &va) == LNV_OK && va == 31);
        LNV_CHECK(lnv_settings_get_i64(v, "b", &vb) == LNV_OK && vb == 32);

        faulty_settings_destroy(a);
        lnv_settings_destroy(b);
        lnv_settings_destroy(v);
    }

    /* 4. Persistent concurrent writer hits retry cap, returns LNV_ERR_IO, leaves no temp files and keeps peer's file. */
    files_folder_end(&f);
    LNV_REQUIRE(files_folder_begin(&f, "ki2147c"));
    (void)snprintf(path, sizeof(path), "%s/s.json", f.path);
    st_peer_path_ = path;
    {
        LnvSettings *a = NULL, *b = NULL, *v = NULL;
        LnvSettingsLoadReport rep = lnv_settings_load_report_default();
        int64_t vp = -1;
        LNV_REQUIRE(faulty_settings_create(ctx, NULL, &a) == LNV_OK && lnv_settings_create(ctx, NULL, &b) == LNV_OK &&
                    lnv_settings_create(ctx, NULL, &v) == LNV_OK);
        LNV_CHECK_OK(lnv_settings_set_i64(b, U, "peer", 0));
        LNV_CHECK_OK(lnv_settings_save_file(b, U, path));
        LNV_CHECK_OK(faulty_settings_load_file(a, U, path, &rep));
        LNV_CHECK_OK(faulty_settings_set_i64(a, U, "a", 99));

        memset(&settings_faults, 0, sizeof(settings_faults));
        st_peer_ = b;
        st_peer_mode_ = 2;
        settings_faults.after_save_begin = st_peer_intervenes_;
        LNV_CHECK_EQ_INT(faulty_settings_save_file(a, U, path), LNV_ERR_IO);
        LNV_CHECK(settings_faults.save_begins > 1 && settings_faults.save_begins <= 8);
        LNV_CHECK_EQ_INT(files_count(f.path), 1);
        LNV_CHECK_OK(lnv_settings_load_file(v, U, path, &rep));
        LNV_CHECK(lnv_settings_get_i64(v, "peer", &vp) == LNV_OK && vp == (int64_t)settings_faults.save_begins);

        /* 5. A volume on which a file has another number each time: that alone is no change, but one by somebody else still is. */
        memset(&settings_faults, 0, sizeof(settings_faults));
        settings_faults.new_numbers = true;
        LNV_CHECK_OK(faulty_settings_save_file(a, U, path));
        LNV_CHECK(settings_faults.save_begins == 1 && settings_faults.numbers >= 3u);
        LNV_CHECK_OK(faulty_settings_set_i64(a, U, "a", 100));
        LNV_CHECK_OK(lnv_settings_set_i64(b, U, "peer", 77));
        st_peer_mode_ = 1;
        settings_faults.save_begins = 0;
        settings_faults.after_save_begin = st_peer_intervenes_;
        LNV_CHECK_OK(faulty_settings_save_file(a, U, path));
        LNV_CHECK_EQ_INT(settings_faults.save_begins, 2);
        LNV_CHECK_OK(lnv_settings_load_file(v, U, path, &rep));
        LNV_CHECK(lnv_settings_get_i64(v, "peer", &vp) == LNV_OK && vp == 77);
        LNV_CHECK(lnv_settings_get_i64(v, "a", &vp) == LNV_OK && vp == 100);

        faulty_settings_destroy(a);
        lnv_settings_destroy(b);
        lnv_settings_destroy(v);
    }

    memset(&settings_faults, 0, sizeof(settings_faults));
    lnv_context_destroy(ctx);
    files_folder_end(&f);
}

LNV_TEST_SUITE(settings) = {
    {"settings.layers_types_and_roundtrip", test_settings_layers_types_and_roundtrip},
    {"settings.newer_version_and_corrupt_files", test_settings_newer_version_and_corrupt_files},
    {"settings.multi_instance_merge_and_symlink", test_settings_multi_instance_merge_and_symlink},
    {"settings.listeners_and_oom", test_settings_listeners_and_oom},
    {"settings.r74_blockers_and_limits", test_settings_r74_blockers_and_limits},
    {"settings.r77_b2_regressions", test_settings_r77_b2_regressions},
    {"settings.r77_b2_randomized_model", test_settings_r77_b2_randomized_model},
    {"settings.export_keeps_changes", test_settings_export_keeps_changes},
    {"settings.export_merges_after_replace", test_settings_export_merges_after_replace},
    {"settings.unread_file", test_settings_unread_file},
    {"settings.text_of_before", test_settings_text_of_before},
    {"settings.corrupt_file_stays_until_written", test_settings_corrupt_file_stays_until_written},
    {"settings.path_too_long", test_settings_path_too_long},
    {"settings.probe_bounded_and_depth_guard", test_settings_probe_bounded_and_depth_guard},
    {"settings.version_probe_exponents_and_malformed", test_settings_version_probe_exponents_and_malformed},
    {"settings.migrate_reentrant_load", test_settings_migrate_reentrant_load},
    {"settings.set_string_array_preconditions", test_settings_set_string_array_preconditions},
    {"settings.corrupt_file_keeps_all", test_settings_corrupt_file_keeps_all},
    {"settings.corrupt_file_comes_back", test_settings_corrupt_file_comes_back},
    {"settings.concurrent_save_remerge", test_settings_concurrent_save_remerge},
#if defined(_WIN32)
    {"settings.read_while_replaced", test_settings_read_while_replaced},
    {"settings.no_streams", test_settings_no_streams},
#else
    {"settings.modes", test_settings_modes},
    {"settings.pipes_and_special_files", test_settings_pipes_and_special_files},
#endif
#if defined(_WIN32)
    {"settings.save_while_open", test_settings_save_while_open},
    {"settings.through_links", test_settings_through_links},
#endif
};
LNV_TEST_SUITE_COUNT(settings);
