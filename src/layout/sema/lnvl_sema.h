/*
 * Lunivect Layout Sema - semantic model, analyzer, uses static linker, and lint pass
 * (T3-LAY-02, RFC-0015 §2-§4, §7).
 * SPDX-License-Identifier: MIT
 *
 * Depends ONLY on Lunivect::Core and src/layout/syntax/.
 */
#ifndef LUNIVECT_LAYOUT_SEMA_H
#define LUNIVECT_LAYOUT_SEMA_H

#include "lnvl_bind.h"
#include "lnvl_schema.h"
#include "../syntax/lnvl_syntax.h"

LNV_EXTERN_C_BEGIN

#define LNVL_SEMA_MAX_FILE_BYTES  (8u * 1024u * 1024u)
#define LNVL_SEMA_MAX_NODES       200000u
#define LNVL_SEMA_MAX_USES_DEPTH  16u
#define LNVL_SEMA_MAX_CLASSES     32u
#define LNVL_SEMA_MAX_TRACKS      256u
#define LNVL_SEMA_MAX_GRAD_STOPS  64u
#define LNVL_SEMA_MAX_SHADOWS     8u      /* in one value, as LNV_UI_MAX_SHADOWS */
#define LNVL_SEMA_MAX_FILTERS     16u     /* in one value, as LNV_CANVAS_MAX_LAYER_FILTERS */
#define LNVL_SEMA_MAX_EFFECTS     65536u  /* shadows and filters in one document */

/* Document kind (matches RFC-0015 §6.1 LnvLayoutDocKind 0..4) */
typedef uint16_t LnvlDocKind;
#define LNVL_DOC_UI          0u
#define LNVL_DOC_LIBRARY     1u
#define LNVL_DOC_COMPONENT   2u
#define LNVL_DOC_STYLE_SHEET 3u
#define LNVL_DOC_THEME       4u

/* Unified diagnostic severity (matches RFC-0015 §6.1 LnvLayoutSeverity 0..3) */
typedef uint32_t LnvlSemaSeverity;
#define LNVL_SEMA_DIAG_ERROR   0u
#define LNVL_SEMA_DIAG_WARNING 1u
#define LNVL_SEMA_DIAG_INFO    2u
#define LNVL_SEMA_DIAG_HINT    3u

typedef struct LnvlSemaDiag {
    char             code[12];
    LnvlSemaSeverity severity;
    char             file[256];
    uint32_t         offset;
    uint32_t         length;
    uint32_t         start_line;
    uint32_t         start_col;
    uint32_t         end_line;
    uint32_t         end_col;
    char             message[224];
    char             hint[224];
    bool             has_fix;
    uint32_t         fix_offset;
    uint32_t         fix_length;
    char             fix_replacement[96];
} LnvlSemaDiag;

typedef struct LnvlSemaDiagList {
    const LnvAllocator *alloc;
    LnvlSemaDiag       *items;
    uint32_t            count;
    uint32_t            cap;
    uint32_t            error_count;
    uint32_t            warning_count;
} LnvlSemaDiagList;

void lnvl_sema_diag_list_destroy(LnvlSemaDiagList *list);

/* ==== Compiled Semantic Model (shared by .lnvl text analyzer, .lnvlb binary loader, layoutc, runtime) ==== */

typedef uint8_t LnvlSymKind;
#define LNVL_SYM_WIDGET 0u
#define LNVL_SYM_PROP   1u
#define LNVL_SYM_EVENT  2u
#define LNVL_SYM_TOKEN  3u

typedef struct LnvlSemaSym {
    LnvlSymKind kind;
    uint8_t     vtype;       /* LNVL_VTYPE_* */
    uint8_t     is_attached; /* 1 if attached property */
    uint8_t     reserved;
    uint32_t    name_str;    /* index in doc->strings */
} LnvlSemaSym;

/* Compiled constant / intrinsic value kind (VALP entries) */
typedef uint8_t LnvlValpKind;
#define LNVL_VALP_NONE         0u /* nil / clear */
#define LNVL_VALP_BOOL         1u
#define LNVL_VALP_INT32        2u
#define LNVL_VALP_FLOAT        3u
#define LNVL_VALP_LENGTH       4u
#define LNVL_VALP_COLOR        5u
#define LNVL_VALP_STRING       6u
#define LNVL_VALP_ENUM         7u  /* stores value-name string pool index (RFC-0015 §4.2) */
#define LNVL_VALP_FLAGS        8u  /* stores u32_pool[start..start+count] value-name string indices */
#define LNVL_VALP_THICKNESS    9u
#define LNVL_VALP_CORNER_RADII 10u
#define LNVL_VALP_SIZE         11u
#define LNVL_VALP_POINT        12u
#define LNVL_VALP_TRANSFORM    13u
#define LNVL_VALP_IMAGE        14u /* res:// string pool index */
#define LNVL_VALP_BRUSH        15u
#define LNVL_VALP_DURATION     16u
#define LNVL_VALP_EASING       17u
#define LNVL_VALP_NODE         18u /* node index in doc->nodes */
#define LNVL_VALP_COMMAND      19u /* command name string pool index */
#define LNVL_VALP_TRACKS       20u
#define LNVL_VALP_THEME_TOKEN  21u /* theme token name string pool index */
#define LNVL_VALP_TR           22u /* key str_idx + tr_args[start..start+count] */
#define LNVL_VALP_PARAM        23u /* component param slot index */
#define LNVL_VALP_SHADOWS      24u /* effects[start..start+count), all LNVL_EFFECT_SHADOW */
#define LNVL_VALP_FILTERS      25u /* effects[start..start+count), none of them */
#define LNVL_VALP_COLOR_WIDE   26u /* a Color that sRGB does not have (RFC-0055 §4.6) */

typedef struct LnvlSemaGradStop {
    float   offset;
    uint8_t rgba[4];
} LnvlSemaGradStop;

/* A stop of a gradient in which some color is not in sRGB. The same members in the same order as LnvWideStop of render2d.h, which
 * the runtime reads them as. */
typedef struct LnvlSemaWideStop {
    LnvlSemaGradStop stop;   /* with the nearest sRGB color */
    float            lin[4]; /* linear sRGB, straight alpha */
} LnvlSemaWideStop;

typedef struct LnvlSemaTrack {
    float    size_val;
    uint8_t  size_unit; /* LNVL_UNIT_* */
    float    min_size;
    float    max_size;  /* < 0 or INFINITY = unconstrained */
    uint32_t group_str; /* 0 = none */
} LnvlSemaTrack;

/* One shadow of a Shadows value or one step of a Filters value, as written (RFC-0029 §6.4.6). The runtime makes the
 * structures of ui.h and render2d.h of it. */
typedef uint8_t LnvlEffectType;
#define LNVL_EFFECT_SHADOW       0u
#define LNVL_EFFECT_BLUR         1u
#define LNVL_EFFECT_SATURATE     2u
#define LNVL_EFFECT_BRIGHTNESS   3u
#define LNVL_EFFECT_CONTRAST     4u
#define LNVL_EFFECT_MATRIX       5u
#define LNVL_EFFECT_DROP_SHADOW  6u
#define LNVL_EFFECT_INNER_SHADOW 7u
#define LNVL_EFFECT_OUTLINE      8u
#define LNVL_EFFECT_NOISE        9u
#define LNVL_EFFECT_BLOOM        10u
#define LNVL_EFFECT_TYPE_COUNT   11u

typedef struct LnvlSemaEffect {
    LnvlEffectType type;
    uint8_t  on;                /* the Bool key */
    uint8_t  rgba[4];           /* the Color key */
    uint32_t seed;              /* the whole-number key */
    float    num[20];           /* the other number keys, num[k] for key k; a matrix fills all */
} LnvlSemaEffect;

typedef uint8_t LnvlEffectKeyKind;
#define LNVL_EKEY_NUMBER   0u
#define LNVL_EKEY_POSITIVE 1u   /* >= 0 */
#define LNVL_EKEY_UNIT     2u   /* 0..1 */
#define LNVL_EKEY_COLOR    3u
#define LNVL_EKEY_BOOL     4u
#define LNVL_EKEY_SEED     5u   /* 0..UINT32_MAX */
#define LNVL_EKEY_MATRIX   6u   /* 20 numbers */

typedef struct LnvlEffectKey {
    const char       *name;
    LnvlEffectKeyKind kind;
    bool              required;
    float             def;      /* of a Color: 1 = white, 0 = transparent */
} LnvlEffectKey;

/* The keys of a type, numbers first; also the order in the binary format. The name is what `type` says, NULL for
 * LNVL_EFFECT_SHADOW. */
const LnvlEffectKey *lnvl_effect_keys(LnvlEffectType type, uint32_t *out_count);
const char *lnvl_effect_type_name(LnvlEffectType type);

typedef struct LnvlSemaTrArg {
    uint8_t  is_bind; /* 0 = val_idx, 1 = bcod_idx */
    uint32_t index;
} LnvlSemaTrArg;

typedef struct LnvlSemaVal {
    LnvlValpKind kind;
    union {
        bool     b;
        int32_t  i32;
        float    f32;
        struct { float value; uint8_t unit; } length;
        uint8_t  rgba[4];
        struct { uint8_t rgba[4]; float lin[4]; } wide; /* COLOR_WIDE: the nearest sRGB color; linear sRGB, straight alpha */
        uint32_t str_idx;       /* STRING / ENUM (value name!) / IMAGE (res://) / COMMAND / THEME_TOKEN */
        struct { uint32_t start; uint32_t count; } list; /* FLAGS (u32_pool str_idx), TRACKS (tracks), SHADOWS and FILTERS (effects) */
        struct { uint32_t key_str; uint32_t arg_start; uint32_t arg_count; } tr;
        float    quad[4];       /* THICKNESS (l,t,r,b) / CORNER_RADII (tl,tr,br,bl) */
        float    vec2[2];       /* SIZE / POINT */
        float    mat6[6];       /* TRANSFORM affine (a,b,c,d,tx,ty) */
        struct {
            uint8_t  brush_type; /* 0=solid, 1=linear, 2=radial */
            uint8_t  spread;     /* 0=pad, 1=repeat, 2=reflect */
            uint8_t  rgba[4];
            bool     wide;       /* solid: p0 = r, g and p1 = b, a, linear; a gradient: stop_start is in wide_stops */
            float    p0[2];      /* from / center */
            float    p1[2];      /* to / (radius, 0) */
            uint32_t stop_start; /* in grad_stops */
            uint32_t stop_count;
        } brush;
        int64_t  duration_ns;
        struct {
            uint8_t  ease_kind; /* LNVL_EASE_* */
            uint8_t  step_jump; /* LNVL_STEP_JUMP_* */
            uint32_t step_count;
            float    bezier[4];
        } easing;
        uint32_t node_idx;      /* NODE */
        uint16_t param_slot;    /* PARAM */
    } u;
} LnvlSemaVal;

typedef struct LnvlSemaBcod {
    LnvlBindMode mode;
    uint8_t      has_fallback;
    uint8_t      is_pure_path;
    uint8_t      flags;            /* bit0: uses_repeat_item, bit1: uses_repeat_index */
    uint16_t     max_stack;
    uint32_t     fallback_val_idx; /* valid iff has_fallback != 0 */
    uint32_t     code_start;
    uint32_t     code_len;
    uint32_t     i64_start;
    uint32_t     i64_count;
    uint32_t     f64_start;
    uint32_t     f64_count;
    uint32_t     str_start;        /* slice into u32_pool (each entry is a doc->strings index) */
    uint32_t     str_count;
    uint32_t     dep_start;        /* slice into u32_pool (each entry is a doc->strings index) */
    uint32_t     dep_count;
    uint64_t     param_mask;       /* lnvl_bind_param_mask; not in the binary file */
} LnvlSemaBcod;

typedef uint8_t LnvlSemaNodeKind;
#define LNVL_SNODE_WIDGET        0u
#define LNVL_SNODE_REPEAT        1u
#define LNVL_SNODE_SLOT          2u
#define LNVL_SNODE_COMPONENT_REF 3u

typedef struct LnvlSemaPropAssign {
    uint32_t sym_prop;       /* index in doc->syms */
    uint8_t  is_bind;        /* 0 = val_idx, 1 = bcod_idx */
    uint32_t val_or_bcod;
    uint32_t src_off;
    uint32_t src_len;
} LnvlSemaPropAssign;

typedef struct LnvlSemaEventAssign {
    uint32_t sym_event;      /* index in doc->syms */
    uint8_t  is_cmd;         /* 0 = handler name, 1 = cmd name */
    uint32_t target_str;
} LnvlSemaEventAssign;

typedef struct LnvlSemaNode {
    LnvlSemaNodeKind kind;
    uint8_t          has_when;
    uint8_t          when_is_bind;
    uint8_t          reserved;
    uint32_t         parent_idx;      /* UINT32_MAX for root */
    uint32_t         first_child_idx; /* UINT32_MAX if none */
    uint32_t         next_sibling_idx;/* UINT32_MAX if none */
    uint32_t         child_count;
    uint32_t         sym_widget;      /* WIDGET: sym idx; COMPONENT_REF: comp_idx; else UINT32_MAX */
    uint32_t         id_str;          /* 0 if unnamed */
    uint32_t         slot_name_str;   /* SLOT: 0 = default slot */
    uint32_t         data_context_str;/* 0 if none */
    uint32_t         class_start;     /* slice into u32_pool (str indices) */
    uint32_t         class_count;
    uint32_t         prop_start;      /* slice into prop_assigns */
    uint32_t         prop_count;
    uint32_t         event_start;     /* slice into event_assigns */
    uint32_t         event_count;
    uint32_t         when_val_or_bcod;
    uint32_t         repeat_items_bcod; /* UINT32_MAX unless REPEAT */
    uint32_t         repeat_key_str;    /* 0 if none */
    uint32_t         inline_style_idx;  /* UINT32_MAX if none */
    uint32_t         machine_idx;       /* in LnvlSemaDoc::machines; UINT32_MAX if none */
    /* Debug metadata (stripped when --strip-debug) */
    uint32_t         src_file_str;
    uint32_t         src_off;
    uint32_t         src_len;
    uint32_t         src_line;
    uint32_t         src_col;
} LnvlSemaNode;

typedef struct LnvlSemaCompParam {
    uint32_t name_str;
    uint8_t  vtype;
    uint8_t  has_default;
    uint32_t default_val_idx;
} LnvlSemaCompParam;

typedef struct LnvlSemaComp {
    uint32_t name_str;
    uint32_t param_start;
    uint32_t param_count;
    uint32_t template_root_node; /* index into doc->nodes */
    uint64_t twoway_writable_mask;  /* memoized per-param writability bitmask (LNVL6007) */
    uint8_t  twoway_writable_state; /* 0 = uncomputed, 1 = visiting, 2 = computed */
} LnvlSemaComp;

typedef struct LnvlSemaThemeToken {
    uint32_t name_str;
    uint8_t  vtype;
    uint32_t val_idx;
} LnvlSemaThemeToken;

typedef struct LnvlSemaStyleSetter {
    uint32_t sym_prop;
    uint32_t val_idx;
} LnvlSemaStyleSetter;

typedef struct LnvlSemaTransition {
    uint32_t sym_prop; /* UINT32_MAX = rule-wide transition */
    int64_t  duration_ns;
    uint8_t  ease_kind;
    uint8_t  step_jump;
    uint32_t step_count;
    float    bezier[4];
} LnvlSemaTransition;

typedef struct LnvlSemaStyleRule {
    uint32_t widget_str;   /* 0 = wildcard */
    uint32_t class_str;    /* 0 = none */
    uint32_t state_mask;   /* LNV_STATE_* bits */
    uint32_t setter_start;
    uint32_t setter_count;
    uint32_t trans_start;
    uint32_t trans_count;
} LnvlSemaStyleRule;

typedef struct LnvlSemaStyleBlock {
    uint8_t  is_theme;
    uint32_t name_str;
    uint32_t base_str;     /* "light" / "dark" / "high_contrast" / "" */
    uint32_t token_start;
    uint32_t token_count;
    uint32_t rule_start;
    uint32_t rule_count;
} LnvlSemaStyleBlock;

/* ==== State machines (RFC-0058 section 7) ====
 * What a layout can write is what lnv_machine_create takes, so the limits are those of ui_machine.h. */
#define LNVL_SEMA_MAX_MACH_STATES   64u
#define LNVL_SEMA_MAX_MACH_GOS      256u
#define LNVL_SEMA_MAX_MACH_INPUTS   64u
#define LNVL_SEMA_MAX_MACH_PARTS    1024u    /* values, keyframe lists and timings of properties, all together */
#define LNVL_SEMA_MAX_MACH_KEYS     1024u    /* in one list */
#define LNVL_SEMA_MAX_MACH_ALL_KEYS 16384u   /* of one machine */
#define LNVL_SEMA_MACH_NONE         UINT32_MAX
#define LNVL_SEMA_MACH_PLAYED       (-1LL)   /* LnvlSemaMachGo::after_ns */
#define LNVL_SEMA_MACH_NEVER        (-2LL)   /* the same: `when = false` */

typedef struct LnvlSemaMachTiming {
    int64_t  delay_ns, duration_ns;
    uint8_t  use_spring;
    uint8_t  ease_kind, step_jump;
    uint32_t step_count;
    float    bezier[4];
    float    ratio, stiffness;       /* of the spring */
} LnvlSemaMachTiming;

/* target_str: 0 = the node that has the machine. */
typedef struct LnvlSemaMachPartTiming {
    uint32_t           target_str, sym_prop;
    LnvlSemaMachTiming timing;
} LnvlSemaMachPartTiming;

/* Whatever is not a constant is an input of the machine: the same words are the same one. */
#define LNVL_MACH_INPUT_VALUE     0u         /* of sym_prop */
#define LNVL_MACH_INPUT_CONDITION 1u         /* `when` */
#define LNVL_MACH_INPUT_TRIGGER   2u         /* val_or_bcod is its name */
typedef struct LnvlSemaMachInput {
    uint8_t  kind;
    uint8_t  is_bind;                        /* val_or_bcod: 0 = in vals (theme, tr, param), 1 = in bcods */
    uint32_t sym_prop;
    uint32_t val_or_bcod;
} LnvlSemaMachInput;

typedef struct LnvlSemaMachSet {
    uint32_t target_str, sym_prop;
    uint32_t input;                          /* of the machine; LNVL_SEMA_MACH_NONE: val_idx */
    uint32_t val_idx;
} LnvlSemaMachSet;

typedef struct LnvlSemaMachKey {
    float    at;
    uint32_t val_idx;
} LnvlSemaMachKey;

typedef struct LnvlSemaMachPlay {
    uint32_t target_str, sym_prop;
    uint32_t key_start, key_count;
    uint32_t times;                          /* 0 = without end */
    int64_t  delay_ns, duration_ns;
    uint8_t  ease_kind, step_jump;           /* from each keyframe to the next */
    uint8_t  essential;                      /* plays with reduced motion too */
    uint32_t step_count;
    float    bezier[4];
} LnvlSemaMachPlay;

typedef struct LnvlSemaMachState {
    uint32_t name_str;
    uint32_t enter_str, leave_str;           /* 0 = none */
    uint8_t  enter_is_cmd, leave_is_cmd;
    uint32_t set_start, set_count;
    uint32_t play_start, play_count;
} LnvlSemaMachState;

typedef struct LnvlSemaMachGo {
    uint32_t           from;                 /* LNVL_SEMA_MACH_NONE = any */
    uint32_t           to;
    uint32_t           on_input, when_input; /* of the machine; LNVL_SEMA_MACH_NONE = none */
    uint32_t           states;               /* LNV_STATE_* */
    int64_t            after_ns;
    uint8_t            has_timing;
    LnvlSemaMachTiming timing;
    uint32_t           part_start, part_count;
} LnvlSemaMachGo;

/* States, transitions and inputs are numbered from 0 in each machine; the starts are those in the arrays of the document. */
typedef struct LnvlSemaMachine {
    uint32_t           node_idx;
    uint32_t           initial;
    uint32_t           state_start, state_count;
    uint32_t           go_start, go_count;
    uint32_t           input_start, input_count;
    LnvlSemaMachTiming timing;
    uint32_t           part_start, part_count;
} LnvlSemaMachine;

/* `prop` of the widget is what the user changes, so no state may write it; widx < 0: any widget. As lnv_uima_is_the_users_. */
bool lnvl_sema_is_the_users_(const LnvlSchemaTable *sc, int32_t widx, const char *prop);

typedef struct LnvlSemaDoc {
    const LnvAllocator   *alloc;
    LnvlDocKind           doc_kind;
    uint64_t              metadata_hash;
    const LnvlSchemaTable *schema;       /* for the names of values in styles; borrowed; NULL = the built-in one */
    bool                  has_debug;
    uint32_t              root_node_idx; /* UINT32_MAX if none (e.g. StyleSheet/Theme/Library) */

    /* String pool (index 0 is always "") */
    char                **strings;
    uint32_t             *string_lens;
    uint32_t              string_count;
    uint32_t              string_cap;

    /* Generic uint32 index pool (for flags value-name indices, class lists, bcod str/dep indices) */
    uint32_t             *u32_pool;
    uint32_t              u32_count;
    uint32_t              u32_cap;

    LnvlSemaSym          *syms;
    uint32_t              sym_count;
    uint32_t              sym_cap;

    LnvlSemaVal          *vals;
    uint32_t              val_count;
    uint32_t              val_cap;

    LnvlSemaGradStop     *grad_stops;
    uint32_t              grad_stop_count;
    uint32_t              grad_stop_cap;

    LnvlSemaWideStop     *wide_stops;
    uint32_t              wide_stop_count;
    uint32_t              wide_stop_cap;

    LnvlSemaTrack        *tracks;
    uint32_t              track_count;
    uint32_t              track_cap;

    LnvlSemaEffect       *effects;
    uint32_t              effect_count;
    uint32_t              effect_cap;
    void                 *ui_effects;     /* the same for the UI (layout_doc.c); freed with the document */
    size_t                ui_effects_bytes;

    LnvlSemaTrArg        *tr_args;
    uint32_t              tr_arg_count;
    uint32_t              tr_arg_cap;

    LnvlSemaBcod         *bcods;
    uint32_t              bcod_count;
    uint32_t              bcod_cap;

    uint8_t              *bcod_bytes;
    uint32_t              bcod_byte_count;
    uint32_t              bcod_byte_cap;

    int64_t              *bcod_i64s;
    uint32_t              bcod_i64_count;
    uint32_t              bcod_i64_cap;

    double               *bcod_f64s;
    uint32_t              bcod_f64_count;
    uint32_t              bcod_f64_cap;

    LnvlSemaNode         *nodes;
    uint32_t              node_count;
    uint32_t              node_cap;

    LnvlSemaPropAssign   *prop_assigns;
    uint32_t              prop_assign_count;
    uint32_t              prop_assign_cap;

    LnvlSemaEventAssign  *event_assigns;
    uint32_t              event_assign_count;
    uint32_t              event_assign_cap;

    LnvlSemaComp         *comps;
    uint32_t              comp_count;
    uint32_t              comp_cap;

    LnvlSemaCompParam    *comp_params;
    uint32_t              comp_param_count;
    uint32_t              comp_param_cap;

    LnvlSemaStyleBlock   *styles;
    uint32_t              style_count;
    uint32_t              style_cap;

    LnvlSemaThemeToken   *theme_tokens;
    uint32_t              theme_token_count;
    uint32_t              theme_token_cap;

    LnvlSemaStyleRule    *style_rules;
    uint32_t              style_rule_count;
    uint32_t              style_rule_cap;

    LnvlSemaStyleSetter  *style_setters;
    uint32_t              style_setter_count;
    uint32_t              style_setter_cap;

    LnvlSemaTransition   *style_transitions;
    uint32_t              style_transition_count;
    uint32_t              style_transition_cap;

    LnvlSemaMachine      *machines;
    uint32_t              machine_count;
    uint32_t              machine_cap;

    LnvlSemaMachState    *mach_states;
    uint32_t              mach_state_count;
    uint32_t              mach_state_cap;

    LnvlSemaMachSet      *mach_sets;
    uint32_t              mach_set_count;
    uint32_t              mach_set_cap;

    LnvlSemaMachPlay     *mach_plays;
    uint32_t              mach_play_count;
    uint32_t              mach_play_cap;

    LnvlSemaMachKey      *mach_keys;
    uint32_t              mach_key_count;
    uint32_t              mach_key_cap;

    LnvlSemaMachGo       *mach_gos;
    uint32_t              mach_go_count;
    uint32_t              mach_go_cap;

    LnvlSemaMachInput    *mach_inputs;
    uint32_t              mach_input_count;
    uint32_t              mach_input_cap;

    LnvlSemaMachPartTiming *mach_part_timings;
    uint32_t              mach_part_timing_count;
    uint32_t              mach_part_timing_cap;

    uint32_t             *res_uris; /* string pool indices of unique res:// URIs */
    uint32_t              res_count;
    uint32_t              res_cap;
} LnvlSemaDoc;

/* Optional resource resolver callback (for `uses` loading and `LNVL5003` existence checks). */
typedef struct LnvlSemaResResolver {
    void *user;
    bool (*exists)(void *user, const char *rel_path);
    LnvResult (*read_all)(void *user, const char *rel_path, const LnvAllocator *alloc,
                          char **out_utf8, size_t *out_len);
} LnvlSemaResResolver;

/* Optional model schema entry for `--model-schema` (LNVL4005). */
typedef struct LnvlModelSchemaEntry {
    const char *path_pattern; /* e.g. "tracks.count" or "tracks[].name" */
    uint8_t     vtype;        /* LNVL_VTYPE_* */
} LnvlModelSchemaEntry;

typedef struct LnvlSemaOptions {
    const char                 *source_name;   /* NULL = "<memory>" */
    const LnvlSchemaTable      *schema;        /* NULL = lnvl_builtin_schema() */
    const LnvlSemaResResolver  *res_resolver;  /* NULL = skip LNVL5003 / cannot load uses files */
    const char *const          *handlers;      /* optional --handlers whitelist; NULL = accept any valid ident */
    uint32_t                    handler_count;
    const LnvlModelSchemaEntry *model_schema;  /* optional --model-schema; NULL = skip LNVL4005 */
    uint32_t                    model_schema_count;
    bool                        disable_lint;  /* --no-lint */
} LnvlSemaOptions;

/* What a string says as a Color: "#RGB[A]", "#RRGGBB[AA]", "color(display-p3 r g b[ / a])" or "oklch(l c h[ / a])"; the last two give
 * the nearest color that sRGB has. */
bool lnvl_sema_color(const char *s, size_t len, uint8_t out_rgba[4]);

/* Validate a `res://` URI using core `lnv_res_uri_to_path` (RFC-0015 §2.3, LNVL5001). */
bool lnvl_sema_validate_res_uri(const char *uri, size_t uri_len, char *out_rel_path, size_t rel_cap);

struct SemaCtx_;
struct SemaScope_;
/* What reads the field `machine` of `node`. `*out_machine` is LNVL_SEMA_MACH_NONE if it has errors. False: no memory. */
typedef bool (*LnvlSemaMachineFn_)(struct SemaCtx_ *S, LnvlNodeView node, uint32_t node_idx, LnvlValueView v,
                                   const struct SemaScope_ *scope, uint32_t *out_machine);
bool sema_parse_machine_(struct SemaCtx_ *S, LnvlNodeView node, uint32_t node_idx, LnvlValueView v,
                         const struct SemaScope_ *scope, uint32_t *out_machine);   /* lnvl_sema_machine.c */

/* As lnvl_sema_analyze, but `machine_or_null` reads the state machines; NULL: they are an error that says what the program has
 * to call. So a program that loads layouts has the code for them only if it asks for it. */
LnvResult lnvl_sema_analyze_with_(const LnvAllocator *alloc, const LnvlCst *cst, const LnvlSemaOptions *opts,
                                  LnvlSemaMachineFn_ machine_or_null, LnvlSemaDoc **out_doc, LnvlSemaDiagList **out_diags);

/* Analyze a parsed CST into a compiled LnvlSemaDoc.
 * On syntax/semantic errors: returns LNV_ERR_PARSE (or LNV_ERR_LIMIT_EXCEEDED / OOM), *out_doc = NULL,
 * and populates *out_diags (if non-NULL). On success: *out_doc is owned by caller, *out_diags carries
 * any warnings/info/hints. */
LnvResult lnvl_sema_analyze(const LnvAllocator *alloc, const LnvlCst *cst,
                            const LnvlSemaOptions *opts,
                            LnvlSemaDoc **out_doc, LnvlSemaDiagList **out_diags);

void lnvl_sema_doc_destroy(LnvlSemaDoc *doc);

/* Opaque incremental semantic diagnostics cache for IDE / LSP single-document editing
 * (T4-LSP-01 followup). Caches per-green-subtree semantic + lint diagnostics keyed by
 * immutable (green pointer, store_id, structural hash, parent lint context). Produces
 * exact diagnostic-for-diagnostic equivalence with full lnvl_sema_analyze. */
typedef struct LnvlSemaDiagCache LnvlSemaDiagCache;
LnvlSemaDiagCache *lnvl_sema_diag_cache_create(const LnvAllocator *alloc);
void               lnvl_sema_diag_cache_destroy(LnvlSemaDiagCache *cache);
LnvResult          lnvl_sema_analyze_incremental(const LnvAllocator *alloc, const LnvlCst *cst,
                                                 const LnvlSemaOptions *opts,
                                                 LnvlSemaDiagCache *cache,
                                                 LnvlSemaDiagList **out_diags);

/* Internal allocation helper shared with binary decoder. */
LnvlSemaDoc *lnvl_sema_doc_new_(const LnvAllocator *alloc);
bool lnvl_sema_doc_intern_str_(LnvlSemaDoc *doc, const char *s, size_t len, uint32_t *out_idx);

/* One more of them (lnvl_sema_machine.c). False: no memory. */
bool lnvl_sema_doc_push_machine_(LnvlSemaDoc *doc, const LnvlSemaMachine *item);
bool lnvl_sema_doc_push_mach_state_(LnvlSemaDoc *doc, const LnvlSemaMachState *item);
bool lnvl_sema_doc_push_mach_set_(LnvlSemaDoc *doc, const LnvlSemaMachSet *item);
bool lnvl_sema_doc_push_mach_play_(LnvlSemaDoc *doc, const LnvlSemaMachPlay *item);
bool lnvl_sema_doc_push_mach_key_(LnvlSemaDoc *doc, const LnvlSemaMachKey *item);
bool lnvl_sema_doc_push_mach_go_(LnvlSemaDoc *doc, const LnvlSemaMachGo *item);
bool lnvl_sema_doc_push_mach_input_(LnvlSemaDoc *doc, const LnvlSemaMachInput *item);
bool lnvl_sema_doc_push_mach_part_timing_(LnvlSemaDoc *doc, const LnvlSemaMachPartTiming *item);

LNV_EXTERN_C_END

#endif /* LUNIVECT_LAYOUT_SEMA_H */
