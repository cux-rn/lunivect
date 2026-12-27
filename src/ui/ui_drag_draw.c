/*
 * Lunivect UI - what is seen of a drag: the highlight, the insertion line and the preview (RFC-0040 §3.4, §4.3).
 * SPDX-License-Identifier: MIT
 */
#include "ui_drag_internal.h"

#include <math.h>
#include <string.h>

#define LNV_UIDRAG_PREVIEW_OPACITY_ 0.85f  /* what is below has to show through */
#define LNV_UIDRAG_PILL_ 18.0f             /* the number of things, and the sign of the action */
#define LNV_UIDRAG_OVERHANG_ 6.0f          /* of the two beyond the corners of the preview */
#define LNV_UIDRAG_FINGER_ 24.0f           /* between a finger and the preview above it */
#define LNV_UIDRAG_STACK_ 4.0f             /* what is seen of a card below another one */
#define LNV_UIDRAG_TEXT_X_ 8.0f            /* from the pointer to the card of dragged text: the line that it would go into is seen */
#define LNV_UIDRAG_TEXT_Y_ 20.0f
#define LNV_UIDRAG_TEXT_W_ 240.0f          /* of that text at the most */
#define LNV_UIDRAG_TEXT_LINES_ 3
#define LNV_UIDRAG_TEXT_BYTES_ 512u        /* fills these lines */
#define LNV_UIDRAG_TEXT_PAD_ 6.0f

typedef struct LnvUiDragPicture_ {
    const LnvUiNode_ *node;      /* NULL: rows of a list, which are LnvUiDrag_.parts */
    uint32_t below;              /* cards that peep out below the row */
    float scale;
    LnvVec2 size;                /* of the preview, scaled */
    LnvVec2 hotspot;             /* in it; negative: beside it */
    float over;                  /* room above it and to the right, for the number */
} LnvUiDragPicture_;

static bool lnv_uidrag_picture_(const LnvUi *ui, const LnvUiDrag_ *d, LnvUiDragPicture_ *out)
{
    const LnvUiNode_ *n;
    float w, h, room, stack;
    if (d->own == NULL || (d->flags & LNV_UI_DRAG_NO_PREVIEW) != 0u) return false;
    out->node = NULL;
    out->below = 0u;
    if (d->preview.id == 0u && (d->own->follows || d->own->by_text)) {
        if (d->parts.count == 0u) return false;
        w = d->parts_size.x;
        h = d->parts_size.y;
        out->below = d->own->shown > 2u ? 2u : d->own->shown > 1u ? 1u : 0u;
    } else {
        n = lnv_ui_get_node_(ui, d->preview.id != 0u ? d->preview : d->own->source);
        if (n == NULL || !n->layout.has_arranged) return false;
        w = n->layout.bounds.w;
        h = n->layout.bounds.h;
        out->node = n;
    }
    if (!(w > 0.0f) || !(h > 0.0f)) return false;
    stack = (float)out->below * LNV_UIDRAG_STACK_;
    w += stack;
    h += stack;
    out->over = d->own->shown > 1u ? LNV_UIDRAG_OVERHANG_ : 0.0f;
    room = LNV_UIDRAG_PREVIEW_MAX_ - out->over;
    out->scale = fminf(1.0f, fminf(room / w, room / h));
    out->size = lnv_vec2(w * out->scale, h * out->scale);
    out->hotspot = lnv_vec2(fmaxf(0.0f, fminf(d->hotspot.x, w)) * out->scale, fmaxf(0.0f, fminf(d->hotspot.y, h)) * out->scale);
    if (d->own->by_text) out->hotspot = lnv_vec2(-LNV_UIDRAG_TEXT_X_, -LNV_UIDRAG_TEXT_Y_);
    return true;
}

/* Styles and layout of `node`, which is not in the tree, as one of `d->own->source`. `size` NULL: as large as it wants to be;
 * `centred`: as high as it wants to be, in the middle of `size`. */
static void lnv_uidrag_layout_node_(LnvUi *ui, const LnvUiDrag_ *d, LnvNode node, const LnvRect *size, bool centred)
{
    LnvViewportId viewport = ui->layout_active_viewport;
    LnvNode root = ui->layout_active_root;
    float scale = ui->layout_active_scale;
    LnvResult error = ui->layout_error;
    LnvConstraints c;
    LnvMeasureResult m;
    LnvUiNode_ *n;
    LnvRect box;
    uint32_t serial = d->serial;
    (void)lnv_uistyle_reconcile_root_(ui, node, d->own->source);
    if (d->serial != serial) return; /* a control has heard of its new style, and has ended the drag */
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL || (n->layout.has_arranged && (n->dirty & (LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE)) == 0u &&
                      (size == NULL || centred || memcmp(&n->layout.bounds, size, sizeof(*size)) == 0))) {
        return;
    }
    memset(&c, 0, sizeof(c));
    c.max_width = c.max_height = LNV_UIDRAG_PREVIEW_MAX_ * 4.0f;
    if (size != NULL) {
        c.min_width = c.max_width = size->w;
        c.min_height = centred ? 0.0f : size->h;
        c.max_height = size->h;
    }
    ui->layout_active_viewport = d->viewport;
    ui->layout_active_root = lnv_ui_viewport_root_(ui, d->viewport);
    ui->layout_active_scale = lnv_ui_effective_content_scale_(ui, d->own->source);
    ui->in_layout_depth++;
    m = lnv_uilay_measure_node_ext_(ui, n, c);
    box = size != NULL ? *size : lnv_rect(0.0f, 0.0f, m.size.x, m.size.y);
    if (centred && m.size.y > 0.0f && m.size.y < box.h) {
        box.y += floorf((box.h - m.size.y) * 0.5f);
        box.h = m.size.y;
    }
    lnv_uilay_arrange_node_ext_(ui, n, box, lnv_vec2(c.max_width, c.max_height));
    ui->in_layout_depth--;
    ui->layout_active_viewport = viewport;
    ui->layout_active_root = root;
    ui->layout_active_scale = scale;
    ui->layout_error = error;
}

/* The beginning of the selected text, in the font of its control. */
static void lnv_uidrag_make_text_(LnvUi *ui, LnvUiDrag_ *d)
{
    const LnvUiNode_ *source = lnv_ui_get_node_(ui, d->own->source), *n;
    const char *text = d->own->text;
    size_t len = d->own->text_len;
    uint32_t serial = d->serial;
    LnvUiRowPart_ part;
    LnvResult r;
    lnv_uidrag_unmake_parts_(ui, d);
    d->parts_made = true;
    if (source == NULL || text == NULL) return;
    for (; len > 0u && (unsigned char)*text <= ' '; ++text) len--; /* empty lines in front of it say nothing */
    if (len > LNV_UIDRAG_TEXT_BYTES_) {
        for (len = LNV_UIDRAG_TEXT_BYTES_; len > 0u && ((unsigned char)text[len] & 0xC0u) == 0x80u; --len) {}
    }
    memset(&part, 0, sizeof(part));
    ui->callback_depth++;
    r = lnv_node_create(ui, LNV_WIDGET_TEXT, &part.node);
    if (r == LNV_OK) {
        r = lnv_node_set_string_n(ui, part.node, LNV_PROP_TEXT, text, len);
        (void)lnv_node_set_int(ui, part.node, LNV_PROP_MAX_LINES, LNV_UIDRAG_TEXT_LINES_);
        (void)lnv_node_set_enum(ui, part.node, LNV_PROP_TEXT_OVERFLOW, LNV_TEXT_OVERFLOW_ELLIPSIS);
        (void)lnv_node_set_length(ui, part.node, LNV_PROP_MAX_WIDTH, lnv_length_dp(LNV_UIDRAG_TEXT_W_));
        /* On a card of its own: the control can have another ground, and a colour for that. */
        (void)lnv_node_set_color(ui, part.node, LNV_PROP_FOREGROUND, lnv_w_theme_color_(ui, source, "color.text", lnv_color8(26u, 29u, 33u, 255u)));
        if (r == LNV_OK) r = lnv_vec_push(&d->parts, &part);
        if (r != LNV_OK) (void)lnv_node_destroy(ui, part.node);
    }
    ui->callback_depth--;
    if (r != LNV_OK) return;
    d->parts_of = d->own->source;
    d->parts_size = lnv_vec2(0.0f, 0.0f);
    lnv_uidrag_layout_node_(ui, d, part.node, NULL, false);
    n = d->serial == serial ? lnv_ui_get_node_(ui, part.node) : NULL;
    if (n == NULL || d->parts.count == 0u) return;
    part.rect = lnv_rect(LNV_UIDRAG_TEXT_PAD_, LNV_UIDRAG_TEXT_PAD_, n->layout.bounds.w, n->layout.bounds.h);
    *LNV_VEC_AT(&d->parts, LnvUiRowPart_, 0u) = part;
    d->parts_size = lnv_vec2(part.rect.w + LNV_UIDRAG_TEXT_PAD_ * 2.0f, part.rect.h + LNV_UIDRAG_TEXT_PAD_ * 2.0f);
}

void lnv_uidrag_layout_preview_(LnvUi *ui, LnvUiDrag_ *d)
{
    const LnvUiNode_ *n;
    uint32_t serial = d->serial;
    size_t i;
    if (d->preview.id == 0u && (d->own->follows || d->own->by_text) && !d->parts_made) {
        if (d->own->by_text) lnv_uidrag_make_text_(ui, d);
        else lnv_uidrag_make_parts_(ui, d);
        if (d->serial != serial) return;
    }
    ui->callback_depth++; /* the nodes stay where they are */
    n = d->preview.id != 0u ? lnv_ui_get_node_(ui, d->preview) : NULL;
    if (n != NULL && n->parent.id == 0u && n->self_handle.id != ui->root.id &&
        (n->flags & (LNV_UI_NODE_FLAG_POPUP_ROOT | LNV_UI_NODE_FLAG_VIEWPORT_ROOT)) == 0u) {
        lnv_uidrag_layout_node_(ui, d, d->preview, NULL, false);
    }
    for (i = 0u; i < d->parts.count; ++i) {
        const LnvUiRowPart_ part = *LNV_VEC_AT(&d->parts, LnvUiRowPart_, i);
        lnv_uidrag_layout_node_(ui, d, part.node, &part.rect, part.centred);
    }
    ui->callback_depth--;
    lnv_ui_flush_deferred_destroys_(ui);
    if (d->serial == serial && d->own->shown > 1u) {
        char digits[12];
        LnvUiTextParams_ p;
        uint32_t left = d->own->shown, at = (uint32_t)sizeof(digits);
        do {
            digits[--at] = (char)('0' + left % 10u);
            left /= 10u;
        } while (left > 0u);
        memset(&p, 0, sizeof(p));
        p.text = digits + at;
        p.text_len = sizeof(digits) - at;
        p.max_width = INFINITY;
        p.max_lines = 1u;
        p.font_size = 11.0f;
        (void)lnv_w_text_cache_measure_(ui, lnv_ui_get_node_(ui, d->own->source), &d->count_text, &p);
    }
}

/* ==== Preview ================================================================================ */

static LnvPaint lnv_uidrag_paint_(const LnvUi *ui, const LnvUiNode_ *n, const char *token, LnvColor8 fallback, float alpha)
{
    return lnv_paint_solid(lnv_w_color_with_alpha_(lnv_w_theme_color_(ui, n, token, fallback), alpha));
}

/* A round sign with a ring in the colour of the ground around it, so that it stands out from any picture. */
static void lnv_uidrag_draw_pill_(const LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas, LnvRect r, const char *token)
{
    LnvPaint ring = lnv_uidrag_paint_(ui, n, "color.surface", lnv_color8(255u, 255u, 255u, 255u), 1.0f);
    LnvPaint fill = lnv_uidrag_paint_(ui, n, token, lnv_color8(37u, 99u, 235u, 255u), 1.0f);
    LnvRect o = lnv_rect(r.x - 1.5f, r.y - 1.5f, r.w + 3.0f, r.h + 3.0f);
    lnv_canvas_fill_rounded_rect(canvas, o, lnv_corner_radii(o.h * 0.5f), &ring);
    lnv_canvas_fill_rounded_rect(canvas, r, lnv_corner_radii(r.h * 0.5f), &fill);
}

/* `n` with its top left corner at `at`, as it is laid out, whatever transform it has: the size and the hotspot of the picture
 * are of that. One that leaves nothing to see cannot be undone, and then there is no need to. */
static void lnv_uidrag_draw_node_(LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas, LnvVec2 at, float scale)
{
    LnvMat3 own, xf = lnv_mat3_translate(-n->layout.bounds.x, -n->layout.bounds.y);
    if (lnv_uidraw_node_xform_(ui, n, &own)) (void)lnv_mat3_invert(own, &xf);
    xf = lnv_mat3_mul(lnv_mat3_translate(at.x, at.y), xf);
    xf = lnv_mat3_mul(lnv_mat3_scale(scale, scale), xf);
    lnv_canvas_push_transform(canvas, &xf);
    lnv_uidraw_node_rec_(ui, canvas, n);
    lnv_canvas_pop(canvas);
}

/* The row that was pressed on a card of its own, and what peeps out of the others below it. */
static void lnv_uidrag_draw_rows_(LnvUi *ui, const LnvUiDrag_ *d, LnvCanvas *canvas, const LnvUiDragPicture_ *pic, bool shadow)
{
    const LnvUiNode_ *list = lnv_ui_get_node_(ui, d->own->source);
    LnvCornerRadii radii;
    LnvPaint ground, edge;
    LnvStroke st;
    LnvRect box;
    uint32_t i;
    size_t k;
    if (list == NULL) return;
    radii = lnv_w_theme_radii_(ui, list, "radius.sm", 4.0f);
    ground = lnv_uidrag_paint_(ui, list, "color.surface", lnv_color8(255u, 255u, 255u, 255u), 1.0f);
    edge = lnv_uidrag_paint_(ui, list, "color.border", lnv_color8(0xD8u, 0xDEu, 0xE8u, 255u), 1.0f);
    memset(&st, 0, sizeof(st));
    st.width = 1.0f;
    st.align = LNV_STROKE_INSIDE;
    for (i = pic->below + 1u; i-- > 0u;) {
        float at = (float)i * LNV_UIDRAG_STACK_ * pic->scale;
        box = lnv_rect(at, at, d->parts_size.x * pic->scale, d->parts_size.y * pic->scale);
        if (shadow && i == pic->below) lnv_uifx_draw_card_ground_(ui, canvas, list, "shadow.3", NULL, box, radii);
        lnv_canvas_fill_rounded_rect(canvas, box, radii, &ground);
        if (i == 0u) {
            lnv_uidraw_push_clip_(ui, canvas, box, radii);
            for (k = 0u; k < d->parts.count; ++k) {
                const LnvUiRowPart_ *part = LNV_VEC_AT(&d->parts, LnvUiRowPart_, k);
                const LnvUiNode_ *n = lnv_ui_get_node_(ui, part->node);
                if (n != NULL && n->layout.has_arranged) {
                    lnv_uidrag_draw_node_(ui, n, canvas, lnv_vec2(n->layout.bounds.x, n->layout.bounds.y), pic->scale);
                }
            }
            lnv_canvas_pop(canvas);
        }
        lnv_canvas_stroke_rounded_rect(canvas, box, radii, &st, &edge);
    }
}

/* The preview with its top left corner at the origin, and the number at its top right one. */
static void lnv_uidrag_draw_picture_(LnvUi *ui, LnvUiDrag_ *d, LnvCanvas *canvas, const LnvUiDragPicture_ *pic, bool shadow)
{
    const LnvUiNode_ *n = pic->node;
    LnvRect box = lnv_rect(0.0f, 0.0f, pic->size.x, pic->size.y);
    float dim = d->head.source_opacity;
    if (n != NULL && n->parent.id != 0u) { /* one of the tree has perhaps no ground of its own; one made for this looks as it should */
        LnvPaint ground = lnv_uidrag_paint_(ui, n, "color.surface", lnv_color8(255u, 255u, 255u, 255u), 1.0f);
        LnvCornerRadii radii = lnv_w_node_radii_(ui, n);
        radii.top_left *= pic->scale;
        radii.top_right *= pic->scale;
        radii.bottom_right *= pic->scale;
        radii.bottom_left *= pic->scale;
        if (shadow) lnv_uifx_draw_card_ground_(ui, canvas, n, "shadow.3", NULL, box, radii);
        lnv_canvas_fill_rounded_rect(canvas, box, radii, &ground);
    }
    d->head.source_opacity = 1.0f; /* the picture of the source, not of what is left of it */
    if (n != NULL) lnv_uidrag_draw_node_(ui, n, canvas, lnv_vec2(0.0f, 0.0f), pic->scale);
    else lnv_uidrag_draw_rows_(ui, d, canvas, pic, shadow);
    d->head.source_opacity = dim;
    if (d->own->shown > 1u) {
        const LnvUiNode_ *source = lnv_ui_get_node_(ui, d->own->source);
        float w = fmaxf(LNV_UIDRAG_PILL_, d->count_text.measured_w + 10.0f);
        LnvRect r = lnv_rect(pic->size.x + LNV_UIDRAG_OVERHANG_ - w, -LNV_UIDRAG_OVERHANG_, w, LNV_UIDRAG_PILL_);
        if (source == NULL) return;
        lnv_uidrag_draw_pill_(ui, source, canvas, r, "color.accent");
        lnv_w_text_cache_draw_(ui, canvas, &d->count_text,
                               lnv_vec2(r.x + (r.w - d->count_text.measured_w) * 0.5f,
                                        r.y + (r.h - d->count_text.measured_h) * 0.5f),
                               r, false, lnv_w_theme_color_(ui, source, "color.accentText", lnv_color8(255u, 255u, 255u, 255u)));
    }
}

/* What letting go would do. */
static void lnv_uidrag_draw_action_(const LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas, LnvVec2 corner, LnvDragAction action)
{
    /* Lines from the centre of the sign: an arrow to the right, and one to the top right. */
    static const float move[3][4] = { { -4.5f, 0.0f, 4.5f, 0.0f }, { 1.0f, -3.5f, 4.5f, 0.0f }, { 1.0f, 3.5f, 4.5f, 0.0f } };
    static const float link[3][4] = { { -3.5f, 3.5f, 3.5f, -3.5f }, { -1.5f, -3.5f, 3.5f, -3.5f }, { 3.5f, -3.5f, 3.5f, 1.5f } };
    LnvRect r = lnv_rect(corner.x + LNV_UIDRAG_OVERHANG_ - LNV_UIDRAG_PILL_, corner.y + LNV_UIDRAG_OVERHANG_ - LNV_UIDRAG_PILL_,
                         LNV_UIDRAG_PILL_, LNV_UIDRAG_PILL_);
    LnvColor8 color = lnv_w_theme_color_(ui, n, "color.accentText", lnv_color8(255u, 255u, 255u, 255u));
    lnv_uidrag_draw_pill_(ui, n, canvas, r, action == LNV_DRAG_ACTION_NONE ? "color.danger" : "color.accent");
    if (action == LNV_DRAG_ACTION_COPY || action == LNV_DRAG_ACTION_NONE) {
        lnv_w_draw_icon_(canvas, action == LNV_DRAG_ACTION_COPY ? "plus" : "minus",
                         lnv_rect(r.x + 2.0f, r.y + 2.0f, r.w - 4.0f, r.h - 4.0f), color);
    } else {
        const float (*lines)[4] = action == LNV_DRAG_ACTION_MOVE ? move : link;
        LnvPaint paint = lnv_paint_solid(color);
        LnvStroke st;
        float cx = r.x + r.w * 0.5f, cy = r.y + r.h * 0.5f;
        int i;
        memset(&st, 0, sizeof(st));
        st.width = 1.5f;
        st.cap = LNV_STROKE_CAP_ROUND;
        for (i = 0; i < 3; ++i) {
            lnv_canvas_stroke_line(canvas, lnv_vec2(cx + lines[i][0], cy + lines[i][1]), lnv_vec2(cx + lines[i][2], cy + lines[i][3]),
                                   &st, &paint);
        }
    }
}

static void lnv_uidrag_draw_preview_(LnvUi *ui, LnvUiDrag_ *d, LnvCanvas *canvas, LnvDragAction action)
{
    const LnvUiNode_ *source = lnv_ui_get_node_(ui, d->own->source);
    LnvUiDragPicture_ pic;
    LnvCanvasLayer layer = lnv_canvas_layer_default();
    LnvMat3 xf;
    LnvVec2 at;
    if (source == NULL || !lnv_uidrag_picture_(ui, d, &pic)) return;
    at = lnv_vec2(d->at.x - pic.hotspot.x, d->at.y - pic.hotspot.y);
    if (d->pointer_type == LNV_POINTER_TOUCH) at.y = d->at.y - LNV_UIDRAG_FINGER_ - pic.size.y;
    xf = lnv_mat3_translate(at.x, at.y);
    lnv_canvas_push_transform(canvas, &xf);
    layer.opacity = LNV_UIDRAG_PREVIEW_OPACITY_;
    layer.bounds = lnv_rect(-32.0f, -32.0f, pic.size.x + 64.0f, pic.size.y + 80.0f); /* with the shadow */
    lnv_canvas_push_layer(canvas, &layer);
    lnv_uidrag_draw_picture_(ui, d, canvas, &pic, true);
    lnv_canvas_pop(canvas);
    if (d->stage != LNV_UIDRAG_HELD_) lnv_uidrag_draw_action_(ui, source, canvas, pic.size, action);
    lnv_canvas_pop(canvas);
}

/* ==== Where it would go ====================================================================== */

/* From the viewport to `n`, inside everything that cuts off its content; the number of things to pop. */
static uint32_t lnv_uidrag_push_to_(LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas)
{
    const LnvUiNode_ *chain[LNV_UI_MAX_DEPTH + 2u];
    uint32_t len = 0u, pushes = 0u;
    while (n != NULL && len < LNV_UI_MAX_DEPTH + 2u) {
        chain[len++] = n;
        n = n->parent.id != 0u ? lnv_ui_get_node_(ui, n->parent) : NULL;
    }
    if (len > 0u && chain[len - 1u]->self_handle.id == ui->root.id && ui->ime_pan_y != 0.0f) {
        LnvMat3 pan = lnv_mat3_translate(0.0f, ui->ime_pan_y);
        lnv_canvas_push_transform(canvas, &pan);
        pushes++;
    }
    while (len-- > 0u) {
        const LnvUiNode_ *c = chain[len];
        const LnvUiClassEntry_ *cls = lnv_uireg_class_by_slot_(ui, c->class_slot);
        const LnvUiClassHooks_ *hooks = cls != NULL ? cls->hooks : NULL;
        LnvRect box = lnv_rect(0.0f, 0.0f, c->layout.bounds.w, c->layout.bounds.h);
        LnvMat3 xf;
        (void)lnv_uidraw_node_xform_(ui, c, &xf);
        lnv_canvas_push_transform(canvas, &xf);
        pushes++;
        if ((c->layout_cache.flags & LNV_UI_HOT_FLAG_CLIP) != 0u || (hooks != NULL && hooks->clips_children)) {
            lnv_uidraw_push_clip_(ui, canvas, box, lnv_w_node_radii_(ui, c));
            pushes++;
        }
        if (len > 0u && hooks != NULL && hooks->child_area != NULL && hooks->child_area(ui, c, &box)) {
            lnv_uidraw_push_clip_rect_(ui, canvas, box);
            pushes++;
        }
    }
    return pushes;
}

LnvRect lnv_uidrag_line_(LnvRect mark, LnvVec2 size, float width, float scale)
{
    bool across = mark.w >= mark.h;
    float at = across ? mark.y + mark.h * 0.5f : mark.x + mark.w * 0.5f;
    at = fmaxf(0.0f, fminf(at - width * 0.5f, (across ? size.y : size.x) - width));
    at = lnv_w_snap_px_(at, scale);
    return across ? lnv_rect(mark.x, at, mark.w, width) : lnv_rect(at, mark.y, width, mark.h);
}

static void lnv_uidrag_draw_mark_(LnvUi *ui, const LnvUiDrag_ *d, const LnvUiDropAsk_ *e, LnvCanvas *canvas)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, e->node);
    float width = 0.0f, scale = lnv_ui_effective_content_scale_(ui, e->node);
    LnvPaint line;
    LnvRect r = e->mark;
    uint32_t pushes;
    LNV_UNUSED(d);
    if (n == NULL || (e->text && e->mark.h <= 0.0f)) return; /* out of view, or in the text that is dragged */
    width = lnv_w_theme_float_(ui, n, "drag.lineWidth", fmaxf(2.0f, lnv_w_theme_float_(ui, n, "focus.ringWidth", 0.0f)));
    line = lnv_uidrag_paint_(ui, n, "drag.lineColor", lnv_w_theme_color_(ui, n, "color.accent", lnv_color8(37u, 99u, 235u, 255u)),
                             1.0f);
    if (!(width > 0.0f) || line.color.a == 0u) return;
    pushes = lnv_uidrag_push_to_(ui, n, canvas);
    if (e->text || e->place.where == LNV_DROP_BEFORE) {
        r = lnv_uidrag_line_(r, lnv_vec2(n->layout.bounds.w, n->layout.bounds.h), width, scale);
        lnv_canvas_fill_rounded_rect(canvas, r, lnv_corner_radii(width * 0.5f), &line);
    } else {
        LnvCornerRadii radii = e->place.where == LNV_DROP_CONTROL ? lnv_w_node_radii_(ui, n)
                                                                   : lnv_w_theme_radii_(ui, n, "radius.sm", 4.0f);
        LnvPaint tint = lnv_paint_solid(lnv_w_color_with_alpha_(line.color, 0.12f));
        LnvStroke st;
        memset(&st, 0, sizeof(st));
        st.width = width;
        st.align = LNV_STROKE_INSIDE;
        lnv_canvas_fill_rounded_rect(canvas, r, radii, &tint);
        lnv_canvas_stroke_rounded_rect(canvas, r, radii, &st, &line);
    }
    while (pushes-- > 0u) lnv_canvas_pop(canvas);
}

void lnv_uidrag_draw_(LnvUi *ui, LnvViewportId viewport, LnvCanvas *canvas)
{
    LnvUiDrag_ *d = lnv_uidrag_get_(ui);
    const LnvUiDropAsk_ *e = NULL;
    size_t i;
    if (d->over && d->over_viewport == viewport && d->target.id != 0u) {
        for (i = 0u; i < d->asks.count && e == NULL; ++i) {
            const LnvUiDropAsk_ *a = LNV_VEC_AT(&d->asks, LnvUiDropAsk_, i);
            if (a->node.id == d->target.id) e = a;
        }
    }
    if (e != NULL && !e->text && e->place.where != LNV_DROP_BEFORE) lnv_uidrag_draw_mark_(ui, d, e, canvas);
    if (d->own != NULL && d->head.has_pointer && d->viewport == viewport) {
        lnv_uidrag_draw_preview_(ui, d, canvas, e != NULL ? e->action : LNV_DRAG_ACTION_NONE);
    }
    if (e != NULL && (e->text || (e->place.where == LNV_DROP_BEFORE && (e->mark.w <= 0.0f || e->mark.h <= 0.0f)))) {
        lnv_uidrag_draw_mark_(ui, d, e, canvas); /* not below the preview */
    }
}

LnvResult lnv_ui_draw_drag_image(LnvUi *ui, LnvCanvas *canvas, LnvVec2 *out_size, LnvVec2 *out_hotspot)
{
    LnvUiDrag_ *d;
    LnvUiDragPicture_ pic;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_ui_draw_drag_image");
    if (r != LNV_OK) return r;
    d = lnv_uidrag_get_(ui);
    if (d == NULL || !lnv_uidrag_picture_(ui, d, &pic)) return LNV_ERR_NOT_FOUND;
    if (out_size != NULL) *out_size = lnv_vec2(pic.size.x + pic.over, pic.size.y + pic.over);
    if (out_hotspot != NULL) *out_hotspot = lnv_vec2(fmaxf(0.0f, pic.hotspot.x), fmaxf(0.0f, pic.hotspot.y + pic.over)); /* systems want it in there */
    if (canvas != NULL) {
        LnvMat3 xf = lnv_mat3_translate(0.0f, pic.over);
        LnvViewportId viewport = ui->draw_active_viewport;
        LnvNode root = ui->draw_active_root;
        float scale = ui->draw_active_scale;
        ui->in_draw = true;
        ui->draw_active_viewport = d->viewport;
        ui->draw_active_root = lnv_ui_viewport_root_(ui, d->viewport);
        ui->draw_active_scale = lnv_ui_effective_content_scale_(ui, d->own->source);
        lnv_canvas_push_transform(canvas, &xf);
        lnv_uidrag_draw_picture_(ui, d, canvas, &pic, false);
        lnv_canvas_pop(canvas);
        ui->in_draw = false;
        ui->draw_active_viewport = viewport;
        ui->draw_active_root = root;
        ui->draw_active_scale = scale;
    }
    return LNV_OK;
}
