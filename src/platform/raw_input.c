/*
 * Lunivect Platform - high-precision raw input SPSC channel (T4-PLAT-04, RFC-0018).
 * SPDX-License-Identifier: MIT
 *
 * Implements the lock-free SPSC ring buffer, argument validation, host injection,
 * non-Windows PLATFORM_EVENT mirroring, and dispatches Windows dedicated-thread capture
 * to raw_input_win32.c. Zero global mutable state.
 */
#include "platform_internal.h"

#include <string.h>

static LnvResult lnv_raw_enter_(const LnvPlatform *p, const char *fn)
{
    if (p == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (lnv_context_check_thread(p->ctx) != LNV_OK) {
        return lnv_platform_fail_(p, LNV_ERR_WRONG_THREAD,
                                  "%s: called from a thread that does not own the platform", fn);
    }
    return LNV_OK;
}

static void lnv_raw_fill_caps_(const LnvPlatform *p, LnvPlatformRawInputCaps *out)
{
    uint32_t sz = out->size;
    memset(out, 0, sizeof(*out));
    out->size = sz;
    out->supported_devices = LNV_RAW_INPUT_KEYBOARD;
    out->max_capacity = LNV_RAW_INPUT_MAX_CAPACITY;
    if (p->kind == LNV_PLATFORM_BACKEND_HOST) {
        out->time_source = LNV_RAW_INPUT_TIME_HOST_INJECTED;
        out->supports_background = true;
    } else {
#if defined(_WIN32)
        out->time_source = LNV_RAW_INPUT_TIME_DEDICATED_THREAD;
        out->supports_background = true;
#else
        out->time_source = LNV_RAW_INPUT_TIME_PLATFORM_EVENT;
        out->supports_background = false;
#endif
    }
}

static uint32_t lnv_raw_round_pow2_(uint32_t v)
{
    uint32_t p = LNV_RAW_INPUT_MIN_CAPACITY;
    if (v == 0u) return LNV_RAW_INPUT_DEFAULT_CAPACITY;
    while (p < v && p < LNV_RAW_INPUT_MAX_CAPACITY) {
        p <<= 1u;
    }
    return p;
}

void lnv_platform_raw_input_push_(LnvRawInputState_ *raw, int64_t ts_ns, uint64_t device_id,
                                  uint32_t scancode, LnvRawInputDeviceMask device_kind, uint32_t flags)
{
    uint32_t w, r, seq;
    LnvRawInputEvent *slot;

    if (ts_ns < raw->last_ts_ns) {
        ts_ns = raw->last_ts_ns;
    } else {
        raw->last_ts_ns = ts_ns;
    }

    seq = raw->next_seq++;
    (void)lnv_atomic_fetch_add_u64(&raw->received_count, 1u, LNV_ORDER_RELAXED);

    w = lnv_atomic_load_u32(&raw->write_idx, LNV_ORDER_RELAXED);
    r = lnv_atomic_load_u32(&raw->read_idx, LNV_ORDER_ACQUIRE);
    if ((uint32_t)(w - r) >= raw->capacity) {
        /* Drop-newest: never touch consumer-owned read_idx. */
        (void)lnv_atomic_fetch_add_u64(&raw->dropped_total, 1u, LNV_ORDER_RELAXED);
        (void)lnv_atomic_fetch_add_u64(&raw->dropped_since_last, 1u, LNV_ORDER_RELAXED);
        return;
    }

    slot = &raw->slots[w & raw->mask];
    slot->timestamp_ns = ts_ns;
    slot->device_id = device_id;
    slot->scancode = scancode;
    slot->device_kind = device_kind;
    slot->flags = flags;
    slot->sequence = seq;
    lnv_atomic_store_u32(&raw->write_idx, w + 1u, LNV_ORDER_RELEASE);
}

void lnv_platform_raw_input_on_event_(LnvPlatform *p, const LnvEvent *ev)
{
    if (p == NULL || ev == NULL || !p->raw.active) return;

    if (ev->type == LNV_EVENT_WINDOW_FOCUS_LOST) {
        (void)lnv_atomic_fetch_add_u32(&p->raw.focus_loss_gen, 1u, LNV_ORDER_RELEASE);
        return;
    }

    if (p->raw.time_source == LNV_RAW_INPUT_TIME_PLATFORM_EVENT
        && (ev->type == LNV_EVENT_KEY_DOWN || ev->type == LNV_EVENT_KEY_UP)) {
        uint32_t flags = 0u;
        if (ev->type == LNV_EVENT_KEY_DOWN) {
            flags |= LNV_RAW_INPUT_EVENT_PRESSED;
            if (ev->u.key.repeat) flags |= LNV_RAW_INPUT_EVENT_REPEAT;
        }
        lnv_platform_raw_input_push_(&p->raw, ev->timestamp_ns, 0u,
                                     ev->u.key.scancode, LNV_RAW_INPUT_KEYBOARD, flags);
    }
}

LnvResult lnv_platform_raw_input_caps(const LnvPlatform *platform, LnvPlatformRawInputCaps *out_caps)
{
    LnvResult r = lnv_raw_enter_(platform, "lnv_platform_raw_input_caps");
    if (r != LNV_OK) return r;
    if (out_caps == NULL || out_caps->size < (uint32_t)sizeof(LnvPlatformRawInputCaps)) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT,
                                  "lnv_platform_raw_input_caps: invalid out_caps or size");
    }
    lnv_raw_fill_caps_(platform, out_caps);
    return LNV_OK;
}

LnvResult lnv_platform_raw_input_enable(LnvPlatform *platform, const LnvRawInputDesc *desc)
{
    LnvPlatformRawInputCaps caps;
    uint32_t cap;
    size_t bytes = 0u;
    LnvRawInputEvent *slots;
    LnvResult r = lnv_raw_enter_(platform, "lnv_platform_raw_input_enable");
    if (r != LNV_OK) return r;
    if (desc == NULL || desc->size < (uint32_t)sizeof(LnvRawInputDesc)) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT,
                                  "lnv_platform_raw_input_enable: invalid desc or size");
    }
    if (desc->devices == 0u || (desc->devices & ~LNV_RAW_INPUT_KEYBOARD) != 0u) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT,
                                  "lnv_platform_raw_input_enable: invalid device mask 0x%x",
                                  (unsigned)desc->devices);
    }
    if ((desc->flags & ~LNV_RAW_INPUT_BACKGROUND) != 0u) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT,
                                  "lnv_platform_raw_input_enable: unknown flags 0x%x",
                                  (unsigned)desc->flags);
    }
    if (desc->capacity > LNV_RAW_INPUT_MAX_CAPACITY) {
        return lnv_platform_fail_(platform, LNV_ERR_LIMIT_EXCEEDED,
                                  "lnv_platform_raw_input_enable: capacity %u exceeds max %u",
                                  (unsigned)desc->capacity, (unsigned)LNV_RAW_INPUT_MAX_CAPACITY);
    }
    if (platform->raw.active) {
        return lnv_platform_fail_(platform, LNV_ERR_ALREADY_EXISTS,
                                  "lnv_platform_raw_input_enable: raw input channel already enabled");
    }

    caps.size = (uint32_t)sizeof(caps);
    lnv_raw_fill_caps_(platform, &caps);
    if ((desc->devices & ~caps.supported_devices) != 0u || caps.time_source == LNV_RAW_INPUT_TIME_NONE) {
        return lnv_platform_fail_(platform, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_raw_input_enable: requested device mask unsupported");
    }
    if ((desc->flags & LNV_RAW_INPUT_BACKGROUND) != 0u && !caps.supports_background) {
        return lnv_platform_fail_(platform, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_raw_input_enable: LNV_RAW_INPUT_BACKGROUND unsupported on this backend");
    }

    cap = lnv_raw_round_pow2_(desc->capacity);
    if (lnv_mul_overflow_size((size_t)cap, sizeof(LnvRawInputEvent), &bytes)) {
        return lnv_platform_fail_(platform, LNV_ERR_OVERFLOW,
                                  "lnv_platform_raw_input_enable: ring allocation size overflow");
    }
    slots = (LnvRawInputEvent *)lnv_alloc(platform->allocator, bytes, LNV_ALIGNOF(LnvRawInputEvent));
    if (slots == NULL) {
        return lnv_platform_fail_(platform, LNV_ERR_OUT_OF_MEMORY,
                                  "lnv_platform_raw_input_enable: out of memory for SPSC ring");
    }
    memset(slots, 0, bytes);

    memset(&platform->raw, 0, sizeof(platform->raw));
    platform->raw.slots = slots;
    platform->raw.capacity = cap;
    platform->raw.mask = cap - 1u;
    platform->raw.devices = desc->devices;
    platform->raw.flags = desc->flags;
    platform->raw.time_source = caps.time_source;
    platform->raw.active = true;

#if defined(_WIN32)
    if (caps.time_source == LNV_RAW_INPUT_TIME_DEDICATED_THREAD) {
        r = lnv_platform_raw_input_win32_start_(platform);
        if (r != LNV_OK) {
            lnv_free(platform->allocator, slots, bytes, LNV_ALIGNOF(LnvRawInputEvent));
            memset(&platform->raw, 0, sizeof(platform->raw));
            return r;
        }
    }
#endif
    return LNV_OK;
}

void lnv_platform_raw_input_disable(LnvPlatform *platform)
{
    size_t bytes;
    if (platform == NULL) return;
    if (lnv_context_check_thread(platform->ctx) != LNV_OK) return;
    if (!platform->raw.active) return;

#if defined(_WIN32)
    if (platform->raw.win32 != NULL) {
        lnv_platform_raw_input_win32_stop_(platform);
    }
#endif

    if (platform->raw.slots != NULL) {
        bytes = (size_t)platform->raw.capacity * sizeof(LnvRawInputEvent);
        lnv_free(platform->allocator, platform->raw.slots, bytes, LNV_ALIGNOF(LnvRawInputEvent));
    }
    memset(&platform->raw, 0, sizeof(platform->raw));
}

LnvResult lnv_platform_raw_input_drain(LnvPlatform *platform, LnvRawInputEvent *out_events,
                                       uint32_t max_events, uint32_t *out_count,
                                       uint64_t *out_dropped_since_last)
{
    LnvRawInputState_ *raw;
    uint32_t r_idx, w_idx, avail, n, i;
    LnvResult res = lnv_raw_enter_(platform, "lnv_platform_raw_input_drain");
    if (out_count != NULL) *out_count = 0u;
    if (out_dropped_since_last != NULL) *out_dropped_since_last = 0u;
    if (res != LNV_OK) return res;
    if (out_count == NULL || (max_events > 0u && out_events == NULL)) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT,
                                  "lnv_platform_raw_input_drain: invalid output buffer or out_count");
    }
    raw = &platform->raw;
    if (!raw->active) {
        return lnv_platform_fail_(platform, LNV_ERR_PRECONDITION,
                                  "lnv_platform_raw_input_drain: raw input channel is not enabled");
    }

    r_idx = lnv_atomic_load_u32(&raw->read_idx, LNV_ORDER_RELAXED);
    w_idx = lnv_atomic_load_u32(&raw->write_idx, LNV_ORDER_ACQUIRE);
    avail = (uint32_t)(w_idx - r_idx);
    if (avail > raw->capacity) avail = raw->capacity;
    n = avail < max_events ? avail : max_events;
    for (i = 0u; i < n; i++) {
        out_events[i] = raw->slots[(r_idx + i) & raw->mask];
    }
    if (n > 0u) {
        lnv_atomic_store_u32(&raw->read_idx, r_idx + n, LNV_ORDER_RELEASE);
    }
    *out_count = n;
    if (out_dropped_since_last != NULL) {
        *out_dropped_since_last = lnv_atomic_exchange_u64(&raw->dropped_since_last, 0u, LNV_ORDER_ACQ_REL);
    }
    return LNV_OK;
}

LnvResult lnv_platform_raw_input_stats(const LnvPlatform *platform, LnvRawInputStats *out_stats)
{
    uint32_t sz;
    LnvResult res = lnv_raw_enter_(platform, "lnv_platform_raw_input_stats");
    if (res != LNV_OK) return res;
    if (out_stats == NULL || out_stats->size < (uint32_t)sizeof(LnvRawInputStats)) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT,
                                  "lnv_platform_raw_input_stats: invalid out_stats or size");
    }
    sz = out_stats->size;
    memset(out_stats, 0, sizeof(*out_stats));
    out_stats->size = sz;
    if (!platform->raw.active) {
        out_stats->time_source = LNV_RAW_INPUT_TIME_NONE;
        out_stats->active = false;
        return LNV_OK;
    }
    {
        uint32_t r_idx = lnv_atomic_load_u32(&platform->raw.read_idx, LNV_ORDER_RELAXED);
        uint32_t w_idx = lnv_atomic_load_u32(&platform->raw.write_idx, LNV_ORDER_ACQUIRE);
        uint32_t pend = (uint32_t)(w_idx - r_idx);
        if (pend > platform->raw.capacity) pend = platform->raw.capacity;
        out_stats->received_count = lnv_atomic_load_u64(&platform->raw.received_count, LNV_ORDER_RELAXED);
        out_stats->dropped_count = lnv_atomic_load_u64(&platform->raw.dropped_total, LNV_ORDER_RELAXED);
        out_stats->capacity = platform->raw.capacity;
        out_stats->pending = pend;
        out_stats->time_source = platform->raw.time_source;
        out_stats->active = true;
    }
    return LNV_OK;
}

LnvResult lnv_platform_raw_input_inject(LnvPlatform *platform, const LnvRawInputEvent *events, uint32_t count)
{
    uint32_t i;
    LnvResult res = lnv_raw_enter_(platform, "lnv_platform_raw_input_inject");
    if (res != LNV_OK) return res;
    if (platform->kind != LNV_PLATFORM_BACKEND_HOST) {
        return lnv_platform_fail_(platform, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_raw_input_inject: only supported on the host backend");
    }
    if (count > 0u && events == NULL) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT,
                                  "lnv_platform_raw_input_inject: events is NULL with non-zero count");
    }
    if (!platform->raw.active) {
        return lnv_platform_fail_(platform, LNV_ERR_PRECONDITION,
                                  "lnv_platform_raw_input_inject: raw input channel is not enabled");
    }
    for (i = 0u; i < count; i++) {
        int64_t ts = events[i].timestamp_ns != 0 ? events[i].timestamp_ns : lnv_time_now_ns();
        LnvRawInputDeviceMask kind = events[i].device_kind != 0u ? events[i].device_kind : LNV_RAW_INPUT_KEYBOARD;
        lnv_platform_raw_input_push_(&platform->raw, ts, events[i].device_id,
                                     events[i].scancode, kind, events[i].flags);
    }
    return LNV_OK;
}
