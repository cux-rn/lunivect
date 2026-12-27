/*
 * Work on the UI that comes while nothing in it may change, or for which there is no memory now: lnv_ui_update does it.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_UI_LATE_H
#define LUNIVECT_UI_LATE_H

#include "lunivect/ui.h"

/* A member of whoever has the work, so there is nothing to allocate. Whoever has it calls lnv_ui_late_forget_ before it goes.
 * `run` is called once, with callback_depth raised. */
typedef struct LnvUiLate_ {
    void (*run)(void *user);
    void *user;
    struct LnvUiLate_ *next;
    int64_t at_ns;       /* <= 0: next lnv_ui_update; > 0: once ui->frame.time_ns >= at_ns */
    bool waits;
    bool after_bindings; /* lnv_ui_update gives the nodes what the models have, and then it is the turn of this one */
} LnvUiLate_;

/* `late` waits for the next lnv_ui_update. */
void lnv_ui_late_(LnvUi *ui, LnvUiLate_ *late);
/* `late` waits until ui->frame.time_ns >= at_ns without allocating; keeps the earlier time if already waiting. */
void lnv_ui_late_at_(LnvUi *ui, LnvUiLate_ *late, int64_t at_ns);
/* If the UI may not change now (layout, draw, a function that only reads), `late` waits for the next lnv_ui_update: true. */
bool lnv_ui_late_if_read_only_(LnvUi *ui, LnvUiLate_ *late);
void lnv_ui_late_forget_(LnvUi *ui, LnvUiLate_ *late);

#endif /* LUNIVECT_UI_LATE_H */
