# `TreeView`

Virtualized hierarchical tree view supporting 100k+ nodes, incremental expand/collapse, and cycle protection.

- **ID**: `LNV_WIDGET_TREE_VIEW` (`39`)
- **Base**: `Control` · **Registered by**: `LNV_WIDGETS_PRO`
- **Category**: `advanced` · **Content**: `none` · **Focusable**: `true` · **Stability**: `experimental` (since `0.5`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `itemExtent` | `LNV_PROP_ITEM_EXTENT` | `Float` | `28.0` | bindable | Fixed row height in DIP (aligned with ListView min; values below 8.0 are clamped to 8.0 at runtime). |
| `indent` | `LNV_PROP_INDENT` | `Float` | `18.0` | bindable | Horizontal indentation per tree depth level in DIP. |
| `selectionMode` | `LNV_PROP_SELECTION_MODE` | `Enum` | `"single"` | bindable | Tree item selection policy. |
| `scrollOffset` | `LNV_PROP_SCROLL_OFFSET` | `Point` | `[0.0, 0.0]` | bindable, animatable | Current scroll offset in DIP. |
| `scrollBarVisibility` | `LNV_PROP_SCROLL_BAR_VISIBILITY` | `Enum` | `"auto"` | bindable | Whether there is a scrollbar. auto: while there is something to scroll. |
| `scrollBarStyle` | `LNV_PROP_SCROLL_BAR_STYLE` | `Enum` | `"auto"` | bindable | classic: the scrollbar has its own room beside the content. overlay: it lies over the content, shows while the pointer moves over the widget or the content scrolls, and then fades. auto: classic in ListView, TreeView and TableView, overlay in the others. |
| `contentInsets` | `LNV_PROP_CONTENT_INSETS` | `Thickness` | `0` | bindable, animatable | Room around the content in DIP, for something that floats over the widget, such as a translucent toolbar. The content is drawn there as well, and can be scrolled out of it to both ends; moving with the keyboard and scrolling to an item keep out of it, and the scrollbars end where it begins. In TableView the top one is below the header, in PropertyGrid the bottom one is above the descriptions. Left and right are not swapped from right to left, as with padding. |
| `smoothScroll` | `LNV_PROP_SMOOTH_SCROLL` | `Bool` | `false` | bindable | Whether the notches of a mouse wheel move the content smoothly instead of in steps. The built-in themes turn it on. Has no effect while the system asks for reduced motion. |
| `canReorder` | `LNV_PROP_CAN_REORDER` | `Bool` | `false` | bindable | Whether the user can move nodes, with everything below them, to another place in this tree: by dragging, with Alt and the arrow keys (up and down among its siblings, right into the node before it, left out of its parent), and with a screen reader. The tree only asks: it gets onDrop with the nodes in `items->ids` and the place as `parent` and `index`, and the application moves them in its model. It never asks to put a node into itself. Needs lnv_app_enable_drag_drop or lnv_ui_enable_drag_drop. dropTypes and dropActions do not matter for this. Experimental. |
| `dropPlaces` | `LNV_PROP_DROP_PLACES` | `Enum` | `"both"` | bindable | Where something can be dropped: between nodes (before), on them (on), or both; then the first and the last quarter of a row are between. Below the last child of a node, the pointer further left means further out. LnvDropEventArgs.place tells. Experimental. |
| `edgeFade` | `LNV_PROP_EDGE_FADE` | `Float` | `0.0` | bindable, animatable | Width in DIP of the linear opacity fade at each edge where more content can be scrolled into view. 0 disables the fade; at a scroll end or while overscrolled on that side the width is 0. Only content fades; backgrounds, borders, focus rings, scrollbars, and TableView headers do not. |

## Events

| Name | Macro | Routing | Args | Description |
|---|---|---|---|---|
| `onSelectionChange` | `LNV_UI_EVENT_SELECTION_CHANGE` | `bubble` | `LnvListSelectionEventArgs` | Raised when the selected tree item set changes. `primary_index` is the flattened visible row index (`LNV_LIST_NO_INDEX` when empty or not visible). |
| `onItemActivate` | `LNV_UI_EVENT_ITEM_ACTIVATE` | `bubble` | `LnvListItemEventArgs` | Raised when a tree item is activated by Enter. `index` is the flattened visible row index and `key` is `node_id`. |
| `onScroll` | `LNV_UI_EVENT_SCROLL` | `bubble` | `LnvScrollEventArgs` | Raised when scrollOffset changes via wheel, keyboard, scrollbar drag, or scroll functions (not direct property writes). |

## States

`hover`, `focused`, `focusVisible`, `disabled`
