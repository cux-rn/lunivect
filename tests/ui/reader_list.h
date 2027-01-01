/*
 * Lunivect UI tests - internal: a list of "row 1", "row 2" and so on for the tests of what a screen reader finds (RFC-0059).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_TESTS_UI_READER_LIST_H
#define LUNIVECT_TESTS_UI_READER_LIST_H

#include "lnv_test.h"
#include "lunivect/ui.h"
#include "lunivect/ui_widgets.h"

#include <stdio.h>
#include <string.h>

typedef struct RdModel {
    LnvListModel base;
    uint32_t key[300];
    char mark[300];                     /* "": more of what a cell of that row says */
    uint32_t count;
    LnvListModelChangedFn fn;
    void *user;
} RdModel;

static uint32_t rm_count(const LnvListModel *m) { return ((const RdModel *)m)->count; }
static uint64_t rm_key(const LnvListModel *m, uint32_t i) { return ((const RdModel *)m)->key[i]; }
static uint32_t rm_index(const LnvListModel *m, uint64_t key)
{
    const RdModel *r = (const RdModel *)m;
    uint32_t i;
    for (i = 0u; i < r->count && r->key[i] != key; ++i) { }
    return i < r->count ? i : LNV_LIST_NO_INDEX;
}
static LnvResult rm_subscribe(LnvListModel *m, LnvListModelChangedFn fn, void *user, uint64_t *token)
{
    ((RdModel *)m)->fn = fn;
    ((RdModel *)m)->user = user;
    *token = 1u;
    return LNV_OK;
}
static void rm_unsubscribe(LnvListModel *m, uint64_t token)
{
    LNV_UNUSED(token);
    ((RdModel *)m)->fn = NULL;
}
static const LnvListModelVtbl k_rm = {sizeof(LnvListModelVtbl), rm_count, rm_key, NULL, rm_index, rm_subscribe, rm_unsubscribe};

static LnvResult rl_create(LnvUi *ui, uint32_t type, void *user, LnvNode *out)
{
    LnvNode text = {0u};
    LnvResult r = lnv_node_create(ui, LNV_WIDGET_ROW, out);
    LNV_UNUSED(type);
    LNV_UNUSED(user);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_TEXT, &text);
    return r == LNV_OK ? lnv_node_append(ui, *out, text) : r;
}
static void rl_bind(LnvUi *ui, LnvNode row, const LnvListModel *m, uint32_t index, void *user)
{
    char text[32];
    LNV_UNUSED(user);
    (void)snprintf(text, sizeof(text), "row %u", (unsigned)((const RdModel *)m)->key[index]);
    (void)lnv_node_set_string(ui, lnv_node_first_child(ui, row), LNV_PROP_TEXT, text);
}

/* `list` gets `count` rows of 40 DIP, and is 200 by 200. */
static void rd_fill(LnvUi *ui, LnvNode list, RdModel *m, uint32_t count)
{
    LnvListViewDelegate del = lnv_list_view_delegate_default();
    uint32_t i;
    memset(m, 0, sizeof(*m));
    m->base.vtbl = &k_rm;
    m->count = count;
    for (i = 0u; i < count; ++i) m->key[i] = i + 1u;
    del.create_item = rl_create;
    del.bind_item = rl_bind;
    LNV_CHECK_OK(lnv_node_set_length(ui, list, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, list, LNV_PROP_HEIGHT, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_float(ui, list, LNV_PROP_ITEM_EXTENT, 40.0f));
    LNV_CHECK_OK(lnv_list_view_set_delegate(ui, list, &del));
    LNV_CHECK_OK(lnv_list_view_set_model(ui, list, &m->base));
}

#endif /* LUNIVECT_TESTS_UI_READER_LIST_H */
