/*
 * Lunivect Core - file system abstraction and path safety.
 * SPDX-License-Identifier: MIT
 *
 * Paths are UTF-8 with '/' separators. Resource paths (res://) are relative paths that are
 * normalized and must never escape their root (docs/security/01-threat-model.md T3, T8).
 * LnvFileSystem opens files whose names are known: it has no list of what is in a folder, and no times. For files on the
 * disk use files.h (lnv_fs_stat, lnv_dir_open).
 * @stability stable
 */
#ifndef LUNIVECT_CORE_FS_H
#define LUNIVECT_CORE_FS_H

#include "lunivect/core/alloc.h"

LNV_EXTERN_C_BEGIN

#define LNV_PATH_MAX_BYTES 1024u
#define LNV_PATH_MAX_SEGMENTS 128u

/**
 * Normalize an untrusted relative path:
 *  - removes "." and empty segments, resolves ".." (escaping above the root is rejected);
 *  - rejects absolute paths, drive letters, backslashes, control characters, the characters
 *    : * ? " < > |, segments ending in '.' or ' ', Windows device names (CON, NUL, COM1, ...),
 *    invalid UTF-8, and inputs longer than LNV_PATH_MAX_BYTES or LNV_PATH_MAX_SEGMENTS.
 * The output is never longer than the input, never starts with '/', and contains no "..".
 * This is a check for names from outside; lnv_file_path_normalize (file_path.h) only gives any path one spelling.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (malformed), LNV_ERR_ACCESS_DENIED (escapes root),
 *         LNV_ERR_LIMIT_EXCEEDED (too long, or out_cap too small).
 * @thread any-thread
 * @ownership Borrows `path`; writes caller-owned `out` and `*out_len`.
 */
LNV_API LnvResult lnv_path_normalize(const char *path, size_t len, char *out, size_t out_cap, size_t *out_len);

/** Parse "res://<relative path>" into a normalized relative path (same rules as above). @thread any-thread @ownership Borrows `uri`; writes caller-owned `out` and `*out_len`. @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ACCESS_DENIED, or LNV_ERR_LIMIT_EXCEEDED. */
LNV_API LnvResult lnv_res_uri_to_path(const char *uri, size_t len, char *out, size_t out_cap, size_t *out_len);

/* ---- File system interface ---------------------------------------------------------- */
typedef struct LnvFile LnvFile;

typedef struct LnvFileSystem {
    uint32_t size; /* = sizeof(LnvFileSystem) (RFC-0021 §3.2) */
    LnvResult (*open_read)(void *user, const char *path, LnvFile **out_file);
    LnvResult (*read)(void *user, LnvFile *file, void *dst, size_t size, size_t *out_read);
    LnvResult (*file_size)(void *user, LnvFile *file, uint64_t *out_size);
    void (*close)(void *user, LnvFile *file);
    void *user;
    /* Optional, both NULL when unsupported. Map the whole open file read-only; the mapping
     * stays valid after close() until unmap(). An empty file yields *out_data == NULL. */
    LnvResult (*map)(void *user, LnvFile *file, const void **out_data, uint64_t *out_size);
    void (*unmap)(void *user, const void *data, uint64_t size);
    /* Optional, NULL when unsupported (forward-only stream). Seeks an open file handle to an
     * absolute byte offset in [0, file_size]. Returns LNV_ERR_INVALID_ARGUMENT if offset > size
     * without changing the current position. */
    LnvResult (*seek)(void *user, LnvFile *file, uint64_t offset);
} LnvFileSystem;

/** Frozen 1.0 minimum byte size of LnvFileSystem (RFC-0021 §3.3). Never update when appending 1.1+ fields. */
#if !defined(LNV_TEST_ALLOW_SIZE_1_0_OVERRIDE_) || !defined(LNV_FILE_SYSTEM_SIZE_1_0)
#  define LNV_FILE_SYSTEM_SIZE_1_0 ((uint32_t)LNV_SIZE_THROUGH(LnvFileSystem, seek))
#endif

LNV_INLINE LnvFileSystem lnv_file_system_init(void)
{
    LnvFileSystem fs;
    fs.size = (uint32_t)sizeof(LnvFileSystem);
    fs.open_read = NULL;
    fs.read = NULL;
    fs.file_size = NULL;
    fs.close = NULL;
    fs.user = NULL;
    fs.map = NULL;
    fs.unmap = NULL;
    fs.seek = NULL;
    return fs;
}

/** Native file system: `path` is a native UTF-8 path (absolute or relative to the CWD). Supports map and seek. @thread any-thread @ownership Returned pointer has static storage duration. @return Non-NULL borrowed file system pointer. */
LNV_API const LnvFileSystem *lnv_native_file_system(void);

/**
 * Create a directory-rooted file system (opaque allocation so `LnvFileSystem` can grow at the tail
 * in 1.x; RFC-0021 §4.2 class ①). Paths are normalized relative paths inside `root`.
 * Names are case-sensitive on every platform: on Windows a request whose spelling differs from
 * the name on disk (case, 8.3 short name, or a link whose resolved path differs from the requested
 * relative path) fails with LNV_ERR_NOT_FOUND, as it would on Linux and Android. Supports map and
 * seek.
 *
 * Symlink / reparse-point rules differ intentionally across platforms (KI-008):
 *  - POSIX (Linux, macOS, Android): every symlink *below* `root` is rejected with LNV_ERR_NOT_FOUND,
 *    even when its target stays inside `root` (enforced via Linux `openat2(RESOLVE_BENEATH |
 *    RESOLVE_NO_SYMLINKS)` or component-wise `openat(..., O_NOFOLLOW)`, plus macOS `F_GETPATH`).
 *    `root` itself may traverse symlinks (e.g. macOS `/tmp` -> `/private/tmp`).
 *  - Windows: verified after open via `GetFinalPathNameByHandleW`; reparse points / links inside
 *    `root` whose resolved final path remains inside `root` and matches the requested relative path
 *    (including non-redirecting reparse points such as OneDrive placeholder files) are permitted,
 *    while links that redirect to another name or outside `root` fail with LNV_ERR_NOT_FOUND.
 * Portable resource trees must not rely on symlinks inside `root`.
 *
 * Only regular files can be opened: a directory, FIFO, socket or device below `root` gives LNV_ERR_NOT_FOUND, without waiting.
 * Linux: for a file on which another process has a lease, `open_read` waits until that is given back, at most a minute.
 *
 * @param allocator Allocator used for the file system object (NULL = default allocator).
 * @param root Native directory path (UTF-8). Does not check that it exists.
 * @param out_fs Receives the created `LnvFileSystem *` on success; set to NULL on failure.
 * @thread any-thread (returned file system is safe for concurrent `open_read`/`read`/`file_size`/`close`)
 * @ownership Caller owns `*out_fs`; release with `lnv_dir_file_system_destroy`. `allocator` must outlive it.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_OUT_OF_MEMORY.
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_dir_file_system_create(const LnvAllocator *allocator, const char *root,
                                                            LnvFileSystem **out_fs);

/**
 * Destroy a file system created by `lnv_dir_file_system_create`. Accepts NULL.
 * Close all `LnvFile` handles and `LnvFileView` mappings opened from `fs` first.
 * @thread owner-thread (exclusive; no concurrent calls in flight)
 * @ownership Consumes `fs`.
 * @return None.
 */
LNV_API void lnv_dir_file_system_destroy(LnvFileSystem *fs);

/* ---- Whole-file views ------------------------------------------------------------------- */
#define LNV_FS_VIEW_MAP 0x1u   /* map the file if the file system supports it, else copy */

typedef struct LnvFileView {
    const void *data;               /* never NULL on success; NUL-terminated only for copies */
    size_t size;
    const LnvFileSystem *fs_;
    const LnvAllocator *allocator_;
    bool mapped_;
} LnvFileView;

/**
 * Open a read-only view of a whole file: a memory mapping with LNV_FS_VIEW_MAP where supported,
 * otherwise a heap copy from `allocator` (NULL = default).
 * Mapping caveat: if another process truncates a mapped file, touching the view faults (SIGBUS,
 * EXCEPTION_IN_PAGE_ERROR). Map only files the application controls, such as installed resources;
 * read user documents and shared locations without LNV_FS_VIEW_MAP.
 * @param max_size Files larger than this fail with LNV_ERR_LIMIT_EXCEEDED.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_ACCESS_DENIED,
 *         LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO.
 * @ownership Release with lnv_fs_view_close; `fs` must outlive the view.
 * @thread any-thread (if `fs` is thread-safe; returned view is single-threaded)
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_fs_view_open(const LnvFileSystem *fs, const char *path, uint32_t flags,
                                                  const LnvAllocator *allocator, size_t max_size, LnvFileView *out_view);
/** Release a view; resets it to empty. Accepts a zeroed view. @thread owner-thread @ownership Releases storage or mapping owned by `view`. @return None. */
LNV_API void lnv_fs_view_close(LnvFileView *view);

/**
 * Read a whole file. The buffer is allocated from `allocator` with one extra NUL byte
 * (not counted in *out_size); free it with lnv_free(allocator, data, size + 1, 1).
 * A file of this computer, by its path: `lnv_fs_read_all(lnv_native_file_system(), path, ...)`. NULL is not taken for it, so
 * that a program that forgets the folder that it has to stay in does not read from everywhere. lnv_fs_write_all takes a path.
 * @param max_size Files larger than this fail with LNV_ERR_LIMIT_EXCEEDED.
 * @thread any-thread (if `fs` and `allocator` are thread-safe)
 * @ownership Caller owns `*out_data`; free with `lnv_free(allocator, data, size + 1, 1)`.
 * @return LNV_OK, LNV_ERR_NOT_FOUND, LNV_ERR_ACCESS_DENIED, LNV_ERR_IO, LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_INVALID_ARGUMENT.
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_fs_read_all(const LnvFileSystem *fs, const char *path, const LnvAllocator *allocator,
                                                 size_t max_size, void **out_data, size_t *out_size);

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_FS_H */
