# `TreeView`

Virtualized hierarchical tree view supporting 100k+ nodes, incremental expand/collapse, and cycle protection.

- **ID**: `LNV_WIDGET_TREE_VIEW` (`39`)
- **Base**: `Control`
- **Category**: `advanced` · **Content**: `none` · **Focusable**: `true` · **Stability**: `experimental` (since `0.5`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `itemExtent` | `LNV_PROP_ITEM_EXTENT` | `Float` | `28.0` | bindable | Fixed row height in DIP (aligned with ListView min; values below 8.0 are clamped to 8.0 at runtime). |
| `indent` | `LNV_PROP_INDENT` | `Float` | `18.0` | bindable | Horizontal indentation per tree depth level in DIP. |
| `selectionMode` | `LNV_PROP_SELECTION_MODE` | `Enum` | `"single"` | bindable | Tree item selection policy. |
| `scrollOffset` | `LNV_PROP_SCROLL_OFFSET` | `Point` | `[0.0, 0.0]` | bindable, animatable | Current scroll offset in DIP. |
| `scrollBarVisibility` | `LNV_PROP_SCROLL_BAR_VISIBILITY` | `Enum` | `"auto"` | bindable | Main-axis scrollbar display policy. |

## Events

| Name | Macro | Routing | Description |
|---|---|---|---|
| `onSelectionChange` | `LNV_UI_EVENT_SELECTION_CHANGE` | `bubble` | Raised when the selected tree item set changes. |
| `onItemActivate` | `LNV_UI_EVENT_ITEM_ACTIVATE` | `bubble` | Raised when a tree item is activated by double-click or Enter. |
| `onScroll` | `LNV_UI_EVENT_SCROLL` | `bubble` | Raised when scrollOffset changes. |

## States

`hover`, `focused`, `focusVisible`, `disabled`
