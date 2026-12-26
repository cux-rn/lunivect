/*
 * Lunivect UI tests: see ui_derived.h.
 * SPDX-License-Identifier: MIT
 */
#include "ui_derived.h"
#undef lnv_node_create

#include "lnv_test.h"
#include "lunivect/ui_widgets.h"
#include "ui_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DV_MAGIC 0x5AFE57A7u

typedef struct DvState_ {
    uint32_t magic[9];
} DvState_;

static void dv_check(const LnvWidgetSelf *self, uint32_t want)
{
    const DvState_ *s = (const DvState_ *)self->state;
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(s->magic); ++i) LNV_CHECK_EQ_U64(s->magic[i], want);
}

static LnvResult dv_init(const LnvWidgetSelf *self)
{
    DvState_ *s = (DvState_ *)self->state;
    size_t i;
    dv_check(self, 0u);
    for (i = 0u; i < LNV_ARRAY_COUNT(s->magic); ++i) s->magic[i] = DV_MAGIC;
    return LNV_OK;
}

static void dv_fini(const LnvWidgetSelf *self)
{
    dv_check(self, DV_MAGIC);
}

static bool dv_event(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LNV_UNUSED(event);
    dv_check(self, DV_MAGIC);
    return false;
}

static void dv_changed(const LnvWidgetSelf *self, LnvPropId prop)
{
    LNV_UNUSED(prop);
    dv_check(self, DV_MAGIC);
}

static const LnvWidgetCallbacks g_dv_cb = {
    .size = (uint32_t)sizeof(LnvWidgetCallbacks),
    .init = dv_init,
    .fini = dv_fini,
    .event = dv_event,
    .property_changed = dv_changed,
};

static const LnvWidgetClassId g_dv_open[] = {LNV_WIDGET_BUTTON,   LNV_WIDGET_LIST_VIEW,  LNV_WIDGET_SCROLL_VIEW, LNV_WIDGET_SLIDER,
                                             LNV_WIDGET_TAB_VIEW, LNV_WIDGET_TABLE_VIEW, LNV_WIDGET_TEXT,        LNV_WIDGET_TREE_VIEW};

LnvWidgetClassId lnv_test_derived_class(LnvUi *ui, LnvWidgetClassId id)
{
    size_t i;
    for (i = 0u; ui != NULL && i < LNV_ARRAY_COUNT(g_dv_open); ++i) {
        const LnvUiClassEntry_ *base, *mine;
        LnvWidgetClassDesc d = lnv_widget_class_desc_default();
        LnvWidgetClassId made = 0u;
        char name[40];
        if (g_dv_open[i] != id) continue;
        base = lnv_uireg_class_by_id_(ui, id);
        if (base == NULL) return id;
        (void)snprintf(name, sizeof(name), "My%s", base->name);
        mine = lnv_uireg_class_by_name_(ui, name);
        if (mine != NULL) return mine->id;
        d.name = name;
        d.base = base->name;
        d.content = base->content;
        d.semantic_role = base->semantic_role;
        d.focusable = base->focusable;
        d.callbacks = &g_dv_cb;
        d.state_size = sizeof(DvState_);
        d.state_align = LNV_ALIGNOF(DvState_);
        d.flags = LNV_WIDGET_CLASS_EXTENDS_BASE;
        return lnv_ui_register_widget(ui, &d, &made) == LNV_OK ? made : id;
    }
    return id;
}

LnvResult lnv_test_node_create(LnvUi *ui, LnvWidgetClassId id, LnvNode *out_node)
{
    static int on = -1;
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996) /* getenv */
#endif
    if (on < 0) on = getenv("LNV_TEST_DERIVED") != NULL;
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
    return lnv_node_create(ui, on != 0 ? lnv_test_derived_class(ui, id) : id, out_node);
}
