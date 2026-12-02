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
} LnvFileSystem;

/** Native file system: `path` is a native UTF-8 path (absolute or relative to the CWD). */
LNV_API const LnvFileSystem *lnv_native_file_system(void);

/** File system rooted at a directory: paths are normalized relative paths inside the root. */
typedef struct LnvDirFileSystem {
    LnvFileSystem iface;
    char root_[LNV_PATH_MAX_BYTES];
    size_t root_len_;
} LnvDirFileSystem;

/** @param root Native directory path (UTF-8). Does not check that it exists. */
LNV_API LnvResult lnv_dir_file_system_init(LnvDirFileSystem *fs, const char *root);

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
