# `TextField`

Single-line text input widget with Unicode grapheme editing, selection, clipboard, and inline IME composition.

- **ID**: `LNV_WIDGET_TEXT_FIELD` (`22`)
- **Base**: `Control` · **Registered by**: `LNV_WIDGETS_BASIC`
- **Category**: `input` · **Content**: `none` · **Focusable**: `true` · **Stability**: `stable` (since `0.1`)

Enter raises `onSubmit`. Escape only ends a composition of an input method; else it is not used and bubbles as a key press, so that what is around the field can take back an edit. The built-in themes give it a `minHeight` of `control.height` (28 DIP at normal density): in a cell, or over a title that is edited in place, set `minHeight` to 0. `lnv_text_field_set_selection` selects from code.

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `text` | `LNV_PROP_TEXT` | `String` | `""` | bindable | Current UTF-8 text value. |
| `placeholder` | `LNV_PROP_PLACEHOLDER` | `String` | `""` | bindable | Placeholder hint shown when text is empty. |
| `readOnly` | `LNV_PROP_READ_ONLY` | `Bool` | `false` | bindable | Prevent edits while still allowing focus and selection. |
| `password` | `LNV_PROP_PASSWORD` | `Bool` | `false` | bindable | Mask displayed characters. |
| `maxLength` | `LNV_PROP_MAX_LENGTH` | `Int32` | `65536` | bindable | Maximum character (code point) length (default 65536; 0 = unlimited up to LNV_UI_MAX_STRING_BYTES). |
| `textDrag` | `LNV_PROP_TEXT_DRAG` | `Bool` | `true` | bindable | Whether the user can drag selected text out of this control, and drop text into it. Dragged text moves inside of the control and to other text controls of the program, or is copied with Ctrl (Option on macOS); other programs always get a copy. Nothing can be dragged out of or into a password; a field that is readOnly gives copies and takes nothing. Needs lnv_app_enable_drag_drop or lnv_ui_enable_drag_drop. An onDrop handler of the application is asked first; the control inserts the text unless the handler sets `handled`, or dropTypes names the type and the text is up to the handler anyway. Experimental. |

## Events

| Name | Macro | Routing | Args | Description |
|---|---|---|---|---|
| `onChange` | `LNV_UI_EVENT_CHANGE` | `bubble` | — | Raised when committed text changes. |
| `onSubmit` | `LNV_UI_EVENT_SUBMIT` | `bubble` | — | Raised when the user presses Enter. |

## States

`hover`, `focused`, `focusVisible`, `disabled`, `invalid`
