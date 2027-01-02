/*
 * Lunivect UI - Object model, node tree, typed property system, animation layer, and widget
 * metadata/class registry (T2-UI-01, RFC-0011).
 * SPDX-License-Identifier: MIT
 *
 * Depends on Core, Render2D, Text, and Animation (04-modules); does NOT depend on Platform or App.
 * @stability stable (except VideoView section below: @stability experimental)
 */
#ifndef LUNIVECT_UI_H
#define LUNIVECT_UI_H

#include "lunivect/animation.h"
#include "lunivect/core.h"
#include "lunivect/render2d.h"
#include "lunivect/render2d_particles.h"
#include "lunivect/text.h"
#include "lunivect/ui_widgets.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

LNV_EXTERN_C_BEGIN

/* ==== Limits & Resource Caps (RFC-0011 §14) ================================================== */

#define LNV_UI_MAX_NODES (1u << 20)           /* per UI */
#define LNV_UI_MAX_DEPTH 256u
#define LNV_UI_MAX_STRING_BYTES (16u << 20)   /* same as LNV_TEXT_MAX_LAYOUT_BYTES */
#define LNV_UI_MAX_CUSTOM_WIDGETS 4096u
#define LNV_UI_MAX_CLASS_PROPERTIES 256u
#define LNV_UI_MAX_QUEUED_EVENTS 65536u       /* pending input events per frame */
#define LNV_UI_MAX_POSTED_TASKS 65536u
#define LNV_UI_MAX_BINDING_PATH 256u
#define LNV_UI_MAX_HANDLERS 4096u             /* named declarative event handlers (RFC-0015 §5.2) */
#define LNV_THEME_MAX_RULES 65535u
#define LNV_THEME_MAX_TOKENS 65535u

/* ==== Objects, Handles & IDs (RFC-0011 §1) =================================================== */

typedef struct LnvUi LnvUi;           /* system object: one per window or embedded surface */
typedef struct LnvTheme LnvTheme;     /* immutable; shared between UIs; retain/release */
typedef struct LnvStore LnvStore;     /* standard observable data store */

typedef struct LnvNode { uint64_t id; } LnvNode;                 /* generational handle; {0} = none */
typedef struct LnvCommand { uint64_t id; } LnvCommand;
typedef struct LnvSubscription { uint64_t id; } LnvSubscription;

#define LNV_HANDLE_TAG_UI_NODE 0x38u
#define LNV_HANDLE_TAG_UI_COMMAND 0x39u
#define LNV_HANDLE_TAG_UI_SUBSCRIPTION 0x3Au

typedef uint32_t LnvWidgetClassId;    /* built-in: LNV_WIDGET_* (generated); custom: >= 0x10000 */
typedef uint32_t LnvPropId;           /* built-in: LNV_PROP_* (generated); custom: >= 0x10000 */
typedef uint32_t LnvUiEventType;      /* built-in: LNV_UI_EVENT_*; widget events (generated); custom: >= 0x10000 */

#define LNV_UI_CUSTOM_ID_FIRST 0x10000u

LNV_INLINE bool lnv_node_is_null(LnvNode n) { return n.id == 0u; }
LNV_INLINE bool lnv_node_eq(LnvNode a, LnvNode b) { return a.id == b.id; }

/* ==== Built-in Core UI Event Types (RFC-0011 §7; 1..255 reserved, aligned with ui_widgets.h) == */

/*
 * Behind each one: who hears of it, and what LnvUiEvent.args points to, or where else its details are.
 *   only the node itself   its class and its handlers; nobody around it
 *   bubbles                the same, and then those of what is around it, up to the root, until one of them has handled it
 *   preview, bubbles       before that the handlers with LNV_HANDLER_PREVIEW, from the root down to the node
 * It is the same in ui_widgets.h for the events of the built-in widgets. tools/checks/check_repo.py compares this with what is
 * registered, and a debug build that with what happens.
 */
#define LNV_UI_EVENT_POINTER_DOWN 1u       /* preview, bubbles; event->input->u.pointer */
#define LNV_UI_EVENT_POINTER_UP 2u         /* preview, bubbles; event->input->u.pointer */
#define LNV_UI_EVENT_POINTER_MOVE 3u       /* preview, bubbles; event->input->u.pointer */
#define LNV_UI_EVENT_POINTER_WHEEL 4u      /* preview, bubbles; event->input->u.pointer */
#define LNV_UI_EVENT_POINTER_CANCEL 5u     /* preview, bubbles */
#define LNV_UI_EVENT_POINTER_ENTER 6u      /* only the node itself */
#define LNV_UI_EVENT_POINTER_LEAVE 7u      /* only the node itself */
#define LNV_UI_EVENT_KEY_DOWN 8u           /* preview, bubbles; event->input->u.key */
#define LNV_UI_EVENT_KEY_UP 9u             /* preview, bubbles; event->input->u.key */
#define LNV_UI_EVENT_TEXT_INPUT 10u        /* preview, bubbles; event->input->u.text */
#define LNV_UI_EVENT_TEXT_EDITING 11u      /* preview, bubbles; event->input->u.editing */
#define LNV_UI_EVENT_FOCUS_GAINED 12u      /* only the node itself; args: LnvFocusEventArgs */
#define LNV_UI_EVENT_FOCUS_LOST 13u        /* only the node itself; args: LnvFocusEventArgs */
#define LNV_UI_EVENT_CLICK 14u             /* bubbles; args: LnvClickEventArgs */
#define LNV_UI_EVENT_DOUBLE_CLICK 15u      /* bubbles; args: LnvClickEventArgs */
#define LNV_UI_EVENT_LONG_PRESS 16u        /* bubbles; args: LnvClickEventArgs */
#define LNV_UI_EVENT_DRAG_START 17u        /* bubbles; args: LnvDragEventArgs */
#define LNV_UI_EVENT_DRAG_MOVE 18u         /* bubbles; args: LnvDragEventArgs */
#define LNV_UI_EVENT_DRAG_END 19u          /* bubbles; args: LnvDragEventArgs */
#define LNV_UI_EVENT_SCROLL 20u            /* bubbles; args: LnvScrollEventArgs */
#define LNV_UI_EVENT_VALUE_CHANGED 21u     /* bubbles; args: LnvValueChangedEventArgs */
#define LNV_UI_EVENT_PROPERTY_CHANGED 22u  /* only the node itself; args: LnvValueChangedEventArgs */
#define LNV_UI_EVENT_TIMER 23u             /* only the node itself; args: LnvTimerEventArgs (ui_custom.h) */
#define LNV_UI_EVENT_POPUP_CLOSED 24u      /* only the node itself; args: LnvPopupClosedEventArgs, to the content */
#define LNV_UI_EVENT_KEY_CHORD_PENDING 25u /* only the node itself; args: LnvKeyChordEventArgs (ui_workbench.h), to the root */
#define LNV_UI_EVENT_KEY_CHORD_CANCELLED 26u /* only the node itself; args: LnvKeyChordEventArgs (ui_workbench.h), to the root */
/* Gestures of two fingers, and a quick stroke of one (RFC-0025 §8.3); 30 and 31 are not used. */
#define LNV_UI_EVENT_PINCH 27u             /* preview, bubbles; args: LnvPinchEventArgs */
#define LNV_UI_EVENT_ROTATE 28u            /* preview, bubbles; args: LnvRotateEventArgs */
#define LNV_UI_EVENT_SWIPE 29u             /* preview, bubbles; args: LnvSwipeEventArgs */
/* Drag and drop (RFC-0040 §4.1); the types of `args` are in ui_drag.h. */
#define LNV_UI_EVENT_DRAG_PREPARE 32u      /* bubbles; args: LnvDragPrepareEventArgs */
#define LNV_UI_EVENT_DRAG_OVER 33u         /* only the node itself; args: LnvDragOverEventArgs */
#define LNV_UI_EVENT_DRAG_LEAVE 34u        /* only the node itself */
#define LNV_UI_EVENT_DROP 35u              /* only the node itself; args: LnvDropEventArgs */
#define LNV_UI_EVENT_DRAG_FINISH 36u       /* only the node itself; args: LnvDragFinishEventArgs */
#define LNV_UI_EVENT_MACHINE_CHANGED 37u   /* only the node itself; args: LnvMachineChangedEventArgs */

/* ==== Secondary Viewports & Host Services (RFC-0011 §12, RFC-0023 §2.7.1) ==================== */

typedef uint64_t LnvViewportId;
#define LNV_VIEWPORT_MAIN 0ull
#define LNV_UI_MAX_VIEWPORTS 32u

typedef struct LnvUiViewportMetrics {
    uint32_t size;          /* = sizeof(LnvUiViewportMetrics) */
    float width;            /* viewport width (DIP, >= 0) */
    float height;           /* viewport height (DIP, >= 0) */
    float content_scale;    /* pixels per DIP (> 0, independent per viewport for mixed-DPI monitors) */
} LnvUiViewportMetrics;

LNV_INLINE LnvUiViewportMetrics lnv_ui_viewport_metrics_default(void)
{
    LnvUiViewportMetrics m;
    m.size = (uint32_t)sizeof(LnvUiViewportMetrics);
    m.width = 0.0f;
    m.height = 0.0f;
    m.content_scale = 1.0f;
    return m;
}

typedef struct LnvUiHostServices {
    uint32_t size;
    void *user;
    LnvResult (*set_clipboard_text)(void *user, const char *utf8);
    LnvResult (*get_clipboard_text)(void *user, LnvStrBuf *out);
    LnvResult (*set_cursor)(void *user, LnvSystemCursor cursor);
    LnvResult (*set_text_input)(void *user, bool enabled, LnvRect caret);   /* main viewport DIP */
    LnvResult (*open_url)(void *user, const char *url);
    void (*request_frame)(void *user);                                      /* [any-thread] */
    /* Optional secondary-viewport callbacks (RFC-0023 §2.7 / §2.7.1; checked via LNV_DESC_HAS).
     * `placement_hint` carries `x`/`y` in RFC-0026 virtual desktop coordinates (may be negative)
     * and `w`/`h` in DIP. */
    LnvResult (*create_floating_window)(void *user, const char *title_utf8, LnvRect placement_hint,
                                        LnvViewportId viewport, uint64_t *out_host_win_id);
    void (*destroy_floating_window)(void *user, uint64_t host_win_id);
    LnvResult (*set_text_input_viewport)(void *user, LnvViewportId viewport, bool enabled, LnvRect caret_dip);
    /* Optional extended text-input callback (RFC-0025 §5.2; checked via LNV_DESC_HAS).
     * @stability experimental */
    LnvResult (*set_text_input_ex)(void *user, LnvViewportId viewport, const LnvTextInputConfig *cfg);
    /* Optional floating-window title update callback (RFC-0028 §8.5; checked via LNV_DESC_HAS).
     * @stability experimental */
    void (*set_floating_window_title)(void *user, uint64_t host_win_id, const char *title_utf8);
    /* Optional (checked via LNV_DESC_HAS): is there text to paste? Answer without reading it: iOS asks the user before it lets a program
     * read what another has copied. NULL: "Paste" in the menu of a text field can always be chosen.
     * @stability experimental */
    bool (*has_clipboard_text)(void *user);
} LnvUiHostServices;

/**
 * @thread any-thread
 * @ownership None.
 * @return A zeroed LnvUiHostServices with `size` set; fill in what the host can do.
 * @stability experimental
 */
LNV_INLINE LnvUiHostServices lnv_ui_host_services_default(void)
{
    LnvUiHostServices d;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    return d;
}

/* ==== Value Types & Property Metadata (RFC-0011 §4) ========================================== */

typedef uint32_t LnvValueType;
#define LNV_VALUE_NONE 0u
#define LNV_VALUE_BOOL 1u
#define LNV_VALUE_INT32 2u
#define LNV_VALUE_FLOAT 3u
#define LNV_VALUE_LENGTH 4u
#define LNV_VALUE_COLOR 5u          /* LnvColor8, straight alpha, sRGB */
#define LNV_VALUE_STRING 6u         /* UTF-8 */
#define LNV_VALUE_ENUM 7u           /* index into the property's value names */
#define LNV_VALUE_FLAGS 8u          /* bit i = value name i */
#define LNV_VALUE_THICKNESS 9u
#define LNV_VALUE_CORNER_RADII 10u  /* LnvCornerRadii (render2d.h) */
#define LNV_VALUE_SIZE 11u          /* LnvVec2, DIP */
#define LNV_VALUE_POINT 12u         /* LnvVec2, DIP */
#define LNV_VALUE_TRANSFORM 13u     /* LnvMat3, render transform (does not affect layout) */
#define LNV_VALUE_IMAGE 14u         /* LnvRender2DImage, borrowed: the application keeps it alive */
#define LNV_VALUE_BRUSH 15u         /* LnvPaint; gradient points in the node's unit box (0..1) */
#define LNV_VALUE_DURATION 16u      /* int64 ns */
#define LNV_VALUE_EASING 17u        /* LnvEasing (animation.h) */
#define LNV_VALUE_NODE 18u
#define LNV_VALUE_COMMAND 19u
#define LNV_VALUE_TRACKS 20u        /* grid track list */
#define LNV_VALUE_SHADOWS 21u       /* list of LnvUiShadow */
#define LNV_VALUE_FILTERS 22u       /* list of LnvFilterOp (render2d.h) */
/* A color that sRGB does not have, or that is brighter than white, from lnv_value_color_wide. For properties and theme tokens of the
 * types COLOR and BRUSH; a BRUSH becomes lnv_paint_wide of it. @stability experimental */
#define LNV_VALUE_COLOR_WIDE 23u

typedef uint32_t LnvLengthUnit;
#define LNV_UNIT_DP 0u              /* DIP (default) */
#define LNV_UNIT_PX 1u              /* physical pixels */
#define LNV_UNIT_PERCENT 2u         /* of the parent's available space on that axis */
#define LNV_UNIT_EM 3u              /* of the node's effective font size */
#define LNV_UNIT_FILL 4u            /* share of the remaining space; value = weight (1 = "fill", 2 = "2*") */
#define LNV_UNIT_AUTO 5u            /* size to content ("wrap" / "auto"); value ignored */

typedef struct LnvLength {
    float value;
    LnvLengthUnit unit;
} LnvLength;

typedef struct LnvThickness {
    float left, top, right, bottom;   /* DIP */
} LnvThickness;

typedef struct LnvGridTrack {
    LnvLength size;                   /* DP/PX, AUTO, or FILL(weight) */
    float min_size, max_size;         /* DIP; 0 and INFINITY = unconstrained */
    const char *shared_group;         /* tracks with the same group get the same size across grids; NULL = none */
} LnvGridTrack;

#define LNV_UI_MAX_SHADOWS 8u
#define LNV_UI_SHADOW_INSET 0x1u    /* inside the border box, over the background and under the border */

/** One shadow of a control. Array element, so without a `size`. @stability experimental */
typedef struct LnvUiShadow {
    LnvVec2 offset;                 /* DIP */
    float blur;                     /* as in LnvBoxShadow: CSS blur radius in DIP, sigma = blur / 2, >= 0 */
    float spread;                   /* DIP; grows the shape, negative shrinks it; for INSET it narrows the opening */
    LnvColor8 color;
    uint32_t flags;                 /* LNV_UI_SHADOW_INSET */
} LnvUiShadow;

typedef struct LnvValue {
    LnvValueType type;
    union {
        bool b;
        int32_t i;
        float f;
        LnvLength length;
        LnvColor8 color;
        struct {
            const char *ptr;
            size_t len;
        } str;
        uint32_t bits;                /* ENUM, FLAGS */
        LnvThickness thickness;
        LnvCornerRadii radii;
        LnvVec2 vec2;
        LnvMat3 transform;
        LnvRender2DImage image;
        LnvPaint brush;
        int64_t duration_ns;
        LnvEasing easing;
        LnvNode node;
        LnvCommand command;
        struct {
            const LnvGridTrack *items;
            uint32_t count;
        } tracks;
        struct {
            const LnvUiShadow *items;   /* the first one lies on top, as in CSS; @stability experimental */
            uint32_t count;             /* 0..LNV_UI_MAX_SHADOWS */
        } shadows;
        struct {
            const LnvFilterOp *items;   /* applied in order; @stability experimental */
            uint32_t count;             /* 0..LNV_CANVAS_MAX_LAYER_FILTERS */
        } filters;
        struct {
            LnvColor color;             /* linear, straight alpha; @stability experimental */
            LnvColor8 nearest;          /* what is drawn where only sRGB can be: lnv_color_fit_srgb8 of it */
        } wide;
    } u;
} LnvValue;

LNV_INLINE LnvLength lnv_length(float value, LnvLengthUnit unit)
{
    LnvLength l;
    l.value = value;
    l.unit = unit;
    return l;
}
LNV_INLINE LnvLength lnv_length_dp(float dp) { return lnv_length(dp, LNV_UNIT_DP); }
LNV_INLINE LnvLength lnv_length_auto(void) { return lnv_length(0.0f, LNV_UNIT_AUTO); }
LNV_INLINE LnvLength lnv_length_fill(float weight) { return lnv_length(weight, LNV_UNIT_FILL); }

LNV_INLINE LnvThickness lnv_thickness(float left, float top, float right, float bottom)
{
    LnvThickness t;
    t.left = left;
    t.top = top;
    t.right = right;
    t.bottom = bottom;
    return t;
}
LNV_INLINE LnvThickness lnv_thickness_all(float v) { return lnv_thickness(v, v, v, v); }

LNV_INLINE LnvValue lnv_value_bool(bool v)
{
    LnvValue out;
    out.type = LNV_VALUE_BOOL;
    out.u.b = v;
    return out;
}
LNV_INLINE LnvValue lnv_value_int(int32_t v)
{
    LnvValue out;
    out.type = LNV_VALUE_INT32;
    out.u.i = v;
    return out;
}
LNV_INLINE LnvValue lnv_value_float(float v)
{
    LnvValue out;
    out.type = LNV_VALUE_FLOAT;
    out.u.f = v;
    return out;
}
LNV_INLINE LnvValue lnv_value_length(LnvLength v)
{
    LnvValue out;
    out.type = LNV_VALUE_LENGTH;
    out.u.length = v;
    return out;
}
LNV_INLINE LnvValue lnv_value_color(LnvColor8 v)
{
    LnvValue out;
    out.type = LNV_VALUE_COLOR;
    out.u.color = v;
    return out;
}
LNV_INLINE LnvValue lnv_value_string(const char *ptr, size_t len)
{
    LnvValue out;
    out.type = LNV_VALUE_STRING;
    out.u.str.ptr = ptr;
    out.u.str.len = len;
    return out;
}
LNV_INLINE LnvValue lnv_value_enum(uint32_t v)
{
    LnvValue out;
    out.type = LNV_VALUE_ENUM;
    out.u.bits = v;
    return out;
}
LNV_INLINE LnvValue lnv_value_flags(uint32_t v)
{
    LnvValue out;
    out.type = LNV_VALUE_FLAGS;
    out.u.bits = v;
    return out;
}
LNV_INLINE LnvValue lnv_value_thickness(LnvThickness v)
{
    LnvValue out;
    out.type = LNV_VALUE_THICKNESS;
    out.u.thickness = v;
    return out;
}
LNV_INLINE LnvValue lnv_value_command(LnvCommand cmd)
{
    LnvValue out;
    out.type = LNV_VALUE_COMMAND;
    out.u.command = cmd;
    return out;
}
LNV_INLINE LnvValue lnv_value_brush(LnvPaint brush)
{
    LnvValue out;
    out.type = LNV_VALUE_BRUSH;
    out.u.brush = brush;
    return out;
}
/**
 * A picture, for LNV_PROP_SOURCE of an Image.
 * @thread any-thread
 * @ownership Borrows the image: it must live until the property has another value. `{0}`: none.
 * @return The value.
 * @stability stable
 */
LNV_INLINE LnvValue lnv_value_image(LnvRender2DImage image)
{
    LnvValue out;
    out.type = LNV_VALUE_IMAGE;
    out.u.image = image;
    return out;
}
/**
 * A color of any gamut and brightness, for a property or a theme token of the type COLOR or BRUSH, for example
 * lnv_value_color_wide(lnv_color_p3(1.0f, 0.3f, 0.1f, 1.0f)). What a node itself draws - its `background` and border, the text of a
 * Text - has this color in a window with LnvWindowDesc::color on a display that can show it. Everywhere else, and in what the
 * built-in controls draw inside of them, it is `nearest`.
 * @param color Linear, straight alpha; the components must be finite and alpha within 0 to 1.
 * @thread any-thread
 * @ownership Value argument.
 * @return The value. lnv_node_set refuses it with LNV_ERR_INVALID_ARGUMENT if `color` is not as above.
 * @stability experimental
 */
LNV_INLINE LnvValue lnv_value_color_wide(LnvColor color)
{
    LnvValue out;
    out.type = LNV_VALUE_COLOR_WIDE;
    out.u.wide.color = color;
    out.u.wide.nearest = lnv_color_fit_srgb8(color);
    return out;
}
/** Shadows of a control, copied by lnv_node_set; count 0 = none. @stability experimental */
LNV_INLINE LnvValue lnv_value_shadows(const LnvUiShadow *items, uint32_t count)
{
    LnvValue out;
    out.type = LNV_VALUE_SHADOWS;
    out.u.shadows.items = items;
    out.u.shadows.count = count;
    return out;
}
/** Filters of a node or of what is behind it, copied by lnv_node_set; count 0 = none. The texture of a
 * LNV_FILTER_COLOR_LUT is borrowed: keep it until the value has changed or the node is gone. @stability experimental */
LNV_INLINE LnvValue lnv_value_filters(const LnvFilterOp *items, uint32_t count)
{
    LnvValue out;
    out.type = LNV_VALUE_FILTERS;
    out.u.filters.items = items;
    out.u.filters.count = count;
    return out;
}

typedef uint32_t LnvPropFlags;
#define LNV_PROP_AFFECTS_MEASURE 0x01u
#define LNV_PROP_AFFECTS_ARRANGE 0x02u
#define LNV_PROP_AFFECTS_RENDER 0x04u
#define LNV_PROP_AFFECTS_SEMANTICS 0x08u
#define LNV_PROP_INHERITS 0x10u       /* font, foreground, direction, lang */
#define LNV_PROP_BINDABLE 0x20u
#define LNV_PROP_ANIMATABLE 0x40u
#define LNV_PROP_ATTACHED 0x80u       /* defined by a container, set on its children ("Grid.row") */

typedef struct LnvPropertyInfo {
    const char *name;                 /* camelCase; attached: "Grid.row" */
    LnvValueType type;
    LnvPropFlags flags;
    LnvWidgetClassId owner;           /* class that declares it */
    LnvValue default_value;
    const char *const *value_names;   /* ENUM / FLAGS */
    uint32_t value_name_count;
    float min_value, max_value;       /* numeric types; -INFINITY / INFINITY = none */
} LnvPropertyInfo;

typedef uint32_t LnvValueSource;
#define LNV_SOURCE_DEFAULT 0u
#define LNV_SOURCE_INHERITED 1u
#define LNV_SOURCE_STYLE_TYPE 2u
#define LNV_SOURCE_STYLE_CLASS 3u
#define LNV_SOURCE_STYLE_STATE 4u
#define LNV_SOURCE_LOCAL 5u
#define LNV_SOURCE_BINDING 6u
#define LNV_SOURCE_ANIMATION 7u
#define LNV_SOURCE_MACHINE 8u         /* a state machine (ui_machine.h): above LNV_SOURCE_BINDING, below LNV_SOURCE_ANIMATION */

/* ==== Layout, Semantics, Events, States & Theme Shared Types (RFC-0011 §5–§11) =============== */

typedef struct LnvConstraints {
    float min_width, max_width, min_height, max_height;   /* DIP */
} LnvConstraints;

typedef struct LnvMeasureResult {
    LnvVec2 size;
    float baseline;                   /* NaN = none */
} LnvMeasureResult;

#define LNV_ROUTING_DIRECT 0u
#define LNV_ROUTING_BUBBLE 1u
#define LNV_ROUTING_TUNNEL_BUBBLE 2u

#define LNV_PHASE_TUNNEL 0u
#define LNV_PHASE_TARGET 1u
#define LNV_PHASE_BUBBLE 2u

typedef struct LnvUiEvent {
    LnvUiEventType type;
    uint32_t phase;
    LnvNode target;                   /* original target */
    LnvNode current;                  /* node whose handler runs */
    int64_t timestamp_ns;             /* that of `input`; without one that of the frame, as in SCROLL, TIMER, LONG_PRESS and the changes of
                                       * a value; 0 for FOCUS_GAINED, FOCUS_LOST and lnv_ui_dispatch (lnv_ui_time_ns has the time) */
    LnvVec2 position;                 /* pointer events: in `current`'s local space, DIP; else 0 */
    const LnvEvent *input;            /* the input event, NULL if synthesized */
    const void *args;                 /* per type; NULL if none */
    bool handled;
} LnvUiEvent;

typedef void (*LnvUiHandlerFn)(LnvUi *ui, LnvUiEvent *event, void *user);
#define LNV_HANDLER_PREVIEW 0x1u      /* run in the tunnel phase */
#define LNV_HANDLER_HANDLED_TOO 0x2u  /* run even if an earlier handler set handled */

typedef uint32_t LnvFocusReason;
#define LNV_FOCUS_PROGRAM 0u
#define LNV_FOCUS_POINTER 1u
#define LNV_FOCUS_TAB 2u
#define LNV_FOCUS_ARROW 3u

typedef uint32_t LnvFocusMove;
#define LNV_FOCUS_NEXT 0u
#define LNV_FOCUS_PREV 1u
#define LNV_FOCUS_LEFT 2u
#define LNV_FOCUS_RIGHT 3u
#define LNV_FOCUS_UP 4u
#define LNV_FOCUS_DOWN 5u

typedef struct LnvFocusEventArgs {
    LnvFocusReason reason;
} LnvFocusEventArgs;

typedef struct LnvClickEventArgs {
    LnvPointerButton button;
    uint32_t clicks;
    LnvKeyMods mods;
} LnvClickEventArgs;

typedef struct LnvDragEventArgs {
    LnvVec2 start;                    /* viewport DIP */
    LnvVec2 current;                  /* viewport DIP */
    LnvVec2 delta;                    /* cumulative displacement from start, DIP */
    LnvPointerType pointer_type;
    uint64_t pointer_id;
} LnvDragEventArgs;

/**
 * LNV_UI_EVENT_PINCH: two fingers move apart or together, on a touch screen or a touchpad (RFC-0025 §8.3).
 * A handler for it, or for ROTATE, on a node takes the fingers away from what they were scrolling around or inside that node.
 * @stability experimental
 */
typedef struct LnvPinchEventArgs {
    LnvGesturePhase phase;            /* one BEGIN, any number of UPDATE, one END or CANCEL */
    uint32_t finger_count;
    LnvVec2 center;                   /* between the fingers, DIP in the node whose handler runs; it can move without `scale` */
    float scale;                      /* since the last event; 1 in all but UPDATE */
    float total_scale;                /* since BEGIN */
} LnvPinchEventArgs;

/** LNV_UI_EVENT_ROTATE: two fingers turn, also while they pinch (RFC-0025 §8.3). @stability experimental */
typedef struct LnvRotateEventArgs {
    LnvGesturePhase phase;
    uint32_t finger_count;
    LnvVec2 center;                   /* as in LnvPinchEventArgs */
    float rotation_rad;               /* since the last event; positive = counter-clockwise */
    float total_rad;                  /* since BEGIN; goes on beyond a full turn */
} LnvRotateEventArgs;

/**
 * LNV_UI_EVENT_SWIPE: a quick stroke of one finger that nothing has scrolled or dragged with, sent once when the finger is
 * lifted (RFC-0025 §8.3).
 * @stability experimental
 */
typedef struct LnvSwipeEventArgs {
    LnvSwipeDirection direction;      /* on the screen */
    uint32_t finger_count;
    LnvVec2 center;                   /* where the finger was lifted, DIP in the node whose handler runs */
    LnvVec2 velocity;                 /* DIP per second */
} LnvSwipeEventArgs;

typedef struct LnvScrollEventArgs {
    LnvVec2 offset;                   /* new scroll offset, DIP */
    LnvVec2 delta;                    /* change from previous offset, DIP */
} LnvScrollEventArgs;

typedef struct LnvValueChangedEventArgs {
    LnvPropId property;
    /* May be LNV_VALUE_NONE for large-document widgets (e.g. TextArea LNV_PROP_TEXT) to avoid
     * copying whole documents per keystroke; read current content via lnv_node_get (RFC-0023 §11). */
    LnvValue old_value;
    LnvValue new_value;
} LnvValueChangedEventArgs;

#define LNV_MOD_PRIMARY 0x100u        /* Ctrl on Windows and Linux, Command (SUPER) on macOS */

typedef struct LnvShortcut {
    LnvKey key;
    LnvKeyMods mods;
} LnvShortcut;

typedef void (*LnvCommandFn)(LnvUi *ui, LnvCommand command, void *user);

#define LNV_UI_MAX_COMMANDS          4096u
#define LNV_UI_MAX_COMMAND_LISTENERS 64u
#define LNV_UI_MAX_COMMAND_STR_BYTES 256u

typedef struct LnvCommandDesc {
    uint32_t size;
    const char *name;                 /* "file.save"; unique within its scope (1..256B UTF-8, no control chars) */
    const char *label;                /* display text; may contain the mnemonic '&' (0..256B UTF-8) */
    LnvShortcut shortcut;             /* default first-stroke shortcut; key 0 = none */
    LnvNode scope;                    /* {0} = whole UI; otherwise active while focus is inside scope */
    LnvCommandFn execute;
    void *user;
    /* ---- RFC-0028 §1 tail extensions (read via LNV_DESC_HAS; @stability experimental) ---- */
    LnvShortcut shortcut_second;      /* default second-stroke shortcut (key 0 = single-stroke; requires shortcut.key != 0) */
    const char *icon_name;            /* default NULL; built-in or registered icon name (<= 128B UTF-8, copied) */
    bool checkable;                   /* default false; toggle/radio command */
    bool checked;                     /* default false; initial checked state (ignored when !checkable) */
    const char *radio_group;          /* default NULL; non-NULL mutually-exclusive group in same scope (<= 128B) */
    const char *category;             /* default NULL; display category e.g. "File"/"View" (<= 128B, copied) */
} LnvCommandDesc;

LNV_INLINE LnvCommandDesc lnv_command_desc_default(void)
{
    LnvCommandDesc d;
    d.size = (uint32_t)sizeof(LnvCommandDesc);
    d.name = NULL;
    d.label = NULL;
    d.shortcut.key = LNV_KEY_UNKNOWN;
    d.shortcut.mods = 0u;
    d.scope.id = 0u;
    d.execute = NULL;
    d.user = NULL;
    d.shortcut_second.key = LNV_KEY_UNKNOWN;
    d.shortcut_second.mods = 0u;
    d.icon_name = NULL;
    d.checkable = false;
    d.checked = false;
    d.radio_group = NULL;
    d.category = NULL;
    return d;
}

typedef uint32_t LnvStates;
#define LNV_STATE_HOVER 0x01u         /* managed by UI */
#define LNV_STATE_PRESSED 0x02u       /* managed by UI */
#define LNV_STATE_FOCUSED 0x04u       /* managed by UI */
#define LNV_STATE_FOCUS_VISIBLE 0x08u /* managed by UI */
#define LNV_STATE_DISABLED 0x10u      /* managed by UI (enabled property, disabled command) */
#define LNV_STATE_CHECKED 0x20u       /* set by widgets or the application */
#define LNV_STATE_SELECTED 0x40u
#define LNV_STATE_INVALID 0x80u
#define LNV_STATE_DROP_TARGET 0x100u  /* managed by UI: something is dragged over the node, and it will take it */
#define LNV_STATE_DRAGGED 0x200u      /* managed by UI: the node is being dragged */
#define LNV_STATE_CUSTOM_FIRST 0x10000u   /* bits 16..31: declared by custom widgets */

typedef uint32_t LnvSemanticRole;
#define LNV_ROLE_GENERIC 0u
#define LNV_ROLE_GROUP 1u
#define LNV_ROLE_WINDOW 2u
#define LNV_ROLE_TEXT 3u
#define LNV_ROLE_IMAGE 4u
#define LNV_ROLE_BUTTON 5u
#define LNV_ROLE_CHECKBOX 6u
#define LNV_ROLE_RADIO 7u
#define LNV_ROLE_SWITCH 8u
#define LNV_ROLE_SLIDER 9u
#define LNV_ROLE_PROGRESS 10u
#define LNV_ROLE_TEXT_FIELD 11u
#define LNV_ROLE_SCROLL_VIEW 12u
#define LNV_ROLE_TOOLTIP 13u
#define LNV_ROLE_LINK 14u
#define LNV_ROLE_LIST 15u
#define LNV_ROLE_CANVAS 16u
#define LNV_ROLE_LIST_ITEM 17u
#define LNV_ROLE_SPLITTER 18u
#define LNV_ROLE_MENU 19u
#define LNV_ROLE_MENU_ITEM 20u
#define LNV_ROLE_SEPARATOR 21u
#define LNV_ROLE_DIALOG 22u
#define LNV_ROLE_TAB_LIST 23u
#define LNV_ROLE_TAB 24u
#define LNV_ROLE_TAB_PANEL 25u
#define LNV_ROLE_TEXT_AREA 26u
#define LNV_ROLE_COMBO_BOX 27u
#define LNV_ROLE_TOAST 28u
#define LNV_ROLE_TREE 29u
#define LNV_ROLE_TREE_ITEM 30u
#define LNV_ROLE_TABLE 31u
#define LNV_ROLE_TABLE_ROW 32u
#define LNV_ROLE_TABLE_CELL 33u
#define LNV_ROLE_TABLE_HEADER 34u
#define LNV_ROLE_DOCK_SPACE 35u
#define LNV_ROLE_GRAPH 36u
#define LNV_ROLE_SPIN_BUTTON 37u
#define LNV_ROLE_MENU_BAR 38u   /* RFC-0028 §2.3 */
#define LNV_ROLE_TOOL_BAR 39u   /* RFC-0028 §3.1 */
#define LNV_ROLE_STATUS_BAR 40u /* RFC-0028 §3.2 */

#define LNV_SEM_STATE_CHECKED 0x001u
#define LNV_SEM_STATE_MIXED 0x002u
#define LNV_SEM_STATE_EXPANDED 0x004u
#define LNV_SEM_STATE_DISABLED 0x008u
#define LNV_SEM_STATE_READ_ONLY 0x010u
#define LNV_SEM_STATE_REQUIRED 0x020u
#define LNV_SEM_STATE_INVALID 0x040u
#define LNV_SEM_STATE_SELECTED 0x080u
#define LNV_SEM_STATE_FOCUSED 0x100u
#define LNV_SEM_STATE_FOCUSABLE 0x200u
#define LNV_SEM_STATE_HIDDEN 0x400u

#define LNV_SEM_ACTION_CLICK 0x01u
#define LNV_SEM_ACTION_FOCUS 0x02u
#define LNV_SEM_ACTION_INCREMENT 0x04u
#define LNV_SEM_ACTION_DECREMENT 0x08u
#define LNV_SEM_ACTION_SET_VALUE 0x10u
#define LNV_SEM_ACTION_SCROLL_INTO_VIEW 0x20u
#define LNV_SEM_ACTION_EXPAND 0x40u
#define LNV_SEM_ACTION_COLLAPSE 0x80u
#define LNV_SEM_ACTION_SELECT 0x100u    /* Select a ListItem / Tab / RadioButton (RFC-0017 §2.2) */
#define LNV_SEM_ACTION_DESELECT 0x200u  /* Remove from multi-selection (RFC-0017 §2.2) */
#define LNV_SEM_ACTION_SCROLL 0x400u    /* Scroll container; arg = Vec2(h_pct, v_pct) in [0,100] or -1 = unchanged */
#define LNV_SEM_ACTION_MOVE_BACKWARD 0x800u /* A row of a list with canReorder: one place towards the start (RFC-0040 §8.3) */
#define LNV_SEM_ACTION_MOVE_FORWARD 0x1000u /* One place towards the end; both move the whole selection if it is in that */

typedef struct LnvSemantics {
    LnvSemanticRole role;
    const char *name;
    const char *description;
    const char *value_text;
    float value, min_value, max_value;   /* NaN = none */
    uint32_t states;
    uint32_t actions;
    LnvNode labelled_by;
} LnvSemantics;

/* ==== Extended Semantics, Virtual Children & Delta Events (RFC-0017 §2-§3) =================== */

/**
 * Identifies a semantic tree node (RFC-0017 §2.1):
 * - `sub_id == 0`: primary semantic node corresponding directly to UI node `node`.
 * - `sub_id != 0`: widget-owned virtual child under `node` (e.g. SplitView splitter 1..N,
 *   TabView tab header 1..N). Virtual `sub_id`s must be non-zero, and that of the same logical sub-item
 *   must stay the same while it is in view (ui_custom.h: rows without end).
 * Zero-initialized `{ {0}, 0, 0 }` is always invalid.
 */
typedef struct LnvSemanticId {
    LnvNode node;
    uint32_t sub_id;
    uint32_t reserved; /* must be 0 */
} LnvSemanticId;

LNV_INLINE LnvSemanticId lnv_semantic_id_node(LnvNode node)
{
    LnvSemanticId id;
    id.node = node;
    id.sub_id = 0u;
    id.reserved = 0u;
    return id;
}

LNV_INLINE LnvSemanticId lnv_semantic_id_virtual(LnvNode owner, uint32_t sub_id)
{
    LnvSemanticId id;
    id.node = owner;
    id.sub_id = sub_id;
    id.reserved = 0u;
    return id;
}

LNV_INLINE bool lnv_semantic_id_is_null(LnvSemanticId id) { return id.node.id == 0u; }

LNV_INLINE bool lnv_semantic_id_equal(LnvSemanticId a, LnvSemanticId b)
{
    return a.node.id == b.node.id && a.sub_id == b.sub_id;
}

typedef uint32_t LnvLiveRegion;
#define LNV_LIVE_OFF 0u       /* default: not a live region */
#define LNV_LIVE_POLITE 1u    /* announce when idle (UIA LiveSetting::Polite) */
#define LNV_LIVE_ASSERTIVE 2u /* interrupt current speech (UIA LiveSetting::Assertive) */

typedef uint32_t LnvSemanticFlags;
#define LNV_SEM_FLAG_IS_MODAL 0x01u    /* Modal dialog (UIA WindowPattern::IsModal) */
#define LNV_SEM_FLAG_IS_PASSWORD 0x02u /* Masked password input (UIA IsPasswordPropertyId) */
#define LNV_SEM_FLAG_MULTISELECT 0x04u /* Container allows multiple selected items */
#define LNV_SEM_FLAG_HORIZONTAL 0x08u  /* Horizontal orientation (Slider / SplitView / ScrollView / TabList) */
#define LNV_SEM_FLAG_VERTICAL 0x10u    /* Vertical orientation */
#define LNV_SEM_FLAG_CHECKABLE 0x20u   /* Button or menu item that can be checked, whether currently checked or not; roles like CheckBox and Switch need not set it */

typedef struct LnvSemanticInfo {
    uint32_t size;               /* caller sets = sizeof(LnvSemanticInfo) before calling */
    LnvSemantics base;           /* existing RFC-0011 fields */
    LnvRect bounds_dip;          /* bounding rectangle in window DIP coordinates (0-sized if unarranged) */
    float step;                  /* range increment/decrement step (NaN = none) */
    uint32_t set_size;           /* total logical collection count (0 = not in a set) */
    uint32_t pos_in_set;         /* 1-based logical position in set (0 = unknown) */
    LnvLiveRegion live_region;   /* LNV_LIVE_* */
    LnvSemanticId controls;      /* target controlled by this element ({0} = none; e.g. Tab -> TabPanel) */
    LnvSemanticFlags flags;      /* LNV_SEM_FLAG_* */

    /* Scroll state (ScrollView / ListView): -1.0f = not scrollable on that axis, else [0.0, 100.0] */
    float scroll_h_percent;
    float scroll_v_percent;
    float scroll_h_view_percent; /* visible viewport size as percentage [0.0, 100.0] */
    float scroll_v_view_percent;

    /* Text selection / caret state (TextField / TextArea): UTF-8 byte offsets into `base.value_text` */
    uint32_t text_sel_start;
    uint32_t text_sel_end;
    bool has_text_selection;

    /* Tree / table hierarchy & grid coordinates (RFC-0023 §1.4; 1-based, 0 = N/A or unknown) */
    uint32_t level;                 /* LNV_ROLE_TREE_ITEM: how deep; anything else: accessibleHeading, 1 to 6 (RFC-0059 §2.6) */
    uint32_t row_index;
    uint32_t col_index;
    uint32_t row_count;
    uint32_t col_count;

    /* Owning viewport ID (RFC-0023 §2.7.1; LNV_VIEWPORT_MAIN for main window). */
    LnvViewportId viewport;
} LnvSemanticInfo;

LNV_INLINE LnvSemanticInfo lnv_semantic_info_init(void)
{
    LnvSemanticInfo info;
    memset(&info, 0, sizeof(info));
    info.size = (uint32_t)sizeof(LnvSemanticInfo);
    return info;
}

typedef uint32_t LnvSemanticEventKind;
#define LNV_SEM_EVENT_FOCUS_CHANGED 1u     /* Keyboard/semantic focus moved to `id` (`{0}` = blur) */
#define LNV_SEM_EVENT_VALUE_CHANGED 2u     /* Numeric value / value_text changed on `id` */
#define LNV_SEM_EVENT_STATE_CHANGED 3u     /* Checked / expanded / selected / disabled / invalid / hidden changed */
#define LNV_SEM_EVENT_NAME_CHANGED 4u      /* Accessible name or description changed */
#define LNV_SEM_EVENT_STRUCTURE_CHANGED 5u /* Semantic children added/removed/reordered under `id` */
#define LNV_SEM_EVENT_TEXT_SEL_CHANGED 6u  /* TextField caret or selection range changed */
#define LNV_SEM_EVENT_LIVE_REGION 7u       /* Live region content changed or explicit announcement */
#define LNV_SEM_EVENT_NODE_DESTROYED 8u    /* Semantic node destroyed/detached (bridge must disconnect provider) */

#define LNV_UI_MAX_SEMANTIC_EVENTS 4096u
#define LNV_UI_MAX_ANNOUNCE_BYTES 1024u

typedef struct LnvSemanticEvent {
    LnvSemanticEventKind kind;
    LnvSemanticId id;           /* affected semantic node */
    LnvSemanticId parent_id;    /* parent for STRUCTURE_CHANGED / NODE_DESTROYED ({0} if unknown) */
    uint32_t old_states;        /* valid for STATE_CHANGED */
    uint32_t new_states;        /* valid for STATE_CHANGED */
    LnvLiveRegion live_region;  /* valid for LIVE_REGION */
    const char *announcement;   /* valid for LIVE_REGION; borrowed for the duration of callback */
} LnvSemanticEvent;

typedef void (*LnvSemanticObserverFn)(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user);

typedef struct LnvSemanticEventV2 {
    uint32_t size;             /* = sizeof(LnvSemanticEventV2) */
    LnvViewportId viewport;    /* owning viewport ID (including pre-destroy viewport for NODE_DESTROYED) */
    LnvSemanticEvent base;     /* existing RFC-0017 event payload */
} LnvSemanticEventV2;

typedef void (*LnvSemanticObserverV2Fn)(LnvUi *ui, const LnvSemanticEventV2 *events,
                                        uint32_t count, void *user);

/* ==== Data Binding & Store Types (RFC-0011 §9) =============================================== */

typedef struct LnvModel LnvModel;
typedef void (*LnvModelChangedFn)(void *user, const char *path);

typedef struct LnvModelVtbl {
    uint32_t size;
    /* LNV_ERR_NOT_FOUND: there is no such value. LNV_ERR_OUT_OF_MEMORY: there is no telling now; a `when` or `Repeat` of a
     * layout stays as it is and asks again in the next update, and a layout that is being made is not made. */
    LnvResult (*get)(LnvModel *model, const char *path, LnvValue *out_value);
    /* Afterwards `get` has the new value, or what the model has made of it. `fn` can be called later, but a model that also stores it later
     * loses text that is dragged from one control to another one with the same value. */
    LnvResult (*set)(LnvModel *model, const char *path, const LnvValue *value);
    /* `path` is valid only for the duration of this call; a model that needs it later must copy it. */
    LnvResult (*subscribe)(LnvModel *model, const char *path, LnvModelChangedFn fn, void *user, uint64_t *out_token);
    void (*unsubscribe)(LnvModel *model, uint64_t token);
} LnvModelVtbl;

/** @thread any-thread @ownership None. @return A zeroed LnvModelVtbl with `size` set. @stability experimental */
LNV_INLINE LnvModelVtbl lnv_model_vtbl_default(void)
{
    LnvModelVtbl d;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    return d;
}

struct LnvModel {
    const LnvModelVtbl *vtbl;         /* embed as the first member of your model */
};

typedef struct LnvStoreDesc {
    uint32_t size;
    uint32_t initial_capacity;
} LnvStoreDesc;

LNV_INLINE LnvStoreDesc lnv_store_desc_default(void)
{
    LnvStoreDesc d;
    d.size = (uint32_t)sizeof(LnvStoreDesc);
    d.initial_capacity = 0u;
    return d;
}

typedef uint32_t LnvBindingMode;
#define LNV_BINDING_ONE_WAY 0u        /* model -> property (default) */
#define LNV_BINDING_TWO_WAY 1u        /* and property -> model when the widget changes it */
#define LNV_BINDING_ONE_TIME 2u

typedef LnvResult (*LnvBindingConvertFn)(void *user, const LnvValue *in, LnvValue *out, bool to_model);

typedef struct LnvBindingDesc {
    uint32_t size;
    LnvModel *model;                  /* borrowed; must outlive the binding */
    const char *path;
    LnvBindingMode mode;
    LnvBindingConvertFn convert;      /* NULL = values must already have the property's type */
    void *user;
} LnvBindingDesc;

LNV_INLINE LnvBindingDesc lnv_binding_desc_default(void)
{
    LnvBindingDesc d;
    d.size = (uint32_t)sizeof(LnvBindingDesc);
    d.model = NULL;
    d.path = NULL;
    d.mode = LNV_BINDING_ONE_WAY;
    d.convert = NULL;
    d.user = NULL;
    return d;
}

/* ==== Popup / Overlay Types (RFC-0011 §10) =================================================== */

typedef uint32_t LnvPopupPlacement;
#define LNV_POPUP_BELOW 0u            /* below anchor, aligned to its leading edge (left in LTR, right in RTL) */
#define LNV_POPUP_ABOVE 1u            /* above anchor, aligned to its leading edge (left in LTR, right in RTL) */
#define LNV_POPUP_START 2u            /* left in LTR */
#define LNV_POPUP_END 3u
#define LNV_POPUP_CENTER 4u           /* centered in the viewport (dialogs) */
#define LNV_POPUP_POINTER 5u          /* at the last pointer position (context menus, tooltips) */

#define LNV_POPUP_MODAL 0x1u          /* block input to everything below; focus scope */
#define LNV_POPUP_LIGHT_DISMISS 0x2u  /* close on outside pointer down or Escape */
#define LNV_POPUP_NO_FOCUS 0x4u       /* do not take focus (tooltips) */
#define LNV_POPUP_SCRIM 0x8u          /* draw viewport backdrop scrim using effective theme color.scrim (RFC-0014) */

typedef uint32_t LnvPopupCloseReason;
#define LNV_POPUP_CLOSE_PROGRAM 0u
#define LNV_POPUP_CLOSE_OUTSIDE 1u
#define LNV_POPUP_CLOSE_ESCAPE 2u

typedef struct LnvPopupClosedEventArgs {
    LnvPopupCloseReason reason;
} LnvPopupClosedEventArgs;

typedef struct LnvPopupDesc {
    uint32_t size;
    LnvNode content;                  /* a detached node; attached to the overlay layer while open */
    LnvNode anchor;                   /* {0} = viewport */
    LnvPopupPlacement placement;
    LnvVec2 offset;                   /* DIP; from right to left, x counts to the left (not for CENTER and POINTER) */
    uint32_t flags;
} LnvPopupDesc;

LNV_INLINE LnvPopupDesc lnv_popup_desc_default(void)
{
    LnvPopupDesc d;
    d.size = (uint32_t)sizeof(LnvPopupDesc);
    d.content.id = 0u;
    d.anchor.id = 0u;
    d.placement = LNV_POPUP_BELOW;
    d.offset = lnv_vec2(0.0f, 0.0f);
    d.flags = 0u;
    return d;
}

typedef struct LnvThemeToken {
    const char *name;                 /* "color.accent" */
    LnvValue value;
} LnvThemeToken;

typedef struct LnvStyleSetter {
    const char *property;             /* property name */
    LnvValue value;                   /* used when token is NULL; in LnvWidgetClassDesc.default_rules also when the theme does not have
                                       * the token, or has something else by that name */
    const char *token;                /* take the value from this token */
    int64_t transition_ns;            /* > 0: animate changes caused by this rule */
    LnvEasing transition_easing;
} LnvStyleSetter;

typedef struct LnvStyleRule {
    const char *widget;               /* class name; NULL = any */
    const char *style_class;          /* NULL = none */
    LnvStates states;                 /* all of them must be set; 0 = none */
    const LnvStyleSetter *setters;
    uint32_t setter_count;
} LnvStyleRule;

typedef uint32_t LnvDensity;
#define LNV_DENSITY_REGULAR 0u
#define LNV_DENSITY_COMPACT 1u
#define LNV_DENSITY_COMFORTABLE 2u

typedef uint32_t LnvBuiltinTheme;
#define LNV_BUILTIN_THEME_LIGHT 0u
#define LNV_BUILTIN_THEME_DARK 1u
#define LNV_BUILTIN_THEME_HIGH_CONTRAST 2u

typedef struct LnvThemeDesc {
    uint32_t size;
    LnvTheme *base;                   /* retained; tokens and rules are layered on top of it; NULL = none */
    const LnvThemeToken *tokens;
    uint32_t token_count;
    const LnvStyleRule *rules;
    uint32_t rule_count;
} LnvThemeDesc;

typedef struct LnvBuiltinThemeOptions {
    uint32_t size;
    LnvColor8 accent;                 /* alpha 0 = the default (not a brand color, BRAND §4.4) */
    LnvDensity density;
} LnvBuiltinThemeOptions;

/* ==== Widget Class Descriptor & Callbacks (RFC-0011 §6) ====================================== */

typedef struct LnvWidgetSelf {
    LnvUi *ui;
    LnvNode node;
    void *state;                      /* instance state: state_size bytes, zeroed at creation */
} LnvWidgetSelf;

typedef struct LnvDragItems LnvDragItems; /* ui_drag.h */
typedef struct LnvDropPlace LnvDropPlace; /* ui_drag.h */

/**
 * What `prepare` of LnvWidgetCallbacks gets.
 *
 * lnv_ui_draw and lnv_ui_draw_viewport call `prepare` before they draw anything: once for each node that can be seen, that is one with
 * a place, not hidden, not cut off by what it is in, and inside of the window. A GPU frame is open. The widget takes a command buffer
 * of its own and submits it (lnv_gpu_acquire_command_buffer, lnv_gpu_submit): that comes before the picture of the window, whoever
 * draws it. As in `draw` nothing in the UI may be changed; for another frame call lnv_node_invalidate_render.
 *
 * When the node has not been in view for two seconds, or at once when the window of an LnvApp is minimized, there is one call with
 * `in_view` false. Destroy then what takes much memory and can be made again. There may be no open frame, so nothing can be drawn.
 * Before that, while it is only out of view for a moment, there is no call. A MirrorView that shows the node does not count: while the
 * node itself is out of view, what the mirror shows is what `draw` still has, the last picture or none.
 *
 * After a lost device the contents of textures are gone: compare lnv_gpu_device_generation with what it was when they were drawn.
 */
typedef struct LnvWidgetPrepare {
    uint32_t size;
    bool in_view;
    LnvGpuDevice *device;             /* that the UI is drawn with */
    LnvRect bounds;                   /* as `draw` gets it: node-local DIP */
    float content_scale;              /* pixels per DIP; a texture of bounds.w * content_scale pixels is as sharp as the window */
} LnvWidgetPrepare;

/**
 * Widget class callback table registered via LnvWidgetClassDesc::callbacks.
 * Always initialize with `lnv_widget_callbacks_init()` (portable across C17 and C++17, including
 * MSVC `/std:c++17`) or C99 designated initializers in C:
 *   C:   static const LnvWidgetCallbacks cb = { .size = sizeof(LnvWidgetCallbacks), .draw = my_draw };
 *   C++: LnvWidgetCallbacks cb = lnv_widget_callbacks_init(); cb.draw = my_draw;
 * Avoid positional initializer lists so optional trailing callbacks stay NULL across ABI extensions.
 *
 * `measure`, `arrange` and `draw` cannot change the UI: whatever creates, changes or removes nodes, values, models,
 * commands or popups returns LNV_ERR_PRECONDITION in there (where a comment says "layout/draw"), and does nothing. The same
 * goes for functions that only format or count something, such as `format_item` of a ComboBox. The functions of a list, tree
 * or table that create and bind its rows may change them, although they run during layout.
 *
 * `measure` and `arrange` are about the content box: padding and border of the node are outside of it, and the UI adds them to what
 * `measure` returns. `draw` gets the border box in `bounds`, always at 0, 0; background, border and shadow are drawn already, the
 * children come after it. Everything local to a node counts from the corner of its border box: `content_rect`, `bounds`,
 * LnvUiEvent.position.
 *
 * `event` is asked in the target and in the bubble phase, before the handlers of the application on the same node, and not in the
 * tunnel phase. After `true` no further node and no handler gets the event, except for those with LNV_HANDLER_HANDLED_TOO.
 *
 * The callbacks whose names begin with `semantic` answer a screen reader. The UI asks between frames, at any time, and at the end of
 * lnv_ui_update for what has been reported as changed. All but `semantic_action` only read. First
 * comes `semantics`, with everything filled in that the UI knows by itself, then `semantic_info` with sub_id 0, which begins with that
 * result. The strings that they return belong to the widget: keep them until the same callback is called again or the UI changes; one
 * buffer is enough. For a sub_id other than 0 nothing is filled in, so `bounds_dip` is needed as well: in window coordinates, that is
 * from the corner of lnv_node_window_bounds. All virtual children are children of the node itself, also the cells of a table: they are
 * not inside of their rows, but say `row_index` and `col_index`. `semantic_action` gets one of the actions that the info has, never for
 * something disabled; for sub_id 0 it can leave an action to the UI with LNV_ERR_UNSUPPORTED. `semantic_focused_sub_id` is the part
 * with the caret, and 0 for the widget itself: also when the caret is out of view, as it is not one of the virtual children then.
 *
 * What the class does not fill in is that of its base class. With LNV_WIDGET_CLASS_EXTENDS_BASE both have their say: `init` and
 * `property_changed` of the base run before those of the class, `fini` after it, and `event` of the base gets what that of the
 * class has not handled.
 */
typedef struct LnvWidgetCallbacks {
    uint32_t size;
    LnvResult (*init)(const LnvWidgetSelf *self);                                  /* may fail: node not created */
    void (*fini)(const LnvWidgetSelf *self);
    LnvMeasureResult (*measure)(const LnvWidgetSelf *self, LnvConstraints constraints);
    void (*arrange)(const LnvWidgetSelf *self, LnvRect content_rect);              /* place children */
    void (*draw)(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds);    /* node-local DIP; children drawn after */
    bool (*event)(const LnvWidgetSelf *self, LnvUiEvent *event);                   /* class handler; true = handled */
    void (*semantics)(const LnvWidgetSelf *self, LnvSemantics *out);
    void (*property_changed)(const LnvWidgetSelf *self, LnvPropId prop);
    bool (*hit_test)(const LnvWidgetSelf *self, LnvVec2 local_point);              /* NULL = border box */
    /* Optional virtual-child & extended semantics callbacks (RFC-0017 §2.4; checked via LNV_DESC_HAS): */
    /* Return how many there are, and write as many of their ids as `max` allows; first asked with NULL and 0. */
    uint32_t (*semantic_virtual_children)(const LnvWidgetSelf *self, uint32_t *out_sub_ids, uint32_t max);
    LnvResult (*semantic_info)(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info);
    LnvResult (*semantic_action)(const LnvWidgetSelf *self, uint32_t sub_id, uint32_t action, const LnvValue *arg);
    uint32_t (*semantic_focused_sub_id)(const LnvWidgetSelf *self);
    uint32_t (*semantic_hit_test_sub_id)(const LnvWidgetSelf *self, LnvVec2 local_point);
    /* Optional rich-text semantic geometry callbacks (RFC-0023 §4.2; checked via LNV_DESC_HAS): */
    LnvResult (*semantic_text_unit_range)(const LnvWidgetSelf *self, uint32_t sub_id,
                                          uint32_t unit, uint32_t byte_offset,
                                          uint32_t *out_start_byte, uint32_t *out_end_byte);
    LnvResult (*semantic_text_rects)(const LnvWidgetSelf *self, uint32_t sub_id,
                                     uint32_t start_byte, uint32_t end_byte,
                                     LnvRect *out_rects, uint32_t max_rects,
                                     uint32_t *out_total);
    LnvResult (*semantic_text_hit_test)(const LnvWidgetSelf *self, uint32_t sub_id,
                                        LnvVec2 point_dip, uint32_t *out_byte_offset);
    /* Optional drag and drop callbacks of a list (RFC-0040 §5.3, ui_drag.h; checked via LNV_DESC_HAS). They only read. */
    /* Fill `out` with the rows that a drag from `local_point` would take; the arrays stay valid until the model or the
     * selection changes. false = not on a row. */
    bool (*drag_items)(const LnvWidgetSelf *self, LnvVec2 local_point, LnvDragItems *out);
    /* The place that a drop at `local_point` would go to, and where to draw it (node-local DIP): the row, or for
     * LNV_DROP_BEFORE a rectangle along whose longer side the insertion line goes. false = the control as a whole. */
    bool (*drop_place)(const LnvWidgetSelf *self, LnvVec2 local_point, LnvDropPlace *out, LnvRect *out_mark);
    /* Optional (RFC-0043 §4.5; checked via LNV_DESC_HAS): a finger comes down at `local_point`, in a widget that can be
     * scrolled or is inside of one. Return the directions in which a drag from there is for the widget itself, such as a
     * handle or an item that can be moved; the others scroll. It only reads. NULL = every drag scrolls. */
    uint32_t (*touch_drag)(const LnvWidgetSelf *self, LnvVec2 local_point);        /* LNV_TOUCH_DRAG_X | _Y */
    /* Optional (RFC-0043 §17.1; checked via LNV_DESC_HAS), only for a class based on ScrollArea whose content is rows
     * (LnvScrollContent.row_count, ui_custom.h). With `semantic_row` the UI makes a part for each row in view: its number, place,
     * order, and the way to it from a point; the class says what is in the row.
     * `io_info` has the role LNV_ROLE_LIST_ITEM, bounds_dip, the place among all rows (pos_in_set, set_size, row_index) and
     * LNV_SEM_ACTION_SCROLL_INTO_VIEW, which the UI does itself. Fill in the name, and what is different or more: states,
     * actions, another role. Strings have to stay valid as those of `semantic_info` do. */
    LnvResult (*semantic_row)(const LnvWidgetSelf *self, uint64_t row, LnvSemanticInfo *io_info);
    /* Do one of the actions that `semantic_row` has said. */
    LnvResult (*semantic_row_action)(const LnvWidgetSelf *self, uint64_t row, uint32_t action, const LnvValue *arg);
    /* The row that a screen reader is at while the widget has the focus, such as that of the caret; UINT64_MAX = none. It may be
     * out of view: then the reader is at the widget itself. */
    uint64_t (*semantic_focused_row)(const LnvWidgetSelf *self);
    /* Optional (RFC-0024 §5.3; checked via LNV_DESC_HAS): the moment before the UI is drawn, for a widget that renders by itself into
     * a texture, which `draw` then puts in place. LnvWidgetPrepare says the rest. */
    void (*prepare)(const LnvWidgetSelf *self, const LnvWidgetPrepare *info);
} LnvWidgetCallbacks;

/* What `touch_drag` returns. @stability experimental */
#define LNV_TOUCH_DRAG_X 0x1u
#define LNV_TOUCH_DRAG_Y 0x2u

/** Return a zero-initialized LnvWidgetCallbacks with `size = sizeof(LnvWidgetCallbacks)` (C17/C++17). */
LNV_INLINE LnvWidgetCallbacks lnv_widget_callbacks_init(void)
{
    LnvWidgetCallbacks cb;
    memset(&cb, 0, sizeof(cb));
    cb.size = (uint32_t)sizeof(LnvWidgetCallbacks);
    return cb;
}

typedef uint32_t LnvWidgetContent;
#define LNV_CONTENT_NONE 0u
#define LNV_CONTENT_SINGLE 1u
#define LNV_CONTENT_MULTIPLE 2u

/* What is left at 0 is a sensible default, except for `name` and `type`. */
typedef struct LnvPropertyDesc {
    const char *name;                 /* letters, digits and '_', or a layout cannot use it */
    LnvValueType type;
    LnvPropFlags flags;
    LnvValue default_value;           /* type 0 (LNV_VALUE_NONE): 0 of `type`, such as the first of the names, "", transparent or no
                                       * transform; the default that a property of this name already has if there is one */
    const char *const *value_names;   /* ENUM / FLAGS: names, index = value */
    uint32_t value_name_count;
    float min_value, max_value;       /* numeric; both 0, or -INFINITY and INFINITY: no limits */
} LnvPropertyDesc;

typedef struct LnvEventDesc {
    const char *name;                 /* "onValueCommitted" */
    uint32_t routing;                 /* LNV_ROUTING_DIRECT / _BUBBLE / _TUNNEL_BUBBLE */
} LnvEventDesc;

/* The class goes on where its base class ends: both have their own state, each callback gets the state of the class that it was
 * written for, and the two take turns (LnvWidgetCallbacks). Without it a callback of the class takes the place of that of the base,
 * and a class whose base has a state must fill in every callback that the base has. Works for classes of the application, for
 * built-in ones without a state, and for AnimatedImage, Button, EffectText, GlassView, ListView, MirrorView, ParticleView,
 * ScrollArea, ScrollView, Slider, TabView, TableView, Text, TiltView, TreeView and Viewport3D.
 * Not needed if the base is ScrollArea, or for a class without callbacks and state, which only adds properties or other defaults to
 * one of these bases: these always go on where the base ends. The other built-in classes have a state and cannot be extended, not
 * even that way: put one inside of the widget. */
#define LNV_WIDGET_CLASS_EXTENDS_BASE 0x1u

/* LnvWidgetClassDesc.default_rules say how a class looks when the theme says nothing about it. A rule is for the class and the
 * classes that are based on it: `widget` is NULL or the name of the class. Tokens are looked up in the theme that is in effect on the
 * node, so light and dark, high contrast, the accent color and the theme of a subtree need nothing else.
 *
 * As in a theme, rules with `states` go over rules with `style_class`, and these over the rest; of two of the same sort the later
 * one wins. In each of the three sorts, for each property: a default rule wins over what the theme has for its base classes and for
 * all widgets, and loses if the theme has a rule that sets the property for the class itself, for one that is based on it, or with a
 * `style_class`. A theme that is to change the border also while the widget has the focus says so for LNV_STATE_FOCUSED as well. The
 * rules of a class win over those of its base class. */

typedef struct LnvWidgetClassDesc {
    uint32_t size;                    /* sizeof(LnvWidgetClassDesc); lnv_widget_class_desc_default */
    const char *name;                 /* PascalCase, unique in the UI; letters, digits and '_', or a layout cannot use it */
    const char *base;                 /* base class name; NULL = "Control". Its properties, the rules that a theme has for it, and
                                       * the callbacks that are not filled in here are those of this class as well; `content`,
                                       * `semantic_role` and `focusable` are not */
    LnvWidgetContent content;
    const LnvPropertyDesc *properties;
    uint32_t property_count;
    const LnvEventDesc *events;
    uint32_t event_count;
    uint32_t states;                  /* LNV_STATE_* the class sets or reacts to */
    uint32_t semantic_role;           /* LNV_ROLE_* */
    bool focusable;                   /* default of the focusable property */
    const LnvWidgetCallbacks *callbacks;   /* borrowed; must outlive the UI */
    size_t state_size, state_align;   /* only what this class adds; align 0 = enough for every type */
    /* From here on read only if `size` covers it (RFC-0043). */
    uint32_t flags;                   /* LNV_WIDGET_CLASS_* */
    const LnvStyleRule *default_rules;     /* how it looks if the theme has nothing for it; copied; NULL: like its base */
    uint32_t default_rule_count;
    void *user;                       /* borrowed; for the application */
} LnvWidgetClassDesc;

/** @return `size` set, the rest 0, which is a class without properties, children and state. @ownership Value return.
 * @thread any-thread @stability experimental */
LNV_INLINE LnvWidgetClassDesc lnv_widget_class_desc_default(void)
{
    LnvWidgetClassDesc d;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(LnvWidgetClassDesc);
    return d;
}

/* ==== UI Creation & Frame Protocol (RFC-0011 §2) ============================================= */

typedef struct LnvUiDesc {
    uint32_t size;
    LnvRender2D *render2d;            /* borrowed; NULL = headless */
    LnvTextEngine *text;              /* borrowed; same LnvContext; NULL = text widgets measure as empty */
    LnvTheme *theme;                  /* retained; NULL = built-in Default Light, regular density */
    const LnvUiHostServices *host;    /* borrowed; NULL = every service returns LNV_ERR_UNSUPPORTED */
    uint32_t flags;                   /* none yet; must be 0 */
    uint32_t initial_node_capacity;   /* 0 = 256 */
    LnvFontCollection *fonts;         /* retained; collection of `text`; NULL = system fonts (check with LNV_DESC_HAS) */
} LnvUiDesc;

LNV_INLINE LnvUiDesc lnv_ui_desc_default(void)
{
    LnvUiDesc d;
    d.size = (uint32_t)sizeof(LnvUiDesc);
    d.render2d = NULL;
    d.text = NULL;
    d.theme = NULL;
    d.host = NULL;
    d.flags = 0u;
    d.initial_node_capacity = 0u;
    d.fonts = NULL;
    return d;
}

typedef struct LnvUiFrameInfo {
    uint32_t size;
    int64_t time_ns;                  /* predicted present time t_present (H clock); non-decreasing */
    uint32_t clock_generation;        /* LNV_ANIM_CLOCK_UI generation */
    float width, height;              /* viewport, DIP */
    float content_scale;              /* pixels per DIP, > 0 */
} LnvUiFrameInfo;

LNV_INLINE LnvUiFrameInfo lnv_ui_frame_info_default(void)
{
    LnvUiFrameInfo f;
    f.size = (uint32_t)sizeof(LnvUiFrameInfo);
    f.time_ns = 0;
    f.clock_generation = 0u;
    f.width = 0.0f;
    f.height = 0.0f;
    f.content_scale = 1.0f;
    return f;
}

typedef void (*LnvUiTaskFn)(LnvUi *ui, void *user);

/**
 * Create a UI instance with built-in Node, Control, and Root classes and a Root node (RFC-0011 §2).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Caller owns `*out_ui`; destroy with lnv_ui_destroy on the owner thread.
 * @thread owner-thread
 * @stability stable
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_ui_create(LnvContext *ctx, const LnvUiDesc *desc, LnvUi **out_ui);

/**
 * Destroy a UI instance, all live nodes, and its internal animation driver (accepts NULL).
 * Must not be called re-entrantly from inside a widget or task callback. Open popups go with it: they send no
 * LNV_UI_EVENT_POPUP_CLOSED, and the focus does not go back to where it was.
 * @return none.
 * @ownership Releases `ui`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API void lnv_ui_destroy(LnvUi *ui);

/**
 * Replace the default font collection used by text-rendering widgets on `ui` (RFC-0011 §2).
 * Passing NULL reverts to the text engine's system font collection. All text nodes re-measure.
 * @thread ui-thread
 * @ownership Retains `fonts` if non-NULL and releases any previously retained collection.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, or LNV_ERR_WRONG_THREAD.
 * @stability stable
 */
LNV_API LnvResult lnv_ui_set_fonts(LnvUi *ui, LnvFontCollection *fonts);

/**
 * Begin a UI frame with viewport metrics and predicted present timestamp (RFC-0011 §2).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_PRECONDITION.
 * @ownership Borrows `ui` and `info`.
 * @thread owner-thread
 * @stability stable
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_ui_begin_frame(LnvUi *ui, const LnvUiFrameInfo *info);

/**
 * Run posted tasks, advance the UI animation clock, and reconcile dirty inherited/effective properties (RFC-0011 §2).
 * Must not be called re-entrantly from inside a widget or task callback.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_PRECONDITION, LNV_ERR_OUT_OF_MEMORY (also if there
 *         was no memory for an LNV_UI_EVENT_PROPERTY_CHANGED since the last update; that event is lost then).
 * @ownership Borrows `ui`.
 * @thread owner-thread
 * @stability stable
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_ui_update(LnvUi *ui);

/**
 * Return whether the UI needs another frame now; if false, writes the earliest future wake deadline (or INT64_MAX).
 * @return true if a frame is needed immediately, false when idle.
 * @ownership Borrows `ui` and `out_deadline_ns`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API bool lnv_ui_needs_frame(const LnvUi *ui, int64_t *out_deadline_ns);

/**
 * Mark the entire UI tree as needing restyle, relayout, and redraw (RFC-0011 §2).
 * @return none.
 * @ownership Borrows `ui`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API void lnv_ui_invalidate(LnvUi *ui);

/**
 * Mark `node` as needing redraw without restyling or relayout (RFC-0011 §2, 2026-12-09 revision).
 * Intended for Canvas widgets and custom widgets drawing external application data. Ignores stale handles.
 * @thread ui-thread
 * @ownership Borrows `ui`.
 * @return void.
 * @stability stable
 */
LNV_API void lnv_node_invalidate_render(LnvUi *ui, LnvNode node);

/**
 * Post a task to execute on the owner thread during the next lnv_ui_update and wake the host (RFC-0011 §2).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Borrows `ui` and `user` until `fn` executes or `ui` is destroyed.
 * @thread any-thread
 * @stability stable
 */
LNV_API LnvResult lnv_ui_post(LnvUi *ui, LnvUiTaskFn fn, void *user);

/**
 * Borrow the UI's owned LnvAnimDriver (RFC-0011 §2, RFC-0010 §7).
 * @return Borrowed driver pointer, or NULL if `ui` is NULL.
 * @ownership Owned by `ui`; valid until lnv_ui_destroy.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvAnimDriver *lnv_ui_anim_driver(LnvUi *ui);

/**
 * Borrow the LnvContext associated with `ui`.
 * @return Borrowed context pointer, or NULL if `ui` is NULL.
 * @ownership Owned by caller.
 * @thread any-thread
 * @stability stable
 */
LNV_API LnvContext *lnv_ui_context(const LnvUi *ui);

/* ==== Node Tree (RFC-0011 §3) ================================================================ */

/**
 * Create a detached node of registered class `widget` (RFC-0011 §3).
 * If the widget's `init` callback destroys the node itself, returns LNV_ERR_STALE_HANDLE with `*out_node = {0}`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_STALE_HANDLE, or widget init error.
 * @ownership Owned by `ui`; destroy with lnv_node_destroy or wait for lnv_ui_destroy.
 * @thread owner-thread
 * @stability stable
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_node_create(LnvUi *ui, LnvWidgetClassId widget, LnvNode *out_node);

/**
 * Create a detached node by registered class name (RFC-0011 §3).
 * If the widget's `init` callback destroys the node itself, returns LNV_ERR_STALE_HANDLE with `*out_node = {0}`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_STALE_HANDLE, or widget init error.
 * @ownership Owned by `ui`.
 * @thread owner-thread
 * @stability stable
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_node_create_by_name(LnvUi *ui, const char *widget_name, LnvNode *out_node);

/**
 * Destroy `node` and its entire subtree, cancelling its animations (RFC-0011 §3).
 * Root cannot be destroyed. If called inside a callback, physical reclamation is deferred while the handle invalidates immediately.
 * @return none.
 * @ownership Releases `node` and its descendants.
 * @thread owner-thread
 * @stability stable
 */
LNV_API void lnv_node_destroy(LnvUi *ui, LnvNode node);

/**
 * Return the UI's immutable Root node.
 * @return Root node handle, or {0} if `ui` is NULL.
 * @ownership Owned by `ui`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvNode lnv_ui_root(const LnvUi *ui);

/**
 * Append `child` as the last child of `parent` (detaching it from any prior parent; RFC-0011 §3).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE (also: `child` is being destroyed), LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_WRONG_THREAD.
 * @ownership `ui` retains ownership of both nodes.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_node_append(LnvUi *ui, LnvNode parent, LnvNode child);

/**
 * Insert `child` into `parent` before `before` (if `before` is {0}, appends at the end; RFC-0011 §3).
 * A page that is in the same TabView already moves: the page in view stays in view with its focus, scroll positions and
 * animations, nobody hears FOCUS_LOST, `selectedIndex` follows it, and onTabChange comes once, at the end, if that is another
 * number now.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE (also: `child` is being destroyed), LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_WRONG_THREAD.
 * @ownership `ui` retains ownership of nodes.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_node_insert_before(LnvUi *ui, LnvNode parent, LnvNode child, LnvNode before);

/**
 * Detach `node` from its parent while keeping it and its properties alive (RFC-0011 §3).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (root), LNV_ERR_PRECONDITION (root of an active secondary viewport), LNV_ERR_STALE_HANDLE (also: `node` is being
 *         destroyed), LNV_ERR_WRONG_THREAD.
 * @ownership `ui` retains ownership of `node`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_node_detach(LnvUi *ui, LnvNode node);

/** @return Parent handle, or {0} if detached/root/invalid. @ownership Borrowed handle. @thread owner-thread @stability stable */
LNV_API LnvNode lnv_node_parent(const LnvUi *ui, LnvNode node);
/** @return First child handle, or {0}. @ownership Borrowed handle. @thread owner-thread @stability stable */
LNV_API LnvNode lnv_node_first_child(const LnvUi *ui, LnvNode node);
/** @return Last child handle, or {0}. @ownership Borrowed handle. @thread owner-thread @stability stable */
LNV_API LnvNode lnv_node_last_child(const LnvUi *ui, LnvNode node);
/** @return Next sibling handle, or {0}. @ownership Borrowed handle. @thread owner-thread @stability stable */
LNV_API LnvNode lnv_node_next_sibling(const LnvUi *ui, LnvNode node);
/** @return Previous sibling handle, or {0}. @ownership Borrowed handle. @thread owner-thread @stability stable */
LNV_API LnvNode lnv_node_prev_sibling(const LnvUi *ui, LnvNode node);
/** @return Direct child count, or 0 if invalid. @ownership Pure query. @thread owner-thread @stability stable */
LNV_API uint32_t lnv_node_child_count(const LnvUi *ui, LnvNode node);
/** @return true if `node` is a live handle belonging to `ui`. @ownership Pure query. @thread owner-thread @stability stable */
LNV_API bool lnv_node_is_valid(const LnvUi *ui, LnvNode node);
/** @return Widget class ID of `node`, or 0 if invalid. @ownership Pure query. @thread owner-thread @stability stable */
LNV_API LnvWidgetClassId lnv_node_widget(const LnvUi *ui, LnvNode node);

/**
 * Retrieve the widget-class-private instance state pointer for `node` (RFC-0023 §12.1 / Rev6, §12.6 errata).
 * Restricted to dynamically registered classes (`>= LNV_UI_CUSTOM_ID_FIRST`); built-in widget state
 * layouts are private to `src/ui` and always fail with LNV_ERR_INVALID_ARGUMENT.
 * `expected_class` is the class of `node`, or one that it extends (LNV_WIDGET_CLASS_EXTENDS_BASE), directly or through
 * others: each has a state of its own, and this returns that of `expected_class`. A class that is only derived from
 * another, without that flag, has no state of the other one, so that fails.
 * On any failure, writes NULL to `*out_state` (when non-NULL).
 * For classes registered with `state_size == 0`, returns LNV_OK with `*out_state = NULL`.
 * The returned pointer is valid ONLY during the current synchronous call; NEVER cache it across
 * callbacks or frames (the node may be destroyed or its state reallocated). Only the owning widget
 * class implementation may interpret this memory.
 * @thread owner-thread
 * @ownership Borrows `ui`; writes a borrowed pointer into `*out_state`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (`ui == NULL`, `expected_class == 0`, `out_state == NULL`,
 *         built-in class ID, or class mismatch), LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_node_widget_state(LnvUi *ui, LnvNode node,
                                                       LnvWidgetClassId expected_class, void **out_state);

/**
 * Set or clear (`name == NULL` or `""`) a node's lookup name (copied, valid UTF-8, must not contain '/';
 * RFC-0011 §3, RFC-0015 §5.1).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Copies `name`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_node_set_name(LnvUi *ui, LnvNode node, const char *name);

/**
 * Return the lookup name set on `node` via lnv_node_set_name (RFC-0015 §5.1).
 * @return Borrowed NUL-terminated UTF-8 string valid until the next mutating call or lnv_ui_update,
 *         or NULL if unnamed/invalid/wrong thread.
 * @ownership Borrowed pointer owned by `ui`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API const char *lnv_node_name(const LnvUi *ui, LnvNode node);

/**
 * Find the first node matching `path` in document order under `scope` ({0} searches from Root;
 * RFC-0011 §3, RFC-0015 §5.1). Supports '/'-separated multi-segment paths (up to 64 segments;
 * segment 0 searches `scope` inclusive and each subsequent segment searches strict descendants).
 * @return Matching node handle, or {0} if not found or invalid path.
 * @ownership Borrowed handle.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvNode lnv_ui_find(const LnvUi *ui, LnvNode scope, const char *path);

/**
 * Attach an opaque application user pointer to `node` (RFC-0011 §3).
 * @return none.
 * @ownership Borrowed `user` pointer.
 * @thread owner-thread
 * @stability stable
 */
LNV_API void lnv_node_set_user(LnvUi *ui, LnvNode node, void *user);

/**
 * Retrieve the opaque application user pointer attached to `node` (RFC-0011 §3).
 * @return Stored pointer, or NULL if unset/invalid.
 * @ownership Borrowed pointer.
 * @thread owner-thread
 * @stability stable
 */
LNV_API void *lnv_node_user(const LnvUi *ui, LnvNode node);

/* ==== Widget Class, Property & Event Registry (RFC-0011 §4.2, §6, §7.1) ====================== */

/**
 * Register a custom widget class on `ui` (RFC-0011 §6).
 * Base class must already be registered; same-name properties must have matching types. A property or event with the name of a
 * built-in one is that one, with its id. When this fails, lnv_context_last_error says which class and property it is about.
 * Allowed inside layout (`measure`/`arrange`) and `draw` callbacks (entry pointers stay stable across growth).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, LNV_ERR_NOT_FOUND, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Copies metadata; borrows `desc->callbacks` which must outlive `ui`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_ui_register_widget(LnvUi *ui, const LnvWidgetClassDesc *desc, LnvWidgetClassId *out_widget);

/**
 * Look up a registered widget class ID by PascalCase name (RFC-0011 §6).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `ui` and `name`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_ui_find_widget(const LnvUi *ui, const char *name, LnvWidgetClassId *out_widget);

/**
 * Look up a registered UI or widget event type ID by name (e.g. "onClick"; RFC-0011 §6).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `ui` and `name`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_ui_find_event(const LnvUi *ui, const char *name, LnvUiEventType *out_type);

/**
 * Register a custom UI event type on `ui` (RFC-0011 §7.1).
 * Allowed inside layout (`measure`/`arrange`) and `draw` callbacks.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Copies `name`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_ui_register_event(LnvUi *ui, const char *name, uint32_t routing, LnvUiEventType *out_type);

#define LNV_WIDGETS_LAYOUT 0x1u       /* Row, Column, Grid, Stack, Absolute, Dock, ScrollView (7) */
#define LNV_WIDGETS_BASIC 0x2u        /* Panel, Window, Text, Icon, Button, Image, Canvas, CheckBox, RadioButton, Switch, ProgressBar, Slider, Tooltip, TextField (14) */
#define LNV_WIDGETS_EXTENDED 0x4u     /* ListView, SplitView, Menu, MenuItem, MenuSeparator, Dialog, TabView, VideoView (8) */
#define LNV_WIDGETS_PRO 0x8u          /* TextArea, ComboBox, Toast, SpinBox, RichText, TreeView, TableView, PropertyGrid, DockSpace, ToolBar, StatusBar, CommandPalette, MenuBar (13; include lunivect/ui_pro.h / ui_workbench.h) */

/**
 * Register a bitmask of built-in widget groups (LNV_WIDGETS_LAYOUT, LNV_WIDGETS_BASIC,
 * LNV_WIDGETS_EXTENDED, LNV_WIDGETS_PRO) on `ui` (RFC-0011 §6, RFC-0023 §1.3).
 * Already-registered classes in the requested group are skipped idempotently. In C and C++ only the groups that are written here are
 * linked into the program (KI-2276), if it is built with optimizations.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_IMPLEMENTED, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Registers static built-in metadata into `ui`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_ui_register_builtin_widgets(LnvUi *ui, uint32_t groups);

/**
 * Register the 7 layout containers: the group LNV_WIDGETS_LAYOUT of `lnv_ui_register_builtin_widgets` as a function of its own.
 * Classes that are registered already are skipped.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Registers static built-in metadata into `ui`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_ui_register_layout_widgets(LnvUi *ui);

/**
 * Register the 14 widgets of the group LNV_WIDGETS_BASIC. Classes that are registered already are skipped.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Registers static built-in metadata into `ui`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_ui_register_basic_widgets(LnvUi *ui);

/**
 * Register the 8 widgets of the group LNV_WIDGETS_EXTENDED. Classes that are registered already are skipped.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Registers static built-in metadata into `ui`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_ui_register_extended_widgets(LnvUi *ui);

/**
 * Register the 13 widgets of the group LNV_WIDGETS_PRO. Classes that are registered already are skipped.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Registers static built-in metadata into `ui`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_ui_register_pro_widgets(LnvUi *ui);

/** Internal: the errors of `lnv_ui_register_builtin_widgets`. @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD. @ownership Borrows `ui`. @thread owner-thread */
LNV_API LnvResult lnv_ui_check_widget_groups_(LnvUi *ui, uint32_t groups);

/** Internal: what the macro `lnv_ui_register_builtin_widgets` calls. @return As `lnv_ui_register_builtin_widgets`. @ownership Borrows `ui`. @thread owner-thread */
LNV_INLINE LnvResult lnv_ui_register_widget_groups_(LnvUi *ui, uint32_t groups)
{
    LnvResult r = lnv_ui_check_widget_groups_(ui, groups);
    if (r == LNV_OK && (groups & LNV_WIDGETS_LAYOUT) != 0u) r = lnv_ui_register_layout_widgets(ui);
    if (r == LNV_OK && (groups & LNV_WIDGETS_BASIC) != 0u) r = lnv_ui_register_basic_widgets(ui);
    if (r == LNV_OK && (groups & LNV_WIDGETS_EXTENDED) != 0u) r = lnv_ui_register_extended_widgets(ui);
    if (r == LNV_OK && (groups & LNV_WIDGETS_PRO) != 0u) r = lnv_ui_register_pro_widgets(ui);
    return r;
}
/* The compiler sees which groups a program names, so that the others are not linked into it. The function itself, which has them all,
 * is still there for other languages and for a pointer to it: (lnv_ui_register_builtin_widgets)(ui, groups). */
#define lnv_ui_register_builtin_widgets(ui, groups) lnv_ui_register_widget_groups_((ui), (groups))

/**
 * Custom draw callback for a Canvas widget node (RFC-0011 §6, 2026-12-09 revision).
 * Called in `lnv_ui_draw` after background/border and before children, with read-only UI access.
 */
typedef void (*LnvUiCanvasDrawFn)(LnvUi *ui, LnvNode node, LnvCanvas *canvas, LnvRect bounds, void *user);

/**
 * Attach or clear a custom draw callback on a `Canvas` widget (or subclass) node (RFC-0011 §6).
 * Passing `fn == NULL` removes any installed callback.
 * @thread ui-thread
 * @ownership Borrows `ui` and `user`; `user` must remain valid while the callback is installed.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not a Canvas/subclass), LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_PRECONDITION, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability stable
 */
LNV_API LnvResult lnv_ui_canvas_set_draw(LnvUi *ui, LnvNode node, LnvUiCanvasDrawFn fn, void *user);

/* ==== Layout Queries, ScrollView & Custom Widget Layout Helpers (RFC-0011 §5, §6.2) ========== */

/**
 * Return `node`'s border-box rectangle from the last layout pass in its parent's space (DIP, pixel-snapped).
 * @return Zero rect if `ui`/`node` is invalid, collapsed, never laid out, or called off the owner thread.
 * @ownership Pure query.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvRect lnv_node_bounds(const LnvUi *ui, LnvNode node);

/**
 * Return `node`'s border-box rectangle from the last layout pass in viewport coordinates (DIP, pixel-snapped).
 * @return Zero rect if `ui`/`node` is invalid, collapsed, never laid out, or called off the owner thread.
 * @ownership Pure query.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvRect lnv_node_window_bounds(const LnvUi *ui, LnvNode node);

/**
 * Measure a direct child of `self->node` under `c` (DIP). Callable ONLY inside `self->node`'s `measure` callback.
 * @return Desired border-box size and optional baseline (NaN = none); zero size if called out of phase or invalid.
 * @ownership Pure layout computation; caches result on `child`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvMeasureResult lnv_widget_measure_child(const LnvWidgetSelf *self, LnvNode child, LnvConstraints c);

/**
 * Arrange a direct child of `self->node` inside `rect` (in `self->node`'s local DIP coordinates).
 * Percentages in the size of the child are of `rect`: a child that may be smaller than the room gets all of the room here,
 * and is placed in it by its hAlign and vAlign. Without a limit (INFINITY) in lnv_widget_measure_child they count as auto.
 * Callable ONLY inside `self->node`'s `arrange` callback.
 * @return None.
 * @ownership Updates `child`'s arranged bounds and recurses into `child`'s `arrange` callback.
 * @thread owner-thread
 * @stability stable
 */
LNV_API void lnv_widget_arrange_child(const LnvWidgetSelf *self, LnvNode child, LnvRect rect);

/**
 * Scroll `scroll_view` to `offset` (clamped to valid scroll bounds, RFC-0011 §5.3).
 * When `animate` is true (and reduced motion is off), smoothly animates `scrollOffset` on the UI clock.
 * While the content has changed and is not laid out yet, the bounds are not known: then `scrollOffset` keeps its value
 * until the next layout, which clamps `offset` to the new bounds and goes there. A scroll by the user before that wins.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Updates `scrollOffset` property or starts an animation owned by `ui`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_scroll_view_scroll_to(LnvUi *ui, LnvNode scroll_view, LnvVec2 offset, bool animate);

/**
 * Scroll all enclosing ScrollView ancestors minimally so `node` becomes visible in their viewports (RFC-0011 §5.3).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Updates ancestor `scrollOffset` properties or starts animations owned by `ui`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_node_scroll_into_view(LnvUi *ui, LnvNode node, bool animate);

/**
 * Look up a registered property ID by name (camelCase or "Container.prop"; RFC-0011 §4.2).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `ui` and `name`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_ui_find_property(const LnvUi *ui, const char *name, LnvPropId *out_prop);

/**
 * Query metadata for a registered property (RFC-0011 §4.2).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_WRONG_THREAD.
 * @ownership Borrowed pointers inside `*out_info` remain valid until `ui` is destroyed.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_ui_property_info(const LnvUi *ui, LnvPropId prop, LnvPropertyInfo *out_info);

/**
 * Return whether `widget` (directly or through inheritance) defines `prop` (RFC-0011 §4.2).
 * @return true if defined on `widget`, false otherwise.
 * @ownership Pure query.
 * @thread owner-thread
 * @stability stable
 */
LNV_API bool lnv_ui_widget_has_property(const LnvUi *ui, LnvWidgetClassId widget, LnvPropId prop);

/* ==== Property Set / Clear / Get & Typed Shorthands (RFC-0011 §4.3) ========================== */

/**
 * Set a local property value on `node` (deep-copied; validates type, min/max, enum, UTF-8, non-NaN; RFC-0011 §4.3).
 * Returns `LNV_ERR_INVALID_ARGUMENT` if `prop` is not defined on `node`'s widget class (or its bases).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (including inapplicable property), LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_PRECONDITION, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Deep-copies `value`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_node_set(LnvUi *ui, LnvNode node, LnvPropId prop, const LnvValue *value);

/**
 * Remove the local value (and any binding) of `prop` on `node` so lower priority layers apply (RFC-0011 §4.3).
 * If the widget cannot take the value that applies then, the one that was there stays, as a local value; a binding is gone
 * all the same.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_PRECONDITION, LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Releases local storage for `prop`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_node_clear(LnvUi *ui, LnvNode node, LnvPropId prop);

/**
 * Read the effective value of `prop` on `node` (RFC-0011 §4.3).
 * Borrowed pointers (string, gradient stops, tracks) remain valid until the next mutating call or lnv_ui_update.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership Borrowed sub-pointers owned by `ui`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_node_get(const LnvUi *ui, LnvNode node, LnvPropId prop, LnvValue *out_value);

/**
 * Return which priority layer currently supplies the effective value of `prop` on `node` (RFC-0011 §4.3).
 * @return One of LNV_SOURCE_* (LNV_SOURCE_DEFAULT on invalid node/prop).
 * @ownership Pure query.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvValueSource lnv_node_value_source(const LnvUi *ui, LnvNode node, LnvPropId prop);

/** @return LNV_OK or validation/handle error. @ownership Value copy. @thread owner-thread @stability stable */
LNV_API LnvResult lnv_node_set_bool(LnvUi *ui, LnvNode node, LnvPropId prop, bool v);
/** @return LNV_OK or validation/handle error. @ownership Value copy. @thread owner-thread @stability stable */
LNV_API LnvResult lnv_node_set_int(LnvUi *ui, LnvNode node, LnvPropId prop, int32_t v);
/** @return LNV_OK or validation/handle error. @ownership Value copy. @thread owner-thread @stability stable */
LNV_API LnvResult lnv_node_set_float(LnvUi *ui, LnvNode node, LnvPropId prop, float v);
/** @return LNV_OK or validation/handle error. @ownership Value copy. @thread owner-thread @stability stable */
LNV_API LnvResult lnv_node_set_length(LnvUi *ui, LnvNode node, LnvPropId prop, LnvLength v);
/** @return LNV_OK or validation/handle error. @ownership Value copy. @thread owner-thread @stability stable */
LNV_API LnvResult lnv_node_set_color(LnvUi *ui, LnvNode node, LnvPropId prop, LnvColor8 v);
/** @return LNV_OK or validation/handle error. @ownership Deep-copies `utf8`. @thread owner-thread @stability stable */
LNV_API LnvResult lnv_node_set_string(LnvUi *ui, LnvNode node, LnvPropId prop, const char *utf8);
/** @return LNV_OK or validation/handle error. @ownership Deep-copies `utf8[0..len)`. @thread owner-thread @stability stable */
LNV_API LnvResult lnv_node_set_string_n(LnvUi *ui, LnvNode node, LnvPropId prop, const char *utf8, size_t len);
/** @return LNV_OK or validation/handle error. @ownership Value copy. @thread owner-thread @stability stable */
LNV_API LnvResult lnv_node_set_enum(LnvUi *ui, LnvNode node, LnvPropId prop, uint32_t v);

/** @return Effective bool value, or false on mismatch/error. @ownership Pure query. @thread owner-thread @stability stable */
LNV_API bool lnv_node_get_bool(const LnvUi *ui, LnvNode node, LnvPropId prop);
/** @return Effective int32 value, or 0 on mismatch/error. @ownership Pure query. @thread owner-thread @stability stable */
LNV_API int32_t lnv_node_get_int(const LnvUi *ui, LnvNode node, LnvPropId prop);
/** @return Effective float value, or 0.0f on mismatch/error. @ownership Pure query. @thread owner-thread @stability stable */
LNV_API float lnv_node_get_float(const LnvUi *ui, LnvNode node, LnvPropId prop);
/**
 * Return effective UTF-8 string pointer (NUL-terminated) and optional byte length, or NULL on mismatch/error.
 * @return Borrowed pointer valid until next mutating UI call or lnv_ui_update, or NULL.
 * @ownership Borrowed pointer owned by `ui`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API const char *lnv_node_get_string(const LnvUi *ui, LnvNode node, LnvPropId prop, size_t *out_len);

/* ==== Animation Layer (RFC-0011 §4.4) ======================================================== */

/**
 * Start a property animation on `node`'s animation layer using the UI's LnvAnimDriver (RFC-0011 §4.4).
 * Only properties marked LNV_PROP_ANIMATABLE with supported types are accepted.
 * The property has the first value of the animation when this returns, unless the animation is paused, waits for
 * `delay_ns` without LNV_ANIM_FILL_BACKWARDS, or is over already (reduced motion, no duration) without
 * LNV_ANIM_FILL_FORWARDS. If that is another value than before, the widget's property_changed is called before this returns.
 * After lnv_anim_destroy the property has its value of the next layer again, whether the animation was running, paused or
 * held its end with LNV_ANIM_FILL_FORWARDS; neither `on_complete` nor `on_cancel` is called. After lnv_anim_seek it has
 * what the animation shows at that time: sought to its end, it is as if it had run there, except that `on_complete` is not
 * called. An animation that has ended or was cancelled moves the property again after lnv_anim_play, lnv_anim_seek or
 * lnv_anim_retarget, until this function has started another one for the same property; its handle stays valid then.
 * lnv_anim_finish and lnv_anim_cancel do nothing to the property once it has its own value again, and call nobody. What an
 * animation without a handle holds (LNV_ANIM_AUTO_DESTROY, or `out_anim` NULL) stays until another one takes its place.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Animation is owned by the UI's driver and automatically cancelled when `node` is destroyed.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_node_animate(LnvUi *ui, LnvNode node, LnvPropId prop, const LnvAnimDesc *desc,
                                   LnvAnim *out_anim);

/**
 * Shorthand to animate `prop` on `node` from its current effective value to `*to` over `duration_ns` (RFC-0011 §4.4).
 * Uses LNV_ANIM_FILL_NONE so the animation layer clears on completion unless `desc` overrides via lnv_node_animate.
 * Shadows and Filters work here but not in lnv_node_animate: they go from one list to the other as RFC-0029 §6.4.5
 * says, the value of the animation itself is how far they are, 0 to 1.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Animation is owned by the UI's driver and cancelled when `node` is destroyed.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_node_animate_to(LnvUi *ui, LnvNode node, LnvPropId prop, const LnvValue *to,
                                      int64_t duration_ns, LnvEasing easing, LnvAnim *out_anim);

/**
 * Enable enters, exits, moves, and shared-element flights on `ui` (RFC-0046).
 * Without this call the motion properties are stored and validated but do nothing, and the motion code is not linked.
 * Safe to call more than once per UI; subsequent calls return LNV_OK without effect.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Owned by `ui` until lnv_ui_destroy.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_enable_motion(LnvUi *ui);

/**
 * Snap every active enter, exit, move, and shared-element motion on `ui` to its end at once (RFC-0046), and whatever a state
 * machine moves (RFC-0058); no state changes by this.
 * Intended for screenshots and deterministic tests. Safe no-op if `ui` is NULL or motion is not enabled.
 * @return none.
 * @ownership Borrows `ui`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API void lnv_ui_finish_motion(LnvUi *ui);

/* ==== Styles & Themes (RFC-0011 §8) ========================================================== */

/** @return Default LnvThemeDesc with `size` initialized. @ownership Value return. @thread any-thread @stability stable */
LNV_INLINE LnvThemeDesc lnv_theme_desc_default(void)
{
    LnvThemeDesc d = { (uint32_t)sizeof(LnvThemeDesc), NULL, NULL, 0u, NULL, 0u };
    return d;
}

/** @return Default LnvBuiltinThemeOptions (default accent, LNV_DENSITY_REGULAR). @ownership Value return. @thread any-thread @stability stable */
LNV_INLINE LnvBuiltinThemeOptions lnv_builtin_theme_options_default(void)
{
    LnvBuiltinThemeOptions o = { (uint32_t)sizeof(LnvBuiltinThemeOptions), { 0u, 0u, 0u, 0u }, LNV_DENSITY_REGULAR };
    return o;
}

/**
 * Query the current interaction/application state bitmask on `node` (RFC-0011 §8).
 * @return State bitmask, or 0 if `ui`/`node` is invalid or called off the owner thread.
 * @ownership Pure query.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvStates lnv_node_states(const LnvUi *ui, LnvNode node);

/**
 * Set or clear non-UI-managed state bits on `node` (e.g. CHECKED, SELECTED, INVALID, or custom bits >= LNV_STATE_CUSTOM_FIRST).
 * Rejects UI-managed bits (HOVER, PRESSED, FOCUSED, FOCUS_VISIBLE, DISABLED, DROP_TARGET, DRAGGED) and reserved bits with
 * LNV_ERR_INVALID_ARGUMENT.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership Mutates node state in place; marks the node style-dirty when the bitmask changes.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_node_set_state(LnvUi *ui, LnvNode node, LnvStates states, bool on);

/**
 * Attach a style class name (non-empty UTF-8 without whitespace or '.') to `node` (RFC-0011 §8).
 * Idempotent if the class is already attached.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
 * @ownership String is interned inside `ui`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_node_add_class(LnvUi *ui, LnvNode node, const char *style_class);

/**
 * Remove a style class name from `node` (RFC-0011 §8). Idempotent if the class is not attached.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership Releases the node's reference to the interned class name.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_node_remove_class(LnvUi *ui, LnvNode node, const char *style_class);

/**
 * Test whether `node` currently has `style_class` attached (RFC-0011 §8).
 * @return true if attached, false otherwise or on invalid arguments/wrong thread.
 * @ownership Pure query.
 * @thread owner-thread
 * @stability stable
 */
LNV_API bool lnv_node_has_class(const LnvUi *ui, LnvNode node, const char *style_class);

/**
 * Create an immutable, reference-counted theme (RFC-0011 §8).
 * Tokens and rules are deep-copied; `desc->base` (if non-NULL) is retained and layered underneath.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Caller owns one reference in `*out_theme` and releases it via lnv_theme_release.
 * @thread any-thread
 * @stability stable
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_theme_create(LnvContext *ctx, const LnvThemeDesc *desc, LnvTheme **out_theme);

/**
 * Create one of the generated built-in themes (Light, Dark, High Contrast) with optional accent and density (RFC-0011 §8).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Caller owns one reference in `*out_theme` and releases it via lnv_theme_release.
 * @thread any-thread
 * @stability stable
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_theme_create_builtin(LnvContext *ctx, LnvBuiltinTheme which,
                                                          const LnvBuiltinThemeOptions *options, LnvTheme **out_theme);

/**
 * Increment the reference count of `theme` (RFC-0011 §8). NULL is a no-op.
 * @return None.
 * @ownership Caller acquires an additional reference balanced by lnv_theme_release.
 * @thread any-thread
 * @stability stable
 */
LNV_API void lnv_theme_retain(LnvTheme *theme);

/**
 * Decrement the reference count of `theme` and free it when the count reaches zero (RFC-0011 §8). NULL is a no-op.
 * @return None.
 * @ownership Releases one reference to `theme`.
 * @thread any-thread
 * @stability stable
 */
LNV_API void lnv_theme_release(LnvTheme *theme);

/**
 * Look up a token by name in `theme` (searching derived tokens before `base`, RFC-0011 §8).
 * @return LNV_OK, LNV_ERR_NOT_FOUND, LNV_ERR_INVALID_ARGUMENT.
 * @ownership Any pointers inside `*out_value` (string, gradient stops, tracks) are borrowed from `theme` while it remains alive.
 * @thread any-thread
 * @stability stable
 */
LNV_API LnvResult lnv_theme_token(const LnvTheme *theme, const char *name, LnvValue *out_value);

/**
 * Set the root theme of `ui` (RFC-0011 §8). Passing NULL resets to built-in Default Light (regular density).
 * When hosted by `LnvApp`, prefer `lnv_app_set_theme()` — otherwise system theme/preference changes overwrite this.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
 * @ownership `ui` retains `theme` and releases any previously bound root theme; one that is replaced in a callback stays
 *            until the outermost callback has returned.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_ui_set_theme(LnvUi *ui, LnvTheme *theme);

/**
 * Set or clear a subtree-scoped theme override on `node` (RFC-0011 §8). Passing NULL clears the override.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
 * @ownership `node` retains `theme` and releases any previously bound override; one that is replaced in a callback stays
 *            until the outermost callback has returned.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_node_set_theme(LnvUi *ui, LnvNode node, LnvTheme *theme);

/**
 * Tell the UI that the user wants less transparency: controls with a `backdropFilter` get an opaque ground instead
 * (RFC-0029 §6.4.8). lnv_app does this by itself when it creates a window, and on LNV_EVENT_SYSTEM_PREFS_CHANGED before it
 * calls the `event` callback of the application: one that does not want it sets it back in both places.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw, or in a function that formats an item), or
 *         LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `ui`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_set_reduced_transparency(LnvUi *ui, bool reduced);
/**
 * Whether lnv_ui_set_reduced_transparency has turned that on.
 * @return The state; false for NULL.
 * @ownership Borrows `ui`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API bool lnv_ui_reduced_transparency(const LnvUi *ui);

/**
 * Make all text larger or smaller, as the user has set it for the whole system: every `fontSize`, from the theme, from a style and set on a
 * node, is multiplied by `scale` where it is used. The property itself keeps its value. What a control does not measure from its text, like
 * a fixed `height`, stays, so leave such a size out where people may want large text. lnv_app does this by itself when it creates a window, and on
 * LNV_EVENT_SYSTEM_PREFS_CHANGED before it calls the `event` callback of the application, unless LNV_APP_PREFS_NO_AUTO_FONT_SCALE is set.
 * @param scale 1 at first; brought into 0.5 to 3.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not finite, or not above 0), LNV_ERR_PRECONDITION (layout/draw, or in a function that formats
 *         an item), or LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `ui`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_set_font_scale(LnvUi *ui, float scale);
/**
 * What lnv_ui_set_font_scale has set.
 * @return The scale; 1 for NULL.
 * @ownership Borrows `ui`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API float lnv_ui_font_scale(const LnvUi *ui);

/**
 * Tell the UI that its window has a ground of its own, like a material of the system (RFC-0054 §4). Then the background that the
 * theme gives to the root is not drawn; one that the application has set on the root itself is. Only the main viewport:
 * a floating window of the dock is an ordinary window. lnv_app does this by itself for LnvWindowDesc::material.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw, or in a function that formats an item), or
 *         LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `ui`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_set_window_ground(LnvUi *ui, bool has_ground);
/**
 * Whether lnv_ui_set_window_ground has turned that on.
 * @return The state; false for NULL.
 * @ownership Borrows `ui`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API bool lnv_ui_window_ground(const LnvUi *ui);

/* ==== Events, Hit-Testing, Capture, Focus, Gestures & Commands (RFC-0011 §2, §6.2, §7) ======= */

/**
 * Push a platform/host input event into `ui`'s pending event queue (RFC-0011 §2, §14).
 * Event payloads and UTF-8 strings are copied into `ui` and processed in arrival order by the next
 * `lnv_ui_update`. When the queue reaches LNV_UI_MAX_QUEUED_EVENTS, new events are dropped with a
 * warning except POINTER_UP and POINTER_CANCEL which are always retained to prevent stuck capture.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_WRONG_THREAD, or LNV_ERR_OUT_OF_MEMORY.
 * @ownership Copies `event` and any referenced strings into `ui`; does not retain `event`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_ui_push_event(LnvUi *ui, const LnvEvent *event);

/**
 * Subscribe `fn` to events of `type` on `node` (RFC-0011 §7.1).
 * Use LNV_HANDLER_PREVIEW for tunnel phase and LNV_HANDLER_HANDLED_TOO to run after `event->handled`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD, or LNV_ERR_OUT_OF_MEMORY.
 * @ownership Writes an optional subscription handle to `*out_sub` (cancel via lnv_ui_unsubscribe); auto-removed when `node` is destroyed.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_node_on(LnvUi *ui, LnvNode node, LnvUiEventType type, uint32_t flags,
                              LnvUiHandlerFn fn, void *user, LnvSubscription *out_sub);

/**
 * Cancel an event handler (or binding) subscription returned by `lnv_node_on` (RFC-0011 §7.1).
 * Guaranteed no further callbacks after return; safe to call from inside a handler; stale/null handle is a no-op.
 * @return None.
 * @ownership Releases the subscription owned by `ui`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API void lnv_ui_unsubscribe(LnvUi *ui, LnvSubscription sub);

/**
 * Register a named UI event handler on `ui` for declarative layouts (RFC-0015 §5.2).
 * Layouts referencing `onClick = "<name>"` dispatch indirectly through this table, so
 * unregistering a handler immediately prevents further calls without dangling function pointers.
 * @param name Non-empty valid UTF-8 identifier (<= 128 bytes, no NUL).
 * @param fn   Handler callback (must be non-NULL).
 * @param user Borrowed caller context passed to `fn`; must remain valid until unregistered or `ui` destroyed.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS (name already registered),
 *         LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @ownership Copies `name`; borrows `user`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_ui_register_handler(LnvUi *ui, const char *name, LnvUiHandlerFn fn, void *user);

/**
 * Unregister a named UI event handler previously added with lnv_ui_register_handler (RFC-0015 §5.2).
 * No-op if `name` is not registered or `ui` is NULL. Safe to call from inside a handler callback;
 * guaranteed no further callbacks to the removed handler after return.
 * @return None.
 * @ownership Releases the internal registration entry.
 * @thread owner-thread
 * @stability stable
 */
LNV_API void lnv_ui_unregister_handler(LnvUi *ui, const char *name);

/**
 * Synthesize and route an event of `type` targeting `target` (RFC-0011 §7.1).
 * Follows the registered routing mode (DIRECT, BUBBLE, or TUNNEL_BUBBLE).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION, or LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `args` only for the duration of the synchronous dispatch.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_ui_dispatch(LnvUi *ui, LnvNode target, LnvUiEventType type, const void *args);

/**
 * Hit-test `point` (viewport DIP) against the most recent completed layout (RFC-0011 §7.2).
 * Respects zIndex and reverse document order, transform inverse, clip, visibility, enabled,
 * hitTestVisible, and custom `hit_test` callbacks.
 * @return The hit LnvNode handle, or `{0}` if nothing was hit or on invalid arguments/wrong thread.
 * @ownership Pure query.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvNode lnv_ui_hit_test(const LnvUi *ui, LnvVec2 point);

/**
 * Capture pointer `pointer_id` onto `node` so all subsequent events for that pointer route directly
 * to `node` without hit-testing until released or pointer up/cancel (RFC-0011 §7.2).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_WRONG_THREAD, or LNV_ERR_OUT_OF_MEMORY.
 * @ownership Borrows `node` handle; automatically released if `node` is destroyed, hidden, or disabled.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_node_capture_pointer(LnvUi *ui, LnvNode node, uint64_t pointer_id);

/**
 * Release pointer capture for `pointer_id` (RFC-0011 §7.2). No-op if not captured.
 * Does nothing during layout and draw but log an error.
 * @return None.
 * @ownership Releases internal capture entry.
 * @thread owner-thread
 * @stability stable
 */
LNV_API void lnv_ui_release_pointer(LnvUi *ui, uint64_t pointer_id);

/**
 * Enable or disable IME text input for a text widget, passing `caret` in `self->node`'s local DIP
 * coordinates (RFC-0011 §6.2, §7.6). UI converts `caret` to viewport DIP and forwards to host services.
 * @return None.
 * @ownership Borrows `self`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API void lnv_widget_set_text_input(const LnvWidgetSelf *self, bool enabled, LnvRect caret);

/**
 * Widget-side extended text-input activation (local DIP `cfg->caret_dip`, converted to viewport DIP
 * by UI and forwarded to `LnvUiHostServices::set_text_input_ex` or legacy `set_text_input`;
 * RFC-0025 §5.1).
 * @thread owner-thread
 * @ownership Borrows `self` and `cfg` for the duration of the call.
 * @return None.
 * @stability experimental
 */
LNV_API void lnv_widget_set_text_input_ex(const LnvWidgetSelf *self, const LnvTextInputConfig *cfg);

/**
 * Schedule a one-shot LNV_UI_EVENT_TIMER delivery to `self->node` at `time_ns` on the UI clock
 * (RFC-0011 §6.2). The earliest pending timer deadline is surfaced through `lnv_ui_needs_frame`.
 * A node has one timer of this kind: while it waits, another call can only make it earlier, and a base class may use it. For more
 * than one, or to move or cancel it, use lnv_widget_set_timer (ui_custom.h).
 * @return None.
 * @ownership Borrows `self`; timer is automatically cancelled if `self->node` is destroyed.
 * @thread owner-thread
 * @stability stable
 */
LNV_API void lnv_widget_request_timer(const LnvWidgetSelf *self, int64_t time_ns);

/**
 * Move keyboard focus to `node` (or clear focus when `node` is `{0}`) with `reason` (RFC-0011 §7.3).
 * Sets LNV_STATE_FOCUSED (and LNV_STATE_FOCUS_VISIBLE for TAB/ARROW) and dispatches FOCUS_LOST / FOCUS_GAINED.
 * `enabled` and `visibility` count as they are set now, also if that was a moment ago.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (the node, or something around it, is disabled, not visible or
 *         not in a window, or the node is not `focusable`; or this is called from measure, arrange or draw),
 *         LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @ownership Updates UI focus state in place.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_node_focus(LnvUi *ui, LnvNode node, LnvFocusReason reason);

/**
 * Query the currently focused node, or `{0}` if no node has focus (RFC-0011 §7.3).
 * @return Focused LnvNode handle or `{0}`.
 * @ownership Pure query.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvNode lnv_ui_focused(const LnvUi *ui);

/**
 * Move focus relative to the currently focused node by Tab order (NEXT/PREV) or geometry (LEFT/RIGHT/UP/DOWN)
 * within the active focus scope (RFC-0011 §7.3).
 * Does nothing during layout and draw, and returns false.
 * @return true if focus moved to a valid focusable node, false otherwise.
 * @ownership Updates UI focus state in place.
 * @thread owner-thread
 * @stability stable
 */
LNV_API bool lnv_ui_move_focus(LnvUi *ui, LnvFocusMove move);

/**
 * Register a scoped or global UI command with optional keyboard shortcut (RFC-0011 §7.4).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, LNV_ERR_PRECONDITION (layout/draw),
 *         LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD, or LNV_ERR_OUT_OF_MEMORY.
 * @ownership Writes command handle to `*out_command`; destroy via lnv_ui_command_destroy or let `ui` reclaim on destroy.
 * @thread owner-thread
 * @stability stable
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_ui_command_create(LnvUi *ui, const LnvCommandDesc *desc, LnvCommand *out_command);

/**
 * Destroy a registered command (RFC-0011 §7.4). Stale/null handle is a no-op.
 * Does nothing during layout and draw but log an error.
 * @return None.
 * @ownership Releases the command owned by `ui`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API void lnv_ui_command_destroy(LnvUi *ui, LnvCommand command);

/**
 * Enable or disable a command (RFC-0011 §7.4). Stale/null handle is a no-op.
 * Does nothing during layout and draw but log an error.
 * @return None.
 * @ownership Mutates command state in place; nodes bound to the command reflect disabled state on next update.
 * @thread owner-thread
 * @stability stable
 */
LNV_API void lnv_ui_command_set_enabled(LnvUi *ui, LnvCommand command, bool enabled);

/**
 * Query whether `command` is valid and currently enabled (RFC-0011 §7.4).
 * @return true if valid and enabled, false otherwise.
 * @ownership Pure query.
 * @thread owner-thread
 * @stability stable
 */
LNV_API bool lnv_ui_command_is_enabled(const LnvUi *ui, LnvCommand command);

/**
 * Execute `command` synchronously (RFC-0011 §7.4). Returns LNV_ERR_PRECONDITION if disabled.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION, or LNV_ERR_WRONG_THREAD.
 * @ownership Invokes the command callback; `command` remains valid unless destroyed by the callback.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_ui_command_execute(LnvUi *ui, LnvCommand command);

/**
 * Look up a registered command by `name` visible from `scope` (RFC-0011 §7.4).
 * When `scope` is `{0}`, searches only global commands. Otherwise walks `scope` and its ancestors
 * up to the root (nearest scope wins) and finally falls back to global commands. Disabled commands
 * are also returned so controls can bind them and display their disabled state.
 * @return LNV_OK, LNV_ERR_NOT_FOUND (`*out_command` set to `{0}`), LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
 * @ownership Writes borrowed handle to `*out_command` (valid until destroyed with lnv_ui_command_destroy or `ui`).
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_ui_find_command(const LnvUi *ui, const char *name, LnvNode scope, LnvCommand *out_command);

/**
 * Format `shortcut` as a human-readable UTF-8 string using platform modifier conventions (RFC-0011 §7.4).
 * Maps LNV_MOD_PRIMARY to "Cmd" on Apple targets and "Ctrl" on Windows/Linux/Android.
 * Passing `buf == NULL` or `cap == 0` queries the required byte length (excluding NUL) in `*out_len`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_WRONG_THREAD.
 * @ownership Writes NUL-terminated UTF-8 into caller-owned `buf`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_ui_shortcut_text(const LnvUi *ui, LnvShortcut shortcut, char *buf, size_t cap, size_t *out_len);

/* ==== Drawing & Custom Window Chrome Hit-Testing (RFC-0011 §2, §15.2) ======================== */

/**
 * Record the UI tree and open overlay popups onto `canvas` in DIP coordinates (RFC-0011 §2).
 * Returns LNV_ERR_PRECONDITION if the UI was created headless (`render2d == NULL`).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `canvas` for the duration of the call; widget `draw` callbacks are read-only.
 * @thread owner-thread
 * @stability stable
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_ui_draw(LnvUi *ui, LnvCanvas *canvas);

/**
 * Query the custom window-chrome region under viewport DIP `point` using the last layout (RFC-0011 §15.2).
 * Returns LNV_WINDOW_HIT_CLIENT if no chrome node is hit or a hit-testable normal control sits on top.
 * @return LnvWindowHit (LNV_WINDOW_HIT_CLIENT..LNV_WINDOW_HIT_CLOSE).
 * @ownership Pure query; safe to call from the platform hit-test callback without pumping events.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvWindowHit lnv_ui_window_hit_test(const LnvUi *ui, LnvVec2 point);

/* ==== Multi-Viewport Operations (RFC-0023 §2.7.1) ============================================ */

/**
 * Update logical dimensions and DPI scale for `viewport` before lnv_ui_update (RFC-0023 §2.7.1).
 * Each viewport maintains independent width, height, and content_scale for mixed-DPI monitors.
 * Must not be called during measure, arrange, or draw callbacks.
 * @thread owner-thread
 * @ownership Borrows `ui` and `metrics`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION,
 *         or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_set_viewport_metrics(LnvUi *ui, LnvViewportId viewport,
                                              const LnvUiViewportMetrics *metrics);

/**
 * Queue an input event targeted at `viewport` (pointer coordinates in viewport-local DIP;
 * `viewport == LNV_VIEWPORT_MAIN` is equivalent to lnv_ui_push_event; RFC-0023 §2.7.1).
 * @thread owner-thread
 * @ownership Copies `event` and referenced strings into `ui`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_push_event_viewport(LnvUi *ui, LnvViewportId viewport,
                                             const LnvEvent *event);

/**
 * Record the subtree of `viewport` onto `canvas` in viewport-local DIP coordinates
 * (`viewport == LNV_VIEWPORT_MAIN` is equivalent to lnv_ui_draw; RFC-0023 §2.7.1).
 * @thread owner-thread
 * @ownership Borrows `ui` and `canvas`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION,
 *         LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_draw_viewport(LnvUi *ui, LnvViewportId viewport, LnvCanvas *canvas);

/**
 * Switch the active OS-focused viewport, transferring global keyboard focus per RFC-0023 §2.7.1.
 * Dispatches LNV_UI_EVENT_FOCUS_LOST on the previous focused node if it belongs to another viewport,
 * then restores the target viewport's cached focus (or its first focusable node).
 * @thread owner-thread
 * @ownership Borrows `ui`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION,
 *         or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_set_active_viewport(LnvUi *ui, LnvViewportId viewport);

/**
 * Query the currently active viewport ID (returns LNV_VIEWPORT_MAIN on NULL or wrong thread).
 * @thread owner-thread
 * @ownership Read-only query.
 * @return Active LnvViewportId.
 * @stability experimental
 */
LNV_API LnvViewportId lnv_ui_active_viewport(const LnvUi *ui);

/**
 * Query the semantic tree root ID for `viewport` (returns `{0}` for unknown viewport or wrong thread).
 * @thread owner-thread
 * @ownership Read-only query.
 * @return Semantic root id for `viewport`, or `{0}`.
 * @stability experimental
 */
LNV_API LnvSemanticId lnv_ui_semantic_root_for_viewport(const LnvUi *ui, LnvViewportId viewport);

/**
 * Query the owning viewport ID of semantic node `id` (returns LNV_VIEWPORT_MAIN if unknown).
 * @thread owner-thread
 * @ownership Read-only query.
 * @return Owning LnvViewportId.
 * @stability experimental
 */
LNV_API LnvViewportId lnv_ui_semantic_viewport(const LnvUi *ui, LnvSemanticId id);

/**
 * Register or clear (`fn == NULL`) a viewport-aware semantic observer (RFC-0023 §2.7.1).
 * Replaces any previously registered observer (v1 or v2).
 * @thread owner-thread
 * @ownership Borrows `user` until replaced or `ui` is destroyed.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_set_semantic_observer_v2(LnvUi *ui, LnvSemanticObserverV2Fn fn, void *user);

/* ==== Data Binding & Standard Observable Store (RFC-0011 §9) ================================= */

/**
 * Create a standard path-based observable key-value store (RFC-0011 §9).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @ownership Caller owns `*out_store` and must destroy it with `lnv_store_destroy`.
 * @thread owner-thread
 * @stability stable
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_store_create(LnvContext *ctx, const LnvStoreDesc *desc, LnvStore **out_store);

/**
 * Destroy a store created by `lnv_store_create` (RFC-0011 §9). NULL is a no-op.
 * @return None.
 * @ownership Releases all stored values and subscriptions owned by `store`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API void lnv_store_destroy(LnvStore *store);

/**
 * Return the embedded `LnvModel` interface pointer for `store` (RFC-0011 §9).
 * @return Borrowed `LnvModel *` valid until `lnv_store_destroy(store)`, or NULL if `store` is NULL.
 * @ownership Borrowed pointer owned by `store`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvModel *lnv_store_model(LnvStore *store);

/**
 * Store a deep copy of `value` at dot-separated `path` and notify matching/prefix subscribers (RFC-0011 §9).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @ownership Copies `value` into `store`; caller retains ownership of input buffers.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_store_set(LnvStore *store, const char *path, const LnvValue *value);

/**
 * Read the value stored at `path` (RFC-0011 §9).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, or LNV_ERR_WRONG_THREAD.
 * @ownership Returned views (strings, brush stops, tracks) are borrowed and valid until the next `lnv_store_set` or destroy.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_store_get(const LnvStore *store, const char *path, LnvValue *out_value);

/** lnv_store_set of a bool. @thread owner-thread @ownership Borrows `path`. @return As lnv_store_set. @stability stable */
LNV_INLINE LnvResult lnv_store_set_bool(LnvStore *store, const char *path, bool v)
{
    const LnvValue value = lnv_value_bool(v);
    return lnv_store_set(store, path, &value);
}
/** lnv_store_set of an integer. @thread owner-thread @ownership Borrows `path`. @return As lnv_store_set. @stability stable */
LNV_INLINE LnvResult lnv_store_set_int(LnvStore *store, const char *path, int32_t v)
{
    const LnvValue value = lnv_value_int(v);
    return lnv_store_set(store, path, &value);
}
/** lnv_store_set of a number. @thread owner-thread @ownership Borrows `path`. @return As lnv_store_set. @stability stable */
LNV_INLINE LnvResult lnv_store_set_float(LnvStore *store, const char *path, float v)
{
    const LnvValue value = lnv_value_float(v);
    return lnv_store_set(store, path, &value);
}
/** lnv_store_set of a text; NULL is "". @thread owner-thread @ownership Copies `utf8`. @return As lnv_store_set. @stability stable */
LNV_INLINE LnvResult lnv_store_set_string(LnvStore *store, const char *path, const char *utf8)
{
    const LnvStr s = lnv_str_from_cstr(utf8);
    const LnvValue value = lnv_value_string(s.ptr, s.len);
    return lnv_store_set(store, path, &value);
}

/**
 * Bind `prop` on `node` to `desc->model` at `desc->path` (RFC-0011 §9).
 * Pulls the initial value immediately; subsequent model changes batch until the next `lnv_ui_update`.
 * Cancel with `lnv_ui_unsubscribe` or `lnv_node_clear`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION, LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @ownership `desc->model` is borrowed and must outlive the binding; optional `*out_sub` receives the subscription handle.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_node_bind(LnvUi *ui, LnvNode node, LnvPropId prop, const LnvBindingDesc *desc,
                                LnvSubscription *out_sub);

/* ==== Same-Surface Overlay Popups (RFC-0011 §10) ============================================= */

/**
 * Open a detached node in the same-surface overlay layer above the root tree (RFC-0011 §10).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION, LNV_ERR_OUT_OF_MEMORY,
 *         or LNV_ERR_WRONG_THREAD.
 * @ownership `desc->content` must be a valid detached non-root node; remains owned by `ui` and is detached on close.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_ui_open_popup(LnvUi *ui, const LnvPopupDesc *desc);

/**
 * Close an open popup by its `content` node, detaching it (not destroying it) and emitting `LNV_UI_EVENT_POPUP_CLOSED` (RFC-0011 §10).
 * Closing a node that is not currently an open popup is a no-op.
 * @return None.
 * @ownership `content` remains alive and detached; caller may reuse or destroy it.
 * @thread owner-thread
 * @stability stable
 */
LNV_API void lnv_ui_close_popup(LnvUi *ui, LnvNode content);

/* ==== Derived Semantics Tree (RFC-0011 §11) ================================================== */

/**
 * Query derived accessibility/testing semantics for `node` (RFC-0011 §11).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @ownership Returned string pointers in `*out` are borrowed and valid until the next `lnv_ui_semantics` or
 *            `lnv_ui_semantic_info` call on the same widget, or the next `lnv_ui_update` or node mutation.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_ui_semantics(const LnvUi *ui, LnvNode node, LnvSemantics *out);

/**
 * Enumerate semantic children of `node`, skipping unnamed `LNV_ROLE_GENERIC` containers by hoisting their children (RFC-0011 §11).
 * Passing `out == NULL` or `max == 0` returns the total count without writing.
 * @return Total number of semantic children (may exceed `max`).
 * @ownership Writes up to `max` node handles into caller-owned `out`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API uint32_t lnv_ui_semantic_children(const LnvUi *ui, LnvNode node, LnvNode *out, uint32_t max);

/**
 * Invoke a semantic action (`LNV_SEM_ACTION_*`) on `node` (RFC-0011 §11).
 * @return What lnv_ui_semantic_action_ex returns for `node` itself.
 * @ownership Borrows optional `arg` (required for `LNV_SEM_ACTION_SET_VALUE`) for the duration of the call.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_ui_semantic_action(LnvUi *ui, LnvNode node, uint32_t action, const LnvValue *arg);

/**
 * Return the root semantic ID of `ui` (invalid `{0}` if `ui` is NULL or has no root; RFC-0017 §2.3).
 * @return Root semantic ID, or `{ {0}, 0, 0 }` on error.
 * @ownership Pure query.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvSemanticId lnv_ui_semantic_root(const LnvUi *ui);

/**
 * Query full semantic metadata for `id` (real node or widget-owned virtual child; RFC-0017 §2.3).
 * Caller must set `out_info->size = sizeof(LnvSemanticInfo)` (e.g. via `lnv_semantic_info_init()`).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_NOT_FOUND (unknown virtual sub_id),
 *         or LNV_ERR_WRONG_THREAD.
 * @ownership Borrowed strings inside `out_info->base` remain valid until the next `lnv_ui_semantic_info` or
 *            `lnv_ui_semantics` call on the same widget (including its virtual children), or the next mutation of `ui`;
 *            copy them before querying another item.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_ui_semantic_info(const LnvUi *ui, LnvSemanticId id, LnvSemanticInfo *out_info);

/**
 * Return the semantic parent of `id`, skipping unnamed `LNV_ROLE_GENERIC` ancestors (RFC-0017 §2.3).
 * For a virtual child `{owner, sub_id}`, returns `{owner, 0}` (or the nearest non-transparent ancestor).
 * @return Parent semantic ID, or `{ {0}, 0, 0 }` for root or invalid/stale IDs.
 * @ownership Pure query.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvSemanticId lnv_ui_semantic_parent(const LnvUi *ui, LnvSemanticId id);

/**
 * Enumerate semantic children of `id` (both real non-transparent child nodes and widget-declared
 * virtual children in deterministic navigation order; RFC-0017 §2.3).
 * Passing `out == NULL` or `max == 0` returns the total child count without writing.
 * @return Total semantic child count (may exceed `max`; 0 on error or invalid ID).
 * @ownership Writes up to `max` semantic IDs into caller-owned `out`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API uint32_t lnv_ui_semantic_children_ex(const LnvUi *ui, LnvSemanticId id,
                                             LnvSemanticId *out, uint32_t max);

/**
 * Return the currently focused semantic node (including virtual sub-focus such as a focused
 * TabView tab header or SplitView splitter), or `{ {0}, 0, 0 }` if nothing is focused (RFC-0017 §2.3).
 * @return Focused semantic ID, or `{ {0}, 0, 0 }`.
 * @ownership Pure query.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvSemanticId lnv_ui_semantic_focused(const LnvUi *ui);

/**
 * Hit-test the semantic tree at window DIP coordinates `point_dip` (top-most open popup first,
 * then root tree; resolves virtual children and walks up past unnamed GENERIC containers; RFC-0017 §2.3).
 * @return Hit semantic ID, or `{ {0}, 0, 0 }` if outside window/root.
 * @ownership Pure query.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvSemanticId lnv_ui_semantic_hit_test(const LnvUi *ui, LnvVec2 point_dip);

/**
 * Invoke a single semantic action bit (`LNV_SEM_ACTION_*`) on `id` (real node or virtual child; RFC-0017 §2.3).
 * Disabled or hidden targets return LNV_ERR_PRECONDITION; unsupported action bits return LNV_ERR_UNSUPPORTED.
 * An action that was carried out returns LNV_OK although a handler of the application then destroyed `id`, as the
 * click on a button that closes its dialog does.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE (`id` is gone, or the application destroyed it before the
 *         action was done; for an item of a list, a tree or a table also if it destroyed that view in something that this
 *         called), LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION (also during layout/draw), LNV_ERR_UNSUPPORTED,
 *         LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @ownership Borrows optional `arg` for the duration of the call.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_ui_semantic_action_ex(LnvUi *ui, LnvSemanticId id, uint32_t action, const LnvValue *arg);

/**
 * Register or clear the semantic change observer for `ui` (RFC-0017 §3.2).
 * Passing `fn == NULL` disables delta tracking (zero allocation and zero tracking overhead).
 * Replacing an existing observer overwrites it; at most one observer is attached per `LnvUi`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `user` until cleared or `lnv_ui_destroy`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_ui_set_semantic_observer(LnvUi *ui, LnvSemanticObserverFn fn, void *user);

/**
 * Queue a transient live-region announcement (valid UTF-8, <= LNV_UI_MAX_ANNOUNCE_BYTES; RFC-0017 §3.2).
 * No-op if no semantic observer is registered or `politeness == LNV_LIVE_OFF`. One that comes from the same `source` before the next
 * update takes the place of the first, which is not heard then: two sentences need two sources, or two updates.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @ownership Copies `utf8_text` into internal frame scratch buffer until delivered at end of `lnv_ui_update`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_ui_semantic_announce(LnvUi *ui, LnvSemanticId source,
                                           LnvLiveRegion politeness, const char *utf8_text);

/**
 * Query the visual line (`unit == 0`) or logical paragraph (`unit == 1`) UTF-8 byte range
 * `[out_start_byte, out_end_byte)` around `byte_offset` on semantic node `id` (RFC-0023 §4.2).
 * Password fields (`LNV_SEM_FLAG_IS_PASSWORD`) always return `[0, total_len)`.
 * @thread ui-thread
 * @ownership Borrows `ui`; writes `*out_start_byte` and `*out_end_byte`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_semantic_text_unit_range(const LnvUi *ui, LnvSemanticId id,
                                                  uint32_t unit, uint32_t byte_offset,
                                                  uint32_t *out_start_byte, uint32_t *out_end_byte);

/**
 * Query visible line bounding rectangles (window DIP) for UTF-8 byte range `[start_byte, end_byte)`
 * on semantic node `id` (RFC-0023 §4.2). Writes total count to `*out_total`.
 * Password fields emit at most 1 whole-control content rect (or 0 if degenerate/invisible).
 * @thread ui-thread
 * @ownership Borrows `ui`; writes up to `max_rects` entries to caller-owned `out_rects` and `*out_total`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_semantic_text_rects(const LnvUi *ui, LnvSemanticId id,
                                             uint32_t start_byte, uint32_t end_byte,
                                             LnvRect *out_rects, uint32_t max_rects,
                                             uint32_t *out_total);

/**
 * Hit-test window DIP point `point_dip` to the nearest UTF-8 code-point boundary byte offset
 * on semantic node `id` (RFC-0023 §4.2). Password fields always return `0` when inside bounds.
 * @thread ui-thread
 * @ownership Borrows `ui`; writes `*out_byte_offset`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_semantic_text_hit_test(const LnvUi *ui, LnvSemanticId id,
                                                LnvVec2 point_dip, uint32_t *out_byte_offset);

/* ==== Built-in UI String Override Table (RFC-0023 §8.3) ====================================== */

typedef uint32_t LnvUiStringId;
#define LNV_UI_STR_CUT            0u /* "Cut"        — TextField / TextArea context menu & command */
#define LNV_UI_STR_COPY           1u /* "Copy"       — TextField / TextArea / RichText context menu & command */
#define LNV_UI_STR_PASTE          2u /* "Paste"      — TextField / TextArea context menu & command */
#define LNV_UI_STR_SELECT_ALL     3u /* "Select All" — TextField / TextArea context menu & command */
#define LNV_UI_STR_COMBO_EMPTY    4u /* "No items"   — ComboBox empty dropdown placeholder */
#define LNV_UI_STR_TOAST_DISMISS  5u /* "Dismiss"    — Toast dismiss button label & accessible name */
#define LNV_UI_STR_SPIN_INCREMENT 6u /* "Increment"  — SpinBox increment button accessible name */
#define LNV_UI_STR_SPIN_DECREMENT 7u /* "Decrement"  — SpinBox decrement button accessible name */
/* Told to users of a screen reader when something has been dragged, or moved with the keyboard (RFC-0040 §8.3) */
#define LNV_UI_STR_DRAG_MOVED     8u /* "Moved to {0} of {1}" — rows of a list: where the first of them is now, how many there are */
#define LNV_UI_STR_DRAG_DROPPED   9u /* "Dropped {0} items" */
#define LNV_UI_STR_DRAG_REFUSED  10u /* "Cannot drop here" */
#define LNV_UI_STR_DRAG_CANCELLED 11u /* "Drag cancelled" */
/* Calendar (RFC-0041): only for screen readers */
#define LNV_UI_STR_TODAY         12u /* "Today"      — behind the date of today */
#define LNV_UI_STR_PREVIOUS      13u /* "Previous"   — the button that goes back by a month, a year or 12 years */
#define LNV_UI_STR_NEXT          14u /* "Next"       — the one that goes forward */
/* ColorPicker (RFC-0041): only for screen readers */
#define LNV_UI_STR_SATURATION    15u /* "Saturation" — the plane, from left to right */
#define LNV_UI_STR_BRIGHTNESS    16u /* "Brightness" — the plane, from the bottom to the top */
#define LNV_UI_STR_HUE           17u /* "Hue"        — the first bar */
#define LNV_UI_STR_OPACITY       18u /* "Opacity"    — the second bar */
#define LNV_UI_STR_HEX_COLOR     19u /* "Hex color"  — the text field */
/* DateTimePicker (RFC-0041): only for screen readers */
#define LNV_UI_STR_TIME          20u /* "Time"       — the time field in the popup */
/* Document tabs (RFC-0028 §8.1): appended to accessible description */
#define LNV_UI_STR_TAB_MODIFIED  21u /* "modified"   — dirty / unsaved tab state */
#define LNV_UI_STR_TAB_PINNED    22u /* "pinned"     — pinned tab state */
/* Told to users of a screen reader behind the title when Ctrl+Tab goes to another tab (RFC-0028 §8.4) */
#define LNV_UI_STR_TAB_POSITION  23u /* "{0} of {1}" — its place in the list, how many there are */
/* Viewport3D (RFC-0024 §5.6): its description for a screen reader, if it has no other */
#define LNV_UI_STR_VIEW_TURNS    24u /* "The arrow keys turn it" — `controller` is orbit */
#define LNV_UI_STR_VIEW_MOVES    25u /* "The arrow keys move it" — panZoom */
/* What can be done with a row or a thing that opens, where the system has no words of its own for it (RFC-0059 §5.3) */
#define LNV_UI_STR_MOVE_UP       26u /* "Move up"    — one place towards the first row */
#define LNV_UI_STR_MOVE_DOWN     27u /* "Move down"  — one place towards the last row */
#define LNV_UI_STR_EXPAND        28u /* "Expand" */
#define LNV_UI_STR_COLLAPSE      29u /* "Collapse" */
/* ToolBar & CommandPalette built-in strings (KI-353) */
#define LNV_UI_STR_TOOLBAR_MORE   30u /* "More toolbar items"   — ToolBar overflow button accessible name */
#define LNV_UI_STR_PALETTE_PROMPT 31u /* "Type a command..."    — CommandPalette search input placeholder */
#define LNV_UI_STR_PALETTE_EMPTY  32u /* "No matching commands" — CommandPalette empty state text & live announcement */
#define LNV_UI_STR_PALETTE_COUNT  33u /* "Results: {0}"         — CommandPalette live announcement of result count */
#define LNV_UI_STR_PALETTE_SEARCH 34u /* "Searching..."         — CommandPalette async provider searching status */
/* What something is, where the system does not say it itself (Android; RFC-0059 §5.3) */
#define LNV_UI_STR_LINK          35u /* "Link" */
#define LNV_UI_STR_TAB           36u /* "Tab"        — one of several pages; not the key */
/* The rows of a TableView are in the order of this column */
#define LNV_UI_STR_SORTED_UP     37u /* "Sorted ascending" */
#define LNV_UI_STR_SORTED_DOWN   38u /* "Sorted descending" */
/* A CheckBox with LNV_PROP_INDETERMINATE, where the system only knows yes and no (Android, iOS) */
#define LNV_UI_STR_PARTLY_CHECKED 39u /* "Partly checked" */

#define LNV_UI_STR_MAX_ENTRY_BYTES 1024u
#define LNV_UI_STR_MAX_ENTRIES     256u
#define LNV_UI_STR_MAX_TOTAL_BYTES 65536u

typedef struct LnvUiStringEntry {
    LnvUiStringId id;
    const char *utf8;   /* valid NUL-terminated UTF-8 string */
} LnvUiStringEntry;

/**
 * Replace the UI's built-in string override table with a validated deep copy of `entries[0..count-1]`.
 * Unspecified IDs fall back to built-in English; unknown future IDs are ignored.
 * Duplicate known IDs in the same call return LNV_ERR_INVALID_ARGUMENT.
 * Passing `(ui, NULL, 0)` clears all overrides. Marks affected widgets dirty for layout and semantics.
 * On validation or allocation failure, the previous override table remains intact.
 * @thread ui-thread
 * @ownership Copies all UTF-8 strings into ui-owned storage; caller may free entries immediately.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY,
 *         LNV_ERR_PRECONDITION (layout/draw), or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_set_string_overrides(LnvUi *ui,
                                              const LnvUiStringEntry *entries, uint32_t count);

/* ==== Phase 3 Extended Widgets: LnvListModel, ListView & SplitView (RFC-0014) ================ */

#define LNV_LIST_NO_INDEX UINT32_MAX
#define LNV_LIST_MAX_ITEMS 10000000u  /* 10M hard safety cap */

typedef struct LnvListModel LnvListModel;

typedef uint32_t LnvListChangeKind;
#define LNV_LIST_CHANGE_RESET 0u      /* whole model replaced/sorted/filtered; index/count/to_index ignored */
#define LNV_LIST_CHANGE_INSERT 1u     /* [index, index + count) inserted */
#define LNV_LIST_CHANGE_REMOVE 2u     /* [index, index + count) removed */
#define LNV_LIST_CHANGE_MOVE 3u       /* [index, index + count) moved to to_index (post-remove coordinates) */
#define LNV_LIST_CHANGE_UPDATE 4u     /* [index, index + count) mutated in place; count and keys unchanged */

typedef struct LnvListChange {
    LnvListChangeKind kind;
    uint32_t index;
    uint32_t count;
    uint32_t to_index;                /* MOVE only; 0 for other kinds */
} LnvListChange;

typedef void (*LnvListModelChangedFn)(void *user, const LnvListChange *change);

/**
 * What a view (`ListView`, `TableView`, `ComboBox`) asks its model, at any time on the thread of the UI, also during layout.
 * Query callbacks (`count`, `item_key`, `item_view_type`, `index_of_key`) must not mutate the model or emit change
 * notifications; defer model changes to an event handler or the next update.
 * `subscribe`: call `fn` when something has really changed, once for each change. A model that calls it each time it is asked
 * makes the view ask again, and the UI is drawn for ever.
 * @stability stable
 */
typedef struct LnvListModelVtbl {
    uint32_t size;
    uint32_t (*count)(const LnvListModel *model);
    uint64_t (*item_key)(const LnvListModel *model, uint32_t index);        /* optional: NULL -> (uint64_t)index + 1u */
    uint32_t (*item_view_type)(const LnvListModel *model, uint32_t index);  /* optional: NULL -> 0u */
    uint32_t (*index_of_key)(const LnvListModel *model, uint64_t key);      /* optional: NULL -> RESET clears selection */
    LnvResult (*subscribe)(LnvListModel *model, LnvListModelChangedFn fn, void *user, uint64_t *out_token);
    void (*unsubscribe)(LnvListModel *model, uint64_t token);
} LnvListModelVtbl;

/** @thread any-thread @ownership None. @return A zeroed LnvListModelVtbl with `size` set. @stability experimental */
LNV_INLINE LnvListModelVtbl lnv_list_model_vtbl_default(void)
{
    LnvListModelVtbl d;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    return d;
}

struct LnvListModel {
    const LnvListModelVtbl *vtbl;     /* embed as the first member of your list model */
};

typedef struct LnvListSelectionEventArgs {
    uint32_t primary_index;           /* anchor/focused selected index, or LNV_LIST_NO_INDEX */
    uint32_t selected_count;
} LnvListSelectionEventArgs;

typedef struct LnvListItemEventArgs {
    uint32_t index;
    uint64_t key;
} LnvListItemEventArgs;

typedef struct LnvSplitResizeEventArgs {
    uint32_t splitter_index;          /* 0 = between pane 0 and pane 1 */
    float before_size;                /* DIP of pane before splitter */
    float after_size;                 /* DIP of pane after splitter */
} LnvSplitResizeEventArgs;

/**
 * Item factory and binding delegate for `ListView` (RFC-0014 §3.2).
 *
 * Ownership & lifetime rules:
 * - `create_item` (required): allocates and returns a detached subtree root in `*out_node` for `view_type`.
 *   Ownership transfers to the `ListView`, which attaches, recycles, and eventually destroys the node.
 *   Must not fail silently; return a non-OK `LnvResult` on error without setting `*out_node`. For
 *   LNV_ERR_OUT_OF_MEMORY lnv_ui_update returns it, and the next one asks for the item again; after any other error
 *   the row stays empty until the view is laid out for another reason.
 * - `bind_item` (required): binds `model` row `index` into `item_node`. The `ListView` retains ownership of
 *   `item_node`; `bind_item` must not destroy or reparent `item_node`, and must not mutate the model or emit model
 *   change notifications (defer model changes to an event handler or the next update).
 * - `unbind_item` (optional): called before `item_node` is detached into the recycle pool or destroyed so the
 *   application can detach bindings or release row-attached resources. Must not destroy or reparent `item_node`,
 *   mutate the model, or emit model change notifications.
 * - `user`: opaque caller context passed to all callbacks; must outlive the delegate registration.
 */
typedef struct LnvListViewDelegate {
    uint32_t size;
    LnvResult (*create_item)(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out_node);
    void (*bind_item)(LnvUi *ui, LnvNode item_node, const LnvListModel *model, uint32_t index, void *user);
    void (*unbind_item)(LnvUi *ui, LnvNode item_node, void *user);          /* optional */
    void *user;
    /* The header of the group that row `index` is in, or LNV_LIST_NO_INDEX; of a header, itself. Rows above `index` only (RFC-0050 §3). */
    uint32_t (*header_of)(const LnvListModel *model, uint32_t index, void *user);   /* optional; at the end */
} LnvListViewDelegate;

LNV_INLINE LnvListViewDelegate lnv_list_view_delegate_default(void)
{
    LnvListViewDelegate d;
    d.size = (uint32_t)sizeof(LnvListViewDelegate);
    d.create_item = NULL;
    d.bind_item = NULL;
    d.unbind_item = NULL;
    d.user = NULL;
    d.header_of = NULL;
    return d;
}

typedef uint32_t LnvListScrollAlign;
#define LNV_LIST_SCROLL_NEAREST 0u
#define LNV_LIST_SCROLL_START 1u
#define LNV_LIST_SCROLL_CENTER 2u
#define LNV_LIST_SCROLL_END 3u

/**
 * Attach or clear the borrowed data model of `list_view` (passing NULL detaches and recycles realized items, RFC-0014 §3).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE (also if the application destroyed `list_view` in
 *         something that this called), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD, or LNV_ERR_PRECONDITION (called
 *         while the same `list_view` gives its rows to the delegate or takes in a change of its model, or during
 *         layout/draw).
 * @ownership Borrows `model`; caller must keep `model` alive until detached or `list_view` is destroyed.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_list_view_set_model(LnvUi *ui, LnvNode list_view, LnvListModel *model);

/**
 * Set or clear the item factory/binder delegate of `list_view` (passing NULL destroys pooled items, RFC-0014 §3).
 * Each row's root node always fills the full row extent; to align content to one side, wrap it inside a `Row` or `Stack`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE (also if the application destroyed `list_view` in
 *         something that this called), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD, or LNV_ERR_PRECONDITION (called
 *         while the same `list_view` gives its rows to the delegate or takes in a change of its model, or during
 *         layout/draw).
 * @ownership Copies `*delegate`; `delegate->user` is borrowed until replaced or `list_view` is destroyed.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_list_view_set_delegate(LnvUi *ui, LnvNode list_view, const LnvListViewDelegate *delegate);

/**
 * Scroll `list_view` so row `index` is aligned per `align` (RFC-0014 §3).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE (also if the application destroyed `list_view` in
 *         something that this called), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @ownership Updates `scrollOffset` directly or via UI clock animation when `animate` is true.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_list_view_scroll_to_index(LnvUi *ui, LnvNode list_view, uint32_t index,
                                                LnvListScrollAlign align, bool animate);

/**
 * Replace the selection set of `list_view` (RFC-0014 §3).
 * In `single` mode, `count > 1` returns LNV_ERR_INVALID_ARGUMENT; in `none` mode, `count > 0` returns LNV_ERR_PRECONDITION.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_STALE_HANDLE (also if the application
 *         destroyed `list_view` in something that this called), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @ownership Copies indices into internal range-compressed storage.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_list_view_set_selection(LnvUi *ui, LnvNode list_view,
                                              const uint32_t *indices, uint32_t count);

/**
 * Clear all selected indices on `list_view` (RFC-0014 §3).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE (also if the application destroyed `list_view` in
 *         something that this called), or LNV_ERR_WRONG_THREAD.
 * @ownership Mutates internal selection state in place.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_list_view_clear_selection(LnvUi *ui, LnvNode list_view);

/**
 * Return whether row `index` is currently selected in `list_view` (RFC-0014 §3).
 * @return true if selected, false otherwise.
 * @ownership Pure query.
 * @thread owner-thread
 * @stability stable
 */
LNV_API bool lnv_list_view_is_selected(const LnvUi *ui, LnvNode list_view, uint32_t index);

/**
 * Return total number of selected indices in `list_view` (RFC-0014 §3).
 * @return Selected row count (0 if invalid or none).
 * @ownership Pure query.
 * @thread owner-thread
 * @stability stable
 */
LNV_API uint32_t lnv_list_view_selected_count(const LnvUi *ui, LnvNode list_view);

/**
 * Copy up to `max` selected indices (ascending) into `out_indices`; passing `out_indices == NULL`
 * or `max == 0` queries the total count (RFC-0014 §3).
 * @return Total number of selected indices (may exceed `max`).
 * @ownership Writes into caller-owned `out_indices`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API uint32_t lnv_list_view_selected_indices(const LnvUi *ui, LnvNode list_view,
                                                uint32_t *out_indices, uint32_t max);

/**
 * Return current keyboard-focused row index in `list_view`, or LNV_LIST_NO_INDEX if none (RFC-0014 §3).
 * @return Focused row index or LNV_LIST_NO_INDEX.
 * @ownership Pure query.
 * @thread owner-thread
 * @stability stable
 */
LNV_API uint32_t lnv_list_view_focused_index(const LnvUi *ui, LnvNode list_view);

/* ==== Phase 3 Extended Widgets: Menu, Dialog, TabView (RFC-0014 §5-§7) ======================= */

/**
 * Open a detached `Menu` node anchored to `anchor` using the UI overlay layer (LNV_POPUP_LIGHT_DISMISS).
 * Saves the current focus node and restores it when the menu chain closes (RFC-0014 §5.3).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not Menu or already attached), LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_PRECONDITION (already open), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @ownership `menu` remains owned by `ui` and is detached (not destroyed) on close.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_menu_open(LnvUi *ui, LnvNode menu, LnvNode anchor,
                                LnvPopupPlacement placement, LnvVec2 offset);

/**
 * Open a detached `Menu` node as a context menu at `viewport_point` (DIP), inheriting theme/font/RTL
 * from `anchor` (or root when `anchor` is `{0}`) (RFC-0014 §5.3).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION,
 *         LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @ownership `menu` remains owned by `ui` and is detached (not destroyed) on close.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_menu_open_context(LnvUi *ui, LnvNode menu, LnvNode anchor, LnvVec2 viewport_point);

/**
 * Close an open `Menu` and any open descendant submenus. No-op if not currently open (RFC-0014 §5.3).
 * @return None.
 * @ownership Detaches open menu nodes; does not destroy them.
 * @thread owner-thread
 * @stability stable
 */
LNV_API void lnv_menu_close(LnvUi *ui, LnvNode menu);

#define LNV_DIALOG_RESULT_NONE   0
#define LNV_DIALOG_RESULT_ACCEPT 1
#define LNV_DIALOG_RESULT_CANCEL 2

typedef struct LnvDialogCloseEventArgs {
    int32_t result;             /* LNV_DIALOG_RESULT_* or application-defined int32 */
    LnvPopupCloseReason reason; /* PROGRAM / OUTSIDE / ESCAPE */
} LnvDialogCloseEventArgs;

/**
 * Open a detached `Dialog` node centered in the viewport via the UI overlay layer (RFC-0014 §6.2).
 * Inherits theme/font/RTL from `anchor` (or root when `anchor` is `{0}`). Moves focus into the
 * dialog (first focusable descendant, or the dialog itself) and saves previous focus for restoration.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not Dialog or attached), LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_PRECONDITION (already open), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @ownership `dialog` remains owned by `ui` and is detached (not destroyed) on close.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_dialog_open(LnvUi *ui, LnvNode dialog, LnvNode anchor);

/**
 * Programmatically close an open `Dialog` with `result`, emitting `onClose` (reason = PROGRAM)
 * and restoring focus to the node focused before `lnv_dialog_open` (if still valid and visible).
 * No-op if `dialog` is not open (RFC-0014 §6.2).
 * @return None.
 * @ownership Detaches `dialog`; does not destroy it.
 * @thread owner-thread
 * @stability stable
 */
LNV_API void lnv_dialog_close(LnvUi *ui, LnvNode dialog, int32_t result);

/**
 * Return whether `dialog` is currently open in the overlay layer (RFC-0014 §6.2).
 * @return true if open, false otherwise.
 * @ownership Pure query.
 * @thread owner-thread
 * @stability stable
 */
LNV_API bool lnv_dialog_is_open(const LnvUi *ui, LnvNode dialog);

/** args of onTabChange: emitted when the viewed page or its index changes, including when pages
 *  move/insert/remove around the same page or when removing the viewed page brings the next page
 *  into the same index (`old_index == new_index`). Note: `LNV_PROP_SELECTED_INDEX` on TabView is
 *  the application's requested index; when that page is disabled (`LNV_PROP_TAB_VIEW_DISABLED`),
 *  the nearest enabled page is displayed without changing `selectedIndex` or emitting onTabChange,
 *  and re-enabling that page brings it back into view. */
typedef struct LnvTabChangeEventArgs {
    int32_t old_index;
    int32_t new_index;
} LnvTabChangeEventArgs;

typedef struct LnvTabCloseEventArgs {
    int32_t index;
    LnvNode page;
} LnvTabCloseEventArgs;

/* ==== VideoView Widget (RFC-0019 §6.2; zero dependency on Lunivect::Media; @stability experimental) ==== */

#define LNV_VIDEO_VIEW_MAX_SUBTITLE_CUES 8u
#define LNV_VIDEO_VIEW_MAX_SUBTITLE_CUE_BYTES 4096u
#define LNV_VIDEO_VIEW_MAX_SUBTITLE_SPANS 64u

#define LNV_VIDEO_SUB_STYLE_BOLD      (1u << 0)
#define LNV_VIDEO_SUB_STYLE_ITALIC    (1u << 1)
#define LNV_VIDEO_SUB_STYLE_UNDERLINE (1u << 2)
#define LNV_VIDEO_SUB_STYLE_COLOR     (1u << 3)

typedef struct LnvVideoSubtitleSpan {
    uint32_t  byte_offset;
    uint32_t  byte_len;
    uint32_t  style_flags; /* LNV_VIDEO_SUB_STYLE_* */
    LnvColor8 color;
} LnvVideoSubtitleSpan;

typedef struct LnvVideoSubtitleCue {
    const char                 *utf8;
    uint32_t                    utf8_size;
    const LnvVideoSubtitleSpan *spans;
    uint32_t                    span_count;
    uint32_t                    align;        /* 0=center, 1=start, 2=end */
    float                       line_percent; /* < 0 = default bottom */
} LnvVideoSubtitleCue;

/**
 * Bind the current Render2D YUV frame to a VideoView node (zero dependency on Lunivect::Media; RFC-0019 §6.2).
 * Pass `frame == NULL` to clear the video surface.
 * Only invalidates render (lnv_node_invalidate_render) unless `display_width`/`display_height` changed.
 * Safe against stale GPU handles: during draw, VideoView checks texture validity via lnv_gpu_texture_desc
 * and draws background only if stale, never poisoning LnvCanvas sticky error state.
 *
 * @thread owner-thread
 * @ownership Copies descriptor struct; borrows `frame->planes` until next set_frame or clear.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not a VideoView), LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_video_view_set_frame(LnvUi *ui, LnvNode node,
                                           const LnvGpuYuvFrame *frame,
                                           uint32_t display_width, uint32_t display_height);

/**
 * Update the active subtitle cues displayed over a VideoView node (copied into node cache; RFC-0019 §6.2).
 * Pass `cue_count == 0` (or `cues == NULL`) to clear subtitles.
 * If cues are byte-identical to the currently cached cues, returns LNV_OK with ZERO heap allocation
 * and ZERO text re-shaping.
 *
 * @thread owner-thread
 * @ownership Copies UTF-8 text and style spans into the node's subtitle layout cache.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD,
 *         LNV_ERR_LIMIT_EXCEEDED (> 8 simultaneous cues or > 4 KiB per cue), or LNV_ERR_OUT_OF_MEMORY.
 * @stability experimental
 */
LNV_API LnvResult lnv_video_view_set_subtitle(LnvUi *ui, LnvNode node,
                                              const LnvVideoSubtitleCue *cues, uint32_t cue_count);

/* ==== AnimatedImage frame source interface (RFC-0049 §4, experimental) ======================= */

typedef struct LnvUiFrame {
    const void *pixels;                    /* RGBA8, straight alpha, the whole picture; stays as it is until `next` gives another one */
    uint32_t row_pitch;                    /* bytes per row; 0 = width * 4 */
    int64_t duration_ns;                   /* how long this frame is shown */
    uint32_t dirty_x, dirty_y, dirty_width, dirty_height;   /* what differs from the frame before */
} LnvUiFrame;

typedef struct LnvUiFrames {
    uint32_t size;                         /* = sizeof(LnvUiFrames) */
    void *user;                            /* which source it is: no two have the same, except for NULL */
    uint32_t width, height;
    uint32_t loop_count;                   /* 0: for ever */
    /* The next frame; `restart`: the first one again, also after the end. LNV_ERR_NOT_FOUND after the last one; any other error ends this time through as well,
     * and the pixels that it gave before may have changed. */
    LnvResult (*next)(void *user, bool restart, LnvUiFrame *out_frame);
    void (*release)(void *user);           /* optional; called once when the widget no longer needs it */
} LnvUiFrames;

/** @thread any-thread @ownership None. @return A zeroed LnvUiFrames with `size` set. @stability experimental */
LNV_INLINE LnvUiFrames lnv_ui_frames_default(void)
{
    LnvUiFrames d;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    return d;
}

/**
 * Attach an animated frame source to an `AnimatedImage` node, or pass NULL to clear it.
 * Replaces any previous source (calling its `release` once). Fetches frame 0 immediately; if
 * `frames` is rejected or frame 0 fails, returns an error without calling `frames->release`, and the previous source stays.
 * The source that is there already (the same `user`; if that is NULL, the same `release`) starts again and is not released.
 *
 * @thread ui-thread
 * @ownership Borrows `ui`; on `LNV_OK` takes ownership of `frames->user` until `release` is called.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD,
 *         LNV_ERR_LIMIT_EXCEEDED (exceeds `LNV_GPU_TEXTURE_SIZE_LIMIT`), LNV_ERR_OUT_OF_MEMORY,
 *         or the error returned by `frames->next` on frame 0.
 * @stability experimental
 */
LNV_API LnvResult lnv_animated_image_set_frames(LnvUi *ui, LnvNode node, const LnvUiFrames *frames);

/* ==== ParticleView (T6-FX-08, RFC-0051 §3) =================================================== */

/**
 * Attach `p` to a `ParticleView` node so the view draws it and advances its time while visible (NULL detaches).
 * When `take` is true, the view owns `p` and destroys it when replaced or when the node is destroyed; on error
 * `p` remains owned by the caller. When `take` is false, `p` must outlive the attachment.
 * @thread ui-thread
 * @ownership Transfers ownership of `p` on LNV_OK when `take` is true; otherwise borrows `p`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD, or LNV_ERR_PRECONDITION.
 * @stability experimental
 */
LNV_API LnvResult lnv_particle_view_set(LnvUi *ui, LnvNode node, LnvParticles *p, bool take);

/**
 * Return the `LnvParticles` pool currently attached to a `ParticleView` node (or NULL if none or invalid).
 * @thread ui-thread
 * @ownership Borrowed from the view (or the caller if attached with `take = false`).
 * @return Attached `LnvParticles *` or NULL.
 * @stability experimental
 */
LNV_API LnvParticles *lnv_particle_view_particles(const LnvUi *ui, LnvNode node);

/**
 * Trigger `lnv_particles_burst` at `at` (view-local DIP) on the attached pool and wake the view to draw it.
 * Under reduced motion (without homes), schedules `onFinish` on the next update without drawing.
 * @thread ui-thread
 * @ownership Borrows `ui`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_particle_view_burst(LnvUi *ui, LnvNode node, LnvVec2 at, uint32_t count);

/* ==== MirrorView (T6-FX-04b, RFC-0053 §4) ===================================================== */

/**
 * What `node`, a `MirrorView`, shows: `source` with everything in it, as it looks at the moment, drawn once more in every frame. Without
 * a size of its own the view gets that of the source. Where the source lies, its `transform`, `opacity` and motion do not count; what is
 * in it is as it is there. Nothing is shown while the source is not visible, is in another window or has never been laid out, and after
 * it has been taken out of the UI or destroyed. A MirrorView in its own source is left out of the picture and needs a size: without
 * one it has none, also if it gets back to itself by way of others. In what a MirrorView shows others are drawn, but none in theirs.
 * @param source {0}: nothing.
 * @thread ui-thread
 * @ownership Borrows `ui`; both nodes stay with the UI.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_mirror_view_set_source(LnvUi *ui, LnvNode node, LnvNode source);

/* ==== GlassView (T6-FX-10, RFC-0054 §3) ========================================================= */

/**
 * How the glass of `node`, a `GlassView`, bends and shines: rim, depth, light, shadow. For a group (`glassGroup`) it counts for all pieces
 * that have not been given numbers of their own. The colour comes from `background`, the blur from `backdropFilter` or the theme, and
 * how far pieces flow together from `glassMerge`: `shapes`, `filters`, `merge` and `tint` are not looked at. Small pieces are made thinner.
 * @param glass Copied; begin with lnv_canvas_glass_default(). NULL: that again.
 * @thread ui-thread
 * @ownership Borrows `ui` and, for the call, `glass`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_glass_view_set_glass(LnvUi *ui, LnvNode node, const LnvCanvasGlass *glass);

/* ==== Safe-Area, System-Gesture & Soft-Keyboard Insets (RFC-0025 §4.3) ======================= */

typedef uint32_t LnvSafeAreaMode;
#define LNV_SAFE_AREA_AUTO   0u /* default: root background edge-to-edge, root children inset to safe area */
#define LNV_SAFE_AREA_MANUAL 1u /* manual: root children fill viewport; app queries insets */

typedef struct LnvUiSafeInsets {
    uint32_t     size;        /* = sizeof(LnvUiSafeInsets) */
    LnvThickness safe;        /* DIP >= 0 */
    LnvThickness ime;         /* DIP >= 0 */
    LnvThickness gesture;     /* left/right/bottom system gesture margins (top = 0), DIP >= 0 */
    bool         ime_visible;
    uint8_t      _pad[3];
} LnvUiSafeInsets;

LNV_INLINE LnvUiSafeInsets lnv_ui_safe_insets_default(void)
{
    LnvUiSafeInsets s;
    s.size = (uint32_t)sizeof(LnvUiSafeInsets);
    s.safe = lnv_thickness(0.0f, 0.0f, 0.0f, 0.0f);
    s.ime = lnv_thickness(0.0f, 0.0f, 0.0f, 0.0f);
    s.gesture = lnv_thickness(0.0f, 0.0f, 0.0f, 0.0f);
    s.ime_visible = false;
    s._pad[0] = 0u;
    s._pad[1] = 0u;
    s._pad[2] = 0u;
    return s;
}

/**
 * Push the latest safe-area, soft-keyboard, and system-gesture insets into `ui` (DIP; RFC-0025 §4.3).
 * Called by `LnvApp` on `LNV_EVENT_INSETS_CHANGED` or by embedded hosts.
 * @thread owner-thread
 * @ownership Borrows `ui` and `insets`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_set_safe_insets(LnvUi *ui, const LnvUiSafeInsets *insets);

/**
 * Query the current insets previously applied via `lnv_ui_set_safe_insets` (RFC-0025 §4.3).
 * A widget may call it in its `measure`, `arrange` and `draw`, in both modes: when the insets change it is measured, arranged and drawn
 * again, in every frame in which a keyboard moves. Anywhere else, `LNV_EVENT_INSETS_CHANGED` tells when to ask again.
 * @thread owner-thread
 * @ownership Borrows `ui`; writes `*out_insets` within `out_insets->size`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_get_safe_insets(const LnvUi *ui, LnvUiSafeInsets *out_insets);

/**
 * Select automatic (default) or manual safe-area layout mode on `ui` (RFC-0025 §4.3).
 * @thread owner-thread
 * @ownership Borrows `ui`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_set_safe_area_mode(LnvUi *ui, LnvSafeAreaMode mode);

/* ==== Selectable Text & RichText Selection API (T5-REF-12, RFC-0045 §5) ====================== */

typedef struct LnvTextRange {
    uint32_t start_byte; /* UTF-8 code-point boundary, start_byte <= end_byte <= total_len */
    uint32_t end_byte;   /* start_byte == end_byte represents a collapsed caret */
} LnvTextRange;

/**
 * What is selected in a selectable Text or RichText, in bytes of its plain text; start_byte == end_byte: nothing.
 * @thread ui-thread
 * @ownership Borrows `ui`; writes `*out_range`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (also for a node of another class), LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_text_get_selection(const LnvUi *ui, LnvNode node, LnvTextRange *out_range);

/**
 * Select text in a Text or RichText, as lnv_text_area_set_selection does in a TextArea: {0, UINT32_MAX} is all of it.
 * @thread ui-thread
 * @ownership Borrows `ui`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (beyond the text, within a character, start after end, another class),
 *         LNV_ERR_PRECONDITION (not `selectable`, or layout/draw), LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY, or
 *         LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_text_set_selection(LnvUi *ui, LnvNode node, LnvTextRange range);

/**
 * Put what is selected on the clipboard, as Ctrl+C does. If that is nothing, the clipboard stays as it is.
 * @thread ui-thread
 * @ownership Borrows `ui`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (another class), LNV_ERR_UNSUPPORTED (the host has no clipboard),
 *         LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_text_copy_selection(LnvUi *ui, LnvNode node);

LNV_EXTERN_C_END

#endif /* LUNIVECT_UI_H */
