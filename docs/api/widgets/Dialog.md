# `Dialog`

Modal or modeless overlay dialog with themed backdrop scrim, title bar, close button, and focus trap.

- **ID**: `LNV_WIDGET_DIALOG` (`27`)
- **Base**: `Control` · **Registration group**: `LNV_WIDGETS_EXTENDED`
- **Category**: `container` · **Content**: `single` · **Focusable**: `true` · **Stability**: `stable` (since `0.2`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `title` | `LNV_PROP_TITLE` | `String` | `""` | bindable | Dialog header title; header is hidden when title is empty and showCloseButton is false. |
| `modal` | `LNV_PROP_MODAL` | `Bool` | `true` | — | When true, blocks lower input (LNV_POPUP_MODAL) and draws the theme color.scrim backdrop (LNV_POPUP_SCRIM). |
| `dismissible` | `LNV_PROP_DISMISSIBLE` | `Bool` | `true` | — | When true, allows closing via Escape or clicking the backdrop (LNV_POPUP_LIGHT_DISMISS). |
| `showCloseButton` | `LNV_PROP_SHOW_CLOSE_BUTTON` | `Bool` | `true` | bindable | Displays a close button in the top-trailing corner of the dialog title bar. |

## Events

| Name | Macro | Routing | Args | Description |
|---|---|---|---|---|
| `onClose` | `LNV_UI_EVENT_CLOSE` | `direct` | `LnvDialogCloseEventArgs` | Raised when the dialog closes programmatically or via Escape/backdrop/close button. |

## States

`hover`, `focused`, `focusVisible`, `disabled`
