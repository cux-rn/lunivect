/*
 * Lunivect UI tests - the application changes and destroys the views from inside what they call (KI-2048).
 * SPDX-License-Identifier: MIT
 *
 * The rows, the models, the delegates and the handlers belong to the application, and a function of a view calls them at any
 * time. They do here what they like: destroy the view, its parent, other rows, or give the view something else.
 */
#include "lnv_test.h"
#include "lunivect/ui_drag.h"
#include "lunivect/ui_pro.h"
#include "lunivect/ui_workbench.h"
#include "ui_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ==== An allocator that shows the use of freed memory ======================================== */

/* What has been freed is filled and kept for a while: reading a pointer there goes wrong at once, and writing there is found when
 * its turn comes. A sanitizer does that better, so that nothing is kept for it. */
#if defined(__SANITIZE_ADDRESS__)
#define RE_SANITIZED 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define RE_SANITIZED 1
#endif
#endif
#if defined(RE_SANITIZED)
void __asan_poison_memory_region(void const volatile *addr, size_t size);
void __asan_unpoison_memory_region(void const volatile *addr, size_t size);
#endif
#define RE_KEPT 2048u
#define RE_FILL 0xDDu

typedef struct ReFreed_ {
    unsigned char *ptr;
    size_t size;
    size_t align;
} ReFreed_;

typedef struct ReHeap_ {
    int64_t live;
    uint32_t fail_at; /* the allocation from now on that fails, 0: none */
    bool for_good;    /* and all after that one, too: */
    bool dry;
    uint32_t next;
    bool written;
    ReFreed_ kept[RE_KEPT];
} ReHeap_;

static ReHeap_ re_heap_;

static void re_really_free_(ReFreed_ *k)
{
    const LnvAllocator *a = lnv_default_allocator();
    if (k->ptr == NULL) return;
    /* Each byte is the one before it: one call, because a loop over all of them takes most of the time in a debug build. */
    if (k->size > 0u && (k->ptr[0] != RE_FILL || memcmp(k->ptr, k->ptr + 1, k->size - 1u) != 0)) re_heap_.written = true;
    a->free(a->user, k->ptr, k->size, k->align);
    k->ptr = NULL;
}

static void *re_alloc_(void *user, size_t size, size_t align)
{
    const LnvAllocator *a = lnv_default_allocator();
    void *p;
    LNV_UNUSED(user);
    if (re_heap_.fail_at != 0u && --re_heap_.fail_at == 0u) {
        re_heap_.dry = re_heap_.for_good;
        return NULL;
    }
    if (re_heap_.dry) return NULL;
    p = a->alloc(a->user, size, align);
    if (p != NULL) re_heap_.live++;
    return p;
}

static void re_free_(void *user, void *ptr, size_t size, size_t align)
{
#if defined(RE_SANITIZED)
    const LnvAllocator *a = lnv_default_allocator();
#endif
    LNV_UNUSED(user);
    if (ptr == NULL) return;
    re_heap_.live--;
#if defined(RE_SANITIZED)
    a->free(a->user, ptr, size, align);
#else
    {
        ReFreed_ *k = &re_heap_.kept[re_heap_.next % RE_KEPT];
        re_heap_.next++;
        re_really_free_(k);
        memset(ptr, (int)RE_FILL, size);
        k->ptr = (unsigned char *)ptr;
        k->size = size;
        k->align = align;
    }
#endif
}

static void *re_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    void *p = re_alloc_(user, new_size, align);
    if (p == NULL) return NULL;
    if (ptr != NULL) {
        memcpy(p, ptr, old_size < new_size ? old_size : new_size);
        re_free_(user, ptr, old_size, align);
    }
    return p;
}

/* ==== The application ======================================================================== */

/* A history has the views, or the other widgets that call the application: with all at once, two of them would seldom meet. */
enum {
    V_LIST, V_TILES, V_HEIGHTS, V_TREE, V_TABLE, V_GRID, V_COMBO, V_EDIT, V_DOCK, V_OTHERS,
    V_TEXT = V_OTHERS, V_SPIN, V_RICH, V_TOAST, V_PALETTE, V_MENU_BAR, V_TOOL_BAR, V_STATUS, V_DIALOG, V_MENU, V_COUNT
};
#define RE_COMMANDS 4u
#define RE_BOXES 2u
#define RE_CELLS 64u
#define RE_SUBS 32u
#define RE_MODELS 2u

typedef struct ReModel_ {
    LnvListModel list;
    LnvTreeModel tree;
    LnvListModelChangedFn lf[RE_SUBS];
    LnvTreeModelChangedFn tf[RE_SUBS];
    void *lu[RE_SUBS];
    void *tu[RE_SUBS];
    uint32_t count;
    uint32_t first_key;
    bool used;
    bool gone; /* the application has freed it: nobody may ask it any more */
} ReModel_;

typedef struct ReWorld_ {
    LnvAllocator alloc;
    LnvContext *ctx;
    LnvUi *ui;
    ReModel_ model[RE_MODELS];
    LnvPropertySource source;
    uint32_t source_count;
    LnvNode box[RE_BOXES];
    LnvNode view[V_COUNT];
    uint32_t first_view, end_view; /* those of this history */
    LnvMenuModel *menus;
    LnvCommand command[RE_COMMANDS];
    LnvPaletteProviderId provider;
    LnvNode cell[RE_CELLS];
    uint32_t next_cell;
    uint32_t next_panel;
    LnvWidgetClassId cell_class;
    LnvPropId tag;
    int64_t now;
    uint64_t seed;
    uint32_t depth;
    uint32_t budget;    /* so that it ends */
    uint32_t odds;      /* the application does something one time in so many */
    uint32_t acts;
    int inside;         /* the function of a view that is running, V_COUNT: none */
    uint32_t armed;     /* the call from now on in which the application does `hurt`, 0: none */
    uint32_t hurt;
    uint32_t target;    /* the view that it is done to */
    bool tell;          /* the model changes when a row is filled the next time */
    uint32_t moves;     /* what is done to `beside` when a row is filled the next time, 0: nothing */
    LnvNode beside[2];  /* before and after the view */
    bool goodbye;       /* re_goodbye_ in the next unsubscribe */
    bool refuses;       /* the delegate makes no row of the type 1 */
    bool restless;      /* the tree model says each time it is asked that it has changed */
    bool circle;        /* the first child of the node 30 is the node 3 again */
    uint32_t primary;   /* what the last SELECTION_CHANGE of a list said */
    uint32_t clears;    /* what happens to the selection when the list asks for the key of the row 2 (re_clear_) */
    uint32_t finds;     /* the search for a key from now on in which the application sets another model, 0: none */
    uint32_t found_row; /* and selects this row of it, LNV_LIST_NO_INDEX: none */
    bool strict;        /* nobody may ask the tree model for a node that it has not */
    uint32_t dragged;   /* how often a list was asked whether rows may be dropped */
    uint32_t dropped;   /* and how often they were */
    bool log;
} ReWorld_;

static ReWorld_ re_;
static bool re_drags_; /* in the next worlds the rows of the lists and of the table can be moved */
static uint32_t re_calls_[V_COUNT + 1u]; /* how often the application was called while a function of this view was running */
static uint32_t re_gone_[V_COUNT + 1u];  /* how often the view went then */

static uint32_t re_rnd_(uint32_t n)
{
    re_.seed ^= re_.seed << 13;
    re_.seed ^= re_.seed >> 7;
    re_.seed ^= re_.seed << 17;
    return (uint32_t)((re_.seed >> 11) % n);
}

static void re_act_(void);
static void re_hurt_(void);
static void re_goodbye_(void);

/* The library is here in the code of the application. */
static void re_called_(void)
{
    if (re_.ui != NULL && re_.ui->callback_depth == 0u && !re_.ui->ui_destroying) { /* lnv_ui_update would run in here */
        LNV_CHECK(re_.ui->callback_depth > 0u);
    }
    re_calls_[re_.inside]++;
    if (re_.armed != 0u && --re_.armed == 0u) {
        re_.depth++;
        re_hurt_();
        re_.depth--;
        return;
    }
    if (re_.budget == 0u || re_.depth > 2u || re_rnd_(re_.odds) != 0u) return;
    re_.budget--;
    re_.depth++;
    re_act_();
    re_.depth--;
}

static void re_unsubscribed_(void)
{
    if (!re_.goodbye) {
        re_called_();
        return;
    }
    re_.goodbye = false;
    re_goodbye_();
}

static void re_tell_(ReModel_ *w, LnvListChangeKind kind, uint32_t index, uint32_t count, uint32_t to);

static ReModel_ *re_of_list_(const LnvListModel *m)
{
    ReModel_ *w = (ReModel_ *)((char *)(uintptr_t)m - offsetof(ReModel_, list));
    LNV_CHECK(!w->gone);
    return w;
}

static ReModel_ *re_of_tree_(const LnvTreeModel *m)
{
    ReModel_ *w = (ReModel_ *)((char *)(uintptr_t)m - offsetof(ReModel_, tree));
    LNV_CHECK(!w->gone);
    return w;
}

/* The application frees the models that nobody listens to any more. */
static void re_free_models_(void)
{
    uint32_t i, k;
    for (i = 0u; i < RE_MODELS; ++i) {
        ReModel_ *w = &re_.model[i];
        bool heard = !w->used || w->gone;
        for (k = 0u; k < RE_SUBS; ++k) heard = heard || w->lf[k] != NULL || w->tf[k] != NULL;
        if (heard) continue;
        w->gone = true;
#if defined(RE_SANITIZED)
        __asan_poison_memory_region(&w->list, sizeof(w->list));
        __asan_poison_memory_region(&w->tree, sizeof(w->tree));
#endif
    }
}

static void re_unfree_models_(void)
{
#if defined(RE_SANITIZED)
    uint32_t i;
    for (i = 0u; i < RE_MODELS; ++i) {
        __asan_unpoison_memory_region(&re_.model[i].list, sizeof(re_.model[i].list));
        __asan_unpoison_memory_region(&re_.model[i].tree, sizeof(re_.model[i].tree));
    }
#endif
}

/* The answers are worked out before the application does what it likes, which may be to free the model. */
static uint32_t re_count_(const LnvListModel *m)
{
    const ReModel_ *w = re_of_list_(m);
    re_called_();
    return w->count;
}

static void re_clear_(void);

static uint64_t re_key_(const LnvListModel *m, uint32_t index)
{
    const ReModel_ *w = re_of_list_(m);
    if (re_.clears != 0u && index == 2u) re_clear_();
    re_called_();
    return (uint64_t)w->first_key + index + 1u;
}

static uint32_t re_view_type_(const LnvListModel *m, uint32_t index)
{
    (void)re_of_list_(m);
    re_called_();
    return index % 3u == 0u ? 1u : 0u;
}

static LnvResult re_set_model_(uint32_t v, uint32_t m);

static uint32_t re_index_of_key_(const LnvListModel *m, uint64_t key)
{
    const ReModel_ *w = re_of_list_(m);
    if (re_.finds != 0u && --re_.finds == 0u) {
        LNV_CHECK_OK(re_set_model_(re_.target, 1u));
        if (re_.found_row != LNV_LIST_NO_INDEX) {
            LNV_CHECK_OK(lnv_table_view_set_selected_row(re_.ui, re_.view[re_.target], re_.found_row, true));
        }
        re_free_models_();
    }
    re_called_();
    return key > w->first_key && key <= (uint64_t)w->first_key + w->count ? (uint32_t)(key - w->first_key - 1u) : LNV_LIST_NO_INDEX;
}

static LnvResult re_subscribe_(LnvListModel *m, LnvListModelChangedFn fn, void *user, uint64_t *out_token)
{
    ReModel_ *w = re_of_list_(m);
    uint32_t i;
    re_called_();
    for (i = 0u; i < RE_SUBS; ++i) {
        if (w->lf[i] != NULL) continue;
        w->lf[i] = fn;
        w->lu[i] = user;
        w->used = true;
        *out_token = (uint64_t)i + 1u;
        re_called_();
        return LNV_OK;
    }
    return LNV_ERR_LIMIT_EXCEEDED;
}

static void re_unsubscribe_(LnvListModel *m, uint64_t token)
{
    ReModel_ *w = re_of_list_(m);
    LNV_CHECK(token >= 1u && token <= RE_SUBS && w->lf[token - 1u] != NULL);
    w->lf[token - 1u] = NULL;
    re_unsubscribed_();
}

static const LnvListModelVtbl re_list_vtbl_ = {(uint32_t)sizeof(LnvListModelVtbl), re_count_, re_key_, re_view_type_,
                                               re_index_of_key_, re_subscribe_, re_unsubscribe_};

static void re_known_(const ReModel_ *w, uint64_t id)
{
    if (!re_.strict || id == LNV_TREE_ROOT_ID) return;
    while (id >= 30u && (id / 10u) % 3u == 0u) id /= 10u; /* a child, of a child */
    LNV_CHECK(id > w->first_key && id <= (uint64_t)w->first_key + w->count);
}

static bool re_has_children_(const LnvTreeModel *m, uint64_t id)
{
    re_known_(re_of_tree_(m), id);
    re_called_();
    return id == LNV_TREE_ROOT_ID || (id < 100000u && id % 3u == 0u);
}

static uint32_t re_child_count_(const LnvTreeModel *m, uint64_t id)
{
    const ReModel_ *w = re_of_tree_(m);
    re_known_(w, id);
    re_called_();
    if (re_.restless) re_tell_(&re_.model[0], LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
    return id == LNV_TREE_ROOT_ID ? w->count : id < 100000u && id % 3u == 0u ? 2u : 0u;
}

static uint64_t re_child_id_(const LnvTreeModel *m, uint64_t id, uint32_t index)
{
    const ReModel_ *w = re_of_tree_(m);
    re_called_();
    if (re_.circle && id == 30u && index == 0u) return 3u;
    return id == LNV_TREE_ROOT_ID ? (uint64_t)w->first_key + index + 1u : id * 10u + index;
}

static uint32_t re_tree_view_type_(const LnvTreeModel *m, uint64_t id)
{
    re_known_(re_of_tree_(m), id);
    re_called_();
    return id % 2u == 0u ? 1u : 0u;
}

static LnvResult re_tree_subscribe_(LnvTreeModel *m, LnvTreeModelChangedFn fn, void *user, uint64_t *out_token)
{
    ReModel_ *w = re_of_tree_(m);
    uint32_t i;
    re_called_();
    for (i = 0u; i < RE_SUBS; ++i) {
        if (w->tf[i] != NULL) continue;
        w->tf[i] = fn;
        w->tu[i] = user;
        w->used = true;
        *out_token = (uint64_t)i + 1u;
        re_called_();
        return LNV_OK;
    }
    return LNV_ERR_LIMIT_EXCEEDED;
}

static void re_tree_unsubscribe_(LnvTreeModel *m, uint64_t token)
{
    ReModel_ *w = re_of_tree_(m);
    LNV_CHECK(token >= 1u && token <= RE_SUBS && w->tf[token - 1u] != NULL);
    w->tf[token - 1u] = NULL;
    re_unsubscribed_();
}

static const LnvTreeModelVtbl re_tree_vtbl_ = {(uint32_t)sizeof(LnvTreeModelVtbl), re_child_count_, re_child_id_, re_has_children_,
                                               re_tree_view_type_, re_tree_subscribe_, re_tree_unsubscribe_};

static uint32_t re_source_count_(const LnvPropertySource *s)
{
    LNV_UNUSED(s);
    re_called_();
    return re_.source_count;
}

static LnvResult re_describe_(const LnvPropertySource *s, uint32_t index, LnvPropertyEntry *out)
{
    static const char *const names[] = {"alpha", "beta", "gamma", "delta", "epsilon", "zeta"};
    static const char *const groups[] = {"one", "two"};
    static const LnvValueType types[] = {LNV_VALUE_FLOAT, LNV_VALUE_BOOL, LNV_VALUE_STRING, LNV_VALUE_INT32};
    LNV_UNUSED(s);
    re_called_();
    if (index >= re_.source_count) return LNV_ERR_NOT_FOUND;
    *out = lnv_property_entry_default();
    out->id = index + 1u;
    out->name_utf8 = names[index % 6u];
    out->group_utf8 = groups[index % 2u];
    out->type = types[index % 4u];
    out->max_value = 100.0f;
    return LNV_OK;
}

static LnvResult re_get_value_(const LnvPropertySource *s, uint32_t id, LnvValue *out)
{
    LNV_UNUSED(s);
    re_called_();
    memset(out, 0, sizeof(*out));
    switch ((id - 1u) % 4u) {
    case 0u: *out = lnv_value_float(1.0f); break;
    case 1u: out->type = LNV_VALUE_BOOL; break;
    case 2u:
        out->type = LNV_VALUE_STRING;
        out->u.str.ptr = "text";
        out->u.str.len = 4u;
        break;
    default: out->type = LNV_VALUE_INT32; break;
    }
    return LNV_OK;
}

static LnvResult re_set_value_(LnvPropertySource *s, uint32_t id, const LnvValue *v)
{
    LNV_UNUSED(s);
    LNV_UNUSED(id);
    LNV_UNUSED(v);
    re_called_();
    return LNV_OK;
}

static const LnvPropertySourceVtbl re_source_vtbl_ = {(uint32_t)sizeof(LnvPropertySourceVtbl), re_source_count_, re_describe_,
                                                      re_get_value_, re_set_value_};

static LnvResult re_format_(void *user, const LnvListModel *m, uint32_t index, LnvStrBuf *out)
{
    LNV_UNUSED(user);
    LNV_UNUSED(m);
    re_called_();
    return lnv_strbuf_appendf(out, "row %u", (unsigned)index);
}

/* ---- A cell of the application -------------------------------------------------------------- */

static void re_cell_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    LNV_UNUSED(prop);
    if (self->ui == re_.ui) re_called_();
}

static LnvResult re_new_cell_(LnvUi *ui, LnvNode *out)
{
    LnvResult r = lnv_node_create(ui, re_.cell_class, out);
    if (r != LNV_OK) return r;
    (void)lnv_node_set_bool(ui, *out, LNV_PROP_FOCUSABLE, true);
    (void)lnv_node_set_length(ui, *out, LNV_PROP_HEIGHT, lnv_length_dp(14.0f));
    if (!lnv_node_is_valid(ui, *out)) return LNV_ERR_STALE_HANDLE;
    re_.cell[re_.next_cell++ % RE_CELLS] = *out;
    return LNV_OK;
}

static LnvResult re_create_(LnvUi *ui, uint32_t type, void *user, LnvNode *out)
{
    LnvResult r;
    LNV_UNUSED(user);
    if (re_.refuses && type == 1u) return LNV_ERR_LIMIT_EXCEEDED;
    r = re_new_cell_(ui, out);
    re_called_();
    if (r == LNV_OK && !lnv_node_is_valid(ui, *out)) return LNV_ERR_STALE_HANDLE;
    return r;
}

enum { M_NONE, M_HEIGHT, M_ALIGN, M_DESTROY, M_REMOVE, M_COUNT };

static void re_move_(LnvUi *ui)
{
    const uint32_t how = re_.moves;
    uint32_t i;
    re_.moves = M_NONE;
    LNV_CHECK(ui->layout_phase != 0u); /* what it is here for */
    for (i = 0u; i < 2u; ++i) {
        const LnvNode n = re_.beside[i];
        if (how == M_HEIGHT) LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_HEIGHT, lnv_length_dp(50.0f)));
        else if (how == M_ALIGN) LNV_CHECK_OK(lnv_node_set_enum(ui, n, LNV_PROP_H_ALIGN, 3u));
        else if (how == M_DESTROY) lnv_node_destroy(ui, n);
        else LNV_CHECK_OK(lnv_node_detach(ui, n));
    }
}

static void re_fill_(LnvUi *ui, LnvNode n, float v)
{
    if (re_.moves != M_NONE) re_move_(ui); /* and nothing else, so that this is all that is left */
    else (void)lnv_node_set_float(ui, n, re_.tag, v);
    re_called_();
}

static LnvResult rc_remove_(LnvUi *ui, LnvNode n);

static void re_bind_item_(LnvUi *ui, LnvNode n, const LnvListModel *m, uint32_t index, void *user)
{
    LNV_UNUSED(m);
    LNV_UNUSED(user);
    if (re_.tell) {
        re_.tell = false;
        (void)rc_remove_(ui, n);
    }
    re_fill_(ui, n, (float)index);
}

static void re_unbind_item_(LnvUi *ui, LnvNode n, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(n);
    LNV_UNUSED(user);
    re_called_();
}

static void re_bind_node_(LnvUi *ui, LnvNode n, const LnvTreeModel *m, uint64_t id, uint32_t depth, bool open, bool more, void *user)
{
    re_known_(re_of_tree_(m), id);
    LNV_UNUSED(depth);
    LNV_UNUSED(open);
    LNV_UNUSED(more);
    LNV_UNUSED(user);
    re_fill_(ui, n, (float)(id % 1000u));
}

static void re_unbind_node_(LnvUi *ui, LnvNode n, uint64_t id, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(n);
    LNV_UNUSED(id);
    LNV_UNUSED(user);
    re_called_();
}

static void re_bind_cell_(LnvUi *ui, LnvNode n, const LnvListModel *m, uint32_t row, uint32_t column, void *user)
{
    LNV_UNUSED(m);
    LNV_UNUSED(user);
    re_fill_(ui, n, (float)(row * 10u + column));
}

static void re_unbind_cell_(LnvUi *ui, LnvNode n, uint32_t column, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(n);
    LNV_UNUSED(column);
    LNV_UNUSED(user);
    re_called_();
}

static void re_on_command_(LnvUi *ui, LnvCommand command, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(command);
    LNV_UNUSED(user);
    re_called_();
}

static void re_on_command_change_(LnvUi *ui, LnvCommand command, LnvCommandChangeFlags what, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(command);
    LNV_UNUSED(what);
    LNV_UNUSED(user);
    re_called_();
}

static void re_on_link_(void *user, LnvUi *ui, LnvNode node, uint64_t link)
{
    LNV_UNUSED(user);
    LNV_UNUSED(ui);
    LNV_UNUSED(node);
    LNV_UNUSED(link);
    re_called_();
}

static void re_query_(void *user, LnvPaletteQuery *query)
{
    LnvPaletteItem item;
    LNV_UNUSED(user);
    re_called_();
    memset(&item, 0, sizeof(item));
    item.item_id = 7u;
    item.label_utf8 = "an item";
    item.enabled = true;
    (void)lnv_command_palette_submit_results(re_.ui, re_.view[V_PALETTE], query, &item, 1u, true, NULL);
    re_called_();
}

static void re_execute_(void *user, uint64_t item)
{
    LNV_UNUSED(user);
    LNV_UNUSED(item);
    re_called_();
}

static void re_moved_(void *user, const LnvListChange *c)
{
    ReModel_ *w = (ReModel_ *)user;
    re_tell_(w, c->kind, c->index, c->count, c->to_index);
}

/* The rows change places, step by step, and after each step the application does what it likes. */
static void re_drop_(const LnvDropEventArgs *a)
{
    static uint32_t order[256];
    ReModel_ *w = NULL;
    uint32_t i, k;
    for (i = 0u; i < RE_MODELS; ++i) {
        for (k = 0u; k < RE_SUBS; ++k) {
            if (re_.model[i].lf[k] != NULL) w = &re_.model[i];
        }
    }
    re_.dropped++;
    LNV_CHECK(a->items->ui == re_.ui);
    LNV_CHECK(a->items->range_count > 0u);
    LNV_CHECK_EQ_INT(a->type[0], '\0');
    if (w == NULL || w->count > 256u || a->place.index > w->count) return; /* it has changed the model itself since */
    (void)lnv_list_move_items(order, sizeof(order[0]), w->count, a->items->ranges, a->items->range_count, a->place.index, re_moved_,
                              w, NULL);
}

static void re_on_event_(LnvUi *ui, LnvUiEvent *event, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(user);
    if (event->type == LNV_UI_EVENT_DRAG_OVER) re_.dragged++;
    if (event->type == LNV_UI_EVENT_DROP) {
        re_called_(); /* before it does what was asked for, and after that */
        re_drop_((const LnvDropEventArgs *)event->args);
    }
    if (event->type == LNV_UI_EVENT_SELECTION_CHANGE && event->args != NULL) {
        re_.primary = ((const LnvListSelectionEventArgs *)event->args)->primary_index;
    }
    re_called_();
}

/* ---- What it does --------------------------------------------------------------------------- */

static LnvResult re_set_columns_(uint32_t v, uint32_t count)
{
    LnvTableColumnDesc c[5];
    uint32_t i;
    for (i = 0u; i < 5u; ++i) {
        c[i] = lnv_table_column_desc_default();
        c[i].column_id = i + 1u;
        c[i].title_utf8 = "Column";
        c[i].width_dip = 50.0f;
    }
    return lnv_table_view_set_columns(re_.ui, re_.view[v], c, count);
}

static LnvResult re_set_delegate_(uint32_t v, bool some)
{
    LnvListViewDelegate l = lnv_list_view_delegate_default();
    LnvTreeViewDelegate t = lnv_tree_view_delegate_default();
    LnvTableCellDelegate c = lnv_table_cell_delegate_default();
    l.create_item = re_create_;
    l.bind_item = re_bind_item_;
    l.unbind_item = re_unbind_item_;
    t.create_item = re_create_;
    t.bind_item = re_bind_node_;
    t.unbind_item = re_unbind_node_;
    c.create_cell = re_create_;
    c.bind_cell = re_bind_cell_;
    c.unbind_cell = re_unbind_cell_;
    if (v <= V_HEIGHTS) return lnv_list_view_set_delegate(re_.ui, re_.view[v], some ? &l : NULL);
    if (v == V_TREE) return lnv_tree_view_set_delegate(re_.ui, re_.view[v], some ? &t : NULL);
    if (v == V_TABLE) return lnv_table_view_set_delegate(re_.ui, re_.view[v], some ? &c : NULL);
    return LNV_OK;
}

static LnvResult re_set_model_(uint32_t v, uint32_t m)
{
    LnvListModel *l = m < RE_MODELS ? &re_.model[m].list : NULL;
    if (v <= V_HEIGHTS) return lnv_list_view_set_model(re_.ui, re_.view[v], l);
    if (v == V_TREE) return lnv_tree_view_set_model(re_.ui, re_.view[v], m < RE_MODELS ? &re_.model[m].tree : NULL);
    if (v == V_TABLE) return lnv_table_view_set_model(re_.ui, re_.view[v], l);
    if (v == V_GRID) return lnv_property_grid_set_source(re_.ui, re_.view[v], m < RE_MODELS ? &re_.source : NULL);
    if (v == V_COMBO || v == V_EDIT) return lnv_combo_box_set_model(re_.ui, re_.view[v], l, re_format_, NULL);
    if (v == V_MENU_BAR) return lnv_menu_bar_set_model(re_.ui, re_.view[v], m < RE_MODELS ? re_.menus : NULL);
    return LNV_OK;
}

static LnvResult re_add_panel_(uint32_t zone)
{
    LnvDockPanelDesc d = lnv_dock_panel_desc_default();
    LnvNode c = {0u};
    char id[24];
    LnvResult r = re_new_cell_(re_.ui, &c);
    if (r != LNV_OK) return r;
    (void)snprintf(id, sizeof(id), "p%u", (unsigned)(re_.next_panel++ % 6u));
    d.panel_id = id;
    d.content = c;
    r = lnv_dock_space_add_panel(re_.ui, re_.view[V_DOCK], &d, NULL, zone, 0.4f);
    if (r != LNV_OK) lnv_node_destroy(re_.ui, c);
    return r;
}

static void re_tell_(ReModel_ *w, LnvListChangeKind kind, uint32_t index, uint32_t count, uint32_t to)
{
    LnvListChange l;
    LnvTreeChange t;
    uint32_t i;
    memset(&l, 0, sizeof(l));
    memset(&t, 0, sizeof(t));
    l.kind = kind;
    l.index = t.index = index;
    l.count = t.count = count;
    l.to_index = to;
    t.kind = kind == LNV_LIST_CHANGE_INSERT ? LNV_TREE_CHANGE_CHILDREN_INSERT
             : kind == LNV_LIST_CHANGE_REMOVE ? LNV_TREE_CHANGE_CHILDREN_REMOVE
             : kind == LNV_LIST_CHANGE_UPDATE ? LNV_TREE_CHANGE_NODE_UPDATE : LNV_TREE_CHANGE_RESET;
    for (i = 0u; i < RE_SUBS; ++i) {
        if (w->lf[i] != NULL) w->lf[i](w->lu[i], &l);
        if (w->tf[i] != NULL) w->tf[i](w->tu[i], &t);
    }
}

static void re_change_model_(void)
{
    ReModel_ *w = &re_.model[re_rnd_(RE_MODELS)];
    const uint32_t n = 1u + re_rnd_(3u);
    uint32_t at;
    switch (re_rnd_(5u)) {
    case 0u:
        w->count = re_rnd_(30u);
        w->first_key = re_rnd_(4u);
        re_tell_(w, LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
        break;
    case 1u:
        at = re_rnd_(w->count + 1u);
        w->count += n;
        re_tell_(w, LNV_LIST_CHANGE_INSERT, at, n, 0u);
        break;
    case 2u:
        if (w->count <= n) break;
        at = re_rnd_(w->count - n + 1u);
        w->count -= n;
        re_tell_(w, LNV_LIST_CHANGE_REMOVE, at, n, 0u);
        break;
    case 3u:
        if (w->count <= n) break;
        re_tell_(w, LNV_LIST_CHANGE_MOVE, re_rnd_(w->count - n + 1u), n, re_rnd_(w->count - n + 1u));
        break;
    default:
        if (w->count <= n) break;
        re_tell_(w, LNV_LIST_CHANGE_UPDATE, re_rnd_(w->count - n + 1u), n, 0u);
        break;
    }
}

static const char *const re_command_names_[RE_COMMANDS] = {"a.one", "a.two", "a.three", "a.four"};

static void re_give_menus_(uint32_t count)
{
    LnvMenuModelItem items[3], tops[3];
    uint32_t i;
    memset(items, 0, sizeof(items));
    memset(tops, 0, sizeof(tops));
    for (i = 0u; i < 3u; ++i) {
        items[i].kind = LNV_MENU_MODEL_COMMAND;
        items[i].command_name = re_command_names_[i];
        tops[i].kind = LNV_MENU_MODEL_SUBMENU;
        tops[i].label_utf8 = "&Menu";
        tops[i].children = items;
        tops[i].child_count = 1u + i;
    }
    if (re_.menus == NULL) LNV_CHECK_OK(lnv_menu_model_create(re_.ctx, tops, count, &re_.menus));
    else LNV_CHECK_OK(lnv_menu_model_set_items(re_.menus, tops, count));
}

static LnvResult re_set_tools_(void)
{
    LnvToolBarItemDesc d[5];
    LnvNode c = {0u};
    LnvResult r;
    uint32_t i;
    memset(d, 0, sizeof(d));
    for (i = 0u; i < 5u; ++i) d[i].command_name = re_command_names_[i % RE_COMMANDS];
    r = re_new_cell_(re_.ui, &c);
    if (r != LNV_OK) return r;
    (void)lnv_node_set_length(re_.ui, c, LNV_PROP_WIDTH, lnv_length_dp(12.0f));
    i = re_rnd_(3u);
    d[i].kind = LNV_TOOLBAR_ITEM_CUSTOM;
    d[i].command_name = NULL;
    d[i].custom_node = c;
    r = lnv_tool_bar_set_items(re_.ui, re_.view[V_TOOL_BAR], d, 5u);
    if (r != LNV_OK) lnv_node_destroy(re_.ui, c);
    return r;
}

static LnvResult re_set_sections_(void)
{
    static const char *const ids[] = {"s0", "s1", "s2", "s3"};
    LnvStatusSectionDesc d[4];
    LnvNode c = {0u};
    LnvResult r;
    uint32_t i;
    memset(d, 0, sizeof(d));
    for (i = 0u; i < 4u; ++i) {
        d[i].section_id = ids[i];
        d[i].kind = i;
        d[i].text_utf8 = "text";
        d[i].visible = true;
    }
    r = re_new_cell_(re_.ui, &c);
    if (r != LNV_OK) return r;
    (void)lnv_node_set_length(re_.ui, c, LNV_PROP_WIDTH, lnv_length_dp(12.0f));
    d[1].command_name = re_command_names_[0];
    d[3].text_utf8 = NULL;
    d[3].custom_node = c;
    d[3].priority = 5; /* the last to go when there is no room */
    r = lnv_status_bar_set_sections(re_.ui, re_.view[V_STATUS], d, 4u);
    if (r != LNV_OK) lnv_node_destroy(re_.ui, c);
    return r;
}

static LnvResult re_set_spans_(void)
{
    LnvRichTextSpan s[3];
    uint32_t i;
    memset(s, 0, sizeof(s));
    for (i = 0u; i < 3u; ++i) {
        s[i].text_utf8 = "some text ";
        s[i].text_len = 10u;
        s[i].link_id = i;
    }
    return lnv_rich_text_set_spans(re_.ui, re_.view[V_RICH], s, re_rnd_(4u));
}

static void re_set_provider_(bool some)
{
    LnvPaletteProviderDesc d = lnv_palette_provider_desc_default();
    d.query = re_query_;
    d.execute = re_execute_;
    if (some) (void)lnv_command_palette_add_provider(re_.ui, re_.view[V_PALETTE], &d, &re_.provider);
    else lnv_command_palette_remove_provider(re_.ui, re_.view[V_PALETTE], re_.provider);
}

static void re_use_other_(uint32_t v)
{
    LnvUi *ui = re_.ui;
    const LnvNode n = re_.view[v];
    const LnvNode none = {0u};
    const uint32_t k = re_rnd_(8u);
    if (v == V_TEXT) {
        LnvTextRange r;
        r.start_byte = re_rnd_(4u);
        r.end_byte = r.start_byte + re_rnd_(4u);
        switch (k) {
        case 0u: (void)lnv_text_area_set_text(ui, n, "one\ntwo\nthree\nfour\nfive\nsix\nseven", 33u); break;
        case 1u: case 2u: (void)lnv_text_area_replace_range(ui, n, r, "xy\nz", re_rnd_(5u)); break;
        case 3u: (void)lnv_text_area_undo(ui, n); break;
        case 4u: (void)lnv_text_area_redo(ui, n); break;
        case 5u: (void)lnv_text_area_scroll_to_line(ui, n, re_rnd_(6u)); break;
        case 6u: (void)lnv_node_set_string(ui, n, LNV_PROP_TEXT, "a\nb"); break;
        default: (void)lnv_text_area_set_selection(ui, n, r); break;
        }
    } else if (v == V_SPIN) {
        if (k < 4u) (void)lnv_spin_box_set_value(ui, n, (double)re_rnd_(20u));
        else if (k < 6u) (void)lnv_spin_box_set_range(ui, n, 0.0, 1.0 + (double)re_rnd_(20u), 1.0, 0);
        else (void)lnv_node_set_float(ui, n, LNV_PROP_VALUE, (float)re_rnd_(20u));
    } else if (v == V_RICH) {
        if (k < 6u) (void)re_set_spans_();
        else (void)lnv_rich_text_set_link_callback(ui, n, re_on_link_, NULL);
    } else if (v == V_TOAST) {
        LnvToastDesc d = lnv_toast_desc_default();
        uint64_t id = 0u;
        d.message_utf8 = "message";
        d.action_label = re_rnd_(2u) == 0u ? "Undo" : NULL;
        d.severity = re_rnd_(4u);
        d.duration_ms = re_rnd_(40u);
        if (k < 5u) (void)lnv_toast_host_push(ui, n, &d, &id);
        else if (k < 7u) (void)lnv_toast_host_dismiss(ui, n, 1u + re_rnd_(8u));
        else (void)lnv_toast_host_clear(ui, n);
    } else if (v == V_PALETTE) {
        switch (k) {
        case 0u: case 1u: case 2u: (void)lnv_command_palette_open(ui, n, LNV_VIEWPORT_MAIN, re_rnd_(2u) == 0u ? "a" : NULL); break;
        case 3u: case 4u: (void)lnv_command_palette_close(ui, n); break;
        default: re_set_provider_(k != 5u); break;
        }
    } else if (v == V_MENU_BAR) {
        if (k < 3u) re_give_menus_(1u + re_rnd_(3u));
        else if (k < 6u) (void)lnv_menu_bar_set_model(ui, n, k == 3u ? NULL : re_.menus);
        else (void)lnv_ui_semantic_action_ex(ui, lnv_semantic_id_virtual(n, 1u + re_rnd_(3u)), LNV_SEM_ACTION_CLICK, NULL);
    } else if (v == V_TOOL_BAR) {
        if (k < 5u) (void)re_set_tools_();
        else (void)lnv_node_set_length(ui, n, LNV_PROP_WIDTH, lnv_length_dp((float)(20u + re_rnd_(200u))));
    } else if (v == V_STATUS) {
        if (k < 4u) (void)re_set_sections_();
        else if (k == 4u) (void)lnv_status_bar_set_text(ui, n, "s0", "other");
        else if (k == 5u) (void)lnv_status_bar_set_visible(ui, n, "s3", re_rnd_(2u) == 0u);
        else (void)lnv_node_set_length(ui, n, LNV_PROP_WIDTH, lnv_length_dp((float)(20u + re_rnd_(200u))));
    } else if (v == V_DIALOG) {
        if (k < 5u) (void)lnv_dialog_open(ui, n, re_.box[0]);
        else lnv_dialog_close(ui, n, 1);
    } else {
        if (k < 3u) (void)lnv_menu_open(ui, n, re_.box[0], LNV_POPUP_BELOW, lnv_vec2(0.0f, 0.0f));
        else if (k < 5u) (void)lnv_menu_open_context(ui, n, none, lnv_vec2(20.0f, 30.0f));
        else lnv_menu_close(ui, n);
    }
}

static void re_use_command_(void)
{
    const LnvCommand c = re_.command[re_rnd_(RE_COMMANDS)];
    switch (re_rnd_(4u)) {
    case 0u: lnv_ui_command_set_enabled(re_.ui, c, re_rnd_(3u) != 0u); break;
    case 1u: (void)lnv_ui_command_set_label(re_.ui, c, re_rnd_(2u) == 0u ? "Short" : "A much longer label"); break;
    case 2u: (void)lnv_ui_command_execute(re_.ui, c); break;
    default: (void)lnv_ui_command_set_checked(re_.ui, c, re_rnd_(2u) == 0u); break;
    }
}

/* What only one kind of view has */
static void re_use_view_(uint32_t v)
{
    LnvUi *ui = re_.ui;
    const LnvNode n = re_.view[v];
    uint32_t some[4], got = 0u, k = re_rnd_(8u);
    uint64_t ids[4], id = 0u;
    if (re_drags_ && v < V_OTHERS && re_rnd_(3u) == 0u) {
        const LnvUiDragDesc desc = lnv_ui_drag_desc_default();
        if (k < 4u) (void)lnv_ui_move_selected(ui, n, (int32_t)re_rnd_(5u) - 2);
        else if (k == 4u) (void)lnv_ui_cancel_drag(ui);
        else if (k == 5u) (void)lnv_ui_start_drag(ui, n, &desc);
        else if (k == 6u) (void)lnv_ui_drop_accept(ui, re_rnd_(2u) == 0u ? LNV_DRAG_ACTION_NONE : LNV_DRAG_ACTION_MOVE, NULL);
        else (void)lnv_node_set_bool(ui, n, LNV_PROP_CAN_REORDER, re_rnd_(4u) != 0u);
    } else if (v >= V_OTHERS) {
        re_use_other_(v);
    } else if (v <= V_HEIGHTS) {
        switch (k) {
        case 0u: case 1u: (void)lnv_list_view_scroll_to_index(ui, n, re_rnd_(40u), re_rnd_(4u), re_rnd_(2u) == 0u); break;
        case 2u: case 3u: some[0] = re_rnd_(20u); some[1] = re_rnd_(20u); (void)lnv_list_view_set_selection(ui, n, some, 1u + re_rnd_(2u)); break;
        case 4u: (void)lnv_list_view_clear_selection(ui, n); break;
        case 5u: (void)lnv_list_view_selected_indices(ui, n, some, 4u); break;
        case 6u: (void)lnv_list_view_is_selected(ui, n, re_rnd_(20u)); break;
        default: (void)lnv_list_view_focused_index(ui, n); break;
        }
    } else if (v == V_TREE) {
        const uint64_t node = re_rnd_(4u) == 0u ? 0u : re_rnd_(24u);
        switch (k) {
        case 0u: case 1u: (void)lnv_tree_view_expand(ui, n, 3u * (1u + re_rnd_(6u))); break;
        case 2u: (void)lnv_tree_view_collapse(ui, n, 3u * (1u + re_rnd_(6u))); break;
        case 3u: (void)lnv_tree_view_visible_count(ui, n, &got); break;
        case 4u: (void)lnv_tree_view_get_visible_node(ui, n, re_rnd_(20u), &id, NULL); break;
        case 5u: (void)lnv_tree_view_get_selected(ui, n, ids, 4u, &got); break;
        default: (void)lnv_tree_view_select_node(ui, n, node, re_rnd_(2u) == 0u); break;
        }
    } else if (v == V_TABLE) {
        LnvTableColumnState cs[2];
        switch (k) {
        case 0u: (void)re_set_columns_(v, re_rnd_(6u)); break;
        case 1u: (void)lnv_table_view_request_sort(ui, n, 1u + re_rnd_(4u), re_rnd_(3u), &id); break;
        case 2u: if (lnv_table_view_request_sort(ui, n, 1u, LNV_SORT_ASC, &id) == LNV_OK) (void)lnv_table_view_commit_sort(ui, n, id, 1u, LNV_SORT_ASC, NULL); break;
        case 3u: (void)lnv_table_view_get_selected_rows(ui, n, some, 4u, &got); break;
        case 4u:
            cs[0] = cs[1] = lnv_table_column_state_default();
            cs[0].column_id = 2u;
            cs[1].column_id = 1u;
            cs[0].width_dip = cs[1].width_dip = 70.0f;
            cs[0].hidden = re_rnd_(2u) == 0u;
            (void)lnv_table_view_set_column_states(ui, n, cs, 2u);
            break;
        default: (void)lnv_table_view_set_selected_row(ui, n, re_rnd_(20u), re_rnd_(2u) == 0u); break;
        }
    } else if (v == V_GRID) {
        LnvValue val = lnv_value_float((float)re_rnd_(9u));
        LnvPropertyEntry e;
        switch (k) {
        case 0u: re_.source_count = re_rnd_(12u); (void)lnv_property_grid_refresh(ui, n); break;
        case 1u: case 2u: (void)lnv_property_grid_toggle_group(ui, n, re_rnd_(2u) == 0u ? "one" : "two"); break;
        case 3u: case 4u: (void)lnv_property_grid_set_value(ui, n, 1u + 4u * re_rnd_(3u), &val); break;
        case 5u: (void)lnv_property_grid_get_visible_entry(ui, n, re_rnd_(10u), &e, NULL); break;
        case 6u: (void)lnv_property_grid_visible_count(ui, n, &got); break;
        default: (void)lnv_node_set_string(ui, n, LNV_PROP_FILTER_TEXT, re_rnd_(2u) == 0u ? "a" : ""); break;
        }
    } else if (v == V_COMBO || v == V_EDIT) {
        static const char *const items[] = {"row 1", "red", "a longer name that needs more room than the others"};
        switch (k) {
        case 0u: case 1u: (void)lnv_combo_box_set_open(ui, n, re_rnd_(3u) != 0u); break;
        case 2u: (void)lnv_combo_box_set_items(ui, n, items, re_rnd_(4u)); break;
        case 3u: (void)lnv_node_set_bool(ui, n, LNV_PROP_EDITABLE, re_rnd_(2u) == 0u); break;
        case 4u: (void)lnv_node_set_bool(ui, n, LNV_PROP_FILTERABLE, re_rnd_(2u) == 0u); break;
        case 5u: (void)lnv_node_set_string(ui, n, LNV_PROP_TEXT, items[re_rnd_(3u)]); break;
        default: (void)lnv_node_set_int(ui, n, LNV_PROP_SELECTED_INDEX, (int32_t)re_rnd_(12u) - 1); break;
        }
    } else {
        static const char *const panels[] = {"p0", "p1", "p2", "p3", "p4", "p5"};
        const char *p = panels[re_rnd_(6u)];
        switch (k) {
        case 0u: case 1u: case 2u: (void)re_add_panel_(re_rnd_(5u)); break;
        case 3u: (void)lnv_dock_space_remove_panel(ui, n, p); break;
        case 4u: (void)lnv_dock_space_activate_panel(ui, n, p); break;
        case 5u: (void)lnv_dock_space_dock_panel(ui, n, p, panels[re_rnd_(6u)], re_rnd_(5u), 0.5f); break;
        case 6u: {
            LnvStrBuf sb;
            lnv_strbuf_init(&sb, &re_.alloc);
            if (lnv_dock_space_save_layout(ui, n, &sb) == LNV_OK) (void)lnv_dock_space_load_layout(ui, n, lnv_strbuf_cstr(&sb), sb.len);
            lnv_strbuf_destroy(&sb);
            break;
        }
        default: (void)lnv_dock_space_panel_count(ui, n, &got); break;
        }
    }
}

static void re_act_(void)
{
    LnvUi *ui = re_.ui;
    const int inside = re_.inside;
    const bool same = inside < V_COUNT && re_rnd_(3u) == 0u; /* what is going on: that is where it hurts */
    const uint32_t v = same ? (uint32_t)inside : re_.first_view + re_rnd_(re_.end_view - re_.first_view);
    const uint32_t k = same && re_rnd_(3u) == 0u ? 0u : re_rnd_(24u);
    const LnvNode view = re_.view[v], cell = re_.cell[re_rnd_(RE_CELLS)], box = re_.box[re_rnd_(RE_BOXES)];
    re_.acts++;
    if (re_.log) printf("%*s action %u, view %u\n", (int)re_.depth * 2, "", (unsigned)k, (unsigned)v);
    if (re_.inside == V_COUNT) re_.inside = (int)v;
    switch (k) {
    case 0u: lnv_node_destroy(ui, view); break;
    case 1u: re_use_view_(v); (void)lnv_node_focus(ui, view, LNV_FOCUS_TAB); break;
    case 2u: if (re_rnd_(3u) == 0u) lnv_node_destroy(ui, box); break;
    case 3u: lnv_node_destroy(ui, cell); break;
    case 4u: case 5u: if (v < V_OTHERS) re_change_model_(); else re_use_command_(); break;
    case 6u: case 7u: (void)re_set_model_(v, re_rnd_(RE_MODELS + 1u)); break;
    case 8u: (void)re_set_delegate_(v, re_rnd_(4u) != 0u); break;
    case 9u: (void)lnv_node_append(ui, box, view); break;
    case 10u: lnv_node_detach(ui, view); break;
    case 11u: { /* the view, one of its children (its own buttons and fields as well), or any cell */
        LnvNode n = re_rnd_(3u) == 0u ? cell : view;
        uint32_t i;
        if (n.id == view.id) {
            const uint32_t at = re_rnd_(5u);
            for (i = 0u; i < at && n.id != 0u; ++i) n = i == 0u ? lnv_node_first_child(ui, n) : lnv_node_next_sibling(ui, n);
            if (at > 0u && n.id != 0u) { /* the application may listen to what the view has made for itself */
                static const LnvUiEventType events[] = {LNV_UI_EVENT_FOCUS_LOST, LNV_UI_EVENT_FOCUS_GAINED,
                                                        LNV_UI_EVENT_PROPERTY_CHANGED, LNV_UI_EVENT_CHANGE};
                (void)lnv_node_on(ui, n, events[re_rnd_(4u)], LNV_HANDLER_HANDLED_TOO, re_on_event_, NULL, NULL);
                (void)lnv_node_on(ui, n, LNV_UI_EVENT_FOCUS_LOST, LNV_HANDLER_HANDLED_TOO, re_on_event_, NULL, NULL);
            }
        }
        (void)lnv_node_focus(ui, n, LNV_FOCUS_TAB);
        break;
    }
    case 12u: (void)lnv_node_set_enum(ui, re_rnd_(4u) == 0u ? box : view, LNV_PROP_VISIBILITY, re_rnd_(3u)); break;
    case 13u: (void)lnv_node_set_length(ui, view, LNV_PROP_HEIGHT, lnv_length_dp((float)(20u + re_rnd_(100u)))); break;
    case 14u: (void)lnv_node_set_float(ui, cell, re_.tag, (float)re_rnd_(100u)); break;
    default: re_use_view_(v); break;
    }
    if (re_.depth > 0u && inside < V_COUNT && !lnv_node_is_valid(ui, re_.view[inside])) re_gone_[inside]++;
    re_.inside = inside;
}

/* ==== The world ============================================================================== */

static LnvResult re_step_(int64_t ms)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    re_.now += ms * LNV_NS_PER_MS;
    fi.width = 420.0f;
    fi.height = 900.0f;
    fi.content_scale = 1.0f;
    fi.time_ns = re_.now;
    LNV_CHECK_OK(lnv_ui_begin_frame(re_.ui, &fi));
    return lnv_ui_update(re_.ui);
}

/* The application moves rows of this view when that is asked for. */
static void re_can_move_(LnvUi *ui, LnvNode n)
{
    static const LnvUiEventType events[] = {LNV_UI_EVENT_DRAG_PREPARE, LNV_UI_EVENT_DRAG_OVER, LNV_UI_EVENT_DRAG_LEAVE,
                                            LNV_UI_EVENT_DROP, LNV_UI_EVENT_DRAG_FINISH};
    size_t k;
    LNV_CHECK_OK(lnv_node_set_bool(ui, n, LNV_PROP_CAN_REORDER, true));
    for (k = 0u; k < sizeof(events) / sizeof(events[0]); ++k) {
        LNV_CHECK_OK(lnv_node_on(ui, n, events[k], LNV_HANDLER_HANDLED_TOO, re_on_event_, NULL, NULL));
    }
}

static void re_open_view_(uint32_t v)
{
    static const LnvWidgetClassId kinds[V_COUNT] = {LNV_WIDGET_LIST_VIEW, LNV_WIDGET_LIST_VIEW, LNV_WIDGET_LIST_VIEW,
                                                    LNV_WIDGET_TREE_VIEW, LNV_WIDGET_TABLE_VIEW, LNV_WIDGET_PROPERTY_GRID,
                                                    LNV_WIDGET_COMBO_BOX, LNV_WIDGET_COMBO_BOX, LNV_WIDGET_DOCK_SPACE,
                                                    LNV_WIDGET_TEXT_AREA, LNV_WIDGET_SPIN_BOX, LNV_WIDGET_RICH_TEXT,
                                                    LNV_WIDGET_TOAST, LNV_WIDGET_COMMAND_PALETTE, LNV_WIDGET_MENU_BAR,
                                                    LNV_WIDGET_TOOL_BAR, LNV_WIDGET_STATUS_BAR, LNV_WIDGET_DIALOG, LNV_WIDGET_MENU};
    static const LnvUiEventType events[] = {LNV_UI_EVENT_SELECTION_CHANGE, LNV_UI_EVENT_SCROLL, LNV_UI_EVENT_SORT_REQUEST,
                                            LNV_UI_EVENT_COLUMN_STATE_CHANGE, LNV_UI_EVENT_FOCUS_LOST, LNV_UI_EVENT_FOCUS_GAINED,
                                            LNV_UI_EVENT_CHANGE, LNV_UI_EVENT_VALUE_CHANGED, LNV_UI_EVENT_PROPERTY_CHANGED,
                                            LNV_UI_EVENT_VALUE_COMMITTED, LNV_UI_EVENT_PROPERTY_CHANGE, LNV_UI_EVENT_CLOSE,
                                            LNV_UI_EVENT_POPUP_CLOSED, LNV_UI_EVENT_TOAST_ACTION, LNV_UI_EVENT_LAYOUT_CHANGE,
                                            LNV_UI_EVENT_ACTIVE_PANEL_CHANGE, LNV_UI_EVENT_ITEM_ACTIVATE};
    LnvUi *ui = re_.ui;
    LnvNode n = {0u};
    size_t k;
    LNV_CHECK_OK(lnv_node_create(ui, kinds[v], &n));
    re_.view[v] = n;
    for (k = 0u; k < sizeof(events) / sizeof(events[0]); ++k) {
        LNV_CHECK_OK(lnv_node_on(ui, n, events[k], LNV_HANDLER_HANDLED_TOO, re_on_event_, NULL, NULL));
    }
    if (v == V_DIALOG || v == V_MENU || v == V_PALETTE) { /* these are opened, and have no parent */
        LnvNode c = {0u};
        if (v == V_PALETTE) re_set_provider_(true);
        else if (v == V_DIALOG) LNV_CHECK_OK(re_new_cell_(ui, &c));
        else LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_MENU_ITEM, &c));
        if (c.id != 0u) LNV_CHECK_OK(lnv_node_append(ui, n, c));
        return;
    }
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_HEIGHT, lnv_length_dp(v == V_COMBO || v == V_EDIT ? 28.0f : 90.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    if (v == V_LIST || v == V_TILES || v == V_TREE) LNV_CHECK_OK(lnv_node_set_float(ui, n, LNV_PROP_ITEM_EXTENT, 18.0f));
    if (v == V_TILES) LNV_CHECK_OK(lnv_node_set_float(ui, n, LNV_PROP_MIN_TILE_EXTENT, 50.0f));
    if (v == V_EDIT) LNV_CHECK_OK(lnv_node_set_bool(ui, n, LNV_PROP_EDITABLE, true));
    if (v <= V_TABLE) LNV_CHECK_OK(lnv_node_set_enum(ui, n, LNV_PROP_SELECTION_MODE, 2u));
    if (re_drags_ && v <= V_TABLE && v != V_TREE) re_can_move_(ui, n);
    LNV_CHECK_OK(lnv_node_append(ui, re_.box[v % RE_BOXES], n));
    if (v == V_TABLE) LNV_CHECK_OK(re_set_columns_(v, 3u));
    LNV_CHECK_OK(re_set_delegate_(v, true));
    LNV_CHECK_OK(re_set_model_(v, 0u));
    if (v == V_DOCK) {
        LNV_CHECK_OK(re_add_panel_(LNV_DOCK_DROP_CENTER));
        LNV_CHECK_OK(re_add_panel_(LNV_DOCK_DROP_CENTER));
    }
    if (v == V_TOOL_BAR) LNV_CHECK_OK(re_set_tools_());
    if (v == V_STATUS) LNV_CHECK_OK(re_set_sections_());
    if (v == V_RICH) LNV_CHECK_OK(re_set_spans_());
}

/* What has gone comes again; the application is quiet meanwhile. */
static void re_mend_(void)
{
    const uint32_t budget = re_.budget;
    uint32_t i;
    re_.budget = 0u;
    for (i = 0u; i < RE_BOXES; ++i) {
        if (lnv_node_is_valid(re_.ui, re_.box[i])) continue;
        LNV_CHECK_OK(lnv_node_create(re_.ui, LNV_WIDGET_COLUMN, &re_.box[i]));
        LNV_CHECK_OK(lnv_node_append(re_.ui, lnv_ui_root(re_.ui), re_.box[i]));
        /* side by side, or the pointer would only find what is in the second one */
        LNV_CHECK_OK(lnv_node_set_length(re_.ui, re_.box[i], LNV_PROP_WIDTH, lnv_length_dp(210.0f)));
        LNV_CHECK_OK(lnv_node_set_enum(re_.ui, re_.box[i], LNV_PROP_H_ALIGN, i == 0u ? LNV_PROP_H_ALIGN_START : LNV_PROP_H_ALIGN_END));
    }
    for (i = re_.first_view; i < re_.end_view; ++i) {
        if (!lnv_node_is_valid(re_.ui, re_.view[i])) re_open_view_(i);
    }
    re_.budget = budget;
}

static LnvLogSink re_sink_;
static uint32_t re_warnings_;

static void re_on_log_(void *user, const LnvLogRecord *rec)
{
    LNV_UNUSED(user);
    if (rec->level == LNV_LOG_WARN) re_warnings_++;
}

/* The next worlds are made in the same UI: most of the time goes into creating one with all its classes. */
static bool re_shared_;

static bool re_open_(uint64_t seed, uint32_t first_view, uint32_t end_view)
{
    static LnvWidgetCallbacks cb;
    static ReWorld_ was;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvWidgetClassDesc d;
    LnvPropertyDesc p;
    LnvCommandListenerId listener;
    uint32_t i;
    const bool again = re_shared_ && re_.ui != NULL;
    re_unfree_models_(); /* a test that failed may have left them so */
    was = re_;
    memset(&re_, 0, sizeof(re_));
    re_.log = was.log;
    re_.seed = 0x9E3779B97F4A7C15ull * (seed + 1u);
    re_.first_view = first_view;
    re_.end_view = end_view;
    re_.odds = 6u;
    re_.inside = V_COUNT;
    re_.source.vtbl = &re_source_vtbl_;
    re_.source_count = 8u;
    for (i = 0u; i < RE_MODELS; ++i) {
        re_.model[i].list.vtbl = &re_list_vtbl_;
        re_.model[i].tree.vtbl = &re_tree_vtbl_;
        re_.model[i].count = 12u + 6u * i;
    }
    re_.alloc = lnv_allocator_init();
    re_.alloc.alloc = re_alloc_;
    re_.alloc.realloc = re_realloc_;
    re_.alloc.free = re_free_;
    if (again) {
        re_.ctx = was.ctx;
        re_.ui = was.ui;
        re_.menus = was.menus;
        re_.cell_class = was.cell_class;
        re_.tag = was.tag;
        re_.now = was.now;
        for (i = 0u; i < RE_COMMANDS; ++i) re_.command[i] = was.command[i];
        re_give_menus_(3u);
        re_mend_();
        LNV_CHECK_OK(re_step_(16));
        return !lnv_test_current_failed();
    }
    re_heap_.live = 0;
    re_heap_.written = false;
    re_heap_.fail_at = 0u;
    re_heap_.for_good = re_heap_.dry = false;
    cd.allocator = &re_.alloc;
    re_warnings_ = 0u;
    re_sink_ = lnv_log_sink_init();
    re_sink_.write = re_on_log_;
    re_sink_.min_level = LNV_LOG_WARN;
    cd.log = &re_sink_;
    LNV_CHECK_OK(lnv_context_create(&cd, &re_.ctx));
    LNV_CHECK_OK(lnv_ui_create(re_.ctx, NULL, &re_.ui));
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(re_.ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO));
    if (re_drags_) LNV_CHECK_OK(lnv_ui_enable_drag_drop(re_.ui, NULL));
    memset(&p, 0, sizeof(p));
    p.name = "reTag";
    p.type = LNV_VALUE_FLOAT;
    p.flags = LNV_PROP_AFFECTS_MEASURE;
    p.default_value = lnv_value_float(0.0f);
    p.min_value = -INFINITY;
    p.max_value = INFINITY;
    cb = lnv_widget_callbacks_init();
    cb.property_changed = re_cell_changed_;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.name = "ReCell";
    d.base = "Column";
    d.callbacks = &cb;
    d.content = LNV_CONTENT_MULTIPLE;
    d.properties = &p;
    d.property_count = 1u;
    LNV_CHECK_OK(lnv_ui_register_widget(re_.ui, &d, &re_.cell_class));
    LNV_CHECK_OK(lnv_ui_find_property(re_.ui, "reTag", &re_.tag));
    for (i = 0u; i < RE_COMMANDS; ++i) {
        LnvCommandDesc c = lnv_command_desc_default();
        c.name = re_command_names_[i];
        c.label = "Command";
        c.execute = re_on_command_;
        c.checkable = i == 0u;
        LNV_CHECK_OK(lnv_ui_command_create(re_.ui, &c, &re_.command[i]));
    }
    LNV_CHECK_OK(lnv_ui_command_add_listener(re_.ui, re_on_command_change_, NULL, &listener));
    re_give_menus_(3u);
    re_mend_();
    LNV_CHECK_OK(re_step_(16));
    return !lnv_test_current_failed();
}

/* Everything goes but the UI, and nothing is left over in that. */
static void re_empty_(void)
{
    uint32_t i, k;
    if (re_drags_) { /* the button is up in the next world */
        LnvEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_POINTER_UP;
        ev.u.pointer.button = LNV_BUTTON_LEFT;
        LNV_CHECK_OK(lnv_ui_cancel_drag(re_.ui));
        LNV_CHECK_OK(lnv_ui_push_event(re_.ui, &ev));
    }
    for (i = 0u; i < V_COUNT; ++i) {
        if (lnv_node_is_valid(re_.ui, re_.view[i])) lnv_node_destroy(re_.ui, re_.view[i]);
    }
    for (i = 0u; i < RE_BOXES; ++i) {
        if (lnv_node_is_valid(re_.ui, re_.box[i])) lnv_node_destroy(re_.ui, re_.box[i]);
    }
    for (i = 0u; i < RE_CELLS; ++i) { /* those that the application has made and given to nobody */
        if (lnv_node_is_valid(re_.ui, re_.cell[i])) lnv_node_destroy(re_.ui, re_.cell[i]);
    }
    LNV_CHECK_OK(lnv_ui_set_theme(re_.ui, NULL));
    LNV_CHECK_OK(re_step_(16));
    LNV_CHECK_OK(re_step_(300));
    re_unfree_models_();
    LNV_CHECK_EQ_U64(re_.ui->popups.count, 0u);
    LNV_CHECK_EQ_U64(lnv_handle_table_count(&re_.ui->nodes), 1u); /* the root */
    for (i = 0u; i < RE_MODELS; ++i) {
        for (k = 0u; k < RE_SUBS; ++k) LNV_CHECK(re_.model[i].lf[k] == NULL && re_.model[i].tf[k] == NULL);
    }
}

static void re_close_(void)
{
    uint32_t i, k;
    if (re_shared_) {
        re_empty_();
        return;
    }
    lnv_ui_destroy(re_.ui);
    re_unfree_models_();
    re_.ui = NULL;
    lnv_menu_model_destroy(re_.menus);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(re_.ctx), 0u);
    lnv_context_destroy(re_.ctx);
    for (i = 0u; i < RE_KEPT; ++i) re_really_free_(&re_heap_.kept[i]);
    LNV_CHECK_EQ_INT((int)re_heap_.live, 0);
    LNV_CHECK(!re_heap_.written);
    for (i = 0u; i < RE_MODELS; ++i) {
        for (k = 0u; k < RE_SUBS; ++k) LNV_CHECK(re_.model[i].lf[k] == NULL && re_.model[i].tf[k] == NULL);
    }
}

/* ==== Tests ================================================================================== */

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996) /* getenv */
#endif
static uint32_t re_env_(const char *name, uint32_t otherwise)
{
    const char *s = getenv(name);
    return s != NULL ? (uint32_t)strtoul(s, NULL, 10) : otherwise;
}
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

/* The random histories. `LNV_REENTRY_ROUNDS`, `LNV_REENTRY_FIRST` and `LNV_REENTRY_LOG` are for longer runs by hand. */
static void re_histories_(void)
{
    const uint32_t rounds = re_env_("LNV_REENTRY_ROUNDS", 120u), first = re_env_("LNV_REENTRY_FIRST", 0u);
    uint32_t t, k, acts = 0u, dragged = 0u, dropped = 0u;
    memset(re_calls_, 0, sizeof(re_calls_));
    memset(re_gone_, 0, sizeof(re_gone_));
    re_.log = re_env_("LNV_REENTRY_LOG", 0u) != 0u;
    for (t = first; t < first + rounds; ++t) {
        const bool others = t % 3u == 2u && !re_drags_;
        LNV_REQUIRE(others ? re_open_(t, V_OTHERS, V_COUNT) : re_open_(t, 0u, V_OTHERS));
        if (others) re_.odds = 2u; /* these call the application less */
        for (k = 0u; k < 16u && !lnv_test_current_failed(); ++k) {
            uint32_t j;
            re_.budget = 10u;
            for (j = 1u + re_rnd_(3u); j > 0u; --j) re_act_();
            if (re_rnd_(3u) == 0u) {
                LnvEvent ev;
                memset(&ev, 0, sizeof(ev));
                ev.type = re_rnd_(2u) == 0u ? LNV_EVENT_POINTER_DOWN : LNV_EVENT_POINTER_UP;
                if (re_drags_ && re_rnd_(3u) != 0u) ev.type = LNV_EVENT_POINTER_MOVE;
                ev.u.pointer.x = (float)re_rnd_(200u);
                ev.u.pointer.y = (float)re_rnd_(600u);
                ev.u.pointer.button = LNV_BUTTON_LEFT;
                (void)lnv_ui_push_event(re_.ui, &ev);
            }
            if (re_rnd_(3u) == 0u) {
                static const LnvKey keys[] = {LNV_KEY_DOWN, LNV_KEY_UP, LNV_KEY_RIGHT, LNV_KEY_LEFT, LNV_KEY_END, LNV_KEY_RETURN, LNV_KEY_ESCAPE};
                LnvEvent ev;
                memset(&ev, 0, sizeof(ev));
                ev.type = LNV_EVENT_KEY_DOWN;
                ev.u.key.key = keys[re_rnd_(7u)];
                if (re_drags_ && re_rnd_(2u) == 0u) ev.u.key.mods = LNV_MOD_ALT;
                (void)lnv_ui_push_event(re_.ui, &ev);
            }
            LNV_CHECK_OK(re_step_(16));
            LNV_CHECK_EQ_U64(re_.ui->callback_depth, 0u);
            LNV_CHECK_EQ_U64(re_.ui->in_layout_depth, 0u);
            LNV_CHECK_EQ_U64(re_.ui->deferred_destroys.count, 0u);
            LNV_CHECK(!re_heap_.written);
            re_mend_();
        }
        acts += re_.acts;
        dragged += re_.dragged;
        dropped += re_.dropped;
        re_.budget = 4u;
        re_close_();
        if (lnv_test_current_failed()) {
            printf("  history %u, step %u\n", (unsigned)t, (unsigned)k);
            return;
        }
    }
    if (rounds != 120u) {
        printf("  %u histories, %u actions, rows dragged %u times, dropped %u times\n", (unsigned)rounds, (unsigned)acts,
               (unsigned)dragged, (unsigned)dropped);
    } else if (re_drags_) {
        LNV_CHECK(dropped >= 10u); /* 27 on the average */
    }
    for (k = 0u; k < (uint32_t)V_COUNT && rounds != 120u; ++k) {
        printf("  view %u: %u calls from its functions, gone in %u\n", (unsigned)k, (unsigned)re_calls_[k], (unsigned)re_gone_[k]);
    }
}

static void test_reentry_random(void) { re_histories_(); }

/* The rows can be moved, and are, by every way there is. */
static void test_reentry_random_moves(void)
{
    re_drags_ = true;
    re_histories_();
    re_drags_ = false;
}

/* ---- Every call of every function ------------------------------------------------------------ */

enum { H_VIEW, H_PARENT, H_NO_MODEL, H_MODEL, H_NO_DELEGATE, H_CHANGE, H_MOVE, H_INSERT, H_REMOVE, H_THEME, H_CELLS, H_AGAIN, H_OTHER, H_COUNT };

typedef struct ReCall_ {
    uint32_t view;
    const char *name;
    LnvResult (*fn)(LnvUi *ui, LnvNode n);
    void (*before)(LnvUi *ui, LnvNode n); /* or NULL */
    bool own; /* the call keeps the result of its work although the view is gone; the others say LNV_ERR_STALE_HANDLE */
} ReCall_;

static const ReCall_ *re_call_;
static bool re_acts_; /* the call is an action of a screen reader, which looks at the node first and then acts on what is there */
static bool re_acts_on_row_;           /* on a row of a list, a tree or a table: it says when the view has gone in it */
static uint32_t re_said_gone_[V_COUNT]; /* how often it has said so */

static void re_hurt_(void)
{
    LnvUi *ui = re_.ui;
    const LnvNode view = re_.view[re_.target];
    ReModel_ *w = &re_.model[0];
    uint32_t i;
    switch (re_.hurt) {
    case H_VIEW: lnv_node_destroy(ui, view); break;
    case H_PARENT: lnv_node_destroy(ui, re_.box[re_.target % RE_BOXES]); break;
    case H_NO_MODEL: if (re_set_model_(re_.target, RE_MODELS) == LNV_OK) re_free_models_(); break;
    case H_MODEL: if (re_set_model_(re_.target, 1u) == LNV_OK) re_free_models_(); break;
    case H_NO_DELEGATE: (void)re_set_delegate_(re_.target, false); break;
    case H_CHANGE:
        w->count = 3u;
        w->first_key = 5u;
        re_.source_count = 2u;
        re_tell_(w, LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
        if (re_.target == V_GRID) (void)lnv_property_grid_refresh(ui, view);
        if (re_.target == V_MENU_BAR) re_give_menus_(1u);
        break;
    case H_MOVE: re_tell_(w, LNV_LIST_CHANGE_MOVE, 0u, 1u, w->count - 1u); break;
    case H_INSERT:
        w->count += 3u;
        re_tell_(w, LNV_LIST_CHANGE_INSERT, 1u, 3u, 0u);
        break;
    case H_REMOVE:
        w->count -= 3u;
        re_tell_(w, LNV_LIST_CHANGE_REMOVE, 0u, 3u, 0u);
        break;
    case H_THEME: /* the UI and the view get others several times, and nobody but the UI holds them */
        for (i = 0u; i < 6u; ++i) {
            LnvTheme *th = NULL;
            LNV_CHECK_OK(lnv_theme_create_builtin(re_.ctx, i % 2u == 0u ? LNV_BUILTIN_THEME_DARK : LNV_BUILTIN_THEME_LIGHT, NULL, &th));
            (void)(i < 3u ? lnv_ui_set_theme(ui, th) : lnv_node_set_theme(ui, view, i < 5u ? th : NULL));
            lnv_theme_release(th);
        }
        break;
    case H_CELLS:
        for (i = 0u; i < RE_CELLS; ++i) lnv_node_destroy(ui, re_.cell[i]);
        break;
    case H_AGAIN: if (re_call_ != NULL) (void)re_call_->fn(ui, view); break;
    default: { /* something else that changes the same view */
        const uint32_t some[] = {0u, 2u, 4u, 6u, 8u, 10u};
        const char *const items[] = {"red", "blue"};
        bool open = false;
        if (re_drags_) {
            const LnvUiDragDesc desc = lnv_ui_drag_desc_default();
            (void)lnv_ui_cancel_drag(ui);
            (void)lnv_ui_start_drag(ui, view, &desc);
        }
        if (re_.target <= V_HEIGHTS) {
            (void)lnv_list_view_set_selection(ui, view, some, 6u);
        } else if (re_.target == V_TREE) {
            (void)lnv_tree_view_is_expanded(ui, view, 3u, &open);
            (void)(open ? lnv_tree_view_collapse(ui, view, 3u) : lnv_tree_view_expand(ui, view, 3u));
        } else if (re_.target == V_TABLE) {
            (void)re_set_columns_(V_TABLE, 2u);
            (void)lnv_table_view_set_selected_row(ui, view, 6u, false);
        } else if (re_.target == V_GRID) {
            (void)lnv_property_grid_toggle_group(ui, view, "two");
        } else if (re_.target == V_COMBO || re_.target == V_EDIT) {
            (void)lnv_combo_box_set_items(ui, view, items, 2u);
            (void)lnv_node_set_bool(ui, view, LNV_PROP_EDITABLE, re_.target == V_COMBO);
        } else if (re_.target == V_DOCK) {
            (void)lnv_dock_space_remove_panel(ui, view, "p0");
        } else if (re_.target == V_TOAST) {
            (void)lnv_toast_host_clear(ui, view);
        }
        break;
    }
    }
}

static void re_listen_(LnvUi *ui, LnvNode n)
{
    LNV_CHECK_OK(lnv_node_on(ui, n, LNV_UI_EVENT_FOCUS_LOST, 0u, re_on_event_, NULL, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, n, LNV_UI_EVENT_PROPERTY_CHANGED, 0u, re_on_event_, NULL, NULL));
}

/* The focus is in the view, on one of its children, and the application listens there. */
static void rb_child_(LnvUi *ui, LnvNode n)
{
    LnvNode c = lnv_node_first_child(ui, n);
    while (c.id != 0u && lnv_node_focus(ui, c, LNV_FOCUS_TAB) != LNV_OK) c = lnv_node_next_sibling(ui, c);
    LNV_CHECK(c.id != 0u);
    if (c.id != 0u) re_listen_(ui, c);
}

static void rb_focus_(LnvUi *ui, LnvNode n) { (void)lnv_node_focus(ui, n, LNV_FOCUS_TAB); }

/* The focus is elsewhere, on a node that listens */
static void rb_outside_(LnvUi *ui, LnvNode n)
{
    LnvNode c = {0u};
    LNV_UNUSED(n);
    LNV_CHECK_OK(re_new_cell_(ui, &c));
    LNV_CHECK_OK(lnv_node_append(ui, re_.box[1u - re_.target % RE_BOXES], c));
    LNV_CHECK_OK(re_step_(16));
    LNV_CHECK_OK(lnv_node_focus(ui, c, LNV_FOCUS_TAB));
    re_listen_(ui, c);
}

static LnvResult rc_set_model_(LnvUi *ui, LnvNode n) { LNV_UNUSED(ui); LNV_UNUSED(n); return re_set_model_(re_.target, 1u); }
static LnvResult rc_no_model_(LnvUi *ui, LnvNode n) { LNV_UNUSED(ui); LNV_UNUSED(n); return re_set_model_(re_.target, RE_MODELS); }
static LnvResult rc_set_delegate_(LnvUi *ui, LnvNode n) { LNV_UNUSED(ui); LNV_UNUSED(n); return re_set_delegate_(re_.target, true); }

static LnvResult rc_change_(LnvUi *ui, LnvNode n)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(n);
    re_.model[0].count = 9u;
    re_.model[0].first_key = 2u;
    re_tell_(&re_.model[0], LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
    return LNV_OK;
}

static LnvResult rc_insert_(LnvUi *ui, LnvNode n)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(n);
    re_.model[0].count += 2u;
    re_tell_(&re_.model[0], LNV_LIST_CHANGE_INSERT, 1u, 2u, 0u);
    return LNV_OK;
}

static LnvResult rc_remove_(LnvUi *ui, LnvNode n)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(n);
    if (re_.model[0].count < 3u) return LNV_OK;
    re_.model[0].count -= 2u;
    re_tell_(&re_.model[0], LNV_LIST_CHANGE_REMOVE, 1u, 2u, 0u);
    return LNV_OK;
}

static LnvResult rc_touch_(LnvUi *ui, LnvNode n)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(n);
    re_tell_(&re_.model[0], LNV_LIST_CHANGE_UPDATE, 1u, 3u, 0u);
    return LNV_OK;
}

static LnvResult rc_update_(LnvUi *ui, LnvNode n)
{
    LNV_UNUSED(n);
    return lnv_ui_update(ui);
}

static LnvResult rc_list_scroll_(LnvUi *ui, LnvNode n) { return lnv_list_view_scroll_to_index(ui, n, 11u, 0u, false); }
static LnvResult rc_list_select_(LnvUi *ui, LnvNode n) { const uint32_t s[2] = {1u, 3u}; return lnv_list_view_set_selection(ui, n, s, 2u); }
static LnvResult rc_list_clear_(LnvUi *ui, LnvNode n) { return lnv_list_view_clear_selection(ui, n); }
static void rb_list_selected_(LnvUi *ui, LnvNode n) { (void)rc_list_select_(ui, n); }
static void rb_list_told_(LnvUi *ui, LnvNode n) /* the list has been told of a change while it was busy */
{
    (void)rc_list_select_(ui, n);
    (void)re_set_delegate_(re_.target, true);
    re_.tell = true;
    LNV_CHECK_OK(re_step_(16));
    LNV_CHECK(!re_.tell);
}

static LnvResult rc_tree_expand_(LnvUi *ui, LnvNode n) { return lnv_tree_view_expand(ui, n, 3u); }
static LnvResult rc_tree_collapse_(LnvUi *ui, LnvNode n) { return lnv_tree_view_collapse(ui, n, 3u); }
static void rb_tree_open_(LnvUi *ui, LnvNode n) { (void)lnv_tree_view_expand(ui, n, 3u); LNV_CHECK_OK(re_step_(16)); (void)lnv_tree_view_select_node(ui, n, 30u, false); }
static LnvResult rc_tree_select_(LnvUi *ui, LnvNode n) { return lnv_tree_view_select_node(ui, n, 5u, false); }
static LnvResult rc_tree_count_(LnvUi *ui, LnvNode n) { uint32_t c = 0u; return lnv_tree_view_visible_count(ui, n, &c); }
static LnvResult rc_tree_node_(LnvUi *ui, LnvNode n) { uint64_t id = 0u; return lnv_tree_view_get_visible_node(ui, n, 1u, &id, NULL); }
static void rb_tree_dirty_(LnvUi *ui, LnvNode n) { (void)rc_change_(ui, n); }
static LnvResult rc_table_columns_(LnvUi *ui, LnvNode n) { LNV_UNUSED(ui); LNV_UNUSED(n); return re_set_columns_(V_TABLE, 4u); }
static LnvResult rc_table_select_(LnvUi *ui, LnvNode n) { return lnv_table_view_set_selected_row(ui, n, 4u, false); }
static LnvResult rc_table_rows_(LnvUi *ui, LnvNode n) { uint32_t s[4], c = 0u; return lnv_table_view_get_selected_rows(ui, n, s, 4u, &c); }
static void rb_table_selected_(LnvUi *ui, LnvNode n) { (void)rc_table_select_(ui, n); (void)lnv_table_view_set_selected_row(ui, n, 1u, false); (void)lnv_table_view_set_selected_row(ui, n, 7u, false); }
static LnvResult rc_table_sort_(LnvUi *ui, LnvNode n) { uint64_t id = 0u; return lnv_table_view_request_sort(ui, n, 1u, LNV_SORT_ASC, &id); }
static uint64_t re_sort_;
static void rb_table_sorting_(LnvUi *ui, LnvNode n) { (void)lnv_table_view_set_selected_row(ui, n, 4u, false); (void)lnv_table_view_request_sort(ui, n, 1u, LNV_SORT_ASC, &re_sort_); }
static LnvResult rc_table_commit_(LnvUi *ui, LnvNode n)
{
    bool committed = false;
    const bool first = ui->callback_depth == 0u;
    const LnvResult r = lnv_table_view_commit_sort(ui, n, re_sort_, 1u, LNV_SORT_ASC, &committed);
    if (first && r == LNV_OK && re_.model[0].lf[0] == NULL) LNV_CHECK(!committed); /* these rows are nobody's any more */
    return r;
}

static LnvResult rc_table_states_(LnvUi *ui, LnvNode n)
{
    LnvTableColumnState cs[2];
    cs[0] = cs[1] = lnv_table_column_state_default();
    cs[0].column_id = 2u;
    cs[1].column_id = 1u;
    cs[0].width_dip = cs[1].width_dip = 70.0f;
    return lnv_table_view_set_column_states(ui, n, cs, 2u);
}

static LnvResult rc_grid_refresh_(LnvUi *ui, LnvNode n) { return lnv_property_grid_refresh(ui, n); }
static LnvResult rc_grid_toggle_(LnvUi *ui, LnvNode n) { return lnv_property_grid_toggle_group(ui, n, "one"); }
static LnvResult rc_grid_value_(LnvUi *ui, LnvNode n) { const LnvValue v = lnv_value_float(3.0f); return lnv_property_grid_set_value(ui, n, 1u, &v); }
static LnvResult rc_grid_count_(LnvUi *ui, LnvNode n) { uint32_t c = 0u; return lnv_property_grid_visible_count(ui, n, &c); }
static LnvResult rc_grid_entry_(LnvUi *ui, LnvNode n) { LnvPropertyEntry e; return lnv_property_grid_get_visible_entry(ui, n, 1u, &e, NULL); }
static void rb_grid_filter_(LnvUi *ui, LnvNode n) { LNV_CHECK_OK(lnv_node_set_string(ui, n, LNV_PROP_FILTER_TEXT, "a")); }
static LnvResult rc_combo_open_(LnvUi *ui, LnvNode n) { return lnv_combo_box_set_open(ui, n, true); }
static LnvResult rc_combo_close_(LnvUi *ui, LnvNode n) { return lnv_combo_box_set_open(ui, n, false); }
static void rb_combo_open_(LnvUi *ui, LnvNode n) { (void)lnv_combo_box_set_open(ui, n, true); LNV_CHECK_OK(re_step_(16)); }
static LnvResult rc_combo_items_(LnvUi *ui, LnvNode n) { const char *const items[] = {"red", "blue"}; return lnv_combo_box_set_items(ui, n, items, 2u); }
static LnvResult rc_dock_add_(LnvUi *ui, LnvNode n) { LNV_UNUSED(ui); LNV_UNUSED(n); return re_add_panel_(LNV_DOCK_DROP_LEFT); }
static LnvResult rc_dock_remove_(LnvUi *ui, LnvNode n) { return lnv_dock_space_remove_panel(ui, n, "p1"); }
static LnvResult rc_dock_activate_(LnvUi *ui, LnvNode n) { return lnv_dock_space_activate_panel(ui, n, "p0"); }
static LnvResult rc_dock_move_(LnvUi *ui, LnvNode n) { return lnv_dock_space_dock_panel(ui, n, "p1", "p0", LNV_DOCK_DROP_LEFT, 0.5f); }

static LnvResult rc_dock_layout_(LnvUi *ui, LnvNode n)
{
    LnvStrBuf sb;
    LnvResult r;
    lnv_strbuf_init(&sb, &re_.alloc);
    r = lnv_dock_space_save_layout(ui, n, &sb);
    if (r == LNV_OK) r = lnv_dock_space_load_layout(ui, n, lnv_strbuf_cstr(&sb), sb.len);
    lnv_strbuf_destroy(&sb);
    return r;
}

static LnvResult rc_toast_push_(LnvUi *ui, LnvNode n)
{
    LnvToastDesc d = lnv_toast_desc_default();
    uint64_t id = 0u;
    d.message_utf8 = "message";
    d.action_label = "Undo";
    return lnv_toast_host_push(ui, n, &d, &id);
}

static void rb_toast_(LnvUi *ui, LnvNode n)
{
    (void)lnv_node_set_int(ui, n, LNV_PROP_MAX_VISIBLE, 2);
    LNV_CHECK_OK(rc_toast_push_(ui, n));
    LNV_CHECK_OK(rc_toast_push_(ui, n));
    LNV_CHECK_OK(re_step_(16));
    rb_child_(ui, n);
}

static LnvResult rc_toast_dismiss_(LnvUi *ui, LnvNode n) { return lnv_toast_host_dismiss(ui, n, 1u); }
static LnvResult rc_toast_clear_(LnvUi *ui, LnvNode n) { return lnv_toast_host_clear(ui, n); }
static LnvResult rc_text_set_(LnvUi *ui, LnvNode n) { return lnv_text_area_set_text(ui, n, "one\ntwo\nthree\nfour\nfive\nsix\nseven\neight\nnine", 44u); }
static void rb_text_(LnvUi *ui, LnvNode n) { const LnvTextRange r = {2u, 5u}; (void)rc_text_set_(ui, n); LNV_CHECK_OK(re_step_(16)); (void)lnv_text_area_replace_range(ui, n, r, "x", 1u); (void)lnv_text_area_scroll_to_line(ui, n, 8u); LNV_CHECK_OK(re_step_(16)); }
static void rb_text_undone_(LnvUi *ui, LnvNode n) { rb_text_(ui, n); (void)lnv_text_area_undo(ui, n); (void)lnv_text_area_scroll_to_line(ui, n, 8u); }
static LnvResult rc_text_replace_(LnvUi *ui, LnvNode n) { const LnvTextRange r = {0u, 3u}; return lnv_text_area_replace_range(ui, n, r, "abc\nd", 5u); }
static LnvResult rc_text_select_(LnvUi *ui, LnvNode n) { const LnvTextRange r = {0u, 3u}; return lnv_text_area_set_selection(ui, n, r); }
static LnvResult rc_text_undo_(LnvUi *ui, LnvNode n) { return lnv_text_area_undo(ui, n); }
static LnvResult rc_text_redo_(LnvUi *ui, LnvNode n) { return lnv_text_area_redo(ui, n); }
static LnvResult rc_text_scroll_(LnvUi *ui, LnvNode n) { return lnv_text_area_scroll_to_line(ui, n, 1u); }
static LnvResult rc_spin_value_(LnvUi *ui, LnvNode n) { return lnv_spin_box_set_value(ui, n, 7.0); }
static LnvResult rc_spin_range_(LnvUi *ui, LnvNode n) { return lnv_spin_box_set_range(ui, n, 2.0, 9.0, 0.5, 2); }
static LnvResult rc_rich_spans_(LnvUi *ui, LnvNode n) { return lnv_rich_text_set_spans(ui, n, NULL, 0u); }
static LnvResult rc_palette_open_(LnvUi *ui, LnvNode n) { return lnv_command_palette_open(ui, n, LNV_VIEWPORT_MAIN, "a"); }
static LnvResult rc_palette_close_(LnvUi *ui, LnvNode n) { return lnv_command_palette_close(ui, n); }
static void rb_palette_(LnvUi *ui, LnvNode n) { LNV_CHECK_OK(rc_palette_open_(ui, n)); LNV_CHECK_OK(re_step_(16)); rb_child_(ui, n); }
static LnvResult rc_tools_(LnvUi *ui, LnvNode n) { LNV_UNUSED(ui); LNV_UNUSED(n); return re_set_tools_(); }
static LnvResult rc_sections_(LnvUi *ui, LnvNode n) { LNV_UNUSED(ui); LNV_UNUSED(n); return re_set_sections_(); }
static LnvResult rc_section_text_(LnvUi *ui, LnvNode n) { return lnv_status_bar_set_text(ui, n, "s0", "another"); }
static LnvResult rc_dialog_open_(LnvUi *ui, LnvNode n) { return lnv_dialog_open(ui, n, re_.box[0]); }
static LnvResult rc_dialog_close_(LnvUi *ui, LnvNode n) { lnv_dialog_close(ui, n, 1); return LNV_OK; }
static void rb_dialog_(LnvUi *ui, LnvNode n) { (void)rc_dialog_open_(ui, n); LNV_CHECK_OK(re_step_(16)); rb_child_(ui, n); }
static LnvResult rc_menu_open_(LnvUi *ui, LnvNode n) { return lnv_menu_open(ui, n, re_.box[0], LNV_POPUP_BELOW, lnv_vec2(0.0f, 0.0f)); }
static LnvResult rc_menu_close_(LnvUi *ui, LnvNode n) { lnv_menu_close(ui, n); return LNV_OK; }
static void rb_menu_(LnvUi *ui, LnvNode n) { (void)rc_menu_open_(ui, n); LNV_CHECK_OK(re_step_(16)); rb_child_(ui, n); }

/* The mouse moves over the view and clicks in it, and then come some keys. */
static LnvResult rc_input_(LnvUi *ui, LnvNode n)
{
    static const LnvKey keys[] = {LNV_KEY_DOWN, LNV_KEY_RIGHT, LNV_KEY_RETURN, LNV_KEY_UP, LNV_KEY_ESCAPE, LNV_KEY_END};
    const LnvRect r = lnv_node_window_bounds(ui, n);
    LnvEvent ev;
    uint32_t i;
    if (ui->callback_depth > 0u) return LNV_OK; /* it is the application that does it again: these come from outside */
    memset(&ev, 0, sizeof(ev));
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.clicks = 1u;
    for (i = 0u; i < 6u; ++i) {
        ev.u.pointer.x = r.x + 30.0f + (i < 3u ? 0.0f : 25.0f);
        ev.u.pointer.y = r.y + (i < 3u ? 8.0f : 45.0f);
        ev.type = i % 3u == 0u ? LNV_EVENT_POINTER_MOVE : (i % 3u == 1u ? LNV_EVENT_POINTER_DOWN : LNV_EVENT_POINTER_UP);
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    }
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    for (i = 0u; i < sizeof(keys) / sizeof(keys[0]); ++i) {
        ev.u.key.key = keys[i];
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    }
    return re_step_(16);
}

static void re_alt_(LnvUi *ui, LnvKey key)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.u.key.key = key;
    ev.u.key.mods = LNV_MOD_ALT;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
}

/* The pointer at the row `row` of those that are 18 high, in the lower half of it */
static void re_point_(LnvUi *ui, LnvNode n, LnvEventType type, uint32_t row)
{
    const LnvRect r = lnv_node_window_bounds(ui, n);
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.u.pointer.button = type == LNV_EVENT_POINTER_MOVE ? LNV_BUTTON_NONE : LNV_BUTTON_LEFT;
    ev.u.pointer.clicks = 1u;
    ev.u.pointer.x = r.x + 40.0f;
    ev.u.pointer.y = r.y + 14.0f + 18.0f * (float)row;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
}

static void rb_moves_(LnvUi *ui, LnvNode n) /* two rows that are not next to each other, and the focus is there */
{
    const uint32_t rows[2] = {1u, 3u};
    if (re_.target == V_TABLE) {
        LNV_CHECK_OK(lnv_table_view_set_selected_row(ui, n, 1u, true));
        LNV_CHECK_OK(lnv_table_view_set_selected_row(ui, n, 3u, false));
    } else {
        LNV_CHECK_OK(lnv_list_view_set_selection(ui, n, rows, 2u));
    }
    (void)lnv_node_focus(ui, n, LNV_FOCUS_TAB);
    LNV_CHECK_OK(re_step_(16));
}

static void rb_dragging_(LnvUi *ui, LnvNode n) /* and they are being dragged */
{
    rb_moves_(ui, n);
    re_point_(ui, n, LNV_EVENT_POINTER_DOWN, 1u);
    re_point_(ui, n, LNV_EVENT_POINTER_MOVE, 2u);
    LNV_CHECK_OK(re_step_(16));
    re_point_(ui, n, LNV_EVENT_POINTER_MOVE, 0u);
    LNV_CHECK_OK(re_step_(16));
    LNV_CHECK(re_.dragged > 0u);
}

static LnvResult rc_move_selected_(LnvUi *ui, LnvNode n) { return lnv_ui_move_selected(ui, n, 1); }
static LnvResult rc_cancel_(LnvUi *ui, LnvNode n) { LNV_UNUSED(n); return lnv_ui_cancel_drag(ui); }

static LnvResult rc_alt_keys_(LnvUi *ui, LnvNode n)
{
    LNV_UNUSED(n);
    if (ui->callback_depth > 0u) return LNV_OK;
    re_alt_(ui, LNV_KEY_DOWN);
    re_alt_(ui, LNV_KEY_DOWN);
    re_alt_(ui, LNV_KEY_UP);
    return re_step_(16);
}

static LnvResult rc_drag_(LnvUi *ui, LnvNode n)
{
    if (ui->callback_depth > 0u) return LNV_OK;
    re_point_(ui, n, LNV_EVENT_POINTER_DOWN, 1u);
    re_point_(ui, n, LNV_EVENT_POINTER_MOVE, 2u);
    re_point_(ui, n, LNV_EVENT_POINTER_MOVE, 3u);
    re_point_(ui, n, LNV_EVENT_POINTER_UP, 3u);
    return re_step_(16);
}

static LnvResult rc_drop_(LnvUi *ui, LnvNode n)
{
    if (ui->callback_depth > 0u) return LNV_OK;
    re_point_(ui, n, LNV_EVENT_POINTER_MOVE, 3u);
    re_point_(ui, n, LNV_EVENT_POINTER_UP, 3u);
    return re_step_(16);
}

static LnvResult rc_no_reorder_(LnvUi *ui, LnvNode n)
{
    (void)lnv_node_set_bool(ui, n, LNV_PROP_CAN_REORDER, false);
    return ui->callback_depth > 0u ? LNV_OK : re_step_(16);
}

static void rb_grid_new_(LnvUi *ui, LnvNode n) { LNV_CHECK_OK(lnv_property_grid_refresh(ui, n)); } /* it measures its names again */

static const ReCall_ re_calls_of_[] = {
    {V_LIST, "list set_model", rc_set_model_, rb_list_selected_, false},
    {V_LIST, "list set_model(NULL)", rc_no_model_, NULL, false},
    {V_LIST, "list set_delegate", rc_set_delegate_, NULL, false},
    {V_LIST, "list scroll_to_index", rc_list_scroll_, NULL, false},
    {V_LIST, "list set_selection", rc_list_select_, NULL, false},
    {V_LIST, "list clear_selection", rc_list_clear_, rb_list_selected_, false},
    {V_LIST, "list model reset", rc_change_, rb_list_selected_, true},
    {V_LIST, "list model insert", rc_insert_, rb_list_selected_, true},
    {V_LIST, "list model remove", rc_remove_, rb_list_selected_, true},
    {V_LIST, "list model update", rc_touch_, rb_list_selected_, true},
    {V_LIST, "list update", rc_update_, rb_tree_dirty_, true},
    {V_LIST, "list update, told of a change", rc_update_, rb_list_told_, true},
    {V_TILES, "tiles set_model", rc_set_model_, rb_list_selected_, false},
    {V_TILES, "tiles set_delegate", rc_set_delegate_, NULL, false},
    {V_TILES, "tiles model remove", rc_remove_, rb_list_selected_, true},
    {V_TILES, "tiles update", rc_update_, rb_tree_dirty_, true},
    {V_HEIGHTS, "heights set_model", rc_set_model_, rb_list_selected_, false},
    {V_HEIGHTS, "heights scroll_to_index", rc_list_scroll_, NULL, false},
    {V_HEIGHTS, "heights model insert", rc_insert_, rb_list_selected_, true},
    {V_HEIGHTS, "heights update", rc_update_, rb_tree_dirty_, true},
    {V_TREE, "tree set_model", rc_set_model_, rb_tree_open_, false},
    {V_TREE, "tree set_model(NULL)", rc_no_model_, NULL, false},
    {V_TREE, "tree set_delegate", rc_set_delegate_, NULL, false},
    {V_TREE, "tree expand", rc_tree_expand_, NULL, false},
    {V_TREE, "tree collapse", rc_tree_collapse_, rb_tree_open_, false},
    {V_TREE, "tree select_node", rc_tree_select_, NULL, false},
    {V_TREE, "tree visible_count", rc_tree_count_, rb_tree_dirty_, false},
    {V_TREE, "tree get_visible_node", rc_tree_node_, rb_tree_dirty_, false},
    {V_TREE, "tree model reset", rc_change_, rb_tree_open_, true},
    {V_TREE, "tree model insert", rc_insert_, rb_tree_open_, true},
    {V_TREE, "tree model remove", rc_remove_, rb_tree_open_, true},
    {V_TREE, "tree model update", rc_touch_, rb_tree_open_, true},
    {V_TREE, "tree update", rc_update_, rb_tree_dirty_, true},
    {V_TABLE, "table set_columns", rc_table_columns_, NULL, false},
    {V_TABLE, "table set_column_states", rc_table_states_, NULL, false},
    {V_TABLE, "table set_model", rc_set_model_, rb_table_selected_, false},
    {V_TABLE, "table set_model(NULL)", rc_no_model_, NULL, false},
    {V_TABLE, "table set_delegate", rc_set_delegate_, NULL, false},
    {V_TABLE, "table set_selected_row", rc_table_select_, NULL, false},
    {V_TABLE, "table get_selected_rows", rc_table_rows_, rb_table_selected_, false},
    {V_TABLE, "table request_sort", rc_table_sort_, NULL, false},
    {V_TABLE, "table commit_sort", rc_table_commit_, rb_table_sorting_, false},
    {V_TABLE, "table model reset", rc_change_, rb_table_selected_, true},
    {V_TABLE, "table model insert", rc_insert_, rb_table_selected_, true},
    {V_TABLE, "table model remove", rc_remove_, rb_table_selected_, true},
    {V_TABLE, "table model update", rc_touch_, rb_table_selected_, true},
    {V_TABLE, "table update", rc_update_, rb_tree_dirty_, true},
    {V_GRID, "grid set_source(NULL)", rc_no_model_, NULL, false},
    {V_GRID, "grid refresh", rc_grid_refresh_, NULL, false},
    {V_GRID, "grid toggle_group", rc_grid_toggle_, NULL, false},
    {V_GRID, "grid set_value", rc_grid_value_, NULL, true},
    {V_GRID, "grid visible_count", rc_grid_count_, rb_grid_filter_, false},
    {V_GRID, "grid get_visible_entry", rc_grid_entry_, rb_grid_filter_, false},
    {V_COMBO, "combo set_model", rc_set_model_, NULL, false},
    {V_COMBO, "combo set_model, open", rc_set_model_, rb_combo_open_, false},
    {V_COMBO, "combo set_items", rc_combo_items_, NULL, false},
    {V_COMBO, "combo set_items, open", rc_combo_items_, rb_combo_open_, false},
    {V_COMBO, "combo set_open", rc_combo_open_, rb_outside_, false},
    {V_COMBO, "combo set_open(false)", rc_combo_close_, rb_combo_open_, false},
    {V_COMBO, "combo model reset", rc_change_, rb_combo_open_, true},
    {V_EDIT, "edit set_model", rc_set_model_, rb_child_, false},
    {V_EDIT, "edit set_open", rc_combo_open_, rb_child_, false},
    {V_DOCK, "dock add_panel", rc_dock_add_, rb_child_, true},
    {V_DOCK, "dock remove_panel", rc_dock_remove_, rb_child_, true},
    {V_DOCK, "dock activate_panel", rc_dock_activate_, rb_child_, true},
    {V_DOCK, "dock dock_panel", rc_dock_move_, rb_child_, true},
    {V_DOCK, "dock load_layout", rc_dock_layout_, rb_child_, true},
    {V_TEXT, "text set_text", rc_text_set_, NULL, true},
    {V_TEXT, "text replace_range", rc_text_replace_, rb_text_, true},
    {V_TEXT, "text set_selection", rc_text_select_, rb_text_, true},
    {V_TEXT, "text undo", rc_text_undo_, rb_text_, true},
    {V_TEXT, "text redo", rc_text_redo_, rb_text_undone_, true},
    {V_TEXT, "text scroll_to_line", rc_text_scroll_, rb_text_, true},
    {V_SPIN, "spin set_value", rc_spin_value_, NULL, true},
    {V_SPIN, "spin set_range", rc_spin_range_, NULL, true},
    {V_RICH, "rich set_spans", rc_rich_spans_, rb_focus_, true},
    {V_TOAST, "toast push", rc_toast_push_, rb_toast_, true},
    {V_TOAST, "toast dismiss", rc_toast_dismiss_, rb_toast_, true},
    {V_TOAST, "toast clear", rc_toast_clear_, rb_toast_, true},
    {V_PALETTE, "palette open", rc_palette_open_, rb_outside_, true},
    {V_PALETTE, "palette close", rc_palette_close_, rb_palette_, true},
    {V_MENU_BAR, "menu bar set_model(NULL)", rc_no_model_, rb_focus_, true},
    {V_TOOL_BAR, "tool bar set_items", rc_tools_, rb_child_, true},
    {V_STATUS, "status bar set_sections", rc_sections_, rb_child_, true},
    {V_STATUS, "status bar set_text", rc_section_text_, NULL, true},
    {V_DIALOG, "dialog open", rc_dialog_open_, rb_outside_, true},
    {V_DIALOG, "dialog close", rc_dialog_close_, rb_dialog_, true},
    {V_MENU, "menu open", rc_menu_open_, rb_outside_, true},
    {V_MENU, "menu close", rc_menu_close_, rb_menu_, true},
    {V_LIST, "list input", rc_input_, rb_list_selected_, true},
    {V_TILES, "tiles input", rc_input_, rb_list_selected_, true},
    {V_HEIGHTS, "heights input", rc_input_, NULL, true},
    {V_TREE, "tree input", rc_input_, rb_tree_open_, true},
    {V_TABLE, "table input", rc_input_, rb_table_selected_, true},
    {V_GRID, "grid input", rc_input_, rb_grid_new_, true},
    {V_COMBO, "combo input", rc_input_, rb_combo_open_, true},
    {V_EDIT, "edit input", rc_input_, rb_combo_open_, true},
    {V_DOCK, "dock input", rc_input_, NULL, true},
    {V_TEXT, "text input", rc_input_, rb_text_, true},
    {V_SPIN, "spin input", rc_input_, NULL, true},
    {V_RICH, "rich input", rc_input_, NULL, true},
    {V_TOAST, "toast input", rc_input_, rb_toast_, true},
    {V_PALETTE, "palette input", rc_input_, rb_palette_, true},
    {V_MENU_BAR, "menu bar input", rc_input_, NULL, true},
    {V_TOOL_BAR, "tool bar input", rc_input_, NULL, true},
    {V_DIALOG, "dialog input", rc_input_, rb_dialog_, true},
    {V_MENU, "menu input", rc_input_, rb_menu_, true},
};

static uint32_t re_open_rows_(LnvNode n, uint64_t id)
{
    uint32_t rows = 1u;
    bool open = false;
    LNV_CHECK_OK(lnv_tree_view_is_expanded(re_.ui, n, id, &open));
    if (open && id < 100000u && id % 3u == 0u) rows += re_open_rows_(n, id * 10u) + re_open_rows_(n, id * 10u + 1u);
    return rows;
}

/* The view has what the model that it listens to has now, and listens to no other. */
static void re_matches_(uint32_t v, LnvNode n)
{
    const ReModel_ *w = NULL;
    uint32_t i, k, subs = 0u, rows, got = 0u, some[4];
    if (v > V_TABLE) return;
    for (i = 0u; i < RE_MODELS; ++i) {
        for (k = 0u; k < RE_SUBS; ++k) {
            if (re_.model[i].lf[k] == NULL && re_.model[i].tf[k] == NULL) continue;
            subs++;
            w = &re_.model[i];
        }
    }
    LNV_CHECK(subs <= 1u);
    rows = w != NULL ? w->count : 0u;
    if (v == V_TREE) {
        const uint32_t count = rows;
        for (i = rows = 0u; i < count; ++i) rows += re_open_rows_(n, (uint64_t)w->first_key + i + 1u);
        LNV_CHECK_OK(lnv_tree_view_visible_count(re_.ui, n, &got));
        LNV_CHECK_EQ_U64(got, rows);
        if (w == &re_.model[1] && re_.hurt == H_MODEL && !re_acts_) { /* that one came later than any call that opens a node */
            bool open = true;
            LNV_CHECK_OK(lnv_tree_view_is_expanded(re_.ui, n, 3u, &open));
            LNV_CHECK(!open);
        }
    } else if (v == V_TABLE) {
        /* that one came later than any selection, but not than all of the input */
        if (w == &re_.model[1] && re_.hurt != H_OTHER && !re_acts_ && !re_drags_ && (re_call_ == NULL || re_call_->fn != rc_input_)) {
            LNV_CHECK_OK(lnv_table_view_get_selected_rows(re_.ui, n, some, 4u, &got));
            LNV_CHECK_EQ_U64(got, 0u);
        }
        LNV_CHECK_EQ_INT(lnv_table_view_set_selected_row(re_.ui, n, rows, true), LNV_ERR_INVALID_ARGUMENT);
        if (rows > 0u) LNV_CHECK_OK(lnv_table_view_set_selected_row(re_.ui, n, rows - 1u, true));
    } else {
        uint32_t was[16], is[16], was_n = 0u, is_n = 0u;
        was_n = lnv_list_view_selected_indices(re_.ui, n, was, 16u);
        /* The same rows are selected after this, found by their keys, which here belong to the places and not to the rows: with
         * rows put in, as many. */
        if (w != NULL && (re_.hurt == H_OTHER || re_.hurt == H_AGAIN || re_.hurt == H_INSERT) && re_call_ != NULL && !re_drags_ &&
            re_call_->fn != rc_insert_ && re_call_->fn != rc_remove_) {
            const uint32_t primary = re_.primary;
            re_tell_((ReModel_ *)(uintptr_t)w, LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
            LNV_CHECK_OK(re_step_(16));
            is_n = lnv_list_view_selected_indices(re_.ui, n, is, 16u);
            LNV_CHECK_EQ_U64(is_n, was_n);
            for (i = 0u; re_.hurt != H_INSERT && i < was_n && i < is_n && i < 16u; ++i) LNV_CHECK_EQ_U64(is[i], was[i]);
            if (re_.hurt != H_INSERT && re_call_->before != rb_list_told_) LNV_CHECK_EQ_U64(re_.primary, primary);
        }
        LNV_CHECK_EQ_INT(lnv_list_view_scroll_to_index(re_.ui, n, rows, 0u, false), LNV_ERR_INVALID_ARGUMENT);
        if (rows > 0u) LNV_CHECK_OK(lnv_list_view_scroll_to_index(re_.ui, n, rows - 1u, 0u, false));
    }
}

/* No row lies on another one, or stays for ever. */
static void re_tidy_(uint32_t v, LnvNode view)
{
    static LnvRect at[RE_CELLS];
    uint32_t n = 0u, i;
    LnvNode c = lnv_node_first_child(re_.ui, view);
    if (v > V_TABLE) return;
    for (; c.id != 0u; c = lnv_node_next_sibling(re_.ui, c)) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(re_.ui, c);
        if (cn == NULL || cn->widget_id != re_.cell_class || cn->layout_cache.visibility != 0u || !(cn->layout.bounds.h > 0.0f)) continue;
        for (i = 0u; i < n; ++i) {
            const LnvRect a = at[i], b = cn->layout.bounds;
            if (a.x < b.x + b.w - 0.5f && b.x < a.x + a.w - 0.5f && a.y < b.y + b.h - 0.5f && b.y < a.y + a.h - 0.5f) break;
        }
        LNV_CHECK_EQ_U64(i, n);
        if (n < RE_CELLS) at[n++] = cn->layout.bounds;
    }
}

static const char *const re_harms_[H_COUNT] = {"destroys the view", "destroys its parent", "takes the model", "gives another model",
                                               "takes the delegate", "changes the model", "moves a row", "adds rows",
                                               "removes rows", "changes the themes", "destroys the cells", "calls it again", "calls another function"};

/* The application does each harm in the first call that it gets from this function, in the second and so on. Returns how many
 * calls there are. */
static uint32_t re_every_harm_(const ReCall_ *call, bool all, uint32_t *worlds)
{
    bool there[H_COUNT];
    uint32_t i, at, most = 0u;
    /* First each harm in the first call, in a UI of its own that goes afterwards as it is; then the later calls. */
    for (i = 0u; i < 2u * H_COUNT; ++i) {
        const uint32_t h = i % H_COUNT;
        const bool first = i < H_COUNT;
        if (first) there[h] = true;
        for (at = first ? 1u : 2u; there[h] && (at == 1u || !first); at += all ? 1u : 1u + at / 6u) {
            LnvNode n;
            LnvResult r;
            re_shared_ = !first && !all;
            if (!re_open_(1u, call->view, call->view + 1u)) return most;
            ++*worlds;
            n = re_.view[call->view];
            re_.target = call->view;
            re_.inside = (int)call->view;
            re_.hurt = h;
            re_call_ = call;
            if (call->before != NULL) call->before(re_.ui, n);
            if (all) {
                printf("  %s: %s in call %u\n", call->name, re_harms_[h], (unsigned)at);
                fflush(stdout);
            }
            re_.armed = at;
            r = call->fn(re_.ui, n);
            there[h] = re_.armed == 0u;
            re_.armed = 0u;
            if (there[h] && at > most) most = at;
            LNV_CHECK_EQ_U64(re_.ui->callback_depth, 0u);
            LNV_CHECK_EQ_U64(re_.ui->deferred_destroys.count, 0u);
            if (!call->own || (re_acts_ && re_acts_on_row_)) {
                LNV_CHECK_EQ_INT((int)(r == LNV_ERR_STALE_HANDLE), (int)!lnv_node_is_valid(re_.ui, n));
                if (r == LNV_ERR_STALE_HANDLE) re_said_gone_[call->view]++;
            }
            LNV_CHECK_OK(re_step_(16));
            LNV_CHECK_OK(re_step_(300));
            if (lnv_node_is_valid(re_.ui, n)) {
                re_tidy_(call->view, n);
                re_matches_(call->view, n);
                LNV_CHECK_OK(re_step_(16));
                LNV_CHECK_OK(re_step_(16));
                re_tidy_(call->view, n);
            }
            re_close_();
            if (lnv_test_current_failed()) {
                printf("  %s: the application %s in call %u, the result is %s\n", call->name, re_harms_[h], (unsigned)at, lnv_result_name(r));
                re_shared_ = false;
                return most;
            }
        }
    }
    if (re_shared_ && re_.ui != NULL) {
        re_shared_ = false;
        re_close_();
    }
    re_shared_ = false;
    return most;
}

static void re_every_call_(const ReCall_ *calls, uint32_t count, uint32_t at_least)
{
    const uint32_t only = re_env_("LNV_REENTRY_CALL", 0xFFFFFFFFu), all = re_env_("LNV_REENTRY_ALL", 0u);
    uint32_t c, worlds = 0u, calling = 0u;
    for (c = 0u; c < count; ++c) {
        uint32_t most;
        if (only != 0xFFFFFFFFu && only != c) continue;
        most = re_every_harm_(&calls[c], all != 0u, &worlds);
        if (lnv_test_current_failed()) return;
        if (only != 0xFFFFFFFFu || all != 0u) printf("  %u %s calls the application %u times\n", (unsigned)c, calls[c].name, (unsigned)most);
        if (most > 0u) calling++;
    }
    if (only == 0xFFFFFFFFu) LNV_CHECK(calling >= at_least); /* a few do not call it now */
    if (all != 0u) printf("  %u worlds\n", (unsigned)worlds);
}

static void test_reentry_every_call(void) { re_every_call_(re_calls_of_, (uint32_t)(sizeof(re_calls_of_) / sizeof(re_calls_of_[0])), 60u); }

/* The rows change places, and all that can happen meanwhile. */
static void test_reentry_moves(void)
{
    static const uint32_t views[] = {V_LIST, V_TILES, V_HEIGHTS, V_TABLE};
    static const ReCall_ moves[] = {
        {0u, "move_selected", rc_move_selected_, rb_moves_, false},
        {0u, "Alt and arrows", rc_alt_keys_, rb_moves_, true},
        {0u, "drag", rc_drag_, rb_moves_, true},
        {0u, "drop", rc_drop_, rb_dragging_, true},
        {0u, "update during a drag", rc_update_, rb_dragging_, true},
        {0u, "cancel_drag", rc_cancel_, rb_dragging_, true},
        {0u, "set_model during a drag", rc_set_model_, rb_dragging_, false},
        {0u, "set_model(NULL) during a drag", rc_no_model_, rb_dragging_, false},
        {0u, "set_delegate during a drag", rc_set_delegate_, rb_dragging_, false},
        {0u, "model reset during a drag", rc_change_, rb_dragging_, true},
        {0u, "model insert during a drag", rc_insert_, rb_dragging_, true},
        {0u, "model remove during a drag", rc_remove_, rb_dragging_, true},
        {0u, "model update during a drag", rc_touch_, rb_dragging_, true},
        {0u, "canReorder off during a drag", rc_no_reorder_, rb_dragging_, true},
    };
    static ReCall_ calls[4u * sizeof(moves) / sizeof(moves[0])];
    const uint32_t count = (uint32_t)(sizeof(moves) / sizeof(moves[0]));
    uint32_t v, c;
    for (v = 0u; v < 4u; ++v) {
        for (c = 0u; c < count; ++c) {
            calls[v * count + c] = moves[c];
            calls[v * count + c].view = views[v];
        }
    }
    re_drags_ = true;
    re_every_call_(calls, 4u * count, 50u);
    re_drags_ = false;
}

/* ---- Every action of a screen reader --------------------------------------------------------- */

#define RE_ACTIONS 13u /* LNV_SEM_ACTION_CLICK to LNV_SEM_ACTION_MOVE_FORWARD */

typedef struct RePick_ {
    uint32_t want;  /* the first of a kind has the number 0; UINT32_MAX: only count them */
    uint32_t count;
    uint32_t seen[128];
    uint32_t seen_n;
    LnvSemanticId id;
    uint32_t action;
    LnvSemanticRole role;
    bool there;
} RePick_;

static RePick_ re_pick_;

static void re_pick_in_(LnvUi *ui, LnvSemanticId id, uint32_t depth)
{
    LnvSemanticId kids[64];
    LnvSemanticInfo info = lnv_semantic_info_init();
    uint32_t n, i, b;
    if (depth > 12u || lnv_ui_semantic_info(ui, id, &info) != LNV_OK) return;
    for (b = 0u; b < RE_ACTIONS; ++b) {
        /* one of each: the role, whether it is a node, the action, and whether it is selected already */
        const uint32_t kind = info.base.role << 8 | (id.sub_id != 0u ? 0x80u : 0u) | ((info.base.states & LNV_SEM_STATE_SELECTED) != 0u ? 0x40u : 0u) | b;
        if ((info.base.actions & (1u << b)) == 0u) continue;
        for (i = 0u; i < re_pick_.seen_n && re_pick_.seen[i] != kind; ++i) {}
        if (i < re_pick_.seen_n || re_pick_.seen_n >= 128u) continue;
        re_pick_.seen[re_pick_.seen_n++] = kind;
        if (re_pick_.count++ != re_pick_.want) continue;
        re_pick_.id = id;
        re_pick_.action = 1u << b;
        re_pick_.role = info.base.role;
        re_pick_.there = true;
    }
    n = lnv_ui_semantic_children_ex(ui, id, kids, 64u);
    for (i = 0u; i < n && i < 64u; ++i) re_pick_in_(ui, kids[i], depth + 1u);
}

static void re_pick_from_(LnvUi *ui, LnvNode view, uint32_t want)
{
    size_t i;
    memset(&re_pick_, 0, sizeof(re_pick_));
    re_pick_.want = want;
    re_pick_in_(ui, lnv_semantic_id_node(view), 0u);
    for (i = 0u; i < ui->popups.count; ++i) re_pick_in_(ui, lnv_semantic_id_node(LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, i)->content), 0u);
}

static uint32_t re_want_;

static LnvResult rc_act_(LnvUi *ui, LnvNode n)
{
    LnvValue v;
    LNV_UNUSED(n);
    memset(&v, 0, sizeof(v));
    if (re_pick_.action == LNV_SEM_ACTION_SCROLL) {
        v.type = LNV_VALUE_POINT;
        v.u.vec2 = lnv_vec2(-1.0f, 100.0f);
    } else if (re_pick_.role == LNV_ROLE_TEXT_FIELD || re_pick_.role == LNV_ROLE_TEXT_AREA || re_pick_.role == LNV_ROLE_COMBO_BOX) {
        v.type = LNV_VALUE_STRING;
        v.u.str.ptr = "9";
        v.u.str.len = 1u;
    } else {
        v = lnv_value_float(2.0f);
    }
    return lnv_ui_semantic_action_ex(ui, re_pick_.id, re_pick_.action, &v);
}

static void (*re_before_act_)(LnvUi *ui, LnvNode n);

static void rb_act_(LnvUi *ui, LnvNode n)
{
    if (re_before_act_ != NULL) re_before_act_(ui, n);
    LNV_CHECK_OK(re_step_(16));
    re_pick_from_(ui, n, re_want_);
    LNV_CHECK(re_pick_.there);
    if (re_pick_.action == LNV_SEM_ACTION_SCROLL_INTO_VIEW && re_.target <= V_TABLE) { /* the last row, which is out of view */
        LnvSemanticId kids[64];
        const uint32_t count = lnv_ui_semantic_children_ex(ui, lnv_semantic_id_node(n), kids, 64u);
        LNV_CHECK(count > 0u && count <= 64u);
        if (count > 0u && count <= 64u) re_pick_.id = kids[count - 1u];
    }
    re_acts_on_row_ = re_.target <= V_TABLE && re_pick_.id.node.id != 0u &&
                      (re_pick_.id.sub_id != 0u || re_pick_.role == LNV_ROLE_LIST_ITEM);
}

typedef struct ReWay_ {
    uint32_t view;
    void (*before)(LnvUi *ui, LnvNode n);
} ReWay_;

/* Returns how many kinds of actions there are. */
static uint32_t re_every_action_(const ReWay_ *ways, uint32_t way_count)
{
    const uint32_t only = re_env_("LNV_REENTRY_CALL", 0xFFFFFFFFu), all = re_env_("LNV_REENTRY_ALL", 0u);
    uint32_t w, worlds = 0u, kinds = 0u;
    memset(re_said_gone_, 0, sizeof(re_said_gone_));
    for (w = 0u; w < way_count; ++w) {
        uint32_t count, k;
        if (only != 0xFFFFFFFFu && only != ways[w].view) continue;
        if (!re_open_(1u, ways[w].view, ways[w].view + 1u)) return kinds;
        re_.target = ways[w].view;
        if (ways[w].before != NULL) ways[w].before(re_.ui, re_.view[ways[w].view]);
        LNV_CHECK_OK(re_step_(16));
        re_pick_from_(re_.ui, re_.view[ways[w].view], 0xFFFFFFFFu);
        count = re_pick_.count;
        re_close_();
        re_before_act_ = ways[w].before;
        for (k = 0u; k < count; ++k) {
            char name[96];
            ReCall_ call;
            uint32_t most, said;
            re_want_ = k;
            call.view = ways[w].view;
            call.name = name;
            call.fn = rc_act_;
            call.before = rb_act_;
            call.own = true;
            said = re_said_gone_[call.view];
            (void)snprintf(name, sizeof(name), "view %u, action %u", (unsigned)call.view, (unsigned)k);
            re_acts_ = true;
            most = re_every_harm_(&call, all != 0u, &worlds);
            re_acts_ = false;
            kinds++;
            LNV_CHECK(!re_acts_on_row_ || most == 0u || re_said_gone_[call.view] > said);
            if (only != 0xFFFFFFFFu || all != 0u || lnv_test_current_failed()) {
                printf("  view %u: action 0x%x on a node of role %u, sub_id %u, calls the application %u times\n", (unsigned)call.view,
                       (unsigned)re_pick_.action, (unsigned)re_pick_.role, (unsigned)re_pick_.id.sub_id, (unsigned)most);
            }
            if (lnv_test_current_failed()) return kinds;
        }
    }
    if (all != 0u) printf("  %u kinds of actions, %u worlds\n", (unsigned)kinds, (unsigned)worlds);
    return kinds;
}

static void test_reentry_semantic_actions(void)
{
    static const ReWay_ ways[] = {
        {V_LIST, rb_list_selected_}, {V_TILES, rb_list_selected_}, {V_HEIGHTS, rb_list_selected_}, {V_TREE, rb_tree_open_},
        {V_TABLE, rb_table_selected_}, {V_GRID, NULL}, {V_COMBO, rb_combo_open_}, {V_EDIT, rb_combo_open_}, {V_DOCK, NULL},
        {V_TEXT, rb_text_}, {V_SPIN, NULL}, {V_RICH, NULL}, {V_TOAST, rb_toast_}, {V_PALETTE, rb_palette_}, {V_MENU_BAR, NULL},
        {V_TOOL_BAR, NULL}, {V_STATUS, NULL}, {V_DIALOG, rb_dialog_}, {V_MENU, rb_menu_},
    };
    const uint32_t kinds = re_every_action_(ways, (uint32_t)(sizeof(ways) / sizeof(ways[0])));
    uint32_t w;
    if (lnv_test_current_failed() || re_env_("LNV_REENTRY_CALL", 0xFFFFFFFFu) != 0xFFFFFFFFu) return;
    LNV_CHECK(kinds >= 60u);
    for (w = V_LIST; w <= V_TABLE; ++w) LNV_CHECK(re_said_gone_[w] >= 6u);
}

/* A row says that it goes up or down, and the application does its worst while it is asked and while it does so. */
static void test_reentry_move_actions(void)
{
    static const ReWay_ ways[] = {{V_LIST, rb_list_selected_}, {V_TILES, rb_list_selected_}, {V_HEIGHTS, rb_list_selected_},
                                  {V_TABLE, rb_table_selected_}};
    re_drags_ = true;
    LNV_CHECK(re_every_action_(ways, 4u) >= 16u);
    re_drags_ = false;
}

/* ---- Rows without memory -------------------------------------------------------------------- */

static uint32_t re_rows_shown_(LnvNode view)
{
    uint32_t rows = 0u;
    LnvNode c = lnv_node_first_child(re_.ui, view);
    for (; c.id != 0u; c = lnv_node_next_sibling(re_.ui, c)) {
        const LnvUiNode_ *n = lnv_ui_get_node_(re_.ui, c);
        if (n != NULL && n->widget_id == re_.cell_class && n->layout_cache.visibility == 0u && n->layout.bounds.h > 0.0f) rows++;
    }
    return rows;
}

/* How far down the rows reach in the view. */
static float re_rows_end_(LnvNode view)
{
    float end = 0.0f;
    LnvNode c = lnv_node_first_child(re_.ui, view);
    for (; c.id != 0u; c = lnv_node_next_sibling(re_.ui, c)) {
        const LnvUiNode_ *n = lnv_ui_get_node_(re_.ui, c);
        if (n == NULL || n->widget_id != re_.cell_class || n->layout_cache.visibility != 0u) continue;
        end = fmaxf(end, n->layout.bounds.y + n->layout.bounds.h);
    }
    return end;
}

/* Returns after how many updates nothing asks for another one. */
static uint32_t re_settle_(void)
{
    uint32_t n = 0u;
    do {
        LNV_CHECK_OK(re_step_(16));
        n++;
    } while (n < 20u && lnv_ui_needs_frame(re_.ui, NULL));
    LNV_CHECK(n < 20u);
    return n;
}

/* What there is for the update to do: all rows are new, the model has fewer, or it has more. */
enum { R_NEW, R_FEWER, R_MORE, R_KINDS };

/* An update that has no memory for a row says so, and the next one makes that row (KI-2042). `step`: the allocation that
 * fails, 0: none; `for_good`: and all after it. Returns whether there was one, and counts the updates that said so. `rows`: how
 * many there are after one update and in the end, which are more where the heights had to be guessed first. */
static bool re_rows_without_memory_(uint32_t v, uint32_t what, uint32_t step, bool for_good, uint32_t *rows, uint32_t *late)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    ReModel_ *w = &re_.model[0];
    LnvResult r;
    bool reached;
    if (!re_open_(1u, v, v + 1u)) return false;
    re_.strict = true;
    if (what == R_NEW) {
        LNV_CHECK_OK(re_set_delegate_(v, false));
        LNV_CHECK_OK(re_step_(16));
        LNV_CHECK_EQ_U64(re_rows_shown_(re_.view[v]), 0u);
        LNV_CHECK_OK(re_set_delegate_(v, true));
    } else {
        if (what == R_MORE) { /* first there are two, so that others are seen later */
            w->count = 2u;
            re_tell_(w, LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
        }
        (void)re_settle_();
        LNV_CHECK(re_rows_shown_(re_.view[v]) >= 2u);
        w->count = what == R_MORE ? 9u : 3u;
        if (what == R_MORE) {
            re_tell_(w, LNV_LIST_CHANGE_INSERT, 1u, 7u, 0u);
        } else {
            w->first_key = 5u;
            re_tell_(w, LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
        }
    }
    fi.width = 420.0f;
    fi.height = 900.0f;
    fi.time_ns = re_.now + 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(re_.ui, &fi));
    re_heap_.fail_at = step;
    re_heap_.for_good = for_good;
    r = lnv_ui_update(re_.ui);
    reached = re_heap_.fail_at == 0u;
    re_heap_.fail_at = 0u;
    re_heap_.dry = false;
    re_.now += 16 * LNV_NS_PER_MS;
    if (step == 0u) {
        LNV_CHECK_OK(r);
        rows[0] = re_rows_shown_(re_.view[v]);
        LNV_CHECK(rows[0] >= (what == R_FEWER ? 3u : 4u));
        (void)re_settle_();
        rows[1] = re_rows_shown_(re_.view[v]);
    } else {
        LNV_CHECK(r == LNV_OK || r == LNV_ERR_OUT_OF_MEMORY);
        if (r != LNV_OK) ++*late;
        else LNV_CHECK_EQ_U64(re_rows_shown_(re_.view[v]), rows[0]);
        if (what != R_NEW) LNV_CHECK(re_rows_shown_(re_.view[v]) > 0u); /* those that were there stay until there are others */
        LNV_CHECK_OK(re_step_(16));
        if (v != V_HEIGHTS) LNV_CHECK(re_rows_shown_(re_.view[v]) >= rows[0]);
        (void)re_settle_();
        if (v == V_HEIGHTS) { /* how many are made beyond the view depends on what is known of the heights */
            LNV_CHECK(what == R_FEWER || re_rows_end_(re_.view[v]) >= 90.0f);
        } else {
            LNV_CHECK_EQ_U64(re_rows_shown_(re_.view[v]), rows[1]);
            if (what == R_NEW) LNV_CHECK_EQ_U64(lnv_node_child_count(re_.ui, re_.view[v]), rows[1]); /* and none twice */
        }
        re_tidy_(v, re_.view[v]);
        re_matches_(v, re_.view[v]);
    }
    if (lnv_test_current_failed()) {
        printf("  view %u, change %u, allocation %u%s\n", (unsigned)v, (unsigned)what, (unsigned)step, for_good ? " and all after it" : "");
    }
    re_close_();
    return reached && !lnv_test_current_failed();
}

static void test_rows_without_memory(void)
{
    const uint32_t only = re_env_("LNV_REENTRY_CALL", 0xFFFFFFFFu);
    uint32_t v, what, good;
    for (v = V_LIST; v <= V_TABLE; ++v) {
        if (only != 0xFFFFFFFFu && only != v) continue;
        for (what = R_NEW; what < R_KINDS; ++what) {
            uint32_t rows[2] = {0u, 0u}, late = 0u;
            (void)re_rows_without_memory_(v, what, 0u, false, rows, &late);
            for (good = 0u; good < 2u; ++good) {
                uint32_t step = 1u;
                late = 0u;
                while (step < 2000u && re_rows_without_memory_(v, what, step, good == 1u, rows, &late)) ++step;
                if (lnv_test_current_failed()) return;
                if (what == R_NEW) LNV_CHECK(late > 0u && step > rows[0]);
                if (v == V_TREE) LNV_CHECK(late > 0u);
            }
        }
    }
}

/* Any other error than a lack of memory leaves the row empty, and nobody tries for ever. */
static void test_rows_refused(void)
{
    uint32_t v, i;
    for (v = V_LIST; v <= V_TABLE; ++v) {
        uint32_t rows;
        LNV_REQUIRE(re_open_(1u, v, v + 1u));
        (void)re_settle_();
        rows = re_rows_shown_(re_.view[v]);
        re_close_();
        LNV_REQUIRE(re_open_(1u, v, v + 1u));
        LNV_CHECK_OK(re_set_delegate_(v, false));
        LNV_CHECK_OK(re_step_(16));
        re_.refuses = true;
        LNV_CHECK_OK(re_set_delegate_(v, true));
        (void)re_settle_(); /* every update is fine */
        LNV_CHECK(re_rows_shown_(re_.view[v]) > 0u);
        LNV_CHECK(re_rows_shown_(re_.view[v]) < rows);
        for (i = 0u; i < 3u; ++i) LNV_CHECK_OK(re_step_(16));
        re_close_();
        if (lnv_test_current_failed()) {
            printf("  view %u\n", (unsigned)v);
            return;
        }
    }
}

/* A node is opened while the rows have to be read again anyway. If that fails the node stays closed and the rows are there. */
static void test_tree_expand_fails(void)
{
    uint32_t step, got = 0u, failed = 0u;
    bool open = true;
    for (step = 1u; step < 200u; ++step) {
        LnvResult r;
        LNV_REQUIRE(re_open_(1u, V_TREE, V_TREE + 1u));
        (void)re_settle_();
        re_tell_(&re_.model[0], LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
        re_heap_.fail_at = step;
        re_heap_.for_good = true;
        r = lnv_tree_view_expand(re_.ui, re_.view[V_TREE], 3u);
        LNV_CHECK(r == LNV_OK || r == LNV_ERR_OUT_OF_MEMORY);
        if (r != LNV_OK) {
            failed++;
            LNV_CHECK_EQ_INT(re_step_(16), LNV_ERR_OUT_OF_MEMORY); /* there is still none */
            LNV_CHECK(re_rows_shown_(re_.view[V_TREE]) > 0u);
        }
        re_heap_.fail_at = 0u;
        re_heap_.dry = false;
        LNV_CHECK_OK(lnv_tree_view_is_expanded(re_.ui, re_.view[V_TREE], 3u, &open));
        LNV_CHECK_EQ_INT((int)open, (int)(r == LNV_OK));
        re_matches_(V_TREE, re_.view[V_TREE]);
        (void)re_settle_();
        re_close_();
        if (lnv_test_current_failed()) printf("  allocation %u\n", (unsigned)step);
        if (r == LNV_OK || lnv_test_current_failed()) break;
    }
    LNV_CHECK(failed > 0u);

    LNV_REQUIRE(re_open_(1u, V_TREE, V_TREE + 1u));
    LNV_CHECK_OK(lnv_tree_view_expand(re_.ui, re_.view[V_TREE], 3u));
    LNV_CHECK_OK(lnv_tree_view_visible_count(re_.ui, re_.view[V_TREE], &got));
    LNV_CHECK_EQ_U64(got, 14u);
    re_.circle = true;
    re_tell_(&re_.model[0], LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
    LNV_CHECK_EQ_INT(lnv_tree_view_expand(re_.ui, re_.view[V_TREE], 30u), LNV_ERR_INVALID_DATA);
    LNV_CHECK_OK(lnv_tree_view_is_expanded(re_.ui, re_.view[V_TREE], 30u, &open));
    LNV_CHECK(!open);
    LNV_CHECK_OK(lnv_tree_view_visible_count(re_.ui, re_.view[V_TREE], &got));
    LNV_CHECK_EQ_U64(got, 14u);

    re_.circle = false; /* a model that has become wrong shows what is right of it */
    LNV_CHECK_OK(lnv_tree_view_expand(re_.ui, re_.view[V_TREE], 30u));
    LNV_CHECK_OK(lnv_tree_view_visible_count(re_.ui, re_.view[V_TREE], &got));
    LNV_CHECK_EQ_U64(got, 16u);
    re_.circle = true;
    re_tell_(&re_.model[0], LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
    LNV_CHECK_OK(lnv_tree_view_visible_count(re_.ui, re_.view[V_TREE], &got));
    LNV_CHECK_EQ_U64(got, 15u);
    re_close_();
}

/* How many nodes the tree has, and what the model is asked meanwhile. */
static void re_tree_has_(LnvNode view, uint32_t count)
{
    const uint32_t asked = re_calls_[V_COUNT];
    uint32_t got = 0u;
    LNV_CHECK_OK(lnv_tree_view_visible_count(re_.ui, view, &got));
    LNV_CHECK_EQ_U64(got, count);
    LNV_CHECK_EQ_U64(re_calls_[V_COUNT], asked);
}

/* More nodes than a tree can show: it shows the first ones, says so once, and does not read them again in each update. */
static void test_tree_more_than_fit(void)
{
    LnvNode view;
    uint64_t id = 0u;
    bool open = true;
    LNV_REQUIRE(re_open_(1u, V_TREE, V_TREE + 1u));
    view = re_.view[V_TREE];
    lnv_wtv_set_max_rows_for_test_(re_.ui, view, 13u); /* 12 are there, and 3 has two more */
    LNV_CHECK_EQ_INT(lnv_tree_view_expand(re_.ui, view, 3u), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_OK(lnv_tree_view_is_expanded(re_.ui, view, 3u, &open));
    LNV_CHECK(!open);
    re_tree_has_(view, 12u);
    re_tell_(&re_.model[0], LNV_LIST_CHANGE_RESET, 0u, 0u, 0u); /* the same, when all are read again */
    LNV_CHECK_EQ_INT(lnv_tree_view_expand(re_.ui, view, 3u), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_OK(lnv_tree_view_is_expanded(re_.ui, view, 3u, &open));
    LNV_CHECK(!open);
    LNV_CHECK_OK(re_step_(16));
    re_tree_has_(view, 12u);

    re_.model[0].count = 20u;
    re_tell_(&re_.model[0], LNV_LIST_CHANGE_INSERT, 0u, 8u, 0u);
    LNV_CHECK_OK(re_step_(16));
    re_tree_has_(view, 13u);
    LNV_CHECK_OK(re_step_(16));
    LNV_CHECK_OK(re_step_(16));
    LNV_CHECK(!lnv_ui_needs_frame(re_.ui, NULL));
    re_tree_has_(view, 13u);
    LNV_CHECK(re_rows_shown_(view) > 0u);
    LNV_CHECK_OK(lnv_tree_view_get_visible_node(re_.ui, view, 12u, &id, NULL));
    LNV_CHECK_EQ_U64(id, 13u);

    LNV_CHECK_EQ_INT(lnv_tree_view_set_model(re_.ui, view, &re_.model[1].tree), LNV_ERR_LIMIT_EXCEEDED);
    re_tree_has_(view, 13u);
    LNV_CHECK_OK(re_step_(16));
    LNV_CHECK_OK(re_step_(16));
    LNV_CHECK(!lnv_ui_needs_frame(re_.ui, NULL));
    LNV_CHECK(re_rows_shown_(view) > 0u);

    re_.model[1].count = 13u; /* as many as fit */
    re_tell_(&re_.model[1], LNV_LIST_CHANGE_REMOVE, 13u, 5u, 0u);
    (void)re_settle_();
    re_tree_has_(view, 13u);
    LNV_CHECK_EQ_INT(lnv_tree_view_set_model(re_.ui, view, &re_.model[0].tree), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_OK(lnv_tree_view_set_model(re_.ui, view, &re_.model[1].tree));
    re_close_();
}

enum { C_NONE, C_CLEAR, C_MODE, C_MODEL, C_COUNT, C_VIEW, C_OTHER /* + the row that is selected then */ };

static void re_clear_(void)
{
    const LnvNode list = re_.view[re_.target];
    const uint32_t how = re_.clears;
    re_.clears = C_NONE;
    if (how == C_CLEAR) LNV_CHECK_OK(lnv_list_view_clear_selection(re_.ui, list));
    else if (how == C_MODE) LNV_CHECK_OK(lnv_node_set_enum(re_.ui, list, LNV_PROP_SELECTION_MODE, 0u));
    else if (how == C_MODEL) LNV_CHECK_OK(re_set_model_(re_.target, 1u));
    else if (how == C_VIEW) lnv_node_destroy(re_.ui, list);
    else {
        const uint32_t row = how - C_OTHER;
        if (re_.target == V_TABLE) LNV_CHECK_OK(lnv_table_view_set_selected_row(re_.ui, list, row, true));
        else LNV_CHECK_OK(lnv_list_view_set_selection(re_.ui, list, &row, 1u));
    }
}

static LnvSemanticId re_row_(LnvNode list, uint32_t index)
{
    LnvNode c = lnv_node_first_child(re_.ui, list);
    for (; c.id != 0u; c = lnv_node_next_sibling(re_.ui, c)) {
        const LnvUiNode_ *n = lnv_ui_get_node_(re_.ui, c);
        LnvValue v;
        if (n->widget_id != re_.cell_class || n->layout_cache.visibility != 0u) continue;
        LNV_CHECK_OK(lnv_node_get(re_.ui, c, re_.tag, &v));
        if (v.u.f == (float)index) break;
    }
    LNV_CHECK(c.id != 0u);
    return lnv_semantic_id_node(c);
}

static void re_press_(LnvNode n, LnvKey key, LnvKeyMods mods)
{
    LnvEvent ev;
    LNV_CHECK_OK(lnv_node_focus(re_.ui, n, LNV_FOCUS_PROGRAM));
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.u.key.key = key;
    ev.u.key.mods = mods;
    LNV_CHECK_OK(lnv_ui_push_event(re_.ui, &ev));
    (void)re_settle_();
}

/* Several rows of a table: the primary one is where the keyboard is, and none is selected in a model that comes meanwhile. */
static void test_table_range(void)
{
    uint32_t way;
    for (way = 0u; way < 3u; ++way) {
        uint32_t is[8], got = 0u;
        LnvNode n;
        LNV_REQUIRE(re_open_(1u, V_TABLE, V_TABLE + 1u));
        n = re_.view[V_TABLE];
        re_.target = V_TABLE;
        LNV_CHECK_OK(lnv_node_set_bool(re_.ui, n, LNV_PROP_FOCUSABLE, true));
        LNV_CHECK_OK(lnv_table_view_set_selected_row(re_.ui, n, way == 0u ? 3u : way, true));
        (void)re_settle_();
        if (way == 0u) {
            re_press_(n, LNV_KEY_UP, LNV_MOD_SHIFT);
            re_press_(n, LNV_KEY_UP, LNV_MOD_SHIFT);
            LNV_CHECK_OK(lnv_table_view_get_selected_rows(re_.ui, n, is, 8u, &got));
            LNV_CHECK_EQ_U64(got, 3u);
            re_tell_(&re_.model[0], LNV_LIST_CHANGE_MOVE, 10u, 1u, 11u); /* the table looks for the key of the primary row */
            (void)re_settle_();
            re_press_(n, LNV_KEY_DOWN, 0u);
        } else {
            re_.clears = C_MODEL;
            re_press_(n, way == 1u ? LNV_KEY_DOWN : LNV_KEY_SPACE, way == 1u ? LNV_MOD_SHIFT : LNV_MOD_CTRL);
            LNV_CHECK_EQ_U64(re_.clears, (uint32_t)C_NONE);
        }
        LNV_CHECK_OK(lnv_table_view_get_selected_rows(re_.ui, n, is, 8u, &got));
        LNV_CHECK_EQ_U64(got, way == 0u ? 1u : 0u);
        if (way == 0u) LNV_CHECK_EQ_U64(is[0], 2u);
        re_close_();
        if (lnv_test_current_failed()) {
            printf("  way %u\n", (unsigned)way);
            return;
        }
    }
}

/* A table looks for its selected rows by their keys, and the application sets another model in there, and selects a row of that. */
static void test_table_looks_for_its_rows(void)
{
    uint32_t nth, row;
    for (nth = 1u; nth < 3u; ++nth) {
        for (row = 0u; row < 11u; ++row) {
            const uint32_t want = row < 10u ? row : LNV_LIST_NO_INDEX;
            uint32_t is[8], got = 0u;
            LnvNode n;
            LNV_REQUIRE(re_open_(1u, V_TABLE, V_TABLE + 1u));
            n = re_.view[V_TABLE];
            re_.target = V_TABLE;
            LNV_CHECK_OK(lnv_node_set_bool(re_.ui, n, LNV_PROP_FOCUSABLE, true));
            LNV_CHECK_OK(lnv_table_view_set_selected_row(re_.ui, n, 3u, true));
            (void)re_settle_();
            re_press_(n, LNV_KEY_DOWN, LNV_MOD_SHIFT);
            LNV_CHECK_OK(lnv_table_view_get_selected_rows(re_.ui, n, is, 8u, &got));
            LNV_CHECK_EQ_U64(got, 2u);
            re_.finds = nth;
            re_.found_row = want;
            re_tell_(&re_.model[0], LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
            (void)re_settle_();
            LNV_CHECK_EQ_U64(re_.finds, 0u);
            LNV_CHECK(re_.model[0].gone);
            LNV_CHECK_OK(lnv_table_view_get_selected_rows(re_.ui, n, is, 8u, &got));
            LNV_CHECK_EQ_U64(got, want != LNV_LIST_NO_INDEX ? 1u : 0u);
            if (want != LNV_LIST_NO_INDEX) LNV_CHECK_EQ_U64(is[0], want);
            re_press_(n, LNV_KEY_DOWN, 0u); /* from the row of the new model, else from its first one (KI-2069) */
            LNV_CHECK_OK(lnv_table_view_get_selected_rows(re_.ui, n, is, 8u, &got));
            LNV_CHECK_EQ_U64(got, 1u);
            LNV_CHECK_EQ_U64(is[0], want != LNV_LIST_NO_INDEX ? want + 1u : 1u);
            re_close_();
            if (lnv_test_current_failed()) {
                printf("  search %u row %u\n", (unsigned)nth, (unsigned)row);
                return;
            }
        }
    }
}

/* The application selects another row while the view asks for the key of the primary one: the keyboard goes on from the other. */
static void test_rows_primary_changes(void)
{
    uint32_t way;
    for (way = 0u; way < 3u; ++way) { /* a list with one row selected; a table with a row put in; with one taken away */
        const uint32_t v = way == 0u ? V_LIST : V_TABLE, two = 2u;
        uint32_t is[8], got = 0u;
        LnvNode n;
        LNV_REQUIRE(re_open_(1u, v, v + 1u));
        n = re_.view[v];
        re_.target = v;
        LNV_CHECK_OK(lnv_node_set_bool(re_.ui, n, LNV_PROP_FOCUSABLE, true));
        if (way != 0u) LNV_CHECK_OK(lnv_table_view_set_selected_row(re_.ui, n, way == 1u ? 1u : 3u, true));
        (void)re_settle_();
        re_.clears = C_OTHER + 5u;
        if (way == 0u) {
            LNV_CHECK_OK(lnv_list_view_set_selection(re_.ui, n, &two, 1u));
        } else if (way == 1u) {
            re_.model[0].count++;
            re_tell_(&re_.model[0], LNV_LIST_CHANGE_INSERT, 0u, 1u, 0u);
        } else {
            re_.model[0].count--;
            re_tell_(&re_.model[0], LNV_LIST_CHANGE_REMOVE, 0u, 1u, 0u);
        }
        (void)re_settle_();
        LNV_CHECK_EQ_U64(re_.clears, (uint32_t)C_NONE);
        if (way == 0u) re_tell_(&re_.model[0], LNV_LIST_CHANGE_RESET, 0u, 0u, 0u); /* it is looked for by its key */
        else re_tell_(&re_.model[0], LNV_LIST_CHANGE_MOVE, 9u, 1u, 10u);
        (void)re_settle_();
        LNV_CHECK_EQ_U64(re_.primary, 5u);
        if (way != 0u) { /* in a list the keyboard has a row of its own, which nobody has gone to yet */
            re_press_(n, LNV_KEY_DOWN, 0u);
            LNV_CHECK_OK(lnv_table_view_get_selected_rows(re_.ui, n, is, 8u, &got));
            LNV_CHECK_EQ_U64(got, 1u);
            LNV_CHECK_EQ_U64(is[0], 6u);
        }
        re_close_();
        if (lnv_test_current_failed()) {
            printf("  way %u\n", (unsigned)way);
            return;
        }
    }
}

/* A screen reader selects a row, or takes one away, and the application selects another one or destroys the list when it is asked
 * for a key: the primary row and the row of the keyboard are the other one, and the result says that the list has gone. */
static void test_row_actions(void)
{
    const uint32_t two[] = {2u, 4u};
    uint32_t take, gone, is[8];
    for (take = 0u; take < 2u; ++take) {
        for (gone = 0u; gone < 2u; ++gone) {
            const uint32_t action = take != 0u ? LNV_SEM_ACTION_DESELECT : LNV_SEM_ACTION_SELECT;
            LnvSemanticId row;
            LnvNode n;
            LnvResult r;
            LNV_REQUIRE(re_open_(1u, V_LIST, V_LIST + 1u));
            n = re_.view[V_LIST];
            re_.target = V_LIST;
            LNV_CHECK_OK(lnv_node_set_bool(re_.ui, n, LNV_PROP_FOCUSABLE, true));
            if (take != 0u) LNV_CHECK_OK(lnv_list_view_set_selection(re_.ui, n, two, 2u));
            (void)re_settle_();
            row = re_row_(n, take != 0u ? 4u : 2u); /* without the row 4 the row 2 is the primary one */
            re_.clears = gone != 0u ? C_VIEW : C_OTHER + 3u;
            r = lnv_ui_semantic_action_ex(re_.ui, row, action, NULL);
            LNV_CHECK_EQ_U64(re_.clears, (uint32_t)C_NONE);
            LNV_CHECK_EQ_INT(r, gone != 0u ? LNV_ERR_STALE_HANDLE : LNV_OK);
            if (gone == 0u) {
                if (take == 0u) re_press_(n, LNV_KEY_DOWN, 0u);
                re_tell_(&re_.model[0], LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
                (void)re_settle_();
                LNV_CHECK_EQ_U64(re_.primary, take != 0u ? 3u : 4u);
                LNV_CHECK_EQ_U64(lnv_list_view_selected_indices(re_.ui, n, is, 8u), 1u);
                LNV_CHECK_EQ_U64(is[0], take != 0u ? 3u : 4u);
            }
            re_close_();
            if (lnv_test_current_failed()) {
                printf("  %s, the list %s\n", take != 0u ? "deselect" : "select", gone != 0u ? "goes" : "stays");
                return;
            }
        }
    }
}

/* A screen reader selects a row of a table, and there is no memory for that: it hears so, and the row before stays selected. */
static void test_table_action_without_memory(void)
{
    uint32_t is[4] = {0u}, got = 0u;
    LnvNode n;
    LNV_REQUIRE(re_open_(1u, V_TABLE, V_TABLE + 1u));
    n = re_.view[V_TABLE];
    LNV_CHECK_OK(lnv_table_view_set_selected_row(re_.ui, n, 3u, true));
    (void)re_settle_();
    re_heap_.fail_at = 1u;
    re_heap_.for_good = true;
    LNV_CHECK_EQ_INT(lnv_ui_semantic_action_ex(re_.ui, lnv_semantic_id_virtual(n, 2u), LNV_SEM_ACTION_SELECT, NULL), LNV_ERR_OUT_OF_MEMORY);
    re_heap_.fail_at = 0u;
    re_heap_.dry = false;
    LNV_CHECK_OK(lnv_table_view_get_selected_rows(re_.ui, n, is, 4u, &got));
    LNV_CHECK_EQ_U64(got, 1u);
    LNV_CHECK_EQ_U64(is[0], 3u);
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(re_.ui, lnv_semantic_id_virtual(n, 2u), LNV_SEM_ACTION_SELECT, NULL));
    LNV_CHECK_OK(lnv_table_view_get_selected_rows(re_.ui, n, is, 4u, &got));
    LNV_CHECK_EQ_U64(got, 1u);
    LNV_CHECK_EQ_U64(is[0], 1u);
    (void)re_settle_();
    re_close_();
}

/* The selection goes while the list asks the model for its keys: it does not come back with the next RESET. */
static void test_selection_goes(void)
{
    const uint32_t some[] = {1u, 2u, 3u, 6u};
    uint32_t how, v, is[8];
    for (v = V_LIST; v <= V_HEIGHTS; ++v) {
        for (how = C_CLEAR; how < C_COUNT; ++how) {
            LnvNode n;
            LNV_REQUIRE(re_open_(1u, v, v + 1u));
            n = re_.view[v];
            re_.target = v;
            (void)re_settle_();
            re_.clears = how;
            LNV_CHECK_OK(lnv_list_view_set_selection(re_.ui, n, some, 4u));
            LNV_CHECK_EQ_U64(re_.clears, (uint32_t)C_NONE);
            LNV_CHECK_EQ_U64(lnv_list_view_selected_indices(re_.ui, n, is, 8u), 0u);
            (void)re_settle_();
            LNV_CHECK_OK(lnv_node_set_enum(re_.ui, n, LNV_PROP_SELECTION_MODE, 2u));
            re_tell_(&re_.model[how == C_MODEL ? 1 : 0], LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
            (void)re_settle_();
            LNV_CHECK_EQ_U64(lnv_list_view_selected_indices(re_.ui, n, is, 8u), 0u);
            re_close_();
            if (lnv_test_current_failed()) {
                printf("  view %u, way %u\n", (unsigned)v, (unsigned)how);
                return;
            }
        }
    }
}

static void re_selected_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    ++*(uint32_t *)user;
}

/* The model has other nodes, and there is no memory to read them: nobody hears of the old ones, or is asked for them. */
static void test_tree_waits_for_memory(void)
{
    LnvSemanticInfo info = lnv_semantic_info_init();
    LnvSemanticId kids[32];
    LnvNode view;
    LnvRect at;
    LnvEvent ev;
    uint64_t id = 0u;
    uint32_t got = 0u, chosen = 0u, i;
    LNV_REQUIRE(re_open_(1u, V_TREE, V_TREE + 1u));
    view = re_.view[V_TREE];
    LNV_CHECK_OK(lnv_node_set_bool(re_.ui, view, LNV_PROP_FOCUSABLE, true));
    LNV_CHECK_OK(lnv_tree_view_select_node(re_.ui, view, 1u, true));
    LNV_CHECK_OK(lnv_node_focus(re_.ui, view, LNV_FOCUS_PROGRAM));
    LNV_CHECK_OK(lnv_node_on(re_.ui, view, LNV_UI_EVENT_SELECTION_CHANGE, 0u, re_selected_, &chosen, NULL));
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.u.key.key = LNV_KEY_DOWN;
    LNV_CHECK_OK(lnv_ui_push_event(re_.ui, &ev));
    (void)re_settle_();
    LNV_CHECK_EQ_U64(chosen, 1u);
    at = lnv_node_window_bounds(re_.ui, view);
    LNV_CHECK_EQ_U64(lnv_ui_semantic_focused(re_.ui).sub_id, 2u);
    LNV_CHECK_EQ_U64(lnv_ui_semantic_hit_test(re_.ui, lnv_vec2(at.x + 20.0f, at.y + 5.0f)).sub_id, 1u);

    re_.strict = true;
    re_.model[0].first_key = 100u;
    re_.model[0].count = 2u;
    re_tell_(&re_.model[0], LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
    LNV_CHECK_OK(lnv_ui_push_event(re_.ui, &ev));
    re_heap_.fail_at = 1u;
    re_heap_.for_good = true;
    LNV_CHECK_EQ_INT(lnv_tree_view_visible_count(re_.ui, view, &got), LNV_ERR_OUT_OF_MEMORY);
    LNV_CHECK_EQ_INT(lnv_tree_view_get_visible_node(re_.ui, view, 0u, &id, NULL), LNV_ERR_OUT_OF_MEMORY);
    LNV_CHECK_EQ_INT(lnv_ui_semantic_info(re_.ui, lnv_semantic_id_virtual(view, 1u), &info), LNV_ERR_OUT_OF_MEMORY);
    LNV_CHECK_OK(lnv_ui_semantic_info(re_.ui, lnv_semantic_id_node(view), &info));
    LNV_CHECK_EQ_INT(lnv_ui_semantic_action_ex(re_.ui, lnv_semantic_id_virtual(view, 1u), LNV_SEM_ACTION_SELECT, NULL),
                     LNV_ERR_OUT_OF_MEMORY);
    LNV_CHECK_EQ_INT(lnv_ui_semantic_action_ex(re_.ui, lnv_semantic_id_virtual(view, 9u), LNV_SEM_ACTION_SCROLL_INTO_VIEW, NULL),
                     LNV_ERR_OUT_OF_MEMORY);
    LNV_CHECK_EQ_U64(lnv_ui_semantic_focused(re_.ui).sub_id, 0u);
    LNV_CHECK_EQ_U64(lnv_ui_semantic_hit_test(re_.ui, lnv_vec2(at.x + 20.0f, at.y + 5.0f)).sub_id, 0u);
    got = lnv_ui_semantic_children_ex(re_.ui, lnv_semantic_id_node(view), kids, 32u);
    for (i = 0u; i < got && i < 32u; ++i) LNV_CHECK_EQ_U64(kids[i].sub_id, 0u);
    LNV_CHECK_EQ_INT(re_step_(16), LNV_ERR_OUT_OF_MEMORY);
    LNV_CHECK_EQ_U64(chosen, 1u);

    re_heap_.fail_at = 0u;
    re_heap_.dry = false;
    (void)re_settle_();
    LNV_CHECK_OK(lnv_tree_view_visible_count(re_.ui, view, &got));
    LNV_CHECK_EQ_U64(got, 2u);
    LNV_CHECK_OK(lnv_tree_view_get_visible_node(re_.ui, view, 0u, &id, NULL));
    LNV_CHECK_EQ_U64(id, 101u);
    re_matches_(V_TREE, view);

    re_heap_.fail_at = 1u; /* another model: it is set, and nothing is there of the one before */
    LNV_CHECK_EQ_INT(lnv_tree_view_set_model(re_.ui, view, &re_.model[1].tree), LNV_ERR_OUT_OF_MEMORY);
    LNV_CHECK_OK(lnv_ui_semantic_info(re_.ui, lnv_semantic_id_node(view), &info));
    LNV_CHECK_EQ_U64(info.set_size, 0u);
    re_heap_.fail_at = 0u;
    re_heap_.dry = false;
    (void)re_settle_();
    LNV_CHECK_OK(lnv_tree_view_visible_count(re_.ui, view, &got));
    LNV_CHECK_EQ_U64(got, 18u);
    re_close_();
}

/* A key goes to a node that is there: wherever the memory ends, for once or for good, none of the model before is selected. */
static void test_tree_key_without_memory(void)
{
    uint32_t step, failed = 0u;
    for (step = 2u; step < 400u; ++step) {
        uint64_t some[4] = {0u};
        uint32_t got = 0u;
        LnvNode view;
        LnvEvent ev;
        LnvResult r;
        bool reached;
        LNV_REQUIRE(re_open_(1u, V_TREE, V_TREE + 1u));
        view = re_.view[V_TREE];
        LNV_CHECK_OK(lnv_node_set_bool(re_.ui, view, LNV_PROP_FOCUSABLE, true));
        LNV_CHECK_OK(lnv_tree_view_select_node(re_.ui, view, 1u, true));
        LNV_CHECK_OK(lnv_node_focus(re_.ui, view, LNV_FOCUS_PROGRAM));
        (void)re_settle_();
        re_.model[0].first_key = 100u;
        re_.model[0].count = 5u;
        re_tell_(&re_.model[0], LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_KEY_DOWN;
        ev.u.key.key = LNV_KEY_DOWN;
        LNV_CHECK_OK(lnv_ui_push_event(re_.ui, &ev));
        re_heap_.fail_at = step / 2u;
        re_heap_.for_good = step % 2u != 0u;
        r = re_step_(16);
        reached = re_heap_.fail_at == 0u;
        re_heap_.fail_at = 0u;
        re_heap_.dry = false;
        LNV_CHECK(r == LNV_OK || r == LNV_ERR_OUT_OF_MEMORY);
        if (r != LNV_OK) failed++;
        LNV_CHECK_OK(lnv_tree_view_get_selected(re_.ui, view, some, 4u, &got));
        LNV_CHECK(got == 0u || (got == 1u && (some[0] == 1u || some[0] > 100u)));
        (void)re_settle_();
        re_close_();
        if (lnv_test_current_failed()) printf("  allocation %u%s\n", (unsigned)step / 2u, step % 2u != 0u ? " and all after it" : "");
        if (!reached || lnv_test_current_failed()) break;
    }
    LNV_CHECK(failed > 0u && step < 400u);
}

/* A tree as high as its rows: when there is memory for them again, the height follows, too. */
static void test_tree_height_without_memory(void)
{
    const LnvUiNode_ *n;
    float row, was;
    LNV_REQUIRE(re_open_(1u, V_TREE, V_TREE + 1u));
    re_.model[0].count = 3u;
    re_tell_(&re_.model[0], LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
    LNV_CHECK_OK(lnv_node_set_length(re_.ui, re_.view[V_TREE], LNV_PROP_HEIGHT, lnv_length_auto()));
    (void)re_settle_();
    n = lnv_ui_get_node_(re_.ui, re_.view[V_TREE]);
    was = n->layout.bounds.h;
    row = was / 3.0f;
    LNV_CHECK(row > 8.0f);
    re_.model[0].count = 7u;
    re_tell_(&re_.model[0], LNV_LIST_CHANGE_INSERT, 0u, 4u, 0u);
    re_heap_.fail_at = 1u;
    re_heap_.for_good = true;
    LNV_CHECK_EQ_INT(re_step_(16), LNV_ERR_OUT_OF_MEMORY);
    LNV_CHECK_NEAR(n->layout.bounds.h, was, 0.01f);
    re_heap_.fail_at = 0u;
    re_heap_.dry = false;
    LNV_CHECK_OK(re_step_(16)); /* at once, and not a frame later */
    n = lnv_ui_get_node_(re_.ui, re_.view[V_TREE]);
    LNV_CHECK_NEAR(n->layout.bounds.h, 7.0f * row, 0.01f);
    re_close_();
}

/* A model that says each time it is asked that it has changed: the tree goes on as well as it can, and says so once. */
static void test_tree_model_never_rests(void)
{
    uint32_t i, got = 0u;
    LNV_REQUIRE(re_open_(1u, V_TREE, V_TREE + 1u));
    (void)re_settle_();
    LNV_CHECK_EQ_U64(re_warnings_, 0u);
    re_.restless = true;
    re_tell_(&re_.model[0], LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
    for (i = 0u; i < 5u; ++i) LNV_CHECK_OK(re_step_(16));
    LNV_CHECK_OK(lnv_tree_view_visible_count(re_.ui, re_.view[V_TREE], &got));
    LNV_CHECK_EQ_U64(got, 12u);
    LNV_CHECK(re_rows_shown_(re_.view[V_TREE]) > 0u);
    LNV_CHECK_EQ_U64(re_warnings_, 1u);
    re_.restless = false;
    (void)re_settle_();
    re_close_();
}

/* ---- Rows that a key removes ----------------------------------------------------------------- */

typedef struct ReKeyed_ {
    LnvListChangeKind kind;
    uint32_t index, count;
    uint32_t heard;
} ReKeyed_;

static void re_on_delete_(LnvUi *ui, LnvUiEvent *event, void *user)
{
    ReKeyed_ *k = (ReKeyed_ *)user;
    ReModel_ *w = &re_.model[0];
    LNV_UNUSED(ui);
    LNV_UNUSED(event);
    k->heard++;
    if (k->kind == LNV_LIST_CHANGE_REMOVE) w->count -= k->count;
    if (k->kind == LNV_LIST_CHANGE_INSERT) w->count += k->count;
    re_tell_(w, k->kind, k->index, k->count, k->kind == LNV_LIST_CHANGE_MOVE ? w->count - k->count : 0u);
}

/* The Delete key takes rows out: this is between what an update does with the model and the layout, which has to find the rows
 * that are left (KI-2063). */
static void test_rows_removed_by_a_key(void)
{
    static const LnvListChangeKind kinds[] = {LNV_LIST_CHANGE_REMOVE, LNV_LIST_CHANGE_INSERT, LNV_LIST_CHANGE_MOVE, LNV_LIST_CHANGE_UPDATE};
    const uint32_t only = re_env_("LNV_REENTRY_CALL", 0xFFFFFFFFu);
    uint32_t v, k, count, index;
    for (v = V_LIST; v <= V_TABLE; ++v) {
        if (only != 0xFFFFFFFFu && only != v) continue;
        for (k = 0u; k < 4u; ++k) {
            for (count = 1u; count <= 3u; ++count) {
                for (index = 0u; index <= 12u - count; ++index) {
                    ReKeyed_ keyed;
                    LnvEvent ev;
                    LNV_REQUIRE(re_open_(1u, v, v + 1u));
                    keyed.kind = kinds[k];
                    keyed.index = index;
                    keyed.count = count;
                    keyed.heard = 0u;
                    LNV_CHECK_OK(lnv_node_on(re_.ui, lnv_ui_root(re_.ui), LNV_UI_EVENT_KEY_DOWN, LNV_HANDLER_HANDLED_TOO, re_on_delete_, &keyed, NULL));
                    LNV_CHECK_OK(lnv_node_focus(re_.ui, re_.view[v], LNV_FOCUS_TAB));
                    (void)re_settle_();
                    memset(&ev, 0, sizeof(ev));
                    ev.type = LNV_EVENT_KEY_DOWN;
                    ev.u.key.key = LNV_KEY_DELETE;
                    (void)lnv_ui_push_event(re_.ui, &ev);
                    LNV_CHECK_OK(re_step_(16));
                    LNV_CHECK_EQ_U64(keyed.heard, 1u);
                    re_tidy_(v, re_.view[v]);
                    (void)re_settle_();
                    re_tidy_(v, re_.view[v]);
                    re_matches_(v, re_.view[v]);
                    (void)re_settle_();
                    re_tidy_(v, re_.view[v]);
                    re_close_();
                    if (!lnv_test_current_failed()) continue;
                    printf("  view %u, change %u of %u rows at %u\n", (unsigned)v, (unsigned)k, (unsigned)count, (unsigned)index);
                    return;
                }
            }
        }
    }
}

/* ---- Rows that change what has been laid out already ---------------------------------------- */

/* A row changes the panels before and after its view while these are laid out (KI-2047). `where`: 0 the main tree, 1 a popup,
 * 2 another viewport, 3 another viewport whose place in the main tree is not shown, 4 a popup of another viewport. `again`: the
 * row is there and is filled once more, which marks nothing else. */
static bool re_rows_move_others_(uint32_t v, uint32_t where, uint32_t how, bool again)
{
    const float before = how == M_HEIGHT ? 50.0f : (how == M_ALIGN ? 10.0f : 0.0f);
    LnvNode col = {0u}, other;
    LnvViewportId vp = LNV_VIEWPORT_MAIN;
    LnvRect col_r, view_r;
    uint32_t i;
    bool same;
    (void)re_open_(1u, v, v + 1u);
    if (re_.ui == NULL) return false;
    LNV_CHECK_OK(lnv_node_create(re_.ui, LNV_WIDGET_COLUMN, &col));
    LNV_CHECK_OK(lnv_node_set_length(re_.ui, col, LNV_PROP_WIDTH, lnv_length_dp(300.0f)));
    for (i = 0u; i < 2u; ++i) {
        LNV_CHECK_OK(lnv_node_create(re_.ui, LNV_WIDGET_PANEL, &re_.beside[i]));
        LNV_CHECK_OK(lnv_node_set_length(re_.ui, re_.beside[i], LNV_PROP_HEIGHT, lnv_length_dp(10.0f)));
        LNV_CHECK_OK(lnv_node_set_length(re_.ui, re_.beside[i], LNV_PROP_WIDTH, lnv_length_dp(20.0f)));
        LNV_CHECK_OK(lnv_node_append(re_.ui, col, re_.beside[i]));
        if (i == 0u) LNV_CHECK_OK(lnv_node_append(re_.ui, col, re_.view[v]));
    }
    other = col;
    if (where == 4u) {
        LNV_CHECK_OK(lnv_node_create(re_.ui, LNV_WIDGET_PANEL, &other));
        LNV_CHECK_OK(lnv_node_append(re_.ui, lnv_ui_root(re_.ui), other));
    } else if (where != 1u) {
        LnvNode place = lnv_ui_root(re_.ui);
        for (i = 0u; where == 3u && i < 2u; ++i) {
            LnvNode n = {0u};
            LNV_CHECK_OK(lnv_node_create(re_.ui, LNV_WIDGET_COLUMN, &n));
            if (i == 0u) LNV_CHECK_OK(lnv_node_set_enum(re_.ui, n, LNV_PROP_VISIBILITY, 2u));
            LNV_CHECK_OK(lnv_node_append(re_.ui, place, n));
            place = n;
        }
        LNV_CHECK_OK(lnv_node_append(re_.ui, place, col));
    }
    if (where >= 2u) {
        LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
        m.width = 300.0f;
        m.height = 400.0f;
        LNV_CHECK_OK(lnv_ui_viewport_create_(re_.ui, other, "Another", lnv_rect(0.0f, 0.0f, 300.0f, 400.0f), &m, &vp));
    }
    if (where == 1u || where == 4u) {
        LnvPopupDesc pd = lnv_popup_desc_default();
        pd.content = col;
        pd.placement = LNV_POPUP_CENTER;
        if (where == 4u) pd.anchor = other;
        LNV_CHECK_OK(lnv_ui_open_popup(re_.ui, &pd));
        LNV_CHECK_EQ_U64(LNV_VEC_AT(&re_.ui->popups, LnvUiPopupEntry_, 0u)->viewport, vp);
    }
    if (!again) LNV_CHECK_OK(re_set_delegate_(v, false));
    (void)re_settle_();
    LNV_CHECK_NEAR(lnv_node_bounds(re_.ui, re_.view[v]).y, 10.0f, 0.01f);

    re_.moves = how;
    if (again) re_tell_(&re_.model[0], LNV_LIST_CHANGE_UPDATE, 1u, 1u, 0u);
    else LNV_CHECK_OK(re_set_delegate_(v, true));
    (void)re_settle_();
    LNV_CHECK_EQ_INT((int)re_.moves, (int)M_NONE);
    col_r = lnv_node_bounds(re_.ui, col);
    view_r = lnv_node_bounds(re_.ui, re_.view[v]);
    same = fabsf(view_r.y - before) < 0.01f && fabsf(view_r.h - 90.0f) < 0.01f;
    if ((where == 1u || where == 4u) && fabsf(col_r.h - 90.0f - 2.0f * before) > 0.01f) same = false; /* and the popup is as high as that */
    if (how == M_HEIGHT || how == M_ALIGN) {
        for (i = 0u; i < 2u; ++i) {
            const LnvRect r = lnv_node_bounds(re_.ui, re_.beside[i]);
            if (fabsf(r.x - (how == M_ALIGN ? col_r.w - 20.0f : 0.0f)) > 0.01f || fabsf(r.h - before) > 0.01f ||
                fabsf(r.y - (i == 0u ? 0.0f : before + 90.0f)) > 0.01f) {
                same = false;
            }
        }
    }
    if (!same) printf("  view %u, place %u, change %u, again %u: not where they belong\n", (unsigned)v, (unsigned)where, (unsigned)how, (unsigned)again);
    if (how == M_REMOVE) {
        for (i = 0u; i < 2u; ++i) lnv_node_destroy(re_.ui, re_.beside[i]);
    }
    re_close_();
    return same;
}

static void test_rows_move_others(void)
{
    static const uint32_t views[] = {V_LIST, V_TILES, V_HEIGHTS, V_TREE, V_TABLE};
    uint32_t i, where, how, wrong = 0u;
    for (i = 0u; i < 5u; ++i) {
        for (where = 0u; where < 5u; ++where) {
            for (how = M_HEIGHT; how < M_COUNT; ++how) {
                wrong += re_rows_move_others_(views[i], where, how, false) ? 0u : 1u;
                if (views[i] <= V_HEIGHTS) continue; /* a list fills it at once, and not while it is laid out */
                wrong += re_rows_move_others_(views[i], where, how, true) ? 0u : 1u;
            }
        }
    }
    LNV_CHECK_EQ_U64(wrong, 0u);
}

/* ---- The functions of a widget class and of the host ----------------------------------------- */

typedef struct ReClass_ {
    LnvNode node[3];
    LnvNode other;
    int where;          /* the function that destroys them the next time it runs */
    bool replace;       /* the first of them is a popup, and another popup comes for it */
    uint32_t calls[4];
    LnvResult update;
} ReClass_;

enum { F_HIT, F_CURSOR, F_CHILDREN, F_INFO, F_COUNT };

static ReClass_ re_class_;

static LnvResult re_fn_popup_(LnvUi *ui, LnvNode content, uint32_t flags)
{
    LnvPopupDesc pd = lnv_popup_desc_default();
    pd.content = content;
    pd.placement = LNV_POPUP_CENTER;
    pd.flags = flags;
    return lnv_ui_open_popup(ui, &pd);
}

/* Nothing of the UI may go or be laid out while the library is in here. */
static void re_in_function_(LnvUi *ui, int where)
{
    uint32_t i;
    re_class_.calls[where]++;
    LNV_CHECK(ui->callback_depth > 0u);
    LNV_CHECK_EQ_INT(lnv_ui_update(ui), LNV_ERR_PRECONDITION);
    if (re_class_.where != where) return;
    re_class_.where = -1;
    for (i = 0u; i < 3u; ++i) lnv_node_destroy(ui, re_class_.node[i]);
    if (re_class_.replace) LNV_CHECK_OK(re_fn_popup_(ui, re_class_.other, 0u));
}

static bool re_fn_hit_test_(const LnvWidgetSelf *self, LnvVec2 p)
{
    re_in_function_(self->ui, F_HIT);
    return p.x >= 0.0f && p.y >= 0.0f && p.x < 100.0f && p.y < 40.0f;
}

static uint32_t re_fn_children_(const LnvWidgetSelf *self, uint32_t *out_sub_ids, uint32_t max)
{
    if (out_sub_ids != NULL && max > 0u) out_sub_ids[0] = 1u;
    re_in_function_(self->ui, F_CHILDREN);
    return 1u;
}

static LnvResult re_fn_info_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info)
{
    io_info->base.role = sub_id == 0u ? LNV_ROLE_LIST : LNV_ROLE_LIST_ITEM;
    re_in_function_(self->ui, F_INFO);
    return LNV_OK;
}

static LnvResult re_fn_cursor_(void *user, LnvSystemCursor cursor)
{
    LNV_UNUSED(cursor);
    re_in_function_(*(LnvUi **)user, F_CURSOR);
    return LNV_OK;
}

/* A widget of the application and the host destroy three nodes in each of their functions, in an update and in the functions
 * that only ask: the nodes stay until the library is done with them. */
static void test_reentry_widget_functions(void)
{
    static LnvUi *ui;
    static LnvWidgetCallbacks cb;
    int where, way;
    for (where = 0; where < F_COUNT; ++where) {
        /* 2, 3, 4: the nodes are three popups, which a button inside, a button outside or the mouse outside finds closed */
        /* 5: the same with one popup, for which another one is there then; 6: a screen reader asks */
        for (way = 0; way < (where == F_HIT ? 7 : 2); ++way) {
            const bool popups = way >= 2 && way <= 5;
            LnvTrackingAllocator tracker;
            LnvAllocStats left;
            LnvContextDesc cd = lnv_context_desc_default();
            LnvUiDesc ud = lnv_ui_desc_default();
            LnvUiFrameInfo fi = lnv_ui_frame_info_default();
            LnvUiHostServices host;
            LnvWidgetClassDesc d;
            LnvWidgetClassId id = 0u;
            LnvContext *ctx = NULL;
            LnvSemanticInfo info = lnv_semantic_info_init();
            LnvSemanticId kids[4];
            LnvEvent ev;
            uint32_t i;
            memset(&re_class_, 0, sizeof(re_class_));
            re_class_.where = -1;
            lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
            cd.allocator = &tracker.iface;
            LNV_CHECK_OK(lnv_context_create(&cd, &ctx));
            memset(&host, 0, sizeof(host));
            host.size = (uint32_t)sizeof(host);
            host.user = &ui;
            host.set_cursor = re_fn_cursor_;
            ud.host = &host;
            LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
            LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
            cb = lnv_widget_callbacks_init();
            cb.hit_test = re_fn_hit_test_;
            cb.semantic_virtual_children = re_fn_children_;
            cb.semantic_info = re_fn_info_;
            memset(&d, 0, sizeof(d));
            d.size = (uint32_t)sizeof(d);
            d.name = "ReClass";
            d.base = "Control";
            d.callbacks = &cb;
            LNV_CHECK_OK(lnv_ui_register_widget(ui, &d, &id));
            for (i = 0u; i < 3u; ++i) {
                LNV_CHECK_OK(lnv_node_create(ui, id, &re_class_.node[i]));
                LNV_CHECK_OK(lnv_node_set_length(ui, re_class_.node[i], LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
                LNV_CHECK_OK(lnv_node_set_length(ui, re_class_.node[i], LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
                LNV_CHECK_OK(lnv_node_set_enum(ui, re_class_.node[i], LNV_PROP_CURSOR, LNV_CURSOR_POINTER));
                if (popups && (way != 5 || i == 0u)) {
                    LNV_CHECK_OK(re_fn_popup_(ui, re_class_.node[i], LNV_POPUP_LIGHT_DISMISS));
                } else {
                    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), re_class_.node[i]));
                }
            }
            LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, &re_class_.other));
            re_class_.replace = way == 5;
            fi.width = 200.0f;
            fi.height = 200.0f;
            fi.time_ns = LNV_NS_PER_MS;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(ui));
            memset(re_class_.calls, 0, sizeof(re_class_.calls));
            re_class_.where = where;
            if (way == 6) {
                (void)lnv_ui_semantic_hit_test(ui, lnv_vec2(20.0f, 20.0f));
            } else if (way != 1) { /* in an update */
                memset(&ev, 0, sizeof(ev));
                ev.type = way == 0 || way == 4 ? LNV_EVENT_POINTER_MOVE : LNV_EVENT_POINTER_DOWN;
                ev.u.pointer.x = way == 2 ? 100.0f : 20.0f;
                ev.u.pointer.y = way == 2 ? 100.0f : 20.0f;
                LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
                fi.time_ns += 16 * LNV_NS_PER_MS;
                LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
                LNV_CHECK_OK(lnv_ui_update(ui));
            } else if (where == F_HIT) {
                const LnvNode hit = lnv_ui_hit_test(ui, lnv_vec2(20.0f, 20.0f));
                LNV_CHECK(hit.id == 0u || lnv_node_is_valid(ui, hit));
            } else if (where == F_CHILDREN) {
                (void)lnv_ui_semantic_children_ex(ui, lnv_semantic_id_node(re_class_.node[0]), kids, 4u);
            } else if (where == F_INFO) {
                (void)lnv_ui_semantic_info(ui, lnv_semantic_id_node(re_class_.node[0]), &info);
            }
            if (re_class_.where == where) {
                LNV_CHECK(way == 1 ? where == F_CURSOR : where > F_CURSOR); /* nobody asks for that then */
            } else {
                for (i = 0u; i < 3u; ++i) LNV_CHECK(!lnv_node_is_valid(ui, re_class_.node[i]));
            }
            LNV_CHECK_EQ_U64(ui->callback_depth, 0u);
            LNV_CHECK_EQ_U64(ui->deferred_destroys.count, 0u);
            if (way == 5) LNV_CHECK_EQ_U64(ui->popups.count, 1u);
            re_class_.where = -1;
            fi.time_ns += 16 * LNV_NS_PER_MS;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(ui));
            lnv_ui_destroy(ui);
            lnv_context_destroy(ctx);
            lnv_tracking_allocator_stats(&tracker, &left);
            LNV_CHECK_EQ_U64(left.live_count, 0u);
            lnv_tracking_allocator_destroy(&tracker);
            if (lnv_test_current_failed()) {
                printf("  function %d, way %d\n", where, way);
                return;
            }
        }
    }
}

static bool re_refuses_;

static LnvResult re_refusing_subscribe_(LnvListModel *m, LnvListModelChangedFn fn, void *user, uint64_t *out_token)
{
    return re_refuses_ ? LNV_ERR_OUT_OF_MEMORY : re_subscribe_(m, fn, user, out_token);
}

static uint32_t re_goodbyes_;

/* A row or a model hears that the UI goes, and the application does with it what it does at any other time. */
static void re_goodbye_(void)
{
    const uint32_t some[2] = {1u, 3u};
    const LnvNode view = re_.view[re_.target];
    LnvTheme *th = NULL;
    uint32_t v;
    re_goodbyes_++;
    for (v = re_.first_view; v < re_.end_view && v <= V_HEIGHTS; ++v) { /* those that have not gone yet, too, and softly */
        (void)lnv_list_view_scroll_to_index(re_.ui, re_.view[v], 11u, 0u, true);
        (void)lnv_list_view_scroll_to_index(re_.ui, re_.view[v], 0u, 0u, true);
    }
    if (re_.target <= V_HEIGHTS) {
        (void)lnv_list_view_scroll_to_index(re_.ui, view, 11u, 0u, false);
        (void)lnv_list_view_set_selection(re_.ui, view, some, 2u);
    } else if (re_.target == V_TREE) {
        (void)lnv_tree_view_select_node(re_.ui, view, 3u, true);
        (void)lnv_tree_view_expand(re_.ui, view, 3u);
    } else {
        (void)lnv_table_view_set_selected_row(re_.ui, view, 2u, false);
    }
    (void)lnv_node_set_float(re_.ui, view, LNV_PROP_OPACITY, 0.5f);
    LNV_CHECK_OK(lnv_theme_create_builtin(re_.ctx, LNV_BUILTIN_THEME_DARK, NULL, &th));
    (void)lnv_ui_set_theme(re_.ui, th);
    (void)lnv_node_set_theme(re_.ui, view, th);
    lnv_theme_release(th);
    (void)re_set_model_(re_.target, 1u);
    (void)re_set_delegate_(re_.target, true);
}

/* The whole UI goes, and the application uses the view in the unsubscribe that comes from that, the scrolling and the selection
 * too (KI-2048): nothing is left over (re_close_). */
static void test_reentry_ui_goes(void)
{
    static uint32_t seen;
    uint32_t v, all;
    for (all = 0u; all < 2u; ++all) {
        for (v = V_LIST; v <= V_TABLE; ++v) {
            if (all != 0u) LNV_REQUIRE(re_open_(1u, V_LIST, V_TABLE + 1u));
            else LNV_REQUIRE(re_open_(1u, v, v + 1u));
            re_.target = v;
            seen = re_goodbyes_;
            re_.goodbye = true;
            re_close_();
            LNV_CHECK(re_goodbyes_ > seen);
            if (lnv_test_current_failed()) {
                printf("  view %u, all %u\n", (unsigned)v, (unsigned)all);
                return;
            }
        }
    }
}

/* A view keeps its model when another one refuses, and has none left over when the same one refuses. */
static void test_reentry_refused_model(void)
{
    static const uint32_t views[] = {V_LIST, V_TABLE};
    LnvListModelVtbl vtbl = re_list_vtbl_;
    uint32_t i;
    vtbl.subscribe = re_refusing_subscribe_;
    for (i = 0u; i < 2u; ++i) {
        LNV_REQUIRE(re_open_(1u, views[i], views[i] + 1u));
        re_.model[1].list.vtbl = &vtbl;
        re_refuses_ = true;
        LNV_CHECK_EQ_INT(re_set_model_(views[i], 1u), LNV_ERR_OUT_OF_MEMORY);
        LNV_CHECK_OK(re_step_(16));
        LNV_CHECK(re_.model[0].lf[0] != NULL);
        re_matches_(views[i], re_.view[views[i]]);
        re_refuses_ = false;
        LNV_CHECK_OK(re_set_model_(views[i], 1u));
        LNV_CHECK_OK(re_set_model_(views[i], 1u)); /* the same again */
        LNV_CHECK_OK(re_step_(16));
        LNV_CHECK(re_.model[0].lf[0] == NULL);
        re_matches_(views[i], re_.view[views[i]]);
        re_close_();
    }
}

static void re_push_once_(LnvUi *ui, LnvUiEvent *event, void *user)
{
    uint32_t *count = (uint32_t *)user;
    LNV_UNUSED(event);
    if ((*count)++ == 0u) LNV_CHECK_OK(rc_toast_push_(ui, re_.view[V_TOAST]));
}

/* A toast that the application pushes while the others are cleared is a new one, and stays. */
static void test_reentry_toast_clear(void)
{
    LnvNode n, c;
    uint32_t count = 0u;
    LNV_REQUIRE(re_open_(1u, V_TOAST, V_TOAST + 1u));
    n = re_.view[V_TOAST];
    LNV_CHECK_OK(rc_toast_push_(re_.ui, n));
    LNV_CHECK_OK(rc_toast_push_(re_.ui, n));
    LNV_CHECK_OK(re_step_(16));
    c = lnv_node_first_child(re_.ui, n);
    LNV_CHECK_OK(lnv_node_focus(re_.ui, c, LNV_FOCUS_TAB));
    LNV_CHECK_OK(lnv_node_on(re_.ui, c, LNV_UI_EVENT_FOCUS_LOST, 0u, re_push_once_, &count, NULL));
    LNV_CHECK_OK(lnv_toast_host_clear(re_.ui, n));
    LNV_CHECK_EQ_U64(count, 1u);
    LNV_CHECK_EQ_INT(lnv_toast_host_dismiss(re_.ui, n, 1u), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(lnv_toast_host_dismiss(re_.ui, n, 2u), LNV_ERR_NOT_FOUND);
    LNV_CHECK_OK(lnv_toast_host_dismiss(re_.ui, n, 3u));
    re_close_();
}

LNV_TEST_SUITE(ui_widget_reentry) = {
    {"ui.pro.rows_without_memory", test_rows_without_memory},
    {"ui.pro.rows_refused", test_rows_refused},
    {"ui.pro.tree_expand_fails", test_tree_expand_fails},
    {"ui.pro.tree_more_than_fit", test_tree_more_than_fit},
    {"ui.pro.tree_height_without_memory", test_tree_height_without_memory},
    {"ui.pro.rows_selection_goes", test_selection_goes},
    {"ui.pro.rows_actions", test_row_actions},
    {"ui.pro.rows_primary_changes", test_rows_primary_changes},
    {"ui.pro.table_range", test_table_range},
    {"ui.pro.table_action_without_memory", test_table_action_without_memory},
    {"ui.pro.table_looks_for_its_rows", test_table_looks_for_its_rows},
    {"ui.pro.tree_waits_for_memory", test_tree_waits_for_memory},
    {"ui.pro.tree_key_without_memory", test_tree_key_without_memory},
    {"ui.pro.tree_model_never_rests", test_tree_model_never_rests},
    {"ui.pro.rows_move_others", test_rows_move_others},
    {"ui.pro.rows_removed_by_a_key", test_rows_removed_by_a_key},
    {"ui.pro.reentry_refused_model", test_reentry_refused_model},
    {"ui.pro.reentry_toast_clear", test_reentry_toast_clear},
    {"ui.pro.reentry_ui_goes", test_reentry_ui_goes},
    {"ui.pro.reentry_widget_functions", test_reentry_widget_functions},
    {"ui.pro.reentry_every_call", test_reentry_every_call},
    {"ui.pro.reentry_semantic_actions", test_reentry_semantic_actions},
    {"ui.pro.reentry_random", test_reentry_random},
    {"ui.pro.reentry_moves", test_reentry_moves},
    {"ui.pro.reentry_move_actions", test_reentry_move_actions},
    {"ui.pro.reentry_random_moves", test_reentry_random_moves},
};
LNV_TEST_SUITE_COUNT(ui_widget_reentry);
