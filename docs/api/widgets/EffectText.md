# `EffectText`

Text with gradient fill, vector outline, reveal animations, and marquee.

- **ID**: `LNV_WIDGET_EFFECT_TEXT` (`52`)
- **Base**: `Text` · **Registered by**: `LNV_WIDGETS_PRO`
- **Category**: `display` · **Content**: `none` · **Focusable**: `false` · **Stability**: `experimental` (since `0.6`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `textPaint` | `LNV_PROP_TEXT_PAINT` | `Brush` | `"#00000000"` | bindable | Fill brush spanning the whole text layout; transparent/unset falls back to foreground color. Experimental. |
| `textOutlineWidth` | `LNV_PROP_TEXT_OUTLINE_WIDTH` | `Float` | `0.0` | bindable, animatable | Width of the outer vector outline around glyphs in DIP (0 = none). Experimental. |
| `textOutlineColor` | `LNV_PROP_TEXT_OUTLINE_COLOR` | `Color` | `"#000000FF"` | bindable, animatable | Color of the outer glyph outline. Experimental. |
| `textReveal` | `LNV_PROP_TEXT_REVEAL` | `Float` | `1.0` | bindable, animatable | Fraction of the text revealed (0..1); does not change layout size or screen-reader text. Experimental. |
| `textRevealMode` | `LNV_PROP_TEXT_REVEAL_MODE` | `Enum` | `"type"` | bindable | How textReveal uncovers text: type (piece by piece), fade (per-piece alpha), rise (fade + rise by half font height), wipe (horizontal progress sweep). Experimental. |
| `textRestColor` | `LNV_PROP_TEXT_REST_COLOR` | `Color` | `"#00000000"` | bindable | Color of the not-yet-revealed portion of text (transparent = hidden; e.g. grey with wipe for karaoke). Experimental. |
| `marquee` | `LNV_PROP_MARQUEE` | `Bool` | `false` | bindable | Loop single-line overflowing text horizontally with edge fades when fitMode is none and reduced motion is off. Experimental. |
| `marqueeSpeed` | `LNV_PROP_MARQUEE_SPEED` | `Float` | `40.0` | bindable | Marquee scroll speed in DIP per second. Experimental. |
| `marqueeGap` | `LNV_PROP_MARQUEE_GAP` | `Float` | `48.0` | bindable | Gap in DIP between the tail of the text and the start of the next marquee copy. Experimental. |
