/*
 * Lunivect Core - files and folders on the disk (design: RFC-0039 section 4).
 * SPDX-License-Identifier: MIT
 *
 * For the user's own files, anywhere. For resources of the application use fs.h, which stays inside one folder.
 * Everything here waits for the disk or the network: call it from a worker thread if the user interface must not stop.
 *
 * Paths are UTF-8, at most LNV_FS_MAX_PATH_BYTES long, absolute or relative to the current folder. '/' at the end does not
 * count. macOS and iOS take 1023 bytes, and a link in the path counts together with what comes behind it: more than that is
 * LNV_ERR_LIMIT_EXCEEDED. On Windows paths are taken like this, always:
 *   - '/' and '\' both work, "." and ".." are resolved in the text, and long paths work without a manifest.
 *   - Names are taken as they are. "NUL" and "a." are names of files, which exist if a program such as WSL made them; the
 *     functions that make something new refuse them, because most other programs cannot use them. Files opened with
 *     lnv_native_file_system follow the rules of the system instead: there "a." is "a" and "NUL" is a device.
 *   - Refused, LNV_ERR_INVALID_ARGUMENT: devices ("\\.\..."), "C:a" (relative to the last folder on that drive), and ':' in
 *     a name, which would mean a hidden second content of the file.
 *
 * Links are symbolic links and the junctions of Windows. The functions do not follow one at the end of a path unless they are
 * told to (LNV_FS_FOLLOW_LINKS); links in the middle of a path are followed as usual. So these functions are no protection
 * against a path from outside: see lnv_path_normalize and lnv_dir_file_system_create in fs.h.
 *
 * There is no function that only says whether a file exists: by the time you use the answer it can be wrong. Do what you want
 * to do, and look at the result.
 * @stability experimental
 */
#ifndef LUNIVECT_CORE_FILES_H
#define LUNIVECT_CORE_FILES_H

#include "lunivect/core/alloc.h"
#include "lunivect/core/text.h"

LNV_EXTERN_C_BEGIN

#define LNV_FS_MAX_PATH_BYTES 4096u

/** What a function may do; each function says which ones it takes, and refuses the others. */
typedef uint32_t LnvFsFlags;
#define LNV_FS_FOLLOW_LINKS 0x1u   /* if the path itself is a link, use what it leads to */
#define LNV_FS_REPLACE      0x2u   /* replace an existing file; without it LNV_ERR_ALREADY_EXISTS. Never replaces a folder */
#define LNV_FS_PARENTS      0x4u   /* also create the missing folders above; it is fine if the folder exists */
#define LNV_FS_PRIVATE      0x8u   /* what is created is for this user only (folders 0700, files 0600); no effect on Windows */

typedef uint32_t LnvFileType;
#define LNV_FILE_TYPE_FILE   1u
#define LNV_FILE_TYPE_FOLDER 2u
#define LNV_FILE_TYPE_LINK   3u   /* symbolic link or Windows junction */
#define LNV_FILE_TYPE_OTHER  4u   /* device, pipe, socket */

typedef uint32_t LnvFileAttributes;
#define LNV_FILE_ATTR_READ_ONLY 0x1u   /* Windows: the read-only attribute of a file; elsewhere: nobody has write permission.
                                        * Does not say whether this program may write: to know that, try */
#define LNV_FILE_ATTR_HIDDEN    0x2u   /* Windows: the hidden attribute; elsewhere: the name starts with '.'; macOS: also the hidden flag */
#define LNV_FILE_ATTR_HAS_ID    0x4u   /* `id` is known; on Windows some network folders have none, and files that this program may not open */

/** Two paths with the same id lead to the same file, for as long as the file exists. */
typedef struct LnvFileId {
    uint64_t volume;
    uint64_t file[2];
} LnvFileId;

typedef struct LnvFileInfo {
    uint32_t size;               /* = sizeof(LnvFileInfo); not the size of the file */
    LnvFileType type;
    LnvFileAttributes attributes;
    uint64_t byte_size;          /* of the contents; 0 for everything but files */
    int64_t modified_ns;         /* nanoseconds since 1970-01-01 00:00 UTC, limited to what int64_t holds (1677..2262) */
    LnvFileId id;
} LnvFileInfo;

/** @thread any-thread @ownership None. @return A zeroed LnvFileInfo with `size` set. @stability experimental */
LNV_INLINE LnvFileInfo lnv_file_info_default(void)
{
    LnvFileInfo info;
    info.size = (uint32_t)sizeof(LnvFileInfo);
    info.type = 0u;
    info.attributes = 0u;
    info.byte_size = 0u;
    info.modified_ns = 0;
    info.id.volume = 0u;
    info.id.file[0] = 0u;
    info.id.file[1] = 0u;
    return info;
}

/**
 * What the system knows about a file or folder.
 * @thread any-thread (blocks)
 * @param flags LNV_FS_FOLLOW_LINKS or 0. With 0 a link is reported as LNV_FILE_TYPE_LINK.
 * @param info  `size` must be set. On failure everything else is 0.
 * @return LNV_OK, LNV_ERR_NOT_FOUND (also: a link that leads nowhere, with LNV_FS_FOLLOW_LINKS), LNV_ERR_ACCESS_DENIED,
 *         LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED (path too long), LNV_ERR_IO.
 * @ownership Borrows `path`; writes caller-owned `*info`.
 * @stability experimental
 */
LNV_API LnvResult lnv_fs_stat(const char *path, LnvFsFlags flags, LnvFileInfo *info);

/* ---- The contents of a folder -------------------------------------------------------- */

typedef struct LnvDir LnvDir;

typedef struct LnvDirEntry {
    const char *name;      /* without the folder; valid until the next call for this LnvDir; NULL at the end */
    size_t name_len;
    LnvFileType type;      /* a link is LNV_FILE_TYPE_LINK, whatever it leads to. 0 (rare, never on Windows): the system did not
                            * say, and may not be asked; lnv_dir_entry_info tells why */
} LnvDirEntry;

/**
 * Open a folder to list what is directly inside it. The memory does not depend on the size of the folder: one allocation,
 * about 64 KiB on Windows, less elsewhere.
 * Pass LNV_FS_FOLLOW_LINKS for a folder the user chose (it is often a link), and 0 for the folders found inside: then
 * links cannot lead in circles.
 * @thread any-thread (blocks); the LnvDir belongs to one thread at a time
 * @param allocator NULL = default allocator.
 * @return LNV_OK, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION (not a folder, or a link without LNV_FS_FOLLOW_LINKS),
 *         LNV_ERR_ACCESS_DENIED, LNV_ERR_BUSY (another program has the folder for itself; Windows), LNV_ERR_INVALID_ARGUMENT,
 *         LNV_ERR_LIMIT_EXCEEDED (path too long, too many open files), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO.
 * @ownership Caller owns *out_dir; release it with lnv_dir_close. `allocator` must outlive it.
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_dir_open(const LnvAllocator *allocator, const char *path, LnvFsFlags flags, LnvDir **out_dir);

/**
 * The next entry, in no particular order, without "." and "..". At the end returns LNV_OK with entry->name == NULL.
 * Entries that are created or deleted meanwhile may or may not appear.
 * @thread as the LnvDir (blocks)
 * @return LNV_OK, LNV_ERR_IO, LNV_ERR_ACCESS_DENIED, LNV_ERR_INVALID_ARGUMENT.
 * @ownership `entry->name` is borrowed from `dir`.
 * @stability experimental
 */
LNV_API LnvResult lnv_dir_next(LnvDir *dir, LnvDirEntry *entry);

/**
 * Size, time and the rest for the entry lnv_dir_next has just returned, without following links.
 * Windows: comes with the listing and costs nothing, but can be a little out of date for a file that is being written;
 * lnv_fs_stat is exact. Elsewhere: one system call.
 * @thread as the LnvDir (blocks)
 * @param info `size` must be set. On failure everything else is 0.
 * @return LNV_OK, LNV_ERR_NOT_FOUND (deleted meanwhile), LNV_ERR_PRECONDITION (no current entry),
 *         LNV_ERR_ACCESS_DENIED, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_IO.
 * @ownership Writes caller-owned `*info`.
 * @stability experimental
 */
LNV_API LnvResult lnv_dir_entry_info(LnvDir *dir, LnvFileInfo *info);

/** Entries left out so far because their names are not valid Unicode. @thread as the LnvDir @ownership Borrows `dir`. @return Count; 0 for NULL. @stability experimental */
LNV_API uint64_t lnv_dir_skipped(const LnvDir *dir);

/** Accepts NULL. @thread as the LnvDir @ownership Consumes `dir`. @return None. @stability experimental */
LNV_API void lnv_dir_close(LnvDir *dir);

/* ---- Making, renaming, deleting ------------------------------------------------------ */

/**
 * Create a folder. LNV_FS_PARENTS also makes those above that are missing; they stay if a later one cannot be made.
 * "a/b/../c" then makes "a/b" too, except on Windows, where "b/.." is taken out of the text first.
 * @thread any-thread (blocks)
 * @param flags LNV_FS_PARENTS, LNV_FS_PRIVATE.
 * @return LNV_OK, LNV_ERR_ALREADY_EXISTS (without LNV_FS_PARENTS; with it, if something that is not a folder is in the
 *         way), LNV_ERR_NOT_FOUND (the folder above is missing), LNV_ERR_ACCESS_DENIED, LNV_ERR_NO_SPACE,
 *         LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_IO.
 * @ownership Borrows `path`.
 * @stability experimental
 */
LNV_API LnvResult lnv_fs_make_dir(const char *path, LnvFsFlags flags);

/**
 * Rename or move a file, a folder with everything in it, or a link (not what it leads to). One step: nobody sees half of it.
 * Works within one volume. Between volumes it returns LNV_ERR_UNSUPPORTED and does nothing: copy, then delete.
 * Changing only upper and lower case works. Windows: a folder cannot be renamed while a file in it is open
 * (LNV_ERR_ACCESS_DENIED). If `to` is the name that it has already, written in another way, nothing changes: LNV_OK. If `from`
 * and `to` are two names of one file (hard links), it can return LNV_OK and leave both.
 * @thread any-thread (blocks)
 * @param flags LNV_FS_REPLACE: replace an existing file or link (the link itself, not what it leads to). A folder is never
 *              replaced, and never replaces anything; a link to a folder is a link.
 * @return LNV_OK, LNV_ERR_NOT_FOUND, LNV_ERR_ALREADY_EXISTS, LNV_ERR_UNSUPPORTED, LNV_ERR_BUSY (Windows: in use by
 *         another program; elsewhere: a volume is mounted there, or the path ends with "." or ".."), LNV_ERR_ACCESS_DENIED,
 *         LNV_ERR_NO_SPACE, LNV_ERR_INVALID_ARGUMENT (also: a folder into itself; Windows says LNV_ERR_ACCESS_DENIED if that
 *         is further down than directly in it), LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_IO.
 * @ownership Borrows both paths.
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_fs_rename(const char *from, const char *to, LnvFsFlags flags);

/**
 * Delete a file, a link (not what it leads to) or an empty folder, for good: it does not go to the trash.
 * @thread any-thread (blocks)
 * @return LNV_OK, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION (the folder is not empty), LNV_ERR_BUSY (Windows: in use by
 *         another program; elsewhere: a volume is mounted there), LNV_ERR_ACCESS_DENIED (Windows: also a read-only file),
 *         LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_IO.
 * @ownership Borrows `path`.
 * @stability experimental
 */
LNV_API LnvResult lnv_fs_remove(const char *path);

/** Called on the thread of the caller. `done` and `total` are what the function says; `total` is 0 if nobody knows. @return true to go on, false to cancel. */
typedef bool (*LnvFsProgressFn)(void *user, uint64_t done, uint64_t total);

typedef struct LnvFileCopyDesc {
    uint32_t size;               /* = sizeof(LnvFileCopyDesc) */
    LnvFsFlags flags;            /* LNV_FS_REPLACE; LNV_FS_FOLLOW_LINKS: copy what `from` leads to */
    LnvFsProgressFn progress;    /* optional; in bytes. At least once per 4 MiB that are copied, and once at the end, when `done` is
                                  * `total`: if the file system makes a clone, or passes over a large hole, that is one step */
    void *user;
} LnvFileCopyDesc;

/** @thread any-thread @ownership None. @return Defaults: no flags, no callback. */
LNV_INLINE LnvFileCopyDesc lnv_file_copy_desc_default(void)
{
    LnvFileCopyDesc desc;
    desc.size = (uint32_t)sizeof(desc);
    desc.flags = 0u;
    desc.progress = NULL;
    desc.user = NULL;
    return desc;
}

/**
 * Copy one file: the contents, the time of the last change and the permissions. Elsewhere than on Windows without those that the
 * umask of the process takes away; and unlike `cp`, the group and everybody get only what both had if the copy is in another
 * group than `from`, or, on Linux and Android, only what everybody in the access list of `from` may: the list is not copied.
 * Windows: also the attributes and the extra streams, such as the mark of a downloaded file; macOS: also the extended attributes,
 * but a copy of a locked file is not locked; as far as the file system of `to` has them. Lets the file system copy where it can.
 * The copy gets its name when it is complete, so there is never half a file, and nothing is left after a failure or a
 * cancellation. A file <name>.tmp.* can be left after a crash, and on Windows if another program, such as a virus scanner, keeps
 * the new file open for longer than about 80 ms. A copy that replaces a file is on the disk by then; others get there
 * when the system writes them, so after a power cut a new copy can be missing or empty: keep the original until you can check.
 * What is added to `from` after the start is not copied.
 * @thread any-thread (blocks)
 * @param to   The new file. If it is a link, LNV_FS_REPLACE replaces the link itself.
 * @param desc NULL = defaults.
 * @return LNV_OK, LNV_ERR_CANCELLED, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION (`from` is a folder or a device, or a link without
 *         LNV_FS_FOLLOW_LINKS; or with LNV_FS_REPLACE: both are the same file), LNV_ERR_ALREADY_EXISTS (with LNV_FS_REPLACE: a
 *         folder or a device has this name), LNV_ERR_NO_SPACE, LNV_ERR_ACCESS_DENIED (Windows: also if a read-only file would
 *         be replaced), LNV_ERR_BUSY (`from` got shorter meanwhile; Windows: also if another program does not let it be read,
 *         or the other file be replaced), LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_IO.
 * @ownership Borrows all arguments for the call.
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_fs_copy_file(const char *from, const char *to, const LnvFileCopyDesc *desc);

#define LNV_FS_MAX_TREE_DEPTH 128u

/**
 * Delete a folder with everything in it, for folders of the application: caches, temporary files. Nothing goes to the trash.
 * Never follows a link, not even one that takes the place of a folder meanwhile: links are deleted, and what they lead to stays.
 * Does not go into another volume that is mounted there either, nor if `path` is one itself (LNV_ERR_BUSY). On Linux and Android
 * another folder of the same volume that is mounted there (a bind mount) counts as one, unless neither the kernel (statx, 5.8) nor
 * /proc says where a mount begins; on macOS and iOS it is not told apart.
 * Also deletes read-only files. Elsewhere than on Windows the contents of a folder can only be deleted if this user may write to
 * that folder: its permissions are not changed.
 * Deletes as much as it can. What cannot be deleted stays, a folder that cannot be opened with everything in it, and so do the
 * folders above it; then the first error is returned, never LNV_OK. A folder that somebody moves elsewhere while it is being
 * emptied is emptied all the same: to move it out does not save what is in it. Windows: some file systems, and old versions of
 * the system, can only mark for deletion what a program has open. Then `path` keeps its name until that program closes it, although
 * this returns LNV_OK; and for what is open in it like that the error is LNV_ERR_ACCESS_DENIED.
 * Folders deeper than LNV_FS_MAX_TREE_DEPTH stay. For those: call this for a folder further down first, then again for `path`. If
 * the path of that one is too long, move it up with lnv_fs_rename() before.
 * @thread any-thread (blocks)
 * @param path     Refused, LNV_ERR_INVALID_ARGUMENT, before anything is looked at: "", a root ("/", "C:/", "//server/share"), and
 *                 every path that ends with "." or "..", such as "a/.."; what that would mean is not worked out.
 * @param progress Optional. After every deleted entry, `done` is how many there were; `total` is 0. To stop after the last one
 *                 is no cancellation: nothing is left.
 * @return LNV_OK (nothing is left), else LNV_ERR_CANCELLED, or else the first error: LNV_ERR_NOT_FOUND (there is no such
 *         folder), LNV_ERR_PRECONDITION (it is not a folder), LNV_ERR_ACCESS_DENIED, LNV_ERR_BUSY (Windows: another program has something
 *         open and does not let it be deleted; elsewhere: another volume is mounted on this folder or on one in it; all systems:
 *         others keep putting something into a folder, and after 64 times through it this gives up), LNV_ERR_INVALID_ARGUMENT,
 *         LNV_ERR_LIMIT_EXCEEDED (more than LNV_FS_MAX_TREE_DEPTH folders in one another, this one included),
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO.
 * @ownership Borrows all arguments for the call.
 * @stability experimental
 */
LNV_API LnvResult lnv_fs_remove_tree(const char *path, LnvFsProgressFn progress, void *user);

/* ---- Saving -------------------------------------------------------------------------- */

/**
 * Save a whole file. The data goes to a temporary file in the same folder, is flushed to the disk, and then takes the
 * place of `path` in one step: after a crash or a power cut there is either the old file or the new one.
 * Whoever reads `path` meanwhile never gets a part of it. On Windows, though, who opens it at that very moment can, very rarely, be
 * told that there is no such file or that access is denied; a moment later it is there.
 * The new file keeps the permissions of the one it replaces, on Linux and Android with its POSIX access list (not on macOS),
 * and its owner and group if this user may give files to them. What cannot be kept is left out, so that nobody else may do
 * more than before. Two cases where that is not certain: lists of NFSv4, of which only the permissions can be seen here, and
 * folders of macOS that give each new file a list. On Windows the new file gets the permissions of the folder.
 * @thread any-thread (blocks)
 * @param data  May be NULL if `size` is 0.
 * @param flags LNV_FS_REPLACE: replace an existing file. LNV_FS_FOLLOW_LINKS: if `path` is a link, save to the file it
 *              leads to and keep the link; without it the link itself is replaced. Pass both for documents of the user.
 *              LNV_FS_PRIVATE: for passwords, tokens and the like. Only for a new file, and not on Windows: what
 *              replaces a file gets permissions as above.
 * @return LNV_OK, LNV_ERR_ALREADY_EXISTS (also: a folder or a device has this name, or `path` leads to a link that cannot
 *         be followed), LNV_ERR_NOT_FOUND (the folder is missing), LNV_ERR_NO_SPACE, LNV_ERR_ACCESS_DENIED (Windows: also a
 *         read-only file), LNV_ERR_BUSY (Windows), LNV_ERR_UNSUPPORTED (Windows: a link on a network folder that does not
 *         say where links lead, such as a folder of WSL), LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_IO.
 *         On failure the old file is unchanged and nothing is left behind (after a crash a file <name>.tmp.* can be).
 * @ownership Borrows `path` and `data`.
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_fs_write_all(const char *path, const void *data, size_t size, LnvFsFlags flags);

/* ---- Where, and how much space ------------------------------------------------------- */

/**
 * Space on the volume of an existing file or folder. If the path is a link, on the volume of what it leads to.
 * @thread any-thread (blocks)
 * @param out_available Bytes this user can still write. macOS can free more than this when it is needed.
 * @param out_total     Optional. Both are 0 after a failure.
 * @return LNV_OK, LNV_ERR_NOT_FOUND, LNV_ERR_ACCESS_DENIED, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_IO.
 * @ownership Writes caller-owned outputs.
 * @stability experimental
 */
LNV_API LnvResult lnv_fs_disk_space(const char *path, uint64_t *out_available, uint64_t *out_total);

/**
 * The current folder, absolute, with '/'. To make a path from the command line absolute: this, then lnv_file_path_append,
 * then lnv_file_path_normalize.
 * @thread any-thread
 * @param out Is replaced; empty after a failure.
 * @return LNV_OK, LNV_ERR_NOT_FOUND (it was deleted), LNV_ERR_INVALID_DATA (its name is not valid Unicode),
 *         LNV_ERR_ACCESS_DENIED, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO.
 * @ownership Writes `out`.
 * @stability experimental
 */
LNV_API LnvResult lnv_fs_current_dir(LnvStrBuf *out);

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_FILES_H */
