#include "lunivect/ui.h"
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

typedef struct TrackListModel {
    LnvListModel base;
    uint32_t row_count;
} TrackListModel;

static uint32_t track_model_count(const LnvListModel *model)
{
    const TrackListModel *tm = (const TrackListModel *)model;
    return tm ? tm->row_count : 0u;
}

static uint64_t track_model_item_key(const LnvListModel *model, uint32_t index)
{
    LNV_UNUSED(model);
    return (uint64_t)index + 1u;
}

static uint32_t track_model_item_view_type(const LnvListModel *model, uint32_t index)
{
    LNV_UNUSED(model);
    LNV_UNUSED(index);
    return 0u;
}

static uint32_t track_model_index_of_key(const LnvListModel *model, uint64_t key)
{
    const TrackListModel *tm = (const TrackListModel *)model;
    if (!tm || key == 0u || key > (uint64_t)tm->row_count) {
        return UINT32_MAX;
    }
    return (uint32_t)(key - 1u);
}

static LnvResult track_model_subscribe(LnvListModel *model,
                                       LnvListModelChangedFn fn,
                                       void *user,
                                       uint64_t *out_token)
{
    LNV_UNUSED(model);
    LNV_UNUSED(fn);
    LNV_UNUSED(user);
    if (out_token != NULL) {
        *out_token = 1u;
    }
    return LNV_OK;
}

static void track_model_unsubscribe(LnvListModel *model, uint64_t token)
{
    LNV_UNUSED(model);
    LNV_UNUSED(token);
}

static const LnvListModelVtbl k_track_model_vtbl = {
    .size = (uint32_t)sizeof(LnvListModelVtbl),
    .count = track_model_count,
    .item_key = track_model_item_key,
    .item_view_type = track_model_item_view_type,
    .index_of_key = track_model_index_of_key,
    .subscribe = track_model_subscribe,
    .unsubscribe = track_model_unsubscribe,
};

static LnvResult track_create_item(LnvUi *ui,
                                   uint32_t view_type,
                                   void *user,
                                   LnvNode *out_node)
{
    LNV_UNUSED(view_type);
    LNV_UNUSED(user);
    return lnv_node_create(ui, LNV_WIDGET_TEXT, out_node);
}

static void track_bind_item(LnvUi *ui,
                            LnvNode item_node,
                            const LnvListModel *model,
                            uint32_t index,
                            void *user)
{
    char label[64];
    LnvResult r;
    LNV_UNUSED(model);
    LNV_UNUSED(user);
    snprintf(label, sizeof(label), "Track #%u", (unsigned)(index + 1u));
    r = lnv_node_set_string(ui, item_node, LNV_PROP_TEXT, label);
    if (r != LNV_OK) {
        fprintf(stderr, "lnv_node_set_string failed: %d\n", (int)r);
    }
}

static void track_unbind_item(LnvUi *ui, LnvNode item_node, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(item_node);
    LNV_UNUSED(user);
}

LnvResult lnv_t13_attach_track_list(LnvUi *ui,
                                    LnvNode list_node,
                                    TrackListModel *model)
{
    LnvListViewDelegate delegate = lnv_list_view_delegate_default();
    LnvResult r;

    if (ui == NULL || model == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    model->base.vtbl = &k_track_model_vtbl;
    model->row_count = 1000u;

    delegate.create_item = track_create_item;
    delegate.bind_item = track_bind_item;
    delegate.unbind_item = track_unbind_item;
    delegate.user = NULL;

    r = lnv_list_view_set_delegate(ui, list_node, &delegate);
    if (r != LNV_OK) {
        return r;
    }
    return lnv_list_view_set_model(ui, list_node, &model->base);
}
