/*
 * Lunivect UI - Shared internal helpers for Phase 2 built-in widgets (T2-UI-02).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_SRC_UI_WIDGET_COMMON_H
#define LUNIVECT_SRC_UI_WIDGET_COMMON_H

#include "../ui_internal.h"
#include "lunivect/render2d_text.h"

/* Cached text layout state shared by Text, Button, CheckBox, RadioButton, Switch, Tooltip. */
typedef struct LnvUiTextCache_ {
    LnvTextLayout *layout;
    uint32_t text_str_id;
    uint32_t family_str_id;
    uint32_t lang_str_id;
    float font_size;
    int16_t font_weight;
    uint8_t font_style;
    uint8_t direction;
    uint8_t align;
    uint8_t wrap;
    uint8_t overflow;
    uint32_t fonts_version;
    uint32_t max_lines;
    float line_height;
    float max_width;
    float measured_w;
    float measured_h;
    float baseline;
    bool valid;
    bool truncated;
} LnvUiTextCache_;

typedef struct LnvUiTextParams_ {
    const char *text;
    size_t text_len;
    float max_width;
    uint32_t max_lines;
    float line_height;
    uint8_t align;     /* 0=start, 1=center, 2=end, 3=justify */
    uint8_t wrap;      /* 0=none, 1=word, 2=character */
    uint8_t overflow;  /* 0=clip, 1=ellipsis */
    const char *font_family_override; /* optional fallback family (e.g. "monospace") when node has no explicit fontFamily */
} LnvUiTextParams_;

/* Effective theme token queries (with safe fallback when token is absent). */
const LnvTheme *lnv_w_node_theme_(const LnvUi *ui, const LnvUiNode_ *n);
LnvColor8 lnv_w_theme_color_(const LnvUi *ui, const LnvUiNode_ *n, const char *token, LnvColor8 fallback);
LnvCornerRadii lnv_w_theme_radii_(const LnvUi *ui, const LnvUiNode_ *n, const char *token, float fallback);
float lnv_w_theme_float_(const LnvUi *ui, const LnvUiNode_ *n, const char *token, float fallback);
const char *lnv_w_theme_string_(const LnvUi *ui, const LnvUiNode_ *n, const char *token, const char *fallback);

/* Safely convert a floating-point count/index to uint32_t without UB on NaN, Inf, < 0, or overflow. */
uint32_t lnv_w_clamp_u32_d_(double v, uint32_t max_val);

/* Common node geometry & property queries. */
LnvRect lnv_w_content_rect_(const LnvUiNode_ *n, LnvRect bounds);
float lnv_w_snap_px_(float dip, float scale);
LnvRect lnv_w_snap_hrule_(float x, float y, float w, float thick_dip, float scale);
LnvRect lnv_w_snap_vrule_(float x, float y, float thick_dip, float h, float scale);
LnvCornerRadii lnv_w_node_radii_(const LnvUi *ui, const LnvUiNode_ *n);
bool lnv_w_has_local_or_binding_(const LnvUiNode_ *n, LnvPropId prop_id);
LnvColor8 lnv_w_color_darken_(LnvColor8 c, float factor);
LnvColor8 lnv_w_color_with_alpha_(LnvColor8 c, float alpha_scale);
LnvColor8 lnv_w_effective_fg_(const LnvUi *ui, const LnvUiNode_ *n);

/* Focus ring (drawn on LNV_STATE_FOCUS_VISIBLE; crisp 1.5px single ring, 2.5px in High Contrast). */
void lnv_w_draw_focus_ring_(const LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas, LnvRect bounds,
                            LnvCornerRadii radii);

/* Row-level single focus ring (inside row rect; avoids circling entire data containers). */
void lnv_w_draw_row_focus_ring_(const LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas, LnvRect row_rect,
                                LnvCornerRadii radii);

/* Single-child container measure & arrange helpers (Panel, Window, Button, Tooltip). */
LnvMeasureResult lnv_w_measure_single_child_(const LnvWidgetSelf *self, LnvConstraints constraints);
void lnv_w_arrange_single_child_(const LnvWidgetSelf *self, LnvRect content_rect, bool center_if_smaller);

/* Cached LnvTextLayout builder, drawer, and cleanup (0 steady-state allocations). */
void lnv_w_text_cache_fini_(LnvUi *ui, LnvUiTextCache_ *tc);
LnvMeasureResult lnv_w_text_cache_measure_(LnvUi *ui, const LnvUiNode_ *n, LnvUiTextCache_ *tc,
                                           const LnvUiTextParams_ *p);
void lnv_w_text_cache_draw_(const LnvUi *ui, LnvCanvas *canvas, const LnvUiTextCache_ *tc, LnvVec2 origin,
                            LnvRect clip_rect, bool should_clip, LnvColor8 color);

/* Crisp vector icon renderer (DPI-independent, uses inherited foreground). */
void lnv_w_draw_icon_(LnvCanvas *canvas, const char *name, LnvRect box, LnvColor8 color);

/* Strip UI mnemonic markers (`&x` -> `x`, `&&` -> `&`, trailing single `&` dropped).
 * Always null-terminates `dst` when `dst_cap > 0`. Returns written byte length (excl. NUL). */
size_t lnv_w_strip_mnemonic_(const char *src, size_t src_len, char *dst, size_t dst_cap);

/* Shared scrollbar geometry, drawing, and drag helpers (ListView, TreeView, TableView). */
#define LNV_W_SCROLLBAR_THICKNESS 8.0f
#define LNV_W_SCROLLBAR_MIN_THUMB 24.0f

typedef struct LnvWScrollbarDrag_ {
    bool active;
    uint64_t pointer_id;
    float start_pt;
    double start_scroll;
} LnvWScrollbarDrag_;

uint32_t lnv_w_sb_vis_prop_(const LnvUi *ui, const LnvUiNode_ *n);
void lnv_w_sb_rects_(LnvRect content, bool horiz, double scroll_pos, double total_extent,
                     double viewport_extent, LnvRect *out_track, LnvRect *out_thumb);
void lnv_w_sb_draw_(const LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas, LnvRect content,
                    bool horiz, bool visible, bool dragging, double scroll_pos,
                    double total_extent, double viewport_extent);
bool lnv_w_sb_hit_(LnvRect track, LnvVec2 pt);
double lnv_w_sb_drag_scroll_(LnvRect track, LnvRect thumb, bool horiz, float cur_pt,
                             const LnvWScrollbarDrag_ *drag, double max_scroll);

#endif /* LUNIVECT_SRC_UI_WIDGET_COMMON_H */
