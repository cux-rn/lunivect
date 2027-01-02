/*
 * Lunivect Platform - shared minimal Linux libdbus-1 client loader, session-bus address resolver,
 * non-blocking handshake (SASL + Hello), and poll-driven RPC wait (KI-1109, KI-2056).
 * SPDX-License-Identifier: MIT
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1
#endif
#include "dbus_client_linux.h"

#if defined(__linux__) && !defined(__ANDROID__)

#include "lunivect/core/time.h"

#include <dlfcn.h>
#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static pthread_once_t lnv_dbus_cli_once_ = PTHREAD_ONCE_INIT;
static LnvDBusApi_ lnv_dbus_cli_api_;
static bool lnv_dbus_cli_ready_ = false;

static bool lnv_dbus_cli_sym_(void *lib, const char *name, void *out_fn_ptr)
{
    void *sym = dlsym(lib, name);
    if (sym == NULL) return false;
    memcpy(out_fn_ptr, &sym, sizeof(sym));
    return true;
}

static void lnv_dbus_cli_init_once_(void)
{
    /* Never dlclose libdbus-1: its global state/TLS/locks may remain live across threads. */
    void *lib = dlopen("libdbus-1.so.3", RTLD_LAZY | RTLD_LOCAL);
    LnvDBusApi_ a;
    if (lib == NULL) return;
    memset(&a, 0, sizeof(a));
    if (!(lnv_dbus_cli_sym_(lib, "dbus_threads_init_default", &a.threads_init_default) || true) ||
        !lnv_dbus_cli_sym_(lib, "dbus_error_init", &a.error_init) ||
        !lnv_dbus_cli_sym_(lib, "dbus_error_free", &a.error_free) ||
        !lnv_dbus_cli_sym_(lib, "dbus_error_is_set", &a.error_is_set) ||
        !lnv_dbus_cli_sym_(lib, "dbus_connection_open_private", &a.conn_open_private) ||
        !lnv_dbus_cli_sym_(lib, "dbus_connection_get_is_authenticated", &a.conn_get_is_authenticated) ||
        !(lnv_dbus_cli_sym_(lib, "dbus_connection_get_is_connected", &a.conn_get_is_connected) || true) ||
        !(lnv_dbus_cli_sym_(lib, "dbus_connection_can_send_type", &a.conn_can_send_type) || true) ||
        !(lnv_dbus_cli_sym_(lib, "dbus_bus_set_unique_name", &a.bus_set_unique_name) || true) ||
        !lnv_dbus_cli_sym_(lib, "dbus_connection_set_exit_on_disconnect", &a.conn_set_exit_on_disconnect) ||
        !lnv_dbus_cli_sym_(lib, "dbus_connection_close", &a.conn_close) ||
        !lnv_dbus_cli_sym_(lib, "dbus_connection_unref", &a.conn_unref) ||
        !lnv_dbus_cli_sym_(lib, "dbus_connection_read_write", &a.conn_read_write) ||
        !lnv_dbus_cli_sym_(lib, "dbus_connection_pop_message", &a.conn_pop_message) ||
        !lnv_dbus_cli_sym_(lib, "dbus_connection_get_unix_fd", &a.conn_get_unix_fd) ||
        !lnv_dbus_cli_sym_(lib, "dbus_connection_send", &a.conn_send) ||
        !(lnv_dbus_cli_sym_(lib, "dbus_connection_has_messages_to_send", &a.conn_has_messages_to_send) || true) ||
        !lnv_dbus_cli_sym_(lib, "dbus_bus_add_match", &a.bus_add_match) ||
        !lnv_dbus_cli_sym_(lib, "dbus_message_new_method_call", &a.msg_new_method_call) ||
        !lnv_dbus_cli_sym_(lib, "dbus_message_new_method_return", &a.msg_new_method_return) ||
        !lnv_dbus_cli_sym_(lib, "dbus_message_new_error", &a.msg_new_error) ||
        !lnv_dbus_cli_sym_(lib, "dbus_message_new_signal", &a.msg_new_signal) ||
        !lnv_dbus_cli_sym_(lib, "dbus_message_unref", &a.msg_unref) ||
        !lnv_dbus_cli_sym_(lib, "dbus_message_get_type", &a.msg_get_type) ||
        !lnv_dbus_cli_sym_(lib, "dbus_message_get_reply_serial", &a.msg_get_reply_serial) ||
        !lnv_dbus_cli_sym_(lib, "dbus_message_get_path", &a.msg_get_path) ||
        !lnv_dbus_cli_sym_(lib, "dbus_message_get_interface", &a.msg_get_interface) ||
        !lnv_dbus_cli_sym_(lib, "dbus_message_get_member", &a.msg_get_member) ||
        !lnv_dbus_cli_sym_(lib, "dbus_message_is_signal", &a.msg_is_signal) ||
        !lnv_dbus_cli_sym_(lib, "dbus_message_is_method_call", &a.msg_is_method_call) ||
        !lnv_dbus_cli_sym_(lib, "dbus_message_append_args", &a.msg_append_args) ||
        !lnv_dbus_cli_sym_(lib, "dbus_message_iter_init", &a.msg_iter_init) ||
        !lnv_dbus_cli_sym_(lib, "dbus_message_iter_get_arg_type", &a.msg_iter_get_arg_type) ||
        !lnv_dbus_cli_sym_(lib, "dbus_message_iter_recurse", &a.msg_iter_recurse) ||
        !lnv_dbus_cli_sym_(lib, "dbus_message_iter_get_basic", &a.msg_iter_get_basic) ||
        !lnv_dbus_cli_sym_(lib, "dbus_message_iter_next", &a.msg_iter_next) ||
        !lnv_dbus_cli_sym_(lib, "dbus_message_iter_init_append", &a.msg_iter_init_append) ||
        !lnv_dbus_cli_sym_(lib, "dbus_message_iter_open_container", &a.msg_iter_open_container) ||
        !lnv_dbus_cli_sym_(lib, "dbus_message_iter_close_container", &a.msg_iter_close_container) ||
        !(lnv_dbus_cli_sym_(lib, "dbus_message_iter_abandon_container_if_open",
                            &a.msg_iter_abandon_container_if_open) || true) ||
        !lnv_dbus_cli_sym_(lib, "dbus_message_iter_append_basic", &a.msg_iter_append_basic)) {
        return;
    }
    if (a.threads_init_default != NULL) (void)a.threads_init_default();
    lnv_dbus_cli_api_ = a;
    lnv_dbus_cli_ready_ = true;
}

const LnvDBusApi_ *lnv_dbus_client_api_(void)
{
    (void)pthread_once(&lnv_dbus_cli_once_, lnv_dbus_cli_init_once_);
    return lnv_dbus_cli_ready_ ? &lnv_dbus_cli_api_ : NULL;
}

bool lnv_dbus_client_session_addr_(char *out, size_t cap)
{
    static const char k_prefix[] = "unix:path=";
    static const char k_hex[] = "0123456789ABCDEF";
    const char *env = getenv("DBUS_SESSION_BUS_ADDRESS");
    const char *xdg;
    char raw_path[PATH_MAX];
    size_t xlen, raw_len, pos, i;
    struct stat st;

    if (out == NULL || cap == 0u) return false;
    if (env != NULL && env[0] != '\0') {
        size_t len = strlen(env);
        if (len + 1u > cap) return false;
        memcpy(out, env, len + 1u);
        return true;
    }

    xdg = getenv("XDG_RUNTIME_DIR");
    if (xdg == NULL || xdg[0] != '/') return false;
    xlen = strlen(xdg);
    raw_len = xlen + 4u; /* "/bus" */
    if (raw_len + 1u > sizeof(raw_path)) return false;
    memcpy(raw_path, xdg, xlen);
    memcpy(raw_path + xlen, "/bus", 5u);
    if (stat(raw_path, &st) != 0 || !S_ISSOCK(st.st_mode) || st.st_uid != geteuid()) return false;

    /* D-Bus Address Escaping: keep [0-9A-Za-z_/-.\\] unescaped, %XX-encode all other bytes. */
    pos = sizeof(k_prefix) - 1u;
    if (pos + 1u > cap) return false;
    memcpy(out, k_prefix, pos);
    for (i = 0u; i < raw_len; ++i) {
        unsigned char c = (unsigned char)raw_path[i];
        bool safe = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                    c == '_' || c == '-' || c == '/' || c == '.' || c == '\\';
        if (safe) {
            if (pos + 2u > cap) return false;
            out[pos++] = (char)c;
        } else {
            if (pos + 4u > cap) return false;
            out[pos++] = '%';
            out[pos++] = k_hex[(c >> 4) & 0xFu];
            out[pos++] = k_hex[c & 0xFu];
        }
    }
    out[pos] = '\0';
    return true;
}

static bool lnv_dbus_cli_stopping_(const LnvDBusWaitOps_ *ops)
{
    return ops != NULL && ops->is_stopping != NULL && ops->is_stopping(ops->ctx);
}

LnvDBusMessage_ *lnv_dbus_client_call_(const LnvDBusApi_ *api, LnvDBusConnection_ *conn,
                                       LnvDBusMessage_ *msg, int64_t deadline_ns,
                                       const LnvDBusWaitOps_ *ops, bool *out_broken,
                                       bool *out_aborted)
{
    uint32_t serial = 0u;

    if (out_aborted != NULL) *out_aborted = false;
    if (api == NULL || conn == NULL || msg == NULL) return NULL;
    if (lnv_dbus_cli_stopping_(ops)) {
        if (out_aborted != NULL) *out_aborted = true;
        return NULL;
    }
    if (!api->conn_send(conn, msg, &serial) || serial == 0u) {
        if (out_aborted != NULL) *out_aborted = true;
        return NULL;
    }

    for (;;) {
        LnvDBusMessage_ *m;
        int rw_ok;
        int64_t rem_ns;
        int wait_ms;
        int dbus_fd = -1;
        struct pollfd fds[2];
        int nfd = 0;
        int wake_idx = -1;
        int dbus_idx = -1;
        int prc;

        if (lnv_dbus_cli_stopping_(ops)) {
            if (out_aborted != NULL) *out_aborted = true;
            return NULL;
        }
        rw_ok = api->conn_read_write(conn, 0);
        /* Always drain queued messages before checking disconnect so a peer that sends its
         * final reply and immediately closes the socket does not lose the reply. */
        while ((m = api->conn_pop_message(conn)) != NULL) {
            bool type_ok = true;
            if (api->msg_get_type != NULL) {
                int mt = api->msg_get_type(m);
                type_ok = (mt == LNV_DBUS_MESSAGE_TYPE_METHOD_RETURN_ || mt == LNV_DBUS_MESSAGE_TYPE_ERROR_);
            }
            if (type_ok && api->msg_get_reply_serial(m) == serial) {
                return m;
            }
            if (ops != NULL && ops->on_other_msg != NULL) {
                ops->on_other_msg(ops->ctx, m);
            } else if (api->msg_unref != NULL) {
                api->msg_unref(m);
            }
        }
        if (!rw_ok ||
            (api->conn_get_is_connected != NULL && !api->conn_get_is_connected(conn))) {
            if (out_broken != NULL) *out_broken = true;
            if (out_aborted != NULL) *out_aborted = true;
            return NULL;
        }
        if (lnv_dbus_cli_stopping_(ops)) {
            if (out_aborted != NULL) *out_aborted = true;
            return NULL;
        }

        rem_ns = deadline_ns - lnv_time_now_ns();
        if (rem_ns <= 0) {
            if (out_aborted != NULL) *out_aborted = true;
            return NULL;
        }
        wait_ms = (int)(rem_ns / 1000000ll + (rem_ns % 1000000ll != 0));
        if (api->conn_get_unix_fd != NULL) (void)api->conn_get_unix_fd(conn, &dbus_fd);
        if (dbus_fd < 0 && wait_ms > 50) wait_ms = 50;

        if (ops != NULL && ops->wake_fd >= 0) {
            wake_idx = nfd;
            fds[nfd].fd = ops->wake_fd;
            fds[nfd].events = POLLIN;
            fds[nfd].revents = 0;
            nfd++;
        }
        if (dbus_fd >= 0) {
            short ev = POLLIN;
            if (api->conn_has_messages_to_send != NULL && api->conn_has_messages_to_send(conn) != 0) {
                ev |= POLLOUT;
            }
            dbus_idx = nfd;
            fds[nfd].fd = dbus_fd;
            fds[nfd].events = ev;
            fds[nfd].revents = 0;
            nfd++;
        }

        prc = poll(fds, (nfds_t)nfd, wait_ms);
        if (lnv_dbus_cli_stopping_(ops)) {
            if (out_aborted != NULL) *out_aborted = true;
            return NULL;
        }
        if (prc < 0) continue;
        if (dbus_idx >= 0 && (fds[dbus_idx].revents & POLLNVAL) != 0) {
            if (out_broken != NULL) *out_broken = true;
            if (out_aborted != NULL) *out_aborted = true;
            return NULL;
        }
        if (wake_idx >= 0 && (fds[wake_idx].revents & POLLNVAL) != 0) {
            if (out_broken != NULL) *out_broken = true;
            if (out_aborted != NULL) *out_aborted = true;
            return NULL;
        }
        if (wake_idx >= 0 && (fds[wake_idx].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
            if (ops->on_wake != NULL) ops->on_wake(ops->ctx);
            if (lnv_dbus_cli_stopping_(ops)) {
                if (out_aborted != NULL) *out_aborted = true;
                return NULL;
            }
        }
        if (dbus_idx >= 0 && (fds[dbus_idx].revents & (POLLHUP | POLLERR)) != 0) {
            /* Keep draining libdbus (~2 KiB per read_write pass) until reply pops or EOF disconnects. */
            continue;
        }
    }
}

LnvDBusConnection_ *lnv_dbus_client_connect_(const LnvDBusApi_ *api, const char *addr,
                                             int64_t deadline_ns, const LnvDBusWaitOps_ *ops,
                                             bool *out_broken)
{
    LnvDBusError_ err;
    LnvDBusConnection_ *conn;
    int dbus_fd = -1;
    LnvDBusMessage_ *hello = NULL;
    LnvDBusMessage_ *reply = NULL;
    bool aborted = false;

    if (api == NULL || addr == NULL || addr[0] == '\0') return NULL;
    memset(&err, 0, sizeof(err));
    api->error_init(&err);
    conn = api->conn_open_private(addr, &err);
    if (conn == NULL || api->error_is_set(&err)) {
        api->error_free(&err);
        if (conn != NULL) {
            api->conn_close(conn);
            api->conn_unref(conn);
        }
        return NULL;
    }
    api->error_free(&err);
    api->conn_set_exit_on_disconnect(conn, 0u);
    if (api->conn_get_unix_fd != NULL) (void)api->conn_get_unix_fd(conn, &dbus_fd);

    /* Phase 1: non-blocking SASL authentication driven strictly through poll(). */
    while (!api->conn_get_is_authenticated(conn)) {
        struct pollfd fds[2];
        int nfd = 0;
        int wake_idx = -1;
        int dbus_idx = -1;
        int64_t rem_ns;
        int wait_ms;
        int prc;

        if (lnv_dbus_cli_stopping_(ops)) goto fail;
        if (!api->conn_read_write(conn, 0)) {
            if (out_broken != NULL) *out_broken = true;
            goto fail;
        }
        if (api->conn_get_is_authenticated(conn)) break;
        /* Second non-blocking pass flushes any SASL response queued by the read pass (e.g. BEGIN). */
        if (!api->conn_read_write(conn, 0)) {
            if (out_broken != NULL) *out_broken = true;
            goto fail;
        }
        if (api->conn_get_is_authenticated(conn)) break;
        if (api->conn_get_is_connected != NULL && !api->conn_get_is_connected(conn)) {
            if (out_broken != NULL) *out_broken = true;
            goto fail;
        }

        rem_ns = deadline_ns - lnv_time_now_ns();
        if (rem_ns <= 0) goto fail;
        wait_ms = (int)(rem_ns / 1000000ll + (rem_ns % 1000000ll != 0));
        if (dbus_fd < 0 && api->conn_get_unix_fd != NULL) (void)api->conn_get_unix_fd(conn, &dbus_fd);
        /* Never a long wait here, also with the descriptor: one pass of libdbus either reads or writes. When the answer of the bus
           arrives just before the second pass, that one reads it, and our next line stays unsent. libdbus does not tell (only messages
           count as "to send"), and the bus waits for that line: nothing would ever become readable (KI-2413). */
        if (wait_ms > LNV_DBUS_AUTH_PASS_MS_) wait_ms = LNV_DBUS_AUTH_PASS_MS_;

        if (ops != NULL && ops->wake_fd >= 0) {
            wake_idx = nfd;
            fds[nfd].fd = ops->wake_fd;
            fds[nfd].events = POLLIN;
            fds[nfd].revents = 0;
            nfd++;
        }
        if (dbus_fd >= 0) {
            dbus_idx = nfd;
            fds[nfd].fd = dbus_fd;
            fds[nfd].events = POLLIN;
            fds[nfd].revents = 0;
            nfd++;
        }

        prc = poll(fds, (nfds_t)nfd, wait_ms);
        if (lnv_dbus_cli_stopping_(ops)) goto fail;
        if (prc < 0) continue;
        if (dbus_idx >= 0 && (fds[dbus_idx].revents & (POLLHUP | POLLERR | POLLNVAL)) != 0) {
            if (out_broken != NULL) *out_broken = true;
            goto fail;
        }
        if (wake_idx >= 0 && (fds[wake_idx].revents & POLLNVAL) != 0) {
            if (out_broken != NULL) *out_broken = true;
            goto fail;
        }
        if (wake_idx >= 0 && (fds[wake_idx].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
            if (ops->on_wake != NULL) ops->on_wake(ops->ctx);
            if (lnv_dbus_cli_stopping_(ops)) goto fail;
        }
    }

    if (lnv_dbus_cli_stopping_(ops)) goto fail;

    /* Phase 2: org.freedesktop.DBus.Hello over poll-driven call + record unique bus name. */
    hello = api->msg_new_method_call("org.freedesktop.DBus", "/org/freedesktop/DBus",
                                     "org.freedesktop.DBus", "Hello");
    if (hello == NULL) goto fail;
    reply = lnv_dbus_client_call_(api, conn, hello, deadline_ns, ops, out_broken, &aborted);
    api->msg_unref(hello);
    hello = NULL;
    if (reply == NULL || aborted ||
        api->msg_get_type(reply) != LNV_DBUS_MESSAGE_TYPE_METHOD_RETURN_) {
        if (reply != NULL) api->msg_unref(reply);
        goto fail;
    }
    if (api->bus_set_unique_name != NULL) {
        LnvDBusMessageIter_ it;
        if (api->msg_iter_init(reply, &it) &&
            api->msg_iter_get_arg_type(&it) == LNV_DBUS_TYPE_STRING_) {
            const char *uname = NULL;
            api->msg_iter_get_basic(&it, &uname);
            if (uname != NULL && uname[0] != '\0') {
                (void)api->bus_set_unique_name(conn, uname);
            }
        }
    }
    api->msg_unref(reply);
    if (lnv_dbus_cli_stopping_(ops)) goto fail;
    return conn;

fail:
    api->conn_close(conn);
    api->conn_unref(conn);
    return NULL;
}

#endif /* __linux__ && !__ANDROID__ */
