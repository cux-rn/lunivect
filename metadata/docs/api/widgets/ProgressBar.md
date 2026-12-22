# `ProgressBar`

Determinate or indeterminate linear progress indicator.

- **ID**: `LNV_WIDGET_PROGRESS_BAR` (`13`)
- **Base**: `Control` · **Registration group**: `LNV_WIDGETS_BASIC`
- **Category**: `display` · **Content**: `none` · **Focusable**: `false` · **Stability**: `stable` (since `0.1`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `value` | `LNV_PROP_VALUE` | `Float` | `0.0` | bindable, animatable | Current progress value. |
| `min` | `LNV_PROP_MIN` | `Float` | `0.0` | bindable | Minimum progress bound. |
| `max` | `LNV_PROP_MAX` | `Float` | `100.0` | bindable | Maximum progress bound. |
| `indeterminate` | `LNV_PROP_INDETERMINATE` | `Bool` | `false` | bindable | Whether progress is indeterminate. |
