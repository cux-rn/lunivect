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
    union {
        LnvTextLayout *layout;
        struct LnvUiTextFit_ *fit; /* while `fitted`: only Text, which draws the layout in there then */
    };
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
    uint8_t decoration;
    uint8_t decoration_style;
    bool valid : 1;
    bool truncated : 1;
    bool out_of_memory : 1;      /* that is why there is no layout */
    bool fitted : 1;
    uint32_t fonts_version;
    uint32_t max_lines;
    float line_height;
    float max_width;
    float measured_w;
    float measured_h;
    float baseline;
    uint32_t text_key;           /* letterSpacing and fontFeatures (lnv_uitext_key_) */
} LnvUiTextCache_;

typedef struct LnvUiTextParams_ {
    const char *text;
    size_t text_len;
    float max_width;
    uint32_t max_lines;
    float line_height;
    uint8_t align;     /* 0=start, 1=center, 2=end, 3=left, 4=right, 5=justify */
    uint8_t wrap;      /* 0=none, 1=word, 2=character */
    uint8_t overflow;  /* LnvTextOverflow */
    uint8_t decoration;       /* LnvTextDecorationLine flags */
    uint8_t decoration_style; /* LnvTextDecorationStyle */
    bool keep_width;   /* align in max_width also if the text neither wraps nor gets an ellipsis */
    uint8_t direction; /* 0: that of the node, 1: left to right, 2: right to left */
    float font_size;   /* 0: that of the node */
    const char *font_family_override; /* optional fallback family (e.g. "monospace") when node has no explicit fontFamily */
} LnvUiTextParams_;

/* The style of text in the inherited font of `n`, letterSpacing and fontFeatures included: size `font_size`, white. Every
 * text layout of a widget starts from this, or the spacing would be missing in one place and not in another. `out` points
 * into `ext` and into strings of the UI, so both have to live until the layout has been made. */
void lnv_w_text_style_(const LnvUi *ui, const LnvUiNode_ *n, float font_size, LnvUiTextExtView_ *ext, LnvTextStyle *out);
/* How wide a character counts where there is no text engine; never negative. */
float lnv_w_headless_advance_(const LnvUi *ui, const LnvUiNode_ *n, float font_size);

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
/* For what moves as long as it is seen. A draw that calls lnv_ui_late_(ui, &t->late) has the widget drawn again in the next
 * frame, at the rate of the display; hidden it is not drawn, and there are no more frames for it. `fini` calls
 * lnv_ui_late_forget_. */
typedef struct LnvUiTicker_ {
    LnvUiLate_ late;
    LnvUi *ui;
    LnvNode node;
} LnvUiTicker_;
void lnv_w_ticker_init_(LnvUiTicker_ *t, const LnvWidgetSelf *self);
/* Fill a part of a widget that is moving: on whole pixels across, as what stands still, and between them along the way. On whole
 * pixels a slow part would stay where it was for some frames and jump in others. */
void lnv_w_fill_moving_(const LnvUi *ui, LnvNode node, LnvCanvas *canvas, LnvRect r, LnvCornerRadii radii, const LnvPaint *paint);
/* True while the user wants less motion: the part of a bar without a known end then stays in the middle, and its opacity
 * `*out_alpha` goes from 1 to 0.35 and back every 2 s. A part that only stood there would look like a bar that is stuck (KI-2252). */
bool lnv_w_progress_calm_(const LnvUi *ui, float *out_alpha);
/* `fg` on a part that is filled because the pointer is over it, or `color.accentText` if one could not read it there: the
 * fill is bright in the high contrast theme. */
LnvColor8 lnv_w_on_fill_(const LnvUi *ui, const LnvUiNode_ *n, LnvColor8 fg, LnvColor8 fill);
LnvColor8 lnv_w_effective_fg_(const LnvUi *ui, const LnvUiNode_ *n);

/* Shared Image fit/tint measure & draw helpers reused by AnimatedImage (widget_media.c). */
LnvMeasureResult lnv_wm_img_measure_dims_(const LnvUi *ui, const LnvUiNode_ *n, LnvConstraints c,
                                          uint32_t iw, uint32_t ih);
void lnv_wm_img_draw_handle_(LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas, LnvRect bounds,
                             LnvRender2DImage src, uint32_t iw, uint32_t ih);

/* Give the Panel `popup` that the control `n` opens the look of a menu in the theme of the control. */
void lnv_w_style_popup_(LnvUi *ui, const LnvUiNode_ *n, LnvNode popup);

/* Compose tab accessible description ("pinned", "modified", or joined with `base_desc`) into `buf`. */
const char *lnv_w_tab_sem_desc_(const LnvUi *ui, LnvStrBuf *buf, const char *base_desc, bool pinned, bool dirty);

/* Focus ring (drawn on LNV_STATE_FOCUS_VISIBLE; crisp 1.5px single ring, 2.5px in High Contrast). */
void lnv_w_draw_focus_ring_(const LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas, LnvRect bounds,
                            LnvCornerRadii radii);
/* 1px inner border (`color.border`, `radius.sm`) + outer focus ring when `*io_focus_ring_mode != 1u`. */
void lnv_w_draw_border_and_focus_(const LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas, LnvRect bounds,
                                  uint8_t *io_focus_ring_mode);

/* Row-level single focus ring (inside row rect; avoids circling entire data containers). */
void lnv_w_draw_row_focus_ring_(const LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas, LnvRect row_rect,
                                LnvCornerRadii radii);

/* Single-child container measure & arrange helpers (Panel, Window, Button, Tooltip). */
LnvMeasureResult lnv_w_measure_single_child_(const LnvWidgetSelf *self, LnvConstraints constraints, bool center_if_smaller);
void lnv_w_arrange_single_child_(const LnvWidgetSelf *self, LnvRect content_rect, bool center_if_smaller);

/* Cached LnvTextLayout builder, drawer, and cleanup (0 steady-state allocations). */
void lnv_w_text_cache_fini_(LnvUi *ui, LnvUiTextCache_ *tc);
LnvMeasureResult lnv_w_text_cache_measure_(LnvUi *ui, const LnvUiNode_ *n, LnvUiTextCache_ *tc,
                                           const LnvUiTextParams_ *p);
/* The text is larger than its room by more than a pixel of the display. Less comes from rounding both edges of the room, and
 * cutting that off would take a piece of the last letter. */
bool lnv_w_text_too_large_(const LnvUi *ui, const LnvUiTextCache_ *tc, LnvRect room);
void lnv_w_text_cache_draw_(LnvUi *ui, LnvCanvas *canvas, const LnvUiTextCache_ *tc, LnvVec2 origin,
                            LnvRect clip_rect, bool should_clip, LnvColor8 color);
void lnv_w_text_cache_draw_dec_(LnvUi *ui, LnvCanvas *canvas, const LnvUiTextCache_ *tc, LnvVec2 origin,
                                LnvRect clip_rect, bool should_clip, LnvColor8 color, LnvColor8 dec_color);
/* The text of a node that was measured with it, in the content box of the node. The box can be smaller than the room that the
 * text was measured with, or larger: lines at the right and in the middle are there in the box (KI-2101). */
void lnv_w_text_cache_draw_in_(LnvUi *ui, LnvCanvas *canvas, const LnvUiTextCache_ *tc, LnvRect box, LnvColor8 color);
void lnv_w_text_cache_draw_in_dec_(LnvUi *ui, LnvCanvas *canvas, const LnvUiTextCache_ *tc, LnvRect box, LnvColor8 color,
                                   LnvColor8 dec_color);
/* How far that moves a line to the right of where the layout has it, in a box of `width`. */
float lnv_w_text_line_shift_(const LnvUiTextCache_ *tc, uint32_t line, float width);
/* The same for rectangles of the layout, which come line after line (lnv_text_layout_selection_rects). */
void lnv_w_text_shift_rects_(const LnvUiTextCache_ *tc, float width, LnvRect *rects, uint32_t count);

/* Text.fitMode (text_fit.c). A Text without it has none of this. */
typedef struct LnvUiTextFit_ {
    LnvUiTextCache_ shown;       /* what is drawn, with the font size that was found */
    uint8_t mode;                /* LNV_PROP_FIT_MODE_*: set by Text when it is measured, like the next two */
    uint8_t overflow;            /* textOverflow */
    bool wanted_fits;            /* the text has got the room that it asked for at its own size */
    bool fits;                   /* false: too large even with the smallest size */
    /* What the layout has been made for, besides the values in `shown`. */
    bool valid;
    bool out_of_memory;
    uint8_t laid_mode;
    uint8_t laid_overflow;
    uint32_t max_lines;
    float base_size;
    float min_size;
    float own_width;             /* > 0: the box is the one that the text asked for, and this is its exact width */
    LnvVec2 box;
} LnvUiTextFit_;

/* Finds the size for `box`, unless it is known already. `wanted` is the text as it was measured. */
void lnv_w_text_fit_arrange_(LnvUi *ui, LnvUiNode_ *n, LnvUiTextFit_ *f, const LnvUiTextCache_ *wanted, float min_size,
                             LnvVec2 box, float scale);
void lnv_w_text_fit_destroy_(LnvUi *ui, LnvUiTextFit_ *f);

/* How a layout lies in a box that is wider than its lines: lnv_w_text_line_shift_ as a callback, `user` is an LnvUiTextIn_. */
typedef struct LnvUiTextIn_ {
    const LnvUiTextCache_ *tc;
    float width;
} LnvUiTextIn_;
float lnv_w_text_line_dx_(const void *user, uint32_t line);

/* For classes derived from Text: what it shows now, whether that was fitted into its box, and its selection. */
bool lnv_wb_text_effect_view_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiTextCache_ **out_tc, bool *out_fitted);
void lnv_wb_text_draw_sel_(LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas, LnvRect room);

/* Lower case, of ASCII only. */
static inline uint32_t lnv_w_fold_cp_(uint32_t cp)
{
    return cp >= 'A' && cp <= 'Z' ? cp + ('a' - 'A') : cp;
}

/* What a control that has a ComboBox inside (FontPicker) does in its place. Nothing here runs a handler of the application
 * that could take the box away; writing a property of the owner can, and that waits until the call has ended. */
typedef struct LnvWcbExtra_ {
    void *user;
    /* The items, instead of those that a box is given. A text stays until lnv_wcb_set_extra_ is called again. */
    uint32_t (*count)(void *user);
    const char *(*text)(void *user, uint32_t index, size_t *out_len);
    /* Instead of the comparison with the start of the text. */
    bool (*matches)(void *user, uint32_t index, const char *typed, size_t len);
    /* Instead of the Text in a row: a node that the owner draws. UINT32_MAX: the row shows nothing now. */
    LnvResult (*row_create)(void *user, LnvUi *ui, LnvNode *out_node);
    void (*row_bind)(void *user, LnvUi *ui, LnvNode node, uint32_t index);
    /* The list is about to open; the items may change now. Not while the user is typing. */
    void (*before_open)(void *user, LnvUi *ui);
    void (*open_changed)(void *user, LnvUi *ui, bool open);
} LnvWcbExtra_;

/* The items of `extra` are others now, and `index` is the chosen one (-1: none); a text that was being typed is gone. Raises no
 * event. `combo` borrows `extra`. LNV_ERR_OUT_OF_MEMORY: the box is as it was, and the caller puts the old items back. */
LnvResult lnv_wcb_set_extra_(LnvUi *ui, LnvNode combo, const LnvWcbExtra_ *extra, int32_t index);

/* Crisp vector icon renderer (DPI-independent, uses inherited foreground). */
void lnv_w_draw_icon_(LnvCanvas *canvas, const char *name, LnvRect box, LnvColor8 color);

/* "#RGB", "#RRGGBB" or "#RRGGBBAA"; the "#" may be missing. */
bool lnv_w_parse_hex_color_(const char *s, size_t len, LnvColor8 *out);

/* Parsed UI mnemonic metadata extracted from '&' markers (KI-331). */
typedef struct LnvUiMnemonicInfo_ {
    uint32_t mnemonic;       /* lowercased Unicode codepoint after first single '&'; 0 if none */
    uint32_t first_cp;       /* lowercased first Unicode codepoint of display text; 0 if empty */
    size_t mnem_byte_start;  /* byte offset of underlined codepoint in stripped display text */
    size_t mnem_byte_len;    /* UTF-8 byte length of underlined codepoint in stripped display text */
    bool has_amp;            /* true if input contained an '&' that is not shown as it is */
} LnvUiMnemonicInfo_;

/* Unicode simple lowercase mapping for keyboard/menu mnemonic matching (ASCII, Latin, Greek, Cyrillic, Armenian, Fullwidth). */
uint32_t lnv_w_cp_lower_(uint32_t cp);

/* True if `key` is a printable Unicode character key suitable for menu mnemonics (excludes controls, Space, DEL, scancodes). */
static inline bool lnv_w_is_mnemonic_key_(LnvKey key)
{
    return (key & LNV_KEY_SCANCODE_MASK) == 0u && key > 0x20u && key != 0x7Fu && key <= 0x10FFFFu;
}

/* Parse & strip UI mnemonic markers (`&x` -> `x`, `&&` -> `&`; an `&` before a space or at the end is an ordinary one).
 * If `dst != NULL && dst_cap > 0`, always NUL-terminates `dst` and returns written byte length (excl. NUL).
 * If `dst == NULL`, only populates `*out_info` and returns full stripped byte length. */
size_t lnv_w_parse_mnemonic_(const char *src, size_t src_len, char *dst, size_t dst_cap, LnvUiMnemonicInfo_ *out_info);

/* Draw the 1px pixel-snapped underline for a parsed mnemonic byte range inside `tc` at `origin`, clipped to `clip_rect`. */
void lnv_w_draw_mnemonic_underline_(const LnvUi *ui, LnvNode node, LnvCanvas *canvas, const LnvUiTextCache_ *tc,
                                    LnvVec2 origin, LnvRect clip_rect, size_t byte_start, size_t byte_len,
                                    LnvColor8 color);

/* Strip UI mnemonic markers (`&x` -> `x`, `&&` -> `&`, trailing single `&` dropped).
 * Always null-terminates `dst` when `dst_cap > 0`. Returns written byte length (excl. NUL). */
size_t lnv_w_strip_mnemonic_(const char *src, size_t src_len, char *dst, size_t dst_cap);

/* The other way round: a text that is shown as it is, for a widget that looks for mnemonics (`R&D` -> `R&&D`). What does
 * not fit is left out at a codepoint boundary. */
size_t lnv_w_escape_mnemonic_(const char *src, size_t src_len, char *dst, size_t dst_cap);

/* What a scrollbar takes of the width or height of the content, unless it is an overlay bar (ui_scrollbar.c). */
#define LNV_W_SCROLLBAR_THICKNESS 8.0f

#endif /* LUNIVECT_SRC_UI_WIDGET_COMMON_H */
