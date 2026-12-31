/*
 * Lunivect UI - Shared helpers for Phase 2 built-in widgets (T2-UI-02).
 * SPDX-License-Identifier: MIT
 */
#include "widget_common.h"
#include "lunivect/core/color_ops.h"

#include <math.h>
#include <string.h>

const LnvTheme *lnv_w_node_theme_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiNode_ *cur = n;
    uint32_t guard = 0u;
    while (cur != NULL && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
        if (cur->theme != NULL) return cur->theme;
        if (cur->parent.id != 0u) {
            cur = lnv_ui_get_node_(ui, cur->parent);
        } else if ((cur->flags & LNV_UI_NODE_FLAG_POPUP_ROOT) != 0u) {
            LnvNode ip = lnv_uipop_inherit_parent_(ui, cur->self_handle);
            cur = ip.id != 0u ? lnv_ui_get_node_(ui, ip) : NULL;
        } else {
            break;
        }
    }
    return ui->theme;
}

LnvColor8 lnv_w_theme_color_(const LnvUi *ui, const LnvUiNode_ *n, const char *token, LnvColor8 fallback)
{
    const LnvTheme *th = lnv_w_node_theme_(ui, n);
    LnvValue v;
    return th != NULL && token != NULL && lnv_theme_token(th, token, &v) == LNV_OK ? lnv_uival_color8_(&v, fallback) : fallback;
}

LnvCornerRadii lnv_w_theme_radii_(const LnvUi *ui, const LnvUiNode_ *n, const char *token, float fallback)
{
    const LnvTheme *th = lnv_w_node_theme_(ui, n);
    LnvValue v;
    if (th != NULL && token != NULL && lnv_theme_token(th, token, &v) == LNV_OK) {
        if (v.type == LNV_VALUE_CORNER_RADII) return v.u.radii;
        if (v.type == LNV_VALUE_FLOAT && isfinite(v.u.f)) return lnv_corner_radii(v.u.f);
    }
    return lnv_corner_radii(fallback);
}

float lnv_w_theme_float_(const LnvUi *ui, const LnvUiNode_ *n, const char *token, float fallback)
{
    const LnvTheme *th = lnv_w_node_theme_(ui, n);
    LnvValue v;
    if (th != NULL && token != NULL && lnv_theme_token(th, token, &v) == LNV_OK) {
        if (v.type == LNV_VALUE_FLOAT && isfinite(v.u.f)) return v.u.f;
        if (v.type == LNV_VALUE_LENGTH && v.u.length.unit == LNV_UNIT_DP && isfinite(v.u.length.value)) {
            return v.u.length.value;
        }
    }
    return fallback;
}

const char *lnv_w_theme_string_(const LnvUi *ui, const LnvUiNode_ *n, const char *token, const char *fallback)
{
    const LnvTheme *th = lnv_w_node_theme_(ui, n);
    LnvValue v;
    if (th != NULL && token != NULL && lnv_theme_token(th, token, &v) == LNV_OK &&
        v.type == LNV_VALUE_STRING && v.u.str.ptr != NULL && v.u.str.len > 0u) {
        return v.u.str.ptr;
    }
    return fallback;
}

LnvRect lnv_w_content_rect_(const LnvUiNode_ *n, LnvRect bounds)
{
    float x = bounds.x + n->layout_cache.inset.left;
    float y = bounds.y + n->layout_cache.inset.top;
    float w = bounds.w - (n->layout_cache.inset.left + n->layout_cache.inset.right);
    float h = bounds.h - (n->layout_cache.inset.top + n->layout_cache.inset.bottom);
    if (w < 0.0f) w = 0.0f;
    if (h < 0.0f) h = 0.0f;
    return lnv_rect(x, y, w, h);
}

float lnv_w_snap_px_(float dip, float scale)
{
    if (!(scale > 0.0f) || !isfinite(dip)) return dip;
    return floorf(dip * scale + 0.5f) / scale;
}

LnvRect lnv_w_snap_hrule_(float x, float y, float w, float thick_dip, float scale)
{
    if (scale > 0.0f && isfinite(y) && isfinite(thick_dip) && thick_dip > 0.0f) {
        float py0 = floorf(y * scale + 0.5f);
        float px_t = fmaxf(1.0f, floorf(thick_dip * scale + 0.5f));
        y = py0 / scale;
        thick_dip = (py0 + px_t) / scale - y;
    }
    return lnv_rect(x, y, w, thick_dip);
}

LnvRect lnv_w_snap_vrule_(float x, float y, float thick_dip, float h, float scale)
{
    if (scale > 0.0f && isfinite(x) && isfinite(thick_dip) && thick_dip > 0.0f) {
        float px0 = floorf(x * scale + 0.5f);
        float px_t = fmaxf(1.0f, floorf(thick_dip * scale + 0.5f));
        x = px0 / scale;
        thick_dip = (px0 + px_t) / scale - x;
    }
    return lnv_rect(x, y, thick_dip, h);
}

LnvCornerRadii lnv_w_node_radii_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *pr = lnv_uireg_prop_by_id_(ui, LNV_PROP_CORNER_RADIUS);
    if (pr != NULL && lnv_uiprop_is_applicable_(ui, n, pr)) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, pr, &v);
        if (v.type == LNV_VALUE_CORNER_RADII) return v.u.radii;
    }
    return lnv_corner_radii(0.0f);
}

bool lnv_w_has_local_or_binding_(const LnvUiNode_ *n, LnvPropId prop_id)
{
    return lnv_uiprop_has_own_(n, prop_id);
}

static uint8_t lnv_w_clamp_u8_(float v)
{
    if (v <= 0.0f) return 0u;
    if (v >= 255.0f) return 255u;
    return (uint8_t)(v + 0.5f);
}

LnvColor8 lnv_w_color_darken_(LnvColor8 c, float factor)
{
    return lnv_color8(lnv_w_clamp_u8_((float)c.r * factor), lnv_w_clamp_u8_((float)c.g * factor),
                      lnv_w_clamp_u8_((float)c.b * factor), c.a);
}

LnvColor8 lnv_w_color_with_alpha_(LnvColor8 c, float alpha_scale)
{
    return lnv_color8(c.r, c.g, c.b, lnv_w_clamp_u8_((float)c.a * alpha_scale));
}

static void lnv_w_ticker_late_(void *user)
{
    const LnvUiTicker_ *t = (const LnvUiTicker_ *)user;
    lnv_ui_mark_node_dirty_handle_(t->ui, t->node, LNV_UI_DIRTY_RENDER);
}

void lnv_w_ticker_init_(LnvUiTicker_ *t, const LnvWidgetSelf *self)
{
    t->ui = self->ui;
    t->node = self->node;
    t->late.run = lnv_w_ticker_late_;
    t->late.user = t;
}

void lnv_w_fill_moving_(const LnvUi *ui, LnvNode node, LnvCanvas *canvas, LnvRect r, LnvCornerRadii radii, const LnvPaint *paint)
{
    const float scale = lnv_ui_effective_content_scale_(ui, node), y = lnv_w_snap_px_(r.y, scale);
    r.h = lnv_w_snap_px_(r.y + r.h, scale) - y;
    r.y = y;
    lnv_canvas_push_snapping(canvas, false);
    lnv_canvas_fill_rounded_rect(canvas, r, radii, paint);
    lnv_canvas_pop(canvas);
}

bool lnv_w_progress_calm_(const LnvUi *ui, float *out_alpha)
{
    const int64_t round_ns = 2000LL * LNV_NS_PER_MS;
    int64_t at = ui->has_frame ? ui->frame.time_ns % round_ns : 0;
    *out_alpha = 1.0f;
    if (ui->anim_driver == NULL || !lnv_anim_driver_reduced_motion(ui->anim_driver)) return false;
    if (at < 0) at += round_ns;
    *out_alpha = 0.675f + 0.325f * cosf((float)at / (float)round_ns * 6.2831853f);
    return true;
}

LnvColor8 lnv_w_on_fill_(const LnvUi *ui, const LnvUiNode_ *n, LnvColor8 fg, LnvColor8 fill)
{
    if (lnv_color_contrast_ratio(fg, fill) >= 3.0f) return fg;
    return lnv_w_theme_color_(ui, n, "color.accentText", lnv_color8(0xFFu, 0xFFu, 0xFFu, 0xFFu));
}

LnvColor8 lnv_w_effective_fg_(const LnvUi *ui, const LnvUiNode_ *n)
{
    (void)ui;
    if (n == NULL) return lnv_color8(26u, 29u, 33u, 255u);
    return n->inherit_cache.foreground;
}

void lnv_w_style_popup_(LnvUi *ui, const LnvUiNode_ *n, LnvNode popup)
{
    const LnvTheme *th = lnv_w_node_theme_(ui, n);
    const LnvColor8 bg = lnv_w_theme_color_(ui, n, "color.surface.menu",
                                            lnv_w_theme_color_(ui, n, "color.surface", lnv_color8(0xFFu, 0xFFu, 0xFFu, 0xFFu)));
    const LnvColor8 border = lnv_w_theme_color_(ui, n, "color.borderStrong",
                                                lnv_w_theme_color_(ui, n, "color.border", lnv_color8(0xCBu, 0xD2u, 0xDCu, 0xFFu)));
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_BRUSH;
    v.u.brush = lnv_paint_solid(bg);
    (void)lnv_node_set(ui, popup, LNV_PROP_BACKGROUND, &v);
    v.u.brush = lnv_paint_solid(border);
    (void)lnv_node_set(ui, popup, LNV_PROP_BORDER_BRUSH, &v);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    v.u.thickness = lnv_thickness_all(1.0f);
    (void)lnv_node_set(ui, popup, LNV_PROP_BORDER_THICKNESS, &v);
    if (th == NULL || lnv_theme_token(th, "shadow.3", &v) != LNV_OK || v.type != LNV_VALUE_SHADOWS) v = lnv_value_shadows(NULL, 0u);
    (void)lnv_node_set(ui, popup, LNV_PROP_BOX_SHADOW, &v);
    if (th == NULL || lnv_theme_token(th, "material.popup", &v) != LNV_OK || v.type != LNV_VALUE_FILTERS) v = lnv_value_filters(NULL, 0u);
    (void)lnv_node_set(ui, popup, LNV_PROP_BACKDROP_FILTER, &v);
}

void lnv_w_draw_focus_ring_(const LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas, LnvRect bounds,
                            LnvCornerRadii radii)
{
    LnvColor8 ring_c;
    LnvPaint paint;
    LnvStroke st;
    LnvRect rr;
    LnvCornerRadii cr;
    float w;
    if (n == NULL || (n->states & LNV_STATE_FOCUS_VISIBLE) == 0u) return;
    if (bounds.w <= 0.0f || bounds.h <= 0.0f) return;
    ring_c = lnv_w_theme_color_(ui, n, "color.focusRing", lnv_color8(37u, 99u, 235u, 255u));
    w = lnv_w_theme_float_(ui, n, "focus.ringWidth", 1.5f);
    if (!isfinite(w) || w < 1.0f) w = 1.5f;
    if (w > 4.0f) w = 4.0f;

    /* Single crisp keyboard focus ring (1.5 DIP in Dark/Light; 2.5 DIP in High Contrast). */
    paint = lnv_paint_solid(ring_c);
    memset(&st, 0, sizeof(st));
    st.width = w;
    st.align = LNV_STROKE_OUTSIDE;
    rr = lnv_rect(bounds.x - 0.5f, bounds.y - 0.5f, bounds.w + 1.0f, bounds.h + 1.0f);
    cr.top_left = radii.top_left > 0.0f ? radii.top_left + 0.5f : 2.5f;
    cr.top_right = radii.top_right > 0.0f ? radii.top_right + 0.5f : 2.5f;
    cr.bottom_right = radii.bottom_right > 0.0f ? radii.bottom_right + 0.5f : 2.5f;
    cr.bottom_left = radii.bottom_left > 0.0f ? radii.bottom_left + 0.5f : 2.5f;
    lnv_canvas_stroke_rounded_rect(canvas, rr, cr, &st, &paint);
}

void lnv_w_draw_border_and_focus_(const LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas, LnvRect bounds,
                                  uint8_t *io_focus_ring_mode)
{
    LnvColor8 border_c = lnv_w_theme_color_(ui, n, "color.border", lnv_color8(0xD8u, 0xDEu, 0xE8u, 0xFFu));
    LnvCornerRadii rad = lnv_w_theme_radii_(ui, n, "radius.sm", 5.0f);
    LnvPaint border_p = lnv_paint_solid(border_c);
    LnvStroke border_s;
    memset(&border_s, 0, sizeof(border_s));
    border_s.width = 1.0f;
    border_s.align = LNV_STROKE_INSIDE;
    lnv_canvas_stroke_rounded_rect(canvas, bounds, rad, &border_s, &border_p);
    if ((n->states & LNV_STATE_FOCUS_VISIBLE) != 0u && *io_focus_ring_mode != 1u) {
        lnv_w_draw_focus_ring_(ui, n, canvas, bounds, rad);
        *io_focus_ring_mode = 2u;
    }
}

void lnv_w_draw_row_focus_ring_(const LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas, LnvRect row_rect,
                                LnvCornerRadii radii)
{
    LnvColor8 ring_c;
    LnvPaint paint;
    LnvStroke st;
    float w;
    if (n == NULL || (n->states & LNV_STATE_FOCUS_VISIBLE) == 0u) return;
    if (row_rect.w <= 2.0f || row_rect.h <= 2.0f) return;
    ring_c = lnv_w_theme_color_(ui, n, "color.focusRing", lnv_color8(37u, 99u, 235u, 255u));
    w = lnv_w_theme_float_(ui, n, "focus.ringWidth", 1.5f);
    if (!isfinite(w) || w < 1.0f) w = 1.5f;
    if (w > 4.0f) w = 4.0f;

    paint = lnv_paint_solid(ring_c);
    memset(&st, 0, sizeof(st));
    st.width = w;
    st.align = LNV_STROKE_INSIDE;
    lnv_canvas_stroke_rounded_rect(canvas, row_rect, radii, &st, &paint);
}

const char *lnv_w_tab_sem_desc_(const LnvUi *ui, LnvStrBuf *buf, const char *base_desc, bool pinned, bool dirty)
{
    const char *parts[3];
    uint32_t count = 0u, i;
    if (base_desc != NULL && base_desc[0] != '\0') parts[count++] = base_desc;
    if (pinned) {
        const char *s = lnv_ui_get_builtin_str_(ui, LNV_UI_STR_TAB_PINNED);
        if (s != NULL && s[0] != '\0') parts[count++] = s;
    }
    if (dirty) {
        const char *s = lnv_ui_get_builtin_str_(ui, LNV_UI_STR_TAB_MODIFIED);
        if (s != NULL && s[0] != '\0') parts[count++] = s;
    }
    if (count == 0u) return NULL;
    if (count == 1u || buf == NULL) return parts[0];
    lnv_strbuf_clear(buf);
    for (i = 0u; i < count; ++i) {
        if (i > 0u && lnv_strbuf_append(buf, LNV_STR(", ")) != LNV_OK) return parts[0];
        if (lnv_strbuf_append(buf, lnv_str_from_cstr(parts[i])) != LNV_OK) return parts[0];
    }
    return lnv_strbuf_cstr(buf);
}

/* Whether the child gets as large as the room it is given; `align`: its hAlign or vAlign, 0 = stretch. */
static bool lnv_w_child_fills_(LnvLength size, LnvLength max, uint32_t align, bool center_if_smaller)
{
    if (max.unit != LNV_UNIT_AUTO) return false;
    return size.unit == LNV_UNIT_FILL || (size.unit == LNV_UNIT_AUTO && align == 0u && !center_if_smaller);
}

LnvMeasureResult lnv_w_measure_single_child_(const LnvWidgetSelf *self, LnvConstraints constraints, bool center_if_smaller)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    const LnvUiNode_ *cn = n != NULL ? lnv_ui_get_node_(self->ui, n->first_child) : NULL;
    LnvMeasureResult res;
    res.size = lnv_vec2(0.0f, 0.0f);
    res.baseline = NAN;
    if (cn != NULL) {
        const uint32_t v_align = cn->layout_cache.v_align;
        LnvConstraints cc = constraints;
        LnvMeasureResult cm;
        /* A child that does not fill the room must say how large it is: it is placed by that. */
        if (!lnv_w_child_fills_(cn->layout_cache.width, cn->layout_cache.max_width, cn->layout_cache.h_align, center_if_smaller)) {
            cc.min_width = 0.0f;
        }
        if (!lnv_w_child_fills_(cn->layout_cache.height, cn->layout_cache.max_height, v_align, center_if_smaller)) {
            cc.min_height = 0.0f;
        }
        cm = lnv_widget_measure_child(self, n->first_child, cc);
        res.size.x = fmaxf(constraints.min_width, fminf(cm.size.x, constraints.max_width));
        res.size.y = fmaxf(constraints.min_height, fminf(cm.size.y, constraints.max_height));
        /* Where the child will be, if the widget gets the size that it asks for (KI-2092). */
        res.baseline = lnv_uilay_child_baseline_(self->ui, cn, res.size.y, cm.size.y, cm.baseline, center_if_smaller);
    }
    return res;
}

/* `center_if_smaller`: what hAlign and vAlign = stretch mean here. The other values do what they do everywhere. */
void lnv_w_arrange_single_child_(const LnvWidgetSelf *self, LnvRect content_rect, bool center_if_smaller)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    /* All of the room, also for a child that will be smaller: its percentages are of that, as when it was measured. */
    if (n == NULL) return;
    lnv_uilay_arrange_child_(self, n->first_child, content_rect, lnv_vec2(content_rect.w, content_rect.h), center_if_smaller);
}

/* ==== Cached LnvTextLayout Builder =========================================================== */

void lnv_w_text_cache_fini_(LnvUi *ui, LnvUiTextCache_ *tc)
{
    if (tc == NULL) return;
    if (tc->layout != NULL) {
        lnv_text_layout_destroy(tc->layout);
        tc->layout = NULL;
    }
    if (ui != NULL) {
        lnv_uival_str_release_(&ui->strings, tc->text_str_id);
        lnv_uival_str_release_(&ui->strings, tc->family_str_id);
        lnv_uival_str_release_(&ui->strings, tc->lang_str_id);
    }
    tc->text_str_id = 0u;
    tc->family_str_id = 0u;
    tc->lang_str_id = 0u;
    tc->valid = false;
}

static uint32_t lnv_w_count_utf8_cps_(const char *s, size_t len)
{
    size_t i;
    uint32_t cps = 0u;
    for (i = 0u; i < len; ++i) {
        if (((uint8_t)s[i] & 0xC0u) != 0x80u) cps++;
    }
    return cps;
}

uint32_t lnv_w_clamp_u32_d_(double v, uint32_t max_val)
{
    if (!(v > 0.0)) return 0u; /* NaN, -inf, <= 0.0 */
    if (!isfinite(v) || v >= (double)max_val) return max_val;
    return (uint32_t)v;
}

void lnv_w_text_style_(const LnvUi *ui, const LnvUiNode_ *n, float font_size, LnvUiTextExtView_ *ext, LnvTextStyle *out)
{
    size_t flen = 0u, llen = 0u;
    const char *fam = lnv_uival_str_cstr_(&ui->strings, n->inherit_cache.font_family_str, &flen);
    const char *lang = lnv_uival_str_cstr_(&ui->strings, n->inherit_cache.lang_str, &llen);
    lnv_uitext_ext_view_(ui, n, ext);
    memset(out, 0, sizeof(*out));
    out->font.family = flen > 0u ? fam : NULL;
    out->font.weight = n->inherit_cache.font_weight > 0 ? (uint16_t)n->inherit_cache.font_weight : 400u;
    out->font.style = (LnvFontStyle)n->inherit_cache.font_style;
    out->size = font_size;
    out->color = lnv_color8(255u, 255u, 255u, 255u); /* drawn with the color of the moment (lnv_canvas_draw_glyph_run) */
    out->lang = llen > 0u ? lang : NULL;
    out->letter_spacing = ext->letter_spacing;
    out->features = ext->features;
    out->feature_count = ext->feature_count;
}

float lnv_w_headless_advance_(const LnvUi *ui, const LnvUiNode_ *n, float font_size)
{
    return fmaxf(0.0f, font_size * 0.55f + lnv_uitext_letter_spacing_(ui, n));
}

LnvMeasureResult lnv_w_text_cache_measure_(LnvUi *ui, const LnvUiNode_ *n, LnvUiTextCache_ *tc,
                                           const LnvUiTextParams_ *p)
{
    LnvMeasureResult res;
    uint32_t new_text_id = 0u;
    uint32_t eff_family_id = n->inherit_cache.font_family_str;
    bool owns_eff_family = false;
    float norm_max_w = (isfinite(p->max_width) && p->max_width > 0.0f) ? p->max_width : 0.0f;
    float fs = p->font_size > 0.0f ? p->font_size : (n->inherit_cache.font_size > 0.0f ? n->inherit_cache.font_size : 14.0f);
    uint32_t text_key = lnv_uitext_key_(ui, n);
    const uint8_t direction = p->direction != 0u ? p->direction : n->layout_cache.direction;
    bool hit;

    res.size = lnv_vec2(0.0f, 0.0f);
    res.baseline = NAN;

    if (p->text != NULL && p->text_len > 0u) {
        if (lnv_uival_intern_(&ui->strings, p->text, p->text_len, &new_text_id) != LNV_OK) {
            new_text_id = 0u;
        }
    }
    if (!lnv_w_has_local_or_binding_(n, LNV_PROP_FONT_FAMILY) &&
        p->font_family_override != NULL && p->font_family_override[0] != '\0') {
        if (lnv_uival_intern_(&ui->strings, p->font_family_override, strlen(p->font_family_override),
                              &eff_family_id) == LNV_OK) {
            owns_eff_family = true;
        } else {
            eff_family_id = n->inherit_cache.font_family_str;
        }
    }

    hit = tc->valid && tc->text_str_id == new_text_id &&
          tc->family_str_id == eff_family_id &&
          tc->lang_str_id == n->inherit_cache.lang_str && tc->font_size == fs &&
          tc->font_weight == n->inherit_cache.font_weight && tc->font_style == n->inherit_cache.font_style &&
          tc->direction == direction && tc->align == p->align && tc->wrap == p->wrap &&
          tc->overflow == p->overflow && tc->decoration == p->decoration &&
          tc->decoration_style == p->decoration_style && tc->fonts_version == ui->fonts_version &&
          tc->max_lines == p->max_lines && tc->line_height == p->line_height &&
          lnv_uitext_key_hit_(tc->text_key, text_key) &&
          fabsf(tc->max_width - norm_max_w) < 0.01f;

    if (hit) {
        lnv_uival_str_release_(&ui->strings, new_text_id);
        if (owns_eff_family) lnv_uival_str_release_(&ui->strings, eff_family_id);
        res.size.x = tc->measured_w;
        res.size.y = tc->measured_h;
        res.baseline = tc->baseline;
        return res;
    }

    if (tc->layout != NULL) {
        lnv_text_layout_destroy(tc->layout);
        tc->layout = NULL;
    }
    lnv_uival_str_release_(&ui->strings, tc->text_str_id);
    lnv_uival_str_release_(&ui->strings, tc->family_str_id);
    lnv_uival_str_release_(&ui->strings, tc->lang_str_id);

    tc->text_str_id = new_text_id;
    tc->family_str_id = eff_family_id;
    tc->lang_str_id = n->inherit_cache.lang_str;
    if (!owns_eff_family) lnv_uival_str_retain_(&ui->strings, tc->family_str_id);
    lnv_uival_str_retain_(&ui->strings, tc->lang_str_id);
    tc->font_size = fs;
    tc->font_weight = n->inherit_cache.font_weight;
    tc->font_style = n->inherit_cache.font_style;
    tc->direction = direction;
    tc->align = p->align;
    tc->wrap = p->wrap;
    tc->overflow = p->overflow;
    tc->decoration = p->decoration;
    tc->decoration_style = p->decoration_style;
    tc->fonts_version = ui->fonts_version;
    tc->max_lines = p->max_lines;
    tc->line_height = p->line_height;
    tc->max_width = norm_max_w;
    tc->text_key = text_key;
    tc->measured_w = 0.0f;
    tc->measured_h = 0.0f;
    tc->baseline = NAN;
    tc->valid = true;
    tc->truncated = false;
    tc->out_of_memory = false;

    if (p->text == NULL || p->text_len == 0u) {
        return res;
    }
    ui->text_layouts_for_test++;

    if (ui->text != NULL) {
        LnvUiTextExtView_ ext;
        LnvTextStyle style;
        LnvTextLayoutDesc ld;
        LnvTextMetrics tm;
        size_t flen = 0u;
        const char *fam = lnv_uival_str_cstr_(&ui->strings, tc->family_str_id, &flen);

        lnv_w_text_style_(ui, n, fs, &ext, &style);
        style.font.family = (flen > 0u) ? fam : NULL; /* with font_family_override */
        style.decoration = p->decoration & (LNV_TEXT_UNDERLINE | LNV_TEXT_STRIKETHROUGH | LNV_TEXT_OVERLINE);
        style.decoration_style = p->decoration_style <= LNV_TEXT_DECORATION_DOUBLE
                                     ? p->decoration_style
                                     : LNV_TEXT_DECORATION_SOLID;

        memset(&ld, 0, sizeof(ld));
        ld.size = (uint32_t)sizeof(ld);
        ld.fonts = ui->fonts;
        ld.text = p->text;
        ld.text_len = p->text_len;
        ld.styles = &style;
        ld.style_count = 1u;
        ld.max_width = (p->wrap == 0u && p->overflow == 0u && !p->keep_width) ? 0.0f : norm_max_w;
        ld.max_lines = p->max_lines;
        ld.direction = (tc->direction == 2u) ? LNV_TEXT_DIRECTION_RTL
                                             : ((tc->direction == 1u) ? LNV_TEXT_DIRECTION_LTR : LNV_TEXT_DIRECTION_AUTO);
        switch (p->align) {
        case 1u: ld.align = LNV_TEXT_ALIGN_CENTER; break;
        case 2u: ld.align = LNV_TEXT_ALIGN_END; break;
        case 3u: ld.align = LNV_TEXT_ALIGN_LEFT; break;
        case 4u: ld.align = LNV_TEXT_ALIGN_RIGHT; break;
        case 5u: ld.align = LNV_TEXT_ALIGN_JUSTIFY; break;
        case 0u:
        default: ld.align = LNV_TEXT_ALIGN_START; break;
        }
        switch (p->wrap) {
        case 0u: ld.wrap = LNV_TEXT_WRAP_NONE; break;
        case 2u: ld.wrap = LNV_TEXT_WRAP_CHAR; break;
        case 1u:
        default: ld.wrap = LNV_TEXT_WRAP_WORD; break;
        }
        ld.overflow = (p->overflow <= LNV_TEXT_OVERFLOW_ELLIPSIS_MIDDLE)
                          ? (LnvTextOverflow)p->overflow
                          : LNV_TEXT_OVERFLOW_CLIP;
        ld.line_height = p->line_height > 0.0f ? p->line_height : 0.0f;

        {
            const LnvResult lr = lnv_text_layout_create(ui->text, &ld, &tc->layout);
            tc->out_of_memory = lr == LNV_ERR_OUT_OF_MEMORY;
            if (lr != LNV_OK) tc->layout = NULL;
            if (tc->out_of_memory) { /* the update says so, and the next one tries again */
                tc->valid = false;
                ui->layout_error = LNV_ERR_OUT_OF_MEMORY;
                lnv_ui_mark_node_dirty_handle_(ui, n->self_handle, LNV_UI_DIRTY_MEASURE);
            }
        }
        if (tc->layout != NULL) {
            lnv_text_layout_metrics(tc->layout, &tm);
            tc->measured_w = tm.width;
            tc->measured_h = tm.height;
            tc->baseline = tm.first_baseline;
            tc->truncated = tm.truncated;
        }
    } else {
        /* Deterministic headless metrics when ui->text == NULL (RFC-0011 §2). */
        uint32_t cps = lnv_w_count_utf8_cps_(p->text, p->text_len);
        float lh = fs * (p->line_height > 0.0f ? p->line_height : 1.3f);
        float raw_w = (float)cps * lnv_w_headless_advance_(ui, n, fs);
        uint32_t lines = 1u;
        if (p->wrap != 0u && norm_max_w > 0.0f && raw_w > norm_max_w) {
            double q = (double)raw_w / (double)norm_max_w;
            if (!isfinite(q) || q <= 0.0) {
                lines = 1u;
            } else {
                lines = lnv_w_clamp_u32_d_(ceil(q), UINT32_MAX);
                if (lines < 1u) lines = 1u;
            }
            raw_w = norm_max_w;
        } else if (p->overflow != 0u && norm_max_w > 0.0f && raw_w > norm_max_w) {
            tc->truncated = true;
            raw_w = norm_max_w;
        }
        if (p->max_lines > 0u && lines > p->max_lines) {
            lines = p->max_lines;
            tc->truncated = true;
        }
        tc->measured_w = raw_w;
        tc->measured_h = (float)lines * lh;
        tc->baseline = fs * 1.0f;
    }

    res.size.x = tc->measured_w;
    res.size.y = tc->measured_h;
    res.baseline = tc->baseline;
    return res;
}

bool lnv_w_text_too_large_(const LnvUi *ui, const LnvUiTextCache_ *tc, LnvRect room)
{
    const LnvNode no_node = {0u};
    const float scale = lnv_ui_effective_content_scale_(ui, no_node); /* of the window that is drawn */
    const float pixel = 1.0f / scale + 0.05f; /* and what the measured size itself was rounded by */
    return tc->measured_w > room.w + pixel || tc->measured_h > room.h + pixel;
}

float lnv_w_text_line_shift_(const LnvUiTextCache_ *tc, uint32_t line, float width)
{
    LnvTextLine ln;
    float part; /* of the room beside the line, how much is at its left */
    if (!lnv_text_layout_line(tc->layout, line, &ln)) return 0.0f;
    switch (tc->align) {
    case 1u: part = 0.5f; break;
    case 2u: part = ln.rtl ? 0.0f : 1.0f; break;
    case 3u: part = 0.0f; break;
    case 4u: part = 1.0f; break;
    default: part = ln.rtl ? 1.0f : 0.0f; break;
    }
    return fmaxf(width - ln.width, 0.0f) * part - ln.x; /* a line that is too long begins at the left, and only that one */
}

void lnv_w_text_shift_rects_(const LnvUiTextCache_ *tc, float width, LnvRect *rects, uint32_t count)
{
    LnvTextLine ln;
    uint32_t line = 0u, i;
    if (!lnv_text_layout_line(tc->layout, 0u, &ln)) return;
    for (i = 0u; i < count; ++i) {
        const float y = rects[i].y + rects[i].h * 0.5f;
        LnvTextLine below;
        while (y > ln.baseline + ln.descent + ln.gap * 0.5f && lnv_text_layout_line(tc->layout, line + 1u, &below)) {
            ln = below;
            line++;
        }
        rects[i].x += lnv_w_text_line_shift_(tc, line, width);
    }
}

float lnv_w_text_line_dx_(const void *user, uint32_t line)
{
    const LnvUiTextIn_ *in = (const LnvUiTextIn_ *)user;
    return lnv_w_text_line_shift_(in->tc, line, in->width);
}

/* `width`: as in lnv_w_text_line_shift_, or less than 0 to leave the lines where the layout has them. */
static void lnv_w_text_draw_(LnvUi *ui, LnvCanvas *canvas, const LnvUiTextCache_ *tc, LnvVec2 origin, LnvRect clip_rect,
                             bool should_clip, LnvColor8 color, LnvColor8 dec_color, float width)
{
    LnvTextEngine *engine;
    uint32_t run_count, i;

    if (canvas == NULL || tc == NULL || tc->layout == NULL || color.a == 0u) return;
    engine = lnv_text_layout_engine(tc->layout);
    if (engine == NULL) return;

    if (should_clip) {
        lnv_uidraw_push_clip_rect_(ui, canvas, clip_rect);
    }

    run_count = lnv_text_layout_run_count(tc->layout);
    for (i = 0u; i < run_count; ++i) {
        LnvGlyphRun run;
        if (lnv_text_layout_run(tc->layout, i, &run)) {
            const float shift = width >= 0.0f ? lnv_w_text_line_shift_(tc, run.line, width) : 0.0f;
            run.color = color;
            lnv_canvas_draw_glyph_run(canvas, engine, &run, lnv_vec2(origin.x + shift, origin.y));
        }
    }

    if (lnv_text_layout_decoration_count(tc->layout) > 0u) {
        LnvColor8 dcol = (dec_color.a != 0u) ? dec_color : color;
        LnvUiTextIn_ in;
        in.tc = tc;
        in.width = width;
        if (dec_color.a != 0u) lnv_r2d_canvas_ink_(canvas, NULL);   /* theirs is not that of the text */
        lnv_r2d_draw_text_decorations_(canvas, tc->layout, origin, dcol, width >= 0.0f ? lnv_w_text_line_dx_ : NULL, &in);
    }

    if (should_clip) {
        lnv_canvas_pop(canvas);
    }
}

void lnv_w_text_cache_draw_(LnvUi *ui, LnvCanvas *canvas, const LnvUiTextCache_ *tc, LnvVec2 origin,
                            LnvRect clip_rect, bool should_clip, LnvColor8 color)
{
    lnv_w_text_cache_draw_dec_(ui, canvas, tc, origin, clip_rect, should_clip, color, color);
}

void lnv_w_text_cache_draw_dec_(LnvUi *ui, LnvCanvas *canvas, const LnvUiTextCache_ *tc, LnvVec2 origin,
                                LnvRect clip_rect, bool should_clip, LnvColor8 color, LnvColor8 dec_color)
{
    lnv_w_text_draw_(ui, canvas, tc, origin, clip_rect, should_clip, color, dec_color, -1.0f);
}

void lnv_w_text_cache_draw_in_(LnvUi *ui, LnvCanvas *canvas, const LnvUiTextCache_ *tc, LnvRect box, LnvColor8 color)
{
    lnv_w_text_cache_draw_in_dec_(ui, canvas, tc, box, color, color);
}

void lnv_w_text_cache_draw_in_dec_(LnvUi *ui, LnvCanvas *canvas, const LnvUiTextCache_ *tc, LnvRect box, LnvColor8 color,
                                   LnvColor8 dec_color)
{
    lnv_w_text_draw_(ui, canvas, tc, lnv_vec2(box.x, box.y), box, lnv_w_text_too_large_(ui, tc, box), color, dec_color,
                     box.w);
}

/* ==== Crisp Vector Icon Renderer ============================================================= */

void lnv_w_draw_icon_(LnvCanvas *canvas, const char *name, LnvRect box, LnvColor8 color)
{
    LnvPaint paint;
    LnvStroke st;
    float x = box.x;
    float y = box.y;
    float s = fminf(box.w, box.h);
    float sw;

    if (canvas == NULL || name == NULL || name[0] == '\0' || s <= 0.5f || color.a == 0u) return;
    paint = lnv_paint_solid(color);
    sw = fmaxf(1.25f, s * 0.1f);
    memset(&st, 0, sizeof(st));
    st.width = sw;
    st.align = LNV_STROKE_CENTER;
    st.cap = LNV_STROKE_CAP_ROUND;
    st.join = LNV_STROKE_JOIN_ROUND;

    if (strcmp(name, "close") == 0 || strcmp(name, "x") == 0) {
        float m = s * 0.22f;
        lnv_canvas_stroke_line(canvas, lnv_vec2(x + m, y + m), lnv_vec2(x + s - m, y + s - m), &st, &paint);
        lnv_canvas_stroke_line(canvas, lnv_vec2(x + s - m, y + m), lnv_vec2(x + m, y + s - m), &st, &paint);
    } else if (strcmp(name, "minimize") == 0 || strcmp(name, "minus") == 0) {
        float m = s * 0.2f;
        float cy = y + s * 0.5f;
        lnv_canvas_stroke_line(canvas, lnv_vec2(x + m, cy), lnv_vec2(x + s - m, cy), &st, &paint);
    } else if (strcmp(name, "maximize") == 0) {
        float m = s * 0.2f;
        st.align = LNV_STROKE_INSIDE;
        lnv_canvas_stroke_rect(canvas, lnv_rect(x + m, y + m, s - 2.0f * m, s - 2.0f * m), &st, &paint);
    } else if (strcmp(name, "restore") == 0) {
        float m = s * 0.18f;
        float w = s * 0.5f;
        st.align = LNV_STROKE_INSIDE;
        lnv_canvas_stroke_rect(canvas, lnv_rect(x + m, y + s - m - w, w, w), &st, &paint);
        lnv_canvas_stroke_line(canvas, lnv_vec2(x + m + s * 0.14f, y + m), lnv_vec2(x + s - m, y + m), &st, &paint);
        lnv_canvas_stroke_line(canvas, lnv_vec2(x + s - m, y + m), lnv_vec2(x + s - m, y + s - m - s * 0.14f), &st, &paint);
    } else if (strcmp(name, "plus") == 0 || strcmp(name, "add") == 0) {
        float m = s * 0.2f;
        float cx = x + s * 0.5f;
        float cy = y + s * 0.5f;
        lnv_canvas_stroke_line(canvas, lnv_vec2(x + m, cy), lnv_vec2(x + s - m, cy), &st, &paint);
        lnv_canvas_stroke_line(canvas, lnv_vec2(cx, y + m), lnv_vec2(cx, y + s - m), &st, &paint);
    } else if (strcmp(name, "check") == 0) {
        LnvVec2 p0 = lnv_vec2(x + s * 0.18f, y + s * 0.52f);
        LnvVec2 p1 = lnv_vec2(x + s * 0.42f, y + s * 0.76f);
        LnvVec2 p2 = lnv_vec2(x + s * 0.84f, y + s * 0.26f);
        lnv_canvas_stroke_line(canvas, p0, p1, &st, &paint);
        lnv_canvas_stroke_line(canvas, p1, p2, &st, &paint);
    } else if (strcmp(name, "chevron-down") == 0) {
        LnvVec2 p0 = lnv_vec2(x + s * 0.22f, y + s * 0.36f);
        LnvVec2 p1 = lnv_vec2(x + s * 0.50f, y + s * 0.66f);
        LnvVec2 p2 = lnv_vec2(x + s * 0.78f, y + s * 0.36f);
        lnv_canvas_stroke_line(canvas, p0, p1, &st, &paint);
        lnv_canvas_stroke_line(canvas, p1, p2, &st, &paint);
    } else if (strcmp(name, "chevron-up") == 0) {
        LnvVec2 p0 = lnv_vec2(x + s * 0.22f, y + s * 0.64f);
        LnvVec2 p1 = lnv_vec2(x + s * 0.50f, y + s * 0.34f);
        LnvVec2 p2 = lnv_vec2(x + s * 0.78f, y + s * 0.64f);
        lnv_canvas_stroke_line(canvas, p0, p1, &st, &paint);
        lnv_canvas_stroke_line(canvas, p1, p2, &st, &paint);
    } else if (strcmp(name, "chevron-right") == 0) {
        LnvVec2 p0 = lnv_vec2(x + s * 0.36f, y + s * 0.22f);
        LnvVec2 p1 = lnv_vec2(x + s * 0.66f, y + s * 0.50f);
        LnvVec2 p2 = lnv_vec2(x + s * 0.36f, y + s * 0.78f);
        lnv_canvas_stroke_line(canvas, p0, p1, &st, &paint);
        lnv_canvas_stroke_line(canvas, p1, p2, &st, &paint);
    } else if (strcmp(name, "chevron-left") == 0) {
        LnvVec2 p0 = lnv_vec2(x + s * 0.64f, y + s * 0.22f);
        LnvVec2 p1 = lnv_vec2(x + s * 0.34f, y + s * 0.50f);
        LnvVec2 p2 = lnv_vec2(x + s * 0.64f, y + s * 0.78f);
        lnv_canvas_stroke_line(canvas, p0, p1, &st, &paint);
        lnv_canvas_stroke_line(canvas, p1, p2, &st, &paint);
    } else if (strcmp(name, "more-horizontal") == 0) {
        float d = fmaxf(1.8f, s * 0.16f);
        float cy = y + s * 0.5f;
        lnv_canvas_fill_ellipse(canvas, lnv_rect(x + s * 0.20f - d * 0.5f, cy - d * 0.5f, d, d), &paint);
        lnv_canvas_fill_ellipse(canvas, lnv_rect(x + s * 0.50f - d * 0.5f, cy - d * 0.5f, d, d), &paint);
        lnv_canvas_fill_ellipse(canvas, lnv_rect(x + s * 0.80f - d * 0.5f, cy - d * 0.5f, d, d), &paint);
    } else if (strcmp(name, "pin") == 0) {
        lnv_canvas_stroke_line(canvas, lnv_vec2(x + s * 0.30f, y + s * 0.16f),
                               lnv_vec2(x + s * 0.70f, y + s * 0.16f), &st, &paint);
        lnv_canvas_stroke_line(canvas, lnv_vec2(x + s * 0.38f, y + s * 0.16f),
                               lnv_vec2(x + s * 0.34f, y + s * 0.50f), &st, &paint);
        lnv_canvas_stroke_line(canvas, lnv_vec2(x + s * 0.62f, y + s * 0.16f),
                               lnv_vec2(x + s * 0.66f, y + s * 0.50f), &st, &paint);
        lnv_canvas_stroke_line(canvas, lnv_vec2(x + s * 0.22f, y + s * 0.50f),
                               lnv_vec2(x + s * 0.78f, y + s * 0.50f), &st, &paint);
        lnv_canvas_stroke_line(canvas, lnv_vec2(x + s * 0.50f, y + s * 0.50f),
                               lnv_vec2(x + s * 0.50f, y + s * 0.88f), &st, &paint);
    } else if (strcmp(name, "search") == 0) {
        float r = s * 0.28f;
        float cx = x + s * 0.44f;
        float cy = y + s * 0.44f;
        lnv_canvas_stroke_ellipse(canvas, lnv_rect(cx - r, cy - r, r * 2.0f, r * 2.0f), &st, &paint);
        lnv_canvas_stroke_line(canvas, lnv_vec2(cx + r * 0.72f, cy + r * 0.72f),
                               lnv_vec2(x + s * 0.84f, y + s * 0.84f), &st, &paint);
    } else if (strcmp(name, "info") == 0 || strcmp(name, "warning") == 0 || strcmp(name, "error") == 0) {
        float m = s * 0.14f;
        float cx = x + s * 0.5f;
        lnv_canvas_stroke_ellipse(canvas, lnv_rect(x + m, y + m, s - 2.0f * m, s - 2.0f * m), &st, &paint);
        if (strcmp(name, "info") == 0) {
            lnv_canvas_fill_ellipse(canvas, lnv_rect(cx - sw * 0.6f, y + s * 0.28f, sw * 1.2f, sw * 1.2f), &paint);
            lnv_canvas_stroke_line(canvas, lnv_vec2(cx, y + s * 0.46f), lnv_vec2(cx, y + s * 0.72f), &st, &paint);
        } else {
            lnv_canvas_stroke_line(canvas, lnv_vec2(cx, y + s * 0.28f), lnv_vec2(cx, y + s * 0.56f), &st, &paint);
            lnv_canvas_fill_ellipse(canvas, lnv_rect(cx - sw * 0.6f, y + s * 0.66f, sw * 1.2f, sw * 1.2f), &paint);
        }
    } else if (strcmp(name, "settings") == 0) {
        float m1 = s * 0.20f;
        float m2 = s * 0.38f;
        lnv_canvas_stroke_ellipse(canvas, lnv_rect(x + m1, y + m1, s - 2.0f * m1, s - 2.0f * m1), &st, &paint);
        lnv_canvas_stroke_ellipse(canvas, lnv_rect(x + m2, y + m2, s - 2.0f * m2, s - 2.0f * m2), &st, &paint);
    } else if (strcmp(name, "grid") == 0 || strcmp(name, "overview") == 0) {
        float m = s * 0.14f;
        float g = s * 0.10f;
        float cw = (s - 2.0f * m - g) * 0.5f;
        LnvCornerRadii cr = lnv_corner_radii(s * 0.08f);
        st.align = LNV_STROKE_INSIDE;
        lnv_canvas_stroke_rounded_rect(canvas, lnv_rect(x + m, y + m, cw, cw), cr, &st, &paint);
        lnv_canvas_stroke_rounded_rect(canvas, lnv_rect(x + m + cw + g, y + m, cw, cw), cr, &st, &paint);
        lnv_canvas_stroke_rounded_rect(canvas, lnv_rect(x + m, y + m + cw + g, cw, cw), cr, &st, &paint);
        lnv_canvas_stroke_rounded_rect(canvas, lnv_rect(x + m + cw + g, y + m + cw + g, cw, cw), cr, &st, &paint);
    } else if (strcmp(name, "buttons") == 0) {
        float m = s * 0.12f;
        st.align = LNV_STROKE_INSIDE;
        lnv_canvas_stroke_rounded_rect(canvas, lnv_rect(x + m, y + s * 0.26f, s - 2.0f * m, s * 0.48f),
                                       lnv_corner_radii(s * 0.22f), &st, &paint);
        lnv_canvas_stroke_line(canvas, lnv_vec2(x + s * 0.34f, y + s * 0.50f),
                               lnv_vec2(x + s * 0.66f, y + s * 0.50f), &st, &paint);
    } else if (strcmp(name, "selection") == 0) {
        float m = s * 0.14f;
        st.align = LNV_STROKE_INSIDE;
        lnv_canvas_stroke_rounded_rect(canvas, lnv_rect(x + m, y + m, s - 2.0f * m, s - 2.0f * m),
                                       lnv_corner_radii(s * 0.14f), &st, &paint);
        st.align = LNV_STROKE_CENTER;
        lnv_canvas_stroke_line(canvas, lnv_vec2(x + s * 0.30f, y + s * 0.52f),
                               lnv_vec2(x + s * 0.45f, y + s * 0.68f), &st, &paint);
        lnv_canvas_stroke_line(canvas, lnv_vec2(x + s * 0.45f, y + s * 0.68f),
                               lnv_vec2(x + s * 0.72f, y + s * 0.34f), &st, &paint);
    } else if (strcmp(name, "sliders") == 0) {
        float y0 = y + s * 0.32f;
        float y1 = y + s * 0.68f;
        float r = s * 0.11f;
        lnv_canvas_stroke_line(canvas, lnv_vec2(x + s * 0.14f, y0), lnv_vec2(x + s * 0.86f, y0), &st, &paint);
        lnv_canvas_stroke_line(canvas, lnv_vec2(x + s * 0.14f, y1), lnv_vec2(x + s * 0.86f, y1), &st, &paint);
        lnv_canvas_fill_ellipse(canvas, lnv_rect(x + s * 0.62f - r, y0 - r, r * 2.0f, r * 2.0f), &paint);
        lnv_canvas_fill_ellipse(canvas, lnv_rect(x + s * 0.36f - r, y1 - r, r * 2.0f, r * 2.0f), &paint);
    } else if (strcmp(name, "input") == 0) {
        float m = s * 0.12f;
        st.align = LNV_STROKE_INSIDE;
        lnv_canvas_stroke_rounded_rect(canvas, lnv_rect(x + m, y + s * 0.24f, s - 2.0f * m, s * 0.52f),
                                       lnv_corner_radii(s * 0.12f), &st, &paint);
        st.align = LNV_STROKE_CENTER;
        lnv_canvas_stroke_line(canvas, lnv_vec2(x + s * 0.36f, y + s * 0.36f),
                               lnv_vec2(x + s * 0.36f, y + s * 0.64f), &st, &paint);
    } else if (strcmp(name, "image") == 0) {
        float m = s * 0.14f;
        st.align = LNV_STROKE_INSIDE;
        lnv_canvas_stroke_rounded_rect(canvas, lnv_rect(x + m, y + m, s - 2.0f * m, s - 2.0f * m),
                                       lnv_corner_radii(s * 0.12f), &st, &paint);
        st.align = LNV_STROKE_CENTER;
        lnv_canvas_fill_ellipse(canvas, lnv_rect(x + s * 0.28f, y + s * 0.28f, s * 0.14f, s * 0.14f), &paint);
        lnv_canvas_stroke_line(canvas, lnv_vec2(x + s * 0.22f, y + s * 0.74f),
                               lnv_vec2(x + s * 0.48f, y + s * 0.50f), &st, &paint);
        lnv_canvas_stroke_line(canvas, lnv_vec2(x + s * 0.48f, y + s * 0.50f),
                               lnv_vec2(x + s * 0.78f, y + s * 0.74f), &st, &paint);
    } else if (strcmp(name, "type") == 0) {
        lnv_canvas_stroke_line(canvas, lnv_vec2(x + s * 0.20f, y + s * 0.22f),
                               lnv_vec2(x + s * 0.80f, y + s * 0.22f), &st, &paint);
        lnv_canvas_stroke_line(canvas, lnv_vec2(x + s * 0.50f, y + s * 0.22f),
                               lnv_vec2(x + s * 0.50f, y + s * 0.80f), &st, &paint);
        lnv_canvas_stroke_line(canvas, lnv_vec2(x + s * 0.36f, y + s * 0.80f),
                               lnv_vec2(x + s * 0.64f, y + s * 0.80f), &st, &paint);
    } else if (strcmp(name, "palette") == 0) {
        float m = s * 0.14f;
        lnv_canvas_stroke_ellipse(canvas, lnv_rect(x + m, y + m, s - 2.0f * m, s - 2.0f * m), &st, &paint);
        lnv_canvas_stroke_line(canvas, lnv_vec2(x + s * 0.50f, y + m),
                               lnv_vec2(x + s * 0.50f, y + s - m), &st, &paint);
        lnv_canvas_fill_ellipse(canvas, lnv_rect(x + s * 0.28f, y + s * 0.42f, s * 0.14f, s * 0.14f), &paint);
    } else if (strcmp(name, "list") == 0) {
        float ys[3] = {0.26f, 0.50f, 0.74f};
        int li;
        for (li = 0; li < 3; ++li) {
            float ly = y + s * ys[li];
            lnv_canvas_fill_ellipse(canvas, lnv_rect(x + s * 0.14f, ly - sw * 0.65f, sw * 1.3f, sw * 1.3f), &paint);
            lnv_canvas_stroke_line(canvas, lnv_vec2(x + s * 0.34f, ly), lnv_vec2(x + s * 0.84f, ly), &st, &paint);
        }
    } else if (strcmp(name, "layers") == 0) {
        lnv_canvas_stroke_line(canvas, lnv_vec2(x + s * 0.50f, y + s * 0.18f),
                               lnv_vec2(x + s * 0.84f, y + s * 0.38f), &st, &paint);
        lnv_canvas_stroke_line(canvas, lnv_vec2(x + s * 0.84f, y + s * 0.38f),
                               lnv_vec2(x + s * 0.50f, y + s * 0.58f), &st, &paint);
        lnv_canvas_stroke_line(canvas, lnv_vec2(x + s * 0.50f, y + s * 0.58f),
                               lnv_vec2(x + s * 0.16f, y + s * 0.38f), &st, &paint);
        lnv_canvas_stroke_line(canvas, lnv_vec2(x + s * 0.16f, y + s * 0.38f),
                               lnv_vec2(x + s * 0.50f, y + s * 0.18f), &st, &paint);
        lnv_canvas_stroke_line(canvas, lnv_vec2(x + s * 0.18f, y + s * 0.62f),
                               lnv_vec2(x + s * 0.50f, y + s * 0.80f), &st, &paint);
        lnv_canvas_stroke_line(canvas, lnv_vec2(x + s * 0.50f, y + s * 0.80f),
                               lnv_vec2(x + s * 0.82f, y + s * 0.62f), &st, &paint);
    } else if (strcmp(name, "code") == 0) {
        lnv_canvas_stroke_line(canvas, lnv_vec2(x + s * 0.36f, y + s * 0.28f),
                               lnv_vec2(x + s * 0.16f, y + s * 0.50f), &st, &paint);
        lnv_canvas_stroke_line(canvas, lnv_vec2(x + s * 0.16f, y + s * 0.50f),
                               lnv_vec2(x + s * 0.36f, y + s * 0.72f), &st, &paint);
        lnv_canvas_stroke_line(canvas, lnv_vec2(x + s * 0.64f, y + s * 0.28f),
                               lnv_vec2(x + s * 0.84f, y + s * 0.50f), &st, &paint);
        lnv_canvas_stroke_line(canvas, lnv_vec2(x + s * 0.84f, y + s * 0.50f),
                               lnv_vec2(x + s * 0.64f, y + s * 0.72f), &st, &paint);
        lnv_canvas_stroke_line(canvas, lnv_vec2(x + s * 0.56f, y + s * 0.24f),
                               lnv_vec2(x + s * 0.44f, y + s * 0.76f), &st, &paint);
    } else {
        /* Fallback glyph for any custom iconName: crisp rounded square outline. */
        float m = s * 0.20f;
        st.align = LNV_STROKE_INSIDE;
        lnv_canvas_stroke_rounded_rect(canvas, lnv_rect(x + m, y + m, s - 2.0f * m, s - 2.0f * m),
                                       lnv_corner_radii(s * 0.16f), &st, &paint);
    }
}

static int lnv_w_hex_digit_(char c)
{
    if (c >= '0' && c <= '9') return (int)(c - '0');
    if (c >= 'a' && c <= 'f') return 10 + (int)(c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (int)(c - 'A');
    return -1;
}

bool lnv_w_parse_hex_color_(const char *s, size_t len, LnvColor8 *out)
{
    uint8_t d[8];
    size_t i;
    if (s == NULL || out == NULL) return false;
    if (len > 0u && s[0] == '#') {
        s++;
        len--;
    }
    if (len != 3u && len != 6u && len != 8u) return false;
    for (i = 0u; i < len; ++i) {
        int v = lnv_w_hex_digit_(s[i]);
        if (v < 0) return false;
        d[i] = (uint8_t)v;
    }
    if (len == 3u) {
        out->r = (uint8_t)(d[0] * 17u);
        out->g = (uint8_t)(d[1] * 17u);
        out->b = (uint8_t)(d[2] * 17u);
        out->a = 255u;
    } else if (len == 6u) {
        out->r = (uint8_t)((d[0] << 4) | d[1]);
        out->g = (uint8_t)((d[2] << 4) | d[3]);
        out->b = (uint8_t)((d[4] << 4) | d[5]);
        out->a = 255u;
    } else {
        out->r = (uint8_t)((d[0] << 4) | d[1]);
        out->g = (uint8_t)((d[2] << 4) | d[3]);
        out->b = (uint8_t)((d[4] << 4) | d[5]);
        out->a = (uint8_t)((d[6] << 4) | d[7]);
    }
    return true;
}

uint32_t lnv_w_cp_lower_(uint32_t cp)
{
    if (cp >= 0x0041u && cp <= 0x005Au) return cp + 0x20u; /* ASCII A-Z */
    if (cp < 0x00C0u) return cp;
    if ((cp >= 0x00C0u && cp <= 0x00D6u) || (cp >= 0x00D8u && cp <= 0x00DEu)) return cp + 0x20u; /* Latin-1 */
    if (cp <= 0x017Fu) { /* Latin Extended-A */
        if (cp == 0x0130u) return 0x0069u;
        if (cp == 0x0178u) return 0x00FFu;
        if ((cp >= 0x0100u && cp <= 0x012Eu && (cp & 1u) == 0u) ||
            (cp >= 0x0132u && cp <= 0x0136u && (cp & 1u) == 0u) ||
            (cp >= 0x0139u && cp <= 0x0147u && (cp & 1u) == 1u) ||
            (cp >= 0x014Au && cp <= 0x0176u && (cp & 1u) == 0u) ||
            (cp >= 0x0179u && cp <= 0x017Du && (cp & 1u) == 1u)) {
            return cp + 1u;
        }
        return cp;
    }
    if (cp >= 0x0386u && cp <= 0x03C2u) { /* Greek and Coptic */
        if (cp == 0x0386u) return 0x03ACu;
        if (cp >= 0x0388u && cp <= 0x038Au) return cp + 0x25u;
        if (cp == 0x038Cu) return 0x03CCu;
        if (cp >= 0x038Eu && cp <= 0x038Fu) return cp + 0x3Fu;
        if ((cp >= 0x0391u && cp <= 0x03A1u) || (cp >= 0x03A3u && cp <= 0x03ABu)) return cp + 0x20u;
        if (cp == 0x03C2u) return 0x03C3u;
        return cp;
    }
    if (cp >= 0x0400u && cp <= 0x052Fu) { /* Cyrillic */
        if (cp <= 0x040Fu) return cp + 0x50u;
        if (cp >= 0x0410u && cp <= 0x042Fu) return cp + 0x20u;
        if ((cp >= 0x0460u && cp <= 0x0480u && (cp & 1u) == 0u) ||
            (cp >= 0x048Au && cp <= 0x04BEu && (cp & 1u) == 0u) ||
            (cp >= 0x04C1u && cp <= 0x04CDu && (cp & 1u) == 1u) ||
            (cp >= 0x04D0u && cp <= 0x052Eu && (cp & 1u) == 0u)) {
            return cp + 1u;
        }
        return cp;
    }
    if (cp >= 0x0531u && cp <= 0x0556u) return cp + 0x30u; /* Armenian */
    if (cp >= 0xFF21u && cp <= 0xFF3Au) return cp + 0x20u; /* Fullwidth Latin */
    return cp;
}

size_t lnv_w_parse_mnemonic_(const char *src, size_t src_len, char *dst, size_t dst_cap, LnvUiMnemonicInfo_ *out_info)
{
    LnvUiMnemonicInfo_ info;
    size_t i = 0u, out = 0u;
    bool truncated = false;
    bool next_is_mnem = false;

    memset(&info, 0, sizeof(info));
    if (dst != NULL && dst_cap == 0u) dst = NULL;
    if (src == NULL || src_len == 0u) {
        if (dst != NULL) dst[0] = '\0';
        if (out_info != NULL) *out_info = info;
        return 0u;
    }
    while (i < src_len) {
        size_t next_i;
        uint32_t cp;
        size_t cp_len;
        /* No letter behind it, so it marks none: "Save & Exit" stays as it is. */
        const bool plain_amp = src[i] == '&' && (i + 1u >= src_len || (unsigned char)src[i + 1u] <= 0x20u);
        if (src[i] == '&' && !plain_amp) {
            info.has_amp = true;
            if (i + 1u < src_len && src[i + 1u] == '&') {
                if (info.first_cp == 0u) info.first_cp = (uint32_t)'&';
                if (dst != NULL) {
                    if (out + 1u >= dst_cap) {
                        truncated = true;
                        break;
                    }
                    dst[out] = '&';
                }
                out++;
                i += 2u;
                next_is_mnem = false;
                continue;
            }
            /* Single '&' marks a mnemonic prefix: drop '&' and capture the codepoint behind it. */
            if (info.mnemonic == 0u) next_is_mnem = true;
            i++;
            continue;
        }
        next_i = i;
        cp = lnv_utf8_decode(src, src_len, &next_i);
        cp_len = next_i > i ? (next_i - i) : 1u;
        if (next_is_mnem) {
            next_is_mnem = false;
            if (cp > 0x20u && cp != 0x7Fu) {
                info.mnemonic = lnv_w_cp_lower_(cp);
                info.mnem_byte_start = out;
                info.mnem_byte_len = cp_len;
            }
        }
        if (info.first_cp == 0u && cp != 0u) {
            info.first_cp = lnv_w_cp_lower_(cp);
        }
        if (dst != NULL) {
            if (out + cp_len >= dst_cap) {
                truncated = true;
                break;
            }
            memcpy(dst + out, src + i, cp_len);
        }
        out += cp_len;
        i += cp_len;
    }
    if (dst != NULL) {
        if (truncated && dst_cap >= 4u) {
            /* Back up to codepoint boundary so appending UTF-8 ellipsis (3 bytes) never overflows or splits. */
            while (out + 4u > dst_cap && out > 0u) {
                out--;
                while (out > 0u && (((unsigned char)dst[out]) & 0xC0u) == 0x80u) {
                    out--;
                }
            }
            if (out + 4u <= dst_cap) {
                dst[out++] = (char)0xE2u;
                dst[out++] = (char)0x80u;
                dst[out++] = (char)0xA6u;
            }
        }
        dst[out] = '\0';
        if (info.mnem_byte_len > 0u && info.mnem_byte_start + info.mnem_byte_len > out) {
            info.mnem_byte_start = 0u;
            info.mnem_byte_len = 0u;
        }
    }
    if (out_info != NULL) *out_info = info;
    return out;
}

void lnv_w_draw_mnemonic_underline_(const LnvUi *ui, LnvNode node, LnvCanvas *canvas, const LnvUiTextCache_ *tc,
                                    LnvVec2 origin, LnvRect clip_rect, size_t byte_start, size_t byte_len,
                                    LnvColor8 color)
{
    LnvRect mrects[2];
    uint32_t mc;
    float ux, uw, clip_r, scale;
    LnvPaint p_mnem;
    if (canvas == NULL || tc == NULL || tc->layout == NULL || byte_len == 0u) return;
    mc = lnv_text_layout_selection_rects(tc->layout, byte_start, byte_start + byte_len, mrects, 2u);
    if (mc == 0u) return;
    ux = origin.x + mrects[0].x;
    uw = fmaxf(4.0f, mrects[0].w);
    clip_r = clip_rect.x + clip_rect.w;
    if (ux < clip_rect.x) {
        uw -= (clip_rect.x - ux);
        ux = clip_rect.x;
    }
    if (ux + uw > clip_r) uw = clip_r - ux;
    if (uw <= 0.0f) return;
    scale = lnv_ui_effective_content_scale_(ui, node);
    p_mnem = lnv_paint_solid(color);
    lnv_canvas_fill_rect(canvas, lnv_w_snap_hrule_(ux, origin.y + tc->measured_h - 1.0f, uw, 1.0f, scale), &p_mnem);
}

size_t lnv_w_escape_mnemonic_(const char *src, size_t src_len, char *dst, size_t dst_cap)
{
    size_t i = 0u, out = 0u;
    if (dst == NULL || dst_cap == 0u) return 0u;
    while (src != NULL && i < src_len) {
        size_t next_i = i, len;
        (void)lnv_utf8_decode(src, src_len, &next_i);
        len = next_i > i ? next_i - i : 1u;
        if (out + len + (src[i] == '&' ? 1u : 0u) >= dst_cap) break;
        if (src[i] == '&') dst[out++] = '&';
        memcpy(dst + out, src + i, len);
        out += len;
        i += len;
    }
    dst[out] = '\0';
    return out;
}

size_t lnv_w_strip_mnemonic_(const char *src, size_t src_len, char *dst, size_t dst_cap)
{
    if (dst == NULL || dst_cap == 0u) return 0u;
    return lnv_w_parse_mnemonic_(src, src_len, dst, dst_cap, NULL);
}
