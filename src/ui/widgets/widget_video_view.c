/*
 * Lunivect UI - VideoView widget: pure UI YUV surface + styled subtitle overlay
 * (T4-MED-03 PR 2, RFC-0019 §6.1-§6.2; zero dependency on Lunivect::Media).
 * SPDX-License-Identifier: MIT
 */
#include "widget_common.h"

#include <math.h>
#include <string.h>

/* Fit enum values from metadata/widgets/VideoView.json: 0=contain, 1=cover, 2=fill, 3=none, 4=scaleDown. */
#define LNV_VV_FIT_CONTAIN 0u
#define LNV_VV_FIT_COVER 1u
#define LNV_VV_FIT_FILL 2u
#define LNV_VV_FIT_NONE 3u
#define LNV_VV_FIT_SCALE_DOWN 4u

#define LNV_VV_MAX_BOUNDARIES (2u + LNV_VIDEO_VIEW_MAX_SUBTITLE_SPANS * 2u)
#define LNV_VV_MAX_RUNS (LNV_VV_MAX_BOUNDARIES - 1u)

typedef struct LnvUiVideoSubCue_ {
    char *utf8;
    uint32_t utf8_size;
    LnvVideoSubtitleSpan *spans;
    uint32_t span_count;
    uint32_t align;        /* 0=center, 1=start, 2=end */
    float line_percent;    /* < 0 = default bottom stack */

    /* Cached text layout (rebuilt only when content or typography/width changes). */
    LnvTextLayout *layout;
    uint32_t family_str_id;
    uint32_t lang_str_id;
    uint32_t fonts_version;
    float font_size;
    LnvColor8 default_color;
    float max_width;
    float vis_x0;
    float vis_w;
    float vis_h;
    bool layout_valid;
} LnvUiVideoSubCue_;

typedef struct LnvUiVideoViewState_ {
    LnvGpuYuvFrame frame;
    bool has_frame;
    uint32_t display_width;
    uint32_t display_height;

    LnvUiVideoSubCue_ cues[LNV_VIDEO_VIEW_MAX_SUBTITLE_CUES];
    uint32_t cue_count;
} LnvUiVideoViewState_;

/* ==== Property Queries ======================================================================= */

static uint32_t lnv_wvv_fit_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *pf = lnv_uireg_prop_by_id_(ui, LNV_PROP_FIT);
    if (pf != NULL && lnv_uiprop_is_applicable_(ui, n, pf)) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, pf, &v);
        if (v.type == LNV_VALUE_ENUM && v.u.bits <= LNV_VV_FIT_SCALE_DOWN) return v.u.bits;
    }
    return LNV_VV_FIT_CONTAIN;
}

static LnvColor8 lnv_wvv_tint_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *pt = lnv_uireg_prop_by_id_(ui, LNV_PROP_TINT);
    if (pt != NULL && lnv_uiprop_is_applicable_(ui, n, pt)) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, pt, &v);
        if (v.type == LNV_VALUE_COLOR) return v.u.color;
    }
    return lnv_color8(255u, 255u, 255u, 255u);
}

static LnvCanvasSampling lnv_wvv_sampling_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *ps = lnv_uireg_prop_by_id_(ui, LNV_PROP_SAMPLING);
    if (ps != NULL && lnv_uiprop_is_applicable_(ui, n, ps)) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, ps, &v);
        if (v.type == LNV_VALUE_ENUM && v.u.bits == 1u) return LNV_CANVAS_SAMPLING_NEAREST;
    }
    return LNV_CANVAS_SAMPLING_LINEAR;
}

static bool lnv_wvv_show_subtitles_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *ps = lnv_uireg_prop_by_id_(ui, LNV_PROP_SHOW_SUBTITLES);
    if (ps != NULL && lnv_uiprop_is_applicable_(ui, n, ps)) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, ps, &v);
        if (v.type == LNV_VALUE_BOOL) return v.u.b;
    }
    return true;
}

static float lnv_wvv_sub_font_size_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *pf = lnv_uireg_prop_by_id_(ui, LNV_PROP_SUBTITLE_FONT_SIZE);
    if (pf != NULL && lnv_uiprop_is_applicable_(ui, n, pf)) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, pf, &v);
        if (v.type == LNV_VALUE_FLOAT && isfinite(v.u.f) && v.u.f >= 8.0f && v.u.f <= 96.0f) return v.u.f;
    }
    return 20.0f;
}

static LnvColor8 lnv_wvv_sub_color_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *pc = lnv_uireg_prop_by_id_(ui, LNV_PROP_SUBTITLE_COLOR);
    if (pc != NULL && lnv_uiprop_is_applicable_(ui, n, pc)) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, pc, &v);
        if (v.type == LNV_VALUE_COLOR) return v.u.color;
    }
    return lnv_color8(255u, 255u, 255u, 255u);
}

static LnvColor8 lnv_wvv_sub_bg_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *pb = lnv_uireg_prop_by_id_(ui, LNV_PROP_SUBTITLE_BACKGROUND);
    if (pb != NULL && lnv_uiprop_is_applicable_(ui, n, pb)) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, pb, &v);
        if (v.type == LNV_VALUE_COLOR) return v.u.color;
    }
    return lnv_color8(0u, 0u, 0u, 0xB3u);
}

static float lnv_wvv_sub_margin_bottom_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *pm = lnv_uireg_prop_by_id_(ui, LNV_PROP_SUBTITLE_MARGIN_BOTTOM);
    if (pm != NULL && lnv_uiprop_is_applicable_(ui, n, pm)) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, pm, &v);
        if (v.type == LNV_VALUE_FLOAT && isfinite(v.u.f) && v.u.f >= 0.0f && v.u.f <= 256.0f) return v.u.f;
    }
    return 24.0f;
}

/* ==== Subtitle Cue Lifecycle & Layout Cache ================================================== */

static void lnv_wvv_cue_clear_layout_(LnvUi *ui, LnvUiVideoSubCue_ *c)
{
    if (c == NULL) return;
    if (c->layout != NULL) {
        lnv_text_layout_destroy(c->layout);
        c->layout = NULL;
    }
    if (ui != NULL) {
        lnv_uival_str_release_(&ui->strings, c->family_str_id);
        lnv_uival_str_release_(&ui->strings, c->lang_str_id);
    }
    c->family_str_id = 0u;
    c->lang_str_id = 0u;
    c->layout_valid = false;
}

static void lnv_wvv_cue_free_(LnvUi *ui, LnvUiVideoSubCue_ *c)
{
    if (c == NULL) return;
    lnv_wvv_cue_clear_layout_(ui, c);
    if (c->utf8 != NULL && c->utf8_size > 0u) {
        lnv_free(ui->alloc, c->utf8, (size_t)c->utf8_size, 1u);
    }
    if (c->spans != NULL && c->span_count > 0u) {
        lnv_free(ui->alloc, c->spans, (size_t)c->span_count * sizeof(LnvVideoSubtitleSpan),
                 LNV_ALIGNOF(LnvVideoSubtitleSpan));
    }
    memset(c, 0, sizeof(*c));
}

static bool lnv_wvv_color_eq_(LnvColor8 a, LnvColor8 b)
{
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

static bool lnv_wvv_style_eq_(const LnvTextStyle *a, const LnvTextStyle *b)
{
    return a->font.weight == b->font.weight && a->font.style == b->font.style &&
           a->decoration == b->decoration && lnv_wvv_color_eq_(a->color, b->color);
}

static void lnv_wvv_sort_u32_(uint32_t *arr, uint32_t n)
{
    uint32_t i;
    for (i = 1u; i < n; ++i) {
        uint32_t key = arr[i];
        uint32_t j = i;
        while (j > 0u && arr[j - 1u] > key) {
            arr[j] = arr[j - 1u];
            --j;
        }
        arr[j] = key;
    }
}

static void lnv_wvv_ensure_cue_layout_(LnvUi *ui, const LnvUiNode_ *n, LnvUiVideoSubCue_ *c,
                                       float font_size, LnvColor8 default_color, float max_width)
{
    bool hit;
    LnvTextStyle base_style;
    LnvTextStyle styles[LNV_VV_MAX_RUNS + 1u];
    LnvTextStyleRun runs[LNV_VV_MAX_RUNS];
    uint32_t style_count = 1u;
    uint32_t run_count = 0u;
    LnvTextLayoutDesc ld;
    LnvTextMetrics tm;
    size_t flen = 0u, llen = 0u;
    const char *fam;
    const char *lang;

    if (ui == NULL || ui->text == NULL || n == NULL || c == NULL) return;
    if (c->utf8 == NULL || c->utf8_size == 0u) return;

    hit = c->layout_valid && c->layout != NULL &&
          c->family_str_id == n->inherit_cache.font_family_str &&
          c->lang_str_id == n->inherit_cache.lang_str &&
          c->fonts_version == ui->fonts_version &&
          fabsf(c->font_size - font_size) < 0.01f &&
          lnv_wvv_color_eq_(c->default_color, default_color) &&
          fabsf(c->max_width - max_width) < 0.5f;
    if (hit) return;

    lnv_wvv_cue_clear_layout_(ui, c);

    c->family_str_id = n->inherit_cache.font_family_str;
    c->lang_str_id = n->inherit_cache.lang_str;
    lnv_uival_str_retain_(&ui->strings, c->family_str_id);
    lnv_uival_str_retain_(&ui->strings, c->lang_str_id);
    c->fonts_version = ui->fonts_version;
    c->font_size = font_size;
    c->default_color = default_color;
    c->max_width = max_width;
    c->vis_x0 = 0.0f;
    c->vis_w = 0.0f;
    c->vis_h = 0.0f;
    c->layout_valid = true;

    fam = lnv_uival_str_cstr_(&ui->strings, c->family_str_id, &flen);
    lang = lnv_uival_str_cstr_(&ui->strings, c->lang_str_id, &llen);

    memset(&base_style, 0, sizeof(base_style));
    base_style.font.family = (flen > 0u) ? fam : NULL;
    base_style.font.weight = 400u;
    base_style.font.style = LNV_FONT_STYLE_NORMAL;
    base_style.size = font_size;
    base_style.color = default_color;
    base_style.lang = (llen > 0u) ? lang : NULL;
    styles[0] = base_style;

    if (c->span_count > 0u && c->spans != NULL) {
        uint32_t pts[LNV_VV_MAX_BOUNDARIES];
        uint32_t pt_count = 0u;
        uint32_t unique_count = 0u;
        uint32_t i, k;

        pts[pt_count++] = 0u;
        pts[pt_count++] = c->utf8_size;
        for (i = 0u; i < c->span_count && pt_count + 2u <= LNV_VV_MAX_BOUNDARIES; ++i) {
            uint32_t a = c->spans[i].byte_offset;
            uint32_t b;
            if (a > c->utf8_size) a = c->utf8_size;
            b = (c->spans[i].byte_len > c->utf8_size - a) ? c->utf8_size : (a + c->spans[i].byte_len);
            if (b > a) {
                pts[pt_count++] = a;
                pts[pt_count++] = b;
            }
        }
        lnv_wvv_sort_u32_(pts, pt_count);
        for (i = 0u; i < pt_count; ++i) {
            if (unique_count == 0u || pts[i] != pts[unique_count - 1u]) {
                pts[unique_count++] = pts[i];
            }
        }

        for (k = 0u; k + 1u < unique_count && run_count < LNV_VV_MAX_RUNS; ++k) {
            uint32_t seg_a = pts[k];
            uint32_t seg_b = pts[k + 1u];
            LnvTextStyle st = base_style;
            uint32_t sidx = 0u;
            bool found = false;

            for (i = 0u; i < c->span_count; ++i) {
                uint32_t sa = c->spans[i].byte_offset;
                uint32_t sb;
                if (sa > c->utf8_size) continue;
                sb = (c->spans[i].byte_len > c->utf8_size - sa) ? c->utf8_size : (sa + c->spans[i].byte_len);
                if (sa <= seg_a && sb >= seg_b) {
                    uint32_t fl = c->spans[i].style_flags;
                    if ((fl & LNV_VIDEO_SUB_STYLE_BOLD) != 0u) st.font.weight = 700u;
                    if ((fl & LNV_VIDEO_SUB_STYLE_ITALIC) != 0u) st.font.style = LNV_FONT_STYLE_ITALIC;
                    if ((fl & LNV_VIDEO_SUB_STYLE_UNDERLINE) != 0u) {
                        st.decoration |= LNV_TEXT_UNDERLINE;
                        st.decoration_style = LNV_TEXT_DECORATION_SOLID;
                    }
                    if ((fl & LNV_VIDEO_SUB_STYLE_COLOR) != 0u) st.color = c->spans[i].color;
                }
            }

            for (i = 0u; i < style_count; ++i) {
                if (lnv_wvv_style_eq_(&styles[i], &st)) {
                    sidx = i;
                    found = true;
                    break;
                }
            }
            if (!found && style_count < LNV_VV_MAX_RUNS + 1u) {
                sidx = style_count++;
                styles[sidx] = st;
            }

            if (run_count > 0u && runs[run_count - 1u].style == sidx) {
                runs[run_count - 1u].end = (size_t)seg_b;
            } else {
                runs[run_count].start = (size_t)seg_a;
                runs[run_count].end = (size_t)seg_b;
                runs[run_count].style = sidx;
                run_count++;
            }
        }
    }

    memset(&ld, 0, sizeof(ld));
    ld.size = (uint32_t)sizeof(ld);
    ld.fonts = ui->fonts;
    ld.text = c->utf8;
    ld.text_len = (size_t)c->utf8_size;
    ld.styles = styles;
    ld.style_count = style_count;
    ld.runs = (run_count > 0u) ? runs : NULL;
    ld.run_count = run_count;
    ld.max_width = max_width;
    ld.direction = LNV_TEXT_DIRECTION_AUTO;
    if (c->align == 1u) ld.align = LNV_TEXT_ALIGN_START;
    else if (c->align == 2u) ld.align = LNV_TEXT_ALIGN_END;
    else ld.align = LNV_TEXT_ALIGN_CENTER;
    ld.wrap = LNV_TEXT_WRAP_WORD;
    ld.overflow = LNV_TEXT_OVERFLOW_CLIP;

    if (lnv_text_layout_create(ui->text, &ld, &c->layout) == LNV_OK && c->layout != NULL) {
        uint32_t line_count;
        lnv_text_layout_metrics(c->layout, &tm);
        line_count = tm.line_count;
        c->vis_h = tm.height;
        if (line_count > 0u) {
            float min_x = 1e30f;
            float max_r = -1e30f;
            uint32_t li;
            for (li = 0u; li < line_count; ++li) {
                LnvTextLine ln;
                if (lnv_text_layout_line(c->layout, li, &ln)) {
                    if (ln.x < min_x) min_x = ln.x;
                    if (ln.x + ln.width > max_r) max_r = ln.x + ln.width;
                }
            }
            if (max_r >= min_x) {
                c->vis_x0 = min_x;
                c->vis_w = max_r - min_x;
            } else {
                c->vis_x0 = 0.0f;
                c->vis_w = tm.width;
            }
        } else {
            c->vis_x0 = 0.0f;
            c->vis_w = tm.width;
        }
    }
}

/* ==== YUV Plane Pre-Validation (Never Poison LnvCanvas Sticky Error on Stale Handles) ======== */

static bool lnv_wvv_frame_planes_valid_(const LnvGpuDevice *dev, const LnvGpuYuvFrame *f)
{
    uint32_t req_planes;
    uint32_t chroma_w, chroma_h;
    LnvGpuTextureDesc td[3];
    uint32_t k;

    if (dev == NULL || f == NULL || lnv_gpu_device_is_lost(dev)) return false;
    if (f->size < (uint32_t)sizeof(LnvGpuYuvFrame)) return false;
    if (f->width == 0u || f->height == 0u) return false;
    if (f->color_space.matrix > LNV_COLOR_MATRIX_BT2020_NCL ||
        f->color_space.range > LNV_COLOR_RANGE_FULL ||
        f->color_space.transfer > LNV_COLOR_TRANSFER_HLG) {
        return false;
    }

    switch (f->layout) {
    case LNV_YUV_LAYOUT_NV12:
    case LNV_YUV_LAYOUT_P010:
        req_planes = 2u;
        chroma_w = (f->width + 1u) / 2u;
        chroma_h = (f->height + 1u) / 2u;
        break;
    case LNV_YUV_LAYOUT_I420:
    case LNV_YUV_LAYOUT_I420_10LE:
        req_planes = 3u;
        chroma_w = (f->width + 1u) / 2u;
        chroma_h = (f->height + 1u) / 2u;
        break;
    case LNV_YUV_LAYOUT_I422:
        req_planes = 3u;
        chroma_w = (f->width + 1u) / 2u;
        chroma_h = f->height;
        break;
    case LNV_YUV_LAYOUT_I444:
        req_planes = 3u;
        chroma_w = f->width;
        chroma_h = f->height;
        break;
    case LNV_YUV_LAYOUT_RGBA8:
        req_planes = 1u;
        chroma_w = f->width;
        chroma_h = f->height;
        break;
    default:
        return false;
    }

    if (f->plane_count != req_planes) return false;

    for (k = 0u; k < req_planes; ++k) {
        if (f->planes[k].id == 0u) return false;
        if (lnv_gpu_texture_desc(dev, f->planes[k], &td[k]) != LNV_OK) return false;
        if ((td[k].usage & LNV_GPU_TEXTURE_SAMPLED) == 0u || td[k].array_layers != 1u) return false;
    }

    if (f->layout == LNV_YUV_LAYOUT_NV12) {
        if (td[0].format != LNV_GPU_FORMAT_R8_UNORM || td[1].format != LNV_GPU_FORMAT_RG8_UNORM) return false;
    } else if (f->layout == LNV_YUV_LAYOUT_P010) {
        if (td[0].format != LNV_GPU_FORMAT_R16_UNORM || td[1].format != LNV_GPU_FORMAT_RG16_UNORM) return false;
    } else if (f->layout == LNV_YUV_LAYOUT_I420_10LE) {
        if (td[0].format != LNV_GPU_FORMAT_R16_UNORM || td[1].format != LNV_GPU_FORMAT_R16_UNORM ||
            td[2].format != LNV_GPU_FORMAT_R16_UNORM) {
            return false;
        }
    } else if (f->layout == LNV_YUV_LAYOUT_RGBA8) {
        if (td[0].format != LNV_GPU_FORMAT_RGBA8_UNORM && td[0].format != LNV_GPU_FORMAT_RGBA8_UNORM_SRGB &&
            td[0].format != LNV_GPU_FORMAT_BGRA8_UNORM && td[0].format != LNV_GPU_FORMAT_BGRA8_UNORM_SRGB &&
            td[0].format != LNV_GPU_FORMAT_RGBA16_FLOAT) {
            return false;
        }
    } else {
        if (td[0].format != LNV_GPU_FORMAT_R8_UNORM || td[1].format != LNV_GPU_FORMAT_R8_UNORM ||
            td[2].format != LNV_GPU_FORMAT_R8_UNORM) {
            return false;
        }
    }

    if (td[0].width < f->width || td[0].height < f->height) return false;
    if (req_planes >= 2u && (td[1].width < chroma_w || td[1].height < chroma_h)) return false;
    if (req_planes == 3u && (td[2].width != td[1].width || td[2].height != td[1].height)) return false;

    if (f->src_width > 0u || f->src_height > 0u) {
        if (f->src_width == 0u || f->src_height == 0u) return false;
        if (f->src_x > f->width || f->src_y > f->height) return false;
        if (f->src_width > f->width - f->src_x || f->src_height > f->height - f->src_y) return false;
    }
    return true;
}

/* ==== Widget Callbacks ======================================================================= */

static LnvResult lnv_wvv_init_(const LnvWidgetSelf *self)
{
    /* VideoView clips video & subtitles to its bounds by default (RFC-0019 §6.1). */
    return lnv_node_set_bool(self->ui, self->node, LNV_PROP_CLIP, true);
}

static void lnv_wvv_fini_(const LnvWidgetSelf *self)
{
    LnvUiVideoViewState_ *st = (LnvUiVideoViewState_ *)self->state;
    uint32_t i;
    if (st == NULL) return;
    for (i = 0u; i < st->cue_count; ++i) {
        lnv_wvv_cue_free_(self->ui, &st->cues[i]);
    }
    st->cue_count = 0u;
    st->has_frame = false;
}

static LnvMeasureResult lnv_wvv_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    const LnvUiVideoViewState_ *st = (const LnvUiVideoViewState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvMeasureResult m;
    float nat_w = 0.0f, nat_h = 0.0f;
    uint32_t fit;

    m.size = lnv_vec2(0.0f, 0.0f);
    m.baseline = NAN;
    if (n == NULL) return m;

    if (st != NULL && st->has_frame && st->display_width > 0u && st->display_height > 0u) {
        nat_w = (float)st->display_width;
        nat_h = (float)st->display_height;
    }

    fit = lnv_wvv_fit_(self->ui, n);
    if (nat_w > 0.0f && nat_h > 0.0f) {
        float w = nat_w;
        float h = nat_h;
        if (fit == LNV_VV_FIT_CONTAIN || fit == LNV_VV_FIT_SCALE_DOWN) {
            bool has_mw = isfinite(c.max_width);
            bool has_mh = isfinite(c.max_height);
            if (has_mw && has_mh) {
                float sx = c.max_width / nat_w;
                float sy = c.max_height / nat_h;
                float s = fminf(sx, sy);
                if (s < 1.0f || (fit == LNV_VV_FIT_CONTAIN && (w < c.min_width || h < c.min_height))) {
                    float scale = (fit == LNV_VV_FIT_SCALE_DOWN) ? fminf(1.0f, s) : s;
                    if (scale < 1.0f) {
                        w = nat_w * scale;
                        h = nat_h * scale;
                    }
                }
            } else if (has_mw && nat_w > c.max_width) {
                float s = c.max_width / nat_w;
                w = c.max_width;
                h = nat_h * s;
            } else if (has_mh && nat_h > c.max_height) {
                float s = c.max_height / nat_h;
                w = nat_w * s;
                h = c.max_height;
            }
        }
        m.size.x = fmaxf(c.min_width, fminf(w, c.max_width));
        m.size.y = fmaxf(c.min_height, fminf(h, c.max_height));
    } else {
        m.size.x = isfinite(c.min_width) ? c.min_width : 0.0f;
        m.size.y = isfinite(c.min_height) ? c.min_height : 0.0f;
    }
    return m;
}

static bool lnv_wvv_radii_nonzero_(LnvCornerRadii r)
{
    return r.top_left > 0.0f || r.top_right > 0.0f || r.bottom_right > 0.0f || r.bottom_left > 0.0f;
}

static void lnv_wvv_draw_subtitles_(LnvUi *ui, const LnvUiNode_ *n, LnvUiVideoViewState_ *st,
                                    LnvCanvas *canvas, LnvRect cr)
{
    float font_size;
    LnvColor8 sub_color, sub_bg;
    float margin_bottom;
    float pad_x = 10.0f, pad_y = 5.0f, pill_r = 6.0f, cue_gap = 6.0f;
    float max_text_w;
    float bottom_cursor;
    uint32_t i;

    if (ui->text == NULL || st->cue_count == 0u) return;
    if (!lnv_wvv_show_subtitles_(ui, n)) return;

    font_size = lnv_wvv_sub_font_size_(ui, n);
    sub_color = lnv_wvv_sub_color_(ui, n);
    sub_bg = lnv_wvv_sub_bg_(ui, n);
    margin_bottom = lnv_wvv_sub_margin_bottom_(ui, n);

    max_text_w = cr.w - (24.0f + 2.0f * pad_x);
    if (max_text_w < 16.0f) max_text_w = fmaxf(1.0f, cr.w - 2.0f * pad_x);

    for (i = 0u; i < st->cue_count; ++i) {
        lnv_wvv_ensure_cue_layout_(ui, n, &st->cues[i], font_size, sub_color, max_text_w);
    }

    /* Stack default-positioned cues (line_percent < 0) upward from bottom margin so earlier cues sit above later. */
    bottom_cursor = cr.y + cr.h - margin_bottom;
    for (i = st->cue_count; i > 0u; --i) {
        LnvUiVideoSubCue_ *c = &st->cues[i - 1u];
        float pill_w, pill_h, pill_x, pill_y;
        LnvVec2 origin;

        if (c->layout == NULL || c->vis_w <= 0.0f || c->vis_h <= 0.0f) continue;

        pill_w = fminf(cr.w, c->vis_w + 2.0f * pad_x);
        pill_h = c->vis_h + 2.0f * pad_y;

        if (c->align == 1u) {
            pill_x = cr.x + 12.0f;
        } else if (c->align == 2u) {
            pill_x = cr.x + cr.w - pill_w - 12.0f;
        } else {
            pill_x = cr.x + (cr.w - pill_w) * 0.5f;
        }
        if (pill_x < cr.x) pill_x = cr.x;
        if (pill_x + pill_w > cr.x + cr.w) pill_x = cr.x + cr.w - pill_w;

        if (c->line_percent >= 0.0f) {
            float pct = c->line_percent;
            if (pct > 100.0f) pct = 100.0f;
            pill_y = cr.y + fmaxf(0.0f, cr.h - pill_h) * (pct * 0.01f);
        } else {
            pill_y = bottom_cursor - pill_h;
            bottom_cursor = pill_y - cue_gap;
        }

        if (sub_bg.a > 0u) {
            LnvPaint bg_paint = lnv_paint_solid(sub_bg);
            lnv_canvas_fill_rounded_rect(canvas, lnv_rect(pill_x, pill_y, pill_w, pill_h),
                                         lnv_corner_radii(pill_r), &bg_paint);
        }
        origin.x = pill_x + pad_x - c->vis_x0;
        origin.y = pill_y + pad_y;
        lnv_canvas_draw_text_layout(canvas, c->layout, origin);
    }
}

LnvRect lnv_wvv_compute_fit_rect_(LnvRect cr, float nat_w, float nat_h, uint32_t fit)
{
    if (nat_w <= 0.0f || nat_h <= 0.0f || cr.w <= 0.0f || cr.h <= 0.0f) {
        return lnv_rect(cr.x, cr.y, 0.0f, 0.0f);
    }
    switch (fit) {
    case LNV_VV_FIT_FILL:
        return cr;
    case LNV_VV_FIT_COVER: {
        float s = fmaxf(cr.w / nat_w, cr.h / nat_h);
        float dw = nat_w * s;
        float dh = nat_h * s;
        return lnv_rect(cr.x + (cr.w - dw) * 0.5f, cr.y + (cr.h - dh) * 0.5f, dw, dh);
    }
    case LNV_VV_FIT_NONE:
        /* 1 video display pixel = 1 DIP, centered inside content rect. */
        return lnv_rect(cr.x + (cr.w - nat_w) * 0.5f, cr.y + (cr.h - nat_h) * 0.5f, nat_w, nat_h);
    case LNV_VV_FIT_SCALE_DOWN: {
        float s = fminf(1.0f, fminf(cr.w / nat_w, cr.h / nat_h));
        float dw = nat_w * s;
        float dh = nat_h * s;
        return lnv_rect(cr.x + (cr.w - dw) * 0.5f, cr.y + (cr.h - dh) * 0.5f, dw, dh);
    }
    case LNV_VV_FIT_CONTAIN:
    default: {
        float s = fminf(cr.w / nat_w, cr.h / nat_h);
        float dw = nat_w * s;
        float dh = nat_h * s;
        return lnv_rect(cr.x + (cr.w - dw) * 0.5f, cr.y + (cr.h - dh) * 0.5f, dw, dh);
    }
    }
}

static void lnv_wvv_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvUiVideoViewState_ *st = (LnvUiVideoViewState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvRect cr;
    LnvCornerRadii radii, inner_r;
    bool has_inset, parent_clipped, pushed_clip = false;

    if (n == NULL || st == NULL) return;
    cr = lnv_w_content_rect_(n, bounds);
    if (cr.w <= 0.0f || cr.h <= 0.0f) return;

    radii = lnv_w_node_radii_(self->ui, n);
    has_inset = (cr.x > bounds.x + 0.01f || cr.y > bounds.y + 0.01f ||
                 cr.w < bounds.w - 0.01f || cr.h < bounds.h - 0.01f);
    parent_clipped = ((n->layout_cache.flags & LNV_UI_HOT_FLAG_CLIP) != 0u);

    /* Avoid redundant nested SDF rounded-rect clip when ui_draw already clipped the identical border box. */
    if (has_inset || !parent_clipped) {
        float ins_tl = fmaxf(n->layout_cache.inset.left, n->layout_cache.inset.top);
        float ins_tr = fmaxf(n->layout_cache.inset.right, n->layout_cache.inset.top);
        float ins_br = fmaxf(n->layout_cache.inset.right, n->layout_cache.inset.bottom);
        float ins_bl = fmaxf(n->layout_cache.inset.left, n->layout_cache.inset.bottom);
        inner_r.top_left = fmaxf(0.0f, radii.top_left - ins_tl);
        inner_r.top_right = fmaxf(0.0f, radii.top_right - ins_tr);
        inner_r.bottom_right = fmaxf(0.0f, radii.bottom_right - ins_br);
        inner_r.bottom_left = fmaxf(0.0f, radii.bottom_left - ins_bl);
        if (lnv_wvv_radii_nonzero_(inner_r)) {
            lnv_canvas_push_clip_rounded_rect(canvas, cr, inner_r);
        } else {
            lnv_canvas_push_clip_rect(canvas, cr);
        }
        pushed_clip = true;
    }

    if (st->has_frame && self->ui->render2d != NULL) {
        const LnvGpuDevice *dev = lnv_r2d_device_(self->ui->render2d);
        LnvColor8 tint = lnv_wvv_tint_(self->ui, n);
        if (tint.a > 0u && lnv_wvv_frame_planes_valid_(dev, &st->frame)) {
            float nat_w = (float)(st->display_width > 0u ? st->display_width : st->frame.width);
            float nat_h = (float)(st->display_height > 0u ? st->display_height : st->frame.height);
            uint32_t fit = lnv_wvv_fit_(self->ui, n);
            LnvCanvasSampling sampling = lnv_wvv_sampling_(self->ui, n);
            LnvRect dst = lnv_wvv_compute_fit_rect_(cr, nat_w, nat_h, fit);
            lnv_canvas_draw_yuv(canvas, &st->frame, dst, tint, sampling);
        }
    }

    lnv_wvv_draw_subtitles_(self->ui, n, st, canvas, cr);

    if (pushed_clip) {
        lnv_canvas_pop(canvas);
    }
}

static const LnvWidgetCallbacks lnv_cb_video_view_ = {
    (uint32_t)sizeof(LnvWidgetCallbacks), lnv_wvv_init_, lnv_wvv_fini_, lnv_wvv_measure_, NULL,
    lnv_wvv_draw_, NULL, NULL, NULL, NULL,
    NULL, NULL, NULL, NULL, NULL
};

/* ==== Public Registration & Pure-UI Frame / Subtitle API (RFC-0019 §6.2) ===================== */

LnvResult lnv_ui_register_widget_video_view(LnvUi *ui)
{
    return lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_video_view_, &lnv_cb_video_view_,
                                             sizeof(LnvUiVideoViewState_), LNV_ALIGNOF(LnvUiVideoViewState_));
}

static LnvResult lnv_wvv_get_node_state_(LnvUi *ui, LnvNode node, const char *fn,
                                         LnvUiNode_ **out_node, LnvUiVideoViewState_ **out_state)
{
    LnvUiNode_ *n;
    const LnvUiClassEntry_ *vv_cls;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, fn);
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;

    vv_cls = lnv_uireg_class_by_id_(ui, LNV_WIDGET_VIDEO_VIEW);
    if (vv_cls == NULL || !lnv_uireg_class_is_a_(ui, n->class_slot, vv_cls->slot) || n->widget_state == NULL) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: node is not a VideoView (or subclass)", fn);
    }
    *out_node = n;
    *out_state = (LnvUiVideoViewState_ *)n->widget_state;
    return LNV_OK;
}

LnvResult lnv_video_view_set_frame(LnvUi *ui, LnvNode node, const LnvGpuYuvFrame *frame,
                                   uint32_t display_width, uint32_t display_height)
{
    LnvUiNode_ *n = NULL;
    LnvUiVideoViewState_ *st = NULL;
    LnvResult r;

    r = lnv_wvv_get_node_state_(ui, node, "lnv_video_view_set_frame", &n, &st);
    if (r != LNV_OK) return r;

    if (frame == NULL) {
        bool size_changed;
        if (!st->has_frame && st->display_width == 0u && st->display_height == 0u) return LNV_OK;
        size_changed = (st->display_width != 0u || st->display_height != 0u);
        memset(&st->frame, 0, sizeof(st->frame));
        st->has_frame = false;
        st->display_width = 0u;
        st->display_height = 0u;
        if (size_changed) {
            lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
            return LNV_OK;
        }
        lnv_node_invalidate_render(ui, node);
        return LNV_OK;
    }

    if (frame->size < (uint32_t)sizeof(LnvGpuYuvFrame) || frame->width == 0u || frame->height == 0u ||
        frame->plane_count == 0u || frame->plane_count > 3u) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                            "lnv_video_view_set_frame: invalid LnvGpuYuvFrame descriptor");
    }

    {
        uint32_t dw = (display_width > 0u) ? display_width : frame->width;
        uint32_t dh = (display_height > 0u) ? display_height : frame->height;
        bool size_changed = (!st->has_frame) || (st->display_width != dw) || (st->display_height != dh);
        st->frame = *frame;
        st->has_frame = true;
        st->display_width = dw;
        st->display_height = dh;
        if (size_changed) {
            lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
            return LNV_OK;
        }
        lnv_node_invalidate_render(ui, node);
        return LNV_OK;
    }
}

static bool lnv_wvv_cue_matches_(const LnvUiVideoSubCue_ *a, const LnvVideoSubtitleCue *b)
{
    uint32_t i;
    if (a->utf8_size != b->utf8_size || a->span_count != b->span_count || a->align != b->align) return false;
    if (a->line_percent != b->line_percent) return false;
    if (a->utf8_size > 0u && memcmp(a->utf8, b->utf8, (size_t)a->utf8_size) != 0) return false;
    for (i = 0u; i < a->span_count; ++i) {
        const LnvVideoSubtitleSpan *sa = &a->spans[i];
        const LnvVideoSubtitleSpan *sb = &b->spans[i];
        if (sa->byte_offset != sb->byte_offset || sa->byte_len != sb->byte_len ||
            sa->style_flags != sb->style_flags || !lnv_wvv_color_eq_(sa->color, sb->color)) {
            return false;
        }
    }
    return true;
}

LnvResult lnv_video_view_set_subtitle(LnvUi *ui, LnvNode node, const LnvVideoSubtitleCue *cues, uint32_t cue_count)
{
    LnvUiNode_ *n = NULL;
    LnvUiVideoViewState_ *st = NULL;
    LnvUiVideoSubCue_ next[LNV_VIDEO_VIEW_MAX_SUBTITLE_CUES];
    uint32_t i;
    LnvResult r;

    r = lnv_wvv_get_node_state_(ui, node, "lnv_video_view_set_subtitle", &n, &st);
    if (r != LNV_OK) return r;

    if (cue_count > LNV_VIDEO_VIEW_MAX_SUBTITLE_CUES) {
        return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED,
                            "lnv_video_view_set_subtitle: cue_count %u exceeds limit %u",
                            (unsigned)cue_count, (unsigned)LNV_VIDEO_VIEW_MAX_SUBTITLE_CUES);
    }
    if (cue_count > 0u && cues == NULL) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                            "lnv_video_view_set_subtitle: cues is NULL with cue_count %u", (unsigned)cue_count);
    }

    for (i = 0u; i < cue_count; ++i) {
        const LnvVideoSubtitleCue *c = &cues[i];
        if (c->utf8_size > LNV_VIDEO_VIEW_MAX_SUBTITLE_CUE_BYTES) {
            return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED,
                                "lnv_video_view_set_subtitle: cue[%u] size %u exceeds %u bytes",
                                (unsigned)i, (unsigned)c->utf8_size,
                                (unsigned)LNV_VIDEO_VIEW_MAX_SUBTITLE_CUE_BYTES);
        }
        if (c->span_count > LNV_VIDEO_VIEW_MAX_SUBTITLE_SPANS) {
            return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED,
                                "lnv_video_view_set_subtitle: cue[%u] span_count %u exceeds %u",
                                (unsigned)i, (unsigned)c->span_count,
                                (unsigned)LNV_VIDEO_VIEW_MAX_SUBTITLE_SPANS);
        }
        if (c->utf8_size > 0u && c->utf8 == NULL) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_video_view_set_subtitle: cue[%u] utf8 is NULL", (unsigned)i);
        }
        if (c->span_count > 0u && c->spans == NULL) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_video_view_set_subtitle: cue[%u] spans is NULL", (unsigned)i);
        }
        if (c->align > 2u || isnan(c->line_percent)) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_video_view_set_subtitle: cue[%u] invalid align or line_percent", (unsigned)i);
        }
    }

    /* Fast path: byte-identical cues -> zero heap allocations, zero text re-shaping (RFC-0019 §6.2). */
    if (st->cue_count == cue_count) {
        bool same = true;
        for (i = 0u; i < cue_count; ++i) {
            if (!lnv_wvv_cue_matches_(&st->cues[i], &cues[i])) {
                same = false;
                break;
            }
        }
        if (same) return LNV_OK;
    }

    memset(next, 0, sizeof(next));
    for (i = 0u; i < cue_count; ++i) {
        const LnvVideoSubtitleCue *src = &cues[i];
        LnvUiVideoSubCue_ *dst = &next[i];
        dst->utf8_size = src->utf8_size;
        dst->span_count = src->span_count;
        dst->align = src->align;
        dst->line_percent = src->line_percent;
        if (src->utf8_size > 0u) {
            dst->utf8 = (char *)lnv_alloc(ui->alloc, (size_t)src->utf8_size, 1u);
            if (dst->utf8 == NULL) {
                uint32_t j;
                for (j = 0u; j <= i; ++j) lnv_wvv_cue_free_(ui, &next[j]);
                return lnv_ui_fail_(ui, LNV_ERR_OUT_OF_MEMORY, "lnv_video_view_set_subtitle: OOM");
            }
            memcpy(dst->utf8, src->utf8, (size_t)src->utf8_size);
        }
        if (src->span_count > 0u) {
            size_t sbytes = (size_t)src->span_count * sizeof(LnvVideoSubtitleSpan);
            dst->spans = (LnvVideoSubtitleSpan *)lnv_alloc(ui->alloc, sbytes, LNV_ALIGNOF(LnvVideoSubtitleSpan));
            if (dst->spans == NULL) {
                uint32_t j;
                for (j = 0u; j <= i; ++j) lnv_wvv_cue_free_(ui, &next[j]);
                return lnv_ui_fail_(ui, LNV_ERR_OUT_OF_MEMORY, "lnv_video_view_set_subtitle: OOM");
            }
            memcpy(dst->spans, src->spans, sbytes);
        }
    }

    for (i = 0u; i < st->cue_count; ++i) {
        lnv_wvv_cue_free_(ui, &st->cues[i]);
    }
    for (i = 0u; i < cue_count; ++i) {
        st->cues[i] = next[i];
    }
    st->cue_count = cue_count;
    lnv_node_invalidate_render(ui, node);
    return LNV_OK;
}
