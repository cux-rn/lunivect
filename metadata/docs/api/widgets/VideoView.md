# `VideoView`

Displays a Render2D YUV video frame with configurable fit mode, rounded-rect clipping, and optional subtitle overlay.

- **ID**: `LNV_WIDGET_VIDEO_VIEW` (`32`)
- **Base**: `Control` · **Registration group**: `LNV_WIDGETS_EXTENDED`
- **Category**: `display` · **Content**: `none` · **Focusable**: `false` · **Stability**: `experimental` (since `0.1`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `fit` | `LNV_PROP_FIT` | `Enum` | `"contain"` | bindable | How the video frame is scaled inside the content bounds. Under fit=none, 1 video display pixel is drawn as 1 DIP centered in the content rect. |
| `tint` | `LNV_PROP_TINT` | `Color` | `"#FFFFFFFF"` | bindable, animatable | Multiplicative tint color for fades or background dimming. |
| `sampling` | `LNV_PROP_SAMPLING` | `Enum` | `"linear"` | bindable | Texture filtering mode for the YUV frame. |
| `showSubtitles` | `LNV_PROP_SHOW_SUBTITLES` | `Bool` | `true` | bindable | Whether to draw active subtitle cues over the video. |
| `subtitleFontSize` | `LNV_PROP_SUBTITLE_FONT_SIZE` | `Float` | `20.0` | bindable | Subtitle font size in DIP. |
| `subtitleColor` | `LNV_PROP_SUBTITLE_COLOR` | `Color` | `"#FFFFFFFF"` | bindable | Default subtitle foreground color (overridable by cue inline color spans). |
| `subtitleBackground` | `LNV_PROP_SUBTITLE_BACKGROUND` | `Color` | `"#000000B3"` | bindable | Rounded pill background color behind subtitle cues (alpha 0 disables). |
| `subtitleMarginBottom` | `LNV_PROP_SUBTITLE_MARGIN_BOTTOM` | `Float` | `24.0` | bindable | Default bottom margin in DIP for cues without an explicit line percentage. |
