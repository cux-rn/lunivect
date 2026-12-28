# `AnimatedImage`

Displays an animated sequence of RGBA8 frames with fit, tint, speed, and reduced-motion support.

- **ID**: `LNV_WIDGET_ANIMATED_IMAGE` (`53`)
- **Base**: `Image` · **Registered by**: `lnv_ui_register_widget_animated_image`
- **Category**: `display` · **Content**: `none` · **Focusable**: `false` · **Stability**: `experimental` (since `0.6`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `playing` | `LNV_PROP_PLAYING` | `Bool` | `true` | bindable | When false, playback pauses on the current frame. Setting false -> true overrides reduced motion. Experimental. |
| `playbackSpeed` | `LNV_PROP_PLAYBACK_SPEED` | `Float` | `1.0` | bindable | Playback speed multiplier (0.1..10.0). Experimental. |

## Events

| Name | Macro | Routing | Args | Description |
|---|---|---|---|---|
| `onFinish` | `LNV_UI_EVENT_FINISH` | `direct` | — | Fired when a finite-loop animation completes its last loop and stops on the final frame. Experimental. |
