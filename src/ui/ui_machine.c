/*
 * Lunivect UI - state machines of nodes (RFC-0058, T6-PAR-10)
 * SPDX-License-Identifier: MIT
 *
 * A property that a machine has something to do with has a slot, which hangs behind the animation slots of its node. What it shows
 * is where it goes to (the state, or its own value) and what is left of the way there, so nothing jumps, and what it goes to may move
 * itself. A slot that moves has an entry in `moves`; one that has arrived at its own value is given back.
 *
 * Handlers of the application run whenever a property changes: after lnv_uima_show_ and lnv_uima_drop_ look everything up again.
 */
#include "ui_inspect_bridge.h"
#include "ui_machine_internal.h"
#include "ui_machine_layout.h"
#include "../animation/anim_peek.h"

#include <math.h>
#include <string.h>

#define LNV_UIMA_NONE_ LNV_UI_ANIM_SLOT_NONE            /* no slot, no move */
#define LNV_UIMA_GAP_NS_ (100LL * LNV_NS_PER_MS)        /* after a longer pause what has been interrupted goes on from now */
#define LNV_UIMA_STILL_NS_ (34LL * LNV_NS_PER_MS)       /* an input that has not changed for so long has been at rest */
#define LNV_UIMA_LESS_NS_ (150LL * LNV_NS_PER_MS)       /* with reduced motion no color takes longer */
#define LNV_UIMA_BEND_ 3.0f                             /* how far a speed can carry something, in ways */

/* LnvUiMaMove_::kind: what is left of the way after a time. */
#define LNV_UIMA_REST_ 0u                               /* nothing; there is only a track */
#define LNV_UIMA_CURVE_ 1u                              /* an easing, from rest */
#define LNV_UIMA_BENT_ 2u                               /* the cubic that begins with a speed and ends without */
#define LNV_UIMA_SPRING_ 3u
#define LNV_UIMA_WAIT_ 4u                               /* all of it: there is nothing between the two values */

struct LnvUiMachine_;

typedef struct LnvUiMaSlot_ {
    LnvNode node;
    const LnvUiPropEntry_ *pe;           /* NULL: this is the node that has `of` */
    struct LnvUiMachine_ *of;            /* NULL: the node is going away and shows this until it has left; or the slot is free */
    uint32_t next;                       /* of the node, with LNV_UI_MACHINE_SLOT_; of the free ones, without */
    uint32_t move;
    uint16_t part;
    bool has_val;
    bool let_go;                         /* the node lives, but not its machine: the next step gives it its own value back */
    LnvUiStoredVal_ val;
} LnvUiMaSlot_;

typedef struct LnvUiMaMove_ {
    uint32_t slot, pass;
    uint8_t kind;
    bool wide;                           /* `ends` are there */
    LnvLengthUnit unit;
    LnvAnimValueType type;
    int64_t start_ns, duration_ns;       /* of the way; before it begins, all of it is left */
    float d0[6];                         /* the way, in the channels of LnvAnimValue */
    float v0[6];                         /* the speed it begins with: SPRING per second, BENT per duration */
    LnvEasing easing;
    LnvSpringParams spring;
    const LnvMachineTrk_ *track;         /* what it goes to, until it is over; NULL: the state */
    int64_t track_ns;                    /* when it begins */
    const LnvMachineTiming *timing;      /* for the way from its last keyframe to the state */
    LnvUiFxAnim_ *lists;                 /* shadows and filters: d0[0] is 1, and the way is between these */
    LnvUiWideEnds_ ends;
} LnvUiMaMove_;

typedef struct LnvUiMaInput_ {
    LnvUiStoredVal_ val;
    LnvUiSpeed_ *speed;                  /* NULL: nothing follows it that could go on with it */
    bool changed;
} LnvUiMaInput_;

typedef struct LnvUiMaPart_ {
    LnvNode node;                        /* id 0: not there */
    LnvNode refused;                     /* that one cannot have it, and that has been said; another one is asked again */
    const LnvUiPropEntry_ *pe;           /* NULL: nobody has registered it yet */
    uint32_t slot;                       /* LNV_UIMA_NONE_: the property has its own value */
    bool seen;                           /* before the state changed */
    bool again;                          /* there was no memory for its value */
} LnvUiMaPart_;

typedef struct LnvUiMachine_ {
    LnvMachine *m;
    LnvNode node;
    uint32_t at;                         /* in LnvUiMachines_::entries */
    uint32_t slot;                       /* the one of the node itself */
    size_t bytes;
    int64_t entered_ns;
    uint16_t state, go;
    uint16_t was, by;                    /* for the inspector: the last transition, and the trigger that it has taken */
    uint8_t how;
    uint16_t fired[LNV_MACHINE_MAX_FIRED];
    uint8_t fired_count;
    bool first;                          /* it has not run yet: what it shows first is there at once */
    bool stopped, told;                  /* more than LNV_MACHINE_MAX_HOPS; and that has been said */
    bool running, dead;
    uint32_t missing;                    /* parts whose node is not there */
    bool laid_out;                       /* a layout has it: `find` says what a target is, and NULL that there is none any more */
    LnvNode (*find)(void *user, const char *target);
    void *find_user;
    LnvUiMaInput_ *inputs;
    LnvUiMaPart_ *parts;
    struct LnvUiMachine_ *next_dead;
} LnvUiMachine_;

typedef struct LnvUiMaEntry_ {
    LnvUiMachine_ *in;                   /* NULL: gone */
    int64_t due_ns;                      /* when a transition has waited long enough */
    bool pending;
} LnvUiMaEntry_;

typedef struct LnvUiMaEvent_ {
    LnvNode node;
    LnvMachine *m;                       /* retained: the names are its */
    uint16_t from, to, trigger;
} LnvUiMaEvent_;

typedef struct LnvUiMachines_ {
    LnvUiMachineHead_ head;
    LnvVec slots, moves, entries;        /* entries: in the order in which the nodes got their machines */
    LnvVec events, sent;
    uint32_t free_slot;
    uint32_t holes;                      /* entries that are gone */
    uint32_t missing;                    /* of all machines */
    uint32_t pass, cursor;               /* lnv_uima_go_ */
    uint32_t depth;                      /* > 0: a machine that goes is only marked */
    bool rescan;                         /* a move before `cursor` has gone, and another one has its place */
    bool pending, due_stale, letting_go, less, full;
    int64_t last_ns, due_ns;
    uint64_t clock;
    bool timed;
    LnvUiMachine_ *dead;
} LnvUiMachines_;

static int64_t lnv_uima_min_(int64_t a, int64_t b) { return a < b ? a : b; }
static int64_t lnv_uima_max_(int64_t a, int64_t b) { return a > b ? a : b; }

static LnvUiMachines_ *lnv_uima_all_(const LnvUi *ui) { return (LnvUiMachines_ *)(void *)ui->machines; }
static LnvUiMaSlot_ *lnv_uima_slot_(const LnvUiMachines_ *ms, uint32_t at) { return LNV_VEC_AT(&ms->slots, LnvUiMaSlot_, at); }
static LnvUiMaMove_ *lnv_uima_move_(const LnvUiMachines_ *ms, uint32_t at) { return LNV_VEC_AT(&ms->moves, LnvUiMaMove_, at); }
static LnvUiMaEntry_ *lnv_uima_entry_(const LnvUiMachines_ *ms, uint32_t at) { return LNV_VEC_AT(&ms->entries, LnvUiMaEntry_, at); }
static int64_t lnv_uima_now_(const LnvUi *ui) { return ui->has_frame ? ui->frame.time_ns : 0; }

static const char *lnv_uima_name_(const LnvUi *ui, LnvNode node)
{
    const char *name = lnv_node_name(ui, node);
    return name != NULL ? name : "(no name)";
}

static void lnv_uima_wake_(LnvUiMachines_ *ms, const LnvUiMachine_ *in)
{
    lnv_uima_entry_(ms, in->at)->pending = true;
    ms->pending = true;
}

/* ==== Slots and moves ======================================================================== */

/* Where the first slot of a machine hangs at `n`, or would. */
static uint32_t *lnv_uima_first_(const LnvUi *ui, LnvUiNode_ *n)
{
    uint32_t *link = &n->first_anim_slot;
    while (*link < ui->anim_slots.count) link = &LNV_VEC_AT(&ui->anim_slots, LnvUiAnimSlot_, *link)->next_node_slot;
    return link;
}

static uint32_t lnv_uima_next_slot_(const LnvUiMachines_ *ms, uint32_t at)
{
    const uint32_t next = lnv_uima_slot_(ms, at)->next;
    return next != LNV_UIMA_NONE_ ? next & ~LNV_UI_MACHINE_SLOT_ : LNV_UIMA_NONE_;
}

static uint32_t lnv_uima_first_slot_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const uint32_t at = *lnv_uima_first_(ui, (LnvUiNode_ *)(uintptr_t)n);
    return at != LNV_UIMA_NONE_ ? at & ~LNV_UI_MACHINE_SLOT_ : LNV_UIMA_NONE_;
}

static const LnvUiStoredVal_ *lnv_uima_value_(const LnvUi *ui, uint32_t slot, LnvPropId prop)
{
    const LnvUiMachines_ *ms = lnv_uima_all_(ui);
    uint32_t at = slot & ~LNV_UI_MACHINE_SLOT_;
    for (; at != LNV_UIMA_NONE_; at = lnv_uima_next_slot_(ms, at)) {
        const LnvUiMaSlot_ *s = lnv_uima_slot_(ms, at);
        if (s->has_val && s->pe->id == prop) return &s->val;
    }
    return NULL;
}

static LnvUiMachine_ *lnv_uima_of_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiMachines_ *ms = lnv_uima_all_(ui);
    uint32_t at = ms != NULL ? lnv_uima_first_slot_(ui, n) : LNV_UIMA_NONE_;
    for (; at != LNV_UIMA_NONE_; at = lnv_uima_next_slot_(ms, at)) {
        const LnvUiMaSlot_ *s = lnv_uima_slot_(ms, at);
        if (s->pe == NULL) return s->of;
    }
    return NULL;
}

/* LNV_UIMA_NONE_: no memory. It hangs at `n`. */
static uint32_t lnv_uima_slot_new_(LnvUi *ui, LnvUiMachines_ *ms, LnvUiNode_ *n)
{
    uint32_t at = ms->free_slot, *first = lnv_uima_first_(ui, n);
    LnvUiMaSlot_ *s;
    if (at == LNV_UIMA_NONE_) {
        void *room;
        if (ms->slots.count >= LNV_UI_MACHINE_SLOT_ - 1u || lnv_vec_emplace(&ms->slots, &room) != LNV_OK) return LNV_UIMA_NONE_;
        at = (uint32_t)ms->slots.count - 1u;
        s = lnv_uima_slot_(ms, at);
    } else {
        s = lnv_uima_slot_(ms, at);
        ms->free_slot = s->next;
    }
    memset(s, 0, sizeof(*s));
    s->node = n->self_handle;
    s->move = LNV_UIMA_NONE_;
    s->next = *first;
    *first = at | LNV_UI_MACHINE_SLOT_;
    return at;
}

/* It hangs nowhere any more. */
static void lnv_uima_slot_free_(LnvUi *ui, LnvUiMachines_ *ms, uint32_t at)
{
    LnvUiMaSlot_ *s = lnv_uima_slot_(ms, at);
    lnv_uival_free_(ui, &s->val);
    memset(s, 0, sizeof(*s));
    s->move = LNV_UIMA_NONE_;
    s->next = ms->free_slot;
    ms->free_slot = at;
}

static void lnv_uima_unlink_(LnvUi *ui, LnvUiMachines_ *ms, LnvUiNode_ *n, uint32_t at)
{
    uint32_t *link = lnv_uima_first_(ui, n);
    while (*link != LNV_UIMA_NONE_ && (*link & ~LNV_UI_MACHINE_SLOT_) != at) link = &lnv_uima_slot_(ms, *link & ~LNV_UI_MACHINE_SLOT_)->next;
    if (*link != LNV_UIMA_NONE_) *link = lnv_uima_slot_(ms, at)->next;
}

/* It shows what it shows and moves no more. */
static void lnv_uima_halt_(LnvUi *ui, LnvUiMachines_ *ms, uint32_t slot)
{
    LnvUiMaSlot_ *s = lnv_uima_slot_(ms, slot);
    const uint32_t at = s->move, last = (uint32_t)ms->moves.count - 1u;
    if (at == LNV_UIMA_NONE_) return;
    lnv_uifx_anim_free_(ui, lnv_uima_move_(ms, at)->lists);
    s->move = LNV_UIMA_NONE_;
    if (at != last) lnv_uima_slot_(ms, lnv_uima_move_(ms, last)->slot)->move = at;
    lnv_vec_swap_remove(&ms->moves, at);
    if (at < ms->cursor) ms->rescan = true;
}

/* `v`, or how far it is between `lists`, is what the property shows now. */
static void lnv_uima_show_(LnvUi *ui, LnvUiMachines_ *ms, uint32_t slot, const LnvValue *v, const LnvUiFxAnim_ *lists, float how_far)
{
    LnvUiMaSlot_ *s = lnv_uima_slot_(ms, slot);
    LnvUiNode_ *n = lnv_ui_get_node_(ui, s->node);
    const LnvUiPropEntry_ *pe = s->pe;
    bool covered;
    if (n == NULL) return;
    if (lists == NULL && s->has_val) {
        LnvValue was;
        lnv_uival_materialize_(ui, &s->val, &was);
        if (lnv_uival_pub_equals_(&was, v)) return;
    }
    covered = lnv_uianim_has_explicit_anim_(ui, n, pe->id);
    if (!covered) lnv_uianim_record_(ui, n, pe);
    if (lists != NULL) {
        lnv_uifx_anim_step_(lists, how_far, &s->val);
    } else if (lnv_uival_copy_in_(ui, v, &s->val) != LNV_OK) {
        ms->full = true;
        if (s->of != NULL) {
            s->of->parts[s->part].again = true;
            lnv_uima_wake_(ms, s->of);
        }
        return;
    }
    s->has_val = true;
    if (covered) return;
    lnv_uiprop_refresh_hot_prop_(ui, n, pe);
    (void)lnv_uiprop_notify_change_(ui, n, pe);
    if (pe->id == LNV_PROP_ENABLED && ui->popups.count > 0u) lnv_uipop_close_disabled_anchors_(ui);
}

/* The property has its own value again. */
static void lnv_uima_drop_(LnvUi *ui, LnvUiMachines_ *ms, uint32_t slot)
{
    LnvUiMaSlot_ *s = lnv_uima_slot_(ms, slot);
    LnvUiNode_ *n = lnv_ui_get_node_(ui, s->node);
    const LnvUiPropEntry_ *pe = s->pe;
    const bool shown = n != NULL && s->has_val && !lnv_uianim_has_explicit_anim_(ui, n, pe->id);
    if (s->of != NULL) s->of->parts[s->part].slot = LNV_UIMA_NONE_;
    lnv_uima_halt_(ui, ms, slot);
    if (shown) lnv_uianim_record_(ui, n, pe);
    if (n != NULL) lnv_uima_unlink_(ui, ms, n, slot);
    lnv_uima_slot_free_(ui, ms, slot);
    if (!shown) return;
    lnv_uiprop_refresh_hot_prop_(ui, n, pe);
    (void)lnv_uiprop_notify_change_(ui, n, pe);
}

/* The property of `part` belongs to the machine from now on, and shows what it has shown. False: no memory. */
static bool lnv_uima_take_(LnvUi *ui, LnvUiMachines_ *ms, LnvUiMachine_ *in, uint32_t part, LnvUiNode_ *n)
{
    LnvUiMaPart_ *p = &in->parts[part];
    LnvUiMaSlot_ *s;
    LnvValue own;
    uint32_t at;
    if (p->slot != LNV_UIMA_NONE_) return true;
    if (lnv_uianim_has_explicit_anim_(ui, n, p->pe->id)) (void)lnv_uiprop_eval_below_(ui, n, p->pe, &own);
    else (void)lnv_uiprop_eval_(ui, n, p->pe, &own);
    at = lnv_uima_slot_new_(ui, ms, n);
    if (at != LNV_UIMA_NONE_) {
        s = lnv_uima_slot_(ms, at);
        if (lnv_uival_copy_in_(ui, &own, &s->val) == LNV_OK) {
            s->pe = p->pe;
            s->of = in;
            s->part = (uint16_t)part;
            s->has_val = true;
            p->slot = at;
            lnv_uianim_cancel_transition_(ui, n->self_handle, p->pe->id);
            return true;
        }
        lnv_uima_unlink_(ui, ms, n, at);
        lnv_uima_slot_free_(ui, ms, at);
    }
    ms->full = p->again = true;
    lnv_uima_wake_(ms, in);
    return false;
}

/* ==== Values ================================================================================= */

/* What `state` says of the property: a number into LnvMachine::sets, or LNV_MACHINE_NONE_, also if its input has no value yet. */
static uint32_t lnv_uima_set_of_(const LnvUiMachine_ *in, uint32_t state, uint32_t part)
{
    const uint32_t set = lnv_machine_cell_(in->m, state, part)->set;
    const uint32_t i = set != LNV_MACHINE_NONE_ ? in->m->sets[set].input : LNV_MACHINE_NONE_;
    return i != LNV_MACHINE_NONE_ && in->inputs[i].val.type == LNV_VALUE_NONE ? LNV_MACHINE_NONE_ : set;
}

/* What an input or an animation gives, as a value that the property can have. */
static void lnv_uima_fit_(const LnvUiPropEntry_ *pe, LnvValue *v)
{
    float *x = NULL;
    uint32_t i, count = 0u;
    if (v->type == LNV_VALUE_COLOR_WIDE && pe->type == LNV_VALUE_BRUSH) lnv_uival_wide_to_brush_(v);
    if (v->type == LNV_VALUE_FLOAT && pe->type == LNV_VALUE_LENGTH) {
        const float dip = v->u.f;
        v->type = LNV_VALUE_LENGTH;
        v->u.length = lnv_length_dp(dip);
    }
    switch (v->type) {
    case LNV_VALUE_FLOAT: v->u.f = lnv_clampf(v->u.f, pe->min_value, pe->max_value); break;
    case LNV_VALUE_LENGTH:
        if (pe->id != LNV_PROP_WIDTH && pe->id != LNV_PROP_HEIGHT && pe->id != LNV_PROP_MIN_WIDTH && pe->id != LNV_PROP_MIN_HEIGHT &&
            pe->id != LNV_PROP_MAX_WIDTH && pe->id != LNV_PROP_MAX_HEIGHT) break;
        x = &v->u.length.value;
        count = 1u;
        break;
    case LNV_VALUE_THICKNESS:
        if (pe->id != LNV_PROP_PADDING && pe->id != LNV_PROP_BORDER_THICKNESS) break;
        x = &v->u.thickness.left;
        count = 4u;
        break;
    case LNV_VALUE_CORNER_RADII: x = &v->u.radii.top_left; count = 4u; break;
    case LNV_VALUE_SIZE: x = &v->u.vec2.x; count = 2u; break;
    default: break;
    }
    for (i = 0u; i < count; ++i) x[i] = lnv_maxf(x[i], 0.0f);
}

/* What the property goes to when no track plays: what the state says, or its own value. */
static void lnv_uima_goal_(const LnvUi *ui, const LnvUiMachine_ *in, uint32_t part, const LnvUiNode_ *n, LnvValue *out)
{
    const uint32_t set = lnv_uima_set_of_(in, in->state, part);
    const LnvMachineSet_ *s = set != LNV_MACHINE_NONE_ ? &in->m->sets[set] : NULL;
    if (s == NULL) {
        (void)lnv_uiprop_eval_below_(ui, n, in->parts[part].pe, out);
        return;
    }
    if (s->input != LNV_MACHINE_NONE_) lnv_uival_materialize_(ui, &in->inputs[s->input].val, out);
    else *out = s->value.val;
    lnv_uima_fit_(in->parts[part].pe, out);
}

/* False: it is over, and `out` its last keyframe. */
static bool lnv_uima_track_at_(const LnvMachineTrk_ *t, int64_t since_ns, LnvAnimValue *out)
{
    const int64_t since = lnv_uima_max_(since_ns, 0), round = since / t->duration_ns;
    const bool there = t->repeat_count == LNV_ANIM_REPEAT_INFINITE || round <= (int64_t)t->repeat_count;
    (void)lnv_anim_track_sample(&t->track, there ? (float)((double)(since - round * t->duration_ns) / (double)t->duration_ns) : 1.0f, out);
    return there;
}

static bool lnv_uima_endless_(const LnvMachineTrk_ *t) { return t->repeat_count == LNV_ANIM_REPEAT_INFINITE; }

/* The keyframes of `mv` are over at `now`: since *end. */
static bool lnv_uima_played_(const LnvUiMaMove_ *mv, int64_t now, int64_t *end)
{
    const LnvMachineTrk_ *t = mv != NULL ? mv->track : NULL;
    if (t == NULL || lnv_uima_endless_(t) || now < mv->track_ns || (now - mv->track_ns) / t->duration_ns <= (int64_t)t->repeat_count) return false;
    *end = mv->track_ns + ((int64_t)t->repeat_count + 1) * t->duration_ns;
    return true;
}

/* How much of the way is left at `now`; true: nothing. */
static bool lnv_uima_left_(const LnvUiMaMove_ *mv, int64_t now, float d[6])
{
    const int64_t t = now - mv->start_ns;
    const bool delayed = t < 0;
    float s, a, b;
    uint32_t k;
    bool over = true;
    memset(d, 0, 6u * sizeof(float));
    if (mv->kind == LNV_UIMA_REST_) return true;
    if (mv->kind == LNV_UIMA_SPRING_ && !delayed) {
        for (k = 0u; k < 6u; ++k) {
            LnvSpringSample at;
            if (mv->d0[k] == 0.0f && mv->v0[k] == 0.0f) continue;
            lnv_spring_eval(&mv->spring, mv->d0[k], 0.0f, mv->v0[k], (double)t * 1e-9, &at);
            d[k] = at.value;
            over = over && at.settled;
        }
        return over;
    }
    if (!delayed && t >= mv->duration_ns) return true;
    s = delayed ? 0.0f : (float)((double)t / (double)mv->duration_ns);
    if (mv->kind == LNV_UIMA_BENT_) {
        a = 1.0f - s * s * (3.0f - 2.0f * s);
        b = delayed ? 0.0f : s * (1.0f - s) * (1.0f - s);
    } else {
        a = delayed ? 1.0f : 1.0f - lnv_ease_eval(&mv->easing, s);
        b = 0.0f;
    }
    for (k = 0u; k < 6u; ++k) d[k] = mv->d0[k] * a + mv->v0[k] * b;
    return false;
}

/* The speed of an easing at `s`, in ways per duration. */
static float lnv_uima_slope_(const LnvEasing *e, float s)
{
    const float lo = lnv_maxf(s - 1.0f / 1024.0f, 0.0f), hi = lnv_minf(s + 1.0f / 1024.0f, 1.0f);
    return e->kind == LNV_EASE_STEPS ? 0.0f : (lnv_ease_eval(e, hi) - lnv_ease_eval(e, lo)) / (hi - lo);
}

/* Adds what `mv` moves per second at `at_ns`. False: it does not move, or not yet. */
static bool lnv_uima_speed_(const LnvUiMaMove_ *mv, int64_t at_ns, float v[6])
{
    const int64_t t = at_ns - mv->start_ns;
    bool moves = false;
    uint32_t k;
    if (t >= 0 && mv->kind != LNV_UIMA_REST_ && mv->kind != LNV_UIMA_WAIT_) {
        const float per_s = mv->duration_ns > 0 ? (float)(1.0e9 / (double)mv->duration_ns) : 0.0f;
        const float s = mv->duration_ns > 0 ? lnv_minf((float)((double)t / (double)mv->duration_ns), 1.0f) : 1.0f;
        const float slope = mv->kind == LNV_UIMA_CURVE_ ? lnv_uima_slope_(&mv->easing, s) : 0.0f;
        moves = true;
        for (k = 0u; k < 6u; ++k) {
            if (mv->kind == LNV_UIMA_SPRING_) {
                LnvSpringSample at;
                lnv_spring_eval(&mv->spring, mv->d0[k], 0.0f, mv->v0[k], (double)t * 1e-9, &at);
                v[k] += at.velocity;
            } else if (mv->kind == LNV_UIMA_BENT_) {
                v[k] += (mv->d0[k] * 6.0f * s * (s - 1.0f) + mv->v0[k] * (1.0f - s) * (1.0f - 3.0f * s)) * per_s;
            } else {
                v[k] -= mv->d0[k] * slope * per_s;
            }
        }
    }
    if (mv->track != NULL && at_ns >= mv->track_ns) {
        const int64_t since = at_ns - mv->track_ns, step = lnv_uima_min_(LNV_NS_PER_MS, mv->track->duration_ns / 2 + 1);
        const int64_t in_round = since % mv->track->duration_ns, from = in_round >= step ? since - step : since;
        LnvAnimValue a, b;
        float ca[6], cb[6];
        const bool there = lnv_uima_track_at_(mv->track, from, &a) && lnv_uima_track_at_(mv->track, from + step, &b);
        moves = true;
        if (there) {
            lnv_anim_value_to_channels_(&a, LNV_ANIM_COLOR_OKLAB, ca);
            lnv_anim_value_to_channels_(&b, LNV_ANIM_COLOR_OKLAB, cb);
            for (k = 0u; k < 6u; ++k) v[k] += (cb[k] - ca[k]) * (float)(1.0e9 / (double)step);
        }
    }
    return moves;
}

static LnvVec2 lnv_uima_input_at_(const LnvUiMaInput_ *i)
{
    if (i->val.type == LNV_VALUE_FLOAT) return lnv_vec2(i->val.u.f, 0.0f);
    return i->val.type == LNV_VALUE_LENGTH ? lnv_vec2(i->val.u.length.value, 0.0f) : i->val.u.vec2;
}

/* How fast the input moves that `set` follows, if there is one: what was shown last, not the value that has just been set. */
static LnvVec2 lnv_uima_input_speed_(const LnvUi *ui, const LnvUiMachine_ *in, uint32_t set)
{
    const uint32_t i = set != LNV_MACHINE_NONE_ ? in->m->sets[set].input : LNV_MACHINE_NONE_;
    LnvUiSpeed_ *s = i != LNV_MACHINE_NONE_ ? in->inputs[i].speed : NULL;
    if (s == NULL || s->count == 0u) return lnv_vec2(0.0f, 0.0f);
    if (lnv_uima_now_(ui) - s->samples[s->count - 1u].time_ns > LNV_UIMA_STILL_NS_) {
        lnv_uispeed_add_(s, lnv_uima_now_(ui), s->samples[s->count - 1u].at);
    }
    return lnv_uispeed_now_(s);
}

/* ==== Ways ==================================================================================== */

static bool lnv_uima_keeps_(const LnvUiPropEntry_ *pe) /* moves also with reduced motion (RFC-0046 section 7) */
{
    return pe->type == LNV_VALUE_COLOR || pe->type == LNV_VALUE_BRUSH || pe->id == LNV_PROP_OPACITY;
}

/* Somebody can see it. What is only now being shown has no place yet: without `itself`, look around it. */
static bool lnv_uima_seen_(const LnvUi *ui, const LnvUiNode_ *n, bool itself)
{
    uint32_t guard = 0u;
    while (n != NULL && guard++ <= LNV_UI_MAX_DEPTH + 2u) {
        const bool shows = n->layout_cache.visibility == 0u;
        if ((n->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u || (itself && !shows) || (shows && !n->layout.has_arranged)) return false;
        if ((n->flags & (LNV_UI_NODE_FLAG_ROOT | LNV_UI_NODE_FLAG_VIEWPORT_ROOT | LNV_UI_NODE_FLAG_POPUP_ROOT)) != 0u) return true;
        itself = true;
        n = lnv_ui_get_node_(ui, n->parent);
    }
    return false;
}

static const LnvMachineTrk_ *lnv_uima_track_of_(const LnvUi *ui, const LnvUiMachine_ *in, uint32_t part)
{
    const uint32_t t = lnv_machine_cell_(in->m, in->state, part)->track;
    return t != LNV_MACHINE_NONE_ && (!ui->less_motion || in->m->tracks[t].essential) ? &in->m->tracks[t] : NULL;
}

static LnvUiMaMove_ *lnv_uima_moving_(const LnvUiMachines_ *ms, uint32_t slot)
{
    const uint32_t at = slot != LNV_UIMA_NONE_ ? lnv_uima_slot_(ms, slot)->move : LNV_UIMA_NONE_;
    return at != LNV_UIMA_NONE_ ? lnv_uima_move_(ms, at) : NULL;
}

/* `way` is what the slot does from now on; it takes over what is in it. False: no memory. */
static bool lnv_uima_set_way_(LnvUi *ui, LnvUiMachines_ *ms, const LnvUiMaMove_ *way)
{
    LnvUiMaMove_ *mv = lnv_uima_moving_(ms, way->slot);
    if (mv != NULL) {
        lnv_uifx_anim_free_(ui, mv->lists);
        *mv = *way;
        return true;
    }
    if (lnv_vec_push(&ms->moves, way) != LNV_OK) return false;
    lnv_uima_slot_(ms, way->slot)->move = (uint32_t)ms->moves.count - 1u;
    return true;
}

static void lnv_uima_advance_(LnvUi *ui, LnvUiMachines_ *ms, uint32_t slot, int64_t now, bool to_end);

/* The property is where it goes to. Only a track without an end plays; with `enter`, from its beginning. */
static void lnv_uima_place_(LnvUi *ui, LnvUiMachines_ *ms, LnvUiMachine_ *in, uint32_t part, bool enter)
{
    LnvUiMaPart_ *p = &in->parts[part];
    LnvUiNode_ *n = lnv_ui_get_node_(ui, p->node);
    const LnvMachineTrk_ *track = lnv_uima_track_of_(ui, in, part);
    LnvUiMaMove_ *mv;
    LnvValue goal;
    if (n == NULL) return;
    p->again = false;
    if (track != NULL && !lnv_uima_endless_(track)) track = NULL;
    if (track == NULL && lnv_uima_set_of_(in, in->state, part) == LNV_MACHINE_NONE_) {
        if (p->slot != LNV_UIMA_NONE_) lnv_uima_drop_(ui, ms, p->slot);
        return;
    }
    if (!lnv_uima_take_(ui, ms, in, part, n)) return;
    mv = lnv_uima_moving_(ms, p->slot);
    if (track != NULL && (enter || mv == NULL || mv->track != track)) {
        LnvUiMaMove_ way;
        memset(&way, 0, sizeof(way));
        way.slot = p->slot;
        way.pass = ms->pass;
        way.type = track->track.keyframes[0].value.type;
        way.track = track;
        way.track_ns = lnv_uima_now_(ui) + track->offset_ns;
        way.timing = &in->m->timing;
        if (lnv_uima_set_way_(ui, ms, &way)) {
            lnv_uima_advance_(ui, ms, p->slot, lnv_uima_now_(ui), true);
            return;
        }
    } else if (track != NULL) {
        lnv_uima_advance_(ui, ms, p->slot, lnv_uima_now_(ui), true);
        return;
    }
    lnv_uima_halt_(ui, ms, p->slot);
    lnv_uima_goal_(ui, in, part, n, &goal);
    lnv_uima_show_(ui, ms, p->slot, &goal, NULL, 0.0f);
}

/* The way from what the slot of `part` shows to where it goes in this state, which was `was` before. False: it is there already.
 * After keyframes it begins with the last one, whatever the last picture was, and stands still there. */
static bool lnv_uima_aim_(LnvUi *ui, LnvUiMachines_ *ms, LnvUiMachine_ *in, uint32_t part, const LnvUiNode_ *n, uint32_t was,
                          const LnvMachineTiming *tm, const LnvMachineTrk_ *track, LnvUiMaMove_ *way)
{
    const LnvUiPropEntry_ *pe = in->parts[part].pe;
    LnvUiMaSlot_ *s = lnv_uima_slot_(ms, in->parts[part].slot);
    const LnvUiMaMove_ *mv = lnv_uima_moving_(ms, in->parts[part].slot);
    const int64_t now = lnv_uima_now_(ui);
    int64_t end = 0;
    const bool played = lnv_uima_played_(mv, now, &end);
    float from[6], to[6], left[6] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f}, speed[6] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    LnvLengthUnit unit = LNV_UNIT_DP, to_unit = LNV_UNIT_DP;
    LnvAnimValue a, b;
    LnvValue shown, goal;
    bool numbers, moves = mv != NULL && !played && lnv_uima_speed_(mv, ms->last_ns, speed), any = false;
    uint32_t k;

    lnv_uival_materialize_(ui, &s->val, &shown);
    if (played) {
        (void)lnv_uima_track_at_(mv->track, now - mv->track_ns, &a);
        lnv_uival_from_anim_(pe->type, LNV_UNIT_DP, &a, &shown);
        if (lnv_uima_left_(mv, end, left)) memset(left, 0, sizeof(left));
    }
    if (mv == NULL || mv->track == NULL) {
        const LnvVec2 v = lnv_uima_input_speed_(ui, in, lnv_machine_cell_(in->m, was, part)->set);
        speed[0] += v.x;
        speed[1] += v.y;
        moves = moves || v.x != 0.0f || v.y != 0.0f;
    }
    memset(&b, 0, sizeof(b));
    memset(way, 0, sizeof(*way));
    way->slot = in->parts[part].slot;
    way->pass = ms->pass;
    way->track = track;
    way->track_ns = track != NULL ? now + track->offset_ns : 0;
    way->timing = tm;
    way->easing = tm->easing;
    way->spring = tm->spring;
    way->duration_ns = tm->use_spring ? 0 : tm->duration_ns;
    way->kind = tm->use_spring ? LNV_UIMA_SPRING_ : LNV_UIMA_CURVE_;
    if (ui->less_motion) {
        if (tm->use_spring) way->easing = lnv_easing_preset(LNV_EASE_STANDARD);
        way->duration_ns = tm->use_spring ? LNV_UIMA_LESS_NS_ : lnv_uima_min_(tm->duration_ns, LNV_UIMA_LESS_NS_);
        way->kind = LNV_UIMA_CURVE_;
    }
    if (played && was == in->state) way->start_ns = now - end <= LNV_UIMA_GAP_NS_ ? end : now;
    else way->start_ns = !moves ? now + tm->delay_ns : now - ms->last_ns <= LNV_UIMA_GAP_NS_ ? ms->last_ns : now;

    numbers = lnv_uival_to_anim_(&shown, &a, &unit);
    if (track != NULL) {
        b = track->track.keyframes[0].value;
        numbers = numbers && a.type == b.type;
        to_unit = LNV_UNIT_DP;
        lnv_uival_from_anim_(pe->type, LNV_UNIT_DP, &b, &goal);
    } else {
        const LnvVec2 v = lnv_uima_input_speed_(ui, in, lnv_machine_cell_(in->m, in->state, part)->set);
        lnv_uima_goal_(ui, in, part, n, &goal);
        numbers = numbers && lnv_uival_to_anim_(&goal, &b, &to_unit) && a.type == b.type;
        speed[0] -= v.x;
        speed[1] -= v.y;
    }
    way->type = track != NULL || numbers ? b.type : 0u;
    way->unit = to_unit;
    if (numbers && unit == to_unit && ((pe->flags & LNV_PROP_ANIMATABLE) != 0u || pe->type == LNV_VALUE_BRUSH)) {
        const float seconds = (float)((double)way->duration_ns * 1e-9);
        lnv_anim_value_to_channels_(&a, LNV_ANIM_COLOR_OKLAB, from);
        lnv_anim_value_to_channels_(&b, LNV_ANIM_COLOR_OKLAB, to);
        for (k = 0u; k < 6u; ++k) {
            way->d0[k] = from[k] + left[k] - to[k];
            if (way->kind == LNV_UIMA_SPRING_ && (moves || tm->delay_ns == 0)) { /* it may be only the goal that moves */
                way->v0[k] = speed[k];
            } else if (moves) {
                const float most = LNV_UIMA_BEND_ * lnv_maxf(fabsf(way->d0[k]), mv != NULL ? fabsf(mv->d0[k]) : 0.0f);
                way->v0[k] = lnv_clampf(speed[k] * seconds, -most, most);
            }
            any = any || way->d0[k] != 0.0f || way->v0[k] != 0.0f;
        }
        for (k = 0u; k < 6u && way->kind == LNV_UIMA_CURVE_; ++k) {
            if (way->v0[k] != 0.0f) way->kind = LNV_UIMA_BENT_;
        }
        way->wide = b.type == LNV_ANIM_VALUE_COLOR && lnv_uianim_wide_ends_(&shown, &goal, &a, &b, &way->ends);
    } else if (track == NULL && !lnv_uival_pub_equals_(&shown, &goal)) {
        LnvUiStoredVal_ list;
        any = true;
        if ((shown.type == LNV_VALUE_SHADOWS || shown.type == LNV_VALUE_FILTERS) && shown.type == goal.type &&
            lnv_uifx_anim_create_(ui, &shown, &goal, &way->lists, &list) == LNV_OK) {
            lnv_uival_free_(ui, &s->val);
            s->val = list;
            way->d0[0] = 1.0f;
        } else {
            /* Nothing in between. It changes when the way begins; what disappears waits until the rest is over. */
            way->kind = LNV_UIMA_WAIT_;
            if (pe->id != LNV_PROP_VISIBILITY || goal.u.bits == 0u) any = way->start_ns > now;
        }
    }
    if (any && way->kind == LNV_UIMA_CURVE_ && way->duration_ns == 0 && way->start_ns <= now) any = false;
    if (ui->less_motion && !lnv_uima_keeps_(pe)) any = false; /* an essential track: there is no way to its beginning */
    if (!any) {
        lnv_uifx_anim_free_(ui, way->lists);
        way->lists = NULL;
        way->kind = LNV_UIMA_REST_;
    }
    return any;
}

static void lnv_uima_begin_(LnvUi *ui, LnvUiMachines_ *ms, LnvUiMachine_ *in, uint32_t part, uint32_t was, const LnvMachineTiming *tm, bool enter)
{
    LnvUiMaPart_ *p = &in->parts[part];
    LnvUiNode_ *n = lnv_ui_get_node_(ui, p->node);
    const LnvMachineTrk_ *track = enter ? lnv_uima_track_of_(ui, in, part) : NULL;
    LnvUiMaMove_ way;
    if (n == NULL) return;
    if (p->seen && (!ui->less_motion || track != NULL || lnv_uima_keeps_(p->pe))) {
        if (!lnv_uima_take_(ui, ms, in, part, n)) return;
        if ((lnv_uima_aim_(ui, ms, in, part, n, was, tm, track, &way) || track != NULL)) {
            if (lnv_uima_set_way_(ui, ms, &way)) return;
            lnv_uifx_anim_free_(ui, way.lists);
        }
    }
    lnv_uima_place_(ui, ms, in, part, enter);
}

/* The property of `slot` one step further; or, with `to_end`, where it goes to. */
static void lnv_uima_advance_(LnvUi *ui, LnvUiMachines_ *ms, uint32_t slot, int64_t now, bool to_end)
{
    LnvUiMaSlot_ *s = lnv_uima_slot_(ms, slot);
    LnvUiMaMove_ *mv = lnv_uima_moving_(ms, slot);
    LnvUiMachine_ *in = s->of;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, s->node);
    const uint32_t part = s->part;
    LnvAnimValue a;
    LnvValue v;
    float left[6], at[6];
    uint32_t k;
    bool over;
    if (mv == NULL || in == NULL || n == NULL) return;
    if (ui->less_motion && !(mv->track != NULL ? mv->track->essential : lnv_uima_keeps_(s->pe))) {
        lnv_uima_place_(ui, ms, in, part, false);
        return;
    }
    if (mv->track != NULL) {
        const bool endless = lnv_uima_endless_(mv->track);
        if (endless && !to_end && !lnv_uima_seen_(ui, n, true)) { /* it goes on from here when it is seen again */
            mv->track_ns += now - ms->last_ns;
            mv->start_ns += now - ms->last_ns;
            return;
        }
        if (!lnv_uima_track_at_(mv->track, now - mv->track_ns, &a) || (to_end && !endless)) {
            in->parts[part].seen = !to_end;
            lnv_uima_begin_(ui, ms, in, part, in->state, mv->timing, false);
            if (!in->dead && in->parts[part].slot == slot && (mv = lnv_uima_moving_(ms, slot)) != NULL) mv->pass = ms->pass - 1u;
            return;
        }
    } else {
        LnvLengthUnit unit = LNV_UNIT_DP;
        if (mv->lists == NULL) {
            lnv_uima_goal_(ui, in, part, n, &v);
            if (!lnv_uival_to_anim_(&v, &a, &unit) || a.type != mv->type || unit != mv->unit) to_end = true;
        }
    }
    over = lnv_uima_left_(mv, now, left) || to_end;
    if (over && mv->track == NULL) {
        lnv_uima_place_(ui, ms, in, part, false);
        return;
    }
    if (mv->lists != NULL) {
        lnv_uima_show_(ui, ms, slot, NULL, mv->lists, 1.0f - left[0]);
        return;
    }
    if (over) {
        mv->kind = LNV_UIMA_REST_;
        memset(left, 0, sizeof(left));
    }
    lnv_anim_value_to_channels_(&a, LNV_ANIM_COLOR_OKLAB, at);
    for (k = 0u; k < 6u; ++k) at[k] += left[k];
    a = lnv_anim_channels_to_value_(mv->type, LNV_ANIM_COLOR_OKLAB, at);
    lnv_uival_from_anim_(s->pe->type, mv->unit, &a, &v);
    if (a.type == LNV_ANIM_VALUE_COLOR) lnv_uianim_widen_(mv->wide ? &mv->ends : NULL, a.v.color, &v);
    lnv_uima_fit_(s->pe, &v);
    lnv_uima_show_(ui, ms, slot, &v, NULL, 0.0f);
}

/* Something else of the same node is on its way: what disappears waits for it. */
static bool lnv_uima_waits_(const LnvUiMachines_ *ms, const LnvUiMaMove_ *mv, int64_t now)
{
    const LnvUiMaSlot_ *s = lnv_uima_slot_(ms, mv->slot);
    const LnvUiMachine_ *in = s->of;
    uint32_t k;
    if (mv->start_ns > now) return true;
    for (k = 0u; in != NULL && s->pe->id == LNV_PROP_VISIBILITY && k < in->m->part_count; ++k) {
        const LnvUiMaMove_ *other = in->parts[k].node.id == s->node.id ? lnv_uima_moving_(ms, in->parts[k].slot) : NULL;
        if (other != NULL && other->kind != LNV_UIMA_WAIT_ && (other->kind != LNV_UIMA_REST_ || (other->track != NULL && !lnv_uima_endless_(other->track)))) {
            return true;
        }
    }
    return false;
}

/* Everything that moves, one step; first what has a way, then what waits for that. */
static void lnv_uima_go_(LnvUi *ui, LnvUiMachines_ *ms, int64_t now, bool to_end)
{
    uint32_t round;
    for (round = 0u; round < 2u; ++round) {
        const uint32_t pass = ++ms->pass;
        ms->cursor = 0u;
        while (ms->cursor < ms->moves.count) {
            LnvUiMaMove_ *mv = lnv_uima_move_(ms, ms->cursor);
            const uint32_t slot = mv->slot;
            if (mv->pass == pass || (mv->kind == LNV_UIMA_WAIT_) != (round == 1u) || (round == 1u && !to_end && lnv_uima_waits_(ms, mv, now))) {
                ms->cursor++;
                continue;
            }
            mv->pass = pass;
            if (round == 0u) lnv_uima_advance_(ui, ms, slot, now, to_end);
            else lnv_uima_place_(ui, ms, lnv_uima_slot_(ms, slot)->of, lnv_uima_slot_(ms, slot)->part, false);
            if (ms->rescan) ms->cursor = 0u;
            ms->rescan = false;
        }
        ms->cursor = 0u;
    }
}

/* ==== Transitions ============================================================================ */

static bool lnv_uima_test_(const LnvUiMachine_ *in, const LnvMachineTst_ *t)
{
    const LnvUiStoredVal_ *v = &in->inputs[t->input].val;
    const float x = v->type == LNV_VALUE_BOOL ? (v->u.b ? 1.0f : 0.0f) : v->u.f;
    switch (t->op) {
    case LNV_MACHINE_EQ: return x == t->number;
    case LNV_MACHINE_NE: return x != t->number;
    case LNV_MACHINE_LT: return x < t->number;
    case LNV_MACHINE_LE: return x <= t->number;
    case LNV_MACHINE_GT: return x > t->number;
    default: return x >= t->number;
    }
}

/* The first transition with `trigger` that is possible. `io_due`: made earlier if one before it only has to wait. */
static const LnvMachineTr_ *lnv_uima_next_(const LnvUi *ui, const LnvUiMachine_ *in, LnvStates states, uint32_t trigger, int64_t now, int64_t *io_due)
{
    const LnvMachine *m = in->m;
    uint32_t i, k;
    for (i = 0u; i < m->transition_count; ++i) {
        const LnvMachineTr_ *t = &m->transitions[i];
        const int64_t wait = t->after_ns == LNV_MACHINE_AFTER_TRACKS ? m->states[in->state].played_ns[ui->less_motion ? 1 : 0] : t->after_ns;
        if (t->after_ns == LNV_MACHINE_ONLY_GO || t->trigger != trigger || (t->from != LNV_MACHINE_NONE_ && t->from != in->state) ||
            (states & t->states) != t->states) {
            continue;
        }
        for (k = 0u; k < t->test_count && lnv_uima_test_(in, &t->tests[k]); ++k) {}
        if (k < t->test_count) continue;
        if (now - in->entered_ns >= wait) return t;
        if (trigger == LNV_MACHINE_NONE_) *io_due = lnv_uima_min_(*io_due, in->entered_ns + wait);
    }
    return NULL;
}

/* There is room for the event. */
static void lnv_uima_hop_(const LnvUi *ui, LnvUiMachines_ *ms, LnvUiMachine_ *in, uint32_t to, uint32_t trigger, uint8_t how)
{
    LnvUiMaEvent_ e;
    memset(&e, 0, sizeof(e));
    e.node = in->node;
    e.m = in->m;
    e.from = in->state;
    e.to = (uint16_t)to;
    e.trigger = (uint16_t)trigger;
    lnv_machine_retain(e.m);
    if (lnv_vec_push(&ms->events, &e) != LNV_OK) lnv_machine_release(e.m);
    in->was = in->state;
    in->by = (uint16_t)trigger;
    in->how = how;
    in->state = (uint16_t)to;
    in->entered_ns = lnv_uima_now_(ui);
}

/* As many transitions as are possible. Returns how many; `out_by`: the last of them, NULL if nobody has described it. */
static uint32_t lnv_uima_walk_(const LnvUi *ui, LnvUiMachines_ *ms, LnvUiMachine_ *in, LnvStates states, int64_t now, const LnvMachineTr_ **out_by)
{
    const LnvMachine *m = in->m;
    const uint32_t before = in->state, fired = in->fired_count;
    int64_t due = INT64_MAX;
    uint32_t hops = 0u, i;
    bool stop = false;
    *out_by = NULL;
    if (in->go != LNV_MACHINE_NONE_ && in->go != in->state) {
        for (i = 0u; i < m->transition_count && *out_by == NULL; ++i) {
            const LnvMachineTr_ *t = &m->transitions[i];
            if (t->to == in->go && (t->from == LNV_MACHINE_NONE_ || t->from == before)) *out_by = t;
        }
        lnv_uima_hop_(ui, ms, in, in->go, LNV_MACHINE_NONE_, LNV_UI_INSP_GO_);
        hops++;
    }
    in->go = LNV_MACHINE_NONE_;
    in->fired_count = 0u;
    for (i = 0u; i <= fired && !stop; ++i) {
        uint32_t trigger = i < fired ? in->fired[i] : LNV_MACHINE_NONE_;
        for (;;) {
            const LnvMachineTr_ *t;
            due = INT64_MAX;
            t = lnv_uima_next_(ui, in, states, trigger, now, &due);
            if (t == NULL || t->to == in->state) {
                if (trigger == LNV_MACHINE_NONE_) break;
            } else if (hops == LNV_MACHINE_MAX_HOPS) {
                stop = true;
                break;
            } else {
                lnv_uima_hop_(ui, ms, in, t->to, trigger, trigger != LNV_MACHINE_NONE_ ? LNV_UI_INSP_TRIGGER_ : t->after_ns != 0 ? LNV_UI_INSP_TIME_ : LNV_UI_INSP_CONDITION_);
                *out_by = t;
                hops++;
            }
            trigger = LNV_MACHINE_NONE_;
        }
    }
    if (stop && !in->told) {
        const LnvUiMaEvent_ *e = LNV_VEC_AT(&ms->events, LnvUiMaEvent_, ms->events.count - 1u);
        lnv_log_write(lnv_context_log_sink(ui->ctx), LNV_LOG_ERROR, "ui", NULL, 0,
                      "the state machine of '%s' has taken %u transitions in one update and stops in '%s'; before that it was in '%s'",
                      lnv_uima_name_(ui, in->node), (unsigned)LNV_MACHINE_MAX_HOPS, m->states[e->to].name, m->states[e->from].name);
    }
    in->stopped = in->told = stop;
    if (stop) due = INT64_MAX;
    {
        LnvUiMaEntry_ *e = lnv_uima_entry_(ms, in->at);
        if (e->due_ns == ms->due_ns && due > e->due_ns) ms->due_stale = true;
        e->due_ns = due;
        if (due < ms->due_ns) ms->due_ns = due;
    }
    return hops;
}

/* The property of `part` goes to the same in both states, so it goes on as it is. */
static bool lnv_uima_same_(const LnvUi *ui, const LnvUiMachines_ *ms, const LnvUiMachine_ *in, uint32_t part, uint32_t was)
{
    const LnvUiMaMove_ *mv = lnv_uima_moving_(ms, in->parts[part].slot);
    const uint32_t a = lnv_uima_set_of_(in, was, part), b = lnv_uima_set_of_(in, in->state, part);
    if ((mv != NULL && mv->track != NULL) || lnv_uima_track_of_(ui, in, part) != NULL) return false;
    if (a == b) return true;
    if (a == LNV_MACHINE_NONE_ || b == LNV_MACHINE_NONE_ || in->m->sets[a].input != in->m->sets[b].input) return false;
    return in->m->sets[a].input != LNV_MACHINE_NONE_ || lnv_uival_pub_equals_(&in->m->sets[a].value.val, &in->m->sets[b].value.val);
}

/* What has happened to `in`, and what follows from it. With `at_once` everything is in its place afterwards. */
static LnvResult lnv_uima_run_(LnvUi *ui, LnvUiMachines_ *ms, LnvUiMachine_ *in, bool at_once)
{
    const LnvMachine *m = in->m;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, in->node);
    const int64_t now = lnv_uima_now_(ui);
    const uint32_t was = in->state;
    const LnvMachineTr_ *by;
    uint32_t hops, k;
    if (n == NULL || in->running) return LNV_OK;
    if (lnv_vec_reserve(&ms->events, ms->events.count + LNV_MACHINE_MAX_HOPS) != LNV_OK) { /* no event is lost: another time */
        ms->pending = true;
        return LNV_ERR_OUT_OF_MEMORY;
    }
    lnv_uima_entry_(ms, in->at)->pending = false;
    in->running = true;
    hops = lnv_uima_walk_(ui, ms, in, n->states, now, &by);
    at_once = at_once || in->first;
    in->first = false;
    for (k = 0u; k < m->part_count; ++k) {
        n = lnv_ui_get_node_(ui, in->parts[k].node);
        in->parts[k].seen = n != NULL && lnv_uima_seen_(ui, n, false);
    }
    for (k = 0u; k < m->part_count && !in->dead; ++k) {
        const LnvUiMaPart_ *p = &in->parts[k];
        const uint32_t set = lnv_uima_set_of_(in, in->state, k);
        if (p->node.id == 0u) continue;
        if (at_once || p->again) {
            lnv_uima_place_(ui, ms, in, k, hops > 0u);
        } else if (hops > 0u && !lnv_uima_same_(ui, ms, in, k, was)) {
            lnv_uima_begin_(ui, ms, in, k, was, lnv_machine_timing_of_(m, by, k), true);
        } else if (set != LNV_MACHINE_NONE_ && m->sets[set].input != LNV_MACHINE_NONE_ && in->inputs[m->sets[set].input].changed &&
                   lnv_uima_moving_(ms, p->slot) == NULL) {
            lnv_uima_place_(ui, ms, in, k, false);
        }
    }
    for (k = 0u; k < m->input_count && !in->dead; ++k) {
        LnvUiMaInput_ *i = &in->inputs[k];
        if (i->speed != NULL) {
            if (at_once || (m->states[in->state].follows >> k & 1u) == 0u) i->speed->count = 0u;
            if ((m->states[in->state].follows >> k & 1u) != 0u && (i->changed || i->speed->count == 0u)) {
                lnv_uispeed_add_(i->speed, now, lnv_uima_input_at_(i));
            }
        }
        i->changed = false;
    }
    in->running = false;
    return LNV_OK;
}

/* ==== Nodes ================================================================================== */

/* What the user changes in the control itself: a state that had it would take it away from them. */
static bool lnv_uima_is_the_users_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId id)
{
    const LnvWidgetClassId kind = lnv_ui_kind_(ui, n);
    switch (id) {
    case LNV_PROP_CHECKED:
    case LNV_PROP_SELECTED_INDEX:
    case LNV_PROP_SCROLL_OFFSET:
    case LNV_PROP_OPEN:
    case LNV_PROP_DATE:
    case LNV_PROP_DATE_TIME:
    case LNV_PROP_COLOR:
    case LNV_PROP_FAMILY:
    case LNV_PROP_SPLIT_VIEW_SIZE:
    case LNV_PROP_SPLIT_VIEW_COLLAPSED:
    case LNV_PROP_NAME_COLUMN_RATIO: return true;
    case LNV_PROP_VALUE:
    case LNV_PROP_INDETERMINATE: return kind != LNV_WIDGET_PROGRESS_BAR;
    case LNV_PROP_TEXT: return kind == LNV_WIDGET_TEXT_FIELD || kind == LNV_WIDGET_TEXT_AREA || kind == LNV_WIDGET_COMBO_BOX;
    default: return false;
    }
}

/* The machine, but for `in` and `gone`, that has this property of `node`: one of the nodes around it, or its own. */
static const LnvUiMachine_ *lnv_uima_rival_(const LnvUi *ui, const LnvUiMachine_ *in, const LnvUiMachine_ *gone, LnvNode node, const LnvUiPropEntry_ *pe)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    uint32_t guard = 0u, k;
    while (n != NULL && guard++ <= LNV_UI_MAX_DEPTH + 2u) {
        const LnvUiMachine_ *other = lnv_uima_of_(ui, n);
        for (k = 0u; other != NULL && other != in && other != gone && k < other->m->part_count; ++k) {
            if (other->parts[k].node.id == node.id && other->parts[k].pe == pe) return other;
        }
        n = lnv_ui_get_node_(ui, n->parent);
    }
    return NULL;
}

/* An input of this type gives values that the property can have. */
static bool lnv_uima_follows_(const LnvUiPropEntry_ *pe, LnvValueType type)
{
    return type == pe->type || (type == LNV_VALUE_FLOAT && pe->type == LNV_VALUE_LENGTH) ||
           (type == LNV_VALUE_COLOR_WIDE && (pe->type == LNV_VALUE_COLOR || pe->type == LNV_VALUE_BRUSH));
}

/* Whether the property can have `io_v` of an input. Numbers, and all that a layout gives, are brought into its range. */
static LnvResult lnv_uima_bears_(const LnvUi *ui, const LnvUiMachine_ *in, const LnvUiPropEntry_ *pe, LnvValue *io_v)
{
    if (in->laid_out || io_v->type == LNV_VALUE_FLOAT) lnv_uima_fit_(pe, io_v);
    return lnv_uival_validate_(ui, pe, io_v);
}

/* Whether the property can have what the states say, and what their inputs have now. The node has nothing to do with it. */
static LnvResult lnv_uima_suits_(LnvUi *ui, const LnvUiMachine_ *in, uint32_t part, const LnvUiPropEntry_ *pe)
{
    const LnvMachine *m = in->m;
    uint32_t i;
    for (i = 0u; i < m->state_count; ++i) {
        const LnvMachineCell_ *c = lnv_machine_cell_(m, i, part);
        const LnvMachineSet_ *s = c->set != LNV_MACHINE_NONE_ ? &m->sets[c->set] : NULL;
        LnvResult r = LNV_OK;
        LnvValue v;
        if (s != NULL && s->input != LNV_MACHINE_NONE_) {
            lnv_uival_materialize_(ui, &in->inputs[s->input].val, &v);
            if (!lnv_uima_follows_(pe, m->inputs[s->input].initial.val.type)) {
                v = m->inputs[s->input].initial.val;
                r = LNV_ERR_INVALID_ARGUMENT;
            } else if (v.type != LNV_VALUE_NONE) {
                r = lnv_uima_bears_(ui, in, pe, &v);
            }
        } else if (s != NULL) {
            v = s->value.val;
            r = lnv_uival_validate_(ui, pe, &v);
        }
        if (r != LNV_OK) return lnv_uival_refuse_(ui, r, "a state machine: the value", pe, &v);
        if (c->track != LNV_MACHINE_NONE_ && ((pe->flags & LNV_PROP_ANIMATABLE) == 0u ||
                                              !lnv_uianim_type_matches_(pe->type, m->tracks[c->track].track.keyframes[0].value.type))) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "a state machine: the keyframes of '%s' of '%s' have another type, or it cannot move",
                                m->parts[part].property, m->parts[part].target != NULL ? m->parts[part].target : lnv_uima_name_(ui, in->node));
        }
    }
    return LNV_OK;
}

/* `node` is what `part` means. An error says why it cannot be had. */
static LnvResult lnv_uima_meet_(LnvUi *ui, LnvUiMachine_ *in, uint32_t part, LnvNode node, const LnvUiMachine_ *gone)
{
    const LnvMachine *m = in->m;
    const char *name = m->parts[part].property;
    const char *target = m->parts[part].target != NULL ? m->parts[part].target : lnv_uima_name_(ui, node);
    LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    const LnvUiPropEntry_ *pe = in->parts[part].pe != NULL ? in->parts[part].pe : lnv_uireg_prop_by_name_(ui, name);
    const LnvUiMachine_ *rival;
    LnvResult r;
    uint32_t i;
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    if (m->parts[part].target != NULL) n->inherit_cache.flags_ |= LNV_UI_INHERIT_FLAG_TARGET_;
    in->parts[part].refused = node; /* until everything below is right */
    in->parts[part].pe = pe;
    if (pe == NULL || !lnv_uiprop_is_applicable_(ui, n, pe)) {
        const LnvUiClassEntry_ *cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "a state machine sets '%s' of '%s', but a %s has no such property", name, target,
                            cls != NULL ? cls->name : "node");
    }
    if (lnv_uima_is_the_users_(ui, n, pe->id)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "a state machine sets '%s' of '%s', which the control changes itself: the user could not",
                            name, target);
    }
    r = lnv_uima_suits_(ui, in, part, pe);
    if (r != LNV_OK) return r;
    for (i = 0u; i < m->part_count; ++i) {
        if (i != part && in->parts[i].node.id == node.id && in->parts[i].pe == pe) {
            return lnv_ui_fail_(ui, LNV_ERR_ALREADY_EXISTS, "a state machine has two names for '%s' of '%s'", name, target);
        }
    }
    rival = lnv_uima_rival_(ui, in, gone, node, pe);
    if (rival != NULL) {
        return lnv_ui_fail_(ui, LNV_ERR_ALREADY_EXISTS, "'%s' of '%s' belongs to the state machine of '%s', so that of '%s' cannot have it", name,
                            target, lnv_uima_name_(ui, rival->node), lnv_uima_name_(ui, in->node));
    }
    in->parts[part].node = node;
    in->parts[part].refused.id = 0u;
    return LNV_OK;
}

static LnvNode lnv_uima_find_(const LnvUi *ui, const LnvUiMachine_ *in, uint32_t part)
{
    const LnvNode none = {0u};
    const char *target = in->m->parts[part].target;
    if (target == NULL) return in->node;
    if (in->laid_out) return in->find != NULL ? in->find(in->find_user, target) : none;
    return lnv_ui_find(ui, in->node, target);
}

/* Targets that have been destroyed while the state said nothing of them, so that no slot of theirs has told it. */
static void lnv_uima_lost_(const LnvUi *ui, LnvUiMachines_ *ms, LnvUiMachine_ *in)
{
    uint32_t k;
    for (k = 0u; k < in->m->part_count; ++k) {
        LnvUiMaPart_ *p = &in->parts[k];
        if (p->node.id == 0u || p->slot != LNV_UIMA_NONE_ || lnv_ui_get_node_(ui, p->node) != NULL) continue;
        p->node.id = 0u;
        in->missing++;
        ms->missing++;
    }
}

/* Nodes that were not there before: they are as the state wants them, at once. */
static void lnv_uima_look_(LnvUi *ui, LnvUiMachines_ *ms, LnvUiMachine_ *in)
{
    uint32_t k;
    for (k = 0u; k < in->m->part_count && !in->dead && in->missing > 0u; ++k) {
        LnvUiMaPart_ *p = &in->parts[k];
        LnvNode node;
        if (p->node.id != 0u) continue;
        node = lnv_uima_find_(ui, in, k);
        if (node.id == 0u || node.id == p->refused.id || lnv_uima_meet_(ui, in, k, node, NULL) != LNV_OK) continue; /* the log has why */
        in->missing--;
        ms->missing--;
        lnv_uima_place_(ui, ms, in, k, true);
    }
}

static void lnv_uima_free_(LnvUi *ui, LnvUiMachine_ *in)
{
    uint32_t k;
    for (k = 0u; k < in->m->input_count; ++k) lnv_uival_free_(ui, &in->inputs[k].val);
    lnv_machine_release(in->m);
    lnv_free(ui->alloc, in, in->bytes, LNV_ALIGNOF(LnvUiMachine_));
}

static void lnv_uima_enter_(LnvUi *ui, LnvUiMachines_ *ms)
{
    ms->depth++;
    ui->callback_depth++;
}

static void lnv_uima_leave_(LnvUi *ui, LnvUiMachines_ *ms)
{
    ui->callback_depth--;
    if (--ms->depth > 0u) return;
    while (ms->dead != NULL) {
        LnvUiMachine_ *in = ms->dead;
        ms->dead = in->next_dead;
        lnv_uima_free_(ui, in);
    }
}

/* The node has no machine any more. With `gone` the node goes as well, and what is in it still shows what it shows now. */
static void lnv_uima_take_away_(LnvUi *ui, LnvUiMachines_ *ms, LnvUiMachine_ *in, LnvUiNode_ *n, bool gone)
{
    const uint32_t count = in->m->part_count;
    LnvUiMaEntry_ *e = lnv_uima_entry_(ms, in->at);
    uint32_t k;
    if (e->due_ns == ms->due_ns) ms->due_stale = true;
    memset(e, 0, sizeof(*e));
    e->due_ns = INT64_MAX;
    ms->holes++;
    ms->missing -= in->missing;
    lnv_uima_unlink_(ui, ms, n, in->slot);
    lnv_uima_slot_free_(ui, ms, in->slot);
    in->dead = true;
    lnv_uima_enter_(ui, ms);
    in->next_dead = ms->dead;
    ms->dead = in;
    for (k = 0u; k < count; ++k) {
        const uint32_t slot = in->parts[k].slot;
        LnvNode up = in->parts[k].node;
        LnvUiNode_ *t;
        if (slot == LNV_UIMA_NONE_) continue;
        if (!gone) {
            lnv_uima_drop_(ui, ms, slot);
            continue;
        }
        lnv_uima_halt_(ui, ms, slot);
        lnv_uima_slot_(ms, slot)->of = NULL;
        in->parts[k].slot = LNV_UIMA_NONE_;
        while (up.id != n->self_handle.id && (t = lnv_ui_get_node_(ui, up)) != NULL) up = t->parent;
        if (up.id == 0u) lnv_uima_slot_(ms, slot)->let_go = ms->letting_go = true; /* it has been moved somewhere else */
    }
    lnv_uima_leave_(ui, ms);
}

static void lnv_uima_node_gone_(LnvUi *ui, LnvUiNode_ *n)
{
    LnvUiMachines_ *ms = lnv_uima_all_(ui);
    LnvUiMachine_ *own = lnv_uima_of_(ui, n);
    uint32_t at;
    if (own != NULL) lnv_uima_take_away_(ui, ms, own, n, true);
    for (at = lnv_uima_first_slot_(ui, n); at != LNV_UIMA_NONE_; at = lnv_uima_next_slot_(ms, at)) {
        LnvUiMaSlot_ *s = lnv_uima_slot_(ms, at);
        if (s->of != NULL) {
            LnvUiMaPart_ *p = &s->of->parts[s->part];
            p->node.id = 0u;
            p->slot = LNV_UIMA_NONE_;
            s->of->missing++;
            ms->missing++;
            lnv_uima_halt_(ui, ms, at);
            s->of = NULL;
        }
        s->let_go = false;
    }
}

static void lnv_uima_node_release_(LnvUi *ui, LnvUiNode_ *n)
{
    LnvUiMachines_ *ms = lnv_uima_all_(ui);
    uint32_t *first, at;
    lnv_uima_node_gone_(ui, n);
    first = lnv_uima_first_(ui, n);
    at = lnv_uima_first_slot_(ui, n);
    *first = LNV_UIMA_NONE_;
    while (at != LNV_UIMA_NONE_) {
        const uint32_t next = lnv_uima_next_slot_(ms, at);
        lnv_uima_slot_free_(ui, ms, at);
        at = next;
    }
}

static void lnv_uima_states_(LnvUi *ui, const LnvUiNode_ *n)
{
    LnvUiMachine_ *in = lnv_uima_of_(ui, n);
    if (in != NULL && in->m->states_used != 0u) lnv_uima_wake_(lnv_uima_all_(ui), in);
}

static bool lnv_uima_restyle_(LnvUi *ui, LnvUiNode_ *n, const LnvUiPropEntry_ *pe, int64_t duration_ns, const LnvEasing *easing)
{
    LnvUiMachines_ *ms = lnv_uima_all_(ui);
    uint32_t at = lnv_uima_first_slot_(ui, n);
    while (at != LNV_UIMA_NONE_ && lnv_uima_slot_(ms, at)->pe != pe) at = lnv_uima_next_slot_(ms, at);
    if (at == LNV_UIMA_NONE_) return false;
    {
        const LnvUiMaSlot_ *s = lnv_uima_slot_(ms, at);
        LnvUiMachine_ *in = s->of;
        LnvUiMaMove_ *mv = lnv_uima_moving_(ms, at), way;
        LnvMachineTiming tm = lnv_machine_timing(duration_ns, LNV_EASE_LINEAR);
        /* Only what is on its way to its own value has anything to do with the style. No handler may run here. */
        if (in == NULL || mv == NULL || mv->track != NULL || lnv_uima_set_of_(in, in->state, s->part) != LNV_MACHINE_NONE_) return true;
        tm.easing = *easing;
        (void)lnv_uima_aim_(ui, ms, in, s->part, n, in->state, &tm, NULL, &way);
        way.timing = &in->m->timing;
        if (way.kind == LNV_UIMA_REST_) way.kind = LNV_UIMA_CURVE_; /* with nothing left, and over in the next step */
        (void)lnv_uima_set_way_(ui, ms, &way);
    }
    return true;
}

/* ==== The frame ============================================================================== */

/* Another clock, or one that has gone back: what has been waiting waits as long as it would have. */
static void lnv_uima_sync_(LnvUi *ui, LnvUiMachines_ *ms)
{
    const int64_t now = lnv_uima_now_(ui), by = now - ms->last_ns;
    size_t i;
    uint32_t k;
    if (!ui->has_frame || (ms->timed && ms->clock == (uint64_t)ui->frame.clock_generation && by >= 0)) return;
    ms->timed = true;
    ms->clock = (uint64_t)ui->frame.clock_generation;
    ms->last_ns = now;
    if (ms->due_ns != INT64_MAX) ms->due_ns += by;
    for (i = 0u; i < ms->moves.count; ++i) {
        lnv_uima_move_(ms, (uint32_t)i)->start_ns += by;
        lnv_uima_move_(ms, (uint32_t)i)->track_ns += by;
    }
    for (i = 0u; i < ms->entries.count; ++i) {
        LnvUiMaEntry_ *e = lnv_uima_entry_(ms, (uint32_t)i);
        if (e->in == NULL) continue;
        if (e->due_ns != INT64_MAX) e->due_ns += by;
        e->in->entered_ns += by;
        for (k = 0u; k < e->in->m->input_count; ++k) {
            if (e->in->inputs[k].speed != NULL) e->in->inputs[k].speed->count = 0u;
        }
    }
}

static void lnv_uima_send_(LnvUi *ui, LnvUiMachines_ *ms)
{
    const LnvVec none = ms->sent;
    size_t i;
    ms->sent = ms->events;   /* what a handler causes comes with the next update */
    ms->events = none;
    for (i = 0u; i < ms->sent.count; ++i) {
        const LnvUiMaEvent_ e = *LNV_VEC_AT(&ms->sent, LnvUiMaEvent_, i);
        if (lnv_ui_get_node_(ui, e.node) != NULL) {
            LnvMachineChangedEventArgs args;
            args.from = e.m->states[e.from].name;
            args.to = e.m->states[e.to].name;
            args.trigger = e.trigger != LNV_MACHINE_NONE_ ? e.m->inputs[e.trigger].name : NULL;
            (void)lnv_uiev_dispatch_ext_(ui, e.node, LNV_UI_EVENT_MACHINE_CHANGED, LNV_ROUTING_DIRECT, &args);
            lnv_ui_flush_deferred_destroys_(ui);
        }
        lnv_machine_release(e.m);
    }
    ms->sent.count = 0u;
}

static LnvResult lnv_uima_step_(LnvUi *ui)
{
    LnvUiMachines_ *ms = lnv_uima_all_(ui);
    const int64_t now = lnv_uima_now_(ui);
    const uint32_t count = (uint32_t)ms->entries.count; /* those of handlers wait for the next update */
    LnvResult r = LNV_OK;
    uint32_t i, k;
    lnv_uima_sync_(ui, ms);
    ms->full = false;
    lnv_uima_enter_(ui, ms);
    if (ms->letting_go) {
        ms->letting_go = false;
        for (i = 0u; i < ms->slots.count; ++i) {
            if (lnv_uima_slot_(ms, i)->let_go) lnv_uima_drop_(ui, ms, i);
        }
    }
    if (ms->head.find) { /* without a new node nobody asks for one that has gone */
        const bool gone = ms->head.gone;
        ms->head.find = ms->head.gone = false; /* first: handlers run */
        for (i = 0u; i < count && (gone || ms->missing > 0u); ++i) {
            LnvUiMachine_ *in = lnv_uima_entry_(ms, i)->in;
            if (in != NULL && gone) lnv_uima_lost_(ui, ms, in);
            if (in != NULL && in->missing > 0u) lnv_uima_look_(ui, ms, in);
        }
    }
    if (ms->less != ui->less_motion) { /* tracks without an end begin again, or end; the essential ones go on */
        ms->less = ui->less_motion;
        for (i = 0u; i < count; ++i) {
            LnvUiMachine_ *in = lnv_uima_entry_(ms, i)->in;
            for (k = 0u; in != NULL && k < in->m->part_count && !in->dead; ++k) {
                const uint32_t t = lnv_machine_cell_(in->m, in->state, k)->track;
                const LnvMachineTrk_ *trk = t != LNV_MACHINE_NONE_ ? &in->m->tracks[t] : NULL;
                if (trk != NULL && lnv_uima_endless_(trk) && !trk->essential) lnv_uima_place_(ui, ms, in, k, true);
            }
            if (in != NULL && !in->dead) lnv_uima_wake_(ms, in); /* `after` the tracks */
        }
    }
    if (now >= ms->due_ns) {
        for (i = 0u; i < count; ++i) {
            LnvUiMaEntry_ *e = lnv_uima_entry_(ms, i);
            if (e->in != NULL && e->due_ns <= now) e->pending = ms->pending = true;
        }
    }
    if (ms->pending) {
        ms->pending = false;
        for (i = 0u; i < count; ++i) {
            const LnvUiMaEntry_ *e = lnv_uima_entry_(ms, i);
            if (e->in != NULL && e->pending && lnv_uima_run_(ui, ms, e->in, false) != LNV_OK) r = LNV_ERR_OUT_OF_MEMORY;
        }
    }
    lnv_uima_go_(ui, ms, now, false);
    ms->last_ns = now;
    if (ms->due_stale) {
        ms->due_stale = false;
        ms->due_ns = INT64_MAX;
        for (i = 0u; i < ms->entries.count; ++i) ms->due_ns = lnv_uima_min_(ms->due_ns, lnv_uima_entry_(ms, i)->due_ns);
    }
    lnv_uima_leave_(ui, ms);
    lnv_ui_flush_deferred_destroys_(ui);
    if (ms->full) r = LNV_ERR_OUT_OF_MEMORY;
    if (ms->events.count > 0u) lnv_uima_send_(ui, ms);
    return r;
}

static bool lnv_uima_needs_frame_(const LnvUi *ui, int64_t *io_deadline_ns)
{
    const LnvUiMachines_ *ms = lnv_uima_all_(ui);
    int64_t next = ms->due_ns;
    size_t i;
    if (ms->pending || ms->events.count > 0u || ms->letting_go || (ms->head.find && (ms->missing > 0u || ms->head.gone))) return true;
    for (i = 0u; i < ms->moves.count; ++i) {
        const LnvUiMaMove_ *mv = lnv_uima_move_(ms, (uint32_t)i);
        if (mv->kind == LNV_UIMA_WAIT_) {
            if (mv->start_ns > ms->last_ns) next = lnv_uima_min_(next, mv->start_ns); /* else it waits for another move */
            continue;
        }
        if (mv->track != NULL && lnv_uima_endless_(mv->track) && !lnv_uima_seen_(ui, lnv_ui_get_node_(ui, lnv_uima_slot_(ms, mv->slot)->node), true)) {
            continue;
        }
        if ((mv->track != NULL && mv->track_ns <= ms->last_ns) || (mv->kind != LNV_UIMA_REST_ && mv->start_ns <= ms->last_ns)) return true;
        if (mv->track != NULL) next = lnv_uima_min_(next, mv->track_ns);
        if (mv->kind != LNV_UIMA_REST_) next = lnv_uima_min_(next, mv->start_ns);
    }
    *io_deadline_ns = lnv_uima_min_(*io_deadline_ns, next);
    return false;
}

static void lnv_uima_finish_(LnvUi *ui)
{
    LnvUiMachines_ *ms = lnv_uima_all_(ui);
    lnv_uima_sync_(ui, ms);
    lnv_uima_enter_(ui, ms);
    lnv_uima_go_(ui, ms, lnv_uima_now_(ui), true);
    lnv_uima_leave_(ui, ms);
    lnv_ui_flush_deferred_destroys_(ui);
}

static void lnv_uima_destroy_(LnvUi *ui)
{
    LnvUiMachines_ *ms = lnv_uima_all_(ui);
    size_t i;
    for (i = 0u; i < ms->moves.count; ++i) lnv_uifx_anim_free_(ui, lnv_uima_move_(ms, (uint32_t)i)->lists);
    for (i = 0u; i < ms->slots.count; ++i) lnv_uival_free_(ui, &lnv_uima_slot_(ms, (uint32_t)i)->val);
    for (i = 0u; i < ms->entries.count; ++i) {
        if (lnv_uima_entry_(ms, (uint32_t)i)->in != NULL) lnv_uima_free_(ui, lnv_uima_entry_(ms, (uint32_t)i)->in);
    }
    for (i = 0u; i < ms->events.count; ++i) lnv_machine_release(LNV_VEC_AT(&ms->events, LnvUiMaEvent_, i)->m);
    lnv_vec_destroy(&ms->slots);
    lnv_vec_destroy(&ms->moves);
    lnv_vec_destroy(&ms->entries);
    lnv_vec_destroy(&ms->events);
    lnv_vec_destroy(&ms->sent);
    ui->machines = NULL;
    lnv_free(ui->alloc, ms, sizeof(*ms), LNV_ALIGNOF(LnvUiMachines_));
}

static bool lnv_uima_inspect_(const LnvUi *ui, LnvNode node, uint32_t index, struct LnvUiInspectMachine_ *out)
{
    const LnvUiMachines_ *ms = lnv_uima_all_(ui);
    const LnvUiMachine_ *in = lnv_uima_of_(ui, lnv_ui_get_node_(ui, node));
    const LnvMachine *m;
    if (in == NULL) return false;
    m = in->m;
    out->state = m->states[in->state].name;
    out->how = in->how;
    if (in->how != LNV_UI_INSP_BEGIN_) out->from = m->states[in->was].name;
    if (in->how == LNV_UI_INSP_TRIGGER_) out->trigger = m->inputs[in->by].name;
    out->stopped = in->stopped;
    out->since_ns = lnv_uima_now_(ui) - in->entered_ns;
    out->part_count = m->part_count;
    out->input_count = m->input_count;
    if (index < m->part_count && lnv_uima_moving_(ms, in->parts[index].slot) != NULL) {
        out->target = m->parts[index].target;
        out->property = m->parts[index].property;
    }
    if (index < m->input_count && !m->inputs[index].trigger) {
        out->input = m->inputs[index].name;
        lnv_uival_materialize_(ui, &in->inputs[index].val, &out->value);
    }
    return true;
}

static const LnvUiMachineHooks_ lnv_uima_hooks_ = {
    lnv_uima_destroy_, lnv_uima_step_, lnv_uima_needs_frame_, lnv_uima_finish_, lnv_uima_value_, lnv_uima_states_,
    lnv_uima_node_gone_, lnv_uima_node_release_, lnv_uima_restyle_, lnv_uima_inspect_,
};

/* ==== Functions of the application =========================================================== */

static size_t lnv_uima_up_(size_t bytes, size_t align) { return (bytes + align - 1u) / align * align; }

/* A machine for `node`, which nobody knows of yet. NULL: no memory. */
static LnvUiMachine_ *lnv_uima_make_(LnvUi *ui, LnvNode node, LnvMachine *m, const LnvUiMachineGiven_ *given)
{
    uint64_t follows = 0u;
    uint32_t k, speeds = 0u;
    size_t inputs, parts, samples, bytes; /* the counts are small: no overflow */
    LnvUiMachine_ *in;
    LnvUiSpeed_ *speed;
    for (k = 0u; k < m->state_count; ++k) follows |= m->states[k].follows;
    for (k = 0u; k < m->input_count; ++k) speeds += (uint32_t)(follows >> k & 1u);
    inputs = lnv_uima_up_(sizeof(LnvUiMachine_), LNV_ALIGNOF(LnvUiMaInput_));
    parts = lnv_uima_up_(inputs + m->input_count * sizeof(LnvUiMaInput_), LNV_ALIGNOF(LnvUiMaPart_));
    samples = lnv_uima_up_(parts + m->part_count * sizeof(LnvUiMaPart_), LNV_ALIGNOF(LnvUiSpeed_));
    bytes = samples + speeds * sizeof(LnvUiSpeed_);
    in = (LnvUiMachine_ *)lnv_alloc(ui->alloc, bytes, LNV_ALIGNOF(LnvUiMachine_));
    if (in == NULL) return NULL;
    memset(in, 0, bytes);
    in->m = m;
    in->node = node;
    in->bytes = bytes;
    in->inputs = (LnvUiMaInput_ *)(void *)((char *)in + inputs);
    in->parts = (LnvUiMaPart_ *)(void *)((char *)in + parts);
    speed = (LnvUiSpeed_ *)(void *)((char *)in + samples);
    in->state = m->initial;
    in->go = LNV_MACHINE_NONE_;
    in->entered_ns = lnv_uima_now_(ui);
    in->first = true;
    if (given != NULL) {
        in->laid_out = true;
        in->find = given->find;
        in->find_user = given->user;
        for (k = 0u; given->state != NULL && k < m->state_count; ++k) {
            if (strcmp(m->states[k].name, given->state) == 0) in->state = (uint16_t)k;
        }
    }
    for (k = 0u; k < m->part_count; ++k) in->parts[k].slot = LNV_UIMA_NONE_;
    lnv_machine_retain(m);
    for (k = 0u; k < m->input_count; ++k) {
        if ((follows >> k & 1u) != 0u) in->inputs[k].speed = speed++;
        if (m->inputs[k].trigger || (given != NULL && (given->empty >> k & 1u) != 0u)) continue;
        if (lnv_uival_copy_in_(ui, &m->inputs[k].initial.val, &in->inputs[k].val) != LNV_OK) {
            lnv_uima_free_(ui, in);
            return NULL;
        }
    }
    return in;
}

/* The places of those that are gone; the others stay in their order. */
static void lnv_uima_close_up_(LnvUiMachines_ *ms)
{
    uint32_t from, to = 0u;
    if (ms->depth > 0u || ms->holes * 2u <= ms->entries.count) return;
    for (from = 0u; from < ms->entries.count; ++from) {
        const LnvUiMaEntry_ e = *lnv_uima_entry_(ms, from);
        if (e.in == NULL) continue;
        e.in->at = to;
        *lnv_uima_entry_(ms, to++) = e;
    }
    ms->entries.count = to;
    ms->holes = 0u;
}

/* `given`: from a layout. */
static LnvResult lnv_uima_give_(LnvUi *ui, LnvNode node, LnvMachine *machine, const LnvUiMachineGiven_ *given)
{
    LnvUiMachines_ *ms;
    LnvUiMachine_ *in, *old;
    LnvUiNode_ *n;
    LnvUiMaEntry_ e;
    LnvResult r;
    uint32_t k;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_node_set_machine");
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    if (machine != NULL && machine->ctx != ui->ctx) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_node_set_machine: the machine is of another LnvContext");
    }
    if (machine != NULL) r = lnv_ui_enable_machines_(ui);
    if (r != LNV_OK || ui->machines == NULL) return r;
    ms = lnv_uima_all_(ui);
    old = lnv_uima_of_(ui, n);
    if (machine == NULL) {
        if (old != NULL) lnv_uima_take_away_(ui, ms, old, n, false);
        lnv_ui_flush_deferred_destroys_(ui);
        return LNV_OK;
    }
    lnv_uima_sync_(ui, ms);
    in = lnv_uima_make_(ui, node, machine, given);
    if (in == NULL) return lnv_ui_fail_(ui, LNV_ERR_OUT_OF_MEMORY, "lnv_node_set_machine: out of memory");
    for (k = 0u; k < machine->part_count && r == LNV_OK; ++k) {
        const LnvNode target = lnv_uima_find_(ui, in, k);
        const bool late = given != NULL && given->late;
        LnvUiMaPart_ *p = &in->parts[k];
        p->pe = lnv_uireg_prop_by_name_(ui, machine->parts[k].property);
        if (target.id != 0u) r = lnv_uima_meet_(ui, in, k, target, old);
        else if (!late && p->pe != NULL) r = lnv_uima_suits_(ui, in, k, p->pe); /* a mistake is one now, and not when the node comes */
        if (late) r = LNV_OK; /* the log has why */
        if (p->node.id == 0u) in->missing++;
    }
    lnv_uima_close_up_(ms);
    if (r == LNV_OK && (lnv_vec_reserve(&ms->entries, ms->entries.count + 1u) != LNV_OK ||
                        lnv_vec_reserve(&ms->slots, ms->slots.count + machine->part_count + 1u) != LNV_OK)) {
        r = lnv_ui_fail_(ui, LNV_ERR_OUT_OF_MEMORY, "lnv_node_set_machine: out of memory");
    }
    if (r != LNV_OK) {
        lnv_uima_free_(ui, in);
        return r;
    }
    lnv_uima_enter_(ui, ms);
    while (n != NULL && (old = lnv_uima_of_(ui, n)) != NULL) { /* handlers run, and they can do anything */
        lnv_uima_take_away_(ui, ms, old, n, false);
        n = lnv_ui_get_node_(ui, node);
    }
    memset(&e, 0, sizeof(e));
    e.in = in;
    e.due_ns = INT64_MAX;
    in->at = (uint32_t)ms->entries.count;
    in->slot = n != NULL ? lnv_uima_slot_new_(ui, ms, n) : LNV_UIMA_NONE_;
    if (in->slot == LNV_UIMA_NONE_ || lnv_vec_push(&ms->entries, &e) != LNV_OK) {
        r = n != NULL ? LNV_ERR_OUT_OF_MEMORY : LNV_ERR_STALE_HANDLE;
        if (in->slot != LNV_UIMA_NONE_) {
            lnv_uima_unlink_(ui, ms, n, in->slot);
            lnv_uima_slot_free_(ui, ms, in->slot);
        }
        lnv_uima_free_(ui, in);
    } else {
        lnv_uima_slot_(ms, in->slot)->of = in;
        ms->missing += in->missing;
        lnv_uima_wake_(ms, in);
        for (k = 0u; k < machine->part_count && !in->dead; ++k) lnv_uima_place_(ui, ms, in, k, true);
    }
    lnv_uima_leave_(ui, ms);
    lnv_ui_flush_deferred_destroys_(ui);
    return r;
}

LnvResult lnv_node_set_machine(LnvUi *ui, LnvNode node, LnvMachine *machine) { return lnv_uima_give_(ui, node, machine, NULL); }

/* The machine of `node`. The reasons why there is none are the same for all functions below. */
static LnvResult lnv_uima_get_(LnvUi *ui, LnvNode node, const char *fn, LnvUiMachine_ **out)
{
    const LnvUiNode_ *n;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, fn);
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    *out = lnv_uima_of_(ui, n);
    return *out != NULL ? LNV_OK : lnv_ui_fail_(ui, LNV_ERR_NOT_FOUND, "%s: '%s' has no state machine", fn, lnv_uima_name_(ui, node));
}

static LnvResult lnv_uima_input_(LnvUi *ui, const LnvUiMachine_ *in, const char *name, const char *fn, bool trigger, uint32_t *out)
{
    const LnvMachine *m = in->m;
    uint32_t i;
    LNV_VERIFY_ARG(name != NULL);
    for (i = 0u; i < m->input_count && strcmp(m->inputs[i].name, name) != 0; ++i) {}
    if (i == m->input_count) return lnv_ui_fail_(ui, LNV_ERR_NOT_FOUND, "%s: the state machine of '%s' has no input '%s'", fn, lnv_uima_name_(ui, in->node), name);
    if (m->inputs[i].trigger != trigger) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, trigger ? "%s: '%s' is not a trigger, it has a value" : "%s: '%s' is a trigger and has no value",
                            fn, name);
    }
    *out = i;
    return LNV_OK;
}

static bool lnv_uima_takes_(const LnvUiMachine_ *in, LnvValueType type, LnvValueType given)
{
    if (given == type || (type == LNV_VALUE_COLOR && given == LNV_VALUE_COLOR_WIDE) || (type == LNV_VALUE_COLOR_WIDE && given == LNV_VALUE_COLOR)) return true;
    return in->laid_out && type == LNV_VALUE_BRUSH && given == LNV_VALUE_COLOR_WIDE; /* it was made for the property */
}

/* The input `i` has the value from now on. */
static LnvResult lnv_uima_say_(LnvUi *ui, LnvUiMachine_ *in, uint32_t i, const LnvValue *value)
{
    const LnvMachine *m = in->m;
    const char *name = m->inputs[i].name;
    const LnvValueType type = m->inputs[i].initial.val.type;
    LnvUiStoredVal_ fresh;
    LnvValue was;
    uint32_t k, s;
    LnvResult r;
    if (!lnv_uima_takes_(in, type, value->type)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "the input '%s' of the state machine of '%s' has the type %u, not %u (LNV_VALUE_*)", name,
                            lnv_uima_name_(ui, in->node), (unsigned)type, (unsigned)value->type);
    }
    r = lnv_uival_validate_raw_(value);
    if (r != LNV_OK) return lnv_ui_fail_(ui, r, "that is not a value for the input '%s' of the state machine of '%s'", name, lnv_uima_name_(ui, in->node));
    lnv_uival_materialize_(ui, &in->inputs[i].val, &was);
    if (lnv_uival_pub_equals_(&was, value)) return LNV_OK;
    for (s = 0u; s < m->state_count && type != LNV_VALUE_FLOAT; ++s) { /* a number is brought into the range */
        for (k = 0u; k < m->part_count; ++k) {
            const uint32_t set = lnv_machine_cell_(m, s, k)->set;
            const LnvUiPropEntry_ *pe = in->parts[k].pe;
            LnvValue v = *value;
            if (set == LNV_MACHINE_NONE_ || m->sets[set].input != i || pe == NULL || !lnv_uima_follows_(pe, type)) continue;
            r = lnv_uima_bears_(ui, in, pe, &v);
            if (r != LNV_OK) return lnv_uival_refuse_(ui, r, "an input of a state machine: the value", pe, &v);
        }
    }
    memset(&fresh, 0, sizeof(fresh));
    r = lnv_uival_copy_in_(ui, value, &fresh);
    if (r != LNV_OK) return r;
    lnv_uival_free_(ui, &in->inputs[i].val);
    in->inputs[i].val = fresh;
    in->inputs[i].changed = true;
    lnv_uima_wake_(lnv_uima_all_(ui), in);
    return LNV_OK;
}

LnvResult lnv_node_machine_set(LnvUi *ui, LnvNode node, const char *input, const LnvValue *value)
{
    LnvUiMachine_ *in = NULL;
    uint32_t i = 0u;
    LnvResult r = lnv_uima_get_(ui, node, "lnv_node_machine_set", &in);
    if (r != LNV_OK) return r;
    LNV_VERIFY_ARG(value != NULL);
    r = lnv_uima_input_(ui, in, input, "lnv_node_machine_set", false, &i);
    return r == LNV_OK ? lnv_uima_say_(ui, in, i, value) : r;
}

LnvResult lnv_node_machine_set_bool(LnvUi *ui, LnvNode node, const char *input, bool value)
{
    const LnvValue v = lnv_value_bool(value);
    return lnv_node_machine_set(ui, node, input, &v);
}

LnvResult lnv_node_machine_set_number(LnvUi *ui, LnvNode node, const char *input, float value)
{
    const LnvValue v = lnv_value_float(value);
    return lnv_node_machine_set(ui, node, input, &v);
}

LnvResult lnv_node_machine_fire(LnvUi *ui, LnvNode node, const char *trigger)
{
    LnvUiMachine_ *in = NULL;
    uint32_t i = 0u;
    LnvResult r = lnv_uima_get_(ui, node, "lnv_node_machine_fire", &in);
    if (r == LNV_OK) r = lnv_uima_input_(ui, in, trigger, "lnv_node_machine_fire", true, &i);
    if (r != LNV_OK) return r;
    if (in->fired_count == LNV_MACHINE_MAX_FIRED) {
        return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "lnv_node_machine_fire: %u triggers wait for the next update already", (unsigned)LNV_MACHINE_MAX_FIRED);
    }
    in->fired[in->fired_count++] = (uint16_t)i;
    lnv_uima_wake_(lnv_uima_all_(ui), in);
    return LNV_OK;
}

LnvResult lnv_node_machine_go(LnvUi *ui, LnvNode node, const char *state)
{
    LnvUiMachine_ *in = NULL;
    uint32_t i;
    LnvResult r = lnv_uima_get_(ui, node, "lnv_node_machine_go", &in);
    if (r != LNV_OK) return r;
    LNV_VERIFY_ARG(state != NULL);
    for (i = 0u; i < in->m->state_count && strcmp(in->m->states[i].name, state) != 0; ++i) {}
    if (i == in->m->state_count) {
        return lnv_ui_fail_(ui, LNV_ERR_NOT_FOUND, "lnv_node_machine_go: the state machine of '%s' has no state '%s'", lnv_uima_name_(ui, node), state);
    }
    in->go = (uint16_t)i;
    lnv_uima_wake_(lnv_uima_all_(ui), in);
    return LNV_OK;
}

LnvResult lnv_node_machine_settle(LnvUi *ui, LnvNode node)
{
    LnvUiMachine_ *in = NULL;
    LnvUiMachines_ *ms;
    LnvResult r = lnv_uima_get_(ui, node, "lnv_node_machine_settle", &in);
    if (r != LNV_OK) return r;
    ms = lnv_uima_all_(ui);
    if (in->running) return LNV_OK;
    in->fired_count = 0u;
    lnv_uima_sync_(ui, ms);
    ms->full = false;
    lnv_uima_enter_(ui, ms);
    if (ms->head.gone) lnv_uima_lost_(ui, ms, in);
    if (in->missing > 0u) lnv_uima_look_(ui, ms, in);
    if (!in->dead) r = lnv_uima_run_(ui, ms, in, true);
    if (r == LNV_OK && ms->full) r = LNV_ERR_OUT_OF_MEMORY;
    lnv_uima_leave_(ui, ms);
    lnv_ui_flush_deferred_destroys_(ui);
    return r;
}

const char *lnv_node_machine_state(const LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n;
    const LnvUiMachine_ *in;
    if (ui == NULL || lnv_context_check_thread(ui->ctx) != LNV_OK) return NULL;
    n = lnv_ui_get_node_(ui, node);
    in = n != NULL ? lnv_uima_of_(ui, n) : NULL;
    return in != NULL ? in->m->states[in->state].name : NULL;
}

/* ==== Layouts ================================================================================ */

static LnvUiMachine_ *lnv_uima_at_(const LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    return n != NULL ? lnv_uima_of_(ui, n) : NULL;
}

static LnvResult lnv_uima_bridge_input_(LnvUi *ui, LnvNode node, uint32_t input, const LnvValue *value)
{
    LnvUiMachine_ *in = lnv_uima_at_(ui, node);
    if (in == NULL || !in->laid_out) return LNV_ERR_NOT_FOUND; /* the application has put its own here since */
    return input < in->m->input_count && !in->m->inputs[input].trigger ? lnv_uima_say_(ui, in, input, value) : LNV_ERR_NOT_FOUND;
}

static void lnv_uima_bridge_forget_(LnvUi *ui, LnvNode node)
{
    LnvUiMachine_ *in = lnv_uima_at_(ui, node);
    if (in != NULL) in->find = NULL;
}

static const LnvUiMachineBridge_ lnv_uima_bridge_ = {
    lnv_machine_create, lnv_machine_release, lnv_uima_give_, lnv_uima_bridge_input_, lnv_uima_bridge_forget_, lnv_node_machine_settle,
    lnv_node_machine_state,
};

LnvResult lnv_ui_enable_machines_(LnvUi *ui)
{
    LnvUiMachines_ *ms;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_enter_(ui, "lnv_layout_enable_machines");
    if (r != LNV_OK || ui->machines != NULL) return r;
    ms = (LnvUiMachines_ *)lnv_alloc(ui->alloc, sizeof(*ms), LNV_ALIGNOF(LnvUiMachines_));
    if (ms == NULL) return lnv_ui_fail_(ui, LNV_ERR_OUT_OF_MEMORY, "no memory for the state machines");
    memset(ms, 0, sizeof(*ms));
    ms->head.hooks = &lnv_uima_hooks_;
    ms->head.bridge = &lnv_uima_bridge_;
    lnv_vec_init(&ms->slots, ui->alloc, sizeof(LnvUiMaSlot_), LNV_ALIGNOF(LnvUiMaSlot_));
    lnv_vec_init(&ms->moves, ui->alloc, sizeof(LnvUiMaMove_), LNV_ALIGNOF(LnvUiMaMove_));
    lnv_vec_init(&ms->entries, ui->alloc, sizeof(LnvUiMaEntry_), LNV_ALIGNOF(LnvUiMaEntry_));
    lnv_vec_init(&ms->events, ui->alloc, sizeof(LnvUiMaEvent_), LNV_ALIGNOF(LnvUiMaEvent_));
    lnv_vec_init(&ms->sent, ui->alloc, sizeof(LnvUiMaEvent_), LNV_ALIGNOF(LnvUiMaEvent_));
    ms->free_slot = LNV_UIMA_NONE_;
    ms->due_ns = INT64_MAX;
    ms->less = ui->less_motion;
    ui->machines = &ms->head;
    lnv_uima_sync_(ui, ms);
    return LNV_OK;
}
