#include "lunivect/ui.h"
#include "lunivect/ui_widgets.h"
#include <stdio.h>
#include <string.h>

typedef struct TrackListModel {
    LnvListModel base;
    uint32_t row_count;
} TrackListModel;

static uint32_t track_count(const LnvListModel *m)
{
    return ((const TrackListModel *)m)->row_count;
}

static uint64_t track_key(const LnvListModel *m, uint32_t idx)
{
    LNV_UNUSED(m);
    return (uint64_t)idx + 1u;
}

static LnvResult track_subscribe(LnvListModel *m, LnvListModelChangedFn fn, void *user, uint64_t *out_token)
{
    LNV_UNUSED(m);
    LNV_UNUSED(fn);
    LNV_UNUSED(user);
    if (out_token) *out_token = 1u;
    return LNV_OK;
}

static void track_unsubscribe(LnvListModel *m, uint64_t token)
{
    LNV_UNUSED(m);
    LNV_UNUSED(token);
}

static const LnvListModelVtbl K_TRACK_VTBL = {
    (uint32_t)sizeof(LnvListModelVtbl),
    track_count,
    track_key,
    NULL,
    NULL,
    track_subscribe,
    track_unsubscribe,
};

static LnvResult create_track_row(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out_node)
{
    LnvNode text = {0u};
    LnvResult r;
    LNV_UNUSED(view_type);
    LNV_UNUSED(user);
    r = lnv_node_create(ui, LNV_WIDGET_TEXT, &text);
    if (r != LNV_OK) return r;
    r = lnv_node_set_int(ui, text, LNV_PROP_MAX_LINES, 1);
    if (r != LNV_OK) {
        lnv_node_destroy(ui, text);
        return r;
    }
    *out_node = text;
    return LNV_OK;
}

static void bind_track_row(LnvUi *ui, LnvNode item_node, const LnvListModel *model, uint32_t index, void *user)
{
    char buf[64];
    LnvResult r;
    LNV_UNUSED(model);
    LNV_UNUSED(user);
    snprintf(buf, sizeof(buf), "Track #%04u", (unsigned)(index + 1u));
    r = lnv_node_set_string(ui, item_node, LNV_PROP_TEXT, buf);
    if (r != LNV_OK) fprintf(stderr, "bind_track_row failed: %d\n", (int)r);
}

LnvResult attach_track_list(LnvUi *ui, LnvNode list_node, TrackListModel *model)
{
    LnvListViewDelegate del = lnv_list_view_delegate_default();
    LnvResult r;
    model->base.vtbl = &K_TRACK_VTBL;
    model->row_count = 1000u;
    del.create_item = create_track_row;
    del.bind_item = bind_track_row;
    r = lnv_list_view_set_delegate(ui, list_node, &del);
    if (r != LNV_OK) return r;
    return lnv_list_view_set_model(ui, list_node, &model->base);
}
