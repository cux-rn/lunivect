# `RichText`

Read-only structured rich-text span viewer with styled runs, selection, plain-text copy, and focusable link spans.

- **ID**: `LNV_WIDGET_RICH_TEXT` (`37`)
- **Base**: `Control` · **Registered by**: `LNV_WIDGETS_PRO`
- **Category**: `display` · **Content**: `none` · **Focusable**: `false` · **Stability**: `experimental` (since `0.5`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `selectable` | `LNV_PROP_SELECTABLE` | `Bool` | `true` | bindable | Allow text selection and Ctrl/Cmd+C plain-text copy. |
| `textAlign` | `LNV_PROP_TEXT_ALIGN` | `Enum` | `"start"` | bindable | Horizontal text alignment (matches LnvTextAlign: 0=start, 1=end, 2=left, 3=right, 4=center, 5=justify). |

## Events

| Name | Macro | Routing | Args | Description |
|---|---|---|---|---|
| `onSelectionChange` | `LNV_UI_EVENT_SELECTION_CHANGE` | `bubble` | — | Raised when text selection changes. |

## States

`hover`, `focused`, `focusVisible`, `disabled`
