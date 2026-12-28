# `EffectText`

Text with a gradient, an outline, letters that appear one after another, and a line that runs when it is too long.

- **ID**: `LNV_WIDGET_EFFECT_TEXT` (`52`)
- **Base**: `Text` · **Registered by**: `lnv_ui_register_widget_effect_text`
- **Category**: `display` · **Content**: `none` · **Focusable**: `false` · **Stability**: `experimental` (since `0.6`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `textPaint` | `LNV_PROP_TEXT_PAINT` | `Brush` | `"#00000000"` | bindable | One brush for the whole text, (0, 0) is where the text begins; transparent = color. Experimental. |
| `textOutlineWidth` | `LNV_PROP_TEXT_OUTLINE_WIDTH` | `Float` | `0.0` | bindable, animatable | Width of the outer vector outline around glyphs in DIP (0 = none). Experimental. |
| `textOutlineColor` | `LNV_PROP_TEXT_OUTLINE_COLOR` | `Color` | `"#000000FF"` | bindable, animatable | Color of the outer glyph outline. Experimental. |
| `textReveal` | `LNV_PROP_TEXT_REVEAL` | `Float` | `1.0` | bindable, animatable | Fraction of the text revealed (0..1); does not change layout size or screen-reader text. Experimental. |
| `textRevealMode` | `LNV_PROP_TEXT_REVEAL_MODE` | `Enum` | `"type"` | bindable | How textReveal uncovers text: type (piece by piece), fade (per-piece alpha), rise (fade + rise by half font height), wipe (sweeps over one piece after another by its width). Experimental. |
| `textRestColor` | `LNV_PROP_TEXT_REST_COLOR` | `Color` | `"#00000000"` | bindable | Color of the not-yet-revealed portion of text (transparent = hidden; e.g. grey with wipe for karaoke). Experimental. |
| `marquee` | `LNV_PROP_MARQUEE` | `Bool` | `false` | bindable | A single line that is too long runs round and round. Not while selectable is true, fitMode is not none, or motion is reduced; it stands still under the pointer and while disabled. Experimental. |
| `marqueeSpeed` | `LNV_PROP_MARQUEE_SPEED` | `Float` | `40.0` | bindable | Marquee scroll speed in DIP per second. Experimental. |
| `marqueeGap` | `LNV_PROP_MARQUEE_GAP` | `Float` | `48.0` | bindable | Gap in DIP between the tail of the text and the start of the next marquee copy. Experimental. |
