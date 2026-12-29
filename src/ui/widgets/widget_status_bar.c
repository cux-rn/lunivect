/*
 * Lunivect UI - Workbench StatusBar widget (RFC-0028 §3.2, T5-WB-03).
 * SPDX-License-Identifier: MIT
 */
#include "widget_common.h"
#include "lunivect/ui_workbench.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define LNV_WSB_DEFAULT_H       24.0f
#define LNV_WSB_PAD_X           8.0f
#define LNV_WSB_GAP             6.0f
#define LNV_WSB_PROG_W          72.0f
#define LNV_WSB_PROG_H          8.0f
#define LNV_WSB_ANIM_TICK_NS    33000000LL

typedef struct LnvWsbSection_ {
    char *id;
    size_t id_len;
    LnvStatusSectionKind kind;
    LnvStatusSectionAlign align;
    char *text;
    size_t text_len;
    char *command_name;
    char *tooltip;
    LnvNode custom_node;
    float min_width_dip;
    float max_width_dip;
    float flex;
    int32_t priority;
    bool visible;
    bool live_region;
    /* Progress state */
    float progress_val;
    bool indeterminate;
    /* Cached command/mnemonic/tooltip resolution */
    bool cache_valid;
    uint64_t cache_cmd_ver;
    uint64_t cache_scope_id;
    LnvCommand cached_cmd;
    bool cached_enabled;
    char display_label[LNV_STATUS_BAR_MAX_TEXT_BYTES + 1u];
    char tooltip_buf[384];
    /* Layout cache */
    bool collapsed;
    LnvRect rect;
    float nat_w;
    LnvUiTextCache_ text_tc;
} LnvWsbSection_;

typedef struct LnvUiStatusBarState_ {
    LnvWsbSection_ *sections;
    uint32_t count;
    LnvCommandListenerId cmd_listener;
    int32_t hovered_idx;
    int32_t pressed_idx;
    bool anim_timer_pending;
} LnvUiStatusBarState_;

/* ==== Helpers ================================================================================ */

static bool lnv_wstb_is_statusbar_(const LnvUi *ui, const LnvUiNode_ *n)
{
    return n != NULL && n->widget_id == LNV_WIDGET_STATUS_BAR && ui != NULL;
}

static uint32_t lnv_wstb_node_depth_(const LnvUi *ui, LnvNode node)
{
    uint32_t d = 0u;
    LnvNode cur = node;
    while (cur.id != 0u && d <= LNV_UI_MAX_DEPTH + 1u) {
        const LnvUiNode_ *n = lnv_ui_get_node_(ui, cur);
        if (n == NULL || n->parent.id == 0u) break;
        d++;
        cur = n->parent;
    }
    return d;
}

static uint32_t lnv_wstb_subtree_height_(const LnvUi *ui, LnvNode root)
{
    struct Frame_ { LnvNode node; uint32_t depth; };
    struct Frame_ stack[LNV_UI_MAX_DEPTH + 2u];
    uint32_t sp = 0u, max_d = 0u;
    stack[sp].node = root;
    stack[sp].depth = 0u;
    sp++;
    while (sp > 0u) {
        struct Frame_ f = stack[--sp];
        const LnvUiNode_ *n = lnv_ui_get_node_(ui, f.node);
        LnvNode ch;
        if (n == NULL) continue;
        if (f.depth > max_d) max_d = f.depth;
        ch = n->first_child;
        while (ch.id != 0u) {
            const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
            if (cn == NULL) break;
            if (f.depth + 1u > LNV_UI_MAX_DEPTH) return LNV_UI_MAX_DEPTH + 1u;
            if (sp < (uint32_t)(sizeof(stack) / sizeof(stack[0]))) {
                stack[sp].node = ch;
                stack[sp].depth = f.depth + 1u;
                sp++;
            }
            ch = cn->next_sibling;
        }
    }
    return max_d;
}

/* NB5: only destroy custom nodes still parented to `owner_node`. */
static void lnv_wstb_free_sections_(LnvUi *ui, LnvNode owner_node, LnvWsbSection_ *secs, uint32_t count,
                                    bool destroy_custom)
{
    uint32_t i;
    if (secs == NULL) return;
    for (i = 0u; i < count; ++i) {
        lnv_w_text_cache_fini_(ui, &secs[i].text_tc);
        lnv_uival_strfree_(ui->alloc, secs[i].id);
        lnv_uival_strfree_(ui->alloc, secs[i].text);
        lnv_uival_strfree_(ui->alloc, secs[i].command_name);
        lnv_uival_strfree_(ui->alloc, secs[i].tooltip);
        if (destroy_custom && secs[i].custom_node.id != 0u) {
            LnvUiNode_ *cn = lnv_ui_get_node_(ui, secs[i].custom_node);
            if (cn != NULL && cn->parent.id == owner_node.id) {
                lnv_node_destroy(ui, secs[i].custom_node);
            }
        }
    }
    lnv_free(ui->alloc, secs, (size_t)count * sizeof(LnvWsbSection_), LNV_ALIGNOF(LnvWsbSection_));
}

static int32_t lnv_wstb_find_section_(const LnvUiStatusBarState_ *st, const char *section_id)
{
    size_t len;
    uint32_t i;
    if (st == NULL || section_id == NULL) return -1;
    len = strlen(section_id);
    for (i = 0u; i < st->count; ++i) {
        if (st->sections[i].id_len == len && memcmp(st->sections[i].id, section_id, len) == 0) {
            return (int32_t)i;
        }
    }
    return -1;
}

static bool lnv_wstb_is_effectively_visible_(const LnvUi *ui, LnvNode node, float w, float h)
{
    const LnvUiNode_ *cur = lnv_ui_get_node_(ui, node);
    uint32_t guard = 0u;
    LnvViewportId vp;
    if (cur == NULL || w <= 0.5f || h <= 0.5f) return false;
    vp = lnv_ui_node_viewport_(ui, node);
    if (vp == LNV_VIEWPORT_MAIN) {
        if (!ui->has_frame || ui->frame.width <= 0.5f || ui->frame.height <= 0.5f) return false;
    } else {
        const LnvUiViewport_ *slot = lnv_ui_viewport_find_const_(ui, vp);
        if (slot == NULL || slot->metrics.width <= 0.5f || slot->metrics.height <= 0.5f) return false;
    }
    while (cur != NULL && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
        if (cur->layout_cache.visibility != 0u ||
            (cur->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u) return false;
        if (cur->self_handle.id == ui->root.id ||
            (cur->flags & (LNV_UI_NODE_FLAG_POPUP_ROOT | LNV_UI_NODE_FLAG_VIEWPORT_ROOT)) != 0u) return true;
        if (cur->parent.id == 0u) return false;
        cur = lnv_ui_get_node_(ui, cur->parent);
    }
    return false;
}

static bool lnv_wstb_has_active_indeterminate_(const LnvUiStatusBarState_ *st)
{
    uint32_t i;
    for (i = 0u; i < st->count; ++i) {
        if (st->sections[i].kind == LNV_STATUS_SECTION_PROGRESS &&
            st->sections[i].visible && !st->sections[i].collapsed &&
            st->sections[i].indeterminate) {
            return true;
        }
    }
    return false;
}

static void lnv_wstb_refresh_section_(const LnvUi *ui, LnvWsbSection_ *sec)
{
    uint64_t scope_id = ui->focused_node.id;
    const char *raw_lbl = (sec->text != NULL) ? sec->text : "";
    bool is_cmd_label = false;

    if (sec->cache_valid && sec->cache_cmd_ver == ui->cmd_version && sec->cache_scope_id == scope_id) {
        return;
    }
    sec->cache_valid = true;
    sec->cache_cmd_ver = ui->cmd_version;
    sec->cache_scope_id = scope_id;
    sec->cached_cmd.id = 0u;
    sec->cached_enabled = false;
    sec->display_label[0] = '\0';
    sec->tooltip_buf[0] = '\0';

    if (sec->kind == LNV_STATUS_SECTION_COMMAND && sec->command_name != NULL) {
        LnvCommand cmd;
        bool in_scope = false;
        cmd.id = 0u;
        if (lnv_ui_find_command(ui, sec->command_name, ui->focused_node, &cmd) == LNV_OK && cmd.id != 0u) {
            in_scope = true;
        } else if (lnv_uiev_find_any_command_(ui, sec->command_name, &cmd) && cmd.id != 0u) {
            in_scope = false;
        }
        if (cmd.id != 0u) {
            LnvCommandInfo ci = lnv_command_info_default();
            if (lnv_ui_command_get_info(ui, cmd, &ci) == LNV_OK) {
                if (in_scope) {
                    sec->cached_cmd = cmd;
                    sec->cached_enabled = ci.enabled;
                }
                if ((sec->text == NULL || sec->text[0] == '\0') &&
                    ci.label != NULL && ci.label[0] != '\0') {
                    raw_lbl = ci.label;
                    is_cmd_label = true;
                }
            }
        }
    }

    if (raw_lbl != NULL && raw_lbl[0] != '\0') {
        if (is_cmd_label) {
            (void)lnv_w_strip_mnemonic_(raw_lbl, strlen(raw_lbl), sec->display_label, sizeof(sec->display_label));
        } else {
            (void)snprintf(sec->display_label, sizeof(sec->display_label), "%s", raw_lbl);
        }
    }
    if (sec->tooltip != NULL && sec->tooltip[0] != '\0') {
        (void)snprintf(sec->tooltip_buf, sizeof(sec->tooltip_buf), "%s", sec->tooltip);
    }
}

static void lnv_wstb_on_cmd_change_(LnvUi *ui, LnvCommand cmd, uint32_t changed, void *user)
{
    LnvNode sb_node;
    LnvUiNode_ *n;
    LnvUiStatusBarState_ *st;
    uint32_t i;
    LNV_UNUSED(cmd);
    LNV_UNUSED(changed);
    sb_node.id = (uint64_t)(uintptr_t)user;
    n = lnv_ui_get_node_(ui, sb_node);
    if (n == NULL || n->widget_id != LNV_WIDGET_STATUS_BAR || n->widget_state == NULL) return;
    st = (LnvUiStatusBarState_ *)n->widget_state;
    for (i = 0u; i < st->count; ++i) {
        st->sections[i].cache_valid = false;
    }
    lnv_ui_mark_node_dirty_handle_(ui, sb_node,
                                   LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE |
                                   LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
}

static float lnv_wstb_measure_section_(LnvUi *ui, const LnvUiNode_ *n, LnvWsbSection_ *sec)
{
    float w = 0.0f;
    if (!sec->visible) return 0.0f;
    if (sec->kind == LNV_STATUS_SECTION_CUSTOM) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, sec->custom_node);
        if (cn != NULL && cn->parent.id == n->self_handle.id) {
            LnvConstraints cc;
            LnvMeasureResult cm;
            cc.min_width = 0.0f;
            cc.min_height = 0.0f;
            cc.max_width = INFINITY;
            cc.max_height = LNV_WSB_DEFAULT_H;
            cm = lnv_uilay_measure_node_ext_(ui, cn, cc);
            w = cm.size.x;
        }
    } else {
        lnv_wstb_refresh_section_(ui, sec);
        if (sec->display_label[0] != '\0') {
            LnvUiTextParams_ tp;
            LnvMeasureResult tm;
            memset(&tp, 0, sizeof(tp));
            tp.text = sec->display_label;
            tp.text_len = strlen(sec->display_label);
            tp.max_width = INFINITY;
            tp.max_lines = 1u;
            tm = lnv_w_text_cache_measure_(ui, n, &sec->text_tc, &tp);
            w = tm.size.x + LNV_WSB_PAD_X * 2.0f;
        } else {
            w = LNV_WSB_PAD_X;
        }
        if (sec->kind == LNV_STATUS_SECTION_PROGRESS) {
            w += LNV_WSB_PROG_W + LNV_WSB_GAP;
        }
    }
    if (w < sec->min_width_dip) w = sec->min_width_dip;
    if (sec->max_width_dip > 0.0f && w > sec->max_width_dip) w = sec->max_width_dip;
    return w;
}

/* ==== Internal Tooltip Hook (ui_events.c) ================================================== */

bool lnv_w_status_bar_tooltip_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 win_pt,
                               uint64_t *out_sub_key, const char **out_text, LnvRect *out_anchor_rect)
{
    const LnvUiStatusBarState_ *st;
    LnvRect wb;
    float lx, ly;
    uint32_t i;
    if (n == NULL || n->widget_id != LNV_WIDGET_STATUS_BAR || n->widget_state == NULL) return false;
    st = (const LnvUiStatusBarState_ *)n->widget_state;
    wb = lnv_node_window_bounds(ui, n->self_handle);
    lx = win_pt.x - wb.x;
    ly = win_pt.y - wb.y;
    for (i = 0u; i < st->count; ++i) {
        LnvWsbSection_ *sec = &st->sections[i];
        if (!sec->visible || sec->collapsed || sec->kind == LNV_STATUS_SECTION_CUSTOM) continue;
        if (lx >= sec->rect.x && lx < sec->rect.x + sec->rect.w &&
            ly >= sec->rect.y && ly < sec->rect.y + sec->rect.h) {
            lnv_wstb_refresh_section_(ui, sec);
            if (sec->tooltip_buf[0] == '\0') return false;
            if (out_sub_key != NULL) *out_sub_key = (uint64_t)i + 2u;
            if (out_text != NULL) *out_text = sec->tooltip_buf;
            if (out_anchor_rect != NULL) *out_anchor_rect = sec->rect;
            return true;
        }
    }
    return false;
}

/* ==== Widget Callbacks ======================================================================= */

static LnvResult lnv_wstb_init_(const LnvWidgetSelf *self)
{
    LnvUiStatusBarState_ *st = (LnvUiStatusBarState_ *)self->state;
    LnvResult r;
    memset(st, 0, sizeof(*st));
    st->hovered_idx = -1;
    st->pressed_idx = -1;
    /* NB8: internal listener does NOT consume any of the app's 64 listener slots. */
    r = lnv_uiev_add_internal_cmd_listener_(self->ui, lnv_wstb_on_cmd_change_,
                                            (void *)(uintptr_t)self->node.id, &st->cmd_listener);
    if (r != LNV_OK) return r;
    return LNV_OK;
}

static void lnv_wstb_fini_(const LnvWidgetSelf *self)
{
    LnvUiStatusBarState_ *st = (LnvUiStatusBarState_ *)self->state;
    if (st == NULL) return;
    if (st->cmd_listener != 0u) {
        lnv_uiev_remove_internal_cmd_listener_(self->ui, st->cmd_listener);
        st->cmd_listener = 0u;
    }
    lnv_wstb_free_sections_(self->ui, self->node, st->sections, st->count, false);
    st->sections = NULL;
    st->count = 0u;
}

static LnvMeasureResult lnv_wstb_measure_(const LnvWidgetSelf *self, LnvConstraints constraints)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvUiStatusBarState_ *st = (LnvUiStatusBarState_ *)self->state;
    LnvMeasureResult res;
    float sum_w = 0.0f, h = LNV_WSB_DEFAULT_H;
    uint32_t i, vis = 0u;

    res.size = lnv_vec2(0.0f, 0.0f);
    res.baseline = 0.0f;
    if (n == NULL || st == NULL) return res;

    for (i = 0u; i < st->count; ++i) {
        if (!st->sections[i].visible) continue;
        st->sections[i].nat_w = lnv_wstb_measure_section_(ui, n, &st->sections[i]);
        sum_w += st->sections[i].nat_w;
        vis++;
    }
    if (vis > 1u) sum_w += (float)(vis - 1u) * LNV_WSB_GAP;
    sum_w += n->layout_cache.inset.left + n->layout_cache.inset.right;
    h += n->layout_cache.inset.top + n->layout_cache.inset.bottom;

    res.size.x = isfinite(constraints.max_width) ? constraints.max_width
                                                 : fmaxf(sum_w, constraints.min_width);
    res.size.x = fminf(fmaxf(res.size.x, constraints.min_width), constraints.max_width);
    res.size.y = fminf(fmaxf(h, constraints.min_height), constraints.max_height);
    res.baseline = res.size.y * 0.72f;
    return res;
}

static void lnv_wstb_arrange_(const LnvWidgetSelf *self, LnvRect content_rect)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvUiStatusBarState_ *st = (LnvUiStatusBarState_ *)self->state;
    bool is_rtl;
    uint32_t i, vis_count;
    float avail_w, total_w, flex_sum, extra;
    float start_cur, end_cur;

    if (n == NULL || st == NULL) return;
    is_rtl = (n->layout_cache.direction == 2u);
    avail_w = fmaxf(0.0f, content_rect.w);

    for (i = 0u; i < st->count; ++i) {
        st->sections[i].collapsed = false;
        memset(&st->sections[i].rect, 0, sizeof(st->sections[i].rect));
        if (st->sections[i].visible) {
            st->sections[i].nat_w = lnv_wstb_measure_section_(ui, n, &st->sections[i]);
        }
    }

    /* Priority collapse: hide lowest-priority visible sections until remaining fit.
     * B9 (RFC-0028 §3.2): never hide the last remaining visible section; clamp its width to avail_w. */
    for (;;) {
        int32_t drop = -1;
        int32_t low_prio = 0;
        total_w = 0.0f;
        vis_count = 0u;
        for (i = 0u; i < st->count; ++i) {
            LnvWsbSection_ *sec = &st->sections[i];
            if (!sec->visible || sec->collapsed) continue;
            total_w += sec->nat_w;
            vis_count++;
            if (drop < 0 || sec->priority <= low_prio) {
                drop = (int32_t)i;
                low_prio = sec->priority;
            }
        }
        if (vis_count > 1u) total_w += (float)(vis_count - 1u) * LNV_WSB_GAP;
        if (total_w <= avail_w + 0.5f || vis_count <= 1u || drop < 0) break;
        st->sections[drop].collapsed = true;
    }

    flex_sum = 0.0f;
    for (i = 0u; i < st->count; ++i) {
        LnvWsbSection_ *sec = &st->sections[i];
        if (sec->visible && !sec->collapsed && sec->flex > 0.0f) flex_sum += sec->flex;
    }
    extra = (flex_sum > 0.0f && avail_w > total_w) ? (avail_w - total_w) : 0.0f;

    start_cur = is_rtl ? (content_rect.x + content_rect.w) : content_rect.x;
    end_cur = is_rtl ? content_rect.x : (content_rect.x + content_rect.w);

    for (i = 0u; i < st->count; ++i) {
        LnvWsbSection_ *sec = &st->sections[i];
        float w;
        if (!sec->visible || sec->collapsed) {
            if (sec->kind == LNV_STATUS_SECTION_CUSTOM && sec->custom_node.id != 0u) {
                LnvUiNode_ *cn = lnv_ui_get_node_(ui, sec->custom_node);
                if (cn != NULL && cn->parent.id == self->node.id &&
                    (cn->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) == 0u) {
                    lnv_ui_show_child_(ui, cn, false);
                    lnv_ui_mark_node_dirty_handle_(ui, sec->custom_node,
                                                   LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
                }
            }
            continue;
        }
        w = sec->nat_w;
        if (sec->flex > 0.0f && extra > 0.0f) {
            w += extra * (sec->flex / flex_sum);
            if (sec->max_width_dip > 0.0f && w > sec->max_width_dip) w = sec->max_width_dip;
        }
        if (w > avail_w) w = avail_w;

        if (sec->align == LNV_STATUS_ALIGN_START) {
            if (is_rtl) {
                start_cur -= w;
                sec->rect = lnv_rect(start_cur, content_rect.y, w, content_rect.h);
                start_cur -= LNV_WSB_GAP;
            } else {
                sec->rect = lnv_rect(start_cur, content_rect.y, w, content_rect.h);
                start_cur += w + LNV_WSB_GAP;
            }
        } else {
            if (is_rtl) {
                sec->rect = lnv_rect(end_cur, content_rect.y, w, content_rect.h);
                end_cur += w + LNV_WSB_GAP;
            } else {
                end_cur -= w;
                sec->rect = lnv_rect(end_cur, content_rect.y, w, content_rect.h);
                end_cur -= LNV_WSB_GAP;
            }
        }
        if (sec->kind == LNV_STATUS_SECTION_CUSTOM && sec->custom_node.id != 0u) {
            LnvUiNode_ *cn = lnv_ui_get_node_(ui, sec->custom_node);
            if (cn != NULL && cn->parent.id == self->node.id) {
                if ((cn->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u) {
                    lnv_ui_show_child_(ui, cn, true);
                    lnv_ui_mark_node_dirty_handle_(ui, sec->custom_node,
                                                   LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE |
                                                   LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
                }
                lnv_uilay_arrange_node_ext_(ui, cn, sec->rect, lnv_vec2(sec->rect.w, sec->rect.h));
            }
        }
    }

    /* NB12 & rv429b NB4: schedule indeterminate progress animation timer only while effectively visible & active. */
    if (lnv_wstb_has_active_indeterminate_(st) && !st->anim_timer_pending &&
        lnv_wstb_is_effectively_visible_(ui, self->node, content_rect.w, content_rect.h)) {
        st->anim_timer_pending = true;
        lnv_widget_request_timer(self, lnv_ui_deadline_add_(ui->has_frame ? ui->frame.time_ns : 0,
                                                            LNV_WSB_ANIM_TICK_NS));
    }
}

static void lnv_wstb_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvUiStatusBarState_ *st = (LnvUiStatusBarState_ *)self->state;
    float scale;
    uint32_t i;
    LnvColor8 bg, border, fg, muted, fg_dis, hover_bg, press_bg, accent, track_bg;
    LnvPaint p_bg, p_border, p_hover, p_press, p_accent, p_track;
    bool is_rtl;

    if (n == NULL || st == NULL) return;
    /* rv429c 2.1: start indeterminate progress animation timer in draw_ too, because reaching draw_
     * proves the StatusBar is effectively visible again even after a parent hide/collapse/detach. */
    if (lnv_wstb_has_active_indeterminate_(st) && !st->anim_timer_pending) {
        st->anim_timer_pending = true;
        lnv_widget_request_timer(self, lnv_ui_deadline_add_(ui->has_frame ? ui->frame.time_ns : 0,
                                                            LNV_WSB_ANIM_TICK_NS));
    }
    scale = lnv_ui_effective_content_scale_(ui, self->node);
    is_rtl = (n->layout_cache.direction == 2u);

    bg = lnv_w_theme_color_(ui, n, "color.surface", lnv_color8(241u, 243u, 246u, 255u));
    border = lnv_w_theme_color_(ui, n, "color.border", lnv_color8(208u, 213u, 221u, 255u));
    fg = lnv_w_effective_fg_(ui, n);
    muted = lnv_w_theme_color_(ui, n, "color.textMuted", lnv_color8(90u, 100u, 114u, 255u));
    fg_dis = lnv_w_theme_color_(ui, n, "color.textDisabled", lnv_color8(154u, 164u, 178u, 255u));
    hover_bg = lnv_w_theme_color_(ui, n, "color.surfaceHover", lnv_color8(225u, 229u, 236u, 255u));
    press_bg = lnv_w_theme_color_(ui, n, "color.surfacePressed", lnv_color8(208u, 216u, 228u, 255u));
    accent = lnv_w_theme_color_(ui, n, "color.accent", lnv_color8(37u, 99u, 235u, 255u));
    track_bg = lnv_w_color_with_alpha_(border, 0.7f);

    p_bg = lnv_paint_solid(bg);
    p_border = lnv_paint_solid(border);
    p_hover = lnv_paint_solid(hover_bg);
    p_press = lnv_paint_solid(press_bg);
    p_accent = lnv_paint_solid(accent);
    p_track = lnv_paint_solid(track_bg);

    lnv_canvas_fill_rect(canvas, bounds, &p_bg);
    lnv_canvas_fill_rect(canvas, lnv_w_snap_hrule_(bounds.x, bounds.y, bounds.w, 1.0f, scale), &p_border);

    for (i = 0u; i < st->count; ++i) {
        LnvWsbSection_ *sec = &st->sections[i];
        LnvRect r = sec->rect;
        LnvColor8 c_fg = muted;

        if (!sec->visible || sec->collapsed || r.w <= 0.5f || r.h <= 0.5f) continue;
        if (sec->kind == LNV_STATUS_SECTION_CUSTOM) continue;

        lnv_wstb_refresh_section_(ui, sec);
        if (sec->kind == LNV_STATUS_SECTION_COMMAND) {
            c_fg = sec->cached_enabled ? fg : fg_dis;
            if (sec->cached_enabled && (int32_t)i == st->pressed_idx) {
                lnv_canvas_fill_rect(canvas, r, &p_press);
                c_fg = lnv_w_on_fill_(ui, n, c_fg, press_bg);
            } else if (sec->cached_enabled && (int32_t)i == st->hovered_idx) {
                lnv_canvas_fill_rect(canvas, r, &p_hover);
                c_fg = lnv_w_on_fill_(ui, n, c_fg, hover_bg);
            }
        }

        if (sec->kind == LNV_STATUS_SECTION_PROGRESS) {
            float prog_w = fminf(LNV_WSB_PROG_W, fmaxf(0.0f, r.w - LNV_WSB_PAD_X * 2.0f));
            float px = is_rtl ? (r.x + r.w - LNV_WSB_PAD_X - prog_w) : (r.x + LNV_WSB_PAD_X);
            float py = r.y + (r.h - LNV_WSB_PROG_H) * 0.5f;
            float fill_w = sec->indeterminate ? (prog_w * 0.35f) : (prog_w * sec->progress_val);
            float phase = 0.0f;
            if (sec->indeterminate) {
                /* NB12: smooth ping-pong animation driven by frame time_ns. */
                double sec_t = (double)(ui->has_frame ? ui->frame.time_ns : 0) / 1.0e9;
                phase = (float)(0.5 + 0.5 * sin(sec_t * 3.14159265 * 1.4));
            }
            if (prog_w > 0.5f) {
                lnv_canvas_fill_rounded_rect(canvas, lnv_rect(px, py, prog_w, LNV_WSB_PROG_H),
                                             lnv_corner_radii(3.0f), &p_track);
                if (fill_w > 0.5f && !sec->indeterminate) {
                    lnv_uidraw_bar_part_(ui, canvas, lnv_rect(px, py, prog_w, LNV_WSB_PROG_H), 3.0f, is_rtl, fill_w, &p_accent);
                } else if (fill_w > 0.5f) {
                    lnv_canvas_fill_rounded_rect(canvas, lnv_rect(px + phase * (prog_w - fill_w), py, fill_w, LNV_WSB_PROG_H),
                                                 lnv_corner_radii(3.0f), &p_accent);
                }
            }
            if (sec->display_label[0] != '\0') {
                LnvUiTextParams_ tp;
                float tx = is_rtl ? (r.x + LNV_WSB_PAD_X) : (px + prog_w + LNV_WSB_GAP);
                float max_tw = fmaxf(4.0f, r.w - LNV_WSB_PAD_X * 2.0f - prog_w - LNV_WSB_GAP);
                memset(&tp, 0, sizeof(tp));
                tp.text = sec->display_label;
                tp.text_len = strlen(sec->display_label);
                tp.max_width = max_tw;
                tp.max_lines = 1u;
                tp.overflow = 1u; /* NB11: ellipsis instead of hard clip */
                (void)lnv_w_text_cache_measure_(ui, n, &sec->text_tc, &tp);
                if (sec->text_tc.valid) {
                    lnv_w_text_cache_draw_(ui, canvas, &sec->text_tc,
                                           lnv_vec2(tx, r.y + (r.h - sec->text_tc.measured_h) * 0.5f),
                                           r, true, fg);
                }
            }
        } else if (sec->display_label[0] != '\0') {
            LnvUiTextParams_ tp;
            memset(&tp, 0, sizeof(tp));
            tp.text = sec->display_label;
            tp.text_len = strlen(sec->display_label);
            tp.max_width = fmaxf(4.0f, r.w - LNV_WSB_PAD_X * 2.0f);
            tp.max_lines = 1u;
            tp.overflow = 1u; /* B9 & NB11: ellipsis instead of hard clip */
            tp.align = 3u;    /* left: `tx` puts it at the right */
            (void)lnv_w_text_cache_measure_(ui, n, &sec->text_tc, &tp);
            if (sec->text_tc.valid) {
                float tx = is_rtl ? (r.x + r.w - LNV_WSB_PAD_X - sec->text_tc.measured_w) : (r.x + LNV_WSB_PAD_X);
                lnv_w_text_cache_draw_(ui, canvas, &sec->text_tc,
                                       lnv_vec2(tx, r.y + (r.h - sec->text_tc.measured_h) * 0.5f),
                                       r, true, c_fg);
            }
        }
    }
}

static int32_t lnv_wstb_hit_section_(const LnvUiStatusBarState_ *st, LnvVec2 pt, bool command_only)
{
    uint32_t i;
    for (i = 0u; i < st->count; ++i) {
        const LnvWsbSection_ *sec = &st->sections[i];
        if (!sec->visible || sec->collapsed) continue;
        if (command_only && sec->kind != LNV_STATUS_SECTION_COMMAND) continue;
        if (!command_only && sec->kind == LNV_STATUS_SECTION_CUSTOM) continue;
        if (pt.x >= sec->rect.x && pt.x < sec->rect.x + sec->rect.w &&
            pt.y >= sec->rect.y && pt.y < sec->rect.y + sec->rect.h) {
            return (int32_t)i;
        }
    }
    return -1;
}

static bool lnv_wstb_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LnvUi *ui = self->ui;
    LnvUiStatusBarState_ *st = (LnvUiStatusBarState_ *)self->state;
    if (st == NULL || event == NULL) return false;

    if (event->type == LNV_UI_EVENT_TIMER) {
        const LnvUiNode_ *sn = lnv_ui_get_node_(ui, self->node);
        st->anim_timer_pending = false;
        if (sn != NULL && lnv_wstb_has_active_indeterminate_(st) &&
            lnv_wstb_is_effectively_visible_(ui, self->node, sn->layout.bounds.w, sn->layout.bounds.h)) {
            lnv_ui_mark_node_dirty_handle_(ui, self->node, LNV_UI_DIRTY_RENDER);
            st->anim_timer_pending = true;
            lnv_widget_request_timer(self, lnv_ui_deadline_add_(ui->has_frame ? ui->frame.time_ns : 0,
                                                                LNV_WSB_ANIM_TICK_NS));
        }
        return true;
    }
    if (event->type == LNV_UI_EVENT_POINTER_MOVE) {
        int32_t hit = lnv_wstb_hit_section_(st, event->position, true);
        if (hit != st->hovered_idx) {
            st->hovered_idx = hit;
            lnv_ui_mark_node_dirty_handle_(ui, self->node, LNV_UI_DIRTY_RENDER);
        }
        return false;
    }
    if (event->type == LNV_UI_EVENT_POINTER_LEAVE) {
        if (st->hovered_idx != -1) {
            st->hovered_idx = -1;
            lnv_ui_mark_node_dirty_handle_(ui, self->node, LNV_UI_DIRTY_RENDER);
        }
        return false;
    }
    if (event->type == LNV_UI_EVENT_POINTER_CANCEL) {
        st->pressed_idx = -1;
        lnv_ui_mark_node_dirty_handle_(ui, self->node, LNV_UI_DIRTY_RENDER);
        return false;
    }
    /* B4: only primary (left) button activates command sections. */
    if (event->type == LNV_UI_EVENT_POINTER_DOWN) {
        int32_t hit;
        if (event->input == NULL || event->input->u.pointer.button != LNV_BUTTON_LEFT) return false;
        hit = lnv_wstb_hit_section_(st, event->position, true);
        if (hit != -1) {
            st->pressed_idx = hit;
            lnv_ui_mark_node_dirty_handle_(ui, self->node, LNV_UI_DIRTY_RENDER);
            return true;
        }
        return false;
    }
    if (event->type == LNV_UI_EVENT_POINTER_UP) {
        int32_t was = st->pressed_idx;
        int32_t hit;
        if (event->input == NULL || event->input->u.pointer.button != LNV_BUTTON_LEFT) return false;
        hit = lnv_wstb_hit_section_(st, event->position, true);
        st->pressed_idx = -1;
        lnv_ui_mark_node_dirty_handle_(ui, self->node, LNV_UI_DIRTY_RENDER);
        if (was != -1 && was == hit) {
            LnvWsbSection_ *sec = &st->sections[hit];
            lnv_wstb_refresh_section_(ui, sec);
            if (sec->cached_enabled && sec->cached_cmd.id != 0u) {
                (void)lnv_ui_command_execute(ui, sec->cached_cmd);
                return true;
            }
        }
        return false;
    }
    return false;
}

static void lnv_wstb_semantics_(const LnvWidgetSelf *self, LnvSemantics *out)
{
    LNV_UNUSED(self);
    out->role = LNV_ROLE_STATUS_BAR;
}

static uint32_t lnv_wstb_sem_virtual_children_(const LnvWidgetSelf *self, uint32_t *out_sub_ids, uint32_t max)
{
    const LnvUiStatusBarState_ *st = (const LnvUiStatusBarState_ *)self->state;
    uint32_t i, total = 0u;
    if (st == NULL) return 0u;
    for (i = 0u; i < st->count; ++i) {
        if (st->sections[i].visible && !st->sections[i].collapsed &&
            st->sections[i].kind != LNV_STATUS_SECTION_CUSTOM) {
            if (out_sub_ids != NULL && total < max) out_sub_ids[total] = i + 1u;
            total++;
        }
    }
    return total;
}

static LnvResult lnv_wstb_sem_info_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info)
{
    const LnvUi *ui = self->ui;
    const LnvUiStatusBarState_ *st = (const LnvUiStatusBarState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    uint32_t idx;
    LnvWsbSection_ *sec;
    if (st == NULL || n == NULL) return LNV_ERR_STALE_HANDLE;

    if (sub_id == 0u) {
        io_info->base.role = LNV_ROLE_STATUS_BAR;
        io_info->live_region = LNV_LIVE_OFF;
        return LNV_OK;
    }
    idx = sub_id - 1u;
    if (idx >= st->count) return LNV_ERR_NOT_FOUND;
    sec = &st->sections[idx];
    if (!sec->visible || sec->collapsed || sec->kind == LNV_STATUS_SECTION_CUSTOM) return LNV_ERR_NOT_FOUND;

    lnv_wstb_refresh_section_(ui, sec);
    {
        LnvRect wb = lnv_node_window_bounds(ui, self->node);
        io_info->bounds_dip = lnv_rect(wb.x + sec->rect.x,
                                       wb.y + sec->rect.y,
                                       sec->rect.w, sec->rect.h);
    }
    io_info->live_region = sec->live_region ? LNV_LIVE_POLITE : LNV_LIVE_OFF;
    io_info->base.description = (sec->tooltip_buf[0] != '\0') ? sec->tooltip_buf : NULL;
    if (sec->kind == LNV_STATUS_SECTION_TEXT) {
        io_info->base.role = LNV_ROLE_TEXT;
        io_info->base.name = sec->display_label;
    } else if (sec->kind == LNV_STATUS_SECTION_COMMAND) {
        io_info->base.role = LNV_ROLE_BUTTON;
        io_info->base.name = sec->display_label;
        if (!sec->cached_enabled) io_info->base.states |= LNV_SEM_STATE_DISABLED;
        else io_info->base.actions |= LNV_SEM_ACTION_CLICK;
    } else {
        io_info->base.role = LNV_ROLE_PROGRESS;
        io_info->base.name = sec->display_label;
        io_info->base.min_value = 0.0f;
        io_info->base.max_value = 1.0f;
        io_info->base.value = sec->indeterminate ? NAN : sec->progress_val;
    }
    return LNV_OK;
}

static LnvResult lnv_wstb_sem_action_(const LnvWidgetSelf *self, uint32_t sub_id, uint32_t action,
                                      const LnvValue *arg)
{
    LnvUi *ui = self->ui;
    const LnvUiStatusBarState_ *st = (const LnvUiStatusBarState_ *)self->state;
    uint32_t idx;
    LNV_UNUSED(arg);
    if (st == NULL || sub_id == 0u) return LNV_ERR_UNSUPPORTED;
    idx = sub_id - 1u;
    if (idx >= st->count || !st->sections[idx].visible || st->sections[idx].collapsed) {
        return LNV_ERR_NOT_FOUND;
    }
    if (action == LNV_SEM_ACTION_CLICK && st->sections[idx].kind == LNV_STATUS_SECTION_COMMAND) {
        LnvWsbSection_ *sec = &st->sections[idx];
        lnv_wstb_refresh_section_(ui, sec);
        if (sec->cached_enabled && sec->cached_cmd.id != 0u) {
            return lnv_ui_command_execute(ui, sec->cached_cmd);
        }
        return LNV_ERR_PRECONDITION;
    }
    return LNV_ERR_UNSUPPORTED;
}

static uint32_t lnv_wstb_sem_hit_test_sub_(const LnvWidgetSelf *self, LnvVec2 local_pt)
{
    const LnvUiStatusBarState_ *st = (const LnvUiStatusBarState_ *)self->state;
    int32_t hit;
    if (st == NULL) return 0u;
    hit = lnv_wstb_hit_section_(st, local_pt, false);
    return (hit >= 0) ? ((uint32_t)hit + 1u) : 0u;
}

static void lnv_wstb_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    LnvUiStatusBarState_ *st = (LnvUiStatusBarState_ *)self->state;
    const LnvUiNode_ *sn = lnv_ui_get_node_(self->ui, self->node);
    if (st == NULL || sn == NULL) return;
    if (prop == LNV_PROP_VISIBILITY && lnv_wstb_has_active_indeterminate_(st) &&
        !st->anim_timer_pending &&
        lnv_wstb_is_effectively_visible_(self->ui, self->node, sn->layout.bounds.w, sn->layout.bounds.h)) {
        st->anim_timer_pending = true;
        lnv_widget_request_timer(self, lnv_ui_deadline_add_(self->ui->has_frame ? self->ui->frame.time_ns : 0,
                                                            LNV_WSB_ANIM_TICK_NS));
    }
}

static const LnvUiCallbacksSem_ lnv_cb_status_bar_ = {
    (uint32_t)sizeof(LnvUiCallbacksSem_),
    lnv_wstb_init_,
    lnv_wstb_fini_,
    lnv_wstb_measure_,
    lnv_wstb_arrange_,
    lnv_wstb_draw_,
    lnv_wstb_event_,
    lnv_wstb_semantics_,
    lnv_wstb_prop_changed_,
    NULL,
    lnv_wstb_sem_virtual_children_,
    lnv_wstb_sem_info_,
    lnv_wstb_sem_action_,
    NULL,
    lnv_wstb_sem_hit_test_sub_
};

static bool lnv_wstb_leave_(const LnvWidgetSelf *self)
{
    LnvUiStatusBarState_ *st = (LnvUiStatusBarState_ *)self->state;
    if (st->cmd_listener != 0u) lnv_uiev_remove_internal_cmd_listener_(self->ui, st->cmd_listener);
    st->cmd_listener = 0u;
    return true;
}

static const LnvUiClassHooks_ lnv_hooks_status_bar_ = LNV_UI_LEAVE_HOOKS_(lnv_wstb_leave_);

LnvResult lnv_ui_register_widget_status_bar(LnvUi *ui)
{
    LnvResult r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_status_bar_, &lnv_cb_status_bar_,
                                                    sizeof(LnvUiStatusBarState_), LNV_ALIGNOF(LnvUiStatusBarState_));
    if (r == LNV_OK) lnv_uireg_set_hooks_(ui, LNV_WIDGET_STATUS_BAR, &lnv_hooks_status_bar_);
    return r;
}

/* ==== Public StatusBar API =================================================================== */

LnvResult lnv_status_bar_set_sections(LnvUi *ui, LnvNode status_bar,
                                      const LnvStatusSectionDesc *sections, uint32_t count)
{
    LnvUiNode_ *sn;
    LnvUiStatusBarState_ *st;
    LnvWsbSection_ *staging = NULL;
    uint32_t i, j, sb_depth, appended = 0u;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_status_bar_set_sections");
    if (r != LNV_OK) return r;
    if (count > 0u && sections == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (count > LNV_STATUS_BAR_MAX_SECTIONS) {
        return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "lnv_status_bar_set_sections: count exceeds %u",
                            (unsigned)LNV_STATUS_BAR_MAX_SECTIONS);
    }
    sn = lnv_ui_get_node_(ui, status_bar);
    if (sn == NULL) return LNV_ERR_STALE_HANDLE;
    if (!lnv_wstb_is_statusbar_(ui, sn) || sn->widget_state == NULL) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_status_bar_set_sections: node is not a StatusBar");
    }
    st = (LnvUiStatusBarState_ *)sn->widget_state;
    sb_depth = lnv_wstb_node_depth_(ui, status_bar);

    if (count > 0u) {
        staging = (LnvWsbSection_ *)lnv_alloc(ui->alloc, (size_t)count * sizeof(LnvWsbSection_),
                                              LNV_ALIGNOF(LnvWsbSection_));
        if (staging == NULL) return LNV_ERR_OUT_OF_MEMORY;
        memset(staging, 0, (size_t)count * sizeof(LnvWsbSection_));
    }

    for (i = 0u; i < count; ++i) {
        const LnvStatusSectionDesc *d = &sections[i];
        if (d->flags != 0u || d->reserved0 != 0u || d->reserved1 != 0u ||
            d->kind > LNV_STATUS_SECTION_CUSTOM || d->align > LNV_STATUS_ALIGN_END) {
            lnv_wstb_free_sections_(ui, status_bar, staging, count, false);
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_status_bar_set_sections: invalid section flags/kind/align");
        }
        if (d->section_id == NULL || !lnv_uiev_clean_str_ok_(d->section_id, 1u, LNV_STATUS_BAR_MAX_ID_BYTES)) {
            lnv_wstb_free_sections_(ui, status_bar, staging, count, false);
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_status_bar_set_sections: invalid section_id");
        }
        if (!isfinite(d->min_width_dip) || d->min_width_dip < 0.0f ||
            !isfinite(d->max_width_dip) || d->max_width_dip < 0.0f ||
            (d->max_width_dip > 0.0f && d->max_width_dip < d->min_width_dip) ||
            !isfinite(d->flex) || d->flex < 0.0f) {
            lnv_wstb_free_sections_(ui, status_bar, staging, count, false);
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_status_bar_set_sections: invalid width or flex");
        }
        staging[i].id_len = strlen(d->section_id);
        for (j = 0u; j < i; ++j) {
            if (staging[j].id_len == staging[i].id_len &&
                memcmp(staging[j].id, d->section_id, staging[i].id_len) == 0) {
                lnv_wstb_free_sections_(ui, status_bar, staging, count, false);
                return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_status_bar_set_sections: duplicate section_id");
            }
        }
        staging[i].id = lnv_uival_strdup_(ui->alloc, d->section_id, staging[i].id_len);
        if (staging[i].id == NULL) {
            lnv_wstb_free_sections_(ui, status_bar, staging, count, false);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        staging[i].kind = d->kind;
        staging[i].align = d->align;
        staging[i].min_width_dip = d->min_width_dip;
        staging[i].max_width_dip = d->max_width_dip;
        staging[i].flex = d->flex;
        staging[i].priority = d->priority;
        staging[i].visible = d->visible;
        staging[i].live_region = d->live_region;

        if (d->text_utf8 != NULL && d->text_utf8[0] != '\0') {
            size_t tlen = strlen(d->text_utf8);
            /* NB19: match set_text error codes (LIMIT_EXCEEDED for length, INVALID_ARGUMENT for bad UTF-8). */
            if (tlen > LNV_STATUS_BAR_MAX_TEXT_BYTES) {
                lnv_wstb_free_sections_(ui, status_bar, staging, count, false);
                return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "lnv_status_bar_set_sections: text exceeds %u bytes",
                                    (unsigned)LNV_STATUS_BAR_MAX_TEXT_BYTES);
            }
            if (!lnv_uiev_clean_str_ok_(d->text_utf8, 1u, LNV_STATUS_BAR_MAX_TEXT_BYTES)) {
                lnv_wstb_free_sections_(ui, status_bar, staging, count, false);
                return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_status_bar_set_sections: invalid UTF-8 or control char");
            }
            staging[i].text_len = tlen;
            staging[i].text = lnv_uival_strdup_(ui->alloc, d->text_utf8, tlen);
            if (staging[i].text == NULL) {
                lnv_wstb_free_sections_(ui, status_bar, staging, count, false);
                return LNV_ERR_OUT_OF_MEMORY;
            }
        }
        if (d->tooltip_utf8 != NULL && d->tooltip_utf8[0] != '\0') {
            if (!lnv_uiev_clean_str_ok_(d->tooltip_utf8, 1u, 256u)) {
                lnv_wstb_free_sections_(ui, status_bar, staging, count, false);
                return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_status_bar_set_sections: invalid tooltip_utf8");
            }
            staging[i].tooltip = lnv_uival_strdup_(ui->alloc, d->tooltip_utf8, strlen(d->tooltip_utf8));
            if (staging[i].tooltip == NULL) {
                lnv_wstb_free_sections_(ui, status_bar, staging, count, false);
                return LNV_ERR_OUT_OF_MEMORY;
            }
        }
        if (d->kind == LNV_STATUS_SECTION_COMMAND) {
            if (d->command_name == NULL ||
                !lnv_uiev_clean_str_ok_(d->command_name, 1u, LNV_UI_MAX_COMMAND_STR_BYTES)) {
                lnv_wstb_free_sections_(ui, status_bar, staging, count, false);
                return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_status_bar_set_sections: invalid command_name");
            }
            staging[i].command_name = lnv_uival_strdup_(ui->alloc, d->command_name, strlen(d->command_name));
            if (staging[i].command_name == NULL) {
                lnv_wstb_free_sections_(ui, status_bar, staging, count, false);
                return LNV_ERR_OUT_OF_MEMORY;
            }
        } else if (d->kind == LNV_STATUS_SECTION_CUSTOM) {
            LnvUiNode_ *cn = lnv_ui_get_node_(ui, d->custom_node);
            uint32_t sub_h;
            if (cn == NULL || cn->parent.id != 0u || cn->self_handle.id == ui->root.id ||
                cn->self_handle.id == status_bar.id) {
                lnv_wstb_free_sections_(ui, status_bar, staging, count, false);
                return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_status_bar_set_sections: custom_node must be a live detached node");
            }
            /* B7: reject ancestor cycle and subtree depth overflow. */
            if (lnv_uiev_is_ancestor_ext_(ui, d->custom_node, status_bar)) {
                lnv_wstb_free_sections_(ui, status_bar, staging, count, false);
                return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_status_bar_set_sections: custom_node is an ancestor of StatusBar");
            }
            sub_h = lnv_wstb_subtree_height_(ui, d->custom_node);
            if (sb_depth + 1u + sub_h > LNV_UI_MAX_DEPTH) {
                lnv_wstb_free_sections_(ui, status_bar, staging, count, false);
                return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED,
                                    "lnv_status_bar_set_sections: custom_node subtree exceeds max depth");
            }
            for (j = 0u; j < i; ++j) {
                if (staging[j].custom_node.id == d->custom_node.id) {
                    lnv_wstb_free_sections_(ui, status_bar, staging, count, false);
                    return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                                        "lnv_status_bar_set_sections: duplicate custom_node");
                }
            }
            staging[i].custom_node = d->custom_node;
        }
    }

    /* B7 atomic commit: append all new custom nodes BEFORE freeing/destroying old sections. */
    for (i = 0u; i < count; ++i) {
        if (staging[i].kind == LNV_STATUS_SECTION_CUSTOM && staging[i].custom_node.id != 0u) {
            r = lnv_node_append(ui, status_bar, staging[i].custom_node);
            if (r != LNV_OK) {
                for (j = 0u; j < appended; ++j) {
                    if (staging[j].kind == LNV_STATUS_SECTION_CUSTOM && staging[j].custom_node.id != 0u) {
                        (void)lnv_node_detach(ui, staging[j].custom_node);
                    }
                }
                lnv_wstb_free_sections_(ui, status_bar, staging, count, false);
                return r;
            }
        }
        appended++;
    }

    {
        LnvWsbSection_ *old_sections = st->sections;
        uint32_t old_count = st->count;
        st->sections = staging;
        st->count = count;
        st->hovered_idx = -1;
        st->pressed_idx = -1;
        for (i = 0u; i < old_count; ++i) { /* a node that is in the new sections as well stays */
            for (j = 0u; j < count; ++j) {
                if (old_sections[i].custom_node.id == staging[j].custom_node.id) old_sections[i].custom_node.id = 0u;
            }
        }
        lnv_wstb_free_sections_(ui, status_bar, old_sections, old_count, true);
    }
    if (lnv_ui_get_node_(ui, status_bar) != NULL) {
        lnv_ui_mark_node_dirty_handle_(ui, status_bar,
                                       LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE |
                                       LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    }
    return LNV_OK;
}

LnvResult lnv_status_bar_set_text(LnvUi *ui, LnvNode status_bar,
                                  const char *section_id, const char *text_utf8)
{
    LnvUiNode_ *sn;
    LnvUiStatusBarState_ *st;
    LnvWsbSection_ *sec;
    int32_t idx;
    char *copy = NULL;
    size_t nlen = 0u;
    bool changed = false;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL && section_id != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_status_bar_set_text");
    if (r != LNV_OK) return r;
    sn = lnv_ui_get_node_(ui, status_bar);
    if (sn == NULL) return LNV_ERR_STALE_HANDLE;
    if (!lnv_wstb_is_statusbar_(ui, sn) || sn->widget_state == NULL) return LNV_ERR_INVALID_ARGUMENT;
    st = (LnvUiStatusBarState_ *)sn->widget_state;
    idx = lnv_wstb_find_section_(st, section_id);
    if (idx < 0) return LNV_ERR_NOT_FOUND;
    sec = &st->sections[idx];
    if (sec->kind == LNV_STATUS_SECTION_CUSTOM) return LNV_ERR_INVALID_ARGUMENT;

    if (text_utf8 != NULL && text_utf8[0] != '\0') {
        nlen = strlen(text_utf8);
        if (nlen > LNV_STATUS_BAR_MAX_TEXT_BYTES) {
            return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "lnv_status_bar_set_text: text exceeds %u bytes",
                                (unsigned)LNV_STATUS_BAR_MAX_TEXT_BYTES);
        }
        if (!lnv_uiev_clean_str_ok_(text_utf8, 1u, LNV_STATUS_BAR_MAX_TEXT_BYTES)) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_status_bar_set_text: invalid UTF-8 or control char");
        }
    }

    /* NB13: skip allocation & dirty flags when text is unchanged. */
    if (nlen == sec->text_len && (nlen == 0u || memcmp(text_utf8, sec->text, nlen) == 0)) {
        return LNV_OK;
    }
    if (nlen > 0u) {
        copy = lnv_uival_strdup_(ui->alloc, text_utf8, nlen);
        if (copy == NULL) return LNV_ERR_OUT_OF_MEMORY;
    }

    changed = true;
    lnv_uival_strfree_(ui->alloc, sec->text);
    sec->text = copy;
    sec->text_len = nlen;
    sec->cache_valid = false;
    lnv_ui_mark_node_dirty_handle_(ui, status_bar,
                                   LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE |
                                   LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    /* NB10: only announce live_region when the section is currently visible and not collapsed. */
    if (changed && sec->live_region && sec->visible && !sec->collapsed &&
        sec->text != NULL && sec->text[0] != '\0') {
        lnv_wstb_refresh_section_(ui, sec);
        (void)lnv_ui_semantic_announce(ui, lnv_semantic_id_virtual(status_bar, (uint32_t)idx + 1u),
                                       LNV_LIVE_POLITE, sec->display_label);
    }
    return LNV_OK;
}

LnvResult lnv_status_bar_set_progress(LnvUi *ui, LnvNode status_bar,
                                      const char *section_id, float value_0_1,
                                      bool indeterminate, bool visible)
{
    LnvUiNode_ *sn;
    LnvUiStatusBarState_ *st;
    LnvWsbSection_ *sec;
    int32_t idx;
    bool vis_changed, ind_changed, val_changed;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL && section_id != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_status_bar_set_progress");
    if (r != LNV_OK) return r;
    if (!isfinite(value_0_1)) return LNV_ERR_INVALID_ARGUMENT;
    sn = lnv_ui_get_node_(ui, status_bar);
    if (sn == NULL) return LNV_ERR_STALE_HANDLE;
    if (!lnv_wstb_is_statusbar_(ui, sn) || sn->widget_state == NULL) return LNV_ERR_INVALID_ARGUMENT;
    st = (LnvUiStatusBarState_ *)sn->widget_state;
    idx = lnv_wstb_find_section_(st, section_id);
    if (idx < 0) return LNV_ERR_NOT_FOUND;
    sec = &st->sections[idx];
    if (sec->kind != LNV_STATUS_SECTION_PROGRESS) return LNV_ERR_INVALID_ARGUMENT;

    if (value_0_1 < 0.0f) value_0_1 = 0.0f;
    if (value_0_1 > 1.0f) value_0_1 = 1.0f;
    vis_changed = (sec->visible != visible);
    ind_changed = (sec->indeterminate != indeterminate);
    val_changed = (fabsf(sec->progress_val - value_0_1) > 1e-6f);
    if (!vis_changed && !ind_changed && !val_changed) return LNV_OK;

    sec->progress_val = value_0_1;
    sec->indeterminate = indeterminate;
    sec->visible = visible;
    /* NB13: value-only changes only need RENDER + SEMANTICS (no MEASURE / ARRANGE). */
    lnv_ui_mark_node_dirty_handle_(ui, status_bar,
                                   ((vis_changed || ind_changed) ? (LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE) : 0u) |
                                   LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    return LNV_OK;
}

LnvResult lnv_status_bar_set_visible(LnvUi *ui, LnvNode status_bar,
                                     const char *section_id, bool visible)
{
    LnvUiNode_ *sn;
    LnvUiStatusBarState_ *st;
    int32_t idx;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL && section_id != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_status_bar_set_visible");
    if (r != LNV_OK) return r;
    sn = lnv_ui_get_node_(ui, status_bar);
    if (sn == NULL) return LNV_ERR_STALE_HANDLE;
    if (!lnv_wstb_is_statusbar_(ui, sn) || sn->widget_state == NULL) return LNV_ERR_INVALID_ARGUMENT;
    st = (LnvUiStatusBarState_ *)sn->widget_state;
    idx = lnv_wstb_find_section_(st, section_id);
    if (idx < 0) return LNV_ERR_NOT_FOUND;
    if (st->sections[idx].visible == visible) return LNV_OK;
    st->sections[idx].visible = visible;
    lnv_ui_mark_node_dirty_handle_(ui, status_bar,
                                   LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE |
                                   LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    return LNV_OK;
}
