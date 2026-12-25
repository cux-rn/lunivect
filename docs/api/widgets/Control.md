# `Control`

Abstract base class for styled controls, adding box model, brush, and inherited typography properties.

- **ID**: `LNV_WIDGET_CONTROL` (`2`)
- **Base**: `Node` · **Registration group**: —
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
