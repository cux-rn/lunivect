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

#endif /* LUNIVECT_UI_INSPECT_BRIDGE_H */
