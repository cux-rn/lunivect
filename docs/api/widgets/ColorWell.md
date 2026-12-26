# `ColorWell`

A button that shows a color and opens a ColorPicker to change it. Include lunivect/ui_pickers.h.

- **ID**: `LNV_WIDGET_COLOR_WELL` (`49`)
- **Base**: `Control` · **Registered by**: `lnv_ui_register_widget_color_well`
- **Category**: `input` · **Content**: `none` · **Focusable**: `true` · **Stability**: `experimental` (since `0.5`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `color` | `LNV_PROP_COLOR` | `Color` | `"#000000"` | bindable, animatable | The chosen color (two-way bindable). |
| `showAlpha` | `LNV_PROP_SHOW_ALPHA` | `Bool` | `false` | bindable | For the panel: the user can also change the opacity. If false, the opacity of color stays as the program has set it. |
| `open` | `LNV_PROP_OPEN` | `Bool` | `false` | bindable | Whether the panel is open (two-way bindable). |

## Events

| Name | Macro | Routing | Args | Description |
|---|---|---|---|---|
| `onChange` | `LNV_UI_EVENT_CHANGE` | `bubble` | — | Raised whenever the user has changed the color in the panel, and when Escape has brought back the one from before. |
| `onValueCommitted` | `LNV_UI_EVENT_VALUE_COMMITTED` | `bubble` | — | Raised once when the panel closes with another color than it was opened with, but not by Escape: one step to undo. |

## States

`hover`, `pressed`, `focused`, `focusVisible`, `disabled`
