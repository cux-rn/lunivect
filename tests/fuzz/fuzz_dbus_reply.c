/*
 * Fuzz target: Linux D-Bus reply & incoming MPRIS2 method-call parsers
 * (src/platform/system_prefs_linux.c, src/platform/media_controls_linux.c).
 * SPDX-License-Identifier: MIT
 *
 * Feeds arbitrary fuzz-built D-Bus message trees (nested variants, mismatched types, truncated
 * structs, NaN/Inf doubles, extreme int64s, error/signal replies, malformed MPRIS Get/GetAll/Set/
 * Seek/SetPosition calls) through a fake LnvDBusApi_ vtable with zero network or daemon I/O.
 *
 * Invariants checked (abort on violation):
 *   - zero crashes, UB, or leaks (both LnvTrackingAllocator and fake D-Bus message refcount == 0);
 *   - system_prefs query output always has valid theme enum and known_mask bits.
 */
#include "dbus_linux_internal.h"
#include "platform_internal.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

#if defined(__linux__) && !defined(__ANDROID__)

#define ENSURE(cond) do { if (!(cond)) abort(); } while (0)

enum {
    FDB_MAX_NODES = 64,
    FDB_MAX_STR = 64,
    FDB_MAX_REPLIES = 16
};

typedef struct FdbNode_ {
    int type; /* LNV_DBUS_TYPE_*_ */
    uint32_t u32;
    int64_t i64;
    double f64;
    char str[FDB_MAX_STR];
    int first_child; /* -1 if none */
    int next_sibling; /* -1 if none */
} FdbNode_;

typedef struct FdbMsg_ {
    int msg_type;
    uint32_t reply_serial;
    bool heap_alloc;
    char path[FDB_MAX_STR];
    char iface[FDB_MAX_STR];
    char member[FDB_MAX_STR];
    FdbNode_ nodes[FDB_MAX_NODES];
    int node_count;
    int first_arg;
} FdbMsg_;

typedef struct FdbIterState_ {
    const FdbMsg_ *msg;
    int idx;
} FdbIterState_;

typedef struct FdbStream_ {
    const uint8_t *p;
    const uint8_t *end;
} FdbStream_;

typedef struct FdbConn_ {
    FdbStream_ stream;
    FdbMsg_ *queued;
    uint32_t next_serial;
    int32_t live_msgs;
} FdbConn_;

static FdbConn_ *g_fdb_conn = NULL;

static uint8_t fdb_u8_(FdbStream_ *s)
{
    return s->p < s->end ? *s->p++ : 0u;
}

static uint32_t fdb_u32_(FdbStream_ *s)
{
    uint32_t v = 0u;
    int i;
    for (i = 0; i < 4; ++i) v |= (uint32_t)fdb_u8_(s) << (i * 8);
    return v;
}

static uint64_t fdb_u64_(FdbStream_ *s)
{
    uint64_t lo = (uint64_t)fdb_u32_(s);
    uint64_t hi = (uint64_t)fdb_u32_(s);
    return lo | (hi << 32);
}

static void fdb_str_(FdbStream_ *s, char out[FDB_MAX_STR])
{
    uint8_t n = fdb_u8_(s) & 31u;
    uint8_t i;
    for (i = 0u; i < n; ++i) {
        char c = (char)fdb_u8_(s);
        out[i] = c != '\0' ? c : '_';
    }
    out[n] = '\0';
}

static int fdb_parse_node_(FdbMsg_ *m, FdbStream_ *s, int depth)
{
    static const int k_types[] = {
        LNV_DBUS_TYPE_UINT32_,
        LNV_DBUS_TYPE_BOOLEAN_,
        LNV_DBUS_TYPE_DOUBLE_,
        LNV_DBUS_TYPE_INT64_,
        LNV_DBUS_TYPE_STRING_,
        LNV_DBUS_TYPE_OBJECT_PATH_,
        LNV_DBUS_TYPE_VARIANT_,
        LNV_DBUS_TYPE_STRUCT_,
        LNV_DBUS_TYPE_ARRAY_,
    };
    int idx;
    uint8_t sel;
    FdbNode_ *nd;
    if (m->node_count >= FDB_MAX_NODES || depth > 10 || s->p >= s->end) return -1;
    idx = m->node_count++;
    nd = &m->nodes[idx];
    memset(nd, 0, sizeof(*nd));
    nd->first_child = -1;
    nd->next_sibling = -1;
    sel = fdb_u8_(s);
    nd->type = k_types[sel % (sizeof(k_types) / sizeof(k_types[0]))];
    if (depth >= 8 && (nd->type == LNV_DBUS_TYPE_VARIANT_ ||
                       nd->type == LNV_DBUS_TYPE_STRUCT_ ||
                       nd->type == LNV_DBUS_TYPE_ARRAY_)) {
        nd->type = LNV_DBUS_TYPE_UINT32_;
    }
    switch (nd->type) {
    case LNV_DBUS_TYPE_UINT32_:
    case LNV_DBUS_TYPE_BOOLEAN_:
        nd->u32 = fdb_u32_(s);
        break;
    case LNV_DBUS_TYPE_INT64_:
        nd->i64 = (int64_t)fdb_u64_(s);
        break;
    case LNV_DBUS_TYPE_DOUBLE_: {
        uint64_t bits = fdb_u64_(s);
        memcpy(&nd->f64, &bits, sizeof(nd->f64));
        break;
    }
    case LNV_DBUS_TYPE_STRING_:
    case LNV_DBUS_TYPE_OBJECT_PATH_:
        fdb_str_(s, nd->str);
        break;
    case LNV_DBUS_TYPE_VARIANT_:
        nd->first_child = fdb_parse_node_(m, s, depth + 1);
        break;
    case LNV_DBUS_TYPE_STRUCT_:
    case LNV_DBUS_TYPE_ARRAY_: {
        uint8_t cnt = fdb_u8_(s) & 3u;
        int prev = -1;
        uint8_t k;
        for (k = 0u; k < cnt; ++k) {
            int ch = fdb_parse_node_(m, s, depth + 1);
            if (ch < 0) break;
            if (prev < 0) m->nodes[idx].first_child = ch;
            else m->nodes[prev].next_sibling = ch;
            prev = ch;
        }
        break;
    }
    default:
        break;
    }
    return idx;
}

static void fdb_fill_args_(FdbMsg_ *m, FdbStream_ *s)
{
    uint8_t cnt = (fdb_u8_(s) % 4u);
    int prev = -1;
    uint8_t k;
    m->first_arg = -1;
    for (k = 0u; k < cnt; ++k) {
        int ch = fdb_parse_node_(m, s, 0);
        if (ch < 0) break;
        if (prev < 0) m->first_arg = ch;
        else m->nodes[prev].next_sibling = ch;
        prev = ch;
    }
}

static FdbMsg_ *fdb_alloc_msg_(int msg_type)
{
    FdbMsg_ *m = (FdbMsg_ *)calloc(1u, sizeof(*m));
    ENSURE(m != NULL);
    m->msg_type = msg_type;
    m->heap_alloc = true;
    m->first_arg = -1;
    if (g_fdb_conn != NULL) g_fdb_conn->live_msgs++;
    return m;
}

static void fdb_msg_unref_(LnvDBusMessage_ *raw)
{
    FdbMsg_ *m = (FdbMsg_ *)raw;
    if (m == NULL) return;
    if (m->heap_alloc) {
        if (g_fdb_conn != NULL) {
            ENSURE(g_fdb_conn->live_msgs > 0);
            g_fdb_conn->live_msgs--;
        }
        free(m);
    }
}

static LnvDBusMessage_ *fdb_msg_new_call_(const char *dest, const char *path,
                                          const char *iface, const char *method)
{
    FdbMsg_ *m = fdb_alloc_msg_(LNV_DBUS_MESSAGE_TYPE_METHOD_CALL_);
    LNV_UNUSED(dest);
    if (path != NULL) (void)snprintf(m->path, sizeof(m->path), "%s", path);
    if (iface != NULL) (void)snprintf(m->iface, sizeof(m->iface), "%s", iface);
    if (method != NULL) (void)snprintf(m->member, sizeof(m->member), "%s", method);
    return (LnvDBusMessage_ *)m;
}

static LnvDBusMessage_ *fdb_msg_new_ret_(LnvDBusMessage_ *call)
{
    LNV_UNUSED(call);
    return (LnvDBusMessage_ *)fdb_alloc_msg_(LNV_DBUS_MESSAGE_TYPE_METHOD_RETURN_);
}

static LnvDBusMessage_ *fdb_msg_new_err_(LnvDBusMessage_ *call, const char *name, const char *txt)
{
    LNV_UNUSED(call);
    LNV_UNUSED(name);
    LNV_UNUSED(txt);
    return (LnvDBusMessage_ *)fdb_alloc_msg_(LNV_DBUS_MESSAGE_TYPE_ERROR_);
}

static LnvDBusMessage_ *fdb_msg_new_sig_(const char *path, const char *iface, const char *name)
{
    LNV_UNUSED(path);
    LNV_UNUSED(iface);
    LNV_UNUSED(name);
    return (LnvDBusMessage_ *)fdb_alloc_msg_(LNV_DBUS_MESSAGE_TYPE_SIGNAL_);
}

static int fdb_msg_get_type_(LnvDBusMessage_ *raw)
{
    return raw != NULL ? ((const FdbMsg_ *)raw)->msg_type : 0;
}

static uint32_t fdb_msg_get_reply_serial_(LnvDBusMessage_ *raw)
{
    return raw != NULL ? ((const FdbMsg_ *)raw)->reply_serial : 0u;
}

static const char *fdb_msg_get_path_(LnvDBusMessage_ *raw)
{
    return raw != NULL ? ((const FdbMsg_ *)raw)->path : NULL;
}

static const char *fdb_msg_get_iface_(LnvDBusMessage_ *raw)
{
    return raw != NULL ? ((const FdbMsg_ *)raw)->iface : NULL;
}

static const char *fdb_msg_get_member_(LnvDBusMessage_ *raw)
{
    return raw != NULL ? ((const FdbMsg_ *)raw)->member : NULL;
}

static int fdb_msg_is_signal_(LnvDBusMessage_ *raw, const char *iface, const char *member)
{
    const FdbMsg_ *m = (const FdbMsg_ *)raw;
    if (m == NULL || m->msg_type != LNV_DBUS_MESSAGE_TYPE_SIGNAL_) return 0;
    return (strcmp(m->iface, iface) == 0 && strcmp(m->member, member) == 0) ? 1 : 0;
}

static int fdb_msg_is_call_(LnvDBusMessage_ *raw, const char *iface, const char *member)
{
    const FdbMsg_ *m = (const FdbMsg_ *)raw;
    if (m == NULL || m->msg_type != LNV_DBUS_MESSAGE_TYPE_METHOD_CALL_) return 0;
    return (strcmp(m->iface, iface) == 0 && strcmp(m->member, member) == 0) ? 1 : 0;
}

static int fdb_msg_append_args_(LnvDBusMessage_ *msg, int first_type, ...)
{
    LNV_UNUSED(msg);
    LNV_UNUSED(first_type);
    return 1;
}

static int fdb_iter_init_(LnvDBusMessage_ *raw, LnvDBusMessageIter_ *it)
{
    const FdbMsg_ *m = (const FdbMsg_ *)raw;
    FdbIterState_ st;
    if (m == NULL || it == NULL || m->first_arg < 0) return 0;
    st.msg = m;
    st.idx = m->first_arg;
    memset(it, 0, sizeof(*it));
    memcpy(it, &st, sizeof(st));
    return 1;
}

static int fdb_iter_get_arg_type_(LnvDBusMessageIter_ *it)
{
    FdbIterState_ st;
    if (it == NULL) return LNV_DBUS_TYPE_INVALID_;
    memcpy(&st, it, sizeof(st));
    if (st.msg == NULL || st.idx < 0 || st.idx >= st.msg->node_count) return LNV_DBUS_TYPE_INVALID_;
    return st.msg->nodes[st.idx].type;
}

static void fdb_iter_recurse_(LnvDBusMessageIter_ *it, LnvDBusMessageIter_ *sub)
{
    FdbIterState_ st, ch;
    memset(sub, 0, sizeof(*sub));
    memcpy(&st, it, sizeof(st));
    ch.msg = st.msg;
    ch.idx = (st.msg != NULL && st.idx >= 0 && st.idx < st.msg->node_count)
                 ? st.msg->nodes[st.idx].first_child
                 : -1;
    memcpy(sub, &ch, sizeof(ch));
}

static void fdb_iter_get_basic_(LnvDBusMessageIter_ *it, void *val)
{
    FdbIterState_ st;
    const FdbNode_ *nd;
    memcpy(&st, it, sizeof(st));
    if (st.msg == NULL || st.idx < 0 || st.idx >= st.msg->node_count || val == NULL) return;
    nd = &st.msg->nodes[st.idx];
    switch (nd->type) {
    case LNV_DBUS_TYPE_UINT32_:
    case LNV_DBUS_TYPE_BOOLEAN_:
        memcpy(val, &nd->u32, sizeof(nd->u32));
        break;
    case LNV_DBUS_TYPE_INT64_:
        memcpy(val, &nd->i64, sizeof(nd->i64));
        break;
    case LNV_DBUS_TYPE_DOUBLE_:
        memcpy(val, &nd->f64, sizeof(nd->f64));
        break;
    case LNV_DBUS_TYPE_STRING_:
    case LNV_DBUS_TYPE_OBJECT_PATH_: {
        const char *s = nd->str;
        memcpy(val, &s, sizeof(s));
        break;
    }
    default:
        break;
    }
}

static int fdb_iter_next_(LnvDBusMessageIter_ *it)
{
    FdbIterState_ st;
    memcpy(&st, it, sizeof(st));
    if (st.msg == NULL || st.idx < 0 || st.idx >= st.msg->node_count) return 0;
    st.idx = st.msg->nodes[st.idx].next_sibling;
    memcpy(it, &st, sizeof(st));
    return st.idx >= 0 ? 1 : 0;
}

static void fdb_iter_init_append_(LnvDBusMessage_ *msg, LnvDBusMessageIter_ *it)
{
    LNV_UNUSED(msg);
    if (it != NULL) memset(it, 0, sizeof(*it));
}

static int fdb_iter_open_container_(LnvDBusMessageIter_ *it, int type, const char *sig,
                                    LnvDBusMessageIter_ *sub)
{
    LNV_UNUSED(it);
    LNV_UNUSED(type);
    LNV_UNUSED(sig);
    if (sub != NULL) memset(sub, 0, sizeof(*sub));
    return 1;
}

static int fdb_iter_close_container_(LnvDBusMessageIter_ *it, LnvDBusMessageIter_ *sub)
{
    LNV_UNUSED(it);
    LNV_UNUSED(sub);
    return 1;
}

static int fdb_iter_append_basic_(LnvDBusMessageIter_ *it, int type, const void *val)
{
    LNV_UNUSED(it);
    LNV_UNUSED(type);
    LNV_UNUSED(val);
    return 1;
}

static int fdb_conn_send_(LnvDBusConnection_ *raw_conn, LnvDBusMessage_ *msg, uint32_t *serial)
{
    FdbConn_ *c = (FdbConn_ *)raw_conn;
    uint32_t s = ++c->next_serial;
    LNV_UNUSED(msg);
    if (serial != NULL) *serial = s;
    if (c->queued == NULL && serial != NULL) {
        uint8_t mode = fdb_u8_(&c->stream);
        FdbMsg_ *rep = fdb_alloc_msg_(
            (mode & 7u) == 0u ? LNV_DBUS_MESSAGE_TYPE_ERROR_ : LNV_DBUS_MESSAGE_TYPE_METHOD_RETURN_);
        rep->reply_serial = s;
        fdb_fill_args_(rep, &c->stream);
        c->queued = rep;
    }
    return 1;
}

static int fdb_conn_rw_(LnvDBusConnection_ *conn, int timeout_ms)
{
    LNV_UNUSED(conn);
    LNV_UNUSED(timeout_ms);
    return 1;
}

static LnvDBusMessage_ *fdb_conn_pop_(LnvDBusConnection_ *raw_conn)
{
    FdbConn_ *c = (FdbConn_ *)raw_conn;
    FdbMsg_ *m = c->queued;
    c->queued = NULL;
    return (LnvDBusMessage_ *)m;
}

static int fdb_conn_get_fd_(LnvDBusConnection_ *conn, int *out_fd)
{
    LNV_UNUSED(conn);
    if (out_fd != NULL) *out_fd = -1;
    return 0;
}

static void fdb_init_api_(LnvDBusApi_ *api)
{
    memset(api, 0, sizeof(*api));
    api->conn_read_write = fdb_conn_rw_;
    api->conn_pop_message = fdb_conn_pop_;
    api->conn_get_unix_fd = fdb_conn_get_fd_;
    api->conn_send = fdb_conn_send_;
    api->msg_new_method_call = fdb_msg_new_call_;
    api->msg_new_method_return = fdb_msg_new_ret_;
    api->msg_new_error = fdb_msg_new_err_;
    api->msg_new_signal = fdb_msg_new_sig_;
    api->msg_unref = fdb_msg_unref_;
    api->msg_get_type = fdb_msg_get_type_;
    api->msg_get_reply_serial = fdb_msg_get_reply_serial_;
    api->msg_get_path = fdb_msg_get_path_;
    api->msg_get_interface = fdb_msg_get_iface_;
    api->msg_get_member = fdb_msg_get_member_;
    api->msg_is_signal = fdb_msg_is_signal_;
    api->msg_is_method_call = fdb_msg_is_call_;
    api->msg_append_args = fdb_msg_append_args_;
    api->msg_iter_init = fdb_iter_init_;
    api->msg_iter_get_arg_type = fdb_iter_get_arg_type_;
    api->msg_iter_recurse = fdb_iter_recurse_;
    api->msg_iter_get_basic = fdb_iter_get_basic_;
    api->msg_iter_next = fdb_iter_next_;
    api->msg_iter_init_append = fdb_iter_init_append_;
    api->msg_iter_open_container = fdb_iter_open_container_;
    api->msg_iter_close_container = fdb_iter_close_container_;
    api->msg_iter_append_basic = fdb_iter_append_basic_;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static const char *const k_ifaces[] = {
        "org.freedesktop.DBus.Peer",
        "org.freedesktop.DBus.Introspectable",
        "org.freedesktop.DBus.Properties",
        "org.mpris.MediaPlayer2",
        "org.mpris.MediaPlayer2.Player",
    };
    static const char *const k_members[] = {
        "Ping", "Introspect", "Get", "GetAll", "Set",
        "Raise", "Quit", "Play", "Pause", "PlayPause", "Stop",
        "Next", "Previous", "Seek", "SetPosition",
    };
    LnvTrackingAllocator tr;
    LnvAllocStats ast;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvDBusApi_ api;
    FdbConn_ conn;
    LnvLinuxDBus_ *bus;
    uint8_t mode;

    if (size == 0u) return 0;
    if (size > 2048u) size = 2048u;

    ENSURE(lnv_tracking_allocator_init(&tr, lnv_default_allocator()) == LNV_OK);
    cd.allocator = &tr.iface;
    ENSURE(lnv_context_create(&cd, &ctx) == LNV_OK);
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    ENSURE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);

    memset(&conn, 0, sizeof(conn));
    conn.stream.p = data + 1;
    conn.stream.end = data + size;
    g_fdb_conn = &conn;
    fdb_init_api_(&api);
    mode = data[0];

    bus = lnv_linux_dbus_create_fake_for_test_(p, &api, (LnvDBusConnection_ *)&conn, 50, false);
    ENSURE(bus != NULL);

    if ((mode & 1u) == 0u) {
        void *sp_state = lnv_linux_system_prefs_init_shared_(p, bus, 0u);
        LnvSystemPrefs sp = lnv_system_prefs_default();
        const uint32_t k_known_all = LNV_SYS_PREF_HIGH_CONTRAST_KNOWN |
                                     LNV_SYS_PREF_ACCENT_COLOR_KNOWN |
                                     LNV_SYS_PREF_REDUCED_MOTION_KNOWN;
        ENSURE(sp_state != NULL);
        (void)lnv_linux_system_prefs_refresh_for_test_(sp_state);
        ENSURE(lnv_linux_system_prefs_query_(sp_state, &sp) == LNV_OK);
        ENSURE(sp.theme <= LNV_THEME_DARK);
        ENSURE((sp.known_mask & ~k_known_all) == 0u);
        lnv_linux_system_prefs_detach_bus_(sp_state);
        lnv_linux_system_prefs_destroy_(p, sp_state);
    } else {
        FdbMsg_ call;
        uint8_t sel_path = fdb_u8_(&conn.stream);
        uint8_t sel_iface = fdb_u8_(&conn.stream);
        uint8_t sel_mem = fdb_u8_(&conn.stream);
        uint32_t caps = fdb_u32_(&conn.stream);
        memset(&call, 0, sizeof(call));
        call.msg_type = LNV_DBUS_MESSAGE_TYPE_METHOD_CALL_;
        call.first_arg = -1;
        if ((sel_path & 7u) != 0u) {
            (void)snprintf(call.path, sizeof(call.path), "/org/mpris/MediaPlayer2");
        } else {
            fdb_str_(&conn.stream, call.path);
        }
        if (sel_iface < 200u) {
            (void)snprintf(call.iface, sizeof(call.iface), "%s",
                           k_ifaces[sel_iface % (sizeof(k_ifaces) / sizeof(k_ifaces[0]))]);
        } else {
            fdb_str_(&conn.stream, call.iface);
        }
        if (sel_mem < 200u) {
            (void)snprintf(call.member, sizeof(call.member), "%s",
                           k_members[sel_mem % (sizeof(k_members) / sizeof(k_members[0]))]);
        } else {
            fdb_str_(&conn.stream, call.member);
        }
        fdb_fill_args_(&call, &conn.stream);
        lnv_linux_media_controls_dispatch_for_test_(bus, &call, caps);
    }

    if (conn.queued != NULL) {
        fdb_msg_unref_((LnvDBusMessage_ *)conn.queued);
        conn.queued = NULL;
    }
    lnv_linux_dbus_destroy_(p, bus);
    ENSURE(conn.live_msgs == 0);
    g_fdb_conn = NULL;

    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &ast);
    lnv_tracking_allocator_destroy(&tr);
    ENSURE(ast.live_bytes == 0u);
    return 0;
}

#else

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    LNV_UNUSED(data);
    LNV_UNUSED(size);
    return 0;
}

#endif
