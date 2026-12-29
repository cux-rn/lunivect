# `Viewport3D`

A view of an LnvScene3D that is turned, moved and zoomed with the mouse, fingers and keys (Lunivect::Ext::Viewport3D).

- **ID**: `LNV_WIDGET_VIEWPORT3D` (`58`)
- **Base**: `Control` · **Registered by**: `lnv_ui_register_widget_viewport3d`
- **Category**: `display` · **Content**: `none` · **Focusable**: `true` · **Stability**: `experimental` (since `0.6`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `controller` | `LNV_PROP_CONTROLLER` | `Enum` | `"orbit"` | bindable | What a drag, the wheel, two fingers and the keys do with the camera. orbit: turn around what is looked at; panZoom: move and zoom only; none: the application moves the camera. Experimental. |
| `renderMode` | `LNV_PROP_RENDER_MODE` | `Enum` | `"onDemand"` | bindable | onDemand: the scene is drawn when something in it, the camera or the size has changed; continuous: in every frame while it is in view, for shaders that change with time. Experimental. |
| `msaaSamples` | `LNV_PROP_MSAA_SAMPLES` | `Int32` | `4` | bindable | Samples for smooth edges: 1, 2, 4 or 8, or as many as the device can; 0: LnvR3dDesc.default_msaa_samples. Experimental. |
