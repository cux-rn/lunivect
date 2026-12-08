# `ScrollView`

Scrollable viewport container clipping a single content child with configurable horizontal and vertical scrollbars.

- **ID**: `LNV_WIDGET_SCROLL_VIEW` (`17`)
- **Base**: `Control`
- **Category**: `layout` · **Content**: `single` · **Focusable**: `false` · **Stability**: `experimental` (since `0.1`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `scrollX` | `LNV_PROP_SCROLL_X` | `Enum` | `"none"` | bindable | Horizontal scrolling policy. |
| `scrollY` | `LNV_PROP_SCROLL_Y` | `Enum` | `"auto"` | bindable | Vertical scrolling policy. |
| `scrollOffset` | `LNV_PROP_SCROLL_OFFSET` | `Point` | `[0.0, 0.0]` | bindable, animatable | Current scroll offset in DIP. |

## Events

| Name | Macro | Routing | Description |
|---|---|---|---|
| `onScroll` | `LNV_UI_EVENT_SCROLL` | `bubble` | Raised when scrollOffset changes. |
