# `Image`

Displays a borrowed Render2D image with configurable fit mode and optional tint.

- **ID**: `LNV_WIDGET_IMAGE` (`11`)
- **Base**: `Control` · **Registration group**: `LNV_WIDGETS_BASIC`
- **Category**: `display` · **Content**: `none` · **Focusable**: `false` · **Stability**: `stable` (since `0.1`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `source` | `LNV_PROP_SOURCE` | `ImageRef` | `null` | bindable | Borrowed Render2D image handle. |
| `fit` | `LNV_PROP_FIT` | `Enum` | `"contain"` | bindable | How the image is scaled inside bounds. |
| `tint` | `LNV_PROP_TINT` | `Color` | `"#FFFFFFFF"` | bindable, animatable | Multiplicative tint color. |
