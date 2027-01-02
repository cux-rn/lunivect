# Module `ui`

Generated from the headers below; do not edit.

## `lunivect/ui.h`

Lunivect UI - Object model, node tree, typed property system, animation layer, and widget
metadata/class registry (T2-UI-01, RFC-0011).
SPDX-License-Identifier: MIT

Depends on Core, Render2D, Text, and Animation (04-modules); does NOT depend on Platform or App.
@stability stable (except VideoView section below: @stability experimental)

### Limits & Resource Caps (RFC-0011 §14)

```c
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
```

### Objects, Handles & IDs (RFC-0011 §1)

#### `LnvUi`

```c
typedef struct LnvUi LnvUi;           /* system object: one per window or embedded surface */
```

#### `LnvTheme`

```c
typedef struct LnvTheme LnvTheme;     /* immutable; shared between UIs; retain/release */
```

#### `LnvStore`

```c
typedef struct LnvStore LnvStore;     /* standard observable data store */
```

#### `LnvNode`

```c
typedef struct LnvNode { uint64_t id; } LnvNode;                 /* generational handle; {0} = none */
```

#### `LnvCommand`

```c
typedef struct LnvCommand { uint64_t id; } LnvCommand;
```

#### `LnvSubscription`

```c
typedef struct LnvSubscription { uint64_t id; } LnvSubscription;
```

```c
#define LNV_HANDLE_TAG_UI_NODE 0x38u
#define LNV_HANDLE_TAG_UI_COMMAND 0x39u
#define LNV_HANDLE_TAG_UI_SUBSCRIPTION 0x3Au
```

#### `LnvWidgetClassId`

```c
typedef uint32_t LnvWidgetClassId;    /* built-in: LNV_WIDGET_* (generated); custom: >= 0x10000 */
```

#### `LnvPropId`

```c
typedef uint32_t LnvPropId;           /* built-in: LNV_PROP_* (generated); custom: >= 0x10000 */
```

#### `LnvUiEventType`

```c
typedef uint32_t LnvUiEventType;      /* built-in: LNV_UI_EVENT_*; widget events (generated); custom: >= 0x10000 */
```

```c
#define LNV_UI_CUSTOM_ID_FIRST 0x10000u
```

#### `lnv_node_is_null`

```c
LNV_INLINE bool lnv_node_is_null(LnvNode n);
```

#### `lnv_node_eq`

```c
LNV_INLINE bool lnv_node_eq(LnvNode a, LnvNode b);
```

### Built-in Core UI Event Types (RFC-0011 §7; 1..255 reserved, aligned with ui_widgets.h)

```c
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
```

Behind each one: who hears of it, and what LnvUiEvent.args points to, or where else its details are.
  only the node itself   its class and its handlers; nobody around it
  bubbles                the same, and then those of what is around it, up to the root, until one of them has handled it
  preview, bubbles       before that the handlers with LNV_HANDLER_PREVIEW, from the root down to the node
It is the same in ui_widgets.h for the events of the built-in widgets. tools/checks/check_repo.py compares this with what is
registered, and a debug build that with what happens.

```c
#define LNV_UI_EVENT_PINCH 27u             /* preview, bubbles; args: LnvPinchEventArgs */
#define LNV_UI_EVENT_ROTATE 28u            /* preview, bubbles; args: LnvRotateEventArgs */
#define LNV_UI_EVENT_SWIPE 29u             /* preview, bubbles; args: LnvSwipeEventArgs */
```

Gestures of two fingers, and a quick stroke of one (RFC-0025 §8.3); 30 and 31 are not used.

```c
#define LNV_UI_EVENT_DRAG_PREPARE 32u      /* bubbles; args: LnvDragPrepareEventArgs */
#define LNV_UI_EVENT_DRAG_OVER 33u         /* only the node itself; args: LnvDragOverEventArgs */
#define LNV_UI_EVENT_DRAG_LEAVE 34u        /* only the node itself */
#define LNV_UI_EVENT_DROP 35u              /* only the node itself; args: LnvDropEventArgs */
#define LNV_UI_EVENT_DRAG_FINISH 36u       /* only the node itself; args: LnvDragFinishEventArgs */
#define LNV_UI_EVENT_MACHINE_CHANGED 37u   /* only the node itself; args: LnvMachineChangedEventArgs */
```

Drag and drop (RFC-0040 §4.1); the types of `args` are in ui_drag.h.

### Secondary Viewports & Host Services (RFC-0011 §12, RFC-0023 §2.7.1)

#### `LnvViewportId`

```c
typedef uint64_t LnvViewportId;
```

```c
#define LNV_VIEWPORT_MAIN 0ull
#define LNV_UI_MAX_VIEWPORTS 32u
```

#### `LnvUiViewportMetrics`

```c
typedef struct LnvUiViewportMetrics {
    uint32_t size;          /* = sizeof(LnvUiViewportMetrics) */
    float width;            /* viewport width (DIP, >= 0) */
    float height;           /* viewport height (DIP, >= 0) */
    float content_scale;    /* pixels per DIP (> 0, independent per viewport for mixed-DPI monitors) */
} LnvUiViewportMetrics;
```

#### `lnv_ui_viewport_metrics_default`

```c
LNV_INLINE LnvUiViewportMetrics lnv_ui_viewport_metrics_default(void)
;
```

#### `LnvUiHostServices`

```c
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
```

#### `lnv_ui_host_services_default`

```c
LNV_INLINE LnvUiHostServices lnv_ui_host_services_default(void)
;
```

@thread any-thread
@ownership None.
@return A zeroed LnvUiHostServices with `size` set; fill in what the host can do.
@stability experimental

### Value Types & Property Metadata (RFC-0011 §4)

#### `LnvValueType`

```c
typedef uint32_t LnvValueType;
```

```c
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
```

```c
#define LNV_VALUE_COLOR_WIDE 23u
```

A color that sRGB does not have, or that is brighter than white, from lnv_value_color_wide. For properties and theme tokens of the
types COLOR and BRUSH; a BRUSH becomes lnv_paint_wide of it. @stability experimental

#### `LnvLengthUnit`

```c
typedef uint32_t LnvLengthUnit;
```

```c
#define LNV_UNIT_DP 0u              /* DIP (default) */
#define LNV_UNIT_PX 1u              /* physical pixels */
#define LNV_UNIT_PERCENT 2u         /* of the parent's available space on that axis */
#define LNV_UNIT_EM 3u              /* of the node's effective font size */
#define LNV_UNIT_FILL 4u            /* share of the remaining space; value = weight (1 = "fill", 2 = "2*") */
#define LNV_UNIT_AUTO 5u            /* size to content ("wrap" / "auto"); value ignored */
```

#### `LnvLength`

```c
typedef struct LnvLength {
    float value;
    LnvLengthUnit unit;
} LnvLength;
```

#### `LnvThickness`

```c
typedef struct LnvThickness {
    float left, top, right, bottom;   /* DIP */
} LnvThickness;
```

#### `LnvGridTrack`

```c
typedef struct LnvGridTrack {
    LnvLength size;                   /* DP/PX, AUTO, or FILL(weight) */
    float min_size, max_size;         /* DIP; 0 and INFINITY = unconstrained */
    const char *shared_group;         /* tracks with the same group get the same size across grids; NULL = none */
} LnvGridTrack;
```

```c
#define LNV_UI_MAX_SHADOWS 8u
#define LNV_UI_SHADOW_INSET 0x1u    /* inside the border box, over the background and under the border */
```

#### `LnvUiShadow`

```c
typedef struct LnvUiShadow {
    LnvVec2 offset;                 /* DIP */
    float blur;                     /* as in LnvBoxShadow: CSS blur radius in DIP, sigma = blur / 2, >= 0 */
    float spread;                   /* DIP; grows the shape, negative shrinks it; for INSET it narrows the opening */
    LnvColor8 color;
    uint32_t flags;                 /* LNV_UI_SHADOW_INSET */
} LnvUiShadow;
```

One shadow of a control. Array element, so without a `size`. @stability experimental

#### `LnvValue`

```c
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
```

#### `lnv_length`

```c
LNV_INLINE LnvLength lnv_length(float value, LnvLengthUnit unit)
;
```

#### `lnv_length_dp`

```c
LNV_INLINE LnvLength lnv_length_dp(float dp);
```

#### `lnv_length_auto`

```c
LNV_INLINE LnvLength lnv_length_auto(void);
```

#### `lnv_length_fill`

```c
LNV_INLINE LnvLength lnv_length_fill(float weight);
```

#### `lnv_thickness`

```c
LNV_INLINE LnvThickness lnv_thickness(float left, float top, float right, float bottom)
;
```

#### `lnv_thickness_all`

```c
LNV_INLINE LnvThickness lnv_thickness_all(float v);
```

#### `lnv_value_bool`

```c
LNV_INLINE LnvValue lnv_value_bool(bool v)
;
```

#### `lnv_value_int`

```c
LNV_INLINE LnvValue lnv_value_int(int32_t v)
;
```

#### `lnv_value_float`

```c
LNV_INLINE LnvValue lnv_value_float(float v)
;
```

#### `lnv_value_length`

```c
LNV_INLINE LnvValue lnv_value_length(LnvLength v)
;
```

#### `lnv_value_color`

```c
LNV_INLINE LnvValue lnv_value_color(LnvColor8 v)
;
```

#### `lnv_value_string`

```c
LNV_INLINE LnvValue lnv_value_string(const char *ptr, size_t len)
;
```

#### `lnv_value_enum`

```c
LNV_INLINE LnvValue lnv_value_enum(uint32_t v)
;
```

#### `lnv_value_flags`

```c
LNV_INLINE LnvValue lnv_value_flags(uint32_t v)
;
```

#### `lnv_value_thickness`

```c
LNV_INLINE LnvValue lnv_value_thickness(LnvThickness v)
;
```

#### `lnv_value_command`

```c
LNV_INLINE LnvValue lnv_value_command(LnvCommand cmd)
;
```

#### `lnv_value_brush`

```c
LNV_INLINE LnvValue lnv_value_brush(LnvPaint brush)
;
```

#### `lnv_value_image`

```c
LNV_INLINE LnvValue lnv_value_image(LnvRender2DImage image)
;
```

A picture, for LNV_PROP_SOURCE of an Image.
@thread any-thread
@ownership Borrows the image: it must live until the property has another value. `{0}`: none.
@return The value.
@stability stable

#### `lnv_value_color_wide`

```c
LNV_INLINE LnvValue lnv_value_color_wide(LnvColor color)
;
```

A color of any gamut and brightness, for a property or a theme token of the type COLOR or BRUSH, for example
lnv_value_color_wide(lnv_color_p3(1.0f, 0.3f, 0.1f, 1.0f)). What a node itself draws - its `background` and border, the text of a
Text - has this color in a window with LnvWindowDesc::color on a display that can show it. Everywhere else, and in what the
built-in controls draw inside of them, it is `nearest`.
@param color Linear, straight alpha; the components must be finite and alpha within 0 to 1.
@thread any-thread
@ownership Value argument.
@return The value. lnv_node_set refuses it with LNV_ERR_INVALID_ARGUMENT if `color` is not as above.
@stability experimental

#### `lnv_value_shadows`

```c
LNV_INLINE LnvValue lnv_value_shadows(const LnvUiShadow *items, uint32_t count)
;
```

Shadows of a control, copied by lnv_node_set; count 0 = none. @stability experimental

#### `lnv_value_filters`

```c
LNV_INLINE LnvValue lnv_value_filters(const LnvFilterOp *items, uint32_t count)
;
```

Filters of a node or of what is behind it, copied by lnv_node_set; count 0 = none. The texture of a
LNV_FILTER_COLOR_LUT is borrowed: keep it until the value has changed or the node is gone. @stability experimental

#### `LnvPropFlags`

```c
typedef uint32_t LnvPropFlags;
```

```c
#define LNV_PROP_AFFECTS_MEASURE 0x01u
#define LNV_PROP_AFFECTS_ARRANGE 0x02u
#define LNV_PROP_AFFECTS_RENDER 0x04u
#define LNV_PROP_AFFECTS_SEMANTICS 0x08u
#define LNV_PROP_INHERITS 0x10u       /* font, foreground, direction, lang */
#define LNV_PROP_BINDABLE 0x20u
#define LNV_PROP_ANIMATABLE 0x40u
#define LNV_PROP_ATTACHED 0x80u       /* defined by a container, set on its children ("Grid.row") */
```

#### `LnvPropertyInfo`

```c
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
```

#### `LnvValueSource`

```c
typedef uint32_t LnvValueSource;
```

```c
#define LNV_SOURCE_DEFAULT 0u
#define LNV_SOURCE_INHERITED 1u
#define LNV_SOURCE_STYLE_TYPE 2u
#define LNV_SOURCE_STYLE_CLASS 3u
#define LNV_SOURCE_STYLE_STATE 4u
#define LNV_SOURCE_LOCAL 5u
#define LNV_SOURCE_BINDING 6u
#define LNV_SOURCE_ANIMATION 7u
#define LNV_SOURCE_MACHINE 8u         /* a state machine (ui_machine.h): above LNV_SOURCE_BINDING, below LNV_SOURCE_ANIMATION */
```

### Layout, Semantics, Events, States & Theme Shared Types (RFC-0011 §5–§11)

#### `LnvConstraints`

```c
typedef struct LnvConstraints {
    float min_width, max_width, min_height, max_height;   /* DIP */
} LnvConstraints;
```

#### `LnvMeasureResult`

```c
typedef struct LnvMeasureResult {
    LnvVec2 size;
    float baseline;                   /* NaN = none */
} LnvMeasureResult;
```

```c
#define LNV_ROUTING_DIRECT 0u
#define LNV_ROUTING_BUBBLE 1u
#define LNV_ROUTING_TUNNEL_BUBBLE 2u
```

```c
#define LNV_PHASE_TUNNEL 0u
#define LNV_PHASE_TARGET 1u
#define LNV_PHASE_BUBBLE 2u
```

#### `LnvUiEvent`

```c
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
```

#### `LnvUiHandlerFn`

```c
typedef void (*LnvUiHandlerFn)(LnvUi *ui, LnvUiEvent *event, void *user);
```

```c
#define LNV_HANDLER_PREVIEW 0x1u      /* run in the tunnel phase */
#define LNV_HANDLER_HANDLED_TOO 0x2u  /* run even if an earlier handler set handled */
```

#### `LnvFocusReason`

```c
typedef uint32_t LnvFocusReason;
```

```c
#define LNV_FOCUS_PROGRAM 0u
#define LNV_FOCUS_POINTER 1u
#define LNV_FOCUS_TAB 2u
#define LNV_FOCUS_ARROW 3u
```

#### `LnvFocusMove`

```c
typedef uint32_t LnvFocusMove;
```

```c
#define LNV_FOCUS_NEXT 0u
#define LNV_FOCUS_PREV 1u
#define LNV_FOCUS_LEFT 2u
#define LNV_FOCUS_RIGHT 3u
#define LNV_FOCUS_UP 4u
#define LNV_FOCUS_DOWN 5u
```

#### `LnvFocusEventArgs`

```c
typedef struct LnvFocusEventArgs {
    LnvFocusReason reason;
} LnvFocusEventArgs;
```

#### `LnvClickEventArgs`

```c
typedef struct LnvClickEventArgs {
    LnvPointerButton button;
    uint32_t clicks;
    LnvKeyMods mods;
} LnvClickEventArgs;
```

#### `LnvDragEventArgs`

```c
typedef struct LnvDragEventArgs {
    LnvVec2 start;                    /* viewport DIP */
    LnvVec2 current;                  /* viewport DIP */
    LnvVec2 delta;                    /* cumulative displacement from start, DIP */
    LnvPointerType pointer_type;
    uint64_t pointer_id;
} LnvDragEventArgs;
```

#### `LnvPinchEventArgs`

```c
typedef struct LnvPinchEventArgs {
    LnvGesturePhase phase;            /* one BEGIN, any number of UPDATE, one END or CANCEL */
    uint32_t finger_count;
    LnvVec2 center;                   /* between the fingers, DIP in the node whose handler runs; it can move without `scale` */
    float scale;                      /* since the last event; 1 in all but UPDATE */
    float total_scale;                /* since BEGIN */
} LnvPinchEventArgs;
```

LNV_UI_EVENT_PINCH: two fingers move apart or together, on a touch screen or a touchpad (RFC-0025 §8.3).
A handler for it, or for ROTATE, on a node takes the fingers away from what they were scrolling around or inside that node.
@stability experimental

#### `LnvRotateEventArgs`

```c
typedef struct LnvRotateEventArgs {
    LnvGesturePhase phase;
    uint32_t finger_count;
    LnvVec2 center;                   /* as in LnvPinchEventArgs */
    float rotation_rad;               /* since the last event; positive = counter-clockwise */
    float total_rad;                  /* since BEGIN; goes on beyond a full turn */
} LnvRotateEventArgs;
```

LNV_UI_EVENT_ROTATE: two fingers turn, also while they pinch (RFC-0025 §8.3). @stability experimental

#### `LnvSwipeEventArgs`

```c
typedef struct LnvSwipeEventArgs {
    LnvSwipeDirection direction;      /* on the screen */
    uint32_t finger_count;
    LnvVec2 center;                   /* where the finger was lifted, DIP in the node whose handler runs */
    LnvVec2 velocity;                 /* DIP per second */
} LnvSwipeEventArgs;
```

LNV_UI_EVENT_SWIPE: a quick stroke of one finger that nothing has scrolled or dragged with, sent once when the finger is
lifted (RFC-0025 §8.3).
@stability experimental

#### `LnvScrollEventArgs`

```c
typedef struct LnvScrollEventArgs {
    LnvVec2 offset;                   /* new scroll offset, DIP */
    LnvVec2 delta;                    /* change from previous offset, DIP */
} LnvScrollEventArgs;
```

#### `LnvValueChangedEventArgs`

```c
typedef struct LnvValueChangedEventArgs {
    LnvPropId property;
    /* May be LNV_VALUE_NONE for large-document widgets (e.g. TextArea LNV_PROP_TEXT) to avoid
     * copying whole documents per keystroke; read current content via lnv_node_get (RFC-0023 §11). */
    LnvValue old_value;
    LnvValue new_value;
} LnvValueChangedEventArgs;
```

```c
#define LNV_MOD_PRIMARY 0x100u        /* Ctrl on Windows and Linux, Command (SUPER) on macOS */
```

#### `LnvShortcut`

```c
typedef struct LnvShortcut {
    LnvKey key;
    LnvKeyMods mods;
} LnvShortcut;
```

#### `LnvCommandFn`

```c
typedef void (*LnvCommandFn)(LnvUi *ui, LnvCommand command, void *user);
```

```c
#define LNV_UI_MAX_COMMANDS          4096u
#define LNV_UI_MAX_COMMAND_LISTENERS 64u
#define LNV_UI_MAX_COMMAND_STR_BYTES 256u
```

#### `LnvCommandDesc`

```c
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
```

#### `lnv_command_desc_default`

```c
LNV_INLINE LnvCommandDesc lnv_command_desc_default(void)
;
```

#### `LnvStates`

```c
typedef uint32_t LnvStates;
```

```c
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
```

#### `LnvSemanticRole`

```c
typedef uint32_t LnvSemanticRole;
```

```c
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
```

```c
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
```

```c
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
```

#### `LnvSemantics`

```c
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
```

### Extended Semantics, Virtual Children & Delta Events (RFC-0017 §2-§3)

#### `LnvSemanticId`

```c
typedef struct LnvSemanticId {
    LnvNode node;
    uint32_t sub_id;
    uint32_t reserved; /* must be 0 */
} LnvSemanticId;
```

Identifies a semantic tree node (RFC-0017 §2.1):
- `sub_id == 0`: primary semantic node corresponding directly to UI node `node`.
- `sub_id != 0`: widget-owned virtual child under `node` (e.g. SplitView splitter 1..N,
  TabView tab header 1..N). Virtual `sub_id`s must be non-zero, and that of the same logical sub-item
  must stay the same while it is in view (ui_custom.h: rows without end).
Zero-initialized `{ {0}, 0, 0 }` is always invalid.

#### `lnv_semantic_id_node`

```c
LNV_INLINE LnvSemanticId lnv_semantic_id_node(LnvNode node)
;
```

#### `lnv_semantic_id_virtual`

```c
LNV_INLINE LnvSemanticId lnv_semantic_id_virtual(LnvNode owner, uint32_t sub_id)
;
```

#### `lnv_semantic_id_is_null`

```c
LNV_INLINE bool lnv_semantic_id_is_null(LnvSemanticId id);
```

#### `lnv_semantic_id_equal`

```c
LNV_INLINE bool lnv_semantic_id_equal(LnvSemanticId a, LnvSemanticId b)
;
```

#### `LnvLiveRegion`

```c
typedef uint32_t LnvLiveRegion;
```

```c
#define LNV_LIVE_OFF 0u       /* default: not a live region */
#define LNV_LIVE_POLITE 1u    /* announce when idle (UIA LiveSetting::Polite) */
#define LNV_LIVE_ASSERTIVE 2u /* interrupt current speech (UIA LiveSetting::Assertive) */
```

#### `LnvSemanticFlags`

```c
typedef uint32_t LnvSemanticFlags;
```

```c
#define LNV_SEM_FLAG_IS_MODAL 0x01u    /* Modal dialog (UIA WindowPattern::IsModal) */
#define LNV_SEM_FLAG_IS_PASSWORD 0x02u /* Masked password input (UIA IsPasswordPropertyId) */
#define LNV_SEM_FLAG_MULTISELECT 0x04u /* Container allows multiple selected items */
#define LNV_SEM_FLAG_HORIZONTAL 0x08u  /* Horizontal orientation (Slider / SplitView / ScrollView / TabList) */
#define LNV_SEM_FLAG_VERTICAL 0x10u    /* Vertical orientation */
#define LNV_SEM_FLAG_CHECKABLE 0x20u   /* Button or menu item that can be checked, whether currently checked or not; roles like CheckBox and Switch need not set it */
```

#### `LnvSemanticInfo`

```c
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
```

#### `lnv_semantic_info_init`

```c
LNV_INLINE LnvSemanticInfo lnv_semantic_info_init(void)
;
```

#### `LnvSemanticEventKind`

```c
typedef uint32_t LnvSemanticEventKind;
```

```c
#define LNV_SEM_EVENT_FOCUS_CHANGED 1u     /* Keyboard/semantic focus moved to `id` (`{0}` = blur) */
#define LNV_SEM_EVENT_VALUE_CHANGED 2u     /* Numeric value / value_text changed on `id` */
#define LNV_SEM_EVENT_STATE_CHANGED 3u     /* Checked / expanded / selected / disabled / invalid / hidden changed */
#define LNV_SEM_EVENT_NAME_CHANGED 4u      /* Accessible name or description changed */
#define LNV_SEM_EVENT_STRUCTURE_CHANGED 5u /* Semantic children added/removed/reordered under `id` */
#define LNV_SEM_EVENT_TEXT_SEL_CHANGED 6u  /* TextField caret or selection range changed */
#define LNV_SEM_EVENT_LIVE_REGION 7u       /* Live region content changed or explicit announcement */
#define LNV_SEM_EVENT_NODE_DESTROYED 8u    /* Semantic node destroyed/detached (bridge must disconnect provider) */
```

```c
#define LNV_UI_MAX_SEMANTIC_EVENTS 4096u
#define LNV_UI_MAX_ANNOUNCE_BYTES 1024u
```

#### `LnvSemanticEvent`

```c
typedef struct LnvSemanticEvent {
    LnvSemanticEventKind kind;
    LnvSemanticId id;           /* affected semantic node */
    LnvSemanticId parent_id;    /* parent for STRUCTURE_CHANGED / NODE_DESTROYED ({0} if unknown) */
    uint32_t old_states;        /* valid for STATE_CHANGED */
    uint32_t new_states;        /* valid for STATE_CHANGED */
    LnvLiveRegion live_region;  /* valid for LIVE_REGION */
    const char *announcement;   /* valid for LIVE_REGION; borrowed for the duration of callback */
} LnvSemanticEvent;
```

#### `LnvSemanticObserverFn`

```c
typedef void (*LnvSemanticObserverFn)(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user);
```

#### `LnvSemanticEventV2`

```c
typedef struct LnvSemanticEventV2 {
    uint32_t size;             /* = sizeof(LnvSemanticEventV2) */
    LnvViewportId viewport;    /* owning viewport ID (including pre-destroy viewport for NODE_DESTROYED) */
    LnvSemanticEvent base;     /* existing RFC-0017 event payload */
} LnvSemanticEventV2;
```

#### `LnvSemanticObserverV2Fn`

```c
typedef void (*LnvSemanticObserverV2Fn)(LnvUi *ui, const LnvSemanticEventV2 *events,
                                        uint32_t count, void *user);
```

### Data Binding & Store Types (RFC-0011 §9)

#### `LnvModel`

```c
typedef struct LnvModel LnvModel;
```

#### `LnvModelChangedFn`

```c
typedef void (*LnvModelChangedFn)(void *user, const char *path);
```

#### `LnvModelVtbl`

```c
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
```

#### `lnv_model_vtbl_default`

```c
LNV_INLINE LnvModelVtbl lnv_model_vtbl_default(void)
;
```

@thread any-thread @ownership None. @return A zeroed LnvModelVtbl with `size` set. @stability experimental

#### `LnvModel`

```c
struct LnvModel {
    const LnvModelVtbl *vtbl;         /* embed as the first member of your model */
};
```

#### `LnvStoreDesc`

```c
typedef struct LnvStoreDesc {
    uint32_t size;
    uint32_t initial_capacity;
} LnvStoreDesc;
```

#### `lnv_store_desc_default`

```c
LNV_INLINE LnvStoreDesc lnv_store_desc_default(void)
;
```

#### `LnvBindingMode`

```c
typedef uint32_t LnvBindingMode;
```

```c
#define LNV_BINDING_ONE_WAY 0u        /* model -> property (default) */
#define LNV_BINDING_TWO_WAY 1u        /* and property -> model when the widget changes it */
#define LNV_BINDING_ONE_TIME 2u
```

#### `LnvBindingConvertFn`

```c
typedef LnvResult (*LnvBindingConvertFn)(void *user, const LnvValue *in, LnvValue *out, bool to_model);
```

#### `LnvBindingDesc`

```c
typedef struct LnvBindingDesc {
    uint32_t size;
    LnvModel *model;                  /* borrowed; must outlive the binding */
    const char *path;
    LnvBindingMode mode;
    LnvBindingConvertFn convert;      /* NULL = values must already have the property's type */
    void *user;
} LnvBindingDesc;
```

#### `lnv_binding_desc_default`

```c
LNV_INLINE LnvBindingDesc lnv_binding_desc_default(void)
;
```

### Popup / Overlay Types (RFC-0011 §10)

#### `LnvPopupPlacement`

```c
typedef uint32_t LnvPopupPlacement;
```

```c
#define LNV_POPUP_BELOW 0u            /* below anchor, aligned to its leading edge (left in LTR, right in RTL) */
#define LNV_POPUP_ABOVE 1u            /* above anchor, aligned to its leading edge (left in LTR, right in RTL) */
#define LNV_POPUP_START 2u            /* left in LTR */
#define LNV_POPUP_END 3u
#define LNV_POPUP_CENTER 4u           /* centered in the viewport (dialogs) */
#define LNV_POPUP_POINTER 5u          /* at the last pointer position (context menus, tooltips) */
```

```c
#define LNV_POPUP_MODAL 0x1u          /* block input to everything below; focus scope */
#define LNV_POPUP_LIGHT_DISMISS 0x2u  /* close on outside pointer down or Escape */
#define LNV_POPUP_NO_FOCUS 0x4u       /* do not take focus (tooltips) */
#define LNV_POPUP_SCRIM 0x8u          /* draw viewport backdrop scrim using effective theme color.scrim (RFC-0014) */
```

#### `LnvPopupCloseReason`

```c
typedef uint32_t LnvPopupCloseReason;
```

```c
#define LNV_POPUP_CLOSE_PROGRAM 0u
#define LNV_POPUP_CLOSE_OUTSIDE 1u
#define LNV_POPUP_CLOSE_ESCAPE 2u
```

#### `LnvPopupClosedEventArgs`

```c
typedef struct LnvPopupClosedEventArgs {
    LnvPopupCloseReason reason;
} LnvPopupClosedEventArgs;
```

#### `LnvPopupDesc`

```c
typedef struct LnvPopupDesc {
    uint32_t size;
    LnvNode content;                  /* a detached node; attached to the overlay layer while open */
    LnvNode anchor;                   /* {0} = viewport */
    LnvPopupPlacement placement;
    LnvVec2 offset;                   /* DIP; from right to left, x counts to the left (not for CENTER and POINTER) */
    uint32_t flags;
} LnvPopupDesc;
```

#### `lnv_popup_desc_default`

```c
LNV_INLINE LnvPopupDesc lnv_popup_desc_default(void)
;
```

#### `LnvThemeToken`

```c
typedef struct LnvThemeToken {
    const char *name;                 /* "color.accent" */
    LnvValue value;
} LnvThemeToken;
```

#### `LnvStyleSetter`

```c
typedef struct LnvStyleSetter {
    const char *property;             /* property name */
    LnvValue value;                   /* used when token is NULL; in LnvWidgetClassDesc.default_rules also when the theme does not have
                                       * the token, or has something else by that name */
    const char *token;                /* take the value from this token */
    int64_t transition_ns;            /* > 0: animate changes caused by this rule */
    LnvEasing transition_easing;
} LnvStyleSetter;
```

#### `LnvStyleRule`

```c
typedef struct LnvStyleRule {
    const char *widget;               /* class name; NULL = any */
    const char *style_class;          /* NULL = none */
    LnvStates states;                 /* all of them must be set; 0 = none */
    const LnvStyleSetter *setters;
    uint32_t setter_count;
} LnvStyleRule;
```

#### `LnvDensity`

```c
typedef uint32_t LnvDensity;
```

```c
#define LNV_DENSITY_REGULAR 0u
#define LNV_DENSITY_COMPACT 1u
#define LNV_DENSITY_COMFORTABLE 2u
```

#### `LnvBuiltinTheme`

```c
typedef uint32_t LnvBuiltinTheme;
```

```c
#define LNV_BUILTIN_THEME_LIGHT 0u
#define LNV_BUILTIN_THEME_DARK 1u
#define LNV_BUILTIN_THEME_HIGH_CONTRAST 2u
```

#### `LnvThemeDesc`

```c
typedef struct LnvThemeDesc {
    uint32_t size;
    LnvTheme *base;                   /* retained; tokens and rules are layered on top of it; NULL = none */
    const LnvThemeToken *tokens;
    uint32_t token_count;
    const LnvStyleRule *rules;
    uint32_t rule_count;
} LnvThemeDesc;
```

#### `LnvBuiltinThemeOptions`

```c
typedef struct LnvBuiltinThemeOptions {
    uint32_t size;
    LnvColor8 accent;                 /* alpha 0 = the default (not a brand color, BRAND §4.4) */
    LnvDensity density;
} LnvBuiltinThemeOptions;
```

### Widget Class Descriptor & Callbacks (RFC-0011 §6)

#### `LnvWidgetSelf`

```c
typedef struct LnvWidgetSelf {
    LnvUi *ui;
    LnvNode node;
    void *state;                      /* instance state: state_size bytes, zeroed at creation */
} LnvWidgetSelf;
```

#### `LnvDragItems`

```c
typedef struct LnvDragItems LnvDragItems; /* ui_drag.h */
```

#### `LnvDropPlace`

```c
typedef struct LnvDropPlace LnvDropPlace; /* ui_drag.h */
```

#### `LnvWidgetPrepare`

```c
typedef struct LnvWidgetPrepare {
    uint32_t size;
    bool in_view;
    LnvGpuDevice *device;             /* that the UI is drawn with */
    LnvRect bounds;                   /* as `draw` gets it: node-local DIP */
    float content_scale;              /* pixels per DIP; a texture of bounds.w * content_scale pixels is as sharp as the window */
} LnvWidgetPrepare;
```

What `prepare` of LnvWidgetCallbacks gets.

lnv_ui_draw and lnv_ui_draw_viewport call `prepare` before they draw anything: once for each node that can be seen, that is one with
a place, not hidden, not cut off by what it is in, and inside of the window. A GPU frame is open. The widget takes a command buffer
of its own and submits it (lnv_gpu_acquire_command_buffer, lnv_gpu_submit): that comes before the picture of the window, whoever
draws it. As in `draw` nothing in the UI may be changed; for another frame call lnv_node_invalidate_render.

When the node has not been in view for two seconds, or at once when the window of an LnvApp is minimized, there is one call with
`in_view` false. Destroy then what takes much memory and can be made again. There may be no open frame, so nothing can be drawn.
Before that, while it is only out of view for a moment, there is no call. A MirrorView that shows the node does not count: while the
node itself is out of view, what the mirror shows is what `draw` still has, the last picture or none.

After a lost device the contents of textures are gone: compare lnv_gpu_device_generation with what it was when they were drawn.

#### `LnvWidgetCallbacks`

```c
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
```

Widget class callback table registered via LnvWidgetClassDesc::callbacks.
Always initialize with `lnv_widget_callbacks_init()` (portable across C17 and C++17, including
MSVC `/std:c++17`) or C99 designated initializers in C:
  C:   static const LnvWidgetCallbacks cb = { .size = sizeof(LnvWidgetCallbacks), .draw = my_draw };
  C++: LnvWidgetCallbacks cb = lnv_widget_callbacks_init(); cb.draw = my_draw;
Avoid positional initializer lists so optional trailing callbacks stay NULL across ABI extensions.

`measure`, `arrange` and `draw` cannot change the UI: whatever creates, changes or removes nodes, values, models,
commands or popups returns LNV_ERR_PRECONDITION in there (where a comment says "layout/draw"), and does nothing. The same
goes for functions that only format or count something, such as `format_item` of a ComboBox. The functions of a list, tree
or table that create and bind its rows may change them, although they run during layout.

`measure` and `arrange` are about the content box: padding and border of the node are outside of it, and the UI adds them to what
`measure` returns. `draw` gets the border box in `bounds`, always at 0, 0; background, border and shadow are drawn already, the
children come after it. Everything local to a node counts from the corner of its border box: `content_rect`, `bounds`,
LnvUiEvent.position.

`event` is asked in the target and in the bubble phase, before the handlers of the application on the same node, and not in the
tunnel phase. After `true` no further node and no handler gets the event, except for those with LNV_HANDLER_HANDLED_TOO.

The callbacks whose names begin with `semantic` answer a screen reader. The UI asks between frames, at any time, and at the end of
lnv_ui_update for what has been reported as changed. All but `semantic_action` only read. First
comes `semantics`, with everything filled in that the UI knows by itself, then `semantic_info` with sub_id 0, which begins with that
result. The strings that they return belong to the widget: keep them until the same callback is called again or the UI changes; one
buffer is enough. For a sub_id other than 0 nothing is filled in, so `bounds_dip` is needed as well: in window coordinates, that is
from the corner of lnv_node_window_bounds. All virtual children are children of the node itself, also the cells of a table: they are
not inside of their rows, but say `row_index` and `col_index`. `semantic_action` gets one of the actions that the info has, never for
something disabled; for sub_id 0 it can leave an action to the UI with LNV_ERR_UNSUPPORTED. `semantic_focused_sub_id` is the part
with the caret, and 0 for the widget itself: also when the caret is out of view, as it is not one of the virtual children then.

What the class does not fill in is that of its base class. With LNV_WIDGET_CLASS_EXTENDS_BASE both have their say: `init` and
`property_changed` of the base run before those of the class, `fini` after it, and `event` of the base gets what that of the
class has not handled.

```c
#define LNV_TOUCH_DRAG_X 0x1u
#define LNV_TOUCH_DRAG_Y 0x2u
```

What `touch_drag` returns. @stability experimental

#### `lnv_widget_callbacks_init`

```c
LNV_INLINE LnvWidgetCallbacks lnv_widget_callbacks_init(void)
;
```

Return a zero-initialized LnvWidgetCallbacks with `size = sizeof(LnvWidgetCallbacks)` (C17/C++17).

#### `LnvWidgetContent`

```c
typedef uint32_t LnvWidgetContent;
```

```c
#define LNV_CONTENT_NONE 0u
#define LNV_CONTENT_SINGLE 1u
#define LNV_CONTENT_MULTIPLE 2u
```

#### `LnvPropertyDesc`

```c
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
```

What is left at 0 is a sensible default, except for `name` and `type`.

#### `LnvEventDesc`

```c
typedef struct LnvEventDesc {
    const char *name;                 /* "onValueCommitted" */
    uint32_t routing;                 /* LNV_ROUTING_DIRECT / _BUBBLE / _TUNNEL_BUBBLE */
} LnvEventDesc;
```

```c
#define LNV_WIDGET_CLASS_EXTENDS_BASE 0x1u
```

The class goes on where its base class ends: both have their own state, each callback gets the state of the class that it was
written for, and the two take turns (LnvWidgetCallbacks). Without it a callback of the class takes the place of that of the base,
and a class whose base has a state must fill in every callback that the base has. Works for classes of the application, for
built-in ones without a state, and for AnimatedImage, Button, EffectText, GlassView, ListView, MirrorView, ParticleView,
ScrollArea, ScrollView, Slider, TabView, TableView, Text, TiltView, TreeView and Viewport3D.
Not needed if the base is ScrollArea, or for a class without callbacks and state, which only adds properties or other defaults to
one of these bases: these always go on where the base ends. The other built-in classes have a state and cannot be extended, not
even that way: put one inside of the widget.

#### `LnvWidgetClassDesc`

```c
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
```

#### `lnv_widget_class_desc_default`

```c
LNV_INLINE LnvWidgetClassDesc lnv_widget_class_desc_default(void)
;
```

@return `size` set, the rest 0, which is a class without properties, children and state. @ownership Value return.
@thread any-thread @stability experimental

### UI Creation & Frame Protocol (RFC-0011 §2)

#### `LnvUiDesc`

```c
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
```

#### `lnv_ui_desc_default`

```c
LNV_INLINE LnvUiDesc lnv_ui_desc_default(void)
;
```

#### `LnvUiFrameInfo`

```c
typedef struct LnvUiFrameInfo {
    uint32_t size;
    int64_t time_ns;                  /* predicted present time t_present (H clock); non-decreasing */
    uint32_t clock_generation;        /* LNV_ANIM_CLOCK_UI generation */
    float width, height;              /* viewport, DIP */
    float content_scale;              /* pixels per DIP, > 0 */
} LnvUiFrameInfo;
```

#### `lnv_ui_frame_info_default`

```c
LNV_INLINE LnvUiFrameInfo lnv_ui_frame_info_default(void)
;
```

#### `LnvUiTaskFn`

```c
typedef void (*LnvUiTaskFn)(LnvUi *ui, void *user);
```

#### `lnv_ui_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_ui_create(LnvContext *ctx, const LnvUiDesc *desc, LnvUi **out_ui);
```

Create a UI instance with built-in Node, Control, and Root classes and a Root node (RFC-0011 §2).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
@ownership Caller owns `*out_ui`; destroy with lnv_ui_destroy on the owner thread.
@thread owner-thread
@stability stable

#### `lnv_ui_destroy`

```c
LNV_API void lnv_ui_destroy(LnvUi *ui);
```

Destroy a UI instance, all live nodes, and its internal animation driver (accepts NULL).
Must not be called re-entrantly from inside a widget or task callback. Open popups go with it: they send no
LNV_UI_EVENT_POPUP_CLOSED, and the focus does not go back to where it was.
@return none.
@ownership Releases `ui`.
@thread owner-thread
@stability stable

#### `lnv_ui_set_fonts`

```c
LNV_API LnvResult lnv_ui_set_fonts(LnvUi *ui, LnvFontCollection *fonts);
```

Replace the default font collection used by text-rendering widgets on `ui` (RFC-0011 §2).
Passing NULL reverts to the text engine's system font collection. All text nodes re-measure.
@thread ui-thread
@ownership Retains `fonts` if non-NULL and releases any previously retained collection.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, or LNV_ERR_WRONG_THREAD.
@stability stable

#### `lnv_ui_begin_frame`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_ui_begin_frame(LnvUi *ui, const LnvUiFrameInfo *info);
```

Begin a UI frame with viewport metrics and predicted present timestamp (RFC-0011 §2).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_PRECONDITION.
@ownership Borrows `ui` and `info`.
@thread owner-thread
@stability stable

#### `lnv_ui_update`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_ui_update(LnvUi *ui);
```

Run posted tasks, advance the UI animation clock, and reconcile dirty inherited/effective properties (RFC-0011 §2).
Must not be called re-entrantly from inside a widget or task callback.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_PRECONDITION, LNV_ERR_OUT_OF_MEMORY (also if there
        was no memory for an LNV_UI_EVENT_PROPERTY_CHANGED since the last update; that event is lost then).
@ownership Borrows `ui`.
@thread owner-thread
@stability stable

#### `lnv_ui_needs_frame`

```c
LNV_API bool lnv_ui_needs_frame(const LnvUi *ui, int64_t *out_deadline_ns);
```

Return whether the UI needs another frame now; if false, writes the earliest future wake deadline (or INT64_MAX).
@return true if a frame is needed immediately, false when idle.
@ownership Borrows `ui` and `out_deadline_ns`.
@thread owner-thread
@stability stable

#### `lnv_ui_invalidate`

```c
LNV_API void lnv_ui_invalidate(LnvUi *ui);
```

Mark the entire UI tree as needing restyle, relayout, and redraw (RFC-0011 §2).
@return none.
@ownership Borrows `ui`.
@thread owner-thread
@stability stable

#### `lnv_node_invalidate_render`

```c
LNV_API void lnv_node_invalidate_render(LnvUi *ui, LnvNode node);
```

Mark `node` as needing redraw without restyling or relayout (RFC-0011 §2, 2026-12-09 revision).
Intended for Canvas widgets and custom widgets drawing external application data. Ignores stale handles.
@thread ui-thread
@ownership Borrows `ui`.
@return void.
@stability stable

#### `lnv_ui_post`

```c
LNV_API LnvResult lnv_ui_post(LnvUi *ui, LnvUiTaskFn fn, void *user);
```

Post a task to execute on the owner thread during the next lnv_ui_update and wake the host (RFC-0011 §2).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY.
@ownership Borrows `ui` and `user` until `fn` executes or `ui` is destroyed.
@thread any-thread
@stability stable

#### `lnv_ui_anim_driver`

```c
LNV_API LnvAnimDriver *lnv_ui_anim_driver(LnvUi *ui);
```

Borrow the UI's owned LnvAnimDriver (RFC-0011 §2, RFC-0010 §7).
@return Borrowed driver pointer, or NULL if `ui` is NULL.
@ownership Owned by `ui`; valid until lnv_ui_destroy.
@thread owner-thread
@stability stable

#### `lnv_ui_context`

```c
LNV_API LnvContext *lnv_ui_context(const LnvUi *ui);
```

Borrow the LnvContext associated with `ui`.
@return Borrowed context pointer, or NULL if `ui` is NULL.
@ownership Owned by caller.
@thread any-thread
@stability stable

### Node Tree (RFC-0011 §3)

#### `lnv_node_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_node_create(LnvUi *ui, LnvWidgetClassId widget, LnvNode *out_node);
```

Create a detached node of registered class `widget` (RFC-0011 §3).
If the widget's `init` callback destroys the node itself, returns LNV_ERR_STALE_HANDLE with `*out_node = {0}`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_STALE_HANDLE, or widget init error.
@ownership Owned by `ui`; destroy with lnv_node_destroy or wait for lnv_ui_destroy.
@thread owner-thread
@stability stable

#### `lnv_node_create_by_name`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_node_create_by_name(LnvUi *ui, const char *widget_name, LnvNode *out_node);
```

Create a detached node by registered class name (RFC-0011 §3).
If the widget's `init` callback destroys the node itself, returns LNV_ERR_STALE_HANDLE with `*out_node = {0}`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_STALE_HANDLE, or widget init error.
@ownership Owned by `ui`.
@thread owner-thread
@stability stable

#### `lnv_node_destroy`

```c
LNV_API void lnv_node_destroy(LnvUi *ui, LnvNode node);
```

Destroy `node` and its entire subtree, cancelling its animations (RFC-0011 §3).
Root cannot be destroyed. If called inside a callback, physical reclamation is deferred while the handle invalidates immediately.
@return none.
@ownership Releases `node` and its descendants.
@thread owner-thread
@stability stable

#### `lnv_ui_root`

```c
LNV_API LnvNode lnv_ui_root(const LnvUi *ui);
```

Return the UI's immutable Root node.
@return Root node handle, or {0} if `ui` is NULL.
@ownership Owned by `ui`.
@thread owner-thread
@stability stable

#### `lnv_node_append`

```c
LNV_API LnvResult lnv_node_append(LnvUi *ui, LnvNode parent, LnvNode child);
```

Append `child` as the last child of `parent` (detaching it from any prior parent; RFC-0011 §3).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE (also: `child` is being destroyed), LNV_ERR_LIMIT_EXCEEDED,
        LNV_ERR_WRONG_THREAD.
@ownership `ui` retains ownership of both nodes.
@thread owner-thread
@stability stable

#### `lnv_node_insert_before`

```c
LNV_API LnvResult lnv_node_insert_before(LnvUi *ui, LnvNode parent, LnvNode child, LnvNode before);
```

Insert `child` into `parent` before `before` (if `before` is {0}, appends at the end; RFC-0011 §3).
A page that is in the same TabView already moves: the page in view stays in view with its focus, scroll positions and
animations, nobody hears FOCUS_LOST, `selectedIndex` follows it, and onTabChange comes once, at the end, if that is another
number now.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE (also: `child` is being destroyed), LNV_ERR_LIMIT_EXCEEDED,
        LNV_ERR_WRONG_THREAD.
@ownership `ui` retains ownership of nodes.
@thread owner-thread
@stability stable

#### `lnv_node_detach`

```c
LNV_API LnvResult lnv_node_detach(LnvUi *ui, LnvNode node);
```

Detach `node` from its parent while keeping it and its properties alive (RFC-0011 §3).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (root), LNV_ERR_PRECONDITION (root of an active secondary viewport), LNV_ERR_STALE_HANDLE (also: `node` is being
        destroyed), LNV_ERR_WRONG_THREAD.
@ownership `ui` retains ownership of `node`.
@thread owner-thread
@stability stable

#### `lnv_node_parent`

```c
LNV_API LnvNode lnv_node_parent(const LnvUi *ui, LnvNode node);
```

@return Parent handle, or {0} if detached/root/invalid. @ownership Borrowed handle. @thread owner-thread @stability stable

#### `lnv_node_first_child`

```c
LNV_API LnvNode lnv_node_first_child(const LnvUi *ui, LnvNode node);
```

@return First child handle, or {0}. @ownership Borrowed handle. @thread owner-thread @stability stable

#### `lnv_node_last_child`

```c
LNV_API LnvNode lnv_node_last_child(const LnvUi *ui, LnvNode node);
```

@return Last child handle, or {0}. @ownership Borrowed handle. @thread owner-thread @stability stable

#### `lnv_node_next_sibling`

```c
LNV_API LnvNode lnv_node_next_sibling(const LnvUi *ui, LnvNode node);
```

@return Next sibling handle, or {0}. @ownership Borrowed handle. @thread owner-thread @stability stable

#### `lnv_node_prev_sibling`

```c
LNV_API LnvNode lnv_node_prev_sibling(const LnvUi *ui, LnvNode node);
```

@return Previous sibling handle, or {0}. @ownership Borrowed handle. @thread owner-thread @stability stable

#### `lnv_node_child_count`

```c
LNV_API uint32_t lnv_node_child_count(const LnvUi *ui, LnvNode node);
```

@return Direct child count, or 0 if invalid. @ownership Pure query. @thread owner-thread @stability stable

#### `lnv_node_is_valid`

```c
LNV_API bool lnv_node_is_valid(const LnvUi *ui, LnvNode node);
```

@return true if `node` is a live handle belonging to `ui`. @ownership Pure query. @thread owner-thread @stability stable

#### `lnv_node_widget`

```c
LNV_API LnvWidgetClassId lnv_node_widget(const LnvUi *ui, LnvNode node);
```

@return Widget class ID of `node`, or 0 if invalid. @ownership Pure query. @thread owner-thread @stability stable

#### `lnv_node_widget_state`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_node_widget_state(LnvUi *ui, LnvNode node,
                                                       LnvWidgetClassId expected_class, void **out_state);
```

Retrieve the widget-class-private instance state pointer for `node` (RFC-0023 §12.1 / Rev6, §12.6 errata).
Restricted to dynamically registered classes (`>= LNV_UI_CUSTOM_ID_FIRST`); built-in widget state
layouts are private to `src/ui` and always fail with LNV_ERR_INVALID_ARGUMENT.
`expected_class` is the class of `node`, or one that it extends (LNV_WIDGET_CLASS_EXTENDS_BASE), directly or through
others: each has a state of its own, and this returns that of `expected_class`. A class that is only derived from
another, without that flag, has no state of the other one, so that fails.
On any failure, writes NULL to `*out_state` (when non-NULL).
For classes registered with `state_size == 0`, returns LNV_OK with `*out_state = NULL`.
The returned pointer is valid ONLY during the current synchronous call; NEVER cache it across
callbacks or frames (the node may be destroyed or its state reallocated). Only the owning widget
class implementation may interpret this memory.
@thread owner-thread
@ownership Borrows `ui`; writes a borrowed pointer into `*out_state`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (`ui == NULL`, `expected_class == 0`, `out_state == NULL`,
        built-in class ID, or class mismatch), LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_node_set_name`

```c
LNV_API LnvResult lnv_node_set_name(LnvUi *ui, LnvNode node, const char *name);
```

Set or clear (`name == NULL` or `""`) a node's lookup name (copied, valid UTF-8, must not contain '/';
RFC-0011 §3, RFC-0015 §5.1).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE,
        LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
@ownership Copies `name`.
@thread owner-thread
@stability stable

#### `lnv_node_name`

```c
LNV_API const char *lnv_node_name(const LnvUi *ui, LnvNode node);
```

Return the lookup name set on `node` via lnv_node_set_name (RFC-0015 §5.1).
@return Borrowed NUL-terminated UTF-8 string valid until the next mutating call or lnv_ui_update,
        or NULL if unnamed/invalid/wrong thread.
@ownership Borrowed pointer owned by `ui`.
@thread owner-thread
@stability stable

#### `lnv_ui_find`

```c
LNV_API LnvNode lnv_ui_find(const LnvUi *ui, LnvNode scope, const char *path);
```

Find the first node matching `path` in document order under `scope` ({0} searches from Root;
RFC-0011 §3, RFC-0015 §5.1). Supports '/'-separated multi-segment paths (up to 64 segments;
segment 0 searches `scope` inclusive and each subsequent segment searches strict descendants).
@return Matching node handle, or {0} if not found or invalid path.
@ownership Borrowed handle.
@thread owner-thread
@stability stable

#### `lnv_node_set_user`

```c
LNV_API void lnv_node_set_user(LnvUi *ui, LnvNode node, void *user);
```

Attach an opaque application user pointer to `node` (RFC-0011 §3).
@return none.
@ownership Borrowed `user` pointer.
@thread owner-thread
@stability stable

#### `lnv_node_user`

```c
LNV_API void *lnv_node_user(const LnvUi *ui, LnvNode node);
```

Retrieve the opaque application user pointer attached to `node` (RFC-0011 §3).
@return Stored pointer, or NULL if unset/invalid.
@ownership Borrowed pointer.
@thread owner-thread
@stability stable

### Widget Class, Property & Event Registry (RFC-0011 §4.2, §6, §7.1)

#### `lnv_ui_register_widget`

```c
LNV_API LnvResult lnv_ui_register_widget(LnvUi *ui, const LnvWidgetClassDesc *desc, LnvWidgetClassId *out_widget);
```

Register a custom widget class on `ui` (RFC-0011 §6).
Base class must already be registered; same-name properties must have matching types. A property or event with the name of a
built-in one is that one, with its id. When this fails, lnv_context_last_error says which class and property it is about.
Allowed inside layout (`measure`/`arrange`) and `draw` callbacks (entry pointers stay stable across growth).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, LNV_ERR_NOT_FOUND, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY.
@ownership Copies metadata; borrows `desc->callbacks` which must outlive `ui`.
@thread owner-thread
@stability stable

#### `lnv_ui_find_widget`

```c
LNV_API LnvResult lnv_ui_find_widget(const LnvUi *ui, const char *name, LnvWidgetClassId *out_widget);
```

Look up a registered widget class ID by PascalCase name (RFC-0011 §6).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_WRONG_THREAD.
@ownership Borrows `ui` and `name`.
@thread owner-thread
@stability stable

#### `lnv_ui_find_event`

```c
LNV_API LnvResult lnv_ui_find_event(const LnvUi *ui, const char *name, LnvUiEventType *out_type);
```

Look up a registered UI or widget event type ID by name (e.g. "onClick"; RFC-0011 §6).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_WRONG_THREAD.
@ownership Borrows `ui` and `name`.
@thread owner-thread
@stability stable

#### `lnv_ui_register_event`

```c
LNV_API LnvResult lnv_ui_register_event(LnvUi *ui, const char *name, uint32_t routing, LnvUiEventType *out_type);
```

Register a custom UI event type on `ui` (RFC-0011 §7.1).
Allowed inside layout (`measure`/`arrange`) and `draw` callbacks.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
@ownership Copies `name`.
@thread owner-thread
@stability stable

```c
#define LNV_WIDGETS_LAYOUT 0x1u       /* Row, Column, Grid, Stack, Absolute, Dock, ScrollView (7) */
#define LNV_WIDGETS_BASIC 0x2u        /* Panel, Window, Text, Icon, Button, Image, Canvas, CheckBox, RadioButton, Switch, ProgressBar, Slider, Tooltip, TextField (14) */
#define LNV_WIDGETS_EXTENDED 0x4u     /* ListView, SplitView, Menu, MenuItem, MenuSeparator, Dialog, TabView, VideoView (8) */
#define LNV_WIDGETS_PRO 0x8u          /* TextArea, ComboBox, Toast, SpinBox, RichText, TreeView, TableView, PropertyGrid, DockSpace, ToolBar, StatusBar, CommandPalette, MenuBar (13; include lunivect/ui_pro.h / ui_workbench.h) */
```

#### `lnv_ui_register_builtin_widgets`

```c
LNV_API LnvResult lnv_ui_register_builtin_widgets(LnvUi *ui, uint32_t groups);
```

Register a bitmask of built-in widget groups (LNV_WIDGETS_LAYOUT, LNV_WIDGETS_BASIC,
LNV_WIDGETS_EXTENDED, LNV_WIDGETS_PRO) on `ui` (RFC-0011 §6, RFC-0023 §1.3).
Already-registered classes in the requested group are skipped idempotently. In C and C++ only the groups that are written here are
linked into the program (KI-2276), if it is built with optimizations.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_IMPLEMENTED, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
@ownership Registers static built-in metadata into `ui`.
@thread owner-thread
@stability stable

#### `lnv_ui_register_layout_widgets`

```c
LNV_API LnvResult lnv_ui_register_layout_widgets(LnvUi *ui);
```

Register the 7 layout containers: the group LNV_WIDGETS_LAYOUT of `lnv_ui_register_builtin_widgets` as a function of its own.
Classes that are registered already are skipped.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
@ownership Registers static built-in metadata into `ui`.
@thread owner-thread
@stability stable

#### `lnv_ui_register_basic_widgets`

```c
LNV_API LnvResult lnv_ui_register_basic_widgets(LnvUi *ui);
```

Register the 14 widgets of the group LNV_WIDGETS_BASIC. Classes that are registered already are skipped.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
@ownership Registers static built-in metadata into `ui`.
@thread owner-thread
@stability stable

#### `lnv_ui_register_extended_widgets`

```c
LNV_API LnvResult lnv_ui_register_extended_widgets(LnvUi *ui);
```

Register the 8 widgets of the group LNV_WIDGETS_EXTENDED. Classes that are registered already are skipped.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
@ownership Registers static built-in metadata into `ui`.
@thread owner-thread
@stability stable

#### `lnv_ui_register_pro_widgets`

```c
LNV_API LnvResult lnv_ui_register_pro_widgets(LnvUi *ui);
```

Register the 13 widgets of the group LNV_WIDGETS_PRO. Classes that are registered already are skipped.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
@ownership Registers static built-in metadata into `ui`.
@thread owner-thread
@stability stable

#### `lnv_ui_check_widget_groups_`

```c
LNV_API LnvResult lnv_ui_check_widget_groups_(LnvUi *ui, uint32_t groups);
```

Internal: the errors of `lnv_ui_register_builtin_widgets`. @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD. @ownership Borrows `ui`. @thread owner-thread

#### `lnv_ui_register_widget_groups_`

```c
LNV_INLINE LnvResult lnv_ui_register_widget_groups_(LnvUi *ui, uint32_t groups)
;
```

Internal: what the macro `lnv_ui_register_builtin_widgets` calls. @return As `lnv_ui_register_builtin_widgets`. @ownership Borrows `ui`. @thread owner-thread

#### `LnvUiCanvasDrawFn`

```c
typedef void (*LnvUiCanvasDrawFn)(LnvUi *ui, LnvNode node, LnvCanvas *canvas, LnvRect bounds, void *user);
```

Custom draw callback for a Canvas widget node (RFC-0011 §6, 2026-12-09 revision).
Called in `lnv_ui_draw` after background/border and before children, with read-only UI access.

#### `lnv_ui_canvas_set_draw`

```c
LNV_API LnvResult lnv_ui_canvas_set_draw(LnvUi *ui, LnvNode node, LnvUiCanvasDrawFn fn, void *user);
```

Attach or clear a custom draw callback on a `Canvas` widget (or subclass) node (RFC-0011 §6).
Passing `fn == NULL` removes any installed callback.
@thread ui-thread
@ownership Borrows `ui` and `user`; `user` must remain valid while the callback is installed.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not a Canvas/subclass), LNV_ERR_STALE_HANDLE,
        LNV_ERR_PRECONDITION, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@stability stable

### Layout Queries, ScrollView & Custom Widget Layout Helpers (RFC-0011 §5, §6.2)

#### `lnv_node_bounds`

```c
LNV_API LnvRect lnv_node_bounds(const LnvUi *ui, LnvNode node);
```

Return `node`'s border-box rectangle from the last layout pass in its parent's space (DIP, pixel-snapped).
@return Zero rect if `ui`/`node` is invalid, collapsed, never laid out, or called off the owner thread.
@ownership Pure query.
@thread owner-thread
@stability stable

#### `lnv_node_window_bounds`

```c
LNV_API LnvRect lnv_node_window_bounds(const LnvUi *ui, LnvNode node);
```

Return `node`'s border-box rectangle from the last layout pass in viewport coordinates (DIP, pixel-snapped).
@return Zero rect if `ui`/`node` is invalid, collapsed, never laid out, or called off the owner thread.
@ownership Pure query.
@thread owner-thread
@stability stable

#### `lnv_widget_measure_child`

```c
LNV_API LnvMeasureResult lnv_widget_measure_child(const LnvWidgetSelf *self, LnvNode child, LnvConstraints c);
```

Measure a direct child of `self->node` under `c` (DIP). Callable ONLY inside `self->node`'s `measure` callback.
@return Desired border-box size and optional baseline (NaN = none); zero size if called out of phase or invalid.
@ownership Pure layout computation; caches result on `child`.
@thread owner-thread
@stability stable

#### `lnv_widget_arrange_child`

```c
LNV_API void lnv_widget_arrange_child(const LnvWidgetSelf *self, LnvNode child, LnvRect rect);
```

Arrange a direct child of `self->node` inside `rect` (in `self->node`'s local DIP coordinates).
Percentages in the size of the child are of `rect`: a child that may be smaller than the room gets all of the room here,
and is placed in it by its hAlign and vAlign. Without a limit (INFINITY) in lnv_widget_measure_child they count as auto.
Callable ONLY inside `self->node`'s `arrange` callback.
@return None.
@ownership Updates `child`'s arranged bounds and recurses into `child`'s `arrange` callback.
@thread owner-thread
@stability stable

#### `lnv_scroll_view_scroll_to`

```c
LNV_API LnvResult lnv_scroll_view_scroll_to(LnvUi *ui, LnvNode scroll_view, LnvVec2 offset, bool animate);
```

Scroll `scroll_view` to `offset` (clamped to valid scroll bounds, RFC-0011 §5.3).
When `animate` is true (and reduced motion is off), smoothly animates `scrollOffset` on the UI clock.
While the content has changed and is not laid out yet, the bounds are not known: then `scrollOffset` keeps its value
until the next layout, which clamps `offset` to the new bounds and goes there. A scroll by the user before that wins.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
@ownership Updates `scrollOffset` property or starts an animation owned by `ui`.
@thread owner-thread
@stability stable

#### `lnv_node_scroll_into_view`

```c
LNV_API LnvResult lnv_node_scroll_into_view(LnvUi *ui, LnvNode node, bool animate);
```

Scroll all enclosing ScrollView ancestors minimally so `node` becomes visible in their viewports (RFC-0011 §5.3).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
@ownership Updates ancestor `scrollOffset` properties or starts animations owned by `ui`.
@thread owner-thread
@stability stable

#### `lnv_ui_find_property`

```c
LNV_API LnvResult lnv_ui_find_property(const LnvUi *ui, const char *name, LnvPropId *out_prop);
```

Look up a registered property ID by name (camelCase or "Container.prop"; RFC-0011 §4.2).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_WRONG_THREAD.
@ownership Borrows `ui` and `name`.
@thread owner-thread
@stability stable

#### `lnv_ui_property_info`

```c
LNV_API LnvResult lnv_ui_property_info(const LnvUi *ui, LnvPropId prop, LnvPropertyInfo *out_info);
```

Query metadata for a registered property (RFC-0011 §4.2).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_WRONG_THREAD.
@ownership Borrowed pointers inside `*out_info` remain valid until `ui` is destroyed.
@thread owner-thread
@stability stable

#### `lnv_ui_widget_has_property`

```c
LNV_API bool lnv_ui_widget_has_property(const LnvUi *ui, LnvWidgetClassId widget, LnvPropId prop);
```

Return whether `widget` (directly or through inheritance) defines `prop` (RFC-0011 §4.2).
@return true if defined on `widget`, false otherwise.
@ownership Pure query.
@thread owner-thread
@stability stable

### Property Set / Clear / Get & Typed Shorthands (RFC-0011 §4.3)

#### `lnv_node_set`

```c
LNV_API LnvResult lnv_node_set(LnvUi *ui, LnvNode node, LnvPropId prop, const LnvValue *value);
```

Set a local property value on `node` (deep-copied; validates type, min/max, enum, UTF-8, non-NaN; RFC-0011 §4.3).
Returns `LNV_ERR_INVALID_ARGUMENT` if `prop` is not defined on `node`'s widget class (or its bases).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (including inapplicable property), LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_PRECONDITION, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
@ownership Deep-copies `value`.
@thread owner-thread
@stability stable

#### `lnv_node_clear`

```c
LNV_API LnvResult lnv_node_clear(LnvUi *ui, LnvNode node, LnvPropId prop);
```

Remove the local value (and any binding) of `prop` on `node` so lower priority layers apply (RFC-0011 §4.3).
If the widget cannot take the value that applies then, the one that was there stays, as a local value; a binding is gone
all the same.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_PRECONDITION, LNV_ERR_STALE_HANDLE,
        LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
@ownership Releases local storage for `prop`.
@thread owner-thread
@stability stable

#### `lnv_node_get`

```c
LNV_API LnvResult lnv_node_get(const LnvUi *ui, LnvNode node, LnvPropId prop, LnvValue *out_value);
```

Read the effective value of `prop` on `node` (RFC-0011 §4.3).
Borrowed pointers (string, gradient stops, tracks) remain valid until the next mutating call or lnv_ui_update.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
@ownership Borrowed sub-pointers owned by `ui`.
@thread owner-thread
@stability stable

#### `lnv_node_value_source`

```c
LNV_API LnvValueSource lnv_node_value_source(const LnvUi *ui, LnvNode node, LnvPropId prop);
```

Return which priority layer currently supplies the effective value of `prop` on `node` (RFC-0011 §4.3).
@return One of LNV_SOURCE_* (LNV_SOURCE_DEFAULT on invalid node/prop).
@ownership Pure query.
@thread owner-thread
@stability stable

#### `lnv_node_set_bool`

```c
LNV_API LnvResult lnv_node_set_bool(LnvUi *ui, LnvNode node, LnvPropId prop, bool v);
```

@return LNV_OK or validation/handle error. @ownership Value copy. @thread owner-thread @stability stable

#### `lnv_node_set_int`

```c
LNV_API LnvResult lnv_node_set_int(LnvUi *ui, LnvNode node, LnvPropId prop, int32_t v);
```

@return LNV_OK or validation/handle error. @ownership Value copy. @thread owner-thread @stability stable

#### `lnv_node_set_float`

```c
LNV_API LnvResult lnv_node_set_float(LnvUi *ui, LnvNode node, LnvPropId prop, float v);
```

@return LNV_OK or validation/handle error. @ownership Value copy. @thread owner-thread @stability stable

#### `lnv_node_set_length`

```c
LNV_API LnvResult lnv_node_set_length(LnvUi *ui, LnvNode node, LnvPropId prop, LnvLength v);
```

@return LNV_OK or validation/handle error. @ownership Value copy. @thread owner-thread @stability stable

#### `lnv_node_set_color`

```c
LNV_API LnvResult lnv_node_set_color(LnvUi *ui, LnvNode node, LnvPropId prop, LnvColor8 v);
```

@return LNV_OK or validation/handle error. @ownership Value copy. @thread owner-thread @stability stable

#### `lnv_node_set_string`

```c
LNV_API LnvResult lnv_node_set_string(LnvUi *ui, LnvNode node, LnvPropId prop, const char *utf8);
```

@return LNV_OK or validation/handle error. @ownership Deep-copies `utf8`. @thread owner-thread @stability stable

#### `lnv_node_set_string_n`

```c
LNV_API LnvResult lnv_node_set_string_n(LnvUi *ui, LnvNode node, LnvPropId prop, const char *utf8, size_t len);
```

@return LNV_OK or validation/handle error. @ownership Deep-copies `utf8[0..len)`. @thread owner-thread @stability stable

#### `lnv_node_set_enum`

```c
LNV_API LnvResult lnv_node_set_enum(LnvUi *ui, LnvNode node, LnvPropId prop, uint32_t v);
```

@return LNV_OK or validation/handle error. @ownership Value copy. @thread owner-thread @stability stable

#### `lnv_node_get_bool`

```c
LNV_API bool lnv_node_get_bool(const LnvUi *ui, LnvNode node, LnvPropId prop);
```

@return Effective bool value, or false on mismatch/error. @ownership Pure query. @thread owner-thread @stability stable

#### `lnv_node_get_int`

```c
LNV_API int32_t lnv_node_get_int(const LnvUi *ui, LnvNode node, LnvPropId prop);
```

@return Effective int32 value, or 0 on mismatch/error. @ownership Pure query. @thread owner-thread @stability stable

#### `lnv_node_get_float`

```c
LNV_API float lnv_node_get_float(const LnvUi *ui, LnvNode node, LnvPropId prop);
```

@return Effective float value, or 0.0f on mismatch/error. @ownership Pure query. @thread owner-thread @stability stable

#### `lnv_node_get_string`

```c
LNV_API const char *lnv_node_get_string(const LnvUi *ui, LnvNode node, LnvPropId prop, size_t *out_len);
```

Return effective UTF-8 string pointer (NUL-terminated) and optional byte length, or NULL on mismatch/error.
@return Borrowed pointer valid until next mutating UI call or lnv_ui_update, or NULL.
@ownership Borrowed pointer owned by `ui`.
@thread owner-thread
@stability stable

### Animation Layer (RFC-0011 §4.4)

#### `lnv_node_animate`

```c
LNV_API LnvResult lnv_node_animate(LnvUi *ui, LnvNode node, LnvPropId prop, const LnvAnimDesc *desc,
                                   LnvAnim *out_anim);
```

Start a property animation on `node`'s animation layer using the UI's LnvAnimDriver (RFC-0011 §4.4).
Only properties marked LNV_PROP_ANIMATABLE with supported types are accepted.
The property has the first value of the animation when this returns, unless the animation is paused, waits for
`delay_ns` without LNV_ANIM_FILL_BACKWARDS, or is over already (reduced motion, no duration) without
LNV_ANIM_FILL_FORWARDS. If that is another value than before, the widget's property_changed is called before this returns.
After lnv_anim_destroy the property has its value of the next layer again, whether the animation was running, paused or
held its end with LNV_ANIM_FILL_FORWARDS; neither `on_complete` nor `on_cancel` is called. After lnv_anim_seek it has
what the animation shows at that time: sought to its end, it is as if it had run there, except that `on_complete` is not
called. An animation that has ended or was cancelled moves the property again after lnv_anim_play, lnv_anim_seek or
lnv_anim_retarget, until this function has started another one for the same property; its handle stays valid then.
lnv_anim_finish and lnv_anim_cancel do nothing to the property once it has its own value again, and call nobody. What an
animation without a handle holds (LNV_ANIM_AUTO_DESTROY, or `out_anim` NULL) stays until another one takes its place.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
@ownership Animation is owned by the UI's driver and automatically cancelled when `node` is destroyed.
@thread owner-thread
@stability stable

#### `lnv_node_animate_to`

```c
LNV_API LnvResult lnv_node_animate_to(LnvUi *ui, LnvNode node, LnvPropId prop, const LnvValue *to,
                                      int64_t duration_ns, LnvEasing easing, LnvAnim *out_anim);
```

Shorthand to animate `prop` on `node` from its current effective value to `*to` over `duration_ns` (RFC-0011 §4.4).
Uses LNV_ANIM_FILL_NONE so the animation layer clears on completion unless `desc` overrides via lnv_node_animate.
Shadows and Filters work here but not in lnv_node_animate: they go from one list to the other as RFC-0029 §6.4.5
says, the value of the animation itself is how far they are, 0 to 1.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
@ownership Animation is owned by the UI's driver and cancelled when `node` is destroyed.
@thread owner-thread
@stability stable

#### `lnv_ui_enable_motion`

```c
LNV_API LnvResult lnv_ui_enable_motion(LnvUi *ui);
```

Enable enters, exits, moves, and shared-element flights on `ui` (RFC-0046).
Without this call the motion properties are stored and validated but do nothing, and the motion code is not linked.
Safe to call more than once per UI; subsequent calls return LNV_OK without effect.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
@ownership Owned by `ui` until lnv_ui_destroy.
@thread owner-thread
@stability experimental

#### `lnv_ui_finish_motion`

```c
LNV_API void lnv_ui_finish_motion(LnvUi *ui);
```

Snap every active enter, exit, move, and shared-element motion on `ui` to its end at once (RFC-0046), and whatever a state
machine moves (RFC-0058); no state changes by this.
Intended for screenshots and deterministic tests. Safe no-op if `ui` is NULL or motion is not enabled.
@return none.
@ownership Borrows `ui`.
@thread owner-thread
@stability experimental

### Styles & Themes (RFC-0011 §8)

#### `lnv_theme_desc_default`

```c
LNV_INLINE LnvThemeDesc lnv_theme_desc_default(void)
;
```

@return Default LnvThemeDesc with `size` initialized. @ownership Value return. @thread any-thread @stability stable

#### `lnv_builtin_theme_options_default`

```c
LNV_INLINE LnvBuiltinThemeOptions lnv_builtin_theme_options_default(void)
;
```

@return Default LnvBuiltinThemeOptions (default accent, LNV_DENSITY_REGULAR). @ownership Value return. @thread any-thread @stability stable

#### `lnv_node_states`

```c
LNV_API LnvStates lnv_node_states(const LnvUi *ui, LnvNode node);
```

Query the current interaction/application state bitmask on `node` (RFC-0011 §8).
@return State bitmask, or 0 if `ui`/`node` is invalid or called off the owner thread.
@ownership Pure query.
@thread owner-thread
@stability stable

#### `lnv_node_set_state`

```c
LNV_API LnvResult lnv_node_set_state(LnvUi *ui, LnvNode node, LnvStates states, bool on);
```

Set or clear non-UI-managed state bits on `node` (e.g. CHECKED, SELECTED, INVALID, or custom bits >= LNV_STATE_CUSTOM_FIRST).
Rejects UI-managed bits (HOVER, PRESSED, FOCUSED, FOCUS_VISIBLE, DISABLED, DROP_TARGET, DRAGGED) and reserved bits with
LNV_ERR_INVALID_ARGUMENT.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
@ownership Mutates node state in place; marks the node style-dirty when the bitmask changes.
@thread owner-thread
@stability stable

#### `lnv_node_add_class`

```c
LNV_API LnvResult lnv_node_add_class(LnvUi *ui, LnvNode node, const char *style_class);
```

Attach a style class name (non-empty UTF-8 without whitespace or '.') to `node` (RFC-0011 §8).
Idempotent if the class is already attached.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
@ownership String is interned inside `ui`.
@thread owner-thread
@stability stable

#### `lnv_node_remove_class`

```c
LNV_API LnvResult lnv_node_remove_class(LnvUi *ui, LnvNode node, const char *style_class);
```

Remove a style class name from `node` (RFC-0011 §8). Idempotent if the class is not attached.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
@ownership Releases the node's reference to the interned class name.
@thread owner-thread
@stability stable

#### `lnv_node_has_class`

```c
LNV_API bool lnv_node_has_class(const LnvUi *ui, LnvNode node, const char *style_class);
```

Test whether `node` currently has `style_class` attached (RFC-0011 §8).
@return true if attached, false otherwise or on invalid arguments/wrong thread.
@ownership Pure query.
@thread owner-thread
@stability stable

#### `lnv_theme_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_theme_create(LnvContext *ctx, const LnvThemeDesc *desc, LnvTheme **out_theme);
```

Create an immutable, reference-counted theme (RFC-0011 §8).
Tokens and rules are deep-copied; `desc->base` (if non-NULL) is retained and layered underneath.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY.
@ownership Caller owns one reference in `*out_theme` and releases it via lnv_theme_release.
@thread any-thread
@stability stable

#### `lnv_theme_create_builtin`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_theme_create_builtin(LnvContext *ctx, LnvBuiltinTheme which,
                                                          const LnvBuiltinThemeOptions *options, LnvTheme **out_theme);
```

Create one of the generated built-in themes (Light, Dark, High Contrast) with optional accent and density (RFC-0011 §8).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY.
@ownership Caller owns one reference in `*out_theme` and releases it via lnv_theme_release.
@thread any-thread
@stability stable

#### `lnv_theme_retain`

```c
LNV_API void lnv_theme_retain(LnvTheme *theme);
```

Increment the reference count of `theme` (RFC-0011 §8). NULL is a no-op.
@return None.
@ownership Caller acquires an additional reference balanced by lnv_theme_release.
@thread any-thread
@stability stable

#### `lnv_theme_release`

```c
LNV_API void lnv_theme_release(LnvTheme *theme);
```

Decrement the reference count of `theme` and free it when the count reaches zero (RFC-0011 §8). NULL is a no-op.
@return None.
@ownership Releases one reference to `theme`.
@thread any-thread
@stability stable

#### `lnv_theme_token`

```c
LNV_API LnvResult lnv_theme_token(const LnvTheme *theme, const char *name, LnvValue *out_value);
```

Look up a token by name in `theme` (searching derived tokens before `base`, RFC-0011 §8).
@return LNV_OK, LNV_ERR_NOT_FOUND, LNV_ERR_INVALID_ARGUMENT.
@ownership Any pointers inside `*out_value` (string, gradient stops, tracks) are borrowed from `theme` while it remains alive.
@thread any-thread
@stability stable

#### `lnv_ui_set_theme`

```c
LNV_API LnvResult lnv_ui_set_theme(LnvUi *ui, LnvTheme *theme);
```

Set the root theme of `ui` (RFC-0011 §8). Passing NULL resets to built-in Default Light (regular density).
When hosted by `LnvApp`, prefer `lnv_app_set_theme()` — otherwise system theme/preference changes overwrite this.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
@ownership `ui` retains `theme` and releases any previously bound root theme; one that is replaced in a callback stays
           until the outermost callback has returned.
@thread owner-thread
@stability stable

#### `lnv_node_set_theme`

```c
LNV_API LnvResult lnv_node_set_theme(LnvUi *ui, LnvNode node, LnvTheme *theme);
```

Set or clear a subtree-scoped theme override on `node` (RFC-0011 §8). Passing NULL clears the override.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
@ownership `node` retains `theme` and releases any previously bound override; one that is replaced in a callback stays
           until the outermost callback has returned.
@thread owner-thread
@stability stable

#### `lnv_ui_set_reduced_transparency`

```c
LNV_API LnvResult lnv_ui_set_reduced_transparency(LnvUi *ui, bool reduced);
```

Tell the UI that the user wants less transparency: controls with a `backdropFilter` get an opaque ground instead
(RFC-0029 §6.4.8). lnv_app does this by itself when it creates a window, and on LNV_EVENT_SYSTEM_PREFS_CHANGED before it
calls the `event` callback of the application: one that does not want it sets it back in both places.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw, or in a function that formats an item), or
        LNV_ERR_WRONG_THREAD.
@ownership Borrows `ui`.
@thread owner-thread
@stability experimental

#### `lnv_ui_reduced_transparency`

```c
LNV_API bool lnv_ui_reduced_transparency(const LnvUi *ui);
```

Whether lnv_ui_set_reduced_transparency has turned that on.
@return The state; false for NULL.
@ownership Borrows `ui`.
@thread owner-thread
@stability experimental

#### `lnv_ui_set_font_scale`

```c
LNV_API LnvResult lnv_ui_set_font_scale(LnvUi *ui, float scale);
```

Make all text larger or smaller, as the user has set it for the whole system: every `fontSize`, from the theme, from a style and set on a
node, is multiplied by `scale` where it is used. The property itself keeps its value. What a control does not measure from its text, like
a fixed `height`, stays, so leave such a size out where people may want large text. lnv_app does this by itself when it creates a window, and on
LNV_EVENT_SYSTEM_PREFS_CHANGED before it calls the `event` callback of the application, unless LNV_APP_PREFS_NO_AUTO_FONT_SCALE is set.
@param scale 1 at first; brought into 0.5 to 3.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not finite, or not above 0), LNV_ERR_PRECONDITION (layout/draw, or in a function that formats
        an item), or LNV_ERR_WRONG_THREAD.
@ownership Borrows `ui`.
@thread owner-thread
@stability experimental

#### `lnv_ui_font_scale`

```c
LNV_API float lnv_ui_font_scale(const LnvUi *ui);
```

What lnv_ui_set_font_scale has set.
@return The scale; 1 for NULL.
@ownership Borrows `ui`.
@thread owner-thread
@stability experimental

#### `lnv_ui_set_window_ground`

```c
LNV_API LnvResult lnv_ui_set_window_ground(LnvUi *ui, bool has_ground);
```

Tell the UI that its window has a ground of its own, like a material of the system (RFC-0054 §4). Then the background that the
theme gives to the root is not drawn; one that the application has set on the root itself is. Only the main viewport:
a floating window of the dock is an ordinary window. lnv_app does this by itself for LnvWindowDesc::material.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw, or in a function that formats an item), or
        LNV_ERR_WRONG_THREAD.
@ownership Borrows `ui`.
@thread owner-thread
@stability experimental

#### `lnv_ui_window_ground`

```c
LNV_API bool lnv_ui_window_ground(const LnvUi *ui);
```

Whether lnv_ui_set_window_ground has turned that on.
@return The state; false for NULL.
@ownership Borrows `ui`.
@thread owner-thread
@stability experimental

### Events, Hit-Testing, Capture, Focus, Gestures & Commands (RFC-0011 §2, §6.2, §7)

#### `lnv_ui_push_event`

```c
LNV_API LnvResult lnv_ui_push_event(LnvUi *ui, const LnvEvent *event);
```

Push a platform/host input event into `ui`'s pending event queue (RFC-0011 §2, §14).
Event payloads and UTF-8 strings are copied into `ui` and processed in arrival order by the next
`lnv_ui_update`. When the queue reaches LNV_UI_MAX_QUEUED_EVENTS, new events are dropped with a
warning except POINTER_UP and POINTER_CANCEL which are always retained to prevent stuck capture.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_WRONG_THREAD, or LNV_ERR_OUT_OF_MEMORY.
@ownership Copies `event` and any referenced strings into `ui`; does not retain `event`.
@thread owner-thread
@stability stable

#### `lnv_node_on`

```c
LNV_API LnvResult lnv_node_on(LnvUi *ui, LnvNode node, LnvUiEventType type, uint32_t flags,
                              LnvUiHandlerFn fn, void *user, LnvSubscription *out_sub);
```

Subscribe `fn` to events of `type` on `node` (RFC-0011 §7.1).
Use LNV_HANDLER_PREVIEW for tunnel phase and LNV_HANDLER_HANDLED_TOO to run after `event->handled`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD, or LNV_ERR_OUT_OF_MEMORY.
@ownership Writes an optional subscription handle to `*out_sub` (cancel via lnv_ui_unsubscribe); auto-removed when `node` is destroyed.
@thread owner-thread
@stability stable

#### `lnv_ui_unsubscribe`

```c
LNV_API void lnv_ui_unsubscribe(LnvUi *ui, LnvSubscription sub);
```

Cancel an event handler (or binding) subscription returned by `lnv_node_on` (RFC-0011 §7.1).
Guaranteed no further callbacks after return; safe to call from inside a handler; stale/null handle is a no-op.
@return None.
@ownership Releases the subscription owned by `ui`.
@thread owner-thread
@stability stable

#### `lnv_ui_register_handler`

```c
LNV_API LnvResult lnv_ui_register_handler(LnvUi *ui, const char *name, LnvUiHandlerFn fn, void *user);
```

Register a named UI event handler on `ui` for declarative layouts (RFC-0015 §5.2).
Layouts referencing `onClick = "<name>"` dispatch indirectly through this table, so
unregistering a handler immediately prevents further calls without dangling function pointers.
@param name Non-empty valid UTF-8 identifier (<= 128 bytes, no NUL).
@param fn   Handler callback (must be non-NULL).
@param user Borrowed caller context passed to `fn`; must remain valid until unregistered or `ui` destroyed.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS (name already registered),
        LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@ownership Copies `name`; borrows `user`.
@thread owner-thread
@stability stable

#### `lnv_ui_unregister_handler`

```c
LNV_API void lnv_ui_unregister_handler(LnvUi *ui, const char *name);
```

Unregister a named UI event handler previously added with lnv_ui_register_handler (RFC-0015 §5.2).
No-op if `name` is not registered or `ui` is NULL. Safe to call from inside a handler callback;
guaranteed no further callbacks to the removed handler after return.
@return None.
@ownership Releases the internal registration entry.
@thread owner-thread
@stability stable

#### `lnv_ui_dispatch`

```c
LNV_API LnvResult lnv_ui_dispatch(LnvUi *ui, LnvNode target, LnvUiEventType type, const void *args);
```

Synthesize and route an event of `type` targeting `target` (RFC-0011 §7.1).
Follows the registered routing mode (DIRECT, BUBBLE, or TUNNEL_BUBBLE).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION, or LNV_ERR_WRONG_THREAD.
@ownership Borrows `args` only for the duration of the synchronous dispatch.
@thread owner-thread
@stability stable

#### `lnv_ui_hit_test`

```c
LNV_API LnvNode lnv_ui_hit_test(const LnvUi *ui, LnvVec2 point);
```

Hit-test `point` (viewport DIP) against the most recent completed layout (RFC-0011 §7.2).
Respects zIndex and reverse document order, transform inverse, clip, visibility, enabled,
hitTestVisible, and custom `hit_test` callbacks.
@return The hit LnvNode handle, or `{0}` if nothing was hit or on invalid arguments/wrong thread.
@ownership Pure query.
@thread owner-thread
@stability stable

#### `lnv_node_capture_pointer`

```c
LNV_API LnvResult lnv_node_capture_pointer(LnvUi *ui, LnvNode node, uint64_t pointer_id);
```

Capture pointer `pointer_id` onto `node` so all subsequent events for that pointer route directly
to `node` without hit-testing until released or pointer up/cancel (RFC-0011 §7.2).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE,
        LNV_ERR_WRONG_THREAD, or LNV_ERR_OUT_OF_MEMORY.
@ownership Borrows `node` handle; automatically released if `node` is destroyed, hidden, or disabled.
@thread owner-thread
@stability stable

#### `lnv_ui_release_pointer`

```c
LNV_API void lnv_ui_release_pointer(LnvUi *ui, uint64_t pointer_id);
```

Release pointer capture for `pointer_id` (RFC-0011 §7.2). No-op if not captured.
Does nothing during layout and draw but log an error.
@return None.
@ownership Releases internal capture entry.
@thread owner-thread
@stability stable

#### `lnv_widget_set_text_input`

```c
LNV_API void lnv_widget_set_text_input(const LnvWidgetSelf *self, bool enabled, LnvRect caret);
```

Enable or disable IME text input for a text widget, passing `caret` in `self->node`'s local DIP
coordinates (RFC-0011 §6.2, §7.6). UI converts `caret` to viewport DIP and forwards to host services.
@return None.
@ownership Borrows `self`.
@thread owner-thread
@stability stable

#### `lnv_widget_set_text_input_ex`

```c
LNV_API void lnv_widget_set_text_input_ex(const LnvWidgetSelf *self, const LnvTextInputConfig *cfg);
```

Widget-side extended text-input activation (local DIP `cfg->caret_dip`, converted to viewport DIP
by UI and forwarded to `LnvUiHostServices::set_text_input_ex` or legacy `set_text_input`;
RFC-0025 §5.1).
@thread owner-thread
@ownership Borrows `self` and `cfg` for the duration of the call.
@return None.
@stability experimental

#### `lnv_widget_request_timer`

```c
LNV_API void lnv_widget_request_timer(const LnvWidgetSelf *self, int64_t time_ns);
```

Schedule a one-shot LNV_UI_EVENT_TIMER delivery to `self->node` at `time_ns` on the UI clock
(RFC-0011 §6.2). The earliest pending timer deadline is surfaced through `lnv_ui_needs_frame`.
A node has one timer of this kind: while it waits, another call can only make it earlier, and a base class may use it. For more
than one, or to move or cancel it, use lnv_widget_set_timer (ui_custom.h).
@return None.
@ownership Borrows `self`; timer is automatically cancelled if `self->node` is destroyed.
@thread owner-thread
@stability stable

#### `lnv_node_focus`

```c
LNV_API LnvResult lnv_node_focus(LnvUi *ui, LnvNode node, LnvFocusReason reason);
```

Move keyboard focus to `node` (or clear focus when `node` is `{0}`) with `reason` (RFC-0011 §7.3).
Sets LNV_STATE_FOCUSED (and LNV_STATE_FOCUS_VISIBLE for TAB/ARROW) and dispatches FOCUS_LOST / FOCUS_GAINED.
`enabled` and `visibility` count as they are set now, also if that was a moment ago.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (the node, or something around it, is disabled, not visible or
        not in a window, or the node is not `focusable`; or this is called from measure, arrange or draw),
        LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@ownership Updates UI focus state in place.
@thread owner-thread
@stability stable

#### `lnv_ui_focused`

```c
LNV_API LnvNode lnv_ui_focused(const LnvUi *ui);
```

Query the currently focused node, or `{0}` if no node has focus (RFC-0011 §7.3).
@return Focused LnvNode handle or `{0}`.
@ownership Pure query.
@thread owner-thread
@stability stable

#### `lnv_ui_move_focus`

```c
LNV_API bool lnv_ui_move_focus(LnvUi *ui, LnvFocusMove move);
```

Move focus relative to the currently focused node by Tab order (NEXT/PREV) or geometry (LEFT/RIGHT/UP/DOWN)
within the active focus scope (RFC-0011 §7.3).
Does nothing during layout and draw, and returns false.
@return true if focus moved to a valid focusable node, false otherwise.
@ownership Updates UI focus state in place.
@thread owner-thread
@stability stable

#### `lnv_ui_command_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_ui_command_create(LnvUi *ui, const LnvCommandDesc *desc, LnvCommand *out_command);
```

Register a scoped or global UI command with optional keyboard shortcut (RFC-0011 §7.4).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, LNV_ERR_PRECONDITION (layout/draw),
        LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD, or LNV_ERR_OUT_OF_MEMORY.
@ownership Writes command handle to `*out_command`; destroy via lnv_ui_command_destroy or let `ui` reclaim on destroy.
@thread owner-thread
@stability stable

#### `lnv_ui_command_destroy`

```c
LNV_API void lnv_ui_command_destroy(LnvUi *ui, LnvCommand command);
```

Destroy a registered command (RFC-0011 §7.4). Stale/null handle is a no-op.
Does nothing during layout and draw but log an error.
@return None.
@ownership Releases the command owned by `ui`.
@thread owner-thread
@stability stable

#### `lnv_ui_command_set_enabled`

```c
LNV_API void lnv_ui_command_set_enabled(LnvUi *ui, LnvCommand command, bool enabled);
```

Enable or disable a command (RFC-0011 §7.4). Stale/null handle is a no-op.
Does nothing during layout and draw but log an error.
@return None.
@ownership Mutates command state in place; nodes bound to the command reflect disabled state on next update.
@thread owner-thread
@stability stable

#### `lnv_ui_command_is_enabled`

```c
LNV_API bool lnv_ui_command_is_enabled(const LnvUi *ui, LnvCommand command);
```

Query whether `command` is valid and currently enabled (RFC-0011 §7.4).
@return true if valid and enabled, false otherwise.
@ownership Pure query.
@thread owner-thread
@stability stable

#### `lnv_ui_command_execute`

```c
LNV_API LnvResult lnv_ui_command_execute(LnvUi *ui, LnvCommand command);
```

Execute `command` synchronously (RFC-0011 §7.4). Returns LNV_ERR_PRECONDITION if disabled.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION, or LNV_ERR_WRONG_THREAD.
@ownership Invokes the command callback; `command` remains valid unless destroyed by the callback.
@thread owner-thread
@stability stable

#### `lnv_ui_find_command`

```c
LNV_API LnvResult lnv_ui_find_command(const LnvUi *ui, const char *name, LnvNode scope, LnvCommand *out_command);
```

Look up a registered command by `name` visible from `scope` (RFC-0011 §7.4).
When `scope` is `{0}`, searches only global commands. Otherwise walks `scope` and its ancestors
up to the root (nearest scope wins) and finally falls back to global commands. Disabled commands
are also returned so controls can bind them and display their disabled state.
@return LNV_OK, LNV_ERR_NOT_FOUND (`*out_command` set to `{0}`), LNV_ERR_STALE_HANDLE,
        LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
@ownership Writes borrowed handle to `*out_command` (valid until destroyed with lnv_ui_command_destroy or `ui`).
@thread owner-thread
@stability stable

#### `lnv_ui_shortcut_text`

```c
LNV_API LnvResult lnv_ui_shortcut_text(const LnvUi *ui, LnvShortcut shortcut, char *buf, size_t cap, size_t *out_len);
```

Format `shortcut` as a human-readable UTF-8 string using platform modifier conventions (RFC-0011 §7.4).
Maps LNV_MOD_PRIMARY to "Cmd" on Apple targets and "Ctrl" on Windows/Linux/Android.
Passing `buf == NULL` or `cap == 0` queries the required byte length (excluding NUL) in `*out_len`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_WRONG_THREAD.
@ownership Writes NUL-terminated UTF-8 into caller-owned `buf`.
@thread owner-thread
@stability stable

### Drawing & Custom Window Chrome Hit-Testing (RFC-0011 §2, §15.2)

#### `lnv_ui_draw`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_ui_draw(LnvUi *ui, LnvCanvas *canvas);
```

Record the UI tree and open overlay popups onto `canvas` in DIP coordinates (RFC-0011 §2).
Returns LNV_ERR_PRECONDITION if the UI was created headless (`render2d == NULL`).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@ownership Borrows `canvas` for the duration of the call; widget `draw` callbacks are read-only.
@thread owner-thread
@stability stable

#### `lnv_ui_window_hit_test`

```c
LNV_API LnvWindowHit lnv_ui_window_hit_test(const LnvUi *ui, LnvVec2 point);
```

Query the custom window-chrome region under viewport DIP `point` using the last layout (RFC-0011 §15.2).
Returns LNV_WINDOW_HIT_CLIENT if no chrome node is hit or a hit-testable normal control sits on top.
@return LnvWindowHit (LNV_WINDOW_HIT_CLIENT..LNV_WINDOW_HIT_CLOSE).
@ownership Pure query; safe to call from the platform hit-test callback without pumping events.
@thread owner-thread
@stability stable

### Multi-Viewport Operations (RFC-0023 §2.7.1)

#### `lnv_ui_set_viewport_metrics`

```c
LNV_API LnvResult lnv_ui_set_viewport_metrics(LnvUi *ui, LnvViewportId viewport,
                                              const LnvUiViewportMetrics *metrics);
```

Update logical dimensions and DPI scale for `viewport` before lnv_ui_update (RFC-0023 §2.7.1).
Each viewport maintains independent width, height, and content_scale for mixed-DPI monitors.
Must not be called during measure, arrange, or draw callbacks.
@thread owner-thread
@ownership Borrows `ui` and `metrics`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION,
        or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_ui_push_event_viewport`

```c
LNV_API LnvResult lnv_ui_push_event_viewport(LnvUi *ui, LnvViewportId viewport,
                                             const LnvEvent *event);
```

Queue an input event targeted at `viewport` (pointer coordinates in viewport-local DIP;
`viewport == LNV_VIEWPORT_MAIN` is equivalent to lnv_ui_push_event; RFC-0023 §2.7.1).
@thread owner-thread
@ownership Copies `event` and referenced strings into `ui`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_LIMIT_EXCEEDED,
        LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_ui_draw_viewport`

```c
LNV_API LnvResult lnv_ui_draw_viewport(LnvUi *ui, LnvViewportId viewport, LnvCanvas *canvas);
```

Record the subtree of `viewport` onto `canvas` in viewport-local DIP coordinates
(`viewport == LNV_VIEWPORT_MAIN` is equivalent to lnv_ui_draw; RFC-0023 §2.7.1).
@thread owner-thread
@ownership Borrows `ui` and `canvas`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION,
        LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_ui_set_active_viewport`

```c
LNV_API LnvResult lnv_ui_set_active_viewport(LnvUi *ui, LnvViewportId viewport);
```

Switch the active OS-focused viewport, transferring global keyboard focus per RFC-0023 §2.7.1.
Dispatches LNV_UI_EVENT_FOCUS_LOST on the previous focused node if it belongs to another viewport,
then restores the target viewport's cached focus (or its first focusable node).
@thread owner-thread
@ownership Borrows `ui`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION,
        or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_ui_active_viewport`

```c
LNV_API LnvViewportId lnv_ui_active_viewport(const LnvUi *ui);
```

Query the currently active viewport ID (returns LNV_VIEWPORT_MAIN on NULL or wrong thread).
@thread owner-thread
@ownership Read-only query.
@return Active LnvViewportId.
@stability experimental

#### `lnv_ui_semantic_root_for_viewport`

```c
LNV_API LnvSemanticId lnv_ui_semantic_root_for_viewport(const LnvUi *ui, LnvViewportId viewport);
```

Query the semantic tree root ID for `viewport` (returns `{0}` for unknown viewport or wrong thread).
@thread owner-thread
@ownership Read-only query.
@return Semantic root id for `viewport`, or `{0}`.
@stability experimental

#### `lnv_ui_semantic_viewport`

```c
LNV_API LnvViewportId lnv_ui_semantic_viewport(const LnvUi *ui, LnvSemanticId id);
```

Query the owning viewport ID of semantic node `id` (returns LNV_VIEWPORT_MAIN if unknown).
@thread owner-thread
@ownership Read-only query.
@return Owning LnvViewportId.
@stability experimental

#### `lnv_ui_set_semantic_observer_v2`

```c
LNV_API LnvResult lnv_ui_set_semantic_observer_v2(LnvUi *ui, LnvSemanticObserverV2Fn fn, void *user);
```

Register or clear (`fn == NULL`) a viewport-aware semantic observer (RFC-0023 §2.7.1).
Replaces any previously registered observer (v1 or v2).
@thread owner-thread
@ownership Borrows `user` until replaced or `ui` is destroyed.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
@stability experimental

### Data Binding & Standard Observable Store (RFC-0011 §9)

#### `lnv_store_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_store_create(LnvContext *ctx, const LnvStoreDesc *desc, LnvStore **out_store);
```

Create a standard path-based observable key-value store (RFC-0011 §9).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@ownership Caller owns `*out_store` and must destroy it with `lnv_store_destroy`.
@thread owner-thread
@stability stable

#### `lnv_store_destroy`

```c
LNV_API void lnv_store_destroy(LnvStore *store);
```

Destroy a store created by `lnv_store_create` (RFC-0011 §9). NULL is a no-op.
@return None.
@ownership Releases all stored values and subscriptions owned by `store`.
@thread owner-thread
@stability stable

#### `lnv_store_model`

```c
LNV_API LnvModel *lnv_store_model(LnvStore *store);
```

Return the embedded `LnvModel` interface pointer for `store` (RFC-0011 §9).
@return Borrowed `LnvModel *` valid until `lnv_store_destroy(store)`, or NULL if `store` is NULL.
@ownership Borrowed pointer owned by `store`.
@thread owner-thread
@stability stable

#### `lnv_store_set`

```c
LNV_API LnvResult lnv_store_set(LnvStore *store, const char *path, const LnvValue *value);
```

Store a deep copy of `value` at dot-separated `path` and notify matching/prefix subscribers (RFC-0011 §9).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@ownership Copies `value` into `store`; caller retains ownership of input buffers.
@thread owner-thread
@stability stable

#### `lnv_store_get`

```c
LNV_API LnvResult lnv_store_get(const LnvStore *store, const char *path, LnvValue *out_value);
```

Read the value stored at `path` (RFC-0011 §9).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, or LNV_ERR_WRONG_THREAD.
@ownership Returned views (strings, brush stops, tracks) are borrowed and valid until the next `lnv_store_set` or destroy.
@thread owner-thread
@stability stable

#### `lnv_store_set_bool`

```c
LNV_INLINE LnvResult lnv_store_set_bool(LnvStore *store, const char *path, bool v)
;
```

lnv_store_set of a bool. @thread owner-thread @ownership Borrows `path`. @return As lnv_store_set. @stability stable

#### `lnv_store_set_int`

```c
LNV_INLINE LnvResult lnv_store_set_int(LnvStore *store, const char *path, int32_t v)
;
```

lnv_store_set of an integer. @thread owner-thread @ownership Borrows `path`. @return As lnv_store_set. @stability stable

#### `lnv_store_set_float`

```c
LNV_INLINE LnvResult lnv_store_set_float(LnvStore *store, const char *path, float v)
;
```

lnv_store_set of a number. @thread owner-thread @ownership Borrows `path`. @return As lnv_store_set. @stability stable

#### `lnv_store_set_string`

```c
LNV_INLINE LnvResult lnv_store_set_string(LnvStore *store, const char *path, const char *utf8)
;
```

lnv_store_set of a text; NULL is "". @thread owner-thread @ownership Copies `utf8`. @return As lnv_store_set. @stability stable

#### `lnv_node_bind`

```c
LNV_API LnvResult lnv_node_bind(LnvUi *ui, LnvNode node, LnvPropId prop, const LnvBindingDesc *desc,
                                LnvSubscription *out_sub);
```

Bind `prop` on `node` to `desc->model` at `desc->path` (RFC-0011 §9).
Pulls the initial value immediately; subsequent model changes batch until the next `lnv_ui_update`.
Cancel with `lnv_ui_unsubscribe` or `lnv_node_clear`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION, LNV_ERR_LIMIT_EXCEEDED,
        LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@ownership `desc->model` is borrowed and must outlive the binding; optional `*out_sub` receives the subscription handle.
@thread owner-thread
@stability stable

### Same-Surface Overlay Popups (RFC-0011 §10)

#### `lnv_ui_open_popup`

```c
LNV_API LnvResult lnv_ui_open_popup(LnvUi *ui, const LnvPopupDesc *desc);
```

Open a detached node in the same-surface overlay layer above the root tree (RFC-0011 §10).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION, LNV_ERR_OUT_OF_MEMORY,
        or LNV_ERR_WRONG_THREAD.
@ownership `desc->content` must be a valid detached non-root node; remains owned by `ui` and is detached on close.
@thread owner-thread
@stability stable

#### `lnv_ui_close_popup`

```c
LNV_API void lnv_ui_close_popup(LnvUi *ui, LnvNode content);
```

Close an open popup by its `content` node, detaching it (not destroying it) and emitting `LNV_UI_EVENT_POPUP_CLOSED` (RFC-0011 §10).
Closing a node that is not currently an open popup is a no-op.
@return None.
@ownership `content` remains alive and detached; caller may reuse or destroy it.
@thread owner-thread
@stability stable

### Derived Semantics Tree (RFC-0011 §11)

#### `lnv_ui_semantics`

```c
LNV_API LnvResult lnv_ui_semantics(const LnvUi *ui, LnvNode node, LnvSemantics *out);
```

Query derived accessibility/testing semantics for `node` (RFC-0011 §11).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@ownership Returned string pointers in `*out` are borrowed and valid until the next `lnv_ui_semantics` or
           `lnv_ui_semantic_info` call on the same widget, or the next `lnv_ui_update` or node mutation.
@thread owner-thread
@stability stable

#### `lnv_ui_semantic_children`

```c
LNV_API uint32_t lnv_ui_semantic_children(const LnvUi *ui, LnvNode node, LnvNode *out, uint32_t max);
```

Enumerate semantic children of `node`, skipping unnamed `LNV_ROLE_GENERIC` containers by hoisting their children (RFC-0011 §11).
Passing `out == NULL` or `max == 0` returns the total count without writing.
@return Total number of semantic children (may exceed `max`).
@ownership Writes up to `max` node handles into caller-owned `out`.
@thread owner-thread
@stability stable

#### `lnv_ui_semantic_action`

```c
LNV_API LnvResult lnv_ui_semantic_action(LnvUi *ui, LnvNode node, uint32_t action, const LnvValue *arg);
```

Invoke a semantic action (`LNV_SEM_ACTION_*`) on `node` (RFC-0011 §11).
@return What lnv_ui_semantic_action_ex returns for `node` itself.
@ownership Borrows optional `arg` (required for `LNV_SEM_ACTION_SET_VALUE`) for the duration of the call.
@thread owner-thread
@stability stable

#### `lnv_ui_semantic_root`

```c
LNV_API LnvSemanticId lnv_ui_semantic_root(const LnvUi *ui);
```

Return the root semantic ID of `ui` (invalid `{0}` if `ui` is NULL or has no root; RFC-0017 §2.3).
@return Root semantic ID, or `{ {0}, 0, 0 }` on error.
@ownership Pure query.
@thread owner-thread
@stability stable

#### `lnv_ui_semantic_info`

```c
LNV_API LnvResult lnv_ui_semantic_info(const LnvUi *ui, LnvSemanticId id, LnvSemanticInfo *out_info);
```

Query full semantic metadata for `id` (real node or widget-owned virtual child; RFC-0017 §2.3).
Caller must set `out_info->size = sizeof(LnvSemanticInfo)` (e.g. via `lnv_semantic_info_init()`).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_NOT_FOUND (unknown virtual sub_id),
        or LNV_ERR_WRONG_THREAD.
@ownership Borrowed strings inside `out_info->base` remain valid until the next `lnv_ui_semantic_info` or
           `lnv_ui_semantics` call on the same widget (including its virtual children), or the next mutation of `ui`;
           copy them before querying another item.
@thread owner-thread
@stability stable

#### `lnv_ui_semantic_parent`

```c
LNV_API LnvSemanticId lnv_ui_semantic_parent(const LnvUi *ui, LnvSemanticId id);
```

Return the semantic parent of `id`, skipping unnamed `LNV_ROLE_GENERIC` ancestors (RFC-0017 §2.3).
For a virtual child `{owner, sub_id}`, returns `{owner, 0}` (or the nearest non-transparent ancestor).
@return Parent semantic ID, or `{ {0}, 0, 0 }` for root or invalid/stale IDs.
@ownership Pure query.
@thread owner-thread
@stability stable

#### `lnv_ui_semantic_children_ex`

```c
LNV_API uint32_t lnv_ui_semantic_children_ex(const LnvUi *ui, LnvSemanticId id,
                                             LnvSemanticId *out, uint32_t max);
```

Enumerate semantic children of `id` (both real non-transparent child nodes and widget-declared
virtual children in deterministic navigation order; RFC-0017 §2.3).
Passing `out == NULL` or `max == 0` returns the total child count without writing.
@return Total semantic child count (may exceed `max`; 0 on error or invalid ID).
@ownership Writes up to `max` semantic IDs into caller-owned `out`.
@thread owner-thread
@stability stable

#### `lnv_ui_semantic_focused`

```c
LNV_API LnvSemanticId lnv_ui_semantic_focused(const LnvUi *ui);
```

Return the currently focused semantic node (including virtual sub-focus such as a focused
TabView tab header or SplitView splitter), or `{ {0}, 0, 0 }` if nothing is focused (RFC-0017 §2.3).
@return Focused semantic ID, or `{ {0}, 0, 0 }`.
@ownership Pure query.
@thread owner-thread
@stability stable

#### `lnv_ui_semantic_hit_test`

```c
LNV_API LnvSemanticId lnv_ui_semantic_hit_test(const LnvUi *ui, LnvVec2 point_dip);
```

Hit-test the semantic tree at window DIP coordinates `point_dip` (top-most open popup first,
then root tree; resolves virtual children and walks up past unnamed GENERIC containers; RFC-0017 §2.3).
@return Hit semantic ID, or `{ {0}, 0, 0 }` if outside window/root.
@ownership Pure query.
@thread owner-thread
@stability stable

#### `lnv_ui_semantic_action_ex`

```c
LNV_API LnvResult lnv_ui_semantic_action_ex(LnvUi *ui, LnvSemanticId id, uint32_t action, const LnvValue *arg);
```

Invoke a single semantic action bit (`LNV_SEM_ACTION_*`) on `id` (real node or virtual child; RFC-0017 §2.3).
Disabled or hidden targets return LNV_ERR_PRECONDITION; unsupported action bits return LNV_ERR_UNSUPPORTED.
An action that was carried out returns LNV_OK although a handler of the application then destroyed `id`, as the
click on a button that closes its dialog does.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE (`id` is gone, or the application destroyed it before the
        action was done; for an item of a list, a tree or a table also if it destroyed that view in something that this
        called), LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION (also during layout/draw), LNV_ERR_UNSUPPORTED,
        LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@ownership Borrows optional `arg` for the duration of the call.
@thread owner-thread
@stability stable

#### `lnv_ui_set_semantic_observer`

```c
LNV_API LnvResult lnv_ui_set_semantic_observer(LnvUi *ui, LnvSemanticObserverFn fn, void *user);
```

Register or clear the semantic change observer for `ui` (RFC-0017 §3.2).
Passing `fn == NULL` disables delta tracking (zero allocation and zero tracking overhead).
Replacing an existing observer overwrites it; at most one observer is attached per `LnvUi`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
@ownership Borrows `user` until cleared or `lnv_ui_destroy`.
@thread owner-thread
@stability stable

#### `lnv_ui_semantic_announce`

```c
LNV_API LnvResult lnv_ui_semantic_announce(LnvUi *ui, LnvSemanticId source,
                                           LnvLiveRegion politeness, const char *utf8_text);
```

Queue a transient live-region announcement (valid UTF-8, <= LNV_UI_MAX_ANNOUNCE_BYTES; RFC-0017 §3.2).
No-op if no semantic observer is registered or `politeness == LNV_LIVE_OFF`. One that comes from the same `source` before the next
update takes the place of the first, which is not heard then: two sentences need two sources, or two updates.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@ownership Copies `utf8_text` into internal frame scratch buffer until delivered at end of `lnv_ui_update`.
@thread owner-thread
@stability stable

#### `lnv_ui_semantic_text_unit_range`

```c
LNV_API LnvResult lnv_ui_semantic_text_unit_range(const LnvUi *ui, LnvSemanticId id,
                                                  uint32_t unit, uint32_t byte_offset,
                                                  uint32_t *out_start_byte, uint32_t *out_end_byte);
```

Query the visual line (`unit == 0`) or logical paragraph (`unit == 1`) UTF-8 byte range
`[out_start_byte, out_end_byte)` around `byte_offset` on semantic node `id` (RFC-0023 §4.2).
Password fields (`LNV_SEM_FLAG_IS_PASSWORD`) always return `[0, total_len)`.
@thread ui-thread
@ownership Borrows `ui`; writes `*out_start_byte` and `*out_end_byte`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_ui_semantic_text_rects`

```c
LNV_API LnvResult lnv_ui_semantic_text_rects(const LnvUi *ui, LnvSemanticId id,
                                             uint32_t start_byte, uint32_t end_byte,
                                             LnvRect *out_rects, uint32_t max_rects,
                                             uint32_t *out_total);
```

Query visible line bounding rectangles (window DIP) for UTF-8 byte range `[start_byte, end_byte)`
on semantic node `id` (RFC-0023 §4.2). Writes total count to `*out_total`.
Password fields emit at most 1 whole-control content rect (or 0 if degenerate/invisible).
@thread ui-thread
@ownership Borrows `ui`; writes up to `max_rects` entries to caller-owned `out_rects` and `*out_total`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_ui_semantic_text_hit_test`

```c
LNV_API LnvResult lnv_ui_semantic_text_hit_test(const LnvUi *ui, LnvSemanticId id,
                                                LnvVec2 point_dip, uint32_t *out_byte_offset);
```

Hit-test window DIP point `point_dip` to the nearest UTF-8 code-point boundary byte offset
on semantic node `id` (RFC-0023 §4.2). Password fields always return `0` when inside bounds.
@thread ui-thread
@ownership Borrows `ui`; writes `*out_byte_offset`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@stability experimental

### Built-in UI String Override Table (RFC-0023 §8.3)

#### `LnvUiStringId`

```c
typedef uint32_t LnvUiStringId;
```

```c
#define LNV_UI_STR_CUT            0u /* "Cut"        — TextField / TextArea context menu & command */
#define LNV_UI_STR_COPY           1u /* "Copy"       — TextField / TextArea / RichText context menu & command */
#define LNV_UI_STR_PASTE          2u /* "Paste"      — TextField / TextArea context menu & command */
#define LNV_UI_STR_SELECT_ALL     3u /* "Select All" — TextField / TextArea context menu & command */
#define LNV_UI_STR_COMBO_EMPTY    4u /* "No items"   — ComboBox empty dropdown placeholder */
#define LNV_UI_STR_TOAST_DISMISS  5u /* "Dismiss"    — Toast dismiss button label & accessible name */
#define LNV_UI_STR_SPIN_INCREMENT 6u /* "Increment"  — SpinBox increment button accessible name */
#define LNV_UI_STR_SPIN_DECREMENT 7u /* "Decrement"  — SpinBox decrement button accessible name */
```

```c
#define LNV_UI_STR_DRAG_MOVED     8u /* "Moved to {0} of {1}" — rows of a list: where the first of them is now, how many there are */
#define LNV_UI_STR_DRAG_DROPPED   9u /* "Dropped {0} items" */
#define LNV_UI_STR_DRAG_REFUSED  10u /* "Cannot drop here" */
#define LNV_UI_STR_DRAG_CANCELLED 11u /* "Drag cancelled" */
```

Told to users of a screen reader when something has been dragged, or moved with the keyboard (RFC-0040 §8.3)

```c
#define LNV_UI_STR_TODAY         12u /* "Today"      — behind the date of today */
#define LNV_UI_STR_PREVIOUS      13u /* "Previous"   — the button that goes back by a month, a year or 12 years */
#define LNV_UI_STR_NEXT          14u /* "Next"       — the one that goes forward */
```

Calendar (RFC-0041): only for screen readers

```c
#define LNV_UI_STR_SATURATION    15u /* "Saturation" — the plane, from left to right */
#define LNV_UI_STR_BRIGHTNESS    16u /* "Brightness" — the plane, from the bottom to the top */
#define LNV_UI_STR_HUE           17u /* "Hue"        — the first bar */
#define LNV_UI_STR_OPACITY       18u /* "Opacity"    — the second bar */
#define LNV_UI_STR_HEX_COLOR     19u /* "Hex color"  — the text field */
```

ColorPicker (RFC-0041): only for screen readers

```c
#define LNV_UI_STR_TIME          20u /* "Time"       — the time field in the popup */
```

DateTimePicker (RFC-0041): only for screen readers

```c
#define LNV_UI_STR_TAB_MODIFIED  21u /* "modified"   — dirty / unsaved tab state */
#define LNV_UI_STR_TAB_PINNED    22u /* "pinned"     — pinned tab state */
```

Document tabs (RFC-0028 §8.1): appended to accessible description

```c
#define LNV_UI_STR_TAB_POSITION  23u /* "{0} of {1}" — its place in the list, how many there are */
```

Told to users of a screen reader behind the title when Ctrl+Tab goes to another tab (RFC-0028 §8.4)

```c
#define LNV_UI_STR_VIEW_TURNS    24u /* "The arrow keys turn it" — `controller` is orbit */
#define LNV_UI_STR_VIEW_MOVES    25u /* "The arrow keys move it" — panZoom */
```

Viewport3D (RFC-0024 §5.6): its description for a screen reader, if it has no other

```c
#define LNV_UI_STR_MOVE_UP       26u /* "Move up"    — one place towards the first row */
#define LNV_UI_STR_MOVE_DOWN     27u /* "Move down"  — one place towards the last row */
#define LNV_UI_STR_EXPAND        28u /* "Expand" */
#define LNV_UI_STR_COLLAPSE      29u /* "Collapse" */
```

What can be done with a row or a thing that opens, where the system has no words of its own for it (RFC-0059 §5.3)

```c
#define LNV_UI_STR_TOOLBAR_MORE   30u /* "More toolbar items"   — ToolBar overflow button accessible name */
#define LNV_UI_STR_PALETTE_PROMPT 31u /* "Type a command..."    — CommandPalette search input placeholder */
#define LNV_UI_STR_PALETTE_EMPTY  32u /* "No matching commands" — CommandPalette empty state text & live announcement */
#define LNV_UI_STR_PALETTE_COUNT  33u /* "Results: {0}"         — CommandPalette live announcement of result count */
#define LNV_UI_STR_PALETTE_SEARCH 34u /* "Searching..."         — CommandPalette async provider searching status */
```

ToolBar & CommandPalette built-in strings (KI-353)

```c
#define LNV_UI_STR_LINK          35u /* "Link" */
#define LNV_UI_STR_TAB           36u /* "Tab"        — one of several pages; not the key */
```

What something is, where the system does not say it itself (Android; RFC-0059 §5.3)

```c
#define LNV_UI_STR_SORTED_UP     37u /* "Sorted ascending" */
#define LNV_UI_STR_SORTED_DOWN   38u /* "Sorted descending" */
```

The rows of a TableView are in the order of this column

```c
#define LNV_UI_STR_PARTLY_CHECKED 39u /* "Partly checked" */
```

A CheckBox with LNV_PROP_INDETERMINATE, where the system only knows yes and no (Android, iOS)

```c
#define LNV_UI_STR_MAX_ENTRY_BYTES 1024u
#define LNV_UI_STR_MAX_ENTRIES     256u
#define LNV_UI_STR_MAX_TOTAL_BYTES 65536u
```

#### `LnvUiStringEntry`

```c
typedef struct LnvUiStringEntry {
    LnvUiStringId id;
    const char *utf8;   /* valid NUL-terminated UTF-8 string */
} LnvUiStringEntry;
```

#### `lnv_ui_set_string_overrides`

```c
LNV_API LnvResult lnv_ui_set_string_overrides(LnvUi *ui,
                                              const LnvUiStringEntry *entries, uint32_t count);
```

Replace the UI's built-in string override table with a validated deep copy of `entries[0..count-1]`.
Unspecified IDs fall back to built-in English; unknown future IDs are ignored.
Duplicate known IDs in the same call return LNV_ERR_INVALID_ARGUMENT.
Passing `(ui, NULL, 0)` clears all overrides. Marks affected widgets dirty for layout and semantics.
On validation or allocation failure, the previous override table remains intact.
@thread ui-thread
@ownership Copies all UTF-8 strings into ui-owned storage; caller may free entries immediately.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY,
        LNV_ERR_PRECONDITION (layout/draw), or LNV_ERR_WRONG_THREAD.
@stability experimental

### Phase 3 Extended Widgets: LnvListModel, ListView & SplitView (RFC-0014)

```c
#define LNV_LIST_NO_INDEX UINT32_MAX
#define LNV_LIST_MAX_ITEMS 10000000u  /* 10M hard safety cap */
```

#### `LnvListModel`

```c
typedef struct LnvListModel LnvListModel;
```

#### `LnvListChangeKind`

```c
typedef uint32_t LnvListChangeKind;
```

```c
#define LNV_LIST_CHANGE_RESET 0u      /* whole model replaced/sorted/filtered; index/count/to_index ignored */
#define LNV_LIST_CHANGE_INSERT 1u     /* [index, index + count) inserted */
#define LNV_LIST_CHANGE_REMOVE 2u     /* [index, index + count) removed */
#define LNV_LIST_CHANGE_MOVE 3u       /* [index, index + count) moved to to_index (post-remove coordinates) */
#define LNV_LIST_CHANGE_UPDATE 4u     /* [index, index + count) mutated in place; count and keys unchanged */
```

#### `LnvListChange`

```c
typedef struct LnvListChange {
    LnvListChangeKind kind;
    uint32_t index;
    uint32_t count;
    uint32_t to_index;                /* MOVE only; 0 for other kinds */
} LnvListChange;
```

#### `LnvListModelChangedFn`

```c
typedef void (*LnvListModelChangedFn)(void *user, const LnvListChange *change);
```

#### `LnvListModelVtbl`

```c
typedef struct LnvListModelVtbl {
    uint32_t size;
    uint32_t (*count)(const LnvListModel *model);
    uint64_t (*item_key)(const LnvListModel *model, uint32_t index);        /* optional: NULL -> (uint64_t)index + 1u */
    uint32_t (*item_view_type)(const LnvListModel *model, uint32_t index);  /* optional: NULL -> 0u */
    uint32_t (*index_of_key)(const LnvListModel *model, uint64_t key);      /* optional: NULL -> RESET clears selection */
    LnvResult (*subscribe)(LnvListModel *model, LnvListModelChangedFn fn, void *user, uint64_t *out_token);
    void (*unsubscribe)(LnvListModel *model, uint64_t token);
} LnvListModelVtbl;
```

What a view (`ListView`, `TableView`, `ComboBox`) asks its model, at any time on the thread of the UI, also during layout.
Query callbacks (`count`, `item_key`, `item_view_type`, `index_of_key`) must not mutate the model or emit change
notifications; defer model changes to an event handler or the next update.
`subscribe`: call `fn` when something has really changed, once for each change. A model that calls it each time it is asked
makes the view ask again, and the UI is drawn for ever.
@stability stable

#### `lnv_list_model_vtbl_default`

```c
LNV_INLINE LnvListModelVtbl lnv_list_model_vtbl_default(void)
;
```

@thread any-thread @ownership None. @return A zeroed LnvListModelVtbl with `size` set. @stability experimental

#### `LnvListModel`

```c
struct LnvListModel {
    const LnvListModelVtbl *vtbl;     /* embed as the first member of your list model */
};
```

#### `LnvListSelectionEventArgs`

```c
typedef struct LnvListSelectionEventArgs {
    uint32_t primary_index;           /* anchor/focused selected index, or LNV_LIST_NO_INDEX */
    uint32_t selected_count;
} LnvListSelectionEventArgs;
```

#### `LnvListItemEventArgs`

```c
typedef struct LnvListItemEventArgs {
    uint32_t index;
    uint64_t key;
} LnvListItemEventArgs;
```

#### `LnvSplitResizeEventArgs`

```c
typedef struct LnvSplitResizeEventArgs {
    uint32_t splitter_index;          /* 0 = between pane 0 and pane 1 */
    float before_size;                /* DIP of pane before splitter */
    float after_size;                 /* DIP of pane after splitter */
} LnvSplitResizeEventArgs;
```

#### `LnvListViewDelegate`

```c
typedef struct LnvListViewDelegate {
    uint32_t size;
    LnvResult (*create_item)(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out_node);
    void (*bind_item)(LnvUi *ui, LnvNode item_node, const LnvListModel *model, uint32_t index, void *user);
    void (*unbind_item)(LnvUi *ui, LnvNode item_node, void *user);          /* optional */
    void *user;
    /* The header of the group that row `index` is in, or LNV_LIST_NO_INDEX; of a header, itself. Rows above `index` only (RFC-0050 §3). */
    uint32_t (*header_of)(const LnvListModel *model, uint32_t index, void *user);   /* optional; at the end */
} LnvListViewDelegate;
```

Item factory and binding delegate for `ListView` (RFC-0014 §3.2).

Ownership & lifetime rules:
- `create_item` (required): allocates and returns a detached subtree root in `*out_node` for `view_type`.
  Ownership transfers to the `ListView`, which attaches, recycles, and eventually destroys the node.
  Must not fail silently; return a non-OK `LnvResult` on error without setting `*out_node`. For
  LNV_ERR_OUT_OF_MEMORY lnv_ui_update returns it, and the next one asks for the item again; after any other error
  the row stays empty until the view is laid out for another reason.
- `bind_item` (required): binds `model` row `index` into `item_node`. The `ListView` retains ownership of
  `item_node`; `bind_item` must not destroy or reparent `item_node`, and must not mutate the model or emit model
  change notifications (defer model changes to an event handler or the next update).
- `unbind_item` (optional): called before `item_node` is detached into the recycle pool or destroyed so the
  application can detach bindings or release row-attached resources. Must not destroy or reparent `item_node`,
  mutate the model, or emit model change notifications.
- `user`: opaque caller context passed to all callbacks; must outlive the delegate registration.

#### `lnv_list_view_delegate_default`

```c
LNV_INLINE LnvListViewDelegate lnv_list_view_delegate_default(void)
;
```

#### `LnvListScrollAlign`

```c
typedef uint32_t LnvListScrollAlign;
```

```c
#define LNV_LIST_SCROLL_NEAREST 0u
#define LNV_LIST_SCROLL_START 1u
#define LNV_LIST_SCROLL_CENTER 2u
#define LNV_LIST_SCROLL_END 3u
```

#### `lnv_list_view_set_model`

```c
LNV_API LnvResult lnv_list_view_set_model(LnvUi *ui, LnvNode list_view, LnvListModel *model);
```

Attach or clear the borrowed data model of `list_view` (passing NULL detaches and recycles realized items, RFC-0014 §3).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE (also if the application destroyed `list_view` in
        something that this called), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD, or LNV_ERR_PRECONDITION (called
        while the same `list_view` gives its rows to the delegate or takes in a change of its model, or during
        layout/draw).
@ownership Borrows `model`; caller must keep `model` alive until detached or `list_view` is destroyed.
@thread owner-thread
@stability stable

#### `lnv_list_view_set_delegate`

```c
LNV_API LnvResult lnv_list_view_set_delegate(LnvUi *ui, LnvNode list_view, const LnvListViewDelegate *delegate);
```

Set or clear the item factory/binder delegate of `list_view` (passing NULL destroys pooled items, RFC-0014 §3).
Each row's root node always fills the full row extent; to align content to one side, wrap it inside a `Row` or `Stack`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE (also if the application destroyed `list_view` in
        something that this called), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD, or LNV_ERR_PRECONDITION (called
        while the same `list_view` gives its rows to the delegate or takes in a change of its model, or during
        layout/draw).
@ownership Copies `*delegate`; `delegate->user` is borrowed until replaced or `list_view` is destroyed.
@thread owner-thread
@stability stable

#### `lnv_list_view_scroll_to_index`

```c
LNV_API LnvResult lnv_list_view_scroll_to_index(LnvUi *ui, LnvNode list_view, uint32_t index,
                                                LnvListScrollAlign align, bool animate);
```

Scroll `list_view` so row `index` is aligned per `align` (RFC-0014 §3).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE (also if the application destroyed `list_view` in
        something that this called), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@ownership Updates `scrollOffset` directly or via UI clock animation when `animate` is true.
@thread owner-thread
@stability stable

#### `lnv_list_view_set_selection`

```c
LNV_API LnvResult lnv_list_view_set_selection(LnvUi *ui, LnvNode list_view,
                                              const uint32_t *indices, uint32_t count);
```

Replace the selection set of `list_view` (RFC-0014 §3).
In `single` mode, `count > 1` returns LNV_ERR_INVALID_ARGUMENT; in `none` mode, `count > 0` returns LNV_ERR_PRECONDITION.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_STALE_HANDLE (also if the application
        destroyed `list_view` in something that this called), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@ownership Copies indices into internal range-compressed storage.
@thread owner-thread
@stability stable

#### `lnv_list_view_clear_selection`

```c
LNV_API LnvResult lnv_list_view_clear_selection(LnvUi *ui, LnvNode list_view);
```

Clear all selected indices on `list_view` (RFC-0014 §3).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE (also if the application destroyed `list_view` in
        something that this called), or LNV_ERR_WRONG_THREAD.
@ownership Mutates internal selection state in place.
@thread owner-thread
@stability stable

#### `lnv_list_view_is_selected`

```c
LNV_API bool lnv_list_view_is_selected(const LnvUi *ui, LnvNode list_view, uint32_t index);
```

Return whether row `index` is currently selected in `list_view` (RFC-0014 §3).
@return true if selected, false otherwise.
@ownership Pure query.
@thread owner-thread
@stability stable

#### `lnv_list_view_selected_count`

```c
LNV_API uint32_t lnv_list_view_selected_count(const LnvUi *ui, LnvNode list_view);
```

Return total number of selected indices in `list_view` (RFC-0014 §3).
@return Selected row count (0 if invalid or none).
@ownership Pure query.
@thread owner-thread
@stability stable

#### `lnv_list_view_selected_indices`

```c
LNV_API uint32_t lnv_list_view_selected_indices(const LnvUi *ui, LnvNode list_view,
                                                uint32_t *out_indices, uint32_t max);
```

Copy up to `max` selected indices (ascending) into `out_indices`; passing `out_indices == NULL`
or `max == 0` queries the total count (RFC-0014 §3).
@return Total number of selected indices (may exceed `max`).
@ownership Writes into caller-owned `out_indices`.
@thread owner-thread
@stability stable

#### `lnv_list_view_focused_index`

```c
LNV_API uint32_t lnv_list_view_focused_index(const LnvUi *ui, LnvNode list_view);
```

Return current keyboard-focused row index in `list_view`, or LNV_LIST_NO_INDEX if none (RFC-0014 §3).
@return Focused row index or LNV_LIST_NO_INDEX.
@ownership Pure query.
@thread owner-thread
@stability stable

### Phase 3 Extended Widgets: Menu, Dialog, TabView (RFC-0014 §5-§7)

#### `lnv_menu_open`

```c
LNV_API LnvResult lnv_menu_open(LnvUi *ui, LnvNode menu, LnvNode anchor,
                                LnvPopupPlacement placement, LnvVec2 offset);
```

Open a detached `Menu` node anchored to `anchor` using the UI overlay layer (LNV_POPUP_LIGHT_DISMISS).
Saves the current focus node and restores it when the menu chain closes (RFC-0014 §5.3).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not Menu or already attached), LNV_ERR_STALE_HANDLE,
        LNV_ERR_PRECONDITION (already open), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@ownership `menu` remains owned by `ui` and is detached (not destroyed) on close.
@thread owner-thread
@stability stable

#### `lnv_menu_open_context`

```c
LNV_API LnvResult lnv_menu_open_context(LnvUi *ui, LnvNode menu, LnvNode anchor, LnvVec2 viewport_point);
```

Open a detached `Menu` node as a context menu at `viewport_point` (DIP), inheriting theme/font/RTL
from `anchor` (or root when `anchor` is `{0}`) (RFC-0014 §5.3).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION,
        LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@ownership `menu` remains owned by `ui` and is detached (not destroyed) on close.
@thread owner-thread
@stability stable

#### `lnv_menu_close`

```c
LNV_API void lnv_menu_close(LnvUi *ui, LnvNode menu);
```

Close an open `Menu` and any open descendant submenus. No-op if not currently open (RFC-0014 §5.3).
@return None.
@ownership Detaches open menu nodes; does not destroy them.
@thread owner-thread
@stability stable

```c
#define LNV_DIALOG_RESULT_NONE   0
#define LNV_DIALOG_RESULT_ACCEPT 1
#define LNV_DIALOG_RESULT_CANCEL 2
```

#### `LnvDialogCloseEventArgs`

```c
typedef struct LnvDialogCloseEventArgs {
    int32_t result;             /* LNV_DIALOG_RESULT_* or application-defined int32 */
    LnvPopupCloseReason reason; /* PROGRAM / OUTSIDE / ESCAPE */
} LnvDialogCloseEventArgs;
```

#### `lnv_dialog_open`

```c
LNV_API LnvResult lnv_dialog_open(LnvUi *ui, LnvNode dialog, LnvNode anchor);
```

Open a detached `Dialog` node centered in the viewport via the UI overlay layer (RFC-0014 §6.2).
Inherits theme/font/RTL from `anchor` (or root when `anchor` is `{0}`). Moves focus into the
dialog (first focusable descendant, or the dialog itself) and saves previous focus for restoration.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not Dialog or attached), LNV_ERR_STALE_HANDLE,
        LNV_ERR_PRECONDITION (already open), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@ownership `dialog` remains owned by `ui` and is detached (not destroyed) on close.
@thread owner-thread
@stability stable

#### `lnv_dialog_close`

```c
LNV_API void lnv_dialog_close(LnvUi *ui, LnvNode dialog, int32_t result);
```

Programmatically close an open `Dialog` with `result`, emitting `onClose` (reason = PROGRAM)
and restoring focus to the node focused before `lnv_dialog_open` (if still valid and visible).
No-op if `dialog` is not open (RFC-0014 §6.2).
@return None.
@ownership Detaches `dialog`; does not destroy it.
@thread owner-thread
@stability stable

#### `lnv_dialog_is_open`

```c
LNV_API bool lnv_dialog_is_open(const LnvUi *ui, LnvNode dialog);
```

Return whether `dialog` is currently open in the overlay layer (RFC-0014 §6.2).
@return true if open, false otherwise.
@ownership Pure query.
@thread owner-thread
@stability stable

#### `LnvTabChangeEventArgs`

```c
typedef struct LnvTabChangeEventArgs {
    int32_t old_index;
    int32_t new_index;
} LnvTabChangeEventArgs;
```

args of onTabChange: emitted when the viewed page or its index changes, including when pages
 move/insert/remove around the same page or when removing the viewed page brings the next page
 into the same index (`old_index == new_index`). Note: `LNV_PROP_SELECTED_INDEX` on TabView is
 the application's requested index; when that page is disabled (`LNV_PROP_TAB_VIEW_DISABLED`),
 the nearest enabled page is displayed without changing `selectedIndex` or emitting onTabChange,
 and re-enabling that page brings it back into view.

#### `LnvTabCloseEventArgs`

```c
typedef struct LnvTabCloseEventArgs {
    int32_t index;
    LnvNode page;
} LnvTabCloseEventArgs;
```

### VideoView Widget (RFC-0019 §6.2; zero dependency on Lunivect::Media; @stability experimental)

```c
#define LNV_VIDEO_VIEW_MAX_SUBTITLE_CUES 8u
#define LNV_VIDEO_VIEW_MAX_SUBTITLE_CUE_BYTES 4096u
#define LNV_VIDEO_VIEW_MAX_SUBTITLE_SPANS 64u
```

```c
#define LNV_VIDEO_SUB_STYLE_BOLD      (1u << 0)
#define LNV_VIDEO_SUB_STYLE_ITALIC    (1u << 1)
#define LNV_VIDEO_SUB_STYLE_UNDERLINE (1u << 2)
#define LNV_VIDEO_SUB_STYLE_COLOR     (1u << 3)
```

#### `LnvVideoSubtitleSpan`

```c
typedef struct LnvVideoSubtitleSpan {
    uint32_t  byte_offset;
    uint32_t  byte_len;
    uint32_t  style_flags; /* LNV_VIDEO_SUB_STYLE_* */
    LnvColor8 color;
} LnvVideoSubtitleSpan;
```

#### `LnvVideoSubtitleCue`

```c
typedef struct LnvVideoSubtitleCue {
    const char                 *utf8;
    uint32_t                    utf8_size;
    const LnvVideoSubtitleSpan *spans;
    uint32_t                    span_count;
    uint32_t                    align;        /* 0=center, 1=start, 2=end */
    float                       line_percent; /* < 0 = default bottom */
} LnvVideoSubtitleCue;
```

#### `lnv_video_view_set_frame`

```c
LNV_API LnvResult lnv_video_view_set_frame(LnvUi *ui, LnvNode node,
                                           const LnvGpuYuvFrame *frame,
                                           uint32_t display_width, uint32_t display_height);
```

Bind the current Render2D YUV frame to a VideoView node (zero dependency on Lunivect::Media; RFC-0019 §6.2).
Pass `frame == NULL` to clear the video surface.
Only invalidates render (lnv_node_invalidate_render) unless `display_width`/`display_height` changed.
Safe against stale GPU handles: during draw, VideoView checks texture validity via lnv_gpu_texture_desc
and draws background only if stale, never poisoning LnvCanvas sticky error state.

@thread owner-thread
@ownership Copies descriptor struct; borrows `frame->planes` until next set_frame or clear.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not a VideoView), LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_video_view_set_subtitle`

```c
LNV_API LnvResult lnv_video_view_set_subtitle(LnvUi *ui, LnvNode node,
                                              const LnvVideoSubtitleCue *cues, uint32_t cue_count);
```

Update the active subtitle cues displayed over a VideoView node (copied into node cache; RFC-0019 §6.2).
Pass `cue_count == 0` (or `cues == NULL`) to clear subtitles.
If cues are byte-identical to the currently cached cues, returns LNV_OK with ZERO heap allocation
and ZERO text re-shaping.

@thread owner-thread
@ownership Copies UTF-8 text and style spans into the node's subtitle layout cache.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD,
        LNV_ERR_LIMIT_EXCEEDED (> 8 simultaneous cues or > 4 KiB per cue), or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

### AnimatedImage frame source interface (RFC-0049 §4, experimental)

#### `LnvUiFrame`

```c
typedef struct LnvUiFrame {
    const void *pixels;                    /* RGBA8, straight alpha, the whole picture; stays as it is until `next` gives another one */
    uint32_t row_pitch;                    /* bytes per row; 0 = width * 4 */
    int64_t duration_ns;                   /* how long this frame is shown */
    uint32_t dirty_x, dirty_y, dirty_width, dirty_height;   /* what differs from the frame before */
} LnvUiFrame;
```

#### `LnvUiFrames`

```c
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
```

#### `lnv_ui_frames_default`

```c
LNV_INLINE LnvUiFrames lnv_ui_frames_default(void)
;
```

@thread any-thread @ownership None. @return A zeroed LnvUiFrames with `size` set. @stability experimental

#### `lnv_animated_image_set_frames`

```c
LNV_API LnvResult lnv_animated_image_set_frames(LnvUi *ui, LnvNode node, const LnvUiFrames *frames);
```

Attach an animated frame source to an `AnimatedImage` node, or pass NULL to clear it.
Replaces any previous source (calling its `release` once). Fetches frame 0 immediately; if
`frames` is rejected or frame 0 fails, returns an error without calling `frames->release`, and the previous source stays.
The source that is there already (the same `user`; if that is NULL, the same `release`) starts again and is not released.

@thread ui-thread
@ownership Borrows `ui`; on `LNV_OK` takes ownership of `frames->user` until `release` is called.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD,
        LNV_ERR_LIMIT_EXCEEDED (exceeds `LNV_GPU_TEXTURE_SIZE_LIMIT`), LNV_ERR_OUT_OF_MEMORY,
        or the error returned by `frames->next` on frame 0.
@stability experimental

### ParticleView (T6-FX-08, RFC-0051 §3)

#### `lnv_particle_view_set`

```c
LNV_API LnvResult lnv_particle_view_set(LnvUi *ui, LnvNode node, LnvParticles *p, bool take);
```

Attach `p` to a `ParticleView` node so the view draws it and advances its time while visible (NULL detaches).
When `take` is true, the view owns `p` and destroys it when replaced or when the node is destroyed; on error
`p` remains owned by the caller. When `take` is false, `p` must outlive the attachment.
@thread ui-thread
@ownership Transfers ownership of `p` on LNV_OK when `take` is true; otherwise borrows `p`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD, or LNV_ERR_PRECONDITION.
@stability experimental

#### `lnv_particle_view_particles`

```c
LNV_API LnvParticles *lnv_particle_view_particles(const LnvUi *ui, LnvNode node);
```

Return the `LnvParticles` pool currently attached to a `ParticleView` node (or NULL if none or invalid).
@thread ui-thread
@ownership Borrowed from the view (or the caller if attached with `take = false`).
@return Attached `LnvParticles *` or NULL.
@stability experimental

#### `lnv_particle_view_burst`

```c
LNV_API LnvResult lnv_particle_view_burst(LnvUi *ui, LnvNode node, LnvVec2 at, uint32_t count);
```

Trigger `lnv_particles_burst` at `at` (view-local DIP) on the attached pool and wake the view to draw it.
Under reduced motion (without homes), schedules `onFinish` on the next update without drawing.
@thread ui-thread
@ownership Borrows `ui`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION, or LNV_ERR_WRONG_THREAD.
@stability experimental

### MirrorView (T6-FX-04b, RFC-0053 §4)

#### `lnv_mirror_view_set_source`

```c
LNV_API LnvResult lnv_mirror_view_set_source(LnvUi *ui, LnvNode node, LnvNode source);
```

What `node`, a `MirrorView`, shows: `source` with everything in it, as it looks at the moment, drawn once more in every frame. Without
a size of its own the view gets that of the source. Where the source lies, its `transform`, `opacity` and motion do not count; what is
in it is as it is there. Nothing is shown while the source is not visible, is in another window or has never been laid out, and after
it has been taken out of the UI or destroyed. A MirrorView in its own source is left out of the picture and needs a size: without
one it has none, also if it gets back to itself by way of others. In what a MirrorView shows others are drawn, but none in theirs.
@param source {0}: nothing.
@thread ui-thread
@ownership Borrows `ui`; both nodes stay with the UI.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION, or LNV_ERR_WRONG_THREAD.
@stability experimental

### GlassView (T6-FX-10, RFC-0054 §3)

#### `lnv_glass_view_set_glass`

```c
LNV_API LnvResult lnv_glass_view_set_glass(LnvUi *ui, LnvNode node, const LnvCanvasGlass *glass);
```

How the glass of `node`, a `GlassView`, bends and shines: rim, depth, light, shadow. For a group (`glassGroup`) it counts for all pieces
that have not been given numbers of their own. The colour comes from `background`, the blur from `backdropFilter` or the theme, and
how far pieces flow together from `glassMerge`: `shapes`, `filters`, `merge` and `tint` are not looked at. Small pieces are made thinner.
@param glass Copied; begin with lnv_canvas_glass_default(). NULL: that again.
@thread ui-thread
@ownership Borrows `ui` and, for the call, `glass`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION, or LNV_ERR_WRONG_THREAD.
@stability experimental

### Safe-Area, System-Gesture & Soft-Keyboard Insets (RFC-0025 §4.3)

#### `LnvSafeAreaMode`

```c
typedef uint32_t LnvSafeAreaMode;
```

```c
#define LNV_SAFE_AREA_AUTO   0u /* default: root background edge-to-edge, root children inset to safe area */
#define LNV_SAFE_AREA_MANUAL 1u /* manual: root children fill viewport; app queries insets */
```

#### `LnvUiSafeInsets`

```c
typedef struct LnvUiSafeInsets {
    uint32_t     size;        /* = sizeof(LnvUiSafeInsets) */
    LnvThickness safe;        /* DIP >= 0 */
    LnvThickness ime;         /* DIP >= 0 */
    LnvThickness gesture;     /* left/right/bottom system gesture margins (top = 0), DIP >= 0 */
    bool         ime_visible;
    uint8_t      _pad[3];
} LnvUiSafeInsets;
```

#### `lnv_ui_safe_insets_default`

```c
LNV_INLINE LnvUiSafeInsets lnv_ui_safe_insets_default(void)
;
```

#### `lnv_ui_set_safe_insets`

```c
LNV_API LnvResult lnv_ui_set_safe_insets(LnvUi *ui, const LnvUiSafeInsets *insets);
```

Push the latest safe-area, soft-keyboard, and system-gesture insets into `ui` (DIP; RFC-0025 §4.3).
Called by `LnvApp` on `LNV_EVENT_INSETS_CHANGED` or by embedded hosts.
@thread owner-thread
@ownership Borrows `ui` and `insets`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_ui_get_safe_insets`

```c
LNV_API LnvResult lnv_ui_get_safe_insets(const LnvUi *ui, LnvUiSafeInsets *out_insets);
```

Query the current insets previously applied via `lnv_ui_set_safe_insets` (RFC-0025 §4.3).
A widget may call it in its `measure`, `arrange` and `draw`, in both modes: when the insets change it is measured, arranged and drawn
again, in every frame in which a keyboard moves. Anywhere else, `LNV_EVENT_INSETS_CHANGED` tells when to ask again.
@thread owner-thread
@ownership Borrows `ui`; writes `*out_insets` within `out_insets->size`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_ui_set_safe_area_mode`

```c
LNV_API LnvResult lnv_ui_set_safe_area_mode(LnvUi *ui, LnvSafeAreaMode mode);
```

Select automatic (default) or manual safe-area layout mode on `ui` (RFC-0025 §4.3).
@thread owner-thread
@ownership Borrows `ui`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), or LNV_ERR_WRONG_THREAD.
@stability experimental

### Selectable Text & RichText Selection API (T5-REF-12, RFC-0045 §5)

#### `LnvTextRange`

```c
typedef struct LnvTextRange {
    uint32_t start_byte; /* UTF-8 code-point boundary, start_byte <= end_byte <= total_len */
    uint32_t end_byte;   /* start_byte == end_byte represents a collapsed caret */
} LnvTextRange;
```

#### `lnv_ui_text_get_selection`

```c
LNV_API LnvResult lnv_ui_text_get_selection(const LnvUi *ui, LnvNode node, LnvTextRange *out_range);
```

What is selected in a selectable Text or RichText, in bytes of its plain text; start_byte == end_byte: nothing.
@thread ui-thread
@ownership Borrows `ui`; writes `*out_range`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (also for a node of another class), LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_ui_text_set_selection`

```c
LNV_API LnvResult lnv_ui_text_set_selection(LnvUi *ui, LnvNode node, LnvTextRange range);
```

Select text in a Text or RichText, as lnv_text_area_set_selection does in a TextArea: {0, UINT32_MAX} is all of it.
@thread ui-thread
@ownership Borrows `ui`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (beyond the text, within a character, start after end, another class),
        LNV_ERR_PRECONDITION (not `selectable`, or layout/draw), LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY, or
        LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_ui_text_copy_selection`

```c
LNV_API LnvResult lnv_ui_text_copy_selection(LnvUi *ui, LnvNode node);
```

Put what is selected on the clipboard, as Ctrl+C does. If that is nothing, the clipboard stays as it is.
@thread ui-thread
@ownership Borrows `ui`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (another class), LNV_ERR_UNSUPPORTED (the host has no clipboard),
        LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@stability experimental

## `lunivect/ui_custom.h`

Lunivect UI - what widgets need that an application writes itself (RFC-0043).
SPDX-License-Identifier: MIT

A widget class is registered with lnv_ui_register_widget (ui.h). Here is ScrollArea, the base of widgets that scroll what they
draw: the class says how large its content is, and asks where it is when it draws. The wheel, smooth scrolling, scrollbars,
fingers, scrolling at the edges while something is dragged, and accessibility are the same as in the built-in widgets.
After that what a widget can ask the UI for: fonts, the text style and the theme that are in effect, and the clipboard; what it is
made of: timers, children of its own, and keys; and how a screen reader hears that something is different now.
@stability experimental

### ScrollArea: the base of widgets that scroll (RFC-0043 §4)

```c
#define LNV_SCROLL_STICK_BOTTOM   0x1u /* while the end is in view it stays in view when the content or the view changes */
#define LNV_SCROLL_STICK_RIGHT    0x2u
#define LNV_SCROLL_WHEEL_SIDEWAYS 0x4u /* the wheel moves the content sideways, and with Shift up and down */
```

#### `LnvScrollContent`

```c
typedef struct LnvScrollContent {
    uint32_t size;
    uint32_t flags;                   /* LNV_SCROLL_* */
    LnvRect area;                     /* local to the node: the part of it that scrolls, with room for the bars. What is
                                       * beside it, such as headers and row numbers, stays where it is. Its edges go to whole
                                       * pixels, inwards from the middle of one; content that has room in it before that does
                                       * not scroll */
    double x, y;                      /* where the content begins; usually 0. With rows, `y` goes to a whole pixel */
    double width, height;             /* >= 0. Exact to a pixel up to 1e13; no number of the content is beyond 1e30 */
    /* What is at the top left corner of the view, inside of contentInsets, after this call; limited to what there is, so INFINITY
     * is the end. NAN: the position stays. It raises no onScroll and ends an animation on that axis. For the first layout, and for
     * when the widget lays out its content anew and knows where the reader was. */
    double at_x, at_y;
    double at_row;                    /* in place of at_y, where the content is rows: the row at the top; 12.5 is the middle of
                                       * row 12. NAN: see at_y */
    double row_height;                /* > 0 (at most 1e6 DIP): the content is row_count rows, one below the other from `y` on,
                                       * and `height` is not read. Rounded to whole pixels, at least one: LnvScrollState.row_height.
                                       * When it changes, the row at the top of the view stays there */
    uint64_t row_count;
} LnvScrollContent;
```

What a widget based on ScrollArea has to scroll. All of it is in DIP. The content has coordinates of its own, which
begin at x, y: they may be negative, and may change while it is scrolled. Begin with lnv_scroll_content_default: with 0 in all
of it, at_x and at_y say that the content is at 0.
@stability experimental

#### `lnv_scroll_content_default`

```c
LNV_INLINE LnvScrollContent lnv_scroll_content_default(void)
;
```

@return `size` set, `at_*` NAN, the rest 0. @ownership Value return. @thread any-thread @stability experimental

#### `LnvScrollState`

```c
typedef struct LnvScrollState {
    uint32_t size;
    uint32_t reserved;                /* 0 */
    LnvRect view;                     /* local to the node: where the content is seen. Clip to it, and draw what is at
                                       * (cx, cy) of the content at (view.x + (float)(cx - x), view.y + (float)(cy - y)) */
    double x, y;                      /* the content at the top left corner of `view`; on a whole pixel, unless a zoom is under way.
                                       * Before the beginning or beyond the end while a finger pulls it there, or below contentInsets */
    double pos_x, pos_y;              /* the scroll position, as in lnv_scroll_area_scroll_to */
    double min_x, min_y;              /* where the content begins: LnvScrollContent.x and y */
    double max_x, max_y;              /* the position goes from min to max; equal: nothing to scroll. Infinite with
                                       * LNV_ZOOM_ENDS_NONE */
    /* 0 if the content is not rows: */
    double row_height;                /* whole pixels. Row `r` begins at min_y + (double)r * row_height; a float, such as
                                       * LnvGlyphCell.height, is not exact enough for that */
    uint64_t row_count;
    uint64_t first_row;               /* the first one in view */
    float first_row_y;                /* its top, local to the node: above view.y if a part of the row is cut off */
    uint32_t rows_in_view;            /* with those that are cut off */
} LnvScrollState;
```

Where the content of a ScrollArea is now.
@stability experimental

#### `lnv_scroll_state_init`

```c
LNV_INLINE LnvScrollState lnv_scroll_state_init(void)
;
```

@return `size` set, the rest 0. @ownership Value return. @thread any-thread @stability experimental

```c
#define LNV_SCROLL_PART_ID 0x80000000u /* parts for screen readers that the class makes itself, besides rows, begin here */
```

#### `lnv_scroll_row_rect`

```c
LNV_INLINE LnvRect lnv_scroll_row_rect(const LnvScrollState *state, uint64_t row)
;
```

Where a row is, local to the node, as wide as the view; it may be out of view. @return The rectangle. @ownership Pure function.
@thread any-thread @stability experimental

#### `lnv_scroll_row_in_view`

```c
LNV_INLINE bool lnv_scroll_row_in_view(const LnvScrollState *state, uint64_t row)
;
```

Whether something of a row is in view. @return true if it is. @ownership Pure function. @thread any-thread
@stability experimental

#### `lnv_scroll_row_at`

```c
LNV_INLINE bool lnv_scroll_row_at(const LnvScrollState *state, float y, uint64_t *out_row)
;
```

The row at `y` (local to the node), or beside the rows in view the nearest one of them, which is what selecting with the
pointer wants.
@return false if `y` is on no row in view; `*out_row` is the nearest one then, and 0 if there is none.
@ownership Pure function.
@thread any-thread
@stability experimental

#### `lnv_scroll_row_id`

```c
LNV_INLINE uint32_t lnv_scroll_row_id(uint64_t row)
;
```

The number of a row as a part for screen readers, for lnv_node_semantics_changed. @return 1 to 0x7FFFFFFF. @ownership Pure
function. @thread any-thread @stability experimental

#### `lnv_scroll_area_set_content`

```c
LNV_API LnvResult lnv_scroll_area_set_content(LnvUi *ui, LnvNode node, const LnvScrollContent *content, LnvRect *out_view);
```

Say what `node`, whose class is based on ScrollArea, has to scroll. Only for the class itself: call it in `arrange`,
each time, and in `event` when the content changes together with the position, as with zooming.
The position stays where it is in the content if that is still possible. This raises no onScroll and does not end a
motion that runs. Out of layout the widget is arranged and drawn again.
A classic scrollbar takes room from `area`, and only this function knows whether there is one: lay out what depends on
the width in `*out_view`, and if that changes the height, call this again. In the same `arrange` a bar that has appeared
stays, so the second answer is final.
@param out_view  receives LnvScrollState.view; may be NULL.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not based on ScrollArea; a number that is not finite or beyond 1e30, but for `at_*`;
        `row_height` > 1e6 DIP; a negative size; unknown flags),
        LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION (measure, draw, semantics), LNV_ERR_WRONG_THREAD. `*out_view` is zero
        then, and nothing has changed.
@ownership Copies `content`.
@thread owner-thread
@stability experimental

#### `lnv_scroll_area_state`

```c
LNV_API LnvResult lnv_scroll_area_state(const LnvUi *ui, LnvNode node, LnvScrollState *io_state);
```

Where the content is now. Can be called everywhere, also in `draw`. Zero until lnv_scroll_area_set_content was called.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
@ownership Writes to `*io_state`, as much as its `size` says.
@thread owner-thread
@stability experimental

#### `lnv_scroll_area_push_view`

```c
LNV_API LnvResult lnv_scroll_area_push_view(const LnvUi *ui, LnvNode node, LnvCanvas *canvas);
```

For the `draw` of a class that is based on ScrollArea: clip to LnvScrollState.view, with the fade that `edgeFade` asks for.
Draw the content, then call lnv_canvas_pop.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD; nothing is pushed then.
@ownership Borrows its arguments.
@thread owner-thread
@stability experimental

#### `lnv_scroll_area_scroll_to`

```c
LNV_API LnvResult lnv_scroll_area_scroll_to(LnvUi *ui, LnvNode node, double x, double y, bool animate);
```

Scroll to a position, limited to what there is: INFINITY is the end. A NaN leaves that axis alone. Raises onScroll if something
has moved. Before the first layout the position is kept and taken with the first lnv_scroll_area_set_content.
@param animate  go there smoothly; at once with reduced motion.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE (also if an onScroll handler has destroyed `node`),
        LNV_ERR_PRECONDITION (layout, draw, semantics), LNV_ERR_WRONG_THREAD.
@ownership Borrows `ui`.
@thread owner-thread
@stability experimental

#### `lnv_scroll_area_reveal`

```c
LNV_API LnvResult lnv_scroll_area_reveal(LnvUi *ui, LnvNode node, double x, double y, double width, double height,
                                         LnvListScrollAlign align, bool animate);
```

Scroll as little as needed to show a rectangle of the content, clear of contentInsets. If it is larger than the view,
its beginning is shown. `x` or `y` NaN: leave that axis alone. What is beyond the end that the last
lnv_scroll_area_set_content gave cannot be shown: when the content has grown, call that first.
@param align  LNV_LIST_SCROLL_NEAREST, or where to put it: _START, _CENTER, _END.
@return As lnv_scroll_area_scroll_to.
@ownership Borrows `ui`.
@thread owner-thread
@stability experimental

#### `lnv_scroll_area_reveal_row`

```c
LNV_API LnvResult lnv_scroll_area_reveal_row(LnvUi *ui, LnvNode node, uint64_t row, double x, double width, LnvListScrollAlign align,
                                             bool animate);
```

lnv_scroll_area_reveal for a row, where the content is rows: "go to line n", and after each move of a caret. Nobody has to know
where the row is. While there are no rows yet, because there has been no layout, no font or nothing to show, this is kept, and
done without a motion and without onScroll as soon as there are some, whatever `at_*` say in lnv_scroll_area_set_content that one
time; after that they count again. The last call counts, and so does a later one of lnv_scroll_area_scroll_to or
lnv_scroll_area_reveal.
@param row    beyond the last one: the last one, so UINT64_MAX is the end. As with lnv_scroll_area_reveal, when there are more rows
              now, call lnv_scroll_area_set_content first.
@param x      with `width`: what of the row has to be seen, such as the column of the caret. NaN: do not scroll sideways.
@param align  LNV_LIST_SCROLL_NEAREST: no more than needed; or _START, _CENTER, _END.
@return As lnv_scroll_area_scroll_to; LNV_ERR_INVALID_ARGUMENT also if the content is not rows.
@ownership Borrows `ui`.
@thread owner-thread
@stability experimental

#### `lnv_scroll_area_follow_pointer`

```c
LNV_API LnvResult lnv_scroll_area_follow_pointer(LnvUi *ui, LnvNode node, const LnvUiEvent *event);
```

For selecting with the pointer: while it is outside of the view, or over contentInsets, the content moves after it, the faster
the further out.
Call this in `event` for each POINTER_MOVE of the selection, with the pointer captured. After each step the class gets
LNV_UI_EVENT_SCROLL, and can select up to the pointer again. Ends by itself when the pointer is back inside, released or
cancelled.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (also: `event` is not of the pointer, or its `current` is not `node`),
        LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION (also: `node` has not captured the pointer), LNV_ERR_WRONG_THREAD,
        LNV_ERR_OUT_OF_MEMORY.
@ownership Copies what it needs of `event`.
@thread owner-thread
@stability experimental

#### `lnv_scroll_area_bar_width`

```c
LNV_API float lnv_scroll_area_bar_width(const LnvUi *ui, LnvNode node);
```

How much of LnvScrollContent.area a classic scrollbar takes when there is one. For `measure`, where nobody knows yet whether
there will be one: a widget that wants all of its columns to be seen asks for this much more.
@return DIP; 0 if the bars float over the content, are never shown, or `node` is not based on ScrollArea.
@ownership Pure query.
@thread owner-thread
@stability experimental

#### `LnvZoomEnds`

```c
typedef uint32_t LnvZoomEnds;
```

How far the content can be moved along one axis. @stability experimental

```c
#define LNV_ZOOM_ENDS_HARD   0u /* as with a text: nothing is seen beyond the ends. Content that is smaller than the view is at its beginning */
#define LNV_ZOOM_ENDS_CENTER 1u /* the same, but content that is smaller is in the middle: a picture */
#define LNV_ZOOM_ENDS_FREE   2u /* until only a little of it is in view, 48 DIP: a graph, a canvas */
#define LNV_ZOOM_ENDS_NONE   3u /* there are none, and no scroll bar: a map */
```

```c
#define LNV_ZOOM_X           0x00000100u /* what the user zooms: both, or for a timeline only X */
#define LNV_ZOOM_Y           0x00000200u
#define LNV_ZOOM_STICK_FIT   0x00000400u /* begins with all of the content in view, and keeps it so when the size or the content changes,
```

LnvZoomContent.flags, together with LNV_SCROLL_STICK_* and LNV_SCROLL_WHEEL_SIDEWAYS.

```c
#define LNV_ZOOM_WHEEL       0x00001000u /* the wheel zooms; with Shift it scrolls sideways. Without this, and always on a touchpad, it
```

```c
#define LNV_ZOOM_CTRL_WHEEL  0x00002000u /* the wheel with Ctrl, or Command, zooms, over such a list as well. So does a pinch on a touchpad
```

```c
#define LNV_ZOOM_PINCH       0x00004000u /* two fingers zoom and move, on the screen and on a touchpad */
#define LNV_ZOOM_MIDDLE_DRAG 0x00008000u /* the middle button moves the content */
#define LNV_ZOOM_SPACE_DRAG  0x00010000u /* so does the left one while Space is held, if the widget itself has the focus */
#define LNV_ZOOM_LEFT_DRAG   0x00020000u /* and the left one alone, where the class does not want the press: a map, a picture. It is still a
```

#### `LnvZoomContent`

```c
typedef struct LnvZoomContent {
    uint32_t size;
    uint32_t flags;                     /* LNV_ZOOM_*, LNV_SCROLL_* */
    LnvRect area;                       /* as in LnvScrollContent: local to the node. A ruler or a header is outside of it */
    double x, y, width, height;         /* all of the content in its own units, which are DIP at zoom 1. It may begin below 0. With
                                         * LNV_ZOOM_ENDS_NONE only lnv_scroll_area_zoom_to_show wants to know it */
    LnvZoomEnds ends_x, ends_y;
    double min_zoom, max_zoom;          /* 1e-30 to 1e30 */
    double min_zoom_y, max_zoom_y;      /* if they are others for Y; 0: the same */
    double fit_zoom;                    /* the same: showing all of something does not make it larger than that */
    float fit_room;                     /* and leaves so much around it, DIP */
} LnvZoomContent;
```

What a widget based on ScrollArea has to show at any size. Begin with lnv_zoom_content_default.
@stability experimental

#### `lnv_zoom_content_default`

```c
LNV_INLINE LnvZoomContent lnv_zoom_content_default(void)
;
```

@return flags X, Y, CTRL_WHEEL, PINCH, MIDDLE_DRAG and SPACE_DRAG, ends HARD, zoom 0.1 to 10, fit_zoom 1, fit_room 24, the rest 0.
@ownership Value return. @thread any-thread @stability experimental

#### `LnvZoomState`

```c
typedef struct LnvZoomState {
    uint32_t size;
    bool moving;                        /* a zoom is under way: an animation, or two fingers */
    bool panning;                       /* the user moves the content with a button; none of that comes to the class */
    LnvRect view;                       /* LnvScrollState.view: clip to it */
    double x, y;                        /* what is at the top left corner of `view`, in the units of the content */
    double zoom_x, zoom_y;              /* DIP for one unit */
    /* For drawing: subtract the origin from everything, as doubles, and draw the rest as floats with `to_view`. That is exact however
     * far away it is. The origin is near the view and stays the same for a while: what has been worked out with it is good until it is
     * another one. */
    double origin_x, origin_y;
    LnvMat3 to_view;
} LnvZoomState;
```

Where the content is now, and how large.
@stability experimental

#### `lnv_zoom_state_init`

```c
LNV_INLINE LnvZoomState lnv_zoom_state_init(void)
;
```

@return `size` set, the rest 0. @ownership Value return. @thread any-thread @stability experimental

#### `lnv_zoom_to_view`

```c
LNV_INLINE LnvVec2 lnv_zoom_to_view(const LnvZoomState *state, double x, double y)
;
```

Where a point of the content is. @return Local to the node. @ownership Pure function. @thread any-thread @stability experimental

#### `lnv_zoom_from_view`

```c
LNV_INLINE void lnv_zoom_from_view(const LnvZoomState *state, LnvVec2 local, double *out_x, double *out_y)
;
```

What of the content is at a point that is local to the node, such as LnvUiEvent.position. `state` is one that
lnv_scroll_area_zoom_state has filled in. @ownership Writes `*out_x` and `*out_y`. @thread any-thread @stability experimental

#### `lnv_zoom_rect`

```c
LNV_INLINE LnvRect lnv_zoom_rect(const LnvZoomState *state, double x, double y, double width, double height)
;
```

Where a part of the content is: for lnv_widget_arrange_child, for `bounds_dip`. @return Local to the node. @ownership Pure
function. @thread any-thread @stability experimental

#### `lnv_zoom_in_view`

```c
LNV_INLINE bool lnv_zoom_in_view(const LnvZoomState *state, double x, double y, double width, double height)
;
```

Whether something of a part of the content is in view, or touches it. @return true if it is. @ownership Pure function.
@thread any-thread @stability experimental

#### `lnv_scroll_area_set_zoom_content`

```c
LNV_API LnvResult lnv_scroll_area_set_zoom_content(LnvUi *ui, LnvNode node, const LnvZoomContent *content, LnvRect *out_view);
```

Say what `node`, whose class is based on ScrollArea, has to show at any size: in place of lnv_scroll_area_set_content, in
`arrange`, each time. The place and the zoom stay as they are if that is still possible.
@param out_view  receives LnvZoomState.view; may be NULL.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not based on ScrollArea; a number that is not finite, or beyond 1e30 DIP at the largest
        zoom; a negative size; a zoom that is not between 1e-30 and 1e30, or a `min_zoom` above `max_zoom`; unknown flags or ends),
        LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION (measure, draw, semantics), LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
        `*out_view` is zero then, and nothing has changed.
@ownership Copies `content`.
@thread owner-thread
@stability experimental

#### `lnv_scroll_area_zoom_state`

```c
LNV_API LnvResult lnv_scroll_area_zoom_state(const LnvUi *ui, LnvNode node, LnvZoomState *io_state);
```

Where the content is now, and how large. Can be called everywhere, also in `draw`. For a node that has never called
lnv_scroll_area_set_zoom_content the zoom is 1.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
@ownership Writes to `*io_state`, as much as its `size` says.
@thread owner-thread
@stability experimental

#### `lnv_scroll_area_zoom_by`

```c
LNV_API LnvResult lnv_scroll_area_zoom_by(LnvUi *ui, LnvNode node, LnvVec2 at, double factor_x, double factor_y, bool animate);
```

Zoom around a point, which stays where it is unless an end of the content is in the way (LNV_ZOOM_ENDS_HARD, _CENTER). While a zoom
is under way this is about where that one goes. Before the first layout it changes the zoom that the content begins with.

This and the next two are for content of lnv_scroll_area_set_zoom_content. As long as `arrange` calls lnv_scroll_area_set_content
they return LNV_OK, too, and nothing is seen of them: they are kept until it calls the other one.
@param at        local to the node; NAN: the middle of the view.
@param factor_x  1.2 is a step closer, 1.0 leaves that axis alone. If both are the same, both axes stop when one is at its limit.
@param animate   go there smoothly; at once with reduced motion.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (also: a factor or a zoom that is not between 1e-30 and 1e30, another number beyond 1e30),
        LNV_ERR_STALE_HANDLE (also if an onScroll handler has destroyed `node`), LNV_ERR_PRECONDITION (layout, draw, semantics),
        LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
@ownership Borrows `ui`.
@thread owner-thread
@stability experimental

#### `lnv_scroll_area_zoom_to`

```c
LNV_API LnvResult lnv_scroll_area_zoom_to(LnvUi *ui, LnvNode node, double x, double y, double zoom_x, double zoom_y, bool animate);
```

Bring a point of the content to the middle of the view. Before the first layout this is kept, and done with it. So it is while
a layout is due, because lnv_node_invalidate_layout has said that there is other content: that layout says what there is.
@param x, y            in the units of the content; NAN: what is there now.
@param zoom_x, zoom_y  limited to what LnvZoomContent says; NAN: as it is.
@return As lnv_scroll_area_zoom_by.
@ownership Borrows `ui`.
@thread owner-thread
@stability experimental

#### `lnv_scroll_area_zoom_to_show`

```c
LNV_API LnvResult lnv_scroll_area_zoom_to_show(LnvUi *ui, LnvNode node, double x, double y, double width, double height, bool animate);
```

Show a part of the content in the middle of the view, as large as there is room for: LnvZoomContent.fit_zoom, fit_room. Only
what the user can zoom is zoomed (LNV_ZOOM_X, _Y): a timeline shows these seconds, and scrolls to these tracks. The room is that
beside the scroll bars that there are at that zoom. Before the
first layout, and while one is due, this is kept, as with lnv_scroll_area_zoom_to: to show another document, say
lnv_node_invalidate_layout and then this.
@param x, width   in the units of the content; NAN, one of them: all of it from left to right.
@param y, height  the same from top to bottom; where Y is not zoomed, NAN leaves it where it is.
@return As lnv_scroll_area_zoom_by; LNV_ERR_INVALID_ARGUMENT also for a negative size.
@ownership Borrows `ui`.
@thread owner-thread
@stability experimental

### What a widget can ask for (RFC-0043 §6)

#### `lnv_ui_text_engine`

```c
LNV_API LnvTextEngine *lnv_ui_text_engine(const LnvUi *ui);
```

The text engine that `ui` was created with, for layouts and for lnv_canvas_draw_glyph_run.
@return Borrowed pointer, or NULL if the UI has none (measure text as empty then), or on a wrong thread.
@ownership Owned by the application, which keeps it alive longer than `ui`.
@thread owner-thread
@stability experimental

#### `lnv_ui_fonts`

```c
LNV_API LnvFontCollection *lnv_ui_fonts(const LnvUi *ui);
```

The fonts that the widgets of `ui` use, for LnvTextLayoutDesc.
@return Borrowed pointer until the next lnv_ui_set_fonts, or NULL: the fonts of the system.
@ownership Retained by `ui`.
@thread owner-thread
@stability experimental

#### `lnv_node_text_style`

```c
LNV_API LnvResult lnv_node_text_style(const LnvUi *ui, LnvNode node, LnvTextStyle *out_style, uint64_t *out_key);
```

The text style that is in effect on `node`: fontFamily, fontSize, fontWeight, fontStyle, lang, letterSpacing and
fontFeatures, its own or inherited, and `foreground` as the color. When one of them but the color changes, `measure` is called
again; `property_changed` is not if the value is inherited. So ask here in `measure`, and make layouts again when the key is
another one. Between a change and the next lnv_ui_update, and before the first one, this can still be the style from before.
@param out_key  may be NULL. Changes with everything that a kept layout depends on: the fields above except the color,
                the fonts of the UI, and pixels per DIP. Never 0.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY (all but the
        font features is there). After the other errors both are zero.
@ownership The strings and features in `*out_style` are borrowed until the UI is changed or updated.
@thread owner-thread
@stability experimental

#### `lnv_widget_make_text`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_widget_make_text(const LnvWidgetSelf *self, const char *utf8, size_t len, float max_width, float line_height,
                                                      LnvTextLayout **out_layout);
```

Lay out text in the style that is in effect on the widget, as in lnv_node_text_style, with the fonts of the UI. Draw it with
lnv_canvas_draw_text_layout (render2d_text.h). Several styles, other alignment or "..." at the end: lnv_text_layout_create.
@param len         bytes, or SIZE_MAX: `utf8` ends with a NUL.
@param max_width   DIP: lines are broken between words; 0 = only where the text has a line break.
@param line_height DIP from line to line; 0 = as the font wants it.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (the UI has no text engine), LNV_ERR_LIMIT_EXCEEDED,
        LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY. `*out_layout` is NULL then.
@ownership The caller owns `*out_layout`, and destroys it with lnv_text_layout_destroy, at the latest in `fini`.
@thread owner-thread
@stability experimental

#### `lnv_node_content_scale`

```c
LNV_API float lnv_node_content_scale(const LnvUi *ui, LnvNode node);
```

Pixels per DIP where `node` is shown; windows on different monitors can differ. A change measures everything again.
@return > 0; 1 if `node` is invalid or on a wrong thread.
@ownership Pure query.
@thread owner-thread
@stability experimental

#### `lnv_ui_time_ns`

```c
LNV_API int64_t lnv_ui_time_ns(const LnvUi *ui);
```

The time of the current frame, or between two frames that of the last one, on the clock of lnv_widget_set_timer and
LnvUiEvent.timestamp_ns.
@return Nanoseconds; 0 before the first frame or on a wrong thread.
@ownership Pure query.
@thread owner-thread
@stability experimental

#### `lnv_node_theme_token`

```c
LNV_API LnvResult lnv_node_theme_token(const LnvUi *ui, LnvNode node, const char *name, LnvValue *out_value);
```

Look up a token, such as "color.accent", in the theme that is in effect on `node`: its own, or that of the nearest node above
it that has one, or that of the UI. When it changes the node is drawn again.
@return LNV_OK, LNV_ERR_NOT_FOUND, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD. The type of
        `*out_value` is LNV_VALUE_NONE then.
@ownership Pointers in `*out_value` are borrowed until the UI is changed or updated.
@thread owner-thread
@stability experimental

#### `lnv_ui_set_clipboard_text`

```c
LNV_API LnvResult lnv_ui_set_clipboard_text(LnvUi *ui, const char *utf8);
```

Put text on the clipboard of the system, through LnvUiHostServices.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (also: not UTF-8), LNV_ERR_UNSUPPORTED (the host has no clipboard),
        LNV_ERR_PRECONDITION (layout, draw, semantics), LNV_ERR_WRONG_THREAD, or what the host returns.
@ownership Copies `utf8`.
@thread owner-thread
@stability experimental

#### `lnv_ui_get_clipboard_text`

```c
LNV_API LnvResult lnv_ui_get_clipboard_text(LnvUi *ui, LnvStrBuf *io_text);
```

Append the text on the clipboard of the system to `io_text`; nothing if there is none.
@return As lnv_ui_set_clipboard_text, and LNV_ERR_OUT_OF_MEMORY.
@ownership `io_text` belongs to the caller.
@thread owner-thread
@stability experimental

#### `lnv_ui_widget_user`

```c
LNV_API void *lnv_ui_widget_user(const LnvUi *ui, LnvWidgetClassId widget);
```

LnvWidgetClassDesc.user of `widget`, or of the nearest class above it that has one. For bindings to other languages, whose
callbacks are the same functions for all classes.
@return Borrowed pointer, or NULL.
@ownership Owned by the application, which keeps it alive longer than `ui`.
@thread owner-thread
@stability experimental

### Text in cells (RFC-0043 §17.6)

#### `LnvGlyphGrid`

```c
typedef struct LnvGlyphGrid LnvGlyphGrid;
```

#### `LnvGlyphCell`

```c
typedef struct LnvGlyphCell {
    float width, height;
    float baseline;                   /* below the top of the cell */
    float underline, underline_height;/* the top of an underline, below that of the cell, and how high it is */
} LnvGlyphCell;
```

The size of a cell in DIP; all of it is whole pixels. @stability experimental

```c
#define LNV_GLYPH_BOLD   0x1u
#define LNV_GLYPH_ITALIC 0x2u
```

#### `lnv_glyph_grid_update`

```c
LNV_API LnvResult lnv_glyph_grid_update(const LnvWidgetSelf *self, LnvGlyphGrid **io_grid);
```

Make the grid for the font that is in effect on the widget, or make it anew if the font, its size or the pixels per DIP are
others than before; else it does next to nothing. Call it in `measure`, each time.
@param io_grid  points to NULL at first. After an error it is as before.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (the UI has no text engine), LNV_ERR_STALE_HANDLE,
        LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
@ownership `*io_grid` belongs to the caller: destroy it in `fini`.
@thread owner-thread
@stability experimental

#### `lnv_glyph_grid_destroy`

```c
LNV_API void lnv_glyph_grid_destroy(LnvGlyphGrid *grid);
```

Destroy a grid; NULL is ignored. @return none. @ownership Consumes `grid`. @thread owner-thread @stability experimental

#### `lnv_glyph_grid_cell`

```c
LNV_API LnvGlyphCell lnv_glyph_grid_cell(const LnvGlyphGrid *grid);
```

@return The size of a cell; zero if `grid` is NULL. @ownership Pure query. @thread owner-thread @stability experimental

#### `lnv_glyph_grid_draw`

```c
LNV_API uint32_t lnv_glyph_grid_draw(LnvGlyphGrid *grid, LnvCanvas *canvas, LnvVec2 at, const char *utf8, size_t len, LnvColor8 color,
                                     uint32_t style);
```

Draw a piece of one line in one color. Each character begins a cell, from left to right, also in scripts that go the other way;
those without a width and control characters are not drawn.
@param at     the top left corner of the first cell.
@param len    bytes, or SIZE_MAX: `utf8` ends with a NUL.
@param style  LNV_GLYPH_*.
@return The columns that the text takes: those of lnv_text_cell_width. 0 if `grid`, `canvas` or `utf8` is NULL.
@ownership Borrows `utf8`. Keeps the glyphs of up to 4096 characters.
@thread owner-thread, in `draw`
@stability experimental

### Layout, timers, parts and keys (RFC-0043 §10)

#### `lnv_node_invalidate_layout`

```c
LNV_API void lnv_node_invalidate_layout(LnvUi *ui, LnvNode node);
```

Measure, arrange and draw `node` again with the next update, although no property has changed: what it shows has another
size now. If only the picture is another one, lnv_node_invalidate_render is enough. Does nothing during layout, draw and
semantics but log an error.
@return none. Ignores stale handles.
@ownership Borrows `ui`.
@thread owner-thread
@stability experimental

#### `LnvTimerEventArgs`

```c
typedef struct LnvTimerEventArgs {
    uint32_t id;                      /* of lnv_widget_set_timer; 0 = lnv_widget_request_timer */
} LnvTimerEventArgs;
```

LNV_UI_EVENT_TIMER. @stability experimental

```c
#define LNV_WIDGET_TIMER_ID_MAX 0xFFFFu
```

#### `lnv_widget_set_timer`

```c
LNV_API LnvResult lnv_widget_set_timer(const LnvWidgetSelf *self, uint32_t id, int64_t time_ns);
```

Send LNV_UI_EVENT_TIMER to `self->node` once, in the first frame at or after `time_ns` (lnv_ui_time_ns), which is
requested from the host. A timer of the same id that waits already is moved to `time_ns`, sooner or later. Timers with
other ids and that of lnv_widget_request_timer are not touched. Gone with the node.
In `event` return true only for ids of your own: a base class can have timers as well. The ids are those of the node, so a class
that extends another one needs ids that the other does not use. None of the classes of Lunivect uses one, ScrollArea and the
other built-in widgets included: all ids up to LNV_WIDGET_TIMER_ID_MAX are for the classes of applications.
@param id  1 to LNV_WIDGET_TIMER_ID_MAX.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
@ownership Borrows `self`.
@thread owner-thread
@stability experimental

#### `lnv_widget_cancel_timer`

```c
LNV_API void lnv_widget_cancel_timer(const LnvWidgetSelf *self, uint32_t id);
```

Cancel a timer of lnv_widget_set_timer; nothing if none waits.
@return none.
@ownership Borrows `self`.
@thread owner-thread
@stability experimental

#### `lnv_widget_append_internal`

```c
LNV_API LnvResult lnv_widget_append_internal(const LnvWidgetSelf *self, LnvNode child);
```

Add a child that is a part of the widget, usually in `init`: an editor, a button. It does not count as content, so a class
with LNV_CONTENT_NONE can have some, and the application can still give one child to a class with LNV_CONTENT_SINGLE. The
widget measures and arranges it like any other child, and finds it with lnv_node_first_child like any other; Panel, Button and
Window lay out only their first child, so a class that is based on one of them and has parts besides content needs `measure` and
`arrange` of its own. A part that is taken out or given to another parent is a part no more. Set accessibleHidden if a screen
reader should not find it. Not for classes that extend ListView, ScrollView, TabView, TableView or TreeView, whose children are
their rows, pages or content.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (a cycle, the root of the UI, such a class), LNV_ERR_LIMIT_EXCEEDED (depth),
        LNV_ERR_PRECONDITION (layout, draw, semantics; an open popup, or the root of a window), LNV_ERR_STALE_HANDLE,
        LNV_ERR_WRONG_THREAD.
@ownership The child is destroyed with the widget.
@thread owner-thread
@stability experimental

#### `lnv_key_mods_normalize`

```c
LNV_API LnvKeyMods lnv_key_mods_normalize(LnvKeyMods mods);
```

The modifiers of an event for comparing: LNV_MOD_PRIMARY instead of Ctrl, or of Command on Apple systems, and without Caps
Lock and Num Lock. So `lnv_key_mods_normalize(k->mods) == (LNV_MOD_PRIMARY | LNV_MOD_SHIFT)` works everywhere, and also for the
keys that the edit menu sends.
@return LNV_MOD_*.
@ownership Pure function.
@thread any-thread
@stability experimental

### Screen readers (RFC-0043 §8)

```c
#define LNV_SEM_CHANGE_NAME      0x01u /* name or description */
#define LNV_SEM_CHANGE_VALUE     0x02u /* value or value_text */
#define LNV_SEM_CHANGE_TEXT_SEL  0x04u /* text_sel_start, text_sel_end; only for sub_id 0 */
#define LNV_SEM_CHANGE_STRUCTURE 0x08u /* virtual children have come, gone or moved */
```

#### `lnv_node_semantics_changed`

```c
LNV_API void lnv_node_semantics_changed(LnvUi *ui, LnvNode node, uint32_t sub_id, uint32_t changes);
```

Tell assistive technology that what the semantic callbacks of `node` answer has changed; call it after the change. The UI finds
out by itself only about the focus, the state of the node, its built-in properties, scrolling, and properties of the class with
LNV_PROP_AFFECTS_SEMANTICS, for which it says LNV_SEM_CHANGE_VALUE. Costs next to nothing while nobody listens; several calls in
a frame are one event. Does nothing in measure, draw and semantics but log an error.
@param sub_id   0 = the widget itself, else one of its virtual children.
@param changes  LNV_SEM_CHANGE_*; unknown bits are ignored.
@return none. Ignores stale handles.
@ownership Borrows `ui`.
@thread owner-thread
@stability experimental

#### `lnv_node_semantic_states_changed`

```c
LNV_API void lnv_node_semantic_states_changed(LnvUi *ui, LnvNode node, uint32_t sub_id, uint32_t changed_states);
```

The same for states that `semantics` or `semantic_info` report by themselves, such as a row that is selected now.
LNV_STATE_* of the node are reported by the UI.
@param changed_states  the LNV_SEM_STATE_* that are different now from before; the UI asks for what they are.
@return none. Ignores stale handles, parts that are not there, and nodes whose `init` is not done: the UI cannot ask them yet.
@ownership Borrows `ui`.
@thread owner-thread
@stability experimental

## `lunivect/ui_drag.h`

Lunivect UI - dragging things between controls, and what a drag of the system needs (RFC-0040 §3, §4, §6.5).
SPDX-License-Identifier: MIT

A control that lists types in `dropTypes` is a target and gets onDragOver, onDragLeave and onDrop. A control whose
handler of onDragPrepare calls lnv_ui_start_drag is a source and gets onDragFinish. The target only adds the content,
and the source only deletes the original, when `remove_source` says so; then the same handlers work between two
controls, two windows and two programs.
TextField and TextArea do both by themselves: the user drags selected text out of them and drops text into them, unless
their property textDrag is false. The handlers of the application still come first.
Nothing of this happens before lnv_ui_enable_drag_drop or lnv_app_enable_drag_drop.
@stability experimental

### Limits

```c
#define LNV_UI_MAX_DROP_TYPES 32u          /* entries of `dropTypes` */
#define LNV_UI_MAX_DROP_TYPES_BYTES 2048u  /* the whole of `dropTypes` */
```

### The source

#### `LnvUiDragFlags`

```c
typedef uint32_t LnvUiDragFlags;
```

```c
#define LNV_UI_DRAG_STAY_INSIDE 0x1u       /* never leaves this LnvUi: no drag of the system */
#define LNV_UI_DRAG_NO_PREVIEW  0x2u       /* no picture at the pointer; the cursor says whether it can be dropped */
#define LNV_UI_DRAG_MOVE_OUT    0x4u       /* other programs may move it away, too, if `allowed` has MOVE; see lnv_ui_start_drag */
```

#### `LnvListRange`

```c
typedef struct LnvListRange {
    uint32_t first;
    uint32_t count;
} LnvListRange;
```

Rows [first, first + count) of a list. @stability experimental

#### `LnvDragItems`

```c
struct LnvDragItems {
    LnvUi *ui;                             /* with `list`: where they come from; NULL: no rows are dragged */
    LnvNode list;
    uint32_t count;                        /* rows or ids in total */
    uint32_t range_count;
    const LnvListRange *ranges;
    const uint64_t *ids;                   /* `count` ids, or NULL */
};
```

The rows that are dragged. A list fills `ranges` (ascending, not touching), a TabView too: the one tab, whose number is the
child index of its page. A tree fills `ids`, from top to bottom and without nodes that are below another one of them: a node
goes with everything below it. The rows have the numbers that they have in the model when the event begins; if a handler
changes the model, controls around it still get these. In onDragFinish of a tree they are the nodes that were dropped, also if
they are in a closed node or not in the tree any more. Borrowed for the duration of the event or callback.
@stability experimental

#### `LnvUiDragDesc`

```c
typedef struct LnvUiDragDesc {
    uint32_t size;                         /* = sizeof(LnvUiDragDesc) */
    LnvUiDragFlags flags;
    LnvDragAction allowed;                 /* default COPY | MOVE; other programs may not MOVE without LNV_UI_DRAG_MOVE_OUT */
    const char *local_type;                /* a name for `local`, such as "app/track"; targets list it in dropTypes */
    void *local;                           /* given to targets of this program; must live until onDragFinish */
    const char *text;                      /* UTF-8 text, or NULL */
    const char *const *files;              /* absolute UTF-8 paths, or NULL */
    uint32_t file_count;
    const LnvDataOffer *offer;             /* more types, made on demand; or NULL */
    LnvNode preview;                       /* what the picture shows: a control, or a node that is not in the tree and
                                            * that stays yours; zero: the source itself. It is shown as it is laid out,
                                            * without its own transform or those around it. */
    LnvVec2 hotspot;                       /* the pointer in the preview, DIP; NAN: where the source was pressed */
    uint32_t count;                        /* > 1 shows a badge with the number; 0: the number of dragged rows */
} LnvUiDragDesc;
```

What is dragged. Every pointer except `local` is copied. @stability experimental

#### `lnv_ui_drag_desc_default`

```c
LNV_INLINE LnvUiDragDesc lnv_ui_drag_desc_default(void)
;
```

Return a default-initialized LnvUiDragDesc (COPY | MOVE, no content, the source as the preview).
@thread any-thread
@ownership None.
@return The descriptor by value.
@stability experimental

#### `lnv_ui_start_drag`

```c
LNV_API LnvResult lnv_ui_start_drag(LnvUi *ui, LnvNode source, const LnvUiDragDesc *desc);
```

Start dragging. Call it in a handler of onDragPrepare, onDragStart or onLongPress, while the pointer is still down.
The pressed control gets POINTER_CANCEL (and onDragEnd after an onDragStart), and the drag has the pointer from then
on. `source` gets onDragFinish exactly once, whatever happens, also if it is destroyed. It has to live as long as the
drag, which ends with it: for a row of a list that reuses its controls take the list as `source` (LnvUiEvent.current of
its own onDragPrepare), and put what is to be deleted into `local`.
A drag ends when the pointer button that was down when it started is released (pressing or releasing another button
does not end it), and is cancelled by Escape, by POINTER_CANCEL, when the window loses the focus, when the source is
destroyed, and by lnv_ui_cancel_drag.
Nothing is dropped into itself: controls inside of what is dragged are not asked, as if they were not there. What is
dragged is `preview` if that is in the tree, inside `source` or around it, and the dragged rows if `source` is a list, a
tree or a table; without either it is all of `source`, so a board that starts the drags of its cards sets `preview` to
the card. `source` itself can still be a target, and then `remove_source` is false.
Without text, files and offer the content can still go to other windows of this program, unless
LNV_UI_DRAG_STAY_INSIDE is set.
Windows of this program may do all that `allowed` has. Other programs may only copy or link, so that nothing disappears because
somebody has dragged it to the desktop: `remove_source` is false for them. LNV_UI_DRAG_MOVE_OUT lets them move it, too. Set it where
users expect that, for selected text in an editor or the files in a file manager; then Explorer moves files that are dropped into a
folder of the same drive, and a text editor takes text away. If `allowed` is only MOVE, other programs get nothing without the flag.
The same holds for a TextField or TextArea of this program that inserts `text` itself: that is a name of what is dragged, and what is
dragged stays where it is.
@thread owner-thread
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE (also if `source` is just being destroyed),
        LNV_ERR_PRECONDITION (not enabled, no pointer is down, the UI can only be read now, or it is being destroyed),
        LNV_ERR_BUSY (a drag is running, or `source` is a list that has not taken in a change of its model yet, so that nobody
        knows the numbers of its rows: called from a delegate or a model), LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OVERFLOW,
        LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD.
@ownership Copies `desc`; takes over `desc->offer` on LNV_OK; borrows `desc->local` until onDragFinish.
@stability experimental

#### `lnv_ui_cancel_drag`

```c
LNV_API LnvResult lnv_ui_cancel_drag(LnvUi *ui);
```

Cancel the drag that `ui` has started. Does nothing when there is none, or when it has already been dropped.
@thread owner-thread
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (the UI can only be read now), LNV_ERR_WRONG_THREAD.
@ownership None.
@stability experimental

#### `LnvDragPrepareEventArgs`

```c
typedef struct LnvDragPrepareEventArgs {
    uint32_t size;
    LnvPointerType pointer;                /* touch: the finger has rested; onLongPress follows if nobody starts */
    const LnvDragItems *items;             /* never NULL: the rows a list would drag; items->ui is NULL elsewhere */
} LnvDragPrepareEventArgs;
```

args of onDragPrepare, which bubbles up from the pressed control when the pointer has moved far enough, or when a
finger has rested. LnvUiEvent.position is where it was pressed. If nobody starts a drag, the usual gesture events
follow. A control that uses the movement itself sets `handled`; then no container around it is asked.
@stability experimental

#### `LnvDragFinishEventArgs`

```c
typedef struct LnvDragFinishEventArgs {
    uint32_t size;
    LnvDragAction action;                  /* what the target did; NONE: nobody took it, or it was cancelled */
    bool remove_source;                    /* the content is in its new place now: delete the original. False for text that the
                                            * user has dragged out of a TextField or TextArea: that has deleted it already */
    bool cancelled;                        /* by the user, the program, or because the pointer was lost. X11, Wayland and macOS
                                            * do not tell if nobody wanted it outside of this program: that is true, too */
    bool external;                         /* another program took it */
    bool outside;                          /* released outside of every window of this program, and nobody took it */
    LnvVec2 position;                      /* where it was released, in the viewport of the source; NAN = unknown */
    LnvResult result;                      /* LNV_OK, or why the drag of the system failed */
    const LnvDragItems *items;             /* never NULL, as in onDragPrepare; no rows if they are gone, or if the model changes
                                            * so often that nobody knows their numbers */
    const char *local_type;
    void *local;                           /* may be freed after the handler */
} LnvDragFinishEventArgs;
```

args of onDragFinish. @stability experimental

### The target

#### `LnvDropWhere`

```c
typedef uint32_t LnvDropWhere;
```

Where in a control something is dropped. @stability experimental

```c
#define LNV_DROP_CONTROL 0u                /* the control as a whole; also a list without rows, and with dropPlaces = "on"
```

```c
#define LNV_DROP_BEFORE  1u                /* between rows: in front of row `index`; index == row count: at the end, also in
```

```c
#define LNV_DROP_ON      2u                /* on row `index` */
```

#### `LnvDropPlace`

```c
struct LnvDropPlace {
    LnvDropWhere where;
    uint32_t index;                        /* row, or tab; in a tree the position among the children of `parent`, before anything
                                            * is moved: also with LNV_DROP_ON, where it goes below `key` and not to that position */
    uint64_t key;                          /* key or id of that row, which can be one of those that are dragged; 0 when there
                                            * is none, and in a TabView */
    uint64_t parent;                       /* in a tree the id of the parent, LNV_TREE_ROOT_ID at the top level */
};
```

@stability experimental

#### `LnvDragOverFlags`

```c
typedef uint32_t LnvDragOverFlags;
```

```c
#define LNV_DRAG_OVER_ENTERED 0x1u         /* the first event for this target */
#define LNV_DRAG_OVER_DWELL   0x2u         /* the pointer has stayed at this place for 700 ms; once per place */
```

#### `LnvDragOverEventArgs`

```c
typedef struct LnvDragOverEventArgs {
    uint32_t size;
    LnvDragOverFlags flags;
    LnvDragAction allowed;                 /* what the source and dropActions both allow */
    LnvDragAction proposed;                /* one of them: from the modifier keys, else the default */
    LnvKeyMods mods;
    LnvDropPlace place;
    const char *type;                      /* the type that will be delivered: the first match in dropTypes. "" for rows that
                                            * change places in their own list (canReorder): there is no type, see
                                            * items->list. */
    const char *const *types;              /* everything on offer, without local_type */
    uint32_t type_count;
    bool external;                         /* comes from another program */
    const LnvDragItems *items;             /* never NULL; items->ui is NULL unless rows of a list are dragged */
    const char *local_type;                /* NULL when it comes from another program */
    void *local;
} LnvDragOverEventArgs;
```

args of onDragOver, which a control with a matching `dropTypes` gets when the drag enters or moves, when the modifier
keys change, and when something else is below the pointer after scrolling. After it either onDragLeave or onDrop follows.
A target that the pointer has left gets onDragLeave before the next one is asked. When a control inside a target takes
over, it has to be asked first: its onDragOver comes before the onDragLeave of the outer one.
@stability experimental

#### `LnvDropEventArgs`

```c
typedef struct LnvDropEventArgs {
    uint32_t size;
    LnvResult result;                      /* not LNV_OK: the content could not be fetched, there is no data */
    LnvDragAction action;
    LnvKeyMods mods;
    LnvDropPlace place;
    const char *type;                      /* as in onDragOver; "": rows change places in their own list, without data and
                                            * files: see items->list */
    const uint8_t *data;                   /* the content; NULL for `local_type` */
    size_t data_size;
    const char *const *files;              /* "text/uri-list": the local files in it, absolute UTF-8 paths */
    uint32_t file_count;
    uint32_t skipped;                      /* entries that are not local files, or whose name is not valid Unicode. If
                                            * that is not 0, a move is answered as a copy, so that the source keeps its
                                            * originals. Whoever has all it needs says so with
                                            * lnv_ui_drop_accept(ui, LNV_DRAG_ACTION_MOVE, NULL). */
    bool external;                         /* untrusted: comes from another program */
    const LnvDragItems *items;             /* never NULL, as in onDragOver */
    const char *local_type;
    void *local;
} LnvDropEventArgs;
```

args of onDrop. All pointers are valid during the event. @stability experimental

#### `lnv_ui_drop_accept`

```c
LNV_API LnvResult lnv_ui_drop_accept(LnvUi *ui, LnvDragAction action, const char *type);
```

Decide in a handler of onDragOver or onDrop.
onDragOver: take the drop with `action` (one of `allowed`) and ask for `type` (NULL = as proposed), or refuse it with
LNV_DRAG_ACTION_NONE. After a refusal the parents are asked, unless the handler also sets `handled`. Without a call
the proposed action and type are accepted. The answer holds until the next onDragOver.
onDrop: LNV_DRAG_ACTION_NONE says that nothing was taken after all; the source then keeps the original. Without a call
the answer is the action of the event, except for a move of files of which some were skipped (LnvDropEventArgs). A control
without a handler of onDrop never takes anything. `type` has to be NULL, the content is there already.
@thread owner-thread
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (an action or type that is not on offer), LNV_ERR_PRECONDITION (outside of
        those two events), LNV_ERR_WRONG_THREAD.
@ownership Copies `type`.
@stability experimental

### Rows that change places

#### `lnv_list_move_items`

```c
LNV_API LnvResult lnv_list_move_items(void *items, size_t item_size, uint32_t count, const LnvListRange *ranges, uint32_t range_count,
                                      uint32_t to_index, LnvListModelChangedFn changed, void *changed_user,
                                      const LnvAllocator *allocator);
```

Move rows of an array the way a drop asks for, and report every step so that lists keep selection and position.
`to_index` counts rows before the move, as LnvDropPlace does. With more than 16 ranges the array is rebuilt in
one go and reported as LNV_LIST_CHANGE_RESET.
`changed` is called when the array is as the report says, and must not change the array or its size itself. Pass on to the
lists what they have subscribed with.
@thread any-thread (the thread that owns the model)
@return LNV_OK (also when nothing changes), LNV_ERR_INVALID_ARGUMENT (ranges not ascending or outside `count`),
        LNV_ERR_OUT_OF_MEMORY (nothing was moved), LNV_ERR_OVERFLOW.
@ownership Borrows all arguments; `allocator` NULL = default, used for a temporary copy.
@stability experimental

#### `lnv_ui_move_selected`

```c
LNV_API LnvResult lnv_ui_move_selected(LnvUi *ui, LnvNode list, int32_t steps);
```

Move the selected rows by `steps` places (negative: up), exactly as a drop would: the list gets onDragOver and onDrop. For
buttons and menu items "move up / move down", which users who cannot drag need. In a list with selectionMode "none" it
moves the row that has the focus. Rows that are not next to each other come together first. Afterwards the rows are in view.
In a TreeView the nodes move among their siblings, with everything below them; those of different parents come together
first, where the first one is, or the last one if they go down. In a TabView it is the tab of the page in view.
@thread owner-thread
@return LNV_OK (also at the end, where nothing moves, and without a row to move), LNV_ERR_INVALID_ARGUMENT (also for a class
        that is derived from one of these controls: canReorder does nothing there), LNV_ERR_STALE_HANDLE (also if the
        application destroyed `list` in something that this called),
        LNV_ERR_PRECONDITION (canReorder is off, drag and drop is not enabled, or the UI can only be read now),
        LNV_ERR_BUSY (a drag is running, or the list has not taken in a change of its model yet: called from a delegate or a
        model), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD.
@ownership Borrows `ui`.
@stability experimental

### Turning it on, and the connection to the system

#### `LnvUiDragHost`

```c
typedef struct LnvUiDragHost {
    uint32_t size;                         /* = sizeof(LnvUiDragHost) */
    void *user;
    /* A drag has begun that may leave the window: get its picture ready with lnv_ui_draw_drag_image. Optional. */
    void (*prepare)(void *user, LnvViewportId viewport);
    /* The pointer has left the window: go on as a drag of the system. Called at the end of lnv_ui_update. On LNV_OK the
     * host takes over `offer`, gives `session` back in LnvDropInput when the drag comes over a window of this program,
     * and reports the end with lnv_ui_drag_out_finished after `start` has returned. `allowed` is for other programs: over a
     * window of this one the UI can answer LNV_DRAG_ACTION_MOVE although that is not in it; tell the system one that is.
     * `start` may update and draw the UI and call lnv_ui_drop_input before it returns, as Windows wants it, but not destroy the
     * UI. After an error it owns nothing, and the drag goes on inside; after LNV_ERR_BUSY (another program drags something) it is
     * called again half a second later if the pointer is still outside. It writes `out_drag_id` as soon as there is a number:
     * `cancel` can come before `start` returns.
     * The content is in the memory of the context of this UI, which has to outlive the last `offer.release`. Another UI
     * that the drag is over lets go of it when the drag ends; if it is inside an update or a handler then, with its next
     * update. */
    LnvResult (*start)(void *user, LnvViewportId viewport, const LnvDataOffer *offer, LnvDragAction allowed,
                       void *session, uint64_t *out_drag_id);
    /* End the drag. Optional. lnv_ui_drag_out_finished may still be called for it. */
    void (*cancel)(void *user, uint64_t drag_id);
} LnvUiDragHost;
```

What the system can do for a drag; LnvApp or an embedding host has it. All functions run on the owner thread.
@stability experimental

#### `lnv_ui_drag_host_default`

```c
LNV_INLINE LnvUiDragHost lnv_ui_drag_host_default(void)
;
```

Return an empty LnvUiDragHost with `size = sizeof(LnvUiDragHost)`.
@thread any-thread
@ownership None.
@return The table by value.
@stability experimental

#### `lnv_ui_enable_drag_drop`

```c
LNV_API LnvResult lnv_ui_enable_drag_drop(LnvUi *ui, const LnvUiDragHost *host);
```

Turn on drag and drop inside `ui`; with `host` also to other windows and programs. Programs that never call this or
lnv_app_enable_drag_drop do not contain the code.
@thread owner-thread
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, LNV_ERR_PRECONDITION (the UI can only be read now),
        LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD.
@ownership Copies `host` (may be NULL); borrows `host->user` until the UI is destroyed.
@stability experimental

#### `lnv_ui_drop_input`

```c
LNV_API LnvResult lnv_ui_drop_input(LnvUi *ui, LnvViewportId viewport, const LnvDropInput *in, LnvDropReply *out);
```

Give the UI a drag of the system over one of its viewports. `in->position` is relative to the viewport. The answer is
in `out` when the function returns. Handlers of the targets run inside the call.
Each UI that a drag has been over has to get LNV_DROP_PHASE_LEAVE or _DROP before the drag goes to another UI. If it
refuses that because it is inside an update or a handler, give it again afterwards.
@thread owner-thread (not inside lnv_ui_update, lnv_ui_draw or a handler)
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND (viewport), LNV_ERR_LIMIT_EXCEEDED,
        LNV_ERR_PRECONDITION (not enabled, or called inside an update), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD.
        `out` is NONE after an error.
@ownership Borrows `in`; writes `out`.
@stability experimental

#### `lnv_ui_drag_out_finished`

```c
LNV_API LnvResult lnv_ui_drag_out_finished(LnvUi *ui, const LnvDragOutEventData *end);
```

Tell the UI how the drag ended that LnvUiDragHost.start began. The source gets onDragFinish.
@thread owner-thread
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND (no such drag), LNV_ERR_PRECONDITION (the UI can only be
        read now), LNV_ERR_WRONG_THREAD.
@ownership Borrows `end`.
@stability experimental

#### `lnv_ui_draw_drag_image`

```c
LNV_API LnvResult lnv_ui_draw_drag_image(LnvUi *ui, LnvCanvas *canvas, LnvVec2 *out_size, LnvVec2 *out_hotspot);
```

Draw the picture of the running drag with its top left corner at the origin: the preview, with the number of things
if there are several. `canvas` NULL only measures. It is at most 256 x 256 DIP.
@thread owner-thread
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND (no drag, or no picture), LNV_ERR_PRECONDITION (inside a
        drawing or a layout), LNV_ERR_WRONG_THREAD.
@ownership Borrows `canvas`; writes `out_size` and `out_hotspot` in DIP (either may be NULL).
@stability experimental

## `lunivect/ui_machine.h`

Lunivect UI - state machines: which properties a node and what is in it have in which state, when it goes from one state to another,
and how it gets there (RFC-0058, T6-PAR-10).
SPDX-License-Identifier: MIT

A widget writes down its states instead of starting and ending animations one by one: the application says what is
true (inputs) and what has happened (triggers), and everything goes from how it looks now to how the new state looks. That may
happen at any time, also half way: nothing jumps.

What a state does not mention has its own value. A state machine is above local values, bindings and styles and below
lnv_node_animate. The guide has examples (docs/guides/03-ui-and-themes.md), a layout has the field `machine`.
@stability experimental

#### `LnvMachine`

```c
typedef struct LnvMachine LnvMachine;    /* a description: never changes, counted, for any number of nodes */
```

```c
#define LNV_MACHINE_MAX_STATES 64u
#define LNV_MACHINE_MAX_TRANSITIONS 256u
#define LNV_MACHINE_MAX_INPUTS 64u
#define LNV_MACHINE_MAX_PARTS 1024u      /* setters, tracks and timings of properties, all together */
#define LNV_MACHINE_MAX_TESTS 4u         /* of one transition */
#define LNV_MACHINE_MAX_HOPS 8u          /* transitions in one update */
#define LNV_MACHINE_MAX_FIRED 16u        /* triggers that wait for the next update */
#define LNV_MACHINE_AFTER_TRACKS (-1LL)  /* LnvMachineTransition::after_ns: when the tracks of `from` are over */
#define LNV_MACHINE_ONLY_GO (-2LL)       /* the same: only lnv_node_machine_go takes it, for its timing */
```

#### `LnvMachineInput`

```c
typedef struct LnvMachineInput {
    const char *name;
    LnvValue initial;                    /* gives the type: Bool and Float for conditions, any type for setters */
    bool trigger;                        /* lnv_node_machine_fire sets it for one transition; `initial` is not looked at */
} LnvMachineInput;
```

What the application tells the machine.

#### `LnvMachineSetter`

```c
typedef struct LnvMachineSetter {
    const char *target;                  /* id below the node, as for lnv_ui_find ("row/icon"); NULL = the node itself. One that is not there
                                          * yet, or that has been destroyed, is looked for again when nodes come */
    const char *property;
    LnvValue value;                      /* if `input` is NULL */
    const char *input;                   /* the value of this input, whenever it changes; a Float also for a Length, in DIP */
} LnvMachineSetter;
```

While the state is there, `property` of `target` has this value.

#### `LnvMachineTrack`

```c
typedef struct LnvMachineTrack {
    const char *target;
    const char *property;
    const LnvKeyframe *keyframes;        /* 2 to LNV_ANIM_MAX_KEYFRAMES, copied */
    uint32_t keyframe_count;
    int64_t offset_ns;
    int64_t duration_ns;                 /* of one round, > 0 */
    uint32_t repeat_count;               /* 0 = once; LNV_ANIM_REPEAT_INFINITE = as long as the state is there */
    bool essential;                      /* plays with reduced motion too: only for a small sign that says "still at work", which would
                                          * say "stuck" if it stood still. Without it a track does not play then */
} LnvMachineTrack;
```

Keyframes that play from the start each time the state is entered; afterwards the property has the value of the setter, or
its own.

#### `LnvMachineState`

```c
typedef struct LnvMachineState {
    const char *name;
    const LnvMachineSetter *setters;
    uint32_t setter_count;
    const LnvMachineTrack *tracks;
    uint32_t track_count;
} LnvMachineState;
```

#### `LnvMachineTiming`

```c
typedef struct LnvMachineTiming {
    int64_t delay_ns;
    int64_t duration_ns;                 /* 0 = at once; not looked at with a spring */
    LnvEasing easing;
    bool use_spring;
    LnvSpringParams spring;
} LnvMachineTiming;
```

#### `LnvMachinePropertyTiming`

```c
typedef struct LnvMachinePropertyTiming {
    const char *target;
    const char *property;
    LnvMachineTiming timing;
} LnvMachinePropertyTiming;
```

#### `LnvMachineOp`

```c
typedef uint32_t LnvMachineOp;
```

```c
#define LNV_MACHINE_EQ 0u
#define LNV_MACHINE_NE 1u
#define LNV_MACHINE_LT 2u
#define LNV_MACHINE_LE 3u
#define LNV_MACHINE_GT 4u
#define LNV_MACHINE_GE 5u
```

#### `LnvMachineTest`

```c
typedef struct LnvMachineTest {
    const char *input;                   /* Bool (0 or 1, EQ and NE only) or Float */
    LnvMachineOp op;
    float number;
} LnvMachineTest;
```

#### `LnvMachineTransition`

```c
typedef struct LnvMachineTransition {
    const char *from;                    /* NULL = any state */
    const char *to;
    const char *trigger;                 /* NULL = none */
    LnvStates states;                    /* LNV_STATE_* that the node itself has, 0 = none */
    const LnvMachineTest *tests;
    uint32_t test_count;
    int64_t after_ns;                    /* so long after the state was entered, or one of the two above */
    const LnvMachineTiming *timing;      /* NULL = LnvMachineDesc::timing */
    const LnvMachinePropertyTiming *property_timings;
    uint32_t property_timing_count;
} LnvMachineTransition;
```

Everything that is given here must be true. Without any of it the transition is always possible.

#### `LnvMachineDesc`

```c
typedef struct LnvMachineDesc {
    uint32_t size;                       /* = sizeof(LnvMachineDesc) */
    const char *initial;                 /* NULL = the first state */
    const LnvMachineState *states;
    uint32_t state_count;
    const LnvMachineTransition *transitions;   /* the first that is possible is taken */
    uint32_t transition_count;
    const LnvMachineInput *inputs;
    uint32_t input_count;
    LnvMachineTiming timing;             /* default 200 ms, LNV_EASE_STANDARD */
    const LnvMachinePropertyTiming *property_timings;   /* for all transitions that do not say otherwise */
    uint32_t property_timing_count;
} LnvMachineDesc;
```

#### `lnv_machine_timing`

```c
LNV_INLINE LnvMachineTiming lnv_machine_timing(int64_t duration_ns, LnvEaseKind ease)
;
```

#### `lnv_machine_when`

```c
LNV_INLINE LnvMachineTransition lnv_machine_when(const char *from, const char *to, const LnvMachineTest *tests, uint32_t test_count)
;
```

The three usual transitions, to write a list of them. `from` can be NULL. For more than that set the other fields.

#### `lnv_machine_on`

```c
LNV_INLINE LnvMachineTransition lnv_machine_on(const char *from, const char *to, const char *trigger)
;
```

#### `lnv_machine_after`

```c
LNV_INLINE LnvMachineTransition lnv_machine_after(const char *from, const char *to, int64_t after_ns)
;
```

#### `lnv_machine_desc_default`

```c
LNV_INLINE LnvMachineDesc lnv_machine_desc_default(void)
;
```

#### `LnvMachineChangedEventArgs`

```c
typedef struct LnvMachineChangedEventArgs {
    const char *from;                    /* borrowed from the machine */
    const char *to;
    const char *trigger;                 /* the one that was used; NULL = none */
} LnvMachineChangedEventArgs;
```

LNV_UI_EVENT_MACHINE_CHANGED, only the node itself: one for each transition, in the order they were taken.

#### `lnv_machine_create`

```c
LNV_API LnvResult lnv_machine_create(LnvContext *ctx, const LnvMachineDesc *desc, LnvMachine **out_machine);
```

Check and copy a description. Names of nodes and properties are looked up when a node gets the machine.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (the message says which state or transition: a name that is not there or twice,
        from == to, a transition that is behind one that is always possible, a circle of transitions that are always
        possible), LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY.
@ownership Caller owns 1 reference to `*out_machine`. Copies everything in `desc`.
@thread owner thread of `ctx`
@stability experimental

#### `lnv_machine_retain`

```c
LNV_API void lnv_machine_retain(LnvMachine *machine);
```

@return None. @ownership Adds a reference; NULL is a no-op. @thread any-thread @stability experimental

#### `lnv_machine_release`

```c
LNV_API void lnv_machine_release(LnvMachine *machine);
```

@return None. @ownership Releases a reference; NULL is a no-op. @thread any-thread @stability experimental

#### `lnv_node_set_machine`

```c
LNV_API LnvResult lnv_node_set_machine(LnvUi *ui, LnvNode node, LnvMachine *machine);
```

Give `node` a machine, in the place of the one it has; NULL takes it away, and all properties have their own values again.
It begins in the initial state. The next update takes the transitions that are possible and shows the result at once.
If a target comes later and cannot have the property, or another machine has it, the log says so and only that property is left out,
until another node has the name.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (a property that the class of the target does not have, or a value it cannot have),
        LNV_ERR_ALREADY_EXISTS (another machine sets the same property of the same node), LNV_ERR_STALE_HANDLE,
        LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY. Nothing has changed after an error.
@ownership Retains `machine` until `node` is destroyed or gets another one.
@thread owner-thread
@stability experimental

#### `lnv_node_machine_set`

```c
LNV_API LnvResult lnv_node_machine_set(LnvUi *ui, LnvNode node, const char *input, const LnvValue *value);
```

Set an input. The machine looks at it in the next update; the same value again does nothing.
@return LNV_OK, LNV_ERR_NOT_FOUND (no machine, or no such input), LNV_ERR_INVALID_ARGUMENT (another type, not finite, a
        trigger, or, but for a Float, not a value for a property that follows it), LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY (a String).
@ownership Copies `*value`.
@thread owner-thread
@stability experimental

#### `lnv_node_machine_set_bool`

```c
LNV_API LnvResult lnv_node_machine_set_bool(LnvUi *ui, LnvNode node, const char *input, bool value);
```

lnv_node_machine_set with a Bool. @return As there. @ownership None. @thread owner-thread @stability experimental

#### `lnv_node_machine_set_number`

```c
LNV_API LnvResult lnv_node_machine_set_number(LnvUi *ui, LnvNode node, const char *input, float value);
```

lnv_node_machine_set with a Float. @return As there. @ownership None. @thread owner-thread @stability experimental

#### `lnv_node_machine_fire`

```c
LNV_API LnvResult lnv_node_machine_fire(LnvUi *ui, LnvNode node, const char *trigger);
```

Fire a trigger. The next update looks for a transition with it, once: if none is possible then, it is forgotten.
@return LNV_OK, LNV_ERR_NOT_FOUND, LNV_ERR_INVALID_ARGUMENT (not a trigger), LNV_ERR_LIMIT_EXCEEDED (LNV_MACHINE_MAX_FIRED wait
        already), LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
@ownership None.
@thread owner-thread
@stability experimental

#### `lnv_node_machine_go`

```c
LNV_API LnvResult lnv_node_machine_go(LnvUi *ui, LnvNode node, const char *state);
```

Go to `state` in the next update, whatever the conditions say, with the timing of the first transition from the current state to it
(or the one of the description). Then the conditions are looked at as always, so this is for machines without conditions. The
last call before the update counts. The current state: nothing happens.
@return LNV_OK, LNV_ERR_NOT_FOUND, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
@ownership None.
@thread owner-thread
@stability experimental

#### `lnv_node_machine_settle`

```c
LNV_API LnvResult lnv_node_machine_settle(LnvUi *ui, LnvNode node);
```

Take the transitions that are possible now, with the inputs as they are, and show the result at once: for a row of a list that
shows another item, for pictures and tests. The events come with the next update. Triggers that wait are forgotten.
@return LNV_OK, LNV_ERR_NOT_FOUND, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
@ownership None.
@thread owner-thread
@stability experimental

#### `lnv_node_machine_state`

```c
LNV_API const char *lnv_node_machine_state(const LnvUi *ui, LnvNode node);
```

The name of the state `node` is in, or NULL without a machine.
@return Borrowed from the machine: valid as long as `node` has it.
@ownership Pure query.
@thread owner-thread
@stability experimental

## `lunivect/ui_pickers.h`

Lunivect UI - choosing dates, times and colors (RFC-0041 §5..§8). FontPicker has only properties, and needs nothing from here.
SPDX-License-Identifier: MIT

How a language writes dates is not known here: call lnv_app_set_date_language once (or lnv_ui_set_date_style with your own
style), otherwise the controls use English names and the order of ISO 8601.
@stability experimental

#### `lnv_ui_set_date_style`

```c
LNV_API LnvResult lnv_ui_set_date_style(LnvUi *ui, const LnvDateStyle *style);
```

How the date controls of `ui` write dates; they are laid out again. Without this call they use lnv_date_style_default().
The `lang` property does not change it.
@param style NULL: back to the default.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (a string is NULL, not UTF-8 or longer than 256 bytes; a pattern lacks a part or
        has an unknown letter; `date` has names), LNV_ERR_PRECONDITION (the UI can only be read now),
        LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD. On error the style that was there stays.
@ownership Copies `style` and its strings.
@thread ui-thread
@stability experimental

### Calendar

#### `LnvCalendarDayFlags`

```c
typedef uint32_t LnvCalendarDayFlags;
```

```c
#define LNV_CALENDAR_DAY_DISABLED    0x01u   /* cannot be chosen; the keyboard can still go there */
#define LNV_CALENDAR_DAY_MARKED      0x02u   /* a dot below the number */
#define LNV_CALENDAR_DAY_IN_RANGE    0x04u   /* a band behind the number */
#define LNV_CALENDAR_DAY_RANGE_START 0x08u   /* filled like the chosen day; the band begins here */
#define LNV_CALENDAR_DAY_RANGE_END   0x10u
```

#### `LnvCalendarDayFlagsFn`

```c
typedef LnvCalendarDayFlags (*LnvCalendarDayFlagsFn)(void *user, LnvDate date);
```

What is special about `date`. Called for the 42 days that are shown, once when another month appears and once after
lnv_calendar_days_changed. It only reads: the UI cannot be changed in here.

#### `lnv_calendar_set_day_flags`

```c
LNV_API LnvResult lnv_calendar_set_day_flags(LnvUi *ui, LnvNode node, LnvCalendarDayFlagsFn fn, void *user);
```

Set or remove (`fn` NULL) the function that marks and disables days.
@param node A Calendar, or a DateTimePicker, which uses it for the calendar that it opens.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not such a control), LNV_ERR_PRECONDITION (the UI can only be read now),
        LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
@ownership Borrows `user`; it must live as long as the function is set.
@thread ui-thread
@stability experimental

#### `lnv_calendar_days_changed`

```c
LNV_API LnvResult lnv_calendar_days_changed(LnvUi *ui, LnvNode node);
```

Ask for the flags of the days again. May be called in the function itself: the next update asks again, so a program can
begin to load a month when it is first asked for it.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
@ownership Borrows `ui`.
@thread ui-thread
@stability experimental

#### `lnv_calendar_set_date`

```c
LNV_API LnvResult lnv_calendar_set_date(LnvUi *ui, LnvNode node, const LnvDate *date);
```

Set the chosen day, as the `date` property does. Raises no event.
@param date NULL: none.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not a Calendar, not a valid date), LNV_ERR_PRECONDITION, LNV_ERR_STALE_HANDLE,
        LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD. On error the day that was chosen stays.
@ownership Borrows `date` for the call.
@thread ui-thread
@stability experimental

#### `lnv_calendar_get_date`

```c
LNV_API LnvResult lnv_calendar_get_date(const LnvUi *ui, LnvNode node, LnvDate *out_date);
```

Read the chosen day.
@param out_date All zero if none is chosen.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
@ownership Writes to caller-provided `out_date`.
@thread ui-thread
@stability experimental

### DateTimePicker

#### `lnv_date_time_picker_set_value`

```c
LNV_API LnvResult lnv_date_time_picker_set_value(LnvUi *ui, LnvNode node, const LnvDateTime *value);
```

Set the value, as the `dateTime` property does. The parts that the control does not show are ignored. Raises no event.
@param value NULL: none.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not a DateTimePicker, a part that it shows is not valid),
        LNV_ERR_PRECONDITION (the UI can only be read now), LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY,
        LNV_ERR_WRONG_THREAD. On error the value that was there stays.
@ownership Borrows `value` for the call.
@thread ui-thread
@stability experimental

#### `lnv_date_time_picker_get_value`

```c
LNV_API LnvResult lnv_date_time_picker_get_value(const LnvUi *ui, LnvNode node, LnvDateTime *out_value, bool *out_has_value);
```

Read the value, without what the user has begun to type.
@param out_value The parts that the control does not show are zero.
@param out_has_value false: there is none, and `*out_value` is zero. Midnight is a value.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
@ownership Writes to the outputs of the caller.
@thread ui-thread
@stability experimental

### ColorPicker and ColorWell

```c
#define LNV_COLOR_PICKER_MAX_SWATCHES 64u
```

#### `lnv_color_picker_set_swatches`

```c
LNV_API LnvResult lnv_color_picker_set_swatches(LnvUi *ui, LnvNode node, const LnvColor8 *colors, uint32_t count);
```

The row of colors to choose from, such as those of the document. None at first.
@param node A ColorPicker, or a ColorWell, which uses them for the panel that it opens.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not such a control, `colors` is NULL with a count), LNV_ERR_LIMIT_EXCEEDED,
        LNV_ERR_PRECONDITION (the UI can only be read now), LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY,
        LNV_ERR_WRONG_THREAD. On error the colors that were there stay.
@ownership Copies `colors`.
@thread ui-thread
@stability experimental

## `lunivect/ui_pro.h`

Lunivect UI Pro - Phase 5 built-in professional widgets (T5-UI-05..07, RFC-0023).
SPDX-License-Identifier: MIT

@stability experimental

### TextArea (RFC-0023 §2.1)

```c
#define LNV_TEXT_AREA_MAX_BYTES (64u << 20) /* 64 MiB hard cap */
#define LNV_TEXT_AREA_MAX_LINES 1000000u    /* 1,000,000 logical lines hard cap */
```

#### `lnv_text_area_set_text`

```c
LNV_API LnvResult lnv_text_area_set_text(LnvUi *ui, LnvNode node, const char *utf8, size_t len);
```

Replace the entire TextArea document with `utf8[0..len-1]`.
Invalid UTF-8 bytes are sanitized to U+FFFD; truncates at code-point boundaries if maxLength > 0.
@thread ui-thread
@ownership Borrows `ui` and `utf8` (copied into internal line storage).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE,
        LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_text_area_byte_length`

```c
LNV_API LnvResult lnv_text_area_byte_length(const LnvUi *ui, LnvNode node, size_t *out_len);
```

Query the current UTF-8 byte length of the TextArea document.
@thread ui-thread
@ownership Borrows `ui`; writes `*out_len`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_text_area_get_text`

```c
LNV_API LnvResult lnv_text_area_get_text(const LnvUi *ui, LnvNode node, size_t byte_offset,
                                         char *out_buf, size_t buf_cap, size_t *out_written);
```

Copy UTF-8 bytes starting at `byte_offset` into `out_buf` (always NUL-terminated when `buf_cap > 0`).
Copies up to `min(remaining, buf_cap - 1)` bytes rounded down to a UTF-8 codepoint boundary, writes
the actual copied byte count (excluding NUL) to `*out_written`, and returns `LNV_ERR_LIMIT_EXCEEDED`
when truncated (including `buf_cap == 0`, which writes `0`). Use `lnv_text_area_byte_length()` to
query total length and advance `byte_offset` to read large documents in chunks.
@thread ui-thread
@ownership Borrows `ui`; writes into caller-owned `out_buf` and `*out_written`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (including `byte_offset > doc_len`), LNV_ERR_STALE_HANDLE,
        LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_text_area_get_selection`

```c
LNV_API LnvResult lnv_text_area_get_selection(const LnvUi *ui, LnvNode node, LnvTextRange *out_range);
```

Get the current selection/caret UTF-8 byte range.
@thread ui-thread
@ownership Borrows `ui`; writes `*out_range`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_text_area_set_selection`

```c
LNV_API LnvResult lnv_text_area_set_selection(LnvUi *ui, LnvNode node, LnvTextRange range);
```

Set the current selection/caret UTF-8 byte range (must lie on valid code-point boundaries). The caret is at `end_byte`.
UINT32_MAX is the end of the text, so {0, UINT32_MAX} selects all of it.
@thread ui-thread
@ownership Borrows `ui`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE, or
        LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_text_field_get_selection`

```c
LNV_API LnvResult lnv_text_field_get_selection(const LnvUi *ui, LnvNode node, LnvTextRange *out_range);
```

What is selected in a TextField, in bytes of its `text`, also if that is a password; start_byte == end_byte: only the caret.
@thread ui-thread
@ownership Borrows `ui`; writes `*out_range`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (also for a node that is no TextField), LNV_ERR_STALE_HANDLE, or
        LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_text_field_set_selection`

```c
LNV_API LnvResult lnv_text_field_set_selection(LnvUi *ui, LnvNode node, LnvTextRange range);
```

Select text in a TextField, as lnv_text_area_set_selection does in a TextArea. Whether it has the focus makes no difference:
for a field that is about to be edited call lnv_node_focus as well, before this or after it. What an input method has not
finished yet is dropped.
@thread ui-thread
@ownership Borrows `ui`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (beyond the text, within a character, start after end, no TextField),
        LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_text_area_replace_range`

```c
LNV_API LnvResult lnv_text_area_replace_range(LnvUi *ui, LnvNode node, LnvTextRange range,
                                              const char *utf8, size_t len);
```

Replace the UTF-8 byte range `range` with `utf8[0..len-1]` as a single undoable edit.
@thread ui-thread
@ownership Borrows `ui` and `utf8` (copied into internal line storage).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE,
        LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_text_area_scroll_to_line`

```c
LNV_API LnvResult lnv_text_area_scroll_to_line(LnvUi *ui, LnvNode node, uint32_t line_index);
```

Scroll the TextArea viewport so logical `line_index` is visible.
@thread ui-thread
@ownership Borrows `ui`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE, or
        LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_text_area_undo`

```c
LNV_API LnvResult lnv_text_area_undo(LnvUi *ui, LnvNode node);
```

Undo the most recent edit in the TextArea undo stack.
@thread ui-thread
@ownership Borrows `ui`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE, or
        LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_text_area_redo`

```c
LNV_API LnvResult lnv_text_area_redo(LnvUi *ui, LnvNode node);
```

Redo the most recently undone edit in the TextArea undo stack.
@thread ui-thread
@ownership Borrows `ui`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE, or
        LNV_ERR_WRONG_THREAD.
@stability experimental

### ComboBox (RFC-0023 §2.2)

#### `lnv_combo_box_set_model`

```c
LNV_API LnvResult lnv_combo_box_set_model(LnvUi *ui, LnvNode node, LnvListModel *model,
                                          LnvResult (*format_item)(void *user, const LnvListModel *model,
                                                                   uint32_t index, LnvStrBuf *out),
                                          void *user);
```

Bind a `LnvListModel` data source to a ComboBox (replaces any previous model or item array).
What was selected in the previous data is not selected any more. If nothing was, `selectedIndex`, or the text of an
editable box, that was set before the rows were there selects its row as soon as the model has it. LNV_ERR_OUT_OF_MEMORY
can come from that too; the model is the new one then, and its next change tries again.
`format_item` and the `count` of the model only read: while one of them runs, nodes and properties cannot be changed
(LNV_ERR_PRECONDITION), as during layout and draw. A model may change in them, also this one; what follows from that is
done in the next lnv_ui_update.
@thread ui-thread
@ownership Borrows `ui`, `model`, and `user` (`model` and `user` must outlive binding).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE (also if the application destroyed `node` in
        something that this called), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_PRECONDITION (layout/draw, or see above), or
        LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_combo_box_set_items`

```c
LNV_API LnvResult lnv_combo_box_set_items(LnvUi *ui, LnvNode node,
                                          const char *const *utf8_items, uint32_t count);
```

Replace ComboBox items with a deep copy of `utf8_items[0..count-1]` (replaces any bound model).
Passing `(ui, node, NULL, 0)` clears all items, and with them the selection: to replace items, do not clear them first.
An item that is selected stays so if there still is one at its index. If nothing is, `selectedIndex`, or the text of an
editable box, that was set before there were items selects its item now. LNV_ERR_OUT_OF_MEMORY can come from that too;
the items are the new ones then.
@thread ui-thread
@ownership Borrows `ui` and `utf8_items` (copied into ui-owned storage).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, LNV_ERR_STALE_HANDLE (also if the application
        destroyed `node` in something that this called), LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY,
        LNV_ERR_PRECONDITION (layout/draw, or in a function that formats an item), or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_combo_box_set_open`

```c
LNV_API LnvResult lnv_combo_box_set_open(LnvUi *ui, LnvNode node, bool open);
```

Open or close the ComboBox dropdown popup list.
@thread ui-thread
@ownership Borrows `ui`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE (also if the application destroyed `node` in
        something that this called), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_PRECONDITION (layout/draw, or in a function
        that formats an item), or LNV_ERR_WRONG_THREAD.
@stability experimental

### Toast (RFC-0023 §2.3 & §11)

#### `LnvToastSeverity`

```c
typedef uint32_t LnvToastSeverity;
```

```c
#define LNV_TOAST_INFO    0u
#define LNV_TOAST_SUCCESS 1u
#define LNV_TOAST_WARNING 2u
#define LNV_TOAST_ERROR   3u
```

```c
#define LNV_TOAST_LIVE_AUTO UINT32_MAX
```

Sentinel: choose LNV_LIVE_ASSERTIVE for error severity, LNV_LIVE_POLITE otherwise.

#### `LnvToastEventArgs`

```c
typedef struct LnvToastEventArgs {
    uint32_t size;
    uint32_t reason;
    uint64_t toast_id;
} LnvToastEventArgs;
```

Event payload for `LNV_UI_EVENT_TOAST_ACTION` and Toast `LNV_UI_EVENT_CLOSE` (RFC-0023 §11).
`reason` is populated on `LNV_UI_EVENT_CLOSE` (0=timeout, 1=user, 2=action, 3=api, 4=evicted);
`reason` is 0 on `LNV_UI_EVENT_TOAST_ACTION`.
@stability experimental

#### `LnvToastDesc`

```c
typedef struct LnvToastDesc {
    uint32_t size;
    LnvToastSeverity severity;
    const char *title_utf8;    /* optional */
    const char *message_utf8;  /* required */
    const char *action_label;  /* optional action button label */
    uint32_t duration_ms;      /* 0 = persistent until dismissed */
    bool dismissible;
    LnvLiveRegion live_region; /* default LNV_TOAST_LIVE_AUTO; LNV_LIVE_OFF (0u) = silent */
} LnvToastDesc;
```

#### `lnv_toast_desc_default`

```c
LNV_INLINE LnvToastDesc lnv_toast_desc_default(void)
;
```

#### `lnv_toast_host_push`

```c
LNV_API LnvResult lnv_toast_host_push(LnvUi *ui, LnvNode host, const LnvToastDesc *desc,
                                      uint64_t *out_toast_id);
```

Push a toast notification into a Toast host node and optionally return its unique ID.
When `maxVisible` is exceeded, evicts the oldest non-error toast (or oldest overall) and emits
`LNV_UI_EVENT_CLOSE` with `LnvToastEventArgs::reason == 4` (evicted).
@thread ui-thread
@ownership Borrows `ui` and `desc` strings (copied into ui-owned storage); writes `*out_toast_id` if non-NULL.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, LNV_ERR_STALE_HANDLE, LNV_ERR_LIMIT_EXCEEDED,
        LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD. LNV_OK says that the work was done: an event handler may
        have destroyed `host` since.
@stability experimental

#### `lnv_toast_host_dismiss`

```c
LNV_API LnvResult lnv_toast_host_dismiss(LnvUi *ui, LnvNode host, uint64_t toast_id);
```

Dismiss a specific active or queued toast notification by ID, emitting `LNV_UI_EVENT_CLOSE`
with `LnvToastEventArgs::reason == 3` (API dismiss).
@thread ui-thread
@ownership Borrows `ui`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE,
        LNV_ERR_NOT_FOUND, or LNV_ERR_WRONG_THREAD. LNV_OK says that the work was done: an event handler may have
        destroyed `host` since.
@stability experimental

#### `lnv_toast_host_clear`

```c
LNV_API LnvResult lnv_toast_host_clear(LnvUi *ui, LnvNode host);
```

Dismiss and clear all active and queued toast notifications in `host`.
@thread ui-thread
@ownership Borrows `ui`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE, or
        LNV_ERR_WRONG_THREAD. LNV_OK says that the work was done: an event handler may have destroyed `host` since.
@stability experimental

### SpinBox (RFC-0023 §8.1)

#### `lnv_spin_box_set_value`

```c
LNV_API LnvResult lnv_spin_box_set_value(LnvUi *ui, LnvNode node, double value);
```

Set the SpinBox numeric value (clamped to `[min, max]`; NaN falls back to `min`).
Updates state and synced Float property without dispatching `onChange` (matches Slider).
@thread ui-thread
@ownership Borrows `ui`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_spin_box_get_value`

```c
LNV_API LnvResult lnv_spin_box_get_value(const LnvUi *ui, LnvNode node, double *out_value);
```

Read the current SpinBox double-precision value.
@thread ui-thread
@ownership Borrows `ui`; writes `*out_value`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_spin_box_set_range`

```c
LNV_API LnvResult lnv_spin_box_set_range(LnvUi *ui, LnvNode node,
                                         double min_val, double max_val,
                                         double step, int32_t decimals);
```

Configure SpinBox range, step, and display decimal places (`0..15`).
Requires `isfinite(min_val)`, `isfinite(max_val)`, `min_val <= max_val`, `isfinite(step)`,
`step > 0.0`, and `0 <= decimals <= 15`; otherwise returns `LNV_ERR_INVALID_ARGUMENT` without
mutating state. Re-clamps current value to `[min_val, max_val]` without dispatching `onChange`.
@thread ui-thread
@ownership Borrows `ui`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE, or
        LNV_ERR_WRONG_THREAD.
@stability experimental

### Read-Only RichText (RFC-0023 §8.2)

```c
#define LNV_RICH_TEXT_MAX_SPANS 65536u
#define LNV_RICH_TEXT_MAX_BYTES LNV_UI_MAX_STRING_BYTES
```

#### `LnvRichTextStyleFlags`

```c
typedef uint32_t LnvRichTextStyleFlags;
```

```c
#define LNV_RICH_TEXT_BOLD          0x1u
#define LNV_RICH_TEXT_ITALIC        0x2u
#define LNV_RICH_TEXT_UNDERLINE     0x4u
#define LNV_RICH_TEXT_STRIKETHROUGH 0x8u
#define LNV_RICH_TEXT_CUSTOM_COLOR  0x10u
```

#### `LnvRichTextSpan`

```c
typedef struct LnvRichTextSpan {
    const char *text_utf8;          /* valid UTF-8; NULL allowed only when text_len == 0 */
    uint32_t text_len;              /* byte length (0 -> empty span) */
    LnvRichTextStyleFlags style;
    LnvColor8 color;                /* used when LNV_RICH_TEXT_CUSTOM_COLOR is set */
    float font_scale;               /* NaN or <= 0.0f -> 1.0f; clamped to [0.1f, 16.0f] */
    uint64_t link_id;               /* 0 = plain text; non-zero = focusable/clickable link */
} LnvRichTextSpan;
```

#### `LnvRichTextLinkFn`

```c
typedef void (*LnvRichTextLinkFn)(void *user, LnvUi *ui, LnvNode node, uint64_t link_id);
```

#### `lnv_rich_text_set_spans`

```c
LNV_API LnvResult lnv_rich_text_set_spans(LnvUi *ui, LnvNode node,
                                          const LnvRichTextSpan *spans, uint32_t count);
```

Replace the RichText node's content with a deep copy of `spans[0..count-1]`.
Validates UTF-8 and enforces span/byte limits atomically before mutating state.
Passing `(ui, node, NULL, 0)` clears the content.
@thread ui-thread
@ownership Copies all span text and metadata into ui-owned storage; caller retains ownership of `spans`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, LNV_ERR_PRECONDITION (layout/draw),
        LNV_ERR_STALE_HANDLE, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_rich_text_set_link_callback`

```c
LNV_API LnvResult lnv_rich_text_set_link_callback(LnvUi *ui, LnvNode node,
                                                  LnvRichTextLinkFn fn, void *user);
```

Set or clear the callback invoked when a link span (`link_id != 0`) is clicked or activated via Enter.
Callback obeys UI reentry rules (may destroy node or mutate spans).
@thread ui-thread
@ownership Borrows `ui` and `user` (`user` must outlive callback registration or be cleared with `fn=NULL`).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE, or
        LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_rich_text_get_plain_text`

```c
LNV_API LnvResult lnv_rich_text_get_plain_text(const LnvUi *ui, LnvNode node,
                                               char *out_buf, size_t buf_cap, size_t *out_len);
```

Copy concatenated plain UTF-8 text into caller buffer (NUL-terminated when `buf_cap > 0`).
Copies up to `min(total, buf_cap - 1)` bytes rounded down to a UTF-8 codepoint boundary, writes
the actual copied byte count (excluding NUL) into `*out_len`, and returns `LNV_ERR_LIMIT_EXCEEDED`
when truncated (including `buf_cap == 0`, which writes `0`).
@thread ui-thread
@ownership Borrows `ui`; writes into caller-owned `out_buf` and `*out_len`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_LIMIT_EXCEEDED,
        or LNV_ERR_WRONG_THREAD.
@stability experimental

### TreeView & LnvTreeModel (RFC-0023 §2.4)

```c
#define LNV_TREE_ROOT_ID          0ull
#define LNV_TREE_MAX_DEPTH        256u
#define LNV_TREE_MAX_VISIBLE_ROWS 10000000u
```

```c
#define LNV_TREE_CHANGE_RESET           0u
#define LNV_TREE_CHANGE_CHILDREN_INSERT 1u
#define LNV_TREE_CHANGE_CHILDREN_REMOVE 2u
#define LNV_TREE_CHANGE_NODE_UPDATE     3u
```

#### `LnvTreeModel`

```c
typedef struct LnvTreeModel LnvTreeModel;
```

#### `LnvTreeChange`

```c
typedef struct LnvTreeChange {
    uint32_t kind;
    uint64_t parent_id;
    uint32_t index;
    uint32_t count;
} LnvTreeChange;
```

#### `LnvTreeModelChangedFn`

```c
typedef void (*LnvTreeModelChangedFn)(void *user, const LnvTreeChange *change);
```

#### `LnvTreeModelVtbl`

```c
typedef struct LnvTreeModelVtbl {
    uint32_t size;
    uint32_t (*child_count)(const LnvTreeModel *model, uint64_t parent_id);
    uint64_t (*child_id)(const LnvTreeModel *model, uint64_t parent_id, uint32_t child_index);
    bool (*has_children)(const LnvTreeModel *model, uint64_t node_id);
    uint32_t (*item_view_type)(const LnvTreeModel *model, uint64_t node_id);
    LnvResult (*subscribe)(LnvTreeModel *model, LnvTreeModelChangedFn fn, void *user, uint64_t *out_token);
    void (*unsubscribe)(LnvTreeModel *model, uint64_t token);
} LnvTreeModelVtbl;
```

What a tree asks its model, at any time on the thread of the UI, also during the layout.
Query callbacks (`child_count`, `child_id`, `has_children`, `item_view_type`) must not mutate the model or emit change
notifications; defer model changes to an event handler or the next update.
`subscribe`: as in LnvListModelVtbl, call `fn` only when something has really changed; a tree whose model does so
each time it is asked logs a warning once.
@stability experimental

#### `lnv_tree_model_vtbl_default`

```c
LNV_INLINE LnvTreeModelVtbl lnv_tree_model_vtbl_default(void)
;
```

@thread any-thread @ownership None. @return A zeroed LnvTreeModelVtbl with `size` set. @stability experimental

#### `LnvTreeModel`

```c
struct LnvTreeModel {
    const LnvTreeModelVtbl *vtbl;
};
```

#### `LnvTreeViewDelegate`

```c
typedef struct LnvTreeViewDelegate {
    uint32_t size;
    LnvResult (*create_item)(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out_node);
    void (*bind_item)(LnvUi *ui, LnvNode item_node, const LnvTreeModel *model,
                      uint64_t node_id, uint32_t depth, bool expanded, bool has_children, void *user);
    void (*unbind_item)(LnvUi *ui, LnvNode item_node, uint64_t node_id, void *user);
    void *user;
} LnvTreeViewDelegate;
```

Item factory and binding delegate for `TreeView` (RFC-0023 §2.4).

`TreeView` draws its own expand/collapse chevron arrows and indentation per `depth`; do not add
`[+]`/`[-]` text prefixes inside bound item labels. Row height is controlled by `LNV_PROP_ITEM_EXTENT`
(default 28 DIP), not `LNV_PROP_ROW_HEIGHT`.
Events: `onSelectionChange` passes `LnvListSelectionEventArgs` (`primary_index` = flattened visible
row index or `LNV_LIST_NO_INDEX`); `onItemActivate` (Enter) passes `LnvListItemEventArgs` (`index` =
flattened visible row index, `key` = `node_id`).
Errors of `create_item` are treated as those of `LnvListViewDelegate`. If the memory runs out while the model is read again,
lnv_ui_update returns LNV_ERR_OUT_OF_MEMORY as well, the rows stay as they were, and the next update reads it once more.
Delegate callbacks (`create_item`, `bind_item`, `unbind_item`) must not mutate the model or emit change notifications;
defer model changes to an event handler or the next update.

#### `lnv_tree_view_delegate_default`

```c
LNV_INLINE LnvTreeViewDelegate lnv_tree_view_delegate_default(void)
;
```

#### `lnv_tree_view_set_model`

```c
LNV_API LnvResult lnv_tree_view_set_model(LnvUi *ui, LnvNode tree_view, LnvTreeModel *model);
```

Attach or detach a hierarchical tree model (`NULL` clears).
@thread ui-thread
@ownership Borrows `ui` and `model` (`model` must outlive attachment or be cleared before destroy).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA (cycle or exceeds max depth), LNV_ERR_LIMIT_EXCEEDED (more
        than LNV_TREE_MAX_VISIBLE_ROWS visible nodes), LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE (also if
        the application destroyed `tree_view` in something that this called), LNV_ERR_OUT_OF_MEMORY, or
        LNV_ERR_WRONG_THREAD. If `subscribe` fails, the model before stays; if reading the nodes fails, `model` is
        attached: the tree shows what is right of it, or the first LNV_TREE_MAX_VISIBLE_ROWS nodes, and without memory it
        is read again at the next update.
@stability experimental

#### `lnv_tree_view_set_delegate`

```c
LNV_API LnvResult lnv_tree_view_set_delegate(LnvUi *ui, LnvNode tree_view, const LnvTreeViewDelegate *delegate);
```

Set or clear the item recycling delegate (`NULL` clears).
@thread ui-thread
@ownership Borrows `ui` and copies `delegate` struct; caller retains ownership of `delegate->user`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE (also if the
        application destroyed `tree_view` in something that this called), or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_tree_view_expand`

```c
LNV_API LnvResult lnv_tree_view_expand(LnvUi *ui, LnvNode tree_view, uint64_t node_id);
```

Expand `node_id` in `tree_view`, incrementally splicing its visible descendants (cycle-safe).
@thread ui-thread
@ownership Borrows `ui`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, LNV_ERR_LIMIT_EXCEEDED (more than
        LNV_TREE_MAX_VISIBLE_ROWS nodes would be visible), LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE (also
        if the application destroyed `tree_view` in something that this called), LNV_ERR_OUT_OF_MEMORY, or
        LNV_ERR_WRONG_THREAD. After an error `node_id` is as it was.
@stability experimental

#### `lnv_tree_view_collapse`

```c
LNV_API LnvResult lnv_tree_view_collapse(LnvUi *ui, LnvNode tree_view, uint64_t node_id);
```

Collapse `node_id` in `tree_view`, incrementally removing its visible descendants.
@thread ui-thread
@ownership Borrows `ui`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE (also if the
        application destroyed `tree_view` in something that this called), or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_tree_view_is_expanded`

```c
LNV_API LnvResult lnv_tree_view_is_expanded(const LnvUi *ui, LnvNode tree_view, uint64_t node_id,
                                            bool *out_expanded);
```

Query whether `node_id` is currently expanded in `tree_view`.
@thread ui-thread
@ownership Borrows `ui`; writes `*out_expanded`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_tree_view_visible_count`

```c
LNV_API LnvResult lnv_tree_view_visible_count(const LnvUi *ui, LnvNode tree_view, uint32_t *out_count);
```

Query the current flattened visible row count in `tree_view`.
@thread ui-thread
@ownership Borrows `ui`; writes `*out_count`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE (also if the application destroyed `tree_view` in
        something that this called), LNV_ERR_OUT_OF_MEMORY (the model has changed and could not be read), or
        LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_tree_view_get_visible_node`

```c
LNV_API LnvResult lnv_tree_view_get_visible_node(const LnvUi *ui, LnvNode tree_view,
                                                 uint32_t visible_index, uint64_t *out_node_id,
                                                 uint32_t *out_depth);
```

Read visible row `visible_index` node ID and depth.
@thread ui-thread
@ownership Borrows `ui`; writes `*out_node_id` and optional `*out_depth`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_STALE_HANDLE (also if the application
        destroyed `tree_view` in something that this called), LNV_ERR_OUT_OF_MEMORY (the model has changed and could not be
        read), or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_tree_view_select_node`

```c
LNV_API LnvResult lnv_tree_view_select_node(LnvUi *ui, LnvNode tree_view, uint64_t node_id, bool clear_others);
```

Select `node_id` in `tree_view` (0 clears selection when `clear_others` is true).
@thread ui-thread
@ownership Borrows `ui`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE (also if the
        application destroyed `tree_view` in something that this called), LNV_ERR_OUT_OF_MEMORY, or
        LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_tree_view_get_selected`

```c
LNV_API LnvResult lnv_tree_view_get_selected(const LnvUi *ui, LnvNode tree_view,
                                             uint64_t *out_ids, uint32_t max_ids, uint32_t *out_total);
```

Copy selected `node_id`s into caller buffer; `*out_total` receives total selected count.
@thread ui-thread
@ownership Borrows `ui`; writes into caller-owned `out_ids` and `*out_total`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@stability experimental

### TableView & Background Sort Contract (RFC-0023 §2.5)

```c
#define LNV_TABLE_MAX_COLUMNS 256u
```

#### `LnvSortDirection`

```c
typedef uint32_t LnvSortDirection;
```

```c
#define LNV_SORT_NONE 0u
#define LNV_SORT_ASC  1u
#define LNV_SORT_DESC 2u
```

#### `LnvTableColumnDesc`

```c
typedef struct LnvTableColumnDesc {
    uint32_t size;
    uint32_t column_id;
    const char *title_utf8;
    float width_dip;
    float min_width_dip;
    float max_width_dip; /* 0 = unlimited */
    bool resizable;
    bool sortable;
    bool hidden;
    LnvTextAlign align;
} LnvTableColumnDesc;
```

#### `lnv_table_column_desc_default`

```c
LNV_INLINE LnvTableColumnDesc lnv_table_column_desc_default(void)
;
```

#### `LnvTableCellDelegate`

```c
typedef struct LnvTableCellDelegate {
    uint32_t size;
    LnvResult (*create_cell)(LnvUi *ui, uint32_t column_id, void *user, LnvNode *out_node);
    void (*bind_cell)(LnvUi *ui, LnvNode cell_node, const LnvListModel *model,
                      uint32_t row_index, uint32_t column_id, void *user);
    void (*unbind_cell)(LnvUi *ui, LnvNode cell_node, uint32_t column_id, void *user);
    void *user;
} LnvTableCellDelegate;
```

Cell factory and binding delegate for `TableView`. Errors of `create_cell` are treated as those of `LnvListViewDelegate`.
Delegate callbacks (`create_cell`, `bind_cell`, `unbind_cell`) must not mutate the model or emit change notifications;
defer model changes to an event handler or the next update.

#### `lnv_table_cell_delegate_default`

```c
LNV_INLINE LnvTableCellDelegate lnv_table_cell_delegate_default(void)
;
```

#### `LnvTableSortRequestArgs`

```c
typedef struct LnvTableSortRequestArgs {
    uint32_t column_id;
    LnvSortDirection direction;
    uint64_t sort_epoch;
} LnvTableSortRequestArgs;
```

#### `LnvTableSortCmpFn`

```c
typedef int (*LnvTableSortCmpFn)(uint32_t a_row, uint32_t b_row, void *user);
```

#### `LnvTableSortDoneFn`

```c
typedef void (*LnvTableSortDoneFn)(void *user, LnvResult status, uint64_t expected_epoch);
```

#### `LnvTableColumnState`

```c
typedef struct LnvTableColumnState {
    uint32_t size;       /* = sizeof(LnvTableColumnState) */
    uint32_t column_id;
    float width_dip;
    bool hidden;
} LnvTableColumnState;
```

#### `lnv_table_column_state_default`

```c
LNV_INLINE LnvTableColumnState lnv_table_column_state_default(void)
;
```

#### `lnv_table_view_set_columns`

```c
LNV_API LnvResult lnv_table_view_set_columns(LnvUi *ui, LnvNode table_view,
                                             const LnvTableColumnDesc *columns, uint32_t count);
```

Replace column definitions on `table_view` (validates unique `column_id` and width bounds atomically;
titles longer than `LNV_TABLE_MAX_TITLE_BYTES` are truncated on code-point boundaries).
@thread ui-thread
@ownership Borrows `ui` and copies `columns[0..count-1]`; caller retains ownership.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OVERFLOW, LNV_ERR_PRECONDITION
        (layout/draw), LNV_ERR_STALE_HANDLE (also if the application destroyed `table_view` in something that this
        called), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_table_view_get_column_states`

```c
LNV_API LnvResult lnv_table_view_get_column_states(const LnvUi *ui, LnvNode node,
                                                   LnvTableColumnState *out, uint32_t max,
                                                   uint32_t *out_total);
```

Query TableView column display order, widths, and visibility (RFC-0023 §11).
@thread ui-thread
@ownership Borrows `ui`; writes up to `max` entries to `out` and total column count to optional `*out_total`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_table_view_set_column_states`

```c
LNV_API LnvResult lnv_table_view_set_column_states(LnvUi *ui, LnvNode node,
                                                   const LnvTableColumnState *states, uint32_t count);
```

Update TableView column display order, widths, and visibility atomically (RFC-0023 §11).
Unknown column IDs are ignored; omitted existing columns stay in their prior relative order
after the listed columns. On validation or allocation failure, existing state is unchanged.
@thread ui-thread
@ownership Borrows `ui` and `states`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE (also if the
        application destroyed `node` in something that this called), LNV_ERR_OUT_OF_MEMORY, or
        LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_table_view_set_model`

```c
LNV_API LnvResult lnv_table_view_set_model(LnvUi *ui, LnvNode table_view, LnvListModel *model);
```

Attach or detach the underlying `LnvListModel` row source (`NULL` clears).
Model query callbacks must not mutate the model or emit change notifications; defer model changes to an event handler
or the next update.
@thread ui-thread
@ownership Borrows `ui` and `model`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE (also if the
        application destroyed `table_view` in something that this called), or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_table_view_set_delegate`

```c
LNV_API LnvResult lnv_table_view_set_delegate(LnvUi *ui, LnvNode table_view,
                                              const LnvTableCellDelegate *delegate);
```

Set or clear the cell recycling delegate (`NULL` clears). The old one gets all its cells back in `unbind_cell` before this
returns, and is not used any more afterwards.
@thread ui-thread
@ownership Borrows `ui` and copies `delegate`; caller retains `delegate->user`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw, or called from `unbind_cell` of the same table),
        LNV_ERR_STALE_HANDLE (also if the application destroyed `table_view` in something that this called), or
        LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_table_view_request_sort`

```c
LNV_API LnvResult lnv_table_view_request_sort(LnvUi *ui, LnvNode table_view,
                                              uint32_t column_id, LnvSortDirection dir,
                                              uint64_t *out_sort_epoch);
```

Request an asynchronous sort for `column_id` in `dir`, incrementing `sort_epoch` and raising
`LNV_UI_EVENT_SORT_REQUEST` (`LnvTableSortRequestArgs`) without blocking the UI thread.
Async sort workflow (RFC-0023 §2.5): handle `onSortRequest`, run `lnv_table_sort_index_async()`
off the UI thread (pass `LNV_CONTEXT_JOB_THREADS` on `LnvContextDesc` if no custom executor is
supplied), then post back to the UI thread and call `lnv_table_view_commit_sort()` with the same
`sort_epoch` (stale epochs are safely ignored).
@thread ui-thread
@ownership Borrows `ui`; writes optional `*out_sort_epoch`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION (layout/draw),
        LNV_ERR_STALE_HANDLE (also if the application destroyed `table_view` in something that this called), or
        LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_table_view_commit_sort`

```c
LNV_API LnvResult lnv_table_view_commit_sort(LnvUi *ui, LnvNode table_view,
                                             uint64_t sort_epoch, uint32_t column_id,
                                             LnvSortDirection dir, bool *out_committed);
```

Commit a completed background sort result if `sort_epoch` matches the latest requested epoch.
Stale epochs are ignored cleanly (`LNV_OK` returned, `*out_committed = false`); the same if the model has been replaced in
something that this called.
@thread ui-thread
@ownership Borrows `ui`; writes optional `*out_committed`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE (also if the
        application destroyed `table_view` in something that this called), or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_table_view_get_sort_state`

```c
LNV_API LnvResult lnv_table_view_get_sort_state(const LnvUi *ui, LnvNode table_view,
                                                uint32_t *out_column_id, LnvSortDirection *out_dir,
                                                uint64_t *out_epoch, bool *out_pending);
```

Query active/pending sort state on `table_view`.
@thread ui-thread
@ownership Borrows `ui`; writes optional outputs.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_table_view_set_selected_row`

```c
LNV_API LnvResult lnv_table_view_set_selected_row(LnvUi *ui, LnvNode table_view,
                                                  uint32_t row_index, bool clear_others);
```

Select or clear rows on `table_view`.
@thread ui-thread
@ownership Borrows `ui`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE (also if the
        application destroyed `table_view` in something that this called), LNV_ERR_OUT_OF_MEMORY, or
        LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_table_view_get_selected_rows`

```c
LNV_API LnvResult lnv_table_view_get_selected_rows(const LnvUi *ui, LnvNode table_view,
                                                   uint32_t *out_rows, uint32_t max_rows,
                                                   uint32_t *out_total);
```

Copy selected row indices into caller buffer; `*out_total` receives total selected count.
@thread ui-thread
@ownership Borrows `ui`; writes into caller-owned `out_rows` and `*out_total`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE (also if the application destroyed `table_view` in
        something that this called), or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_table_sort_index_async`

```c
LNV_API LnvResult lnv_table_sort_index_async(const LnvJobExecutor *executor, LnvJobGroup *group,
                                             const LnvAllocator *allocator,
                                             uint32_t *indices, uint32_t *scratch, uint32_t count,
                                             LnvTableSortCmpFn cmp, void *cmp_user,
                                             const LnvAtomicU64 *cancel_epoch, uint64_t expected_epoch,
                                             LnvTableSortDoneFn on_done, void *done_user);
```

Sort `indices[0..count-1]` off the UI thread via `executor` using stable merge sort with
cooperative cancellation (`*cancel_epoch != expected_epoch`).
Calls `on_done` on the worker when finished or cancelled (`LNV_ERR_PRECONDITION`).
Passing `NULL` for `allocator` falls back to `lnv_default_allocator()`.
@thread any
@ownership Borrows `executor`, `allocator` (must be thread-safe and outlive the job), `indices`,
           `scratch` (must have `count` elements), `cancel_epoch`, and `user` until `on_done`
           returns or `lnv_job_group_wait` completes.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, or submission error from `executor`.
@stability experimental

### PropertyGrid & LnvPropertySource (RFC-0023 §2.6)

#### `LnvPropertySource`

```c
typedef struct LnvPropertySource LnvPropertySource;
```

#### `LnvPropertyEntry`

```c
typedef struct LnvPropertyEntry {
    uint32_t size;                 /* = sizeof(LnvPropertyEntry) */
    uint32_t id;
    const char *group_utf8;        /* NULL = default group */
    const char *name_utf8;
    const char *display_name_utf8; /* optional; NULL uses name_utf8 */
    const char *description_utf8;  /* optional tooltip / accessible description */
    LnvValueType type;
    bool read_only;
    float min_value;
    float max_value;
    float step;
    const char *const *enum_names;
    uint32_t enum_count;
} LnvPropertyEntry;
```

#### `lnv_property_entry_default`

```c
LNV_INLINE LnvPropertyEntry lnv_property_entry_default(void)
;
```

#### `LnvPropertySourceVtbl`

```c
typedef struct LnvPropertySourceVtbl {
    uint32_t size;
    uint32_t (*count)(const LnvPropertySource *src);
    LnvResult (*describe)(const LnvPropertySource *src, uint32_t index, LnvPropertyEntry *out_entry);
    LnvResult (*get_value)(const LnvPropertySource *src, uint32_t prop_id, LnvValue *out_val);
    LnvResult (*set_value)(LnvPropertySource *src, uint32_t prop_id, const LnvValue *val);
} LnvPropertySourceVtbl;
```

Property source vtable for `PropertyGrid` (RFC-0023 §2.6).

String lifetime: `PropertyGrid` stores `LnvPropertyEntry` pointers returned by `describe()`
without copying them; those strings must remain valid until the next `lnv_property_grid_refresh()`,
`set_source(..., NULL)`, or grid destruction. Strings returned inside `LnvValue` by `get_value()`
are read synchronously during layout/draw/query and must remain valid until the next UI call or
mutation on the owner thread.

#### `lnv_property_source_vtbl_default`

```c
LNV_INLINE LnvPropertySourceVtbl lnv_property_source_vtbl_default(void)
;
```

@thread any-thread @ownership None. @return A zeroed LnvPropertySourceVtbl with `size` set. @stability experimental

#### `LnvPropertySource`

```c
struct LnvPropertySource {
    const LnvPropertySourceVtbl *vtbl;
};
```

#### `lnv_property_grid_set_source`

```c
LNV_API LnvResult lnv_property_grid_set_source(LnvUi *ui, LnvNode property_grid, LnvPropertySource *source);
```

Attach or detach a metadata-driven property source (`NULL` clears).
@thread ui-thread
@ownership Borrows `ui` and `source` (`source` must outlive attachment or be cleared before destroy).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE (also if the
        application destroyed `property_grid` in something that this called), LNV_ERR_OUT_OF_MEMORY, or
        LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_property_grid_refresh`

```c
LNV_API LnvResult lnv_property_grid_refresh(LnvUi *ui, LnvNode property_grid);
```

Rebuild visible rows from the attached property source and active filter.
@thread ui-thread
@ownership Borrows `ui`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE (also if the
        application destroyed `property_grid` in something that this called), LNV_ERR_OUT_OF_MEMORY, or
        LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_property_grid_visible_count`

```c
LNV_API LnvResult lnv_property_grid_visible_count(const LnvUi *ui, LnvNode property_grid, uint32_t *out_count);
```

Query the number of visible rows (group headers + filtered property rows).
@thread ui-thread
@ownership Borrows `ui`; writes `*out_count`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE (also if the application destroyed `property_grid`
        in something that this called), or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_property_grid_get_visible_entry`

```c
LNV_API LnvResult lnv_property_grid_get_visible_entry(const LnvUi *ui, LnvNode property_grid,
                                                      uint32_t visible_index,
                                                      LnvPropertyEntry *out_entry,
                                                      bool *out_is_group_header);
```

Inspect a visible row in `property_grid` (group header or property entry).
@thread ui-thread
@ownership Borrows `ui`; writes `*out_entry` and optional `*out_is_group_header`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_STALE_HANDLE (also if the application
        destroyed `property_grid` in something that this called), or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_property_grid_toggle_group`

```c
LNV_API LnvResult lnv_property_grid_toggle_group(LnvUi *ui, LnvNode property_grid, const char *group_utf8);
```

Toggle collapsed/expanded state of `group_utf8` in `property_grid`.
@thread ui-thread
@ownership Borrows `ui` and `group_utf8`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION (layout/draw),
        LNV_ERR_STALE_HANDLE (also if the application destroyed `property_grid` in something that this called),
        LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_property_grid_set_value`

```c
LNV_API LnvResult lnv_property_grid_set_value(LnvUi *ui, LnvNode property_grid,
                                              uint32_t prop_id, const LnvValue *val);
```

Edit property `prop_id` through `property_grid`, validating read-only/range and raising `onPropertyChange`.
@thread ui-thread
@ownership Borrows `ui` and `val`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_UNSUPPORTED, LNV_ERR_PRECONDITION
        (layout/draw), LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD. LNV_OK says that the work was done: an event
        handler may have destroyed `property_grid` since.
@stability experimental

#### `lnv_property_source_from_ui_node`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_property_source_from_ui_node(LnvUi *ui, LnvNode target, LnvPropertySource **out_source);
```

Create a built-in `LnvPropertySource` reflecting `target`'s `metagen`-registered UI properties.
@thread ui-thread
@ownership Borrows `ui`; caller owns `*out_source` and must free it via `lnv_property_source_destroy`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_property_source_destroy`

```c
LNV_API void lnv_property_source_destroy(LnvPropertySource *source);
```

Destroy a property source created by `lnv_property_source_from_ui_node` (NULL-safe).
@thread ui-thread
@ownership Transfers ownership of `source` back to Lunivect for destruction.
@return None.
@stability experimental

### DockSpace (RFC-0023 §2.7, Steps 1–3: layout tree, JSON save/load & floating windows)

```c
#define LNV_DOCK_MAX_JSON_BYTES     (256u * 1024u)
#define LNV_DOCK_MAX_DEPTH          32u
#define LNV_DOCK_MAX_NODES          1024u
#define LNV_DOCK_MAX_PANELS         256u
#define LNV_DOCK_MAX_FLOATING       32u
#define LNV_DOCK_MAX_PANEL_ID_BYTES 128u
#define LNV_DOCK_MAX_TITLE_BYTES    256u
```

#### `LnvDockDropZone`

```c
typedef uint32_t LnvDockDropZone;
```

```c
#define LNV_DOCK_DROP_CENTER 0u
#define LNV_DOCK_DROP_LEFT   1u
#define LNV_DOCK_DROP_RIGHT  2u
#define LNV_DOCK_DROP_TOP    3u
#define LNV_DOCK_DROP_BOTTOM 4u
```

#### `LnvDockEventArgs`

```c
typedef struct LnvDockEventArgs {
    const char *panel_id;   /* Valid only synchronously during event dispatch; do not cache pointer */
} LnvDockEventArgs;
```

#### `LnvDockPanelDesc`

```c
typedef struct LnvDockPanelDesc {
    uint32_t size;
    const char *panel_id;   /* Unique stable UTF-8 identifier (1..128 bytes, no NUL/control chars) */
    const char *title_utf8; /* Optional UTF-8 title (0..256 bytes; NULL falls back to panel_id) */
    LnvNode content;        /* Detached content subtree in the same LnvUi; ownership moves on LNV_OK */
    float min_width_dip;
    float min_height_dip;
    bool closable;
    bool floatable;
    /* Tail extensions (RFC-0028 §8.1–8.2, §8.5, read via LNV_DESC_HAS; @stability experimental). */
    bool pinned;
    bool dirty;
    const char *icon_name;  /* Optional icon name (<= LNV_UI_MAX_ICON_NAME_BYTES; NULL = none) */
} LnvDockPanelDesc;
```

#### `lnv_dock_panel_desc_default`

```c
LNV_INLINE LnvDockPanelDesc lnv_dock_panel_desc_default(void)
;
```

#### `lnv_dock_space_add_panel`

```c
LNV_API LnvResult lnv_dock_space_add_panel(LnvUi *ui, LnvNode dock, const LnvDockPanelDesc *desc,
                                           const char *anchor_panel_id, LnvDockDropZone zone,
                                           float split_ratio);
```

Add a panel to `dock` relative to `anchor_panel_id` (`NULL` targets the default center group, or
creates the first group when empty). Rejects self-anchor by UTF-8 bytes, invalid `zone`, non-finite
`split_ratio` (finite values clamp to [0.05, 0.95], specifying the fraction of space given to
the newly added panel), duplicate `panel_id`, or unknown non-NULL anchor.
@thread ui-thread
@ownership Borrows `ui`, `desc`, and `anchor_panel_id`. Deep-copies `panel_id` and `title_utf8` and
           takes ownership of `desc->content` ONLY when returning `LNV_OK`; on failure `desc->content`
           remains caller-owned and workspace state is unchanged.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, LNV_ERR_ALREADY_EXISTS, LNV_ERR_NOT_FOUND,
        LNV_ERR_PRECONDITION, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY, or
        LNV_ERR_WRONG_THREAD. LNV_OK says that the work was done: an event handler may have destroyed `dock` since.
@stability experimental

#### `lnv_dock_space_remove_panel`

```c
LNV_API LnvResult lnv_dock_space_remove_panel(LnvUi *ui, LnvNode dock, const char *panel_id);
```

Remove the panel identified by `panel_id` from `dock`, collapsing empty groups/splits and
destroying its owned content subtree. Safe to call reentrantly from DockSpace event callbacks;
returns `LNV_ERR_PRECONDITION` without mutating state if called during layout or draw.
@thread ui-thread
@ownership Borrows `ui` and `panel_id`; destroys the panel's owned content subtree.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION, LNV_ERR_STALE_HANDLE, or
        LNV_ERR_WRONG_THREAD. LNV_OK says that the work was done: an event handler may have destroyed `dock` since.
@stability experimental

#### `lnv_dock_space_activate_panel`

```c
LNV_API LnvResult lnv_dock_space_activate_panel(LnvUi *ui, LnvNode dock, const char *panel_id);
```

Make `panel_id` the active tab in its group and the active panel of `dock`.
Returns `LNV_ERR_PRECONDITION` without mutating state if called during layout or draw.
@thread ui-thread
@ownership Borrows `ui` and `panel_id`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION, LNV_ERR_STALE_HANDLE, or
        LNV_ERR_WRONG_THREAD. LNV_OK says that the work was done: an event handler may have destroyed `dock` since.
@stability experimental

#### `lnv_dock_space_float_panel`

```c
LNV_API LnvResult lnv_dock_space_float_panel(LnvUi *ui, LnvNode dock, const char *panel_id,
                                             LnvRect placement_hint);
```

Detach an existing panel `panel_id` from `dock` into a floating secondary viewport window
(RFC-0023 §§2.7–2.7.1). `placement_hint` specifies the optional position (`x`/`y` in RFC-0026
virtual desktop coordinates, may be negative; ignored on platforms without global positioning
such as Wayland) and initial size (`w`/`h` in DIP; 0 uses default 320x240 DIP / panel minimum;
finite non-negative values are normalized to `[64, 16384]` DIP before host window creation). If
`allowFloating` is false or the panel's `floatable` is false, returns `LNV_ERR_PRECONDITION`. If
the host does not provide `create_floating_window` or rejects floating window creation, returns
`LNV_ERR_UNSUPPORTED` (or the host error) and keeps the panel docked unchanged.
@thread ui-thread
@ownership Borrows `ui` and `panel_id`; the panel content subtree remains in `ui`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION, LNV_ERR_UNSUPPORTED,
        LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD. LNV_OK says
        that the work was done: an event handler may have destroyed `dock` since.
@stability experimental

#### `lnv_dock_space_dock_panel`

```c
LNV_API LnvResult lnv_dock_space_dock_panel(LnvUi *ui, LnvNode dock, const char *panel_id,
                                            const char *anchor_panel_id, LnvDockDropZone zone,
                                            float split_ratio);
```

Re-dock an existing docked or floating panel `panel_id` relative to `anchor_panel_id` (`NULL`
targets the default center group, or creates the first group when the main dock tree is empty).
`split_ratio` specifies the fraction of space given to `panel_id` (finite values clamp to [0.05, 0.95]).
When re-docking a floating panel, destroys its secondary viewport and host floating window.
Preserves existing layout atomically on any validation, precondition, or allocation failure.
@thread ui-thread
@ownership Borrows `ui`, `panel_id`, and `anchor_panel_id`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION, LNV_ERR_LIMIT_EXCEEDED,
        LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD. LNV_OK says that the work was done:
        an event handler may have destroyed `dock` since.
@stability experimental

#### `lnv_dock_space_is_floating`

```c
LNV_API LnvResult lnv_dock_space_is_floating(const LnvUi *ui, LnvNode dock, const char *panel_id,
                                             bool *out_floating);
```

Query whether `panel_id` in `dock` is currently floating in a secondary viewport window
(RFC-0023 §2.7). Safe to call during layout or draw (read-only).
@thread ui-thread
@ownership Borrows `ui` and `panel_id`; writes `*out_floating`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_STALE_HANDLE,
        or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_dock_space_set_panel_pinned`

```c
LNV_API LnvResult lnv_dock_space_set_panel_pinned(LnvUi *ui, LnvNode dock, const char *panel_id,
                                                  bool pinned);
```

Pin or unpin `panel_id` in `dock` (RFC-0028 §8.2). Pinned panels appear first in their tab group
(LTR left / RTL right) in stable index order, show a non-clickable pin indicator, and suppress
user close requests (close button, middle-click, Ctrl+W, Delete, accessibility close) while
leaving programmatic `lnv_dock_space_remove_panel` unaffected.
Returns `LNV_ERR_PRECONDITION` without mutating state if called during layout or draw.
@thread ui-thread
@ownership Borrows `ui` and `panel_id`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION,
        LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_dock_space_is_panel_pinned`

```c
LNV_API LnvResult lnv_dock_space_is_panel_pinned(const LnvUi *ui, LnvNode dock, const char *panel_id,
                                                 bool *out_pinned);
```

Query whether `panel_id` in `dock` is pinned (RFC-0028 §8.2). Safe to call during layout or draw.
@thread ui-thread
@ownership Borrows `ui` and `panel_id`; writes `*out_pinned`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_STALE_HANDLE,
        or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_dock_space_set_panel_dirty`

```c
LNV_API LnvResult lnv_dock_space_set_panel_dirty(LnvUi *ui, LnvNode dock, const char *panel_id,
                                                 bool dirty);
```

Mark or unmark `panel_id` in `dock` as having unsaved changes (RFC-0028 §8.1). Dirty panels
display a dot indicator (switching to a close icon on hover/focus/press when closable and not
pinned) and expose the modified description to assistive technology. Not persisted in layout JSON.
Returns `LNV_ERR_PRECONDITION` without mutating state if called during layout or draw.
@thread ui-thread
@ownership Borrows `ui` and `panel_id`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION,
        LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_dock_space_is_panel_dirty`

```c
LNV_API LnvResult lnv_dock_space_is_panel_dirty(const LnvUi *ui, LnvNode dock, const char *panel_id,
                                                bool *out_dirty);
```

Query whether `panel_id` in `dock` is marked dirty (RFC-0028 §8.1). Safe to call during layout or draw.
@thread ui-thread
@ownership Borrows `ui` and `panel_id`; writes `*out_dirty`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_STALE_HANDLE,
        or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_dock_space_set_panel_title`

```c
LNV_API LnvResult lnv_dock_space_set_panel_title(LnvUi *ui, LnvNode dock, const char *panel_id,
                                                 const char *title_utf8);
```

Update the display title of `panel_id` in `dock` (RFC-0028 §8.5). Passing `NULL` or `""` clears the
custom title so the tab displays `panel_id` (and `lnv_dock_space_panel_title` returns `""`, length 0).
Limits match `LnvDockPanelDesc::title_utf8` (`<= LNV_DOCK_MAX_TITLE_BYTES` valid UTF-8). Re-lays out
the tab bar, updates the floating window title if floating, and notifies assistive technology. Titles
are not persisted in layout JSON. Returns `LNV_ERR_PRECONDITION` during layout or draw.
@thread ui-thread
@ownership Borrows `ui`, `panel_id`, and `title_utf8` (deep-copied on `LNV_OK`; unchanged on failure).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, LNV_ERR_NOT_FOUND,
        LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_PRECONDITION, LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY,
        or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_dock_space_panel_title`

```c
LNV_API LnvResult lnv_dock_space_panel_title(const LnvUi *ui, LnvNode dock, const char *panel_id,
                                             char *out_buf, size_t buf_cap, size_t *out_len);
```

Copy the explicit UTF-8 title of `panel_id` in `dock` into `out_buf` (RFC-0028 §8.5). When no custom
title is set (`NULL` or `""`), writes `""` with length `0`. Uses the same UTF-8-boundary truncation
and `LNV_ERR_LIMIT_EXCEEDED` contract as `lnv_dock_space_active_panel`. Safe to call during layout or draw.
@thread ui-thread
@ownership Borrows `ui` and `panel_id`; writes caller buffer `out_buf` and optional `*out_len`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_LIMIT_EXCEEDED,
        LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_dock_space_set_panel_icon`

```c
LNV_API LnvResult lnv_dock_space_set_panel_icon(LnvUi *ui, LnvNode dock, const char *panel_id,
                                                const char *icon_name);
```

Set or clear (`NULL` / `""`) the leading tab icon name of `panel_id` in `dock` (RFC-0028 §8.5).
Drawn before the tab title (hidden when the tab cannot fit the icon plus 24 DIP of text) and shown
in the `Ctrl+Tab` MRU switcher. Accepts valid UTF-8 up to `LNV_UI_MAX_ICON_NAME_BYTES` (128 bytes)
without control characters; unregistered names draw nothing while still reserving icon space.
Returns `LNV_ERR_PRECONDITION` during layout or draw.
@thread ui-thread
@ownership Borrows `ui`, `panel_id`, and `icon_name` (deep-copied on `LNV_OK`; unchanged on failure).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, LNV_ERR_NOT_FOUND,
        LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_PRECONDITION, LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY,
        or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_dock_space_panel_count`

```c
LNV_API LnvResult lnv_dock_space_panel_count(const LnvUi *ui, LnvNode dock, uint32_t *out_count);
```

Query total number of registered panels in `dock`.
@thread ui-thread
@ownership Borrows `ui`; writes `*out_count`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_dock_space_active_panel`

```c
LNV_API LnvResult lnv_dock_space_active_panel(const LnvUi *ui, LnvNode dock,
                                              char *out_buf, size_t buf_cap, size_t *out_len);
```

Copy the active panel's UTF-8 `panel_id` into `out_buf` (NUL-terminated when `buf_cap > 0`).
Copies up to `min(id_len, buf_cap - 1)` bytes rounded down to a UTF-8 codepoint boundary, writes
the actual copied byte count (excluding NUL) to `*out_len`, and returns `LNV_ERR_LIMIT_EXCEEDED`
when truncated (including `buf_cap == 0`, which writes `0`).
@thread ui-thread
@ownership Borrows `ui`; writes caller buffer `out_buf` and optional `*out_len`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_LIMIT_EXCEEDED,
        LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_dock_space_save_layout`

```c
LNV_API LnvResult lnv_dock_space_save_layout(const LnvUi *ui, LnvNode dock, LnvStrBuf *out_json);
```

Serialize the current DockSpace layout tree to a versioned UTF-8 JSON document (`version: 1`,
including `"active"`, optional `"default_center"`, `"root"`, and `"floating"`) into `out_json`
(replacing its contents atomically on `LNV_OK`; leaving `out_json` unchanged on failure).
Each `TABS` group optionally writes `"pinned": [...]` for its pinned panel IDs (omitted when none
are pinned); `"panels"` stays in index order and `dirty` state is not persisted (RFC-0028 §8.2, §8.4).
For floating panels, `x`/`y` serialize the current effective viewport position in RFC-0026
virtual desktop coordinates (normalized to `[-32768, 32768]`; reported solely by `LnvApp` on
platforms with global window positioning, or preserving the last placement hint on Wayland/host)
and `w`/`h` serialize the effective size in DIP (normalized to `[64, 16384]` so every saved
layout can be reloaded cleanly; preserving the last non-zero size/position while minimized).
Safe to call during layout/draw (read-only).
@thread ui-thread
@ownership Borrows `ui` and `out_json`; writes UTF-8 JSON into caller-owned `out_json`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_STALE_HANDLE,
        LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_dock_space_load_layout`

```c
LNV_API LnvResult lnv_dock_space_load_layout(LnvUi *ui, LnvNode dock, const char *json, size_t len);
```

Parse and apply a versioned UTF-8 JSON layout document (`version: 1`) to `dock` atomically.
Enforces strict hard limits (`len <= LNV_DOCK_MAX_JSON_BYTES`, semantic layout-node depth
<= `LNV_DOCK_MAX_DEPTH` (32) with fixed JSON wrapper containers counted separately — +2 main tree,
+4 floating tree, independent JSON DOM depth cap 36 — layout nodes <= `LNV_DOCK_MAX_NODES`,
panels <= `LNV_DOCK_MAX_PANELS`, `panel_id` <= `LNV_DOCK_MAX_PANEL_ID_BYTES`), rejects malformed
JSON, unknown versions, NaN/Inf or out-of-range split ratios (`[0.05, 0.95]`), duplicate object
keys (including Unicode-escaped keys), and duplicate `panel_id` entries.
On any validation, precondition, limit, or allocation failure, existing workspace state is left
completely unchanged. Unknown panel IDs in JSON are ignored; optional `"pinned"` arrays on `TABS`
groups ignore IDs not listed in that group's `"panels"`, reject duplicates or malformed entries
with atomic rollback, and leave `dirty` flags untouched; older layouts without `"pinned"` unpin
panels cleanly. Registered panels absent from JSON
fall back into the preserved `"default_center"` group (or deterministically the first leaf when
omitted/missing, never losing or leaking content nodes). Existing floating viewports are torn
down cleanly when panels return to the docked tree.
Current scope (T5-UI-07 Step 3): optional `"floating"` entries in JSON are strictly validated
(finite `x`/`y` in `[-32768, 32768]` virtual desktop coordinates, `w`/`h` in `(0, 16384]` DIP,
schema/depth/uniqueness limits); unknown-only entries are ignored, single-panel registered
entries are restored as floating secondary viewports (reusing matching live floating windows and
staging new ones with full atomic rollback on host rejection, viewport cap, OOM, or re-entrancy;
off-screen positions are clamped by `LnvApp` into the nearest display's usable area), and
multi-panel nested floating containers return `LNV_ERR_UNSUPPORTED` without mutating state.
Returns `LNV_ERR_PRECONDITION` without mutating state if called during layout or draw, or when
floating restoration is requested while `allowFloating` or a target panel's `floatable` is false.
@thread ui-thread
@ownership Borrows `ui` and `json[0..len)`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_PRECONDITION,
        LNV_ERR_UNSUPPORTED, LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD, or a host error
        propagated from `create_floating_window`. LNV_OK says that the work was done: an event handler may have
        destroyed `dock` since.
@stability experimental

## `lunivect/ui_widgets.h`

Lunivect UI - generated built-in widget, property, and event IDs (RFC-0011 §13.3).
Generated by tools/metagen/metagen.py from metadata/widgets/; do not edit.
SPDX-License-Identifier: MIT

@stability stable (per-widget registration follows each widget's metadata stability)

#### `LnvUi`

```c
typedef struct LnvUi LnvUi;
```

### Built-in widget class IDs

```c
#define LNV_WIDGET_NODE 1u
#define LNV_WIDGET_CONTROL 2u
#define LNV_WIDGET_ABSOLUTE 3u
#define LNV_WIDGET_BUTTON 4u
#define LNV_WIDGET_CANVAS 5u
#define LNV_WIDGET_CHECK_BOX 6u
#define LNV_WIDGET_COLUMN 7u
#define LNV_WIDGET_DOCK 8u
#define LNV_WIDGET_GRID 9u
#define LNV_WIDGET_ICON 10u
#define LNV_WIDGET_IMAGE 11u
#define LNV_WIDGET_PANEL 12u
#define LNV_WIDGET_PROGRESS_BAR 13u
#define LNV_WIDGET_RADIO_BUTTON 14u
#define LNV_WIDGET_ROOT 15u
#define LNV_WIDGET_ROW 16u
#define LNV_WIDGET_SCROLL_VIEW 17u
#define LNV_WIDGET_SLIDER 18u
#define LNV_WIDGET_STACK 19u
#define LNV_WIDGET_SWITCH 20u
#define LNV_WIDGET_TEXT 21u
#define LNV_WIDGET_TEXT_FIELD 22u
#define LNV_WIDGET_TOOLTIP 23u
#define LNV_WIDGET_WINDOW 24u
#define LNV_WIDGET_LIST_VIEW 25u
#define LNV_WIDGET_SPLIT_VIEW 26u
#define LNV_WIDGET_DIALOG 27u
#define LNV_WIDGET_MENU 28u
#define LNV_WIDGET_MENU_ITEM 29u
#define LNV_WIDGET_MENU_SEPARATOR 30u
#define LNV_WIDGET_TAB_VIEW 31u
#define LNV_WIDGET_VIDEO_VIEW 32u
#define LNV_WIDGET_TEXT_AREA 33u
#define LNV_WIDGET_COMBO_BOX 34u
#define LNV_WIDGET_TOAST 35u
#define LNV_WIDGET_SPIN_BOX 36u
#define LNV_WIDGET_RICH_TEXT 37u
#define LNV_WIDGET_TABLE_VIEW 38u
#define LNV_WIDGET_TREE_VIEW 39u
#define LNV_WIDGET_PROPERTY_GRID 40u
#define LNV_WIDGET_DOCK_SPACE 41u
#define LNV_WIDGET_STATUS_BAR 42u
#define LNV_WIDGET_TOOL_BAR 43u
#define LNV_WIDGET_COMMAND_PALETTE 44u
#define LNV_WIDGET_MENU_BAR 45u
#define LNV_WIDGET_CALENDAR 46u
#define LNV_WIDGET_DATE_TIME_PICKER 47u
#define LNV_WIDGET_COLOR_PICKER 48u
#define LNV_WIDGET_COLOR_WELL 49u
#define LNV_WIDGET_FONT_PICKER 50u
#define LNV_WIDGET_SCROLL_AREA 51u
#define LNV_WIDGET_EFFECT_TEXT 52u
#define LNV_WIDGET_ANIMATED_IMAGE 53u
#define LNV_WIDGET_PARTICLE_VIEW 54u
#define LNV_WIDGET_TILT_VIEW 55u
#define LNV_WIDGET_MIRROR_VIEW 56u
#define LNV_WIDGET_GLASS_VIEW 57u
#define LNV_WIDGET_VIEWPORT3D 58u
```

### Built-in property IDs

```c
#define LNV_PROP_ABSOLUTE_BOTTOM 1u /* Length · Absolute */
#define LNV_PROP_ABSOLUTE_LEFT 2u /* Length · Absolute */
#define LNV_PROP_ABSOLUTE_RIGHT 3u /* Length · Absolute */
#define LNV_PROP_ABSOLUTE_TOP 4u /* Length · Absolute */
#define LNV_PROP_DOCK_SIDE 5u /* Enum · Dock */
#define LNV_PROP_GRID_COLUMN 6u /* Int32 · Grid */
#define LNV_PROP_GRID_COLUMN_SPAN 7u /* Int32 · Grid */
#define LNV_PROP_GRID_ROW 8u /* Int32 · Grid */
#define LNV_PROP_GRID_ROW_SPAN 9u /* Int32 · Grid */
#define LNV_PROP_ACCESSIBLE_DESCRIPTION 10u /* String · Node */
#define LNV_PROP_ACCESSIBLE_NAME 11u /* String · Node */
#define LNV_PROP_BACKGROUND 12u /* Brush · Control */
#define LNV_PROP_BORDER_BRUSH 13u /* Brush · Control */
#define LNV_PROP_BORDER_THICKNESS 14u /* Thickness · Control */
#define LNV_PROP_CHECKED 15u /* Bool · CheckBox, MenuItem, RadioButton, Switch */
#define LNV_PROP_CLIP 16u /* Bool · Node */
#define LNV_PROP_COLUMN_GAP 17u /* Float · Grid */
#define LNV_PROP_COLUMNS 18u /* Tracks · Grid */
#define LNV_PROP_COMMAND 19u /* CommandRef · Button, MenuItem */
#define LNV_PROP_CORNER_RADIUS 20u /* CornerRadii · CommandPalette, Control, GlassView */
#define LNV_PROP_CROSS_ALIGN 21u /* Enum · Column, Row */
#define LNV_PROP_CURSOR 22u /* Enum · Node; values: LnvSystemCursor */
#define LNV_PROP_DIRECTION 23u /* Enum · Node; values: LnvTextDirection */
#define LNV_PROP_ENABLED 24u /* Bool · Node */
#define LNV_PROP_FIT 25u /* Enum · Image, MirrorView, VideoView */
#define LNV_PROP_FOCUS_SCOPE 26u /* Bool · Node */
#define LNV_PROP_FOCUSABLE 27u /* Bool · Node */
#define LNV_PROP_FONT_FAMILY 28u /* String · Control */
#define LNV_PROP_FONT_SIZE 29u /* Float · Control */
#define LNV_PROP_FONT_STYLE 30u /* Enum · Control; values: LnvFontStyle */
#define LNV_PROP_FONT_WEIGHT 31u /* Int32 · Control */
#define LNV_PROP_FOREGROUND 32u /* Color · Control */
#define LNV_PROP_GAP 33u /* Float · Column, ListView, Row */
#define LNV_PROP_GROUP_NAME 34u /* String · RadioButton */
#define LNV_PROP_H_ALIGN 35u /* Enum · Node */
#define LNV_PROP_HEIGHT 36u /* Length · Node */
#define LNV_PROP_HIT_TEST_VISIBLE 37u /* Bool · MirrorView, Node, ParticleView */
#define LNV_PROP_ICON_NAME 38u /* String · Icon, MenuItem */
#define LNV_PROP_ICON_SIZE 39u /* Float · Icon, ToolBar */
#define LNV_PROP_INDETERMINATE 40u /* Bool · CheckBox, ProgressBar */
#define LNV_PROP_LANG 41u /* String · Control */
#define LNV_PROP_LAST_CHILD_FILL 42u /* Bool · Dock */
#define LNV_PROP_LINE_HEIGHT 43u /* Float · Text, TextArea */
#define LNV_PROP_MAIN_ALIGN 44u /* Enum · Column, Row */
#define LNV_PROP_MARGIN 45u /* Thickness · Node */
#define LNV_PROP_MAX 46u /* Float · ProgressBar, Slider, SpinBox */
#define LNV_PROP_MAX_HEIGHT 47u /* Length · Node */
#define LNV_PROP_MAX_LENGTH 48u /* Int32 · TextArea, TextField */
#define LNV_PROP_MAX_LINES 49u /* Int32 · Text */
#define LNV_PROP_MAX_WIDTH 50u /* Length · Node */
#define LNV_PROP_MIN 51u /* Float · ProgressBar, Slider, SpinBox */
#define LNV_PROP_MIN_HEIGHT 52u /* Length · Node */
#define LNV_PROP_MIN_WIDTH 53u /* Length · Node */
#define LNV_PROP_MIRROR 54u /* Bool · Node */
#define LNV_PROP_OPACITY 55u /* Float · Node */
#define LNV_PROP_ORIENTATION 56u /* Enum · ListView, Slider, SplitView, ToolBar */
#define LNV_PROP_PADDING 57u /* Thickness · Control */
#define LNV_PROP_PASSWORD 58u /* Bool · TextField */
#define LNV_PROP_PLACEHOLDER 59u /* String · ComboBox, FontPicker, TextArea, TextField */
#define LNV_PROP_READ_ONLY 60u /* Bool · TextArea, TextField */
#define LNV_PROP_ROW_GAP 61u /* Float · Grid */
#define LNV_PROP_ROWS 62u /* Tracks · Grid */
#define LNV_PROP_SCROLL_OFFSET 63u /* Point · ListView, PropertyGrid, ScrollView, TableView, TreeView */
#define LNV_PROP_SCROLL_X 64u /* Enum · ScrollView */
#define LNV_PROP_SCROLL_Y 65u /* Enum · ScrollView */
#define LNV_PROP_SELECTABLE 66u /* Bool · RichText, Text */
#define LNV_PROP_SOURCE 67u /* ImageRef · Image */
#define LNV_PROP_STEP 68u /* Float · Slider, SpinBox */
#define LNV_PROP_TAB_INDEX 69u /* Int32 · MenuBar, Node */
#define LNV_PROP_TEXT 70u /* String · Button, CheckBox, ComboBox, MenuItem, RadioButton, Switch, Text, TextArea, TextField, Tooltip */
#define LNV_PROP_TEXT_ALIGN 71u /* Enum · RichText, Text; values: LnvTextAlign */
#define LNV_PROP_TEXT_OVERFLOW 72u /* Enum · Text; values: LnvTextOverflow */
#define LNV_PROP_TEXT_WRAP 73u /* Enum · Text; values: LnvTextWrap */
#define LNV_PROP_TINT 74u /* Color · Image, VideoView */
#define LNV_PROP_TITLE 75u /* String · Dialog, Window */
#define LNV_PROP_TOOL_TIP 76u /* String · Node */
#define LNV_PROP_TRANSFORM 77u /* Transform2D · Node */
#define LNV_PROP_TRANSFORM_ORIGIN 78u /* Point · Node */
#define LNV_PROP_V_ALIGN 79u /* Enum · Node */
#define LNV_PROP_VALUE 80u /* Float · ProgressBar, Slider, SpinBox */
#define LNV_PROP_VARIANT 81u /* Enum · Button */
#define LNV_PROP_VISIBILITY 82u /* Enum · Node */
#define LNV_PROP_WIDTH 83u /* Length · Node */
#define LNV_PROP_WINDOW_CHROME 84u /* Enum · Node; values: LnvWindowHit */
#define LNV_PROP_WRAP 85u /* Bool · Column, Row */
#define LNV_PROP_Z_INDEX 86u /* Int32 · Node */
#define LNV_PROP_SPLIT_VIEW_COLLAPSED 87u /* Bool · SplitView */
#define LNV_PROP_SPLIT_VIEW_COLLAPSIBLE 88u /* Bool · SplitView */
#define LNV_PROP_SPLIT_VIEW_MAX_SIZE 89u /* Length · SplitView */
#define LNV_PROP_SPLIT_VIEW_MIN_SIZE 90u /* Length · SplitView */
#define LNV_PROP_SPLIT_VIEW_SIZE 91u /* Length · SplitView */
#define LNV_PROP_ESTIMATED_ITEM_EXTENT 92u /* Float · ListView */
#define LNV_PROP_ITEM_EXTENT 93u /* Float · ListView, TreeView */
#define LNV_PROP_LIVE_RESIZE 94u /* Bool · SplitView */
#define LNV_PROP_OVERSCAN 95u /* Float · ListView */
#define LNV_PROP_SCROLL_BAR_VISIBILITY 96u /* Enum · ListView, PropertyGrid, ScrollArea, TableView, TextArea, TreeView */
#define LNV_PROP_SELECTION_MODE 97u /* Enum · ListView, TableView, TreeView */
#define LNV_PROP_SPLITTER_HIT_THICKNESS 98u /* Float · SplitView */
#define LNV_PROP_SPLITTER_THICKNESS 99u /* Float · DockSpace, SplitView */
#define LNV_PROP_TAB_VIEW_CLOSABLE 100u /* Bool · TabView */
#define LNV_PROP_TAB_VIEW_DISABLED 101u /* Bool · TabView */
#define LNV_PROP_TAB_VIEW_ICON_NAME 102u /* String · TabView */
#define LNV_PROP_TAB_VIEW_TITLE 103u /* String · TabView */
#define LNV_PROP_CHECKABLE 104u /* Bool · MenuItem */
#define LNV_PROP_DISMISSIBLE 105u /* Bool · Dialog */
#define LNV_PROP_MODAL 106u /* Bool · Dialog */
#define LNV_PROP_SELECTED_INDEX 107u /* Int32 · ComboBox, TabView */
#define LNV_PROP_SHORTCUT_TEXT 108u /* String · MenuItem */
#define LNV_PROP_SHOW_CLOSE_BUTTON 109u /* Bool · Dialog */
#define LNV_PROP_SUBMENU 110u /* NodeRef · MenuItem */
#define LNV_PROP_TAB_BAR_ALIGNMENT 111u /* Enum · TabView */
#define LNV_PROP_TAB_OVERFLOW 112u /* Enum · TabView */
#define LNV_PROP_TAB_PLACEMENT 113u /* Enum · TabView */
#define LNV_PROP_ACCESSIBLE_LIVE_REGION 114u /* Enum · Control; values: LnvLiveRegion */
#define LNV_PROP_SAMPLING 115u /* Enum · VideoView; values: LnvCanvasSampling */
#define LNV_PROP_SHOW_SUBTITLES 116u /* Bool · VideoView */
#define LNV_PROP_SUBTITLE_FONT_SIZE 117u /* Float · VideoView */
#define LNV_PROP_SUBTITLE_COLOR 118u /* Color · VideoView */
#define LNV_PROP_SUBTITLE_BACKGROUND 119u /* Color · VideoView */
#define LNV_PROP_SUBTITLE_MARGIN_BOTTOM 120u /* Float · VideoView */
#define LNV_PROP_ACCEPT_TAB 121u /* Bool · TextArea */
#define LNV_PROP_MAX_VISIBLE_LINES 122u /* Int32 · TextArea */
#define LNV_PROP_MIN_LINES 123u /* Int32 · TextArea */
#define LNV_PROP_TAB_SIZE 124u /* Int32 · TextArea */
#define LNV_PROP_WORD_WRAP 125u /* Bool · TextArea */
#define LNV_PROP_DURATION_MS 126u /* Unused · no widget has it; the number stays taken */
#define LNV_PROP_EDITABLE 127u /* Bool · ComboBox */
#define LNV_PROP_FILTERABLE 128u /* Bool · ComboBox */
#define LNV_PROP_MAX_DROPDOWN_HEIGHT 129u /* Length · ComboBox, FontPicker */
#define LNV_PROP_MAX_VISIBLE 130u /* Int32 · Toast */
#define LNV_PROP_OPEN 131u /* Bool · ColorWell, ComboBox, DateTimePicker, FontPicker */
#define LNV_PROP_PLACEMENT 132u /* Enum · Toast */
#define LNV_PROP_SEVERITY 133u /* Unused · no widget has it; the number stays taken */
#define LNV_PROP_DECIMALS 134u /* Int32 · SpinBox */
#define LNV_PROP_HEADER_HEIGHT 135u /* Float · TableView */
#define LNV_PROP_INDENT 136u /* Float · TreeView */
#define LNV_PROP_ROW_HEIGHT 137u /* Float · PropertyGrid, TableView */
#define LNV_PROP_SHOW_HEADER 138u /* Bool · TableView */
#define LNV_PROP_FILTER_TEXT 139u /* String · PropertyGrid */
#define LNV_PROP_NAME_COLUMN_RATIO 140u /* Float · PropertyGrid */
#define LNV_PROP_SHOW_DESCRIPTIONS 141u /* Bool · PropertyGrid */
#define LNV_PROP_ALLOW_CLOSE 142u /* Bool · DockSpace */
#define LNV_PROP_ALLOW_FLOATING 143u /* Bool · DockSpace */
#define LNV_PROP_TAB_BAR_HEIGHT 144u /* Float · DockSpace */
#define LNV_PROP_DISPLAY_MODE 145u /* Enum · ToolBar */
#define LNV_PROP_OVERFLOW_ENABLED 146u /* Bool · ToolBar */
#define LNV_PROP_AUTO_HIDE_ON_NATIVE_APP_MENU 147u /* Bool · MenuBar */
#define LNV_PROP_SHOW_MNEMONICS 148u /* Enum · MenuBar */
#define LNV_PROP_SMOOTH_SCROLL 149u /* Bool · ListView, Menu, PropertyGrid, ScrollArea, ScrollView, TableView, TextArea, TreeView */
#define LNV_PROP_SCROLL_BAR_STYLE 150u /* Enum · ListView, PropertyGrid, ScrollArea, ScrollView, TableView, TextArea, TreeView */
#define LNV_PROP_CONTENT_INSETS 151u /* Thickness · ListView, PropertyGrid, ScrollArea, ScrollView, TableView, TextArea, TreeView */
#define LNV_PROP_MIN_TILE_EXTENT 152u /* Float · ListView */
#define LNV_PROP_CROSS_GAP 153u /* Float · ListView */
#define LNV_PROP_TILE_ASPECT 154u /* Float · ListView */
#define LNV_PROP_FIT_MODE 155u /* Enum · Text */
#define LNV_PROP_FONT_FEATURES 156u /* String · Control */
#define LNV_PROP_LETTER_SPACING 157u /* Float · Control */
#define LNV_PROP_MIN_FONT_SIZE 158u /* Float · Text */
#define LNV_PROP_BACKDROP_FILTER 159u /* Filters · Control */
#define LNV_PROP_BOX_SHADOW 160u /* Shadows · Control */
#define LNV_PROP_FILTER 161u /* Filters · Node */
#define LNV_PROP_DROP_ACTIONS 162u /* Flags · Control */
#define LNV_PROP_DROP_TYPES 163u /* String · Control */
#define LNV_PROP_CAN_REORDER 164u /* Bool · ListView, TabView, TableView, TreeView */
#define LNV_PROP_DROP_PLACES 165u /* Enum · ListView, TableView, TreeView */
#define LNV_PROP_DATE 166u /* String · Calendar */
#define LNV_PROP_FIRST_DAY_OF_WEEK 167u /* Enum · Calendar, DateTimePicker */
#define LNV_PROP_MAX_DATE 168u /* String · Calendar */
#define LNV_PROP_MIN_DATE 169u /* String · Calendar */
#define LNV_PROP_SHOW_WEEK_NUMBERS 170u /* Bool · Calendar, DateTimePicker */
#define LNV_PROP_TODAY 171u /* String · Calendar, DateTimePicker */
#define LNV_PROP_ALLOW_EMPTY 172u /* Bool · DateTimePicker */
#define LNV_PROP_DATE_TIME 173u /* String · DateTimePicker */
#define LNV_PROP_MAX_DATE_TIME 174u /* String · DateTimePicker */
#define LNV_PROP_MIN_DATE_TIME 175u /* String · DateTimePicker */
#define LNV_PROP_PARTS 176u /* Enum · DateTimePicker */
#define LNV_PROP_SHOW_SECONDS 177u /* Bool · DateTimePicker */
#define LNV_PROP_COLOR 178u /* Color · ColorPicker, ColorWell */
#define LNV_PROP_SHOW_ALPHA 179u /* Bool · ColorPicker, ColorWell */
#define LNV_PROP_FAMILY 180u /* String · FontPicker */
#define LNV_PROP_ACCESSIBLE_HIDDEN 181u /* Enum · Node */
#define LNV_PROP_TEXT_DRAG 182u /* Bool · TextArea, TextField */
#define LNV_PROP_EDGE_FADE 183u /* Float · ListView, ScrollArea, ScrollView, TableView, TextArea, TreeView */
#define LNV_PROP_TAB_VIEW_DIRTY 184u /* Bool · TabView */
#define LNV_PROP_TAB_VIEW_PINNED 185u /* Bool · TabView */
#define LNV_PROP_TAB_SWITCH_MODE 186u /* Enum · DockSpace, TabView */
#define LNV_PROP_TEXT_DECORATION 187u /* Flags · Text */
#define LNV_PROP_TEXT_DECORATION_COLOR 188u /* Color · Text */
#define LNV_PROP_TEXT_DECORATION_STYLE 189u /* Enum · Text; values: LnvTextDecorationStyle */
#define LNV_PROP_ENTER_MOTION 200u /* Flags · Control */
#define LNV_PROP_EXIT_MOTION 201u /* Flags · Control */
#define LNV_PROP_MOVE_MOTION 202u /* Bool · Control */
#define LNV_PROP_MOTION_ID 203u /* String · Control */
#define LNV_PROP_MOTION_DURATION 204u /* Duration · Control */
#define LNV_PROP_MOTION_DISTANCE 205u /* Float · Control */
#define LNV_PROP_MOTION_SCALE 206u /* Float · Control */
#define LNV_PROP_MOTION_BOUNCE 207u /* Float · Control */
#define LNV_PROP_MOTION_STAGGER 208u /* Duration · Control */
#define LNV_PROP_TEXT_PAINT 209u /* Brush · EffectText */
#define LNV_PROP_TEXT_OUTLINE_WIDTH 210u /* Float · EffectText */
#define LNV_PROP_TEXT_OUTLINE_COLOR 211u /* Color · EffectText */
#define LNV_PROP_TEXT_REVEAL 212u /* Float · EffectText */
#define LNV_PROP_TEXT_REVEAL_MODE 213u /* Enum · EffectText */
#define LNV_PROP_TEXT_REST_COLOR 214u /* Color · EffectText */
#define LNV_PROP_MARQUEE 215u /* Bool · EffectText */
#define LNV_PROP_MARQUEE_SPEED 216u /* Float · EffectText */
#define LNV_PROP_MARQUEE_GAP 217u /* Float · EffectText */
#define LNV_PROP_PLAYING 218u /* Bool · AnimatedImage, ParticleView */
#define LNV_PROP_PLAYBACK_SPEED 219u /* Float · AnimatedImage, ParticleView */
#define LNV_PROP_STICKY 220u /* Enum · Node */
#define LNV_PROP_STICKY_OFFSET 221u /* Float · Node */
#define LNV_PROP_ROTATE_X 222u /* Float · TiltView */
#define LNV_PROP_ROTATE_Y 223u /* Float · TiltView */
#define LNV_PROP_PERSPECTIVE 224u /* Float · TiltView */
#define LNV_PROP_POINTER_TILT 225u /* Float · TiltView */
#define LNV_PROP_GLASS_GROUP 226u /* Bool · GlassView */
#define LNV_PROP_GLASS_MERGE 227u /* Float · GlassView */
#define LNV_PROP_GLASS_STYLE 228u /* Enum · GlassView */
#define LNV_PROP_GLASS_POINTER_LIGHT 229u /* Bool · GlassView */
#define LNV_PROP_CONTROLLER 230u /* Enum · Viewport3D */
#define LNV_PROP_RENDER_MODE 231u /* Enum · Viewport3D */
#define LNV_PROP_MSAA_SAMPLES 232u /* Int32 · Viewport3D */
#define LNV_PROP_TRANSLATE_X 233u /* Float · Node */
#define LNV_PROP_TRANSLATE_Y 234u /* Float · Node */
#define LNV_PROP_ROTATE 235u /* Float · Node */
#define LNV_PROP_SCALE 236u /* Float · Node */
#define LNV_PROP_AUTOCORRECT 237u /* Bool · TextArea, TextField */
#define LNV_PROP_ENTER_KEY 238u /* Enum · TextField */
#define LNV_PROP_KEYBOARD 239u /* Enum · TextField */
#define LNV_PROP_ACCESSIBLE_HEADING 240u /* Int32 · Node */
```

### Built-in enum property values

```c
#define LNV_PROP_DOCK_SIDE_LEFT 0u
#define LNV_PROP_DOCK_SIDE_TOP 1u
#define LNV_PROP_DOCK_SIDE_RIGHT 2u
#define LNV_PROP_DOCK_SIDE_BOTTOM 3u
#define LNV_PROP_DOCK_SIDE_FILL 4u
#define LNV_PROP_ACCESSIBLE_HIDDEN_NONE 0u
#define LNV_PROP_ACCESSIBLE_HIDDEN_SELF 1u
#define LNV_PROP_ACCESSIBLE_HIDDEN_SUBTREE 2u
#define LNV_PROP_CONTROLLER_NONE 0u
#define LNV_PROP_CONTROLLER_ORBIT 1u
#define LNV_PROP_CONTROLLER_PAN_ZOOM 2u
#define LNV_PROP_CROSS_ALIGN_STRETCH 0u
#define LNV_PROP_CROSS_ALIGN_START 1u
#define LNV_PROP_CROSS_ALIGN_CENTER 2u
#define LNV_PROP_CROSS_ALIGN_END 3u
#define LNV_PROP_CROSS_ALIGN_BASELINE 4u
#define LNV_PROP_DISPLAY_MODE_ICON_ONLY 0u
#define LNV_PROP_DISPLAY_MODE_TEXT_ONLY 1u
#define LNV_PROP_DISPLAY_MODE_ICON_TEXT_BESIDE 2u
#define LNV_PROP_DISPLAY_MODE_ICON_TEXT_BELOW 3u
#define LNV_PROP_DROP_PLACES_BEFORE 0u
#define LNV_PROP_DROP_PLACES_ON 1u
#define LNV_PROP_DROP_PLACES_BOTH 2u
#define LNV_PROP_ENTER_KEY_DEFAULT 0u
#define LNV_PROP_ENTER_KEY_DONE 1u
#define LNV_PROP_ENTER_KEY_NEXT 2u
#define LNV_PROP_ENTER_KEY_SEARCH 3u
#define LNV_PROP_ENTER_KEY_SEND 4u
#define LNV_PROP_ENTER_KEY_GO 5u
#define LNV_PROP_FIRST_DAY_OF_WEEK_AUTO 0u
#define LNV_PROP_FIRST_DAY_OF_WEEK_SUNDAY 1u
#define LNV_PROP_FIRST_DAY_OF_WEEK_MONDAY 2u
#define LNV_PROP_FIRST_DAY_OF_WEEK_TUESDAY 3u
#define LNV_PROP_FIRST_DAY_OF_WEEK_WEDNESDAY 4u
#define LNV_PROP_FIRST_DAY_OF_WEEK_THURSDAY 5u
#define LNV_PROP_FIRST_DAY_OF_WEEK_FRIDAY 6u
#define LNV_PROP_FIRST_DAY_OF_WEEK_SATURDAY 7u
#define LNV_PROP_FIT_CONTAIN 0u
#define LNV_PROP_FIT_COVER 1u
#define LNV_PROP_FIT_FILL 2u
#define LNV_PROP_FIT_NONE 3u
#define LNV_PROP_FIT_SCALE_DOWN 4u
#define LNV_PROP_FIT_MODE_NONE 0u
#define LNV_PROP_FIT_MODE_WIDTH 1u
#define LNV_PROP_FIT_MODE_BOTH 2u
#define LNV_PROP_GLASS_STYLE_REGULAR 0u
#define LNV_PROP_GLASS_STYLE_CLEAR 1u
#define LNV_PROP_H_ALIGN_STRETCH 0u
#define LNV_PROP_H_ALIGN_START 1u
#define LNV_PROP_H_ALIGN_CENTER 2u
#define LNV_PROP_H_ALIGN_END 3u
#define LNV_PROP_KEYBOARD_TEXT 0u
#define LNV_PROP_KEYBOARD_EMAIL 1u
#define LNV_PROP_KEYBOARD_URL 2u
#define LNV_PROP_KEYBOARD_NUMBER 3u
#define LNV_PROP_KEYBOARD_DECIMAL 4u
#define LNV_PROP_KEYBOARD_SEARCH 5u
#define LNV_PROP_MAIN_ALIGN_START 0u
#define LNV_PROP_MAIN_ALIGN_CENTER 1u
#define LNV_PROP_MAIN_ALIGN_END 2u
#define LNV_PROP_MAIN_ALIGN_SPACE_BETWEEN 3u
#define LNV_PROP_MAIN_ALIGN_SPACE_AROUND 4u
#define LNV_PROP_MAIN_ALIGN_SPACE_EVENLY 5u
#define LNV_PROP_ORIENTATION_HORIZONTAL 0u
#define LNV_PROP_ORIENTATION_VERTICAL 1u
#define LNV_PROP_PARTS_DATE 0u
#define LNV_PROP_PARTS_TIME 1u
#define LNV_PROP_PARTS_DATE_TIME 2u
#define LNV_PROP_PLACEMENT_TOP_RIGHT 0u
#define LNV_PROP_PLACEMENT_TOP_CENTER 1u
#define LNV_PROP_PLACEMENT_BOTTOM_RIGHT 2u
#define LNV_PROP_PLACEMENT_BOTTOM_CENTER 3u
#define LNV_PROP_RENDER_MODE_ON_DEMAND 0u
#define LNV_PROP_RENDER_MODE_CONTINUOUS 1u
#define LNV_PROP_SCROLL_BAR_STYLE_AUTO 0u
#define LNV_PROP_SCROLL_BAR_STYLE_CLASSIC 1u
#define LNV_PROP_SCROLL_BAR_STYLE_OVERLAY 2u
#define LNV_PROP_SCROLL_BAR_VISIBILITY_AUTO 0u
#define LNV_PROP_SCROLL_BAR_VISIBILITY_ALWAYS 1u
#define LNV_PROP_SCROLL_BAR_VISIBILITY_NEVER 2u
#define LNV_PROP_SCROLL_X_NONE 0u
#define LNV_PROP_SCROLL_X_AUTO 1u
#define LNV_PROP_SCROLL_X_ALWAYS 2u
#define LNV_PROP_SCROLL_Y_NONE 0u
#define LNV_PROP_SCROLL_Y_AUTO 1u
#define LNV_PROP_SCROLL_Y_ALWAYS 2u
#define LNV_PROP_SELECTION_MODE_NONE 0u
#define LNV_PROP_SELECTION_MODE_SINGLE 1u
#define LNV_PROP_SELECTION_MODE_MULTIPLE 2u
#define LNV_PROP_SHOW_MNEMONICS_AUTO 0u
#define LNV_PROP_SHOW_MNEMONICS_ALWAYS 1u
#define LNV_PROP_SHOW_MNEMONICS_NEVER 2u
#define LNV_PROP_STICKY_NONE 0u
#define LNV_PROP_STICKY_TOP 1u
#define LNV_PROP_STICKY_BOTTOM 2u
#define LNV_PROP_TAB_BAR_ALIGNMENT_START 0u
#define LNV_PROP_TAB_BAR_ALIGNMENT_CENTER 1u
#define LNV_PROP_TAB_BAR_ALIGNMENT_END 2u
#define LNV_PROP_TAB_BAR_ALIGNMENT_STRETCH 3u
#define LNV_PROP_TAB_OVERFLOW_SCROLL 0u
#define LNV_PROP_TAB_OVERFLOW_SHRINK 1u
#define LNV_PROP_TAB_PLACEMENT_TOP 0u
#define LNV_PROP_TAB_PLACEMENT_BOTTOM 1u
#define LNV_PROP_TAB_PLACEMENT_START 2u
#define LNV_PROP_TAB_PLACEMENT_END 3u
#define LNV_PROP_TAB_SWITCH_MODE_LINEAR 0u
#define LNV_PROP_TAB_SWITCH_MODE_MRU 1u
#define LNV_PROP_TEXT_REVEAL_MODE_TYPE 0u
#define LNV_PROP_TEXT_REVEAL_MODE_FADE 1u
#define LNV_PROP_TEXT_REVEAL_MODE_RISE 2u
#define LNV_PROP_TEXT_REVEAL_MODE_WIPE 3u
#define LNV_PROP_V_ALIGN_STRETCH 0u
#define LNV_PROP_V_ALIGN_START 1u
#define LNV_PROP_V_ALIGN_CENTER 2u
#define LNV_PROP_V_ALIGN_END 3u
#define LNV_PROP_VARIANT_PRIMARY 0u
#define LNV_PROP_VARIANT_SECONDARY 1u
#define LNV_PROP_VARIANT_GHOST 2u
#define LNV_PROP_VARIANT_DANGER 3u
#define LNV_PROP_VISIBILITY_VISIBLE 0u
#define LNV_PROP_VISIBILITY_HIDDEN 1u
#define LNV_PROP_VISIBILITY_COLLAPSED 2u
```

### Built-in widget event IDs

```c
#define LNV_UI_EVENT_CLICK 14u /* bubbles; args: LnvClickEventArgs */
#define LNV_UI_EVENT_SCROLL 20u /* bubbles; args: LnvScrollEventArgs */
#define LNV_UI_EVENT_PINCH 27u /* preview, bubbles; args: LnvPinchEventArgs */
#define LNV_UI_EVENT_ROTATE 28u /* preview, bubbles; args: LnvRotateEventArgs */
#define LNV_UI_EVENT_SWIPE 29u /* preview, bubbles; args: LnvSwipeEventArgs */
#define LNV_UI_EVENT_DRAG_PREPARE 32u /* bubbles; args: LnvDragPrepareEventArgs */
#define LNV_UI_EVENT_DRAG_OVER 33u /* only the node itself; args: LnvDragOverEventArgs */
#define LNV_UI_EVENT_DRAG_LEAVE 34u /* only the node itself */
#define LNV_UI_EVENT_DROP 35u /* only the node itself; args: LnvDropEventArgs */
#define LNV_UI_EVENT_DRAG_FINISH 36u /* only the node itself; args: LnvDragFinishEventArgs */
#define LNV_UI_EVENT_MACHINE_CHANGED 37u /* only the node itself; args: LnvMachineChangedEventArgs */
#define LNV_UI_EVENT_CHANGE 256u /* bubbles */
#define LNV_UI_EVENT_SUBMIT 257u /* bubbles */
#define LNV_UI_EVENT_VALUE_COMMITTED 258u /* bubbles */
#define LNV_UI_EVENT_ITEM_ACTIVATE 259u /* bubbles; args: LnvListItemEventArgs */
#define LNV_UI_EVENT_RESIZE 260u /* bubbles; args: LnvSplitResizeEventArgs */
#define LNV_UI_EVENT_SELECTION_CHANGE 261u /* bubbles; args: LnvListSelectionEventArgs */
#define LNV_UI_EVENT_CLOSE 262u /* only the node itself; args: LnvDialogCloseEventArgs or LnvToastEventArgs */
#define LNV_UI_EVENT_TAB_CHANGE 263u /* bubbles; args: LnvTabChangeEventArgs */
#define LNV_UI_EVENT_TAB_CLOSE_REQUESTED 264u /* bubbles; args: LnvTabCloseEventArgs */
#define LNV_UI_EVENT_SORT_REQUEST 265u /* bubbles; args: LnvTableSortRequestArgs */
#define LNV_UI_EVENT_PROPERTY_CHANGE 266u /* bubbles */
#define LNV_UI_EVENT_ACTIVE_PANEL_CHANGE 267u /* bubbles; args: LnvDockEventArgs */
#define LNV_UI_EVENT_LAYOUT_CHANGE 268u /* bubbles; args: LnvDockEventArgs */
#define LNV_UI_EVENT_PANEL_CLOSE 269u /* bubbles; args: LnvDockEventArgs */
#define LNV_UI_EVENT_TOAST_ACTION 270u /* bubbles; args: LnvToastEventArgs */
#define LNV_UI_EVENT_COLUMN_STATE_CHANGE 271u /* bubbles */
#define LNV_UI_EVENT_FINISH 272u /* only the node itself */
```

### Per-widget registration (linker strips unused widgets)

#### `lnv_ui_register_widget_menu_separator`

```c
LNV_API LnvResult lnv_ui_register_widget_menu_separator(LnvUi *ui);
```

Register the built-in `MenuSeparator` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability stable

#### `lnv_ui_register_widget_particle_view`

```c
LNV_API LnvResult lnv_ui_register_widget_particle_view(LnvUi *ui);
```

Register the built-in `ParticleView` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_ui_register_widget_absolute`

```c
LNV_API LnvResult lnv_ui_register_widget_absolute(LnvUi *ui);
```

Register the built-in `Absolute` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability stable

#### `lnv_ui_register_widget_button`

```c
LNV_API LnvResult lnv_ui_register_widget_button(LnvUi *ui);
```

Register the built-in `Button` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability stable

#### `lnv_ui_register_widget_calendar`

```c
LNV_API LnvResult lnv_ui_register_widget_calendar(LnvUi *ui);
```

Register the built-in `Calendar` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_ui_register_widget_canvas`

```c
LNV_API LnvResult lnv_ui_register_widget_canvas(LnvUi *ui);
```

Register the built-in `Canvas` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability stable

#### `lnv_ui_register_widget_check_box`

```c
LNV_API LnvResult lnv_ui_register_widget_check_box(LnvUi *ui);
```

Register the built-in `CheckBox` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability stable

#### `lnv_ui_register_widget_color_picker`

```c
LNV_API LnvResult lnv_ui_register_widget_color_picker(LnvUi *ui);
```

Register the built-in `ColorPicker` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_ui_register_widget_color_well`

```c
LNV_API LnvResult lnv_ui_register_widget_color_well(LnvUi *ui);
```

Register the built-in `ColorWell` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_ui_register_widget_column`

```c
LNV_API LnvResult lnv_ui_register_widget_column(LnvUi *ui);
```

Register the built-in `Column` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability stable

#### `lnv_ui_register_widget_combo_box`

```c
LNV_API LnvResult lnv_ui_register_widget_combo_box(LnvUi *ui);
```

Register the built-in `ComboBox` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_ui_register_widget_command_palette`

```c
LNV_API LnvResult lnv_ui_register_widget_command_palette(LnvUi *ui);
```

Register the built-in `CommandPalette` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_ui_register_widget_date_time_picker`

```c
LNV_API LnvResult lnv_ui_register_widget_date_time_picker(LnvUi *ui);
```

Register the built-in `DateTimePicker` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_ui_register_widget_dialog`

```c
LNV_API LnvResult lnv_ui_register_widget_dialog(LnvUi *ui);
```

Register the built-in `Dialog` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability stable

#### `lnv_ui_register_widget_dock`

```c
LNV_API LnvResult lnv_ui_register_widget_dock(LnvUi *ui);
```

Register the built-in `Dock` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability stable

#### `lnv_ui_register_widget_dock_space`

```c
LNV_API LnvResult lnv_ui_register_widget_dock_space(LnvUi *ui);
```

Register the built-in `DockSpace` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_ui_register_widget_font_picker`

```c
LNV_API LnvResult lnv_ui_register_widget_font_picker(LnvUi *ui);
```

Register the built-in `FontPicker` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_ui_register_widget_glass_view`

```c
LNV_API LnvResult lnv_ui_register_widget_glass_view(LnvUi *ui);
```

Register the built-in `GlassView` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_ui_register_widget_grid`

```c
LNV_API LnvResult lnv_ui_register_widget_grid(LnvUi *ui);
```

Register the built-in `Grid` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability stable

#### `lnv_ui_register_widget_icon`

```c
LNV_API LnvResult lnv_ui_register_widget_icon(LnvUi *ui);
```

Register the built-in `Icon` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability stable

#### `lnv_ui_register_widget_image`

```c
LNV_API LnvResult lnv_ui_register_widget_image(LnvUi *ui);
```

Register the built-in `Image` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability stable

#### `lnv_ui_register_widget_list_view`

```c
LNV_API LnvResult lnv_ui_register_widget_list_view(LnvUi *ui);
```

Register the built-in `ListView` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability stable

#### `lnv_ui_register_widget_menu`

```c
LNV_API LnvResult lnv_ui_register_widget_menu(LnvUi *ui);
```

Register the built-in `Menu` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability stable

#### `lnv_ui_register_widget_menu_bar`

```c
LNV_API LnvResult lnv_ui_register_widget_menu_bar(LnvUi *ui);
```

Register the built-in `MenuBar` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_ui_register_widget_menu_item`

```c
LNV_API LnvResult lnv_ui_register_widget_menu_item(LnvUi *ui);
```

Register the built-in `MenuItem` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability stable

#### `lnv_ui_register_widget_mirror_view`

```c
LNV_API LnvResult lnv_ui_register_widget_mirror_view(LnvUi *ui);
```

Register the built-in `MirrorView` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_ui_register_widget_panel`

```c
LNV_API LnvResult lnv_ui_register_widget_panel(LnvUi *ui);
```

Register the built-in `Panel` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability stable

#### `lnv_ui_register_widget_progress_bar`

```c
LNV_API LnvResult lnv_ui_register_widget_progress_bar(LnvUi *ui);
```

Register the built-in `ProgressBar` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability stable

#### `lnv_ui_register_widget_property_grid`

```c
LNV_API LnvResult lnv_ui_register_widget_property_grid(LnvUi *ui);
```

Register the built-in `PropertyGrid` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_ui_register_widget_radio_button`

```c
LNV_API LnvResult lnv_ui_register_widget_radio_button(LnvUi *ui);
```

Register the built-in `RadioButton` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability stable

#### `lnv_ui_register_widget_rich_text`

```c
LNV_API LnvResult lnv_ui_register_widget_rich_text(LnvUi *ui);
```

Register the built-in `RichText` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_ui_register_widget_row`

```c
LNV_API LnvResult lnv_ui_register_widget_row(LnvUi *ui);
```

Register the built-in `Row` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability stable

#### `lnv_ui_register_widget_scroll_area`

```c
LNV_API LnvResult lnv_ui_register_widget_scroll_area(LnvUi *ui);
```

Register the built-in `ScrollArea` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_ui_register_widget_scroll_view`

```c
LNV_API LnvResult lnv_ui_register_widget_scroll_view(LnvUi *ui);
```

Register the built-in `ScrollView` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability stable

#### `lnv_ui_register_widget_slider`

```c
LNV_API LnvResult lnv_ui_register_widget_slider(LnvUi *ui);
```

Register the built-in `Slider` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability stable

#### `lnv_ui_register_widget_spin_box`

```c
LNV_API LnvResult lnv_ui_register_widget_spin_box(LnvUi *ui);
```

Register the built-in `SpinBox` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_ui_register_widget_split_view`

```c
LNV_API LnvResult lnv_ui_register_widget_split_view(LnvUi *ui);
```

Register the built-in `SplitView` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability stable

#### `lnv_ui_register_widget_stack`

```c
LNV_API LnvResult lnv_ui_register_widget_stack(LnvUi *ui);
```

Register the built-in `Stack` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability stable

#### `lnv_ui_register_widget_status_bar`

```c
LNV_API LnvResult lnv_ui_register_widget_status_bar(LnvUi *ui);
```

Register the built-in `StatusBar` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_ui_register_widget_switch`

```c
LNV_API LnvResult lnv_ui_register_widget_switch(LnvUi *ui);
```

Register the built-in `Switch` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability stable

#### `lnv_ui_register_widget_tab_view`

```c
LNV_API LnvResult lnv_ui_register_widget_tab_view(LnvUi *ui);
```

Register the built-in `TabView` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability stable

#### `lnv_ui_register_widget_table_view`

```c
LNV_API LnvResult lnv_ui_register_widget_table_view(LnvUi *ui);
```

Register the built-in `TableView` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_ui_register_widget_text`

```c
LNV_API LnvResult lnv_ui_register_widget_text(LnvUi *ui);
```

Register the built-in `Text` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability stable

#### `lnv_ui_register_widget_text_area`

```c
LNV_API LnvResult lnv_ui_register_widget_text_area(LnvUi *ui);
```

Register the built-in `TextArea` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_ui_register_widget_text_field`

```c
LNV_API LnvResult lnv_ui_register_widget_text_field(LnvUi *ui);
```

Register the built-in `TextField` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability stable

#### `lnv_ui_register_widget_tilt_view`

```c
LNV_API LnvResult lnv_ui_register_widget_tilt_view(LnvUi *ui);
```

Register the built-in `TiltView` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_ui_register_widget_toast`

```c
LNV_API LnvResult lnv_ui_register_widget_toast(LnvUi *ui);
```

Register the built-in `Toast` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_ui_register_widget_tool_bar`

```c
LNV_API LnvResult lnv_ui_register_widget_tool_bar(LnvUi *ui);
```

Register the built-in `ToolBar` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_ui_register_widget_tooltip`

```c
LNV_API LnvResult lnv_ui_register_widget_tooltip(LnvUi *ui);
```

Register the built-in `Tooltip` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability stable

#### `lnv_ui_register_widget_tree_view`

```c
LNV_API LnvResult lnv_ui_register_widget_tree_view(LnvUi *ui);
```

Register the built-in `TreeView` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_ui_register_widget_video_view`

```c
LNV_API LnvResult lnv_ui_register_widget_video_view(LnvUi *ui);
```

Register the built-in `VideoView` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_ui_register_widget_viewport3d`

```c
LNV_API LnvResult lnv_ui_register_widget_viewport3d(LnvUi *ui);
```

Register the built-in `Viewport3D` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_ui_register_widget_window`

```c
LNV_API LnvResult lnv_ui_register_widget_window(LnvUi *ui);
```

Register the built-in `Window` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability stable

#### `lnv_ui_register_widget_animated_image`

```c
LNV_API LnvResult lnv_ui_register_widget_animated_image(LnvUi *ui);
```

Register the built-in `AnimatedImage` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_ui_register_widget_effect_text`

```c
LNV_API LnvResult lnv_ui_register_widget_effect_text(LnvUi *ui);
```

Register the built-in `EffectText` widget class on `ui` (RFC-0011 §6).
@thread ui-thread
@ownership Borrows `ui`; static class metadata is owned by the library.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

## `lunivect/ui_workbench.h`

Lunivect UI - Desktop workbench infrastructure (RFC-0028, T5-WB-01).
SPDX-License-Identifier: MIT

PR 1 scope: command registry extensions & listeners (§1.3), custom icon registration (§1.4),
and multi-chord runtime keymap with conflict detection, AltGr/IME suppression & JSON I/O (§4.2).
MenuModel/MenuBar, ToolBar/StatusBar, and CommandPalette follow in T5-WB-02..04.

@stability experimental

### LnvMenuModel & MenuBar (RFC-0028 §2.2-§2.3, T5-WB-02)

#### `LnvMenuModel`

```c
typedef struct LnvMenuModel LnvMenuModel;
```

#### `LnvMenuModelItemKind`

```c
typedef uint32_t LnvMenuModelItemKind;
```

```c
#define LNV_MENU_MODEL_COMMAND   0u /* binds `command_name` (or OS-handled role) */
#define LNV_MENU_MODEL_SUBMENU   1u /* nested submenu with `children[0..child_count-1]` */
#define LNV_MENU_MODEL_SEPARATOR 2u
```

#### `LnvMenuPlatformMask`

```c
typedef uint32_t LnvMenuPlatformMask;
```

```c
#define LNV_MENU_PLAT_ALL     0u   /* visible on all desktop platforms */
#define LNV_MENU_PLAT_WINDOWS 0x1u
#define LNV_MENU_PLAT_LINUX   0x2u
#define LNV_MENU_PLAT_MACOS   0x4u
```

```c
#define LNV_MENU_MODEL_MAX_TOP_MENUS   32u
#define LNV_MENU_MODEL_MAX_DEPTH       8u
#define LNV_MENU_MODEL_MAX_ITEMS       512u
#define LNV_MENU_MODEL_MAX_LABEL_BYTES 256u
```

#### `LnvMenuModelItem`

```c
typedef struct LnvMenuModelItem {
    LnvMenuModelItemKind kind;
    const char *command_name;         /* COMMAND: target command name (NULL only if OS-handled role) */
    const char *label_utf8;           /* SUBMENU: required; COMMAND: optional override (NULL = command label) */
    uint32_t role;                    /* 0 = NONE; cross-platform role matching RFC-0026 §7 LnvAppMenuRole 0..19 */
    LnvMenuPlatformMask platform_mask;/* 0 = all platforms */
    const struct LnvMenuModelItem *children;
    uint32_t child_count;
    uint32_t flags;                   /* must be 0 */
    uint32_t reserved0;               /* must be 0 */
    uint32_t reserved1;               /* must be 0 */
} LnvMenuModelItem;
```

Array element (RFC-0021 §3 cat. ③): flags + reserved0/reserved1 must be 0.

What an item with both `role` and `command_name` does, never more than one of the two:
- UNDO..SELECT_ALL: the `TextField` or `TextArea` that has the focus takes it. If there is none or it has no
  use for it (COPY without a selection), the command runs.
  A widget of the application with an `event` callback of its own is asked the same way (RFC-0043 §10.3): it gets KEY_DOWN with
  LNV_MOD_PRIMARY and 'z', 'y' (or 'z' with LNV_MOD_SHIFT), 'x', 'c', 'v' or 'a', and returns true if it has done it, so what it has for Ctrl+C is
  enough. Nobody knows beforehand whether it has a use for it, so the item follows its command: disabled while that is. Without
  a command it can always be chosen. For an item that says when the widget can copy, bind a command of the same name to the widget.
- QUIT, CLOSE_WINDOW: the command runs if one of that name is found, for example to ask about unsaved
  changes. Otherwise macOS does its default action (quit request, close request); a `MenuBar` disables it.
- HIDE, HIDE_OTHERS, SHOW_ALL, MINIMIZE, ZOOM, TOGGLE_FULLSCREEN: macOS does it by itself and ignores the
  command. A `MenuBar` leaves the first three out and runs the command for the others.
- ABOUT, SETTINGS and items without a role: the command runs.
An item whose command is not found from the focused node is disabled.

#### `lnv_menu_model_item_default`

```c
LNV_INLINE LnvMenuModelItem lnv_menu_model_item_default(void)
;
```

#### `lnv_menu_model_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_menu_model_create(LnvContext *ctx, const LnvMenuModelItem *top_menus,
                                                       uint32_t count, LnvMenuModel **out_model);
```

Create a declarative menu model by validating and deep-copying `top_menus`.
Top-level items must all be `LNV_MENU_MODEL_SUBMENU`. Validates depth (<=8), total items (<=512),
UTF-8/label limits (<=256B), zero flags/reserved fields, and role constraints
(`SERVICES`/`WINDOW_MENU`/`HELP_MENU` on SUBMENU only, <=1 each; `TOGGLE_FULLSCREEN` on COMMAND only).
@thread owner-thread (of `ctx`)
@ownership Caller owns `*out_model` (NULL on error); destroy with lnv_menu_model_destroy.
           All input strings and arrays are deep-copied before return.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_menu_model_set_items`

```c
LNV_API LnvResult lnv_menu_model_set_items(LnvMenuModel *model, const LnvMenuModelItem *top_menus,
                                           uint32_t count);
```

Atomically replace all items in `model` and notify all bound `MenuBar`s and `LnvApp`.
On any validation or OOM error, previous items remain intact.
@thread owner-thread
@ownership Borrows `model` and `top_menus` (deep-copied before return).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_menu_model_destroy`

```c
LNV_API void lnv_menu_model_destroy(LnvMenuModel *model);
```

Destroy `model` (NULL-safe). Automatically unbinds from every attached `MenuBar` and `LnvApp`
via internal observer teardown before freeing (callers do not need to unbind manually first).
@thread owner-thread
@ownership Consumes `model`.
@return None.
@stability experimental

#### `lnv_menu_bar_set_model`

```c
LNV_API LnvResult lnv_menu_bar_set_model(LnvUi *ui, LnvNode menu_bar, const LnvMenuModel *model);
```

Bind or clear (`model == NULL`) the declarative menu model rendered by `menu_bar`.
Destroying `model` automatically unbinds `menu_bar`.

Standard edit roles (`LNV_APP_MENU_ROLE_UNDO`, `REDO`, `CUT`, `COPY`, `PASTE`, `SELECT_ALL`)
deliver their corresponding primary-shortcut key directly to the previously focused text control
(or custom widget with an `event` callback) bypassing ancestor `LNV_HANDLER_PREVIEW` key filters,
so the command does not execute a second time. Applications that want to restrict paste or other
edit operations should guard the control or command rather than relying solely on a preview key
handler. On macOS native menus, the same direct delivery applies whenever the role's command is
registered.
@thread owner-thread
@ownership Borrows `ui` and `model`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION (layout/draw),
        LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@stability experimental

### §1.3 Command state, query, enumeration & listeners

#### `LnvCommandChangeFlags`

```c
typedef uint32_t LnvCommandChangeFlags;
```

```c
#define LNV_COMMAND_CHANGE_CREATED   0x01u
#define LNV_COMMAND_CHANGE_DESTROYED 0x02u
#define LNV_COMMAND_CHANGE_ENABLED   0x04u
#define LNV_COMMAND_CHANGE_CHECKED   0x08u
#define LNV_COMMAND_CHANGE_LABEL     0x10u
#define LNV_COMMAND_CHANGE_ICON      0x20u
#define LNV_COMMAND_CHANGE_SHORTCUT  0x40u /* emitted when keymap overrides change effective chords */
```

#### `LnvCommandListenerId`

```c
typedef uint64_t LnvCommandListenerId;
```

#### `LnvCommandInfo`

```c
typedef struct LnvCommandInfo {
    uint32_t size;                    /* = sizeof(LnvCommandInfo) */
    LnvCommand handle;
    const char *name;                 /* borrowed until next command mutation or destroy on owner-thread */
    const char *label;                /* borrowed; "" if unset */
    const char *icon_name;            /* borrowed; NULL if unset */
    const char *radio_group;          /* borrowed; NULL if unset */
    const char *category;             /* borrowed; NULL if unset */
    LnvNode scope;
    LnvShortcut default_first;
    LnvShortcut default_second;
    bool enabled;
    bool checkable;
    bool checked;
} LnvCommandInfo;
```

Snapshot of command metadata and current state. @stability experimental

#### `lnv_command_info_default`

```c
LNV_INLINE LnvCommandInfo lnv_command_info_default(void)
;
```

#### `LnvCommandListenerFn`

```c
typedef void (*LnvCommandListenerFn)(LnvUi *ui, LnvCommand command,
                                     LnvCommandChangeFlags changed, void *user);
```

#### `lnv_ui_command_set_checked`

```c
LNV_API LnvResult lnv_ui_command_set_checked(LnvUi *ui, LnvCommand command, bool checked);
```

Set checked state of a checkable command. For radio-grouped commands, setting `checked == true`
atomically unchecks siblings in the same `(scope, radio_group)` and notifies listeners.
@thread owner-thread
@ownership Borrows `ui`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION (!checkable or
        called during layout/draw), or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_ui_command_is_checked`

```c
LNV_API bool lnv_ui_command_is_checked(const LnvUi *ui, LnvCommand command);
```

Query whether `command` is valid, checkable, and currently checked.
@thread owner-thread
@ownership Pure query.
@return true if valid, checkable, and checked; false otherwise.
@stability experimental

#### `lnv_ui_command_set_label`

```c
LNV_API LnvResult lnv_ui_command_set_label(LnvUi *ui, LnvCommand command, const char *label_utf8);
```

Update display label of `command` (UTF-8 <= 256B, deep-copied) and emit LNV_COMMAND_CHANGE_LABEL.
@thread owner-thread
@ownership Borrows `ui` and `label_utf8`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_STALE_HANDLE,
        LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_ui_command_set_icon`

```c
LNV_API LnvResult lnv_ui_command_set_icon(LnvUi *ui, LnvCommand command, const char *icon_name);
```

Update icon name of `command` (`NULL` clears; UTF-8 <= 128B, deep-copied) and emit LNV_COMMAND_CHANGE_ICON.
@thread owner-thread
@ownership Borrows `ui` and `icon_name`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_STALE_HANDLE,
        LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_ui_command_get_info`

```c
LNV_API LnvResult lnv_ui_command_get_info(const LnvUi *ui, LnvCommand command, LnvCommandInfo *out_info);
```

Snapshot metadata and current state of `command` into `*out_info` (within `out_info->size`).
@thread owner-thread
@ownership Borrows `ui`; string pointers in `*out_info` are borrowed until next command mutation/destroy.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_ui_command_count`

```c
LNV_API uint32_t lnv_ui_command_count(const LnvUi *ui);
```

Return the total number of live registered commands in `ui`.
@thread owner-thread
@ownership Pure query.
@return Live command count (0 on NULL or wrong thread).
@stability experimental

#### `lnv_ui_command_enumerate`

```c
LNV_API LnvResult lnv_ui_command_enumerate(const LnvUi *ui, LnvCommand *out_commands,
                                           uint32_t cap, uint32_t *out_total);
```

Enumerate live command handles in stable registration order.
Passing `out_commands == NULL && cap == 0` queries `*out_total` only.
@thread owner-thread
@ownership Borrows `ui`; writes up to `cap` handles into `out_commands` and total live count into `*out_total`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_ui_command_add_listener`

```c
LNV_API LnvResult lnv_ui_command_add_listener(LnvUi *ui, LnvCommandListenerFn fn, void *user,
                                              LnvCommandListenerId *out_id);
```

Subscribe to command registry lifecycle and state changes (single source of truth fan-out).
@thread owner-thread
@ownership Borrows `ui`; caller keeps `user` valid until removed or `ui` destroyed.
           Writes non-zero `*out_id` (0 on error).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED (>64 listeners),
        LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_ui_command_remove_listener`

```c
LNV_API void lnv_ui_command_remove_listener(LnvUi *ui, LnvCommandListenerId id);
```

Unsubscribe a command listener. Unknown/zero ID is a no-op; safe to call reentrantly from inside a listener.
@thread owner-thread
@ownership Borrows `ui`.
@return None.
@stability experimental

### §1.4 Application custom icon registration

```c
#define LNV_UI_MAX_CUSTOM_ICONS        1024u
#define LNV_UI_MAX_ICON_NAME_BYTES     128u
#define LNV_UI_MAX_ICON_BITMAP_DIM     256u
#define LNV_UI_MAX_ICON_PATH_COMMANDS  1024u
#define LNV_UI_MAX_ICON_PATH_POINTS    4096u
```

#### `LnvIconKind`

```c
typedef uint32_t LnvIconKind;
```

```c
#define LNV_ICON_VECTOR 0u /* LnvPathData + viewbox; tinted with theme/foreground color */
#define LNV_ICON_BITMAP 1u /* straight-alpha RGBA8 pixels; deep-copied, lazy GPU upload */
#define LNV_ICON_DRAWING 2u /* LnvDrawing, for example from an .svg file: `currentColor` in it is the foreground color */
```

#### `LnvIconFlags`

```c
typedef uint32_t LnvIconFlags;
```

```c
#define LNV_ICON_FLAG_STROKE   0x1u /* VECTOR only: stroke path instead of fill */
#define LNV_ICON_FLAG_TINTABLE 0x2u /* BITMAP only: multiply RGB by foreground tint */
#define LNV_ICON_FLAG_RECOLOR  0x4u /* DRAWING only: all of it in the foreground color (LNV_DRAWING_RECOLOR) */
```

#### `LnvIconDesc`

```c
typedef struct LnvIconDesc {
    uint32_t size;                    /* = sizeof(LnvIconDesc) */
    LnvIconKind kind;
    LnvIconFlags flags;
    /* VECTOR fields (ignored when kind == LNV_ICON_BITMAP): */
    const LnvPathData *path;          /* deep-copied commands & points; <= 1024 cmds / 4096 pts */
    float viewbox_width;              /* finite > 0 */
    float viewbox_height;             /* finite > 0 */
    LnvFillRule fill_rule;            /* default LNV_FILL_NONZERO (when FLAG_STROKE is clear) */
    float stroke_width;               /* finite > 0 in viewbox units (when FLAG_STROKE is set) */
    /* BITMAP fields (ignored when kind == LNV_ICON_VECTOR): */
    const uint8_t *rgba8_pixels;      /* straight-alpha RGBA8, deep-copied */
    uint32_t width;                   /* 1..256 */
    uint32_t height;                  /* 1..256 */
    uint32_t stride_bytes;            /* 0 = width * 4; otherwise >= width * 4 */
    /* DRAWING (tail extension): */
    LnvDrawing *drawing;              /* the registry takes a reference; drawn in its proportions in the middle of the icon */
} LnvIconDesc;
```

Custom icon description (vector path, RGBA8 bitmap or drawing). @stability experimental

#### `lnv_icon_desc_default`

```c
LNV_INLINE LnvIconDesc lnv_icon_desc_default(void)
;
```

#### `lnv_ui_icon_register`

```c
LNV_API LnvResult lnv_ui_icon_register(LnvUi *ui, const char *name, const LnvIconDesc *desc);
```

Register or replace a custom icon under `name` (1..128B valid UTF-8, no control chars) on `ui`.
Vector paths and RGBA8 bitmaps are deep-copied before return; bitmap GPU textures are created
lazily on draw and automatically recreated after GPU device loss.
@thread owner-thread
@ownership Borrows `ui`, `name`, and `desc` (all payloads deep-copied before return).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OVERFLOW,
        LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_ui_icon_register_drawing`

```c
LNV_API LnvResult lnv_ui_icon_register_drawing(LnvUi *ui, const char *name, LnvDrawing *drawing, LnvIconFlags flags);
```

lnv_ui_icon_register for a drawing (lunivect/drawing.h): wherever the name of an icon is written, `name` is this drawing then.
What is `currentColor` in it follows the foreground color of the widget, with hover, disabled, themes and transitions; other
colors stay as they are, and all of it is as translucent as the foreground.
@param flags 0 or LNV_ICON_FLAG_RECOLOR, for icons that are drawn in black instead of `currentColor`.
@thread owner-thread
@ownership Takes a reference to `drawing`, which ends when the icon is replaced or removed, or with `ui`.
@return As lnv_ui_icon_register.
@stability experimental

#### `lnv_ui_icon_unregister`

```c
LNV_API LnvResult lnv_ui_icon_unregister(LnvUi *ui, const char *name);
```

Unregister a custom icon by `name` (restoring any built-in icon of the same name). No-op if absent.
@thread owner-thread
@ownership Borrows `ui` and `name`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_ui_icon_exists`

```c
LNV_API bool lnv_ui_icon_exists(const LnvUi *ui, const char *name);
```

Query whether `name` resolves to a registered custom or built-in icon on `ui`.
@thread owner-thread
@ownership Pure query.
@return true if found, false otherwise.
@stability experimental

### §4.2 Keymap, multi-chord bindings & two-chord state machine

```c
#define LNV_KEYMAP_MAX_JSON_BYTES         (256u * 1024u)
#define LNV_KEYMAP_MAX_BINDINGS           2048u
#define LNV_KEYMAP_MAX_CHORDS_PER_COMMAND 4u
#define LNV_KEYMAP_MAX_JSON_DEPTH         8u
#define LNV_KEYMAP_MAX_KEY_STR_BYTES      64u
```

#### `LnvKeyChord`

```c
typedef struct LnvKeyChord {
    LnvShortcut first;                /* key == LNV_KEY_UNKNOWN means unbound */
    LnvShortcut second;               /* key == LNV_KEY_UNKNOWN means single-stroke */
} LnvKeyChord;
```

One single-stroke or two-stroke shortcut binding. @stability experimental

#### `LnvKeybindingOrigin`

```c
typedef uint32_t LnvKeybindingOrigin;
```

```c
#define LNV_KEYBINDING_DEFAULT       0u
#define LNV_KEYBINDING_USER_OVERRIDE 1u
#define LNV_KEYBINDING_USER_UNBIND   2u
```

#### `LnvKeyConflictKind`

```c
typedef uint32_t LnvKeyConflictKind;
```

```c
#define LNV_KEY_CONFLICT_EXACT  1u    /* identical chord in overlapping scopes */
#define LNV_KEY_CONFLICT_PREFIX 2u    /* single stroke collides with two-chord prefix in overlapping scopes */
```

#### `LnvKeybindingConflict`

```c
typedef struct LnvKeybindingConflict {
    LnvKeyConflictKind kind;
    LnvKeyChord existing_chord;
    LnvNode existing_scope;           /* {0} = global */
    char command_name[LNV_UI_MAX_COMMAND_STR_BYTES];
} LnvKeybindingConflict;
```

Reported conflict entry from lnv_ui_keymap_find_conflicts. @stability experimental

#### `LnvKeyChordCancelReason`

```c
typedef uint32_t LnvKeyChordCancelReason;
```

```c
#define LNV_KEY_CHORD_CANCEL_NONE     0u /* used in LNV_UI_EVENT_KEY_CHORD_PENDING */
#define LNV_KEY_CHORD_CANCEL_ESCAPE   1u
#define LNV_KEY_CHORD_CANCEL_MISMATCH 2u
#define LNV_KEY_CHORD_CANCEL_TIMEOUT  3u
#define LNV_KEY_CHORD_CANCEL_FOCUS    4u
#define LNV_KEY_CHORD_CANCEL_IME      5u
```

#### `LnvKeyChordEventArgs`

```c
typedef struct LnvKeyChordEventArgs {
    LnvKeyChord pending;              /* first filled, second empty */
    LnvKeyChordCancelReason reason;   /* NONE for PENDING; cancel cause for CANCELLED */
} LnvKeyChordEventArgs;
```

Event payload for LNV_UI_EVENT_KEY_CHORD_PENDING / CANCELLED. @stability experimental

#### `lnv_ui_keymap_set_chord_timeout_ms`

```c
LNV_API LnvResult lnv_ui_keymap_set_chord_timeout_ms(LnvUi *ui, uint32_t timeout_ms);
```

Configure two-chord timeout in milliseconds (valid range [200, 10000]; default 1500).
@thread owner-thread
@ownership Borrows `ui`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_ui_keymap_set_user`

```c
LNV_API LnvResult lnv_ui_keymap_set_user(LnvUi *ui, const char *command_name,
                                         const LnvKeyChord *chords, uint32_t count);
```

Set user keymap overrides for `command_name` (up to 4 chords; `count == 0` explicitly unbinds
the command's default shortcut). `chords[0]` is used for display text. Retains overrides even
if `command_name` is not registered yet. Rebuilds key index and emits `LNV_COMMAND_CHANGE_SHORTCUT`.
Each call walks the UI tree once to refresh menu shortcuts; use `lnv_ui_keymap_load_json` for bulk updates.
@thread owner-thread
@ownership Borrows `ui`, `command_name`, and `chords[0..count-1]` (deep-copied).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED (>4 chords or >2048 bindings),
        LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_ui_keymap_reset_user`

```c
LNV_API LnvResult lnv_ui_keymap_reset_user(LnvUi *ui, const char *command_name);
```

Remove user overrides for `command_name` (`NULL` resets ALL user overrides back to defaults).
Rebuilds key index and emits `LNV_COMMAND_CHANGE_SHORTCUT`.
@thread owner-thread
@ownership Borrows `ui` and `command_name`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_ui_keymap_get_effective`

```c
LNV_API LnvResult lnv_ui_keymap_get_effective(const LnvUi *ui, const char *command_name, LnvNode scope,
                                              LnvKeyChord *out_chords, uint32_t cap, uint32_t *out_count,
                                              LnvKeybindingOrigin *out_origin);
```

Query effective chords (`0..4`) for `command_name` (resolved against `scope`, `{0}` = global).
Passing `out_chords == NULL && cap == 0` queries `*out_count` and `*out_origin` only.
@thread owner-thread
@ownership Borrows `ui`; writes up to `cap` chords into `out_chords`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_ui_keymap_find_conflicts`

```c
LNV_API LnvResult lnv_ui_keymap_find_conflicts(const LnvUi *ui, LnvKeyChord chord, LnvNode scope,
                                               LnvKeybindingConflict *out, uint32_t cap,
                                               uint32_t *out_total);
```

Find all exact and prefix conflicts for `chord` overlapping `scope` (`{0}` = global).
Two bindings overlap iff scopes are equal, ancestor/descendant, or either is `{0}`.
Passing `out == NULL && cap == 0` queries `*out_total` only.
@thread owner-thread
@ownership Borrows `ui`; writes up to `cap` entries into `out` and total count into `*out_total`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_ui_keymap_format_chord`

```c
LNV_API LnvResult lnv_ui_keymap_format_chord(const LnvUi *ui, LnvKeyChord chord,
                                             char *buf, size_t cap, size_t *out_len);
```

Format `chord` into platform-idiomatic UTF-8 text (e.g. "Ctrl+K, Ctrl+C" or "Cmd+K, Cmd+C").
`buf == NULL || cap == 0` queries required bytes (excluding NUL) in `*out_len`.
@thread owner-thread
@ownership Borrows `ui`; writes NUL-terminated UTF-8 into `buf`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_ui_keymap_save_json`

```c
LNV_API LnvResult lnv_ui_keymap_save_json(const LnvUi *ui, LnvStrBuf *out_json);
```

Serialize user keymap overrides (including entries for not-yet-registered commands) as versioned
UTF-8 JSON: `{"version":1,"bindings":[{"command":"edit.redo","keys":["Primary+Y","Primary+Shift+Z"]},
{"command":"file.save","keys":[]}]}` (empty `keys` array = explicit user unbind).
Replaces `out_json` atomically on LNV_OK; leaves `out_json` untouched on failure.
@thread owner-thread
@ownership Borrows `ui` and `out_json`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_ui_keymap_load_json`

```c
LNV_API LnvResult lnv_ui_keymap_load_json(LnvUi *ui, const char *json, size_t len);
```

Parse and atomically replace user keymap overrides from untrusted UTF-8 JSON.
Strict limits (`<= 256 KiB`, depth `<= 8`, bindings `<= 2048`,
`<= 4` chords per command, duplicate object keys and duplicate command entries rejected,
unknown `version != 1` rejected, malformed key strings rejected).
On any failure, existing user bindings remain 100% unchanged.
@thread owner-thread
@ownership Borrows `ui` and `json[0..len)`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, LNV_ERR_LIMIT_EXCEEDED,
        LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@stability experimental

### ToolBar (RFC-0028 §3.1, T5-WB-03)

```c
#define LNV_TOOLBAR_MAX_ITEMS 128u
```

#### `LnvToolBarItemKind`

```c
typedef uint32_t LnvToolBarItemKind;
```

```c
#define LNV_TOOLBAR_ITEM_COMMAND   0u /* binds command_name; inherits label/icon/enabled/checked/shortcut */
#define LNV_TOOLBAR_ITEM_SEPARATOR 1u
#define LNV_TOOLBAR_ITEM_SPACER    2u /* flexible spacer pushing following items to far end */
#define LNV_TOOLBAR_ITEM_CUSTOM    3u /* detached LnvNode child (e.g. search TextField / ComboBox) */
```

#### `LnvToolBarDisplayMode`

```c
typedef uint32_t LnvToolBarDisplayMode;
```

```c
#define LNV_TOOLBAR_DISPLAY_ICON_ONLY        0u
#define LNV_TOOLBAR_DISPLAY_TEXT_ONLY        1u
#define LNV_TOOLBAR_DISPLAY_ICON_TEXT_BESIDE 2u
#define LNV_TOOLBAR_DISPLAY_ICON_TEXT_BELOW  3u
```

#### `LnvToolBarItemDesc`

```c
typedef struct LnvToolBarItemDesc {
    LnvToolBarItemKind kind;
    const char *command_name;     /* COMMAND only (1..256B UTF-8) */
    const char *tooltip_utf8;     /* optional override; NULL uses command label + effective primary shortcut */
    LnvNode custom_node;          /* CUSTOM only; detached node owned by ToolBar ONLY on LNV_OK */
    bool hide_in_overflow;        /* CUSTOM only: true = hide when overflowing; false = move into popup */
    uint32_t flags;               /* must be 0 */
    uint32_t reserved0;           /* must be 0 */
    uint32_t reserved1;           /* must be 0 */
} LnvToolBarItemDesc;
```

Array element (RFC-0021 §3 cat. ③): flags + reserved0/reserved1 must be 0.

#### `lnv_tool_bar_item_desc_default`

```c
LNV_INLINE LnvToolBarItemDesc lnv_tool_bar_item_desc_default(void)
;
```

#### `lnv_tool_bar_set_items`

```c
LNV_API LnvResult lnv_tool_bar_set_items(LnvUi *ui, LnvNode tool_bar,
                                         const LnvToolBarItemDesc *items, uint32_t count);
```

Atomically replace all items of `tool_bar`. On error, previous items remain intact and any
`custom_node` entries remain caller-owned.
@thread owner-thread
@ownership Borrows `ui` and `items`; takes ownership of `custom_node` children ONLY on LNV_OK.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_STALE_HANDLE,
        LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@stability experimental

### StatusBar (RFC-0028 §3.2, T5-WB-03)

```c
#define LNV_STATUS_BAR_MAX_SECTIONS   32u
#define LNV_STATUS_BAR_MAX_TEXT_BYTES 512u
#define LNV_STATUS_BAR_MAX_ID_BYTES   64u
```

#### `LnvStatusSectionKind`

```c
typedef uint32_t LnvStatusSectionKind;
```

```c
#define LNV_STATUS_SECTION_TEXT     0u /* plain text label (e.g. cursor Ln/Col, chord hint) */
#define LNV_STATUS_SECTION_COMMAND  1u /* clickable command trigger (e.g. UTF-8 / LF / branch) */
#define LNV_STATUS_SECTION_PROGRESS 2u /* compact progress bar (determinate 0..1 or indeterminate) + label */
#define LNV_STATUS_SECTION_CUSTOM   3u /* detached custom LnvNode */
```

#### `LnvStatusSectionAlign`

```c
typedef uint32_t LnvStatusSectionAlign;
```

```c
#define LNV_STATUS_ALIGN_START 0u      /* left in LTR, right in RTL */
#define LNV_STATUS_ALIGN_END   1u      /* right in LTR, left in RTL */
```

#### `LnvStatusSectionDesc`

```c
typedef struct LnvStatusSectionDesc {
    const char *section_id;        /* unique stable key (1..64B UTF-8) */
    LnvStatusSectionKind kind;
    LnvStatusSectionAlign align;
    const char *text_utf8;         /* initial text (<= 512B; optional) */
    const char *command_name;      /* COMMAND only */
    const char *tooltip_utf8;      /* optional <= 256B */
    LnvNode custom_node;           /* CUSTOM only */
    float min_width_dip;           /* >= 0; 0 = fit content */
    float max_width_dip;           /* 0 = unbounded */
    float flex;                    /* >= 0; stretch weight */
    int32_t priority;              /* higher priority kept longer when bar shrinks */
    bool visible;                  /* default true */
    bool live_region;              /* default false; opt-in polite screen-reader announcement for this section */
    uint32_t flags;                /* must be 0 */
    uint32_t reserved0;            /* must be 0 */
    uint32_t reserved1;            /* must be 0 */
} LnvStatusSectionDesc;
```

Array element (RFC-0021 §3 cat. ③): flags + reserved0/reserved1 must be 0.

#### `lnv_status_section_desc_default`

```c
LNV_INLINE LnvStatusSectionDesc lnv_status_section_desc_default(void)
;
```

#### `lnv_status_bar_set_sections`

```c
LNV_API LnvResult lnv_status_bar_set_sections(LnvUi *ui, LnvNode status_bar,
                                              const LnvStatusSectionDesc *sections, uint32_t count);
```

Atomically configure all sections of `status_bar`. Rejects duplicate `section_id`, non-finite
widths/flex, non-zero flags/reserved, or limits exceeded without mutating existing sections.
@thread owner-thread
@ownership Borrows `ui` and `sections`; takes ownership of `custom_node` ONLY on LNV_OK.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_STALE_HANDLE,
        LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_status_bar_set_text`

```c
LNV_API LnvResult lnv_status_bar_set_text(LnvUi *ui, LnvNode status_bar,
                                          const char *section_id, const char *text_utf8);
```

Update text of an existing TEXT / COMMAND / PROGRESS section without rebuilding the bar.
Emits a polite live-region announcement only when the section has `live_region == true`.
@thread owner-thread
@ownership Borrows `ui`, `section_id`, and `text_utf8`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_LIMIT_EXCEEDED,
        LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_OUT_OF_MEMORY,
        or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_status_bar_set_progress`

```c
LNV_API LnvResult lnv_status_bar_set_progress(LnvUi *ui, LnvNode status_bar,
                                              const char *section_id, float value_0_1,
                                              bool indeterminate, bool visible);
```

Update progress state of a PROGRESS section (`value_0_1` clamped to [0,1]; NaN/Inf rejected).
@thread owner-thread
@ownership Borrows `ui` and `section_id`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_STALE_HANDLE,
        LNV_ERR_PRECONDITION (layout/draw), or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_status_bar_set_visible`

```c
LNV_API LnvResult lnv_status_bar_set_visible(LnvUi *ui, LnvNode status_bar,
                                             const char *section_id, bool visible);
```

Toggle visibility of an existing section.
@thread owner-thread
@ownership Borrows `ui` and `section_id`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_STALE_HANDLE,
        LNV_ERR_PRECONDITION (layout/draw), or LNV_ERR_WRONG_THREAD.
@stability experimental

### CommandPalette (RFC-0028 §5.2, T5-WB-04)

```c
#define LNV_PALETTE_MAX_PROVIDERS       16u
#define LNV_PALETTE_MAX_PREFIX_BYTES    16u
#define LNV_PALETTE_MAX_QUERY_BYTES     256u
#define LNV_PALETTE_MAX_RESULTS         200u
#define LNV_PALETTE_MAX_HIGHLIGHT_SPANS 32u
#define LNV_PALETTE_MAX_ITEM_TEXT_BYTES 512u
```

#### `LnvPaletteProviderId`

```c
typedef uint64_t LnvPaletteProviderId;
```

#### `LnvPaletteQuery`

```c
typedef struct LnvPaletteQuery LnvPaletteQuery;
```

#### `LnvTextByteSpan`

```c
typedef struct LnvTextByteSpan {
    uint32_t start;                   /* UTF-8 byte offset within label_utf8 */
    uint32_t len;                     /* UTF-8 byte length */
} LnvTextByteSpan;
```

#### `LnvPaletteItem`

```c
typedef struct LnvPaletteItem {
    uint64_t item_id;                 /* provider-defined stable ID */
    const char *label_utf8;           /* primary text (1..512B UTF-8, copied) */
    const char *detail_utf8;          /* optional secondary text/category/address (<= 512B) */
    const char *shortcut_utf8;        /* optional right-aligned shortcut/badge (<= 64B) */
    const char *icon_name;            /* optional icon name (<= 128B) */
    int32_t score;                    /* higher ranks first; built-in commands score ~0..10k (fuzzy/detail), +1e6 (contiguous), +1e7 (label); prefix "" reserves up to 50 of 200 slots for provider items */
    const LnvTextByteSpan *highlights;/* optional highlight spans (<= 32) */
    uint32_t highlight_count;
    bool enabled;                     /* false = shown dimmed, Enter ignored */
    uint32_t flags;                   /* must be 0 */
    uint32_t reserved0;               /* must be 0 */
    uint32_t reserved1;               /* must be 0 */
} LnvPaletteItem;
```

Array element (RFC-0021 §3 cat. ③): flags + reserved0/reserved1 must be 0.

#### `LnvPaletteQueryFn`

```c
typedef void (*LnvPaletteQueryFn)(void *user, LnvPaletteQuery *query);
```

#### `LnvPaletteExecuteFn`

```c
typedef void (*LnvPaletteExecuteFn)(void *user, uint64_t item_id);
```

#### `LnvPaletteProviderDesc`

```c
typedef struct LnvPaletteProviderDesc {
    uint32_t size;                    /* = sizeof(LnvPaletteProviderDesc) */
    const char *prefix_utf8;          /* e.g. "@", ":", "#" ("" = mixed mode merged with built-in commands; unique per palette) */
    const char *placeholder_utf8;     /* optional search input placeholder when prefix active */
    LnvPaletteQueryFn query;          /* required; `query` borrowed for call duration */
    LnvPaletteExecuteFn execute;      /* required */
    void *user;
} LnvPaletteProviderDesc;
```

#### `lnv_palette_provider_desc_default`

```c
LNV_INLINE LnvPaletteProviderDesc lnv_palette_provider_desc_default(void)
;
```

#### `lnv_palette_query_retain`

```c
LNV_API void lnv_palette_query_retain(LnvPaletteQuery *query);
```

Increment atomic reference count of `query` so an async worker can safely hold it past `query()`.
@thread any-thread
@ownership Caller acquires one reference and must pair with `lnv_palette_query_release`.
@return None.
@stability experimental

#### `lnv_palette_query_release`

```c
LNV_API void lnv_palette_query_release(LnvPaletteQuery *query);
```

Decrement atomic reference count of `query`, freeing its immutable buffer when count hits 0. NULL-safe.
@thread any-thread
@ownership Releases one reference.
@return None.
@stability experimental

#### `lnv_palette_query_is_cancelled`

```c
LNV_API bool lnv_palette_query_is_cancelled(const LnvPaletteQuery *query);
```

Poll whether `query` has been superseded, provider removed, or palette closed/destroyed.
@thread any-thread
@ownership Pure atomic load.
@return true if cancelled (or NULL), false while still current.
@stability experimental

#### `lnv_palette_query_text`

```c
LNV_API const char *lnv_palette_query_text(const LnvPaletteQuery *query, size_t *out_len);
```

Return immutable NUL-terminated UTF-8 query text (prefix stripped) owned by `query`.
Valid for as long as the caller holds a reference to `query`.
@thread any-thread
@ownership Borrowed from `query`.
@return Non-NULL UTF-8 string ("" on NULL), writing byte length to optional `*out_len`.
@stability experimental

#### `lnv_palette_query_max_results`

```c
LNV_API uint32_t lnv_palette_query_max_results(const LnvPaletteQuery *query);
```

Return maximum requested result count for `query` (<= LNV_PALETTE_MAX_RESULTS).
@thread any-thread
@ownership Pure immutable read.
@return Maximum result count (0 on NULL).
@stability experimental

#### `lnv_command_palette_open`

```c
LNV_API LnvResult lnv_command_palette_open(LnvUi *ui, LnvNode palette, LnvViewportId viewport,
                                           const char *initial_query_utf8);
```

Open `palette` as a top-centered dismissible overlay on `viewport`, saving `previous_focus`.
@thread owner-thread
@ownership Borrows `ui` and `initial_query_utf8`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_STALE_HANDLE,
        LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_command_palette_close`

```c
LNV_API LnvResult lnv_command_palette_close(LnvUi *ui, LnvNode palette);
```

Close `palette`, cancel active `LnvPaletteQuery`, and restore `previous_focus`.
@thread owner-thread
@ownership Borrows `ui`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_command_palette_add_provider`

```c
LNV_API LnvResult lnv_command_palette_add_provider(LnvUi *ui, LnvNode palette,
                                                   const LnvPaletteProviderDesc *desc,
                                                   LnvPaletteProviderId *out_id);
```

Register a custom sync/async data provider on `palette`. Rejects duplicate `prefix_utf8` or >16 providers.
@thread owner-thread
@ownership Borrows `ui` and `desc` (`desc->user` remains caller-owned until unregistered or palette destroyed).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, LNV_ERR_LIMIT_EXCEEDED,
        LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_command_palette_remove_provider`

```c
LNV_API void lnv_command_palette_remove_provider(LnvUi *ui, LnvNode palette, LnvPaletteProviderId id);
```

Unregister a custom provider and cancel any active query bound to it. Safe if unknown/0.
@thread owner-thread
@ownership Borrows `ui`.
@return None.
@stability experimental

#### `lnv_command_palette_submit_results`

```c
LNV_API LnvResult lnv_command_palette_submit_results(LnvUi *ui, LnvNode palette,
                                                     const LnvPaletteQuery *query,
                                                     const LnvPaletteItem *items, uint32_t count,
                                                     bool is_final, bool *out_accepted);
```

Submit sync or async results for `query` on the UI owner thread.
If `query` is cancelled, belongs to another palette, or its provider was removed, discards cleanly
(returns `LNV_OK`, `*out_accepted = false`). Deep-copies all items/spans (<= 200 items, zero flags/reserved).
@thread owner-thread
@ownership Borrows `ui`, `query`, and `items[0..count-1]`; writes optional `*out_accepted`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_STALE_HANDLE,
        LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@stability experimental
