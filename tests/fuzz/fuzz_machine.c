/*
 * libFuzzer target for state machines (RFC-0058 section 12.9): a description and what happens to it, both from the input.
 * SPDX-License-Identifier: MIT
 *
 * Whatever the description says, no update takes more than LNV_MACHINE_MAX_HOPS transitions, every value stays a number in the range
 * of its property, the same again gives the same to the last bit, and nothing is left when all is gone. The first byte: bit 0 lets
 * allocations fail, bit 1 less motion, bit 2 handlers that destroy things, bit 3 a second machine, bit 4 everything twice.
 */
#include "lunivect/ui.h"
#include "lunivect/ui_machine.h"
#include "lunivect/ui_widgets.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FZM_STATES 6u
#define FZM_SETTERS 4u
#define FZM_GOES 16u
#define FZM_INPUTS 6u
#define FZM_STEPS 120u
#define FZM_NODES 4u

typedef struct FzmIn_ {
    const uint8_t *at, *end;
} FzmIn_;

static uint32_t fzm_byte(FzmIn_ *in) { return in->at < in->end ? *in->at++ : 0u; }

/* Most descriptions have to be good ones, or nothing happens: what is wrong with them is rare. */
static const char *fzm_target(uint32_t b)
{
    static const char *const names[8] = {"a", "b", "a/c", "gone", NULL, "a", "b", "a/c"};
    return b == 255u ? "" : b == 254u ? "c" : names[b & 7u];
}

static const char *const fzm_props[10] = {"opacity", "translateX", "rotate", "width", "background", "visibility", "cornerRadius", "boxShadow", "motionId", "scale"};

typedef struct FzmDesc_ {
    LnvMachineState states[FZM_STATES];
    LnvMachineSetter setters[FZM_STATES][FZM_SETTERS];
    LnvMachineTrack tracks[FZM_STATES][2];
    LnvKeyframe keys[FZM_STATES][2][3];
    LnvMachineTransition go[FZM_GOES];
    LnvMachineTest tests[FZM_GOES][2];
    LnvMachineTiming timings[FZM_GOES];
    LnvMachinePropertyTiming part[2];
    LnvMachineInput in[FZM_INPUTS];
    LnvUiShadow shadows[2];
    LnvMachineDesc d;
    bool names;                          /* the input i2 has one of some names, and `visibility` follows it */
} FzmDesc_;

typedef struct FzmRun_ {
    LnvContext *ctx;
    LnvUi *ui;
    LnvNode n[FZM_NODES];
    uint32_t events, most;               /* in this update; what lnv_node_machine_settle did before comes with them */
    bool destroys;
    uint32_t calls;
    uint8_t *out;                        /* everything that was seen */
    size_t used, room;
} FzmRun_;

static LnvValue fzm_value(FzmDesc_ *x, uint32_t prop, uint32_t b)
{
    LnvValue v = lnv_value_float((float)(int)b * 0.0625f - 4.0f);
    switch (prop) {
    case 0u: return lnv_value_float((float)(b % 5u) * 0.25f);
    case 3u: return lnv_value_length(lnv_length((float)(b & 63u), (b >> 6) % 3u));
    case 4u: return lnv_value_brush(lnv_paint_solid(lnv_color8((uint8_t)b, (uint8_t)(b * 7u), 90u, 255u)));
    case 5u: return lnv_value_enum(b % 3u);
    case 6u:
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_CORNER_RADII;
        v.u.radii = lnv_corner_radii((float)(b & 31u));
        return v;
    case 7u: return lnv_value_shadows(x->shadows, b % 3u);
    case 8u: return lnv_value_string("some more words than fit into a handle", b % 38u);
    default: return v;
    }
}

static bool fzm_same(const char *a, const char *b) { return a == b || (a != NULL && b != NULL && strcmp(a, b) == 0); }

/* One of the first `count` setters of the state is for this property. */
static bool fzm_has(const FzmDesc_ *x, uint32_t state, uint32_t count, const char *target, const char *property)
{
    uint32_t k;
    for (k = 0u; k < count; ++k) {
        if (fzm_same(x->setters[state][k].target, target) && strcmp(x->setters[state][k].property, property) == 0) return true;
    }
    return false;
}

static const char *fzm_state(uint32_t b)
{
    static const char *const names[8] = {"s0", "s1", "s2", "s3", "s4", "s5", "s0", NULL};
    return names[b & 7u];
}

static const char *fzm_input(uint32_t b)
{
    static const char *const names[8] = {"i0", "i1", "i2", "i3", "i4", "i5", "i1", NULL};
    return names[b & 7u];
}

static LnvMachineTiming fzm_timing(FzmIn_ *in)
{
    const uint32_t b = fzm_byte(in);
    LnvMachineTiming t = lnv_machine_timing((int64_t)(b & 15u) * 20 * LNV_NS_PER_MS, (LnvEaseKind)((b >> 4) % 9u));
    const uint32_t c = fzm_byte(in);
    t.delay_ns = (int64_t)(c & 7u) * 10 * LNV_NS_PER_MS;
    t.use_spring = (c & 8u) != 0u;
    t.spring = lnv_spring_from_ratio(0.2f + (float)((c >> 4) & 3u) * 0.4f, 50.0f + (float)(c >> 6) * 400.0f);
    return t;
}

static void fzm_describe(FzmDesc_ *x, FzmIn_ *in, bool names)
{
    uint32_t i, k, prop;
    memset(x, 0, sizeof(*x));
    x->names = names;
    x->shadows[0].blur = 4.0f;
    x->shadows[0].color = lnv_color8(0u, 0u, 0u, 255u);
    x->shadows[1].blur = 9.0f;
    x->shadows[1].color = lnv_color8(255u, 0u, 0u, 128u);
    x->d = lnv_machine_desc_default();
    x->d.states = x->states;
    x->d.state_count = 1u + fzm_byte(in) % FZM_STATES;
    x->d.transitions = x->go;
    x->d.transition_count = fzm_byte(in) % (FZM_GOES + 1u);
    x->d.inputs = x->in;
    x->d.input_count = FZM_INPUTS;
    x->d.timing = fzm_timing(in);
    x->d.property_timings = x->part;
    for (i = 0u; i < FZM_INPUTS; ++i) {
        x->in[i].name = fzm_input(i);
        x->in[i].trigger = i >= 4u;
        x->in[i].initial = i == 0u ? lnv_value_bool(false) : i == 3u ? fzm_value(x, 4u, fzm_byte(in)) : lnv_value_float((float)(fzm_byte(in) % 8u));
        if (i == 2u && x->names) x->in[i].initial = lnv_value_enum(fzm_byte(in) % 3u);
    }
    for (i = 0u; i < x->d.state_count; ++i) {
        const uint32_t b = fzm_byte(in);
        LnvMachineState *s = &x->states[i];
        s->name = fzm_state(i);
        s->setters = x->setters[i];
        s->setter_count = b % (FZM_SETTERS + 1u);
        s->tracks = x->tracks[i];
        s->track_count = (b >> 4) % 3u;
        for (k = 0u; k < s->setter_count; ++k) {
            const uint32_t c = fzm_byte(in);
            prop = (c >> 3) % 10u;
            if (c != 253u && fzm_has(x, i, k, fzm_target(c), fzm_props[prop])) prop = 8u - k;
            if (c != 253u && fzm_has(x, i, k, fzm_target(c), fzm_props[prop])) break;
            x->setters[i][k].target = fzm_target(c);
            x->setters[i][k].property = fzm_props[prop];
            x->setters[i][k].value = fzm_value(x, prop, fzm_byte(in));
            if (c >= 200u) x->setters[i][k].input = fzm_input(prop == 4u ? 3u : !names ? 1u + (c & 1u) : prop == 5u ? 2u : 1u);
        }
        s->setter_count = k;
        for (k = 0u; k < s->track_count; ++k) {
            const uint32_t c = fzm_byte(in), e = fzm_byte(in);
            LnvMachineTrack *t = &x->tracks[i][k];
            prop = k == 0u ? (c >> 3) & 1u : 2u;
            t->target = fzm_target(c);
            t->property = fzm_props[prop];
            t->keyframes = x->keys[i][k];
            t->keyframe_count = 2u + (c >> 7);
            t->duration_ns = (int64_t)(e == 1u ? 0u : 1u + (e & 31u)) * 10 * LNV_NS_PER_MS;
            t->offset_ns = (int64_t)(e >> 5) * 10 * LNV_NS_PER_MS;
            t->repeat_count = (c & 64u) != 0u ? LNV_ANIM_REPEAT_INFINITE : e % 3u;
            t->essential = (c & 32u) != 0u;
            for (prop = 0u; prop < t->keyframe_count; ++prop) {
                x->keys[i][k][prop].time_norm = (float)prop / (float)(t->keyframe_count - 1u);
                x->keys[i][k][prop].value = lnv_anim_value_f32((float)(fzm_byte(in) & 3u) * 0.3f);
                x->keys[i][k][prop].easing = lnv_easing_preset(LNV_EASE_LINEAR);
            }
        }
    }
    for (i = 0u; i < x->d.transition_count; ++i) {
        const uint32_t b = fzm_byte(in), c = fzm_byte(in), e = fzm_byte(in), from = b % x->d.state_count;
        uint32_t to = (b >> 3) % x->d.state_count;
        LnvMachineTransition *t = &x->go[i];
        if (to == from && c != 255u) to = (to + 1u) % x->d.state_count;
        *t = lnv_machine_when((b & 64u) != 0u ? NULL : fzm_state(from), fzm_state(to), x->tests[i], c == 0u ? 0u : 1u + (c & 1u));
        for (k = 0u; k < 2u; ++k) {
            x->tests[i][k].input = fzm_input((c >> (2u + 2u * k)) & 1u);
            x->tests[i][k].op = (LnvMachineOp)((c >> 5) % 6u);
            x->tests[i][k].number = (float)(e & 7u);
            if (strcmp(x->tests[i][k].input, "i0") == 0) {
                x->tests[i][k].op &= 1u;
                x->tests[i][k].number = (float)(e & 1u);
            }
        }
        if ((b & 128u) != 0u) t->trigger = fzm_input(4u + (e >> 7));
        if ((e & 8u) != 0u) t->after_ns = (e & 16u) != 0u ? LNV_MACHINE_AFTER_TRACKS : (int64_t)(e >> 4) * 30 * LNV_NS_PER_MS;
        if ((e & 64u) != 0u) {
            x->timings[i] = fzm_timing(in);
            t->timing = &x->timings[i];
        }
        if ((c & 0xE0u) == 0xE0u) t->states = LNV_STATE_CHECKED;
    }
    if (x->d.state_count > 0u && x->states[0].setter_count > 0u) {
        x->part[0].target = x->setters[0][0].target;
        x->part[0].property = x->setters[0][0].property;
        x->part[0].timing = fzm_timing(in);
        x->d.property_timing_count = fzm_byte(in) & 1u;
    }
}

static void fzm_note(FzmRun_ *r, const void *what, size_t bytes)
{
    if (r->used + bytes > r->room) return;
    memcpy(r->out + r->used, what, bytes);
    r->used += bytes;
}

static void fzm_changed(LnvUi *ui, LnvUiEvent *e, void *user)
{
    FzmRun_ *r = (FzmRun_ *)user;
    const LnvMachineChangedEventArgs *a = (const LnvMachineChangedEventArgs *)e->args;
    if (++r->events > r->most || a->from == NULL || a->to == NULL || strcmp(a->from, a->to) == 0) abort();
    fzm_note(r, a->to, 2u);
    if (r->destroys && ++r->calls % 5u == 0u) {
        if (r->calls % 10u == 0u) (void)lnv_node_set_machine(ui, r->n[0], NULL);
        else lnv_node_destroy(ui, r->n[1u + r->calls % 3u]);
    }
}

static void fzm_look(FzmRun_ *r)
{
    static const LnvPropId numbers[4] = {LNV_PROP_OPACITY, LNV_PROP_TRANSLATE_X, LNV_PROP_ROTATE, LNV_PROP_SCALE};
    uint32_t i, k;
    for (i = 0u; i < FZM_NODES; ++i) {
        LnvValue v;
        if (!lnv_node_is_valid(r->ui, r->n[i])) continue;
        for (k = 0u; k < 4u; ++k) {
            if (lnv_node_get(r->ui, r->n[i], numbers[k], &v) != LNV_OK || v.type != LNV_VALUE_FLOAT || !isfinite(v.u.f)) abort();
            if (k == 0u && !(v.u.f >= 0.0f && v.u.f <= 1.0f)) abort();
            fzm_note(r, &v.u.f, sizeof(float));
        }
        if (lnv_node_get(r->ui, r->n[i], LNV_PROP_WIDTH, &v) != LNV_OK || !isfinite(v.u.length.value) || v.u.length.value < 0.0f) abort();
        fzm_note(r, &v.u.length.value, sizeof(float));
        if (lnv_node_get(r->ui, r->n[i], LNV_PROP_BOX_SHADOW, &v) != LNV_OK) abort();
        if (v.type == LNV_VALUE_SHADOWS && v.u.shadows.count > 0u && !isfinite(v.u.shadows.items[0].blur)) abort();
        for (k = 0u; k < 10u; ++k) {
            LnvPropertyInfo info;
            LnvPropId id = 0u;
            if (lnv_ui_find_property(r->ui, fzm_props[k], &id) != LNV_OK || lnv_ui_property_info(r->ui, id, &info) != LNV_OK) abort();
            if (lnv_node_get(r->ui, r->n[i], id, &v) != LNV_OK || v.type != info.type) abort();
            if (v.type == LNV_VALUE_ENUM && v.u.bits >= info.value_name_count) abort();
        }
    }
}

/* Whatever has gone and come since: the properties of the nodes that are there now belong to the machine whose state sets them. */
static void fzm_have(const FzmRun_ *r, const FzmDesc_ *x)
{
    const char *state = lnv_node_is_valid(r->ui, r->n[0]) ? lnv_node_machine_state(r->ui, r->n[0]) : NULL;
    uint32_t i, k;
    for (i = 0u; state != NULL && i < x->d.state_count; ++i) {
        for (k = 0u; k < x->states[i].setter_count; ++k) {
            if (x->setters[i][k].target != NULL && strcmp(x->setters[i][k].target, "c") == 0) return; /* two names for one node */
        }
        for (k = 0u; k < x->states[i].track_count; ++k) {
            if (x->tracks[i][k].target != NULL && strcmp(x->tracks[i][k].target, "c") == 0) return;
        }
    }
    for (i = 0u; state != NULL && strcmp(x->states[i].name, state) != 0; ++i) {}
    for (k = 0u; state != NULL && k < x->states[i].setter_count; ++k) {
        const char *target = x->setters[i][k].target;
        const LnvNode n = target != NULL ? lnv_ui_find(r->ui, r->n[0], target) : r->n[0];
        LnvPropId id = 0u;
        if (n.id == 0u) continue;
        if (lnv_ui_find_property(r->ui, x->setters[i][k].property, &id) != LNV_OK || lnv_node_value_source(r->ui, n, id) != LNV_SOURCE_MACHINE) abort();
    }
}

static LnvNode fzm_add(FzmRun_ *r, LnvNode parent, const char *name)
{
    LnvNode n = {0u};
    if (lnv_node_create(r->ui, LNV_WIDGET_COLUMN, &n) != LNV_OK) return n;
    if (lnv_node_append(r->ui, parent, n) != LNV_OK) {
        lnv_node_destroy(r->ui, n);
        n.id = 0u;
        return n;
    }
    (void)lnv_node_set_name(r->ui, n, name);
    return n;
}

/* False: the UI itself could not be made. */
static bool fzm_run(const uint8_t *data, size_t size, FzmRun_ *r, LnvTrackingAllocator *trk, uint8_t *out, size_t room)
{
    static const LnvLogSink quiet = {(uint32_t)sizeof(LnvLogSink), NULL, NULL, LNV_LOG_FATAL};
    FzmIn_ in;
    FzmDesc_ x;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvMachine *m = NULL;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvAllocStats st;
    uint32_t flags, step;
    in.at = data;
    in.end = data + size;
    flags = fzm_byte(&in);
    memset(r, 0, sizeof(*r));
    r->out = out;
    r->room = room;
    r->destroys = (flags & 4u) != 0u;
    if (lnv_tracking_allocator_init(trk, lnv_default_allocator()) != LNV_OK) return false;
    cd.allocator = &trk->iface;
    cd.log = &quiet;
    if (lnv_context_create(&cd, &r->ctx) != LNV_OK || lnv_ui_create(r->ctx, NULL, &r->ui) != LNV_OK) abort();
    if (lnv_ui_register_builtin_widgets(r->ui, LNV_WIDGETS_LAYOUT) != LNV_OK) abort();
    r->n[0] = fzm_add(r, lnv_ui_root(r->ui), "card");
    r->n[1] = fzm_add(r, r->n[0], "a");
    r->n[2] = fzm_add(r, r->n[0], "b");
    r->n[3] = fzm_add(r, r->n[1], "c");
    if (lnv_node_on(r->ui, r->n[0], LNV_UI_EVENT_MACHINE_CHANGED, 0u, fzm_changed, r, NULL) != LNV_OK) abort();
    lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(r->ui), (flags & 2u) != 0u);
    fi.width = fi.height = 200.0f;
    fzm_describe(&x, &in, (flags & 16u) != 0u);
    if ((flags & 1u) != 0u) lnv_tracking_allocator_fail_after(trk, (int64_t)fzm_byte(&in));
    if (lnv_machine_create(r->ctx, &x.d, &m) == LNV_OK) {
        (void)lnv_node_set_machine(r->ui, r->n[0], m);
        if ((flags & 8u) != 0u) (void)lnv_node_set_machine(r->ui, r->n[1], m);
        lnv_machine_release(m);
    }
#if defined(LNV_FUZZ_SAY)
    printf("%s\n", lnv_node_machine_state(r->ui, r->n[0]) != NULL ? "runs" : lnv_context_last_error(r->ctx));
#endif
    for (step = 0u; step < FZM_STEPS && in.at < in.end; ++step) {
        const uint32_t b = fzm_byte(&in);
        const LnvNode n = r->n[(b >> 7) & ((flags >> 3) & 1u)];
        switch (b & 15u) {
        case 0u: (void)lnv_node_machine_set_bool(r->ui, n, "i0", (b & 16u) != 0u); break;
        case 1u: (void)lnv_node_machine_set_number(r->ui, n, "i1", (float)((b >> 4) & 7u)); break;
        case 2u: {
            const LnvValue v = x.names ? lnv_value_enum(fzm_byte(&in) % 5u) : lnv_value_float((float)fzm_byte(&in) * 0.5f);
            (void)lnv_node_machine_set(r->ui, n, "i2", &v); /* there are only three names */
            break;
        }
        case 3u: {
            const LnvValue v = fzm_value(&x, 4u, fzm_byte(&in));
            (void)lnv_node_machine_set(r->ui, n, "i3", &v);
            break;
        }
        case 4u:
        case 5u: (void)lnv_node_machine_fire(r->ui, n, (b & 1u) != 0u ? "i5" : "i4"); break;
        case 6u: (void)lnv_node_machine_go(r->ui, n, fzm_state(b >> 4)); break;
        case 7u:
            r->most += LNV_MACHINE_MAX_HOPS;
            (void)lnv_node_machine_settle(r->ui, n);
            break;
        case 8u: (void)lnv_node_set_state(r->ui, n, LNV_STATE_CHECKED, (b & 16u) != 0u); break;
        case 9u: lnv_ui_finish_motion(r->ui); break;
        case 10u: {
            static const char *const names[3] = {"a", "b", "c"};
            const uint32_t which = 1u + (b >> 5) % 3u;
            const LnvNode parent = r->n[which == 3u ? 1u : 0u];
            if ((b & 16u) == 0u) lnv_node_destroy(r->ui, r->n[which]);
            else if (lnv_node_is_valid(r->ui, parent) && !lnv_node_is_valid(r->ui, r->n[which])) r->n[which] = fzm_add(r, parent, names[which - 1u]);
            break;
        }
        case 11u: (void)lnv_node_set_enum(r->ui, r->n[(b >> 4) & 3u], LNV_PROP_VISIBILITY, (b >> 6) % 3u); break;
        case 12u: {
            const LnvValue v = lnv_value_float((float)(b >> 4) * 0.0625f);
            (void)lnv_node_set(r->ui, r->n[1], LNV_PROP_OPACITY, &v);
            break;
        }
        default: {
            int64_t deadline = INT64_MAX;
            fi.time_ns += (int64_t)(b >> 4) * (b >= 240u ? 1000 : 7) * LNV_NS_PER_MS;
            r->events = 0u;
            r->most += (flags & 8u) != 0u ? 2u * LNV_MACHINE_MAX_HOPS : LNV_MACHINE_MAX_HOPS;
            if (lnv_ui_begin_frame(r->ui, &fi) != LNV_OK) abort();
            (void)lnv_ui_update(r->ui);
            r->most = 0u;
            (void)lnv_ui_needs_frame(r->ui, &deadline);
            fzm_look(r);
            break;
        }
        }
    }
    lnv_tracking_allocator_fail_after(trk, -1);
    if ((flags & 9u) == 0u) { /* one machine, and there has always been memory */
        for (step = 0u; step < 2u; ++step) {
            fi.time_ns += 16 * LNV_NS_PER_MS;
            r->events = 0u;
            r->most += LNV_MACHINE_MAX_HOPS;
            if (lnv_ui_begin_frame(r->ui, &fi) != LNV_OK || lnv_ui_update(r->ui) != LNV_OK) abort();
            r->most = 0u;
        }
        fzm_look(r);
        fzm_have(r, &x);
    }
    lnv_ui_destroy(r->ui);
    lnv_context_destroy(r->ctx);
    lnv_tracking_allocator_stats(trk, &st);
    if (st.live_count != 0u) abort();
    lnv_tracking_allocator_destroy(trk);
    return true;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    enum { ROOM = 64 * 1024 };
    static uint8_t seen[2][ROOM];
    static FzmRun_ r[2];
    LnvTrackingAllocator trk;
    if (data == NULL || size == 0u || size > 1024u) return 0;
    if (!fzm_run(data, size, &r[0], &trk, seen[0], ROOM)) return 0;
    if ((data[0] & 0x11u) != 0x10u) return 0;
    if (!fzm_run(data, size, &r[1], &trk, seen[1], ROOM)) return 0;
    if (r[0].used != r[1].used || memcmp(seen[0], seen[1], r[0].used) != 0) abort();
    return 0;
}
