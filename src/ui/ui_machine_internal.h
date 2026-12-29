/*
 * Lunivect UI - state machines: what lnv_machine_create makes of a description (RFC-0058)
 * SPDX-License-Identifier: MIT
 *
 * ui_machine_desc.c checks and copies, ui_machine.c lets nodes have one. Everything here is a number into an array: no name is
 * looked up any more once a node has the machine.
 */
#ifndef LUNIVECT_UI_MACHINE_INTERNAL_H
#define LUNIVECT_UI_MACHINE_INTERNAL_H

#include "lunivect/ui_machine.h"
#include "ui_internal.h"

#define LNV_MACHINE_NONE_ 0xFFFFu                         /* no state, input, setter, track */
#define LNV_MACHINE_MAX_NS_ (1000000LL * LNV_NS_PER_SEC)    /* of a delay, a duration, ...: so that sums of them are in range */

/* A property of a node that some state writes or plays. */
typedef struct LnvMachinePart_ {
    const char *target;                  /* NULL: the node that has the machine */
    const char *property;
    bool timed;                          /* `timing` is that of LnvMachineDesc::property_timings */
    LnvMachineTiming timing;
} LnvMachinePart_;

typedef struct LnvMachineSet_ {
    uint16_t input;                      /* or LNV_MACHINE_NONE_: `value` */
    LnvThemeOwnedVal_ value;
} LnvMachineSet_;

typedef struct LnvMachineTrk_ {
    LnvAnimTrack track;
    int64_t offset_ns, duration_ns;
    uint32_t repeat_count;
    bool essential;
} LnvMachineTrk_;

/* What a state does with a part. */
typedef struct LnvMachineCell_ {
    uint16_t set, track;                 /* into LnvMachine::sets and ::tracks, or LNV_MACHINE_NONE_ */
} LnvMachineCell_;

typedef struct LnvMachineSt_ {
    const char *name;
    uint64_t follows;                    /* bit i: a setter has input i, and it can have a speed */
    int64_t played_ns[2];                /* until its tracks are over; those without an end do not count. [1]: with reduced motion */
} LnvMachineSt_;

typedef struct LnvMachineIn_ {
    const char *name;
    bool trigger;
    LnvThemeOwnedVal_ initial;
} LnvMachineIn_;

typedef struct LnvMachineTst_ {
    uint16_t input;
    uint8_t op;                          /* LNV_MACHINE_EQ ... */
    float number;
} LnvMachineTst_;

typedef struct LnvMachinePt_ {
    uint16_t part;
    LnvMachineTiming timing;
} LnvMachinePt_;

typedef struct LnvMachineTr_ {
    uint16_t from, to, trigger;          /* LNV_MACHINE_NONE_: any state, no trigger */
    uint8_t test_count;
    LnvStates states;
    LnvMachineTst_ tests[LNV_MACHINE_MAX_TESTS];
    int64_t after_ns;
    const LnvMachineTiming *timing;      /* NULL: LnvMachine::timing */
    const LnvMachinePt_ *part_timings;
    uint32_t part_timing_count;
} LnvMachineTr_;

struct LnvMachine {
    LnvContext *ctx;
    const LnvAllocator *alloc;
    LnvAtomicU32 refs;
    LnvArena arena;                      /* all that is below, but for what the values have of their own */
    LnvMachinePart_ *parts;
    LnvMachineSet_ *sets;
    LnvMachineTrk_ *tracks;
    LnvMachineCell_ *cells;              /* state_count rows of part_count */
    LnvMachineSt_ *states;
    LnvMachineIn_ *inputs;
    LnvMachineTr_ *transitions;
    LnvMachineTiming timing;
    uint32_t part_count, set_count, track_count, state_count, input_count, transition_count;
    LnvStates states_used;               /* the interaction states that a transition asks for */
    uint16_t initial;
};

LNV_INLINE const LnvMachineCell_ *lnv_machine_cell_(const LnvMachine *m, uint32_t state, uint32_t part)
{
    return &m->cells[(size_t)state * m->part_count + part];
}

/* How the property goes to its new value with this transition: what is said of it there, then in the description, then what is said
 * of all properties in the same order. `by`: NULL if there is none. */
const LnvMachineTiming *lnv_machine_timing_of_(const LnvMachine *m, const LnvMachineTr_ *by, uint32_t part);

#endif /* LUNIVECT_UI_MACHINE_INTERNAL_H */
