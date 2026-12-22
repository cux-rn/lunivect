# `Dock`

Edge-docking layout container arranging children against left, top, right, bottom, or remaining fill area.

- **ID**: `LNV_WIDGET_DOCK` (`8`)
- **Base**: `Control` · **Registration group**: `LNV_WIDGETS_LAYOUT`
- **Category**: `layout` · **Content**: `multiple` · **Focusable**: `false` · **Stability**: `stable` (since `0.1`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `lastChildFill` | `LNV_PROP_LAST_CHILD_FILL` | `Bool` | `true` | bindable | Whether the final child automatically fills the remaining space. |
| `Dock.side` | `LNV_PROP_DOCK_SIDE` | `Enum` | `"left"` | attached, bindable | Attached edge to dock the child against. |
