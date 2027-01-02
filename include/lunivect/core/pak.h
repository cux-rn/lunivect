/*
 * Lunivect Core - .lnvpak v1 read-only asset archive and builder (RFC-0020 §7, specs/lnvpak-format.md).
 * SPDX-License-Identifier: MIT
 *
 * All multi-byte integers are Little-Endian and decoded field-by-field with overflow checks.
 * Entry CRC32C is strictly for corruption detection, NOT a security boundary.
 * @stability stable
 */
#ifndef LUNIVECT_CORE_PAK_H
#define LUNIVECT_CORE_PAK_H

#include "lunivect/core/alloc.h"
#include "lunivect/core/base.h"
#include "lunivect/core/context.h"
#include "lunivect/core/fs.h"

LNV_EXTERN_C_BEGIN

/* ---- Hard untrusted input limits (specs/lnvpak-format.md §2) ---------------------------- */
#define LNV_PAK_MAX_FILE_BYTES      UINT64_C(4294967296) /* 4 GiB */
#define LNV_PAK_MAX_MEMORY_BYTES    UINT64_C(1073741824) /* 1 GiB */
#define LNV_PAK_MAX_ENTRIES         65536u
#define LNV_PAK_MAX_ENTRY_BYTES     UINT64_C(1073741824) /* 1 GiB */
#define LNV_PAK_MAX_TOC_BYTES       UINT64_C(67108864)   /* 64 MiB */
#define LNV_PAK_MAX_PATH_POOL_BYTES UINT64_C(33554432)   /* 32 MiB */
#define LNV_PAK_MAX_PATH_LEN        512u

/* ---- Open flags ------------------------------------------------------------------------- */
/** Skip per-entry data CRC32C checks on read/map (trusted local packs only; header & TOC CRC always verified). */
#define LNV_PAK_SKIP_ENTRY_CRC (1u << 0)

/* ---- Advisory asset_kind hints (specs/lnvpak-format.md §4) ------------------------------ */
#define LNV_PAK_ASSET_RAW        0u
#define LNV_PAK_ASSET_IMAGE      1u
#define LNV_PAK_ASSET_AUDIO      2u
#define LNV_PAK_ASSET_LAYOUT_BIN 3u
#define LNV_PAK_ASSET_FONT       4u
#define LNV_PAK_ASSET_DATA       5u

/* ---- System objects --------------------------------------------------------------------- */
typedef struct LnvPak        LnvPak;
typedef struct LnvPakBuilder LnvPakBuilder;

typedef struct LnvPakOpenDesc {
    uint32_t size;        /* = sizeof(LnvPakOpenDesc) */
    uint32_t flags;       /* 0 or LNV_PAK_SKIP_ENTRY_CRC */
    bool     copy_memory; /* lnv_pak_open_memory only: true = copy caller bytes */
} LnvPakOpenDesc;

LNV_INLINE LnvPakOpenDesc lnv_pak_open_desc_default(void)
{
    LnvPakOpenDesc d;
    d.size = (uint32_t)sizeof(LnvPakOpenDesc);
    d.flags = 0u;
    d.copy_memory = false;
    return d;
}

/** Frozen 1.0 minimum byte size of LnvPakOpenDesc (RFC-0021 §3.3). Never update when appending 1.1+ fields. */
#define LNV_PAK_OPEN_DESC_SIZE_1_0 ((uint32_t)LNV_SIZE_THROUGH(LnvPakOpenDesc, copy_memory))

typedef struct LnvPakEntryInfo {
    const char *path;          /* canonical UTF-8 (case-sensitive), valid until lnv_pak_destroy */
    uint32_t    path_len;
    uint64_t    unpacked_size;
    uint32_t    crc32c;
    uint8_t     compression;   /* 0 = NONE in v1 */
    uint8_t     asset_kind;    /* LNV_PAK_ASSET_* (unknown values normalized to LNV_PAK_ASSET_RAW) */
} LnvPakEntryInfo;

/* ---- Reader API ------------------------------------------------------------------------- */

/**
 * Open and validate a .lnvpak v1 archive from `fs` (NULL uses `lnv_native_file_system()`).
 * Verifies header CRC32C, TOC CRC32C, canonical UTF-8 paths, strict sort order, and non-overlapping
 * entry payloads at open time. Uses `fs->map` for zero-copy access when supported and within
 * `LNV_PAK_MAX_MEMORY_BYTES`, otherwise streams via `fs->seek` + `fs->read` (supporting up to 4 GiB).
 *
 * @thread any-thread (returned LnvPak is concurrent-read-safe until lnv_pak_destroy)
 * @ownership Caller owns `*out_pak`; release with lnv_pak_destroy. `ctx` and `fs` (if non-NULL) must outlive the pak.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_ACCESS_DENIED,
 *         LNV_ERR_INVALID_DATA, LNV_ERR_UNSUPPORTED, LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO.
 * @stability stable
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_pak_open_fs(LnvContext *ctx, const LnvFileSystem *fs, const char *path,
                                                 const LnvPakOpenDesc *desc, LnvPak **out_pak);

/**
 * Open and validate a .lnvpak v1 archive from an in-memory buffer.
 * When `desc == NULL` or `!desc->copy_memory`, borrows `data` until `lnv_pak_destroy`.
 *
 * @thread any-thread (returned LnvPak is concurrent-read-safe until lnv_pak_destroy)
 * @ownership Caller owns `*out_pak`; release with lnv_pak_destroy. `ctx` (and borrowed `data`) must outlive the pak.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, LNV_ERR_UNSUPPORTED,
 *         LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY.
 * @stability stable
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_pak_open_memory(LnvContext *ctx, const void *data, size_t size,
                                                     const LnvPakOpenDesc *desc, LnvPak **out_pak);

/**
 * Destroy an opened .lnvpak archive and release all mappings/memory. Accepts NULL.
 * All LnvFile handles and mapped views obtained via `lnv_pak_as_file_system` must be closed/unmapped first.
 *
 * @thread owner-thread (exclusive; no concurrent reads in flight)
 * @ownership Consumes `pak`.
 * @return None.
 * @stability stable
 */
LNV_API void lnv_pak_destroy(LnvPak *pak);

/**
 * Return the number of entries in an opened archive (0 if `pak == NULL`).
 *
 * @thread any-thread
 * @ownership Borrows `pak`.
 * @return Entry count.
 * @stability stable
 */
LNV_API uint32_t lnv_pak_entry_count(const LnvPak *pak);

/**
 * Query metadata for entry `index` (`0 <= index < lnv_pak_entry_count(pak)`).
 *
 * @thread any-thread
 * @ownership Borrows `pak`; `out_info->path` remains valid until lnv_pak_destroy(pak).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT.
 * @stability stable
 */
LNV_API LnvResult lnv_pak_entry_info(const LnvPak *pak, uint32_t index, LnvPakEntryInfo *out_info);

/**
 * Look up an entry by exact case-sensitive canonical UTF-8 path in O(log N) with zero heap allocation.
 *
 * @thread any-thread
 * @ownership Borrows `pak` and `canonical_path`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND.
 * @stability stable
 */
LNV_API LnvResult lnv_pak_find(const LnvPak *pak, const char *canonical_path, uint32_t *out_index);

/**
 * Read the full payload of entry `index` into `out_buf` and verify its CRC32C immediately
 * (unless opened with LNV_PAK_SKIP_ENTRY_CRC).
 *
 * @thread any-thread
 * @ownership Borrows `pak` and writes into caller-owned `out_buf`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_INVALID_DATA (CRC mismatch), LNV_ERR_IO.
 * @stability stable
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_pak_read_entry(const LnvPak *pak, uint32_t index, void *out_buf, size_t buf_size,
                                                    size_t *out_bytes_read);

/**
 * Return a borrowed read-only LnvFileSystem view over `pak`.
 * Supports `open_read` (no pre-read), `read` (incremental streaming CRC32C verified at EOF), `file_size`,
 * `close`, `seek` (stops CRC verification and marks `crc_verified = false`), and `map`/`unmap`
 * (zero-copy slice when underlying archive is mapped or in memory, verifying full entry CRC unless
 * LNV_PAK_SKIP_ENTRY_CRC was set; both `map` and `unmap` are NULL when archive is streaming-only).
 *
 * @thread any-thread
 * @ownership Returned pointer is borrowed from `pak` and valid until lnv_pak_destroy(pak).
 * @return Borrowed LnvFileSystem pointer, or NULL if `pak == NULL`.
 * @stability stable
 */
LNV_API const LnvFileSystem *lnv_pak_as_file_system(const LnvPak *pak);

/**
 * Query whether a file handle opened from `lnv_pak_as_file_system(pak)` has completed a full
 * sequential CRC32C check (`true` only after reaching EOF sequentially without calling `seek` and
 * matching `data_crc32c`; `false` while mid-stream, after any `seek`, with LNV_PAK_SKIP_ENTRY_CRC,
 * or if `file == NULL`).
 *
 * @thread single-threaded per LnvFile handle
 * @ownership Borrows `file`.
 * @return true iff full sequential CRC32C verification succeeded.
 * @stability stable
 */
LNV_API bool lnv_pak_file_crc_verified(const LnvFile *file);

/* ---- Builder API ------------------------------------------------------------------------ */

/**
 * Create a mutable .lnvpak v1 archive builder.
 *
 * @thread any-thread (single-threaded per builder instance)
 * @ownership Caller owns `*out_builder`; release with lnv_pak_builder_destroy. `ctx` must outlive builder.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY.
 * @stability stable
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_pak_builder_create(LnvContext *ctx, LnvPakBuilder **out_builder);

/**
 * Destroy a .lnvpak builder and free all staged entries. Accepts NULL.
 *
 * @thread single-threaded per builder instance
 * @ownership Consumes `builder`.
 * @return None.
 * @stability stable
 */
LNV_API void lnv_pak_builder_destroy(LnvPakBuilder *builder);

/**
 * Stage an entry in the builder. Rejects non-canonical paths, duplicates, and paths that collide
 * under ASCII case-folding with LNV_ERR_INVALID_ARGUMENT.
 *
 * @thread single-threaded per builder instance
 * @ownership Copies `canonical_path` and `data` into the builder.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY.
 * @stability stable
 */
LNV_API LnvResult lnv_pak_builder_add_bytes(LnvPakBuilder *builder, const char *canonical_path,
                                            uint8_t asset_kind, const void *data, size_t size);

/**
 * Serialize the staged entries directly to a native UTF-8 OS file path (does not use LnvFileSystem).
 * Written next to it and moved there when it is complete, as by lnv_fs_write_all: after a failure an archive that was there
 * before is as it was. Through a link, what it leads to is replaced.
 *
 * @thread single-threaded per builder instance
 * @ownership Borrows `builder` and `native_path`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND (the folder), LNV_ERR_ACCESS_DENIED (also: a folder or a device
 *         has this name; Windows: another program does not let the old file be replaced), LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO.
 * @stability stable
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_pak_builder_write_file(LnvPakBuilder *builder, const char *native_path);

/**
 * Serialize the staged entries into a newly allocated memory buffer from `allocator`
 * (NULL uses `lnv_default_allocator()`).
 *
 * @thread single-threaded per builder instance
 * @ownership Caller owns `*out_data` and must free it with `lnv_free(allocator, *out_data, *out_size, 1u)`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY.
 * @stability stable
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_pak_builder_write_memory(LnvPakBuilder *builder, const LnvAllocator *allocator,
                                                              uint8_t **out_data, size_t *out_size);

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_PAK_H */
