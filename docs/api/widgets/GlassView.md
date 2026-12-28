# `GlassView`

A piece of liquid glass with its children on it, or a group in which pieces flow into each other.

- **ID**: `LNV_WIDGET_GLASS_VIEW` (`57`)
- **Base**: `Control` · **Registered by**: `lnv_ui_register_widget_glass_view`
- **Category**: `layout` · **Content**: `multiple` · **Focusable**: `false` · **Stability**: `experimental` (since `0.6`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `glassGroup` | `LNV_PROP_GLASS_GROUP` | `Bool` | `false` | bindable | This view is no glass; it draws the GlassViews in it as one piece, so that they do not see each other and can flow together. Experimental. |
| `glassMerge` | `LNV_PROP_GLASS_MERGE` | `Float` | `0.0` | bindable, animatable | With `glassGroup`: pieces that are closer than this, in DIP, flow into each other. Not more than their corner radius. Experimental. |
| `glassStyle` | `LNV_PROP_GLASS_STYLE` | `Enum` | `"regular"` | bindable | regular: text is easy to read on it; clear: more of what is behind is seen, for buttons with icons on photos and videos. Experimental. |
| `glassPointerLight` | `LNV_PROP_GLASS_POINTER_LIGHT` | `Bool` | `false` | bindable | The light on the rim comes from where the mouse is while it is over the glass. Not when there is to be less motion. Experimental. |
| `cornerRadius` | `LNV_PROP_CORNER_RADIUS` | `CornerRadii` | `16` | bindable, animatable | Corner radii of the glass (DIP). |
