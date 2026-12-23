# `ListView`

Virtualized scrollable list supporting fixed and variable item extents, view-type recycling, and range selection.

- **ID**: `LNV_WIDGET_LIST_VIEW` (`25`)
- **Base**: `Control` · **Registration group**: `LNV_WIDGETS_EXTENDED`
- **Category**: `advanced` · **Content**: `none` · **Focusable**: `true` · **Stability**: `stable` (since `0.2`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `orientation` | `LNV_PROP_ORIENTATION` | `Enum` | `"vertical"` | bindable | Primary scroll and item layout axis. |
| `itemExtent` | `LNV_PROP_ITEM_EXTENT` | `Float` | `0.0` | bindable | Fixed item extent in DIP (> 0 enables O(1) path; 0 uses variable-extent Fenwick tree). |
| `estimatedItemExtent` | `LNV_PROP_ESTIMATED_ITEM_EXTENT` | `Float` | `32.0` | bindable | Estimated item extent in DIP for unmeasured rows in variable-extent mode. |
| `overscan` | `LNV_PROP_OVERSCAN` | `Float` | `0.0` | bindable | Extra offscreen buffer in DIP on each side (0 = auto 1x viewport extent). |
| `gap` | `LNV_PROP_GAP` | `Float` | `0.0` | bindable | Spacing between consecutive items in DIP. |
| `selectionMode` | `LNV_PROP_SELECTION_MODE` | `Enum` | `"single"` | bindable | Item selection policy. On RESET with index_of_key, key-remapping preserves up to 4096 selected rows; larger selections degrade to preserving only the primary row (KI-049). |
| `scrollOffset` | `LNV_PROP_SCROLL_OFFSET` | `Point` | `[0.0, 0.0]` | bindable, animatable | Current scroll offset in DIP (active axis is y for vertical, x for horizontal). |
| `scrollBarVisibility` | `LNV_PROP_SCROLL_BAR_VISIBILITY` | `Enum` | `"auto"` | bindable | Whether there is a scrollbar. auto: while there is something to scroll. |
| `scrollBarStyle` | `LNV_PROP_SCROLL_BAR_STYLE` | `Enum` | `"auto"` | bindable | classic: the scrollbar has its own room beside the content. overlay: it lies over the content, shows while the pointer moves over the widget or the content scrolls, and then fades. auto: classic in ListView, TreeView and TableView, overlay in the others. |
| `contentInsets` | `LNV_PROP_CONTENT_INSETS` | `Thickness` | `0` | bindable, animatable | Room around the content in DIP, for something that floats over the widget, such as a translucent toolbar. The content is drawn there as well, and can be scrolled out of it to both ends; moving with the keyboard and scrolling to an item keep out of it, and the scrollbars end where it begins. In TableView the top one is below the header, in PropertyGrid the bottom one is above the descriptions. Left and right are not swapped from right to left, as with padding. |
| `smoothScroll` | `LNV_PROP_SMOOTH_SCROLL` | `Bool` | `false` | bindable | Whether the notches of a mouse wheel move the content smoothly instead of in steps. The built-in themes turn it on. Has no effect while the system asks for reduced motion. |

## Events

| Name | Macro | Routing | Args | Description |
|---|---|---|---|---|
| `onSelectionChange` | `LNV_UI_EVENT_SELECTION_CHANGE` | `bubble` | `LnvListSelectionEventArgs` | Raised when the selected index set changes. |
| `onItemActivate` | `LNV_UI_EVENT_ITEM_ACTIVATE` | `bubble` | `LnvListItemEventArgs` | Raised when an item is activated by double-click or Enter. |
| `onScroll` | `LNV_UI_EVENT_SCROLL` | `bubble` | `LnvScrollEventArgs` | Raised when scrollOffset changes. |

## States

`hover`, `focused`, `focusVisible`, `disabled`
