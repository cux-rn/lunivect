# `Node`

Abstract base class of every UI node, providing layout, visibility, transform, input, and chrome properties.

- **ID**: `LNV_WIDGET_NODE` (`1`)
- **Base**: — · **Registered by**: —
- **Category**: `layout` · **Content**: `none` · **Focusable**: `false` · **Stability**: `stable` (since `0.1`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `width` | `LNV_PROP_WIDTH` | `Length` | `"auto"` | bindable, animatable | Preferred width. |
| `height` | `LNV_PROP_HEIGHT` | `Length` | `"auto"` | bindable, animatable | Preferred height. |
| `minWidth` | `LNV_PROP_MIN_WIDTH` | `Length` | `0` | bindable, animatable | Minimum width (dp, px, %, em). |
| `minHeight` | `LNV_PROP_MIN_HEIGHT` | `Length` | `0` | bindable, animatable | Minimum height (dp, px, %, em). |
| `maxWidth` | `LNV_PROP_MAX_WIDTH` | `Length` | `"auto"` | bindable, animatable | Maximum width (auto = unconstrained). |
| `maxHeight` | `LNV_PROP_MAX_HEIGHT` | `Length` | `"auto"` | bindable, animatable | Maximum height (auto = unconstrained). |
| `margin` | `LNV_PROP_MARGIN` | `Thickness` | `0` | bindable, animatable | Outer spacing around the node (DIP). |
| `hAlign` | `LNV_PROP_H_ALIGN` | `Enum` | `"stretch"` | bindable | Horizontal alignment inside the parent slot. |
| `vAlign` | `LNV_PROP_V_ALIGN` | `Enum` | `"stretch"` | bindable | Vertical alignment inside the parent slot. |
| `visibility` | `LNV_PROP_VISIBILITY` | `Enum` | `"visible"` | bindable | Visibility mode (hidden keeps space, collapsed removes space). |
| `direction` | `LNV_PROP_DIRECTION` | `Enum` | `"inherit"` | inherits, bindable | Layout and text flow direction. |
| `mirror` | `LNV_PROP_MIRROR` | `Bool` | `true` | bindable | Whether RTL direction mirrors this subtree. |
| `clip` | `LNV_PROP_CLIP` | `Bool` | `false` | bindable | Clip children to the node border box. |
| `zIndex` | `LNV_PROP_Z_INDEX` | `Int32` | `0` | bindable | Sibling draw and hit-test order. |
| `opacity` | `LNV_PROP_OPACITY` | `Float` | `1.0` | bindable, animatable | Group opacity in [0, 1]. |
| `transform` | `LNV_PROP_TRANSFORM` | `Transform2D` | `[1.0, 0.0, 0.0, 1.0, 0.0, 0.0]` | bindable, animatable | Render and hit-test transform (does not affect layout). |
| `transformOrigin` | `LNV_PROP_TRANSFORM_ORIGIN` | `Point` | `[0.5, 0.5]` | bindable, animatable | Normalized origin (0..1) of the render transform. |
| `translateX` | `LNV_PROP_TRANSLATE_X` | `Float` | `0.0` | bindable, animatable | Drawn so many DIP further right, without a layout. The order is translateX and translateY, rotate, scale, transform; all of them about transformOrigin. Experimental. |
| `translateY` | `LNV_PROP_TRANSLATE_Y` | `Float` | `0.0` | bindable, animatable | Drawn so many DIP further down, without a layout. Experimental. |
| `rotate` | `LNV_PROP_ROTATE` | `Float` | `0.0` | bindable, animatable | Degrees, clockwise, about transformOrigin; more than 360 goes round more than once. Experimental. |
| `scale` | `LNV_PROP_SCALE` | `Float` | `1.0` | bindable, animatable | Drawn so many times as large about transformOrigin, without a layout. Experimental. |
| `filter` | `LNV_PROP_FILTER` | `Filters` | `[]` | animatable | Filters applied to this node and its children as one picture. Drawing further than 16 DIP outside of the visible border boxes is cut off. At most 6 of them take effect inside of each other; layers that the application has opened and round clips inside of each other count as well. Experimental. |
| `enabled` | `LNV_PROP_ENABLED` | `Bool` | `true` | bindable | When false, disables this subtree and sets LNV_STATE_DISABLED. |
| `hitTestVisible` | `LNV_PROP_HIT_TEST_VISIBLE` | `Bool` | `true` | bindable | Whether pointer hit testing considers this node. |
| `focusable` | `LNV_PROP_FOCUSABLE` | `Bool` | `false` | bindable | Whether this node can receive keyboard focus. |
| `tabIndex` | `LNV_PROP_TAB_INDEX` | `Int32` | `0` | bindable | Tab navigation order within the enclosing focus scope. |
| `focusScope` | `LNV_PROP_FOCUS_SCOPE` | `Bool` | `false` | bindable | Whether this node traps or scopes keyboard focus navigation. |
| `cursor` | `LNV_PROP_CURSOR` | `Enum` | `"default"` | bindable | System cursor shown while the pointer hovers this node. |
| `toolTip` | `LNV_PROP_TOOL_TIP` | `String` | `""` | bindable | Tooltip text shown on hover when non-empty. |
| `windowChrome` | `LNV_PROP_WINDOW_CHROME` | `Enum` | `"none"` | bindable | Custom title-bar hit-test role (RFC-0011 §15.2). |
| `accessibleName` | `LNV_PROP_ACCESSIBLE_NAME` | `String` | `""` | bindable | Explicit accessible name overriding the widget's nameFrom property. |
| `accessibleDescription` | `LNV_PROP_ACCESSIBLE_DESCRIPTION` | `String` | `""` | bindable | Accessible description for assistive technologies. |
| `accessibleHeading` | `LNV_PROP_ACCESSIBLE_HEADING` | `Int32` | `0` | bindable | Users of a screen reader go from heading to heading: 1 = the title of the page, 2 = a section in it, up to 6; 0 = no heading. A large text is not one by itself (RFC-0059). |
| `accessibleHidden` | `LNV_PROP_ACCESSIBLE_HIDDEN` | `Enum` | `"none"` | bindable | What a screen reader does not find: self = this node, and what is in it counts as part of what is around it; subtree = this node and everything in it. The node that has the keyboard focus is found all the same. Has nothing to do with Tab or with what is drawn (RFC-0043 §8.2). |
| `sticky` | `LNV_PROP_STICKY` | `Enum` | `"none"` | bindable | Sticks to the top or bottom edge of the nearest vertical ScrollView while inside its parent content box (RFC-0050). |
| `stickyOffset` | `LNV_PROP_STICKY_OFFSET` | `Float` | `0.0` | bindable | Extra distance in DIP from the ScrollView edge where a sticky node holds (RFC-0050). |

## States

`hover`, `pressed`, `focused`, `focusVisible`, `disabled`, `dropTarget`, `dragged`
