# `MenuItem`

Interactive menu entry supporting icon, command sync, shortcut text, checkable toggle, and cascading submenu.

- **ID**: `LNV_WIDGET_MENU_ITEM` (`29`)
- **Base**: `Control` · **Registered by**: `LNV_WIDGETS_EXTENDED`
- **Category**: `basic` · **Content**: `none` · **Focusable**: `true` · **Stability**: `stable` (since `0.2`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `text` | `LNV_PROP_TEXT` | `String` | `""` | bindable | Display label; falls back to bound command label when empty. `&` marks the letter that picks the item while the menu is open; write `&&` for an ordinary `&`, as in the name of a file. |
| `iconName` | `LNV_PROP_ICON_NAME` | `String` | `""` | bindable | Optional leading icon glyph name. |
| `command` | `LNV_PROP_COMMAND` | `CommandRef` | `null` | bindable | Bound LnvCommand syncing enabled state, fallback label, and shortcut text automatically (no need to also set `shortcutText`). |
| `shortcutText` | `LNV_PROP_SHORTCUT_TEXT` | `String` | `""` | bindable | Manual shortcut hint text displayed when no command is bound. |
| `checkable` | `LNV_PROP_CHECKABLE` | `Bool` | `false` | bindable | When true, activating the item toggles its checked state. |
| `checked` | `LNV_PROP_CHECKED` | `Bool` | `false` | bindable | Checked state for checkable menu items. |
| `submenu` | `LNV_PROP_SUBMENU` | `NodeRef` | `null` | — | Non-owning NodeRef to a detached child Menu opened on hover or activation; destroying the parent Menu or MenuItem does not destroy the submenu node. |

## Events

| Name | Macro | Routing | Args | Description |
|---|---|---|---|---|
| `onClick` | `LNV_UI_EVENT_CLICK` | `bubble` | `LnvClickEventArgs` | Raised when a non-submenu MenuItem is activated by pointer or keyboard. |

## States

`hover`, `pressed`, `focused`, `focusVisible`, `selected`, `checked`, `disabled`
