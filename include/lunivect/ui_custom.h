/*
 * Lunivect UI - what widgets need that an application writes itself (RFC-0043).
 * SPDX-License-Identifier: MIT
 *
 * A widget class is registered with lnv_ui_register_widget (ui.h). Here is ScrollArea, the base of widgets that scroll what they
 * draw: the class says how large its content is, and asks where it is when it draws. The wheel, smooth scrolling, scrollbars,
 * fingers, scrolling at the edges while something is dragged, and accessibility are the same as in the built-in widgets.
 * After that what a widget can ask the UI for: fonts, the text style and the theme that are in effect, and the clipboard; what it is
 * made of: timers, children of its own, and keys; and how a screen reader hears that something is different now.
 * @stability experimental
 */
#ifndef LUNIVECT_UI_CUSTOM_H
#define LUNIVECT_UI_CUSTOM_H

#include "lunivect/ui.h"

#include <math.h>
#include <string.h>

LNV_EXTERN_C_BEGIN

/* ==== ScrollArea: the base of widgets that scroll (RFC-0043 §4) ============================== */
/*
 * LnvWidgetClassDesc.base is "ScrollArea", which lnv_ui_register_widget_scroll_area (ui_widgets.h) registers; calling that again
 * returns LNV_ERR_ALREADY_EXISTS, which is fine. The class has its own state and goes on where ScrollArea ends: it can have
 * `event` for itself, and what that does not handle the ScrollArea sees. In a layout the class has the properties smoothScroll,
 * scrollBarStyle, scrollBarVisibility, contentInsets and edgeFade, and the event onScroll. Like with every class, `semantic_role`,
 * `focusable` and `content` are not those of the base: say them.
 *
 * Many rows of one height, as in a list, a log or a table of bytes: give row_height and row_count, and the UI does the rest of
 * what is about rows: whole pixels, the first row stays when the font changes, which rows are in view, and with
 * LnvWidgetCallbacks.semantic_row the rows of a screen reader. Draw all of them like this:
 *
 *     LnvScrollState st = lnv_scroll_state_init();
 *     uint32_t i;
 *     if (lnv_scroll_area_state(self->ui, self->node, &st) != LNV_OK) return;
 *     if (lnv_scroll_area_push_view(self->ui, self->node, canvas) != LNV_OK) return;
 *     for (i = 0u; i < st.rows_in_view; ++i) draw_row(self, canvas, st.first_row + i, lnv_scroll_row_rect(&st, st.first_row + i));
 *     lnv_canvas_pop(canvas);
 *
 * The wheel scrolls when `event` returns false. A press on a scrollbar never comes to `event`: ScrollArea takes it first, also
 * where the bar floats over the content. A finger scrolls at once; only after a tap, or when it has rested for half a
 * second, does the class hear of it as of a mouse, so that code which selects with the mouse selects with a finger as well. What
 * a finger can drag without waiting is said with the callback `touch_drag`. No key scrolls: move the caret and call
 * lnv_scroll_area_reveal.
 *
 * Children of the node are part of the content: `arrange` puts them where it is, and they are seen and hit only in
 * LnvScrollState.view. What is beside `area`, such as a header, the class draws itself; an editor or a button there is a widget
 * next to this one.
 */

#define LNV_SCROLL_STICK_BOTTOM   0x1u /* while the end is in view it stays in view when the content or the view changes */
#define LNV_SCROLL_STICK_RIGHT    0x2u
#define LNV_SCROLL_WHEEL_SIDEWAYS 0x4u /* the wheel moves the content sideways, and with Shift up and down */

/**
 * What a widget based on ScrollArea has to scroll. All of it is in DIP. The content has coordinates of its own, which
 * begin at x, y: they may be negative, and may change while it is scrolled. Begin with lnv_scroll_content_default: with 0 in all
 * of it, at_x and at_y say that the content is at 0.
 * @stability experimental
 */
typedef struct LnvScrollContent {
    uint32_t size;
    uint32_t flags;                   /* LNV_SCROLL_* */
    LnvRect area;                     /* local to the node: the part of it that scrolls, with room for the bars. What is
                                       * beside it, such as headers and row numbers, stays where it is. Its edges go to whole
                                       * pixels, inwards from the middle of one; content that has room in it before that does
                                       * not scroll */
    double x, y;                      /* where the content begins; usually 0. With rows, `y` goes to a whole pixel */
    double width, height;             /* >= 0. Exact to a pixel up to 1e13; no number of the content is beyond 1e30 */
    /* What is at the top left corner of the view, inside of contentInsets, after this call; limited to what there is, so INFINITY
     * is the end. NAN: the position stays. It raises no onScroll and ends an animation on that axis. For the first layout, and for
     * when the widget lays out its content anew and knows where the reader was. */
    double at_x, at_y;
    double at_row;                    /* in place of at_y, where the content is rows: the row at the top; 12.5 is the middle of
                                       * row 12. NAN: see at_y */
    double row_height;                /* > 0 (at most 1e6 DIP): the content is row_count rows, one below the other from `y` on,
                                       * and `height` is not read. Rounded to whole pixels, at least one: LnvScrollState.row_height.
                                       * When it changes, the row at the top of the view stays there */
    uint64_t row_count;
} LnvScrollContent;

/** @return `size` set, `at_*` NAN, the rest 0. @ownership Value return. @thread any-thread @stability experimental */
LNV_INLINE LnvScrollContent lnv_scroll_content_default(void)
{
    LnvScrollContent c;
    memset(&c, 0, sizeof(c));
    c.size = (uint32_t)sizeof(LnvScrollContent);
    c.at_x = c.at_y = c.at_row = (double)NAN;
    return c;
}

/**
 * Where the content of a ScrollArea is now.
 * @stability experimental
 */
typedef struct LnvScrollState {
    uint32_t size;
    uint32_t reserved;                /* 0 */
    LnvRect view;                     /* local to the node: where the content is seen. Clip to it, and draw what is at
                                       * (cx, cy) of the content at (view.x + (float)(cx - x), view.y + (float)(cy - y)) */
    double x, y;                      /* the content at the top left corner of `view`; on a whole pixel, unless a zoom is under way.
                                       * Before the beginning or beyond the end while a finger pulls it there, or below contentInsets */
    double pos_x, pos_y;              /* the scroll position, as in lnv_scroll_area_scroll_to */
    double min_x, min_y;              /* where the content begins: LnvScrollContent.x and y */
    double max_x, max_y;              /* the position goes from min to max; equal: nothing to scroll. Infinite with
                                       * LNV_ZOOM_ENDS_NONE */
    /* 0 if the content is not rows: */
    double row_height;                /* whole pixels. Row `r` begins at min_y + (double)r * row_height; a float, such as
                                       * LnvGlyphCell.height, is not exact enough for that */
    uint64_t row_count;
    uint64_t first_row;               /* the first one in view */
    float first_row_y;                /* its top, local to the node: above view.y if a part of the row is cut off */
    uint32_t rows_in_view;            /* with those that are cut off */
} LnvScrollState;

/** @return `size` set, the rest 0. @ownership Value return. @thread any-thread @stability experimental */
LNV_INLINE LnvScrollState lnv_scroll_state_init(void)
{
    LnvScrollState s;
    memset(&s, 0, sizeof(s));
    s.size = (uint32_t)sizeof(LnvScrollState);
    return s;
}

#define LNV_SCROLL_PART_ID 0x80000000u /* parts for screen readers that the class makes itself, besides rows, begin here */

/** Where a row is, local to the node, as wide as the view; it may be out of view. @return The rectangle. @ownership Pure function.
 * @thread any-thread @stability experimental */
LNV_INLINE LnvRect lnv_scroll_row_rect(const LnvScrollState *state, uint64_t row)
{
    const double rows = row >= state->first_row ? (double)(row - state->first_row) : -(double)(state->first_row - row);
    LnvRect r;
    r.x = state->view.x;
    r.y = (float)((double)state->first_row_y + rows * state->row_height);
    r.w = state->view.w;
    r.h = (float)state->row_height;
    return r;
}

/** Whether something of a row is in view. @return true if it is. @ownership Pure function. @thread any-thread
 * @stability experimental */
LNV_INLINE bool lnv_scroll_row_in_view(const LnvScrollState *state, uint64_t row)
{
    return row >= state->first_row && row - state->first_row < state->rows_in_view;
}

/**
 * The row at `y` (local to the node), or beside the rows in view the nearest one of them, which is what selecting with the
 * pointer wants.
 * @return false if `y` is on no row in view; `*out_row` is the nearest one then, and 0 if there is none.
 * @ownership Pure function.
 * @thread any-thread
 * @stability experimental
 */
LNV_INLINE bool lnv_scroll_row_at(const LnvScrollState *state, float y, uint64_t *out_row)
{
    /* The top of a row, as a float, can be a little above it. */
    const double at = state->row_height > 0.0 ? floor(((double)y - (double)state->first_row_y + 0.001) / state->row_height) : -1.0;
    const uint32_t last = state->rows_in_view > 0u ? state->rows_in_view - 1u : 0u;
    *out_row = state->first_row + (at >= (double)last ? last : (at > 0.0 ? (uint32_t)at : 0u));
    return state->rows_in_view > 0u && at >= 0.0 && at <= (double)last && y >= state->view.y && y < state->view.y + state->view.h;
}

/** The number of a row as a part for screen readers, for lnv_node_semantics_changed. @return 1 to 0x7FFFFFFF. @ownership Pure
 * function. @thread any-thread @stability experimental */
LNV_INLINE uint32_t lnv_scroll_row_id(uint64_t row)
{
    return (uint32_t)(row % 0x7FFFFFFFu) + 1u;
}

/**
 * Say what `node`, whose class is based on ScrollArea, has to scroll. Only for the class itself: call it in `arrange`,
 * each time, and in `event` when the content changes together with the position, as with zooming.
 * The position stays where it is in the content if that is still possible. This raises no onScroll and does not end a
 * motion that runs. Out of layout the widget is arranged and drawn again.
 * A classic scrollbar takes room from `area`, and only this function knows whether there is one: lay out what depends on
 * the width in `*out_view`, and if that changes the height, call this again. In the same `arrange` a bar that has appeared
 * stays, so the second answer is final.
 * @param out_view  receives LnvScrollState.view; may be NULL.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not based on ScrollArea; a number that is not finite or beyond 1e30, but for `at_*`;
 *         `row_height` > 1e6 DIP; a negative size; unknown flags),
 *         LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION (measure, draw, semantics), LNV_ERR_WRONG_THREAD. `*out_view` is zero
 *         then, and nothing has changed.
 * @ownership Copies `content`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_scroll_area_set_content(LnvUi *ui, LnvNode node, const LnvScrollContent *content, LnvRect *out_view);

/**
 * Where the content is now. Can be called everywhere, also in `draw`. Zero until lnv_scroll_area_set_content was called.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership Writes to `*io_state`, as much as its `size` says.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_scroll_area_state(const LnvUi *ui, LnvNode node, LnvScrollState *io_state);

/**
 * For the `draw` of a class that is based on ScrollArea: clip to LnvScrollState.view, with the fade that `edgeFade` asks for.
 * Draw the content, then call lnv_canvas_pop.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD; nothing is pushed then.
 * @ownership Borrows its arguments.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_scroll_area_push_view(const LnvUi *ui, LnvNode node, LnvCanvas *canvas);

/**
 * Scroll to a position, limited to what there is: INFINITY is the end. A NaN leaves that axis alone. Raises onScroll if something
 * has moved. Before the first layout the position is kept and taken with the first lnv_scroll_area_set_content.
 * @param animate  go there smoothly; at once with reduced motion.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE (also if an onScroll handler has destroyed `node`),
 *         LNV_ERR_PRECONDITION (layout, draw, semantics), LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `ui`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_scroll_area_scroll_to(LnvUi *ui, LnvNode node, double x, double y, bool animate);

/**
 * Scroll as little as needed to show a rectangle of the content, clear of contentInsets. If it is larger than the view,
 * its beginning is shown. `x` or `y` NaN: leave that axis alone. What is beyond the end that the last
 * lnv_scroll_area_set_content gave cannot be shown: when the content has grown, call that first.
 * @param align  LNV_LIST_SCROLL_NEAREST, or where to put it: _START, _CENTER, _END.
 * @return As lnv_scroll_area_scroll_to.
 * @ownership Borrows `ui`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_scroll_area_reveal(LnvUi *ui, LnvNode node, double x, double y, double width, double height,
                                         LnvListScrollAlign align, bool animate);

/**
 * lnv_scroll_area_reveal for a row, where the content is rows: "go to line n", and after each move of a caret. Nobody has to know
 * where the row is. While there are no rows yet, because there has been no layout, no font or nothing to show, this is kept, and
 * done without a motion and without onScroll as soon as there are some, whatever `at_*` say in lnv_scroll_area_set_content that one
 * time; after that they count again. The last call counts, and so does a later one of lnv_scroll_area_scroll_to or
 * lnv_scroll_area_reveal.
 * @param row    beyond the last one: the last one, so UINT64_MAX is the end. As with lnv_scroll_area_reveal, when there are more rows
 *               now, call lnv_scroll_area_set_content first.
 * @param x      with `width`: what of the row has to be seen, such as the column of the caret. NaN: do not scroll sideways.
 * @param align  LNV_LIST_SCROLL_NEAREST: no more than needed; or _START, _CENTER, _END.
 * @return As lnv_scroll_area_scroll_to; LNV_ERR_INVALID_ARGUMENT also if the content is not rows.
 * @ownership Borrows `ui`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_scroll_area_reveal_row(LnvUi *ui, LnvNode node, uint64_t row, double x, double width, LnvListScrollAlign align,
                                             bool animate);

/**
 * For selecting with the pointer: while it is outside of the view, or over contentInsets, the content moves after it, the faster
 * the further out.
 * Call this in `event` for each POINTER_MOVE of the selection, with the pointer captured. After each step the class gets
 * LNV_UI_EVENT_SCROLL, and can select up to the pointer again. Ends by itself when the pointer is back inside, released or
 * cancelled.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (also: `event` is not of the pointer, or its `current` is not `node`),
 *         LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION (also: `node` has not captured the pointer), LNV_ERR_WRONG_THREAD,
 *         LNV_ERR_OUT_OF_MEMORY.
 * @ownership Copies what it needs of `event`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_scroll_area_follow_pointer(LnvUi *ui, LnvNode node, const LnvUiEvent *event);

/**
 * How much of LnvScrollContent.area a classic scrollbar takes when there is one. For `measure`, where nobody knows yet whether
 * there will be one: a widget that wants all of its columns to be seen asks for this much more.
 * @return DIP; 0 if the bars float over the content, are never shown, or `node` is not based on ScrollArea.
 * @ownership Pure query.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API float lnv_scroll_area_bar_width(const LnvUi *ui, LnvNode node);

/* ==== Content that can be zoomed (RFC-0043 §18.1) ============================================
 *
 * A picture, a timeline, a canvas, a map, a graph of nodes: a class based on ScrollArea that calls lnv_scroll_area_set_zoom_content
 * in `arrange` where another one calls lnv_scroll_area_set_content. What the user does to move and zoom it is in `flags`: ScrollArea
 * does that, and the class needs no code for it.
 *
 *     static void graph_arrange(const LnvWidgetSelf *self, LnvRect box)
 *     {
 *         LnvZoomContent c = lnv_zoom_content_default();
 *         c.flags |= LNV_ZOOM_WHEEL;
 *         c.area = box;
 *         c.x = left; c.y = top; c.width = right - left; c.height = bottom - top;
 *         c.ends_x = c.ends_y = LNV_ZOOM_ENDS_FREE;
 *         (void)lnv_scroll_area_set_zoom_content(self->ui, self->node, &c, NULL);
 *     }
 *
 *     static void graph_draw(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
 *     {
 *         LnvZoomState z = lnv_zoom_state_init();
 *         if (lnv_scroll_area_zoom_state(self->ui, self->node, &z) != LNV_OK) return;
 *         lnv_canvas_push_clip_rect(canvas, z.view);
 *         lnv_canvas_push_transform(canvas, &z.to_view);
 *         ... for each node of the graph that lnv_zoom_in_view says is in view:
 *             draw it at (float)(node->x - z.origin_x), (float)(node->y - z.origin_y)
 *         lnv_canvas_pop(canvas);
 *         lnv_canvas_pop(canvas);
 *     }
 *
 * These never come to `event`, ScrollArea takes them first, as it does with a press on a scroll bar: the middle button with
 * LNV_ZOOM_MIDDLE_DRAG, the left one while Space is held with LNV_ZOOM_SPACE_DRAG, and the moves and the release after them. It does
 * not while a pointer is captured. All else is for `event` first, and for ScrollArea if that returns false: the wheel, two fingers,
 * LNV_ZOOM_LEFT_DRAG, and the key Space, which ScrollArea only takes note of: other handlers and shortcuts get it, too.
 *
 * LNV_UI_EVENT_SCROLL says that the position or the zoom has changed, whoever has changed it; what has changed in `arrange` is said
 * in the next frame. That is the place to ask for the zoom and to raise an event of one's own.
 *
 * lnv_scroll_area_state, _scroll_to, _reveal and _follow_pointer go on in DIP: what is at x in the content is at x * zoom_x there.
 * Each of these commands ends a zoom that is under way.
 */

/** How far the content can be moved along one axis. @stability experimental */
typedef uint32_t LnvZoomEnds;
#define LNV_ZOOM_ENDS_HARD   0u /* as with a text: nothing is seen beyond the ends. Content that is smaller than the view is at its beginning */
#define LNV_ZOOM_ENDS_CENTER 1u /* the same, but content that is smaller is in the middle: a picture */
#define LNV_ZOOM_ENDS_FREE   2u /* until only a little of it is in view, 48 DIP: a graph, a canvas */
#define LNV_ZOOM_ENDS_NONE   3u /* there are none, and no scroll bar: a map */

/* LnvZoomContent.flags, together with LNV_SCROLL_STICK_* and LNV_SCROLL_WHEEL_SIDEWAYS. */
#define LNV_ZOOM_X           0x00000100u /* what the user zooms: both, or for a timeline only X */
#define LNV_ZOOM_Y           0x00000200u
#define LNV_ZOOM_STICK_FIT   0x00000400u /* begins with all of the content in view, and keeps it so when the size or the content changes,
                                          * until somebody zooms or scrolls, or changes the content while the pointer is captured, as
                                          * when a part of it is dragged. Showing all of it with lnv_scroll_area_zoom_to_show begins that
                                          * again */
#define LNV_ZOOM_WHEEL       0x00001000u /* the wheel zooms; with Shift it scrolls sideways. Without this, and always on a touchpad, it
                                          * scrolls. Over something inside that the wheel can scroll, a list, it scrolls that; and if that is
                                          * at its end, what is around the widget may scroll, but nothing is zoomed */
#define LNV_ZOOM_CTRL_WHEEL  0x00002000u /* the wheel with Ctrl, or Command, zooms, over such a list as well. So does a pinch on a touchpad
                                          * in Windows */
#define LNV_ZOOM_PINCH       0x00004000u /* two fingers zoom and move, on the screen and on a touchpad */
#define LNV_ZOOM_MIDDLE_DRAG 0x00008000u /* the middle button moves the content */
#define LNV_ZOOM_SPACE_DRAG  0x00010000u /* so does the left one while Space is held, if the widget itself has the focus */
#define LNV_ZOOM_LEFT_DRAG   0x00020000u /* and the left one alone, where the class does not want the press: a map, a picture. It is still a
                                          * click if the pointer does not move away. What can be dragged in it comes first: a pin on a map.
                                          * Nothing moves if LNV_UI_EVENT_DRAG_PREPARE or _DRAG_START, which go up to the widget, begins a
                                          * drag, captures the pointer, or, for _DRAG_START, is handled */

/**
 * What a widget based on ScrollArea has to show at any size. Begin with lnv_zoom_content_default.
 * @stability experimental
 */
typedef struct LnvZoomContent {
    uint32_t size;
    uint32_t flags;                     /* LNV_ZOOM_*, LNV_SCROLL_* */
    LnvRect area;                       /* as in LnvScrollContent: local to the node. A ruler or a header is outside of it */
    double x, y, width, height;         /* all of the content in its own units, which are DIP at zoom 1. It may begin below 0. With
                                         * LNV_ZOOM_ENDS_NONE only lnv_scroll_area_zoom_to_show wants to know it */
    LnvZoomEnds ends_x, ends_y;
    double min_zoom, max_zoom;          /* 1e-30 to 1e30 */
    double min_zoom_y, max_zoom_y;      /* if they are others for Y; 0: the same */
    double fit_zoom;                    /* the same: showing all of something does not make it larger than that */
    float fit_room;                     /* and leaves so much around it, DIP */
} LnvZoomContent;

/** @return flags X, Y, CTRL_WHEEL, PINCH, MIDDLE_DRAG and SPACE_DRAG, ends HARD, zoom 0.1 to 10, fit_zoom 1, fit_room 24, the rest 0.
 * @ownership Value return. @thread any-thread @stability experimental */
LNV_INLINE LnvZoomContent lnv_zoom_content_default(void)
{
    LnvZoomContent c;
    memset(&c, 0, sizeof(c));
    c.size = (uint32_t)sizeof(LnvZoomContent);
    c.flags = LNV_ZOOM_X | LNV_ZOOM_Y | LNV_ZOOM_CTRL_WHEEL | LNV_ZOOM_PINCH | LNV_ZOOM_MIDDLE_DRAG | LNV_ZOOM_SPACE_DRAG;
    c.min_zoom = 0.1;
    c.max_zoom = 10.0;
    c.fit_zoom = 1.0;
    c.fit_room = 24.0f;
    return c;
}

/**
 * Where the content is now, and how large.
 * @stability experimental
 */
typedef struct LnvZoomState {
    uint32_t size;
    bool moving;                        /* a zoom is under way: an animation, or two fingers */
    bool panning;                       /* the user moves the content with a button; none of that comes to the class */
    LnvRect view;                       /* LnvScrollState.view: clip to it */
    double x, y;                        /* what is at the top left corner of `view`, in the units of the content */
    double zoom_x, zoom_y;              /* DIP for one unit */
    /* For drawing: subtract the origin from everything, as doubles, and draw the rest as floats with `to_view`. That is exact however
     * far away it is. The origin is near the view and stays the same for a while: what has been worked out with it is good until it is
     * another one. */
    double origin_x, origin_y;
    LnvMat3 to_view;
} LnvZoomState;

/** @return `size` set, the rest 0. @ownership Value return. @thread any-thread @stability experimental */
LNV_INLINE LnvZoomState lnv_zoom_state_init(void)
{
    LnvZoomState s;
    memset(&s, 0, sizeof(s));
    s.size = (uint32_t)sizeof(LnvZoomState);
    return s;
}

/** Where a point of the content is. @return Local to the node. @ownership Pure function. @thread any-thread @stability experimental */
LNV_INLINE LnvVec2 lnv_zoom_to_view(const LnvZoomState *state, double x, double y)
{
    LnvVec2 p;
    p.x = (float)((double)state->view.x + (x - state->x) * state->zoom_x);
    p.y = (float)((double)state->view.y + (y - state->y) * state->zoom_y);
    return p;
}

/** What of the content is at a point that is local to the node, such as LnvUiEvent.position. `state` is one that
 * lnv_scroll_area_zoom_state has filled in. @ownership Writes `*out_x` and `*out_y`. @thread any-thread @stability experimental */
LNV_INLINE void lnv_zoom_from_view(const LnvZoomState *state, LnvVec2 local, double *out_x, double *out_y)
{
    *out_x = state->x + ((double)local.x - (double)state->view.x) / state->zoom_x;
    *out_y = state->y + ((double)local.y - (double)state->view.y) / state->zoom_y;
}

/** Where a part of the content is: for lnv_widget_arrange_child, for `bounds_dip`. @return Local to the node. @ownership Pure
 * function. @thread any-thread @stability experimental */
LNV_INLINE LnvRect lnv_zoom_rect(const LnvZoomState *state, double x, double y, double width, double height)
{
    const LnvVec2 p = lnv_zoom_to_view(state, x, y);
    LnvRect r;
    r.x = p.x;
    r.y = p.y;
    r.w = (float)(width * state->zoom_x);
    r.h = (float)(height * state->zoom_y);
    return r;
}

/** Whether something of a part of the content is in view, or touches it. @return true if it is. @ownership Pure function.
 * @thread any-thread @stability experimental */
LNV_INLINE bool lnv_zoom_in_view(const LnvZoomState *state, double x, double y, double width, double height)
{
    return (x - state->x) * state->zoom_x <= (double)state->view.w && (x - state->x + width) * state->zoom_x >= 0.0 &&
           (y - state->y) * state->zoom_y <= (double)state->view.h && (y - state->y + height) * state->zoom_y >= 0.0;
}

/**
 * Say what `node`, whose class is based on ScrollArea, has to show at any size: in place of lnv_scroll_area_set_content, in
 * `arrange`, each time. The place and the zoom stay as they are if that is still possible.
 * @param out_view  receives LnvZoomState.view; may be NULL.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not based on ScrollArea; a number that is not finite, or beyond 1e30 DIP at the largest
 *         zoom; a negative size; a zoom that is not between 1e-30 and 1e30, or a `min_zoom` above `max_zoom`; unknown flags or ends),
 *         LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION (measure, draw, semantics), LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
 *         `*out_view` is zero then, and nothing has changed.
 * @ownership Copies `content`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_scroll_area_set_zoom_content(LnvUi *ui, LnvNode node, const LnvZoomContent *content, LnvRect *out_view);

/**
 * Where the content is now, and how large. Can be called everywhere, also in `draw`. For a node that has never called
 * lnv_scroll_area_set_zoom_content the zoom is 1.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership Writes to `*io_state`, as much as its `size` says.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_scroll_area_zoom_state(const LnvUi *ui, LnvNode node, LnvZoomState *io_state);

/**
 * Zoom around a point, which stays where it is unless an end of the content is in the way (LNV_ZOOM_ENDS_HARD, _CENTER). While a zoom
 * is under way this is about where that one goes. Before the first layout it changes the zoom that the content begins with.
 *
 * This and the next two are for content of lnv_scroll_area_set_zoom_content. As long as `arrange` calls lnv_scroll_area_set_content
 * they return LNV_OK, too, and nothing is seen of them: they are kept until it calls the other one.
 * @param at        local to the node; NAN: the middle of the view.
 * @param factor_x  1.2 is a step closer, 1.0 leaves that axis alone. If both are the same, both axes stop when one is at its limit.
 * @param animate   go there smoothly; at once with reduced motion.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (also: a factor or a zoom that is not between 1e-30 and 1e30, another number beyond 1e30),
 *         LNV_ERR_STALE_HANDLE (also if an onScroll handler has destroyed `node`), LNV_ERR_PRECONDITION (layout, draw, semantics),
 *         LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Borrows `ui`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_scroll_area_zoom_by(LnvUi *ui, LnvNode node, LnvVec2 at, double factor_x, double factor_y, bool animate);

/**
 * Bring a point of the content to the middle of the view. Before the first layout this is kept, and done with it. So it is while
 * a layout is due, because lnv_node_invalidate_layout has said that there is other content: that layout says what there is.
 * @param x, y            in the units of the content; NAN: what is there now.
 * @param zoom_x, zoom_y  limited to what LnvZoomContent says; NAN: as it is.
 * @return As lnv_scroll_area_zoom_by.
 * @ownership Borrows `ui`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_scroll_area_zoom_to(LnvUi *ui, LnvNode node, double x, double y, double zoom_x, double zoom_y, bool animate);

/**
 * Show a part of the content in the middle of the view, as large as there is room for: LnvZoomContent.fit_zoom, fit_room. Only
 * what the user can zoom is zoomed (LNV_ZOOM_X, _Y): a timeline shows these seconds, and scrolls to these tracks. The room is that
 * beside the scroll bars that there are at that zoom. Before the
 * first layout, and while one is due, this is kept, as with lnv_scroll_area_zoom_to: to show another document, say
 * lnv_node_invalidate_layout and then this.
 * @param x, width   in the units of the content; NAN, one of them: all of it from left to right.
 * @param y, height  the same from top to bottom; where Y is not zoomed, NAN leaves it where it is.
 * @return As lnv_scroll_area_zoom_by; LNV_ERR_INVALID_ARGUMENT also for a negative size.
 * @ownership Borrows `ui`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_scroll_area_zoom_to_show(LnvUi *ui, LnvNode node, double x, double y, double width, double height, bool animate);

/* ==== What a widget can ask for (RFC-0043 §6) ================================================ */
/* All of these can be called everywhere, also in `measure`, `arrange`, `draw` and the callbacks of a screen reader; only the two
 * for the clipboard cannot be called there. */

/**
 * The text engine that `ui` was created with, for layouts and for lnv_canvas_draw_glyph_run.
 * @return Borrowed pointer, or NULL if the UI has none (measure text as empty then), or on a wrong thread.
 * @ownership Owned by the application, which keeps it alive longer than `ui`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvTextEngine *lnv_ui_text_engine(const LnvUi *ui);

/**
 * The fonts that the widgets of `ui` use, for LnvTextLayoutDesc.
 * @return Borrowed pointer until the next lnv_ui_set_fonts, or NULL: the fonts of the system.
 * @ownership Retained by `ui`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvFontCollection *lnv_ui_fonts(const LnvUi *ui);

/**
 * The text style that is in effect on `node`: fontFamily, fontSize, fontWeight, fontStyle, lang, letterSpacing and
 * fontFeatures, its own or inherited, and `foreground` as the color. When one of them but the color changes, `measure` is called
 * again; `property_changed` is not if the value is inherited. So ask here in `measure`, and make layouts again when the key is
 * another one. Between a change and the next lnv_ui_update, and before the first one, this can still be the style from before.
 * @param out_key  may be NULL. Changes with everything that a kept layout depends on: the fields above except the color,
 *                 the fonts of the UI, and pixels per DIP. Never 0.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY (all but the
 *         font features is there). After the other errors both are zero.
 * @ownership The strings and features in `*out_style` are borrowed until the UI is changed or updated.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_node_text_style(const LnvUi *ui, LnvNode node, LnvTextStyle *out_style, uint64_t *out_key);

/**
 * Lay out text in the style that is in effect on the widget, as in lnv_node_text_style, with the fonts of the UI. Draw it with
 * lnv_canvas_draw_text_layout (render2d_text.h). Several styles, other alignment or "..." at the end: lnv_text_layout_create.
 * @param len         bytes, or SIZE_MAX: `utf8` ends with a NUL.
 * @param max_width   DIP: lines are broken between words; 0 = only where the text has a line break.
 * @param line_height DIP from line to line; 0 = as the font wants it.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (the UI has no text engine), LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY. `*out_layout` is NULL then.
 * @ownership The caller owns `*out_layout`, and destroys it with lnv_text_layout_destroy, at the latest in `fini`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_widget_make_text(const LnvWidgetSelf *self, const char *utf8, size_t len, float max_width, float line_height,
                                                      LnvTextLayout **out_layout);

/**
 * Pixels per DIP where `node` is shown; windows on different monitors can differ. A change measures everything again.
 * @return > 0; 1 if `node` is invalid or on a wrong thread.
 * @ownership Pure query.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API float lnv_node_content_scale(const LnvUi *ui, LnvNode node);

/**
 * The time of the current frame, or between two frames that of the last one, on the clock of lnv_widget_set_timer and
 * LnvUiEvent.timestamp_ns.
 * @return Nanoseconds; 0 before the first frame or on a wrong thread.
 * @ownership Pure query.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API int64_t lnv_ui_time_ns(const LnvUi *ui);

/**
 * Look up a token, such as "color.accent", in the theme that is in effect on `node`: its own, or that of the nearest node above
 * it that has one, or that of the UI. When it changes the node is drawn again.
 * @return LNV_OK, LNV_ERR_NOT_FOUND, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD. The type of
 *         `*out_value` is LNV_VALUE_NONE then.
 * @ownership Pointers in `*out_value` are borrowed until the UI is changed or updated.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_node_theme_token(const LnvUi *ui, LnvNode node, const char *name, LnvValue *out_value);

/**
 * Put text on the clipboard of the system, through LnvUiHostServices.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (also: not UTF-8), LNV_ERR_UNSUPPORTED (the host has no clipboard),
 *         LNV_ERR_PRECONDITION (layout, draw, semantics), LNV_ERR_WRONG_THREAD, or what the host returns.
 * @ownership Copies `utf8`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_set_clipboard_text(LnvUi *ui, const char *utf8);

/**
 * Append the text on the clipboard of the system to `io_text`; nothing if there is none.
 * @return As lnv_ui_set_clipboard_text, and LNV_ERR_OUT_OF_MEMORY.
 * @ownership `io_text` belongs to the caller.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_get_clipboard_text(LnvUi *ui, LnvStrBuf *io_text);

/**
 * LnvWidgetClassDesc.user of `widget`, or of the nearest class above it that has one. For bindings to other languages, whose
 * callbacks are the same functions for all classes.
 * @return Borrowed pointer, or NULL.
 * @ownership Owned by the application, which keeps it alive longer than `ui`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API void *lnv_ui_widget_user(const LnvUi *ui, LnvWidgetClassId widget);

/* ==== Text in cells (RFC-0043 §17.6) ========================================================= */
/*
 * For terminals, bytes and code: every character takes one cell or two, all cells have the same size, and that is whole pixels.
 * Each character is laid out by itself, so there are no ligatures; characters that the font does not have come from other fonts, as
 * in all text; bold and italic do not change the cells.
 *
 *     measure:  (void)lnv_glyph_grid_update(self, &s->grid);                 each time; it is NULL at first
 *               cell = lnv_glyph_grid_cell(s->grid);                         zero while there is no font
 *     draw:     lnv_glyph_grid_draw(s->grid, canvas, lnv_vec2(x + column * cell.width, row_top), text, len, color, 0u);
 *     fini:     lnv_glyph_grid_destroy(s->grid);
 *
 * Draw what is behind the text, underlines and the caret with lnv_canvas_fill_rect.
 */

typedef struct LnvGlyphGrid LnvGlyphGrid;

/** The size of a cell in DIP; all of it is whole pixels. @stability experimental */
typedef struct LnvGlyphCell {
    float width, height;
    float baseline;                   /* below the top of the cell */
    float underline, underline_height;/* the top of an underline, below that of the cell, and how high it is */
} LnvGlyphCell;

#define LNV_GLYPH_BOLD   0x1u
#define LNV_GLYPH_ITALIC 0x2u

/**
 * Make the grid for the font that is in effect on the widget, or make it anew if the font, its size or the pixels per DIP are
 * others than before; else it does next to nothing. Call it in `measure`, each time.
 * @param io_grid  points to NULL at first. After an error it is as before.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (the UI has no text engine), LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
 * @ownership `*io_grid` belongs to the caller: destroy it in `fini`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_glyph_grid_update(const LnvWidgetSelf *self, LnvGlyphGrid **io_grid);

/** Destroy a grid; NULL is ignored. @return none. @ownership Consumes `grid`. @thread owner-thread @stability experimental */
LNV_API void lnv_glyph_grid_destroy(LnvGlyphGrid *grid);

/** @return The size of a cell; zero if `grid` is NULL. @ownership Pure query. @thread owner-thread @stability experimental */
LNV_API LnvGlyphCell lnv_glyph_grid_cell(const LnvGlyphGrid *grid);

/**
 * Draw a piece of one line in one color. Each character begins a cell, from left to right, also in scripts that go the other way;
 * those without a width and control characters are not drawn.
 * @param at     the top left corner of the first cell.
 * @param len    bytes, or SIZE_MAX: `utf8` ends with a NUL.
 * @param style  LNV_GLYPH_*.
 * @return The columns that the text takes: those of lnv_text_cell_width. 0 if `grid`, `canvas` or `utf8` is NULL.
 * @ownership Borrows `utf8`. Keeps the glyphs of up to 4096 characters.
 * @thread owner-thread, in `draw`
 * @stability experimental
 */
LNV_API uint32_t lnv_glyph_grid_draw(LnvGlyphGrid *grid, LnvCanvas *canvas, LnvVec2 at, const char *utf8, size_t len, LnvColor8 color,
                                     uint32_t style);

/* ==== Layout, timers, parts and keys (RFC-0043 §10) ========================================== */

/**
 * Measure, arrange and draw `node` again with the next update, although no property has changed: what it shows has another
 * size now. If only the picture is another one, lnv_node_invalidate_render is enough. Does nothing during layout, draw and
 * semantics but log an error.
 * @return none. Ignores stale handles.
 * @ownership Borrows `ui`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API void lnv_node_invalidate_layout(LnvUi *ui, LnvNode node);

/** LNV_UI_EVENT_TIMER. @stability experimental */
typedef struct LnvTimerEventArgs {
    uint32_t id;                      /* of lnv_widget_set_timer; 0 = lnv_widget_request_timer */
} LnvTimerEventArgs;

#define LNV_WIDGET_TIMER_ID_MAX 0xFFFFu

/**
 * Send LNV_UI_EVENT_TIMER to `self->node` once, in the first frame at or after `time_ns` (lnv_ui_time_ns), which is
 * requested from the host. A timer of the same id that waits already is moved to `time_ns`, sooner or later. Timers with
 * other ids and that of lnv_widget_request_timer are not touched. Gone with the node.
 * In `event` return true only for ids of your own: a base class can have timers as well. The ids are those of the node, so a class
 * that extends another one needs ids that the other does not use. None of the classes of Lunivect uses one, ScrollArea and the
 * other built-in widgets included: all ids up to LNV_WIDGET_TIMER_ID_MAX are for the classes of applications.
 * @param id  1 to LNV_WIDGET_TIMER_ID_MAX.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Borrows `self`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_widget_set_timer(const LnvWidgetSelf *self, uint32_t id, int64_t time_ns);

/**
 * Cancel a timer of lnv_widget_set_timer; nothing if none waits.
 * @return none.
 * @ownership Borrows `self`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API void lnv_widget_cancel_timer(const LnvWidgetSelf *self, uint32_t id);

/**
 * Add a child that is a part of the widget, usually in `init`: an editor, a button. It does not count as content, so a class
 * with LNV_CONTENT_NONE can have some, and the application can still give one child to a class with LNV_CONTENT_SINGLE. The
 * widget measures and arranges it like any other child, and finds it with lnv_node_first_child like any other; Panel, Button and
 * Window lay out only their first child, so a class that is based on one of them and has parts besides content needs `measure` and
 * `arrange` of its own. A part that is taken out or given to another parent is a part no more. Set accessibleHidden if a screen
 * reader should not find it. Not for classes that extend ListView, ScrollView, TabView, TableView or TreeView, whose children are
 * their rows, pages or content.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (a cycle, the root of the UI, such a class), LNV_ERR_LIMIT_EXCEEDED (depth),
 *         LNV_ERR_PRECONDITION (layout, draw, semantics; an open popup, or the root of a window), LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_WRONG_THREAD.
 * @ownership The child is destroyed with the widget.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_widget_append_internal(const LnvWidgetSelf *self, LnvNode child);

/**
 * The modifiers of an event for comparing: LNV_MOD_PRIMARY instead of Ctrl, or of Command on Apple systems, and without Caps
 * Lock and Num Lock. So `lnv_key_mods_normalize(k->mods) == (LNV_MOD_PRIMARY | LNV_MOD_SHIFT)` works everywhere, and also for the
 * keys that the edit menu sends.
 * @return LNV_MOD_*.
 * @ownership Pure function.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvKeyMods lnv_key_mods_normalize(LnvKeyMods mods);

/* ==== Screen readers (RFC-0043 §8) =========================================================== */
/*
 * What a widget says about itself and its parts it says in LnvWidgetCallbacks.semantics, semantic_virtual_children and
 * semantic_info. The number of a part (`sub_id`) has 32 bits and means the same part only while that is in view, so rows of a list
 * without end can have numbers that come round again:
 *
 *     static uint32_t row_id(uint64_t row) { return (uint32_t)(row % 0x7FFFFFFFu) + 1u; }
 *     static uint64_t row_of(uint64_t first_in_view, uint32_t id)
 *     {
 *         const uint64_t base = first_in_view % 0x7FFFFFFFu;
 *         return first_in_view + ((uint64_t)(id - 1u) + 0x7FFFFFFFu - base) % 0x7FFFFFFFu;
 *     }
 *
 * 0x80000000 and more are left for cells, buttons and the like. row_count, row_index, set_size and pos_in_set of LnvSemanticInfo have
 * 32 bits as well: where a number does not fit, leave 0 and say the place in the name, such as "address 0x1F4000000".
 *
 * The property accessibleHidden of a node (LNV_PROP_ACCESSIBLE_HIDDEN_*) leaves it out for a screen reader, with what is in it or
 * without. Its virtual children go with it, and no change of it is told.
 */

#define LNV_SEM_CHANGE_NAME      0x01u /* name or description */
#define LNV_SEM_CHANGE_VALUE     0x02u /* value or value_text */
#define LNV_SEM_CHANGE_TEXT_SEL  0x04u /* text_sel_start, text_sel_end; only for sub_id 0 */
#define LNV_SEM_CHANGE_STRUCTURE 0x08u /* virtual children have come, gone or moved */

/**
 * Tell assistive technology that what the semantic callbacks of `node` answer has changed; call it after the change. The UI finds
 * out by itself only about the focus, the state of the node, its built-in properties, scrolling, and properties of the class with
 * LNV_PROP_AFFECTS_SEMANTICS, for which it says LNV_SEM_CHANGE_VALUE. Costs next to nothing while nobody listens; several calls in
 * a frame are one event. Does nothing in measure, draw and semantics but log an error.
 * @param sub_id   0 = the widget itself, else one of its virtual children.
 * @param changes  LNV_SEM_CHANGE_*; unknown bits are ignored.
 * @return none. Ignores stale handles.
 * @ownership Borrows `ui`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API void lnv_node_semantics_changed(LnvUi *ui, LnvNode node, uint32_t sub_id, uint32_t changes);

/**
 * The same for states that `semantics` or `semantic_info` report by themselves, such as a row that is selected now.
 * LNV_STATE_* of the node are reported by the UI.
 * @param changed_states  the LNV_SEM_STATE_* that are different now from before; the UI asks for what they are.
 * @return none. Ignores stale handles, parts that are not there, and nodes whose `init` is not done: the UI cannot ask them yet.
 * @ownership Borrows `ui`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API void lnv_node_semantic_states_changed(LnvUi *ui, LnvNode node, uint32_t sub_id, uint32_t changed_states);

LNV_EXTERN_C_END

#endif /* LUNIVECT_UI_CUSTOM_H */
