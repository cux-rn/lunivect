/*
 * Lunivect Layout Runtime - internal shared structures and helpers (T3-LAY-03, RFC-0015 §3, §6).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_LAYOUT_RUNTIME_INTERNAL_H
#define LUNIVECT_LAYOUT_RUNTIME_INTERNAL_H

#include "lunivect/layout.h"
#include "../binary/lnvl_binary.h"
#include "../sema/lnvl_sema.h"
#include "../syntax/lnvl_syntax.h"
#include "../../ui/ui_late.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ==== Public-Opaque Struct Definitions ======================================================= */

struct LnvLayoutDiagList {
    LnvContext         *ctx;
    const LnvAllocator *alloc;
    LnvlSemaDiagList   *sema;
};

struct LnvLayoutSchema {
    LnvContext         *ctx;
    const LnvAllocator *alloc;
    LnvAtomicU32        refcount;
    void              (*destroy)(LnvLayoutSchema *schema);   /* so that only a program that makes one has the code for it */
    LnvlAppSchema       app;
};

struct LnvLayoutDoc {
    LnvContext         *ctx;
    const LnvAllocator *alloc;
    LnvAtomicU32        refcount;
    LnvlSemaDoc        *sema;
    LnvLayoutSchema    *schema;   /* what sema->schema belongs to; NULL: only built-in widgets */
    LnvlCst            *kept_cst; /* non-NULL only if LNV_LAYOUT_LOAD_KEEP_CST */
    char               *source_name;
    size_t              source_name_bytes;
    LnvAtomicU32        told_no_schema; /* 1: the log has said that a theme from it can be wrong */
};

/* ==== Bounded Binding VM (RFC-0015 §3.2–§3.3) ================================================ */

typedef uint8_t LnvLayoutBValKind_;
#define LNV_BVAL_NULL_   0u
#define LNV_BVAL_BOOL_   1u
#define LNV_BVAL_INT64_  2u
#define LNV_BVAL_DOUBLE_ 3u
#define LNV_BVAL_STRING_ 4u

typedef struct LnvLayoutBVal_ {
    LnvLayoutBValKind_ kind;
    union {
        bool    b;
        int64_t i64;
        double  f64;
        struct {
            const char *ptr;    /* non-NULL when is_scratch == 0 */
            uint32_t    off;    /* offset into vm->str_scratch when is_scratch == 1 */
            uint32_t    len;
            uint8_t     is_scratch;
        } str;
    } u;
} LnvLayoutBVal_;

typedef struct LnvLayoutVmScratch_ {
    const LnvAllocator *alloc;
    LnvLayoutBVal_      stack[LNV_LAYOUT_MAX_VM_STACK];
    LnvStrBuf           str_scratch; /* reused across evaluations: 0 allocs in steady state */
    LnvStrBuf           out_str;     /* final returned string buffer */
    char                path_buf[LNVL_BIND_MAX_PATH_BYTES + 4u];
    char                err_msg[192];
} LnvLayoutVmScratch_;

/* Shared execution budget for nested VM evaluation of bound component parameters (RFC-0044 §3). */
typedef struct LnvLayoutVmExecState_ {
    uint32_t sp;
    uint32_t steps;
} LnvLayoutVmExecState_;

typedef LnvResult (*LnvLayoutVmResolveParamFn_)(void *user,
                                                LnvLayoutVmScratch_ *vm,
                                                uint16_t slot,
                                                LnvLayoutVmExecState_ *exec,
                                                LnvLayoutBVal_ *out_bval);

typedef struct LnvLayoutVmEvalEnv_ {
    const LnvlSemaDoc         *doc;
    LnvModel                  *model;
    const char                *repeat_prefix; /* e.g. "tracks[3]" or NULL */
    int32_t                    repeat_index;  /* -1 if not in Repeat */
    const LnvValue            *param_vals;    /* component param values (or NULL) */
    uint32_t                   param_count;
    LnvLayoutVmResolveParamFn_ resolve_param; /* non-NULL only when frame has bound params */
    void                      *resolve_param_user;
} LnvLayoutVmEvalEnv_;

LnvResult lnv_layout_vm_init_(LnvLayoutVmScratch_ *vm, const LnvAllocator *alloc);
void lnv_layout_vm_destroy_(LnvLayoutVmScratch_ *vm);

/* Convert a UI LnvValue to a VM BVal (appending strings/colors into vm->str_scratch). */
LnvResult lnv_layout_vm_ui_to_bval_(LnvLayoutVmScratch_ *vm, const LnvValue *v, LnvLayoutBVal_ *out);

/* Evaluate compiled bytecode `bcod` sharing stack/step budget in `*exec` (nested param eval). */
LnvResult lnv_layout_vm_eval_ex_(LnvLayoutVmScratch_ *vm,
                                 const LnvLayoutVmEvalEnv_ *env,
                                 const LnvlSemaBcod *bcod,
                                 LnvLayoutVmExecState_ *exec,
                                 LnvLayoutBVal_ *out_bval);

/* Evaluate compiled bytecode `bcod` into `*out_bval`.
 * String payload in `*out_bval` (if LNV_BVAL_STRING_) is borrowed from `doc` or `vm->str_scratch`
 * until the next call to `lnv_layout_vm_eval_`.
 * Returns LNV_OK or error (LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OVERFLOW, LNV_ERR_INVALID_ARGUMENT, ...). */
LnvResult lnv_layout_vm_eval_(LnvLayoutVmScratch_ *vm,
                              const LnvLayoutVmEvalEnv_ *env,
                              const LnvlSemaBcod *bcod,
                              LnvLayoutBVal_ *out_bval);

/* Coerce a VM value into a typed `LnvValue` for `target_type` (uses `prop_info` for ENUM/FLAGS).
 * String result (if LNV_VALUE_STRING) points into `vm->out_str` (valid until next call). */
LnvResult lnv_layout_bval_to_ui_(LnvLayoutVmScratch_ *vm,
                                 const LnvLayoutBVal_ *bv,
                                 LnvValueType target_type,
                                 const LnvPropertyInfo *prop_info,
                                 LnvValue *out_val);

/* Truthiness check per RFC-0015 §3.2 (only NULL and false are falsy). */
bool lnv_layout_bval_truthy_(const LnvLayoutBVal_ *bv);

/* Resolve a static `LnvlSemaVal` into an `LnvValue` (shared by theme builder and runtime).
 * Temporary arrays (`grad_stops`, `tracks`) are written into caller-provided scratch buffers. */
LnvResult lnv_layout_sema_val_to_ui_ex_(const LnvlSemaDoc *doc,
                                        const LnvlSemaVal *sv,
                                        LnvValueType expected_type,
                                        const LnvPropertyInfo *prop_info,
                                        LnvUi *ui,
                                        LnvNode cmd_scope,
                                        const LnvTheme *eff_theme,
                                        const LnvLayoutResolveHooks *hooks,
                                        const LnvValue *param_vals,
                                        const LnvlSemaDoc *param_raw_doc,
                                        const uint32_t *param_raw_val_idxs,
                                        uint32_t param_count,
                                        LnvGradientStop *stop_scratch,
                                        uint32_t stop_cap,
                                        LnvGridTrack *track_scratch,
                                        uint32_t track_cap,
                                        LnvStrBuf *str_scratch,
                                        LnvValue *out_val);

LnvResult lnv_layout_sema_val_to_ui_(const LnvlSemaDoc *doc,
                                     const LnvlSemaVal *sv,
                                     LnvValueType expected_type,
                                     const LnvPropertyInfo *prop_info,
                                     LnvUi *ui,
                                     LnvNode cmd_scope,
                                     const LnvTheme *eff_theme,
                                     const LnvLayoutResolveHooks *hooks,
                                     const LnvValue *param_vals,
                                     uint32_t param_count,
                                     LnvGradientStop *stop_scratch,
                                     uint32_t stop_cap,
                                     LnvGridTrack *track_scratch,
                                     uint32_t track_cap,
                                     LnvStrBuf *str_scratch,
                                     LnvValue *out_val);

/* Build an LnvTheme* from an LnvlSemaStyleBlock (used by lnv_layout_doc_create_theme & inline style).
 * `ui`: where it is for, which knows the names of the values; NULL: they are looked up in doc->schema, or among the built-in ones. */
LnvResult lnv_layout_build_theme_from_block_(LnvContext *ctx,
                                             const LnvAllocator *alloc,
                                             const LnvlSemaDoc *doc,
                                             const LnvUi *ui,
                                             const LnvlSemaStyleBlock *blk,
                                             LnvTheme *base_override,
                                             const LnvValue *param_vals,
                                             const LnvlSemaDoc *param_raw_doc,
                                             const uint32_t *param_raw_val_idxs,
                                             uint32_t param_count,
                                             LnvTheme **out_theme);

/* Convert LnvlSemaVal easing payload to LnvEasing. */
LnvEasing lnv_layout_make_easing_(uint8_t ease_kind, uint8_t step_jump, uint32_t step_count, const float bezier[4]);

/* Convert a float to int32_t without undefined behavior on NaN/Inf/out-of-range values. */
LnvResult lnv_layout_f32_to_i32_checked_(float f, int32_t *out);

/* Internal bridges into Lunivect::UI (defined in src/ui/, no LNV_API; static & unified shared link). */
extern bool lnv_ui_dispatch_named_handler_(LnvUi *ui, const char *name, LnvUiEvent *event);
extern void lnv_ui_drop_unheard_(LnvUi *ui);
extern LnvTheme *lnv_ui_effective_theme_(const LnvUi *ui, LnvNode node);
extern bool lnv_ui_text_ok_(const LnvUi *ui, LnvNode node, LnvPropId prop, const char *text, size_t len);
extern LnvResult lnv_ui_mutable_(LnvUi *ui, const char *what);
extern LnvResult lnv_ui_binding_refresh_(LnvUi *ui, LnvSubscription binding);
extern bool lnv_ui_text_is_being_edited_(const LnvUi *ui, LnvNode node);
extern bool lnv_ui_text_was_typed_(const LnvUi *ui, LnvNode node, LnvPropId prop);
extern LnvResult lnv_ui_prop_as_set_(const LnvUi *ui, LnvNode node, LnvPropId prop, LnvValue *out);

#endif /* LUNIVECT_LAYOUT_RUNTIME_INTERNAL_H */
