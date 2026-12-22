# `SpinBox`

Numeric spin box with double-precision internal state, locale-independent parsing, and step rounding.

- **ID**: `LNV_WIDGET_SPIN_BOX` (`36`)
- **Base**: `Control` · **Registration group**: `LNV_WIDGETS_PRO`
- **Category**: `input` · **Content**: `none` · **Focusable**: `true` · **Stability**: `experimental` (since `0.5`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `value` | `LNV_PROP_VALUE` | `Float` | `0.0` | bindable | Current numeric value (synced from double-precision internal value). |
| `min` | `LNV_PROP_MIN` | `Float` | `0.0` | bindable | Minimum allowed value. |
| `max` | `LNV_PROP_MAX` | `Float` | `100.0` | bindable | Maximum allowed value. |
| `step` | `LNV_PROP_STEP` | `Float` | `1.0` | bindable | Increment/decrement step size (> 0). |
| `decimals` | `LNV_PROP_DECIMALS` | `Int32` | `0` | bindable | Number of decimal places displayed (0..15). |

## Events

| Name | Macro | Routing | Args | Description |
|---|---|---|---|---|
| `onChange` | `LNV_UI_EVENT_CHANGE` | `bubble` | — | Raised on user interaction when value changes. |
| `onValueCommitted` | `LNV_UI_EVENT_VALUE_COMMITTED` | `bubble` | — | Raised when a user edit or step commits. |

## States

`hover`, `pressed`, `focused`, `focusVisible`, `disabled`
