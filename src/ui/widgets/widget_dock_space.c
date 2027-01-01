/*
 * Lunivect UI Pro - Workspace DockSpace widget (T5-UI-07 Steps 1–2, RFC-0023 §2.7).
 * Implements layout tree (SPLIT / TABS), panel lifecycle, atomic failure, callback reentrancy
 * safety, minimum-size preservation, pointer/splitter interaction, keyboard equivalent paths
 * (Ctrl+Tab / Ctrl+Shift+Tab, close request), accessible TAB_LIST / TAB / SPLITTER semantics,
 * and versioned UTF-8 JSON layout save/load with hard limits and atomic rollback.
 * SPDX-License-Identifier: MIT
 */
#include "widget_common.h"
#include "../ui_tab_drag.h"
#include "lunivect/ui_pro.h"
#include "lunivect/ui_workbench.h"

#include <math.h>
#include <string.h>

#define LNV_WDS_MIN_RATIO         0.05f
#define LNV_WDS_MAX_RATIO         0.95f
#define LNV_WDS_FLOAT_POS_MAX_DIP_ 32768.0
#define LNV_WDS_FLOAT_MIN_DIP_    64.0f
#define LNV_WDS_FLOAT_MAX_DIP_    16384.0f
#define LNV_WDS_FLOAT_DEFAULT_W_  320.0f
#define LNV_WDS_FLOAT_DEFAULT_H_  240.0f
#define LNV_WDS_JSON_MIN_RATIO_        0.05
#define LNV_WDS_JSON_MAX_RATIO_        0.95
#define LNV_WDS_JSON_MAX_VALUES_       16384u   /* the largest layout has fewer than 10000, with the keys */
#define LNV_WDS_MAX_FLOATING_JSON_     LNV_DOCK_MAX_FLOATING
/* Fixed JSON wrapper nesting around layout nodes:
 *   main tree:     +2 (outer doc '{' + leaf tabs 'panels' '[')
 *   floating tree: +4 (outer doc '{' + 'floating' '[' + item '{' + leaf tabs 'panels' '[')
 * Semantic layout node depth stays strictly capped at LNV_DOCK_MAX_DEPTH (32). */
#define LNV_WDS_JSON_WRAPPER_MAIN_     2u
#define LNV_WDS_JSON_WRAPPER_FLOATING_ 4u
#define LNV_WDS_JSON_MAX_DOM_DEPTH_    (LNV_DOCK_MAX_DEPTH + LNV_WDS_JSON_WRAPPER_FLOATING_)
#define LNV_WDS_CLOSE_SZ          14.0f
#define LNV_WDS_ICON_SZ           14.0f
#define LNV_WDS_ICON_GAP          6.0f
#define LNV_WDS_ICON_MIN_TEXT_W   24.0f
#define LNV_WDS_DOT_SZ            6.0f
#define LNV_WDS_TAB_PAD_X         10.0f
#define LNV_WDS_MIN_TAB_W         56.0f
#define LNV_WDS_MAX_TAB_W         220.0f
#define LNV_WDS_SPLITTER_HIT_MIN  8.0f
#define LNV_WDS_SPLITTER_KEY_STEP 0.05f
#define LNV_WDS_FIRST_SLOTS_      4u       /* a new group has room for so many panels */

#define LNV_WDS_SUB_KIND_MASK     0xFFFF0000u
#define LNV_WDS_SUB_INDEX_MASK    0x0000FFFFu
#define LNV_WDS_SUB_TABLIST_BASE  0x10000u
#define LNV_WDS_SUB_TAB_BASE      0x20000u
#define LNV_WDS_SUB_SPLITTER_BASE 0x30000u
#define LNV_WDS_SUB_CLOSE_BASE    0x40000u

typedef enum LnvDockNodeKind_ {
    LNV_DOCK_NODE_FREE_ = 0,
    LNV_DOCK_NODE_TABS_ = 1,
    LNV_DOCK_NODE_SPLIT_ = 2
} LnvDockNodeKind_;

typedef struct LnvDockPanel_ {
    bool occupied;
    uint64_t panel_uid;
    char *panel_id;
    size_t panel_id_len;
    char *title_utf8;
    size_t title_len;
    char *icon_name;
    size_t icon_len;
    LnvNode content;
    float min_width_dip;
    float min_height_dip;
    bool closable;
    bool floatable;
    bool pinned;
    bool dirty;
    int32_t tab_group_idx;
    LnvUiTextCache_ title_tc;
    LnvRect tab_rect;
    LnvRect close_rect;
} LnvDockPanel_;

typedef struct LnvDockTreeNode_ {
    LnvDockNodeKind_ kind;
    int32_t parent;
    /* SPLIT */
    bool vertical; /* false = horizontal split (left/right), true = vertical split (top/bottom) */
    float split_ratio;
    int32_t child_a;
    int32_t child_b;
    LnvRect splitter_rect;
    /* TABS */
    uint32_t *panel_slots;
    uint32_t panel_count;
    uint32_t panel_cap;
    uint32_t active_tab;
    LnvRect tab_bar_rect;
    LnvRect content_rect;
    /* Common arranged rect (local DIP) */
    LnvRect bounds_rect;
} LnvDockTreeNode_;

/* A window that floats. Its widget is a DockSpace as well, a part of the one that the application has; that one has the panels, the trees
 * of all windows and the properties, and the state of this one says only whose it is. */
typedef struct LnvDockFloat_ {
    LnvNode frame;              /* 0: this entry is free */
    LnvViewportId viewport;
    int32_t root;               /* of its tree; -1: everything has left it */
    LnvRect rect;               /* where it was asked for */
    uint64_t title_uid;         /* the panel whose title the window has; 0: it has to be told */
} LnvDockFloat_;

typedef struct LnvUiDockSpaceState_ {
    LnvNode owner;              /* this is the widget of a window that floats; 0: no */
    LnvDockPanel_ *panels;
    uint32_t panels_cap;
    uint32_t panel_count;

    LnvDockTreeNode_ *nodes;
    uint32_t nodes_cap;
    uint32_t node_count;

    int32_t root_node;
    int32_t default_center_node;
    int32_t active_panel_slot;
    LnvDockFloat_ *floats;      /* LNV_DOCK_MAX_FLOATING of them, or NULL */
    uint32_t floating_count;    /* windows */
    uint64_t state_gen;
    uint64_t next_panel_uid;
    LnvVec mru; /* uint64_t panel_uid in MRU order */

    /* Pointer & keyboard focus interaction state */
    int32_t hovered_panel_slot;
    int32_t hovered_close_slot;
    int32_t hovered_splitter_node;
    int32_t dragging_splitter_node;
    int32_t focused_splitter_node;
    bool drag_ratio_changed;
    /* A tab that is dragged. Only who adds a panel sets this, so that a program without one is linked without the rest of it. */
    bool (*begin_drag)(LnvUi *ui, LnvNode dock, LnvNode window, LnvVec2 at);
    struct LnvDockDrag_ *drag;
    LnvStrBuf sem_desc; /* scratch for composed accessible descriptions ("pinned, modified") */
} LnvUiDockSpaceState_;

struct LnvDockDrag_;

/* What one of the widgets needs: of the window of the dock, or of one that floats. */
typedef struct LnvDockCtx_ {
    LnvNode dock;
    const LnvUiNode_ *n;        /* the dock: the properties are there */
    LnvUiDockSpaceState_ *st;
    int32_t root;               /* the tree in this window */
} LnvDockCtx_;

/* Where a panel goes. */
typedef struct LnvDockPlace_ {
    int32_t window;             /* in `floats`; -1: that of the dock */
    int32_t group;              /* -1: beside everything in the window, or as the first one there */
    LnvDockDropZone zone;
    float ratio;
} LnvDockPlace_;

/* What letting go of a dragged tab would do. */
typedef enum LnvDockDrop_ {
    LNV_WDD_REFUSED_ = 0,
    LNV_WDD_STAYS_,             /* nothing: it is there already */
    LNV_WDD_ROW_,               /* another place in its own group */
    LNV_WDD_DOCKS_,             /* `to` */
    LNV_WDD_FLOATS_
} LnvDockDrop_;

#define LNV_WDD_NO_WINDOW_ (-2)

typedef struct LnvDockDrag_ {
    uint64_t uid;
    int32_t group;              /* that it comes from */
    LnvVec2 hotspot, tab, size; /* the pointer in the tab; how large the tab and the group were */
    bool lost;                  /* load_layout has made another tree */
    /* As of the last look: */
    LnvDockDrop_ drop;
    int32_t window;             /* below the pointer: an index in `floats`, -1: that of the dock, LNV_WDD_NO_WINDOW_ */
    LnvVec2 pt;                 /* the pointer in the viewport of that window */
    LnvVec2 desk;               /* and on the desktop, if `units` > 0 */
    float units;
    LnvNode over;               /* the widget of the window; id 0: the pointer is not over it */
    int32_t marks;              /* the group with the five marks, or -1 */
    LnvDockPlace_ to;
    LnvRect rect;               /* where the panel will be */
    uint32_t row_up, row_to;    /* ROW: the tab and the one it goes in front of, as the user sees them */
    float row_at;
} LnvDockDrag_;

#define LNV_WDS_DIRTY_TREE_ (LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS)

/* At the end of this file. */
static bool lnv_wdd_begin_(LnvUi *ui, LnvNode dock, LnvNode window, LnvVec2 at);
static void lnv_wds_close_window_(LnvUi *ui, LnvViewportId viewport);
static void lnv_wdd_free_(LnvUi *ui, LnvUiDockSpaceState_ *st);
static int32_t lnv_wds_find_uid_(const LnvUiDockSpaceState_ *st, uint64_t uid);

/* ==== Basic Helpers & Property Readers ======================================================= */

static bool lnv_wds_pt_in_(LnvVec2 pt, LnvRect r)
{
    return r.w > 0.0f && r.h > 0.0f && pt.x >= r.x && pt.y >= r.y && pt.x < r.x + r.w && pt.y < r.y + r.h;
}

/* One that the application has made, and not a part of it. */
static bool lnv_wds_is_dock_(const LnvUi *ui, const LnvUiNode_ *n)
{
    return lnv_ui_kind_(ui, n) == LNV_WIDGET_DOCK_SPACE && n->widget_state != NULL && ((const LnvUiDockSpaceState_ *)n->widget_state)->owner.id == 0u;
}

static LNV_UI_NOINLINE_ LnvResult lnv_wds_resolve_(const LnvUi *ui, LnvNode dock,
                                                   LnvUiDockSpaceState_ **out_st, const LnvUiNode_ **out_n)
{
    const LnvUiNode_ *n;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_context_check_thread(ui->ctx);
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, dock);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    if (!lnv_wds_is_dock_(ui, n)) return LNV_ERR_INVALID_ARGUMENT;
    if (out_st != NULL) *out_st = (LnvUiDockSpaceState_ *)n->widget_state;
    if (out_n != NULL) *out_n = n;
    return LNV_OK;
}

static LNV_UI_NOINLINE_ LnvResult lnv_wds_resolve_mutable_(LnvUi *ui, LnvNode dock, const char *fn,
                                                           LnvUiDockSpaceState_ **out_st, const LnvUiNode_ **out_n)
{
    const LnvUiNode_ *n;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, fn);
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, dock);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    if (!lnv_wds_is_dock_(ui, n)) return LNV_ERR_INVALID_ARGUMENT;
    if (out_st != NULL) *out_st = (LnvUiDockSpaceState_ *)n->widget_state;
    if (out_n != NULL) *out_n = n;
    return LNV_OK;
}

static float lnv_wds_float_prop_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, float def_v, float min_v)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    LnvValue v;
    float out = def_v;
    if (pe != NULL && lnv_uiprop_is_applicable_(ui, n, pe)) {
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_FLOAT && isfinite(v.u.f)) out = v.u.f;
    }
    if (out < min_v) out = min_v;
    return out;
}

static bool lnv_wds_bool_prop_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, bool def_v)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    LnvValue v;
    if (pe == NULL || !lnv_uiprop_is_applicable_(ui, n, pe)) return def_v;
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    return (v.type == LNV_VALUE_BOOL) ? v.u.b : def_v;
}

static uint32_t lnv_wds_enum_prop_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, uint32_t def_v)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    LnvValue v;
    if (pe == NULL || !lnv_uiprop_is_applicable_(ui, n, pe)) return def_v;
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    return (v.type == LNV_VALUE_ENUM) ? v.u.bits : def_v;
}

static const LnvUiTabSwitchOps_ *lnv_wds_switch_ops_(void);

static LNV_UI_NOINLINE_ void lnv_wds_mru_note_active_(LnvUi *ui, LnvNode dock, LnvUiDockSpaceState_ *st)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, dock);
    if (n == NULL || st == NULL || st->active_panel_slot < 0 ||
        (uint32_t)st->active_panel_slot >= st->panels_cap ||
        !st->panels[st->active_panel_slot].occupied) {
        return;
    }
    lnv_uitsw_mru_touch_(ui, n, lnv_wds_switch_ops_(), st->panels[st->active_panel_slot].panel_uid);
}

static LNV_UI_NOINLINE_ LnvResult lnv_wds_validate_opt_str_(const char *s, size_t max_len, bool reject_ctrl,
                                                            size_t *out_len)
{
    size_t len, i;
    if (s == NULL) {
        if (out_len != NULL) *out_len = 0u;
        return LNV_OK;
    }
    len = strlen(s);
    if (len > max_len) return LNV_ERR_LIMIT_EXCEEDED;
    if (reject_ctrl) {
        for (i = 0u; i < len; ++i) {
            unsigned char c = (unsigned char)s[i];
            if (c < 0x20u || c == 0x7Fu) return LNV_ERR_INVALID_DATA;
        }
    }
    if (len > 0u && !lnv_utf8_validate(s, len, NULL)) return LNV_ERR_INVALID_DATA;
    if (out_len != NULL) *out_len = len;
    return LNV_OK;
}

static LnvResult lnv_wds_validate_zone_ratio_(LnvDockDropZone zone, float ratio, float *out_clamped)
{
    float clamped;
    if (zone > LNV_DOCK_DROP_BOTTOM) return LNV_ERR_INVALID_ARGUMENT;
    if (!isfinite(ratio)) return LNV_ERR_INVALID_ARGUMENT;
    clamped = ratio;
    if (clamped < LNV_WDS_MIN_RATIO) clamped = LNV_WDS_MIN_RATIO;
    if (clamped > LNV_WDS_MAX_RATIO) clamped = LNV_WDS_MAX_RATIO;
    if (out_clamped != NULL) *out_clamped = clamped;
    return LNV_OK;
}

static LNV_UI_NOINLINE_ char *lnv_wds_strdup_(const LnvAllocator *alloc, const char *s, size_t len)
{
    char *copy = (char *)lnv_alloc(alloc, len + 1u, 1u);
    if (copy == NULL) return NULL;
    if (len > 0u) memcpy(copy, s, len);
    copy[len] = '\0';
    return copy;
}

static LNV_UI_NOINLINE_ void lnv_wds_free_panel_meta_(LnvUi *ui, LnvDockPanel_ *p)
{
    lnv_w_text_cache_fini_(ui, &p->title_tc);
    if (p->panel_id != NULL) lnv_free(ui->alloc, p->panel_id, p->panel_id_len + 1u, 1u);
    if (p->title_utf8 != NULL) lnv_free(ui->alloc, p->title_utf8, p->title_len + 1u, 1u);
    if (p->icon_name != NULL) lnv_free(ui->alloc, p->icon_name, p->icon_len + 1u, 1u);
}

static void lnv_wds_emit_event_(LnvUi *ui, LnvNode dock_h, LnvUiEventType ev_type,
                                const char *panel_id, size_t panel_id_len)
{
    char id_buf[LNV_DOCK_MAX_PANEL_ID_BYTES + 1u];
    LnvDockEventArgs args;
    if (panel_id != NULL) {
        size_t copy_len = panel_id_len;
        if (copy_len > LNV_DOCK_MAX_PANEL_ID_BYTES) copy_len = LNV_DOCK_MAX_PANEL_ID_BYTES;
        memcpy(id_buf, panel_id, copy_len);
        id_buf[copy_len] = '\0';
        args.panel_id = id_buf;
    } else {
        args.panel_id = NULL;
    }
    (void)lnv_uiev_dispatch_ext_(ui, dock_h, ev_type, LNV_ROUTING_BUBBLE, &args);
}

/* ==== Slot & Layout Tree Allocation Helpers ================================================== */

static LNV_UI_NOINLINE_ int32_t lnv_wds_find_panel_(const LnvUiDockSpaceState_ *st, const char *panel_id, size_t len)
{
    uint32_t i;
    if (st == NULL || panel_id == NULL) return -1;
    for (i = 0u; i < st->panels_cap; ++i) {
        if (st->panels[i].occupied && st->panels[i].panel_id_len == len &&
            memcmp(st->panels[i].panel_id, panel_id, len) == 0) {
            return (int32_t)i;
        }
    }
    return -1;
}

static LnvResult lnv_wds_ensure_panel_slot_(LnvUi *ui, LnvUiDockSpaceState_ *st, int32_t *out_slot)
{
    uint32_t i, new_cap;
    size_t old_bytes, new_bytes;
    LnvDockPanel_ *next;
    for (i = 0u; i < st->panels_cap; ++i) {
        if (!st->panels[i].occupied) {
            *out_slot = (int32_t)i;
            return LNV_OK;
        }
    }
    if (st->panels_cap >= LNV_DOCK_MAX_PANELS) return LNV_ERR_LIMIT_EXCEEDED;
    new_cap = (st->panels_cap == 0u) ? 8u : (st->panels_cap * 2u);
    if (new_cap > LNV_DOCK_MAX_PANELS) new_cap = LNV_DOCK_MAX_PANELS;
    if (lnv_mul_overflow_size((size_t)st->panels_cap, sizeof(LnvDockPanel_), &old_bytes) ||
        lnv_mul_overflow_size((size_t)new_cap, sizeof(LnvDockPanel_), &new_bytes)) {
        return LNV_ERR_OUT_OF_MEMORY;
    }
    next = (LnvDockPanel_ *)lnv_alloc(ui->alloc, new_bytes, LNV_ALIGNOF(LnvDockPanel_));
    if (next == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(next, 0, new_bytes);
    if (st->panels != NULL) {
        memcpy(next, st->panels, old_bytes);
        lnv_free(ui->alloc, st->panels, old_bytes, LNV_ALIGNOF(LnvDockPanel_));
    }
    *out_slot = (int32_t)st->panels_cap;
    st->panels = next;
    st->panels_cap = new_cap;
    return LNV_OK;
}

static LnvResult lnv_wds_ensure_free_nodes_(LnvUi *ui, LnvUiDockSpaceState_ *st, uint32_t need_free)
{
    uint32_t free_cnt = 0u, i, new_cap;
    size_t old_bytes, new_bytes;
    LnvDockTreeNode_ *next;
    if (need_free == 0u) return LNV_OK;
    if (st->node_count + need_free > LNV_DOCK_MAX_NODES) return LNV_ERR_LIMIT_EXCEEDED;
    for (i = 0u; i < st->nodes_cap; ++i) {
        if (st->nodes[i].kind == LNV_DOCK_NODE_FREE_) {
            free_cnt++;
            if (free_cnt >= need_free) return LNV_OK;
        }
    }
    new_cap = (st->nodes_cap == 0u) ? 8u : st->nodes_cap;
    while (new_cap - st->node_count < need_free) {
        if (new_cap >= LNV_DOCK_MAX_NODES) return LNV_ERR_LIMIT_EXCEEDED;
        new_cap *= 2u;
        if (new_cap > LNV_DOCK_MAX_NODES) new_cap = LNV_DOCK_MAX_NODES;
    }
    if (lnv_mul_overflow_size((size_t)st->nodes_cap, sizeof(LnvDockTreeNode_), &old_bytes) ||
        lnv_mul_overflow_size((size_t)new_cap, sizeof(LnvDockTreeNode_), &new_bytes)) {
        return LNV_ERR_OUT_OF_MEMORY;
    }
    next = (LnvDockTreeNode_ *)lnv_alloc(ui->alloc, new_bytes, LNV_ALIGNOF(LnvDockTreeNode_));
    if (next == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(next, 0, new_bytes);
    if (st->nodes != NULL) {
        memcpy(next, st->nodes, old_bytes);
        lnv_free(ui->alloc, st->nodes, old_bytes, LNV_ALIGNOF(LnvDockTreeNode_));
    }
    st->nodes = next;
    st->nodes_cap = new_cap;
    return LNV_OK;
}

/* Allocates one free node slot; caller must have called lnv_wds_ensure_free_nodes_ first. */
static int32_t lnv_wds_alloc_node_slot_(LnvUiDockSpaceState_ *st, LnvDockNodeKind_ kind)
{
    uint32_t i;
    for (i = 0u; i < st->nodes_cap; ++i) {
        if (st->nodes[i].kind == LNV_DOCK_NODE_FREE_) {
            memset(&st->nodes[i], 0, sizeof(LnvDockTreeNode_));
            st->nodes[i].kind = kind;
            st->nodes[i].parent = -1;
            st->nodes[i].child_a = -1;
            st->nodes[i].child_b = -1;
            st->nodes[i].split_ratio = 0.5f;
            st->node_count++;
            return (int32_t)i;
        }
    }
    return -1;
}

static void lnv_wds_free_node_slot_(LnvUi *ui, LnvUiDockSpaceState_ *st, int32_t idx)
{
    LnvDockTreeNode_ *tn;
    if (idx < 0 || (uint32_t)idx >= st->nodes_cap) return;
    tn = &st->nodes[idx];
    if (tn->kind == LNV_DOCK_NODE_FREE_) return;
    if (tn->panel_slots != NULL) {
        size_t bytes = (size_t)tn->panel_cap * sizeof(uint32_t);
        lnv_free(ui->alloc, tn->panel_slots, bytes, LNV_ALIGNOF(uint32_t));
    }
    memset(tn, 0, sizeof(*tn));
    tn->kind = LNV_DOCK_NODE_FREE_;
    tn->parent = -1;
    tn->child_a = -1;
    tn->child_b = -1;
    if (st->node_count > 0u) st->node_count--;
}

static LnvResult lnv_wds_tabs_reserve_(LnvUi *ui, LnvDockTreeNode_ *tabs, uint32_t min_cap)
{
    uint32_t new_cap;
    size_t old_bytes, new_bytes;
    uint32_t *next;
    if (tabs->panel_cap >= min_cap) return LNV_OK;
    new_cap = (tabs->panel_cap == 0u) ? 4u : tabs->panel_cap;
    while (new_cap < min_cap) new_cap *= 2u;
    if (lnv_mul_overflow_size((size_t)tabs->panel_cap, sizeof(uint32_t), &old_bytes) ||
        lnv_mul_overflow_size((size_t)new_cap, sizeof(uint32_t), &new_bytes)) {
        return LNV_ERR_OUT_OF_MEMORY;
    }
    next = (uint32_t *)lnv_alloc(ui->alloc, new_bytes, LNV_ALIGNOF(uint32_t));
    if (next == NULL) return LNV_ERR_OUT_OF_MEMORY;
    if (tabs->panel_slots != NULL) {
        memcpy(next, tabs->panel_slots, old_bytes);
        lnv_free(ui->alloc, tabs->panel_slots, old_bytes, LNV_ALIGNOF(uint32_t));
    }
    tabs->panel_slots = next;
    tabs->panel_cap = new_cap;
    return LNV_OK;
}

static uint32_t lnv_wds_node_depth_(const LnvUiDockSpaceState_ *st, int32_t idx)
{
    uint32_t d = 0u;
    int32_t cur = idx;
    while (cur >= 0 && (uint32_t)cur < st->nodes_cap && d <= LNV_DOCK_MAX_DEPTH + 4u) {
        d++;
        cur = st->nodes[cur].parent;
    }
    return d;
}

static uint32_t lnv_wds_node_height_(const LnvUiDockSpaceState_ *st, int32_t idx, uint32_t depth)
{
    if (idx < 0 || (uint32_t)idx >= st->nodes_cap || depth > LNV_DOCK_MAX_DEPTH + 2u) return 0u;
    if (st->nodes[idx].kind != LNV_DOCK_NODE_SPLIT_) return 1u;
    {
        const uint32_t a = lnv_wds_node_height_(st, st->nodes[idx].child_a, depth + 1u);
        const uint32_t b = lnv_wds_node_height_(st, st->nodes[idx].child_b, depth + 1u);
        return 1u + (a > b ? a : b);
    }
}

static bool lnv_wds_is_ancestor_node_(const LnvUiDockSpaceState_ *st, int32_t anc, int32_t desc)
{
    int32_t cur = desc;
    uint32_t guard = 0u;
    while (cur >= 0 && (uint32_t)cur < st->nodes_cap && guard <= LNV_DOCK_MAX_DEPTH + 4u) {
        if (cur == anc) return true;
        cur = st->nodes[cur].parent;
        guard++;
    }
    return false;
}

static int32_t lnv_wds_first_tabs_rec_(const LnvUiDockSpaceState_ *st, int32_t idx, uint32_t depth)
{
    const LnvDockTreeNode_ *tn;
    int32_t res;
    if (idx < 0 || (uint32_t)idx >= st->nodes_cap || depth > LNV_DOCK_MAX_DEPTH + 2u) return -1;
    tn = &st->nodes[idx];
    if (tn->kind == LNV_DOCK_NODE_TABS_) return idx;
    if (tn->kind == LNV_DOCK_NODE_SPLIT_) {
        res = lnv_wds_first_tabs_rec_(st, tn->child_a, depth + 1u);
        if (res >= 0) return res;
        return lnv_wds_first_tabs_rec_(st, tn->child_b, depth + 1u);
    }
    return -1;
}

/* ==== The windows ============================================================================ */

static int32_t lnv_wds_root_of_(const LnvUiDockSpaceState_ *st, int32_t idx)
{
    uint32_t guard = 0u;
    while (idx >= 0 && (uint32_t)idx < st->nodes_cap && st->nodes[idx].parent >= 0 && guard++ <= LNV_DOCK_MAX_DEPTH + 4u) {
        idx = st->nodes[idx].parent;
    }
    return idx;
}

/* The window that shows what the node is in; NULL: that of the dock. */
static LnvDockFloat_ *lnv_wds_float_of_(const LnvUiDockSpaceState_ *st, int32_t idx)
{
    const int32_t root = lnv_wds_root_of_(st, idx);
    uint32_t i;
    for (i = 0u; root >= 0 && st->floats != NULL && i < LNV_DOCK_MAX_FLOATING; ++i) {
        if (st->floats[i].frame.id != 0u && st->floats[i].root == root) return &st->floats[i];
    }
    return NULL;
}

static LnvDockFloat_ *lnv_wds_panel_float_(const LnvUiDockSpaceState_ *st, int32_t slot)
{
    return slot >= 0 && (uint32_t)slot < st->panels_cap ? lnv_wds_float_of_(st, st->panels[slot].tab_group_idx) : NULL;
}

/* The widget of the window that has the panel. */
static LnvNode lnv_wds_window_(const LnvUiDockSpaceState_ *st, LnvNode dock, int32_t slot)
{
    const LnvDockFloat_ *f = lnv_wds_panel_float_(st, slot);
    return f != NULL ? f->frame : dock;
}

/* Whether the node is the widget of one of the windows of the dock. */
static bool lnv_wds_is_window_(const LnvUi *ui, LnvNode dock, LnvNode node)
{
    const LnvUiNode_ *n = node.id != dock.id ? lnv_ui_get_node_(ui, node) : NULL;
    return node.id == dock.id || (lnv_ui_kind_(ui, n) == LNV_WIDGET_DOCK_SPACE && n->widget_state != NULL &&
                                  ((const LnvUiDockSpaceState_ *)n->widget_state)->owner.id == dock.id);
}

/* For the callbacks of the class, which the widgets of all windows share. */
static bool lnv_wds_ctx_(const LnvUi *ui, LnvNode node, LnvDockCtx_ *cx)
{
    uint32_t i;
    cx->dock = node;
    cx->n = lnv_ui_get_node_(ui, node);
    cx->st = cx->n != NULL ? (LnvUiDockSpaceState_ *)cx->n->widget_state : NULL;
    if (cx->st == NULL) return false;
    cx->root = cx->st->root_node;
    if (cx->st->owner.id == 0u) return true;
    cx->dock = cx->st->owner;
    cx->n = lnv_ui_get_node_(ui, cx->dock);
    cx->st = cx->n != NULL ? (LnvUiDockSpaceState_ *)cx->n->widget_state : NULL;
    cx->root = -1;
    for (i = 0u; cx->st != NULL && cx->st->floats != NULL && i < LNV_DOCK_MAX_FLOATING; ++i) {
        if (cx->st->floats[i].frame.id == node.id) cx->root = cx->st->floats[i].root;
    }
    return cx->st != NULL;
}

static void lnv_wds_mark_(LnvUi *ui, LnvNode dock, const LnvUiDockSpaceState_ *st, uint32_t bits)
{
    uint32_t i;
    lnv_ui_mark_node_dirty_handle_(ui, dock, bits);
    for (i = 0u; st->floats != NULL && i < LNV_DOCK_MAX_FLOATING; ++i) lnv_ui_mark_node_dirty_handle_(ui, st->floats[i].frame, bits);
}

/* The panel whose title the window has: the active one if it is there. */
static int32_t lnv_wds_front_(const LnvUiDockSpaceState_ *st, const LnvDockFloat_ *f)
{
    const int32_t g = lnv_wds_first_tabs_rec_(st, f->root, 0u);
    if (lnv_wds_panel_float_(st, st->active_panel_slot) == f) return st->active_panel_slot;
    return g >= 0 && st->nodes[g].active_tab < st->nodes[g].panel_count ? (int32_t)st->nodes[g].panel_slots[st->nodes[g].active_tab] : -1;
}

static void lnv_wds_copy_title_(const LnvDockPanel_ *p, char out[LNV_DOCK_MAX_TITLE_BYTES + 1u])
{
    if (p->title_len > 0u) memcpy(out, p->title_utf8, p->title_len + 1u);
    else memcpy(out, p->panel_id, p->panel_id_len + 1u);   /* is shorter */
}

/* Every window gets the title of the panel in front. That can run code of the application. */
static LNV_UI_NOINLINE_ void lnv_wds_tell_windows_(LnvUi *ui, LnvNode dock)
{
    LnvUiDockSpaceState_ *st = NULL;
    uint32_t i;
    for (i = 0u; i < LNV_DOCK_MAX_FLOATING; ++i) {
        char title[LNV_DOCK_MAX_TITLE_BYTES + 1u];
        LnvDockFloat_ *f;
        int32_t slot;
        if (lnv_wds_resolve_(ui, dock, &st, NULL) != LNV_OK || st->floats == NULL) return;
        f = &st->floats[i];
        slot = f->frame.id != 0u ? lnv_wds_front_(st, f) : -1;
        if (slot < 0 || st->panels[slot].panel_uid == f->title_uid) continue;
        f->title_uid = st->panels[slot].panel_uid;
        lnv_wds_copy_title_(&st->panels[slot], title);
        lnv_ui_viewport_set_title_(ui, f->viewport, title);
    }
}

static LnvResult lnv_wds_ensure_floats_(LnvUi *ui, LnvUiDockSpaceState_ *st)
{
    const size_t bytes = LNV_DOCK_MAX_FLOATING * sizeof(LnvDockFloat_);
    if (st->floats != NULL) return LNV_OK;
    st->floats = (LnvDockFloat_ *)lnv_alloc(ui->alloc, bytes, LNV_ALIGNOF(LnvDockFloat_));
    if (st->floats == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(st->floats, 0, bytes);
    return LNV_OK;
}

/* The widget of a window that is still to come: it is there, and nobody sees it. */
static LnvResult lnv_wds_new_frame_(LnvUi *ui, LnvNode dock, LnvNode *out)
{
    static const LnvNode none = {0u};
    LnvNode frame = {0u};
    LnvUiNode_ *n;
    LnvResult r = lnv_node_create(ui, LNV_WIDGET_DOCK_SPACE, &frame);
    *out = none;
    if (r != LNV_OK) return r;
    r = lnv_uitree_insert_(ui, dock, frame, none, true, "lnv_dock_space_float_panel");
    n = lnv_ui_get_node_(ui, frame);
    if (r == LNV_OK && (n == NULL || n->widget_state == NULL)) r = LNV_ERR_STALE_HANDLE;
    if (r != LNV_OK) {
        lnv_node_destroy(ui, frame);
        return r;
    }
    ((LnvUiDockSpaceState_ *)n->widget_state)->owner = dock;
    n->flags |= (uint16_t)LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT;
    *out = frame;
    return LNV_OK;
}

static void lnv_wds_show_frame_(LnvUi *ui, LnvNode frame)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, frame);
    if (n == NULL) return;
    n->flags &= (uint16_t)(0xFFFFu ^ LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT);
    lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_ALL);
}

static void lnv_wds_drop_frame_(LnvUi *ui, LnvNode frame)
{
    if (lnv_ui_get_node_(ui, frame) == NULL) return;
    lnv_uitree_detach_internal_(ui, frame);
    lnv_node_destroy(ui, frame);
}

/* ==== The tabs of a group ==================================================================== */

static bool lnv_wds_panel_is_pinned_(const LnvUiDockSpaceState_ *st, uint32_t slot)
{
    return st != NULL && slot < st->panels_cap && st->panels[slot].occupied && st->panels[slot].pinned;
}

/* Single source of truth for visual tab order in a TABS group: pinned first, then unpinned, each by panel_slots index. */
static LNV_UI_NOINLINE_ uint32_t lnv_wds_vis_map_(const LnvUiDockSpaceState_ *st, const LnvDockTreeNode_ *tn,
                                                  uint32_t arg, bool to_vis)
{
    uint32_t i;
    if (tn == NULL || arg >= tn->panel_count) return tn != NULL ? tn->panel_count : 0u;
    if (!to_vis) {
        uint32_t pass, seen = 0u;
        for (pass = 0u; pass < 2u; ++pass) {
            for (i = 0u; i < tn->panel_count; ++i) {
                if (lnv_wds_panel_is_pinned_(st, tn->panel_slots[i]) == (pass == 0u)) {
                    if (seen++ == arg) return i;
                }
            }
        }
        return tn->panel_count;
    }
    {
        uint32_t total_pinned = 0u, pin_before = 0u, unpin_before = 0u;
        bool target_pinned = false;
        for (i = 0u; i < tn->panel_count; ++i) {
            bool pin = lnv_wds_panel_is_pinned_(st, tn->panel_slots[i]);
            if (pin) total_pinned++;
            if (i < arg) {
                if (pin) pin_before++;
                else unpin_before++;
            } else if (i == arg) {
                target_pinned = pin;
            }
        }
        return target_pinned ? pin_before : (total_pinned + unpin_before);
    }
}

static uint32_t lnv_wds_vis_to_tab_(const LnvUiDockSpaceState_ *st, const LnvDockTreeNode_ *tn, uint32_t vis_idx)
{
    return lnv_wds_vis_map_(st, tn, vis_idx, false);
}

static uint32_t lnv_wds_tab_to_vis_(const LnvUiDockSpaceState_ *st, const LnvDockTreeNode_ *tn, uint32_t tab_idx)
{
    return lnv_wds_vis_map_(st, tn, tab_idx, true);
}

static void lnv_wds_collect_panels_rec_(const LnvUiDockSpaceState_ *st, int32_t idx, uint32_t depth,
                                        uint32_t *out_slots, uint32_t *io_count, uint32_t max_count)
{
    const LnvDockTreeNode_ *tn;
    uint32_t v;
    if (idx < 0 || (uint32_t)idx >= st->nodes_cap || depth > LNV_DOCK_MAX_DEPTH + 2u) return;
    tn = &st->nodes[idx];
    if (tn->kind == LNV_DOCK_NODE_TABS_) {
        for (v = 0u; v < tn->panel_count && *io_count < max_count; ++v) {
            uint32_t i = lnv_wds_vis_to_tab_(st, tn, v);
            out_slots[(*io_count)++] = tn->panel_slots[i];
        }
    } else if (tn->kind == LNV_DOCK_NODE_SPLIT_) {
        lnv_wds_collect_panels_rec_(st, tn->child_a, depth + 1u, out_slots, io_count, max_count);
        lnv_wds_collect_panels_rec_(st, tn->child_b, depth + 1u, out_slots, io_count, max_count);
    }
}

/* Collect all docked panels in tree order followed by those of the windows that float (RFC-0023 §2.7). */
static void lnv_wds_collect_all_panels_(const LnvUiDockSpaceState_ *st, uint32_t *out_slots,
                                        uint32_t *io_count, uint32_t max_count)
{
    uint32_t i;
    lnv_wds_collect_panels_rec_(st, st->root_node, 0u, out_slots, io_count, max_count);
    for (i = 0u; st->floats != NULL && i < LNV_DOCK_MAX_FLOATING; ++i) {
        if (st->floats[i].frame.id != 0u) lnv_wds_collect_panels_rec_(st, st->floats[i].root, 0u, out_slots, io_count, max_count);
    }
}

/* Whether the tab of the panel is the one that its group shows. */
static bool lnv_wds_is_shown_(const LnvUiDockSpaceState_ *st, uint32_t slot)
{
    const int32_t idx = st->panels[slot].tab_group_idx;
    const LnvDockTreeNode_ *g = idx >= 0 && (uint32_t)idx < st->nodes_cap ? &st->nodes[idx] : NULL;
    return g != NULL && g->kind == LNV_DOCK_NODE_TABS_ && g->active_tab < g->panel_count && g->panel_slots[g->active_tab] == slot;
}

/* Puts the content of every panel into the window that has it, and synchronizes LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT with the
 * active_tab of each TABS.
 * NEVER calls lnv_node_focus() inside this loop (reentrancy-safe); returns true if caller must
 * move focus back to `dock` at a safe boundary after committing state. */
static bool lnv_wds_sync_visibility_(LnvUi *ui, LnvNode dock, LnvUiDockSpaceState_ *st)
{
    uint32_t i;
    bool need_refocus = false;
    for (i = 0u; i < st->panels_cap; ++i) {
        LnvDockPanel_ *p = &st->panels[i];
        LnvUiNode_ *cn;
        if (!p->occupied) continue;
        cn = lnv_ui_get_node_(ui, p->content);
        if (cn == NULL) continue;
        if (lnv_wds_is_window_(ui, dock, cn->parent)) lnv_uitree_rehang_(ui, p->content, lnv_wds_window_(st, dock, (int32_t)i));
        if (lnv_wds_is_shown_(st, i)) {
            if ((cn->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u) {
                lnv_ui_show_child_(ui, cn, true);
                lnv_ui_mark_node_dirty_(ui, cn, LNV_WDS_DIRTY_TREE_);
            }
        } else {
            if ((cn->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) == 0u) {
                lnv_ui_show_child_(ui, cn, false);
                if (ui->focused_node.id != 0u && lnv_uiev_is_ancestor_ext_(ui, p->content, ui->focused_node)) {
                    need_refocus = true;
                }
                lnv_ui_mark_node_dirty_(ui, cn, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
            }
        }
    }
    return need_refocus;
}

/* Return the panel slot whose visible content subtree currently owns keyboard focus, or -1. */
static int32_t lnv_wds_focused_panel_slot_(const LnvUi *ui, const LnvUiDockSpaceState_ *st)
{
    uint32_t i;
    for (i = 0u; ui->focused_node.id != 0u && i < st->panels_cap; ++i) {
        const LnvDockPanel_ *p = &st->panels[i];
        if (p->occupied && p->content.id != 0u && lnv_wds_is_shown_(st, i) &&
            (ui->focused_node.id == p->content.id || lnv_uiev_is_ancestor_ext_(ui, p->content, ui->focused_node))) {
            return (int32_t)i;
        }
    }
    return -1;
}

/* Determine the target panel for keyboard commands: if focus currently resides inside a visible
 * panel's content subtree, target that panel (so split-screen Ctrl+W / Ctrl+Tab / dock commands
 * act on the focused pane rather than a stale active_panel_slot); otherwise fall back to active_panel_slot. */
static int32_t lnv_wds_target_panel_slot_(const LnvUi *ui, const LnvUiDockSpaceState_ *st)
{
    int32_t focused_slot = lnv_wds_focused_panel_slot_(ui, st);
    if (focused_slot >= 0) return focused_slot;
    if (st != NULL && st->active_panel_slot >= 0 && (uint32_t)st->active_panel_slot < st->panels_cap &&
        st->panels[st->active_panel_slot].occupied) {
        return st->active_panel_slot;
    }
    return -1;
}

/* Iterative pre-order search (bounded by LNV_UI_MAX_DEPTH, zero heap allocation) for the first
 * focusable node inside `content`; falls back to `dock` when the panel has no focusable descendant. */
static LnvNode lnv_wds_find_focus_target_in_panel_(const LnvUi *ui, LnvNode dock, LnvNode content)
{
    LnvNode next_sib[LNV_UI_MAX_DEPTH + 1u];
    uint32_t depth = 0u;
    LnvNode cur = content;

    while (cur.id != 0u) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, cur);
        if (cn != NULL && (cn->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) == 0u &&
            (cn->states & LNV_STATE_DISABLED) == 0u) {
            if (lnv_uiev_node_is_focusable_ext_(ui, cur)) {
                return cur;
            }
            if (cn->first_child.id != 0u && depth < LNV_UI_MAX_DEPTH) {
                LnvNode resume = {0u};
                if (depth > 0u) resume = cn->next_sibling;
                next_sib[depth] = resume;
                depth++;
                cur = cn->first_child;
                continue;
            }
        }
        if (depth == 0u) break;
        if (cn != NULL && cn->next_sibling.id != 0u) {
            cur = cn->next_sibling;
            continue;
        }
        cur.id = 0u;
        while (depth > 0u) {
            cur = next_sib[--depth];
            if (cur.id != 0u) break;
        }
    }
    return dock;
}

/* Move keyboard focus safely across reentrant FOCUS_LOST / FOCUS_GAINED callbacks, falling back to
 * `dock` (or clearing focus) only if `dock` is still alive and `state_gen == expected_gen`. */
static void lnv_wds_move_focus_safely_(LnvUi *ui, LnvNode dock, LnvNode preferred,
                                       LnvFocusReason reason, uint64_t expected_gen)
{
    LnvUiDockSpaceState_ *st = NULL;
    LnvResult fr = lnv_node_focus(ui, preferred, reason);
    if (fr == LNV_OK) return;

    if (preferred.id != dock.id) {
        if (lnv_wds_resolve_(ui, dock, &st, NULL) != LNV_OK || st == NULL || st->state_gen != expected_gen) {
            return;
        }
        fr = lnv_node_focus(ui, dock, reason);
        if (fr == LNV_OK) return;
    }

    if (lnv_wds_resolve_(ui, dock, &st, NULL) == LNV_OK && st != NULL && st->state_gen == expected_gen &&
        lnv_wds_focused_panel_slot_(ui, st) >= 0) {
        LnvNode none = {0u};
        (void)lnv_node_focus(ui, none, reason);
    }
}

static LnvResult lnv_wds_activate_panel_internal_(LnvUi *ui, LnvNode dock, const char *panel_id,
                                                  bool transfer_focus, LnvFocusReason focus_reason);

/* Remove panel slot `p_slot` from its owning TABS group, collapsing empty TABS + parent SPLIT. */
static void lnv_wds_unlink_panel_from_tree_(LnvUi *ui, LnvUiDockSpaceState_ *st, uint32_t p_slot)
{
    int32_t g_idx = st->panels[p_slot].tab_group_idx;
    LnvDockFloat_ *f;
    int32_t *root;
    LnvDockTreeNode_ *g;
    uint32_t i, found_pos = 0u;
    bool found = false;

    if (g_idx < 0 || (uint32_t)g_idx >= st->nodes_cap) return;
    g = &st->nodes[g_idx];
    if (g->kind != LNV_DOCK_NODE_TABS_) return;

    for (i = 0u; i < g->panel_count; ++i) {
        if (g->panel_slots[i] == p_slot) {
            found_pos = i;
            found = true;
            break;
        }
    }
    if (!found) return;

    for (i = found_pos; i + 1u < g->panel_count; ++i) {
        g->panel_slots[i] = g->panel_slots[i + 1u];
    }
    g->panel_count--;
    st->panels[p_slot].tab_group_idx = -1;

    if (g->panel_count > 0u) {
        if (g->active_tab >= g->panel_count) {
            g->active_tab = g->panel_count - 1u;
        } else if (found_pos < g->active_tab) {
            g->active_tab--;
        }
        return;
    }

    /* Collapse empty TABS node g. */
    f = lnv_wds_float_of_(st, g_idx);
    root = f != NULL ? &f->root : &st->root_node;
    if (g->parent < 0) {
        *root = -1;
        if (f == NULL) st->default_center_node = -1;
        lnv_wds_free_node_slot_(ui, st, g_idx);
    } else {
        int32_t par_idx = g->parent;
        LnvDockTreeNode_ *par = &st->nodes[par_idx];
        int32_t sib_idx = (par->child_a == g_idx) ? par->child_b : par->child_a;
        int32_t gp_idx = par->parent;
        if (sib_idx >= 0 && (uint32_t)sib_idx < st->nodes_cap) {
            st->nodes[sib_idx].parent = gp_idx;
        }
        if (gp_idx < 0) {
            *root = sib_idx;
        } else {
            LnvDockTreeNode_ *gp = &st->nodes[gp_idx];
            if (gp->child_a == par_idx) gp->child_a = sib_idx;
            else gp->child_b = sib_idx;
        }
        if (st->dragging_splitter_node == par_idx) st->dragging_splitter_node = -1;
        if (st->hovered_splitter_node == par_idx) st->hovered_splitter_node = -1;
        if (st->focused_splitter_node == par_idx) st->focused_splitter_node = -1;
        lnv_wds_free_node_slot_(ui, st, g_idx);
        lnv_wds_free_node_slot_(ui, st, par_idx);
        if (st->default_center_node == g_idx || st->default_center_node == par_idx) {
            st->default_center_node = lnv_wds_first_tabs_rec_(st, st->root_node, 0u);
        }
    }
}

/* Puts a panel that is in no group into the group `at` (CENTER), or beside the node `at` (the other zones: a group, or a whole tree);
 * `at` < 0: as the first one at `*root`. lnv_wds_make_room_ has been there before, and `slots` is from it. */
static void lnv_wds_link_panel_(LnvUiDockSpaceState_ *st, uint32_t p_slot, int32_t *root, int32_t at, LnvDockDropZone zone,
                                float clamped_ratio, uint32_t *slots)
{
    const bool is_vertical = zone == LNV_DOCK_DROP_TOP || zone == LNV_DOCK_DROP_BOTTOM;
    const bool new_first = zone == LNV_DOCK_DROP_LEFT || zone == LNV_DOCK_DROP_TOP;
    int32_t split_idx = -1, new_tabs_idx, old_parent;
    LnvDockTreeNode_ *sp, *nt;
    if (at >= 0 && zone == LNV_DOCK_DROP_CENTER) {
        LnvDockTreeNode_ *g = &st->nodes[at];
        g->panel_slots[g->panel_count] = p_slot;
        g->active_tab = g->panel_count;
        g->panel_count++;
        st->panels[p_slot].tab_group_idx = at;
        return;
    }

    if (at >= 0) split_idx = lnv_wds_alloc_node_slot_(st, LNV_DOCK_NODE_SPLIT_);
    new_tabs_idx = lnv_wds_alloc_node_slot_(st, LNV_DOCK_NODE_TABS_);
    nt = &st->nodes[new_tabs_idx];
    nt->panel_slots = slots;
    nt->panel_cap = LNV_WDS_FIRST_SLOTS_;
    nt->panel_slots[0] = p_slot;
    nt->panel_count = 1u;
    nt->active_tab = 0u;
    nt->parent = split_idx;
    st->panels[p_slot].tab_group_idx = new_tabs_idx;
    if (at < 0) {
        *root = new_tabs_idx;
        if (root == &st->root_node) st->default_center_node = new_tabs_idx;
        return;
    }

    old_parent = st->nodes[at].parent;
    sp = &st->nodes[split_idx];
    sp->parent = old_parent;
    sp->vertical = is_vertical;
    sp->split_ratio = new_first ? clamped_ratio : (1.0f - clamped_ratio);
    sp->child_a = new_first ? new_tabs_idx : at;
    sp->child_b = new_first ? at : new_tabs_idx;
    st->nodes[at].parent = split_idx;
    if (old_parent < 0) {
        *root = split_idx;
    } else {
        LnvDockTreeNode_ *gp = &st->nodes[old_parent];
        if (gp->child_a == at) gp->child_a = split_idx;
        else gp->child_b = split_idx;
    }
}

/* All memory for lnv_wds_link_panel_. `freed`: so many nodes go when the panel leaves where it is now. */
static LnvResult lnv_wds_make_room_(LnvUi *ui, LnvUiDockSpaceState_ *st, int32_t at, LnvDockDropZone zone, uint32_t freed, uint32_t **out_slots)
{
    const uint32_t need = at < 0 ? 1u : 2u;
    LnvResult r = LNV_OK;
    *out_slots = NULL;
    if (at >= 0 && zone == LNV_DOCK_DROP_CENTER) return lnv_wds_tabs_reserve_(ui, &st->nodes[at], st->nodes[at].panel_count + 1u);
    if (st->node_count + need > LNV_DOCK_MAX_NODES + freed) return LNV_ERR_LIMIT_EXCEEDED;
    if (need > freed) r = lnv_wds_ensure_free_nodes_(ui, st, need - freed);
    if (r != LNV_OK) return r;
    *out_slots = (uint32_t *)lnv_alloc(ui->alloc, LNV_WDS_FIRST_SLOTS_ * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    return *out_slots != NULL ? LNV_OK : LNV_ERR_OUT_OF_MEMORY;
}

static void lnv_wds_free_slots_(LnvUi *ui, uint32_t *slots)
{
    if (slots != NULL) lnv_free(ui->alloc, slots, LNV_WDS_FIRST_SLOTS_ * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
}

/* Whether a panel can go into a window that floats at all. */
static bool lnv_wds_may_float_(const LnvUi *ui, LnvNode dock, bool floatable)
{
    return floatable && lnv_wds_bool_prop_(ui, lnv_ui_get_node_(ui, dock), LNV_PROP_ALLOW_FLOATING, true);
}

/* Whether the layout can take the panel at `to`. `*out_freed`: so many nodes go when it leaves where it is. */
static LnvResult lnv_wds_may_relink_(const LnvUi *ui, LnvNode dock, const LnvUiDockSpaceState_ *st, uint32_t p_slot, const LnvDockPlace_ *to,
                                     uint32_t *out_freed)
{
    const int32_t src = st->panels[p_slot].tab_group_idx;
    const int32_t at = to->group >= 0 ? to->group : to->window >= 0 ? st->floats[to->window].root : st->root_node;
    uint32_t freed = 0u;
    *out_freed = 0u;
    if (src < 0) return LNV_ERR_INVALID_DATA;
    if (to->window >= 0 && !lnv_wds_may_float_(ui, dock, st->panels[p_slot].floatable)) return LNV_ERR_PRECONDITION;
    if (st->nodes[src].panel_count == 1u) freed = st->nodes[src].parent >= 0 ? 2u : 1u;
    *out_freed = freed;
    if (at >= 0 && to->zone != LNV_DOCK_DROP_CENTER) {
        uint32_t deep = lnv_wds_node_depth_(st, at) + lnv_wds_node_height_(st, at, 0u);
        if (freed == 2u && lnv_wds_is_ancestor_node_(st, st->nodes[src].parent, at)) deep--;
        if (deep > LNV_DOCK_MAX_DEPTH || st->node_count + 2u > LNV_DOCK_MAX_NODES + freed) return LNV_ERR_LIMIT_EXCEEDED;
    }
    return LNV_OK;
}

/* Takes the panel from where it is to `to`, which is not where its own group would go; lnv_wds_settle_ has to follow. */
static LnvResult lnv_wds_relink_(LnvUi *ui, LnvNode dock, LnvUiDockSpaceState_ *st, uint32_t p_slot, const LnvDockPlace_ *to)
{
    LnvDockFloat_ *f = to->window >= 0 ? &st->floats[to->window] : NULL;
    int32_t *const root = f != NULL ? &f->root : &st->root_node;
    const int32_t at = to->group >= 0 ? to->group : *root;
    uint32_t *slots = NULL;
    uint32_t freed;
    LnvResult r = lnv_wds_may_relink_(ui, dock, st, p_slot, to, &freed);
    if (r != LNV_OK) return r;
    r = lnv_uitree_may_rehang_(ui, st->panels[p_slot].content, f != NULL ? f->frame : dock, f != NULL);
    if (r == LNV_OK) r = lnv_wds_make_room_(ui, st, at, to->zone, freed, &slots);
    if (r != LNV_OK) return r;
    lnv_wds_unlink_panel_from_tree_(ui, st, p_slot);
    lnv_wds_link_panel_(st, p_slot, root, to->group >= 0 ? to->group : *root, to->zone, to->ratio, slots);
    return LNV_OK;
}

static uint64_t lnv_wds_active_uid_(const LnvUiDockSpaceState_ *st)
{
    const int32_t a = st->active_panel_slot;
    return a >= 0 && (uint32_t)a < st->panels_cap && st->panels[a].occupied ? st->panels[a].panel_uid : 0u;
}

/* After a change of the trees: everything that cannot fail first, and then what can run code of the application, which may do anything
 * there. `was`: the panel that was active before; `id`: the one that onLayoutChange is about, NULL: the active one; `goes`: a content
 * to destroy; `show`: the window of the active panel becomes the one with the keyboard; `left`: windows that have gone already. */
static void lnv_wds_settle_(LnvUi *ui, LnvNode dock, LnvUiDockSpaceState_ *st, uint64_t was, const char *id, LnvNode goes, bool show,
                            const LnvUiViewportDetached_ *left, uint32_t left_count)
{
    LnvDockFloat_ gone[LNV_DOCK_MAX_FLOATING];
    char about[LNV_DOCK_MAX_PANEL_ID_BYTES + 1u] = "", active[LNV_DOCK_MAX_PANEL_ID_BYTES + 1u] = "";
    const uint64_t is = lnv_wds_active_uid_(st);
    const LnvDockFloat_ *f = is != 0u ? lnv_wds_panel_float_(st, st->active_panel_slot) : NULL;
    const LnvNode window = f != NULL ? f->frame : dock;
    const LnvViewportId vp = f != NULL ? f->viewport : LNV_VIEWPORT_MAIN;
    uint32_t gone_count = 0u, i;
    uint64_t gen;
    bool refocus;
    if (is != 0u) memcpy(active, st->panels[st->active_panel_slot].panel_id, st->panels[st->active_panel_slot].panel_id_len + 1u);
    memcpy(about, id != NULL ? id : active, strlen(id != NULL ? id : active) + 1u);
    st->focused_splitter_node = -1;
    gen = ++st->state_gen;
    lnv_wds_mru_note_active_(ui, dock, st);
    refocus = lnv_wds_sync_visibility_(ui, dock, st);
    if (goes.id != 0u && ui->focused_node.id != 0u && lnv_uiev_is_ancestor_ext_(ui, goes, ui->focused_node)) refocus = true;
    lnv_wds_mark_(ui, dock, st, LNV_WDS_DIRTY_TREE_);
    lnv_uisem_notify_structure_(ui, dock);
    for (i = 0u; st->floats != NULL && i < LNV_DOCK_MAX_FLOATING; ++i) {
        LnvDockFloat_ *e = &st->floats[i];
        if (e->frame.id == 0u) continue;
        lnv_uisem_notify_structure_(ui, e->frame);
        if (e->root >= 0) continue;
        if (ui->focused_node.id == e->frame.id) refocus = true;
        gone[gone_count++] = *e;
        memset(e, 0, sizeof(*e));
        st->floating_count--;
    }

    for (i = 0u; i < left_count; ++i) {
        if (ui->focused_node.id == left[i].root.id) refocus = true;
        lnv_ui_viewport_finalize_detached_(ui, &left[i], true);
        lnv_wds_drop_frame_(ui, left[i].root);
    }
    for (i = 0u; i < gone_count; ++i) {
        (void)lnv_ui_viewport_destroy_(ui, gone[i].viewport, true);
        lnv_wds_drop_frame_(ui, gone[i].frame);
    }
    if (goes.id != 0u && lnv_ui_get_node_(ui, goes) != NULL) {
        if (refocus) (void)lnv_node_focus(ui, lnv_ui_get_node_(ui, window) != NULL ? window : dock, LNV_FOCUS_PROGRAM);
        refocus = false;
        if (lnv_ui_get_node_(ui, goes) != NULL) {
            lnv_uitree_detach_internal_(ui, goes);
            lnv_node_destroy(ui, goes);
        }
    }
    if (lnv_wds_resolve_(ui, dock, &st, NULL) != LNV_OK || st->state_gen != gen) return;
    if (show && ui->active_viewport != vp) {
        (void)lnv_ui_set_active_viewport(ui, vp);
        if (lnv_wds_resolve_(ui, dock, &st, NULL) != LNV_OK || st->state_gen != gen) return;
    }
    if (refocus) {
        lnv_wds_move_focus_safely_(ui, dock, window, LNV_FOCUS_PROGRAM, gen);
        if (lnv_wds_resolve_(ui, dock, &st, NULL) != LNV_OK || st->state_gen != gen) return;
    }
    lnv_wds_tell_windows_(ui, dock);
    if (lnv_wds_resolve_(ui, dock, &st, NULL) != LNV_OK || st->state_gen != gen) return;
    if (is != was) {
        lnv_wds_emit_event_(ui, dock, LNV_UI_EVENT_ACTIVE_PANEL_CHANGE, active[0] != '\0' ? active : NULL, strlen(active));
        if (lnv_wds_resolve_(ui, dock, &st, NULL) != LNV_OK || st->state_gen != gen) return;
    }
    lnv_wds_emit_event_(ui, dock, LNV_UI_EVENT_LAYOUT_CHANGE, about[0] != '\0' ? about : NULL, strlen(about));
}

/* ==== Subtree Minimum Size, Measure & Arrange ================================================ */

static void lnv_wds_subtree_min_size_(const LnvUiDockSpaceState_ *st, int32_t idx, uint32_t depth,
                                      float tab_bar_h, float splitter_t,
                                      float *out_min_w, float *out_min_h)
{
    const LnvDockTreeNode_ *tn;
    *out_min_w = 0.0f;
    *out_min_h = 0.0f;
    if (idx < 0 || (uint32_t)idx >= st->nodes_cap || depth > LNV_DOCK_MAX_DEPTH + 2u) return;
    tn = &st->nodes[idx];
    if (tn->kind == LNV_DOCK_NODE_TABS_) {
        uint32_t i;
        float mw = 0.0f, mh = 0.0f;
        for (i = 0u; i < tn->panel_count; ++i) {
            const LnvDockPanel_ *p = &st->panels[tn->panel_slots[i]];
            if (p->min_width_dip > mw) mw = p->min_width_dip;
            if (p->min_height_dip > mh) mh = p->min_height_dip;
        }
        *out_min_w = mw;
        *out_min_h = mh + tab_bar_h;
    } else if (tn->kind == LNV_DOCK_NODE_SPLIT_) {
        float aw = 0.0f, ah = 0.0f, bw = 0.0f, bh = 0.0f;
        lnv_wds_subtree_min_size_(st, tn->child_a, depth + 1u, tab_bar_h, splitter_t, &aw, &ah);
        lnv_wds_subtree_min_size_(st, tn->child_b, depth + 1u, tab_bar_h, splitter_t, &bw, &bh);
        if (!tn->vertical) {
            *out_min_w = aw + splitter_t + bw;
            *out_min_h = fmaxf(ah, bh);
        } else {
            *out_min_w = fmaxf(aw, bw);
            *out_min_h = ah + splitter_t + bh;
        }
    }
}

static void lnv_wds_compute_split_extents_(float avail, float ratio, float min_a, float min_b,
                                           float *out_a, float *out_b)
{
    float ea, eb;
    if (avail <= 0.0f) {
        *out_a = 0.0f;
        *out_b = 0.0f;
        return;
    }
    ea = avail * ratio;
    if (min_a + min_b <= avail) {
        if (ea < min_a) ea = min_a;
        if (avail - ea < min_b) ea = avail - min_b;
    } else if (min_a + min_b > 0.0f) {
        ea = avail * (min_a / (min_a + min_b));
    }
    if (ea < 0.0f) ea = 0.0f;
    if (ea > avail) ea = avail;
    eb = avail - ea;
    *out_a = ea;
    *out_b = eb;
}

/* The two halves of `area`, `a` and `b`, and the splitter between them, which are not smaller than `min_a` and `min_b` if they can be. */
static void lnv_wds_split_rects_(bool vertical, float ratio, LnvVec2 min_a, LnvVec2 min_b, LnvRect area, float splitter_t,
                                 LnvRect *a, LnvRect *splitter, LnvRect *b)
{
    float ea = 0.0f, eb = 0.0f;
    if (!vertical) {
        const float t = fminf(splitter_t, area.w);
        lnv_wds_compute_split_extents_(fmaxf(0.0f, area.w - t), ratio, min_a.x, min_b.x, &ea, &eb);
        *a = lnv_rect(area.x, area.y, ea, area.h);
        *splitter = lnv_rect(area.x + ea, area.y, t, area.h);
        *b = lnv_rect(area.x + ea + t, area.y, eb, area.h);
    } else {
        const float t = fminf(splitter_t, area.h);
        lnv_wds_compute_split_extents_(fmaxf(0.0f, area.h - t), ratio, min_a.y, min_b.y, &ea, &eb);
        *a = lnv_rect(area.x, area.y, area.w, ea);
        *splitter = lnv_rect(area.x, area.y + ea, area.w, t);
        *b = lnv_rect(area.x, area.y + ea + t, area.w, eb);
    }
}

static void lnv_wds_arrange_rec_(const LnvWidgetSelf *self, const LnvUiNode_ *n, LnvUiDockSpaceState_ *st,
                                 int32_t idx, uint32_t depth, LnvRect area,
                                 float tab_bar_h, float splitter_t, bool allow_close, bool is_rtl)
{
    LnvDockTreeNode_ *tn;
    if (idx < 0 || (uint32_t)idx >= st->nodes_cap || depth > LNV_DOCK_MAX_DEPTH + 2u) return;
    tn = &st->nodes[idx];
    tn->bounds_rect = area;

    if (tn->kind == LNV_DOCK_NODE_SPLIT_) {
        LnvVec2 min_a, min_b;
        LnvRect ra, rb;
        lnv_wds_subtree_min_size_(st, tn->child_a, depth + 1u, tab_bar_h, splitter_t, &min_a.x, &min_a.y);
        lnv_wds_subtree_min_size_(st, tn->child_b, depth + 1u, tab_bar_h, splitter_t, &min_b.x, &min_b.y);
        lnv_wds_split_rects_(tn->vertical, tn->split_ratio, min_a, min_b, area, splitter_t, &ra, &tn->splitter_rect, &rb);
        lnv_wds_arrange_rec_(self, n, st, tn->child_a, depth + 1u, ra, tab_bar_h, splitter_t, allow_close, is_rtl);
        lnv_wds_arrange_rec_(self, n, st, tn->child_b, depth + 1u, rb, tab_bar_h, splitter_t, allow_close, is_rtl);
        return;
    }

    if (tn->kind == LNV_DOCK_NODE_TABS_) {
        float bh = fminf(tab_bar_h, area.h);
        float x_cur;
        uint32_t i;
        float tab_w;
        tn->tab_bar_rect = lnv_rect(area.x, area.y, area.w, bh);
        tn->content_rect = lnv_rect(area.x, area.y + bh, area.w, fmaxf(0.0f, area.h - bh));

        if (tn->panel_count > 0u) {
            tab_w = area.w / (float)tn->panel_count;
            if (tab_w > LNV_WDS_MAX_TAB_W) tab_w = LNV_WDS_MAX_TAB_W;
            if (tab_w < LNV_WDS_MIN_TAB_W && area.w >= LNV_WDS_MIN_TAB_W * (float)tn->panel_count) {
                tab_w = LNV_WDS_MIN_TAB_W;
            }
            x_cur = is_rtl ? (area.x + area.w) : area.x;
            for (i = 0u; i < tn->panel_count; ++i) {
                uint32_t tab_idx = lnv_wds_vis_to_tab_(st, tn, i);
                LnvDockPanel_ *p = &st->panels[tn->panel_slots[tab_idx]];
                float tx = is_rtl ? (x_cur - tab_w) : x_cur;
                bool show_close = allow_close && p->closable && !p->pinned && tab_w >= LNV_WDS_CLOSE_SZ + 14.0f;
                p->tab_rect = lnv_rect(tx, area.y, tab_w, bh);
                if (show_close) {
                    float cx = is_rtl ? (tx + 5.0f) : (tx + tab_w - LNV_WDS_CLOSE_SZ - 5.0f);
                    float cy = area.y + (bh - LNV_WDS_CLOSE_SZ) * 0.5f;
                    p->close_rect = lnv_rect(cx, cy, LNV_WDS_CLOSE_SZ, LNV_WDS_CLOSE_SZ);
                } else {
                    p->close_rect = lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
                }
                x_cur = is_rtl ? (x_cur - tab_w) : (x_cur + tab_w);

                if (tab_idx == tn->active_tab) {
                    LnvUiNode_ *cn = lnv_ui_get_node_(self->ui, p->content);
                    if (cn != NULL && cn->layout_cache.visibility == 0u) {
                        LnvConstraints cc;
                        cc.min_width = 0.0f;
                        cc.max_width = tn->content_rect.w;
                        cc.min_height = 0.0f;
                        cc.max_height = tn->content_rect.h;
                        (void)lnv_uilay_measure_node_ext_(self->ui, cn, cc);
                        lnv_widget_arrange_child(self, p->content, tn->content_rect);
                    }
                }
            }
        }
    }
}

/* ==== Draw =================================================================================== */

typedef struct LnvDockInk_ {
    LnvColor8 bar, active, hover, border, fg, muted, accent;
} LnvDockInk_;

static LnvDockInk_ lnv_wds_ink_(const LnvUi *ui, const LnvUiNode_ *n)
{
    LnvDockInk_ ink;
    ink.bar = lnv_w_theme_color_(ui, n, "color.surfaceSubtle", lnv_color8(239u, 242u, 246u, 255u));
    ink.active = lnv_w_theme_color_(ui, n, "color.surface", lnv_color8(255u, 255u, 255u, 255u));
    ink.hover = lnv_w_theme_color_(ui, n, "color.surfaceHover", lnv_color8(230u, 234u, 240u, 255u));
    ink.border = lnv_w_theme_color_(ui, n, "color.border", lnv_color8(203u, 210u, 220u, 255u));
    ink.fg = lnv_w_effective_fg_(ui, n);
    ink.muted = lnv_w_theme_color_(ui, n, "color.textMuted", lnv_color8(90u, 100u, 114u, 255u));
    ink.accent = lnv_w_theme_color_(ui, n, "color.accent", lnv_color8(37u, 99u, 235u, 255u));
    return ink;
}

/* What is behind the tabs. */
static void lnv_wds_draw_bar_(const LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas, LnvRect bar, const LnvDockInk_ *ink)
{
    const LnvPaint back = lnv_paint_solid(ink->bar), line = lnv_paint_solid(ink->border);
    lnv_canvas_fill_rect(canvas, bar, &back);
    lnv_canvas_fill_rect(canvas, lnv_w_snap_hrule_(bar.x, bar.y + bar.h - 1.0f, bar.w, 1.0f, lnv_ui_effective_content_scale_(ui, n->self_handle)),
                         &line);
}

/* The tab `tab_idx` of `tn`, in the widget `n` at `bounds`. */
static void lnv_wds_draw_tab_(LnvUi *ui, const LnvUiNode_ *n, LnvUiDockSpaceState_ *st, LnvCanvas *canvas, LnvRect bounds,
                              const LnvDockTreeNode_ *tn, uint32_t tab_idx, const LnvDockInk_ *ink, bool allow_close, bool is_rtl)
{
    const LnvPaint line = lnv_paint_solid(ink->border);
    uint32_t p_slot = tn->panel_slots[tab_idx];
    LnvDockPanel_ *p = &st->panels[p_slot];
    bool is_group_active = (tab_idx == tn->active_tab);
    bool is_dock_active = ((int32_t)p_slot == st->active_panel_slot);
    bool is_hovered = ((int32_t)p_slot == st->hovered_panel_slot);
    bool is_tab_focused = is_dock_active && st->focused_splitter_node < 0 && (n->states & LNV_STATE_FOCUSED) != 0u;
    bool show_trail = p->pinned ? (p->tab_rect.w >= LNV_WDS_CLOSE_SZ + 14.0f)
                                : (allow_close && p->closable && p->close_rect.w > 0.0f);
    bool inline_dot = p->dirty && (p->pinned || !allow_close || !p->closable);
    LnvRect tr = lnv_rect(bounds.x + p->tab_rect.x, bounds.y + p->tab_rect.y,
                          p->tab_rect.w, p->tab_rect.h);
    const char *label = (p->title_len > 0u) ? p->title_utf8 : p->panel_id;
    size_t label_len = (p->title_len > 0u) ? p->title_len : p->panel_id_len;
    LnvUiTextParams_ tp;
    LnvMeasureResult tm;
    float text_x, text_w, text_y;
    float trail_res = show_trail ? (LNV_WDS_CLOSE_SZ + 6.0f) : 0.0f;
    float dot_res = inline_dot ? (LNV_WDS_DOT_SZ + 5.0f) : 0.0f;
    bool show_icon = (p->icon_len > 0u) &&
                     (tr.w - LNV_WDS_TAB_PAD_X * 2.0f - trail_res - dot_res >=
                      LNV_WDS_ICON_SZ + LNV_WDS_ICON_GAP + LNV_WDS_ICON_MIN_TEXT_W);
    float icon_res = show_icon ? (LNV_WDS_ICON_SZ + LNV_WDS_ICON_GAP) : 0.0f;
    LnvColor8 tcol = is_group_active ? ink->fg : ink->muted;
    LnvColor8 dcol = ink->accent;

    if (is_group_active) {
        LnvPaint ap = lnv_paint_solid(ink->active);
        lnv_canvas_fill_rect(canvas, tr, &ap);
        if (is_dock_active) {
            LnvPaint acp = lnv_paint_solid(ink->accent);
            lnv_canvas_fill_rect(canvas, lnv_rect(tr.x, tr.y, tr.w, 2.0f), &acp);
        }
    } else if (is_hovered) {
        LnvPaint hp = lnv_paint_solid(ink->hover);
        lnv_canvas_fill_rect(canvas, tr, &hp);
        tcol = lnv_w_on_fill_(ui, n, tcol, ink->hover);
        dcol = lnv_w_on_fill_(ui, n, dcol, ink->hover);
    }

    lnv_canvas_fill_rect(canvas, lnv_w_snap_vrule_(tr.x + tr.w - 1.0f, tr.y + 4.0f, 1.0f,
                                                   fmaxf(0.0f, tr.h - 8.0f),
                                                   lnv_ui_effective_content_scale_(ui, n->self_handle)), &line);

    if (show_icon && lnv_ui_icon_exists(ui, p->icon_name)) {
        float ix = is_rtl ? (tr.x + tr.w - LNV_WDS_TAB_PAD_X - LNV_WDS_ICON_SZ)
                          : (tr.x + LNV_WDS_TAB_PAD_X);
        float iy = tr.y + (tr.h - LNV_WDS_ICON_SZ) * 0.5f;
        lnv_ui_icon_mark_needed_(ui, p->icon_name);
        lnv_ui_icon_draw_(ui, canvas, p->icon_name,
                          lnv_rect(ix, iy, LNV_WDS_ICON_SZ, LNV_WDS_ICON_SZ), tcol);
    }

    memset(&tp, 0, sizeof(tp));
    tp.text = label;
    tp.text_len = label_len;
    tp.max_width = fmaxf(8.0f, tr.w - LNV_WDS_TAB_PAD_X * 2.0f - trail_res - dot_res - icon_res);
    tp.wrap = 0u;
    tp.overflow = 1u;
    tp.max_lines = 1u;
    tm = lnv_w_text_cache_measure_(ui, n, &p->title_tc, &tp);

    text_w = tp.max_width;
    text_x = is_rtl ? (tr.x + (show_trail ? (LNV_WDS_CLOSE_SZ + 10.0f) : LNV_WDS_TAB_PAD_X) + dot_res)
                    : (tr.x + LNV_WDS_TAB_PAD_X + icon_res);
    text_y = tr.y + (tr.h - tm.size.y) * 0.5f;
    lnv_w_text_cache_draw_(ui, canvas, &p->title_tc, lnv_vec2(text_x, text_y),
                           lnv_rect(text_x, tr.y, text_w, tr.h), true, tcol);

    if (inline_dot) {
        float drawn_w = fminf(tm.size.x, text_w);
        float dx = is_rtl ? (text_x - 4.0f - LNV_WDS_DOT_SZ) : (text_x + drawn_w + 4.0f);
        float dy = tr.y + (tr.h - LNV_WDS_DOT_SZ) * 0.5f;
        LnvPaint pdot = lnv_paint_solid(dcol);
        lnv_canvas_fill_ellipse(canvas, lnv_rect(dx, dy, LNV_WDS_DOT_SZ, LNV_WDS_DOT_SZ), &pdot);
    }

    if (p->pinned && show_trail) {
        float px = is_rtl ? (tr.x + 5.0f) : (tr.x + tr.w - LNV_WDS_CLOSE_SZ - 5.0f);
        float py = tr.y + (tr.h - LNV_WDS_CLOSE_SZ) * 0.5f;
        lnv_ui_icon_draw_(ui, canvas, "pin", lnv_rect(px, py, LNV_WDS_CLOSE_SZ, LNV_WDS_CLOSE_SZ), tcol);
    } else if (allow_close && p->closable && !p->pinned && p->close_rect.w > 0.0f) {
        LnvRect cr = lnv_rect(bounds.x + p->close_rect.x, bounds.y + p->close_rect.y,
                              p->close_rect.w, p->close_rect.h);
        if (!p->dirty || is_hovered || is_tab_focused) {
            LnvColor8 ccol = ((int32_t)p_slot == st->hovered_close_slot) ? ink->fg : ink->muted;
            if (!is_group_active && is_hovered) ccol = lnv_w_on_fill_(ui, n, ccol, ink->hover);
            lnv_ui_icon_draw_(ui, canvas, "close", cr, ccol);
        } else {
            float dx = cr.x + (cr.w - LNV_WDS_DOT_SZ) * 0.5f;
            float dy = cr.y + (cr.h - LNV_WDS_DOT_SZ) * 0.5f;
            LnvPaint pdot = lnv_paint_solid(dcol);
            lnv_canvas_fill_ellipse(canvas, lnv_rect(dx, dy, LNV_WDS_DOT_SZ, LNV_WDS_DOT_SZ), &pdot);
        }
    }
}

static void lnv_wds_draw_rec_(const LnvWidgetSelf *self, const LnvUiNode_ *n, LnvUiDockSpaceState_ *st,
                              LnvCanvas *canvas, LnvRect bounds, int32_t idx, uint32_t depth,
                              const LnvDockInk_ *ink, bool allow_close, bool is_rtl)
{
    const LnvDockTreeNode_ *tn;
    uint32_t i;
    if (idx < 0 || (uint32_t)idx >= st->nodes_cap || depth > LNV_DOCK_MAX_DEPTH + 2u) return;
    tn = &st->nodes[idx];
    if (tn->kind == LNV_DOCK_NODE_SPLIT_) {
        const LnvRect sr = lnv_rect(bounds.x + tn->splitter_rect.x, bounds.y + tn->splitter_rect.y, tn->splitter_rect.w, tn->splitter_rect.h);
        const LnvPaint sp = lnv_paint_solid(st->dragging_splitter_node == idx || st->hovered_splitter_node == idx ? ink->accent : ink->border);
        lnv_canvas_fill_rect(canvas, sr, &sp);
        lnv_wds_draw_rec_(self, n, st, canvas, bounds, tn->child_a, depth + 1u, ink, allow_close, is_rtl);
        lnv_wds_draw_rec_(self, n, st, canvas, bounds, tn->child_b, depth + 1u, ink, allow_close, is_rtl);
        return;
    }
    if (tn->kind == LNV_DOCK_NODE_TABS_) {
        const LnvRect bar = lnv_rect(bounds.x + tn->tab_bar_rect.x, bounds.y + tn->tab_bar_rect.y, tn->tab_bar_rect.w, tn->tab_bar_rect.h);
        lnv_wds_draw_bar_(self->ui, n, canvas, bar, ink);
        lnv_uidraw_push_clip_rect_(self->ui, canvas, bar);
        for (i = 0u; i < tn->panel_count; ++i) {
            lnv_wds_draw_tab_(self->ui, n, st, canvas, bounds, tn, lnv_wds_vis_to_tab_(st, tn, i), ink, allow_close, is_rtl);
        }
        lnv_canvas_pop(canvas);
    }
}

/* ==== Hit Testing Helpers (Local DIP) ======================================================== */

static int32_t lnv_wds_hit_splitter_rec_(const LnvUiDockSpaceState_ *st, int32_t idx, uint32_t depth, LnvVec2 pt)
{
    const LnvDockTreeNode_ *tn;
    LnvRect hr;
    int32_t r;
    if (idx < 0 || (uint32_t)idx >= st->nodes_cap || depth > LNV_DOCK_MAX_DEPTH + 2u) return -1;
    tn = &st->nodes[idx];
    if (tn->kind != LNV_DOCK_NODE_SPLIT_) return -1;
    hr = tn->splitter_rect;
    if (!tn->vertical && hr.w < LNV_WDS_SPLITTER_HIT_MIN) {
        float pad = (LNV_WDS_SPLITTER_HIT_MIN - hr.w) * 0.5f;
        hr.x -= pad;
        hr.w += pad * 2.0f;
    } else if (tn->vertical && hr.h < LNV_WDS_SPLITTER_HIT_MIN) {
        float pad = (LNV_WDS_SPLITTER_HIT_MIN - hr.h) * 0.5f;
        hr.y -= pad;
        hr.h += pad * 2.0f;
    }
    if (lnv_wds_pt_in_(pt, hr)) return idx;
    r = lnv_wds_hit_splitter_rec_(st, tn->child_a, depth + 1u, pt);
    if (r >= 0) return r;
    return lnv_wds_hit_splitter_rec_(st, tn->child_b, depth + 1u, pt);
}

static bool lnv_wds_hit_tab_rec_(const LnvUiDockSpaceState_ *st, int32_t idx, uint32_t depth, LnvVec2 pt,
                                 bool allow_close, int32_t *out_panel_slot, bool *out_on_close)
{
    const LnvDockTreeNode_ *tn;
    uint32_t i;
    if (idx < 0 || (uint32_t)idx >= st->nodes_cap || depth > LNV_DOCK_MAX_DEPTH + 2u) return false;
    tn = &st->nodes[idx];
    if (tn->kind == LNV_DOCK_NODE_SPLIT_) {
        if (lnv_wds_hit_tab_rec_(st, tn->child_a, depth + 1u, pt, allow_close, out_panel_slot, out_on_close)) return true;
        return lnv_wds_hit_tab_rec_(st, tn->child_b, depth + 1u, pt, allow_close, out_panel_slot, out_on_close);
    }
    if (tn->kind == LNV_DOCK_NODE_TABS_ && lnv_wds_pt_in_(pt, tn->tab_bar_rect)) {
        for (i = 0u; i < tn->panel_count; ++i) {
            uint32_t p_slot = tn->panel_slots[i];
            const LnvDockPanel_ *p = &st->panels[p_slot];
            if (lnv_wds_pt_in_(pt, p->tab_rect)) {
                *out_panel_slot = (int32_t)p_slot;
                *out_on_close = (allow_close && p->closable && !p->pinned && lnv_wds_pt_in_(pt, p->close_rect));
                return true;
            }
        }
    }
    return false;
}

static int32_t lnv_wds_first_splitter_rec_(const LnvUiDockSpaceState_ *st, int32_t idx)
{
    if (idx < 0 || (uint32_t)idx >= st->nodes_cap) return -1;
    return (st->nodes[idx].kind == LNV_DOCK_NODE_SPLIT_) ? idx : -1;
}

/* ==== Widget Callbacks ======================================================================= */

static LnvResult lnv_wds_init_(const LnvWidgetSelf *self)
{
    LnvUiDockSpaceState_ *st = (LnvUiDockSpaceState_ *)self->state;
    if (st == NULL) return LNV_ERR_STALE_HANDLE;
    memset(st, 0, sizeof(*st));
    st->root_node = -1;
    st->default_center_node = -1;
    st->active_panel_slot = -1;
    st->hovered_panel_slot = -1;
    st->hovered_close_slot = -1;
    st->hovered_splitter_node = -1;
    st->dragging_splitter_node = -1;
    st->focused_splitter_node = -1;
    lnv_vec_init(&st->mru, self->ui->alloc, sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    lnv_strbuf_init(&st->sem_desc, self->ui->alloc);
    return LNV_OK;
}

static void lnv_wds_fini_(const LnvWidgetSelf *self)
{
    LnvUiDockSpaceState_ *st = (LnvUiDockSpaceState_ *)self->state;
    uint32_t i;
    if (st == NULL) return;
    if (self->ui->tab_switch != NULL) lnv_uitsw_node_leaving_(self->ui, self->node);
    lnv_wdd_free_(self->ui, st);
    lnv_vec_destroy(&st->mru);
    lnv_strbuf_destroy(&st->sem_desc);
    /* Note: attached panel content subtrees are reclaimed automatically by lnv_uitree_reclaim_rec_. */
    if (st->panels != NULL) {
        for (i = 0u; i < st->panels_cap; ++i) {
            if (!st->panels[i].occupied) continue;
            lnv_wds_free_panel_meta_(self->ui, &st->panels[i]);
        }
        lnv_free(self->ui->alloc, st->panels, (size_t)st->panels_cap * sizeof(LnvDockPanel_), LNV_ALIGNOF(LnvDockPanel_));
    }
    if (st->floats != NULL) lnv_free(self->ui->alloc, st->floats, LNV_DOCK_MAX_FLOATING * sizeof(LnvDockFloat_), LNV_ALIGNOF(LnvDockFloat_));
    if (st->nodes != NULL) {
        for (i = 0u; i < st->nodes_cap; ++i) {
            if (st->nodes[i].panel_slots != NULL) {
                lnv_free(self->ui->alloc, st->nodes[i].panel_slots,
                         (size_t)st->nodes[i].panel_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
            }
        }
        lnv_free(self->ui->alloc, st->nodes, (size_t)st->nodes_cap * sizeof(LnvDockTreeNode_),
                 LNV_ALIGNOF(LnvDockTreeNode_));
    }
    memset(st, 0, sizeof(*st));
}

static LnvMeasureResult lnv_wds_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvDockCtx_ cx;
    float min_w = 0.0f, min_h = 0.0f;
    float tab_bar_h = 28.0f, splitter_t = 4.0f;
    LnvMeasureResult mr;
    if (lnv_wds_ctx_(self->ui, self->node, &cx)) {
        const LnvUiDockSpaceState_ *st = cx.st;
        uint32_t i;
        lnv_ui_icon_mark_needed_(self->ui, "close");
        lnv_ui_icon_mark_needed_(self->ui, "pin");
        for (i = 0u; i < st->panels_cap; ++i) { /* one of them may have been registered only after the panel came */
            if (st->panels[i].occupied) lnv_ui_icon_mark_needed_(self->ui, st->panels[i].icon_name);
        }
        tab_bar_h = lnv_wds_float_prop_(self->ui, cx.n, LNV_PROP_TAB_BAR_HEIGHT, 28.0f, 18.0f);
        splitter_t = lnv_wds_float_prop_(self->ui, cx.n, LNV_PROP_SPLITTER_THICKNESS, 4.0f, 2.0f);
        if (cx.root >= 0) {
            lnv_wds_subtree_min_size_(st, cx.root, 0u, tab_bar_h, splitter_t, &min_w, &min_h);
        }
    }
    mr.size.x = isfinite(c.max_width) ? fmaxf(c.min_width, fminf(c.max_width, fmaxf(min_w, 240.0f)))
                                      : fmaxf(c.min_width, fmaxf(min_w, 240.0f));
    mr.size.y = isfinite(c.max_height) ? fmaxf(c.min_height, fminf(c.max_height, fmaxf(min_h, 160.0f)))
                                       : fmaxf(c.min_height, fmaxf(min_h, 160.0f));
    mr.baseline = NAN;
    return mr;
}

static void lnv_wds_arrange_(const LnvWidgetSelf *self, LnvRect content_rect)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvDockCtx_ cx;
    float tab_bar_h, splitter_t;
    bool allow_close, is_rtl;
    if (n == NULL || !lnv_wds_ctx_(self->ui, self->node, &cx)) return;
    /* ui_layout.c:432-449 already deducted border + padding into content_rect; do NOT deduct twice. */
    tab_bar_h = lnv_wds_float_prop_(self->ui, cx.n, LNV_PROP_TAB_BAR_HEIGHT, 28.0f, 18.0f);
    splitter_t = lnv_wds_float_prop_(self->ui, cx.n, LNV_PROP_SPLITTER_THICKNESS, 4.0f, 2.0f);
    allow_close = lnv_wds_bool_prop_(self->ui, cx.n, LNV_PROP_ALLOW_CLOSE, true);
    is_rtl = (n->layout_cache.direction == 2u);
    if (cx.root >= 0) {
        lnv_wds_arrange_rec_(self, n, cx.st, cx.root, 0u, content_rect, tab_bar_h, splitter_t, allow_close, is_rtl);
    }
}

static void lnv_wds_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvDockCtx_ cx;
    LnvColor8 bg_col;
    LnvPaint bg_paint;
    LnvRect cr_abs;
    bool allow_close, is_rtl;
    if (n == NULL || !lnv_wds_ctx_(self->ui, self->node, &cx)) return;
    bg_col = lnv_w_theme_color_(self->ui, n, "color.surface", lnv_color8(255u, 255u, 255u, 255u));
    bg_paint = lnv_paint_solid(bg_col);
    cr_abs = lnv_w_content_rect_(n, bounds);
    lnv_canvas_fill_rect(canvas, cr_abs, &bg_paint);
    allow_close = lnv_wds_bool_prop_(self->ui, cx.n, LNV_PROP_ALLOW_CLOSE, true);
    is_rtl = (n->layout_cache.direction == 2u);
    if (cx.root >= 0) {
        const LnvDockInk_ ink = lnv_wds_ink_(self->ui, n);
        lnv_wds_draw_rec_(self, n, cx.st, canvas, bounds, cx.root, 0u, &ink, allow_close, is_rtl);
    }
    lnv_w_draw_focus_ring_(self->ui, n, canvas, bounds, lnv_corner_radii(2.0f));
}

/* Ends the drag of a splitter and tells the app when the layout changed. The node may be gone afterwards. */
static void lnv_wds_end_splitter_drag_(LnvUi *ui, LnvNode node, LnvUiDockSpaceState_ *st)
{
    bool changed = st->drag_ratio_changed;
    const char *act_id = NULL;
    size_t act_len = 0u;
    st->dragging_splitter_node = -1;
    st->drag_ratio_changed = false;
    if (!changed) return;
    if (st->active_panel_slot >= 0 && (uint32_t)st->active_panel_slot < st->panels_cap &&
        st->panels[st->active_panel_slot].occupied) {
        act_id = st->panels[st->active_panel_slot].panel_id;
        act_len = st->panels[st->active_panel_slot].panel_id_len;
    }
    lnv_wds_emit_event_(ui, node, LNV_UI_EVENT_LAYOUT_CHANGE, act_id, act_len);
}

static bool lnv_wds_on_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n;
    LnvUiDockSpaceState_ *st;
    LnvDockCtx_ cx;
    bool allow_close;
    if (event == NULL || !lnv_wds_ctx_(ui, self->node, &cx)) return false;
    st = cx.st;
    n = cx.n;
    /* Before the check for a disabled widget: a cancel ends the drag of one that was disabled or hidden meanwhile. */
    if (event->type == LNV_UI_EVENT_POINTER_CANCEL && st->dragging_splitter_node >= 0) {
        if (event->input != NULL) lnv_ui_release_pointer(ui, event->input->u.pointer.pointer_id);
        lnv_wds_end_splitter_drag_(ui, cx.dock, st);
        return true;
    }
    if ((n->states & LNV_STATE_DISABLED) != 0u) return false;
    allow_close = lnv_wds_bool_prop_(ui, n, LNV_PROP_ALLOW_CLOSE, true);

    /* What happens in a window that floats comes to the dock as well: the keys are for the dock, and everything else has been in its own
     * window. */
    if ((event->type == LNV_UI_EVENT_KEY_DOWN) != (self->node.id == cx.dock.id) &&
        (event->type == LNV_UI_EVENT_KEY_DOWN || lnv_ui_node_viewport_(ui, event->target) != lnv_ui_node_viewport_(ui, self->node))) {
        return false;
    }

    /* A tab is dragged: with the mouse at once, with a finger when it has rested. */
    if ((event->type == LNV_UI_EVENT_DRAG_START || event->type == LNV_UI_EVENT_LONG_PRESS) && st->begin_drag != NULL &&
        event->target.id == self->node.id) {
        const LnvDragEventArgs *da = event->type == LNV_UI_EVENT_DRAG_START ? (const LnvDragEventArgs *)event->args : NULL;
        if (da != NULL && da->pointer_type == LNV_POINTER_TOUCH) return false;
        return st->begin_drag(ui, cx.dock, self->node,
                              da != NULL ? lnv_uiev_vp_to_local_(ui, lnv_ui_get_node_(ui, self->node), da->start) : event->position);
    }

    /* Keyboard equivalent paths (RFC-0023 §2.7 Rev4): work when DockSpace or any descendant has focus. */
    if (event->type == LNV_UI_EVENT_KEY_DOWN && event->input != NULL) {
        const LnvKeyEventData *ke = &event->input->u.key;
        bool ctrl_only = ((ke->mods & LNV_MOD_CTRL) != 0u) && ((ke->mods & (LNV_MOD_ALT | LNV_MOD_SUPER)) == 0u);
        int32_t target_slot = lnv_wds_target_panel_slot_(ui, st);

        /* Ctrl+Tab (forward) / Ctrl+Shift+Tab (reverse): explicitly LNV_MOD_CTRL, NEVER LNV_MOD_PRIMARY.
         * Default MRU uses shared switcher popup; LINEAR cycles docked panels in visual tree order then floating. */
        if (ke->key == LNV_KEY_TAB && ctrl_only && st->panel_count > 0u) {
            if (lnv_wds_enum_prop_(ui, n, LNV_PROP_TAB_SWITCH_MODE, LNV_PROP_TAB_SWITCH_MODE_MRU) ==
                LNV_PROP_TAB_SWITCH_MODE_MRU) {
                int step = ((ke->mods & LNV_MOD_SHIFT) != 0u) ? -1 : +1;
                return lnv_uitsw_begin_(ui, self->node, lnv_wds_switch_ops_(), step, event->input->timestamp_ns);
            }
            {
                uint32_t ordered[LNV_DOCK_MAX_PANELS];
                uint32_t cnt = 0u, i, cur_pos = 0u, next_pos;
                char next_id[LNV_DOCK_MAX_PANEL_ID_BYTES + 1u];
                lnv_wds_collect_all_panels_(st, ordered, &cnt, LNV_DOCK_MAX_PANELS);
                if (cnt == 0u) return false;
                for (i = 0u; i < cnt; ++i) {
                    if ((int32_t)ordered[i] == target_slot) {
                        cur_pos = i;
                        break;
                    }
                }
                if ((ke->mods & LNV_MOD_SHIFT) != 0u) {
                    next_pos = (cur_pos == 0u) ? (cnt - 1u) : (cur_pos - 1u);
                } else {
                    next_pos = (cur_pos + 1u) % cnt;
                }
                {
                    const LnvDockPanel_ *np = &st->panels[ordered[next_pos]];
                    memcpy(next_id, np->panel_id, np->panel_id_len + 1u);
                }
                (void)lnv_wds_activate_panel_internal_(ui, self->node, next_id, true, LNV_FOCUS_TAB);
                return true;
            }
        }

        /* Ctrl+W (or Delete when DockSpace itself holds focus): close request ONLY (never auto-remove).
         * Targets the focused pane in split layouts rather than a stale active_panel_slot. */
        if ((((ke->key == (LnvKey)'w' || ke->key == (LnvKey)'W') && ctrl_only && (ke->mods & LNV_MOD_SHIFT) == 0u) ||
             (ke->key == LNV_KEY_DELETE && lnv_wds_is_window_(ui, cx.dock, event->target))) &&
            target_slot >= 0) {
            const LnvDockPanel_ *ap = &st->panels[target_slot];
            if (allow_close && ap->closable && !ap->pinned) {
                lnv_wds_emit_event_(ui, self->node, LNV_UI_EVENT_PANEL_CLOSE, ap->panel_id, ap->panel_id_len);
                return true;
            }
            return false;
        }

        /* Non-drag keyboard merge to default center group (Ctrl+Shift+M); also re-docks floating panels. */
        if (ctrl_only && (ke->mods & LNV_MOD_SHIFT) != 0u &&
            (ke->key == (LnvKey)'m' || ke->key == (LnvKey)'M') &&
            target_slot >= 0 && (st->panel_count >= 2u || lnv_wds_panel_float_(st, target_slot) != NULL)) {
            char cur_id[LNV_DOCK_MAX_PANEL_ID_BYTES + 1u];
            const LnvDockPanel_ *ap = &st->panels[target_slot];
            memcpy(cur_id, ap->panel_id, ap->panel_id_len + 1u);
            (void)lnv_dock_space_dock_panel(ui, self->node, cur_id, NULL, LNV_DOCK_DROP_CENTER, 0.5f);
            return true;
        }

        /* Non-drag keyboard dock re-arrangement (Ctrl+Shift+Left/Right/Up/Down). */
        if (ctrl_only && (ke->mods & LNV_MOD_SHIFT) != 0u &&
            (ke->key == LNV_KEY_LEFT || ke->key == LNV_KEY_RIGHT ||
             ke->key == LNV_KEY_UP || ke->key == LNV_KEY_DOWN) &&
            st->panel_count >= 2u && target_slot >= 0) {
            uint32_t ordered[LNV_DOCK_MAX_PANELS];
            uint32_t cnt = 0u, i;
            int32_t anchor_slot = -1;
            LnvDockDropZone zone = LNV_DOCK_DROP_CENTER;
            if (ke->key == LNV_KEY_LEFT) zone = LNV_DOCK_DROP_LEFT;
            else if (ke->key == LNV_KEY_RIGHT) zone = LNV_DOCK_DROP_RIGHT;
            else if (ke->key == LNV_KEY_UP) zone = LNV_DOCK_DROP_TOP;
            else zone = LNV_DOCK_DROP_BOTTOM;

            lnv_wds_collect_panels_rec_(st, st->root_node, 0u, ordered, &cnt, LNV_DOCK_MAX_PANELS);
            for (i = 0u; i < cnt; ++i) {
                if ((int32_t)ordered[i] != target_slot) {
                    anchor_slot = (int32_t)ordered[i];
                    break;
                }
            }
            if (anchor_slot >= 0) {
                char act_id[LNV_DOCK_MAX_PANEL_ID_BYTES + 1u];
                char anc_id[LNV_DOCK_MAX_PANEL_ID_BYTES + 1u];
                const LnvDockPanel_ *ap = &st->panels[target_slot];
                const LnvDockPanel_ *anp = &st->panels[anchor_slot];
                memcpy(act_id, ap->panel_id, ap->panel_id_len + 1u);
                memcpy(anc_id, anp->panel_id, anp->panel_id_len + 1u);
                (void)lnv_dock_space_dock_panel(ui, self->node, act_id, anc_id, zone, 0.5f);
                return true;
            }
        }

        /* When DockSpace itself has focus, Left/Right/Up/Down adjusts the focused splitter (or root fallback). */
        if (lnv_wds_is_window_(ui, cx.dock, event->target) && (ke->mods == 0u) &&
            (ke->key == LNV_KEY_LEFT || ke->key == LNV_KEY_RIGHT ||
             ke->key == LNV_KEY_UP || ke->key == LNV_KEY_DOWN)) {
            int32_t sp_idx = -1;
            if (st->focused_splitter_node >= 0 && (uint32_t)st->focused_splitter_node < st->nodes_cap &&
                st->nodes[st->focused_splitter_node].kind == LNV_DOCK_NODE_SPLIT_) {
                sp_idx = st->focused_splitter_node;
            } else {
                LnvDockCtx_ at;
                sp_idx = lnv_wds_ctx_(ui, event->target, &at) ? lnv_wds_first_splitter_rec_(st, at.root) : -1;
            }
            if (sp_idx >= 0) {
                LnvDockTreeNode_ *sp = &st->nodes[sp_idx];
                float delta = 0.0f;
                if (!sp->vertical && ke->key == LNV_KEY_LEFT) delta = -LNV_WDS_SPLITTER_KEY_STEP;
                else if (!sp->vertical && ke->key == LNV_KEY_RIGHT) delta = LNV_WDS_SPLITTER_KEY_STEP;
                else if (sp->vertical && ke->key == LNV_KEY_UP) delta = -LNV_WDS_SPLITTER_KEY_STEP;
                else if (sp->vertical && ke->key == LNV_KEY_DOWN) delta = LNV_WDS_SPLITTER_KEY_STEP;
                if (delta != 0.0f) {
                    float nr = sp->split_ratio + delta;
                    if (nr < LNV_WDS_MIN_RATIO) nr = LNV_WDS_MIN_RATIO;
                    if (nr > LNV_WDS_MAX_RATIO) nr = LNV_WDS_MAX_RATIO;
                    if (nr != sp->split_ratio) {
                        const char *act_id = NULL;
                        size_t act_len = 0u;
                        sp->split_ratio = nr;
                        st->state_gen++;
                        if (target_slot >= 0) {
                            act_id = st->panels[target_slot].panel_id;
                            act_len = st->panels[target_slot].panel_id_len;
                        }
                        lnv_wds_mark_(ui, cx.dock, st,
                                                       LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
                        lnv_wds_emit_event_(ui, self->node, LNV_UI_EVENT_LAYOUT_CHANGE, act_id, act_len);
                    }
                    return true;
                }
            }
        }
        return false;
    }

    /* Pointer interaction (only when coordinates are finite). */
    if ((event->type == LNV_UI_EVENT_POINTER_MOVE || event->type == LNV_UI_EVENT_POINTER_DOWN ||
         event->type == LNV_UI_EVENT_POINTER_UP) && event->input != NULL) {
        LnvVec2 pt = event->position;
        if (!isfinite(pt.x) || !isfinite(pt.y)) return false;

        if (event->type == LNV_UI_EVENT_POINTER_DOWN &&
            (event->input->u.pointer.button == LNV_BUTTON_LEFT || event->input->u.pointer.button == LNV_BUTTON_MIDDLE)) {
            const bool is_mid = (event->input->u.pointer.button == LNV_BUTTON_MIDDLE);
            if (!is_mid) {
                int32_t sp_idx = lnv_wds_hit_splitter_rec_(st, cx.root, 0u, pt);
                if (sp_idx >= 0) {
                    if (lnv_node_capture_pointer(ui, self->node, event->input->u.pointer.pointer_id) == LNV_OK) {
                        st->dragging_splitter_node = sp_idx;
                        st->focused_splitter_node = sp_idx;
                        st->drag_ratio_changed = false;
                        (void)lnv_node_focus(ui, self->node, LNV_FOCUS_POINTER);
                    }
                    return true;
                }
            }
            {
                int32_t hit_slot = -1;
                bool on_close = false;
                if (lnv_wds_hit_tab_rec_(st, cx.root, 0u, pt, allow_close, &hit_slot, &on_close) &&
                    hit_slot >= 0 && (uint32_t)hit_slot < st->panels_cap && st->panels[hit_slot].occupied) {
                    /* Snapshot panel_id by value before focus/event callbacks (reentrancy-safe). */
                    char id_copy[LNV_DOCK_MAX_PANEL_ID_BYTES + 1u];
                    size_t id_len = st->panels[hit_slot].panel_id_len;
                    uint64_t orig_gen = st->state_gen;
                    memcpy(id_copy, st->panels[hit_slot].panel_id, id_len + 1u);
                    if (is_mid) {
                        if (allow_close && st->panels[hit_slot].closable && !st->panels[hit_slot].pinned) {
                            lnv_wds_emit_event_(ui, cx.dock, LNV_UI_EVENT_PANEL_CLOSE, id_copy, id_len);
                            return true;
                        }
                        return false;
                    }
                    (void)lnv_node_focus(ui, self->node, LNV_FOCUS_POINTER);
                    if (!lnv_wds_ctx_(ui, self->node, &cx) || (cx.n->states & LNV_STATE_DISABLED) != 0u || cx.st->state_gen != orig_gen) {
                        return true;
                    }
                    st = cx.st;
                    n = cx.n;
                    {
                        int32_t cur_slot = lnv_wds_find_panel_(st, id_copy, id_len);
                        if (cur_slot < 0) return true;
                        st->focused_splitter_node = -1;
                        if (on_close) {
                            bool allow_now = lnv_wds_bool_prop_(ui, n, LNV_PROP_ALLOW_CLOSE, true);
                            /* Close button dispatches onPanelClose ONLY; never auto-removes panel. */
                            if (allow_now && st->panels[cur_slot].closable && !st->panels[cur_slot].pinned) {
                                lnv_wds_emit_event_(ui, cx.dock, LNV_UI_EVENT_PANEL_CLOSE, id_copy, id_len);
                            }
                        } else {
                            (void)lnv_dock_space_activate_panel(ui, cx.dock, id_copy);
                        }
                    }
                    return true;
                }
            }
            return false;
        }

        if (event->type == LNV_UI_EVENT_POINTER_MOVE) {
            if (st->dragging_splitter_node >= 0 && (uint32_t)st->dragging_splitter_node < st->nodes_cap &&
                st->nodes[st->dragging_splitter_node].kind == LNV_DOCK_NODE_SPLIT_) {
                LnvDockTreeNode_ *sp = &st->nodes[st->dragging_splitter_node];
                float splitter_t = lnv_wds_float_prop_(ui, n, LNV_PROP_SPLITTER_THICKNESS, 4.0f, 2.0f);
                float avail = sp->vertical ? fmaxf(1.0f, sp->bounds_rect.h - splitter_t)
                                           : fmaxf(1.0f, sp->bounds_rect.w - splitter_t);
                float rel = sp->vertical ? (pt.y - sp->bounds_rect.y) : (pt.x - sp->bounds_rect.x);
                float nr = rel / avail;
                if (nr < LNV_WDS_MIN_RATIO) nr = LNV_WDS_MIN_RATIO;
                if (nr > LNV_WDS_MAX_RATIO) nr = LNV_WDS_MAX_RATIO;
                if (fabsf(nr - sp->split_ratio) > 1e-4f) {
                    sp->split_ratio = nr;
                    st->drag_ratio_changed = true;
                    st->state_gen++;
                    lnv_ui_mark_node_dirty_handle_(ui, self->node,
                                                   LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
                }
                return true;
            }
            {
                int32_t new_sp = lnv_wds_hit_splitter_rec_(st, cx.root, 0u, pt);
                int32_t new_tab = -1, new_close = -1;
                bool on_close = false;
                if (new_sp < 0 && lnv_wds_hit_tab_rec_(st, cx.root, 0u, pt, allow_close, &new_tab, &on_close)) {
                    if (on_close) new_close = new_tab;
                }
                if (new_sp != st->hovered_splitter_node || new_tab != st->hovered_panel_slot ||
                    new_close != st->hovered_close_slot) {
                    st->hovered_splitter_node = new_sp;
                    st->hovered_panel_slot = new_tab;
                    st->hovered_close_slot = new_close;
                    lnv_ui_mark_node_dirty_handle_(ui, self->node, LNV_UI_DIRTY_RENDER);
                }
            }
            return false;
        }

        if (event->type == LNV_UI_EVENT_POINTER_UP) {
            if (st->dragging_splitter_node >= 0) {
                lnv_ui_release_pointer(ui, event->input->u.pointer.pointer_id);
                lnv_wds_end_splitter_drag_(ui, cx.dock, st);
                return true;
            }
        }
    }

    if (event->type == LNV_UI_EVENT_POINTER_LEAVE) {
        if (st->hovered_panel_slot >= 0 || st->hovered_close_slot >= 0 || st->hovered_splitter_node >= 0) {
            st->hovered_panel_slot = -1;
            st->hovered_close_slot = -1;
            st->hovered_splitter_node = -1;
            lnv_ui_mark_node_dirty_handle_(ui, self->node, LNV_UI_DIRTY_RENDER);
        }
    }

    return false;
}

/* ==== Semantics & Virtual Children (TAB_LIST / TAB / SPLITTER) =============================== */

static void lnv_wds_semantics_(const LnvWidgetSelf *self, LnvSemantics *out)
{
    LNV_UNUSED(self);
    out->role = LNV_ROLE_DOCK_SPACE;
    out->value = NAN;
    out->min_value = NAN;
    out->max_value = NAN;
}

static void lnv_wds_sem_collect_rec_(const LnvUiDockSpaceState_ *st, int32_t idx, uint32_t depth,
                                     bool allow_close, uint32_t *out_sub_ids, uint32_t max, uint32_t *io_total)
{
    const LnvDockTreeNode_ *tn;
    uint32_t i;
    if (idx < 0 || (uint32_t)idx >= st->nodes_cap || depth > LNV_DOCK_MAX_DEPTH + 2u) return;
    tn = &st->nodes[idx];
    if (tn->kind == LNV_DOCK_NODE_TABS_) {
        if (out_sub_ids != NULL && *io_total < max) {
            out_sub_ids[*io_total] = LNV_WDS_SUB_TABLIST_BASE | (uint32_t)idx;
        }
        (*io_total)++;
        for (i = 0u; i < tn->panel_count; ++i) {
            uint32_t p_slot = tn->panel_slots[lnv_wds_vis_to_tab_(st, tn, i)];
            if (out_sub_ids != NULL && *io_total < max) {
                out_sub_ids[*io_total] = LNV_WDS_SUB_TAB_BASE | p_slot;
            }
            (*io_total)++;
            if (allow_close && p_slot < st->panels_cap && st->panels[p_slot].occupied &&
                st->panels[p_slot].closable && !st->panels[p_slot].pinned) {
                if (out_sub_ids != NULL && *io_total < max) {
                    out_sub_ids[*io_total] = LNV_WDS_SUB_CLOSE_BASE | p_slot;
                }
                (*io_total)++;
            }
        }
    } else if (tn->kind == LNV_DOCK_NODE_SPLIT_) {
        if (out_sub_ids != NULL && *io_total < max) {
            out_sub_ids[*io_total] = LNV_WDS_SUB_SPLITTER_BASE | (uint32_t)idx;
        }
        (*io_total)++;
        lnv_wds_sem_collect_rec_(st, tn->child_a, depth + 1u, allow_close, out_sub_ids, max, io_total);
        lnv_wds_sem_collect_rec_(st, tn->child_b, depth + 1u, allow_close, out_sub_ids, max, io_total);
    }
}

static uint32_t lnv_wds_sem_virtual_children_(const LnvWidgetSelf *self, uint32_t *out_sub_ids, uint32_t max)
{
    LnvDockCtx_ cx;
    uint32_t total = 0u;
    bool allow_close;
    if (!lnv_wds_ctx_(self->ui, self->node, &cx) || cx.root < 0) return 0u;
    allow_close = lnv_wds_bool_prop_(self->ui, cx.n, LNV_PROP_ALLOW_CLOSE, true);
    lnv_wds_sem_collect_rec_(cx.st, cx.root, 0u, allow_close, out_sub_ids, max, &total);
    return total;
}

/* Whether the virtual child is in this window. */
static bool lnv_wds_sem_is_here_(const LnvDockCtx_ *cx, uint32_t sub_id)
{
    const LnvUiDockSpaceState_ *st = cx->st;
    const uint32_t kind = sub_id & LNV_WDS_SUB_KIND_MASK, idx = sub_id & LNV_WDS_SUB_INDEX_MASK;
    if (kind == LNV_WDS_SUB_TAB_BASE || kind == LNV_WDS_SUB_CLOSE_BASE) {
        return idx < st->panels_cap && st->panels[idx].occupied && lnv_wds_root_of_(st, st->panels[idx].tab_group_idx) == cx->root;
    }
    return idx < st->nodes_cap && st->nodes[idx].kind != LNV_DOCK_NODE_FREE_ && lnv_wds_root_of_(st, (int32_t)idx) == cx->root;
}

static LnvResult lnv_wds_sem_info_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info)
{
    const LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    const LnvUiDockSpaceState_ *st;
    LnvDockCtx_ cx;
    uint32_t kind = sub_id & LNV_WDS_SUB_KIND_MASK;
    uint32_t idx = sub_id & LNV_WDS_SUB_INDEX_MASK;
    LnvRect wb;

    if (n == NULL || !lnv_wds_ctx_(ui, self->node, &cx)) return LNV_ERR_STALE_HANDLE;
    if (sub_id == 0u) return LNV_OK;
    if (!lnv_wds_sem_is_here_(&cx, sub_id)) return LNV_ERR_NOT_FOUND;
    st = cx.st;
    wb = n->layout.has_arranged ? lnv_node_window_bounds(ui, self->node) : lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);

    if (kind == LNV_WDS_SUB_TABLIST_BASE) {
        const LnvDockTreeNode_ *g;
        if (idx >= st->nodes_cap || st->nodes[idx].kind != LNV_DOCK_NODE_TABS_) return LNV_ERR_NOT_FOUND;
        g = &st->nodes[idx];
        io_info->base.role = LNV_ROLE_TAB_LIST;
        io_info->base.name = "Dock Tabs";
        io_info->flags |= LNV_SEM_FLAG_HORIZONTAL;
        io_info->set_size = g->panel_count;
        if (n->layout.has_arranged) {
            io_info->bounds_dip = lnv_rect(wb.x + g->tab_bar_rect.x, wb.y + g->tab_bar_rect.y,
                                           g->tab_bar_rect.w, g->tab_bar_rect.h);
        }
        return LNV_OK;
    }

    if (kind == LNV_WDS_SUB_TAB_BASE) {
        const LnvDockPanel_ *p;
        const LnvDockTreeNode_ *g = NULL;
        uint32_t i, pos = 1u;
        if (idx >= st->panels_cap || !st->panels[idx].occupied) return LNV_ERR_NOT_FOUND;
        p = &st->panels[idx];
        if (p->tab_group_idx >= 0 && (uint32_t)p->tab_group_idx < st->nodes_cap &&
            st->nodes[p->tab_group_idx].kind == LNV_DOCK_NODE_TABS_) {
            g = &st->nodes[p->tab_group_idx];
            for (i = 0u; i < g->panel_count; ++i) {
                if (g->panel_slots[i] == idx) {
                    pos = lnv_wds_tab_to_vis_(st, g, i) + 1u;
                    break;
                }
            }
        }
        io_info->base.role = LNV_ROLE_TAB;
        io_info->base.name = (p->title_len > 0u) ? p->title_utf8 : p->panel_id;
        {
            io_info->base.description = lnv_w_tab_sem_desc_(ui, &cx.st->sem_desc, NULL, p->pinned, p->dirty);
        }
        io_info->controls = lnv_semantic_id_node(p->content);
        io_info->pos_in_set = pos;
        io_info->set_size = (g != NULL) ? g->panel_count : 1u;
        io_info->base.states |= LNV_SEM_STATE_FOCUSABLE;
        if (g != NULL && g->active_tab < g->panel_count && g->panel_slots[g->active_tab] == idx) {
            io_info->base.states |= LNV_SEM_STATE_SELECTED;
            if ((int32_t)idx == st->active_panel_slot && (n->states & LNV_STATE_FOCUSED) != 0u) {
                io_info->base.states |= LNV_SEM_STATE_FOCUSED;
            }
        }
        io_info->base.actions = LNV_SEM_ACTION_SELECT | LNV_SEM_ACTION_CLICK | LNV_SEM_ACTION_FOCUS;
        if (n->layout.has_arranged) {
            io_info->bounds_dip = lnv_rect(wb.x + p->tab_rect.x, wb.y + p->tab_rect.y,
                                           p->tab_rect.w, p->tab_rect.h);
        }
        return LNV_OK;
    }

    if (kind == LNV_WDS_SUB_CLOSE_BASE) {
        const LnvDockPanel_ *p;
        bool allow_close = lnv_wds_bool_prop_(ui, cx.n, LNV_PROP_ALLOW_CLOSE, true);
        if (!allow_close || idx >= st->panels_cap || !st->panels[idx].occupied ||
            !st->panels[idx].closable || st->panels[idx].pinned) {
            return LNV_ERR_NOT_FOUND;
        }
        p = &st->panels[idx];
        io_info->base.role = LNV_ROLE_BUTTON;
        io_info->base.name = "Close";
        io_info->controls = lnv_semantic_id_node(p->content);
        io_info->base.states |= LNV_SEM_STATE_FOCUSABLE;
        io_info->base.actions = LNV_SEM_ACTION_CLICK | LNV_SEM_ACTION_FOCUS;
        if (n->layout.has_arranged) {
            io_info->bounds_dip = lnv_rect(wb.x + p->close_rect.x, wb.y + p->close_rect.y,
                                           p->close_rect.w, p->close_rect.h);
        }
        return LNV_OK;
    }

    if (kind == LNV_WDS_SUB_SPLITTER_BASE) {
        const LnvDockTreeNode_ *sp;
        if (idx >= st->nodes_cap || st->nodes[idx].kind != LNV_DOCK_NODE_SPLIT_) return LNV_ERR_NOT_FOUND;
        sp = &st->nodes[idx];
        io_info->base.role = LNV_ROLE_SPLITTER;
        io_info->base.name = "Dock Splitter";
        io_info->flags |= sp->vertical ? LNV_SEM_FLAG_HORIZONTAL : LNV_SEM_FLAG_VERTICAL;
        io_info->base.value = sp->split_ratio;
        io_info->base.min_value = LNV_WDS_MIN_RATIO;
        io_info->base.max_value = LNV_WDS_MAX_RATIO;
        io_info->base.states |= LNV_SEM_STATE_FOCUSABLE;
        if ((int32_t)idx == st->focused_splitter_node && (n->states & LNV_STATE_FOCUSED) != 0u) {
            io_info->base.states |= LNV_SEM_STATE_FOCUSED;
        }
        io_info->base.actions = LNV_SEM_ACTION_FOCUS | LNV_SEM_ACTION_INCREMENT |
                                LNV_SEM_ACTION_DECREMENT | LNV_SEM_ACTION_SET_VALUE;
        if (n->layout.has_arranged) {
            io_info->bounds_dip = lnv_rect(wb.x + sp->splitter_rect.x, wb.y + sp->splitter_rect.y,
                                           sp->splitter_rect.w, sp->splitter_rect.h);
        }
        return LNV_OK;
    }

    return LNV_ERR_NOT_FOUND;
}

static LnvResult lnv_wds_sem_action_(const LnvWidgetSelf *self, uint32_t sub_id, uint32_t action, const LnvValue *arg)
{
    LnvUi *ui = self->ui;
    LnvUiDockSpaceState_ *st;
    LnvDockCtx_ cx;
    uint32_t kind = sub_id & LNV_WDS_SUB_KIND_MASK;
    uint32_t idx = sub_id & LNV_WDS_SUB_INDEX_MASK;

    if (sub_id == 0u) return LNV_ERR_UNSUPPORTED;
    if (!lnv_wds_ctx_(ui, self->node, &cx)) return LNV_ERR_STALE_HANDLE;
    if (!lnv_wds_sem_is_here_(&cx, sub_id)) return LNV_ERR_NOT_FOUND;
    st = cx.st;

    if (kind == LNV_WDS_SUB_TAB_BASE) {
        char id_copy[LNV_DOCK_MAX_PANEL_ID_BYTES + 1u];
        if (idx >= st->panels_cap || !st->panels[idx].occupied) return LNV_ERR_NOT_FOUND;
        memcpy(id_copy, st->panels[idx].panel_id, st->panels[idx].panel_id_len + 1u);
        st->focused_splitter_node = -1;
        if (action == LNV_SEM_ACTION_SELECT || action == LNV_SEM_ACTION_CLICK) {
            return lnv_dock_space_activate_panel(ui, cx.dock, id_copy);
        }
        if (action == LNV_SEM_ACTION_FOCUS) {
            LnvResult ar = lnv_dock_space_activate_panel(ui, cx.dock, id_copy);
            if (ar != LNV_OK) return ar;
            return lnv_node_focus(ui, self->node, LNV_FOCUS_PROGRAM);
        }
        return LNV_ERR_UNSUPPORTED;
    }

    if (kind == LNV_WDS_SUB_CLOSE_BASE) {
        bool allow_close = lnv_wds_bool_prop_(ui, cx.n, LNV_PROP_ALLOW_CLOSE, true);
        if (!allow_close || idx >= st->panels_cap || !st->panels[idx].occupied ||
            !st->panels[idx].closable || st->panels[idx].pinned) {
            return LNV_ERR_NOT_FOUND;
        }
        if (action == LNV_SEM_ACTION_CLICK) {
            char id_copy[LNV_DOCK_MAX_PANEL_ID_BYTES + 1u];
            size_t id_len = st->panels[idx].panel_id_len;
            memcpy(id_copy, st->panels[idx].panel_id, id_len + 1u);
            /* Close button dispatches onPanelClose ONLY; never auto-removes panel. */
            lnv_wds_emit_event_(ui, cx.dock, LNV_UI_EVENT_PANEL_CLOSE, id_copy, id_len);
            return LNV_OK;
        }
        if (action == LNV_SEM_ACTION_FOCUS) {
            st->focused_splitter_node = -1;
            return lnv_node_focus(ui, self->node, LNV_FOCUS_PROGRAM);
        }
        return LNV_ERR_UNSUPPORTED;
    }

    if (kind == LNV_WDS_SUB_SPLITTER_BASE) {
        LnvDockTreeNode_ *sp;
        float nr;
        if (idx >= st->nodes_cap || st->nodes[idx].kind != LNV_DOCK_NODE_SPLIT_) return LNV_ERR_NOT_FOUND;
        sp = &st->nodes[idx];
        st->focused_splitter_node = (int32_t)idx;
        if (action == LNV_SEM_ACTION_FOCUS) {
            return lnv_node_focus(ui, self->node, LNV_FOCUS_PROGRAM);
        }
        nr = sp->split_ratio;
        if (action == LNV_SEM_ACTION_INCREMENT) {
            nr += LNV_WDS_SPLITTER_KEY_STEP;
        } else if (action == LNV_SEM_ACTION_DECREMENT) {
            nr -= LNV_WDS_SPLITTER_KEY_STEP;
        } else if (action == LNV_SEM_ACTION_SET_VALUE) {
            if (arg == NULL) return LNV_ERR_INVALID_ARGUMENT;
            if (arg->type == LNV_VALUE_FLOAT && isfinite(arg->u.f)) nr = arg->u.f;
            else if (arg->type == LNV_VALUE_INT32) nr = (float)arg->u.i;
            else return LNV_ERR_INVALID_ARGUMENT;
        } else {
            return LNV_ERR_UNSUPPORTED;
        }
        if (nr < LNV_WDS_MIN_RATIO) nr = LNV_WDS_MIN_RATIO;
        if (nr > LNV_WDS_MAX_RATIO) nr = LNV_WDS_MAX_RATIO;
        if (nr != sp->split_ratio) {
            const char *act_id = NULL;
            size_t act_len = 0u;
            sp->split_ratio = nr;
            st->state_gen++;
            if (st->active_panel_slot >= 0 && (uint32_t)st->active_panel_slot < st->panels_cap &&
                st->panels[st->active_panel_slot].occupied) {
                act_id = st->panels[st->active_panel_slot].panel_id;
                act_len = st->panels[st->active_panel_slot].panel_id_len;
            }
            lnv_ui_mark_node_dirty_handle_(ui, self->node,
                                           LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
            lnv_wds_emit_event_(ui, cx.dock, LNV_UI_EVENT_LAYOUT_CHANGE, act_id, act_len);
        }
        return LNV_OK;
    }

    return LNV_ERR_UNSUPPORTED;
}

static uint32_t lnv_wds_sem_focused_sub_id_(const LnvWidgetSelf *self)
{
    const LnvUiDockSpaceState_ *st;
    LnvDockCtx_ cx;
    uint32_t sub_id = 0u;
    if (!lnv_wds_ctx_(self->ui, self->node, &cx)) return 0u;
    st = cx.st;
    if (st->focused_splitter_node >= 0 && (uint32_t)st->focused_splitter_node < st->nodes_cap &&
        st->nodes[st->focused_splitter_node].kind == LNV_DOCK_NODE_SPLIT_) {
        sub_id = LNV_WDS_SUB_SPLITTER_BASE | (uint32_t)st->focused_splitter_node;
    } else if (lnv_wds_active_uid_(st) != 0u) {
        sub_id = LNV_WDS_SUB_TAB_BASE | (uint32_t)st->active_panel_slot;
    }
    return sub_id != 0u && lnv_wds_sem_is_here_(&cx, sub_id) ? sub_id : 0u;
}

static uint32_t lnv_wds_sem_hit_test_sub_id_(const LnvWidgetSelf *self, LnvVec2 local_point)
{
    LnvDockCtx_ cx;
    int32_t sp_idx, tab_slot = -1;
    bool on_close = false, allow_close;
    if (!lnv_wds_ctx_(self->ui, self->node, &cx) || cx.root < 0) return 0u;
    sp_idx = lnv_wds_hit_splitter_rec_(cx.st, cx.root, 0u, local_point);
    if (sp_idx >= 0) return LNV_WDS_SUB_SPLITTER_BASE | (uint32_t)sp_idx;
    allow_close = lnv_wds_bool_prop_(self->ui, cx.n, LNV_PROP_ALLOW_CLOSE, true);
    if (lnv_wds_hit_tab_rec_(cx.st, cx.root, 0u, local_point, allow_close, &tab_slot, &on_close) && tab_slot >= 0) {
        if (on_close) return LNV_WDS_SUB_CLOSE_BASE | (uint32_t)tab_slot;
        return LNV_WDS_SUB_TAB_BASE | (uint32_t)tab_slot;
    }
    return 0u;
}

/* ==== Public DockSpace API (RFC-0023 §2.7 Step 1) ============================================ */

static LnvResult lnv_wds_add_panel_(LnvUi *ui, LnvNode dock, const LnvDockPanelDesc *desc,
                                    const char *anchor_panel_id, LnvDockDropZone zone,
                                    float split_ratio)
{
    LnvUiDockSpaceState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    LnvUiNode_ *content_n;
    LnvResult r;
    size_t id_len = 0u, title_len = 0u, icon_len = 0u, anchor_len = 0u;
    float clamped_ratio = 0.5f;
    int32_t dst_group = -1;
    int32_t p_slot = -1;
    const char *icon_in = NULL;
    char *id_copy = NULL;
    char *title_copy = NULL;
    char *icon_copy = NULL;
    uint32_t *new_tabs_slots = NULL;
    LnvDockFloat_ *f = NULL;
    uint64_t was;

    r = lnv_wds_resolve_mutable_(ui, dock, "lnv_dock_space_add_panel", &st, &n);
    if (r != LNV_OK || st == NULL || n == NULL) return (r != LNV_OK) ? r : LNV_ERR_STALE_HANDLE;
    if (desc == NULL || !LNV_DESC_HAS(desc, LnvDockPanelDesc, floatable)) return LNV_ERR_INVALID_ARGUMENT;

    if (desc->panel_id == NULL || desc->panel_id[0] == '\0') return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wds_validate_opt_str_(desc->panel_id, LNV_DOCK_MAX_PANEL_ID_BYTES, true, &id_len);
    if (r != LNV_OK) return r;
    r = lnv_wds_validate_opt_str_(desc->title_utf8, LNV_DOCK_MAX_TITLE_BYTES, false, &title_len);
    if (r != LNV_OK) return r;
    icon_in = LNV_DESC_HAS(desc, LnvDockPanelDesc, icon_name) ? desc->icon_name : NULL;
    r = lnv_wds_validate_opt_str_(icon_in, LNV_UI_MAX_ICON_NAME_BYTES, true, &icon_len);
    if (r != LNV_OK) return r;
    if (!isfinite(desc->min_width_dip) || desc->min_width_dip < 0.0f ||
        !isfinite(desc->min_height_dip) || desc->min_height_dip < 0.0f) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    r = lnv_wds_validate_zone_ratio_(zone, split_ratio, &clamped_ratio);
    if (r != LNV_OK) return r;

    /* Reject self-anchor by UTF-8 byte content (never raw C pointer equality). */
    if (anchor_panel_id != NULL) {
        anchor_len = strlen(anchor_panel_id);
        if (anchor_len == id_len && memcmp(anchor_panel_id, desc->panel_id, id_len) == 0) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
    }

    /* Validate content subtree: valid, detached, not root, not DockSpace or its ancestor. */
    content_n = lnv_ui_get_node_(ui, desc->content);
    if (content_n == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (desc->content.id == ui->root.id || desc->content.id == dock.id) return LNV_ERR_INVALID_ARGUMENT;
    if (content_n->parent.id != 0u) return LNV_ERR_INVALID_ARGUMENT;
    if (lnv_uiev_is_ancestor_ext_(ui, desc->content, dock)) return LNV_ERR_INVALID_ARGUMENT;

    if (lnv_wds_find_panel_(st, desc->panel_id, id_len) >= 0) return LNV_ERR_ALREADY_EXISTS;
    if (st->panel_count >= LNV_DOCK_MAX_PANELS) return LNV_ERR_LIMIT_EXCEEDED;

    if (anchor_panel_id != NULL) {
        int32_t anchor_slot = lnv_wds_find_panel_(st, anchor_panel_id, anchor_len);
        if (anchor_slot < 0) return LNV_ERR_NOT_FOUND;
        dst_group = st->panels[anchor_slot].tab_group_idx;
        f = lnv_wds_panel_float_(st, anchor_slot);
        if (f != NULL && !lnv_wds_may_float_(ui, dock, desc->floatable)) return LNV_ERR_PRECONDITION;
    } else {
        dst_group = st->default_center_node;
        if (dst_group < 0) dst_group = lnv_wds_first_tabs_rec_(st, st->root_node, 0u);
    }

    if (dst_group >= 0 && zone != LNV_DOCK_DROP_CENTER) {
        if (lnv_wds_node_depth_(st, dst_group) + 1u > LNV_DOCK_MAX_DEPTH) return LNV_ERR_LIMIT_EXCEEDED;
    }

    /* Pre-allocate EVERYTHING before mutating tree or attaching content (atomic failure guarantee). */
    r = lnv_wds_ensure_panel_slot_(ui, st, &p_slot);
    if (r != LNV_OK) return r;

    r = lnv_wds_make_room_(ui, st, dst_group, zone, 0u, &new_tabs_slots);
    if (r != LNV_OK) return r;

    id_copy = lnv_wds_strdup_(ui->alloc, desc->panel_id, id_len);
    title_copy = (id_copy != NULL) ? lnv_wds_strdup_(ui->alloc, (desc->title_utf8 != NULL) ? desc->title_utf8 : "", title_len) : NULL;
    icon_copy = (title_copy != NULL && icon_len > 0u) ? lnv_wds_strdup_(ui->alloc, icon_in, icon_len) : NULL;
    if (id_copy == NULL || title_copy == NULL || (icon_len > 0u && icon_copy == NULL)) {
        if (icon_copy != NULL) lnv_free(ui->alloc, icon_copy, icon_len + 1u, 1u);
        if (title_copy != NULL) lnv_free(ui->alloc, title_copy, title_len + 1u, 1u);
        if (id_copy != NULL) lnv_free(ui->alloc, id_copy, id_len + 1u, 1u);
        lnv_wds_free_slots_(ui, new_tabs_slots);
        return LNV_ERR_OUT_OF_MEMORY;
    }

    /* Attach content subtree last among fallible operations so failure never takes ownership. */
    r = lnv_uitree_attach_internal_(ui, f != NULL ? f->frame : dock, desc->content);
    if (r != LNV_OK) {
        if (icon_copy != NULL) lnv_free(ui->alloc, icon_copy, icon_len + 1u, 1u);
        lnv_free(ui->alloc, title_copy, title_len + 1u, 1u);
        lnv_free(ui->alloc, id_copy, id_len + 1u, 1u);
        lnv_wds_free_slots_(ui, new_tabs_slots);
        return r;
    }

    /* Commit infallible state mutations BEFORE any focus or event callbacks. */
    {
        LnvDockPanelDesc def_desc = lnv_dock_panel_desc_default();
        static const LnvNode none = {0u};
        LnvDockPanel_ *p = &st->panels[p_slot];
        was = lnv_wds_active_uid_(st);
        memset(p, 0, sizeof(*p));
        p->occupied = true;
        p->panel_uid = ++st->next_panel_uid;
        p->panel_id = id_copy;
        p->panel_id_len = id_len;
        p->title_utf8 = title_copy;
        p->title_len = title_len;
        p->icon_name = icon_copy;
        p->icon_len = icon_len;
        if (icon_len > 0u) lnv_ui_icon_mark_needed_(ui, icon_copy);
        p->content = desc->content;
        p->min_width_dip = desc->min_width_dip;
        p->min_height_dip = desc->min_height_dip;
        p->closable = desc->closable;
        p->floatable = desc->floatable;
        p->pinned = LNV_DESC_HAS(desc, LnvDockPanelDesc, pinned) ? desc->pinned : def_desc.pinned;
        p->dirty = LNV_DESC_HAS(desc, LnvDockPanelDesc, dirty) ? desc->dirty : def_desc.dirty;
        p->tab_group_idx = -1;
        st->panel_count++;
        st->begin_drag = lnv_wdd_begin_;
        ui->close_window = lnv_wds_close_window_;

        lnv_wds_link_panel_(st, (uint32_t)p_slot, f != NULL ? &f->root : &st->root_node, dst_group, zone, clamped_ratio, new_tabs_slots);
        st->active_panel_slot = p_slot;
        lnv_wds_settle_(ui, dock, st, was, NULL, none, false, NULL, 0u);
    }
    return LNV_OK;
}

LnvResult lnv_dock_space_add_panel(LnvUi *ui, LnvNode dock, const LnvDockPanelDesc *desc,
                                   const char *anchor_panel_id, LnvDockDropZone zone,
                                   float split_ratio)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    if (r != LNV_OK) return r;
    return lnv_ui_end_call_(ui, lnv_wds_add_panel_(ui, dock, desc, anchor_panel_id, zone, split_ratio));
}

static LnvResult lnv_wds_remove_panel_(LnvUi *ui, LnvNode dock, const char *panel_id)
{
    LnvUiDockSpaceState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    LnvResult r;
    size_t id_len = 0u;
    int32_t p_slot;
    int32_t old_group;
    uint32_t i;
    LnvDockFloat_ *f;
    uint64_t was;
    LnvNode content_to_destroy;
    char removed_id_snap[LNV_DOCK_MAX_PANEL_ID_BYTES + 1u];

    r = lnv_wds_resolve_mutable_(ui, dock, "lnv_dock_space_remove_panel", &st, &n);
    if (r != LNV_OK || st == NULL || n == NULL) return (r != LNV_OK) ? r : LNV_ERR_STALE_HANDLE;
    if (panel_id == NULL) return LNV_ERR_INVALID_ARGUMENT;
    id_len = strlen(panel_id);
    if (id_len == 0u || id_len > LNV_DOCK_MAX_PANEL_ID_BYTES) return LNV_ERR_INVALID_ARGUMENT;

    p_slot = lnv_wds_find_panel_(st, panel_id, id_len);
    if (p_slot < 0) return LNV_ERR_NOT_FOUND;

    memcpy(removed_id_snap, st->panels[p_slot].panel_id, id_len + 1u);
    old_group = st->panels[p_slot].tab_group_idx;
    f = lnv_wds_panel_float_(st, p_slot);
    was = lnv_wds_active_uid_(st);
    content_to_destroy = st->panels[p_slot].content;
    lnv_wds_unlink_panel_from_tree_(ui, st, (uint32_t)p_slot);   /* collapses an empty group */

    /* Free panel metadata & clear slot before destroying viewport/content (safe against reentrancy). */
    {
        uint64_t removed_uid = st->panels[p_slot].panel_uid;
        lnv_uitsw_mru_remove_(&st->mru, removed_uid);
        lnv_wds_free_panel_meta_(ui, &st->panels[p_slot]);
        memset(&st->panels[p_slot], 0, sizeof(LnvDockPanel_));
        if (ui->tab_switch != NULL) lnv_uitsw_item_removed_(ui, dock, removed_uid);
    }
    st->panels[p_slot].tab_group_idx = -1;
    if (st->panel_count > 0u) st->panel_count--;
    if (st->hovered_panel_slot == p_slot) st->hovered_panel_slot = -1;
    if (st->hovered_close_slot == p_slot) st->hovered_close_slot = -1;

    if (st->active_panel_slot == p_slot) {
        int32_t next = old_group;
        if (next < 0 || st->nodes[next].kind != LNV_DOCK_NODE_TABS_ || st->nodes[next].panel_count == 0u) next = f != NULL ? lnv_wds_first_tabs_rec_(st, f->root, 0u) : -1;
        if (next < 0) next = lnv_wds_first_tabs_rec_(st, st->root_node, 0u);
        for (i = 0u; next < 0 && st->floats != NULL && i < LNV_DOCK_MAX_FLOATING; ++i) {
            if (st->floats[i].frame.id != 0u) next = lnv_wds_first_tabs_rec_(st, st->floats[i].root, 0u);
        }
        st->active_panel_slot = next >= 0 ? (int32_t)st->nodes[next].panel_slots[st->nodes[next].active_tab] : -1;
    }
    lnv_wds_settle_(ui, dock, st, was, removed_id_snap, content_to_destroy, false, NULL, 0u);
    return LNV_OK;
}

LnvResult lnv_dock_space_remove_panel(LnvUi *ui, LnvNode dock, const char *panel_id)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_call_(ui, lnv_wds_remove_panel_(ui, dock, panel_id)) : r;
}

static LnvResult lnv_wds_activate_panel_internal_(LnvUi *ui, LnvNode dock, const char *panel_id,
                                                  bool transfer_focus, LnvFocusReason focus_reason)
{
    LnvUiDockSpaceState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    LnvResult r;
    size_t id_len = 0u;
    int32_t p_slot, g_idx, focused_slot;
    bool changed = false;
    bool need_refocus = false;
    bool need_focus_move = false;
    uint64_t expected_gen = 0ull;
    LnvNode target_content = {0u};
    LnvNode focus_target = {0u};
    char id_snap[LNV_DOCK_MAX_PANEL_ID_BYTES + 1u];

    r = lnv_wds_resolve_mutable_(ui, dock, "lnv_dock_space_activate_panel", &st, &n);
    if (r != LNV_OK || st == NULL || n == NULL) return (r != LNV_OK) ? r : LNV_ERR_STALE_HANDLE;
    if (panel_id == NULL) return LNV_ERR_INVALID_ARGUMENT;
    id_len = strlen(panel_id);
    if (id_len == 0u || id_len > LNV_DOCK_MAX_PANEL_ID_BYTES) return LNV_ERR_INVALID_ARGUMENT;

    p_slot = lnv_wds_find_panel_(st, panel_id, id_len);
    if (p_slot < 0) return LNV_ERR_NOT_FOUND;

    focused_slot = lnv_wds_focused_panel_slot_(ui, st);
    g_idx = st->panels[p_slot].tab_group_idx;
    if (g_idx >= 0 && (uint32_t)g_idx < st->nodes_cap && st->nodes[g_idx].kind == LNV_DOCK_NODE_TABS_) {
        LnvDockTreeNode_ *g = &st->nodes[g_idx];
        uint32_t i;
        for (i = 0u; i < g->panel_count; ++i) {
            if (g->panel_slots[i] == (uint32_t)p_slot) {
                if (g->active_tab != i) {
                    g->active_tab = i;
                    changed = true;
                }
                break;
            }
        }
    }
    if (st->active_panel_slot != p_slot) {
        st->active_panel_slot = p_slot;
        changed = true;
    }
    lnv_wds_mru_note_active_(ui, dock, st);

    target_content = st->panels[p_slot].content;
    {
        const LnvDockFloat_ *f = lnv_wds_panel_float_(st, p_slot);
        const LnvNode window = f != NULL ? f->frame : dock;
        const LnvViewportId target_vp = f != NULL ? f->viewport : LNV_VIEWPORT_MAIN;
        need_focus_move = (focused_slot >= 0 && focused_slot != p_slot) ||
                          (transfer_focus && lnv_wds_is_window_(ui, dock, ui->focused_node)) ||
                          (ui->active_viewport != target_vp);

        if (!changed) {
            if (need_focus_move) {
                st->focused_splitter_node = -1;
                expected_gen = st->state_gen;
                if (ui->active_viewport != target_vp) {
                    (void)lnv_ui_set_active_viewport(ui, target_vp);
                }
                if (lnv_wds_resolve_(ui, dock, &st, NULL) == LNV_OK && st != NULL && st->state_gen == expected_gen) {
                    focus_target = lnv_wds_find_focus_target_in_panel_(ui, window, target_content);
                    lnv_wds_move_focus_safely_(ui, dock, focus_target, focus_reason, expected_gen);
                }
            }
            return LNV_OK;
        }

        st->focused_splitter_node = -1;
        st->state_gen++;
        expected_gen = st->state_gen;
        memcpy(id_snap, st->panels[p_slot].panel_id, id_len + 1u);
        need_refocus = lnv_wds_sync_visibility_(ui, dock, st);
        lnv_wds_mark_(ui, dock, st, LNV_WDS_DIRTY_TREE_);
        lnv_uisem_notify_structure_(ui, window);

        /* Safe boundary: switch active viewport and move focus safely, then re-verify state_gen. */
        if (ui->active_viewport != target_vp) {
            (void)lnv_ui_set_active_viewport(ui, target_vp);
        }
        if (lnv_wds_resolve_(ui, dock, &st, NULL) != LNV_OK || st == NULL || st->state_gen != expected_gen) {
            return LNV_OK;
        }
        if (need_refocus || need_focus_move) {
            focus_target = lnv_wds_find_focus_target_in_panel_(ui, window, target_content);
            lnv_wds_move_focus_safely_(ui, dock, focus_target, focus_reason, expected_gen);
        }
        if (lnv_wds_resolve_(ui, dock, &st, NULL) != LNV_OK || st == NULL || st->state_gen != expected_gen) {
            return LNV_OK;
        }
        lnv_wds_tell_windows_(ui, dock);
        if (lnv_wds_resolve_(ui, dock, &st, NULL) != LNV_OK || st->state_gen != expected_gen) return LNV_OK;
        lnv_wds_emit_event_(ui, dock, LNV_UI_EVENT_ACTIVE_PANEL_CHANGE, id_snap, id_len);
    }
    return LNV_OK;
}

static LnvResult lnv_wds_activate_panel_(LnvUi *ui, LnvNode dock, const char *panel_id)
{
    return lnv_wds_activate_panel_internal_(ui, dock, panel_id, false, LNV_FOCUS_PROGRAM);
}

LnvResult lnv_dock_space_activate_panel(LnvUi *ui, LnvNode dock, const char *panel_id)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_call_(ui, lnv_wds_activate_panel_(ui, dock, panel_id)) : r;
}

static LnvRect lnv_wds_normalize_float_rect_(const LnvDockPanel_ *p, LnvRect hint)
{
    LnvRect r = hint;
    float min_w = (p != NULL && isfinite(p->min_width_dip) && p->min_width_dip > 0.0f) ? p->min_width_dip : 0.0f;
    float min_h = (p != NULL && isfinite(p->min_height_dip) && p->min_height_dip > 0.0f) ? p->min_height_dip : 0.0f;
    if (r.x < -(float)LNV_WDS_FLOAT_POS_MAX_DIP_) r.x = -(float)LNV_WDS_FLOAT_POS_MAX_DIP_;
    else if (r.x > (float)LNV_WDS_FLOAT_POS_MAX_DIP_) r.x = (float)LNV_WDS_FLOAT_POS_MAX_DIP_;
    if (r.y < -(float)LNV_WDS_FLOAT_POS_MAX_DIP_) r.y = -(float)LNV_WDS_FLOAT_POS_MAX_DIP_;
    else if (r.y > (float)LNV_WDS_FLOAT_POS_MAX_DIP_) r.y = (float)LNV_WDS_FLOAT_POS_MAX_DIP_;
    if (min_w > LNV_WDS_FLOAT_MAX_DIP_) min_w = LNV_WDS_FLOAT_MAX_DIP_;
    if (min_h > LNV_WDS_FLOAT_MAX_DIP_) min_h = LNV_WDS_FLOAT_MAX_DIP_;
    r.w = (r.w > 0.0f) ? fmaxf(r.w, min_w) : fmaxf(LNV_WDS_FLOAT_DEFAULT_W_, min_w);
    r.h = (r.h > 0.0f) ? fmaxf(r.h, min_h) : fmaxf(LNV_WDS_FLOAT_DEFAULT_H_, min_h);
    if (r.w < LNV_WDS_FLOAT_MIN_DIP_) r.w = LNV_WDS_FLOAT_MIN_DIP_;
    else if (r.w > LNV_WDS_FLOAT_MAX_DIP_) r.w = LNV_WDS_FLOAT_MAX_DIP_;
    if (r.h < LNV_WDS_FLOAT_MIN_DIP_) r.h = LNV_WDS_FLOAT_MIN_DIP_;
    else if (r.h > LNV_WDS_FLOAT_MAX_DIP_) r.h = LNV_WDS_FLOAT_MAX_DIP_;
    return r;
}

/* Where the window is now, as far as it is known. */
static LnvRect lnv_wds_float_rect_now_(const LnvUi *ui, const LnvUiDockSpaceState_ *st, const LnvDockFloat_ *f)
{
    LnvRect eff = f->rect;
    const LnvUiViewport_ *vp_slot = f->viewport != LNV_VIEWPORT_MAIN ? lnv_ui_viewport_find_(ui->self_mut, f->viewport) : NULL;
    const int32_t front = lnv_wds_front_(st, f);
    if (vp_slot != NULL) {
        if (vp_slot->has_effective_pos) {
            eff.x = vp_slot->last_pos_x;
            eff.y = vp_slot->last_pos_y;
        }
        if (vp_slot->metrics.width > 0.0f && vp_slot->metrics.height > 0.0f) {
            eff.w = vp_slot->metrics.width;
            eff.h = vp_slot->metrics.height;
        } else if (vp_slot->last_nonzero_w > 0.0f && vp_slot->last_nonzero_h > 0.0f) {
            eff.w = vp_slot->last_nonzero_w;
            eff.h = vp_slot->last_nonzero_h;
        }
    }
    return lnv_wds_normalize_float_rect_(front >= 0 ? &st->panels[front] : NULL, eff);
}

static LnvResult lnv_wds_float_panel_(LnvUi *ui, LnvNode dock, const char *panel_id,
                                      LnvRect placement_hint)
{
    static const LnvNode none = {0u};
    LnvUiDockSpaceState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    LnvResult r;
    size_t id_len = 0u;
    int32_t p_slot;
    bool allow_floating;
    LnvRect req_rect;
    LnvNode content_h, frame;
    LnvDockFloat_ *f;
    uint32_t *slots = NULL;
    LnvViewportId vp_id = LNV_VIEWPORT_MAIN;
    uint64_t expected_gen, was;
    char title_snap[LNV_DOCK_MAX_TITLE_BYTES + 1u];

    r = lnv_wds_resolve_mutable_(ui, dock, "lnv_dock_space_float_panel", &st, &n);
    if (r != LNV_OK || st == NULL || n == NULL) return (r != LNV_OK) ? r : LNV_ERR_STALE_HANDLE;
    if (panel_id == NULL) return LNV_ERR_INVALID_ARGUMENT;
    id_len = strlen(panel_id);
    if (id_len == 0u || id_len > LNV_DOCK_MAX_PANEL_ID_BYTES) return LNV_ERR_INVALID_ARGUMENT;
    if (!isfinite(placement_hint.x) || !isfinite(placement_hint.y) ||
        !isfinite(placement_hint.w) || !isfinite(placement_hint.h) ||
        placement_hint.w < 0.0f || placement_hint.h < 0.0f) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    p_slot = lnv_wds_find_panel_(st, panel_id, id_len);
    if (p_slot < 0) return LNV_ERR_NOT_FOUND;

    allow_floating = lnv_wds_bool_prop_(ui, n, LNV_PROP_ALLOW_FLOATING, true);
    if (!allow_floating || !st->panels[p_slot].floatable) {
        return LNV_ERR_PRECONDITION;
    }
    f = lnv_wds_panel_float_(st, p_slot);
    if (f != NULL && st->nodes[f->root].kind == LNV_DOCK_NODE_TABS_ && st->nodes[f->root].panel_count == 1u) {   /* alone in its window */
        return lnv_dock_space_activate_panel(ui, dock, panel_id);
    }
    if (!ui->has_host || ui->host.create_floating_window == NULL) {
        return LNV_ERR_UNSUPPORTED;
    }
    if (st->floating_count >= LNV_DOCK_MAX_FLOATING) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }

    req_rect = lnv_wds_normalize_float_rect_(&st->panels[p_slot], placement_hint);

    content_h = st->panels[p_slot].content;
    expected_gen = st->state_gen;
    lnv_wds_copy_title_(&st->panels[p_slot], title_snap);

    /* Ask host to create the secondary viewport BEFORE mutating the dock tree so host rejection,
     * OOM, or re-entrant mutation leaves the panel cleanly docked in its original group. */
    r = lnv_wds_ensure_floats_(ui, st);
    if (r != LNV_OK) return r;
    r = lnv_wds_new_frame_(ui, dock, &frame);
    if (r != LNV_OK) return r;
    r = lnv_uitree_may_rehang_(ui, content_h, frame, true);
    if (r == LNV_OK) r = lnv_wds_make_room_(ui, st, -1, LNV_DOCK_DROP_CENTER, 0u, &slots);
    if (r == LNV_OK) r = lnv_ui_viewport_create_(ui, frame, title_snap, req_rect, NULL, &vp_id);

    /* Re-validate DockSpace & panel after host create_floating_window callback. */
    if (r == LNV_OK) {
        r = lnv_uitree_may_rehang_(ui, content_h, frame, false);
        if (r == LNV_OK && (lnv_wds_resolve_(ui, dock, &st, &n) != LNV_OK || st->state_gen != expected_gen)) r = LNV_ERR_PRECONDITION;
        if (r != LNV_OK) (void)lnv_ui_viewport_destroy_(ui, vp_id, true);
    }
    if (r != LNV_OK) {
        lnv_wds_free_slots_(ui, slots);
        lnv_wds_drop_frame_(ui, frame);
        return r;
    }

    /* Infallible commit. */
    was = lnv_wds_active_uid_(st);
    for (f = st->floats; f->frame.id != 0u; ++f) {}   /* there are fewer than LNV_DOCK_MAX_FLOATING */
    memset(f, 0, sizeof(*f));
    f->frame = frame;
    f->viewport = vp_id;
    f->root = -1;
    f->rect = req_rect;
    f->title_uid = st->panels[p_slot].panel_uid;
    st->floating_count++;
    lnv_wds_unlink_panel_from_tree_(ui, st, (uint32_t)p_slot);
    lnv_wds_link_panel_(st, (uint32_t)p_slot, &f->root, -1, LNV_DOCK_DROP_CENTER, 0.5f, slots);
    lnv_wds_show_frame_(ui, frame);
    st->active_panel_slot = p_slot;
    lnv_wds_settle_(ui, dock, st, was, NULL, none, true, NULL, 0u);
    return LNV_OK;
}

LnvResult lnv_dock_space_float_panel(LnvUi *ui, LnvNode dock, const char *panel_id,
                                     LnvRect placement_hint)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_call_(ui, lnv_wds_float_panel_(ui, dock, panel_id, placement_hint)) : r;
}

LnvResult lnv_dock_space_is_floating(const LnvUi *ui, LnvNode dock, const char *panel_id,
                                     bool *out_floating)
{
    LnvUiDockSpaceState_ *st = NULL;
    LnvResult r;
    size_t id_len = 0u;
    int32_t p_slot;
    if (out_floating == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wds_resolve_(ui, dock, &st, NULL);
    if (r != LNV_OK || st == NULL) return (r != LNV_OK) ? r : LNV_ERR_STALE_HANDLE;
    if (panel_id == NULL) return LNV_ERR_INVALID_ARGUMENT;
    id_len = strlen(panel_id);
    if (id_len == 0u || id_len > LNV_DOCK_MAX_PANEL_ID_BYTES) return LNV_ERR_INVALID_ARGUMENT;
    p_slot = lnv_wds_find_panel_(st, panel_id, id_len);
    if (p_slot < 0) return LNV_ERR_NOT_FOUND;
    *out_floating = lnv_wds_panel_float_(st, p_slot) != NULL;
    return LNV_OK;
}

static LnvResult lnv_wds_dock_panel_(LnvUi *ui, LnvNode dock, const char *panel_id,
                                     const char *anchor_panel_id, LnvDockDropZone zone,
                                     float split_ratio)
{
    static const LnvNode none = {0u};
    LnvUiDockSpaceState_ *st = NULL;
    LnvDockPlace_ to;
    LnvResult r;
    size_t id_len = 0u, anchor_len = 0u;
    int32_t p_slot, src;
    uint64_t was;

    r = lnv_wds_resolve_mutable_(ui, dock, "lnv_dock_space_dock_panel", &st, NULL);
    if (r != LNV_OK) return r;
    if (panel_id == NULL) return LNV_ERR_INVALID_ARGUMENT;
    id_len = strlen(panel_id);
    if (id_len == 0u || id_len > LNV_DOCK_MAX_PANEL_ID_BYTES) return LNV_ERR_INVALID_ARGUMENT;

    to.window = -1;
    to.group = -1;
    to.zone = zone;
    r = lnv_wds_validate_zone_ratio_(zone, split_ratio, &to.ratio);
    if (r != LNV_OK) return r;

    /* Reject self-anchor by UTF-8 byte content (never raw C pointer equality). */
    if (anchor_panel_id != NULL) {
        anchor_len = strlen(anchor_panel_id);
        if (anchor_len == id_len && memcmp(anchor_panel_id, panel_id, id_len) == 0) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
    }

    p_slot = lnv_wds_find_panel_(st, panel_id, id_len);
    if (p_slot < 0) return LNV_ERR_NOT_FOUND;
    if (anchor_panel_id != NULL) {
        int32_t anchor_slot = lnv_wds_find_panel_(st, anchor_panel_id, anchor_len);
        const LnvDockFloat_ *f;
        if (anchor_slot < 0) return LNV_ERR_NOT_FOUND;
        to.group = st->panels[anchor_slot].tab_group_idx;
        if (to.group < 0) return LNV_ERR_NOT_FOUND;
        f = lnv_wds_panel_float_(st, anchor_slot);
        if (f != NULL) to.window = (int32_t)(f - st->floats);
    } else if (st->root_node >= 0) {
        to.group = st->default_center_node;
        if (to.group < 0) to.group = lnv_wds_first_tabs_rec_(st, st->root_node, 0u);
        if (to.group < 0) return LNV_ERR_NOT_FOUND;
    }

    /* Beside itself when it is alone in the group, or into the group that it is in: it stays. */
    src = st->panels[p_slot].tab_group_idx;
    if (src >= 0 && src == to.group && (zone == LNV_DOCK_DROP_CENTER || st->nodes[src].panel_count == 1u)) {
        return lnv_dock_space_activate_panel(ui, dock, panel_id);
    }
    r = lnv_wds_relink_(ui, dock, st, (uint32_t)p_slot, &to);
    if (r != LNV_OK) return r;
    was = lnv_wds_active_uid_(st);
    st->active_panel_slot = p_slot;
    lnv_wds_settle_(ui, dock, st, was, NULL, none, true, NULL, 0u);
    return LNV_OK;
}

LnvResult lnv_dock_space_dock_panel(LnvUi *ui, LnvNode dock, const char *panel_id,
                                    const char *anchor_panel_id, LnvDockDropZone zone,
                                    float split_ratio)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_call_(ui, lnv_wds_dock_panel_(ui, dock, panel_id, anchor_panel_id, zone, split_ratio)) : r;
}

static LNV_UI_NOINLINE_ LnvResult lnv_wds_set_panel_flag_(LnvUi *ui, LnvNode dock, const char *panel_id,
                                                           bool value, bool is_pinned, const char *fn)
{
    LnvUiDockSpaceState_ *st = NULL;
    LnvResult r = lnv_ui_begin_call_(ui);
    int32_t p_slot;
    LnvNode window;
    bool *field;
    if (r != LNV_OK) return r;
    r = lnv_wds_resolve_mutable_(ui, dock, fn, &st, NULL);
    if (r != LNV_OK || st == NULL) return lnv_ui_end_call_(ui, (r != LNV_OK) ? r : LNV_ERR_STALE_HANDLE);
    if (panel_id == NULL) return lnv_ui_end_call_(ui, LNV_ERR_INVALID_ARGUMENT);
    p_slot = lnv_wds_find_panel_(st, panel_id, strlen(panel_id));
    if (p_slot < 0) return lnv_ui_end_call_(ui, LNV_ERR_NOT_FOUND);
    field = is_pinned ? &st->panels[p_slot].pinned : &st->panels[p_slot].dirty;
    if (*field != value) {
        *field = value;
        st->state_gen++;
        window = lnv_wds_window_(st, dock, p_slot);
        lnv_ui_mark_node_dirty_handle_(ui, window, LNV_WDS_DIRTY_TREE_);
        if (is_pinned) lnv_uisem_notify_structure_(ui, window);
        lnv_uisem_notify_name_(ui, lnv_semantic_id_virtual(window, LNV_WDS_SUB_TAB_BASE | (uint32_t)p_slot));
    }
    return lnv_ui_end_call_(ui, LNV_OK);
}

static LNV_UI_NOINLINE_ LnvResult lnv_wds_get_panel_flag_(const LnvUi *ui, LnvNode dock, const char *panel_id,
                                                           bool *out_val, bool is_pinned)
{
    LnvUiDockSpaceState_ *st = NULL;
    LnvResult r;
    int32_t p_slot;
    if (panel_id == NULL || out_val == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wds_resolve_(ui, dock, &st, NULL);
    if (r != LNV_OK || st == NULL) return (r != LNV_OK) ? r : LNV_ERR_STALE_HANDLE;
    p_slot = lnv_wds_find_panel_(st, panel_id, strlen(panel_id));
    if (p_slot < 0) return LNV_ERR_NOT_FOUND;
    *out_val = is_pinned ? st->panels[p_slot].pinned : st->panels[p_slot].dirty;
    return LNV_OK;
}

LnvResult lnv_dock_space_set_panel_pinned(LnvUi *ui, LnvNode dock, const char *panel_id, bool pinned)
{
    return lnv_wds_set_panel_flag_(ui, dock, panel_id, pinned, true, "lnv_dock_space_set_panel_pinned");
}

LnvResult lnv_dock_space_is_panel_pinned(const LnvUi *ui, LnvNode dock, const char *panel_id, bool *out_pinned)
{
    return lnv_wds_get_panel_flag_(ui, dock, panel_id, out_pinned, true);
}

LnvResult lnv_dock_space_set_panel_dirty(LnvUi *ui, LnvNode dock, const char *panel_id, bool dirty)
{
    return lnv_wds_set_panel_flag_(ui, dock, panel_id, dirty, false, "lnv_dock_space_set_panel_dirty");
}

LnvResult lnv_dock_space_is_panel_dirty(const LnvUi *ui, LnvNode dock, const char *panel_id, bool *out_dirty)
{
    return lnv_wds_get_panel_flag_(ui, dock, panel_id, out_dirty, false);
}

/* Tells the screen reader and the window that the panel is in. Both can run code of the application, which may take the panel away. */
static LNV_UI_NOINLINE_ void lnv_wds_tell_title_(LnvUi *ui, LnvNode dock, LnvUiDockSpaceState_ *st, uint32_t p_slot)
{
    LnvDockFloat_ *f = lnv_wds_panel_float_(st, (int32_t)p_slot);
    if (f != NULL && f->title_uid == st->panels[p_slot].panel_uid) f->title_uid = 0u;
    lnv_uisem_notify_name_(ui, lnv_semantic_id_virtual(f != NULL ? f->frame : dock, LNV_WDS_SUB_TAB_BASE | p_slot));
    lnv_wds_tell_windows_(ui, dock);
}

static LNV_UI_NOINLINE_ LnvResult lnv_wds_set_panel_str_(LnvUi *ui, LnvNode dock, const char *panel_id,
                                                         const char *val, bool is_title, const char *fn)
{
    LnvUiDockSpaceState_ *st = NULL;
    LnvDockPanel_ *p;
    LnvResult r = lnv_ui_begin_call_(ui);
    int32_t p_slot;
    size_t new_len = 0u;
    char **slot_ptr;
    size_t *slot_len;
    char *copy = NULL;
    if (r != LNV_OK) return r;
    r = lnv_wds_resolve_mutable_(ui, dock, fn, &st, NULL);
    if (r != LNV_OK || st == NULL) return lnv_ui_end_call_(ui, (r != LNV_OK) ? r : LNV_ERR_STALE_HANDLE);
    if (panel_id == NULL) return lnv_ui_end_call_(ui, LNV_ERR_INVALID_ARGUMENT);
    r = lnv_wds_validate_opt_str_(val, is_title ? LNV_DOCK_MAX_TITLE_BYTES : LNV_UI_MAX_ICON_NAME_BYTES,
                                  !is_title, &new_len);
    if (r != LNV_OK) return lnv_ui_end_call_(ui, r);
    p_slot = lnv_wds_find_panel_(st, panel_id, strlen(panel_id));
    if (p_slot < 0) return lnv_ui_end_call_(ui, LNV_ERR_NOT_FOUND);

    p = &st->panels[p_slot];
    slot_ptr = is_title ? &p->title_utf8 : &p->icon_name;
    slot_len = is_title ? &p->title_len : &p->icon_len;
    if (*slot_len == new_len && (new_len == 0u || (*slot_ptr != NULL && memcmp(*slot_ptr, val, new_len) == 0))) {
        return lnv_ui_end_call_(ui, LNV_OK);
    }
    if (is_title || new_len > 0u) {
        copy = lnv_wds_strdup_(ui->alloc, (val != NULL) ? val : "", new_len);
        if (copy == NULL) return lnv_ui_end_call_(ui, LNV_ERR_OUT_OF_MEMORY);
    }

    if (*slot_ptr != NULL) lnv_free(ui->alloc, *slot_ptr, *slot_len + 1u, 1u);
    *slot_ptr = copy;
    *slot_len = new_len;
    st->state_gen++;
    lnv_ui_mark_node_dirty_handle_(ui, lnv_wds_window_(st, dock, p_slot),
                                   LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER |
                                       (is_title ? LNV_UI_DIRTY_SEMANTICS : 0u));
    if (is_title) {
        lnv_w_text_cache_fini_(ui, &p->title_tc);
        lnv_wds_tell_title_(ui, dock, st, (uint32_t)p_slot);
    } else if (new_len > 0u) {
        lnv_ui_icon_mark_needed_(ui, copy);
    }
    return lnv_ui_end_call_(ui, LNV_OK);
}

/* Shared UTF-8-boundary string query for active panel ID (`panel_id == NULL`) and panel title (`panel_id != NULL`). */
static LNV_UI_NOINLINE_ LnvResult lnv_wds_query_panel_str_(const LnvUi *ui, LnvNode dock, const char *panel_id,
                                                           char *out_buf, size_t buf_cap, size_t *out_len)
{
    LnvUiDockSpaceState_ *st = NULL;
    const LnvDockPanel_ *p;
    const char *src;
    size_t copy_len;
    int32_t p_slot;
    bool truncated = false;
    LnvResult r;
    if (out_len != NULL) *out_len = 0u;
    if (out_buf == NULL && buf_cap > 0u) return LNV_ERR_INVALID_ARGUMENT;
    if (out_buf == NULL && out_len == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wds_resolve_(ui, dock, &st, NULL);
    if (r != LNV_OK || st == NULL) return (r != LNV_OK) ? r : LNV_ERR_STALE_HANDLE;
    if (panel_id != NULL) {
        p_slot = lnv_wds_find_panel_(st, panel_id, strlen(panel_id));
    } else {
        p_slot = (st->active_panel_slot >= 0 && (uint32_t)st->active_panel_slot < st->panels_cap &&
                  st->panels[st->active_panel_slot].occupied)
                     ? st->active_panel_slot
                     : -1;
    }
    if (p_slot < 0) return LNV_ERR_NOT_FOUND;
    if (out_buf == NULL || buf_cap == 0u) return LNV_ERR_LIMIT_EXCEEDED;
    p = &st->panels[p_slot];
    src = (panel_id != NULL) ? ((p->title_utf8 != NULL) ? p->title_utf8 : "") : p->panel_id;
    copy_len = (panel_id != NULL) ? p->title_len : p->panel_id_len;
    if (copy_len > buf_cap - 1u) {
        copy_len = buf_cap - 1u;
        while (copy_len > 0u && (((unsigned char)src[copy_len]) & 0xC0u) == 0x80u) {
            copy_len--;
        }
        truncated = true;
    }
    if (copy_len > 0u) memcpy(out_buf, src, copy_len);
    out_buf[copy_len] = '\0';
    if (out_len != NULL) *out_len = copy_len;
    return truncated ? LNV_ERR_LIMIT_EXCEEDED : LNV_OK;
}

LnvResult lnv_dock_space_set_panel_title(LnvUi *ui, LnvNode dock, const char *panel_id, const char *title_utf8)
{
    return lnv_wds_set_panel_str_(ui, dock, panel_id, title_utf8, true, "lnv_dock_space_set_panel_title");
}

LnvResult lnv_dock_space_panel_title(const LnvUi *ui, LnvNode dock, const char *panel_id,
                                     char *out_buf, size_t buf_cap, size_t *out_len)
{
    if (out_len != NULL) *out_len = 0u;
    if (panel_id == NULL) return LNV_ERR_INVALID_ARGUMENT;
    return lnv_wds_query_panel_str_(ui, dock, panel_id, out_buf, buf_cap, out_len);
}

LnvResult lnv_dock_space_set_panel_icon(LnvUi *ui, LnvNode dock, const char *panel_id, const char *icon_name)
{
    return lnv_wds_set_panel_str_(ui, dock, panel_id, icon_name, false, "lnv_dock_space_set_panel_icon");
}

LnvResult lnv_dock_space_panel_count(const LnvUi *ui, LnvNode dock, uint32_t *out_count)
{
    LnvUiDockSpaceState_ *st = NULL;
    LnvResult r;
    if (out_count == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wds_resolve_(ui, dock, &st, NULL);
    if (r != LNV_OK || st == NULL) return (r != LNV_OK) ? r : LNV_ERR_STALE_HANDLE;
    *out_count = st->panel_count;
    return LNV_OK;
}

LnvResult lnv_dock_space_active_panel(const LnvUi *ui, LnvNode dock,
                                      char *out_buf, size_t buf_cap, size_t *out_len)
{
    return lnv_wds_query_panel_str_(ui, dock, NULL, out_buf, buf_cap, out_len);
}

/* ==== Versioned UTF-8 JSON Layout Save / Load (T5-UI-07 Step 2, RFC-0023 §2.7) =============== */

/* A panel id, or null. */
static void lnv_wds_save_panel_id_(LnvJsonWriter *w, const LnvDockPanel_ *p)
{
    if (p != NULL) (void)lnv_json_write_string_n(w, lnv_str_make(p->panel_id, p->panel_id_len));
    else (void)lnv_json_write_null(w);
}

/* Whole numbers without ".0", as before. */
static void lnv_wds_save_coord_(LnvJsonWriter *w, const char *key, float v)
{
    (void)lnv_json_write_key(w, key);
    if (fabsf(v) < 16777216.0f && v == floorf(v)) (void)lnv_json_write_i64(w, (int64_t)v);
    else (void)lnv_json_write_f64(w, (double)v);
}

static LNV_UI_NOINLINE_ void lnv_wds_save_pinned_array_(const LnvUiDockSpaceState_ *st,
                                                        const uint32_t *slots, uint32_t count, LnvJsonWriter *w)
{
    uint32_t i;
    bool any = false;
    for (i = 0u; i < count; ++i) {
        if (slots[i] < st->panels_cap && st->panels[slots[i]].occupied && st->panels[slots[i]].pinned) {
            any = true;
            break;
        }
    }
    if (!any) return;
    (void)lnv_json_write_key(w, "pinned");
    (void)lnv_json_begin_array(w);
    for (i = 0u; i < count; ++i) {
        if (slots[i] < st->panels_cap && st->panels[slots[i]].occupied && st->panels[slots[i]].pinned) {
            lnv_wds_save_panel_id_(w, &st->panels[slots[i]]);
        }
    }
    (void)lnv_json_end_array(w);
}

static LnvResult lnv_wds_save_node_rec_(const LnvUiDockSpaceState_ *st, int32_t idx,
                                        uint32_t depth, LnvJsonWriter *w)
{
    const LnvDockTreeNode_ *tn;
    LnvResult r;
    uint32_t i;
    if (depth > LNV_DOCK_MAX_DEPTH) return LNV_ERR_LIMIT_EXCEEDED;
    if (idx < 0 || (uint32_t)idx >= st->nodes_cap) return LNV_ERR_INVALID_DATA;
    tn = &st->nodes[idx];

    if (tn->kind == LNV_DOCK_NODE_SPLIT_) {
        (void)lnv_json_begin_object(w);
        (void)lnv_json_write_key(w, "type");
        (void)lnv_json_write_string(w, "split");
        (void)lnv_json_write_key(w, "vertical");
        (void)lnv_json_write_bool(w, tn->vertical);
        (void)lnv_json_write_key(w, "ratio");
        (void)lnv_json_write_f64(w, (double)tn->split_ratio);
        (void)lnv_json_write_key(w, "first");
        r = lnv_wds_save_node_rec_(st, tn->child_a, depth + 1u, w);
        if (r != LNV_OK) return r;
        (void)lnv_json_write_key(w, "second");
        r = lnv_wds_save_node_rec_(st, tn->child_b, depth + 1u, w);
        if (r != LNV_OK) return r;
        return lnv_json_end_object(w);
    }

    if (tn->kind == LNV_DOCK_NODE_TABS_) {
        (void)lnv_json_begin_object(w);
        (void)lnv_json_write_key(w, "type");
        (void)lnv_json_write_string(w, "tabs");
        (void)lnv_json_write_key(w, "panels");
        (void)lnv_json_begin_array(w);
        for (i = 0u; i < tn->panel_count; ++i) {
            const uint32_t slot = tn->panel_slots[i];
            if (slot >= st->panels_cap || !st->panels[slot].occupied) return LNV_ERR_INVALID_DATA;
            lnv_wds_save_panel_id_(w, &st->panels[slot]);
        }
        (void)lnv_json_end_array(w);
        (void)lnv_json_write_key(w, "active");
        (void)lnv_json_write_u64(w, tn->active_tab);
        lnv_wds_save_pinned_array_(st, tn->panel_slots, tn->panel_count, w);
        return lnv_json_end_object(w);
    }

    return LNV_ERR_INVALID_DATA;
}

LnvResult lnv_dock_space_save_layout(const LnvUi *ui, LnvNode dock, LnvStrBuf *out_json)
{
    LnvUiDockSpaceState_ *st = NULL;
    const LnvDockPanel_ *active = NULL, *center = NULL;
    LnvStrBuf tmp;
    LnvJsonWriter w;
    uint32_t i;
    LnvResult r;

    if (out_json == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wds_resolve_(ui, dock, &st, NULL);
    if (r != LNV_OK || st == NULL) return (r != LNV_OK) ? r : LNV_ERR_STALE_HANDLE;

    if (st->active_panel_slot >= 0 && (uint32_t)st->active_panel_slot < st->panels_cap &&
        st->panels[st->active_panel_slot].occupied) {
        active = &st->panels[st->active_panel_slot];
    }
    if (st->default_center_node >= 0 && (uint32_t)st->default_center_node < st->nodes_cap) {
        const LnvDockTreeNode_ *dc = &st->nodes[st->default_center_node];
        if (dc->kind == LNV_DOCK_NODE_TABS_ && dc->panel_count > 0u) {
            const uint32_t slot = dc->panel_slots[(dc->active_tab < dc->panel_count) ? dc->active_tab : 0u];
            if (slot < st->panels_cap && st->panels[slot].occupied) center = &st->panels[slot];
        }
    }

    lnv_strbuf_init(&tmp, ui->alloc);
    (void)lnv_json_writer_init(&w, &tmp, 0u);
    (void)lnv_json_begin_object(&w);
    (void)lnv_json_write_key(&w, "version");
    (void)lnv_json_write_u64(&w, 1u);
    (void)lnv_json_write_key(&w, "active");
    lnv_wds_save_panel_id_(&w, active);
    (void)lnv_json_write_key(&w, "default_center");
    lnv_wds_save_panel_id_(&w, center);
    (void)lnv_json_write_key(&w, "root");
    if (st->root_node >= 0) r = lnv_wds_save_node_rec_(st, st->root_node, 1u, &w);
    else (void)lnv_json_write_null(&w);
    (void)lnv_json_write_key(&w, "floating");
    (void)lnv_json_begin_array(&w);
    for (i = 0u; st->floats != NULL && r == LNV_OK && i < LNV_DOCK_MAX_FLOATING; ++i) {
        const LnvDockFloat_ *f = &st->floats[i];
        LnvRect eff;
        if (f->frame.id == 0u) continue;
        /* Use current effective viewport position/size (synced from host/OS); while minimized
         * (0x0 metrics) preserve last known non-zero size/position; on Wayland/Host x/y degrade
         * gracefully to the last placement hint (RFC-0023 §2.7). */
        eff = lnv_wds_float_rect_now_(ui, st, f);
        (void)lnv_json_begin_object(&w);
        lnv_wds_save_coord_(&w, "x", eff.x);
        lnv_wds_save_coord_(&w, "y", eff.y);
        lnv_wds_save_coord_(&w, "w", eff.w);
        lnv_wds_save_coord_(&w, "h", eff.h);
        (void)lnv_json_write_key(&w, "root");
        r = lnv_wds_save_node_rec_(st, f->root, 1u, &w);
        (void)lnv_json_end_object(&w);
    }
    (void)lnv_json_end_array(&w);
    (void)lnv_json_end_object(&w);
    if (r == LNV_OK) r = lnv_json_writer_finish(&w);
    if (r == LNV_OK && tmp.len > LNV_DOCK_MAX_JSON_BYTES) r = LNV_ERR_LIMIT_EXCEEDED;

    /* Reserve destination BEFORE clearing so out_json remains untouched on OOM. */
    if (r == LNV_OK) r = lnv_strbuf_reserve(out_json, tmp.len);
    if (r == LNV_OK) {
        lnv_strbuf_clear(out_json);
        r = lnv_strbuf_append(out_json, lnv_strbuf_view(&tmp));
    }

    lnv_strbuf_destroy(&tmp);
    return r;
}

typedef struct LnvDockLoadFloatItem_ {
    int32_t root;               /* of its tree, in the nodes of the builder */
    uint32_t front;             /* the panel whose title the window gets */
    LnvRect req_rect;
    int32_t reuse;              /* the window in `floats` that it takes over; -1: a new one */
    LnvNode frame;
    uint32_t staged_idx;
} LnvDockLoadFloatItem_;

typedef struct LnvDockLoadBuilder_ {
    const LnvAllocator *alloc;
    const LnvUiDockSpaceState_ *st;
    LnvDockTreeNode_ *nodes;
    uint32_t nodes_cap;
    uint32_t node_count;
    uint32_t json_node_count;
    int32_t *panel_group;
    bool *panel_placed;
    bool *panel_pinned;
    uint32_t panels_cap;
    LnvStr seen_ids[LNV_DOCK_MAX_PANELS];
    uint32_t seen_count;
    LnvDockLoadFloatItem_ float_items[LNV_DOCK_MAX_FLOATING];
    uint32_t float_item_count;
} LnvDockLoadBuilder_;

static void lnv_wds_builder_destroy_(LnvDockLoadBuilder_ *b)
{
    uint32_t i;
    if (b == NULL || b->alloc == NULL) return;
    if (b->nodes != NULL) {
        for (i = 0u; i < b->nodes_cap; ++i) {
            if (b->nodes[i].panel_slots != NULL) {
                lnv_free(b->alloc, b->nodes[i].panel_slots,
                         (size_t)b->nodes[i].panel_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
            }
        }
        lnv_free(b->alloc, b->nodes, (size_t)b->nodes_cap * sizeof(LnvDockTreeNode_),
                 LNV_ALIGNOF(LnvDockTreeNode_));
        b->nodes = NULL;
    }
    if (b->panel_group != NULL) {
        lnv_free(b->alloc, b->panel_group, (size_t)b->panels_cap * sizeof(int32_t), LNV_ALIGNOF(int32_t));
        b->panel_group = NULL;
    }
    if (b->panel_placed != NULL) {
        lnv_free(b->alloc, b->panel_placed, (size_t)b->panels_cap * sizeof(bool), LNV_ALIGNOF(bool));
        b->panel_placed = NULL;
    }
    if (b->panel_pinned != NULL) {
        lnv_free(b->alloc, b->panel_pinned, (size_t)b->panels_cap * sizeof(bool), LNV_ALIGNOF(bool));
        b->panel_pinned = NULL;
    }
    b->nodes_cap = 0u;
    b->node_count = 0u;
}

static LnvResult lnv_wds_builder_alloc_node_(LnvDockLoadBuilder_ *b, LnvDockNodeKind_ kind, int32_t *out_idx)
{
    if (b->node_count >= LNV_DOCK_MAX_NODES) return LNV_ERR_LIMIT_EXCEEDED;
    if (b->node_count >= b->nodes_cap) {
        uint32_t new_cap = (b->nodes_cap == 0u) ? 8u : (b->nodes_cap * 2u);
        size_t old_bytes = 0u, new_bytes = 0u;
        LnvDockTreeNode_ *next;
        if (new_cap > LNV_DOCK_MAX_NODES) new_cap = LNV_DOCK_MAX_NODES;
        if (lnv_mul_overflow_size((size_t)b->nodes_cap, sizeof(LnvDockTreeNode_), &old_bytes) ||
            lnv_mul_overflow_size((size_t)new_cap, sizeof(LnvDockTreeNode_), &new_bytes)) {
            return LNV_ERR_OUT_OF_MEMORY;
        }
        next = (LnvDockTreeNode_ *)lnv_alloc(b->alloc, new_bytes, LNV_ALIGNOF(LnvDockTreeNode_));
        if (next == NULL) return LNV_ERR_OUT_OF_MEMORY;
        memset(next, 0, new_bytes);
        if (b->nodes != NULL) {
            memcpy(next, b->nodes, old_bytes);
            lnv_free(b->alloc, b->nodes, old_bytes, LNV_ALIGNOF(LnvDockTreeNode_));
        }
        b->nodes = next;
        b->nodes_cap = new_cap;
    }
    {
        uint32_t idx = b->node_count++;
        memset(&b->nodes[idx], 0, sizeof(LnvDockTreeNode_));
        b->nodes[idx].kind = kind;
        b->nodes[idx].parent = -1;
        b->nodes[idx].child_a = -1;
        b->nodes[idx].child_b = -1;
        b->nodes[idx].split_ratio = 0.5f;
        *out_idx = (int32_t)idx;
    }
    return LNV_OK;
}

static LnvResult lnv_wds_builder_tabs_reserve_(LnvDockLoadBuilder_ *b, LnvDockTreeNode_ *tabs, uint32_t min_cap)
{
    uint32_t new_cap;
    size_t old_bytes = 0u, new_bytes = 0u;
    uint32_t *next;
    if (min_cap > LNV_DOCK_MAX_PANELS) return LNV_ERR_LIMIT_EXCEEDED;
    if (tabs->panel_cap >= min_cap) return LNV_OK;
    new_cap = (tabs->panel_cap == 0u) ? 4u : tabs->panel_cap;
    while (new_cap < min_cap) {
        new_cap *= 2u;
        if (new_cap > LNV_DOCK_MAX_PANELS) new_cap = LNV_DOCK_MAX_PANELS;
    }
    if (lnv_mul_overflow_size((size_t)tabs->panel_cap, sizeof(uint32_t), &old_bytes) ||
        lnv_mul_overflow_size((size_t)new_cap, sizeof(uint32_t), &new_bytes)) {
        return LNV_ERR_OUT_OF_MEMORY;
    }
    next = (uint32_t *)lnv_alloc(b->alloc, new_bytes, LNV_ALIGNOF(uint32_t));
    if (next == NULL) return LNV_ERR_OUT_OF_MEMORY;
    if (tabs->panel_slots != NULL) {
        memcpy(next, tabs->panel_slots, old_bytes);
        lnv_free(b->alloc, tabs->panel_slots, old_bytes, LNV_ALIGNOF(uint32_t));
    }
    tabs->panel_slots = next;
    tabs->panel_cap = new_cap;
    return LNV_OK;
}

static int32_t lnv_wds_builder_first_tabs_rec_(const LnvDockLoadBuilder_ *b, int32_t idx, uint32_t depth)
{
    const LnvDockTreeNode_ *tn;
    int32_t res;
    if (idx < 0 || (uint32_t)idx >= b->node_count || depth > LNV_DOCK_MAX_DEPTH + 2u) return -1;
    tn = &b->nodes[idx];
    if (tn->kind == LNV_DOCK_NODE_TABS_) return idx;
    if (tn->kind == LNV_DOCK_NODE_SPLIT_) {
        res = lnv_wds_builder_first_tabs_rec_(b, tn->child_a, depth + 1u);
        if (res >= 0) return res;
        return lnv_wds_builder_first_tabs_rec_(b, tn->child_b, depth + 1u);
    }
    return -1;
}

/* An object with these keys and no others; the parser has already refused the same key twice. */
static LnvResult lnv_wds_json_check_obj_(const LnvJsonValue *obj, const char *const *keys, uint32_t key_count)
{
    uint32_t i, k;
    if (lnv_json_type(obj) != LNV_JSON_OBJECT || lnv_json_count(obj) > key_count) return LNV_ERR_INVALID_DATA;
    for (i = 0u; i < lnv_json_count(obj); ++i) {
        for (k = 0u; k < key_count && !lnv_str_eq(lnv_json_key_at(obj, i), lnv_str_from_cstr(keys[k])); ++k) { }
        if (k == key_count) return LNV_ERR_INVALID_DATA;
    }
    return LNV_OK;
}

/* 1, but not 1.0: strict, as from the first version of the format on. */
static LnvResult lnv_wds_json_get_integer_(const LnvJsonValue *v, uint64_t *out)
{
    return lnv_json_type(v) == LNV_JSON_INTEGER ? lnv_json_get_u64(v, out) : LNV_ERR_INVALID_DATA;
}

static LnvResult lnv_wds_json_get_panel_id_(const LnvJsonValue *v, LnvStr *out_id)
{
    size_t i;
    LnvResult r = lnv_json_get_string(v, out_id);
    if (r != LNV_OK) return LNV_ERR_INVALID_DATA;
    if (out_id->len > LNV_DOCK_MAX_PANEL_ID_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    for (i = 0u; i < out_id->len; ++i) {
        const unsigned char c = (unsigned char)out_id->ptr[i];
        if (c < 0x20u || c == 0x7Fu) return LNV_ERR_INVALID_DATA;
    }
    return out_id->len > 0u ? LNV_OK : LNV_ERR_INVALID_DATA;
}

static LnvResult lnv_wds_builder_record_panel_id_(LnvDockLoadBuilder_ *b, LnvStr id)
{
    uint32_t i;
    for (i = 0u; i < b->seen_count; ++i) {
        if (lnv_str_eq(b->seen_ids[i], id)) return LNV_ERR_INVALID_DATA; /* duplicate panel_id across layout document */
    }
    if (b->seen_count >= LNV_DOCK_MAX_PANELS) return LNV_ERR_LIMIT_EXCEEDED;
    b->seen_ids[b->seen_count++] = id;
    return LNV_OK;
}

static LNV_UI_NOINLINE_ LnvResult lnv_wds_load_pinned_(LnvDockLoadBuilder_ *b, const LnvJsonValue *v_panels,
                                                       const LnvJsonValue *v_pinned, uint32_t panel_count)
{
    uint32_t pin_count, j, k;
    if (v_pinned == NULL) return LNV_OK;
    if (lnv_json_type(v_pinned) != LNV_JSON_ARRAY) return LNV_ERR_INVALID_DATA;
    pin_count = lnv_json_count(v_pinned);
    if (pin_count > LNV_DOCK_MAX_PANELS) return LNV_ERR_LIMIT_EXCEEDED;
    for (j = 0u; j < pin_count; ++j) {
        LnvStr pid;
        bool in_group = false;
        LnvResult r = lnv_wds_json_get_panel_id_(lnv_json_at(v_pinned, j), &pid);
        if (r != LNV_OK) return r;
        for (k = 0u; k < j; ++k) {
            LnvStr prev;
            (void)lnv_json_get_string(lnv_json_at(v_pinned, k), &prev);
            if (lnv_str_eq(prev, pid)) return LNV_ERR_INVALID_DATA;
        }
        for (k = 0u; k < panel_count; ++k) {
            LnvStr cand;
            (void)lnv_json_get_string(lnv_json_at(v_panels, k), &cand);
            if (lnv_str_eq(cand, pid)) {
                in_group = true;
                break;
            }
        }
        if (in_group) {
            int32_t p_slot = lnv_wds_find_panel_(b->st, pid.ptr, pid.len);
            if (p_slot >= 0) b->panel_pinned[p_slot] = true;
        }
    }
    return LNV_OK;
}

static LnvResult lnv_wds_load_node_rec_(LnvDockLoadBuilder_ *b, const LnvJsonValue *val,
                                        uint32_t tree_depth, int32_t *out_idx)
{
    static const char *const split_keys[] = {"type", "vertical", "ratio", "first", "second"};
    static const char *const tabs_keys[] = {"type", "panels", "active", "pinned"};
    LnvStr type;
    LnvResult r;

    *out_idx = -1;
    if (tree_depth > LNV_DOCK_MAX_DEPTH) return LNV_ERR_LIMIT_EXCEEDED;
    if (b->json_node_count >= LNV_DOCK_MAX_NODES) return LNV_ERR_LIMIT_EXCEEDED;
    b->json_node_count++;

    if (lnv_json_get_string(lnv_json_find(val, "type"), &type) != LNV_OK) return LNV_ERR_INVALID_DATA;

    if (lnv_str_eq(type, LNV_STR("split"))) {
        bool is_vertical = false;
        double ratio_d = 0.0;
        int32_t idx_a = -1, idx_b = -1;

        r = lnv_wds_json_check_obj_(val, split_keys, LNV_ARRAY_COUNT(split_keys));
        if (r != LNV_OK) return r;
        if (lnv_json_count(val) != LNV_ARRAY_COUNT(split_keys)) return LNV_ERR_INVALID_DATA;
        if (lnv_json_get_bool(lnv_json_find(val, "vertical"), &is_vertical) != LNV_OK) return LNV_ERR_INVALID_DATA;
        if (lnv_json_get_f64(lnv_json_find(val, "ratio"), &ratio_d) != LNV_OK) return LNV_ERR_INVALID_DATA;
        if (!isfinite(ratio_d) || ratio_d < LNV_WDS_JSON_MIN_RATIO_ || ratio_d > LNV_WDS_JSON_MAX_RATIO_) {
            return LNV_ERR_INVALID_DATA;
        }

        r = lnv_wds_load_node_rec_(b, lnv_json_find(val, "first"), tree_depth + 1u, &idx_a);
        if (r != LNV_OK) return r;
        r = lnv_wds_load_node_rec_(b, lnv_json_find(val, "second"), tree_depth + 1u, &idx_b);
        if (r != LNV_OK) return r;

        if (idx_a >= 0 && idx_b >= 0) {
            int32_t sp_idx = -1;
            float rf = (float)ratio_d;
            if (rf < LNV_WDS_MIN_RATIO) rf = LNV_WDS_MIN_RATIO;
            if (rf > LNV_WDS_MAX_RATIO) rf = LNV_WDS_MAX_RATIO;
            r = lnv_wds_builder_alloc_node_(b, LNV_DOCK_NODE_SPLIT_, &sp_idx);
            if (r != LNV_OK) return r;
            b->nodes[sp_idx].vertical = is_vertical;
            b->nodes[sp_idx].split_ratio = rf;
            b->nodes[sp_idx].child_a = idx_a;
            b->nodes[sp_idx].child_b = idx_b;
            b->nodes[idx_a].parent = sp_idx;
            b->nodes[idx_b].parent = sp_idx;
            *out_idx = sp_idx;
        } else if (idx_a >= 0) {
            *out_idx = idx_a;
        } else if (idx_b >= 0) {
            *out_idx = idx_b;
        }
        return LNV_OK;
    }

    if (lnv_str_eq(type, LNV_STR("tabs"))) {
        const LnvJsonValue *v_panels, *v_active;
        uint64_t active_idx = 0u;
        uint32_t panel_count;
        uint32_t matched_count = 0u;
        uint32_t i;

        r = lnv_wds_json_check_obj_(val, tabs_keys, LNV_ARRAY_COUNT(tabs_keys));
        if (r != LNV_OK) return r;
        v_panels = lnv_json_find(val, "panels");
        if (lnv_json_type(v_panels) != LNV_JSON_ARRAY) return LNV_ERR_INVALID_DATA;
        panel_count = lnv_json_count(v_panels);
        if (panel_count > LNV_DOCK_MAX_PANELS) return LNV_ERR_LIMIT_EXCEEDED;

        v_active = lnv_json_find(val, "active");
        if (v_active != NULL) {
            if (lnv_wds_json_get_integer_(v_active, &active_idx) != LNV_OK) return LNV_ERR_INVALID_DATA;
            if (active_idx >= (panel_count > 0u ? panel_count : 1u)) return LNV_ERR_INVALID_DATA;
        }

        /* Pass 1: validate every panel_id, enforce global uniqueness, count registered hits. */
        for (i = 0u; i < panel_count; ++i) {
            LnvStr id;
            int32_t found_slot;
            r = lnv_wds_json_get_panel_id_(lnv_json_at(v_panels, i), &id);
            if (r != LNV_OK) return r;
            r = lnv_wds_builder_record_panel_id_(b, id);
            if (r != LNV_OK) return r;
            found_slot = lnv_wds_find_panel_(b->st, id.ptr, id.len);
            if (found_slot >= 0) {
                b->panel_pinned[found_slot] = false;
                matched_count++;
            }
        }

        r = lnv_wds_load_pinned_(b, v_panels, lnv_json_find(val, "pinned"), panel_count);
        if (r != LNV_OK) return r;

        if (matched_count == 0u) return LNV_OK;

        /* Pass 2: materialize candidate TABS node with registered panels. */
        {
            int32_t tabs_idx = -1;
            uint32_t mapped_active = 0u;
            uint32_t out_pos = 0u;
            r = lnv_wds_builder_alloc_node_(b, LNV_DOCK_NODE_TABS_, &tabs_idx);
            if (r != LNV_OK) return r;
            r = lnv_wds_builder_tabs_reserve_(b, &b->nodes[tabs_idx], matched_count);
            if (r != LNV_OK) return r;
            for (i = 0u; i < panel_count; ++i) {
                LnvStr id;
                int32_t p_slot;
                (void)lnv_json_get_string(lnv_json_at(v_panels, i), &id);
                p_slot = lnv_wds_find_panel_(b->st, id.ptr, id.len);
                if (p_slot < 0) continue;
                b->nodes[tabs_idx].panel_slots[out_pos] = (uint32_t)p_slot;
                b->panel_group[p_slot] = tabs_idx;
                b->panel_placed[p_slot] = true;
                if (i == active_idx) mapped_active = out_pos;
                out_pos++;
            }
            b->nodes[tabs_idx].panel_count = out_pos;
            b->nodes[tabs_idx].active_tab = mapped_active;
            *out_idx = tabs_idx;
        }
        return LNV_OK;
    }

    return LNV_ERR_INVALID_DATA;
}

static int32_t lnv_wds_builder_root_of_(const LnvDockLoadBuilder_ *b, uint32_t slot)
{
    int32_t idx = b->panel_group[slot];
    while (idx >= 0 && b->nodes[idx].parent >= 0) idx = b->nodes[idx].parent;
    return idx;
}

/* Whether everything that the windows of the layout need is still as it was, after the host has made them. */
static LnvResult lnv_wds_load_check_(const LnvUi *ui, const LnvUiDockSpaceState_ *st, const LnvDockLoadBuilder_ *b)
{
    uint32_t i, k;
    for (i = 0u; i < st->panels_cap; ++i) {
        const int32_t root = st->panels[i].occupied ? lnv_wds_builder_root_of_(b, i) : -1;
        for (k = 0u; root >= 0 && k < b->float_item_count; ++k) {
            const LnvResult r = b->float_items[k].root == root ? lnv_uitree_may_rehang_(ui, st->panels[i].content, b->float_items[k].frame, true) : LNV_OK;
            if (r != LNV_OK) return r;
        }
    }
    return LNV_OK;
}

static bool lnv_wds_load_reuses_(const LnvDockLoadBuilder_ *b, uint32_t window)
{
    uint32_t k;
    for (k = 0u; k < b->float_item_count; ++k) {
        if (b->float_items[k].reuse == (int32_t)window) return true;
    }
    return false;
}

/* Nothing has come of it: the windows that have been made for it go again. */
static void lnv_wds_load_back_(LnvUi *ui, const LnvDockLoadBuilder_ *b, LnvUiViewportStaged_ *staged, uint32_t staged_count)
{
    uint32_t k;
    for (; staged_count > 0u; --staged_count) lnv_ui_viewport_stage_abort_(ui, &staged[staged_count - 1u]);
    for (k = 0u; k < b->float_item_count; ++k) {
        if (b->float_items[k].reuse < 0) lnv_wds_drop_frame_(ui, b->float_items[k].frame);
    }
}

static LnvResult lnv_wds_load_layout_(LnvUi *ui, LnvNode dock, const char *json, size_t len)
{
    LnvUiDockSpaceState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    static const char *const doc_keys[] = {"version", "active", "default_center", "root", "floating"};
    static const char *const float_keys[] = {"x", "y", "w", "h", "root"};
    LnvJsonParseDesc desc;
    LnvJsonDoc *doc = NULL;
    LnvDockLoadBuilder_ b;
    LnvResult r;
    const LnvJsonValue *top = NULL;
    const LnvJsonValue *v_root = NULL;
    const LnvJsonValue *v_floating = NULL;
    const LnvJsonValue *v = NULL;
    LnvStr active_id = LNV_STR(""), center_id = LNV_STR("");   /* empty: null or missing */
    uint64_t version = 0u;
    int32_t cand_root = -1;
    int32_t cand_default_center = -1;
    int32_t cand_active_slot = -1;
    uint32_t i;

    r = lnv_wds_resolve_mutable_(ui, dock, "lnv_dock_space_load_layout", &st, &n);
    if (r != LNV_OK || st == NULL || n == NULL) return (r != LNV_OK) ? r : LNV_ERR_STALE_HANDLE;
    if (json == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (len == 0u) return LNV_ERR_INVALID_DATA;
    if (len > LNV_DOCK_MAX_JSON_BYTES) return LNV_ERR_LIMIT_EXCEEDED;

    /* Fixed caller-enforced parser budgets (never read limits from untrusted input).
     * JSON DOM depth accounts for fixed wrapper containers (+2 main, +4 floating) while
     * semantic layout-node recursion remains strictly capped at LNV_DOCK_MAX_DEPTH (32). */
    desc = lnv_json_parse_desc_default();
    desc.flags = LNV_JSON_REJECT_DUPLICATE_KEYS;
    desc.max_bytes = LNV_DOCK_MAX_JSON_BYTES;
    desc.max_depth = LNV_WDS_JSON_MAX_DOM_DEPTH_;
    desc.max_values = LNV_WDS_JSON_MAX_VALUES_;
    r = lnv_json_parse(ui->alloc, json, len, &desc, &doc, NULL);
    if (r != LNV_OK) {
        return (r == LNV_ERR_PARSE) ? LNV_ERR_INVALID_DATA : r;
    }
    top = lnv_json_root(doc);

    memset(&b, 0, sizeof(b));
    b.alloc = ui->alloc;
    b.st = st;
    b.panels_cap = st->panels_cap;

    r = lnv_wds_json_check_obj_(top, doc_keys, LNV_ARRAY_COUNT(doc_keys));
    if (r != LNV_OK) goto fail;
    if (lnv_wds_json_get_integer_(lnv_json_find(top, "version"), &version) != LNV_OK || version != 1u) {
        r = LNV_ERR_INVALID_DATA;
        goto fail;
    }

    v_root = lnv_json_find(top, "root");
    if (lnv_json_type(v_root) != LNV_JSON_NULL && lnv_json_type(v_root) != LNV_JSON_OBJECT) {
        r = LNV_ERR_INVALID_DATA;
        goto fail;
    }

    v = lnv_json_find(top, "active");
    if (v != NULL && lnv_json_type(v) != LNV_JSON_NULL) {
        r = lnv_wds_json_get_panel_id_(v, &active_id);
        if (r != LNV_OK) goto fail;
    }

    v = lnv_json_find(top, "default_center");
    if (v != NULL && lnv_json_type(v) != LNV_JSON_NULL) {
        r = lnv_wds_json_get_panel_id_(v, &center_id);
        if (r != LNV_OK) goto fail;
    }

    v_floating = lnv_json_find(top, "floating");
    if (v_floating != NULL) {
        if (lnv_json_type(v_floating) != LNV_JSON_ARRAY) {
            r = LNV_ERR_INVALID_DATA;
            goto fail;
        }
        if (lnv_json_count(v_floating) > LNV_WDS_MAX_FLOATING_JSON_) {
            r = LNV_ERR_LIMIT_EXCEEDED;
            goto fail;
        }
    }

    if (b.panels_cap > 0u) {
        size_t pg_bytes = 0u, pp_bytes = 0u;
        if (lnv_mul_overflow_size((size_t)b.panels_cap, sizeof(int32_t), &pg_bytes) ||
            lnv_mul_overflow_size((size_t)b.panels_cap, sizeof(bool), &pp_bytes)) {
            r = LNV_ERR_OUT_OF_MEMORY;
            goto fail;
        }
        b.panel_group = (int32_t *)lnv_alloc(ui->alloc, pg_bytes, LNV_ALIGNOF(int32_t));
        b.panel_placed = (bool *)lnv_alloc(ui->alloc, pp_bytes, LNV_ALIGNOF(bool));
        b.panel_pinned = (bool *)lnv_alloc(ui->alloc, pp_bytes, LNV_ALIGNOF(bool));
        if (b.panel_group == NULL || b.panel_placed == NULL || b.panel_pinned == NULL) {
            r = LNV_ERR_OUT_OF_MEMORY;
            goto fail;
        }
        for (i = 0u; i < b.panels_cap; ++i) {
            b.panel_group[i] = -1;
            b.panel_placed[i] = false;
            b.panel_pinned[i] = st->panels[i].occupied ? st->panels[i].pinned : false;
        }
    }

    if (lnv_json_type(v_root) == LNV_JSON_OBJECT) {
        r = lnv_wds_load_node_rec_(&b, v_root, 1u, &cand_root);
        if (r != LNV_OK) goto fail;
    }

    /* Parse & validate optional floating array entries (T5-UI-07 Step 3, RFC-0023 §2.7):
     * - Strict geometry bounds: finite x,y in [-32768, 32768], finite w,h in (0, 4096].
     * - Unknown-only entries are ignored; the others get a window with a tree of its own. */
    if (v_floating != NULL) {
        for (i = 0u; i < lnv_json_count(v_floating); ++i) {
            const LnvJsonValue *fi = lnv_json_at(v_floating, i);
            const LnvJsonValue *f_root = lnv_json_find(fi, "root");
            double fx = 0.0, fy = 0.0, fw = 0.0, fh = 0.0;
            LnvDockLoadFloatItem_ *item;
            int32_t f_idx = -1, first;

            r = lnv_wds_json_check_obj_(fi, float_keys, LNV_ARRAY_COUNT(float_keys));
            if (r != LNV_OK) goto fail;
            if (lnv_json_get_f64(lnv_json_find(fi, "x"), &fx) != LNV_OK ||
                lnv_json_get_f64(lnv_json_find(fi, "y"), &fy) != LNV_OK ||
                lnv_json_get_f64(lnv_json_find(fi, "w"), &fw) != LNV_OK ||
                lnv_json_get_f64(lnv_json_find(fi, "h"), &fh) != LNV_OK ||
                !isfinite(fx) || !isfinite(fy) || !isfinite(fw) || !isfinite(fh) ||
                fabs(fx) > LNV_WDS_FLOAT_POS_MAX_DIP_ || fabs(fy) > LNV_WDS_FLOAT_POS_MAX_DIP_ ||
                fw <= 0.0 || fh <= 0.0 ||
                fw > (double)LNV_WDS_FLOAT_MAX_DIP_ || fh > (double)LNV_WDS_FLOAT_MAX_DIP_) {
                r = LNV_ERR_INVALID_DATA;
                goto fail;
            }
            if (lnv_json_type(f_root) != LNV_JSON_OBJECT) {
                r = LNV_ERR_INVALID_DATA;
                goto fail;
            }
            r = lnv_wds_load_node_rec_(&b, f_root, 1u, &f_idx);
            if (r != LNV_OK) goto fail;
            first = lnv_wds_builder_first_tabs_rec_(&b, f_idx, 0u);
            if (first < 0) continue;
            item = &b.float_items[b.float_item_count++];   /* `floating` has no more than there is room for */
            memset(item, 0, sizeof(*item));
            item->root = f_idx;
            item->front = b.nodes[first].panel_slots[b.nodes[first].active_tab];
            item->reuse = -1;
            item->req_rect = lnv_wds_normalize_float_rect_(
                &st->panels[item->front], lnv_rect((float)fx, (float)fy, (float)fw, (float)fh));
        }
    }

    /* Restore preserved default_center group if its panel_id was placed in the main tree;
     * otherwise deterministically fall back to the first TABS leaf. */
    cand_default_center = -1;
    if (center_id.len > 0u) {
        int32_t dc_slot = lnv_wds_find_panel_(st, center_id.ptr, center_id.len);
        if (dc_slot >= 0 && b.panel_group[dc_slot] >= 0 && lnv_wds_builder_root_of_(&b, (uint32_t)dc_slot) == cand_root) {
            cand_default_center = b.panel_group[dc_slot];
        }
    }
    if (cand_default_center < 0) {
        cand_default_center = lnv_wds_builder_first_tabs_rec_(&b, cand_root, 0u);
    }

    /* Fallback: place any currently registered panels omitted from JSON into default center group. */
    for (i = 0u; i < st->panels_cap; ++i) {
        if (!st->panels[i].occupied || b.panel_placed[i]) continue;
        if (cand_default_center < 0) {
            r = lnv_wds_builder_alloc_node_(&b, LNV_DOCK_NODE_TABS_, &cand_default_center);
            if (r != LNV_OK) goto fail;
            cand_root = cand_default_center;
        }
        r = lnv_wds_builder_tabs_reserve_(&b, &b.nodes[cand_default_center],
                                          b.nodes[cand_default_center].panel_count + 1u);
        if (r != LNV_OK) goto fail;
        {
            LnvDockTreeNode_ *g = &b.nodes[cand_default_center];
            g->panel_slots[g->panel_count++] = i;
            b.panel_group[i] = cand_default_center;
            b.panel_placed[i] = true;
        }
    }

    /* Resolve active panel slot (docked or floating) & ensure its tab is selected. */
    if (active_id.len > 0u) {
        int32_t a_slot = lnv_wds_find_panel_(st, active_id.ptr, active_id.len);
        if (a_slot >= 0 && b.panel_group[a_slot] >= 0) {
            LnvDockTreeNode_ *ag = &b.nodes[b.panel_group[a_slot]];
            uint32_t j;
            for (j = 0u; j < ag->panel_count; ++j) {
                if (ag->panel_slots[j] == (uint32_t)a_slot) ag->active_tab = j;
            }
            cand_active_slot = a_slot;
        }
    }
    if (cand_active_slot < 0 && cand_default_center >= 0 && b.nodes[cand_default_center].panel_count > 0u) {
        cand_active_slot = (int32_t)b.nodes[cand_default_center].panel_slots[b.nodes[cand_default_center].active_tab];
    }
    if (cand_active_slot < 0 && b.float_item_count > 0u) cand_active_slot = (int32_t)b.float_items[0].front;

    /* Two-phase floating viewport staging BEFORE mutating `st` or existing viewports so any host
     * rejection, viewport limit, OOM, or re-entrant callback rolls back with zero state corruption. */
    {
        static const LnvNode none = {0u};
        LnvUiViewportStaged_ staged[LNV_DOCK_MAX_FLOATING];
        LnvViewportId retiring_vps[LNV_DOCK_MAX_FLOATING];
        LnvUiViewportDetached_ detached[LNV_DOCK_MAX_FLOATING];
        LnvDockFloat_ floats[LNV_DOCK_MAX_FLOATING];
        uint32_t staged_count = 0u, retiring_count = 0u, detached_count = 0u, create_count = 0u, fi;
        const uint64_t pre_stage_gen = st->state_gen, was = lnv_wds_active_uid_(st);
        LnvViewportId active_vp = LNV_VIEWPORT_MAIN;
        const uint32_t other_vp_count = (ui->viewport_count >= st->floating_count)
                                            ? (ui->viewport_count - st->floating_count)
                                            : 0u;

        memset(staged, 0, sizeof(staged));
        memset(floats, 0, sizeof(floats));
        if (b.float_item_count > 0u) {
            if (!lnv_wds_bool_prop_(ui, n, LNV_PROP_ALLOW_FLOATING, true)) {
                r = LNV_ERR_PRECONDITION;
                goto fail;
            }
            for (i = 0u; i < st->panels_cap; ++i) {
                if (st->panels[i].occupied && !st->panels[i].floatable && lnv_wds_builder_root_of_(&b, i) != cand_root) {
                    r = LNV_ERR_PRECONDITION;
                    goto fail;
                }
            }
            if (!ui->has_host || ui->host.create_floating_window == NULL) {
                r = LNV_ERR_UNSUPPORTED;
                goto fail;
            }
            if (ui->host.destroy_floating_window == NULL) {
                r = LNV_ERR_PRECONDITION;
                goto fail;
            }
            if (other_vp_count + b.float_item_count > LNV_UI_MAX_VIEWPORTS) {
                r = LNV_ERR_LIMIT_EXCEEDED;
                goto fail;
            }
            r = lnv_wds_ensure_floats_(ui, st);
            if (r != LNV_OK) goto fail;

            /* Reuse the window of the panel whose effective rect already matches (zero OS window
             * churn on roundtrip and allows reloading even when at the 32-viewport cap). */
            for (fi = 0u; fi < b.float_item_count; ++fi) {
                LnvDockLoadFloatItem_ *item = &b.float_items[fi];
                const LnvDockFloat_ *f = lnv_wds_panel_float_(st, (int32_t)item->front);
                if (f != NULL && lnv_ui_viewport_exists_(ui, f->viewport) && !lnv_wds_load_reuses_(&b, (uint32_t)(f - st->floats))) {
                    const LnvRect eff = lnv_wds_float_rect_now_(ui, st, f);
                    if (fabsf(eff.x - item->req_rect.x) < 0.5f && fabsf(eff.y - item->req_rect.y) < 0.5f &&
                        fabsf(eff.w - item->req_rect.w) < 0.5f && fabsf(eff.h - item->req_rect.h) < 0.5f) {
                        item->reuse = (int32_t)(f - st->floats);
                        item->frame = f->frame;
                        continue;
                    }
                }
                create_count++;
            }
        }

        /* Distinct live viewports owned by this DockSpace that will retire on commit. */
        for (i = 0u; st->floats != NULL && i < LNV_DOCK_MAX_FLOATING; ++i) {
            if (st->floats[i].frame.id != 0u && lnv_ui_viewport_exists_(ui, st->floats[i].viewport) && !lnv_wds_load_reuses_(&b, i)) {
                retiring_vps[retiring_count++] = st->floats[i].viewport;
            }
        }
        if (create_count > 0u && ui->viewport_count + ui->pending_vp_count + create_count > LNV_UI_MAX_VIEWPORTS + retiring_count) {
            r = LNV_ERR_LIMIT_EXCEEDED;
            goto fail;
        }

        for (fi = 0u; r == LNV_OK && fi < b.float_item_count; ++fi) {
            LnvDockLoadFloatItem_ *item = &b.float_items[fi];
            char title_snap[LNV_DOCK_MAX_TITLE_BYTES + 1u];
            const LnvNode content = st->panels[item->front].content;
            if (item->reuse >= 0) continue;
            lnv_wds_copy_title_(&st->panels[item->front], title_snap);
            r = lnv_wds_new_frame_(ui, dock, &item->frame);
            if (r == LNV_OK) {
                r = lnv_ui_viewport_stage_create_(ui, item->frame, false, retiring_count, title_snap, item->req_rect, &staged[staged_count]);
            }
            if (r == LNV_OK) item->staged_idx = staged_count++;
            /* Re-validate after re-entrant host create_floating_window callback. */
            if (r == LNV_OK && lnv_ui_get_node_(ui, content) == NULL) r = LNV_ERR_STALE_HANDLE;
            if (r == LNV_OK && (lnv_wds_resolve_(ui, dock, &st, &n) != LNV_OK || ui->ui_destroying || st->state_gen != pre_stage_gen ||
                                !lnv_wds_bool_prop_(ui, n, LNV_PROP_ALLOW_FLOATING, true))) {
                r = LNV_ERR_PRECONDITION;
            }
        }

        /* Whole-batch final pre-commit validation AFTER all host create callbacks and BEFORE
         * freeing/detaching any existing tree or viewports (KI-184 / KI-403): assigns exact viewports[]
         * commit slots for every staged candidate, and re-validates all candidate roots so commit is
         * infallible. */
        if (r == LNV_OK && b.float_item_count > 0u) {
            uint32_t given = 0u, ri;
            r = lnv_wds_load_check_(ui, st, &b);
            for (i = 0u; i < LNV_UI_MAX_VIEWPORTS && given < staged_count; ++i) {
                bool will_be_free = !ui->viewports[i].active;
                for (ri = 0u; !will_be_free && ri < retiring_count; ++ri) will_be_free = ui->viewports[i].id == retiring_vps[ri];
                if (will_be_free) staged[given++].commit_slot = i;
            }
            if (r == LNV_OK && given < staged_count) r = LNV_ERR_LIMIT_EXCEEDED;
            for (fi = 0u; r == LNV_OK && fi < b.float_item_count; ++fi) {
                const LnvDockLoadFloatItem_ *item = &b.float_items[fi];
                if (item->reuse >= 0 ? !lnv_ui_viewport_exists_(ui, st->floats[item->reuse].viewport)
                                     : !lnv_ui_viewport_stage_can_commit_(ui, &staged[item->staged_idx], false, retiring_vps, retiring_count)) {
                    r = LNV_ERR_PRECONDITION;
                }
            }
        }
        if (r != LNV_OK) {
            lnv_wds_load_back_(ui, &b, staged, staged_count);
            goto fail;
        }

        /* Infallible atomic commit into `st` and `ui->viewports[]`: zero allocations and zero
         * callbacks until both `st` and `ui->viewports[]` are completely consistent. */
        for (i = 0u; i < retiring_count; ++i) {
            if (lnv_ui_viewport_detach_no_callbacks_(ui, retiring_vps[i], &detached[detached_count])) detached_count++;
        }
        if (st->nodes != NULL) {
            for (i = 0u; i < st->nodes_cap; ++i) {
                if (st->nodes[i].panel_slots != NULL) {
                    lnv_free(ui->alloc, st->nodes[i].panel_slots,
                             (size_t)st->nodes[i].panel_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
                }
            }
            lnv_free(ui->alloc, st->nodes, (size_t)st->nodes_cap * sizeof(LnvDockTreeNode_),
                     LNV_ALIGNOF(LnvDockTreeNode_));
        }
        if (st->drag != NULL) st->drag->lost = true;
        st->nodes = b.nodes;
        st->nodes_cap = b.nodes_cap;
        st->node_count = b.node_count;
        st->root_node = cand_root;
        st->default_center_node = cand_default_center;
        st->active_panel_slot = cand_active_slot;
        b.nodes = NULL;
        b.nodes_cap = 0u;
        b.node_count = 0u;
        for (i = 0u; i < st->panels_cap; ++i) {
            st->panels[i].tab_group_idx = st->panels[i].occupied ? b.panel_group[i] : -1;
            if (st->panels[i].occupied) st->panels[i].pinned = b.panel_pinned[i];
        }
        for (fi = 0u; fi < b.float_item_count; ++fi) {
            const LnvDockLoadFloatItem_ *item = &b.float_items[fi];
            LnvDockFloat_ *f = &floats[fi];
            if (item->reuse >= 0) {
                *f = st->floats[item->reuse];
            } else {
                f->viewport = staged[item->staged_idx].id;
                f->title_uid = st->panels[item->front].panel_uid;
                lnv_ui_viewport_stage_commit_(ui, &staged[item->staged_idx]);
                lnv_wds_show_frame_(ui, item->frame);
            }
            f->frame = item->frame;
            f->root = item->root;
            f->rect = item->req_rect;
        }
        if (st->floats != NULL) memcpy(st->floats, floats, sizeof(floats));
        st->floating_count = b.float_item_count;
        st->hovered_splitter_node = -1;
        st->dragging_splitter_node = -1;
        st->drag_ratio_changed = false;
        lnv_wds_builder_destroy_(&b);
        lnv_json_doc_destroy(doc);
        if (lnv_wds_panel_float_(st, st->active_panel_slot) != NULL) active_vp = lnv_wds_panel_float_(st, st->active_panel_slot)->viewport;
        lnv_wds_settle_(ui, dock, st, was, NULL, none, active_vp != LNV_VIEWPORT_MAIN, detached, detached_count);
    }
    return LNV_OK;

fail:
    lnv_wds_builder_destroy_(&b);
    lnv_json_doc_destroy(doc);
    return r;
}

LnvResult lnv_dock_space_load_layout(LnvUi *ui, LnvNode dock, const char *json, size_t len)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_call_(ui, lnv_wds_load_layout_(ui, dock, json, len)) : r;
}

/* Secondary viewport close hook: when an OS floating window receives WINDOW_CLOSE_REQUESTED, its panels go back into the default center
 * group of the DockSpace (RFC-0023 §2.7). */
static void lnv_wds_take_back_(LnvUi *ui, LnvViewportId viewport)
{
    static const LnvNode none = {0u};
    uint32_t slots[LNV_DOCK_MAX_PANELS];
    uint32_t count = 0u, done, k;
    LnvDockPlace_ to = {-1, -1, LNV_DOCK_DROP_CENTER, 0.5f};
    LnvDockCtx_ cx;
    LnvUiDockSpaceState_ *st;
    LnvDockFloat_ *f = NULL;
    uint64_t was;
    int32_t front;
    const LnvUiNode_ *rn = lnv_ui_get_node_(ui, lnv_ui_viewport_root_(ui, viewport));
    if (rn == NULL || rn->widget_id != LNV_WIDGET_DOCK_SPACE || !lnv_wds_ctx_(ui, rn->self_handle, &cx)) return;
    st = cx.st;
    for (k = 0u; st->floats != NULL && k < LNV_DOCK_MAX_FLOATING; ++k) {
        if (st->floats[k].frame.id == rn->self_handle.id) f = &st->floats[k];
    }
    if (f == NULL) return;
    was = lnv_wds_active_uid_(st);
    front = lnv_wds_front_(st, f);
    lnv_wds_collect_panels_rec_(st, f->root, 0u, slots, &count, LNV_DOCK_MAX_PANELS);
    for (done = 0u; done < count; ++done) {
        to.group = st->root_node >= 0 ? st->default_center_node : -1;
        if (lnv_wds_relink_(ui, cx.dock, st, slots[done], &to) != LNV_OK) break;   /* no memory: the window stays, with the others */
    }
    if (done == 0u) return;
    if (front >= 0) {
        LnvDockTreeNode_ *g = &st->nodes[st->panels[front].tab_group_idx];
        for (k = 0u; k < g->panel_count; ++k) {
            if (g->panel_slots[k] == (uint32_t)front) g->active_tab = k;
        }
        st->active_panel_slot = front;
    }
    lnv_wds_settle_(ui, cx.dock, st, was, NULL, none, true, NULL, 0u);
}

static void lnv_wds_close_window_(LnvUi *ui, LnvViewportId viewport)
{
    if (lnv_ui_begin_call_(ui) != LNV_OK) return;
    lnv_wds_take_back_(ui, viewport);
    (void)lnv_ui_end_call_(ui, LNV_OK);
}

/* ==== Internal Test / Fuzz Invariant Verifier ================================================ */

static bool lnv_wds_verify_tree_rec_(const LnvUiDockSpaceState_ *st, int32_t idx, int32_t expected_parent,
                                     uint32_t depth, uint32_t *io_visited_nodes, uint8_t *panel_seen)
{
    const LnvDockTreeNode_ *tn;
    uint32_t i;
    if (depth > LNV_DOCK_MAX_DEPTH + 1u) return false;
    if (idx < 0 || (uint32_t)idx >= st->nodes_cap) return false;
    tn = &st->nodes[idx];
    if (tn->parent != expected_parent) return false;
    (*io_visited_nodes)++;
    if (*io_visited_nodes > st->node_count) return false;

    if (tn->kind == LNV_DOCK_NODE_SPLIT_) {
        if (!isfinite(tn->split_ratio) || tn->split_ratio < LNV_WDS_MIN_RATIO - 1e-6f ||
            tn->split_ratio > LNV_WDS_MAX_RATIO + 1e-6f) {
            return false;
        }
        if (tn->child_a < 0 || tn->child_b < 0 || tn->child_a == tn->child_b) return false;
        if (!lnv_wds_verify_tree_rec_(st, tn->child_a, idx, depth + 1u, io_visited_nodes, panel_seen)) return false;
        if (!lnv_wds_verify_tree_rec_(st, tn->child_b, idx, depth + 1u, io_visited_nodes, panel_seen)) return false;
        return true;
    }

    if (tn->kind == LNV_DOCK_NODE_TABS_) {
        if (tn->panel_count == 0u || tn->panel_slots == NULL || tn->active_tab >= tn->panel_count) return false;
        for (i = 0u; i < tn->panel_count; ++i) {
            uint32_t slot = tn->panel_slots[i];
            if (slot >= st->panels_cap || !st->panels[slot].occupied) return false;
            if (st->panels[slot].tab_group_idx != idx) return false;
            if (panel_seen[slot] != 0u) return false;
            panel_seen[slot] = 1u;
        }
        return true;
    }

    return false;
}

LnvResult lnv_dock_space_verify_for_test_(const LnvUi *ui, LnvNode dock)
{
    LnvUiDockSpaceState_ *st = NULL;
    uint8_t panel_seen[LNV_DOCK_MAX_PANELS];
    uint32_t visited = 0u, live_nodes = 0u, live_panels = 0u, windows = 0u, i;
    LnvResult r;

    r = lnv_wds_resolve_(ui, dock, &st, NULL);
    if (r != LNV_OK || st == NULL) return (r != LNV_OK) ? r : LNV_ERR_STALE_HANDLE;

    memset(panel_seen, 0, sizeof(panel_seen));
    if (st->panels_cap > LNV_DOCK_MAX_PANELS || st->node_count > LNV_DOCK_MAX_NODES) return LNV_ERR_INVALID_DATA;
    if (st->floating_count > LNV_DOCK_MAX_FLOATING) return LNV_ERR_INVALID_DATA;

    for (i = 0u; i < st->nodes_cap; ++i) {
        if (st->nodes[i].kind != LNV_DOCK_NODE_FREE_) live_nodes++;
    }
    if (live_nodes != st->node_count) return LNV_ERR_INVALID_DATA;

    if (st->panel_count == 0u) {
        if (st->root_node != -1 || st->node_count != 0u || st->active_panel_slot != -1 || st->floating_count != 0u) {
            return LNV_ERR_INVALID_DATA;
        }
        return LNV_OK;
    }

    if (st->active_panel_slot < 0 || (uint32_t)st->active_panel_slot >= st->panels_cap ||
        !st->panels[st->active_panel_slot].occupied) {
        return LNV_ERR_INVALID_DATA;
    }

    for (i = 0u; st->floats != NULL && i < LNV_DOCK_MAX_FLOATING; ++i) {
        const LnvDockFloat_ *f = &st->floats[i];
        const LnvUiNode_ *fn = lnv_ui_get_node_(ui, f->frame);
        if (f->frame.id == 0u) continue;
        windows++;
        if (fn == NULL || fn->parent.id != dock.id || fn->widget_state == NULL || ((const LnvUiDockSpaceState_ *)fn->widget_state)->owner.id != dock.id) {
            return LNV_ERR_INVALID_DATA;
        }
        if (f->viewport == LNV_VIEWPORT_MAIN || lnv_ui_viewport_root_(ui, f->viewport).id != f->frame.id) return LNV_ERR_INVALID_DATA;
        if ((fn->flags & (LNV_UI_NODE_FLAG_VIEWPORT_ROOT | LNV_UI_NODE_FLAG_PART | LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT)) !=
            (LNV_UI_NODE_FLAG_VIEWPORT_ROOT | LNV_UI_NODE_FLAG_PART)) {
            return LNV_ERR_INVALID_DATA;
        }
        if (!lnv_wds_verify_tree_rec_(st, f->root, -1, 1u, &visited, panel_seen)) return LNV_ERR_INVALID_DATA;
    }
    if (windows != st->floating_count) return LNV_ERR_INVALID_DATA;
    if (st->root_node >= 0) {
        if (st->default_center_node < 0 || (uint32_t)st->default_center_node >= st->nodes_cap ||
            st->nodes[st->default_center_node].kind != LNV_DOCK_NODE_TABS_ ||
            lnv_wds_root_of_(st, st->default_center_node) != st->root_node) {
            return LNV_ERR_INVALID_DATA;
        }
        if (!lnv_wds_verify_tree_rec_(st, st->root_node, -1, 1u, &visited, panel_seen)) return LNV_ERR_INVALID_DATA;
    } else if (st->default_center_node >= 0) {
        return LNV_ERR_INVALID_DATA;
    }
    if (visited != st->node_count) return LNV_ERR_INVALID_DATA;

    for (i = 0u; i < st->panels_cap; ++i) {
        const LnvUiNode_ *cn;
        if (!st->panels[i].occupied) continue;
        cn = lnv_ui_get_node_(ui, st->panels[i].content);
        live_panels++;
        if (panel_seen[i] != 1u || cn == NULL || cn->parent.id != lnv_wds_window_(st, dock, (int32_t)i).id) return LNV_ERR_INVALID_DATA;
        if ((cn->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) != 0u) return LNV_ERR_INVALID_DATA;
        if (lnv_wds_is_shown_(st, i) != ((cn->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) == 0u)) return LNV_ERR_INVALID_DATA;
    }
    if (live_panels != st->panel_count) return LNV_ERR_INVALID_DATA;
    return LNV_OK;
}

/* ==== Shared MRU Ctrl+Tab Switcher Adapter (ui_tab_switch.c) ================================= */

static void lnv_wds_on_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop_id)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvUiDockSpaceState_ *st = (LnvUiDockSpaceState_ *)self->state;
    if (n == NULL || st == NULL || prop_id != LNV_PROP_TAB_SWITCH_MODE) return;
    {
        bool to_mru = lnv_wds_enum_prop_(ui, n, LNV_PROP_TAB_SWITCH_MODE, LNV_PROP_TAB_SWITCH_MODE_MRU) ==
                      LNV_PROP_TAB_SWITCH_MODE_MRU;
        uint64_t act = 0u;
        int32_t slot = lnv_wds_target_panel_slot_(ui, st);
        if (slot >= 0) act = st->panels[slot].panel_uid;
        lnv_uitsw_mru_reset_mode_(ui, self->node, &st->mru, to_mru, act);
    }
}

static int32_t lnv_wds_find_uid_(const LnvUiDockSpaceState_ *st, uint64_t uid)
{
    uint32_t i;
    if (st == NULL || uid == 0u) return -1;
    for (i = 0u; i < st->panels_cap; ++i) {
        if (st->panels[i].occupied && st->panels[i].panel_uid == uid) return (int32_t)i;
    }
    return -1;
}

static LnvResult lnv_wds_sw_collect_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec *out_keys, uint64_t *out_active_key)
{
    const LnvUiDockSpaceState_ *st = (const LnvUiDockSpaceState_ *)n->widget_state;
    uint32_t ordered[LNV_DOCK_MAX_PANELS];
    uint32_t cnt = 0u, i;
    int32_t target_slot;
    *out_active_key = 0u;
    if (st == NULL) return LNV_OK;
    target_slot = lnv_wds_target_panel_slot_(ui, st);
    lnv_wds_collect_all_panels_(st, ordered, &cnt, LNV_DOCK_MAX_PANELS);
    for (i = 0u; i < cnt; ++i) {
        uint64_t k = st->panels[ordered[i]].panel_uid;
        LnvResult r = lnv_vec_push(out_keys, &k);
        if (r != LNV_OK) return r;
        if ((int32_t)ordered[i] == target_slot) *out_active_key = k;
    }
    return LNV_OK;
}

static bool lnv_wds_sw_describe_(const LnvUi *ui, const LnvUiNode_ *n, uint64_t key, LnvUiTabSwitchItem_ *out)
{
    const LnvUiDockSpaceState_ *st = (const LnvUiDockSpaceState_ *)n->widget_state;
    int32_t slot = lnv_wds_find_uid_(st, key);
    const LnvDockPanel_ *p;
    (void)ui;
    if (slot < 0) return false;
    p = &st->panels[slot];
    out->key = key;
    out->title = (p->title_len > 0u) ? p->title_utf8 : p->panel_id;
    out->title_len = (p->title_len > 0u) ? p->title_len : p->panel_id_len;
    out->icon_name = (p->icon_len > 0u) ? p->icon_name : NULL;
    out->pinned = p->pinned;
    out->dirty = p->dirty;
    return true;
}

static void lnv_wds_sw_activate_(LnvUi *ui, LnvNode widget, uint64_t key)
{
    LnvUiDockSpaceState_ *st = NULL;
    int32_t slot;
    char id_copy[LNV_DOCK_MAX_PANEL_ID_BYTES + 1u];
    if (lnv_wds_resolve_(ui, widget, &st, NULL) != LNV_OK || st == NULL) return;
    slot = lnv_wds_find_uid_(st, key);
    if (slot < 0) return;
    memcpy(id_copy, st->panels[slot].panel_id, st->panels[slot].panel_id_len + 1u);
    (void)lnv_dock_space_activate_panel(ui, widget, id_copy);
}

static LnvVec *lnv_wds_sw_mru_vec_(const LnvUi *ui, LnvUiNode_ *n, bool *out_is_mru)
{
    LnvUiDockSpaceState_ *st = (LnvUiDockSpaceState_ *)n->widget_state;
    if (out_is_mru != NULL) {
        *out_is_mru = lnv_wds_enum_prop_(ui, n, LNV_PROP_TAB_SWITCH_MODE, LNV_PROP_TAB_SWITCH_MODE_MRU) ==
                      LNV_PROP_TAB_SWITCH_MODE_MRU;
    }
    return st != NULL ? &st->mru : NULL;
}

static const LnvUiTabSwitchOps_ *lnv_wds_switch_ops_(void)
{
    static const LnvUiTabSwitchOps_ ops = {
        lnv_wds_sw_collect_,
        lnv_wds_sw_describe_,
        lnv_wds_sw_activate_,
        lnv_wds_sw_mru_vec_
    };
    return &ops;
}

/* ==== Registration =========================================================================== */

static const LnvUiCallbacksSem_ lnv_cb_dock_space_ = {
    (uint32_t)sizeof(LnvUiCallbacksSem_),
    lnv_wds_init_,
    lnv_wds_fini_,
    lnv_wds_measure_,
    lnv_wds_arrange_,
    lnv_wds_draw_,
    lnv_wds_on_event_,
    lnv_wds_semantics_,
    lnv_wds_on_prop_changed_,
    NULL,
    lnv_wds_sem_virtual_children_,
    lnv_wds_sem_info_,
    lnv_wds_sem_action_,
    lnv_wds_sem_focused_sub_id_,
    lnv_wds_sem_hit_test_sub_id_
};

static void lnv_wds_touch_part_rec_(const LnvUiDockSpaceState_ *st, int32_t idx, uint32_t depth, LnvVec2 at, bool *io_found,
                                    LnvUiTouchPart_ *out)
{
    const LnvDockTreeNode_ *tn;
    if (idx < 0 || (uint32_t)idx >= st->nodes_cap || depth > LNV_DOCK_MAX_DEPTH + 2u) return;
    tn = &st->nodes[idx];
    if (tn->kind == LNV_DOCK_NODE_SPLIT_) {
        lnv_uitouch_nearer_(tn->splitter_rect, tn->vertical ? LNV_UITOUCH_Y_ : LNV_UITOUCH_X_, at, io_found, out);
        lnv_wds_touch_part_rec_(st, tn->child_a, depth + 1u, at, io_found, out);
        lnv_wds_touch_part_rec_(st, tn->child_b, depth + 1u, at, io_found, out);
    } else if (tn->kind == LNV_DOCK_NODE_TABS_) {
        lnv_uitouch_nearer_(tn->tab_bar_rect, 0u, at, io_found, out);
    }
}

/* The splitters and the tabs; the panels are not controls. */
static bool lnv_wds_touch_part_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 at, LnvUiTouchPart_ *out)
{
    LnvDockCtx_ cx;
    bool found = false;
    if (!lnv_wds_ctx_(ui, n->self_handle, &cx)) return false;
    lnv_wds_touch_part_rec_(cx.st, cx.root, 0u, at, &found, out);
    return found;
}

static LnvSystemCursor lnv_wds_cursor_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiDockSpaceState_ *st;
    LnvDockCtx_ cx;
    int32_t at;
    if (!lnv_wds_ctx_(ui, n->self_handle, &cx)) return LNV_CURSOR_DEFAULT;
    st = cx.st;
    at = st->dragging_splitter_node >= 0 ? st->dragging_splitter_node : st->hovered_splitter_node;
    if (at < 0 || (uint32_t)at >= st->nodes_cap || st->nodes[at].kind != LNV_DOCK_NODE_SPLIT_) return LNV_CURSOR_DEFAULT;
    return st->nodes[at].vertical ? LNV_CURSOR_RESIZE_NS : LNV_CURSOR_RESIZE_EW;
}

static const LnvUiClassHooks_ lnv_hooks_dock_space_ = {false, NULL, NULL, lnv_wds_cursor_, NULL, NULL, NULL, NULL, NULL,
                                                       NULL, NULL, NULL, NULL, NULL, NULL, NULL};

LnvResult lnv_ui_register_widget_dock_space(LnvUi *ui)
{
    LnvResult r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_dock_space_, &lnv_cb_dock_space_,
                                                    sizeof(LnvUiDockSpaceState_), LNV_ALIGNOF(LnvUiDockSpaceState_));
    if (r == LNV_OK) lnv_uireg_set_hooks_(ui, LNV_WIDGET_DOCK_SPACE, &lnv_hooks_dock_space_);
    if (r == LNV_OK) lnv_uireg_set_touch_part_(ui, LNV_WIDGET_DOCK_SPACE, lnv_wds_touch_part_);
    return r;
}

uint64_t lnv_wds_state_gen_for_test_(const LnvUi *ui, LnvNode dock)
{
    LnvUiDockSpaceState_ *st = NULL;
    if (lnv_wds_resolve_(ui, dock, &st, NULL) != LNV_OK || st == NULL) return 0u;
    return st->state_gen;
}

int32_t lnv_wds_dragging_splitter_for_test_(const LnvUi *ui, LnvNode dock)
{
    LnvUiDockSpaceState_ *st = NULL;
    if (lnv_wds_resolve_(ui, dock, &st, NULL) != LNV_OK || st == NULL) return -1;
    return st->dragging_splitter_node;
}

/* ==== Dragging a tab with the mouse or a finger (RFC-0023 §2.7) ============================== */

#define LNV_WDD_EDGE_      16.0f       /* so near to the edge of the window it goes beside everything */
#define LNV_WDD_MARK_      32.0f
#define LNV_WDD_MARK_GAP_  4.0f
#define LNV_WDD_MARK_IN_   8.0f        /* a mark of the whole window is so far from its edge */
#define LNV_WDD_ROW_SLACK_ 8.0f        /* a tab that changes its place holds on to the bar */

static void lnv_wdd_free_(LnvUi *ui, LnvUiDockSpaceState_ *st)
{
    if (st->drag != NULL) lnv_free(ui->alloc, st->drag, sizeof(*st->drag), LNV_ALIGNOF(LnvDockDrag_));
    st->drag = NULL;
}

/* ---- the layout as it would be */

typedef struct LnvDockAfter_ {
    const LnvUiDockSpaceState_ *st;
    uint32_t slot;
    int32_t gone;               /* the group that the panel leaves with nothing in it, or -1 */
    int32_t at;                 /* as for lnv_wds_link_panel_ */
    LnvDockDropZone zone;
    float ratio, bar_h, splitter_t;
} LnvDockAfter_;

static bool lnv_wdd_is_vertical_(LnvDockDropZone zone) { return zone == LNV_DOCK_DROP_TOP || zone == LNV_DOCK_DROP_BOTTOM; }
static bool lnv_wdd_is_first_(LnvDockDropZone zone) { return zone == LNV_DOCK_DROP_LEFT || zone == LNV_DOCK_DROP_TOP; }

static LnvVec2 lnv_wdd_beside_(LnvVec2 a, LnvVec2 b, bool vertical, float splitter_t)
{
    return vertical ? lnv_vec2(fmaxf(a.x, b.x), a.y + splitter_t + b.y) : lnv_vec2(a.x + splitter_t + b.x, fmaxf(a.y, b.y));
}

static LnvVec2 lnv_wdd_min_panel_(const LnvDockAfter_ *a)
{
    return lnv_vec2(a->st->panels[a->slot].min_width_dip, a->st->panels[a->slot].min_height_dip + a->bar_h);
}

/* `rest`: what is at `a->at`, without the panel that will be beside it. */
static LnvVec2 lnv_wdd_min_(const LnvDockAfter_ *a, int32_t idx, uint32_t depth, bool rest)
{
    const LnvDockTreeNode_ *tn = &a->st->nodes[idx];
    LnvVec2 m = lnv_vec2(0.0f, 0.0f);
    uint32_t i;
    if (depth > LNV_DOCK_MAX_DEPTH + 2u) return m;
    if (idx == a->at && !rest && a->zone != LNV_DOCK_DROP_CENTER) {
        return lnv_wdd_beside_(lnv_wdd_min_panel_(a), lnv_wdd_min_(a, idx, depth, true), lnv_wdd_is_vertical_(a->zone), a->splitter_t);
    }
    if (tn->kind == LNV_DOCK_NODE_SPLIT_) {
        if (tn->child_a == a->gone) return lnv_wdd_min_(a, tn->child_b, depth + 1u, false);
        if (tn->child_b == a->gone) return lnv_wdd_min_(a, tn->child_a, depth + 1u, false);
        return lnv_wdd_beside_(lnv_wdd_min_(a, tn->child_a, depth + 1u, false), lnv_wdd_min_(a, tn->child_b, depth + 1u, false), tn->vertical,
                               a->splitter_t);
    }
    if (idx == a->at && !rest) m = lnv_wdd_min_panel_(a);
    m.y = fmaxf(m.y, a->bar_h);
    for (i = 0u; i < tn->panel_count; ++i) {
        const LnvDockPanel_ *p = &a->st->panels[tn->panel_slots[i]];
        if (tn->panel_slots[i] == a->slot) continue;
        m = lnv_vec2(fmaxf(m.x, p->min_width_dip), fmaxf(m.y, p->min_height_dip + a->bar_h));
    }
    return m;
}

/* Where the group of the panel will be if `area` is what `idx` has. false: not in there. */
static bool lnv_wdd_rect_(const LnvDockAfter_ *a, int32_t idx, uint32_t depth, LnvRect area, LnvRect *out)
{
    const LnvDockTreeNode_ *tn = &a->st->nodes[idx];
    LnvRect ra, rb, between;
    if (depth > LNV_DOCK_MAX_DEPTH + 2u) return false;
    if (idx == a->at) {
        *out = area;
        if (a->zone != LNV_DOCK_DROP_CENTER) {
            const bool first = lnv_wdd_is_first_(a->zone);
            const LnvVec2 mine = lnv_wdd_min_panel_(a), rest = lnv_wdd_min_(a, idx, depth, true);
            lnv_wds_split_rects_(lnv_wdd_is_vertical_(a->zone), first ? a->ratio : 1.0f - a->ratio, first ? mine : rest, first ? rest : mine, area,
                                 a->splitter_t, &ra, &between, &rb);
            *out = first ? ra : rb;
        }
        return true;
    }
    if (tn->kind != LNV_DOCK_NODE_SPLIT_) return false;
    if (tn->child_a == a->gone) return lnv_wdd_rect_(a, tn->child_b, depth + 1u, area, out);
    if (tn->child_b == a->gone) return lnv_wdd_rect_(a, tn->child_a, depth + 1u, area, out);
    lnv_wds_split_rects_(tn->vertical, tn->split_ratio, lnv_wdd_min_(a, tn->child_a, depth + 1u, false),
                         lnv_wdd_min_(a, tn->child_b, depth + 1u, false), area, a->splitter_t, &ra, &between, &rb);
    return lnv_wdd_rect_(a, tn->child_a, depth + 1u, ra, out) || lnv_wdd_rect_(a, tn->child_b, depth + 1u, rb, out);
}

/* There it would be where it is, and only have more or less of the window. */
static bool lnv_wdd_stays_(const LnvUiDockSpaceState_ *st, uint32_t slot, const LnvDockPlace_ *to)
{
    const int32_t src = st->panels[slot].tab_group_idx;
    const LnvDockFloat_ *f = lnv_wds_panel_float_(st, (int32_t)slot);
    const LnvDockTreeNode_ *par;
    if ((f != NULL ? (int32_t)(f - st->floats) : -1) != to->window) return false;
    if (to->group == src && to->zone == LNV_DOCK_DROP_CENTER) return true;
    if (st->nodes[src].panel_count > 1u) return false;
    if (to->group == src || st->nodes[src].parent < 0) return true;       /* beside itself, or alone in the window */
    par = &st->nodes[st->nodes[src].parent];
    if (to->group >= 0 ? to->group != (par->child_a == src ? par->child_b : par->child_a) : par->parent >= 0) return false;
    return to->zone != LNV_DOCK_DROP_CENTER && lnv_wdd_is_vertical_(to->zone) == par->vertical &&
           lnv_wdd_is_first_(to->zone) == (par->child_a == src);
}

/* ---- where the pointer is */

static bool lnv_wdd_desk_(const LnvUi *ui, LnvViewportId viewport, LnvVec2 *out_at, LnvVec2 *out_size, float *out_units)
{
    const LnvUiViewport_ *v = viewport != LNV_VIEWPORT_MAIN ? lnv_ui_viewport_find_const_(ui, viewport) : NULL;
    *out_at = v != NULL ? lnv_vec2(v->last_pos_x, v->last_pos_y) : ui->main_pos;
    *out_size = v != NULL ? lnv_vec2(v->metrics.width, v->metrics.height) : lnv_vec2(ui->frame.width, ui->frame.height);
    *out_units = v != NULL ? v->units : ui->main_units;
    return *out_units > 0.0f && (v != NULL || viewport == LNV_VIEWPORT_MAIN);
}

static bool lnv_wdd_is_in_(LnvVec2 pt, LnvVec2 size) { return pt.x >= 0.0f && pt.y >= 0.0f && pt.x < size.x && pt.y < size.y; }

static LnvViewportId lnv_wdd_viewport_(const LnvUiDockSpaceState_ *st, int32_t window)
{
    return window >= 0 ? st->floats[window].viewport : LNV_VIEWPORT_MAIN;
}

/* The pointer is over the window `window`, as far as that is known. */
static bool lnv_wdd_try_window_(const LnvUi *ui, const LnvUiDockSpaceState_ *st, int32_t window, LnvViewportId not_this, LnvDockDrag_ *d)
{
    const LnvViewportId viewport = lnv_wdd_viewport_(st, window);
    LnvVec2 at, size, pt;
    float units;
    if ((window >= 0 && st->floats[window].frame.id == 0u) || viewport == not_this || !lnv_wdd_desk_(ui, viewport, &at, &size, &units)) return false;
    pt = lnv_vec2((d->desk.x - at.x) / units, (d->desk.y - at.y) / units);
    if (!lnv_wdd_is_in_(pt, size)) return false;
    d->window = window;
    d->pt = pt;
    return true;
}

/* Which window the user sees at the pointer: d->window, d->pt. Windows that float lie over that of the dock, and the one that was used
 * last over the others. */
static void lnv_wdd_find_window_(const LnvUi *ui, const LnvUiDockSpaceState_ *st, const LnvUiGuideAt_ *at, LnvDockDrag_ *d)
{
    LnvVec2 from, size;
    bool known, ours;
    const bool placed = lnv_wdd_desk_(ui, at->viewport, &from, &size, &d->units);
    const bool covered = lnv_uiguide_is_covered_(ui, at, &known, &ours);
    const LnvViewportId not_this = covered ? at->viewport : UINT64_MAX;
    uint32_t i;
    d->desk = lnv_vec2(from.x + at->at.x * d->units, from.y + at->at.y * d->units);
    d->window = LNV_WDD_NO_WINDOW_;
    d->pt = at->at;
    if (covered && !ours) return;       /* another program */
    if (lnv_wdd_is_in_(at->at, size) && (known ? !covered : !placed)) {
        d->window = -1;
        for (i = 0u; st->floats != NULL && i < LNV_DOCK_MAX_FLOATING; ++i) {
            if (st->floats[i].frame.id != 0u && st->floats[i].viewport == at->viewport) d->window = (int32_t)i;
        }
        return;
    }
    if (!placed) return;
    for (i = 0u; i < st->mru.count; ++i) {
        const LnvDockFloat_ *f = lnv_wds_panel_float_(st, lnv_wds_find_uid_(st, *LNV_VEC_AT(&st->mru, uint64_t, i)));
        if (f != NULL && lnv_wdd_try_window_(ui, st, (int32_t)(f - st->floats), not_this, d)) return;
    }
    for (i = 0u; st->floats != NULL && i < LNV_DOCK_MAX_FLOATING; ++i) {
        if (lnv_wdd_try_window_(ui, st, (int32_t)i, not_this, d)) return;
    }
    (void)lnv_wdd_try_window_(ui, st, -1, not_this, d);
}

/* The five marks in the middle of a group. false: it is too small for them. */
static bool lnv_wdd_mark_(LnvRect area, LnvDockDropZone zone, LnvRect *out)
{
    const float step = LNV_WDD_MARK_ + LNV_WDD_MARK_GAP_, all = LNV_WDD_MARK_ * 3.0f + LNV_WDD_MARK_GAP_ * 4.0f;
    *out = lnv_rect(floorf(area.x + (area.w - LNV_WDD_MARK_) * 0.5f), floorf(area.y + (area.h - LNV_WDD_MARK_) * 0.5f), LNV_WDD_MARK_, LNV_WDD_MARK_);
    if (zone == LNV_DOCK_DROP_LEFT) out->x -= step;
    else if (zone == LNV_DOCK_DROP_RIGHT) out->x += step;
    else if (zone == LNV_DOCK_DROP_TOP) out->y -= step;
    else if (zone == LNV_DOCK_DROP_BOTTOM) out->y += step;
    return area.w >= all && area.h >= all;
}

/* The mark at one edge of the window, which has something else than one group. false: those of the group `marks` are there. */
static bool lnv_wdd_edge_mark_(const LnvUiDockSpaceState_ *st, int32_t root, int32_t marks, LnvDockDropZone zone, float bar_h, LnvRect *out)
{
    const LnvRect all = st->nodes[root].bounds_rect;
    LnvRect m;
    uint32_t i;
    *out = lnv_rect(floorf(all.x + (all.w - LNV_WDD_MARK_) * 0.5f), floorf(all.y + (all.h - LNV_WDD_MARK_) * 0.5f), LNV_WDD_MARK_, LNV_WDD_MARK_);
    if (zone == LNV_DOCK_DROP_LEFT) out->x = all.x + LNV_WDD_MARK_IN_;
    else if (zone == LNV_DOCK_DROP_RIGHT) out->x = all.x + all.w - LNV_WDD_MARK_ - LNV_WDD_MARK_IN_;
    else if (zone == LNV_DOCK_DROP_TOP) out->y = all.y + bar_h + LNV_WDD_MARK_IN_;
    else out->y = all.y + all.h - LNV_WDD_MARK_ - LNV_WDD_MARK_IN_;
    for (i = LNV_DOCK_DROP_CENTER; marks >= 0 && i <= LNV_DOCK_DROP_BOTTOM; ++i) {
        const float step = LNV_WDD_MARK_ + LNV_WDD_MARK_GAP_;
        if (!lnv_wdd_mark_(st->nodes[marks].content_rect, (LnvDockDropZone)i, &m)) break;
        if (fabsf(out->x - m.x) < step && fabsf(out->y - m.y) < step) return false;
    }
    return true;
}

static const LnvDockDropZone g_lnv_wdd_sides_[4] = { LNV_DOCK_DROP_LEFT, LNV_DOCK_DROP_RIGHT, LNV_DOCK_DROP_TOP, LNV_DOCK_DROP_BOTTOM };

/* The side of `r` that `pt` is near to, by less than `part` of it; CENTER: none. */
static LnvDockDropZone lnv_wdd_side_(LnvRect r, LnvVec2 pt, LnvVec2 part)
{
    const float off[4] = { (pt.x - r.x) / part.x, (r.x + r.w - pt.x) / part.x, (pt.y - r.y) / part.y, (r.y + r.h - pt.y) / part.y };
    float best = 1.0f;
    LnvDockDropZone zone = LNV_DOCK_DROP_CENTER;
    uint32_t i;
    for (i = 0u; i < 4u; ++i) {
        if (!(off[i] < best)) continue;
        best = off[i];
        zone = g_lnv_wdd_sides_[i];
    }
    return zone;
}

/* The group at `pt`, or the nearest one. */
static int32_t lnv_wdd_group_at_(const LnvUiDockSpaceState_ *st, int32_t idx, LnvVec2 pt)
{
    uint32_t guard = 0u;
    while (st->nodes[idx].kind == LNV_DOCK_NODE_SPLIT_ && guard++ < LNV_DOCK_MAX_NODES) {
        const LnvDockTreeNode_ *tn = &st->nodes[idx];
        const LnvRect s = tn->splitter_rect;
        idx = (tn->vertical ? pt.y < s.y + s.h * 0.5f : pt.x < s.x + s.w * 0.5f) ? tn->child_a : tn->child_b;
    }
    return idx;
}

static float lnv_wdd_tab_width_(const void *user, uint32_t i)
{
    LNV_UNUSED(i);
    return *(const float *)user;         /* in one group they are all as wide */
}

/* The tabs of the group that the panel comes from. */
static void lnv_wdd_row_(const LnvUiDockSpaceState_ *st, const LnvDockDrag_ *d, uint32_t slot, bool mirrored, LnvUiTabRow_ *out)
{
    const LnvDockTreeNode_ *g = &st->nodes[d->group];
    uint32_t i, pinned = 0u;
    out->up = 0u;
    for (i = 0u; i < g->panel_count; ++i) {
        pinned += st->panels[g->panel_slots[i]].pinned;
        if (g->panel_slots[i] == slot) out->up = lnv_wds_tab_to_vis_(st, g, i);
    }
    out->mirrored = mirrored;
    out->first = mirrored ? g->tab_bar_rect.x + g->tab_bar_rect.w : g->tab_bar_rect.x;
    out->from = g->tab_bar_rect.x;
    out->size = g->tab_bar_rect.w;
    out->count = g->panel_count;
    out->lo = st->panels[slot].pinned ? 0u : pinned;
    out->hi = st->panels[slot].pinned ? pinned : g->panel_count;
    out->extent = lnv_wdd_tab_width_;
    out->user = &st->panels[slot].tab_rect.w;
}

/* What is at the pointer: everything in `d` from `drop` on. */
static void lnv_wdd_find_(const LnvUi *ui, LnvNode dock, const LnvUiNode_ *n, const LnvUiDockSpaceState_ *st, uint32_t slot,
                          const LnvUiGuideAt_ *at, LnvDockDrag_ *d)
{
    const LnvDockFloat_ *from = lnv_wds_panel_float_(st, (int32_t)slot);
    const LnvUiNode_ *w = lnv_ui_get_node_(ui, from != NULL ? from->frame : dock);
    const float slack = d->drop == LNV_WDD_ROW_ ? LNV_WDD_ROW_SLACK_ : 0.0f;
    LnvRect bar = st->nodes[d->group].tab_bar_rect, all;
    LnvDockAfter_ after;
    LnvDockDropZone side;
    LnvVec2 pt;
    int32_t root, g;
    uint32_t i, freed;
    bool edge = false, hit = false;

    lnv_wdd_find_window_(ui, st, at, d);
    d->drop = LNV_WDD_REFUSED_;
    d->over.id = 0u;
    d->marks = -1;
    d->rect = lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);

    /* Along its own bar. */
    bar = lnv_rect(bar.x - slack, bar.y - slack, bar.w + 2.0f * slack, bar.h + 2.0f * slack);
    pt = lnv_uiev_vp_to_local_(ui, w, at->at);
    if (lnv_wds_pt_in_(pt, bar) && (slack > 0.0f || (d->window != LNV_WDD_NO_WINDOW_ && lnv_wdd_viewport_(st, d->window) == at->viewport))) {
        LnvUiTabRow_ row;
        float gap;
        lnv_wdd_row_(st, d, slot, w->layout_cache.direction == 2u, &row);
        d->row_at = pt.x - d->hotspot.x;
        d->row_up = row.up;
        d->row_to = lnv_uitabs_place_(&row, &d->row_at, &gap);
        d->drop = LNV_WDD_ROW_;
        return;
    }

    if (d->window == LNV_WDD_NO_WINDOW_) {
        if (from != NULL && st->nodes[from->root].kind == LNV_DOCK_NODE_TABS_ && st->nodes[from->root].panel_count == 1u) {
            d->drop = LNV_WDD_STAYS_;       /* it has a window for itself, and that has a title bar */
        } else if (lnv_wds_may_float_(ui, dock, st->panels[slot].floatable) && ui->has_host && ui->host.create_floating_window != NULL &&
                   st->floating_count < LNV_DOCK_MAX_FLOATING) {
            d->drop = LNV_WDD_FLOATS_;
        }
        return;
    }
    d->over = d->window >= 0 ? st->floats[d->window].frame : dock;
    w = lnv_ui_get_node_(ui, d->over);
    root = d->window >= 0 ? st->floats[d->window].root : st->root_node;
    if (w == NULL) return;
    pt = lnv_uiev_vp_to_local_(ui, w, d->pt);
    all = root >= 0 ? st->nodes[root].bounds_rect : lnv_w_content_rect_(w, lnv_rect(0.0f, 0.0f, w->layout.bounds.w, w->layout.bounds.h));
    if (!lnv_wds_pt_in_(pt, all)) {
        d->over.id = 0u;
        return;
    }

    d->to.window = d->window;
    d->to.group = -1;
    d->to.zone = LNV_DOCK_DROP_CENTER;
    d->to.ratio = 0.5f;
    after.bar_h = lnv_wds_float_prop_(ui, n, LNV_PROP_TAB_BAR_HEIGHT, 28.0f, 18.0f);
    after.splitter_t = lnv_wds_float_prop_(ui, n, LNV_PROP_SPLITTER_THICKNESS, 4.0f, 2.0f);
    if (root >= 0) {
        g = d->to.group = lnv_wdd_group_at_(st, root, pt);
        if (!lnv_wds_pt_in_(pt, st->nodes[g].tab_bar_rect)) {
            const LnvRect inner = lnv_rect(all.x, all.y + after.bar_h, all.w, all.h - after.bar_h);
            LnvRect m;
            if (g != d->group || st->nodes[g].panel_count > 1u) d->marks = g;
            if (st->nodes[root].kind == LNV_DOCK_NODE_SPLIT_) {
                for (i = 0u; i < 4u && !edge; ++i) {
                    edge = lnv_wdd_edge_mark_(st, root, d->marks, g_lnv_wdd_sides_[i], after.bar_h, &m) && lnv_wds_pt_in_(pt, m);
                    if (edge) d->to.zone = g_lnv_wdd_sides_[i];
                }
                if (!edge) {
                    side = lnv_wdd_side_(inner, pt, lnv_vec2(LNV_WDD_EDGE_, LNV_WDD_EDGE_));
                    edge = side != LNV_DOCK_DROP_CENTER;
                    d->to.zone = side;
                }
            }
            if (edge) {
                d->to.group = -1;
                d->to.ratio = 0.25f;
            } else {
                const LnvRect c = st->nodes[g].content_rect;
                for (i = LNV_DOCK_DROP_CENTER; i <= LNV_DOCK_DROP_BOTTOM && !hit; ++i) {
                    hit = lnv_wdd_mark_(c, (LnvDockDropZone)i, &m) && lnv_wds_pt_in_(pt, m);
                    if (hit) d->to.zone = (LnvDockDropZone)i;
                }
                if (!hit) d->to.zone = lnv_wdd_side_(c, pt, lnv_vec2(c.w * 0.25f, c.h * 0.25f));
            }
        }
    }
    if (root >= 0 && lnv_wdd_stays_(st, slot, &d->to)) {
        d->drop = LNV_WDD_STAYS_;
        d->rect = st->nodes[d->group].bounds_rect;
        return;
    }
    if (lnv_wds_may_relink_(ui, dock, st, slot, &d->to, &freed) != LNV_OK) return;
    d->drop = LNV_WDD_DOCKS_;
    after.st = st;
    after.slot = slot;
    after.gone = st->nodes[d->group].panel_count == 1u ? d->group : -1;
    after.at = d->to.group >= 0 ? d->to.group : root;
    after.zone = d->to.zone;
    after.ratio = d->to.ratio;
    d->rect = all;
    if (root >= 0) (void)lnv_wdd_rect_(&after, root, 0u, all, &d->rect);
}

/* ---- the drag */

static bool lnv_wdd_differs_(const LnvDockDrag_ *a, const LnvDockDrag_ *b)
{
    return a->drop != b->drop || a->window != b->window || a->over.id != b->over.id || a->marks != b->marks || a->pt.x != b->pt.x ||
           a->pt.y != b->pt.y || a->rect.x != b->rect.x || a->rect.y != b->rect.y || a->rect.w != b->rect.w || a->rect.h != b->rect.h ||
           a->to.group != b->to.group || a->to.zone != b->to.zone || a->row_to != b->row_to || a->row_at != b->row_at;
}

static bool lnv_wdd_look_(LnvUi *ui, LnvNode dock, const LnvUiGuideAt_ *at, LnvSystemCursor *out_cursor)
{
    LnvUiDockSpaceState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    LnvDockDrag_ now;
    int32_t slot;
    if (lnv_wds_resolve_(ui, dock, &st, &n) != LNV_OK || st->drag == NULL || st->drag->lost || (n->states & LNV_STATE_DISABLED) != 0u) return false;
    slot = lnv_wds_find_uid_(st, st->drag->uid);
    if (slot < 0 || st->panels[slot].tab_group_idx != st->drag->group) return false;
    now = *st->drag;
    lnv_wdd_find_(ui, dock, n, st, (uint32_t)slot, at, &now);
    if (now.drop == LNV_WDD_REFUSED_) *out_cursor = LNV_CURSOR_NOT_ALLOWED;
    if (lnv_wdd_differs_(&now, st->drag)) {
        *st->drag = now;
        lnv_wds_mark_(ui, dock, st, LNV_UI_DIRTY_RENDER);
    }
    return true;
}

static void lnv_wdd_draw_mark_(LnvCanvas *canvas, LnvRect r, LnvDockDropZone zone, float part, bool lit, const LnvDockInk_ *ink, LnvColor8 on_accent)
{
    const LnvPaint back = lnv_paint_solid(lit ? ink->accent : ink->active), line = lnv_paint_solid(lit ? ink->accent : ink->fg);
    const LnvPaint sign = lnv_paint_solid(lit ? on_accent : ink->fg);
    const LnvRect in = lnv_rect(r.x + 7.0f, r.y + 7.0f, r.w - 14.0f, r.h - 14.0f);
    LnvRect half = in;
    LnvStroke st;
    memset(&st, 0, sizeof(st));
    st.width = 1.0f;
    st.align = LNV_STROKE_INSIDE;
    lnv_canvas_fill_rounded_rect(canvas, r, lnv_corner_radii(4.0f), &back);
    lnv_canvas_stroke_rounded_rect(canvas, r, lnv_corner_radii(4.0f), &st, &line);
    lnv_canvas_stroke_rect(canvas, in, &st, &sign);
    if (zone == LNV_DOCK_DROP_LEFT || zone == LNV_DOCK_DROP_RIGHT) half.w *= part;
    if (zone == LNV_DOCK_DROP_TOP || zone == LNV_DOCK_DROP_BOTTOM) half.h *= part;
    if (zone == LNV_DOCK_DROP_RIGHT) half.x += in.w - half.w;
    if (zone == LNV_DOCK_DROP_BOTTOM) half.y += in.h - half.h;
    lnv_canvas_fill_rect(canvas, half, &sign);
}

static void lnv_wdd_outline_(LnvCanvas *canvas, LnvRect r, float width, LnvColor8 color)
{
    const LnvPaint line = lnv_paint_solid(color);
    LnvStroke s;
    memset(&s, 0, sizeof(s));
    s.width = width;
    s.align = LNV_STROKE_INSIDE;
    lnv_canvas_stroke_rect(canvas, r, &s, &line);
}

static void lnv_wdd_draw_marks_(const LnvUiDockSpaceState_ *st, const LnvDockDrag_ *d, LnvCanvas *canvas, float bar_h, const LnvDockInk_ *ink,
                                LnvColor8 on_accent)
{
    const int32_t root = d->window >= 0 ? st->floats[d->window].root : st->root_node;
    const bool edge = d->drop == LNV_WDD_DOCKS_ && d->to.group < 0;
    LnvRect m;
    uint32_t i;
    if (root < 0) return;
    for (i = LNV_DOCK_DROP_CENTER; d->marks >= 0 && i <= LNV_DOCK_DROP_BOTTOM; ++i) {
        if (!lnv_wdd_mark_(st->nodes[d->marks].content_rect, (LnvDockDropZone)i, &m)) break;
        lnv_wdd_draw_mark_(canvas, m, (LnvDockDropZone)i, 0.5f, d->drop != LNV_WDD_REFUSED_ && !edge && d->to.zone == i, ink, on_accent);
    }
    for (i = 0u; st->nodes[root].kind == LNV_DOCK_NODE_SPLIT_ && i < 4u; ++i) {
        if (!lnv_wdd_edge_mark_(st, root, d->marks, g_lnv_wdd_sides_[i], bar_h, &m)) continue;
        lnv_wdd_draw_mark_(canvas, m, g_lnv_wdd_sides_[i], 0.25f, edge && d->to.zone == g_lnv_wdd_sides_[i], ink, on_accent);
    }
}

static void lnv_wdd_draw_(LnvUi *ui, LnvNode dock, const LnvUiGuideAt_ *at, LnvViewportId viewport, LnvCanvas *canvas)
{
    LnvUiDockSpaceState_ *st = NULL;
    const LnvUiNode_ *n = NULL, *w;
    const LnvDockDrag_ *d;
    const LnvDockTreeNode_ *g;
    const LnvDockPanel_ *p;
    LnvDockInk_ ink;
    LnvNode from;
    LnvRect bounds;
    int32_t slot;
    uint32_t pushes, i, tab = 0u;
    bool allow_close;
    LNV_UNUSED(at);
    if (lnv_wds_resolve_(ui, dock, &st, &n) != LNV_OK || (d = st->drag) == NULL) return;
    slot = lnv_wds_find_uid_(st, d->uid);
    if (d->lost || slot < 0 || st->panels[slot].tab_group_idx != d->group) return; /* the next update ends it */
    p = &st->panels[slot];
    g = &st->nodes[d->group];
    for (i = 0u; i < g->panel_count; ++i) {
        if (g->panel_slots[i] == (uint32_t)slot) tab = i;
    }
    ink = lnv_wds_ink_(ui, n);
    allow_close = lnv_wds_bool_prop_(ui, n, LNV_PROP_ALLOW_CLOSE, true);

    from = lnv_wds_window_(st, dock, slot);
    w = lnv_ui_get_node_(ui, from);
    if (w != NULL && lnv_ui_node_viewport_(ui, from) == viewport) {
        const bool is_rtl = w->layout_cache.direction == 2u;
        bounds = lnv_rect(0.0f, 0.0f, w->layout.bounds.w, w->layout.bounds.h);
        pushes = lnv_uiguide_push_to_(ui, w, canvas);
        if (d->drop == LNV_WDD_ROW_) {
            LnvUiTabRow_ row;
            lnv_wdd_row_(st, d, (uint32_t)slot, is_rtl, &row);
            lnv_wds_draw_bar_(ui, w, canvas, g->tab_bar_rect, &ink);
            lnv_uidraw_push_clip_rect_(ui, canvas, g->tab_bar_rect);
            for (i = 0u; i < g->panel_count; ++i) {
                LnvRect to = bounds;
                if (i == row.up) continue;
                to.x += lnv_uitabs_shift_(&row, i, d->row_to);
                lnv_wds_draw_tab_(ui, w, st, canvas, to, g, lnv_wds_vis_to_tab_(st, g, i), &ink, allow_close, is_rtl);
            }
            bounds.x = d->row_at - p->tab_rect.x;
            lnv_wds_draw_tab_(ui, w, st, canvas, bounds, g, tab, &ink, allow_close, is_rtl);
            lnv_canvas_pop(canvas);
        } else {
            const LnvPaint pale = lnv_paint_solid(lnv_w_color_with_alpha_(ink.bar, 0.5f));
            lnv_canvas_fill_rect(canvas, p->tab_rect, &pale);
        }
        while (pushes-- > 0u) lnv_canvas_pop(canvas);
    }
    if (d->drop == LNV_WDD_ROW_ || d->window == LNV_WDD_NO_WINDOW_ || lnv_wdd_viewport_(st, d->window) != viewport) return;
    w = d->over.id != 0u ? lnv_ui_get_node_(ui, d->over) : NULL;
    /* From below: where it would go, the tab at the pointer, and the marks. */
    if (w != NULL && d->rect.w > 0.0f) {
        const LnvPaint tint = lnv_paint_solid(lnv_w_color_with_alpha_(ink.accent, 0.25f));
        pushes = lnv_uiguide_push_to_(ui, w, canvas);
        lnv_canvas_fill_rect(canvas, d->rect, &tint);
        lnv_wdd_outline_(canvas, d->rect, 2.0f, ink.accent);
        while (pushes-- > 0u) lnv_canvas_pop(canvas);
    }
    bounds = lnv_rect(d->pt.x - d->hotspot.x, d->pt.y - d->hotspot.y, p->tab_rect.w, p->tab_rect.h);
    lnv_canvas_push_opacity(canvas, 0.85f);
    lnv_wds_draw_tab_(ui, w != NULL ? w : n, st, canvas, lnv_rect(bounds.x - p->tab_rect.x, bounds.y - p->tab_rect.y, 0.0f, 0.0f), g, tab, &ink,
                      allow_close, (w != NULL ? w : n)->layout_cache.direction == 2u);
    lnv_wdd_outline_(canvas, bounds, 1.0f, ink.muted);
    lnv_canvas_pop(canvas);
    if (w != NULL) {
        pushes = lnv_uiguide_push_to_(ui, w, canvas);
        lnv_wdd_draw_marks_(st, d, canvas, lnv_wds_float_prop_(ui, n, LNV_PROP_TAB_BAR_HEIGHT, 28.0f, 18.0f), &ink,
                            lnv_w_theme_color_(ui, n, "color.accentText", lnv_color8(255u, 255u, 255u, 255u)));
        while (pushes-- > 0u) lnv_canvas_pop(canvas);
    }
}

/* In front of the tab `to`, as the user sees them. What is pinned and what is not do not mix, so the order of the others stays. */
static void lnv_wdd_reorder_(LnvUiDockSpaceState_ *st, LnvDockTreeNode_ *g, uint32_t up, uint32_t to)
{
    const uint32_t active = g->panel_slots[g->active_tab], from = lnv_wds_vis_to_tab_(st, g, up), slot = g->panel_slots[from];
    uint32_t at = to < g->panel_count && lnv_wds_panel_is_pinned_(st, g->panel_slots[lnv_wds_vis_to_tab_(st, g, to)]) == st->panels[slot].pinned
                      ? lnv_wds_vis_to_tab_(st, g, to)
                      : lnv_wds_vis_to_tab_(st, g, to - 1u) + 1u;
    uint32_t i;
    for (i = from; i + 1u < g->panel_count; ++i) g->panel_slots[i] = g->panel_slots[i + 1u];
    if (at > from) at--;
    for (i = g->panel_count - 1u; i > at; --i) g->panel_slots[i] = g->panel_slots[i - 1u];
    g->panel_slots[at] = slot;
    for (i = 0u; i < g->panel_count; ++i) {
        if (g->panel_slots[i] == active) g->active_tab = i;
    }
}

static LnvResult lnv_wdd_drop_(LnvUi *ui, LnvNode dock, LnvUiDockSpaceState_ *st, int32_t slot, const LnvDockDrag_ *d)
{
    static const LnvNode none = {0u};
    const uint64_t was = lnv_wds_active_uid_(st);
    LnvDockTreeNode_ *g = &st->nodes[d->group];
    LnvResult r;
    uint32_t i;
    if (d->drop == LNV_WDD_FLOATS_) {
        /* The pointer stays on the tab, which is the only one there, and may be wider now. */
        const LnvUiNode_ *n = lnv_ui_get_node_(ui, dock);
        const float tab = fminf(d->size.x, LNV_WDS_MAX_TAB_W), x = d->hotspot.x * (d->tab.x > 0.0f ? tab / d->tab.x : 1.0f);
        char id[LNV_DOCK_MAX_PANEL_ID_BYTES + 1u];
        LnvRect rect = lnv_rect(d->desk.x, d->desk.y, d->size.x, d->size.y);
        memcpy(id, st->panels[slot].panel_id, st->panels[slot].panel_id_len + 1u);
        rect.x -= (n->layout_cache.direction == 2u ? d->size.x - tab + x : x) * d->units;
        rect.y -= d->hotspot.y * d->units;
        return lnv_wds_float_panel_(ui, dock, id, rect);
    }
    if (d->drop == LNV_WDD_ROW_) {
        lnv_wdd_reorder_(st, g, d->row_up, d->row_to);
        for (i = 0u; i < g->panel_count; ++i) {
            if (g->panel_slots[i] == (uint32_t)slot) g->active_tab = i;
        }
    } else {
        r = lnv_wds_relink_(ui, dock, st, (uint32_t)slot, &d->to);
        if (r != LNV_OK) return r;
    }
    st->active_panel_slot = slot;
    lnv_wds_settle_(ui, dock, st, was, NULL, none, true, NULL, 0u);
    return LNV_OK;
}

static void lnv_wdd_done_(LnvUi *ui, LnvNode dock, bool drop)
{
    LnvUiDockSpaceState_ *st = NULL;
    LnvDockDrag_ d;
    LnvNode window;
    int32_t slot;
    if (lnv_wds_resolve_(ui, dock, &st, NULL) != LNV_OK || st->drag == NULL) return;
    d = *st->drag;
    lnv_wdd_free_(ui, st);
    lnv_wds_mark_(ui, dock, st, LNV_UI_DIRTY_RENDER);
    slot = lnv_wds_find_uid_(st, d.uid);
    if (!drop || slot < 0 || d.drop == LNV_WDD_STAYS_ || (d.drop == LNV_WDD_ROW_ && d.row_to == d.row_up)) return;
    if (lnv_ui_begin_call_(ui) != LNV_OK) return;
    if (d.drop == LNV_WDD_REFUSED_ || lnv_wdd_drop_(ui, dock, st, slot, &d) != LNV_OK) {
        lnv_uiguide_say_(ui, dock, LNV_UI_STR_DRAG_REFUSED, 0u, 0u);
    } else if (d.drop != LNV_WDD_FLOATS_ && lnv_wds_resolve_(ui, dock, &st, NULL) == LNV_OK && (slot = lnv_wds_find_uid_(st, d.uid)) >= 0) {
        /* A new window says its title itself. */
        const LnvDockTreeNode_ *g = &st->nodes[st->panels[slot].tab_group_idx];
        uint32_t i, at = 0u;
        for (i = 0u; i < g->panel_count; ++i) {
            if (g->panel_slots[i] == (uint32_t)slot) at = lnv_wds_tab_to_vis_(st, g, i);
        }
        window = lnv_wds_window_(st, dock, slot);
        lnv_uiguide_say_(ui, window, LNV_UI_STR_DRAG_MOVED, at + 1u, g->panel_count);
    }
    (void)lnv_ui_end_call_(ui, LNV_OK);
}

static bool lnv_wdd_begin_(LnvUi *ui, LnvNode dock, LnvNode window, LnvVec2 at)
{
    static const LnvUiGuideOps_ ops = { lnv_wdd_look_, lnv_wdd_draw_, lnv_wdd_done_ };
    LnvDockCtx_ cx;
    LnvDockDrag_ *d;
    const LnvDockPanel_ *p;
    int32_t slot = -1;
    bool on_close = false;
    if (!lnv_wds_ctx_(ui, window, &cx) || cx.st->drag != NULL || cx.root < 0 || !isfinite(at.x) || !isfinite(at.y)) return false;
    if (!lnv_wds_hit_tab_rec_(cx.st, cx.root, 0u, at, lnv_wds_bool_prop_(ui, cx.n, LNV_PROP_ALLOW_CLOSE, true), &slot, &on_close) || on_close) return false;
    d = (LnvDockDrag_ *)lnv_alloc(ui->alloc, sizeof(*d), LNV_ALIGNOF(LnvDockDrag_));
    if (d == NULL) return false;
    p = &cx.st->panels[slot];
    memset(d, 0, sizeof(*d));
    d->uid = p->panel_uid;
    d->group = p->tab_group_idx;
    d->hotspot = lnv_vec2(at.x - p->tab_rect.x, at.y - p->tab_rect.y);
    d->tab = lnv_vec2(p->tab_rect.w, p->tab_rect.h);
    d->size = lnv_vec2(cx.st->nodes[d->group].bounds_rect.w, cx.st->nodes[d->group].bounds_rect.h);
    d->window = LNV_WDD_NO_WINDOW_;
    d->marks = -1;
    cx.st->drag = d;
    if (lnv_uiguide_start_(ui, dock, window, &ops)) return true;
    lnv_wdd_free_(ui, cx.st);
    return false;
}

/* What letting go would do now: '!' nothing, as that is no place for it, '=' nothing, 'r'ow, 'd'ocks, 'f'loats; 0: no tab is dragged.
 * `*out_rect`: where the panel would be, in the widget of that window. */
char lnv_wds_drag_for_test_(const LnvUi *ui, LnvNode dock, LnvRect *out_rect)
{
    LnvUiDockSpaceState_ *st = NULL;
    if (lnv_wds_resolve_(ui, dock, &st, NULL) != LNV_OK || st->drag == NULL) return '\0';
    if (out_rect != NULL) *out_rect = st->drag->rect;
    return "!=rdf"[st->drag->drop];
}
