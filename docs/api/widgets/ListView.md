# `ListView`

Virtualized scrollable list supporting fixed and variable item extents, view-type recycling, and range selection.

- **ID**: `LNV_WIDGET_LIST_VIEW` (`25`)
- **Base**: `Control` · **Registered by**: `LNV_WIDGETS_EXTENDED`
- **Category**: `advanced` · **Content**: `none` · **Focusable**: `true` · **Stability**: `stable` (since `0.2`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `orientation` | `LNV_PROP_ORIENTATION` | `Enum` | `"vertical"` | bindable | Primary scroll and item layout axis. |
| `itemExtent` | `LNV_PROP_ITEM_EXTENT` | `Float` | `0.0` | bindable | Fixed item extent in DIP (> 0 enables O(1) path; 0 uses variable-extent Fenwick tree). With minTileExtent, what a tile has in addition to its width times tileAspect, such as room for two lines of text. |
| `estimatedItemExtent` | `LNV_PROP_ESTIMATED_ITEM_EXTENT` | `Float` | `32.0` | bindable | Estimated item extent in DIP for unmeasured rows in variable-extent mode. |
| `overscan` | `LNV_PROP_OVERSCAN` | `Float` | `0.0` | bindable | Extra offscreen buffer in DIP on each side (0 = auto 1x viewport extent). |
| `gap` | `LNV_PROP_GAP` | `Float` | `0.0` | bindable | Spacing between consecutive items in DIP; with minTileExtent, between consecutive rows. |
| `minTileExtent` | `LNV_PROP_MIN_TILE_EXTENT` | `Float` | `0.0` | bindable | Above 0, the list is a grid: as many tiles in each row as fit if none is narrower than this (in DIP), and at least one. They share the width equally, so they are up to almost twice as wide. Left and right move by one item, up and down by one row; everything else is as in a list, and the delegate and the model need not know. In a horizontal list the rows are columns, and this is the least height of a tile. At 0, crossGap and tileAspect have no effect. |
| `crossGap` | `LNV_PROP_CROSS_GAP` | `Float` | `0.0` | bindable | Spacing between the tiles of a row in DIP. Only with minTileExtent. |
| `tileAspect` | `LNV_PROP_TILE_ASPECT` | `Float` | `0.0` | bindable | Height of a tile as a multiple of its width, 1 for a square cover; itemExtent is added to it. If both are 0, the tiles are measured, and those of a row become as high as the highest of them, which costs memory for each row. Only with minTileExtent. |
| `selectionMode` | `LNV_PROP_SELECTION_MODE` | `Enum` | `"single"` | bindable | Item selection policy. On RESET with index_of_key, key-remapping preserves up to 4096 selected rows; larger selections degrade to preserving only the primary row (KI-049). |
| `scrollOffset` | `LNV_PROP_SCROLL_OFFSET` | `Point` | `[0.0, 0.0]` | bindable, animatable | Current scroll offset in DIP (active axis is y for vertical, x for horizontal). |
| `scrollBarVisibility` | `LNV_PROP_SCROLL_BAR_VISIBILITY` | `Enum` | `"auto"` | bindable | Whether there is a scrollbar. auto: while there is something to scroll. |
| `scrollBarStyle` | `LNV_PROP_SCROLL_BAR_STYLE` | `Enum` | `"auto"` | bindable | classic: the scrollbar has its own room beside the content. overlay: it lies over the content, shows while the pointer moves over the widget or the content scrolls, and then fades. auto: classic in ListView, TreeView and TableView, overlay in the others. |
| `contentInsets` | `LNV_PROP_CONTENT_INSETS` | `Thickness` | `0` | bindable, animatable | Room around the content in DIP, for something that floats over the widget, such as a translucent toolbar. The content is drawn there as well, and can be scrolled out of it to both ends; moving with the keyboard and scrolling to an item keep out of it, and the scrollbars end where it begins. In TableView the top one is below the header, in PropertyGrid the bottom one is above the descriptions. Left and right are not swapped from right to left, as with padding. |
| `smoothScroll` | `LNV_PROP_SMOOTH_SCROLL` | `Bool` | `false` | bindable | Whether the notches of a mouse wheel move the content smoothly instead of in steps. The built-in themes turn it on. Has no effect while the system asks for reduced motion. |
| `canReorder` | `LNV_PROP_CAN_REORDER` | `Bool` | `false` | bindable | Whether the user can move rows to another place in this list: by dragging, with Alt and the arrow keys, and with a screen reader. The list only asks: it gets onDrop with its own rows in `items`, and the application moves them in its model, for example with lnv_list_move_items. Needs lnv_app_enable_drag_drop or lnv_ui_enable_drag_drop. dropTypes and dropActions do not matter for this. Experimental. |
| `dropPlaces` | `LNV_PROP_DROP_PLACES` | `Enum` | `"before"` | bindable | Where something can be dropped: between rows (before), on them (on), or both; then the first and the last quarter of a row are between. LnvDropEventArgs.place tells. Experimental. |
| `edgeFade` | `LNV_PROP_EDGE_FADE` | `Float` | `0.0` | bindable, animatable | Width in DIP of the linear opacity fade at each edge where more content can be scrolled into view. 0 disables the fade; at a scroll end or while overscrolled on that side the width is 0. Only content fades; backgrounds, borders, focus rings, scrollbars, and TableView headers do not. |

## Events

| Name | Macro | Routing | Args | Description |
|---|---|---|---|---|
| `onSelectionChange` | `LNV_UI_EVENT_SELECTION_CHANGE` | `bubble` | `LnvListSelectionEventArgs` | Raised when the selected index set changes. |
| `onItemActivate` | `LNV_UI_EVENT_ITEM_ACTIVATE` | `bubble` | `LnvListItemEventArgs` | Raised when an item is activated by double-click or Enter. |
| `onScroll` | `LNV_UI_EVENT_SCROLL` | `bubble` | `LnvScrollEventArgs` | Raised when scrollOffset changes. |

## States

`hover`, `focused`, `focusVisible`, `disabled`
