/*
 * Lunivect Core - logging.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core/log.h"
#include "lunivect/core/thread.h"
#include "lunivect/core/time.h"

#include <stdio.h>
#include <string.h>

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

static void lnv_log_stderr_write_(void *user, const LnvLogRecord *rec)
{
    LNV_UNUSED(user);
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

static const LnvLogSink lnv_log_default_sink_ = {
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
    if (sink == NULL || sink->write == NULL || level < sink->min_level || level >= LNV_LOG_OFF) return;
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
