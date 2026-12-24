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

LNV_EXTERN_C_BEGIN

#define LNV_FS_MAX_PATH_BYTES 4096u

/** What a function may do; each function says which ones it takes, and refuses the others. */
typedef uint32_t LnvFsFlags;
#define LNV_FS_FOLLOW_LINKS 0x1u   /* if the path itself is a link, use what it leads to */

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
LNV_API LnvResult lnv_dir_open(const LnvAllocator *allocator, const char *path, LnvFsFlags flags, LnvDir **out_dir);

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

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_FILES_H */
