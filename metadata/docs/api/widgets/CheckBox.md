# `CheckBox`

Boolean or tri-state toggle control with an optional text label.

- **ID**: `LNV_WIDGET_CHECK_BOX` (`6`)
- **Base**: `Control` · **Registration group**: `LNV_WIDGETS_BASIC`
- **Category**: `input` · **Content**: `none` · **Focusable**: `true` · **Stability**: `stable` (since `0.1`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `text` | `LNV_PROP_TEXT` | `String` | `""` | bindable | Label text. |
| `checked` | `LNV_PROP_CHECKED` | `Bool` | `false` | bindable | Checked state. |
| `indeterminate` | `LNV_PROP_INDETERMINATE` | `Bool` | `false` | bindable | Mixed/indeterminate visual and semantic state. |

## Events

| Name | Macro | Routing | Args | Description |
|---|---|---|---|---|
| `onChange` | `LNV_UI_EVENT_CHANGE` | `bubble` | — | Raised when checked changes due to user interaction. |

## States

`hover`, `pressed`, `focused`, `focusVisible`, `disabled`, `checked`
