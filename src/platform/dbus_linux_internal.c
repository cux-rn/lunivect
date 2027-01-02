/*
 * Lunivect Platform - shared async Linux D-Bus worker (RFC-0026 §6.1, RFC-0031 §3).
 * SPDX-License-Identifier: MIT
 *
 * Loads libdbus-1.so.3 via dlopen() at runtime with zero link-time or header dependency.
 * Never calls dbus_shutdown(), never dlclose()s libdbus, and disables exit-on-disconnect
 * so desktop/bus teardown cannot kill the host process.
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1
#endif
#include "dbus_linux_internal.h"

#if defined(__linux__) && !defined(__ANDROID__)

#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#if defined(LNV_PLATFORM_HAS_SDL3)
#  include <SDL3/SDL.h>
#endif

typedef struct LnvDBusTaskNode_ {
    LnvDBusTaskFn_ fn;
    LnvDBusTaskFreeFn_ free_fn;
    void *ctx;
    struct LnvDBusTaskNode_ *next;
} LnvDBusTaskNode_;

typedef struct LnvDBusMsgNode_ {
    LnvDBusMessage_ *msg;
    struct LnvDBusMsgNode_ *next;
} LnvDBusMsgNode_;

struct LnvLinuxDBus_ {
    LnvContext *ctx;
    const LnvAllocator *allocator;
    LnvDBusApi_ api;
    LnvDBusConnection_ *conn;
    char *addr;
    size_t addr_alloc;
    uint32_t wake_type;
    int wake_pipe[2];
    int default_timeout_ms;
    bool external_conn;
    bool conn_broken;
    bool has_mu;
    bool has_cb_done;
    bool task_cap_warned;
    bool woken_in_call;     /* worker only: a waiting call took a wake-up that was meant for the loop */
    LnvThread *thread;
    LnvMutex mu;
    LnvCondVar cb_done;
    LnvAtomicU32 stop;
    LnvAtomicU32 state; /* LnvDBusConnState_ */
    LnvAtomicU64 worker_tid;
    LnvDBusClientHooks_ clients[2];
    uint32_t client_gen[2];
    uint32_t in_cb[2];
    LnvDBusTaskNode_ *task_head;
    LnvDBusTaskNode_ *task_tail;
    uint32_t task_count;
    /* Worker-only list of non-reply messages received during lnv_linux_dbus_call_. */
    LnvDBusMsgNode_ *pending_head;
    LnvDBusMsgNode_ *pending_tail;
    uint32_t pending_count;
};

static void lnv_dbus_drain_wake_pipe_(LnvLinuxDBus_ *bus)
{
    unsigned char buf[64];
    if (bus->wake_pipe[0] < 0) return;
    while (read(bus->wake_pipe[0], buf, sizeof(buf)) > 0) {
    }
}

/* Any program on the bus can send to this one while a call waits for its answer. No client needs so many at once; what comes on top
 * of them is dropped. */
#define LNV_DBUS_MAX_PENDING_ 1024u

static void lnv_dbus_push_pending_msg_(LnvLinuxDBus_ *bus, LnvDBusMessage_ *msg)
{
    LnvDBusMsgNode_ *n = NULL;
    if (bus->pending_count < LNV_DBUS_MAX_PENDING_) {
        n = (LnvDBusMsgNode_ *)lnv_alloc(bus->allocator, sizeof(*n), LNV_ALIGNOF(LnvDBusMsgNode_));
    }
    if (n == NULL) {
        bus->api.msg_unref(msg);
        return;
    }
    n->msg = msg;
    n->next = NULL;
    if (bus->pending_tail != NULL) bus->pending_tail->next = n;
    else bus->pending_head = n;
    bus->pending_tail = n;
    bus->pending_count++;
}

static LnvDBusMessage_ *lnv_dbus_pop_pending_msg_(LnvLinuxDBus_ *bus)
{
    LnvDBusMsgNode_ *n = bus->pending_head;
    LnvDBusMessage_ *m;
    if (n == NULL) return NULL;
    bus->pending_head = n->next;
    if (bus->pending_head == NULL) bus->pending_tail = NULL;
    bus->pending_count--;
    m = n->msg;
    lnv_free(bus->allocator, n, sizeof(*n), LNV_ALIGNOF(LnvDBusMsgNode_));
    return m;
}

static void lnv_dbus_free_pending_msgs_(LnvLinuxDBus_ *bus)
{
    LnvDBusMessage_ *m;
    while ((m = lnv_dbus_pop_pending_msg_(bus)) != NULL) {
        if (bus->api.msg_unref != NULL) bus->api.msg_unref(m);
    }
}

static bool lnv_dbus_enter_slot_(LnvLinuxDBus_ *bus, uint32_t slot,
                                 LnvDBusClientHooks_ *out_h, uint32_t *out_gen)
{
    lnv_mutex_lock(&bus->mu);
    *out_h = bus->clients[slot];
    if (out_gen != NULL) *out_gen = bus->client_gen[slot];
    if (out_h->on_ready != NULL || out_h->on_message != NULL ||
        out_h->next_wait_ms != NULL || out_h->on_timeout != NULL ||
        out_h->on_shutdown != NULL) {
        bus->in_cb[slot]++;
        lnv_mutex_unlock(&bus->mu);
        return true;
    }
    lnv_mutex_unlock(&bus->mu);
    return false;
}

static void lnv_dbus_leave_slot_(LnvLinuxDBus_ *bus, uint32_t slot)
{
    lnv_mutex_lock(&bus->mu);
    if (bus->in_cb[slot] > 0u) {
        bus->in_cb[slot]--;
        if (bus->in_cb[slot] == 0u && bus->has_cb_done) {
            lnv_cond_broadcast(&bus->cb_done);
        }
    }
    lnv_mutex_unlock(&bus->mu);
}

static void lnv_dbus_dispatch_msg_(LnvLinuxDBus_ *bus, LnvDBusMessage_ *msg)
{
    uint32_t i;
    for (i = 0u; i < 2u; ++i) {
        LnvDBusClientHooks_ h;
        if (lnv_dbus_enter_slot_(bus, i, &h, NULL)) {
            if (h.on_message != NULL) h.on_message(bus, h.ctx, msg);
            lnv_dbus_leave_slot_(bus, i);
        }
    }
    bus->api.msg_unref(msg);
}

static void lnv_dbus_run_tasks_(LnvLinuxDBus_ *bus)
{
    for (;;) {
        LnvDBusTaskNode_ *t;
        lnv_mutex_lock(&bus->mu);
        t = bus->task_head;
        if (t != NULL) {
            bus->task_head = t->next;
            if (bus->task_head == NULL) bus->task_tail = NULL;
            if (bus->task_count > 0u) bus->task_count--;
        }
        lnv_mutex_unlock(&bus->mu);
        if (t == NULL) break;
        if (t->fn != NULL) t->fn(bus, t->ctx);
        if (t->free_fn != NULL) t->free_fn(bus->allocator, t->ctx);
        lnv_free(bus->allocator, t, sizeof(*t), LNV_ALIGNOF(LnvDBusTaskNode_));
    }
}

static void lnv_dbus_free_tasks_(LnvLinuxDBus_ *bus)
{
    LnvDBusTaskNode_ *t;
    lnv_mutex_lock(&bus->mu);
    t = bus->task_head;
    bus->task_head = NULL;
    bus->task_tail = NULL;
    bus->task_count = 0u;
    lnv_mutex_unlock(&bus->mu);
    while (t != NULL) {
        LnvDBusTaskNode_ *next = t->next;
        if (t->free_fn != NULL) t->free_fn(bus->allocator, t->ctx);
        lnv_free(bus->allocator, t, sizeof(*t), LNV_ALIGNOF(LnvDBusTaskNode_));
        t = next;
    }
}

static bool lnv_dbus_wait_stopping_(void *ctx)
{
    return lnv_linux_dbus_stopping_((const LnvLinuxDBus_ *)ctx);
}

static void lnv_dbus_wait_on_wake_(void *ctx)
{
    LnvLinuxDBus_ *bus = (LnvLinuxDBus_ *)ctx;
    lnv_dbus_drain_wake_pipe_(bus);
    bus->woken_in_call = true;
}

static void lnv_dbus_wait_on_other_msg_(void *ctx, LnvDBusMessage_ *msg)
{
    lnv_dbus_push_pending_msg_((LnvLinuxDBus_ *)ctx, msg);
}

static LnvDBusWaitOps_ lnv_dbus_make_wait_ops_(LnvLinuxDBus_ *bus)
{
    LnvDBusWaitOps_ ops;
    ops.wake_fd = bus->wake_pipe[0];
    ops.ctx = bus;
    ops.is_stopping = lnv_dbus_wait_stopping_;
    ops.on_wake = lnv_dbus_wait_on_wake_;
    ops.on_other_msg = lnv_dbus_wait_on_other_msg_;
    return ops;
}

static bool lnv_dbus_connect_async_(LnvLinuxDBus_ *bus)
{
    LnvDBusWaitOps_ ops = lnv_dbus_make_wait_ops_(bus);
    int64_t deadline_ns = lnv_time_now_ns() + (int64_t)LNV_DBUS_HANDSHAKE_TIMEOUT_MS_ * 1000000ll;
    bus->conn = lnv_dbus_client_connect_(&bus->api, bus->addr, deadline_ns, &ops, &bus->conn_broken);
    return bus->conn != NULL;
}

static void lnv_dbus_worker_thread_(void *arg)
{
    LnvLinuxDBus_ *bus = (LnvLinuxDBus_ *)arg;
    uint32_t seen_gen[2] = {0u, 0u};
    int dbus_fd = -1;
    uint32_t i;

    lnv_atomic_store_u64(&bus->worker_tid, (uint64_t)(uintptr_t)pthread_self(), LNV_ORDER_RELEASE);

    if (!bus->external_conn) {
        if (!lnv_dbus_connect_async_(bus)) {
            if (bus->conn != NULL) {
                bus->api.conn_close(bus->conn);
                bus->api.conn_unref(bus->conn);
                bus->conn = NULL;
            }
            lnv_atomic_store_u32(&bus->state, (uint32_t)LNV_DBUS_STATE_FAILED_, LNV_ORDER_RELEASE);
            if (!lnv_linux_dbus_stopping_(bus)) lnv_dbus_run_tasks_(bus);
            goto done;
        }
    }

    if (lnv_linux_dbus_stopping_(bus)) goto done;
    lnv_atomic_store_u32(&bus->state, (uint32_t)LNV_DBUS_STATE_READY_, LNV_ORDER_RELEASE);

    if (!bus->conn_broken && bus->conn != NULL && bus->api.conn_get_unix_fd != NULL) {
        (void)bus->api.conn_get_unix_fd(bus->conn, &dbus_fd);
    }

    while (!bus->conn_broken && !lnv_linux_dbus_stopping_(bus)) {
        LnvDBusMessage_ *m;
        struct pollfd fds[2];
        int nfd = 0;
        int wait_ms = -1;
        int prc;

        bus->woken_in_call = false;
        for (i = 0u; i < 2u && !lnv_linux_dbus_stopping_(bus); ++i) {
            LnvDBusClientHooks_ h;
            uint32_t g = 0u;
            if (lnv_dbus_enter_slot_(bus, i, &h, &g)) {
                if (g != seen_gen[i]) {
                    seen_gen[i] = g;
                    if (h.on_ready != NULL) h.on_ready(bus, h.ctx);
                }
                lnv_dbus_leave_slot_(bus, i);
            }
        }
        if (lnv_linux_dbus_stopping_(bus)) break;

        lnv_dbus_run_tasks_(bus);
        if (lnv_linux_dbus_stopping_(bus)) break;

        while (!lnv_linux_dbus_stopping_(bus) && (m = lnv_dbus_pop_pending_msg_(bus)) != NULL) {
            lnv_dbus_dispatch_msg_(bus, m);
        }
        if (lnv_linux_dbus_stopping_(bus)) break;

        if (!bus->api.conn_read_write(bus->conn, 0)) {
            bus->conn_broken = true;
            break;
        }
        while (!lnv_linux_dbus_stopping_(bus) && (m = bus->api.conn_pop_message(bus->conn)) != NULL) {
            lnv_dbus_dispatch_msg_(bus, m);
        }
        if (lnv_linux_dbus_stopping_(bus)) break;
        /* A handler above may have made a call of its own. While it waited, it emptied the pipe and put messages aside: what came in
           that way is done now, no one will wake this thread for it again (KI-2413). */
        if (bus->woken_in_call || bus->pending_head != NULL) continue;

        for (i = 0u; i < 2u; ++i) {
            LnvDBusClientHooks_ h;
            if (lnv_dbus_enter_slot_(bus, i, &h, NULL)) {
                if (h.next_wait_ms != NULL) {
                    int w = h.next_wait_ms(bus, h.ctx);
                    if (w >= 0 && (wait_ms < 0 || w < wait_ms)) wait_ms = w;
                }
                lnv_dbus_leave_slot_(bus, i);
            }
        }
        if (dbus_fd < 0 && (wait_ms < 0 || wait_ms > 50)) wait_ms = 50;

        fds[nfd].fd = bus->wake_pipe[0];
        fds[nfd].events = POLLIN;
        fds[nfd].revents = 0;
        nfd++;
        if (dbus_fd >= 0) {
            short ev = POLLIN;
            if (bus->api.conn_has_messages_to_send != NULL && bus->api.conn_has_messages_to_send(bus->conn)) {
                ev |= POLLOUT;
            }
            fds[nfd].fd = dbus_fd;
            fds[nfd].events = ev;
            fds[nfd].revents = 0;
            nfd++;
        }
        prc = poll(fds, (nfds_t)nfd, wait_ms);
        if (lnv_linux_dbus_stopping_(bus)) break;
        if (prc < 0) continue;
        /* Check peer disconnect / POLLNVAL BEFORE wake pipe so simultaneous wake cannot mask death. */
        if (dbus_fd >= 0 && (fds[1].revents & (POLLHUP | POLLERR | POLLNVAL)) != 0) {
            bus->conn_broken = true;
            break;
        }
        if ((fds[0].revents & POLLNVAL) != 0) {
            bus->conn_broken = true;
            break;
        }
        if ((fds[0].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
            lnv_dbus_drain_wake_pipe_(bus);
            continue;
        }
        if (prc == 0) {
            for (i = 0u; i < 2u && !lnv_linux_dbus_stopping_(bus); ++i) {
                LnvDBusClientHooks_ h;
                if (lnv_dbus_enter_slot_(bus, i, &h, NULL)) {
                    if (h.on_timeout != NULL) h.on_timeout(bus, h.ctx);
                    lnv_dbus_leave_slot_(bus, i);
                }
            }
        }
    }

done:
    /* Mark FAILED under bus->mu so post_task_ atomically rejects and frees new tasks. */
    lnv_mutex_lock(&bus->mu);
    lnv_atomic_store_u32(&bus->state, (uint32_t)LNV_DBUS_STATE_FAILED_, LNV_ORDER_RELEASE);
    lnv_mutex_unlock(&bus->mu);
    if (bus->conn_broken || bus->conn == NULL) {
        lnv_dbus_free_tasks_(bus);
    } else {
        /* Run queued cleanup tasks (e.g. async MPRIS unregister/rmdir) before closing connection. */
        lnv_dbus_run_tasks_(bus);
    }
    for (i = 0u; i < 2u; ++i) {
        LnvDBusClientHooks_ h;
        if (lnv_dbus_enter_slot_(bus, i, &h, NULL)) {
            if (h.on_shutdown != NULL) h.on_shutdown(bus, h.ctx);
            lnv_dbus_leave_slot_(bus, i);
        }
    }
    lnv_dbus_free_tasks_(bus);
    lnv_dbus_free_pending_msgs_(bus);
    if (!bus->external_conn && bus->conn != NULL) {
        bus->api.conn_close(bus->conn);
        bus->api.conn_unref(bus->conn);
        bus->conn = NULL;
    }
}

LnvLinuxDBus_ *lnv_linux_dbus_create_(LnvPlatform *p, uint32_t wake_type)
{
    char addr_buf[PATH_MAX * 3u + 32u];
    char *addr;
    size_t addr_alloc = 0u;
    const LnvDBusApi_ *api;
    LnvLinuxDBus_ *bus;
    int fl;

    if (p == NULL) return NULL;
    if (!lnv_dbus_client_session_addr_(addr_buf, sizeof(addr_buf))) return NULL;
    api = lnv_dbus_client_api_();
    if (api == NULL) return NULL;
    addr_alloc = strlen(addr_buf) + 1u;
    addr = (char *)lnv_alloc(p->allocator, addr_alloc, 1u);
    if (addr == NULL) return NULL;
    memcpy(addr, addr_buf, addr_alloc);
    bus = (LnvLinuxDBus_ *)lnv_alloc(p->allocator, sizeof(*bus), LNV_ALIGNOF(LnvLinuxDBus_));
    if (bus == NULL) {
        lnv_free(p->allocator, addr, addr_alloc, 1u);
        return NULL;
    }
    memset(bus, 0, sizeof(*bus));
    bus->ctx = p->ctx;
    bus->allocator = p->allocator;
    bus->api = *api;
    bus->addr = addr;
    bus->addr_alloc = addr_alloc;
    bus->wake_type = wake_type;
    bus->wake_pipe[0] = -1;
    bus->wake_pipe[1] = -1;
    bus->default_timeout_ms = LNV_DBUS_TIMEOUT_MS_;
    if (lnv_mutex_init(&bus->mu) != LNV_OK) {
        lnv_free(p->allocator, addr, addr_alloc, 1u);
        lnv_free(p->allocator, bus, sizeof(*bus), LNV_ALIGNOF(LnvLinuxDBus_));
        return NULL;
    }
    bus->has_mu = true;
    if (lnv_cond_init(&bus->cb_done) != LNV_OK) {
        lnv_mutex_destroy(&bus->mu);
        lnv_free(p->allocator, addr, addr_alloc, 1u);
        lnv_free(p->allocator, bus, sizeof(*bus), LNV_ALIGNOF(LnvLinuxDBus_));
        return NULL;
    }
    bus->has_cb_done = true;
    if (pipe2(bus->wake_pipe, O_CLOEXEC) != 0) {
        lnv_cond_destroy(&bus->cb_done);
        lnv_mutex_destroy(&bus->mu);
        lnv_free(p->allocator, addr, addr_alloc, 1u);
        lnv_free(p->allocator, bus, sizeof(*bus), LNV_ALIGNOF(LnvLinuxDBus_));
        return NULL;
    }
    fl = fcntl(bus->wake_pipe[0], F_GETFL, 0);
    if (fl >= 0) (void)fcntl(bus->wake_pipe[0], F_SETFL, fl | O_NONBLOCK);
    fl = fcntl(bus->wake_pipe[1], F_GETFL, 0);
    if (fl >= 0) (void)fcntl(bus->wake_pipe[1], F_SETFL, fl | O_NONBLOCK);
    if (lnv_thread_create(p->allocator, lnv_dbus_worker_thread_, bus, "lnv-dbus", &bus->thread) != LNV_OK) {
        close(bus->wake_pipe[0]);
        close(bus->wake_pipe[1]);
        lnv_cond_destroy(&bus->cb_done);
        lnv_mutex_destroy(&bus->mu);
        lnv_free(p->allocator, addr, addr_alloc, 1u);
        lnv_free(p->allocator, bus, sizeof(*bus), LNV_ALIGNOF(LnvLinuxDBus_));
        return NULL;
    }
    return bus;
}

void lnv_linux_dbus_destroy_(LnvPlatform *p, LnvLinuxDBus_ *bus)
{
    const LnvAllocator *a;
    if (bus == NULL) return;
    a = p != NULL ? p->allocator : bus->allocator;
    lnv_atomic_store_u32(&bus->stop, 1u, LNV_ORDER_RELEASE);
    lnv_linux_dbus_wake_(bus);
    if (bus->thread != NULL) {
        lnv_thread_join(bus->thread);
        bus->thread = NULL;
    }
    lnv_dbus_free_tasks_(bus);
    lnv_dbus_free_pending_msgs_(bus);
    if (bus->addr != NULL) {
        lnv_free(a, bus->addr, bus->addr_alloc, 1u);
        bus->addr = NULL;
        bus->addr_alloc = 0u;
    }
    if (bus->wake_pipe[0] >= 0) close(bus->wake_pipe[0]);
    if (bus->wake_pipe[1] >= 0) close(bus->wake_pipe[1]);
    if (bus->has_cb_done) lnv_cond_destroy(&bus->cb_done);
    if (bus->has_mu) lnv_mutex_destroy(&bus->mu);
    /* Intentionally keep libdbus-1.so.3 loaded to avoid dlclose TLS/atexit crashes. */
    lnv_free(a, bus, sizeof(*bus), LNV_ALIGNOF(LnvLinuxDBus_));
}

void lnv_linux_dbus_set_client_(LnvLinuxDBus_ *bus, uint32_t slot, const LnvDBusClientHooks_ *hooks)
{
    if (bus == NULL || slot >= 2u || hooks == NULL) return;
    lnv_mutex_lock(&bus->mu);
    bus->clients[slot] = *hooks;
    bus->client_gen[slot]++;
    lnv_mutex_unlock(&bus->mu);
    lnv_linux_dbus_wake_(bus);
}

void lnv_linux_dbus_clear_client_(LnvLinuxDBus_ *bus, uint32_t slot)
{
    uint64_t self_tid;
    if (bus == NULL || slot >= 2u) return;
    self_tid = (uint64_t)(uintptr_t)pthread_self();
    lnv_mutex_lock(&bus->mu);
    memset(&bus->clients[slot], 0, sizeof(bus->clients[slot]));
    while (bus->in_cb[slot] > 0u &&
           lnv_atomic_load_u64(&bus->worker_tid, LNV_ORDER_ACQUIRE) != self_tid) {
        lnv_cond_wait(&bus->cb_done, &bus->mu);
    }
    lnv_mutex_unlock(&bus->mu);
}

void lnv_linux_dbus_wake_(LnvLinuxDBus_ *bus)
{
    if (bus != NULL && bus->wake_pipe[1] >= 0) {
        unsigned char b = 1u;
        ssize_t wr = write(bus->wake_pipe[1], &b, 1u);
        (void)wr;
    }
}

void lnv_linux_dbus_wake_owner_(const LnvLinuxDBus_ *bus)
{
#if defined(LNV_PLATFORM_HAS_SDL3)
    if (bus != NULL && bus->wake_type != 0u && !lnv_linux_dbus_stopping_(bus)) {
        SDL_Event e;
        SDL_zero(e);
        e.type = bus->wake_type;
        (void)SDL_PushEvent(&e);
    }
#else
    LNV_UNUSED(bus);
#endif
}

/* Bounded async task queue (LNV_DBUS_MAX_TASKS_ = 256, KI-1109):
 * When full (e.g. session bus stalled while connecting), evict the oldest queued task with the
 * SAME `fn` so latest-state snapshots (MPRIS state/mode/metadata/timeline) stay fresh without
 * ever dropping lifecycle tasks (register/unregister). If no queued task shares `fn`, reject the
 * new task with LNV_ERR_BUSY. Logs a single warning per bus instance. */
LnvResult lnv_linux_dbus_post_task_(LnvLinuxDBus_ *bus, LnvDBusTaskFn_ fn,
                                    LnvDBusTaskFreeFn_ free_fn, void *ctx)
{
    LnvDBusTaskNode_ *n;
    LnvDBusTaskNode_ *evicted = NULL;
    bool should_warn = false;
    LnvResult rc = LNV_OK;

    if (bus == NULL || fn == NULL) {
        if (free_fn != NULL && bus != NULL) free_fn(bus->allocator, ctx);
        return LNV_ERR_UNSUPPORTED;
    }
    n = (LnvDBusTaskNode_ *)lnv_alloc(bus->allocator, sizeof(*n), LNV_ALIGNOF(LnvDBusTaskNode_));
    if (n == NULL) {
        if (free_fn != NULL) free_fn(bus->allocator, ctx);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    n->fn = fn;
    n->free_fn = free_fn;
    n->ctx = ctx;
    n->next = NULL;

    lnv_mutex_lock(&bus->mu);
    if (lnv_atomic_load_u32(&bus->state, LNV_ORDER_ACQUIRE) == (uint32_t)LNV_DBUS_STATE_FAILED_) {
        lnv_mutex_unlock(&bus->mu);
        if (free_fn != NULL) free_fn(bus->allocator, ctx);
        lnv_free(bus->allocator, n, sizeof(*n), LNV_ALIGNOF(LnvDBusTaskNode_));
        return LNV_ERR_IO;
    }
    if (bus->task_count >= LNV_DBUS_MAX_TASKS_) {
        LnvDBusTaskNode_ **pp = &bus->task_head;
        LnvDBusTaskNode_ *prev = NULL;
        if (!bus->task_cap_warned) {
            bus->task_cap_warned = true;
            should_warn = true;
        }
        while (*pp != NULL && (*pp)->fn != fn) {
            prev = *pp;
            pp = &(*pp)->next;
        }
        if (*pp != NULL) {
            evicted = *pp;
            *pp = evicted->next;
            if (bus->task_tail == evicted) bus->task_tail = prev;
            evicted->next = NULL;
            bus->task_count--;
            if (bus->task_tail != NULL) bus->task_tail->next = n;
            else bus->task_head = n;
            bus->task_tail = n;
            bus->task_count++;
        } else {
            rc = LNV_ERR_BUSY;
        }
    } else {
        if (bus->task_tail != NULL) bus->task_tail->next = n;
        else bus->task_head = n;
        bus->task_tail = n;
        bus->task_count++;
    }
    lnv_mutex_unlock(&bus->mu);

    if (should_warn && bus->ctx != NULL) {
        lnv_context_log(bus->ctx, LNV_LOG_WARN, "platform", __FILE__, __LINE__,
                        "linux D-Bus pending task queue reached limit (%u); dropping oldest superseded task or rejecting new task",
                        (unsigned)LNV_DBUS_MAX_TASKS_);
    }
    if (evicted != NULL) {
        if (evicted->free_fn != NULL) evicted->free_fn(bus->allocator, evicted->ctx);
        lnv_free(bus->allocator, evicted, sizeof(*evicted), LNV_ALIGNOF(LnvDBusTaskNode_));
    }
    if (rc != LNV_OK) {
        if (free_fn != NULL) free_fn(bus->allocator, ctx);
        lnv_free(bus->allocator, n, sizeof(*n), LNV_ALIGNOF(LnvDBusTaskNode_));
        return rc;
    }
    lnv_linux_dbus_wake_(bus);
    return LNV_OK;
}

bool lnv_linux_dbus_stopping_(const LnvLinuxDBus_ *bus)
{
    return bus == NULL || lnv_atomic_load_u32(&bus->stop, LNV_ORDER_ACQUIRE) != 0u;
}

const LnvDBusApi_ *lnv_linux_dbus_api_(const LnvLinuxDBus_ *bus)
{
    return bus != NULL ? &bus->api : NULL;
}

LnvDBusConnection_ *lnv_linux_dbus_conn_(const LnvLinuxDBus_ *bus)
{
    return bus != NULL ? bus->conn : NULL;
}

LnvDBusConnState_ lnv_linux_dbus_state_(const LnvLinuxDBus_ *bus)
{
    if (bus == NULL) return LNV_DBUS_STATE_FAILED_;
    return (LnvDBusConnState_)lnv_atomic_load_u32(&bus->state, LNV_ORDER_ACQUIRE);
}

uint64_t lnv_linux_dbus_worker_tid_(const LnvLinuxDBus_ *bus)
{
    if (bus == NULL) return 0ull;
    return lnv_atomic_load_u64(&bus->worker_tid, LNV_ORDER_ACQUIRE);
}

const LnvAllocator *lnv_linux_dbus_allocator_(const LnvLinuxDBus_ *bus)
{
    return bus != NULL ? bus->allocator : NULL;
}

LnvDBusMessage_ *lnv_linux_dbus_call_(LnvLinuxDBus_ *bus, LnvDBusMessage_ *msg,
                                      int timeout_ms, bool *out_aborted)
{
    LnvDBusWaitOps_ ops;
    int tms;
    int64_t deadline_ns;

    if (out_aborted != NULL) *out_aborted = false;
    if (bus == NULL || bus->conn == NULL || msg == NULL) return NULL;
    tms = timeout_ms > 0 ? timeout_ms : bus->default_timeout_ms;
    deadline_ns = lnv_time_now_ns() + (int64_t)tms * 1000000ll;
    ops = lnv_dbus_make_wait_ops_(bus);
    return lnv_dbus_client_call_(&bus->api, bus->conn, msg, deadline_ns, &ops, &bus->conn_broken, out_aborted);
}

LnvLinuxDBus_ *lnv_linux_dbus_create_fake_for_test_(LnvPlatform *p, const LnvDBusApi_ *api,
                                                    LnvDBusConnection_ *conn, int timeout_ms,
                                                    bool start_thread)
{
    LnvLinuxDBus_ *bus;
    int fl;
    if (p == NULL || api == NULL || conn == NULL) return NULL;
    bus = (LnvLinuxDBus_ *)lnv_alloc(p->allocator, sizeof(*bus), LNV_ALIGNOF(LnvLinuxDBus_));
    if (bus == NULL) return NULL;
    memset(bus, 0, sizeof(*bus));
    bus->ctx = p->ctx;
    bus->allocator = p->allocator;
    bus->api = *api;
    bus->conn = conn;
    bus->external_conn = true;
    bus->default_timeout_ms = timeout_ms > 0 ? timeout_ms : LNV_DBUS_TIMEOUT_MS_;
    bus->wake_pipe[0] = -1;
    bus->wake_pipe[1] = -1;
    if (lnv_mutex_init(&bus->mu) != LNV_OK || lnv_cond_init(&bus->cb_done) != LNV_OK ||
        pipe2(bus->wake_pipe, O_CLOEXEC) != 0) {
        if (bus->wake_pipe[0] >= 0) close(bus->wake_pipe[0]);
        if (bus->wake_pipe[1] >= 0) close(bus->wake_pipe[1]);
        if (bus->has_cb_done) lnv_cond_destroy(&bus->cb_done);
        if (bus->has_mu) lnv_mutex_destroy(&bus->mu);
        lnv_free(p->allocator, bus, sizeof(*bus), LNV_ALIGNOF(LnvLinuxDBus_));
        return NULL;
    }
    bus->has_mu = true;
    bus->has_cb_done = true;
    fl = fcntl(bus->wake_pipe[0], F_GETFL, 0);
    if (fl >= 0) (void)fcntl(bus->wake_pipe[0], F_SETFL, fl | O_NONBLOCK);
    fl = fcntl(bus->wake_pipe[1], F_GETFL, 0);
    if (fl >= 0) (void)fcntl(bus->wake_pipe[1], F_SETFL, fl | O_NONBLOCK);
    if (start_thread) {
        if (lnv_thread_create(p->allocator, lnv_dbus_worker_thread_, bus, "lnv-dbus-t", &bus->thread) != LNV_OK) {
            close(bus->wake_pipe[0]);
            close(bus->wake_pipe[1]);
            lnv_cond_destroy(&bus->cb_done);
            lnv_mutex_destroy(&bus->mu);
            lnv_free(p->allocator, bus, sizeof(*bus), LNV_ALIGNOF(LnvLinuxDBus_));
            return NULL;
        }
    } else {
        lnv_atomic_store_u32(&bus->state, (uint32_t)LNV_DBUS_STATE_READY_, LNV_ORDER_RELEASE);
    }
    return bus;
}

LnvDBusMessage_ *lnv_linux_dbus_pop_msg_for_test_(LnvLinuxDBus_ *bus)
{
    if (bus == NULL) return NULL;
    return lnv_dbus_pop_pending_msg_(bus);
}

#endif /* __linux__ && !__ANDROID__ */
