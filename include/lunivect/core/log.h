/*
 * Lunivect Core - structured logging.
 * SPDX-License-Identifier: MIT
 *
 * Not for real-time threads: formatting happens on the calling thread (see 08-threading.md).
 * @stability stable
 */
#ifndef LUNIVECT_CORE_LOG_H
#define LUNIVECT_CORE_LOG_H

#include "lunivect/core/containers.h"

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

/** A sink receives records. Set `size = sizeof(LnvLogSink)` (or use lnv_log_sink_init()).
 *  `write` must be thread-safe if the sink is shared across threads. */
typedef struct LnvLogSink {
    uint32_t size; /* = sizeof(LnvLogSink) (RFC-0021 §3.2) */
    void (*write)(void *user, const LnvLogRecord *record);
    void *user;
    LnvLogLevel min_level;   /* records below this level are discarded before formatting */
} LnvLogSink;

/** Frozen 1.0 minimum byte size of LnvLogSink (RFC-0021 §3.3). Never update when appending 1.1+ fields. */
#if !defined(LNV_TEST_ALLOW_SIZE_1_0_OVERRIDE_) || !defined(LNV_LOG_SINK_SIZE_1_0)
#  define LNV_LOG_SINK_SIZE_1_0 ((uint32_t)LNV_SIZE_THROUGH(LnvLogSink, min_level))
#endif

LNV_INLINE LnvLogSink lnv_log_sink_init(void)
{
    LnvLogSink s;
    s.size = (uint32_t)sizeof(LnvLogSink);
    s.write = NULL;
    s.user = NULL;
    s.min_level = LNV_LOG_TRACE;
    return s;
}

/** Default sink: writes "[level] module: message" to stderr under a lock; min level WARN in
 *  release builds, DEBUG in debug builds. On Android it also writes to the log of the system, with the tag "Lunivect":
 *  `adb logcat -s Lunivect` (nobody can read the stderr of an application there). @thread any-thread @ownership Returned pointer has static storage duration. @return Non-NULL borrowed log sink pointer. */
LNV_API const LnvLogSink *lnv_log_default_sink(void);
/** Symbolic name for a log level. @thread any-thread @ownership None. @return Static NUL-terminated string. */
LNV_API const char *lnv_log_level_name(LnvLogLevel level);

/** Format and emit a log record through `sink`. @thread any-thread (if `sink->write` is thread-safe) @ownership Borrows `sink`, `module`, `file`, and `fmt`. @return None. */
LNV_API void lnv_log_write(const LnvLogSink *sink, LnvLogLevel level, const char *module, const char *file,
                           int32_t line, const char *fmt, ...) LNV_PRINTF_FORMAT(6, 7);
/** Format and emit a log record through `sink` using `va_list`. @thread any-thread (if `sink->write` is thread-safe) @ownership Borrows `sink`, `module`, `file`, and `fmt`; caller owns `args`. @return None. */
LNV_API void lnv_log_writev(const LnvLogSink *sink, LnvLogLevel level, const char *module, const char *file,
                            int32_t line, const char *fmt, va_list args) LNV_PRINTF_FORMAT(6, 0);

/* ---- Event rings for real-time threads -----------------------------------------------
 * A real-time thread (audio) must not format, lock or allocate. It owns an LnvLogRing and
 * pushes fixed-size events (a code plus three integers); a non-real-time thread drains the
 * ring and formats the events. One ring per producing thread (single producer, single consumer).
 * Nothing is lost silently: an event that does not fit is counted and the count is reported
 * on the next drain.
 */
typedef struct LnvLogEvent {
    int64_t timestamp_ns;   /* lnv_time_now_ns() at push */
    uint32_t code;          /* meaning defined by the ring's owner */
    LnvLogLevel level;
    int64_t args[3];
} LnvLogEvent;

typedef struct LnvLogRing {
    LnvSpscRing ring_;
    LnvAtomicU64 dropped_;
    const char *module;     /* used when flushing to a sink */
} LnvLogRing;

/**
 * Initialize a single-producer single-consumer real-time log event ring.
 * @param capacity Events; rounded up to a power of two.
 * @param module   Module name for flushed records; must outlive the ring; NULL = "app".
 * @thread owner-thread (exclusive during init)
 * @ownership Initializes caller-owned `ring`; `allocator` and `module` must outlive `ring`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY.
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_log_ring_init(LnvLogRing *ring, const LnvAllocator *allocator, size_t capacity, const char *module);
/** Release ring storage. @thread owner-thread (exclusive) @ownership Releases storage owned by `ring`. @return None. */
LNV_API void lnv_log_ring_destroy(LnvLogRing *ring);

/** Producer side. [realtime-safe] @thread single producer thread @ownership Borrows `ring`. @return false if the ring was full (the event is counted as dropped), true otherwise. */
LNV_API bool lnv_log_ring_push(LnvLogRing *ring, LnvLogLevel level, uint32_t code, int64_t a0, int64_t a1, int64_t a2);

/**
 * Consumer side: pass every queued event to fn in push order.
 * @param out_dropped Optional: events dropped since the previous drain.
 * @thread single consumer thread
 * @ownership Borrows `ring` and `user`; writes optional `*out_dropped`.
 * @return Number of events passed to fn.
 */
LNV_API size_t lnv_log_ring_drain(LnvLogRing *ring, void (*fn)(void *user, const LnvLogEvent *event), void *user,
                                  uint64_t *out_dropped);

/**
 * Consumer side: drain into a log sink as "<name>(a0, a1, a2)" records, where name comes from
 * `code_name` (may be NULL or return NULL: the numeric code is printed). Drops are reported as
 * one WARN record. Records keep the push timestamp; thread_id is the consumer's.
 * @thread single consumer thread
 * @ownership Borrows `ring`, `sink`, and `user`.
 * @return Number of events drained.
 */
LNV_API size_t lnv_log_ring_flush(LnvLogRing *ring, const LnvLogSink *sink,
                                  const char *(*code_name)(void *user, uint32_t code), void *user);

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_LOG_H */
