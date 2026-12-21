# `Icon`

Vector or glyph icon rendered at a specified DIP size using the inherited foreground color.

- **ID**: `LNV_WIDGET_ICON` (`10`)
- **Base**: `Control` · **Registration group**: `LNV_WIDGETS_BASIC`
- **Category**: `display` · **Content**: `none` · **Focusable**: `false` · **Stability**: `stable` (since `0.1`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `iconName` | `LNV_PROP_ICON_NAME` | `String` | `""` | bindable | Logical icon identifier. |
| `iconSize` | `LNV_PROP_ICON_SIZE` | `Float` | `16.0` | bindable, animatable | Square icon size in DIP. |
