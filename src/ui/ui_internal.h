/*
 * Lunivect UI - internal structures and cross-TU helpers (T2-UI-01, RFC-0011).
 * SPDX-License-Identifier: MIT
 * Not installed. Only src/ui/ may include this file.
 */
#ifndef LUNIVECT_SRC_UI_INTERNAL_H
#define LUNIVECT_SRC_UI_INTERNAL_H

#include "lunivect/ui.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

/* ==== Dirty Flags & Node Internal Flags ====================================================== */

#define LNV_UI_DIRTY_STYLE 0x01u
#define LNV_UI_DIRTY_MEASURE 0x02u
#define LNV_UI_DIRTY_ARRANGE 0x04u
#define LNV_UI_DIRTY_RENDER 0x08u
#define LNV_UI_DIRTY_SEMANTICS 0x10u
#define LNV_UI_DIRTY_INHERIT 0x20u
#define LNV_UI_DIRTY_ALL 0x3Fu

#define LNV_UI_NODE_FLAG_ROOT 0x01u
#define LNV_UI_NODE_FLAG_DESTROYING 0x02u

/* ==== Interned String Pool =================================================================== */

typedef struct LnvUiInternStr_ {
    uint64_t hash;
    char *data;          /* NUL-terminated UTF-8 owned by pool; NULL = empty/tombstone */
    uint32_t len;
    uint32_t refcount;
    uint8_t state;       /* 0 = empty, 1 = occupied, 2 = tombstone */
} LnvUiInternStr_;

typedef struct LnvUiStrPool_ {
    const LnvAllocator *alloc;
    LnvUiInternStr_ *entries;    /* slot 0 reserved for "" (never freed) */
    uint32_t *buckets;           /* open-addressed hash table: 0 = empty, UINT32_MAX = tombstone, else entry idx */
    uint32_t entry_count;
    uint32_t entry_cap;
    uint32_t free_entry_head;    /* 0 = none; else entry index (freelist stored in refcount) */
    uint32_t bucket_cap;         /* power of two */
    uint32_t bucket_used;
    size_t total_bytes;
} LnvUiStrPool_;

/* ==== Stored Property Value (Owned Deep Copy) ================================================ */

typedef struct LnvUiStoredTrack_ {
    LnvLength size;
    float min_size;
    float max_size;
    uint32_t shared_group_str;   /* 0 = NULL; else interned str id */
} LnvUiStoredTrack_;

typedef struct LnvUiStoredVal_ {
    LnvValueType type;
    union {
        bool b;
        int32_t i;
        float f;
        LnvLength length;
        LnvColor8 color;
        uint32_t str_id;         /* LNV_VALUE_STRING (interned; 0 = "") */
        uint32_t bits;           /* ENUM, FLAGS */
        LnvThickness thickness;
        LnvCornerRadii radii;
        LnvVec2 vec2;
        LnvMat3 transform;
        LnvRender2DImage image;
        struct {
            LnvPaintKind kind;
            LnvColor8 color;
            LnvVec2 p0;
            LnvVec2 p1;
            float radius;
            float angle;
            LnvGradientStop *stops;
            uint32_t stop_count;
            LnvGradientSpread spread;
        } brush;
        int64_t duration_ns;
        LnvEasing easing;
        LnvNode node;
        LnvCommand command;
        struct {
            LnvUiStoredTrack_ *items;
            LnvGridTrack *view;  /* materialized public view for zero-alloc lnv_node_get */
            uint32_t count;
        } tracks;
    } u;
} LnvUiStoredVal_;

/* ==== Property, Event & Widget Class Registries ============================================== */

typedef struct LnvUiPropEntry_ {
    LnvPropId id;
    uint32_t slot;
    char *name;
    LnvValueType type;
    LnvPropFlags flags;
    LnvWidgetClassId owner;
    LnvUiStoredVal_ default_val;
    char **value_names;
    const char **value_names_const;
    uint32_t value_name_count;
    float min_value;
    float max_value;
} LnvUiPropEntry_;

typedef struct LnvUiEventEntry_ {
    LnvUiEventType id;
    char *name;
    uint32_t routing;
} LnvUiEventEntry_;

typedef struct LnvUiClassEntry_ {
    LnvWidgetClassId id;
    uint32_t slot;
    char *name;
    uint32_t base_slot;          /* UINT32_MAX for Node */
    LnvWidgetContent content;
    bool abstract_class;
    uint32_t states;
    uint32_t semantic_role;
    bool focusable;
    LnvWidgetCallbacks resolved_cb;
    size_t state_size;
    size_t state_align;
    LnvPropId *own_props;
    uint32_t own_prop_count;
    LnvPropId *attached_props;
    uint32_t attached_prop_count;
} LnvUiClassEntry_;

/* ==== Per-Node Sparse Property Slot (8-layer priority, RFC-0011 §4.3) ======================== */

#define LNV_UI_LAYER_HAS_INHERITED 0x01u
#define LNV_UI_LAYER_HAS_STYLE_TYPE 0x02u
#define LNV_UI_LAYER_HAS_STYLE_CLASS 0x04u
#define LNV_UI_LAYER_HAS_STYLE_STATE 0x08u
#define LNV_UI_LAYER_HAS_LOCAL 0x10u
#define LNV_UI_LAYER_HAS_BINDING 0x20u
#define LNV_UI_LAYER_HAS_ANIMATION 0x40u

typedef struct LnvUiPropSlot_ {
    LnvPropId prop_id;
    uint32_t present_mask;       /* bitmask of LNV_UI_LAYER_HAS_* */
    uint32_t local_seq;          /* tie-breaker: LOCAL vs BINDING (higher wins) */
    uint32_t binding_seq;
    LnvUiStoredVal_ inherited_val;
    LnvUiStoredVal_ style_type_val;
    LnvUiStoredVal_ style_class_val;
    LnvUiStoredVal_ style_state_val;
    LnvUiStoredVal_ local_val;
    LnvUiStoredVal_ binding_val;
    LnvUiStoredVal_ anim_val;
    LnvValueSource effective_source;
} LnvUiPropSlot_;

/* ==== Node Record (Stored in LnvHandleTable) ================================================= */

typedef struct LnvUiNode_ {
    LnvUi *owner_ui;             /* verified in Debug builds */
    LnvNode self_handle;
    LnvWidgetClassId widget_id;
    uint32_t class_slot;
    uint32_t flags;              /* LNV_UI_NODE_FLAG_* */
    uint32_t dirty;              /* LNV_UI_DIRTY_* */
    LnvStates states;
    LnvNode parent;
    LnvNode first_child;
    LnvNode last_child;
    LnvNode next_sibling;
    LnvNode prev_sibling;
    uint32_t child_count;
    uint32_t name_str_id;        /* 0 = unnamed */
    void *user;
    void *widget_state;          /* class->state_size bytes if > 0 */
    LnvUiPropSlot_ *props;       /* small sparse array sorted by prop_id */
    uint32_t prop_count;
    uint32_t prop_cap;
} LnvUiNode_;

/* ==== Animation Binding Slot (Reusable Pool, Zero Steady-State Allocs) ======================= */

typedef struct LnvUiAnimSlot_ {
    bool active;
    LnvAnim anim;
    LnvNode node;
    LnvPropId prop_id;
    LnvValueType prop_type;
    LnvLengthUnit length_unit;   /* DP or PX when prop_type == LNV_VALUE_LENGTH */
    LnvAnimFillMode fill_mode;
    bool auto_destroy;
    LnvAnimCallbackFn user_on_complete;
    LnvAnimCallbackFn user_on_cancel;
    void *user_data;
} LnvUiAnimSlot_;

/* ==== Posted Task Entry ====================================================================== */

typedef struct LnvUiPostedTask_ {
    LnvUiTaskFn fn;
    void *user;
} LnvUiPostedTask_;

/* ==== LnvUi Object =========================================================================== */

struct LnvUi {
    LnvContext *ctx;
    const LnvAllocator *alloc;
    LnvRender2D *render2d;
    LnvTextEngine *text;
    LnvTheme *theme;
    LnvUiHostServices host;
    bool has_host;

    uint32_t handle_salt;        /* 24-bit non-zero per-UI salt from lnv_context_next_id */
    LnvHandleTable nodes;        /* payload: LnvUiNode_, tag: LNV_HANDLE_TAG_UI_NODE */
    LnvNode root;

    LnvUiStrPool_ strings;

    /* Registries */
    LnvVec classes;              /* LnvUiClassEntry_ */
    LnvVec props;                /* LnvUiPropEntry_ */
    LnvVec events;               /* LnvUiEventEntry_ */
    uint32_t next_custom_widget_id;
    uint32_t next_custom_prop_id;
    uint32_t next_custom_event_id;
    uint32_t custom_widget_count;
    uint32_t write_seq;          /* monotonic sequence for local vs binding precedence */

    /* Frame & dirty state */
    LnvUiFrameInfo frame;
    bool has_frame;
    bool in_update;
    uint32_t callback_depth;
    uint32_t tree_dirty;         /* union of dirty flags across tree */

    /* Deferred destroys during re-entrant callbacks */
    LnvVec deferred_destroys;    /* LnvNode */

    /* Thread-safe posted tasks (lnv_ui_post) */
    LnvMutex post_mutex;
    LnvAtomicU32 post_count;     /* lock-free mirror of post_queue.count for lnv_ui_needs_frame */
    LnvVec post_queue;           /* LnvUiPostedTask_ */
    LnvVec post_drain;           /* owner-thread scratch buffer reused across updates */

    /* Animation driver & reusable binding slots */
    LnvAnimDriver *anim_driver;
    LnvVec anim_slots;           /* LnvUiAnimSlot_ */
    uint32_t active_anim_count;
};

/* ==== Generated Built-in Widget Tables (src/ui/generated/widget_tables.c) ==================== */
#if !defined(LNV_UNITY_UI)
extern const LnvWidgetClassDesc lnv_meta_widget_node_;
extern const LnvWidgetClassDesc lnv_meta_widget_control_;
extern const LnvWidgetClassDesc lnv_meta_widget_root_;
#endif

/* ==== Internal Helpers Across src/ui/ ======================================================== */

/* ui_tree.c */
LnvResult lnv_ui_fail_(const LnvUi *ui, LnvResult r, const char *fmt, ...) LNV_PRINTF_FORMAT(3, 4);
LnvResult lnv_ui_enter_(const LnvUi *ui, const char *fn);
uint64_t lnv_ui_encode_handle_(const LnvUi *ui, uint64_t raw_handle);
uint64_t lnv_ui_decode_handle_(const LnvUi *ui, uint64_t pub_handle);
LnvUiNode_ *lnv_ui_get_node_(const LnvUi *ui, LnvNode handle);
void lnv_ui_mark_node_dirty_(LnvUi *ui, LnvUiNode_ *n, uint32_t dirty_bits);
void lnv_ui_flush_deferred_destroys_(LnvUi *ui);

/* ui_value.c */
LnvResult lnv_uival_pool_init_(LnvUiStrPool_ *pool, const LnvAllocator *alloc);
void lnv_uival_pool_destroy_(LnvUiStrPool_ *pool);
LnvResult lnv_uival_intern_(LnvUiStrPool_ *pool, const char *s, size_t len, uint32_t *out_id);
void lnv_uival_str_retain_(LnvUiStrPool_ *pool, uint32_t id);
void lnv_uival_str_release_(LnvUiStrPool_ *pool, uint32_t id);
const char *lnv_uival_str_cstr_(const LnvUiStrPool_ *pool, uint32_t id, size_t *out_len);
char *lnv_uival_strdup_(const LnvAllocator *alloc, const char *s, size_t len);
void lnv_uival_strfree_(const LnvAllocator *alloc, char *s);

LnvResult lnv_uival_validate_(const LnvUiPropEntry_ *prop, const LnvValue *val);
LnvResult lnv_uival_copy_in_(LnvUi *ui, const LnvValue *src, LnvUiStoredVal_ *dst);
void lnv_uival_free_(LnvUi *ui, LnvUiStoredVal_ *v);
void lnv_uival_materialize_(const LnvUi *ui, const LnvUiStoredVal_ *src, LnvValue *dst);
bool lnv_uival_equals_(const LnvUiStoredVal_ *a, const LnvUiStoredVal_ *b);
bool lnv_uival_to_anim_(const LnvValue *src, LnvAnimValue *out_anim, LnvLengthUnit *out_unit);
void lnv_uival_from_anim_(LnvValueType prop_type, LnvLengthUnit unit, const LnvAnimValue *src, LnvValue *dst);

/* ui_registry.c */
LnvResult lnv_uireg_init_(LnvUi *ui);
void lnv_uireg_destroy_(LnvUi *ui);
const LnvUiClassEntry_ *lnv_uireg_class_by_id_(const LnvUi *ui, LnvWidgetClassId id);
const LnvUiClassEntry_ *lnv_uireg_class_by_slot_(const LnvUi *ui, uint32_t slot);
const LnvUiPropEntry_ *lnv_uireg_prop_by_id_(const LnvUi *ui, LnvPropId id);
const LnvUiPropEntry_ *lnv_uireg_prop_by_name_(const LnvUi *ui, const char *name);
bool lnv_uireg_class_has_prop_(const LnvUi *ui, uint32_t class_slot, LnvPropId prop_id);
bool lnv_uireg_class_has_attached_(const LnvUi *ui, uint32_t class_slot, LnvPropId prop_id);

/* ui_props.c */
void lnv_uiprop_node_destroy_(LnvUi *ui, LnvUiNode_ *n);
LnvResult lnv_uiprop_set_layer_(LnvUi *ui, LnvUiNode_ *n, const LnvUiPropEntry_ *prop, LnvValueSource layer,
                                const LnvValue *val, bool notify_widget);
void lnv_uiprop_clear_layer_(LnvUi *ui, LnvUiNode_ *n, const LnvUiPropEntry_ *prop, LnvValueSource layer,
                             bool notify_widget);
LnvResult lnv_uiprop_reconcile_inherited_(LnvUi *ui);

/* ui_anim.c */
LnvResult lnv_uianim_init_(LnvUi *ui);
void lnv_uianim_destroy_(LnvUi *ui);
void lnv_uianim_cancel_for_node_(LnvUi *ui, LnvNode node);
LnvResult lnv_uianim_step_(LnvUi *ui);
bool lnv_uianim_needs_frame_(const LnvUi *ui, int64_t *out_deadline_ns);

#endif /* LUNIVECT_SRC_UI_INTERNAL_H */
