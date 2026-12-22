/*
 * Lunivect Platform - Linux XDG Desktop Portal system preferences (RFC-0026 §6.1, RFC-0031 §3).
 * SPDX-License-Identifier: MIT
 *
 * Attaches as a client on the platform's single shared async D-Bus worker (dbus_linux_internal.c)
 * so system preferences and MPRIS2 media controls share ONE thread and ONE session-bus connection.
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1
#endif
#include "dbus_linux_internal.h"

#if defined(__linux__) && !defined(__ANDROID__)

#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define LNV_SYSPREFS_RETRY_MAX_ 4

typedef struct LnvLinuxSysPrefs_ {
    LnvLinuxDBus_ *bus;
    bool owns_bus;
    void *fake_conn;
    int timeout_ms;
    bool saw_change;
    bool has_mu;
    int retries;
    int retry_ms;
    LnvMutex mu;
    LnvAtomicU32 dirty;
    LnvSystemPrefs cached;
} LnvLinuxSysPrefs_;

static LnvDBusMessage_ *lnv_linux_portal_read_(LnvLinuxSysPrefs_ *st,
                                               const char *ns, const char *key,
                                               LnvDBusMessageIter_ *out_val,
                                               bool *out_aborted)
{
    const LnvDBusApi_ *api;
    LnvDBusMessage_ *msg;
    LnvDBusMessage_ *reply;
    LnvDBusMessageIter_ it;
    int depth;
    const char *p_ns = ns;
    const char *p_key = key;

    if (out_aborted != NULL) *out_aborted = false;
    if (st == NULL || st->bus == NULL || lnv_linux_dbus_conn_(st->bus) == NULL) return NULL;
    if (lnv_linux_dbus_stopping_(st->bus)) {
        if (out_aborted != NULL) *out_aborted = true;
        return NULL;
    }
    api = lnv_linux_dbus_api_(st->bus);
    if (api == NULL) return NULL;
    msg = api->msg_new_method_call("org.freedesktop.portal.Desktop",
                                   "/org/freedesktop/portal/desktop",
                                   "org.freedesktop.portal.Settings",
                                   "Read");
    if (msg == NULL) return NULL;
    if (!api->msg_append_args(msg,
                              LNV_DBUS_TYPE_STRING_, &p_ns,
                              LNV_DBUS_TYPE_STRING_, &p_key,
                              LNV_DBUS_TYPE_INVALID_)) {
        api->msg_unref(msg);
        return NULL;
    }
    reply = lnv_linux_dbus_call_(st->bus, msg, st->timeout_ms, out_aborted);
    api->msg_unref(msg);
    if (reply == NULL) return NULL;

    if (api->msg_get_type(reply) == LNV_DBUS_MESSAGE_TYPE_ERROR_) {
        api->msg_unref(reply);
        return NULL;
    }
    memset(&it, 0, sizeof(it));
    if (!api->msg_iter_init(reply, &it)) {
        api->msg_unref(reply);
        return NULL;
    }
    /* Portal Settings.Read returns v->v->T; unwrap up to 4 variant layers defensively. */
    for (depth = 0; depth < 4 && api->msg_iter_get_arg_type(&it) == LNV_DBUS_TYPE_VARIANT_; ++depth) {
        LnvDBusMessageIter_ sub;
        memset(&sub, 0, sizeof(sub));
        api->msg_iter_recurse(&it, &sub);
        it = sub;
    }
    *out_val = it;
    return reply;
}

static bool lnv_linux_system_prefs_refresh_locked_owner_(LnvLinuxSysPrefs_ *st)
{
    const LnvDBusApi_ *api;
    LnvSystemPrefs snap = lnv_system_prefs_default();
    LnvDBusMessageIter_ val;
    LnvDBusMessage_ *reply;
    bool aborted = false;
    bool changed = false;

    if (st == NULL || st->bus == NULL || lnv_linux_dbus_conn_(st->bus) == NULL) return false;
    if (lnv_linux_dbus_stopping_(st->bus)) return false;
    api = lnv_linux_dbus_api_(st->bus);

    /* 1. Contrast preference: 0 = no preference, 1 = high contrast. */
    memset(&val, 0, sizeof(val));
    reply = lnv_linux_portal_read_(st, "org.freedesktop.appearance", "contrast", &val, &aborted);
    if (aborted) return false;
    if (reply != NULL) {
        if (api->msg_iter_get_arg_type(&val) == LNV_DBUS_TYPE_UINT32_) {
            uint32_t v = 0u;
            api->msg_iter_get_basic(&val, &v);
            snap.high_contrast = (v == 1u);
            snap.known_mask |= LNV_SYS_PREF_HIGH_CONTRAST_KNOWN;
        }
        api->msg_unref(reply);
    }

    if (lnv_linux_dbus_stopping_(st->bus)) return false;
    /* 2. Fallback theme (color-scheme: 1 = dark, 2 = light) when SDL reported unknown. */
    memset(&val, 0, sizeof(val));
    reply = lnv_linux_portal_read_(st, "org.freedesktop.appearance", "color-scheme", &val, &aborted);
    if (aborted) return false;
    if (reply != NULL) {
        if (api->msg_iter_get_arg_type(&val) == LNV_DBUS_TYPE_UINT32_) {
            uint32_t v = 0u;
            api->msg_iter_get_basic(&val, &v);
            if (v == 1u) snap.theme = LNV_THEME_DARK;
            else if (v == 2u) snap.theme = LNV_THEME_LIGHT;
        }
        api->msg_unref(reply);
    }

    if (lnv_linux_dbus_stopping_(st->bus)) return false;
    /* 3. Accent color: struct (ddd) with sRGB channels in [0, 1]. */
    memset(&val, 0, sizeof(val));
    reply = lnv_linux_portal_read_(st, "org.freedesktop.appearance", "accent-color", &val, &aborted);
    if (aborted) return false;
    if (reply != NULL) {
        if (api->msg_iter_get_arg_type(&val) == LNV_DBUS_TYPE_STRUCT_) {
            LnvDBusMessageIter_ sub;
            double rgb[3] = {0.0, 0.0, 0.0};
            int i;
            bool ok = true;
            memset(&sub, 0, sizeof(sub));
            api->msg_iter_recurse(&val, &sub);
            for (i = 0; i < 3; ++i) {
                if (api->msg_iter_get_arg_type(&sub) != LNV_DBUS_TYPE_DOUBLE_) {
                    ok = false;
                    break;
                }
                api->msg_iter_get_basic(&sub, &rgb[i]);
                if (i < 2 && !api->msg_iter_next(&sub)) {
                    ok = false;
                    break;
                }
            }
            if (ok && lnv_system_prefs_color_from_srgb_f64_(rgb[0], rgb[1], rgb[2], &snap.accent_color)) {
                snap.known_mask |= LNV_SYS_PREF_ACCENT_COLOR_KNOWN;
            }
        }
        api->msg_unref(reply);
    }

    if (lnv_linux_dbus_stopping_(st->bus)) return false;
    /* 4. Reduced motion: prefer org.freedesktop.appearance/reduced-motion, then gnome enable-animations. */
    memset(&val, 0, sizeof(val));
    reply = lnv_linux_portal_read_(st, "org.freedesktop.appearance", "reduced-motion", &val, &aborted);
    if (aborted) return false;
    if (reply != NULL) {
        if (api->msg_iter_get_arg_type(&val) == LNV_DBUS_TYPE_UINT32_) {
            uint32_t pref = 0u;
            api->msg_iter_get_basic(&val, &pref);
            snap.reduced_motion = (pref == 1u);
            snap.known_mask |= LNV_SYS_PREF_REDUCED_MOTION_KNOWN;
        }
        api->msg_unref(reply);
    }
    if ((snap.known_mask & LNV_SYS_PREF_REDUCED_MOTION_KNOWN) == 0u) {
        if (lnv_linux_dbus_stopping_(st->bus)) return false;
        memset(&val, 0, sizeof(val));
        reply = lnv_linux_portal_read_(st, "org.gnome.desktop.interface", "enable-animations", &val, &aborted);
        if (aborted) return false;
        if (reply != NULL) {
            if (api->msg_iter_get_arg_type(&val) == LNV_DBUS_TYPE_BOOLEAN_) {
                uint32_t enabled = 1u;
                api->msg_iter_get_basic(&val, &enabled);
                snap.reduced_motion = (enabled == 0u);
                snap.known_mask |= LNV_SYS_PREF_REDUCED_MOTION_KNOWN;
            }
            api->msg_unref(reply);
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
        lnv_linux_dbus_wake_owner_(st->bus);
    }
    return true;
}

static bool lnv_linux_system_prefs_has_known_(LnvLinuxSysPrefs_ *st)
{
    bool known;
    lnv_mutex_lock(&st->mu);
    known = (st->cached.known_mask != 0u || st->cached.theme != LNV_THEME_UNKNOWN);
    lnv_mutex_unlock(&st->mu);
    return known;
}

static void lnv_sysprefs_on_ready_(LnvLinuxDBus_ *bus, void *ctx)
{
    LnvLinuxSysPrefs_ *st = (LnvLinuxSysPrefs_ *)ctx;
    const LnvDBusApi_ *api = lnv_linux_dbus_api_(bus);
    LnvDBusConnection_ *conn = lnv_linux_dbus_conn_(bus);
    if (api != NULL && api->bus_add_match != NULL && conn != NULL) {
        api->bus_add_match(conn,
                           "type='signal',interface='org.freedesktop.portal.Settings',member='SettingChanged'",
                           NULL);
    }
    if (!lnv_linux_dbus_stopping_(bus)) {
        (void)lnv_linux_system_prefs_refresh_locked_owner_(st);
    }
}

static void lnv_sysprefs_on_message_(LnvLinuxDBus_ *bus, void *ctx, LnvDBusMessage_ *msg)
{
    LnvLinuxSysPrefs_ *st = (LnvLinuxSysPrefs_ *)ctx;
    const LnvDBusApi_ *api = lnv_linux_dbus_api_(bus);
    if (api == NULL) return;
    if (api->msg_get_type(msg) == LNV_DBUS_MESSAGE_TYPE_SIGNAL_ &&
        api->msg_is_signal(msg, "org.freedesktop.portal.Settings", "SettingChanged")) {
        if (!lnv_linux_dbus_stopping_(bus)) {
            (void)lnv_linux_system_prefs_refresh_locked_owner_(st);
        }
    }
}

static int lnv_sysprefs_next_wait_ms_(LnvLinuxDBus_ *bus, void *ctx)
{
    LnvLinuxSysPrefs_ *st = (LnvLinuxSysPrefs_ *)ctx;
    LNV_UNUSED(bus);
    if (st->retries < LNV_SYSPREFS_RETRY_MAX_ && !lnv_linux_system_prefs_has_known_(st)) {
        return st->retry_ms;
    }
    return -1;
}

static void lnv_sysprefs_on_timeout_(LnvLinuxDBus_ *bus, void *ctx)
{
    LnvLinuxSysPrefs_ *st = (LnvLinuxSysPrefs_ *)ctx;
    if (st->retries < LNV_SYSPREFS_RETRY_MAX_ && !lnv_linux_system_prefs_has_known_(st)) {
        st->retries++;
        if (st->retry_ms < 2000) st->retry_ms *= 2;
        if (!lnv_linux_dbus_stopping_(bus)) {
            (void)lnv_linux_system_prefs_refresh_locked_owner_(st);
        }
    }
}

void *lnv_linux_system_prefs_init_shared_(LnvPlatform *p, void *shared_dbus, uint32_t wake_type)
{
    LnvLinuxSysPrefs_ *st;
    LnvLinuxDBus_ *bus = (LnvLinuxDBus_ *)shared_dbus;
    bool owns_bus = false;
    LnvDBusClientHooks_ hooks;

    if (p == NULL) return NULL;
    if (bus == NULL) {
        bus = lnv_linux_dbus_create_(p, wake_type);
        if (bus == NULL) return NULL;
        owns_bus = true;
    }
    st = (LnvLinuxSysPrefs_ *)lnv_alloc(p->allocator, sizeof(*st), LNV_ALIGNOF(LnvLinuxSysPrefs_));
    if (st == NULL) {
        if (owns_bus) lnv_linux_dbus_destroy_(p, bus);
        return NULL;
    }
    memset(st, 0, sizeof(*st));
    st->bus = bus;
    st->owns_bus = owns_bus;
    st->timeout_ms = LNV_DBUS_TIMEOUT_MS_;
    st->retry_ms = 250;
    st->cached = lnv_system_prefs_default();
    if (lnv_mutex_init(&st->mu) != LNV_OK) {
        if (owns_bus) lnv_linux_dbus_destroy_(p, bus);
        lnv_free(p->allocator, st, sizeof(*st), LNV_ALIGNOF(LnvLinuxSysPrefs_));
        return NULL;
    }
    st->has_mu = true;
    memset(&hooks, 0, sizeof(hooks));
    hooks.ctx = st;
    hooks.on_ready = lnv_sysprefs_on_ready_;
    hooks.on_message = lnv_sysprefs_on_message_;
    hooks.next_wait_ms = lnv_sysprefs_next_wait_ms_;
    hooks.on_timeout = lnv_sysprefs_on_timeout_;
    lnv_linux_dbus_set_client_(bus, LNV_DBUS_SLOT_SYS_PREFS_, &hooks);
    return st;
}

void *lnv_linux_system_prefs_init_(LnvPlatform *p, uint32_t wake_type)
{
    return lnv_linux_system_prefs_init_shared_(p, NULL, wake_type);
}

static void lnv_fake_conn_destroy_(LnvPlatform *p, void *conn);

void lnv_linux_system_prefs_detach_bus_(void *state)
{
    LnvLinuxSysPrefs_ *st = (LnvLinuxSysPrefs_ *)state;
    if (st != NULL) st->bus = NULL;
}

void lnv_linux_system_prefs_destroy_(LnvPlatform *p, void *state)
{
    LnvLinuxSysPrefs_ *st = (LnvLinuxSysPrefs_ *)state;
    if (st == NULL) return;
    if (st->bus != NULL) {
        if (st->owns_bus) {
            lnv_linux_dbus_destroy_(p, st->bus);
        } else {
            lnv_linux_dbus_clear_client_(st->bus, LNV_DBUS_SLOT_SYS_PREFS_);
        }
        st->bus = NULL;
    }
    if (st->has_mu) lnv_mutex_destroy(&st->mu);
    if (st->fake_conn != NULL && st->owns_bus) {
        lnv_fake_conn_destroy_(p, st->fake_conn);
        st->fake_conn = NULL;
    }
    lnv_free(p->allocator, st, sizeof(*st), LNV_ALIGNOF(LnvLinuxSysPrefs_));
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
    iter->dummy3 = 0u;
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
            rep->type = LNV_DBUS_MESSAGE_TYPE_METHOD_RETURN_;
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
    LnvDBusApi_ api;
    LnvDBusClientHooks_ hooks;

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
    memset(&api, 0, sizeof(api));
    c->fake = fake;
    st->fake_conn = c;
    st->owns_bus = true;
    st->timeout_ms = timeout_ms > 0 ? timeout_ms : LNV_DBUS_TIMEOUT_MS_;
    st->retry_ms = 250;
    st->cached = lnv_system_prefs_default();
    api.conn_read_write = lnv_fake_conn_rw_;
    api.conn_pop_message = lnv_fake_conn_pop_;
    api.conn_get_unix_fd = lnv_fake_conn_get_fd_;
    api.conn_send = lnv_fake_conn_send_;
    api.msg_new_method_call = lnv_fake_msg_new_;
    api.msg_unref = lnv_fake_msg_unref_;
    api.msg_get_type = lnv_fake_msg_get_type_;
    api.msg_get_reply_serial = lnv_fake_msg_get_reply_serial_;
    api.msg_is_signal = lnv_fake_msg_is_signal_;
    api.msg_append_args = lnv_fake_msg_append_args_;
    api.msg_iter_init = lnv_fake_msg_iter_init_;
    api.msg_iter_get_arg_type = lnv_fake_msg_iter_get_arg_type_;
    api.msg_iter_recurse = lnv_fake_msg_iter_recurse_;
    api.msg_iter_get_basic = lnv_fake_msg_iter_get_basic_;
    api.msg_iter_next = lnv_fake_msg_iter_next_;
    if (lnv_mutex_init(&st->mu) != LNV_OK) {
        lnv_free(p->allocator, c, sizeof(*c), LNV_ALIGNOF(LnvFakeConn_));
        lnv_free(p->allocator, st, sizeof(*st), LNV_ALIGNOF(LnvLinuxSysPrefs_));
        return NULL;
    }
    st->has_mu = true;
    st->bus = lnv_linux_dbus_create_fake_for_test_(p, &api, (LnvDBusConnection_ *)c,
                                                   st->timeout_ms, false);
    if (st->bus == NULL) {
        lnv_mutex_destroy(&st->mu);
        lnv_free(p->allocator, c, sizeof(*c), LNV_ALIGNOF(LnvFakeConn_));
        lnv_free(p->allocator, st, sizeof(*st), LNV_ALIGNOF(LnvLinuxSysPrefs_));
        return NULL;
    }
    if (start_thread) {
        /* Replace with threaded fake bus after setting client so on_ready runs immediately. */
        lnv_linux_dbus_destroy_(p, st->bus);
        st->bus = lnv_linux_dbus_create_fake_for_test_(p, &api, (LnvDBusConnection_ *)c,
                                                       st->timeout_ms, true);
        if (st->bus == NULL) {
            lnv_mutex_destroy(&st->mu);
            lnv_free(p->allocator, c, sizeof(*c), LNV_ALIGNOF(LnvFakeConn_));
            lnv_free(p->allocator, st, sizeof(*st), LNV_ALIGNOF(LnvLinuxSysPrefs_));
            return NULL;
        }
        memset(&hooks, 0, sizeof(hooks));
        hooks.ctx = st;
        hooks.on_ready = lnv_sysprefs_on_ready_;
        hooks.on_message = lnv_sysprefs_on_message_;
        hooks.next_wait_ms = lnv_sysprefs_next_wait_ms_;
        hooks.on_timeout = lnv_sysprefs_on_timeout_;
        lnv_linux_dbus_set_client_(st->bus, LNV_DBUS_SLOT_SYS_PREFS_, &hooks);
    }
    return st;
}

void *lnv_linux_system_prefs_create_shared_fake_for_test_(LnvPlatform *p, LnvLinuxPortalFakeState_ *fake,
                                                          int timeout_ms, LnvLinuxDBus_ **out_bus,
                                                          void **out_fake_conn)
{
    LnvLinuxSysPrefs_ *st;
    LnvFakeConn_ *c;
    LnvDBusApi_ api;
    LnvDBusClientHooks_ hooks;

    if (out_bus != NULL) *out_bus = NULL;
    if (out_fake_conn != NULL) *out_fake_conn = NULL;
    if (p == NULL || fake == NULL || out_bus == NULL || out_fake_conn == NULL) return NULL;
    st = (LnvLinuxSysPrefs_ *)lnv_alloc(p->allocator, sizeof(*st), LNV_ALIGNOF(LnvLinuxSysPrefs_));
    c = (LnvFakeConn_ *)lnv_alloc(p->allocator, sizeof(*c), LNV_ALIGNOF(LnvFakeConn_));
    if (st == NULL || c == NULL) {
        if (st != NULL) lnv_free(p->allocator, st, sizeof(*st), LNV_ALIGNOF(LnvLinuxSysPrefs_));
        if (c != NULL) lnv_free(p->allocator, c, sizeof(*c), LNV_ALIGNOF(LnvFakeConn_));
        return NULL;
    }
    memset(st, 0, sizeof(*st));
    memset(c, 0, sizeof(*c));
    memset(&api, 0, sizeof(api));
    c->fake = fake;
    st->fake_conn = c;
    st->owns_bus = false;
    st->timeout_ms = timeout_ms > 0 ? timeout_ms : LNV_DBUS_TIMEOUT_MS_;
    st->retry_ms = 250;
    st->cached = lnv_system_prefs_default();
    api.conn_read_write = lnv_fake_conn_rw_;
    api.conn_pop_message = lnv_fake_conn_pop_;
    api.conn_get_unix_fd = lnv_fake_conn_get_fd_;
    api.conn_send = lnv_fake_conn_send_;
    api.msg_new_method_call = lnv_fake_msg_new_;
    api.msg_unref = lnv_fake_msg_unref_;
    api.msg_get_type = lnv_fake_msg_get_type_;
    api.msg_get_reply_serial = lnv_fake_msg_get_reply_serial_;
    api.msg_is_signal = lnv_fake_msg_is_signal_;
    api.msg_append_args = lnv_fake_msg_append_args_;
    api.msg_iter_init = lnv_fake_msg_iter_init_;
    api.msg_iter_get_arg_type = lnv_fake_msg_iter_get_arg_type_;
    api.msg_iter_recurse = lnv_fake_msg_iter_recurse_;
    api.msg_iter_get_basic = lnv_fake_msg_iter_get_basic_;
    api.msg_iter_next = lnv_fake_msg_iter_next_;
    if (lnv_mutex_init(&st->mu) != LNV_OK) {
        lnv_free(p->allocator, c, sizeof(*c), LNV_ALIGNOF(LnvFakeConn_));
        lnv_free(p->allocator, st, sizeof(*st), LNV_ALIGNOF(LnvLinuxSysPrefs_));
        return NULL;
    }
    st->has_mu = true;
    st->bus = lnv_linux_dbus_create_fake_for_test_(p, &api, (LnvDBusConnection_ *)c,
                                                   st->timeout_ms, true);
    if (st->bus == NULL) {
        lnv_mutex_destroy(&st->mu);
        lnv_free(p->allocator, c, sizeof(*c), LNV_ALIGNOF(LnvFakeConn_));
        lnv_free(p->allocator, st, sizeof(*st), LNV_ALIGNOF(LnvLinuxSysPrefs_));
        return NULL;
    }
    memset(&hooks, 0, sizeof(hooks));
    hooks.ctx = st;
    hooks.on_ready = lnv_sysprefs_on_ready_;
    hooks.on_message = lnv_sysprefs_on_message_;
    hooks.next_wait_ms = lnv_sysprefs_next_wait_ms_;
    hooks.on_timeout = lnv_sysprefs_on_timeout_;
    lnv_linux_dbus_set_client_(st->bus, LNV_DBUS_SLOT_SYS_PREFS_, &hooks);
    *out_bus = st->bus;
    *out_fake_conn = c;
    return st;
}

void lnv_linux_system_prefs_free_fake_conn_for_test_(LnvPlatform *p, void *fake_conn)
{
    if (fake_conn != NULL) lnv_fake_conn_destroy_(p, fake_conn);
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
    bool saw = false;
    LnvDBusMessage_ *m;
    if (st == NULL || st->bus == NULL) return false;
    while ((m = lnv_linux_dbus_pop_msg_for_test_(st->bus)) != NULL) {
        const LnvDBusApi_ *api = lnv_linux_dbus_api_(st->bus);
        if (api == NULL) break;
        if (api->msg_get_type(m) == LNV_DBUS_MESSAGE_TYPE_SIGNAL_ &&
            api->msg_is_signal(m, "org.freedesktop.portal.Settings", "SettingChanged")) {
            saw = true;
        }
        api->msg_unref(m);
    }
    if (st->fake_conn != NULL) {
        LnvFakeConn_ *c = (LnvFakeConn_ *)st->fake_conn;
        while (c->head != NULL) {
            LnvFakeMsg_ *fm = c->head;
            if (fm->type == LNV_DBUS_MESSAGE_TYPE_SIGNAL_) saw = true;
            c->head = fm->next;
            free(fm);
        }
        c->tail = NULL;
    }
    return saw;
}

uint64_t lnv_linux_system_prefs_dbus_tid_for_test_(const void *sys_prefs_state)
{
    const LnvLinuxSysPrefs_ *st = (const LnvLinuxSysPrefs_ *)sys_prefs_state;
    return (st != NULL && st->bus != NULL) ? lnv_linux_dbus_worker_tid_(st->bus) : 0ull;
}

#endif /* __linux__ && !__ANDROID__ */
