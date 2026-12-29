/*
 * Lunivect UI - state machines: which properties a node and what is in it have in which state, when it goes from one state to another,
 * and how it gets there (RFC-0058, T6-PAR-10).
 * SPDX-License-Identifier: MIT
 *
 * A widget writes down its states instead of starting and ending animations one by one: the application says what is
 * true (inputs) and what has happened (triggers), and everything goes from how it looks now to how the new state looks. That may
 * happen at any time, also half way: nothing jumps.
 *
 * What a state does not mention has its own value. A state machine is above local values, bindings and styles and below
 * lnv_node_animate. The guide has examples (docs/guides/03-ui-and-themes.md), a layout has the field `machine`.
 * @stability experimental
 */
#ifndef LUNIVECT_UI_MACHINE_H
#define LUNIVECT_UI_MACHINE_H

#include "lunivect/ui.h"

LNV_EXTERN_C_BEGIN

typedef struct LnvMachine LnvMachine;    /* a description: never changes, counted, for any number of nodes */

#define LNV_MACHINE_MAX_STATES 64u
#define LNV_MACHINE_MAX_TRANSITIONS 256u
#define LNV_MACHINE_MAX_INPUTS 64u
#define LNV_MACHINE_MAX_PARTS 1024u      /* setters, tracks and timings of properties, all together */
#define LNV_MACHINE_MAX_TESTS 4u         /* of one transition */
#define LNV_MACHINE_MAX_HOPS 8u          /* transitions in one update */
#define LNV_MACHINE_MAX_FIRED 16u        /* triggers that wait for the next update */
#define LNV_MACHINE_AFTER_TRACKS (-1LL)  /* LnvMachineTransition::after_ns: when the tracks of `from` are over */
#define LNV_MACHINE_ONLY_GO (-2LL)       /* the same: only lnv_node_machine_go takes it, for its timing */

/* What the application tells the machine. */
typedef struct LnvMachineInput {
    const char *name;
    LnvValue initial;                    /* gives the type: Bool and Float for conditions, any type for setters */
    bool trigger;                        /* lnv_node_machine_fire sets it for one transition; `initial` is not looked at */
} LnvMachineInput;

/* While the state is there, `property` of `target` has this value. */
typedef struct LnvMachineSetter {
    const char *target;                  /* id below the node, as for lnv_ui_find ("row/icon"); NULL = the node itself. One that is not there
                                          * yet, or that has been destroyed, is looked for again when nodes come */
    const char *property;
    LnvValue value;                      /* if `input` is NULL */
    const char *input;                   /* the value of this input, whenever it changes; a Float also for a Length, in DIP */
} LnvMachineSetter;

/* Keyframes that play from the start each time the state is entered; afterwards the property has the value of the setter, or
 * its own. */
typedef struct LnvMachineTrack {
    const char *target;
    const char *property;
    const LnvKeyframe *keyframes;        /* 2 to LNV_ANIM_MAX_KEYFRAMES, copied */
    uint32_t keyframe_count;
    int64_t offset_ns;
    int64_t duration_ns;                 /* of one round, > 0 */
    uint32_t repeat_count;               /* 0 = once; LNV_ANIM_REPEAT_INFINITE = as long as the state is there */
    bool essential;                      /* plays with reduced motion too: only for a small sign that says "still at work", which would
                                          * say "stuck" if it stood still. Without it a track does not play then */
} LnvMachineTrack;

typedef struct LnvMachineState {
    const char *name;
    const LnvMachineSetter *setters;
    uint32_t setter_count;
    const LnvMachineTrack *tracks;
    uint32_t track_count;
} LnvMachineState;

typedef struct LnvMachineTiming {
    int64_t delay_ns;
    int64_t duration_ns;                 /* 0 = at once; not looked at with a spring */
    LnvEasing easing;
    bool use_spring;
    LnvSpringParams spring;
} LnvMachineTiming;

typedef struct LnvMachinePropertyTiming {
    const char *target;
    const char *property;
    LnvMachineTiming timing;
} LnvMachinePropertyTiming;

typedef uint32_t LnvMachineOp;
#define LNV_MACHINE_EQ 0u
#define LNV_MACHINE_NE 1u
#define LNV_MACHINE_LT 2u
#define LNV_MACHINE_LE 3u
#define LNV_MACHINE_GT 4u
#define LNV_MACHINE_GE 5u

typedef struct LnvMachineTest {
    const char *input;                   /* Bool (0 or 1, EQ and NE only) or Float */
    LnvMachineOp op;
    float number;
} LnvMachineTest;

/* Everything that is given here must be true. Without any of it the transition is always possible. */
typedef struct LnvMachineTransition {
    const char *from;                    /* NULL = any state */
    const char *to;
    const char *trigger;                 /* NULL = none */
    LnvStates states;                    /* LNV_STATE_* that the node itself has, 0 = none */
    const LnvMachineTest *tests;
    uint32_t test_count;
    int64_t after_ns;                    /* so long after the state was entered, or one of the two above */
    const LnvMachineTiming *timing;      /* NULL = LnvMachineDesc::timing */
    const LnvMachinePropertyTiming *property_timings;
    uint32_t property_timing_count;
} LnvMachineTransition;

typedef struct LnvMachineDesc {
    uint32_t size;                       /* = sizeof(LnvMachineDesc) */
    const char *initial;                 /* NULL = the first state */
    const LnvMachineState *states;
    uint32_t state_count;
    const LnvMachineTransition *transitions;   /* the first that is possible is taken */
    uint32_t transition_count;
    const LnvMachineInput *inputs;
    uint32_t input_count;
    LnvMachineTiming timing;             /* default 200 ms, LNV_EASE_STANDARD */
    const LnvMachinePropertyTiming *property_timings;   /* for all transitions that do not say otherwise */
    uint32_t property_timing_count;
} LnvMachineDesc;

LNV_INLINE LnvMachineTiming lnv_machine_timing(int64_t duration_ns, LnvEaseKind ease)
{
    LnvMachineTiming t;
    t.delay_ns = 0;
    t.duration_ns = duration_ns;
    t.easing = lnv_easing_preset(ease);
    t.use_spring = false;
    t.spring = lnv_spring_from_ratio(1.0f, 200.0f);
    return t;
}

/* The three usual transitions, to write a list of them. `from` can be NULL. For more than that set the other fields. */
LNV_INLINE LnvMachineTransition lnv_machine_when(const char *from, const char *to, const LnvMachineTest *tests, uint32_t test_count)
{
    LnvMachineTransition t;
    t.from = from;
    t.to = to;
    t.trigger = NULL;
    t.states = 0u;
    t.tests = tests;
    t.test_count = test_count;
    t.after_ns = 0;
    t.timing = NULL;
    t.property_timings = NULL;
    t.property_timing_count = 0u;
    return t;
}

LNV_INLINE LnvMachineTransition lnv_machine_on(const char *from, const char *to, const char *trigger)
{
    LnvMachineTransition t = lnv_machine_when(from, to, NULL, 0u);
    t.trigger = trigger;
    return t;
}

LNV_INLINE LnvMachineTransition lnv_machine_after(const char *from, const char *to, int64_t after_ns)
{
    LnvMachineTransition t = lnv_machine_when(from, to, NULL, 0u);
    t.after_ns = after_ns;
    return t;
}

LNV_INLINE LnvMachineDesc lnv_machine_desc_default(void)
{
    LnvMachineDesc d;
    d.size = (uint32_t)sizeof(LnvMachineDesc);
    d.initial = NULL;
    d.states = NULL;
    d.state_count = 0u;
    d.transitions = NULL;
    d.transition_count = 0u;
    d.inputs = NULL;
    d.input_count = 0u;
    d.timing = lnv_machine_timing(200000000LL, LNV_EASE_STANDARD);
    d.property_timings = NULL;
    d.property_timing_count = 0u;
    return d;
}

/* LNV_UI_EVENT_MACHINE_CHANGED, only the node itself: one for each transition, in the order they were taken. */
typedef struct LnvMachineChangedEventArgs {
    const char *from;                    /* borrowed from the machine */
    const char *to;
    const char *trigger;                 /* the one that was used; NULL = none */
} LnvMachineChangedEventArgs;

/**
 * Check and copy a description. Names of nodes and properties are looked up when a node gets the machine.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (the message says which state or transition: a name that is not there or twice,
 *         from == to, a transition that is behind one that is always possible, a circle of transitions that are always
 *         possible), LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Caller owns 1 reference to `*out_machine`. Copies everything in `desc`.
 * @thread owner thread of `ctx`
 * @stability experimental
 */
LNV_API LnvResult lnv_machine_create(LnvContext *ctx, const LnvMachineDesc *desc, LnvMachine **out_machine);
/** @return None. @ownership Adds a reference; NULL is a no-op. @thread any-thread @stability experimental */
LNV_API void lnv_machine_retain(LnvMachine *machine);
/** @return None. @ownership Releases a reference; NULL is a no-op. @thread any-thread @stability experimental */
LNV_API void lnv_machine_release(LnvMachine *machine);

/**
 * Let layouts of `ui` have machines. lnv_node_set_machine does it as well; a program that uses neither does not contain the code.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Owned by `ui` until lnv_ui_destroy.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_enable_machines(LnvUi *ui);

/**
 * Give `node` a machine, in the place of the one it has; NULL takes it away, and all properties have their own values again.
 * It begins in the initial state. The next update takes the transitions that are possible and shows the result at once.
 * If a target comes later and cannot have the property, or another machine has it, the log says so and only that property is left out,
 * until another node has the name.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (a property that the class of the target does not have, or a value it cannot have),
 *         LNV_ERR_ALREADY_EXISTS (another machine sets the same property of the same node), LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY. Nothing has changed after an error.
 * @ownership Retains `machine` until `node` is destroyed or gets another one.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_node_set_machine(LnvUi *ui, LnvNode node, LnvMachine *machine);

/**
 * Set an input. The machine looks at it in the next update; the same value again does nothing.
 * @return LNV_OK, LNV_ERR_NOT_FOUND (no machine, or no such input), LNV_ERR_INVALID_ARGUMENT (another type, not finite, a
 *         trigger, or, but for a Float, not a value for a property that follows it), LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY (a String).
 * @ownership Copies `*value`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_node_machine_set(LnvUi *ui, LnvNode node, const char *input, const LnvValue *value);
/** lnv_node_machine_set with a Bool. @return As there. @ownership None. @thread owner-thread @stability experimental */
LNV_API LnvResult lnv_node_machine_set_bool(LnvUi *ui, LnvNode node, const char *input, bool value);
/** lnv_node_machine_set with a Float. @return As there. @ownership None. @thread owner-thread @stability experimental */
LNV_API LnvResult lnv_node_machine_set_number(LnvUi *ui, LnvNode node, const char *input, float value);

/**
 * Fire a trigger. The next update looks for a transition with it, once: if none is possible then, it is forgotten.
 * @return LNV_OK, LNV_ERR_NOT_FOUND, LNV_ERR_INVALID_ARGUMENT (not a trigger), LNV_ERR_LIMIT_EXCEEDED (LNV_MACHINE_MAX_FIRED wait
 *         already), LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership None.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_node_machine_fire(LnvUi *ui, LnvNode node, const char *trigger);

/**
 * Go to `state` in the next update, whatever the conditions say, with the timing of the first transition from the current state to it
 * (or the one of the description). Then the conditions are looked at as always, so this is for machines without conditions. The
 * last call before the update counts. The current state: nothing happens.
 * @return LNV_OK, LNV_ERR_NOT_FOUND, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership None.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_node_machine_go(LnvUi *ui, LnvNode node, const char *state);

/**
 * Take the transitions that are possible now, with the inputs as they are, and show the result at once: for a row of a list that
 * shows another item, for pictures and tests. The events come with the next update. Triggers that wait are forgotten.
 * @return LNV_OK, LNV_ERR_NOT_FOUND, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership None.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_node_machine_settle(LnvUi *ui, LnvNode node);

/**
 * The name of the state `node` is in, or NULL without a machine.
 * @return Borrowed from the machine: valid as long as `node` has it.
 * @ownership Pure query.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API const char *lnv_node_machine_state(const LnvUi *ui, LnvNode node);

LNV_EXTERN_C_END

#endif /* LUNIVECT_UI_MACHINE_H */
