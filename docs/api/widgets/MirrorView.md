# `MirrorView`

Shows another control once more, as it looks now: a reflection or a thumbnail.

- **ID**: `LNV_WIDGET_MIRROR_VIEW` (`56`)
- **Base**: `Control` · **Registered by**: `lnv_ui_register_widget_mirror_view`
- **Category**: `display` · **Content**: `none` · **Focusable**: `false` · **Stability**: `experimental` (since `0.6`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `hitTestVisible` | `LNV_PROP_HIT_TEST_VISIBLE` | `Bool` | `false` | bindable | Whether pointer hit testing considers this node (defaults to false for MirrorView). |
| `fit` | `LNV_PROP_FIT` | `Enum` | `"contain"` | bindable | How the picture of the other control is scaled inside bounds. |
