/*
 * What is registered in a UI, class by class, for Lunivect::Layout (RFC-0043 §9.5).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_UI_CLASS_LIST_H
#define LUNIVECT_UI_CLASS_LIST_H

#include "lunivect/ui.h"

/* Borrowed from the UI until something is registered. */
typedef struct LnvUiClassView_ {
    LnvWidgetClassId id;             /* >= LNV_UI_CUSTOM_ID_FIRST: of the application */
    const char *name;
    uint32_t base;                   /* index of its base, which is before it; UINT32_MAX: none */
    LnvWidgetContent content;
    bool focusable;
    const LnvPropId *props;          /* its own, in the order in which it declared them */
    uint32_t prop_count;
    const LnvPropId *attached;       /* the same for those that it defines for its children */
    uint32_t attached_count;
    const LnvUiEventType *events;    /* its own; built-in classes have none here */
    uint32_t event_count;
} LnvUiClassView_;

/* Class `index` in the order of registration; false: there is none. */
bool lnv_ui_class_at_(const LnvUi *ui, uint32_t index, LnvUiClassView_ *out);
/* The name of an event, and its LNV_ROUTING_*; NULL: there is none. */
const char *lnv_ui_event_name_(const LnvUi *ui, LnvUiEventType type, uint32_t *out_routing);
/* How many children the class takes; LNV_CONTENT_NONE for a class that is not there. */
LnvWidgetContent lnv_ui_class_content_(const LnvUi *ui, LnvWidgetClassId id);

#endif /* LUNIVECT_UI_CLASS_LIST_H */
