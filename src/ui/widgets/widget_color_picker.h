/*
 * Lunivect UI - internal: what a ColorWell needs of the ColorPicker that it opens (RFC-0041 section 8).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_SRC_UI_WIDGET_COLOR_PICKER_H
#define LUNIVECT_SRC_UI_WIDGET_COLOR_PICKER_H

#include "widget_common.h"

#define LNV_WCLR_HEX_BYTES_ 10u   /* "#RRGGBBAA" */

/* The colours to choose from. At the beginning of the state of a ColorPicker and of a ColorWell, so that the function for them
 * works with both and none of them brings the other into a program. */
typedef struct LnvWclrSwatch_ {
    LnvColor8 color;
    char name[LNV_WCLR_HEX_BYTES_];
} LnvWclrSwatch_;

typedef struct LnvWclrSwatches_ {
    LnvWclrSwatch_ *all;
    uint32_t count;
    LnvNode picker;          /* ColorWell: the one in its popup, if there is one; ColorPicker: itself */
} LnvWclrSwatches_;

/* What the user sees; the property has it rounded to 8 bits. */
typedef struct LnvWclrHsva_ {
    float h;                 /* 0..360 */
    float s, v, a;           /* 0..1 */
} LnvWclrHsva_;

LnvColor8 lnv_wclr_rgba_(LnvWclrHsva_ c);
/* Grey has no hue and black no saturation either: they are those of `keep`. */
LnvWclrHsva_ lnv_wclr_hsva_(LnvColor8 c, LnvWclrHsva_ keep);

/* Parts of the panel, for the keyboard and as virtual children. */
#define LNV_WCLR_NONE_       0u
#define LNV_WCLR_SATURATION_ 1u   /* these two are one plane */
#define LNV_WCLR_BRIGHTNESS_ 2u
#define LNV_WCLR_HUE_        3u
#define LNV_WCLR_OPACITY_    4u
#define LNV_WCLR_GONE_       5u   /* only as what is dragged: the bar has been taken away, and the user still holds the pointer */
#define LNV_WCLR_SWATCH_     16u  /* the first */

/*
 * A picker in a popup. It has nothing in its properties: `write` puts what the user chooses into those of `host`, `written` is
 * called after that and raises the events, and lnv_wclr_show_hosted_ says what is to be seen. The colours to choose from are
 * those of the host.
 */
void lnv_wclr_set_host_(LnvUi *ui, LnvNode picker, LnvNode host, LnvResult (*write)(LnvUi *ui, LnvNode host, LnvColor8 color),
                        void (*written)(LnvUi *ui, LnvNode host));
/* LNV_ERR_OUT_OF_MEMORY: it shows what it has shown before. */
LnvResult lnv_wclr_show_hosted_(LnvUi *ui, LnvNode picker, LnvColor8 color, bool show_alpha);
/* The popup has closed: no drag goes on. */
void lnv_wclr_leave_hosted_(LnvUi *ui, LnvNode picker);

static inline bool lnv_wclr_same_(LnvColor8 a, LnvColor8 b)
{
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

/* "#RRGGBB", or "#RRGGBBAA". */
void lnv_wclr_hex_(LnvColor8 c, bool alpha, char out[LNV_WCLR_HEX_BYTES_]);
/* A colour with a pattern of squares behind it if it is not opaque. */
void lnv_wclr_draw_color_(LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas, LnvRect r, float radius, LnvColor8 color);

#endif /* LUNIVECT_SRC_UI_WIDGET_COLOR_PICKER_H */
