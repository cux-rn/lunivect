# `Toast`

Non-intrusive timed notification host and toast stack with severity styling and screen-reader live announcements.

- **ID**: `LNV_WIDGET_TOAST` (`35`)
- **Base**: `Control` · **Registration group**: `LNV_WIDGETS_PRO`
- **Category**: `display` · **Content**: `none` · **Focusable**: `false` · **Stability**: `experimental` (since `0.5`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `severity` | `LNV_PROP_SEVERITY` | `Enum` | `"info"` | bindable | Default severity for pushed toast notifications. |
| `durationMs` | `LNV_PROP_DURATION_MS` | `Int32` | `4000` | bindable | Default auto-dismiss duration in milliseconds (0 = persistent). |
| `dismissible` | `LNV_PROP_DISMISSIBLE` | `Bool` | `true` | bindable | Whether toasts show a dismiss button by default. |
| `placement` | `LNV_PROP_PLACEMENT` | `Enum` | `"topRight"` | bindable | Anchor corner/edge for toast stack layout. |
| `maxVisible` | `LNV_PROP_MAX_VISIBLE` | `Int32` | `5` | bindable | Maximum number of simultaneously visible toast items (1..32). |

## Events

| Name | Macro | Routing | Args | Description |
|---|---|---|---|---|
| `onClick` | `LNV_UI_EVENT_CLICK` | `bubble` | — | Raised when a toast action or dismiss control is activated. |
| `onClose` | `LNV_UI_EVENT_CLOSE` | `direct` | `LnvToastEventArgs` | Raised when a toast item is dismissed, evicted, or expires (reason: 0=timeout, 1=user, 2=action, 3=api, 4=evicted). |
| `onToastAction` | `LNV_UI_EVENT_TOAST_ACTION` | `bubble` | `LnvToastEventArgs` | Raised when a toast action button is clicked, before the toast closes with reason 2. |

## States

`hover`, `disabled`
