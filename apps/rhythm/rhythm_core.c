/*
 * Lunivect Rhythm - original 4K vertical-scrolling rhythm game core implementation (T4-VAL-02).
 * SPDX-License-Identifier: MIT
 */
#include "rhythm_core.h"
#include "lunivect/render2d_text.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef RHYTHM_PI_
#  define RHYTHM_PI_ 3.14159265358979323846
#endif

/* ==== Internal helpers ======================================================================== */

static int64_t rhythm_abs64_(int64_t x)
{
    if (x == INT64_MIN) return INT64_MAX;
    return x < 0 ? -x : x;
}

static void rhythm_copy_str_(char *dst, size_t dst_cap, const char *src)
{
    size_t n;
    if (dst == NULL || dst_cap == 0u) return;
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    n = strlen(src);
    if (n >= dst_cap) n = dst_cap - 1u;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static bool rhythm_valid_text_(const char *s, size_t len)
{
    size_t i;
    if (s == NULL) return false;
    for (i = 0u; i < len; ++i) {
        if (s[i] == '\0') return false;
    }
    return true;
}

static int cmp_i64_(const void *a, const void *b)
{
    int64_t x = *(const int64_t *)a;
    int64_t y = *(const int64_t *)b;
    return (x > y) - (x < y);
}

static int cmp_bpm_(const void *a, const void *b)
{
    const RhythmBpmPoint *x = (const RhythmBpmPoint *)a;
    const RhythmBpmPoint *y = (const RhythmBpmPoint *)b;
    if (x->beat < y->beat) return -1;
    if (x->beat > y->beat) return 1;
    return 0;
}

static int cmp_note_(const void *a, const void *b)
{
    const RhythmNote *x = (const RhythmNote *)a;
    const RhythmNote *y = (const RhythmNote *)b;
    if (x->beat < y->beat) return -1;
    if (x->beat > y->beat) return 1;
    if (x->lane < y->lane) return -1;
    if (x->lane > y->lane) return 1;
    if (x->kind < y->kind) return -1;
    if (x->kind > y->kind) return 1;
    return 0;
}

static bool rhythm_sb_append_(char **buf, size_t *len, size_t *cap, const char *s, size_t slen)
{
    if (*len + slen + 1u > *cap) {
        size_t ncap = (*cap == 0u) ? 4096u : (*cap * 2u);
        char *nb;
        while (ncap < *len + slen + 1u) {
            if (ncap > RHYTHM_MAX_CHART_BYTES) ncap = *len + slen + 1u;
            else ncap *= 2u;
        }
        if (ncap > RHYTHM_MAX_CHART_BYTES + 1u) return false;
        nb = (char *)realloc(*buf, ncap);
        if (nb == NULL) return false;
        *buf = nb;
        *cap = ncap;
    }
    memcpy(*buf + *len, s, slen);
    *len += slen;
    (*buf)[*len] = '\0';
    return true;
}

static bool rhythm_sb_append_cstr_(char **buf, size_t *len, size_t *cap, const char *s)
{
    return rhythm_sb_append_(buf, len, cap, s, strlen(s));
}

/* ==== 1. Pure decoupled timing & judgment math (04-game2d-and-rhythm.md §2–§3) ================ */

RhythmJudgeWindows rhythm_judge_windows_default(void)
{
    RhythmJudgeWindows w;
    w.perfect_ns         =  20 * LNV_NS_PER_MS;
    w.great_ns           =  45 * LNV_NS_PER_MS;
    w.good_ns            =  80 * LNV_NS_PER_MS;
    w.miss_ns            = 120 * LNV_NS_PER_MS;
    w.release_perfect_ns =  30 * LNV_NS_PER_MS;
    w.release_great_ns   =  65 * LNV_NS_PER_MS;
    w.release_good_ns    = 110 * LNV_NS_PER_MS;
    w.release_miss_ns    = 150 * LNV_NS_PER_MS;
    return w;
}

RhythmSessionConfig rhythm_session_config_default(void)
{
    RhythmSessionConfig c;
    memset(&c, 0, sizeof(c));
    c.offline_audio      = false;
    c.autoplay           = false;
    c.track_index        = 0u;
    c.scroll_speed_px_s  = 680.0f;
    c.judge_line_ratio   = 0.84f;
    c.windows            = rhythm_judge_windows_default();
    c.audio_offset_ns    = 0;
    c.visual_offset_ns   = 0;
    c.input_offset_ns    = 0;
    return c;
}

float rhythm_note_y(int64_t note_time_ns, int64_t song_time_ns, int64_t visual_offset_ns,
                    float judge_line_y, float scroll_speed_px_s)
{
    /* Exact formula from docs/multimedia/04-game2d-and-rhythm.md §2:
     *   y = judge_line_y - (note_time - song_time(t_present) - visual_offset) * scroll_speed */
    double dt_s = (double)(note_time_ns - song_time_ns - visual_offset_ns) * 1e-9;
    return (float)((double)judge_line_y - dt_s * (double)scroll_speed_px_s);
}

int64_t rhythm_judge_delta_ns(const LnvAudioPosition *audio_pos, int64_t input_timestamp_ns,
                              int64_t input_offset_ns, int64_t target_time_ns)
{
    /* Exact formula from docs/multimedia/04-game2d-and-rhythm.md §2:
     *   delta = (song_time(input_timestamp) - input_offset) - note_time */
    int64_t song_at_input_ns = (audio_pos != NULL)
        ? lnv_audio_position_at(audio_pos, input_timestamp_ns)
        : input_timestamp_ns;
    return (song_at_input_ns - input_offset_ns) - target_time_ns;
}

RhythmJudgeGrade rhythm_classify_delta(int64_t delta_ns, const RhythmJudgeWindows *w, bool is_release)
{
    int64_t ad = rhythm_abs64_(delta_ns);
    int64_t p_ns, gr_ns, gd_ns, m_ns;
    if (w == NULL) return RHYTHM_GRADE_NONE;
    if (is_release) {
        p_ns  = w->release_perfect_ns;
        gr_ns = w->release_great_ns;
        gd_ns = w->release_good_ns;
        m_ns  = w->release_miss_ns;
    } else {
        p_ns  = w->perfect_ns;
        gr_ns = w->great_ns;
        gd_ns = w->good_ns;
        m_ns  = w->miss_ns;
    }
    if (ad <= p_ns)  return RHYTHM_GRADE_PERFECT;
    if (ad <= gr_ns) return RHYTHM_GRADE_GREAT;
    if (ad <= gd_ns) return RHYTHM_GRADE_GOOD;
    if (ad <= m_ns)  return RHYTHM_GRADE_MISS;
    return RHYTHM_GRADE_NONE;
}

/* ==== 2. Chart data, BPM compiler, 3 built-in original tracks & .lnvchart format ============== */

static LnvResult chart_reserve_bpm_(RhythmChart *c, uint32_t need)
{
    RhythmBpmPoint *nb;
    uint32_t ncap;
    if (need > RHYTHM_MAX_BPM_POINTS) return LNV_ERR_LIMIT_EXCEEDED;
    if (need <= c->bpm_cap) return LNV_OK;
    ncap = c->bpm_cap == 0u ? 8u : c->bpm_cap * 2u;
    if (ncap < need) ncap = need;
    if (ncap > RHYTHM_MAX_BPM_POINTS) ncap = RHYTHM_MAX_BPM_POINTS;
    nb = (RhythmBpmPoint *)realloc(c->bpm_points, (size_t)ncap * sizeof(RhythmBpmPoint));
    if (nb == NULL) return LNV_ERR_OUT_OF_MEMORY;
    c->bpm_points = nb;
    c->bpm_cap = ncap;
    return LNV_OK;
}

static LnvResult chart_reserve_notes_(RhythmChart *c, uint32_t need)
{
    RhythmNote *nn;
    uint32_t ncap;
    if (need > RHYTHM_MAX_NOTES) return LNV_ERR_LIMIT_EXCEEDED;
    if (need <= c->note_cap) return LNV_OK;
    ncap = c->note_cap == 0u ? 64u : c->note_cap * 2u;
    if (ncap < need) ncap = need;
    if (ncap > RHYTHM_MAX_NOTES) ncap = RHYTHM_MAX_NOTES;
    nn = (RhythmNote *)realloc(c->notes, (size_t)ncap * sizeof(RhythmNote));
    if (nn == NULL) return LNV_ERR_OUT_OF_MEMORY;
    c->notes = nn;
    c->note_cap = ncap;
    return LNV_OK;
}

static bool rhythm_parse_u32_strict_(const char *s, uint32_t *out_val)
{
    char *ep = NULL;
    unsigned long long v;
    if (s == NULL || !isdigit((unsigned char)s[0])) return false;
    errno = 0;
    v = strtoull(s, &ep, 10);
    if (errno != 0 || ep == s || *ep != '\0' || v > UINT32_MAX) return false;
    *out_val = (uint32_t)v;
    return true;
}

static bool rhythm_parse_u64_strict_(const char *s, uint64_t max_val, uint64_t *out_val)
{
    char *ep = NULL;
    unsigned long long v;
    if (s == NULL || !isdigit((unsigned char)s[0])) return false;
    errno = 0;
    v = strtoull(s, &ep, 10);
    if (errno != 0 || ep == s || *ep != '\0' || (uint64_t)v > max_val) return false;
    *out_val = (uint64_t)v;
    return true;
}

static bool rhythm_parse_i64_range_(const char *s, int64_t min_v, int64_t max_v, int64_t *out_val)
{
    char *ep = NULL;
    long long v;
    if (s == NULL || s[0] == '\0' || isspace((unsigned char)s[0])) return false;
    errno = 0;
    v = strtoll(s, &ep, 10);
    if (errno != 0 || ep == s || *ep != '\0' || (int64_t)v < min_v || (int64_t)v > max_v) return false;
    *out_val = (int64_t)v;
    return true;
}

static bool rhythm_parse_f64_token_(const char *s, char **out_end, double *out_val)
{
    char *ep = NULL;
    double v;
    if (s == NULL || s[0] == '\0' || isspace((unsigned char)s[0])) return false;
    errno = 0;
    v = strtod(s, &ep);
    if (errno != 0 || ep == s || !isfinite(v)) return false;
    if (out_end != NULL) *out_end = ep;
    *out_val = v;
    return true;
}

static int64_t rhythm_add_sat_ns_(int64_t base_ns, double delta_s)
{
    double delta_ns;
    int64_t add_ns;
    if (!isfinite(delta_s) || delta_s <= 0.0) return base_ns;
    /* Cap delta before llround so conversion never overflows int64_t (no UB). */
    if (delta_s >= 7200.0) return RHYTHM_MAX_DURATION_NS + 1;
    delta_ns = delta_s * 1e9;
    add_ns = (int64_t)llround(delta_ns);
    if (base_ns > RHYTHM_MAX_DURATION_NS - add_ns) return RHYTHM_MAX_DURATION_NS + 1;
    return base_ns + add_ns;
}

static LnvResult chart_push_bpm_(RhythmChart *c, double beat, double bpm)
{
    LnvResult r;
    if (!isfinite(beat) || beat < 0.0 || beat > RHYTHM_MAX_BEAT ||
        !isfinite(bpm) || bpm < 20.0 || bpm > 999.0) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    r = chart_reserve_bpm_(c, c->bpm_count + 1u);
    if (r != LNV_OK) return r;
    c->bpm_points[c->bpm_count].beat = beat;
    c->bpm_points[c->bpm_count].bpm = bpm;
    c->bpm_points[c->bpm_count].time_ns = 0;
    c->bpm_count++;
    return LNV_OK;
}

static LnvResult chart_push_note_(RhythmChart *c, uint8_t lane, double beat, double end_beat)
{
    LnvResult r;
    RhythmNote *n;
    if (lane >= RHYTHM_LANES || !isfinite(beat) || beat < 0.0 || beat > RHYTHM_MAX_BEAT ||
        !isfinite(end_beat) || end_beat < 0.0 || end_beat > RHYTHM_MAX_BEAT) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    r = chart_reserve_notes_(c, c->note_count + 1u);
    if (r != LNV_OK) return r;
    n = &c->notes[c->note_count++];
    n->lane = lane;
    n->beat = beat;
    if (end_beat > beat + 1e-6) {
        n->kind = (uint8_t)RHYTHM_NOTE_HOLD;
        n->end_beat = end_beat;
    } else {
        n->kind = (uint8_t)RHYTHM_NOTE_TAP;
        n->end_beat = beat;
    }
    n->time_ns = 0;
    n->end_time_ns = 0;
    return LNV_OK;
}

void rhythm_chart_destroy(RhythmChart *chart)
{
    if (chart == NULL) return;
    free(chart->bpm_points);
    free(chart->notes);
    memset(chart, 0, sizeof(*chart));
}

LnvResult rhythm_chart_copy(RhythmChart *dst, const RhythmChart *src)
{
    RhythmChart tmp;
    if (dst == NULL || src == NULL) return LNV_ERR_INVALID_ARGUMENT;
    memset(&tmp, 0, sizeof(tmp));
    rhythm_copy_str_(tmp.title, sizeof(tmp.title), src->title);
    rhythm_copy_str_(tmp.artist, sizeof(tmp.artist), src->artist);
    rhythm_copy_str_(tmp.difficulty, sizeof(tmp.difficulty), src->difficulty);
    tmp.audio_seed = src->audio_seed;
    tmp.duration_ns = src->duration_ns;
    tmp.preview_ns = src->preview_ns;
    if (src->bpm_count > 0u) {
        LnvResult r = chart_reserve_bpm_(&tmp, src->bpm_count);
        if (r != LNV_OK) return r;
        memcpy(tmp.bpm_points, src->bpm_points, (size_t)src->bpm_count * sizeof(RhythmBpmPoint));
        tmp.bpm_count = src->bpm_count;
    }
    if (src->note_count > 0u) {
        LnvResult r = chart_reserve_notes_(&tmp, src->note_count);
        if (r != LNV_OK) {
            rhythm_chart_destroy(&tmp);
            return r;
        }
        memcpy(tmp.notes, src->notes, (size_t)src->note_count * sizeof(RhythmNote));
        tmp.note_count = src->note_count;
    }
    rhythm_chart_destroy(dst);
    *dst = tmp;
    return LNV_OK;
}

int64_t rhythm_chart_beat_to_ns(const RhythmChart *chart, double beat)
{
    uint32_t i;
    const RhythmBpmPoint *seg;
    double dt_s;
    int64_t out;
    if (chart == NULL || chart->bpm_count == 0u || !isfinite(beat) || beat <= 0.0) return 0;
    if (beat > RHYTHM_MAX_BEAT) beat = RHYTHM_MAX_BEAT;
    seg = &chart->bpm_points[0];
    for (i = 1u; i < chart->bpm_count; ++i) {
        if (chart->bpm_points[i].beat <= beat + 1e-9) {
            seg = &chart->bpm_points[i];
        } else {
            break;
        }
    }
    dt_s = (beat - seg->beat) * (60.0 / seg->bpm);
    out = rhythm_add_sat_ns_(seg->time_ns, dt_s);
    if (out > RHYTHM_MAX_DURATION_NS) out = RHYTHM_MAX_DURATION_NS;
    return out;
}

double rhythm_chart_bpm_at_ns(const RhythmChart *chart, int64_t time_ns)
{
    uint32_t i;
    double bpm = 120.0;
    if (chart == NULL || chart->bpm_count == 0u) return bpm;
    bpm = chart->bpm_points[0].bpm;
    for (i = 1u; i < chart->bpm_count; ++i) {
        if (chart->bpm_points[i].time_ns <= time_ns) bpm = chart->bpm_points[i].bpm;
        else break;
    }
    return bpm;
}

LnvResult rhythm_chart_compile_times(RhythmChart *chart)
{
    uint32_t i;
    int64_t max_t = 0;
    if (chart == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (chart->bpm_count == 0u) {
        LnvResult r = chart_push_bpm_(chart, 0.0, 120.0);
        if (r != LNV_OK) return r;
    }
    qsort(chart->bpm_points, chart->bpm_count, sizeof(RhythmBpmPoint), cmp_bpm_);
    /* Ensure beat 0 has an anchor. */
    if (chart->bpm_points[0].beat > 1e-9) {
        double first_bpm = chart->bpm_points[0].bpm;
        LnvResult r = chart_reserve_bpm_(chart, chart->bpm_count + 1u);
        if (r != LNV_OK) return r;
        memmove(&chart->bpm_points[1], &chart->bpm_points[0],
                (size_t)chart->bpm_count * sizeof(RhythmBpmPoint));
        chart->bpm_points[0].beat = 0.0;
        chart->bpm_points[0].bpm = first_bpm;
        chart->bpm_points[0].time_ns = 0;
        chart->bpm_count++;
    }
    chart->bpm_points[0].time_ns = 0;
    for (i = 1u; i < chart->bpm_count; ++i) {
        const RhythmBpmPoint *prev = &chart->bpm_points[i - 1u];
        double db = chart->bpm_points[i].beat - prev->beat;
        double dt_s = (db > 0.0) ? (db * (60.0 / prev->bpm)) : 0.0;
        int64_t t_ns = rhythm_add_sat_ns_(prev->time_ns, dt_s);
        if (t_ns > RHYTHM_MAX_DURATION_NS) return LNV_ERR_INVALID_DATA;
        chart->bpm_points[i].time_ns = t_ns;
    }
    if (chart->note_count > 1u) {
        qsort(chart->notes, chart->note_count, sizeof(RhythmNote), cmp_note_);
    }
    for (i = 0u; i < chart->note_count; ++i) {
        RhythmNote *n = &chart->notes[i];
        const RhythmBpmPoint *seg;
        double dt_s;
        int64_t t_ns, end_ns;
        uint32_t j;
        if (!isfinite(n->beat) || n->beat < 0.0 || n->beat > RHYTHM_MAX_BEAT ||
            !isfinite(n->end_beat) || n->end_beat < 0.0 || n->end_beat > RHYTHM_MAX_BEAT) {
            return LNV_ERR_INVALID_DATA;
        }
        seg = &chart->bpm_points[0];
        for (j = 1u; j < chart->bpm_count && chart->bpm_points[j].beat <= n->beat + 1e-9; ++j) {
            seg = &chart->bpm_points[j];
        }
        dt_s = (n->beat - seg->beat) * (60.0 / seg->bpm);
        t_ns = rhythm_add_sat_ns_(seg->time_ns, dt_s);
        if (t_ns > RHYTHM_MAX_DURATION_NS) return LNV_ERR_INVALID_DATA;
        n->time_ns = t_ns;
        if (n->kind == (uint8_t)RHYTHM_NOTE_HOLD && n->end_beat > n->beat + 1e-6) {
            seg = &chart->bpm_points[0];
            for (j = 1u; j < chart->bpm_count && chart->bpm_points[j].beat <= n->end_beat + 1e-9; ++j) {
                seg = &chart->bpm_points[j];
            }
            dt_s = (n->end_beat - seg->beat) * (60.0 / seg->bpm);
            end_ns = rhythm_add_sat_ns_(seg->time_ns, dt_s);
            if (end_ns > RHYTHM_MAX_DURATION_NS) return LNV_ERR_INVALID_DATA;
            n->end_time_ns = end_ns;
        } else {
            n->kind = (uint8_t)RHYTHM_NOTE_TAP;
            n->end_beat = n->beat;
            n->end_time_ns = n->time_ns;
        }
        if (n->end_time_ns > max_t) max_t = n->end_time_ns;
    }
    if (chart->duration_ns < max_t + 2000 * LNV_NS_PER_MS) {
        chart->duration_ns = max_t + 2000 * LNV_NS_PER_MS;
    }
    return LNV_OK;
}

uint32_t rhythm_builtin_track_count(void)
{
    return 3u;
}

LnvResult rhythm_chart_init_builtin(RhythmChart *chart, uint32_t track_index)
{
    LnvResult r = LNV_OK;
    uint32_t b;
    if (chart == NULL || track_index >= 3u) return LNV_ERR_INVALID_ARGUMENT;
    memset(chart, 0, sizeof(*chart));

    if (track_index == 0u) {
        /* Track 0: "Pulse Meridian" — 128 BPM, crisp beginner 4K pattern with taps & holds */
        static const uint8_t pat[16] = { 0, 1, 2, 3, 2, 1, 0, 3, 1, 2, 0, 3, 2, 1, 3, 0 };
        rhythm_copy_str_(chart->title, sizeof(chart->title), "Pulse Meridian");
        rhythm_copy_str_(chart->artist, sizeof(chart->artist), "Lunivect Synth");
        rhythm_copy_str_(chart->difficulty, sizeof(chart->difficulty), "Beginner (128 BPM)");
        chart->audio_seed = 0x1028A4C1u;
        chart->preview_ns = 3000 * LNV_NS_PER_MS;
        r = chart_push_bpm_(chart, 0.0, 128.0);
        if (r != LNV_OK) goto fail;
        for (b = 4u; b < 48u; ++b) {
            uint8_t lane = pat[b % 16u];
            if ((b % 8u) == 6u) {
                r = chart_push_note_(chart, lane, (double)b, (double)b + 0.75);
            } else {
                r = chart_push_note_(chart, lane, (double)b, (double)b);
                if (r == LNV_OK && (b % 4u) == 0u) {
                    r = chart_push_note_(chart, (uint8_t)((lane + 2u) % 4u), (double)b + 0.5, (double)b + 0.5);
                }
            }
            if (r != LNV_OK) goto fail;
        }
    } else if (track_index == 1u) {
        /* Track 1: "Prism Cadence" — 150 BPM -> 175 BPM mid-song BPM shift, chords + holds */
        static const uint8_t seq[8] = { 0, 2, 1, 3, 2, 0, 3, 1 };
        rhythm_copy_str_(chart->title, sizeof(chart->title), "Prism Cadence");
        rhythm_copy_str_(chart->artist, sizeof(chart->artist), "Lunivect Synth");
        rhythm_copy_str_(chart->difficulty, sizeof(chart->difficulty), "Intermediate (150-175 BPM)");
        chart->audio_seed = 0x5A7F3319u;
        chart->preview_ns = 4000 * LNV_NS_PER_MS;
        r = chart_push_bpm_(chart, 0.0, 150.0);
        if (r == LNV_OK) r = chart_push_bpm_(chart, 32.0, 175.0);
        if (r != LNV_OK) goto fail;
        for (b = 4u; b < 60u; ++b) {
            uint8_t l0 = seq[b % 8u];
            uint8_t l1 = (uint8_t)((l0 + 1u) % 4u);
            if ((b % 6u) == 2u) {
                r = chart_push_note_(chart, l0, (double)b, (double)b + 1.0);
                if (r == LNV_OK) r = chart_push_note_(chart, (uint8_t)((l0 + 2u) % 4u), (double)b + 0.5, (double)b + 0.5);
            } else {
                r = chart_push_note_(chart, l0, (double)b, (double)b);
                if (r == LNV_OK) r = chart_push_note_(chart, l1, (double)b + 0.5, (double)b + 0.5);
                if (r == LNV_OK && (b % 4u) == 0u) {
                    r = chart_push_note_(chart, (uint8_t)((l0 + 3u) % 4u), (double)b, (double)b);
                }
            }
            if (r != LNV_OK) goto fail;
        }
    } else {
        /* Track 2: "Hypervector 240" — 180 BPM high-density 16th streams, jacks & dual holds */
        static const uint8_t stream[16] = { 0, 1, 2, 3, 2, 1, 0, 1, 3, 2, 1, 0, 1, 2, 3, 2 };
        rhythm_copy_str_(chart->title, sizeof(chart->title), "Hypervector 240");
        rhythm_copy_str_(chart->artist, sizeof(chart->artist), "Lunivect Synth");
        rhythm_copy_str_(chart->difficulty, sizeof(chart->difficulty), "Advanced (180 BPM)");
        chart->audio_seed = 0x9C4E802Bu;
        chart->preview_ns = 3500 * LNV_NS_PER_MS;
        r = chart_push_bpm_(chart, 0.0, 180.0);
        if (r != LNV_OK) goto fail;
        for (b = 4u; b < 68u; ++b) {
            if ((b % 8u) == 4u) {
                /* Dual hold + center taps (non-overlapping within beat b) */
                r = chart_push_note_(chart, 0u, (double)b, (double)b + 0.75);
                if (r == LNV_OK) r = chart_push_note_(chart, 3u, (double)b, (double)b + 0.75);
                if (r == LNV_OK) r = chart_push_note_(chart, 1u, (double)b + 0.25, (double)b + 0.25);
                if (r == LNV_OK) r = chart_push_note_(chart, 2u, (double)b + 0.50, (double)b + 0.50);
            } else {
                uint32_t sub;
                for (sub = 0u; sub < 4u; ++sub) {
                    uint8_t lane = stream[(b * 4u + sub) % 16u];
                    r = chart_push_note_(chart, lane, (double)b + (double)sub * 0.25,
                                         (double)b + (double)sub * 0.25);
                    if (r != LNV_OK) goto fail;
                }
            }
            if (r != LNV_OK) goto fail;
        }
    }

    r = rhythm_chart_compile_times(chart);
    if (r != LNV_OK) goto fail;
    return LNV_OK;

fail:
    rhythm_chart_destroy(chart);
    return r;
}

LnvResult rhythm_chart_serialize(const RhythmChart *chart, char **out_text, size_t *out_len)
{
    char *buf = NULL;
    size_t len = 0u, cap = 0u;
    char line[512];
    uint32_t i;
    if (chart == NULL || out_text == NULL) return LNV_ERR_INVALID_ARGUMENT;
    *out_text = NULL;
    if (out_len != NULL) *out_len = 0u;

    snprintf(line, sizeof(line),
             "LNVCHART 1\n"
             "title=%s\n"
             "artist=%s\n"
             "difficulty=%s\n"
             "audio_seed=%u\n"
             "preview_ms=%lld\n",
             chart->title, chart->artist, chart->difficulty,
             (unsigned)chart->audio_seed,
             (long long)(chart->preview_ns / LNV_NS_PER_MS));
    if (!rhythm_sb_append_cstr_(&buf, &len, &cap, line)) goto oom;

    for (i = 0u; i < chart->bpm_count; ++i) {
        snprintf(line, sizeof(line), "bpm=%.6f,%.6f\n",
                 chart->bpm_points[i].beat, chart->bpm_points[i].bpm);
        if (!rhythm_sb_append_cstr_(&buf, &len, &cap, line)) goto oom;
    }
    for (i = 0u; i < chart->note_count; ++i) {
        const RhythmNote *n = &chart->notes[i];
        if (n->kind == (uint8_t)RHYTHM_NOTE_HOLD) {
            snprintf(line, sizeof(line), "hold=%u,%.6f,%.6f\n",
                     (unsigned)n->lane, n->beat, n->end_beat);
        } else {
            snprintf(line, sizeof(line), "tap=%u,%.6f\n",
                     (unsigned)n->lane, n->beat);
        }
        if (!rhythm_sb_append_cstr_(&buf, &len, &cap, line)) goto oom;
    }

    *out_text = buf;
    if (out_len != NULL) *out_len = len;
    return LNV_OK;
oom:
    free(buf);
    return LNV_ERR_OUT_OF_MEMORY;
}

LnvResult rhythm_chart_parse(const char *text, size_t len, RhythmChart *out_chart)
{
    RhythmChart c;
    size_t pos = 0u;
    bool saw_header = false;
    LnvResult r = LNV_OK;

    if (text == NULL || out_chart == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (len == 0u || len > RHYTHM_MAX_CHART_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    if (!rhythm_valid_text_(text, len)) return LNV_ERR_INVALID_DATA;

    memset(&c, 0, sizeof(c));
    while (pos < len) {
        size_t start = pos;
        size_t end;
        char line[512];
        size_t lsz;

        while (pos < len && text[pos] != '\n') pos++;
        end = pos;
        if (pos < len && text[pos] == '\n') pos++;
        if (end > start && text[end - 1u] == '\r') end--;

        lsz = end - start;
        if (lsz == 0u) continue;
        if (lsz >= sizeof(line)) {
            r = LNV_ERR_LIMIT_EXCEEDED;
            goto fail;
        }
        memcpy(line, text + start, lsz);
        line[lsz] = '\0';
        if (line[0] == '#') continue;

        if (!saw_header) {
            if (strcmp(line, "LNVCHART 1") != 0) {
                r = LNV_ERR_INVALID_DATA;
                goto fail;
            }
            saw_header = true;
            continue;
        }

        if (strncmp(line, "title=", 6u) == 0) {
            rhythm_copy_str_(c.title, sizeof(c.title), line + 6u);
        } else if (strncmp(line, "artist=", 7u) == 0) {
            rhythm_copy_str_(c.artist, sizeof(c.artist), line + 7u);
        } else if (strncmp(line, "difficulty=", 11u) == 0) {
            rhythm_copy_str_(c.difficulty, sizeof(c.difficulty), line + 11u);
        } else if (strncmp(line, "audio_seed=", 11u) == 0) {
            uint32_t v = 0u;
            if (!rhythm_parse_u32_strict_(line + 11u, &v)) { r = LNV_ERR_INVALID_DATA; goto fail; }
            c.audio_seed = v;
        } else if (strncmp(line, "preview_ms=", 11u) == 0) {
            uint64_t v = 0u;
            if (!rhythm_parse_u64_strict_(line + 11u, 3600000ULL, &v)) { r = LNV_ERR_INVALID_DATA; goto fail; }
            c.preview_ns = (int64_t)v * LNV_NS_PER_MS;
        } else if (strncmp(line, "bpm=", 4u) == 0) {
            char *p1 = NULL, *p2 = NULL;
            double beat = 0.0, bpm = 0.0;
            if (!rhythm_parse_f64_token_(line + 4u, &p1, &beat) || p1 == NULL || *p1 != ',' ||
                !rhythm_parse_f64_token_(p1 + 1, &p2, &bpm) || p2 == NULL || *p2 != '\0' ||
                beat < 0.0 || beat > RHYTHM_MAX_BEAT || bpm < 20.0 || bpm > 999.0) {
                r = LNV_ERR_INVALID_DATA;
                goto fail;
            }
            r = chart_push_bpm_(&c, beat, bpm);
            if (r != LNV_OK) goto fail;
        } else if (strncmp(line, "tap=", 4u) == 0) {
            char *comma = strchr(line + 4u, ',');
            char *p2 = NULL;
            uint32_t lane = 0u;
            double beat = 0.0;
            if (comma == NULL) { r = LNV_ERR_INVALID_DATA; goto fail; }
            *comma = '\0';
            if (!rhythm_parse_u32_strict_(line + 4u, &lane) || lane >= RHYTHM_LANES ||
                !rhythm_parse_f64_token_(comma + 1, &p2, &beat) || p2 == NULL || *p2 != '\0' ||
                beat < 0.0 || beat > RHYTHM_MAX_BEAT) {
                r = LNV_ERR_INVALID_DATA;
                goto fail;
            }
            r = chart_push_note_(&c, (uint8_t)lane, beat, beat);
            if (r != LNV_OK) goto fail;
        } else if (strncmp(line, "hold=", 5u) == 0) {
            char *comma1 = strchr(line + 5u, ',');
            char *p2 = NULL, *p3 = NULL;
            uint32_t lane = 0u;
            double beat = 0.0, end_beat = 0.0;
            if (comma1 == NULL) { r = LNV_ERR_INVALID_DATA; goto fail; }
            *comma1 = '\0';
            if (!rhythm_parse_u32_strict_(line + 5u, &lane) || lane >= RHYTHM_LANES ||
                !rhythm_parse_f64_token_(comma1 + 1, &p2, &beat) || p2 == NULL || *p2 != ',' ||
                !rhythm_parse_f64_token_(p2 + 1, &p3, &end_beat) || p3 == NULL || *p3 != '\0' ||
                beat < 0.0 || beat > RHYTHM_MAX_BEAT ||
                end_beat <= beat + 1e-6 || end_beat > RHYTHM_MAX_BEAT) {
                r = LNV_ERR_INVALID_DATA;
                goto fail;
            }
            r = chart_push_note_(&c, (uint8_t)lane, beat, end_beat);
            if (r != LNV_OK) goto fail;
        } else {
            r = LNV_ERR_INVALID_DATA;
            goto fail;
        }
    }

    if (!saw_header) {
        r = LNV_ERR_INVALID_DATA;
        goto fail;
    }
    r = rhythm_chart_compile_times(&c);
    if (r != LNV_OK) goto fail;
    rhythm_chart_destroy(out_chart);
    *out_chart = c;
    return LNV_OK;

fail:
    rhythm_chart_destroy(&c);
    return r;
}

LnvResult rhythm_chart_save_file(const RhythmChart *chart, const char *path)
{
    char *txt = NULL;
    size_t len = 0u;
    FILE *fp;
    LnvResult r;
    if (chart == NULL || path == NULL || path[0] == '\0') return LNV_ERR_INVALID_ARGUMENT;
    r = rhythm_chart_serialize(chart, &txt, &len);
    if (r != LNV_OK) return r;
    fp = fopen(path, "wb");
    if (fp == NULL) {
        free(txt);
        return LNV_ERR_IO;
    }
    if (len > 0u && fwrite(txt, 1u, len, fp) != len) {
        fclose(fp);
        free(txt);
        return LNV_ERR_IO;
    }
    fclose(fp);
    free(txt);
    return LNV_OK;
}

LnvResult rhythm_chart_load_file(const char *path, RhythmChart *out_chart)
{
    FILE *fp;
    long fsz;
    char *buf;
    LnvResult r;
    if (path == NULL || path[0] == '\0' || out_chart == NULL) return LNV_ERR_INVALID_ARGUMENT;
    fp = fopen(path, "rb");
    if (fp == NULL) return LNV_ERR_NOT_FOUND;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return LNV_ERR_IO; }
    fsz = ftell(fp);
    if (fsz <= 0 || (size_t)fsz > RHYTHM_MAX_CHART_BYTES) {
        fclose(fp);
        return (fsz <= 0) ? LNV_ERR_INVALID_DATA : LNV_ERR_LIMIT_EXCEEDED;
    }
    if (fseek(fp, 0, SEEK_SET) != 0) { fclose(fp); return LNV_ERR_IO; }
    buf = (char *)malloc((size_t)fsz);
    if (buf == NULL) { fclose(fp); return LNV_ERR_OUT_OF_MEMORY; }
    if (fread(buf, 1u, (size_t)fsz, fp) != (size_t)fsz) {
        free(buf);
        fclose(fp);
        return LNV_ERR_IO;
    }
    fclose(fp);
    r = rhythm_chart_parse(buf, (size_t)fsz, out_chart);
    free(buf);
    return r;
}

/* ==== 3. Original procedural PCM synth (music tracks + hit SFX) =============================== */

void rhythm_synth_track_pcm(const RhythmChart *chart, uint64_t start_frame, uint32_t frame_count,
                            float *out_interleaved_f32)
{
    static const double scale_hz[8] = {
        261.63, 293.66, 329.63, 392.00, 440.00, 523.25, 587.33, 659.25
    };
    uint32_t i;
    uint32_t seed = (chart != NULL && chart->audio_seed != 0u) ? chart->audio_seed : 0x12345678u;
    double base_bpm = (chart != NULL && chart->bpm_count > 0u) ? chart->bpm_points[0].bpm : 128.0;

    if (out_interleaved_f32 == NULL || frame_count == 0u) return;

    for (i = 0u; i < frame_count; ++i) {
        uint64_t f = start_frame + (uint64_t)i;
        double t = (double)f / (double)RHYTHM_SAMPLE_RATE;
        int64_t t_ns = (int64_t)llround(t * 1e9);
        double bpm = (chart != NULL) ? rhythm_chart_bpm_at_ns(chart, t_ns) : base_bpm;
        double beat_s = 60.0 / bpm;
        double beat_pos = fmod(t, beat_s) / beat_s;
        uint32_t beat_idx = (uint32_t)(t / beat_s);
        double kick_env = exp(-beat_pos * 12.0);
        double kick_f = 55.0 + 95.0 * exp(-beat_pos * 24.0);
        double kick = sin(2.0 * RHYTHM_PI_ * kick_f * (beat_pos * beat_s)) * kick_env * 0.34;

        uint32_t deg = (beat_idx * 3u + (seed & 7u)) & 7u;
        double lead_hz = scale_hz[deg] * ((seed & 16u) ? 1.0 : 0.75);
        double bass_hz = scale_hz[(beat_idx / 4u + (seed >> 4)) & 3u] * 0.25;
        double env = exp(-beat_pos * 4.5);
        double lead = (sin(2.0 * RHYTHM_PI_ * lead_hz * t) +
                       0.35 * sin(4.0 * RHYTHM_PI_ * lead_hz * t)) * env * 0.16;
        double bass = sin(2.0 * RHYTHM_PI_ * bass_hz * t) * 0.18;

        double hat_pos = fmod(t, beat_s * 0.5) / (beat_s * 0.5);
        uint32_t h = (uint32_t)((f * 1664525u + seed) ^ (f >> 5));
        double noise = ((double)(h & 0xFFFFu) / 32768.0) - 1.0;
        double hat = noise * exp(-hat_pos * 35.0) * 0.06;

        double stereo_pan = 0.18 * sin(2.0 * RHYTHM_PI_ * 0.5 * t);
        double l = kick + bass + lead * (1.0 - stereo_pan) + hat * 0.9;
        double r = kick + bass + lead * (1.0 + stereo_pan) + hat * 1.1;

        if (l > 0.95) l = 0.95;
        if (l < -0.95) l = -0.95;
        if (r > 0.95) r = 0.95;
        if (r < -0.95) r = -0.95;
        out_interleaved_f32[i * 2u + 0u] = (float)l;
        out_interleaved_f32[i * 2u + 1u] = (float)r;
    }
}

void rhythm_synth_sfx_pcm(uint32_t kind, float *out_interleaved_f32, uint32_t frame_count)
{
    uint32_t i;
    if (out_interleaved_f32 == NULL || frame_count == 0u) return;
    for (i = 0u; i < frame_count; ++i) {
        double t = (double)i / (double)RHYTHM_SAMPLE_RATE;
        double s = 0.0;
        if (kind == 0u) {
            /* Crisp percussive tap click */
            s = sin(2.0 * RHYTHM_PI_ * (1320.0 + 480.0 * exp(-t * 90.0)) * t) * exp(-t * 65.0) * 0.45;
        } else if (kind == 1u) {
            /* Hold release harmonic chime */
            s = (sin(2.0 * RHYTHM_PI_ * 880.0 * t) + 0.5 * sin(2.0 * RHYTHM_PI_ * 1760.0 * t)) *
                exp(-t * 42.0) * 0.35;
        } else {
            /* Low dull miss thud */
            s = sin(2.0 * RHYTHM_PI_ * 110.0 * t) * exp(-t * 32.0) * 0.30;
        }
        out_interleaved_f32[i * 2u + 0u] = (float)s;
        out_interleaved_f32[i * 2u + 1u] = (float)s;
    }
}

/* ==== 4. Latency calibration & per-(audio_device, display) persistence ======================== */

void rhythm_calib_session_init(RhythmCalibSession *cs, int64_t start_time_ns)
{
    if (cs == NULL) return;
    memset(cs, 0, sizeof(*cs));
    cs->phase = RHYTHM_CALIB_AUDIO;
    cs->period_ns = 500 * LNV_NS_PER_MS;
    cs->start_time_ns = start_time_ns;
}

LnvResult rhythm_calib_session_record_tap(RhythmCalibSession *cs, int64_t tap_timestamp_ns,
                                          int64_t *out_delta_ns)
{
    int64_t rel, k, target, delta;
    if (cs == NULL || cs->period_ns <= 0) return LNV_ERR_INVALID_ARGUMENT;
    if (cs->sample_count >= RHYTHM_CALIB_TAPS) return LNV_ERR_LIMIT_EXCEEDED;
    rel = tap_timestamp_ns - cs->start_time_ns;
    /* Snap to nearest beat multiple of period_ns. */
    k = (rel >= 0) ? ((rel + cs->period_ns / 2) / cs->period_ns)
                   : ((rel - cs->period_ns / 2) / cs->period_ns);
    target = cs->start_time_ns + k * cs->period_ns;
    delta = tap_timestamp_ns - target;
    cs->samples_ns[cs->sample_count++] = delta;
    if (out_delta_ns != NULL) *out_delta_ns = delta;
    return LNV_OK;
}

bool rhythm_calib_session_finish_phase(RhythmCalibSession *cs, int64_t *out_median_ns)
{
    int64_t sorted[RHYTHM_CALIB_TAPS];
    int64_t med;
    if (cs == NULL || cs->sample_count == 0u) return false;
    memcpy(sorted, cs->samples_ns, (size_t)cs->sample_count * sizeof(int64_t));
    qsort(sorted, cs->sample_count, sizeof(int64_t), cmp_i64_);
    if ((cs->sample_count & 1u) != 0u) {
        med = sorted[cs->sample_count / 2u];
    } else {
        med = (sorted[cs->sample_count / 2u - 1u] + sorted[cs->sample_count / 2u]) / 2;
    }
    if (cs->phase == RHYTHM_CALIB_AUDIO) {
        cs->audio_offset_ns = med;
        cs->audio_done = true;
        cs->phase = RHYTHM_CALIB_VISUAL;
        cs->sample_count = 0u;
    } else {
        cs->visual_offset_ns = med;
        cs->visual_done = true;
    }
    if (out_median_ns != NULL) *out_median_ns = med;
    return true;
}

void rhythm_calib_derive_entry(const RhythmCalibSession *cs, const char *audio_device_id,
                               const char *display_id, int64_t reported_output_latency_ns,
                               RhythmCalibEntry *out_entry)
{
    if (cs == NULL || out_entry == NULL) return;
    memset(out_entry, 0, sizeof(*out_entry));
    rhythm_copy_str_(out_entry->audio_device_id, sizeof(out_entry->audio_device_id),
                     audio_device_id != NULL ? audio_device_id : "default-audio");
    rhythm_copy_str_(out_entry->display_id, sizeof(out_entry->display_id),
                     display_id != NULL ? display_id : "default-display");
    out_entry->audio_offset_ns  = cs->audio_offset_ns + reported_output_latency_ns;
    out_entry->visual_offset_ns = cs->visual_offset_ns;
    /* Input offset derived from audio & visual tap medians (04-game2d-and-rhythm.md §4). */
    out_entry->input_offset_ns  = cs->audio_offset_ns;
    out_entry->audio_samples    = cs->audio_done ? RHYTHM_CALIB_TAPS : 0u;
    out_entry->visual_samples   = cs->visual_done ? RHYTHM_CALIB_TAPS : 0u;
}

void rhythm_calib_store_init(RhythmCalibStore *store)
{
    if (store == NULL) return;
    memset(store, 0, sizeof(*store));
}

bool rhythm_calib_store_lookup(const RhythmCalibStore *store, const char *audio_device_id,
                               const char *display_id, RhythmCalibEntry *out_entry)
{
    uint32_t i;
    if (store == NULL || audio_device_id == NULL || display_id == NULL) return false;
    for (i = 0u; i < store->count; ++i) {
        if (strcmp(store->entries[i].audio_device_id, audio_device_id) == 0 &&
            strcmp(store->entries[i].display_id, display_id) == 0) {
            if (out_entry != NULL) *out_entry = store->entries[i];
            return true;
        }
    }
    return false;
}

LnvResult rhythm_calib_store_upsert(RhythmCalibStore *store, const RhythmCalibEntry *entry)
{
    uint32_t i;
    if (store == NULL || entry == NULL ||
        entry->audio_device_id[0] == '\0' || entry->display_id[0] == '\0') {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    for (i = 0u; i < store->count; ++i) {
        if (strcmp(store->entries[i].audio_device_id, entry->audio_device_id) == 0 &&
            strcmp(store->entries[i].display_id, entry->display_id) == 0) {
            store->entries[i] = *entry;
            return LNV_OK;
        }
    }
    if (store->count >= RHYTHM_MAX_CALIB_ENTRIES) return LNV_ERR_LIMIT_EXCEEDED;
    store->entries[store->count++] = *entry;
    return LNV_OK;
}

LnvResult rhythm_calib_store_serialize(const RhythmCalibStore *store, char **out_text, size_t *out_len)
{
    char *buf = NULL;
    size_t len = 0u, cap = 0u;
    char line[512];
    uint32_t i;
    if (store == NULL || out_text == NULL) return LNV_ERR_INVALID_ARGUMENT;
    *out_text = NULL;
    if (out_len != NULL) *out_len = 0u;
    if (!rhythm_sb_append_cstr_(&buf, &len, &cap, "LNVCALIB 1\n")) goto oom;
    for (i = 0u; i < store->count; ++i) {
        const RhythmCalibEntry *e = &store->entries[i];
        snprintf(line, sizeof(line), "%s|%s|%lld|%lld|%lld|%u|%u\n",
                 e->audio_device_id, e->display_id,
                 (long long)e->audio_offset_ns,
                 (long long)e->visual_offset_ns,
                 (long long)e->input_offset_ns,
                 (unsigned)e->audio_samples,
                 (unsigned)e->visual_samples);
        if (!rhythm_sb_append_cstr_(&buf, &len, &cap, line)) goto oom;
    }
    *out_text = buf;
    if (out_len != NULL) *out_len = len;
    return LNV_OK;
oom:
    free(buf);
    return LNV_ERR_OUT_OF_MEMORY;
}

LnvResult rhythm_calib_store_parse(const char *text, size_t len, RhythmCalibStore *out_store)
{
    RhythmCalibStore st;
    size_t pos = 0u;
    bool saw_header = false;
    if (text == NULL || out_store == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (len == 0u || len > RHYTHM_MAX_CALIB_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    if (!rhythm_valid_text_(text, len)) return LNV_ERR_INVALID_DATA;

    rhythm_calib_store_init(&st);
    while (pos < len) {
        size_t start = pos, end, lsz;
        char line[512];
        while (pos < len && text[pos] != '\n') pos++;
        end = pos;
        if (pos < len && text[pos] == '\n') pos++;
        if (end > start && text[end - 1u] == '\r') end--;
        lsz = end - start;
        if (lsz == 0u) continue;
        if (lsz >= sizeof(line)) return LNV_ERR_LIMIT_EXCEEDED;
        memcpy(line, text + start, lsz);
        line[lsz] = '\0';
        if (line[0] == '#') continue;

        if (!saw_header) {
            if (strcmp(line, "LNVCALIB 1") != 0) return LNV_ERR_INVALID_DATA;
            saw_header = true;
            continue;
        }
        {
            char *fields[7];
            uint32_t fi = 0u;
            char *cur = line;
            int64_t ao = 0, vo = 0, io = 0;
            uint64_t as = 0u, vs = 0u;
            const int64_t max_off = 10LL * 1000000000LL; /* +/- 10 s calibration range */
            RhythmCalibEntry e;
            LnvResult r;
            fields[fi++] = cur;
            while (fi < 7u) {
                char *bar = strchr(cur, '|');
                if (bar == NULL) break;
                *bar = '\0';
                cur = bar + 1;
                fields[fi++] = cur;
            }
            if (fi != 7u || strchr(fields[6], '|') != NULL ||
                fields[0][0] == '\0' || fields[1][0] == '\0') {
                return LNV_ERR_INVALID_DATA;
            }
            if (!rhythm_parse_i64_range_(fields[2], -max_off, max_off, &ao) ||
                !rhythm_parse_i64_range_(fields[3], -max_off, max_off, &vo) ||
                !rhythm_parse_i64_range_(fields[4], -max_off, max_off, &io) ||
                !rhythm_parse_u64_strict_(fields[5], 10000ULL, &as) ||
                !rhythm_parse_u64_strict_(fields[6], 10000ULL, &vs)) {
                return LNV_ERR_INVALID_DATA;
            }
            memset(&e, 0, sizeof(e));
            rhythm_copy_str_(e.audio_device_id, sizeof(e.audio_device_id), fields[0]);
            rhythm_copy_str_(e.display_id, sizeof(e.display_id), fields[1]);
            e.audio_offset_ns = ao;
            e.visual_offset_ns = vo;
            e.input_offset_ns = io;
            e.audio_samples = (uint32_t)as;
            e.visual_samples = (uint32_t)vs;
            r = rhythm_calib_store_upsert(&st, &e);
            if (r != LNV_OK) return r;
        }
    }
    if (!saw_header) return LNV_ERR_INVALID_DATA;
    *out_store = st;
    return LNV_OK;
}

LnvResult rhythm_calib_store_save_file(const RhythmCalibStore *store, const char *path)
{
    char *txt = NULL;
    size_t len = 0u;
    FILE *fp;
    LnvResult r;
    if (store == NULL || path == NULL || path[0] == '\0') return LNV_ERR_INVALID_ARGUMENT;
    r = rhythm_calib_store_serialize(store, &txt, &len);
    if (r != LNV_OK) return r;
    fp = fopen(path, "wb");
    if (fp == NULL) { free(txt); return LNV_ERR_IO; }
    if (len > 0u && fwrite(txt, 1u, len, fp) != len) {
        fclose(fp);
        free(txt);
        return LNV_ERR_IO;
    }
    fclose(fp);
    free(txt);
    return LNV_OK;
}

LnvResult rhythm_calib_store_load_file(const char *path, RhythmCalibStore *out_store)
{
    FILE *fp;
    long fsz;
    char *buf;
    LnvResult r;
    if (path == NULL || path[0] == '\0' || out_store == NULL) return LNV_ERR_INVALID_ARGUMENT;
    fp = fopen(path, "rb");
    if (fp == NULL) return LNV_ERR_NOT_FOUND;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return LNV_ERR_IO; }
    fsz = ftell(fp);
    if (fsz <= 0 || (size_t)fsz > RHYTHM_MAX_CALIB_BYTES) {
        fclose(fp);
        return (fsz <= 0) ? LNV_ERR_INVALID_DATA : LNV_ERR_LIMIT_EXCEEDED;
    }
    if (fseek(fp, 0, SEEK_SET) != 0) { fclose(fp); return LNV_ERR_IO; }
    buf = (char *)malloc((size_t)fsz);
    if (buf == NULL) { fclose(fp); return LNV_ERR_OUT_OF_MEMORY; }
    if (fread(buf, 1u, (size_t)fsz, fp) != (size_t)fsz) {
        free(buf);
        fclose(fp);
        return LNV_ERR_IO;
    }
    fclose(fp);
    r = rhythm_calib_store_parse(buf, (size_t)fsz, out_store);
    free(buf);
    return r;
}

/* ==== 5. Minimal chart editor ================================================================= */

LnvResult rhythm_editor_init(RhythmEditor *ed, const RhythmChart *initial_chart)
{
    LnvResult r;
    if (ed == NULL) return LNV_ERR_INVALID_ARGUMENT;
    memset(ed, 0, sizeof(*ed));
    ed->snap_divisor = 4u;
    ed->selected_note = -1;
    if (initial_chart != NULL) {
        r = rhythm_chart_copy(&ed->chart, initial_chart);
    } else {
        r = rhythm_chart_init_builtin(&ed->chart, 0u);
    }
    if (r != LNV_OK) return r;
    return rhythm_chart_compile_times(&ed->chart);
}

void rhythm_editor_destroy(RhythmEditor *ed)
{
    if (ed == NULL) return;
    rhythm_chart_destroy(&ed->chart);
    memset(ed, 0, sizeof(*ed));
}

LnvResult rhythm_editor_add_note(RhythmEditor *ed, uint8_t lane, double beat, double end_beat,
                                 uint32_t *out_index)
{
    LnvResult r;
    uint32_t i;
    if (ed == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = chart_push_note_(&ed->chart, lane, beat, end_beat);
    if (r != LNV_OK) return r;
    r = rhythm_chart_compile_times(&ed->chart);
    if (r != LNV_OK) return r;
    ed->dirty = true;
    /* Find sorted index of the inserted note. */
    if (out_index != NULL) {
        *out_index = 0u;
        for (i = 0u; i < ed->chart.note_count; ++i) {
            if (ed->chart.notes[i].lane == lane &&
                fabs(ed->chart.notes[i].beat - beat) < 1e-6) {
                *out_index = i;
                break;
            }
        }
    }
    return LNV_OK;
}

LnvResult rhythm_editor_move_note(RhythmEditor *ed, uint32_t index, uint8_t new_lane,
                                  double new_beat, double new_end_beat)
{
    RhythmNote *n;
    if (ed == NULL || index >= ed->chart.note_count || new_lane >= RHYTHM_LANES ||
        !isfinite(new_beat) || new_beat < 0.0 || !isfinite(new_end_beat)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    n = &ed->chart.notes[index];
    n->lane = new_lane;
    n->beat = new_beat;
    if (new_end_beat > new_beat + 1e-6) {
        n->kind = (uint8_t)RHYTHM_NOTE_HOLD;
        n->end_beat = new_end_beat;
    } else {
        n->kind = (uint8_t)RHYTHM_NOTE_TAP;
        n->end_beat = new_beat;
    }
    ed->dirty = true;
    return rhythm_chart_compile_times(&ed->chart);
}

LnvResult rhythm_editor_delete_note(RhythmEditor *ed, uint32_t index)
{
    if (ed == NULL || index >= ed->chart.note_count) return LNV_ERR_INVALID_ARGUMENT;
    if (index + 1u < ed->chart.note_count) {
        memmove(&ed->chart.notes[index], &ed->chart.notes[index + 1u],
                (size_t)(ed->chart.note_count - index - 1u) * sizeof(RhythmNote));
    }
    ed->chart.note_count--;
    if (ed->selected_note == (int32_t)index) ed->selected_note = -1;
    else if (ed->selected_note > (int32_t)index) ed->selected_note--;
    ed->dirty = true;
    return rhythm_chart_compile_times(&ed->chart);
}

LnvResult rhythm_editor_add_bpm(RhythmEditor *ed, double beat, double bpm)
{
    uint32_t i;
    LnvResult r;
    if (ed == NULL || !isfinite(beat) || beat < 0.0 || !isfinite(bpm) || bpm < 20.0 || bpm > 999.0) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    /* Replace existing BPM point at exact same beat if present. */
    for (i = 0u; i < ed->chart.bpm_count; ++i) {
        if (fabs(ed->chart.bpm_points[i].beat - beat) < 1e-6) {
            ed->chart.bpm_points[i].bpm = bpm;
            ed->dirty = true;
            return rhythm_chart_compile_times(&ed->chart);
        }
    }
    r = chart_push_bpm_(&ed->chart, beat, bpm);
    if (r != LNV_OK) return r;
    ed->dirty = true;
    return rhythm_chart_compile_times(&ed->chart);
}

LnvResult rhythm_editor_delete_bpm(RhythmEditor *ed, uint32_t bpm_index)
{
    if (ed == NULL || bpm_index >= ed->chart.bpm_count || ed->chart.bpm_count <= 1u) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (bpm_index + 1u < ed->chart.bpm_count) {
        memmove(&ed->chart.bpm_points[bpm_index], &ed->chart.bpm_points[bpm_index + 1u],
                (size_t)(ed->chart.bpm_count - bpm_index - 1u) * sizeof(RhythmBpmPoint));
    }
    ed->chart.bpm_count--;
    ed->dirty = true;
    return rhythm_chart_compile_times(&ed->chart);
}

/* ==== 6. Gameplay session runtime ============================================================= */

static void rhythm_on_audio_event_(LnvAudioOutput *output, const LnvAudioEvent *ev, void *user)
{
    RhythmSession *s = (RhythmSession *)user;
    LNV_UNUSED(output);
    if (s == NULL || ev == NULL) return;
    if (ev->kind == LNV_AUDIO_EVENT_UNDERRUN && ev->stream.id == s->music_stream.id) {
        if (ev->value > s->underrun_count) s->underrun_count = ev->value;
    }
}

static void rhythm_on_judge_track_(const LnvTimelineTrackEvent *ev, void *user)
{
    RhythmSession *s = (RhythmSession *)user;
    if (s == NULL || ev == NULL) return;
    if (ev->phase == LNV_TIMELINE_TRACK_INACTIVE) {
        if (ev->prop_id == 1u) s->judge_pop_scale = 1.0f;
        else if (ev->prop_id == 2u) s->judge_flash_alpha = 0.0f;
        return;
    }
    if (ev->prop_id == 1u) s->judge_pop_scale = ev->value.v.f32;
    else if (ev->prop_id == 2u) s->judge_flash_alpha = ev->value.v.f32;
}

static void rhythm_sim_step_(int64_t fixed_dt_ns, uint64_t tick_index, void *user)
{
    RhythmSession *s = (RhythmSession *)user;
    float dt_s = (float)((double)fixed_dt_ns * 1e-9);
    uint32_t lane;
    LNV_UNUSED(tick_index);
    if (s == NULL) return;
    for (lane = 0u; lane < RHYTHM_LANES; ++lane) {
        if (s->lane_held[lane]) {
            s->lane_glow[lane] = 1.0f;
        } else {
            s->lane_glow[lane] -= dt_s * 5.5f;
            if (s->lane_glow[lane] < 0.0f) s->lane_glow[lane] = 0.0f;
        }
        if (s->g2d_world != NULL && s->hit_emitters[lane].id != 0u) {
            (void)lnv_g2d_emitter_step(s->g2d_world, s->hit_emitters[lane], fixed_dt_ns);
        }
    }
}

static LnvResult rhythm_build_judge_storyboard_(LnvContext *ctx, LnvStoryboard **out_sb)
{
    LnvStoryboardBuilder *b = NULL;
    LnvTimelineTrackDesc td;
    LnvResult r;
    r = lnv_storyboard_builder_create(ctx, NULL, &b);
    if (r != LNV_OK) return r;

    /* Track 0 (prop_id=1): judgment text pop scale 1.35 -> 1.00 over 140 ms */
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.parent_group = LNV_TIMELINE_GROUP_ROOT;
    td.target_slot = 0u;
    td.prop_id = 1u;
    td.from = lnv_anim_value_f32(1.35f);
    td.to = lnv_anim_value_f32(1.0f);
    td.duration_ns = 140 * LNV_NS_PER_MS;
    td.easing = lnv_easing_preset(LNV_EASE_DECELERATE);
    td.fill_mode = LNV_ANIM_FILL_BOTH;
    td.speed = 1.0f;
    r = lnv_storyboard_builder_add_track(b, &td, NULL);
    if (r != LNV_OK) { lnv_storyboard_builder_destroy(b); return r; }

    /* Track 1 (prop_id=2): judgment flash alpha 1.0 -> 0.0 over 380 ms */
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.parent_group = LNV_TIMELINE_GROUP_ROOT;
    td.target_slot = 0u;
    td.prop_id = 2u;
    td.from = lnv_anim_value_f32(1.0f);
    td.to = lnv_anim_value_f32(0.0f);
    td.duration_ns = 380 * LNV_NS_PER_MS;
    td.easing = lnv_easing_preset(LNV_EASE_EASE_OUT);
    td.fill_mode = LNV_ANIM_FILL_BOTH;
    td.speed = 1.0f;
    r = lnv_storyboard_builder_add_track(b, &td, NULL);
    if (r != LNV_OK) { lnv_storyboard_builder_destroy(b); return r; }

    r = lnv_storyboard_builder_build(b, out_sb);
    lnv_storyboard_builder_destroy(b);
    return r;
}

static void rhythm_record_grade_(RhythmSession *s, uint32_t note_index, uint8_t lane,
                                 bool is_release, RhythmJudgeGrade grade, int64_t delta_ns)
{
    if (s == NULL || grade == RHYTHM_GRADE_NONE) return;
    switch (grade) {
    case RHYTHM_GRADE_PERFECT:
        s->stats.perfect++;
        s->stats.combo++;
        s->stats.score += 300u + (uint64_t)s->stats.combo * 2u;
        break;
    case RHYTHM_GRADE_GREAT:
        s->stats.great++;
        s->stats.combo++;
        s->stats.score += 200u + (uint64_t)s->stats.combo;
        break;
    case RHYTHM_GRADE_GOOD:
        s->stats.good++;
        s->stats.combo++;
        s->stats.score += 100u;
        break;
    case RHYTHM_GRADE_MISS:
        s->stats.miss++;
        s->stats.combo = 0u;
        break;
    default:
        break;
    }
    if (s->stats.combo > s->stats.max_combo) s->stats.max_combo = s->stats.combo;
    if (grade != RHYTHM_GRADE_MISS) {
        if (is_release) s->stats.hold_tail_hits++;
        else if (note_index < s->chart.note_count &&
                 s->chart.notes[note_index].kind == (uint8_t)RHYTHM_NOTE_HOLD) {
            s->stats.hold_head_hits++;
        }
    }
    s->stats.total_judgments++;
    if (s->record_count < s->record_cap) {
        RhythmJudgeRecord *rec = &s->records[s->record_count++];
        rec->note_index = note_index;
        rec->lane = lane;
        rec->is_release = is_release;
        rec->grade = grade;
        rec->delta_ns = delta_ns;
        rec->song_time_ns = s->song_time_ns;
    }
    s->last_judge_grade = grade;
    s->last_judge_delta_ns = delta_ns;
    s->last_judge_song_ns = s->song_time_ns;

    /* Trigger zero-alloc particle burst + procedural hit SFX. */
    if (lane < RHYTHM_LANES) {
        if (grade != RHYTHM_GRADE_MISS && s->g2d_world != NULL && s->hit_emitters[lane].id != 0u) {
            uint32_t burst = (grade == RHYTHM_GRADE_PERFECT) ? 14u : 8u;
            (void)lnv_g2d_emitter_burst(s->g2d_world, s->hit_emitters[lane], burst);
        }
        if (s->sfx_pool != NULL) {
            float pan = -0.6f + 0.4f * (float)lane;
            LnvG2dSfx sfx = (grade == RHYTHM_GRADE_MISS)
                ? s->sfx_miss
                : (is_release ? s->sfx_release : s->sfx_tap);
            if (sfx.id != 0u) (void)lnv_g2d_sfx_play(s->sfx_pool, sfx, 0.55f, pan);
        }
    }
}

static LnvResult rhythm_alloc_runtime_arrays_(RhythmSession *s)
{
    uint32_t need_notes = s->chart.note_count > 0u ? s->chart.note_count : 1u;
    uint32_t need_recs = need_notes * 2u + 16u;
    if (need_notes > s->note_rt_cap) {
        RhythmNoteRuntime *nr = (RhythmNoteRuntime *)realloc(
            s->note_rt, (size_t)need_notes * sizeof(RhythmNoteRuntime));
        if (nr == NULL) return LNV_ERR_OUT_OF_MEMORY;
        s->note_rt = nr;
        s->note_rt_cap = need_notes;
    }
    if (need_recs > s->record_cap) {
        RhythmJudgeRecord *rr = (RhythmJudgeRecord *)realloc(
            s->records, (size_t)need_recs * sizeof(RhythmJudgeRecord));
        int64_t *as;
        if (rr == NULL) return LNV_ERR_OUT_OF_MEMORY;
        s->records = rr;
        as = (int64_t *)realloc(s->abs_err_scratch, (size_t)need_recs * sizeof(int64_t));
        if (as == NULL) return LNV_ERR_OUT_OF_MEMORY;
        s->abs_err_scratch = as;
        s->record_cap = need_recs;
    }
    memset(s->note_rt, 0, (size_t)need_notes * sizeof(RhythmNoteRuntime));
    s->record_count = 0u;
    memset(&s->stats, 0, sizeof(s->stats));
    return LNV_OK;
}

LnvResult rhythm_session_init(LnvContext *ctx, LnvRender2D *r2d_opt,
                              const RhythmSessionConfig *cfg,
                              const RhythmChart *custom_chart_opt, RhythmSession *out_session)
{
    static const LnvColor8 lane_colors[RHYTHM_LANES] = {
        {  56u, 224u, 240u, 255u }, /* cyan */
        { 130u, 244u, 172u, 255u }, /* mint */
        { 252u, 198u,  76u, 255u }, /* amber */
        { 248u, 110u, 152u, 255u }  /* coral */
    };
    static const uint32_t primary_keys[RHYTHM_LANES] = {
        RHYTHM_SCANCODE_D, RHYTHM_SCANCODE_F, RHYTHM_SCANCODE_J, RHYTHM_SCANCODE_K
    };
    static const uint32_t alt_keys[RHYTHM_LANES] = {
        LNV_SCANCODE_LEFT, LNV_SCANCODE_DOWN, LNV_SCANCODE_UP, LNV_SCANCODE_RIGHT
    };
    RhythmSession s;
    LnvResult r;
    LnvAudioEngineDesc aed = lnv_audio_engine_desc_default();
    LnvAudioOutputDesc aod = lnv_audio_output_desc_default();
    LnvAudioStreamDesc asd = lnv_audio_stream_desc_default();
    LnvG2dLoopDesc ldesc;
    LnvTimelineDesc tld;
    uint32_t lane;

    if (ctx == NULL || out_session == NULL) return LNV_ERR_INVALID_ARGUMENT;
    memset(&s, 0, sizeof(s));
    s.ctx = ctx;
    s.cfg = (cfg != NULL) ? *cfg : rhythm_session_config_default();
    s.mode = s.cfg.autoplay ? RHYTHM_MODE_AUTOPLAY : RHYTHM_MODE_PLAY;
    s.judge_pop_scale = 1.0f;
    s.last_judge_song_ns = -1000 * LNV_NS_PER_MS;

    if (custom_chart_opt != NULL) {
        r = rhythm_chart_copy(&s.chart, custom_chart_opt);
        if (r == LNV_OK) r = rhythm_chart_compile_times(&s.chart);
    } else {
        r = rhythm_chart_init_builtin(&s.chart, s.cfg.track_index % rhythm_builtin_track_count());
    }
    if (r != LNV_OK) goto fail;

    r = rhythm_alloc_runtime_arrays_(&s);
    if (r != LNV_OK) goto fail;

    /* 1. Audio engine + output + music stream + 2D SFX pool */
    if (s.cfg.offline_audio) aed.flags |= LNV_AUDIO_ENGINE_OFFLINE;
    r = lnv_audio_engine_create(ctx, &aed, &s.audio_engine);
    if (r != LNV_OK) goto fail;

    aod.mode = s.cfg.offline_audio ? LNV_AUDIO_MODE_STANDARD : LNV_AUDIO_MODE_LOW_LATENCY;
    aod.allow_exclusive_fallback = true;
    aod.disconnect_policy = LNV_AUDIO_ON_DISCONNECT_SWITCH_TO_DEFAULT;
    aod.spec.format = LNV_AUDIO_FMT_F32;
    aod.spec.sample_rate = RHYTHM_SAMPLE_RATE;
    aod.spec.channels = RHYTHM_CHANNELS;
    aod.on_event = rhythm_on_audio_event_;
    aod.user = out_session; /* bound to final caller-owned address before play() */
    r = lnv_audio_output_open(s.audio_engine, &aod, &s.audio_out);
    if (r != LNV_OK && !s.cfg.offline_audio) {
        /* Fallback to STANDARD shared mode on hosts without low-latency exclusive audio. */
        aod.mode = LNV_AUDIO_MODE_STANDARD;
        r = lnv_audio_output_open(s.audio_engine, &aod, &s.audio_out);
    }
    if (r != LNV_OK) goto fail;

    asd.source_spec.format = LNV_AUDIO_FMT_F32;
    asd.source_spec.sample_rate = RHYTHM_SAMPLE_RATE;
    asd.source_spec.channels = RHYTHM_CHANNELS;
    asd.ring_capacity_frames = RHYTHM_SAMPLE_RATE / 2u; /* 500 ms lock-free SPSC ring -> 0 underruns */
    asd.initial_gain = 0.85f;
    r = lnv_audio_stream_create(s.audio_out, &asd, &s.music_stream);
    if (r != LNV_OK) goto fail;

    r = lnv_g2d_sfx_pool_create(ctx, s.audio_out, 16u, &s.sfx_pool);
    if (r != LNV_OK) goto fail;
    {
        float sfx_pcm[2400u * RHYTHM_CHANNELS];
        LnvAudioSpec ss;
        memset(&ss, 0, sizeof(ss));
        ss.format = LNV_AUDIO_FMT_F32;
        ss.sample_rate = RHYTHM_SAMPLE_RATE;
        ss.channels = RHYTHM_CHANNELS;
        rhythm_synth_sfx_pcm(0u, sfx_pcm, 1920u);
        r = lnv_g2d_sfx_load_pcm(s.sfx_pool, &ss, sfx_pcm, 1920u, &s.sfx_tap);
        if (r != LNV_OK) goto fail;
        rhythm_synth_sfx_pcm(1u, sfx_pcm, 2400u);
        r = lnv_g2d_sfx_load_pcm(s.sfx_pool, &ss, sfx_pcm, 2400u, &s.sfx_release);
        if (r != LNV_OK) goto fail;
        rhythm_synth_sfx_pcm(2u, sfx_pcm, 2400u);
        r = lnv_g2d_sfx_load_pcm(s.sfx_pool, &ss, sfx_pcm, 2400u, &s.sfx_miss);
        if (r != LNV_OK) goto fail;
    }

    /* 2. Game2D fixed-step loop (240 Hz sim for visual particles/glows), input, world & emitters */
    memset(&ldesc, 0, sizeof(ldesc));
    ldesc.size = (uint32_t)sizeof(ldesc);
    ldesc.fixed_dt_ns = 4166667; /* 240 Hz visual simulation */
    ldesc.max_frame_dt_ns = 100 * LNV_NS_PER_MS;
    ldesc.max_steps_per_frame = 8u;
    r = lnv_g2d_loop_init(&s.sim_loop, &ldesc);
    if (r != LNV_OK) goto fail;

    r = lnv_g2d_input_create(ctx, &s.input);
    if (r != LNV_OK) goto fail;
    for (lane = 0u; lane < RHYTHM_LANES; ++lane) {
        LnvG2dBinding b0 = { LNV_G2D_BIND_SCANCODE, primary_keys[lane] };
        LnvG2dBinding b1 = { LNV_G2D_BIND_SCANCODE, alt_keys[lane] };
        r = lnv_g2d_input_bind(s.input, lane, b0);
        if (r == LNV_OK) r = lnv_g2d_input_bind(s.input, lane, b1);
        if (r != LNV_OK) goto fail;
    }

    if (r2d_opt != NULL) {
        r = lnv_g2d_world_create(ctx, r2d_opt, &s.g2d_world);
        if (r != LNV_OK) goto fail;
        for (lane = 0u; lane < RHYTHM_LANES; ++lane) {
            LnvG2dEmitterDesc ed;
            memset(&ed, 0, sizeof(ed));
            ed.size = (uint32_t)sizeof(ed);
            ed.max_particles = 96u;
            ed.seed = 0x7700u + (uint64_t)lane * 131u;
            ed.blend = LNV_CANVAS_BLEND_ADD;
            ed.world_space = true;
            ed.rate_per_sec = 0.0f;
            ed.life_min_s = 0.16f;
            ed.life_max_s = 0.34f;
            ed.speed_min = 90.0f;
            ed.speed_max = 260.0f;
            ed.angle_rad = -1.5707963f; /* upward burst */
            ed.spread_rad = 1.6f;
            ed.gravity = lnv_vec2(0.0f, 380.0f);
            ed.drag = 0.08f;
            ed.size_start = 8.0f;
            ed.size_end = 1.5f;
            ed.color_start = lane_colors[lane];
            ed.color_end = lnv_color8(lane_colors[lane].r, lane_colors[lane].g, lane_colors[lane].b, 0u);
            r = lnv_g2d_emitter_create(s.g2d_world, &ed, &s.hit_emitters[lane]);
            if (r != LNV_OK) goto fail;
        }
    }

    /* 3. Animation driver + EXTERNAL_SYNC judgment feedback storyboard */
    r = lnv_anim_driver_create(ctx, NULL, &s.anim_driver);
    if (r != LNV_OK) goto fail;
    r = rhythm_build_judge_storyboard_(ctx, &s.judge_sb);
    if (r != LNV_OK) goto fail;

    *out_session = s;

    memset(&tld, 0, sizeof(tld));
    tld.size = (uint32_t)sizeof(tld);
    tld.flags = LNV_TIMELINE_EXTERNAL_SYNC;
    tld.speed = 1.0f;
    tld.on_track_update = rhythm_on_judge_track_;
    tld.user = out_session;
    r = lnv_timeline_create(out_session->anim_driver, out_session->judge_sb, &tld, &out_session->judge_tl);
    if (r != LNV_OK) {
        rhythm_session_destroy(out_session);
        return r;
    }

    r = rhythm_session_restart(out_session, 0);
    if (r != LNV_OK) {
        rhythm_session_destroy(out_session);
        return r;
    }
    return LNV_OK;

fail:
    rhythm_session_destroy(&s);
    memset(out_session, 0, sizeof(*out_session));
    return r;
}

void rhythm_session_destroy(RhythmSession *s)
{
    uint32_t lane;
    if (s == NULL) return;
    if (s->anim_driver != NULL) {
        if (s->judge_tl.id != 0u) lnv_timeline_destroy(s->anim_driver, s->judge_tl);
        lnv_anim_driver_destroy(s->anim_driver);
    }
    if (s->judge_sb != NULL) lnv_storyboard_release(s->judge_sb);
    if (s->g2d_world != NULL) {
        for (lane = 0u; lane < RHYTHM_LANES; ++lane) {
            if (s->hit_emitters[lane].id != 0u) lnv_g2d_emitter_destroy(s->g2d_world, s->hit_emitters[lane]);
        }
        lnv_g2d_world_destroy(s->g2d_world);
    }
    if (s->input != NULL) lnv_g2d_input_destroy(s->input);
    if (s->sfx_pool != NULL) {
        lnv_g2d_sfx_destroy(s->sfx_pool, s->sfx_tap);
        lnv_g2d_sfx_destroy(s->sfx_pool, s->sfx_release);
        lnv_g2d_sfx_destroy(s->sfx_pool, s->sfx_miss);
        lnv_g2d_sfx_pool_destroy(s->sfx_pool);
    }
    if (s->audio_out != NULL) {
        if (s->music_stream.id != 0u) lnv_audio_stream_destroy(s->audio_out, s->music_stream);
        lnv_audio_output_close(s->audio_out);
    }
    if (s->audio_engine != NULL) lnv_audio_engine_destroy(s->audio_engine);
    rhythm_chart_destroy(&s->chart);
    free(s->note_rt);
    free(s->records);
    free(s->abs_err_scratch);
    memset(s, 0, sizeof(*s));
}

LnvResult rhythm_session_restart(RhythmSession *s, int64_t start_ns)
{
    LnvResult r;
    uint32_t i;
    if (s == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (start_ns < 0) start_ns = 0;
    r = rhythm_alloc_runtime_arrays_(s);
    if (r != LNV_OK) return r;
    s->underrun_count = 0u;
    s->music_eos_marked = false;
    s->song_time_ns = start_ns;
    s->last_judge_song_ns = start_ns - 1000 * LNV_NS_PER_MS;
    s->last_judge_grade = RHYTHM_GRADE_NONE;
    s->last_judge_delta_ns = 0;
    s->judge_pop_scale = 1.0f;
    s->judge_flash_alpha = 0.0f;
    memset(s->lane_glow, 0, sizeof(s->lane_glow));
    memset(s->lane_held, 0, sizeof(s->lane_held));

    s->synth_frame_cursor = (uint64_t)llround(((double)start_ns * 1e-9) * (double)RHYTHM_SAMPLE_RATE);
    s->total_song_frames = (uint64_t)llround(((double)s->chart.duration_ns * 1e-9) * (double)RHYTHM_SAMPLE_RATE);
    if (s->total_song_frames < RHYTHM_SAMPLE_RATE) s->total_song_frames = RHYTHM_SAMPLE_RATE;

    /* Mark notes strictly before start_ns as already passed when previewing mid-song. */
    for (i = 0u; i < s->chart.note_count; ++i) {
        if (s->chart.notes[i].end_time_ns < start_ns) {
            s->note_rt[i].head_state = 1u;
            s->note_rt[i].tail_state = 2u;
        }
    }

    if (s->audio_out != NULL && s->music_stream.id != 0u) {
        r = lnv_audio_stream_seek_reset(s->audio_out, s->music_stream, start_ns);
        if (r != LNV_OK) return r;
        r = rhythm_session_feed_audio(s);
        if (r != LNV_OK) return r;
        r = lnv_audio_stream_play(s->audio_out, s->music_stream);
        if (r != LNV_OK) return r;
        (void)lnv_audio_stream_position(s->audio_out, s->music_stream, &s->audio_pos);
    }
    return LNV_OK;
}

/* Replace the session's chart with an already validated one (takes ownership of *incoming). On failure
 * the previous chart stays in place: runtime arrays only ever grow, so they still cover it. */
static LnvResult rhythm_session_adopt_chart_(RhythmSession *s, RhythmChart *incoming)
{
    RhythmChart old = s->chart;
    LnvResult r;
    s->chart = *incoming;
    memset(incoming, 0, sizeof(*incoming));
    r = rhythm_session_restart(s, 0);
    if (r != LNV_OK) {
        RhythmChart failed = s->chart;
        s->chart = old;
        rhythm_chart_destroy(&failed);
        return r;
    }
    rhythm_chart_destroy(&old);
    return LNV_OK;
}

LnvResult rhythm_session_load_track(RhythmSession *s, uint32_t track_index)
{
    RhythmChart c;
    LnvResult r;
    if (s == NULL || track_index >= rhythm_builtin_track_count()) return LNV_ERR_INVALID_ARGUMENT;
    r = rhythm_chart_init_builtin(&c, track_index);
    if (r != LNV_OK) return r;
    r = rhythm_session_adopt_chart_(s, &c);
    if (r == LNV_OK) s->cfg.track_index = track_index;
    return r;
}

LnvResult rhythm_session_load_chart(RhythmSession *s, const RhythmChart *chart)
{
    RhythmChart tmp;
    LnvResult r;
    if (s == NULL || chart == NULL) return LNV_ERR_INVALID_ARGUMENT;
    /* Validate on a copy first: overwriting s->chart before compile_times succeeded left a chart larger
     * than the runtime arrays when validation failed. */
    memset(&tmp, 0, sizeof(tmp));
    r = rhythm_chart_copy(&tmp, chart);
    if (r == LNV_OK) r = rhythm_chart_compile_times(&tmp);
    if (r != LNV_OK) {
        rhythm_chart_destroy(&tmp);
        return r;
    }
    return rhythm_session_adopt_chart_(s, &tmp);
}

LnvResult rhythm_session_feed_audio(RhythmSession *s)
{
    uint32_t writable;
    if (s == NULL || s->audio_out == NULL || s->music_stream.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    if (s->music_eos_marked) return LNV_OK;

    writable = lnv_audio_stream_writable_frames(s->audio_out, s->music_stream);
    while (writable > 0u && s->synth_frame_cursor < s->total_song_frames) {
        uint64_t rem = s->total_song_frames - s->synth_frame_cursor;
        uint32_t chunk = writable;
        uint32_t written = 0u;
        LnvResult r;
        if (chunk > 2048u) chunk = 2048u;
        if ((uint64_t)chunk > rem) chunk = (uint32_t)rem;
        rhythm_synth_track_pcm(&s->chart, s->synth_frame_cursor, chunk, s->synth_buf);
        r = lnv_audio_stream_write_pcm(s->audio_out, s->music_stream, s->synth_buf, chunk, &written);
        if (r != LNV_OK) return r;
        s->synth_frame_cursor += (uint64_t)written;
        if (written == 0u) break;
        writable = lnv_audio_stream_writable_frames(s->audio_out, s->music_stream);
    }
    if (s->synth_frame_cursor >= s->total_song_frames && !s->music_eos_marked) {
        LnvResult r = lnv_audio_stream_mark_eos(s->audio_out, s->music_stream);
        if (r != LNV_OK) return r;
        s->music_eos_marked = true;
    }
    return LNV_OK;
}

LnvResult rhythm_session_step_offline_audio(RhythmSession *s, uint32_t frames, int64_t host_time_ns)
{
    float scratch[1024u * RHYTHM_CHANNELS];
    uint32_t left = frames;
    LnvResult r;
    if (s == NULL || !s->cfg.offline_audio || s->audio_out == NULL) return LNV_ERR_PRECONDITION;

    while (left > 0u) {
        uint32_t chunk = left > 1024u ? 1024u : left;
        r = rhythm_session_feed_audio(s);
        if (r != LNV_OK) return r;
        r = lnv_audio_output_render_offline(s->audio_out, scratch, chunk);
        if (r != LNV_OK) return r;
        left -= chunk;
    }
    (void)lnv_audio_output_poll(s->audio_out);
    r = lnv_audio_stream_position(s->audio_out, s->music_stream, &s->audio_pos);
    if (r != LNV_OK) return r;
    LNV_UNUSED(host_time_ns);
    if (s->audio_pos.underrun_count > s->underrun_count) {
        s->underrun_count = s->audio_pos.underrun_count;
    }
    s->stats.underrun_count = s->underrun_count;
    return LNV_OK;
}

RhythmJudgeGrade rhythm_session_judge_edge(RhythmSession *s, uint8_t lane, bool pressed,
                                           int64_t input_timestamp_ns,
                                           const LnvAudioPosition *pos_override)
{
    const LnvAudioPosition *pos;
    uint32_t i;
    if (s == NULL || lane >= RHYTHM_LANES) return RHYTHM_GRADE_NONE;
    pos = (pos_override != NULL) ? pos_override : &s->audio_pos;
    s->lane_held[lane] = pressed;

    if (pressed) {
        /* Find earliest pending note in `lane` whose head falls within miss_ns. */
        uint32_t best = UINT32_MAX;
        int64_t best_delta = 0;
        for (i = 0u; i < s->chart.note_count; ++i) {
            const RhythmNote *n = &s->chart.notes[i];
            int64_t delta;
            if (n->lane != lane || s->note_rt[i].head_state != 0u) continue;
            delta = rhythm_judge_delta_ns(pos, input_timestamp_ns, s->cfg.input_offset_ns, n->time_ns);
            if (rhythm_abs64_(delta) <= s->cfg.windows.miss_ns) {
                best = i;
                best_delta = delta;
                break;
            }
            if (delta < -s->cfg.windows.miss_ns) break; /* sorted by time */
        }
        if (best != UINT32_MAX) {
            RhythmJudgeGrade g = rhythm_classify_delta(best_delta, &s->cfg.windows, false);
            if (g != RHYTHM_GRADE_NONE) {
                s->note_rt[best].head_state = (g == RHYTHM_GRADE_MISS) ? 2u : 1u;
                if (s->chart.notes[best].kind == (uint8_t)RHYTHM_NOTE_HOLD) {
                    s->note_rt[best].tail_state = (g == RHYTHM_GRADE_MISS) ? 3u : 1u;
                }
                rhythm_record_grade_(s, best, lane, false, g, best_delta);
                return g;
            }
        }
        return RHYTHM_GRADE_NONE;
    }

    /* Release edge: independently judge any active HOLD note in `lane` (tail_state == 1). */
    for (i = 0u; i < s->chart.note_count; ++i) {
        const RhythmNote *n = &s->chart.notes[i];
        int64_t delta;
        RhythmJudgeGrade g;
        if (n->lane != lane || n->kind != (uint8_t)RHYTHM_NOTE_HOLD || s->note_rt[i].tail_state != 1u) {
            continue;
        }
        delta = rhythm_judge_delta_ns(pos, input_timestamp_ns, s->cfg.input_offset_ns, n->end_time_ns);
        g = rhythm_classify_delta(delta, &s->cfg.windows, true);
        if (g == RHYTHM_GRADE_NONE) {
            /* Released too early before release_miss_ns window -> tail miss! */
            g = RHYTHM_GRADE_MISS;
        }
        s->note_rt[i].tail_state = (g == RHYTHM_GRADE_MISS) ? 3u : 2u;
        rhythm_record_grade_(s, i, lane, true, g, delta);
        return g;
    }
    return RHYTHM_GRADE_NONE;
}

LnvResult rhythm_session_update(RhythmSession *s, int64_t now_h_ns, int64_t t_present_ns)
{
    uint32_t lane, i;
    LnvResult r;
    if (s == NULL) return LNV_ERR_INVALID_ARGUMENT;

    if (!s->cfg.offline_audio && s->audio_out != NULL) {
        (void)lnv_audio_output_poll(s->audio_out);
        r = rhythm_session_feed_audio(s);
        if (r != LNV_OK) return r;
        (void)lnv_audio_stream_position(s->audio_out, s->music_stream, &s->audio_pos);
    }

    s->last_present_ns = t_present_ns;
    s->song_time_ns = lnv_audio_position_at(&s->audio_pos, t_present_ns);
    if (s->audio_pos.underrun_count > s->underrun_count) {
        s->underrun_count = s->audio_pos.underrun_count;
    }
    s->stats.underrun_count = s->underrun_count;

    if (s->mode == RHYTHM_MODE_AUTOPLAY) {
        /* Autoplay: trigger exact head & tail hits as song_time_ns crosses note timestamps. */
        for (i = 0u; i < s->chart.note_count; ++i) {
            const RhythmNote *n = &s->chart.notes[i];
            if (s->note_rt[i].head_state == 0u && s->song_time_ns >= n->time_ns) {
                s->note_rt[i].head_state = 1u;
                s->lane_held[n->lane] = (n->kind == (uint8_t)RHYTHM_NOTE_HOLD);
                s->lane_glow[n->lane] = 1.0f;
                if (n->kind == (uint8_t)RHYTHM_NOTE_HOLD) s->note_rt[i].tail_state = 1u;
                rhythm_record_grade_(s, i, n->lane, false, RHYTHM_GRADE_PERFECT, 0);
            }
            if (n->kind == (uint8_t)RHYTHM_NOTE_HOLD && s->note_rt[i].tail_state == 1u &&
                s->song_time_ns >= n->end_time_ns) {
                s->note_rt[i].tail_state = 2u;
                s->lane_held[n->lane] = false;
                rhythm_record_grade_(s, i, n->lane, true, RHYTHM_GRADE_PERFECT, 0);
            }
        }
    } else if (s->mode == RHYTHM_MODE_PLAY && s->input != NULL) {
        /* Consume all chronological OS-timestamped edges per lane from Game2D Input. */
        for (lane = 0u; lane < RHYTHM_LANES; ++lane) {
            LnvG2dInputEdge edges[32];
            uint32_t cnt = lnv_g2d_input_action_edges(s->input, lane, edges, 32u);
            uint32_t e;
            if (cnt > 32u) cnt = 32u;
            for (e = 0u; e < cnt; ++e) {
                if (edges[e].is_repeat) continue;
                (void)rhythm_session_judge_edge(s, (uint8_t)lane, edges[e].pressed,
                                                edges[e].timestamp_ns, &s->audio_pos);
            }
        }
    }

    /* Sweep overdue missed heads and overdue held tails. */
    if (s->mode == RHYTHM_MODE_PLAY) {
        for (i = 0u; i < s->chart.note_count; ++i) {
            const RhythmNote *n = &s->chart.notes[i];
            if (s->note_rt[i].head_state == 0u &&
                s->song_time_ns > n->time_ns + s->cfg.windows.miss_ns) {
                s->note_rt[i].head_state = 2u;
                if (n->kind == (uint8_t)RHYTHM_NOTE_HOLD) s->note_rt[i].tail_state = 3u;
                rhythm_record_grade_(s, i, n->lane, false, RHYTHM_GRADE_MISS,
                                     s->cfg.windows.miss_ns);
            } else if (n->kind == (uint8_t)RHYTHM_NOTE_HOLD && s->note_rt[i].tail_state == 1u &&
                       s->song_time_ns > n->end_time_ns + s->cfg.windows.release_miss_ns) {
                s->note_rt[i].tail_state = 3u;
                rhythm_record_grade_(s, i, n->lane, true, RHYTHM_GRADE_MISS,
                                     s->cfg.windows.release_miss_ns);
            }
        }
    }

    /* Step fixed-timestep visual simulation (particles + lane glow decay). */
    (void)lnv_g2d_loop_advance(&s->sim_loop, now_h_ns, rhythm_sim_step_, s, NULL);

    /* Sync judgment pop/flash Storyboard timeline to song time relative to last hit. */
    if (s->anim_driver != NULL && s->judge_tl.id != 0u) {
        int64_t rel_ns = s->song_time_ns - s->last_judge_song_ns;
        if (rel_ns < 0) rel_ns = 0;
        (void)lnv_timeline_sync_clock(s->anim_driver, s->judge_tl, rel_ns, 0u);
    }

    rhythm_session_finalize_stats(s);
    return LNV_OK;
}

void rhythm_session_finalize_stats(RhythmSession *s)
{
    uint32_t i, hit_cnt = 0u;
    double sum_abs_ms = 0.0;
    double weighted = 0.0;
    if (s == NULL) return;
    s->stats.underrun_count = s->underrun_count;
    if (s->stats.total_judgments == 0u) {
        s->stats.accuracy_pct = 100.0;
        s->stats.mean_error_ms = 0.0;
        s->stats.p99_abs_error_ms = 0.0;
        return;
    }
    weighted = (double)s->stats.perfect * 1.0 +
               (double)s->stats.great   * 0.75 +
               (double)s->stats.good    * 0.40;
    s->stats.accuracy_pct = (weighted / (double)s->stats.total_judgments) * 100.0;

    if (s->record_count > 0u && s->abs_err_scratch != NULL) {
        int64_t *abs_ns = s->abs_err_scratch;
        for (i = 0u; i < s->record_count; ++i) {
            if (s->records[i].grade != RHYTHM_GRADE_MISS) {
                int64_t a = rhythm_abs64_(s->records[i].delta_ns);
                abs_ns[hit_cnt++] = a;
                sum_abs_ms += (double)a * 1e-6;
            }
        }
        if (hit_cnt > 0u) {
            uint32_t p99_idx;
            qsort(abs_ns, hit_cnt, sizeof(int64_t), cmp_i64_);
            p99_idx = (uint32_t)(((uint64_t)(hit_cnt - 1u) * 99u) / 100u);
            s->stats.mean_error_ms = sum_abs_ms / (double)hit_cnt;
            s->stats.p99_abs_error_ms = (double)abs_ns[p99_idx] * 1e-6;
        } else {
            s->stats.mean_error_ms = 0.0;
            s->stats.p99_abs_error_ms = 0.0;
        }
    }
}

/* ==== 7. Original geometric Render2D presentation (Play + Chart Editor views) ================= */

static void rhythm_draw_label_(LnvCanvas *canvas, LnvTextEngine *te, LnvFontCollection *fc,
                               const char *text, float x, float y, float max_w,
                               float size_dp, LnvColor8 color, LnvTextAlign align)
{
    LnvTextStyle st;
    LnvTextLayoutDesc ld;
    LnvTextLayout *ly = NULL;
    if (canvas == NULL || te == NULL || text == NULL || text[0] == '\0') return;
    memset(&st, 0, sizeof(st));
    st.font.family = "IBM Plex Sans";
    st.size = size_dp;
    st.color = color;
    memset(&ld, 0, sizeof(ld));
    ld.size = (uint32_t)sizeof(ld);
    ld.text = text;
    ld.text_len = strlen(text);
    ld.fonts = fc;
    ld.styles = &st;
    ld.style_count = 1u;
    ld.max_width = max_w;
    ld.align = align;
    ld.max_lines = 1u;
    ld.overflow = LNV_TEXT_OVERFLOW_ELLIPSIS;
    if (lnv_text_layout_create(te, &ld, &ly) == LNV_OK && ly != NULL) {
        lnv_canvas_draw_text_layout(canvas, ly, lnv_vec2(x, y));
        lnv_text_layout_destroy(ly);
    }
}

static const char *rhythm_grade_text_(RhythmJudgeGrade g)
{
    switch (g) {
    case RHYTHM_GRADE_PERFECT: return "PERFECT";
    case RHYTHM_GRADE_GREAT:   return "GREAT";
    case RHYTHM_GRADE_GOOD:    return "GOOD";
    case RHYTHM_GRADE_MISS:    return "MISS";
    default:                   return "";
    }
}

static LnvColor8 rhythm_grade_color_(RhythmJudgeGrade g)
{
    switch (g) {
    case RHYTHM_GRADE_PERFECT: return lnv_color8( 84u, 236u, 248u, 255u);
    case RHYTHM_GRADE_GREAT:   return lnv_color8(124u, 240u, 152u, 255u);
    case RHYTHM_GRADE_GOOD:    return lnv_color8(252u, 206u,  78u, 255u);
    case RHYTHM_GRADE_MISS:    return lnv_color8(244u,  88u, 112u, 255u);
    default:                   return lnv_color8(220u, 226u, 240u, 255u);
    }
}

LnvResult rhythm_session_render(const RhythmSession *s, LnvCanvas *canvas,
                                float width, float height,
                                LnvTextEngine *te_opt, LnvFontCollection *fc_opt,
                                const RhythmEditor *editor_opt)
{
    static const LnvColor8 lane_accent[RHYTHM_LANES] = {
        {  56u, 224u, 240u, 255u },
        { 130u, 244u, 172u, 255u },
        { 252u, 198u,  76u, 255u },
        { 248u, 110u, 152u, 255u }
    };
    static const char *lane_keys[RHYTHM_LANES] = { "D", "F", "J", "K" };
    LnvPaint bg_paint, panel_paint, p;
    LnvStroke stroke;
    float lane_w, field_w, field_x, judge_y;
    uint32_t lane, i;
    char hud[384];

    if (s == NULL || canvas == NULL || width <= 0.0f || height <= 0.0f) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    memset(&stroke, 0, sizeof(stroke));
    stroke.width = 1.5f;

    /* 1. Deep obsidian vector backdrop */
    bg_paint = lnv_paint_solid(lnv_color8(11u, 14u, 23u, 255u));
    lnv_canvas_fill_rect(canvas, lnv_rect(0.0f, 0.0f, width, height), &bg_paint);

    /* Subtle geometric top header bar */
    panel_paint = lnv_paint_solid(lnv_color8(19u, 24u, 38u, 255u));
    lnv_canvas_fill_rect(canvas, lnv_rect(0.0f, 0.0f, width, 54.0f), &panel_paint);
    p = lnv_paint_solid(lnv_color8(44u, 58u, 88u, 255u));
    lnv_canvas_fill_rect(canvas, lnv_rect(0.0f, 53.0f, width, 1.5f), &p);

    if (editor_opt != NULL) {
        /* ==== Minimalist Horizontal/Vertical Chart Editor Timeline View ==== */
        const RhythmChart *ec = &editor_opt->chart;
        float tl_x = 48.0f;
        float tl_y = 84.0f;
        float tl_w = width - 96.0f;
        float tl_h = height - 150.0f;
        float row_h = tl_h / (float)RHYTHM_LANES;
        double view_beats = 12.0;
        double start_beat = editor_opt->cursor_beat - 2.0;
        double beat_step;
        double b;

        if (start_beat < 0.0) start_beat = 0.0;
        p = lnv_paint_solid(lnv_color8(16u, 21u, 34u, 255u));
        lnv_canvas_fill_rounded_rect(canvas, lnv_rect(tl_x, tl_y, tl_w, tl_h),
                                     lnv_corner_radii(8.0f), &p);

        /* Beat & subdivision grid lines */
        beat_step = (editor_opt->snap_divisor > 0u) ? (1.0 / (double)editor_opt->snap_divisor) : 0.25;
        for (b = floor(start_beat); b <= start_beat + view_beats + 0.01; b += beat_step) {
            float gx;
            bool is_whole;
            if (b < start_beat - 1e-6) continue;
            gx = tl_x + (float)((b - start_beat) / view_beats) * tl_w;
            is_whole = fabs(b - round(b)) < 1e-5;
            p = lnv_paint_solid(is_whole ? lnv_color8(64u, 84u, 122u, 220u)
                                         : lnv_color8(32u, 42u, 64u, 180u));
            lnv_canvas_stroke_line(canvas, lnv_vec2(gx, tl_y), lnv_vec2(gx, tl_y + tl_h), &stroke, &p);
        }

        /* 4 lane horizontal tracks */
        for (lane = 0u; lane < RHYTHM_LANES; ++lane) {
            float ry = tl_y + (float)lane * row_h;
            p = lnv_paint_solid(lnv_color8(38u, 50u, 74u, 200u));
            lnv_canvas_stroke_line(canvas, lnv_vec2(tl_x, ry), lnv_vec2(tl_x + tl_w, ry), &stroke, &p);
            rhythm_draw_label_(canvas, te_opt, fc_opt, lane_keys[lane],
                               tl_x - 28.0f, ry + row_h * 0.35f, 24.0f, 15.0f,
                               lane_accent[lane], LNV_TEXT_ALIGN_CENTER);
        }

        /* Draw notes in visible beat window */
        for (i = 0u; i < ec->note_count; ++i) {
            const RhythmNote *n = &ec->notes[i];
            float nx0, nx1, ny;
            if (n->end_beat < start_beat || n->beat > start_beat + view_beats) continue;
            nx0 = tl_x + (float)((n->beat - start_beat) / view_beats) * tl_w;
            nx1 = tl_x + (float)((n->end_beat - start_beat) / view_beats) * tl_w;
            ny = tl_y + (float)n->lane * row_h + row_h * 0.2f;
            if (n->kind == (uint8_t)RHYTHM_NOTE_HOLD) {
                LnvColor8 hc = lane_accent[n->lane];
                hc.a = 150u;
                p = lnv_paint_solid(hc);
                lnv_canvas_fill_rounded_rect(canvas,
                    lnv_rect(nx0, ny + row_h * 0.12f, (nx1 - nx0 > 6.0f ? nx1 - nx0 : 6.0f), row_h * 0.36f),
                    lnv_corner_radii(4.0f), &p);
            }
            p = lnv_paint_solid(lane_accent[n->lane]);
            lnv_canvas_fill_rounded_rect(canvas,
                lnv_rect(nx0 - 5.0f, ny, 10.0f, row_h * 0.6f),
                lnv_corner_radii(3.0f), &p);
        }

        /* Cursor beat indicator */
        {
            float cx = tl_x + (float)((editor_opt->cursor_beat - start_beat) / view_beats) * tl_w;
            LnvStroke cs;
            memset(&cs, 0, sizeof(cs));
            cs.width = 2.5f;
            p = lnv_paint_solid(lnv_color8(255u, 255u, 255u, 240u));
            lnv_canvas_stroke_line(canvas, lnv_vec2(cx, tl_y - 8.0f), lnv_vec2(cx, tl_y + tl_h + 8.0f), &cs, &p);
        }

        snprintf(hud, sizeof(hud), "LUNIVECT RHYTHM  |  CHART EDITOR  |  %s  |  Notes: %u  BPM pts: %u  Snap: 1/%u",
                 ec->title, (unsigned)ec->note_count, (unsigned)ec->bpm_count, (unsigned)editor_opt->snap_divisor);
        rhythm_draw_label_(canvas, te_opt, fc_opt, hud, 20.0f, 16.0f, width - 40.0f, 15.0f,
                           lnv_color8(232u, 238u, 252u, 255u), LNV_TEXT_ALIGN_START);
        return lnv_canvas_error(canvas);
    }

    /* ==== 4K Vertical-Scrolling Playfield ==== */
    lane_w = (width >= 720.0f) ? 84.0f : (width * 0.13f);
    field_w = lane_w * (float)RHYTHM_LANES;
    field_x = (width - field_w) * 0.5f;
    judge_y = height * s->cfg.judge_line_ratio;

    /* Playfield column container */
    p = lnv_paint_solid(lnv_color8(15u, 20u, 33u, 255u));
    lnv_canvas_fill_rect(canvas, lnv_rect(field_x - 6.0f, 54.0f, field_w + 12.0f, height - 54.0f), &p);

    /* Per-lane columns, press glow beams, and receptor targets */
    for (lane = 0u; lane < RHYTHM_LANES; ++lane) {
        float lx = field_x + (float)lane * lane_w;
        if ((lane & 1u) != 0u) {
            p = lnv_paint_solid(lnv_color8(19u, 25u, 40u, 255u));
            lnv_canvas_fill_rect(canvas, lnv_rect(lx, 54.0f, lane_w, height - 54.0f), &p);
        }
        if (s->lane_glow[lane] > 0.01f) {
            LnvColor8 gc = lane_accent[lane];
            gc.a = (uint8_t)(s->lane_glow[lane] * 78.0f);
            p = lnv_paint_solid(gc);
            lnv_canvas_fill_rect(canvas, lnv_rect(lx + 2.0f, judge_y - 220.0f, lane_w - 4.0f, 220.0f), &p);
        }
        /* Lane divider */
        p = lnv_paint_solid(lnv_color8(40u, 52u, 78u, 210u));
        lnv_canvas_stroke_line(canvas, lnv_vec2(lx, 54.0f), lnv_vec2(lx, height), &stroke, &p);

        /* Geometric receptor pad on judge line */
        {
            LnvColor8 rc = lane_accent[lane];
            rc.a = s->lane_held[lane] ? 235u : 95u;
            p = lnv_paint_solid(rc);
            lnv_canvas_fill_rounded_rect(canvas,
                lnv_rect(lx + 8.0f, judge_y - 10.0f, lane_w - 16.0f, 20.0f),
                lnv_corner_radii(5.0f), &p);
        }
        rhythm_draw_label_(canvas, te_opt, fc_opt, lane_keys[lane],
                           lx, judge_y + 18.0f, lane_w, 14.0f,
                           lnv_color8(170u, 186u, 216u, 255u), LNV_TEXT_ALIGN_CENTER);
    }
    /* Right playfield border */
    p = lnv_paint_solid(lnv_color8(40u, 52u, 78u, 210u));
    lnv_canvas_stroke_line(canvas, lnv_vec2(field_x + field_w, 54.0f),
                           lnv_vec2(field_x + field_w, height), &stroke, &p);

    /* Crisp laser judgment rail */
    p = lnv_paint_solid(lnv_color8(236u, 244u, 255u, 235u));
    lnv_canvas_fill_rect(canvas, lnv_rect(field_x - 6.0f, judge_y - 1.5f, field_w + 12.0f, 3.0f), &p);

    /* Visible notes using EXACT decoupled rhythm_note_y() */
    for (i = 0u; i < s->chart.note_count; ++i) {
        const RhythmNote *n = &s->chart.notes[i];
        float y_head, y_tail, lx;
        if (s->note_rt[i].head_state == 1u && n->kind == (uint8_t)RHYTHM_NOTE_TAP) continue;
        if (n->kind == (uint8_t)RHYTHM_NOTE_HOLD && s->note_rt[i].tail_state >= 2u) continue;

        y_head = rhythm_note_y(n->time_ns, s->song_time_ns, s->cfg.visual_offset_ns,
                               judge_y, s->cfg.scroll_speed_px_s);
        y_tail = rhythm_note_y(n->end_time_ns, s->song_time_ns, s->cfg.visual_offset_ns,
                               judge_y, s->cfg.scroll_speed_px_s);
        if (y_head < 48.0f && y_tail < 48.0f) continue;
        if (y_tail > height + 32.0f) continue;

        lx = field_x + (float)n->lane * lane_w;
        if (n->kind == (uint8_t)RHYTHM_NOTE_HOLD) {
            float top_y = y_tail < 56.0f ? 56.0f : y_tail;
            float bot_y = (s->note_rt[i].tail_state == 1u) ? judge_y : y_head;
            if (bot_y > top_y) {
                LnvColor8 hc = lane_accent[n->lane];
                hc.a = (s->note_rt[i].head_state == 2u) ? 70u : 165u;
                p = lnv_paint_solid(hc);
                lnv_canvas_fill_rounded_rect(canvas,
                    lnv_rect(lx + lane_w * 0.28f, top_y, lane_w * 0.44f, bot_y - top_y),
                    lnv_corner_radii(6.0f), &p);
            }
        }
        if (s->note_rt[i].head_state == 0u && y_head >= 54.0f && y_head <= height + 16.0f) {
            LnvColor8 nc = lane_accent[n->lane];
            p = lnv_paint_solid(nc);
            lnv_canvas_fill_rounded_rect(canvas,
                lnv_rect(lx + 7.0f, y_head - 9.0f, lane_w - 14.0f, 18.0f),
                lnv_corner_radii(5.0f), &p);
            /* Crisp inner highlight bar */
            p = lnv_paint_solid(lnv_color8(255u, 255u, 255u, 210u));
            lnv_canvas_fill_rect(canvas, lnv_rect(lx + 16.0f, y_head - 2.0f, lane_w - 32.0f, 4.0f), &p);
        }
    }

    /* Game2D hit-burst particles positioned at each lane's receptor center */
    if (s->g2d_world != NULL) {
        LnvG2dCamera2D cam = lnv_g2d_camera_default(lnv_rect(0.0f, 0.0f, width, height));
        cam.position = lnv_vec2(width * 0.5f, height * 0.5f);
        for (lane = 0u; lane < RHYTHM_LANES; ++lane) {
            if (s->hit_emitters[lane].id != 0u) {
                float cx = field_x + ((float)lane + 0.5f) * lane_w;
                (void)lnv_g2d_emitter_set_position((LnvG2dWorld *)s->g2d_world,
                                                   s->hit_emitters[lane], lnv_vec2(cx, judge_y));
                (void)lnv_g2d_emitter_draw((LnvG2dWorld *)s->g2d_world, canvas, &cam, s->hit_emitters[lane]);
            }
        }
    }

    /* Animated judgment flash & combo readout */
    if (s->last_judge_grade != RHYTHM_GRADE_NONE && s->judge_flash_alpha > 0.02f) {
        LnvColor8 jc = rhythm_grade_color_(s->last_judge_grade);
        jc.a = (uint8_t)(s->judge_flash_alpha * 255.0f);
        rhythm_draw_label_(canvas, te_opt, fc_opt, rhythm_grade_text_(s->last_judge_grade),
                           field_x, judge_y - 125.0f, field_w, 22.0f * s->judge_pop_scale,
                           jc, LNV_TEXT_ALIGN_CENTER);
    }
    if (s->stats.combo > 0u) {
        snprintf(hud, sizeof(hud), "%u", (unsigned)s->stats.combo);
        rhythm_draw_label_(canvas, te_opt, fc_opt, hud,
                           field_x, judge_y - 175.0f, field_w, 34.0f,
                           lnv_color8(240u, 246u, 255u, 240u), LNV_TEXT_ALIGN_CENTER);
    }

    /* Header HUD */
    snprintf(hud, sizeof(hud), "LUNIVECT RHYTHM  |  %s  |  %s  |  %s",
             s->chart.title, s->chart.difficulty,
             (s->mode == RHYTHM_MODE_AUTOPLAY) ? "AUTOPLAY" : "4K PLAY");
    rhythm_draw_label_(canvas, te_opt, fc_opt, hud, 20.0f, 16.0f, width * 0.62f, 15.0f,
                       lnv_color8(232u, 238u, 252u, 255u), LNV_TEXT_ALIGN_START);

    snprintf(hud, sizeof(hud), "SCORE %07llu   ACC %.2f%%   BPM %.0f",
             (unsigned long long)s->stats.score, s->stats.accuracy_pct,
             rhythm_chart_bpm_at_ns(&s->chart, s->song_time_ns));
    rhythm_draw_label_(canvas, te_opt, fc_opt, hud, width * 0.56f, 16.0f, width * 0.42f, 15.0f,
                       lnv_color8(146u, 224u, 248u, 255u), LNV_TEXT_ALIGN_END);

    /* Side stats card (right of playfield) */
    if (field_x + field_w + 180.0f <= width) {
        float sx = field_x + field_w + 24.0f;
        float sy = 96.0f;
        float sw = width - sx - 20.0f;
        p = lnv_paint_solid(lnv_color8(19u, 25u, 40u, 230u));
        lnv_canvas_fill_rounded_rect(canvas, lnv_rect(sx, sy, sw, 196.0f),
                                     lnv_corner_radii(8.0f), &p);
        snprintf(hud, sizeof(hud), "PERFECT   %u", (unsigned)s->stats.perfect);
        rhythm_draw_label_(canvas, te_opt, fc_opt, hud, sx + 14.0f, sy + 18.0f, sw - 28.0f, 14.0f,
                           lnv_color8(84u, 236u, 248u, 255u), LNV_TEXT_ALIGN_START);
        snprintf(hud, sizeof(hud), "GREAT     %u", (unsigned)s->stats.great);
        rhythm_draw_label_(canvas, te_opt, fc_opt, hud, sx + 14.0f, sy + 44.0f, sw - 28.0f, 14.0f,
                           lnv_color8(124u, 240u, 152u, 255u), LNV_TEXT_ALIGN_START);
        snprintf(hud, sizeof(hud), "GOOD      %u", (unsigned)s->stats.good);
        rhythm_draw_label_(canvas, te_opt, fc_opt, hud, sx + 14.0f, sy + 70.0f, sw - 28.0f, 14.0f,
                           lnv_color8(252u, 206u, 78u, 255u), LNV_TEXT_ALIGN_START);
        snprintf(hud, sizeof(hud), "MISS      %u", (unsigned)s->stats.miss);
        rhythm_draw_label_(canvas, te_opt, fc_opt, hud, sx + 14.0f, sy + 96.0f, sw - 28.0f, 14.0f,
                           lnv_color8(244u, 88u, 112u, 255u), LNV_TEXT_ALIGN_START);
        snprintf(hud, sizeof(hud), "MAX COMBO %u", (unsigned)s->stats.max_combo);
        rhythm_draw_label_(canvas, te_opt, fc_opt, hud, sx + 14.0f, sy + 132.0f, sw - 28.0f, 14.0f,
                           lnv_color8(224u, 232u, 248u, 255u), LNV_TEXT_ALIGN_START);
        snprintf(hud, sizeof(hud), "UNDERRUNS %llu", (unsigned long long)s->stats.underrun_count);
        rhythm_draw_label_(canvas, te_opt, fc_opt, hud, sx + 14.0f, sy + 158.0f, sw - 28.0f, 13.0f,
                           lnv_color8(152u, 168u, 200u, 255u), LNV_TEXT_ALIGN_START);
    }

    return lnv_canvas_error(canvas);
}
