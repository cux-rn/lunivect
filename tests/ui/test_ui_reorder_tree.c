/*
 * Lunivect UI tests - nodes of a TreeView that change places, with all that is below them (RFC-0040 §5.3, §8.2, §8.3 and §4.3).
 * What a tree has in common with the lists is in test_ui_reorder.c.
 * SPDX-License-Identifier: MIT
 */
#include "ui_drag_internal.h"
#include "ui_derived.h"
#include "lnv_test.h"
#include "lunivect/ui_pro.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* ==== The model ============================================================================== */

/* A node is a letter, and a tree is written as "a(b c(d)) e". */
#define TR_NODES 128u
#define TR_KIDS 24u

typedef struct TrUi TrUi;
typedef void (*TrHook)(TrUi *f);

typedef struct TrModel {
    LnvTreeModel base;                  /* first */
    uint8_t kids[TR_NODES][TR_KIDS];    /* [0]: the root */
    uint32_t count[TR_NODES];
    bool there[TR_NODES];
    struct {
        LnvTreeModelChangedFn fn;
        void *user;
    } subs[4];
    uint32_t asked;                     /* questions */
    uint32_t act_at;                    /* with this one of the next questions `act` happens; 0: never */
    TrHook act;
    TrUi *act_on;
} TrModel;

static void tr_asked(const LnvTreeModel *m)
{
    TrModel *q = (TrModel *)(uintptr_t)m;
    q->asked++;
    if (q->act_at > 0u && --q->act_at == 0u) q->act(q->act_on);
}

static uint32_t tr_count(const LnvTreeModel *m, uint64_t node)
{
    LNV_CHECK(node < TR_NODES && (node == 0u || ((const TrModel *)m)->there[node])); /* nobody asks for one that is gone */
    tr_asked(m);
    return node < TR_NODES ? ((const TrModel *)m)->count[node] : 0u;
}

static uint64_t tr_kid(const LnvTreeModel *m, uint64_t node, uint32_t index)
{
    const TrModel *q = (const TrModel *)m;
    tr_asked(m);
    return node < TR_NODES && index < q->count[node] ? q->kids[node][index] : 0u;
}

static bool tr_has_kids(const LnvTreeModel *m, uint64_t node)
{
    tr_asked(m);
    return node < TR_NODES && ((const TrModel *)m)->count[node] > 0u;
}

static LnvResult tr_subscribe(LnvTreeModel *m, LnvTreeModelChangedFn fn, void *user, uint64_t *out_token)
{
    TrModel *q = (TrModel *)m;
    uint32_t i;
    for (i = 0u; i < 4u; ++i) {
        if (q->subs[i].fn != NULL) continue;
        q->subs[i].fn = fn;
        q->subs[i].user = user;
        *out_token = i + 1u;
        return LNV_OK;
    }
    return LNV_ERR_LIMIT_EXCEEDED;
}

static void tr_unsubscribe(LnvTreeModel *m, uint64_t token) { ((TrModel *)m)->subs[token - 1u].fn = NULL; }

static const LnvTreeModelVtbl tr_vtbl = { (uint32_t)sizeof(LnvTreeModelVtbl), tr_count, tr_kid, tr_has_kids, NULL, tr_subscribe,
                                          tr_unsubscribe };

static void tr_model_init(TrModel *m, const char *text)
{
    uint8_t up[TR_NODES];
    uint32_t depth = 0u;
    uint8_t last = 0u;
    memset(m, 0, sizeof(*m));
    m->base.vtbl = &tr_vtbl;
    up[0] = 0u;
    for (; *text != '\0'; ++text) {
        if (*text == '(') {
            up[++depth] = last;
        } else if (*text == ')') {
            last = up[depth--];
        } else if (*text != ' ') {
            uint8_t parent = up[depth];
            last = (uint8_t)*text;
            m->kids[parent][m->count[parent]++] = last;
            m->there[last] = true;
        }
    }
}

static void tr_write(const TrModel *m, uint32_t node, char *out, size_t size, size_t *len)
{
    uint32_t i;
    for (i = 0u; i < m->count[node]; ++i) {
        uint8_t kid = m->kids[node][i];
        if (*len + 4u >= size) return;
        if (i > 0u) out[(*len)++] = ' ';
        out[(*len)++] = (char)kid;
        if (m->count[kid] > 0u) {
            out[(*len)++] = '(';
            tr_write(m, kid, out, size, len);
            if (*len + 2u < size) out[(*len)++] = ')';
        }
    }
    out[*len] = '\0';
}

static void tr_tell(TrModel *m, uint32_t kind, uint32_t parent, uint32_t index, uint32_t count)
{
    LnvTreeChange c;
    uint32_t i;
    memset(&c, 0, sizeof(c));
    c.kind = kind;
    c.parent_id = parent;
    c.index = index;
    c.count = count;
    for (i = 0u; i < 4u; ++i) {
        if (m->subs[i].fn != NULL) m->subs[i].fn(m->subs[i].user, &c);
    }
}

static uint32_t tr_parent(const TrModel *m, uint32_t node, uint32_t *out_index)
{
    uint32_t p, i;
    for (p = 0u; p < TR_NODES; ++p) {
        for (i = 0u; i < m->count[p]; ++i) {
            if (m->kids[p][i] != node) continue;
            if (out_index != NULL) *out_index = i;
            return p;
        }
    }
    return TR_NODES;
}

static bool tr_is_below(const TrModel *m, uint32_t node, uint32_t above) /* or the same */
{
    while (node != 0u && node < TR_NODES) {
        if (node == above) return true;
        node = tr_parent(m, node, NULL);
    }
    return false;
}

static void tr_insert(TrModel *m, uint32_t parent, uint32_t index, uint32_t node)
{
    memmove(&m->kids[parent][index + 1u], &m->kids[parent][index], m->count[parent] - index);
    m->kids[parent][index] = (uint8_t)node;
    m->count[parent]++;
    m->there[node] = true;
    tr_tell(m, LNV_TREE_CHANGE_CHILDREN_INSERT, parent, index, 1u);
}

static void tr_gone(TrModel *m, uint32_t node)
{
    uint32_t i;
    for (i = 0u; i < m->count[node]; ++i) tr_gone(m, m->kids[node][i]);
    m->count[node] = 0u;
    m->there[node] = false;
}

/* `keep`: it is about to come back somewhere else, with all that is below it. */
static void tr_remove(TrModel *m, uint32_t node, bool keep)
{
    uint32_t index = 0u, parent = tr_parent(m, node, &index);
    if (parent == TR_NODES) return;
    memmove(&m->kids[parent][index], &m->kids[parent][index + 1u], m->count[parent] - index - 1u);
    m->count[parent]--;
    if (!keep) tr_gone(m, node);
    tr_tell(m, LNV_TREE_CHANGE_CHILDREN_REMOVE, parent, index, 1u);
}

/* As an application does: `to` counts the children that are there before anything moves. */
static void tr_move(TrModel *m, const uint64_t *ids, uint32_t count, uint32_t parent, uint32_t to)
{
    uint32_t before = to < m->count[parent] ? m->kids[parent][to] : 0u, i, k;
    for (k = to; k < m->count[parent]; ++k) { /* the first one behind that place that stays */
        bool moves = false;
        for (i = 0u; i < count; ++i) moves = moves || ids[i] == m->kids[parent][k];
        before = m->kids[parent][k];
        if (!moves) break;
        before = 0u;
    }
    for (i = 0u; i < count; ++i) {
        uint32_t at = 0u;
        tr_remove(m, (uint32_t)ids[i], true);
        if (before == 0u || tr_parent(m, before, &at) != parent) at = m->count[parent];
        tr_insert(m, parent, at, (uint32_t)ids[i]);
    }
}

/* ==== Fixture ================================================================================= */

#define TR_ROW_H 20.0f
#define TR_INDENT 20.0f

enum { TR_IN_PREPARE = 0, TR_IN_OVER, TR_IN_DROP, TR_IN_FINISH, TR_IN_SELECT, TR_IN_BIND, TR_IN_CREATE, TR_INS };

struct TrUi {
    LnvTrackingAllocator tracker;
    LnvContext *ctx;
    LnvUi *ui;
    int64_t now;
    TrModel model;
    LnvNode board;
    LnvNode tree;
    LnvNode slot;                       /* another target, right of the tree */
    LnvLogSink sink;
    uint32_t warnings;
    LnvDragAction answer;               /* 0xFF: does not answer */
    bool moves;                         /* onDrop moves the nodes of the model */
    bool low;                           /* items are lower than the rows */
    bool no_memory;                     /* a frame may fail for that */
    char said[128];
    int32_t made;
    int32_t bound;                      /* a tree binds a row again without an end to the time before */
    uint32_t unbinds;
    uint32_t overs, leaves, drops, finishes, selections;
    LnvDropPlace place;                 /* of the last onDragOver or onDrop */
    LnvDragOverFlags flags;             /* all of the onDragOver so far */
    char log[2048];
    size_t len;
    TrHook hook[TR_INS];
};

static void tr_log(TrUi *f, const char *fmt, ...) LNV_PRINTF_FORMAT(2, 3);
static void tr_log(TrUi *f, const char *fmt, ...)
{
    va_list args;
    int n;
    if (f->len >= sizeof(f->log) - 1u) return;
    if (f->len > 0u) f->log[f->len++] = ' ';
    va_start(args, fmt);
    n = vsnprintf(f->log + f->len, sizeof(f->log) - f->len, fmt, args);
    va_end(args);
    if (n > 0) f->len += (size_t)n < sizeof(f->log) - f->len ? (size_t)n : sizeof(f->log) - f->len - 1u;
}

static void tr_expect_at(TrUi *f, int line, const char *want)
{
    f->log[f->len] = '\0';
    if (strcmp(f->log, want) != 0) lnv_test_failf(__FILE__, line, "heard:\n    %s\n  wanted:\n    %s", f->log, want);
    f->len = 0u;
    f->log[0] = '\0';
}
#define TR_EXPECT(f, want) tr_expect_at((f), __LINE__, (want))

static void tr_is_at(TrUi *f, int line, const char *want)
{
    char got[256] = "";
    size_t len = 0u;
    tr_write(&f->model, 0u, got, sizeof(got), &len);
    if (strcmp(got, want) != 0) lnv_test_failf(__FILE__, line, "the tree is\n    %s\n  wanted:\n    %s", got, want);
}
#define TR_IS(f, want) tr_is_at((f), __LINE__, (want))

static void tr_same_at(int line, const char *got, const char *want)
{
    if (strcmp(got, want) != 0) lnv_test_failf(__FILE__, line, "\"%s\", not \"%s\"", got, want);
}
#define TR_SAME(got, want) tr_same_at(__LINE__, (got), (want))

static void tr_hook(TrUi *f, uint32_t where)
{
    TrHook hook = f->hook[where];
    f->hook[where] = NULL; /* once */
    if (hook != NULL) hook(f);
}

/* "a:1<c": child 1 of a, in front of c. "a:1": behind its last child. ":2<f": of the root. "on c". "all": the control. */
static void tr_place_text(char out[32], const LnvDropPlace *p)
{
    char parent[2] = { 0, 0 }, key[3] = { 0, 0, 0 };
    if (p->parent != 0u) parent[0] = (char)p->parent;
    if (p->key != 0u) {
        key[0] = '<';
        key[1] = (char)p->key;
    }
    if (p->where == LNV_DROP_CONTROL) (void)snprintf(out, 32u, "all");
    else if (p->where == LNV_DROP_ON) (void)snprintf(out, 32u, "on %c", p->key != 0u ? (char)p->key : '?');
    else (void)snprintf(out, 32u, "%s:%u%s", parent, (unsigned)p->index, key);
}

static void tr_ids_text(char out[TR_NODES], const LnvDragItems *items)
{
    uint32_t i;
    for (i = 0u; i < items->count && i + 1u < TR_NODES; ++i) out[i] = (char)items->ids[i];
    out[i] = '\0';
}

/* What every handler can rely on, whatever the user and the model have done. */
static void tr_check(TrUi *f, const LnvDragItems *items, const LnvDropPlace *place, bool here)
{
    const TrModel *m = &f->model;
    uint32_t i, k;
    LNV_CHECK(items->ranges == NULL && items->range_count == 0u);
    LNV_CHECK((items->count > 0u) == (items->ids != NULL));
    if (items->ui != f->ui) return; /* of the model of another one */
    for (i = 0u; i < items->count; ++i) {
        LNV_CHECK(items->ids[i] < TR_NODES && m->there[items->ids[i]]);
        for (k = 0u; k < items->count; ++k) LNV_CHECK(i == k || !tr_is_below(m, (uint32_t)items->ids[i], (uint32_t)items->ids[k]));
    }
    if (place == NULL || !here || place->where == LNV_DROP_CONTROL) return;
    LNV_CHECK(place->parent < TR_NODES && (place->parent == 0u || m->there[place->parent]));
    LNV_CHECK(place->index <= m->count[place->parent]);
    LNV_CHECK_EQ_U64(place->key, place->index < m->count[place->parent] ? m->kids[place->parent][place->index] : 0u);
    LNV_CHECK(place->where != LNV_DROP_ON || place->key != 0u);
    for (i = 0u; i < items->count; ++i) { /* never into itself */
        LNV_CHECK(!tr_is_below(m, (uint32_t)place->parent, (uint32_t)items->ids[i]));
        LNV_CHECK(place->where != LNV_DROP_ON || !tr_is_below(m, (uint32_t)place->key, (uint32_t)items->ids[i]));
    }
}

static void tr_handler(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    TrUi *f = (TrUi *)user;
    const char *who = ev->current.id == f->tree.id ? "" : ev->current.id == f->slot.id ? "slot " : "board ";
    char place[32], ids[TR_NODES];
    switch (ev->type) {
    case LNV_UI_EVENT_DRAG_PREPARE: {
        const LnvDragPrepareEventArgs *a = (const LnvDragPrepareEventArgs *)ev->args;
        if (a->items->list.id == f->tree.id) tr_check(f, a->items, NULL, false);
        tr_ids_text(ids, a->items);
        tr_log(f, "prepare(%s%s)", who, ids);
        tr_hook(f, TR_IN_PREPARE);
        break;
    }
    case LNV_UI_EVENT_DRAG_OVER: {
        const LnvDragOverEventArgs *a = (const LnvDragOverEventArgs *)ev->args;
        f->overs++;
        f->flags |= a->flags;
        tr_check(f, a->items, &a->place, ev->current.id == f->tree.id);
        f->place = a->place;
        tr_place_text(place, &a->place);
        tr_ids_text(ids, a->items);
        tr_log(f, "over(%s%s%s %s)", who, place, (a->flags & LNV_DRAG_OVER_DWELL) != 0u ? " dwell" : "", ids);
        if (f->answer != 0xFFu) (void)lnv_ui_drop_accept(ui, f->answer & a->allowed, NULL);
        tr_hook(f, TR_IN_OVER);
        break;
    }
    case LNV_UI_EVENT_DRAG_LEAVE:
        f->leaves++;
        tr_log(f, "leave(%s)", who);
        break;
    case LNV_UI_EVENT_DROP: {
        const LnvDropEventArgs *a = (const LnvDropEventArgs *)ev->args;
        bool here = ev->current.id == f->tree.id;
        f->drops++;
        tr_check(f, a->items, &a->place, here);
        f->place = a->place;
        tr_place_text(place, &a->place);
        tr_ids_text(ids, a->items);
        tr_log(f, "drop(%s%s %s)", who, place, ids);
        if (f->moves && here && a->items->list.id == f->tree.id) {
            if (a->place.where == LNV_DROP_BEFORE) {
                tr_move(&f->model, a->items->ids, a->items->count, (uint32_t)a->place.parent, a->place.index);
            } else if (a->place.where == LNV_DROP_ON) {
                tr_move(&f->model, a->items->ids, a->items->count, (uint32_t)a->place.key, f->model.count[a->place.key]);
            }
        }
        tr_hook(f, TR_IN_DROP);
        break;
    }
    case LNV_UI_EVENT_DRAG_FINISH: {
        const LnvDragFinishEventArgs *a = (const LnvDragFinishEventArgs *)ev->args;
        f->finishes++;
        tr_ids_text(ids, a->items);
        tr_log(f, "finish(%s%s%s%s%s)", a->action == LNV_DRAG_ACTION_MOVE ? "move" : a->action == LNV_DRAG_ACTION_COPY ? "copy" : "none",
               a->remove_source ? " remove" : "", a->cancelled ? " cancelled" : "", ids[0] != '\0' ? " " : "", ids);
        tr_hook(f, TR_IN_FINISH);
        break;
    }
    case LNV_UI_EVENT_SELECTION_CHANGE:
        f->selections++;
        tr_hook(f, TR_IN_SELECT);
        break;
    default: break;
    }
}

static LnvResult tr_create(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out)
{
    TrUi *f = (TrUi *)user;
    LnvResult r = lnv_node_create(ui, LNV_WIDGET_TEXT, out);
    LNV_UNUSED(view_type);
    if (r != LNV_OK) return r;
    f->made++;
    if (f->low) (void)lnv_node_set_length(ui, *out, LNV_PROP_HEIGHT, lnv_length_dp(8.0f));
    tr_hook(f, TR_IN_CREATE);
    return LNV_OK;
}

static void tr_bind(LnvUi *ui, LnvNode node, const LnvTreeModel *model, uint64_t id, uint32_t depth, bool expanded, bool has_children,
                    void *user)
{
    TrUi *f = (TrUi *)user;
    char text[2] = { (char)id, 0 };
    LNV_UNUSED(depth);
    LNV_CHECK(id < TR_NODES && ((const TrModel *)model)->there[id]);
    LNV_CHECK(!expanded || has_children);
    f->bound++;
    (void)lnv_node_set_string(ui, node, LNV_PROP_TEXT, text);
    tr_hook(f, TR_IN_BIND);
}

static void tr_unbind(LnvUi *ui, LnvNode node, uint64_t id, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(node);
    LNV_CHECK(id != 0u && id < TR_NODES);
    ((TrUi *)user)->bound--;
    ((TrUi *)user)->unbinds++;
}

static void tr_heard(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    TrUi *f = (TrUi *)user;
    uint32_t i;
    LNV_UNUSED(ui);
    for (i = 0u; i < count; ++i) {
        if (events[i].kind == LNV_SEM_EVENT_LIVE_REGION) (void)snprintf(f->said, sizeof(f->said), "%s", events[i].announcement);
    }
}

static void tr_warned(void *user, const LnvLogRecord *record)
{
    TrUi *f = (TrUi *)user;
    if (record->level == LNV_LOG_WARN && strstr(record->message, "canReorder") != NULL) f->warnings++;
}

static void tr_step(TrUi *f, int64_t ms)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvResult r;
    f->now += ms * 1000000LL;
    fi.width = 400.0f;
    fi.height = 300.0f;
    fi.time_ns = f->now;
    LNV_CHECK_OK(lnv_ui_begin_frame(f->ui, &fi));
    r = lnv_ui_update(f->ui);
    LNV_CHECK(r == LNV_OK || (f->no_memory && r == LNV_ERR_OUT_OF_MEMORY));
}

static LnvNode tr_place_child(TrUi *f, LnvWidgetClassId widget, LnvRect r)
{
    LnvNode n = { 0u };
    LNV_CHECK_OK(lnv_node_create(f->ui, widget, &n));
    LNV_CHECK_OK(lnv_node_append(f->ui, f->board, n));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, n, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(r.x)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, n, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(r.y)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, n, LNV_PROP_WIDTH, lnv_length_dp(r.w)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, n, LNV_PROP_HEIGHT, lnv_length_dp(r.h)));
    return n;
}

static void tr_listen(TrUi *f, LnvNode node)
{
    static const LnvUiEventType types[] = { LNV_UI_EVENT_DRAG_PREPARE, LNV_UI_EVENT_DRAG_OVER,   LNV_UI_EVENT_DRAG_LEAVE,
                                            LNV_UI_EVENT_DROP,         LNV_UI_EVENT_DRAG_FINISH, LNV_UI_EVENT_SELECTION_CHANGE };
    size_t i;
    for (i = 0u; i < sizeof(types) / sizeof(types[0]); ++i) LNV_CHECK_OK(lnv_node_on(f->ui, node, types[i], 0u, tr_handler, f, NULL));
}

static void tr_make_tree(TrUi *f, LnvNode tree)
{
    LnvTreeViewDelegate dg = lnv_tree_view_delegate_default();
    dg.create_item = tr_create;
    dg.bind_item = tr_bind;
    dg.unbind_item = tr_unbind;
    dg.user = f;
    LNV_CHECK_OK(lnv_node_set_enum(f->ui, tree, LNV_PROP_SELECTION_MODE, 2u));
    LNV_CHECK_OK(lnv_node_set_bool(f->ui, tree, LNV_PROP_CAN_REORDER, true));
    LNV_CHECK_OK(lnv_node_set_float(f->ui, tree, LNV_PROP_ITEM_EXTENT, TR_ROW_H));
    LNV_CHECK_OK(lnv_node_set_float(f->ui, tree, LNV_PROP_INDENT, TR_INDENT));
    LNV_CHECK_OK(lnv_tree_view_set_delegate(f->ui, tree, &dg));
    LNV_CHECK_OK(lnv_tree_view_set_model(f->ui, tree, &f->model.base));
}

/* `text`: the tree; `open`: the nodes that are expanded. The tree is at (0, 0) and 200 by 200. */
static bool tr_open_with(TrUi *f, const char *text, const char *open, bool enable)
{
    LnvContextDesc desc = lnv_context_desc_default();
    memset(f, 0, sizeof(*f));
    f->answer = 0xFFu;
    f->moves = true;
    f->sink.size = (uint32_t)sizeof(f->sink);
    f->sink.write = tr_warned;
    f->sink.user = f;
    f->sink.min_level = LNV_LOG_WARN;
    lnv_tracking_allocator_init(&f->tracker, NULL);
    desc.log = &f->sink;
    desc.allocator = &f->tracker.iface;
    desc.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_CHECK_OK(lnv_context_create(&desc, &f->ctx));
    if (f->ctx == NULL) return false;
    LNV_CHECK_OK(lnv_ui_create(f->ctx, NULL, &f->ui));
    if (f->ui == NULL) return false;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO));
    if (enable) LNV_CHECK_OK(lnv_ui_enable_drag_drop(f->ui, NULL));
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(f->ui, tr_heard, f));
    tr_model_init(&f->model, text);
    LNV_CHECK_OK(lnv_node_create(f->ui, LNV_WIDGET_ABSOLUTE, &f->board));
    LNV_CHECK_OK(lnv_node_append(f->ui, lnv_ui_root(f->ui), f->board));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, f->board, LNV_PROP_WIDTH, lnv_length_dp(400.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, f->board, LNV_PROP_HEIGHT, lnv_length_dp(300.0f)));
    f->tree = tr_place_child(f, LNV_WIDGET_TREE_VIEW, lnv_rect(0.0f, 0.0f, 200.0f, 200.0f));
    f->slot = tr_place_child(f, LNV_WIDGET_PANEL, lnv_rect(300.0f, 0.0f, 80.0f, 80.0f));
    LNV_CHECK_OK(lnv_node_set_string(f->ui, f->slot, LNV_PROP_DROP_TYPES, "text/plain"));
    tr_make_tree(f, f->tree);
    for (; *open != '\0'; ++open) LNV_CHECK_OK(lnv_tree_view_expand(f->ui, f->tree, (uint64_t)*open));
    tr_listen(f, f->tree);
    tr_listen(f, f->slot);
    tr_step(f, 16);
    f->len = 0u;
    return true;
}

static bool tr_open(TrUi *f, const char *text, const char *open) { return tr_open_with(f, text, open, true); }

static void tr_close(TrUi *f)
{
    LnvAllocStats stats;
    memset(f->hook, 0, sizeof(f->hook));
    f->model.act_at = 0u;
    lnv_ui_destroy(f->ui);
    lnv_context_destroy(f->ctx);
    lnv_tracking_allocator_stats(&f->tracker, &stats);
    LNV_CHECK_EQ_U64(stats.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&f->tracker);
}

/* ---- input */

static void tr_pointer(TrUi *f, LnvEventType type, LnvPointerType kind, float x, float y, LnvKeyMods mods)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = f->now;
    ev.u.pointer.pointer_type = kind;
    ev.u.pointer.pointer_id = kind == LNV_POINTER_TOUCH ? 7u : 0u;
    ev.u.pointer.button = type == LNV_EVENT_POINTER_MOVE ? LNV_BUTTON_NONE : LNV_BUTTON_LEFT;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    ev.u.pointer.mods = mods;
    ev.u.pointer.clicks = 1u;
    (void)lnv_ui_push_event(f->ui, &ev);
}

static void tr_down(TrUi *f, float x, float y, LnvKeyMods mods)
{
    tr_pointer(f, LNV_EVENT_POINTER_DOWN, LNV_POINTER_MOUSE, x, y, mods);
    tr_step(f, 16);
}

static void tr_to(TrUi *f, float x, float y)
{
    tr_pointer(f, LNV_EVENT_POINTER_MOVE, LNV_POINTER_MOUSE, x, y, 0u);
    tr_step(f, 16);
}

static void tr_up(TrUi *f, float x, float y)
{
    tr_pointer(f, LNV_EVENT_POINTER_UP, LNV_POINTER_MOUSE, x, y, 0u);
    tr_step(f, 16);
}

static void tr_key(TrUi *f, LnvKey key, LnvKeyMods mods)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = f->now;
    ev.u.key.key = key;
    ev.u.key.mods = mods;
    (void)lnv_ui_push_event(f->ui, &ev);
    ev.type = LNV_EVENT_KEY_UP;
    (void)lnv_ui_push_event(f->ui, &ev);
    tr_step(f, 16);
}

/* The row of a node that is in view, as the user sees it; TR_NODES: it is not. */
static uint32_t tr_row(const TrUi *f, char node)
{
    uint32_t count = 0u, i;
    LNV_CHECK_OK(lnv_tree_view_visible_count(f->ui, f->tree, &count));
    for (i = 0u; i < count; ++i) {
        uint64_t id = 0u;
        LNV_CHECK_OK(lnv_tree_view_get_visible_node(f->ui, f->tree, i, &id, NULL));
        if (id == (uint64_t)node) return i;
    }
    return TR_NODES;
}

/* `part` of the height of the row of `node`, 0 .. 1. Nothing is scrolled. */
static float tr_y(const TrUi *f, char node, float part)
{
    uint32_t row = tr_row(f, node);
    if (row == TR_NODES) lnv_test_failf(__FILE__, __LINE__, "%c is not in view", node);
    return ((float)row + part) * TR_ROW_H;
}

#define TR_X 150.0f /* right of all that is indented */
#define TR_WIDTH 200.0f

static void tr_click(TrUi *f, char node, LnvKeyMods mods)
{
    float y = tr_y(f, node, 0.5f);
    tr_down(f, TR_X, y, mods);
    tr_up(f, TR_X, y);
}

/* Press `node`, and go far enough for a drag to begin. */
static void tr_lift(TrUi *f, char node)
{
    float y = tr_y(f, node, 0.5f);
    tr_down(f, TR_X, y, 0u);
    tr_to(f, TR_X + 9.0f, y);
}

static void tr_drop(TrUi *f, char node, float part)
{
    float y = tr_y(f, node, part);
    tr_to(f, TR_X, y);
    tr_up(f, TR_X, y);
}

static const char *tr_selected(TrUi *f, char out[TR_NODES]) /* in the order of the letters */
{
    uint64_t ids[TR_NODES];
    uint32_t total = 0u, i, c, len = 0u;
    LNV_CHECK_OK(lnv_tree_view_get_selected(f->ui, f->tree, ids, TR_NODES, &total));
    for (c = 0u; c < TR_NODES; ++c) {
        for (i = 0u; i < total && i < TR_NODES; ++i) {
            if (ids[i] == c) out[len++] = (char)c;
        }
    }
    out[len] = '\0';
    return out;
}
#define TR_SELECTED(f, want)                                                                                                   \
    do {                                                                                                                       \
        char tr_text_[TR_NODES];                                                                                               \
        TR_SAME(tr_selected((f), tr_text_), (want));                                                                           \
    } while (0)

static bool tr_dragging(const TrUi *f) { return lnv_uidrag_get_(f->ui)->own != NULL; }

static void tr_place_is(TrUi *f, int line, float x, float y, const char *want)
{
    char got[32];
    uint32_t overs = f->overs, leaves = f->leaves;
    tr_to(f, x + 1.0f, y); /* one more move, so that there is an event also if it has been there before */
    tr_to(f, x, y);
    if (f->overs == overs) (void)snprintf(got, sizeof(got), f->leaves != leaves || f->overs == 0u ? "-" : "?");
    else if (lnv_uidrag_get_(f->ui)->asks.count == 0u) (void)snprintf(got, sizeof(got), "-");
    else tr_place_text(got, &f->place);
    if (strcmp(got, want) != 0) lnv_test_failf(__FILE__, line, "at %.0f, %.0f: %s, not %s", (double)x, (double)y, got, want);
}
#define TR_PLACE(f, x, node, part, want) tr_place_is((f), __LINE__, (x), tr_y((f), (node), (part)), (want))

static void tr_mark_is(TrUi *f, int line, float x, float y, float w, float h)
{
    const LnvUiDrag_ *d = lnv_uidrag_get_(f->ui);
    LnvRect m = d->asks.count > 0u ? LNV_VEC_AT(&d->asks, LnvUiDropAsk_, 0u)->mark : lnv_rect(-1.0f, -1.0f, -1.0f, -1.0f);
    if (fabsf(m.x - x) > 0.01f || fabsf(m.y - y) > 0.01f || fabsf(m.w - w) > 0.01f || fabsf(m.h - h) > 0.01f) {
        lnv_test_failf(__FILE__, line, "the mark is %.1f %.1f %.1f %.1f, not %.1f %.1f %.1f %.1f", (double)m.x, (double)m.y, (double)m.w,
                       (double)m.h, (double)x, (double)y, (double)w, (double)h);
    }
}
#define TR_MARK(f, x, y, w, h) tr_mark_is((f), __LINE__, (x), (y), (w), (h))

/* Where the items of a node at `depth` begin, and in the middle of the indentation before that. */
static float tr_lead(uint32_t depth) { return 6.0f + (float)depth * TR_INDENT; }

/* ==== Every way to move nodes ================================================================ */

static void test_tree_every_way(void)
{
    enum { MOUSE, PEN, TOUCH, KEY, COMMAND, READER, WAYS };
    int way;
    for (way = 0; way < WAYS; ++way) {
        TrUi f;
        bool pointer = way <= TOUCH;
        float from, to;
        if (!tr_open(&f, "a(b(x) c d) e", "ab")) return;
        from = tr_y(&f, 'b', 0.5f);
        to = tr_y(&f, 'c', 0.9f);
        if (way == MOUSE || way == PEN) {
            LnvPointerType type = way == PEN ? LNV_POINTER_PEN : LNV_POINTER_MOUSE;
            tr_pointer(&f, LNV_EVENT_POINTER_DOWN, type, TR_X, from, 0u);
            tr_pointer(&f, LNV_EVENT_POINTER_MOVE, type, TR_X, to, 0u);
            tr_step(&f, 16);
            tr_pointer(&f, LNV_EVENT_POINTER_UP, type, TR_X, to, 0u);
        } else if (way == TOUCH) {
            tr_pointer(&f, LNV_EVENT_POINTER_DOWN, LNV_POINTER_TOUCH, TR_X, from, 0u);
            tr_step(&f, 600);
            tr_pointer(&f, LNV_EVENT_POINTER_MOVE, LNV_POINTER_TOUCH, TR_X, to, 0u);
            tr_step(&f, 16);
            tr_pointer(&f, LNV_EVENT_POINTER_UP, LNV_POINTER_TOUCH, TR_X, to, 0u);
        } else {
            tr_click(&f, 'b', 0u);
            f.len = 0u;
            if (way == KEY) {
                tr_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
            } else if (way == COMMAND) {
                LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.tree, 1));
            } else {
                LnvSemanticId id = lnv_semantic_id_node(f.tree);
                id.sub_id = tr_row(&f, 'b') + 1u;
                LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, id, LNV_SEM_ACTION_MOVE_FORWARD, NULL));
            }
        }
        tr_step(&f, 16);
        TR_EXPECT(&f, pointer ? "prepare(b) over(a:2<d b) drop(a:2<d b) finish(move b)" : "over(a:2<d b) drop(a:2<d b)");
        TR_IS(&f, "a(c b(x) d) e");
        TR_SELECTED(&f, "b");
        TR_SAME(f.said, "Moved to 2 of 3");
        LNV_CHECK(tr_row(&f, 'x') == tr_row(&f, 'b') + 1u); /* still open */
        LNV_CHECK(!tr_dragging(&f));
        tr_close(&f);
    }
}

/* ==== Where they go ========================================================================== */

static void test_tree_places(void)
{
    TrUi f;
    if (!tr_open(&f, "a(b c(d) e) f(g) h", "ac")) return; /* a b c d e f h */
    tr_lift(&f, 'h');
    TR_PLACE(&f, TR_X, 'a', 0.1f, ":0<a");
    TR_PLACE(&f, TR_X, 'a', 0.3f, "on a");
    TR_PLACE(&f, TR_X, 'a', 0.7f, "on a");
    TR_PLACE(&f, TR_X, 'a', 0.9f, "a:0<b"); /* below an open node: its first child */
    TR_PLACE(&f, TR_X, 'b', 0.1f, "a:0<b");
    TR_PLACE(&f, TR_X, 'b', 0.5f, "on b");
    TR_PLACE(&f, TR_X, 'b', 0.9f, "a:1<c");
    TR_PLACE(&f, TR_X, 'c', 0.1f, "a:1<c");
    TR_PLACE(&f, TR_X, 'c', 0.9f, "c:0<d");
    TR_PLACE(&f, TR_X, 'd', 0.1f, "c:0<d");
    TR_PLACE(&f, TR_X, 'd', 0.9f, "c:1");
    TR_PLACE(&f, TR_X, 'e', 0.1f, "a:2<e"); /* in front of e, wherever the pointer is along the row */
    TR_PLACE(&f, TR_X, 'e', 0.9f, "a:3");
    TR_PLACE(&f, TR_X, 'f', 0.1f, ":1<f");
    TR_PLACE(&f, TR_X, 'f', 0.5f, "on f");
    TR_PLACE(&f, TR_X, 'f', 0.9f, ":2<h"); /* it is closed: behind it */
    tr_place_is(&f, __LINE__, TR_X, 190.0f, ":3"); /* below all of them: the end of the first level */
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.tree, LNV_PROP_DROP_PLACES, LNV_PROP_DROP_PLACES_BEFORE));
    TR_PLACE(&f, TR_X, 'b', 0.4f, "a:0<b");
    TR_PLACE(&f, TR_X, 'b', 0.6f, "a:1<c");
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.tree, LNV_PROP_DROP_PLACES, LNV_PROP_DROP_PLACES_ON));
    TR_PLACE(&f, TR_X, 'b', 0.1f, "on b");
    TR_PLACE(&f, TR_X, 'b', 0.9f, "on b");
    TR_PLACE(&f, TR_X, 'h', 0.5f, "-");
    tr_place_is(&f, __LINE__, TR_X, 190.0f, "all");
    TR_PLACE(&f, TR_X, 'd', 0.5f, "on d");
    f.len = 0u;
    tr_up(&f, TR_X, tr_y(&f, 'd', 0.5f));
    TR_EXPECT(&f, "drop(on d h) finish(move h)");
    TR_IS(&f, "a(b c(d(h)) e) f(g)");
    TR_SAME(f.said, "Dropped 1 items");
    tr_close(&f);
}

/* Below the last child of a node, further left means further out. */
static void test_tree_levels(void)
{
    TrUi f;
    int pass;
    if (!tr_open(&f, "a(b(c(d))) e", "abc")) return; /* a b c d e */
    tr_lift(&f, 'e');
    TR_PLACE(&f, tr_lead(3u) + 5.0f, 'd', 0.9f, "c:1");
    TR_MARK(&f, tr_lead(3u), 80.0f, 200.0f - tr_lead(3u), 0.0f);
    TR_PLACE(&f, tr_lead(3u) - 1.0f, 'd', 0.9f, "b:1");
    TR_MARK(&f, tr_lead(2u), 80.0f, 200.0f - tr_lead(2u), 0.0f);
    TR_PLACE(&f, tr_lead(2u) + 1.0f, 'd', 0.9f, "b:1");
    TR_PLACE(&f, tr_lead(1u) + 10.0f, 'd', 0.9f, "a:1");
    TR_PLACE(&f, tr_lead(0u) + 10.0f, 'd', 0.9f, ":1<e");
    TR_PLACE(&f, 1.0f, 'd', 0.9f, ":1<e");
    TR_MARK(&f, tr_lead(0u), 80.0f, 200.0f - tr_lead(0u), 0.0f);
    TR_PLACE(&f, 1.0f, 'd', 0.1f, "c:0<d"); /* the upper edge belongs to the row */
    TR_PLACE(&f, 1.0f, 'c', 0.9f, "c:0<d"); /* and so does what is below an open one */
    TR_MARK(&f, tr_lead(3u), 60.0f, 200.0f - tr_lead(3u), 0.0f);
    tr_close(&f);
    /* Its next brother or sister is there: no other level. An inner one only goes as far out as what follows. */
    if (!tr_open(&f, "a(b(c d) e) f", "ab")) return; /* a b c d e f */
    tr_lift(&f, 'f');
    TR_PLACE(&f, 1.0f, 'c', 0.9f, "b:1<d");
    TR_PLACE(&f, 1.0f, 'd', 0.9f, "a:1<e");
    TR_PLACE(&f, tr_lead(2u) + 1.0f, 'd', 0.9f, "b:2");
    /* The one that is dragged goes further out as well, from where it is. */
    TR_PLACE(&f, 1.0f, 'f', 0.9f, ":2");
    tr_up(&f, 1.0f, tr_y(&f, 'f', 0.9f));
    LNV_CHECK_EQ_U64(f.drops, 0u);
    for (pass = 0; pass < 3; ++pass) {
        tr_lift(&f, 'd');
        f.len = 0u;
        tr_to(&f, pass == 0 ? tr_lead(2u) + 2.0f : tr_lead(1u) + 2.0f, tr_y(&f, 'd', 0.8f));
        tr_up(&f, pass == 0 ? tr_lead(2u) + 2.0f : tr_lead(1u) + 2.0f, tr_y(&f, 'd', 0.8f));
        TR_EXPECT(&f, pass == 0 ? "over(b:2 d) leave() finish(none d)"
                                : pass == 1 ? "over(a:1<e d) drop(a:1<e d) finish(move d)" : "over(a:2<e d) leave() finish(none d)");
    }
    TR_IS(&f, "a(b(c) d e) f");
    tr_close(&f);
    /* A node that is open without a child: into it, or behind it. */
    if (!tr_open(&f, "a(b(c) d) e", "ab")) return;
    tr_remove(&f.model, 'c', false);
    tr_step(&f, 16);
    tr_lift(&f, 'e');
    TR_PLACE(&f, TR_X, 'b', 0.9f, "a:1<d");
    tr_close(&f);
}

static void test_tree_right_to_left(void)
{
    TrUi f;
    if (!tr_open(&f, "a(b(c)) e", "ab")) return; /* a b c e */
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.tree, LNV_PROP_DIRECTION, 2u));
    tr_step(&f, 16);
    tr_down(&f, 50.0f, tr_y(&f, 'e', 0.5f), 0u);
    tr_to(&f, 60.0f, tr_y(&f, 'e', 0.5f));
    TR_PLACE(&f, 200.0f - tr_lead(2u) - 5.0f, 'c', 0.9f, "b:1");
    TR_MARK(&f, 0.0f, 60.0f, 200.0f - tr_lead(2u), 0.0f);
    TR_PLACE(&f, 200.0f - tr_lead(1u) - 5.0f, 'c', 0.9f, "a:1");
    TR_PLACE(&f, 195.0f, 'c', 0.9f, ":1<e");
    TR_MARK(&f, 0.0f, 60.0f, 200.0f - tr_lead(0u), 0.0f);
    tr_close(&f);
}

/* It never goes into itself, nor into anything below it, and letting it go there changes nothing. */
static void test_tree_not_into_itself(void)
{
    static const char *const rows = "abcd";
    int i, k;
    TrUi f;
    for (k = 0; k < 3; ++k) {
        for (i = 0; i < 12; ++i) {
            char at = rows[i / 3];
            float part = i % 3 == 0 ? 0.1f : i % 3 == 1 ? 0.5f : 0.9f;
            if (!tr_open(&f, "a(b(c) d) e", "ab")) return; /* a b c d e */
            LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.tree, LNV_PROP_DROP_PLACES, (uint32_t)k));
            tr_lift(&f, 'a');
            f.said[0] = '\0';
            tr_drop(&f, at, part);
            LNV_CHECK_EQ_U64(f.drops, 0u);
            LNV_CHECK_EQ_U64(f.finishes, 1u);
            TR_IS(&f, "a(b(c) d) e");
            TR_SAME(f.said, k == 1 ? "Cannot drop here" : "");
            tr_close(&f);
        }
    }
    /* Next to it, where its last child is above. */
    if (!tr_open(&f, "a(b(c) d) e f", "ab")) return;
    tr_lift(&f, 'a');
    TR_PLACE(&f, TR_X, 'e', 0.1f, ":1<e");
    TR_PLACE(&f, TR_X, 'e', 0.5f, "on e");
    tr_drop(&f, 'e', 0.9f);
    TR_IS(&f, "e a(b(c) d) f");
    /* Its own parent is no obstacle: that is for the application. */
    tr_lift(&f, 'b');
    f.len = 0u;
    tr_drop(&f, 'a', 0.5f);
    TR_EXPECT(&f, "over(on a b) drop(on a b) finish(move b)");
    TR_IS(&f, "e a(d b(c)) f");
    tr_close(&f);
}

static void tr_do_c_into_a(TrUi *f)
{
    const uint64_t c = 'c';
    tr_move(&f->model, &c, 1u, 'a', 0u);
}

/* The node that it is over goes into what is dragged: after the last frame, or in the last onDragOver. */
static void test_tree_goes_into_what_is_dragged(void)
{
    static const float parts[] = { 0.1f, 0.5f, 0.9f };
    int when, i;
    for (when = 0; when < 2; ++when) {
        for (i = 0; i < 3; ++i) {
            TrUi f;
            float y;
            if (!tr_open(&f, "a(b) c(d e) f", "ac")) return;
            tr_lift(&f, 'a');
            y = tr_y(&f, 'e', parts[i]);
            tr_to(&f, TR_X, y);
            f.said[0] = '\0';
            if (when == 0) tr_do_c_into_a(&f);
            else f.hook[TR_IN_OVER] = tr_do_c_into_a;
            tr_up(&f, TR_X, y + 0.5f);
            tr_step(&f, 16);
            LNV_CHECK_EQ_U64(f.drops, 0u);
            LNV_CHECK_EQ_U64(f.finishes, 1u);
            TR_IS(&f, "a(c(d e) b) f"); /* and not a ring of a and c, which nothing leads to */
            LNV_CHECK(!tr_dragging(&f));
            tr_close(&f);
        }
    }
}

/* Another view of the same tree knows as well what is below what is dragged. */
static void test_tree_not_into_itself_elsewhere(void)
{
    TrUi f;
    LnvNode other;
    if (!tr_open(&f, "a(b(c) d) e", "ab")) return;
    LNV_CHECK_OK(lnv_node_set_length(f.ui, f.slot, LNV_PROP_WIDTH, lnv_length_dp(10.0f)));
    other = tr_place_child(&f, LNV_WIDGET_TREE_VIEW, lnv_rect(200.0f, 0.0f, 200.0f, 200.0f));
    tr_make_tree(&f, other);
    LNV_CHECK_OK(lnv_node_set_string(f.ui, other, LNV_PROP_DROP_TYPES, "text/plain"));
    LNV_CHECK_OK(lnv_tree_view_expand(f.ui, other, 'a'));
    LNV_CHECK_OK(lnv_tree_view_expand(f.ui, other, 'b'));
    tr_step(&f, 16);
    {
        static const float parts[3] = { 0.1f, 0.5f, 0.9f };
        static const char *const want[15] = { ":0<a", "-", "-", "-", "-", "-", "-", "-", "-", "-", "-", ":1<e", ":1<e", "on e", ":2" };
        LnvUiDragDesc desc = lnv_ui_drag_desc_default();
        int i;
        desc.text = "a";
        desc.allowed = LNV_DRAG_ACTION_MOVE;
        tr_down(&f, TR_X, 10.0f, 0u);
        LNV_CHECK_OK(lnv_ui_start_drag(f.ui, f.tree, &desc));
        for (i = 0; i < 15; ++i) {
            const LnvUiDrag_ *d = lnv_uidrag_get_(f.ui);
            char got[32] = "-";
            /* Far left: below the last child it goes out to where there is no harm. */
            tr_to(&f, i % 3 == 2 ? 201.0f : 350.0f, ((float)(i / 3) + parts[i % 3]) * TR_ROW_H);
            if (d->asks.count > 0u) tr_place_text(got, &LNV_VEC_AT(&d->asks, LnvUiDropAsk_, 0u)->place);
            if (strcmp(got, want[i]) != 0) lnv_test_failf(__FILE__, __LINE__, "%d: %s, not %s", i, got, want[i]);
        }
    }
    LNV_CHECK_OK(lnv_ui_cancel_drag(f.ui));
    LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, other, NULL));
    tr_close(&f);
}

/* ==== Which nodes ============================================================================ */

static void test_tree_several(void)
{
    TrUi f;
    if (!tr_open(&f, "a(b(c) d) e(g) f h", "abe")) return; /* a b c d e g f h */
    tr_click(&f, 'c', 0u);
    tr_click(&f, 'b', LNV_MOD_CTRL);
    tr_click(&f, 'g', LNV_MOD_CTRL);
    tr_click(&f, 'f', LNV_MOD_CTRL);
    TR_SELECTED(&f, "bcfg");
    tr_lift(&f, 'g');
    TR_EXPECT(&f, "prepare(bgf) over(e:1 bgf)"); /* c goes with b; from top to bottom */
    LNV_CHECK_EQ_U64(lnv_uidrag_get_(f.ui)->own->shown, 3u);
    tr_drop(&f, 'h', 0.9f);
    TR_IS(&f, "a(d) e h b(c) g f");
    TR_SELECTED(&f, "bcfg");
    TR_SAME(f.said, "Moved to 4 of 6");
    tr_close(&f);
    /* Several that follow each other can be put back; with a gap between them they come together. */
    if (!tr_open(&f, "a b c d", "")) return;
    tr_click(&f, 'b', 0u);
    tr_click(&f, 'c', LNV_MOD_SHIFT);
    tr_lift(&f, 'b');
    tr_drop(&f, 'c', 0.9f);
    LNV_CHECK_EQ_U64(f.drops, 0u);
    tr_lift(&f, 'b');
    tr_drop(&f, 'a', 0.9f);
    LNV_CHECK_EQ_U64(f.drops, 0u);
    tr_click(&f, 'a', 0u);
    tr_click(&f, 'c', LNV_MOD_CTRL);
    tr_lift(&f, 'c');
    tr_drop(&f, 'c', 0.1f);
    LNV_CHECK_EQ_U64(f.drops, 1u);
    TR_IS(&f, "b a c d");
    tr_close(&f);
    /* A brother or sister is no part of it, however much alike they are: these two are not one block. */
    if (!tr_open(&f, "a(b) c(d)", "ac")) return; /* a b c d */
    tr_click(&f, 'b', 0u);
    tr_click(&f, 'c', LNV_MOD_CTRL);
    tr_lift(&f, 'c');
    f.len = 0u;
    tr_drop(&f, 'c', 0.1f);
    TR_EXPECT(&f, "over(:1<c bc) drop(:1<c bc) finish(move bc)");
    TR_IS(&f, "a b c(d)");
    tr_close(&f);
    /* One below a node that is closed is not to be seen, and stays. */
    if (!tr_open(&f, "a(b) c d", "a")) return;
    tr_click(&f, 'b', 0u);
    LNV_CHECK_OK(lnv_tree_view_collapse(f.ui, f.tree, 'a'));
    tr_step(&f, 16);
    tr_click(&f, 'c', LNV_MOD_CTRL);
    TR_SELECTED(&f, "bc");
    tr_lift(&f, 'c');
    f.len = 0u;
    tr_drop(&f, 'd', 0.9f);
    TR_EXPECT(&f, "over(:3 c) drop(:3 c) finish(move c)");
    TR_IS(&f, "a(b) d c");
    tr_close(&f);
}

/* Which rows look as if they were lifted: all that go. */
static void tr_lifted(const TrUi *f, char out[TR_NODES])
{
    LnvNode c = lnv_node_first_child(f->ui, f->tree);
    uint32_t row = 0u, count = 0u, len = 0u;
    LNV_CHECK_OK(lnv_tree_view_visible_count(f->ui, f->tree, &count));
    for (row = 0u; row < count; ++row) {
        uint64_t id = 0u;
        LNV_CHECK_OK(lnv_tree_view_get_visible_node(f->ui, f->tree, row, &id, NULL));
        for (c = lnv_node_first_child(f->ui, f->tree); c.id != 0u; c = lnv_node_next_sibling(f->ui, c)) {
            const char *text = lnv_node_get_string(f->ui, c, LNV_PROP_TEXT, NULL);
            const LnvUiNode_ *n = lnv_ui_get_node_(f->ui, c);
            if (text == NULL || (uint64_t)text[0] != id || n->layout_cache.visibility != 0u) continue;
            if ((n->states & LNV_STATE_DRAGGED) != 0u) out[len++] = (char)id;
        }
    }
    out[len] = '\0';
}

static void test_tree_lifted(void)
{
    TrUi f;
    char got[TR_NODES];
    if (!tr_open(&f, "a(b(c d) e) f", "ab")) return;
    tr_lift(&f, 'b');
    tr_lifted(&f, got);
    TR_SAME(got, "bcd");
    LNV_CHECK_OK(lnv_tree_view_collapse(f.ui, f.tree, 'b'));
    tr_step(&f, 16);
    tr_lifted(&f, got);
    TR_SAME(got, "b");
    LNV_CHECK_OK(lnv_tree_view_expand(f.ui, f.tree, 'b'));
    tr_insert(&f.model, 0u, 0u, 'z');
    tr_step(&f, 16);
    tr_lifted(&f, got);
    TR_SAME(got, "bcd");
    LNV_CHECK_OK(lnv_ui_cancel_drag(f.ui));
    tr_step(&f, 16);
    tr_lifted(&f, got);
    TR_SAME(got, "");
    tr_close(&f);
}

/* ==== The picture ============================================================================ */

static void test_tree_picture(void)
{
    TrUi f;
    LnvVec2 size = { 0.0f, 0.0f }, hot = { 0.0f, 0.0f };
    int32_t bound;
    int pass;
    for (pass = 0; pass < 2; ++pass) {
        const LnvUiRowPart_ *part;
        LnvRect shown;
        if (!tr_open(&f, "a(b(c)) d", "ab")) return;
        f.low = pass == 1; /* then it is in the middle of its row, there as here */
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.tree, LNV_PROP_DIRECTION, 1u + (uint32_t)pass));
        if (pass == 1) {
            LnvTreeViewDelegate dg = lnv_tree_view_delegate_default();
            dg.create_item = tr_create;
            dg.bind_item = tr_bind;
            dg.unbind_item = tr_unbind;
            dg.user = &f;
            LNV_CHECK_OK(lnv_tree_view_set_delegate(f.ui, f.tree, &dg));
        }
        tr_step(&f, 16);
        shown = lnv_node_bounds(f.ui, lnv_ui_hit_test(f.ui, lnv_vec2(100.0f, 50.0f)));
        tr_down(&f, 100.0f, 50.0f, 0u); /* c */
        bound = f.bound;
        tr_to(&f, 110.0f, 50.0f);
        LNV_CHECK_OK(lnv_ui_draw_drag_image(f.ui, NULL, &size, &hot));
        LNV_CHECK_NEAR(size.x, 200.0f - tr_lead(2u) - 20.0f, 0.01f); /* what the delegate has made, without the indentation */
        LNV_CHECK_NEAR(size.y, 20.0f, 0.01f);
        LNV_CHECK_NEAR(hot.x, pass == 0 ? 100.0f - tr_lead(2u) - 20.0f : 100.0f, 0.01f);
        LNV_CHECK_NEAR(hot.y, 10.0f, 0.01f);
        LNV_CHECK_EQ_INT(f.bound, bound + 1);
        LNV_REQUIRE(lnv_uidrag_get_(f.ui)->parts.count == 1u);
        part = LNV_VEC_AT(&lnv_uidrag_get_(f.ui)->parts, LnvUiRowPart_, 0u);
        LNV_CHECK_NEAR(lnv_ui_get_node_(f.ui, part->node)->layout.bounds.y, pass == 0 ? 0.0f : 6.0f, 0.01f);
        LNV_CHECK_NEAR(lnv_ui_get_node_(f.ui, part->node)->layout.bounds.h, shown.h, 0.01f);
        LNV_CHECK_NEAR(lnv_ui_get_node_(f.ui, part->node)->layout.bounds.w, shown.w, 0.01f);
        /* Another delegate: the old one gets back what it has made. */
        f.unbinds = 0u;
        LNV_CHECK_OK(lnv_tree_view_set_delegate(f.ui, f.tree, NULL));
        LNV_CHECK_EQ_U64(f.unbinds, 4u + 1u);
        tr_step(&f, 16);
        LNV_CHECK(tr_dragging(&f));
        LNV_CHECK_OK(lnv_ui_cancel_drag(f.ui));
        tr_close(&f);
    }
}

/* ==== The keyboard, and commands ============================================================= */

static void test_tree_keys(void)
{
    TrUi f;
    if (!tr_open(&f, "a(b c) d(e) f", "a")) return; /* a b c d f */
    tr_click(&f, 'f', 0u);
    f.len = 0u;
    tr_key(&f, LNV_KEY_RIGHT, LNV_MOD_ALT); /* into the one in front of it, behind what is there; and that opens */
    TR_EXPECT(&f, "over(d:1 f) drop(d:1 f)");
    TR_IS(&f, "a(b c) d(e f)");
    LNV_CHECK(tr_row(&f, 'f') == 5u);
    TR_SAME(f.said, "Moved to 2 of 2");
    tr_key(&f, LNV_KEY_RIGHT, LNV_MOD_ALT); /* and into e, which has no children */
    TR_EXPECT(&f, "over(e:0 f) drop(e:0 f)");
    TR_IS(&f, "a(b c) d(e(f))");
    LNV_CHECK(tr_row(&f, 'f') == 5u);
    tr_key(&f, LNV_KEY_RIGHT, LNV_MOD_ALT); /* there is nothing in front of it */
    TR_EXPECT(&f, "");
    tr_key(&f, LNV_KEY_LEFT, LNV_MOD_ALT);
    TR_EXPECT(&f, "over(d:1 f) drop(d:1 f)");
    tr_key(&f, LNV_KEY_LEFT, LNV_MOD_ALT);
    TR_EXPECT(&f, "over(:2 f) drop(:2 f)");
    tr_key(&f, LNV_KEY_LEFT, LNV_MOD_ALT); /* as far out as it goes */
    TR_EXPECT(&f, "");
    TR_IS(&f, "a(b c) d(e) f");
    tr_key(&f, LNV_KEY_UP, LNV_MOD_ALT); /* not into d, which is open */
    TR_EXPECT(&f, "over(:1<d f) drop(:1<d f)");
    TR_IS(&f, "a(b c) f d(e)");
    tr_key(&f, LNV_KEY_UP, LNV_MOD_ALT);
    TR_IS(&f, "f a(b c) d(e)");
    f.len = 0u;
    tr_key(&f, LNV_KEY_UP, LNV_MOD_ALT);
    TR_EXPECT(&f, "");
    LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.tree, 7)); /* as far as it goes */
    TR_IS(&f, "a(b c) d(e) f");
    LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.tree, INT32_MIN));
    TR_IS(&f, "f a(b c) d(e)");
    f.len = 0u;
    LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.tree, 0));
    TR_EXPECT(&f, "");
    /* The usual keys are as they were. */
    tr_key(&f, LNV_KEY_DOWN, 0u);
    TR_SELECTED(&f, "a");
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.tree, LNV_PROP_CAN_REORDER, false));
    tr_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    TR_SELECTED(&f, "b");
    TR_IS(&f, "f a(b c) d(e)");
    LNV_CHECK_EQ_INT(lnv_ui_move_selected(f.ui, f.tree, 1), LNV_ERR_PRECONDITION);
    tr_close(&f);

    /* KI-2134: RTL TreeView swaps Alt+Left (indent into previous sibling) and Alt+Right (outdent). */
    if (!tr_open(&f, "a(b c) d(e) f", "a")) return;
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.tree, LNV_PROP_DIRECTION, 2u));
    tr_step(&f, 16);
    tr_click(&f, 'f', 0u);
    f.len = 0u;
    tr_key(&f, LNV_KEY_RIGHT, LNV_MOD_ALT); /* already at root: outdent does nothing */
    TR_EXPECT(&f, "");
    TR_IS(&f, "a(b c) d(e) f");
    tr_key(&f, LNV_KEY_LEFT, LNV_MOD_ALT); /* indent into d under RTL */
    TR_EXPECT(&f, "over(d:1 f) drop(d:1 f)");
    TR_IS(&f, "a(b c) d(e f)");
    tr_key(&f, LNV_KEY_RIGHT, LNV_MOD_ALT); /* outdent back to root under RTL */
    TR_EXPECT(&f, "over(:2 f) drop(:2 f)");
    TR_IS(&f, "a(b c) d(e) f");
    tr_close(&f);
}

static void test_tree_keys_with_several(void)
{
    TrUi f;
    if (!tr_open(&f, "a(b c) d e f", "a")) return; /* a b c d e f */
    tr_click(&f, 'c', 0u);
    tr_click(&f, 'e', LNV_MOD_CTRL);
    f.len = 0u;
    tr_key(&f, LNV_KEY_RIGHT, LNV_MOD_ALT); /* they are not beside each other: there is not one place for both */
    tr_key(&f, LNV_KEY_LEFT, LNV_MOD_ALT);
    TR_EXPECT(&f, "");
    tr_key(&f, LNV_KEY_UP, LNV_MOD_ALT); /* first they come together, where the first one is */
    TR_EXPECT(&f, "over(a:1<c ce) drop(a:1<c ce)");
    TR_IS(&f, "a(b c e) d f");
    tr_key(&f, LNV_KEY_UP, LNV_MOD_ALT);
    TR_IS(&f, "a(c e b) d f");
    tr_key(&f, LNV_KEY_LEFT, LNV_MOD_ALT);
    TR_IS(&f, "a(b) c e d f");
    tr_key(&f, LNV_KEY_RIGHT, LNV_MOD_ALT);
    TR_IS(&f, "a(b c e) d f");
    TR_SELECTED(&f, "ce");
    /* Down: where the last one is. */
    tr_click(&f, 'b', 0u);
    tr_click(&f, 'd', LNV_MOD_CTRL);
    f.len = 0u;
    tr_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    TR_EXPECT(&f, "over(:2<f bd) drop(:2<f bd)");
    TR_IS(&f, "a(c e) b d f");
    /* A node and one below it are one. */
    tr_click(&f, 'a', 0u);
    tr_click(&f, 'c', LNV_MOD_CTRL);
    f.len = 0u;
    tr_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    TR_EXPECT(&f, "over(:2<d a) drop(:2<d a)");
    TR_IS(&f, "b a(c e) d f");
    tr_close(&f);
}

static void test_tree_command_results(void)
{
    TrUi f;
    LnvSemanticInfo info;
    LnvSemanticId id;
    int pass;
    for (pass = 0; pass < 2; ++pass) {
        if (!tr_open_with(&f, "a b c", "", pass == 1)) return;
        id = lnv_semantic_id_node(f.tree);
        id.sub_id = 2u;
        memset(&info, 0, sizeof(info));
        info.size = (uint32_t)sizeof(info);
        LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, id, &info));
        LNV_CHECK_EQ_U64(info.base.actions & (LNV_SEM_ACTION_MOVE_BACKWARD | LNV_SEM_ACTION_MOVE_FORWARD),
                         pass == 1 ? LNV_SEM_ACTION_MOVE_BACKWARD | LNV_SEM_ACTION_MOVE_FORWARD : 0u);
        if (pass == 0) {
            tr_click(&f, 'b', 0u);
            tr_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
            LNV_CHECK_EQ_INT(lnv_ui_move_selected(f.ui, f.tree, 1), LNV_ERR_PRECONDITION);
            LNV_CHECK(lnv_ui_semantic_action_ex(f.ui, id, LNV_SEM_ACTION_MOVE_FORWARD, NULL) != LNV_OK);
            LNV_CHECK_EQ_U64(f.warnings, 1u);
            TR_IS(&f, "a b c");
        } else {
            LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.tree, 1)); /* nothing is selected */
            TR_EXPECT(&f, "");
            /* A reader moves the node it is at, or with it all that are selected. */
            tr_click(&f, 'c', 0u);
            LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, id, LNV_SEM_ACTION_MOVE_BACKWARD, NULL));
            TR_IS(&f, "b a c");
            TR_SELECTED(&f, "c");
            tr_click(&f, 'b', LNV_MOD_CTRL);
            id.sub_id = 1u;
            LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, id, LNV_SEM_ACTION_MOVE_FORWARD, NULL));
            TR_IS(&f, "a b c");
            /* The application says no. */
            f.answer = LNV_DRAG_ACTION_NONE;
            f.len = 0u;
            LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.tree, -1));
            TR_EXPECT(&f, "over(:0<a bc) leave()");
            f.answer = 0xFFu;
            tr_lift(&f, 'a');
            LNV_CHECK_EQ_INT(lnv_ui_move_selected(f.ui, f.tree, 1), LNV_ERR_BUSY);
        }
        tr_close(&f);
    }
    if (!tr_open(&f, "a b c", "")) return;
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.tree, LNV_PROP_SELECTION_MODE, 0u));
    tr_lift(&f, 'b');
    tr_drop(&f, 'c', 0.9f);
    TR_IS(&f, "a c b");
    tr_close(&f);
}

static float tr_scrolled(const TrUi *f)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    LNV_CHECK_OK(lnv_node_get(f->ui, f->tree, LNV_PROP_SCROLL_OFFSET, &v));
    return v.u.vec2.y;
}

static void tr_do_move_c_last(TrUi *f)
{
    const uint64_t c = 'c';
    tr_move(&f->model, &c, 1u, 0u, f->model.count[0]);
}

/* What was dropped is to be seen: a node that a command has put somewhere is scrolled to. */
static void test_tree_seen_after(void)
{
    TrUi f;
    if (!tr_open(&f, "a b c d e f g h i j k l m n o p", "")) return;
    tr_click(&f, 'j', 0u);
    LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.tree, 6));
    tr_step(&f, 16);
    TR_IS(&f, "a b c d e f g h i k l m n o p j");
    LNV_CHECK_NEAR(tr_scrolled(&f), 120.0f, 0.01f);
    LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.tree, -15));
    tr_step(&f, 16);
    LNV_CHECK_NEAR(tr_scrolled(&f), 0.0f, 0.01f);
    tr_close(&f);
}

/* One that is dropped where the first row is half hidden is scrolled to, but only if the application has put it there. */
static void test_tree_seen_after_a_drop(void)
{
    int pass;
    for (pass = 0; pass < 3; ++pass) {
        TrUi f;
        LnvValue v;
        if (!tr_open(&f, "a b c d", "")) return;
        LNV_CHECK_OK(lnv_node_set_float(f.ui, f.tree, LNV_PROP_ITEM_EXTENT, 80.0f)); /* 200 of 320 are in view */
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.tree, LNV_PROP_DROP_PLACES, LNV_PROP_DROP_PLACES_BEFORE));
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_POINT;
        v.u.vec2 = lnv_vec2(0.0f, 90.0f);
        LNV_CHECK_OK(lnv_node_set(f.ui, f.tree, LNV_PROP_SCROLL_OFFSET, &v));
        tr_step(&f, 16);
        if (pass == 1) f.moves = false;
        if (pass == 2) f.hook[TR_IN_DROP] = tr_do_move_c_last;
        tr_down(&f, TR_X, 110.0f, 0u); /* c */
        tr_to(&f, TR_X, 26.0f);        /* in front of b: too far from the edge to scroll */
        TR_IS(&f, "a b c d");
        LNV_CHECK_EQ_U64(f.place.key, 'b');
        tr_up(&f, TR_X, 26.0f);
        tr_step(&f, 16);
        TR_IS(&f, pass == 0 ? "a c b d" : pass == 1 ? "a b c d" : "a b d c");
        LNV_CHECK_NEAR(tr_scrolled(&f), pass == 0 ? 80.0f : 90.0f, 0.01f);
        tr_close(&f);
    }
}

/* ==== Selecting and opening ================================================================== */

static void test_tree_single_on_release(void)
{
    TrUi f;
    int pass;
    if (!tr_open(&f, "a b c d e", "")) return;
    tr_click(&f, 'b', 0u);
    tr_click(&f, 'd', LNV_MOD_SHIFT);
    f.selections = 0u;
    tr_down(&f, TR_X, tr_y(&f, 'c', 0.5f), 0u);
    TR_SELECTED(&f, "bcd");
    LNV_CHECK_EQ_U64(f.selections, 0u);
    tr_up(&f, TR_X, tr_y(&f, 'c', 0.5f));
    TR_SELECTED(&f, "c");
    LNV_CHECK_EQ_U64(f.selections, 1u);
    /* One that is not selected, and any one with a finger: at once. */
    tr_click(&f, 'b', 0u);
    tr_click(&f, 'd', LNV_MOD_SHIFT);
    tr_down(&f, TR_X, tr_y(&f, 'e', 0.5f), 0u);
    TR_SELECTED(&f, "e");
    tr_up(&f, TR_X, tr_y(&f, 'e', 0.5f));
    tr_click(&f, 'b', 0u);
    tr_click(&f, 'd', LNV_MOD_SHIFT);
    tr_pointer(&f, LNV_EVENT_POINTER_DOWN, LNV_POINTER_TOUCH, TR_X, tr_y(&f, 'c', 0.5f), 0u);
    tr_step(&f, 16);
    TR_SELECTED(&f, "c");
    tr_pointer(&f, LNV_EVENT_POINTER_UP, LNV_POINTER_TOUCH, TR_X, tr_y(&f, 'c', 0.5f), 0u);
    tr_step(&f, 16);
    /* What comes in between counts. */
    for (pass = 0; pass < 4; ++pass) {
        tr_click(&f, 'b', 0u);
        tr_click(&f, 'd', LNV_MOD_SHIFT);
        tr_down(&f, TR_X, tr_y(&f, 'c', 0.5f), 0u);
        if (pass == 0) tr_key(&f, LNV_KEY_UP, 0u);
        if (pass == 1) LNV_CHECK_OK(lnv_tree_view_select_node(f.ui, f.tree, 'e', false));
        if (pass == 2) tr_pointer(&f, LNV_EVENT_POINTER_CANCEL, LNV_POINTER_MOUSE, TR_X, 50.0f, 0u);
        if (pass == 3) LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.tree, LNV_PROP_SELECTION_MODE, 1u));
        tr_up(&f, TR_X, tr_y(&f, 'c', 0.5f));
        TR_SELECTED(&f, pass == 0 ? "b" : pass == 1 ? "bcde" : "bcd");
    }
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.tree, LNV_PROP_SELECTION_MODE, 2u));
    /* A drag leaves them selected, and Shift goes on from where it began. */
    tr_click(&f, 'b', 0u);
    tr_click(&f, 'd', LNV_MOD_SHIFT);
    tr_lift(&f, 'c');
    tr_key(&f, LNV_KEY_ESCAPE, 0u);
    tr_up(&f, TR_X, tr_y(&f, 'c', 0.5f));
    TR_SELECTED(&f, "bcd");
    tr_click(&f, 'e', LNV_MOD_SHIFT);
    TR_SELECTED(&f, "bcde");
    tr_close(&f);
}

/* The arrow in front of a node is for opening it: whoever presses there does not drag. */
static void test_tree_arrow(void)
{
    int rtl;
    for (rtl = 0; rtl < 2; ++rtl) {
        const float by = rtl != 0 ? -1.0f : 1.0f, from = rtl != 0 ? TR_WIDTH : 0.0f; /* from the side where the arrows are */
        TrUi f;
        if (!tr_open(&f, "a(b(c) d) e", "a")) return;
        if (rtl != 0) LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.tree, LNV_PROP_DIRECTION, 2u));
        tr_step(&f, 16);
        tr_down(&f, from + by * (tr_lead(1u) + 10.0f), tr_y(&f, 'b', 0.5f), 0u);
        tr_to(&f, from + by * (tr_lead(1u) + 30.0f), tr_y(&f, 'b', 0.5f));
        LNV_CHECK(!tr_dragging(&f));
        TR_EXPECT(&f, "prepare()");
        LNV_CHECK(tr_row(&f, 'c') == 2u);
        tr_up(&f, from + by * (tr_lead(1u) + 30.0f), tr_y(&f, 'b', 0.5f));
        /* One without children has none, and the place in front of the arrow belongs to the row as well. */
        tr_down(&f, from + by * (tr_lead(1u) + 10.0f), tr_y(&f, 'd', 0.5f), 0u);
        tr_to(&f, from + by * (tr_lead(1u) + 30.0f), tr_y(&f, 'd', 0.5f));
        LNV_CHECK(tr_dragging(&f));
        LNV_CHECK_OK(lnv_ui_cancel_drag(f.ui));
        tr_up(&f, 0.0f, 0.0f);
        tr_down(&f, from + by * 3.0f, tr_y(&f, 'b', 0.5f), 0u);
        tr_to(&f, from + by * 30.0f, tr_y(&f, 'b', 0.5f));
        LNV_CHECK(tr_dragging(&f));
        tr_close(&f);
    }
}

/* Resting on a node that is closed opens it, whether the tree takes the drag or not (RFC-0040 §4.3), and it stays open. */
static void test_tree_opens(void)
{
    TrUi f;
    int pass;
    for (pass = 0; pass < 3; ++pass) {
        int64_t due = INT64_MAX;
        bool open = false;
        if (!tr_open(&f, "a(b) c(d) e", "")) return; /* a c e */
        if (pass == 1) f.answer = LNV_DRAG_ACTION_NONE;
        if (pass == 2) { /* a drag that is not for this tree */
            LnvUiDragDesc desc = lnv_ui_drag_desc_default();
            desc.text = "x";
            tr_down(&f, 340.0f, 40.0f, 0u);
            LNV_CHECK_OK(lnv_ui_start_drag(f.ui, f.slot, &desc));
        } else {
            tr_lift(&f, 'e');
        }
        tr_to(&f, TR_X, 5.0f);
        tr_step(&f, 600);
        LNV_CHECK_OK(lnv_tree_view_is_expanded(f.ui, f.tree, 'a', &open));
        LNV_CHECK(!open);
        LNV_CHECK(lnv_ui_needs_frame(f.ui, &due) || due <= f.now + 100000000LL); /* it is woken up in time */
        tr_to(&f, TR_X, 12.0f); /* still the same node */
        tr_step(&f, 90);
        LNV_CHECK_OK(lnv_tree_view_is_expanded(f.ui, f.tree, 'a', &open));
        LNV_CHECK(open);
        tr_step(&f, 16);
        LNV_CHECK(tr_row(&f, 'b') == 1u);
        tr_to(&f, TR_X, tr_y(&f, 'c', 0.5f));
        tr_step(&f, 500);
        tr_to(&f, TR_X, tr_y(&f, 'b', 0.5f));
        tr_step(&f, 500);
        tr_to(&f, TR_X, tr_y(&f, 'c', 0.5f)); /* from the beginning */
        tr_step(&f, 500);
        LNV_CHECK_OK(lnv_tree_view_is_expanded(f.ui, f.tree, 'c', &open));
        LNV_CHECK(!open);
        tr_to(&f, 390.0f, 290.0f);
        tr_step(&f, 1000);
        LNV_CHECK_OK(lnv_tree_view_is_expanded(f.ui, f.tree, 'c', &open));
        LNV_CHECK(!open);
        LNV_CHECK_OK(lnv_tree_view_is_expanded(f.ui, f.tree, 'a', &open));
        LNV_CHECK(open);
        LNV_CHECK_OK(lnv_ui_cancel_drag(f.ui));
        tr_close(&f);
    }
    /* Not the one that is dragged, and not when nobody drags. */
    if (!tr_open(&f, "a(b) c", "")) return;
    tr_to(&f, TR_X, 10.0f);
    tr_step(&f, 1000);
    LNV_CHECK(tr_row(&f, 'b') == TR_NODES);
    tr_lift(&f, 'a');
    tr_step(&f, 1000);
    tr_step(&f, 16);
    LNV_CHECK(tr_row(&f, 'b') == TR_NODES);
    tr_close(&f);
    /* The application closes it again: it does not open once more under a pointer that rests. */
    if (!tr_open(&f, "a(b) c", "")) return;
    tr_lift(&f, 'c');
    tr_to(&f, TR_X, 10.0f);
    tr_step(&f, 710);
    tr_step(&f, 16);
    LNV_CHECK(tr_row(&f, 'b') == 1u);
    LNV_CHECK_OK(lnv_tree_view_collapse(f.ui, f.tree, 'a'));
    tr_step(&f, 1000);
    tr_step(&f, 16);
    LNV_CHECK(tr_row(&f, 'b') == TR_NODES);
    tr_close(&f);
}

/* ==== The model changes ======================================================================= */

static void tr_do_insert_first(TrUi *f) { tr_insert(&f->model, 0u, 0u, 'z'); }
static void tr_do_insert_in_a(TrUi *f) { tr_insert(&f->model, 'a', 0u, 'y'); }
static void tr_do_remove_b(TrUi *f) { tr_remove(&f->model, 'b', false); }
static void tr_do_remove_a(TrUi *f) { tr_remove(&f->model, 'a', false); }
static void tr_do_collapse_a(TrUi *f) { LNV_CHECK_OK(lnv_tree_view_collapse(f->ui, f->tree, 'a')); }
static void tr_do_destroy(TrUi *f) { lnv_node_destroy(f->ui, f->tree); }
static void tr_do_cancel(TrUi *f) { LNV_CHECK_OK(lnv_ui_cancel_drag(f->ui)); }
static void tr_do_no_model(TrUi *f) { LNV_CHECK_OK(lnv_tree_view_set_model(f->ui, f->tree, NULL)); }
static void tr_do_no_delegate(TrUi *f) { LNV_CHECK_OK(lnv_tree_view_set_delegate(f->ui, f->tree, NULL)); }
static void tr_do_expand_g(TrUi *f) { LNV_CHECK_OK(lnv_tree_view_expand(f->ui, f->tree, 'g')); }
static void tr_do_reset(TrUi *f) { tr_tell(&f->model, LNV_TREE_CHANGE_RESET, 0u, 0u, 0u); }
static void tr_do_read(TrUi *f) { (void)tr_row(f, 'a'); }

static void test_tree_changes_while_dragging(void)
{
    TrUi f;
    if (!tr_open(&f, "a(b c d) e", "a")) return; /* a b c d e */
    tr_click(&f, 'b', 0u);
    tr_click(&f, 'c', LNV_MOD_CTRL);
    tr_lift(&f, 'c');
    tr_do_insert_in_a(&f);
    tr_do_insert_first(&f);
    f.len = 0u;
    tr_to(&f, TR_X, 80.0f + 58.0f); /* the lower edge of e, which is the last one of 7 now */
    TR_EXPECT(&f, "over(:3 bc)");
    tr_do_remove_b(&f);
    tr_step(&f, 16);
    tr_drop(&f, 'e', 0.9f);
    TR_IS(&f, "z a(y d) e c");
    tr_close(&f);

    /* One that is taken out and put in somewhere else is the same. */
    if (!tr_open(&f, "a(b c) d", "a")) return;
    tr_lift(&f, 'b');
    tr_remove(&f.model, 'b', true);
    tr_insert(&f.model, 0u, 2u, 'b');
    tr_step(&f, 16);
    LNV_CHECK(tr_dragging(&f));
    f.len = 0u;
    tr_drop(&f, 'a', 0.1f);
    TR_EXPECT(&f, "over(:0<a b) drop(:0<a b) finish(move b)");
    TR_IS(&f, "b a(c) d");
    /* Also if the tree looks in between. */
    tr_lift(&f, 'b');
    tr_remove(&f.model, 'b', true);
    tr_do_read(&f);
    tr_insert(&f.model, 0u, 2u, 'b');
    tr_step(&f, 16);
    LNV_CHECK(tr_dragging(&f));
    /* When none is left, the drag is over. */
    f.len = 0u;
    tr_do_remove_b(&f);
    tr_step(&f, 16);
    LNV_CHECK(!tr_dragging(&f));
    f.log[f.len] = '\0';
    LNV_CHECK(strstr(f.log, "finish(none cancelled)") != NULL);
    tr_close(&f);

    /* A node that cannot be seen any more is not dragged either. */
    if (!tr_open(&f, "a(b c) d", "a")) return;
    tr_lift(&f, 'b');
    tr_do_collapse_a(&f);
    tr_step(&f, 16);
    LNV_CHECK(!tr_dragging(&f));
    tr_close(&f);

    /* Another model knows none of them, whatever it calls its own. */
    if (!tr_open(&f, "a b c", "")) return;
    {
        TrModel other;
        tr_model_init(&other, "b a c");
        tr_lift(&f, 'b');
        LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, f.tree, &other.base));
        tr_step(&f, 16);
        LNV_CHECK(!tr_dragging(&f));
        LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, f.tree, &f.model.base));
    }
    tr_close(&f);
}

/* The model changes in the update in which the button goes up, or in a handler: handlers get places and nodes of the model as it is. */
static void test_tree_changes_at_the_end(void)
{
    static const struct {
        TrHook act;
        const char *want;
        const char *tree;
    } c[] = {
        { tr_do_insert_first, "over(:2<e b) drop(:2<e b) finish(move b)", "z a(c d) b e(g)" },
        { tr_do_insert_in_a, "over(:1<e b) drop(:1<e b) finish(move b)", "a(y c d) b e(g)" },
        { tr_do_remove_b, "leave() finish(none cancelled)", "a(c d) e(g)" },
        { tr_do_remove_a, "leave() finish(none cancelled)", "e(g)" },
        { tr_do_collapse_a, "leave() finish(none cancelled)", "a(b c d) e(g)" },
        { tr_do_reset, "over(:1<e b) drop(:1<e b) finish(move b)", "a(c d) b e(g)" },
        { tr_do_no_model, "leave() finish(none cancelled)", "a(b c d) e(g)" },
        { tr_do_destroy, "", "a(b c d) e(g)" },
        { tr_do_cancel, "leave() finish(none cancelled b)", "a(b c d) e(g)" },
    };
    size_t i;
    int when;
    for (when = 0; when < 2; ++when) {
        for (i = 0u; i < sizeof(c) / sizeof(c[0]); ++i) {
            TrUi f;
            bool ends = strstr(c[i].want, "drop") == NULL;
            if (!tr_open(&f, "a(b c d) e(g)", "a")) return; /* a b c d e */
            tr_lift(&f, 'b');
            tr_to(&f, TR_X, tr_y(&f, 'e', 0.1f));
            f.len = 0u;
            if (when == 0) {
                c[i].act(&f);
                tr_up(&f, TR_X, 82.0f);
            } else { /* in the last onDragOver, so that the place is known already */
                f.hook[TR_IN_OVER] = c[i].act;
                tr_up(&f, TR_X, 83.0f);
            }
            tr_step(&f, 16);
            f.log[f.len] = '\0';
            if (c[i].act == tr_do_destroy) {
                LNV_CHECK_EQ_U64(f.drops, 0u);
            } else {
                LNV_CHECK_EQ_U64(f.drops, ends ? 0u : 1u);
                LNV_CHECK_EQ_U64(f.finishes, 1u);
                if (when == 1) TR_IS(&f, c[i].tree); /* before: e is not where the pointer is any more */
            }
            LNV_CHECK(!tr_dragging(&f));
            tr_close(&f);
        }
    }
}

/* The place in front of which it goes moves along until onDrop; one that is gone is no place. */
static void test_tree_place_follows(void)
{
    static const struct {
        TrHook act;
        const char *node;
        float part;
        const char *drop;
    } c[] = {
        { tr_do_insert_in_a, "c", 0.1f, "drop(a:2<c e)" },   /* behind y and b */
        { tr_do_insert_in_a, "d", 0.9f, "drop(a:4 e)" },     /* still the last one */
        { tr_do_insert_in_a, "c", 0.5f, "drop(on c e)" },
        { tr_do_insert_first, "a", 0.1f, "drop(:1<a e)" },
        { tr_do_insert_first, "f", 0.9f, "drop(:4 e)" },
        { tr_do_remove_b, "b", 0.1f, NULL },
        { tr_do_remove_b, "b", 0.5f, NULL },
        { tr_do_remove_a, "c", 0.1f, NULL },
        { tr_do_remove_a, "d", 0.9f, NULL },
        { tr_do_collapse_a, "c", 0.1f, NULL },
        { tr_do_collapse_a, "d", 0.9f, NULL },
        { tr_do_collapse_a, "b", 0.5f, NULL },
        { tr_do_no_model, "f", 0.9f, NULL },
    };
    size_t i;
    for (i = 0u; i < sizeof(c) / sizeof(c[0]); ++i) {
        TrUi f;
        if (!tr_open(&f, "a(b c d) e f", "a")) return;
        tr_lift(&f, 'e');
        tr_to(&f, TR_X, tr_y(&f, c[i].node[0], c[i].part));
        f.len = 0u;
        f.hook[TR_IN_OVER] = c[i].act;
        tr_pointer(&f, LNV_EVENT_POINTER_UP, LNV_POINTER_MOUSE, TR_X + 1.0f, tr_y(&f, c[i].node[0], c[i].part), 0u);
        f.moves = false;
        tr_step(&f, 16);
        f.log[f.len] = '\0';
        if (c[i].drop == NULL) {
            LNV_CHECK_EQ_U64(f.drops, 0u);
            LNV_CHECK_EQ_U64(f.leaves, 1u);
        } else if (strstr(f.log, c[i].drop) == NULL) {
            lnv_test_failf(__FILE__, __LINE__, "case %u: %s is not in %s", (unsigned)i, c[i].drop, f.log);
        }
        tr_close(&f);
    }
}

/* The place in a node without children is the first one, also when the tree has been read again. */
static void test_tree_place_in_an_empty_node(void)
{
    TrUi f;
    if (!tr_open(&f, "a b", "")) return;
    tr_click(&f, 'b', 0u);
    f.len = 0u;
    f.hook[TR_IN_OVER] = tr_do_insert_first;
    tr_key(&f, LNV_KEY_RIGHT, LNV_MOD_ALT);
    TR_EXPECT(&f, "over(a:0 b) drop(a:0 b)");
    TR_IS(&f, "z a(b)");
    tr_close(&f);
}

/* Anything can happen in every function of the model that is called while a node is dragged. */
static void test_tree_changes_when_asked(void)
{
    static const TrHook acts[] = { tr_do_insert_first, tr_do_insert_in_a, tr_do_remove_b, tr_do_remove_a, tr_do_collapse_a, tr_do_reset,
                                   tr_do_no_model, tr_do_no_delegate, tr_do_destroy, tr_do_cancel, tr_do_expand_g };
    size_t i;
    uint32_t at;
    for (i = 0u; i < sizeof(acts) / sizeof(acts[0]); ++i) {
        for (at = 1u; at < 60u; ++at) {
            TrUi f;
            if (!tr_open(&f, "a(b c d) e(g(h))", "a")) return;
            f.no_memory = true;
            f.model.act = acts[i];
            f.model.act_on = &f;
            tr_down(&f, TR_X, 30.0f, 0u);
            f.model.act_at = at;
            tr_do_reset(&f);
            tr_to(&f, TR_X + 9.0f, 30.0f);
            tr_do_reset(&f);
            tr_to(&f, TR_X, 82.0f);
            tr_do_reset(&f);
            tr_up(&f, TR_X, 82.0f);
            tr_step(&f, 16);
            if (lnv_node_is_valid(f.ui, f.tree)) {
                (void)lnv_ui_move_selected(f.ui, f.tree, 1);
                tr_key(&f, LNV_KEY_RIGHT, LNV_MOD_ALT);
            }
            LNV_CHECK(!tr_dragging(&f));
            LNV_CHECK(f.finishes <= 1u);
            tr_close(&f);
            if (lnv_test_current_failed()) {
                printf("act %u at question %u\n", (unsigned)i, (unsigned)at);
                return;
            }
        }
    }
}

/* The same in every handler and delegate. */
static void test_tree_changes_in_handlers(void)
{
    static const TrHook acts[] = { tr_do_insert_first, tr_do_insert_in_a, tr_do_remove_b, tr_do_remove_a, tr_do_collapse_a, tr_do_reset,
                                   tr_do_no_model, tr_do_no_delegate, tr_do_destroy, tr_do_cancel, tr_do_read };
    size_t i;
    uint32_t where;
    for (i = 0u; i < sizeof(acts) / sizeof(acts[0]); ++i) {
        for (where = 0u; where < TR_INS; ++where) {
            int way;
            for (way = 0; way < 3; ++way) {
                TrUi f;
                if (!tr_open(&f, "a(b c d) e(g(h))", "a")) return;
                tr_click(&f, 'b', 0u);
                f.hook[where] = acts[i];
                if (way == 0) {
                    tr_down(&f, TR_X, 30.0f, 0u);
                    tr_to(&f, TR_X + 9.0f, 30.0f);
                    tr_to(&f, TR_X, 82.0f);
                    tr_up(&f, TR_X, 82.0f);
                } else if (way == 1) {
                    tr_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
                } else {
                    tr_key(&f, LNV_KEY_LEFT, LNV_MOD_ALT);
                }
                tr_step(&f, 16);
                LNV_CHECK(!tr_dragging(&f));
                LNV_CHECK(f.drops <= 1u);
                tr_close(&f);
                if (lnv_test_current_failed()) {
                    printf("act %u in %u, way %d\n", (unsigned)i, (unsigned)where, way);
                    return;
                }
            }
        }
    }
}

/* Somebody else hears of a change first, and moves a node in there: the tree does not know of it yet, but looks before it says where. */
typedef struct TrFirst {
    TrUi *f;
    bool armed;
    LnvResult result;
} TrFirst;

static void tr_heard_first(void *user, const LnvTreeChange *change)
{
    TrFirst *first = (TrFirst *)user;
    LNV_UNUSED(change);
    if (!first->armed) return;
    first->armed = false;
    first->result = lnv_ui_move_selected(first->f->ui, first->f->tree, 1);
}

static void test_tree_somebody_hears_first(void)
{
    TrUi f;
    TrFirst first;
    uint64_t token = 0u;
    if (!tr_open(&f, "a b c d", "")) return;
    LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, f.tree, NULL));
    memset(&first, 0, sizeof(first));
    first.f = &f;
    LNV_CHECK_OK(tr_subscribe(&f.model.base, tr_heard_first, &first, &token));
    LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, f.tree, &f.model.base));
    tr_step(&f, 16);
    tr_click(&f, 'b', 0u);
    first.armed = true;
    f.len = 0u;
    tr_do_insert_first(&f);
    LNV_CHECK_OK(first.result);
    TR_EXPECT(&f, "over(:4<d b) drop(:4<d b)");
    TR_IS(&f, "z a c b d");
    tr_unsubscribe(&f.model.base, token);
    tr_close(&f);
}

/* What the model does when it is asked how many children a closed node has, which the tree needs for Alt and the right arrow. */
static void tr_do_insert_in_e_and_read(TrUi *f)
{
    tr_insert(&f->model, 'e', 0u, 'y');
    tr_do_read(f);
}

/* That question comes while the UI can only be read. */
static void tr_try_no_model(TrUi *f) { (void)lnv_tree_view_set_model(f->ui, f->tree, NULL); }
static void tr_try_cancel(TrUi *f) { (void)lnv_ui_cancel_drag(f->ui); }

static void test_tree_changes_while_indenting(void)
{
    static const TrHook acts[] = { tr_do_insert_in_e_and_read, tr_try_no_model, tr_do_destroy, tr_try_cancel, tr_do_insert_first };
    size_t i;
    uint32_t at;
    for (i = 0u; i < sizeof(acts) / sizeof(acts[0]); ++i) {
        for (at = 1u; at < 16u; ++at) { /* the tree is read first */
            TrUi f;
            if (!tr_open(&f, "a e(g) b", "")) return;
            tr_click(&f, 'b', 0u);
            f.model.act = acts[i];
            f.model.act_on = &f;
            f.model.act_at = at;
            tr_key(&f, LNV_KEY_RIGHT, LNV_MOD_ALT); /* the handlers check the place */
            LNV_CHECK(f.drops <= 1u);
            if (f.drops == 1u) LNV_CHECK_EQ_U64(tr_parent(&f.model, 'b', NULL), 'e');
            tr_close(&f);
            if (lnv_test_current_failed()) {
                printf("act %u at question %u\n", (unsigned)i, (unsigned)at);
                return;
            }
        }
    }
}

/* In onDrop the tree gets another model: a node of that one with the same name does not open. */
static TrModel g_tr_other;
static void tr_do_other_model(TrUi *f) { LNV_CHECK_OK(lnv_tree_view_set_model(f->ui, f->tree, &g_tr_other.base)); }

static void test_tree_opens_nothing_of_another_model(void)
{
    TrUi f;
    bool open = true;
    if (!tr_open(&f, "a(x) b", "")) return;
    tr_model_init(&g_tr_other, "a(y) c");
    tr_click(&f, 'b', 0u);
    f.moves = false;
    f.hook[TR_IN_DROP] = tr_do_other_model;
    tr_key(&f, LNV_KEY_RIGHT, LNV_MOD_ALT);
    LNV_CHECK_EQ_U64(f.drops, 1u);
    LNV_CHECK_OK(lnv_tree_view_is_expanded(f.ui, f.tree, 'a', &open));
    LNV_CHECK(!open);
    LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, f.tree, NULL));
    tr_close(&f);
}

/* While the trees take in what has changed, the application ends the drag: what was dragged is not looked at any more. */
static LnvUi *g_tr_source;
static void tr_do_cancel_source(TrUi *f)
{
    LNV_UNUSED(f);
    LNV_CHECK_OK(lnv_ui_cancel_drag(g_tr_source));
}

static void test_tree_source_ends_meanwhile(void)
{
    uint32_t at;
    for (at = 1u; at < 12u; ++at) {
        TrUi f, g;
        LnvUiDragDesc desc = lnv_ui_drag_desc_default();
        LnvUiDragPayload_ *p;
        LnvDropInput in;
        LnvDropReply reply;
        const char *type = "text/plain";
        if (!tr_open(&f, "a(b c) d", "a") || !tr_open(&g, "k(l) m", "k")) return;
        LNV_CHECK_OK(lnv_node_set_string(g.ui, g.tree, LNV_PROP_DROP_TYPES, "text/plain"));
        desc.text = "x";
        tr_down(&f, TR_X, 30.0f, 0u);
        LNV_CHECK_OK(lnv_ui_start_drag(f.ui, f.tree, &desc));
        p = lnv_uidrag_get_(f.ui)->own;
        memset(&in, 0, sizeof(in));
        memset(&reply, 0, sizeof(reply));
        in.size = (uint32_t)sizeof(in);
        in.phase = LNV_DROP_PHASE_OVER;
        in.position = lnv_vec2(TR_X, 30.0f);
        in.allowed = in.proposed = LNV_DRAG_ACTION_COPY;
        in.types = &type;
        in.type_count = 1u;
        in.session = p;
        (void)lnv_ui_drop_input(g.ui, LNV_VIEWPORT_MAIN, &in, &reply);
        tr_step(&g, 16);
        g_tr_source = f.ui;
        g.model.act = tr_do_cancel_source;
        g.model.act_on = &g;
        g.model.act_at = at;
        tr_tell(&g.model, LNV_TREE_CHANGE_RESET, 0u, 0u, 0u);
        in.position.y = 50.0f;
        (void)lnv_ui_drop_input(g.ui, LNV_VIEWPORT_MAIN, &in, &reply);
        tr_step(&g, 16);
        tr_close(&g);
        tr_close(&f);
    }
}

/* ==== To other controls ======================================================================= */

/* The source is told the nodes that were dropped, also when they have gone meanwhile, or their parent is closed: it knows them by name,
 * and cannot take one for another. */
static LnvUiDragDesc g_tr_desc;
static void tr_start(TrUi *f) { LNV_CHECK_OK(lnv_ui_start_drag(f->ui, f->tree, &g_tr_desc)); }

static void test_tree_to_another_control(void)
{
    static const TrHook acts[] = { NULL, tr_do_collapse_a, tr_do_remove_b, tr_do_insert_first };
    size_t i;
    for (i = 0u; i < sizeof(acts) / sizeof(acts[0]); ++i) {
        TrUi f;
        if (!tr_open(&f, "a(b c d) e", "a")) return;
        g_tr_desc = lnv_ui_drag_desc_default();
        g_tr_desc.text = "b";
        f.hook[TR_IN_PREPARE] = tr_start;
        tr_lift(&f, 'b');
        f.len = 0u;
        f.hook[TR_IN_DROP] = acts[i];
        tr_to(&f, 340.0f, 40.0f);
        tr_up(&f, 340.0f, 40.0f);
        TR_EXPECT(&f, "leave() over(slot all b) drop(slot all b) finish(move remove b)");
        tr_close(&f);
    }
}

/* The tree of another UI is where the node comes from: it changes while the node is over this one. */
static void test_tree_from_another_ui(void)
{
    int pass;
    for (pass = 0; pass < 3; ++pass) {
        TrUi f, g;
        LnvUiDragDesc desc = lnv_ui_drag_desc_default();
        LnvUiDrag_ *d;
        const LnvDragItems *items;
        if (!tr_open(&f, "a(b c) d", "a") || !tr_open(&g, "k(l) m", "k")) return;
        LNV_CHECK_OK(lnv_node_set_string(g.ui, g.tree, LNV_PROP_DROP_TYPES, "text/plain"));
        desc.text = "x";
        desc.local_type = "node";
        tr_down(&f, TR_X, 30.0f, 0u);
        LNV_CHECK_OK(lnv_ui_start_drag(f.ui, f.tree, &desc));
        d = lnv_uidrag_get_(f.ui);
        items = &d->own->items;
        LNV_CHECK(items->count == 1u && items->ids != NULL && items->ids[0] == 'b' && items->ui == f.ui);
        if (pass == 1) tr_do_remove_b(&f);
        if (pass == 2) tr_do_insert_in_a(&f);
        tr_step(&f, 16);
        LNV_CHECK((d->own != NULL) == (pass != 1));
        if (d->own != NULL) LNV_CHECK_OK(lnv_ui_cancel_drag(f.ui));
        tr_close(&g);
        tr_close(&f);
    }
}

/* ==== Memory =================================================================================== */

static void test_tree_out_of_memory(void)
{
    int32_t after;
    uint32_t good = 0u;
    for (after = 0; after < 400 && good < 3u; ++after) {
        TrUi f;
        uint32_t drops;
        if (!tr_open(&f, "a(b c d) e(g)", "a")) return;
        tr_click(&f, 'b', 0u);
        tr_click(&f, 'd', LNV_MOD_CTRL);
        f.no_memory = true;
        lnv_tracking_allocator_fail_after(&f.tracker, after);
        tr_down(&f, TR_X, 30.0f, 0u);
        tr_to(&f, TR_X + 9.0f, 30.0f);
        tr_do_insert_first(&f);
        tr_to(&f, TR_X, 118.0f);
        tr_up(&f, TR_X, 118.0f);
        drops = f.drops;
        if (lnv_node_is_valid(f.ui, f.tree)) (void)lnv_ui_move_selected(f.ui, f.tree, 1);
        lnv_tracking_allocator_fail_after(&f.tracker, -1);
        tr_step(&f, 16);
        LNV_CHECK(!tr_dragging(&f));
        LNV_CHECK(f.finishes <= 1u);
        if (drops == 1u) good++;
        tr_close(&f);
        if (lnv_test_current_failed()) {
            printf("allocation %d\n", (int)after);
            return;
        }
    }
    LNV_CHECK(good == 3u); /* there is enough for all of it at the end */
}

/* ==== At random ============================================================================== */

static uint32_t g_tr_seed;
static uint32_t tr_random(uint32_t below)
{
    g_tr_seed ^= g_tr_seed << 13;
    g_tr_seed ^= g_tr_seed >> 17;
    g_tr_seed ^= g_tr_seed << 5;
    return below == 0u ? 0u : g_tr_seed % below;
}

/* The place at a point, found out by looking at the rows from the outside: from top to bottom, with the depth of each. */
typedef struct TrSeen {
    uint32_t node[TR_NODES];
    uint32_t depth[TR_NODES];
    uint32_t count;
} TrSeen;

static void tr_look(const TrUi *f, uint32_t node, uint32_t depth, TrSeen *out)
{
    uint32_t i;
    for (i = 0u; i < f->model.count[node]; ++i) {
        uint32_t kid = f->model.kids[node][i];
        bool open = false;
        out->node[out->count] = kid;
        out->depth[out->count++] = depth;
        (void)lnv_tree_view_is_expanded(f->ui, f->tree, kid, &open);
        if (open) tr_look(f, kid, depth + 1u, out);
    }
}

static void tr_beside(const TrUi *f, uint32_t node, bool behind, char out[32])
{
    LnvDropPlace p;
    uint32_t index = 0u;
    memset(&p, 0, sizeof(p));
    p.where = LNV_DROP_BEFORE;
    p.parent = tr_parent(&f->model, node, &index);
    p.index = index + (behind ? 1u : 0u);
    p.key = p.index < f->model.count[p.parent] ? f->model.kids[p.parent][p.index] : 0u;
    tr_place_text(out, &p);
}

static void test_tree_at_random(void)
{
    uint32_t round, dropped = 0u, on = 0u, outer = 0u;
    g_tr_seed = 0x7EE5EEDu;
    for (round = 0u; round < 1500u; ++round) {
        TrUi f;
        char text[256] = "", want[32], got[32], node = 'a';
        size_t len = 0u;
        uint32_t depth = 0u, i, row, node_at, wanted;
        TrSeen seen;
        float x, part;
        bool own;
        LnvDropPlace p;
        for (i = 2u + tr_random(9u); i > 0u; --i) {
            if (len > 0u && text[len - 1u] != '(') text[len++] = ' ';
            text[len++] = node++;
            if (i > 1u && tr_random(3u) == 0u && depth < 4u) {
                text[len++] = '(';
                depth++;
            } else {
                while (depth > 0u && tr_random(3u) == 0u) {
                    text[len++] = ')';
                    depth--;
                }
            }
        }
        while (depth-- > 0u) text[len++] = ')';
        text[len] = '\0';
        if (!tr_open(&f, text, "")) return;
        for (i = 'a'; i < (uint32_t)node; ++i) {
            if (f.model.count[i] > 0u && tr_random(4u) != 0u) LNV_CHECK_OK(lnv_tree_view_expand(f.ui, f.tree, i));
        }
        tr_step(&f, 16);
        memset(&seen, 0, sizeof(seen));
        tr_look(&f, 0u, 0u, &seen);
        for (i = 1u + tr_random(3u); i > 0u; --i) tr_click(&f, (char)seen.node[tr_random(seen.count)], LNV_MOD_CTRL);
        tr_lift(&f, (char)seen.node[tr_random(seen.count)]);
        LNV_REQUIRE(tr_dragging(&f));
        row = tr_random(seen.count);
        node_at = seen.node[row];
        part = 0.05f + 0.1f * (float)tr_random(10u);
        x = (float)tr_random(tr_random(4u) == 0u ? 190u : 60u); /* most of them where the levels are */
        /* What is dragged is around it: then it is about the whole of that. */
        own = false;
        for (i = 0u; i < lnv_uidrag_get_(f.ui)->own->items.count; ++i) {
            uint32_t root = (uint32_t)lnv_uidrag_get_(f.ui)->own->items.ids[i];
            if (!tr_is_below(&f.model, node_at, root)) continue;
            own = true;
            part = node_at == root && part < 0.5f ? 0.1f : 0.9f;
            node_at = root;
            break;
        }
        memset(&p, 0, sizeof(p));
        if (!own && part >= 0.25f && part < 0.75f) {
            (void)snprintf(want, sizeof(want), "on %c", (char)node_at);
            on++;
        } else if (part < 0.5f) {
            tr_beside(&f, node_at, false, want);
        } else {
            uint32_t first = 0u, next, level, lowest, own_depth;
            while (seen.node[first] != node_at) first++;
            own_depth = seen.depth[first];
            next = first + 1u;
            while (next < seen.count && seen.depth[next] > own_depth) next++;
            if (!own && next > first + 1u) { /* open, with children */
                tr_beside(&f, seen.node[first + 1u], false, want);
            } else {
                lowest = next < seen.count ? seen.depth[next] : 0u;
                level = x < tr_lead(0u) ? 0u : (uint32_t)((x - tr_lead(0u)) / TR_INDENT);
                if (level > own_depth) level = own_depth;
                if (level < lowest) level = lowest;
                if (level < own_depth) outer++;
                for (; own_depth > level; --own_depth) node_at = tr_parent(&f.model, node_at, NULL);
                tr_beside(&f, node_at, true, want);
            }
        }
        f.len = 0u;
        tr_to(&f, x, ((float)row + (own && node_at != seen.node[row] ? 0.9f : part)) * TR_ROW_H);
        tr_place_text(got, &f.place);
        if (f.overs > 0u && strcmp(got, want) != 0) {
            lnv_test_failf(__FILE__, __LINE__, "round %u, %s: row %u at %.0f, %.2f: %s, not %s", (unsigned)round, text, (unsigned)row,
                           (double)x, (double)part, got, want);
        }
        wanted = f.model.count[0];
        tr_up(&f, x, ((float)row + (own && node_at != seen.node[row] ? 0.9f : part)) * TR_ROW_H);
        LNV_CHECK_EQ_U64(f.finishes, 1u);
        dropped += f.drops;
        LNV_UNUSED(wanted);
        /* Nothing has got lost. */
        for (i = 'a'; i < (uint32_t)node; ++i) LNV_CHECK(f.model.there[i] && tr_parent(&f.model, i, NULL) != TR_NODES);
        tr_close(&f);
        if (lnv_test_current_failed()) return;
    }
    LNV_CHECK(dropped > 500u && on > 200u && outer > 20u); /* the numbers above reach all of it */
}

typedef struct TrStuckCtx {
    TrUi *f;
    bool armed;
    uint32_t enters;
} TrStuckCtx;

static void tr_stuck_enter(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    TrStuckCtx *c = (TrStuckCtx *)user;
    LNV_UNUSED(ev);
    if (!c->armed) return;
    c->armed = false;
    c->enters++;
    LNV_CHECK_OK(lnv_tree_view_expand(ui, c->f->tree, 'a'));
}

/* KI-1216 (TreeView): collapsing parent 'a' during POINTER_UP's onDragOver sets rows_lost=true, then re-expanding it in
 * onPointerEnter clears rows_lost=false before lnv_uidrag_step_. The drag must still cancel cleanly. */
static void test_tree_stuck_on_release(void)
{
    TrUi f;
    TrStuckCtx c;
    if (!tr_open(&f, "a(b c d) e", "a")) return;
    memset(&c, 0, sizeof(c));
    c.f = &f;
    LNV_CHECK_OK(lnv_node_on(f.ui, f.tree, LNV_UI_EVENT_POINTER_ENTER, 0u, tr_stuck_enter, &c, NULL));
    tr_lift(&f, 'b');
    tr_to(&f, TR_X, 65.0f);
    LNV_REQUIRE(tr_dragging(&f));
    f.hook[TR_IN_OVER] = tr_do_collapse_a;
    c.armed = true;
    tr_up(&f, TR_X, 70.0f);
    tr_step(&f, 16);
    LNV_CHECK_EQ_U64(c.enters, 1u);
    LNV_CHECK(!tr_dragging(&f));
    LNV_CHECK_EQ_U64(f.finishes, 1u);
    /* Must be able to start and finish another drag. */
    tr_lift(&f, 'c');
    LNV_CHECK(tr_dragging(&f));
    tr_up(&f, TR_X, 85.0f);
    tr_step(&f, 16);
    LNV_CHECK(!tr_dragging(&f));
    LNV_CHECK_EQ_U64(f.finishes, 2u);
    tr_close(&f);
}

LNV_TEST_SUITE(ui_reorder_tree) = {
    { "ui.reorder.tree_every_way", test_tree_every_way },
    { "ui.reorder.tree_places", test_tree_places },
    { "ui.reorder.tree_levels", test_tree_levels },
    { "ui.reorder.tree_right_to_left", test_tree_right_to_left },
    { "ui.reorder.tree_not_into_itself", test_tree_not_into_itself },
    { "ui.reorder.tree_not_into_itself_elsewhere", test_tree_not_into_itself_elsewhere },
    { "ui.reorder.tree_goes_into_what_is_dragged", test_tree_goes_into_what_is_dragged },
    { "ui.reorder.tree_several", test_tree_several },
    { "ui.reorder.tree_lifted", test_tree_lifted },
    { "ui.reorder.tree_picture", test_tree_picture },
    { "ui.reorder.tree_keys", test_tree_keys },
    { "ui.reorder.tree_keys_with_several", test_tree_keys_with_several },
    { "ui.reorder.tree_command_results", test_tree_command_results },
    { "ui.reorder.tree_seen_after", test_tree_seen_after },
    { "ui.reorder.tree_seen_after_a_drop", test_tree_seen_after_a_drop },
    { "ui.reorder.tree_single_on_release", test_tree_single_on_release },
    { "ui.reorder.tree_arrow", test_tree_arrow },
    { "ui.reorder.tree_opens", test_tree_opens },
    { "ui.reorder.tree_changes_while_dragging", test_tree_changes_while_dragging },
    { "ui.reorder.tree_changes_at_the_end", test_tree_changes_at_the_end },
    { "ui.reorder.tree_place_follows", test_tree_place_follows },
    { "ui.reorder.tree_place_in_an_empty_node", test_tree_place_in_an_empty_node },
    { "ui.reorder.tree_changes_when_asked", test_tree_changes_when_asked },
    { "ui.reorder.tree_changes_in_handlers", test_tree_changes_in_handlers },
    { "ui.reorder.tree_somebody_hears_first", test_tree_somebody_hears_first },
    { "ui.reorder.tree_changes_while_indenting", test_tree_changes_while_indenting },
    { "ui.reorder.tree_opens_nothing_of_another_model", test_tree_opens_nothing_of_another_model },
    { "ui.reorder.tree_source_ends_meanwhile", test_tree_source_ends_meanwhile },
    { "ui.reorder.tree_to_another_control", test_tree_to_another_control },
    { "ui.reorder.tree_from_another_ui", test_tree_from_another_ui },
    { "ui.reorder.tree_out_of_memory", test_tree_out_of_memory },
    { "ui.reorder.tree_at_random", test_tree_at_random },
    { "ui.reorder.tree_stuck_on_release", test_tree_stuck_on_release },
};
LNV_TEST_SUITE_COUNT(ui_reorder_tree);
