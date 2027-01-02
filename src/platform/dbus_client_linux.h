/*
 * Lunivect Platform - shared minimal Linux libdbus-1 client loader, session-bus address resolver,
 * non-blocking handshake (SASL + Hello), and poll-driven RPC wait (KI-1109, KI-2056).
 * SPDX-License-Identifier: MIT
 *
 * Not installed. Only src/platform (dbus_linux_internal.c and trash_linux.c) may include this file.
 * Has zero SDL3 dependency so non-SDL builds (e.g. trash_linux.c) and SDL builds share one copy,
 * and programs that link neither trash nor D-Bus prefs/media never link this object file.
 */
#ifndef LUNIVECT_SRC_PLATFORM_DBUS_CLIENT_LINUX_H
#define LUNIVECT_SRC_PLATFORM_DBUS_CLIENT_LINUX_H

#include "lunivect/config.h"
#include "lunivect/core/base.h"

#if defined(__linux__) && !defined(__ANDROID__)

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

LNV_EXTERN_C_BEGIN

#define LNV_DBUS_BUS_SESSION_         0
#define LNV_DBUS_TYPE_INVALID_        ((int)'\0')
#define LNV_DBUS_TYPE_BYTE_           ((int)'y')
#define LNV_DBUS_TYPE_BOOLEAN_        ((int)'b')
#define LNV_DBUS_TYPE_INT32_          ((int)'i')
#define LNV_DBUS_TYPE_UINT32_         ((int)'u')
#define LNV_DBUS_TYPE_INT64_          ((int)'x')
#define LNV_DBUS_TYPE_DOUBLE_         ((int)'d')
#define LNV_DBUS_TYPE_STRING_         ((int)'s')
#define LNV_DBUS_TYPE_OBJECT_PATH_    ((int)'o')
#define LNV_DBUS_TYPE_ARRAY_          ((int)'a')
#define LNV_DBUS_TYPE_STRUCT_         ((int)'r')
#define LNV_DBUS_TYPE_VARIANT_        ((int)'v')
#define LNV_DBUS_TYPE_DICT_ENTRY_     ((int)'e')
#define LNV_DBUS_TYPE_UNIX_FD_        ((int)'h')
#define LNV_DBUS_MESSAGE_TYPE_METHOD_CALL_   1
#define LNV_DBUS_MESSAGE_TYPE_METHOD_RETURN_ 2
#define LNV_DBUS_MESSAGE_TYPE_ERROR_         3
#define LNV_DBUS_MESSAGE_TYPE_SIGNAL_        4
#define LNV_DBUS_NAME_FLAG_ALLOW_REPLACEMENT_ 0x1u
#define LNV_DBUS_NAME_FLAG_REPLACE_EXISTING_  0x2u
#define LNV_DBUS_NAME_FLAG_DO_NOT_QUEUE_      0x4u
#define LNV_DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER_ 1u
#define LNV_DBUS_TIMEOUT_MS_          2000
#define LNV_DBUS_HANDSHAKE_TIMEOUT_MS_ 5000
#define LNV_DBUS_AUTH_PASS_MS_        10      /* longest wait between two passes of the authentication */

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
    int (*threads_init_default)(void);
    void (*error_init)(LnvDBusError_ *err);
    void (*error_free)(LnvDBusError_ *err);
    int (*error_is_set)(const LnvDBusError_ *err);
    LnvDBusConnection_ *(*conn_open_private)(const char *address, LnvDBusError_ *err);
    int (*conn_get_is_authenticated)(LnvDBusConnection_ *conn);
    int (*conn_get_is_connected)(LnvDBusConnection_ *conn);
    int (*conn_can_send_type)(LnvDBusConnection_ *conn, int type);
    int (*bus_set_unique_name)(LnvDBusConnection_ *conn, const char *unique_name);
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
    LnvDBusMessage_ *(*msg_new_method_return)(LnvDBusMessage_ *method_call);
    LnvDBusMessage_ *(*msg_new_error)(LnvDBusMessage_ *reply_to, const char *error_name,
                                      const char *error_message);
    LnvDBusMessage_ *(*msg_new_signal)(const char *path, const char *iface, const char *name);
    void (*msg_unref)(LnvDBusMessage_ *msg);
    int (*msg_get_type)(LnvDBusMessage_ *msg);
    uint32_t (*msg_get_reply_serial)(LnvDBusMessage_ *msg);
    const char *(*msg_get_path)(LnvDBusMessage_ *msg);
    const char *(*msg_get_interface)(LnvDBusMessage_ *msg);
    const char *(*msg_get_member)(LnvDBusMessage_ *msg);
    int (*msg_is_signal)(LnvDBusMessage_ *msg, const char *iface, const char *signal_name);
    int (*msg_is_method_call)(LnvDBusMessage_ *msg, const char *iface, const char *method);
    int (*msg_append_args)(LnvDBusMessage_ *msg, int first_arg_type, ...);
    int (*msg_iter_init)(LnvDBusMessage_ *msg, LnvDBusMessageIter_ *iter);
    int (*msg_iter_get_arg_type)(LnvDBusMessageIter_ *iter);
    void (*msg_iter_recurse)(LnvDBusMessageIter_ *iter, LnvDBusMessageIter_ *sub);
    void (*msg_iter_get_basic)(LnvDBusMessageIter_ *iter, void *value);
    int (*msg_iter_next)(LnvDBusMessageIter_ *iter);
    void (*msg_iter_init_append)(LnvDBusMessage_ *msg, LnvDBusMessageIter_ *iter);
    int (*msg_iter_open_container)(LnvDBusMessageIter_ *iter, int type, const char *contained_sig,
                                   LnvDBusMessageIter_ *sub);
    int (*msg_iter_close_container)(LnvDBusMessageIter_ *iter, LnvDBusMessageIter_ *sub);
    void (*msg_iter_abandon_container_if_open)(LnvDBusMessageIter_ *iter, LnvDBusMessageIter_ *sub);
    int (*msg_iter_append_basic)(LnvDBusMessageIter_ *iter, int type, const void *value);
} LnvDBusApi_;

/* Optional cancellation / wake / non-reply-message hooks for non-blocking D-Bus waits. */
typedef struct LnvDBusWaitOps_ {
    int wake_fd;                                           /* < 0 when unused */
    void *ctx;
    bool (*is_stopping)(void *ctx);                        /* may be NULL */
    void (*on_wake)(void *ctx);                            /* may be NULL */
    void (*on_other_msg)(void *ctx, LnvDBusMessage_ *msg); /* may be NULL -> unrefs msg */
} LnvDBusWaitOps_;

/* One-time dlopen("libdbus-1.so.3") loader. Never dlcloses libdbus. NULL when unavailable. */
const LnvDBusApi_ *lnv_dbus_client_api_(void);

/* Resolve session bus address matching libdbus priority (DBUS_SESSION_BUS_ADDRESS, else
 * $XDG_RUNTIME_DIR/bus verified as a user-owned socket; never spawns autolaunch). */
bool lnv_dbus_client_session_addr_(char *out, size_t cap);

/* Send `msg` on `conn` and wait via poll() until a matching reply arrives, `deadline_ns` expires,
 * `ops->is_stopping` becomes true, or the connection breaks. Always drains incoming messages
 * already read before reporting peer disconnect so reply-then-close servers work reliably. */
LnvDBusMessage_ *lnv_dbus_client_call_(const LnvDBusApi_ *api, LnvDBusConnection_ *conn,
                                       LnvDBusMessage_ *msg, int64_t deadline_ns,
                                       const LnvDBusWaitOps_ *ops, bool *out_broken,
                                       bool *out_aborted);

/* Non-blocking private connection open + SASL auth + org.freedesktop.DBus.Hello handshake.
 * Returns an authenticated, unique-named private connection or NULL on failure/timeout/stop. */
LnvDBusConnection_ *lnv_dbus_client_connect_(const LnvDBusApi_ *api, const char *addr,
                                             int64_t deadline_ns, const LnvDBusWaitOps_ *ops,
                                             bool *out_broken);

LNV_EXTERN_C_END

#endif /* __linux__ && !__ANDROID__ */

#endif /* LUNIVECT_SRC_PLATFORM_DBUS_CLIENT_LINUX_H */
