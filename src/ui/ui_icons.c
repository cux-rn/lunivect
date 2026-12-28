/*
 * Lunivect UI - Application custom icon registry (RFC-0028 §1.4, T5-WB-01).
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"
#include "../render2d/drawing_ops.h"
#include "widgets/widget_common.h"
#include "lunivect/ui_workbench.h"

#include <math.h>
#include <string.h>

typedef struct LnvUiIconEntry_ {
    char *name;
    size_t name_len;
    uint64_t hash;
    LnvIconKind kind;
    LnvIconFlags flags;
    /* VECTOR payload */
    LnvPathVerb *verbs;
    uint32_t verb_count;
    LnvVec2 *points;
    uint32_t point_count;
    float viewbox_w;
    float viewbox_h;
    LnvFillRule fill_rule;
    float stroke_width;
    LnvDrawing *drawing;   /* DRAWING: a reference */
    /* BITMAP payload */
    uint8_t *rgba8;
    uint32_t width;
    uint32_t height;
    /* Lazy GPU upload cache (recreated automatically after device loss) */
    LnvRender2D *image_r2d;
    LnvRender2DImage image;
    uint64_t image_gen;
    bool needed_gpu;
    bool upload_failed;
    uint64_t upload_failed_gen;
    uint64_t last_touched_frame;
    bool upload_failed_logged;
} LnvUiIconEntry_;

typedef struct LnvUiIconRegistry_ {
    LnvVec entries; /* LnvUiIconEntry_ */
    uint64_t draw_frame;
} LnvUiIconRegistry_;

static void lnv_icon_reset_failures_(LnvUi *ui)
{
    LnvUiIconRegistry_ *reg;
    size_t i;
    if (ui == NULL || ui->icon_registry == NULL) return;
    reg = (LnvUiIconRegistry_ *)ui->icon_registry;
    for (i = 0u; i < reg->entries.count; ++i) {
        LnvUiIconEntry_ *e = LNV_VEC_AT(&reg->entries, LnvUiIconEntry_, i);
        e->upload_failed = false;
        e->upload_failed_logged = false;
    }
    ui->icons_dirty_gpu = true;
}

static uint32_t lnv_icon_evict_stale_(LnvUi *ui, uint64_t cur_frame)
{
    LnvUiIconRegistry_ *reg;
    size_t i;
    uint32_t evicted = 0u;
    if (ui == NULL || ui->icon_registry == NULL) return 0u;
    reg = (LnvUiIconRegistry_ *)ui->icon_registry;
    for (i = 0u; i < reg->entries.count; ++i) {
        LnvUiIconEntry_ *e = LNV_VEC_AT(&reg->entries, LnvUiIconEntry_, i);
        if (e->kind == LNV_ICON_BITMAP && e->image.id != 0u && e->image_r2d != NULL &&
            e->last_touched_frame < cur_frame) {
            lnv_render2d_image_destroy(e->image_r2d, e->image);
            e->image.id = 0u;
            e->image_r2d = NULL;
            e->needed_gpu = false;
            evicted++;
        }
    }
    return evicted;
}

static uint64_t lnv_icon_hash_(const char *s, size_t len)
{
    uint64_t h = 14695981039346656037ULL;
    size_t i;
    for (i = 0u; i < len; ++i) {
        h ^= (uint64_t)(unsigned char)s[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static void lnv_icon_entry_free_(LnvUi *ui, LnvUiIconEntry_ *e)
{
    if (e->image.id != 0u && e->image_r2d != NULL) {
        lnv_render2d_image_destroy(e->image_r2d, e->image);
        e->image.id = 0u;
        e->image_r2d = NULL;
    }
    if (e->name != NULL) lnv_uival_strfree_(ui->alloc, e->name);
    if (e->drawing != NULL) e->drawing->ops->release(e->drawing);
    if (e->verbs != NULL) {
        lnv_free(ui->alloc, e->verbs, (size_t)e->verb_count * sizeof(LnvPathVerb), LNV_ALIGNOF(LnvPathVerb));
    }
    if (e->points != NULL) {
        lnv_free(ui->alloc, e->points, (size_t)e->point_count * sizeof(LnvVec2), LNV_ALIGNOF(LnvVec2));
    }
    if (e->rgba8 != NULL) {
        size_t bytes = (size_t)e->width * (size_t)e->height * 4u;
        lnv_free(ui->alloc, e->rgba8, bytes, 1u);
    }
    memset(e, 0, sizeof(*e));
}

void lnv_ui_icons_init_(LnvUi *ui)
{
    ui->icon_registry = NULL;
}

void lnv_ui_icons_destroy_(LnvUi *ui)
{
    LnvUiIconRegistry_ *reg = (LnvUiIconRegistry_ *)ui->icon_registry;
    size_t i;
    if (reg == NULL) return;
    for (i = 0u; i < reg->entries.count; ++i) {
        lnv_icon_entry_free_(ui, LNV_VEC_AT(&reg->entries, LnvUiIconEntry_, i));
    }
    lnv_vec_destroy(&reg->entries);
    lnv_free(ui->alloc, reg, sizeof(*reg), LNV_ALIGNOF(LnvUiIconRegistry_));
    ui->icon_registry = NULL;
}

static LnvUiIconRegistry_ *lnv_icon_reg_ensure_(LnvUi *ui)
{
    LnvUiIconRegistry_ *reg = (LnvUiIconRegistry_ *)ui->icon_registry;
    if (reg != NULL) return reg;
    reg = (LnvUiIconRegistry_ *)lnv_alloc(ui->alloc, sizeof(*reg), LNV_ALIGNOF(LnvUiIconRegistry_));
    if (reg == NULL) return NULL;
    memset(reg, 0, sizeof(*reg));
    lnv_vec_init(&reg->entries, ui->alloc, sizeof(LnvUiIconEntry_), LNV_ALIGNOF(LnvUiIconEntry_));
    ui->icon_registry = reg;
    return reg;
}

static LnvUiIconEntry_ *lnv_icon_find_(const LnvUi *ui, const char *name, size_t len, size_t *out_idx)
{
    const LnvUiIconRegistry_ *reg = (const LnvUiIconRegistry_ *)ui->icon_registry;
    uint64_t h;
    size_t i;
    if (reg == NULL) return NULL;
    h = lnv_icon_hash_(name, len);
    for (i = 0u; i < reg->entries.count; ++i) {
        LnvUiIconEntry_ *e = LNV_VEC_AT(&reg->entries, LnvUiIconEntry_, i);
        if (e->hash == h && e->name_len == len && memcmp(e->name, name, len) == 0) {
            if (out_idx != NULL) *out_idx = i;
            return e;
        }
    }
    return NULL;
}

bool lnv_ui_icon_is_builtin_(const char *name)
{
    static const char *const k_names[] = {
        "close", "x", "minimize", "minus", "maximize", "restore", "plus", "add",
        "check", "chevron-down", "chevron-up", "chevron-right", "chevron-left",
        "more-horizontal", "pin",
        "search", "info", "warning", "error", "settings", "grid", "overview",
        "buttons", "selection", "sliders", "input", "image", "type", "palette",
        "list", "layers", "code"
    };
    size_t i;
    if (name == NULL || name[0] == '\0') return false;
    for (i = 0u; i < sizeof(k_names) / sizeof(k_names[0]); ++i) {
        if (strcmp(name, k_names[i]) == 0) return true;
    }
    return false;
}

LnvResult lnv_ui_icon_register(LnvUi *ui, const char *name, const LnvIconDesc *desc)
{
    LnvUiIconRegistry_ *reg;
    LnvUiIconEntry_ ne;
    size_t nlen, idx = 0u;
    LnvUiIconEntry_ *existing;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL && name != NULL && desc != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_ui_icon_register");
    if (r != LNV_OK) return r;
    if (!LNV_DESC_HAS(desc, LnvIconDesc, stride_bytes)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_icon_register: desc->size too small");
    }
    nlen = strlen(name);
    if (nlen > LNV_UI_MAX_ICON_NAME_BYTES) {
        return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "lnv_ui_icon_register: icon name exceeds %u bytes",
                            (unsigned)LNV_UI_MAX_ICON_NAME_BYTES);
    }
    if (!lnv_uiev_clean_str_ok_(name, 1u, LNV_UI_MAX_ICON_NAME_BYTES)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_icon_register: invalid icon name");
    }
    if (desc->kind > LNV_ICON_DRAWING) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_icon_register: unknown icon kind %u",
                            (unsigned)desc->kind);
    }

    memset(&ne, 0, sizeof(ne));
    ne.kind = desc->kind;
    ne.flags = desc->flags;
    ne.hash = lnv_icon_hash_(name, nlen);
    ne.name_len = nlen;

    if (desc->kind == LNV_ICON_VECTOR) {
        if ((desc->flags & ~LNV_ICON_FLAG_STROKE) != 0u) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_icon_register: invalid vector flags");
        }
        if (desc->path == NULL || !isfinite(desc->viewbox_width) || desc->viewbox_width <= 0.0f ||
            !isfinite(desc->viewbox_height) || desc->viewbox_height <= 0.0f) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_icon_register: invalid vector path or viewbox");
        }
        if (desc->path->verb_count > LNV_UI_MAX_ICON_PATH_COMMANDS ||
            desc->path->point_count > LNV_UI_MAX_ICON_PATH_POINTS) {
            return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "lnv_ui_icon_register: vector path exceeds limits");
        }
        if (lnv_path_validate(desc->path) != LNV_OK) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_icon_register: invalid vector path data");
        }
        if ((desc->flags & LNV_ICON_FLAG_STROKE) != 0u) {
            if (!isfinite(desc->stroke_width) || desc->stroke_width <= 0.0f) {
                return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_icon_register: invalid stroke_width");
            }
        } else if (desc->fill_rule > LNV_FILL_EVEN_ODD) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_icon_register: invalid fill_rule");
        }
        ne.viewbox_w = desc->viewbox_width;
        ne.viewbox_h = desc->viewbox_height;
        ne.fill_rule = desc->fill_rule;
        ne.stroke_width = desc->stroke_width;
        ne.verb_count = desc->path->verb_count;
        ne.point_count = desc->path->point_count;
        if (ne.verb_count > 0u) {
            size_t vb = (size_t)ne.verb_count * sizeof(LnvPathVerb);
            ne.verbs = (LnvPathVerb *)lnv_alloc(ui->alloc, vb, LNV_ALIGNOF(LnvPathVerb));
            if (ne.verbs == NULL) return LNV_ERR_OUT_OF_MEMORY;
            memcpy(ne.verbs, desc->path->verbs, vb);
        }
        if (ne.point_count > 0u) {
            size_t pb = (size_t)ne.point_count * sizeof(LnvVec2);
            ne.points = (LnvVec2 *)lnv_alloc(ui->alloc, pb, LNV_ALIGNOF(LnvVec2));
            if (ne.points == NULL) {
                lnv_icon_entry_free_(ui, &ne);
                return LNV_ERR_OUT_OF_MEMORY;
            }
            memcpy(ne.points, desc->path->points, pb);
        }
    } else if (desc->kind == LNV_ICON_DRAWING) {
        if (!LNV_DESC_HAS(desc, LnvIconDesc, drawing) || desc->drawing == NULL || (desc->flags & ~LNV_ICON_FLAG_RECOLOR) != 0u) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_icon_register: no drawing, or a flag that is not for drawings");
        }
        ne.drawing = desc->drawing;
        ne.drawing->ops->retain(ne.drawing);
    } else {
        size_t row_bytes = 0u, total_bytes = 0u;
        uint32_t src_stride, y;
        if ((desc->flags & ~LNV_ICON_FLAG_TINTABLE) != 0u) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_icon_register: invalid bitmap flags");
        }
        if (desc->rgba8_pixels == NULL || desc->width == 0u || desc->height == 0u) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_icon_register: invalid bitmap desc");
        }
        if (desc->width > LNV_UI_MAX_ICON_BITMAP_DIM || desc->height > LNV_UI_MAX_ICON_BITMAP_DIM) {
            return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "lnv_ui_icon_register: bitmap exceeds %u px",
                                (unsigned)LNV_UI_MAX_ICON_BITMAP_DIM);
        }
        if (lnv_mul_overflow_size((size_t)desc->width, 4u, &row_bytes) ||
            lnv_mul_overflow_size(row_bytes, (size_t)desc->height, &total_bytes)) {
            return lnv_ui_fail_(ui, LNV_ERR_OVERFLOW, "lnv_ui_icon_register: bitmap size overflow");
        }
        src_stride = (desc->stride_bytes == 0u) ? (uint32_t)row_bytes : desc->stride_bytes;
        if ((size_t)src_stride < row_bytes) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_icon_register: stride_bytes < width * 4");
        }
        ne.rgba8 = (uint8_t *)lnv_alloc(ui->alloc, total_bytes, 1u);
        if (ne.rgba8 == NULL) return LNV_ERR_OUT_OF_MEMORY;
        for (y = 0u; y < desc->height; ++y) {
            memcpy(ne.rgba8 + (size_t)y * row_bytes,
                   desc->rgba8_pixels + (size_t)y * (size_t)src_stride, row_bytes);
        }
        ne.width = desc->width;
        ne.height = desc->height;
    }

    existing = lnv_icon_find_(ui, name, nlen, &idx);
    if (existing == NULL && ui->icon_registry != NULL &&
        ((const LnvUiIconRegistry_ *)ui->icon_registry)->entries.count >= LNV_UI_MAX_CUSTOM_ICONS) {
        lnv_icon_entry_free_(ui, &ne);
        return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "lnv_ui_icon_register: max custom icons (%u) reached",
                            (unsigned)LNV_UI_MAX_CUSTOM_ICONS);
    }

    ne.name = lnv_uival_strdup_(ui->alloc, name, nlen);
    if (ne.name == NULL) {
        lnv_icon_entry_free_(ui, &ne);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    reg = lnv_icon_reg_ensure_(ui);
    if (reg == NULL) {
        lnv_icon_entry_free_(ui, &ne);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    if (existing != NULL) {
        bool vec_to_bmp = (existing->kind != LNV_ICON_BITMAP && ne.kind == LNV_ICON_BITMAP);
        ne.needed_gpu = existing->needed_gpu;
        lnv_icon_entry_free_(ui, existing);
        *existing = ne;
        if (vec_to_bmp) ui->icons_need_rescan = true;
    } else {
        r = lnv_vec_push(&reg->entries, &ne);
        if (r != LNV_OK) {
            lnv_icon_entry_free_(ui, &ne);
            return r;
        }
        if (ne.kind == LNV_ICON_BITMAP) {
            ui->icons_need_rescan = true;
        }
    }
    lnv_icon_reset_failures_(ui);
    lnv_uistyle_mark_subtree_dirty_(ui, ui->root);
    ui->icons_dirty_gpu = true;
    return LNV_OK;
}

LnvResult lnv_ui_icon_register_drawing(LnvUi *ui, const char *name, LnvDrawing *drawing, LnvIconFlags flags)
{
    LnvIconDesc d = lnv_icon_desc_default();
    d.kind = LNV_ICON_DRAWING;
    d.flags = flags;
    d.drawing = drawing;
    return lnv_ui_icon_register(ui, name, &d);
}

LnvResult lnv_ui_icon_unregister(LnvUi *ui, const char *name)
{
    LnvUiIconRegistry_ *reg;
    size_t nlen, idx = 0u;
    LnvUiIconEntry_ *e;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL && name != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_ui_icon_unregister");
    if (r != LNV_OK) return r;
    nlen = strlen(name);
    if (nlen == 0u || nlen > LNV_UI_MAX_ICON_NAME_BYTES) return LNV_OK;
    e = lnv_icon_find_(ui, name, nlen, &idx);
    if (e == NULL) return LNV_OK;
    reg = (LnvUiIconRegistry_ *)ui->icon_registry;
    lnv_icon_entry_free_(ui, e);
    if (idx + 1u < reg->entries.count) {
        *e = *LNV_VEC_AT(&reg->entries, LnvUiIconEntry_, reg->entries.count - 1u);
    }
    reg->entries.count--;
    lnv_icon_reset_failures_(ui);
    lnv_uistyle_mark_subtree_dirty_(ui, ui->root);
    ui->icons_dirty_gpu = true;
    return LNV_OK;
}

bool lnv_ui_icon_exists(const LnvUi *ui, const char *name)
{
    size_t nlen;
    if (ui == NULL || name == NULL || name[0] == '\0') return false;
    if (lnv_context_check_thread(ui->ctx) != LNV_OK) return false;
    nlen = strlen(name);
    if (nlen > LNV_UI_MAX_ICON_NAME_BYTES) return false;
    if (lnv_icon_find_(ui, name, nlen, NULL) != NULL) return true;
    return lnv_ui_icon_is_builtin_(name);
}

void lnv_ui_icon_mark_needed_(LnvUi *ui, const char *name)
{
    LnvUiIconEntry_ *e;
    if (ui == NULL || ui->icon_registry == NULL || name == NULL || name[0] == '\0') return;
    e = lnv_icon_find_(ui, name, strlen(name), NULL);
    if (e != NULL && e->kind == LNV_ICON_BITMAP && !e->needed_gpu) {
        e->needed_gpu = true;
        ui->icons_dirty_gpu = true;
    }
}

static void lnv_ui_icon_scan_tree_(LnvUi *ui, LnvNode node)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    const LnvUiPropEntry_ *pe;
    LnvValue v;
    LnvNode child;
    if (n == NULL) return;
    pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_ICON_NAME);
    if (pe != NULL && lnv_uiprop_is_applicable_(ui, n, pe)) {
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_STRING && v.u.str.ptr != NULL && v.u.str.len > 0u) {
            lnv_ui_icon_mark_needed_(ui, v.u.str.ptr);
        }
    }
    pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_TAB_VIEW_ICON_NAME);
    if (pe != NULL && lnv_uiprop_is_applicable_(ui, n, pe)) {
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_STRING && v.u.str.ptr != NULL && v.u.str.len > 0u) {
            lnv_ui_icon_mark_needed_(ui, v.u.str.ptr);
        }
    }
    child = n->first_child;
    while (child.id != 0u) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, child);
        if (cn == NULL) break;
        lnv_ui_icon_scan_tree_(ui, child);
        child = cn->next_sibling;
    }
}

static LnvResult lnv_icon_upload_one_(LnvUi *ui, LnvUiIconRegistry_ *reg,
                                      LnvUiIconEntry_ *e, uint64_t gen)
{
    LnvRender2DImageDesc idesc = lnv_render2d_image_desc_default();
    LnvResult cr;
    if (e->upload_failed && e->upload_failed_gen == gen) return LNV_ERR_LIMIT_EXCEEDED;
    if (e->image.id != 0u && e->image_r2d != NULL) {
        lnv_render2d_image_destroy(e->image_r2d, e->image);
        e->image.id = 0u;
        e->image_r2d = NULL;
    }
    idesc.width = e->width;
    idesc.height = e->height;
    idesc.format = LNV_RENDER2D_IMAGE_RGBA8;
    idesc.pixels = e->rgba8;
    idesc.row_pitch = e->width * 4u;
    cr = lnv_render2d_image_create(ui->render2d, &idesc, &e->image);
    if (cr != LNV_OK && lnv_icon_evict_stale_(ui, reg->draw_frame) > 0u) {
        /* Evicted stale bitmap icons not drawn in the previous frame: retry once. */
        cr = lnv_render2d_image_create(ui->render2d, &idesc, &e->image);
    }
    if (cr == LNV_OK) {
        e->image_r2d = ui->render2d;
        e->image_gen = gen;
        e->upload_failed = false;
        e->upload_failed_logged = false;
        e->last_touched_frame = reg->draw_frame;
        return LNV_OK;
    }
    e->image.id = 0u;
    e->upload_failed = true;
    e->upload_failed_gen = gen;
    if (!e->upload_failed_logged) {
        e->upload_failed_logged = true;
        lnv_log_write(lnv_context_log_sink(ui->ctx), LNV_LOG_ERROR, "ui", NULL, 0,
                      "custom bitmap icon '%s' (%ux%u) upload failed (%d)",
                      e->name != NULL ? e->name : "", (unsigned)e->width, (unsigned)e->height, (int)cr);
    }
    return cr;
}

void lnv_ui_icons_prepare_render_(LnvUi *ui)
{
    LnvUiIconRegistry_ *reg;
    LnvGpuDevice *dev;
    uint64_t gen;
    size_t i;
    if (ui == NULL || ui->icon_registry == NULL || ui->render2d == NULL) return;
    reg = (LnvUiIconRegistry_ *)ui->icon_registry;
    if (ui->icons_need_rescan) {
        lnv_ui_icon_scan_tree_(ui, ui->root);
        ui->icons_need_rescan = false;
    }
    dev = lnv_r2d_device_(ui->render2d);
    gen = (dev != NULL) ? lnv_gpu_device_generation(dev) : 0u;
    if (!ui->icons_dirty_gpu && ui->icons_last_dev_gen == gen) return;
    reg->draw_frame++;
    for (i = 0u; i < reg->entries.count; ++i) {
        LnvUiIconEntry_ *e = LNV_VEC_AT(&reg->entries, LnvUiIconEntry_, i);
        if (e->kind != LNV_ICON_BITMAP || e->rgba8 == NULL || !e->needed_gpu) continue;
        if (e->image.id == 0u || e->image_r2d != ui->render2d || e->image_gen != gen) {
            (void)lnv_icon_upload_one_(ui, reg, e, gen);
        }
    }
    ui->icons_dirty_gpu = false;
    ui->icons_last_dev_gen = gen;
}

void lnv_ui_icon_draw_(LnvUi *ui, LnvCanvas *canvas, const char *name, LnvRect box, LnvColor8 color)
{
    LnvUiIconEntry_ *e;
    if (canvas == NULL || name == NULL || name[0] == '\0' || color.a == 0u) return;
    if (box.w <= 0.5f || box.h <= 0.5f) return;
    e = (ui != NULL) ? lnv_icon_find_(ui, name, strlen(name), NULL) : NULL;
    if (e == NULL) {
        lnv_w_draw_icon_(canvas, name, box, color);
        return;
    }
    if (e->kind == LNV_ICON_DRAWING) {
        const LnvVec2 size = e->drawing->size;
        const float sc = fminf(box.w / size.x, box.h / size.y);
        LnvDrawingDrawDesc dd = lnv_drawing_draw_desc_default();
        dd.current = lnv_color8(color.r, color.g, color.b, 255u);
        dd.tint.a = color.a;   /* a translucent foreground is one for all of the icon, as with bitmaps */
        dd.flags = (e->flags & LNV_ICON_FLAG_RECOLOR) != 0u ? LNV_DRAWING_RECOLOR : 0u;
        e->drawing->ops->draw(canvas, e->drawing, lnv_rect(box.x + (box.w - size.x * sc) * 0.5f, box.y + (box.h - size.y * sc) * 0.5f, size.x * sc, size.y * sc), &dd);
        return;
    }
    if (e->kind == LNV_ICON_VECTOR) {
        float sx = box.w / e->viewbox_w;
        float sy = box.h / e->viewbox_h;
        float sc = fminf(sx, sy);
        float ox = box.x + (box.w - e->viewbox_w * sc) * 0.5f;
        float oy = box.y + (box.h - e->viewbox_h * sc) * 0.5f;
        LnvPathData pd;
        LnvPaint paint = lnv_paint_solid(color);
        LnvMat3 xf = lnv_mat3_mul(lnv_mat3_translate(ox, oy), lnv_mat3_scale(sc, sc));
        if (e->verb_count == 0u) return;
        pd.verbs = e->verbs;
        pd.verb_count = e->verb_count;
        pd.points = e->points;
        pd.point_count = e->point_count;
        lnv_canvas_push_transform(canvas, &xf);
        if ((e->flags & LNV_ICON_FLAG_STROKE) != 0u) {
            LnvStroke st;
            memset(&st, 0, sizeof(st));
            st.width = e->stroke_width;
            st.align = LNV_STROKE_CENTER;
            st.cap = LNV_STROKE_CAP_ROUND;
            st.join = LNV_STROKE_JOIN_ROUND;
            lnv_canvas_stroke_path(canvas, &pd, &st, &paint);
        } else {
            lnv_canvas_fill_path(canvas, &pd, e->fill_rule, &paint);
        }
        lnv_canvas_pop(canvas);
    } else if (ui != NULL && ui->render2d != NULL) {
        LnvUiIconRegistry_ *reg = (LnvUiIconRegistry_ *)ui->icon_registry;
        LnvGpuDevice *dev = lnv_r2d_device_(ui->render2d);
        uint64_t gen = (dev != NULL) ? lnv_gpu_device_generation(dev) : 0u;
        e->needed_gpu = true;
        if (e->image.id == 0u || e->image_r2d != ui->render2d || e->image_gen != gen) {
            if (lnv_icon_upload_one_(ui, reg, e, gen) == LNV_OK) {
                /* Fallback upload inside draw(): request one more frame since pixels land on next render2d_begin. */
                ui->tree_dirty |= LNV_UI_DIRTY_RENDER;
            } else {
                return;
            }
        }
        e->last_touched_frame = reg->draw_frame;
        {
            LnvColor8 tint = ((e->flags & LNV_ICON_FLAG_TINTABLE) != 0u)
                                 ? color
                                 : lnv_color8(255u, 255u, 255u, color.a);
            lnv_canvas_draw_image(canvas, e->image, NULL, box, tint, LNV_CANVAS_SAMPLING_LINEAR);
        }
    }
}
