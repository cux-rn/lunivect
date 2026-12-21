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
#include <stdarg.h>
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
/* Seconds-level timeout on the background thread so on-demand portal activation at login succeeds (41#21).
 * Portal reads use non-blocking send + poll against stop_pipe so lnv_platform_destroy aborts in-flight
 * reads immediately instead of waiting for timeout * key_count. */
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
    int (*conn_send)(LnvDBusConnection_ *conn, LnvDBusMessage_ *msg, uint32_t *client_serial);
    int (*conn_has_messages_to_send)(LnvDBusConnection_ *conn);
    void (*bus_add_match)(LnvDBusConnection_ *conn, const char *rule, LnvDBusError_ *err);
    LnvDBusMessage_ *(*msg_new_method_call)(const char *dest, const char *path,
                                            const char *iface, const char *method);
    void (*msg_unref)(LnvDBusMessage_ *msg);
    int (*msg_get_type)(LnvDBusMessage_ *msg);
    uint32_t (*msg_get_reply_serial)(LnvDBusMessage_ *msg);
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
    int timeout_ms;
    bool saw_change;
    bool conn_broken;
    bool external_conn;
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
           lnv_dbus_load_sym_(lib, "dbus_connection_send", &api->conn_send) &&
           (lnv_dbus_load_sym_(lib, "dbus_connection_has_messages_to_send",
                               &api->conn_has_messages_to_send) || true) &&
           lnv_dbus_load_sym_(lib, "dbus_bus_add_match", &api->bus_add_match) &&
           lnv_dbus_load_sym_(lib, "dbus_message_new_method_call", &api->msg_new_method_call) &&
           lnv_dbus_load_sym_(lib, "dbus_message_unref", &api->msg_unref) &&
           lnv_dbus_load_sym_(lib, "dbus_message_get_type", &api->msg_get_type) &&
           lnv_dbus_load_sym_(lib, "dbus_message_get_reply_serial", &api->msg_get_reply_serial) &&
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
                                               LnvDBusMessageIter_ *out_val,
                                               bool *out_aborted)
{
    LnvDBusMessage_ *msg;
    LnvDBusMessage_ *reply = NULL;
    LnvDBusMessageIter_ it;
    uint32_t serial = 0u;
    int64_t deadline_ns;
    int depth;
    const char *p_ns = ns;
    const char *p_key = key;

    if (out_aborted != NULL) *out_aborted = false;
    if (st == NULL || st->conn == NULL) return NULL;
    if (lnv_atomic_load_u32(&st->stop, LNV_ORDER_ACQUIRE) != 0u) {
        if (out_aborted != NULL) *out_aborted = true;
        return NULL;
    }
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
    if (!st->api.conn_send(st->conn, msg, &serial) || serial == 0u) {
        st->api.msg_unref(msg);
        if (out_aborted != NULL) *out_aborted = true;
        return NULL;
    }
    st->api.msg_unref(msg);

    deadline_ns = lnv_time_now_ns() + (int64_t)(st->timeout_ms > 0 ? st->timeout_ms : LNV_DBUS_TIMEOUT_MS_) * 1000000ll;
    for (;;) {
        LnvDBusMessage_ *m;
        int64_t rem_ns;
        int wait_ms;
        int dbus_fd = -1;
        struct pollfd fds[2];
        int nfd = 0;
        int prc;

        if (lnv_atomic_load_u32(&st->stop, LNV_ORDER_ACQUIRE) != 0u) {
            if (out_aborted != NULL) *out_aborted = true;
            return NULL;
        }
        (void)st->api.conn_read_write(st->conn, 0);
        while ((m = st->api.conn_pop_message(st->conn)) != NULL) {
            if (st->api.msg_get_type(m) == LNV_DBUS_MESSAGE_TYPE_SIGNAL_ &&
                st->api.msg_is_signal(m, "org.freedesktop.portal.Settings", "SettingChanged")) {
                st->saw_change = true;
                st->api.msg_unref(m);
                continue;
            }
            if (st->api.msg_get_reply_serial(m) == serial) {
                reply = m;
                break;
            }
            st->api.msg_unref(m);
        }
        if (reply != NULL) break;

        if (lnv_atomic_load_u32(&st->stop, LNV_ORDER_ACQUIRE) != 0u) {
            if (out_aborted != NULL) *out_aborted = true;
            return NULL;
        }
        rem_ns = deadline_ns - lnv_time_now_ns();
        if (rem_ns <= 0) {
            if (out_aborted != NULL) *out_aborted = true;
            return NULL;
        }
        wait_ms = (int)(rem_ns / 1000000ll + (rem_ns % 1000000ll != 0));
        (void)st->api.conn_get_unix_fd(st->conn, &dbus_fd);
        if (dbus_fd < 0 && wait_ms > 50) wait_ms = 50;

        fds[nfd].fd = st->stop_pipe[0];
        fds[nfd].events = POLLIN;
        fds[nfd].revents = 0;
        nfd++;
        if (dbus_fd >= 0) {
            short ev = POLLIN;
            if (st->api.conn_has_messages_to_send != NULL && st->api.conn_has_messages_to_send(st->conn)) {
                ev |= POLLOUT;
            }
            fds[nfd].fd = dbus_fd;
            fds[nfd].events = ev;
            fds[nfd].revents = 0;
            nfd++;
        }
        if (st->stop_pipe[0] < 0 && dbus_fd < 0) {
            if (out_aborted != NULL) *out_aborted = true;
            return NULL;
        }
        prc = poll(fds, (nfds_t)nfd, wait_ms);
        if (lnv_atomic_load_u32(&st->stop, LNV_ORDER_ACQUIRE) != 0u) {
            if (out_aborted != NULL) *out_aborted = true;
            return NULL;
        }
        if (prc < 0) continue;
        if ((fds[0].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
            if (out_aborted != NULL) *out_aborted = true;
            return NULL;
        }
        if (dbus_fd >= 0 && (fds[1].revents & (POLLHUP | POLLERR)) != 0) {
            st->conn_broken = true;
            if (out_aborted != NULL) *out_aborted = true;
            return NULL;
        }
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

static bool lnv_linux_system_prefs_refresh_locked_owner_(LnvLinuxSysPrefs_ *st)
{
    LnvSystemPrefs snap = lnv_system_prefs_default();
    LnvDBusMessageIter_ val;
    LnvDBusMessage_ *reply;
    bool aborted = false;
    bool changed = false;

    if (st->conn == NULL) return false;
    if (lnv_atomic_load_u32(&st->stop, LNV_ORDER_ACQUIRE) != 0u) return false;

    /* 1. Contrast preference: 0 = no preference, 1 = high contrast. */
    memset(&val, 0, sizeof(val));
    reply = lnv_linux_portal_read_(st, "org.freedesktop.appearance", "contrast", &val, &aborted);
    if (aborted) return false;
    if (reply != NULL) {
        if (st->api.msg_iter_get_arg_type(&val) == LNV_DBUS_TYPE_UINT32_) {
            uint32_t v = 0u;
            st->api.msg_iter_get_basic(&val, &v);
            snap.high_contrast = (v == 1u);
            snap.known_mask |= LNV_SYS_PREF_HIGH_CONTRAST_KNOWN;
        }
        st->api.msg_unref(reply);
    }

    if (lnv_atomic_load_u32(&st->stop, LNV_ORDER_ACQUIRE) != 0u) return false;
    /* 2. Fallback theme (color-scheme: 1 = dark, 2 = light) when SDL reported unknown. */
    memset(&val, 0, sizeof(val));
    reply = lnv_linux_portal_read_(st, "org.freedesktop.appearance", "color-scheme", &val, &aborted);
    if (aborted) return false;
    if (reply != NULL) {
        if (st->api.msg_iter_get_arg_type(&val) == LNV_DBUS_TYPE_UINT32_) {
            uint32_t v = 0u;
            st->api.msg_iter_get_basic(&val, &v);
            if (v == 1u) snap.theme = LNV_THEME_DARK;
            else if (v == 2u) snap.theme = LNV_THEME_LIGHT;
        }
        st->api.msg_unref(reply);
    }

    if (lnv_atomic_load_u32(&st->stop, LNV_ORDER_ACQUIRE) != 0u) return false;
    /* 3. Accent color: struct (ddd) with sRGB channels in [0, 1]. */
    memset(&val, 0, sizeof(val));
    reply = lnv_linux_portal_read_(st, "org.freedesktop.appearance", "accent-color", &val, &aborted);
    if (aborted) return false;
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

    if (lnv_atomic_load_u32(&st->stop, LNV_ORDER_ACQUIRE) != 0u) return false;
    /* 4. Reduced motion: prefer standard org.freedesktop.appearance/reduced-motion (0=no-pref, 1=reduce),
     * then fall back to org.gnome.desktop.interface/enable-animations (bool). */
    memset(&val, 0, sizeof(val));
    reply = lnv_linux_portal_read_(st, "org.freedesktop.appearance", "reduced-motion", &val, &aborted);
    if (aborted) return false;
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
        if (lnv_atomic_load_u32(&st->stop, LNV_ORDER_ACQUIRE) != 0u) return false;
        memset(&val, 0, sizeof(val));
        reply = lnv_linux_portal_read_(st, "org.gnome.desktop.interface", "enable-animations", &val, &aborted);
        if (aborted) return false;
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
    return true;
}

static bool lnv_linux_system_prefs_drain_queue_(LnvLinuxSysPrefs_ *st)
{
    LnvDBusMessage_ *msg;
    bool saw_change = st->saw_change;
    st->saw_change = false;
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

    if (!st->external_conn) {
        /* Run blocking D-Bus connect + async add_match off the platform thread so create returns immediately (41#21). */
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
        st->api.bus_add_match(st->conn,
                              "type='signal',interface='org.freedesktop.portal.Settings',member='SettingChanged'",
                              NULL);
    }

    if (lnv_atomic_load_u32(&st->stop, LNV_ORDER_ACQUIRE) == 0u) {
        (void)lnv_linux_system_prefs_refresh_locked_owner_(st);
    }
    if (!st->conn_broken) {
        (void)st->api.conn_get_unix_fd(st->conn, &dbus_fd);
    }
    while (!st->conn_broken && lnv_atomic_load_u32(&st->stop, LNV_ORDER_ACQUIRE) == 0u) {
        struct pollfd fds[2];
        int nfd = 0;
        int wait_ms;
        int prc;
        bool saw_change;

        /* Drain signals buffered inside libdbus during portal reads before blocking in poll. */
        saw_change = lnv_linux_system_prefs_drain_queue_(st);
        if (saw_change && lnv_atomic_load_u32(&st->stop, LNV_ORDER_ACQUIRE) == 0u) {
            (void)lnv_linux_system_prefs_refresh_locked_owner_(st);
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
            (void)lnv_linux_system_prefs_refresh_locked_owner_(st);
            continue;
        }
        (void)st->api.conn_read_write(st->conn, 0);
        saw_change = lnv_linux_system_prefs_drain_queue_(st);
        if (saw_change && lnv_atomic_load_u32(&st->stop, LNV_ORDER_ACQUIRE) == 0u) {
            (void)lnv_linux_system_prefs_refresh_locked_owner_(st);
        }
    }
    if (!st->external_conn && st->conn != NULL) {
        st->api.conn_close(st->conn);
        st->api.conn_unref(st->conn);
        st->conn = NULL;
    }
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
    st->timeout_ms = LNV_DBUS_TIMEOUT_MS_;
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

static void lnv_fake_conn_destroy_(LnvPlatform *p, void *conn);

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
    if (st->external_conn && st->conn != NULL) {
        lnv_fake_conn_destroy_(p, st->conn);
        st->conn = NULL;
    }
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

/* ---- Test-only fake D-Bus transport exercising production read/abort/drain/thread logic ------- */
typedef struct LnvFakeMsg_ {
    int type;
    uint32_t reply_serial;
    int arg_type;
    uint32_t u32_val;
    double rgb[3];
    char ns[64];
    char key[64];
    struct LnvFakeMsg_ *next;
} LnvFakeMsg_;

typedef struct LnvFakeConn_ {
    LnvLinuxPortalFakeState_ *fake;
    uint32_t next_serial;
    LnvFakeMsg_ *head;
    LnvFakeMsg_ *tail;
} LnvFakeConn_;

static void lnv_fake_conn_destroy_(LnvPlatform *p, void *conn)
{
    LnvFakeConn_ *c = (LnvFakeConn_ *)conn;
    if (c == NULL) return;
    while (c->head != NULL) {
        LnvFakeMsg_ *m = c->head;
        c->head = m->next;
        free(m);
    }
    c->tail = NULL;
    lnv_free(p->allocator, c, sizeof(*c), LNV_ALIGNOF(LnvFakeConn_));
}

static void lnv_fake_push_(LnvFakeConn_ *c, LnvFakeMsg_ *m)
{
    m->next = NULL;
    if (c->tail != NULL) c->tail->next = m;
    else c->head = m;
    c->tail = m;
}

static LnvDBusMessage_ *lnv_fake_msg_new_(const char *dest, const char *path,
                                          const char *iface, const char *method)
{
    LnvFakeMsg_ *m = (LnvFakeMsg_ *)calloc(1u, sizeof(*m));
    LNV_UNUSED(dest); LNV_UNUSED(path); LNV_UNUSED(iface); LNV_UNUSED(method);
    return (LnvDBusMessage_ *)m;
}

static void lnv_fake_msg_unref_(LnvDBusMessage_ *msg)
{
    free(msg);
}

static int lnv_fake_msg_get_type_(LnvDBusMessage_ *msg)
{
    return msg != NULL ? ((LnvFakeMsg_ *)msg)->type : 0;
}

static uint32_t lnv_fake_msg_get_reply_serial_(LnvDBusMessage_ *msg)
{
    return msg != NULL ? ((LnvFakeMsg_ *)msg)->reply_serial : 0u;
}

static int lnv_fake_msg_is_signal_(LnvDBusMessage_ *msg, const char *iface, const char *signal_name)
{
    LNV_UNUSED(iface); LNV_UNUSED(signal_name);
    return msg != NULL && ((LnvFakeMsg_ *)msg)->type == LNV_DBUS_MESSAGE_TYPE_SIGNAL_;
}

static int lnv_fake_msg_append_args_(LnvDBusMessage_ *msg, int first_arg_type, ...)
{
    LnvFakeMsg_ *m = (LnvFakeMsg_ *)msg;
    va_list ap;
    int t = first_arg_type;
    int idx = 0;
    if (m == NULL) return 0;
    va_start(ap, first_arg_type);
    while (t != LNV_DBUS_TYPE_INVALID_) {
        if (t == LNV_DBUS_TYPE_STRING_) {
            const char **sp = va_arg(ap, const char **);
            const char *s = (sp != NULL && *sp != NULL) ? *sp : "";
            char *dst = (idx == 0) ? m->ns : m->key;
            size_t len = strlen(s);
            if (len >= 63u) len = 63u;
            memcpy(dst, s, len);
            dst[len] = '\0';
            idx++;
        }
        t = va_arg(ap, int);
    }
    va_end(ap);
    return 1;
}

static int lnv_fake_msg_iter_init_(LnvDBusMessage_ *msg, LnvDBusMessageIter_ *iter)
{
    LnvFakeMsg_ *m = (LnvFakeMsg_ *)msg;
    if (m == NULL || iter == NULL) return 0;
    iter->dummy1 = m;
    iter->dummy3 = 0u; /* depth 0 = outer variant, 1 = inner T, 2 = struct elem */
    return 1;
}

static int lnv_fake_msg_iter_get_arg_type_(LnvDBusMessageIter_ *iter)
{
    LnvFakeMsg_ *m = (LnvFakeMsg_ *)iter->dummy1;
    if (m == NULL) return LNV_DBUS_TYPE_INVALID_;
    if (iter->dummy3 == 0u) return LNV_DBUS_TYPE_VARIANT_;
    if (iter->dummy3 == 1u) return m->arg_type;
    if (iter->dummy3 == 2u) return LNV_DBUS_TYPE_DOUBLE_;
    return LNV_DBUS_TYPE_INVALID_;
}

static void lnv_fake_msg_iter_recurse_(LnvDBusMessageIter_ *iter, LnvDBusMessageIter_ *sub)
{
    *sub = *iter;
    sub->dummy3 = iter->dummy3 + 1u;
    sub->pad1 = 0;
}

static void lnv_fake_msg_iter_get_basic_(LnvDBusMessageIter_ *iter, void *value)
{
    LnvFakeMsg_ *m = (LnvFakeMsg_ *)iter->dummy1;
    if (iter->dummy3 == 1u && (m->arg_type == LNV_DBUS_TYPE_UINT32_ || m->arg_type == LNV_DBUS_TYPE_BOOLEAN_)) {
        *(uint32_t *)value = m->u32_val;
    } else if (iter->dummy3 == 2u && iter->pad1 >= 0 && iter->pad1 < 3) {
        *(double *)value = m->rgb[iter->pad1];
    }
}

static int lnv_fake_msg_iter_next_(LnvDBusMessageIter_ *iter)
{
    if (iter->dummy3 == 2u && iter->pad1 < 2) {
        iter->pad1++;
        return 1;
    }
    return 0;
}

static int lnv_fake_conn_send_(LnvDBusConnection_ *conn, LnvDBusMessage_ *msg, uint32_t *client_serial)
{
    LnvFakeConn_ *c = (LnvFakeConn_ *)conn;
    LnvFakeMsg_ *req = (LnvFakeMsg_ *)msg;
    uint32_t serial = ++c->next_serial;
    uint32_t u32 = 0u;
    double rgb[3] = {0.0, 0.0, 0.0};
    bool emit_change = false;
    LnvLinuxPortalFakeKind_ kind;

    if (client_serial != NULL) *client_serial = serial;
    lnv_atomic_fetch_add_u32(&c->fake->read_count, 1u, LNV_ORDER_ACQ_REL);
    kind = c->fake->on_read(c->fake->user, req->ns, req->key, &u32, rgb, &emit_change);
    if (emit_change) {
        LnvFakeMsg_ *sig = (LnvFakeMsg_ *)calloc(1u, sizeof(*sig));
        if (sig != NULL) {
            sig->type = LNV_DBUS_MESSAGE_TYPE_SIGNAL_;
            lnv_fake_push_(c, sig);
        }
    }
    if (kind == LNV_PORTAL_FAKE_HANG_) {
        return 1;
    }
    {
        LnvFakeMsg_ *rep = (LnvFakeMsg_ *)calloc(1u, sizeof(*rep));
        if (rep == NULL) return 0;
        rep->reply_serial = serial;
        if (kind == LNV_PORTAL_FAKE_ERROR_) {
            rep->type = LNV_DBUS_MESSAGE_TYPE_ERROR_;
        } else {
            rep->type = 2; /* METHOD_RETURN */
            if (kind == LNV_PORTAL_FAKE_UINT32_) {
                rep->arg_type = LNV_DBUS_TYPE_UINT32_;
                rep->u32_val = u32;
            } else if (kind == LNV_PORTAL_FAKE_BOOL_) {
                rep->arg_type = LNV_DBUS_TYPE_BOOLEAN_;
                rep->u32_val = u32;
            } else if (kind == LNV_PORTAL_FAKE_RGB_) {
                rep->arg_type = LNV_DBUS_TYPE_STRUCT_;
                memcpy(rep->rgb, rgb, sizeof(rgb));
            }
        }
        lnv_fake_push_(c, rep);
    }
    return 1;
}

static LnvDBusMessage_ *lnv_fake_conn_pop_(LnvDBusConnection_ *conn)
{
    LnvFakeConn_ *c = (LnvFakeConn_ *)conn;
    LnvFakeMsg_ *m = c->head;
    if (m != NULL) {
        c->head = m->next;
        if (c->head == NULL) c->tail = NULL;
        m->next = NULL;
    }
    return (LnvDBusMessage_ *)m;
}

static int lnv_fake_conn_rw_(LnvDBusConnection_ *conn, int timeout_ms)
{
    LNV_UNUSED(conn); LNV_UNUSED(timeout_ms);
    return 1;
}

static int lnv_fake_conn_get_fd_(LnvDBusConnection_ *conn, int *fd)
{
    LNV_UNUSED(conn);
    if (fd != NULL) *fd = -1;
    return 0;
}

void *lnv_linux_system_prefs_create_fake_for_test_(LnvPlatform *p, LnvLinuxPortalFakeState_ *fake,
                                                   int timeout_ms, bool start_thread)
{
    LnvLinuxSysPrefs_ *st;
    LnvFakeConn_ *c;
    if (p == NULL || fake == NULL) return NULL;
    st = (LnvLinuxSysPrefs_ *)lnv_alloc(p->allocator, sizeof(*st), LNV_ALIGNOF(LnvLinuxSysPrefs_));
    c = (LnvFakeConn_ *)lnv_alloc(p->allocator, sizeof(*c), LNV_ALIGNOF(LnvFakeConn_));
    if (st == NULL || c == NULL) {
        if (st != NULL) lnv_free(p->allocator, st, sizeof(*st), LNV_ALIGNOF(LnvLinuxSysPrefs_));
        if (c != NULL) lnv_free(p->allocator, c, sizeof(*c), LNV_ALIGNOF(LnvFakeConn_));
        return NULL;
    }
    memset(st, 0, sizeof(*st));
    memset(c, 0, sizeof(*c));
    c->fake = fake;
    st->conn = (LnvDBusConnection_ *)c;
    st->external_conn = true;
    st->timeout_ms = timeout_ms > 0 ? timeout_ms : LNV_DBUS_TIMEOUT_MS_;
    st->stop_pipe[0] = -1;
    st->stop_pipe[1] = -1;
    st->cached = lnv_system_prefs_default();
    st->api.conn_read_write = lnv_fake_conn_rw_;
    st->api.conn_pop_message = lnv_fake_conn_pop_;
    st->api.conn_get_unix_fd = lnv_fake_conn_get_fd_;
    st->api.conn_send = lnv_fake_conn_send_;
    st->api.msg_new_method_call = lnv_fake_msg_new_;
    st->api.msg_unref = lnv_fake_msg_unref_;
    st->api.msg_get_type = lnv_fake_msg_get_type_;
    st->api.msg_get_reply_serial = lnv_fake_msg_get_reply_serial_;
    st->api.msg_is_signal = lnv_fake_msg_is_signal_;
    st->api.msg_append_args = lnv_fake_msg_append_args_;
    st->api.msg_iter_init = lnv_fake_msg_iter_init_;
    st->api.msg_iter_get_arg_type = lnv_fake_msg_iter_get_arg_type_;
    st->api.msg_iter_recurse = lnv_fake_msg_iter_recurse_;
    st->api.msg_iter_get_basic = lnv_fake_msg_iter_get_basic_;
    st->api.msg_iter_next = lnv_fake_msg_iter_next_;
    if (lnv_mutex_init(&st->mu) != LNV_OK || pipe2(st->stop_pipe, O_CLOEXEC) != 0) {
        if (st->stop_pipe[0] >= 0) close(st->stop_pipe[0]);
        if (st->stop_pipe[1] >= 0) close(st->stop_pipe[1]);
        lnv_free(p->allocator, c, sizeof(*c), LNV_ALIGNOF(LnvFakeConn_));
        lnv_free(p->allocator, st, sizeof(*st), LNV_ALIGNOF(LnvLinuxSysPrefs_));
        return NULL;
    }
    st->has_mu = true;
    if (start_thread &&
        lnv_thread_create(p->allocator, lnv_linux_system_prefs_thread_, st, "lnv-sysprefs-t", &st->thread) != LNV_OK) {
        close(st->stop_pipe[0]);
        close(st->stop_pipe[1]);
        lnv_mutex_destroy(&st->mu);
        lnv_free(p->allocator, c, sizeof(*c), LNV_ALIGNOF(LnvFakeConn_));
        lnv_free(p->allocator, st, sizeof(*st), LNV_ALIGNOF(LnvLinuxSysPrefs_));
        return NULL;
    }
    return st;
}

bool lnv_linux_system_prefs_refresh_for_test_(void *state)
{
    LnvLinuxSysPrefs_ *st = (LnvLinuxSysPrefs_ *)state;
    if (st == NULL) return false;
    return lnv_linux_system_prefs_refresh_locked_owner_(st);
}

bool lnv_linux_system_prefs_drain_for_test_(void *state)
{
    LnvLinuxSysPrefs_ *st = (LnvLinuxSysPrefs_ *)state;
    bool saw;
    if (st == NULL) return false;
    saw = lnv_linux_system_prefs_drain_queue_(st);
    if (st->external_conn && st->conn != NULL) {
        LnvFakeConn_ *c = (LnvFakeConn_ *)st->conn;
        while (c->head != NULL) {
            LnvFakeMsg_ *m = c->head;
            c->head = m->next;
            free(m);
        }
        c->tail = NULL;
    }
    return saw;
}

#endif /* __linux__ && !__ANDROID__ */
