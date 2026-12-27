# `TableView`

Virtualized multi-column data table supporting 1M+ rows, sticky headers, and non-blocking background column sorting.

- **ID**: `LNV_WIDGET_TABLE_VIEW` (`38`)
- **Base**: `Control` · **Registered by**: `LNV_WIDGETS_PRO`
- **Category**: `advanced` · **Content**: `none` · **Focusable**: `true` · **Stability**: `experimental` (since `0.5`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `rowHeight` | `LNV_PROP_ROW_HEIGHT` | `Float` | `28.0` | bindable | Fixed data row height in DIP. |
| `headerHeight` | `LNV_PROP_HEADER_HEIGHT` | `Float` | `30.0` | bindable | Header row height in DIP. |
| `showHeader` | `LNV_PROP_SHOW_HEADER` | `Bool` | `true` | bindable | Whether the sticky column header row is visible. |
| `selectionMode` | `LNV_PROP_SELECTION_MODE` | `Enum` | `"single"` | bindable | Row selection policy. |
| `scrollOffset` | `LNV_PROP_SCROLL_OFFSET` | `Point` | `[0.0, 0.0]` | bindable, animatable | Current scroll offset in DIP. |
| `scrollBarVisibility` | `LNV_PROP_SCROLL_BAR_VISIBILITY` | `Enum` | `"auto"` | bindable | Whether there is a scrollbar. auto: while there is something to scroll. |
| `scrollBarStyle` | `LNV_PROP_SCROLL_BAR_STYLE` | `Enum` | `"auto"` | bindable | classic: the scrollbar has its own room beside the content. overlay: it lies over the content, shows while the pointer moves over the widget or the content scrolls, and then fades. auto: classic in ListView, TreeView and TableView, overlay in the others. |
| `contentInsets` | `LNV_PROP_CONTENT_INSETS` | `Thickness` | `0` | bindable, animatable | Room around the content in DIP, for something that floats over the widget, such as a translucent toolbar. The content is drawn there as well, and can be scrolled out of it to both ends; moving with the keyboard and scrolling to an item keep out of it, and the scrollbars end where it begins. In TableView the top one is below the header, in PropertyGrid the bottom one is above the descriptions. Left and right are not swapped from right to left, as with padding. |
| `smoothScroll` | `LNV_PROP_SMOOTH_SCROLL` | `Bool` | `false` | bindable | Whether the notches of a mouse wheel move the content smoothly instead of in steps. The built-in themes turn it on. Has no effect while the system asks for reduced motion. |
| `canReorder` | `LNV_PROP_CAN_REORDER` | `Bool` | `false` | bindable | Whether the user can move rows to another place in this table: by dragging, with Alt and the arrow keys, and with a screen reader. The table only asks: it gets onDrop with its own rows in `items`, and the application moves them in its model, for example with lnv_list_move_items. Needs lnv_app_enable_drag_drop or lnv_ui_enable_drag_drop. dropTypes and dropActions do not matter for this. Experimental. |
| `dropPlaces` | `LNV_PROP_DROP_PLACES` | `Enum` | `"before"` | bindable | Where something can be dropped: between rows (before), on them (on), or both; then the first and the last quarter of a row are between. LnvDropEventArgs.place tells. Experimental. |
| `edgeFade` | `LNV_PROP_EDGE_FADE` | `Float` | `0.0` | bindable, animatable | Width in DIP of the linear opacity fade at each edge where more content can be scrolled into view. 0 disables the fade; at a scroll end or while overscrolled on that side the width is 0. Only content fades; backgrounds, borders, focus rings, scrollbars, and TableView headers do not. |

## Events

| Name | Macro | Routing | Args | Description |
|---|---|---|---|---|
| `onSelectionChange` | `LNV_UI_EVENT_SELECTION_CHANGE` | `bubble` | `LnvListSelectionEventArgs` | Raised when the selected row set changes. |
| `onItemActivate` | `LNV_UI_EVENT_ITEM_ACTIVATE` | `bubble` | `LnvListItemEventArgs` | Raised when a row is activated by Enter. |
| `onScroll` | `LNV_UI_EVENT_SCROLL` | `bubble` | `LnvScrollEventArgs` | Raised when scrollOffset changes via wheel, keyboard, scrollbar drag, or scroll functions (not direct property writes). |
| `onSortRequest` | `LNV_UI_EVENT_SORT_REQUEST` | `bubble` | `LnvTableSortRequestArgs` | Raised when a sortable column header is clicked or sort is requested; sorting runs off the UI thread. |
| `onColumnStateChange` | `LNV_UI_EVENT_COLUMN_STATE_CHANGE` | `bubble` | — | Raised after user changes column order, width, or visibility. |

## States

`hover`, `focused`, `focusVisible`, `disabled`
