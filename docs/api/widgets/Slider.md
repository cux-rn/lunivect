# `Slider`

Continuous or stepped range input control supporting pointer drag and keyboard stepping.

- **ID**: `LNV_WIDGET_SLIDER` (`18`)
- **Base**: `Control` · **Registration group**: `LNV_WIDGETS_BASIC`
- **Category**: `input` · **Content**: `none` · **Focusable**: `true` · **Stability**: `stable` (since `0.1`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `value` | `LNV_PROP_VALUE` | `Float` | `0.0` | bindable, animatable | Current numeric value. |
| `min` | `LNV_PROP_MIN` | `Float` | `0.0` | bindable | Minimum range value. |
| `max` | `LNV_PROP_MAX` | `Float` | `100.0` | bindable | Maximum range value. |
| `step` | `LNV_PROP_STEP` | `Float` | `0.0` | bindable | Step increment (0 = continuous). |
| `orientation` | `LNV_PROP_ORIENTATION` | `Enum` | `"horizontal"` | bindable | Slider track orientation. |

## Events

| Name | Macro | Routing | Args | Description |
|---|---|---|---|---|
| `onChange` | `LNV_UI_EVENT_CHANGE` | `bubble` | — | Raised continuously while value changes. |
| `onValueCommitted` | `LNV_UI_EVENT_VALUE_COMMITTED` | `bubble` | — | Raised when drag or keyboard adjustment completes. |

## States

`hover`, `pressed`, `focused`, `focusVisible`, `disabled`
