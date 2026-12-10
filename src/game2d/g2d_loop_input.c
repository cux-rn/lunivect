/*
 * Lunivect Game2D - fixed-step simulation loop & timestamp-preserving input/action mapper
 * (T4-G2D-01, RFC-0020 §3–§4).
 * SPDX-License-Identifier: MIT
 */
#include "g2d_internal.h"

/* ==== 1. Fixed-Step Simulation Loop ====================================================== */

LnvResult lnv_g2d_loop_init(LnvG2dLoop *loop, const LnvG2dLoopDesc *desc)
{
    uint32_t max_steps;
    int64_t max_dt;
    if (loop == NULL || desc == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (desc->size != sizeof(LnvG2dLoopDesc)) return LNV_ERR_INVALID_ARGUMENT;
    if (desc->fixed_dt_ns <= 0 || desc->max_frame_dt_ns < 0) return LNV_ERR_INVALID_ARGUMENT;

    max_dt = desc->max_frame_dt_ns == 0 ? (100 * LNV_NS_PER_MS) : desc->max_frame_dt_ns;
    if (max_dt < desc->fixed_dt_ns) max_dt = desc->fixed_dt_ns;
    max_steps = desc->max_steps_per_frame == 0u ? 8u : desc->max_steps_per_frame;
    if (max_steps < 1u) max_steps = 1u;
    if (max_steps > 64u) max_steps = 64u;

    memset(loop, 0, sizeof(*loop));
    loop->fixed_dt_ns = desc->fixed_dt_ns;
    loop->max_frame_dt_ns = max_dt;
    loop->max_steps_per_frame = max_steps;
    return LNV_OK;
}

void lnv_g2d_loop_reset(LnvG2dLoop *loop, int64_t start_time_ns)
{
    if (loop == NULL) return;
    loop->initialized = true;
    loop->last_time_ns = start_time_ns;
    loop->accumulator_ns = 0;
    loop->sim_time_ns = 0;
    loop->tick_index = 0u;
}

LnvResult lnv_g2d_loop_advance(LnvG2dLoop *loop, int64_t current_time_ns,
                               LnvG2dStepFn step_fn, void *user,
                               LnvG2dLoopResult *out_result)
{
    uint32_t steps = 0u;
    bool clamped = false;
    int64_t dt;

    if (loop == NULL || loop->fixed_dt_ns <= 0) return LNV_ERR_INVALID_ARGUMENT;

    if (!loop->initialized) {
        loop->initialized = true;
        loop->last_time_ns = current_time_ns;
        if (out_result != NULL) {
            out_result->steps_executed = 0u;
            out_result->alpha = 0.0f;
            out_result->sim_time_ns = loop->sim_time_ns;
            out_result->tick_index = loop->tick_index;
            out_result->clamped = false;
        }
        return LNV_OK;
    }

    dt = current_time_ns - loop->last_time_ns;
    loop->last_time_ns = current_time_ns;
    if (dt < 0) dt = 0;
    if (dt > loop->max_frame_dt_ns) {
        dt = loop->max_frame_dt_ns;
        clamped = true;
    }

    loop->accumulator_ns += dt;
    while (loop->accumulator_ns >= loop->fixed_dt_ns && steps < loop->max_steps_per_frame) {
        loop->accumulator_ns -= loop->fixed_dt_ns;
        loop->tick_index += 1u;
        loop->sim_time_ns += loop->fixed_dt_ns;
        ++steps;
        if (step_fn != NULL) {
            step_fn(loop->fixed_dt_ns, loop->tick_index, user);
        }
    }

    if (loop->accumulator_ns >= loop->fixed_dt_ns) {
        loop->accumulator_ns %= loop->fixed_dt_ns;
        clamped = true;
    }

    if (out_result != NULL) {
        out_result->steps_executed = steps;
        out_result->alpha = (float)((double)loop->accumulator_ns / (double)loop->fixed_dt_ns);
        out_result->sim_time_ns = loop->sim_time_ns;
        out_result->tick_index = loop->tick_index;
        out_result->clamped = clamped;
    }
    return LNV_OK;
}

/* ==== 2. Timestamp-Preserving Input State & Action Mapping =============================== */

#define G2D_MAX_SCANCODES_  512u
#define G2D_EDGE_RING_CAP_  1024u

typedef struct G2dRecordedEdge_ {
    uint8_t         action;
    LnvG2dInputEdge edge;
} G2dRecordedEdge_;

struct LnvG2dInput {
    const LnvAllocator *alloc;
    bool                raw_keyboard_active;
    LnvVec2             pointer_pos;
    uint64_t            key_bits[G2D_MAX_SCANCODES_ / 64u];
    uint32_t            mouse_bits;

    LnvG2dBinding       bindings[LNV_G2D_MAX_ACTIONS][LNV_G2D_MAX_BINDINGS_PER_ACTION];
    uint8_t             binding_counts[LNV_G2D_MAX_ACTIONS];

    G2dRecordedEdge_    edges[G2D_EDGE_RING_CAP_];
    uint32_t            edge_count;
    uint16_t            per_action_edge_count[LNV_G2D_MAX_ACTIONS];
};

static bool g2d_key_is_held_(const LnvG2dInput *in, uint32_t sc)
{
    if (sc >= G2D_MAX_SCANCODES_) return false;
    return (in->key_bits[sc >> 6] & (UINT64_C(1) << (sc & 63u))) != 0u;
}

static void g2d_key_set_held_(LnvG2dInput *in, uint32_t sc, bool down)
{
    if (sc >= G2D_MAX_SCANCODES_) return;
    if (down) {
        in->key_bits[sc >> 6] |= (UINT64_C(1) << (sc & 63u));
    } else {
        in->key_bits[sc >> 6] &= ~(UINT64_C(1) << (sc & 63u));
    }
}

static bool g2d_mouse_is_held_(const LnvG2dInput *in, uint32_t btn)
{
    if (btn == 0u || btn > 32u) return false;
    return (in->mouse_bits & (1u << (btn - 1u))) != 0u;
}

static void g2d_mouse_set_held_(LnvG2dInput *in, uint32_t btn, bool down)
{
    if (btn == 0u || btn > 32u) return;
    if (down) {
        in->mouse_bits |= (1u << (btn - 1u));
    } else {
        in->mouse_bits &= ~(1u << (btn - 1u));
    }
}

static void g2d_record_action_edge_(LnvG2dInput *in, uint32_t action, const LnvG2dInputEdge *edge)
{
    if (action >= LNV_G2D_MAX_ACTIONS) return;
    if (in->edge_count >= G2D_EDGE_RING_CAP_) return;
    if (in->per_action_edge_count[action] >= LNV_G2D_MAX_EDGES_PER_FRAME) return;
    in->edges[in->edge_count].action = (uint8_t)action;
    in->edges[in->edge_count].edge = *edge;
    in->edge_count += 1u;
    in->per_action_edge_count[action] += 1u;
}

static void g2d_dispatch_binding_edge_(LnvG2dInput *in, LnvG2dBindingKind kind, uint32_t code,
                                       bool pressed, bool is_repeat, int64_t timestamp_ns)
{
    uint32_t a, b;
    LnvG2dInputEdge e;
    e.timestamp_ns = timestamp_ns;
    e.scancode = code;
    e.pressed = pressed;
    e.is_repeat = is_repeat;
    e.synthetic = false;

    for (a = 0u; a < LNV_G2D_MAX_ACTIONS; ++a) {
        uint8_t n = in->binding_counts[a];
        for (b = 0u; b < n; ++b) {
            if (in->bindings[a][b].kind == kind && in->bindings[a][b].code == code) {
                g2d_record_action_edge_(in, a, &e);
                break;
            }
        }
    }
}

LnvResult lnv_g2d_input_create(LnvContext *ctx, LnvG2dInput **out_input)
{
    const LnvAllocator *alloc;
    LnvG2dInput *in;
    if (out_input != NULL) *out_input = NULL;
    if (ctx == NULL || out_input == NULL) return LNV_ERR_INVALID_ARGUMENT;
    alloc = lnv_context_allocator(ctx);
    in = (LnvG2dInput *)lnv_alloc(alloc, sizeof(LnvG2dInput), LNV_ALIGNOF(LnvG2dInput));
    if (in == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(in, 0, sizeof(*in));
    in->alloc = alloc;
    *out_input = in;
    return LNV_OK;
}

void lnv_g2d_input_destroy(LnvG2dInput *input)
{
    if (input == NULL) return;
    lnv_free(input->alloc, input, sizeof(LnvG2dInput), LNV_ALIGNOF(LnvG2dInput));
}

LnvResult lnv_g2d_input_bind(LnvG2dInput *input, LnvG2dAction action, LnvG2dBinding binding)
{
    uint8_t i, n;
    if (input == NULL || action >= LNV_G2D_MAX_ACTIONS) return LNV_ERR_INVALID_ARGUMENT;
    if (binding.kind != LNV_G2D_BIND_SCANCODE && binding.kind != LNV_G2D_BIND_MOUSE_BUTTON) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (binding.kind == LNV_G2D_BIND_SCANCODE && binding.code >= G2D_MAX_SCANCODES_) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (binding.kind == LNV_G2D_BIND_MOUSE_BUTTON && (binding.code == 0u || binding.code > 32u)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    n = input->binding_counts[action];
    for (i = 0u; i < n; ++i) {
        if (input->bindings[action][i].kind == binding.kind &&
            input->bindings[action][i].code == binding.code) {
            return LNV_OK; /* already bound */
        }
    }
    if (n >= LNV_G2D_MAX_BINDINGS_PER_ACTION) return LNV_ERR_LIMIT_EXCEEDED;
    input->bindings[action][n] = binding;
    input->binding_counts[action] = (uint8_t)(n + 1u);
    return LNV_OK;
}

LnvResult lnv_g2d_input_unbind_all(LnvG2dInput *input, LnvG2dAction action)
{
    if (input == NULL || action >= LNV_G2D_MAX_ACTIONS) return LNV_ERR_INVALID_ARGUMENT;
    input->binding_counts[action] = 0u;
    return LNV_OK;
}

void lnv_g2d_input_set_raw_keyboard_active(LnvG2dInput *input, bool active)
{
    if (input == NULL) return;
    input->raw_keyboard_active = active;
}

void lnv_g2d_input_begin_frame(LnvG2dInput *input)
{
    if (input == NULL) return;
    input->edge_count = 0u;
    memset(input->per_action_edge_count, 0, sizeof(input->per_action_edge_count));
}

void lnv_g2d_input_push_key_edge(LnvG2dInput *input, uint32_t scancode,
                                 bool pressed, bool is_repeat, int64_t timestamp_ns)
{
    if (input == NULL || scancode >= G2D_MAX_SCANCODES_) return;
    g2d_key_set_held_(input, scancode, pressed);
    g2d_dispatch_binding_edge_(input, LNV_G2D_BIND_SCANCODE, scancode, pressed, is_repeat, timestamp_ns);
}

void lnv_g2d_input_push_event(LnvG2dInput *input, const LnvEvent *ev)
{
    if (input == NULL || ev == NULL) return;
    switch (ev->type) {
    case LNV_EVENT_KEY_DOWN:
        if (!input->raw_keyboard_active) {
            lnv_g2d_input_push_key_edge(input, ev->u.key.scancode, true,
                                        ev->u.key.repeat, ev->timestamp_ns);
        }
        break;
    case LNV_EVENT_KEY_UP:
        if (!input->raw_keyboard_active) {
            lnv_g2d_input_push_key_edge(input, ev->u.key.scancode, false,
                                        false, ev->timestamp_ns);
        }
        break;
    case LNV_EVENT_POINTER_MOVE:
        input->pointer_pos = lnv_vec2(ev->u.pointer.x, ev->u.pointer.y);
        break;
    case LNV_EVENT_POINTER_DOWN:
        input->pointer_pos = lnv_vec2(ev->u.pointer.x, ev->u.pointer.y);
        if (ev->u.pointer.button != LNV_BUTTON_NONE) {
            g2d_mouse_set_held_(input, ev->u.pointer.button, true);
            g2d_dispatch_binding_edge_(input, LNV_G2D_BIND_MOUSE_BUTTON, ev->u.pointer.button,
                                       true, false, ev->timestamp_ns);
        }
        break;
    case LNV_EVENT_POINTER_UP:
        input->pointer_pos = lnv_vec2(ev->u.pointer.x, ev->u.pointer.y);
        if (ev->u.pointer.button != LNV_BUTTON_NONE) {
            g2d_mouse_set_held_(input, ev->u.pointer.button, false);
            g2d_dispatch_binding_edge_(input, LNV_G2D_BIND_MOUSE_BUTTON, ev->u.pointer.button,
                                       false, false, ev->timestamp_ns);
        }
        break;
    case LNV_EVENT_WINDOW_FOCUS_LOST: {
        /* RFC-0018 §3.3 / RFC-0020 §4: emit synthetic release for every held action, then clear all held state. */
        uint32_t a, b;
        for (a = 0u; a < LNV_G2D_MAX_ACTIONS; ++a) {
            uint8_t n = input->binding_counts[a];
            for (b = 0u; b < n; ++b) {
                LnvG2dBinding bd = input->bindings[a][b];
                bool held = (bd.kind == LNV_G2D_BIND_SCANCODE)
                                ? g2d_key_is_held_(input, bd.code)
                                : g2d_mouse_is_held_(input, bd.code);
                if (held) {
                    LnvG2dInputEdge synth;
                    synth.timestamp_ns = ev->timestamp_ns;
                    synth.scancode = bd.code;
                    synth.pressed = false;
                    synth.is_repeat = false;
                    synth.synthetic = true;
                    g2d_record_action_edge_(input, a, &synth);
                    break;
                }
            }
        }
        memset(input->key_bits, 0, sizeof(input->key_bits));
        input->mouse_bits = 0u;
        break;
    }
    default:
        break;
    }
}

bool lnv_g2d_input_action_down(const LnvG2dInput *input, LnvG2dAction action)
{
    uint8_t i, n;
    if (input == NULL || action >= LNV_G2D_MAX_ACTIONS) return false;
    n = input->binding_counts[action];
    for (i = 0u; i < n; ++i) {
        LnvG2dBinding bd = input->bindings[action][i];
        if (bd.kind == LNV_G2D_BIND_SCANCODE && g2d_key_is_held_(input, bd.code)) return true;
        if (bd.kind == LNV_G2D_BIND_MOUSE_BUTTON && g2d_mouse_is_held_(input, bd.code)) return true;
    }
    return false;
}

bool lnv_g2d_input_action_pressed(const LnvG2dInput *input, LnvG2dAction action,
                                  int64_t *out_timestamp_ns)
{
    uint32_t i;
    if (input == NULL || action >= LNV_G2D_MAX_ACTIONS) return false;
    for (i = 0u; i < input->edge_count; ++i) {
        if ((uint32_t)input->edges[i].action == action &&
            input->edges[i].edge.pressed && !input->edges[i].edge.is_repeat) {
            if (out_timestamp_ns != NULL) *out_timestamp_ns = input->edges[i].edge.timestamp_ns;
            return true;
        }
    }
    return false;
}

bool lnv_g2d_input_action_released(const LnvG2dInput *input, LnvG2dAction action,
                                   int64_t *out_timestamp_ns)
{
    uint32_t i;
    if (input == NULL || action >= LNV_G2D_MAX_ACTIONS) return false;
    for (i = 0u; i < input->edge_count; ++i) {
        if ((uint32_t)input->edges[i].action == action && !input->edges[i].edge.pressed) {
            if (out_timestamp_ns != NULL) *out_timestamp_ns = input->edges[i].edge.timestamp_ns;
            return true;
        }
    }
    return false;
}

uint32_t lnv_g2d_input_action_edges(const LnvG2dInput *input, LnvG2dAction action,
                                    LnvG2dInputEdge *out_edges, uint32_t max_edges)
{
    uint32_t i, total = 0u;
    if (input == NULL || action >= LNV_G2D_MAX_ACTIONS) return 0u;
    for (i = 0u; i < input->edge_count; ++i) {
        if ((uint32_t)input->edges[i].action == action) {
            if (out_edges != NULL && total < max_edges) {
                out_edges[total] = input->edges[i].edge;
            }
            ++total;
        }
    }
    return total;
}

LnvVec2 lnv_g2d_input_pointer_pos(const LnvG2dInput *input)
{
    if (input == NULL) return lnv_vec2(0.0f, 0.0f);
    return input->pointer_pos;
}
