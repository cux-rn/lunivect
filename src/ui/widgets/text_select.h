/*
 * Lunivect UI - Shared text selection, copy, and highlight helpers used by
 * RichText and selectable Text (T5-REF-12, RFC-0045 §5).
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

bool lnv_text_sel_prop_selectable_(const LnvUi *ui, const LnvUiNode_ *n, bool fallback);

void lnv_text_sel_sync_focusability_(LnvUi *ui, LnvNode node);

LnvRect *lnv_text_sel_query_rects_(const LnvAllocator *alloc, const LnvTextLayout *layout,
                                   const LnvUiTextCache_ *shift_tc, float box_w, uint32_t s0, uint32_t s1,
                                   LnvRect *stack_buf, uint32_t stack_cap, uint32_t *out_count, bool *out_heap);

uint32_t lnv_text_sel_pos_at_point_(const LnvUiTextSelView_ *v, LnvVec2 pt, LnvTextAffinity *out_aff);

/* Runs handlers: `sel` and the node can be gone afterwards. So can they after the next one. */
void lnv_text_sel_set_(LnvUi *ui, LnvNode node, LnvUiTextSel_ *sel, uint32_t anchor, uint32_t caret);

/* Nothing is selected, and a button that is still down does not select any more: there is another text, or none to select. */
void lnv_text_sel_clear_(LnvUi *ui, LnvNode node, LnvUiTextSel_ *sel);

void lnv_text_sel_draw_(const LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas, const LnvUiTextSel_ *sel,
                        const LnvTextLayout *layout, const LnvUiTextCache_ *shift_tc, LnvRect cr);

bool lnv_text_sel_event_(LnvUi *ui, LnvNode node, const LnvUiEvent *event);

/* Shared LnvWidgetCallbacks & LnvUiClassHooks_ entrypoints for Text and RichText. */
bool lnv_text_sel_event_cb_(const LnvWidgetSelf *self, LnvUiEvent *event);
void lnv_text_sel_prop_changed_cb_(const LnvWidgetSelf *self, LnvPropId prop);
LnvResult lnv_text_sel_sem_info_cb_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info);
LnvSystemCursor lnv_text_sel_cursor_cb_(const LnvUi *ui, const LnvUiNode_ *n);

LNV_EXTERN_C_END

#endif /* LUNIVECT_SRC_UI_TEXT_SELECT_H */
