/*
 * Lunivect UI - Shared text selection, copy, highlight drawing, and text-semantics helpers
 * used by RichText and selectable Text (T5-REF-12, RFC-0045 §5).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_SRC_UI_TEXT_SELECT_H
#define LUNIVECT_SRC_UI_TEXT_SELECT_H

#include "widget_common.h"

LNV_EXTERN_C_BEGIN

typedef struct LnvUiTextSel_ {
    uint32_t anchor;
    uint32_t caret;
    uint32_t drag_base_lo;
    uint32_t drag_base_hi;
    uint64_t drag_pointer_id;
    uint64_t text_hash;
    size_t text_len_snap;
    float preferred_x;
    uint8_t drag_unit; /* 0=char, 1=word, 2=paragraph */
    uint8_t caret_affinity;
    bool has_preferred_x;
    bool drag_finger;
    bool dragging;
    bool forced_neg_tab_index;
    bool internal_prop_write;
} LnvUiTextSel_;

typedef struct LnvUiTextSelView_ {
    const LnvTextLayout *layout;
    const char *text;
    size_t text_len;
    const LnvUiTextCache_ *line_shift_cache; /* non-NULL when lines shift inside content_rect */
    LnvRect content_rect;
    bool selectable;
    bool has_links;
    bool disabled;
} LnvUiTextSelView_;

/* Re-fetch selection state and layout view for `node`. Returns false if stale. */
typedef bool (*LnvUiTextSelQueryFn_)(const LnvUi *ui, LnvNode node, bool window_coords,
                                     LnvUiTextSel_ **out_sel, LnvUiTextSelView_ *out_view);

bool lnv_text_sel_is_cp_boundary_(const char *buf, size_t len, uint32_t off);

void lnv_text_sel_sync_focusability_(LnvUi *ui, LnvNode node, LnvUiTextSelQueryFn_ query);

LnvRect *lnv_text_sel_query_rects_(const LnvAllocator *alloc, const LnvTextLayout *layout,
                                   const LnvUiTextCache_ *shift_tc, float box_w, uint32_t s0, uint32_t s1,
                                   LnvRect *stack_buf, uint32_t stack_cap, uint32_t *out_count, bool *out_heap);

uint32_t lnv_text_sel_pos_at_point_(const LnvUiTextSelView_ *v, LnvVec2 pt, LnvTextAffinity *out_aff);

void lnv_text_sel_set_(LnvUi *ui, LnvNode node, LnvUiTextSel_ *sel, uint32_t anchor, uint32_t caret);

void lnv_text_sel_draw_(const LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas, const LnvUiTextSel_ *sel,
                        const LnvUiTextSelView_ *v);

LnvResult lnv_text_sel_copy_(const LnvUi *ui, const LnvUiTextSel_ *sel, const char *text, size_t text_len);

bool lnv_text_sel_event_(LnvUi *ui, LnvNode node, LnvUiTextSelQueryFn_ query, const LnvUiEvent *event);

void lnv_text_sel_sem_info_(const LnvUiTextSel_ *sel, const LnvUiTextSelView_ *v, LnvSemanticInfo *io_info);

LnvResult lnv_text_sel_sem_unit_range_(const LnvUiTextSelView_ *v, uint32_t unit, uint32_t byte_offset,
                                       uint32_t *out_start_byte, uint32_t *out_end_byte);

LnvResult lnv_text_sel_sem_rects_(const LnvUi *ui, const LnvUiTextSelView_ *v, uint32_t start_byte, uint32_t end_byte,
                                  LnvRect *out_rects, uint32_t max_rects, uint32_t *out_total);

LnvResult lnv_text_sel_sem_hit_test_(const LnvUiTextSelView_ *v, LnvVec2 point_dip, uint32_t *out_byte_offset);

LNV_EXTERN_C_END

#endif /* LUNIVECT_SRC_UI_TEXT_SELECT_H */
