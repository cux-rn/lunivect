# `Control`

Abstract base class for styled controls, adding box model, brush, and inherited typography properties.

- **ID**: `LNV_WIDGET_CONTROL` (`2`)
- **Base**: `Node` · **Registered by**: —
- **Category**: `basic` · **Content**: `none` · **Focusable**: `false` · **Stability**: `stable` (since `0.1`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `padding` | `LNV_PROP_PADDING` | `Thickness` | `0` | bindable, animatable | Inner padding between the border and content (DIP). |
| `background` | `LNV_PROP_BACKGROUND` | `Brush` | `"#00000000"` | bindable | Background fill brush. |
| `borderBrush` | `LNV_PROP_BORDER_BRUSH` | `Brush` | `"#00000000"` | bindable | Border stroke brush. |
| `borderThickness` | `LNV_PROP_BORDER_THICKNESS` | `Thickness` | `0` | bindable, animatable | Border widths (DIP). |
| `cornerRadius` | `LNV_PROP_CORNER_RADIUS` | `CornerRadii` | `0` | bindable, animatable | Corner radii (DIP). |
| `boxShadow` | `LNV_PROP_BOX_SHADOW` | `Shadows` | `[]` | animatable | Shadows along the border box and its corner radii, outside or inside; the first one lies on top. Experimental. |
| `backdropFilter` | `LNV_PROP_BACKDROP_FILTER` | `Filters` | `[]` | animatable | Filters applied to what is already drawn behind the border box (frosted glass); needs a translucent background to show. Experimental. |
| `foreground` | `LNV_PROP_FOREGROUND` | `Color` | `"#1A1D21FF"` | inherits, bindable, animatable | Inherited foreground text and icon color. |
| `fontFamily` | `LNV_PROP_FONT_FAMILY` | `String` | `""` | inherits, bindable | Inherited font family list (empty = system UI font). |
| `fontSize` | `LNV_PROP_FONT_SIZE` | `Float` | `14.0` | inherits, bindable, animatable | Inherited font size in DIP. |
| `fontWeight` | `LNV_PROP_FONT_WEIGHT` | `Int32` | `400` | inherits, bindable | Inherited font weight (100..900). |
| `fontStyle` | `LNV_PROP_FONT_STYLE` | `Enum` | `"normal"` | inherits, bindable | Inherited font style. |
| `lang` | `LNV_PROP_LANG` | `String` | `""` | inherits, bindable | Inherited BCP-47 language tag. |
| `letterSpacing` | `LNV_PROP_LETTER_SPACING` | `Float` | `0.0` | inherits, bindable, animatable | Inherited space added after every grapheme cluster, in DIP; may be negative. Not added inside cursive joins. Experimental. |
| `fontFeatures` | `LNV_PROP_FONT_FEATURES` | `String` | `""` | inherits, bindable | Inherited OpenType features: names of 4 letters or digits separated by commas, each with an optional value from 0 to 65535 (1 if left out), for example "tnum" or "ss01=2, liga=0". At most 16; of two with the same name the later one counts. A value set on a child replaces the inherited one. Experimental. |
| `accessibleLiveRegion` | `LNV_PROP_ACCESSIBLE_LIVE_REGION` | `Enum` | `"off"` | bindable | Accessibility live-region politeness for dynamic content updates (RFC-0017 §2.5). |
| `dropTypes` | `LNV_PROP_DROP_TYPES` | `String` | `""` | bindable | What can be dropped here: up to 32 types separated by commas, the preferred one first, such as "app/track, text/uri-list, image/*". A name that a source of this program gives as local_type hands over the object itself. Empty: not a target. Works after lnv_app_enable_drag_drop. Experimental. |
| `dropActions` | `LNV_PROP_DROP_ACTIONS` | `Flags` | `["copy", "move"]` | bindable | What a drop here can do with the content. Experimental. |
| `enterMotion` | `LNV_PROP_ENTER_MOTION` | `Flags` | `[]` | bindable | Motion when this control enters: fade, up, down, left, right, scale, appear (RFC-0046). Works after lnv_ui_enable_motion. Experimental. |
| `exitMotion` | `LNV_PROP_EXIT_MOTION` | `Flags` | `[]` | bindable | Motion when this control exits: fade, up, down, left, right, scale; appear is accepted and ignored (RFC-0046). Works after lnv_ui_enable_motion. Experimental. |
| `moveMotion` | `LNV_PROP_MOVE_MOTION` | `Bool` | `false` | bindable | Slide smoothly with a spring when the arranged box changes (RFC-0046). Works after lnv_ui_enable_motion. Experimental. |
| `motionId` | `LNV_PROP_MOTION_ID` | `String` | `""` | bindable | Shared-element identifier: when one control with this ID leaves and another with the same ID enters in the same update, the new one flies from the old box (RFC-0046). Works after lnv_ui_enable_motion. Experimental. |
| `motionDuration` | `LNV_PROP_MOTION_DURATION` | `Duration` | `"0ms"` | bindable | Duration for enter/exit (0ms = 250ms enter, 150ms exit) and spring response for move/shared-element motion (0ms = 350ms) (RFC-0046). Experimental. |
| `motionDistance` | `LNV_PROP_MOTION_DISTANCE` | `Float` | `16.0` | bindable | Travel distance in DIP for directional enter/exit motion (RFC-0046). Experimental. |
| `motionScale` | `LNV_PROP_MOTION_SCALE` | `Float` | `0.92` | bindable | Starting/ending scale factor when the scale motion flag is set (0..4) (RFC-0046). Experimental. |
| `motionBounce` | `LNV_PROP_MOTION_BOUNCE` | `Float` | `0.0` | bindable | Spring bounce for move and shared-element motion (0 = no overshoot, up to 1; damping ratio = 1 - bounce) (RFC-0046). Experimental. |
| `motionStagger` | `LNV_PROP_MOTION_STAGGER` | `Duration` | `"0ms"` | bindable | Set on a parent: the n-th child entering in the same update starts n * motionStagger later, up to 20 steps (RFC-0046). Experimental. |

## Events

| Name | Macro | Routing | Args | Description |
|---|---|---|---|---|
| `onPinch` | `LNV_UI_EVENT_PINCH` | `tunnelBubble` | `LnvPinchEventArgs` | Two fingers move apart or together, on a touch screen or a touchpad. Experimental. |
| `onRotate` | `LNV_UI_EVENT_ROTATE` | `tunnelBubble` | `LnvRotateEventArgs` | Two fingers turn on a touch screen. Experimental. |
| `onSwipe` | `LNV_UI_EVENT_SWIPE` | `tunnelBubble` | `LnvSwipeEventArgs` | A quick stroke of one finger that nothing has scrolled or dragged with. Experimental. |
| `onDragPrepare` | `LNV_UI_EVENT_DRAG_PREPARE` | `bubble` | `LnvDragPrepareEventArgs` | The pointer wants to drag something from here: call lnv_ui_start_drag, or do nothing. Experimental. |
| `onDragOver` | `LNV_UI_EVENT_DRAG_OVER` | `direct` | `LnvDragOverEventArgs` | Something with a type in dropTypes is dragged over this control; lnv_ui_drop_accept can refuse it or change the action. Experimental. |
| `onDragLeave` | `LNV_UI_EVENT_DRAG_LEAVE` | `direct` | — | The drag has left this control or was cancelled. Experimental. |
| `onDrop` | `LNV_UI_EVENT_DROP` | `direct` | `LnvDropEventArgs` | Released over this control: add the content. Experimental. |
| `onDragFinish` | `LNV_UI_EVENT_DRAG_FINISH` | `direct` | `LnvDragFinishEventArgs` | The drag that this control has started is over; delete the original if remove_source is true. Experimental. |
| `onMachineChanged` | `LNV_UI_EVENT_MACHINE_CHANGED` | `direct` | `LnvMachineChangedEventArgs` | The state machine of this node has gone to another state (ui_machine.h); one event for each transition. Experimental. |
