/*
 * Lunivect Platform - Linux XDG Desktop Portal system preferences via runtime dlopen (RFC-0026 §6.1).
 * SPDX-License-Identifier: MIT
 *
 * Loads libdbus-1.so.3 dynamically at runtime with zero link-time or header dependency.
 * Skips silently (leaving known_mask = 0) when DBUS_SESSION_BUS_ADDRESS is unset, libdbus-1.so.3
 * is missing, or the portal daemon is unavailable. Never calls dbus_shutdown() and disables
 * exit-on-disconnect so desktop/Xvfb teardown cannot terminate the host process.
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1
#endif
#include "platform_internal.h"

#if defined(__linux__) && !defined(__ANDROID__)

#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <SDL3/SDL.h>

/* Minimal stable libdbus-1 ABI subset (frozen since dbus 1.0). */
#define LNV_DBUS_BUS_SESSION_         0
#define LNV_DBUS_TYPE_INVALID_        ((int)'\0')
#define LNV_DBUS_TYPE_BOOLEAN_        ((int)'b')
#define LNV_DBUS_TYPE_UINT32_         ((int)'u')
#define LNV_DBUS_TYPE_DOUBLE_         ((int)'d')
#define LNV_DBUS_TYPE_STRING_         ((int)'s')
#define LNV_DBUS_TYPE_STRUCT_         ((int)'r')
#define LNV_DBUS_TYPE_VARIANT_        ((int)'v')
#define LNV_DBUS_MESSAGE_TYPE_ERROR_  3
#define LNV_DBUS_MESSAGE_TYPE_SIGNAL_ 4
/* Seconds-level timeout on the background thread so on-demand portal activation at login succeeds (41#21). */
#define LNV_DBUS_TIMEOUT_MS_          2000
#define LNV_DBUS_RETRY_MAX_           4

typedef struct LnvDBusConnection_ LnvDBusConnection_;
typedef struct LnvDBusMessage_ LnvDBusMessage_;

typedef struct LnvDBusError_ {
    const char *name;
    const char *message;
    unsigned int dummy1 : 1;
    unsigned int dummy2 : 1;
    unsigned int dummy3 : 1;
    unsigned int dummy4 : 1;
    unsigned int dummy5 : 1;
    void *padding1;
} LnvDBusError_;

typedef struct LnvDBusMessageIter_ {
    void *dummy1;
    void *dummy2;
    uint32_t dummy3;
    int dummy4;
    int dummy5;
    int dummy6;
    int dummy7;
    int dummy8;
    int dummy9;
    int dummy10;
    int dummy11;
    int pad1;
    void *pad2;
    void *pad3;
    void *extra_pad[4];
} LnvDBusMessageIter_;

typedef struct LnvDBusApi_ {
    void (*error_init)(LnvDBusError_ *err);
    void (*error_free)(LnvDBusError_ *err);
    int (*error_is_set)(const LnvDBusError_ *err);
    LnvDBusConnection_ *(*bus_get_private)(int type, LnvDBusError_ *err);
    void (*conn_set_exit_on_disconnect)(LnvDBusConnection_ *conn, uint32_t exit_on_disconnect);
    void (*conn_close)(LnvDBusConnection_ *conn);
    void (*conn_unref)(LnvDBusConnection_ *conn);
    int (*conn_read_write)(LnvDBusConnection_ *conn, int timeout_ms);
    LnvDBusMessage_ *(*conn_pop_message)(LnvDBusConnection_ *conn);
    int (*conn_get_unix_fd)(LnvDBusConnection_ *conn, int *fd);
    LnvDBusMessage_ *(*conn_send_with_reply_and_block)(LnvDBusConnection_ *conn, LnvDBusMessage_ *msg,
                                                       int timeout_ms, LnvDBusError_ *err);
    void (*bus_add_match)(LnvDBusConnection_ *conn, const char *rule, LnvDBusError_ *err);
    LnvDBusMessage_ *(*msg_new_method_call)(const char *dest, const char *path,
                                            const char *iface, const char *method);
    void (*msg_unref)(LnvDBusMessage_ *msg);
    int (*msg_get_type)(LnvDBusMessage_ *msg);
    int (*msg_is_signal)(LnvDBusMessage_ *msg, const char *iface, const char *signal_name);
    int (*msg_append_args)(LnvDBusMessage_ *msg, int first_arg_type, ...);
    int (*msg_iter_init)(LnvDBusMessage_ *msg, LnvDBusMessageIter_ *iter);
    int (*msg_iter_get_arg_type)(LnvDBusMessageIter_ *iter);
    void (*msg_iter_recurse)(LnvDBusMessageIter_ *iter, LnvDBusMessageIter_ *sub);
    void (*msg_iter_get_basic)(LnvDBusMessageIter_ *iter, void *value);
    int (*msg_iter_next)(LnvDBusMessageIter_ *iter);
} LnvDBusApi_;

typedef struct LnvLinuxSysPrefs_ {
    void *lib;
    LnvDBusApi_ api;
    LnvDBusConnection_ *conn;
    uint32_t wake_type;
    int stop_pipe[2];
    LnvThread *thread;
    LnvMutex mu;
    bool has_mu;
    LnvAtomicU32 stop;
    LnvAtomicU32 dirty;
    LnvSystemPrefs cached;
} LnvLinuxSysPrefs_;

static bool lnv_dbus_load_sym_(void *lib, const char *name, void *out_fn_ptr)
{
    void *sym = dlsym(lib, name);
    if (sym == NULL) return false;
    memcpy(out_fn_ptr, &sym, sizeof(sym));
    return true;
}

static bool lnv_dbus_load_api_(void *lib, LnvDBusApi_ *api)
{
    return lnv_dbus_load_sym_(lib, "dbus_error_init", &api->error_init) &&
           lnv_dbus_load_sym_(lib, "dbus_error_free", &api->error_free) &&
           lnv_dbus_load_sym_(lib, "dbus_error_is_set", &api->error_is_set) &&
           lnv_dbus_load_sym_(lib, "dbus_bus_get_private", &api->bus_get_private) &&
           lnv_dbus_load_sym_(lib, "dbus_connection_set_exit_on_disconnect", &api->conn_set_exit_on_disconnect) &&
           lnv_dbus_load_sym_(lib, "dbus_connection_close", &api->conn_close) &&
           lnv_dbus_load_sym_(lib, "dbus_connection_unref", &api->conn_unref) &&
           lnv_dbus_load_sym_(lib, "dbus_connection_read_write", &api->conn_read_write) &&
           lnv_dbus_load_sym_(lib, "dbus_connection_pop_message", &api->conn_pop_message) &&
           lnv_dbus_load_sym_(lib, "dbus_connection_get_unix_fd", &api->conn_get_unix_fd) &&
           lnv_dbus_load_sym_(lib, "dbus_connection_send_with_reply_and_block",
                              &api->conn_send_with_reply_and_block) &&
           lnv_dbus_load_sym_(lib, "dbus_bus_add_match", &api->bus_add_match) &&
           lnv_dbus_load_sym_(lib, "dbus_message_new_method_call", &api->msg_new_method_call) &&
           lnv_dbus_load_sym_(lib, "dbus_message_unref", &api->msg_unref) &&
           lnv_dbus_load_sym_(lib, "dbus_message_get_type", &api->msg_get_type) &&
           lnv_dbus_load_sym_(lib, "dbus_message_is_signal", &api->msg_is_signal) &&
           lnv_dbus_load_sym_(lib, "dbus_message_append_args", &api->msg_append_args) &&
           lnv_dbus_load_sym_(lib, "dbus_message_iter_init", &api->msg_iter_init) &&
           lnv_dbus_load_sym_(lib, "dbus_message_iter_get_arg_type", &api->msg_iter_get_arg_type) &&
           lnv_dbus_load_sym_(lib, "dbus_message_iter_recurse", &api->msg_iter_recurse) &&
           lnv_dbus_load_sym_(lib, "dbus_message_iter_get_basic", &api->msg_iter_get_basic) &&
           lnv_dbus_load_sym_(lib, "dbus_message_iter_next", &api->msg_iter_next);
}

static LnvDBusMessage_ *lnv_linux_portal_read_(LnvLinuxSysPrefs_ *st,
                                               const char *ns, const char *key,
                                               LnvDBusMessageIter_ *out_val)
{
    LnvDBusError_ err;
    LnvDBusMessage_ *msg;
    LnvDBusMessage_ *reply;
    LnvDBusMessageIter_ it;
    int depth;
    const char *p_ns = ns;
    const char *p_key = key;

    if (st == NULL || st->conn == NULL) return NULL;
    msg = st->api.msg_new_method_call("org.freedesktop.portal.Desktop",
                                      "/org/freedesktop/portal/desktop",
                                      "org.freedesktop.portal.Settings",
                                      "Read");
    if (msg == NULL) return NULL;
    if (!st->api.msg_append_args(msg,
                                 LNV_DBUS_TYPE_STRING_, &p_ns,
                                 LNV_DBUS_TYPE_STRING_, &p_key,
                                 LNV_DBUS_TYPE_INVALID_)) {
        st->api.msg_unref(msg);
        return NULL;
    }
    memset(&err, 0, sizeof(err));
    st->api.error_init(&err);
    reply = st->api.conn_send_with_reply_and_block(st->conn, msg, LNV_DBUS_TIMEOUT_MS_, &err);
    st->api.msg_unref(msg);
    if (reply == NULL || st->api.error_is_set(&err)) {
        st->api.error_free(&err);
        if (reply != NULL) st->api.msg_unref(reply);
        return NULL;
    }
    if (st->api.msg_get_type(reply) == LNV_DBUS_MESSAGE_TYPE_ERROR_) {
        st->api.msg_unref(reply);
        return NULL;
    }
    memset(&it, 0, sizeof(it));
    if (!st->api.msg_iter_init(reply, &it)) {
        st->api.msg_unref(reply);
        return NULL;
    }
    /* Portal Settings.Read returns v->v->T; unwrap up to 4 variant layers defensively. */
    for (depth = 0; depth < 4 && st->api.msg_iter_get_arg_type(&it) == LNV_DBUS_TYPE_VARIANT_; ++depth) {
        LnvDBusMessageIter_ sub;
        memset(&sub, 0, sizeof(sub));
        st->api.msg_iter_recurse(&it, &sub);
        it = sub;
    }
    *out_val = it;
    return reply;
}

static void lnv_linux_system_prefs_wake_(const LnvLinuxSysPrefs_ *st)
{
    if (st->wake_type != 0u && lnv_atomic_load_u32(&st->stop, LNV_ORDER_ACQUIRE) == 0u) {
        SDL_Event e;
        SDL_zero(e);
        e.type = st->wake_type;
        (void)SDL_PushEvent(&e);
    }
}

static void lnv_linux_system_prefs_refresh_locked_owner_(LnvLinuxSysPrefs_ *st)
{
    LnvSystemPrefs snap = lnv_system_prefs_default();
    LnvDBusMessageIter_ val;
    LnvDBusMessage_ *reply;
    bool changed = false;

    if (st->conn == NULL) return;

    /* 1. Contrast preference: 0 = no preference, 1 = high contrast. */
    memset(&val, 0, sizeof(val));
    reply = lnv_linux_portal_read_(st, "org.freedesktop.appearance", "contrast", &val);
    if (reply != NULL) {
        if (st->api.msg_iter_get_arg_type(&val) == LNV_DBUS_TYPE_UINT32_) {
            uint32_t v = 0u;
            st->api.msg_iter_get_basic(&val, &v);
            snap.high_contrast = (v == 1u);
            snap.known_mask |= LNV_SYS_PREF_HIGH_CONTRAST_KNOWN;
        }
        st->api.msg_unref(reply);
    }

    /* 2. Fallback theme (color-scheme: 1 = dark, 2 = light) when SDL reported unknown. */
    memset(&val, 0, sizeof(val));
    reply = lnv_linux_portal_read_(st, "org.freedesktop.appearance", "color-scheme", &val);
    if (reply != NULL) {
        if (st->api.msg_iter_get_arg_type(&val) == LNV_DBUS_TYPE_UINT32_) {
            uint32_t v = 0u;
            st->api.msg_iter_get_basic(&val, &v);
            if (v == 1u) snap.theme = LNV_THEME_DARK;
            else if (v == 2u) snap.theme = LNV_THEME_LIGHT;
        }
        st->api.msg_unref(reply);
    }

    /* 3. Accent color: struct (ddd) with sRGB channels in [0, 1]. */
    memset(&val, 0, sizeof(val));
    reply = lnv_linux_portal_read_(st, "org.freedesktop.appearance", "accent-color", &val);
    if (reply != NULL) {
        if (st->api.msg_iter_get_arg_type(&val) == LNV_DBUS_TYPE_STRUCT_) {
            LnvDBusMessageIter_ sub;
            double rgb[3] = {0.0, 0.0, 0.0};
            int i;
            bool ok = true;
            memset(&sub, 0, sizeof(sub));
            st->api.msg_iter_recurse(&val, &sub);
            for (i = 0; i < 3; ++i) {
                if (st->api.msg_iter_get_arg_type(&sub) != LNV_DBUS_TYPE_DOUBLE_) {
                    ok = false;
                    break;
                }
                st->api.msg_iter_get_basic(&sub, &rgb[i]);
                if (i < 2 && !st->api.msg_iter_next(&sub)) {
                    ok = false;
                    break;
                }
            }
            if (ok && lnv_system_prefs_color_from_srgb_f64_(rgb[0], rgb[1], rgb[2], &snap.accent_color)) {
                snap.known_mask |= LNV_SYS_PREF_ACCENT_COLOR_KNOWN;
            }
        }
        st->api.msg_unref(reply);
    }

    /* 4. Reduced motion: prefer standard org.freedesktop.appearance/reduced-motion (0=no-pref, 1=reduce),
     * then fall back to org.gnome.desktop.interface/enable-animations (bool). */
    memset(&val, 0, sizeof(val));
    reply = lnv_linux_portal_read_(st, "org.freedesktop.appearance", "reduced-motion", &val);
    if (reply != NULL) {
        if (st->api.msg_iter_get_arg_type(&val) == LNV_DBUS_TYPE_UINT32_) {
            uint32_t pref = 0u;
            st->api.msg_iter_get_basic(&val, &pref);
            snap.reduced_motion = (pref == 1u);
            snap.known_mask |= LNV_SYS_PREF_REDUCED_MOTION_KNOWN;
        }
        st->api.msg_unref(reply);
    }
    if ((snap.known_mask & LNV_SYS_PREF_REDUCED_MOTION_KNOWN) == 0u) {
        memset(&val, 0, sizeof(val));
        reply = lnv_linux_portal_read_(st, "org.gnome.desktop.interface", "enable-animations", &val);
        if (reply != NULL) {
            if (st->api.msg_iter_get_arg_type(&val) == LNV_DBUS_TYPE_BOOLEAN_) {
                uint32_t enabled = 1u;
                st->api.msg_iter_get_basic(&val, &enabled);
                snap.reduced_motion = (enabled == 0u);
                snap.known_mask |= LNV_SYS_PREF_REDUCED_MOTION_KNOWN;
            }
            st->api.msg_unref(reply);
        }
    }

    lnv_mutex_lock(&st->mu);
    if (!lnv_system_prefs_equal_(&st->cached, &snap)) {
        st->cached = snap;
        changed = true;
    }
    lnv_mutex_unlock(&st->mu);
    if (changed) {
        lnv_atomic_store_u32(&st->dirty, 1u, LNV_ORDER_RELEASE);
        lnv_linux_system_prefs_wake_(st);
    }
}

static bool lnv_linux_system_prefs_drain_queue_(LnvLinuxSysPrefs_ *st)
{
    LnvDBusMessage_ *msg;
    bool saw_change = false;
    while ((msg = st->api.conn_pop_message(st->conn)) != NULL) {
        if (st->api.msg_get_type(msg) == LNV_DBUS_MESSAGE_TYPE_SIGNAL_ &&
            st->api.msg_is_signal(msg, "org.freedesktop.portal.Settings", "SettingChanged")) {
            saw_change = true;
        }
        st->api.msg_unref(msg);
    }
    return saw_change;
}

static bool lnv_linux_system_prefs_has_known_(LnvLinuxSysPrefs_ *st)
{
    bool known;
    lnv_mutex_lock(&st->mu);
    known = (st->cached.known_mask != 0u || st->cached.theme != LNV_THEME_UNKNOWN);
    lnv_mutex_unlock(&st->mu);
    return known;
}

static void lnv_linux_system_prefs_thread_(void *arg)
{
    LnvLinuxSysPrefs_ *st = (LnvLinuxSysPrefs_ *)arg;
    LnvDBusError_ err;
    int dbus_fd = -1;
    int retries = 0;
    int retry_ms = 250;

    /* Run blocking D-Bus connect + add_match off the platform thread so create returns immediately (41#21). */
    memset(&err, 0, sizeof(err));
    st->api.error_init(&err);
    st->conn = st->api.bus_get_private(LNV_DBUS_BUS_SESSION_, &err);
    if (st->conn == NULL || st->api.error_is_set(&err)) {
        st->api.error_free(&err);
        if (st->conn != NULL) {
            st->api.conn_close(st->conn);
            st->api.conn_unref(st->conn);
            st->conn = NULL;
        }
        return;
    }
    st->api.conn_set_exit_on_disconnect(st->conn, 0u);
    if (lnv_atomic_load_u32(&st->stop, LNV_ORDER_ACQUIRE) != 0u) {
        st->api.conn_close(st->conn);
        st->api.conn_unref(st->conn);
        st->conn = NULL;
        return;
    }
    memset(&err, 0, sizeof(err));
    st->api.error_init(&err);
    st->api.bus_add_match(st->conn,
                          "type='signal',interface='org.freedesktop.portal.Settings',member='SettingChanged'",
                          &err);
    st->api.error_free(&err);

    if (lnv_atomic_load_u32(&st->stop, LNV_ORDER_ACQUIRE) == 0u) {
        lnv_linux_system_prefs_refresh_locked_owner_(st);
    }
    (void)st->api.conn_get_unix_fd(st->conn, &dbus_fd);
    while (lnv_atomic_load_u32(&st->stop, LNV_ORDER_ACQUIRE) == 0u) {
        struct pollfd fds[2];
        int nfd = 0;
        int wait_ms;
        int prc;
        bool saw_change;

        /* Drain messages buffered inside libdbus during send_with_reply_and_block before polling. */
        saw_change = lnv_linux_system_prefs_drain_queue_(st);
        if (saw_change && lnv_atomic_load_u32(&st->stop, LNV_ORDER_ACQUIRE) == 0u) {
            lnv_linux_system_prefs_refresh_locked_owner_(st);
            continue;
        }

        fds[nfd].fd = st->stop_pipe[0];
        fds[nfd].events = POLLIN;
        fds[nfd].revents = 0;
        nfd++;
        if (dbus_fd >= 0) {
            fds[nfd].fd = dbus_fd;
            fds[nfd].events = POLLIN;
            fds[nfd].revents = 0;
            nfd++;
        }
        if (retries < LNV_DBUS_RETRY_MAX_ && !lnv_linux_system_prefs_has_known_(st)) {
            wait_ms = retry_ms;
        } else {
            wait_ms = (dbus_fd >= 0) ? -1 : 100;
        }
        prc = poll(fds, (nfds_t)nfd, wait_ms);
        if (lnv_atomic_load_u32(&st->stop, LNV_ORDER_ACQUIRE) != 0u) break;
        if (prc < 0) continue;
        if ((fds[0].revents & (POLLIN | POLLHUP | POLLERR)) != 0) break;
        if (dbus_fd >= 0 && (fds[1].revents & (POLLHUP | POLLERR)) != 0) break;
        if (prc == 0 && retries < LNV_DBUS_RETRY_MAX_ && !lnv_linux_system_prefs_has_known_(st)) {
            retries++;
            if (retry_ms < 2000) retry_ms *= 2;
            lnv_linux_system_prefs_refresh_locked_owner_(st);
            continue;
        }
        (void)st->api.conn_read_write(st->conn, 0);
        saw_change = lnv_linux_system_prefs_drain_queue_(st);
        if (saw_change && lnv_atomic_load_u32(&st->stop, LNV_ORDER_ACQUIRE) == 0u) {
            lnv_linux_system_prefs_refresh_locked_owner_(st);
        }
    }
    st->api.conn_close(st->conn);
    st->api.conn_unref(st->conn);
    st->conn = NULL;
}

void *lnv_linux_system_prefs_init_(LnvPlatform *p, uint32_t wake_type)
{
    const char *addr = getenv("DBUS_SESSION_BUS_ADDRESS");
    LnvLinuxSysPrefs_ *st;
    void *lib;

    if (p == NULL || addr == NULL || addr[0] == '\0') return NULL;
    lib = dlopen("libdbus-1.so.3", RTLD_LAZY | RTLD_LOCAL);
    if (lib == NULL) return NULL;
    st = (LnvLinuxSysPrefs_ *)lnv_alloc(p->allocator, sizeof(LnvLinuxSysPrefs_), LNV_ALIGNOF(LnvLinuxSysPrefs_));
    if (st == NULL) return NULL;
    memset(st, 0, sizeof(*st));
    st->lib = lib;
    st->wake_type = wake_type;
    st->stop_pipe[0] = -1;
    st->stop_pipe[1] = -1;
    st->cached = lnv_system_prefs_default();
    if (!lnv_dbus_load_api_(lib, &st->api) || lnv_mutex_init(&st->mu) != LNV_OK) {
        lnv_free(p->allocator, st, sizeof(LnvLinuxSysPrefs_), LNV_ALIGNOF(LnvLinuxSysPrefs_));
        return NULL;
    }
    st->has_mu = true;
    if (pipe2(st->stop_pipe, O_CLOEXEC) != 0) {
        lnv_mutex_destroy(&st->mu);
        lnv_free(p->allocator, st, sizeof(LnvLinuxSysPrefs_), LNV_ALIGNOF(LnvLinuxSysPrefs_));
        return NULL;
    }
    if (lnv_thread_create(p->allocator, lnv_linux_system_prefs_thread_, st, "lnv-sysprefs", &st->thread) != LNV_OK) {
        close(st->stop_pipe[0]);
        close(st->stop_pipe[1]);
        lnv_mutex_destroy(&st->mu);
        lnv_free(p->allocator, st, sizeof(LnvLinuxSysPrefs_), LNV_ALIGNOF(LnvLinuxSysPrefs_));
        return NULL;
    }
    return st;
}

void lnv_linux_system_prefs_destroy_(LnvPlatform *p, void *state)
{
    LnvLinuxSysPrefs_ *st = (LnvLinuxSysPrefs_ *)state;
    if (st == NULL) return;
    lnv_atomic_store_u32(&st->stop, 1u, LNV_ORDER_RELEASE);
    if (st->stop_pipe[1] >= 0) {
        unsigned char b = 1u;
        ssize_t wr = write(st->stop_pipe[1], &b, 1u);
        (void)wr;
    }
    if (st->thread != NULL) {
        lnv_thread_join(st->thread);
        st->thread = NULL;
    }
    if (st->stop_pipe[0] >= 0) close(st->stop_pipe[0]);
    if (st->stop_pipe[1] >= 0) close(st->stop_pipe[1]);
    if (st->has_mu) lnv_mutex_destroy(&st->mu);
    /* Intentionally keep libdbus-1.so.3 loaded to avoid dlclose TLS/atexit crashes. */
    lnv_free(p->allocator, st, sizeof(LnvLinuxSysPrefs_), LNV_ALIGNOF(LnvLinuxSysPrefs_));
}

bool lnv_linux_system_prefs_take_dirty_(void *state)
{
    LnvLinuxSysPrefs_ *st = (LnvLinuxSysPrefs_ *)state;
    if (st == NULL) return false;
    return lnv_atomic_exchange_u32(&st->dirty, 0u, LNV_ORDER_ACQ_REL) != 0u;
}

LnvResult lnv_linux_system_prefs_query_(void *state, LnvSystemPrefs *out)
{
    LnvLinuxSysPrefs_ *st = (LnvLinuxSysPrefs_ *)state;
    LnvSystemPrefs snap;

    if (out == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (st == NULL || !st->has_mu) return LNV_OK;

    lnv_mutex_lock(&st->mu);
    snap = st->cached;
    lnv_mutex_unlock(&st->mu);

    if ((snap.known_mask & LNV_SYS_PREF_HIGH_CONTRAST_KNOWN) != 0u) {
        out->high_contrast = snap.high_contrast;
        out->known_mask |= LNV_SYS_PREF_HIGH_CONTRAST_KNOWN;
    }
    if (out->theme == LNV_THEME_UNKNOWN && snap.theme != LNV_THEME_UNKNOWN) {
        out->theme = snap.theme;
    }
    if ((snap.known_mask & LNV_SYS_PREF_ACCENT_COLOR_KNOWN) != 0u) {
        out->accent_color = snap.accent_color;
        out->known_mask |= LNV_SYS_PREF_ACCENT_COLOR_KNOWN;
    }
    if ((snap.known_mask & LNV_SYS_PREF_REDUCED_MOTION_KNOWN) != 0u) {
        out->reduced_motion = snap.reduced_motion;
        out->known_mask |= LNV_SYS_PREF_REDUCED_MOTION_KNOWN;
    }
    return LNV_OK;
}

#endif /* __linux__ && !__ANDROID__ */
