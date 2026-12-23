/*
 * Lunivect Platform - tests for LnvFsWatch (RFC-0035, T5-OPUS-S).
 * SPDX-License-Identifier: MIT
 */
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(_XOPEN_SOURCE)
#  define _XOPEN_SOURCE 700
#elif defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#  define _DARWIN_C_SOURCE 1
#endif
#include "lnv_test.h"

#include "lunivect/fs_watch.h"
#include "lunivect/core/alloc.h"
#include "lunivect/core/atomic.h"
#include "lunivect/core/context.h"
#include "lunivect/core/text.h"
#include "lunivect/core/thread.h"
#include "lunivect/core/time.h"

#include "fs_watch_internal.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#else
#  include <dirent.h>
#  include <errno.h>
#  include <fcntl.h>
#  include <sys/stat.h>
#  include <unistd.h>
#endif

/* ==== Cross-platform temp directory & FS helpers =========================================== */

static LnvAtomicU32 g_fsw_tmp_seq = {0u};

static void tfsw_join_(char *out, size_t cap, const char *a, const char *b)
{
    size_t al = strlen(a), bl = strlen(b);
    bool sep = (al > 0u && a[al - 1u] != '/' && a[al - 1u] != '\\');
    if (al + (sep ? 1u : 0u) + bl + 1u > cap) {
        out[0] = '\0';
        return;
    }
    memcpy(out, a, al);
    if (sep) out[al++] = '/';
    memcpy(out + al, b, bl + 1u);
}

#if defined(_WIN32)
static bool tfsw_to_wide_(const char *utf8, WCHAR *out, size_t cap)
{
    size_t wlen = 0u, i;
    LnvResult r = lnv_utf8_to_utf16(utf8, strlen(utf8), (uint16_t *)out, cap - 1u, &wlen);
    if (r != LNV_OK) return false;
    out[wlen] = L'\0';
    for (i = 0; i < wlen; ++i) {
        if (out[i] == L'/') out[i] = L'\\';
    }
    return true;
}

static bool tfsw_make_wide_long_(const char *utf8, WCHAR *out, size_t cap)
{
    WCHAR tmp[1024];
    if (!tfsw_to_wide_(utf8, tmp, sizeof(tmp) / sizeof(tmp[0]))) return false;
    if (tmp[0] == L'\\' && tmp[1] == L'\\' && tmp[2] == L'?' && tmp[3] == L'\\') {
        size_t l = wcslen(tmp);
        if (l + 1u > cap) return false;
        memcpy(out, tmp, (l + 1u) * sizeof(WCHAR));
        return true;
    }
    {
        size_t l = wcslen(tmp);
        if (l + 5u > cap) return false;
        memcpy(out, L"\\\\?\\", 4u * sizeof(WCHAR));
        memcpy(out + 4u, tmp, (l + 1u) * sizeof(WCHAR));
        return true;
    }
}

static bool tfsw_mkdir_(const char *path)
{
    WCHAR w[1024];
    if (!tfsw_make_wide_long_(path, w, sizeof(w) / sizeof(w[0]))) return false;
    return CreateDirectoryW(w, NULL) != FALSE || GetLastError() == ERROR_ALREADY_EXISTS;
}

static bool tfsw_write_file_(const char *path, const char *data, size_t len)
{
    WCHAR w[1024];
    HANDLE h;
    DWORD written = 0u;
    BOOL ok;
    if (!tfsw_make_wide_long_(path, w, sizeof(w) / sizeof(w[0]))) return false;
    h = CreateFileW(w, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    ok = (len == 0u) ? TRUE : WriteFile(h, data, (DWORD)len, &written, NULL);
    CloseHandle(h);
    return ok != FALSE && written == (DWORD)len;
}

static bool tfsw_rename_(const char *from, const char *to)
{
    WCHAR wf[1024], wt[1024];
    if (!tfsw_make_wide_long_(from, wf, sizeof(wf) / sizeof(wf[0]))) return false;
    if (!tfsw_make_wide_long_(to, wt, sizeof(wt) / sizeof(wt[0]))) return false;
    return MoveFileExW(wf, wt, MOVEFILE_REPLACE_EXISTING) != FALSE;
}

static bool tfsw_unlink_(const char *path)
{
    WCHAR w[1024];
    if (!tfsw_make_wide_long_(path, w, sizeof(w) / sizeof(w[0]))) return false;
    return DeleteFileW(w) != FALSE;
}

static bool tfsw_rmdir_(const char *path)
{
    WCHAR w[1024];
    if (!tfsw_make_wide_long_(path, w, sizeof(w) / sizeof(w[0]))) return false;
    return RemoveDirectoryW(w) != FALSE;
}

static void tfsw_rm_rf_(const char *path)
{
    WCHAR w[1024], pat[1024];
    WIN32_FIND_DATAW fd;
    HANDLE h;
    size_t l;
    if (!tfsw_make_wide_long_(path, w, sizeof(w) / sizeof(w[0]))) return;
    l = wcslen(w);
    if (l + 3u >= sizeof(pat) / sizeof(pat[0])) return;
    memcpy(pat, w, l * sizeof(WCHAR));
    if (l > 0u && pat[l - 1u] != L'\\') pat[l++] = L'\\';
    pat[l++] = L'*';
    pat[l] = L'\0';
    h = FindFirstFileW(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            char child[1024], name_u8[512];
            size_t u8l = 0u;
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            if (lnv_utf16_to_utf8((const uint16_t *)fd.cFileName, wcslen(fd.cFileName),
                                  name_u8, sizeof(name_u8) - 1u, &u8l) != LNV_OK) {
                continue;
            }
            name_u8[u8l] = '\0';
            tfsw_join_(child, sizeof(child), path, name_u8);
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0u) {
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0u) {
                    (void)tfsw_rmdir_(child);
                } else {
                    tfsw_rm_rf_(child);
                }
            } else {
                (void)tfsw_unlink_(child);
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    (void)RemoveDirectoryW(w);
}

static bool tfsw_make_temp_root_(char *out, size_t cap, const char *tag)
{
    WCHAR base_w[512];
    char base_u8[512];
    size_t u8l = 0u;
    DWORD n = GetTempPathW(512u, base_w);
    uint32_t seq = lnv_atomic_fetch_add_u32(&g_fsw_tmp_seq, 1u, LNV_ORDER_RELAXED);
    if (n == 0u || n >= 512u) return false;
    if (lnv_utf16_to_utf8((const uint16_t *)base_w, (size_t)n, base_u8, sizeof(base_u8) - 1u, &u8l) != LNV_OK) {
        return false;
    }
    base_u8[u8l] = '\0';
    {
        size_t i;
        for (i = 0; i < u8l; ++i) {
            if (base_u8[i] == '\\') base_u8[i] = '/';
        }
        while (u8l > 3u && base_u8[u8l - 1u] == '/') base_u8[--u8l] = '\0';
    }
    (void)snprintf(out, cap, "%s/lnv-fsw-%s-%lu-%u-%lld",
                   base_u8, tag, (unsigned long)GetCurrentProcessId(),
                   (unsigned)seq, (long long)lnv_time_now_ns());
    return tfsw_mkdir_(out);
}

typedef void (*TfswScanFn_)(void *user, const char *rel_path, bool is_dir);

static void tfsw_scan_dir_rec_(const char *root, const char *rel, TfswScanFn_ fn, void *user)
{
    char full[1024];
    WCHAR w[1024], pat[1024];
    WIN32_FIND_DATAW fd;
    HANDLE h;
    size_t l;
    if (rel[0] == '\0') {
        (void)snprintf(full, sizeof(full), "%s", root);
    } else {
        tfsw_join_(full, sizeof(full), root, rel);
    }
    if (!tfsw_make_wide_long_(full, w, sizeof(w) / sizeof(w[0]))) return;
    l = wcslen(w);
    if (l + 3u >= sizeof(pat) / sizeof(pat[0])) return;
    memcpy(pat, w, l * sizeof(WCHAR));
    if (l > 0u && pat[l - 1u] != L'\\') pat[l++] = L'\\';
    pat[l++] = L'*';
    pat[l] = L'\0';
    h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        char name_u8[512], child_rel[1024];
        size_t u8l = 0u;
        bool is_dir;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (lnv_utf16_to_utf8((const uint16_t *)fd.cFileName, wcslen(fd.cFileName),
                              name_u8, sizeof(name_u8) - 1u, &u8l) != LNV_OK) {
            continue;
        }
        name_u8[u8l] = '\0';
        if (rel[0] == '\0') (void)snprintf(child_rel, sizeof(child_rel), "%s", name_u8);
        else tfsw_join_(child_rel, sizeof(child_rel), rel, name_u8);
        is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0u;
        fn(user, child_rel, is_dir);
        if (is_dir && (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0u) {
            tfsw_scan_dir_rec_(root, child_rel, fn, user);
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

#else /* POSIX */

static bool tfsw_mkdir_(const char *path)
{
    return mkdir(path, 0755) == 0 || errno == EEXIST;
}

static bool tfsw_write_file_(const char *path, const char *data, size_t len)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    size_t off = 0u;
    if (fd < 0) return false;
    while (off < len) {
        ssize_t n = write(fd, data + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return false;
        }
        off += (size_t)n;
    }
    return close(fd) == 0;
}

static bool tfsw_rename_(const char *from, const char *to)
{
    return rename(from, to) == 0;
}

static bool tfsw_unlink_(const char *path)
{
    return unlink(path) == 0;
}

static bool tfsw_rmdir_(const char *path)
{
    return rmdir(path) == 0;
}

static void tfsw_rm_rf_(const char *path)
{
    struct stat st;
    if (lstat(path, &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        if (d != NULL) {
            struct dirent *ent;
            while ((ent = readdir(d)) != NULL) {
                char child[1024];
                if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
                tfsw_join_(child, sizeof(child), path, ent->d_name);
                tfsw_rm_rf_(child);
            }
            closedir(d);
        }
        (void)rmdir(path);
    } else {
        (void)unlink(path);
    }
}

static bool tfsw_make_temp_root_(char *out, size_t cap, const char *tag)
{
    const char *tmp = getenv("TMPDIR");
    uint32_t seq = lnv_atomic_fetch_add_u32(&g_fsw_tmp_seq, 1u, LNV_ORDER_RELAXED);
    if (tmp == NULL || tmp[0] == '\0') tmp = "/tmp";
    (void)snprintf(out, cap, "%s/lnv-fsw-%s-%ld-%u-%lld",
                   tmp, tag, (long)getpid(),
                   (unsigned)seq, (long long)lnv_time_now_ns());
    return tfsw_mkdir_(out);
}

typedef void (*TfswScanFn_)(void *user, const char *rel_path, bool is_dir);

static void tfsw_scan_dir_rec_(const char *root, const char *rel, TfswScanFn_ fn, void *user)
{
    char full[1024];
    DIR *d;
    struct dirent *ent;
    if (rel[0] == '\0') (void)snprintf(full, sizeof(full), "%s", root);
    else tfsw_join_(full, sizeof(full), root, rel);
    d = opendir(full);
    if (d == NULL) return;
    while ((ent = readdir(d)) != NULL) {
        char child_full[1024], child_rel[1024];
        struct stat st;
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        if (rel[0] == '\0') (void)snprintf(child_rel, sizeof(child_rel), "%s", ent->d_name);
        else tfsw_join_(child_rel, sizeof(child_rel), rel, ent->d_name);
        tfsw_join_(child_full, sizeof(child_full), root, child_rel);
        if (lstat(child_full, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            fn(user, child_rel, true);
            tfsw_scan_dir_rec_(root, child_rel, fn, user);
        } else {
            fn(user, child_rel, false);
        }
    }
    closedir(d);
}
#endif

/* ==== Context helper ======================================================================= */

static LnvContext *tfsw_ctx_create_(LnvTrackingAllocator *tr)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    cd.flags = LNV_CONTEXT_CHECK_THREAD | LNV_CONTEXT_TRACK_ALLOCATIONS;
    if (tr != NULL) {
        LNV_CHECK_OK(lnv_tracking_allocator_init(tr, NULL));
        cd.allocator = &tr->iface;
    }
    LNV_CHECK_OK(lnv_context_create(&cd, &ctx));
    return ctx;
}

static bool tfsw_supported_(LnvContext *ctx)
{
    LnvFsWatch *w = NULL;
    LnvResult r = lnv_fs_watch_create(ctx, NULL, &w);
    if (r == LNV_ERR_UNSUPPORTED) return false;
    LNV_CHECK_OK(r);
    lnv_fs_watch_destroy(w);
    return true;
}

#if defined(_WIN32)
static uint32_t tfsw_drain_wait_(LnvFsWatch *w, LnvFsWatchEvent *out, uint32_t max_ev,
                                 int64_t wait_ms)
{
    int64_t end = lnv_time_now_ns() + wait_ms * LNV_NS_PER_MS;
    uint32_t n = 0u;
    while (lnv_time_now_ns() < end) {
        int64_t dl = INT64_MAX;
        LNV_CHECK_OK(lnv_fs_watch_poll(w, out, max_ev, &n, &dl));
        if (n > 0u) return n;
        lnv_sleep_ns(5 * LNV_NS_PER_MS);
    }
    return 0u;
}
#endif

/* ==== Manifest set for mass & random tests ================================================= */

typedef struct TfswManifestEntry_ {
    char *path;
    bool is_dir;
} TfswManifestEntry_;

typedef struct TfswManifest_ {
    TfswManifestEntry_ *items;
    size_t count;
    size_t cap;
} TfswManifest_;

static void tfsw_mf_clear_(TfswManifest_ *m)
{
    size_t i;
    for (i = 0; i < m->count; ++i) free(m->items[i].path);
    m->count = 0u;
}

static void tfsw_mf_destroy_(TfswManifest_ *m)
{
    tfsw_mf_clear_(m);
    free(m->items);
    m->items = NULL;
    m->cap = 0u;
}

static ptrdiff_t tfsw_mf_find_(const TfswManifest_ *m, const char *path)
{
    size_t i;
    for (i = 0; i < m->count; ++i) {
        if (strcmp(m->items[i].path, path) == 0) return (ptrdiff_t)i;
    }
    return -1;
}

static void tfsw_mf_add_(TfswManifest_ *m, const char *path, bool is_dir)
{
    ptrdiff_t idx = tfsw_mf_find_(m, path);
    if (idx >= 0) {
        m->items[idx].is_dir = is_dir;
        return;
    }
    if (m->count == m->cap) {
        size_t ncap = m->cap == 0u ? 256u : m->cap * 2u;
        TfswManifestEntry_ *ni = (TfswManifestEntry_ *)realloc(m->items, ncap * sizeof(*ni));
        if (ni == NULL) return;
        m->items = ni;
        m->cap = ncap;
    }
    {
        size_t l = strlen(path);
        char *cp = (char *)malloc(l + 1u);
        if (cp == NULL) return;
        memcpy(cp, path, l + 1u);
        m->items[m->count].path = cp;
        m->items[m->count].is_dir = is_dir;
        m->count++;
    }
}

static void tfsw_mf_remove_(TfswManifest_ *m, const char *path)
{
    ptrdiff_t idx = tfsw_mf_find_(m, path);
    if (idx < 0) return;
    free(m->items[idx].path);
    m->count--;
    if ((size_t)idx < m->count) m->items[idx] = m->items[m->count];
}

static void tfsw_mf_remove_prefix_(TfswManifest_ *m, const char *dir_path)
{
    size_t dlen = strlen(dir_path);
    size_t i = 0u;
    while (i < m->count) {
        const char *p = m->items[i].path;
        if (strncmp(p, dir_path, dlen) == 0 && p[dlen] == '/') {
            free(m->items[i].path);
            m->count--;
            if (i < m->count) m->items[i] = m->items[m->count];
            continue;
        }
        i++;
    }
}

static void tfsw_mf_rename_prefix_(TfswManifest_ *m, const char *old_dir, const char *new_dir)
{
    size_t olen = strlen(old_dir);
    size_t i;
    for (i = 0; i < m->count; ++i) {
        const char *p = m->items[i].path;
        if (strncmp(p, old_dir, olen) == 0 && p[olen] == '/') {
            char nb[1024];
            char *cp;
            size_t nl;
            (void)snprintf(nb, sizeof(nb), "%s%s", new_dir, p + olen);
            nl = strlen(nb);
            cp = (char *)malloc(nl + 1u);
            if (cp == NULL) continue;
            memcpy(cp, nb, nl + 1u);
            free(m->items[i].path);
            m->items[i].path = cp;
        }
    }
}

static void tfsw_mf_scan_cb_(void *user, const char *rel, bool is_dir)
{
    tfsw_mf_add_((TfswManifest_ *)user, rel, is_dir);
}

static void tfsw_mf_rescan_(TfswManifest_ *m, const char *root)
{
    tfsw_mf_clear_(m);
    tfsw_scan_dir_rec_(root, "", tfsw_mf_scan_cb_, m);
}

static int tfsw_cmp_entry_(const void *a, const void *b)
{
    const TfswManifestEntry_ *ea = (const TfswManifestEntry_ *)a;
    const TfswManifestEntry_ *eb = (const TfswManifestEntry_ *)b;
    return strcmp(ea->path, eb->path);
}

static bool tfsw_mf_matches_disk_(TfswManifest_ *m, const char *root)
{
    TfswManifest_ disk;
    bool ok = true;
    memset(&disk, 0, sizeof(disk));
    tfsw_mf_rescan_(&disk, root);
    if (m->count != disk.count) {
        printf("  manifest mismatch: expected %zu entries on disk, got %zu in manifest\n",
               disk.count, m->count);
        ok = false;
    }
    if (m->count > 1u) qsort(m->items, m->count, sizeof(m->items[0]), tfsw_cmp_entry_);
    if (disk.count > 1u) qsort(disk.items, disk.count, sizeof(disk.items[0]), tfsw_cmp_entry_);
    {
        size_t mi = 0u, di = 0u, shown = 0u;
        while ((mi < m->count || di < disk.count) && shown < 20u) {
            int cmp;
            if (mi >= m->count) cmp = 1;
            else if (di >= disk.count) cmp = -1;
            else cmp = strcmp(m->items[mi].path, disk.items[di].path);
            if (cmp == 0) {
                mi++;
                di++;
            } else if (cmp < 0) {
                printf("  EXTRA in manifest: '%s' (is_dir=%d)\n",
                       m->items[mi].path, m->items[mi].is_dir ? 1 : 0);
                mi++;
                shown++;
                ok = false;
            } else {
                printf("  MISSING from manifest: '%s' (is_dir=%d)\n",
                       disk.items[di].path, disk.items[di].is_dir ? 1 : 0);
                di++;
                shown++;
                ok = false;
            }
        }
    }
    tfsw_mf_destroy_(&disk);
    return ok;
}

static void tfsw_mf_apply_events_(TfswManifest_ *m, const char *root,
                                  const LnvFsWatchEvent *evs, uint32_t count)
{
    uint32_t i;
    for (i = 0; i < count; ++i) {
        const LnvFsWatchEvent *e = &evs[i];
        if ((e->kind & LNV_FS_WATCH_OVERFLOW) != 0u) {
            tfsw_mf_rescan_(m, root);
            return;
        }
        if ((e->kind & LNV_FS_WATCH_ROOT_GONE) != 0u) {
            tfsw_mf_clear_(m);
            return;
        }
        if (e->path == NULL) continue;
        if ((e->kind & LNV_FS_WATCH_RENAMED) != 0u && e->old_path != NULL) {
            tfsw_mf_remove_(m, e->old_path);
            if (e->is_dir) tfsw_mf_rename_prefix_(m, e->old_path, e->path);
            tfsw_mf_add_(m, e->path, e->is_dir != 0u);
        } else if ((e->kind & LNV_FS_WATCH_REMOVED) != 0u) {
            tfsw_mf_remove_(m, e->path);
            if (e->is_dir) tfsw_mf_remove_prefix_(m, e->path);
        } else if ((e->kind & (LNV_FS_WATCH_CREATED | LNV_FS_WATCH_MODIFIED)) != 0u) {
            tfsw_mf_add_(m, e->path, e->is_dir != 0u);
        }
    }
}

static void tfsw_drain_all_(LnvFsWatch *w, TfswManifest_ *m, const char *root,
                            LnvFsWatchEvent *buf, uint32_t cap, int64_t settle_ms)
{
    int64_t end = lnv_time_now_ns() + settle_ms * LNV_NS_PER_MS;
    for (;;) {
        uint32_t n = 0u;
        int64_t dl = INT64_MAX;
        LNV_CHECK_OK(lnv_fs_watch_poll(w, buf, cap, &n, &dl));
        if (n > 0u) {
            tfsw_mf_apply_events_(m, root, buf, n);
            continue;
        }
        if (lnv_time_now_ns() >= end) break;
        lnv_sleep_ns(10 * LNV_NS_PER_MS);
    }
}

/* ==== Wrong-thread helper ================================================================== */

typedef struct TfswWrongThreadArgs_ {
    LnvFsWatch *w;
    const char *dir;
    LnvResult add_res;
    LnvResult poll_res;
} TfswWrongThreadArgs_;

static void tfsw_wrong_thread_fn_(void *user)
{
    TfswWrongThreadArgs_ *a = (TfswWrongThreadArgs_ *)user;
    LnvFsWatchId id = 0u;
    LnvFsWatchEvent ev;
    uint32_t n = 0u;
    a->add_res = lnv_fs_watch_add(a->w, a->dir, 0u, &id);
    a->poll_res = lnv_fs_watch_poll(a->w, &ev, 1u, &n, NULL);
}

/* ==== Tests ================================================================================ */

static void test_lifecycle_and_errors(void)
{
    LnvTrackingAllocator tr;
    LnvAllocStats st;
    LnvContext *ctx = tfsw_ctx_create_(&tr);
    LnvFsWatch *w = NULL;
    LnvFsWatchDesc d;
    LnvFsWatchId id1 = 0u, id2 = 0u;
    char root[512], file_path[640], missing[640];
    LnvThread *th = NULL;
    TfswWrongThreadArgs_ wt;

    if (!tfsw_supported_(ctx)) {
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_destroy(&tr);
        return;
    }

    LNV_REQUIRE(tfsw_make_temp_root_(root, sizeof(root), "life"));
    tfsw_join_(file_path, sizeof(file_path), root, "not_a_dir.txt");
    tfsw_join_(missing, sizeof(missing), root, "does_not_exist");
    LNV_CHECK(tfsw_write_file_(file_path, "x", 1u));

    /* NULL / invalid descriptor validation. */
    lnv_fs_watch_destroy(NULL);
    LNV_CHECK_EQ_INT(lnv_fs_watch_create(NULL, NULL, &w), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_fs_watch_create(ctx, NULL, NULL), LNV_ERR_INVALID_ARGUMENT);

    d = lnv_fs_watch_desc_default();
    d.size = 1u;
    LNV_CHECK_EQ_INT(lnv_fs_watch_create(ctx, &d, &w), LNV_ERR_INVALID_ARGUMENT);

    d = lnv_fs_watch_desc_default();
    d.debounce_ms = LNV_FS_WATCH_MAX_DEBOUNCE_MS + 1u;
    LNV_CHECK_EQ_INT(lnv_fs_watch_create(ctx, &d, &w), LNV_ERR_INVALID_ARGUMENT);

    d = lnv_fs_watch_desc_default();
    d.max_queue_events = 10u;
    LNV_CHECK_EQ_INT(lnv_fs_watch_create(ctx, &d, &w), LNV_ERR_INVALID_ARGUMENT);

    d = lnv_fs_watch_desc_default();
    d.max_queue_events = 100000u;
    LNV_CHECK_EQ_INT(lnv_fs_watch_create(ctx, &d, &w), LNV_ERR_INVALID_ARGUMENT);

    /* Create without add: zero wakeups, clean destroy. */
    LNV_CHECK_OK(lnv_fs_watch_create(ctx, NULL, &w));
    LNV_CHECK_EQ_U64(lnv_fsw_worker_wake_count_for_test_(w), 0u);

    /* Reject removed FOLLOW_LINKS (1u << 2) and unknown flag bits. */
    LNV_CHECK_EQ_INT(lnv_fs_watch_add(w, root, (1u << 2), &id1), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_fs_watch_add(w, root, (1u << 31), &id1), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_fs_watch_add(w, file_path, 0u, &id1), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_fs_watch_add(w, missing, 0u, &id1), LNV_ERR_NOT_FOUND);

    /* Add + duplicate rejection. */
    LNV_CHECK_OK(lnv_fs_watch_add(w, root, LNV_FS_WATCH_RECURSIVE, &id1));
    LNV_CHECK(id1 != 0u);
    LNV_CHECK_EQ_INT(lnv_fs_watch_add(w, root, 0u, &id2), LNV_ERR_ALREADY_EXISTS);

    /* Wrong-thread checks. */
    memset(&wt, 0, sizeof(wt));
    wt.w = w;
    wt.dir = root;
    LNV_CHECK_OK(lnv_thread_create(NULL, tfsw_wrong_thread_fn_, &wt, "fsw-wt", &th));
    lnv_thread_join(th);
    LNV_CHECK_EQ_INT(wt.add_res, LNV_ERR_WRONG_THREAD);
    LNV_CHECK_EQ_INT(wt.poll_res, LNV_ERR_WRONG_THREAD);

    /* Idempotent remove. */
    lnv_fs_watch_remove(w, 0u);
    lnv_fs_watch_remove(w, id1);
    lnv_fs_watch_remove(w, id1);

    /* Destroy with pending undrained event -> zero leaks. */
    LNV_CHECK_OK(lnv_fs_watch_add(w, root, LNV_FS_WATCH_RECURSIVE, &id2));
    LNV_CHECK(tfsw_write_file_(file_path, "pending", 7u));
    lnv_sleep_ns(20 * LNV_NS_PER_MS);
    lnv_fs_watch_destroy(w);
    lnv_context_destroy(ctx);

    lnv_tracking_allocator_stats(&tr, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tr);
    tfsw_rm_rf_(root);
}

static void test_current_state_coalescing(void)
{
    LnvTrackingAllocator tr;
    LnvAllocStats st;
    LnvContext *ctx = tfsw_ctx_create_(&tr);
    LnvFsWatch *w = NULL;
    LnvFsWatchDesc d = lnv_fs_watch_desc_default();
    LnvFsWatchEvent evs[16];
    LnvFsWatchId id = 1u;
    uint32_t n = 0u;
    int64_t now;

    if (!tfsw_supported_(ctx)) {
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_destroy(&tr);
        return;
    }

    d.debounce_ms = 0u;
    LNV_CHECK_OK(lnv_fs_watch_create(ctx, &d, &w));
    now = lnv_time_now_ns();

    /* Activate slot 0 directly for deterministic coalescing unit check. */
    lnv_mutex_lock(&w->mu);
    w->roots[0].id = id;
    w->roots[0].in_use = true;
    w->roots[0].active = true;

    /* 1. CREATED then REMOVED -> dropped. */
    lnv_fsw_push_event_locked_(w, id, LNV_FS_WATCH_CREATED, 0u, false, "temp.txt", 8u, NULL, 0u, now);
    lnv_fsw_push_event_locked_(w, id, LNV_FS_WATCH_REMOVED, 0u, false, "temp.txt", 8u, NULL, 0u, now);

    /* 2. REMOVED then CREATED -> MODIFIED. */
    lnv_fsw_push_event_locked_(w, id, LNV_FS_WATCH_REMOVED, 0u, false, "reborn.txt", 10u, NULL, 0u, now);
    lnv_fsw_push_event_locked_(w, id, LNV_FS_WATCH_CREATED, 0u, false, "reborn.txt", 10u, NULL, 0u, now);

    /* 3. CREATED then MODIFIED -> CREATED. */
    lnv_fsw_push_event_locked_(w, id, LNV_FS_WATCH_CREATED, 0u, false, "fresh.txt", 9u, NULL, 0u, now);
    lnv_fsw_push_event_locked_(w, id, LNV_FS_WATCH_MODIFIED, 0u, false, "fresh.txt", 9u, NULL, 0u, now);

    /* 4. Directory MODIFIED -> dropped. */
    lnv_fsw_push_event_locked_(w, id, LNV_FS_WATCH_MODIFIED, 1u, false, "sub", 3u, NULL, 0u, now);

    /* 5. Safe-save: REMOVED(doc.txt) + CREATED(doc.tmp) + RENAMED(doc.tmp -> doc.txt) -> MODIFIED(doc.txt). */
    lnv_fsw_push_event_locked_(w, id, LNV_FS_WATCH_REMOVED, 0u, false, "doc.txt", 7u, NULL, 0u, now);
    lnv_fsw_push_event_locked_(w, id, LNV_FS_WATCH_CREATED, 0u, false, "doc.tmp", 7u, NULL, 0u, now);
    lnv_fsw_push_event_locked_(w, id, LNV_FS_WATCH_RENAMED, 0u, false, "doc.txt", 7u, "doc.tmp", 7u, now);

    /* 6. Chain rename: a -> b -> c => RENAMED(a -> c) + REMOVED(b);
     *    x -> y -> x => REMOVED(y) + MODIFIED(x) (intermediate target may have existed,
     *    and x may have originated from an earlier safe-save). */
    lnv_fsw_push_event_locked_(w, id, LNV_FS_WATCH_RENAMED, 0u, false, "b.txt", 5u, "a.txt", 5u, now);
    lnv_fsw_push_event_locked_(w, id, LNV_FS_WATCH_RENAMED, 0u, false, "c.txt", 5u, "b.txt", 5u, now);
    lnv_fsw_push_event_locked_(w, id, LNV_FS_WATCH_RENAMED, 0u, false, "y.txt", 5u, "x.txt", 5u, now);
    lnv_fsw_push_event_locked_(w, id, LNV_FS_WATCH_RENAMED, 0u, false, "x.txt", 5u, "y.txt", 5u, now);

    /* 7. Directory rename + child events + round-trip rename back (regression for random_ops_30s):
     *    CREATED(d3/f.txt), RENAMED(d3 -> d3_m), REMOVED(d3_m/f.txt), RENAMED(d3_m -> d3) => dropped. */
    lnv_fsw_push_event_locked_(w, id, LNV_FS_WATCH_CREATED, 0u, false, "d3/f.txt", 8u, NULL, 0u, now);
    lnv_fsw_push_event_locked_(w, id, LNV_FS_WATCH_RENAMED, 1u, false, "d3_m", 4u, "d3", 2u, now);
    lnv_fsw_push_event_locked_(w, id, LNV_FS_WATCH_REMOVED, 0u, false, "d3_m/f.txt", 10u, NULL, 0u, now);
    lnv_fsw_push_event_locked_(w, id, LNV_FS_WATCH_RENAMED, 1u, false, "d3", 2u, "d3_m", 4u, now);

    /* 8. Rename onto target previously occupied by a rename:
     *    RENAMED(p.txt -> q.txt), RENAMED(r.txt -> q.txt) => REMOVED(p.txt) + RENAMED(r.txt -> q.txt). */
    lnv_fsw_push_event_locked_(w, id, LNV_FS_WATCH_RENAMED, 0u, false, "q.txt", 5u, "p.txt", 5u, now);
    lnv_fsw_push_event_locked_(w, id, LNV_FS_WATCH_RENAMED, 0u, false, "q.txt", 5u, "r.txt", 5u, now);

    lnv_mutex_unlock(&w->mu);

    LNV_CHECK_OK(lnv_fs_watch_poll(w, evs, 16u, &n, NULL));
    LNV_CHECK_EQ_INT((int)n, 9);
    if (n == 9u) {
        LNV_CHECK(strcmp(evs[0].path, "reborn.txt") == 0);
        LNV_CHECK_EQ_INT((int)evs[0].kind, (int)LNV_FS_WATCH_MODIFIED);

        LNV_CHECK(strcmp(evs[1].path, "fresh.txt") == 0);
        LNV_CHECK_EQ_INT((int)evs[1].kind, (int)LNV_FS_WATCH_CREATED);

        LNV_CHECK(strcmp(evs[2].path, "doc.txt") == 0);
        LNV_CHECK_EQ_INT((int)evs[2].kind, (int)LNV_FS_WATCH_MODIFIED);
        LNV_CHECK(evs[2].old_path == NULL);

        LNV_CHECK(strcmp(evs[3].path, "c.txt") == 0);
        LNV_CHECK(evs[3].old_path != NULL && strcmp(evs[3].old_path, "a.txt") == 0);
        LNV_CHECK_EQ_INT((int)evs[3].kind, (int)LNV_FS_WATCH_RENAMED);

        LNV_CHECK(strcmp(evs[4].path, "b.txt") == 0);
        LNV_CHECK_EQ_INT((int)evs[4].kind, (int)LNV_FS_WATCH_REMOVED);

        LNV_CHECK(strcmp(evs[5].path, "y.txt") == 0);
        LNV_CHECK_EQ_INT((int)evs[5].kind, (int)LNV_FS_WATCH_REMOVED);

        LNV_CHECK(strcmp(evs[6].path, "x.txt") == 0);
        LNV_CHECK_EQ_INT((int)evs[6].kind, (int)LNV_FS_WATCH_MODIFIED);

        LNV_CHECK(strcmp(evs[7].path, "p.txt") == 0);
        LNV_CHECK_EQ_INT((int)evs[7].kind, (int)LNV_FS_WATCH_REMOVED);

        LNV_CHECK(strcmp(evs[8].path, "q.txt") == 0);
        LNV_CHECK(evs[8].old_path != NULL && strcmp(evs[8].old_path, "r.txt") == 0);
        LNV_CHECK_EQ_INT((int)evs[8].kind, (int)LNV_FS_WATCH_RENAMED);
    }

    lnv_fs_watch_destroy(w);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

static void test_basic_events_and_dir_no_modified(void)
{
    LnvContext *ctx = tfsw_ctx_create_(NULL);
    LnvFsWatch *w = NULL;
    LnvFsWatchDesc d = lnv_fs_watch_desc_default();
    LnvFsWatchId id = 0u;
    LnvFsWatchEvent evs[64];
    char root[512], sub[640], f1[640], f2[640];
    bool saw_dir_modified = false, saw_sub_file = false, saw_rename_or_create = false, saw_remove = false;
    uint32_t n, i;
    int64_t end;

    if (!tfsw_supported_(ctx)) {
        lnv_context_destroy(ctx);
        return;
    }

    LNV_REQUIRE(tfsw_make_temp_root_(root, sizeof(root), "basic"));
    tfsw_join_(sub, sizeof(sub), root, "sub");
    tfsw_join_(f1, sizeof(f1), root, "alpha.txt");
    tfsw_join_(f2, sizeof(f2), root, "beta.txt");

    d.debounce_ms = 20u;
    LNV_CHECK_OK(lnv_fs_watch_create(ctx, &d, &w));
    LNV_CHECK_OK(lnv_fs_watch_add(w, root, LNV_FS_WATCH_RECURSIVE, &id));

    LNV_CHECK(tfsw_mkdir_(sub));
    {
        char sf[640];
        tfsw_join_(sf, sizeof(sf), sub, "nested.txt");
        LNV_CHECK(tfsw_write_file_(sf, "hi", 2u));
    }
    LNV_CHECK(tfsw_write_file_(f1, "one", 3u));
    /* Wait & poll between create -> rename -> delete so current-state coalescing
     * does not cancel the file across the whole sequence. */
    end = lnv_time_now_ns() + 500 * LNV_NS_PER_MS;
    while (lnv_time_now_ns() < end && !saw_sub_file) {
        LNV_CHECK_OK(lnv_fs_watch_poll(w, evs, 64u, &n, NULL));
        for (i = 0; i < n; ++i) {
            if (evs[i].is_dir && (evs[i].kind & LNV_FS_WATCH_MODIFIED) != 0u) saw_dir_modified = true;
            if (evs[i].path != NULL) {
                LNV_CHECK(strchr(evs[i].path, '\\') == NULL);
                if (strcmp(evs[i].path, "sub/nested.txt") == 0) saw_sub_file = true;
            }
        }
        if (!saw_sub_file) lnv_sleep_ns(10 * LNV_NS_PER_MS);
    }

    LNV_CHECK(tfsw_rename_(f1, f2));
    end = lnv_time_now_ns() + 500 * LNV_NS_PER_MS;
    while (lnv_time_now_ns() < end && !saw_rename_or_create) {
        LNV_CHECK_OK(lnv_fs_watch_poll(w, evs, 64u, &n, NULL));
        for (i = 0; i < n; ++i) {
            if (evs[i].is_dir && (evs[i].kind & LNV_FS_WATCH_MODIFIED) != 0u) saw_dir_modified = true;
            if (evs[i].path != NULL) {
                LNV_CHECK(strchr(evs[i].path, '\\') == NULL);
                if (strcmp(evs[i].path, "beta.txt") == 0 &&
                    (evs[i].kind & (LNV_FS_WATCH_RENAMED | LNV_FS_WATCH_CREATED)) != 0u) {
                    saw_rename_or_create = true;
                }
            }
        }
        if (!saw_rename_or_create) lnv_sleep_ns(10 * LNV_NS_PER_MS);
    }

    LNV_CHECK(tfsw_unlink_(f2));
    end = lnv_time_now_ns() + 500 * LNV_NS_PER_MS;
    while (lnv_time_now_ns() < end && !saw_remove) {
        LNV_CHECK_OK(lnv_fs_watch_poll(w, evs, 64u, &n, NULL));
        for (i = 0; i < n; ++i) {
            if (evs[i].is_dir && (evs[i].kind & LNV_FS_WATCH_MODIFIED) != 0u) saw_dir_modified = true;
            if (evs[i].path != NULL) {
                LNV_CHECK(strchr(evs[i].path, '\\') == NULL);
                if (strcmp(evs[i].path, "beta.txt") == 0 &&
                    (evs[i].kind & LNV_FS_WATCH_REMOVED) != 0u) {
                    saw_remove = true;
                }
            }
        }
        if (!saw_remove) lnv_sleep_ns(10 * LNV_NS_PER_MS);
    }

    LNV_CHECK(!saw_dir_modified);
    LNV_CHECK(saw_sub_file);
    LNV_CHECK(saw_rename_or_create);
    LNV_CHECK(saw_remove);

    lnv_fs_watch_destroy(w);
    lnv_context_destroy(ctx);
    tfsw_rm_rf_(root);
}

static void test_debounce_and_deadline(void)
{
    LnvContext *ctx = tfsw_ctx_create_(NULL);
    LnvFsWatch *w = NULL;
    LnvFsWatchDesc d = lnv_fs_watch_desc_default();
    LnvFsWatchId id = 0u;
    LnvFsWatchEvent evs[64];
    char root[512], fp[640];
    uint32_t n = 0u, total = 0u;
    int64_t dl = INT64_MAX;
    int i;

    if (!tfsw_supported_(ctx)) {
        lnv_context_destroy(ctx);
        return;
    }

    LNV_REQUIRE(tfsw_make_temp_root_(root, sizeof(root), "deb"));
    tfsw_join_(fp, sizeof(fp), root, "hot.txt");
    LNV_CHECK(tfsw_write_file_(fp, "init", 4u));

    d.debounce_ms = 120u;
    LNV_CHECK_OK(lnv_fs_watch_create(ctx, &d, &w));
    LNV_CHECK_OK(lnv_fs_watch_add(w, root, 0u, &id));

    for (i = 0; i < 20; ++i) {
        char buf[32];
        int len = snprintf(buf, sizeof(buf), "iter-%d", i);
        LNV_CHECK(tfsw_write_file_(fp, buf, (size_t)len));
    }
    lnv_sleep_ns(15 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_fs_watch_poll(w, evs, 64u, &n, &dl));
    LNV_CHECK_EQ_INT((int)n, 0);
    LNV_CHECK(dl != INT64_MAX);

    lnv_sleep_ns(180 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_fs_watch_poll(w, evs, 64u, &total, &dl));
    LNV_CHECK(total >= 1u && total <= 3u);
    LNV_CHECK(dl == INT64_MAX);

    lnv_fs_watch_destroy(w);
    lnv_context_destroy(ctx);
    tfsw_rm_rf_(root);
}

static void test_editor_safe_save(void)
{
    LnvContext *ctx = tfsw_ctx_create_(NULL);
    LnvFsWatch *w = NULL;
    LnvFsWatchDesc d = lnv_fs_watch_desc_default();
    LnvFsWatchId id = 0u;
    LnvFsWatchEvent evs[64];
    char root[512], target[640], tmpf[640];
    bool saw_tmp = false, saw_target = false;
    uint32_t n, i;
    int64_t end;

    if (!tfsw_supported_(ctx)) {
        lnv_context_destroy(ctx);
        return;
    }

    LNV_REQUIRE(tfsw_make_temp_root_(root, sizeof(root), "save"));
    tfsw_join_(target, sizeof(target), root, "notes.txt");
    tfsw_join_(tmpf, sizeof(tmpf), root, "notes.txt.tmp");
    LNV_CHECK(tfsw_write_file_(target, "v1", 2u));

    d.debounce_ms = 50u;
    LNV_CHECK_OK(lnv_fs_watch_create(ctx, &d, &w));
    LNV_CHECK_OK(lnv_fs_watch_add(w, root, 0u, &id));
    lnv_sleep_ns(50 * LNV_NS_PER_MS);

    LNV_CHECK(tfsw_write_file_(tmpf, "v2", 2u));
    LNV_CHECK(tfsw_rename_(tmpf, target));

    end = lnv_time_now_ns() + 600 * LNV_NS_PER_MS;
    while (lnv_time_now_ns() < end) {
        LNV_CHECK_OK(lnv_fs_watch_poll(w, evs, 64u, &n, NULL));
        for (i = 0; i < n; ++i) {
            if (evs[i].path == NULL) continue;
            if (strcmp(evs[i].path, "notes.txt.tmp") == 0) saw_tmp = true;
            if (strcmp(evs[i].path, "notes.txt") == 0) {
                saw_target = true;
                LNV_CHECK((evs[i].kind & (LNV_FS_WATCH_MODIFIED | LNV_FS_WATCH_CREATED)) != 0u);
            }
        }
        lnv_sleep_ns(10 * LNV_NS_PER_MS);
    }

    LNV_CHECK(!saw_tmp);
    LNV_CHECK(saw_target);

    lnv_fs_watch_destroy(w);
    lnv_context_destroy(ctx);
    tfsw_rm_rf_(root);
}

static void test_overflow_immediate(void)
{
    LnvContext *ctx = tfsw_ctx_create_(NULL);
    LnvFsWatch *w = NULL;
    LnvFsWatchDesc d = lnv_fs_watch_desc_default();
    LnvFsWatchId id = 0u;
    LnvFsWatchEvent evs[128];
    char root[512];
    bool saw_overflow = false;
    int i;
    int64_t t0, end;

    if (!tfsw_supported_(ctx)) {
        lnv_context_destroy(ctx);
        return;
    }

    LNV_REQUIRE(tfsw_make_temp_root_(root, sizeof(root), "ovf"));
    d.debounce_ms = 2000u;
    d.max_queue_events = 64u;
    LNV_CHECK_OK(lnv_fs_watch_create(ctx, &d, &w));
    LNV_CHECK_OK(lnv_fs_watch_add(w, root, 0u, &id));

    t0 = lnv_time_now_ns();
    for (i = 0; i < 250; ++i) {
        char fp[640], name[64];
        (void)snprintf(name, sizeof(name), "f_%04d.bin", i);
        tfsw_join_(fp, sizeof(fp), root, name);
        (void)tfsw_write_file_(fp, "1", 1u);
    }

    /* Must arrive strictly before the 2000 ms debounce window expires (even on slow CI disks). */
    end = t0 + 1500 * LNV_NS_PER_MS;
    while (lnv_time_now_ns() < end && !saw_overflow) {
        uint32_t n = 0u, k;
        LNV_CHECK_OK(lnv_fs_watch_poll(w, evs, 128u, &n, NULL));
        for (k = 0; k < n; ++k) {
            if ((evs[k].kind & LNV_FS_WATCH_OVERFLOW) != 0u) {
                LNV_CHECK(evs[k].path == NULL);
                saw_overflow = true;
            }
        }
        if (!saw_overflow) lnv_sleep_ns(5 * LNV_NS_PER_MS);
    }
    LNV_CHECK(saw_overflow);

    lnv_fs_watch_destroy(w);
    lnv_context_destroy(ctx);
    tfsw_rm_rf_(root);
}

static void test_root_gone(void)
{
    LnvContext *ctx = tfsw_ctx_create_(NULL);
    LnvFsWatch *w = NULL;
    LnvFsWatchDesc d = lnv_fs_watch_desc_default();
    LnvFsWatchId id = 0u;
    LnvFsWatchEvent evs[16];
    char root[512];
    int gone_count = 0;
    int64_t end;

    if (!tfsw_supported_(ctx)) {
        lnv_context_destroy(ctx);
        return;
    }

    LNV_REQUIRE(tfsw_make_temp_root_(root, sizeof(root), "gone"));
    d.debounce_ms = 500u;
    LNV_CHECK_OK(lnv_fs_watch_create(ctx, &d, &w));
    LNV_CHECK_OK(lnv_fs_watch_add(w, root, LNV_FS_WATCH_RECURSIVE, &id));
    lnv_sleep_ns(30 * LNV_NS_PER_MS);

    LNV_CHECK(tfsw_rmdir_(root));

    end = lnv_time_now_ns() + 1000 * LNV_NS_PER_MS;
    while (lnv_time_now_ns() < end) {
        uint32_t n = 0u, i;
        LNV_CHECK_OK(lnv_fs_watch_poll(w, evs, 16u, &n, NULL));
        for (i = 0; i < n; ++i) {
            if ((evs[i].kind & LNV_FS_WATCH_ROOT_GONE) != 0u) gone_count++;
        }
        if (gone_count > 0 && lnv_time_now_ns() > end - 700 * LNV_NS_PER_MS) break;
        lnv_sleep_ns(10 * LNV_NS_PER_MS);
    }

    LNV_CHECK_EQ_INT(gone_count, 1);
    lnv_fs_watch_remove(w, id); /* must stay safe and idempotent */

    lnv_fs_watch_destroy(w);
    lnv_context_destroy(ctx);
}

static void test_idle_zero_wakeup(void)
{
    LnvContext *ctx = tfsw_ctx_create_(NULL);
    LnvFsWatch *w = NULL;
    LnvFsWatchId id = 0u;
    LnvFsWatchEvent evs[16];
    char root[512];
    uint32_t n = 0u;
    uint64_t c0, c1;

    if (!tfsw_supported_(ctx)) {
        lnv_context_destroy(ctx);
        return;
    }

    LNV_REQUIRE(tfsw_make_temp_root_(root, sizeof(root), "idle"));
    LNV_CHECK_OK(lnv_fs_watch_create(ctx, NULL, &w));
    LNV_CHECK_OK(lnv_fs_watch_add(w, root, LNV_FS_WATCH_RECURSIVE, &id));

    /* Let initial add settle and drain anything pending. */
    lnv_sleep_ns(150 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_fs_watch_poll(w, evs, 16u, &n, NULL));

    c0 = lnv_fsw_worker_wake_count_for_test_(w);
    lnv_sleep_ns(2000 * LNV_NS_PER_MS);
    c1 = lnv_fsw_worker_wake_count_for_test_(w);
    LNV_CHECK_EQ_U64(c1, c0);

    lnv_fs_watch_destroy(w);
    lnv_context_destroy(ctx);
    tfsw_rm_rf_(root);
}

typedef struct TfswSpamArgs_ {
    const char *root;
    LnvAtomicU32 stop;
} TfswSpamArgs_;

typedef struct TfswWakeArgs_ {
    LnvAtomicU64 count;
} TfswWakeArgs_;

static void tfsw_wake_cb_(void *user)
{
    TfswWakeArgs_ *a = (TfswWakeArgs_ *)user;
    (void)lnv_atomic_fetch_add_u64(&a->count, 1u, LNV_ORDER_RELAXED);
}

static void tfsw_spam_fn_(void *user)
{
    TfswSpamArgs_ *a = (TfswSpamArgs_ *)user;
    uint32_t i = 0u;
    while (lnv_atomic_load_u32(&a->stop, LNV_ORDER_RELAXED) == 0u) {
        char fp[640], name[64];
        (void)snprintf(name, sizeof(name), "s_%u.tmp", i & 15u);
        tfsw_join_(fp, sizeof(fp), a->root, name);
        (void)tfsw_write_file_(fp, "abc", 3u);
        if ((i & 3u) == 3u) (void)tfsw_unlink_(fp);
        i++;
    }
}

static void test_concurrent_destroy_200(void)
{
    LnvTrackingAllocator tr;
    LnvAllocStats st;
    LnvContext *ctx = tfsw_ctx_create_(&tr);
    char root[512];
    int iter;

    if (!tfsw_supported_(ctx)) {
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_destroy(&tr);
        return;
    }

    LNV_REQUIRE(tfsw_make_temp_root_(root, sizeof(root), "cdst"));

    for (iter = 0; iter < 200; ++iter) {
        LnvFsWatch *w = NULL;
        LnvFsWatchDesc d = lnv_fs_watch_desc_default();
        LnvFsWatchId id = 0u;
        TfswWakeArgs_ wk;
        TfswSpamArgs_ sp;
        LnvThread *th = NULL;
        uint64_t after_destroy;

        lnv_atomic_store_u64(&wk.count, 0u, LNV_ORDER_RELAXED);
        sp.root = root;
        lnv_atomic_store_u32(&sp.stop, 0u, LNV_ORDER_RELAXED);

        d.debounce_ms = (uint32_t)(iter % 3 == 0 ? 0 : 10);
        d.wake_fn = tfsw_wake_cb_;
        d.wake_user = &wk;

        LNV_CHECK_OK(lnv_fs_watch_create(ctx, &d, &w));
        LNV_CHECK_OK(lnv_fs_watch_add(w, root, LNV_FS_WATCH_RECURSIVE, &id));
        LNV_CHECK_OK(lnv_thread_create(NULL, tfsw_spam_fn_, &sp, "fsw-spam", &th));
        lnv_sleep_ns(2 * LNV_NS_PER_MS);

        lnv_fs_watch_destroy(w);
        after_destroy = lnv_atomic_load_u64(&wk.count, LNV_ORDER_RELAXED);

        lnv_atomic_store_u32(&sp.stop, 1u, LNV_ORDER_RELAXED);
        lnv_thread_join(th);

        LNV_CHECK_EQ_U64(lnv_atomic_load_u64(&wk.count, LNV_ORDER_RELAXED), after_destroy);
    }

    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&tr);
    tfsw_rm_rf_(root);
}

static void test_oom_fault_injection(void)
{
    int fail_at;
    LnvContext *probe_ctx = tfsw_ctx_create_(NULL);
    bool sup = tfsw_supported_(probe_ctx);
    lnv_context_destroy(probe_ctx);
    if (!sup) return;

    /* 1. Fail each allocation during create/add/event-push/poll/destroy. */
    for (fail_at = 0; fail_at < 48; ++fail_at) {
        LnvTrackingAllocator tr;
        LnvAllocStats st;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *ctx = NULL;
        LnvFsWatch *w = NULL;
        LnvFsWatchDesc d = lnv_fs_watch_desc_default();
        LnvFsWatchEvent evs[64];
        uint32_t n = 0u, i;
        bool saw_overflow = false;
        bool dropped_any = false;
        LnvResult r;

        LNV_CHECK_OK(lnv_tracking_allocator_init(&tr, NULL));
        cd.allocator = &tr.iface;
        cd.flags = LNV_CONTEXT_CHECK_THREAD;
        LNV_CHECK_OK(lnv_context_create(&cd, &ctx));

        lnv_tracking_allocator_fail_after(&tr, fail_at);
        d.debounce_ms = 0u;
        r = lnv_fs_watch_create(ctx, &d, &w);
        if (r == LNV_OK && w != NULL) {
            int64_t now = lnv_time_now_ns();
            lnv_mutex_lock(&w->mu);
            w->roots[0].id = 1u;
            w->roots[0].in_use = true;
            w->roots[0].active = true;
            for (i = 0; i < 80u; ++i) {
                char name[64];
                int nl = snprintf(name, sizeof(name), "oom_file_%04u.dat", i);
                lnv_fsw_push_event_locked_(w, 1u, LNV_FS_WATCH_CREATED, 0u, false,
                                           name, (size_t)nl, NULL, 0u, now);
            }
            if (w->roots[0].overflow_pending) {
                dropped_any = true;
            } else if (w->live_count < 80u) {
                dropped_any = true;
            }
            lnv_mutex_unlock(&w->mu);

            r = lnv_fs_watch_poll(w, evs, 64u, &n, NULL);
            if (r == LNV_OK) {
                for (i = 0; i < n; ++i) {
                    if ((evs[i].kind & LNV_FS_WATCH_OVERFLOW) != 0u) saw_overflow = true;
                }
            }
            if (dropped_any) LNV_CHECK(saw_overflow);
            lnv_fs_watch_destroy(w);
        }

        lnv_tracking_allocator_fail_after(&tr, -1);
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_stats(&tr, &st);
        LNV_CHECK_EQ_U64(st.live_count, 0u);
        LNV_CHECK_EQ_U64(st.live_bytes, 0u);
        lnv_tracking_allocator_destroy(&tr);
    }
}

static void run_mass_2000_(uint32_t debounce_ms)
{
    LnvContext *ctx = tfsw_ctx_create_(NULL);
    LnvFsWatch *w = NULL;
    LnvFsWatchDesc d = lnv_fs_watch_desc_default();
    LnvFsWatchId id = 0u;
    TfswManifest_ mf;
    LnvFsWatchEvent *evs;
    char root[512];
    int i;

    if (!tfsw_supported_(ctx)) {
        lnv_context_destroy(ctx);
        return;
    }

    memset(&mf, 0, sizeof(mf));
    evs = (LnvFsWatchEvent *)malloc(1024u * sizeof(*evs));
    LNV_REQUIRE(evs != NULL);
    LNV_REQUIRE(tfsw_make_temp_root_(root, sizeof(root), "mass"));

    d.debounce_ms = debounce_ms;
    d.max_queue_events = 8192u;
    LNV_CHECK_OK(lnv_fs_watch_create(ctx, &d, &w));
    LNV_CHECK_OK(lnv_fs_watch_add(w, root, LNV_FS_WATCH_RECURSIVE, &id));

    /* Create 2000 files. */
    for (i = 0; i < 2000; ++i) {
        char fp[640], name[64];
        (void)snprintf(name, sizeof(name), "m_%04d.txt", i);
        tfsw_join_(fp, sizeof(fp), root, name);
        LNV_CHECK(tfsw_write_file_(fp, "d", 1u));
        if ((i & 63) == 63) tfsw_drain_all_(w, &mf, root, evs, 1024u, 0);
    }
    tfsw_drain_all_(w, &mf, root, evs, 1024u, (int64_t)debounce_ms + 300);
    LNV_CHECK(tfsw_mf_matches_disk_(&mf, root));

    /* Rename 500 files. */
    for (i = 0; i < 500; ++i) {
        char fp1[640], fp2[640], n1[64], n2[64];
        (void)snprintf(n1, sizeof(n1), "m_%04d.txt", i);
        (void)snprintf(n2, sizeof(n2), "r_%04d.txt", i);
        tfsw_join_(fp1, sizeof(fp1), root, n1);
        tfsw_join_(fp2, sizeof(fp2), root, n2);
        LNV_CHECK(tfsw_rename_(fp1, fp2));
        if ((i & 63) == 63) tfsw_drain_all_(w, &mf, root, evs, 1024u, 0);
    }
    tfsw_drain_all_(w, &mf, root, evs, 1024u, (int64_t)debounce_ms + 300);
    LNV_CHECK(tfsw_mf_matches_disk_(&mf, root));

    /* Delete all 2000 files. */
    for (i = 0; i < 500; ++i) {
        char fp[640], name[64];
        (void)snprintf(name, sizeof(name), "r_%04d.txt", i);
        tfsw_join_(fp, sizeof(fp), root, name);
        LNV_CHECK(tfsw_unlink_(fp));
        if ((i & 63) == 63) tfsw_drain_all_(w, &mf, root, evs, 1024u, 0);
    }
    for (i = 500; i < 2000; ++i) {
        char fp[640], name[64];
        (void)snprintf(name, sizeof(name), "m_%04d.txt", i);
        tfsw_join_(fp, sizeof(fp), root, name);
        LNV_CHECK(tfsw_unlink_(fp));
        if ((i & 63) == 63) tfsw_drain_all_(w, &mf, root, evs, 1024u, 0);
    }
    tfsw_drain_all_(w, &mf, root, evs, 1024u, (int64_t)debounce_ms + 300);
    LNV_CHECK(tfsw_mf_matches_disk_(&mf, root));

    tfsw_mf_destroy_(&mf);
    free(evs);
    lnv_fs_watch_destroy(w);
    lnv_context_destroy(ctx);
    tfsw_rm_rf_(root);
}

static void test_mass_2000_d0(void) { run_mass_2000_(0u); }
static void test_mass_2000_d50(void) { run_mass_2000_(50u); }
static void test_mass_2000_d500(void) { run_mass_2000_(500u); }

static uint64_t tfsw_rng_(uint64_t *state)
{
    uint64_t x = *state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    *state = x;
    return x;
}

static void test_random_ops_30s(void)
{
    LnvContext *ctx = tfsw_ctx_create_(NULL);
    LnvFsWatch *w = NULL;
    LnvFsWatchDesc d = lnv_fs_watch_desc_default();
    LnvFsWatchId id = 0u;
    TfswManifest_ mf;
    LnvFsWatchEvent *evs;
    char root[512];
    const char *dirs[4] = {"d0", "d1", "d2", "d3"};
    uint64_t rng = 0x20261223CAFEBABEull;
    int64_t end;
    int i;

    if (!tfsw_supported_(ctx)) {
        lnv_context_destroy(ctx);
        return;
    }

    memset(&mf, 0, sizeof(mf));
    evs = (LnvFsWatchEvent *)malloc(512u * sizeof(*evs));
    LNV_REQUIRE(evs != NULL);
    LNV_REQUIRE(tfsw_make_temp_root_(root, sizeof(root), "rnd30"));

    d.debounce_ms = 50u;
    LNV_CHECK_OK(lnv_fs_watch_create(ctx, &d, &w));
    LNV_CHECK_OK(lnv_fs_watch_add(w, root, LNV_FS_WATCH_RECURSIVE, &id));

    for (i = 0; i < 4; ++i) {
        char dp[640];
        tfsw_join_(dp, sizeof(dp), root, dirs[i]);
        (void)tfsw_mkdir_(dp);
    }

    end = lnv_time_now_ns() + 30ll * LNV_NS_PER_SEC;
    while (lnv_time_now_ns() < end) {
        uint64_t r = tfsw_rng_(&rng);
        uint32_t op = (uint32_t)(r % 5u);
        uint32_t di = (uint32_t)((r >> 8) % 4u);
        uint32_t fi = (uint32_t)((r >> 16) % 32u);
        char rel[128], fp[640];
        (void)snprintf(rel, sizeof(rel), "%s/f_%u.txt", dirs[di], fi);
        tfsw_join_(fp, sizeof(fp), root, rel);

        if (op == 0u || op == 1u) {
            (void)tfsw_write_file_(fp, "rnd", 3u);
        } else if (op == 2u) {
            (void)tfsw_unlink_(fp);
        } else if (op == 3u) {
            uint32_t di2 = (uint32_t)((r >> 24) % 4u);
            uint32_t fi2 = (uint32_t)((r >> 32) % 32u);
            char rel2[128], fp2[640];
            (void)snprintf(rel2, sizeof(rel2), "%s/f_%u.txt", dirs[di2], fi2);
            tfsw_join_(fp2, sizeof(fp2), root, rel2);
            (void)tfsw_rename_(fp, fp2);
        } else {
            /* Move subdirectory under another name and back. */
            char dp1[640], dp2[640];
            tfsw_join_(dp1, sizeof(dp1), root, dirs[di]);
            (void)snprintf(dp2, sizeof(dp2), "%s/%s_m", root, dirs[di]);
            if (!tfsw_rename_(dp1, dp2)) {
                (void)tfsw_rename_(dp2, dp1);
            }
        }
        tfsw_drain_all_(w, &mf, root, evs, 512u, 0);
        lnv_sleep_ns(5 * LNV_NS_PER_MS);
    }

    tfsw_drain_all_(w, &mf, root, evs, 512u, 500);
    LNV_CHECK(tfsw_mf_matches_disk_(&mf, root));

    tfsw_mf_destroy_(&mf);
    free(evs);
    lnv_fs_watch_destroy(w);
    lnv_context_destroy(ctx);
    tfsw_rm_rf_(root);
}

static void test_symlink_not_followed(void)
{
    LnvContext *ctx = tfsw_ctx_create_(NULL);
    LnvFsWatch *w = NULL;
    LnvFsWatchDesc d = lnv_fs_watch_desc_default();
    LnvFsWatchId id = 0u;
    LnvFsWatchEvent evs[32];
    char root[512], ext_dir[512], link_path[640], ext_file[640];
    bool created_link = false;
    bool saw_ext = false;
    int64_t end;

    if (!tfsw_supported_(ctx)) {
        lnv_context_destroy(ctx);
        return;
    }

    LNV_REQUIRE(tfsw_make_temp_root_(root, sizeof(root), "symr"));
    LNV_REQUIRE(tfsw_make_temp_root_(ext_dir, sizeof(ext_dir), "syme"));
    tfsw_join_(link_path, sizeof(link_path), root, "ext_link");
    tfsw_join_(ext_file, sizeof(ext_file), ext_dir, "secret.txt");

#if defined(_WIN32)
    {
        WCHAR wl[1024], wt[1024];
        if (tfsw_to_wide_(link_path, wl, 1024u) && tfsw_to_wide_(ext_dir, wt, 1024u)) {
            created_link = CreateSymbolicLinkW(wl, wt, SYMBOLIC_LINK_FLAG_DIRECTORY | 0x2u) != FALSE;
        }
    }
#else
    created_link = (symlink(ext_dir, link_path) == 0);
#endif

    if (!created_link) {
        /* Unprivileged Windows hosts may disallow directory symlinks; skip explicitly. */
        lnv_context_destroy(ctx);
        tfsw_rm_rf_(root);
        tfsw_rm_rf_(ext_dir);
        return;
    }

    d.debounce_ms = 20u;
    LNV_CHECK_OK(lnv_fs_watch_create(ctx, &d, &w));
    LNV_CHECK_OK(lnv_fs_watch_add(w, root, LNV_FS_WATCH_RECURSIVE, &id));
    lnv_sleep_ns(40 * LNV_NS_PER_MS);

    LNV_CHECK(tfsw_write_file_(ext_file, "outside", 7u));
    end = lnv_time_now_ns() + 300 * LNV_NS_PER_MS;
    while (lnv_time_now_ns() < end) {
        uint32_t n = 0u, i;
        LNV_CHECK_OK(lnv_fs_watch_poll(w, evs, 32u, &n, NULL));
        for (i = 0; i < n; ++i) {
            if (evs[i].path != NULL && strstr(evs[i].path, "secret.txt") != NULL) {
                saw_ext = true;
            }
        }
        lnv_sleep_ns(10 * LNV_NS_PER_MS);
    }
    LNV_CHECK(!saw_ext);

    lnv_fs_watch_destroy(w);
    lnv_context_destroy(ctx);
    tfsw_rm_rf_(root);
    tfsw_rm_rf_(ext_dir);
}

#if defined(_WIN32)
static void test_win32_long_path(void)
{
    LnvContext *ctx = tfsw_ctx_create_(NULL);
    LnvFsWatch *w = NULL;
    LnvFsWatchDesc d = lnv_fs_watch_desc_default();
    LnvFsWatchId id = 0u;
    LnvFsWatchEvent evs[16];
    char root[512], cur[1024], fp[1024];
    int i;
    bool saw = false;

    LNV_REQUIRE(tfsw_make_temp_root_(root, sizeof(root), "long"));
    (void)snprintf(cur, sizeof(cur), "%s", root);
    for (i = 0; i < 8; ++i) {
        char seg[64], next[1024];
        (void)snprintf(seg, sizeof(seg), "segment_long_dir_name_%02d_padding_xx", i);
        tfsw_join_(next, sizeof(next), cur, seg);
        if (!tfsw_mkdir_(next)) break;
        (void)snprintf(cur, sizeof(cur), "%s", next);
    }
    LNV_CHECK(strlen(cur) > 260u);

    d.debounce_ms = 20u;
    LNV_CHECK_OK(lnv_fs_watch_create(ctx, &d, &w));
    LNV_CHECK_OK(lnv_fs_watch_add(w, cur, 0u, &id));
    tfsw_join_(fp, sizeof(fp), cur, "deep.txt");
    LNV_CHECK(tfsw_write_file_(fp, "deep", 4u));

    if (tfsw_drain_wait_(w, evs, 16u, 500) > 0u) {
        if (evs[0].path != NULL && strcmp(evs[0].path, "deep.txt") == 0) saw = true;
    }
    LNV_CHECK(saw);

    lnv_fs_watch_destroy(w);
    lnv_context_destroy(ctx);
    tfsw_rm_rf_(root);
}
#endif

LNV_TEST_SUITE(platform_fswatch) = {
    {"platform.fswatch.lifecycle_and_errors", test_lifecycle_and_errors},
    {"platform.fswatch.current_state_coalescing", test_current_state_coalescing},
    {"platform.fswatch.basic_events_and_dir_no_modified", test_basic_events_and_dir_no_modified},
    {"platform.fswatch.debounce_and_deadline", test_debounce_and_deadline},
    {"platform.fswatch.editor_safe_save", test_editor_safe_save},
    {"platform.fswatch.overflow_immediate", test_overflow_immediate},
    {"platform.fswatch.root_gone", test_root_gone},
    {"platform.fswatch.idle_zero_wakeup", test_idle_zero_wakeup},
    {"platform.fswatch.concurrent_destroy_200", test_concurrent_destroy_200},
    {"platform.fswatch.oom_fault_injection", test_oom_fault_injection},
    {"platform.fswatch.mass_2000_d0", test_mass_2000_d0},
    {"platform.fswatch.mass_2000_d50", test_mass_2000_d50},
    {"platform.fswatch.mass_2000_d500", test_mass_2000_d500},
    {"platform.fswatch.random_ops_30s", test_random_ops_30s},
    {"platform.fswatch.symlink_not_followed", test_symlink_not_followed},
#if defined(_WIN32)
    {"platform.fswatch.win32_long_path", test_win32_long_path},
#endif
};
LNV_TEST_SUITE_COUNT(platform_fswatch);
