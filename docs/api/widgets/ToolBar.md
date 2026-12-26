# `ToolBar`

Command-bound toolbar with four display modes, custom items, roving keyboard focus, RTL mirroring, and overflow menu.

- **ID**: `LNV_WIDGET_TOOL_BAR` (`43`)
- **Base**: `Control` · **Registered by**: `LNV_WIDGETS_PRO`
- **Category**: `container` · **Content**: `multiple` · **Focusable**: `true` · **Stability**: `experimental` (since `0.5`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `orientation` | `LNV_PROP_ORIENTATION` | `Enum` | `"horizontal"` | bindable | Toolbar layout axis (horizontal or vertical). |
| `displayMode` | `LNV_PROP_DISPLAY_MODE` | `Enum` | `"iconOnly"` | bindable | How command items display icon and label text. |
| `iconSize` | `LNV_PROP_ICON_SIZE` | `Float` | `16.0` | bindable | Icon edge size in DIP (clamped to [12, 48]). |
| `overflowEnabled` | `LNV_PROP_OVERFLOW_ENABLED` | `Bool` | `true` | bindable | Move items that do not fit into an overflow menu button. |

## States

`hover`, `pressed`, `focused`, `focusVisible`, `disabled`
