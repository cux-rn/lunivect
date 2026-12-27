/*
 * Lunivect UI - internal: the state of a ScrollArea, and what widget_zoom_area.c needs of widget_scroll_area.c (RFC-0043 §18.1).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_SRC_UI_WIDGET_SCROLL_AREA_H
#define LUNIVECT_SRC_UI_WIDGET_SCROLL_AREA_H

#include "../ui_internal.h"
#include "lunivect/ui_custom.h"

#define LNV_UIAREA_MOST_ 1e30          /* DIP: beyond it a motion can be too small to ever arrive, and sums are not finite */
#define LNV_UIAREA_ROW_MOST_ 1e6       /* DIP: keeps float LnvScrollState.first_row_y accurate to sub-pixel */
#define LNV_UIAREA_END_ 0.5            /* DIP: so close to the end is at the end */

typedef struct LnvUiAreaState_ {
    double origin[2], extent[2];       /* of the content */
    double pos[2];                     /* what is at the corner of the view, inside of contentInsets */
    double base[2];                    /* the position when the arrange that runs has begun */
    double goal[2];                    /* where a motion goes that has a goal */
    double want[2], want_len[2];       /* what to show as soon as there is a layout */
    double follow_rest[2];             /* less than a pixel, not yet moved */
    int64_t follow_ns;                 /* followed up to here; INT64_MIN: not yet begun */
    uint64_t follow_id;                /* of the pointer */
    LnvVec2 follow_at;                 /* node-local */
    LnvRect area;                      /* as it was given */
    LnvRect view;                      /* that without the room of classic bars */
    LnvThickness insets;               /* contentInsets, and a classic bar that is further in than the edge */
    uint32_t arrange;                  /* the arrange that `base` is about */
    uint32_t flags;                    /* LNV_SCROLL_* */
    uint8_t want_align[2];             /* LnvListScrollAlign + 1; 0: nothing */
    uint8_t want_row;                  /* want[1] is a row. 1: to be shown as soon as there are rows; 2: that is done in `arrange` */
    double to_go[2];                   /* from `base` to the end, if it was there or a motion went there; else NaN */
    double lost[2];                    /* what the area has lost when its edges went to whole pixels */
    double row;                        /* the height of the rows, in whole pixels; 0: the content is not rows */
    double scale;                      /* the pixels per DIP that `view`, `row` and origin[1] are whole ones of. Until the next arrange the
                                        * window can have others, and so can the one that is laid out while somebody asks */
    double base_row, base_from;        /* `row` and origin[1] that base[1] is about */
    double said_y, base_said;          /* origin[1] before it went to a whole pixel, and that of base_from */
    uint64_t rows;                     /* how many */
    uint64_t told_first;               /* what a screen reader has heard of */
    uint32_t told_rows;
    bool bars[2];
    bool overlay;
    bool has_content;
    bool laid;                         /* has been given in an arrange */
    bool fresh;                        /* that was the first one, or there has been none */
    bool following;                    /* a pointer */
    bool goal_follows;                 /* the motion with a goal is for that */
    bool moved;                        /* since a screen reader has been told */
    /* Content that can be zoomed (widget_zoom_area.c). Then all that is above goes on in DIP, at the zoom that there is now. */
    bool zooms;
    bool drifts;                       /* a zoom is under way: it is drawn where it is, and not on whole pixels */
    bool held;                         /* by that, or by a button that moves it: it has not come to rest */
    uint8_t ends[2];                   /* LNV_ZOOM_ENDS_* */
    double shift[2];                   /* while it drifts: how far from its position it is drawn, less than a pixel */
    double said[2];                    /* the position that the last onScroll was about */
    struct LnvUiZoomArea_ *zoom;       /* NULL: nobody has asked for it */
} LnvUiAreaState_;

/* Where the content can go from here, and where it is. */
typedef struct LnvUiAreaSpan_ {
    double min[2], max[2], pos[2];
    double beyond[2];                  /* a zoom has left it there: `pos` is so far before `min` (< 0) or after `max` of what it
                                        * could go to otherwise. It can only come back */
} LnvUiAreaSpan_;

/* NULL: `n` is not based on ScrollArea. */
LnvUiAreaState_ *lnv_uiarea_state_(const LnvUi *ui, const LnvUiNode_ *n);
/* The same in a function of ui_custom.h, which returns what this returns unless it is LNV_OK. `in_arrange`: also while the node itself
 * is arranged. */
LnvResult lnv_uiarea_enter_(const LnvUi *ui, LnvNode node, const char *fn, bool in_arrange, LnvUiNode_ **out_n,
                            LnvUiAreaState_ **out_st);
LnvUiAreaSpan_ lnv_uiarea_span_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiAreaState_ *st);
LnvRect lnv_uiarea_inner_(const LnvUiAreaState_ *st); /* the view inside of contentInsets */
/* What is at the corner of `view`, DIP, as it is drawn. */
double lnv_uiarea_x_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiAreaState_ *st, const LnvUiAreaSpan_ *s, int a);
/* Moves the content to a position, limited to what there is, and raises onScroll: the node may be gone afterwards. */
void lnv_uiarea_place_(LnvUi *ui, LnvNode node, const double *to);
/* lnv_scroll_area_set_content after all has been looked at: it cannot fail. `said_y`: c->y before it went to a whole pixel. */
void lnv_uiarea_take_(LnvUi *ui, LnvNode node, LnvUiNode_ *n, LnvUiAreaState_ *st, const LnvScrollContent *c, double said_y);
/* Which bars there are, and what they leave of the area. `again`: those that are there stay. */
void lnv_uiarea_lay_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiAreaState_ *st, bool again);
bool lnv_uiarea_extent_ok_(double from, double size);
bool lnv_uiarea_area_ok_(LnvRect area);

#endif
