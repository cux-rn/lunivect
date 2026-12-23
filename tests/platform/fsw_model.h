/*
 * Lunivect Platform - reference application and model file system for the LnvFsWatch tests (RFC-0035).
 * SPDX-License-Identifier: MIT
 *
 * FswApp_ keeps a list of files and their contents and changes it by events only, as the header asks for:
 *   CREATED / MODIFIED   the path exists now; a file is read now. The contents of a directory are not listed.
 *   REMOVED              the path and everything below it is forgotten.
 *   RENAMED              the entry and everything below it moves; read again only if MODIFIED is set as well.
 *                        An unknown old path is treated like CREATED.
 *   OVERFLOW             everything is forgotten and the folder is read again.
 *
 * fsw_model_run_ drives the queue of fs_watch.c with a simulated file system: a list of operations, taken from
 * bytes, whose events reach the queue late, and an application that polls and reads in between.
 */
#ifndef LUNIVECT_TESTS_FSW_MODEL_H
#define LUNIVECT_TESTS_FSW_MODEL_H

#include "fs_watch_internal.h"

#include "lunivect/core/context.h"
#include "lunivect/core/time.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FSW_PATH_ 256

typedef struct FswEnt_ {
    char path[FSW_PATH_];
    bool dir;
    int ver;       /* content; -1 = could not be read; 0 for directories */
} FswEnt_;

typedef struct FswList_ {
    FswEnt_ *e;
    int n, cap;
} FswList_;

static bool fsw_below_(const char *p, const char *dir)
{
    size_t l = strlen(dir);
    return strncmp(p, dir, l) == 0 && p[l] == '/';
}

static int fsw_find_(const FswList_ *m, const char *p)
{
    int i;
    for (i = 0; i < m->n; ++i) {
        if (strcmp(m->e[i].path, p) == 0) return i;
    }
    return -1;
}

static void fsw_set_(FswList_ *m, const char *p, bool dir, int ver)
{
    int i = fsw_find_(m, p);
    if (i < 0) {
        if (m->n == m->cap) {
            m->cap = m->cap > 0 ? m->cap * 2 : 64;
            m->e = (FswEnt_ *)realloc(m->e, (size_t)m->cap * sizeof(FswEnt_));
            if (m->e == NULL) abort();
        }
        i = m->n++;
        (void)snprintf(m->e[i].path, sizeof(m->e[i].path), "%s", p);
    }
    m->e[i].dir = dir;
    m->e[i].ver = ver;
}

static void fsw_drop_(FswList_ *m, const char *p, bool itself)
{
    int i = 0;
    while (i < m->n) {
        if ((itself && strcmp(m->e[i].path, p) == 0) || fsw_below_(m->e[i].path, p)) m->e[i] = m->e[--m->n];
        else ++i;
    }
}

static void fsw_move_(FswList_ *m, const char *from, const char *to)
{
    size_t l = strlen(from);
    int i;
    fsw_drop_(m, to, true);
    for (i = 0; i < m->n; ++i) {
        char t[FSW_PATH_];
        if (strcmp(m->e[i].path, from) != 0 && !fsw_below_(m->e[i].path, from)) continue;
        (void)snprintf(t, sizeof(t), "%s%s", to, m->e[i].path + l);
        memcpy(m->e[i].path, t, sizeof(t));
    }
}

/* ==== Reference application ================================================================= */

typedef struct FswApp_ {
    FswList_ m;
    int (*read)(void *user, const char *path);          /* content now, or -1 */
    void (*scan)(void *user, struct FswApp_ *app);      /* fills `m` */
    void *user;
    int overflows, gone, events;
} FswApp_;

static void fsw_app_apply_(FswApp_ *a, const LnvFsWatchEvent *e)
{
    a->events++;
    if ((e->kind & LNV_FS_WATCH_OVERFLOW) != 0u) {
        a->overflows++;
        a->m.n = 0;
        a->scan(a->user, a);
        return;
    }
    if ((e->kind & LNV_FS_WATCH_ROOT_GONE) != 0u) {
        a->gone++;
        a->m.n = 0;
        return;
    }
    if ((e->kind & LNV_FS_WATCH_REMOVED) != 0u) {
        fsw_drop_(&a->m, e->path, true);
        return;
    }
    if ((e->kind & LNV_FS_WATCH_RENAMED) != 0u && fsw_find_(&a->m, e->old_path) >= 0) {
        fsw_move_(&a->m, e->old_path, e->path);
        if ((e->kind & LNV_FS_WATCH_MODIFIED) != 0u) fsw_set_(&a->m, e->path, false, a->read(a->user, e->path));
        return;
    }
    if ((e->kind & (LNV_FS_WATCH_RENAMED | LNV_FS_WATCH_CREATED | LNV_FS_WATCH_MODIFIED)) != 0u) {
        if (e->is_dir != 0u) {
            fsw_set_(&a->m, e->path, true, 0);
        } else {
            fsw_drop_(&a->m, e->path, false);
            fsw_set_(&a->m, e->path, false, a->read(a->user, e->path));
        }
    }
}

/* Number of differences; prints them if `label` is given. */
static int fsw_app_compare_(const FswApp_ *a, const FswList_ *disk, const char *label)
{
    int i, bad = 0;
    for (i = 0; i < disk->n; ++i) {
        const FswEnt_ *d = &disk->e[i];
        int j = fsw_find_(&a->m, d->path);
        if (j >= 0 && a->m.e[j].dir == d->dir && a->m.e[j].ver == d->ver) continue;
        bad++;
        if (label != NULL) {
            if (j < 0) printf("  %s: not known to the application: %s%s\n", label, d->path, d->dir ? "/" : "");
            else printf("  %s: %s is %s %d, the application has %s %d\n", label, d->path, d->dir ? "directory" : "file",
                        d->ver, a->m.e[j].dir ? "directory" : "file", a->m.e[j].ver);
        }
    }
    for (i = 0; i < a->m.n; ++i) {
        if (fsw_find_(disk, a->m.e[i].path) >= 0) continue;
        bad++;
        if (label != NULL) printf("  %s: does not exist: %s%s\n", label, a->m.e[i].path, a->m.e[i].dir ? "/" : "");
    }
    return bad;
}

/* An event as text: the kinds as letters, then the path(s); a directory ends with '/'.
 * C created, M modified, D removed, R renamed (old path first), A attributes, O overflow, G root gone. */
static void fsw_event_text_(const LnvFsWatchEvent *e, char *out, size_t cap)
{
    static const char letters[] = "CMDRAOG";
    char kinds[8];
    size_t n = 0u, b;
    for (b = 0u; b < 7u; ++b) {
        if ((e->kind & (1u << b)) != 0u) kinds[n++] = letters[b];
    }
    kinds[n] = '\0';
    (void)snprintf(out, cap, "%s%s%s%s%s%s%s", kinds,
                   e->old_path != NULL ? " " : "", e->old_path != NULL ? e->old_path : "",
                   e->old_path != NULL && e->is_dir != 0u ? "/" : "", e->path != NULL ? " " : "",
                   e->path != NULL ? e->path : "", e->is_dir != 0u ? "/" : "");
}

static void fsw_print_event_(const LnvFsWatchEvent *e)
{
    char t[2 * FSW_PATH_ + 16];
    fsw_event_text_(e, t, sizeof(t));
    printf("    %s\n", t);
}

/* ==== Model file system for the queue alone ================================================= */

#define FSW_RAW_MAX_ 96

typedef struct FswRaw_ {
    LnvFsWatchKind kind;
    bool dir;
    char path[FSW_PATH_];
    char old_path[FSW_PATH_];
} FswRaw_;

typedef struct FswModel_ {
    LnvFsWatch *w;
    LnvFsWatchId id;
    FswList_ disk;
    FswApp_ app;
    FswRaw_ raw[FSW_RAW_MAX_];    /* reported by the system, not seen by the backend yet */
    int raw_head, raw_n;
    FswList_ todo;                /* directories the backend has to list */
    FswList_ changed;             /* no_types: MODIFIED, if it is a file */
    int next_ver;
    int64_t now;
    bool like_windows;            /* a replaced file is reported, a move between directories is not a rename */
    bool no_types;                /* the system does not say whether something is a directory */
    bool hidden;                  /* LNV_FS_WATCH_IGNORE_HIDDEN */
    bool trace;
} FswModel_;

static bool fsw_is_hidden_(const char *p)
{
    return p[0] == '.' || strstr(p, "/.") != NULL;
}

static int fsw_model_read_(void *user, const char *path)
{
    const FswModel_ *m = (const FswModel_ *)user;
    int i = fsw_find_(&m->disk, path);
    return i >= 0 && !m->disk.e[i].dir ? m->disk.e[i].ver : -1;
}

static void fsw_model_visible_(const FswModel_ *m, FswList_ *out)
{
    int i;
    for (i = 0; i < m->disk.n; ++i) {
        if (m->hidden && fsw_is_hidden_(m->disk.e[i].path)) continue;
        fsw_set_(out, m->disk.e[i].path, m->disk.e[i].dir, m->disk.e[i].ver);
    }
}

static void fsw_model_scan_(void *user, FswApp_ *app)
{
    fsw_model_visible_((const FswModel_ *)user, &app->m);
}

static void fsw_model_raw_(FswModel_ *m, LnvFsWatchKind kind, bool dir, const char *path, const char *old_path)
{
    FswRaw_ *r = &m->raw[(m->raw_head + m->raw_n) % FSW_RAW_MAX_];
    if (m->raw_n == FSW_RAW_MAX_) abort();
    m->raw_n++;
    r->kind = kind;
    r->dir = dir;
    (void)snprintf(r->path, sizeof(r->path), "%s", path);
    (void)snprintf(r->old_path, sizeof(r->old_path), "%s", old_path != NULL ? old_path : "");
    if (m->trace) printf("    system: %x %s %s%s\n", (unsigned)kind, r->old_path, path, dir ? "/" : "");
}

/* The backend sees one more event. */
static void fsw_model_deliver_(FswModel_ *m)
{
    const FswRaw_ *r = &m->raw[m->raw_head];
    const bool rename = (r->kind & LNV_FS_WATCH_RENAMED) != 0u;
    uint32_t is_dir = r->dir ? 1u : 0u;
    LnvFsWatchKind kind = r->kind;
    int i;
    if (m->raw_n == 0) return;
    if (m->no_types) is_dir = LNV_FSW_DIR_UNKNOWN_;
    if (m->no_types && (kind & LNV_FS_WATCH_MODIFIED) != 0u) {
        fsw_set_(&m->changed, r->path, false, 0);
        m->raw_head = (m->raw_head + 1) % FSW_RAW_MAX_;
        m->raw_n--;
        return;
    }
    if (rename) {
        bool above = false;
        for (i = 0; i < m->todo.n; ++i) {
            above = above || strcmp(m->todo.e[i].path, r->old_path) == 0 || fsw_below_(m->todo.e[i].path, r->old_path);
            /* What is inside a directory that was not listed yet is not known to the application. */
            if (fsw_below_(r->old_path, m->todo.e[i].path)) kind |= LNV_FSW_UNSURE_;
            if (m->no_types && strcmp(r->old_path, m->todo.e[i].path) == 0) kind |= LNV_FSW_UNSURE_;
        }
        if (above) fsw_move_(&m->todo, r->old_path, r->path);
        fsw_move_(&m->changed, r->old_path, r->path);
    }
    if ((r->kind & LNV_FS_WATCH_REMOVED) != 0u) {
        fsw_drop_(&m->todo, r->path, true);
        fsw_drop_(&m->changed, r->path, true);
    }
    if (lnv_fsw_push_event_locked_(m->w, m->id, kind, is_dir, false, r->path, strlen(r->path),
                                   rename ? r->old_path : NULL, rename ? strlen(r->old_path) : 0u, m->now)) {
        fsw_set_(&m->todo, r->path, true, 0);
    }
    m->raw_head = (m->raw_head + 1) % FSW_RAW_MAX_;
    m->raw_n--;
}

static void fsw_model_push_(FswModel_ *m, bool dir, const char *path)
{
    if (m->trace) printf("    listed: %s%s\n", path, dir ? "/" : "");
    if (!m->hidden || !fsw_is_hidden_(path)) {
        (void)lnv_fsw_push_event_locked_(m->w, m->id, LNV_FS_WATCH_CREATED, dir ? 1u : 0u, false,
                                         path, strlen(path), NULL, 0u, m->now);
    }
}

/* The backend has caught up with the system: lists the new directories. */
static void fsw_model_list_(FswModel_ *m)
{
    int i, k;
    if (m->raw_n > 0) return;
    for (i = 0; i < m->changed.n; ++i) {
        const char *p = m->changed.e[i].path;
        int at = fsw_find_(&m->disk, p);
        if (at < 0 || m->disk.e[at].dir) continue;
        (void)lnv_fsw_push_event_locked_(m->w, m->id, LNV_FS_WATCH_MODIFIED, 0u, false, p, strlen(p), NULL, 0u, m->now);
    }
    m->changed.n = 0;
    for (i = 0; i < m->todo.n; ++i) {
        const char *top = m->todo.e[i].path;
        int at = fsw_find_(&m->disk, top);
        if (at < 0 || !m->disk.e[at].dir) continue;
        if (m->no_types) fsw_model_push_(m, true, top);
        for (k = 0; k < m->disk.n; ++k) {
            if (fsw_below_(m->disk.e[k].path, top)) fsw_model_push_(m, m->disk.e[k].dir, m->disk.e[k].path);
        }
    }
    m->todo.n = 0;
}

static void fsw_model_poll_(FswModel_ *m, uint32_t max, bool in_future)
{
    LnvFsWatchEvent ev[256];
    uint32_t n = 0u, i;
    int64_t deadline = 0;
    if (max > 256u) max = 256u;
    lnv_mutex_unlock(&m->w->mu);
    do {
        const int64_t now = in_future ? m->now + 60 * LNV_NS_PER_SEC : m->now;
        if (lnv_fsw_poll_at_(m->w, ev, max, &n, &deadline, now) != LNV_OK) abort();
        for (i = 0; i < n; ++i) {
            if (m->trace) fsw_print_event_(&ev[i]);
            fsw_app_apply_(&m->app, &ev[i]);
        }
    } while (max > 0u && n == max && in_future);
    lnv_mutex_lock(&m->w->mu);
}

static void fsw_model_remove_tree_(FswModel_ *m, const char *path, bool dir)
{
    int i;
    /* Children first, as every system reports it. */
    for (;;) {
        int last = -1;
        for (i = 0; i < m->disk.n; ++i) {
            if (!dir || !fsw_below_(m->disk.e[i].path, path)) continue;
            if (last < 0 || strlen(m->disk.e[i].path) > strlen(m->disk.e[last].path)) last = i;
        }
        if (last < 0 || m->raw_n > FSW_RAW_MAX_ - 8) break;
        fsw_model_raw_(m, LNV_FS_WATCH_REMOVED, m->disk.e[last].dir, m->disk.e[last].path, NULL);
        m->disk.e[last] = m->disk.e[--m->disk.n];
    }
    fsw_drop_(&m->disk, path, true);
    fsw_model_raw_(m, LNV_FS_WATCH_REMOVED, dir, path, NULL);
}

static bool fsw_same_parent_(const char *a, const char *b)
{
    const char *sa = strrchr(a, '/'), *sb = strrchr(b, '/');
    size_t la = sa != NULL ? (size_t)(sa - a) : 0u, lb = sb != NULL ? (size_t)(sb - b) : 0u;
    return la == lb && strncmp(a, b, la) == 0;
}

static void fsw_model_rename_(FswModel_ *m, const char *from, const char *to)
{
    int f = fsw_find_(&m->disk, from), t = fsw_find_(&m->disk, to);
    bool dir;
    if (f < 0 || strcmp(from, to) == 0 || fsw_below_(to, from)) return;
    dir = m->disk.e[f].dir;
    if (t >= 0 && (dir || m->disk.e[t].dir)) return;
    if (m->like_windows && t >= 0) fsw_model_raw_(m, LNV_FS_WATCH_REMOVED, false, to, NULL);
    fsw_move_(&m->disk, from, to);
    if (m->like_windows && !fsw_same_parent_(from, to)) {
        fsw_model_raw_(m, LNV_FS_WATCH_REMOVED, dir, from, NULL);
        fsw_model_raw_(m, LNV_FS_WATCH_CREATED, dir, to, NULL);
    } else {
        fsw_model_raw_(m, LNV_FS_WATCH_RENAMED, dir, to, from);
    }
}

typedef struct FswBytes_ {
    const uint8_t *p;
    size_t n, at;
} FswBytes_;

static uint32_t fsw_byte_(FswBytes_ *b)
{
    return b->at < b->n ? (uint32_t)b->p[b->at++] : 0u;
}

/* A path below a directory that exists (or the root); short names, so that they are used again and again. */
static bool fsw_model_path_(FswModel_ *m, FswBytes_ *b, char *out)
{
    static const char *const names[] = {"a", "b", "c", "d", "e", "ab", ".h", ".t"};
    uint32_t v = fsw_byte_(b), k = fsw_byte_(b);
    int i, dirs = 0, pick;
    const char *name = names[v % (m->hidden ? 8u : 6u)];
    for (i = 0; i < m->disk.n; ++i) dirs += m->disk.e[i].dir ? 1 : 0;
    pick = (int)(k % (uint32_t)(dirs + 1));
    if (pick == 0) {
        (void)snprintf(out, FSW_PATH_, "%s", name);
        return true;
    }
    for (i = 0; i < m->disk.n; ++i) {
        if (m->disk.e[i].dir && --pick == 0) {
            if (strlen(m->disk.e[i].path) > 40u) return false;
            (void)snprintf(out, FSW_PATH_, "%.40s/%s", m->disk.e[i].path, name);
            return true;
        }
    }
    return false;
}

static bool fsw_model_existing_(const FswModel_ *m, FswBytes_ *b, char *out)
{
    if (m->disk.n == 0) return false;
    (void)snprintf(out, FSW_PATH_, "%s", m->disk.e[fsw_byte_(b) % (uint32_t)m->disk.n].path);
    return true;
}

static void fsw_model_write_(FswModel_ *m, const char *path)
{
    int i = fsw_find_(&m->disk, path);
    if (i >= 0 && m->disk.e[i].dir) return;
    if (i < 0) fsw_model_raw_(m, LNV_FS_WATCH_CREATED, false, path, NULL);
    fsw_set_(&m->disk, path, false, m->next_ver++);
    fsw_model_raw_(m, LNV_FS_WATCH_MODIFIED, false, path, NULL);
}

static void fsw_model_mkdir_(FswModel_ *m, const char *path)
{
    if (fsw_find_(&m->disk, path) >= 0 || m->disk.n > 40) return;
    fsw_set_(&m->disk, path, true, 0);
    fsw_model_raw_(m, LNV_FS_WATCH_CREATED, true, path, NULL);
}

static void fsw_model_step_(FswModel_ *m, FswBytes_ *b)
{
    char p[FSW_PATH_], q[FSW_PATH_];
    uint32_t op = fsw_byte_(b) % 24u;
    while (m->raw_n > FSW_RAW_MAX_ - 16) fsw_model_deliver_(m);
    if (op < 4u) {                                           /* write a file */
        if (fsw_model_path_(m, b, p)) fsw_model_write_(m, p);
    } else if (op < 6u) {
        if (fsw_model_path_(m, b, p)) fsw_model_mkdir_(m, p);
    } else if (op < 8u) {                                    /* remove */
        if (fsw_model_existing_(m, b, p)) fsw_model_remove_tree_(m, p, m->disk.e[fsw_find_(&m->disk, p)].dir);
    } else if (op < 12u) {                                   /* rename */
        if (fsw_model_existing_(m, b, p) && fsw_model_path_(m, b, q)) fsw_model_rename_(m, p, q);
    } else if (op == 12u) {                                  /* a directory arrives with its contents */
        if (fsw_model_path_(m, b, p) && fsw_find_(&m->disk, p) < 0 && m->disk.n < 40) {
            fsw_set_(&m->disk, p, true, 0);
            (void)snprintf(q, sizeof(q), "%.100s/a", p);
            fsw_set_(&m->disk, q, false, m->next_ver++);
            (void)snprintf(q, sizeof(q), "%.100s/s", p);
            fsw_set_(&m->disk, q, true, 0);
            (void)snprintf(q, sizeof(q), "%.100s/s/b", p);
            fsw_set_(&m->disk, q, false, m->next_ver++);
            fsw_model_raw_(m, LNV_FS_WATCH_CREATED, true, p, NULL);
        }
    } else if (op == 13u) {                                  /* leaves with its contents */
        if (fsw_model_existing_(m, b, p)) {
            bool dir = m->disk.e[fsw_find_(&m->disk, p)].dir;
            fsw_drop_(&m->disk, p, true);
            fsw_model_raw_(m, LNV_FS_WATCH_REMOVED, dir, p, NULL);
        }
    } else if (op == 14u) {                                  /* a file arrives, maybe over another one */
        if (fsw_model_path_(m, b, p)) {
            int i = fsw_find_(&m->disk, p);
            if (i < 0 || !m->disk.e[i].dir) {
                if (m->like_windows && i >= 0) fsw_model_raw_(m, LNV_FS_WATCH_REMOVED, false, p, NULL);
                fsw_set_(&m->disk, p, false, m->next_ver++);
                fsw_model_raw_(m, m->like_windows ? LNV_FS_WATCH_CREATED : LNV_FS_WATCH_MODIFIED, false, p, NULL);
            }
        }
    } else if (op == 15u) {                                  /* safe save */
        if (fsw_model_path_(m, b, p)) {
            int i = fsw_find_(&m->disk, p);
            (void)snprintf(q, sizeof(q), "%.100s.tmp", p);
            if (i < 0 || !m->disk.e[i].dir) {
                fsw_model_write_(m, q);
                fsw_model_rename_(m, q, p);
            }
        }
    } else if (op < 19u) {                                   /* the backend works through its events */
        uint32_t n = 1u + fsw_byte_(b) % 6u;
        while (n-- > 0u && m->raw_n > 0) fsw_model_deliver_(m);
        if (op == 18u) fsw_model_list_(m);
    } else if (op == 19u) {
        m->now += (int64_t)(fsw_byte_(b) % 40u) * LNV_NS_PER_MS;
    } else if (op < 23u) {                                   /* the application polls and reads */
        fsw_model_poll_(m, 1u + fsw_byte_(b) % 16u, op == 22u);
    } else {                                                 /* the backend has caught up */
        uint32_t seq = 0u;
        bool wanted = lnv_fsw_barrier_wanted_locked_(m->w, &seq);
        while (m->raw_n > 0) fsw_model_deliver_(m);
        fsw_model_list_(m);
        if (wanted) (void)lnv_fsw_barrier_reached_locked_(m->w, seq);
    }
}

/* Returns the number of differences between the application and the model at the end, or -1 where LnvFsWatch is not
 * supported. The first byte selects the variant. */
static int fsw_model_run_(LnvContext *ctx, const uint8_t *data, size_t size, bool trace, int *out_overflows)
{
    FswModel_ *m;
    FswBytes_ b;
    LnvFsWatchDesc d = lnv_fs_watch_desc_default();
    FswList_ visible;
    uint32_t mode;
    int bad;

    b.p = data;
    b.n = size;
    b.at = 0u;
    mode = fsw_byte_(&b);
    m = (FswModel_ *)calloc(1u, sizeof(*m));
    if (m == NULL) return 0;
    d.debounce_ms = (mode & 1u) != 0u ? 50u : 0u;
    d.max_queue_events = (mode & 2u) != 0u ? 64u : 1024u;
    if (lnv_fs_watch_create(ctx, &d, &m->w) != LNV_OK) {
        free(m);
        return -1;
    }
    m->like_windows = (mode & (4u | 16u)) != 0u;
    m->hidden = (mode & 8u) != 0u;
    m->no_types = (mode & 16u) != 0u;
    m->trace = trace;
    m->next_ver = 1;
    m->now = 1000 * LNV_NS_PER_SEC;
    m->id = 1u;
    m->app.read = fsw_model_read_;
    m->app.scan = fsw_model_scan_;
    m->app.user = m;
    m->w->has_renames = true;

    lnv_mutex_lock(&m->w->mu);
    /* Some contents before the watch starts. */
    fsw_model_mkdir_(m, "d");
    fsw_model_mkdir_(m, "d/a");
    fsw_model_write_(m, "a");
    fsw_model_write_(m, "b");
    fsw_model_write_(m, "d/b");
    fsw_model_write_(m, "d/a/c");
    m->raw_n = 0;
    m->w->roots[0].id = m->id;
    m->w->roots[0].in_use = true;
    m->w->roots[0].active = true;
    m->w->roots[0].rescanning = true;
    m->w->roots[0].flags = LNV_FS_WATCH_RECURSIVE | (m->hidden ? LNV_FS_WATCH_IGNORE_HIDDEN : 0u);
    fsw_model_scan_(m, &m->app);

    while (b.at < b.n) fsw_model_step_(m, &b);

    while (m->raw_n > 0) fsw_model_deliver_(m);
    fsw_model_list_(m);
    fsw_model_poll_(m, 256u, true);
    if (m->w->live_count != 0u) abort();
    lnv_mutex_unlock(&m->w->mu);

    memset(&visible, 0, sizeof(visible));
    fsw_model_visible_(m, &visible);
    bad = fsw_app_compare_(&m->app, &visible, trace ? "model" : NULL);
    if (out_overflows != NULL) *out_overflows += m->app.overflows;
    m->w->roots[0].in_use = false;
    lnv_fs_watch_destroy(m->w);
    free(visible.e);
    free(m->disk.e);
    free(m->todo.e);
    free(m->changed.e);
    free(m->app.m.e);
    free(m);
    return bad;
}

#endif /* LUNIVECT_TESTS_FSW_MODEL_H */
