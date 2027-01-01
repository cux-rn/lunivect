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

#include "dbus_client_linux.h"
#include "platform_internal.h"

#if defined(__linux__) && !defined(__ANDROID__)

#include <stddef.h>
#include <stdint.h>

#define LNV_DBUS_MAX_TASKS_           256u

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
