/* SPDX-License-Identifier: MIT */
#ifndef LNV_UI_TAB_DRAG_H
#define LNV_UI_TAB_DRAG_H

/*
 * What a TabView and a DockSpace have in common when their tabs are dragged, and the drag of a DockSpace: it shows where things would
 * go and never leaves the controls of one UI, so it needs nothing of ui_drag.c, which is 90 KB (RFC-0023 §2.7).
 */
#include "ui_internal.h"

/* A row of tabs as numbers along it, in the order in which the user sees them. */
typedef struct LnvUiTabRow_ {
    float first;                 /* where the first tab begins; `mirrored`: its right end, and the others follow to the left */
    float from, size;            /* the dragged one is not shown outside of this */
    bool mirrored;
    uint32_t count, lo, hi;      /* it stays among lo ... hi - 1 */
    uint32_t up;                 /* the one that is dragged */
    float (*extent)(const void *user, uint32_t i);
    const void *user;
} LnvUiTabRow_;

/* The dragged tab would begin at `*io_start`; out: where it is shown. Returns in front of which one it goes, `up`: it stays. `*out_gap`:
 * how far that place is from the beginning of the row. */
uint32_t lnv_uitabs_place_(const LnvUiTabRow_ *t, float *io_start, float *out_gap);
/* How far tab `i`, which is not the dragged one, makes room for it. */
float lnv_uitabs_shift_(const LnvUiTabRow_ *t, uint32_t i, uint32_t to);

/* `tr` belongs to a drag from now on: the controls hear that it has been cancelled. Runs code of the application. */
void lnv_uiguide_take_pointer_(LnvUi *ui, LnvUiPointerTrack_ *tr);
/* The pointer is free again, at the place in `ev`. */
void lnv_uiguide_hover_(LnvUi *ui, LnvViewportId viewport, const LnvEvent *ev);
/* Tells users of a screen reader the built-in string `text` with its two numbers. */
void lnv_uiguide_say_(LnvUi *ui, LnvNode node, uint32_t text, uint32_t a, uint32_t b);
/* From the viewport to `n`, inside everything that cuts off its content; the number of things to pop. */
uint32_t lnv_uiguide_push_to_(LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas);

typedef struct LnvUiGuideAt_ {
    LnvViewportId viewport;      /* where the button went down; `at` can be outside of it */
    LnvVec2 down, at;
} LnvUiGuideAt_;

typedef struct LnvUiGuideOps_ {
    /* The pointer, or the layout, may be another one. false: what is dragged is no longer there. */
    bool (*look)(LnvUi *ui, LnvNode source, const LnvUiGuideAt_ *at, LnvSystemCursor *out_cursor);
    void (*draw)(LnvUi *ui, LnvNode source, const LnvUiGuideAt_ *at, LnvViewportId viewport, LnvCanvas *canvas);
    /* The last one, and the drag is over already. Without `drop` nothing of the application may run. */
    void (*done)(LnvUi *ui, LnvNode source, bool drop);
} LnvUiGuideOps_;

/* A control that is pressed at `window`, `source` itself or a part of it in another window, begins a drag. false: it cannot, and `ops`
 * has not been called; else ops->done comes, perhaps before this returns. */
bool lnv_uiguide_start_(LnvUi *ui, LnvNode source, LnvNode window, const LnvUiGuideOps_ *ops);
/* Whether the user sees something else than the window of `at` at that place. `*out_known`: somebody knows; `*out_ours`: it is a window
 * of this program. */
bool lnv_uiguide_is_covered_(const LnvUi *ui, const LnvUiGuideAt_ *at, bool *out_known, bool *out_ours);

#endif /* LNV_UI_TAB_DRAG_H */
