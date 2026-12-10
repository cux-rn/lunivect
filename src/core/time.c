/*
 * Lunivect Core - monotonic clock and clock-domain mapping.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core/time.h"
#include "lunivect/core/atomic.h"
#include "os.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ==== Monotonic clock ================================================================= */

#if defined(LNV_PLATFORM_WINDOWS)

static LnvAtomicU64 lnv_time_qpc_freq_;

int64_t lnv_time_now_ns(void)
{
    LARGE_INTEGER counter;
    uint64_t freq = lnv_atomic_load_u64(&lnv_time_qpc_freq_, LNV_ORDER_RELAXED);
    int64_t whole, rem;
    if (freq == 0) {
        LARGE_INTEGER f;
        (void)QueryPerformanceFrequency(&f);   /* constant for the process lifetime */
        freq = (uint64_t)f.QuadPart;
        lnv_atomic_store_u64(&lnv_time_qpc_freq_, freq, LNV_ORDER_RELAXED);
    }
    (void)QueryPerformanceCounter(&counter);
    whole = counter.QuadPart / (int64_t)freq;
    rem = counter.QuadPart % (int64_t)freq;
    /* rem < freq (~10 MHz), so rem * 1e9 cannot overflow int64 */
    return whole * LNV_NS_PER_SEC + (rem * LNV_NS_PER_SEC) / (int64_t)freq;
}

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#  define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002u
#endif

/* 0 = untested, 1 = high-resolution waitable timer available (Win10 1803+), 2 = Sleep() fallback. */
static LnvAtomicU32 lnv_time_hires_timer_state_;

void lnv_sleep_ns(int64_t ns)
{
    uint32_t state;
    if (ns <= 0) { Sleep(0); return; }
    state = lnv_atomic_load_u32(&lnv_time_hires_timer_state_, LNV_ORDER_RELAXED);
    if (state != 2u) {
        /* Avoid timeBeginPeriod (mutates system-wide timer tick / power); use per-wait high-res timers. */
        HANDLE timer = CreateWaitableTimerExW(
            NULL, NULL,
            CREATE_WAITABLE_TIMER_MANUAL_RESET | CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
            TIMER_MODIFY_STATE | SYNCHRONIZE);
        if (timer != NULL) {
            LARGE_INTEGER due;
            int64_t ticks_100ns = (ns > (INT64_MAX - 99)) ? (INT64_MAX / 100) : ((ns + 99) / 100);
            if (ticks_100ns < 1) ticks_100ns = 1;
            due.QuadPart = -(LONGLONG)ticks_100ns;
            if (state == 0u) {
                lnv_atomic_store_u32(&lnv_time_hires_timer_state_, 1u, LNV_ORDER_RELAXED);
            }
            if (SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) {
                (void)WaitForSingleObject(timer, INFINITE);
                (void)CloseHandle(timer);
                return;
            }
            (void)CloseHandle(timer);
        } else if (state == 0u && GetLastError() == ERROR_INVALID_PARAMETER) {
            lnv_atomic_store_u32(&lnv_time_hires_timer_state_, 2u, LNV_ORDER_RELAXED);
        }
    }
    Sleep((DWORD)((ns + LNV_NS_PER_MS - 1) / LNV_NS_PER_MS));
}

#else

int64_t lnv_time_now_ns(void)
{
    struct timespec ts;
    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * LNV_NS_PER_SEC + (int64_t)ts.tv_nsec;
}

void lnv_sleep_ns(int64_t ns)
{
    struct timespec req, rem;
    if (ns <= 0) return;
    req.tv_sec = (time_t)(ns / LNV_NS_PER_SEC);
    req.tv_nsec = (long)(ns % LNV_NS_PER_SEC);
    while (nanosleep(&req, &rem) != 0 && errno == EINTR) req = rem;
}

#endif

/* ==== Clock map ========================================================================= */

void lnv_clock_map_init(LnvClockMap *m, double nominal_rate)
{
    memset(m, 0, sizeof(*m));
    m->nominal_rate = nominal_rate;
    m->rate = nominal_rate;
    m->window_ns = 2 * LNV_NS_PER_SEC;
    m->jump_threshold_ns = 2.0 * (double)LNV_NS_PER_MS;
    m->slew_ns = 500 * LNV_NS_PER_MS;
    m->max_rate_dev = 0.005;
    m->max_drift = 0.001;
    m->warmup_samples = 24;
    m->fitted_rate = nominal_rate;
}

void lnv_clock_map_reset(LnvClockMap *m, int64_t h_ns, double x)
{
    m->anchor_h_ns = h_ns;
    m->anchor_x = x;
    m->rate = m->nominal_rate;
    m->generation++;
    m->residual_ns = 0.0;
    m->sample_head_ = 0;
    m->sample_count_ = 0;
    m->sample_h_[0] = h_ns;
    m->sample_x_[0] = x;
    m->sample_head_ = 1;
    m->sample_count_ = 1;
}

double lnv_clock_map_from_h(const LnvClockMap *m, int64_t h_ns)
{
    return m->anchor_x + (double)(h_ns - m->anchor_h_ns) * m->rate;
}

int64_t lnv_clock_map_to_h(const LnvClockMap *m, double x)
{
    double rate = m->rate != 0.0 ? m->rate : m->nominal_rate;
    if (rate == 0.0) return m->anchor_h_ns;
    return m->anchor_h_ns + (int64_t)llround((x - m->anchor_x) / rate);
}

static uint32_t lnv_cm_index_(const LnvClockMap *m, uint32_t i)   /* i-th oldest sample */
{
    return (m->sample_head_ + LNV_CLOCK_MAP_MAX_SAMPLES - m->sample_count_ + i) % LNV_CLOCK_MAP_MAX_SAMPLES;
}

/* Least-squares line x = a + b*(h - h_ref) over samples with use[i] set. The slope is clamped
 * to the physically plausible range nominal * (1 +- max_drift); when clamped, the intercept is
 * refitted for the clamped slope. This keeps early fits (few samples, short span) sane. */
static bool lnv_cm_fit_(const LnvClockMap *m, const bool *use, int64_t h_ref, double *out_a, double *out_b)
{
    double n = 0.0, sh = 0.0, sx = 0.0, shh = 0.0, shx = 0.0, denom, b, lo, hi;
    uint32_t i;
    for (i = 0; i < m->sample_count_; ++i) {
        uint32_t k = lnv_cm_index_(m, i);
        double h, x;
        if (!use[i]) continue;
        h = (double)(m->sample_h_[k] - h_ref);
        x = m->sample_x_[k];
        n += 1.0; sh += h; sx += x; shh += h * h; shx += h * x;
    }
    if (n < 1.0) return false;
    denom = n * shh - sh * sh;
    b = (n >= 2.0 && fabs(denom) > 0.0) ? (n * shx - sh * sx) / denom : m->nominal_rate;
    lo = m->nominal_rate * (1.0 - m->max_drift);
    hi = m->nominal_rate * (1.0 + m->max_drift);
    if (b < lo) b = lo;
    if (b > hi) b = hi;
    *out_b = b;
    *out_a = (sx - b * sh) / n;
    return true;
}

static int lnv_cm_cmp_double_(const void *pa, const void *pb)
{
    double a = *(const double *)pa, b = *(const double *)pb;
    return a < b ? -1 : (a > b ? 1 : 0);
}

void lnv_clock_map_observe(LnvClockMap *m, int64_t h_ns, double x)
{
    bool use[LNV_CLOCK_MAP_MAX_SAMPLES];
    double abs_res[LNV_CLOCK_MAP_MAX_SAMPLES];
    double a, b, mad, limit, fit_x_now, cur_x_now, err_ns, target_x, rate, sq = 0.0;
    uint32_t i, used = 0;

    if (m->sample_count_ == 0) {   /* first observation anchors the mapping */
        lnv_clock_map_reset(m, h_ns, x);
        m->generation--;           /* the first anchor is not a discontinuity */
        return;
    }
    if (h_ns < m->sample_h_[lnv_cm_index_(m, m->sample_count_ - 1u)]) {
        m->rejected_count_++;
        return;
    }

    /* append, dropping samples outside the window or beyond capacity */
    m->sample_h_[m->sample_head_] = h_ns;
    m->sample_x_[m->sample_head_] = x;
    m->sample_head_ = (m->sample_head_ + 1u) % LNV_CLOCK_MAP_MAX_SAMPLES;
    if (m->sample_count_ < LNV_CLOCK_MAP_MAX_SAMPLES) m->sample_count_++;
    while (m->sample_count_ > 2u && h_ns - m->sample_h_[lnv_cm_index_(m, 0)] > m->window_ns) m->sample_count_--;

    /* fit, reject outliers (> 3 * scaled MAD, at least 0.25 ms), refit */
    for (i = 0; i < m->sample_count_; ++i) use[i] = true;
    if (!lnv_cm_fit_(m, use, h_ns, &a, &b)) return;
    if (!(b > 0.0)) return;
    for (i = 0; i < m->sample_count_; ++i) {
        uint32_t k = lnv_cm_index_(m, i);
        double pred = a + b * (double)(m->sample_h_[k] - h_ns);
        abs_res[i] = fabs(m->sample_x_[k] - pred) / b;   /* in ns */
    }
    {
        double sorted[LNV_CLOCK_MAP_MAX_SAMPLES];
        memcpy(sorted, abs_res, sizeof(double) * m->sample_count_);
        qsort(sorted, m->sample_count_, sizeof(double), lnv_cm_cmp_double_);
        mad = sorted[m->sample_count_ / 2u];
    }
    limit = 3.0 * 1.4826 * mad;
    if (limit < 0.25 * (double)LNV_NS_PER_MS) limit = 0.25 * (double)LNV_NS_PER_MS;
    for (i = 0; i < m->sample_count_; ++i) {
        use[i] = abs_res[i] <= limit;
        if (use[i]) used++;
    }
    if (used >= 2u && used < m->sample_count_) {
        double a2, b2;
        if (lnv_cm_fit_(m, use, h_ns, &a2, &b2) && b2 > 0.0) { a = a2; b = b2; }
    }
    for (i = 0; i < m->sample_count_; ++i) {
        if (use[i]) sq += abs_res[i] * abs_res[i];
    }
    m->residual_ns = used > 0 ? sqrt(sq / (double)used) : 0.0;

    m->fitted_rate = b;

    /* a = fitted x at h_ns. Compare with the current mapping at the same instant. */
    fit_x_now = a;
    cur_x_now = lnv_clock_map_from_h(m, h_ns);
    err_ns = (fit_x_now - cur_x_now) / b;
    if (m->sample_count_ < m->warmup_samples) {
        /* Warm-up: too few observations to tell noise from error; follow the fit directly. */
        m->anchor_h_ns = h_ns;
        m->anchor_x = fit_x_now;
        m->rate = b;
        return;
    }
    if (fabs(err_ns) > m->jump_threshold_ns) {
        m->anchor_h_ns = h_ns;
        m->anchor_x = fit_x_now;
        m->rate = b;
        m->generation++;
        return;
    }
    /* Slew: stay continuous at h_ns and aim to meet the fitted line after slew_ns. */
    target_x = fit_x_now + b * (double)m->slew_ns;
    rate = (target_x - cur_x_now) / (double)m->slew_ns;
    if (rate > b * (1.0 + m->max_rate_dev)) rate = b * (1.0 + m->max_rate_dev);
    if (rate < b * (1.0 - m->max_rate_dev)) rate = b * (1.0 - m->max_rate_dev);
    m->anchor_h_ns = h_ns;
    m->anchor_x = cur_x_now;
    m->rate = rate;
}
