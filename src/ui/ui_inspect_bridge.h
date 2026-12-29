/*
 * Minimal read-only query bridge for Lunivect::Inspect (T5-DEV-01, RFC-0026 §8.0).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_UI_INSPECT_BRIDGE_H
#define LUNIVECT_UI_INSPECT_BRIDGE_H

#include "lunivect/ui.h"

#define LNV_UI_INSP_VALID_          0x01u
#define LNV_UI_INSP_ARRANGED_       0x02u
#define LNV_UI_INSP_HIDDEN_         0x04u
#define LNV_UI_INSP_HAS_VCHILDREN_  0x08u

uint8_t lnv_ui_inspect_node_flags_(const LnvUi *ui, LnvNode node);
LnvNode lnv_ui_inspect_popup_at_(const LnvUi *ui, LnvViewportId viewport, uint32_t index);
const char *lnv_ui_inspect_binding_path_(const LnvUi *ui, LnvNode node, LnvPropId prop_id);

/* The state machine of a node (RFC-0058 section 11). */
#define LNV_UI_INSP_BEGIN_     0u   /* the machine is where it began */
#define LNV_UI_INSP_CONDITION_ 1u
#define LNV_UI_INSP_TRIGGER_   2u
#define LNV_UI_INSP_TIME_      3u
#define LNV_UI_INSP_GO_        4u   /* lnv_node_machine_go */

typedef struct LnvUiInspectMachine_ {
    const char *state;
    const char *from, *trigger;     /* the last transition; NULL: none */
    uint8_t how;                    /* it was taken */
    bool stopped;                   /* there were too many of them in one update */
    int64_t since_ns;               /* in `state` for so long */
    uint32_t part_count, input_count;
    /* Of `index`; NULL if it is beyond the counts. */
    const char *target, *property;  /* a property that is on its way; target NULL: the node itself. property NULL: it is not */
    const char *input;              /* not for triggers */
    LnvValue value;                 /* borrowed */
} LnvUiInspectMachine_;

/* False: it has none. */
bool lnv_ui_inspect_machine_(const LnvUi *ui, LnvNode node, uint32_t index, LnvUiInspectMachine_ *out);

#endif /* LUNIVECT_UI_INSPECT_BRIDGE_H */
