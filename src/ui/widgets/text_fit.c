/*
 * Lunivect UI - Text.fitMode (RFC-0038 §2.3): the largest font size with which the text fits its box.
 * SPDX-License-Identifier: MIT
 */
#include "widget_common.h"

#include <math.h>
#include <string.h>

#define LNV_WTF_EPS_ 1e-3f

/* Lays the text out with `font_size`, not cut off, in lines of `width`. Whether it fits `box`. */
static bool lnv_wtf_try_(LnvUi *ui, const LnvUiNode_ *n, LnvUiTextFit_ *f, const LnvUiTextCache_ *wanted,
                         float font_size, float width, uint8_t overflow, uint32_t max_lines)
{
    LnvUiTextParams_ tp;
    memset(&tp, 0, sizeof(tp));
    tp.text = lnv_uival_str_cstr_(&ui->strings, wanted->text_str_id, &tp.text_len);
    tp.font_size = font_size;
    tp.max_width = width;
    tp.keep_width = true;
    tp.align = wanted->align;
    tp.wrap = wanted->wrap;
    tp.line_height = wanted->line_height;
    tp.overflow = overflow;
    tp.decoration = wanted->decoration;
    tp.decoration_style = wanted->decoration_style;
    tp.max_lines = max_lines;
    (void)lnv_w_text_cache_measure_(ui, n, &f->shown, &tp);
    if (f->shown.out_of_memory) {
        f->out_of_memory = true;
        f->shown.valid = false;
        return false;
    }
    if (f->shown.measured_w > width + LNV_WTF_EPS_) return false;
    return f->mode == LNV_PROP_FIT_MODE_WIDTH ||
           (!f->shown.truncated && f->shown.measured_h <= f->box.y + LNV_WTF_EPS_);
}

/* How many lines of the layout are in the box as a whole; one at least. */
static uint32_t lnv_wtf_whole_lines_(const LnvUiTextFit_ *f)
{
    LnvTextLine ln;
    uint32_t count = 0u;
    while (lnv_text_layout_line(f->shown.layout, count, &ln) &&
           ln.baseline + ln.descent + ln.gap * 0.5f <= f->box.y + LNV_WTF_EPS_) {
        count++;
    }
    return count > 0u ? count : 1u;
}

/* The search: sizes are multiples of half a DIP. Where it begins and what it tries next depends on nothing but the text
 * and the box, so the same box gives the same size, whatever the box was before. */
static float lnv_wtf_search_(LnvUi *ui, const LnvUiNode_ *n, LnvUiTextFit_ *f, const LnvUiTextCache_ *wanted)
{
    const float base = wanted->font_size;
    const int32_t first = (int32_t)ceilf(fminf(f->min_size, 1e8f) * 2.0f);
    const int32_t end = (int32_t)ceilf(fminf(base, 1e8f) * 2.0f);
    int32_t good = first - 1, bad = end; /* the largest that is known to fit, the smallest that is known not to */
    int32_t k, step, tried = -1; /* step: how far to go on from a good guess; 0: halve what is left */
    bool up = false, up_before = false;
    float guess;
    if (first >= end) return base;
    /* The width of a line grows with the size, the height of wrapped text about with its square. */
    if (f->mode == LNV_PROP_FIT_MODE_WIDTH) guess = f->box.x / wanted->measured_w;
    else guess = sqrtf(fminf(1.0f, f->box.y / f->shown.measured_h)); /* laid out with `base` by the caller */
    step = guess >= 0.0f && guess < 1.0f ? 1 : 0;
    k = step != 0 ? (int32_t)fminf(guess * base * 2.0f, (float)end) : good + (bad - good) / 2;
    while (bad - good > 1) {
        if (k <= good) k = good + 1;
        if (k >= bad) k = bad - 1;
        up = lnv_wtf_try_(ui, n, f, wanted, (float)k * 0.5f, f->box.x, 0u, wanted->max_lines);
        if (f->out_of_memory) return base;
        if (up) good = k;
        else bad = k;
        if ((tried >= 0 && up != up_before) || step > 4) step = 0; /* found between the two, or no good guess after all */
        k = step == 0 ? good + (bad - good) / 2 : (up ? k + step : k - step);
        step *= 2;
        tried = up ? good : bad;
        up_before = up;
    }
    f->fits = good >= first;
    if (!f->fits) good = first;
    if (tried != good) (void)lnv_wtf_try_(ui, n, f, wanted, (float)good * 0.5f, f->box.x, 0u, wanted->max_lines);
    return (float)good * 0.5f;
}

static bool lnv_wtf_unchanged_(const LnvUiTextFit_ *f, const LnvUiTextFit_ *now, const LnvUiTextCache_ *wanted)
{
    const LnvUiTextCache_ *s = &f->shown;
    return f->valid && f->base_size == wanted->font_size && f->max_lines == wanted->max_lines &&
           f->laid_mode == f->mode && f->laid_overflow == f->overflow &&
           f->box.x == now->box.x && f->box.y == now->box.y && f->own_width == now->own_width &&
           /* A smaller or larger limit matters only to a size that is below it or stopped at it. */
           (f->min_size == now->min_size || (f->fits && (s->font_size >= now->min_size || s->font_size == f->base_size))) &&
           s->text_str_id == wanted->text_str_id && s->family_str_id == wanted->family_str_id &&
           s->lang_str_id == wanted->lang_str_id && s->font_weight == wanted->font_weight &&
           s->font_style == wanted->font_style && s->direction == wanted->direction && s->align == wanted->align &&
           s->wrap == wanted->wrap && s->decoration == wanted->decoration &&
           s->decoration_style == wanted->decoration_style && s->fonts_version == wanted->fonts_version &&
           s->line_height == wanted->line_height && lnv_uitext_key_hit_(s->text_key, wanted->text_key);
}

void lnv_w_text_fit_arrange_(LnvUi *ui, LnvUiNode_ *n, LnvUiTextFit_ *f, const LnvUiTextCache_ *wanted, float min_size,
                             LnvVec2 box, float scale)
{
    const float px = scale > 0.0f ? 1.0f / scale : 1.0f;
    LnvUiTextFit_ now;
    float size = wanted->font_size;
    memset(&now, 0, sizeof(now));
    now.min_size = min_size;
    now.box = box;
    /* A box that the text got because it asked for this size has been rounded to pixels: less than one can be missing. */
    if (f->wanted_fits && wanted->measured_w < box.x + px &&
        (f->mode == LNV_PROP_FIT_MODE_WIDTH || wanted->measured_h < box.y + px)) {
        now.own_width = fmaxf(box.x, wanted->measured_w);
    }
    if (lnv_wtf_unchanged_(f, &now, wanted)) {
        f->min_size = min_size;
        return;
    }
    f->valid = true;
    f->min_size = min_size;
    f->box = box;
    f->own_width = now.own_width;
    f->base_size = wanted->font_size;
    f->max_lines = wanted->max_lines;
    f->laid_mode = f->mode;
    f->laid_overflow = f->overflow;
    f->fits = true;
    f->out_of_memory = false;
    if (!(box.x > 0.0f && box.y > 0.0f)) { /* nothing is drawn, and a width of 0 would mean any width */
        lnv_w_text_cache_fini_(ui, &f->shown);
        f->valid = false;
        f->fits = false;
        return;
    }
    if (f->own_width > 0.0f) {
        f->shown.valid = false; /* the cache takes widths that are nearly the same for the same */
        (void)lnv_wtf_try_(ui, n, f, wanted, size, f->own_width, 0u, wanted->max_lines);
    } else if ((f->mode == LNV_PROP_FIT_MODE_WIDTH && wanted->measured_w > box.x + LNV_WTF_EPS_) ||
               !lnv_wtf_try_(ui, n, f, wanted, size, box.x, 0u, wanted->max_lines)) {
        f->fits = false;
        if (!f->out_of_memory) size = lnv_wtf_search_(ui, n, f, wanted);
        if (!f->out_of_memory && size == wanted->font_size) { /* there is no smaller one */
            (void)lnv_wtf_try_(ui, n, f, wanted, size, box.x, 0u, wanted->max_lines);
        }
    }
    if (!f->out_of_memory && f->overflow != 0u && (!f->fits || f->shown.truncated) && f->shown.layout != NULL) {
        uint32_t lines = wanted->max_lines;
        if (!f->fits && f->mode == LNV_PROP_FIT_MODE_BOTH) lines = lnv_wtf_whole_lines_(f);
        (void)lnv_wtf_try_(ui, n, f, wanted, size, box.x, f->overflow, lines);
    }
    if (f->out_of_memory) {
        f->valid = false;
        ui->layout_error = LNV_ERR_OUT_OF_MEMORY;
        lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_ARRANGE);
    }
}

void lnv_w_text_fit_destroy_(LnvUi *ui, LnvUiTextFit_ *f)
{
    lnv_w_text_cache_fini_(ui, &f->shown);
    lnv_free(ui->alloc, f, sizeof(*f), LNV_ALIGNOF(LnvUiTextFit_));
}
