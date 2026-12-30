/*
 * Lunivect UI - state machines: checking and copying a description (RFC-0058 section 8)
 * SPDX-License-Identifier: MIT
 */
#include "ui_machine_internal.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define LNV_MCHD_NAME_BYTES_ 4096u

static LnvResult lnv_mchd_bad_(const LnvMachine *m, const char *fmt, ...) LNV_PRINTF_FORMAT(2, 3);
static LnvResult lnv_mchd_bad_(const LnvMachine *m, const char *fmt, ...)
{
    char what[512];
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(what, sizeof(what), fmt, ap);
    va_end(ap);
    return lnv_context_fail(m->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_machine_create: %s", what);
}

static LnvResult lnv_mchd_full_(const LnvMachine *m)
{
    return lnv_context_fail(m->ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_machine_create: out of memory");
}

/* At least one byte, so that NULL is always "no memory". */
static void *lnv_mchd_new_(LnvMachine *m, size_t count, size_t size, size_t align)
{
    size_t bytes;
    if (lnv_mul_overflow_size(count, size, &bytes)) return NULL;
    return lnv_arena_alloc_zero(&m->arena, bytes > 0u ? bytes : 1u, align);
}
#define LNV_MCHD_NEW_(m, T, count) ((T *)lnv_mchd_new_((m), (count), sizeof(T), LNV_ALIGNOF(T)))

/* NULL with LNV_OK: no memory. */
static LnvResult lnv_mchd_name_(LnvMachine *m, const char *name, const char *what, const char **out)
{
    const size_t len = name != NULL ? strlen(name) : 0u;
    *out = NULL;
    if (len == 0u) return lnv_mchd_bad_(m, "%s without a name", what);
    if (len > LNV_MCHD_NAME_BYTES_ || !lnv_utf8_validate(name, len, NULL)) {
        return lnv_mchd_bad_(m, "the name of %s is too long or not UTF-8", what);
    }
    *out = lnv_arena_strndup(&m->arena, name, len);
    return *out != NULL ? LNV_OK : lnv_mchd_full_(m);
}

static uint32_t lnv_mchd_state_(const LnvMachine *m, const char *name)
{
    uint32_t i;
    for (i = 0u; name != NULL && i < m->state_count; ++i) {
        if (strcmp(m->states[i].name, name) == 0) return i;
    }
    return LNV_MACHINE_NONE_;
}

static uint32_t lnv_mchd_input_(const LnvMachine *m, const char *name)
{
    uint32_t i;
    for (i = 0u; name != NULL && i < m->input_count; ++i) {
        if (strcmp(m->inputs[i].name, name) == 0) return i;
    }
    return LNV_MACHINE_NONE_;
}

static uint32_t lnv_mchd_part_(const LnvMachine *m, const char *target, const char *property)
{
    uint32_t i;
    if (property == NULL) return LNV_MACHINE_NONE_;
    for (i = 0u; i < m->part_count; ++i) {
        const LnvMachinePart_ *p = &m->parts[i];
        if (strcmp(p->property, property) == 0 &&
            (target == NULL || p->target == NULL ? target == p->target : strcmp(p->target, target) == 0)) {
            return i;
        }
    }
    return LNV_MACHINE_NONE_;
}

static LnvResult lnv_mchd_add_part_(LnvMachine *m, const char *target, const char *property)
{
    LnvMachinePart_ *p = &m->parts[m->part_count];
    LnvResult r;
    if (lnv_mchd_part_(m, target, property) != LNV_MACHINE_NONE_) return LNV_OK;
    r = lnv_mchd_name_(m, property, "a property", &p->property);
    if (r == LNV_OK && target != NULL) r = lnv_mchd_name_(m, target, "the target of a property", &p->target);
    if (r == LNV_OK) m->part_count++;
    return r;
}

static bool lnv_mchd_time_ok_(int64_t ns) { return ns >= 0 && ns <= LNV_MACHINE_MAX_NS_; }

static bool lnv_mchd_timing_ok_(const LnvMachineTiming *t)
{
    if (!lnv_mchd_time_ok_(t->delay_ns)) return false;
    if (t->use_spring) return lnv_spring_validate(&t->spring) == LNV_OK;
    return lnv_mchd_time_ok_(t->duration_ns) && lnv_ease_validate(&t->easing) == LNV_OK;
}

/* `count` timings of single properties. */
static LnvResult lnv_mchd_part_timings_(LnvMachine *m, const LnvMachinePropertyTiming *from, uint32_t count, const char *whose, LnvMachinePt_ *out)
{
    uint32_t i, k;
    for (i = 0u; i < count; ++i) {
        const uint32_t part = lnv_mchd_part_(m, from[i].target, from[i].property);
        const char *target = from[i].target != NULL ? from[i].target : "(the node)";
        const char *property = from[i].property != NULL ? from[i].property : "(NULL)";
        if (part == LNV_MACHINE_NONE_) {
            return lnv_mchd_bad_(m, "%s has a timing for %s.%s, but no state has that property", whose, target, property);
        }
        for (k = 0u; k < i; ++k) {
            if (out[k].part == part) return lnv_mchd_bad_(m, "%s has two timings for %s.%s", whose, target, property);
        }
        if (!lnv_mchd_timing_ok_(&from[i].timing)) {
            return lnv_mchd_bad_(m, "%s: the timing of %s.%s is not valid", whose, target, property);
        }
        out[i].part = (uint16_t)part;
        out[i].timing = from[i].timing;
    }
    return LNV_OK;
}

static LnvResult lnv_mchd_inputs_(LnvMachine *m, const LnvMachineDesc *d)
{
    uint32_t i;
    m->inputs = LNV_MCHD_NEW_(m, LnvMachineIn_, d->input_count);
    if (m->inputs == NULL) return lnv_mchd_full_(m);
    for (i = 0u; i < d->input_count; ++i) {
        const LnvMachineInput *in = &d->inputs[i];
        LnvMachineIn_ *o = &m->inputs[i];
        LnvResult r = lnv_mchd_name_(m, in->name, "an input", &o->name);
        if (r != LNV_OK) return r;
        if (lnv_mchd_input_(m, in->name) != LNV_MACHINE_NONE_) return lnv_mchd_bad_(m, "there are two inputs '%s'", o->name);
        o->trigger = in->trigger;
        if (!in->trigger) {
            r = in->initial.type != LNV_VALUE_NONE ? lnv_theme_val_copy_(m->alloc, &in->initial, &o->initial) : LNV_ERR_INVALID_ARGUMENT;
            if (r == LNV_ERR_OUT_OF_MEMORY) return lnv_mchd_full_(m);
            if (r != LNV_OK) return lnv_mchd_bad_(m, "`initial` of the input '%s' is not a valid value", o->name);
        }
        m->input_count++;
    }
    return LNV_OK;
}

static LnvResult lnv_mchd_state_names_(LnvMachine *m, const LnvMachineDesc *d)
{
    uint32_t i, k;
    LnvResult r = LNV_OK;
    m->states = LNV_MCHD_NEW_(m, LnvMachineSt_, d->state_count);
    if (m->states == NULL) return lnv_mchd_full_(m);
    for (i = 0u; i < d->state_count; ++i) {
        const LnvMachineState *s = &d->states[i];
        r = lnv_mchd_name_(m, s->name, "a state", &m->states[i].name);
        if (r != LNV_OK) return r;
        if (lnv_mchd_state_(m, s->name) != LNV_MACHINE_NONE_) return lnv_mchd_bad_(m, "there are two states '%s'", s->name);
        m->state_count++;
        for (k = 0u; k < s->setter_count && r == LNV_OK; ++k) r = lnv_mchd_add_part_(m, s->setters[k].target, s->setters[k].property);
        for (k = 0u; k < s->track_count && r == LNV_OK; ++k) r = lnv_mchd_add_part_(m, s->tracks[k].target, s->tracks[k].property);
        if (r != LNV_OK) return r;
    }
    return LNV_OK;
}

static LnvResult lnv_mchd_setter_(LnvMachine *m, uint32_t state, const LnvMachineSetter *s)
{
    const uint32_t part = lnv_mchd_part_(m, s->target, s->property);
    LnvMachineCell_ *cell = &m->cells[(size_t)state * m->part_count + part];
    LnvMachineSet_ *o = &m->sets[m->set_count];
    const char *target = s->target != NULL ? s->target : "(the node)";
    if (cell->set != LNV_MACHINE_NONE_) {
        return lnv_mchd_bad_(m, "the state '%s' sets %s.%s twice", m->states[state].name, target, s->property);
    }
    o->input = LNV_MACHINE_NONE_;
    if (s->input != NULL) {
        const uint32_t i = lnv_mchd_input_(m, s->input);
        if (i == LNV_MACHINE_NONE_ || m->inputs[i].trigger) {
            return lnv_mchd_bad_(m, "the state '%s' sets %s.%s to the input '%s', which %s", m->states[state].name, target,
                                 s->property, s->input, i == LNV_MACHINE_NONE_ ? "is not there" : "is a trigger and has no value");
        }
        o->input = (uint16_t)i;
        switch (m->inputs[i].initial.val.type) {
        case LNV_VALUE_FLOAT:
        case LNV_VALUE_LENGTH:
        case LNV_VALUE_SIZE:
        case LNV_VALUE_POINT: m->states[state].follows |= UINT64_C(1) << i; break;
        default: break;
        }
    } else {
        const LnvResult r = s->value.type != LNV_VALUE_NONE ? lnv_theme_val_copy_(m->alloc, &s->value, &o->value) : LNV_ERR_INVALID_ARGUMENT;
        if (r == LNV_ERR_OUT_OF_MEMORY) return lnv_mchd_full_(m);
        if (r != LNV_OK) {
            return lnv_mchd_bad_(m, "the state '%s' sets %s.%s to something that is not a valid value", m->states[state].name,
                                 target, s->property);
        }
    }
    cell->set = (uint16_t)m->set_count++;
    return LNV_OK;
}

static LnvResult lnv_mchd_track_(LnvMachine *m, uint32_t state, const LnvMachineTrack *t)
{
    const uint32_t part = lnv_mchd_part_(m, t->target, t->property);
    LnvMachineCell_ *cell = &m->cells[(size_t)state * m->part_count + part];
    LnvMachineTrk_ *o = &m->tracks[m->track_count];
    const char *target = t->target != NULL ? t->target : "(the node)";
    LnvKeyframe *keys;
    if (cell->track != LNV_MACHINE_NONE_) {
        return lnv_mchd_bad_(m, "the state '%s' has two tracks for %s.%s", m->states[state].name, target, t->property);
    }
    o->track.keyframes = t->keyframes;
    o->track.keyframe_count = t->keyframe_count;
    o->track.color_space = LNV_ANIM_COLOR_OKLAB;
    if (lnv_anim_track_validate(&o->track) != LNV_OK || t->duration_ns <= 0 || !lnv_mchd_time_ok_(t->duration_ns) || !lnv_mchd_time_ok_(t->offset_ns)) {
        return lnv_mchd_bad_(m, "the track of the state '%s' for %s.%s is not valid: 2 to %u keyframes of one type from 0 to 1, "
                             "and a duration", m->states[state].name, target, t->property, (unsigned)LNV_ANIM_MAX_KEYFRAMES);
    }
    keys = LNV_MCHD_NEW_(m, LnvKeyframe, t->keyframe_count);
    if (keys == NULL) return lnv_mchd_full_(m);
    memcpy(keys, t->keyframes, (size_t)t->keyframe_count * sizeof(*keys));
    o->track.keyframes = keys;
    o->offset_ns = t->offset_ns;
    o->duration_ns = t->duration_ns;
    o->repeat_count = t->repeat_count;
    o->essential = t->essential;
    if (t->repeat_count != LNV_ANIM_REPEAT_INFINITE) {
        const int64_t rounds = (int64_t)t->repeat_count + 1, most = INT64_MAX / 4;
        const int64_t all = t->offset_ns + (t->duration_ns > most / rounds ? most : t->duration_ns * rounds);
        int64_t *const played = m->states[state].played_ns;
        if (all > played[0]) played[0] = all;
        if (t->essential && all > played[1]) played[1] = all;
    }
    cell->track = (uint16_t)m->track_count++;
    return LNV_OK;
}

static LnvResult lnv_mchd_states_(LnvMachine *m, const LnvMachineDesc *d, uint32_t sets, uint32_t tracks)
{
    const size_t cells = (size_t)d->state_count * m->part_count;
    LnvResult r = LNV_OK;
    uint32_t i, k;
    m->sets = LNV_MCHD_NEW_(m, LnvMachineSet_, sets);
    m->tracks = LNV_MCHD_NEW_(m, LnvMachineTrk_, tracks);
    m->cells = LNV_MCHD_NEW_(m, LnvMachineCell_, cells);
    if (m->sets == NULL || m->tracks == NULL || m->cells == NULL) return lnv_mchd_full_(m);
    memset(m->cells, 0xFF, cells * sizeof(LnvMachineCell_));
    for (i = 0u; i < d->state_count; ++i) {
        const LnvMachineState *s = &d->states[i];
        for (k = 0u; k < s->setter_count && r == LNV_OK; ++k) r = lnv_mchd_setter_(m, i, &s->setters[k]);
        for (k = 0u; k < s->track_count && r == LNV_OK; ++k) r = lnv_mchd_track_(m, i, &s->tracks[k]);
        if (r != LNV_OK) return r;
    }
    return LNV_OK;
}

static LnvResult lnv_mchd_test_(const LnvMachine *m, const LnvMachineTest *t, uint32_t number, LnvMachineTst_ *out)
{
    const uint32_t i = lnv_mchd_input_(m, t->input);
    const char *name = t->input != NULL ? t->input : "(NULL)";
    const LnvValueType type = i != LNV_MACHINE_NONE_ && !m->inputs[i].trigger ? m->inputs[i].initial.val.type : LNV_VALUE_NONE;
    if (i == LNV_MACHINE_NONE_) return lnv_mchd_bad_(m, "the transition %u tests the input '%s', which is not there", number, name);
    if (type != LNV_VALUE_BOOL && type != LNV_VALUE_FLOAT) {
        return lnv_mchd_bad_(m, "the transition %u tests the input '%s', which is neither Bool nor Float", number, name);
    }
    if (t->op > LNV_MACHINE_GE || !isfinite(t->number) || (type == LNV_VALUE_BOOL && (t->op > LNV_MACHINE_NE || (t->number != 0.0f && t->number != 1.0f)))) {
        return lnv_mchd_bad_(m, "the test of '%s' in the transition %u is not valid%s", name, number,
                             type == LNV_VALUE_BOOL ? ": for a Bool only LNV_MACHINE_EQ and LNV_MACHINE_NE with 0 or 1" : "");
    }
    out->input = (uint16_t)i;
    out->op = (uint8_t)t->op;
    out->number = t->number;
    return LNV_OK;
}

static LnvResult lnv_mchd_transition_(LnvMachine *m, const LnvMachineTransition *t, uint32_t number, LnvMachineTr_ *o)
{
    const bool only_go = t->after_ns == LNV_MACHINE_ONLY_GO;
    uint32_t from = t->from != NULL ? lnv_mchd_state_(m, t->from) : LNV_MACHINE_NONE_, to = lnv_mchd_state_(m, t->to), i;
    LnvMachinePt_ *times;
    LnvResult r;
    char whose[48];
    if (to == LNV_MACHINE_NONE_ || (t->from != NULL && from == LNV_MACHINE_NONE_)) {
        const char *gone = to == LNV_MACHINE_NONE_ ? t->to : t->from;
        return lnv_mchd_bad_(m, "the transition %u names the state '%s', which is not there", number, gone != NULL ? gone : "(NULL)");
    }
    if (from == to) return lnv_mchd_bad_(m, "the transition %u goes from '%s' to itself", number, t->to);
    o->from = (uint16_t)from;
    o->to = (uint16_t)to;
    o->trigger = LNV_MACHINE_NONE_;
    if (t->trigger != NULL) {
        i = lnv_mchd_input_(m, t->trigger);
        if (i == LNV_MACHINE_NONE_ || !m->inputs[i].trigger) {
            return lnv_mchd_bad_(m, "the transition %u waits for the trigger '%s', which is not there", number, t->trigger);
        }
        o->trigger = (uint16_t)i;
    }
    if ((t->states & 0xFC00u) != 0u) return lnv_mchd_bad_(m, "`states` of the transition %u has bits that mean nothing", number);
    if (t->after_ns < LNV_MACHINE_ONLY_GO || t->after_ns > LNV_MACHINE_MAX_NS_) {
        return lnv_mchd_bad_(m, "`after_ns` of the transition %u is not valid", number);
    }
    if (only_go && (t->trigger != NULL || t->states != 0u || t->test_count != 0u)) {
        return lnv_mchd_bad_(m, "the transition %u is LNV_MACHINE_ONLY_GO, so nobody looks at its conditions", number);
    }
    o->states = t->states;
    m->states_used |= t->states;
    o->after_ns = t->after_ns;
    for (i = 0u; i < t->test_count; ++i) {
        r = lnv_mchd_test_(m, &t->tests[i], number, &o->tests[i]);
        if (r != LNV_OK) return r;
        o->test_count++;
    }
    if (t->timing != NULL) {
        LnvMachineTiming *own = LNV_MCHD_NEW_(m, LnvMachineTiming, 1u);
        if (!lnv_mchd_timing_ok_(t->timing)) return lnv_mchd_bad_(m, "the timing of the transition %u is not valid", number);
        if (own == NULL) return lnv_mchd_full_(m);
        *own = *t->timing;
        o->timing = own;
    }
    times = LNV_MCHD_NEW_(m, LnvMachinePt_, t->property_timing_count);
    if (times == NULL) return lnv_mchd_full_(m);
    (void)snprintf(whose, sizeof(whose), "the transition %u", number);
    r = lnv_mchd_part_timings_(m, t->property_timings, t->property_timing_count, whose, times);
    o->part_timings = times;
    o->part_timing_count = t->property_timing_count;
    return r;
}

/* Nothing has to be true for it but the state, and the trigger if it has one. */
static bool lnv_mchd_always_(const LnvMachineTr_ *t) { return t->states == 0u && t->test_count == 0u && t->after_ns == 0; }

/* Transitions that can never be taken, and circles of those that are always possible. */
static LnvResult lnv_mchd_order_(const LnvMachine *m)
{
    uint32_t i, k;
    for (i = 0u; i < m->transition_count; ++i) {
        const LnvMachineTr_ *t = &m->transitions[i];
        if (t->after_ns == LNV_MACHINE_ONLY_GO) continue;
        for (k = 0u; k < i; ++k) {
            const LnvMachineTr_ *first = &m->transitions[k];
            if (lnv_mchd_always_(first) && first->trigger == t->trigger && (first->from == LNV_MACHINE_NONE_ || first->from == t->from)) {
                return lnv_mchd_bad_(m, "the transition %u is never looked at: %u before it is always possible", i, k);
            }
        }
    }
    for (i = 0u; i < m->state_count; ++i) {
        uint32_t at = i, steps;
        for (steps = 0u; steps <= m->state_count; ++steps) {
            uint32_t next = at;
            for (k = 0u; k < m->transition_count; ++k) {
                const LnvMachineTr_ *t = &m->transitions[k];
                if (t->trigger == LNV_MACHINE_NONE_ && lnv_mchd_always_(t) && (t->from == LNV_MACHINE_NONE_ || t->from == at)) {
                    next = t->to;
                    break;
                }
            }
            if (next == at) break;
            at = next;
        }
        if (steps > m->state_count) {
            return lnv_mchd_bad_(m, "from the state '%s' the transitions that are always possible go in a circle", m->states[i].name);
        }
    }
    return LNV_OK;
}

/* More than LNV_MACHINE_MAX_PARTS is too much, however much it is. */
static uint32_t lnv_mchd_sum_(uint32_t a, uint32_t b)
{
    return a <= LNV_MACHINE_MAX_PARTS && b <= LNV_MACHINE_MAX_PARTS ? a + b : LNV_MACHINE_MAX_PARTS + 1u;
}

static LnvResult lnv_mchd_build_(LnvMachine *m, const LnvMachineDesc *d)
{
    uint32_t i, all = lnv_mchd_sum_(0u, d->property_timing_count), sets = 0u, tracks = 0u;
    LnvMachinePt_ *times;
    LnvResult r;
    if (d->state_count == 0u) return lnv_mchd_bad_(m, "there has to be a state");
    if (d->states == NULL || (d->transition_count > 0u && d->transitions == NULL) || (d->input_count > 0u && d->inputs == NULL) ||
        (d->property_timing_count > 0u && d->property_timings == NULL)) {
        return lnv_mchd_bad_(m, "a count without an array");
    }
    if (d->state_count > LNV_MACHINE_MAX_STATES || d->transition_count > LNV_MACHINE_MAX_TRANSITIONS || d->input_count > LNV_MACHINE_MAX_INPUTS) {
        return lnv_context_fail(m->ctx, LNV_ERR_LIMIT_EXCEEDED, "lnv_machine_create: %u states, %u transitions, %u inputs; at most %u, %u, %u",
                                (unsigned)d->state_count, (unsigned)d->transition_count, (unsigned)d->input_count, (unsigned)LNV_MACHINE_MAX_STATES,
                                (unsigned)LNV_MACHINE_MAX_TRANSITIONS, (unsigned)LNV_MACHINE_MAX_INPUTS);
    }
    for (i = 0u; i < d->state_count + d->transition_count && all <= LNV_MACHINE_MAX_PARTS; ++i) {
        if (i < d->state_count) {
            const LnvMachineState *s = &d->states[i];
            if ((s->setter_count > 0u && s->setters == NULL) || (s->track_count > 0u && s->tracks == NULL)) {
                return lnv_mchd_bad_(m, "the state %u has a count without an array", i);
            }
            sets = lnv_mchd_sum_(sets, s->setter_count);
            tracks = lnv_mchd_sum_(tracks, s->track_count);
            all = lnv_mchd_sum_(lnv_mchd_sum_(all, s->setter_count), s->track_count);
        } else {
            const LnvMachineTransition *t = &d->transitions[i - d->state_count];
            if ((t->test_count > 0u && t->tests == NULL) || (t->property_timing_count > 0u && t->property_timings == NULL)) {
                return lnv_mchd_bad_(m, "the transition %u has a count without an array", i - d->state_count);
            }
            if (t->test_count > LNV_MACHINE_MAX_TESTS) {
                return lnv_context_fail(m->ctx, LNV_ERR_LIMIT_EXCEEDED, "lnv_machine_create: the transition %u has %u tests, at most %u",
                                        (unsigned)(i - d->state_count), (unsigned)t->test_count, (unsigned)LNV_MACHINE_MAX_TESTS);
            }
            all = lnv_mchd_sum_(all, t->property_timing_count);
        }
    }
    if (all > LNV_MACHINE_MAX_PARTS) {
        return lnv_context_fail(m->ctx, LNV_ERR_LIMIT_EXCEEDED, "lnv_machine_create: more than %u setters, tracks and timings of properties",
                                (unsigned)LNV_MACHINE_MAX_PARTS);
    }
    m->parts = LNV_MCHD_NEW_(m, LnvMachinePart_, (size_t)sets + tracks);
    m->transitions = LNV_MCHD_NEW_(m, LnvMachineTr_, d->transition_count);
    times = LNV_MCHD_NEW_(m, LnvMachinePt_, d->property_timing_count);
    if (m->parts == NULL || m->transitions == NULL || times == NULL) return lnv_mchd_full_(m);
    r = lnv_mchd_inputs_(m, d);
    if (r == LNV_OK) r = lnv_mchd_state_names_(m, d);
    if (r == LNV_OK) r = lnv_mchd_states_(m, d, sets, tracks);
    if (r != LNV_OK) return r;
    if (d->initial != NULL) {
        const uint32_t at = lnv_mchd_state_(m, d->initial);
        if (at == LNV_MACHINE_NONE_) return lnv_mchd_bad_(m, "the initial state '%s' is not there", d->initial);
        m->initial = (uint16_t)at;
    }
    if (!lnv_mchd_timing_ok_(&d->timing)) return lnv_mchd_bad_(m, "`timing` is not valid; begin with lnv_machine_desc_default()");
    m->timing = d->timing;
    r = lnv_mchd_part_timings_(m, d->property_timings, d->property_timing_count, "the machine", times);
    if (r != LNV_OK) return r;
    for (i = 0u; i < d->property_timing_count; ++i) {
        m->parts[times[i].part].timed = true;
        m->parts[times[i].part].timing = times[i].timing;
    }
    for (i = 0u; i < d->transition_count; ++i) {
        r = lnv_mchd_transition_(m, &d->transitions[i], i, &m->transitions[i]);
        if (r != LNV_OK) return r;
        m->transition_count++;
    }
    return lnv_mchd_order_(m);
}

LnvResult lnv_machine_create(LnvContext *ctx, const LnvMachineDesc *desc, LnvMachine **out_machine)
{
    const LnvAllocator *alloc;
    LnvMachine *m;
    LnvResult r;
    LNV_VERIFY_ARG(out_machine != NULL);
    *out_machine = NULL;
    LNV_VERIFY_ARG(ctx != NULL && desc != NULL);
    r = lnv_context_check_thread(ctx);
    if (r != LNV_OK) return lnv_context_fail(ctx, r, "lnv_machine_create: called from wrong thread");
    if (!LNV_DESC_HAS(desc, LnvMachineDesc, property_timing_count)) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_machine_create: begin with lnv_machine_desc_default()");
    }
    alloc = lnv_context_allocator(ctx);
    m = (LnvMachine *)lnv_alloc(alloc, sizeof(*m), LNV_ALIGNOF(LnvMachine));
    if (m == NULL) return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_machine_create: out of memory");
    memset(m, 0, sizeof(*m));
    m->ctx = ctx;
    m->alloc = alloc;
    lnv_atomic_store_u32(&m->refs, 1u, LNV_ORDER_RELAXED);
    lnv_arena_init(&m->arena, alloc, 2048u, 0u);
    lnv_context_object_created(ctx);
    r = lnv_mchd_build_(m, desc);
    if (r != LNV_OK) {
        lnv_machine_release(m);
        return r;
    }
    *out_machine = m;
    return LNV_OK;
}

void lnv_machine_retain(LnvMachine *machine)
{
    if (machine != NULL) (void)lnv_atomic_fetch_add_u32(&machine->refs, 1u, LNV_ORDER_RELAXED);
}

void lnv_machine_release(LnvMachine *machine)
{
    LnvContext *ctx;
    uint32_t i;
    if (machine == NULL || lnv_atomic_fetch_sub_u32(&machine->refs, 1u, LNV_ORDER_ACQ_REL) != 1u) return;
    ctx = machine->ctx;
    for (i = 0u; i < machine->set_count; ++i) lnv_theme_val_free_(machine->alloc, &machine->sets[i].value);
    for (i = 0u; i < machine->input_count; ++i) lnv_theme_val_free_(machine->alloc, &machine->inputs[i].initial);
    lnv_arena_destroy(&machine->arena);
    lnv_free(machine->alloc, machine, sizeof(*machine), LNV_ALIGNOF(LnvMachine));
    lnv_context_object_destroyed(ctx);
}

const LnvMachineTiming *lnv_machine_timing_of_(const LnvMachine *m, const LnvMachineTr_ *by, uint32_t part)
{
    uint32_t i;
    for (i = 0u; by != NULL && i < by->part_timing_count; ++i) {
        if (by->part_timings[i].part == part) return &by->part_timings[i].timing;
    }
    if (m->parts[part].timed) return &m->parts[part].timing;
    return by != NULL && by->timing != NULL ? by->timing : &m->timing;
}
