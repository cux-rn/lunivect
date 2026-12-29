/* SPDX-License-Identifier: MIT */
/* The field `machine` of a node (RFC-0058 section 7). What gets through here also gets through lnv_machine_create
 * (src/ui/ui_machine_desc.c), so an application does not see its errors. */
#include "lnvl_sema_internal.h"

#include "lunivect/core/containers.h"
#include "lunivect/core/memory.h"

#define MACH_NAME_BYTES_ 128u
#define MACH_MAX_NS_ 1000000000000000LL /* LNV_MACHINE_MAX_NS_ */
#define MACH_NONE_ LNVL_SEMA_MACH_NONE

/* False: no memory. */
#define MACH_PUSH_(NAME, TYPE, ITEMS, COUNT, CAP) \
    bool NAME(LnvlSemaDoc *doc, const TYPE *item) \
    { \
        if (doc->COUNT == doc->CAP) { \
            const uint32_t cap = doc->CAP == 0u ? 8u : doc->CAP * 2u; \
            TYPE *more = (TYPE *)lnv_realloc(doc->alloc, doc->ITEMS, (size_t)doc->CAP * sizeof(TYPE), (size_t)cap * sizeof(TYPE), \
                                             LNV_ALIGNOF(TYPE)); \
            if (more == NULL) return false; \
            doc->ITEMS = more; \
            doc->CAP = cap; \
        } \
        doc->ITEMS[doc->COUNT++] = *item; \
        return true; \
    }
MACH_PUSH_(lnvl_sema_doc_push_machine_, LnvlSemaMachine, machines, machine_count, machine_cap)
MACH_PUSH_(lnvl_sema_doc_push_mach_state_, LnvlSemaMachState, mach_states, mach_state_count, mach_state_cap)
MACH_PUSH_(lnvl_sema_doc_push_mach_set_, LnvlSemaMachSet, mach_sets, mach_set_count, mach_set_cap)
MACH_PUSH_(lnvl_sema_doc_push_mach_play_, LnvlSemaMachPlay, mach_plays, mach_play_count, mach_play_cap)
MACH_PUSH_(lnvl_sema_doc_push_mach_key_, LnvlSemaMachKey, mach_keys, mach_key_count, mach_key_cap)
MACH_PUSH_(lnvl_sema_doc_push_mach_go_, LnvlSemaMachGo, mach_gos, mach_go_count, mach_go_cap)
MACH_PUSH_(lnvl_sema_doc_push_mach_input_, LnvlSemaMachInput, mach_inputs, mach_input_count, mach_input_cap)
MACH_PUSH_(lnvl_sema_doc_push_mach_part_timing_, LnvlSemaMachPartTiming, mach_part_timings, mach_part_timing_count, mach_part_timing_cap)
#undef MACH_PUSH_

static bool mach_kept_(SemaCtx_ *S, bool pushed)
{
    if (!pushed) S->oom = true;
    return pushed;
}

/* A node below the one with the machine, or that one itself (the first). */
typedef struct MachNode_ {
    const char *id;             /* NULL: none that can be used */
    uint32_t    id_len;
    uint32_t    next;           /* the same place in the table */
    uint32_t    end;            /* behind the last node inside this one */
    int32_t     widx;           /* -1: nobody knows the widget, and that has been said */
    uint32_t    first_part;
    bool        has_machine;
    LnvlValueView machine;
} MachNode_;

typedef struct MachPart_ {
    uint32_t              node;
    const LnvlSchemaProp *prop;
    LnvlRange             at;       /* where it is written first */
    uint32_t              next;     /* of the node */
    uint32_t              set_in, played_in; /* the last state that does, + 1 */
    bool                  still;    /* `timing` says that it takes no time */
} MachPart_;

/* A value that is an input, so that the same words are the same input. */
typedef struct MachUse_ {
    LnvlStr               text;
    const LnvlSchemaProp *prop;     /* NULL: a condition */
    uint32_t              input;    /* in LnvlSemaMachine::input_start.. */
} MachUse_;

/* A timing as it is written: what is missing comes from the one around it. */
typedef struct MachDraft_ {
    LnvlSemaMachTiming t;
    bool delay, duration, easing, spring;
} MachDraft_;

typedef struct Mach_ {
    SemaCtx_         *S;
    const SemaScope_ *scope;
    LnvArena          arena;        /* names */
    LnvVec            nodes, parts, uses;
    uint32_t         *table;        /* id -> the first node with that hash */
    uint32_t          mask;
    LnvlSemaMachine   m;
    uint32_t          used;         /* of LNVL_SEMA_MAX_MACH_PARTS */
    uint32_t          keys;
    bool              full;         /* that a limit is reached has been said */
} Mach_;

typedef struct MachGoInfo_ {
    LnvlRange range;
    LnvlStr   when;                 /* the words of the condition */
} MachGoInfo_;

/* ==== Small things =========================================================================== */

static MachNode_ *mach_node_(const Mach_ *M, uint32_t at) { return LNV_VEC_AT(&M->nodes, MachNode_, at); }
static MachPart_ *mach_part_(const Mach_ *M, uint32_t at) { return LNV_VEC_AT(&M->parts, MachPart_, at); }

static bool mach_is_(LnvlStr s, const char *word)
{
    const size_t len = strlen(word);
    return s.len == len && memcmp(s.data, word, len) == 0;
}

static bool mach_same_(LnvlStr a, LnvlStr b)
{
    return a.len == b.len && a.len > 0u && memcmp(a.data, b.data, a.len) == 0;
}

static bool mach_push_(Mach_ *M, LnvVec *v, const void *item)
{
    if (lnv_vec_push(v, item) == LNV_OK) return true;
    M->S->oom = true;
    return false;
}

static void mach_error_(Mach_ *M, const char *code, LnvlRange at, const char *msg, const char *hint)
{
    sema_diag_(M->S, code, LNVL_SEMA_DIAG_ERROR, at, msg, hint);
}

static void mach_limit_(Mach_ *M, LnvlRange at, const char *what, uint32_t most)
{
    char msg[160];
    if (M->full) return;
    M->full = true;
    snprintf(msg, sizeof(msg), "a state machine has at most %u %s", (unsigned)most, what);
    mach_error_(M, "LNVL3004", at, msg, NULL);
}

static bool mach_lint_(const Mach_ *M) { return M->S->opts == NULL || !M->S->opts->disable_lint; }

static LnvlStr mach_words_(LnvlValueView v)
{
    const LnvlStr all = lnvl_cst_source(v.cst);
    const LnvlRange r = lnvl_value_range(v);
    LnvlStr s = { NULL, 0u };
    if (r.offset <= all.len && r.length <= all.len - r.offset) {
        s.data = all.data + r.offset;
        s.len = r.length;
    }
    return s;
}

/* The key of a field without its quotes; valid as long as `M`. False: no memory, or it is no text (the parser has said so). */
static bool mach_key_(Mach_ *M, LnvlFieldView f, LnvlStr *out, bool *out_bracketed, LnvlRange *out_at)
{
    const LnvlStr raw = lnvl_field_key(f, out_bracketed);
    char *text = NULL;
    size_t len = 0u;
    const char *kept;
    LnvResult r;
    *out = raw;
    *out_at = lnvl_range_make_(lnvl_field_range(f).offset, (uint32_t)raw.len + (*out_bracketed ? 2u : 0u));
    if (!*out_bracketed) return raw.data != NULL;
    r = lnvl_unescape_string(M->S->alloc, raw, &text, &len);
    if (r != LNV_OK) {
        if (r == LNV_ERR_OUT_OF_MEMORY) M->S->oom = true;
        return false;
    }
    kept = lnv_arena_strndup(&M->arena, text, len);
    lnv_free(M->S->alloc, text, len + 1u, 1u);
    if (kept == NULL) { M->S->oom = true; return false; }
    out->data = kept;
    out->len = (uint32_t)len;
    return true;
}

/* A String that is written there; valid as long as `M`. */
static bool mach_text_(Mach_ *M, LnvlValueView v, LnvlStr *out)
{
    char *text = NULL;
    size_t len = 0u;
    const char *kept;
    if (lnvl_value_kind(v) != LNVL_VAL_STRING || !sema_decode_str_view_(M->S, v, &text, &len)) return false;
    kept = lnv_arena_strndup(&M->arena, text, len);
    lnv_free(M->S->alloc, text, len + 1u, 1u);
    if (kept == NULL) { M->S->oom = true; return false; }
    out->data = kept;
    out->len = (uint32_t)len;
    return true;
}

/* A name for a state or a trigger. */
static bool mach_name_(Mach_ *M, LnvlStr s, LnvlRange at, const char *what)
{
    char msg[160];
    if (s.len > 0u && s.len <= MACH_NAME_BYTES_ && s.data[0] != '#') return true;
    snprintf(msg, sizeof(msg), "the name of a %s has 1 to %u bytes and does not begin with '#'", what, (unsigned)MACH_NAME_BYTES_);
    mach_error_(M, "LNVL3003", at, msg, NULL);
    return false;
}

/* `states = ...; states = ...`: only one of them would count. There are 12 names at most, so the first ones are enough. */
static void mach_once_(Mach_ *M, LnvlTableView t)
{
    LnvlStr seen[16];
    const uint32_t count = lnvl_table_item_count(t);
    uint32_t i, k, known = 0u;
    for (i = 0u; i < count && known < 16u; ++i) {
        LnvlFieldView f;
        bool bracketed = false;
        char msg[128];
        if (!lnvl_table_item_is_field(t, i)) continue;
        f = lnvl_table_item_as_field(t, i);
        seen[known] = lnvl_field_key(f, &bracketed);
        if (bracketed) continue; /* those have a message of their own */
        for (k = 0u; k < known && !(seen[k].len == seen[known].len && memcmp(seen[k].data, seen[known].data, seen[k].len) == 0); ++k) {}
        if (k == known) {
            known++;
            continue;
        }
        snprintf(msg, sizeof(msg), "duplicate key '%.*s'", (int)(seen[k].len < 64u ? seen[k].len : 64u), seen[k].data);
        mach_error_(M, "LNVL3006", lnvl_range_make_(lnvl_field_range(f).offset, (uint32_t)seen[k].len), msg, NULL);
    }
}

static bool mach_table_(Mach_ *M, LnvlValueView v, LnvlTableView *out, const char *msg, const char *hint)
{
    if (lnvl_value_kind(v) != LNVL_VAL_TABLE) {
        mach_error_(M, "LNVL3003", lnvl_value_range(v), msg, hint);
        return false;
    }
    *out = lnvl_value_as_table(v);
    mach_once_(M, *out);
    return true;
}

static void mach_unknown_(Mach_ *M, LnvlRange at, LnvlStr key, const char *where, const char *hint)
{
    char msg[224];
    snprintf(msg, sizeof(msg), "unknown field '%.*s' in %s", (int)(key.len < 80u ? key.len : 80u), key.data, where);
    mach_error_(M, "LNVL3002", at, msg, hint);
}

/* ==== The nodes ============================================================================== */

/* The class of the widget that `type` makes, for a component that of its template. */
static int32_t mach_class_(const SemaCtx_ *S, LnvlStr type)
{
    int32_t widx = sema_find_widget_(S->schema, type.data, type.len), comp;
    uint32_t guard;
    if (widx >= 0) return widx;
    comp = sema_find_comp_(S, type.data, type.len);
    if (comp < 0) return -1;
    for (guard = 0u; guard <= S->doc->comp_count && (uint32_t)comp < S->doc->comp_count; ++guard) {
        const uint32_t root = S->doc->comps[comp].template_root_node;
        const LnvlSemaNode *n;
        if (root >= S->doc->node_count) break;   /* it is being read */
        n = &S->doc->nodes[root];
        if (n->kind == LNVL_SNODE_COMPONENT_REF) {
            comp = (int32_t)n->sym_widget;
            continue;
        }
        if (n->kind == LNVL_SNODE_WIDGET && n->sym_widget < S->doc->sym_count) {
            const uint32_t name = S->doc->syms[n->sym_widget].name_str;
            return sema_find_widget_(S->schema, S->doc->strings[name], S->doc->string_lens[name]);
        }
        break;
    }
    return sema_find_widget_(S->schema, "Node", 4u);
}

static bool mach_collect_(Mach_ *M, LnvlNodeView node, uint32_t depth)
{
    const LnvlRedNode red = lnvl_node_as_red(node);
    const uint32_t count = lnvl_red_child_count(red), at = (uint32_t)M->nodes.count;
    MachNode_ n;
    uint32_t i;
    memset(&n, 0, sizeof(n));
    n.next = n.first_part = MACH_NONE_;
    n.widx = mach_class_(M->S, lnvl_node_type_name(node));
    if (at >= LNVL_SEMA_MAX_NODES || depth > LNVL_MAX_NESTING_DEPTH) return true;   /* the document has had its error for that */
    if (!mach_push_(M, &M->nodes, &n)) return false;
    for (i = 0u; i < count; ++i) {
        const LnvlRedNode c = lnvl_red_child(red, i);
        if (lnvl_red_is_null(c)) continue;
        if (c.green->kind == LNVL_CST_NODE) {
            if (!mach_collect_(M, lnvl_red_as_node(c), depth + 1u)) return false;
        } else if (c.green->kind == LNVL_CST_FIELD) {
            const LnvlFieldView f = lnvl_red_as_field(c);
            bool bracketed = false;
            const LnvlStr key = lnvl_field_key(f, &bracketed);
            if (bracketed) continue;
            if (mach_is_(key, "id")) {
                LnvlStr id = { NULL, 0u };
                if (mach_text_(M, lnvl_field_value(f), &id) && id.len > 0u && id.len <= UINT32_MAX) {
                    mach_node_(M, at)->id = id.data;
                    mach_node_(M, at)->id_len = (uint32_t)id.len;
                }
                if (M->S->oom) return false;
            } else if (mach_is_(key, "machine")) {
                mach_node_(M, at)->has_machine = true;
                mach_node_(M, at)->machine = lnvl_field_value(f);
            }
        }
    }
    mach_node_(M, at)->end = (uint32_t)M->nodes.count;
    return true;
}

static uint32_t mach_hash_(const char *s, size_t len)
{
    uint32_t h = 2166136261u;
    size_t i;
    for (i = 0u; i < len; ++i) h = (h ^ (uint8_t)s[i]) * 16777619u;
    return h ^ (h >> 15);
}

static bool mach_index_(Mach_ *M)
{
    uint32_t cap = 16u, i;
    while (cap < M->nodes.count * 2u) cap *= 2u;
    M->table = (uint32_t *)lnv_arena_alloc(&M->arena, (size_t)cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    if (M->table == NULL) { M->S->oom = true; return false; }
    memset(M->table, 0xFF, (size_t)cap * sizeof(uint32_t));
    M->mask = cap - 1u;
    for (i = (uint32_t)M->nodes.count; i-- > 0u;) {   /* the first of two with the same id is found first */
        MachNode_ *n = mach_node_(M, i);
        uint32_t *slot;
        if (n->id == NULL) continue;
        slot = &M->table[mach_hash_(n->id, n->id_len) & M->mask];
        n->next = *slot;
        *slot = i;
    }
    return true;
}

/* The node `id` that is inside `around`; MACH_NONE_: there is none. */
static uint32_t mach_find_(const Mach_ *M, const char *id, size_t len, uint32_t around)
{
    uint32_t i;
    for (i = M->table[mach_hash_(id, len) & M->mask]; i != MACH_NONE_; i = mach_node_(M, i)->next) {
        const MachNode_ *n = mach_node_(M, i);
        if (n->id_len == len && memcmp(n->id, id, len) == 0 && i > around && i < mach_node_(M, around)->end) return i;
    }
    return MACH_NONE_;
}

/* ==== `["id.property"]` ====================================================================== */

/* What the user changes in the control itself, as in lnv_uima_is_the_users_ (ui_machine.c): a state would take it from them. */
bool lnvl_sema_is_the_users_(const LnvlSchemaTable *sc, int32_t widx, const char *prop)
{
    static const char *const ALWAYS[] = { "checked", "selectedIndex", "scrollOffset", "open", "date", "dateTime", "color", "family",
                                          "splitViewSize", "splitViewCollapsed", "nameColumnRatio" };
    static const char *const TEXTS[] = { "TextField", "TextArea", "ComboBox" };
    size_t i;
    for (i = 0u; i < sizeof(ALWAYS) / sizeof(ALWAYS[0]); ++i) {
        if (strcmp(prop, ALWAYS[i]) == 0) return true;
    }
    if (strcmp(prop, "value") == 0 || strcmp(prop, "indeterminate") == 0) {
        for (; widx >= 0; widx = sc->widgets[widx].base_idx) {
            if (strcmp(sc->widgets[widx].name, "ProgressBar") == 0) return false;
        }
        return true;
    }
    if (strcmp(prop, "text") != 0) return false;
    for (; widx >= 0; widx = sc->widgets[widx].base_idx) {
        for (i = 0u; i < sizeof(TEXTS) / sizeof(TEXTS[0]); ++i) {
            if (strcmp(sc->widgets[widx].name, TEXTS[i]) == 0) return true;
        }
    }
    return false;
}

static void mach_no_id_(Mach_ *M, LnvlStr id, LnvlRange at)
{
    char msg[256], hint[192];
    const MachNode_ *best = NULL;
    uint32_t i, least = id.len > 5u ? 3u : 2u;
    for (i = 1u; i < M->nodes.count && id.len <= 64u; ++i) {
        const MachNode_ *n = mach_node_(M, i);
        uint32_t d;
        if (n->id == NULL || n->id_len > 64u) continue;
        d = sema_edit_distance_(id.data, id.len, n->id, n->id_len);
        if (d < least) { least = d; best = n; }
    }
    snprintf(msg, sizeof(msg), "no node below this one has the id '%.*s'", (int)(id.len < 80u ? id.len : 80u), id.data);
    if (best != NULL) snprintf(hint, sizeof(hint), "did you mean '%.*s'?", (int)best->id_len, best->id);
    else snprintf(hint, sizeof(hint), "the ids of the same component count, below the node that has the machine; 'self' is that node");
    mach_error_(M, "LNVL3012", at, msg, hint);
}

/* The property that a key means. MACH_NONE_: none, and that has been said. */
static uint32_t mach_target_(Mach_ *M, LnvlStr key, bool bracketed, LnvlRange at, bool only_known)
{
    SemaCtx_ *S = M->S;
    const char *dot = bracketed && key.len > 0u ? (const char *)memchr(key.data, '.', key.len) : NULL;
    LnvlStr id, name;
    const LnvlSchemaProp *p;
    char msg[256], hint[160];
    MachPart_ part;
    MachNode_ *n;
    uint32_t node, k;
    int32_t pidx;
    if (dot == NULL || dot == key.data || dot + 1 == key.data + key.len) {
        snprintf(msg, sizeof(msg), "'%.*s' is not [\"id.property\"]", (int)(key.len < 80u ? key.len : 80u), key.data);
        snprintf(hint, sizeof(hint), "for the node that has the machine write [\"self.%.*s\"]", (int)(key.len < 60u ? key.len : 60u), key.data);
        mach_error_(M, "LNVL3012", at, msg, hint);
        return MACH_NONE_;
    }
    id.data = key.data;
    id.len = (uint32_t)(dot - key.data);
    name.data = dot + 1;
    name.len = key.len - id.len - 1u;
    node = mach_is_(id, "self") ? 0u : mach_find_(M, id.data, id.len, 0u);
    if (node == MACH_NONE_) {
        mach_no_id_(M, id, at);
        return MACH_NONE_;
    }
    n = mach_node_(M, node);
    if (n->widx < 0) return MACH_NONE_;
    pidx = memchr(name.data, '.', name.len) != NULL ? sema_find_attached_prop_(S->schema, name.data, name.len)
                                                    : sema_find_prop_for_widget_(S->schema, n->widx, name.data, name.len);
    if (pidx < 0) {
        const char *near_name = sema_suggest_prop_(S->schema, n->widx, name.data, name.len);
        snprintf(msg, sizeof(msg), "'%s' has no property '%.*s'", S->schema->widgets[n->widx].name, (int)(name.len < 80u ? name.len : 80u), name.data);
        if (near_name != NULL) snprintf(hint, sizeof(hint), "did you mean '%s'?", near_name);
        mach_error_(M, "LNVL3002", at, msg, near_name != NULL ? hint : NULL);
        return MACH_NONE_;
    }
    p = &S->schema->props[pidx];
    if (sema_refuse_c_only_(S, p, at)) return MACH_NONE_;
    if (lnvl_sema_is_the_users_(S->schema, n->widx, p->name)) {
        snprintf(msg, sizeof(msg), "'%s' of '%s' is what the user changes, so a state cannot have it", p->name, S->schema->widgets[n->widx].name);
        mach_error_(M, "LNVL3012", at, msg, "set it on the node, with bind if the application changes it too");
        return MACH_NONE_;
    }
    for (k = n->first_part; k != MACH_NONE_; k = mach_part_(M, k)->next) {
        if (mach_part_(M, k)->prop == p) return k;
    }
    if (only_known) {
        snprintf(msg, sizeof(msg), "there is a timing for '%.*s', but no state writes or plays it", (int)(key.len < 80u ? key.len : 80u), key.data);
        mach_error_(M, "LNVL3012", at, msg, NULL);
        return MACH_NONE_;
    }
    memset(&part, 0, sizeof(part));
    part.node = node;
    part.prop = p;
    part.at = at;
    part.next = n->first_part;
    n->first_part = (uint32_t)M->parts.count;
    return mach_push_(M, &M->parts, &part) ? (uint32_t)M->parts.count - 1u : MACH_NONE_;
}

/* Names of the target and the property for the document. */
static bool mach_names_(Mach_ *M, uint32_t part, uint32_t *out_target, uint32_t *out_sym)
{
    const MachPart_ *p = mach_part_(M, part);
    const MachNode_ *n = mach_node_(M, p->node);
    *out_target = 0u;
    if (p->node != 0u && !sema_intern_(M->S, n->id, n->id_len, out_target)) return false;
    return sema_intern_sym_(M->S, LNVL_SYM_PROP, p->prop->name, strlen(p->prop->name), p->prop->value_type,
                            (p->prop->flags & LNVL_PROP_FLAG_ATTACHED) != 0u, out_sym);
}

static bool mach_room_(Mach_ *M, LnvlRange at, uint32_t more)
{
    M->used += more;
    if (M->used <= LNVL_SEMA_MAX_MACH_PARTS) return true;
    mach_limit_(M, at, "values, keyframe lists and timings of properties", LNVL_SEMA_MAX_MACH_PARTS);
    return false;
}

/* ==== Values ================================================================================= */

static uint32_t mach_new_input_(Mach_ *M, const LnvlSemaMachInput *i, LnvlRange at)
{
    if (M->m.input_count >= LNVL_SEMA_MAX_MACH_INPUTS) {
        mach_limit_(M, at, "different bindings, parameters and triggers", LNVL_SEMA_MAX_MACH_INPUTS);
        return MACH_NONE_;
    }
    if (!mach_kept_(M->S, lnvl_sema_doc_push_mach_input_(M->S->doc, i))) return MACH_NONE_;
    return M->m.input_count++;
}

static bool mach_is_bound_(const LnvlSemaDoc *doc, bool is_bind, uint32_t idx)
{
    if (is_bind) return true;
    return idx < doc->val_count && (doc->vals[idx].kind == LNVL_VALP_THEME_TOKEN || doc->vals[idx].kind == LNVL_VALP_TR ||
                                    doc->vals[idx].kind == LNVL_VALP_PARAM);
}

/* A value of `prop`, or a condition. True: `*out_input` or, if that is MACH_NONE_, `*out_val`. */
static bool mach_value_(Mach_ *M, LnvlValueView v, const LnvlSchemaProp *prop, uint32_t *out_input, uint32_t *out_val)
{
    SemaCtx_ *S = M->S;
    const LnvlRange at = lnvl_value_range(v);
    const uint8_t type = prop != NULL ? prop->value_type : LNVL_VTYPE_BOOL;
    const LnvlStr words = mach_words_(v);
    LnvlSemaMachInput input;
    MachUse_ use;
    bool is_bind = false;
    uint32_t idx = 0u, i;
    *out_input = MACH_NONE_;
    *out_val = 0u;
    if (lnvl_value_kind(v) == LNVL_VAL_INTRINSIC) {
        for (i = 0u; i < M->uses.count; ++i) {
            const MachUse_ *u = LNV_VEC_AT(&M->uses, MachUse_, i);
            const bool same = u->prop == prop || (u->prop != NULL && prop != NULL && u->prop->value_type == type && prop->enum_names == NULL &&
                                                  u->prop->enum_names == NULL);
            if (same && mach_same_(u->text, words)) {
                *out_input = u->input;
                return true;
            }
        }
    }
    if (!sema_parse_typed_value_(S, v, type, prop, M->scope, true, &is_bind, &idx)) return false;
    if (is_bind && idx < S->doc->bcod_count && S->doc->bcods[idx].mode == LNVL_BIND_MODE_TWOWAY) {
        mach_error_(M, "LNVL3003", at, "a state machine only reads: mode = \"twoway\" means nothing here", "leave `mode` out");
        return false;
    }
    if (!mach_is_bound_(S->doc, is_bind, idx)) {
        *out_val = idx;
        if (idx < S->doc->val_count && S->doc->vals[idx].kind == LNVL_VALP_NONE) {
            mach_error_(M, "LNVL3003", at, "nil is not a value for a state", "leave the line out: the property then has its own value");
            return false;
        }
        return true;
    }
    memset(&input, 0, sizeof(input));
    input.kind = (uint8_t)(prop != NULL ? LNVL_MACH_INPUT_VALUE : LNVL_MACH_INPUT_CONDITION);
    input.is_bind = is_bind ? 1u : 0u;
    input.val_or_bcod = idx;
    if (prop != NULL && !sema_intern_sym_(S, LNVL_SYM_PROP, prop->name, strlen(prop->name), prop->value_type,
                                          (prop->flags & LNVL_PROP_FLAG_ATTACHED) != 0u, &input.sym_prop)) return false;
    use.text = words;
    use.prop = prop;
    use.input = *out_input = mach_new_input_(M, &input, at);
    return use.input != MACH_NONE_ && mach_push_(M, &M->uses, &use);
}

/* ==== Timings ================================================================================ */

static bool mach_number_(LnvlValueView v, double *out)
{
    return lnvl_value_kind(v) == LNVL_VAL_NUMBER && lnvl_parse_number_f64(lnvl_value_text(v), lnvl_value_is_negative_number(v), out);
}

static bool mach_time_(Mach_ *M, LnvlValueView v, const char *what, int64_t *out)
{
    char msg[160];
    if (sema_parse_duration_val_(M->S, v, out) && *out <= MACH_MAX_NS_) return true;
    if (M->S->oom) return false;
    snprintf(msg, sizeof(msg), "%s is a time: 150 is 150 milliseconds, \"1.2s\" and \"150ms\" work as well", what);
    mach_error_(M, "LNVL3003", lnvl_value_range(v), msg, NULL);
    return false;
}

static bool mach_spring_(Mach_ *M, LnvlValueView v, LnvlSemaMachTiming *t)
{
    LnvlTableView tab;
    uint32_t i, count;
    double ratio = 1.0, stiffness = 200.0;
    static const char *const SPRING = "spring is { ratio = 0.9; stiffness = 320 }, with 0 < ratio <= 10 and 0 < stiffness <= 100000";
    if (!mach_table_(M, v, &tab, SPRING, NULL)) return false;
    count = lnvl_table_item_count(tab);
    for (i = 0u; i < count; ++i) {
        LnvlStr key = { NULL, 0u };
        bool bracketed = false, ok = false;
        LnvlFieldView f;
        if (lnvl_table_item_is_field(tab, i)) {
            f = lnvl_table_item_as_field(tab, i);
            key = lnvl_field_key(f, &bracketed);
            if (!bracketed && mach_is_(key, "ratio")) ok = mach_number_(lnvl_field_value(f), &ratio) && ratio > 0.0 && ratio <= 10.0;
            else if (!bracketed && mach_is_(key, "stiffness")) {
                ok = mach_number_(lnvl_field_value(f), &stiffness) && stiffness > 0.0 && stiffness <= 100000.0;
            }
        }
        if (!ok) {
            mach_error_(M, "LNVL3003", lnvl_value_range(v), SPRING, NULL);
            return false;
        }
    }
    t->ratio = (float)ratio;
    t->stiffness = (float)stiffness;
    if (t->ratio > 0.0f && t->stiffness > 0.0f) return true;
    mach_error_(M, "LNVL3003", lnvl_value_range(v), SPRING, NULL);
    return false;
}

/* False: the field is not one of a timing. What is wrong in it has been said, and it is as if it were not there. */
static bool mach_timing_field_(Mach_ *M, LnvlStr key, LnvlValueView v, MachDraft_ *d)
{
    if (mach_is_(key, "duration")) {
        d->duration = mach_time_(M, v, "duration", &d->t.duration_ns);
    } else if (mach_is_(key, "delay")) {
        d->delay = mach_time_(M, v, "delay", &d->t.delay_ns);
    } else if (mach_is_(key, "easing")) {
        d->easing = sema_parse_easing_val_(M->S, v, &d->t.ease_kind, &d->t.step_jump, &d->t.step_count, d->t.bezier);
        if (!d->easing && !M->S->oom) {
            mach_error_(M, "LNVL3003", lnvl_value_range(v), "unknown easing",
                        "\"standard\", \"easeOut\", \"linear\" ..., { cubicBezier = { 0.2, 0, 0, 1 } } or { steps = 4 }");
        }
    } else if (mach_is_(key, "spring")) {
        d->spring = mach_spring_(M, v, &d->t);
    } else {
        return false;
    }
    return true;
}

/* What `d` says goes before `*t`. */
static void mach_over_(Mach_ *M, const MachDraft_ *d, LnvlRange at, LnvlSemaMachTiming *t)
{
    if (d->spring && (d->duration || d->easing)) {
        mach_error_(M, "LNVL3003", at, "either spring or duration and easing: a spring has no duration", NULL);
        return;
    }
    if (d->delay) t->delay_ns = d->t.delay_ns;
    if (d->duration) t->duration_ns = d->t.duration_ns;
    if (d->easing) {
        t->ease_kind = d->t.ease_kind;
        t->step_jump = d->t.step_jump;
        t->step_count = d->t.step_count;
        memcpy(t->bezier, d->t.bezier, sizeof(t->bezier));
    }
    if (d->duration || d->easing) t->use_spring = 0u;
    if (d->spring) {
        t->use_spring = 1u;
        t->ratio = d->t.ratio;
        t->stiffness = d->t.stiffness;
    }
}

/* `["id.property"] = { ... }` in `timing` or in a transition; its base comes later. */
typedef struct MachLate_ {
    uint32_t part;
    LnvlRange at;
    MachDraft_ d;
} MachLate_;

static bool mach_part_timing_(Mach_ *M, LnvlStr key, bool bracketed, LnvlRange at, LnvlValueView v, LnvVec *late)
{
    LnvlTableView tab;
    MachLate_ l;
    uint32_t i, count;
    memset(&l, 0, sizeof(l));
    l.at = at;
    l.part = mach_target_(M, key, bracketed, at, true);
    if (!mach_table_(M, v, &tab, "the timing of a property is a table such as { delay = 150; duration = 160 }", NULL)) return !M->S->oom;
    count = lnvl_table_item_count(tab);
    for (i = 0u; i < count; ++i) {
        LnvlStr k = { NULL, 0u };
        bool br = false;
        LnvlRange kat = lnvl_value_range(v);
        if (lnvl_table_item_is_field(tab, i)) {
            const LnvlFieldView f = lnvl_table_item_as_field(tab, i);
            if (!mach_key_(M, f, &k, &br, &kat)) return !M->S->oom;
            if (!br && mach_timing_field_(M, k, lnvl_field_value(f), &l.d)) continue;
        }
        if (M->S->oom) return false;
        mach_unknown_(M, kat, k, "the timing of a property", "duration, easing, delay or spring");
    }
    if (l.part == MACH_NONE_) return !M->S->oom;
    for (i = 0u; i < late->count; ++i) {
        if (LNV_VEC_AT(late, MachLate_, i)->part == l.part) {
            mach_error_(M, "LNVL3012", at, "this property has two timings here", NULL);
            return true;
        }
    }
    if ((mach_part_(M, l.part)->prop->flags & LNVL_PROP_FLAG_ANIMATABLE) == 0u && mach_lint_(M) && (l.d.duration || l.d.easing || l.d.spring)) {
        char msg[224];
        snprintf(msg, sizeof(msg), "'%s' cannot move: it changes at once, when `delay` is over", mach_part_(M, l.part)->prop->name);
        sema_diag_(M->S, "LNVL6012", LNVL_SEMA_DIAG_WARNING, at, msg, NULL);
    }
    return mach_push_(M, late, &l);
}

/* The timings of single properties, now that `base` is known. They are the next in the document. */
static bool mach_put_timings_(Mach_ *M, const LnvVec *late, const LnvlSemaMachTiming *base, uint32_t *out_start, uint32_t *out_count)
{
    uint32_t i;
    *out_start = M->S->doc->mach_part_timing_count;
    *out_count = 0u;
    for (i = 0u; i < late->count; ++i) {
        const MachLate_ *l = LNV_VEC_AT(late, MachLate_, i);
        LnvlSemaMachPartTiming pt;
        if (!mach_room_(M, l->at, 1u)) return !M->S->oom;
        memset(&pt, 0, sizeof(pt));
        pt.timing = *base;
        mach_over_(M, &l->d, l->at, &pt.timing);
        if (!mach_names_(M, l->part, &pt.target_str, &pt.sym_prop) || !mach_kept_(M->S, lnvl_sema_doc_push_mach_part_timing_(M->S->doc, &pt))) return false;
        (*out_count)++;
    }
    return true;
}

/* ==== States ================================================================================= */

static bool mach_plays_(uint8_t type)
{
    switch (type) {
    case LNVL_VTYPE_FLOAT: case LNVL_VTYPE_LENGTH: case LNVL_VTYPE_COLOR: case LNVL_VTYPE_BRUSH: case LNVL_VTYPE_THICKNESS:
    case LNVL_VTYPE_CORNER_RADII: case LNVL_VTYPE_SIZE: case LNVL_VTYPE_POINT: return true;
    default: return false;
    }
}

/* A value between which others can be: only what is known now. */
static bool mach_key_value_(Mach_ *M, LnvlValueView v, const LnvlSchemaProp *prop, uint32_t *out_val)
{
    const LnvlSemaDoc *doc = M->S->doc;
    const LnvlSemaVal *sv;
    bool is_bind = false;
    const char *msg = NULL;
    if (!sema_parse_typed_value_(M->S, v, prop->value_type, prop, M->scope, false, &is_bind, out_val)) return false;
    sv = &doc->vals[*out_val];
    if (sv->kind == LNVL_VALP_NONE || mach_is_bound_(doc, is_bind, *out_val)) msg = "the values of keyframes are written out: no nil, theme, param or tr";
    else if (sv->kind == LNVL_VALP_LENGTH && sv->u.length.unit != LNVL_UNIT_DP) msg = "the keyframes of a length are numbers, in DIP";
    else if (sv->kind == LNVL_VALP_BRUSH && sv->u.brush.brush_type != 0u) msg = "the keyframes of a brush are colors, not gradients";
    if (msg == NULL) return true;
    mach_error_(M, "LNVL3003", lnvl_value_range(v), msg, NULL);
    return false;
}

static bool mach_field_named_(LnvlTableView t, const char *name, LnvlValueView *out)
{
    const uint32_t count = lnvl_table_item_count(t);
    uint32_t i;
    for (i = 0u; i < count; ++i) {
        bool bracketed = false;
        LnvlFieldView f;
        if (!lnvl_table_item_is_field(t, i)) continue;
        f = lnvl_table_item_as_field(t, i);
        if (mach_is_(lnvl_field_key(f, &bracketed), name) && !bracketed) {
            *out = lnvl_field_value(f);
            return true;
        }
    }
    return false;
}

/* `{ 0, -6, 6, 0 }` or `{ { at = 0; value = 1 }, { at = 0.2; value = 3 }, ... }`. */
static bool mach_keys_(Mach_ *M, LnvlValueView v, const LnvlSchemaProp *prop, LnvlSemaMachPlay *play)
{
    static const char *const KEYS = "keyframes are a list of two or more values, or of { at = 0; value = ... } going up, the first at 0 and the last at 1";
    LnvlTableView tab;
    LnvlValueView one;
    uint32_t i, count;
    double last = 0.0;
    bool timed = false;
    if (!mach_table_(M, v, &tab, KEYS, NULL)) return false;
    count = lnvl_table_item_count(tab);
    if (count < 2u) {
        mach_error_(M, "LNVL3003", lnvl_value_range(v), KEYS, NULL);
        return false;
    }
    if (count > LNVL_SEMA_MAX_MACH_KEYS || M->keys + count > LNVL_SEMA_MAX_MACH_ALL_KEYS) {
        mach_limit_(M, lnvl_value_range(v), count > LNVL_SEMA_MAX_MACH_KEYS ? "keyframes in one list" : "keyframes",
                    count > LNVL_SEMA_MAX_MACH_KEYS ? LNVL_SEMA_MAX_MACH_KEYS : LNVL_SEMA_MAX_MACH_ALL_KEYS);
        return false;
    }
    M->keys += count;
    play->key_start = M->S->doc->mach_key_count;
    for (i = 0u; i < count && !timed; ++i) { /* one with a time: all of them need one */
        if (lnvl_table_item_is_field(tab, i) || lnvl_value_kind(lnvl_table_item_as_value(tab, i)) != LNVL_VAL_TABLE) continue;
        timed = mach_field_named_(lnvl_value_as_table(lnvl_table_item_as_value(tab, i)), "at", &one);
    }
    for (i = 0u; i < count; ++i) {
        LnvlSemaMachKey k;
        LnvlValueView item;
        double at = (double)i / (double)(count - 1u);
        memset(&k, 0, sizeof(k));
        if (lnvl_table_item_is_field(tab, i)) {
            mach_error_(M, "LNVL3003", lnvl_value_range(v), KEYS, NULL);
            return false;
        }
        item = lnvl_table_item_as_value(tab, i);
        if (timed) {
            LnvlTableView pair;
            LnvlValueView when;
            if (lnvl_value_kind(item) != LNVL_VAL_TABLE || (pair = lnvl_value_as_table(item), lnvl_table_item_count(pair) != 2u) ||
                !mach_field_named_(pair, "at", &when) || !mach_field_named_(pair, "value", &one) || !mach_number_(when, &at) || !(at >= last && at <= 1.0) ||
                (i == 0u && at != 0.0) || (i + 1u == count && at != 1.0)) {
                mach_error_(M, "LNVL3003", lnvl_value_range(item), KEYS, NULL);
                return false;
            }
            item = one;
        }
        last = at;
        k.at = (float)at;
        if (!mach_key_value_(M, item, prop, &k.val_idx) || !mach_kept_(M->S, lnvl_sema_doc_push_mach_key_(M->S->doc, &k))) return false;
        play->key_count++;
    }
    return true;
}

/* One item of `play`. */
static bool mach_play_(Mach_ *M, LnvlValueView v, uint32_t state)
{
    static const char *const PLAY = "an item of `play` is { [\"id.property\"] = { 0, 1, 0 }; duration = 400 }";
    LnvlTableView tab;
    LnvlSemaMachPlay play;
    MachDraft_ d;
    LnvlValueView keys;
    LnvlRange keys_at = lnvl_value_range(v);
    uint32_t i, count, part = MACH_NONE_;
    bool found = false, endless = false, times = false, ok = true;
    memset(&play, 0, sizeof(play));
    memset(&d, 0, sizeof(d));
    memset(&keys, 0, sizeof(keys));
    if (!mach_table_(M, v, &tab, PLAY, NULL)) return !M->S->oom;
    count = lnvl_table_item_count(tab);
    for (i = 0u; i < count; ++i) {
        LnvlStr key = { NULL, 0u };
        LnvlRange at = lnvl_value_range(v);
        bool bracketed = false;
        LnvlValueView fv;
        double n = 0.0;
        if (!lnvl_table_item_is_field(tab, i)) {
            mach_error_(M, "LNVL3003", at, PLAY, NULL);
            return true;
        }
        if (!mach_key_(M, lnvl_table_item_as_field(tab, i), &key, &bracketed, &at)) return !M->S->oom;
        fv = lnvl_field_value(lnvl_table_item_as_field(tab, i));
        if (bracketed) {
            if (found) {
                mach_error_(M, "LNVL3003", at, "one item of `play` moves one property", "write another item for this one");
                return true;
            }
            found = true;
            keys = fv;
            keys_at = at;
            part = mach_target_(M, key, true, at, false);
        } else if (mach_is_(key, "times")) {
            times = true;
            if (!mach_number_(fv, &n) || n < 1.0 || n > 1000000.0 || n != (double)(uint32_t)n) {
                mach_error_(M, "LNVL3003", lnvl_value_range(fv), "times is a whole number from 1 to 1000000", "loop = true plays without end");
                ok = false;
            } else {
                play.times = (uint32_t)n;
            }
        } else if (mach_is_(key, "loop") || mach_is_(key, "essential")) {
            const bool loop = mach_is_(key, "loop");
            if (lnvl_value_kind(fv) != LNVL_VAL_BOOL) {
                mach_error_(M, "LNVL3003", lnvl_value_range(fv), loop ? "loop is true or false" : "essential is true or false", NULL);
                ok = false;
            } else if (loop) {
                endless = lnvl_value_bool(fv);
            } else {
                play.essential = lnvl_value_bool(fv) ? 1u : 0u;
            }
        } else if (mach_is_(key, "spring") || !mach_timing_field_(M, key, fv, &d)) {
            mach_unknown_(M, at, key, "`play`", "[\"id.property\"], duration, easing, delay, times, loop or essential");
            ok = false;
        }
        if (M->S->oom) return false;
    }
    if (!found) {
        mach_error_(M, "LNVL3003", lnvl_value_range(v), PLAY, NULL);
        return true;
    }
    if (!d.duration || d.t.duration_ns <= 0) {
        mach_error_(M, "LNVL3003", lnvl_value_range(v), "keyframes need a duration", "duration = 400 is 400 milliseconds for one round");
        ok = false;
    }
    if (times && endless) {
        mach_error_(M, "LNVL3003", lnvl_value_range(v), "either times or loop = true", NULL);
        ok = false;
    }
    if (part == MACH_NONE_ || !ok) return !M->S->oom;
    if (mach_part_(M, part)->played_in == state + 1u) {
        mach_error_(M, "LNVL3012", keys_at, "this state plays the property already", "put all keyframes into one list");
        return true;
    }
    mach_part_(M, part)->played_in = state + 1u;
    if ((mach_part_(M, part)->prop->flags & LNVL_PROP_FLAG_ANIMATABLE) == 0u || !mach_plays_(mach_part_(M, part)->prop->value_type)) {
        char msg[192];
        snprintf(msg, sizeof(msg), "'%s' has nothing between two values, so it cannot play keyframes", mach_part_(M, part)->prop->name);
        mach_error_(M, "LNVL3003", keys_at, msg, NULL);
        return true;
    }
    if (!mach_room_(M, keys_at, 1u) || !mach_keys_(M, keys, mach_part_(M, part)->prop, &play)) return !M->S->oom;
    if (!times) play.times = endless ? 0u : 1u;
    play.duration_ns = d.t.duration_ns;
    play.delay_ns = d.t.delay_ns;
    play.ease_kind = d.easing ? d.t.ease_kind : LNVL_EASE_STANDARD;
    play.step_jump = d.t.step_jump;
    play.step_count = d.t.step_count;
    memcpy(play.bezier, d.t.bezier, sizeof(play.bezier));
    return mach_names_(M, part, &play.target_str, &play.sym_prop) && mach_kept_(M->S, lnvl_sema_doc_push_mach_play_(M->S->doc, &play));
}

/* What is in the table of a state. */
static bool mach_state_(Mach_ *M, LnvlTableView tab, uint32_t state)
{
    static const char *const FIELDS = "[\"id.property\"], play, onEnter or onLeave";
    LnvlSemaDoc *doc = M->S->doc;
    LnvlSemaMachState *st = &doc->mach_states[M->m.state_start + state];
    const uint32_t count = lnvl_table_item_count(tab);
    LnvlValueView play;
    uint32_t i, k;
    st->set_start = doc->mach_set_count;
    st->play_start = doc->mach_play_count;
    for (i = 0u; i < count; ++i) {
        LnvlStr key = { NULL, 0u };
        LnvlRange at;
        bool bracketed = false;
        LnvlFieldView f;
        LnvlValueView v;
        if (!lnvl_table_item_is_field(tab, i)) {
            mach_error_(M, "LNVL3003", lnvl_value_range(lnvl_table_item_as_value(tab, i)), "a state is a table of fields", FIELDS);
            continue;
        }
        f = lnvl_table_item_as_field(tab, i);
        if (!mach_key_(M, f, &key, &bracketed, &at)) {
            if (M->S->oom) return false;
            continue;
        }
        v = lnvl_field_value(f);
        if (!bracketed && (mach_is_(key, "onEnter") || mach_is_(key, "onLeave"))) {
            const bool enter = mach_is_(key, "onEnter");
            uint32_t name = 0u;
            uint8_t is_cmd = 0u;
            if (sema_parse_handler_(M->S, v, &name, &is_cmd)) {
                if (enter) { st->enter_str = name; st->enter_is_cmd = is_cmd; }
                else { st->leave_str = name; st->leave_is_cmd = is_cmd; }
            }
        } else if (!bracketed && mach_is_(key, "play")) {
            continue;   /* below: they stand behind each other in the document */
        } else if (!bracketed && mach_node_(M, 0u)->widx >= 0 &&
                   sema_find_prop_for_widget_(M->S->schema, mach_node_(M, 0u)->widx, key.data, key.len) < 0) {
            mach_unknown_(M, at, key, "a state", FIELDS);
        } else {
            const uint32_t part = mach_target_(M, key, bracketed, at, false);
            LnvlSemaMachSet set;
            memset(&set, 0, sizeof(set));
            if (part == MACH_NONE_) {
                if (M->S->oom) return false;
                continue;
            }
            if (mach_part_(M, part)->set_in == state + 1u) {
                mach_error_(M, "LNVL3012", at, "this state writes the property twice", NULL);
                continue;
            }
            mach_part_(M, part)->set_in = state + 1u;
            if (!mach_room_(M, at, 1u)) return !M->S->oom;
            if (!mach_value_(M, v, mach_part_(M, part)->prop, &set.input, &set.val_idx)) {
                if (M->S->oom) return false;
                continue;
            }
            if (!mach_names_(M, part, &set.target_str, &set.sym_prop) || !mach_kept_(M->S, lnvl_sema_doc_push_mach_set_(M->S->doc, &set))) return false;
            st->set_count++;
        }
        if (M->S->oom) return false;
    }
    if (mach_field_named_(tab, "play", &play)) {
        LnvlTableView list;
        if (!mach_table_(M, play, &list, "play is a list: { { [\"id.property\"] = { 0, 1, 0 }; duration = 400 } }", NULL)) return !M->S->oom;
        k = lnvl_table_item_count(list);
        for (i = 0u; i < k; ++i) {
            if (lnvl_table_item_is_field(list, i)) {
                mach_error_(M, "LNVL3003", lnvl_value_range(play), "play is a list, so its items stand in braces of their own",
                            "play = { { [\"id.property\"] = { 0, 1, 0 }; duration = 400 } }");
                break;
            }
            if (!mach_play_(M, lnvl_table_item_as_value(list, i), state)) return false;
        }
    }
    st->play_count = doc->mach_play_count - st->play_start;
    return true;
}

static uint32_t mach_state_index_(const Mach_ *M, LnvlStr name)
{
    const LnvlSemaDoc *doc = M->S->doc;
    uint32_t i;
    for (i = 0u; i < M->m.state_count; ++i) {
        const uint32_t s = doc->mach_states[M->m.state_start + i].name_str;
        if (doc->string_lens[s] == name.len && memcmp(doc->strings[s], name.data, name.len) == 0) return i;
    }
    return MACH_NONE_;
}

/* The state that `v` names. MACH_NONE_: none, and that has been said. */
static uint32_t mach_state_of_(Mach_ *M, LnvlValueView v)
{
    const LnvlSemaDoc *doc = M->S->doc;
    LnvlStr name = { NULL, 0u };
    char msg[256], hint[192];
    uint32_t i, best = MACH_NONE_, least;
    if (!mach_text_(M, v, &name)) {
        if (!M->S->oom) mach_error_(M, "LNVL3003", lnvl_value_range(v), "a state is named by a String", NULL);
        return MACH_NONE_;
    }
    i = mach_state_index_(M, name);
    if (i != MACH_NONE_) return i;
    least = name.len > 5u ? 4u : 3u;
    for (i = 0u; i < M->m.state_count && name.len <= MACH_NAME_BYTES_; ++i) {
        const uint32_t s = doc->mach_states[M->m.state_start + i].name_str;
        const uint32_t d = sema_edit_distance_(name.data, name.len, doc->strings[s], doc->string_lens[s]);
        if (d < least) { least = d; best = s; }
    }
    snprintf(msg, sizeof(msg), "there is no state '%.*s'", (int)(name.len < 80u ? name.len : 80u), name.data);
    if (best != MACH_NONE_) snprintf(hint, sizeof(hint), "did you mean '%s'?", doc->strings[best]);
    if (best != MACH_NONE_) {
        char fix[MACH_NAME_BYTES_ + 4u];
        snprintf(fix, sizeof(fix), "\"%s\"", doc->strings[best]);
        sema_diag_fix_(M->S, "LNVL3011", LNVL_SEMA_DIAG_ERROR, lnvl_value_range(v), msg, hint, lnvl_value_range(v), fix);
    } else {
        mach_error_(M, "LNVL3011", lnvl_value_range(v), msg, NULL);
    }
    return MACH_NONE_;
}

static bool mach_states_(Mach_ *M, LnvlValueView v)
{
    SemaCtx_ *S = M->S;
    static const char *const STATES = "states is a table: { paused = { ... }; playing = { ... } }";
    LnvlTableView tab;
    uint32_t i, count, n = 0u;
    LnvVec bodies;
    bool ok = true;
    if (lnvl_value_kind(v) != LNVL_VAL_TABLE) {
        mach_error_(M, "LNVL3003", lnvl_value_range(v), STATES, NULL);
        return !S->oom;
    }
    tab = lnvl_value_as_table(v);
    count = lnvl_table_item_count(tab);
    if (count == 0u) {
        mach_error_(M, "LNVL3003", lnvl_value_range(v), "a state machine has at least one state", STATES);
        return true;
    }
    lnv_vec_init(&bodies, S->alloc, sizeof(LnvlValueView), LNV_ALIGNOF(LnvlValueView));
    M->m.state_start = S->doc->mach_state_count;
    for (i = 0u; i < count && ok; ++i) {
        LnvlStr key = { NULL, 0u };
        LnvlRange at;
        bool bracketed = false;
        LnvlSemaMachState st;
        LnvlValueView body;
        if (!lnvl_table_item_is_field(tab, i)) {
            mach_error_(M, "LNVL3003", lnvl_value_range(lnvl_table_item_as_value(tab, i)), STATES, NULL);
            continue;
        }
        if (!mach_key_(M, lnvl_table_item_as_field(tab, i), &key, &bracketed, &at)) { ok = !S->oom; continue; }
        if (!mach_name_(M, key, at, "state")) continue;
        if (mach_state_index_(M, key) != MACH_NONE_) {
            char msg[224];
            snprintf(msg, sizeof(msg), "there are two states '%.*s'", (int)key.len, key.data);
            mach_error_(M, "LNVL3011", at, msg, NULL);
            continue;
        }
        if (M->m.state_count >= LNVL_SEMA_MAX_MACH_STATES) {
            mach_limit_(M, at, "states", LNVL_SEMA_MAX_MACH_STATES);
            break;
        }
        memset(&st, 0, sizeof(st));
        body = lnvl_field_value(lnvl_table_item_as_field(tab, i));
        ok = sema_intern_(S, key.data, key.len, &st.name_str) && mach_kept_(S, lnvl_sema_doc_push_mach_state_(S->doc, &st)) && mach_push_(M, &bodies, &body);
        if (ok) M->m.state_count++;
    }
    for (n = 0u; ok && n < bodies.count; ++n) {
        LnvlTableView body;
        if (mach_table_(M, *LNV_VEC_AT(&bodies, LnvlValueView, n), &body, "a state is a table; {} is one that changes nothing", NULL)) {
            ok = mach_state_(M, body, n);
        }
        ok = ok && !S->oom;
    }
    lnv_vec_destroy(&bodies);
    return ok;
}

/* ==== Transitions ============================================================================ */

static uint32_t mach_trigger_(Mach_ *M, LnvlStr name, LnvlRange at)
{
    LnvlSemaDoc *doc = M->S->doc;
    LnvlSemaMachInput t;
    uint32_t i;
    for (i = 0u; i < M->m.input_count; ++i) {
        const LnvlSemaMachInput *in = &doc->mach_inputs[M->m.input_start + i];
        if (in->kind == LNVL_MACH_INPUT_TRIGGER && doc->string_lens[in->val_or_bcod] == name.len &&
            memcmp(doc->strings[in->val_or_bcod], name.data, name.len) == 0) return i;
    }
    memset(&t, 0, sizeof(t));
    t.kind = LNVL_MACH_INPUT_TRIGGER;
    if (!sema_intern_(M->S, name.data, name.len, &t.val_or_bcod)) return MACH_NONE_;
    return mach_new_input_(M, &t, at);
}

/* `from`: one name or a list of them, as bits. */
static bool mach_from_(Mach_ *M, LnvlValueView v, uint64_t *out)
{
    LnvlTableView list;
    uint32_t i, count, s;
    if (lnvl_value_kind(v) != LNVL_VAL_TABLE) {
        s = mach_state_of_(M, v);
        if (s == MACH_NONE_) return false;
        *out = 1ull << s;
        return true;
    }
    list = lnvl_value_as_table(v);
    count = lnvl_table_item_count(list);
    for (i = 0u; i < count; ++i) {
        if (lnvl_table_item_is_field(list, i)) {
            mach_error_(M, "LNVL3003", lnvl_value_range(v), "from is a name or a list of names", "from = { \"rest\", \"pulling\" }");
            return false;
        }
        s = mach_state_of_(M, lnvl_table_item_as_value(list, i));
        if (s == MACH_NONE_) return false;
        *out |= 1ull << s;
    }
    if (*out == 0u) mach_error_(M, "LNVL3003", lnvl_value_range(v), "from names no state", "leave it out for all states");
    return *out != 0u;
}

static bool mach_states_asked_(Mach_ *M, LnvlValueView v, uint32_t *out)
{
    LnvlStr s = { NULL, 0u };
    const char *w = NULL, *c = NULL;
    size_t wl = 0u, cl = 0u;
    if (mach_text_(M, v, &s) && sema_parse_selector_(s.data, s.len, &w, &wl, &c, &cl, out) && wl == 0u && cl == 0u && *out != 0u) return true;
    if (!M->S->oom) {
        mach_error_(M, "LNVL3003", lnvl_value_range(v), "is names what the node itself is, such as \":hover\" or \":pressed:hover\"",
                    "hover, pressed, focused, focusVisible, disabled, checked, selected, invalid, dropTarget, dragged");
    }
    return false;
}

static bool mach_go_(Mach_ *M, LnvlValueView v, const LnvlSemaMachTiming *base, LnvVec *info)
{
    static const char *const FIELDS = "to, from, when, on, is, after, duration, easing, delay, spring or [\"id.property\"]";
    SemaCtx_ *S = M->S;
    LnvlTableView tab;
    LnvlSemaMachGo go;
    MachGoInfo_ mine;
    MachDraft_ d;
    LnvVec late;
    uint64_t from = 0u;
    uint32_t i, count, val = 0u;
    bool ok = true, any = true, good = true;
    if (!mach_table_(M, v, &tab, "a transition is a table such as { from = \"a\"; to = \"b\"; on = \"go\" }", NULL)) return !S->oom;
    memset(&go, 0, sizeof(go));
    memset(&d, 0, sizeof(d));
    memset(&mine, 0, sizeof(mine));
    mine.range = lnvl_value_range(v);
    go.to = go.on_input = go.when_input = MACH_NONE_;
    lnv_vec_init(&late, S->alloc, sizeof(MachLate_), LNV_ALIGNOF(MachLate_));
    count = lnvl_table_item_count(tab);
    for (i = 0u; i < count && ok; ++i) {
        LnvlStr key = { NULL, 0u };
        LnvlRange at = lnvl_value_range(v);
        bool bracketed = false;
        LnvlValueView fv;
        if (!lnvl_table_item_is_field(tab, i)) {
            mach_error_(M, "LNVL3003", at, "a transition is a table of fields", FIELDS);
            good = false;
            continue;
        }
        if (!mach_key_(M, lnvl_table_item_as_field(tab, i), &key, &bracketed, &at)) { ok = !S->oom; good = false; continue; }
        fv = lnvl_field_value(lnvl_table_item_as_field(tab, i));
        if (bracketed) {
            ok = mach_part_timing_(M, key, true, at, fv, &late);
        } else if (mach_is_(key, "to")) {
            go.to = mach_state_of_(M, fv);
            good = good && go.to != MACH_NONE_;
        } else if (mach_is_(key, "from")) {
            any = false;
            good = mach_from_(M, fv, &from) && good;
        } else if (mach_is_(key, "when")) {
            mine.when = mach_words_(fv);
            if (!mach_value_(M, fv, NULL, &go.when_input, &val)) {
                good = false;
            } else if (go.when_input == MACH_NONE_ && !(S->doc->vals[val].kind == LNVL_VALP_BOOL && S->doc->vals[val].u.b)) {
                go.after_ns = LNVL_SEMA_MACH_NEVER;
            }
        } else if (mach_is_(key, "on")) {
            LnvlStr name = { NULL, 0u };
            if (!mach_text_(M, fv, &name) || !mach_name_(M, name, lnvl_value_range(fv), "trigger")) {
                if (!S->oom && name.data == NULL) mach_error_(M, "LNVL3003", lnvl_value_range(fv), "on is the name of a trigger", "on = \"refreshed\", and lnv_node_machine_fire in the program");
                good = false;
            } else {
                go.on_input = mach_trigger_(M, name, lnvl_value_range(fv));
                good = good && go.on_input != MACH_NONE_;
            }
        } else if (mach_is_(key, "is")) {
            good = mach_states_asked_(M, fv, &go.states) && good;
        } else if (mach_is_(key, "after")) {
            LnvlStr word = { NULL, 0u };
            int64_t ns = 0;
            if (mach_text_(M, fv, &word) && mach_is_(word, "played")) ns = LNVL_SEMA_MACH_PLAYED;
            else if (S->oom || !mach_time_(M, fv, "after, unless it is \"played\",", &ns)) good = false;
            if (go.after_ns != LNVL_SEMA_MACH_NEVER) go.after_ns = ns;
        } else if (!mach_timing_field_(M, key, fv, &d)) {
            mach_unknown_(M, at, key, "a transition", FIELDS);
            good = false;
        }
        ok = ok && !S->oom;
    }
    if (ok && go.to == MACH_NONE_ && good) {
        mach_error_(M, "LNVL3003", mine.range, "a transition says where it goes", "to = \"...\"");
        good = false;
    }
    if (ok && good && !any && (from >> go.to & 1u) != 0u) {
        mach_error_(M, "LNVL3011", mine.range, "a transition goes from a state to another one, not to itself", NULL);
        good = false;
    }
    if (ok && good) {
        go.timing = *base;
        go.has_timing = d.delay || d.duration || d.easing || d.spring;
        mach_over_(M, &d, mine.range, &go.timing);
        ok = mach_put_timings_(M, &late, &go.timing, &go.part_start, &go.part_count);
        for (i = 0u; ok && i < (any ? 1u : 64u); ++i) {
            if (!any && (from >> i & 1u) == 0u) continue;
            if (M->m.go_count >= LNVL_SEMA_MAX_MACH_GOS) {
                mach_limit_(M, mine.range, "transitions (one for each name in `from`)", LNVL_SEMA_MAX_MACH_GOS);
                break;
            }
            go.from = any ? MACH_NONE_ : i;
            if (i > 0u && (from & ((1ull << i) - 1u)) != 0u && !mach_room_(M, mine.range, go.part_count)) break;
            ok = mach_kept_(S, lnvl_sema_doc_push_mach_go_(S->doc, &go)) && mach_push_(M, info, &mine);
            if (ok) M->m.go_count++;
        }
    }
    lnv_vec_destroy(&late);
    return ok && !S->oom;
}

/* ==== What does not add up =================================================================== */

static bool mach_always_(const LnvlSemaMachGo *g) { return g->states == 0u && g->when_input == MACH_NONE_ && g->after_ns == 0; }

/* As lnv_mchd_order_ (ui_machine_desc.c). */
static void mach_order_(Mach_ *M, const LnvVec *info)
{
    const LnvlSemaDoc *doc = M->S->doc;
    const LnvlSemaMachGo *gos;
    char msg[256];
    uint32_t i, k = 0u, at, steps;
    if (M->m.go_count == 0u) return;                                 /* the array may not be there */
    gos = &doc->mach_gos[M->m.go_start];
    for (i = 0u; i < M->m.go_count; ++i) {
        if (gos[i].after_ns == LNVL_SEMA_MACH_NEVER) continue;
        for (k = 0u; k < i; ++k) {
            if (mach_always_(&gos[k]) && gos[k].on_input == gos[i].on_input && (gos[k].from == MACH_NONE_ || gos[k].from == gos[i].from)) {
                snprintf(msg, sizeof(msg), "nobody gets to this transition: the one to '%s' before it is always possible",
                         doc->strings[doc->mach_states[M->m.state_start + gos[k].to].name_str]);
                mach_error_(M, "LNVL3013", LNV_VEC_AT(info, MachGoInfo_, i)->range, msg, "put it before that one, or give that one a condition");
                break;
            }
        }
    }
    for (i = 0u; i < M->m.state_count; ++i) {
        at = i;
        for (steps = 0u; steps <= M->m.state_count; ++steps) {
            for (k = 0u; k < M->m.go_count; ++k) {
                if (gos[k].on_input == MACH_NONE_ && mach_always_(&gos[k]) && (gos[k].from == MACH_NONE_ || gos[k].from == at)) break;
            }
            if (k == M->m.go_count || gos[k].to == at) break;
            at = gos[k].to;
        }
        if (steps > M->m.state_count) {
            snprintf(msg, sizeof(msg), "transitions without a condition go in a circle, through '%s'",
                     doc->strings[doc->mach_states[M->m.state_start + at].name_str]);
            mach_error_(M, "LNVL3013", LNV_VEC_AT(info, MachGoInfo_, k)->range, msg, NULL);
            return;
        }
    }
}

static void mach_hints_(Mach_ *M, const LnvVec *info, LnvlRange whole)
{
    const LnvlSemaDoc *doc = M->S->doc;
    const LnvlSemaMachGo *gos;
    uint64_t here = 1ull << M->m.initial, before = 0u, leaves = 0u;
    char msg[256];
    uint32_t i, k;
    if (M->m.go_count == 0u) return;                                 /* without one a state is only gone to from code */
    gos = &doc->mach_gos[M->m.go_start];
    while (here != before) {
        before = here;
        for (i = 0u; i < M->m.go_count; ++i) {
            if (gos[i].after_ns != LNVL_SEMA_MACH_NEVER && (gos[i].from == MACH_NONE_ || (here >> gos[i].from & 1u) != 0u)) here |= 1ull << gos[i].to;
        }
    }
    for (i = 0u; i < M->m.go_count; ++i) {
        if (gos[i].after_ns == LNVL_SEMA_MACH_NEVER) continue;
        leaves |= gos[i].from != MACH_NONE_ ? 1ull << gos[i].from : ~(1ull << gos[i].to);
    }
    for (i = 0u; i < M->m.state_count; ++i) {
        const char *name = doc->strings[doc->mach_states[M->m.state_start + i].name_str];
        if ((here >> i & 1u) == 0u) {
            snprintf(msg, sizeof(msg), "no transition leads to the state '%s'", name);
            sema_diag_(M->S, "LNVL6008", LNVL_SEMA_DIAG_WARNING, whole, msg, "only lnv_node_machine_go gets there");
        } else if ((leaves >> i & 1u) == 0u && M->m.state_count > 1u) {
            snprintf(msg, sizeof(msg), "no transition leads away from the state '%s'", name);
            sema_diag_(M->S, "LNVL6009", LNVL_SEMA_DIAG_HINT, whole, msg, NULL);
        }
    }
    for (i = 0u; i < M->m.go_count; ++i) {
        const LnvlSemaMachGo *a = &gos[i];
        if (a->from == MACH_NONE_ || a->when_input == MACH_NONE_ || a->on_input != MACH_NONE_ || a->states != 0u || a->after_ns != 0) continue;
        for (k = 0u; k < i; ++k) {
            const LnvlSemaMachGo *b = &gos[k];
            if (b->from != a->to || b->to != a->from || b->when_input != a->when_input || b->on_input != MACH_NONE_ || b->states != 0u || b->after_ns != 0) continue;
            snprintf(msg, sizeof(msg), "'%s' and '%s' go to each other under the same condition: while it is true, the machine goes back and forth",
                     doc->strings[doc->mach_states[M->m.state_start + a->from].name_str], doc->strings[doc->mach_states[M->m.state_start + a->to].name_str]);
            sema_diag_(M->S, "LNVL6010", LNVL_SEMA_DIAG_WARNING, LNV_VEC_AT(info, MachGoInfo_, i)->range, msg, "one of the two wants `not`");
            break;
        }
    }
    for (i = 0u; i < M->parts.count; ++i) {
        const MachPart_ *p = mach_part_(M, i);
        if ((p->prop->flags & LNVL_PROP_FLAG_ANIMATABLE) == 0u || (p->prop->flags & LNVL_PROP_FLAG_MEASURE) == 0u || p->still) continue;
        if (p->played_in == 0u && M->m.timing.use_spring == 0u && M->m.timing.duration_ns == 0) continue;
        snprintf(msg, sizeof(msg), "'%s' moves, and with it the layout is done again in every frame", p->prop->name);
        sema_diag_(M->S, "LNVL6011", LNVL_SEMA_DIAG_WARNING, p->at, msg,
                   "scale, translateX and translateY cost nothing; moveMotion on the neighbors lets them glide; or give it duration = 0");
    }
}

/* Another machine below, in the same component, that writes the same property. Only what this one has is said: the inner one has
 * its own turn for the rest. */
static bool mach_rivals_(Mach_ *M)
{
    uint32_t i, k, s, j;
    for (i = 1u; i < M->nodes.count; ++i) {
        LnvlValueView states;
        LnvlTableView tab;
        if (!mach_node_(M, i)->has_machine || lnvl_value_kind(mach_node_(M, i)->machine) != LNVL_VAL_TABLE) continue;
        if (!mach_field_named_(lnvl_value_as_table(mach_node_(M, i)->machine), "states", &states) || lnvl_value_kind(states) != LNVL_VAL_TABLE) continue;
        tab = lnvl_value_as_table(states);
        for (s = 0u; s < lnvl_table_item_count(tab); ++s) {
            LnvlTableView body;
            LnvlValueView v;
            if (!lnvl_table_item_is_field(tab, s)) continue;
            v = lnvl_field_value(lnvl_table_item_as_field(tab, s));
            if (lnvl_value_kind(v) != LNVL_VAL_TABLE) continue;
            body = lnvl_value_as_table(v);
            for (k = 0u; k < lnvl_table_item_count(body); ++k) {
                LnvlStr key = { NULL, 0u };
                LnvlRange at;
                bool bracketed = false;
                const char *dot;
                uint32_t node;
                if (!lnvl_table_item_is_field(body, k)) continue;
                (void)lnvl_field_key(lnvl_table_item_as_field(body, k), &bracketed);
                if (!bracketed) continue;
                if (!mach_key_(M, lnvl_table_item_as_field(body, k), &key, &bracketed, &at)) {
                    if (M->S->oom) return false;
                    continue;
                }
                dot = key.len > 0u ? (const char *)memchr(key.data, '.', key.len) : NULL;
                if (dot == NULL) continue;
                node = dot - key.data == 4 && memcmp(key.data, "self", 4) == 0 ? i : mach_find_(M, key.data, (size_t)(dot - key.data), i);
                if (node == MACH_NONE_) continue;
                for (j = mach_node_(M, node)->first_part; j != MACH_NONE_; j = mach_part_(M, j)->next) {
                    MachPart_ *p = mach_part_(M, j);
                    const size_t len = strlen(p->prop->name);
                    char msg[256];
                    if (key.len - (size_t)(dot + 1 - key.data) != len || memcmp(dot + 1, p->prop->name, len) != 0 || p->node == MACH_NONE_) continue;
                    snprintf(msg, sizeof(msg), "'%s' of this node belongs to another state machine, one that is inside of this one", p->prop->name);
                    mach_error_(M, "LNVL3014", p->at, msg, "one property has one machine");
                    p->node = MACH_NONE_;   /* once is enough */
                }
            }
        }
    }
    return true;
}

/* ==== The field ============================================================================== */

static bool mach_read_(Mach_ *M, LnvlNodeView node, uint32_t node_idx, LnvlValueView v)
{
    static const char *const FIELDS = "initial, states, transitions or timing";
    SemaCtx_ *S = M->S;
    const uint32_t errors = S->diags->error_count;
    LnvlTableView tab, list;
    LnvlValueView states, gos, initial, timing;
    LnvVec info, late;
    MachDraft_ d;
    LnvlRange timing_at = lnvl_value_range(v);
    bool has_gos, ok;
    uint32_t i, count;
    if (!mach_table_(M, v, &tab, "machine is a table: { states = { ... }; transitions = { ... } }", NULL)) return !S->oom;
    count = lnvl_table_item_count(tab);
    for (i = 0u; i < count; ++i) {
        LnvlStr key = { NULL, 0u };
        LnvlRange at = lnvl_value_range(v);
        bool bracketed = false;
        if (lnvl_table_item_is_field(tab, i)) {
            if (!mach_key_(M, lnvl_table_item_as_field(tab, i), &key, &bracketed, &at)) {
                if (S->oom) return false;
                continue;
            }
            if (!bracketed && (mach_is_(key, "initial") || mach_is_(key, "states") || mach_is_(key, "transitions") || mach_is_(key, "timing"))) continue;
        }
        mach_unknown_(M, at, key, "a state machine", FIELDS);
    }
    if (!mach_field_named_(tab, "states", &states)) {
        mach_error_(M, "LNVL3003", lnvl_value_range(v), "a state machine has states", "states = { closed = {}; open = { [\"panel.opacity\"] = 1 } }");
        return true;
    }
    M->m.node_idx = node_idx;
    M->m.input_start = S->doc->mach_input_count;
    if (!mach_collect_(M, node, 0u) || !mach_index_(M) || !mach_states_(M, states)) return false;
    if (M->m.state_count == 0u) return true;
    if (mach_field_named_(tab, "initial", &initial)) {
        const uint32_t first = mach_state_of_(M, initial);
        if (S->oom) return false;
        if (first != MACH_NONE_) M->m.initial = first;
    }
    M->m.timing.duration_ns = 200000000LL;
    M->m.timing.ease_kind = LNVL_EASE_STANDARD;
    M->m.timing.ratio = 1.0f;
    M->m.timing.stiffness = 200.0f;
    lnv_vec_init(&info, S->alloc, sizeof(MachGoInfo_), LNV_ALIGNOF(MachGoInfo_));
    lnv_vec_init(&late, S->alloc, sizeof(MachLate_), LNV_ALIGNOF(MachLate_));
    memset(&d, 0, sizeof(d));
    ok = true;
    if (mach_field_named_(tab, "timing", &timing)) {
        timing_at = lnvl_value_range(timing);
        if (mach_table_(M, timing, &list, "timing is a table such as { duration = 160; easing = \"easeOut\" }", NULL)) {
            count = lnvl_table_item_count(list);
            for (i = 0u; i < count && ok; ++i) {
                LnvlStr key = { NULL, 0u };
                LnvlRange at = timing_at;
                bool bracketed = false;
                if (lnvl_table_item_is_field(list, i)) {
                    const LnvlFieldView f = lnvl_table_item_as_field(list, i);
                    if (!mach_key_(M, f, &key, &bracketed, &at)) { ok = !S->oom; continue; }
                    if (bracketed) { ok = mach_part_timing_(M, key, true, at, lnvl_field_value(f), &late); continue; }
                    if (mach_timing_field_(M, key, lnvl_field_value(f), &d)) { ok = !S->oom; continue; }
                }
                mach_unknown_(M, at, key, "`timing`", "duration, easing, delay, spring or [\"id.property\"]");
            }
        }
    }
    if (ok) {
        mach_over_(M, &d, timing_at, &M->m.timing);
        ok = mach_put_timings_(M, &late, &M->m.timing, &M->m.part_start, &M->m.part_count);
    }
    for (i = 0u; ok && i < late.count; ++i) {
        const MachLate_ *l = LNV_VEC_AT(&late, MachLate_, i);
        if (l->d.duration && l->d.t.duration_ns == 0) mach_part_(M, l->part)->still = true;
    }
    M->m.go_start = S->doc->mach_go_count;
    has_gos = mach_field_named_(tab, "transitions", &gos);
    if (ok && has_gos && mach_table_(M, gos, &list, "transitions is a list: { { from = \"a\"; to = \"b\"; on = \"go\" } }", NULL)) {
        count = lnvl_table_item_count(list);
        for (i = 0u; i < count && ok; ++i) {
            if (lnvl_table_item_is_field(list, i)) {
                mach_error_(M, "LNVL3003", lnvl_value_range(gos), "transitions is a list, so each of them stands in braces of its own",
                            "transitions = { { from = \"a\"; to = \"b\"; on = \"go\" } }");
                break;
            }
            ok = mach_go_(M, lnvl_table_item_as_value(list, i), &M->m.timing, &info);
        }
    }
    if (ok && !S->oom) {
        mach_order_(M, &info);
        ok = mach_rivals_(M);
        if (ok && mach_lint_(M) && S->diags->error_count == errors) mach_hints_(M, &info, lnvl_value_range(states));
    }
    lnv_vec_destroy(&info);
    lnv_vec_destroy(&late);
    if (!ok || S->oom) return false;
    if (S->diags->error_count != errors) return true;
    return mach_kept_(S, lnvl_sema_doc_push_machine_(S->doc, &M->m));
}

bool sema_parse_machine_(SemaCtx_ *S, LnvlNodeView node, uint32_t node_idx, LnvlValueView v, const SemaScope_ *scope, uint32_t *out_machine)
{
    Mach_ M;
    const uint32_t before = S->doc->machine_count;
    bool ok;
    *out_machine = MACH_NONE_;
    memset(&M, 0, sizeof(M));
    M.S = S;
    M.scope = scope;
    lnv_arena_init(&M.arena, S->alloc, 2048u, 0u);
    lnv_vec_init(&M.nodes, S->alloc, sizeof(MachNode_), LNV_ALIGNOF(MachNode_));
    lnv_vec_init(&M.parts, S->alloc, sizeof(MachPart_), LNV_ALIGNOF(MachPart_));
    lnv_vec_init(&M.uses, S->alloc, sizeof(MachUse_), LNV_ALIGNOF(MachUse_));
    ok = mach_read_(&M, node, node_idx, v);
    lnv_vec_destroy(&M.nodes);
    lnv_vec_destroy(&M.parts);
    lnv_vec_destroy(&M.uses);
    lnv_arena_destroy(&M.arena);
    if (ok && S->doc->machine_count > before) *out_machine = before;
    return ok && !S->oom;
}
