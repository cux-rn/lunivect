/*
 * Lunivect Core - three-layer versioned atomic settings store (RFC-0028 §7).
 * SPDX-License-Identifier: MIT
 *
 * Manages WORKSPACE > USER > DEFAULT configuration layers with future format
 * version read-only protection, unknown-key preservation, double round-trip
 * formatting, dirty-set merge on save, symlink-preserving atomic file writes,
 * and re-entrancy-safe change listeners.
 * @stability experimental
 */
#ifndef LUNIVECT_CORE_SETTINGS_H
#define LUNIVECT_CORE_SETTINGS_H

#include "lunivect/core/context.h"
#include "lunivect/core/text.h"

#include <string.h>

LNV_EXTERN_C_BEGIN

typedef struct LnvSettings LnvSettings;

typedef uint32_t LnvSettingsLayer;
#define LNV_SETTINGS_LAYER_DEFAULT   0u
#define LNV_SETTINGS_LAYER_USER      1u
#define LNV_SETTINGS_LAYER_WORKSPACE 2u

typedef uint32_t LnvSettingType;
#define LNV_SETTING_NONE         0u
#define LNV_SETTING_BOOL         1u
#define LNV_SETTING_INT64        2u
#define LNV_SETTING_DOUBLE       3u
#define LNV_SETTING_STRING       4u
#define LNV_SETTING_STRING_ARRAY 5u

#define LNV_SETTINGS_MAX_JSON_BYTES   (1024u * 1024u)
#define LNV_SETTINGS_MAX_KEYS         2048u
#define LNV_SETTINGS_MAX_KEY_BYTES    128u
#define LNV_SETTINGS_MAX_STRING_BYTES (16u * 1024u)
#define LNV_SETTINGS_MAX_ARRAY_ITEMS  256u
#define LNV_SETTINGS_MAX_LISTENERS    64u

typedef uint64_t LnvSettingsListenerId;

typedef struct LnvSettingsLoadReport {
    uint32_t size;                    /* = sizeof(LnvSettingsLoadReport) */
    uint32_t loaded_format_version;
    uint32_t loaded_schema_version;
    bool file_missing;                /* true when target path did not exist (normal first run) */
    bool newer_version;               /* true when format version > 1 (file untouched, layer read-only) */
    bool read_only;                   /* true when layer cannot be saved until explicitly cleared */
    bool corrupt;                     /* true when syntax/limits/duplicate-key check failed */
    bool fell_back_to_defaults;       /* true when the layer was cleared because the load failed */
    char backup_path[512];            /* preserved .corrupt.* path when corrupt == true and writable */
    char diagnostic[256];             /* short UTF-8 error summary */
    uint32_t skipped_keys;            /* reserved for Decision E single-key tolerance */
} LnvSettingsLoadReport;

typedef LnvResult (*LnvSettingsMigrateFn)(uint32_t from_schema_version, LnvSettingsLayer layer,
                                          LnvSettings *settings, void *user);
typedef void (*LnvSettingsListenerFn)(LnvSettings *settings, const char *key,
                                      LnvSettingsLayer effective_layer, void *user);

typedef struct LnvSettingsDesc {
    uint32_t size;                    /* = sizeof(LnvSettingsDesc) */
    uint32_t schema_version;          /* application schema version (>= 1; default 1) */
    LnvSettingsMigrateFn migrate;     /* optional migration callback */
    void *migrate_user;
} LnvSettingsDesc;

/**
 * Returns default settings descriptor (schema_version = 1, no migration callback).
 * @thread any-thread
 * @ownership None.
 * @return Initialized LnvSettingsDesc value.
 */
LNV_INLINE LnvSettingsDesc lnv_settings_desc_default(void)
{
    LnvSettingsDesc d;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.schema_version = 1u;
    return d;
}

/**
 * Returns a zeroed LnvSettingsLoadReport with size initialized.
 * @thread any-thread
 * @ownership None.
 * @return Initialized LnvSettingsLoadReport value.
 */
LNV_INLINE LnvSettingsLoadReport lnv_settings_load_report_default(void)
{
    LnvSettingsLoadReport r;
    memset(&r, 0, sizeof(r));
    r.size = (uint32_t)sizeof(r);
    return r;
}

/**
 * Creates a three-layer settings store bound to `ctx`.
 * @thread owner-thread
 * @ownership Caller owns `*out_settings` and must destroy it with `lnv_settings_destroy`.
 * @return LNV_OK on success, LNV_ERR_INVALID_ARGUMENT or LNV_ERR_OUT_OF_MEMORY on failure.
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_settings_create(LnvContext *ctx, const LnvSettingsDesc *desc,
                                                     LnvSettings **out_settings);

/**
 * Destroys `settings` and releases all allocations (NULL-safe).
 * @thread owner-thread
 * @ownership Consumes `settings`.
 * @return None.
 */
LNV_API void lnv_settings_destroy(LnvSettings *settings);

/**
 * Sets a boolean value in `layer` and marks `key` dirty for multi-instance merge.
 * @thread owner-thread
 * @ownership Copies `key`.
 * @return LNV_OK, or LNV_ERR_INVALID_ARGUMENT / LNV_ERR_LIMIT_EXCEEDED / LNV_ERR_OUT_OF_MEMORY.
 */
LNV_API LnvResult lnv_settings_set_bool(LnvSettings *s, LnvSettingsLayer layer, const char *key, bool v);

/**
 * Sets a 64-bit signed integer value in `layer` and marks `key` dirty.
 * @thread owner-thread
 * @ownership Copies `key`.
 * @return LNV_OK, or LNV_ERR_INVALID_ARGUMENT / LNV_ERR_LIMIT_EXCEEDED / LNV_ERR_OUT_OF_MEMORY.
 */
LNV_API LnvResult lnv_settings_set_i64(LnvSettings *s, LnvSettingsLayer layer, const char *key, int64_t v);

/**
 * Sets a finite double value in `layer` (rejects NaN/Inf) and marks `key` dirty.
 * @thread owner-thread
 * @ownership Copies `key`.
 * @return LNV_OK, or LNV_ERR_INVALID_ARGUMENT / LNV_ERR_LIMIT_EXCEEDED / LNV_ERR_OUT_OF_MEMORY.
 */
LNV_API LnvResult lnv_settings_set_f64(LnvSettings *s, LnvSettingsLayer layer, const char *key, double v);

/**
 * Sets a UTF-8 string value (<= LNV_SETTINGS_MAX_STRING_BYTES) in `layer` and marks `key` dirty.
 * @thread owner-thread
 * @ownership Copies `key` and `utf8`.
 * @return LNV_OK, or LNV_ERR_INVALID_ARGUMENT / LNV_ERR_LIMIT_EXCEEDED / LNV_ERR_OUT_OF_MEMORY.
 */
LNV_API LnvResult lnv_settings_set_string(LnvSettings *s, LnvSettingsLayer layer, const char *key,
                                          const char *utf8);

/**
 * Sets a UTF-8 string array value (<= LNV_SETTINGS_MAX_ARRAY_ITEMS) in `layer` and marks `key` dirty.
 * @thread owner-thread
 * @ownership Copies `key` and all item strings.
 * @return LNV_OK, or LNV_ERR_INVALID_ARGUMENT / LNV_ERR_LIMIT_EXCEEDED / LNV_ERR_OUT_OF_MEMORY.
 */
LNV_API LnvResult lnv_settings_set_string_array(LnvSettings *s, LnvSettingsLayer layer, const char *key,
                                                const char *const *items, uint32_t count);

/**
 * Removes `key` from `layer`, recording an unset tombstone for merge and revealing lower layers.
 * @thread owner-thread
 * @ownership Copies `key` if a tombstone is recorded.
 * @return LNV_OK, or LNV_ERR_INVALID_ARGUMENT / LNV_ERR_LIMIT_EXCEEDED / LNV_ERR_OUT_OF_MEMORY.
 */
LNV_API LnvResult lnv_settings_unset(LnvSettings *s, LnvSettingsLayer layer, const char *key);

/**
 * Clears all keys, recorded changes, and any in-memory read-only lock on `layer`; the bound path stays.
 * The next save to the bound path replaces the whole file (see `lnv_settings_save_file`).
 * A file with a newer format version still cannot be overwritten.
 * @thread owner-thread
 * @ownership None.
 * @return LNV_OK, LNV_ERR_WRONG_THREAD, or LNV_ERR_INVALID_ARGUMENT on invalid `s`/`layer`.
 */
LNV_API LnvResult lnv_settings_clear_layer(LnvSettings *s, LnvSettingsLayer layer);

/**
 * Queries the effective value type for `key` (WORKSPACE -> USER -> DEFAULT).
 * @thread owner-thread
 * @ownership None.
 * @return Effective LnvSettingType (LNV_SETTING_NONE if absent); writes `*out_origin` when non-NULL and found.
 */
LNV_API LnvSettingType lnv_settings_get_type(const LnvSettings *s, const char *key,
                                             LnvSettingsLayer *out_origin);

/**
 * Reads the effective boolean value for `key`.
 * @thread owner-thread
 * @ownership None.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, or LNV_ERR_INVALID_DATA on type mismatch.
 */
LNV_API LnvResult lnv_settings_get_bool(const LnvSettings *s, const char *key, bool *out_v);

/**
 * Reads the effective int64 value for `key`.
 * @thread owner-thread
 * @ownership None.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, or LNV_ERR_INVALID_DATA on type mismatch.
 */
LNV_API LnvResult lnv_settings_get_i64(const LnvSettings *s, const char *key, int64_t *out_v);

/**
 * Reads the effective double value for `key` (transparently widens INT64 values to double).
 * @thread owner-thread
 * @ownership None.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, or LNV_ERR_INVALID_DATA on type mismatch.
 */
LNV_API LnvResult lnv_settings_get_f64(const LnvSettings *s, const char *key, double *out_v);

/**
 * Reads the effective UTF-8 string for `key` using truncated-copy semantics.
 * Always writes `*out_len` (excluding NUL) when non-NULL and key exists with string type.
 * @thread owner-thread
 * @ownership Writes into caller-owned `out_buf`.
 * @return LNV_OK, LNV_ERR_LIMIT_EXCEEDED if buffer is too small, LNV_ERR_NOT_FOUND, LNV_ERR_INVALID_DATA, or LNV_ERR_INVALID_ARGUMENT.
 */
LNV_API LnvResult lnv_settings_get_string(const LnvSettings *s, const char *key,
                                          char *out_buf, size_t cap, size_t *out_len);

/**
 * Queries the element count of an effective string-array setting.
 * @thread owner-thread
 * @ownership None.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, or LNV_ERR_INVALID_DATA on type mismatch.
 */
LNV_API LnvResult lnv_settings_get_string_array_count(const LnvSettings *s, const char *key,
                                                      uint32_t *out_count);

/**
 * Reads element `index` of an effective string-array setting using truncated-copy semantics.
 * @thread owner-thread
 * @ownership Writes into caller-owned `out_buf`.
 * @return LNV_OK, LNV_ERR_LIMIT_EXCEEDED if buffer is too small, LNV_ERR_NOT_FOUND, LNV_ERR_INVALID_DATA, or LNV_ERR_INVALID_ARGUMENT.
 */
LNV_API LnvResult lnv_settings_get_string_array_item(const LnvSettings *s, const char *key,
                                                     uint32_t index, char *out_buf, size_t cap,
                                                     size_t *out_len);

/**
 * Loads a versioned JSON document into `layer` (USER or WORKSPACE only).
 * Skips an optional leading UTF-8 BOM. A document that cannot be read (format version > 1, corrupt
 * JSON, limits, duplicate keys, or out of memory) changes nothing in the layer.
 * On success the next save to the bound path replaces the whole file. If the `migrate` callback
 * fails, its result is returned: the document is loaded, but the layer is read-only.
 * The bound path stays in every case.
 * @thread owner-thread
 * @ownership Borrows `json` and optional `out_report` (honors `out_report->size`).
 * @return LNV_OK, LNV_ERR_UNSUPPORTED, LNV_ERR_INVALID_DATA, LNV_ERR_WRONG_THREAD, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, or the result of a failed `migrate` callback.
 */
LNV_API LnvResult lnv_settings_load_json(LnvSettings *s, LnvSettingsLayer layer,
                                         const char *json, size_t len,
                                         LnvSettingsLoadReport *out_report);

/**
 * Serializes `layer` (USER or WORKSPACE only) as versioned JSON into `out_json`,
 * preserving unknown keys, `max(loaded_schema_version, app_schema_version)`, and decimal points on doubles.
 * Rejects serialized output exceeding `LNV_SETTINGS_MAX_JSON_BYTES` with LNV_ERR_LIMIT_EXCEEDED.
 * @thread owner-thread
 * @ownership Appends to caller-owned `out_json`.
 * @return LNV_OK, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_WRONG_THREAD, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_OUT_OF_MEMORY.
 */
LNV_API LnvResult lnv_settings_save_json(const LnvSettings *s, LnvSettingsLayer layer,
                                         LnvStrBuf *out_json);

/**
 * Loads a versioned JSON settings file into `layer` (USER or WORKSPACE only) and binds the layer to
 * `path_utf8`. Afterwards the layer holds what the file holds:
 * - Missing file: LNV_OK, `file_missing = true`, the layer is empty.
 * - Format version > 1: LNV_ERR_UNSUPPORTED, the layer is empty and read-only, the file is not touched.
 * - Corrupt file: LNV_ERR_INVALID_DATA, the layer is empty. The file is renamed to
 *   `<real_path>.corrupt.<epoch_sec>` if possible, with `.2`, `.3`... behind that if the name is
 *   taken; behind a symbolic link it is not touched and the layer is read-only.
 * - File not read (I/O error or out of memory): the layer stays as it was if it is already bound to
 *   the same path (a failed reload), otherwise it is emptied and bound to the new path, so one
 *   project's settings never reach another project's file.
 * - `migrate` callback failed: its result is returned, the values are loaded, the layer is read-only.
 * @thread owner-thread
 * @ownership Borrows `path_utf8` and optional `out_report` (honors `out_report->size`).
 * @return LNV_OK, LNV_ERR_UNSUPPORTED, LNV_ERR_INVALID_DATA, LNV_ERR_IO, LNV_ERR_WRONG_THREAD, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, or the result of a failed `migrate` callback.
 */
LNV_API LnvResult lnv_settings_load_file(LnvSettings *s, LnvSettingsLayer layer,
                                         const char *path_utf8, LnvSettingsLoadReport *out_report);

/**
 * Persists `layer` atomically to `path_utf8`. The file is read again and changed, never blindly
 * overwritten: without a successful `clear_layer` or `load_json`, a key in the file only ever
 * disappears because of `unset`.
 * - To the bound path: writes the keys changed since the last load or save, so several running
 *   instances can share one file. After `clear_layer` or `load_json` the layer replaces the file.
 * - To any other path (an export): always merges into the file even after `clear_layer` or
 *   `load_json`, keeping its other keys and higher `schema_version`, writing every key of the
 *   layer, and removing the unset ones. The bound path and the recorded changes stay, so a later
 *   save to the bound path is still complete.
 * The bound path is the string last passed to `lnv_settings_load_file`, or to the first successful
 * save if nothing was loaded; paths are compared as strings. An application that moves its settings
 * to a new file calls `lnv_settings_load_file` once for the new path after saving there.
 * A corrupt file is renamed to `<real_path>.corrupt.<epoch_sec>`, or with `.2`, `.3`... behind that,
 * once the new content is written and flushed. A failed save changes nothing in the layer.
 * @thread owner-thread
 * @ownership Borrows `path_utf8`.
 * @return LNV_OK, LNV_ERR_PRECONDITION, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_IO, LNV_ERR_WRONG_THREAD, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_OUT_OF_MEMORY.
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_settings_save_file(LnvSettings *s, LnvSettingsLayer layer,
                                                        const char *path_utf8);

/**
 * Registers a change listener (`key_prefix == NULL` observes all effective changes).
 * @thread owner-thread
 * @ownership Copies `key_prefix`; caller must keep `user` valid until removed or destroyed.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
 */
LNV_API LnvResult lnv_settings_add_listener(LnvSettings *s, const char *key_prefix,
                                            LnvSettingsListenerFn fn, void *user,
                                            LnvSettingsListenerId *out_id);

/**
 * Removes a previously registered listener (safe to call with 0 or from inside a listener callback).
 * @thread owner-thread
 * @ownership None.
 * @return None.
 */
LNV_API void lnv_settings_remove_listener(LnvSettings *s, LnvSettingsListenerId id);

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_SETTINGS_H */
