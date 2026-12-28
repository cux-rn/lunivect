# `Text`

Multi-script Unicode text display widget backed by Lunivect Text layout and Render2D glyph rendering.

- **ID**: `LNV_WIDGET_TEXT` (`21`)
- **Base**: `Control` · **Registered by**: `LNV_WIDGETS_BASIC`
- **Category**: `display` · **Content**: `none` · **Focusable**: `false` · **Stability**: `stable` (since `0.1`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `text` | `LNV_PROP_TEXT` | `String` | `""` | bindable | UTF-8 text content. |
| `textAlign` | `LNV_PROP_TEXT_ALIGN` | `Enum` | `"start"` | bindable | Horizontal text alignment (matches LnvTextAlign: 0=start, 1=end, 2=left, 3=right, 4=center, 5=justify). |
| `textWrap` | `LNV_PROP_TEXT_WRAP` | `Enum` | `"word"` | bindable | Line wrapping policy (matches LnvTextWrap: 0=word, 1=character, 2=none). |
| `textOverflow` | `LNV_PROP_TEXT_OVERFLOW` | `Enum` | `"clip"` | bindable | Overflow handling when text exceeds bounds or maxLines (matches LnvTextOverflow: clip, ellipsis, ellipsisStart, ellipsisMiddle). |
| `maxLines` | `LNV_PROP_MAX_LINES` | `Int32` | `0` | bindable | Maximum number of lines (0 = unlimited). |
| `lineHeight` | `LNV_PROP_LINE_HEIGHT` | `Float` | `0.0` | bindable | Line height multiplier (0 = font metrics default). |
| `fitMode` | `LNV_PROP_FIT_MODE` | `Enum` | `"none"` | bindable | Makes the text smaller when it does not fit its box, in steps of 0.5 DIP down to minFontSize; never larger than fontSize. width: lines break only where the text says so, and each must fit the width. both: the text wraps as textWrap says, and must fit the width, the height and maxLines. What still does not fit is cut off as textOverflow says. The size the text asks for in a layout is always the one at fontSize. Experimental. |
| `minFontSize` | `LNV_PROP_MIN_FONT_SIZE` | `Float` | `8.0` | bindable | The smallest font size fitMode may use, in DIP. Above fontSize, the text does not become smaller. Experimental. |
| `textDecoration` | `LNV_PROP_TEXT_DECORATION` | `Flags` | `[]` | bindable | Decoration lines drawn with the text (LnvTextDecorationLine flags). Experimental. |
| `textDecorationStyle` | `LNV_PROP_TEXT_DECORATION_STYLE` | `Enum` | `"solid"` | bindable | Visual style of text decorations (matches LnvTextDecorationStyle). Experimental. |
| `textDecorationColor` | `LNV_PROP_TEXT_DECORATION_COLOR` | `Color` | `"#00000000"` | bindable | Decoration color (alpha 0 uses the text foreground color; changing color only repaints). Experimental. |
| `selectable` | `LNV_PROP_SELECTABLE` | `Bool` | `false` | bindable | Whether the user can select and copy text. Inside a Button or ListView row, a selectable Text takes the pointer press itself so the button or row is not activated or selected. |

## Events

| Name | Macro | Routing | Args | Description |
|---|---|---|---|---|
| `onSelectionChange` | `LNV_UI_EVENT_SELECTION_CHANGE` | `bubble` | — | Raised when text selection changes. |
