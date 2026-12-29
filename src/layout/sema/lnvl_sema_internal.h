/*
 * Lunivect Layout Sema - internal shared helpers for semantic analyzer TUs (T3-LAY-02).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_LAYOUT_SEMA_INTERNAL_H
#define LUNIVECT_LAYOUT_SEMA_INTERNAL_H

#include "lnvl_sema.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct SemaStrHash_ {
    uint32_t *buckets; /* 1-based string index, 0 = empty */
    uint32_t  cap;     /* power of 2 */
} SemaStrHash_;

typedef struct SemaScope_ {
    const char *const *param_names;
    const uint8_t     *param_types;
    uint32_t           param_count;
    bool               in_component;
    bool               in_repeat;
    const char        *repeat_items_path;
    const char        *data_context;
    /* Duplicate id tracking in current document/component scope */
    uint32_t          *seen_ids;
    uint32_t           seen_id_cnt;
    uint32_t           seen_id_cap;
} SemaScope_;

typedef struct SemaCompInfo_ {
    bool     visiting;       /* its template is being read */
    uint32_t slot_start;     /* in SemaCtx_.slot_names */
    uint32_t slot_count;     /* <= LNVL_SEMA_MAX_SLOT_NAMES */
} SemaCompInfo_;

#define LNVL_SEMA_MAX_SLOT_NAMES 64u   /* of one component */

typedef struct SemaCtx_ {
    const LnvAllocator    *alloc;
    const LnvlSchemaTable *schema;
    const LnvlSemaOptions *opts;
    LnvlSemaDoc           *doc;
    LnvlSemaDiagList      *diags;
    SemaStrHash_           str_hash;
    SemaStrHash_           sym_hash;
    const char            *cur_file;
    uint32_t               cur_file_str;
    const LnvlCst         *cur_cst;

    /* Active `uses` stack for cycle detection (LNVL5002, depth <= 16) */
    const char            *uses_stack[LNVL_SEMA_MAX_USES_DEPTH + 1u];
    uint32_t               uses_depth;
    /* Already-loaded `uses` canonical rel paths to avoid re-importing diamond deps */
    char                 **loaded_uses;
    uint32_t               loaded_uses_cnt;
    uint32_t               loaded_uses_cap;

    /* Custom component definitions collected so far (for lookup, cycle detection and the Slots of their templates) */
    SemaCompInfo_         *comp_info;
    uint32_t               comp_info_cap;
    uint32_t              *slot_names;      /* those of one component are together, each once; 0 is the default Slot */
    uint32_t               slot_name_count;
    uint32_t               slot_name_cap;

    /* Optional incremental diagnostics cache state (non-NULL only inside lnvl_sema_analyze_incremental). */
    struct SemaIncTable_  *inc_old;
    struct SemaIncTable_  *inc_new;
    LnvlSemaDiagList      *inc_lint_diags;
    SemaScope_            *inc_root_scope;
    uint32_t              *inc_rec_ids;
    uint32_t               inc_rec_id_cnt;
    uint32_t               inc_rec_id_cap;
    uint32_t               inc_total_nodes;
    bool                   inc_in_scroll_view;
    bool                   inc_parent_w_auto;
    bool                   inc_parent_h_auto;
    bool                   inc_child_saw_text;
    bool                   inc_had_dup_id;

    /* Active Theme.tokens scope (KI-1320) */
    bool                   in_theme_tokens;
    bool                   theme_has_base;
    uint32_t               theme_tok_start;
    LnvlTableView          theme_tokens_tbl;
    uint32_t               theme_tok_cur_idx;
    bool                   in_tr;
    bool                   uses_unloaded_no_resolver; /* KI-2239: uses skipped without res_resolver */

    bool                   oom;
} SemaCtx_;

/* Diagnostic emission */
void sema_diag_(SemaCtx_ *S, const char *code, LnvlSemaSeverity sev, LnvlRange span,
                const char *msg, const char *hint);
void sema_diag_fix_(SemaCtx_ *S, const char *code, LnvlSemaSeverity sev, LnvlRange span,
                    const char *msg, const char *hint, LnvlRange fix_span, const char *fix_repl);

/* Pool append helpers */
bool sema_intern_(SemaCtx_ *S, const char *s, size_t len, uint32_t *out_idx);
bool sema_intern_sym_(SemaCtx_ *S, LnvlSymKind kind, const char *name, size_t len,
                      uint8_t vtype, bool is_attached, uint32_t *out_sym);
bool sema_add_res_(SemaCtx_ *S, const char *uri, size_t len, uint32_t *out_str_idx);
bool sema_push_u32_(LnvlSemaDoc *doc, uint32_t v, uint32_t *out_pos);
bool sema_push_val_(LnvlSemaDoc *doc, const LnvlSemaVal *v, uint32_t *out_idx);
static inline bool sema_ctx_push_val_(SemaCtx_ *S, const LnvlSemaVal *v, uint32_t *out_idx)
{
    if (!sema_push_val_(S->doc, v, out_idx)) {
        S->oom = true;
        return false;
    }
    return true;
}
bool sema_push_grad_stop_(LnvlSemaDoc *doc, const LnvlSemaGradStop *st);
bool sema_push_wide_stop_(LnvlSemaDoc *doc, const LnvlSemaWideStop *st);
bool sema_push_track_(LnvlSemaDoc *doc, const LnvlSemaTrack *tr);
bool sema_push_effect_(LnvlSemaDoc *doc, const LnvlSemaEffect *e);   /* false: no memory; the caller watches the limit */
bool sema_effect_in_range_(const LnvlSemaEffect *e, uint32_t *out_key);
bool sema_push_tr_arg_(LnvlSemaDoc *doc, const LnvlSemaTrArg *ta);
bool sema_push_bcod_(SemaCtx_ *S, const LnvlBindProg *prog, LnvlBindMode mode,
                     bool has_fallback, uint32_t fallback_val, uint32_t *out_idx);

/* Schema & lookup helpers */
uint32_t sema_edit_distance_(const char *a, size_t alen, const char *b, size_t blen);
int32_t  sema_find_widget_(const LnvlSchemaTable *sc, const char *name, size_t len);
int32_t  sema_find_prop_for_widget_(const LnvlSchemaTable *sc, int32_t widx, const char *name, size_t len);
int32_t  sema_find_attached_prop_(const LnvlSchemaTable *sc, const char *name, size_t len);
int32_t  sema_find_event_for_widget_(const LnvlSchemaTable *sc, int32_t widx, const char *name, size_t len);
int32_t  sema_find_token_(const SemaCtx_ *S, const char *name, size_t len, uint8_t *out_vtype);
int32_t  sema_find_comp_(const SemaCtx_ *S, const char *name, size_t len);
const char *sema_suggest_widget_(const SemaCtx_ *S, const char *name, size_t len);
const char *sema_suggest_prop_(const LnvlSchemaTable *sc, int32_t widx, const char *name, size_t len);
const char *sema_suggest_enum_(const LnvlSchemaProp *p, const char *name, size_t len);

/* LNVL3001 for a name that no widget has: the message, then what it could be (`suggestion` may be NULL), and how the widgets of
 * an application (or skipped `uses` components when `allow_uses_hint` is true, KI-2239) get here. */
void sema_unknown_widget_(SemaCtx_ *S, LnvlRange span, const char *msg, const char *suggestion, bool allow_uses_hint);
/* LNVL3002 for a property that is there, but of a type that no layout can write; false: it is not one of those. */
bool sema_refuse_c_only_(SemaCtx_ *S, const LnvlSchemaProp *p, LnvlRange span);

/* Value / intrinsic / style / theme parsers (lnvl_sema_values.c) */
bool sema_decode_str_view_(SemaCtx_ *S, LnvlValueView v, char **out_s, size_t *out_len);
bool sema_parse_color_str_(const char *s, size_t len, uint8_t out_rgba[4]);
bool sema_parse_length_val_(SemaCtx_ *S, LnvlValueView v, float *out_val, uint8_t *out_unit);
bool sema_parse_duration_val_(SemaCtx_ *S, LnvlValueView v, int64_t *out_ns);
bool sema_parse_easing_val_(SemaCtx_ *S, LnvlValueView v, uint8_t *out_kind,
                            uint8_t *out_jump, uint32_t *out_steps, float out_bezier[4]);
bool sema_parse_typed_value_(SemaCtx_ *S, LnvlValueView v, uint8_t expected_vtype,
                             const LnvlSchemaProp *prop_meta, const SemaScope_ *scope,
                             bool allow_bind, bool *out_is_bind, uint32_t *out_idx);
bool sema_parse_style_block_(SemaCtx_ *S, LnvlNodeView node, bool is_theme,
                             const SemaScope_ *scope, uint32_t *out_style_idx);
bool sema_parse_inline_style_table_(SemaCtx_ *S, LnvlTableView tbl, int32_t widget_idx,
                                    const SemaScope_ *scope, uint32_t *out_style_idx);

bool sema_parse_selector_(const char *sel, size_t len, const char **out_w, size_t *out_wlen,
                          const char **out_c, size_t *out_clen, uint32_t *out_state_mask);
/* The value of `onClick` and the like: a name, or cmd "...". False: it is neither, and that has been said. */
bool sema_parse_handler_(SemaCtx_ *S, LnvlValueView v, uint32_t *out_name, uint8_t *out_is_cmd);

/* The field `machine` of `node` (lnvl_sema_machine.c). `*out_machine` is LNVL_SEMA_MACH_NONE if it has errors. False: no memory. */
bool sema_parse_machine_(SemaCtx_ *S, LnvlNodeView node, uint32_t node_idx, LnvlValueView v, const SemaScope_ *scope,
                         uint32_t *out_machine);

/* Node analyzer entry (used by NODE-typed slot properties like MenuItem.submenu) */
bool sema_analyze_ui_node_(SemaCtx_ *S, LnvlNodeView node, uint32_t parent_idx,
                           SemaScope_ *scope, uint32_t *out_node_idx);

/* Model schema check for compiled bindings (LNVL4005) */
void sema_check_model_schema_(SemaCtx_ *S, const LnvlBindProg *prog, uint8_t expected_vtype, LnvlRange span);

#endif /* LUNIVECT_LAYOUT_SEMA_INTERNAL_H */
