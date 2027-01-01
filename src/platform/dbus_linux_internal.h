/*
 * Lunivect Platform - shared async Linux D-Bus worker and runtime dlopen loader
 * (RFC-0026 §6.1, RFC-0031 §3).
 * SPDX-License-Identifier: MIT
 *
 * Not installed. Only src/platform may include this file.
 * System preferences (XDG Desktop Portal) and MPRIS2 media controls share ONE worker thread
 * and ONE private session-bus connection per LnvPlatform.
 */
#ifndef LUNIVECT_SRC_PLATFORM_DBUS_LINUX_INTERNAL_H
#define LUNIVECT_SRC_PLATFORM_DBUS_LINUX_INTERNAL_H

#include "platform_internal.h"

#if defined(__linux__) && !defined(__ANDROID__)

#include <stddef.h>
#include <stdint.h>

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
#define LNV_DBUS_MAX_TASKS_           256u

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

typedef enum LnvDBusConnState_ {
    LNV_DBUS_STATE_CONNECTING_ = 0,
    LNV_DBUS_STATE_READY_ = 1,
    LNV_DBUS_STATE_FAILED_ = 2
} LnvDBusConnState_;

/* Async task queued from any thread and executed on the single worker thread. */
typedef void (*LnvDBusTaskFn_)(LnvLinuxDBus_ *bus, void *ctx);
typedef void (*LnvDBusTaskFreeFn_)(const LnvAllocator *a, void *ctx);

/* Client hooks executed ONLY on the single D-Bus worker thread. */
typedef struct LnvDBusClientHooks_ {
    void *ctx;
    void (*on_ready)(LnvLinuxDBus_ *bus, void *ctx);
    void (*on_message)(LnvLinuxDBus_ *bus, void *ctx, LnvDBusMessage_ *msg);
    int (*next_wait_ms)(LnvLinuxDBus_ *bus, void *ctx);   /* < 0 means wait indefinitely */
    void (*on_timeout)(LnvLinuxDBus_ *bus, void *ctx);
    void (*on_shutdown)(LnvLinuxDBus_ *bus, void *ctx);
} LnvDBusClientHooks_;

/* Create or destroy the single shared async D-Bus worker per LnvPlatform. */
LnvLinuxDBus_ *lnv_linux_dbus_create_(LnvPlatform *p, uint32_t wake_type);
void lnv_linux_dbus_destroy_(LnvPlatform *p, LnvLinuxDBus_ *bus);

/* Register/clear up to 2 built-in client slots (0 = system_prefs, 1 = media_controls). */
#define LNV_DBUS_SLOT_SYS_PREFS_      0u
#define LNV_DBUS_SLOT_MEDIA_CONTROLS_ 1u
void lnv_linux_dbus_set_client_(LnvLinuxDBus_ *bus, uint32_t slot, const LnvDBusClientHooks_ *hooks);
void lnv_linux_dbus_clear_client_(LnvLinuxDBus_ *bus, uint32_t slot);

/* Wake the worker thread immediately (safe from any thread). */
void lnv_linux_dbus_wake_(LnvLinuxDBus_ *bus);
/* Post an SDL wake event to the platform owner thread. */
void lnv_linux_dbus_wake_owner_(const LnvLinuxDBus_ *bus);

/* Enqueue an async task executed on the worker thread. On failure, calls free_fn immediately. */
LnvResult lnv_linux_dbus_post_task_(LnvLinuxDBus_ *bus, LnvDBusTaskFn_ fn,
                                    LnvDBusTaskFreeFn_ free_fn, void *ctx);

/* Worker-thread-only helpers. */
bool lnv_linux_dbus_stopping_(const LnvLinuxDBus_ *bus);
const LnvDBusApi_ *lnv_linux_dbus_api_(const LnvLinuxDBus_ *bus);
LnvDBusConnection_ *lnv_linux_dbus_conn_(const LnvLinuxDBus_ *bus);
LnvDBusConnState_ lnv_linux_dbus_state_(const LnvLinuxDBus_ *bus);
uint64_t lnv_linux_dbus_worker_tid_(const LnvLinuxDBus_ *bus);

/* Non-blocking request + poll(wake_pipe, dbus_fd) call usable ONLY on the worker thread.
 * Preserves unrelated incoming messages in an internal pending list for immediate dispatch. */
LnvDBusMessage_ *lnv_linux_dbus_call_(LnvLinuxDBus_ *bus, LnvDBusMessage_ *msg,
                                      int timeout_ms, bool *out_aborted);

/* Test-only helper: wrap an injected fake connection + API table without dlopen. */
LnvLinuxDBus_ *lnv_linux_dbus_create_fake_for_test_(LnvPlatform *p, const LnvDBusApi_ *api,
                                                    LnvDBusConnection_ *conn, int timeout_ms,
                                                    bool start_thread);
LnvDBusMessage_ *lnv_linux_dbus_pop_msg_for_test_(LnvLinuxDBus_ *bus);
const LnvAllocator *lnv_linux_dbus_allocator_(const LnvLinuxDBus_ *bus);

#endif /* __linux__ && !__ANDROID__ */

#endif /* LUNIVECT_SRC_PLATFORM_DBUS_LINUX_INTERNAL_H */
