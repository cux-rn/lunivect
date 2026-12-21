/*
 * Lunivect Platform - Linux XDG Desktop Portal system preferences via runtime dlopen (RFC-0026 §6.1).
 * SPDX-License-Identifier: MIT
 *
 * Loads libdbus-1.so.3 dynamically at runtime with zero link-time or header dependency.
 * Skips silently (leaving known_mask = 0) when DBUS_SESSION_BUS_ADDRESS is unset, libdbus-1.so.3
 * is missing, or the portal daemon is unavailable. Never calls dbus_shutdown() and disables
 * exit-on-disconnect so desktop/Xvfb teardown cannot terminate the host process.
 */
#include "platform_internal.h"

#if defined(__linux__) && !defined(__ANDROID__)

#include <dlfcn.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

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
#define LNV_DBUS_TIMEOUT_MS_          100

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

void *lnv_linux_system_prefs_init_(LnvPlatform *p)
{
    const char *addr = getenv("DBUS_SESSION_BUS_ADDRESS");
    LnvLinuxSysPrefs_ *st;
    LnvDBusError_ err;
    void *lib;

    if (p == NULL || addr == NULL || addr[0] == '\0') return NULL;
    lib = dlopen("libdbus-1.so.3", RTLD_LAZY | RTLD_LOCAL);
    if (lib == NULL) return NULL;
    st = (LnvLinuxSysPrefs_ *)lnv_alloc(p->allocator, sizeof(LnvLinuxSysPrefs_), LNV_ALIGNOF(LnvLinuxSysPrefs_));
    if (st == NULL) return NULL;
    memset(st, 0, sizeof(*st));
    st->lib = lib;
    if (!lnv_dbus_load_api_(lib, &st->api)) {
        lnv_free(p->allocator, st, sizeof(LnvLinuxSysPrefs_), LNV_ALIGNOF(LnvLinuxSysPrefs_));
        return NULL;
    }
    memset(&err, 0, sizeof(err));
    st->api.error_init(&err);
    st->conn = st->api.bus_get_private(LNV_DBUS_BUS_SESSION_, &err);
    if (st->conn == NULL || st->api.error_is_set(&err)) {
        st->api.error_free(&err);
        if (st->conn != NULL) {
            st->api.conn_close(st->conn);
            st->api.conn_unref(st->conn);
        }
        lnv_free(p->allocator, st, sizeof(LnvLinuxSysPrefs_), LNV_ALIGNOF(LnvLinuxSysPrefs_));
        return NULL;
    }
    st->api.conn_set_exit_on_disconnect(st->conn, 0u);
    memset(&err, 0, sizeof(err));
    st->api.error_init(&err);
    st->api.bus_add_match(st->conn,
                          "type='signal',interface='org.freedesktop.portal.Settings',member='SettingChanged'",
                          &err);
    st->api.error_free(&err);
    return st;
}

void lnv_linux_system_prefs_destroy_(LnvPlatform *p, void *state)
{
    LnvLinuxSysPrefs_ *st = (LnvLinuxSysPrefs_ *)state;
    if (st == NULL) return;
    if (st->conn != NULL) {
        st->api.conn_close(st->conn);
        st->api.conn_unref(st->conn);
        st->conn = NULL;
    }
    /* Intentionally keep libdbus-1.so.3 loaded to avoid dlclose TLS/atexit crashes. */
    lnv_free(p->allocator, st, sizeof(LnvLinuxSysPrefs_), LNV_ALIGNOF(LnvLinuxSysPrefs_));
}

bool lnv_linux_system_prefs_take_dirty_(void *state)
{
    LnvLinuxSysPrefs_ *st = (LnvLinuxSysPrefs_ *)state;
    bool dirty = false;
    LnvDBusMessage_ *msg;
    if (st == NULL || st->conn == NULL) return false;
    (void)st->api.conn_read_write(st->conn, 0);
    while ((msg = st->api.conn_pop_message(st->conn)) != NULL) {
        if (st->api.msg_get_type(msg) == LNV_DBUS_MESSAGE_TYPE_SIGNAL_ &&
            st->api.msg_is_signal(msg, "org.freedesktop.portal.Settings", "SettingChanged")) {
            dirty = true;
        }
        st->api.msg_unref(msg);
    }
    return dirty;
}

LnvResult lnv_linux_system_prefs_query_(void *state, LnvSystemPrefs *out)
{
    LnvLinuxSysPrefs_ *st = (LnvLinuxSysPrefs_ *)state;
    LnvDBusMessageIter_ val;
    LnvDBusMessage_ *reply;

    if (out == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (st == NULL || st->conn == NULL) return LNV_OK;

    /* 1. Contrast preference: 0 = no preference, 1 = high contrast. */
    memset(&val, 0, sizeof(val));
    reply = lnv_linux_portal_read_(st, "org.freedesktop.appearance", "contrast", &val);
    if (reply != NULL) {
        if (st->api.msg_iter_get_arg_type(&val) == LNV_DBUS_TYPE_UINT32_) {
            uint32_t v = 0u;
            st->api.msg_iter_get_basic(&val, &v);
            out->high_contrast = (v == 1u);
            out->known_mask |= LNV_SYS_PREF_HIGH_CONTRAST_KNOWN;
        }
        st->api.msg_unref(reply);
    }

    /* 2. Fallback theme (color-scheme: 1 = dark, 2 = light) when SDL reported unknown. */
    if (out->theme == LNV_THEME_UNKNOWN) {
        memset(&val, 0, sizeof(val));
        reply = lnv_linux_portal_read_(st, "org.freedesktop.appearance", "color-scheme", &val);
        if (reply != NULL) {
            if (st->api.msg_iter_get_arg_type(&val) == LNV_DBUS_TYPE_UINT32_) {
                uint32_t v = 0u;
                st->api.msg_iter_get_basic(&val, &v);
                if (v == 1u) out->theme = LNV_THEME_DARK;
                else if (v == 2u) out->theme = LNV_THEME_LIGHT;
            }
            st->api.msg_unref(reply);
        }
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
            if (ok && lnv_system_prefs_color_from_srgb_f64_(rgb[0], rgb[1], rgb[2], &out->accent_color)) {
                out->known_mask |= LNV_SYS_PREF_ACCENT_COLOR_KNOWN;
            }
        }
        st->api.msg_unref(reply);
    }

    /* 4. Reduced motion via org.gnome.desktop.interface enable-animations (bool). */
    memset(&val, 0, sizeof(val));
    reply = lnv_linux_portal_read_(st, "org.gnome.desktop.interface", "enable-animations", &val);
    if (reply != NULL) {
        if (st->api.msg_iter_get_arg_type(&val) == LNV_DBUS_TYPE_BOOLEAN_) {
            uint32_t enabled = 1u;
            st->api.msg_iter_get_basic(&val, &enabled);
            out->reduced_motion = (enabled == 0u);
            out->known_mask |= LNV_SYS_PREF_REDUCED_MOTION_KNOWN;
        }
        st->api.msg_unref(reply);
    }

    return LNV_OK;
}

#endif /* __linux__ && !__ANDROID__ */
