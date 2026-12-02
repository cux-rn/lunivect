/*
 * Lunivect Core - structured logging.
 * SPDX-License-Identifier: MIT
 *
 * Not for real-time threads: formatting happens on the calling thread (see 08-threading.md).
 */
#ifndef LUNIVECT_CORE_LOG_H
#define LUNIVECT_CORE_LOG_H

#include "lunivect/core/base.h"

#include <stdarg.h>

LNV_EXTERN_C_BEGIN

typedef uint32_t LnvLogLevel;
#define LNV_LOG_TRACE 0u
#define LNV_LOG_DEBUG 1u
#define LNV_LOG_INFO 2u
#define LNV_LOG_WARN 3u
#define LNV_LOG_ERROR 4u
#define LNV_LOG_FATAL 5u
#define LNV_LOG_OFF 6u

/** Maximum formatted message length in bytes; longer messages are truncated (flagged). */
#define LNV_LOG_MAX_MESSAGE 1024u

typedef struct LnvLogRecord {
    LnvLogLevel level;
    const char *module;     /* e.g. "core", "gpu"; never NULL */
    const char *message;    /* NUL-terminated UTF-8 */
    size_t message_len;
    bool truncated;
    const char *file;       /* may be NULL */
    int32_t line;
    uint64_t thread_id;
    int64_t timestamp_ns;   /* lnv_time_now_ns() */
} LnvLogRecord;

/** A sink receives records. `write` must be thread-safe if the sink is shared across threads. */
typedef struct LnvLogSink {
    void (*write)(void *user, const LnvLogRecord *record);
    void *user;
    LnvLogLevel min_level;   /* records below this level are discarded before formatting */
} LnvLogSink;

/** Default sink: writes "[level] module: message" to stderr under a lock; min level WARN in
 *  release builds, DEBUG in debug builds. @thread any-thread */
LNV_API const LnvLogSink *lnv_log_default_sink(void);
LNV_API const char *lnv_log_level_name(LnvLogLevel level);

LNV_API void lnv_log_write(const LnvLogSink *sink, LnvLogLevel level, const char *module, const char *file,
                           int32_t line, const char *fmt, ...) LNV_PRINTF_FORMAT(6, 7);
LNV_API void lnv_log_writev(const LnvLogSink *sink, LnvLogLevel level, const char *module, const char *file,
                            int32_t line, const char *fmt, va_list args) LNV_PRINTF_FORMAT(6, 0);

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_LOG_H */
