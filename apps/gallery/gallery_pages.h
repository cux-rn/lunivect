/*
 * Lunivect Gallery v1 - shared UI shell and showcase page builders (T2-GAL-01).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_GALLERY_PAGES_H
#define LUNIVECT_GALLERY_PAGES_H

#include "lunivect/ui.h"
#include "lunivect/ui_pro.h"
#include "lunivect/ui_workbench.h"

#include <stdbool.h>
#include <stdint.h>

LNV_EXTERN_C_BEGIN

typedef enum LnvGalleryPageId {
    LNV_GAL_PAGE_OVERVIEW = 0,
    LNV_GAL_PAGE_BUTTONS = 1,
    LNV_GAL_PAGE_SELECTION = 2,
    LNV_GAL_PAGE_RANGE = 3,
    LNV_GAL_PAGE_INPUT = 4,
    LNV_GAL_PAGE_MEDIA = 5,
    LNV_GAL_PAGE_TEXT = 6,
    LNV_GAL_PAGE_DPI_THEME = 7,
    LNV_GAL_PAGE_EXTENDED = 8,
    LNV_GAL_PAGE_OVERLAYS_TABS = 9,
    LNV_GAL_PAGE_PRO_WIDGETS = 10,
    LNV_GAL_PAGE_WORKBENCH = 11,
    LNV_GAL_PAGE_MOTION = 12,
    LNV_GAL_PAGE_COLOR = 13,
    LNV_GAL_PAGE_SVG = 14,
    LNV_GAL_PAGE_3D = 15,
    LNV_GAL_PAGE_COUNT = 16
} LnvGalleryPageId;

typedef struct LnvGalleryListModel {
    LnvListModel base;
    uint32_t count;
} LnvGalleryListModel;

typedef struct LnvGalleryProTreeModel {
    LnvTreeModel base;
} LnvGalleryProTreeModel;

typedef struct LnvGalleryProTableModel {
    LnvListModel base;
    uint32_t order[5];
    uint32_t sort_col;
    LnvSortDirection sort_dir;
} LnvGalleryProTableModel;

typedef struct LnvGalleryProPropSource {
    LnvPropertySource base;
    float split_ratio;
    float border_dip;
    LnvColor8 accent_col;
    bool snap_grid;
} LnvGalleryProPropSource;

typedef void (*LnvGalleryThemeChangedFn)(void *user, LnvBuiltinTheme theme, LnvDensity density);
typedef void (*LnvGalleryNewWindowFn)(void *user);
struct LnvGalleryState;
/* Writes what the window of the gallery `st` has of its display (lnv_window_color_state) into `out`, a few lines ending in '\0'. */
typedef void (*LnvGalleryColorStateFn)(void *user, const struct LnvGalleryState *st, char *out, size_t cap);

typedef struct LnvGalleryOptions {
    bool include_chrome;
    bool show_new_window_button;
    const char *window_title;
    LnvGalleryPageId initial_page;
    LnvBuiltinTheme initial_theme;
    LnvDensity initial_density;
    LnvGalleryThemeChangedFn on_theme_changed;
    LnvGalleryNewWindowFn on_new_window;
    LnvGalleryColorStateFn color_state;   /* NULL: the page of the colors says that nobody told it */
    void *callback_user;
    LnvGpuDevice *device;                 /* of the UI, for the 3D page; NULL: the page says that there is none */
} LnvGalleryOptions;

typedef struct LnvGalleryState {
    LnvContext *ctx;
    LnvUi *ui;
    LnvRender2D *r2d;
    LnvGalleryOptions opts;

    LnvNode window_node;
    LnvNode content_host;
    LnvNode active_page_node;
    LnvNode nav_buttons[LNV_GAL_PAGE_COUNT];
    LnvNode nav_bars[LNV_GAL_PAGE_COUNT];
    LnvNode theme_buttons[3];
    LnvNode theme_bars[3];
    LnvNode density_buttons[3];
    LnvNode density_bars[3];

    /* Live interactive page handles (cleared when switching page). */
    LnvNode range_slider;
    LnvNode range_progress;
    LnvNode range_readout;
    LnvNode input_primary_tf;
    LnvNode ext_list_view;
    LnvNode ext_detail_title;
    LnvNode ext_detail_meta;
    LnvGalleryListModel ext_model;
    LnvNode ov_tab_view;
    LnvNode ov_menu_btn;
    LnvNode ov_dialog_btn;
    LnvNode ov_menu;
    LnvNode ov_submenu;
    LnvNode ov_dialog;
    LnvNode ov_status_text;

    /* Pro Widgets showcase handles and models (T5-UI-08 Part 3). */
    LnvNode pro_tree;
    LnvNode pro_table;
    LnvNode pro_pgrid;
    LnvNode pro_spin;
    LnvNode pro_combo;
    LnvNode pro_textarea;
    LnvNode pro_toast;
    LnvGalleryProTreeModel pro_tree_model;
    LnvGalleryProTableModel pro_table_model;
    LnvGalleryProPropSource pro_prop_src;

    /* Workbench showcase handles & resources (T5-WB-06). */
    LnvMenuModel *wb_menu_model;
    LnvNode wb_menu_bar;
    LnvNode wb_tool_bar;
    LnvNode wb_dock;
    LnvNode wb_status_bar;
    LnvCommand wb_cmds[5];
    uint32_t wb_doc_seq;
    /* Motion showcase handles (T6-FX-10, RFC-0046). */
    LnvNode mot_task_list;
    LnvNode mot_add_btn;
    LnvNode mot_reorder_btn;
    LnvNode mot_remove_btn;
    LnvNode mot_dialog_btn;
    LnvNode mot_dialog;
    LnvNode mot_tab_btns[3];
    LnvNode mot_tab_lines[3];
    LnvNode mot_cover_host;
    LnvNode mot_cover_toggle_btn;
    LnvNode mot_play_btn, mot_fail_btn, mot_state_text, mot_track; /* what is a state machine each: the button and the track */
    float mot_drag_x;
    bool mot_dragging;
    uint32_t mot_next_task_id;
    uint32_t mot_active_tab;
    bool mot_detail_open;

    /* Page of the colors beyond sRGB (T6-REF-01, RFC-0055). */
    LnvNode color_state_text;
    char color_state_said[320];

    /* Page of the SVG icons and pictures (T6-PAR-11, RFC-0056). */
    LnvNode svg_view, svg_picture, svg_slider, svg_readout;
    LnvRender2DImage svg_image;

    /* Page of a 3D scene in the UI (T6-VAL-01, RFC-0024). */
    LnvNode v3d_view, v3d_flat, v3d_spin;
    struct GalScene3D *scene3d;

    LnvRender2DImage sample_image;
    bool owns_sample_image;

    LnvGalleryPageId current_page;
    LnvBuiltinTheme current_theme;
    LnvDensity current_density;
    LnvColor8 accent_color;
} LnvGalleryState;

const char *lnv_gallery_page_slug(LnvGalleryPageId id);
const char *lnv_gallery_page_title(LnvGalleryPageId id);
bool lnv_gallery_parse_page(const char *slug, LnvGalleryPageId *out_id);

/**
 * Build the Gallery v1 shell into `ui` (must already have LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC registered,
 * or this function registers them idempotently). Caller must call lnv_gallery_fini() before destroying `r2d`.
 */
LnvResult lnv_gallery_init(LnvContext *ctx, LnvUi *ui, LnvRender2D *r2d, const LnvGalleryOptions *opts,
                           LnvGalleryState *out_state);

/** Switch the active showcase page cleanly. */
LnvResult lnv_gallery_select_page(LnvGalleryState *st, LnvGalleryPageId page);

/** Apply a built-in theme and density to this Gallery's UI (and notify opts.on_theme_changed if set). */
LnvResult lnv_gallery_apply_theme(LnvGalleryState *st, LnvBuiltinTheme theme, LnvDensity density);

/**
 * Ask opts.color_state again if the page of the colors is open. For every frame: the state is as of the last frame, and it changes
 * with the display, with the settings of the system and with what the window shows.
 */
void lnv_gallery_update_color_state(LnvGalleryState *st);

/** Release Gallery-owned Render2D resources (such as the procedural sample image). */
void lnv_gallery_fini(LnvGalleryState *st);

LNV_EXTERN_C_END

#endif /* LUNIVECT_GALLERY_PAGES_H */
