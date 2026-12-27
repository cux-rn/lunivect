# `ScrollView`

Scrollable viewport container clipping a single content child with configurable horizontal and vertical scrollbars.

- **ID**: `LNV_WIDGET_SCROLL_VIEW` (`17`)
- **Base**: `Control` · **Registered by**: `LNV_WIDGETS_LAYOUT`
- **Category**: `layout` · **Content**: `single` · **Focusable**: `false` · **Stability**: `stable` (since `0.1`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `scrollX` | `LNV_PROP_SCROLL_X` | `Enum` | `"none"` | bindable | Horizontal scrolling policy. |
| `scrollY` | `LNV_PROP_SCROLL_Y` | `Enum` | `"auto"` | bindable | Vertical scrolling policy. |
| `scrollOffset` | `LNV_PROP_SCROLL_OFFSET` | `Point` | `[0.0, 0.0]` | bindable, animatable | Current scroll offset in DIP. |
| `scrollBarStyle` | `LNV_PROP_SCROLL_BAR_STYLE` | `Enum` | `"auto"` | bindable | classic: the scrollbar has its own room beside the content. overlay: it lies over the content, shows while the pointer moves over the widget or the content scrolls, and then fades. auto: classic in ListView, TreeView and TableView, overlay in the others. |
| `contentInsets` | `LNV_PROP_CONTENT_INSETS` | `Thickness` | `0` | bindable, animatable | Room around the content in DIP, for something that floats over the widget, such as a translucent toolbar. The content is drawn there as well, and can be scrolled out of it to both ends; moving with the keyboard and scrolling to an item keep out of it, and the scrollbars end where it begins. In TableView the top one is below the header, in PropertyGrid the bottom one is above the descriptions. Left and right are not swapped from right to left, as with padding. |
| `smoothScroll` | `LNV_PROP_SMOOTH_SCROLL` | `Bool` | `false` | bindable | Whether the notches of a mouse wheel move the content smoothly instead of in steps. The built-in themes turn it on. Has no effect while the system asks for reduced motion. |
| `edgeFade` | `LNV_PROP_EDGE_FADE` | `Float` | `0.0` | bindable, animatable | Width in DIP of the linear opacity fade at each edge where more content can be scrolled into view. 0 disables the fade; at a scroll end or while overscrolled on that side the width is 0. Only content fades; backgrounds, borders, focus rings, scrollbars, and TableView headers do not. |

## Events

| Name | Macro | Routing | Args | Description |
|---|---|---|---|---|
| `onScroll` | `LNV_UI_EVENT_SCROLL` | `bubble` | `LnvScrollEventArgs` | Raised when scrollOffset changes via wheel or lnv_scroll_view_scroll_to (not direct property writes). |
