# `TextArea`

Multi-line UTF-8 text editor with soft wrap, selection, undo/redo, and IME composition.

- **ID**: `LNV_WIDGET_TEXT_AREA` (`33`)
- **Base**: `Control` · **Registered by**: `LNV_WIDGETS_PRO`
- **Category**: `input` · **Content**: `none` · **Focusable**: `true` · **Stability**: `experimental` (since `0.5`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `text` | `LNV_PROP_TEXT` | `String` | `""` | bindable | UTF-8 text content (synced up to 16 MiB; larger documents up to 64 MiB use lnv_text_area_*). |
| `placeholder` | `LNV_PROP_PLACEHOLDER` | `String` | `""` | bindable | Placeholder hint shown when text is empty. |
| `readOnly` | `LNV_PROP_READ_ONLY` | `Bool` | `false` | bindable | Prevent edits while still allowing focus, selection, and scrolling. |
| `maxLength` | `LNV_PROP_MAX_LENGTH` | `Int32` | `0` | bindable | Maximum code point count (0 = unlimited up to 64 MiB). |
| `lineHeight` | `LNV_PROP_LINE_HEIGHT` | `Float` | `0.0` | bindable | Line height multiplier (0 = font metrics default). |
| `wordWrap` | `LNV_PROP_WORD_WRAP` | `Bool` | `true` | bindable | Soft-wrap lines to the viewport width. |
| `tabSize` | `LNV_PROP_TAB_SIZE` | `Int32` | `4` | bindable | Tab stop width in spaces (1..16). |
| `acceptTab` | `LNV_PROP_ACCEPT_TAB` | `Bool` | `false` | bindable | When true, Tab inserts a tab character instead of moving focus. |
| `minLines` | `LNV_PROP_MIN_LINES` | `Int32` | `3` | bindable | Minimum visible lines for intrinsic height measurement. |
| `maxVisibleLines` | `LNV_PROP_MAX_VISIBLE_LINES` | `Int32` | `0` | bindable | Maximum visible lines for intrinsic height measurement (0 = unconstrained). |
| `scrollBarVisibility` | `LNV_PROP_SCROLL_BAR_VISIBILITY` | `Enum` | `"auto"` | bindable | Whether there is a scrollbar. auto: while there is something to scroll. |
| `scrollBarStyle` | `LNV_PROP_SCROLL_BAR_STYLE` | `Enum` | `"auto"` | bindable | classic: the scrollbar has its own room beside the content. overlay: it lies over the content, shows while the pointer moves over the widget or the content scrolls, and then fades. auto: classic in ListView, TreeView and TableView, overlay in the others. |
| `contentInsets` | `LNV_PROP_CONTENT_INSETS` | `Thickness` | `0` | bindable, animatable | Room around the content in DIP, for something that floats over the widget, such as a translucent toolbar. The content is drawn there as well, and can be scrolled out of it to both ends; moving with the keyboard and scrolling to an item keep out of it, and the scrollbars end where it begins. In TableView the top one is below the header, in PropertyGrid the bottom one is above the descriptions. Left and right are not swapped from right to left, as with padding. |
| `smoothScroll` | `LNV_PROP_SMOOTH_SCROLL` | `Bool` | `false` | bindable | Whether the notches of a mouse wheel move the content smoothly instead of in steps. The built-in themes turn it on. Has no effect while the system asks for reduced motion. |
| `autocorrect` | `LNV_PROP_AUTOCORRECT` | `Bool` | `true` | bindable | Whether the soft keyboard may correct and complete words and begin sentences with a capital letter. Turn it off for names, codes and the like. No effect where there is no soft keyboard. Experimental. |
| `textDrag` | `LNV_PROP_TEXT_DRAG` | `Bool` | `true` | bindable | Whether the user can drag selected text out of this control, and drop text into it. Dragged text moves inside of the control and to other text controls of the program, or is copied with Ctrl (Option on macOS); other programs always get a copy. One that is readOnly gives copies and takes nothing. Needs lnv_app_enable_drag_drop or lnv_ui_enable_drag_drop. An onDrop handler of the application is asked first; the control inserts the text unless the handler sets `handled`, or dropTypes names the type and the text is up to the handler anyway. Experimental. |
| `edgeFade` | `LNV_PROP_EDGE_FADE` | `Float` | `0.0` | bindable, animatable | Width in DIP of the linear opacity fade at each edge where more content can be scrolled into view. 0 disables the fade; at a scroll end or while overscrolled on that side the width is 0. Only content fades; backgrounds, borders, focus rings, scrollbars, and TableView headers do not. |

## Events

| Name | Macro | Routing | Args | Description |
|---|---|---|---|---|
| `onChange` | `LNV_UI_EVENT_CHANGE` | `bubble` | — | Raised when committed text changes. |
| `onSelectionChange` | `LNV_UI_EVENT_SELECTION_CHANGE` | `bubble` | — | Raised when caret or selection changes. |
| `onScroll` | `LNV_UI_EVENT_SCROLL` | `bubble` | `LnvScrollEventArgs` | Raised when scroll offset changes via wheel, keyboard, drag-select, or scroll functions (not direct property writes). |

## States

`hover`, `focused`, `focusVisible`, `disabled`, `invalid`
