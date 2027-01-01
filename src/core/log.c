/*
 * Lunivect Core - logging.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core/log.h"
#include "lunivect/core/thread.h"
#include "lunivect/core/time.h"

#include <stdio.h>
#include <string.h>
#if defined(__ANDROID__)
#  include <android/log.h>
#endif

const char *lnv_log_level_name(LnvLogLevel level)
{
    switch (level) {
    case LNV_LOG_TRACE: return "trace";
    case LNV_LOG_DEBUG: return "debug";
    case LNV_LOG_INFO: return "info";
    case LNV_LOG_WARN: return "warn";
    case LNV_LOG_ERROR: return "error";
    case LNV_LOG_FATAL: return "fatal";
    default: return "?";
    }
}

/* The default sink's lock is created lazily, once; it lives for the whole process. */
static LnvOnce lnv_log_once_ = LNV_ONCE_INIT;
static LnvMutex lnv_log_mutex_;
static bool lnv_log_mutex_ok_;

static void lnv_log_init_mutex_(void *user)
{
    LNV_UNUSED(user);
    lnv_log_mutex_ok_ = lnv_mutex_init(&lnv_log_mutex_) == LNV_OK;
}

#if defined(__ANDROID__)
/* The stderr of an application leads nowhere there (KI-2297). */
static void lnv_log_system_write_(const LnvLogRecord *rec)
{
    static const int k_priority[] = {ANDROID_LOG_VERBOSE, ANDROID_LOG_DEBUG, ANDROID_LOG_INFO, ANDROID_LOG_WARN, ANDROID_LOG_ERROR, ANDROID_LOG_FATAL};
    const uint32_t level = (uint32_t)rec->level;
    __android_log_print(level < LNV_ARRAY_COUNT(k_priority) ? k_priority[level] : ANDROID_LOG_INFO, "Lunivect", "%s: %s%s", rec->module, rec->message,
                        rec->truncated ? "..." : "");
}
#endif

static void lnv_log_stderr_write_(void *user, const LnvLogRecord *rec)
{
    LNV_UNUSED(user);
#if defined(__ANDROID__)
    lnv_log_system_write_(rec);
#endif
    lnv_once(&lnv_log_once_, lnv_log_init_mutex_, NULL);
    if (lnv_log_mutex_ok_) lnv_mutex_lock(&lnv_log_mutex_);
    if (rec->file != NULL && rec->level >= LNV_LOG_WARN) {
        fprintf(stderr, "[%s] %s: %s%s (%s:%d)\n", lnv_log_level_name(rec->level), rec->module, rec->message,
                rec->truncated ? "..." : "", rec->file, (int)rec->line);
    } else {
        fprintf(stderr, "[%s] %s: %s%s\n", lnv_log_level_name(rec->level), rec->module, rec->message,
                rec->truncated ? "..." : "");
    }
    fflush(stderr);
    if (lnv_log_mutex_ok_) lnv_mutex_unlock(&lnv_log_mutex_);
}

LNV_STATIC_ASSERT(LNV_LOG_SINK_SIZE_1_0 <= sizeof(LnvLogSink),
                  "RFC-0021: frozen 1.0 baseline must never exceed current sizeof");
/* Pre-1.0 baseline check only: LnvLogSink has trailing alignment padding after min_level on 64-bit
 * (28 vs 32 bytes). Remove when appending 1.1+ fields; NEVER modify LNV_LOG_SINK_SIZE_1_0. */
LNV_STATIC_ASSERT(sizeof(LnvLogSink) - LNV_LOG_SINK_SIZE_1_0 < LNV_ALIGNOF(LnvLogSink),
                  "RFC-0021 1.0 baseline: remove when appending 1.1+ fields; do not modify LNV_LOG_SINK_SIZE_1_0");

static const LnvLogSink lnv_log_default_sink_ = {
    (uint32_t)sizeof(LnvLogSink),
    lnv_log_stderr_write_, NULL,
#if defined(LNV_DEBUG)
    LNV_LOG_DEBUG
#else
    LNV_LOG_WARN
#endif
};

const LnvLogSink *lnv_log_default_sink(void)
{
    return &lnv_log_default_sink_;
}

void lnv_log_writev(const LnvLogSink *sink, LnvLogLevel level, const char *module, const char *file, int32_t line,
                    const char *fmt, va_list args)
{
    char buffer[LNV_LOG_MAX_MESSAGE];
    LnvLogRecord rec;
    int n;
    if (sink == NULL) return;
    LNV_ASSERT(sink->size >= LNV_LOG_SINK_SIZE_1_0);
    if (LNV_UNLIKELY(sink->size < LNV_LOG_SINK_SIZE_1_0)) return;
    if (sink->write == NULL || level < sink->min_level || level >= LNV_LOG_OFF) return;
    n = fmt != NULL ? vsnprintf(buffer, sizeof(buffer), fmt, args) : -1;
    if (n < 0) {
        buffer[0] = '\0';
        n = 0;
    }
    rec.level = level;
    rec.module = module != NULL ? module : "app";
    rec.message = buffer;
    rec.truncated = (size_t)n >= sizeof(buffer);
    rec.message_len = rec.truncated ? sizeof(buffer) - 1u : (size_t)n;
    rec.file = file;
    rec.line = line;
    rec.thread_id = lnv_thread_current_id();
    rec.timestamp_ns = lnv_time_now_ns();
    sink->write(sink->user, &rec);
}

void lnv_log_write(const LnvLogSink *sink, LnvLogLevel level, const char *module, const char *file, int32_t line,
                   const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    lnv_log_writev(sink, level, module, file, line, fmt, args);
    va_end(args);
}

/* ==== Event rings ========================================================================== */

LnvResult lnv_log_ring_init(LnvLogRing *ring, const LnvAllocator *allocator, size_t capacity, const char *module)
{
    LNV_VERIFY_ARG(ring != NULL && capacity != 0);
    LNV_VERIFY_ARG(allocator == NULL || (allocator->size >= LNV_ALLOCATOR_SIZE_1_0
                                         && allocator->alloc != NULL && allocator->free != NULL));
    memset(ring, 0, sizeof(*ring));
    ring->module = module != NULL ? module : "app";
    return lnv_spsc_ring_init(&ring->ring_, allocator, sizeof(LnvLogEvent), capacity);
}

void lnv_log_ring_destroy(LnvLogRing *ring)
{
    if (ring == NULL) return;
    lnv_spsc_ring_destroy(&ring->ring_);
}

bool lnv_log_ring_push(LnvLogRing *ring, LnvLogLevel level, uint32_t code, int64_t a0, int64_t a1, int64_t a2)
{
    LnvLogEvent ev;
    ev.timestamp_ns = lnv_time_now_ns();
    ev.code = code;
    ev.level = level;
    ev.args[0] = a0;
    ev.args[1] = a1;
    ev.args[2] = a2;
    if (lnv_spsc_ring_push(&ring->ring_, &ev)) return true;
    (void)lnv_atomic_fetch_add_u64(&ring->dropped_, 1u, LNV_ORDER_RELAXED);
    return false;
}

size_t lnv_log_ring_drain(LnvLogRing *ring, void (*fn)(void *user, const LnvLogEvent *event), void *user,
                          uint64_t *out_dropped)
{
    LnvLogEvent ev;
    size_t n = 0;
    /* Read the drop count first: drops that happen while we drain are reported next time. */
    uint64_t dropped = lnv_atomic_exchange_u64(&ring->dropped_, 0, LNV_ORDER_RELAXED);
    while (lnv_spsc_ring_pop(&ring->ring_, &ev)) {
        if (fn != NULL) fn(user, &ev);
        n++;
    }
    if (out_dropped != NULL) *out_dropped = dropped;
    else if (dropped != 0) (void)lnv_atomic_fetch_add_u64(&ring->dropped_, dropped, LNV_ORDER_RELAXED);
    return n;
}

typedef struct LnvLogRingFlush_ {
    const LnvLogRing *ring;
    const LnvLogSink *sink;
    const char *(*code_name)(void *user, uint32_t code);
    void *user;
    uint64_t thread_id;
} LnvLogRingFlush_;

static void lnv_log_ring_flush_one_(void *user, const LnvLogEvent *ev)
{
    const LnvLogRingFlush_ *f = (const LnvLogRingFlush_ *)user;
    char buffer[160];
    const char *name = f->code_name != NULL ? f->code_name(f->user, ev->code) : NULL;
    LnvLogRecord rec;
    int n;
    if (ev->level < f->sink->min_level || ev->level >= LNV_LOG_OFF) return;
    if (name != NULL) {
        n = snprintf(buffer, sizeof(buffer), "%s(%lld, %lld, %lld)", name, (long long)ev->args[0],
                     (long long)ev->args[1], (long long)ev->args[2]);
    } else {
        n = snprintf(buffer, sizeof(buffer), "event %u(%lld, %lld, %lld)", (unsigned)ev->code,
                     (long long)ev->args[0], (long long)ev->args[1], (long long)ev->args[2]);
    }
    if (n < 0) {
        n = 0;
        buffer[0] = '\0';
    }
    rec.level = ev->level;
    rec.module = f->ring->module;
    rec.message = buffer;
    rec.truncated = (size_t)n >= sizeof(buffer);
    rec.message_len = rec.truncated ? sizeof(buffer) - 1u : (size_t)n;
    rec.file = NULL;
    rec.line = 0;
    rec.thread_id = f->thread_id;
    rec.timestamp_ns = ev->timestamp_ns;
    f->sink->write(f->sink->user, &rec);
}

size_t lnv_log_ring_flush(LnvLogRing *ring, const LnvLogSink *sink, const char *(*code_name)(void *user, uint32_t code),
                          void *user)
{
    LnvLogRingFlush_ f;
    uint64_t dropped = 0;
    size_t n;
    LNV_VERIFY_ARG_RET(ring != NULL, 0);
    if (sink == NULL) return lnv_log_ring_drain(ring, NULL, NULL, NULL);
    LNV_ASSERT(sink->size >= LNV_LOG_SINK_SIZE_1_0);
    if (LNV_UNLIKELY(sink->size < LNV_LOG_SINK_SIZE_1_0) || sink->write == NULL) {
        return lnv_log_ring_drain(ring, NULL, NULL, NULL);
    }
    f.ring = ring;
    f.sink = sink;
    f.code_name = code_name;
    f.user = user;
    f.thread_id = lnv_thread_current_id();
    n = lnv_log_ring_drain(ring, lnv_log_ring_flush_one_, &f, &dropped);
    if (dropped != 0) {
        lnv_log_write(sink, LNV_LOG_WARN, ring->module, NULL, 0, "%llu real-time log events dropped (ring full)",
                      (unsigned long long)dropped);
    }
    return n;
}
