/*
 * Lunivect Core - reading and writing JSON (RFC 8259; design: RFC-0039 section 3).
 * SPDX-License-Identifier: MIT
 *
 * Reading gives a tree that never changes and can be used from several threads at once. Writing goes straight into a
 * string buffer or a callback, without a tree.
 * @stability experimental
 */
#ifndef LUNIVECT_CORE_JSON_H
#define LUNIVECT_CORE_JSON_H

#include "lunivect/core/text.h"

LNV_EXTERN_C_BEGIN

/* ---- Reading --------------------------------------------------------------------- */

typedef struct LnvJsonDoc LnvJsonDoc;       /* a parsed document; never changes */
typedef struct LnvJsonValue LnvJsonValue;   /* a value inside a document; lives as long as the document */

typedef uint32_t LnvJsonType;
#define LNV_JSON_NONE    0u   /* there is no value (NULL was passed) */
#define LNV_JSON_NULL    1u
#define LNV_JSON_BOOL    2u
#define LNV_JSON_INTEGER 3u   /* written without fraction and exponent, and int64_t or uint64_t holds it */
#define LNV_JSON_DOUBLE  4u   /* every other number, also -0 */
#define LNV_JSON_STRING  5u
#define LNV_JSON_ARRAY   6u
#define LNV_JSON_OBJECT  7u

typedef uint32_t LnvJsonParseFlags;
#define LNV_JSON_ALLOW_COMMENTS        0x1u   /* line comments and block comments, as in C */
#define LNV_JSON_ALLOW_TRAILING_COMMAS 0x2u   /* one comma after the last item of an array or object */
#define LNV_JSON_REJECT_DUPLICATE_KEYS 0x4u   /* the same key twice in one object is an error */

#define LNV_JSON_DEFAULT_MAX_BYTES  (16u * 1024u * 1024u)
#define LNV_JSON_DEFAULT_MAX_DEPTH  64u
#define LNV_JSON_DEFAULT_MAX_VALUES (1024u * 1024u)
/* What the fields of LnvJsonParseDesc may be raised to. */
#define LNV_JSON_LIMIT_BYTES  (1024u * 1024u * 1024u)
#define LNV_JSON_LIMIT_DEPTH  1024u
#define LNV_JSON_LIMIT_VALUES (64u * 1024u * 1024u)

typedef struct LnvJsonParseDesc {
    uint32_t size;             /* = sizeof(LnvJsonParseDesc) */
    LnvJsonParseFlags flags;
    size_t max_bytes;          /* 0 = LNV_JSON_DEFAULT_MAX_BYTES */
    uint32_t max_depth;        /* 0 = LNV_JSON_DEFAULT_MAX_DEPTH; [[1]] has depth 2 */
    uint32_t max_values;       /* 0 = LNV_JSON_DEFAULT_MAX_VALUES; every value and every key counts as one */
} LnvJsonParseDesc;

/** @thread any-thread @ownership None. @return Defaults: strict JSON, default limits. @stability experimental */
LNV_INLINE LnvJsonParseDesc lnv_json_parse_desc_default(void)
{
    LnvJsonParseDesc d;
    d.size = (uint32_t)sizeof(LnvJsonParseDesc);
    d.flags = 0u;
    d.max_bytes = 0u;
    d.max_depth = 0u;
    d.max_values = 0u;
    return d;
}

typedef struct LnvJsonError {
    uint32_t line, column;     /* from 1; the column counts code points. 0 when the error has no place */
    size_t offset;             /* bytes from the start of the text */
    const char *message;       /* English, static storage; "" when there is no error */
} LnvJsonError;

/**
 * Parse a complete JSON text (RFC 8259) into a document. A UTF-8 byte order mark at the start is skipped.
 * The document is one block of memory, whose size is known before it is allocated: at most
 * 64 + 16 * (values + keys) + len bytes. LNV_JSON_REJECT_DUPLICATE_KEYS needs more for a moment, if an object has
 * more than 32 members.
 * Does not recurse: a deep document cannot overflow the stack.
 * Rejected besides wrong syntax: invalid UTF-8, a \u escape that is half of a surrogate pair, control characters
 * inside strings.
 * The limits are checked first: a text that is over a limit and also has wrong syntax gives LNV_ERR_LIMIT_EXCEEDED.
 * @thread any-thread
 * @param allocator  NULL = default allocator. Must outlive the document.
 * @param text       Not kept after the call; need not end with NUL.
 * @param len        Bytes of `text`.
 * @param desc       NULL = defaults.
 * @param out_doc    Receives the document; NULL on failure.
 * @param out_error  Optional; where and why it failed.
 * @return LNV_OK, LNV_ERR_PARSE (not valid JSON), LNV_ERR_INVALID_DATA (duplicate key, with
 *         LNV_JSON_REJECT_DUPLICATE_KEYS), LNV_ERR_LIMIT_EXCEEDED (a limit of `desc`; or a number outside the range of
 *         double or longer than 127 characters), LNV_ERR_INVALID_ARGUMENT (also: unknown flags, a limit above
 *         LNV_JSON_LIMIT_*), LNV_ERR_OUT_OF_MEMORY.
 * @ownership Caller owns *out_doc; release it with lnv_json_doc_destroy.
 * @since 0.1
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_json_parse(const LnvAllocator *allocator, const char *text, size_t len,
                                                const LnvJsonParseDesc *desc, LnvJsonDoc **out_doc, LnvJsonError *out_error);

/** Destroy a document and all its values. Accepts NULL. @thread any-thread (no other call may be using it) @ownership Consumes `doc`. @return None. @stability experimental */
LNV_API void lnv_json_doc_destroy(LnvJsonDoc *doc);

/** @thread any-thread @ownership Borrowed from `doc`. @return The outermost value; NULL for NULL. @stability experimental */
LNV_API const LnvJsonValue *lnv_json_root(const LnvJsonDoc *doc);

/** @thread any-thread @ownership Borrows `value`. @return The type; LNV_JSON_NONE for NULL. @stability experimental */
LNV_API LnvJsonType lnv_json_type(const LnvJsonValue *value);

/** @thread any-thread @ownership Borrows `value`. @return Items of an array or members of an object; 0 for anything else and for NULL. @stability experimental */
LNV_API uint32_t lnv_json_count(const LnvJsonValue *value);

/** Item `index` of an array, or the value of member `index` of an object, in the order of the text. Constant time. @thread any-thread @ownership Borrowed from the document. @return NULL if there is none. @stability experimental */
LNV_API const LnvJsonValue *lnv_json_at(const LnvJsonValue *value, uint32_t index);

/** Key of member `index` of an object, NUL-terminated. Constant time. @thread any-thread @ownership Borrowed from the document. @return An empty view if there is none. @stability experimental */
LNV_API LnvStr lnv_json_key_at(const LnvJsonValue *object, uint32_t index);

/**
 * Value of a member of an object. If a key occurs more than once, the last one counts (as in JavaScript).
 * Compares with every key: to look up many keys in a large object, go through it once with lnv_json_at.
 * @thread any-thread
 * @ownership Borrows `key`; the result is borrowed from the document.
 * @return NULL if there is no such key, or `object` is NULL or not an object.
 * @stability experimental
 */
LNV_API const LnvJsonValue *lnv_json_find(const LnvJsonValue *object, const char *key);

/*
 * The functions below read a value. `value` may be NULL, which gives LNV_ERR_NOT_FOUND, so that calls can be nested:
 *     lnv_json_get_i64(lnv_json_find(lnv_json_find(root, "window"), "width"), &width)
 * On failure *out is 0, false, or an empty string.
 */

/** @thread any-thread @ownership Writes `*out`. @return LNV_OK, LNV_ERR_NOT_FOUND (`value` is NULL), LNV_ERR_INVALID_DATA (another type), LNV_ERR_INVALID_ARGUMENT. @stability experimental */
LNV_API LnvResult lnv_json_get_bool(const LnvJsonValue *value, bool *out);
/**
 * Exact or an error, never rounded. A number written with a fraction or exponent is accepted if it is a whole number of
 * at most 2^53 (1.0, 1e3).
 * @thread any-thread
 * @ownership Writes `*out`.
 * @return LNV_OK, LNV_ERR_NOT_FOUND (`value` is NULL), LNV_ERR_INVALID_DATA (another type, or not a whole number),
 *         LNV_ERR_OVERFLOW (does not fit, or above 2^53 with a fraction or exponent), LNV_ERR_INVALID_ARGUMENT.
 * @stability experimental
 */
LNV_API LnvResult lnv_json_get_i64(const LnvJsonValue *value, int64_t *out);
/** Like lnv_json_get_i64; a negative number is LNV_ERR_OVERFLOW. @thread any-thread @ownership Writes `*out`. @return As lnv_json_get_i64. @stability experimental */
LNV_API LnvResult lnv_json_get_u64(const LnvJsonValue *value, uint64_t *out);
/**
 * The double nearest to what is written. Read integers above 2^53 with lnv_json_get_i64 or lnv_json_get_u64 to keep
 * every digit.
 * @thread any-thread
 * @ownership Writes `*out`.
 * @return LNV_OK, LNV_ERR_NOT_FOUND (`value` is NULL), LNV_ERR_INVALID_DATA (another type), LNV_ERR_INVALID_ARGUMENT.
 * @stability experimental
 */
LNV_API LnvResult lnv_json_get_f64(const LnvJsonValue *value, double *out);
/** The text can contain U+0000 (written \u0000). `out->ptr` is NUL-terminated. @thread any-thread @ownership `*out` is borrowed from the document. @return LNV_OK, LNV_ERR_NOT_FOUND (`value` is NULL), LNV_ERR_INVALID_DATA (another type), LNV_ERR_INVALID_ARGUMENT. @stability experimental */
LNV_API LnvResult lnv_json_get_string(const LnvJsonValue *value, LnvStr *out);
/** For functions that take a C string: a text that contains U+0000 is LNV_ERR_INVALID_DATA instead of being cut off. @thread any-thread @ownership `*out` is borrowed from the document. @return As lnv_json_get_string. @stability experimental */
LNV_API LnvResult lnv_json_get_cstr(const LnvJsonValue *value, const char **out);

/* ---- Writing --------------------------------------------------------------------- */

/** Receives pieces of the text, in order. An error stops the writer and comes back from every later call. Must not use the writer. @thread owner-thread (as the writer) @ownership Borrows `data` for the call. @return LNV_OK to go on. */
typedef LnvResult (*LnvJsonWriteFn)(void *user, const char *data, size_t len);

#define LNV_JSON_WRITER_MAX_DEPTH 64u   /* what lnv_json_parse reads by default */

/**
 * Can live on the stack; nothing has to be released. All fields are private.
 * Every function returns a result, but the first error is remembered: later calls do nothing and return it again. So it
 * is enough to look at the result of lnv_json_writer_finish.
 */
typedef struct LnvJsonWriter {
    LnvStrBuf *buffer_;
    LnvJsonWriteFn write_;
    void *user_;
    size_t start_;
    uint64_t objects_, filled_;   /* one bit per open level */
    LnvResult result_;
    uint32_t depth_, indent_, state_, used_;
    char chunk_[256];
} LnvJsonWriter;

/**
 * Start writing one JSON value at the end of `out`. If anything fails, lnv_json_writer_finish cuts `out` back to the
 * length it had here. The text is complete only after lnv_json_writer_finish.
 * @thread owner-thread (`out` is unsynchronized)
 * @param indent Spaces per level, 0..8; 0 writes everything on one line without spaces.
 * @ownership Borrows `out` until lnv_json_writer_finish.
 * @return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
 * @stability experimental
 */
LNV_API LnvResult lnv_json_writer_init(LnvJsonWriter *w, LnvStrBuf *out, uint32_t indent);

/** The same, but the text goes to `write` in pieces. Long strings are passed on without a copy. @thread owner-thread @ownership Borrows `user` until lnv_json_writer_finish. @return LNV_OK or LNV_ERR_INVALID_ARGUMENT. @stability experimental */
LNV_API LnvResult lnv_json_writer_init_callback(LnvJsonWriter *w, LnvJsonWriteFn write, void *user, uint32_t indent);

/*
 * The functions below write the next part. In an object every value needs a key before it; elsewhere a key is an error.
 * They all return: LNV_OK; or the first error of this writer: LNV_ERR_INVALID_ARGUMENT (invalid UTF-8, NaN, infinity,
 * NULL), LNV_ERR_PRECONDITION (a key, value or end that cannot stand here, or a writer without init),
 * LNV_ERR_LIMIT_EXCEEDED (deeper than LNV_JSON_WRITER_MAX_DEPTH), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_OVERFLOW, or what the
 * callback returned. Texts are borrowed for the call and must not be a part of the buffer that is written to.
 */

/** @thread owner-thread (as the writer) @ownership Borrows `w`. @return LNV_OK or the first error, see above. @stability experimental */
LNV_API LnvResult lnv_json_begin_object(LnvJsonWriter *w);
/** @thread owner-thread (as the writer) @ownership Borrows `w`. @return LNV_OK or the first error, see above. @stability experimental */
LNV_API LnvResult lnv_json_end_object(LnvJsonWriter *w);
/** @thread owner-thread (as the writer) @ownership Borrows `w`. @return LNV_OK or the first error, see above. @stability experimental */
LNV_API LnvResult lnv_json_begin_array(LnvJsonWriter *w);
/** @thread owner-thread (as the writer) @ownership Borrows `w`. @return LNV_OK or the first error, see above. @stability experimental */
LNV_API LnvResult lnv_json_end_array(LnvJsonWriter *w);
/** Does not check whether the object already has this key. @thread owner-thread (as the writer) @ownership Borrows `key` for the call. @return LNV_OK or the first error, see above. @stability experimental */
LNV_API LnvResult lnv_json_write_key(LnvJsonWriter *w, const char *key);
/** @thread owner-thread (as the writer) @ownership Borrows `key` for the call. @return LNV_OK or the first error, see above. @stability experimental */
LNV_API LnvResult lnv_json_write_key_n(LnvJsonWriter *w, LnvStr key);
/** @thread owner-thread (as the writer) @ownership Borrows `w`. @return LNV_OK or the first error, see above. @stability experimental */
LNV_API LnvResult lnv_json_write_null(LnvJsonWriter *w);
/** @thread owner-thread (as the writer) @ownership Borrows `w`. @return LNV_OK or the first error, see above. @stability experimental */
LNV_API LnvResult lnv_json_write_bool(LnvJsonWriter *w, bool v);
/** @thread owner-thread (as the writer) @ownership Borrows `w`. @return LNV_OK or the first error, see above. @stability experimental */
LNV_API LnvResult lnv_json_write_i64(LnvJsonWriter *w, int64_t v);
/** @thread owner-thread (as the writer) @ownership Borrows `w`. @return LNV_OK or the first error, see above. @stability experimental */
LNV_API LnvResult lnv_json_write_u64(LnvJsonWriter *w, uint64_t v);
/** With 15 digits if that reads back as the same double, otherwise with 16 or 17 (0.1, not 0.10000000000000001). Always with a '.' or an exponent (1.0), so that it is read back as LNV_JSON_DOUBLE. @thread owner-thread (as the writer) @ownership Borrows `w`. @return LNV_OK or the first error, see above. @stability experimental */
LNV_API LnvResult lnv_json_write_f64(LnvJsonWriter *w, double v);
/** @thread owner-thread (as the writer) @ownership Borrows `utf8` for the call. @return LNV_OK or the first error, see above. @stability experimental */
LNV_API LnvResult lnv_json_write_string(LnvJsonWriter *w, const char *utf8);
/** @thread owner-thread (as the writer) @ownership Borrows `utf8` for the call. @return LNV_OK or the first error, see above. @stability experimental */
LNV_API LnvResult lnv_json_write_string_n(LnvJsonWriter *w, LnvStr utf8);
/** Copy a value of a parsed document with everything in it. This is how to change a document: go through it, write the new values, copy the rest. @thread owner-thread (as the writer) @ownership Borrows `value` for the call. @return LNV_OK or the first error, see above. @stability experimental */
LNV_API LnvResult lnv_json_write_value(LnvJsonWriter *w, const LnvJsonValue *value);

/**
 * End the text and pass on what is left. The writer is empty afterwards and can be initialized again.
 * @thread owner-thread
 * @ownership Stops borrowing what init was given.
 * @return LNV_OK if a complete value was written; LNV_ERR_PRECONDITION if an object or array is still open or nothing
 *         was written; otherwise the first error.
 * @stability experimental
 */
LNV_API LnvResult lnv_json_writer_finish(LnvJsonWriter *w);

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_JSON_H */
