# `Switch`

Immediate-effect on/off toggle switch with animated thumb transition.

- **ID**: `LNV_WIDGET_SWITCH` (`20`)
- **Base**: `Control` · **Registration group**: `LNV_WIDGETS_BASIC`
- **Category**: `input` · **Content**: `none` · **Focusable**: `true` · **Stability**: `stable` (since `0.1`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `text` | `LNV_PROP_TEXT` | `String` | `""` | bindable | Label text. |
| `checked` | `LNV_PROP_CHECKED` | `Bool` | `false` | bindable | On/off toggle state. |

## Events

| Name | Macro | Routing | Args | Description |
|---|---|---|---|---|
| `onChange` | `LNV_UI_EVENT_CHANGE` | `bubble` | — | Raised when the switch state toggles. |

## States

`hover`, `pressed`, `focused`, `focusVisible`, `disabled`, `checked`
