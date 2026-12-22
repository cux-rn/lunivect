# `SplitView`

Multi-pane split container with draggable splitters, Length min/max bounds, collapse, and RTL support.

- **ID**: `LNV_WIDGET_SPLIT_VIEW` (`26`)
- **Base**: `Control` · **Registration group**: `LNV_WIDGETS_EXTENDED`
- **Category**: `layout` · **Content**: `multiple` · **Focusable**: `true` · **Stability**: `stable` (since `0.2`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `orientation` | `LNV_PROP_ORIENTATION` | `Enum` | `"horizontal"` | bindable | Pane layout direction (horizontal = left-to-right, vertical = top-to-bottom). |
| `splitterThickness` | `LNV_PROP_SPLITTER_THICKNESS` | `Float` | `4.0` | bindable | Visual and layout thickness of each splitter bar in DIP. |
| `splitterHitThickness` | `LNV_PROP_SPLITTER_HIT_THICKNESS` | `Float` | `8.0` | bindable | Pointer hit-test thickness centered on each splitter in DIP. |
| `liveResize` | `LNV_PROP_LIVE_RESIZE` | `Bool` | `true` | bindable | When true, panes relayout during drag; when false, shows a preview bar until release. |
| `SplitView.size` | `LNV_PROP_SPLIT_VIEW_SIZE` | `Length` | `"fill"` | attached, bindable | Attached initial or current pane size along the split axis. |
| `SplitView.minSize` | `LNV_PROP_SPLIT_VIEW_MIN_SIZE` | `Length` | `48` | attached, bindable | Attached minimum pane size (dp, px, %, em). |
| `SplitView.maxSize` | `LNV_PROP_SPLIT_VIEW_MAX_SIZE` | `Length` | `"auto"` | attached, bindable | Attached maximum pane size (auto = unconstrained; dp, px, %, em). |
| `SplitView.collapsible` | `LNV_PROP_SPLIT_VIEW_COLLAPSIBLE` | `Bool` | `false` | attached, bindable | Attached flag enabling collapse when dragged below half minSize or on splitter double-click. |
| `SplitView.collapsed` | `LNV_PROP_SPLIT_VIEW_COLLAPSED` | `Bool` | `false` | attached, bindable | Attached collapsed state; collapsed panes occupy 0 DIP and are hidden. |

## Events

| Name | Macro | Routing | Args | Description |
|---|---|---|---|---|
| `onResize` | `LNV_UI_EVENT_RESIZE` | `bubble` | `LnvSplitResizeEventArgs` | Raised when a splitter drag, keyboard adjustment, or double-click collapse/reset changes adjacent pane sizes. |

## States

`hover`, `focused`, `focusVisible`, `disabled`
