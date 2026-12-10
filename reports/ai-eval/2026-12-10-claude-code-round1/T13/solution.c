/*
 * T13 - Virtualized 1,000-row ListView binding for Lunivect Phase 3.
 *
 * Pairs with solution.lnvl, which declares the ListView as:
 *     { ListView; id = "trackList"; itemExtent = 36; selectionMode = "single"; ... };
 *
 * Usage (owner thread only - LnvUi is owner-thread bound):
 *     static LnvSkillTrackModel g_model;                  // static or heap: must outlive the ListView
 *     LnvResult r = lnv_skill_track_model_init(&g_model);
 *     if (r == LNV_OK) r = lnv_skill_attach_track_list(ui, list_node, &g_model);
 *
 * All row titles are owned by the model, so the strings handed to
 * lnv_node_set_string() stay valid for the whole lifetime of the view.
 */

#include "lunivect/ui.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define LNV_SKILL_ROW_COUNT   1000u
#define LNV_SKILL_TITLE_CAP   32u
#define LNV_SKILL_VIEW_TYPE   0u

typedef struct LnvSkillTrackModel {
    LnvListModel base; /* must be the FIRST member: the UI casts LnvListModel* back to this */
    uint32_t count;
    char titles[LNV_SKILL_ROW_COUNT][LNV_SKILL_TITLE_CAP];
    LnvListModelChangedFn on_changed;
    void *changed_user;
    uint64_t token;
    uint64_t next_token;
} LnvSkillTrackModel;

/* ---------------------------------------------------------------- LnvListModel */

static uint32_t lnv_skill_model_count(const LnvListModel *model)
{
    const LnvSkillTrackModel *self = (const LnvSkillTrackModel *)model;
    return (self != NULL) ? self->count : 0u;
}

static uint64_t lnv_skill_model_item_key(const LnvListModel *model, uint32_t index)
{
    LNV_UNUSED(model);
    /* Stable, non-zero identity so recycling and patching keep row state. */
    return (uint64_t)index + 1u;
}

static uint32_t lnv_skill_model_item_view_type(const LnvListModel *model, uint32_t index)
{
    LNV_UNUSED(model);
    LNV_UNUSED(index);
    return LNV_SKILL_VIEW_TYPE; /* single homogeneous row template */
}

static uint32_t lnv_skill_model_index_of_key(const LnvListModel *model, uint64_t key)
{
    const LnvSkillTrackModel *self = (const LnvSkillTrackModel *)model;
    if (self == NULL || key == 0u || key > (uint64_t)self->count) return UINT32_MAX;
    return (uint32_t)(key - 1u);
}

static LnvResult lnv_skill_model_subscribe(LnvListModel *model,
                                           LnvListModelChangedFn fn,
                                           void *user,
                                           uint64_t *out_token)
{
    LnvSkillTrackModel *self = (LnvSkillTrackModel *)model;
    if (self == NULL || fn == NULL || out_token == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (self->on_changed != NULL) return LNV_ERR_LIMIT_EXCEEDED; /* one observer is enough here */
    self->on_changed = fn;
    self->changed_user = user;
    self->next_token += 1u;
    self->token = self->next_token;
    *out_token = self->token;
    return LNV_OK;
}

static void lnv_skill_model_unsubscribe(LnvListModel *model, uint64_t token)
{
    LnvSkillTrackModel *self = (LnvSkillTrackModel *)model;
    if (self == NULL || token == 0u || token != self->token) return;
    self->on_changed = NULL;
    self->changed_user = NULL;
    self->token = 0u;
}

static const LnvListModelVtbl k_lnv_skill_model_vtbl = {
    .size = (uint32_t)sizeof(LnvListModelVtbl),
    .count = lnv_skill_model_count,
    .item_key = lnv_skill_model_item_key,
    .item_view_type = lnv_skill_model_item_view_type,
    .index_of_key = lnv_skill_model_index_of_key,
    .subscribe = lnv_skill_model_subscribe,
    .unsubscribe = lnv_skill_model_unsubscribe
};

LnvResult lnv_skill_track_model_init(LnvSkillTrackModel *model)
{
    uint32_t i;
    if (model == NULL) return LNV_ERR_INVALID_ARGUMENT;

    memset(model, 0, sizeof(*model));
    model->base.vtbl = &k_lnv_skill_model_vtbl;
    model->count = LNV_SKILL_ROW_COUNT;

    for (i = 0u; i < LNV_SKILL_ROW_COUNT; ++i) {
        int n = snprintf(model->titles[i], (size_t)LNV_SKILL_TITLE_CAP,
                         "Track %04u", (unsigned)(i + 1u));
        if (n < 0) return LNV_ERR_INVALID_DATA;
    }
    return LNV_OK;
}

/* ----------------------------------------------------------- LnvListViewDelegate */

static LnvResult lnv_skill_create_row(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out_node)
{
    LnvNode text = {0u};
    LnvResult r;

    LNV_UNUSED(user);
    if (ui == NULL || out_node == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (view_type != LNV_SKILL_VIEW_TYPE) return LNV_ERR_UNSUPPORTED;

    r = lnv_node_create(ui, LNV_WIDGET_TEXT, &text);
    if (r != LNV_OK) return r;

    r = lnv_node_set_length(ui, text, LNV_PROP_WIDTH, lnv_length(100.0f, LNV_UNIT_PERCENT));
    if (r != LNV_OK) goto fail;
    r = lnv_node_set_length(ui, text, LNV_PROP_HEIGHT, lnv_length_dp(36.0f));
    if (r != LNV_OK) goto fail;
    r = lnv_node_set_string(ui, text, LNV_PROP_TEXT, "");
    if (r != LNV_OK) goto fail;

    *out_node = text;
    return LNV_OK;

fail:
    lnv_node_destroy(ui, text);
    return r;
}

static void lnv_skill_bind_row(LnvUi *ui,
                               LnvNode item_node,
                               const LnvListModel *model,
                               uint32_t index,
                               void *user)
{
    const LnvSkillTrackModel *self = (const LnvSkillTrackModel *)model;
    LnvResult r;

    LNV_UNUSED(user);
    if (self == NULL || index >= self->count) return;

    /* Void callback: a stale row handle can only be reported, not propagated. */
    r = lnv_node_set_string(ui, item_node, LNV_PROP_TEXT, self->titles[index]);
    if (r != LNV_OK) {
        fprintf(stderr, "bind_item(row %u) lnv_node_set_string failed: %d\n",
                (unsigned)index, (int)r);
    }
}

static void lnv_skill_unbind_row(LnvUi *ui, LnvNode item_node, void *user)
{
    LnvResult r;
    LNV_UNUSED(user);
    r = lnv_node_set_string(ui, item_node, LNV_PROP_TEXT, "");
    if (r != LNV_OK) {
        fprintf(stderr, "unbind_item lnv_node_set_string failed: %d\n", (int)r);
    }
}

/* --------------------------------------------------------------------- attach */

LnvResult lnv_skill_attach_track_list(LnvUi *ui, LnvNode list_node, LnvSkillTrackModel *model)
{
    LnvListViewDelegate d = lnv_list_view_delegate_default();
    LnvResult r;

    if (ui == NULL || model == NULL || list_node.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    if (model->base.vtbl != &k_lnv_skill_model_vtbl) return LNV_ERR_PRECONDITION;

    d.create_item = lnv_skill_create_row;
    d.bind_item = lnv_skill_bind_row;
    d.unbind_item = lnv_skill_unbind_row;
    d.user = model;

    r = lnv_list_view_set_delegate(ui, list_node, &d);
    if (r != LNV_OK) {
        fprintf(stderr, "lnv_list_view_set_delegate failed: %d\n", (int)r);
        return r;
    }

    r = lnv_list_view_set_model(ui, list_node, &model->base);
    if (r != LNV_OK) {
        fprintf(stderr, "lnv_list_view_set_model failed: %d\n", (int)r);
        return r;
    }
    return LNV_OK;
}
