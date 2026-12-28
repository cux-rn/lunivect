# `ScrollArea`

Abstract base of custom widgets that scroll what they draw, in the same way as the built-in ones.

- **ID**: `LNV_WIDGET_SCROLL_AREA` (`51`)
- **Base**: `Control` · **Registered by**: `lnv_ui_register_widget_scroll_area`
- **Category**: `layout` · **Content**: `none` · **Focusable**: `false` · **Stability**: `experimental` (since `0.1`)

The widget says how large its content is and asks where it is when it draws. Register it with lnv_ui_register_widget_scroll_area, then a class with this base. The functions are in ui_custom.h.

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `scrollBarStyle` | `LNV_PROP_SCROLL_BAR_STYLE` | `Enum` | `"auto"` | bindable | classic: the scrollbar has its own room beside the content. overlay: it lies over the content, shows while the pointer moves over the widget or the content scrolls, and then fades. auto: classic in ListView, TreeView and TableView, overlay in the others. |
| `scrollBarVisibility` | `LNV_PROP_SCROLL_BAR_VISIBILITY` | `Enum` | `"auto"` | bindable | Whether there is a scrollbar. auto: while there is something to scroll. |
| `contentInsets` | `LNV_PROP_CONTENT_INSETS` | `Thickness` | `0` | bindable, animatable | Room around the content in DIP, for something that floats over the widget, such as a translucent toolbar. The content is drawn there as well, and can be scrolled out of it to both ends; moving with the keyboard and scrolling to an item keep out of it, and the scrollbars end where it begins. In TableView the top one is below the header, in PropertyGrid the bottom one is above the descriptions. Left and right are not swapped from right to left, as with padding. |
| `smoothScroll` | `LNV_PROP_SMOOTH_SCROLL` | `Bool` | `false` | bindable | Whether the notches of a mouse wheel move the content smoothly instead of in steps. The built-in themes turn it on. Has no effect while the system asks for reduced motion. |
| `edgeFade` | `LNV_PROP_EDGE_FADE` | `Float` | `0.0` | bindable, animatable | Width in DIP of the linear opacity fade at each edge where more content can be scrolled into view. 0 disables the fade; at a scroll end or while overscrolled on that side the width is 0. Only content fades; backgrounds, borders, focus rings, scrollbars, and TableView headers do not. |

## Events

| Name | Macro | Routing | Args | Description |
|---|---|---|---|---|
| `onScroll` | `LNV_UI_EVENT_SCROLL` | `bubble` | `LnvScrollEventArgs` | Raised when the content has moved. The numbers are floats; lnv_scroll_area_state has the exact position. |
