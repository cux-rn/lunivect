# `Text`

Multi-script Unicode text display widget backed by Lunivect Text layout and Render2D glyph rendering.

- **ID**: `LNV_WIDGET_TEXT` (`21`)
- **Base**: `Control` · **Registration group**: `LNV_WIDGETS_BASIC`
- **Category**: `display` · **Content**: `none` · **Focusable**: `false` · **Stability**: `stable` (since `0.1`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `text` | `LNV_PROP_TEXT` | `String` | `""` | bindable | UTF-8 text content. |
| `textAlign` | `LNV_PROP_TEXT_ALIGN` | `Enum` | `"start"` | bindable | Horizontal text alignment (matches LnvTextAlign: 0=start, 1=end, 2=left, 3=right, 4=center; 5=justify falls back to start until justified layout ships). |
| `textWrap` | `LNV_PROP_TEXT_WRAP` | `Enum` | `"word"` | bindable | Line wrapping policy (matches LnvTextWrap: 0=word, 1=character, 2=none). |
| `textOverflow` | `LNV_PROP_TEXT_OVERFLOW` | `Enum` | `"clip"` | bindable | Overflow handling when text exceeds bounds or maxLines. |
| `maxLines` | `LNV_PROP_MAX_LINES` | `Int32` | `0` | bindable | Maximum number of lines (0 = unlimited). |
| `lineHeight` | `LNV_PROP_LINE_HEIGHT` | `Float` | `0.0` | bindable | Line height multiplier (0 = font metrics default). |
| `selectable` | `LNV_PROP_SELECTABLE` | `Bool` | `false` | bindable | Whether the user can select and copy text. |
