/*
 * Lunivect App - a window for a reader that asks on another thread than that of the UI (RFC-0059 §3). See a11y_shot.h.
 * SPDX-License-Identifier: MIT
 */
#include "a11y_shot.h"

#include <math.h>
#include <string.h>

/* Of the UI, for the bridges in App (declared here as in app.c). */
LNV_EXTERN_C_BEGIN
const char *lnv_ui_get_builtin_str_(const LnvUi *ui, LnvUiStringId id);
bool lnv_ui_text_select_for_app_(LnvUi *ui, LnvNode node, size_t from, size_t to);
LNV_EXTERN_C_END

#define SH_DEPTH_ 200u
#define SH_ROOM_ 16u
#define SH_PAUSE_NS_ (LNV_NS_PER_SEC / 10)     /* between two blocks */
#define SH_TELL_NS_ LNV_NS_PER_SEC             /* a clock or a progress bar somewhere in the window is not told more often */
#define SH_TEXT_MAX_ 100000u                   /* bytes: the system carries no more than about a megabyte from one program to another */

/* ==== Texts =================================================================================== */

/* How many units of UTF-16 the first `bytes` bytes are. */
static int32_t sh_units_(const char *text, size_t bytes)
{
    int32_t n = 0;
    size_t i;
    for (i = 0u; i < bytes && text[i] != '\0'; ++i) {
        const uint8_t c = (uint8_t)text[i];
        if ((c & 0xC0u) != 0x80u) n += c >= 0xF0u ? 2 : 1;
    }
    return n;
}

/* The byte where unit `units` begins, or that behind the text. */
static size_t sh_byte_(const char *text, int32_t units)
{
    size_t i = 0u;
    while (units > 0 && text[i] != '\0') {
        units -= (uint8_t)text[i] >= 0xF0u ? 2 : 1;
        do ++i; while (((uint8_t)text[i] & 0xC0u) == 0x80u);
    }
    return i;
}

static bool sh_text_(LnvA11yShots_ *s, const char *text, uint32_t *out)
{
    size_t n = strlen(text);
    uint32_t size;
    *out = 0u;
    if (n == 0u) return true;
    if (n > SH_TEXT_MAX_) {
        n = SH_TEXT_MAX_;
        while (n != 0u && ((uint8_t)text[n] & 0xC0u) == 0x80u) --n;
    }
    size = (uint32_t)n;
    if (s->block.len > (size_t)INT32_MAX - n - sizeof(size)) return false;
    *out = (uint32_t)s->block.len;
    s->words = lnv_hash_bytes(text, n, s->words);
    return lnv_strbuf_append(&s->block, lnv_str_make((const char *)&size, sizeof(size))) == LNV_OK &&
           lnv_strbuf_append(&s->block, lnv_str_make(text, n)) == LNV_OK;
}

/* ==== One node ================================================================================ */

static uint32_t sh_kind_(LnvSemanticRole role)
{
    switch (role) {
    case LNV_ROLE_TEXT: return LNV_A11Y_IS_TEXT_;
    case LNV_ROLE_IMAGE: case LNV_ROLE_CANVAS: case LNV_ROLE_GRAPH: return LNV_A11Y_IS_IMAGE_;
    case LNV_ROLE_BUTTON: case LNV_ROLE_MENU_ITEM: case LNV_ROLE_TABLE_HEADER: return LNV_A11Y_IS_BUTTON_;
    case LNV_ROLE_CHECKBOX: return LNV_A11Y_IS_CHECK_BOX_;
    case LNV_ROLE_RADIO: return LNV_A11Y_IS_RADIO_;
    case LNV_ROLE_SWITCH: return LNV_A11Y_IS_SWITCH_;
    case LNV_ROLE_SLIDER: case LNV_ROLE_SPIN_BUTTON: return LNV_A11Y_IS_SLIDER_;
    case LNV_ROLE_PROGRESS: return LNV_A11Y_IS_PROGRESS_;
    case LNV_ROLE_TEXT_FIELD: case LNV_ROLE_TEXT_AREA: return LNV_A11Y_IS_EDIT_;
    case LNV_ROLE_COMBO_BOX: return LNV_A11Y_IS_CHOICE_;
    case LNV_ROLE_LIST: case LNV_ROLE_TABLE: case LNV_ROLE_TREE: return LNV_A11Y_IS_LIST_;
    case LNV_ROLE_TAB_LIST: return LNV_A11Y_IS_TABS_;
    case LNV_ROLE_DIALOG: case LNV_ROLE_MENU: return LNV_A11Y_IS_DIALOG_;
    case LNV_ROLE_LINK: return LNV_A11Y_IS_LINK_;
    case LNV_ROLE_TAB: return LNV_A11Y_IS_TAB_;
    default: return LNV_A11Y_IS_THING_;
    }
}

/* What the flags say of its actions. */
static uint32_t sh_can_(const LnvA11yNode_ *n)
{
    static const struct { uint32_t action, flag; } k_can[9] = {
        {LNV_SEM_ACTION_CLICK | LNV_SEM_ACTION_SELECT, LNV_A11Y_CAN_CLICK_}, {LNV_SEM_ACTION_EXPAND, LNV_A11Y_CAN_OPEN_},
        {LNV_SEM_ACTION_COLLAPSE, LNV_A11Y_CAN_SHUT_}, {LNV_SEM_ACTION_INCREMENT, LNV_A11Y_CAN_MORE_},
        {LNV_SEM_ACTION_DECREMENT, LNV_A11Y_CAN_LESS_}, {LNV_SEM_ACTION_MOVE_BACKWARD, LNV_A11Y_CAN_UP_},
        {LNV_SEM_ACTION_MOVE_FORWARD, LNV_A11Y_CAN_DOWN_}, {LNV_SEM_ACTION_SCROLL_INTO_VIEW, LNV_A11Y_CAN_SHOW_},
        {LNV_SEM_ACTION_FOCUS, LNV_A11Y_CAN_FOCUS_},
    };
    uint32_t f = 0u, i;
    for (i = 0u; i < LNV_ARRAY_COUNT(k_can); ++i) if ((n->actions & k_can[i].action) != 0u) f |= k_can[i].flag;
    if ((n->states & LNV_SEM_STATE_DISABLED) != 0u) f &= LNV_A11Y_CAN_SHOW_;
    return f;
}

static uint32_t sh_flags_(const LnvA11yNode_ *n, const LnvSemanticInfo *info)
{
    static const struct { uint32_t state, flag; } k_is[6] = {
        {LNV_SEM_STATE_CHECKED, LNV_A11Y_CHECKED_}, {LNV_SEM_STATE_MIXED, LNV_A11Y_MIXED_}, {LNV_SEM_STATE_SELECTED, LNV_A11Y_SELECTED_},
        {LNV_SEM_STATE_DISABLED, LNV_A11Y_DISABLED_}, {LNV_SEM_STATE_FOCUSED, LNV_A11Y_FOCUSED_}, {LNV_SEM_STATE_INVALID, LNV_A11Y_INVALID_},
    };
    const LnvSemanticRole role = n->role;
    const bool live = (n->states & (LNV_SEM_STATE_DISABLED | LNV_SEM_STATE_READ_ONLY)) == 0u;
    uint32_t f = sh_can_(n), i;
    for (i = 0u; i < LNV_ARRAY_COUNT(k_is); ++i) if ((n->states & k_is[i].state) != 0u) f |= k_is[i].flag;
    if (!live) f &= ~(LNV_A11Y_CAN_MORE_ | LNV_A11Y_CAN_LESS_);
    if (role == LNV_ROLE_CHECKBOX || role == LNV_ROLE_RADIO || role == LNV_ROLE_SWITCH ||
        ((role == LNV_ROLE_BUTTON || role == LNV_ROLE_MENU_ITEM) &&
         ((n->flags & LNV_SEM_FLAG_CHECKABLE) != 0u || (f & (LNV_A11Y_CHECKED_ | LNV_A11Y_MIXED_)) != 0u)))
        f |= LNV_A11Y_CHECKABLE_;
    if (role == LNV_ROLE_RADIO && (f & LNV_A11Y_SELECTED_) != 0u) f = (f & ~LNV_A11Y_SELECTED_) | LNV_A11Y_CHECKED_;
    if (role == LNV_ROLE_TEXT_AREA) f |= LNV_A11Y_LINES_;
    if (role == LNV_ROLE_TEXT_FIELD || role == LNV_ROLE_TEXT_AREA) {
        if ((n->flags & LNV_SEM_FLAG_IS_PASSWORD) != 0u) f |= LNV_A11Y_PASSWORD_;
        if (live && (n->actions & LNV_SEM_ACTION_SET_VALUE) != 0u) f |= LNV_A11Y_CAN_WRITE_;
        if ((f & LNV_A11Y_CAN_FOCUS_) != 0u) f |= LNV_A11Y_CAN_CLICK_;             /* which is how somebody begins to write */
    }
    if ((role == LNV_ROLE_SLIDER || role == LNV_ROLE_PROGRESS || role == LNV_ROLE_SPIN_BUTTON) && isfinite(info->base.value) &&
        isfinite(info->base.min_value) && isfinite(info->base.max_value) && info->base.max_value > info->base.min_value) {
        f |= LNV_A11Y_HAS_RANGE_;
        if (live && (n->actions & LNV_SEM_ACTION_SET_VALUE) != 0u) f |= LNV_A11Y_CAN_SET_;
    }
    if (role == LNV_ROLE_TABLE_HEADER || (n->level != 0u && role != LNV_ROLE_TREE_ITEM)) f |= LNV_A11Y_HEADING_;
    if (role == LNV_ROLE_TREE) f |= LNV_A11Y_TREE_;
    if ((n->flags & LNV_SEM_FLAG_MULTISELECT) != 0u) f |= LNV_A11Y_MULTI_;
    return f;
}

/* How far it is scrolled and which ways it goes on. True: it goes on at all. */
static bool sh_scroll_(const LnvSemanticInfo *info, float scale, LnvA11yShotNode_ *n)
{
    const bool down = info->scroll_v_percent >= 0.0f && info->scroll_v_view_percent > 0.0f && info->scroll_v_view_percent < 100.0f;
    const bool across = info->scroll_h_percent >= 0.0f && info->scroll_h_view_percent > 0.0f && info->scroll_h_view_percent < 100.0f;
    const float at = down ? info->scroll_v_percent : info->scroll_h_percent, part = down ? info->scroll_v_view_percent : info->scroll_h_view_percent;
    const float seen = (down ? info->bounds_dip.h : info->bounds_dip.w) * scale;
    float most;
    if ((info->base.actions & LNV_SEM_ACTION_SCROLL) == 0u || (!down && !across)) return false;
    if (!down) n->flags |= LNV_A11Y_ACROSS_;
    if (at > 0.01f) n->flags |= LNV_A11Y_CAN_BACK_;
    if (at < 99.99f) n->flags |= LNV_A11Y_CAN_FORWARD_;
    most = lnv_clampf(seen * 100.0f / part - seen, 1.0f, 1.0e9f);
    n->scroll_most = (int32_t)most;
    n->scroll = (int32_t)(most * lnv_clampf(at, 0.0f, 100.0f) / 100.0f);
    return true;
}

static int32_t sh_pixel_(float dip, float scale) { return (int32_t)lnv_clampf(floorf(dip * scale + 0.5f), -1.0e9f, 1.0e9f); }

static void sh_place_(LnvA11yShotNode_ *n, LnvRect r, LnvRect clip, float scale)
{
    const LnvRect seen = lnv_rect_intersect(r, clip);
    if (seen.w > 0.0f && seen.h > 0.0f) {
        n->flags |= LNV_A11Y_SEEN_;
        r = seen;
    }
    n->left = sh_pixel_(r.x, scale);
    n->top = sh_pixel_(r.y, scale);
    n->right = sh_pixel_(r.x + r.w, scale);
    n->bottom = sh_pixel_(r.y + r.h, scale);
}

/* ==== The block =============================================================================== */

typedef struct ShLook_ {
    LnvA11yShots_ *s;
    LnvVec nodes;                              /* LnvA11yShotNode_ */
    LnvStrBuf text;                            /* of one node */
    float scale;
    bool failed;
} ShLook_;

static LnvA11yShotNode_ *sh_node_(ShLook_ *k, int32_t i) { return LNV_VEC_AT(&k->nodes, LnvA11yShotNode_, (size_t)i); }

/* `id` as another node, or -1 without memory. `clip`: what can be seen of the window there. */
static int32_t sh_add_(ShLook_ *k, LnvSemanticId id, const LnvSemanticInfo *info, int32_t up, bool stop, LnvRect clip)
{
    LnvA11yShots_ *s = k->s;
    LnvA11yShotNode_ n;
    LnvA11yNode_ read;
    memset(&n, 0, sizeof(n));
    lnv_strbuf_clear(&k->text);
    n.number = lnv_a11y_number_(&s->tree.ids, id);
    n.up = up;
    n.from = n.to = -1;
    if (stop) {
        const LnvResult r = lnv_a11y_read_(s->ui, id, &k->text, &read);
        if (r != LNV_OK) {
            k->failed = k->failed || r == LNV_ERR_OUT_OF_MEMORY;
            return -1;
        }
        n.flags = sh_flags_(&read, info) | LNV_A11Y_STOP_;
    } else {
        memset(&read, 0, sizeof(read));
        read.role = info->base.role;
        read.states = info->base.states;
        read.flags = info->flags;
        read.name = info->base.name != NULL ? info->base.name : "";
        read.value = read.hint = "";
        n.flags = sh_flags_(&read, info);
    }
    n.kind = read.role == LNV_ROLE_TABLE_HEADER && (n.flags & LNV_A11Y_CAN_CLICK_) == 0u ? LNV_A11Y_IS_TEXT_ : sh_kind_(read.role);
    if (sh_scroll_(info, k->scale, &n) && n.kind == LNV_A11Y_IS_THING_) n.kind = (n.flags & LNV_A11Y_ACROSS_) != 0u ? LNV_A11Y_IS_SCROLL_ACROSS_ : LNV_A11Y_IS_SCROLL_;
    if ((n.flags & LNV_A11Y_HAS_RANGE_) != 0u) {
        n.low = info->base.min_value;
        n.high = info->base.max_value;
        n.now = lnv_clampf(info->base.value, n.low, n.high);
    }
    if (n.kind != LNV_A11Y_IS_LIST_) {
        n.place = read.place;
        n.places = read.places;
    }
    if (info->has_text_selection && n.kind == LNV_A11Y_IS_EDIT_) {
        n.from = sh_units_(read.value, info->text_sel_start);
        n.to = sh_units_(read.value, info->text_sel_end);
    }
    sh_place_(&n, info->bounds_dip, clip, k->scale);
    if (n.number == 0u || !sh_text_(s, read.name, &n.name) || !sh_text_(s, read.value, &n.value) || !sh_text_(s, read.hint, &n.hint) ||
        lnv_vec_push(&k->nodes, &n) != LNV_OK) {
        k->failed = true;
        return -1;
    }
    return (int32_t)k->nodes.count - 1;
}

static void sh_walk_(ShLook_ *k, LnvSemanticId id, int32_t up, LnvRect clip, uint32_t depth);

static void sh_one_(ShLook_ *k, LnvSemanticId id, int32_t up, LnvRect clip, uint32_t depth)
{
    LnvA11yShots_ *s = k->s;
    LnvSemanticInfo info = lnv_semantic_info_init();
    const uint32_t number = lnv_a11y_has_number_(&s->tree.ids, id);
    const bool stop = lnv_a11y_is_stop_(&s->tree, number);
    LnvSemanticRole role;
    bool scrolls, around;
    int32_t me = -1;
    if (lnv_ui_semantic_info(s->ui, id, &info) != LNV_OK) return;
    role = info.base.role;
    scrolls = (info.base.actions & LNV_SEM_ACTION_SCROLL) != 0u;
    around = scrolls || role == LNV_ROLE_LIST || role == LNV_ROLE_TABLE || role == LNV_ROLE_TREE || role == LNV_ROLE_TAB_LIST || role == LNV_ROLE_DIALOG ||
             role == LNV_ROLE_MENU;
    if (stop || around) {
        me = sh_add_(k, id, &info, up, stop, clip);
        if (me >= 0 && up >= 0) {
            LnvA11yShotNode_ *list = sh_node_(k, up);
            const LnvA11yShotNode_ *row = sh_node_(k, me);
            if ((list->kind == LNV_A11Y_IS_LIST_ || list->kind == LNV_A11Y_IS_TABS_ || list->kind == LNV_A11Y_IS_CHOICE_) && row->places > list->places) list->places = row->places;
        }
    }
    if (scrolls || role == LNV_ROLE_SCROLL_VIEW || role == LNV_ROLE_LIST || role == LNV_ROLE_TABLE || role == LNV_ROLE_TREE) clip = lnv_rect_intersect(clip, info.bounds_dip);
    sh_walk_(k, id, me >= 0 ? me : up, clip, depth);
    /* Around nothing, it is nothing. The texts stay: they are few, and the hashes have them. */
    if (me >= 0 && !stop && (size_t)me + 1u == k->nodes.count) (void)lnv_vec_resize(&k->nodes, (size_t)me);
}

static void sh_walk_(ShLook_ *k, LnvSemanticId id, int32_t up, LnvRect clip, uint32_t depth)
{
    LnvA11yShots_ *s = k->s;
    const size_t from = s->walk.count;
    uint32_t n = 0u, i, room = SH_ROOM_;
    if (depth >= SH_DEPTH_) return;
    for (i = 0u; i < 2u; ++i) {
        if (lnv_vec_resize(&s->walk, from + room) != LNV_OK) {
            k->failed = true;
            break;
        }
        n = lnv_ui_semantic_children_ex(s->ui, id, LNV_VEC_AT(&s->walk, LnvSemanticId, from), room);
        if (n <= room) break;
        if (i == 0u) room = n;
        else n = room;
    }
    if (k->failed) n = 0u;
    for (i = 0u; i < n; ++i) sh_one_(k, *LNV_VEC_AT(&s->walk, LnvSemanticId, from + i), up, clip, depth + 1u);
    (void)lnv_vec_resize(&s->walk, from);
}

/* Where the texts are changes when one of them does, which is no news of the others. */
static void sh_hash_(LnvA11yShots_ *s, const LnvA11yShotNode_ *n)
{
    const uint32_t moves = LNV_A11Y_SEEN_ | LNV_A11Y_CAN_FORWARD_ | LNV_A11Y_CAN_BACK_;
    const uint32_t shape[3] = {n->number, (uint32_t)n->up, n->kind};
    const uint32_t words[6] = {n->flags & ~moves, (uint32_t)n->from, (uint32_t)n->to, n->place, n->places,
                               (n->name != 0u ? 1u : 0u) | (n->value != 0u ? 2u : 0u) | (n->hint != 0u ? 4u : 0u)};
    const float range[3] = {n->low, n->high, n->now};
    const int32_t place[7] = {(int32_t)(n->flags & moves), n->left, n->top, n->right, n->bottom, n->scroll, n->scroll_most};
    s->shape = lnv_hash_bytes(shape, sizeof(shape), s->shape);
    s->words = lnv_hash_bytes(range, sizeof(range), lnv_hash_bytes(words, sizeof(words), s->words));
    s->place = lnv_hash_bytes(place, sizeof(place), s->place);
}

/* The texts come first while the nodes are found, and then everything moves to where it belongs. */
static bool sh_make_(LnvA11yShots_ *s, float scale)
{
    static const LnvUiStringId k_words[4] = {LNV_UI_STR_MOVE_UP, LNV_UI_STR_MOVE_DOWN, LNV_UI_STR_LINK, LNV_UI_STR_TAB};
    LnvA11yShotHead_ head;
    LnvSemanticInfo window = lnv_semantic_info_init();
    LnvSemanticId screen;
    ShLook_ k;
    uint32_t stops, i;
    size_t nodes, texts;
    (void)lnv_a11y_stops_(&s->tree, &stops);
    screen = s->tree.screens[s->tree.screen_count - 1u].id;
    memset(&k, 0, sizeof(k));
    k.s = s;
    k.scale = scale;
    lnv_vec_init(&k.nodes, s->allocator, sizeof(LnvA11yShotNode_), LNV_ALIGNOF(LnvA11yShotNode_));
    lnv_strbuf_init(&k.text, s->allocator);
    lnv_strbuf_clear(&s->block);
    lnv_vec_clear(&s->walk);
    s->shape = s->words = s->place = 1u;
    memset(&head, 0, sizeof(head));
    head.format = LNV_A11Y_SHOT_FORMAT_;
    k.failed = lnv_ui_semantic_info(s->ui, lnv_ui_semantic_root(s->ui), &window) != LNV_OK ||
               lnv_strbuf_append(&s->block, lnv_str_make("\0\0\0\0", 4u)) != LNV_OK;         /* so that no text is at 0 */
    for (i = 0u; i < 4u && !k.failed; ++i) {
        const char *word = lnv_ui_get_builtin_str_(s->ui, k_words[i]);
        k.failed = !sh_text_(s, word != NULL ? word : "", &head.words[i]);
    }
    if (!k.failed) {
        if (lnv_semantic_id_equal(screen, lnv_ui_semantic_root(s->ui))) sh_walk_(&k, screen, -1, window.bounds_dip, 0u);
        else sh_one_(&k, screen, -1, window.bounds_dip, 1u);
    }
    head.count = (uint32_t)k.nodes.count;
    nodes = sizeof(head) + k.nodes.count * sizeof(LnvA11yShotNode_);
    texts = s->block.len;
    for (i = 0u; i < head.count && !k.failed; ++i) {
        LnvA11yShotNode_ *n = sh_node_(&k, (int32_t)i);
        sh_hash_(s, n);
        if (n->name != 0u) n->name += (uint32_t)nodes;
        if (n->value != 0u) n->value += (uint32_t)nodes;
        if (n->hint != 0u) n->hint += (uint32_t)nodes;
    }
    for (i = 0u; i < 4u; ++i) if (head.words[i] != 0u) head.words[i] += (uint32_t)nodes;
    if (!k.failed) k.failed = nodes > (size_t)INT32_MAX - texts || lnv_strbuf_reserve(&s->block, nodes + texts) != LNV_OK;
    if (!k.failed) {
        memmove(s->block.data + nodes, s->block.data, texts);
        memcpy(s->block.data, &head, sizeof(head));
        if (head.count != 0u) memcpy(s->block.data + sizeof(head), k.nodes.data, head.count * sizeof(LnvA11yShotNode_));
        s->block.len = nodes + texts;
        s->block.data[s->block.len] = '\0';
        s->count += 1u;
    }
    lnv_strbuf_destroy(&k.text);
    lnv_vec_destroy(&k.nodes);
    return !k.failed;
}

/* ==== When ==================================================================================== */

void lnv_a11y_shots_init_(LnvA11yShots_ *s, LnvUi *ui, const LnvAllocator *allocator)
{
    memset(s, 0, sizeof(*s));
    s->ui = ui;
    s->allocator = allocator;
    lnv_strbuf_init(&s->block, allocator);
    lnv_vec_init(&s->walk, allocator, sizeof(LnvSemanticId), LNV_ALIGNOF(LnvSemanticId));
}

void lnv_a11y_shots_on_(LnvA11yShots_ *s, bool on)
{
    if (on == s->on) return;
    if (on) {
        lnv_a11y_tree_init_(&s->tree, s->ui, s->allocator, NULL, NULL);
        if (lnv_ui_set_semantic_observer(s->ui, lnv_a11y_observe_, &s->tree) != LNV_OK) {
            lnv_a11y_tree_destroy_(&s->tree);
            return;
        }
        s->made_ns = s->told_ns = 0;
        s->shape = s->words = s->place = 0u;
        s->words_owed = s->place_owed = false;
        s->soon = true;
    } else {
        (void)lnv_ui_set_semantic_observer(s->ui, NULL, NULL);
        lnv_a11y_tree_destroy_(&s->tree);
        lnv_strbuf_destroy(&s->block);
        lnv_strbuf_init(&s->block, s->allocator);
        lnv_vec_destroy(&s->walk);
        lnv_vec_init(&s->walk, s->allocator, sizeof(LnvSemanticId), LNV_ALIGNOF(LnvSemanticId));
    }
    s->on = on;
}

void lnv_a11y_shots_destroy_(LnvA11yShots_ *s)
{
    lnv_a11y_shots_on_(s, false);
    lnv_strbuf_destroy(&s->block);
    lnv_vec_destroy(&s->walk);
}

void lnv_a11y_shots_update_(LnvA11yShots_ *s, int64_t now_ns, float scale, LnvA11yTell_ *out)
{
    const uint64_t shape = s->shape, words = s->words, place = s->place;
    LnvA11yNews_ news;
    memset(out, 0, sizeof(*out));
    if (!s->on) return;
    (void)lnv_a11y_news_(&s->tree, now_ns, &news);
    if (news.screen) out->what |= LNV_A11Y_TELL_SCREEN_;
    if (news.to != 0u) out->what |= LNV_A11Y_TELL_FOCUS_;
    if (news.name) out->what |= LNV_A11Y_TELL_NAME_;
    if (news.value) out->what |= LNV_A11Y_TELL_VALUE_;
    if (news.state) out->what |= LNV_A11Y_TELL_STATE_;
    out->to = s->tree.cursor;
    if (out->what == 0u && !s->soon && now_ns - s->made_ns < SH_PAUSE_NS_) {
        out->again_ns = SH_PAUSE_NS_ - (now_ns - s->made_ns);
        return;
    }
    if (!sh_make_(s, scale)) {                             /* no memory: the service has the last one still */
        s->shape = shape;
        s->words = words;
        s->place = place;
        lnv_strbuf_clear(&s->block);
        out->what = 0u;
        out->again_ns = SH_PAUSE_NS_;
        s->made_ns = now_ns;
        return;
    }
    s->soon = false;
    s->made_ns = now_ns;
    if (s->shape != shape || s->words != words || s->place != place) out->what |= LNV_A11Y_TELL_BLOCK_;
    if (s->words != words) s->words_owed = true;
    if (s->place != place) {
        s->place_owed = true;
        out->again_ns = SH_PAUSE_NS_;                      /* it moves: once more when it has come to rest */
    } else if (s->place_owed) {
        out->what |= LNV_A11Y_TELL_TREE_;
    }
    if (s->shape != shape || (s->words_owed && now_ns - s->told_ns >= SH_TELL_NS_)) out->what |= LNV_A11Y_TELL_TREE_;
    if ((out->what & LNV_A11Y_TELL_TREE_) != 0u) {
        s->told_ns = now_ns;
        s->words_owed = s->place_owed = false;
    } else if (s->words_owed && out->again_ns == 0) {
        out->again_ns = SH_TELL_NS_ - (now_ns - s->told_ns);
    }
}

/* ==== What the service wants ================================================================== */

static bool sh_act_(LnvA11yShots_ *s, LnvSemanticId id, uint32_t can, uint32_t action, const LnvValue *arg)
{
    return (can & action) != 0u && lnv_ui_semantic_action_ex(s->ui, id, action, arg) == LNV_OK;
}

static bool sh_mark_(LnvA11yShots_ *s, LnvSemanticId id, int32_t from, int32_t to)
{
    const char *text = lnv_node_get_string(s->ui, id.node, LNV_PROP_TEXT, NULL);
    size_t a, b;
    if (id.sub_id != 0u || from < 0 || to < 0) return false;
    if (text == NULL) text = "";
    a = sh_byte_(text, from < to ? from : to);
    b = sh_byte_(text, from < to ? to : from);
    return lnv_ui_text_select_for_app_(s->ui, id.node, a, b);
}

static bool sh_click_(LnvA11yShots_ *s, LnvSemanticId id, const LnvSemanticInfo *info)
{
    const uint32_t can = info->base.actions;
    if (info->base.role == LNV_ROLE_TEXT_FIELD || info->base.role == LNV_ROLE_TEXT_AREA) {
        const bool here = id.sub_id == 0u && (info->base.states & LNV_SEM_STATE_FOCUSED) != 0u;
        const size_t from = info->has_text_selection ? info->text_sel_start : SIZE_MAX, to = info->has_text_selection ? info->text_sel_end : SIZE_MAX;
        /* It has the keys already, but somebody may have put the keyboard away: the same selection brings it back. */
        return here ? lnv_ui_text_select_for_app_(s->ui, id.node, from, to) : sh_act_(s, id, can, LNV_SEM_ACTION_FOCUS, NULL);
    }
    return sh_act_(s, id, can, (can & LNV_SEM_ACTION_CLICK) != 0u ? LNV_SEM_ACTION_CLICK : LNV_SEM_ACTION_SELECT, NULL);
}

bool lnv_a11y_shots_do_(LnvA11yShots_ *s, const LnvA11yAsk_ *ask)
{
    LnvSemanticInfo info = lnv_semantic_info_init();
    LnvSemanticId id;
    LnvValue arg;
    uint32_t can, page, pages;
    if (!s->on) return false;
    id = lnv_a11y_id_(&s->tree.ids, ask->number);
    if (ask->what == LNV_A11Y_DO_OFF_) {
        if (s->tree.cursor == ask->number) s->tree.cursor = 0u;
        return true;
    }
    if (lnv_semantic_id_is_null(id) || lnv_ui_semantic_info(s->ui, id, &info) != LNV_OK) return false;
    can = info.base.actions;
    s->soon = true;
    memset(&arg, 0, sizeof(arg));
    switch (ask->what) {
    case LNV_A11Y_DO_CLICK_: return sh_click_(s, id, &info);
    case LNV_A11Y_DO_FOCUS_: return sh_act_(s, id, can, LNV_SEM_ACTION_FOCUS, NULL);
    case LNV_A11Y_DO_BLUR_:
        if ((info.base.states & LNV_SEM_STATE_FOCUSED) == 0u) return false;
        id.node.id = 0u;
        return lnv_node_focus(s->ui, id.node, LNV_FOCUS_PROGRAM) == LNV_OK;
    case LNV_A11Y_DO_ON_: lnv_a11y_on_(&s->tree, ask->number); return true;
    case LNV_A11Y_DO_SCROLL_:
        if (ask->from == 0 && ask->to == 0) return false;
        return lnv_a11y_scroll_(&s->tree, ask->number, ask->from, ask->to, &page, &pages);
    case LNV_A11Y_DO_MORE_: return sh_act_(s, id, can, LNV_SEM_ACTION_INCREMENT, NULL);
    case LNV_A11Y_DO_LESS_: return sh_act_(s, id, can, LNV_SEM_ACTION_DECREMENT, NULL);
    case LNV_A11Y_DO_OPEN_: return sh_act_(s, id, can, LNV_SEM_ACTION_EXPAND, NULL);
    case LNV_A11Y_DO_SHUT_: return sh_act_(s, id, can, LNV_SEM_ACTION_COLLAPSE, NULL);
    case LNV_A11Y_DO_UP_: return sh_act_(s, id, can, LNV_SEM_ACTION_MOVE_BACKWARD, NULL);
    case LNV_A11Y_DO_DOWN_: return sh_act_(s, id, can, LNV_SEM_ACTION_MOVE_FORWARD, NULL);
    case LNV_A11Y_DO_SHOW_: return sh_act_(s, id, can, LNV_SEM_ACTION_SCROLL_INTO_VIEW, NULL);
    case LNV_A11Y_DO_WRITE_:
        arg.type = LNV_VALUE_STRING;
        arg.u.str.ptr = ask->text != NULL ? ask->text : "";
        arg.u.str.len = ask->text != NULL ? ask->text_len : 0u;
        return sh_act_(s, id, can, LNV_SEM_ACTION_SET_VALUE, &arg);
    case LNV_A11Y_DO_MARK_: return sh_mark_(s, id, ask->from, ask->to);
    case LNV_A11Y_DO_SET_:
        if (!isfinite(ask->value)) return false;
        arg.type = LNV_VALUE_FLOAT;
        arg.u.f = ask->value;
        return sh_act_(s, id, can, LNV_SEM_ACTION_SET_VALUE, &arg);
    default: return false;
    }
}
