/*
 * Lunivect Core - file system abstraction and path safety.
 * SPDX-License-Identifier: MIT
 *
 * Paths are UTF-8 with '/' separators. Resource paths (res://) are relative paths that are
 * normalized and must never escape their root (docs/security/01-threat-model.md T3, T8).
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
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (malformed), LNV_ERR_ACCESS_DENIED (escapes root),
 *         LNV_ERR_LIMIT_EXCEEDED (too long, or out_cap too small).
 */
LNV_API LnvResult lnv_path_normalize(const char *path, size_t len, char *out, size_t out_cap, size_t *out_len);

/** Parse "res://<relative path>" into a normalized relative path (same rules as above). */
LNV_API LnvResult lnv_res_uri_to_path(const char *uri, size_t len, char *out, size_t out_cap, size_t *out_len);

/* ---- File system interface ---------------------------------------------------------- */
typedef struct LnvFile LnvFile;

typedef struct LnvFileSystem {
    LnvResult (*open_read)(void *user, const char *path, LnvFile **out_file);
    LnvResult (*read)(void *user, LnvFile *file, void *dst, size_t size, size_t *out_read);
    LnvResult (*size)(void *user, LnvFile *file, uint64_t *out_size);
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

/** Native file system: `path` is a native UTF-8 path (absolute or relative to the CWD). Supports map and seek. */
LNV_API const LnvFileSystem *lnv_native_file_system(void);

/**
 * File system rooted at a directory: paths are normalized relative paths inside the root.
 * Names are case-sensitive on every platform: on Windows a request whose spelling differs from
 * the name on disk (case, 8.3 short name, or a path through a link inside the root) fails with
 * LNV_ERR_NOT_FOUND, as it would on Linux and Android. Supports map and seek.
 */
typedef struct LnvDirFileSystem {
    LnvFileSystem iface;
    char root_[LNV_PATH_MAX_BYTES];
    size_t root_len_;
} LnvDirFileSystem;

/** @param root Native directory path (UTF-8). Does not check that it exists. */
LNV_API LnvResult lnv_dir_file_system_init(LnvDirFileSystem *fs, const char *root);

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
 */
LNV_API LnvResult lnv_fs_view_open(const LnvFileSystem *fs, const char *path, uint32_t flags,
                                   const LnvAllocator *allocator, size_t max_size, LnvFileView *out_view);
/** Release a view; resets it to empty. Accepts a zeroed view. */
LNV_API void lnv_fs_view_close(LnvFileView *view);

/**
 * Read a whole file. The buffer is allocated from `allocator` with one extra NUL byte
 * (not counted in *out_size); free it with lnv_free(allocator, data, size + 1, 1).
 * @param max_size Files larger than this fail with LNV_ERR_LIMIT_EXCEEDED.
 * @return LNV_OK, LNV_ERR_NOT_FOUND, LNV_ERR_ACCESS_DENIED, LNV_ERR_IO, LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_INVALID_ARGUMENT.
 */
LNV_API LnvResult lnv_fs_read_all(const LnvFileSystem *fs, const char *path, const LnvAllocator *allocator,
                                  size_t max_size, void **out_data, size_t *out_size);

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_FS_H */
