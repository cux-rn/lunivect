# `ParticleView`

Decorative view that drives and draws a Render2D LnvParticles pool without blocking hit tests.

- **ID**: `LNV_WIDGET_PARTICLE_VIEW` (`54`)
- **Base**: `Node` · **Registered by**: `lnv_ui_register_widget_particle_view`
- **Category**: `display` · **Content**: `none` · **Focusable**: `false` · **Stability**: `experimental` (since `0.6`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `hitTestVisible` | `LNV_PROP_HIT_TEST_VISIBLE` | `Bool` | `false` | bindable | Whether pointer hit testing considers this node (defaults to false for ParticleView). |
| `playing` | `LNV_PROP_PLAYING` | `Bool` | `true` | bindable | When false, particle simulation pauses on the current frame. Experimental. |
| `playbackSpeed` | `LNV_PROP_PLAYBACK_SPEED` | `Float` | `1.0` | bindable | Simulation speed multiplier (0.1..10.0). Experimental. |

## Events

| Name | Macro | Routing | Args | Description |
|---|---|---|---|---|
| `onFinish` | `LNV_UI_EVENT_FINISH` | `direct` | — | Fired once when the attached particle pool transitions from active to at rest. Experimental. |
