# `Row`

Horizontal flex-like linear layout container with optional wrapping and baseline alignment.

- **ID**: `LNV_WIDGET_ROW` (`16`)
- **Base**: `Control` · **Registration group**: `LNV_WIDGETS_LAYOUT`
- **Category**: `layout` · **Content**: `multiple` · **Focusable**: `false` · **Stability**: `stable` (since `0.1`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `gap` | `LNV_PROP_GAP` | `Float` | `0.0` | bindable, animatable | Spacing between consecutive children (DIP). |
| `mainAlign` | `LNV_PROP_MAIN_ALIGN` | `Enum` | `"start"` | bindable | Child distribution along the main axis. |
| `crossAlign` | `LNV_PROP_CROSS_ALIGN` | `Enum` | `"stretch"` | bindable | Child alignment along the cross axis. |
| `wrap` | `LNV_PROP_WRAP` | `Bool` | `false` | bindable | Wrap overflowing children onto additional lines. |
