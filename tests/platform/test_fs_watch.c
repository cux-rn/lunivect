/*
 * Lunivect Platform - tests for LnvFsWatch (RFC-0035, T5-OPUS-S).
 * SPDX-License-Identifier: MIT
 *
 * Three layers:
 *   - rules of the queue with a fake clock (queue_*), and the same checked against a model file system;
 *   - scripts on a real folder: an application that only follows the events (fsw_model.h) must end up with what is
 *     on the disk, and every directory must still report changes afterwards;
 *   - random operations on real folders with the same check (random_ops), also in the middle of a listing
 *     (random_ops_while_listing).
 * Nothing here depends on how fast the machine is: every wait ends when its condition is met, or fails after 10 s.
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1 /* syscall() */
#elif !defined(_WIN32) && !defined(__APPLE__) && !defined(_XOPEN_SOURCE)
#  define _XOPEN_SOURCE 700
#elif defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#  define _DARWIN_C_SOURCE 1
#endif
#include "lnv_test.h"

#include "fsw_model.h"

#include "lunivect/fs_watch.h"
#include "lunivect/core/alloc.h"
#include "lunivect/core/atomic.h"
#include "lunivect/core/context.h"
#include "lunivect/core/text.h"
#include "lunivect/core/thread.h"
#include "lunivect/core/time.h"

#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <winioctl.h>
#else
#  include <dirent.h>
#  include <errno.h>
#  include <fcntl.h>
#  include <sys/stat.h>
#  include <sys/types.h>
#  include <unistd.h>
#endif
#if defined(LNV_PLATFORM_LINUX)
#  include <sched.h>
#  include <sys/mount.h>
#  include <sys/syscall.h>
#  include <sys/wait.h>
#  include <time.h>
#endif
#if defined(LNV_PLATFORM_MACOS)
#  include <spawn.h>
#  include <sys/wait.h>
extern char **environ;
#endif

#define TFSW_PATH_ 1024

/* ==== Folder operations ===================================================================== */

static bool tfsw_join_(char *out, size_t cap, const char *a, const char *b)
{
    int n = b[0] != '\0' ? snprintf(out, cap, "%s/%s", a, b) : snprintf(out, cap, "%s", a);
    if (n >= 0 && (size_t)n < cap) return true;
    out[0] = '\0';
    return false;
}

#if defined(_WIN32)

/* "\\?\" form, so that long paths work whatever the machine is set to. */
static bool tfsw_wide_(const char *utf8, WCHAR *out)
{
    size_t n = 0u, i;
    memcpy(out, L"\\\\?\\", 4u * sizeof(WCHAR));
    if (lnv_utf8_to_utf16(utf8, strlen(utf8), (uint16_t *)out + 4, TFSW_PATH_ - 5u, &n) != LNV_OK) return false;
    out[4u + n] = L'\0';
    for (i = 4u; i < 4u + n; ++i) {
        if (out[i] == L'/') out[i] = L'\\';
    }
    return true;
}

static bool tfsw_mkdir_(const char *path)
{
    WCHAR w[TFSW_PATH_];
    return tfsw_wide_(path, w) && CreateDirectoryW(w, NULL) != FALSE;
}

static bool tfsw_write_(const char *path, const char *data)
{
    WCHAR w[TFSW_PATH_];
    DWORD written = 0u;
    HANDLE h;
    BOOL ok;
    if (!tfsw_wide_(path, w)) return false;
    h = CreateFileW(w, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, CREATE_ALWAYS,
                    FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    ok = WriteFile(h, data, (DWORD)strlen(data), &written, NULL);
    CloseHandle(h);
    return ok != FALSE;
}

static int tfsw_read_(const char *path)
{
    WCHAR w[TFSW_PATH_];
    char text[32];
    DWORD n = 0u;
    HANDLE h;
    BOOL ok;
    if (!tfsw_wide_(path, w)) return -1;
    h = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0u, NULL);
    if (h == INVALID_HANDLE_VALUE) return -1;
    ok = ReadFile(h, text, sizeof(text) - 1u, &n, NULL);
    CloseHandle(h);
    if (!ok) return -1;
    text[n] = '\0';
    return atoi(text);
}

static bool tfsw_rename_(const char *from, const char *to)
{
    WCHAR f[TFSW_PATH_], t[TFSW_PATH_];
    return tfsw_wide_(from, f) && tfsw_wide_(to, t) && MoveFileExW(f, t, MOVEFILE_REPLACE_EXISTING) != FALSE;
}

typedef void (*TfswListFn_)(void *user, const char *name, bool is_dir);

static void tfsw_list_(const char *path, TfswListFn_ fn, void *user)
{
    WCHAR w[TFSW_PATH_];
    WIN32_FIND_DATAW fd;
    HANDLE h;
    size_t n;
    if (!tfsw_wide_(path, w)) return;
    n = wcslen(w);
    if (n + 3u > TFSW_PATH_) return;
    memcpy(w + n, L"\\*", 3u * sizeof(WCHAR));
    h = FindFirstFileW(w, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        char name[512];
        size_t len = 0u;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (lnv_utf16_to_utf8((const uint16_t *)fd.cFileName, wcslen(fd.cFileName), name, sizeof(name) - 1u, &len) != LNV_OK) continue;
        name[len] = '\0';
        fn(user, name, (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0u);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

/* Deletes whatever is there, with contents. Links are not followed. */
static bool tfsw_remove_(const char *path);

typedef struct TfswNames_ {
    char *text;        /* zero-terminated names, one after the other */
    size_t len, cap;
} TfswNames_;

static void tfsw_collect_(void *user, const char *name, bool is_dir)
{
    TfswNames_ *n = (TfswNames_ *)user;
    size_t l = strlen(name) + 1u;
    (void)is_dir;
    if (n->len + l > n->cap) {
        n->cap = (n->cap + l) * 2u;
        n->text = (char *)realloc(n->text, n->cap);
        if (n->text == NULL) abort();
    }
    memcpy(n->text + n->len, name, l);
    n->len += l;
}

static bool tfsw_remove_(const char *path)
{
    WCHAR w[TFSW_PATH_];
    TfswNames_ names;
    size_t at;
    if (!tfsw_wide_(path, w)) return false;
    if (DeleteFileW(w) || RemoveDirectoryW(w)) return true;
    if (GetLastError() != ERROR_DIR_NOT_EMPTY) return false;
    memset(&names, 0, sizeof(names));
    tfsw_list_(path, tfsw_collect_, &names);
    for (at = 0u; at < names.len; at += strlen(names.text + at) + 1u) {
        char child[TFSW_PATH_];
        if (tfsw_join_(child, sizeof(child), path, names.text + at)) (void)tfsw_remove_(child);
    }
    free(names.text);
    return RemoveDirectoryW(w) != FALSE;
}

static bool tfsw_temp_dir_(char *out, size_t cap)
{
    static LnvAtomicU32 seq = {0u};
    WCHAR base_w[512];
    char base[512];
    size_t len = 0u, i;
    DWORD n = GetTempPathW(512u, base_w);
    if (n == 0u || n >= 512u) return false;
    if (lnv_utf16_to_utf8((const uint16_t *)base_w, (size_t)n, base, sizeof(base) - 1u, &len) != LNV_OK) return false;
    while (len > 3u && (base[len - 1u] == '\\' || base[len - 1u] == '/')) len--;
    base[len] = '\0';
    for (i = 0u; i < len; ++i) {
        if (base[i] == '\\') base[i] = '/';
    }
    (void)snprintf(out, cap, "%s/lnv-fsw-%lu-%u-%llx", base, (unsigned long)GetCurrentProcessId(),
                   (unsigned)lnv_atomic_fetch_add_u32(&seq, 1u, LNV_ORDER_RELAXED), (unsigned long long)lnv_time_now_ns());
    return tfsw_mkdir_(out);
}

#else /* POSIX */

static bool tfsw_mkdir_(const char *path)
{
    return mkdir(path, 0755) == 0;
}

static bool tfsw_write_(const char *path, const char *data)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    size_t len = strlen(data);
    ssize_t n;
    if (fd < 0) return false;
    n = write(fd, data, len);
    return close(fd) == 0 && n == (ssize_t)len;
}

static int tfsw_read_(const char *path)
{
    char text[32];
    ssize_t n;
    int fd = open(path, O_RDONLY | O_NOFOLLOW);
    if (fd < 0) return -1;
    n = read(fd, text, sizeof(text) - 1u);
    close(fd);
    if (n < 0) return -1;
    text[n] = '\0';
    return atoi(text);
}

static bool tfsw_rename_(const char *from, const char *to)
{
    return rename(from, to) == 0;
}

typedef void (*TfswListFn_)(void *user, const char *name, bool is_dir);

static void tfsw_list_(const char *path, TfswListFn_ fn, void *user)
{
    DIR *d = opendir(path);
    struct dirent *ent;
    if (d == NULL) return;
    while ((ent = readdir(d)) != NULL) {
        struct stat st;
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        if (!lnv_utf8_validate(ent->d_name, strlen(ent->d_name), NULL)) continue;
        if (fstatat(dirfd(d), ent->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
        fn(user, ent->d_name, S_ISDIR(st.st_mode));
    }
    closedir(d);
}

/* Deletes whatever is there, with contents. Works on open directories only, so links are never followed. */
static bool tfsw_remove_at_(int parent, const char *name)
{
    DIR *d;
    struct dirent *ent;
    int fd;
    if (unlinkat(parent, name, 0) == 0) return true;
    fd = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    if (fd < 0) return unlinkat(parent, name, AT_REMOVEDIR) == 0;
    d = fdopendir(fd);
    if (d == NULL) {
        close(fd);
        return false;
    }
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        if (tfsw_remove_at_(fd, ent->d_name)) rewinddir(d);
    }
    closedir(d);
    return unlinkat(parent, name, AT_REMOVEDIR) == 0;
}

static bool tfsw_remove_(const char *path)
{
    return tfsw_remove_at_(AT_FDCWD, path);
}

static bool tfsw_temp_dir_(char *out, size_t cap)
{
    char name[] = LNV_TEST_TEMP "/lnv-fsw-XXXXXX";
    if (mkdtemp(name) == NULL) return false;
    return (size_t)snprintf(out, cap, "%s", name) < cap;
}

#endif

/* ==== A watcher with its folders and applications =========================================== */

typedef struct TfswRoot_ {
    char root[TFSW_PATH_ / 2];
    char out[TFSW_PATH_ / 2];     /* a folder on the same volume that is not watched */
    LnvFsWatchFlags flags;
    LnvFsWatchId id;
    FswApp_ app;
    char *log;                    /* operations and events since the last check */
    size_t log_len;
} TfswRoot_;

typedef struct TfswEnv_ {
    LnvTrackingAllocator tr;
    LnvContext *ctx;
    LnvFsWatchDesc desc;
    LnvFsWatch *w;
    char base[TFSW_PATH_ / 4];
    TfswRoot_ *r;
    int count;
    int ver;
    LnvAtomicU64 wakes;
    LnvAtomicU32 hold, held;      /* the worker waits inside wake_fn */
    LnvAtomicU32 locked;          /* wake_fn was called with the lock held */
    LnvLogSink sink;
    LnvAtomicU32 warnings;        /* logged by the watcher */
    /* The worker waits before it lists a directory: how often it has stopped, and up to which stop it may go on. */
    LnvAtomicU32 list_stopped, list_go, list_late;
    uint32_t list_pass;           /* how often it does not wait before that */
    uint32_t stops;               /* the stop that the test waits for */
    int opened;                   /* POSIX: handle of "open" in a script + 1 */
} TfswEnv_;

static void tfsw_log_(TfswRoot_ *r, const char *fmt, ...) LNV_PRINTF_FORMAT(2, 3);
static void tfsw_log_(TfswRoot_ *r, const char *fmt, ...)
{
    char t[2 * FSW_PATH_ + 64];
    size_t n;
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(t, sizeof(t), fmt, ap);
    va_end(ap);
    n = strlen(t);
    if (r->log_len + n + 1u > 64u * 1024u) return;
    if (r->log == NULL) {
        r->log = (char *)malloc(64u * 1024u);
        if (r->log == NULL) abort();
    }
    memcpy(r->log + r->log_len, t, n + 1u);
    r->log_len += n;
}

typedef struct TfswScan_ {
    FswList_ *out;
    const char *root;
    const char *rel;
    bool skip_hidden;
} TfswScan_;

static void tfsw_scan_(FswList_ *out, const char *root, const char *rel, bool skip_hidden);

static void tfsw_scan_item_(void *user, const char *name, bool is_dir)
{
    const TfswScan_ *s = (const TfswScan_ *)user;
    char rel[FSW_PATH_], full[TFSW_PATH_];
    int n = s->rel[0] != '\0' ? snprintf(rel, sizeof(rel), "%s/%s", s->rel, name) : snprintf(rel, sizeof(rel), "%s", name);
    if (n < 0 || (size_t)n >= sizeof(rel) || (s->skip_hidden && name[0] == '.')) return;
    if (!tfsw_join_(full, sizeof(full), s->root, rel)) return;
    fsw_set_(s->out, rel, is_dir, is_dir ? 0 : tfsw_read_(full));
    if (is_dir) tfsw_scan_(s->out, s->root, rel, s->skip_hidden);
}

static void tfsw_scan_(FswList_ *out, const char *root, const char *rel, bool skip_hidden)
{
    char full[TFSW_PATH_];
    TfswScan_ s;
    s.out = out;
    s.root = root;
    s.rel = rel;
    s.skip_hidden = skip_hidden;
    if (tfsw_join_(full, sizeof(full), root, rel)) tfsw_list_(full, tfsw_scan_item_, &s);
}

static int tfsw_app_read_(void *user, const char *path)
{
    const TfswRoot_ *r = (const TfswRoot_ *)user;
    char full[TFSW_PATH_];
    return tfsw_join_(full, sizeof(full), r->root, path) ? tfsw_read_(full) : -1;
}

static void tfsw_app_scan_(void *user, FswApp_ *app)
{
    const TfswRoot_ *r = (const TfswRoot_ *)user;
    app->m.n = 0;
    tfsw_scan_(&app->m, r->root, "", (r->flags & LNV_FS_WATCH_IGNORE_HIDDEN) != 0u);
}

static void tfsw_wake_(void *user)
{
    TfswEnv_ *e = (TfswEnv_ *)user;
    (void)lnv_atomic_fetch_add_u64(&e->wakes, 1u, LNV_ORDER_RELAXED);
    if (lnv_atomic_load_u32(&e->hold, LNV_ORDER_ACQUIRE) == 0u) return;
    /* The thread of the application does not touch the watcher while it waits for `held`. */
    if (lnv_mutex_try_lock(&e->w->mu)) lnv_mutex_unlock(&e->w->mu);
    else lnv_atomic_store_u32(&e->locked, 1u, LNV_ORDER_RELAXED);
    lnv_atomic_store_u32(&e->held, 1u, LNV_ORDER_RELEASE);
    while (lnv_atomic_load_u32(&e->hold, LNV_ORDER_ACQUIRE) != 0u) lnv_sleep_ns(LNV_NS_PER_MS / 2);
    lnv_atomic_store_u32(&e->held, 0u, LNV_ORDER_RELEASE);
}

static void tfsw_on_log_(void *user, const LnvLogRecord *record)
{
    TfswEnv_ *e = (TfswEnv_ *)user;
    const LnvLogSink *next = lnv_log_default_sink();
    if (strcmp(record->module, "fs_watch") == 0) (void)lnv_atomic_fetch_add_u32(&e->warnings, 1u, LNV_ORDER_RELAXED);
    else if (record->level >= next->min_level) next->write(next->user, record);
}

static bool g_tfsw_old_api; /* Windows: without ReadDirectoryChangesExW */

/* False if the platform has no watcher. */
static bool tfsw_open_(TfswEnv_ *e, uint32_t debounce_ms, int count)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvResult r;
    int i;
    memset(e, 0, sizeof(*e));
    LNV_CHECK_OK(lnv_tracking_allocator_init(&e->tr, NULL));
    cd.flags = LNV_CONTEXT_CHECK_THREAD | LNV_CONTEXT_TRACK_ALLOCATIONS;
    cd.allocator = &e->tr.iface;
    e->sink = lnv_log_sink_init();
    e->sink.write = tfsw_on_log_;
    e->sink.user = e;
    e->sink.min_level = LNV_LOG_WARN;
    cd.log = &e->sink;
    LNV_CHECK_OK(lnv_context_create(&cd, &e->ctx));
    e->desc = lnv_fs_watch_desc_default();
    e->desc.debounce_ms = debounce_ms;
    e->desc.wake_fn = tfsw_wake_;
    e->desc.wake_user = e;
    r = lnv_fs_watch_create(e->ctx, &e->desc, &e->w);
    if (r != LNV_OK || !tfsw_temp_dir_(e->base, sizeof(e->base))) {
        if (r != LNV_ERR_UNSUPPORTED) lnv_test_fail(__FILE__, __LINE__, "watcher and temporary folder");
        lnv_fs_watch_destroy(e->w);
        lnv_context_destroy(e->ctx);
        lnv_tracking_allocator_destroy(&e->tr);
        return false;
    }
    e->w->test.no_read_dir_ex = g_tfsw_old_api;
    e->count = count;
    e->r = (TfswRoot_ *)calloc((size_t)count, sizeof(TfswRoot_));
    if (e->r == NULL) abort();
    for (i = 0; i < count; ++i) {
        TfswRoot_ *t = &e->r[i];
        (void)snprintf(t->root, sizeof(t->root), "%s/r%02d", e->base, i);
        (void)snprintf(t->out, sizeof(t->out), "%s/o%02d", e->base, i);
        LNV_CHECK(tfsw_mkdir_(t->root));
        LNV_CHECK(tfsw_mkdir_(t->out));
        t->flags = LNV_FS_WATCH_RECURSIVE;
        t->app.read = tfsw_app_read_;
        t->app.scan = tfsw_app_scan_;
        t->app.user = t;
    }
    return true;
}

static void tfsw_close_(TfswEnv_ *e)
{
    LnvAllocStats st;
    int i;
    lnv_atomic_store_u32(&e->hold, 0u, LNV_ORDER_RELEASE);
    lnv_fs_watch_destroy(e->w);
    lnv_context_destroy(e->ctx);
    lnv_tracking_allocator_stats(&e->tr, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&e->tr);
    LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&e->locked, LNV_ORDER_RELAXED), 0u);
    for (i = 0; i < e->count; ++i) {
        free(e->r[i].app.m.e);
        free(e->r[i].log);
    }
    free(e->r);
    LNV_CHECK(tfsw_remove_(e->base));
}

/* The application starts to watch, and then reads the folder. */
static bool tfsw_start_(TfswEnv_ *e, int i)
{
    TfswRoot_ *r = &e->r[i];
    LnvResult res = lnv_fs_watch_add(e->w, r->root, r->flags, &r->id);
    if (res != LNV_OK) {
        lnv_test_failf(__FILE__, __LINE__, "lnv_fs_watch_add returned %d", (int)res);
        return false;
    }
    tfsw_app_scan_(r, &r->app);
    return true;
}

/* Polls once and hands the events to the applications. Returns true if nothing is left in the queue. */
static bool tfsw_pump_(TfswEnv_ *e, uint32_t max_events)
{
    LnvFsWatchEvent ev[256];
    uint32_t n = 0u, k;
    int64_t deadline = 0;
    int i;
    LnvResult res = lnv_fs_watch_poll(e->w, ev, max_events < 256u ? max_events : 256u, &n, &deadline);
    if (res != LNV_OK) lnv_test_failf(__FILE__, __LINE__, "lnv_fs_watch_poll returned %d", (int)res);
    for (k = 0u; k < n; ++k) {
        for (i = 0; i < e->count; ++i) {
            if (e->r[i].id == ev[k].watch_id) break;
        }
        if (i == e->count) {
            lnv_test_failf(__FILE__, __LINE__, "event for a root that is not watched (%u)", (unsigned)ev[k].watch_id);
        } else {
            char t[2 * FSW_PATH_ + 16];
            fsw_event_text_(&ev[k], t, sizeof(t));
            tfsw_log_(&e->r[i], "    %s\n", t);
            fsw_app_apply_(&e->r[i].app, &ev[k]);
        }
    }
    return n == 0u && deadline == INT64_MAX;
}

/* Was exactly this event delivered since the last tfsw_clear_? */
/* `event` is "C path". The event in the log may say more than that, "CM path" for example. Returns what comes after it
 * in the log, or NULL. */
static const char *tfsw_find_(const char *log, const char *event)
{
    const size_t kinds = strcspn(event, " ");
    while (log != NULL && *log != '\0') {
        const char *end = strchr(log, '\n');
        const char *got = log + strspn(log, " ");
        const size_t got_kinds = strcspn(got, " \n");
        size_t i;
        if (end == NULL) return NULL;
        for (i = 0; i < kinds && memchr(got, event[i], got_kinds) != NULL; ++i) continue;
        got += got_kinds;
        if (i == kinds && got <= end && (size_t)(end - got) == strlen(event + kinds) &&
            memcmp(got, event + kinds, (size_t)(end - got)) == 0) {
            return end + 1;
        }
        log = end + 1;
    }
    return NULL;
}

static bool tfsw_saw_(const TfswRoot_ *r, const char *event)
{
    return tfsw_find_(r->log, event) != NULL;
}

static void tfsw_clear_(TfswRoot_ *r)
{
    r->log_len = 0u;
    if (r->log != NULL) r->log[0] = '\0';
}

static int tfsw_differences_(const TfswRoot_ *r, const char *label)
{
    FswList_ disk;
    int bad;
    memset(&disk, 0, sizeof(disk));
    tfsw_scan_(&disk, r->root, "", (r->flags & LNV_FS_WATCH_IGNORE_HIDDEN) != 0u);
    bad = fsw_app_compare_(&r->app, &disk, label);
    free(disk.e);
    return bad;
}

/* Follows the events until the application has what is on the disk. Returns false after 10 s. */
static bool tfsw_sync_(TfswEnv_ *e, int i)
{
    int64_t end = lnv_time_now_ns() + 10 * LNV_NS_PER_SEC;
    for (;;) {
        if (tfsw_pump_(e, 256u) && tfsw_differences_(&e->r[i], NULL) == 0) return true;
        if (lnv_time_now_ns() >= end) return false;
        lnv_sleep_ns(LNV_NS_PER_MS);
    }
}

/* Polls until the event was delivered. Returns false after 10 s. */
static bool tfsw_wait_for_(TfswEnv_ *e, int i, const char *event)
{
    int64_t end = lnv_time_now_ns() + 10 * LNV_NS_PER_SEC;
    while (!tfsw_saw_(&e->r[i], event)) {
        if (lnv_time_now_ns() >= end) return false;
        if (tfsw_pump_(e, 256u)) lnv_sleep_ns(LNV_NS_PER_MS);
    }
    return true;
}

/* Everything that happened before this call has been delivered when it returns: the events of a folder keep their
 * order, so what is written now is reported last. */
static bool tfsw_flush_(TfswEnv_ *e, int i)
{
    char full[TFSW_PATH_];
    return tfsw_join_(full, sizeof(full), e->r[i].root, "zz_flush") && tfsw_write_(full, "1") && tfsw_sync_(e, i) &&
           tfsw_remove_(full) && tfsw_sync_(e, i);
}

/* Stops the worker inside wake_fn, so that everything that happens until tfsw_release_ reaches it at once. */
static bool tfsw_hold_(TfswEnv_ *e)
{
    char full[TFSW_PATH_];
    int64_t end = lnv_time_now_ns() + 10 * LNV_NS_PER_SEC;
    if (!tfsw_join_(full, sizeof(full), e->r[0].root, "zz_hold")) return false;
    (void)tfsw_remove_(full);
    while (!tfsw_pump_(e, 256u)) lnv_sleep_ns(LNV_NS_PER_MS);
    lnv_atomic_store_u32(&e->hold, 1u, LNV_ORDER_RELEASE);
    if (!tfsw_write_(full, "1")) return false;
    while (lnv_atomic_load_u32(&e->held, LNV_ORDER_ACQUIRE) == 0u) {
        if (lnv_time_now_ns() >= end) return false;
        lnv_sleep_ns(LNV_NS_PER_MS / 2);
    }
    return true;
}

static void tfsw_release_(TfswEnv_ *e)
{
    lnv_atomic_store_u32(&e->hold, 0u, LNV_ORDER_RELEASE);
}

static void tfsw_on_list_(void *user)
{
    TfswEnv_ *e = (TfswEnv_ *)user;
    uint32_t n;
    int64_t end = lnv_time_now_ns() + 10 * LNV_NS_PER_SEC;
    if (e->list_pass > 0u) {
        e->list_pass--;
        return;
    }
    if (lnv_atomic_load_u32(&e->list_go, LNV_ORDER_ACQUIRE) == UINT32_MAX) return;
    n = lnv_atomic_fetch_add_u32(&e->list_stopped, 1u, LNV_ORDER_ACQ_REL) + 1u;
    while (lnv_atomic_load_u32(&e->list_go, LNV_ORDER_ACQUIRE) < n) {
        if (lnv_time_now_ns() >= end) {
            lnv_atomic_store_u32(&e->list_late, 1u, LNV_ORDER_RELEASE);
            return;
        }
        lnv_sleep_ns(LNV_NS_PER_MS);
    }
}

/* The worker stops when it is about to list a directory, until tfsw_list_go_(). `pass` 0: before it does anything,
 * 1: it has looked at the directory (Linux: watches it), but not opened it to read the names, 2: it has read them, but
 * not reported anything. */
static void tfsw_list_stop_(TfswEnv_ *e, uint32_t pass)
{
    e->list_pass = pass;
    e->stops = 1u;
    lnv_mutex_lock(&e->w->mu);
    e->w->test.on_list = tfsw_on_list_;
    e->w->test.on_list_user = e;
    lnv_mutex_unlock(&e->w->mu);
}

static bool tfsw_list_stopped_(TfswEnv_ *e)
{
    int64_t end = lnv_time_now_ns() + 10 * LNV_NS_PER_SEC;
    while (lnv_atomic_load_u32(&e->list_stopped, LNV_ORDER_ACQUIRE) < e->stops) {
        if (lnv_time_now_ns() >= end) return false;
        lnv_sleep_ns(LNV_NS_PER_MS);
    }
    return true;
}

/* The worker finishes the directory it is at and stops at the same point of the next one, or `more` points later. */
static void tfsw_list_next_(TfswEnv_ *e, uint32_t more)
{
    e->list_pass = 2u + more;
    lnv_atomic_store_u32(&e->list_go, e->stops++, LNV_ORDER_RELEASE);
}

static void tfsw_list_go_(TfswEnv_ *e)
{
    lnv_atomic_store_u32(&e->list_go, UINT32_MAX, LNV_ORDER_RELEASE);
}

/* Changes something in every directory: a new file, or with `again` the end of it. */
static void tfsw_touch_all_(TfswEnv_ *e, int i, bool again)
{
    FswList_ disk;
    TfswRoot_ *r = &e->r[i];
    char full[TFSW_PATH_], rel[FSW_PATH_];
    int k;
    memset(&disk, 0, sizeof(disk));
    tfsw_scan_(&disk, r->root, "", (r->flags & LNV_FS_WATCH_IGNORE_HIDDEN) != 0u);
    fsw_set_(&disk, "", true, 0);
    for (k = 0; k < disk.n; ++k) {
        char num[16];
        if (!disk.e[k].dir || strlen(disk.e[k].path) > FSW_PATH_ - 8u) continue;
        (void)snprintf(rel, sizeof(rel), "%.240s%slive", disk.e[k].path, disk.e[k].path[0] != '\0' ? "/" : "");
        if (!tfsw_join_(full, sizeof(full), r->root, rel)) continue;
        (void)snprintf(num, sizeof(num), "%d", ++e->ver);
        if (!again) (void)tfsw_write_(full, num);
        else (void)tfsw_remove_(full);
    }
    free(disk.e);
}

/* Does every directory still report? */
static bool tfsw_alive_(TfswEnv_ *e, int i)
{
    tfsw_touch_all_(e, i, false);
    if (!tfsw_sync_(e, i)) return false;
    tfsw_touch_all_(e, i, true);
    return tfsw_sync_(e, i);
}

/* ==== Rules of the queue, with a fake clock ================================================= */

typedef struct TfswRules_ {
    LnvContext *ctx;
    LnvFsWatch *w;
    int64_t now;
    char out[2048];
} TfswRules_;

static bool tfsw_rules_open_(TfswRules_ *t, LnvFsWatchDesc d, LnvFsWatchFlags flags)
{
    LnvResult r;
    memset(t, 0, sizeof(*t));
    LNV_CHECK_OK(lnv_context_create(NULL, &t->ctx));
    r = lnv_fs_watch_create(t->ctx, &d, &t->w);
    if (r != LNV_OK) {
        LNV_CHECK_EQ_INT(r, LNV_ERR_UNSUPPORTED);
        lnv_context_destroy(t->ctx);
        return false;
    }
    /* A root without a backend: the test is the backend. */
    t->now = 1000 * LNV_NS_PER_SEC;
    t->w->has_renames = true;
    t->w->roots[0].id = 1u;
    t->w->roots[0].flags = flags;
    t->w->roots[0].active = true;
    t->w->roots[0].in_use = true;
    return true;
}

static void tfsw_rules_close_(TfswRules_ *t)
{
    lnv_fs_watch_destroy(t->w);
    lnv_context_destroy(t->ctx);
}

static void tfsw_rules_poll_(TfswRules_ *t)
{
    LnvFsWatchEvent ev[64];
    uint32_t n = 0u, i;
    LNV_CHECK_OK(lnv_fsw_poll_at_(t->w, ev, 64u, &n, NULL, t->now));
    for (i = 0u; i < n; ++i) {
        size_t at = strlen(t->out);
        char e[2 * FSW_PATH_ + 16];
        fsw_event_text_(&ev[i], e, sizeof(e));
        (void)snprintf(t->out + at, sizeof(t->out) - at, "%s%s", at > 0u && t->out[at - 1u] != '|' ? "; " : "", e);
    }
}

/* Runs a list of steps separated by "; ". An event is written as fsw_event_text_ prints it, with '?' instead of '/'
 * at the end if the system did not say whether it is a directory. Returns true if the last event asks for a listing.
 * Other steps: P  poll, "|" in the result      B  the worker has caught up       S  the application lists the folder
 *              +N N milliseconds pass          L  the last event must ask for the contents of the directory */
static void tfsw_rules_run_(TfswRules_ *t, const char *steps)
{
    bool list = false;
    while (*steps != '\0') {
        char kinds[8] = "", a[128] = "", b[128] = "";
        const char *end = strchr(steps, ';');
        size_t len = end != NULL ? (size_t)(end - steps) : strlen(steps);
        char step[300];
        (void)snprintf(step, sizeof(step), "%.*s", (int)len, steps);
        steps += len + (end != NULL ? 1u : 0u);
        if (sscanf(step, " %7s %127s %127s", kinds, a, b) < 1) continue;
        if (strcmp(kinds, "P") == 0) {
            size_t at;
            tfsw_rules_poll_(t);
            at = strlen(t->out);
            (void)snprintf(t->out + at, sizeof(t->out) - at, "|");
        } else if (strcmp(kinds, "B") == 0) {
            uint32_t seq = 0u;
            lnv_mutex_lock(&t->w->mu);
            if (lnv_fsw_barrier_wanted_locked_(t->w, &seq)) LNV_CHECK(lnv_fsw_barrier_reached_locked_(t->w, seq));
            lnv_mutex_unlock(&t->w->mu);
        } else if (strcmp(kinds, "S") == 0) {
            t->w->roots[0].rescanning = true;
        } else if (strcmp(kinds, "L") == 0) {
            LNV_CHECK(list);
        } else if (kinds[0] == '+') {
            t->now += (int64_t)atoi(kinds + 1) * LNV_NS_PER_MS;
        } else {
            static const char letters[] = "CMDRA";
            LnvFsWatchKind kind = 0u;
            char *path = b[0] != '\0' ? b : a;
            size_t n = strlen(path), on = strlen(a);
            uint32_t is_dir = path[n - 1u] == '/' ? 1u : path[n - 1u] == '?' ? LNV_FSW_DIR_UNKNOWN_ : 0u;
            size_t k;
            for (k = 0u; kinds[k] != '\0'; ++k) {
                const char *l = strchr(letters, kinds[k]);
                LNV_REQUIRE(l != NULL);
                kind |= 1u << (uint32_t)(l - letters);
            }
            if (is_dir != 0u) path[--n] = '\0';
            if (b[0] != '\0' && (a[on - 1u] == '/' || a[on - 1u] == '?')) a[--on] = '\0';
            lnv_mutex_lock(&t->w->mu);
            list = lnv_fsw_push_event_locked_(t->w, 1u, kind, is_dir, false, path, n,
                                              b[0] != '\0' ? a : NULL, b[0] != '\0' ? on : 0u, t->now);
            lnv_mutex_unlock(&t->w->mu);
        }
    }
}

typedef struct TfswRule_ {
    const char *in, *out;
} TfswRule_;

static void tfsw_check_rules_(const TfswRule_ *rules, size_t count, LnvFsWatchFlags flags)
{
    size_t i;
    LnvFsWatchDesc d = lnv_fs_watch_desc_default();
    d.debounce_ms = 10u;
    for (i = 0u; i < count; ++i) {
        TfswRules_ t;
        if (!tfsw_rules_open_(&t, d, flags)) return;
        tfsw_rules_run_(&t, rules[i].in);
        t.now += LNV_NS_PER_SEC;
        tfsw_rules_poll_(&t);
        if (strcmp(t.out, rules[i].out) != 0) {
            lnv_test_failf(__FILE__, __LINE__, "\"%s\"\n      gives    \"%s\"\n      expected \"%s\"", rules[i].in, t.out, rules[i].out);
        }
        LNV_CHECK_EQ_U64(t.w->live_count, 0u);
        LNV_CHECK_EQ_U64(t.w->string_bytes, 0u);
        tfsw_rules_close_(&t);
    }
}

#define TFSW_RULES_(table, flags) tfsw_check_rules_(table, sizeof(table) / sizeof((table)[0]), flags)

/* [KI-367] Directory renames and deletes must find descendants via a per-directory index instead of scanning the
 * whole pending queue, while preserving exact prefix boundaries, multi-root isolation, old_path references, and FIFO
 * ordering for moved descendants (including >64 children and OOM fallback). */
static void test_queue_dir_index(void)
{
    static const TfswRule_ rules[] = {
        /* Prefix boundaries around '/' (0x2F): '-' (0x2D), '.' (0x2E), '0' (0x30), 'x' (0x78). */
        {"C d-1/a; C d.a/b; C d/c; M d/sub/d; C d0/e; C dx/f; D d/",
         "C d-1/a; C d.a/b; C d0/e; C dx/f; D d/"},
        {"C d-1/a; C d.a/b; C d/c; M d/sub/d; C d0/e; C dx/f; R d/ e/",
         "C d-1/a; C d.a/b; C d0/e; C dx/f; R d/ e/; C e/c; M e/sub/d"},
        /* old_path strictly below removed dir keeps `referenced = true` so C d/ is retired instead of dropped. */
        {"C d/; R d/a out; D d/", "C d/; R d/a out; D d/"},
        {"C d/; R d/sub/a out; D d/", "C d/; R d/sub/a out; D d/"},
        /* Duplicate paths (retired + live at same path) below a removed/renamed dir. */
        {"D d/a/; C d/a/; C d/a/x; D d/", "D d/a/; D d/"},
        {"D d/a/; C d/a/; M d/a/x; R d/ e/", "D d/a/; C d/a/; R d/ e/; M e/a/x"},
        /* Deep nesting renamed and deleted at intermediate levels. */
        {"M a/b/c/d/e/f/g/h/file; R a/b/c/ x/y/; D x/y/d/e/",
         "R a/b/c/ x/y/; D x/y/d/e/"},
        {"M a/b/c/d/e/f/g/h/file; R a/b/c/ x/y/; R x/y/d/ z/",
         "R a/b/c/ x/y/; R x/y/d/ z/; M z/e/f/g/h/file"},
        /* Non-alphabetical insertion order of descendants is preserved when a directory is renamed. */
        {"C d/z; M d/m; A d/a; R d/ e/", "R d/ e/; C e/z; M e/m; A e/a"},
    };
    TFSW_RULES_(rules, LNV_FS_WATCH_RECURSIVE);

    /* Multi-root isolation: removing/renaming `d/` on root 2 does not affect identical paths on roots 1 and 3. */
    {
        TfswRules_ t;
        LnvFsWatchDesc d = lnv_fs_watch_desc_default();
        LnvFsWatchEvent ev[16];
        uint32_t n = 0u, i, r1 = 0u, r2 = 0u, r3 = 0u;
        d.debounce_ms = 0u;
        if (!tfsw_rules_open_(&t, d, LNV_FS_WATCH_RECURSIVE)) return;
        lnv_mutex_lock(&t.w->mu);
        for (i = 1u; i < 3u; ++i) {
            t.w->roots[i].id = i + 1u;
            t.w->roots[i].flags = LNV_FS_WATCH_RECURSIVE;
            t.w->roots[i].active = true;
            t.w->roots[i].in_use = true;
        }
        for (i = 1u; i <= 3u; ++i) {
            (void)lnv_fsw_push_event_locked_(t.w, i, LNV_FS_WATCH_MODIFIED, 0u, false, "d/f", 3u, NULL, 0u, t.now);
            (void)lnv_fsw_push_event_locked_(t.w, i, LNV_FS_WATCH_RENAMED, 0u, false, "out", 3u, "d/old", 5u, t.now);
        }
        (void)lnv_fsw_push_event_locked_(t.w, 2u, LNV_FS_WATCH_REMOVED, 1u, false, "d", 1u, NULL, 0u, t.now);
        lnv_mutex_unlock(&t.w->mu);
        LNV_CHECK_OK(lnv_fsw_poll_at_(t.w, ev, 16u, &n, NULL, t.now));
        for (i = 0u; i < n; ++i) {
            if (ev[i].watch_id == 1u && strcmp(ev[i].path, "d/f") == 0) r1++;
            if (ev[i].watch_id == 2u && strcmp(ev[i].path, "d/f") == 0) r2++;
            if (ev[i].watch_id == 3u && strcmp(ev[i].path, "d/f") == 0) r3++;
        }
        LNV_CHECK_EQ_U64(r1, 1u);
        LNV_CHECK_EQ_U64(r2, 0u);
        LNV_CHECK_EQ_U64(r3, 1u);
        tfsw_rules_close_(&t);
    }

    /* >64 children moved in reverse-alphabetical FIFO order, both normally and when scratch allocation fails. */
    {
        int oom_mode;
        for (oom_mode = 0; oom_mode < 2; ++oom_mode) {
            LnvTrackingAllocator tr;
            LnvAllocStats st;
            LnvContextDesc cd = lnv_context_desc_default();
            LnvContext *ctx = NULL;
            LnvFsWatch *w = NULL;
            LnvFsWatchDesc d = lnv_fs_watch_desc_default();
            LnvFsWatchEvent ev[256];
            uint32_t n = 0u, i;
            LnvResult r;
            LNV_CHECK_OK(lnv_tracking_allocator_init(&tr, NULL));
            cd.allocator = &tr.iface;
            LNV_CHECK_OK(lnv_context_create(&cd, &ctx));
            d.debounce_ms = 0u;
            r = lnv_fs_watch_create(ctx, &d, &w);
            if (r == LNV_OK) {
                lnv_mutex_lock(&w->mu);
                w->has_renames = true;
                w->roots[0].id = 1u;
                w->roots[0].flags = LNV_FS_WATCH_RECURSIVE;
                w->roots[0].active = true;
                w->roots[0].in_use = true;
                for (i = 0u; i < 120u; ++i) {
                    char p[32];
                    int len = snprintf(p, sizeof(p), "d/f%03u", (unsigned)(119u - i));
                    (void)lnv_fsw_push_event_locked_(w, 1u, LNV_FS_WATCH_MODIFIED, 0u, false,
                                                     p, (size_t)len, NULL, 0u, 100 + (int64_t)i);
                }
                if (oom_mode == 1) {
                    /* Fail the 3rd alloc during rename (after path + old_path of the RENAMED entry succeed),
                     * hitting any dynamic scratch allocation used to sort >64 moved children. */
                    lnv_tracking_allocator_fail_after(&tr, 2);
                }
                (void)lnv_fsw_push_event_locked_(w, 1u, LNV_FS_WATCH_RENAMED, 1u, false, "e", 1u, "d", 1u, 1000);
                lnv_tracking_allocator_fail_after(&tr, -1);
                lnv_mutex_unlock(&w->mu);
                LNV_CHECK_OK(lnv_fsw_poll_at_(w, ev, 256u, &n, NULL, 2000));
                if (oom_mode == 1 && n == 1u && ev[0].kind == LNV_FS_WATCH_OVERFLOW) {
                    /* OOM during rename cleanly collapses the root to OVERFLOW with zero leaks. */
                } else {
                    LNV_CHECK(!w->roots[0].overflow_pending);
                    LNV_CHECK_EQ_U64(n, 121u);
                    LNV_CHECK_EQ_U64(ev[0].kind, LNV_FS_WATCH_RENAMED);
                    for (i = 0u; i < 120u && 1u + i < n; ++i) {
                        char expect[32];
                        (void)snprintf(expect, sizeof(expect), "e/f%03u", (unsigned)(119u - i));
                        LNV_CHECK(strcmp(ev[1u + i].path, expect) == 0);
                    }
                }
                lnv_fs_watch_destroy(w);
            }
            lnv_context_destroy(ctx);
            lnv_tracking_allocator_stats(&tr, &st);
            LNV_CHECK_EQ_U64(st.live_count, 0u);
            lnv_tracking_allocator_destroy(&tr);
            if (r == LNV_ERR_UNSUPPORTED) return;
        }
    }

    /* Algorithmic scaling: 2,048 subdir entries + 512 unrelated dir renames + 512 dir deletes must NOT scan O(N*M). */
    {
        TfswRules_ t;
        LnvFsWatchDesc d = lnv_fs_watch_desc_default();
        uint32_t i;
        d.debounce_ms = 5000u;
        d.max_queue_events = 4096u;
        if (!tfsw_rules_open_(&t, d, LNV_FS_WATCH_RECURSIVE)) return;
        lnv_mutex_lock(&t.w->mu);
        for (i = 0u; i < 2048u; ++i) {
            char p[48];
            int len = snprintf(p, sizeof(p), "sub_%04u/f_%04u", (unsigned)(i % 256u), (unsigned)i);
            (void)lnv_fsw_push_event_locked_(t.w, 1u, LNV_FS_WATCH_MODIFIED, 0u, false, p, (size_t)len, NULL, 0u, t.now);
        }
        t.w->test.dir_scan_steps = 0u;
        for (i = 0u; i < 512u; ++i) {
            char a[32], b[32];
            int la = snprintf(a, sizeof(a), "dir_%04u", (unsigned)i);
            int lb = snprintf(b, sizeof(b), "new_%04u", (unsigned)i);
            (void)lnv_fsw_push_event_locked_(t.w, 1u, LNV_FS_WATCH_RENAMED, 1u, false, b, (size_t)lb, a, (size_t)la, t.now);
            (void)lnv_fsw_push_event_locked_(t.w, 1u, LNV_FS_WATCH_REMOVED, 1u, false, b, (size_t)lb, NULL, 0u, t.now);
        }
        lnv_mutex_unlock(&t.w->mu);
        LNV_CHECK(!t.w->roots[0].overflow_pending);
        /* Linear scan visits > 3,000,000 entries here; an indexed lookup visits O(M log N) (< 60,000). */
        LNV_CHECK(t.w->test.dir_scan_steps < 100000u);
        tfsw_rules_close_(&t);
    }
}

static void test_queue_merging(void)
{
    static const TfswRule_ rules[] = {
        /* One path */
        {"C a; M a; A a; C a", "C a"},
        {"M a; M a; A a", "MA a"},
        {"M d/", ""},
        {"C d/; M d/", "C d/"},
        /* The application may have seen the file when it listed the folder, so REMOVED is always reported. */
        {"C a; D a", "D a"},
        {"M a; D a", "D a"},
        {"D a; C a", "M a"},
        {"D a; M a", "M a"},
        {"D a; C a; D a", "D a"},
        {"D a; A a", "D a"},
        {"D a; D a", "D a"},
        /* The name now stands for something of another type, or for another directory. */
        {"D a; C a/", "D a; C a/"},
        {"D a/; C a", "D a/; C a"},
        {"D a/; C a/", "D a/; C a/"},
        {"D a/; C a/; C a/x", "D a/; C a/; C a/x"},
        {"C a/; D a/", "D a/"},
        /* A directory that is gone takes the events below it along. */
        {"C d/; C d/x; M d/s/y; D d/", "D d/"},
        {"C d/x; C dx; D d/", "C dx; D d/"},
        {"M d/x; D d/; C d/; C d/x", "D d/; C d/; C d/x"},
        /* Renames keep what else happened to the file. */
        {"R a b", "R a b"},
        {"M a; R a b", "MR a b"},
        {"A a; R a b", "RA a b"},
        {"D a; C a; R a b", "MR a b"},
        {"R a b; M b", "MR a b"},
        {"R a b; A b", "RA a b"},
        {"R a b; D b", "R a b; D b"},
        {"R a b; D b; C b", "R a b; M b"},
        {"M b; R a b", "MR a b"},
        {"D b; R a b", "R a b"},
        {"D b/; R a b", "D b/; R a b"},
        {"D b/; R a/ b/", "D b/; R a/ b/"},
        /* ... and are never merged with each other. */
        {"R a b; R b c", "R a b; R b c"},
        {"M a; R a b; R b c", "MR a b; MR b c"},
        {"R a b; R b a", "R a b; R b a"},
        {"R a b; R c b", "R a b; R c b"},
        {"R a t; R b a; R t b", "R a t; R b a; R t b"},
        {"R a a", ""},
        /* A new file with a temporary name: the final name matters. */
        {"C t; R t a", "D t; M a"},
        {"D a; C t; R t a", "M a; D t"},
        {"C t; M t; R t a; M a", "D t; M a"},
        /* Directories: what is still to be read moves along, under its new name and after the rename. */
        {"C d/; R d/ e/", "C d/; R d/ e/"},
        {"M d/x; R d/ e/", "R d/ e/; M e/x"},
        {"C d/x; A d/y; D d/z; R d/ e/", "D d/z; R d/ e/; C e/x; A e/y"},
        {"M d/x; R d/ e/; D e/x", "R d/ e/; D e/x"},
        {"M d/x; R d/ e/; R e/ f/", "R d/ e/; R e/ f/; M f/x"},
        {"R d/x d/y; R d/ e/; M e/y", "R d/x d/y; R d/ e/; M e/y"},
        {"C d/x; R d/ e/; C d/; C d/x", "R d/ e/; C e/x; C d/; C d/x"},
        /* A new version of a folder is written next to the old one and takes its place. */
        {"C n/; C n/x; R A/ B/; R n/ A/", "C n/; R A/ B/; R n/ A/; C A/x"},
        {"R f g; R d/ e/; R g e/f", "R f g; R d/ e/; R g e/f"},
        /* The system did not say whether it is a directory (delivered as a file). */
        {"C a?; C a/", "C a/"},
        {"R a? b?; C b/", "R a b; C b/"},
        {"C d/x; D d?", "D d"},
        {"M d/x; R d? e?", "R d e; M e/x"},
        {"M d?; R d? e?", "M d; MR d e"},
    };
    TFSW_RULES_(rules, LNV_FS_WATCH_RECURSIVE);
}

static void test_queue_ignore_hidden(void)
{
    static const TfswRule_ rules[] = {
        {"C .a; M .a; D .a", ""},
        {"C d/.a; C .d/a; C a", "C a"},
        {"C a.b; C a/b.", "C a.b; C a/b."},
        {"R .a b", "M b"},
        {"R a .b", "D a"},
        {"R .a .b", ""},
        {"R .d/ e/; L", "C e/"},
        {"R d/ .e/", "D d/"},
        {"M d/x; R d/ .e/", "D d/"},
    };
    static const TfswRule_ all[] = {{"C .a; R .a b; C .d/", "D .a; M b; C .d/"}};
    TFSW_RULES_(rules, LNV_FS_WATCH_RECURSIVE | LNV_FS_WATCH_IGNORE_HIDDEN);
    TFSW_RULES_(all, LNV_FS_WATCH_RECURSIVE);
}

/* The application reads a file later than the event says. If the file was renamed in between, it may have read
 * something else, or nothing. */
static void test_queue_read_before_rename(void)
{
    static const TfswRule_ rules[] = {
        {"C a; +10; P; R a b", "C a|MR a b"},
        {"M a; +10; P; P; R a b", "M a||MR a b"},
        {"M a; +10; P; P; B; R a b", "M a||R a b"},
        {"M a; +10; P; B; R a b", "M a|MR a b"},            /* it has not polled again: it may still be reading */
        {"M a; +10; P; P; M c; +10; P; B; R a b; R c d", "M a||M c|R a b; MR c d"},
        {"M a; +10; P; R a b; +10; P; P; B; R b c", "M a|MR a b||R b c"},
        {"M a; +10; P; R a b; +10; P; R b c", "M a|MR a b|MR b c"},
        {"M a; +10; P; D a; +10; P; R c a", "M a|D a|R c a"},
        {"M b; +10; P; R a b", "M b|MR a b"},
        {"M d/x; +10; P; R d/ e/", "M d/x|R d/ e/; M e/x"},
        {"M d/x; +10; P; P; B; R d/ e/", "M d/x||R d/ e/"},
        {"A a; +10; P; R a b", "A a|MR a b"},
        /* While it lists the folder (after add and OVERFLOW) it may see either name, or both. */
        {"S; R a b", "D a; M b"},
        {"S; R d/ e/; L", "D d/; C e/"},
        {"S; P; B; R a b", "|R a b"},
        {"S; P; R a b", "|D a; M b"},
        {"S; B; R a b", "D a; M b"},
    };
    TFSW_RULES_(rules, LNV_FS_WATCH_RECURSIVE);
}

static void test_queue_debounce(void)
{
    static const TfswRule_ rules[] = {
        /* The window starts with the first event and is not extended. */
        {"M a; +4; M a; +5; M a; P; +1; P; +50; P", "|M a||"},
        /* Nothing overtakes: what is due waits for what stands before it. */
        {"M a; +5; C b; +5; P; +4; P; +1; P", "M a||C b|"},
        {"C a; +9; D a; C c; +1; P; +9; P", "D a|C c|"},
        /* A rename leaves the window of its own behind the entries before it. */
        {"M d/x; +9; R d/ e/; +1; P; +8; P; +1; P", "||R d/ e/; M e/x|"},
    };
    TfswRules_ t;
    LnvFsWatchDesc d = lnv_fs_watch_desc_default();
    LnvFsWatchEvent ev[4];
    uint32_t n = 0u;
    int64_t deadline = 0, t0;
    TFSW_RULES_(rules, LNV_FS_WATCH_RECURSIVE);

    /* The deadlines that poll() returns. */
    d.debounce_ms = 100u;
    if (!tfsw_rules_open_(&t, d, 0u)) return;
    t0 = t.now;
    tfsw_rules_run_(&t, "M a; +30; M b; +10; M a");
    LNV_CHECK_OK(lnv_fsw_poll_at_(t.w, ev, 4u, &n, &deadline, t.now));
    LNV_CHECK_EQ_U64(n, 0u);
    LNV_CHECK(deadline == t0 + 100 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_fsw_poll_at_(t.w, ev, 4u, &n, &deadline, t0 + 100 * LNV_NS_PER_MS));
    LNV_CHECK_EQ_U64(n, 1u);
    LNV_CHECK(ev[0].timestamp_ns == t0 + 40 * LNV_NS_PER_MS);
    LNV_CHECK(deadline == t0 + 130 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_fsw_poll_at_(t.w, ev, 4u, &n, &deadline, t0 + 130 * LNV_NS_PER_MS));
    LNV_CHECK_EQ_U64(n, 1u);
    LNV_CHECK(deadline == INT64_MAX);
    /* More than fits into one call: there is something to fetch right now. */
    tfsw_rules_run_(&t, "M a; M b; +100");
    LNV_CHECK_OK(lnv_fsw_poll_at_(t.w, ev, 1u, &n, &deadline, t.now));
    LNV_CHECK_EQ_U64(n, 1u);
    LNV_CHECK(deadline == 0);
    LNV_CHECK_OK(lnv_fsw_poll_at_(t.w, NULL, 0u, &n, &deadline, t.now));
    LNV_CHECK_EQ_U64(n, 0u);
    LNV_CHECK(deadline == 0);
    LNV_CHECK_OK(lnv_fsw_poll_at_(t.w, ev, 4u, &n, &deadline, t.now));
    LNV_CHECK_EQ_U64(n, 1u);
    /* OVERFLOW does not wait. */
    lnv_mutex_lock(&t.w->mu);
    (void)lnv_fsw_push_event_locked_(t.w, 1u, LNV_FS_WATCH_CREATED, 0u, false, "x", 1u, NULL, 0u, t.now);
    lnv_fsw_mark_overflow_locked_(t.w, 1u);
    lnv_mutex_unlock(&t.w->mu);
    LNV_CHECK_OK(lnv_fsw_poll_at_(t.w, NULL, 0u, &n, &deadline, t.now));
    LNV_CHECK(deadline == 0);
    LNV_CHECK_OK(lnv_fsw_poll_at_(t.w, ev, 4u, &n, &deadline, t.now));
    LNV_CHECK_EQ_U64(n, 1u);
    LNV_CHECK_EQ_U64(ev[0].kind, LNV_FS_WATCH_OVERFLOW);
    LNV_CHECK(ev[0].path == NULL && deadline == INT64_MAX);
    tfsw_rules_close_(&t);
}

static void tfsw_no_wake_(void *user)
{
    (void)user;
}

/* One wake, and then none until the application polls (what a backend asks for before it sleeps). */
static void test_queue_wake_once(void)
{
    TfswRules_ t;
    LnvFsWatchDesc d = lnv_fs_watch_desc_default();
    const int64_t ms = LNV_NS_PER_MS;
    d.debounce_ms = 10u;
    d.wake_fn = tfsw_no_wake_;
    if (!tfsw_rules_open_(&t, d, LNV_FS_WATCH_RECURSIVE)) return;
#define TFSW_WAIT_ lnv_fsw_next_worker_wait_ns_locked_(t.w, t.now)
#define TFSW_WAKE_ lnv_fsw_prepare_wake_locked_(t.w, t.now)
    LNV_CHECK(TFSW_WAIT_ == -1 && !TFSW_WAKE_);
    tfsw_rules_run_(&t, "M a");
    LNV_CHECK(TFSW_WAIT_ == 10 * ms && !TFSW_WAKE_);
    tfsw_rules_run_(&t, "+10");
    LNV_CHECK(TFSW_WAIT_ == 0 && TFSW_WAKE_);
    LNV_CHECK(TFSW_WAIT_ == -1 && !TFSW_WAKE_);
    tfsw_rules_run_(&t, "+5; C b; C c; +5");
    LNV_CHECK(TFSW_WAIT_ == -1 && !TFSW_WAKE_);
    lnv_mutex_lock(&t.w->mu);
    lnv_fsw_mark_overflow_locked_(t.w, 1u);
    lnv_mutex_unlock(&t.w->mu);
    LNV_CHECK(!TFSW_WAKE_);
    tfsw_rules_run_(&t, "P; M a; M b");
    LNV_CHECK(TFSW_WAIT_ == 10 * ms);
    tfsw_rules_run_(&t, "+10");
    LNV_CHECK(TFSW_WAKE_);
    /* Asking for the next deadline only is not a poll. */
    {
        uint32_t n = 0u;
        LNV_CHECK_OK(lnv_fsw_poll_at_(t.w, NULL, 0u, &n, NULL, t.now));
    }
    LNV_CHECK(!TFSW_WAKE_);
    /* What is not due yet when the application polls gets a wake of its own, also after another rename. */
    tfsw_rules_run_(&t, "+5; R d/ e/; P");
    LNV_CHECK(TFSW_WAIT_ == 10 * ms && !TFSW_WAKE_);
    tfsw_rules_run_(&t, "+5; R e/ f/; +5");
    LNV_CHECK(TFSW_WAKE_);
    tfsw_rules_run_(&t, "P");
    LNV_CHECK(TFSW_WAIT_ == 5 * ms && !TFSW_WAKE_);
    tfsw_rules_run_(&t, "+5");
    LNV_CHECK(TFSW_WAKE_);
#undef TFSW_WAIT_
#undef TFSW_WAKE_
    tfsw_rules_close_(&t);
}

/* Removing a root discards what is queued for it, and only that. */
static void test_queue_remove_discards(void)
{
    TfswRules_ t;
    LnvFsWatchDesc d = lnv_fs_watch_desc_default();
    LnvFsWatchEvent ev[8];
    uint32_t n = 0u;
    d.debounce_ms = 0u;
    if (!tfsw_rules_open_(&t, d, LNV_FS_WATCH_RECURSIVE)) return;
    lnv_mutex_lock(&t.w->mu);
    t.w->roots[1].id = 2u;
    t.w->roots[1].active = true;
    t.w->roots[1].in_use = true;
    (void)lnv_fsw_push_event_locked_(t.w, 1u, LNV_FS_WATCH_CREATED, 0u, false, "a", 1u, NULL, 0u, t.now);
    (void)lnv_fsw_push_event_locked_(t.w, 2u, LNV_FS_WATCH_CREATED, 0u, false, "a", 1u, NULL, 0u, t.now);
    (void)lnv_fsw_push_event_locked_(t.w, 1u, LNV_FS_WATCH_RENAMED, 0u, false, "c", 1u, "b", 1u, t.now);
    lnv_mutex_unlock(&t.w->mu);
    lnv_fs_watch_remove(t.w, 1u);
    LNV_CHECK_OK(lnv_fsw_poll_at_(t.w, ev, 8u, &n, NULL, t.now));
    LNV_CHECK_EQ_U64(n, 1u);
    LNV_CHECK_EQ_U64(ev[0].watch_id, 2u);
    tfsw_rules_close_(&t);
}

/* Random operations on a model file system whose events arrive late (fsw_model.h). The fuzz target fs_watch_queue
 * runs the same model. */
static void test_queue_model(void)
{
    LnvContext *ctx = NULL;
    uint64_t rng = 0x20261223CAFEBABEull;
    int run, overflows = 0;
    LNV_CHECK_OK(lnv_context_create(NULL, &ctx));
    for (run = 0; run < 24000; ++run) {
        uint8_t data[1200];
        size_t size, i;
        rng ^= rng << 13, rng ^= rng >> 7, rng ^= rng << 17;
        size = 2u + (size_t)((rng >> 20) % (run % 16 == 0 ? 1198u : 78u));
        for (i = 0u; i < size; ++i) {
            rng ^= rng << 13, rng ^= rng >> 7, rng ^= rng << 17;
            data[i] = (uint8_t)(rng >> 24);
        }
        if (fsw_model_run_(ctx, data, size, false, &overflows) > 0) {
            printf("  run %d:\n", run);
            (void)fsw_model_run_(ctx, data, size, true, NULL);
            lnv_test_fail(__FILE__, __LINE__, "the application has what is in the model file system");
            break;
        }
    }
    lnv_context_destroy(ctx);
}

/* Without memory events turn into OVERFLOW; poll() itself never fails. */
static void test_queue_out_of_memory(void)
{
    int fail_at;
    for (fail_at = 0; fail_at < 48; ++fail_at) {
        LnvTrackingAllocator tr;
        LnvAllocStats st;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *ctx = NULL;
        LnvFsWatch *w = NULL;
        LnvFsWatchDesc d = lnv_fs_watch_desc_default();
        LnvResult r;
        LNV_CHECK_OK(lnv_tracking_allocator_init(&tr, NULL));
        cd.allocator = &tr.iface;
        LNV_CHECK_OK(lnv_context_create(&cd, &ctx));
        d.debounce_ms = 0u;
        lnv_tracking_allocator_fail_after(&tr, fail_at);
        r = lnv_fs_watch_create(ctx, &d, &w);
        if (r == LNV_OK) {
            LnvFsWatchEvent ev[128];
            uint32_t n = 0u, i, created = 0u;
            bool overflow = false;
            lnv_mutex_lock(&w->mu);
            w->has_renames = true;
            w->roots[0].id = 1u;
            w->roots[0].in_use = true;
            w->roots[0].active = true;
            for (i = 0u; i < 80u; ++i) {
                char name[32];
                int len = snprintf(name, sizeof(name), "file_%04u", (unsigned)i);
                (void)lnv_fsw_push_event_locked_(w, 1u, LNV_FS_WATCH_CREATED, 0u, false, name, (size_t)len, NULL, 0u, 1);
            }
            lnv_mutex_unlock(&w->mu);
            LNV_CHECK_OK(lnv_fsw_poll_at_(w, ev, 128u, &n, NULL, 2));
            for (i = 0u; i < n; ++i) {
                if (ev[i].kind == LNV_FS_WATCH_OVERFLOW) overflow = true;
                if (ev[i].kind == LNV_FS_WATCH_CREATED) created++;
            }
            LNV_CHECK(overflow || created == 80u);
            lnv_fs_watch_destroy(w);
        } else {
            LNV_CHECK(r == LNV_ERR_OUT_OF_MEMORY || r == LNV_ERR_UNSUPPORTED);
        }
        lnv_tracking_allocator_fail_after(&tr, -1);
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_stats(&tr, &st);
        LNV_CHECK_EQ_U64(st.live_count, 0u);
        lnv_tracking_allocator_destroy(&tr);
        if (r == LNV_ERR_UNSUPPORTED) return;
    }
}

/* ==== Scripts on a real folder ============================================================== */

/* Steps, separated by ";". A path that starts with "out:" is in the folder next to the watched one.
 *   w P       write a file (a new number)      mk P    make a directory
 *   mv P Q    rename, replaces a file          rm P    delete, with contents
 *   start     add, then the application lists the folder           scan  it lists the folder again
 *   sync      follow the events until the application has what is on the disk
 *   saw E, F  these events were delivered in this order (fsw_event_text_)
 *   has P     follow the events until the application has P
 *   hold      from now to the next "sync" the worker does nothing, so all events arrive at once. Everything before is
 *             settled: renames are not taken apart as they are right after "start"
 *   stop      the worker is to stop when it lists the next directory     stopped  wait for that
 *   next N    it goes on, and stops again at the directory after this one, N points later    go   it goes on for good
 * Not on Windows:
 *   chmod P M  the permissions, octal ("." is the root)      open P  a program has it open      close  not any more
 * Linux:
 *   swap P Q   the two change places, see tfsw_can_swap_() */
static bool tfsw_full_(const TfswRoot_ *r, const char *p, char *out)
{
    if (strncmp(p, "out:", 4u) == 0) return tfsw_join_(out, TFSW_PATH_, r->out, p + 4);
    return tfsw_join_(out, TFSW_PATH_, r->root, p);
}

/* `events` are separated by commas; other events may come in between. */
static bool tfsw_saw_all_(const TfswRoot_ *r, const char *events)
{
    const char *at = r->log;
    while (*events != '\0') {
        char one[FSW_PATH_];
        size_t len;
        while (*events == ' ') ++events;
        len = strcspn(events, ",");
        (void)snprintf(one, sizeof(one), "%.*s", (int)len, events);
        at = tfsw_find_(at, one);
        if (at == NULL) return false;
        events += len;
        if (*events == ',') ++events;
    }
    return true;
}

/* w, mk, mv and rm. On Windows any of them can fail for a moment because the watcher, or a virus scanner, has just
 * opened the thing to look at it. */
static bool tfsw_file_step_(const char *cmd, const char *a, const char *b, const char *text)
{
    int64_t end = lnv_time_now_ns() + 10 * LNV_NS_PER_SEC;
    for (;;) {
        if (cmd[0] == 'w' ? tfsw_write_(a, text) : cmd[0] == 'r' ? tfsw_remove_(a) : cmd[1] == 'k' ? tfsw_mkdir_(a) : tfsw_rename_(a, b)) return true;
#if defined(_WIN32)
        if (GetLastError() != ERROR_ACCESS_DENIED && GetLastError() != ERROR_SHARING_VIOLATION) return false;
        if (lnv_time_now_ns() >= end) return false;
        lnv_sleep_ns(LNV_NS_PER_MS);
#else
        (void)end;
        return false;
#endif
    }
}

#if defined(LNV_PLATFORM_LINUX)
/* "mv --exchange" */
static bool tfsw_swap_(const char *a, const char *b)
{
#  if defined(SYS_renameat2)
    return syscall(SYS_renameat2, AT_FDCWD, a, AT_FDCWD, b, 2 /* RENAME_EXCHANGE */) == 0;
#  else
    (void)a;
    (void)b;
    errno = ENOSYS;
    return false;
#  endif
}
#endif

static const char *tfsw_step_(TfswEnv_ *e, char *step, bool hold, uint32_t pass)
{
    TfswRoot_ *r = &e->r[0];
    char cmd[16] = "", a[128] = "", b[128] = "", fa[TFSW_PATH_], fb[TFSW_PATH_], num[16];
    if (sscanf(step, " %15s %127s %127s", cmd, a, b) < 1) return NULL;
    if (!tfsw_full_(r, a, fa) || !tfsw_full_(r, b, fb)) return "path too long";
    if (r->id != 0u) tfsw_log_(r, "%s\n", step);
    if (strcmp(cmd, "w") == 0 || strcmp(cmd, "mk") == 0 || strcmp(cmd, "mv") == 0 || strcmp(cmd, "rm") == 0) {
        (void)snprintf(num, sizeof(num), "%d", ++e->ver);
        return tfsw_file_step_(cmd, fa, fb, num) ? NULL : "the operation failed";
    }
#if !defined(_WIN32)
    if (strcmp(cmd, "chmod") == 0) {
        return chmod(strcmp(a, ".") == 0 ? r->root : fa, (mode_t)strtoul(b, NULL, 8)) == 0 ? NULL : "chmod failed";
    }
    if (strcmp(cmd, "open") == 0) {
        e->opened = open(fa, O_RDONLY) + 1;
        return e->opened > 0 ? NULL : "cannot open it";
    }
    if (strcmp(cmd, "close") == 0) {
        if (e->opened > 0) close(e->opened - 1);
        e->opened = 0;
        return NULL;
    }
#endif
#if defined(LNV_PLATFORM_LINUX)
    if (strcmp(cmd, "swap") == 0) return tfsw_swap_(fa, fb) ? NULL : "cannot exchange them";
#endif
    if (strcmp(cmd, "start") == 0) {
        if (!tfsw_start_(e, 0)) return "cannot start";
        return !hold || tfsw_hold_(e) ? NULL : "the worker does not call wake_fn";
    }
    if (strcmp(cmd, "scan") == 0) {
        tfsw_app_scan_(r, &r->app);
        return NULL;
    }
    if (strcmp(cmd, "sync") == 0) {
        tfsw_release_(e);
        if (tfsw_sync_(e, 0)) return NULL;
        (void)tfsw_differences_(r, "after 10 s");
        return "the application does not have what is on the disk";
    }
    if (strcmp(cmd, "hold") == 0) {
        if (hold) return NULL; /* since "start" */
        return tfsw_flush_(e, 0) && tfsw_hold_(e) ? NULL : "the worker does not call wake_fn";
    }
    if (strcmp(cmd, "stop") == 0) {
        if (!tfsw_flush_(e, 0)) return "wrong events before the listing";
        tfsw_list_stop_(e, pass);
        return NULL;
    }
    if (strcmp(cmd, "stopped") == 0) return tfsw_list_stopped_(e) ? NULL : "the worker does not list anything";
    if (strcmp(cmd, "next") == 0) {
        tfsw_list_next_(e, (uint32_t)atoi(a));
        return NULL;
    }
    if (strcmp(cmd, "go") == 0) {
        tfsw_list_go_(e);
        return NULL;
    }
    if (strcmp(cmd, "has") == 0) {
        const int64_t end = lnv_time_now_ns() + 10 * LNV_NS_PER_SEC;
        while (fsw_find_(&r->app.m, a) < 0) {
            if (lnv_time_now_ns() >= end) return "the application has not heard of it";
            if (tfsw_pump_(e, 256u)) lnv_sleep_ns(LNV_NS_PER_MS);
        }
        return NULL;
    }
    if (strcmp(cmd, "saw") == 0) {
        while (*step == ' ') step++;
        return tfsw_saw_all_(r, step + 4) ? NULL : "events were not delivered";
    }
    return "unknown step";
}

typedef enum TfswMode_ {
    TFSW_FREE_,
    TFSW_HELD_, /* from "start" to the next "sync" the worker does nothing, so all events arrive at once */
    TFSW_LATE_, /* "stop" stops it later in the listing, see tfsw_list_stop_() */
    TFSW_LATER_
} TfswMode_;

static void tfsw_script_(const char *script, LnvFsWatchFlags flags, uint32_t debounce_ms, TfswMode_ mode)
{
    static const char *const modes[] = {"", ", worker held", ", stopped late", ", stopped later"};
    TfswEnv_ e;
    const char *at = script, *err = NULL;
    if (!tfsw_open_(&e, debounce_ms, 1)) return;
    e.r[0].flags = flags;
    while (*at != '\0' && err == NULL) {
        char step[256];
        size_t len = strcspn(at, ";");
        (void)snprintf(step, sizeof(step), "%.*s", (int)len, at);
        err = tfsw_step_(&e, step, mode == TFSW_HELD_, mode == TFSW_LATE_ ? 1u : mode == TFSW_LATER_ ? 2u : 0u);
        at += len + (at[len] == ';' ? 1u : 0u);
    }
    tfsw_release_(&e);
    if (err == NULL && !tfsw_flush_(&e, 0)) {
        (void)tfsw_differences_(&e.r[0], "at the end");
        err = "wrong events came later";
    }
    if (err == NULL && !tfsw_alive_(&e, 0)) {
        (void)tfsw_differences_(&e.r[0], "changes in every directory");
        err = "a directory does not report any more";
    }
#if !defined(_WIN32)
    if (e.opened > 0) close(e.opened - 1);
#endif
    if (err != NULL) {
        lnv_test_failf(__FILE__, __LINE__, "%s: \"%s\" (debounce %u ms%s)\n%s", err, script, (unsigned)debounce_ms,
                       modes[mode], e.r[0].log != NULL ? e.r[0].log : "");
    }
    tfsw_close_(&e);
}

static void tfsw_scripts_(const char *const *scripts, size_t count, LnvFsWatchFlags flags)
{
    size_t i;
    for (i = 0u; i < count && !lnv_test_current_failed(); ++i) {
        tfsw_script_(scripts[i], flags, 0u, TFSW_FREE_);
        tfsw_script_(scripts[i], flags, 20u, TFSW_FREE_);
        tfsw_script_(scripts[i], flags, 10u, TFSW_HELD_);
    }
}

#define TFSW_SCRIPTS_(table, flags) tfsw_scripts_(table, sizeof(table) / sizeof((table)[0]), flags)

static void test_files(void)
{
    static const char *const scripts[] = {
        "start; w a; mk d; w d/b; sync; mv a c; sync; rm c; sync; rm d; sync",
        "start; w a; sync; saw C a; w a; sync; saw M a; rm a; sync; saw D a",
        /* A tag editor writes the file and then renames it. */
        "w a; start; w a; mv a b; sync",
        "w a; start; rm a; w a; mv a b; sync",
        "w a; w b; start; w a; mv a b; sync",
        "w a; w b; start; mv a b; rm b; sync",
        "w a; w b; start; mv a t; mv b a; mv t b; sync",
        /* The application listed the folder before the file was deleted, and the event says "created" as well. */
        "start; w F; scan; rm F; sync",
        "w f3; w out:n; start; mv out:n f3; rm f3; sync",
        "w f3; w out:n; start; mv out:n f3; sync",
        /* Moved out, and a new one of that name. */
        "w a; start; mv a out:a; w a; sync",
        "w a; w b; start; mv a out:a; mv b a; sync",
        "w a; start; mv a out:a; sync; saw D a",
        "w a; start; mv a A; sync; w A; sync", /* one file for most volumes of Windows and macOS */
        "w a; w b; start; mv a out:a; mv b out:b; w a; mv a b; sync",
        /* Linux drops the second event of that name if the first one was not read yet (KI-370). */
        "w a; w out:b; start; mv a c; mv out:b c; sync",
        "w a; w out:b; w c; start; mv a c; mv out:b c; mv c d; sync",
        "w a; w out:b; start; hold; mv a c; mv out:b c; sync",
    };
    TFSW_SCRIPTS_(scripts, LNV_FS_WATCH_RECURSIVE);
}

static void test_directories(void)
{
    static const char *const scripts[] = {
        /* The same name for another thing. */
        "mk D; w D/x; start; mv D out:D; mk D; sync",
        "mk D; w D/x; start; mv D out:D; mk D; w D/y; sync; w D/z; sync",
        "w X; start; rm X; mk X; w X/a; sync",
        "mk X; w X/a; start; rm X; w X; sync",
        "mk D; w D/x; start; rm D; mk D; w D/y; sync; w D/z; sync",
        "start; mk D; w D/x; mv D out:D; sync",
        "start; mk D; w D/x; rm D; sync",
        /* A new version of an album replaces the old one. */
        "mk A; w A/old; start; mk A.new; w A.new/x; mv A A.bak; mv A.new A; sync",
        "mk A; w A/old; mk N; w N/x; start; w N/x; mv A B; mv N A; sync",
        "w f; mk d; w d/z; start; mv f g; mv d e; mv g e/f; sync",
        "mk a; w a/1; mk b; w b/2; start; mv a t; mv b a; mv t b; sync",
        "mk a; w a/1; start; mv a b; w b/1; w b/2; rm b/1; sync",
        /* Renamed before anyone could look into it. */
        "start; mk D; mv D E; sync; w E/x; sync",
        "start; mk D; w D/x; mv D E; mv E F; sync; w F/y; sync",
        "mk D; start; mk D/s; mv D E; sync; w E/s/x; sync",
        "mk D; start; mk D/s; w D/s/a; mv D/s E; rm D; sync; w E/x; sync",
        "start; mk D; mv D E; mk D; sync; w E/x; w D/y; sync",
        "mk d2; w d2/x; start; mk d3; mv d3 d4; mv d2 d3; sync; w d3/y; w d4/z; sync",
        "mk a; mk a/b; mk a/b/c; w a/b/c/x; start; mv a z; sync; w z/b/c/y; sync; mv z/b b; sync; w b/c/z; sync",
        "mk a; mk a/b; start; mv a/b c; mv a c/a; sync; w c/a/x; sync",
        "mk d; w d/x; start; mv d D; sync; w D/y; sync",
        /* What the names stand for now is not what the events were about. */
        "start; w a; mv a b; mk a; w a/x; sync; w a/y; sync",
        "start; mk a; w a/x; mv a b; w a; sync; w b/y; sync",
        "start; w a; mv a b; rm b; mk b; w b/x; sync",
        "w a; start; w a; rm a; mk a; mv a b; w a; sync; w b/x; sync",
        "mk a; w a/x; w f; start; mv a t; mv f a; mv t f; sync; w f/y; sync",
        "mk a; w a/x; w f; start; w f; mv f t; mv a f; mv t a; sync; w f/y; sync",
    };
    TFSW_SCRIPTS_(scripts, LNV_FS_WATCH_RECURSIVE);
}

/* The watcher reports what is in a directory that arrives: the application never lists it. */
static void test_directory_contents(void)
{
    static const char *const scripts[] = {
        "mk out:D; w out:D/a; mk out:D/s; w out:D/s/b; start; mv out:D D; sync; saw C D/, C D/a; saw C D/, C D/s/, C D/s/b",
        "mk out:D; w out:D/a; mk out:D/s; w out:D/s/b; start; mv out:D D; sync; w D/s/c; sync",
        "mk A; mk B; mk A/D; w A/D/x; mk A/D/s; w A/D/s/y; start; mv A/D B/D; sync; w B/D/y; w B/D/s/z; sync",
        "mk out:D; w out:D/a; start; mv out:D D; mv D E; sync; w E/b; sync",
        "mk out:D; mk out:D/s; mk out:D/s/t; w out:D/s/t/a; start; mv out:D D; mv D/s S; mv S/t D/t; sync; w D/t/b; sync",
    };
    TFSW_SCRIPTS_(scripts, LNV_FS_WATCH_RECURSIVE);
}

/* More happens between the CREATED of a directory and the moment the worker lists it: what it finds is newer than the
 * events that are still to come, or is another directory of that name. */
static void test_changes_before_listing(void)
{
    static const char *const exact[] = {
        /* What was listed is delivered before the events that are older. */
        "mk out:d; w out:d/f; start; stop; mv out:d d; mk e; stopped; mv d/f d/g; mv d/g d/h; next; stopped; has d/h; go",
        /* The worker knows k at its old place and finds it in d. It stops at three points while it lists d/k. */
        "mk k; w k/x; start; stop; mk d; stopped; mv k d/k; next; stopped; w d/k/y; rm d/k/x; go; sync; w d/k/z; sync",
        "mk k; w k/x; start; stop; mk d; stopped; mv k d/k; next 1; stopped; w d/k/y; rm d/k/x; go; sync; w d/k/z; sync",
        "mk k; w k/x; start; stop; mk d; stopped; mv k d/k; next 2; stopped; w d/k/y; rm d/k/x; go; sync; w d/k/z; sync",
    };
    static const char *const scripts[] = {
        "start; stop; mk d; stopped; w d/x; mk d/s; w d/s/y; mv d/s d/t; go; sync; w d/t/y; sync",
        "start; stop; mk d; stopped; mv d e; mk d; w d/new; go; sync; w e/x; w d/y; sync",
        "start; stop; mk d; stopped; w d/x; mv d e; mk d; mk d/s; w d/s/new; go; sync; mv d e/d; sync",
        "start; stop; mk d; stopped; mv d e; mk d; w d/new; mv d f; mv e d; go; sync",
        "start; stop; mk d; stopped; mv d out:d; w d; go; sync",
        "start; stop; mk d; stopped; w d/x; rm d; mk d; w d/y; go; sync",
        "start; stop; mk d; stopped; rm d; go; sync",
        "w g; start; stop; mk d; stopped; mv g d/g; w g; mv d e; go; sync",
        "start; stop; mk d; stopped; mk d/s; mv d/s s; mk d/s; w d/s/z; w s/a; go; sync",
        "start; stop; mk d; stopped; mk d/a; mk d/a/b; w d/a/b/c; mv d/a/b b; mv d/a b/a; go; sync",
        "mk k; w k/x; start; stop; mk d; stopped; mv k d/k; w d/k/x; mv d/k k; go; sync",
        "mk k; w k/x; start; stop; mk d; stopped; mv k d/k; mv d k; go; sync",
        "w g; start; stop; mk d; stopped; mv g d/g; rm d/g; mk d/g; w d/g/x; go; sync",
        "start; stop; mk d; stopped; w d/a; mv d/a d/b; rm d/b; mk d/b; w d/b/x; mv d/b d/a; go; sync",
        /* Windows reports what happens in T/d before T is listed, so before the application has heard of T/d. */
        "mk out:T; mk out:T/d; start; sync; mv out:T T; w T/d/x; has T/d/x; mv T/d T/f; sync; w T/f/x; sync",
        "mk out:T; mk out:T/d; start; sync; mv out:T T; mk T/d/e; has T/d/e; mv T/d f; sync; w f/e/x; sync",
        /* A file that is renamed twice before the directory is listed: the application never hears of the first name,
         * and cannot read the second one any more. */
        "mk out:d; w out:d/f; start; stop; mv out:d d; stopped; mv d/f g; mv g h; go; sync",
        "mk out:d; w out:d/f; start; stop; mv out:d d; stopped; mv d/f d/g; mv d/g d/h; go; sync",
        /* The same as in test_files() (KI-370), but the second file comes from a directory that is not watched yet. */
        "w a; start; stop; mk e; stopped; mk d; w d/b; mv a c; mv d/b c; go; sync",
        "w a; w b; start; mv a c; mv b c; sync",
        /* The directory it is moved into is below it by the time it is listed. */
        "mk p; w p/x; start; stop; mk d; stopped; mv d p/d; mv p/d d; mv p d/p; go; sync; w d/p/y; sync",
        "mk p; mk p/q; w p/q/x; start; stop; mk d; stopped; mv d p/q/d; mv p/q/d d; mv p d/p; go; sync; w d/p/q/y; sync",
        /* What was found in the new directory leaves with the old one of that name. */
        "mk d; mk e; mk e/p; w e/p/x; start; stop; mk d/p; stopped; mv d out:d; mv e d; go; sync; w d/p/y; sync",
#if defined(LNV_PLATFORM_LINUX)
        /* A new directory was listed, and then another one takes its place. That the first one is gone is only reported
         * when nobody has it open any more. */
        "mk x; w x/f; start; stop; mk d; stopped; open d; mv x d; go; sync; w d/g; sync; close; sync",
        "mk out:x; w out:x/f; start; stop; mk d; stopped; open d; mv out:x d; go; sync; w d/g; sync; close; sync",
#endif
    };
    size_t i;
    for (i = 0u; i < sizeof(exact) / sizeof(exact[0]) && !lnv_test_current_failed(); ++i) {
        tfsw_script_(exact[i], LNV_FS_WATCH_RECURSIVE, 0u, TFSW_FREE_);
    }
    for (i = 0u; i < sizeof(scripts) / sizeof(scripts[0]) && !lnv_test_current_failed(); ++i) {
        tfsw_script_(scripts[i], LNV_FS_WATCH_RECURSIVE, 0u, TFSW_FREE_);
        tfsw_script_(scripts[i], LNV_FS_WATCH_RECURSIVE, 20u, TFSW_FREE_);
        tfsw_script_(scripts[i], LNV_FS_WATCH_RECURSIVE, 0u, TFSW_LATE_);
        tfsw_script_(scripts[i], LNV_FS_WATCH_RECURSIVE, 0u, TFSW_LATER_);
    }
}

static void test_ignore_hidden(void)
{
    static const char *const scripts[] = {
        "start; w .a; w b; sync; w .a; w b; rm .a; sync",
        "mk .d; w .d/a; mk c; w c/.h; start; w .d/b; w c/.h; w c/d; sync",
        /* A folder is prepared under a hidden name. */
        "mk .t; w .t/x; mk .t/s; start; mv .t A; sync; w A/y; w A/s/z; sync",
        "mk A; w A/x; start; mv A .t; sync; w .t/y; mv .t B; sync; w B/z; sync",
        "w .a; w b; start; mv .a c; mv b .b; sync",
    };
    TFSW_SCRIPTS_(scripts, LNV_FS_WATCH_RECURSIVE | LNV_FS_WATCH_IGNORE_HIDDEN);
    {
        /* Nothing hidden is ever mentioned. */
        TfswEnv_ e;
        char p[TFSW_PATH_];
        if (!tfsw_open_(&e, 0u, 1)) return;
        e.r[0].flags = LNV_FS_WATCH_RECURSIVE | LNV_FS_WATCH_IGNORE_HIDDEN;
        LNV_CHECK(tfsw_start_(&e, 0));
        LNV_CHECK(tfsw_join_(p, sizeof(p), e.r[0].root, ".x") && tfsw_write_(p, "1"));
        LNV_CHECK(tfsw_flush_(&e, 0));
        LNV_CHECK(e.r[0].log != NULL && strstr(e.r[0].log, ".x") == NULL);
        tfsw_close_(&e);
    }
}

/* Without LNV_FS_WATCH_RECURSIVE only the entries of the folder itself are reported. */
static void test_not_recursive(void)
{
    TfswEnv_ e;
    char p[TFSW_PATH_], q[TFSW_PATH_];
    if (!tfsw_open_(&e, 0u, 1)) return;
    e.r[0].flags = 0u;
    LNV_CHECK(tfsw_join_(p, sizeof(p), e.r[0].root, "d") && tfsw_mkdir_(p));
    LNV_CHECK(tfsw_start_(&e, 0));
    LNV_CHECK(tfsw_join_(p, sizeof(p), e.r[0].root, "d/x") && tfsw_write_(p, "1"));
    LNV_CHECK(tfsw_join_(p, sizeof(p), e.r[0].out, "n") && tfsw_mkdir_(p));
    LNV_CHECK(tfsw_join_(p, sizeof(p), e.r[0].out, "n/y") && tfsw_write_(p, "1"));
    LNV_CHECK(tfsw_join_(p, sizeof(p), e.r[0].out, "n") && tfsw_join_(q, sizeof(q), e.r[0].root, "n") && tfsw_rename_(p, q));
    LNV_CHECK(tfsw_wait_for_(&e, 0, "C n/"));
    LNV_CHECK(tfsw_join_(p, sizeof(p), e.r[0].root, "d") && tfsw_join_(q, sizeof(q), e.r[0].root, "e") && tfsw_rename_(p, q));
    LNV_CHECK(tfsw_join_(p, sizeof(p), e.r[0].root, "e/x") && tfsw_write_(p, "2"));
    LNV_CHECK(tfsw_join_(p, sizeof(p), e.r[0].root, "z") && tfsw_write_(p, "3"));
    LNV_CHECK(tfsw_wait_for_(&e, 0, "C z"));
    LNV_CHECK(!tfsw_saw_(&e.r[0], "M d/x") && !tfsw_saw_(&e.r[0], "C d/x") && !tfsw_saw_(&e.r[0], "C n/y") &&
              !tfsw_saw_(&e.r[0], "M e/x"));
    tfsw_close_(&e);
}

/* An editor writes a temporary file and renames it over the old one. The temporary name may be reported as removed
 * (ignored by an application that never heard of it), but never as created, if both fall into one window. */
static void test_editor_safe_save(void)
{
    TfswEnv_ e;
    char tmp[TFSW_PATH_], notes[TFSW_PATH_];
    if (!tfsw_open_(&e, 1000u, 1)) return;
    LNV_CHECK(tfsw_join_(tmp, sizeof(tmp), e.r[0].root, "notes.tmp"));
    LNV_CHECK(tfsw_join_(notes, sizeof(notes), e.r[0].root, "notes.txt") && tfsw_write_(notes, "1"));
    LNV_CHECK(tfsw_start_(&e, 0));
    LNV_CHECK(tfsw_write_(tmp, "2"));
    LNV_CHECK(tfsw_rename_(tmp, notes));
    LNV_CHECK(tfsw_sync_(&e, 0));
    LNV_CHECK(tfsw_saw_(&e.r[0], "M notes.txt") || tfsw_saw_(&e.r[0], "C notes.txt"));
    LNV_CHECK(!tfsw_saw_(&e.r[0], "C notes.tmp") && !tfsw_saw_(&e.r[0], "M notes.tmp"));
    tfsw_close_(&e);
}

static void tfsw_many_files_(uint32_t debounce_ms)
{
    TfswEnv_ e;
    char p[TFSW_PATH_], q[TFSW_PATH_], name[32];
    int i, pass;
    if (!tfsw_open_(&e, debounce_ms, 1)) return;
    LNV_CHECK(tfsw_start_(&e, 0));
    for (pass = 0; pass < 3 && !lnv_test_current_failed(); ++pass) {
        const int count = pass == 1 ? 500 : 2000;
        for (i = 0; i < count; ++i) {
            (void)snprintf(name, sizeof(name), "%c_%04d", pass == 2 && i < 500 ? 'r' : 'm', i);
            LNV_CHECK(tfsw_join_(p, sizeof(p), e.r[0].root, name));
            if (pass == 0) LNV_CHECK(tfsw_write_(p, "7"));
            if (pass == 1) {
                (void)snprintf(name, sizeof(name), "r_%04d", i);
                LNV_CHECK(tfsw_join_(q, sizeof(q), e.r[0].root, name) && tfsw_rename_(p, q));
            }
            if (pass == 2) LNV_CHECK(tfsw_remove_(p));
            if ((i & 63) == 63) (void)tfsw_pump_(&e, 256u);
        }
        if (!tfsw_sync_(&e, 0)) lnv_test_failf(__FILE__, __LINE__, "pass %d: %d differences", pass, tfsw_differences_(&e.r[0], NULL));
    }
    LNV_CHECK_EQ_INT(e.r[0].app.m.n, 0);
    tfsw_close_(&e);
}

static void test_many_files_d0(void) { tfsw_many_files_(0u); }
static void test_many_files_d50(void) { tfsw_many_files_(50u); }
static void test_many_files_d500(void) { tfsw_many_files_(500u); }

/* ==== Random operations on real folders ===================================================== */

/* These tests are short: a few seconds in the CI. After a change to the watcher let them run longer, with other seeds:
 *   LNV_TEST_FSW_ROUNDS=400 LNV_TEST_FSW_SEED=7 lnv_platform_tests platform.fswatch.random_ops
 * (also platform.fswatch.win32_old_api_random_ops). The seed decides the operations, not when the watcher gets to see
 * them, so a failure can need several runs to come back. Linux has 128 inotify instances per user, and every folder
 * takes one: not more than 5 of these at the same time. */
static uint64_t tfsw_env_(const char *name, uint64_t def)
{
    const char *v = getenv(name);
    return v != NULL && v[0] != '\0' ? strtoull(v, NULL, 0) : def;
}

typedef struct TfswRandom_ {
    uint32_t debounce_ms;
    int roots, rounds, max_ops;
    int pause_ms;                  /* longest pause between two operations */
    uint64_t seed;
    bool fallback;                 /* Windows: without ReadDirectoryChangesExW */
    int segments, wrong, dead, overflows;   /* results; a segment is one round of one root */
} TfswRandom_;

static uint64_t g_tfsw_rng;

static uint32_t tfsw_rnd_(uint32_t n)
{
    g_tfsw_rng ^= g_tfsw_rng << 13;
    g_tfsw_rng ^= g_tfsw_rng >> 7;
    g_tfsw_rng ^= g_tfsw_rng << 17;
    return (uint32_t)((g_tfsw_rng >> 11) % n);
}

/* A random entry of the wanted type, or a new name in a random directory. */
static bool tfsw_pick_(const FswList_ *t, bool dir, char *out)
{
    int i, n = 0, k;
    for (i = 0; i < t->n; ++i) n += t->e[i].dir == dir ? 1 : 0;
    if (n == 0) return false;
    k = (int)tfsw_rnd_((uint32_t)n);
    for (i = 0; i < t->n; ++i) {
        if (t->e[i].dir == dir && k-- == 0) {
            memcpy(out, t->e[i].path, FSW_PATH_);
            return true;
        }
    }
    return false;
}

static bool tfsw_new_name_(const FswList_ *t, bool dir, char *out)
{
    char parent[FSW_PATH_] = "";
    if (tfsw_rnd_(3u) != 0u && tfsw_pick_(t, true, parent) && strlen(parent) > 100u) return false;
    (void)snprintf(out, FSW_PATH_, "%.100s%s%c%u", parent, parent[0] != '\0' ? "/" : "", dir ? 'd' : 'f', (unsigned)tfsw_rnd_(4u));
    return true;
}

static int tfsw_type_(const FswList_ *t, const char *p)
{
    int i = fsw_find_(t, p);
    return i < 0 ? 0 : t->e[i].dir ? 2 : 1;
}

/* `a` and `b` are relative to the root, "out:" as in the scripts. */
static bool tfsw_do_(TfswEnv_ *e, TfswRoot_ *r, const char *cmd, const char *a, const char *b)
{
    char fa[TFSW_PATH_], fb[TFSW_PATH_], num[16];
    bool ok = false;
    if (!tfsw_full_(r, a, fa) || !tfsw_full_(r, b, fb)) return false;
    (void)snprintf(num, sizeof(num), "%d", ++e->ver);
    if (cmd[0] == 'w') ok = tfsw_write_(fa, num);
    else if (cmd[0] == 'r') ok = tfsw_remove_(fa);
    else if (cmd[1] == 'k') ok = tfsw_mkdir_(fa);
    else ok = tfsw_rename_(fa, fb);
    tfsw_log_(r, "%s %s%s%s%s\n", cmd, a, b[0] != '\0' ? " " : "", b, ok ? "" : " (failed)");
    return ok;
}

static void tfsw_random_op_(TfswEnv_ *e, TfswRoot_ *r, uint32_t op)
{
    FswList_ t, o;
    char a[FSW_PATH_] = "", b[FSW_PATH_] = "", x[FSW_PATH_ + 8];
    int i, dirs = 0;
    memset(&t, 0, sizeof(t));
    memset(&o, 0, sizeof(o));
    tfsw_scan_(&t, r->root, "", false);
    for (i = 0; i < t.n; ++i) dirs += t.e[i].dir ? 1 : 0;
#define TFSW_DO_(cmd, p, q) tfsw_do_(e, r, cmd, p, q)
    switch (op) {
    case 0:  /* write */
        if (tfsw_new_name_(&t, false, a) && tfsw_type_(&t, a) != 2) (void)TFSW_DO_("w", a, "");
        break;
    case 1:  /* delete a file */
        if (tfsw_pick_(&t, false, a)) (void)TFSW_DO_("rm", a, "");
        break;
    case 2:  /* rename a file */
        if (tfsw_pick_(&t, false, a) && tfsw_new_name_(&t, false, b) && strcmp(a, b) != 0 && tfsw_type_(&t, b) != 2) (void)TFSW_DO_("mv", a, b);
        break;
    case 3:  /* make a directory */
        if (dirs < 8 && tfsw_new_name_(&t, true, a)) (void)TFSW_DO_("mk", a, "");
        break;
    case 4:  /* delete a directory */
        if (tfsw_pick_(&t, true, a)) (void)TFSW_DO_("rm", a, "");
        break;
    case 5:  /* rename a directory */
        if (tfsw_pick_(&t, true, a) && tfsw_new_name_(&t, true, b) && tfsw_type_(&t, b) == 0 && !fsw_below_(b, a)) (void)TFSW_DO_("mv", a, b);
        break;
    case 6:  /* a file leaves */
        if (tfsw_pick_(&t, false, a)) {
            (void)snprintf(x, sizeof(x), "out:f%u", (unsigned)tfsw_rnd_(4u));
            (void)TFSW_DO_("mv", a, x);
        }
        break;
    case 7:  /* a file arrives */
        (void)snprintf(x, sizeof(x), "out:f%u", (unsigned)tfsw_rnd_(4u));
        if (tfsw_new_name_(&t, false, b) && tfsw_type_(&t, b) != 2) {
            tfsw_scan_(&o, r->out, "", false);
            if (tfsw_type_(&o, x + 4) == 1 || TFSW_DO_("w", x, "")) (void)TFSW_DO_("mv", x, b);
        }
        break;
    case 8:  /* a directory leaves */
        if (tfsw_pick_(&t, true, a)) {
            (void)snprintf(x, sizeof(x), "out:d%u", (unsigned)tfsw_rnd_(4u));
            tfsw_scan_(&o, r->out, "", false);
            if (tfsw_type_(&o, x + 4) == 0 || TFSW_DO_("rm", x, "")) (void)TFSW_DO_("mv", a, x);
        }
        break;
    case 9:  /* a directory arrives with its contents */
        tfsw_scan_(&o, r->out, "", false);
        if (dirs < 12 && tfsw_pick_(&o, true, a) && tfsw_new_name_(&t, true, b) && tfsw_type_(&t, b) == 0) {
            (void)snprintf(x, sizeof(x), "out:%.200s", a);
            (void)TFSW_DO_("mv", x, b);
        }
        break;
    case 10: /* a file becomes a directory, or the other way round */
        if (tfsw_pick_(&t, tfsw_rnd_(2u) == 0u, a) && TFSW_DO_("rm", a, "")) {
            (void)TFSW_DO_(tfsw_type_(&t, a) == 1 ? "mk" : "w", a, "");
        }
        break;
    case 11: /* deleted and written again */
        if (tfsw_pick_(&t, false, a) && TFSW_DO_("rm", a, "")) (void)TFSW_DO_("w", a, "");
        break;
    case 12: /* a tag editor */
        if (tfsw_pick_(&t, false, a) && tfsw_new_name_(&t, false, b) && tfsw_type_(&t, b) != 2 && TFSW_DO_("w", a, "") && strcmp(a, b) != 0) {
            (void)TFSW_DO_("mv", a, b);
        }
        break;
    case 13: /* safe save */
        if (tfsw_new_name_(&t, false, a) && tfsw_type_(&t, a) != 2) {
            (void)snprintf(x, sizeof(x), "%.200s.tmp", a);
            if (TFSW_DO_("w", x, "")) (void)TFSW_DO_("mv", x, a);
        }
        break;
    default: /* a directory is made, filled and renamed */
        if (dirs < 8 && tfsw_new_name_(&t, true, a) && tfsw_new_name_(&t, true, b) && tfsw_type_(&t, a) == 0 &&
            tfsw_type_(&t, b) == 0 && strcmp(a, b) != 0 && !fsw_below_(b, a) && TFSW_DO_("mk", a, "")) {
            (void)snprintf(x, sizeof(x), "%.200s/f0", a);
            (void)TFSW_DO_("w", x, "");
            (void)TFSW_DO_("mv", a, b);
        }
        break;
    }
#undef TFSW_DO_
    free(t.e);
    free(o.e);
}

static void tfsw_random_(TfswRandom_ *t)
{
    TfswEnv_ e;
    int round, i, k, shown = 0;
    if (!tfsw_open_(&e, t->debounce_ms, t->roots)) return;
    if (t->fallback) e.w->test.no_read_dir_ex = true;
    g_tfsw_rng = t->seed != 0u ? t->seed : 1u;
    for (i = 0; i < t->roots; ++i) {
        for (k = 0; k < 12; ++k) tfsw_random_op_(&e, &e.r[i], tfsw_rnd_(15u));
        LNV_CHECK(tfsw_start_(&e, i));
    }
    for (round = 0; round < t->rounds; ++round) {
        /* Now and then the worker is held up, or the application starts anew in the middle of the changes. */
        const bool hold = round % 4 == 3;
        for (i = 0; i < t->roots; ++i) tfsw_clear_(&e.r[i]);
        if (hold) LNV_CHECK(tfsw_hold_(&e));
        for (i = 0; i < t->roots; ++i) {
            const int n = 1 + (int)tfsw_rnd_((uint32_t)t->max_ops);
            const int restart = !hold && round % 4 == 1 && tfsw_rnd_(4u) == 0u ? (int)tfsw_rnd_((uint32_t)n) : -1;
            for (k = 0; k < n; ++k) {
                if (k == restart) {
                    lnv_fs_watch_remove(e.w, e.r[i].id);
                    tfsw_log_(&e.r[i], "restart\n");
                    LNV_CHECK(tfsw_start_(&e, i));
                }
                tfsw_random_op_(&e, &e.r[i], tfsw_rnd_(15u));
                if (t->pause_ms > 0 && tfsw_rnd_(3u) == 0u) lnv_sleep_ns((int64_t)tfsw_rnd_((uint32_t)t->pause_ms * 1000u) * 1000);
                if (!hold && tfsw_rnd_(3u) == 0u) (void)tfsw_pump_(&e, 1u + tfsw_rnd_(8u));
            }
        }
        tfsw_release_(&e);
        for (k = 0; k < 3; ++k) {
            for (i = 0; i < t->roots && k > 0; ++i) tfsw_touch_all_(&e, i, k == 2);
            for (i = 0; i < t->roots; ++i) {
                if (tfsw_sync_(&e, i)) continue;
                if (k == 0) t->wrong++;
                else t->dead++;
                if (shown++ < 3) {
                    printf("  round %d, root %d: %s\n%s", round, i, k == 0 ? "wrong state" : "dead directory", e.r[i].log);
                    (void)tfsw_differences_(&e.r[i], "after 10 s");
                }
                /* Start again, so that the next round counts for itself. */
                lnv_fs_watch_remove(e.w, e.r[i].id);
                LNV_CHECK(tfsw_start_(&e, i));
            }
        }
        t->segments += t->roots;
        if (shown >= 6) break;
    }
    for (i = 0; i < t->roots; ++i) t->overflows += e.r[i].app.overflows;
    tfsw_close_(&e);
}

static void tfsw_random_case_(uint32_t debounce_ms, int pause_ms, bool fallback)
{
    TfswRandom_ t;
    memset(&t, 0, sizeof(t));
    t.debounce_ms = debounce_ms;
    t.roots = 12;
    t.rounds = (int)tfsw_env_("LNV_TEST_FSW_ROUNDS", 4u); /* 4: with and without tfsw_hold_() and a new start */
    t.max_ops = 8;
    t.pause_ms = pause_ms;
    t.seed = tfsw_env_("LNV_TEST_FSW_SEED", 0x20261223CAFEBABEull) + debounce_ms;
    t.fallback = fallback;
    tfsw_random_(&t);
    printf("  debounce %u ms%s: %d segments, %d wrong, %d with a dead directory, %d overflows\n", (unsigned)debounce_ms,
           fallback ? ", old API" : "", t.segments, t.wrong, t.dead, t.overflows);
    LNV_CHECK_EQ_INT(t.wrong + t.dead, 0);
}

static void test_random_ops(void)
{
    tfsw_random_case_(0u, 0, false);
    tfsw_random_case_(10u, 3, false);
    tfsw_random_case_(50u, 0, false);
}

/* The worker itself moves directories about while it lists one: before it looks at the directory, before it reads the
 * names, and after that. So the disk is never what the events that are still to come say, however fast the machine is. */
typedef struct TfswBusy_ {
    TfswEnv_ e;
    LnvMutex mu;      /* log, random numbers, `left`: held during the operations, on either thread */
    int left;         /* how many operations the worker may still do in this round */
} TfswBusy_;

static void tfsw_busy_ops_(TfswBusy_ *b, int n)
{
    /* Mostly directories that change places. */
    static const uint8_t ops[] = {0u, 3u, 3u, 4u, 5u, 5u, 5u, 5u, 5u, 5u, 5u, 8u, 9u, 9u, 10u, 14u};
    while (n-- > 0) tfsw_random_op_(&b->e, &b->e.r[0], ops[tfsw_rnd_((uint32_t)sizeof(ops))]);
}

static void tfsw_busy_on_list_(void *user)
{
    TfswBusy_ *b = (TfswBusy_ *)user;
    lnv_mutex_lock(&b->mu);
    if (b->left > 0) {
        const int n = (int)tfsw_rnd_((uint32_t)(b->left < 4 ? b->left : 4) + 1u);
        b->left -= n > 0 ? n : 1;
        tfsw_log_(&b->e.r[0], "  listing:\n");
        tfsw_busy_ops_(b, n);
        tfsw_log_(&b->e.r[0], "  go on\n");
    }
    lnv_mutex_unlock(&b->mu);
}

static void tfsw_random_listing_(TfswRandom_ *t)
{
    TfswBusy_ b;
    TfswRoot_ *r;
    int round, k, shown = 0;
    memset(&b, 0, sizeof(b));
    if (!tfsw_open_(&b.e, t->debounce_ms, 1)) return;
    LNV_CHECK_OK(lnv_mutex_init(&b.mu));
    b.e.w->test.no_read_dir_ex = t->fallback;
    b.e.w->test.on_list = tfsw_busy_on_list_;
    b.e.w->test.on_list_user = &b;
    r = &b.e.r[0];
    g_tfsw_rng = t->seed != 0u ? t->seed : 1u;
    LNV_CHECK(tfsw_start_(&b.e, 0));
    for (round = 0; round < t->rounds && shown < 3; ++round) {
        const int64_t end = lnv_time_now_ns() + (int64_t)t->pause_ms * LNV_NS_PER_MS;
        lnv_mutex_lock(&b.mu);
        tfsw_clear_(r);
        b.left = 1 + (int)tfsw_rnd_((uint32_t)t->max_ops);
        tfsw_busy_ops_(&b, 1 + (int)tfsw_rnd_(3u));
        while (b.left > 0 && lnv_time_now_ns() < end) {
            if (tfsw_rnd_(8u) == 0u) (void)tfsw_pump_(&b.e, 1u + tfsw_rnd_(8u));
            lnv_mutex_unlock(&b.mu);
            lnv_sleep_ns(LNV_NS_PER_MS / 10);
            lnv_mutex_lock(&b.mu);
        }
        b.left = 0;
        lnv_mutex_unlock(&b.mu);
        for (k = 0; k < 3; ++k) {
            if (k > 0) tfsw_touch_all_(&b.e, 0, k == 2);
            if (tfsw_sync_(&b.e, 0)) continue;
            if (k == 0) t->wrong++;
            else t->dead++;
            ++shown;
            printf("  round %d: %s\n%s", round, k == 0 ? "wrong state" : "dead directory", r->log);
            (void)tfsw_differences_(r, "after 10 s");
            lnv_fs_watch_remove(b.e.w, r->id);
            LNV_CHECK(tfsw_start_(&b.e, 0));
        }
        t->segments++;
    }
    t->overflows = r->app.overflows;
    tfsw_close_(&b.e);
    lnv_mutex_destroy(&b.mu);
}

static void test_random_ops_while_listing(void)
{
    static const uint32_t debounce[] = {0u, 10u};
    size_t i;
#if defined(_WIN32)
    const int rounds = 15, wait_ms = 60; /* it waits for a quiet moment before it lists */
#else
    const int rounds = 100, wait_ms = 3;
#endif
    for (i = 0u; i < 2u; ++i) {
        TfswRandom_ t;
        memset(&t, 0, sizeof(t));
        t.debounce_ms = debounce[i];
        t.rounds = (int)tfsw_env_("LNV_TEST_FSW_ROUNDS", (uint64_t)rounds);
        t.pause_ms = wait_ms;
        t.max_ops = 8;
        t.seed = tfsw_env_("LNV_TEST_FSW_SEED", 0x20261223D15EA5E5ull) + debounce[i];
        tfsw_random_listing_(&t);
        printf("  debounce %u ms: %d segments, %d wrong, %d with a dead directory, %d overflows\n",
               (unsigned)debounce[i], t.segments, t.wrong, t.dead, t.overflows);
        LNV_CHECK_EQ_INT(t.wrong + t.dead, 0);
    }
}

/* ==== Life cycle ============================================================================ */

typedef struct TfswWrongThread_ {
    LnvFsWatch *w;
    const char *dir;
    LnvResult add_res, poll_res;
} TfswWrongThread_;

static void tfsw_wrong_thread_(void *user)
{
    TfswWrongThread_ *a = (TfswWrongThread_ *)user;
    LnvFsWatchId id = 0u;
    LnvFsWatchEvent ev;
    uint32_t n = 0u;
    a->add_res = lnv_fs_watch_add(a->w, a->dir, 0u, &id);
    a->poll_res = lnv_fs_watch_poll(a->w, &ev, 1u, &n, NULL);
}

static void test_lifecycle_and_errors(void)
{
    TfswEnv_ e;
    LnvFsWatch *w = NULL;
    LnvFsWatchDesc d;
    LnvFsWatchId id1 = 0u, id2 = 0u;
    char file[TFSW_PATH_], missing[TFSW_PATH_];
    LnvThread *th = NULL;
    TfswWrongThread_ wt;
    uint32_t i;

    if (!tfsw_open_(&e, 0u, 1)) return;
    LNV_CHECK(tfsw_join_(file, sizeof(file), e.r[0].root, "file") && tfsw_write_(file, "1"));
    LNV_CHECK(tfsw_join_(missing, sizeof(missing), e.r[0].root, "missing"));

    lnv_fs_watch_destroy(NULL);
    LNV_CHECK_EQ_INT(lnv_fs_watch_create(NULL, NULL, &w), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_fs_watch_create(e.ctx, NULL, NULL), LNV_ERR_INVALID_ARGUMENT);
    d = lnv_fs_watch_desc_default();
    d.size = 1u;
    LNV_CHECK_EQ_INT(lnv_fs_watch_create(e.ctx, &d, &w), LNV_ERR_INVALID_ARGUMENT);
    d = lnv_fs_watch_desc_default();
    d.debounce_ms = LNV_FS_WATCH_MAX_DEBOUNCE_MS + 1u;
    LNV_CHECK_EQ_INT(lnv_fs_watch_create(e.ctx, &d, &w), LNV_ERR_INVALID_ARGUMENT);
    d = lnv_fs_watch_desc_default();
    d.max_queue_events = 10u;
    LNV_CHECK_EQ_INT(lnv_fs_watch_create(e.ctx, &d, &w), LNV_ERR_INVALID_ARGUMENT);
    d.max_queue_events = 100000u;
    LNV_CHECK_EQ_INT(lnv_fs_watch_create(e.ctx, &d, &w), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(w == NULL);

    LNV_CHECK_OK(lnv_fs_watch_create(e.ctx, NULL, &w));
    LNV_CHECK_EQ_U64(lnv_fsw_worker_wake_count_for_test_(w), 0u);
    LNV_CHECK_EQ_INT(lnv_fs_watch_add(w, e.r[0].root, (1u << 2), &id1), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_fs_watch_add(w, e.r[0].root, (1u << 31), &id1), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_fs_watch_add(w, file, 0u, &id1), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_fs_watch_add(w, missing, 0u, &id1), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(lnv_fs_watch_add(w, "", 0u, &id1), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_fs_watch_add(w, "\xFF\xFE", 0u, &id1), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_fs_watch_add(w, e.r[0].root, LNV_FS_WATCH_RECURSIVE, &id1));
    LNV_CHECK(id1 != 0u);
    LNV_CHECK_EQ_INT(lnv_fs_watch_add(w, e.r[0].root, 0u, &id2), LNV_ERR_ALREADY_EXISTS);

    memset(&wt, 0, sizeof(wt));
    wt.w = w;
    wt.dir = e.r[0].root;
    LNV_CHECK_OK(lnv_thread_create(NULL, tfsw_wrong_thread_, &wt, "fsw-wrong", &th));
    lnv_thread_join(th);
    LNV_CHECK_EQ_INT(wt.add_res, LNV_ERR_WRONG_THREAD);
    LNV_CHECK_EQ_INT(wt.poll_res, LNV_ERR_WRONG_THREAD);

    lnv_fs_watch_remove(w, 0u);
    lnv_fs_watch_remove(w, id1);
    lnv_fs_watch_remove(w, id1);
    /* A removed slot can be used again, any number of times. */
    for (i = 0u; i < LNV_FS_WATCH_MAX_ROOTS + 4u; ++i) {
        LNV_CHECK_OK(lnv_fs_watch_add(w, e.r[0].root, LNV_FS_WATCH_RECURSIVE, &id2));
        if (i + 1u < LNV_FS_WATCH_MAX_ROOTS + 4u) lnv_fs_watch_remove(w, id2);
    }
    /* Destroyed while events are pending. */
    LNV_CHECK(tfsw_write_(file, "2"));
    lnv_fs_watch_destroy(w);
    tfsw_close_(&e);
}

static void tfsw_churn_(void *user)
{
    TfswRoot_ *r = (TfswRoot_ *)user;
    char a[TFSW_PATH_], b[TFSW_PATH_], c[TFSW_PATH_];
    uint32_t i;
    LnvAtomicU32 *stop = (LnvAtomicU32 *)(void *)r->log;
    if (!tfsw_join_(a, sizeof(a), r->root, "d") || !tfsw_join_(b, sizeof(b), r->root, "e") || !tfsw_join_(c, sizeof(c), r->root, "d/f")) return;
    for (i = 0u; lnv_atomic_load_u32(stop, LNV_ORDER_RELAXED) == 0u; ++i) {
        (void)tfsw_mkdir_(a);
        (void)tfsw_write_(c, "1");
        if ((i & 1u) != 0u) (void)tfsw_rename_(a, b);
        (void)tfsw_remove_(b);
    }
}

/* add, remove and destroy while another thread changes the folder and the worker calls wake_fn. */
static void test_concurrent_destroy(void)
{
    TfswEnv_ e;
    TfswRoot_ churn;
    LnvAtomicU32 stop = {0u};
    LnvThread *th = NULL;
    int iter;
    if (!tfsw_open_(&e, 0u, 1)) return;
    churn = e.r[0];
    churn.log = (char *)(void *)&stop;
    LNV_CHECK_OK(lnv_thread_create(NULL, tfsw_churn_, &churn, "fsw-churn", &th));
    for (iter = 0; iter < 200; ++iter) {
        LnvFsWatch *w = NULL;
        LnvFsWatchDesc d = e.desc;
        LnvFsWatchId id = 0u;
        LnvFsWatchEvent ev[64];
        uint32_t n = 0u;
        uint64_t before;
        d.debounce_ms = iter % 3 == 0 ? 0u : 1u;
        LNV_CHECK_OK(lnv_fs_watch_create(e.ctx, &d, &w));
        LNV_CHECK_OK(lnv_fs_watch_add(w, e.r[0].root, LNV_FS_WATCH_RECURSIVE, &id));
        lnv_sleep_ns(LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_fs_watch_poll(w, ev, 64u, &n, NULL));
        if (iter % 2 == 0) {
            lnv_fs_watch_remove(w, id);
            LNV_CHECK_OK(lnv_fs_watch_poll(w, ev, 64u, &n, NULL));
            LNV_CHECK_EQ_U64(n, 0u);
            LNV_CHECK_OK(lnv_fs_watch_add(w, e.r[0].root, LNV_FS_WATCH_RECURSIVE, &id));
        }
        lnv_fs_watch_destroy(w);
        before = lnv_atomic_load_u64(&e.wakes, LNV_ORDER_RELAXED);
        if (iter % 20 == 0) lnv_sleep_ns(LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(lnv_atomic_load_u64(&e.wakes, LNV_ORDER_RELAXED), before);
    }
    lnv_atomic_store_u32(&stop, 1u, LNV_ORDER_RELAXED);
    lnv_thread_join(th);
    tfsw_close_(&e);
}

/* Every single allocation fails once, from create() to the events of a real folder. Whatever is lost is announced
 * by OVERFLOW, and everything is watched again when there is memory. */
static void test_out_of_memory(void)
{
    int fail_at, failed_adds = 0;
    for (fail_at = 0; fail_at < 60 && !lnv_test_current_failed(); ++fail_at) {
        static const char *const steps[] = {"mk n", "w n/x", "mv n m", "w m/y", "mv a b", "rm d", "mk d", "w d/z"};
        TfswEnv_ e;
        LnvFsWatchId id = 0u;
        LnvResult r;
        size_t i;
        bool added;
        if (!tfsw_open_(&e, 0u, 1)) return;
        (void)tfsw_do_(&e, &e.r[0], "w", "a", "");
        (void)tfsw_do_(&e, &e.r[0], "mk", "d", "");
        lnv_tracking_allocator_fail_after(&e.tr, fail_at);
        r = lnv_fs_watch_add(e.w, e.r[0].root, LNV_FS_WATCH_RECURSIVE, &id);
        added = r == LNV_OK;
        if (!added) {
            LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
            failed_adds++;
            lnv_tracking_allocator_fail_after(&e.tr, -1);
            LNV_CHECK_OK(lnv_fs_watch_add(e.w, e.r[0].root, LNV_FS_WATCH_RECURSIVE, &id));
        }
        e.r[0].id = id;
        tfsw_app_scan_(&e.r[0], &e.r[0].app);
        for (i = 0u; i < sizeof(steps) / sizeof(steps[0]); ++i) {
            char step[32];
            (void)snprintf(step, sizeof(step), "%s", steps[i]);
            (void)tfsw_step_(&e, step, false, false);
            if (i % 3u == 0u) lnv_sleep_ns(LNV_NS_PER_MS / 4);
            (void)tfsw_pump_(&e, 256u);
        }
        lnv_tracking_allocator_fail_after(&e.tr, -1);
        if (!tfsw_sync_(&e, 0) || !tfsw_alive_(&e, 0)) {
            printf("  allocation %d:\n%s", fail_at, e.r[0].log);
            (void)tfsw_differences_(&e.r[0], "out of memory");
            lnv_test_fail(__FILE__, __LINE__, "recovers from a failed allocation");
        }
        tfsw_close_(&e);
    }
    LNV_CHECK(failed_adds > 0);
}

static void test_root_gone(void)
{
    int i;
    for (i = 0; i < 4; ++i) {               /* with and without debounce; empty and not */
        TfswEnv_ e;
        LnvFsWatchId id = 0u;
        int k;
        if (!tfsw_open_(&e, i % 2 == 0 ? 0u : 20u, 1)) return;
        if (i >= 2) {
            LNV_CHECK(tfsw_do_(&e, &e.r[0], "mk", "d", ""));
            LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "d/a", ""));
        }
        LNV_CHECK(tfsw_start_(&e, 0));
        if (i >= 2) LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "d/b", ""));
        LNV_CHECK(tfsw_remove_(e.r[0].root));
        LNV_CHECK(tfsw_wait_for_(&e, 0, "G"));
        /* Made again: the old root stays gone, a new add works. */
        LNV_CHECK(tfsw_mkdir_(e.r[0].root));
        LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "x", ""));
        for (k = 0; k < 20; ++k) {
            (void)tfsw_pump_(&e, 256u);
            lnv_sleep_ns(LNV_NS_PER_MS);
        }
        LNV_CHECK_EQ_INT(e.r[0].app.gone, 1);
        LNV_CHECK(!tfsw_saw_(&e.r[0], "C x"));
        id = e.r[0].id;
        LNV_CHECK(tfsw_start_(&e, 0));
        lnv_fs_watch_remove(e.w, id);
        lnv_fs_watch_remove(e.w, id);
        LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "y", ""));
        LNV_CHECK(tfsw_flush_(&e, 0));
        LNV_CHECK_EQ_INT(e.r[0].app.gone, 1);
        tfsw_close_(&e);
    }
}

/* The root is renamed. Windows only tells when something changes inside, the others at once. */
static void test_root_renamed(void)
{
    TfswEnv_ e;
    char p[TFSW_PATH_], moved[TFSW_PATH_];
    if (!tfsw_open_(&e, 0u, 1)) return;
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "a", ""));
    LNV_CHECK(tfsw_start_(&e, 0));
    LNV_CHECK(tfsw_join_(moved, sizeof(moved), e.r[0].out, "moved") && tfsw_rename_(e.r[0].root, moved));
    LNV_CHECK(tfsw_join_(p, sizeof(p), moved, "b") && tfsw_write_(p, "1"));
    LNV_CHECK(tfsw_wait_for_(&e, 0, "G"));
    LNV_CHECK(tfsw_write_(p, "2"));
    LNV_CHECK(tfsw_pump_(&e, 256u));
    LNV_CHECK(!tfsw_saw_(&e.r[0], "C b") && !tfsw_saw_(&e.r[0], "M b"));
    LNV_CHECK_EQ_INT(e.r[0].app.gone, 1);
    tfsw_close_(&e);
}

/* No timers and no polling: nothing runs while nothing happens. */
static void test_idle_zero_wakeup(void)
{
    TfswEnv_ e;
    uint64_t before;
    int64_t end;
    if (!tfsw_open_(&e, 50u, 1)) return;
    LNV_CHECK(tfsw_start_(&e, 0));
    LNV_CHECK(tfsw_flush_(&e, 0));
    /* The last events may still be on their way through the worker: wait for a quiet second. */
    end = lnv_time_now_ns() + 10 * LNV_NS_PER_SEC;
    do {
        (void)tfsw_pump_(&e, 256u);
        before = lnv_fsw_worker_wake_count_for_test_(e.w);
        lnv_sleep_ns(LNV_NS_PER_SEC);
    } while (lnv_fsw_worker_wake_count_for_test_(e.w) != before && lnv_time_now_ns() < end);
    before = lnv_fsw_worker_wake_count_for_test_(e.w);
    lnv_sleep_ns(2 * LNV_NS_PER_SEC);
    LNV_CHECK_EQ_U64(lnv_fsw_worker_wake_count_for_test_(e.w), before);
    tfsw_close_(&e);
}

/* wake_fn is called without the lock, and once between two polls, however much happens. */
static void test_wake_calls(void)
{
    TfswEnv_ e;
    uint64_t base, seen, polls = 0u;
    int i, k;
    if (!tfsw_open_(&e, 0u, 1)) return;
    LNV_CHECK(tfsw_start_(&e, 0));
    LNV_CHECK(tfsw_flush_(&e, 0));
    LNV_CHECK(tfsw_hold_(&e)); /* checks the lock */
    tfsw_release_(&e);
    LNV_CHECK(tfsw_flush_(&e, 0));
    base = lnv_atomic_load_u64(&e.wakes, LNV_ORDER_RELAXED);
    seen = base;
    for (i = 0; i < 5; ++i) {
        char name[16];
        int64_t end = lnv_time_now_ns() + 10 * LNV_NS_PER_SEC;
        for (k = 0; k < 100; ++k) {
            (void)snprintf(name, sizeof(name), "f%d_%d", i, k);
            LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", name, ""));
        }
        /* The application sleeps until it is called. */
        while (lnv_atomic_load_u64(&e.wakes, LNV_ORDER_RELAXED) == seen && lnv_time_now_ns() < end) lnv_sleep_ns(LNV_NS_PER_MS);
        LNV_CHECK(lnv_atomic_load_u64(&e.wakes, LNV_ORDER_RELAXED) > seen);
        seen = lnv_atomic_load_u64(&e.wakes, LNV_ORDER_RELAXED);
        (void)tfsw_pump_(&e, 256u);
        polls++;
    }
    LNV_CHECK(lnv_atomic_load_u64(&e.wakes, LNV_ORDER_RELAXED) - base <= polls + 1u);
    LNV_CHECK(tfsw_sync_(&e, 0));
    tfsw_close_(&e);
}

/* An application that sleeps until wake_fn is called hears of everything, also of what was not due at the last poll. */
static void test_wake_is_never_missed(void)
{
    TfswEnv_ e;
    int i;
    if (!tfsw_open_(&e, 20u, 1)) return;
    LNV_CHECK(tfsw_start_(&e, 0));
    for (i = 0; i < 12 && !lnv_test_current_failed(); ++i) {
        static const char *const steps[] = {"mk d", "mv d e", "w e/x", "mv e d", "w d/x", "rm d"};
        char step[16];
        uint64_t seen;
        int64_t end = lnv_time_now_ns() + 10 * LNV_NS_PER_SEC;
        (void)snprintf(step, sizeof(step), "%s", steps[i % 6]);
        LNV_CHECK(tfsw_step_(&e, step, false, false) == NULL);
        for (;;) {
            seen = lnv_atomic_load_u64(&e.wakes, LNV_ORDER_RELAXED);
            (void)tfsw_pump_(&e, 256u);
            if (tfsw_differences_(&e.r[0], NULL) == 0) break;
            while (lnv_atomic_load_u64(&e.wakes, LNV_ORDER_RELAXED) == seen && lnv_time_now_ns() < end) lnv_sleep_ns(LNV_NS_PER_MS / 4);
            if (lnv_time_now_ns() >= end) {
                lnv_test_failf(__FILE__, __LINE__, "no wake after \"%s\"", steps[i % 6]);
                break;
            }
        }
    }
    tfsw_close_(&e);
}

/* The worker has nothing left to find out about what the application was told. */
static bool tfsw_settle_(TfswEnv_ *e)
{
    int64_t end = lnv_time_now_ns() + 10 * LNV_NS_PER_SEC;
    for (;;) {
        bool settled;
        (void)tfsw_pump_(e, 256u);
        lnv_mutex_lock(&e->w->mu);
        settled = e->w->live_count == 0u && (!e->w->has_renames || (!e->w->roots[0].rescanning &&
                  (e->w->reads == NULL || e->w->reads->count == 0u)));
        lnv_mutex_unlock(&e->w->mu);
        if (settled) return true;
        if (lnv_time_now_ns() >= end) return false;
        lnv_sleep_ns(LNV_NS_PER_MS);
    }
}

/* Two changes, the second 40 ms after the first. The application is called for the first one and polls, when the
 * second one is not due yet. It is called again for that. */
static void test_wake_for_what_was_not_due(void)
{
    TfswEnv_ e;
    int i;
    if (!tfsw_open_(&e, 80u, 1)) return;
    LNV_CHECK(tfsw_start_(&e, 0));
    for (i = 0; i < 4; ++i) {
        int64_t end;
        LNV_CHECK(tfsw_settle_(&e));
        end = lnv_time_now_ns() + 10 * LNV_NS_PER_SEC;
        LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "a", ""));
        lnv_sleep_ns(40 * LNV_NS_PER_MS);
        LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "b", ""));
        for (;;) {
            uint64_t seen = lnv_atomic_load_u64(&e.wakes, LNV_ORDER_RELAXED);
            (void)tfsw_pump_(&e, 256u);
            if (tfsw_differences_(&e.r[0], NULL) == 0) break;
            while (lnv_atomic_load_u64(&e.wakes, LNV_ORDER_RELAXED) == seen && lnv_time_now_ns() < end) lnv_sleep_ns(LNV_NS_PER_MS);
            if (lnv_time_now_ns() >= end) {
                lnv_test_fail(__FILE__, __LINE__, "called for what the last poll left behind");
                break;
            }
        }
    }
    tfsw_close_(&e);
}

/* A directory on a slow disk is listed: poll() does not wait for that. */
static void test_poll_does_not_wait_for_disk(void)
{
    TfswEnv_ e;
    LnvFsWatchEvent ev[8];
    uint32_t n = 0u;
    if (!tfsw_open_(&e, 0u, 1)) return;
    LNV_CHECK(tfsw_start_(&e, 0));
    LNV_CHECK(tfsw_flush_(&e, 0));
    tfsw_list_stop_(&e, 0u);
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "mk", "d", ""));
    LNV_CHECK(tfsw_list_stopped_(&e));
    LNV_CHECK_OK(lnv_fs_watch_poll(e.w, ev, 0u, &n, NULL));
    tfsw_list_go_(&e);
    LNV_CHECK(tfsw_sync_(&e, 0));
    LNV_CHECK(tfsw_alive_(&e, 0));
    LNV_CHECK(lnv_atomic_load_u32(&e.list_late, LNV_ORDER_ACQUIRE) == 0u);
    tfsw_close_(&e);
}

/* The queue of the watcher is full: OVERFLOW at once, whatever the debounce time is. */
static void test_queue_overflow(void)
{
    TfswEnv_ e;
    LnvFsWatchDesc d;
    LnvFsWatchEvent ev[8];
    uint32_t n = 0u;
    int i;
    int64_t end;
    if (!tfsw_open_(&e, 0u, 1)) return;
    lnv_fs_watch_destroy(e.w);
    d = e.desc;
    d.debounce_ms = LNV_FS_WATCH_MAX_DEBOUNCE_MS;
    d.max_queue_events = 64u;
    LNV_CHECK_OK(lnv_fs_watch_create(e.ctx, &d, &e.w));
    /* A directory with more in it than fits. */
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "mk", "out:d", ""));
    for (i = 0; i < 100; ++i) {
        char name[16];
        (void)snprintf(name, sizeof(name), "out:d/%d", i);
        LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", name, ""));
    }
    LNV_CHECK(tfsw_start_(&e, 0));
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "mv", "out:d", "d"));
    end = lnv_time_now_ns() + 10 * LNV_NS_PER_SEC;
    while (n == 0u && lnv_time_now_ns() < end) {
        LNV_CHECK_OK(lnv_fs_watch_poll(e.w, ev, 8u, &n, NULL));
        lnv_sleep_ns(LNV_NS_PER_MS);
    }
    LNV_CHECK(n >= 1u && ev[0].kind == LNV_FS_WATCH_OVERFLOW && ev[0].path == NULL);
    tfsw_close_(&e);
}

/* The queue of the system overflows while the worker is busy. Afterwards everything is watched again, also what
 * was created in the meantime. */
static void test_system_overflow(void)
{
#if defined(_WIN32)
    const int files = 1500;  /* 64 KiB of names for one folder */
#else
    const int files = 12000; /* two events each on average; the queue of inotify holds 16384 unless it was changed */
#endif
    TfswEnv_ e;
    char name[32];
    int i, round;
    if (!tfsw_open_(&e, 0u, 1)) return;
    LNV_CHECK(tfsw_start_(&e, 0));
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "mk", "old", ""));
    LNV_CHECK(tfsw_flush_(&e, 0));
    for (round = 0; round < 2; ++round) {
        LNV_CHECK(tfsw_hold_(&e));
        for (i = 0; i < files; ++i) {
            (void)snprintf(name, sizeof(name), "f%d", i % 50);
            (void)tfsw_do_(&e, &e.r[0], i % 100 < 50 ? "w" : "rm", name, "");
        }
        (void)snprintf(name, sizeof(name), "new%d", round);
        LNV_CHECK(tfsw_do_(&e, &e.r[0], "mk", name, ""));
        (void)snprintf(name, sizeof(name), "new%d/s", round);
        LNV_CHECK(tfsw_do_(&e, &e.r[0], "mk", name, ""));
        LNV_CHECK(tfsw_do_(&e, &e.r[0], "mv", round == 0 ? "old" : "older", round == 0 ? "older" : "oldest"));
        tfsw_clear_(&e.r[0]);
        tfsw_release_(&e);
        LNV_CHECK(tfsw_sync_(&e, 0));
        LNV_CHECK(tfsw_flush_(&e, 0));
        LNV_CHECK(tfsw_alive_(&e, 0));
#if !defined(__APPLE__) /* FSEvents merges events instead */
        LNV_CHECK(tfsw_saw_(&e.r[0], "O"));
#endif
    }
    tfsw_close_(&e);
}

/* One root inside another: both report, and removing one does not touch the other. */
static void test_nested_roots(void)
{
    int inner_first;
    for (inner_first = 0; inner_first < 2; ++inner_first) {
        TfswEnv_ e;
        if (!tfsw_open_(&e, 0u, 2)) return;
        LNV_CHECK(tfsw_do_(&e, &e.r[0], "mk", "S", ""));
        LNV_CHECK(tfsw_do_(&e, &e.r[0], "mk", "S/t", ""));
        LNV_CHECK(tfsw_join_(e.r[1].root, sizeof(e.r[1].root), e.r[0].root, "S"));
        LNV_CHECK(tfsw_start_(&e, inner_first));
        LNV_CHECK(tfsw_start_(&e, 1 - inner_first));
        LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "S/a", ""));
        LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "S/t/b", ""));
        LNV_CHECK(tfsw_sync_(&e, 0));
        LNV_CHECK(tfsw_sync_(&e, 1));
        LNV_CHECK(tfsw_alive_(&e, 0));
        LNV_CHECK(tfsw_alive_(&e, 1));
        lnv_fs_watch_remove(e.w, e.r[1].id);
        LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "S/a", ""));
        LNV_CHECK(tfsw_sync_(&e, 0));
        LNV_CHECK(tfsw_alive_(&e, 0));
        tfsw_close_(&e);
    }
}

#if defined(_WIN32)
/* A junction needs no privilege, a symbolic link does. `target` without "\\?\". */
static bool tfsw_junction_(const WCHAR *link, const WCHAR *target)
{
    struct {
        DWORD tag;
        WORD bytes, reserved;
        WORD name_at, name_bytes, print_at, print_bytes;
        WCHAR text[2 * TFSW_PATH_];
    } data;
    HANDLE h;
    DWORD got = 0u;
    BOOL ok;
    const int n = swprintf(data.text, TFSW_PATH_, L"\\??\\%ls", target);
    if (n <= 0 || !CreateDirectoryW(link, NULL)) return false;
    data.tag = IO_REPARSE_TAG_MOUNT_POINT;
    data.reserved = 0u;
    data.name_at = 0u;
    data.name_bytes = (WORD)((size_t)n * sizeof(WCHAR));
    data.print_at = (WORD)(data.name_bytes + sizeof(WCHAR));
    data.print_bytes = 0u;
    data.text[n + 1] = L'\0';
    data.bytes = (WORD)(4u * sizeof(WORD) + data.name_bytes + 2u * sizeof(WCHAR));
    h = CreateFileW(link, GENERIC_WRITE, 0u, NULL, OPEN_EXISTING,
                    FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    ok = DeviceIoControl(h, FSCTL_SET_REPARSE_POINT, &data, 8u + data.bytes, NULL, 0u, &got, NULL);
    CloseHandle(h);
    return ok != FALSE;
}
#endif

/* `kind` 0: a symbolic link, 1: a junction (Windows). False if the system does not let us make one. */
static bool tfsw_link_(const char *link, const char *target, int kind)
{
#if defined(_WIN32)
    WCHAR wl[TFSW_PATH_], wt[TFSW_PATH_];
    if (!tfsw_wide_(link, wl) || !tfsw_wide_(target, wt)) return false;
    if (kind == 1) return tfsw_junction_(wl, wt + 4);
    return CreateSymbolicLinkW(wl, wt, SYMBOLIC_LINK_FLAG_DIRECTORY | 0x2u) != FALSE;
#else
    return kind == 0 && symlink(target, link) == 0;
#endif
}

#if defined(_WIN32)
#  define TFSW_LINK_IS_DIR_ true
#else
#  define TFSW_LINK_IS_DIR_ false
#endif

/* A link is an entry like any other. What it points to is neither listed nor watched, whether the link was there at
 * the start, or arrives alone, or in a directory. */
static void test_symlink_not_followed(void)
{
    int kind, made = 0;
    for (kind = 0; kind < 2; ++kind) {
        static const char *const places[] = {"old", "out:alone", "out:p/link"};
        TfswEnv_ e;
        char path[TFSW_PATH_], target[TFSW_PATH_];
        size_t i, links = 0u;
        if (!tfsw_open_(&e, 0u, 1)) return;
        LNV_CHECK(tfsw_do_(&e, &e.r[0], "mk", "out:x", ""));
        LNV_CHECK(tfsw_do_(&e, &e.r[0], "mk", "out:x/s", ""));
        LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "out:x/secret", ""));
        LNV_CHECK(tfsw_do_(&e, &e.r[0], "mk", "out:p", ""));
        LNV_CHECK(tfsw_full_(&e.r[0], "out:x", target));
        for (i = 0u; i < 3u; ++i) {
            if (tfsw_full_(&e.r[0], places[i], path) && tfsw_link_(path, target, kind)) links++;
        }
        if (links == 3u) {
            made++;
            LNV_CHECK_OK(lnv_fs_watch_add(e.w, e.r[0].root, LNV_FS_WATCH_RECURSIVE, &e.r[0].id));
            LNV_CHECK(tfsw_do_(&e, &e.r[0], "mv", "out:alone", "new"));
            LNV_CHECK(tfsw_do_(&e, &e.r[0], "mv", "out:p", "p"));
            LNV_CHECK(tfsw_wait_for_(&e, 0, TFSW_LINK_IS_DIR_ ? "C p/link/" : "C p/link"));
            LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "out:x/secret", ""));
            LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "out:x/s/more", ""));
            /* Listed after the others. */
            LNV_CHECK(tfsw_do_(&e, &e.r[0], "mk", "out:last", ""));
            LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "out:last/end", ""));
            LNV_CHECK(tfsw_do_(&e, &e.r[0], "mv", "out:last", "last"));
            LNV_CHECK(tfsw_wait_for_(&e, 0, "C last/end"));
            if (e.r[0].log == NULL || strstr(e.r[0].log, "old/s") != NULL || strstr(e.r[0].log, "new/s") != NULL ||
                strstr(e.r[0].log, "link/s") != NULL) {
                lnv_test_failf(__FILE__, __LINE__, "followed a link:\n%s", e.r[0].log != NULL ? e.r[0].log : "");
            }
        }
        tfsw_close_(&e);
    }
    LNV_CHECK(made >= 1);
}

#if !defined(_WIN32)
/* A name that is not UTF-8 is skipped; it neither shows up nor makes the application read everything again. */
static void test_name_not_utf8(void)
{
    TfswEnv_ e;
    char bad[TFSW_PATH_], good[TFSW_PATH_];
    if (!tfsw_open_(&e, 0u, 1)) return;
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "mk", "d", ""));
    LNV_CHECK(tfsw_start_(&e, 0));
    LNV_CHECK(tfsw_join_(bad, sizeof(bad), e.r[0].root, "d/\xD6\xD0\xFF.mp3"));
    LNV_CHECK(tfsw_join_(good, sizeof(good), e.r[0].root, "d/ok"));
    if (tfsw_write_(bad, "1")) { /* APFS refuses such names */
        LNV_CHECK(tfsw_write_(bad, "2"));
        LNV_CHECK(tfsw_write_(good, "3"));
        LNV_CHECK(tfsw_sync_(&e, 0));
        LNV_CHECK(tfsw_rename_(good, bad));               /* leaves the names that can be reported */
        LNV_CHECK(tfsw_sync_(&e, 0));
        LNV_CHECK(tfsw_rename_(bad, good));
        LNV_CHECK(tfsw_sync_(&e, 0));
        LNV_CHECK(tfsw_write_(bad, "4"));
        LNV_CHECK(tfsw_do_(&e, &e.r[0], "mv", "d", "out:d"));
        LNV_CHECK(tfsw_do_(&e, &e.r[0], "mv", "out:d", "n")); /* found when the directory is listed */
        LNV_CHECK(tfsw_sync_(&e, 0));
        LNV_CHECK(tfsw_alive_(&e, 0));
        LNV_CHECK(e.r[0].log != NULL && strstr(e.r[0].log, "mp3") == NULL);
        LNV_CHECK_EQ_INT(e.r[0].app.overflows, 0);
        LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&e.warnings, LNV_ORDER_RELAXED), 1u); /* only the first time */
    }
    tfsw_close_(&e);
}

/* One directory without permission (lost+found on every ext4 volume) does not keep the rest from being watched. */
static void test_unreadable_directory(void)
{
    TfswEnv_ e;
    char lost[TFSW_PATH_];
    const uid_t uid = geteuid();
    if (!tfsw_open_(&e, 0u, 1)) return;
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "mk", "S", ""));
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "mk", "lost", ""));
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "lost/a", ""));
    LNV_CHECK(tfsw_join_(lost, sizeof(lost), e.r[0].root, "lost") && chmod(lost, 0) == 0);
    if (uid == 0) {
        /* Permissions mean nothing to root, so somebody else watches. */
        const uid_t nobody = 65534;
        LNV_CHECK(chown(e.base, nobody, (gid_t)-1) == 0 && chown(e.r[0].root, nobody, (gid_t)-1) == 0);
        LNV_CHECK(seteuid(nobody) == 0);
    }
    LNV_CHECK(tfsw_start_(&e, 0));
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "mk", "T", ""));
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "T/x", ""));
    LNV_CHECK(tfsw_sync_(&e, 0));
    LNV_CHECK_EQ_INT(e.r[0].app.overflows, 0);
    if (uid == 0) LNV_CHECK(seteuid(uid) == 0);
    /* It can be read from now on. */
    LNV_CHECK(chmod(lost, 0755) == 0);
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "S/y", ""));
#if defined(LNV_PLATFORM_LINUX)
    LNV_CHECK(tfsw_wait_for_(&e, 0, "C lost/a"));
#endif
    tfsw_app_scan_(&e.r[0], &e.r[0].app);
    LNV_CHECK(tfsw_sync_(&e, 0));
    LNV_CHECK(tfsw_alive_(&e, 0));
    tfsw_close_(&e);
}
#endif

#if defined(LNV_PLATFORM_MACOS)
/* Runs /usr/bin/hdiutil, without its output. */
static bool tfsw_hdiutil_(const char *const *args)
{
    char *argv[16];
    posix_spawn_file_actions_t files;
    pid_t pid = 0;
    int i, status = -1;
    argv[0] = (char *)(uintptr_t)"hdiutil";
    for (i = 0; i < 14 && args[i] != NULL; ++i) argv[i + 1] = (char *)(uintptr_t)args[i];
    argv[i + 1] = NULL;
    if (posix_spawn_file_actions_init(&files) != 0) return false;
    (void)posix_spawn_file_actions_addopen(&files, 1, "/dev/null", O_WRONLY, 0);
    (void)posix_spawn_file_actions_addopen(&files, 2, "/dev/null", O_WRONLY, 0);
    i = posix_spawn(&pid, "/usr/bin/hdiutil", &files, NULL, argv, environ);
    (void)posix_spawn_file_actions_destroy(&files);
    if (i != 0) return false;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) continue;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static bool tfsw_attach_(const char *image, const char *at)
{
    const char *const args[] = {"attach", image, "-mountpoint", at, "-nobrowse", "-noverify", "-noautofsck", NULL};
    return tfsw_hdiutil_(args);
}

static bool tfsw_detach_(const char *at)
{
    const char *const args[] = {"detach", at, "-force", NULL};
    return tfsw_hdiutil_(args);
}

/* The system calls what is mounted by the name of the volume, not by the name of the directory: that is no rename.
 * r0/m has a volume mounted on it, r0/m/n another one, and r0/m is watched on its own as well. */
static void test_macos_mounted_volumes(void)
{
    TfswEnv_ e;
    char image[2][TFSW_PATH_], m[TFSW_PATH_], n[TFSW_PATH_], p[TFSW_PATH_];
    bool made = true, on_m = false, on_n = false;
    int i;
    if (!tfsw_open_(&e, 0u, 2)) return;
    for (i = 0; i < 2; ++i) {
        const char *args[] = {"create", "-size", "4m", "-fs", "HFS+", "-volname", "Another name", NULL, NULL};
        (void)snprintf(image[i], sizeof(image[i]), "%s/v%d.dmg", e.base, i);
        args[7] = image[i];
        made = made && tfsw_hdiutil_(args);
    }
    LNV_CHECK(made);
    LNV_CHECK(tfsw_join_(m, sizeof(m), e.r[0].root, "m") && tfsw_join_(n, sizeof(n), m, "n"));
    /* One of them has something in it when it is mounted. */
    LNV_CHECK(tfsw_mkdir_(m));
    if (made && tfsw_attach_(image[0], m)) {
        LNV_CHECK(tfsw_mkdir_(n));
        LNV_CHECK(tfsw_join_(p, sizeof(p), m, "x") && tfsw_write_(p, "1"));
        LNV_CHECK(tfsw_detach_(m));
    }
    LNV_CHECK(tfsw_start_(&e, 0));
    LNV_CHECK(tfsw_flush_(&e, 0));
    on_m = made && tfsw_attach_(image[0], m);
    LNV_CHECK(on_m);
    if (on_m) {
        LNV_CHECK(tfsw_wait_for_(&e, 0, "C m/"));
        LNV_CHECK(tfsw_sync_(&e, 0));
        /* Now the volume is a root, and something in it is unmounted. */
        (void)snprintf(e.r[1].root, sizeof(e.r[1].root), "%s", m);
        LNV_CHECK(tfsw_start_(&e, 1));
        on_n = tfsw_attach_(image[1], n);
        LNV_CHECK(on_n);
        LNV_CHECK(tfsw_sync_(&e, 1));
        if (on_n) LNV_CHECK(tfsw_detach_(n));
        LNV_CHECK(tfsw_write_(p, "2"));
        LNV_CHECK(tfsw_sync_(&e, 1));
        LNV_CHECK_EQ_INT(e.r[1].app.gone, 0);
        lnv_fs_watch_remove(e.w, e.r[1].id);
        LNV_CHECK(tfsw_detach_(m));
        LNV_CHECK(tfsw_sync_(&e, 0));
    }
    if (lnv_test_current_failed() && e.r[0].log != NULL) printf("%s", e.r[0].log);
    if (lnv_test_current_failed() && e.r[1].log != NULL) printf("--\n%s", e.r[1].log);
    tfsw_close_(&e);
}

/* A file with another name outside the root. Asked for the path of the file, the system may answer with that one: the
 * file is still there. */
static void test_macos_hard_link(void)
{
    TfswEnv_ e;
    char in[TFSW_PATH_], out[TFSW_PATH_];
    struct stat sb;
    int i;
    if (!tfsw_open_(&e, 0u, 1)) return;
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "a", ""));
    LNV_CHECK(tfsw_full_(&e.r[0], "a", in) && tfsw_join_(out, sizeof(out), e.base, "other name"));
    LNV_CHECK_EQ_INT(link(in, out), 0);
    LNV_CHECK(tfsw_start_(&e, 0));
    LNV_CHECK(tfsw_flush_(&e, 0));
    tfsw_clear_(&e.r[0]);
    for (i = 0; i < 5; ++i) {
        LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "a", ""));
        LNV_CHECK_EQ_INT(stat(out, &sb), 0);
        LNV_CHECK(tfsw_sync_(&e, 0));
    }
    LNV_CHECK(!tfsw_saw_(&e.r[0], "D a"));
    LNV_CHECK(tfsw_alive_(&e, 0));
    if (lnv_test_current_failed() && e.r[0].log != NULL) printf("%s", e.r[0].log);
    tfsw_close_(&e);
}

/* Case-only rename of an ancestor must report ROOT_GONE, and case-only rename of a subdirectory after
 * modifying a file inside it must not leave a ghost entry under the old spelling (KI-1283). */
static void test_macos_case_rename(void)
{
    /* 1. Ancestor directory case-only rename -> ROOT_GONE. */
    {
        TfswEnv_ e;
        char parent_old[TFSW_PATH_], parent_new[TFSW_PATH_], sub[TFSW_PATH_], probe[TFSW_PATH_];
        if (!tfsw_open_(&e, 0u, 1)) return;
        LNV_CHECK(tfsw_join_(parent_old, sizeof(parent_old), e.base, "parent"));
        LNV_CHECK(tfsw_join_(parent_new, sizeof(parent_new), e.base, "PARENT"));
        LNV_CHECK(tfsw_join_(sub, sizeof(sub), parent_old, "root"));
        LNV_CHECK(tfsw_mkdir_(parent_old));
        LNV_CHECK(tfsw_mkdir_(sub));
        (void)snprintf(e.r[0].root, sizeof(e.r[0].root), "%s", sub);
        LNV_CHECK(tfsw_start_(&e, 0));
        LNV_CHECK(tfsw_flush_(&e, 0));
        tfsw_clear_(&e.r[0]);

        LNV_CHECK(tfsw_rename_(parent_old, parent_new));
        LNV_CHECK(tfsw_join_(probe, sizeof(probe), parent_new, "root/after.txt") && tfsw_write_(probe, "1"));
        LNV_CHECK(tfsw_wait_for_(&e, 0, "G"));
        if (lnv_test_current_failed() && e.r[0].log != NULL) printf("%s", e.r[0].log);
        tfsw_close_(&e);
    }

    /* 2. Subdirectory case-only rename right after modifying a file inside it -> no ghost old path. */
    {
        TfswEnv_ e;
        int i;
        if (!tfsw_open_(&e, 20u, 1)) return;
        for (i = 0; i < 5; ++i) {
            char dir_l[32], file_l[48];
            (void)snprintf(dir_l, sizeof(dir_l), "dir%d", i);
            (void)snprintf(file_l, sizeof(file_l), "dir%d/a.txt", i);
            LNV_CHECK(tfsw_do_(&e, &e.r[0], "mk", dir_l, ""));
            LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", file_l, ""));
        }
        LNV_CHECK(tfsw_start_(&e, 0));
        LNV_CHECK(tfsw_flush_(&e, 0));

        for (i = 0; i < 5; ++i) {
            char dir_l[32], dir_u[32], file_l[48];
            (void)snprintf(dir_l, sizeof(dir_l), "dir%d", i);
            (void)snprintf(dir_u, sizeof(dir_u), "DIR%d", i);
            (void)snprintf(file_l, sizeof(file_l), "dir%d/a.txt", i);
            LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", file_l, ""));
            LNV_CHECK(tfsw_do_(&e, &e.r[0], "mv", dir_l, dir_u));
        }
        LNV_CHECK(tfsw_sync_(&e, 0));
        LNV_CHECK(tfsw_alive_(&e, 0));
        if (lnv_test_current_failed() && e.r[0].log != NULL) printf("%s", e.r[0].log);
        tfsw_close_(&e);
    }
}
#endif

#if defined(LNV_PLATFORM_LINUX)
static int tfsw_open_handles_(void)
{
    int fd, n = 0;
    for (fd = 0; fd < 1024; ++fd) n += fcntl(fd, F_GETFD) >= 0 ? 1 : 0;
    return n;
}

/* The worker closes them, so it may take a moment. */
/* Handles of inotify instances. */
static int tfsw_open_instances_(void)
{
    char link[32], what[64];
    int fd, n = 0;
    for (fd = 0; fd < 1024; ++fd) {
        ssize_t len;
        (void)snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
        len = readlink(link, what, sizeof(what) - 1u);
        if (len <= 0) continue;
        what[len] = '\0';
        n += strstr(what, "inotify") != NULL ? 1 : 0;
    }
    return n;
}

static bool tfsw_handles_are_(int wanted)
{
    int64_t end = lnv_time_now_ns() + 10 * LNV_NS_PER_SEC;
    while (tfsw_open_handles_() != wanted) {
        if (lnv_time_now_ns() >= end) return false;
        lnv_sleep_ns(LNV_NS_PER_MS);
    }
    return true;
}

/* The number of directories that can be watched is limited (fs.inotify.max_user_watches). */
static void test_linux_watch_quota(void)
{
    TfswEnv_ e;
    LnvFsWatchId id = 0u;
    int handles;
    if (!tfsw_open_(&e, 0u, 1)) return;
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "mk", "a", ""));
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "mk", "b", ""));
    /* Not enough for what is there: add() says so and leaves nothing behind. */
    lnv_atomic_store_u32(&e.w->test.watch_quota, 2u + 1u, LNV_ORDER_RELAXED);
    LNV_CHECK_EQ_INT(lnv_fs_watch_add(e.w, e.r[0].root, LNV_FS_WATCH_RECURSIVE, &id), LNV_ERR_LIMIT_EXCEEDED);
    handles = tfsw_open_handles_();
    LNV_CHECK_EQ_INT(lnv_fs_watch_add(e.w, e.r[0].root, LNV_FS_WATCH_RECURSIVE, &id), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_INT(tfsw_open_handles_(), handles);
    /* Used up later: OVERFLOW, and what is watched already goes on. */
    lnv_atomic_store_u32(&e.w->test.watch_quota, 3u + 1u, LNV_ORDER_RELAXED);
    LNV_CHECK(tfsw_start_(&e, 0));
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "mk", "c", ""));
    LNV_CHECK(tfsw_wait_for_(&e, 0, "O"));
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "a/x", ""));
    LNV_CHECK(tfsw_sync_(&e, 0));
    /* Watching anew brings everything back when the limit allows it. */
    lnv_atomic_store_u32(&e.w->test.watch_quota, 0u, LNV_ORDER_RELAXED);
    lnv_fs_watch_remove(e.w, e.r[0].id);
    LNV_CHECK(tfsw_start_(&e, 0));
    LNV_CHECK(tfsw_alive_(&e, 0));
    tfsw_close_(&e);
}

/* Events were lost and the folder is being watched anew. The application reads it as soon as it hears of that, before
 * the directories in it are watched again: it is told once more when they are. */
static void test_linux_changes_while_rebuilding(void)
{
    TfswEnv_ e;
    int i;
    if (!tfsw_open_(&e, 0u, 1)) return;
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "mk", "d", ""));
    LNV_CHECK(tfsw_start_(&e, 0));
    LNV_CHECK(tfsw_flush_(&e, 0));
    LNV_CHECK(tfsw_hold_(&e));
    for (i = 0; i < 12000; ++i) (void)tfsw_do_(&e, &e.r[0], i % 2 == 0 ? "w" : "rm", "f", "");
    tfsw_list_stop_(&e, 0u);
    tfsw_release_(&e);
    LNV_CHECK(tfsw_list_stopped_(&e));
    LNV_CHECK(tfsw_wait_for_(&e, 0, "O"));               /* the application reads the folder ... */
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "d/late", "")); /* ... and this is not watched again yet */
    /* The watches of the old instance count until it is closed, and there might not be enough for both. */
    LNV_CHECK_EQ_INT(tfsw_open_instances_(), 1);
    tfsw_list_go_(&e);
    LNV_CHECK(tfsw_sync_(&e, 0));
    LNV_CHECK(tfsw_alive_(&e, 0));
    LNV_CHECK(lnv_atomic_load_u32(&e.list_late, LNV_ORDER_ACQUIRE) == 0u);
    tfsw_close_(&e);
}

/* remove() gives the watches and the instance back to the system. */
/* Does the kernel, and the file system of the test folder, know how to exchange two names? */
static bool tfsw_can_swap_(void)
{
    char base[TFSW_PATH_ / 4], a[TFSW_PATH_], b[TFSW_PATH_];
    bool ok;
    if (!tfsw_temp_dir_(base, sizeof(base))) return false;
    ok = tfsw_join_(a, sizeof(a), base, "a") && tfsw_join_(b, sizeof(b), base, "b") && tfsw_mkdir_(a) &&
         tfsw_mkdir_(b) && tfsw_swap_(a, b);
    if (!ok) printf("  not tested: two names cannot be exchanged here (%s)\n", strerror(errno));
    (void)tfsw_remove_(base);
    return ok;
}

/* Two names change places: the events look like a rename there and back. */
static void test_linux_exchange(void)
{
    static const char *const scripts[] = {
        "mk a; w a/1; mk b; w b/2; start; hold; swap a b; sync; w a/n; w b/m; sync",
        "mk a; w a/1; mk a/s; mk b; w b/2; start; hold; swap a/s b; sync; w a/s/n; w b/m; sync",
        "w a; w b; start; hold; swap a b; sync; w a; sync; w b; sync",
        "w a; mk b; w b/2; start; hold; swap a b; sync; w a/n; sync",
        "w a; mk b; w b/2; start; hold; swap b a; sync; w a/n; sync",
        /* The new version was made next to the old one, which is not needed any more. */
        "mk a; w a/1; mk b; w b/2; start; hold; swap a b; rm b; sync; w a/n; sync",
        "mk a; w a/1; mk b; w b/2; start; hold; swap a b; mv b c; sync; w a/n; w c/m; sync",
        "mk a; w a/1; mk b; w b/2; start; hold; swap a b; mv b out:b; sync; w a/n; sync",
        "w a; w b; start; hold; swap a b; mv b c; sync",
        "w a; w b; start; hold; swap a b; rm b; sync",
        "mk a; w a/1; mk b; w b/2; start; hold; swap a b; swap a b; sync; w a/n; w b/m; sync",
        /* Really there and back. */
        "mk a; w a/1; w f; start; hold; mv a b; mv b a; mv f g; mv g f; sync; w a/n; sync",
        /* KI-390 #1: RENAME_EXCHANGE with a path outside the root first (IN_MOVED_TO then unpaired IN_MOVED_FROM). */
        "mk out:b; w out:b/2; mk a; w a/1; start; hold; swap out:b a; sync; w a/n; sync",
        "mk out:b; w out:b/2; mk a; w a/1; start; swap out:b a; sync; w a/n; sync",
        "w out:b; w a; start; hold; swap out:b a; sync; w a; sync",
        "mk out:b; w out:b/2; w a; start; hold; swap out:b a; sync; w a/n; sync",
        "w out:b; mk a; w a/1; start; hold; swap out:b a; sync; w a; sync",
        /* KI-390 #2: an unrelated rename in the same root interleaved with an exchange. */
        "mk a; w a/1; mk b; w b/2; w c; start; hold; swap a b; mv c d; sync; w a/n; w b/m; sync",
    };
    static const char *const listing = "start; stop; mk a; stopped; mk b; w a/1; w b/2; swap a b; go; sync; w a/n; w b/m; sync";
    int types;
    if (!tfsw_can_swap_()) return;
    TFSW_SCRIPTS_(scripts, LNV_FS_WATCH_RECURSIVE);
    tfsw_script_(listing, LNV_FS_WATCH_RECURSIVE, 0u, TFSW_FREE_);
    tfsw_script_(listing, LNV_FS_WATCH_RECURSIVE, 0u, TFSW_LATE_);
    tfsw_script_(listing, LNV_FS_WATCH_RECURSIVE, 0u, TFSW_LATER_);
    for (types = 0; types < 4; ++types) { /* not recursive */
        TfswEnv_ e;
        char step[] = "swap a b";
        if (!tfsw_open_(&e, 0u, 1)) return;
        e.r[0].flags = 0u;
        LNV_CHECK(tfsw_do_(&e, &e.r[0], (types & 1) != 0 ? "mk" : "w", "a", ""));
        LNV_CHECK(tfsw_do_(&e, &e.r[0], (types & 2) != 0 ? "mk" : "w", "b", ""));
        LNV_CHECK(tfsw_start_(&e, 0));
        LNV_CHECK(tfsw_step_(&e, step, false, 0u) == NULL);
        LNV_CHECK(tfsw_sync_(&e, 0));
        tfsw_close_(&e);
    }
}

/* Directories that cannot be opened, and can later. */
static void test_linux_permissions(void)
{
    static const char *const scripts[] = {
        /* `a` can be listed, but nothing in it can be opened. */
        "mk a; mk a/b; w a/b/f; chmod a 644; start; chmod a 755; w a/b/g; sync",
        "mk a; mk a/b; mk a/b/c; w a/b/c/f; chmod a 644; start; sync; chmod a 755; sync; w a/b/c/g; sync",
        "mk a; w a/f; chmod . 644; start; chmod . 755; w a/g; sync",
        "mk out:a; mk out:a/b; w out:a/b/f; chmod out:a 644; start; mv out:a a; has a; chmod a 755; w a/b/g; sync",
        /* One without permission takes the name of a directory that leaves before the one above it is listed. */
        "mk out:p; mk out:p/d; w out:p/d/x; mk q; start; stop; mv out:p p; stopped; mv p/d q/y; mk p/d; chmod p/d 000; go; sync; chmod p/d 755; sync",
    };
    size_t i;
    if (geteuid() == 0) {
        printf("  not tested: permissions mean nothing to root\n");
        return;
    }
    for (i = 0u; i < sizeof(scripts) / sizeof(scripts[0]) && !lnv_test_current_failed(); ++i) {
        tfsw_script_(scripts[i], LNV_FS_WATCH_RECURSIVE, 0u, TFSW_FREE_);
        tfsw_script_(scripts[i], LNV_FS_WATCH_RECURSIVE, 20u, TFSW_FREE_);
        tfsw_script_(scripts[i], LNV_FS_WATCH_RECURSIVE, 0u, TFSW_LATE_);
    }
}

/* A directory that is there but gives an error (a FUSE mount without its server) is left out, like one without
 * permission. Building everything again would not help. */
static void test_linux_broken_directory(void)
{
    static const uint32_t errors[] = {EIO, ENOTCONN};
    size_t i;
    for (i = 0u; i < 2u; ++i) {
        TfswEnv_ e;
        int64_t end;
        char broken[TFSW_PATH_];
        if (!tfsw_open_(&e, 0u, 1)) return;
        LNV_CHECK(tfsw_do_(&e, &e.r[0], "mk", "a", ""));
        LNV_CHECK(tfsw_start_(&e, 0));
        LNV_CHECK(tfsw_flush_(&e, 0));
        lnv_atomic_store_u32(&e.w->test.watch_errno, errors[i], LNV_ORDER_RELAXED);
        LNV_CHECK(tfsw_do_(&e, &e.r[0], "mk", "broken", ""));
        LNV_CHECK(tfsw_wait_for_(&e, 0, "C broken/"));
        end = lnv_time_now_ns() + 10 * LNV_NS_PER_SEC;
        while (lnv_atomic_load_u32(&e.w->test.watch_errno, LNV_ORDER_RELAXED) != 0u && lnv_time_now_ns() < end) {
            lnv_sleep_ns(LNV_NS_PER_MS);
        }
        LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "a/x", ""));
        LNV_CHECK(tfsw_sync_(&e, 0));
        LNV_CHECK_EQ_INT(e.r[0].app.overflows, 0);
        /* It is tried again when its permissions change. */
        LNV_CHECK(tfsw_join_(broken, sizeof(broken), e.r[0].root, "broken") && chmod(broken, 0700) == 0);
        LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "broken/x", ""));
        LNV_CHECK(tfsw_sync_(&e, 0));
        LNV_CHECK(tfsw_alive_(&e, 0));
        LNV_CHECK_EQ_INT(e.r[0].app.overflows, 0);
        tfsw_close_(&e);
    }
}

/* Watching everything again fails for a while: the application is told at the beginning and at the end, and does not
 * read the folder over and over in between. */
static void test_linux_rebuilding_takes_long(void)
{
    TfswEnv_ e;
    int64_t end;
    int i;
    if (!tfsw_open_(&e, 0u, 1)) return;
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "mk", "a", ""));
    LNV_CHECK(tfsw_start_(&e, 0));
    LNV_CHECK(tfsw_flush_(&e, 0));
    LNV_CHECK(tfsw_hold_(&e));
    for (i = 0; i < 12000; ++i) (void)tfsw_do_(&e, &e.r[0], i % 2 == 0 ? "w" : "rm", "f", "");
    lnv_atomic_store_u32(&e.w->test.watch_quota, 1u, LNV_ORDER_RELAXED);
    tfsw_release_(&e);
    LNV_CHECK(tfsw_wait_for_(&e, 0, "O"));
    end = lnv_time_now_ns() + 800 * LNV_NS_PER_MS; /* it tries again after 250 ms */
    while (lnv_time_now_ns() < end) {
        (void)tfsw_pump_(&e, 256u);
        lnv_sleep_ns(LNV_NS_PER_MS);
    }
    LNV_CHECK_EQ_INT(e.r[0].app.overflows, 1);
    lnv_atomic_store_u32(&e.w->test.watch_quota, 0u, LNV_ORDER_RELAXED);
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "a/x", ""));
    LNV_CHECK(tfsw_sync_(&e, 0));
    LNV_CHECK_EQ_INT(e.r[0].app.overflows, 2);
    LNV_CHECK(tfsw_alive_(&e, 0));
    tfsw_close_(&e);
}

static void test_linux_handles_returned(void)
{
    TfswEnv_ e;
    int before, i;
    if (!tfsw_open_(&e, 0u, 2)) return;
    LNV_CHECK(tfsw_start_(&e, 0));
    before = tfsw_open_handles_();
    for (i = 0; i < 10; ++i) {
        LNV_CHECK(tfsw_start_(&e, 1));
        LNV_CHECK_EQ_INT(tfsw_open_handles_(), before + 1);
        lnv_fs_watch_remove(e.w, e.r[1].id);
        LNV_CHECK(tfsw_handles_are_(before));
    }
    /* A root that is gone does the same without remove(). */
    LNV_CHECK(tfsw_start_(&e, 1));
    LNV_CHECK(tfsw_remove_(e.r[1].root));
    LNV_CHECK(tfsw_wait_for_(&e, 1, "G"));
    LNV_CHECK(tfsw_handles_are_(before));
    LNV_CHECK(tfsw_alive_(&e, 0));
    tfsw_close_(&e);
}

/* KI-371 #1 and #2: renaming an ancestor emits ROOT_GONE; deleting the root while held open by an fd emits
 * ROOT_GONE immediately; sibling changes in the parent do not false-fire. */
static void test_linux_ancestor_and_open_root(void)
{
    TfswEnv_ e;
    char outer[TFSW_PATH_], outer2[TFSW_PATH_], inner[TFSW_PATH_], nested[TFSW_PATH_], sib[TFSW_PATH_], sib2[TFSW_PATH_];
    LnvFsWatchId id = 0u;
    int dir_fd;

    /* 1. Ancestor renamed/moved (and recreated at old path with new inode) -> ROOT_GONE; sibling rename does not fire. */
    if (!tfsw_open_(&e, 0u, 1)) return;
    LNV_REQUIRE(tfsw_join_(outer, sizeof(outer), e.r[0].out, "anc_outer") && tfsw_mkdir_(outer));
    LNV_REQUIRE(tfsw_join_(outer2, sizeof(outer2), e.r[0].out, "anc_outer_moved"));
    LNV_REQUIRE(tfsw_join_(inner, sizeof(inner), outer, "inner") && tfsw_mkdir_(inner));
    LNV_REQUIRE(tfsw_join_(nested, sizeof(nested), inner, "watched") && tfsw_mkdir_(nested));
    LNV_REQUIRE(tfsw_join_(sib, sizeof(sib), inner, "sibling") && tfsw_write_(sib, "x"));
    LNV_REQUIRE(tfsw_join_(sib2, sizeof(sib2), inner, "sibling2"));
    LNV_REQUIRE(lnv_fs_watch_add(e.w, nested, LNV_FS_WATCH_RECURSIVE, &id) == LNV_OK);
    e.r[0].id = id;
    /* Touching/removing a sibling in the immediate parent must NOT emit ROOT_GONE. */
    LNV_CHECK(tfsw_rename_(sib, sib2));
    LNV_CHECK(tfsw_remove_(sib2));
    {
        char fpath[TFSW_PATH_];
        LNV_REQUIRE(tfsw_join_(fpath, sizeof(fpath), nested, "alive") && tfsw_write_(fpath, "1"));
        LNV_CHECK(tfsw_wait_for_(&e, 0, "C alive"));
        LNV_CHECK_EQ_INT(e.r[0].app.gone, 0);
    }
    /* Renaming the grandparent triggers ROOT_GONE even if a new directory is recreated at the old path. */
    LNV_CHECK(tfsw_rename_(outer, outer2));
    LNV_CHECK(tfsw_mkdir_(outer) && tfsw_mkdir_(inner) && tfsw_mkdir_(nested));
    LNV_CHECK(tfsw_wait_for_(&e, 0, "G"));
    LNV_CHECK_EQ_INT(e.r[0].app.gone, 1);
    lnv_fs_watch_remove(e.w, id);
    tfsw_close_(&e);

    /* 2. Deleting the root while another fd keeps it open -> immediate ROOT_GONE before close(dir_fd). */
    if (!tfsw_open_(&e, 0u, 1)) return;
    LNV_CHECK(tfsw_start_(&e, 0));
    dir_fd = open(e.r[0].root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    LNV_REQUIRE(dir_fd >= 0);
    LNV_CHECK(rmdir(e.r[0].root) == 0);
    LNV_CHECK(tfsw_wait_for_(&e, 0, "G"));
    LNV_CHECK_EQ_INT(e.r[0].app.gone, 1);
    close(dir_fd);
    tfsw_close_(&e);
}

/* In a child process: mount and user namespaces of its own. Exits with 77 where that is not allowed. */
static void tfsw_lin_own_mounts_(const char *test)
{
    uid_t uid = geteuid();
    gid_t gid = getegid();
    char map[64];
    int fd;
    if (unshare(CLONE_NEWUSER | CLONE_NEWNS) != 0) {
        printf("  SKIP %s: unshare(CLONE_NEWUSER|CLONE_NEWNS) unavailable (%d: %s)\n", test, errno, strerror(errno));
        fflush(stdout);
        _exit(77);
    }
    fd = open("/proc/self/setgroups", O_WRONLY);
    if (fd >= 0) {
        ssize_t wr = write(fd, "deny", 4u);
        LNV_UNUSED(wr);
        close(fd);
    }
    fd = open("/proc/self/uid_map", O_WRONLY);
    if (fd < 0) _exit(77);
    snprintf(map, sizeof(map), "0 %u 1\n", (unsigned)uid);
    if (write(fd, map, strlen(map)) < 0) { close(fd); _exit(77); }
    close(fd);
    fd = open("/proc/self/gid_map", O_WRONLY);
    if (fd < 0) _exit(77);
    snprintf(map, sizeof(map), "0 %u 1\n", (unsigned)gid);
    if (write(fd, map, strlen(map)) < 0) { close(fd); _exit(77); }
    close(fd);
}

/* KI-371 #3: mounting a volume onto a subdirectory inside a watched root via an unprivileged user+mount namespace
 * triggers /proc/self/mountinfo POLLPRI and reports the mounted volume's contents and subsequent changes. */
static void test_linux_mount_inside_root(void)
{
    pid_t pid;
    int status = 0;
    fflush(stdout);
    pid = fork();
    if (pid < 0) {
        printf("  SKIP platform.fswatch.linux_mount_inside_root: fork failed (%d)\n", errno);
        return;
    }
    if (pid == 0) {
        TfswEnv_ e;
        char mnt[TFSW_PATH_], f1[TFSW_PATH_], f2[TFSW_PATH_];

        tfsw_lin_own_mounts_("platform.fswatch.linux_mount_inside_root");
        if (!tfsw_open_(&e, 0u, 1)) _exit(2);
        if (!tfsw_do_(&e, &e.r[0], "mk", "mnt", "") ||
            !tfsw_do_(&e, &e.r[0], "w", "mnt/under", "old") ||
            !tfsw_start_(&e, 0) ||
            !tfsw_join_(mnt, sizeof(mnt), e.r[0].root, "mnt")) {
            tfsw_close_(&e);
            _exit(3);
        }
        if (mount("tmpfs", mnt, "tmpfs", 0u, "size=1m") != 0) {
            printf("  SKIP platform.fswatch.linux_mount_inside_root: mount(tmpfs) unavailable (%d: %s)\n",
                   errno, strerror(errno));
            fflush(stdout);
            tfsw_close_(&e);
            _exit(77);
        }
        if (!tfsw_join_(f1, sizeof(f1), mnt, "in_vol") || !tfsw_write_(f1, "hello") ||
            !tfsw_wait_for_(&e, 0, "C mnt/in_vol")) {
            (void)umount2(mnt, MNT_DETACH);
            tfsw_close_(&e);
            _exit(4);
        }
        if (!tfsw_join_(f2, sizeof(f2), mnt, "later") || !tfsw_write_(f2, "world") ||
            !tfsw_wait_for_(&e, 0, "C mnt/later")) {
            (void)umount2(mnt, MNT_DETACH);
            tfsw_close_(&e);
            _exit(5);
        }
        (void)umount2(mnt, MNT_DETACH);
        if (!tfsw_wait_for_(&e, 0, "C mnt/under")) {
            tfsw_close_(&e);
            _exit(6);
        }
        tfsw_close_(&e);
        _exit(0);
    }
    LNV_REQUIRE(waitpid(pid, &status, 0) == pid);
    LNV_REQUIRE(WIFEXITED(status));
    if (WEXITSTATUS(status) == 77) return;
    LNV_CHECK_EQ_INT(WEXITSTATUS(status), 0);
}

/* A volume mounted onto a directory above the watched one covers it: what the path names now is not what is watched. */
static void test_linux_mount_above_root(void)
{
    pid_t pid;
    int status = 0;
    fflush(stdout);
    pid = fork();
    if (pid < 0) {
        printf("  SKIP platform.fswatch.linux_mount_above_root: fork failed (%d)\n", errno);
        return;
    }
    if (pid == 0) {
        TfswEnv_ e;
        char above[TFSW_PATH_], inner[TFSW_PATH_], watched[TFSW_PATH_], f[TFSW_PATH_];
        LnvFsWatchId id = 0u;
        int rc = 0;

        tfsw_lin_own_mounts_("platform.fswatch.linux_mount_above_root");
        if (!tfsw_open_(&e, 0u, 1)) _exit(2);
        if (!tfsw_join_(above, sizeof(above), e.r[0].out, "above") || !tfsw_mkdir_(above) ||
            !tfsw_join_(inner, sizeof(inner), above, "inner") || !tfsw_mkdir_(inner) ||
            !tfsw_join_(watched, sizeof(watched), inner, "watched") || !tfsw_mkdir_(watched) ||
            !tfsw_join_(f, sizeof(f), watched, "alive") ||
            lnv_fs_watch_add(e.w, watched, LNV_FS_WATCH_RECURSIVE, &id) != LNV_OK) {
            tfsw_close_(&e);
            _exit(3);
        }
        e.r[0].id = id;
        if (!tfsw_write_(f, "1") || !tfsw_wait_for_(&e, 0, "C alive") || e.r[0].app.gone != 0) {
            tfsw_close_(&e);
            _exit(4);
        }
        if (mount("tmpfs", above, "tmpfs", 0u, "size=1m") != 0) {
            printf("  SKIP platform.fswatch.linux_mount_above_root: mount(tmpfs) unavailable (%d: %s)\n", errno, strerror(errno));
            fflush(stdout);
            tfsw_close_(&e);
            _exit(77);
        }
        if (!tfsw_wait_for_(&e, 0, "G")) rc = 5;
        (void)umount2(above, MNT_DETACH);
        tfsw_close_(&e);
        _exit(rc);
    }
    LNV_REQUIRE(waitpid(pid, &status, 0) == pid);
    LNV_REQUIRE(WIFEXITED(status));
    if (WEXITSTATUS(status) == 77) return;
    LNV_CHECK_EQ_INT(WEXITSTATUS(status), 0);
}

/* KI-2404 #1: mountinfo lstat runs outside w->mu so a slow mount never blocks lnv_fs_watch_poll(). */
typedef struct TfswLinSlowMount_ {
    LnvAtomicU32 entered;
    LnvAtomicU32 release;
    LnvAtomicU32 calls;
} TfswLinSlowMount_;

static void tfsw_lin_slow_mount_cb_(const char *path, void *user)
{
    TfswLinSlowMount_ *sm = (TfswLinSlowMount_ *)user;
    int64_t end = lnv_time_now_ns() + 600ll * LNV_NS_PER_MS;
    LNV_UNUSED(path);
    if (lnv_atomic_fetch_add_u32(&sm->calls, 1u, LNV_ORDER_RELAXED) > 0u) return;
    lnv_atomic_store_u32(&sm->entered, 1u, LNV_ORDER_RELEASE);
    while (lnv_atomic_load_u32(&sm->release, LNV_ORDER_ACQUIRE) == 0u && lnv_time_now_ns() < end) {
        lnv_sleep_ns(2ll * LNV_NS_PER_MS);
    }
}

static void test_linux_mount_check_does_not_block_poll(void)
{
    TfswEnv_ e;
    TfswLinSlowMount_ sm;
    LnvFsWatchEvent evs[8];
    uint32_t cnt = 0u;
    int64_t wait_end, t0, t1;
    memset(&sm, 0, sizeof(sm));
    if (!tfsw_open_(&e, 0u, 1)) return;
    e.w->test.on_mount_stat = tfsw_lin_slow_mount_cb_;
    e.w->test.on_mount_stat_user = &sm;
    LNV_REQUIRE(tfsw_start_(&e, 0));
    LNV_CHECK(tfsw_alive_(&e, 0));

    lnv_fsw_lin_trigger_mountinfo_for_test_(e.w);
    wait_end = lnv_time_now_ns() + 2000ll * LNV_NS_PER_MS;
    while (lnv_atomic_load_u32(&sm.entered, LNV_ORDER_ACQUIRE) == 0u && lnv_time_now_ns() < wait_end) {
        lnv_sleep_ns(2ll * LNV_NS_PER_MS);
    }
    LNV_REQUIRE(lnv_atomic_load_u32(&sm.entered, LNV_ORDER_ACQUIRE) != 0u);

    /* While the worker is blocked inside the slow mountinfo stat, poll() must return immediately. */
    t0 = lnv_time_now_ns();
    LNV_CHECK_OK(lnv_fs_watch_poll(e.w, evs, 8u, &cnt, NULL));
    t1 = lnv_time_now_ns();
    lnv_atomic_store_u32(&sm.release, 1u, LNV_ORDER_RELEASE);

    LNV_CHECK((t1 - t0) < 150ll * LNV_NS_PER_MS);
    LNV_CHECK(tfsw_alive_(&e, 0));
    tfsw_close_(&e);
}

/* KI-2404 #2: measure worker CPU under 5,000 creates+deletes/sec for 5 s in the immediate parent dir. */
static void test_linux_parent_churn_cpu(void)
{
    TfswEnv_ e;
    char parent_dir[TFSW_PATH_], watched[TFSW_PATH_];
    LnvFsWatchId id = 0u;
    struct timespec cpu0, cpu1;
    uint64_t wakes0, wakes1;
    pid_t pid;
    int status = 0;

    if (!tfsw_open_(&e, 0u, 1)) return;
    if (!tfsw_join_(parent_dir, sizeof(parent_dir), e.r[0].out, "x") || !tfsw_mkdir_(parent_dir) ||
        !tfsw_join_(watched, sizeof(watched), parent_dir, "y") || !tfsw_mkdir_(watched)) {
        tfsw_close_(&e);
        LNV_CHECK(false);
        return;
    }
    LNV_REQUIRE(lnv_fs_watch_add(e.w, watched, LNV_FS_WATCH_RECURSIVE, &id) == LNV_OK);
    e.r[0].id = id;
    LNV_CHECK(tfsw_sync_(&e, 0));

    wakes0 = lnv_fsw_worker_wake_count_for_test_(e.w);
    (void)clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &cpu0);

    /* Run the file churn in a child process so CLOCK_PROCESS_CPUTIME_ID measures only the watcher worker. */
    fflush(stdout);
    pid = fork();
    if (pid < 0) {
        printf("  SKIP platform.fswatch.linux_parent_churn_cpu: fork failed (%d)\n", errno);
        tfsw_close_(&e);
        return;
    }
    if (pid == 0) {
        int64_t start = lnv_time_now_ns();
        uint32_t i;
        for (i = 0u; i < 25000u; ++i) {
            char fp[TFSW_PATH_ + 32u];
            int fd;
            (void)snprintf(fp, sizeof(fp), "%s/c_%u", parent_dir, (unsigned)(i & 63u));
            fd = open(fp, O_CREAT | O_WRONLY | O_TRUNC, 0600);
            if (fd >= 0) (void)close(fd);
            (void)unlink(fp);
            if ((i % 250u) == 249u) {
                int64_t target = start + ((int64_t)(i + 1u) * LNV_NS_PER_SEC) / 5000ll;
                int64_t now = lnv_time_now_ns();
                if (target > now) lnv_sleep_ns(target - now);
            }
        }
        _exit(0);
    }
    LNV_REQUIRE(waitpid(pid, &status, 0) == pid);
    LNV_REQUIRE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    LNV_CHECK(tfsw_sync_(&e, 0));
    (void)clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &cpu1);
    wakes1 = lnv_fsw_worker_wake_count_for_test_(e.w);
    {
        double cpu_ms = (double)(cpu1.tv_sec - cpu0.tv_sec) * 1000.0 +
                        (double)(cpu1.tv_nsec - cpu0.tv_nsec) / 1e6;
        printf("  [KI-2404 parent churn 5000/s x 5s] worker_cpu=%.2f ms, wakes=%llu\n",
               cpu_ms, (unsigned long long)(wakes1 - wakes0));
    }
    LNV_CHECK_EQ_INT(e.r[0].app.gone, 0);
    tfsw_close_(&e);
}

/* Deeper than any recursion with a fixed limit, and up to the longest path. */
static void test_linux_deep_directories(void)
{
    TfswEnv_ e;
    char p[TFSW_PATH_], rel[FSW_PATH_];
    size_t len;
    int i;
    if (!tfsw_open_(&e, 0u, 1)) return;
    rel[0] = '\0';
    for (i = 0; i < 100; ++i) {
        len = strlen(rel);
        (void)snprintf(rel + len, sizeof(rel) - len, "%sd", i > 0 ? "/" : "");
        LNV_CHECK(tfsw_join_(p, sizeof(p), e.r[0].root, rel) && tfsw_mkdir_(p));
    }
    LNV_CHECK(tfsw_start_(&e, 0));
    LNV_CHECK(tfsw_alive_(&e, 0));
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "mv", "d", "out:x"));
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "mv", "out:x", "e"));
    LNV_CHECK(tfsw_sync_(&e, 0));
    LNV_CHECK(tfsw_alive_(&e, 0));
    tfsw_close_(&e);
}

/* Creates `levels` nested subdirectories below `base_fd` using `seg` as each component name.
 * Returns an open fd for the deepest directory (and optionally its parent in `*out_parent_fd`). */
static int tfsw_lin_mkchain_(int base_fd, const char *first_name, const char *seg, int levels, int *out_parent_fd)
{
    int cur = dup(base_fd), prev = -1, i;
    if (out_parent_fd != NULL) *out_parent_fd = -1;
    if (cur < 0) return -1;
    for (i = 0; i < levels; ++i) {
        const char *name = (i == 0 && first_name != NULL) ? first_name : seg;
        int next;
        if (mkdirat(cur, name, 0755) != 0) {
            close(cur);
            if (prev >= 0) close(prev);
            return -1;
        }
        next = openat(cur, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
        if (next < 0) {
            close(cur);
            if (prev >= 0) close(prev);
            return -1;
        }
        if (prev >= 0) close(prev);
        prev = cur;
        cur = next;
    }
    if (out_parent_fd != NULL) *out_parent_fd = prev;
    else if (prev >= 0) close(prev);
    return cur;
}

/* Deleting a watched directory whose relative path grew past 4096 bytes after a subtree move must
 * still drop its node and inotify wd and emit OVERFLOW (KI-1294). */
static void test_linux_deep_move_delete_unwatches(void)
{
    TfswEnv_ e;
    char seg_a[201], seg_b[201];
    int root_fd = -1, leaf_fd = -1, leaf_parent_fd = -1, dest_fd = -1;
    uint32_t watched_before, watched_after;
    int64_t end;
    if (!tfsw_open_(&e, 0u, 1)) return;
    memset(seg_a, 'a', 200u);
    seg_a[200] = '\0';
    memset(seg_b, 'b', 200u);
    seg_b[200] = '\0';

    root_fd = open(e.r[0].root, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    LNV_CHECK(root_fd >= 0);
    if (root_fd >= 0) {
        /* Subtree "a/.../leaf" (~2500 B relative path) and "b/.../dest" (~2000 B relative path). */
        leaf_fd = tfsw_lin_mkchain_(root_fd, "a", seg_a, 13, &leaf_parent_fd);
        dest_fd = tfsw_lin_mkchain_(root_fd, "b", seg_b, 11, NULL);
        LNV_CHECK(leaf_fd >= 0 && leaf_parent_fd >= 0 && dest_fd >= 0);
    }
    if (root_fd >= 0 && leaf_fd >= 0 && leaf_parent_fd >= 0 && dest_fd >= 0) {
        LNV_CHECK_OK(lnv_fs_watch_add(e.w, e.r[0].root, LNV_FS_WATCH_RECURSIVE, &e.r[0].id));
        LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "s1", ""));
        LNV_CHECK(tfsw_wait_for_(&e, 0, "C s1"));
        /* While the application still lists the folder, a move is reported as a removal and a new directory. */
        LNV_CHECK(tfsw_settle_(&e));
        watched_before = lnv_fsw_lin_watched_count_for_test_(e.w, e.r[0].id);
        LNV_CHECK_EQ_U64(watched_before, 25u); /* root + 13 in a + 11 in b */

        /* Move a into b/.../dest/a so leaf's relative path exceeds LNV_FSW_MAX_PATH_BYTES_ (4096 B). */
        LNV_CHECK_EQ_INT(renameat(root_fd, "a", dest_fd, "a"), 0);
        LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "s2", ""));
        LNV_CHECK(tfsw_wait_for_(&e, 0, "C s2"));
        tfsw_clear_(&e.r[0]);

        /* Delete leaf via its open parent dirfd; kernel delivers IN_DELETE_SELF + IN_IGNORED. */
        close(leaf_fd);
        leaf_fd = -1;
        LNV_CHECK_EQ_INT(unlinkat(leaf_parent_fd, seg_a, AT_REMOVEDIR), 0);
        LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "s3", ""));
        end = lnv_time_now_ns() + 10 * LNV_NS_PER_SEC;
        while (!tfsw_saw_(&e.r[0], "O") && !tfsw_saw_(&e.r[0], "C s3") && lnv_time_now_ns() < end) {
            if (tfsw_pump_(&e, 256u)) lnv_sleep_ns(LNV_NS_PER_MS);
        }

        watched_after = lnv_fsw_lin_watched_count_for_test_(e.w, e.r[0].id);
        LNV_CHECK(tfsw_saw_(&e.r[0], "O"));
        LNV_CHECK_EQ_U64(watched_after, watched_before - 1u);
        LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "s4", ""));
        LNV_CHECK(tfsw_wait_for_(&e, 0, "C s4"));
    }
    if (leaf_fd >= 0) close(leaf_fd);
    if (leaf_parent_fd >= 0) close(leaf_parent_fd);
    if (dest_fd >= 0) close(dest_fd);
    if (root_fd >= 0) close(root_fd);
    tfsw_close_(&e);
}
#endif

#if defined(_WIN32)
/* Both ways in which the system says that it lost events. The watcher goes on afterwards. */
static void test_win32_lost_events(void)
{
    static const uint32_t ways[] = {ERROR_NOTIFY_ENUM_DIR, UINT32_MAX /* success, but nothing in the buffer */};
    size_t i;
    for (i = 0u; i < 2u; ++i) {
        TfswEnv_ e;
        if (!tfsw_open_(&e, 0u, 1)) return;
        LNV_CHECK(tfsw_start_(&e, 0));
        LNV_CHECK(tfsw_flush_(&e, 0));
        tfsw_clear_(&e.r[0]);
        lnv_atomic_store_u32(&e.w->test.next_completion, ways[i], LNV_ORDER_RELAXED);
        LNV_CHECK(tfsw_do_(&e, &e.r[0], "mk", "d", ""));
        LNV_CHECK(tfsw_wait_for_(&e, 0, "O"));
        LNV_CHECK(tfsw_sync_(&e, 0));
        LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "d/x", ""));
        LNV_CHECK(tfsw_wait_for_(&e, 0, "C d/x") || tfsw_saw_(&e.r[0], "M d/x"));
        LNV_CHECK(tfsw_alive_(&e, 0));
        LNV_CHECK_EQ_INT(e.r[0].app.gone, 0);
        tfsw_close_(&e);
    }
}

/* PostQueuedCompletionStatus can fail for lack of memory: remove() and destroy() still come to an end. */
static void test_win32_post_fails(void)
{
    int with_root;
    for (with_root = 0; with_root < 3; ++with_root) {
        TfswEnv_ e;
        LnvAtomicU32 iocp_errors = {0u};
        if (!tfsw_open_(&e, 0u, 1)) return;
        e.w->test.iocp_errors = &iocp_errors;
        LNV_CHECK(tfsw_start_(&e, 0));
        LNV_CHECK(tfsw_flush_(&e, 0));
        lnv_atomic_store_u32(&e.w->test.fail_post, 5u, LNV_ORDER_RELEASE);
        if (with_root == 0) lnv_fs_watch_remove(e.w, e.r[0].id);
        if (with_root == 1) {
            LNV_CHECK(tfsw_remove_(e.r[0].root));
            LNV_CHECK(tfsw_wait_for_(&e, 0, "G"));
        }
        tfsw_close_(&e);
        LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&iocp_errors, LNV_ORDER_RELAXED), 0u);
    }
}

static void tfsw_destroy_(void *user)
{
    TfswEnv_ *e = (TfswEnv_ *)user;
    lnv_fs_watch_destroy(e->w);
    lnv_atomic_store_u32(&e->list_go, 1u, LNV_ORDER_RELEASE);
}

/* The same for destroy() when the worker is busy, and a read has ended that it does not know of yet. */
static void test_win32_post_fails_while_busy(void)
{
    static TfswEnv_ e; /* the worker may still use it if this fails */
    LnvThread *th = NULL;
    const int64_t end = lnv_time_now_ns() + 10 * LNV_NS_PER_SEC;
    if (!tfsw_open_(&e, 0u, 1)) return;
    LNV_CHECK(tfsw_start_(&e, 0));
    LNV_CHECK(tfsw_flush_(&e, 0));
    LNV_CHECK(tfsw_hold_(&e));
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "f", ""));
    lnv_sleep_ns(50 * LNV_NS_PER_MS);                    /* the read ends */
    lnv_atomic_store_u32(&e.w->test.fail_post, 5u, LNV_ORDER_RELEASE);
    LNV_CHECK_OK(lnv_thread_create(NULL, tfsw_destroy_, &e, "fsw-destroy", &th));
    lnv_sleep_ns(100 * LNV_NS_PER_MS);                   /* destroy() waits for the worker */
    tfsw_release_(&e);
    while (lnv_atomic_load_u32(&e.list_go, LNV_ORDER_ACQUIRE) == 0u) {
        if (lnv_time_now_ns() >= end) {
            lnv_test_fail(__FILE__, __LINE__, "destroy() does not come to an end");
            return;                                      /* leaves both threads and the folder behind */
        }
        lnv_sleep_ns(LNV_NS_PER_MS);
    }
    lnv_thread_join(th);
    e.w = NULL;
    tfsw_close_(&e);
}

/* Destroying while the worker is in wake_fn with no in-flight I/O and PostQueuedCompletionStatus failing
 * must never close st->iocp before the worker joins (KI-1285). */
static void test_win32_post_fails_in_wake(void)
{
    static TfswEnv_ e;
    LnvAtomicU32 iocp_errors = {0u};
    LnvThread *th = NULL;
    const int64_t end = lnv_time_now_ns() + 10 * LNV_NS_PER_SEC;
    if (!tfsw_open_(&e, 0u, 1)) return;
    e.w->test.iocp_errors = &iocp_errors;
    LNV_CHECK(tfsw_start_(&e, 0));
    LNV_CHECK(tfsw_flush_(&e, 0));
    while (!tfsw_pump_(&e, 256u)) lnv_sleep_ns(LNV_NS_PER_MS);
    /* Deleting the root ends in-flight I/O and triggers wake_fn right before GetQueuedCompletionStatus. */
    lnv_atomic_store_u32(&e.hold, 1u, LNV_ORDER_RELEASE);
    LNV_CHECK(tfsw_remove_(e.r[0].root));
    while (lnv_atomic_load_u32(&e.held, LNV_ORDER_ACQUIRE) == 0u) {
        if (lnv_time_now_ns() >= end) {
            lnv_test_fail(__FILE__, __LINE__, "worker never entered wake_fn");
            tfsw_release_(&e);
            tfsw_close_(&e);
            return;
        }
        lnv_sleep_ns(LNV_NS_PER_MS / 2);
    }
    lnv_atomic_store_u32(&e.w->test.fail_post, 5u, LNV_ORDER_RELEASE);
    LNV_CHECK_OK(lnv_thread_create(NULL, tfsw_destroy_, &e, "fsw-destroy", &th));
    while (lnv_atomic_load_u32(&e.w->test.fail_post, LNV_ORDER_ACQUIRE) > 0u && lnv_time_now_ns() < end) {
        lnv_sleep_ns(LNV_NS_PER_MS);
    }
    lnv_sleep_ns(20 * LNV_NS_PER_MS);
    tfsw_release_(&e);
    while (lnv_atomic_load_u32(&e.list_go, LNV_ORDER_ACQUIRE) == 0u) {
        if (lnv_time_now_ns() >= end) {
            lnv_test_fail(__FILE__, __LINE__, "destroy() does not come to an end");
            return;
        }
        lnv_sleep_ns(LNV_NS_PER_MS);
    }
    lnv_thread_join(th);
    LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&iocp_errors, LNV_ORDER_RELAXED), 0u);
    e.w = NULL;
    tfsw_close_(&e);
}

typedef struct TfswRecords_ {
    union {
        uint8_t bytes[2048];
        LARGE_INTEGER align;
    } u;
    size_t used, last;
} TfswRecords_;

static void tfsw_record_(TfswRecords_ *t, DWORD action, const WCHAR *name)
{
    FILE_NOTIFY_INFORMATION *info;
    const size_t bytes = wcslen(name) * sizeof(WCHAR);
    const size_t at = (t->used + 7u) & ~(size_t)7u;
    if (t->used > 0u) ((FILE_NOTIFY_INFORMATION *)(void *)(t->u.bytes + t->last))->NextEntryOffset = (DWORD)(at - t->last);
    info = (FILE_NOTIFY_INFORMATION *)(void *)(t->u.bytes + at);
    info->NextEntryOffset = 0u;
    info->Action = action;
    info->FileNameLength = (DWORD)bytes;
    memcpy(info->FileName, name, bytes);
    t->last = at;
    t->used = at + offsetof(FILE_NOTIFY_INFORMATION, FileName) + bytes;
}

/* What the system may write into the buffer. */
static void test_win32_records(void)
{
    static const WCHAR lone[] = {L'x', (WCHAR)0xD800, L'y', 0};
    TfswEnv_ e;
    TfswRecords_ t;
    if (!tfsw_open_(&e, 0u, 1)) return;
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "new", ""));
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "new2", ""));
    LNV_CHECK(tfsw_start_(&e, 0));
    LNV_CHECK(tfsw_flush_(&e, 0));

    /* A rename whose halves end up in two buffers. */
    memset(&t, 0, sizeof(t));
    tfsw_record_(&t, FILE_ACTION_RENAMED_OLD_NAME, L"s\\old");
    lnv_fsw_win_parse_for_test_(e.w, e.r[0].id, t.u.bytes, t.used, false);
    memset(&t, 0, sizeof(t));
    tfsw_record_(&t, FILE_ACTION_RENAMED_NEW_NAME, L"new");
    lnv_fsw_win_parse_for_test_(e.w, e.r[0].id, t.u.bytes, t.used, false);
    LNV_CHECK(tfsw_wait_for_(&e, 0, "C new"));
    LNV_CHECK(tfsw_saw_all_(&e.r[0], "D s/old, C new"));

    /* Another record between the two, two old names, and a whole rename. */
    memset(&t, 0, sizeof(t));
    tfsw_record_(&t, FILE_ACTION_RENAMED_OLD_NAME, L"o1");
    tfsw_record_(&t, FILE_ACTION_REMOVED, L"r1");
    tfsw_record_(&t, FILE_ACTION_RENAMED_OLD_NAME, L"o2");
    tfsw_record_(&t, FILE_ACTION_RENAMED_OLD_NAME, L"o3");
    tfsw_record_(&t, FILE_ACTION_RENAMED_NEW_NAME, L"new2");
    lnv_fsw_win_parse_for_test_(e.w, e.r[0].id, t.u.bytes, t.used, false);
    LNV_CHECK(tfsw_wait_for_(&e, 0, "R o3 new2"));
    LNV_CHECK(tfsw_saw_all_(&e.r[0], "D o1, D r1, D o2"));

    /* A name that is not valid UTF-16 is skipped, also as one half of a rename. */
    memset(&t, 0, sizeof(t));
    tfsw_record_(&t, FILE_ACTION_ADDED, lone);
    tfsw_record_(&t, FILE_ACTION_RENAMED_OLD_NAME, L"o4");
    tfsw_record_(&t, FILE_ACTION_RENAMED_NEW_NAME, lone);
    tfsw_record_(&t, FILE_ACTION_RENAMED_OLD_NAME, lone);
    tfsw_record_(&t, FILE_ACTION_RENAMED_NEW_NAME, L"new");
    tfsw_clear_(&e.r[0]);
    lnv_fsw_win_parse_for_test_(e.w, e.r[0].id, t.u.bytes, t.used, false);
    LNV_CHECK(tfsw_wait_for_(&e, 0, "C new"));
    LNV_CHECK(tfsw_saw_all_(&e.r[0], "D o4, C new"));
    memset(&t, 0, sizeof(t));
    tfsw_record_(&t, FILE_ACTION_ADDED, lone);
    lnv_fsw_win_parse_for_test_(e.w, e.r[0].id, t.u.bytes, t.used, false);
    LNV_CHECK(tfsw_flush_(&e, 0));
    LNV_CHECK_EQ_INT(e.r[0].app.overflows, 0);
    LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&e.warnings, LNV_ORDER_RELAXED), 1u); /* only the first time */

    /* Records that point outside the buffer: everything before them counts, the rest is lost. */
    memset(&t, 0, sizeof(t));
    tfsw_record_(&t, FILE_ACTION_REMOVED, L"r2");
    ((FILE_NOTIFY_INFORMATION *)(void *)t.u.bytes)->NextEntryOffset = 4096u;
    lnv_fsw_win_parse_for_test_(e.w, e.r[0].id, t.u.bytes, t.used, false);
    LNV_CHECK(tfsw_wait_for_(&e, 0, "O"));
    tfsw_clear_(&e.r[0]);
    ((FILE_NOTIFY_INFORMATION *)(void *)t.u.bytes)->NextEntryOffset = 0u;
    ((FILE_NOTIFY_INFORMATION *)(void *)t.u.bytes)->FileNameLength = 4096u;
    lnv_fsw_win_parse_for_test_(e.w, e.r[0].id, t.u.bytes, t.used, false);
    LNV_CHECK(tfsw_wait_for_(&e, 0, "O"));
    tfsw_clear_(&e.r[0]);
    lnv_fsw_win_parse_for_test_(e.w, e.r[0].id, t.u.bytes, 8u, true);
    LNV_CHECK(tfsw_wait_for_(&e, 0, "O"));
    LNV_CHECK(tfsw_alive_(&e, 0));
    tfsw_close_(&e);
}

/* ReadDirectoryNotifyExtendedInformation: the same with attributes. */
typedef struct TfswExtRecord_ {
    DWORD next, action;
    LARGE_INTEGER times[4], sizes[2];
    DWORD attributes, tag;
    LARGE_INTEGER ids[2];
    DWORD name_bytes;
    WCHAR name[1];
} TfswExtRecord_;

static void tfsw_ext_record_(TfswRecords_ *t, DWORD action, bool dir, const WCHAR *name)
{
    TfswExtRecord_ *r;
    const size_t bytes = wcslen(name) * sizeof(WCHAR);
    const size_t at = (t->used + 7u) & ~(size_t)7u;
    if (t->used > 0u) ((TfswExtRecord_ *)(void *)(t->u.bytes + t->last))->next = (DWORD)(at - t->last);
    r = (TfswExtRecord_ *)(void *)(t->u.bytes + at);
    r->action = action;
    r->attributes = dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
    r->name_bytes = (DWORD)bytes;
    memcpy(r->name, name, bytes);
    t->last = at;
    t->used = at + offsetof(TfswExtRecord_, name) + bytes;
}

/* Malformed record offsets (inside-header, misaligned) or odd FileNameLength must trigger OVERFLOW (KI-1288). */
static void test_win32_records_malformed(void)
{
    TfswEnv_ e;
    TfswRecords_ t;
    FILE_NOTIFY_INFORMATION *legacy;
    if (!tfsw_open_(&e, 0u, 1)) return;
    LNV_CHECK(tfsw_start_(&e, 0));
    LNV_CHECK(tfsw_flush_(&e, 0));

    /* 1. NextEntryOffset smaller than header + FileNameLength pointing at an interior zero word (Action == 0). */
    memset(&t, 0, sizeof(t));
    legacy = (FILE_NOTIFY_INFORMATION *)(void *)t.u.bytes;
    legacy->NextEntryOffset = 4u;
    legacy->Action = 0u;
    legacy->FileNameLength = 2u;
    legacy->FileName[0] = L'a';
    tfsw_clear_(&e.r[0]);
    lnv_fsw_win_parse_for_test_(e.w, e.r[0].id, t.u.bytes, 256u, false);
    LNV_CHECK(tfsw_flush_(&e, 0));
    LNV_CHECK(tfsw_saw_(&e.r[0], "O"));

    /* 2. Legacy record with NextEntryOffset not 4-byte aligned, landing on a zero-terminated tail. */
    memset(&t, 0, sizeof(t));
    legacy = (FILE_NOTIFY_INFORMATION *)(void *)t.u.bytes;
    legacy->NextEntryOffset = 18u;
    legacy->Action = FILE_ACTION_REMOVED;
    legacy->FileNameLength = 2u;
    legacy->FileName[0] = L'b';
    tfsw_clear_(&e.r[0]);
    lnv_fsw_win_parse_for_test_(e.w, e.r[0].id, t.u.bytes, 64u, false);
    LNV_CHECK(tfsw_flush_(&e, 0));
    LNV_CHECK(tfsw_saw_(&e.r[0], "O"));

    /* 3. Extended records have fields of 64 bits, but Windows promises multiples of 4 only: 92 is one, 90 is none. */
    {
        const DWORD next[2] = {92u, 90u};
        int i;
        for (i = 0; i < 2; ++i) {
            TfswExtRecord_ ext;
            memset(&t, 0, sizeof(t));
            memset(&ext, 0, sizeof(ext));
            ext.next = next[i];
            ext.action = FILE_ACTION_REMOVED;
            ext.attributes = FILE_ATTRIBUTE_NORMAL;
            ext.name_bytes = 2u;
            ext.name[0] = L'c';
            memcpy(t.u.bytes, &ext, sizeof(ext));
            ext.next = 0u;
            ext.name[0] = L'e';
            memcpy(t.u.bytes + next[i], &ext, sizeof(ext));
            tfsw_clear_(&e.r[0]);
            lnv_fsw_win_parse_for_test_(e.w, e.r[0].id, t.u.bytes, 256u, true);
            LNV_CHECK(tfsw_flush_(&e, 0));
            LNV_CHECK_EQ_INT(tfsw_saw_(&e.r[0], "O"), i == 1);
            if (i == 0) LNV_CHECK(tfsw_saw_all_(&e.r[0], "D c, D e"));
        }
    }

    /* 4. Odd FileNameLength (invalid UTF-16 byte count). */
    memset(&t, 0, sizeof(t));
    legacy = (FILE_NOTIFY_INFORMATION *)(void *)t.u.bytes;
    legacy->NextEntryOffset = 0u;
    legacy->Action = FILE_ACTION_REMOVED;
    legacy->FileNameLength = 3u;
    legacy->FileName[0] = L'd';
    tfsw_clear_(&e.r[0]);
    lnv_fsw_win_parse_for_test_(e.w, e.r[0].id, t.u.bytes, 256u, false);
    LNV_CHECK(tfsw_flush_(&e, 0));
    LNV_CHECK(tfsw_saw_(&e.r[0], "O"));

    LNV_CHECK(tfsw_alive_(&e, 0));
    tfsw_close_(&e);
}

/* A new directory is listed when the worker sees no more events. What happened there just before arrives later: by
 * then the listing is the newer truth, and an old event about a file of that name must not undo it. */
static void test_win32_events_older_than_listing(void)
{
    TfswEnv_ e;
    TfswRecords_ t;
    if (!tfsw_open_(&e, 0u, 1)) return;
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "mk", "d", ""));
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "d/x", ""));
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "g", ""));
    LNV_CHECK(tfsw_start_(&e, 0));
    LNV_CHECK(tfsw_flush_(&e, 0));
    memset(&t, 0, sizeof(t));
    tfsw_ext_record_(&t, FILE_ACTION_ADDED, true, L"d");       /* to be listed from here on */
    tfsw_ext_record_(&t, FILE_ACTION_ADDED, false, L"d");
    tfsw_ext_record_(&t, FILE_ACTION_MODIFIED, false, L"d");
    tfsw_ext_record_(&t, FILE_ACTION_RENAMED_OLD_NAME, false, L"o");
    tfsw_ext_record_(&t, FILE_ACTION_RENAMED_NEW_NAME, false, L"d");
    tfsw_ext_record_(&t, FILE_ACTION_RENAMED_OLD_NAME, false, L"d");
    tfsw_ext_record_(&t, FILE_ACTION_RENAMED_NEW_NAME, false, L"g");
    tfsw_ext_record_(&t, FILE_ACTION_REMOVED, false, L"d");
    tfsw_clear_(&e.r[0]);
    lnv_fsw_win_parse_for_test_(e.w, e.r[0].id, t.u.bytes, t.used, true);
    LNV_CHECK(tfsw_wait_for_(&e, 0, "C d/x"));
    LNV_CHECK(tfsw_saw_all_(&e.r[0], "C d/, D o, M g, C d/x"));
    LNV_CHECK(!tfsw_saw_(&e.r[0], "D d") && !tfsw_saw_(&e.r[0], "C d") && !tfsw_saw_(&e.r[0], "M d"));
    LNV_CHECK(tfsw_sync_(&e, 0));
    LNV_CHECK(tfsw_alive_(&e, 0));
    tfsw_close_(&e);
}

/* A new directory that another program has open without sharing it. However long that takes, it is listed afterwards;
 * and the directories that come after it do not have to wait. */
static void tfsw_directory_in_use_(int64_t hold_ns)
{
    TfswEnv_ e;
    char path[TFSW_PATH_];
    WCHAR w[TFSW_PATH_];
    HANDLE h = INVALID_HANDLE_VALUE;
    if (!tfsw_open_(&e, 0u, 1)) return;
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "mk", "out:d", ""));
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "out:d/x", ""));
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "mk", "out:e", ""));
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "out:e/x", ""));
    LNV_CHECK(tfsw_start_(&e, 0));
    LNV_CHECK(tfsw_flush_(&e, 0));
    tfsw_list_stop_(&e, 0u);
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "mv", "out:d", "d"));
    LNV_CHECK(tfsw_list_stopped_(&e));
    if (tfsw_full_(&e.r[0], "d", path) && tfsw_wide_(path, w)) {
        const int64_t end = lnv_time_now_ns() + 10 * LNV_NS_PER_SEC;
        do { /* a virus scanner may have it open for a moment */
            h = CreateFileW(w, GENERIC_READ, 0u, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
            if (h == INVALID_HANDLE_VALUE) lnv_sleep_ns(LNV_NS_PER_MS);
        } while (h == INVALID_HANDLE_VALUE && lnv_time_now_ns() < end);
    }
    LNV_CHECK(h != INVALID_HANDLE_VALUE);
    tfsw_list_go_(&e);
    lnv_sleep_ns(hold_ns);
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "mv", "out:e", "e"));
    LNV_CHECK(tfsw_wait_for_(&e, 0, "C e/x"));
    LNV_CHECK(!tfsw_saw_(&e.r[0], "C d/x"));
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    LNV_CHECK(tfsw_sync_(&e, 0));
    LNV_CHECK(tfsw_alive_(&e, 0));
    LNV_CHECK_EQ_INT(e.r[0].app.overflows, 0);
    tfsw_close_(&e);
}

static void test_win32_directory_in_use(void)
{
    tfsw_directory_in_use_(120 * LNV_NS_PER_MS);
    tfsw_directory_in_use_(1700 * LNV_NS_PER_MS); /* longer than the quick tries */
}

/* [KI-391] A newly added directory held exclusively when OVERFLOW fires must keep retrying after OVERFLOW
 * is consumed, so its contents are still reported once the exclusive lock is released. */
static void test_win32_directory_in_use_overflow(void)
{
    TfswEnv_ e;
    char path[TFSW_PATH_];
    WCHAR w[TFSW_PATH_];
    HANDLE h = INVALID_HANDLE_VALUE;
    if (!tfsw_open_(&e, 0u, 1)) return;
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "mk", "out:d", ""));
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "out:d/x", ""));
    LNV_CHECK(tfsw_start_(&e, 0));
    LNV_CHECK(tfsw_flush_(&e, 0));
    tfsw_list_stop_(&e, 0u);
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "mv", "out:d", "d"));
    LNV_CHECK(tfsw_list_stopped_(&e));
    if (tfsw_full_(&e.r[0], "d", path) && tfsw_wide_(path, w)) {
        const int64_t end = lnv_time_now_ns() + 10 * LNV_NS_PER_SEC;
        do {
            h = CreateFileW(w, GENERIC_READ, 0u, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
            if (h == INVALID_HANDLE_VALUE) lnv_sleep_ns(LNV_NS_PER_MS);
        } while (h == INVALID_HANDLE_VALUE && lnv_time_now_ns() < end);
    }
    LNV_REQUIRE(h != INVALID_HANDLE_VALUE);
    tfsw_list_go_(&e);
    lnv_sleep_ns(150 * LNV_NS_PER_MS); /* let the worker fail once so d has tries > 0 */

    /* Trigger OVERFLOW while `d` is still locked exclusively. */
    lnv_atomic_store_u32(&e.w->test.next_completion, (uint32_t)ERROR_NOTIFY_ENUM_DIR, LNV_ORDER_RELEASE);
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "trig", ""));
    LNV_CHECK(tfsw_wait_for_(&e, 0, "O"));
    LNV_CHECK(e.r[0].app.overflows > 0);
    LNV_CHECK(!tfsw_saw_(&e.r[0], "C d/x"));

    /* Release the exclusive lock: d must still be retried and report d/x. */
    CloseHandle(h);
    LNV_CHECK(tfsw_wait_for_(&e, 0, "C d/x"));
    LNV_CHECK(tfsw_alive_(&e, 0));
    tfsw_close_(&e);
}

static void test_win32_long_path(void)
{
    TfswEnv_ e;
    char rel[FSW_PATH_ * 2], p[TFSW_PATH_];
    int i;
    size_t len;
    if (!tfsw_open_(&e, 0u, 1)) return;
    for (i = 0; i < 9; ++i) {
        len = strlen(e.r[0].root);
        (void)snprintf(e.r[0].root + len, sizeof(e.r[0].root) - len, "/segment_long_dir_name_%02d_padding_xx", i);
        LNV_CHECK(tfsw_mkdir_(e.r[0].root));
    }
    LNV_CHECK(strlen(e.r[0].root) > 260u);
    LNV_CHECK(tfsw_start_(&e, 0));
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "deep", ""));
    LNV_CHECK(tfsw_wait_for_(&e, 0, "C deep"));
    /* A directory that arrives is listed with such a path, too. */
    (void)snprintf(rel, sizeof(rel), "%s/in", e.r[0].out);
    LNV_CHECK(tfsw_mkdir_(rel));
    LNV_CHECK(tfsw_join_(p, sizeof(p), rel, "a") && tfsw_write_(p, "5"));
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "mv", "out:in", "in"));
    LNV_CHECK(tfsw_wait_for_(&e, 0, "C in/a"));
    LNV_CHECK(tfsw_alive_(&e, 0));
    tfsw_close_(&e);
}

/* Windows 10 1607 and older have no ReadDirectoryChangesExW: the events do not say what is a directory. */
static void test_win32_old_api(void)
{
    g_tfsw_old_api = true;
    test_files();
    test_directories();
    test_directory_contents();
    test_ignore_hidden();
    test_not_recursive();
    g_tfsw_old_api = false;
}

static void test_win32_old_api_random_ops(void)
{
    tfsw_random_case_(0u, 1, true);
    tfsw_random_case_(10u, 0, true);
}

typedef struct TfswLinkOom_ {
    TfswEnv_ *e;
    LnvAtomicU32 phase;
    LnvAtomicU32 attempts;
    uint32_t fail_attempts;
} TfswLinkOom_;

static void tfsw_link_oom_on_list_(void *user)
{
    TfswLinkOom_ *o = (TfswLinkOom_ *)user;
    uint32_t p = lnv_atomic_fetch_add_u32(&o->phase, 1u, LNV_ORDER_RELAXED) % 3u;
    if (p == 0u) {
        uint32_t a = lnv_atomic_fetch_add_u32(&o->attempts, 1u, LNV_ORDER_RELAXED);
        if (a < o->fail_attempts) {
            /* Allow 1 alloc for lnv_fsw_win_attributes_, then fail lnv_fsw_win_is_link_'s path alloc. */
            lnv_tracking_allocator_fail_after(&o->e->tr, 1);
        }
    } else if (p == 1u) {
        lnv_tracking_allocator_fail_after(&o->e->tr, -1);
    }
}

/* When lnv_fsw_win_is_link_ cannot determine whether a reparse-point directory is a link (OOM / FindFirstFileW
 * failure), it must retry and report OVERFLOW if retries exhaust instead of silently marking it listed (KI-1293). */
static void test_win32_is_link_unknown(void)
{
    /* Sub-test 1: transient failure -> retries until resolved, no OVERFLOW, junction target never traversed. */
    {
        TfswEnv_ e;
        TfswLinkOom_ o;
        char link[TFSW_PATH_], target[TFSW_PATH_];
        int64_t end;
        if (!tfsw_open_(&e, 0u, 1)) return;
        LNV_CHECK(tfsw_do_(&e, &e.r[0], "mk", "out:target", ""));
        LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "out:target/secret", ""));
        LNV_CHECK(tfsw_full_(&e.r[0], "out:target", target));
        LNV_CHECK(tfsw_full_(&e.r[0], "out:j", link));
        LNV_CHECK(tfsw_link_(link, target, 1));
        LNV_CHECK(tfsw_start_(&e, 0));
        LNV_CHECK(tfsw_flush_(&e, 0));
        tfsw_clear_(&e.r[0]);

        memset(&o, 0, sizeof(o));
        o.e = &e;
        o.fail_attempts = 1u;
        lnv_mutex_lock(&e.w->mu);
        e.w->test.on_list = tfsw_link_oom_on_list_;
        e.w->test.on_list_user = &o;
        lnv_mutex_unlock(&e.w->mu);

        LNV_CHECK(tfsw_do_(&e, &e.r[0], "mv", "out:j", "j"));
        end = lnv_time_now_ns() + 2 * LNV_NS_PER_SEC;
        while (lnv_atomic_load_u32(&o.attempts, LNV_ORDER_RELAXED) < 2u && lnv_time_now_ns() < end) {
            lnv_sleep_ns(10 * LNV_NS_PER_MS);
        }
        lnv_mutex_lock(&e.w->mu);
        e.w->test.on_list = NULL;
        e.w->test.on_list_user = NULL;
        lnv_mutex_unlock(&e.w->mu);
        lnv_tracking_allocator_fail_after(&e.tr, -1);

        LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "sentinel", ""));
        LNV_CHECK(tfsw_wait_for_(&e, 0, "C sentinel"));
        LNV_CHECK(lnv_atomic_load_u32(&o.attempts, LNV_ORDER_RELAXED) >= 2u);
        LNV_CHECK_EQ_INT(e.r[0].app.overflows, 0);
        LNV_CHECK(!tfsw_saw_(&e.r[0], "C j/secret"));
        tfsw_close_(&e);
    }

    /* Sub-test 2: persistent failure -> retries exhaust and report LNV_FS_WATCH_OVERFLOW. */
    {
        TfswEnv_ e;
        TfswLinkOom_ o;
        char link[TFSW_PATH_], target[TFSW_PATH_];
        int64_t end;
        if (!tfsw_open_(&e, 0u, 1)) return;
        LNV_CHECK(tfsw_do_(&e, &e.r[0], "mk", "out:target", ""));
        LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "out:target/secret", ""));
        LNV_CHECK(tfsw_full_(&e.r[0], "out:target", target));
        LNV_CHECK(tfsw_full_(&e.r[0], "out:j", link));
        LNV_CHECK(tfsw_link_(link, target, 1));
        LNV_CHECK(tfsw_start_(&e, 0));
        LNV_CHECK(tfsw_flush_(&e, 0));
        tfsw_clear_(&e.r[0]);

        memset(&o, 0, sizeof(o));
        o.e = &e;
        o.fail_attempts = UINT32_MAX;
        lnv_mutex_lock(&e.w->mu);
        e.w->test.on_list = tfsw_link_oom_on_list_;
        e.w->test.on_list_user = &o;
        lnv_mutex_unlock(&e.w->mu);

        LNV_CHECK(tfsw_do_(&e, &e.r[0], "mv", "out:j", "j"));
        end = lnv_time_now_ns() + 3 * LNV_NS_PER_SEC;
        while (lnv_atomic_load_u32(&o.attempts, LNV_ORDER_RELAXED) < 20u && lnv_time_now_ns() < end) {
            lnv_sleep_ns(20 * LNV_NS_PER_MS);
        }
        /* Wait briefly for the 20th attempt to finish marking overflow before flushing. */
        lnv_sleep_ns(100 * LNV_NS_PER_MS);
        lnv_mutex_lock(&e.w->mu);
        e.w->test.on_list = NULL;
        e.w->test.on_list_user = NULL;
        lnv_mutex_unlock(&e.w->mu);
        lnv_tracking_allocator_fail_after(&e.tr, -1);

        LNV_CHECK(tfsw_wait_for_(&e, 0, "O"));
        LNV_CHECK(lnv_atomic_load_u32(&o.attempts, LNV_ORDER_RELAXED) >= 20u);
        LNV_CHECK(!tfsw_saw_(&e.r[0], "C j/secret"));
        tfsw_close_(&e);
    }
}
#endif

/* [KI-388] A mid-listing error (FindNextFileW / readdir) must report OVERFLOW instead of looking like end-of-dir. */
static void test_list_read_error(void)
{
    TfswEnv_ e;
    if (!tfsw_open_(&e, 0u, 1)) return;
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "mk", "out:dir", ""));
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "out:dir/a", ""));
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "out:dir/b", ""));
    LNV_CHECK(tfsw_start_(&e, 0));
    LNV_CHECK(tfsw_flush_(&e, 0));
    tfsw_clear_(&e.r[0]);

#if defined(_WIN32)
    lnv_atomic_store_u32(&e.w->test.fail_list_err, (uint32_t)ERROR_IO_DEVICE, LNV_ORDER_RELEASE);
#else
    lnv_atomic_store_u32(&e.w->test.fail_list_err, (uint32_t)EIO, LNV_ORDER_RELEASE);
#endif
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "mv", "out:dir", "dir"));
    LNV_CHECK(tfsw_wait_for_(&e, 0, "O"));
    LNV_CHECK(e.r[0].app.overflows > 0);
#if defined(LNV_PLATFORM_LINUX)
    /* Completing a directory listing cleanly resets list_errors, so errors beyond 8 total still report OVERFLOW. */
    {
        int round;
        for (round = 0; round < 9; ++round) {
            char src[32], dst[32], ok_src[32], ok_dst[32], fpath[48];
            int before = e.r[0].app.overflows;
            snprintf(ok_src, sizeof(ok_src), "out:ok%d", round);
            snprintf(ok_dst, sizeof(ok_dst), "ok%d", round);
            snprintf(src, sizeof(src), "out:bad%d", round);
            snprintf(dst, sizeof(dst), "bad%d", round);
            snprintf(fpath, sizeof(fpath), "out:bad%d/x", round);
            LNV_CHECK(tfsw_do_(&e, &e.r[0], "mk", ok_src, ""));
            LNV_CHECK(tfsw_do_(&e, &e.r[0], "mv", ok_src, ok_dst));
            LNV_CHECK(tfsw_flush_(&e, 0));
            tfsw_clear_(&e.r[0]);
            LNV_CHECK(tfsw_do_(&e, &e.r[0], "mk", src, ""));
            LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", fpath, ""));
            lnv_atomic_store_u32(&e.w->test.fail_list_err, (uint32_t)EIO, LNV_ORDER_RELEASE);
            LNV_CHECK(tfsw_do_(&e, &e.r[0], "mv", src, dst));
            LNV_CHECK(tfsw_wait_for_(&e, 0, "O"));
            LNV_CHECK(e.r[0].app.overflows > before);
            LNV_CHECK(tfsw_flush_(&e, 0));
            tfsw_clear_(&e.r[0]);
        }
    }
#endif
    tfsw_close_(&e);
}

#if defined(_WIN32)
/* [KI-2055] Steady-state move checks use one VOLUME_NAME_NONE query without reopening the directory;
 * only a mismatch triggers reopen+identity verification, rejecting a mangled path and reporting real moves. */
static void test_win32_place_fast_path(void)
{
    TfswEnv_ e;
    uint32_t after_steady, after_mangle;
    if (!tfsw_open_(&e, 0u, 1)) return;
    LNV_CHECK(tfsw_start_(&e, 0));
    LNV_CHECK(tfsw_flush_(&e, 0));
    tfsw_clear_(&e.r[0]);
    lnv_atomic_store_u32(&e.w->test.place_verify_calls, 0u, LNV_ORDER_RELAXED);

    /* 1. Steady-state events must not trigger slow reopen verification. */
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "a", "1"));
    LNV_CHECK(tfsw_wait_for_(&e, 0, "C a"));
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "b", "2"));
    LNV_CHECK(tfsw_wait_for_(&e, 0, "C b"));
    after_steady = lnv_atomic_load_u32(&e.w->test.place_verify_calls, LNV_ORDER_RELAXED);
    LNV_CHECK_EQ_INT((int)after_steady, 0);

    /* 2. A mangled VOLUME_NAME_NONE answer triggers verify, confirms the root did not move, and never emits ROOT_GONE. */
    lnv_atomic_store_u32(&e.w->test.mangle_place_once, 1u, LNV_ORDER_RELEASE);
    LNV_CHECK(tfsw_do_(&e, &e.r[0], "w", "c", "3"));
    LNV_CHECK(tfsw_wait_for_(&e, 0, "C c"));
    after_mangle = lnv_atomic_load_u32(&e.w->test.place_verify_calls, LNV_ORDER_RELAXED);
    LNV_CHECK(after_mangle >= 1u);
    LNV_CHECK(!e.r[0].app.gone);

    /* 3. An actual root rename triggers verify and still reports ROOT_GONE. */
    {
        char moved[TFSW_PATH_], p[TFSW_PATH_];
        LNV_CHECK(tfsw_join_(moved, sizeof(moved), e.r[0].out, "moved") && tfsw_rename_(e.r[0].root, moved));
        LNV_CHECK(tfsw_join_(p, sizeof(p), moved, "d") && tfsw_write_(p, "4"));
        LNV_CHECK(tfsw_wait_for_(&e, 0, "G"));
        LNV_CHECK_EQ_INT(e.r[0].app.gone, 1);
        LNV_CHECK(lnv_atomic_load_u32(&e.w->test.place_verify_calls, LNV_ORDER_RELAXED) > after_mangle);
    }
    tfsw_close_(&e);
}

/* Paths exceeding the 1024-WCHAR stack buffer in lnv_fsw_win_verify_place_ take the heap allocation path;
 * lnv_free must receive the allocated capacity, not the shorter length returned by lnv_os_final_path_. */
static void test_win32_verify_place_long_path(void)
{
    char base[TFSW_PATH_];
    char deep[2048];
    size_t seg_end[24];
    WCHAR wbuf[2048];
    int i, created = 0;
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvFsWatchDesc wd = lnv_fs_watch_desc_default();
    LnvFsWatch *w = NULL;
    LnvFsWatchId wid = 0u;
    LnvAllocStats st;

    LNV_REQUIRE(tfsw_temp_dir_(base, sizeof(base)));
    LNV_REQUIRE(strlen(base) + 16u * 72u < sizeof(deep));
    memcpy(deep, base, strlen(base) + 1u);
    for (i = 0; i < 16; ++i) {
        size_t cur = strlen(deep), wn = 0u, k;
        (void)snprintf(deep + cur, sizeof(deep) - cur,
                       "/verify_place_long_segment_%02d_0123456789abcdef0123456789abcdef_end", i);
        seg_end[i] = strlen(deep);
        memcpy(wbuf, L"\\\\?\\", 4u * sizeof(WCHAR));
        LNV_REQUIRE(lnv_utf8_to_utf16(deep, seg_end[i], (uint16_t *)wbuf + 4, 2040u, &wn) == LNV_OK);
        wbuf[4u + wn] = L'\0';
        for (k = 4u; k < 4u + wn; ++k) {
            if (wbuf[k] == L'/') wbuf[k] = L'\\';
        }
        if (!CreateDirectoryW(wbuf, NULL)) break;
        created++;
    }
    LNV_REQUIRE(created == 16 && strlen(deep) > 1050u);

    LNV_REQUIRE(lnv_tracking_allocator_init(&tr, NULL) == LNV_OK);
    cd.allocator = &tr.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_fs_watch_create(ctx, &wd, &w) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_fs_watch_add(w, deep, LNV_FS_WATCH_RECURSIVE, &wid), LNV_OK);
    if (wid != 0u) (void)lnv_fs_watch_remove(w, wid);
    lnv_fs_watch_destroy(w);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&tr);

    for (i = created - 1; i >= 0; --i) {
        size_t wn = 0u, k;
        memcpy(wbuf, L"\\\\?\\", 4u * sizeof(WCHAR));
        if (lnv_utf8_to_utf16(deep, seg_end[i], (uint16_t *)wbuf + 4, 2040u, &wn) == LNV_OK) {
            wbuf[4u + wn] = L'\0';
            for (k = 4u; k < 4u + wn; ++k) {
                if (wbuf[k] == L'/') wbuf[k] = L'\\';
            }
            (void)RemoveDirectoryW(wbuf);
        }
    }
    (void)tfsw_remove_(base);
}
#endif

LNV_TEST_SUITE(platform_fswatch) = {
    {"platform.fswatch.queue_merging", test_queue_merging},
    {"platform.fswatch.queue_dir_index", test_queue_dir_index},
    {"platform.fswatch.queue_ignore_hidden", test_queue_ignore_hidden},
    {"platform.fswatch.queue_read_before_rename", test_queue_read_before_rename},
    {"platform.fswatch.queue_debounce", test_queue_debounce},
    {"platform.fswatch.queue_wake_once", test_queue_wake_once},
    {"platform.fswatch.queue_remove_discards", test_queue_remove_discards},
    {"platform.fswatch.queue_out_of_memory", test_queue_out_of_memory},
    {"platform.fswatch.queue_model", test_queue_model},
    {"platform.fswatch.lifecycle_and_errors", test_lifecycle_and_errors},
    {"platform.fswatch.files", test_files},
    {"platform.fswatch.directories", test_directories},
    {"platform.fswatch.directory_contents", test_directory_contents},
    {"platform.fswatch.changes_before_listing", test_changes_before_listing},
    {"platform.fswatch.ignore_hidden", test_ignore_hidden},
    {"platform.fswatch.not_recursive", test_not_recursive},
    {"platform.fswatch.editor_safe_save", test_editor_safe_save},
    {"platform.fswatch.many_files_d0", test_many_files_d0},
    {"platform.fswatch.many_files_d50", test_many_files_d50},
    {"platform.fswatch.many_files_d500", test_many_files_d500},
#if defined(LNV_PLATFORM_MACOS)
    {"platform.fswatch.macos_mounted_volumes", test_macos_mounted_volumes},
    {"platform.fswatch.macos_case_rename", test_macos_case_rename},
    {"platform.fswatch.macos_hard_link", test_macos_hard_link},
#endif
    {"platform.fswatch.random_ops", test_random_ops},
    {"platform.fswatch.random_ops_while_listing", test_random_ops_while_listing},
    {"platform.fswatch.root_gone", test_root_gone},
    {"platform.fswatch.root_renamed", test_root_renamed},
    {"platform.fswatch.nested_roots", test_nested_roots},
    {"platform.fswatch.symlink_not_followed", test_symlink_not_followed},
    {"platform.fswatch.idle_zero_wakeup", test_idle_zero_wakeup},
    {"platform.fswatch.wake_calls", test_wake_calls},
    {"platform.fswatch.wake_is_never_missed", test_wake_is_never_missed},
    {"platform.fswatch.wake_for_what_was_not_due", test_wake_for_what_was_not_due},
    {"platform.fswatch.poll_does_not_wait_for_disk", test_poll_does_not_wait_for_disk},
    {"platform.fswatch.queue_overflow", test_queue_overflow},
    {"platform.fswatch.system_overflow", test_system_overflow},
    {"platform.fswatch.list_read_error", test_list_read_error},
    {"platform.fswatch.concurrent_destroy", test_concurrent_destroy},
    {"platform.fswatch.out_of_memory", test_out_of_memory},
#if !defined(_WIN32)
    {"platform.fswatch.name_not_utf8", test_name_not_utf8},
    {"platform.fswatch.unreadable_directory", test_unreadable_directory},
#endif
#if defined(LNV_PLATFORM_LINUX)
    {"platform.fswatch.linux_watch_quota", test_linux_watch_quota},
    {"platform.fswatch.linux_changes_while_rebuilding", test_linux_changes_while_rebuilding},
    {"platform.fswatch.linux_handles_returned", test_linux_handles_returned},
    {"platform.fswatch.linux_deep_directories", test_linux_deep_directories},
    {"platform.fswatch.linux_deep_move_delete_unwatches", test_linux_deep_move_delete_unwatches},
    {"platform.fswatch.linux_exchange", test_linux_exchange},
    {"platform.fswatch.linux_permissions", test_linux_permissions},
    {"platform.fswatch.linux_broken_directory", test_linux_broken_directory},
    {"platform.fswatch.linux_rebuilding_takes_long", test_linux_rebuilding_takes_long},
    {"platform.fswatch.linux_ancestor_and_open_root", test_linux_ancestor_and_open_root},
    {"platform.fswatch.linux_mount_inside_root", test_linux_mount_inside_root},
    {"platform.fswatch.linux_mount_above_root", test_linux_mount_above_root},
    {"platform.fswatch.linux_mount_check_does_not_block_poll", test_linux_mount_check_does_not_block_poll},
    {"platform.fswatch.linux_parent_churn_cpu", test_linux_parent_churn_cpu},
#endif
#if defined(_WIN32)
    {"platform.fswatch.win32_lost_events", test_win32_lost_events},
    {"platform.fswatch.win32_post_fails", test_win32_post_fails},
    {"platform.fswatch.win32_post_fails_while_busy", test_win32_post_fails_while_busy},
    {"platform.fswatch.win32_post_fails_in_wake", test_win32_post_fails_in_wake},
    {"platform.fswatch.win32_records", test_win32_records},
    {"platform.fswatch.win32_records_malformed", test_win32_records_malformed},
    {"platform.fswatch.win32_events_older_than_listing", test_win32_events_older_than_listing},
    {"platform.fswatch.win32_directory_in_use", test_win32_directory_in_use},
    {"platform.fswatch.win32_directory_in_use_overflow", test_win32_directory_in_use_overflow},
    {"platform.fswatch.win32_long_path", test_win32_long_path},
    {"platform.fswatch.win32_old_api", test_win32_old_api},
    {"platform.fswatch.win32_old_api_random_ops", test_win32_old_api_random_ops},
    {"platform.fswatch.win32_is_link_unknown", test_win32_is_link_unknown},
    {"platform.fswatch.win32_place_fast_path", test_win32_place_fast_path},
    {"platform.fswatch.win32_verify_place_long_path", test_win32_verify_place_long_path},
#endif
};
LNV_TEST_SUITE_COUNT(platform_fswatch);
