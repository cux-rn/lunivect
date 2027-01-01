/*
 * Lunivect Platform - the trash on Linux: the specification of freedesktop.org, version 1.0 (RFC-0039 section 8.2).
 * SPDX-License-Identifier: MIT
 *
 * A trash is a folder with "files", what was put there, and "info", a text for each of them that says where it was. The text is
 * made first, and the name of that file is what two programs cannot both get. Then one rename: before it the file is where it was,
 * after it in the trash. Nothing is copied, so a file only goes to a trash on its own volume.
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1
#elif !defined(_WIN32) && !defined(__APPLE__) && !defined(_XOPEN_SOURCE)
#  define _XOPEN_SOURCE 700
#endif
#include "../core/os_path.h"
#include "folders_internal.h"

#include "lunivect/core/url.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#if defined(__linux__) && !defined(__ANDROID__)
#  include <dlfcn.h>
#  include <poll.h>
#  include <pthread.h>
#endif

#define TRASH_NAME_MAX_ 255u
#define TRASH_ENDING_ ".trashinfo"
#define TRASH_TRIES_ 100u

typedef struct Trash_ {
    char item[LNV_OS_PATH_CHARS_];                          /* what goes there; no link in the folders in front of it */
    size_t folder_len;                                      /* of these; 0 for "/" */
    dev_t volume;
    dev_t item_dev;
    ino_t item_ino;
    mode_t item_mode;
    char place[LNV_OS_PATH_CHARS_ + TRASH_NAME_MAX_ + 8u];  /* a trash, and behind it for a while the name of something in it */
    size_t place_len;
} Trash_;

/* Why a trash cannot be used: what the caller has to know, or that there is none. */
static LnvResult trash_unusable_(int error)
{
    const LnvResult r = lnv_os_result_((uint32_t)error);
    return r == LNV_ERR_NO_SPACE || r == LNV_ERR_OUT_OF_MEMORY || r == LNV_ERR_IO || error == EMFILE || error == ENFILE ? r : LNV_ERR_UNSUPPORTED;
}

static bool trash_set_place_(Trash_ *t, const char *text, size_t len, const char *behind)
{
    const size_t more = strlen(behind);
    if (len + more > LNV_FS_MAX_PATH_BYTES) return false;
    memmove(t->place, text, len);
    memcpy(t->place + len, behind, more + 1u);
    t->place_len = len + more;
    return true;
}

/* "<place>/<folder>/<name><ending>". `name_len` and the ending have at most TRASH_NAME_MAX_ bytes together. */
static const char *trash_in_(Trash_ *t, const char *folder, const char *name, size_t name_len, const char *ending)
{
    const size_t folder_len = strlen(folder);
    char *p = t->place + t->place_len;
    *p++ = '/';
    memcpy(p, folder, folder_len);
    p += folder_len;
    if (name_len > 0u) *p++ = '/';
    memcpy(p, name, name_len);
    memcpy(p + name_len, ending, strlen(ending) + 1u);
    return t->place;
}

/* Is it in a trash already? Then there is a text about it. */
static bool trash_is_in_one_(Trash_ *t)
{
    static const char files[] = "/files";
    const size_t n = sizeof(files) - 1u;
    const char *const name = t->item + t->folder_len + 1u;
    struct stat st;
    if (t->folder_len < n || memcmp(t->item + t->folder_len - n, files, n) != 0) return false;
    if (strlen(name) + sizeof(TRASH_ENDING_) - 1u > TRASH_NAME_MAX_ || !trash_set_place_(t, t->item, t->folder_len - n, "")) return false;
    return lstat(trash_in_(t, "info", name, strlen(name), TRASH_ENDING_), &st) == 0;
}

static LnvResult trash_find_item_(Trash_ *t, const char *path)
{
    char os[LNV_OS_PATH_CHARS_], folder[PATH_MAX];
    struct stat st;
    char *name;
    size_t len;
    LnvResult r = lnv_os_path_(path, os);
    if (r != LNV_OK) return r;
    name = strrchr(os, '/');
    if (name != NULL) *name++ = '\0';
    else name = os;
    if (realpath(name == os ? "." : os[0] == '\0' ? "/" : os, folder) == NULL || stat(folder, &st) != 0) return lnv_os_result_((uint32_t)errno);
    t->volume = st.st_dev;
    t->folder_len = folder[1] == '\0' ? 0u : strlen(folder);
    len = strlen(name);
    if (t->folder_len + 1u + len > LNV_FS_MAX_PATH_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    memcpy(t->item, folder, t->folder_len);
    t->item[t->folder_len] = '/';
    memcpy(t->item + t->folder_len + 1u, name, len + 1u);
    if (lstat(t->item, &st) != 0) return lnv_os_result_((uint32_t)errno);
    t->item_dev = st.st_dev;
    t->item_ino = st.st_ino;
    t->item_mode = st.st_mode;
    return trash_is_in_one_(t) ? LNV_ERR_UNSUPPORTED : LNV_OK;
}

/* The name that the file gets in the trash: its own if it can be, otherwise with a number, "a.2.txt". Not more than `max` bytes. */
static void trash_name_(const Trash_ *t, unsigned try_number, size_t max, char *out)
{
    const char *const name = t->item + t->folder_len + 1u;
    const char *const dot = strrchr(name, '.');
    const size_t len = strlen(name);
    size_t end = dot != NULL && dot != name && len - (size_t)(dot - name) <= 16u ? len - (size_t)(dot - name) : 0u, stem = len - end;
    char number[16] = "";
    size_t n = 0u;
    if (try_number > 1u) {
        /* After some tries one that nobody has counted up to. */
        struct timespec now = {0, 0};
        if (try_number > 20u) (void)clock_gettime(CLOCK_REALTIME, &now);
        (void)snprintf(number, sizeof(number), ".%lu", (unsigned long)try_number + (unsigned long)now.tv_nsec);
        n = strlen(number);
    }
    if (stem + n + end > max) {
        stem = max - n - end;
        while (stem > 1u && ((unsigned char)name[stem] & 0xC0u) == 0x80u) --stem;       /* not in the middle of a character */
    }
    memcpy(out, name, stem);
    memcpy(out + stem, number, n);
    memcpy(out + stem + n, name + len - end, end);
    out[stem + n + end] = '\0';
}

static int trash_write_(int fd, const char *text, size_t size)
{
    int error = 0;
    while (size > 0u && error == 0) {
        const ssize_t n = write(fd, text, size);
        if (n > 0) {
            text += n;
            size -= (size_t)n;
        } else if (n == 0 || errno != EINTR) {
            error = n == 0 ? ENOSPC : errno;
        }
    }
    if (close(fd) != 0 && error == 0 && errno != EINTR) error = errno;
    return error;
}

/* Can others write to a folder although they cannot put another one in its place? Some volumes have no permissions (NTFS and exFAT as
 * they are often mounted): all is open there, also the folder that the trash is in, and to refuse it would protect nothing. */
static bool trash_is_open_(const struct stat *st, const struct stat *parent)
{
    mode_t others = st->st_mode & 0022u;
    if ((parent->st_mode & S_ISVTX) == 0u) others &= ~(parent->st_mode & (parent->st_gid == st->st_gid ? 0022u : 0002u));
    return others != 0u;
}

/* Into the trash at t->place, with this text. `own`: that folder, on a volume; NULL: the trash in the home of the user, who can
 * have made links in there. */
static LnvResult trash_move_(Trash_ *t, LnvStr text, const struct stat *own)
{
    static const char *const folders[] = {"info", "files"};     /* on another volume: checked before writing info */
    char name[TRASH_NAME_MAX_ + 1u];
    size_t max = TRASH_NAME_MAX_ - (sizeof(TRASH_ENDING_) - 1u);
    struct stat st;
    unsigned i;
    for (i = 0u; i < 2u; ++i) {
        const char *const folder = trash_in_(t, folders[i], "", 0u, "");
        if (mkdir(folder, 0700) != 0 && errno != EEXIST) return trash_unusable_(errno);
        if ((own == NULL ? stat(folder, &st) : lstat(folder, &st)) != 0) return trash_unusable_(errno);
        if (!S_ISDIR(st.st_mode)) return LNV_ERR_UNSUPPORTED;
        if (own != NULL && (st.st_uid != getuid() || trash_is_open_(&st, own))) return LNV_ERR_UNSUPPORTED;
        if (i == 1u && st.st_dev != t->volume) return LNV_ERR_UNSUPPORTED;
    }
    for (i = 1u; i <= TRASH_TRIES_; ++i) {
        int fd, error;
        trash_name_(t, i, max, name);
        fd = open(trash_in_(t, "info", name, strlen(name), TRASH_ENDING_), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (fd < 0) {
            if (errno == ENAMETOOLONG && max > 100u) max = 100u;        /* a file system that hides the names has less room for them */
            else if (errno != EEXIST && errno != EINTR) return trash_unusable_(errno);
            continue;
        }
        error = trash_write_(fd, text.ptr, text.len);
        if (error == 0) {
            const char *const dst = trash_in_(t, "files", name, strlen(name), "");
            error = lnv_os_rename_new_(t->item, dst);
            if (error == 0) return LNV_OK;
            /* Network filesystems can report an error after the rename already committed (KI-2106): keep .trashinfo. */
            if (error != EEXIST) {
                struct stat dst_st, src_st;
                if (lstat(dst, &dst_st) == 0 && dst_st.st_dev == t->item_dev && dst_st.st_ino == t->item_ino &&
                    lstat(t->item, &src_st) != 0 && errno == ENOENT) {
                    return LNV_OK;
                }
            }
        }
        (void)unlink(trash_in_(t, "info", name, strlen(name), TRASH_ENDING_));
        if (error != EEXIST) return lnv_os_result_((uint32_t)error);    /* EEXIST: something is there that has no text */
    }
    return LNV_ERR_IO;
}

/* `was`: where it is, as the text says it. LNV_ERR_UNSUPPORTED: another trash may be able to take it. */
static LnvResult trash_put_(Trash_ *t, const char *was, const struct stat *own)
{
    const time_t now = time(NULL);
    char date[40];
    struct tm local;
    LnvStrBuf text;
    LnvResult r;
    if (localtime_r(&now, &local) == NULL || strftime(date, sizeof(date), "\nDeletionDate=%Y-%m-%dT%H:%M:%S\n", &local) == 0u) return LNV_ERR_IO;
    lnv_strbuf_init(&text, NULL);
    r = lnv_strbuf_append_cstr(&text, "[Trash Info]\nPath=");
    if (r == LNV_OK) r = lnv_url_append_encoded(&text, lnv_str_from_cstr(was), LNV_URL_KEEP_SLASH);
    if (r == LNV_OK) r = lnv_strbuf_append_cstr(&text, date);
    if (r == LNV_OK) r = trash_move_(t, lnv_strbuf_view(&text), own);
    lnv_strbuf_destroy(&text);
    return r;
}

/* Would t->place be on the volume of the file? What there is of it decides. */
static bool trash_is_near_(const Trash_ *t)
{
    char path[LNV_OS_PATH_CHARS_];
    struct stat st;
    size_t len = t->place_len;
    memcpy(path, t->place, len + 1u);
    while (stat(path, &st) != 0) {
        while (len > 1u && path[len - 1u] != '/') --len;
        if (len > 1u) --len;            /* the '/', but not that of the root */
        else if (path[1] == '\0') return false;
        path[len] = '\0';
    }
    return st.st_dev == t->volume;
}

/* *far: the file is on another volume than the home of the user. Only then may the trash of that volume be used: a home whose trash
 * does not work is no reason to make one in "/". */
static LnvResult trash_in_home_(Trash_ *t, bool *far)
{
    LnvStrBuf folder;
    LnvResult r;
    lnv_strbuf_init(&folder, NULL);
    r = lnv_folder_path(NULL, LNV_FOLDER_DATA, "Trash", &folder);       /* $XDG_DATA_HOME/Trash */
    *far = r == LNV_ERR_NOT_FOUND;      /* no home at all */
    if (r == LNV_OK && !trash_set_place_(t, lnv_strbuf_cstr(&folder), folder.len, "")) r = LNV_ERR_UNSUPPORTED;
    lnv_strbuf_destroy(&folder);
    if (r == LNV_OK) {
        *far = !trash_is_near_(t);
        if (*far) return LNV_ERR_UNSUPPORTED;
        r = lnv_fs_make_dir(t->place, LNV_FS_PARENTS | LNV_FS_PRIVATE);
    }
    if (r == LNV_OK) return trash_put_(t, t->item, NULL);
    return r == LNV_ERR_OUT_OF_MEMORY || r == LNV_ERR_NO_SPACE ? r : LNV_ERR_UNSUPPORTED;
}

/* The folder t->place, which is made if it is not there. Others can write to the folder that it is in: it must be ours, no link,
 * and not open to others. */
static LnvResult trash_in_own_(Trash_ *t, size_t top)
{
    struct stat st, parent;
    char *const slash = strrchr(t->place, '/');
    int error;
    if (mkdir(t->place, 0700) != 0 && errno != EEXIST) return trash_unusable_(errno);
    if (lstat(t->place, &st) != 0) return trash_unusable_(errno);
    *slash = '\0';
    error = stat(slash != t->place ? t->place : "/", &parent) == 0 ? 0 : errno;
    *slash = '/';
    if (error != 0) return trash_unusable_(error);
    return S_ISDIR(st.st_mode) && st.st_uid == getuid() && !trash_is_open_(&st, &parent) ? trash_put_(t, t->item + top + 1u, &st)
                                                                                         : LNV_ERR_UNSUPPORTED;
}

static LnvResult trash_in_volume_(Trash_ *t)
{
    char own[24];
    struct stat st;
    size_t top = t->folder_len;         /* of the highest folder on this volume */
    LnvResult r = LNV_ERR_UNSUPPORTED;
    while (top > 0u) {
        size_t up = top - 1u;
        bool same;
        while (t->item[up] != '/') --up;
        t->item[up] = '\0';
        same = stat(up > 0u ? t->item : "/", &st) == 0 && st.st_dev == t->volume;
        t->item[up] = '/';
        if (!same) break;
        top = up;
    }
    /* A folder for everybody, made by the administrator (or the user themselves). */
    if (trash_set_place_(t, t->item, top, "/.Trash") && lstat(t->place, &st) == 0 && S_ISDIR(st.st_mode) && (st.st_mode & S_ISVTX) != 0u &&
        (st.st_uid == 0u || st.st_uid == getuid())) {
        (void)snprintf(own, sizeof(own), "/%lu", (unsigned long)getuid());
        if (trash_set_place_(t, t->place, t->place_len, own)) r = trash_in_own_(t, top);
    }
    (void)snprintf(own, sizeof(own), "/.Trash-%lu", (unsigned long)getuid());
    if (r == LNV_ERR_UNSUPPORTED && trash_set_place_(t, t->item, top, own)) r = trash_in_own_(t, top);
    return r;
}

/* The home of a program in Flatpak or Snap is its own: nobody would find the file in the trash there (KI-2056). */
static bool trash_is_boxed_(void)
{
    const char *const snap = getenv("SNAP");
    return (snap != NULL && snap[0] != '\0') || access("/.flatpak-info", F_OK) == 0;
}

#if defined(__linux__) && !defined(__ANDROID__)

/* Minimal runtime-loaded libdbus-1 subset for org.freedesktop.portal.Trash.TrashFile (KI-2056).
 * Kept self-contained with trash_-prefixed types so trash_linux.c works in non-SDL builds and
 * never collides with dbus_linux_internal.c in the single-file amalgamation. */
#  define TRASH_DBUS_TYPE_INVALID_ 0
#  define TRASH_DBUS_TYPE_STRING_ ((int)'s')
#  define TRASH_DBUS_TYPE_UINT32_ ((int)'u')
#  define TRASH_DBUS_TYPE_UNIX_FD_ ((int)'h')
#  define TRASH_DBUS_MSG_METHOD_RETURN_ 2
#  define TRASH_DBUS_MSG_ERROR_ 3
#  ifndef TRASH_PORTAL_TIMEOUT_MS_
#    define TRASH_PORTAL_TIMEOUT_MS_ 5000
#  endif

typedef struct TrashDBusConn_ TrashDBusConn_;
typedef struct TrashDBusMsg_ TrashDBusMsg_;

typedef struct TrashDBusError_ {
    const char *name;
    const char *message;
    unsigned int dummy1 : 1;
    unsigned int dummy2 : 1;
    unsigned int dummy3 : 1;
    unsigned int dummy4 : 1;
    unsigned int dummy5 : 1;
    void *padding1;
} TrashDBusError_;

typedef struct TrashDBusIter_ {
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
} TrashDBusIter_;

typedef struct TrashDBusApi_ {
    int (*threads_init_default)(void);
    void (*error_init)(TrashDBusError_ *err);
    void (*error_free)(TrashDBusError_ *err);
    int (*error_is_set)(const TrashDBusError_ *err);
    TrashDBusConn_ *(*conn_open_private)(const char *addr, TrashDBusError_ *err);
    void (*conn_set_exit_on_disconnect)(TrashDBusConn_ *conn, uint32_t exit_on_disconnect);
    void (*conn_close)(TrashDBusConn_ *conn);
    void (*conn_unref)(TrashDBusConn_ *conn);
    int (*conn_get_is_authenticated)(TrashDBusConn_ *conn);
    int (*conn_get_is_connected)(TrashDBusConn_ *conn);
    int (*conn_get_unix_fd)(TrashDBusConn_ *conn, int *fd);
    int (*conn_can_send_type)(TrashDBusConn_ *conn, int type);
    int (*conn_has_messages_to_send)(TrashDBusConn_ *conn);
    int (*conn_read_write)(TrashDBusConn_ *conn, int timeout_ms);
    int (*conn_send)(TrashDBusConn_ *conn, TrashDBusMsg_ *msg, uint32_t *serial);
    TrashDBusMsg_ *(*conn_pop_message)(TrashDBusConn_ *conn);
    int (*bus_set_unique_name)(TrashDBusConn_ *conn, const char *name);
    TrashDBusMsg_ *(*msg_new_method_call)(const char *dest, const char *path, const char *iface, const char *method);
    void (*msg_unref)(TrashDBusMsg_ *msg);
    int (*msg_get_type)(TrashDBusMsg_ *msg);
    uint32_t (*msg_get_reply_serial)(TrashDBusMsg_ *msg);
    int (*msg_append_args)(TrashDBusMsg_ *msg, int first_arg_type, ...);
    int (*msg_iter_init)(TrashDBusMsg_ *msg, TrashDBusIter_ *iter);
    int (*msg_iter_get_arg_type)(TrashDBusIter_ *iter);
    void (*msg_iter_get_basic)(TrashDBusIter_ *iter, void *val);
} TrashDBusApi_;

static pthread_once_t trash_dbus_once_ = PTHREAD_ONCE_INIT;
static TrashDBusApi_ trash_dbus_api_;
static bool trash_dbus_ready_ = false;

static bool trash_dbus_sym_(void *lib, const char *name, void *out_fn)
{
    void *sym = dlsym(lib, name);
    if (sym == NULL) return false;
    memcpy(out_fn, &sym, sizeof(sym));
    return true;
}

static void trash_dbus_init_once_(void)
{
    /* Never dlclose libdbus-1: its global state/locks can remain referenced by other threads/modules. */
    void *lib = dlopen("libdbus-1.so.3", RTLD_LAZY | RTLD_LOCAL);
    TrashDBusApi_ a;
    if (lib == NULL) return;
    memset(&a, 0, sizeof(a));
    if (!(trash_dbus_sym_(lib, "dbus_threads_init_default", &a.threads_init_default) || true) ||
        !trash_dbus_sym_(lib, "dbus_error_init", &a.error_init) ||
        !trash_dbus_sym_(lib, "dbus_error_free", &a.error_free) ||
        !trash_dbus_sym_(lib, "dbus_error_is_set", &a.error_is_set) ||
        !trash_dbus_sym_(lib, "dbus_connection_open_private", &a.conn_open_private) ||
        !trash_dbus_sym_(lib, "dbus_connection_set_exit_on_disconnect", &a.conn_set_exit_on_disconnect) ||
        !trash_dbus_sym_(lib, "dbus_connection_close", &a.conn_close) ||
        !trash_dbus_sym_(lib, "dbus_connection_unref", &a.conn_unref) ||
        !trash_dbus_sym_(lib, "dbus_connection_get_is_authenticated", &a.conn_get_is_authenticated) ||
        !(trash_dbus_sym_(lib, "dbus_connection_get_is_connected", &a.conn_get_is_connected) || true) ||
        !trash_dbus_sym_(lib, "dbus_connection_get_unix_fd", &a.conn_get_unix_fd) ||
        !trash_dbus_sym_(lib, "dbus_connection_can_send_type", &a.conn_can_send_type) ||
        !(trash_dbus_sym_(lib, "dbus_connection_has_messages_to_send", &a.conn_has_messages_to_send) || true) ||
        !trash_dbus_sym_(lib, "dbus_connection_read_write", &a.conn_read_write) ||
        !trash_dbus_sym_(lib, "dbus_connection_send", &a.conn_send) ||
        !trash_dbus_sym_(lib, "dbus_connection_pop_message", &a.conn_pop_message) ||
        !(trash_dbus_sym_(lib, "dbus_bus_set_unique_name", &a.bus_set_unique_name) || true) ||
        !trash_dbus_sym_(lib, "dbus_message_new_method_call", &a.msg_new_method_call) ||
        !trash_dbus_sym_(lib, "dbus_message_unref", &a.msg_unref) ||
        !trash_dbus_sym_(lib, "dbus_message_get_type", &a.msg_get_type) ||
        !trash_dbus_sym_(lib, "dbus_message_get_reply_serial", &a.msg_get_reply_serial) ||
        !trash_dbus_sym_(lib, "dbus_message_append_args", &a.msg_append_args) ||
        !trash_dbus_sym_(lib, "dbus_message_iter_init", &a.msg_iter_init) ||
        !trash_dbus_sym_(lib, "dbus_message_iter_get_arg_type", &a.msg_iter_get_arg_type) ||
        !trash_dbus_sym_(lib, "dbus_message_iter_get_basic", &a.msg_iter_get_basic)) {
        return;
    }
    if (a.threads_init_default != NULL) (void)a.threads_init_default();
    trash_dbus_api_ = a;
    trash_dbus_ready_ = true;
}

static int64_t trash_now_ms_(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000L);
}

/* Resolve session bus address: DBUS_SESSION_BUS_ADDRESS, else $XDG_RUNTIME_DIR/bus (never autolaunch). */
static bool trash_dbus_session_addr_(char *out, size_t cap)
{
    const char *env = getenv("DBUS_SESSION_BUS_ADDRESS");
    const char *rt;
    char sock_path[PATH_MAX];
    struct stat st;
    int n;
    if (env != NULL && env[0] != '\0') {
        size_t len = strlen(env);
        if (len + 1u > cap) return false;
        memcpy(out, env, len + 1u);
        return true;
    }
    rt = getenv("XDG_RUNTIME_DIR");
    if (rt == NULL || rt[0] != '/') return false;
    n = snprintf(sock_path, sizeof(sock_path), "%s/bus", rt);
    if (n <= 0 || (size_t)n >= sizeof(sock_path)) return false;
    if (stat(sock_path, &st) != 0 || !S_ISSOCK(st.st_mode) || st.st_uid != geteuid()) return false;
    {
        static const char hex[] = "0123456789abcdef";
        const char prefix[] = "unix:path=";
        size_t pos = sizeof(prefix) - 1u, i;
        if (pos + 1u > cap) return false;
        memcpy(out, prefix, pos);
        for (i = 0u; sock_path[i] != '\0'; ++i) {
            unsigned char ch = (unsigned char)sock_path[i];
            bool plain = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
                         ch == '-' || ch == '_' || ch == '/' || ch == '.' || ch == '\\' || ch == '*';
            if (plain) {
                if (pos + 2u > cap) return false;
                out[pos++] = (char)ch;
            } else {
                if (pos + 4u > cap) return false;
                out[pos++] = '%';
                out[pos++] = hex[ch >> 4];
                out[pos++] = hex[ch & 0x0Fu];
            }
        }
        out[pos] = '\0';
        return true;
    }
}

static bool trash_dbus_poll_step_(const TrashDBusApi_ *api, TrashDBusConn_ *conn, int conn_fd, int64_t deadline_ms,
                                  bool want_write)
{
    struct pollfd pfd;
    int64_t now = trash_now_ms_();
    int rem;
    if (now >= deadline_ms) return false;
    rem = (int)(deadline_ms - now);
    if (rem > 100) rem = 100;
    pfd.fd = conn_fd;
    pfd.events = (short)(POLLIN | (want_write ? POLLOUT : 0));
    pfd.revents = 0;
    if (poll(&pfd, 1u, rem) < 0 && errno != EINTR) return false;
    if ((pfd.revents & POLLNVAL) != 0) return false;
    if (!api->conn_read_write(conn, 0)) return false;
    if (api->conn_get_is_connected != NULL && !api->conn_get_is_connected(conn)) return false;
    return true;
}

static TrashDBusMsg_ *trash_dbus_wait_reply_(const TrashDBusApi_ *api, TrashDBusConn_ *conn, int conn_fd,
                                             uint32_t serial, int64_t deadline_ms)
{
    for (;;) {
        TrashDBusMsg_ *m;
        bool want_write;
        (void)api->conn_read_write(conn, 0);
        while ((m = api->conn_pop_message(conn)) != NULL) {
            int mt = api->msg_get_type(m);
            if ((mt == TRASH_DBUS_MSG_METHOD_RETURN_ || mt == TRASH_DBUS_MSG_ERROR_) &&
                api->msg_get_reply_serial(m) == serial) {
                return m;
            }
            api->msg_unref(m);
        }
        if (api->conn_get_is_connected != NULL && !api->conn_get_is_connected(conn)) return NULL;
        want_write = api->conn_has_messages_to_send != NULL && api->conn_has_messages_to_send(conn) != 0;
        if (!trash_dbus_poll_step_(api, conn, conn_fd, deadline_ms, want_write)) return NULL;
    }
}

/* Call org.freedesktop.portal.Trash.TrashFile(h fd) -> (u result) on the session bus.
 * Per xdg-desktop-portal (data/org.freedesktop.portal.Trash.xml & desktop-portal/trash.c):
 * result == 1 means success; 0 (or any future non-1 value) or D-Bus error means failure. */
static LnvResult trash_portal_send_fd_(int fd)
{
    const TrashDBusApi_ *api;
    char addr[PATH_MAX + 64u];
    TrashDBusError_ err;
    TrashDBusConn_ *conn = NULL;
    TrashDBusMsg_ *hello = NULL, *hreply = NULL, *call = NULL, *reply = NULL;
    int conn_fd = -1;
    int64_t deadline_ms;
    uint32_t serial = 0u;
    LnvResult res = LNV_ERR_UNSUPPORTED;

    (void)pthread_once(&trash_dbus_once_, trash_dbus_init_once_);
    if (!trash_dbus_ready_) return LNV_ERR_UNSUPPORTED;
    api = &trash_dbus_api_;
    if (!trash_dbus_session_addr_(addr, sizeof(addr))) return LNV_ERR_UNSUPPORTED;

    api->error_init(&err);
    conn = api->conn_open_private(addr, &err);
    if (conn == NULL || api->error_is_set(&err)) {
        api->error_free(&err);
        if (conn != NULL) {
            api->conn_close(conn);
            api->conn_unref(conn);
        }
        return LNV_ERR_UNSUPPORTED;
    }
    api->error_free(&err);
    api->conn_set_exit_on_disconnect(conn, 0u);
    if (!api->conn_get_unix_fd(conn, &conn_fd) || conn_fd < 0) goto done;

    deadline_ms = trash_now_ms_() + (int64_t)(TRASH_PORTAL_TIMEOUT_MS_);
    while (!api->conn_get_is_authenticated(conn)) {
        if (!trash_dbus_poll_step_(api, conn, conn_fd, deadline_ms, true)) goto done;
    }

    hello = api->msg_new_method_call("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "Hello");
    if (hello == NULL || !api->conn_send(conn, hello, &serial)) goto done;
    api->msg_unref(hello);
    hello = NULL;
    hreply = trash_dbus_wait_reply_(api, conn, conn_fd, serial, deadline_ms);
    if (hreply == NULL || api->msg_get_type(hreply) != TRASH_DBUS_MSG_METHOD_RETURN_) goto done;
    if (api->bus_set_unique_name != NULL) {
        TrashDBusIter_ it;
        if (api->msg_iter_init(hreply, &it) && api->msg_iter_get_arg_type(&it) == TRASH_DBUS_TYPE_STRING_) {
            const char *uname = NULL;
            api->msg_iter_get_basic(&it, &uname);
            if (uname != NULL) (void)api->bus_set_unique_name(conn, uname);
        }
    }
    api->msg_unref(hreply);
    hreply = NULL;

    if (!api->conn_can_send_type(conn, TRASH_DBUS_TYPE_UNIX_FD_)) goto done;

    call = api->msg_new_method_call("org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop",
                                    "org.freedesktop.portal.Trash", "TrashFile");
    if (call == NULL) goto done;
    if (!api->msg_append_args(call, TRASH_DBUS_TYPE_UNIX_FD_, &fd, TRASH_DBUS_TYPE_INVALID_)) goto done;
    serial = 0u;
    if (!api->conn_send(conn, call, &serial)) goto done;
    api->msg_unref(call);
    call = NULL;

    reply = trash_dbus_wait_reply_(api, conn, conn_fd, serial, deadline_ms);
    if (reply != NULL && api->msg_get_type(reply) == TRASH_DBUS_MSG_METHOD_RETURN_) {
        TrashDBusIter_ it;
        if (api->msg_iter_init(reply, &it) && api->msg_iter_get_arg_type(&it) == TRASH_DBUS_TYPE_UINT32_) {
            uint32_t portal_result = 0u;
            api->msg_iter_get_basic(&it, &portal_result);
            if (portal_result == 1u) res = LNV_OK;
        }
    }

done:
    if (hello != NULL) api->msg_unref(hello);
    if (hreply != NULL) api->msg_unref(hreply);
    if (call != NULL) api->msg_unref(call);
    if (reply != NULL) api->msg_unref(reply);
    if (conn != NULL) {
        api->conn_close(conn);
        api->conn_unref(conn);
    }
    return res;
}

/* Open `t->item` with the exact flags xdg-desktop-portal's xdp_app_info_get_path_for_fd accepts (KI-2056):
 * - Regular files: O_RDWR | O_CLOEXEC | O_NOFOLLOW (portal requires r/w access proof).
 * - Directories: O_PATH | O_CLOEXEC | O_RDONLY WITHOUT O_NOFOLLOW (portal explicitly rejects O_PATH|O_NOFOLLOW;
 *   fstat verifies S_ISDIR + same dev/ino to guard against symlink swap after lstat).
 * - Symlinks & special files: cannot be safely passed without following or blocking -> LNV_ERR_UNSUPPORTED. */
static LnvResult trash_in_portal_(const Trash_ *t)
{
    struct stat st;
    int fd = -1;
    LnvResult r;

    if (S_ISLNK(t->item_mode)) return LNV_ERR_UNSUPPORTED;
    if (S_ISREG(t->item_mode)) {
        fd = open(t->item, O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0);
        if (fd < 0) {
            if (errno == ELOOP || errno == EISDIR) return LNV_ERR_UNSUPPORTED;
            return lnv_os_result_((uint32_t)errno);
        }
        if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_dev != t->item_dev || st.st_ino != t->item_ino) {
            (void)close(fd);
            return LNV_ERR_BUSY;
        }
    } else if (S_ISDIR(t->item_mode)) {
#  if defined(O_PATH)
        fd = open(t->item, O_PATH | O_CLOEXEC | O_RDONLY, 0);
        if (fd < 0) return lnv_os_result_((uint32_t)errno);
        if (fstat(fd, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_dev != t->item_dev || st.st_ino != t->item_ino) {
            (void)close(fd);
            return LNV_ERR_BUSY;
        }
#  else
        return LNV_ERR_UNSUPPORTED;
#  endif
    } else {
        return LNV_ERR_UNSUPPORTED;
    }
    r = trash_portal_send_fd_(fd);
    (void)close(fd);
    return r;
}

#else

static LnvResult trash_in_portal_(const Trash_ *t)
{
    LNV_UNUSED(t);
    return LNV_ERR_UNSUPPORTED;
}

#endif

LnvResult lnv_trash_(const char *path)
{
    Trash_ t;
    bool far = false;
    LnvResult r = trash_find_item_(&t, path);
    if (r != LNV_OK) return r;
    if (trash_is_boxed_()) return trash_in_portal_(&t);
    r = trash_in_home_(&t, &far);
    return far ? trash_in_volume_(&t) : r;
}
