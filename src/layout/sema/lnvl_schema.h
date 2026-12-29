/*
 * Lunivect Layout Sema - Core-only built-in widget/property/event/token schema definitions
 * (T3-LAY-02, RFC-0015 §1).
 * SPDX-License-Identifier: MIT
 *
 * Depends ONLY on Lunivect::Core (no UI / Render2D / Text / Animation headers).
 * An application's own widgets are put behind the built-in ones (RFC-0043 §9): LnvlAppSchema below.
 * Value type numeric codes match include/lunivect/ui.h LnvValueType (0..22) 1:1.
 */
#ifndef LUNIVECT_LAYOUT_SCHEMA_H
#define LUNIVECT_LAYOUT_SCHEMA_H

#include "lunivect/core/base.h"
#include "lunivect/core/containers.h"
#include "lunivect/core/memory.h"
#include "lunivect/core/text.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

LNV_EXTERN_C_BEGIN

/* Mirror of include/lunivect/ui.h LnvValueType (0..22) for zero-graphics compilation. */
typedef uint32_t LnvlSchemaValType;
#define LNVL_VTYPE_NONE         0u
#define LNVL_VTYPE_BOOL         1u
#define LNVL_VTYPE_INT32        2u
#define LNVL_VTYPE_FLOAT        3u
#define LNVL_VTYPE_LENGTH       4u
#define LNVL_VTYPE_COLOR        5u
#define LNVL_VTYPE_STRING       6u
#define LNVL_VTYPE_ENUM         7u
#define LNVL_VTYPE_FLAGS        8u
#define LNVL_VTYPE_THICKNESS    9u
#define LNVL_VTYPE_CORNER_RADII 10u
#define LNVL_VTYPE_SIZE         11u
#define LNVL_VTYPE_POINT        12u
#define LNVL_VTYPE_TRANSFORM    13u
#define LNVL_VTYPE_IMAGE        14u
#define LNVL_VTYPE_BRUSH        15u
#define LNVL_VTYPE_DURATION     16u
#define LNVL_VTYPE_EASING       17u
#define LNVL_VTYPE_NODE         18u
#define LNVL_VTYPE_COMMAND      19u
#define LNVL_VTYPE_TRACKS       20u
#define LNVL_VTYPE_SHADOWS      21u
#define LNVL_VTYPE_FILTERS      22u

/* Mirror of LnvContentModel (ui.h). */
typedef uint8_t LnvlSchemaContentModel;
#define LNVL_CONTENT_NONE     0u
#define LNVL_CONTENT_SINGLE   1u
#define LNVL_CONTENT_MULTIPLE 2u

/* Mirror of LnvLengthUnit (ui.h). */
typedef uint8_t LnvlLengthUnit;
#define LNVL_UNIT_DP      0u
#define LNVL_UNIT_PX      1u
#define LNVL_UNIT_PERCENT 2u
#define LNVL_UNIT_EM      3u
#define LNVL_UNIT_FILL    4u
#define LNVL_UNIT_AUTO    5u

/* Mirror of LnvEaseKind & LnvStepPosition (animation.h). */
#define LNVL_EASE_LINEAR       0u
#define LNVL_EASE_EASE         1u
#define LNVL_EASE_EASE_IN      2u
#define LNVL_EASE_EASE_OUT     3u
#define LNVL_EASE_EASE_IN_OUT  4u
#define LNVL_EASE_STANDARD     5u
#define LNVL_EASE_EMPHASIZED   6u
#define LNVL_EASE_DECELERATE   7u
#define LNVL_EASE_ACCELERATE   8u
#define LNVL_EASE_CUBIC_BEZIER 9u
#define LNVL_EASE_STEPS        10u

#define LNVL_STEP_JUMP_END   0u
#define LNVL_STEP_JUMP_START 1u
#define LNVL_STEP_JUMP_NONE  2u
#define LNVL_STEP_JUMP_BOTH  3u

/* Property flags */
#define LNVL_PROP_FLAG_ATTACHED   0x01u
#define LNVL_PROP_FLAG_INHERITS   0x02u
#define LNVL_PROP_FLAG_BINDABLE   0x04u
#define LNVL_PROP_FLAG_ANIMATABLE 0x08u
#define LNVL_PROP_FLAG_DEPRECATED 0x10u
#define LNVL_PROP_FLAG_C_ONLY     0x20u   /* a layout has no way to write its value; it is here to say so */
#define LNVL_PROP_FLAG_MEASURE    0x40u   /* another value means another layout */

typedef struct LnvlSchemaProp {
    const char        *name;             /* e.g. "width", "Grid.row" */
    uint32_t           id;               /* LNV_PROP_* */
    uint16_t           owner_widget_idx; /* index in LnvlSchemaTable::widgets */
    uint8_t            value_type;       /* LNVL_VTYPE_* */
    uint8_t            flags;            /* LNVL_PROP_FLAG_* */
    bool               has_min;
    bool               has_max;
    double             min_val;
    double             max_val;
    const char *const *enum_names;       /* NULL unless ENUM/FLAGS */
    uint16_t           enum_count;
} LnvlSchemaProp;

typedef struct LnvlSchemaEvent {
    const char *name;             /* e.g. "onClick" */
    uint32_t    id;               /* LNV_UI_EVENT_* */
    uint16_t    owner_widget_idx;
    uint8_t     routing;          /* 0=direct, 1=bubble, 2=tunnelBubble */
} LnvlSchemaEvent;

typedef struct LnvlSchemaWidget {
    const char            *name;          /* e.g. "Button", "Row" */
    uint32_t               id;            /* LNV_WIDGET_* */
    int32_t                base_idx;      /* -1 for root Node */
    LnvlSchemaContentModel content_model; /* none / single / multiple */
    bool                   is_abstract;
    bool                   focusable;
    uint16_t               own_prop_start;
    uint16_t               own_prop_count;
    uint16_t               own_event_start;
    uint16_t               own_event_count;
    uint16_t               state_start;
    uint16_t               state_count;
} LnvlSchemaWidget;

typedef struct LnvlSchemaToken {
    const char *name;       /* e.g. "color.accent" */
    uint8_t     value_type; /* LNVL_VTYPE_* */
} LnvlSchemaToken;

typedef struct LnvlSchemaTable {
    uint64_t                metadata_hash;
    const LnvlSchemaWidget *widgets;
    uint32_t                widget_count;
    const LnvlSchemaProp   *props;
    uint32_t                prop_count;
    const LnvlSchemaEvent  *events;
    uint32_t                event_count;
    const char *const      *custom_states;
    uint32_t                custom_state_count;
    const LnvlSchemaToken  *tokens;
    uint32_t                token_count;
} LnvlSchemaTable;

/* Generated by tools/metagen/metagen.py into src/layout/sema/generated/layout_schema_tables.c. */
const LnvlSchemaTable *lnvl_builtin_schema(void);

/* Utility: return value type display name ("Bool", "Length", ...). */
const char *lnvl_vtype_name(uint32_t vtype);

/* Parse a schema type name ("Bool", "INT32", "Int32", "String", ...) into LNVL_VTYPE_*. */
uint32_t lnvl_vtype_from_name(const char *name, size_t len);

/* ==== The built-in widgets and those of an application (RFC-0043 §9) ========================= */

/* own_prop_start and the like are uint16_t. */
#define LNVL_SCHEMA_MAX_ROWS        65535u
#define LNVL_SCHEMA_MAX_APP_WIDGETS 4096u   /* LNV_UI_MAX_CUSTOM_WIDGETS */
#define LNVL_SCHEMA_MAX_VALUE_NAMES 1024u

/* The name of a type in metadata/widgets and in the files of `layoutc --widgets`: "Transform2D", "CommandRef". NULL: none. */
const char *lnvl_vtype_metadata_name(uint32_t vtype);

typedef uint32_t LnvlNameKind;
#define LNVL_NAME_WIDGET   0u
#define LNVL_NAME_PROP     1u
#define LNVL_NAME_ATTACHED 2u   /* with its class: "Grid.row" */
#define LNVL_NAME_EVENT    3u

/* Why no layout can use `name`, such as "it is a word of the layout language" (static text); NULL: it can. */
const char *lnvl_name_problem(LnvlNameKind kind, const char *name, size_t len);

/* A copy of the built-in table with room for more widgets behind it. */
typedef struct LnvlAppSchema {
    LnvlSchemaTable table;     /* for LnvlSemaOptions.schema; valid until something is added */
    const LnvAllocator *alloc;
    LnvArena names;
    LnvVec widgets, props, events;
} LnvlAppSchema;

typedef struct LnvlAppSchemaMark {
    LnvArenaMark names;
    uint32_t widgets, props, events;
    uint64_t hash;
} LnvlAppSchemaMark;

/* Only the built-in widgets, with room for so many more rows; there can be more than that, and 0 will do. If it fails, nothing
 * has to be released. */
LnvResult lnvl_app_schema_init(LnvlAppSchema *s, const LnvAllocator *alloc, uint32_t more_widgets, uint32_t more_props,
                               uint32_t more_events);
void lnvl_app_schema_free(LnvlAppSchema *s);

/* Add a widget, then what it has of its own: first all properties, then all events. Names are copied; indices, ids and counts
 * are filled in here, and `base_idx` is that of a widget that is there already. The hash goes on from that of the built-in
 * table, so equal widgets in equal order give equal hashes wherever they come from.
 * LNV_ERR_OUT_OF_MEMORY or LNV_ERR_LIMIT_EXCEEDED leave the table as it was. */
LnvResult lnvl_app_schema_add_widget(LnvlAppSchema *s, const LnvlSchemaWidget *w);
LnvResult lnvl_app_schema_add_prop(LnvlAppSchema *s, const LnvlSchemaProp *p);
LnvResult lnvl_app_schema_add_event(LnvlAppSchema *s, const LnvlSchemaEvent *e);

/* Take everything away that was added since the mark. */
LnvlAppSchemaMark lnvl_app_schema_mark(const LnvlAppSchema *s);
void lnvl_app_schema_rewind(LnvlAppSchema *s, LnvlAppSchemaMark mark);

/* The first widget in `sc` that is not built in; == widget_count: all are. */
uint32_t lnvl_schema_first_app_widget(const LnvlSchemaTable *sc);

/* A property of the application that every widget can have: it is inherited, so it is set where it is wanted for all below, as in
 * C (RFC-0043 §9.5). Those of the built-in widgets are not: the table is for them what it has been. */
bool lnvl_schema_prop_is_for_all(const LnvlSchemaTable *sc, const LnvlSchemaProp *p);

/* A property by its name alone, whichever widget has it: those of the application first. The UI lets a widget of the application
 * have a property that is named like one of a built-in widget but of another type, as long as that widget is not registered,
 * and then the one of the application is meant. NULL: there is none. */
const LnvlSchemaProp *lnvl_schema_find_prop_any(const LnvlSchemaTable *sc, const char *name, size_t len);

/* The widgets that are not built in, as the text of a file for `layoutc --widgets`, at the end of `io_text`.
 * On failure `io_text` is as before. */
LnvResult lnvl_schema_write_json(const LnvlSchemaTable *sc, LnvStrBuf *io_text);

LNV_EXTERN_C_END

#endif /* LUNIVECT_LAYOUT_SCHEMA_H */
