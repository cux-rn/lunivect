# `PropertyGrid`

Grouped, searchable property inspector supporting metadata-driven UI node reflection and inline editing.

- **ID**: `LNV_WIDGET_PROPERTY_GRID` (`40`)
- **Base**: `Control` · **Registration group**: `LNV_WIDGETS_PRO`
- **Category**: `advanced` · **Content**: `none` · **Focusable**: `true` · **Stability**: `experimental` (since `0.5`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `filterText` | `LNV_PROP_FILTER_TEXT` | `String` | `""` | bindable | Case-insensitive substring filter applied to property and group names. |
| `showDescriptions` | `LNV_PROP_SHOW_DESCRIPTIONS` | `Bool` | `true` | bindable | Whether the bottom description pane is visible. |
| `nameColumnRatio` | `LNV_PROP_NAME_COLUMN_RATIO` | `Float` | `0.42` | bindable | Fraction of width allocated to the property name column. |
| `rowHeight` | `LNV_PROP_ROW_HEIGHT` | `Float` | `28.0` | bindable | Fixed property row height in DIP. |
| `scrollOffset` | `LNV_PROP_SCROLL_OFFSET` | `Point` | `[0.0, 0.0]` | bindable, animatable | Current scroll offset in DIP. |
| `scrollBarVisibility` | `LNV_PROP_SCROLL_BAR_VISIBILITY` | `Enum` | `"auto"` | bindable | Whether there is a scrollbar. auto: while there is something to scroll. |
| `scrollBarStyle` | `LNV_PROP_SCROLL_BAR_STYLE` | `Enum` | `"auto"` | bindable | classic: the scrollbar has its own room beside the content. overlay: it lies over the content, shows while the pointer moves over the widget or the content scrolls, and then fades. auto: classic in ListView, TreeView and TableView, overlay in the others. |
| `contentInsets` | `LNV_PROP_CONTENT_INSETS` | `Thickness` | `0` | bindable, animatable | Room around the content in DIP, for something that floats over the widget, such as a translucent toolbar. The content is drawn there as well, and can be scrolled out of it to both ends; moving with the keyboard and scrolling to an item keep out of it, and the scrollbars end where it begins. In TableView the top one is below the header, in PropertyGrid the bottom one is above the descriptions. Left and right are not swapped from right to left, as with padding. |
| `smoothScroll` | `LNV_PROP_SMOOTH_SCROLL` | `Bool` | `false` | bindable | Whether the notches of a mouse wheel move the content smoothly instead of in steps. The built-in themes turn it on. Has no effect while the system asks for reduced motion. |

## Events

| Name | Macro | Routing | Args | Description |
|---|---|---|---|---|
| `onPropertyChange` | `LNV_UI_EVENT_PROPERTY_CHANGE` | `bubble` | — | Raised when a property value is edited through the PropertyGrid. |

## States

`hover`, `focused`, `focusVisible`, `disabled`
