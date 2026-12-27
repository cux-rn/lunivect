# `Button`

Clickable push button supporting text, optional centered child content, and command binding.

- **ID**: `LNV_WIDGET_BUTTON` (`4`)
- **Base**: `Control` · **Registered by**: `LNV_WIDGETS_BASIC`
- **Category**: `basic` · **Content**: `single` · **Focusable**: `true` · **Stability**: `stable` (since `0.1`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `text` | `LNV_PROP_TEXT` | `String` | `""` | bindable | Button label text when no explicit child content is set. |
| `command` | `LNV_PROP_COMMAND` | `CommandRef` | `null` | bindable | Command invoked when the button is clicked. |
| `variant` | `LNV_PROP_VARIANT` | `Enum` | `"secondary"` | bindable | Visual style variant. Mapped by Button to a matching style class (default 'secondary' adds no class); applications should not manually remove variant classes. |

## Events

| Name | Macro | Routing | Args | Description |
|---|---|---|---|---|
| `onClick` | `LNV_UI_EVENT_CLICK` | `bubble` | `LnvClickEventArgs` | Raised when the button is activated by pointer or keyboard. |

## States

`hover`, `pressed`, `focused`, `focusVisible`, `disabled`
