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
| `foreground` | `LNV_PROP_FOREGROUND` | `Color` | `"#1A1D21FF"` | inherits, bindable, animatable | Inherited foreground text and icon color. |
| `fontFamily` | `LNV_PROP_FONT_FAMILY` | `String` | `""` | inherits, bindable | Inherited font family list (empty = system UI font). |
| `fontSize` | `LNV_PROP_FONT_SIZE` | `Float` | `14.0` | inherits, bindable, animatable | Inherited font size in DIP. |
| `fontWeight` | `LNV_PROP_FONT_WEIGHT` | `Int32` | `400` | inherits, bindable | Inherited font weight (100..900). |
| `fontStyle` | `LNV_PROP_FONT_STYLE` | `Enum` | `"normal"` | inherits, bindable | Inherited font style. |
| `lang` | `LNV_PROP_LANG` | `String` | `""` | inherits, bindable | Inherited BCP-47 language tag. |
| `accessibleLiveRegion` | `LNV_PROP_ACCESSIBLE_LIVE_REGION` | `Enum` | `"off"` | bindable | Accessibility live-region politeness for dynamic content updates (RFC-0017 §2.5). |
