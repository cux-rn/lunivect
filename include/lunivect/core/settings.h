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
    bool fell_back_to_defaults;       /* true when layer was cleared in memory */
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
LNV_API LnvResult lnv_settings_create(LnvContext *ctx, const LnvSettingsDesc *desc,
                                      LnvSettings **out_settings);

/**
 * Destroys `settings` and releases all allocations (NULL-safe).
 * @thread owner-thread
 * @ownership Consumes `settings`.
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
 * Clears all keys, dirty tracking, and any in-memory read-only lock on `layer`.
 * Marks `layer` for full replacement on the next `lnv_settings_save_file`.
 * Note (Decision D): does NOT allow overwriting an on-disk future-version file at its original path.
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
 * Skips an optional leading UTF-8 BOM. On any error (unsupported format version > 1,
 * corrupt JSON/limits/duplicate keys, or OOM), leaves the in-memory layer and bound path
 * unchanged and does NOT set the full-replacement flag (Decision B2).
 * On LNV_OK, marks `layer` for full replacement on the next `lnv_settings_save_file`.
 * @thread owner-thread
 * @ownership Borrows `json` and optional `out_report` (honors `out_report->size`).
 * @return LNV_OK, LNV_ERR_UNSUPPORTED, LNV_ERR_INVALID_DATA, LNV_ERR_WRONG_THREAD, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_OUT_OF_MEMORY.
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
 * Loads a versioned JSON settings file into `layer` (USER or WORKSPACE only).
 * Missing files return LNV_OK with `file_missing = true`.
 * Format version > 1 never modifies or renames the file and marks `layer` read-only.
 * Corrupt non-symlink files are preserved via best-effort rename to `<real_path>.corrupt.<epoch_sec>`.
 * Corrupt symlink targets (Decision A) are never renamed or overwritten; `read_only = true`.
 * @thread owner-thread
 * @ownership Borrows `path_utf8` and optional `out_report` (honors `out_report->size`).
 * @return LNV_OK, LNV_ERR_UNSUPPORTED, LNV_ERR_INVALID_DATA, LNV_ERR_IO, LNV_ERR_WRONG_THREAD, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_OUT_OF_MEMORY.
 */
LNV_API LnvResult lnv_settings_load_file(LnvSettings *s, LnvSettingsLayer layer,
                                         const char *path_utf8, LnvSettingsLoadReport *out_report);

/**
 * Persists `layer` atomically to `path_utf8`.
 * Decision B2 invariant: without a successful `clear_layer` or `load_json`, keys on disk only
 * ever disappear because of `unset`. Saves always read and merge onto the target file:
 * - Same caller-passed path as the bound path: applies only this instance's dirty keys/tombstones.
 * - Different caller-passed path: applies all live keys of `layer` onto the target file.
 * - After successful `clear_layer` or `load_json`: writes the full layer once and clears the flag.
 * Corrupt non-symlink disk files are backed up only after the replacement temp file is written
 * and flushed (Decision C). A rejected save (e.g. target is format version > 1 or corrupt symlink)
 * never mutates any state on `layer` (Decisions A & D).
 * @thread owner-thread
 * @ownership Borrows `path_utf8`.
 * @return LNV_OK, LNV_ERR_PRECONDITION, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_IO, LNV_ERR_WRONG_THREAD, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_OUT_OF_MEMORY.
 */
LNV_API LnvResult lnv_settings_save_file(LnvSettings *s, LnvSettingsLayer layer,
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
 */
LNV_API void lnv_settings_remove_listener(LnvSettings *s, LnvSettingsListenerId id);

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_SETTINGS_H */
