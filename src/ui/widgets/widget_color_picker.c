/*
 * Lunivect UI - ColorPicker: a panel to choose a colour by hue, saturation, brightness, opacity or text (T5-PAR-08, RFC-0041
 * section 8).
 * SPDX-License-Identifier: MIT
 *
 * `is` is what the user sees. The property has the same rounded to 8 bits, so it cannot say which hue a grey was made from:
 * only a colour that is not `is` rounded is converted (lnv_wclr_show_). The text field is a child, everything else is drawn.
 */
#include "widget_color_picker.h"

#include "lunivect/ui_pickers.h"
#include "lunivect/ui_widgets.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define LNV_WCLR_WIDTH_       240.0f
#define LNV_WCLR_PLANE_H_     160.0f
#define LNV_WCLR_PLANE_MIN_H_ 24.0f
#define LNV_WCLR_GAP_         8.0f
#define LNV_WCLR_BAR_H_       14.0f
#define LNV_WCLR_SWATCH_W_    20.0f
#define LNV_WCLR_CELL_W_      24.0f   /* a swatch and the gap behind it */
#define LNV_WCLR_NOW_W_       44.0f
#define LNV_WCLR_SQUARE_W_    5.0f

typedef struct LnvUiColorPickerState_ {
    LnvWclrSwatches_ swatches;   /* first: see widget_color_picker.h */
    LnvWclrHsva_ is;
    bool show_alpha;

    /* The part that has the keyboard: LNV_WCLR_*_, SWATCH for all of them. `plane_part`: which one of the two of the plane was
     * changed last; a screen reader reads that one. */
    uint8_t part;
    uint8_t plane_part;
    uint8_t cursor;              /* the current swatch */
    uint8_t pressed;             /* a swatch + 1 */

    uint8_t dragging;            /* a part, or NONE */
    bool changed_in_drag;
    uint64_t pointer;
    LnvWclrHsva_ before;         /* the drag */

    LnvNode field;
    LnvNode host;                /* of a picker in the popup of a ColorWell */
    LnvResult (*write)(LnvUi *ui, LnvNode host, LnvColor8 color);
    void (*written)(LnvUi *ui, LnvNode host);

    /* 2x2 pixels: white, the hue, and black twice. Stretched they are the plane. */
    LnvRender2DImage plane;
    LnvRender2D *plane_of;
    uint64_t plane_gen;
    LnvColor8 plane_hue;

    char value_text[4][8];       /* for a screen reader, by part */
} LnvUiColorPickerState_;

static LnvUiColorPickerState_ *lnv_wclr_state_(const LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    return n != NULL && n->widget_id == LNV_WIDGET_COLOR_PICKER ? (LnvUiColorPickerState_ *)n->widget_state : NULL;
}

/* ==== Colours ================================================================================ */

static uint8_t lnv_wclr_byte_(float v)
{
    return (uint8_t)(v * 255.0f + 0.5f);
}

static uint8_t lnv_wclr_channel_(LnvWclrHsva_ c, float n)
{
    const float k = fmodf(n + c.h / 60.0f, 6.0f);
    return lnv_wclr_byte_(c.v - c.v * c.s * fmaxf(0.0f, fminf(fminf(k, 4.0f - k), 1.0f)));
}

LnvColor8 lnv_wclr_rgba_(LnvWclrHsva_ c)
{
    return lnv_color8(lnv_wclr_channel_(c, 5.0f), lnv_wclr_channel_(c, 3.0f), lnv_wclr_channel_(c, 1.0f), lnv_wclr_byte_(c.a));
}

LnvWclrHsva_ lnv_wclr_hsva_(LnvColor8 c, LnvWclrHsva_ keep)
{
    const int32_t r = c.r, g = c.g, b = c.b;
    const int32_t most = r > g ? (r > b ? r : b) : (g > b ? g : b);
    const int32_t least = r < g ? (r < b ? r : b) : (g < b ? g : b);
    const float range = (float)(most - least);
    keep.v = (float)most / 255.0f;
    keep.a = (float)c.a / 255.0f;
    if (most == 0) return keep;
    keep.s = range / (float)most;
    if (most == least) return keep;
    if (most == r) keep.h = (float)(g - b) / range + (g < b ? 6.0f : 0.0f);
    else if (most == g) keep.h = (float)(b - r) / range + 2.0f;
    else keep.h = (float)(r - g) / range + 4.0f;
    keep.h *= 60.0f;
    return keep;
}

void lnv_wclr_hex_(LnvColor8 c, bool alpha, char out[LNV_WCLR_HEX_BYTES_])
{
    if (alpha) (void)snprintf(out, LNV_WCLR_HEX_BYTES_, "#%02X%02X%02X%02X", (unsigned)c.r, (unsigned)c.g, (unsigned)c.b, (unsigned)c.a);
    else (void)snprintf(out, LNV_WCLR_HEX_BYTES_, "#%02X%02X%02X", (unsigned)c.r, (unsigned)c.g, (unsigned)c.b);
}

static float lnv_wclr_clamp_(float v, float most)
{
    return v > 0.0f ? fminf(v, most) : 0.0f;   /* not a number: 0 */
}

/* ==== Geometry =============================================================================== */

typedef struct LnvWclrGeom_ {
    LnvRect plane, hue, opacity, swatches, now, field;   /* opacity, swatches: no height if there are none */
    uint32_t columns;
    bool rtl;                    /* the swatches and the last row; the plane and the bars are pictures */
} LnvWclrGeom_;

/* Those of the host are its own: it can be given others while the popup is open. */
static const LnvWclrSwatches_ *lnv_wclr_swatches_(const LnvUi *ui, const LnvUiColorPickerState_ *st)
{
    const LnvUiNode_ *host = st->host.id != 0u ? lnv_ui_get_node_(ui, st->host) : NULL;
    return host != NULL && host->widget_state != NULL ? (const LnvWclrSwatches_ *)host->widget_state : &st->swatches;
}

/* Everything below the plane keeps its height; the plane gets what is left, but not more than its own. */
static LnvWclrGeom_ lnv_wclr_geom_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiColorPickerState_ *st, LnvRect box, float *out_height)
{
    const uint32_t count = lnv_wclr_swatches_(ui, st)->count;
    const float last_h = fmaxf(16.0f, lnv_w_theme_float_(ui, n, "control.height", 28.0f));
    LnvWclrGeom_ g;
    uint32_t rows;
    float below, y;
    g.rtl = n->layout_cache.direction == 2u;
    g.columns = lnv_w_clamp_u32_d_((double)(box.w + LNV_WCLR_CELL_W_ - LNV_WCLR_SWATCH_W_) / (double)LNV_WCLR_CELL_W_, LNV_COLOR_PICKER_MAX_SWATCHES);
    if (g.columns == 0u) g.columns = 1u;
    rows = (count + g.columns - 1u) / g.columns;
    g.swatches = lnv_rect(box.x, 0.0f, box.w, (float)rows * LNV_WCLR_CELL_W_);
    below = LNV_WCLR_GAP_ + LNV_WCLR_BAR_H_ + LNV_WCLR_GAP_ + last_h;
    if (st->show_alpha) below += LNV_WCLR_GAP_ + LNV_WCLR_BAR_H_;
    if (rows > 0u) below += g.swatches.h + LNV_WCLR_GAP_ - (LNV_WCLR_CELL_W_ - LNV_WCLR_SWATCH_W_);
    if (out_height != NULL) *out_height = LNV_WCLR_PLANE_H_ + below;

    g.plane = lnv_rect(box.x, box.y, box.w, fmaxf(LNV_WCLR_PLANE_MIN_H_, fminf(LNV_WCLR_PLANE_H_, box.h - below)));
    y = box.y + g.plane.h + LNV_WCLR_GAP_;
    g.hue = lnv_rect(box.x, y, box.w, LNV_WCLR_BAR_H_);
    y += LNV_WCLR_BAR_H_ + LNV_WCLR_GAP_;
    g.opacity = lnv_rect(box.x, y, box.w, st->show_alpha ? LNV_WCLR_BAR_H_ : 0.0f);
    if (st->show_alpha) y += LNV_WCLR_BAR_H_ + LNV_WCLR_GAP_;
    g.swatches.y = y;
    if (rows > 0u) y += g.swatches.h + LNV_WCLR_GAP_ - (LNV_WCLR_CELL_W_ - LNV_WCLR_SWATCH_W_);
    g.now = lnv_rect(g.rtl ? box.x + box.w - LNV_WCLR_NOW_W_ : box.x, y, fminf(LNV_WCLR_NOW_W_, box.w), last_h);
    g.field = lnv_rect(g.rtl ? box.x : box.x + LNV_WCLR_NOW_W_ + LNV_WCLR_GAP_, y, fmaxf(0.0f, box.w - LNV_WCLR_NOW_W_ - LNV_WCLR_GAP_), last_h);
    return g;
}

static LnvWclrGeom_ lnv_wclr_local_geom_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiColorPickerState_ *st)
{
    return lnv_wclr_geom_(ui, n, st, lnv_w_content_rect_(n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h)), NULL);
}

static LnvRect lnv_wclr_swatch_rect_(const LnvWclrGeom_ *g, uint32_t i)
{
    const float along = (float)(i % g->columns) * LNV_WCLR_CELL_W_;
    return lnv_rect(g->rtl ? g->swatches.x + g->swatches.w - along - LNV_WCLR_SWATCH_W_ : g->swatches.x + along,
                    g->swatches.y + (float)(i / g->columns) * LNV_WCLR_CELL_W_, LNV_WCLR_SWATCH_W_, LNV_WCLR_SWATCH_W_);
}

static LnvRect lnv_wclr_part_rect_(const LnvWclrGeom_ *g, uint32_t part, uint32_t swatch)
{
    switch (part) {
    case LNV_WCLR_HUE_: return g->hue;
    case LNV_WCLR_OPACITY_: return g->opacity;
    case LNV_WCLR_SWATCH_: return lnv_wclr_swatch_rect_(g, swatch);
    default: return g->plane;
    }
}

/* A part, or LNV_WCLR_SWATCH_ + the number of one. The bars can also be hit half-way to what is above and below. */
static uint32_t lnv_wclr_hit_(const LnvUi *ui, const LnvUiColorPickerState_ *st, const LnvWclrGeom_ *g, LnvVec2 at)
{
    const float half = LNV_WCLR_GAP_ * 0.5f;
    const uint32_t count = lnv_wclr_swatches_(ui, st)->count;
    uint32_t i;
    if (at.x < g->plane.x || at.x >= g->plane.x + g->plane.w || at.y < g->plane.y) return LNV_WCLR_NONE_;
    if (at.y < g->plane.y + g->plane.h) return st->plane_part;
    if (at.y < g->hue.y - half) return LNV_WCLR_NONE_;
    if (at.y < g->hue.y + g->hue.h + half) return LNV_WCLR_HUE_;
    if (g->opacity.h > 0.0f && at.y < g->opacity.y + g->opacity.h + half) return LNV_WCLR_OPACITY_;
    for (i = 0u; i < count; ++i) {
        if (lnv_rect_contains(lnv_wclr_swatch_rect_(g, i), at)) return LNV_WCLR_SWATCH_ + i;
    }
    return LNV_WCLR_NONE_;
}

/* The handle of a bar stays inside of it. */
static float lnv_wclr_bar_x_(LnvRect bar, float share)
{
    return bar.x + LNV_WCLR_BAR_H_ * 0.5f + share * fmaxf(0.0f, bar.w - LNV_WCLR_BAR_H_);
}

static float lnv_wclr_bar_share_(LnvRect bar, float x)
{
    return lnv_wclr_clamp_((x - bar.x - LNV_WCLR_BAR_H_ * 0.5f) / fmaxf(1.0f, bar.w - LNV_WCLR_BAR_H_), 1.0f);
}

/* ==== The plane ============================================================================== */

static uint64_t lnv_wclr_gpu_gen_(const LnvUi *ui)
{
    LnvGpuDevice *dev = ui->render2d != NULL ? lnv_r2d_device_(ui->render2d) : NULL;
    return dev != NULL ? lnv_gpu_device_generation(dev) : 0u;
}

static LnvColor8 lnv_wclr_pure_hue_(const LnvUiColorPickerState_ *st)
{
    LnvWclrHsva_ c = st->is;
    c.s = c.v = c.a = 1.0f;
    return lnv_wclr_rgba_(c);
}

/* Give the picture the hue. It is uploaded when the next frame begins, so this is done as soon as the hue changes. True: it had
 * to be changed, and there was memory for it. */
static bool lnv_wclr_update_plane_(LnvUi *ui, LnvUiColorPickerState_ *st)
{
    const LnvColor8 hue = lnv_wclr_pure_hue_(st);
    const uint64_t gen = lnv_wclr_gpu_gen_(ui);
    const uint8_t px[16] = {255u, 255u, 255u, 255u, hue.r, hue.g, hue.b, 255u, 0u, 0u, 0u, 255u, 0u, 0u, 0u, 255u};
    if (ui->render2d == NULL) return false;
    if (st->plane.id != 0u && st->plane_of == ui->render2d && st->plane_gen == gen) {
        if (lnv_wclr_same_(st->plane_hue, hue) ||
            lnv_render2d_image_update(ui->render2d, st->plane, 0u, 0u, 2u, 2u, px, 0u) != LNV_OK) {
            return false;
        }
    } else {
        LnvRender2DImageDesc d = lnv_render2d_image_desc_default();
        d.width = d.height = 2u;
        d.pixels = px;
        if (st->plane.id != 0u) lnv_render2d_image_destroy(st->plane_of, st->plane);
        st->plane.id = 0u;
        if (lnv_render2d_image_create(ui->render2d, &d, &st->plane) != LNV_OK) {
            st->plane.id = 0u;
            return false;
        }
        st->plane_of = ui->render2d;
        st->plane_gen = gen;
    }
    st->plane_hue = hue;
    return true;
}

/* ==== Changing the colour ==================================================================== */

/* What a slider shows: 0..360 or 0..100. */
static float lnv_wclr_value_(LnvWclrHsva_ c, uint32_t part)
{
    const float v = part == LNV_WCLR_HUE_ ? c.h : 100.0f * (part == LNV_WCLR_SATURATION_ ? c.s : part == LNV_WCLR_BRIGHTNESS_ ? c.v : c.a);
    return roundf(v);
}

static LnvWclrHsva_ lnv_wclr_with_(LnvWclrHsva_ c, uint32_t part, float value)
{
    switch (part) {
    case LNV_WCLR_SATURATION_: c.s = lnv_wclr_clamp_(value / 100.0f, 1.0f); break;
    case LNV_WCLR_BRIGHTNESS_: c.v = lnv_wclr_clamp_(value / 100.0f, 1.0f); break;
    case LNV_WCLR_HUE_: c.h = lnv_wclr_clamp_(value, 360.0f); break;
    case LNV_WCLR_OPACITY_: c.a = lnv_wclr_clamp_(value / 100.0f, 1.0f); break;
    default: break;
    }
    return c;
}

/* `st->is` was `old`. */
static void lnv_wclr_changed_(LnvUi *ui, LnvNode node, LnvUiColorPickerState_ *st, LnvWclrHsva_ old)
{
    uint32_t part;
    (void)lnv_wclr_update_plane_(ui, st);
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    for (part = LNV_WCLR_SATURATION_; part <= LNV_WCLR_OPACITY_; ++part) {
        if (part == LNV_WCLR_OPACITY_ && !st->show_alpha) continue;
        if (lnv_wclr_value_(st->is, part) != lnv_wclr_value_(old, part)) lnv_uisem_notify_value_(ui, lnv_semantic_id_virtual(node, part));
    }
}

static const char *lnv_wclr_field_text_(const LnvUi *ui, const LnvUiColorPickerState_ *st, size_t *out_len)
{
    LnvValue v;
    *out_len = 0u;
    if (lnv_node_get(ui, st->field, LNV_PROP_TEXT, &v) != LNV_OK || v.type != LNV_VALUE_STRING || v.u.str.ptr == NULL) return "";
    *out_len = v.u.str.len;
    return v.u.str.ptr;
}

static LnvResult lnv_wclr_set_field_(LnvUi *ui, const LnvUiColorPickerState_ *st, LnvColor8 color)
{
    char hex[LNV_WCLR_HEX_BYTES_];
    size_t len;
    const char *has = lnv_wclr_field_text_(ui, st, &len);
    lnv_wclr_hex_(color, st->show_alpha, hex);
    return len == strlen(hex) && memcmp(has, hex, len) == 0 ? LNV_OK : lnv_node_set_string(ui, st->field, LNV_PROP_TEXT, hex);
}

/* The user has typed something that does not count yet. */
static bool lnv_wclr_is_typing_(const LnvUi *ui, const LnvUiColorPickerState_ *st)
{
    char hex[LNV_WCLR_HEX_BYTES_];
    size_t len;
    const char *has = lnv_wclr_field_text_(ui, st, &len);
    lnv_wclr_hex_(lnv_wclr_rgba_(st->is), st->show_alpha, hex);
    return len != strlen(hex) || memcmp(has, hex, len) != 0;
}

/* Show the colour of the program. LNV_ERR_OUT_OF_MEMORY: nothing has changed. */
static LnvResult lnv_wclr_show_(LnvUi *ui, LnvNode node, LnvUiColorPickerState_ *st, LnvColor8 color)
{
    const LnvWclrHsva_ old = st->is;
    LnvColor8 is = lnv_wclr_rgba_(old);
    const LnvResult r = lnv_wclr_set_field_(ui, st, color);
    if (r != LNV_OK) return r;
    is.a = color.a;
    if (lnv_wclr_same_(is, color)) st->is.a = (float)color.a / 255.0f;
    else st->is = lnv_wclr_hsva_(color, old);
    lnv_wclr_changed_(ui, node, st, old);
    return LNV_OK;
}

/* The user wants `to`. True: that is another colour, it has been written, and onChange has been raised. Get the state again
 * after this. */
static bool lnv_wclr_apply_(LnvUi *ui, LnvNode node, LnvUiColorPickerState_ *st, LnvWclrHsva_ to)
{
    const LnvWclrHsva_ old = st->is;
    const LnvColor8 was = lnv_wclr_rgba_(old), color = lnv_wclr_rgba_(to);
    const LnvNode host = st->host;
    void (*const written)(LnvUi *ui, LnvNode host) = st->written;   /* the popup can be taken apart during the write */
    char hex[LNV_WCLR_HEX_BYTES_];
    uint32_t text = 0u;
    LnvResult r;
    if (lnv_wclr_same_(was, color)) {
        st->is = to;   /* a hue that a grey does not show */
        lnv_wclr_changed_(ui, node, st, old);
        return false;
    }
    /* Everything that needs memory comes first. The text from before is held, so that it can come back without any. */
    lnv_wclr_hex_(was, st->show_alpha, hex);
    r = lnv_uival_intern_(&ui->strings, hex, strlen(hex), &text);
    if (r == LNV_OK) r = lnv_wclr_set_field_(ui, st, color);
    if (r == LNV_OK) {
        st->is = to;
        r = host.id != 0u ? st->write(ui, host, color) : lnv_node_set_color(ui, node, LNV_PROP_COLOR, color);
        st = lnv_wclr_state_(ui, node);
        if (st != NULL && r != LNV_OK) {
            st->is = old;
            (void)lnv_wclr_set_field_(ui, st, was);
        }
    }
    lnv_uival_str_release_(&ui->strings, text);
    if (st == NULL) return false;
    if (r != LNV_OK) {
        (void)lnv_ui_fail_(ui, r, "ColorPicker: the color could not be written");
        return false;
    }
    lnv_wclr_changed_(ui, node, st, old);
    if (host.id != 0u) written(ui, host);
    else (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_CHANGE, LNV_ROUTING_BUBBLE, NULL);
    return true;
}

/* A ColorWell commits when its popup closes. */
static void lnv_wclr_commit_(LnvUi *ui, LnvNode node)
{
    const LnvUiColorPickerState_ *st = lnv_wclr_state_(ui, node);
    if (st != NULL && st->host.id == 0u) (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_VALUE_COMMITTED, LNV_ROUTING_BUBBLE, NULL);
}

static void lnv_wclr_choose_(LnvUi *ui, LnvNode node, LnvUiColorPickerState_ *st, LnvColor8 color)
{
    LnvWclrHsva_ to = lnv_wclr_hsva_(color, st->is);
    if (!st->show_alpha) to.a = st->is.a;
    if (lnv_wclr_apply_(ui, node, st, to)) lnv_wclr_commit_(ui, node);
}

static void lnv_wclr_choose_swatch_(LnvUi *ui, LnvNode node, LnvUiColorPickerState_ *st, uint32_t i)
{
    const LnvWclrSwatches_ *sw = lnv_wclr_swatches_(ui, st);
    if (i < sw->count) lnv_wclr_choose_(ui, node, st, sw->all[i].color);
}

/* What has been typed counts if it is a colour; the field then shows the one that there is. */
static void lnv_wclr_take_text_(LnvUi *ui, LnvNode node, LnvUiColorPickerState_ *st)
{
    size_t len;
    const char *text = lnv_wclr_field_text_(ui, st, &len);
    const bool with_alpha = len >= 8u && len - (text[0] == '#' ? 1u : 0u) == 8u;
    LnvColor8 color;
    if (!lnv_wclr_is_typing_(ui, st)) return;
    if (lnv_w_parse_hex_color_(text, len, &color) && (st->show_alpha || !with_alpha)) {
        lnv_wclr_choose_(ui, node, st, color);
        st = lnv_wclr_state_(ui, node);
        if (st == NULL) return;
    }
    (void)lnv_wclr_set_field_(ui, st, lnv_wclr_rgba_(st->is));
}

/* ==== The keyboard and the pointer =========================================================== */

static void lnv_wclr_go_to_(LnvUi *ui, LnvNode node, LnvUiColorPickerState_ *st, uint32_t part)
{
    if (part == LNV_WCLR_SATURATION_ || part == LNV_WCLR_BRIGHTNESS_) st->plane_part = (uint8_t)part;
    st->part = (uint8_t)part;
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    if (ui->focused_node.id == node.id) lnv_uisem_notify_focus_(ui);
}

/* The part behind this one, or before it; LNV_WCLR_NONE_ behind the last and before the first. */
static uint32_t lnv_wclr_neighbour_(const LnvUi *ui, const LnvUiColorPickerState_ *st, uint32_t from, bool back)
{
    uint32_t parts[4], count = 0u, i;
    parts[count++] = st->plane_part;
    parts[count++] = LNV_WCLR_HUE_;
    if (st->show_alpha) parts[count++] = LNV_WCLR_OPACITY_;
    if (lnv_wclr_swatches_(ui, st)->count > 0u) parts[count++] = LNV_WCLR_SWATCH_;
    if (from == LNV_WCLR_NONE_) return parts[count - 1u];   /* back from the text field */
    for (i = 0u; i < count && parts[i] != from; ++i) {}
    if (back) return i == 0u || i == count ? LNV_WCLR_NONE_ : parts[i - 1u];
    return i + 1u < count ? parts[i + 1u] : LNV_WCLR_NONE_;
}

static bool lnv_wclr_tab_(LnvUi *ui, LnvNode node, LnvUiColorPickerState_ *st, bool back)
{
    const uint32_t next = lnv_wclr_neighbour_(ui, st, st->part, back);
    if (next == LNV_WCLR_NONE_) return !back && lnv_node_focus(ui, st->field, LNV_FOCUS_TAB) == LNV_OK;
    lnv_wclr_go_to_(ui, node, st, next);
    return true;
}

/* False: the swatches have no use for this key. */
static bool lnv_wclr_swatch_key_(LnvUi *ui, LnvNode node, LnvUiColorPickerState_ *st, LnvKey key)
{
    const LnvWclrGeom_ g = lnv_wclr_local_geom_(ui, lnv_ui_get_node_(ui, node), st);
    const int32_t count = (int32_t)lnv_wclr_swatches_(ui, st)->count, ahead = g.rtl ? -1 : 1;
    int32_t to = st->cursor;
    switch (key) {
    case LNV_KEY_LEFT: to -= ahead; break;
    case LNV_KEY_RIGHT: to += ahead; break;
    case LNV_KEY_UP: to -= (int32_t)g.columns; break;
    case LNV_KEY_DOWN: to += (int32_t)g.columns; break;
    case LNV_KEY_HOME: to = 0; break;
    case LNV_KEY_END: to = count - 1; break;
    case LNV_KEY_RETURN:
    case LNV_KEY_SPACE: lnv_wclr_choose_swatch_(ui, node, st, st->cursor); return true;
    default: return false;
    }
    if (to >= 0 && to < count && to != st->cursor) {
        st->cursor = (uint8_t)to;
        lnv_wclr_go_to_(ui, node, st, LNV_WCLR_SWATCH_);
    }
    return true;
}

static void lnv_wclr_end_drag_(LnvUi *ui, LnvUiColorPickerState_ *st, bool release_capture)
{
    if (st->dragging == LNV_WCLR_NONE_) return;
    st->dragging = LNV_WCLR_NONE_;
    /* Only drop the pointer track on UP/CANCEL/Escape; during second-finger takeover the first
     * finger is still active and needed for two-finger gestures (pinch/rotate) (KI-1201). */
    if (release_capture) lnv_ui_release_pointer(ui, st->pointer);
}

/* The user lets go. */
static void lnv_wclr_release_(LnvUi *ui, LnvNode node, LnvUiColorPickerState_ *st, bool release_capture)
{
    const bool changed = st->changed_in_drag;
    st->changed_in_drag = false;
    lnv_wclr_end_drag_(ui, st, release_capture);
    if (changed) lnv_wclr_commit_(ui, node);
}

static bool lnv_wclr_key_(LnvUi *ui, LnvNode node, LnvUiColorPickerState_ *st, LnvKey key, LnvKeyMods mods)
{
    uint32_t part = st->part;
    float by, to;
    mods &= LNV_MOD_CTRL | LNV_MOD_ALT | LNV_MOD_SUPER | LNV_MOD_SHIFT;
    if (key == LNV_KEY_ESCAPE && mods == 0u && st->dragging != LNV_WCLR_NONE_) {
        lnv_wclr_end_drag_(ui, st, true);
        (void)lnv_wclr_apply_(ui, node, st, st->before);
        return true;
    }
    if ((mods & ~(LnvKeyMods)LNV_MOD_SHIFT) != 0u) return false;
    if (key == LNV_KEY_TAB) {
        if (!lnv_wclr_tab_(ui, node, st, mods != 0u)) return false;
        if (ui->focused_node.id == node.id) (void)lnv_node_focus(ui, node, LNV_FOCUS_TAB);
        return true;
    }
    if (part == LNV_WCLR_SWATCH_) {
        if (mods != 0u || !lnv_wclr_swatch_key_(ui, node, st, key)) return false;
        if (ui->focused_node.id == node.id) (void)lnv_node_focus(ui, node, LNV_FOCUS_ARROW);
        return true;
    }
    by = mods != 0u ? 10.0f : 1.0f;
    switch (key) {
    case LNV_KEY_LEFT: by = -by; break;
    case LNV_KEY_RIGHT: break;
    case LNV_KEY_DOWN: by = -by; break;
    case LNV_KEY_UP: break;
    case LNV_KEY_PAGEDOWN: by = -10.0f; break;
    case LNV_KEY_PAGEUP: by = 10.0f; break;
    case LNV_KEY_HOME: by = -INFINITY; break;
    case LNV_KEY_END: by = INFINITY; break;
    default: return false;
    }
    if (part == LNV_WCLR_SATURATION_ || part == LNV_WCLR_BRIGHTNESS_) {
        part = key == LNV_KEY_DOWN || key == LNV_KEY_UP || key == LNV_KEY_PAGEDOWN || key == LNV_KEY_PAGEUP ? LNV_WCLR_BRIGHTNESS_ : LNV_WCLR_SATURATION_;
    }
    if (part != st->part) lnv_wclr_go_to_(ui, node, st, part);
    (void)lnv_node_focus(ui, node, LNV_FOCUS_ARROW);
    to = lnv_wclr_value_(st->is, part) + by;
    if (lnv_wclr_apply_(ui, node, st, lnv_wclr_with_(st->is, part, to))) lnv_wclr_commit_(ui, node);
    return true;
}

static void lnv_wclr_drag_to_(LnvUi *ui, LnvNode node, const LnvUiNode_ *n, LnvUiColorPickerState_ *st, LnvVec2 at)
{
    const LnvWclrGeom_ g = lnv_wclr_local_geom_(ui, n, st);
    LnvWclrHsva_ to = st->is;
    if (st->dragging == LNV_WCLR_GONE_) return;
    if (st->dragging == LNV_WCLR_HUE_) {
        to.h = 360.0f * lnv_wclr_bar_share_(g.hue, at.x);
    } else if (st->dragging == LNV_WCLR_OPACITY_) {
        to.a = lnv_wclr_bar_share_(g.opacity, at.x);
    } else {
        uint32_t part;
        to.s = lnv_wclr_clamp_((at.x - g.plane.x) / fmaxf(1.0f, g.plane.w), 1.0f);
        to.v = 1.0f - lnv_wclr_clamp_((at.y - g.plane.y) / fmaxf(1.0f, g.plane.h), 1.0f);
        part = fabsf(to.v - st->is.v) > fabsf(to.s - st->is.s) ? LNV_WCLR_BRIGHTNESS_ : LNV_WCLR_SATURATION_;
        if (part != st->part && (to.v != st->is.v || to.s != st->is.s)) lnv_wclr_go_to_(ui, node, st, part);
    }
    if (!lnv_wclr_apply_(ui, node, st, to)) return;
    st = lnv_wclr_state_(ui, node);
    if (st != NULL) st->changed_in_drag = true;
}

static bool lnv_wclr_pointer_down_(LnvUi *ui, LnvNode node, LnvVec2 at, uint64_t pointer)
{
    const LnvUiNode_ *n;
    LnvUiColorPickerState_ *st;
    LnvWclrGeom_ g;
    uint32_t hit;
    (void)lnv_node_focus(ui, node, LNV_FOCUS_POINTER);   /* a text that is still being typed counts now */
    n = lnv_ui_get_node_(ui, node);
    st = lnv_wclr_state_(ui, node);
    if (st == NULL || (n->states & LNV_STATE_DISABLED) != 0u) return true;
    g = lnv_wclr_local_geom_(ui, n, st);
    hit = lnv_wclr_hit_(ui, st, &g, at);
    st->pressed = 0u;
    if (hit == LNV_WCLR_NONE_) return false;
    if (hit >= LNV_WCLR_SWATCH_) {
        st->cursor = (uint8_t)(hit - LNV_WCLR_SWATCH_);
        st->pressed = (uint8_t)(st->cursor + 1u);
        lnv_wclr_go_to_(ui, node, st, LNV_WCLR_SWATCH_);
        return true;
    }
    if (st->dragging != LNV_WCLR_NONE_) {   /* another finger takes over */
        lnv_wclr_release_(ui, node, st, false);
        n = lnv_ui_get_node_(ui, node);
        st = lnv_wclr_state_(ui, node);
        if (st == NULL || (n->states & LNV_STATE_DISABLED) != 0u) return true;
        g = lnv_wclr_local_geom_(ui, n, st);   /* the program has heard of it, and that part can be gone now */
        hit = lnv_wclr_hit_(ui, st, &g, at);
        if (hit == LNV_WCLR_NONE_ || hit >= LNV_WCLR_SWATCH_) return true;
    }
    lnv_wclr_go_to_(ui, node, st, hit);
    (void)lnv_node_capture_pointer(ui, node, pointer);
    st->dragging = (uint8_t)hit;
    st->changed_in_drag = false;
    st->pointer = pointer;
    st->before = st->is;
    lnv_wclr_drag_to_(ui, node, n, st, at);
    return true;
}

/* The text field, which has seen the event before. */
static bool lnv_wclr_field_event_(LnvUi *ui, LnvNode node, LnvUiColorPickerState_ *st, const LnvUiEvent *event)
{
    LnvKeyMods mods;
    switch (event->type) {
    case LNV_UI_EVENT_CHANGE:
    case LNV_UI_EVENT_VALUE_CHANGED: return true;   /* not for the application */
    case LNV_UI_EVENT_SUBMIT:
        if (st->host.id != 0u && !lnv_wclr_is_typing_(ui, st)) return false;   /* the ColorWell closes its popup */
        lnv_wclr_take_text_(ui, node, st);
        return true;
    case LNV_UI_EVENT_KEY_DOWN:
        if (event->input == NULL) return false;
        mods = event->input->u.key.mods & (LNV_MOD_CTRL | LNV_MOD_ALT | LNV_MOD_SUPER | LNV_MOD_SHIFT);
        if (event->input->u.key.key == LNV_KEY_ESCAPE && mods == 0u && lnv_wclr_is_typing_(ui, st)) {
            (void)lnv_wclr_set_field_(ui, st, lnv_wclr_rgba_(st->is));
            return true;
        }
        if (event->input->u.key.key != LNV_KEY_TAB || mods != LNV_MOD_SHIFT) return false;
        lnv_wclr_go_to_(ui, node, st, lnv_wclr_neighbour_(ui, st, LNV_WCLR_NONE_, true));
        return lnv_node_focus(ui, node, LNV_FOCUS_TAB) == LNV_OK;
    default: return false;
    }
}

static bool lnv_wclr_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LnvUiColorPickerState_ *st = (LnvUiColorPickerState_ *)self->state;
    LnvUi *ui = self->ui;
    const LnvNode node = self->node;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    if (st == NULL || n == NULL || event == NULL) return false;
    if (event->target.id == st->field.id) return lnv_wclr_field_event_(ui, node, st, event);
    /* If it is disabled in a drag, the UI cancels that; what it has changed stays, and is one step to undo. */
    if ((n->states & LNV_STATE_DISABLED) != 0u && event->type != LNV_UI_EVENT_POINTER_UP && event->type != LNV_UI_EVENT_POINTER_CANCEL) return false;
    switch (event->type) {
    case LNV_UI_EVENT_FOCUS_LOST:   /* the next time Tab begins with the plane */
        lnv_wclr_go_to_(ui, node, st, st->plane_part);
        return false;
    case LNV_UI_EVENT_KEY_DOWN:
        return event->input != NULL && lnv_wclr_key_(ui, node, st, event->input->u.key.key, event->input->u.key.mods);
    case LNV_UI_EVENT_POINTER_DOWN:
        if (event->input == NULL || event->input->u.pointer.button != LNV_BUTTON_LEFT) return false;
        return lnv_wclr_pointer_down_(ui, node, event->position, event->input->u.pointer.pointer_id);
    case LNV_UI_EVENT_POINTER_MOVE:
    case LNV_UI_EVENT_POINTER_UP:
    case LNV_UI_EVENT_POINTER_CANCEL:
        if (st->dragging == LNV_WCLR_NONE_ || (event->input != NULL && event->input->u.pointer.pointer_id != st->pointer)) return false;
        if (event->type == LNV_UI_EVENT_POINTER_MOVE) {
            lnv_wclr_drag_to_(ui, node, n, st, event->position);
        } else {
            lnv_wclr_release_(ui, node, st, true);
        }
        return true;
    case LNV_UI_EVENT_CLICK: {
        const LnvWclrGeom_ g = lnv_wclr_local_geom_(ui, n, st);
        const uint32_t pressed = st->pressed;
        st->pressed = 0u;
        if (pressed == 0u || lnv_wclr_hit_(ui, st, &g, event->position) != LNV_WCLR_SWATCH_ + pressed - 1u) return false;
        lnv_wclr_choose_swatch_(ui, node, st, pressed - 1u);
        return true;
    }
    default: return false;
    }
}

/* Its parent may have been destroyed, or have another focus by now. While it is being destroyed itself nobody has left it, and
 * what has been typed is gone with it. */
static void lnv_wclr_on_field_left_(LnvUi *ui, LnvUiEvent *event, void *user)
{
    const LnvUiNode_ *field = lnv_ui_get_node_(ui, event->current);
    LnvUiColorPickerState_ *st = field != NULL && (field->flags & LNV_UI_NODE_FLAG_TEARDOWN) == 0u ? lnv_wclr_state_(ui, field->parent) : NULL;
    LNV_UNUSED(user);
    if (st != NULL) lnv_wclr_take_text_(ui, field->parent, st);
}

static bool lnv_wclr_wants_escape_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiColorPickerState_ *st = (const LnvUiColorPickerState_ *)n->widget_state;
    return st != NULL && (st->dragging != LNV_WCLR_NONE_ || lnv_uitf_is_composing_(ui, st->field) || lnv_wclr_is_typing_(ui, st));
}

/* ==== Layout and drawing ===================================================================== */

static LnvResult lnv_wclr_init_(const LnvWidgetSelf *self)
{
    LnvUiColorPickerState_ *st = (LnvUiColorPickerState_ *)self->state;
    LnvUi *ui = self->ui;
    LnvResult r;
    if (st == NULL) return LNV_ERR_STALE_HANDLE;
    memset(st, 0, sizeof(*st));
    st->is.a = 1.0f;
    st->part = st->plane_part = LNV_WCLR_SATURATION_;
    st->swatches.picker = self->node;
    r = lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &st->field);
    if (r != LNV_OK) return r;
    r = lnv_wclr_set_field_(ui, st, lnv_wclr_rgba_(st->is));
    if (r == LNV_OK) r = lnv_node_set_enum(ui, st->field, LNV_PROP_DIRECTION, LNV_TEXT_DIRECTION_LTR);   /* "#" stays in front */
    if (r == LNV_OK) r = lnv_node_on(ui, st->field, LNV_UI_EVENT_FOCUS_LOST, 0u, lnv_wclr_on_field_left_, NULL, NULL);
    if (r == LNV_OK) r = lnv_uitree_attach_internal_(ui, self->node, st->field);
    if (r != LNV_OK) lnv_node_destroy(ui, st->field);
    return r;
}

static void lnv_wclr_fini_(const LnvWidgetSelf *self)
{
    LnvUiColorPickerState_ *st = (LnvUiColorPickerState_ *)self->state;
    if (st == NULL) return;
    if (st->plane.id != 0u) lnv_render2d_image_destroy(st->plane_of, st->plane);
    lnv_free(self->ui->alloc, st->swatches.all, st->swatches.count * sizeof(LnvWclrSwatch_), LNV_ALIGNOF(LnvWclrSwatch_));
}

static LnvMeasureResult lnv_wclr_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvUiColorPickerState_ *st = (LnvUiColorPickerState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvMeasureResult m;
    m.size = lnv_vec2(LNV_WCLR_WIDTH_, LNV_WCLR_PLANE_H_);
    m.baseline = NAN;
    if (st != NULL && n != NULL) {
        LnvConstraints cc;
        LnvWclrGeom_ g;
        m.size.x = fmaxf(c.min_width, fminf(LNV_WCLR_WIDTH_, c.max_width));
        g = lnv_wclr_geom_(self->ui, n, st, lnv_rect(0.0f, 0.0f, m.size.x, 0.0f), &m.size.y);
        cc.min_width = cc.min_height = 0.0f;
        cc.max_width = g.field.w;
        cc.max_height = g.field.h;
        (void)lnv_widget_measure_child(self, st->field, cc);
        (void)lnv_wclr_update_plane_(self->ui, st);   /* the first time */
    }
    m.size.x = fmaxf(c.min_width, fminf(m.size.x, c.max_width));
    m.size.y = fmaxf(c.min_height, fminf(m.size.y, c.max_height));
    return m;
}

static void lnv_wclr_arrange_(const LnvWidgetSelf *self, LnvRect content_rect)
{
    const LnvUiColorPickerState_ *st = (const LnvUiColorPickerState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (st == NULL || n == NULL) return;
    lnv_widget_arrange_child(self, st->field, lnv_wclr_geom_(self->ui, n, st, content_rect, NULL).field);
}

static void lnv_wclr_stroke_(const LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas, LnvRect r, float radius)
{
    LnvPaint paint = lnv_paint_solid(lnv_w_theme_color_(ui, n, "color.border", lnv_color8(0xD8u, 0xDEu, 0xE8u, 0xFFu)));
    LnvStroke stroke;
    memset(&stroke, 0, sizeof(stroke));
    stroke.width = 1.0f;
    stroke.align = LNV_STROKE_INSIDE;
    lnv_canvas_stroke_rounded_rect(canvas, r, lnv_corner_radii(radius), &stroke, &paint);
}

static void lnv_wclr_draw_squares_(LnvUi *ui, LnvCanvas *canvas, LnvRect r, float radius)
{
    LnvPaint paint = lnv_paint_solid(lnv_color8(255u, 255u, 255u, 255u));
    const uint32_t columns = lnv_w_clamp_u32_d_(ceil((double)(r.w / LNV_WCLR_SQUARE_W_)), 1000u);
    const uint32_t rows = lnv_w_clamp_u32_d_(ceil((double)(r.h / LNV_WCLR_SQUARE_W_)), 1000u);
    uint32_t x, y;
    lnv_uidraw_push_clip_(ui, canvas, r, lnv_corner_radii(radius));
    lnv_canvas_fill_rect(canvas, r, &paint);
    paint = lnv_paint_solid(lnv_color8(0xC4u, 0xC4u, 0xC4u, 255u));
    for (y = 0u; y < rows; ++y) {
        for (x = y % 2u; x < columns; x += 2u) {
            lnv_canvas_fill_rect(canvas, lnv_rect(r.x + (float)x * LNV_WCLR_SQUARE_W_, r.y + (float)y * LNV_WCLR_SQUARE_W_, LNV_WCLR_SQUARE_W_, LNV_WCLR_SQUARE_W_), &paint);
        }
    }
    lnv_canvas_pop(canvas);
}

void lnv_wclr_draw_color_(LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas, LnvRect r, float radius, LnvColor8 color)
{
    const LnvPaint paint = lnv_paint_solid(color);
    if (r.w <= 0.0f || r.h <= 0.0f) return;
    if (color.a < 255u) lnv_wclr_draw_squares_(ui, canvas, r, radius);
    lnv_canvas_fill_rounded_rect(canvas, r, lnv_corner_radii(radius), &paint);
    lnv_wclr_stroke_(ui, n, canvas, r, radius);
}

/* A ring that is to be seen on every colour. */
static void lnv_wclr_draw_handle_(LnvCanvas *canvas, float x, float y, LnvColor8 color)
{
    static const struct { float radius; uint8_t grey, alpha; } discs[] = {{7.0f, 0u, 0x73u}, {6.0f, 255u, 255u}};
    LnvPaint paint;
    size_t i;
    for (i = 0u; i < sizeof(discs) / sizeof(discs[0]); ++i) {
        const float d = discs[i].radius;
        paint = lnv_paint_solid(lnv_color8(discs[i].grey, discs[i].grey, discs[i].grey, discs[i].alpha));
        lnv_canvas_fill_ellipse(canvas, lnv_rect(x - d, y - d, 2.0f * d, 2.0f * d), &paint);
    }
    color.a = 255u;
    paint = lnv_paint_solid(color);
    lnv_canvas_fill_ellipse(canvas, lnv_rect(x - 4.0f, y - 4.0f, 8.0f, 8.0f), &paint);
}

static void lnv_wclr_draw_bar_(LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas, LnvRect r, const LnvGradientStop *stops, uint32_t count, float share, LnvColor8 color)
{
    const float radius = r.h * 0.5f;
    LnvPaint paint = lnv_paint_solid(color);
    if (stops[0].color.a < 255u) lnv_wclr_draw_squares_(ui, canvas, r, radius);
    paint.kind = LNV_PAINT_LINEAR_GRADIENT;
    paint.p0 = lnv_vec2(lnv_wclr_bar_x_(r, 0.0f), r.y);
    paint.p1 = lnv_vec2(fmaxf(paint.p0.x + 1.0f, lnv_wclr_bar_x_(r, 1.0f)), r.y);
    paint.stops = stops;
    paint.stop_count = count;
    lnv_canvas_fill_rounded_rect(canvas, r, lnv_corner_radii(radius), &paint);
    lnv_wclr_stroke_(ui, n, canvas, r, radius);
    lnv_wclr_draw_handle_(canvas, lnv_wclr_bar_x_(r, share), r.y + radius, color);
}

static void lnv_wclr_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvUiColorPickerState_ *st = (LnvUiColorPickerState_ *)self->state;
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    const LnvWclrSwatches_ *sw;
    const LnvRect inner = lnv_rect(0.5f, 0.5f, 1.0f, 1.0f);   /* between the middles of the four pixels */
    LnvWclrGeom_ g;
    LnvGradientStop stops[7];
    LnvWclrHsva_ c;
    LnvColor8 now, opaque;
    uint32_t i;
    if (st == NULL || n == NULL) return;
    g = lnv_wclr_geom_(ui, n, st, lnv_w_content_rect_(n, bounds), NULL);
    sw = lnv_wclr_swatches_(ui, st);
    now = opaque = lnv_wclr_rgba_(st->is);
    opaque.a = 255u;
    if ((n->states & LNV_STATE_DISABLED) != 0u) lnv_canvas_push_opacity(canvas, 0.45f);

    /* After the device was lost, or when there was no memory for it before: one frame too late. */
    if (lnv_wclr_update_plane_(ui, st)) ui->tree_dirty |= LNV_UI_DIRTY_RENDER;
    if (st->plane.id != 0u) {
        lnv_uidraw_push_clip_(ui, canvas, g.plane, lnv_corner_radii(4.0f));
        lnv_canvas_draw_image(canvas, st->plane, &inner, g.plane, lnv_color8(255u, 255u, 255u, 255u), LNV_CANVAS_SAMPLING_LINEAR);
        lnv_canvas_pop(canvas);
    }
    lnv_wclr_stroke_(ui, n, canvas, g.plane, 4.0f);
    lnv_wclr_draw_handle_(canvas, g.plane.x + st->is.s * g.plane.w, g.plane.y + (1.0f - st->is.v) * g.plane.h, opaque);

    c.s = c.v = c.a = 1.0f;
    for (i = 0u; i < 7u; ++i) {
        c.h = 60.0f * (float)i;
        stops[i].offset = (float)i / 6.0f;
        stops[i].color = lnv_wclr_rgba_(c);
    }
    lnv_wclr_draw_bar_(ui, n, canvas, g.hue, stops, 7u, st->is.h / 360.0f, lnv_wclr_pure_hue_(st));
    if (st->show_alpha) {
        stops[0].color = stops[1].color = opaque;
        stops[0].color.a = 0u;
        stops[1].offset = 1.0f;
        lnv_wclr_draw_bar_(ui, n, canvas, g.opacity, stops, 2u, st->is.a, opaque);
    }
    for (i = 0u; i < sw->count; ++i) lnv_wclr_draw_color_(ui, n, canvas, lnv_wclr_swatch_rect_(&g, i), 3.0f, sw->all[i].color);
    lnv_wclr_draw_color_(ui, n, canvas, g.now, 4.0f, now);
    if ((n->states & LNV_STATE_DISABLED) != 0u) lnv_canvas_pop(canvas);
    if (st->part != LNV_WCLR_SWATCH_ || st->cursor < sw->count) {
        const bool bar = st->part == LNV_WCLR_HUE_ || st->part == LNV_WCLR_OPACITY_;
        lnv_w_draw_focus_ring_(ui, n, canvas, lnv_wclr_part_rect_(&g, st->part, st->cursor), lnv_corner_radii(bar ? LNV_WCLR_BAR_H_ * 0.5f : 4.0f));
    }
}

/* ==== Properties ============================================================================= */

/* The text field has another number of digits then, and the keyboard cannot be on a bar that is gone. */
static LnvResult lnv_wclr_set_show_alpha_(LnvUi *ui, LnvNode node, LnvUiColorPickerState_ *st, bool show_alpha)
{
    LnvResult r;
    if (st->show_alpha == show_alpha) return LNV_OK;
    st->show_alpha = show_alpha;
    r = lnv_wclr_set_field_(ui, st, lnv_wclr_rgba_(st->is));
    if (r != LNV_OK) {
        st->show_alpha = !show_alpha;
        return r;
    }
    if (!show_alpha && st->dragging == LNV_WCLR_OPACITY_) st->dragging = LNV_WCLR_GONE_;   /* what it has changed is committed on release */
    if (!show_alpha && st->part == LNV_WCLR_OPACITY_) lnv_wclr_go_to_(ui, node, st, LNV_WCLR_HUE_);
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_RENDER);
    lnv_uisem_notify_structure_(ui, node);
    return LNV_OK;
}

static void lnv_wclr_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    LnvUiColorPickerState_ *st = (LnvUiColorPickerState_ *)self->state;
    LnvUi *ui = self->ui;
    LnvValue v;
    LnvResult r = LNV_OK;
    if (st == NULL || st->host.id != 0u || lnv_node_get(ui, self->node, prop, &v) != LNV_OK) return;
    if (prop == LNV_PROP_COLOR) r = lnv_wclr_show_(ui, self->node, st, lnv_uival_color8_(&v, lnv_wclr_rgba_(st->is)));
    else if (prop == LNV_PROP_SHOW_ALPHA) r = lnv_wclr_set_show_alpha_(ui, self->node, st, v.u.b);
    else if (prop == LNV_PROP_TAB_INDEX) r = lnv_node_set_int(ui, st->field, prop, v.u.i);   /* one behind the other */
    if (r != LNV_OK) ui->prop_refused = r;
}

/* ==== Semantics ============================================================================== */

static uint32_t lnv_wclr_sem_children_(const LnvWidgetSelf *self, uint32_t *out_sub_ids, uint32_t max)
{
    const LnvUiColorPickerState_ *st = (const LnvUiColorPickerState_ *)self->state;
    uint32_t i, sliders, count;
    if (st == NULL) return 0u;
    sliders = st->show_alpha ? 4u : 3u;
    count = sliders + lnv_wclr_swatches_(self->ui, st)->count;
    for (i = 0u; out_sub_ids != NULL && i < count && i < max; ++i) out_sub_ids[i] = i < sliders ? i + 1u : LNV_WCLR_SWATCH_ + i - sliders;
    return count;
}

static LnvResult lnv_wclr_sem_info_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info)
{
    static const LnvUiStringId names[] = {LNV_UI_STR_SATURATION, LNV_UI_STR_BRIGHTNESS, LNV_UI_STR_HUE, LNV_UI_STR_OPACITY};
    LnvUiColorPickerState_ *st = (LnvUiColorPickerState_ *)self->state;
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    const LnvWclrSwatches_ *sw;
    if (st == NULL || n == NULL || io_info == NULL) return LNV_ERR_STALE_HANDLE;
    if (sub_id == LNV_WCLR_NONE_) return LNV_OK;
    sw = lnv_wclr_swatches_(ui, st);
    if (sub_id <= LNV_WCLR_OPACITY_ && (sub_id != LNV_WCLR_OPACITY_ || st->show_alpha)) {
        char *text = st->value_text[sub_id - 1u];
        const float value = lnv_wclr_value_(st->is, sub_id);
        const bool hue = sub_id == LNV_WCLR_HUE_;
        (void)snprintf(text, sizeof(st->value_text[0]), hue ? "%d\xC2\xB0" : "%d%%", (int)value);
        io_info->base.role = LNV_ROLE_SLIDER;
        io_info->base.name = lnv_ui_get_builtin_str_(ui, names[sub_id - 1u]);
        io_info->base.value_text = text;
        io_info->base.value = value;
        io_info->base.min_value = 0.0f;
        io_info->base.max_value = hue ? 360.0f : 100.0f;
        io_info->step = 1.0f;
        io_info->flags |= sub_id == LNV_WCLR_BRIGHTNESS_ ? LNV_SEM_FLAG_VERTICAL : LNV_SEM_FLAG_HORIZONTAL;
        io_info->base.actions = LNV_SEM_ACTION_FOCUS | LNV_SEM_ACTION_INCREMENT | LNV_SEM_ACTION_DECREMENT | LNV_SEM_ACTION_SET_VALUE;
    } else if (sub_id >= LNV_WCLR_SWATCH_ && sub_id - LNV_WCLR_SWATCH_ < sw->count) {
        io_info->base.role = LNV_ROLE_BUTTON;
        io_info->base.name = sw->all[sub_id - LNV_WCLR_SWATCH_].name;
        io_info->base.actions = LNV_SEM_ACTION_FOCUS | LNV_SEM_ACTION_CLICK;
        io_info->pos_in_set = sub_id - LNV_WCLR_SWATCH_ + 1u;
        io_info->set_size = sw->count;
    } else {
        return LNV_ERR_NOT_FOUND;
    }
    io_info->base.states |= LNV_SEM_STATE_FOCUSABLE;
    if ((n->states & LNV_STATE_FOCUSED) != 0u && sub_id == (st->part == LNV_WCLR_SWATCH_ ? LNV_WCLR_SWATCH_ + st->cursor : st->part)) {
        io_info->base.states |= LNV_SEM_STATE_FOCUSED;
    }
    if ((n->states & LNV_STATE_DISABLED) != 0u) {
        io_info->base.states |= LNV_SEM_STATE_DISABLED;
        io_info->base.actions = 0u;
    }
    if (n->layout.has_arranged) {
        const LnvWclrGeom_ g = lnv_wclr_geom_(ui, n, st, lnv_w_content_rect_(n, lnv_node_window_bounds(ui, self->node)), NULL);
        io_info->bounds_dip = lnv_wclr_part_rect_(&g, sub_id < LNV_WCLR_SWATCH_ ? sub_id : LNV_WCLR_SWATCH_, sub_id - LNV_WCLR_SWATCH_);
    }
    return LNV_OK;
}

static LnvResult lnv_wclr_sem_action_(const LnvWidgetSelf *self, uint32_t sub_id, uint32_t action, const LnvValue *arg)
{
    LnvUi *ui = self->ui;
    const LnvNode node = self->node;
    LnvUiColorPickerState_ *st = (LnvUiColorPickerState_ *)self->state;
    LnvSemanticInfo info = lnv_semantic_info_init();
    LnvResult r;
    float to;
    if (sub_id == LNV_WCLR_NONE_) return LNV_ERR_UNSUPPORTED;
    r = lnv_wclr_sem_info_(self, sub_id, &info);
    if (r != LNV_OK) return r;
    if ((info.base.states & LNV_SEM_STATE_DISABLED) != 0u) return LNV_ERR_PRECONDITION;
    if ((info.base.actions & action) == 0u) return LNV_ERR_UNSUPPORTED;
    if (action == LNV_SEM_ACTION_FOCUS) {
        r = lnv_node_focus(ui, node, LNV_FOCUS_PROGRAM);
        st = lnv_wclr_state_(ui, node);
        if (r != LNV_OK || st == NULL) return r;
        if (sub_id >= LNV_WCLR_SWATCH_) st->cursor = (uint8_t)(sub_id - LNV_WCLR_SWATCH_);
        lnv_wclr_go_to_(ui, node, st, sub_id < LNV_WCLR_SWATCH_ ? sub_id : LNV_WCLR_SWATCH_);
        return LNV_OK;
    }
    if (action == LNV_SEM_ACTION_CLICK) {
        lnv_wclr_choose_swatch_(ui, node, st, sub_id - LNV_WCLR_SWATCH_);
        return LNV_OK;
    }
    if (action != LNV_SEM_ACTION_SET_VALUE) to = info.base.value + (action == LNV_SEM_ACTION_INCREMENT ? 1.0f : -1.0f);
    else if (arg != NULL && arg->type == LNV_VALUE_FLOAT && isfinite(arg->u.f)) to = arg->u.f;
    else if (arg != NULL && arg->type == LNV_VALUE_INT32) to = (float)arg->u.i;
    else return LNV_ERR_INVALID_ARGUMENT;
    if (lnv_wclr_apply_(ui, node, st, lnv_wclr_with_(st->is, sub_id, to))) lnv_wclr_commit_(ui, node);
    return LNV_OK;
}

static uint32_t lnv_wclr_sem_focused_(const LnvWidgetSelf *self)
{
    const LnvUiColorPickerState_ *st = (const LnvUiColorPickerState_ *)self->state;
    return st == NULL ? 0u : st->part == LNV_WCLR_SWATCH_ ? LNV_WCLR_SWATCH_ + (uint32_t)st->cursor : st->part;
}

static uint32_t lnv_wclr_sem_hit_(const LnvWidgetSelf *self, LnvVec2 local_point)
{
    const LnvUiColorPickerState_ *st = (const LnvUiColorPickerState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvWclrGeom_ g;
    if (st == NULL || n == NULL) return 0u;
    g = lnv_wclr_local_geom_(self->ui, n, st);
    return lnv_wclr_hit_(self->ui, st, &g, local_point);
}

/* ==== For a ColorWell ======================================================================== */

void lnv_wclr_set_host_(LnvUi *ui, LnvNode picker, LnvNode host, LnvResult (*write)(LnvUi *ui, LnvNode host, LnvColor8 color),
                        void (*written)(LnvUi *ui, LnvNode host))
{
    LnvUiColorPickerState_ *st = lnv_wclr_state_(ui, picker);
    if (st == NULL) return;
    st->host = host;
    st->write = write;
    st->written = written;
}

LnvResult lnv_wclr_show_hosted_(LnvUi *ui, LnvNode picker, LnvColor8 color, bool show_alpha)
{
    LnvUiColorPickerState_ *st = lnv_wclr_state_(ui, picker);
    const bool had_alpha = st != NULL && st->show_alpha;
    LnvResult r;
    if (st == NULL) return LNV_ERR_STALE_HANDLE;
    r = lnv_wclr_set_show_alpha_(ui, picker, st, show_alpha);
    if (r != LNV_OK) return r;
    r = lnv_wclr_show_(ui, picker, st, color);
    if (r != LNV_OK) (void)lnv_wclr_set_show_alpha_(ui, picker, st, had_alpha);
    return r;
}

void lnv_wclr_leave_hosted_(LnvUi *ui, LnvNode picker)
{
    LnvUiColorPickerState_ *st = lnv_wclr_state_(ui, picker);
    if (st != NULL) lnv_wclr_end_drag_(ui, st, true);
}

/* ==== API ==================================================================================== */

LnvResult lnv_color_picker_set_swatches(LnvUi *ui, LnvNode node, const LnvColor8 *colors, uint32_t count)
{
    LnvUiNode_ *n;
    LnvWclrSwatches_ *sw;
    LnvUiColorPickerState_ *st;
    LnvWclrSwatch_ *all = NULL;
    LnvResult r;
    uint32_t i;
    LNV_VERIFY_ARG(ui != NULL && (colors != NULL || count == 0u));
    r = lnv_ui_check_mutable_(ui, "lnv_color_picker_set_swatches");
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    if ((n->widget_id != LNV_WIDGET_COLOR_PICKER && n->widget_id != LNV_WIDGET_COLOR_WELL) || n->widget_state == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (count > LNV_COLOR_PICKER_MAX_SWATCHES) {
        return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "lnv_color_picker_set_swatches: more than %u colors", (unsigned)LNV_COLOR_PICKER_MAX_SWATCHES);
    }
    if (count > 0u) {
        all = (LnvWclrSwatch_ *)lnv_alloc_array(ui->alloc, count, sizeof(LnvWclrSwatch_), LNV_ALIGNOF(LnvWclrSwatch_));
        if (all == NULL) return LNV_ERR_OUT_OF_MEMORY;
        for (i = 0u; i < count; ++i) {
            all[i].color = colors[i];
            lnv_wclr_hex_(colors[i], colors[i].a < 255u, all[i].name);
        }
    }
    sw = (LnvWclrSwatches_ *)n->widget_state;
    lnv_free(ui->alloc, sw->all, sw->count * sizeof(LnvWclrSwatch_), LNV_ALIGNOF(LnvWclrSwatch_));
    sw->all = all;
    sw->count = count;
    node = sw->picker;
    st = lnv_wclr_state_(ui, node);
    if (st == NULL) return LNV_OK;   /* a ColorWell that has not been opened yet */
    st->pressed = 0u;
    if (st->cursor >= count) st->cursor = 0u;
    if (st->part == LNV_WCLR_SWATCH_) lnv_wclr_go_to_(ui, node, st, count > 0u ? LNV_WCLR_SWATCH_ : st->plane_part);
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_RENDER);
    lnv_uisem_notify_structure_(ui, node);
    return LNV_OK;
}

/* ==== Registration =========================================================================== */

static const LnvUiCallbacksSem_ lnv_cb_color_picker_ = {
    (uint32_t)sizeof(LnvUiCallbacksSem_),
    lnv_wclr_init_, lnv_wclr_fini_, lnv_wclr_measure_, lnv_wclr_arrange_, lnv_wclr_draw_,
    lnv_wclr_event_, NULL, lnv_wclr_prop_changed_, NULL,
    lnv_wclr_sem_children_, lnv_wclr_sem_info_, lnv_wclr_sem_action_,
    lnv_wclr_sem_focused_, lnv_wclr_sem_hit_
};

static const LnvUiClassHooks_ lnv_hooks_color_picker_ = {false, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
                                                         NULL, lnv_wclr_wants_escape_, NULL, NULL, NULL, lnv_ui_leaves_as_it_is_};

/* The plane follows a finger everywhere, the bars along their length. */
static bool lnv_wclr_touch_part_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 at, LnvUiTouchPart_ *out)
{
    const LnvUiColorPickerState_ *st = (const LnvUiColorPickerState_ *)n->widget_state;
    const LnvWclrGeom_ g = lnv_wclr_local_geom_(ui, n, st);
    const uint32_t hit = lnv_wclr_hit_(ui, st, &g, at);
    if (hit == LNV_WCLR_HUE_ || hit == LNV_WCLR_OPACITY_) out->axes = LNV_UITOUCH_X_;
    else if (hit != LNV_WCLR_NONE_ && hit < LNV_WCLR_SWATCH_) out->axes = LNV_UITOUCH_X_ | LNV_UITOUCH_Y_;
    return true;
}

LnvResult lnv_ui_register_widget_color_picker(LnvUi *ui)
{
    LnvResult r = LNV_OK;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_enter_(ui, "lnv_ui_register_widget_color_picker");
    if (r != LNV_OK) return r;
    if (lnv_uireg_class_by_id_(ui, LNV_WIDGET_COLOR_PICKER) != NULL) return LNV_ERR_ALREADY_EXISTS;
    if (lnv_uireg_class_by_id_(ui, LNV_WIDGET_TEXT_FIELD) == NULL) r = lnv_ui_register_widget_text_field(ui);
    if (r == LNV_OK) {
        r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_color_picker_, &lnv_cb_color_picker_,
                                              sizeof(LnvUiColorPickerState_), LNV_ALIGNOF(LnvUiColorPickerState_));
    }
    if (r == LNV_OK) lnv_uireg_set_hooks_(ui, LNV_WIDGET_COLOR_PICKER, &lnv_hooks_color_picker_);
    if (r == LNV_OK) lnv_uireg_set_touch_part_(ui, LNV_WIDGET_COLOR_PICKER, lnv_wclr_touch_part_);
    return r;
}
