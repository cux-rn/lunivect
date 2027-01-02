/*
 * Lunivect Layout Runtime - instantiation, reactive bindings, Repeat, when, Component expansion,
 * and differential hot reload with OOM safety & multi-doc retention (T3-LAY-03, RFC-0015 §5–§6).
 * SPDX-License-Identifier: MIT
 */
#include "layout_internal.h"
#include "../../ui/ui_class_list.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#define LNV_LAYOUT_INST_KIND_WIDGET 0u
#define LNV_LAYOUT_INST_KIND_WHEN   1u
#define LNV_LAYOUT_INST_KIND_REPEAT 2u

#define LNV_LAYOUT_BIND_KIND_PROP   0u
#define LNV_LAYOUT_BIND_KIND_TWOWAY 1u
#define LNV_LAYOUT_BIND_KIND_TR     2u
#define LNV_LAYOUT_BIND_KIND_WHEN   3u
#define LNV_LAYOUT_BIND_KIND_REPEAT 4u
#define LNV_LAYOUT_BIND_KIND_PARAM  5u
#define LNV_LAYOUT_BIND_KIND_STYLE  6u

#define LNVL_LAYOUT_MAX_SLOT_DEPS_  256u

typedef struct LnvLayoutInstNode_ LnvLayoutInstNode_;
typedef struct LnvLayoutBindSlot_ LnvLayoutBindSlot_;
typedef struct LnvLayoutEventSub_ LnvLayoutEventSub_;
typedef struct LnvLayoutMachine_ LnvLayoutMachine_;

typedef struct LnvLayoutAppliedProp_ {
    LnvPropId           prop_id;
    uint32_t            text_hash;  /* rt_text_hash_ of the string that was set; 0: no string */
    const LnvLayoutDoc *val_doc;
    uint32_t            val_idx;
    bool                is_binding;
    uint8_t             onetime;    /* LNV_LAYOUT_ONETIME_*; val_idx is a bcod then */
} LnvLayoutAppliedProp_;

#define LNV_LAYOUT_ONETIME_NO_       0u
#define LNV_LAYOUT_ONETIME_VALUE_    1u
#define LNV_LAYOUT_ONETIME_FALLBACK_ 2u /* the expression had no value */

/* Instead of rt_text_hash_: the layout had nothing that could be set, and the property has no value of its own. */
#define LNV_LAYOUT_TEXT_NOT_SET_ 1u

struct LnvLayoutEventSub_ {
    LnvLayoutInstance  *inst;
    LnvNode             ui_node;
    LnvSubscription     ui_sub;
    const LnvLayoutDoc *doc;
    uint32_t            target_str;
    bool                is_cmd;
};

struct LnvLayoutBindSlot_ {
    LnvLayoutInstance  *inst;
    LnvLayoutInstNode_ *owner;
    uint32_t            slot_id;
    uint8_t             kind; /* LNV_LAYOUT_BIND_KIND_* */
    bool                alive;
    LnvNode             ui_node;
    LnvPropId           prop_id;
    LnvPropertyInfo     prop_info;
    const LnvLayoutDoc *doc;
    uint32_t            bcod_or_val_idx; /* bcod_idx for PROP/TWOWAY/REPEAT/WHEN-bind; val_idx for TR/PARAM/WHEN-val; style_idx for STYLE */
    char                proxy_path[24];  /* "b_<slot_id>" for proxy LnvModel */
    LnvSubscription     ui_bind_sub;     /* from lnv_node_bind */
    LnvModelChangedFn   ui_cb;           /* registered by ui_binding on proxy_model */
    void               *ui_cb_user;
    uint64_t           *dep_tokens;      /* tokens on inst->model */
    uint32_t            dep_count;
    uint32_t            bound_model_gen; /* inst->model_gen when subscribed (44-A) */
    bool                prop_sync_queued;/* deferred during reentrant VM/TR eval (44-B) */
    LnvLayoutBindSlot_ *prop_sync_prev;
    LnvLayoutBindSlot_ *prop_sync_next;
    LnvResult           last_eval_err;   /* throttles duplicate on_eval_error notifications */
    uint32_t            fallback_hash;   /* rt_text_hash_ of the fallback that a TWO_WAY without a model has set */
    uint32_t            machine_input;   /* of the state machine of `owner`, instead of a property; UINT32_MAX: none */
    bool                machine_cond;    /* ... a `when` of it */
    bool                machine_again;   /* there was no memory for its value: the next update tries again */
    LnvLayoutBindSlot_ *next_owner;
};

/* One frame per component invocation, owned by the component template's root LnvLayoutInstNode_
 * (chained via `next` when a component's template root is itself a component ref; head = innermost).
 * Descendants inside the template borrow this frame, and Slot children borrow `outer` (the caller's
 * frame): in both cases the owning root node is an ancestor of every borrower and therefore outlives it.
 * The frame struct and its per-param arrays (when count > 0) are allocated in one contiguous block. */
typedef struct LnvLayoutParamFrame_ {
    const LnvLayoutDoc          *doc;            /* caller & callee document */
    uint32_t                     comp_node;      /* caller's COMPONENT_REF sema node */
    uint32_t                     target_comp;    /* callee component index in doc->sema->comps */
    struct LnvLayoutParamFrame_ *outer;          /* caller's frame (NULL at top level); also Slot caller chain */
    const char                  *repeat_prefix;  /* borrowed from enclosing Repeat row root (NULL if none) */
    int32_t                      repeat_index;   /* caller's Repeat index (-1 if none) */

    LnvValue                    *vals;
    uint32_t                    *raw_val_idxs;
    char                       **strs;
    uint32_t                    *str_caps;       /* allocated capacity of strs[i] for zero-alloc reuse */
    LnvGradientStop            **stops;
    LnvGridTrack               **tracks;
    uint32_t                     count;
    uint64_t                     dynamic;        /* bit `slot`: slot depends on model (oneway/twoway bind, or outer dynamic param) */
    uint64_t                     tr_mask;        /* bit `slot`: value depends on tr() (direct, fallback/default, or outer tr param) */
    uint64_t                     onetime_fb_mask;/* bit `slot`: onetime param evaluated to fallback/default at build */
    size_t                       alloc_bytes;    /* total size of the single-block allocation */
    struct LnvLayoutParamFrame_ *next;           /* outer component frame owned by the same root node */
} LnvLayoutParamFrame_;

struct LnvLayoutInstNode_ {
    uint8_t              kind;
    bool                 when_active;
    bool                 sync_queued;    /* in inst->sync_head..sync_tail deferred queue (KI-299) */
    bool                 sync_waits;     /* in inst->wait_head..wait_tail, for the next update: there was no memory (KI-397) */
    bool                 sync_told;      /* ... and on_eval_error has said so */
    bool                 needs_rebind;   /* keyed Repeat row whose subscribe failed during move; retried on next update */
    bool                 rebind_pending; /* Repeat host with >= 1 child waiting on needs_rebind */
    LnvNode              ui_node;        /* valid for WIDGET */
    LnvWidgetClassId     widget_class;   /* valid for WIDGET */
    char                *stable_key;
    const char          *repeat_prefix;  /* borrowed from enclosing Repeat row root (or owned_repeat_prefix) */
    char                *owned_repeat_prefix; /* non-NULL only on a Repeat row root node */
    int32_t              repeat_index;   /* >= 0 inside Repeat, else -1 */
    LnvLayoutParamFrame_ *param_frames;  /* owned param frames; head = innermost component */
    LnvLayoutParamFrame_ *scope_frame;   /* borrowed active component frame for this node (outlived by ancestor root) */
    const LnvLayoutDoc  *source_doc;
    uint32_t             sema_node_idx;
    const char          *id_override;       /* WHEN at the root of a component: the id in the reference; in the document */
    LnvTheme            *local_theme;

    LnvLayoutAppliedProp_ *applied_props;
    uint32_t               applied_prop_count;
    char                 **applied_classes;
    uint32_t               applied_class_count;

    LnvLayoutBindSlot_    *first_bind;
    LnvLayoutEventSub_   **event_subs;
    uint32_t               event_sub_count;
    LnvLayoutMachine_     *machine;

    LnvLayoutInstNode_    *parent;
    LnvLayoutInstNode_    *first_child;
    LnvLayoutInstNode_    *last_child;
    LnvLayoutInstNode_    *prev_sibling;
    LnvLayoutInstNode_    *next_sibling;
    LnvLayoutInstNode_    *sync_prev;
    LnvLayoutInstNode_    *sync_next;
};

struct LnvLayoutInstance {
    LnvUi                *ui;
    LnvContext           *ctx;
    const LnvAllocator   *alloc;
    LnvNode               mount_parent;
    LnvLayoutDoc         *doc;              /* active target document */
    LnvLayoutDoc        **retained_docs;    /* multi-doc retain set (OOM-safe hot reload) */
    uint32_t              retained_doc_count;
    uint32_t              retained_doc_cap;

    LnvModel             *model;            /* borrowed */
    LnvLayoutResolveHooks hooks;
    LnvLayoutEvalErrorFn  on_eval_error;
    void                 *eval_error_user;

    LnvModel              proxy_model;      /* embedded proxy model for expression bindings */
    LnvLayoutBindSlot_  **bind_slots;       /* indexed by slot_id */
    uint32_t              bind_slot_count;
    uint32_t              bind_slot_cap;
    uint32_t             *free_slots;       /* recycled slot_id stack (44-M) */
    uint32_t              free_slot_count;
    uint32_t              free_slot_cap;
    uint32_t              model_gen;        /* bumped on set_model to avoid double-sub (44-A) */

    LnvLayoutVmScratch_   vm;
    LnvGradientStop       stop_scratch[LNVL_SEMA_MAX_GRAD_STOPS];
    LnvGridTrack          track_scratch[LNVL_SEMA_MAX_TRACKS];
    LnvStrBuf             tr_scratch;
    LnvStrBuf             tr_args_scratch;  /* preserves STRING tr() bind args across vm.out_str reallocs */
    LnvStrBuf             proxy_ret_buf;    /* preserves proxy_model_get_ string across deferred drain (44-B) */
    LnvWideStop           proxy_ret_stops[LNVL_SEMA_MAX_GRAD_STOPS];   /* LnvGradientStop if the paint is not LNV_PAINT_WIDE */
    LnvGridTrack          proxy_ret_tracks[LNVL_SEMA_MAX_TRACKS];

    LnvLayoutInstNode_   *root;
    uint32_t              live_node_count;
    uint32_t              busy_depth;       /* > 0 while inside callbacks / tree mutation; defers destroy */
    uint32_t              eval_depth;       /* > 0 while VM/resolve_tr scratch is live (44-B) */
    bool                  struct_sync_active; /* true during structural sync / build / patch / set_model (KI-299) */
    LnvLayoutInstNode_   *sync_head;
    LnvLayoutInstNode_   *sync_tail;
    LnvLayoutInstNode_   *wait_head;
    LnvLayoutInstNode_   *wait_tail;
    LnvLayoutBindSlot_   *prop_sync_head;
    LnvLayoutBindSlot_   *prop_sync_tail;
    bool                  destroying;
    bool                  destroy_pending;
    bool                  retranslating;    /* inside lnv_layout_instance_retranslate */
    bool                  retranslate_oom;
    bool                  first_build;      /* inside lnv_layout_instantiate: what does not go together is an error */
    bool                  inputs_again;     /* some slot has machine_again */
    LnvUiLate_            late;             /* a `when`, a Repeat or the end of the instance waits: nothing in the UI may change now */
};

typedef struct InstScope_ {
    const char           *repeat_prefix;
    int32_t               repeat_index;
    LnvLayoutParamFrame_ *frame;       /* enclosing component frame (NULL at top level); also Slot caller chain */
    const char           *id_override;
    uint32_t              depth;       /* combined widget + component expansion depth */
} InstScope_;

/* Forward declarations */
static void inst_node_destroy_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *in, bool destroy_ui_nodes);
static LnvResult inst_build_node_(LnvLayoutInstance *inst, const LnvLayoutDoc *doc, uint32_t sema_idx,
                                  LnvNode parent_ui, LnvNode before_ui, const InstScope_ *scope,
                                  const char *stable_key_override, bool skip_when_wrap,
                                  LnvLayoutInstNode_ **out_node, LnvLayoutPatchStats *stats);
static LnvResult repeat_sync_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *rep_node);
static LnvResult when_sync_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *wh_node);
static LnvResult style_sync_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *w_node);
static LnvResult inst_rebind_model_rec_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *in);
static void inst_unsub_model_rec_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *in);
static void layout_emit_prop_diag_(LnvLayoutInstance *inst, LnvNode ui_node, LnvPropId pid, LnvResult err, const char *msg);
static void inst_tr_failed_(LnvLayoutInstance *inst, LnvNode ui_node, LnvPropId prop, LnvResult err);

/* ==== Small Allocator & String Helpers ======================================================= */

static char *rt_strdup_(const LnvAllocator *alloc, const char *s, size_t len)
{
    char *p = (char *)lnv_alloc(alloc, len + 1u, 1u);
    if (p == NULL) return NULL;
    if (len > 0u) memcpy(p, s, len);
    p[len] = '\0';
    return p;
}

static void rt_strfree_(const LnvAllocator *alloc, char *s)
{
    if (s == NULL) return;
    lnv_free(alloc, s, strlen(s) + 1u, 1u);
}

static const char *rt_doc_str_(const LnvLayoutDoc *doc, uint32_t idx)
{
    if (doc == NULL || doc->sema == NULL || idx >= doc->sema->string_count) return "";
    return doc->sema->strings[idx] != NULL ? doc->sema->strings[idx] : "";
}

static bool raw_uses_item_(const char *raw)
{
    return raw != NULL && strncmp(raw, "item", 4u) == 0 &&
           (raw[4] == '\0' || raw[4] == '.' || raw[4] == '[');
}

static LnvResult path_join_(char *out, size_t out_cap, const char *raw, const char *prefix,
                            const char *suffix, size_t *out_len)
{
    size_t rlen = strlen(raw);
    size_t slen = (suffix != NULL) ? strlen(suffix) : 0u;
    size_t pos = 0u;
    if (prefix != NULL && raw_uses_item_(raw)) {
        size_t plen = strlen(prefix);
        size_t tail = (rlen > 4u) ? (rlen - 4u) : 0u;
        if (plen > LNVL_BIND_MAX_PATH_BYTES || tail > LNVL_BIND_MAX_PATH_BYTES - plen ||
            slen > LNVL_BIND_MAX_PATH_BYTES - plen - tail || plen + tail + slen + 1u > out_cap) {
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        memcpy(out, prefix, plen);
        pos = plen;
        if (tail > 0u) {
            memcpy(out + pos, raw + 4u, tail);
            pos += tail;
        }
    } else {
        if (rlen > LNVL_BIND_MAX_PATH_BYTES || slen > LNVL_BIND_MAX_PATH_BYTES - rlen ||
            rlen + slen + 1u > out_cap) {
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        memcpy(out, raw, rlen);
        pos = rlen;
    }
    if (slen > 0u) {
        memcpy(out + pos, suffix, slen);
        pos += slen;
    }
    out[pos] = '\0';
    if (out_len != NULL) *out_len = pos;
    return LNV_OK;
}

/* Tells whether a string property still has what the layout set. 0: not a string. */
static uint32_t rt_text_hash_(const LnvValue *v)
{
    uint32_t h;
    if (v->type != LNV_VALUE_STRING) return 0u;
    h = (uint32_t)lnv_hash_bytes(v->u.str.ptr != NULL ? v->u.str.ptr : "", v->u.str.ptr != NULL ? v->u.str.len : 0u, 0u);
    return h > LNV_LAYOUT_TEXT_NOT_SET_ ? h : LNV_LAYOUT_TEXT_NOT_SET_ + 1u;
}

/* For a string property whose value could not be set: what tells later that nobody else has set one either. */
static uint32_t rt_text_hash_as_is_(const LnvUi *ui, LnvNode node, LnvPropId prop)
{
    LnvValue v;
    if (lnv_node_value_source(ui, node, prop) != LNV_SOURCE_LOCAL) return LNV_LAYOUT_TEXT_NOT_SET_;
    return lnv_ui_prop_as_set_(ui, node, prop, &v) == LNV_OK ? rt_text_hash_(&v) : 0u;
}

static bool rt_has_nul_(const LnvValue *v)
{
    return v->type == LNV_VALUE_STRING && v->u.str.ptr != NULL && v->u.str.len > 0u &&
           memchr(v->u.str.ptr, '\0', v->u.str.len) != NULL;
}

static void rt_notify_eval_error_(LnvLayoutInstance *inst, LnvLayoutBindSlot_ *slot, LnvResult err, const char *msg)
{
    if (inst == NULL || slot == NULL || err == LNV_OK) return;
    if (slot->last_eval_err == err) return; /* throttled per binding & error code (RFC-0015 §3.3) */
    slot->last_eval_err = err;
    if (inst->on_eval_error != NULL) {
        inst->on_eval_error(inst->eval_error_user, slot->ui_node, slot->prop_id, err,
                            (msg != NULL && msg[0] != '\0') ? msg : "binding evaluation error");
    }
}

/* Whether a value that a binding or resolve_tr has yielded can be set. The UI would only refuse it: it has no way to call
 * on_eval_error. (Numbers out of range are not checked here, as before.) */
static bool rt_bound_value_ok_(const LnvUi *ui, LnvNode node, LnvPropId prop_id, const LnvValue *v)
{
    return v->type != LNV_VALUE_STRING || lnv_ui_text_ok_(ui, node, prop_id, v->u.str.ptr, v->u.str.len);
}

static const char *rt_bad_text_msg_(LnvPropId prop_id)
{
    return prop_id == LNV_PROP_FONT_FEATURES ? "not a value for fontFeatures (RFC-0038)" : "the property does not take this text";
}

#define LNV_LAYOUT_TR_FAILED_MSG_ "resolve_tr failed; the text stays as it is"
#define LNV_LAYOUT_NOT_SETTABLE_MSG_ "the property does not take the text; skipped (RFC-0015 §4.3)"

/* ==== Tree Insertion Helper ================================================================== */

static LnvNode rt_null_node_(void)
{
    LnvNode n;
    n.id = 0u;
    return n;
}

static LnvNode inst_first_live_ui_node_(const LnvLayoutInstNode_ *in)
{
    const LnvLayoutInstNode_ *c;
    if (in == NULL) return rt_null_node_();
    if (in->kind == LNV_LAYOUT_INST_KIND_WIDGET && in->ui_node.id != 0u) return in->ui_node;
    for (c = in->first_child; c != NULL; c = c->next_sibling) {
        LnvNode n = inst_first_live_ui_node_(c);
        if (n.id != 0u) return n;
    }
    return rt_null_node_();
}

static LnvNode inst_last_live_ui_node_(const LnvLayoutInstNode_ *in)
{
    const LnvLayoutInstNode_ *c;
    if (in == NULL) return rt_null_node_();
    if (in->kind == LNV_LAYOUT_INST_KIND_WIDGET && in->ui_node.id != 0u) return in->ui_node;
    for (c = in->last_child; c != NULL; c = c->prev_sibling) {
        LnvNode n = inst_last_live_ui_node_(c);
        if (n.id != 0u) return n;
    }
    return rt_null_node_();
}

static void inst_move_all_live_ui_nodes_(LnvUi *ui, const LnvLayoutInstNode_ *in,
                                         LnvNode parent_ui, LnvNode before_ui)
{
    const LnvLayoutInstNode_ *c;
    if (in == NULL || parent_ui.id == 0u) return;
    if (in->kind == LNV_LAYOUT_INST_KIND_WIDGET) {
        if (in->ui_node.id != 0u && in->ui_node.id != before_ui.id) {
            (void)lnv_node_insert_before(ui, parent_ui, in->ui_node, before_ui);
        }
        return;
    }
    for (c = in->first_child; c != NULL; c = c->next_sibling) {
        inst_move_all_live_ui_nodes_(ui, c, parent_ui, before_ui);
    }
}

/* Reverse-order UI sibling sync: skips already-positioned nodes to avoid spurious dirty/motion resets. */
static void inst_sync_ui_order_rev_(LnvUi *ui, const LnvLayoutInstNode_ *in,
                                    LnvNode parent_ui, LnvNode *io_before_ui)
{
    const LnvLayoutInstNode_ *c;
    if (in == NULL || parent_ui.id == 0u) return;
    if (in->kind == LNV_LAYOUT_INST_KIND_WIDGET) {
        if (in->ui_node.id != 0u) {
            if (in->ui_node.id != io_before_ui->id &&
                (lnv_node_parent(ui, in->ui_node).id != parent_ui.id ||
                 lnv_node_next_sibling(ui, in->ui_node).id != io_before_ui->id)) {
                (void)lnv_node_insert_before(ui, parent_ui, in->ui_node, *io_before_ui);
            }
            *io_before_ui = in->ui_node;
        }
        return;
    }
    for (c = in->last_child; c != NULL; c = c->prev_sibling) {
        inst_sync_ui_order_rev_(ui, c, parent_ui, io_before_ui);
    }
}

static void inst_detach_ui_nodes_(LnvUi *ui, const LnvLayoutInstNode_ *in, LnvNode parent_ui)
{
    const LnvLayoutInstNode_ *c;
    if (in == NULL || parent_ui.id == 0u) return;
    if (in->kind == LNV_LAYOUT_INST_KIND_WIDGET) {
        if (in->ui_node.id != 0u && lnv_node_parent(ui, in->ui_node).id == parent_ui.id) {
            (void)lnv_node_detach(ui, in->ui_node);
        }
        return;
    }
    for (c = in->first_child; c != NULL; c = c->next_sibling) {
        inst_detach_ui_nodes_(ui, c, parent_ui);
    }
}

static LnvNode inst_find_before_ui_node_(const LnvLayoutInstNode_ *in)
{
    const LnvLayoutInstNode_ *cur = in;
    while (cur != NULL) {
        const LnvLayoutInstNode_ *sib;
        for (sib = cur->next_sibling; sib != NULL; sib = sib->next_sibling) {
            LnvNode n = inst_first_live_ui_node_(sib);
            if (n.id != 0u) return n;
        }
        /* If parent is a virtual container (WHEN/REPEAT), continue walking up its siblings. */
        if (cur->parent != NULL && cur->parent->kind != LNV_LAYOUT_INST_KIND_WIDGET) {
            cur = cur->parent;
        } else {
            break;
        }
    }
    return rt_null_node_();
}

static LnvNode inst_enclosing_ui_parent_(const LnvLayoutInstance *inst, const LnvLayoutInstNode_ *in)
{
    const LnvLayoutInstNode_ *p = (in != NULL) ? in->parent : NULL;
    while (p != NULL) {
        if (p->kind == LNV_LAYOUT_INST_KIND_WIDGET && p->ui_node.id != 0u) return p->ui_node;
        p = p->parent;
    }
    return inst->mount_parent;
}

static void inst_link_child_(LnvLayoutInstNode_ *parent, LnvLayoutInstNode_ *child, LnvLayoutInstNode_ *before)
{
    child->parent = parent;
    if (before == NULL) {
        child->prev_sibling = parent->last_child;
        child->next_sibling = NULL;
        if (parent->last_child != NULL) parent->last_child->next_sibling = child;
        else parent->first_child = child;
        parent->last_child = child;
    } else {
        child->next_sibling = before;
        child->prev_sibling = before->prev_sibling;
        if (before->prev_sibling != NULL) before->prev_sibling->next_sibling = child;
        else parent->first_child = child;
        before->prev_sibling = child;
    }
}

static void inst_unlink_child_(LnvLayoutInstNode_ *child)
{
    LnvLayoutInstNode_ *p = child->parent;
    if (p == NULL) return;
    if (child->prev_sibling != NULL) child->prev_sibling->next_sibling = child->next_sibling;
    else p->first_child = child->next_sibling;
    if (child->next_sibling != NULL) child->next_sibling->prev_sibling = child->prev_sibling;
    else p->last_child = child->prev_sibling;
    child->parent = NULL;
    child->prev_sibling = NULL;
    child->next_sibling = NULL;
}

/* ==== Multi-Doc Retain Set (RFC-0015 §6.3 OOM Zero-UAF Contract) ============================= */

static LnvResult inst_retain_doc_(LnvLayoutInstance *inst, LnvLayoutDoc *doc)
{
    uint32_t i;
    for (i = 0u; i < inst->retained_doc_count; ++i) {
        if (inst->retained_docs[i] == doc) return LNV_OK;
    }
    if (inst->retained_doc_count == inst->retained_doc_cap) {
        uint32_t ncap = (inst->retained_doc_cap == 0u) ? 4u : inst->retained_doc_cap * 2u;
        LnvLayoutDoc **na = (LnvLayoutDoc **)lnv_alloc_array(inst->alloc, ncap, sizeof(*na),
                                                             LNV_ALIGNOF(LnvLayoutDoc *));
        if (na == NULL) return LNV_ERR_OUT_OF_MEMORY;
        if (inst->retained_doc_count > 0u) {
            memcpy(na, inst->retained_docs, (size_t)inst->retained_doc_count * sizeof(*na));
        }
        if (inst->retained_docs != NULL) {
            lnv_free(inst->alloc, inst->retained_docs,
                     (size_t)inst->retained_doc_cap * sizeof(*na), LNV_ALIGNOF(LnvLayoutDoc *));
        }
        inst->retained_docs = na;
        inst->retained_doc_cap = ncap;
    }
    lnv_layout_doc_retain(doc);
    inst->retained_docs[inst->retained_doc_count++] = doc;
    return LNV_OK;
}

static void inst_prune_retained_docs_(LnvLayoutInstance *inst, LnvLayoutDoc *keep_doc)
{
    uint32_t i;
    bool kept = false;
    for (i = 0u; i < inst->retained_doc_count; ++i) {
        if (inst->retained_docs[i] == keep_doc && !kept) {
            kept = true;
        } else if (inst->retained_docs[i] != NULL) {
            lnv_layout_doc_release(inst->retained_docs[i]);
        }
    }
    if (kept && inst->retained_docs != NULL) {
        inst->retained_docs[0] = keep_doc;
        inst->retained_doc_count = 1u;
    } else {
        inst->retained_doc_count = 0u;
    }
}

/* ==== Proxy LnvModel & Binding Slots (Zero-Allocation Steady State) ========================== */

static uint32_t parse_proxy_slot_id_(const char *path)
{
    uint32_t id = 0u;
    const char *p;
    if (path == NULL || path[0] != 'b' || path[1] != '_') return UINT32_MAX;
    p = path + 2;
    if (*p == '\0') return UINT32_MAX;
    while (*p != '\0') {
        if (*p < '0' || *p > '9') return UINT32_MAX;
        id = id * 10u + (uint32_t)(*p - '0');
        p++;
    }
    return id;
}

static void inst_leave_busy_(LnvLayoutInstance *inst)
{
    if (inst == NULL) return;
    if (inst->busy_depth > 0u) inst->busy_depth--;
    if (inst->busy_depth == 0u && inst->destroy_pending) {
        inst->destroy_pending = false;
        lnv_layout_instance_destroy(inst);
    }
}

#define LNV_FRAME_ALIGN_ (LNV_ALIGNOF(LnvLayoutParamFrame_) >= LNV_ALIGNOF(LnvValue) \
                          ? LNV_ALIGNOF(LnvLayoutParamFrame_) : LNV_ALIGNOF(LnvValue))

static size_t rt_align_up_(size_t n, size_t a)
{
    return (n + (a - 1u)) & ~(a - 1u);
}

static LnvLayoutParamFrame_ *frame_alloc_(const LnvAllocator *alloc, uint32_t count)
{
    size_t total = sizeof(LnvLayoutParamFrame_);
    size_t off_vals = 0u, off_strs = 0u, off_stops = 0u, off_tracks = 0u, off_raw = 0u, off_caps = 0u;
    LnvLayoutParamFrame_ *pf;
    if (count > 0u) {
        size_t b_vals = 0u, b_strs = 0u, b_stops = 0u, b_tracks = 0u, b_raw = 0u;
        if (count > 65536u ||
            lnv_mul_overflow_size((size_t)count, sizeof(LnvValue), &b_vals) ||
            lnv_mul_overflow_size((size_t)count, sizeof(char *), &b_strs) ||
            lnv_mul_overflow_size((size_t)count, sizeof(LnvGradientStop *), &b_stops) ||
            lnv_mul_overflow_size((size_t)count, sizeof(LnvGridTrack *), &b_tracks) ||
            lnv_mul_overflow_size((size_t)count, sizeof(uint32_t), &b_raw)) {
            return NULL;
        }
        off_vals = rt_align_up_(total, LNV_ALIGNOF(LnvValue));
        off_strs = rt_align_up_(off_vals + b_vals, LNV_ALIGNOF(char *));
        off_stops = rt_align_up_(off_strs + b_strs, LNV_ALIGNOF(LnvGradientStop *));
        off_tracks = rt_align_up_(off_stops + b_stops, LNV_ALIGNOF(LnvGridTrack *));
        off_raw = rt_align_up_(off_tracks + b_tracks, LNV_ALIGNOF(uint32_t));
        off_caps = off_raw + b_raw;
        if (lnv_add_overflow_size(off_caps, b_raw, &total)) return NULL;
    }
    pf = (LnvLayoutParamFrame_ *)lnv_alloc(alloc, total, LNV_FRAME_ALIGN_);
    if (pf == NULL) return NULL;
    memset(pf, 0, total);
    pf->count = count;
    pf->alloc_bytes = total;
    pf->repeat_index = -1;
    if (count > 0u) {
        char *base = (char *)pf;
        uint32_t i;
        pf->vals = (LnvValue *)(void *)(base + off_vals);
        pf->strs = (char **)(void *)(base + off_strs);
        pf->stops = (LnvGradientStop **)(void *)(base + off_stops);
        pf->tracks = (LnvGridTrack **)(void *)(base + off_tracks);
        pf->raw_val_idxs = (uint32_t *)(void *)(base + off_raw);
        pf->str_caps = (uint32_t *)(void *)(base + off_caps);
        for (i = 0u; i < count; ++i) pf->raw_val_idxs[i] = UINT32_MAX;
    }
    return pf;
}

/* The stops of a gradient: LnvWideStop if it has colors beyond sRGB. */
static size_t stops_bytes_(const LnvPaint *p)
{
    LNV_STATIC_ASSERT(LNV_ALIGNOF(LnvWideStop) == LNV_ALIGNOF(LnvGradientStop), "both are allocated alike");
    return (size_t)p->stop_count * ((p->kind & LNV_PAINT_WIDE) != 0 ? sizeof(LnvWideStop) : sizeof(LnvGradientStop));
}

static void frame_free_(const LnvAllocator *alloc, LnvLayoutParamFrame_ *pf)
{
    uint32_t i;
    if (pf == NULL) return;
    for (i = 0u; i < pf->count; ++i) {
        if (pf->stops != NULL && pf->stops[i] != NULL && pf->vals[i].type == LNV_VALUE_BRUSH &&
            pf->vals[i].u.brush.stop_count > 0u) {
            lnv_free(alloc, pf->stops[i], stops_bytes_(&pf->vals[i].u.brush), LNV_ALIGNOF(LnvGradientStop));
        }
        if (pf->tracks != NULL && pf->tracks[i] != NULL && pf->vals[i].type == LNV_VALUE_TRACKS &&
            pf->vals[i].u.tracks.count > 0u) {
            lnv_free(alloc, pf->tracks[i], (size_t)pf->vals[i].u.tracks.count * sizeof(LnvGridTrack),
                     LNV_ALIGNOF(LnvGridTrack));
        }
        if (pf->strs != NULL && pf->strs[i] != NULL) {
            lnv_free(alloc, pf->strs[i], (size_t)pf->str_caps[i], 1u);
        }
    }
    lnv_free(alloc, pf, pf->alloc_bytes, LNV_FRAME_ALIGN_);
}

static LnvResult rt_sema_val_to_ui_(LnvLayoutInstance *inst, const LnvlSemaDoc *doc, const LnvlSemaVal *sv,
                                    LnvValueType expected_type, const LnvPropertyInfo *prop_info,
                                    LnvNode ui_node, const LnvTheme *eff_theme,
                                    const LnvLayoutParamFrame_ *pf, LnvStrBuf *str_scratch, LnvValue *out_val)
{
    return lnv_layout_sema_val_to_ui_ex_(doc, sv, expected_type, prop_info, inst->ui, ui_node, eff_theme,
                                         &inst->hooks,
                                         pf != NULL ? pf->vals : NULL,
                                         pf != NULL && pf->doc != NULL ? pf->doc->sema : NULL,
                                         pf != NULL ? pf->raw_val_idxs : NULL,
                                         pf != NULL ? pf->count : 0u,
                                         inst->stop_scratch, LNVL_SEMA_MAX_GRAD_STOPS,
                                         inst->track_scratch, LNVL_SEMA_MAX_TRACKS,
                                         str_scratch, out_val);
}

/* ==== Component Parameter Masks, Evaluation & Refresh (RFC-0044 §3) ========================== */

static const LnvlSemaPropAssign *comp_param_assign_(const LnvLayoutParamFrame_ *pf, uint32_t slot)
{
    const LnvlSemaDoc *sd = pf->doc->sema;
    const LnvlSemaNode *sn = &sd->nodes[pf->comp_node];
    const LnvlSemaComp *comp = &sd->comps[pf->target_comp];
    const char *pname = rt_doc_str_(pf->doc, sd->comp_params[comp->param_start + slot].name_str);
    uint32_t j;
    for (j = 0u; j < sn->prop_count; ++j) {
        const LnvlSemaPropAssign *pa = &sd->prop_assigns[sn->prop_start + j];
        if (strcmp(rt_doc_str_(pf->doc, sd->syms[pa->sym_prop].name_str), pname) == 0) {
            return pa;
        }
    }
    return NULL;
}

static bool tr_val_has_bind_arg_(const LnvlSemaDoc *doc, const LnvlSemaVal *sv);

static uint64_t val_param_mask_(const LnvlSemaDoc *sd, const LnvlSemaVal *sv)
{
    uint64_t m = 0ull;
    if (sv->kind == LNVL_VALP_PARAM) {
        return sv->u.param_slot < 64u ? (1ull << sv->u.param_slot) : 0ull;
    }
    if (sv->kind == LNVL_VALP_TR) {
        uint32_t i;
        for (i = 0u; i < sv->u.tr.arg_count; ++i) {
            const LnvlSemaTrArg *ta = &sd->tr_args[sv->u.tr.arg_start + i];
            if (ta->is_bind && ta->index < sd->bcod_count) {
                m |= sd->bcods[ta->index].param_mask;
            } else if (!ta->is_bind && ta->index < sd->val_count &&
                       sd->vals[ta->index].kind == LNVL_VALP_PARAM &&
                       sd->vals[ta->index].u.param_slot < 64u) {
                m |= (1ull << sd->vals[ta->index].u.param_slot);
            }
        }
    }
    return m;
}

static uint64_t bcod_param_mask_(const LnvlSemaDoc *sd, const LnvlSemaBcod *bc)
{
    uint64_t m = bc->param_mask;
    if (bc->has_fallback && bc->fallback_val_idx < sd->val_count) {
        m |= val_param_mask_(sd, &sd->vals[bc->fallback_val_idx]);
    }
    return m;
}

static uint64_t style_param_mask_(const LnvlSemaDoc *sd, const LnvlSemaStyleBlock *blk)
{
    uint64_t m = 0ull;
    uint32_t i, j;
    for (i = 0u; i < blk->rule_count; ++i) {
        const LnvlSemaStyleRule *sr = &sd->style_rules[blk->rule_start + i];
        for (j = 0u; j < sr->setter_count; ++j) {
            uint32_t vi = sd->style_setters[sr->setter_start + j].val_idx;
            if (vi < sd->val_count) m |= val_param_mask_(sd, &sd->vals[vi]);
        }
    }
    return m;
}

static uint64_t slot_param_mask_(const LnvLayoutBindSlot_ *s)
{
    const LnvlSemaDoc *sd = s->doc->sema;
    if (s->kind == LNV_LAYOUT_BIND_KIND_PROP) {
        return bcod_param_mask_(sd, &sd->bcods[s->bcod_or_val_idx]);
    }
    if (s->kind == LNV_LAYOUT_BIND_KIND_TR || s->kind == LNV_LAYOUT_BIND_KIND_PARAM) {
        return val_param_mask_(sd, &sd->vals[s->bcod_or_val_idx]);
    }
    if (s->kind == LNV_LAYOUT_BIND_KIND_WHEN && s->owner != NULL) {
        const LnvlSemaNode *sn = &sd->nodes[s->owner->sema_node_idx];
        return sn->when_is_bind ? bcod_param_mask_(sd, &sd->bcods[s->bcod_or_val_idx])
                                : val_param_mask_(sd, &sd->vals[s->bcod_or_val_idx]);
    }
    if (s->kind == LNV_LAYOUT_BIND_KIND_STYLE && s->bcod_or_val_idx < sd->style_count) {
        return style_param_mask_(sd, &sd->styles[s->bcod_or_val_idx]);
    }
    return 0ull;
}

static uint64_t frame_slot_outer_mask_(const LnvLayoutParamFrame_ *pf, uint32_t slot)
{
    const LnvlSemaDoc *sd = pf->doc->sema;
    const LnvlSemaPropAssign *pa = comp_param_assign_(pf, slot);
    if (pa == NULL) return 0ull;
    if (pa->is_bind && pa->val_or_bcod < sd->bcod_count) {
        return bcod_param_mask_(sd, &sd->bcods[pa->val_or_bcod]);
    }
    if (!pa->is_bind && pa->val_or_bcod < sd->val_count) {
        return val_param_mask_(sd, &sd->vals[pa->val_or_bcod]);
    }
    return 0ull;
}

static bool sema_val_is_tr_(const LnvlSemaVal *sv, uint64_t tr_params)
{
    if (sv->kind == LNVL_VALP_PARAM) return sv->u.param_slot < 64u && ((tr_params >> sv->u.param_slot) & 1u) != 0u;
    return sv->kind == LNVL_VALP_TR;
}

static void frame_compute_masks_(LnvLayoutParamFrame_ *pf)
{
    const LnvlSemaDoc *sd = pf->doc->sema;
    const LnvlSemaComp *comp = &sd->comps[pf->target_comp];
    const uint64_t outer_dyn = (pf->outer != NULL) ? pf->outer->dynamic : 0ull;
    const uint64_t outer_tr = (pf->outer != NULL) ? pf->outer->tr_mask : 0ull;
    uint32_t i;
    pf->dynamic = 0ull;
    pf->tr_mask = 0ull;
    for (i = 0u; i < pf->count && i < 64u; ++i) {
        const LnvlSemaCompParam *cp = &sd->comp_params[comp->param_start + i];
        const LnvlSemaPropAssign *pa = comp_param_assign_(pf, i);
        const bool def_tr = cp->has_default && cp->default_val_idx < sd->val_count &&
                            sd->vals[cp->default_val_idx].kind == LNVL_VALP_TR;
        if (pa != NULL && pa->is_bind && pa->val_or_bcod < sd->bcod_count) {
            const LnvlSemaBcod *bc = &sd->bcods[pa->val_or_bcod];
            if (bc->mode != LNVL_BIND_MODE_ONETIME) pf->dynamic |= (1ull << i);
            if ((bc->param_mask & outer_tr) != 0ull || def_tr ||
                (bc->has_fallback && bc->fallback_val_idx < sd->val_count &&
                 sema_val_is_tr_(&sd->vals[bc->fallback_val_idx], outer_tr))) {
                pf->tr_mask |= (1ull << i);
            }
        } else if (pa != NULL && !pa->is_bind && pa->val_or_bcod < sd->val_count) {
            const LnvlSemaVal *sv = &sd->vals[pa->val_or_bcod];
            if ((val_param_mask_(sd, sv) & outer_dyn) != 0ull || tr_val_has_bind_arg_(sd, sv)) {
                pf->dynamic |= (1ull << i);
            }
            if (sema_val_is_tr_(sv, outer_tr) || def_tr) {
                pf->tr_mask |= (1ull << i);
            }
        } else if (def_tr) {
            pf->tr_mask |= (1ull << i);
        }
    }
}

static bool param_twoway_target_(const LnvLayoutParamFrame_ *pf, uint32_t slot,
                                 const LnvLayoutParamFrame_ **out_pf, const char **out_raw,
                                 uint8_t *out_vtype)
{
    uint32_t depth = 0u;
    while (pf != NULL && slot < pf->count && depth < LNVL_MAX_NESTING_DEPTH) {
        const LnvlSemaDoc *sd = pf->doc->sema;
        const LnvlSemaPropAssign *pa = comp_param_assign_(pf, slot);
        if (pa == NULL) return false;
        if (pa->is_bind && pa->val_or_bcod < sd->bcod_count) {
            const LnvlSemaBcod *bc = &sd->bcods[pa->val_or_bcod];
            if (bc->mode == LNVL_BIND_MODE_TWOWAY && bc->is_pure_path && bc->dep_count > 0u) {
                const LnvlSemaComp *comp = &sd->comps[pf->target_comp];
                if (out_pf != NULL) *out_pf = pf;
                if (out_raw != NULL) *out_raw = rt_doc_str_(pf->doc, sd->u32_pool[bc->dep_start]);
                if (out_vtype != NULL) *out_vtype = sd->comp_params[comp->param_start + slot].vtype;
                return true;
            }
            return false;
        }
        if (!pa->is_bind && pa->val_or_bcod < sd->val_count &&
            sd->vals[pa->val_or_bcod].kind == LNVL_VALP_PARAM) {
            slot = sd->vals[pa->val_or_bcod].u.param_slot;
            pf = pf->outer;
            depth++;
            continue;
        }
        return false;
    }
    return false;
}

static bool prop_accepts_twoway_(const LnvPropertyInfo *pinfo)
{
    return (pinfo->flags & LNV_PROP_BINDABLE) != 0u &&
           pinfo->type != LNV_VALUE_NODE &&
           pinfo->type != LNV_VALUE_SHADOWS &&
           pinfo->type != LNV_VALUE_FILTERS;
}

static LnvResult frame_commit_val_(const LnvAllocator *alloc, LnvLayoutParamFrame_ *pf, uint32_t slot,
                                   const LnvValue *nv, uint32_t raw_idx)
{
    LnvValue v = *nv;
    LnvGradientStop *nstop = NULL;
    LnvGridTrack *ntrack = NULL;

    if (v.type == LNV_VALUE_STRING) {
        size_t len = v.u.str.len;
        size_t need = len + 1u;
        char *dst = pf->strs[slot];
        char *old = NULL;
        uint32_t old_cap = 0u;
        if (v.u.str.ptr != NULL && len > 0u && memchr(v.u.str.ptr, '\0', len) != NULL) {
            return LNV_ERR_INVALID_DATA;
        }
        if (dst == NULL || (size_t)pf->str_caps[slot] < need) {
            dst = (char *)lnv_alloc(alloc, need, 1u);
            if (dst == NULL) return LNV_ERR_OUT_OF_MEMORY;
            old = pf->strs[slot];
            old_cap = pf->str_caps[slot];
            pf->strs[slot] = dst;
            pf->str_caps[slot] = (uint32_t)need;
        }
        if (len > 0u && v.u.str.ptr != NULL && dst != v.u.str.ptr) {
            memcpy(dst, v.u.str.ptr, len);
        }
        dst[len] = '\0';
        if (old != NULL) lnv_free(alloc, old, (size_t)old_cap, 1u);
        v.u.str.ptr = dst;
    } else if (v.type == LNV_VALUE_BRUSH && v.u.brush.stop_count > 0u && v.u.brush.stops != NULL) {
        size_t sb = stops_bytes_(&v.u.brush);
        nstop = (LnvGradientStop *)lnv_alloc(alloc, sb, LNV_ALIGNOF(LnvGradientStop));
        if (nstop == NULL) return LNV_ERR_OUT_OF_MEMORY;
        memcpy(nstop, v.u.brush.stops, sb);
        v.u.brush.stops = nstop;
    } else if (v.type == LNV_VALUE_TRACKS && v.u.tracks.count > 0u && v.u.tracks.items != NULL) {
        size_t tb = (size_t)v.u.tracks.count * sizeof(LnvGridTrack);
        ntrack = (LnvGridTrack *)lnv_alloc(alloc, tb, LNV_ALIGNOF(LnvGridTrack));
        if (ntrack == NULL) return LNV_ERR_OUT_OF_MEMORY;
        memcpy(ntrack, v.u.tracks.items, tb);
        v.u.tracks.items = ntrack;
    }

    if (pf->stops[slot] != NULL && pf->vals[slot].type == LNV_VALUE_BRUSH && pf->vals[slot].u.brush.stop_count > 0u) {
        lnv_free(alloc, pf->stops[slot], stops_bytes_(&pf->vals[slot].u.brush), LNV_ALIGNOF(LnvGradientStop));
    }
    if (pf->tracks[slot] != NULL && pf->vals[slot].type == LNV_VALUE_TRACKS && pf->vals[slot].u.tracks.count > 0u) {
        lnv_free(alloc, pf->tracks[slot], (size_t)pf->vals[slot].u.tracks.count * sizeof(LnvGridTrack),
                 LNV_ALIGNOF(LnvGridTrack));
    }
    pf->stops[slot] = nstop;
    pf->tracks[slot] = ntrack;
    pf->vals[slot] = v;
    pf->raw_val_idxs[slot] = raw_idx;
    return LNV_OK;
}

static LnvResult eval_tr_val_(LnvLayoutInstance *inst, const LnvlSemaDoc *sd, const LnvlSemaVal *sv,
                              const LnvLayoutParamFrame_ *pf, const char *repeat_prefix, int32_t repeat_index,
                              LnvNode ui_at, LnvPropId err_prop, LnvLayoutBindSlot_ *err_slot,
                              uint32_t *steps, bool model_allowed, LnvValue *out_val)
{
    const char *key = (sv->u.tr.key_str < sd->string_count && sd->strings[sv->u.tr.key_str] != NULL)
                          ? sd->strings[sv->u.tr.key_str] : "";
    LnvLayoutVmEvalEnv_ env;
    LnvValue arg_vals[16];
    size_t str_offs[16];
    bool in_arg_scratch[16];
    uint32_t ac = sv->u.tr.arg_count;
    uint32_t i;

    memset(&env, 0, sizeof(env));
    env.doc = sd;
    env.model = model_allowed ? inst->model : NULL;
    env.repeat_prefix = repeat_prefix;
    env.repeat_index = repeat_index;
    env.param_vals = (pf != NULL) ? pf->vals : NULL;
    env.param_count = (pf != NULL) ? pf->count : 0u;
    env.steps = steps;

    if (ac > 16u) ac = 16u;
    memset(str_offs, 0, sizeof(str_offs));
    memset(in_arg_scratch, 0, sizeof(in_arg_scratch));
    lnv_strbuf_clear(&inst->tr_args_scratch);
    for (i = 0u; i < ac; ++i) {
        const LnvlSemaTrArg *ta = &sd->tr_args[sv->u.tr.arg_start + i];
        memset(&arg_vals[i], 0, sizeof(arg_vals[i]));
        if (ta->is_bind && ta->index < sd->bcod_count) {
            LnvLayoutBVal_ bv;
            LnvResult er;
            inst->eval_depth++;
            er = lnv_layout_vm_eval_(&inst->vm, &env, &sd->bcods[ta->index], &bv);
            inst->eval_depth--;
            if (inst->destroying || inst->destroy_pending) return LNV_ERR_PRECONDITION;
            if (er == LNV_ERR_OUT_OF_MEMORY) return er;
            if (er == LNV_OK) {
                if (bv.kind == LNV_BVAL_INT64_) {
                    if (bv.u.i64 < INT32_MIN || bv.u.i64 > INT32_MAX) {
                        lnv_log_write(lnv_context_log_sink(inst->ctx), LNV_LOG_WARN, "layout", NULL, 0,
                                      "tr() argument exceeds int32 range; skipped");
                        if (inst->on_eval_error != NULL) {
                            inst->on_eval_error(inst->eval_error_user, ui_at, err_prop,
                                                LNV_ERR_OVERFLOW, "tr() argument exceeds int32 range; skipped");
                        }
                        if (inst->destroying || inst->destroy_pending) return LNV_ERR_PRECONDITION;
                        continue;
                    }
                    arg_vals[i].type = LNV_VALUE_INT32;
                    arg_vals[i].u.i = (int32_t)bv.u.i64;
                } else if (bv.kind == LNV_BVAL_DOUBLE_) {
                    if (!isfinite(bv.u.f64) || bv.u.f64 < -(double)FLT_MAX || bv.u.f64 > (double)FLT_MAX) {
                        lnv_log_write(lnv_context_log_sink(inst->ctx), LNV_LOG_WARN, "layout", NULL, 0,
                                      "tr() argument exceeds float range; skipped");
                        if (inst->on_eval_error != NULL) {
                            inst->on_eval_error(inst->eval_error_user, ui_at, err_prop,
                                                LNV_ERR_OVERFLOW, "tr() argument exceeds float range; skipped");
                        }
                        if (inst->destroying || inst->destroy_pending) return LNV_ERR_PRECONDITION;
                        continue;
                    }
                    arg_vals[i].type = LNV_VALUE_FLOAT;
                    arg_vals[i].u.f = (float)bv.u.f64;
                } else if (bv.kind == LNV_BVAL_BOOL_) {
                    arg_vals[i].type = LNV_VALUE_BOOL;
                    arg_vals[i].u.b = bv.u.b;
                } else if (bv.kind == LNV_BVAL_STRING_) {
                    er = lnv_layout_bval_to_ui_(&inst->vm, &bv, LNV_VALUE_STRING, NULL, &arg_vals[i]);
                    if (er == LNV_ERR_OUT_OF_MEMORY) return er;
                    if (er == LNV_OK && arg_vals[i].type == LNV_VALUE_STRING) {
                        str_offs[i] = inst->tr_args_scratch.len;
                        if (arg_vals[i].u.str.len > 0u &&
                            lnv_strbuf_append(&inst->tr_args_scratch,
                                              lnv_str_make(arg_vals[i].u.str.ptr, arg_vals[i].u.str.len)) != LNV_OK) {
                            return LNV_ERR_OUT_OF_MEMORY;
                        }
                        if (lnv_strbuf_append_char(&inst->tr_args_scratch, '\0') != LNV_OK) {
                            return LNV_ERR_OUT_OF_MEMORY;
                        }
                        in_arg_scratch[i] = true;
                    }
                }
            }
        } else if (!ta->is_bind && ta->index < sd->val_count) {
            inst->eval_depth++;
            (void)rt_sema_val_to_ui_(inst, sd, &sd->vals[ta->index], LNV_VALUE_NONE, NULL, ui_at,
                                     lnv_ui_effective_theme_(inst->ui, ui_at), pf, NULL, &arg_vals[i]);
            inst->eval_depth--;
            if (inst->destroying || inst->destroy_pending) return LNV_ERR_PRECONDITION;
        }
    }
    {
        const char *base = lnv_strbuf_cstr(&inst->tr_args_scratch);
        for (i = 0u; i < ac; ++i) {
            if (in_arg_scratch[i]) arg_vals[i].u.str.ptr = base + str_offs[i];
        }
    }
    if (inst->hooks.resolve_tr != NULL) {
        LnvResult rr;
        lnv_strbuf_clear(&inst->tr_scratch);
        inst->eval_depth++;
        rr = inst->hooks.resolve_tr(inst->hooks.user, key, arg_vals, ac, &inst->tr_scratch);
        inst->eval_depth--;
        if (inst->destroying || inst->destroy_pending) return LNV_ERR_PRECONDITION;
        if (rr == LNV_OK) {
            const char *tr_ptr = lnv_strbuf_cstr(&inst->tr_scratch);
            if (tr_ptr != NULL && memchr(tr_ptr, '\0', inst->tr_scratch.len) != NULL) {
                if (err_slot != NULL) {
                    rt_notify_eval_error_(inst, err_slot, LNV_ERR_INVALID_DATA,
                                          "resolve_tr returned string containing embedded NUL");
                }
                if (inst->destroying || inst->destroy_pending) return LNV_ERR_PRECONDITION;
                return LNV_ERR_INVALID_DATA;
            }
            out_val->type = LNV_VALUE_STRING;
            out_val->u.str.ptr = tr_ptr;
            out_val->u.str.len = inst->tr_scratch.len;
            return LNV_OK;
        }
        if (rr == LNV_ERR_OUT_OF_MEMORY) return rr;
        if (inst->retranslating && rr != LNV_ERR_NOT_FOUND) {
            if (err_slot != NULL) rt_notify_eval_error_(inst, err_slot, rr, LNV_LAYOUT_TR_FAILED_MSG_);
            else inst_tr_failed_(inst, ui_at, err_prop, rr);
            if (inst->destroying || inst->destroy_pending) return LNV_ERR_PRECONDITION;
            return LNV_ERR_NOT_FOUND;
        }
        if (!inst->retranslating && rr != LNV_ERR_NOT_FOUND && err_slot == NULL) {
            return rr;
        }
    }
    out_val->type = LNV_VALUE_STRING;
    out_val->u.str.ptr = key;
    out_val->u.str.len = strlen(key);
    return LNV_OK;
}

static LnvResult eval_static_for_param_(LnvLayoutInstance *inst, const LnvlSemaDoc *sd, uint32_t val_idx,
                                        uint8_t vtype, const LnvLayoutParamFrame_ *outer,
                                        const char *repeat_prefix, int32_t repeat_index,
                                        LnvNode ui_at, LnvPropId err_prop, LnvLayoutBindSlot_ *err_slot,
                                        uint32_t *steps, bool model_allowed,
                                        LnvValue *out_val, uint32_t *out_raw_idx)
{
    const LnvlSemaVal *sv = &sd->vals[val_idx];
    memset(out_val, 0, sizeof(*out_val));
    *out_raw_idx = UINT32_MAX;
    if (sv->kind == LNVL_VALP_ENUM || sv->kind == LNVL_VALP_FLAGS ||
        (sv->kind == LNVL_VALP_THEME_TOKEN && (vtype == LNVL_VTYPE_SHADOWS || vtype == LNVL_VTYPE_FILTERS))) {
        *out_raw_idx = val_idx;
        return LNV_OK;
    }
    if (sv->kind == LNVL_VALP_PARAM && outer != NULL && outer->raw_val_idxs != NULL &&
        sv->u.param_slot < outer->count && outer->raw_val_idxs[sv->u.param_slot] != UINT32_MAX) {
        *out_raw_idx = outer->raw_val_idxs[sv->u.param_slot];
        return LNV_OK;
    }
    if (sv->kind == LNVL_VALP_PARAM && (vtype == LNVL_VTYPE_ENUM || vtype == LNVL_VTYPE_FLAGS) && outer != NULL &&
        sv->u.param_slot < outer->count) {
        *out_val = outer->vals[sv->u.param_slot];   /* perhaps still a name: only the property at the end knows its names */
        return LNV_OK;
    }
    if (sv->kind == LNVL_VALP_TR) {
        return eval_tr_val_(inst, sd, sv, outer, repeat_prefix, repeat_index, ui_at, err_prop,
                            err_slot, steps, model_allowed, out_val);
    }
    {
        LnvResult er;
        inst->eval_depth++;
        er = rt_sema_val_to_ui_(inst, sd, sv, (LnvValueType)vtype, NULL, ui_at,
                                lnv_ui_effective_theme_(inst->ui, ui_at), outer,
                                &inst->tr_scratch, out_val);
        inst->eval_depth--;
        if (inst->destroying || inst->destroy_pending) return LNV_ERR_PRECONDITION;
        return er;
    }
}

/* Single evaluator for a component parameter (RFC-0044 §2.2 & §3): binding -> fallback -> default -> none.
 * Used by initial build, dynamic refresh, and retranslate. */
static LnvResult frame_eval_param_(LnvLayoutInstance *inst, LnvLayoutParamFrame_ *pf, uint32_t slot,
                                   LnvNode ui_at, LnvPropId err_prop, LnvLayoutBindSlot_ *err_slot,
                                   uint32_t *steps, bool model_allowed, bool is_refresh, bool *out_had_err)
{
    const LnvlSemaDoc *sd = pf->doc->sema;
    const LnvlSemaComp *comp = &sd->comps[pf->target_comp];
    const LnvlSemaCompParam *cp = &sd->comp_params[comp->param_start + slot];
    const LnvlSemaPropAssign *pa = comp_param_assign_(pf, slot);
    const char *pname = rt_doc_str_(pf->doc, cp->name_str);
    LnvValue nv;
    uint32_t nraw = UINT32_MAX;
    LnvResult er;

    memset(&nv, 0, sizeof(nv));

    if (pa != NULL && pa->is_bind && pa->val_or_bcod < sd->bcod_count) {
        const LnvlSemaBcod *bc = &sd->bcods[pa->val_or_bcod];
        bool skip_tier1 = (bc->mode == LNVL_BIND_MODE_ONETIME && inst->retranslating &&
                           slot < 64u && ((pf->onetime_fb_mask >> slot) & 1u) != 0u &&
                           (bc->param_mask & (pf->outer != NULL ? pf->outer->tr_mask : 0ull)) == 0ull);
        if (!skip_tier1) {
            LnvLayoutVmEvalEnv_ env;
            LnvLayoutBVal_ bv;
            memset(&env, 0, sizeof(env));
            env.doc = sd;
            env.model = model_allowed ? inst->model : NULL;
            env.repeat_prefix = pf->repeat_prefix;
            env.repeat_index = pf->repeat_index;
            env.param_vals = (pf->outer != NULL) ? pf->outer->vals : NULL;
            env.param_count = (pf->outer != NULL) ? pf->outer->count : 0u;
            env.steps = steps;
            inst->eval_depth++;
            er = lnv_layout_vm_eval_(&inst->vm, &env, bc, &bv);
            inst->eval_depth--;
            if (inst->destroying || inst->destroy_pending) return LNV_ERR_PRECONDITION;
            if (er == LNV_ERR_OUT_OF_MEMORY) return er;
            if (er == LNV_OK) {
                if (cp->vtype == LNVL_VTYPE_ENUM || cp->vtype == LNVL_VTYPE_FLAGS) {
                    if (bv.kind == LNV_BVAL_NULL_) {
                        er = LNV_ERR_NOT_FOUND;
                    } else if (bv.kind == LNV_BVAL_STRING_) {
                        er = lnv_layout_bval_to_ui_(&inst->vm, &bv, LNV_VALUE_STRING, NULL, &nv);
                    } else if (bv.kind == LNV_BVAL_INT64_ && bv.u.i64 >= 0 && bv.u.i64 <= (int64_t)UINT32_MAX) {
                        nv.type = (cp->vtype == LNVL_VTYPE_ENUM) ? LNV_VALUE_ENUM : LNV_VALUE_FLAGS;
                        nv.u.bits = (uint32_t)bv.u.i64;
                    } else {
                        er = LNV_ERR_INVALID_ARGUMENT;
                    }
                } else {
                    er = lnv_layout_bval_to_ui_(&inst->vm, &bv, (LnvValueType)cp->vtype, NULL, &nv);
                }
                if (er == LNV_ERR_OUT_OF_MEMORY) return er;
                if (er == LNV_OK && rt_has_nul_(&nv)) er = LNV_ERR_INVALID_DATA;
                if (er == LNV_OK) {
                    if (bc->mode == LNVL_BIND_MODE_ONETIME && slot < 64u) {
                        pf->onetime_fb_mask &= ~((uint64_t)1u << slot);
                    }
                    goto commit;
                }
            }
            if (er != LNV_ERR_NOT_FOUND) {
                char emsg[224];
                snprintf(emsg, sizeof(emsg), "parameter '%s': %s", pname,
                         inst->vm.err_msg[0] != '\0' ? inst->vm.err_msg : "binding evaluation or conversion error");
                if (out_had_err != NULL) *out_had_err = true;
                if (err_slot != NULL) {
                    rt_notify_eval_error_(inst, err_slot, er, emsg);
                } else if (inst->on_eval_error != NULL) {
                    inst->on_eval_error(inst->eval_error_user, ui_at, err_prop, er, emsg);
                }
                if (inst->destroying || inst->destroy_pending) return LNV_ERR_PRECONDITION;
            }
            if (bc->mode == LNVL_BIND_MODE_ONETIME && slot < 64u) {
                pf->onetime_fb_mask |= ((uint64_t)1u << slot);
            }
        }
        /* Tier 2: binding fallback in caller environment. */
        if (bc->has_fallback && bc->fallback_val_idx < sd->val_count) {
            er = eval_static_for_param_(inst, sd, bc->fallback_val_idx, cp->vtype, pf->outer,
                                        pf->repeat_prefix, pf->repeat_index, ui_at, err_prop, err_slot,
                                        steps, model_allowed, &nv, &nraw);
            if (er == LNV_ERR_OUT_OF_MEMORY || er == LNV_ERR_PRECONDITION) return er;
            if (er == LNV_OK && (nv.type != LNV_VALUE_NONE || nraw != UINT32_MAX)) goto commit;
        }
    } else if (pa != NULL && !pa->is_bind && pa->val_or_bcod < sd->val_count) {
        er = eval_static_for_param_(inst, sd, pa->val_or_bcod, cp->vtype, pf->outer,
                                    pf->repeat_prefix, pf->repeat_index, ui_at, err_prop, err_slot,
                                    steps, model_allowed, &nv, &nraw);
        if (er == LNV_ERR_OUT_OF_MEMORY || er == LNV_ERR_PRECONDITION) return er;
        if (er == LNV_OK && (nv.type != LNV_VALUE_NONE || nraw != UINT32_MAX)) goto commit;
        if (er != LNV_OK && er != LNV_ERR_NOT_FOUND) {
            if (!is_refresh && !inst->retranslating) return er;
            if (inst->retranslating) return LNV_OK;
        }
        if (inst->retranslating && sd->vals[pa->val_or_bcod].kind == LNVL_VALP_TR && er == LNV_ERR_NOT_FOUND) {
            return LNV_OK;
        }
    }

    /* Tier 3: parameter declaration default (evaluated in callee definition scope). */
    if (cp->has_default && cp->default_val_idx < sd->val_count) {
        er = eval_static_for_param_(inst, sd, cp->default_val_idx, cp->vtype, NULL, NULL, -1,
                                    ui_at, err_prop, err_slot, steps, model_allowed, &nv, &nraw);
        if (er == LNV_ERR_OUT_OF_MEMORY || er == LNV_ERR_PRECONDITION) return er;
        if (er == LNV_OK && (nv.type != LNV_VALUE_NONE || nraw != UINT32_MAX)) goto commit;
        if (er != LNV_OK && er != LNV_ERR_NOT_FOUND && !is_refresh && !inst->retranslating) return er;
        if (inst->retranslating && sd->vals[cp->default_val_idx].kind == LNVL_VALP_TR && er == LNV_ERR_NOT_FOUND) {
            return LNV_OK;
        }
    }

    /* Tier 4: none. */
    memset(&nv, 0, sizeof(nv));
    nraw = UINT32_MAX;
commit:
    return frame_commit_val_(inst->alloc, pf, slot, &nv, nraw);
}

static LnvResult frame_refresh_(LnvLayoutInstance *inst, LnvLayoutParamFrame_ *pf, uint64_t mask,
                                LnvNode ui_at, LnvPropId err_prop, LnvLayoutBindSlot_ *err_slot,
                                uint32_t *steps, bool model_allowed, uint32_t depth, bool *out_had_err)
{
    uint64_t outer_mask = 0ull;
    uint32_t i;
    LnvResult r;
    if (pf == NULL) return LNV_OK;
    mask &= pf->dynamic;
    if (mask == 0ull) return LNV_OK;
    if (depth >= LNVL_MAX_NESTING_DEPTH) {
        snprintf(inst->vm.err_msg, sizeof(inst->vm.err_msg), "component parameter nesting exceeded %u",
                 (unsigned)LNVL_MAX_NESTING_DEPTH);
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    if (pf->outer != NULL && pf->outer->dynamic != 0ull) {
        for (i = 0u; i < pf->count && i < 64u; ++i) {
            if (((mask >> i) & 1u) != 0u) outer_mask |= frame_slot_outer_mask_(pf, i);
        }
        if (outer_mask != 0ull) {
            r = frame_refresh_(inst, pf->outer, outer_mask, ui_at, err_prop, err_slot,
                               steps, model_allowed, depth + 1u, out_had_err);
            if (r != LNV_OK) return r;
        }
    }
    for (i = 0u; i < pf->count && i < 64u; ++i) {
        if (((mask >> i) & 1u) == 0u) continue;
        r = frame_eval_param_(inst, pf, i, ui_at, err_prop, err_slot, steps, model_allowed, true, out_had_err);
        if (r != LNV_OK) return r;
    }
    return LNV_OK;
}

static uint32_t inst_node_depth_(const LnvLayoutInstNode_ *in);

/* Build an InstScope_ from an outer scope (or empty root scope if outer == NULL). */
static void inst_scope_from_outer_(InstScope_ *out, const InstScope_ *outer, uint32_t depth_delta)
{
    memset(out, 0, sizeof(*out));
    if (outer != NULL) {
        *out = *outer;
        out->id_override = NULL;
        out->depth = outer->depth + depth_delta;
    } else {
        out->repeat_index = -1;
    }
}

/* Reconstruct an InstScope_ from an instantiated node. */
static void inst_scope_from_node_(InstScope_ *out, const LnvLayoutInstNode_ *in, uint32_t depth_delta)
{
    memset(out, 0, sizeof(*out));
    out->repeat_prefix = in->repeat_prefix;
    out->repeat_index = in->repeat_index;
    out->frame = in->scope_frame;
    out->id_override = in->id_override;
    out->depth = inst_node_depth_(in) + depth_delta;
}

static void inst_node_save_scope_(LnvLayoutInstNode_ *in, const InstScope_ *scope)
{
    in->repeat_prefix = scope->repeat_prefix;
    in->repeat_index = scope->repeat_index;
    in->scope_frame = scope->frame;
}

/* LNV_OK, or LNV_ERR_NOT_FOUND, which keeps the value that the property has, after on_eval_error. */
static LnvResult slot_accept_value_(LnvLayoutInstance *inst, LnvLayoutBindSlot_ *slot, const LnvValue *val)
{
    if (rt_bound_value_ok_(inst->ui, slot->ui_node, slot->prop_id, val)) {
        slot->last_eval_err = LNV_OK;
        return LNV_OK;
    }
    rt_notify_eval_error_(inst, slot, LNV_ERR_INVALID_ARGUMENT, rt_bad_text_msg_(slot->prop_id));
    return LNV_ERR_NOT_FOUND;
}

static LnvResult eval_slot_prop_or_tr_(LnvLayoutInstance *inst, LnvLayoutBindSlot_ *slot, LnvValue *out_val)
{
    LnvLayoutVmEvalEnv_ env;
    LnvLayoutParamFrame_ *pf = (slot->owner != NULL) ? slot->owner->scope_frame : NULL;
    bool model_ok = (slot->bound_model_gen == inst->model_gen);
    uint32_t steps = 0u;
    bool had_param_err = false;
    LnvResult r;

    r = frame_refresh_(inst, pf, slot_param_mask_(slot), slot->ui_node, slot->prop_id, slot,
                       &steps, model_ok, 0u, &had_param_err);
    if (inst->destroying || inst->destroy_pending) return LNV_ERR_NOT_FOUND;
    if (r == LNV_ERR_OUT_OF_MEMORY) return r;
    if (r != LNV_OK) {
        rt_notify_eval_error_(inst, slot, r, inst->vm.err_msg);
        if (inst->destroying || inst->destroy_pending) return LNV_ERR_NOT_FOUND;
        return LNV_ERR_NOT_FOUND;
    }

    if (slot->kind == LNV_LAYOUT_BIND_KIND_PARAM) {
        const LnvlSemaVal *sv = &slot->doc->sema->vals[slot->bcod_or_val_idx];
        LnvResult er = rt_sema_val_to_ui_(inst, slot->doc->sema, sv, slot->prop_info.type, &slot->prop_info,
                                          slot->ui_node, lnv_ui_effective_theme_(inst->ui, slot->ui_node),
                                          pf, &inst->tr_scratch, out_val);
        if (inst->destroying || inst->destroy_pending) return LNV_ERR_NOT_FOUND;
        if (er == LNV_ERR_OUT_OF_MEMORY) return er;
        if (er != LNV_OK) {
            if (er != LNV_ERR_NOT_FOUND) {
                rt_notify_eval_error_(inst, slot, er, "invalid parameter value for property");
            }
            return LNV_ERR_NOT_FOUND;
        }
        if (out_val->type == LNV_VALUE_NONE) return LNV_ERR_NOT_FOUND;
        if (rt_bound_value_ok_(inst->ui, slot->ui_node, slot->prop_id, out_val)) {
            if (!had_param_err) slot->last_eval_err = LNV_OK;
            return LNV_OK;
        }
        rt_notify_eval_error_(inst, slot, LNV_ERR_INVALID_ARGUMENT, rt_bad_text_msg_(slot->prop_id));
        return LNV_ERR_NOT_FOUND;
    }

    if (slot->kind == LNV_LAYOUT_BIND_KIND_TR) {
        const LnvlSemaVal *sv = &slot->doc->sema->vals[slot->bcod_or_val_idx];
        LnvResult er = eval_tr_val_(inst, slot->doc->sema, sv, pf,
                                    slot->owner != NULL ? slot->owner->repeat_prefix : NULL,
                                    slot->owner != NULL ? slot->owner->repeat_index : -1,
                                    slot->ui_node, slot->prop_id, slot, &steps, model_ok, out_val);
        if (inst->destroying || inst->destroy_pending) return LNV_ERR_NOT_FOUND;
        if (er == LNV_ERR_OUT_OF_MEMORY) return er;
        if (er != LNV_OK) return LNV_ERR_NOT_FOUND;
        return slot_accept_value_(inst, slot, out_val);
    }

    memset(&env, 0, sizeof(env));
    env.doc = slot->doc->sema;
    /* Only query inst->model when this slot is subscribed to the current model generation;
     * a slot whose subscribe failed falls through to its fallback cleanly via LNV_SOURCE_BINDING. */
    env.model = model_ok ? inst->model : NULL;
    env.repeat_prefix = (slot->owner != NULL) ? slot->owner->repeat_prefix : NULL;
    env.repeat_index = (slot->owner != NULL) ? slot->owner->repeat_index : -1;
    env.param_vals = (pf != NULL) ? pf->vals : NULL;
    env.param_count = (pf != NULL) ? pf->count : 0u;
    env.steps = &steps;

    {
        const LnvlSemaBcod *bc = &slot->doc->sema->bcods[slot->bcod_or_val_idx];
        LnvLayoutBVal_ bv;
        LnvResult er = lnv_layout_vm_eval_(&inst->vm, &env, bc, &bv);
        if (inst->destroying || inst->destroy_pending) return LNV_ERR_NOT_FOUND;
        if (er == LNV_OK) {
            er = lnv_layout_bval_to_ui_(&inst->vm, &bv, slot->prop_info.type, &slot->prop_info, out_val);
            if (er == LNV_OK) {
                if (rt_bound_value_ok_(inst->ui, slot->ui_node, slot->prop_id, out_val)) {
                    if (!had_param_err) slot->last_eval_err = LNV_OK;
                    return LNV_OK;
                }
                rt_notify_eval_error_(inst, slot, LNV_ERR_INVALID_ARGUMENT, rt_bad_text_msg_(slot->prop_id));
                if (inst->destroying || inst->destroy_pending) return LNV_ERR_NOT_FOUND;
                er = LNV_ERR_NOT_FOUND;
            }
        }
        if (er == LNV_ERR_OUT_OF_MEMORY) return er; /* that says nothing about the value, so no fallback */
        if (er != LNV_ERR_NOT_FOUND) {
            rt_notify_eval_error_(inst, slot, er, inst->vm.err_msg);
            if (inst->destroying || inst->destroy_pending) return LNV_ERR_NOT_FOUND;
        }
        if (bc->has_fallback && bc->fallback_val_idx < slot->doc->sema->val_count) {
            const LnvlSemaVal *fsv = &slot->doc->sema->vals[bc->fallback_val_idx];
            LnvResult fr = (fsv->kind == LNVL_VALP_TR && tr_val_has_bind_arg_(slot->doc->sema, fsv))
                ? eval_tr_val_(inst, slot->doc->sema, fsv, pf, env.repeat_prefix, env.repeat_index,
                               slot->ui_node, slot->prop_id, slot, &steps, model_ok, out_val)
                : rt_sema_val_to_ui_(inst, slot->doc->sema, fsv,
                                     slot->prop_info.type, &slot->prop_info, slot->ui_node,
                                     lnv_ui_effective_theme_(inst->ui, slot->ui_node),
                                     pf, &inst->tr_scratch, out_val);
            if (inst->destroying || inst->destroy_pending) return LNV_ERR_NOT_FOUND;
            if (fr == LNV_ERR_OUT_OF_MEMORY) return fr;
            if (inst->retranslating && fr == LNV_OK && rt_has_nul_(out_val)) fr = LNV_ERR_INVALID_DATA;
            if (inst->retranslating && fr != LNV_OK && fr != LNV_ERR_NOT_FOUND) {
                layout_emit_prop_diag_(inst, slot->ui_node, slot->prop_id, fr, LNV_LAYOUT_TR_FAILED_MSG_);
            }
            if (fr == LNV_OK && out_val->type != LNV_VALUE_NONE &&
                rt_bound_value_ok_(inst->ui, slot->ui_node, slot->prop_id, out_val)) {
                return LNV_OK;
            }
        }
        /* Returning LNV_ERR_NOT_FOUND tells ui_binding.c to keep the previous property value untouched! */
        return LNV_ERR_NOT_FOUND;
    }
}

static void prop_sync_push_(LnvLayoutInstance *inst, LnvLayoutBindSlot_ *s)
{
    if (inst == NULL || s == NULL || !s->alive || s->prop_sync_queued ||
        inst->destroying || inst->destroy_pending) {
        return;
    }
    s->prop_sync_prev = inst->prop_sync_tail;
    s->prop_sync_next = NULL;
    if (inst->prop_sync_tail != NULL) inst->prop_sync_tail->prop_sync_next = s;
    else inst->prop_sync_head = s;
    inst->prop_sync_tail = s;
    s->prop_sync_queued = true;
}

static LnvLayoutBindSlot_ *prop_sync_pop_(LnvLayoutInstance *inst)
{
    LnvLayoutBindSlot_ *s = inst->prop_sync_head;
    if (s == NULL) return NULL;
    inst->prop_sync_head = s->prop_sync_next;
    if (inst->prop_sync_head != NULL) inst->prop_sync_head->prop_sync_prev = NULL;
    else inst->prop_sync_tail = NULL;
    s->prop_sync_prev = NULL;
    s->prop_sync_next = NULL;
    s->prop_sync_queued = false;
    return s;
}

static void prop_sync_remove_(LnvLayoutInstance *inst, LnvLayoutBindSlot_ *s)
{
    if (inst == NULL || s == NULL || !s->prop_sync_queued) return;
    if (s->prop_sync_prev != NULL) s->prop_sync_prev->prop_sync_next = s->prop_sync_next;
    else inst->prop_sync_head = s->prop_sync_next;
    if (s->prop_sync_next != NULL) s->prop_sync_next->prop_sync_prev = s->prop_sync_prev;
    else inst->prop_sync_tail = s->prop_sync_prev;
    s->prop_sync_prev = NULL;
    s->prop_sync_next = NULL;
    s->prop_sync_queued = false;
}

static void prop_sync_clear_(LnvLayoutInstance *inst)
{
    while (inst->prop_sync_head != NULL) (void)prop_sync_pop_(inst);
}

static void sync_queue_drain_(LnvLayoutInstance *inst);

static LnvResult proxy_model_get_(LnvModel *model, const char *path, LnvValue *out_value)
{
    LnvLayoutInstance *inst = (LnvLayoutInstance *)((char *)model - offsetof(LnvLayoutInstance, proxy_model));
    uint32_t sid = parse_proxy_slot_id_(path);
    LnvLayoutBindSlot_ *slot;
    bool own_sync;
    LnvResult r;
    if (inst->destroying || inst->destroy_pending) return LNV_ERR_NOT_FOUND;
    if (sid >= inst->bind_slot_count) return LNV_ERR_NOT_FOUND;
    slot = inst->bind_slots[sid];
    if (slot == NULL || !slot->alive) return LNV_ERR_NOT_FOUND;
    own_sync = !inst->struct_sync_active;
    if (own_sync) inst->struct_sync_active = true;
    inst->busy_depth++;
    inst->eval_depth++;
    r = eval_slot_prop_or_tr_(inst, slot, out_value);
    inst->eval_depth--;
    if (inst->destroying || inst->destroy_pending) {
        if (out_value != NULL) memset(out_value, 0, sizeof(*out_value));
        r = LNV_ERR_NOT_FOUND;
    }
    if (own_sync) {
        if (!inst->destroying && !inst->destroy_pending &&
            (inst->sync_head != NULL || inst->prop_sync_head != NULL)) {
            if (r == LNV_OK && out_value != NULL && out_value->type == LNV_VALUE_STRING) {
                lnv_strbuf_clear(&inst->proxy_ret_buf);
                if (out_value->u.str.len > 0u) {
                    if (lnv_strbuf_append(&inst->proxy_ret_buf,
                                          lnv_str_make(out_value->u.str.ptr, out_value->u.str.len)) == LNV_OK) {
                        out_value->u.str.ptr = lnv_strbuf_cstr(&inst->proxy_ret_buf);
                    } else {
                        r = LNV_ERR_OUT_OF_MEMORY;
                    }
                } else {
                    out_value->u.str.ptr = "";
                }
            } else if (r == LNV_OK && out_value != NULL && out_value->type == LNV_VALUE_BRUSH &&
                       out_value->u.brush.stops != NULL && out_value->u.brush.stop_count > 0u) {
                uint32_t sc = out_value->u.brush.stop_count;
                if (sc > LNVL_SEMA_MAX_GRAD_STOPS) sc = LNVL_SEMA_MAX_GRAD_STOPS;
                out_value->u.brush.stop_count = sc;
                memcpy(inst->proxy_ret_stops, out_value->u.brush.stops, stops_bytes_(&out_value->u.brush));
                out_value->u.brush.stops = &inst->proxy_ret_stops[0].stop;
            } else if (r == LNV_OK && out_value != NULL && out_value->type == LNV_VALUE_TRACKS &&
                       out_value->u.tracks.items != NULL && out_value->u.tracks.count > 0u) {
                uint32_t tc = out_value->u.tracks.count;
                if (tc > LNVL_SEMA_MAX_TRACKS) tc = LNVL_SEMA_MAX_TRACKS;
                memcpy(inst->proxy_ret_tracks, out_value->u.tracks.items, (size_t)tc * sizeof(LnvGridTrack));
                out_value->u.tracks.items = inst->proxy_ret_tracks;
                out_value->u.tracks.count = tc;
            }
            sync_queue_drain_(inst);
            if (inst->destroying || inst->destroy_pending ||
                sid >= inst->bind_slot_count || inst->bind_slots[sid] != slot || !slot->alive) {
                if (out_value != NULL) memset(out_value, 0, sizeof(*out_value));
                r = LNV_ERR_NOT_FOUND;
            }
        }
        inst->struct_sync_active = false;
    }
    inst_leave_busy_(inst);
    return r;
}

static LnvResult proxy_model_subscribe_(LnvModel *model, const char *path, LnvModelChangedFn fn, void *user,
                                        uint64_t *out_token)
{
    LnvLayoutInstance *inst = (LnvLayoutInstance *)((char *)model - offsetof(LnvLayoutInstance, proxy_model));
    uint32_t sid = parse_proxy_slot_id_(path);
    if (sid >= inst->bind_slot_count || inst->bind_slots[sid] == NULL) return LNV_ERR_INVALID_ARGUMENT;
    inst->bind_slots[sid]->ui_cb = fn;
    inst->bind_slots[sid]->ui_cb_user = user;
    if (out_token != NULL) *out_token = (uint64_t)sid + 1u;
    return LNV_OK;
}

static void proxy_model_unsubscribe_(LnvModel *model, uint64_t token)
{
    LnvLayoutInstance *inst = (LnvLayoutInstance *)((char *)model - offsetof(LnvLayoutInstance, proxy_model));
    if (token == 0u) return;
    {
        uint32_t sid = (uint32_t)(token - 1u);
        if (sid < inst->bind_slot_count && inst->bind_slots[sid] != NULL) {
            inst->bind_slots[sid]->ui_cb = NULL;
            inst->bind_slots[sid]->ui_cb_user = NULL;
        }
    }
}

static LnvResult proxy_model_set_(LnvModel *model, const char *path, const LnvValue *value)
{
    LnvLayoutInstance *inst = (LnvLayoutInstance *)((char *)model - offsetof(LnvLayoutInstance, proxy_model));
    uint32_t sid = parse_proxy_slot_id_(path);
    LnvLayoutBindSlot_ *slot;
    const LnvlSemaVal *sv;
    const LnvLayoutParamFrame_ *tpf = NULL;
    const char *raw_path = NULL;
    uint8_t tvtype = 0u;
    char pbuf[LNVL_BIND_MAX_PATH_BYTES + 16u];
    LnvValue wval;
    LnvResult r;
    if (value == NULL || inst->destroying || inst->destroy_pending) return LNV_ERR_PRECONDITION;
    if (sid >= inst->bind_slot_count) return LNV_ERR_NOT_FOUND;
    slot = inst->bind_slots[sid];
    if (slot == NULL || !slot->alive || slot->kind != LNV_LAYOUT_BIND_KIND_PARAM || slot->owner == NULL) {
        return LNV_ERR_UNSUPPORTED;
    }
    sv = &slot->doc->sema->vals[slot->bcod_or_val_idx];
    if (sv->kind != LNVL_VALP_PARAM ||
        !param_twoway_target_(slot->owner->scope_frame, sv->u.param_slot, &tpf, &raw_path, &tvtype)) {
        return LNV_ERR_UNSUPPORTED;
    }
    if (inst->model == NULL || inst->model->vtbl == NULL || inst->model->vtbl->set == NULL) {
        return LNV_ERR_UNSUPPORTED;
    }
    r = path_join_(pbuf, sizeof(pbuf), raw_path, tpf->repeat_prefix, NULL, NULL);
    if (r != LNV_OK) return r;
    wval = *value;
    if (tvtype == LNVL_VTYPE_FLOAT && wval.type == LNV_VALUE_INT32) {
        wval.type = LNV_VALUE_FLOAT;
        wval.u.f = (float)value->u.i;
    } else if (tvtype == LNVL_VTYPE_INT32 && wval.type == LNV_VALUE_FLOAT) {
        int32_t iv = 0;
        r = lnv_layout_f32_to_i32_checked_(value->u.f, &iv);
        if (r != LNV_OK) return r;
        wval.type = LNV_VALUE_INT32;
        wval.u.i = iv;
    }
    inst->busy_depth++;
    r = inst->model->vtbl->set(inst->model, pbuf, &wval);
    inst_leave_busy_(inst);
    return r;
}

static const LnvModelVtbl k_proxy_model_vtbl_ = {
    (uint32_t)sizeof(LnvModelVtbl),
    proxy_model_get_,
    proxy_model_set_,
    proxy_model_subscribe_,
    proxy_model_unsubscribe_
};

#define LNVL_STRUCT_SYNC_MAX_STEPS 4096u

static void sync_queue_remove_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *node)
{
    if (inst == NULL || node == NULL || !node->sync_queued) return;
    if (node->sync_prev != NULL) node->sync_prev->sync_next = node->sync_next;
    else if (node->sync_waits) inst->wait_head = node->sync_next;
    else inst->sync_head = node->sync_next;
    if (node->sync_next != NULL) node->sync_next->sync_prev = node->sync_prev;
    else if (node->sync_waits) inst->wait_tail = node->sync_prev;
    else inst->sync_tail = node->sync_prev;
    node->sync_prev = NULL;
    node->sync_next = NULL;
    node->sync_queued = false;
    node->sync_waits = false;
}

static void sync_queue_push_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *node)
{
    if (inst == NULL || node == NULL || inst->destroying || inst->destroy_pending) return;
    if (node->sync_queued && !node->sync_waits) return;
    sync_queue_remove_(inst, node); /* its own part of the model has changed: that is worth another try now */
    node->sync_prev = inst->sync_tail;
    node->sync_next = NULL;
    if (inst->sync_tail != NULL) inst->sync_tail->sync_next = node;
    else inst->sync_head = node;
    inst->sync_tail = node;
    node->sync_queued = true;
}

/* `node` is in no queue. What waits is tried once in each update, however often the model changes until then. */
static void sync_wait_push_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *node)
{
    node->sync_prev = inst->wait_tail;
    node->sync_next = NULL;
    if (inst->wait_tail != NULL) inst->wait_tail->sync_next = node;
    else inst->wait_head = node;
    inst->wait_tail = node;
    node->sync_queued = true;
    node->sync_waits = true;
}

static LnvLayoutInstNode_ *sync_queue_pop_(LnvLayoutInstance *inst)
{
    LnvLayoutInstNode_ *node = inst->sync_head;
    if (node == NULL) return NULL;
    inst->sync_head = node->sync_next;
    if (inst->sync_head != NULL) inst->sync_head->sync_prev = NULL;
    else inst->sync_tail = NULL;
    node->sync_prev = NULL;
    node->sync_next = NULL;
    node->sync_queued = false;
    return node;
}

static void sync_queue_clear_(LnvLayoutInstance *inst)
{
    while (inst->sync_head != NULL) {
        (void)sync_queue_pop_(inst);
    }
    while (inst->wait_head != NULL) sync_queue_remove_(inst, inst->wait_head);
}

/* `known`: so many are in the queue already, which does not mean that the model goes round in circles. */
static void sync_queue_drain_n_(LnvLayoutInstance *inst, uint32_t known)
{
    uint32_t steps = 0u;
    bool warned_cap = false;
    while ((inst->sync_head != NULL || (inst->prop_sync_head != NULL && inst->eval_depth == 0u)) &&
           !inst->destroying && !inst->destroy_pending) {
        /* Property-sync callbacks only mark dirty / forward to UI; never count them against
         * the structural when/Repeat cycle cap (PR #373 #6). */
        if (inst->prop_sync_head != NULL && inst->eval_depth == 0u) {
            LnvLayoutBindSlot_ *ps = prop_sync_pop_(inst);
            if (ps != NULL && ps->alive && ps->ui_cb != NULL) {
                ps->ui_cb(ps->ui_cb_user, ps->proxy_path);
            }
            continue;
        }
        if (inst->sync_head != NULL) {
            if (lnv_ui_late_if_read_only_(inst->ui, &inst->late)) break; /* the model was changed where the UI only reads */
            if (steps >= LNVL_STRUCT_SYNC_MAX_STEPS + known) {
                if (!warned_cap) {
                    const char *doc_name = (inst->doc != NULL && inst->doc->source_name != NULL &&
                                            inst->doc->source_name[0] != '\0')
                                               ? inst->doc->source_name
                                               : "<memory>";
                    lnv_log_write(lnv_context_log_sink(inst->ctx), LNV_LOG_WARN, "layout", NULL, 0,
                                  "structural sync queue reached %u steps in '%s'; deferring remaining updates",
                                  (unsigned)LNVL_STRUCT_SYNC_MAX_STEPS, doc_name);
                    warned_cap = true;
                }
                break;
            }
            {
                LnvLayoutInstNode_ *node = sync_queue_pop_(inst);
                LnvResult sr = LNV_OK;
                bool told;
                steps++;
                if (node->kind == LNV_LAYOUT_INST_KIND_WHEN) {
                    sr = when_sync_(inst, node);
                } else if (node->kind == LNV_LAYOUT_INST_KIND_REPEAT) {
                    sr = repeat_sync_(inst, node);
                } else if (node->kind == LNV_LAYOUT_INST_KIND_WIDGET) {
                    sr = style_sync_(inst, node);
                }
                if (inst->destroying || inst->destroy_pending) break;
                told = node->sync_told;
                node->sync_told = sr == LNV_ERR_OUT_OF_MEMORY || (sr != LNV_OK && node->rebind_pending);
                if (node->sync_told || node->rebind_pending) { /* what is there stays until memory / subscribe succeeds */
                    sync_queue_remove_(inst, node); /* it has changed again meanwhile */
                    sync_wait_push_(inst, node);
                }
                if (sr != LNV_OK && !(told && node->sync_told)) {
                    lnv_log_write(lnv_context_log_sink(inst->ctx), LNV_LOG_WARN, "layout", NULL, 0,
                                  "deferred structural sync failed (%d)", (int)sr);
                    if (inst->on_eval_error != NULL) {
                        LnvNode en = inst_enclosing_ui_parent_(inst, node);
                        inst->on_eval_error(inst->eval_error_user, en, 0u, sr,
                                            inst->vm.err_msg[0] != '\0' ? inst->vm.err_msg : "structural sync failed");
                    }
                }
            }
        }
    }
    if (inst->wait_head != NULL && !inst->destroying && !inst->destroy_pending) lnv_ui_late_(inst->ui, &inst->late);
}

static void sync_queue_drain_(LnvLayoutInstance *inst)
{
    sync_queue_drain_n_(inst, 0u);
}

static void inst_run_late_(void *user)
{
    LnvLayoutInstance *inst = (LnvLayoutInstance *)user;
    if (!inst->destroy_pending) {
        LnvLayoutInstNode_ *node;
        uint32_t known = 0u, i;
        if (inst->struct_sync_active) { /* whoever is at it goes on with the queue */
            if (inst->inputs_again) lnv_ui_late_(inst->ui, &inst->late);
            return;
        }
        while (inst->wait_head != NULL && !inst->destroying) sync_queue_push_(inst, inst->wait_head);
        for (node = inst->sync_head; node != NULL; node = node->sync_next) known++;
        inst->struct_sync_active = true;
        inst->busy_depth++;
        if (inst->inputs_again) {
            inst->inputs_again = false;
            for (i = 0u; i < inst->bind_slot_count && !inst->destroying; ++i) {
                LnvLayoutBindSlot_ *s = inst->bind_slots[i];
                if (s == NULL || !s->machine_again) continue;
                s->machine_again = false;
                s->ui_cb(s->ui_cb_user, s->proxy_path);
            }
        }
        sync_queue_drain_n_(inst, known);
        inst->struct_sync_active = false;
        inst_leave_busy_(inst);
    } else if (inst->busy_depth == 0u) {
        inst->destroy_pending = false;
        lnv_layout_instance_destroy(inst);
    }
}

static void dep_model_changed_cb_(void *user, const char *changed_path)
{
    LnvLayoutBindSlot_ *slot = (LnvLayoutBindSlot_ *)user;
    LnvLayoutInstance *inst;
    LNV_UNUSED(changed_path);
    if (slot == NULL || !slot->alive || slot->inst == NULL || slot->inst->destroying ||
        slot->inst->destroy_pending) {
        return;
    }
    inst = slot->inst;
    if (slot->kind == LNV_LAYOUT_BIND_KIND_PROP || slot->kind == LNV_LAYOUT_BIND_KIND_TR ||
        slot->kind == LNV_LAYOUT_BIND_KIND_PARAM) {
        bool own_sync = !inst->struct_sync_active;
        if (slot->ui_cb == NULL) return;
        if (inst->eval_depth > 0u) {
            prop_sync_push_(inst, slot);
            return;
        }
        if (own_sync) inst->struct_sync_active = true;
        inst->busy_depth++;
        slot->ui_cb(slot->ui_cb_user, slot->proxy_path);
        if (own_sync) {
            sync_queue_drain_(inst);
            inst->struct_sync_active = false;
        }
        inst_leave_busy_(inst);
        return;
    }
    if ((slot->kind == LNV_LAYOUT_BIND_KIND_WHEN || slot->kind == LNV_LAYOUT_BIND_KIND_REPEAT ||
         slot->kind == LNV_LAYOUT_BIND_KIND_STYLE) &&
        slot->owner != NULL) {
        sync_queue_push_(inst, slot->owner);
        if (inst->struct_sync_active) return;
        inst->struct_sync_active = true;
        inst->busy_depth++;
        sync_queue_drain_(inst);
        inst->struct_sync_active = false;
        inst_leave_busy_(inst);
    }
}

/* Type-coercing converter for TWO_WAY bindings (e.g. INT32 <-> FLOAT). */
static LnvResult twoway_convert_cb_(void *user, const LnvValue *in, LnvValue *out, bool to_model)
{
    LnvLayoutBindSlot_ *slot = (LnvLayoutBindSlot_ *)user;
    LNV_UNUSED(to_model);
    if (in == NULL || out == NULL || slot == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (slot->inst != NULL && (slot->inst->destroying || slot->inst->destroy_pending)) {
        return LNV_ERR_PRECONDITION;
    }
    if (!to_model && in->type != slot->prop_info.type) {
        if (slot->prop_info.type == LNV_VALUE_FLOAT && in->type == LNV_VALUE_INT32) {
            out->type = LNV_VALUE_FLOAT;
            out->u.f = (float)in->u.i;
            return LNV_OK;
        }
        if (slot->prop_info.type == LNV_VALUE_INT32 && in->type == LNV_VALUE_FLOAT) {
            int32_t iv = 0;
            LnvResult cr = lnv_layout_f32_to_i32_checked_(in->u.f, &iv);
            if (cr != LNV_OK) return cr;
            out->type = LNV_VALUE_INT32;
            out->u.i = iv;
            return LNV_OK;
        }
    }
    if (!to_model && slot->inst != NULL) {
        /* on_eval_error may destroy the instance, so not before this has returned. */
        LnvLayoutInstance *inst = slot->inst;
        LnvResult ar;
        inst->busy_depth++;
        ar = slot_accept_value_(inst, slot, in);
        inst_leave_busy_(inst);
        if (ar != LNV_OK) return ar;
    }
    *out = *in;
    return LNV_OK;
}

static LnvResult bind_slot_prepare_raw_(LnvLayoutInstance *inst, LnvLayoutBindSlot_ **out_slot)
{
    LnvLayoutBindSlot_ *s = (LnvLayoutBindSlot_ *)lnv_alloc(inst->alloc, sizeof(*s), LNV_ALIGNOF(LnvLayoutBindSlot_));
    if (s == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(s, 0, sizeof(*s));
    s->inst = inst;
    s->slot_id = UINT32_MAX;
    s->machine_input = UINT32_MAX;
    *out_slot = s;
    return LNV_OK;
}

static LnvResult bind_slots_ensure_cap_(LnvLayoutInstance *inst, uint32_t extra_needed)
{
    size_t required = 0u;
    size_t ncap = 0u;
    size_t alloc_bytes = 0u;
    LnvLayoutBindSlot_ **na;
    if (extra_needed == 0u) return LNV_OK;
    if (lnv_add_overflow_size((size_t)inst->bind_slot_count, (size_t)extra_needed, &required)) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    if (required <= (size_t)inst->bind_slot_cap) return LNV_OK;
    ncap = (inst->bind_slot_cap == 0u) ? 16u : (size_t)inst->bind_slot_cap * 2u;
    while (ncap < required) {
        size_t doubled = 0u;
        if (lnv_mul_overflow_size(ncap, 2u, &doubled)) {
            ncap = required;
            break;
        }
        ncap = doubled;
    }
    if (ncap > (size_t)UINT32_MAX ||
        lnv_mul_overflow_size(ncap, sizeof(*na), &alloc_bytes)) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    na = (LnvLayoutBindSlot_ **)lnv_alloc(inst->alloc, alloc_bytes, LNV_ALIGNOF(LnvLayoutBindSlot_ *));
    if (na == NULL) return LNV_ERR_OUT_OF_MEMORY;
    if (inst->bind_slot_count > 0u) {
        memcpy(na, inst->bind_slots, (size_t)inst->bind_slot_count * sizeof(*na));
    }
    if (inst->bind_slots != NULL) {
        lnv_free(inst->alloc, inst->bind_slots, (size_t)inst->bind_slot_cap * sizeof(*na),
                 LNV_ALIGNOF(LnvLayoutBindSlot_ *));
    }
    inst->bind_slots = na;
    inst->bind_slot_cap = (uint32_t)ncap;
    return LNV_OK;
}

static void bind_slot_assign_id_(LnvLayoutInstance *inst, LnvLayoutBindSlot_ *s)
{
    uint32_t sid;
    if (inst->free_slot_count > 0u) {
        sid = inst->free_slots[--inst->free_slot_count];
    } else {
        sid = inst->bind_slot_count++;
    }
    inst->bind_slots[sid] = s;
    s->slot_id = sid;
    s->alive = true;
    snprintf(s->proxy_path, sizeof(s->proxy_path), "b_%u", (unsigned)sid);
}

static LnvResult bind_slot_alloc_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *owner, LnvLayoutBindSlot_ **out_slot)
{
    LnvLayoutBindSlot_ *s = NULL;
    LnvResult r = bind_slot_prepare_raw_(inst, &s);
    if (r != LNV_OK) return r;
    if (inst->free_slot_count == 0u) {
        r = bind_slots_ensure_cap_(inst, 1u);
        if (r != LNV_OK) {
            lnv_free(inst->alloc, s, sizeof(*s), LNV_ALIGNOF(LnvLayoutBindSlot_));
            return r;
        }
    }
    bind_slot_assign_id_(inst, s);
    s->owner = owner;
    if (owner != NULL) {
        s->next_owner = owner->first_bind;
        owner->first_bind = s;
    }
    *out_slot = s;
    return LNV_OK;
}

static void bind_slot_unsub_model_(LnvLayoutInstance *inst, LnvLayoutBindSlot_ *s)
{
    uint32_t i;
    if (inst->model != NULL && inst->model->vtbl != NULL && inst->model->vtbl->unsubscribe != NULL) {
        for (i = 0u; i < s->dep_count; ++i) {
            if (s->dep_tokens != NULL && s->dep_tokens[i] != 0u) {
                inst->model->vtbl->unsubscribe(inst->model, s->dep_tokens[i]);
                s->dep_tokens[i] = 0u;
            }
        }
    }
    s->bound_model_gen = 0u;
}

typedef struct DepKey_ {
    const char *raw;
    const char *prefix;
    uint8_t     is_count;
} DepKey_;

typedef struct DepList_ {
    LnvLayoutInstance          *inst;
    const LnvLayoutParamFrame_ *err_pf;
    DepKey_                    *items;
    DepKey_                    *heap;
    uint32_t                    count;
    uint32_t                    cap;
} DepList_;

static LnvResult dep_list_add_(DepList_ *dl, const char *raw, const char *prefix, uint8_t is_count)
{
    const char *eff_pref = raw_uses_item_(raw) ? prefix : NULL;
    uint32_t i;
    for (i = 0u; i < dl->count; ++i) {
        if (dl->items[i].raw == raw && dl->items[i].prefix == eff_pref && dl->items[i].is_count == is_count) {
            return LNV_OK;
        }
    }
    if (dl->count >= LNVL_LAYOUT_MAX_SLOT_DEPS_) {
        const char *cname = (dl->err_pf != NULL && dl->err_pf->doc != NULL &&
                             dl->err_pf->target_comp < dl->err_pf->doc->sema->comp_count)
                                ? rt_doc_str_(dl->err_pf->doc,
                                              dl->err_pf->doc->sema->comps[dl->err_pf->target_comp].name_str)
                                : "<layout>";
        (void)lnv_context_fail(dl->inst->ctx, LNV_ERR_LIMIT_EXCEEDED,
                               "component '%s' binding exceeds %u dependencies",
                               cname, (unsigned)LNVL_LAYOUT_MAX_SLOT_DEPS_);
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    if (dl->count == dl->cap) {
        DepKey_ *hb = (DepKey_ *)lnv_alloc_array(dl->inst->alloc, LNVL_LAYOUT_MAX_SLOT_DEPS_,
                                                 sizeof(DepKey_), LNV_ALIGNOF(DepKey_));
        if (hb == NULL) return LNV_ERR_OUT_OF_MEMORY;
        memcpy(hb, dl->items, (size_t)dl->count * sizeof(DepKey_));
        dl->items = hb;
        dl->heap = hb;
        dl->cap = LNVL_LAYOUT_MAX_SLOT_DEPS_;
    }
    dl->items[dl->count].raw = raw;
    dl->items[dl->count].prefix = eff_pref;
    dl->items[dl->count].is_count = is_count;
    dl->count++;
    return LNV_OK;
}

static LnvResult dep_list_add_bcod_(DepList_ *dl, const LnvLayoutDoc *doc, const LnvlSemaBcod *bc, const char *prefix);

static LnvResult dep_list_add_tr_(DepList_ *dl, const LnvLayoutDoc *doc, const LnvlSemaVal *sv, const char *prefix)
{
    uint32_t i;
    LnvResult r;
    for (i = 0u; i < sv->u.tr.arg_count; ++i) {
        const LnvlSemaTrArg *ta = &doc->sema->tr_args[sv->u.tr.arg_start + i];
        if (ta->is_bind && ta->index < doc->sema->bcod_count) {
            r = dep_list_add_bcod_(dl, doc, &doc->sema->bcods[ta->index], prefix);
            if (r != LNV_OK) return r;
        }
    }
    return LNV_OK;
}

static LnvResult dep_list_add_bcod_(DepList_ *dl, const LnvLayoutDoc *doc, const LnvlSemaBcod *bc, const char *prefix)
{
    uint32_t j;
    LnvResult r;
    for (j = 0u; j < bc->dep_count; ++j) {
        r = dep_list_add_(dl, rt_doc_str_(doc, doc->sema->u32_pool[bc->dep_start + j]), prefix, 0u);
        if (r != LNV_OK) return r;
    }
    if (bc->has_fallback && bc->fallback_val_idx < doc->sema->val_count &&
        doc->sema->vals[bc->fallback_val_idx].kind == LNVL_VALP_TR) {
        return dep_list_add_tr_(dl, doc, &doc->sema->vals[bc->fallback_val_idx], prefix);
    }
    return LNV_OK;
}

static LnvResult bind_slot_sub_model_(LnvLayoutInstance *inst, LnvLayoutBindSlot_ *s,
                                      const char *repeat_prefix, const LnvLayoutParamFrame_ *frame)
{
    DepKey_ small_deps[16];
    DepList_ dl;
    const LnvlSemaDoc *sd = s->doc->sema;
    const LnvLayoutParamFrame_ *pf = frame;
    uint64_t mask = 0ull;
    uint32_t depth = 0u, i;
    LnvResult r = LNV_OK;

    memset(&dl, 0, sizeof(dl));
    dl.inst = inst;
    dl.err_pf = frame;
    dl.items = small_deps;
    dl.cap = 16u;

    /* 1. Own dependencies of this binding slot. */
    if (s->kind == LNV_LAYOUT_BIND_KIND_PROP) {
        const LnvlSemaBcod *bc = &sd->bcods[s->bcod_or_val_idx];
        r = dep_list_add_bcod_(&dl, s->doc, bc, repeat_prefix);
        mask = bcod_param_mask_(sd, bc);
    } else if (s->kind == LNV_LAYOUT_BIND_KIND_TR) {
        const LnvlSemaVal *sv = &sd->vals[s->bcod_or_val_idx];
        r = dep_list_add_tr_(&dl, s->doc, sv, repeat_prefix);
        mask = val_param_mask_(sd, sv);
    } else if (s->kind == LNV_LAYOUT_BIND_KIND_PARAM) {
        mask = val_param_mask_(sd, &sd->vals[s->bcod_or_val_idx]);
    } else if (s->kind == LNV_LAYOUT_BIND_KIND_STYLE && s->bcod_or_val_idx < sd->style_count) {
        mask = style_param_mask_(sd, &sd->styles[s->bcod_or_val_idx]);
    } else if (s->kind == LNV_LAYOUT_BIND_KIND_WHEN && s->owner != NULL) {
        const LnvlSemaNode *sn = &sd->nodes[s->owner->sema_node_idx];
        if (sn->when_is_bind) {
            const LnvlSemaBcod *bc = &sd->bcods[s->bcod_or_val_idx];
            r = dep_list_add_bcod_(&dl, s->doc, bc, repeat_prefix);
            mask = bcod_param_mask_(sd, bc);
        } else {
            mask = val_param_mask_(sd, &sd->vals[s->bcod_or_val_idx]);
        }
    } else if (s->kind == LNV_LAYOUT_BIND_KIND_REPEAT) {
        const LnvlSemaBcod *ibc = &sd->bcods[s->bcod_or_val_idx];
        if (ibc->dep_count == 0u) return LNV_ERR_INVALID_DATA;
        {
            const char *raw_items = rt_doc_str_(s->doc, sd->u32_pool[ibc->dep_start]);
            r = dep_list_add_(&dl, raw_items, repeat_prefix, 0u);
            if (r == LNV_OK) r = dep_list_add_(&dl, raw_items, repeat_prefix, 1u);
        }
    }
    if (r != LNV_OK) goto cleanup;

    /* 2. Walk outer component frames iteratively along the same param bitmask as frame_refresh_. */
    while (pf != NULL && mask != 0ull && depth < LNVL_MAX_NESTING_DEPTH) {
        uint64_t next_mask = 0ull;
        mask &= pf->dynamic;
        if (mask == 0ull) break;
        for (i = 0u; i < pf->count && i < 64u; ++i) {
            const LnvlSemaPropAssign *pa;
            if (((mask >> i) & 1u) == 0u) continue;
            pa = comp_param_assign_(pf, i);
            if (pa == NULL) continue;
            if (pa->is_bind && pa->val_or_bcod < pf->doc->sema->bcod_count) {
                const LnvlSemaBcod *bc = &pf->doc->sema->bcods[pa->val_or_bcod];
                if (bc->mode == LNVL_BIND_MODE_ONETIME) continue;
                r = dep_list_add_bcod_(&dl, pf->doc, bc, pf->repeat_prefix);
                if (r != LNV_OK) goto cleanup;
                next_mask |= bcod_param_mask_(pf->doc->sema, bc);
            } else if (!pa->is_bind && pa->val_or_bcod < pf->doc->sema->val_count) {
                const LnvlSemaVal *sv = &pf->doc->sema->vals[pa->val_or_bcod];
                if (sv->kind == LNVL_VALP_TR) {
                    r = dep_list_add_tr_(&dl, pf->doc, sv, pf->repeat_prefix);
                    if (r != LNV_OK) goto cleanup;
                }
                next_mask |= val_param_mask_(pf->doc->sema, sv);
            }
        }
        pf = pf->outer;
        mask = next_mask;
        depth++;
    }

    if (dl.count == 0u) {
        s->bound_model_gen = inst->model_gen;
        r = LNV_OK;
        goto cleanup;
    }

    {
        bool can_sub = (inst->model != NULL && inst->model->vtbl != NULL &&
                        inst->model->vtbl->subscribe != NULL);
        if (can_sub && (s->dep_tokens == NULL || s->dep_count != dl.count)) {
            uint64_t *ntoks = (uint64_t *)lnv_alloc_array(inst->alloc, dl.count, sizeof(uint64_t),
                                                          LNV_ALIGNOF(uint64_t));
            if (ntoks == NULL) { r = LNV_ERR_OUT_OF_MEMORY; goto cleanup; }
            memset(ntoks, 0, (size_t)dl.count * sizeof(uint64_t));
            if (s->dep_tokens != NULL) {
                lnv_free(inst->alloc, s->dep_tokens, (size_t)s->dep_count * sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
            }
            s->dep_tokens = ntoks;
            s->dep_count = dl.count;
        }
        for (i = 0u; i < dl.count; ++i) {
            char pbuf[LNVL_BIND_MAX_PATH_BYTES + 16u];
            uint64_t tok = 0u;
            r = path_join_(pbuf, sizeof(pbuf), dl.items[i].raw, dl.items[i].prefix,
                           dl.items[i].is_count ? ".count" : NULL, NULL);
            if (r == LNV_OK && can_sub) {
                r = inst->model->vtbl->subscribe(inst->model, pbuf, dep_model_changed_cb_, s, &tok);
            }
            if (r != LNV_OK) {
                bind_slot_unsub_model_(inst, s);
                goto cleanup;
            }
            if (can_sub) s->dep_tokens[i] = tok;
        }
    }
    s->bound_model_gen = inst->model_gen;
    r = LNV_OK;

cleanup:
    if (dl.heap != NULL) {
        lnv_free(inst->alloc, dl.heap, (size_t)LNVL_LAYOUT_MAX_SLOT_DEPS_ * sizeof(DepKey_), LNV_ALIGNOF(DepKey_));
    }
    return r;
}

static void bind_slot_recycle_id_(LnvLayoutInstance *inst, uint32_t sid)
{
    if (inst->destroying) return;
    if (inst->free_slot_count == inst->free_slot_cap) {
        uint32_t ncap = (inst->free_slot_cap == 0u) ? 16u : inst->free_slot_cap * 2u;
        uint32_t *na = (uint32_t *)lnv_alloc_array(inst->alloc, ncap, sizeof(uint32_t),
                                                   LNV_ALIGNOF(uint32_t));
        if (na == NULL) return;
        if (inst->free_slot_count > 0u) {
            memcpy(na, inst->free_slots, (size_t)inst->free_slot_count * sizeof(uint32_t));
        }
        if (inst->free_slots != NULL) {
            lnv_free(inst->alloc, inst->free_slots, (size_t)inst->free_slot_cap * sizeof(uint32_t),
                     LNV_ALIGNOF(uint32_t));
        }
        inst->free_slots = na;
        inst->free_slot_cap = ncap;
    }
    inst->free_slots[inst->free_slot_count++] = sid;
}

static void bind_slot_destroy_(LnvLayoutInstance *inst, LnvLayoutBindSlot_ *s)
{
    uint32_t sid;
    if (s == NULL) return;
    s->alive = false;
    prop_sync_remove_(inst, s);
    sid = s->slot_id;
    if (s->ui_bind_sub.id != 0u) {
        lnv_ui_unsubscribe(inst->ui, s->ui_bind_sub);
        s->ui_bind_sub.id = 0u;
    }
    bind_slot_unsub_model_(inst, s);
    if (s->dep_tokens != NULL) {
        lnv_free(inst->alloc, s->dep_tokens, (size_t)s->dep_count * sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    }
    if (sid < inst->bind_slot_count && inst->bind_slots[sid] == s) {
        inst->bind_slots[sid] = NULL;
        bind_slot_recycle_id_(inst, sid);
    }
    lnv_free(inst->alloc, s, sizeof(*s), LNV_ALIGNOF(LnvLayoutBindSlot_));
}

/* Those of its state machine, or all others. */
static void inst_node_clear_bindings_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *in, bool of_machine)
{
    LnvLayoutBindSlot_ **link = &in->first_bind;
    while (*link != NULL) {
        LnvLayoutBindSlot_ *cur = *link;
        if ((cur->machine_input != UINT32_MAX) != of_machine) {
            link = &cur->next_owner;
            continue;
        }
        *link = cur->next_owner;
        bind_slot_destroy_(inst, cur);
    }
}

/* ==== Named Event & Command Forwarder ======================================================== */

/* false: the layout names something that is not there, or that is off. */
static bool layout_forward_event_(LnvUi *ui, LnvUiEvent *event, const LnvLayoutEventSub_ *es)
{
    const char *tname;
    LnvNode ui_node;
    bool is_cmd;
    if (es == NULL || es->doc == NULL) return false;
    if (es->inst != NULL && (es->inst->destroying || es->inst->destroy_pending)) return false;
    tname = rt_doc_str_(es->doc, es->target_str);
    ui_node = es->ui_node;
    is_cmd = es->is_cmd;
    if (is_cmd) {
        LnvCommand cmd = {0u};
        return lnv_ui_find_command(ui, tname, ui_node, &cmd) == LNV_OK && cmd.id != 0u &&
               lnv_ui_command_execute(ui, cmd) == LNV_OK;
    }
    return lnv_ui_dispatch_named_handler_(ui, tname, event);
}

static void layout_event_forwarder_(LnvUi *ui, LnvUiEvent *event, void *user)
{
    bool heard = layout_forward_event_(ui, event, (const LnvLayoutEventSub_ *)user);
    /* Otherwise the source of a move would delete the only copy. */
    if (!heard && event->type == LNV_UI_EVENT_DROP) lnv_ui_drop_unheard_(ui);
}

static void inst_node_clear_events_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *in)
{
    uint32_t i;
    if (in->event_subs == NULL) return;
    for (i = 0u; i < in->event_sub_count; ++i) {
        LnvLayoutEventSub_ *es = in->event_subs[i];
        if (es != NULL) {
            if (es->ui_sub.id != 0u) lnv_ui_unsubscribe(inst->ui, es->ui_sub);
            lnv_free(inst->alloc, es, sizeof(*es), LNV_ALIGNOF(LnvLayoutEventSub_));
        }
    }
    lnv_free(inst->alloc, in->event_subs, (size_t)in->event_sub_count * sizeof(LnvLayoutEventSub_ *),
             LNV_ALIGNOF(LnvLayoutEventSub_ *));
    in->event_subs = NULL;
    in->event_sub_count = 0u;
}

/* ==== Semantic Value Equality (for Minimal Hot-Reload Property Diffs) ======================== */

static bool sema_val_eq_(const LnvlSemaDoc *da, const LnvlSemaVal *a, const LnvlSemaDoc *db, const LnvlSemaVal *b)
{
    uint32_t i;
    if (a->kind != b->kind) return false;
    switch (a->kind) {
    case LNVL_VALP_NONE: return true;
    case LNVL_VALP_BOOL: return a->u.b == b->u.b;
    case LNVL_VALP_INT32: return a->u.i32 == b->u.i32;
    case LNVL_VALP_FLOAT: return memcmp(&a->u.f32, &b->u.f32, sizeof(float)) == 0;
    case LNVL_VALP_LENGTH:
        return a->u.length.unit == b->u.length.unit &&
               memcmp(&a->u.length.value, &b->u.length.value, sizeof(float)) == 0;
    case LNVL_VALP_COLOR: return memcmp(a->u.rgba, b->u.rgba, 4u) == 0;
    case LNVL_VALP_COLOR_WIDE: return memcmp(a->u.wide.lin, b->u.wide.lin, sizeof(a->u.wide.lin)) == 0;
    case LNVL_VALP_STRING:
    case LNVL_VALP_ENUM:
    case LNVL_VALP_IMAGE:
    case LNVL_VALP_COMMAND:
        return da->string_lens[a->u.str_idx] == db->string_lens[b->u.str_idx] &&
               memcmp(da->strings[a->u.str_idx], db->strings[b->u.str_idx], da->string_lens[a->u.str_idx]) == 0;
    case LNVL_VALP_FLAGS:
        if (a->u.list.count != b->u.list.count) return false;
        for (i = 0u; i < a->u.list.count; ++i) {
            uint32_t sa = da->u32_pool[a->u.list.start + i];
            uint32_t sb = db->u32_pool[b->u.list.start + i];
            if (da->string_lens[sa] != db->string_lens[sb] ||
                memcmp(da->strings[sa], db->strings[sb], da->string_lens[sa]) != 0) return false;
        }
        return true;
    case LNVL_VALP_THICKNESS:
    case LNVL_VALP_CORNER_RADII: return memcmp(a->u.quad, b->u.quad, sizeof(a->u.quad)) == 0;
    case LNVL_VALP_SIZE:
    case LNVL_VALP_POINT: return memcmp(a->u.vec2, b->u.vec2, sizeof(a->u.vec2)) == 0;
    case LNVL_VALP_TRANSFORM: return memcmp(a->u.mat6, b->u.mat6, sizeof(a->u.mat6)) == 0;
    case LNVL_VALP_DURATION: return a->u.duration_ns == b->u.duration_ns;
    case LNVL_VALP_EASING:
        return a->u.easing.ease_kind == b->u.easing.ease_kind &&
               a->u.easing.step_jump == b->u.easing.step_jump &&
               a->u.easing.step_count == b->u.easing.step_count &&
               memcmp(a->u.easing.bezier, b->u.easing.bezier, sizeof(a->u.easing.bezier)) == 0;
    case LNVL_VALP_SHADOWS:
    case LNVL_VALP_FILTERS:
        return a->u.list.count == b->u.list.count &&
               (a->u.list.count == 0u ||
                memcmp(&da->effects[a->u.list.start], &db->effects[b->u.list.start],
                       (size_t)a->u.list.count * sizeof(LnvlSemaEffect)) == 0);   /* padding is zero */
    default:
        /* THEME_TOKEN, BRUSH, TRACKS, TR, and PARAM values can depend on an updated theme,
         * locale, or component argument even when the token/source spelling is unchanged. */
        return false;
    }
}

/* ==== Apply Properties, Classes, Inline Style & Events to a WIDGET Node ====================== */

static bool tr_val_has_bind_arg_(const LnvlSemaDoc *doc, const LnvlSemaVal *sv)
{
    uint32_t i;
    if (sv->kind != LNVL_VALP_TR) return false;
    for (i = 0u; i < sv->u.tr.arg_count; ++i) {
        if (doc->tr_args[sv->u.tr.arg_start + i].is_bind) return true;
    }
    return false;
}

static void layout_emit_prop_diag_(LnvLayoutInstance *inst, LnvNode ui_node, LnvPropId pid,
                                   LnvResult err, const char *msg)
{
    lnv_log_write(lnv_context_log_sink(inst->ctx), LNV_LOG_WARN, "layout", NULL, 0, "%s", msg);
    if (inst->on_eval_error != NULL) {
        inst->on_eval_error(inst->eval_error_user, ui_node, pid, err, msg);
    }
}

typedef struct LnvLayoutPrepProp_ {
    LnvPropId           prop_id;
    LnvPropertyInfo     pinfo;
    uint32_t            val_or_bcod;
    uint32_t            text_hash;
    bool                skip;
    bool                skip_kept;       /* skipped, but the node has a value from the document before */
    bool                is_binding;
    bool                is_onetime;
    bool                unchanged;
    bool                clear_prop;
    LnvValue            val;
    char               *tr_owned;
    size_t              tr_owned_cap;
    LnvGradientStop    *stops_owned;
    size_t              stops_owned_bytes;
    LnvGridTrack       *tracks_owned;
    uint32_t            tracks_owned_count;
    LnvLayoutBindSlot_ *slot;
} LnvLayoutPrepProp_;

static void layout_emit_not_settable_(LnvLayoutInstance *inst, const LnvLayoutDoc *doc, const LnvlSemaPropAssign *pa,
                                      LnvNode ui_node, LnvPropId pid)
{
    char msg[192];
    (void)snprintf(msg, sizeof(msg), "property '%s' not applicable or invalid value; skipped (RFC-0015 §4.3)",
                   rt_doc_str_(doc, doc->sema->syms[pa->sym_prop].name_str));
    layout_emit_prop_diag_(inst, ui_node, pid, LNV_ERR_INVALID_ARGUMENT, msg);
}

static LnvResult apply_onetime_binding_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *in,
                                        const LnvLayoutDoc *doc, LnvPropId prop_id,
                                        const LnvPropertyInfo *pinfo, uint32_t bcod_idx,
                                        const InstScope_ *scope, LnvLayoutAppliedProp_ *out_applied)
{
    const LnvlSemaBcod *bc = &doc->sema->bcods[bcod_idx];
    LnvLayoutVmEvalEnv_ env;
    LnvLayoutBVal_ bv;
    LnvValue val;
    const char *err_msg = inst->vm.err_msg;
    uint32_t steps = 0u;
    LnvResult r;
    r = frame_refresh_(inst, scope->frame, bcod_param_mask_(doc->sema, bc), in->ui_node, prop_id, NULL,
                       &steps, true, 0u, NULL);
    if (r == LNV_ERR_OUT_OF_MEMORY || r == LNV_ERR_PRECONDITION) return r;
    memset(&env, 0, sizeof(env));
    env.doc = doc->sema;
    env.model = inst->model;
    env.repeat_prefix = scope->repeat_prefix;
    env.repeat_index = scope->repeat_index;
    env.param_vals = (scope->frame != NULL) ? scope->frame->vals : NULL;
    env.param_count = (scope->frame != NULL) ? scope->frame->count : 0u;
    env.steps = &steps;
    r = lnv_layout_vm_eval_(&inst->vm, &env, bc, &bv);
    if (r == LNV_OK) {
        r = lnv_layout_bval_to_ui_(&inst->vm, &bv, pinfo->type, pinfo, &val);
        if (r == LNV_OK && !rt_bound_value_ok_(inst->ui, in->ui_node, prop_id, &val)) {
            r = LNV_ERR_INVALID_ARGUMENT;
            err_msg = rt_bad_text_msg_(prop_id);
        }
        if (r == LNV_OK) {
            const uint32_t hash = rt_text_hash_(&val);
            r = lnv_node_set(inst->ui, in->ui_node, prop_id, &val);
            if (r == LNV_OK) {
                out_applied->onetime = LNV_LAYOUT_ONETIME_VALUE_;
                out_applied->text_hash = hash;
            }
            if (r != LNV_ERR_INVALID_ARGUMENT || val.type != LNV_VALUE_STRING) return r;
            if (inst->retranslating) return r; /* it keeps its text, as with a one-way binding */
            err_msg = LNV_LAYOUT_NOT_SETTABLE_MSG_;
        }
    }
    if (r == LNV_ERR_OUT_OF_MEMORY) return r; /* that says nothing about the value, so no fallback */
    if (r != LNV_ERR_NOT_FOUND && inst->on_eval_error != NULL) {
        inst->on_eval_error(inst->eval_error_user, in->ui_node, prop_id, r, err_msg);
    }
    out_applied->onetime = LNV_LAYOUT_ONETIME_FALLBACK_;
    if (bc->has_fallback && bc->fallback_val_idx < doc->sema->val_count) {
        r = rt_sema_val_to_ui_(inst, doc->sema, &doc->sema->vals[bc->fallback_val_idx], pinfo->type, pinfo,
                               in->ui_node, lnv_ui_effective_theme_(inst->ui, in->ui_node),
                               scope->frame, &inst->tr_scratch, &val);
        if (r == LNV_ERR_OUT_OF_MEMORY) return r;
        if (r == LNV_OK && rt_bound_value_ok_(inst->ui, in->ui_node, prop_id, &val)) {
            const uint32_t hash = rt_text_hash_(&val);
            r = lnv_node_set(inst->ui, in->ui_node, prop_id, &val);
            if (r == LNV_OK) out_applied->text_hash = hash;
            if (r != LNV_ERR_INVALID_ARGUMENT || val.type != LNV_VALUE_STRING) return r;
            layout_emit_prop_diag_(inst, in->ui_node, prop_id, r, LNV_LAYOUT_NOT_SETTABLE_MSG_);
        }
    }
    if (pinfo->type == LNV_VALUE_STRING && out_applied->text_hash == 0u) {
        out_applied->text_hash = rt_text_hash_as_is_(inst->ui, in->ui_node, prop_id);
    }
    return LNV_OK;
}

static LnvResult prepare_slot_(LnvLayoutInstance *inst, uint8_t kind, const LnvLayoutDoc *doc,
                               LnvNode ui_node, LnvPropId prop_id, const LnvPropertyInfo *pinfo,
                               uint32_t idx, const char *repeat_prefix, LnvLayoutBindSlot_ **out_slot)
{
    LnvLayoutBindSlot_ *slot = NULL;
    LnvResult r;
    if (kind == LNV_LAYOUT_BIND_KIND_TWOWAY) {
        const LnvlSemaBcod *bc = &doc->sema->bcods[idx];
        char pbuf[LNVL_BIND_MAX_PATH_BYTES + 16u];
        if (bc->dep_count == 0u) return LNV_ERR_INVALID_DATA;
        r = path_join_(pbuf, sizeof(pbuf), rt_doc_str_(doc, doc->sema->u32_pool[bc->dep_start]),
                       repeat_prefix, NULL, NULL);
        if (r != LNV_OK) return r;
    }
    r = bind_slot_prepare_raw_(inst, &slot);
    if (r != LNV_OK) return r;
    slot->kind = kind;
    slot->ui_node = ui_node;
    slot->prop_id = prop_id;
    if (pinfo != NULL) slot->prop_info = *pinfo;
    slot->doc = doc;
    slot->bcod_or_val_idx = idx;
    *out_slot = slot;
    return LNV_OK;
}

static LnvResult apply_twoway_fallback_(LnvLayoutInstance *inst, const LnvLayoutInstNode_ *in,
                                        LnvLayoutBindSlot_ *slot, const LnvPropertyInfo *pinfo_opt,
                                        const InstScope_ *scope_opt, const LnvlSemaPropAssign *pa_opt)
{
    const LnvlSemaDoc *sd = slot->doc->sema;
    const LnvlSemaBcod *bc = &sd->bcods[slot->bcod_or_val_idx];
    LnvPropertyInfo pinfo_local;
    const LnvPropertyInfo *pinfo = pinfo_opt;
    LnvLayoutParamFrame_ *pf = (scope_opt != NULL) ? scope_opt->frame : in->scope_frame;
    LnvValue fval;
    LnvResult fr;
    uint32_t steps = 0u;

    if (!bc->has_fallback || bc->fallback_val_idx >= sd->val_count) return LNV_OK;
    if (pinfo == NULL) {
        if (lnv_ui_property_info(inst->ui, slot->prop_id, &pinfo_local) != LNV_OK) return LNV_OK;
        pinfo = &pinfo_local;
    }
    fr = frame_refresh_(inst, pf, val_param_mask_(sd, &sd->vals[bc->fallback_val_idx]),
                        slot->ui_node, slot->prop_id, slot, &steps, true, 0u, NULL);
    if (fr == LNV_ERR_OUT_OF_MEMORY || fr == LNV_ERR_PRECONDITION) return fr;
    inst->eval_depth++;
    fr = rt_sema_val_to_ui_(inst, sd, &sd->vals[bc->fallback_val_idx], pinfo->type, pinfo,
                            slot->ui_node, lnv_ui_effective_theme_(inst->ui, slot->ui_node),
                            pf, &inst->tr_scratch, &fval);
    inst->eval_depth--;
    if (inst->destroying || inst->destroy_pending) return LNV_ERR_PRECONDITION;
    if (fr == LNV_OK && fval.type != LNV_VALUE_NONE) {
        slot->fallback_hash = rt_text_hash_(&fval);
        fr = lnv_node_set(inst->ui, slot->ui_node, slot->prop_id, &fval);
        if (fr == LNV_ERR_INVALID_ARGUMENT && fval.type == LNV_VALUE_STRING) {
            slot->fallback_hash = rt_text_hash_as_is_(inst->ui, slot->ui_node, slot->prop_id);
            if (pa_opt != NULL) {
                layout_emit_not_settable_(inst, slot->doc, pa_opt, slot->ui_node, slot->prop_id);
            }
        }
    }
    return fr == LNV_ERR_OUT_OF_MEMORY ? fr : LNV_OK;
}

static LnvResult rt_build_inline_style_(LnvLayoutInstance *inst, const LnvLayoutInstNode_ *in,
                                        const LnvlSemaDoc *sd, uint32_t style_idx,
                                        const LnvLayoutParamFrame_ *pf, LnvTheme **out_th)
{
    LnvNode eff_parent = (in->parent != NULL) ? inst_enclosing_ui_parent_(inst, in)
                                              : lnv_node_parent(inst->ui, in->ui_node);
    LnvTheme *base_th = lnv_ui_effective_theme_(inst->ui, eff_parent);
    return lnv_layout_build_theme_from_block_(inst->ctx, inst->alloc, sd, inst->ui,
                                              &sd->styles[style_idx], base_th,
                                              pf != NULL ? pf->vals : NULL,
                                              pf != NULL && pf->doc != NULL ? pf->doc->sema : NULL,
                                              pf != NULL ? pf->raw_val_idxs : NULL,
                                              pf != NULL ? pf->count : 0u, out_th);
}

static LnvResult inst_apply_widget_attrs_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *in,
                                          const LnvLayoutDoc *doc, const LnvlSemaNode *sn,
                                          const InstScope_ *scope, bool is_patch,
                                          LnvLayoutPatchStats *stats, bool *out_committed)
{
    const char *new_id = NULL;
    uint32_t i, j;
    LnvResult r = LNV_OK;
    LnvLayoutAppliedProp_ *new_props = NULL;
    LnvLayoutAppliedProp_ *fail_props = NULL;
    uint32_t kept_prop_count = 0u;
    uint32_t union_prop_count = 0u;
    uint32_t needed_slots = 0u;
    LnvLayoutPrepProp_ prep_stack[8];
    LnvLayoutPrepProp_ *prep = NULL;
    char **new_classes = NULL;
    LnvTheme *new_th = NULL;
    LnvLayoutBindSlot_ *style_slot = NULL;
    uint64_t scope_dyn = (scope->frame != NULL) ? scope->frame->dynamic : 0ull;
    bool replace_theme = false;
    LnvUiEventType *new_ev_types = NULL;
    LnvLayoutEventSub_ **new_events = NULL;
    bool committed_props = false;
    bool swapped_applied = false;
    size_t sz = 0u;

    /* Phase 1 (Prepare ALL state BEFORE mutating id, classes, theme, bindings, props, or events;
     * RFC-0015 §4.3 skip+diag on missing prop / type mismatch / unknown enum or flag, §6.3 #7). */
    if (scope->id_override != NULL && scope->id_override[0] != '\0') {
        new_id = scope->id_override;
    } else if (sn->id_str != 0u) {
        new_id = rt_doc_str_(doc, sn->id_str);
    }

    if (sn->class_count > 0u) {
        if (lnv_mul_overflow_size((size_t)sn->class_count, sizeof(char *), &sz)) {
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        new_classes = (char **)lnv_alloc(inst->alloc, sz, LNV_ALIGNOF(char *));
        if (new_classes == NULL) return LNV_ERR_OUT_OF_MEMORY;
        memset(new_classes, 0, sz);
        for (i = 0u; i < sn->class_count; ++i) {
            const char *cn = rt_doc_str_(doc, doc->sema->u32_pool[sn->class_start + i]);
            new_classes[i] = rt_strdup_(inst->alloc, cn, strlen(cn));
            if (new_classes[i] == NULL) { r = LNV_ERR_OUT_OF_MEMORY; goto prep_fail; }
        }
    }

    if (sn->inline_style_idx != UINT32_MAX && sn->inline_style_idx < doc->sema->style_count) {
        LnvLayoutParamFrame_ *pf = scope->frame;
        uint64_t smask = style_param_mask_(doc->sema, &doc->sema->styles[sn->inline_style_idx]);
        if ((smask & scope_dyn) != 0ull) {
            uint32_t steps = 0u;
            r = prepare_slot_(inst, LNV_LAYOUT_BIND_KIND_STYLE, doc, in->ui_node, 0u, NULL,
                              sn->inline_style_idx, scope->repeat_prefix, &style_slot);
            if (r != LNV_OK) goto prep_fail;
            needed_slots++;
            r = frame_refresh_(inst, pf, smask, in->ui_node, 0u, style_slot, &steps, true, 0u, NULL);
            if (r == LNV_ERR_OUT_OF_MEMORY || r == LNV_ERR_PRECONDITION) goto prep_fail;
            if (inst->destroying || inst->destroy_pending) { r = LNV_ERR_PRECONDITION; goto prep_fail; }
        }
        r = rt_build_inline_style_(inst, in, doc->sema, sn->inline_style_idx, pf, &new_th);
        if (r != LNV_OK) goto prep_fail;
        replace_theme = true;
    } else if (in->local_theme != NULL) {
        replace_theme = true;
    }

    if (sn->prop_count > 0u) {
        if (sn->prop_count <= 8u) {
            prep = prep_stack;
            memset(prep, 0, (size_t)sn->prop_count * sizeof(*prep));
        } else {
            prep = (LnvLayoutPrepProp_ *)lnv_alloc_array(inst->alloc, sn->prop_count, sizeof(*prep),
                                                         LNV_ALIGNOF(LnvLayoutPrepProp_));
            if (prep == NULL) { r = LNV_ERR_OUT_OF_MEMORY; goto prep_fail; }
            memset(prep, 0, (size_t)sn->prop_count * sizeof(*prep));
        }
    }
    if (sn->event_count > 0u) {
        if (lnv_mul_overflow_size((size_t)sn->event_count, sizeof(*new_ev_types), &sz)) {
            r = LNV_ERR_LIMIT_EXCEEDED;
            goto prep_fail;
        }
        new_ev_types = (LnvUiEventType *)lnv_alloc(inst->alloc, sz, LNV_ALIGNOF(LnvUiEventType));
        if (new_ev_types == NULL) { r = LNV_ERR_OUT_OF_MEMORY; goto prep_fail; }
    }

    for (i = 0u; i < sn->prop_count; ++i) {
        const LnvlSemaPropAssign *pa = &doc->sema->prop_assigns[sn->prop_start + i];
        const char *pname = rt_doc_str_(doc, doc->sema->syms[pa->sym_prop].name_str);
        LnvPropId pid = 0u;
        char dmsg[192];

        prep[i].val_or_bcod = pa->val_or_bcod;
        r = lnv_ui_find_property(inst->ui, pname, &pid);
        if (r == LNV_ERR_NOT_FOUND) {
            snprintf(dmsg, sizeof(dmsg), "unknown property '%s'; skipped (RFC-0015 §4.3)", pname);
            layout_emit_prop_diag_(inst, in->ui_node, 0u, LNV_ERR_NOT_FOUND, dmsg);
            prep[i].skip = true;
            r = LNV_OK;
            continue;
        }
        if (r != LNV_OK) goto prep_fail;
        r = lnv_ui_property_info(inst->ui, pid, &prep[i].pinfo);
        if (r == LNV_ERR_NOT_FOUND) {
            snprintf(dmsg, sizeof(dmsg), "missing property metadata for '%s'; skipped (RFC-0015 §4.3)", pname);
            layout_emit_prop_diag_(inst, in->ui_node, pid, LNV_ERR_NOT_FOUND, dmsg);
            prep[i].prop_id = pid;
            prep[i].skip = true;
            r = LNV_OK;
            continue;
        }
        if (r != LNV_OK) goto prep_fail;
        prep[i].prop_id = pid;
        if ((prep[i].pinfo.flags & (LNV_PROP_INHERITS | LNV_PROP_ATTACHED)) == 0u &&
            !lnv_ui_widget_has_property(inst->ui, in->widget_class, pid)) {
            snprintf(dmsg, sizeof(dmsg),
                     "property '%s' not applicable to widget; skipped (RFC-0015 §4.3)", pname);
            layout_emit_prop_diag_(inst, in->ui_node, pid, LNV_ERR_INVALID_ARGUMENT, dmsg);
            prep[i].skip = true;
            continue;
        }

        if (pa->is_bind) {
            const LnvlSemaBcod *bc = &doc->sema->bcods[pa->val_or_bcod];
            if (bc->mode == LNVL_BIND_MODE_ONETIME) {
                prep[i].is_onetime = true;
                prep[i].is_binding = true;
            } else {
                uint8_t kind = (bc->mode == LNVL_BIND_MODE_TWOWAY)
                                   ? LNV_LAYOUT_BIND_KIND_TWOWAY : LNV_LAYOUT_BIND_KIND_PROP;
                r = prepare_slot_(inst, kind, doc, in->ui_node, pid, &prep[i].pinfo,
                                  pa->val_or_bcod, scope->repeat_prefix, &prep[i].slot);
                if (r != LNV_OK) goto prep_fail;
                prep[i].is_binding = true;
                needed_slots++;
            }
            kept_prop_count++;
        } else {
            const LnvlSemaVal *sv = &doc->sema->vals[pa->val_or_bcod];
            if (sv->kind == LNVL_VALP_TR &&
                (tr_val_has_bind_arg_(doc->sema, sv) || (val_param_mask_(doc->sema, sv) & scope_dyn) != 0ull)) {
                r = prepare_slot_(inst, LNV_LAYOUT_BIND_KIND_TR, doc, in->ui_node, pid, &prep[i].pinfo,
                                  pa->val_or_bcod, scope->repeat_prefix, &prep[i].slot);
                if (r != LNV_OK) goto prep_fail;
                prep[i].is_binding = true;
                needed_slots++;
                kept_prop_count++;
            } else if (sv->kind == LNVL_VALP_PARAM && (val_param_mask_(doc->sema, sv) & scope_dyn) != 0ull) {
                r = prepare_slot_(inst, LNV_LAYOUT_BIND_KIND_PARAM, doc, in->ui_node, pid, &prep[i].pinfo,
                                  pa->val_or_bcod, scope->repeat_prefix, &prep[i].slot);
                if (r != LNV_OK) goto prep_fail;
                prep[i].is_binding = true;
                needed_slots++;
                kept_prop_count++;
            } else {
                bool unchanged = false;
                if (is_patch) {
                    for (j = 0u; j < in->applied_prop_count; ++j) {
                        const LnvLayoutAppliedProp_ *op = &in->applied_props[j];
                        if (op->prop_id == pid && !op->is_binding && op->val_doc != NULL &&
                            op->val_idx < op->val_doc->sema->val_count &&
                            sema_val_eq_(op->val_doc->sema, &op->val_doc->sema->vals[op->val_idx],
                                         doc->sema, sv)) {
                            unchanged = true;
                            break;
                        }
                    }
                }
                if (unchanged) {
                    prep[i].unchanged = true;
                    kept_prop_count++;
                } else if (sv->kind == LNVL_VALP_NONE) {
                    prep[i].clear_prop = true;
                    kept_prop_count++;
                } else {
                    LnvValue val;
                    r = rt_sema_val_to_ui_(inst, doc->sema, sv, prep[i].pinfo.type, &prep[i].pinfo, in->ui_node,
                                           new_th != NULL ? new_th : lnv_ui_effective_theme_(inst->ui, in->ui_node),
                                           scope->frame, &inst->tr_scratch, &val);
                    if ((r == LNV_ERR_NOT_FOUND &&
                         (sv->kind == LNVL_VALP_ENUM || sv->kind == LNVL_VALP_FLAGS ||
                          sv->kind == LNVL_VALP_PARAM)) ||
                        r == LNV_ERR_OVERFLOW) {
                        snprintf(dmsg, sizeof(dmsg),
                                 "invalid static value for property '%s' (%d); skipped (RFC-0015 §4.3)",
                                 pname, (int)r);
                        layout_emit_prop_diag_(inst, in->ui_node, pid, r, dmsg);
                        prep[i].skip = true;
                        r = LNV_OK;
                        continue;
                    }
                    if (r != LNV_OK) goto prep_fail;
                    if (val.type != LNV_VALUE_NONE && val.type != prep[i].pinfo.type &&
                        !(val.type == LNV_VALUE_COLOR_WIDE &&
                          (prep[i].pinfo.type == LNV_VALUE_COLOR || prep[i].pinfo.type == LNV_VALUE_BRUSH))) {
                        snprintf(dmsg, sizeof(dmsg),
                                 "type mismatch for property '%s'; skipped (RFC-0015 §4.3)", pname);
                        layout_emit_prop_diag_(inst, in->ui_node, pid, LNV_ERR_INVALID_ARGUMENT, dmsg);
                        prep[i].skip = true;
                        continue;
                    }
                    if (val.type == LNV_VALUE_NONE) {
                        prep[i].clear_prop = true;
                    } else if (sv->kind == LNVL_VALP_TR && val.type == LNV_VALUE_STRING) {
                        size_t tlen = val.u.str.len;
                        char *copy = (char *)lnv_alloc(inst->alloc, tlen + 1u, 1u);
                        if (copy == NULL) { r = LNV_ERR_OUT_OF_MEMORY; goto prep_fail; }
                        if (tlen > 0u && val.u.str.ptr != NULL) memcpy(copy, val.u.str.ptr, tlen);
                        copy[tlen] = '\0';
                        prep[i].tr_owned = copy;
                        prep[i].tr_owned_cap = tlen + 1u;
                        val.u.str.ptr = copy;
                        prep[i].val = val;
                    } else if (sv->kind == LNVL_VALP_BRUSH && val.type == LNV_VALUE_BRUSH &&
                               val.u.brush.kind != LNV_PAINT_SOLID && val.u.brush.stop_count > 0u &&
                               val.u.brush.stops != NULL) {
                        const size_t sb = stops_bytes_(&val.u.brush);
                        LnvGradientStop *copy = (LnvGradientStop *)lnv_alloc(inst->alloc, sb, LNV_ALIGNOF(LnvGradientStop));
                        if (copy == NULL) { r = LNV_ERR_OUT_OF_MEMORY; goto prep_fail; }
                        memcpy(copy, val.u.brush.stops, sb);
                        prep[i].stops_owned = copy;
                        prep[i].stops_owned_bytes = sb;
                        val.u.brush.stops = copy;
                        prep[i].val = val;
                    } else if (sv->kind == LNVL_VALP_TRACKS && val.type == LNV_VALUE_TRACKS &&
                               val.u.tracks.count > 0u && val.u.tracks.items != NULL) {
                        uint32_t tc = val.u.tracks.count;
                        LnvGridTrack *copy = (LnvGridTrack *)lnv_alloc_array(
                            inst->alloc, tc, sizeof(LnvGridTrack), LNV_ALIGNOF(LnvGridTrack));
                        if (copy == NULL) { r = LNV_ERR_OUT_OF_MEMORY; goto prep_fail; }
                        memcpy(copy, val.u.tracks.items, (size_t)tc * sizeof(LnvGridTrack));
                        prep[i].tracks_owned = copy;
                        prep[i].tracks_owned_count = tc;
                        val.u.tracks.items = copy;
                        prep[i].val = val;
                    } else {
                        prep[i].val = val;
                    }
                    if (sv->kind == LNVL_VALP_TR || sv->kind == LNVL_VALP_PARAM) prep[i].text_hash = rt_text_hash_(&val);
                    kept_prop_count++;
                }
            }
        }
    }

    if (is_patch) {
        /* A skipped property keeps the value that the node has, and that is remembered, so that a later document without
         * the property clears it (KI-1314). */
        for (i = 0u; i < sn->prop_count; ++i) {
            if (!prep[i].skip || prep[i].prop_id == 0u) continue;
            for (j = 0u; j < in->applied_prop_count; ++j) {
                if (in->applied_props[j].prop_id == prep[i].prop_id) {
                    prep[i].skip_kept = true;
                    kept_prop_count++;
                    break;
                }
            }
        }
    }

    for (i = 0u; i < sn->event_count; ++i) {
        const LnvlSemaEventAssign *ea = &doc->sema->event_assigns[sn->event_start + i];
        const char *ev_name = rt_doc_str_(doc, doc->sema->syms[ea->sym_event].name_str);
        r = lnv_ui_find_event(inst->ui, ev_name, &new_ev_types[i]);
        if (r == LNV_ERR_NOT_FOUND) (void)lnv_context_fail(inst->ctx, r, "event '%s' is not registered in this UI", ev_name);
        if (r != LNV_OK) goto prep_fail;
    }

    if (needed_slots > inst->free_slot_count) {
        r = bind_slots_ensure_cap_(inst, needed_slots - inst->free_slot_count);
        if (r != LNV_OK) goto prep_fail;
    }
    if (kept_prop_count > 0u) {
        if (lnv_mul_overflow_size((size_t)kept_prop_count, sizeof(*new_props), &sz)) {
            r = LNV_ERR_LIMIT_EXCEEDED;
            goto prep_fail;
        }
        new_props = (LnvLayoutAppliedProp_ *)lnv_alloc(inst->alloc, sz, LNV_ALIGNOF(LnvLayoutAppliedProp_));
        if (new_props == NULL) { r = LNV_ERR_OUT_OF_MEMORY; goto prep_fail; }
        memset(new_props, 0, sz);
    }
    /* Pre-allocate union(old, new) marked "unknown" (is_binding=true, val_doc=NULL) so Phase 2
     * commit_fail can still converge when rolling back to old_doc (RFC-0015 §6.3 #7). */
    for (i = 0u; i < in->applied_prop_count; ++i) {
        LnvPropId pid = in->applied_props[i].prop_id;
        bool dup = false;
        if (pid == 0u) continue;
        for (j = 0u; j < i; ++j) {
            if (in->applied_props[j].prop_id == pid) { dup = true; break; }
        }
        if (!dup) union_prop_count++;
    }
    if (is_patch) {
        union_prop_count = in->applied_prop_count;
        for (i = 0u; i < sn->prop_count; ++i) {
            LnvPropId pid = prep[i].prop_id;
            bool dup = false;
            if (prep[i].skip || pid == 0u) continue;
            for (j = 0u; j < in->applied_prop_count; ++j) {
                if (in->applied_props[j].prop_id == pid) { dup = true; break; }
            }
            if (!dup) {
                for (j = 0u; j < i; ++j) {
                    if (!prep[j].skip && prep[j].prop_id == pid) { dup = true; break; }
                }
            }
            if (!dup) union_prop_count++;
        }
    }
    if (is_patch && union_prop_count > 0u) {
        uint32_t fp_idx = 0u;
        fail_props = (LnvLayoutAppliedProp_ *)lnv_alloc_array(inst->alloc, union_prop_count, sizeof(*fail_props),
                                                              LNV_ALIGNOF(LnvLayoutAppliedProp_));
        if (fail_props == NULL) { r = LNV_ERR_OUT_OF_MEMORY; goto prep_fail; }
        memset(fail_props, 0, (size_t)union_prop_count * sizeof(*fail_props));
        for (i = 0u; i < in->applied_prop_count; ++i) {
            LnvPropId pid = in->applied_props[i].prop_id;
            bool dup = false;
            if (pid == 0u) continue;
            for (j = 0u; j < fp_idx; ++j) {
                if (fail_props[j].prop_id == pid) { dup = true; break; }
            }
            if (!dup) {
                fail_props[fp_idx].prop_id = pid;
                fail_props[fp_idx].is_binding = true;
                fp_idx++;
            }
        }
        for (i = 0u; i < sn->prop_count; ++i) {
            LnvPropId pid = prep[i].prop_id;
            bool dup = false;
            if (prep[i].skip || pid == 0u) continue;
            for (j = 0u; j < fp_idx; ++j) {
                if (fail_props[j].prop_id == pid) { dup = true; break; }
            }
            if (!dup) {
                fail_props[fp_idx].prop_id = pid;
                fail_props[fp_idx].is_binding = true;
                fp_idx++;
            }
        }
    }
    if (sn->event_count > 0u) {
        if (lnv_mul_overflow_size((size_t)sn->event_count, sizeof(*new_events), &sz)) {
            r = LNV_ERR_LIMIT_EXCEEDED;
            goto prep_fail;
        }
        new_events = (LnvLayoutEventSub_ **)lnv_alloc(inst->alloc, sz, LNV_ALIGNOF(LnvLayoutEventSub_ *));
        if (new_events == NULL) { r = LNV_ERR_OUT_OF_MEMORY; goto prep_fail; }
        memset(new_events, 0, sz);
        for (i = 0u; i < sn->event_count; ++i) {
            const LnvlSemaEventAssign *ea = &doc->sema->event_assigns[sn->event_start + i];
            LnvLayoutEventSub_ *es = (LnvLayoutEventSub_ *)lnv_alloc(inst->alloc, sizeof(*es),
                                                                     LNV_ALIGNOF(LnvLayoutEventSub_));
            if (es == NULL) { r = LNV_ERR_OUT_OF_MEMORY; goto prep_fail; }
            memset(es, 0, sizeof(*es));
            es->inst = inst;
            es->ui_node = in->ui_node;
            es->doc = doc;
            es->target_str = ea->target_str;
            es->is_cmd = (ea->is_cmd != 0u);
            new_events[i] = es;
        }
    }

    /* Assign non-colliding slot IDs and subscribe new slots BEFORE any mutation. */
    if (style_slot != NULL) {
        bind_slot_assign_id_(inst, style_slot);
        r = bind_slot_sub_model_(inst, style_slot, scope->repeat_prefix, scope->frame);
        if (r != LNV_OK) goto prep_fail;
    }
    for (i = 0u; i < sn->prop_count; ++i) {
        if (prep[i].slot != NULL) {
            bind_slot_assign_id_(inst, prep[i].slot);
            if (prep[i].slot->kind != LNV_LAYOUT_BIND_KIND_TWOWAY) {
                r = bind_slot_sub_model_(inst, prep[i].slot, scope->repeat_prefix, scope->frame);
                if (r != LNV_OK) goto prep_fail;
            }
        }
    }

    /* Phase 2 (Commit): all validation, layout allocations, and model subscriptions succeeded.
     * Add newly introduced classes, swap theme, and update node name BEFORE mutating props/bindings,
     * rolling back added classes and theme on any failure so name and content stay consistent. */
    {
        uint32_t classes_attempted = 0u;
        bool theme_swapped = false;
        const char *cur_id = lnv_node_name(inst->ui, in->ui_node);
        bool same_id = (cur_id == NULL && new_id == NULL) ||
                       (cur_id != NULL && new_id != NULL && strcmp(cur_id, new_id) == 0);
        for (i = 0u; i < sn->class_count; ++i) {
            bool had = false;
            for (j = 0u; j < in->applied_class_count; ++j) {
                if (strcmp(in->applied_classes[j], new_classes[i]) == 0) { had = true; break; }
            }
            classes_attempted = i + 1u;
            if (had) continue;
            r = lnv_node_add_class(inst->ui, in->ui_node, new_classes[i]);
            if (r != LNV_OK) {
                uint32_t k;
                for (k = 0u; k < i; ++k) {
                    bool was = false;
                    for (j = 0u; j < in->applied_class_count; ++j) {
                        if (strcmp(in->applied_classes[j], new_classes[k]) == 0) { was = true; break; }
                    }
                    if (!was) (void)lnv_node_remove_class(inst->ui, in->ui_node, new_classes[k]);
                }
                goto prep_fail;
            }
        }
        if (replace_theme) {
            r = lnv_node_set_theme(inst->ui, in->ui_node, new_th);
            if (r != LNV_OK) {
                uint32_t k;
                for (k = 0u; k < classes_attempted; ++k) {
                    bool was = false;
                    for (j = 0u; j < in->applied_class_count; ++j) {
                        if (strcmp(in->applied_classes[j], new_classes[k]) == 0) { was = true; break; }
                    }
                    if (!was) (void)lnv_node_remove_class(inst->ui, in->ui_node, new_classes[k]);
                }
                goto prep_fail;
            }
            theme_swapped = true;
        }
        if (!same_id) {
            r = lnv_node_set_name(inst->ui, in->ui_node, new_id);
            if (r != LNV_OK) {
                uint32_t k;
                if (theme_swapped) {
                    (void)lnv_node_set_theme(inst->ui, in->ui_node, in->local_theme);
                }
                for (k = 0u; k < classes_attempted; ++k) {
                    bool was = false;
                    for (j = 0u; j < in->applied_class_count; ++j) {
                        if (strcmp(in->applied_classes[j], new_classes[k]) == 0) { was = true; break; }
                    }
                    if (!was) (void)lnv_node_remove_class(inst->ui, in->ui_node, new_classes[k]);
                }
                goto prep_fail;
            }
        }
        if (theme_swapped) {
            if (in->local_theme != NULL) lnv_theme_release(in->local_theme);
            in->local_theme = new_th;
            new_th = NULL;
        }
    }
    for (i = 0u; i < in->applied_class_count; ++i) {
        bool still = false;
        for (j = 0u; j < sn->class_count; ++j) {
            if (strcmp(in->applied_classes[i], new_classes[j]) == 0) { still = true; break; }
        }
        if (!still) (void)lnv_node_remove_class(inst->ui, in->ui_node, in->applied_classes[i]);
    }
    if (in->applied_classes != NULL) {
        for (i = 0u; i < in->applied_class_count; ++i) rt_strfree_(inst->alloc, in->applied_classes[i]);
        lnv_free(inst->alloc, in->applied_classes, (size_t)in->applied_class_count * sizeof(char *),
                 LNV_ALIGNOF(char *));
    }
    in->applied_classes = new_classes;
    in->applied_class_count = sn->class_count;
    new_classes = NULL;

    /* Install new UI bindings before clearing removed or writing static props so even an internal
     * OOM inside lnv_node_bind leaves static properties untouched and retryable. */
    committed_props = true;
    if (out_committed != NULL) *out_committed = true;
    if (is_patch) {
        in->scope_frame = scope->frame;
        in->id_override = scope->id_override;
    }
    {
        uint32_t np_idx = 0u;
        inst_node_clear_bindings_(inst, in, false);
        if (style_slot != NULL) {
            style_slot->owner = in;
            style_slot->next_owner = in->first_bind;
            in->first_bind = style_slot;
            style_slot = NULL;
        }
        for (i = 0u; i < sn->prop_count; ++i) {
            LnvPropId pid = prep[i].prop_id;
            if (prep[i].skip || prep[i].slot == NULL) continue;
            {
                LnvLayoutBindSlot_ *slot = prep[i].slot;
                LnvBindingDesc bd = lnv_binding_desc_default();
                prep[i].slot = NULL;
                slot->owner = in;
                if (slot->kind == LNV_LAYOUT_BIND_KIND_TWOWAY) {
                    if (inst->model != NULL) {
                        const LnvlSemaBcod *bc = &doc->sema->bcods[slot->bcod_or_val_idx];
                        char pbuf[LNVL_BIND_MAX_PATH_BYTES + 16u];
                        r = path_join_(pbuf, sizeof(pbuf),
                                       rt_doc_str_(doc, doc->sema->u32_pool[bc->dep_start]),
                                       scope->repeat_prefix, NULL, NULL);
                        if (r == LNV_OK) {
                            bd.model = inst->model;
                            bd.path = pbuf;
                            bd.mode = LNV_BINDING_TWO_WAY;
                            bd.convert = twoway_convert_cb_;
                            bd.user = slot;
                            r = lnv_node_bind(inst->ui, in->ui_node, pid, &bd, &slot->ui_bind_sub);
                        }
                    } else {
                        r = apply_twoway_fallback_(inst, in, slot, &prep[i].pinfo, scope,
                                                   &doc->sema->prop_assigns[sn->prop_start + i]);
                    }
                } else {
                    bool is_param_tw = false;
                    if (slot->kind == LNV_LAYOUT_BIND_KIND_PARAM && prop_accepts_twoway_(&prep[i].pinfo)) {
                        const LnvlSemaVal *psv = &doc->sema->vals[slot->bcod_or_val_idx];
                        is_param_tw = (psv->kind == LNVL_VALP_PARAM) &&
                                      param_twoway_target_(scope->frame, psv->u.param_slot, NULL, NULL, NULL);
                    }
                    bd.model = &inst->proxy_model;
                    bd.path = slot->proxy_path;
                    bd.mode = is_param_tw ? LNV_BINDING_TWO_WAY : LNV_BINDING_ONE_WAY;
                    r = lnv_node_bind(inst->ui, in->ui_node, pid, &bd, &slot->ui_bind_sub);
                }
                if (r != LNV_OK) {
                    /* Never link a half-initialized slot (ui_bind_sub == 0) into in->first_bind. */
                    slot->owner = NULL;
                    bind_slot_destroy_(inst, slot);
                    if (r == LNV_ERR_INVALID_ARGUMENT) {
                        /* RFC-0015 §4.3 / KI-2177: skip a binding whose initial model value cannot convert. */
                        lnv_log_write(lnv_context_log_sink(inst->ctx), LNV_LOG_WARN, "layout", NULL, 0,
                                      "skipping binding for property '%s': initial value conversion failed (RFC-0015 §4.3)",
                                      prep[i].pinfo.name != NULL ? prep[i].pinfo.name : "?");
                        r = LNV_OK;
                        continue;
                    }
                    goto commit_fail;
                }
                slot->next_owner = in->first_bind;
                in->first_bind = slot;
                new_props[np_idx].prop_id = pid;
                new_props[np_idx].val_doc = doc;
                new_props[np_idx].val_idx = prep[i].val_or_bcod;
                new_props[np_idx].is_binding = true;
                np_idx++;
                if (is_patch && stats != NULL) stats->properties_updated++;
            }
        }
        if (is_patch) {
            for (i = 0u; i < in->applied_prop_count; ++i) {
                bool kept = false;
                if (in->applied_props[i].prop_id == 0u) continue;
                for (j = 0u; j < sn->prop_count; ++j) {
                    if (prep[j].prop_id == in->applied_props[i].prop_id) { kept = true; break; }
                }
                if (!kept) {
                    (void)lnv_node_clear(inst->ui, in->ui_node, in->applied_props[i].prop_id);
                    if (stats != NULL) stats->properties_updated++;
                }
            }
        }
        for (i = 0u; i < sn->prop_count; ++i) {
            LnvPropId pid = prep[i].prop_id;
            if (prep[i].skip_kept) {   /* like after a failure: something is set, with no document to compare it with */
                new_props[np_idx].prop_id = pid;
                new_props[np_idx].is_binding = true;
                np_idx++;
            }
            if (prep[i].skip || prep[i].is_binding) continue;
            if (prep[i].unchanged) { /* not a tr() or a parameter: those are always set again */
                new_props[np_idx].prop_id = pid;
                new_props[np_idx].val_doc = doc;
                new_props[np_idx].val_idx = prep[i].val_or_bcod;
                new_props[np_idx].is_binding = false;
                np_idx++;
            } else {
                if (prep[i].clear_prop) {
                    r = lnv_node_clear(inst->ui, in->ui_node, pid);
                } else {
                    r = lnv_node_set(inst->ui, in->ui_node, pid, &prep[i].val);
                }
                if (r == LNV_ERR_INVALID_ARGUMENT) {
                    layout_emit_not_settable_(inst, doc, &doc->sema->prop_assigns[sn->prop_start + i], in->ui_node, pid);
                    new_props[np_idx].prop_id = 0u;
                    if (prep[i].text_hash != 0u) { /* it may be right in another language */
                        new_props[np_idx].prop_id = pid;
                        new_props[np_idx].text_hash = rt_text_hash_as_is_(inst->ui, in->ui_node, pid);
                        new_props[np_idx].val_doc = doc;
                        new_props[np_idx].val_idx = prep[i].val_or_bcod;
                        new_props[np_idx].is_binding = false;
                    }
                    np_idx++;
                    r = LNV_OK;
                    continue;
                }
                if (r != LNV_OK) goto commit_fail;
                new_props[np_idx].prop_id = pid;
                new_props[np_idx].text_hash = prep[i].text_hash;
                new_props[np_idx].val_doc = doc;
                new_props[np_idx].val_idx = prep[i].val_or_bcod;
                new_props[np_idx].is_binding = false;
                np_idx++;
                if (is_patch && stats != NULL) stats->properties_updated++;
            }
        }
        for (i = 0u; i < sn->prop_count; ++i) {
            LnvPropId pid = prep[i].prop_id;
            if (prep[i].skip || !prep[i].is_onetime) continue;
            r = apply_onetime_binding_(inst, in, doc, pid, &prep[i].pinfo, prep[i].val_or_bcod, scope,
                                       &new_props[np_idx]);
            if (r != LNV_OK) goto commit_fail;
            new_props[np_idx].prop_id = pid;
            new_props[np_idx].val_doc = doc;
            new_props[np_idx].val_idx = prep[i].val_or_bcod;
            new_props[np_idx].is_binding = true;
            np_idx++;
            if (is_patch && stats != NULL) stats->properties_updated++;
        }
    }

    if (in->applied_props != NULL) {
        lnv_free(inst->alloc, in->applied_props, (size_t)in->applied_prop_count * sizeof(LnvLayoutAppliedProp_),
                 LNV_ALIGNOF(LnvLayoutAppliedProp_));
    }
    in->applied_props = new_props;
    in->applied_prop_count = kept_prop_count;
    new_props = NULL;
    swapped_applied = true;

    inst_node_clear_events_(inst, in);
    if (sn->event_count > 0u) {
        in->event_subs = new_events;
        in->event_sub_count = sn->event_count;
        new_events = NULL;
        for (i = 0u; i < sn->event_count; ++i) {
            LnvLayoutEventSub_ *es = in->event_subs[i];
            r = lnv_node_on(inst->ui, in->ui_node, new_ev_types[i], 0u, layout_event_forwarder_, es, &es->ui_sub);
            if (r != LNV_OK) {
                inst_node_clear_events_(inst, in);
                goto commit_fail;
            }
        }
    }

    r = LNV_OK;
    goto cleanup;

commit_fail:
    if (committed_props && !swapped_applied) {
        /* Preserve union(old, new) marked "unknown" (is_binding=true, val_doc=NULL) so a retry
         * with either new_doc or old_doc re-applies present props and clears absent ones (44-G). */
        if (in->applied_props != NULL) {
            lnv_free(inst->alloc, in->applied_props, (size_t)in->applied_prop_count * sizeof(LnvLayoutAppliedProp_),
                     LNV_ALIGNOF(LnvLayoutAppliedProp_));
        }
        in->applied_props = fail_props;
        in->applied_prop_count = union_prop_count;
        fail_props = NULL;
    }
prep_fail:
cleanup:
    if (style_slot != NULL) bind_slot_destroy_(inst, style_slot);
    if (new_th != NULL) lnv_theme_release(new_th);
    if (new_classes != NULL) {
        for (i = 0u; i < sn->class_count; ++i) rt_strfree_(inst->alloc, new_classes[i]);
        lnv_free(inst->alloc, new_classes, (size_t)sn->class_count * sizeof(char *), LNV_ALIGNOF(char *));
    }
    if (prep != NULL) {
        for (i = 0u; i < sn->prop_count; ++i) {
            if (prep[i].slot != NULL) bind_slot_destroy_(inst, prep[i].slot);
            if (prep[i].tr_owned != NULL) {
                lnv_free(inst->alloc, prep[i].tr_owned, prep[i].tr_owned_cap, 1u);
            }
            if (prep[i].stops_owned != NULL) {
                lnv_free(inst->alloc, prep[i].stops_owned,
                         prep[i].stops_owned_bytes,
                         LNV_ALIGNOF(LnvGradientStop));
            }
            if (prep[i].tracks_owned != NULL) {
                lnv_free(inst->alloc, prep[i].tracks_owned,
                         (size_t)prep[i].tracks_owned_count * sizeof(LnvGridTrack),
                         LNV_ALIGNOF(LnvGridTrack));
            }
        }
        if (prep != prep_stack) {
            lnv_free(inst->alloc, prep, (size_t)sn->prop_count * sizeof(*prep),
                     LNV_ALIGNOF(LnvLayoutPrepProp_));
        }
    }
    if (new_props != NULL) {
        lnv_free(inst->alloc, new_props, (size_t)kept_prop_count * sizeof(*new_props),
                 LNV_ALIGNOF(LnvLayoutAppliedProp_));
    }
    if (fail_props != NULL) {
        lnv_free(inst->alloc, fail_props, (size_t)union_prop_count * sizeof(*fail_props),
                 LNV_ALIGNOF(LnvLayoutAppliedProp_));
    }
    if (new_events != NULL) {
        for (i = 0u; i < sn->event_count; ++i) {
            if (new_events[i] != NULL) {
                lnv_free(inst->alloc, new_events[i], sizeof(LnvLayoutEventSub_), LNV_ALIGNOF(LnvLayoutEventSub_));
            }
        }
        lnv_free(inst->alloc, new_events, (size_t)sn->event_count * sizeof(*new_events),
                 LNV_ALIGNOF(LnvLayoutEventSub_ *));
    }
    if (new_ev_types != NULL) {
        lnv_free(inst->alloc, new_ev_types, (size_t)sn->event_count * sizeof(*new_ev_types),
                 LNV_ALIGNOF(LnvUiEventType));
    }
    return r;
}

static void frame_list_free_(const LnvAllocator *alloc, LnvLayoutParamFrame_ *head)
{
    while (head != NULL) {
        LnvLayoutParamFrame_ *nxt = head->next;
        frame_free_(alloc, head);
        head = nxt;
    }
}

/* ==== Node Destruction ======================================================================= */

static void inst_node_destroy_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *in, bool destroy_ui_nodes)
{
    LnvLayoutInstNode_ *c;
    uint32_t i;
    if (in == NULL) return;

    /* Detach from deferred structural sync queue before freeing so queued nodes never dangle. */
    sync_queue_remove_(inst, in);

    /* Destroy children first (cancelling all model/UI subscriptions cleanly). */
    c = in->first_child;
    while (c != NULL) {
        LnvLayoutInstNode_ *nxt = c->next_sibling;
        c->parent = NULL;
        c->prev_sibling = NULL;
        c->next_sibling = NULL;
        /* If parent WIDGET destroys its UI subtree, children don't need individual lnv_node_destroy. */
        inst_node_destroy_(inst, c, destroy_ui_nodes && in->kind != LNV_LAYOUT_INST_KIND_WIDGET);
        c = nxt;
    }
    in->first_child = NULL;
    in->last_child = NULL;

    if (in->machine != NULL) lnv_layout_machine_code_()->detach(inst, in, true);
    inst_node_clear_bindings_(inst, in, false);
    inst_node_clear_events_(inst, in);

    if (in->local_theme != NULL) {
        if (in->ui_node.id != 0u && lnv_node_is_valid(inst->ui, in->ui_node)) {
            (void)lnv_node_set_theme(inst->ui, in->ui_node, NULL);
        }
        lnv_theme_release(in->local_theme);
        in->local_theme = NULL;
    }
    if (destroy_ui_nodes && in->kind == LNV_LAYOUT_INST_KIND_WIDGET && in->ui_node.id != 0u) {
        if (lnv_node_is_valid(inst->ui, in->ui_node)) {
            lnv_node_destroy(inst->ui, in->ui_node);
        }
        in->ui_node.id = 0u;
    }

    if (in->applied_props != NULL) {
        lnv_free(inst->alloc, in->applied_props, (size_t)in->applied_prop_count * sizeof(LnvLayoutAppliedProp_),
                 LNV_ALIGNOF(LnvLayoutAppliedProp_));
    }
    if (in->applied_classes != NULL) {
        for (i = 0u; i < in->applied_class_count; ++i) rt_strfree_(inst->alloc, in->applied_classes[i]);
        lnv_free(inst->alloc, in->applied_classes, (size_t)in->applied_class_count * sizeof(char *), LNV_ALIGNOF(char *));
    }
    frame_list_free_(inst->alloc, in->param_frames);
    in->param_frames = NULL;
    rt_strfree_(inst->alloc, in->stable_key);
    rt_strfree_(inst->alloc, in->owned_repeat_prefix);
    if (inst->live_node_count > 0u) inst->live_node_count--;
    lnv_free(inst->alloc, in, sizeof(*in), LNV_ALIGNOF(LnvLayoutInstNode_));
}

static uint32_t inst_node_depth_(const LnvLayoutInstNode_ *in)
{
    uint32_t d = 0u;
    const LnvLayoutInstNode_ *cur = (in != NULL) ? in->parent : NULL;
    while (cur != NULL && d < LNVL_MAX_NESTING_DEPTH) {
        d++;
        cur = cur->parent;
    }
    return d;
}

/* ==== `when` & Inline Style Reactive Sync ==================================================== */

static LnvResult eval_when_cond_(LnvLayoutInstance *inst, const LnvLayoutDoc *doc, const LnvlSemaNode *sn,
                                 const char *repeat_prefix, int32_t repeat_index,
                                 LnvLayoutParamFrame_ *pf, LnvNode ui_at, LnvLayoutBindSlot_ *err_slot,
                                 bool *out_active)
{
    uint32_t steps = 0u;
    if (sn->when_is_bind) {
        const LnvlSemaBcod *bc = &doc->sema->bcods[sn->when_val_or_bcod];
        LnvLayoutVmEvalEnv_ env;
        LnvLayoutBVal_ bv;
        LnvResult er = frame_refresh_(inst, pf, bcod_param_mask_(doc->sema, bc), ui_at, 0u, err_slot,
                                      &steps, true, 0u, NULL);
        if (inst->destroying || inst->destroy_pending) return LNV_ERR_PRECONDITION;
        if (er == LNV_ERR_OUT_OF_MEMORY) return er;
        if (er != LNV_OK) { *out_active = false; return LNV_OK; }
        memset(&env, 0, sizeof(env));
        env.doc = doc->sema;
        env.model = inst->model;
        env.repeat_prefix = repeat_prefix;
        env.repeat_index = repeat_index;
        env.param_vals = (pf != NULL) ? pf->vals : NULL;
        env.param_count = (pf != NULL) ? pf->count : 0u;
        env.steps = &steps;
        inst->eval_depth++;
        er = lnv_layout_vm_eval_(&inst->vm, &env, bc, &bv);
        inst->eval_depth--;
        if (inst->destroying || inst->destroy_pending) return LNV_ERR_PRECONDITION;
        if (er == LNV_ERR_OUT_OF_MEMORY) return er;
        *out_active = (er == LNV_OK) && lnv_layout_bval_truthy_(&bv);
        return LNV_OK;
    }
    *out_active = true;
    if (sn->when_val_or_bcod < doc->sema->val_count) {
        const LnvlSemaVal *sv = &doc->sema->vals[sn->when_val_or_bcod];
        if (sv->kind == LNVL_VALP_PARAM) {
            uint32_t ps = sv->u.param_slot;
            LnvResult er = frame_refresh_(inst, pf, ps < 64u ? (1ull << ps) : 0ull, ui_at, 0u, err_slot,
                                          &steps, true, 0u, NULL);
            if (inst->destroying || inst->destroy_pending) return LNV_ERR_PRECONDITION;
            if (er == LNV_ERR_OUT_OF_MEMORY) return er;
            if (er != LNV_OK || pf == NULL || ps >= pf->count || pf->vals[ps].type == LNV_VALUE_NONE) {
                *out_active = false;
            } else if (pf->vals[ps].type == LNV_VALUE_BOOL) {
                *out_active = pf->vals[ps].u.b;
            } else {
                *out_active = true;
            }
            return LNV_OK;
        }
        *out_active = (sv->kind == LNVL_VALP_BOOL) ? sv->u.b : (sv->kind != LNVL_VALP_NONE);
    }
    return LNV_OK;
}

/* ==== State Machines (RFC-0058 §7) =========================================================== */

/* Whatever is not a constant is an input of the machine, and a binding slot of the node that has it. */
struct LnvLayoutMachine_ {
    LnvLayoutInstance  *inst;
    const LnvLayoutDoc *doc;
    uint32_t            idx;             /* in LnvlSemaDoc::machines */
    LnvSubscription     left, entered;   /* onLeave and onEnter; id 0: no state has one */
};

typedef struct MachineMaker_ {
    LnvLayoutInstance        *inst;
    const LnvLayoutInstNode_ *in;
    const LnvlSemaDoc        *sd;
    const LnvlSemaMachine    *sm;
    LnvArena                  arena;     /* until the machine has a copy of all */
    bool                      own;       /* a value means something in this instance only */
    LnvResult                 r;
} MachineMaker_;

/* `count` zeroed items; the counts have been checked with the document. NULL also if there are none. */
static void *maker_alloc_(MachineMaker_ *k, uint32_t count, size_t size, size_t align)
{
    void *p;
    if (count == 0u || k->r != LNV_OK) return NULL;
    p = lnv_arena_alloc_zero(&k->arena, (size_t)count * size, align);
    if (p == NULL) k->r = LNV_ERR_OUT_OF_MEMORY;
    return p;
}

#define MAKER_NEW_(K, T, COUNT) ((T *)maker_alloc_((K), (COUNT), sizeof(T), LNV_ALIGNOF(T)))

static const char *maker_prop_name_(const MachineMaker_ *k, uint32_t sym) { return k->sd->strings[k->sd->syms[sym].name_str]; }
static const char *maker_target_(const MachineMaker_ *k, uint32_t str) { return str != 0u ? k->sd->strings[str] : NULL; }

static void maker_fail_(MachineMaker_ *k, LnvPropId prop, LnvResult r, const char *what, const char *name)
{
    char msg[192];
    if (k->r != LNV_OK) return;
    k->r = r;
    if (r == LNV_ERR_OUT_OF_MEMORY) return;
    snprintf(msg, sizeof(msg), "a state machine: %s '%.64s'", what, name);
    layout_emit_prop_diag_(k->inst, k->in->ui_node, prop, r, msg);
}

static LnvPropId maker_prop_(MachineMaker_ *k, uint32_t sym, LnvPropertyInfo *out)
{
    const char *name = maker_prop_name_(k, sym);
    LnvPropId id = 0u;
    LnvResult r = lnv_ui_find_property(k->inst->ui, name, &id);
    if (r == LNV_OK) r = lnv_ui_property_info(k->inst->ui, id, out);
    if (r != LNV_OK) maker_fail_(k, 0u, r, "no widget here has the property", name);
    return id;
}

/* What does not come from the document alone is only right in this instance. */
static void maker_value_(MachineMaker_ *k, uint32_t sym, uint32_t val, LnvValue *out)
{
    const LnvlSemaDoc *sd = k->sd;
    const LnvlSemaVal *sv = &sd->vals[val];
    const uint32_t stop_count = sv->kind == LNVL_VALP_BRUSH && sv->u.brush.brush_type != 0u && !sv->u.brush.wide ? sv->u.brush.stop_count : 0u;
    const uint32_t track_count = sv->kind == LNVL_VALP_TRACKS ? sv->u.list.count : 0u;
    LnvPropertyInfo info;
    LnvGradientStop *stops;
    LnvGridTrack *tracks;
    LnvPropId id;
    LnvResult r;
    memset(out, 0, sizeof(*out));
    memset(&info, 0, sizeof(info));
    id = maker_prop_(k, sym, &info);
    stops = MAKER_NEW_(k, LnvGradientStop, stop_count);
    tracks = MAKER_NEW_(k, LnvGridTrack, track_count);
    if (k->r != LNV_OK) return;
    r = lnv_layout_sema_val_to_ui_ex_(sd, sv, info.type, &info, k->inst->ui, k->in->ui_node, NULL, &k->inst->hooks, NULL, NULL, NULL, 0u, stops,
                                      stop_count, tracks, track_count, NULL, out);
    if (r == LNV_OK && out->type != info.type &&
        !(out->type == LNV_VALUE_COLOR_WIDE && (info.type == LNV_VALUE_COLOR || info.type == LNV_VALUE_BRUSH))) {
        r = LNV_ERR_INVALID_ARGUMENT;
    }
    if (r != LNV_OK) maker_fail_(k, id, r, "not a value for the property", info.name);
    if (sv->kind == LNVL_VALP_IMAGE || sv->kind == LNVL_VALP_COMMAND ||
        ((sv->kind == LNVL_VALP_ENUM || sv->kind == LNVL_VALP_FLAGS) && id >= LNV_UI_CUSTOM_ID_FIRST)) {
        k->own = true;
    }
}

static LnvMachineTiming maker_timing_(const LnvlSemaMachTiming *t)
{
    LnvMachineTiming m;
    m.delay_ns = t->delay_ns;
    m.duration_ns = t->duration_ns;
    m.easing = lnv_layout_make_easing_(t->ease_kind, t->step_jump, t->step_count, t->bezier);
    m.use_spring = t->use_spring != 0u;
    m.spring = lnv_spring_from_ratio(t->ratio, t->stiffness);
    return m;
}

static const LnvMachinePropertyTiming *maker_part_timings_(MachineMaker_ *k, uint32_t start, uint32_t count)
{
    LnvMachinePropertyTiming *list = MAKER_NEW_(k, LnvMachinePropertyTiming, count);
    uint32_t i;
    for (i = 0u; list != NULL && i < count; ++i) {
        const LnvlSemaMachPartTiming *p = &k->sd->mach_part_timings[start + i];
        list[i].target = maker_target_(k, p->target_str);
        list[i].property = maker_prop_name_(k, p->sym_prop);
        list[i].timing = maker_timing_(&p->timing);
    }
    return list;
}

/* The names are for people, in the inspector and in the log: "#3 pull.distance", and for a condition "#4 to armed [pull.held]" - where it
 * leads and the first path that it looks at. */
static void maker_input_(MachineMaker_ *k, uint32_t i, LnvMachineInput *out)
{
    const LnvlSemaDoc *sd = k->sd;
    const LnvlSemaMachInput *si = &sd->mach_inputs[k->sm->input_start + i];
    const char *path = "", *to = NULL;
    char *name;
    uint32_t g;
    if (si->kind == LNVL_MACH_INPUT_TRIGGER) {
        out->name = sd->strings[si->val_or_bcod];
        out->trigger = true;
        return;
    }
    if (si->is_bind != 0u && sd->bcods[si->val_or_bcod].dep_count > 0u) path = sd->strings[sd->u32_pool[sd->bcods[si->val_or_bcod].dep_start]];
    if (strlen(path) > 100u) path = "";
    for (g = 0u; to == NULL && si->kind == LNVL_MACH_INPUT_CONDITION && g < k->sm->go_count; ++g) {
        const LnvlSemaMachGo *go = &sd->mach_gos[k->sm->go_start + g];
        if (go->when_input == i) to = sd->strings[sd->mach_states[k->sm->state_start + go->to].name_str];
    }
    if (to != NULL && strlen(to) > 100u) to = NULL;
    out->name = name = MAKER_NEW_(k, char, 224u);
    if (name == NULL) return;
    if (to != NULL) snprintf(name, 224u, path[0] != '\0' ? "#%u to %s [%s]" : "#%u to %s", (unsigned)i, to, path);
    else snprintf(name, 224u, path[0] != '\0' ? "#%u %s" : "#%u", (unsigned)i, path);
    if (si->kind == LNVL_MACH_INPUT_CONDITION) {
        out->initial = lnv_value_bool(false);
    } else { /* for its type; the value comes with the binding */
        LnvPropertyInfo info;
        memset(&info, 0, sizeof(info));
        (void)maker_prop_(k, si->sym_prop, &info);
        out->initial.type = info.type;
    }
}

static void maker_play_(MachineMaker_ *k, const LnvlSemaMachPlay *p, LnvMachineTrack *out)
{
    LnvKeyframe *keys = MAKER_NEW_(k, LnvKeyframe, p->key_count);
    uint32_t i;
    out->target = maker_target_(k, p->target_str);
    out->property = maker_prop_name_(k, p->sym_prop);
    out->keyframes = keys;
    out->keyframe_count = p->key_count;
    out->offset_ns = p->delay_ns;
    out->duration_ns = p->duration_ns;
    out->repeat_count = p->times == 0u ? LNV_ANIM_REPEAT_INFINITE : p->times - 1u;
    out->essential = p->essential != 0u;
    for (i = 0u; keys != NULL && i < p->key_count && k->r == LNV_OK; ++i) {
        const LnvlSemaMachKey *key = &k->sd->mach_keys[p->key_start + i];
        LnvLengthUnit unit = LNV_UNIT_DP;
        LnvValue v;
        maker_value_(k, p->sym_prop, key->val_idx, &v);
        if (k->r == LNV_OK && (!lnv_uival_to_anim_(&v, &keys[i].value, &unit) || unit != LNV_UNIT_DP)) {
            maker_fail_(k, 0u, LNV_ERR_INVALID_ARGUMENT, "these keyframes cannot be for the property", out->property);
        }
        keys[i].time_norm = key->at;
        keys[i].easing = lnv_layout_make_easing_(p->ease_kind, p->step_jump, p->step_count, p->bezier);
    }
}

static void maker_state_(MachineMaker_ *k, const LnvlSemaMachState *s, const LnvMachineInput *inputs, LnvMachineState *out)
{
    LnvMachineSetter *sets = MAKER_NEW_(k, LnvMachineSetter, s->set_count);
    LnvMachineTrack *plays = MAKER_NEW_(k, LnvMachineTrack, s->play_count);
    uint32_t i;
    out->name = k->sd->strings[s->name_str];
    out->setters = sets;
    out->setter_count = s->set_count;
    out->tracks = plays;
    out->track_count = s->play_count;
    for (i = 0u; sets != NULL && i < s->set_count && k->r == LNV_OK; ++i) {
        const LnvlSemaMachSet *e = &k->sd->mach_sets[s->set_start + i];
        sets[i].target = maker_target_(k, e->target_str);
        sets[i].property = maker_prop_name_(k, e->sym_prop);
        if (e->input != LNVL_SEMA_MACH_NONE) sets[i].input = inputs[e->input].name;
        else maker_value_(k, e->sym_prop, e->val_idx, &sets[i].value);
    }
    for (i = 0u; plays != NULL && i < s->play_count && k->r == LNV_OK; ++i) maker_play_(k, &k->sd->mach_plays[s->play_start + i], &plays[i]);
}

static void maker_go_(MachineMaker_ *k, const LnvlSemaMachGo *g, const LnvMachineInput *inputs, const LnvMachineState *states,
                      LnvMachineTransition *out)
{
    out->from = g->from != LNVL_SEMA_MACH_NONE ? states[g->from].name : NULL;
    out->to = states[g->to].name;
    out->trigger = g->on_input != LNVL_SEMA_MACH_NONE ? inputs[g->on_input].name : NULL;
    out->states = g->states;
    out->after_ns = g->after_ns == LNVL_SEMA_MACH_PLAYED ? LNV_MACHINE_AFTER_TRACKS : g->after_ns == LNVL_SEMA_MACH_NEVER ? LNV_MACHINE_ONLY_GO : g->after_ns;
    if (g->when_input != LNVL_SEMA_MACH_NONE) {
        LnvMachineTest *test = MAKER_NEW_(k, LnvMachineTest, 1u);
        if (test == NULL) return;
        test->input = inputs[g->when_input].name;
        test->op = LNV_MACHINE_EQ;
        test->number = 1.0f;
        out->tests = test;
        out->test_count = 1u;
    }
    if (g->has_timing != 0u) {
        LnvMachineTiming *t = MAKER_NEW_(k, LnvMachineTiming, 1u);
        if (t == NULL) return;
        *t = maker_timing_(&g->timing);
        out->timing = t;
    }
    out->property_timings = maker_part_timings_(k, g->part_start, g->part_count);
    out->property_timing_count = g->part_count;
}

/* The machine of the document for `in`: for the caller to release, if *out_own; else the document has it. */
static LnvResult machine_of_(LnvLayoutInstance *inst, const LnvLayoutInstNode_ *in, const LnvUiMachineBridge_ *bridge, uint32_t idx,
                             LnvMachine **out, bool *out_own)
{
    LnvLayoutMachines_ *all = in->source_doc->machines;
    const bool same_ctx = (inst->ctx == in->source_doc->ctx);
    LnvMachineDesc d = lnv_machine_desc_default();
    LnvMachineInput *inputs;
    LnvMachineState *states;
    LnvMachineTransition *gos;
    MachineMaker_ k;
    uint32_t i;
    *out_own = false;
    /* Only share cached machines within the document's own LnvContext so another context's allocator
     * is never pinned to doc->machines beyond that context's lifetime. */
    if (same_ctx) {
        *out = (LnvMachine *)lnv_atomic_load_ptr(&all->made[idx], LNV_ORDER_ACQUIRE);
        if (*out != NULL) return LNV_OK;
    }

    memset(&k, 0, sizeof(k));
    k.inst = inst;
    k.in = in;
    k.sd = in->source_doc->sema;
    k.sm = &k.sd->machines[idx];
    lnv_arena_init(&k.arena, inst->alloc, 4096u, 0u);
    inputs = MAKER_NEW_(&k, LnvMachineInput, k.sm->input_count);
    states = MAKER_NEW_(&k, LnvMachineState, k.sm->state_count);
    gos = MAKER_NEW_(&k, LnvMachineTransition, k.sm->go_count);
    for (i = 0u; i < k.sm->input_count && k.r == LNV_OK; ++i) maker_input_(&k, i, &inputs[i]);
    for (i = 0u; i < k.sm->state_count && k.r == LNV_OK; ++i) maker_state_(&k, &k.sd->mach_states[k.sm->state_start + i], inputs, &states[i]);
    for (i = 0u; i < k.sm->go_count && k.r == LNV_OK; ++i) maker_go_(&k, &k.sd->mach_gos[k.sm->go_start + i], inputs, states, &gos[i]);
    d.states = states;
    d.state_count = k.sm->state_count;
    d.transitions = gos;
    d.transition_count = k.sm->go_count;
    d.inputs = inputs;
    d.input_count = k.sm->input_count;
    d.timing = maker_timing_(&k.sm->timing);
    d.property_timings = maker_part_timings_(&k, k.sm->part_start, k.sm->part_count);
    d.property_timing_count = k.sm->part_count;
    if (k.r == LNV_OK) {
        d.initial = states[k.sm->initial].name;
        k.r = bridge->create(inst->ctx, &d, out);
    }
    lnv_arena_destroy(&k.arena);
    if (k.r != LNV_OK) return k.r;
    if (k.own || !same_ctx) {
        *out_own = true;
    } else {
        void *expected = NULL;
        lnv_atomic_store_ptr(&all->bridge, (void *)(uintptr_t)bridge, LNV_ORDER_RELEASE);
        if (!lnv_atomic_cas_ptr(&all->made[idx], &expected, *out, LNV_ORDER_ACQ_REL)) {
            bridge->release(*out);
            *out = (LnvMachine *)expected;
        }
    }
    return LNV_OK;
}

/* A target: what has the id where the machine has been written. A component goes by the id in its call; what is in it has other ones. */
static LnvNode machine_look_(const LnvLayoutInstNode_ *c, const LnvLayoutParamFrame_ *frame, const char *target)
{
    const LnvLayoutParamFrame_ *f;
    LnvNode node = rt_null_node_();
    for (f = c->param_frames; f != NULL; f = f->next) {
        if (f->outer == frame && strcmp(rt_doc_str_(f->doc, f->doc->sema->nodes[f->comp_node].id_str), target) == 0) return inst_first_live_ui_node_(c);
    }
    if (c->kind == LNV_LAYOUT_INST_KIND_WIDGET && c->scope_frame == frame &&
        strcmp(rt_doc_str_(c->source_doc, c->source_doc->sema->nodes[c->sema_node_idx].id_str), target) == 0) {
        return c->ui_node;
    }
    for (c = c->first_child; c != NULL && node.id == 0u; c = c->next_sibling) node = machine_look_(c, frame, target);
    return node;
}

static LnvNode machine_find_(void *user, const char *target)
{
    const LnvLayoutInstNode_ *in = (const LnvLayoutInstNode_ *)user, *c;
    LnvNode node = rt_null_node_();
    for (c = in->first_child; c != NULL && node.id == 0u; c = c->next_sibling) node = machine_look_(c, in->scope_frame, target);
    return node;
}

/* Gives the machine what the binding says now. An error is LNV_ERR_OUT_OF_MEMORY, or that the instance is going. */
static LnvResult machine_input_eval_(LnvLayoutInstance *inst, LnvLayoutBindSlot_ *s)
{
    const LnvUiMachineBridge_ *bridge = lnv_ui_machine_bridge_(inst->ui);
    const LnvLayoutInstNode_ *in = s->owner;
    LnvValue v;
    LnvResult r;
    memset(&v, 0, sizeof(v));
    if (bridge == NULL) return LNV_OK;
    inst->eval_depth++; /* a value lies in what the next evaluation overwrites */
    if (s->machine_cond) {
        LnvlSemaNode cond;
        bool yes = false;
        memset(&cond, 0, sizeof(cond));
        cond.when_is_bind = s->kind == LNV_LAYOUT_BIND_KIND_PROP ? 1u : 0u;
        cond.when_val_or_bcod = s->bcod_or_val_idx;
        r = eval_when_cond_(inst, s->doc, &cond, in->repeat_prefix, in->repeat_index, in->scope_frame, s->ui_node, s, &yes);
        v = lnv_value_bool(yes);
    } else {
        r = eval_slot_prop_or_tr_(inst, s, &v);
    }
    if (r == LNV_OK) r = bridge->input(inst->ui, s->ui_node, s->machine_input, &v);
    inst->eval_depth--;
    if (inst->destroying || inst->destroy_pending) return LNV_ERR_PRECONDITION;
    if (r == LNV_ERR_OUT_OF_MEMORY) return r;
    if (r != LNV_OK && r != LNV_ERR_NOT_FOUND) { /* without a value it keeps the one that it has, as a property does */
        rt_notify_eval_error_(inst, s, r, "a state machine: the property does not take this value");
        if (inst->destroying || inst->destroy_pending) return LNV_ERR_PRECONDITION;
    }
    return LNV_OK;
}

static void machine_input_cb_(void *user, const char *changed_path)
{
    LnvLayoutBindSlot_ *s = (LnvLayoutBindSlot_ *)user;
    LnvLayoutInstance *inst = s->inst;
    LNV_UNUSED(changed_path);
    if (inst->destroying || inst->destroy_pending) return;
    if (machine_input_eval_(inst, s) == LNV_ERR_OUT_OF_MEMORY) {
        s->machine_again = inst->inputs_again = true;
        lnv_ui_late_(inst->ui, &inst->late);
    }
}

static LnvResult machine_bind_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *in, uint32_t input)
{
    const LnvlSemaDoc *sd = in->source_doc->sema;
    const LnvlSemaMachInput *si = &sd->mach_inputs[sd->machines[in->machine->idx].input_start + input];
    LnvLayoutBindSlot_ *s = NULL;
    LnvResult r;
    bool once;
    if (si->kind == LNVL_MACH_INPUT_TRIGGER) return LNV_OK; /* it has a name, not a value */
    once = si->is_bind != 0u && sd->bcods[si->val_or_bcod].mode == LNVL_BIND_MODE_ONETIME;
    r = bind_slot_alloc_(inst, in, &s);
    if (r != LNV_OK) return r;
    s->kind = si->is_bind != 0u ? LNV_LAYOUT_BIND_KIND_PROP
              : sd->vals[si->val_or_bcod].kind == LNVL_VALP_TR ? LNV_LAYOUT_BIND_KIND_TR : LNV_LAYOUT_BIND_KIND_PARAM;
    s->ui_node = in->ui_node;
    s->doc = in->source_doc;
    s->bcod_or_val_idx = si->val_or_bcod;
    s->machine_input = input;
    s->machine_cond = si->kind == LNVL_MACH_INPUT_CONDITION;
    s->ui_cb = machine_input_cb_;
    s->ui_cb_user = s;
    if (!s->machine_cond) { /* the machine is there, so the property is */
        (void)lnv_ui_find_property(inst->ui, sd->strings[sd->syms[si->sym_prop].name_str], &s->prop_id);
        r = lnv_ui_property_info(inst->ui, s->prop_id, &s->prop_info);
    }
    if (once) s->bound_model_gen = inst->model_gen;
    else if (r == LNV_OK) r = bind_slot_sub_model_(inst, s, in->repeat_prefix, in->scope_frame);
    if (r == LNV_OK) r = machine_input_eval_(inst, s);
    if (once) {
        in->first_bind = s->next_owner;
        bind_slot_destroy_(inst, s);
    }
    return r;
}

static void machine_forward_(LnvUi *ui, LnvUiEvent *event, const LnvLayoutMachine_ *lm, bool enter)
{
    const LnvMachineChangedEventArgs *args = (const LnvMachineChangedEventArgs *)event->args;
    const LnvlSemaDoc *sd = lm->doc->sema;
    const LnvlSemaMachine *sm = &sd->machines[lm->idx];
    uint32_t i;
    for (i = 0u; i < sm->state_count; ++i) {
        const LnvlSemaMachState *s = &sd->mach_states[sm->state_start + i];
        LnvLayoutEventSub_ es;
        if (strcmp(sd->strings[s->name_str], enter ? args->to : args->from) != 0) continue;
        memset(&es, 0, sizeof(es));
        es.inst = lm->inst;
        es.ui_node = event->current;
        es.doc = lm->doc;
        es.target_str = enter ? s->enter_str : s->leave_str;
        es.is_cmd = (enter ? s->enter_is_cmd : s->leave_is_cmd) != 0u;
        if (es.target_str != 0u) (void)layout_forward_event_(ui, event, &es);
        return;
    }
}

static void machine_left_(LnvUi *ui, LnvUiEvent *event, void *user) { machine_forward_(ui, event, (const LnvLayoutMachine_ *)user, false); }
static void machine_entered_(LnvUi *ui, LnvUiEvent *event, void *user) { machine_forward_(ui, event, (const LnvLayoutMachine_ *)user, true); }

/* What the instance has with the machine; the node keeps the machine itself. */
static void machine_drop_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *in)
{
    LnvLayoutMachine_ *lm = in->machine;
    in->machine = NULL;
    inst_node_clear_bindings_(inst, in, true);
    if (lm->left.id != 0u) lnv_ui_unsubscribe(inst->ui, lm->left);
    if (lm->entered.id != 0u) lnv_ui_unsubscribe(inst->ui, lm->entered);
    lnv_free(inst->alloc, lm, sizeof(*lm), LNV_ALIGNOF(LnvLayoutMachine_));
}

/* `goes`: the node does not stay, and shows until then what it shows now. */
static void inst_machine_detach_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *in, bool goes)
{
    const LnvUiMachineBridge_ *bridge = lnv_ui_machine_bridge_(inst->ui);
    if (in->machine == NULL) return;
    machine_drop_(inst, in);
    if (bridge == NULL) return;
    if (goes) bridge->forget(inst->ui, in->ui_node);
    else if (lnv_node_is_valid(inst->ui, in->ui_node)) (void)bridge->set(inst->ui, in->ui_node, NULL, NULL);
}

/* The machine that the document has for `in`, if there is one, in `state` or where it begins. All of it is in its place afterwards. */
static LnvResult inst_machine_attach_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *in, const char *state)
{
    const LnvLayoutDoc *doc = in->source_doc;
    const LnvlSemaDoc *sd = doc->sema;
    const uint32_t idx = sd->nodes[in->sema_node_idx].machine_idx;
    const LnvUiMachineBridge_ *bridge = lnv_ui_machine_bridge_(inst->ui);
    const LnvlSemaMachine *sm;
    LnvUiMachineGiven_ given;
    LnvLayoutMachine_ *lm;
    LnvMachine *machine = NULL;
    bool own = false, enter = false, leave = false;
    uint32_t i;
    LnvResult r;
    if (idx == UINT32_MAX) return LNV_OK;
    if (bridge == NULL) {   /* it was loaded for another one */
        return lnv_context_fail(inst->ctx, LNV_ERR_PRECONDITION, "the layout '%s' has a state machine: call lnv_layout_enable_machines(ui) for this UI, too, before it is instantiated",
                                doc->source_name != NULL ? doc->source_name : "<memory>");
    }
    sm = &sd->machines[idx];
    r = machine_of_(inst, in, bridge, idx, &machine, &own);
    if (r != LNV_OK) return r;
    memset(&given, 0, sizeof(given));
    given.find = machine_find_;
    given.user = in;
    given.state = state;
    given.late = !inst->first_build;
    for (i = 0u; i < sm->input_count; ++i) {
        if (sd->mach_inputs[sm->input_start + i].kind == LNVL_MACH_INPUT_VALUE) given.empty |= (uint64_t)1u << i;
    }
    lm = (LnvLayoutMachine_ *)lnv_alloc(inst->alloc, sizeof(*lm), LNV_ALIGNOF(LnvLayoutMachine_));
    r = lm != NULL ? bridge->set(inst->ui, in->ui_node, machine, &given) : LNV_ERR_OUT_OF_MEMORY;
    if (own) bridge->release(machine);
    if (r != LNV_OK) {
        if (lm != NULL) lnv_free(inst->alloc, lm, sizeof(*lm), LNV_ALIGNOF(LnvLayoutMachine_));
        return r;
    }
    memset(lm, 0, sizeof(*lm));
    lm->inst = inst;
    lm->doc = doc;
    lm->idx = idx;
    in->machine = lm;
    for (i = 0u; i < sm->state_count; ++i) {
        enter = enter || sd->mach_states[sm->state_start + i].enter_str != 0u;
        leave = leave || sd->mach_states[sm->state_start + i].leave_str != 0u;
    }
    if (leave) r = lnv_node_on(inst->ui, in->ui_node, LNV_UI_EVENT_MACHINE_CHANGED, 0u, machine_left_, lm, &lm->left);
    if (enter && r == LNV_OK) r = lnv_node_on(inst->ui, in->ui_node, LNV_UI_EVENT_MACHINE_CHANGED, 0u, machine_entered_, lm, &lm->entered);
    for (i = 0u; i < sm->input_count && r == LNV_OK; ++i) r = machine_bind_(inst, in, i);
    if (r == LNV_OK) r = bridge->settle(inst->ui, in->ui_node);
    if (r != LNV_OK) inst_machine_detach_(inst, in, false);
    return r;
}

/* After a hot reload: the state with the same name, if there is one. */
static LnvResult inst_machine_patch_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *in)
{
    const LnvUiMachineBridge_ *bridge = lnv_ui_machine_bridge_(inst->ui);
    const bool had = in->machine != NULL;
    const char *state = had && bridge != NULL ? bridge->state(inst->ui, in->ui_node) : NULL;
    char *keep = NULL;
    LnvResult r;
    if (had && in->source_doc->sema->nodes[in->sema_node_idx].machine_idx == UINT32_MAX) {
        inst_machine_detach_(inst, in, false);
        return LNV_OK;
    }
    if (state != NULL) {
        keep = rt_strdup_(inst->alloc, state, strlen(state));
        if (keep == NULL) return LNV_ERR_OUT_OF_MEMORY;
    }
    if (had) machine_drop_(inst, in); /* the node keeps the old one until it has the new one: what neither changes does not blink */
    r = inst_machine_attach_(inst, in, keep);
    if (r != LNV_OK && had && bridge != NULL) (void)bridge->set(inst->ui, in->ui_node, NULL, NULL);
    rt_strfree_(inst->alloc, keep);
    return r;
}

/* With another model the nodes show something else, as the rows of a list do: nothing is on its way from the one to the other. */
static LnvResult inst_settle_rec_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *in)
{
    const LnvUiMachineBridge_ *bridge = lnv_ui_machine_bridge_(inst->ui);
    LnvLayoutInstNode_ *c;
    LnvResult r = LNV_OK;
    if (in == NULL || bridge == NULL) return LNV_OK;
    if (in->machine != NULL) r = bridge->settle(inst->ui, in->ui_node);
    for (c = in->first_child; c != NULL; c = c->next_sibling) {
        const LnvResult cr = inst_settle_rec_(inst, c);
        if (r == LNV_OK) r = cr;
    }
    return r;
}

/* Two of them, because what reads the text needs the rest of the checker, and a program with only .lnvlb files has none of that. */
static const LnvLayoutMachineOps_ inst_machine_ops_ = {
    sema_parse_machine_, lnvl_binary_machines_, inst_machine_attach_, inst_machine_patch_, inst_machine_detach_, inst_settle_rec_,
};
static const LnvLayoutMachineOps_ inst_machine_ops_binary_ = {
    NULL, lnvl_binary_machines_, inst_machine_attach_, inst_machine_patch_, inst_machine_detach_, inst_settle_rec_,
};

LnvResult lnv_layout_enable_machines(LnvUi *ui)
{
    const LnvResult r = lnv_ui_enable_machines_(ui);
    if (r == LNV_OK) lnv_atomic_store_ptr(&lnv_layout_machine_ops_, (void *)(uintptr_t)&inst_machine_ops_, LNV_ORDER_RELEASE);
    return r;
}

LnvResult lnv_layout_enable_machines_binary(LnvUi *ui)
{
    const LnvResult r = lnv_ui_enable_machines_(ui);
    void *none = NULL;   /* the other one has all of this */
    if (r == LNV_OK) (void)lnv_atomic_cas_ptr(&lnv_layout_machine_ops_, &none, (void *)(uintptr_t)&inst_machine_ops_binary_, LNV_ORDER_ACQ_REL);
    return r;
}

static LnvResult when_sync_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *wh)
{
    const LnvlSemaNode *sn = &wh->source_doc->sema->nodes[wh->sema_node_idx];
    bool want_active = true;
    LnvResult r = eval_when_cond_(inst, wh->source_doc, sn, wh->repeat_prefix, wh->repeat_index,
                                  wh->scope_frame, inst_enclosing_ui_parent_(inst, wh), wh->first_bind,
                                  &want_active);
    if (r != LNV_OK) return r;

    if (want_active == wh->when_active) return LNV_OK;
    if (want_active) {
        InstScope_ sc;
        LnvLayoutInstNode_ *child = NULL;
        LnvNode parent_ui = inst_enclosing_ui_parent_(inst, wh);
        LnvNode before_ui = inst_find_before_ui_node_(wh);
        if (wh->first_child != NULL) {
            wh->when_active = true;
            return LNV_OK;
        }
        inst_scope_from_node_(&sc, wh, 0u);
        r = inst_build_node_(inst, wh->source_doc, wh->sema_node_idx, parent_ui, before_ui, &sc,
                             wh->stable_key, true, &child, NULL);
        if (r != LNV_OK) return r;
        inst_link_child_(wh, child, NULL);
        wh->when_active = true;
    } else {
        if (wh->first_child != NULL) {
            LnvLayoutInstNode_ *c = wh->first_child;
            inst_unlink_child_(c);
            inst_node_destroy_(inst, c, true);
        }
        wh->when_active = false;
    }
    return LNV_OK;
}

static LnvResult style_sync_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *w)
{
    LnvLayoutBindSlot_ *sslot = NULL;
    const LnvlSemaDoc *sd;
    const LnvlSemaNode *sn;
    LnvLayoutParamFrame_ *pf = w->scope_frame;
    uint64_t smask;
    uint32_t steps = 0u, i;
    bool had_err = false;
    LnvTheme *new_th = NULL;
    LnvResult r;

    for (sslot = w->first_bind; sslot != NULL; sslot = sslot->next_owner) {
        if (sslot->kind == LNV_LAYOUT_BIND_KIND_STYLE) break;
    }
    if (sslot == NULL || w->source_doc == NULL) return LNV_OK;
    sd = w->source_doc->sema;
    sn = &sd->nodes[w->sema_node_idx];
    if (sn->inline_style_idx >= sd->style_count) return LNV_OK;

    smask = style_param_mask_(sd, &sd->styles[sn->inline_style_idx]);
    r = frame_refresh_(inst, pf, smask, w->ui_node, 0u, sslot, &steps,
                       sslot->bound_model_gen == inst->model_gen, 0u, &had_err);
    if (inst->destroying || inst->destroy_pending) return LNV_ERR_PRECONDITION;
    if (r == LNV_ERR_OUT_OF_MEMORY) return r;
    if (had_err && pf != NULL) {
        for (i = 0u; i < pf->count && i < 64u; ++i) {
            if (((smask >> i) & 1u) != 0u && pf->vals[i].type == LNV_VALUE_NONE &&
                pf->raw_val_idxs[i] == UINT32_MAX) {
                return LNV_OK; /* invalid value with no fallback/default keeps previous theme */
            }
        }
    }
    r = rt_build_inline_style_(inst, w, sd, sn->inline_style_idx, pf, &new_th);
    if (r != LNV_OK) return r;
    r = lnv_node_set_theme(inst->ui, w->ui_node, new_th);
    if (r != LNV_OK) {
        lnv_theme_release(new_th);
        return r;
    }
    if (w->local_theme != NULL) lnv_theme_release(w->local_theme);
    w->local_theme = new_th;
    if (!had_err) sslot->last_eval_err = LNV_OK;
    return LNV_OK;
}

/* ==== `Repeat` Reactive Sync (Keyed Diff, Max 4096 Items) ==================================== */

static bool inst_widget_is_single_child_(const LnvLayoutInstance *inst, LnvWidgetClassId wcls)
{
    return lnv_ui_class_content_(inst->ui, wcls) == LNV_CONTENT_SINGLE;
}

static uint32_t inst_count_live_ui_nodes_(const LnvLayoutInstNode_ *in)
{
    const LnvLayoutInstNode_ *c;
    uint32_t n = 0u;
    if (in == NULL) return 0u;
    if (in->kind == LNV_LAYOUT_INST_KIND_WIDGET) return (in->ui_node.id != 0u) ? 1u : 0u;
    for (c = in->first_child; c != NULL; c = c->next_sibling) {
        n += inst_count_live_ui_nodes_(c);
    }
    return n;
}

static LnvResult repeat_fetch_item_key_(LnvLayoutInstance *inst, const char *item_prefix,
                                        const char *key_field, uint32_t idx, char key_buf[160])
{
    key_buf[0] = '\0';
    if (key_field != NULL && key_field[0] != '\0' && inst->model != NULL && inst->model->vtbl->get != NULL) {
        char kpath[LNVL_BIND_MAX_PATH_BYTES + 32u];
        LnvValue kv;
        LnvResult r;
        int sn_kp = snprintf(kpath, sizeof(kpath), "%s.%s", item_prefix, key_field);
        if (sn_kp < 0 || (size_t)sn_kp > LNVL_BIND_MAX_PATH_BYTES || (size_t)sn_kp >= sizeof(kpath)) {
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        memset(&kv, 0, sizeof(kv));
        r = inst->model->vtbl->get(inst->model, kpath, &kv);
        if (inst->destroying || inst->destroy_pending) return LNV_ERR_PRECONDITION;
        if (r == LNV_ERR_OUT_OF_MEMORY) return r;
        if (r == LNV_OK) {
            if (kv.type == LNV_VALUE_STRING) {
                const char *ks = (kv.u.str.ptr != NULL) ? kv.u.str.ptr : "";
                int kl = (kv.u.str.ptr == NULL) ? 0 : ((kv.u.str.len > 120u) ? 120 : (int)kv.u.str.len);
                snprintf(key_buf, 160u, "key:%.*s", kl, ks);
            } else if (kv.type == LNV_VALUE_INT32) {
                snprintf(key_buf, 160u, "key:%d", (int)kv.u.i);
            }
        }
    }
    if (key_buf[0] == '\0') {
        snprintf(key_buf, 160u, "idx:%u", (unsigned)idx);
    }
    return LNV_OK;
}

static LnvResult repeat_resolve_items_path_(const LnvLayoutDoc *doc, const LnvlSemaNode *sn,
                                            const char *repeat_prefix, char *out_buf, size_t out_cap)
{
    const LnvlSemaBcod *ibc;
    if (sn->repeat_items_bcod >= doc->sema->bcod_count) return LNV_ERR_INVALID_DATA;
    ibc = &doc->sema->bcods[sn->repeat_items_bcod];
    if (ibc->dep_count == 0u) return LNV_ERR_INVALID_DATA;
    return path_join_(out_buf, out_cap, rt_doc_str_(doc, doc->sema->u32_pool[ibc->dep_start]),
                      repeat_prefix, NULL, NULL);
}

/* Rewrite all borrowed pointers to `old_pref` inside a moved keyed Repeat row (nodes & component frames). */
static void inst_rewrite_row_prefix_(LnvLayoutInstNode_ *in, const char *old_pref,
                                     const char *new_pref, int32_t new_index)
{
    LnvLayoutParamFrame_ *pf;
    LnvLayoutInstNode_ *c;
    if (in == NULL) return;
    if (in->repeat_prefix == old_pref) {
        in->repeat_prefix = new_pref;
        in->repeat_index = new_index;
    }
    for (pf = in->param_frames; pf != NULL; pf = pf->next) {
        if (pf->repeat_prefix == old_pref) {
            pf->repeat_prefix = new_pref;
            pf->repeat_index = new_index;
        }
    }
    for (c = in->first_child; c != NULL; c = c->next_sibling) {
        inst_rewrite_row_prefix_(c, old_pref, new_pref, new_index);
    }
}

typedef struct RepeatRowPlan_ {
    LnvLayoutInstNode_ *node;
    char               *new_pref;
    bool                reused;
} RepeatRowPlan_;

static LnvResult repeat_read_count_(LnvLayoutInstance *inst, const char *items_path, uint32_t *out_count)
{
    char count_path[LNVL_BIND_MAX_PATH_BYTES + 8u];
    LnvValue cv;
    LnvResult r;
    int sn_cnt;
    *out_count = 0u;
    if (inst->model == NULL || inst->model->vtbl == NULL || inst->model->vtbl->get == NULL) return LNV_OK;
    sn_cnt = snprintf(count_path, sizeof(count_path), "%s.count", items_path);
    if (sn_cnt < 0 || (size_t)sn_cnt > LNVL_BIND_MAX_PATH_BYTES || (size_t)sn_cnt >= sizeof(count_path)) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    memset(&cv, 0, sizeof(cv));
    r = inst->model->vtbl->get(inst->model, count_path, &cv);
    if (inst->destroying || inst->destroy_pending) return LNV_ERR_PRECONDITION;
    if (r == LNV_ERR_OUT_OF_MEMORY) return r; /* not an empty list: what is there stays */
    if (r == LNV_OK) {
        if (cv.type == LNV_VALUE_INT32) {
            if (cv.u.i > (int32_t)LNV_LAYOUT_MAX_REPEAT_ITEMS) {
                lnv_log_write(lnv_context_log_sink(inst->ctx), LNV_LOG_WARN, "layout", NULL, 0,
                              "Repeat items count %d exceeds %u; truncating (use ListView for large lists)",
                              (int)cv.u.i, (unsigned)LNV_LAYOUT_MAX_REPEAT_ITEMS);
                *out_count = LNV_LAYOUT_MAX_REPEAT_ITEMS;
            } else if (cv.u.i > 0) {
                *out_count = (uint32_t)cv.u.i;
            }
        } else if (cv.type == LNV_VALUE_FLOAT && isfinite(cv.u.f)) {
            if (cv.u.f > (float)LNV_LAYOUT_MAX_REPEAT_ITEMS) {
                lnv_log_write(lnv_context_log_sink(inst->ctx), LNV_LOG_WARN, "layout", NULL, 0,
                              "Repeat items count %.0f exceeds %u; truncating (use ListView for large lists)",
                              (double)cv.u.f, (unsigned)LNV_LAYOUT_MAX_REPEAT_ITEMS);
                *out_count = LNV_LAYOUT_MAX_REPEAT_ITEMS;
            } else if (cv.u.f >= 1.0f) {
                *out_count = (uint32_t)cv.u.f;
            }
        }
    }
    return LNV_OK;
}

static LnvResult repeat_sync_at_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *rep,
                                 LnvNode parent_ui, LnvNode end_before_ui, uint32_t base_depth,
                                 LnvLayoutPatchStats *stats)
{
    const LnvlSemaNode *sn = &rep->source_doc->sema->nodes[rep->sema_node_idx];
    char items_path[LNVL_BIND_MAX_PATH_BYTES + 16u];
    const char *key_field = (sn->repeat_key_str != 0u) ? rt_doc_str_(rep->source_doc, sn->repeat_key_str) : NULL;
    uint32_t count = 0u;
    uint32_t i;
    bool parent_is_single = (parent_ui.id != 0u &&
                             inst_widget_is_single_child_(inst, lnv_node_widget(inst->ui, parent_ui)));
    bool old_detached = false;
    RepeatRowPlan_ *plan = NULL;
    LnvLayoutInstNode_ **old_order = NULL;
    uint32_t old_cnt = 0u;
    LnvLayoutInstNode_ *oc_it = NULL;
    LnvResult r = LNV_OK;

    if (sn->first_child_idx == UINT32_MAX) return LNV_OK;
    r = repeat_resolve_items_path_(rep->source_doc, sn, rep->repeat_prefix, items_path, sizeof(items_path));
    if (r != LNV_OK) return r;
    r = repeat_read_count_(inst, items_path, &count);
    if (r != LNV_OK) return r;

    if (count == 0u) {
        while (rep->first_child != NULL) {
            LnvLayoutInstNode_ *c = rep->first_child;
            inst_unlink_child_(c);
            inst_node_destroy_(inst, c, true);
        }
        rep->rebind_pending = false;
        return LNV_OK;
    }

    for (oc_it = rep->first_child; oc_it != NULL; oc_it = oc_it->next_sibling) old_cnt++;
    if (old_cnt > 0u) {
        uint32_t oi = 0u;
        old_order = (LnvLayoutInstNode_ **)lnv_alloc_array(inst->alloc, old_cnt, sizeof(*old_order),
                                                           LNV_ALIGNOF(LnvLayoutInstNode_ *));
        if (old_order == NULL) return LNV_ERR_OUT_OF_MEMORY;
        for (oc_it = rep->first_child; oc_it != NULL; oc_it = oc_it->next_sibling) old_order[oi++] = oc_it;
    }

    plan = (RepeatRowPlan_ *)lnv_alloc_array(inst->alloc, count, sizeof(*plan), LNV_ALIGNOF(RepeatRowPlan_));
    if (plan == NULL) {
        r = LNV_ERR_OUT_OF_MEMORY;
        goto done;
    }
    memset(plan, 0, (size_t)count * sizeof(*plan));

    for (i = 0u; i < count; ++i) {
        char item_prefix[LNVL_BIND_MAX_PATH_BYTES + 16u];
        char key_buf[160];
        LnvLayoutInstNode_ *found = NULL;
        LnvLayoutInstNode_ *c;
        int sn_pref = snprintf(item_prefix, sizeof(item_prefix), "%s[%u]", items_path, (unsigned)i);
        if (sn_pref < 0 || (size_t)sn_pref > LNVL_BIND_MAX_PATH_BYTES || (size_t)sn_pref >= sizeof(item_prefix)) {
            r = LNV_ERR_LIMIT_EXCEEDED;
            goto undo;
        }
        r = repeat_fetch_item_key_(inst, item_prefix, key_field, i, key_buf);
        if (r != LNV_OK) goto undo;

        /* Keyed Repeat reuses surviving rows across index changes (KI-1325); unkeyed matches index. */
        for (c = rep->first_child; c != NULL; c = c->next_sibling) {
            if (c->stable_key != NULL && strcmp(c->stable_key, key_buf) == 0 &&
                (key_field != NULL || c->repeat_index == (int32_t)i)) {
                found = c;
                break;
            }
        }
        if (found != NULL) {
            if (found->repeat_index != (int32_t)i || found->owned_repeat_prefix == NULL ||
                strcmp(found->owned_repeat_prefix, item_prefix) != 0) {
                /* Pre-allocate every moved row's new prefix BEFORE mutating any row (RFC-0044 §3). */
                plan[i].new_pref = rt_strdup_(inst->alloc, item_prefix, (size_t)sn_pref);
                if (plan[i].new_pref == NULL) {
                    r = LNV_ERR_OUT_OF_MEMORY;
                    goto undo;
                }
            }
            inst_unlink_child_(found);
            plan[i].node = found;
            plan[i].reused = true;
        } else {
            InstScope_ sc;
            char *row_pref;
            if (parent_is_single && !old_detached && old_cnt > 0u) {
                /* Only one child fits. The new one is made in its place, where it finds the theme of the subtree; the old
                 * one waits outside and comes back if that fails. */
                uint32_t j;
                for (j = 0u; j < old_cnt; ++j) inst_detach_ui_nodes_(inst->ui, old_order[j], parent_ui);
                old_detached = true;
            }
            row_pref = rt_strdup_(inst->alloc, item_prefix, (size_t)sn_pref);
            if (row_pref == NULL) {
                r = LNV_ERR_OUT_OF_MEMORY;
                goto undo;
            }
            inst_scope_from_node_(&sc, rep, 0u);
            sc.depth = base_depth + 1u;
            sc.repeat_prefix = row_pref;
            sc.repeat_index = (int32_t)i;
            sc.id_override = NULL;
            r = inst_build_node_(inst, rep->source_doc, sn->first_child_idx, parent_ui, end_before_ui,
                                 &sc, key_buf, false, &plan[i].node, stats);
            if (r != LNV_OK) {
                rt_strfree_(inst->alloc, row_pref);
                goto undo;
            }
            plan[i].node->owned_repeat_prefix = row_pref;
        }
    }

    if (old_detached) {
        /* A row that stays and a new one do not both fit. */
        uint32_t live_ui = 0u, j;
        for (j = 0u; j < count; ++j) live_ui += inst_count_live_ui_nodes_(plan[j].node);
        if (live_ui > 1u) {
            r = LNV_ERR_INVALID_ARGUMENT;
            goto undo;
        }
    }

    /* Destroy any leftover unmatched old items. */
    while (rep->first_child != NULL) {
        LnvLayoutInstNode_ *c = rep->first_child;
        inst_unlink_child_(c);
        inst_node_destroy_(inst, c, true);
    }

    /* Re-link desired items in exact order and ensure ALL UI child nodes match (44-D). */
    for (i = 0u; i < count; ++i) {
        inst_link_child_(rep, plan[i].node, NULL);
        if (old_cnt > 0u) inst_move_all_live_ui_nodes_(inst->ui, plan[i].node, parent_ui, end_before_ui);
    }

    /* Retarget moved rows (unsub -> rewrite prefix/index -> free old -> rebind) and retry any
     * row whose subscribe previously failed (KI-1325, RFC-0044 §3 & §7 #15). */
    rep->rebind_pending = false;
    for (i = 0u; i < count; ++i) {
        LnvLayoutInstNode_ *row = plan[i].node;
        if (!plan[i].reused) continue;
        if (plan[i].new_pref != NULL) {
            char *old_pref = row->owned_repeat_prefix;
            char *new_pref = plan[i].new_pref;
            plan[i].new_pref = NULL;
            inst_unsub_model_rec_(inst, row);
            inst_rewrite_row_prefix_(row, old_pref, new_pref, (int32_t)i);
            rt_strfree_(inst->alloc, old_pref);
            row->owned_repeat_prefix = new_pref;
            row->needs_rebind = true;
        }
        if (row->needs_rebind) {
            LnvResult rr = inst_rebind_model_rec_(inst, row);
            if (inst->destroying || inst->destroy_pending) {
                r = LNV_ERR_PRECONDITION;
                break;
            }
            if (rr != LNV_OK) {
                row->needs_rebind = true;
                rep->rebind_pending = true;
                if (r == LNV_OK) r = rr;
            } else {
                row->needs_rebind = false;
            }
        }
    }
    goto done;

undo:
    /* Restore exact original instance child order; destroy only newly built items (44-L). */
    while (i-- > 0u) {
        if (plan[i].node != NULL && !plan[i].reused) inst_node_destroy_(inst, plan[i].node, true);
    }
    while (rep->first_child != NULL) inst_unlink_child_(rep->first_child);
    for (i = 0u; i < old_cnt; ++i) {
        inst_link_child_(rep, old_order[i], NULL);
        if (old_detached) inst_move_all_live_ui_nodes_(inst->ui, old_order[i], parent_ui, end_before_ui);
    }
done:
    if (plan != NULL) {
        for (i = 0u; i < count; ++i) rt_strfree_(inst->alloc, plan[i].new_pref);
        lnv_free(inst->alloc, plan, (size_t)count * sizeof(*plan), LNV_ALIGNOF(RepeatRowPlan_));
    }
    if (old_order != NULL) {
        lnv_free(inst->alloc, old_order, (size_t)old_cnt * sizeof(*old_order), LNV_ALIGNOF(LnvLayoutInstNode_ *));
    }
    return r;
}

static LnvResult repeat_sync_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *rep)
{
    return repeat_sync_at_(inst, rep, inst_enclosing_ui_parent_(inst, rep),
                           inst_find_before_ui_node_(rep), inst_node_depth_(rep), NULL);
}

/* ==== Stable Key Derivation (RFC-0015 §6.3 Priority) ========================================= */

static char *compute_child_stable_key_(const LnvAllocator *alloc, const LnvLayoutDoc *doc,
                                       uint32_t sema_idx, uint32_t nth_same)
{
    const LnvlSemaNode *sn = &doc->sema->nodes[sema_idx];
    char buf[192];
    if (sn->id_str != 0u) {
        snprintf(buf, sizeof(buf), "id:%.160s", rt_doc_str_(doc, sn->id_str));
    } else if (sn->kind == LNVL_SNODE_COMPONENT_REF && sn->sym_widget < doc->sema->comp_count) {
        const char *cname = rt_doc_str_(doc, doc->sema->comps[sn->sym_widget].name_str);
        snprintf(buf, sizeof(buf), "comp:%.140s#%u", cname, (unsigned)nth_same);
    } else if (sn->kind == LNVL_SNODE_REPEAT) {
        snprintf(buf, sizeof(buf), "repeat#%u", (unsigned)nth_same);
    } else if (sn->kind == LNVL_SNODE_WIDGET && sn->sym_widget < doc->sema->sym_count) {
        const char *wname = rt_doc_str_(doc, doc->sema->syms[doc->sema->nodes[sema_idx].sym_widget].name_str);
        snprintf(buf, sizeof(buf), "w:%.140s#%u", wname, (unsigned)nth_same);
    } else {
        snprintf(buf, sizeof(buf), "n#%u", (unsigned)nth_same);
    }
    return rt_strdup_(alloc, buf, strlen(buf));
}

static uint32_t count_prior_same_kind_(const LnvlSemaDoc *sd, uint32_t parent_idx, uint32_t target_idx)
{
    const LnvlSemaNode *tn = &sd->nodes[target_idx];
    uint32_t c = sd->nodes[parent_idx].first_child_idx;
    uint32_t nth = 0u;
    while (c != UINT32_MAX && c != target_idx) {
        const LnvlSemaNode *cn = &sd->nodes[c];
        if (cn->kind == tn->kind && cn->id_str == 0u) {
            if (tn->kind == LNVL_SNODE_WIDGET && cn->sym_widget == tn->sym_widget) nth++;
            else if (tn->kind == LNVL_SNODE_COMPONENT_REF && cn->sym_widget == tn->sym_widget) nth++;
            else if (tn->kind == LNVL_SNODE_REPEAT) nth++;
        }
        c = cn->next_sibling_idx;
    }
    return nth;
}

/* ==== Recursive Instantiation (Widget / When / Repeat / Component / Slot) ==================== */

static LnvResult inst_build_when_node_(LnvLayoutInstance *inst, const LnvLayoutDoc *doc, uint32_t sema_idx,
                                       LnvNode parent_ui, LnvNode before_ui, const InstScope_ *scope,
                                       const char *stable_key_override,
                                       LnvLayoutInstNode_ **out_node, LnvLayoutPatchStats *stats)
{
    const LnvlSemaNode *sn = &doc->sema->nodes[sema_idx];
    LnvLayoutInstNode_ *in = NULL;
    bool active = false;
    bool need_sub = false;
    LnvResult r;

    if (inst->live_node_count >= LNVL_SEMA_MAX_NODES) return LNV_ERR_LIMIT_EXCEEDED;
    in = (LnvLayoutInstNode_ *)lnv_alloc(inst->alloc, sizeof(*in), LNV_ALIGNOF(LnvLayoutInstNode_));
    if (in == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(in, 0, sizeof(*in));
    inst->live_node_count++;
    in->kind = LNV_LAYOUT_INST_KIND_WHEN;
    in->id_override = scope->id_override;
    in->source_doc = doc;
    in->sema_node_idx = sema_idx;
    inst_node_save_scope_(in, scope);
    if (stable_key_override != NULL) {
        in->stable_key = rt_strdup_(inst->alloc, stable_key_override, strlen(stable_key_override));
        if (in->stable_key == NULL) { inst_node_destroy_(inst, in, false); return LNV_ERR_OUT_OF_MEMORY; }
    }
    if (sn->when_is_bind && sn->when_val_or_bcod < doc->sema->bcod_count) {
        need_sub = true;
    } else if (!sn->when_is_bind && sn->when_val_or_bcod < doc->sema->val_count && scope->frame != NULL &&
               (val_param_mask_(doc->sema, &doc->sema->vals[sn->when_val_or_bcod]) & scope->frame->dynamic) != 0ull) {
        need_sub = true;
    }
    if (need_sub) {
        LnvLayoutBindSlot_ *slot = NULL;
        r = bind_slot_alloc_(inst, in, &slot);
        if (r != LNV_OK) { inst_node_destroy_(inst, in, false); return r; }
        slot->kind = LNV_LAYOUT_BIND_KIND_WHEN;
        slot->doc = doc;
        slot->bcod_or_val_idx = sn->when_val_or_bcod;
        r = bind_slot_sub_model_(inst, slot, scope->repeat_prefix, scope->frame);
        if (r != LNV_OK) { inst_node_destroy_(inst, in, false); return r; }
    }
    r = eval_when_cond_(inst, doc, sn, scope->repeat_prefix, scope->repeat_index,
                        scope->frame, parent_ui, in->first_bind, &active);
    if (r != LNV_OK) { inst_node_destroy_(inst, in, false); return r; }
    if (active) {
        LnvLayoutInstNode_ *child = NULL;
        r = inst_build_node_(inst, doc, sema_idx, parent_ui, before_ui, scope,
                             stable_key_override, true, &child, stats);
        if (r != LNV_OK) { inst_node_destroy_(inst, in, true); return r; }
        inst_link_child_(in, child, NULL);
        in->when_active = true;
    }
    *out_node = in;
    return LNV_OK;
}

static LnvResult inst_build_repeat_node_(LnvLayoutInstance *inst, const LnvLayoutDoc *doc, uint32_t sema_idx,
                                         LnvNode parent_ui, LnvNode before_ui, const InstScope_ *scope,
                                         const char *stable_key_override,
                                         LnvLayoutInstNode_ **out_node, LnvLayoutPatchStats *stats)
{
    const LnvlSemaNode *sn = &doc->sema->nodes[sema_idx];
    LnvLayoutInstNode_ *in = NULL;
    LnvLayoutBindSlot_ *slot = NULL;
    LnvResult r;

    if (inst->live_node_count >= LNVL_SEMA_MAX_NODES) return LNV_ERR_LIMIT_EXCEEDED;
    in = (LnvLayoutInstNode_ *)lnv_alloc(inst->alloc, sizeof(*in), LNV_ALIGNOF(LnvLayoutInstNode_));
    if (in == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(in, 0, sizeof(*in));
    inst->live_node_count++;
    in->kind = LNV_LAYOUT_INST_KIND_REPEAT;
    in->source_doc = doc;
    in->sema_node_idx = sema_idx;
    inst_node_save_scope_(in, scope);
    if (sn->first_child_idx == UINT32_MAX || sn->first_child_idx >= doc->sema->node_count ||
        sn->repeat_items_bcod >= doc->sema->bcod_count) {
        inst_node_destroy_(inst, in, false);
        return LNV_ERR_INVALID_DATA;
    }
    if (stable_key_override != NULL) {
        in->stable_key = rt_strdup_(inst->alloc, stable_key_override, strlen(stable_key_override));
        if (in->stable_key == NULL) { inst_node_destroy_(inst, in, false); return LNV_ERR_OUT_OF_MEMORY; }
    }

    /* Subscribe to both `<items_path>` and `<items_path>.count` (RFC-0015 §2.6). */
    r = bind_slot_alloc_(inst, in, &slot);
    if (r != LNV_OK) { inst_node_destroy_(inst, in, false); return r; }
    slot->kind = LNV_LAYOUT_BIND_KIND_REPEAT;
    slot->doc = doc;
    slot->bcod_or_val_idx = sn->repeat_items_bcod;
    r = bind_slot_sub_model_(inst, slot, scope->repeat_prefix, scope->frame);
    if (r != LNV_OK) { inst_node_destroy_(inst, in, false); return r; }

    r = repeat_sync_at_(inst, in, parent_ui, before_ui, scope->depth, stats);
    if (r != LNV_OK) { inst_node_destroy_(inst, in, true); return r; }
    *out_node = in;
    return LNV_OK;
}

/* Iteratively unwind a chain of non-`when` COMPONENT_REF nodes onto the heap (innermost at *out_frames)
 * so deep component nesting uses O(1) call stack during both build and hot reload (RFC-0044 §7 #18). */
static LnvResult inst_unwind_comp_refs_(LnvLayoutInstance *inst, const LnvLayoutDoc *doc, uint32_t sema_idx,
                                        LnvNode ui_at, const InstScope_ *scope,
                                        uint32_t *out_sema_idx, InstScope_ *out_scope,
                                        LnvLayoutParamFrame_ **out_frames)
{
    const LnvlSemaDoc *sd = doc->sema;
    LnvLayoutParamFrame_ *head = NULL;
    InstScope_ cur_scope = *scope;
    uint32_t cur_idx = sema_idx;
    LnvResult r = LNV_OK;

    *out_frames = NULL;
    while (cur_idx < sd->node_count) {
        const LnvlSemaNode *sn = &sd->nodes[cur_idx];
        const LnvlSemaComp *comp;
        LnvLayoutParamFrame_ *frame;
        uint32_t i;
        if (sn->kind != LNVL_SNODE_COMPONENT_REF) break;
        if (cur_idx != sema_idx && sn->has_when) break;
        if (cur_scope.depth >= LNVL_MAX_NESTING_DEPTH) { r = LNV_ERR_LIMIT_EXCEEDED; goto fail; }
        if (sn->sym_widget >= sd->comp_count) { r = LNV_ERR_INVALID_DATA; goto fail; }
        comp = &sd->comps[sn->sym_widget];
        if (comp->template_root_node >= sd->node_count) { r = LNV_ERR_INVALID_DATA; goto fail; }

        frame = frame_alloc_(inst->alloc, comp->param_count);
        if (frame == NULL) { r = LNV_ERR_OUT_OF_MEMORY; goto fail; }
        frame->doc = doc;
        frame->comp_node = cur_idx;
        frame->target_comp = sn->sym_widget;
        frame->outer = cur_scope.frame;
        frame->repeat_prefix = cur_scope.repeat_prefix;
        frame->repeat_index = cur_scope.repeat_index;
        frame->next = head;
        head = frame;
        frame_compute_masks_(frame);

        /* Evaluate constant & onetime params now; dynamic params evaluate on demand via frame_refresh_. */
        for (i = 0u; i < comp->param_count; ++i) {
            uint32_t steps = 0u;
            if (i < 64u && ((frame->dynamic >> i) & 1u) != 0u) continue;
            if (frame->outer != NULL && frame->outer->dynamic != 0ull) {
                uint64_t om = frame_slot_outer_mask_(frame, i);
                if (om != 0ull) {
                    r = frame_refresh_(inst, frame->outer, om, ui_at, 0u, NULL, &steps, true, 0u, NULL);
                    if (r == LNV_ERR_OUT_OF_MEMORY || r == LNV_ERR_PRECONDITION) goto fail;
                }
            }
            r = frame_eval_param_(inst, frame, i, ui_at, 0u, NULL, &steps, true, false, NULL);
            if (r != LNV_OK) goto fail;
        }
        if (sn->id_str != 0u) cur_scope.id_override = rt_doc_str_(doc, sn->id_str);
        cur_scope.frame = frame;
        cur_scope.depth++;
        cur_idx = comp->template_root_node;
    }
    *out_sema_idx = cur_idx;
    *out_scope = cur_scope;
    *out_frames = head;
    return LNV_OK;

fail:
    frame_list_free_(inst->alloc, head);
    return r;
}

static LnvResult inst_build_comp_ref_node_(LnvLayoutInstance *inst, const LnvLayoutDoc *doc, uint32_t sema_idx,
                                           LnvNode parent_ui, LnvNode before_ui, const InstScope_ *scope,
                                           const char *stable_key_override,
                                           LnvLayoutInstNode_ **out_node, LnvLayoutPatchStats *stats)
{
    uint32_t target_idx = sema_idx;
    InstScope_ csc;
    LnvLayoutParamFrame_ *frames = NULL;
    LnvLayoutInstNode_ *in = NULL;
    LnvResult r = inst_unwind_comp_refs_(inst, doc, sema_idx, parent_ui, scope, &target_idx, &csc, &frames);
    if (r != LNV_OK) return r;

    r = inst_build_node_(inst, doc, target_idx, parent_ui, before_ui, &csc,
                         stable_key_override, false, &in, stats);
    if (r != LNV_OK) {
        frame_list_free_(inst->alloc, frames);
        return r;
    }
    /* Append param frames to tail so nested roots keep innermost at head and outlive all descendants/Slots. */
    {
        LnvLayoutParamFrame_ **tail = &in->param_frames;
        while (*tail != NULL) tail = &(*tail)->next;
        *tail = frames;
    }
    *out_node = in;
    return LNV_OK;
}

static LnvResult inst_find_widget_(const LnvLayoutInstance *inst, const char *name, LnvWidgetClassId *out)
{
    LnvResult r = lnv_ui_find_widget(inst->ui, name, out);
    if (r == LNV_ERR_NOT_FOUND) (void)lnv_context_fail(inst->ctx, r, "widget '%s' is not registered in this UI", name);
    return r;
}

static bool inst_comp_has_named_slot_rec_(const LnvlSemaDoc *sd, uint32_t node_idx, const char *name, uint32_t depth)
{
    const LnvlSemaNode *n;
    uint32_t cidx;
    if (node_idx >= sd->node_count || depth >= LNVL_MAX_NESTING_DEPTH) return false;
    n = &sd->nodes[node_idx];
    if (n->kind == LNVL_SNODE_SLOT) {
        return n->slot_name_str != 0u && n->slot_name_str < sd->string_count &&
               strcmp(sd->strings[n->slot_name_str], name) == 0;
    }
    for (cidx = n->first_child_idx; cidx != UINT32_MAX; cidx = sd->nodes[cidx].next_sibling_idx) {
        if (inst_comp_has_named_slot_rec_(sd, cidx, name, depth + 1u)) return true;
    }
    return false;
}

typedef LnvResult (*InstChildFn_)(void *user, const LnvLayoutDoc *doc, uint32_t sema_idx,
                                  const InstScope_ *scope, const char *stable_key);

static LnvResult inst_emit_child_(LnvLayoutInstance *inst, const LnvLayoutDoc *doc, uint32_t parent_idx,
                                  uint32_t child_idx, const InstScope_ *scope, InstChildFn_ cb, void *user)
{
    uint32_t nth;
    char *ckey;
    LnvResult r;
    if (cb == NULL) {
        (*(uint32_t *)user)++;
        return LNV_OK;
    }
    nth = count_prior_same_kind_(doc->sema, parent_idx, child_idx);
    ckey = compute_child_stable_key_(inst->alloc, doc, child_idx, nth);
    if (ckey == NULL) return LNV_ERR_OUT_OF_MEMORY;
    r = cb(user, doc, child_idx, scope, ckey);
    rt_strfree_(inst->alloc, ckey);
    return r;
}

/* Walk a Component Slot (default or named), recursively forwarding outer Slots while preserving caller
 * scopes (KI-1310). Shared by build and hot reload; cb == NULL counts children in *(uint32_t *)user. */
static LnvResult inst_walk_slot_children_(LnvLayoutInstance *inst, LnvLayoutParamFrame_ *caller,
                                          const char *slot_name, uint32_t depth,
                                          InstChildFn_ cb, void *user)
{
    const LnvlSemaNode *cn;
    InstScope_ sub_scope;
    uint32_t sc_idx;
    if (caller == NULL || caller->doc == NULL || caller->comp_node >= caller->doc->sema->node_count) return LNV_OK;
    if (depth >= LNVL_MAX_NESTING_DEPTH) return LNV_ERR_LIMIT_EXCEEDED;
    cn = &caller->doc->sema->nodes[caller->comp_node];
    inst_scope_from_outer_(&sub_scope, NULL, 0u);
    sub_scope.repeat_prefix = caller->repeat_prefix;
    sub_scope.repeat_index = caller->repeat_index;
    sub_scope.frame = caller->outer;
    sub_scope.depth = depth;

    for (sc_idx = cn->first_child_idx; sc_idx != UINT32_MAX;
         sc_idx = caller->doc->sema->nodes[sc_idx].next_sibling_idx) {
        const LnvlSemaNode *sc_node = &caller->doc->sema->nodes[sc_idx];
        const char *sc_slot = (sc_node->slot_name_str != 0u) ? rt_doc_str_(caller->doc, sc_node->slot_name_str) : NULL;
        LnvResult r;
        if (sc_node->kind == LNVL_SNODE_SLOT) {
            bool match = false;
            if (slot_name != NULL) {
                match = (sc_slot != NULL && strcmp(sc_slot, slot_name) == 0);
            } else if (sc_slot == NULL) {
                match = true;
            } else if (caller->target_comp < caller->doc->sema->comp_count) {
                /* Default slot accepts a forwarded named Slot only when callee has no matching named Slot of its own. */
                uint32_t troot = caller->doc->sema->comps[caller->target_comp].template_root_node;
                match = !inst_comp_has_named_slot_rec_(caller->doc->sema, troot, sc_slot, 0u);
            }
            if (match) {
                r = inst_walk_slot_children_(inst, caller->outer, sc_slot, depth + 1u, cb, user);
                if (r != LNV_OK) return r;
            }
            continue;
        }
        if (slot_name != NULL) {
            if (sc_slot == NULL || strcmp(sc_slot, slot_name) != 0) continue;
        } else {
            if (sc_slot != NULL) continue;
        }
        r = inst_emit_child_(inst, caller->doc, caller->comp_node, sc_idx, &sub_scope, cb, user);
        if (r != LNV_OK) return r;
    }
    return LNV_OK;
}

static LnvResult inst_walk_widget_children_(LnvLayoutInstance *inst, const LnvLayoutDoc *doc,
                                            uint32_t sema_idx, const InstScope_ *scope,
                                            InstChildFn_ cb, void *user)
{
    const LnvlSemaNode *sn = &doc->sema->nodes[sema_idx];
    uint32_t cidx;
    InstScope_ sub_scope;
    inst_scope_from_outer_(&sub_scope, scope, 1u);

    for (cidx = sn->first_child_idx; cidx != UINT32_MAX; cidx = doc->sema->nodes[cidx].next_sibling_idx) {
        const LnvlSemaNode *csn = &doc->sema->nodes[cidx];
        LnvResult r;
        if (csn->kind == LNVL_SNODE_SLOT) {
            const char *sname = (csn->slot_name_str != 0u) ? rt_doc_str_(doc, csn->slot_name_str) : NULL;
            r = inst_walk_slot_children_(inst, scope->frame, sname, scope->depth + 1u, cb, user);
        } else {
            r = inst_emit_child_(inst, doc, sema_idx, cidx, &sub_scope, cb, user);
        }
        if (r != LNV_OK) return r;
    }
    return LNV_OK;
}

typedef struct InstBuildChildCtx_ {
    LnvLayoutInstance   *inst;
    LnvNode              parent_ui;
    LnvLayoutInstNode_  *parent_in;
    LnvLayoutPatchStats *stats;
} InstBuildChildCtx_;

static LnvResult inst_build_child_cb_(void *user, const LnvLayoutDoc *doc, uint32_t sema_idx,
                                      const InstScope_ *scope, const char *stable_key)
{
    InstBuildChildCtx_ *ctx = (InstBuildChildCtx_ *)user;
    LnvLayoutInstNode_ *cinst = NULL;
    LnvResult r = inst_build_node_(ctx->inst, doc, sema_idx, ctx->parent_ui, rt_null_node_(),
                                   scope, stable_key, false, &cinst, ctx->stats);
    if (r == LNV_OK) inst_link_child_(ctx->parent_in, cinst, NULL);
    return r;
}

static LnvResult inst_build_widget_node_(LnvLayoutInstance *inst, const LnvLayoutDoc *doc, uint32_t sema_idx,
                                         LnvNode parent_ui, LnvNode before_ui, const InstScope_ *scope,
                                         const char *stable_key_override,
                                         LnvLayoutInstNode_ **out_node, LnvLayoutPatchStats *stats)
{
    const LnvlSemaNode *sn = &doc->sema->nodes[sema_idx];
    const char *wname = rt_doc_str_(doc, doc->sema->syms[sn->sym_widget].name_str);
    LnvWidgetClassId wcls = 0u;
    LnvNode uin = {0u};
    LnvLayoutInstNode_ *in = NULL;
    InstBuildChildCtx_ bctx;
    LnvResult r;

    r = inst_find_widget_(inst, wname, &wcls);
    if (r != LNV_OK) return r;
    if (inst->live_node_count >= LNVL_SEMA_MAX_NODES) return LNV_ERR_LIMIT_EXCEEDED;
    r = lnv_node_create(inst->ui, wcls, &uin);
    if (r != LNV_OK) return r;
    if (parent_ui.id != 0u) {
        r = lnv_node_insert_before(inst->ui, parent_ui, uin, before_ui);
        if (r != LNV_OK) {
            lnv_node_destroy(inst->ui, uin);
            return r;
        }
    }

    in = (LnvLayoutInstNode_ *)lnv_alloc(inst->alloc, sizeof(*in), LNV_ALIGNOF(LnvLayoutInstNode_));
    if (in == NULL) {
        lnv_node_destroy(inst->ui, uin);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memset(in, 0, sizeof(*in));
    inst->live_node_count++;
    in->kind = LNV_LAYOUT_INST_KIND_WIDGET;
    in->ui_node = uin;
    in->widget_class = wcls;
    in->source_doc = doc;
    in->sema_node_idx = sema_idx;
    inst_node_save_scope_(in, scope);
    if (stable_key_override != NULL) {
        in->stable_key = rt_strdup_(inst->alloc, stable_key_override, strlen(stable_key_override));
        if (in->stable_key == NULL) { inst_node_destroy_(inst, in, true); return LNV_ERR_OUT_OF_MEMORY; }
    }

    r = inst_apply_widget_attrs_(inst, in, doc, sn, scope, false, NULL, NULL);
    if (r != LNV_OK) {
        inst_node_destroy_(inst, in, true);
        return r;
    }
    if (stats != NULL) stats->nodes_created++;

    bctx.inst = inst;
    bctx.parent_ui = uin;
    bctx.parent_in = in;
    bctx.stats = stats;
    r = inst_walk_widget_children_(inst, doc, sema_idx, scope, inst_build_child_cb_, &bctx);
    if (r == LNV_OK && doc->sema->nodes[sema_idx].machine_idx != UINT32_MAX) {
        r = lnv_layout_machine_code_()->attach(inst, in, NULL); /* its targets are there now */
    }
    if (r != LNV_OK) {
        inst_node_destroy_(inst, in, true);
        return r;
    }

    *out_node = in;
    return LNV_OK;
}

static LnvResult inst_build_node_(LnvLayoutInstance *inst, const LnvLayoutDoc *doc, uint32_t sema_idx,
                                  LnvNode parent_ui, LnvNode before_ui, const InstScope_ *scope,
                                  const char *stable_key_override, bool skip_when_wrap,
                                  LnvLayoutInstNode_ **out_node, LnvLayoutPatchStats *stats)
{
    const LnvlSemaNode *sn = &doc->sema->nodes[sema_idx];
    if (scope->depth >= LNVL_MAX_NESTING_DEPTH) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    if (sn->has_when && !skip_when_wrap) {
        return inst_build_when_node_(inst, doc, sema_idx, parent_ui, before_ui, scope,
                                     stable_key_override, out_node, stats);
    }
    if (sn->kind == LNVL_SNODE_REPEAT) {
        return inst_build_repeat_node_(inst, doc, sema_idx, parent_ui, before_ui, scope,
                                       stable_key_override, out_node, stats);
    }
    if (sn->kind == LNVL_SNODE_COMPONENT_REF) {
        return inst_build_comp_ref_node_(inst, doc, sema_idx, parent_ui, before_ui, scope,
                                         stable_key_override, out_node, stats);
    }
    if (sn->kind == LNVL_SNODE_WIDGET) {
        return inst_build_widget_node_(inst, doc, sema_idx, parent_ui, before_ui, scope,
                                       stable_key_override, out_node, stats);
    }
    return LNV_ERR_INVALID_DATA;
}

static void inst_restore_child_order_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *parent,
                                      LnvLayoutInstNode_ **old_order, uint32_t old_cnt,
                                      LnvLayoutInstNode_ **new_order, uint32_t new_cnt,
                                      bool reattach_ui)
{
    uint32_t j, oi;
    for (j = 0u; j < new_cnt; ++j) {
        bool was_old = false;
        if (new_order[j] == NULL) continue;
        for (oi = 0u; oi < old_cnt; ++oi) {
            if (old_order[oi] == new_order[j]) { was_old = true; break; }
        }
        if (!was_old) {
            inst_node_destroy_(inst, new_order[j], true);
        }
    }
    while (parent->first_child != NULL) {
        inst_unlink_child_(parent->first_child);
    }
    for (oi = 0u; oi < old_cnt; ++oi) {
        inst_unlink_child_(old_order[oi]);
        inst_link_child_(parent, old_order[oi], NULL);
        if (reattach_ui) {
            inst_move_all_live_ui_nodes_(inst->ui, old_order[oi], parent->ui_node, rt_null_node_());
        }
    }
}

/* ==== Differential Hot Reload Patching (RFC-0015 §6.3, RFC-0044 §5) ========================== */

static LnvResult inst_patch_node_(LnvLayoutInstance *inst, LnvLayoutInstNode_ **slot_ptr,
                                  const LnvLayoutDoc *new_doc, uint32_t new_sema_idx,
                                  LnvNode parent_ui, LnvNode before_ui, const InstScope_ *scope,
                                  const char *stable_key, LnvLayoutPatchStats *stats);

/* Peek through non-`when` COMPONENT_REF chain to check if terminal node is a plain WIDGET of matching class. */
static bool inst_can_preserve_widget_(LnvLayoutInstance *inst, const LnvLayoutDoc *doc, uint32_t sema_idx,
                                      uint32_t depth, LnvWidgetClassId old_wcls, LnvResult *out_err)
{
    const LnvlSemaDoc *sd = doc->sema;
    uint32_t cur = sema_idx;
    *out_err = LNV_OK;
    while (cur < sd->node_count) {
        const LnvlSemaNode *sn = &sd->nodes[cur];
        if (sn->has_when) return false;
        if (sn->kind == LNVL_SNODE_WIDGET) {
            const char *wn = rt_doc_str_(doc, sd->syms[sn->sym_widget].name_str);
            LnvWidgetClassId wcls = 0u;
            LnvResult r = inst_find_widget_(inst, wn, &wcls);
            if (r != LNV_OK) { *out_err = r; return false; }
            return wcls == old_wcls;
        }
        if (sn->kind != LNVL_SNODE_COMPONENT_REF || sn->sym_widget >= sd->comp_count) return false;
        if (depth >= LNVL_MAX_NESTING_DEPTH) { *out_err = LNV_ERR_LIMIT_EXCEEDED; return false; }
        depth++;
        cur = sd->comps[sn->sym_widget].template_root_node;
    }
    return false;
}

typedef struct InstPatchChildCtx_ {
    LnvLayoutInstance   *inst;
    LnvLayoutInstNode_  *parent_in;
    LnvLayoutInstNode_ **old_order;
    LnvLayoutInstNode_ **new_order;
    uint32_t             old_cnt;
    uint32_t             child_cnt;
    uint32_t             k;
    bool                 container_is_single;
    bool                 detached_for_single;
    LnvLayoutPatchStats *stats;
} InstPatchChildCtx_;

static LnvResult inst_patch_child_cb_(void *user, const LnvLayoutDoc *doc, uint32_t sema_idx,
                                      const InstScope_ *scope, const char *stable_key)
{
    InstPatchChildCtx_ *pctx = (InstPatchChildCtx_ *)user;
    LnvLayoutInstNode_ *parent = pctx->parent_in;
    LnvLayoutInstNode_ *match = NULL;
    LnvLayoutInstNode_ *c;
    LnvResult r;

    if (pctx->k >= pctx->child_cnt) return LNV_ERR_LIMIT_EXCEEDED;
    for (c = parent->first_child; c != NULL; c = c->next_sibling) {
        if (c->stable_key != NULL && strcmp(c->stable_key, stable_key) == 0) {
            match = c;
            break;
        }
    }
    if (match != NULL) {
        LnvLayoutInstNode_ *orig_match = match;
        inst_unlink_child_(match);
        r = inst_patch_node_(pctx->inst, &match, doc, sema_idx, parent->ui_node, rt_null_node_(),
                             scope, stable_key, pctx->stats);
        if (r != LNV_OK) return r;
        if (match != orig_match && pctx->old_order != NULL) {
            uint32_t oi;
            for (oi = 0u; oi < pctx->old_cnt; ++oi) {
                if (pctx->old_order[oi] == orig_match) {
                    pctx->old_order[oi] = match;
                    break;
                }
            }
        }
        pctx->new_order[pctx->k++] = match;
    } else {
        LnvLayoutInstNode_ *created = NULL;
        if (pctx->container_is_single && pctx->child_cnt == 1u && parent->first_child != NULL) {
            /* Single-child container (e.g. ScrollView{Text} -> ScrollView{Column}): detach
             * old UI child BEFORE building so no failed trial build or error log fires (44-E). */
            LnvLayoutInstNode_ *oc;
            for (oc = parent->first_child; oc != NULL; oc = oc->next_sibling) {
                inst_detach_ui_nodes_(pctx->inst->ui, oc, parent->ui_node);
            }
            pctx->detached_for_single = true;
        }
        r = inst_build_node_(pctx->inst, doc, sema_idx, parent->ui_node, rt_null_node_(),
                             scope, stable_key, false, &created, pctx->stats);
        if (r != LNV_OK) return r;
        pctx->new_order[pctx->k++] = created;
    }
    return LNV_OK;
}

static LnvResult inst_patch_repeat_node_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *old_in,
                                         const LnvLayoutDoc *new_doc, uint32_t new_sema_idx,
                                         LnvNode parent_ui, LnvNode before_ui, const InstScope_ *scope,
                                         LnvLayoutPatchStats *stats)
{
    const LnvlSemaNode *new_sn = &new_doc->sema->nodes[new_sema_idx];
    const char *new_key = (new_sn->repeat_key_str != 0u) ? rt_doc_str_(new_doc, new_sn->repeat_key_str) : NULL;
    char items_path[LNVL_BIND_MAX_PATH_BYTES + 16u];
    uint32_t count = 0u, old_cnt = 0u, i = 0u;
    bool parent_is_single = (parent_ui.id != 0u &&
                             inst_widget_is_single_child_(inst, lnv_node_widget(inst->ui, parent_ui)));
    bool old_detached = false;
    LnvLayoutBindSlot_ *old_binds = old_in->first_bind;
    LnvLayoutBindSlot_ *new_binds = NULL;
    LnvLayoutBindSlot_ *new_slot = NULL;
    LnvLayoutInstNode_ **old_order = NULL;
    RepeatRowPlan_ *plan = NULL;
    LnvLayoutInstNode_ *oc_it;
    LnvResult r;

    if (new_sn->first_child_idx == UINT32_MAX || new_sn->first_child_idx >= new_doc->sema->node_count ||
        new_sn->repeat_items_bcod >= new_doc->sema->bcod_count) {
        return LNV_ERR_INVALID_DATA;
    }
    r = repeat_resolve_items_path_(new_doc, new_sn, scope->repeat_prefix, items_path, sizeof(items_path));
    if (r != LNV_OK) return r;
    r = repeat_read_count_(inst, items_path, &count);
    if (r != LNV_OK) return r;

    /* Prepare new Repeat subscription before mutating old_in so early failure leaves old_in intact. */
    old_in->first_bind = NULL;
    r = bind_slot_alloc_(inst, old_in, &new_slot);
    if (r == LNV_OK) {
        new_slot->kind = LNV_LAYOUT_BIND_KIND_REPEAT;
        new_slot->doc = new_doc;
        new_slot->bcod_or_val_idx = new_sn->repeat_items_bcod;
        r = bind_slot_sub_model_(inst, new_slot, scope->repeat_prefix, scope->frame);
    }
    if (r != LNV_OK) {
        inst_node_clear_bindings_(inst, old_in, false);
        old_in->first_bind = old_binds;
        return r;
    }
    new_binds = old_in->first_bind;
    old_in->first_bind = old_binds;

    if (count == 0u) {
        while (old_in->first_child != NULL) {
            LnvLayoutInstNode_ *c = old_in->first_child;
            inst_unlink_child_(c);
            inst_node_destroy_(inst, c, true);
            if (stats != NULL) stats->nodes_destroyed++;
        }
        inst_node_clear_bindings_(inst, old_in, false);
        old_in->first_bind = new_binds;
        old_in->source_doc = new_doc;
        old_in->sema_node_idx = new_sema_idx;
        inst_node_save_scope_(old_in, scope);
        old_in->rebind_pending = false;
        return LNV_OK;
    }

    for (oc_it = old_in->first_child; oc_it != NULL; oc_it = oc_it->next_sibling) old_cnt++;
    if (old_cnt > 0u) {
        uint32_t oi = 0u;
        old_order = (LnvLayoutInstNode_ **)lnv_alloc_array(inst->alloc, old_cnt, sizeof(*old_order),
                                                           LNV_ALIGNOF(LnvLayoutInstNode_ *));
        if (old_order == NULL) { r = LNV_ERR_OUT_OF_MEMORY; goto fail_early; }
        for (oc_it = old_in->first_child; oc_it != NULL; oc_it = oc_it->next_sibling) old_order[oi++] = oc_it;
    }

    plan = (RepeatRowPlan_ *)lnv_alloc_array(inst->alloc, count, sizeof(*plan), LNV_ALIGNOF(RepeatRowPlan_));
    if (plan == NULL) { r = LNV_ERR_OUT_OF_MEMORY; goto fail_early; }
    memset(plan, 0, (size_t)count * sizeof(*plan));

    for (i = 0u; i < count; ++i) {
        char item_prefix[LNVL_BIND_MAX_PATH_BYTES + 16u];
        char key_buf[160];
        LnvLayoutInstNode_ *found = NULL;
        LnvLayoutInstNode_ *c;
        InstScope_ row_sc;
        int sn_pref = snprintf(item_prefix, sizeof(item_prefix), "%s[%u]", items_path, (unsigned)i);
        if (sn_pref < 0 || (size_t)sn_pref > LNVL_BIND_MAX_PATH_BYTES || (size_t)sn_pref >= sizeof(item_prefix)) {
            r = LNV_ERR_LIMIT_EXCEEDED;
            goto undo;
        }
        r = repeat_fetch_item_key_(inst, item_prefix, new_key, i, key_buf);
        if (r != LNV_OK) goto undo;

        /* Only match items with an explicit resolved key (never fallback "idx:"). */
        if (strncmp(key_buf, "key:", 4u) == 0) {
            for (c = old_in->first_child; c != NULL; c = c->next_sibling) {
                if (c->stable_key != NULL && strcmp(c->stable_key, key_buf) == 0) {
                    found = c;
                    break;
                }
            }
        }
        if (found != NULL) {
            LnvLayoutInstNode_ *orig_found = found;
            char *row_pref;
            if (orig_found->owned_repeat_prefix != NULL &&
                strcmp(orig_found->owned_repeat_prefix, item_prefix) == 0) {
                /* Detach ownership during inst_patch_node_ so a template-change rebuild destroying
                 * orig_found never frees the prefix borrowed by row_sc. */
                row_pref = orig_found->owned_repeat_prefix;
                orig_found->owned_repeat_prefix = NULL;
            } else {
                char *old_pref = orig_found->owned_repeat_prefix;
                row_pref = rt_strdup_(inst->alloc, item_prefix, (size_t)sn_pref);
                if (row_pref == NULL) { r = LNV_ERR_OUT_OF_MEMORY; goto undo; }
                inst_rewrite_row_prefix_(orig_found, old_pref, row_pref, (int32_t)i);
                orig_found->owned_repeat_prefix = NULL;
                rt_strfree_(inst->alloc, old_pref);
            }
            inst_unlink_child_(found);
            memset(&row_sc, 0, sizeof(row_sc));
            row_sc.repeat_prefix = row_pref;
            row_sc.repeat_index = (int32_t)i;
            row_sc.frame = scope->frame;
            row_sc.depth = scope->depth + 1u;
            r = inst_patch_node_(inst, &found, new_doc, new_sn->first_child_idx, parent_ui, before_ui,
                                 &row_sc, key_buf, stats);
            if (r != LNV_OK) {
                orig_found->owned_repeat_prefix = row_pref;
                goto undo;
            }
            found->owned_repeat_prefix = row_pref;
            if (found != orig_found && old_order != NULL) {
                uint32_t oi;
                for (oi = 0u; oi < old_cnt; ++oi) {
                    if (old_order[oi] == orig_found) {
                        old_order[oi] = found;
                        break;
                    }
                }
            }
            plan[i].node = found;
            plan[i].reused = true;
        } else {
            char *row_pref;
            if (parent_is_single && !old_detached && old_cnt > 0u) {
                uint32_t j;
                for (j = 0u; j < old_cnt; ++j) inst_detach_ui_nodes_(inst->ui, old_order[j], parent_ui);
                old_detached = true;
            }
            row_pref = rt_strdup_(inst->alloc, item_prefix, (size_t)sn_pref);
            if (row_pref == NULL) { r = LNV_ERR_OUT_OF_MEMORY; goto undo; }
            memset(&row_sc, 0, sizeof(row_sc));
            row_sc.repeat_prefix = row_pref;
            row_sc.repeat_index = (int32_t)i;
            row_sc.frame = scope->frame;
            row_sc.depth = scope->depth + 1u;
            r = inst_build_node_(inst, new_doc, new_sn->first_child_idx, parent_ui, before_ui,
                                 &row_sc, key_buf, false, &plan[i].node, stats);
            if (r != LNV_OK) {
                rt_strfree_(inst->alloc, row_pref);
                goto undo;
            }
            plan[i].node->owned_repeat_prefix = row_pref;
            plan[i].reused = false;
        }
    }

    if (old_detached) {
        uint32_t live_ui = 0u, j;
        for (j = 0u; j < count; ++j) live_ui += inst_count_live_ui_nodes_(plan[j].node);
        if (live_ui > 1u) {
            r = LNV_ERR_INVALID_ARGUMENT;
            goto undo;
        }
    }

    while (old_in->first_child != NULL) {
        LnvLayoutInstNode_ *c = old_in->first_child;
        inst_unlink_child_(c);
        inst_node_destroy_(inst, c, true);
        if (stats != NULL) stats->nodes_destroyed++;
    }
    for (i = 0u; i < count; ++i) {
        inst_link_child_(old_in, plan[i].node, NULL);
    }
    {
        LnvNode cursor = before_ui;
        for (i = count; i > 0u; --i) {
            inst_sync_ui_order_rev_(inst->ui, plan[i - 1u].node, parent_ui, &cursor);
        }
    }

    inst_node_clear_bindings_(inst, old_in, false);
    old_in->first_bind = new_binds;
    old_in->source_doc = new_doc;
    old_in->sema_node_idx = new_sema_idx;
    inst_node_save_scope_(old_in, scope);
    old_in->rebind_pending = false;
    r = LNV_OK;
    goto done;

undo:
    while (i-- > 0u) {
        if (plan[i].node != NULL && !plan[i].reused) inst_node_destroy_(inst, plan[i].node, true);
    }
    while (old_in->first_child != NULL) inst_unlink_child_(old_in->first_child);
    for (i = 0u; i < old_cnt; ++i) {
        inst_unlink_child_(old_order[i]);
        inst_link_child_(old_in, old_order[i], NULL);
        if (old_detached) inst_move_all_live_ui_nodes_(inst->ui, old_order[i], parent_ui, before_ui);
    }
fail_early:
    {
        LnvLayoutBindSlot_ *cur_binds = old_in->first_bind;
        old_in->first_bind = new_binds;
        inst_node_clear_bindings_(inst, old_in, false);
        old_in->first_bind = cur_binds;
    }
done:
    if (plan != NULL) {
        lnv_free(inst->alloc, plan, (size_t)count * sizeof(*plan), LNV_ALIGNOF(RepeatRowPlan_));
    }
    if (old_order != NULL) {
        lnv_free(inst->alloc, old_order, (size_t)old_cnt * sizeof(*old_order),
                 LNV_ALIGNOF(LnvLayoutInstNode_ *));
    }
    return r;
}

static LnvResult inst_patch_node_(LnvLayoutInstance *inst, LnvLayoutInstNode_ **slot_ptr,
                                  const LnvLayoutDoc *new_doc, uint32_t new_sema_idx,
                                  LnvNode parent_ui, LnvNode before_ui, const InstScope_ *scope,
                                  const char *stable_key, LnvLayoutPatchStats *stats)
{
    LnvLayoutInstNode_ *old_in = *slot_ptr;
    const LnvlSemaNode *new_sn = &new_doc->sema->nodes[new_sema_idx];
    LnvResult r = LNV_OK;

    if (scope->depth >= LNVL_MAX_NESTING_DEPTH) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }

    /* Preserve WIDGET or COMPONENT_REF in place when terminal node is a plain WIDGET of matching class. */
    if (old_in != NULL && old_in->kind == LNV_LAYOUT_INST_KIND_WIDGET && !new_sn->has_when &&
        (new_sn->kind == LNVL_SNODE_WIDGET || new_sn->kind == LNVL_SNODE_COMPONENT_REF)) {
        LnvResult peek_err = LNV_OK;
        bool can_preserve = inst_can_preserve_widget_(inst, new_doc, new_sema_idx, scope->depth,
                                                      old_in->widget_class, &peek_err);
        if (peek_err != LNV_OK) return peek_err;
        if (can_preserve) {
            uint32_t target_idx = new_sema_idx;
            InstScope_ eff_scope = *scope;
            LnvLayoutParamFrame_ *new_frames = NULL;
            uint32_t child_cnt = 0u, old_cnt = 0u;
            LnvLayoutInstNode_ **old_order = NULL;
            LnvLayoutInstNode_ **new_order = NULL;
            LnvLayoutInstNode_ *oc_it;
            bool container_is_single = inst_widget_is_single_child_(inst, old_in->widget_class);
            bool attrs_committed = false;
            InstPatchChildCtx_ pctx;

            /* Phase 0: build new frames, count expanded children (incl. Slots), and allocate order
             * snapshots BEFORE mutating old_in so early failures leave old_in 100% untouched. */
            if (new_sn->kind == LNVL_SNODE_COMPONENT_REF) {
                r = inst_unwind_comp_refs_(inst, new_doc, new_sema_idx, parent_ui, scope,
                                           &target_idx, &eff_scope, &new_frames);
                if (r != LNV_OK) return r;
            }
            r = inst_walk_widget_children_(inst, new_doc, target_idx, &eff_scope, NULL, &child_cnt);
            if (r != LNV_OK) goto patch_fail;
            if (container_is_single && child_cnt > 1u) {
                r = LNV_ERR_INVALID_ARGUMENT;
                goto patch_fail;
            }
            for (oc_it = old_in->first_child; oc_it != NULL; oc_it = oc_it->next_sibling) old_cnt++;
            if (old_cnt > 0u) {
                uint32_t oi = 0u;
                old_order = (LnvLayoutInstNode_ **)lnv_alloc_array(inst->alloc, old_cnt, sizeof(*old_order),
                                                                   LNV_ALIGNOF(LnvLayoutInstNode_ *));
                if (old_order == NULL) { r = LNV_ERR_OUT_OF_MEMORY; goto patch_fail; }
                for (oc_it = old_in->first_child; oc_it != NULL; oc_it = oc_it->next_sibling) old_order[oi++] = oc_it;
            }
            if (child_cnt > 0u) {
                new_order = (LnvLayoutInstNode_ **)lnv_alloc_array(inst->alloc, child_cnt, sizeof(*new_order),
                                                                   LNV_ALIGNOF(LnvLayoutInstNode_ *));
                if (new_order == NULL) { r = LNV_ERR_OUT_OF_MEMORY; goto patch_fail; }
                memset(new_order, 0, (size_t)child_cnt * sizeof(*new_order));
            }

            r = inst_apply_widget_attrs_(inst, old_in, new_doc, &new_doc->sema->nodes[target_idx],
                                         &eff_scope, true, stats, &attrs_committed);
            if (attrs_committed) {
                old_in->source_doc = new_doc;
                old_in->sema_node_idx = target_idx;
                inst_node_save_scope_(old_in, &eff_scope);
                inst_node_clear_bindings_(inst, old_in, true); /* they read the old document */
            }
            if (r != LNV_OK) goto patch_fail;
            if (stats != NULL) stats->nodes_preserved++;

            memset(&pctx, 0, sizeof(pctx));
            pctx.inst = inst;
            pctx.parent_in = old_in;
            pctx.old_order = old_order;
            pctx.new_order = new_order;
            pctx.old_cnt = old_cnt;
            pctx.child_cnt = child_cnt;
            pctx.container_is_single = container_is_single;
            pctx.stats = stats;
            r = inst_walk_widget_children_(inst, new_doc, target_idx, &eff_scope, inst_patch_child_cb_, &pctx);
            if (r != LNV_OK) {
                inst_restore_child_order_(inst, old_in, old_order, old_cnt, new_order, pctx.k,
                                          pctx.detached_for_single);
                goto patch_fail;
            }

            /* Destroy unmatched old children. */
            while (old_in->first_child != NULL) {
                LnvLayoutInstNode_ *rem = old_in->first_child;
                inst_unlink_child_(rem);
                inst_node_destroy_(inst, rem, true);
                if (stats != NULL) stats->nodes_destroyed++;
            }

            /* Re-link matched/created children in exact new order and sync ALL UI sibling nodes (44-D). */
            {
                uint32_t j;
                LnvNode cursor = rt_null_node_();
                for (j = 0u; j < pctx.k; ++j) {
                    inst_link_child_(old_in, new_order[j], NULL);
                }
                for (j = pctx.k; j > 0u; --j) {
                    inst_sync_ui_order_rev_(inst->ui, new_order[j - 1u], old_in->ui_node, &cursor);
                }
            }
            /* Every node in the subtree now uses new_frames; free all previous frames. */
            if (old_in->param_frames != NULL || new_frames != NULL) {
                LnvLayoutParamFrame_ *old_frames = old_in->param_frames;
                old_in->param_frames = new_frames;
                frame_list_free_(inst->alloc, old_frames);
            }
            if (old_in->machine != NULL || old_in->source_doc->sema->nodes[old_in->sema_node_idx].machine_idx != UINT32_MAX) {
                r = lnv_layout_machine_code_()->patch(inst, old_in);
            }
            goto patch_done;

        patch_fail:
            if (!attrs_committed) {
                /* Nothing on old_in or its children changed: free new_frames completely. */
                frame_list_free_(inst->alloc, new_frames);
            } else if (new_frames != NULL) {
                /* Keep both new_frames (for old_in & already-patched children) and old_frames
                 * (for unpatched restored children); each node uses its own scope_frame. */
                LnvLayoutParamFrame_ **tail = &new_frames;
                while (*tail != NULL) tail = &(*tail)->next;
                *tail = old_in->param_frames;
                old_in->param_frames = new_frames;
            }
        patch_done:
            if (old_order != NULL) {
                lnv_free(inst->alloc, old_order, (size_t)old_cnt * sizeof(*old_order),
                         LNV_ALIGNOF(LnvLayoutInstNode_ *));
            }
            if (new_order != NULL) {
                lnv_free(inst->alloc, new_order, (size_t)child_cnt * sizeof(*new_order),
                         LNV_ALIGNOF(LnvLayoutInstNode_ *));
            }
            return r;
        }
    }

    /* Patch keyed Repeat in place by key, preserving row widgets/focus/text (KI-1103). */
    if (old_in != NULL && old_in->kind == LNV_LAYOUT_INST_KIND_REPEAT && !new_sn->has_when &&
        new_sn->kind == LNVL_SNODE_REPEAT) {
        const LnvlSemaNode *old_sn = &old_in->source_doc->sema->nodes[old_in->sema_node_idx];
        const char *old_key = (old_sn->repeat_key_str != 0u) ? rt_doc_str_(old_in->source_doc, old_sn->repeat_key_str) : NULL;
        const char *new_key = (new_sn->repeat_key_str != 0u) ? rt_doc_str_(new_doc, new_sn->repeat_key_str) : NULL;
        if (old_key != NULL && old_key[0] != '\0' && new_key != NULL && new_key[0] != '\0') {
            return inst_patch_repeat_node_(inst, old_in, new_doc, new_sema_idx, parent_ui, before_ui, scope, stats);
        }
    }

    /* Otherwise replace node cleanly: build NEW subtree FIRST so OOM leaves OLD subtree intact! */
    {
        LnvLayoutInstNode_ *replacement = NULL;
        LnvNode anchor = (old_in != NULL) ? inst_first_live_ui_node_(old_in) : before_ui;
        bool parent_is_single = (old_in != NULL && parent_ui.id != 0u &&
                                 inst_widget_is_single_child_(inst, lnv_node_widget(inst->ui, parent_ui)));
        if (parent_is_single) {
            /* Single-child parent container: detach old UI node(s) upfront, restore on failure (44-E). */
            LnvNode last_ui = inst_last_live_ui_node_(old_in);
            LnvNode after_old = (last_ui.id != 0u) ? lnv_node_next_sibling(inst->ui, last_ui) : before_ui;
            inst_detach_ui_nodes_(inst->ui, old_in, parent_ui);
            r = inst_build_node_(inst, new_doc, new_sema_idx, parent_ui, after_old, scope, stable_key, false, &replacement, stats);
            if (r != LNV_OK) {
                inst_move_all_live_ui_nodes_(inst->ui, old_in, parent_ui, after_old);
            }
        } else {
            r = inst_build_node_(inst, new_doc, new_sema_idx, parent_ui, anchor, scope, stable_key, false, &replacement, stats);
        }
        if (r != LNV_OK) return r;
        if (old_in != NULL) {
            inst_node_destroy_(inst, old_in, true);
            if (stats != NULL) stats->nodes_destroyed++;
        }
        *slot_ptr = replacement;
        return LNV_OK;
    }
}

/* ==== Model Replacement Recursive Rebind ===================================================== */

static LnvResult inst_rebind_model_rec_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *in)
{
    LnvLayoutBindSlot_ *s;
    LnvLayoutInstNode_ *c;
    LnvResult first_err = LNV_OK;
    LnvResult r;
    if (in == NULL) return LNV_OK;

    for (s = in->first_bind; s != NULL; s = s->next_owner) {
        if (s->bound_model_gen == inst->model_gen) continue; /* already bound during when/Repeat sync (44-A) */
        s->last_eval_err = LNV_OK;
        if (s->kind == LNV_LAYOUT_BIND_KIND_TWOWAY) {
            if (s->ui_bind_sub.id != 0u) {
                lnv_ui_unsubscribe(inst->ui, s->ui_bind_sub);
                s->ui_bind_sub.id = 0u;
            }
            if (inst->model != NULL) {
                const LnvlSemaBcod *bc = &s->doc->sema->bcods[s->bcod_or_val_idx];
                char pbuf[LNVL_BIND_MAX_PATH_BYTES + 16u];
                r = (bc->dep_count > 0u)
                        ? path_join_(pbuf, sizeof(pbuf),
                                     rt_doc_str_(s->doc, s->doc->sema->u32_pool[bc->dep_start]),
                                     in->repeat_prefix, NULL, NULL)
                        : LNV_ERR_INVALID_DATA;
                if (r == LNV_OK) {
                    LnvBindingDesc bd = lnv_binding_desc_default();
                    bd.model = inst->model;
                    bd.path = pbuf;
                    bd.mode = LNV_BINDING_TWO_WAY;
                    bd.convert = twoway_convert_cb_;
                    bd.user = s;
                    r = lnv_node_bind(inst->ui, s->ui_node, s->prop_id, &bd, &s->ui_bind_sub);
                }
                if (r != LNV_OK) {
                    if (first_err == LNV_OK) first_err = r;
                    (void)apply_twoway_fallback_(inst, in, s, NULL, NULL, NULL);
                } else {
                    s->bound_model_gen = inst->model_gen;
                }
            } else {
                LnvResult fr = apply_twoway_fallback_(inst, in, s, NULL, NULL, NULL);
                if (fr != LNV_OK && first_err == LNV_OK) first_err = fr;
                s->bound_model_gen = inst->model_gen;
            }
        } else {
            r = bind_slot_sub_model_(inst, s, in->repeat_prefix, in->scope_frame);
            if (r != LNV_OK && first_err == LNV_OK) first_err = r;
            if ((s->kind == LNV_LAYOUT_BIND_KIND_PROP || s->kind == LNV_LAYOUT_BIND_KIND_TR ||
                 s->kind == LNV_LAYOUT_BIND_KIND_PARAM) && s->ui_cb != NULL) {
                /* Even when subscribe failed, bound_model_gen != model_gen makes eval_slot_prop_or_tr_
                 * evaluate with env.model == NULL so the binding applies its fallback cleanly. */
                s->ui_cb(s->ui_cb_user, s->proxy_path);
            } else if (s->kind == LNV_LAYOUT_BIND_KIND_STYLE) {
                LnvResult sr = style_sync_(inst, in);
                if (sr != LNV_OK && first_err == LNV_OK) first_err = sr;
            }
        }
        if (inst->destroying || inst->destroy_pending) return LNV_ERR_PRECONDITION;
    }

    if (in->kind == LNV_LAYOUT_INST_KIND_WHEN) {
        r = when_sync_(inst, in);
        if (r != LNV_OK && first_err == LNV_OK) first_err = r;
    } else if (in->kind == LNV_LAYOUT_INST_KIND_REPEAT) {
        r = repeat_sync_(inst, in);
        if (r != LNV_OK && first_err == LNV_OK) first_err = r;
    }
    if (inst->destroying || inst->destroy_pending) return LNV_ERR_PRECONDITION;

    for (c = in->first_child; c != NULL; c = c->next_sibling) {
        r = inst_rebind_model_rec_(inst, c);
        if (r != LNV_OK && first_err == LNV_OK) first_err = r;
        if (inst->destroying || inst->destroy_pending) return LNV_ERR_PRECONDITION;
    }
    return first_err;
}

static void inst_unsub_model_rec_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *in)
{
    LnvLayoutBindSlot_ *s;
    LnvLayoutInstNode_ *c;
    if (in == NULL) return;
    for (s = in->first_bind; s != NULL; s = s->next_owner) {
        if (s->kind == LNV_LAYOUT_BIND_KIND_TWOWAY && s->ui_bind_sub.id != 0u) {
            lnv_ui_unsubscribe(inst->ui, s->ui_bind_sub);
            s->ui_bind_sub.id = 0u;
        }
        bind_slot_unsub_model_(inst, s);
    }
    for (c = in->first_child; c != NULL; c = c->next_sibling) {
        inst_unsub_model_rec_(inst, c);
    }
}

/* ==== Another Language (RFC-0038 §3) ========================================================= */

/* Evaluates a non-binding tr() value. A string stays valid until the next evaluation. */
static LnvResult inst_eval_tr_(LnvLayoutInstance *inst, const LnvlSemaDoc *sd, const LnvlSemaVal *sv, LnvValueType type,
                               const LnvPropertyInfo *pinfo, LnvNode ui_node, const LnvLayoutParamFrame_ *pf,
                               LnvValue *out)
{
    LnvResult r;
    memset(out, 0, sizeof(*out));
    inst->eval_depth++;
    r = rt_sema_val_to_ui_(inst, sd, sv, type, pinfo, ui_node, lnv_ui_effective_theme_(inst->ui, ui_node),
                           pf, &inst->tr_scratch, out);
    inst->eval_depth--;
    return r == LNV_OK && rt_has_nul_(out) ? LNV_ERR_INVALID_DATA : r;
}

static void inst_tr_failed_(LnvLayoutInstance *inst, LnvNode ui_node, LnvPropId prop, LnvResult err)
{
    if (inst->destroying || inst->destroy_pending) return;
    if (err == LNV_ERR_OUT_OF_MEMORY) inst->retranslate_oom = true;
    layout_emit_prop_diag_(inst, ui_node, prop, err, LNV_LAYOUT_TR_FAILED_MSG_);
}

static bool inst_retranslate_frame_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *in, LnvLayoutParamFrame_ *pf)
{
    uint32_t i;
    LnvNode at = inst_first_live_ui_node_(in);
    frame_compute_masks_(pf);
    for (i = 0u; i < pf->count && i < 64u; ++i) {
        uint32_t steps = 0u;
        LnvResult r;
        if (((pf->tr_mask >> i) & 1u) == 0u) continue;
        if (pf->outer != NULL && pf->outer->dynamic != 0ull) {
            uint64_t om = frame_slot_outer_mask_(pf, i);
            if (om != 0ull) {
                r = frame_refresh_(inst, pf->outer, om, at, 0u, NULL, &steps, true, 0u, NULL);
                if (inst->destroying || inst->destroy_pending) return false;
                if (r == LNV_ERR_OUT_OF_MEMORY) inst_tr_failed_(inst, at, 0u, r);
            }
        }
        r = frame_eval_param_(inst, pf, i, at, 0u, NULL, &steps, true, true, NULL);
        if (inst->destroying || inst->destroy_pending) return false;
        if (r != LNV_OK) inst_tr_failed_(inst, at, 0u, r);
        if (inst->destroying || inst->destroy_pending) return false;
    }
    return true;
}

/* The frame of the component around a component is behind it in the list, and has to be done first. */
static bool inst_retranslate_frames_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *in)
{
    LnvLayoutParamFrame_ *done = NULL;
    while (in->param_frames != done) {
        LnvLayoutParamFrame_ *pf = in->param_frames;
        while (pf->next != done) pf = pf->next;
        if (!inst_retranslate_frame_(inst, in, pf)) return false;
        done = pf;
    }
    return true;
}

/* The property still has the text that the layout has set, and is not a text that the user is working on. */
static bool inst_text_is_ours_(LnvLayoutInstance *inst, const LnvLayoutInstNode_ *in, LnvPropId prop, uint32_t hash,
                               LnvPropertyInfo *out_info)
{
    LnvValue cur;
    LnvResult r;
    if (hash == 0u || lnv_ui_property_info(inst->ui, prop, out_info) != LNV_OK) return false;
    if (hash == LNV_LAYOUT_TEXT_NOT_SET_) { /* a TextArea or a ComboBox keeps what the user types to itself at first */
        return lnv_node_value_source(inst->ui, in->ui_node, prop) != LNV_SOURCE_LOCAL &&
               !lnv_ui_text_was_typed_(inst->ui, in->ui_node, prop);
    }
    r = lnv_ui_prop_as_set_(inst->ui, in->ui_node, prop, &cur);
    if (r == LNV_ERR_OUT_OF_MEMORY) inst_tr_failed_(inst, in->ui_node, prop, r);
    return r == LNV_OK && rt_text_hash_(&cur) == hash &&
           (prop != LNV_PROP_TEXT || !lnv_ui_text_is_being_edited_(inst->ui, in->ui_node));
}

/* Sets a property without a binding. */
static void inst_retranslate_value_(LnvLayoutInstance *inst, const LnvLayoutInstNode_ *in, LnvPropId prop,
                                    const LnvlSemaDoc *sd, const LnvlSemaVal *sv, uint32_t *io_hash)
{
    LnvPropertyInfo pinfo;
    LnvValue val;
    LnvResult r;
    if (!inst_text_is_ours_(inst, in, prop, *io_hash, &pinfo)) return;
    r = inst_eval_tr_(inst, sd, sv, pinfo.type, &pinfo, in->ui_node, in->scope_frame, &val);
    if (inst->destroying || inst->destroy_pending) return;
    if (r == LNV_OK) {
        const uint32_t hash = rt_text_hash_(&val);
        r = lnv_node_set(inst->ui, in->ui_node, prop, &val);
        if (r == LNV_OK) *io_hash = hash;
    }
    if (r != LNV_OK && r != LNV_ERR_STALE_HANDLE) inst_tr_failed_(inst, in->ui_node, prop, r);
}

static LnvResult inst_retranslate_onetime_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *in, LnvLayoutAppliedProp_ *p,
                                           uint64_t tr_params)
{
    const LnvlSemaDoc *sd = p->val_doc->sema;
    const LnvlSemaBcod *bc = &sd->bcods[p->val_idx];
    if ((bc->param_mask & tr_params) != 0u) {
        LnvPropertyInfo pinfo;
        InstScope_ sc;
        inst_scope_from_node_(&sc, in, 0u);
        if (!inst_text_is_ours_(inst, in, p->prop_id, p->text_hash, &pinfo)) return LNV_OK;
        return apply_onetime_binding_(inst, in, p->val_doc, p->prop_id, &pinfo, p->val_idx, &sc, p);
    }
    if (p->onetime == LNV_LAYOUT_ONETIME_FALLBACK_ && bc->has_fallback && bc->fallback_val_idx < sd->val_count &&
        sema_val_is_tr_(&sd->vals[bc->fallback_val_idx], tr_params)) {
        inst_retranslate_value_(inst, in, p->prop_id, sd, &sd->vals[bc->fallback_val_idx], &p->text_hash);
    }
    return LNV_OK;
}

static bool inst_retranslate_rec_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *in)
{
    LnvLayoutBindSlot_ *s;
    LnvLayoutInstNode_ *c;
    uint64_t tr_params;
    uint32_t i;
    bool built = false;

    if (!inst_retranslate_frames_(inst, in)) return false;
    tr_params = (in->scope_frame != NULL) ? in->scope_frame->tr_mask : 0u;
    for (i = 0u; i < in->applied_prop_count; ++i) {
        LnvLayoutAppliedProp_ *p = &in->applied_props[i];
        if (p->prop_id == 0u || p->val_doc == NULL) continue;
        if (!p->is_binding) {
            const LnvlSemaVal *sv = &p->val_doc->sema->vals[p->val_idx];
            if (sema_val_is_tr_(sv, tr_params)) {
                inst_retranslate_value_(inst, in, p->prop_id, p->val_doc->sema, sv, &p->text_hash);
            }
        } else if (p->onetime != LNV_LAYOUT_ONETIME_NO_) {
            LnvResult r = inst_retranslate_onetime_(inst, in, p, tr_params);
            if (r != LNV_OK) inst_tr_failed_(inst, in->ui_node, p->prop_id, r);
        }
        if (inst->destroying || inst->destroy_pending) return false;
    }

    for (s = in->first_bind; s != NULL; s = s->next_owner) {
        const LnvlSemaDoc *sd = s->doc->sema;
        const LnvlSemaBcod *bc = (s->kind == LNV_LAYOUT_BIND_KIND_PROP || s->kind == LNV_LAYOUT_BIND_KIND_TWOWAY)
                                     ? &sd->bcods[s->bcod_or_val_idx] : NULL;
        const LnvlSemaVal *fallback = bc != NULL && bc->has_fallback && bc->fallback_val_idx < sd->val_count
                                          ? &sd->vals[bc->fallback_val_idx] : NULL;
        const bool fallback_tr = fallback != NULL && sema_val_is_tr_(fallback, tr_params);
        const bool reads_tr = (slot_param_mask_(s) & tr_params) != 0ull;
        if (s->machine_input != UINT32_MAX) {
            if (s->kind == LNV_LAYOUT_BIND_KIND_TR || fallback_tr || reads_tr) {
                s->last_eval_err = LNV_OK;
                s->ui_cb(s->ui_cb_user, s->proxy_path);
            }
        } else if (s->kind == LNV_LAYOUT_BIND_KIND_TWOWAY) {
            if (s->ui_bind_sub.id == 0u && fallback_tr) {
                inst_retranslate_value_(inst, in, s->prop_id, sd, fallback, &s->fallback_hash);
            }
        } else if (s->kind == LNV_LAYOUT_BIND_KIND_WHEN) {
            if (reads_tr) {
                const bool was_active = in->when_active;
                const LnvResult r = when_sync_(inst, in);
                if (inst->destroying || inst->destroy_pending) return false;
                if (r != LNV_OK) inst_tr_failed_(inst, inst_enclosing_ui_parent_(inst, in), 0u, r);
                built = in->when_active && !was_active; /* in the new language */
            }
        } else if (s->kind == LNV_LAYOUT_BIND_KIND_TR ||
                   ((s->kind == LNV_LAYOUT_BIND_KIND_PROP || s->kind == LNV_LAYOUT_BIND_KIND_PARAM) &&
                    (fallback_tr || reads_tr))) {
            LnvResult r;
            if (lnv_ui_text_was_typed_(inst->ui, s->ui_node, s->prop_id)) continue;
            s->last_eval_err = LNV_OK; /* a failure is one for this language */
            r = lnv_ui_binding_refresh_(inst->ui, s->ui_bind_sub);
            if (inst->destroying || inst->destroy_pending) return false;
            if (r != LNV_OK) inst_tr_failed_(inst, s->ui_node, s->prop_id, r);
        }
        if (inst->destroying || inst->destroy_pending) return false;
    }

    for (c = built ? NULL : in->first_child; c != NULL; c = c->next_sibling) {
        if (!inst_retranslate_rec_(inst, c)) return false;
    }
    return true;
}

LnvResult lnv_layout_instance_retranslate(LnvLayoutInstance *inst)
{
    LnvResult r;
    if (inst == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(inst->ctx);
    if (r != LNV_OK) return r;
    if (inst->busy_depth > 0u || inst->destroying || inst->destroy_pending) return LNV_ERR_PRECONDITION;
    r = lnv_ui_mutable_(inst->ui, "lnv_layout_instance_retranslate");
    if (r != LNV_OK) return r;

    inst->busy_depth++;
    inst->struct_sync_active = true;
    inst->retranslating = true;
    inst->retranslate_oom = false;
    if (inst->root != NULL && inst_retranslate_rec_(inst, inst->root)) sync_queue_drain_(inst);
    inst->retranslating = false;
    inst->struct_sync_active = false;
    if (inst->retranslate_oom) r = LNV_ERR_OUT_OF_MEMORY;
    if (inst->destroy_pending) r = LNV_ERR_PRECONDITION;
    inst_leave_busy_(inst);
    return r;
}

/* ==== Public Runtime API (RFC-0015 §6.3) ===================================================== */

LnvResult lnv_layout_instantiate(LnvUi *ui, LnvLayoutDoc *doc,
                                 const LnvLayoutInstantiateDesc *desc,
                                 LnvLayoutInstance **out_instance)
{
    LnvContext *ctx;
    const LnvAllocator *alloc;
    LnvNode parent;
    LnvLayoutInstance *inst = NULL;
    InstScope_ root_scope;
    char *root_key = NULL;
    LnvResult r;

    if (out_instance != NULL) *out_instance = NULL;
    if (ui == NULL || doc == NULL || doc->sema == NULL || out_instance == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    ctx = lnv_ui_context(ui);
    r = lnv_context_check_thread(ctx);
    if (r != LNV_OK) return r;
    r = lnv_ui_mutable_(ui, "lnv_layout_instantiate");
    if (r != LNV_OK) return r;
    if (doc->sema->doc_kind != LNVL_DOC_UI || doc->sema->root_node_idx >= doc->sema->node_count) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (desc != NULL && desc->size < sizeof(LnvLayoutInstantiateDesc)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    parent = (desc != NULL && desc->parent.id != 0u) ? desc->parent : lnv_ui_root(ui);
    if (!lnv_node_is_valid(ui, parent)) return LNV_ERR_STALE_HANDLE;

    alloc = lnv_context_allocator(ctx);
    inst = (LnvLayoutInstance *)lnv_alloc(alloc, sizeof(*inst), LNV_ALIGNOF(LnvLayoutInstance));
    if (inst == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(inst, 0, sizeof(*inst));
    inst->ui = ui;
    inst->ctx = ctx;
    inst->alloc = alloc;
    inst->mount_parent = parent;
    inst->doc = doc;
    inst->proxy_model.vtbl = &k_proxy_model_vtbl_;
    inst->model_gen = 1u;
    lnv_strbuf_init(&inst->tr_scratch, alloc);
    lnv_strbuf_init(&inst->tr_args_scratch, alloc);
    lnv_strbuf_init(&inst->proxy_ret_buf, alloc);

    if (desc != NULL) {
        inst->model = desc->model;
        if (desc->hooks != NULL) {
            if (desc->hooks->size < sizeof(LnvLayoutResolveHooks)) {
                lnv_strbuf_destroy(&inst->proxy_ret_buf);
                lnv_strbuf_destroy(&inst->tr_args_scratch);
                lnv_strbuf_destroy(&inst->tr_scratch);
                lnv_free(alloc, inst, sizeof(*inst), LNV_ALIGNOF(LnvLayoutInstance));
                return LNV_ERR_INVALID_ARGUMENT;
            }
            inst->hooks = *desc->hooks;
        }
        inst->on_eval_error = desc->on_eval_error;
        inst->eval_error_user = desc->user;
    }

    inst->late.run = inst_run_late_;
    inst->late.user = inst;
    lnv_context_object_created(ctx);

    r = lnv_layout_vm_init_(&inst->vm, alloc);
    if (r != LNV_OK) { lnv_layout_instance_destroy(inst); return r; }
    r = inst_retain_doc_(inst, doc);
    if (r != LNV_OK) { lnv_layout_instance_destroy(inst); return r; }

    root_key = compute_child_stable_key_(alloc, doc, doc->sema->root_node_idx, 0u);
    if (root_key == NULL) { lnv_layout_instance_destroy(inst); return LNV_ERR_OUT_OF_MEMORY; }

    inst_scope_from_outer_(&root_scope, NULL, 0u);
    inst->busy_depth++;
    inst->struct_sync_active = true;
    inst->first_build = true;
    r = inst_build_node_(inst, doc, doc->sema->root_node_idx, parent, rt_null_node_(), &root_scope,
                         root_key, false, &inst->root, NULL);
    if (r == LNV_OK && !inst->destroying && !inst->destroy_pending) {
        sync_queue_drain_(inst);
    }
    inst->first_build = false;
    inst->struct_sync_active = false;
    inst->busy_depth--;
    rt_strfree_(alloc, root_key);
    if (r != LNV_OK || inst->destroy_pending) {
        LnvResult err = (r != LNV_OK) ? r : LNV_ERR_PRECONDITION;
        inst->destroy_pending = false;
        lnv_layout_instance_destroy(inst);
        return err;
    }

    *out_instance = inst;
    return LNV_OK;
}

void lnv_layout_instance_destroy(LnvLayoutInstance *inst)
{
    LnvContext *ctx;
    const LnvAllocator *alloc;
    uint32_t i;
    if (inst == NULL) return;
    if (lnv_context_check_thread(inst->ctx) != LNV_OK) return;
    if (inst->busy_depth > 0u) {
        inst->destroying = true;
        inst->destroy_pending = true;
        return;
    }
    if (lnv_ui_late_if_read_only_(inst->ui, &inst->late)) { /* its nodes could not be destroyed now */
        inst->destroying = true;
        inst->destroy_pending = true;
        return;
    }
    lnv_ui_late_forget_(inst->ui, &inst->late);
    ctx = inst->ctx;
    alloc = inst->alloc;
    inst->destroying = true;
    /* Guard reentrant destroy from model unsubscribe / UI teardown callbacks (44-S). */
    inst->busy_depth++;
    if (inst->root != NULL) {
        inst_node_destroy_(inst, inst->root, true);
        inst->root = NULL;
    }
    sync_queue_clear_(inst);
    prop_sync_clear_(inst);
    inst->busy_depth--;
    inst->destroy_pending = false;
    if (inst->bind_slots != NULL) {
        lnv_free(alloc, inst->bind_slots, (size_t)inst->bind_slot_cap * sizeof(LnvLayoutBindSlot_ *),
                 LNV_ALIGNOF(LnvLayoutBindSlot_ *));
        inst->bind_slots = NULL;
    }
    if (inst->free_slots != NULL) {
        lnv_free(alloc, inst->free_slots, (size_t)inst->free_slot_cap * sizeof(uint32_t),
                 LNV_ALIGNOF(uint32_t));
        inst->free_slots = NULL;
    }
    for (i = 0u; i < inst->retained_doc_count; ++i) {
        if (inst->retained_docs[i] != NULL) lnv_layout_doc_release(inst->retained_docs[i]);
    }
    if (inst->retained_docs != NULL) {
        lnv_free(alloc, inst->retained_docs, (size_t)inst->retained_doc_cap * sizeof(LnvLayoutDoc *),
                 LNV_ALIGNOF(LnvLayoutDoc *));
    }
    lnv_layout_vm_destroy_(&inst->vm);
    lnv_strbuf_destroy(&inst->proxy_ret_buf);
    lnv_strbuf_destroy(&inst->tr_args_scratch);
    lnv_strbuf_destroy(&inst->tr_scratch);
    lnv_free(alloc, inst, sizeof(*inst), LNV_ALIGNOF(LnvLayoutInstance));
    lnv_context_object_destroyed(ctx);
}

LnvNode lnv_layout_instance_root(const LnvLayoutInstance *inst)
{
    if (inst == NULL || inst->destroying || inst->destroy_pending ||
        lnv_context_check_thread(inst->ctx) != LNV_OK) {
        return rt_null_node_();
    }
    return inst_first_live_ui_node_(inst->root);
}

LnvResult lnv_layout_instance_set_model(LnvLayoutInstance *inst, LnvModel *model)
{
    LnvResult r;
    if (inst == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(inst->ctx);
    if (r != LNV_OK) return r;
    if (inst->busy_depth > 0u || inst->destroying || inst->destroy_pending) {
        return LNV_ERR_PRECONDITION;
    }
    r = lnv_ui_mutable_(inst->ui, "lnv_layout_instance_set_model"); /* before anything is done: half of it would stay */
    if (r != LNV_OK) return r;

    inst->busy_depth++;
    inst->struct_sync_active = true;
    inst_unsub_model_rec_(inst, inst->root);
    inst->model = model;
    inst->model_gen++;
    if (inst->model_gen == 0u) inst->model_gen = 1u;
    r = inst_rebind_model_rec_(inst, inst->root);
    if (!inst->destroying && !inst->destroy_pending) {
        sync_queue_drain_(inst);
    }
    if (!inst->destroying && !inst->destroy_pending) {
        const LnvLayoutMachineOps_ *machines = lnv_layout_machine_code_();
        const LnvResult settled = machines != NULL ? machines->settle(inst, inst->root) : LNV_OK;
        if (r == LNV_OK) r = settled;
    }
    inst->struct_sync_active = false;
    if (inst->destroy_pending && r == LNV_OK) r = LNV_ERR_PRECONDITION;
    inst_leave_busy_(inst);
    return r;
}

LnvResult lnv_layout_apply_patch(LnvLayoutInstance *inst, LnvLayoutDoc *new_doc,
                                 LnvLayoutPatchStats *out_stats)
{
    LnvLayoutPatchStats stats;
    InstScope_ root_scope;
    char *root_key;
    LnvResult r;

    memset(&stats, 0, sizeof(stats));
    if (out_stats != NULL) *out_stats = stats;
    if (inst == NULL || new_doc == NULL || new_doc->sema == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(inst->ctx);
    if (r != LNV_OK) return r;
    if (inst->busy_depth > 0u || inst->destroying || inst->destroy_pending) {
        return LNV_ERR_PRECONDITION;
    }
    r = lnv_ui_mutable_(inst->ui, "lnv_layout_apply_patch");
    if (r != LNV_OK) return r;
    if (new_doc->sema->doc_kind != LNVL_DOC_UI || new_doc->sema->root_node_idx >= new_doc->sema->node_count) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    /* Retain new_doc BEFORE mutating anything so partial OOM never leaves dangling pointers! */
    r = inst_retain_doc_(inst, new_doc);
    if (r != LNV_OK) return r;

    root_key = compute_child_stable_key_(inst->alloc, new_doc, new_doc->sema->root_node_idx, 0u);
    if (root_key == NULL) return LNV_ERR_OUT_OF_MEMORY;

    inst_scope_from_outer_(&root_scope, NULL, 0u);

    inst->busy_depth++;
    inst->struct_sync_active = true;
    r = inst_patch_node_(inst, &inst->root, new_doc, new_doc->sema->root_node_idx,
                         inst->mount_parent, rt_null_node_(), &root_scope, root_key, &stats);
    if (!inst->destroying && !inst->destroy_pending) {
        sync_queue_drain_(inst);
    }
    inst->struct_sync_active = false;
    rt_strfree_(inst->alloc, root_key);
    if (out_stats != NULL) *out_stats = stats;

    if (inst->destroy_pending) {
        if (r == LNV_OK) r = LNV_ERR_PRECONDITION;
    } else if (r == LNV_OK) {
        inst->doc = new_doc;
        inst_prune_retained_docs_(inst, new_doc);
    } else {
        /* Keep both old doc(s) and new_doc retained (RFC-0015 §6.3 #7): zero UAF if caller releases new_doc! */
        lnv_log_write(lnv_context_log_sink(inst->ctx), LNV_LOG_ERROR, "layout", NULL, 0,
                      "lnv_layout_apply_patch failed (%d); instance remains valid and consistent", (int)r);
    }
    inst_leave_busy_(inst);
    return r;
}
