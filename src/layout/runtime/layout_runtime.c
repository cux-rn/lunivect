/*
 * Lunivect Layout Runtime - instantiation, reactive bindings, Repeat, when, Component expansion,
 * and differential hot reload with OOM safety & multi-doc retention (T3-LAY-03, RFC-0015 §5–§6).
 * SPDX-License-Identifier: MIT
 */
#include "layout_internal.h"
#include "../../ui/ui_class_list.h"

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
#define LNV_LAYOUT_BIND_KIND_STYLE  5u

#define LNV_LAYOUT_MAX_SLOT_DEPS    256u

#define LNV_PARAM_BIND_CONST_       0u
#define LNV_PARAM_BIND_BCOD_        1u
#define LNV_PARAM_BIND_FORWARD_     2u
#define LNV_PARAM_BIND_TR_          3u

typedef struct LnvLayoutInstNode_ LnvLayoutInstNode_;
typedef struct LnvLayoutBindSlot_ LnvLayoutBindSlot_;
typedef struct LnvLayoutEventSub_ LnvLayoutEventSub_;
typedef struct LnvLayoutParamFrame_ LnvLayoutParamFrame_;

typedef struct LnvLayoutParamBind_ {
    uint8_t  kind;        /* LNV_PARAM_BIND_* */
    uint8_t  vtype;       /* declared LnvlSemaCompParam.vtype */
    uint16_t outer_slot;  /* FORWARD: param slot in pf->outer_frame */
    uint32_t bcod_or_val; /* BCOD: bcod_idx; TR: val_idx */
    uint32_t default_val; /* cp->has_default ? cp->default_val_idx : UINT32_MAX */
} LnvLayoutParamBind_;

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
    LnvLayoutInstance          *inst;
    LnvLayoutInstNode_         *owner;
    uint32_t                    slot_id;
    uint8_t                     kind;            /* LNV_LAYOUT_BIND_KIND_* */
    uint8_t                     is_param_direct; /* 1: direct `param "x"` binding (PROP/TWOWAY/WHEN) */
    uint16_t                    param_slot;      /* valid when is_param_direct != 0 */
    bool                        alive;
    LnvNode                     ui_node;
    LnvPropId                   prop_id;
    LnvPropertyInfo             prop_info;
    const LnvLayoutDoc         *doc;
    uint32_t                    bcod_or_val_idx; /* bcod_idx for PROP/WHEN/REPEAT; val_idx for TR; style_idx for STYLE */
    char                        proxy_path[24];  /* "b_<slot_id>" for proxy LnvModel */
    char                       *twoway_path;     /* resolved path for TWO_WAY */
    const LnvLayoutParamFrame_ *twoway_pf;       /* originating param frame for param-direct TWO_WAY */
    uint16_t                    twoway_slot;     /* originating param slot in twoway_pf */
    LnvSubscription             ui_bind_sub;     /* from lnv_node_bind */
    LnvModelChangedFn           ui_cb;           /* registered by ui_binding on proxy_model */
    void                       *ui_cb_user;
    uint64_t                   *dep_tokens;      /* tokens on inst->model */
    char                      **dep_paths;       /* resolved dependency paths */
    uint32_t                    dep_count;
    uint32_t                    bound_model_gen; /* inst->model_gen when subscribed (44-A) */
    bool                        prop_sync_queued;/* deferred during reentrant VM/TR eval (44-B) */
    LnvLayoutBindSlot_         *prop_sync_prev;
    LnvLayoutBindSlot_         *prop_sync_next;
    LnvResult                   last_eval_err;   /* throttles duplicate on_eval_error notifications */
    uint32_t                    fallback_hash;   /* rt_text_hash_ of the fallback that a TWO_WAY without a model has set */
    LnvLayoutBindSlot_         *next_owner;
};

struct LnvLayoutParamFrame_ {
    LnvValue                    *vals;
    const LnvlSemaDoc           *raw_doc;
    uint32_t                    *raw_val_idxs;
    char                       **strs;
    LnvGradientStop            **stops;
    LnvGridTrack               **tracks;
    LnvLayoutParamBind_         *binds;               /* NULL when all params are constant/onetime */
    uint32_t                     count;
    /* For lnv_layout_instance_retranslate: where the values come from. */
    uint64_t                     tr_mask;             /* bit `slot`: the value is a tr(), or a parameter outside that is one */
    uint64_t                     onetime_fb_mask;     /* bit `slot`: onetime bind fell back to fallback/default */
    const LnvLayoutDoc          *doc;
    uint32_t                     comp_node;           /* the reference to the component */
    uint32_t                     outer_count;
    const LnvValue              *outer_vals;          /* the scope of the reference; in a frame that lives longer */
    const LnvLayoutParamFrame_  *outer_frame;         /* caller's active param frame (or NULL) */
    const LnvLayoutInstNode_    *owner_node;          /* component root node (live Repeat prefix/index) */
    const char                  *build_repeat_prefix; /* caller Repeat prefix while owner_node is NULL during build */
    int32_t                      build_repeat_index;
    LnvLayoutParamFrame_        *next;
};

typedef struct LnvLayoutCallerFrame_ {
    const LnvLayoutDoc                 *doc;
    uint32_t                            comp_node;           /* caller's COMPONENT_REF sema node */
    uint32_t                            target_comp;         /* callee component index in doc->sema->comps */
    const LnvValue                     *param_vals;
    const LnvlSemaDoc                  *param_raw_doc;
    const uint32_t                     *param_raw_val_idxs;
    uint32_t                            param_count;
    const LnvLayoutParamFrame_         *param_frame;
    const char                         *repeat_prefix;
    char                               *owned_repeat_prefix; /* non-NULL only in cloned chains */
    int32_t                             repeat_index;
    const struct LnvLayoutCallerFrame_ *parent;
    struct LnvLayoutCallerFrame_       *owned_next;          /* non-NULL only in cloned chains */
} LnvLayoutCallerFrame_;

struct LnvLayoutInstNode_ {
    uint8_t              kind;
    uint8_t              comp_chain_depth; /* number of nested COMPONENT_REF wrappers sharing this root */
    bool                 when_active;
    bool                 sync_queued;    /* in inst->sync_head..sync_tail deferred queue (KI-299) */
    bool                 sync_waits;     /* in inst->wait_head..wait_tail, for the next update: there was no memory (KI-397) */
    bool                 sync_told;      /* ... and on_eval_error has said so */
    LnvNode              ui_node;        /* valid for WIDGET */
    LnvWidgetClassId     widget_class;   /* valid for WIDGET */
    char                *stable_key;
    char                *repeat_prefix;  /* non-NULL for Repeat item root & descendants */
    int32_t              repeat_index;   /* >= 0 inside Repeat, else -1 */
    LnvLayoutParamFrame_ *param_frames;  /* owned param frames; head = innermost component */
    const LnvValue      *scope_param_vals;  /* borrowed from enclosing component root */
    const LnvlSemaDoc   *scope_param_raw_doc;
    const uint32_t      *scope_param_raw_val_idxs;
    uint32_t             scope_param_count;
    const LnvLayoutParamFrame_ *scope_param_frame;
    LnvLayoutCallerFrame_ *owned_caller;    /* cloned caller chain preserved across when/Repeat for Slot */
    const LnvLayoutDoc  *source_doc;
    uint32_t             sema_node_idx;
    const char          *id_override;       /* WHEN at the root of a component: the id in the reference; in the document */
    char                *repeat_items_path; /* resolved items path for REPEAT host */
    LnvTheme            *local_theme;

    LnvLayoutAppliedProp_ *applied_props;
    uint32_t               applied_prop_count;
    char                 **applied_classes;
    uint32_t               applied_class_count;

    LnvLayoutBindSlot_    *first_bind;
    LnvLayoutEventSub_   **event_subs;
    uint32_t               event_sub_count;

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
    LnvGradientStop       proxy_ret_stops[LNVL_SEMA_MAX_GRAD_STOPS];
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
    LnvUiLate_            late;             /* a `when`, a Repeat or the end of the instance waits: nothing in the UI may change now */
};

typedef struct InstScope_ {
    const char                 *repeat_prefix;
    int32_t                     repeat_index;
    const LnvValue             *param_vals;
    const LnvlSemaDoc          *param_raw_doc;
    const uint32_t             *param_raw_val_idxs;
    uint32_t                    param_count;
    const LnvLayoutParamFrame_ *param_frame;
    const LnvLayoutCallerFrame_ *caller;       /* arbitrary-depth component caller chain for forwarded Slots */
    const char                 *id_override;
    uint32_t                    depth;         /* combined widget + component expansion depth */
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
static void layout_emit_prop_diag_(LnvLayoutInstance *inst, LnvNode ui_node, LnvPropId pid, LnvResult err, const char *msg);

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

/* Resolve `raw` against `repeat_prefix` into caller-provided buffer (zero heap alloc). */
static LnvResult rt_resolve_dep_path_buf_(const char *raw, const char *repeat_prefix,
                                          char *buf, size_t cap, size_t *out_len)
{
    size_t rlen = strlen(raw);
    if (repeat_prefix != NULL) {
        size_t plen = strlen(repeat_prefix);
        if (strcmp(raw, "item") == 0) {
            if (plen >= cap) return LNV_ERR_LIMIT_EXCEEDED;
            memcpy(buf, repeat_prefix, plen + 1u);
            if (out_len != NULL) *out_len = plen;
            return LNV_OK;
        }
        if (rlen > 5u && (memcmp(raw, "item.", 5u) == 0 || memcmp(raw, "item[", 5u) == 0)) {
            size_t tail = rlen - 4u;
            if (plen >= cap || tail >= cap - plen) return LNV_ERR_LIMIT_EXCEEDED;
            memcpy(buf, repeat_prefix, plen);
            memcpy(buf + plen, raw + 4u, tail + 1u);
            if (out_len != NULL) *out_len = plen + tail;
            return LNV_OK;
        }
    }
    if (rlen >= cap) return LNV_ERR_LIMIT_EXCEEDED;
    memcpy(buf, raw, rlen + 1u);
    if (out_len != NULL) *out_len = rlen;
    return LNV_OK;
}

static LnvResult rt_resolve_dep_path_(const LnvAllocator *alloc, const char *raw, const char *repeat_prefix,
                                      char **out_str)
{
    char tmp[LNVL_BIND_MAX_PATH_BYTES + 32u];
    size_t n = 0u;
    LnvResult r = rt_resolve_dep_path_buf_(raw, repeat_prefix, tmp, sizeof(tmp), &n);
    if (r != LNV_OK) return r;
    *out_str = rt_strdup_(alloc, tmp, n);
    return *out_str != NULL ? LNV_OK : LNV_ERR_OUT_OF_MEMORY;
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

static void inst_free_param_arrays_(const LnvAllocator *alloc, LnvValue *pvals, uint32_t *praw_idxs,
                                    char **pstrs, LnvGradientStop **pstops, LnvGridTrack **ptracks,
                                    uint32_t count)
{
    uint32_t i;
    if (pstops != NULL) {
        for (i = 0u; i < count; ++i) {
            if (pstops[i] != NULL && pvals != NULL && pvals[i].type == LNV_VALUE_BRUSH &&
                pvals[i].u.brush.stop_count > 0u) {
                lnv_free(alloc, pstops[i], (size_t)pvals[i].u.brush.stop_count * sizeof(LnvGradientStop),
                         LNV_ALIGNOF(LnvGradientStop));
            }
        }
        lnv_free(alloc, pstops, (size_t)count * sizeof(LnvGradientStop *), LNV_ALIGNOF(LnvGradientStop *));
    }
    if (ptracks != NULL) {
        for (i = 0u; i < count; ++i) {
            if (ptracks[i] != NULL && pvals != NULL && pvals[i].type == LNV_VALUE_TRACKS &&
                pvals[i].u.tracks.count > 0u) {
                lnv_free(alloc, ptracks[i], (size_t)pvals[i].u.tracks.count * sizeof(LnvGridTrack),
                         LNV_ALIGNOF(LnvGridTrack));
            }
        }
        lnv_free(alloc, ptracks, (size_t)count * sizeof(LnvGridTrack *), LNV_ALIGNOF(LnvGridTrack *));
    }
    if (pstrs != NULL) {
        for (i = 0u; i < count; ++i) rt_strfree_(alloc, pstrs[i]);
        lnv_free(alloc, pstrs, (size_t)count * sizeof(char *), LNV_ALIGNOF(char *));
    }
    if (praw_idxs != NULL) {
        lnv_free(alloc, praw_idxs, (size_t)count * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    if (pvals != NULL) {
        lnv_free(alloc, pvals, (size_t)count * sizeof(LnvValue), LNV_ALIGNOF(LnvValue));
    }
}

static void inst_free_param_frame_list_(const LnvAllocator *alloc, LnvLayoutParamFrame_ *pf)
{
    while (pf != NULL) {
        LnvLayoutParamFrame_ *next_pf = pf->next;
        inst_free_param_arrays_(alloc, pf->vals, pf->raw_val_idxs, pf->strs, pf->stops, pf->tracks, pf->count);
        if (pf->binds != NULL) {
            lnv_free(alloc, pf->binds, (size_t)pf->count * sizeof(LnvLayoutParamBind_),
                     LNV_ALIGNOF(LnvLayoutParamBind_));
        }
        lnv_free(alloc, pf, sizeof(*pf), LNV_ALIGNOF(LnvLayoutParamFrame_));
        pf = next_pf;
    }
}

/* Live caller Repeat prefix/index for a component parameter frame (RFC-0044 §2.6, §3). */
static const char *frame_repeat_prefix_(const LnvLayoutParamFrame_ *pf)
{
    if (pf == NULL) return NULL;
    return (pf->owner_node != NULL) ? pf->owner_node->repeat_prefix : pf->build_repeat_prefix;
}

static int32_t frame_repeat_index_(const LnvLayoutParamFrame_ *pf)
{
    if (pf == NULL) return -1;
    return (pf->owner_node != NULL) ? pf->owner_node->repeat_index : pf->build_repeat_index;
}

static const LnvLayoutParamFrame_ *inst_find_param_frame_(const LnvLayoutInstNode_ *in)
{
    if (in == NULL) return NULL;
    return in->scope_param_frame;
}

static bool param_slot_is_dynamic_(const LnvLayoutParamFrame_ *pf, uint16_t slot)
{
    return pf != NULL && pf->binds != NULL && slot < pf->count && pf->binds[slot].kind != LNV_PARAM_BIND_CONST_;
}

/* Follow FORWARD chains to check if a component param originates from a TWOWAY pure-path binding. */
static bool param_resolve_twoway_(const LnvLayoutParamFrame_ *pf, uint16_t slot,
                                  const LnvLayoutParamFrame_ **out_pf, uint16_t *out_slot)
{
    uint32_t guard = 0u;
    while (pf != NULL && pf->binds != NULL && slot < pf->count && guard++ < LNVL_MAX_NESTING_DEPTH) {
        const LnvLayoutParamBind_ *pb = &pf->binds[slot];
        if (pb->kind == LNV_PARAM_BIND_FORWARD_) {
            slot = pb->outer_slot;
            pf = pf->outer_frame;
            continue;
        }
        if (pb->kind == LNV_PARAM_BIND_BCOD_) {
            const LnvlSemaBcod *bc = &pf->doc->sema->bcods[pb->bcod_or_val];
            if (bc->mode == LNVL_BIND_MODE_TWOWAY && bc->is_pure_path && bc->dep_count > 0u) {
                if (out_pf != NULL) *out_pf = pf;
                if (out_slot != NULL) *out_slot = slot;
                return true;
            }
        }
        break;
    }
    return false;
}

static bool tr_val_is_dynamic_(const LnvlSemaDoc *doc, const LnvlSemaVal *sv, const LnvLayoutParamFrame_ *pf)
{
    uint32_t i;
    if (sv->kind != LNVL_VALP_TR) return false;
    for (i = 0u; i < sv->u.tr.arg_count; ++i) {
        const LnvlSemaTrArg *ta = &doc->tr_args[sv->u.tr.arg_start + i];
        if (ta->is_bind) return true;
        if (ta->index < doc->val_count) {
            const LnvlSemaVal *asv = &doc->vals[ta->index];
            if (asv->kind == LNVL_VALP_PARAM && param_slot_is_dynamic_(pf, asv->u.param_slot)) return true;
        }
    }
    return false;
}

static bool style_block_has_dynamic_param_(const LnvlSemaDoc *doc, const LnvlSemaStyleBlock *blk,
                                           const LnvLayoutParamFrame_ *pf)
{
    uint32_t i, j;
    if (pf == NULL || pf->binds == NULL || blk == NULL) return false;
    for (i = 0u; i < blk->rule_count; ++i) {
        const LnvlSemaStyleRule *sr = &doc->style_rules[blk->rule_start + i];
        for (j = 0u; j < sr->setter_count; ++j) {
            uint32_t vidx = doc->style_setters[sr->setter_start + j].val_idx;
            if (vidx < doc->val_count && doc->vals[vidx].kind == LNVL_VALP_PARAM &&
                param_slot_is_dynamic_(pf, doc->vals[vidx].u.param_slot)) {
                return true;
            }
        }
    }
    return false;
}

/* The frame that owns `vals`. A value that is looked up late is LNV_VALUE_NONE in there; only the frame says which it is. */
static const LnvLayoutParamFrame_ *inst_frame_of_(const LnvLayoutInstNode_ *in, const LnvValue *vals)
{
    for (; in != NULL; in = in->parent) {
        const LnvLayoutParamFrame_ *pf;
        for (pf = in->param_frames; pf != NULL; pf = pf->next) {
            if (pf->vals == vals) return pf;
        }
    }
    return NULL;
}

static void inst_find_params_ex_(const LnvLayoutInstNode_ *in, const LnvValue **out_vals,
                                 const LnvlSemaDoc **out_raw_doc, const uint32_t **out_raw_idxs,
                                 uint32_t *out_cnt)
{
    const LnvLayoutInstNode_ *cur = in;
    if (out_raw_doc != NULL) *out_raw_doc = NULL;
    if (out_raw_idxs != NULL) *out_raw_idxs = NULL;
    while (cur != NULL) {
        if (cur->param_frames != NULL && cur->param_frames->vals != NULL && cur->param_frames->count > 0u) {
            *out_vals = cur->param_frames->vals;
            if (out_raw_doc != NULL) *out_raw_doc = cur->param_frames->raw_doc;
            if (out_raw_idxs != NULL) *out_raw_idxs = cur->param_frames->raw_val_idxs;
            *out_cnt = cur->param_frames->count;
            return;
        }
        if (cur->scope_param_vals != NULL && cur->scope_param_count > 0u) {
            if (cur->scope_param_raw_val_idxs != NULL) {
                if (out_raw_doc != NULL) *out_raw_doc = cur->scope_param_raw_doc;
                if (out_raw_idxs != NULL) *out_raw_idxs = cur->scope_param_raw_val_idxs;
            } else if (out_raw_idxs != NULL) {
                const LnvLayoutParamFrame_ *pf = inst_frame_of_(cur, cur->scope_param_vals);
                if (pf != NULL) {
                    if (out_raw_doc != NULL) *out_raw_doc = pf->raw_doc;
                    *out_raw_idxs = pf->raw_val_idxs;
                }
            }
            *out_vals = cur->scope_param_vals;
            *out_cnt = cur->scope_param_count;
            return;
        }
        cur = cur->parent;
    }
    *out_vals = NULL;
    *out_cnt = 0u;
}

static void inst_find_params_(const LnvLayoutInstNode_ *in, const LnvValue **out_vals, uint32_t *out_cnt)
{
    inst_find_params_ex_(in, out_vals, NULL, NULL, out_cnt);
}

static uint32_t inst_node_depth_(const LnvLayoutInstNode_ *in);

static void inst_free_caller_chain_(const LnvAllocator *alloc, LnvLayoutCallerFrame_ *head)
{
    while (head != NULL) {
        LnvLayoutCallerFrame_ *next = head->owned_next;
        rt_strfree_(alloc, head->owned_repeat_prefix);
        lnv_free(alloc, head, sizeof(*head), LNV_ALIGNOF(LnvLayoutCallerFrame_));
        head = next;
    }
}

static LnvResult inst_clone_caller_chain_(const LnvAllocator *alloc, const LnvLayoutCallerFrame_ *src,
                                          LnvLayoutCallerFrame_ **out_head)
{
    LnvLayoutCallerFrame_ *head = NULL;
    LnvLayoutCallerFrame_ *prev = NULL;
    const LnvLayoutCallerFrame_ *cur = src;
    *out_head = NULL;
    while (cur != NULL) {
        LnvLayoutCallerFrame_ *copy =
            (LnvLayoutCallerFrame_ *)lnv_alloc(alloc, sizeof(*copy), LNV_ALIGNOF(LnvLayoutCallerFrame_));
        if (copy == NULL) {
            inst_free_caller_chain_(alloc, head);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        *copy = *cur;
        copy->owned_repeat_prefix = NULL;
        copy->parent = NULL;
        copy->owned_next = NULL;
        if (cur->repeat_prefix != NULL) {
            copy->owned_repeat_prefix = rt_strdup_(alloc, cur->repeat_prefix, strlen(cur->repeat_prefix));
            if (copy->owned_repeat_prefix == NULL) {
                lnv_free(alloc, copy, sizeof(*copy), LNV_ALIGNOF(LnvLayoutCallerFrame_));
                inst_free_caller_chain_(alloc, head);
                return LNV_ERR_OUT_OF_MEMORY;
            }
            copy->repeat_prefix = copy->owned_repeat_prefix;
        }
        if (prev == NULL) {
            head = copy;
        } else {
            prev->parent = copy;
            prev->owned_next = copy;
        }
        prev = copy;
        cur = cur->parent;
    }
    *out_head = head;
    return LNV_OK;
}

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

/* Reconstruct an InstScope_ from an instantiated node (preserves deferred params and caller chain). */
static void inst_scope_from_node_(InstScope_ *out, const LnvLayoutInstNode_ *in, uint32_t depth_delta)
{
    memset(out, 0, sizeof(*out));
    out->repeat_prefix = in->repeat_prefix;
    out->repeat_index = in->repeat_index;
    inst_find_params_ex_(in, &out->param_vals, &out->param_raw_doc, &out->param_raw_val_idxs, &out->param_count);
    out->param_frame = inst_find_param_frame_(in);
    out->caller = in->owned_caller;
    out->id_override = in->id_override;
    out->depth = inst_node_depth_(in) + depth_delta;
}

static LnvResult inst_node_save_scope_(const LnvAllocator *alloc, LnvLayoutInstNode_ *in,
                                       const InstScope_ *scope, bool save_caller)
{
    in->repeat_index = scope->repeat_index;
    in->scope_param_vals = scope->param_vals;
    in->scope_param_raw_doc = scope->param_raw_doc;
    in->scope_param_raw_val_idxs = scope->param_raw_val_idxs;
    in->scope_param_count = scope->param_count;
    in->scope_param_frame = scope->param_frame;
    if (save_caller && scope->caller != NULL) {
        return inst_clone_caller_chain_(alloc, scope->caller, &in->owned_caller);
    }
    return LNV_OK;
}

/* ==== Unified Bound Parameter Evaluation & Dependency Collection (RFC-0044 §2–§3) ============ */

typedef struct ParamEvalCtx_ {
    LnvLayoutInstance          *inst;
    LnvModel                   *model;
    LnvNode                     ui_node;
    LnvPropId                   prop_id;
    LnvLayoutBindSlot_         *slot;
    const LnvLayoutParamFrame_ *cur_pf;
    uint32_t                    param_depth;
    bool                        had_eval_err;
} ParamEvalCtx_;

static LnvResult eval_param_slot_(ParamEvalCtx_ *ec, const LnvLayoutParamFrame_ *pf, uint16_t slot,
                                  LnvValueType target_type, const LnvPropertyInfo *pinfo,
                                  LnvLayoutVmExecState_ *exec, LnvValue *out_ui, LnvLayoutBVal_ *out_bval);

static LnvResult vm_resolve_param_cb_(void *user, LnvLayoutVmScratch_ *vm, uint16_t slot,
                                      LnvLayoutVmExecState_ *exec, LnvLayoutBVal_ *out_bval)
{
    ParamEvalCtx_ *ec = (ParamEvalCtx_ *)user;
    LNV_UNUSED(vm);
    return eval_param_slot_(ec, ec->cur_pf, slot, LNV_VALUE_NONE, NULL, exec, NULL, out_bval);
}

static void param_report_error_(ParamEvalCtx_ *ec, const LnvLayoutParamFrame_ *pf, uint16_t slot,
                                LnvResult err, const char *detail)
{
    char msg[224];
    const LnvlSemaDoc *sd = pf->doc->sema;
    const LnvlSemaComp *comp = &sd->comps[sd->nodes[pf->comp_node].sym_widget];
    const char *pname = (slot < comp->param_count)
                            ? rt_doc_str_(pf->doc, sd->comp_params[comp->param_start + slot].name_str)
                            : "?";
    ec->had_eval_err = true;
    (void)snprintf(msg, sizeof(msg), "param '%s': %s", pname,
                   (detail != NULL && detail[0] != '\0') ? detail : "evaluation failed");
    if (ec->slot != NULL) {
        rt_notify_eval_error_(ec->inst, ec->slot, err, msg);
    } else if (ec->inst->on_eval_error != NULL) {
        ec->inst->on_eval_error(ec->inst->eval_error_user, ec->ui_node, ec->prop_id, err, msg);
    }
}

static LnvResult promote_ui_val_(const LnvValue *in, LnvValueType target_type,
                                 const LnvPropertyInfo *pinfo, LnvValue *out)
{
    *out = *in;
    if (target_type == LNV_VALUE_NONE || in->type == target_type) return LNV_OK;
    if (target_type == LNV_VALUE_BRUSH && in->type == LNV_VALUE_COLOR) {
        out->type = LNV_VALUE_BRUSH;
        out->u.brush = lnv_paint_solid(in->u.color);
        return LNV_OK;
    }
    if (target_type == LNV_VALUE_FLOAT && in->type == LNV_VALUE_INT32) {
        out->type = LNV_VALUE_FLOAT;
        out->u.f = (float)in->u.i;
        return LNV_OK;
    }
    if (target_type == LNV_VALUE_LENGTH && (in->type == LNV_VALUE_INT32 || in->type == LNV_VALUE_FLOAT)) {
        out->type = LNV_VALUE_LENGTH;
        out->u.length = lnv_length_dp(in->type == LNV_VALUE_INT32 ? (float)in->u.i : in->u.f);
        return LNV_OK;
    }
    if (target_type == LNV_VALUE_INT32 && in->type == LNV_VALUE_FLOAT) {
        int32_t iv = 0;
        LnvResult cr = lnv_layout_f32_to_i32_checked_(in->u.f, &iv);
        if (cr != LNV_OK) return cr;
        out->type = LNV_VALUE_INT32;
        out->u.i = iv;
        return LNV_OK;
    }
    if (target_type == LNV_VALUE_ENUM && in->type == LNV_VALUE_STRING &&
        pinfo != NULL && pinfo->value_names != NULL && in->u.str.ptr != NULL) {
        uint32_t i;
        for (i = 0u; i < pinfo->value_name_count; ++i) {
            if (pinfo->value_names[i] != NULL && strlen(pinfo->value_names[i]) == in->u.str.len &&
                memcmp(pinfo->value_names[i], in->u.str.ptr, in->u.str.len) == 0) {
                out->type = LNV_VALUE_ENUM;
                out->u.bits = i;
                return LNV_OK;
            }
        }
        return LNV_ERR_INVALID_ARGUMENT;
    }
    return LNV_ERR_INVALID_ARGUMENT;
}

static void init_vm_env_(LnvLayoutVmEvalEnv_ *env, ParamEvalCtx_ *ec, const LnvlSemaDoc *sd,
                         const char *repeat_prefix, int32_t repeat_index,
                         const LnvLayoutParamFrame_ *pf, const LnvValue *pvals, uint32_t pcnt)
{
    memset(env, 0, sizeof(*env));
    env->doc = sd;
    env->model = ec->model;
    env->repeat_prefix = repeat_prefix;
    env->repeat_index = repeat_index;
    env->param_vals = (pf != NULL) ? pf->vals : pvals;
    env->param_count = (pf != NULL) ? pf->count : pcnt;
    if (pf != NULL && pf->binds != NULL) {
        ec->cur_pf = pf;
        env->resolve_param = vm_resolve_param_cb_;
        env->resolve_param_user = ec;
    }
}

static LnvResult eval_tr_val_ex_(LnvLayoutInstance *inst, const LnvLayoutDoc *doc, const LnvlSemaVal *sv,
                                 const LnvLayoutParamFrame_ *pf, LnvModel *model,
                                 const char *repeat_prefix, int32_t repeat_index,
                                 LnvNode ui_node, LnvPropId prop_id, LnvLayoutBindSlot_ *slot,
                                 LnvValue *out_val)
{
    const char *key = rt_doc_str_(doc, sv->u.tr.key_str);
    LnvValue arg_vals[16];
    size_t str_offs[16];
    bool in_arg_scratch[16];
    uint32_t ac = sv->u.tr.arg_count;
    uint32_t i;
    size_t args_base = inst->tr_args_scratch.len;
    ParamEvalCtx_ ec;
    LnvLayoutVmEvalEnv_ env;

    memset(&ec, 0, sizeof(ec));
    ec.inst = inst;
    ec.model = model;
    ec.ui_node = ui_node;
    ec.prop_id = prop_id;
    ec.slot = slot;
    init_vm_env_(&env, &ec, doc->sema, repeat_prefix, repeat_index, pf,
                 pf != NULL ? pf->vals : NULL, pf != NULL ? pf->count : 0u);

    if (ac > 16u) ac = 16u;
    memset(str_offs, 0, sizeof(str_offs));
    memset(in_arg_scratch, 0, sizeof(in_arg_scratch));

    for (i = 0u; i < ac; ++i) {
        const LnvlSemaTrArg *ta = &doc->sema->tr_args[sv->u.tr.arg_start + i];
        memset(&arg_vals[i], 0, sizeof(arg_vals[i]));
        if (ta->is_bind && ta->index < doc->sema->bcod_count) {
            LnvLayoutBVal_ bv;
            LnvResult er = lnv_layout_vm_eval_(&inst->vm, &env, &doc->sema->bcods[ta->index], &bv);
            if (inst->destroying || inst->destroy_pending) { inst->tr_args_scratch.len = args_base; return LNV_ERR_NOT_FOUND; }
            if (er == LNV_ERR_OUT_OF_MEMORY) { inst->tr_args_scratch.len = args_base; return er; }
            if (er == LNV_OK) {
                if (bv.kind == LNV_BVAL_INT64_) {
                    if (bv.u.i64 < INT32_MIN || bv.u.i64 > INT32_MAX) {
                        lnv_log_write(lnv_context_log_sink(inst->ctx), LNV_LOG_WARN, "layout", NULL, 0,
                                      "tr() argument exceeds int32 range; skipped");
                        if (inst->on_eval_error != NULL) {
                            inst->on_eval_error(inst->eval_error_user, ui_node, prop_id,
                                                LNV_ERR_OVERFLOW, "tr() argument exceeds int32 range; skipped");
                        }
                        if (inst->destroying || inst->destroy_pending) { inst->tr_args_scratch.len = args_base; return LNV_ERR_NOT_FOUND; }
                        continue;
                    }
                    arg_vals[i].type = LNV_VALUE_INT32;
                    arg_vals[i].u.i = (int32_t)bv.u.i64;
                } else if (bv.kind == LNV_BVAL_DOUBLE_) {
                    arg_vals[i].type = LNV_VALUE_FLOAT;
                    arg_vals[i].u.f = (float)bv.u.f64;
                } else if (bv.kind == LNV_BVAL_BOOL_) {
                    arg_vals[i].type = LNV_VALUE_BOOL;
                    arg_vals[i].u.b = bv.u.b;
                } else if (bv.kind == LNV_BVAL_STRING_) {
                    er = lnv_layout_bval_to_ui_(&inst->vm, &bv, LNV_VALUE_STRING, NULL, &arg_vals[i]);
                    if (er == LNV_ERR_OUT_OF_MEMORY) { inst->tr_args_scratch.len = args_base; return er; }
                }
            }
        } else if (!ta->is_bind && ta->index < doc->sema->val_count) {
            const LnvlSemaVal *asv = &doc->sema->vals[ta->index];
            if (asv->kind == LNVL_VALP_PARAM && param_slot_is_dynamic_(pf, asv->u.param_slot)) {
                LnvLayoutVmExecState_ ex = { 0u, 0u };
                LnvResult er = eval_param_slot_(&ec, pf, asv->u.param_slot, LNV_VALUE_NONE, NULL,
                                                &ex, &arg_vals[i], NULL);
                if (inst->destroying || inst->destroy_pending) { inst->tr_args_scratch.len = args_base; return LNV_ERR_NOT_FOUND; }
                if (er == LNV_ERR_OUT_OF_MEMORY) { inst->tr_args_scratch.len = args_base; return er; }
                if (er != LNV_OK) memset(&arg_vals[i], 0, sizeof(arg_vals[i]));
            } else {
                (void)lnv_layout_sema_val_to_ui_(doc->sema, asv, LNV_VALUE_NONE, NULL, inst->ui, ui_node,
                                                 lnv_ui_effective_theme_(inst->ui, ui_node),
                                                 &inst->hooks, env.param_vals, env.param_count,
                                                 inst->stop_scratch, LNVL_SEMA_MAX_GRAD_STOPS,
                                                 inst->track_scratch, LNVL_SEMA_MAX_TRACKS,
                                                 NULL, &arg_vals[i]);
                if (inst->destroying || inst->destroy_pending) { inst->tr_args_scratch.len = args_base; return LNV_ERR_NOT_FOUND; }
            }
        }
        if (arg_vals[i].type == LNV_VALUE_STRING) {
            /* Copy out of vm.out_str / tr_scratch so subsequent args cannot alias or UAF it. */
            str_offs[i] = inst->tr_args_scratch.len;
            if (arg_vals[i].u.str.len > 0u &&
                lnv_strbuf_append(&inst->tr_args_scratch,
                                  lnv_str_make(arg_vals[i].u.str.ptr, arg_vals[i].u.str.len)) != LNV_OK) {
                inst->tr_args_scratch.len = args_base;
                return LNV_ERR_OUT_OF_MEMORY;
            }
            if (lnv_strbuf_append_char(&inst->tr_args_scratch, '\0') != LNV_OK) {
                inst->tr_args_scratch.len = args_base;
                return LNV_ERR_OUT_OF_MEMORY;
            }
            in_arg_scratch[i] = true;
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
        rr = inst->hooks.resolve_tr(inst->hooks.user, key, arg_vals, ac, &inst->tr_scratch);
        inst->tr_args_scratch.len = args_base;
        if (inst->destroying || inst->destroy_pending) return LNV_ERR_NOT_FOUND;
        if (rr == LNV_OK) {
            const char *tr_ptr = lnv_strbuf_cstr(&inst->tr_scratch);
            if (tr_ptr != NULL && memchr(tr_ptr, '\0', inst->tr_scratch.len) != NULL) {
                if (slot != NULL) rt_notify_eval_error_(inst, slot, LNV_ERR_INVALID_DATA,
                                                        "resolve_tr returned string containing embedded NUL");
                return LNV_ERR_NOT_FOUND;
            }
            out_val->type = LNV_VALUE_STRING;
            out_val->u.str.ptr = tr_ptr;
            out_val->u.str.len = inst->tr_scratch.len;
            return LNV_OK;
        }
        if (rr == LNV_ERR_OUT_OF_MEMORY) return rr;
        if (inst->retranslating && rr != LNV_ERR_NOT_FOUND) {
            if (slot != NULL) rt_notify_eval_error_(inst, slot, rr, LNV_LAYOUT_TR_FAILED_MSG_);
            return LNV_ERR_NOT_FOUND;
        }
    }
    inst->tr_args_scratch.len = args_base;
    out_val->type = LNV_VALUE_STRING;
    out_val->u.str.ptr = key;
    out_val->u.str.len = strlen(key);
    return LNV_OK;
}

/* Resolve a static or dynamic LnvlSemaVal (used for fallbacks & param defaults). */
static LnvResult eval_sema_val_in_frame_(ParamEvalCtx_ *ec, const LnvLayoutDoc *doc, uint32_t val_idx,
                                         const LnvLayoutParamFrame_ *pf, LnvValueType target_type,
                                         const LnvPropertyInfo *pinfo, LnvLayoutVmExecState_ *exec,
                                         LnvValue *out_ui, LnvLayoutBVal_ *out_bval)
{
    const LnvlSemaDoc *sd = doc->sema;
    const LnvlSemaVal *sv;
    LnvValue v;
    LnvResult r;
    if (val_idx >= sd->val_count) {
        if (out_bval != NULL) out_bval->kind = LNV_BVAL_NULL_;
        return out_ui != NULL ? LNV_ERR_NOT_FOUND : LNV_OK;
    }
    sv = &sd->vals[val_idx];
    if (sv->kind == LNVL_VALP_PARAM && param_slot_is_dynamic_(pf, sv->u.param_slot)) {
        return eval_param_slot_(ec, pf, sv->u.param_slot, target_type, pinfo, exec, out_ui, out_bval);
    }
    if (sv->kind == LNVL_VALP_TR && tr_val_is_dynamic_(sd, sv, pf)) {
        r = eval_tr_val_ex_(ec->inst, doc, sv, pf, ec->model,
                            frame_repeat_prefix_(pf), frame_repeat_index_(pf),
                            ec->ui_node, ec->prop_id, ec->slot, &v);
        if (r != LNV_OK) return r;
        if (out_ui != NULL) { *out_ui = v; return LNV_OK; }
        return lnv_layout_vm_ui_to_bval_(&ec->inst->vm, &v, out_bval);
    }
    if (out_bval != NULL && sv->kind == LNVL_VALP_ENUM && pinfo == NULL) {
        /* Raw enum name string when evaluated inside an expression. */
        v.type = LNV_VALUE_STRING;
        v.u.str.ptr = sd->strings[sv->u.str_idx];
        v.u.str.len = sd->string_lens[sv->u.str_idx];
        return lnv_layout_vm_ui_to_bval_(&ec->inst->vm, &v, out_bval);
    }
    r = lnv_layout_sema_val_to_ui_ex_(sd, sv, target_type, pinfo, ec->inst->ui, ec->ui_node,
                                      lnv_ui_effective_theme_(ec->inst->ui, ec->ui_node),
                                      &ec->inst->hooks,
                                      pf != NULL ? pf->vals : NULL,
                                      pf != NULL ? pf->raw_doc : NULL,
                                      pf != NULL ? pf->raw_val_idxs : NULL,
                                      pf != NULL ? pf->count : 0u,
                                      ec->inst->stop_scratch, LNVL_SEMA_MAX_GRAD_STOPS,
                                      ec->inst->track_scratch, LNVL_SEMA_MAX_TRACKS,
                                      &ec->inst->tr_scratch, &v);
    if (ec->inst->destroying || ec->inst->destroy_pending) return LNV_ERR_NOT_FOUND;
    if (r == LNV_ERR_OUT_OF_MEMORY) return r;
    if (ec->inst->retranslating && r == LNV_OK && rt_has_nul_(&v)) r = LNV_ERR_INVALID_DATA;
    if (ec->inst->retranslating && r != LNV_OK && r != LNV_ERR_NOT_FOUND) {
        layout_emit_prop_diag_(ec->inst, ec->ui_node, ec->prop_id, r, LNV_LAYOUT_TR_FAILED_MSG_);
    }
    if (r != LNV_OK || v.type == LNV_VALUE_NONE) {
        if (out_bval != NULL) out_bval->kind = LNV_BVAL_NULL_;
        return out_ui != NULL ? LNV_ERR_NOT_FOUND : LNV_OK;
    }
    if (out_ui != NULL) {
        *out_ui = v;
        return LNV_OK;
    }
    return lnv_layout_vm_ui_to_bval_(&ec->inst->vm, &v, out_bval);
}

/* Unified 4-tier component parameter evaluator (RFC-0044 §2.2):
 * 1. bound value (with boundary coercion to declared type, except Enum/Flags)
 * 2. caller binding's fallback
 * 3. component param's default
 * 4. missing (LNV_ERR_NOT_FOUND for UI / NULL for VM). */
static LnvResult eval_param_slot_(ParamEvalCtx_ *ec, const LnvLayoutParamFrame_ *pf, uint16_t slot,
                                  LnvValueType target_type, const LnvPropertyInfo *pinfo,
                                  LnvLayoutVmExecState_ *exec, LnvValue *out_ui, LnvLayoutBVal_ *out_bval)
{
    LnvLayoutInstance *inst = ec->inst;
    LnvValue v;
    LnvResult r;
    const LnvLayoutParamBind_ *pb;

    if (out_ui != NULL) memset(out_ui, 0, sizeof(*out_ui));
    if (out_bval != NULL) memset(out_bval, 0, sizeof(*out_bval));
    if (inst->destroying || inst->destroy_pending) return LNV_ERR_PRECONDITION;
    if (pf == NULL || slot >= pf->count) {
        return out_ui != NULL ? LNV_ERR_NOT_FOUND : LNV_OK;
    }
    if (ec->param_depth >= LNVL_MAX_NESTING_DEPTH) {
        param_report_error_(ec, pf, slot, LNV_ERR_LIMIT_EXCEEDED, "parameter forwarding depth exceeded");
        return LNV_ERR_LIMIT_EXCEEDED;
    }

    /* Constant (or onetime-cached) parameter slot. */
    if (pf->binds == NULL || pf->binds[slot].kind == LNV_PARAM_BIND_CONST_) {
        if (pf->vals[slot].type == LNV_VALUE_NONE && pf->raw_val_idxs != NULL &&
            pf->raw_val_idxs[slot] != UINT32_MAX && pf->raw_doc != NULL) {
            return eval_sema_val_in_frame_(ec, pf->doc, pf->raw_val_idxs[slot], NULL,
                                           target_type, pinfo, exec, out_ui, out_bval);
        }
        if (pf->vals[slot].type == LNV_VALUE_NONE) {
            return out_ui != NULL ? LNV_ERR_NOT_FOUND : LNV_OK;
        }
        if (out_ui != NULL) {
            r = promote_ui_val_(&pf->vals[slot], target_type, pinfo, out_ui);
            return (r == LNV_OK) ? LNV_OK : LNV_ERR_NOT_FOUND;
        }
        return lnv_layout_vm_ui_to_bval_(&inst->vm, &pf->vals[slot], out_bval);
    }

    ec->param_depth++;
    pb = &pf->binds[slot];
    if (pb->kind == LNV_PARAM_BIND_FORWARD_) {
        LnvValueType fwd_t = target_type;
        const LnvPropertyInfo *fwd_pi = pinfo;
        if (fwd_t == LNV_VALUE_NONE && pb->vtype != LNVL_VTYPE_ENUM && pb->vtype != LNVL_VTYPE_FLAGS) {
            fwd_t = (LnvValueType)pb->vtype;
            fwd_pi = NULL;
        }
        r = eval_param_slot_(ec, pf->outer_frame, pb->outer_slot, fwd_t, fwd_pi, exec, out_ui, out_bval);
        ec->param_depth--;
        if (inst->destroying || inst->destroy_pending) return LNV_ERR_PRECONDITION;
        if (r == LNV_ERR_OUT_OF_MEMORY || r == LNV_ERR_LIMIT_EXCEEDED || r == LNV_ERR_PRECONDITION) return r;
        if (out_ui != NULL) {
            if (r == LNV_OK && out_ui->type != LNV_VALUE_NONE) return LNV_OK;
        } else {
            if (r == LNV_OK && out_bval->kind != LNV_BVAL_NULL_) return LNV_OK;
        }
        if (pb->default_val != UINT32_MAX) {
            return eval_sema_val_in_frame_(ec, pf->doc, pb->default_val, NULL,
                                           target_type != LNV_VALUE_NONE ? target_type : (LnvValueType)pb->vtype,
                                           pinfo, exec, out_ui, out_bval);
        }
        return out_ui != NULL ? LNV_ERR_NOT_FOUND : LNV_OK;
    }

    if (pb->kind == LNV_PARAM_BIND_TR_) {
        const LnvlSemaVal *sv = &pf->doc->sema->vals[pb->bcod_or_val];
        r = eval_tr_val_ex_(inst, pf->doc, sv, pf->outer_frame, ec->model,
                            frame_repeat_prefix_(pf), frame_repeat_index_(pf),
                            ec->ui_node, ec->prop_id, ec->slot, &v);
        ec->param_depth--;
        if (inst->destroying || inst->destroy_pending) return LNV_ERR_PRECONDITION;
        if (r == LNV_ERR_OUT_OF_MEMORY || r == LNV_ERR_PRECONDITION) return r;
        if (r == LNV_OK) {
            if (out_ui != NULL) { *out_ui = v; return LNV_OK; }
            return lnv_layout_vm_ui_to_bval_(&inst->vm, &v, out_bval);
        }
        if (pb->default_val != UINT32_MAX) {
            return eval_sema_val_in_frame_(ec, pf->doc, pb->default_val, NULL,
                                           target_type != LNV_VALUE_NONE ? target_type : (LnvValueType)pb->vtype,
                                           pinfo, exec, out_ui, out_bval);
        }
        return out_ui != NULL ? LNV_ERR_NOT_FOUND : LNV_OK;
    }

    /* pb->kind == LNV_PARAM_BIND_BCOD_ */
    {
        const LnvlSemaDoc *sd = pf->doc->sema;
        const LnvlSemaBcod *bc = &sd->bcods[pb->bcod_or_val];
        LnvLayoutVmEvalEnv_ cenv;
        const LnvLayoutParamFrame_ *saved_cur = ec->cur_pf;
        LnvValueType boundary_t = (LnvValueType)pb->vtype;
        LnvValueType eff_t = (target_type != LNV_VALUE_NONE) ? target_type : boundary_t;
        LnvLayoutBVal_ bv;

        init_vm_env_(&cenv, ec, sd, frame_repeat_prefix_(pf), frame_repeat_index_(pf),
                     pf->outer_frame, pf->outer_vals, pf->outer_count);

        /* Direct pure-path fast path: preserves non-VM LnvValue types (Thickness, Image, Brush, etc.) intact. */
        if (out_ui != NULL && bc->is_pure_path && bc->dep_count > 0u &&
            cenv.model != NULL && cenv.model->vtbl != NULL && cenv.model->vtbl->get != NULL) {
            char rpath[LNVL_BIND_MAX_PATH_BYTES + 16u];
            const char *raw = rt_doc_str_(pf->doc, sd->u32_pool[bc->dep_start]);
            LnvValue mv;
            r = rt_resolve_dep_path_buf_(raw, cenv.repeat_prefix, rpath, sizeof(rpath), NULL);
            if (r == LNV_OK) {
                memset(&mv, 0, sizeof(mv));
                r = cenv.model->vtbl->get(cenv.model, rpath, &mv);
                if (inst->destroying || inst->destroy_pending) {
                    ec->cur_pf = saved_cur;
                    ec->param_depth--;
                    return LNV_ERR_PRECONDITION;
                }
                if (r == LNV_ERR_OUT_OF_MEMORY) {
                    ec->cur_pf = saved_cur;
                    ec->param_depth--;
                    return r;
                }
                if (r == LNV_OK && mv.type != LNV_VALUE_NONE &&
                    (mv.type == eff_t || (mv.type == LNV_VALUE_COLOR && eff_t == LNV_VALUE_BRUSH))) {
                    ec->cur_pf = saved_cur;
                    ec->param_depth--;
                    if (mv.type == LNV_VALUE_COLOR && eff_t == LNV_VALUE_BRUSH) {
                        out_ui->type = LNV_VALUE_BRUSH;
                        out_ui->u.brush = lnv_paint_solid(mv.u.color);
                    } else {
                        *out_ui = mv;
                    }
                    return LNV_OK;
                }
            }
        }

        r = lnv_layout_vm_eval_ex_(&inst->vm, &cenv, bc, exec, &bv);
        ec->cur_pf = saved_cur;
        ec->param_depth--;
        if (inst->destroying || inst->destroy_pending) return LNV_ERR_PRECONDITION;
        if (r == LNV_ERR_OUT_OF_MEMORY || r == LNV_ERR_PRECONDITION) return r;
        if (r == LNV_ERR_LIMIT_EXCEEDED) {
            param_report_error_(ec, pf, slot, r, inst->vm.err_msg);
            return (inst->destroying || inst->destroy_pending) ? LNV_ERR_PRECONDITION : r;
        }
        if (r == LNV_OK && bv.kind != LNV_BVAL_NULL_) {
            bool is_enum_or_flags = (boundary_t == LNV_VALUE_ENUM || boundary_t == LNV_VALUE_FLAGS);
            if (!is_enum_or_flags && boundary_t != LNV_VALUE_NONE) {
                /* Boundary type coercion (RFC-0044 §2.2). */
                r = lnv_layout_bval_to_ui_(&inst->vm, &bv, boundary_t, NULL, &v);
                if (r == LNV_ERR_OUT_OF_MEMORY) return r;
                if (r == LNV_OK) {
                    if (out_ui != NULL) {
                        r = promote_ui_val_(&v, target_type, pinfo, out_ui);
                        if (r == LNV_OK) return LNV_OK;
                    } else {
                        if (v.type == LNV_VALUE_STRING && bv.kind == LNV_BVAL_STRING_) {
                            *out_bval = bv;
                            return LNV_OK;
                        }
                        return lnv_layout_vm_ui_to_bval_(&inst->vm, &v, out_bval);
                    }
                }
            } else if (out_ui != NULL) {
                if (target_type != LNV_VALUE_NONE) {
                    r = lnv_layout_bval_to_ui_(&inst->vm, &bv, target_type, pinfo, out_ui);
                    if (r == LNV_ERR_OUT_OF_MEMORY) return r;
                    if (r == LNV_OK) return LNV_OK;
                } else {
                    if (bv.kind == LNV_BVAL_INT64_) {
                        if (bv.u.i64 >= INT32_MIN && bv.u.i64 <= INT32_MAX) {
                            out_ui->type = LNV_VALUE_INT32;
                            out_ui->u.i = (int32_t)bv.u.i64;
                            return LNV_OK;
                        }
                        r = LNV_ERR_OVERFLOW;
                    } else if (bv.kind == LNV_BVAL_DOUBLE_) {
                        out_ui->type = LNV_VALUE_FLOAT;
                        out_ui->u.f = (float)bv.u.f64;
                        return LNV_OK;
                    } else if (bv.kind == LNV_BVAL_BOOL_) {
                        out_ui->type = LNV_VALUE_BOOL;
                        out_ui->u.b = bv.u.b;
                        return LNV_OK;
                    } else {
                        r = lnv_layout_bval_to_ui_(&inst->vm, &bv, LNV_VALUE_STRING, NULL, out_ui);
                        if (r == LNV_OK || r == LNV_ERR_OUT_OF_MEMORY) return r;
                    }
                }
            } else {
                /* Enum/Flags/Untyped inside expression: pass through without enum validation. */
                *out_bval = bv;
                return LNV_OK;
            }
            /* Conversion/type error at boundary or target. */
            param_report_error_(ec, pf, slot, r != LNV_OK ? r : LNV_ERR_INVALID_ARGUMENT,
                                "type conversion failed");
            if (inst->destroying || inst->destroy_pending) return LNV_ERR_PRECONDITION;
        } else if (r != LNV_OK && r != LNV_ERR_NOT_FOUND) {
            param_report_error_(ec, pf, slot, r, inst->vm.err_msg);
            if (inst->destroying || inst->destroy_pending) return LNV_ERR_PRECONDITION;
        }

        /* Tier 2: caller binding's fallback (evaluated in caller's scope). */
        if (bc->has_fallback && bc->fallback_val_idx < sd->val_count) {
            r = eval_sema_val_in_frame_(ec, pf->doc, bc->fallback_val_idx, pf->outer_frame,
                                        eff_t, pinfo, exec, out_ui, out_bval);
            if (inst->destroying || inst->destroy_pending) return LNV_ERR_PRECONDITION;
            if (r == LNV_ERR_OUT_OF_MEMORY || r == LNV_ERR_LIMIT_EXCEEDED || r == LNV_ERR_PRECONDITION) return r;
            if (out_ui != NULL && r == LNV_OK && out_ui->type != LNV_VALUE_NONE) return LNV_OK;
            if (out_bval != NULL && r == LNV_OK && out_bval->kind != LNV_BVAL_NULL_) return LNV_OK;
        }

        /* Tier 3: component parameter's default value. */
        if (pb->default_val != UINT32_MAX) {
            r = eval_sema_val_in_frame_(ec, pf->doc, pb->default_val, NULL,
                                        eff_t, pinfo, exec, out_ui, out_bval);
            if (inst->destroying || inst->destroy_pending) return LNV_ERR_PRECONDITION;
            if (r == LNV_ERR_OUT_OF_MEMORY || r == LNV_ERR_LIMIT_EXCEEDED || r == LNV_ERR_PRECONDITION) return r;
            if (out_ui != NULL && r == LNV_OK && out_ui->type != LNV_VALUE_NONE) return LNV_OK;
            if (out_bval != NULL && r == LNV_OK && out_bval->kind != LNV_BVAL_NULL_) return LNV_OK;
        }

        /* Tier 4: missing. */
        return out_ui != NULL ? LNV_ERR_NOT_FOUND : LNV_OK;
    }
}

/* ==== Unified Deduplicating Dependency Collector (256-path cap, RFC-0044 §3) ================= */

typedef struct DepVisit_ {
    const LnvLayoutParamFrame_ *pf;
    uint16_t                    slot;
} DepVisit_;

typedef struct LnvLayoutDepCollector_ {
    char       *paths[LNV_LAYOUT_MAX_SLOT_DEPS];
    uint32_t    count;
    DepVisit_   visited[LNV_LAYOUT_MAX_SLOT_DEPS];
    uint32_t    visited_count;
    const char *comp_name;
} LnvLayoutDepCollector_;

static void dep_col_free_(const LnvAllocator *alloc, LnvLayoutDepCollector_ *col)
{
    uint32_t i;
    for (i = 0u; i < col->count; ++i) rt_strfree_(alloc, col->paths[i]);
    col->count = 0u;
}

static LnvResult dep_col_add_path_(LnvLayoutInstance *inst, LnvLayoutDepCollector_ *col,
                                   const char *raw, const char *repeat_prefix)
{
    char resolved[LNVL_BIND_MAX_PATH_BYTES + 32u];
    size_t len = 0u;
    uint32_t i;
    LnvResult r = rt_resolve_dep_path_buf_(raw, repeat_prefix, resolved, sizeof(resolved), &len);
    if (r != LNV_OK) return r;
    for (i = 0u; i < col->count; ++i) {
        if (strcmp(col->paths[i], resolved) == 0) return LNV_OK;
    }
    if (col->count >= LNV_LAYOUT_MAX_SLOT_DEPS) {
        return lnv_context_fail(inst->ctx, LNV_ERR_LIMIT_EXCEEDED,
                                "component '%s': binding depends on more than %u unique model paths",
                                col->comp_name != NULL ? col->comp_name : "<layout>",
                                (unsigned)LNV_LAYOUT_MAX_SLOT_DEPS);
    }
    col->paths[col->count] = rt_strdup_(inst->alloc, resolved, len);
    if (col->paths[col->count] == NULL) return LNV_ERR_OUT_OF_MEMORY;
    col->count++;
    return LNV_OK;
}

static LnvResult dep_col_bcod_(LnvLayoutInstance *inst, LnvLayoutDepCollector_ *col,
                               const LnvLayoutDoc *doc, const LnvlSemaBcod *bc,
                               const char *repeat_prefix, const LnvLayoutParamFrame_ *pf);
static LnvResult dep_col_sema_val_(LnvLayoutInstance *inst, LnvLayoutDepCollector_ *col,
                                   const LnvLayoutDoc *doc, uint32_t val_idx,
                                   const char *repeat_prefix, const LnvLayoutParamFrame_ *pf);

static LnvResult dep_col_param_(LnvLayoutInstance *inst, LnvLayoutDepCollector_ *col,
                                const LnvLayoutParamFrame_ *pf, uint16_t slot)
{
    const LnvLayoutParamBind_ *pb;
    uint32_t i;
    if (!param_slot_is_dynamic_(pf, slot)) return LNV_OK;
    for (i = 0u; i < col->visited_count; ++i) {
        if (col->visited[i].pf == pf && col->visited[i].slot == slot) return LNV_OK;
    }
    if (col->visited_count >= LNV_LAYOUT_MAX_SLOT_DEPS) {
        return lnv_context_fail(inst->ctx, LNV_ERR_LIMIT_EXCEEDED,
                                "component '%s': parameter dependency chain exceeds %u hops",
                                col->comp_name != NULL ? col->comp_name : "<layout>",
                                (unsigned)LNV_LAYOUT_MAX_SLOT_DEPS);
    }
    col->visited[col->visited_count].pf = pf;
    col->visited[col->visited_count].slot = slot;
    col->visited_count++;
    if (col->comp_name == NULL && pf->doc != NULL && pf->comp_node < pf->doc->sema->node_count) {
        uint32_t cidx = pf->doc->sema->nodes[pf->comp_node].sym_widget;
        if (cidx < pf->doc->sema->comp_count) {
            col->comp_name = rt_doc_str_(pf->doc, pf->doc->sema->comps[cidx].name_str);
        }
    }
    pb = &pf->binds[slot];
    if (pb->kind == LNV_PARAM_BIND_FORWARD_) {
        return dep_col_param_(inst, col, pf->outer_frame, pb->outer_slot);
    }
    if (pb->kind == LNV_PARAM_BIND_BCOD_) {
        return dep_col_bcod_(inst, col, pf->doc, &pf->doc->sema->bcods[pb->bcod_or_val],
                             frame_repeat_prefix_(pf), pf->outer_frame);
    }
    if (pb->kind == LNV_PARAM_BIND_TR_) {
        return dep_col_sema_val_(inst, col, pf->doc, pb->bcod_or_val,
                                 frame_repeat_prefix_(pf), pf->outer_frame);
    }
    return LNV_OK;
}

static LnvResult dep_col_sema_val_(LnvLayoutInstance *inst, LnvLayoutDepCollector_ *col,
                                   const LnvLayoutDoc *doc, uint32_t val_idx,
                                   const char *repeat_prefix, const LnvLayoutParamFrame_ *pf)
{
    const LnvlSemaVal *sv;
    uint32_t i;
    if (val_idx >= doc->sema->val_count) return LNV_OK;
    sv = &doc->sema->vals[val_idx];
    if (sv->kind == LNVL_VALP_PARAM) {
        return dep_col_param_(inst, col, pf, sv->u.param_slot);
    }
    if (sv->kind == LNVL_VALP_TR) {
        for (i = 0u; i < sv->u.tr.arg_count; ++i) {
            const LnvlSemaTrArg *ta = &doc->sema->tr_args[sv->u.tr.arg_start + i];
            LnvResult r;
            if (ta->is_bind && ta->index < doc->sema->bcod_count) {
                r = dep_col_bcod_(inst, col, doc, &doc->sema->bcods[ta->index], repeat_prefix, pf);
            } else {
                r = dep_col_sema_val_(inst, col, doc, ta->index, repeat_prefix, pf);
            }
            if (r != LNV_OK) return r;
        }
    }
    return LNV_OK;
}

static LnvResult dep_col_bcod_(LnvLayoutInstance *inst, LnvLayoutDepCollector_ *col,
                               const LnvLayoutDoc *doc, const LnvlSemaBcod *bc,
                               const char *repeat_prefix, const LnvLayoutParamFrame_ *pf)
{
    uint32_t i;
    uint64_t mask;
    LnvResult r;
    for (i = 0u; i < bc->dep_count; ++i) {
        const char *raw = rt_doc_str_(doc, doc->sema->u32_pool[bc->dep_start + i]);
        r = dep_col_add_path_(inst, col, raw, repeat_prefix);
        if (r != LNV_OK) return r;
    }
    mask = bc->param_mask;
    if (pf != NULL && pf->binds != NULL && mask != 0u) {
        for (i = 0u; i < pf->count && i < 64u; ++i) {
            if (((mask >> i) & 1u) != 0u) {
                r = dep_col_param_(inst, col, pf, (uint16_t)i);
                if (r != LNV_OK) return r;
            }
        }
    }
    if (bc->has_fallback) {
        r = dep_col_sema_val_(inst, col, doc, bc->fallback_val_idx, repeat_prefix, pf);
        if (r != LNV_OK) return r;
    }
    return LNV_OK;
}

static LnvResult dep_col_style_block_(LnvLayoutInstance *inst, LnvLayoutDepCollector_ *col,
                                      const LnvLayoutDoc *doc, const LnvlSemaStyleBlock *blk,
                                      const LnvLayoutParamFrame_ *pf)
{
    uint32_t i, j;
    for (i = 0u; i < blk->rule_count; ++i) {
        const LnvlSemaStyleRule *sr = &doc->sema->style_rules[blk->rule_start + i];
        for (j = 0u; j < sr->setter_count; ++j) {
            LnvResult r = dep_col_sema_val_(inst, col, doc,
                                            doc->sema->style_setters[sr->setter_start + j].val_idx,
                                            NULL, pf);
            if (r != LNV_OK) return r;
        }
    }
    return LNV_OK;
}

static LnvResult dep_col_commit_to_slot_(LnvLayoutInstance *inst, LnvLayoutDepCollector_ *col,
                                         LnvLayoutBindSlot_ *s)
{
    uint32_t n = col->count;
    if (n == 0u) return LNV_OK;
    s->dep_paths = (char **)lnv_alloc_array(inst->alloc, n, sizeof(char *), LNV_ALIGNOF(char *));
    s->dep_tokens = (uint64_t *)lnv_alloc_array(inst->alloc, n, sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    if (s->dep_paths == NULL || s->dep_tokens == NULL) {
        if (s->dep_paths != NULL) lnv_free(inst->alloc, s->dep_paths, (size_t)n * sizeof(char *), LNV_ALIGNOF(char *));
        if (s->dep_tokens != NULL) lnv_free(inst->alloc, s->dep_tokens, (size_t)n * sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
        s->dep_paths = NULL;
        s->dep_tokens = NULL;
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memcpy(s->dep_paths, col->paths, (size_t)n * sizeof(char *));
    memset(s->dep_tokens, 0, (size_t)n * sizeof(uint64_t));
    s->dep_count = n;
    col->count = 0u; /* ownership transferred */
    return LNV_OK;
}

/* LNV_OK, or LNV_ERR_NOT_FOUND, which keeps the value that the property has, after on_eval_error. */
static LnvResult slot_accept_value_(LnvLayoutInstance *inst, LnvLayoutBindSlot_ *slot,
                                    const LnvValue *val, bool clear_err)
{
    if (rt_bound_value_ok_(inst->ui, slot->ui_node, slot->prop_id, val)) {
        if (clear_err) slot->last_eval_err = LNV_OK;
        return LNV_OK;
    }
    rt_notify_eval_error_(inst, slot, LNV_ERR_INVALID_ARGUMENT, rt_bad_text_msg_(slot->prop_id));
    return LNV_ERR_NOT_FOUND;
}

static LnvResult eval_slot_prop_or_tr_(LnvLayoutInstance *inst, LnvLayoutBindSlot_ *slot, LnvValue *out_val)
{
    const LnvLayoutParamFrame_ *pf = inst_find_param_frame_(slot->owner);
    LnvModel *model = (slot->bound_model_gen == inst->model_gen) ? inst->model : NULL;
    const char *rpref = (slot->owner != NULL) ? slot->owner->repeat_prefix : NULL;
    int32_t ridx = (slot->owner != NULL) ? slot->owner->repeat_index : -1;

    if (slot->kind == LNV_LAYOUT_BIND_KIND_TR) {
        const LnvlSemaVal *sv = &slot->doc->sema->vals[slot->bcod_or_val_idx];
        LnvResult tr = eval_tr_val_ex_(inst, slot->doc, sv, pf, model, rpref, ridx,
                                       slot->ui_node, slot->prop_id, slot, out_val);
        if (tr != LNV_OK) return tr;
        return slot_accept_value_(inst, slot, out_val, true);
    }

    if (slot->is_param_direct) {
        ParamEvalCtx_ ec;
        LnvLayoutVmExecState_ exec = { 0u, 0u };
        LnvResult er;
        memset(&ec, 0, sizeof(ec));
        ec.inst = inst;
        ec.model = model;
        ec.ui_node = slot->ui_node;
        ec.prop_id = slot->prop_id;
        ec.slot = slot;
        er = eval_param_slot_(&ec, pf, slot->param_slot, slot->prop_info.type, &slot->prop_info,
                              &exec, out_val, NULL);
        if (inst->destroying || inst->destroy_pending) return LNV_ERR_NOT_FOUND;
        if (er == LNV_ERR_OUT_OF_MEMORY) return er;
        if (er == LNV_OK) {
            return slot_accept_value_(inst, slot, out_val, !ec.had_eval_err);
        }
        return LNV_ERR_NOT_FOUND;
    }

    {
        const LnvlSemaBcod *bc = &slot->doc->sema->bcods[slot->bcod_or_val_idx];
        const LnvValue *pvals = NULL;
        const LnvlSemaDoc *param_raw_doc = NULL;
        const uint32_t *param_raw_val_idxs = NULL;
        uint32_t pcnt = 0u;
        ParamEvalCtx_ ec;
        LnvLayoutVmEvalEnv_ env;
        LnvLayoutVmExecState_ exec = { 0u, 0u };
        LnvLayoutBVal_ bv;
        LnvResult er;

        inst_find_params_ex_(slot->owner, &pvals, &param_raw_doc, &param_raw_val_idxs, &pcnt);
        memset(&ec, 0, sizeof(ec));
        ec.inst = inst;
        ec.model = model;
        ec.ui_node = slot->ui_node;
        ec.prop_id = slot->prop_id;
        ec.slot = slot;
        init_vm_env_(&env, &ec, slot->doc->sema, rpref, ridx, pf, pvals, pcnt);

        er = lnv_layout_vm_eval_ex_(&inst->vm, &env, bc, &exec, &bv);
        if (inst->destroying || inst->destroy_pending) return LNV_ERR_NOT_FOUND;
        if (er == LNV_OK) {
            er = lnv_layout_bval_to_ui_(&inst->vm, &bv, slot->prop_info.type, &slot->prop_info, out_val);
            if (er == LNV_OK) {
                er = slot_accept_value_(inst, slot, out_val, !ec.had_eval_err);
                if (er == LNV_OK) return LNV_OK;
                if (inst->destroying || inst->destroy_pending) return LNV_ERR_NOT_FOUND;
            }
        }
        if (er == LNV_ERR_OUT_OF_MEMORY) return er; /* that says nothing about the value, so no fallback */
        if (er != LNV_ERR_NOT_FOUND && !ec.had_eval_err) {
            rt_notify_eval_error_(inst, slot, er, inst->vm.err_msg);
            if (inst->destroying || inst->destroy_pending) return LNV_ERR_NOT_FOUND;
        }
        if (bc->has_fallback && bc->fallback_val_idx < slot->doc->sema->val_count) {
            const LnvlSemaVal *fsv = &slot->doc->sema->vals[bc->fallback_val_idx];
            LnvResult fr;
            if (fsv->kind == LNVL_VALP_PARAM && param_slot_is_dynamic_(pf, fsv->u.param_slot)) {
                LnvLayoutVmExecState_ fex = { 0u, 0u };
                fr = eval_param_slot_(&ec, pf, fsv->u.param_slot, slot->prop_info.type, &slot->prop_info,
                                      &fex, out_val, NULL);
            } else {
                fr = lnv_layout_sema_val_to_ui_ex_(slot->doc->sema, fsv,
                                                   slot->prop_info.type, &slot->prop_info,
                                                   inst->ui, slot->ui_node,
                                                   lnv_ui_effective_theme_(inst->ui, slot->ui_node),
                                                   &inst->hooks, pvals, param_raw_doc,
                                                   param_raw_val_idxs, pcnt,
                                                   inst->stop_scratch, LNVL_SEMA_MAX_GRAD_STOPS,
                                                   inst->track_scratch, LNVL_SEMA_MAX_TRACKS,
                                                   &inst->tr_scratch, out_val);
            }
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
                memcpy(inst->proxy_ret_stops, out_value->u.brush.stops, (size_t)sc * sizeof(LnvGradientStop));
                out_value->u.brush.stops = inst->proxy_ret_stops;
                out_value->u.brush.stop_count = sc;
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

static LnvResult proxy_model_set_(LnvModel *model, const char *path, const LnvValue *value)
{
    LnvLayoutInstance *inst = (LnvLayoutInstance *)((char *)model - offsetof(LnvLayoutInstance, proxy_model));
    uint32_t sid = parse_proxy_slot_id_(path);
    LnvLayoutBindSlot_ *slot;
    LnvResult r;
    if (inst->destroying || inst->destroy_pending) return LNV_ERR_PRECONDITION;
    if (sid >= inst->bind_slot_count) return LNV_ERR_NOT_FOUND;
    slot = inst->bind_slots[sid];
    if (slot == NULL || !slot->alive || slot->kind != LNV_LAYOUT_BIND_KIND_TWOWAY ||
        !slot->is_param_direct || slot->twoway_path == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (inst->model == NULL) return LNV_OK;
    if (inst->model->vtbl == NULL || inst->model->vtbl->set == NULL) return LNV_ERR_INVALID_ARGUMENT;
    inst->busy_depth++;
    r = inst->model->vtbl->set(inst->model, slot->twoway_path, value);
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
                node->sync_told = sr == LNV_ERR_OUT_OF_MEMORY;
                if (node->sync_told) { /* what is there stays until there is memory */
                    sync_queue_remove_(inst, node); /* it has changed again meanwhile */
                    sync_wait_push_(inst, node);
                }
                if (sr != LNV_OK && !(told && node->sync_told)) {
                    lnv_log_write(lnv_context_log_sink(inst->ctx), LNV_LOG_WARN, "layout", NULL, 0,
                                  "deferred structural sync failed (%d)", (int)sr);
                    if (inst->on_eval_error != NULL) {
                        LnvNode en = (node->kind == LNV_LAYOUT_INST_KIND_WIDGET && node->ui_node.id != 0u)
                                         ? node->ui_node
                                         : inst_enclosing_ui_parent_(inst, node);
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
        uint32_t known = 0u;
        if (inst->struct_sync_active) return; /* whoever is at it goes on with the queue */
        while (inst->wait_head != NULL && !inst->destroying) sync_queue_push_(inst, inst->wait_head);
        for (node = inst->sync_head; node != NULL; node = node->sync_next) known++;
        inst->struct_sync_active = true;
        inst->busy_depth++;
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
        (slot->kind == LNV_LAYOUT_BIND_KIND_TWOWAY && slot->is_param_direct)) {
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
    if (slot->kind == LNV_LAYOUT_BIND_KIND_STYLE && slot->owner != NULL) {
        /* Queue inline style rebuild for next update; coalesces multiple param changes into one rebuild. */
        sync_queue_push_(inst, slot->owner);
        lnv_ui_late_(inst->ui, &inst->late);
        return;
    }
    if ((slot->kind == LNV_LAYOUT_BIND_KIND_WHEN || slot->kind == LNV_LAYOUT_BIND_KIND_REPEAT) &&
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
        ar = slot_accept_value_(inst, slot, in, true);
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

static LnvResult bind_slot_sub_model_(LnvLayoutInstance *inst, LnvLayoutBindSlot_ *s)
{
    uint32_t i;
    if (inst->model == NULL || inst->model->vtbl == NULL || inst->model->vtbl->subscribe == NULL) {
        s->bound_model_gen = inst->model_gen;
        return LNV_OK;
    }
    for (i = 0u; i < s->dep_count; ++i) {
        uint64_t tok = 0u;
        LnvResult r = inst->model->vtbl->subscribe(inst->model, s->dep_paths[i], dep_model_changed_cb_, s, &tok);
        if (r != LNV_OK) {
            bind_slot_unsub_model_(inst, s);
            return r;
        }
        s->dep_tokens[i] = tok;
    }
    s->bound_model_gen = inst->model_gen;
    return LNV_OK;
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
    uint32_t i;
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
    if (s->dep_paths != NULL) {
        for (i = 0u; i < s->dep_count; ++i) rt_strfree_(inst->alloc, s->dep_paths[i]);
        lnv_free(inst->alloc, s->dep_paths, (size_t)s->dep_count * sizeof(char *), LNV_ALIGNOF(char *));
    }
    if (s->dep_tokens != NULL) {
        lnv_free(inst->alloc, s->dep_tokens, (size_t)s->dep_count * sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    }
    rt_strfree_(inst->alloc, s->twoway_path);
    if (sid < inst->bind_slot_count && inst->bind_slots[sid] == s) {
        inst->bind_slots[sid] = NULL;
        bind_slot_recycle_id_(inst, sid);
    }
    lnv_free(inst->alloc, s, sizeof(*s), LNV_ALIGNOF(LnvLayoutBindSlot_));
}

static void inst_node_clear_bindings_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *in)
{
    LnvLayoutBindSlot_ *cur = in->first_bind;
    in->first_bind = NULL;
    while (cur != NULL) {
        LnvLayoutBindSlot_ *nxt = cur->next_owner;
        bind_slot_destroy_(inst, cur);
        cur = nxt;
    }
}

static LnvResult bind_slot_populate_deps_(LnvLayoutInstance *inst, LnvLayoutBindSlot_ *s,
                                        const LnvLayoutDoc *doc, const LnvlSemaBcod *bc,
                                        const char *repeat_prefix, const LnvLayoutParamFrame_ *pf)
{
    LnvLayoutDepCollector_ col;
    LnvResult r;
    memset(&col, 0, sizeof(col));
    r = dep_col_bcod_(inst, &col, doc, bc, repeat_prefix, pf);
    if (r == LNV_OK) r = dep_col_commit_to_slot_(inst, &col, s);
    dep_col_free_(inst->alloc, &col);
    return r;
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
    uint32_t            stops_owned_count;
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
    ParamEvalCtx_ ec;
    LnvLayoutVmEvalEnv_ env;
    LnvLayoutVmExecState_ exec = { 0u, 0u };
    LnvLayoutBVal_ bv;
    LnvValue val;
    const char *err_msg = inst->vm.err_msg;
    LnvResult r;
    memset(&ec, 0, sizeof(ec));
    ec.inst = inst;
    ec.model = inst->model;
    ec.ui_node = in->ui_node;
    ec.prop_id = prop_id;
    init_vm_env_(&env, &ec, doc->sema, scope->repeat_prefix, scope->repeat_index,
                 scope->param_frame, scope->param_vals, scope->param_count);
    r = lnv_layout_vm_eval_ex_(&inst->vm, &env, bc, &exec, &bv);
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
    if (r != LNV_ERR_NOT_FOUND && !ec.had_eval_err && inst->on_eval_error != NULL) {
        inst->on_eval_error(inst->eval_error_user, in->ui_node, prop_id, r, err_msg);
    }
    out_applied->onetime = LNV_LAYOUT_ONETIME_FALLBACK_;
    if (bc->has_fallback && bc->fallback_val_idx < doc->sema->val_count) {
        const LnvlSemaVal *fsv = &doc->sema->vals[bc->fallback_val_idx];
        if (fsv->kind == LNVL_VALP_PARAM && param_slot_is_dynamic_(scope->param_frame, fsv->u.param_slot)) {
            LnvLayoutVmExecState_ fex = { 0u, 0u };
            r = eval_param_slot_(&ec, scope->param_frame, fsv->u.param_slot, pinfo->type, pinfo, &fex, &val, NULL);
        } else {
            r = lnv_layout_sema_val_to_ui_ex_(doc->sema, fsv, pinfo->type, pinfo,
                                              inst->ui, in->ui_node, lnv_ui_effective_theme_(inst->ui, in->ui_node),
                                              &inst->hooks, scope->param_vals, scope->param_raw_doc,
                                              scope->param_raw_val_idxs, scope->param_count,
                                              inst->stop_scratch, LNVL_SEMA_MAX_GRAD_STOPS,
                                              inst->track_scratch, LNVL_SEMA_MAX_TRACKS,
                                              &inst->tr_scratch, &val);
        }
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

static LnvResult prepare_tr_slot_(LnvLayoutInstance *inst, const LnvLayoutDoc *doc,
                                  LnvNode ui_node, LnvPropId prop_id,
                                  const LnvPropertyInfo *pinfo, uint32_t val_idx,
                                  const InstScope_ *scope, LnvLayoutBindSlot_ **out_slot)
{
    LnvLayoutBindSlot_ *slot = NULL;
    LnvLayoutDepCollector_ col;
    LnvResult r;

    r = bind_slot_prepare_raw_(inst, &slot);
    if (r != LNV_OK) return r;
    slot->kind = LNV_LAYOUT_BIND_KIND_TR;
    slot->ui_node = ui_node;
    slot->prop_id = prop_id;
    slot->prop_info = *pinfo;
    slot->doc = doc;
    slot->bcod_or_val_idx = val_idx;

    memset(&col, 0, sizeof(col));
    r = dep_col_sema_val_(inst, &col, doc, val_idx, scope->repeat_prefix, scope->param_frame);
    if (r == LNV_OK) r = dep_col_commit_to_slot_(inst, &col, slot);
    dep_col_free_(inst->alloc, &col);
    if (r != LNV_OK) {
        bind_slot_destroy_(inst, slot);
        return r;
    }
    *out_slot = slot;
    return LNV_OK;
}

static LnvResult prepare_prop_slot_(LnvLayoutInstance *inst, const LnvLayoutDoc *doc,
                                    LnvNode ui_node, LnvPropId prop_id,
                                    const LnvPropertyInfo *pinfo, uint32_t bcod_idx,
                                    const InstScope_ *scope, LnvLayoutBindSlot_ **out_slot)
{
    const LnvlSemaBcod *bc = &doc->sema->bcods[bcod_idx];
    LnvLayoutBindSlot_ *slot = NULL;
    LnvResult r;

    r = bind_slot_prepare_raw_(inst, &slot);
    if (r != LNV_OK) return r;
    slot->ui_node = ui_node;
    slot->prop_id = prop_id;
    slot->prop_info = *pinfo;
    slot->doc = doc;
    slot->bcod_or_val_idx = bcod_idx;

    if (bc->mode == LNVL_BIND_MODE_TWOWAY) {
        const char *raw_path;
        slot->kind = LNV_LAYOUT_BIND_KIND_TWOWAY;
        if (bc->dep_count == 0u) {
            bind_slot_destroy_(inst, slot);
            return LNV_ERR_INVALID_DATA;
        }
        raw_path = rt_doc_str_(doc, doc->sema->u32_pool[bc->dep_start]);
        r = rt_resolve_dep_path_(inst->alloc, raw_path, scope->repeat_prefix, &slot->twoway_path);
        if (r != LNV_OK) {
            bind_slot_destroy_(inst, slot);
            return r;
        }
    } else {
        slot->kind = LNV_LAYOUT_BIND_KIND_PROP;
        r = bind_slot_populate_deps_(inst, slot, doc, bc, scope->repeat_prefix, scope->param_frame);
        if (r != LNV_OK) {
            bind_slot_destroy_(inst, slot);
            return r;
        }
    }
    *out_slot = slot;
    return LNV_OK;
}

static LnvResult prepare_param_slot_(LnvLayoutInstance *inst, const LnvLayoutDoc *doc,
                                     LnvNode ui_node, LnvPropId prop_id,
                                     const LnvPropertyInfo *pinfo, uint16_t param_slot,
                                     const InstScope_ *scope, LnvLayoutBindSlot_ **out_slot)
{
    LnvLayoutBindSlot_ *slot = NULL;
    const LnvLayoutParamFrame_ *tw_pf = NULL;
    uint16_t tw_slot = 0u;
    LnvLayoutDepCollector_ col;
    LnvResult r;

    r = bind_slot_prepare_raw_(inst, &slot);
    if (r != LNV_OK) return r;
    slot->ui_node = ui_node;
    slot->prop_id = prop_id;
    slot->prop_info = *pinfo;
    slot->doc = doc;
    slot->is_param_direct = 1u;
    slot->param_slot = param_slot;

    if ((pinfo->flags & LNV_PROP_BINDABLE) != 0u &&
        pinfo->type != LNV_VALUE_NODE && pinfo->type != LNV_VALUE_SHADOWS &&
        pinfo->type != LNV_VALUE_FILTERS &&
        param_resolve_twoway_(scope->param_frame, param_slot, &tw_pf, &tw_slot)) {
        const LnvlSemaDoc *tsd = tw_pf->doc->sema;
        const LnvlSemaBcod *tbc = &tsd->bcods[tw_pf->binds[tw_slot].bcod_or_val];
        const char *raw_path = rt_doc_str_(tw_pf->doc, tsd->u32_pool[tbc->dep_start]);
        slot->kind = LNV_LAYOUT_BIND_KIND_TWOWAY;
        slot->twoway_pf = tw_pf;
        slot->twoway_slot = tw_slot;
        r = rt_resolve_dep_path_(inst->alloc, raw_path, frame_repeat_prefix_(tw_pf), &slot->twoway_path);
        if (r != LNV_OK) {
            bind_slot_destroy_(inst, slot);
            return r;
        }
    } else {
        slot->kind = LNV_LAYOUT_BIND_KIND_PROP;
    }

    memset(&col, 0, sizeof(col));
    r = dep_col_param_(inst, &col, scope->param_frame, param_slot);
    if (r == LNV_OK) r = dep_col_commit_to_slot_(inst, &col, slot);
    dep_col_free_(inst->alloc, &col);
    if (r != LNV_OK) {
        bind_slot_destroy_(inst, slot);
        return r;
    }
    *out_slot = slot;
    return LNV_OK;
}

static LnvResult prepare_style_slot_(LnvLayoutInstance *inst, const LnvLayoutDoc *doc,
                                     LnvNode ui_node, uint32_t style_idx,
                                     const LnvLayoutParamFrame_ *pf, LnvLayoutBindSlot_ **out_slot)
{
    LnvLayoutBindSlot_ *slot = NULL;
    LnvLayoutDepCollector_ col;
    LnvResult r;

    r = bind_slot_prepare_raw_(inst, &slot);
    if (r != LNV_OK) return r;
    slot->kind = LNV_LAYOUT_BIND_KIND_STYLE;
    slot->ui_node = ui_node;
    slot->doc = doc;
    slot->bcod_or_val_idx = style_idx;

    memset(&col, 0, sizeof(col));
    r = dep_col_style_block_(inst, &col, doc, &doc->sema->styles[style_idx], pf);
    if (r == LNV_OK) r = dep_col_commit_to_slot_(inst, &col, slot);
    dep_col_free_(inst->alloc, &col);
    if (r != LNV_OK) {
        bind_slot_destroy_(inst, slot);
        return r;
    }
    *out_slot = slot;
    return LNV_OK;
}

static LnvResult build_inline_style_theme_(LnvLayoutInstance *inst, const LnvLayoutDoc *doc,
                                           const LnvlSemaStyleBlock *blk, LnvNode ui_node,
                                           LnvTheme *base_th, const LnvLayoutParamFrame_ *pf,
                                           const LnvValue *param_vals, const LnvlSemaDoc *param_raw_doc,
                                           const uint32_t *param_raw_val_idxs, uint32_t param_count,
                                           LnvLayoutBindSlot_ *slot_opt, bool is_rebuild,
                                           LnvTheme **out_theme)
{
    LnvValue stack_vals[64];
    uint8_t stack_evaled[64];
    size_t stack_str_offs[64];
    uint8_t stack_in_sb[64];
    LnvValue *vals_buf = NULL;
    uint8_t *evaled = NULL;
    size_t *str_offs = NULL;
    uint8_t *in_sb = NULL;
    LnvStrBuf str_buf;
    bool sb_init = false;
    uint32_t i, j, cnt;
    LnvResult r = LNV_OK;

    memset(&str_buf, 0, sizeof(str_buf));

    if (pf == NULL || pf->binds == NULL || !style_block_has_dynamic_param_(doc->sema, blk, pf)) {
        return lnv_layout_build_theme_from_block_(inst->ctx, inst->alloc, doc->sema, inst->ui, blk, base_th,
                                                  param_vals, param_raw_doc, param_raw_val_idxs, param_count,
                                                  out_theme);
    }

    cnt = pf->count;
    if (cnt <= 64u) {
        vals_buf = stack_vals;
        evaled = stack_evaled;
        str_offs = stack_str_offs;
        in_sb = stack_in_sb;
    } else {
        vals_buf = (LnvValue *)lnv_alloc_array(inst->alloc, cnt, sizeof(LnvValue), LNV_ALIGNOF(LnvValue));
        evaled = (uint8_t *)lnv_alloc(inst->alloc, cnt, 1u);
        str_offs = (size_t *)lnv_alloc_array(inst->alloc, cnt, sizeof(size_t), LNV_ALIGNOF(size_t));
        in_sb = (uint8_t *)lnv_alloc(inst->alloc, cnt, 1u);
        if (vals_buf == NULL || evaled == NULL || str_offs == NULL || in_sb == NULL) {
            r = LNV_ERR_OUT_OF_MEMORY;
            goto cleanup;
        }
    }
    memcpy(vals_buf, pf->vals, (size_t)cnt * sizeof(LnvValue));
    memset(evaled, 0, cnt);
    memset(str_offs, 0, (size_t)cnt * sizeof(size_t));
    memset(in_sb, 0, cnt);

    for (i = 0u; i < blk->rule_count; ++i) {
        const LnvlSemaStyleRule *sr = &doc->sema->style_rules[blk->rule_start + i];
        for (j = 0u; j < sr->setter_count; ++j) {
            const LnvlSemaStyleSetter *ss = &doc->sema->style_setters[sr->setter_start + j];
            const LnvlSemaSym *psym = &doc->sema->syms[ss->sym_prop];
            const LnvlSemaVal *sv;
            uint16_t ps;
            ParamEvalCtx_ ec;
            LnvLayoutVmExecState_ ex = { 0u, 0u };
            LnvValueType req_t;
            LnvValue ev;
            LnvResult er;
            if (ss->val_idx >= doc->sema->val_count) continue;
            sv = &doc->sema->vals[ss->val_idx];
            if (sv->kind != LNVL_VALP_PARAM) continue;
            ps = sv->u.param_slot;
            if (ps >= cnt || evaled[ps] || !param_slot_is_dynamic_(pf, ps)) continue;
            evaled[ps] = 1u;
            memset(&ec, 0, sizeof(ec));
            ec.inst = inst;
            ec.model = (slot_opt == NULL || slot_opt->bound_model_gen == inst->model_gen) ? inst->model : NULL;
            ec.ui_node = ui_node;
            ec.slot = slot_opt;
            req_t = (LnvValueType)psym->vtype;
            if (req_t == LNV_VALUE_ENUM || req_t == LNV_VALUE_FLAGS) req_t = LNV_VALUE_STRING;
            inst->eval_depth++;
            er = eval_param_slot_(&ec, pf, ps, req_t, NULL, &ex, &ev, NULL);
            inst->eval_depth--;
            if (inst->destroying || inst->destroy_pending) { r = LNV_ERR_PRECONDITION; goto cleanup; }
            if (er == LNV_ERR_OUT_OF_MEMORY || er == LNV_ERR_LIMIT_EXCEEDED) { r = er; goto cleanup; }
            if (er != LNV_OK) {
                if (is_rebuild && ec.had_eval_err) {
                    /* eval_param_slot_ already reported the error; keep the existing theme. */
                    *out_theme = NULL;
                    r = LNV_OK;
                    goto cleanup;
                }
                vals_buf[ps].type = LNV_VALUE_NONE;
                continue;
            }
            if (ev.type == LNV_VALUE_STRING) {
                if (!sb_init) { lnv_strbuf_init(&str_buf, inst->alloc); sb_init = true; }
                str_offs[ps] = str_buf.len;
                if (ev.u.str.len > 0u &&
                    lnv_strbuf_append(&str_buf, lnv_str_make(ev.u.str.ptr, ev.u.str.len)) != LNV_OK) {
                    r = LNV_ERR_OUT_OF_MEMORY;
                    goto cleanup;
                }
                if (lnv_strbuf_append_char(&str_buf, '\0') != LNV_OK) { r = LNV_ERR_OUT_OF_MEMORY; goto cleanup; }
                in_sb[ps] = 1u;
            }
            vals_buf[ps] = ev;
        }
    }
    if (sb_init) {
        const char *base = lnv_strbuf_cstr(&str_buf);
        for (i = 0u; i < cnt; ++i) {
            if (in_sb[i]) vals_buf[i].u.str.ptr = base + str_offs[i];
        }
    }
    r = lnv_layout_build_theme_from_block_(inst->ctx, inst->alloc, doc->sema, inst->ui, blk, base_th,
                                           vals_buf, pf->raw_doc, pf->raw_val_idxs, cnt, out_theme);
cleanup:
    if (sb_init) lnv_strbuf_destroy(&str_buf);
    if (cnt > 64u) {
        if (vals_buf != NULL) lnv_free(inst->alloc, vals_buf, (size_t)cnt * sizeof(LnvValue), LNV_ALIGNOF(LnvValue));
        if (evaled != NULL) lnv_free(inst->alloc, evaled, cnt, 1u);
        if (str_offs != NULL) lnv_free(inst->alloc, str_offs, (size_t)cnt * sizeof(size_t), LNV_ALIGNOF(size_t));
        if (in_sb != NULL) lnv_free(inst->alloc, in_sb, cnt, 1u);
    }
    return r;
}

static LnvResult style_sync_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *in)
{
    const LnvlSemaNode *sn;
    const LnvLayoutParamFrame_ *pf;
    LnvLayoutBindSlot_ *style_slot = NULL;
    LnvNode eff_parent;
    LnvTheme *base_th;
    LnvTheme *new_th = NULL;
    LnvResult r;

    if (in == NULL || in->kind != LNV_LAYOUT_INST_KIND_WIDGET || in->source_doc == NULL ||
        in->ui_node.id == 0u || !lnv_node_is_valid(inst->ui, in->ui_node)) {
        return LNV_OK;
    }
    sn = &in->source_doc->sema->nodes[in->sema_node_idx];
    if (sn->inline_style_idx == UINT32_MAX || sn->inline_style_idx >= in->source_doc->sema->style_count) {
        return LNV_OK;
    }
    for (style_slot = in->first_bind; style_slot != NULL; style_slot = style_slot->next_owner) {
        if (style_slot->kind == LNV_LAYOUT_BIND_KIND_STYLE) break;
    }
    pf = inst_find_param_frame_(in);
    eff_parent = (in->parent != NULL) ? inst_enclosing_ui_parent_(inst, in) : lnv_node_parent(inst->ui, in->ui_node);
    base_th = lnv_ui_effective_theme_(inst->ui, eff_parent);
    r = build_inline_style_theme_(inst, in->source_doc, &in->source_doc->sema->styles[sn->inline_style_idx],
                                  in->ui_node, base_th, pf,
                                  pf != NULL ? pf->vals : NULL,
                                  pf != NULL ? pf->raw_doc : NULL,
                                  pf != NULL ? pf->raw_val_idxs : NULL,
                                  pf != NULL ? pf->count : 0u,
                                  style_slot, true, &new_th);
    if (r != LNV_OK || new_th == NULL) return r;
    r = lnv_node_set_theme(inst->ui, in->ui_node, new_th);
    if (r != LNV_OK) {
        lnv_theme_release(new_th);
        return r;
    }
    if (in->local_theme != NULL) lnv_theme_release(in->local_theme);
    in->local_theme = new_th;
    if (style_slot != NULL) style_slot->last_eval_err = LNV_OK;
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
    const LnvValue *param_vals = NULL;
    const LnvlSemaDoc *param_raw_doc = NULL;
    const uint32_t *param_raw_val_idxs = NULL;
    uint32_t param_count = 0u;
    LnvValue fval;
    LnvResult fr;

    if (!bc->has_fallback || bc->fallback_val_idx >= sd->val_count) return LNV_OK;
    if (pinfo == NULL) {
        if (lnv_ui_property_info(inst->ui, slot->prop_id, &pinfo_local) != LNV_OK) return LNV_OK;
        pinfo = &pinfo_local;
    }
    if (scope_opt != NULL) {
        param_vals = scope_opt->param_vals;
        param_raw_doc = scope_opt->param_raw_doc;
        param_raw_val_idxs = scope_opt->param_raw_val_idxs;
        param_count = scope_opt->param_count;
    } else {
        inst_find_params_ex_(in, &param_vals, &param_raw_doc, &param_raw_val_idxs, &param_count);
    }
    inst->eval_depth++;
    fr = lnv_layout_sema_val_to_ui_ex_(sd, &sd->vals[bc->fallback_val_idx], pinfo->type, pinfo,
                                       inst->ui, slot->ui_node, lnv_ui_effective_theme_(inst->ui, slot->ui_node),
                                       &inst->hooks, param_vals, param_raw_doc, param_raw_val_idxs, param_count,
                                       inst->stop_scratch, LNVL_SEMA_MAX_GRAD_STOPS,
                                       inst->track_scratch, LNVL_SEMA_MAX_TRACKS,
                                       &inst->tr_scratch, &fval);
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

static LnvResult inst_apply_widget_attrs_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *in,
                                          const LnvLayoutDoc *doc, const LnvlSemaNode *sn,
                                          const InstScope_ *scope, bool is_patch,
                                          LnvLayoutPatchStats *stats)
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
        const LnvlSemaStyleBlock *sblk = &doc->sema->styles[sn->inline_style_idx];
        LnvNode eff_parent = (in->parent != NULL) ? inst_enclosing_ui_parent_(inst, in)
                                                  : lnv_node_parent(inst->ui, in->ui_node);
        LnvTheme *base_th = lnv_ui_effective_theme_(inst->ui, eff_parent);
        r = build_inline_style_theme_(inst, doc, sblk, in->ui_node, base_th, scope->param_frame,
                                      scope->param_vals, scope->param_raw_doc, scope->param_raw_val_idxs,
                                      scope->param_count, NULL, false, &new_th);
        if (r != LNV_OK) goto prep_fail;
        if (style_block_has_dynamic_param_(doc->sema, sblk, scope->param_frame)) {
            r = prepare_style_slot_(inst, doc, in->ui_node, sn->inline_style_idx, scope->param_frame, &style_slot);
            if (r != LNV_OK) goto prep_fail;
            needed_slots++;
        }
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
                r = prepare_prop_slot_(inst, doc, in->ui_node, pid, &prep[i].pinfo,
                                       pa->val_or_bcod, scope, &prep[i].slot);
                if (r != LNV_OK) goto prep_fail;
                prep[i].is_binding = true;
                needed_slots++;
            }
            kept_prop_count++;
        } else {
            const LnvlSemaVal *sv = &doc->sema->vals[pa->val_or_bcod];
            if (sv->kind == LNVL_VALP_PARAM && param_slot_is_dynamic_(scope->param_frame, sv->u.param_slot)) {
                r = prepare_param_slot_(inst, doc, in->ui_node, pid, &prep[i].pinfo,
                                        sv->u.param_slot, scope, &prep[i].slot);
                if (r != LNV_OK) goto prep_fail;
                prep[i].is_binding = true;
                needed_slots++;
                kept_prop_count++;
            } else if (tr_val_is_dynamic_(doc->sema, sv, scope->param_frame)) {
                r = prepare_tr_slot_(inst, doc, in->ui_node, pid, &prep[i].pinfo,
                                     pa->val_or_bcod, scope, &prep[i].slot);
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
                    r = lnv_layout_sema_val_to_ui_ex_(doc->sema, sv, prep[i].pinfo.type, &prep[i].pinfo,
                                                      inst->ui, in->ui_node,
                                                      new_th != NULL ? new_th : lnv_ui_effective_theme_(inst->ui, in->ui_node),
                                                      &inst->hooks, scope->param_vals, scope->param_raw_doc,
                                                      scope->param_raw_val_idxs, scope->param_count,
                                                      inst->stop_scratch, LNVL_SEMA_MAX_GRAD_STOPS,
                                                      inst->track_scratch, LNVL_SEMA_MAX_TRACKS,
                                                      &inst->tr_scratch, &val);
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
                    if (val.type != LNV_VALUE_NONE && val.type != prep[i].pinfo.type) {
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
                        uint32_t sc = val.u.brush.stop_count;
                        LnvGradientStop *copy = (LnvGradientStop *)lnv_alloc_array(
                            inst->alloc, sc, sizeof(LnvGradientStop), LNV_ALIGNOF(LnvGradientStop));
                        if (copy == NULL) { r = LNV_ERR_OUT_OF_MEMORY; goto prep_fail; }
                        memcpy(copy, val.u.brush.stops, (size_t)sc * sizeof(LnvGradientStop));
                        prep[i].stops_owned = copy;
                        prep[i].stops_owned_count = sc;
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

    /* Assign non-colliding slot IDs and subscribe new ONEWAY/TR/param-TWOWAY/STYLE slots BEFORE any mutation. */
    if (style_slot != NULL) {
        bind_slot_assign_id_(inst, style_slot);
        r = bind_slot_sub_model_(inst, style_slot);
        if (r != LNV_OK) goto prep_fail;
    }
    for (i = 0u; i < sn->prop_count; ++i) {
        if (prep[i].slot != NULL) {
            bind_slot_assign_id_(inst, prep[i].slot);
            if (prep[i].slot->kind != LNV_LAYOUT_BIND_KIND_TWOWAY || prep[i].slot->is_param_direct) {
                r = bind_slot_sub_model_(inst, prep[i].slot);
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
    {
        uint32_t np_idx = 0u;
        inst_node_clear_bindings_(inst, in);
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
                if (slot->kind == LNV_LAYOUT_BIND_KIND_TWOWAY && !slot->is_param_direct) {
                    if (inst->model != NULL) {
                        bd.model = inst->model;
                        bd.path = slot->twoway_path;
                        bd.mode = LNV_BINDING_TWO_WAY;
                        bd.convert = twoway_convert_cb_;
                        bd.user = slot;
                        r = lnv_node_bind(inst->ui, in->ui_node, pid, &bd, &slot->ui_bind_sub);
                    } else {
                        r = apply_twoway_fallback_(inst, in, slot, &prep[i].pinfo, scope,
                                                   &doc->sema->prop_assigns[sn->prop_start + i]);
                    }
                } else if (slot->kind == LNV_LAYOUT_BIND_KIND_TWOWAY && slot->is_param_direct) {
                    if (inst->model != NULL && (inst->model->vtbl == NULL || inst->model->vtbl->set == NULL)) {
                        r = LNV_ERR_INVALID_ARGUMENT;
                    } else {
                        bd.model = &inst->proxy_model;
                        bd.path = slot->proxy_path;
                        bd.mode = LNV_BINDING_TWO_WAY;
                        r = lnv_node_bind(inst->ui, in->ui_node, pid, &bd, &slot->ui_bind_sub);
                    }
                } else {
                    bd.model = &inst->proxy_model;
                    bd.path = slot->proxy_path;
                    bd.mode = LNV_BINDING_ONE_WAY;
                    r = lnv_node_bind(inst->ui, in->ui_node, pid, &bd, &slot->ui_bind_sub);
                }
                if (r != LNV_OK) {
                    /* Never link a half-initialized slot (ui_bind_sub == 0) into in->first_bind. */
                    slot->owner = NULL;
                    bind_slot_destroy_(inst, slot);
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
                         (size_t)prep[i].stops_owned_count * sizeof(LnvGradientStop),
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

    inst_node_clear_bindings_(inst, in);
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
    inst_free_param_frame_list_(inst->alloc, in->param_frames);
    in->param_frames = NULL;
    inst_free_caller_chain_(inst->alloc, in->owned_caller);
    in->owned_caller = NULL;
    rt_strfree_(inst->alloc, in->stable_key);
    rt_strfree_(inst->alloc, in->repeat_prefix);
    rt_strfree_(inst->alloc, in->repeat_items_path);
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

/* ==== `when` Reactive Sync =================================================================== */

static bool eval_static_when_val_(const LnvlSemaDoc *sd, uint32_t val_idx,
                                  const LnvValue *param_vals, const uint32_t *param_raw_val_idxs,
                                  uint32_t param_count)
{
    const LnvlSemaVal *sv;
    if (val_idx >= sd->val_count) return true;
    sv = &sd->vals[val_idx];
    if (sv->kind == LNVL_VALP_PARAM) {
        if (param_vals != NULL && sv->u.param_slot < param_count) {
            const LnvValue *pv = &param_vals[sv->u.param_slot];
            if (pv->type == LNV_VALUE_NONE) {
                return param_raw_val_idxs != NULL && param_raw_val_idxs[sv->u.param_slot] != UINT32_MAX;
            }
            return (pv->type == LNV_VALUE_BOOL) ? pv->u.b : true;
        }
        return false;
    }
    return (sv->kind == LNVL_VALP_BOOL) ? sv->u.b : (sv->kind != LNVL_VALP_NONE);
}

static LnvResult eval_when_expr_or_param_(LnvLayoutInstance *inst, const LnvLayoutDoc *doc,
                                          const LnvlSemaNode *sn, const char *repeat_prefix, int32_t repeat_index,
                                          const LnvLayoutParamFrame_ *pf, const LnvValue *pvals,
                                          const uint32_t *praw_idxs, uint32_t pcnt,
                                          LnvNode err_node, bool *out)
{
    if (sn->when_is_bind) {
        ParamEvalCtx_ ec;
        LnvLayoutVmEvalEnv_ env;
        LnvLayoutVmExecState_ exec = { 0u, 0u };
        LnvLayoutBVal_ bv;
        LnvResult er;
        memset(&ec, 0, sizeof(ec));
        ec.inst = inst;
        ec.model = inst->model;
        ec.ui_node = err_node;
        init_vm_env_(&env, &ec, doc->sema, repeat_prefix, repeat_index, pf, pvals, pcnt);
        inst->eval_depth++;
        er = lnv_layout_vm_eval_ex_(&inst->vm, &env, &doc->sema->bcods[sn->when_val_or_bcod], &exec, &bv);
        inst->eval_depth--;
        if (inst->destroying || inst->destroy_pending) return LNV_ERR_PRECONDITION;
        if (er == LNV_ERR_OUT_OF_MEMORY) return er;
        *out = (er == LNV_OK) && lnv_layout_bval_truthy_(&bv);
        return LNV_OK;
    }
    if (sn->when_val_or_bcod < doc->sema->val_count) {
        const LnvlSemaVal *sv = &doc->sema->vals[sn->when_val_or_bcod];
        if (sv->kind == LNVL_VALP_PARAM && param_slot_is_dynamic_(pf, sv->u.param_slot)) {
            ParamEvalCtx_ ec;
            LnvLayoutVmExecState_ exec = { 0u, 0u };
            LnvLayoutBVal_ bv;
            LnvResult er;
            memset(&ec, 0, sizeof(ec));
            ec.inst = inst;
            ec.model = inst->model;
            ec.ui_node = err_node;
            inst->eval_depth++;
            er = eval_param_slot_(&ec, pf, sv->u.param_slot, LNV_VALUE_NONE, NULL, &exec, NULL, &bv);
            inst->eval_depth--;
            if (inst->destroying || inst->destroy_pending) return LNV_ERR_PRECONDITION;
            if (er == LNV_ERR_OUT_OF_MEMORY) return er;
            *out = (er == LNV_OK) && lnv_layout_bval_truthy_(&bv);
            return LNV_OK;
        }
    }
    *out = eval_static_when_val_(doc->sema, sn->when_val_or_bcod, pvals, praw_idxs, pcnt);
    return LNV_OK;
}

static LnvResult when_sync_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *wh)
{
    const LnvlSemaNode *sn = &wh->source_doc->sema->nodes[wh->sema_node_idx];
    const LnvLayoutParamFrame_ *pf = inst_find_param_frame_(wh);
    const LnvValue *pvals = NULL;
    const LnvlSemaDoc *praw_doc = NULL;
    const uint32_t *praw_idxs = NULL;
    uint32_t pcnt = 0u;
    bool want_active = true;
    LnvResult r;

    inst_find_params_ex_(wh, &pvals, &praw_doc, &praw_idxs, &pcnt);
    (void)praw_doc;
    r = eval_when_expr_or_param_(inst, wh->source_doc, sn, wh->repeat_prefix, wh->repeat_index,
                                 pf, pvals, praw_idxs, pcnt, inst_enclosing_ui_parent_(inst, wh), &want_active);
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

/* ==== Keyed Repeat In-Place Retargeting (KI-1325, RFC-0044 §3) =============================== */

typedef enum RetargetField_ {
    RT_NODE_PREFIX_   = 0,
    RT_CALLER_PREFIX_ = 1,
    RT_REPEAT_ITEMS_  = 2
} RetargetField_;

typedef struct RetargetNodeRec_ {
    RetargetField_ kind;
    void          *target;
    char          *old_str;
    char          *new_str;
    int32_t        old_index;
} RetargetNodeRec_;

typedef struct RetargetSlotRec_ {
    LnvLayoutBindSlot_ *slot;
    LnvLayoutInstNode_ *owner;
    char              **new_paths;
    uint64_t           *new_tokens;
    uint32_t            new_count;
    char               *new_twoway;
    bool                deps_changed;
    bool                twoway_changed;
} RetargetSlotRec_;

typedef struct RetargetPlan_ {
    RetargetNodeRec_ *nodes;
    uint32_t          node_count;
    uint32_t          node_cap;
    RetargetSlotRec_ *slots;
    uint32_t          slot_count;
    uint32_t          slot_cap;
} RetargetPlan_;

static LnvResult retarget_push_node_(const LnvAllocator *alloc, RetargetPlan_ *plan,
                                     RetargetField_ kind, void *target,
                                     char *old_str, char *new_str, int32_t old_index)
{
    if (plan->node_count == plan->node_cap) {
        uint32_t nc = (plan->node_cap == 0u) ? 16u : plan->node_cap * 2u;
        RetargetNodeRec_ *na = (RetargetNodeRec_ *)lnv_alloc_array(alloc, nc, sizeof(*na), LNV_ALIGNOF(RetargetNodeRec_));
        if (na == NULL) return LNV_ERR_OUT_OF_MEMORY;
        if (plan->node_count > 0u) memcpy(na, plan->nodes, (size_t)plan->node_count * sizeof(*na));
        if (plan->nodes != NULL) {
            lnv_free(alloc, plan->nodes, (size_t)plan->node_cap * sizeof(*na), LNV_ALIGNOF(RetargetNodeRec_));
        }
        plan->nodes = na;
        plan->node_cap = nc;
    }
    plan->nodes[plan->node_count].kind = kind;
    plan->nodes[plan->node_count].target = target;
    plan->nodes[plan->node_count].old_str = old_str;
    plan->nodes[plan->node_count].new_str = new_str;
    plan->nodes[plan->node_count].old_index = old_index;
    plan->node_count++;
    return LNV_OK;
}

static LnvResult retarget_push_slot_(const LnvAllocator *alloc, RetargetPlan_ *plan, const RetargetSlotRec_ *rec)
{
    if (plan->slot_count == plan->slot_cap) {
        uint32_t nc = (plan->slot_cap == 0u) ? 16u : plan->slot_cap * 2u;
        RetargetSlotRec_ *na = (RetargetSlotRec_ *)lnv_alloc_array(alloc, nc, sizeof(*na), LNV_ALIGNOF(RetargetSlotRec_));
        if (na == NULL) return LNV_ERR_OUT_OF_MEMORY;
        if (plan->slot_count > 0u) memcpy(na, plan->slots, (size_t)plan->slot_count * sizeof(*na));
        if (plan->slots != NULL) {
            lnv_free(alloc, plan->slots, (size_t)plan->slot_cap * sizeof(*na), LNV_ALIGNOF(RetargetSlotRec_));
        }
        plan->slots = na;
        plan->slot_cap = nc;
    }
    plan->slots[plan->slot_count++] = *rec;
    return LNV_OK;
}

static void retarget_free_slot_rec_(const LnvAllocator *alloc, RetargetSlotRec_ *rec)
{
    uint32_t i;
    if (rec->new_paths != NULL) {
        for (i = 0u; i < rec->new_count; ++i) rt_strfree_(alloc, rec->new_paths[i]);
        lnv_free(alloc, rec->new_paths, (size_t)rec->new_count * sizeof(char *), LNV_ALIGNOF(char *));
        rec->new_paths = NULL;
    }
    if (rec->new_tokens != NULL) {
        lnv_free(alloc, rec->new_tokens, (size_t)rec->new_count * sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
        rec->new_tokens = NULL;
    }
    rt_strfree_(alloc, rec->new_twoway);
    rec->new_twoway = NULL;
    rec->new_count = 0u;
}

/* Zero-allocation rollback of prepared prefix/slot changes back to [node_mark, slot_mark]. */
static void retarget_plan_rollback_(const LnvAllocator *alloc, RetargetPlan_ *plan,
                                    uint32_t node_mark, uint32_t slot_mark)
{
    uint32_t i;
    for (i = plan->slot_count; i-- > slot_mark;) {
        retarget_free_slot_rec_(alloc, &plan->slots[i]);
    }
    plan->slot_count = slot_mark;
    for (i = plan->node_count; i-- > node_mark;) {
        RetargetNodeRec_ *rec = &plan->nodes[i];
        if (rec->kind == RT_NODE_PREFIX_) {
            LnvLayoutInstNode_ *n = (LnvLayoutInstNode_ *)rec->target;
            n->repeat_prefix = rec->old_str;
            n->repeat_index = rec->old_index;
        } else if (rec->kind == RT_CALLER_PREFIX_) {
            LnvLayoutCallerFrame_ *cf = (LnvLayoutCallerFrame_ *)rec->target;
            cf->owned_repeat_prefix = rec->old_str;
            cf->repeat_prefix = rec->old_str;
            cf->repeat_index = rec->old_index;
        } else if (rec->kind == RT_REPEAT_ITEMS_) {
            LnvLayoutInstNode_ *n = (LnvLayoutInstNode_ *)rec->target;
            n->repeat_items_path = rec->old_str;
        }
        rt_strfree_(alloc, rec->new_str);
    }
    plan->node_count = node_mark;
}

static void retarget_plan_free_arrays_(const LnvAllocator *alloc, RetargetPlan_ *plan)
{
    if (plan->nodes != NULL) {
        lnv_free(alloc, plan->nodes, (size_t)plan->node_cap * sizeof(RetargetNodeRec_), LNV_ALIGNOF(RetargetNodeRec_));
        plan->nodes = NULL;
    }
    if (plan->slots != NULL) {
        lnv_free(alloc, plan->slots, (size_t)plan->slot_cap * sizeof(RetargetSlotRec_), LNV_ALIGNOF(RetargetSlotRec_));
        plan->slots = NULL;
    }
    plan->node_count = plan->node_cap = 0u;
    plan->slot_count = plan->slot_cap = 0u;
}

static LnvResult retarget_prep_prefix_rec_(const LnvAllocator *alloc, RetargetPlan_ *plan,
                                           LnvLayoutInstNode_ *node, const char *old_prefix,
                                           const char *new_prefix, int32_t new_index, bool update_self)
{
    LnvLayoutInstNode_ *c;
    bool child_update = update_self;
    LnvResult r;
    if (node == NULL) return LNV_OK;

    if (update_self) {
        char *np = rt_strdup_(alloc, new_prefix, strlen(new_prefix));
        if (np == NULL) return LNV_ERR_OUT_OF_MEMORY;
        r = retarget_push_node_(alloc, plan, RT_NODE_PREFIX_, node, node->repeat_prefix, np, node->repeat_index);
        if (r != LNV_OK) { rt_strfree_(alloc, np); return r; }
        node->repeat_prefix = np;
        node->repeat_index = new_index;

        if (node->kind == LNV_LAYOUT_INST_KIND_REPEAT) {
            const LnvlSemaNode *sn = &node->source_doc->sema->nodes[node->sema_node_idx];
            if (sn->repeat_items_bcod < node->source_doc->sema->bcod_count) {
                const LnvlSemaBcod *ibc = &node->source_doc->sema->bcods[sn->repeat_items_bcod];
                if (ibc->dep_count > 0u) {
                    const char *raw_items = rt_doc_str_(node->source_doc, node->source_doc->sema->u32_pool[ibc->dep_start]);
                    char *nip = NULL;
                    r = rt_resolve_dep_path_(alloc, raw_items, new_prefix, &nip);
                    if (r != LNV_OK) return r;
                    if (node->repeat_items_path == NULL || strcmp(node->repeat_items_path, nip) != 0) {
                        r = retarget_push_node_(alloc, plan, RT_REPEAT_ITEMS_, node, node->repeat_items_path, nip, 0);
                        if (r != LNV_OK) { rt_strfree_(alloc, nip); return r; }
                        node->repeat_items_path = nip;
                    } else {
                        rt_strfree_(alloc, nip);
                    }
                }
            }
            /* Children of an inner Repeat belong to the inner Repeat's own prefix/index. */
            child_update = false;
        }
    }

    /* Slot caller chains may capture an outer Repeat prefix even across inner Repeats; update unconditionally. */
    if (node->owned_caller != NULL && old_prefix != NULL) {
        LnvLayoutCallerFrame_ *cf;
        for (cf = node->owned_caller; cf != NULL; cf = cf->owned_next) {
            if (cf->owned_repeat_prefix != NULL && strcmp(cf->owned_repeat_prefix, old_prefix) == 0) {
                char *cp = rt_strdup_(alloc, new_prefix, strlen(new_prefix));
                if (cp == NULL) return LNV_ERR_OUT_OF_MEMORY;
                r = retarget_push_node_(alloc, plan, RT_CALLER_PREFIX_, cf, cf->owned_repeat_prefix, cp, cf->repeat_index);
                if (r != LNV_OK) { rt_strfree_(alloc, cp); return r; }
                cf->owned_repeat_prefix = cp;
                cf->repeat_prefix = cp;
                cf->repeat_index = new_index;
            }
        }
    }

    for (c = node->first_child; c != NULL; c = c->next_sibling) {
        r = retarget_prep_prefix_rec_(alloc, plan, c, old_prefix, new_prefix, new_index, child_update);
        if (r != LNV_OK) return r;
    }
    return LNV_OK;
}

static LnvResult retarget_prep_slots_rec_(LnvLayoutInstance *inst, RetargetPlan_ *plan, LnvLayoutInstNode_ *node)
{
    LnvLayoutBindSlot_ *s;
    LnvLayoutInstNode_ *c;
    const LnvLayoutParamFrame_ *pf = inst_find_param_frame_(node);
    LnvResult r;
    if (node == NULL) return LNV_OK;

    for (s = node->first_bind; s != NULL; s = s->next_owner) {
        RetargetSlotRec_ rec;
        LnvLayoutDepCollector_ col;
        uint32_t i;
        bool same;
        memset(&rec, 0, sizeof(rec));
        memset(&col, 0, sizeof(col));
        rec.slot = s;
        rec.owner = node;

        if (s->kind == LNV_LAYOUT_BIND_KIND_TWOWAY && !s->is_param_direct) {
            const LnvlSemaBcod *bc = &s->doc->sema->bcods[s->bcod_or_val_idx];
            if (bc->dep_count > 0u) {
                const char *raw = rt_doc_str_(s->doc, s->doc->sema->u32_pool[bc->dep_start]);
                char *np = NULL;
                r = rt_resolve_dep_path_(inst->alloc, raw, node->repeat_prefix, &np);
                if (r != LNV_OK) return r;
                if (s->twoway_path == NULL || strcmp(s->twoway_path, np) != 0) {
                    rec.new_twoway = np;
                    rec.twoway_changed = true;
                    r = retarget_push_slot_(inst->alloc, plan, &rec);
                    if (r != LNV_OK) { rt_strfree_(inst->alloc, np); return r; }
                } else {
                    rt_strfree_(inst->alloc, np);
                }
            }
            continue;
        }

        if (s->kind == LNV_LAYOUT_BIND_KIND_TWOWAY && s->is_param_direct && s->twoway_pf != NULL) {
            const LnvlSemaDoc *tsd = s->twoway_pf->doc->sema;
            const LnvlSemaBcod *tbc = &tsd->bcods[s->twoway_pf->binds[s->twoway_slot].bcod_or_val];
            const char *raw = rt_doc_str_(s->twoway_pf->doc, tsd->u32_pool[tbc->dep_start]);
            char *np = NULL;
            r = rt_resolve_dep_path_(inst->alloc, raw, frame_repeat_prefix_(s->twoway_pf), &np);
            if (r != LNV_OK) return r;
            if (s->twoway_path == NULL || strcmp(s->twoway_path, np) != 0) {
                rec.new_twoway = np;
                rec.twoway_changed = true;
            } else {
                rt_strfree_(inst->alloc, np);
            }
        }

        if (s->kind == LNV_LAYOUT_BIND_KIND_REPEAT) {
            if (node->repeat_items_path != NULL) {
                char cpath[LNVL_BIND_MAX_PATH_BYTES + 8u];
                int sn_cp = snprintf(cpath, sizeof(cpath), "%s.count", node->repeat_items_path);
                if (sn_cp < 0 || (size_t)sn_cp > LNVL_BIND_MAX_PATH_BYTES || (size_t)sn_cp >= sizeof(cpath)) {
                    rt_strfree_(inst->alloc, rec.new_twoway);
                    return LNV_ERR_LIMIT_EXCEEDED;
                }
                r = dep_col_add_path_(inst, &col, node->repeat_items_path, NULL);
                if (r == LNV_OK) r = dep_col_add_path_(inst, &col, cpath, NULL);
            } else {
                r = LNV_OK;
            }
        } else if (s->kind == LNV_LAYOUT_BIND_KIND_STYLE) {
            r = dep_col_style_block_(inst, &col, s->doc, &s->doc->sema->styles[s->bcod_or_val_idx], pf);
        } else if (s->is_param_direct) {
            r = dep_col_param_(inst, &col, pf, s->param_slot);
        } else if (s->kind == LNV_LAYOUT_BIND_KIND_TR) {
            r = dep_col_sema_val_(inst, &col, s->doc, s->bcod_or_val_idx, node->repeat_prefix, pf);
        } else {
            r = dep_col_bcod_(inst, &col, s->doc, &s->doc->sema->bcods[s->bcod_or_val_idx], node->repeat_prefix, pf);
        }
        if (r != LNV_OK) {
            dep_col_free_(inst->alloc, &col);
            rt_strfree_(inst->alloc, rec.new_twoway);
            return r;
        }

        same = (col.count == s->dep_count);
        for (i = 0u; same && i < col.count; ++i) {
            if (strcmp(s->dep_paths[i], col.paths[i]) != 0) same = false;
        }
        if (!same) {
            rec.deps_changed = true;
            rec.new_count = col.count;
            if (col.count > 0u) {
                rec.new_paths = (char **)lnv_alloc_array(inst->alloc, col.count, sizeof(char *), LNV_ALIGNOF(char *));
                rec.new_tokens = (uint64_t *)lnv_alloc_array(inst->alloc, col.count, sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
                if (rec.new_paths == NULL || rec.new_tokens == NULL) {
                    if (rec.new_paths != NULL) {
                        lnv_free(inst->alloc, rec.new_paths, (size_t)col.count * sizeof(char *), LNV_ALIGNOF(char *));
                    }
                    if (rec.new_tokens != NULL) {
                        lnv_free(inst->alloc, rec.new_tokens, (size_t)col.count * sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
                    }
                    dep_col_free_(inst->alloc, &col);
                    rt_strfree_(inst->alloc, rec.new_twoway);
                    return LNV_ERR_OUT_OF_MEMORY;
                }
                memcpy(rec.new_paths, col.paths, (size_t)col.count * sizeof(char *));
                memset(rec.new_tokens, 0, (size_t)col.count * sizeof(uint64_t));
                col.count = 0u;
            }
        }
        dep_col_free_(inst->alloc, &col);

        r = retarget_push_slot_(inst->alloc, plan, &rec);
        if (r != LNV_OK) {
            retarget_free_slot_rec_(inst->alloc, &rec);
            return r;
        }
    }

    for (c = node->first_child; c != NULL; c = c->next_sibling) {
        r = retarget_prep_slots_rec_(inst, plan, c);
        if (r != LNV_OK) return r;
    }
    return LNV_OK;
}

static LnvResult retarget_prepare_item_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *item,
                                        const char *new_prefix, int32_t new_index, RetargetPlan_ *plan)
{
    char old_prefix_buf[LNVL_BIND_MAX_PATH_BYTES + 32u];
    const char *old_prefix = NULL;
    LnvResult r;
    if (item->repeat_prefix != NULL) {
        size_t n = strlen(item->repeat_prefix);
        if (n < sizeof(old_prefix_buf)) {
            memcpy(old_prefix_buf, item->repeat_prefix, n + 1u);
            old_prefix = old_prefix_buf;
        }
    }
    r = retarget_prep_prefix_rec_(inst->alloc, plan, item, old_prefix, new_prefix, new_index, true);
    if (r != LNV_OK) return r;
    return retarget_prep_slots_rec_(inst, plan, item);
}

static LnvResult retarget_plan_commit_subs_(LnvLayoutInstance *inst, RetargetPlan_ *plan)
{
    uint32_t i, j;
    LnvResult first_err = LNV_OK;
    for (i = 0u; i < plan->node_count; ++i) {
        rt_strfree_(inst->alloc, plan->nodes[i].old_str);
    }
    plan->node_count = 0u;

    for (i = 0u; i < plan->slot_count; ++i) {
        RetargetSlotRec_ *rec = &plan->slots[i];
        LnvLayoutBindSlot_ *s = rec->slot;
        LnvResult r = LNV_OK;
        if (s->kind == LNV_LAYOUT_BIND_KIND_TWOWAY && !s->is_param_direct) {
            if (rec->twoway_changed) {
                rt_strfree_(inst->alloc, s->twoway_path);
                s->twoway_path = rec->new_twoway;
                rec->new_twoway = NULL;
                if (s->ui_bind_sub.id != 0u) {
                    lnv_ui_unsubscribe(inst->ui, s->ui_bind_sub);
                    s->ui_bind_sub.id = 0u;
                }
                if (inst->model != NULL) {
                    LnvBindingDesc bd = lnv_binding_desc_default();
                    bd.model = inst->model;
                    bd.path = s->twoway_path;
                    bd.mode = LNV_BINDING_TWO_WAY;
                    bd.convert = twoway_convert_cb_;
                    bd.user = s;
                    r = lnv_node_bind(inst->ui, s->ui_node, s->prop_id, &bd, &s->ui_bind_sub);
                }
            }
        } else {
            if (rec->twoway_changed) {
                rt_strfree_(inst->alloc, s->twoway_path);
                s->twoway_path = rec->new_twoway;
                rec->new_twoway = NULL;
            }
            if (rec->deps_changed) {
                bind_slot_unsub_model_(inst, s);
                if (s->dep_paths != NULL) {
                    for (j = 0u; j < s->dep_count; ++j) rt_strfree_(inst->alloc, s->dep_paths[j]);
                    lnv_free(inst->alloc, s->dep_paths, (size_t)s->dep_count * sizeof(char *), LNV_ALIGNOF(char *));
                }
                if (s->dep_tokens != NULL) {
                    lnv_free(inst->alloc, s->dep_tokens, (size_t)s->dep_count * sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
                }
                s->dep_paths = rec->new_paths;
                s->dep_tokens = rec->new_tokens;
                s->dep_count = rec->new_count;
                rec->new_paths = NULL;
                rec->new_tokens = NULL;
                rec->new_count = 0u;
                r = bind_slot_sub_model_(inst, s);
            }
        }
        if (r != LNV_OK && first_err == LNV_OK) first_err = r;
        if (inst->destroying || inst->destroy_pending) {
            for (j = i + 1u; j < plan->slot_count; ++j) retarget_free_slot_rec_(inst->alloc, &plan->slots[j]);
            plan->slot_count = 0u;
            return LNV_ERR_PRECONDITION;
        }
    }
    return first_err;
}

static void retarget_plan_notify_(LnvLayoutInstance *inst, RetargetPlan_ *plan)
{
    uint32_t i;
    for (i = 0u; i < plan->slot_count; ++i) {
        LnvLayoutBindSlot_ *s = plan->slots[i].slot;
        LnvLayoutInstNode_ *owner = plan->slots[i].owner;
        if (inst->destroying || inst->destroy_pending) break;
        if (s->kind == LNV_LAYOUT_BIND_KIND_TWOWAY && !s->is_param_direct) continue;
        if (s->kind == LNV_LAYOUT_BIND_KIND_REPEAT || s->kind == LNV_LAYOUT_BIND_KIND_WHEN ||
            s->kind == LNV_LAYOUT_BIND_KIND_STYLE) {
            sync_queue_push_(inst, owner);
        } else if (s->ui_cb != NULL) {
            if (inst->eval_depth > 0u) prop_sync_push_(inst, s);
            else s->ui_cb(s->ui_cb_user, s->proxy_path);
        }
    }
}

static LnvResult repeat_sync_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *rep)
{
    const LnvlSemaNode *sn = &rep->source_doc->sema->nodes[rep->sema_node_idx];
    const char *items_path = rep->repeat_items_path;
    const char *key_field = (sn->repeat_key_str != 0u) ? rt_doc_str_(rep->source_doc, sn->repeat_key_str) : NULL;
    bool has_key = (key_field != NULL && key_field[0] != '\0');
    char count_path[LNVL_BIND_MAX_PATH_BYTES + 8u];
    uint32_t count = 0u;
    uint32_t i;
    LnvNode parent_ui = inst_enclosing_ui_parent_(inst, rep);
    LnvNode end_before_ui = inst_find_before_ui_node_(rep);
    bool parent_is_single = (parent_ui.id != 0u &&
                             inst_widget_is_single_child_(inst, lnv_node_widget(inst->ui, parent_ui)));
    bool old_detached = false;
    LnvLayoutInstNode_ **desired = NULL;
    LnvLayoutInstNode_ **old_order = NULL;
    uint32_t old_cnt = 0u;
    LnvLayoutInstNode_ *oc_it = NULL;
    uint8_t *is_reused = NULL;
    RetargetPlan_ plan;
    LnvResult r = LNV_OK;

    memset(&plan, 0, sizeof(plan));
    if (items_path == NULL || sn->first_child_idx == UINT32_MAX) return LNV_OK;
    if (inst->model != NULL && inst->model->vtbl != NULL && inst->model->vtbl->get != NULL) {
        LnvValue cv;
        int sn_cnt = snprintf(count_path, sizeof(count_path), "%s.count", items_path);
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
                    count = LNV_LAYOUT_MAX_REPEAT_ITEMS;
                } else if (cv.u.i > 0) {
                    count = (uint32_t)cv.u.i;
                }
            } else if (cv.type == LNV_VALUE_FLOAT && isfinite(cv.u.f)) {
                if (cv.u.f > (float)LNV_LAYOUT_MAX_REPEAT_ITEMS) {
                    lnv_log_write(lnv_context_log_sink(inst->ctx), LNV_LOG_WARN, "layout", NULL, 0,
                                  "Repeat items count %.0f exceeds %u; truncating (use ListView for large lists)",
                                  (double)cv.u.f, (unsigned)LNV_LAYOUT_MAX_REPEAT_ITEMS);
                    count = LNV_LAYOUT_MAX_REPEAT_ITEMS;
                } else if (cv.u.f >= 1.0f) {
                    count = (uint32_t)cv.u.f;
                }
            }
        }
        r = LNV_OK;
    }

    if (count == 0u) {
        while (rep->first_child != NULL) {
            LnvLayoutInstNode_ *c = rep->first_child;
            inst_unlink_child_(c);
            inst_node_destroy_(inst, c, true);
        }
        goto out;
    }

    for (oc_it = rep->first_child; oc_it != NULL; oc_it = oc_it->next_sibling) old_cnt++;
    if (old_cnt > 0u) {
        uint32_t oi = 0u;
        old_order = (LnvLayoutInstNode_ **)lnv_alloc_array(inst->alloc, old_cnt, sizeof(*old_order),
                                                           LNV_ALIGNOF(LnvLayoutInstNode_ *));
        if (old_order == NULL) {
            r = LNV_ERR_OUT_OF_MEMORY;
            goto out;
        }
        for (oc_it = rep->first_child; oc_it != NULL; oc_it = oc_it->next_sibling) old_order[oi++] = oc_it;
    }

    desired = (LnvLayoutInstNode_ **)lnv_alloc_array(inst->alloc, count, sizeof(*desired),
                                                     LNV_ALIGNOF(LnvLayoutInstNode_ *));
    is_reused = (uint8_t *)lnv_alloc(inst->alloc, (size_t)count, 1u);
    if (desired == NULL || is_reused == NULL) {
        if (old_order != NULL) lnv_free(inst->alloc, old_order, (size_t)old_cnt * sizeof(*old_order),
                                        LNV_ALIGNOF(LnvLayoutInstNode_ *));
        if (desired != NULL) lnv_free(inst->alloc, desired, (size_t)count * sizeof(*desired),
                                      LNV_ALIGNOF(LnvLayoutInstNode_ *));
        if (is_reused != NULL) lnv_free(inst->alloc, is_reused, (size_t)count, 1u);
        r = LNV_ERR_OUT_OF_MEMORY;
        goto out;
    }
    memset(desired, 0, (size_t)count * sizeof(*desired));
    memset(is_reused, 0, (size_t)count);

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

        /* Keyed rows reuse across index changes (KI-1325); unkeyed rows require matching index and prefix. */
        for (c = rep->first_child; c != NULL; c = c->next_sibling) {
            if (c->stable_key != NULL && strcmp(c->stable_key, key_buf) == 0 &&
                (has_key || (c->repeat_index == (int32_t)i && c->repeat_prefix != NULL &&
                             strcmp(c->repeat_prefix, item_prefix) == 0))) {
                found = c;
                break;
            }
        }
        if (found != NULL) {
            inst_unlink_child_(found);
            desired[i] = found;
            is_reused[i] = 1u;
        } else {
            InstScope_ sc;
            if (parent_is_single && !old_detached) {
                /* Only one child fits. The new one is made in its place, where it finds the theme of the subtree; the old
                 * one waits outside and comes back if that fails. */
                uint32_t j;
                for (j = 0u; j < old_cnt; ++j) inst_detach_ui_nodes_(inst->ui, old_order[j], parent_ui);
                old_detached = true;
            }
            inst_scope_from_node_(&sc, rep, 1u);
            sc.repeat_prefix = item_prefix;
            sc.repeat_index = (int32_t)i;
            sc.id_override = NULL;
            r = inst_build_node_(inst, rep->source_doc, sn->first_child_idx, parent_ui, end_before_ui,
                                 &sc, key_buf, false, &desired[i], NULL);
            if (r != LNV_OK) goto undo;
        }
    }

    if (old_detached) {
        /* A row that stays and a new one do not both fit. */
        uint32_t live_ui = 0u, j;
        for (j = 0u; j < count; ++j) live_ui += inst_count_live_ui_nodes_(desired[j]);
        if (live_ui > 1u) {
            r = LNV_ERR_INVALID_ARGUMENT;
            goto undo;
        }
    }

    /* Prepare retargeting for moved keyed rows; on OOM fall back to rebuilding that row, else roll back whole list. */
    for (i = 0u; i < count; ++i) {
        char item_prefix[LNVL_BIND_MAX_PATH_BYTES + 16u];
        int sn_pref;
        if (!is_reused[i]) continue;
        sn_pref = snprintf(item_prefix, sizeof(item_prefix), "%s[%u]", items_path, (unsigned)i);
        if (sn_pref < 0 || (size_t)sn_pref > LNVL_BIND_MAX_PATH_BYTES || (size_t)sn_pref >= sizeof(item_prefix)) {
            r = LNV_ERR_LIMIT_EXCEEDED;
            i = count;
            goto undo;
        }
        if (desired[i]->repeat_index == (int32_t)i && desired[i]->repeat_prefix != NULL &&
            strcmp(desired[i]->repeat_prefix, item_prefix) == 0) {
            continue;
        }
        {
            uint32_t nmark = plan.node_count;
            uint32_t smark = plan.slot_count;
            r = retarget_prepare_item_(inst, desired[i], item_prefix, (int32_t)i, &plan);
            if (r != LNV_OK) {
                LnvLayoutInstNode_ *stale = desired[i];
                LnvLayoutInstNode_ *rebuilt = NULL;
                InstScope_ sc;
                retarget_plan_rollback_(inst->alloc, &plan, nmark, smark);
                if (parent_is_single && !old_detached) {
                    uint32_t j;
                    for (j = 0u; j < old_cnt; ++j) inst_detach_ui_nodes_(inst->ui, old_order[j], parent_ui);
                    old_detached = true;
                }
                inst_scope_from_node_(&sc, rep, 1u);
                sc.repeat_prefix = item_prefix;
                sc.repeat_index = (int32_t)i;
                sc.id_override = NULL;
                r = inst_build_node_(inst, rep->source_doc, sn->first_child_idx, parent_ui, end_before_ui,
                                     &sc, stale->stable_key, false, &rebuilt, NULL);
                if (r != LNV_OK) {
                    i = count;
                    goto undo;
                }
                /* Put the untouched old row back on rep so commit destroys it (or undo restores old_order). */
                inst_link_child_(rep, stale, NULL);
                desired[i] = rebuilt;
                is_reused[i] = 0u;
            }
        }
    }

    r = retarget_plan_commit_subs_(inst, &plan);

    /* Destroy any leftover unmatched old items. */
    while (rep->first_child != NULL) {
        LnvLayoutInstNode_ *c = rep->first_child;
        inst_unlink_child_(c);
        inst_node_destroy_(inst, c, true);
    }

    /* Re-link desired items in exact order and ensure ALL UI child nodes match (44-D). */
    for (i = 0u; i < count; ++i) {
        inst_link_child_(rep, desired[i], NULL);
        inst_move_all_live_ui_nodes_(inst->ui, desired[i], parent_ui, end_before_ui);
    }

    if (old_order != NULL) {
        lnv_free(inst->alloc, old_order, (size_t)old_cnt * sizeof(*old_order), LNV_ALIGNOF(LnvLayoutInstNode_ *));
    }
    lnv_free(inst->alloc, is_reused, (size_t)count, 1u);
    lnv_free(inst->alloc, desired, (size_t)count * sizeof(*desired), LNV_ALIGNOF(LnvLayoutInstNode_ *));

    retarget_plan_notify_(inst, &plan);
    retarget_plan_free_arrays_(inst->alloc, &plan);
    return r;
undo:
    retarget_plan_rollback_(inst->alloc, &plan, 0u, 0u);
    retarget_plan_free_arrays_(inst->alloc, &plan);
    /* Restore exact original instance child order; destroy only newly built items (44-L). */
    while (i-- > 0u) {
        if (desired[i] != NULL && !is_reused[i]) inst_node_destroy_(inst, desired[i], true);
    }
    while (rep->first_child != NULL) inst_unlink_child_(rep->first_child);
    for (i = 0u; i < old_cnt; ++i) {
        inst_link_child_(rep, old_order[i], NULL);
        if (old_detached) inst_move_all_live_ui_nodes_(inst->ui, old_order[i], parent_ui, end_before_ui);
    }
    if (old_order != NULL) {
        lnv_free(inst->alloc, old_order, (size_t)old_cnt * sizeof(*old_order), LNV_ALIGNOF(LnvLayoutInstNode_ *));
    }
    lnv_free(inst->alloc, is_reused, (size_t)count, 1u);
    lnv_free(inst->alloc, desired, (size_t)count * sizeof(*desired), LNV_ALIGNOF(LnvLayoutInstNode_ *));
out:
    return r;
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

/* Non-recursive leaf helpers keep the recursive stack frame small under 256-deep nesting & ASan. */
static LnvResult eval_when_initial_(LnvLayoutInstance *inst, const LnvLayoutDoc *doc,
                                    const LnvlSemaNode *sn, const InstScope_ *scope, LnvNode parent_ui, bool *out)
{
    return eval_when_expr_or_param_(inst, doc, sn, scope->repeat_prefix, scope->repeat_index,
                                    scope->param_frame, scope->param_vals, scope->param_raw_val_idxs,
                                    scope->param_count, parent_ui, out);
}

static LnvResult inst_build_when_node_(LnvLayoutInstance *inst, const LnvLayoutDoc *doc, uint32_t sema_idx,
                                       LnvNode parent_ui, LnvNode before_ui, const InstScope_ *scope,
                                       const char *stable_key_override,
                                       LnvLayoutInstNode_ **out_node, LnvLayoutPatchStats *stats)
{
    const LnvlSemaNode *sn = &doc->sema->nodes[sema_idx];
    LnvLayoutInstNode_ *in = NULL;
    bool active = false;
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
    r = inst_node_save_scope_(inst->alloc, in, scope, true);
    if (r != LNV_OK) { inst_node_destroy_(inst, in, false); return r; }
    if (scope->repeat_prefix != NULL) {
        in->repeat_prefix = rt_strdup_(inst->alloc, scope->repeat_prefix, strlen(scope->repeat_prefix));
        if (in->repeat_prefix == NULL) { inst_node_destroy_(inst, in, false); return LNV_ERR_OUT_OF_MEMORY; }
    }
    if (stable_key_override != NULL) {
        in->stable_key = rt_strdup_(inst->alloc, stable_key_override, strlen(stable_key_override));
        if (in->stable_key == NULL) { inst_node_destroy_(inst, in, false); return LNV_ERR_OUT_OF_MEMORY; }
    }
    if (sn->when_is_bind && sn->when_val_or_bcod < doc->sema->bcod_count) {
        LnvLayoutBindSlot_ *slot = NULL;
        r = bind_slot_alloc_(inst, in, &slot);
        if (r != LNV_OK) { inst_node_destroy_(inst, in, false); return r; }
        slot->kind = LNV_LAYOUT_BIND_KIND_WHEN;
        slot->doc = doc;
        slot->bcod_or_val_idx = sn->when_val_or_bcod;
        r = bind_slot_populate_deps_(inst, slot, doc, &doc->sema->bcods[sn->when_val_or_bcod],
                                     scope->repeat_prefix, scope->param_frame);
        if (r != LNV_OK) { inst_node_destroy_(inst, in, false); return r; }
        r = bind_slot_sub_model_(inst, slot);
        if (r != LNV_OK) { inst_node_destroy_(inst, in, false); return r; }
    } else if (!sn->when_is_bind && sn->when_val_or_bcod < doc->sema->val_count) {
        const LnvlSemaVal *wsv = &doc->sema->vals[sn->when_val_or_bcod];
        if (wsv->kind == LNVL_VALP_PARAM && param_slot_is_dynamic_(scope->param_frame, wsv->u.param_slot)) {
            LnvLayoutBindSlot_ *slot = NULL;
            LnvLayoutDepCollector_ col;
            r = bind_slot_alloc_(inst, in, &slot);
            if (r != LNV_OK) { inst_node_destroy_(inst, in, false); return r; }
            slot->kind = LNV_LAYOUT_BIND_KIND_WHEN;
            slot->is_param_direct = 1u;
            slot->param_slot = wsv->u.param_slot;
            slot->doc = doc;
            memset(&col, 0, sizeof(col));
            r = dep_col_param_(inst, &col, scope->param_frame, wsv->u.param_slot);
            if (r == LNV_OK) r = dep_col_commit_to_slot_(inst, &col, slot);
            dep_col_free_(inst->alloc, &col);
            if (r != LNV_OK) { inst_node_destroy_(inst, in, false); return r; }
            r = bind_slot_sub_model_(inst, slot);
            if (r != LNV_OK) { inst_node_destroy_(inst, in, false); return r; }
        }
    }
    r = eval_when_initial_(inst, doc, sn, scope, parent_ui, &active);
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
    const LnvlSemaBcod *ibc;
    const char *raw_items;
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
    r = inst_node_save_scope_(inst->alloc, in, scope, true);
    if (r != LNV_OK) { inst_node_destroy_(inst, in, false); return r; }
    if (sn->first_child_idx == UINT32_MAX || sn->first_child_idx >= doc->sema->node_count) {
        inst_node_destroy_(inst, in, false);
        return LNV_ERR_INVALID_DATA;
    }
    if (scope->repeat_prefix != NULL) {
        in->repeat_prefix = rt_strdup_(inst->alloc, scope->repeat_prefix, strlen(scope->repeat_prefix));
        if (in->repeat_prefix == NULL) { inst_node_destroy_(inst, in, false); return LNV_ERR_OUT_OF_MEMORY; }
    }
    if (stable_key_override != NULL) {
        in->stable_key = rt_strdup_(inst->alloc, stable_key_override, strlen(stable_key_override));
        if (in->stable_key == NULL) { inst_node_destroy_(inst, in, false); return LNV_ERR_OUT_OF_MEMORY; }
    }
    if (sn->repeat_items_bcod >= doc->sema->bcod_count) {
        inst_node_destroy_(inst, in, false);
        return LNV_ERR_INVALID_DATA;
    }
    ibc = &doc->sema->bcods[sn->repeat_items_bcod];
    if (ibc->dep_count == 0u) {
        inst_node_destroy_(inst, in, false);
        return LNV_ERR_INVALID_DATA;
    }
    raw_items = rt_doc_str_(doc, doc->sema->u32_pool[ibc->dep_start]);
    r = rt_resolve_dep_path_(inst->alloc, raw_items, scope->repeat_prefix, &in->repeat_items_path);
    if (r != LNV_OK) { inst_node_destroy_(inst, in, false); return r; }

    /* Subscribe to both `<items_path>` and `<items_path>.count` (RFC-0015 §2.6). */
    r = bind_slot_alloc_(inst, in, &slot);
    if (r != LNV_OK) { inst_node_destroy_(inst, in, false); return r; }
    slot->kind = LNV_LAYOUT_BIND_KIND_REPEAT;
    slot->doc = doc;
    slot->bcod_or_val_idx = sn->repeat_items_bcod;
    slot->dep_paths = (char **)lnv_alloc(inst->alloc, 2u * sizeof(char *), LNV_ALIGNOF(char *));
    slot->dep_tokens = (uint64_t *)lnv_alloc(inst->alloc, 2u * sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    if (slot->dep_paths == NULL || slot->dep_tokens == NULL) {
        if (slot->dep_paths != NULL) {
            lnv_free(inst->alloc, slot->dep_paths, 2u * sizeof(char *), LNV_ALIGNOF(char *));
        }
        if (slot->dep_tokens != NULL) {
            lnv_free(inst->alloc, slot->dep_tokens, 2u * sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
        }
        slot->dep_paths = NULL;
        slot->dep_tokens = NULL;
        inst_node_destroy_(inst, in, false);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memset(slot->dep_paths, 0, 2u * sizeof(char *));
    memset(slot->dep_tokens, 0, 2u * sizeof(uint64_t));
    slot->dep_count = 2u;
    slot->dep_paths[0] = rt_strdup_(inst->alloc, in->repeat_items_path, strlen(in->repeat_items_path));
    {
        char cpath[LNVL_BIND_MAX_PATH_BYTES + 8u];
        int sn_cp = snprintf(cpath, sizeof(cpath), "%s.count", in->repeat_items_path);
        if (sn_cp < 0 || (size_t)sn_cp > LNVL_BIND_MAX_PATH_BYTES || (size_t)sn_cp >= sizeof(cpath)) {
            inst_node_destroy_(inst, in, false);
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        slot->dep_paths[1] = rt_strdup_(inst->alloc, cpath, (size_t)sn_cp);
    }
    if (slot->dep_paths[0] == NULL || slot->dep_paths[1] == NULL) {
        inst_node_destroy_(inst, in, false);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    r = bind_slot_sub_model_(inst, slot);
    if (r != LNV_OK) { inst_node_destroy_(inst, in, false); return r; }

    {
        const char *items_path = in->repeat_items_path;
        const char *key_field = (sn->repeat_key_str != 0u) ? rt_doc_str_(doc, sn->repeat_key_str) : NULL;
        uint32_t count = 0u, i;
        if (inst->model != NULL && inst->model->vtbl != NULL && inst->model->vtbl->get != NULL) {
            LnvValue cv;
            memset(&cv, 0, sizeof(cv));
            r = inst->model->vtbl->get(inst->model, slot->dep_paths[1], &cv);
            if (inst->destroying || inst->destroy_pending || r == LNV_ERR_OUT_OF_MEMORY) {
                inst_node_destroy_(inst, in, false);
                return r == LNV_ERR_OUT_OF_MEMORY ? r : LNV_ERR_PRECONDITION;
            }
            if (r == LNV_OK) {
                if (cv.type == LNV_VALUE_INT32) {
                    if (cv.u.i > (int32_t)LNV_LAYOUT_MAX_REPEAT_ITEMS) count = LNV_LAYOUT_MAX_REPEAT_ITEMS;
                    else if (cv.u.i > 0) count = (uint32_t)cv.u.i;
                } else if (cv.type == LNV_VALUE_FLOAT && isfinite(cv.u.f)) {
                    if (cv.u.f > (float)LNV_LAYOUT_MAX_REPEAT_ITEMS) count = LNV_LAYOUT_MAX_REPEAT_ITEMS;
                    else if (cv.u.f >= 1.0f) count = (uint32_t)cv.u.f;
                }
            }
        }
        for (i = 0u; i < count; ++i) {
            char item_prefix[LNVL_BIND_MAX_PATH_BYTES + 16u];
            char key_buf[160];
            InstScope_ isc;
            LnvLayoutInstNode_ *item_node = NULL;
            int sn_pref = snprintf(item_prefix, sizeof(item_prefix), "%s[%u]", items_path, (unsigned)i);
            if (sn_pref < 0 || (size_t)sn_pref > LNVL_BIND_MAX_PATH_BYTES ||
                (size_t)sn_pref >= sizeof(item_prefix)) {
                inst_node_destroy_(inst, in, true);
                return LNV_ERR_LIMIT_EXCEEDED;
            }
            r = repeat_fetch_item_key_(inst, item_prefix, key_field, i, key_buf);
            if (r != LNV_OK) { inst_node_destroy_(inst, in, true); return r; }
            inst_scope_from_outer_(&isc, scope, 1u);
            isc.repeat_prefix = item_prefix;
            isc.repeat_index = (int32_t)i;
            r = inst_build_node_(inst, doc, sn->first_child_idx, parent_ui, before_ui, &isc,
                                 key_buf, false, &item_node, stats);
            if (r != LNV_OK) { inst_node_destroy_(inst, in, true); return r; }
            inst_link_child_(in, item_node, NULL);
        }
    }
    *out_node = in;
    return LNV_OK;
}

static const LnvlSemaPropAssign *comp_find_param_assign_(const LnvLayoutDoc *doc, const LnvlSemaNode *sn,
                                                         const LnvlSemaCompParam *cp)
{
    const char *pname = rt_doc_str_(doc, cp->name_str);
    uint32_t j;
    for (j = 0u; j < sn->prop_count; ++j) {
        const LnvlSemaPropAssign *pa = &doc->sema->prop_assigns[sn->prop_start + j];
        if (strcmp(rt_doc_str_(doc, doc->sema->syms[pa->sym_prop].name_str), pname) == 0) {
            return pa;
        }
    }
    return NULL;
}

/* The value of a parameter in a reference to the component: what the reference says, or the default. UINT32_MAX: none. */
static uint32_t comp_param_val_idx_(const LnvLayoutDoc *doc, const LnvlSemaNode *sn, const LnvlSemaCompParam *cp)
{
    const LnvlSemaPropAssign *pa = comp_find_param_assign_(doc, sn, cp);
    if (pa != NULL && !pa->is_bind) {
        return pa->val_or_bcod < doc->sema->val_count ? pa->val_or_bcod : UINT32_MAX;
    }
    return cp->has_default && cp->default_val_idx < doc->sema->val_count ? cp->default_val_idx : UINT32_MAX;
}

/* Build a component parameter frame (allocates `binds` ONLY when at least one param is dynamic; 0 extra allocs otherwise). */
static LnvResult comp_build_param_frame_(LnvLayoutInstance *inst, const LnvLayoutDoc *doc, uint32_t sema_idx,
                                         const LnvlSemaComp *comp, LnvNode parent_ui, const InstScope_ *scope,
                                         LnvLayoutParamFrame_ **out_frame)
{
    const LnvlSemaDoc *sd = doc->sema;
    const LnvlSemaNode *sn = &sd->nodes[sema_idx];
    LnvValue *pvals = NULL;
    uint32_t *praw_idxs = NULL;
    char **pstrs = NULL;
    LnvGradientStop **pstops = NULL;
    LnvGridTrack **ptracks = NULL;
    LnvLayoutParamBind_ *pbinds = NULL;
    LnvLayoutParamFrame_ *frame = NULL;
    uint64_t onetime_fb_mask = 0u;
    bool any_dynamic = false;
    LnvResult fail_r = LNV_ERR_OUT_OF_MEMORY;
    uint32_t i;

    *out_frame = NULL;
    if (comp->param_count == 0u) return LNV_OK;

    /* Detect whether any parameter needs reactive tracking before allocating `binds`. */
    for (i = 0u; i < comp->param_count; ++i) {
        const LnvlSemaCompParam *cp = &sd->comp_params[comp->param_start + i];
        const LnvlSemaPropAssign *pa = comp_find_param_assign_(doc, sn, cp);
        if (pa == NULL) continue;
        if (pa->is_bind) {
            if (pa->val_or_bcod < sd->bcod_count && sd->bcods[pa->val_or_bcod].mode != LNVL_BIND_MODE_ONETIME) {
                any_dynamic = true;
                break;
            }
        } else if (pa->val_or_bcod < sd->val_count) {
            const LnvlSemaVal *sv = &sd->vals[pa->val_or_bcod];
            if ((sv->kind == LNVL_VALP_PARAM && param_slot_is_dynamic_(scope->param_frame, sv->u.param_slot)) ||
                (sv->kind == LNVL_VALP_TR && tr_val_is_dynamic_(sd, sv, scope->param_frame))) {
                any_dynamic = true;
                break;
            }
        }
    }

    pvals = (LnvValue *)lnv_alloc_array(inst->alloc, comp->param_count, sizeof(LnvValue), LNV_ALIGNOF(LnvValue));
    praw_idxs = (uint32_t *)lnv_alloc_array(inst->alloc, comp->param_count, sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    pstrs = (char **)lnv_alloc_array(inst->alloc, comp->param_count, sizeof(char *), LNV_ALIGNOF(char *));
    pstops = (LnvGradientStop **)lnv_alloc_array(inst->alloc, comp->param_count, sizeof(LnvGradientStop *),
                                                 LNV_ALIGNOF(LnvGradientStop *));
    ptracks = (LnvGridTrack **)lnv_alloc_array(inst->alloc, comp->param_count, sizeof(LnvGridTrack *),
                                               LNV_ALIGNOF(LnvGridTrack *));
    if (any_dynamic) {
        pbinds = (LnvLayoutParamBind_ *)lnv_alloc_array(inst->alloc, comp->param_count, sizeof(LnvLayoutParamBind_),
                                                        LNV_ALIGNOF(LnvLayoutParamBind_));
    }
    if (pvals != NULL) memset(pvals, 0, (size_t)comp->param_count * sizeof(LnvValue));
    if (pstrs != NULL) memset(pstrs, 0, (size_t)comp->param_count * sizeof(char *));
    if (pstops != NULL) memset(pstops, 0, (size_t)comp->param_count * sizeof(LnvGradientStop *));
    if (ptracks != NULL) memset(ptracks, 0, (size_t)comp->param_count * sizeof(LnvGridTrack *));
    if (pbinds != NULL) memset(pbinds, 0, (size_t)comp->param_count * sizeof(LnvLayoutParamBind_));
    if (pvals == NULL || praw_idxs == NULL || pstrs == NULL || pstops == NULL || ptracks == NULL ||
        (any_dynamic && pbinds == NULL)) {
        inst_free_param_arrays_(inst->alloc, pvals, praw_idxs, pstrs, pstops, ptracks, comp->param_count);
        if (pbinds != NULL) {
            lnv_free(inst->alloc, pbinds, (size_t)comp->param_count * sizeof(LnvLayoutParamBind_),
                     LNV_ALIGNOF(LnvLayoutParamBind_));
        }
        return LNV_ERR_OUT_OF_MEMORY;
    }
    for (i = 0u; i < comp->param_count; ++i) praw_idxs[i] = UINT32_MAX;

    for (i = 0u; i < comp->param_count; ++i) {
        const LnvlSemaCompParam *cp = &sd->comp_params[comp->param_start + i];
        const LnvlSemaPropAssign *pa = comp_find_param_assign_(doc, sn, cp);
        uint32_t def_idx = (cp->has_default && cp->default_val_idx < sd->val_count) ? cp->default_val_idx : UINT32_MAX;
        uint32_t chosen_val = UINT32_MAX;

        if (pa != NULL && pa->is_bind && pa->val_or_bcod < sd->bcod_count) {
            const LnvlSemaBcod *bc = &sd->bcods[pa->val_or_bcod];
            if (bc->mode != LNVL_BIND_MODE_ONETIME) {
                pbinds[i].kind = LNV_PARAM_BIND_BCOD_;
                pbinds[i].vtype = cp->vtype;
                pbinds[i].bcod_or_val = pa->val_or_bcod;
                pbinds[i].default_val = def_idx;
                continue;
            }
            /* mode = "onetime": evaluate once now in caller scope; fall back to fallback / default. */
            {
                ParamEvalCtx_ ec;
                LnvLayoutVmEvalEnv_ env;
                LnvLayoutVmExecState_ exec = { 0u, 0u };
                LnvLayoutBVal_ bv;
                LnvValueType req_t = (LnvValueType)cp->vtype;
                LnvResult er;
                bool ok = false;
                memset(&ec, 0, sizeof(ec));
                ec.inst = inst;
                ec.model = inst->model;
                ec.ui_node = parent_ui;
                init_vm_env_(&env, &ec, sd, scope->repeat_prefix, scope->repeat_index,
                             scope->param_frame, scope->param_vals, scope->param_count);
                inst->eval_depth++;
                er = lnv_layout_vm_eval_ex_(&inst->vm, &env, bc, &exec, &bv);
                inst->eval_depth--;
                if (inst->destroying || inst->destroy_pending) { fail_r = LNV_ERR_PRECONDITION; goto fail_params; }
                if (er == LNV_ERR_OUT_OF_MEMORY) { fail_r = er; goto fail_params; }
                if (er == LNV_OK && bv.kind != LNV_BVAL_NULL_) {
                    LnvValueType ct = (req_t == LNV_VALUE_ENUM || req_t == LNV_VALUE_FLAGS) ? LNV_VALUE_STRING : req_t;
                    if (ct == LNV_VALUE_NONE) ct = LNV_VALUE_STRING;
                    er = lnv_layout_bval_to_ui_(&inst->vm, &bv, ct, NULL, &pvals[i]);
                    if (er == LNV_ERR_OUT_OF_MEMORY) { fail_r = er; goto fail_params; }
                    if (er == LNV_OK) ok = true;
                }
                if (!ok) {
                    if (er != LNV_OK && er != LNV_ERR_NOT_FOUND && !ec.had_eval_err && inst->on_eval_error != NULL) {
                        char pmsg[224];
                        (void)snprintf(pmsg, sizeof(pmsg), "param '%s': %s", rt_doc_str_(doc, cp->name_str),
                                       inst->vm.err_msg[0] != '\0' ? inst->vm.err_msg : "evaluation failed");
                        inst->on_eval_error(inst->eval_error_user, parent_ui, 0u, er, pmsg);
                    }
                    if (i < 64u) onetime_fb_mask |= ((uint64_t)1u << i);
                    chosen_val = (bc->has_fallback && bc->fallback_val_idx < sd->val_count)
                                     ? bc->fallback_val_idx
                                     : def_idx;
                }
            }
        } else if (pa != NULL && !pa->is_bind && pa->val_or_bcod < sd->val_count) {
            const LnvlSemaVal *sv = &sd->vals[pa->val_or_bcod];
            if (sv->kind == LNVL_VALP_PARAM && param_slot_is_dynamic_(scope->param_frame, sv->u.param_slot)) {
                pbinds[i].kind = LNV_PARAM_BIND_FORWARD_;
                pbinds[i].vtype = cp->vtype;
                pbinds[i].outer_slot = sv->u.param_slot;
                pbinds[i].default_val = def_idx;
                continue;
            }
            if (sv->kind == LNVL_VALP_TR && tr_val_is_dynamic_(sd, sv, scope->param_frame)) {
                pbinds[i].kind = LNV_PARAM_BIND_TR_;
                pbinds[i].vtype = cp->vtype;
                pbinds[i].bcod_or_val = pa->val_or_bcod;
                pbinds[i].default_val = def_idx;
                continue;
            }
            chosen_val = pa->val_or_bcod;
        } else {
            chosen_val = def_idx;
        }

        if (chosen_val != UINT32_MAX) {
            const LnvlSemaVal *sv = &sd->vals[chosen_val];
            if (sv->kind == LNVL_VALP_ENUM || sv->kind == LNVL_VALP_FLAGS) {
                pvals[i].type = LNV_VALUE_NONE;
                praw_idxs[i] = chosen_val;
            } else if (sv->kind == LNVL_VALP_THEME_TOKEN &&
                       (cp->vtype == LNVL_VTYPE_SHADOWS || cp->vtype == LNVL_VTYPE_FILTERS)) {
                pvals[i].type = LNV_VALUE_NONE;
                praw_idxs[i] = chosen_val;
            } else if (sv->kind == LNVL_VALP_PARAM && param_slot_is_dynamic_(scope->param_frame, sv->u.param_slot)) {
                /* Dynamic param inside a onetime fallback: evaluate once now. */
                ParamEvalCtx_ ec;
                LnvLayoutVmExecState_ exec = { 0u, 0u };
                LnvResult er;
                memset(&ec, 0, sizeof(ec));
                ec.inst = inst;
                ec.model = inst->model;
                ec.ui_node = parent_ui;
                inst->eval_depth++;
                er = eval_param_slot_(&ec, scope->param_frame, sv->u.param_slot, (LnvValueType)cp->vtype,
                                      NULL, &exec, &pvals[i], NULL);
                inst->eval_depth--;
                if (inst->destroying || inst->destroy_pending) { fail_r = LNV_ERR_PRECONDITION; goto fail_params; }
                if (er == LNV_ERR_OUT_OF_MEMORY) { fail_r = er; goto fail_params; }
            } else if (sv->kind == LNVL_VALP_PARAM && scope->param_raw_val_idxs != NULL &&
                       sv->u.param_slot < scope->param_count &&
                       scope->param_raw_val_idxs[sv->u.param_slot] != UINT32_MAX) {
                pvals[i].type = LNV_VALUE_NONE;
                praw_idxs[i] = scope->param_raw_val_idxs[sv->u.param_slot];
            } else {
                LnvResult er;
                inst->eval_depth++;
                er = lnv_layout_sema_val_to_ui_ex_(sd, sv, (LnvValueType)cp->vtype,
                                                   NULL, inst->ui, parent_ui,
                                                   lnv_ui_effective_theme_(inst->ui, parent_ui),
                                                   &inst->hooks, scope->param_vals, scope->param_raw_doc,
                                                   scope->param_raw_val_idxs, scope->param_count,
                                                   inst->stop_scratch, LNVL_SEMA_MAX_GRAD_STOPS,
                                                   inst->track_scratch, LNVL_SEMA_MAX_TRACKS,
                                                   &inst->tr_scratch, &pvals[i]);
                inst->eval_depth--;
                if (inst->destroying || inst->destroy_pending) { fail_r = LNV_ERR_PRECONDITION; goto fail_params; }
                if (er != LNV_OK && er != LNV_ERR_NOT_FOUND) { fail_r = er; goto fail_params; }
            }
        }

        if (pvals[i].type == LNV_VALUE_STRING) {
            if (pvals[i].u.str.ptr != NULL &&
                memchr(pvals[i].u.str.ptr, '\0', pvals[i].u.str.len) != NULL) {
                fail_r = LNV_ERR_INVALID_DATA;
                goto fail_params;
            }
            pstrs[i] = rt_strdup_(inst->alloc, pvals[i].u.str.ptr, pvals[i].u.str.len);
            if (pstrs[i] == NULL) { fail_r = LNV_ERR_OUT_OF_MEMORY; goto fail_params; }
            pvals[i].u.str.ptr = pstrs[i];
        } else if (pvals[i].type == LNV_VALUE_BRUSH && pvals[i].u.brush.stop_count > 0u &&
                   pvals[i].u.brush.stops != NULL) {
            size_t sb = (size_t)pvals[i].u.brush.stop_count * sizeof(LnvGradientStop);
            pstops[i] = (LnvGradientStop *)lnv_alloc(inst->alloc, sb, LNV_ALIGNOF(LnvGradientStop));
            if (pstops[i] == NULL) {
                fail_r = LNV_ERR_OUT_OF_MEMORY;
                pvals[i].u.brush.stops = NULL;
                pvals[i].u.brush.stop_count = 0u;
                goto fail_params;
            }
            memcpy(pstops[i], pvals[i].u.brush.stops, sb);
            pvals[i].u.brush.stops = pstops[i];
        } else if (pvals[i].type == LNV_VALUE_TRACKS && pvals[i].u.tracks.count > 0u &&
                   pvals[i].u.tracks.items != NULL) {
            size_t tb = (size_t)pvals[i].u.tracks.count * sizeof(LnvGridTrack);
            ptracks[i] = (LnvGridTrack *)lnv_alloc(inst->alloc, tb, LNV_ALIGNOF(LnvGridTrack));
            if (ptracks[i] == NULL) {
                fail_r = LNV_ERR_OUT_OF_MEMORY;
                pvals[i].u.tracks.items = NULL;
                pvals[i].u.tracks.count = 0u;
                goto fail_params;
            }
            memcpy(ptracks[i], pvals[i].u.tracks.items, tb);
            pvals[i].u.tracks.items = ptracks[i];
        }
        continue;
    fail_params:
        inst_free_param_arrays_(inst->alloc, pvals, praw_idxs, pstrs, pstops, ptracks, comp->param_count);
        if (pbinds != NULL) {
            lnv_free(inst->alloc, pbinds, (size_t)comp->param_count * sizeof(LnvLayoutParamBind_),
                     LNV_ALIGNOF(LnvLayoutParamBind_));
        }
        return fail_r;
    }

    frame = (LnvLayoutParamFrame_ *)lnv_alloc(inst->alloc, sizeof(*frame), LNV_ALIGNOF(LnvLayoutParamFrame_));
    if (frame == NULL) {
        inst_free_param_arrays_(inst->alloc, pvals, praw_idxs, pstrs, pstops, ptracks, comp->param_count);
        if (pbinds != NULL) {
            lnv_free(inst->alloc, pbinds, (size_t)comp->param_count * sizeof(LnvLayoutParamBind_),
                     LNV_ALIGNOF(LnvLayoutParamBind_));
        }
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memset(frame, 0, sizeof(*frame));
    frame->vals = pvals;
    frame->raw_doc = sd;
    frame->raw_val_idxs = praw_idxs;
    frame->strs = pstrs;
    frame->stops = pstops;
    frame->tracks = ptracks;
    frame->binds = pbinds;
    frame->count = comp->param_count;
    frame->onetime_fb_mask = onetime_fb_mask;
    frame->doc = doc;
    frame->comp_node = sema_idx;
    frame->outer_vals = scope->param_vals;
    frame->outer_count = scope->param_count;
    frame->outer_frame = scope->param_frame;
    frame->build_repeat_prefix = scope->repeat_prefix;
    frame->build_repeat_index = scope->repeat_index;
    *out_frame = frame;
    return LNV_OK;
}

static LnvResult inst_build_comp_ref_node_(LnvLayoutInstance *inst, const LnvLayoutDoc *doc, uint32_t sema_idx,
                                           LnvNode parent_ui, LnvNode before_ui, const InstScope_ *scope,
                                           const char *stable_key_override,
                                           LnvLayoutInstNode_ **out_node, LnvLayoutPatchStats *stats)
{
    const LnvlSemaNode *sn = &doc->sema->nodes[sema_idx];
    const LnvlSemaComp *comp;
    LnvLayoutParamFrame_ *frame = NULL;
    LnvLayoutInstNode_ *in = NULL;
    InstScope_ csc;
    LnvResult r;

    if (sn->sym_widget >= doc->sema->comp_count) return LNV_ERR_INVALID_DATA;
    comp = &doc->sema->comps[sn->sym_widget];
    if (comp->template_root_node >= doc->sema->node_count) return LNV_ERR_INVALID_DATA;
    r = comp_build_param_frame_(inst, doc, sema_idx, comp, parent_ui, scope, &frame);
    if (r != LNV_OK) return r;

    {
        LnvLayoutCallerFrame_ cframe;
        memset(&cframe, 0, sizeof(cframe));
        cframe.doc = doc;
        cframe.comp_node = sema_idx;
        cframe.target_comp = sn->sym_widget;
        cframe.param_vals = scope->param_vals;
        cframe.param_raw_doc = scope->param_raw_doc;
        cframe.param_raw_val_idxs = scope->param_raw_val_idxs;
        cframe.param_count = scope->param_count;
        cframe.param_frame = scope->param_frame;
        cframe.repeat_prefix = scope->repeat_prefix;
        cframe.repeat_index = scope->repeat_index;
        cframe.parent = scope->caller;

        inst_scope_from_outer_(&csc, scope, 1u);
        csc.param_vals = (frame != NULL) ? frame->vals : NULL;
        csc.param_raw_doc = (frame != NULL) ? doc->sema : NULL;
        csc.param_raw_val_idxs = (frame != NULL) ? frame->raw_val_idxs : NULL;
        csc.param_count = (frame != NULL) ? comp->param_count : 0u;
        csc.param_frame = frame;
        csc.caller = &cframe;
        csc.id_override = (sn->id_str != 0u) ? rt_doc_str_(doc, sn->id_str) : scope->id_override;
        r = inst_build_node_(inst, doc, comp->template_root_node, parent_ui, before_ui, &csc,
                             stable_key_override, false, &in, stats);
    }
    if (r != LNV_OK) {
        inst_free_param_frame_list_(inst->alloc, frame);
        return r;
    }
    if (in->comp_chain_depth < 255u) in->comp_chain_depth++;
    /* Append param frame to tail so nested component roots preserve innermost frame at head
       while keeping outer frames alive for slot children and leak-free teardown. */
    if (frame != NULL) {
        LnvLayoutParamFrame_ **tail = &in->param_frames;
        frame->owner_node = in;
        frame->build_repeat_prefix = NULL;
        while (*tail != NULL) tail = &(*tail)->next;
        *tail = frame;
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

/* Expand a Component Slot (default or named), recursively forwarding outer Slots while preserving caller scopes (KI-1310). */
static LnvResult inst_expand_slot_children_(LnvLayoutInstance *inst, LnvNode parent_ui, LnvLayoutInstNode_ *parent_in,
                                            const LnvLayoutCallerFrame_ *caller, const char *slot_name,
                                            uint32_t depth, LnvLayoutPatchStats *stats)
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
    sub_scope.param_vals = caller->param_vals;
    sub_scope.param_raw_doc = caller->param_raw_doc;
    sub_scope.param_raw_val_idxs = caller->param_raw_val_idxs;
    sub_scope.param_count = caller->param_count;
    sub_scope.param_frame = caller->param_frame;
    sub_scope.caller = caller->parent;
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
                r = inst_expand_slot_children_(inst, parent_ui, parent_in, caller->parent, sc_slot, depth + 1u, stats);
                if (r != LNV_OK) return r;
            }
            continue;
        }
        if (slot_name != NULL) {
            if (sc_slot == NULL || strcmp(sc_slot, slot_name) != 0) continue;
        } else {
            if (sc_slot != NULL) continue;
        }
        {
            uint32_t nth = count_prior_same_kind_(caller->doc->sema, caller->comp_node, sc_idx);
            char *ckey = compute_child_stable_key_(inst->alloc, caller->doc, sc_idx, nth);
            LnvLayoutInstNode_ *cinst = NULL;
            if (ckey == NULL) return LNV_ERR_OUT_OF_MEMORY;
            r = inst_build_node_(inst, caller->doc, sc_idx, parent_ui, rt_null_node_(), &sub_scope,
                                 ckey, false, &cinst, stats);
            rt_strfree_(inst->alloc, ckey);
            if (r != LNV_OK) return r;
            inst_link_child_(parent_in, cinst, NULL);
        }
    }
    return LNV_OK;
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
    uint32_t cidx;
    InstScope_ sub_scope;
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
    (void)inst_node_save_scope_(inst->alloc, in, scope, false);
    if (scope->repeat_prefix != NULL) {
        in->repeat_prefix = rt_strdup_(inst->alloc, scope->repeat_prefix, strlen(scope->repeat_prefix));
        if (in->repeat_prefix == NULL) { inst_node_destroy_(inst, in, true); return LNV_ERR_OUT_OF_MEMORY; }
    }
    if (stable_key_override != NULL) {
        in->stable_key = rt_strdup_(inst->alloc, stable_key_override, strlen(stable_key_override));
        if (in->stable_key == NULL) { inst_node_destroy_(inst, in, true); return LNV_ERR_OUT_OF_MEMORY; }
    }

    r = inst_apply_widget_attrs_(inst, in, doc, sn, scope, false, NULL);
    if (r != LNV_OK) {
        inst_node_destroy_(inst, in, true);
        return r;
    }
    if (stats != NULL) stats->nodes_created++;

    /* Instantiate children (expanding any Slot from component caller). */
    for (cidx = sn->first_child_idx; cidx != UINT32_MAX; cidx = doc->sema->nodes[cidx].next_sibling_idx) {
        const LnvlSemaNode *csn = &doc->sema->nodes[cidx];
        if (csn->kind == LNVL_SNODE_SLOT) {
            const char *sname = (csn->slot_name_str != 0u) ? rt_doc_str_(doc, csn->slot_name_str) : NULL;
            r = inst_expand_slot_children_(inst, uin, in, scope->caller, sname, scope->depth + 1u, stats);
            if (r != LNV_OK) { inst_node_destroy_(inst, in, true); return r; }
            continue;
        }
        {
            uint32_t nth = count_prior_same_kind_(doc->sema, sema_idx, cidx);
            char *ckey = compute_child_stable_key_(inst->alloc, doc, cidx, nth);
            LnvLayoutInstNode_ *cinst = NULL;
            if (ckey == NULL) { inst_node_destroy_(inst, in, true); return LNV_ERR_OUT_OF_MEMORY; }
            inst_scope_from_outer_(&sub_scope, scope, 1u);
            r = inst_build_node_(inst, doc, cidx, uin, rt_null_node_(), &sub_scope, ckey, false, &cinst, stats);
            rt_strfree_(inst->alloc, ckey);
            if (r != LNV_OK) { inst_node_destroy_(inst, in, true); return r; }
            inst_link_child_(in, cinst, NULL);
        }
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

/* ==== Differential Hot Reload Patching (RFC-0015 §6.3, RFC-0044 §6) ========================== */

typedef struct PatchChildItem_ {
    const LnvLayoutDoc *doc;
    uint32_t            sema_idx;
    InstScope_          scope;
    char               *key;
} PatchChildItem_;

typedef struct PatchChildVec_ {
    PatchChildItem_ *items;
    uint32_t         count;
    uint32_t         cap;
} PatchChildVec_;

static void patch_child_vec_free_(const LnvAllocator *alloc, PatchChildVec_ *v)
{
    uint32_t i;
    if (v->items != NULL) {
        for (i = 0u; i < v->count; ++i) rt_strfree_(alloc, v->items[i].key);
        lnv_free(alloc, v->items, (size_t)v->cap * sizeof(PatchChildItem_), LNV_ALIGNOF(PatchChildItem_));
    }
    v->items = NULL;
    v->count = 0u;
    v->cap = 0u;
}

static LnvResult patch_child_vec_push_(const LnvAllocator *alloc, PatchChildVec_ *v,
                                       const LnvLayoutDoc *doc, uint32_t sema_idx,
                                       const InstScope_ *scope, char *key)
{
    if (v->count == v->cap) {
        uint32_t nc = (v->cap == 0u) ? 8u : v->cap * 2u;
        PatchChildItem_ *ni = (PatchChildItem_ *)lnv_alloc_array(alloc, nc, sizeof(*ni), LNV_ALIGNOF(PatchChildItem_));
        if (ni == NULL) return LNV_ERR_OUT_OF_MEMORY;
        if (v->count > 0u) memcpy(ni, v->items, (size_t)v->count * sizeof(*ni));
        if (v->items != NULL) {
            lnv_free(alloc, v->items, (size_t)v->cap * sizeof(*ni), LNV_ALIGNOF(PatchChildItem_));
        }
        v->items = ni;
        v->cap = nc;
    }
    v->items[v->count].doc = doc;
    v->items[v->count].sema_idx = sema_idx;
    v->items[v->count].scope = *scope;
    v->items[v->count].key = key;
    v->count++;
    return LNV_OK;
}

static LnvResult patch_collect_slot_children_(const LnvAllocator *alloc, PatchChildVec_ *vec,
                                              const LnvLayoutCallerFrame_ *caller, const char *slot_name,
                                              uint32_t depth)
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
    sub_scope.param_vals = caller->param_vals;
    sub_scope.param_raw_doc = caller->param_raw_doc;
    sub_scope.param_raw_val_idxs = caller->param_raw_val_idxs;
    sub_scope.param_count = caller->param_count;
    sub_scope.param_frame = caller->param_frame;
    sub_scope.caller = caller->parent;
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
                uint32_t troot = caller->doc->sema->comps[caller->target_comp].template_root_node;
                match = !inst_comp_has_named_slot_rec_(caller->doc->sema, troot, sc_slot, 0u);
            }
            if (match) {
                r = patch_collect_slot_children_(alloc, vec, caller->parent, sc_slot, depth + 1u);
                if (r != LNV_OK) return r;
            }
            continue;
        }
        if (slot_name != NULL) {
            if (sc_slot == NULL || strcmp(sc_slot, slot_name) != 0) continue;
        } else {
            if (sc_slot != NULL) continue;
        }
        {
            uint32_t nth = count_prior_same_kind_(caller->doc->sema, caller->comp_node, sc_idx);
            char *ckey = compute_child_stable_key_(alloc, caller->doc, sc_idx, nth);
            if (ckey == NULL) return LNV_ERR_OUT_OF_MEMORY;
            r = patch_child_vec_push_(alloc, vec, caller->doc, sc_idx, &sub_scope, ckey);
            if (r != LNV_OK) { rt_strfree_(alloc, ckey); return r; }
        }
    }
    return LNV_OK;
}

static LnvResult inst_patch_node_(LnvLayoutInstance *inst, LnvLayoutInstNode_ **slot_ptr,
                                  const LnvLayoutDoc *new_doc, uint32_t new_sema_idx,
                                  LnvNode parent_ui, LnvNode before_ui, const InstScope_ *scope,
                                  const char *stable_key, LnvLayoutPatchStats *stats)
{
    LnvLayoutInstNode_ *old_in = *slot_ptr;
    const LnvlSemaNode *cur_sn = &new_doc->sema->nodes[new_sema_idx];
    uint32_t cur_sema_idx = new_sema_idx;
    InstScope_ eff_scope;
    LnvLayoutCallerFrame_ cframes[32];
    LnvLayoutParamFrame_ *new_frames = NULL;
    uint32_t unwrap_cnt = 0u;
    LnvResult r;

    if (scope->depth >= LNVL_MAX_NESTING_DEPTH) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }

    eff_scope = *scope;
    /* Unwrap COMPONENT_REF chain upfront so components can patch in place preserving widget state (RFC-0044 §6). */
    if (old_in != NULL && old_in->kind == LNV_LAYOUT_INST_KIND_WIDGET) {
        while (cur_sn->kind == LNVL_SNODE_COMPONENT_REF && !cur_sn->has_when &&
               unwrap_cnt < 32u && eff_scope.depth < LNVL_MAX_NESTING_DEPTH) {
            const LnvlSemaComp *comp;
            LnvLayoutParamFrame_ *frame = NULL;
            LnvLayoutCallerFrame_ *cf;
            if (cur_sn->sym_widget >= new_doc->sema->comp_count) {
                inst_free_param_frame_list_(inst->alloc, new_frames);
                return LNV_ERR_INVALID_DATA;
            }
            comp = &new_doc->sema->comps[cur_sn->sym_widget];
            if (comp->template_root_node >= new_doc->sema->node_count) {
                inst_free_param_frame_list_(inst->alloc, new_frames);
                return LNV_ERR_INVALID_DATA;
            }
            r = comp_build_param_frame_(inst, new_doc, cur_sema_idx, comp, parent_ui, &eff_scope, &frame);
            if (r != LNV_OK) {
                inst_free_param_frame_list_(inst->alloc, new_frames);
                return r;
            }
            if (frame != NULL) {
                frame->next = new_frames;
                new_frames = frame;
            }
            cf = &cframes[unwrap_cnt++];
            memset(cf, 0, sizeof(*cf));
            cf->doc = new_doc;
            cf->comp_node = cur_sema_idx;
            cf->target_comp = cur_sn->sym_widget;
            cf->param_vals = eff_scope.param_vals;
            cf->param_raw_doc = eff_scope.param_raw_doc;
            cf->param_raw_val_idxs = eff_scope.param_raw_val_idxs;
            cf->param_count = eff_scope.param_count;
            cf->param_frame = eff_scope.param_frame;
            cf->repeat_prefix = eff_scope.repeat_prefix;
            cf->repeat_index = eff_scope.repeat_index;
            cf->parent = eff_scope.caller;

            {
                const char *prev_id = eff_scope.id_override;
                inst_scope_from_outer_(&eff_scope, &eff_scope, 1u);
                eff_scope.param_vals = (frame != NULL) ? frame->vals : NULL;
                eff_scope.param_raw_doc = (frame != NULL) ? new_doc->sema : NULL;
                eff_scope.param_raw_val_idxs = (frame != NULL) ? frame->raw_val_idxs : NULL;
                eff_scope.param_count = (frame != NULL) ? comp->param_count : 0u;
                eff_scope.param_frame = frame;
                eff_scope.caller = cf;
                eff_scope.id_override = (cur_sn->id_str != 0u) ? rt_doc_str_(new_doc, cur_sn->id_str) : prev_id;
            }
            cur_sema_idx = comp->template_root_node;
            cur_sn = &new_doc->sema->nodes[cur_sema_idx];
        }
    }

    /* Can we preserve in place? Matching WIDGET class, no `when`, and same component chain depth (RFC-0044 §6). */
    if (old_in != NULL && old_in->kind == LNV_LAYOUT_INST_KIND_WIDGET &&
        unwrap_cnt == (uint32_t)old_in->comp_chain_depth &&
        cur_sn->kind == LNVL_SNODE_WIDGET && !cur_sn->has_when) {
        const char *new_wname = rt_doc_str_(new_doc, new_doc->sema->syms[cur_sn->sym_widget].name_str);
        LnvWidgetClassId new_wcls = 0u;
        r = inst_find_widget_(inst, new_wname, &new_wcls);
        if (r != LNV_OK) {
            inst_free_param_frame_list_(inst->alloc, new_frames);
            return r;
        }

        if (new_wcls == old_in->widget_class) {
            uint32_t old_cnt = 0u;
            LnvLayoutInstNode_ **new_order = NULL;
            LnvLayoutInstNode_ **old_order = NULL;
            LnvLayoutInstNode_ *oc_it;
            bool container_is_single = inst_widget_is_single_child_(inst, old_in->widget_class);
            uint32_t cidx, k = 0u, ci;
            size_t ord_bytes = 0u;
            InstScope_ child_scope;
            PatchChildVec_ cvec;
            LnvLayoutParamFrame_ *old_frames = old_in->param_frames;
            const LnvValue *saved_pvals = old_in->scope_param_vals;
            const LnvlSemaDoc *saved_pdoc = old_in->scope_param_raw_doc;
            const uint32_t *saved_pidxs = old_in->scope_param_raw_val_idxs;
            uint32_t saved_pcnt = old_in->scope_param_count;
            const LnvLayoutParamFrame_ *saved_pframe = old_in->scope_param_frame;

            memset(&cvec, 0, sizeof(cvec));
            inst_scope_from_outer_(&child_scope, &eff_scope, 1u);
            for (cidx = cur_sn->first_child_idx; cidx != UINT32_MAX; cidx = new_doc->sema->nodes[cidx].next_sibling_idx) {
                const LnvlSemaNode *csn = &new_doc->sema->nodes[cidx];
                if (csn->kind == LNVL_SNODE_SLOT) {
                    const char *sname = (csn->slot_name_str != 0u) ? rt_doc_str_(new_doc, csn->slot_name_str) : NULL;
                    r = patch_collect_slot_children_(inst->alloc, &cvec, eff_scope.caller, sname, eff_scope.depth + 1u);
                } else {
                    uint32_t nth = count_prior_same_kind_(new_doc->sema, cur_sema_idx, cidx);
                    char *ckey = compute_child_stable_key_(inst->alloc, new_doc, cidx, nth);
                    if (ckey == NULL) r = LNV_ERR_OUT_OF_MEMORY;
                    else {
                        r = patch_child_vec_push_(inst->alloc, &cvec, new_doc, cidx, &child_scope, ckey);
                        if (r != LNV_OK) rt_strfree_(inst->alloc, ckey);
                    }
                }
                if (r != LNV_OK) {
                    patch_child_vec_free_(inst->alloc, &cvec);
                    inst_free_param_frame_list_(inst->alloc, new_frames);
                    return r;
                }
            }

            if (container_is_single && cvec.count > 1u) {
                patch_child_vec_free_(inst->alloc, &cvec);
                inst_free_param_frame_list_(inst->alloc, new_frames);
                return LNV_ERR_INVALID_ARGUMENT;
            }

            if (unwrap_cnt > 0u) {
                LnvLayoutParamFrame_ *pf;
                for (pf = new_frames; pf != NULL; pf = pf->next) {
                    pf->owner_node = old_in;
                    pf->build_repeat_prefix = NULL;
                }
                old_in->param_frames = new_frames;
            }
            old_in->scope_param_vals = eff_scope.param_vals;
            old_in->scope_param_raw_doc = eff_scope.param_raw_doc;
            old_in->scope_param_raw_val_idxs = eff_scope.param_raw_val_idxs;
            old_in->scope_param_count = eff_scope.param_count;
            old_in->scope_param_frame = eff_scope.param_frame;

            r = inst_apply_widget_attrs_(inst, old_in, new_doc, cur_sn, &eff_scope, true, stats);
            if (r != LNV_OK) {
                patch_child_vec_free_(inst->alloc, &cvec);
                if (unwrap_cnt > 0u) {
                    /* Keep both old and new frames attached on failure so neither can UAF. */
                    LnvLayoutParamFrame_ **tail = &old_in->param_frames;
                    while (*tail != NULL) tail = &(*tail)->next;
                    *tail = old_frames;
                } else {
                    old_in->scope_param_vals = saved_pvals;
                    old_in->scope_param_raw_doc = saved_pdoc;
                    old_in->scope_param_raw_val_idxs = saved_pidxs;
                    old_in->scope_param_count = saved_pcnt;
                    old_in->scope_param_frame = saved_pframe;
                }
                return r;
            }
            old_in->source_doc = new_doc;
            old_in->sema_node_idx = cur_sema_idx;
            if (stats != NULL) stats->nodes_preserved++;

            for (oc_it = old_in->first_child; oc_it != NULL; oc_it = oc_it->next_sibling) old_cnt++;
            if (old_cnt > 0u) {
                uint32_t oi = 0u;
                if (lnv_mul_overflow_size((size_t)old_cnt, sizeof(*old_order), &ord_bytes)) {
                    r = LNV_ERR_LIMIT_EXCEEDED;
                    goto patch_children_fail;
                }
                old_order = (LnvLayoutInstNode_ **)lnv_alloc(inst->alloc, ord_bytes, LNV_ALIGNOF(LnvLayoutInstNode_ *));
                if (old_order == NULL) { r = LNV_ERR_OUT_OF_MEMORY; goto patch_children_fail; }
                for (oc_it = old_in->first_child; oc_it != NULL; oc_it = oc_it->next_sibling) old_order[oi++] = oc_it;
            }
            if (cvec.count > 0u) {
                if (lnv_mul_overflow_size((size_t)cvec.count, sizeof(*new_order), &ord_bytes)) {
                    r = LNV_ERR_LIMIT_EXCEEDED;
                    goto patch_children_fail;
                }
                new_order = (LnvLayoutInstNode_ **)lnv_alloc(inst->alloc, ord_bytes, LNV_ALIGNOF(LnvLayoutInstNode_ *));
                if (new_order == NULL) { r = LNV_ERR_OUT_OF_MEMORY; goto patch_children_fail; }
                memset(new_order, 0, ord_bytes);
            }

            for (ci = 0u; ci < cvec.count; ++ci) {
                const PatchChildItem_ *item = &cvec.items[ci];
                LnvLayoutInstNode_ *match = NULL;
                LnvLayoutInstNode_ *c;
                for (c = old_in->first_child; c != NULL; c = c->next_sibling) {
                    if (c->stable_key != NULL && strcmp(c->stable_key, item->key) == 0) {
                        match = c;
                        break;
                    }
                }
                if (match != NULL) {
                    LnvLayoutInstNode_ *orig_match = match;
                    inst_unlink_child_(match);
                    r = inst_patch_node_(inst, &match, item->doc, item->sema_idx, old_in->ui_node, rt_null_node_(),
                                         &item->scope, item->key, stats);
                    if (r != LNV_OK) {
                        inst_restore_child_order_(inst, old_in, old_order, old_cnt, new_order, k, false);
                        goto patch_children_fail;
                    }
                    if (match != orig_match && old_order != NULL) {
                        uint32_t oi;
                        for (oi = 0u; oi < old_cnt; ++oi) {
                            if (old_order[oi] == orig_match) { old_order[oi] = match; break; }
                        }
                    }
                    new_order[k++] = match;
                } else {
                    LnvLayoutInstNode_ *created = NULL;
                    bool detached_for_single = false;
                    if (container_is_single && cvec.count == 1u && old_in->first_child != NULL) {
                        LnvLayoutInstNode_ *oc;
                        for (oc = old_in->first_child; oc != NULL; oc = oc->next_sibling) {
                            inst_detach_ui_nodes_(inst->ui, oc, old_in->ui_node);
                        }
                        detached_for_single = true;
                    }
                    r = inst_build_node_(inst, item->doc, item->sema_idx, old_in->ui_node, rt_null_node_(),
                                         &item->scope, item->key, false, &created, stats);
                    if (r != LNV_OK) {
                        inst_restore_child_order_(inst, old_in, old_order, old_cnt, new_order, k, detached_for_single);
                        goto patch_children_fail;
                    }
                    new_order[k++] = created;
                }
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
                for (j = 0u; j < k; ++j) {
                    inst_link_child_(old_in, new_order[j], NULL);
                    inst_move_all_live_ui_nodes_(inst->ui, new_order[j], old_in->ui_node, rt_null_node_());
                }
            }
            if (unwrap_cnt > 0u) {
                inst_free_param_frame_list_(inst->alloc, old_frames);
            }
            if (old_order != NULL) {
                lnv_free(inst->alloc, old_order, (size_t)old_cnt * sizeof(*old_order), LNV_ALIGNOF(LnvLayoutInstNode_ *));
            }
            if (new_order != NULL) {
                lnv_free(inst->alloc, new_order, (size_t)cvec.count * sizeof(*new_order), LNV_ALIGNOF(LnvLayoutInstNode_ *));
            }
            patch_child_vec_free_(inst->alloc, &cvec);
            return LNV_OK;

        patch_children_fail:
            if (unwrap_cnt > 0u) {
                LnvLayoutParamFrame_ **tail = &old_in->param_frames;
                while (*tail != NULL) tail = &(*tail)->next;
                *tail = old_frames;
            }
            if (old_order != NULL) {
                lnv_free(inst->alloc, old_order, (size_t)old_cnt * sizeof(*old_order), LNV_ALIGNOF(LnvLayoutInstNode_ *));
            }
            if (new_order != NULL) {
                lnv_free(inst->alloc, new_order, (size_t)cvec.count * sizeof(*new_order), LNV_ALIGNOF(LnvLayoutInstNode_ *));
            }
            patch_child_vec_free_(inst->alloc, &cvec);
            return r;
        }
    }

    inst_free_param_frame_list_(inst->alloc, new_frames);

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
        if (s->kind == LNV_LAYOUT_BIND_KIND_TWOWAY && !s->is_param_direct) {
            if (s->ui_bind_sub.id != 0u) {
                lnv_ui_unsubscribe(inst->ui, s->ui_bind_sub);
                s->ui_bind_sub.id = 0u;
            }
            if (inst->model != NULL && s->twoway_path != NULL) {
                LnvBindingDesc bd = lnv_binding_desc_default();
                bd.model = inst->model;
                bd.path = s->twoway_path;
                bd.mode = LNV_BINDING_TWO_WAY;
                bd.convert = twoway_convert_cb_;
                bd.user = s;
                r = lnv_node_bind(inst->ui, s->ui_node, s->prop_id, &bd, &s->ui_bind_sub);
                if (r != LNV_OK) {
                    if (first_err == LNV_OK) first_err = r;
                    (void)apply_twoway_fallback_(inst, in, s, NULL, NULL, NULL);
                }
            } else {
                LnvResult fr = apply_twoway_fallback_(inst, in, s, NULL, NULL, NULL);
                if (fr != LNV_OK && first_err == LNV_OK) first_err = fr;
            }
            s->bound_model_gen = inst->model_gen;
        } else {
            if (s->kind == LNV_LAYOUT_BIND_KIND_TWOWAY && s->is_param_direct &&
                inst->model != NULL && (inst->model->vtbl == NULL || inst->model->vtbl->set == NULL)) {
                if (first_err == LNV_OK) first_err = LNV_ERR_INVALID_ARGUMENT;
            } else {
                r = bind_slot_sub_model_(inst, s);
                if (r != LNV_OK && first_err == LNV_OK) first_err = r;
            }
            if (s->kind == LNV_LAYOUT_BIND_KIND_STYLE) {
                sync_queue_push_(inst, in);
            } else if ((s->kind == LNV_LAYOUT_BIND_KIND_PROP || s->kind == LNV_LAYOUT_BIND_KIND_TR ||
                        (s->kind == LNV_LAYOUT_BIND_KIND_TWOWAY && s->is_param_direct)) && s->ui_cb != NULL) {
                /* Even when subscribe failed, bound_model_gen != model_gen makes eval_slot_prop_or_tr_
                 * evaluate with env.model == NULL so the binding applies its fallback cleanly. */
                s->ui_cb(s->ui_cb_user, s->proxy_path);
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
        if (s->kind == LNV_LAYOUT_BIND_KIND_TWOWAY && !s->is_param_direct && s->ui_bind_sub.id != 0u) {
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

/* The parameters in scope at `in` that come from tr(). The frame is on the way up, like the one the values were taken
 * from; masks are up to date from the root down to where the walk is. */
static uint64_t inst_tr_params_(const LnvLayoutInstNode_ *in, const LnvValue *vals)
{
    const LnvLayoutInstNode_ *cur;
    const LnvLayoutParamFrame_ *pf;
    if (vals == NULL) return 0u;
    for (cur = in; cur != NULL; cur = cur->parent) {
        for (pf = cur->param_frames; pf != NULL; pf = pf->next) {
            if (pf->vals == vals) return pf->tr_mask;
        }
    }
    return 0u;
}

/* tr() itself, or a parameter that is one. Known from the compiled layout, nothing is evaluated for it. */
static bool sema_val_is_tr_(const LnvlSemaVal *sv, uint64_t tr_params)
{
    if (sv->kind == LNVL_VALP_PARAM) return sv->u.param_slot < 64u && ((tr_params >> sv->u.param_slot) & 1u) != 0u;
    return sv->kind == LNVL_VALP_TR;
}

/* Evaluates such a value. A string stays valid until the next evaluation. */
static LnvResult inst_eval_tr_(LnvLayoutInstance *inst, const LnvlSemaDoc *sd, const LnvlSemaVal *sv, LnvValueType type,
                               const LnvPropertyInfo *pinfo, LnvNode ui_node, const LnvValue *vals, uint32_t count,
                               LnvValue *out)
{
    LnvResult r;
    memset(out, 0, sizeof(*out));
    inst->eval_depth++;
    r = lnv_layout_sema_val_to_ui_(sd, sv, type, pinfo, inst->ui, ui_node, lnv_ui_effective_theme_(inst->ui, ui_node),
                                   &inst->hooks, vals, count, inst->stop_scratch, LNVL_SEMA_MAX_GRAD_STOPS,
                                   inst->track_scratch, LNVL_SEMA_MAX_TRACKS, &inst->tr_scratch, out);
    inst->eval_depth--;
    return r == LNV_OK && rt_has_nul_(out) ? LNV_ERR_INVALID_DATA : r;
}

static void inst_tr_failed_(LnvLayoutInstance *inst, LnvNode ui_node, LnvPropId prop, LnvResult err)
{
    if (inst->destroying || inst->destroy_pending) return;
    if (err == LNV_ERR_OUT_OF_MEMORY) inst->retranslate_oom = true;
    layout_emit_prop_diag_(inst, ui_node, prop, err, LNV_LAYOUT_TR_FAILED_MSG_);
}

static bool param_has_tr_rec_(const LnvLayoutParamFrame_ *pf, uint16_t slot, uint32_t depth)
{
    const LnvLayoutParamBind_ *pb;
    if (pf == NULL || slot >= pf->count || depth >= LNVL_MAX_NESTING_DEPTH) return false;
    if (pf->binds == NULL || pf->binds[slot].kind == LNV_PARAM_BIND_CONST_) {
        return slot < 64u && ((pf->tr_mask >> slot) & 1u) != 0u;
    }
    pb = &pf->binds[slot];
    if (pb->default_val != UINT32_MAX && pb->default_val < pf->doc->sema->val_count &&
        pf->doc->sema->vals[pb->default_val].kind == LNVL_VALP_TR) {
        return true;
    }
    if (pb->kind == LNV_PARAM_BIND_TR_) return true;
    if (pb->kind == LNV_PARAM_BIND_FORWARD_) {
        return param_has_tr_rec_(pf->outer_frame, pb->outer_slot, depth + 1u);
    }
    if (pb->kind == LNV_PARAM_BIND_BCOD_) {
        const LnvlSemaDoc *sd = pf->doc->sema;
        const LnvlSemaBcod *bc = &sd->bcods[pb->bcod_or_val];
        uint32_t i;
        if (bc->has_fallback && bc->fallback_val_idx < sd->val_count) {
            const LnvlSemaVal *fsv = &sd->vals[bc->fallback_val_idx];
            if (fsv->kind == LNVL_VALP_TR) return true;
            if (fsv->kind == LNVL_VALP_PARAM && param_has_tr_rec_(pf->outer_frame, fsv->u.param_slot, depth + 1u)) {
                return true;
            }
        }
        if (bc->param_mask != 0u && pf->outer_frame != NULL) {
            for (i = 0u; i < pf->outer_frame->count && i < 64u; ++i) {
                if (((bc->param_mask >> i) & 1u) != 0u && param_has_tr_rec_(pf->outer_frame, (uint16_t)i, depth + 1u)) {
                    return true;
                }
            }
        }
    }
    return false;
}

static bool inst_retranslate_frame_(LnvLayoutInstance *inst, LnvLayoutInstNode_ *in, LnvLayoutParamFrame_ *pf)
{
    const LnvlSemaDoc *sd = pf->doc->sema;
    const LnvlSemaNode *sn = &sd->nodes[pf->comp_node];
    const LnvlSemaComp *comp = &sd->comps[sn->sym_widget];
    const uint64_t outer = inst_tr_params_(in, pf->outer_vals);
    uint32_t i;
    pf->tr_mask = 0u;
    for (i = 0u; i < pf->count && i < 64u; ++i) {
        const LnvlSemaCompParam *cp = &sd->comp_params[comp->param_start + i];
        uint32_t idx = comp_param_val_idx_(pf->doc, sn, cp);
        LnvNode at;
        LnvValue val;
        LnvResult r;
        char *copy;
        if (pf->binds != NULL && pf->binds[i].kind != LNV_PARAM_BIND_CONST_) continue;
        if (((pf->onetime_fb_mask >> i) & 1u) != 0u) {
            const LnvlSemaPropAssign *pa = comp_find_param_assign_(pf->doc, sn, cp);
            if (pa != NULL && pa->is_bind && pa->val_or_bcod < sd->bcod_count) {
                const LnvlSemaBcod *bc = &sd->bcods[pa->val_or_bcod];
                if (bc->has_fallback && bc->fallback_val_idx < sd->val_count) idx = bc->fallback_val_idx;
            }
        }
        if (idx == UINT32_MAX || !sema_val_is_tr_(&sd->vals[idx], outer)) continue;
        pf->tr_mask |= (uint64_t)1u << i;
        at = inst_first_live_ui_node_(in);
        r = inst_eval_tr_(inst, sd, &sd->vals[idx], (LnvValueType)cp->vtype, NULL, at, pf->outer_vals, pf->outer_count, &val);
        if (inst->destroying || inst->destroy_pending) return false;
        if (r == LNV_OK && val.type == LNV_VALUE_STRING) {
            if (pf->strs[i] != NULL && strlen(pf->strs[i]) == val.u.str.len &&
                memcmp(pf->strs[i], val.u.str.ptr, val.u.str.len) == 0) {
                continue;
            }
            copy = rt_strdup_(inst->alloc, val.u.str.ptr, val.u.str.len);
            if (copy != NULL) {
                rt_strfree_(inst->alloc, pf->strs[i]);
                pf->strs[i] = copy;
                pf->vals[i] = val;
                pf->vals[i].u.str.ptr = copy;
                continue;
            }
            r = LNV_ERR_OUT_OF_MEMORY;
        }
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
    r = inst_eval_tr_(inst, sd, sv, pinfo.type, &pinfo, in->ui_node, in->scope_param_vals, in->scope_param_count, &val);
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
    const LnvValue *vals = NULL;
    LnvLayoutBindSlot_ *s;
    LnvLayoutInstNode_ *c;
    uint64_t tr_params;
    uint32_t i, count = 0u;
    bool built = false;

    if (!inst_retranslate_frames_(inst, in)) return false;
    tr_params = inst_tr_params_(in, in->scope_param_vals);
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

    inst_find_params_(in, &vals, &count); /* what the slots are evaluated with */
    tr_params = inst_tr_params_(in, vals);
    {
        const LnvLayoutParamFrame_ *pf = inst_find_param_frame_(in);
        for (s = in->first_bind; s != NULL; s = s->next_owner) {
            const LnvlSemaDoc *sd = s->doc->sema;
            const LnvlSemaBcod *bc = (!s->is_param_direct && s->kind != LNV_LAYOUT_BIND_KIND_TR &&
                                      s->kind != LNV_LAYOUT_BIND_KIND_STYLE)
                                         ? &sd->bcods[s->bcod_or_val_idx]
                                         : NULL;
            const LnvlSemaVal *fallback = bc != NULL && bc->has_fallback && bc->fallback_val_idx < sd->val_count
                                              ? &sd->vals[bc->fallback_val_idx] : NULL;
            bool fallback_tr = fallback != NULL &&
                               (sema_val_is_tr_(fallback, tr_params) ||
                                (fallback->kind == LNVL_VALP_PARAM && param_has_tr_rec_(pf, fallback->u.param_slot, 0u)));
            bool reads_tr = false;
            if (s->is_param_direct) {
                reads_tr = param_has_tr_rec_(pf, s->param_slot, 0u);
            } else if (bc != NULL && bc->param_mask != 0u) {
                reads_tr = (bc->param_mask & tr_params) != 0u;
                if (!reads_tr && pf != NULL && pf->binds != NULL) {
                    uint32_t pi;
                    for (pi = 0u; pi < pf->count && pi < 64u; ++pi) {
                        if (((bc->param_mask >> pi) & 1u) != 0u && param_has_tr_rec_(pf, (uint16_t)pi, 0u)) {
                            reads_tr = true;
                            break;
                        }
                    }
                }
            }
            if (s->kind == LNV_LAYOUT_BIND_KIND_TWOWAY && !s->is_param_direct) {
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
                       ((s->kind == LNV_LAYOUT_BIND_KIND_PROP ||
                         (s->kind == LNV_LAYOUT_BIND_KIND_TWOWAY && s->is_param_direct)) &&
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
    r = inst_build_node_(inst, doc, doc->sema->root_node_idx, parent, rt_null_node_(), &root_scope,
                         root_key, false, &inst->root, NULL);
    if (r == LNV_OK && !inst->destroying && !inst->destroy_pending) {
        sync_queue_drain_(inst);
    }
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
