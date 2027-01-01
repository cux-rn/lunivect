/*
 * Lunivect App - what a person listens to, one thing after the other (RFC-0059 §2). See a11y_tree.h.
 * SPDX-License-Identifier: MIT
 */
#include "a11y_tree.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* Of the UI, for the bridges in App (declared here as in app.c). */
LNV_EXTERN_C_BEGIN
const char *lnv_ui_get_builtin_str_(const LnvUi *ui, LnvUiStringId id);
LNV_EXTERN_C_END

LNV_EXTERN_C_BEGIN
bool lnv_uisem_can_cover_for_app_(const LnvUi *ui, LnvNode node);
LNV_EXTERN_C_END

/* ==== Numbers ================================================================================= */

#define AT_TIMES_BITS_ 11u
#define AT_TIMES_MAX_ ((1u << AT_TIMES_BITS_) - 1u)
#define AT_SLOTS_MAX_ (1u << 20u)

typedef struct LnvA11ySlot_ {
    LnvSemanticId id;          /* {0} = free, or used up */
    uint32_t times;            /* 1 .. AT_TIMES_MAX_: which one it is */
    uint32_t next;             /* of the free ones, 1 + slot */
    uint32_t seen;             /* the pass that has found it to be a stop */
    void *object;
} LnvA11ySlot_;

static LnvA11ySlot_ *at_slot_(const LnvA11yIds_ *t, uint32_t slot) { return LNV_VEC_AT(&t->slots, LnvA11ySlot_, slot); }

static uint32_t at_hash_(LnvSemanticId id)
{
    uint64_t h = ((uint64_t)id.node.id ^ ((uint64_t)id.sub_id << 32u)) * 0x9E3779B97F4A7C15ull;
    return (uint32_t)(h >> 32u);
}

/* Where it is in the table, or the empty place where it would be. */
static uint32_t at_find_(const LnvA11yIds_ *t, LnvSemanticId id)
{
    uint32_t i = at_hash_(id) & (t->cap - 1u);
    while (t->table[i] != 0u && !lnv_semantic_id_equal(at_slot_(t, t->table[i] - 1u)->id, id)) i = (i + 1u) & (t->cap - 1u);
    return i;
}

static bool at_grow_(LnvA11yIds_ *t)
{
    const uint32_t cap = t->cap != 0u ? t->cap * 2u : 64u;
    uint32_t *was = t->table, *table = (uint32_t *)lnv_alloc_array(t->allocator, cap, sizeof(*table), LNV_ALIGNOF(uint32_t));
    const uint32_t had = t->cap;
    size_t i;
    if (table == NULL) return false;
    memset(table, 0, (size_t)cap * sizeof(*table));
    t->table = table;
    t->cap = cap;
    for (i = 0u; i < t->slots.count; ++i) {
        const LnvA11ySlot_ *s = at_slot_(t, (uint32_t)i);
        if (!lnv_semantic_id_is_null(s->id)) t->table[at_find_(t, s->id)] = (uint32_t)i + 1u;
    }
    if (was != NULL) lnv_free(t->allocator, was, (size_t)had * sizeof(*was), LNV_ALIGNOF(uint32_t));
    return true;
}

void lnv_a11y_ids_init_(LnvA11yIds_ *t, const LnvAllocator *allocator, void (*drop)(void *object, void *user), void *user)
{
    memset(t, 0, sizeof(*t));
    t->allocator = allocator;
    t->drop = drop;
    t->user = user;
    lnv_vec_init(&t->slots, allocator, sizeof(LnvA11ySlot_), LNV_ALIGNOF(LnvA11ySlot_));
}

static void at_empty_(LnvA11yIds_ *t, LnvA11ySlot_ *s)
{
    void *object = s->object;
    s->object = NULL;
    if (object != NULL && t->drop != NULL) t->drop(object, t->user);
}

void lnv_a11y_ids_destroy_(LnvA11yIds_ *t)
{
    size_t i;
    for (i = 0u; i < t->slots.count; ++i) at_empty_(t, at_slot_(t, (uint32_t)i));
    lnv_vec_destroy(&t->slots);
    if (t->table != NULL) lnv_free(t->allocator, t->table, (size_t)t->cap * sizeof(*t->table), LNV_ALIGNOF(uint32_t));
    memset(t, 0, sizeof(*t));
}

uint32_t lnv_a11y_has_number_(const LnvA11yIds_ *t, LnvSemanticId id)
{
    uint32_t slot;
    if (t->cap == 0u || lnv_semantic_id_is_null(id)) return 0u;
    slot = t->table[at_find_(t, id)];
    return slot == 0u ? 0u : (slot - 1u) << AT_TIMES_BITS_ | at_slot_(t, slot - 1u)->times;
}

uint32_t lnv_a11y_number_(LnvA11yIds_ *t, LnvSemanticId id)
{
    const uint32_t has = lnv_a11y_has_number_(t, id);
    LnvA11ySlot_ *s;
    uint32_t slot;
    if (has != 0u || lnv_semantic_id_is_null(id)) return has;
    if (t->cap < (t->live + 1u) * 2u && !at_grow_(t)) return 0u;
    if (t->free_first != 0u) {
        slot = t->free_first - 1u;
        s = at_slot_(t, slot);
        t->free_first = s->next;
        if (t->free_first == 0u) t->free_last = 0u;
        s->times += 1u;
    } else {
        LnvA11ySlot_ fresh;
        if (t->slots.count >= AT_SLOTS_MAX_) {
            if (!t->told) LNV_LOG_ERRORF(NULL, "app", "%s", "a screen reader has been told of a million things; it does not hear of new ones");
            t->told = true;
            return 0u;
        }
        memset(&fresh, 0, sizeof(fresh));
        fresh.times = 1u;
        slot = (uint32_t)t->slots.count;
        if (lnv_vec_push(&t->slots, &fresh) != LNV_OK) return 0u;
        s = at_slot_(t, slot);
    }
    s->id = id;
    s->next = s->seen = 0u;
    t->table[at_find_(t, id)] = slot + 1u;
    t->live += 1u;
    if (id.sub_id != 0u) t->parts += 1u;
    return slot << AT_TIMES_BITS_ | s->times;
}

static LnvA11ySlot_ *at_live_(const LnvA11yIds_ *t, uint32_t number)
{
    const uint32_t slot = number >> AT_TIMES_BITS_;
    LnvA11ySlot_ *s;
    if (number == 0u || slot >= t->slots.count) return NULL;
    s = at_slot_(t, slot);
    return s->times == (number & AT_TIMES_MAX_) && !lnv_semantic_id_is_null(s->id) ? s : NULL;
}

LnvSemanticId lnv_a11y_id_(const LnvA11yIds_ *t, uint32_t number)
{
    const LnvSemanticId none = {{0u}, 0u, 0u};
    const LnvA11ySlot_ *s = at_live_(t, number);
    return s != NULL ? s->id : none;
}

void **lnv_a11y_object_(LnvA11yIds_ *t, uint32_t number)
{
    LnvA11ySlot_ *s = at_live_(t, number);
    return s != NULL ? &s->object : NULL;
}

/* Take what is at `i` out of the table, and move up what has had to go around it. */
static void at_take_(LnvA11yIds_ *t, uint32_t i)
{
    const uint32_t mask = t->cap - 1u, slot = t->table[i] - 1u;
    LnvA11ySlot_ *s = at_slot_(t, slot);
    uint32_t j = i;
    t->live -= 1u;
    if (s->id.sub_id != 0u) t->parts -= 1u;
    for (;;) {
        uint32_t home;
        j = (j + 1u) & mask;
        if (t->table[j] == 0u) break;
        home = at_hash_(at_slot_(t, t->table[j] - 1u)->id) & mask;
        if (((j - home) & mask) < ((j - i) & mask)) continue;          /* its own place is behind the hole */
        t->table[i] = t->table[j];
        i = j;
    }
    t->table[i] = 0u;
    memset(&s->id, 0, sizeof(s->id));
    s->next = 0u;
    if (s->times < AT_TIMES_MAX_) {                                    /* else it is used up: a number never comes back */
        if (t->free_last != 0u) at_slot_(t, t->free_last - 1u)->next = slot + 1u;
        else t->free_first = slot + 1u;
        t->free_last = slot + 1u;
    }
    at_empty_(t, s);
}

static void at_gone_one_(LnvA11yIds_ *t, LnvSemanticId id)
{
    const uint32_t i = at_find_(t, id);
    if (t->table[i] != 0u) at_take_(t, i);
}

void lnv_a11y_gone_(LnvA11yIds_ *t, LnvSemanticId id)
{
    if (t->cap == 0u || lnv_semantic_id_is_null(id)) return;
    at_gone_one_(t, id);
    if (id.sub_id == 0u && t->parts != 0u) {
        size_t i;
        for (i = 0u; i < t->slots.count; ++i) {
            const LnvSemanticId part = at_slot_(t, (uint32_t)i)->id;
            if (part.node.id == id.node.id) at_gone_one_(t, part);
        }
    }
}

/* Rows that a widget makes itself are not reported when they scroll away. Look now and then whether they are still there. */
static void at_sweep_(LnvA11yIds_ *t, const LnvUi *ui)
{
    size_t i;
    for (i = 0u; i < t->slots.count; ++i) {
        const LnvSemanticId part = at_slot_(t, (uint32_t)i)->id;
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (part.sub_id != 0u && lnv_ui_semantic_info(ui, part, &info) != LNV_OK) at_gone_one_(t, part);
    }
}

/* ==== One node ================================================================================ */

static LnvResult at_text_(LnvStrBuf *text, const char *s, size_t *at)
{
    *at = text->len;
    return lnv_strbuf_append(text, lnv_str_make(s != NULL ? s : "", s != NULL ? strlen(s) + 1u : 1u));
}

/* As many dots as the control shows. */
static LnvResult at_dots_(LnvStrBuf *text, const char *secret)
{
    LnvResult r = LNV_OK;
    for (; *secret != '\0' && r == LNV_OK; ++secret) {
        if (((uint8_t)*secret & 0xC0u) != 0x80u) r = lnv_strbuf_append_cstr(text, "\xE2\x80\xA2");
    }
    return r == LNV_OK ? lnv_strbuf_append(text, lnv_str_make("", 1u)) : r;
}

static LnvResult at_value_(const LnvUi *ui, LnvSemanticId id, LnvStrBuf *text, const LnvSemanticInfo *info, size_t *at)
{
    const LnvSemantics *b = &info->base;
    char number[48];
    if ((info->flags & LNV_SEM_FLAG_IS_PASSWORD) != 0u) {
        /* The control itself does not say how long it is. As many as it shows; what it is stays where it is. */
        const char *secret = id.sub_id == 0u ? lnv_node_get_string(ui, id.node, LNV_PROP_TEXT, NULL) : NULL;
        *at = text->len;
        return at_dots_(text, secret != NULL ? secret : "");
    }
    if (b->value_text != NULL && b->value_text[0] != '\0') return at_text_(text, b->value_text, at);
    if ((b->states & LNV_SEM_STATE_MIXED) != 0u) return at_text_(text, lnv_ui_get_builtin_str_(ui, LNV_UI_STR_PARTLY_CHECKED), at);
    number[0] = '\0';
    if (isfinite(b->value)) {
        const double value = (double)b->value, low = (double)b->min_value, high = (double)b->max_value;
        const int n = isfinite(b->min_value) && isfinite(b->max_value) && high > low
                          ? snprintf(number, sizeof(number), "%.0f%%", fmin(fmax((value - low) / (high - low), 0.0), 1.0) * 100.0)
                          : snprintf(number, sizeof(number), "%.6g", value);
        if (n < 0) number[0] = '\0';
    }
    return at_text_(text, number, at);
}

LnvResult lnv_a11y_read_(const LnvUi *ui, LnvSemanticId id, LnvStrBuf *text, LnvA11yNode_ *out)
{
    LnvSemanticInfo info = lnv_semantic_info_init();
    LnvSemantics other;
    size_t name = text->len, value = 0u, hint = 0u;
    bool asked = true;
    LnvResult r = lnv_ui_semantic_info(ui, id, &info);
    memset(out, 0, sizeof(*out));
    if (r != LNV_OK) return r;
    if (info.base.name != NULL && info.base.name[0] != '\0') {
        r = at_text_(text, info.base.name, &name);
        asked = false;
    } else if (info.base.labelled_by.id != 0u && lnv_ui_semantics(ui, info.base.labelled_by, &other) == LNV_OK && other.name != NULL &&
               other.name[0] != '\0') {
        r = at_text_(text, other.name, &name);
    } else {
        if (lnv_a11y_is_control_(info.base.role)) r = lnv_a11y_name_inside_(ui, id, text);
        if (r == LNV_OK) r = lnv_strbuf_append(text, lnv_str_make("", 1u));
    }
    /* What was asked for above may have been the last thing to use the strings of `info`: they are in the buffer, or read again. */
    if (r == LNV_OK && asked) r = lnv_ui_semantic_info(ui, id, &info);
    if (r == LNV_OK) r = at_value_(ui, id, text, &info, &value);
    if (r == LNV_OK) r = at_text_(text, info.base.description, &hint);
    if (r != LNV_OK) return r;
    out->id = id;
    out->role = lnv_a11y_role_(ui, id, &info);
    out->name = text->data + name;
    out->value = text->data + value;
    out->hint = text->data + hint;
    out->states = info.base.states;
    out->actions = info.base.actions;
    out->flags = info.flags;
    out->bounds = info.bounds_dip;
    out->level = info.level;
    out->place = info.pos_in_set;
    out->places = info.set_size;
    return LNV_OK;
}

/* ==== The places where a reader stops ========================================================= */

#define AT_DEPTH_ 200u
#define AT_ROOM_ 16u                           /* for the children of one thing */
#define AT_PAUSE_NS_ LNV_NS_PER_SEC            /* a progress bar is not told more often */

void lnv_a11y_tree_init_(LnvA11yTree_ *t, LnvUi *ui, const LnvAllocator *allocator, void (*drop)(void *object, void *user), void *user)
{
    memset(t, 0, sizeof(*t));
    t->ui = ui;
    t->stale = true;
    lnv_a11y_ids_init_(&t->ids, allocator, drop, user);
    lnv_vec_init(&t->stops, allocator, sizeof(LnvA11yStop_), LNV_ALIGNOF(LnvA11yStop_));
    lnv_vec_init(&t->before, allocator, sizeof(LnvA11yStop_), LNV_ALIGNOF(LnvA11yStop_));
    lnv_vec_init(&t->walk, allocator, sizeof(LnvSemanticId), LNV_ALIGNOF(LnvSemanticId));
    lnv_strbuf_init(&t->say, allocator);
}

void lnv_a11y_tree_destroy_(LnvA11yTree_ *t)
{
    lnv_a11y_ids_destroy_(&t->ids);
    lnv_vec_destroy(&t->stops);
    lnv_vec_destroy(&t->before);
    lnv_vec_destroy(&t->walk);
    lnv_strbuf_destroy(&t->say);
    memset(t, 0, sizeof(*t));
}

/* Put the children of `id` on the pile. How many. Asked for only once if there are no more than the last time: it is not cheap. */
static uint32_t at_children_(LnvA11yTree_ *t, LnvSemanticId id)
{
    const size_t from = t->walk.count, free = t->walk.capacity - from;
    size_t room = from == 0u && free > AT_ROOM_ ? free : AT_ROOM_;
    uint32_t n = 0u, i;
    for (i = 0u; i < 2u; ++i) {
        if (lnv_vec_resize(&t->walk, from + room) != LNV_OK) {
            t->failed = true;
            n = 0u;
            break;
        }
        n = lnv_ui_semantic_children_ex(t->ui, id, LNV_VEC_AT(&t->walk, LnvSemanticId, from), (uint32_t)room);
        if (n <= room) break;
        if (i == 0u) room = n;
        else n = (uint32_t)room;
    }
    (void)lnv_vec_resize(&t->walk, from + n);
    return n;
}

static void at_stop_(LnvA11yTree_ *t, size_t where, LnvSemanticId id, const LnvSemanticInfo *info, LnvSemanticId holder)
{
    LnvA11yStop_ s;
    LnvA11ySlot_ *slot;
    memset(&s, 0, sizeof(s));
    s.id = id;
    s.number = lnv_a11y_number_(&t->ids, id);
    s.place = info->pos_in_set;
    s.holder = holder;
    slot = at_live_(&t->ids, s.number); /* none if there was no memory for the number */
    if (slot == NULL || lnv_vec_insert(&t->stops, where, &s) != LNV_OK) {
        t->failed = true;
        return;
    }
    slot->seen = t->pass;
}

/* `id` has one of these. `parts`: that the widget draws itself. */
static bool at_has_(LnvA11yTree_ *t, LnvSemanticId id, LnvSemanticRole role, bool parts)
{
    const size_t from = t->walk.count;
    const uint32_t n = at_children_(t, id);
    bool has = false;
    uint32_t i;
    for (i = 0u; i < n && !has; ++i) {
        const LnvSemanticId in = *LNV_VEC_AT(&t->walk, LnvSemanticId, from + i);
        LnvSemanticInfo info = lnv_semantic_info_init();
        has = (!parts || in.sub_id != 0u) && lnv_ui_semantic_info(t->ui, in, &info) == LNV_OK && info.base.role == role;
    }
    (void)lnv_vec_resize(&t->walk, from);
    return has;
}

/* It has a name, or somebody else says what it is. */
static bool at_named_(const LnvSemanticInfo *info)
{
    return (info->base.name != NULL && info->base.name[0] != '\0') || info->base.labelled_by.id != 0u;
}

#define AT_IN_CONTROL_    1u
#define AT_IN_TABLE_ROWS_ 2u

static void at_walk_(LnvA11yTree_ *t, LnvSemanticId id, LnvSemanticId holder, uint32_t flags, uint32_t depth);

static void at_one_(LnvA11yTree_ *t, LnvSemanticId id, LnvSemanticId holder, uint32_t flags, uint32_t depth)
{
    const size_t from = t->stops.count;
    LnvSemanticInfo info = lnv_semantic_info_init();
    LnvSemanticRole role;
    bool named, in_control = (flags & AT_IN_CONTROL_) != 0u, plain_cell;
    if (lnv_ui_semantic_info(t->ui, id, &info) != LNV_OK) return;
    role = info.base.role;
    named = at_named_(&info);
    if (role == LNV_ROLE_TOOLTIP || role == LNV_ROLE_SEPARATOR) return;
    /* Plain cells inside a table whose virtual rows already read them do not form separate stops (KI-1075);
     * interactive controls inside those cells still stop during the walk below. */
    plain_cell = role == LNV_ROLE_TABLE_CELL && (flags & AT_IN_TABLE_ROWS_) != 0u &&
                 (info.base.states & LNV_SEM_STATE_FOCUSABLE) == 0u &&
                 (info.base.actions & LNV_SEM_ACTION_CLICK) == 0u;
    if (lnv_a11y_is_control_(role) && !plain_cell && !(role == LNV_ROLE_TABLE_ROW && at_has_(t, id, LNV_ROLE_TABLE_CELL, false))) {
        at_stop_(t, from, id, &info, holder);
        at_walk_(t, id, holder, flags | AT_IN_CONTROL_, depth); /* what is written in it is its name; another control in it stops too */
        return;
    }
    if (lnv_a11y_is_said_(role)) {
        if (named && !in_control) at_stop_(t, from, id, &info, holder);
        at_walk_(t, id, holder, flags, depth);
        return;
    }
    if (role == LNV_ROLE_LIST || role == LNV_ROLE_TABLE || role == LNV_ROLE_TREE) holder = id;
    /* Its rows have said what is in the cells, which come after all of the rows. */
    if (role == LNV_ROLE_TABLE) {
        if (at_has_(t, id, LNV_ROLE_TABLE_ROW, true)) flags |= AT_IN_CONTROL_ | AT_IN_TABLE_ROWS_;
        else flags &= ~AT_IN_TABLE_ROWS_;
        in_control = (flags & AT_IN_CONTROL_) != 0u;
    }
    at_walk_(t, id, holder, flags, depth);
    /* It is announced itself if it can be reached with the keys, or if there is nothing in it that would be. */
    if ((role == LNV_ROLE_GENERIC || role == LNV_ROLE_GROUP) && (named ? (info.base.states & LNV_SEM_STATE_FOCUSABLE) != 0u : lnv_a11y_is_nameless_(t->ui, id, &info)))
        at_stop_(t, from, id, &info, holder);
    else if (t->stops.count == from && !in_control && (named || (info.base.actions & LNV_SEM_ACTION_CLICK) != 0u)) at_stop_(t, from, id, &info, holder);
}

static void at_walk_(LnvA11yTree_ *t, LnvSemanticId id, LnvSemanticId holder, uint32_t flags, uint32_t depth)
{
    const size_t from = t->walk.count;
    uint32_t i, n;
    if (depth >= AT_DEPTH_) return;
    n = at_children_(t, id);
    for (i = 0u; i < n; ++i) at_one_(t, *LNV_VEC_AT(&t->walk, LnvSemanticId, from + i), holder, flags, depth + 1u);
    (void)lnv_vec_resize(&t->walk, from);
}

/* Find the stops: of all there is, or only of the dialog or the menu that is open on top of it. Which. */
static LnvSemanticId at_look_(LnvA11yTree_ *t)
{
    const LnvSemanticId none = {{0u}, 0u, 0u}, root = lnv_ui_semantic_root(t->ui);
    const LnvVec was = t->before;
    LnvSemanticId screen = root;
    uint32_t i, n;
    t->before = t->stops;
    t->stops = was;
    lnv_vec_clear(&t->stops);
    t->pass += 1u;
    t->stale = t->failed = false;
    if (t->ids.parts > 1024u && t->ids.parts / 4u > t->before.count) at_sweep_(&t->ids, t->ui);
    lnv_vec_clear(&t->walk);
    n = at_children_(t, root);
    for (i = 0u; i < n; ++i) {
        const LnvSemanticId id = *LNV_VEC_AT(&t->walk, LnvSemanticId, i);
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (id.sub_id != 0u || !lnv_uisem_can_cover_for_app_(t->ui, id.node) || lnv_ui_semantic_info(t->ui, id, &info) != LNV_OK) continue;
        if ((info.flags & LNV_SEM_FLAG_IS_MODAL) != 0u || info.base.role == LNV_ROLE_MENU) screen = id;
    }
    if (lnv_semantic_id_equal(screen, root)) {
        for (i = 0u; i < n; ++i) at_one_(t, *LNV_VEC_AT(&t->walk, LnvSemanticId, i), none, 0u, 1u);
        lnv_vec_clear(&t->walk);
    } else {
        lnv_vec_clear(&t->walk);
        at_walk_(t, screen, none, 0u, 0u);
    }
    if (t->failed) t->stale = true;                        /* what there is now, and once more the next time */
    return screen;
}

const LnvA11yStop_ *lnv_a11y_stops_(LnvA11yTree_ *t, uint32_t *out_count)
{
    if (t->screen_count == 0u) {
        t->screens[0].id = at_look_(t);
        t->screens[0].cursor = 0u;
        t->screen_count = 1u;
    }
    *out_count = (uint32_t)t->stops.count;
    return (const LnvA11yStop_ *)t->stops.data;
}

bool lnv_a11y_is_stop_(const LnvA11yTree_ *t, uint32_t number)
{
    const LnvA11ySlot_ *s = at_live_(&t->ids, number);
    return s != NULL && s->seen == t->pass;
}

/* ==== What has happened ======================================================================= */

void lnv_a11y_observe_(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    LnvA11yTree_ *t = (LnvA11yTree_ *)user;
    const LnvSemanticId on = lnv_a11y_id_(&t->ids, t->cursor);
    uint32_t i;
    LNV_UNUSED(ui);
    for (i = 0u; i < count; ++i) {
        const LnvSemanticEvent *e = &events[i];
        const bool here = !lnv_semantic_id_is_null(on) && lnv_semantic_id_equal(e->id, on);
        switch (e->kind) {
        /* These come first. A list can use the same node for another row in the same update: that one gets a number of its own, since
         * numbers are only given when the stops are looked for, after all of this. */
        case LNV_SEM_EVENT_NODE_DESTROYED:
            lnv_a11y_gone_(&t->ids, e->id);
            t->stale = true;
            break;
        case LNV_SEM_EVENT_STRUCTURE_CHANGED: t->stale = true; break;
        case LNV_SEM_EVENT_NAME_CHANGED:
            if (t->renamed_count < LNV_A11Y_NAMES_) t->renamed[t->renamed_count++] = e->id;
            else t->stale = true;
            break;
        case LNV_SEM_EVENT_VALUE_CHANGED: t->value = t->value || here; break;
        case LNV_SEM_EVENT_STATE_CHANGED: t->state = t->state || here; break;
        case LNV_SEM_EVENT_FOCUS_CHANGED:
            t->focus = true;
            t->focused = e->id;
            break;
        case LNV_SEM_EVENT_LIVE_REGION:
            if (e->announcement != NULL && e->announcement[0] != '\0') {
                const size_t before = t->say.len;
                if (lnv_strbuf_append_cstr(&t->say, e->live_region == LNV_LIVE_ASSERTIVE ? "!" : ".") != LNV_OK ||
                    lnv_strbuf_append(&t->say, lnv_str_make(e->announcement, strlen(e->announcement) + 1u)) != LNV_OK) {
                    t->say.len = before;                   /* not half of it */
                }
            }
            break;
        default: break;
        }
    }
}

const char *lnv_a11y_say_(LnvA11yTree_ *t, bool *out_now)
{
    const char *text;
    if (t->said >= t->say.len) {
        lnv_strbuf_clear(&t->say);
        t->said = 0u;
        return NULL;
    }
    *out_now = t->say.data[t->said] == '!';
    text = t->say.data + t->said + 1u;
    t->said += strlen(text) + 2u;
    return text;
}

/* Who takes over from what is gone: in the same list the row that is now where it was; the box of which it was an item; else the next one
 * that is still there; else the one before it. */
static uint32_t at_heir_(const LnvA11yTree_ *t, uint32_t number)
{
    const size_t n = t->before.count;
    size_t i, k;
    for (i = 0u; i < n && LNV_VEC_AT(&t->before, LnvA11yStop_, i)->number != number; ++i) { }
    if (i == n) return 0u;
    {
        const LnvA11yStop_ *was = LNV_VEC_AT(&t->before, LnvA11yStop_, i);
        for (k = 0u; k < t->stops.count && was->place != 0u && !lnv_semantic_id_is_null(was->holder); ++k) {
            const LnvA11yStop_ *s = LNV_VEC_AT(&t->stops, LnvA11yStop_, k);
            if (s->place == was->place && lnv_semantic_id_equal(s->holder, was->holder)) return s->number;
        }
        if (was->id.sub_id != 0u) {
            const uint32_t box = lnv_a11y_has_number_(&t->ids, lnv_semantic_id_node(was->id.node));
            if (lnv_a11y_is_stop_(t, box)) return box;
        }
    }
    for (k = i + 1u; k < n; ++k) {
        const uint32_t next = LNV_VEC_AT(&t->before, LnvA11yStop_, k)->number;
        if (lnv_a11y_is_stop_(t, next)) return next;
    }
    for (k = i; k > 0u; --k) {
        const uint32_t last = LNV_VEC_AT(&t->before, LnvA11yStop_, k - 1u)->number;
        if (lnv_a11y_is_stop_(t, last)) return last;
    }
    return 0u;
}

static uint32_t at_first_(const LnvA11yTree_ *t) { return t->stops.count != 0u ? LNV_VEC_AT(&t->stops, LnvA11yStop_, 0u)->number : 0u; }

static bool at_same_(const LnvA11yTree_ *t)
{
    size_t i;
    if (t->stops.count != t->before.count) return false;
    for (i = 0u; i < t->stops.count; ++i) {
        if (LNV_VEC_AT(&t->stops, LnvA11yStop_, i)->number != LNV_VEC_AT(&t->before, LnvA11yStop_, i)->number) return false;
    }
    return true;
}

/* Another dialog or menu than before is on top, or none any more. */
static void at_switch_(LnvA11yTree_ *t, LnvSemanticId screen, LnvA11yNews_ *out)
{
    uint32_t i;
    for (i = t->screen_count; i > 0u && !lnv_semantic_id_equal(t->screens[i - 1u].id, screen); --i) { }
    out->screen = true;
    t->screens[t->screen_count - 1u].cursor = t->cursor;
    if (i != 0u) {                                         /* back: to where it was */
        t->screen_count = i;
        out->to = t->screens[i - 1u].cursor;
        if (!lnv_a11y_is_stop_(t, out->to)) out->to = 0u;
    } else {
        for (; t->screen_count > 1u; --t->screen_count) {  /* one instead of another that is gone */
            LnvSemanticInfo info = lnv_semantic_info_init();
            if (lnv_ui_semantic_info(t->ui, t->screens[t->screen_count - 1u].id, &info) == LNV_OK) break;
        }
        if (t->screen_count < LNV_A11Y_SCREENS_) t->screen_count += 1u;
        t->screens[t->screen_count - 1u].id = screen;
    }
    if (out->to == 0u) out->to = at_first_(t);
}

/* A progress bar is told once in a second. What is held back is told with a later update. */
static bool at_now_(LnvA11yTree_ *t, int64_t now_ns)
{
    LnvSemanticInfo info = lnv_semantic_info_init();
    if (lnv_ui_semantic_info(t->ui, lnv_a11y_id_(&t->ids, t->cursor), &info) != LNV_OK) return false;
    if (info.base.role != LNV_ROLE_PROGRESS) return true;
    if (t->told_ns != 0 && now_ns - t->told_ns < AT_PAUSE_NS_) return false;
    t->told_ns = now_ns;
    return true;
}

/* What has a name now may be a stop, and what has none any more is not. One that has had another one before, and still has one, is what it
 * was: a clock that somebody else hears of all the time does not cost anything. */
static void at_renamed_(LnvA11yTree_ *t)
{
    uint32_t i, k;
    if (t->stale) memset(t->named, 0, sizeof(t->named));                           /* what was not there has not said what became of its name */
    for (i = 0u; i < t->renamed_count; ++i) {
        LnvSemanticInfo info = lnv_semantic_info_init();
        const bool named = lnv_ui_semantic_info(t->ui, t->renamed[i], &info) == LNV_OK && at_named_(&info);
        for (k = 0u; k < LNV_A11Y_NAMES_ && !lnv_semantic_id_equal(t->named[k], t->renamed[i]); ++k) { }
        if (!named || k == LNV_A11Y_NAMES_) t->stale = true;
        if (!named && k < LNV_A11Y_NAMES_) t->named[k].node.id = 0u;
        if (!named || k < LNV_A11Y_NAMES_) t->renamed[i].node.id = 0u;             /* it is among them, or does not belong there */
    }
}

/* What the name of the thing under the cursor is. It can be from what is in it, so no event says that it is another one. Without
 * memory: as before. */
static uint64_t at_heard_(LnvA11yTree_ *t)
{
    const LnvSemanticId on = lnv_a11y_id_(&t->ids, t->cursor);
    uint64_t hash = t->heard;
    LnvStrBuf text;
    LnvA11yNode_ node;
    if (lnv_semantic_id_is_null(on)) return 0u;
    lnv_strbuf_init(&text, t->say.allocator);
    if (lnv_a11y_read_(t->ui, on, &text, &node) == LNV_OK) hash = lnv_hash_bytes(node.name, strlen(node.name), 1u);
    lnv_strbuf_destroy(&text);
    return hash;
}

bool lnv_a11y_news_(LnvA11yTree_ *t, int64_t now_ns, LnvA11yNews_ *out)
{
    bool names;
    uint32_t i;
    memset(out, 0, sizeof(*out));
    if (t->screen_count == 0u) {                           /* nobody has asked for the stops: nothing can have changed for them */
        t->value = t->name = t->state = t->focus = false;
        t->renamed_count = 0u;
        return t->said < t->say.len;
    }
    names = t->stale || t->renamed_count != 0u;
    at_renamed_(t);
    if (t->stale) {
        const LnvSemanticId screen = at_look_(t);
        if (!lnv_semantic_id_equal(screen, t->screens[t->screen_count - 1u].id)) {
            at_switch_(t, screen, out);
        } else if (t->cursor != 0u && !lnv_a11y_is_stop_(t, t->cursor)) {
            out->layout = true;
            out->to = at_heir_(t, t->cursor);
            if (out->to == 0u) {                           /* another page */
                out->layout = false;
                out->screen = true;
                out->to = at_first_(t);
            }
        } else if (!at_same_(t)) {
            out->layout = true;
        }
    }
    for (i = 0u; i < t->renamed_count; ++i) {
        if (t->renamed[i].node.id != 0u) t->named[t->named_next++ % LNV_A11Y_NAMES_] = t->renamed[i];
    }
    t->renamed_count = 0u;
    if (t->focus) {
        const uint32_t number = lnv_a11y_has_number_(&t->ids, t->focused);
        t->focus = false;
        if (number != t->cursor && lnv_a11y_is_stop_(t, number)) {
            out->layout = !out->screen;
            out->to = number;
        }
    }
    if (out->to != 0u) {
        t->cursor = out->to;
        t->heard = at_heard_(t);
        t->value = t->name = t->state = false;             /* it is read anyway */
    } else {
        if (names && t->cursor != 0u) {
            const uint64_t heard = at_heard_(t);
            t->name = t->name || heard != t->heard;
            t->heard = heard;
        }
        if ((t->value || t->name || t->state) && at_now_(t, now_ns)) {
            out->value = t->value;
            out->name = t->name;
            out->state = t->state;
            t->value = t->name = t->state = false;
        }
    }
    return out->screen || out->layout || out->value || out->name || out->state || t->said < t->say.len;
}

uint32_t lnv_a11y_edited_(const LnvA11yTree_ *t)
{
    const uint32_t number = lnv_a11y_has_number_(&t->ids, lnv_ui_semantic_focused(t->ui));
    return lnv_a11y_is_stop_(t, number) ? number : 0u;
}

bool lnv_a11y_news_edited_(LnvA11yTree_ *t, int64_t now_ns, bool typing, uint32_t was, uint32_t *out_is, LnvA11yNews_ *out)
{
    const bool any = lnv_a11y_news_(t, now_ns, out);
    const uint32_t is = typing ? lnv_a11y_edited_(t) : 0u;       /* not before: the field may have been made in this update */
    *out_is = is;
    if (is == was && !(out->screen && is != 0u)) return any;
    if (!out->screen) out->layout = true;
    out->value = out->name = out->state = false;                /* it is read anyway */
    if (is == 0u) {
        if (out->to == 0u) out->to = t->cursor;
    } else {
        out->to = t->cursor = is;
        t->heard = at_heard_(t);
    }
    return true;
}

void lnv_a11y_note_(LnvA11yNotes_ *n, uint32_t number, LnvSemanticEventKind kind, uint32_t focused, uint32_t cursor)
{
    uint32_t k;
    for (k = 0u; k < n->count; ++k) {
        if (n->at[k].number == number && n->at[k].kind == kind) return;
    }
    if (k == LNV_A11Y_NOTES_) {
        if (number != focused && number != cursor) return;
        while (k != 0u && (n->at[k - 1u].number == focused || n->at[k - 1u].number == cursor)) --k;
        if (k == 0u) return;
        k -= 1u;
    } else {
        n->count += 1u;
    }
    n->at[k].number = number;
    n->at[k].kind = kind;
}

/* ==== The cursor ============================================================================== */

/* The last row that is seen, or the first one, and there are more behind it: a page further, but so that this row stays. */
static void at_page_(LnvA11yTree_ *t, const LnvA11yStop_ *s, const LnvSemanticInfo *row)
{
    LnvSemanticInfo list = lnv_semantic_info_init();
    bool first = true, last = true;
    float seen, hidden, by, percent;
    LnvValue arg;
    size_t i;
    if (lnv_ui_semantic_info(t->ui, s->holder, &list) != LNV_OK || (list.base.actions & LNV_SEM_ACTION_SCROLL) == 0u) return;
    if (!(list.scroll_v_percent >= 0.0f) || !(list.scroll_v_view_percent > 0.0f) || list.scroll_v_view_percent >= 100.0f) return;
    for (i = 0u; i < t->stops.count; ++i) {
        const LnvA11yStop_ *o = LNV_VEC_AT(&t->stops, LnvA11yStop_, i);
        if (o->place == 0u || !lnv_semantic_id_equal(o->holder, s->holder)) continue;
        if (o->place < s->place) first = false;
        if (o->place > s->place) last = false;
    }
    if (first == last || (first && s->place == 1u) || (last && row->set_size != 0u && s->place >= row->set_size)) return;
    seen = list.bounds_dip.h;
    hidden = seen * 100.0f / list.scroll_v_view_percent - seen;
    by = lnv_maxf(seen - row->bounds_dip.h * 1.5f, row->bounds_dip.h);
    if (!(hidden > 0.0f)) return;
    percent = lnv_clampf(list.scroll_v_percent + (last ? by : -by) / hidden * 100.0f, 0.0f, 100.0f);
    memset(&arg, 0, sizeof(arg));
    arg.type = LNV_VALUE_POINT;
    arg.u.vec2 = lnv_vec2(-1.0f, percent);
    (void)lnv_ui_semantic_action_ex(t->ui, s->holder, LNV_SEM_ACTION_SCROLL, &arg);
}

static void at_on_(LnvA11yTree_ *t, uint32_t number, bool pages)
{
    const LnvSemanticId id = lnv_a11y_id_(&t->ids, number);
    LnvSemanticInfo info = lnv_semantic_info_init();
    size_t i;
    t->cursor = lnv_semantic_id_is_null(id) ? 0u : number;
    if (t->cursor == 0u || lnv_ui_semantic_info(t->ui, id, &info) != LNV_OK) return;
    if ((info.base.actions & LNV_SEM_ACTION_SCROLL_INTO_VIEW) != 0u) (void)lnv_ui_semantic_action_ex(t->ui, id, LNV_SEM_ACTION_SCROLL_INTO_VIEW, NULL);
    for (i = pages ? 0u : t->stops.count; i < t->stops.count; ++i) {
        const LnvA11yStop_ s = *LNV_VEC_AT(&t->stops, LnvA11yStop_, i);
        if (s.number != number) continue;
        if (s.place != 0u && !lnv_semantic_id_is_null(s.holder)) at_page_(t, &s, &info);
        break;
    }
    t->heard = at_heard_(t);
}

void lnv_a11y_on_(LnvA11yTree_ *t, uint32_t number) { at_on_(t, number, false); }
void lnv_a11y_reached_(LnvA11yTree_ *t, uint32_t number) { at_on_(t, number, true); }

/* One way of a scroll view: where it is, in percent of the way, and where a page further is. */
static bool at_further_(float percent, float view, int by, float *out)
{
    const float page = view >= 100.0f ? 0.0f : 90.0f * view / (100.0f - view);         /* a tenth of it stays, to find the place again */
    if (by == 0 || !(percent >= 0.0f) || !(view > 0.0f) || !(page > 0.0f)) return false;
    *out = lnv_clampf(percent + (by > 0 ? page : -page), 0.0f, 100.0f);
    return fabsf(*out - percent) > 0.01f;
}

bool lnv_a11y_scroll_(LnvA11yTree_ *t, uint32_t number, int dx, int dy, uint32_t *out_page, uint32_t *out_pages)
{
    LnvSemanticId id = lnv_a11y_id_(&t->ids, number);
    uint32_t guard;
    *out_page = *out_pages = 0u;
    for (guard = 0u; guard < AT_DEPTH_ && !lnv_semantic_id_is_null(id); ++guard) {
        LnvSemanticInfo info = lnv_semantic_info_init();
        LnvValue arg;
        memset(&arg, 0, sizeof(arg));
        arg.type = LNV_VALUE_POINT;
        arg.u.vec2 = lnv_vec2(-1.0f, -1.0f);
        if (lnv_ui_semantic_info(t->ui, id, &info) != LNV_OK) return false;
        if ((info.base.actions & LNV_SEM_ACTION_SCROLL) != 0u) {
            const bool x = at_further_(info.scroll_h_percent, info.scroll_h_view_percent, dx, &arg.u.vec2.x);
            const bool y = at_further_(info.scroll_v_percent, info.scroll_v_view_percent, dy, &arg.u.vec2.y);
            if ((x || y) && lnv_ui_semantic_action_ex(t->ui, id, LNV_SEM_ACTION_SCROLL, &arg) == LNV_OK) {
                const float view = y ? info.scroll_v_view_percent : info.scroll_h_view_percent, now = y ? arg.u.vec2.y : arg.u.vec2.x;
                *out_pages = (uint32_t)lnv_minf(ceilf(100.0f / view - 0.01f), 1.0e6f);
                *out_page = 1u + (uint32_t)(now / 100.0f * (float)(*out_pages - 1u) + 0.5f);
                return true;
            }
        }
        id = lnv_ui_semantic_parent(t->ui, id);
    }
    return false;
}

uint32_t lnv_a11y_at_(LnvA11yTree_ *t, LnvVec2 at)
{
    LnvSemanticId id = lnv_ui_semantic_hit_test(t->ui, at);
    uint32_t guard, count = 0u;
    (void)lnv_a11y_stops_(t, &count);
    for (guard = 0u; guard < AT_DEPTH_ && !lnv_semantic_id_is_null(id); ++guard) {
        const uint32_t number = lnv_a11y_has_number_(&t->ids, id);
        if (lnv_a11y_is_stop_(t, number)) return number;
        id = lnv_ui_semantic_parent(t->ui, id);
    }
    return 0u;
}
