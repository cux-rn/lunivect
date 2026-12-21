# `RadioButton`

Mutually exclusive option control grouped by groupName within an enclosing container.

- **ID**: `LNV_WIDGET_RADIO_BUTTON` (`14`)
- **Base**: `Control` · **Registration group**: `LNV_WIDGETS_BASIC`
- **Category**: `input` · **Content**: `none` · **Focusable**: `true` · **Stability**: `stable` (since `0.1`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `text` | `LNV_PROP_TEXT` | `String` | `""` | bindable | Label text. |
| `checked` | `LNV_PROP_CHECKED` | `Bool` | `false` | bindable | Whether this option is selected. |
| `groupName` | `LNV_PROP_GROUP_NAME` | `String` | `""` | bindable | Radio group identifier (empty = sibling group). |

## Events

| Name | Macro | Routing | Args | Description |
|---|---|---|---|---|
| `onChange` | `LNV_UI_EVENT_CHANGE` | `bubble` | — | Raised when this option becomes checked. |

## States

`hover`, `pressed`, `focused`, `focusVisible`, `disabled`, `checked`
