/*
 * What a layout needs of the state machines (RFC-0058 section 7). It goes through a table that only lnv_ui_enable_machines knows of, so
 * that a program with layouts and without state machines has none of ui_machine.c.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_UI_MACHINE_LAYOUT_H
#define LUNIVECT_UI_MACHINE_LAYOUT_H

#include "lunivect/ui_machine.h"

typedef struct LnvUiMachineGiven_ {
    LnvNode (*find)(void *user, const char *target);   /* instead of lnv_ui_find; id 0: not there now */
    void *user;                                        /* there until `forget` or another `set` */
    uint64_t empty;      /* bit i: input i has no value until `input` gives it one; until then a property that follows it has its own */
    const char *state;   /* where it begins, if there is such a state; NULL: LnvMachineDesc::initial */
    bool late;           /* a property that cannot be had is left out, and the log says why, instead of an error */
} LnvUiMachineGiven_;

typedef struct LnvUiMachineBridge_ {
    LnvResult (*create)(LnvContext *ctx, const LnvMachineDesc *desc, LnvMachine **out_machine);
    void (*release)(LnvMachine *machine);
    LnvResult (*set)(LnvUi *ui, LnvNode node, LnvMachine *machine, const LnvUiMachineGiven_ *given);
    /* Also while the UI only reads. A number is brought into the range of the property. */
    LnvResult (*input)(LnvUi *ui, LnvNode node, uint32_t input, const LnvValue *value);
    void (*forget)(LnvUi *ui, LnvNode node);           /* `find` is not called any more */
    LnvResult (*settle)(LnvUi *ui, LnvNode node);
    const char *(*state)(const LnvUi *ui, LnvNode node);
} LnvUiMachineBridge_;

/* NULL: lnv_ui_enable_machines has not been called. */
const LnvUiMachineBridge_ *lnv_ui_machine_bridge_(const LnvUi *ui);

#endif /* LUNIVECT_UI_MACHINE_LAYOUT_H */
