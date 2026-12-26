# `ColorPicker`

A panel to choose a color by hue, saturation, brightness, opacity or text. Include lunivect/ui_pickers.h.

- **ID**: `LNV_WIDGET_COLOR_PICKER` (`48`)
- **Base**: `Control` · **Registered by**: `lnv_ui_register_widget_color_picker`
- **Category**: `input` · **Content**: `none` · **Focusable**: `true` · **Stability**: `experimental` (since `0.5`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `color` | `LNV_PROP_COLOR` | `Color` | `"#000000"` | bindable, animatable | The chosen color (two-way bindable). |
| `showAlpha` | `LNV_PROP_SHOW_ALPHA` | `Bool` | `false` | bindable | The user can also change the opacity, and the text has 8 digits. If false, the opacity of color stays as the program has set it. |

## Events

| Name | Macro | Routing | Args | Description |
|---|---|---|---|---|
| `onChange` | `LNV_UI_EVENT_CHANGE` | `bubble` | — | Raised whenever the user has changed the color, also during a drag. |
| `onValueCommitted` | `LNV_UI_EVENT_VALUE_COMMITTED` | `bubble` | — | Raised once when a drag has ended, and behind onChange for everything else. |

## States

`hover`, `pressed`, `focused`, `focusVisible`, `disabled`
