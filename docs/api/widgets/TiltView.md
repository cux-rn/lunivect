# `TiltView`

A card in perspective: its first child is the front and its second one the back.

- **ID**: `LNV_WIDGET_TILT_VIEW` (`55`)
- **Base**: `Control` · **Registered by**: `lnv_ui_register_widget_tilt_view`
- **Category**: `layout` · **Content**: `multiple` · **Focusable**: `false` · **Stability**: `experimental` (since `0.6`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `rotateX` | `LNV_PROP_ROTATE_X` | `Float` | `0.0` | bindable, animatable | Degrees about the horizontal line through the middle; > 0 moves the upper edge away. Experimental. |
| `rotateY` | `LNV_PROP_ROTATE_Y` | `Float` | `0.0` | bindable, animatable | Degrees about the vertical line through the middle; > 0 moves the right edge away. From 90 to 270 the back is seen. Experimental. |
| `perspective` | `LNV_PROP_PERSPECTIVE` | `Float` | `800.0` | bindable | How far in front of the card the eye is, in DIP: less is more dramatic, 0 is without perspective. Experimental. |
| `pointerTilt` | `LNV_PROP_POINTER_TILT` | `Float` | `0.0` | bindable | How many degrees the card leans at most towards the mouse or pen over it; not for touch, and not when there is to be less motion. Experimental. |
