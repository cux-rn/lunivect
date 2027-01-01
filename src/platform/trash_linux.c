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
#if defined(__linux__) && !defined(__ANDROID__)
#  include "dbus_client_linux.h"
#  include "lunivect/core/time.h"
#endif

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

#  ifndef TRASH_PORTAL_TIMEOUT_MS_
#    define TRASH_PORTAL_TIMEOUT_MS_ 5000
#  endif

/* Call org.freedesktop.portal.Trash.TrashFile(h fd) -> (u result) on the session bus via the
 * shared non-blocking D-Bus client (dbus_client_linux.c).
 * Per xdg-desktop-portal (data/org.freedesktop.portal.Trash.xml & desktop-portal/trash.c):
 * result == 1 means success; 0 (or any future non-1 value) or D-Bus error means failure. */
static LnvResult trash_portal_send_fd_(int fd)
{
    const LnvDBusApi_ *api = lnv_dbus_client_api_();
    char addr[PATH_MAX * 3u + 32u];
    LnvDBusConnection_ *conn = NULL;
    LnvDBusMessage_ *call = NULL;
    LnvDBusMessage_ *reply = NULL;
    int64_t deadline_ns;
    LnvResult res = LNV_ERR_UNSUPPORTED;

    if (api == NULL || !lnv_dbus_client_session_addr_(addr, sizeof(addr))) return LNV_ERR_UNSUPPORTED;
    deadline_ns = lnv_time_now_ns() + (int64_t)(TRASH_PORTAL_TIMEOUT_MS_) * 1000000ll;
    conn = lnv_dbus_client_connect_(api, addr, deadline_ns, NULL, NULL);
    if (conn == NULL) return LNV_ERR_UNSUPPORTED;
    if (api->conn_can_send_type == NULL || !api->conn_can_send_type(conn, LNV_DBUS_TYPE_UNIX_FD_)) goto done;

    call = api->msg_new_method_call("org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop",
                                    "org.freedesktop.portal.Trash", "TrashFile");
    if (call == NULL) goto done;
    if (!api->msg_append_args(call, LNV_DBUS_TYPE_UNIX_FD_, &fd, LNV_DBUS_TYPE_INVALID_)) goto done;
    reply = lnv_dbus_client_call_(api, conn, call, deadline_ns, NULL, NULL, NULL);
    if (reply != NULL && api->msg_get_type(reply) == LNV_DBUS_MESSAGE_TYPE_METHOD_RETURN_) {
        LnvDBusMessageIter_ it;
        if (api->msg_iter_init(reply, &it) && api->msg_iter_get_arg_type(&it) == LNV_DBUS_TYPE_UINT32_) {
            uint32_t portal_result = 0u;
            api->msg_iter_get_basic(&it, &portal_result);
            if (portal_result == 1u) res = LNV_OK;
        }
    }

done:
    if (call != NULL) api->msg_unref(call);
    if (reply != NULL) api->msg_unref(reply);
    api->conn_close(conn);
    api->conn_unref(conn);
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
