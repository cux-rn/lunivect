# `TextField`

Single-line text input widget with Unicode grapheme editing, selection, clipboard, and inline IME composition.

- **ID**: `LNV_WIDGET_TEXT_FIELD` (`22`)
- **Base**: `Control`
- **Category**: `input` · **Content**: `none` · **Focusable**: `true` · **Stability**: `experimental` (since `0.1`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `text` | `LNV_PROP_TEXT` | `String` | `""` | bindable | Current UTF-8 text value. |
| `placeholder` | `LNV_PROP_PLACEHOLDER` | `String` | `""` | bindable | Placeholder hint shown when text is empty. |
| `readOnly` | `LNV_PROP_READ_ONLY` | `Bool` | `false` | bindable | Prevent edits while still allowing focus and selection. |
| `password` | `LNV_PROP_PASSWORD` | `Bool` | `false` | bindable | Mask displayed characters. |
| `maxLength` | `LNV_PROP_MAX_LENGTH` | `Int32` | `0` | bindable | Maximum character length (0 = unlimited). |

## Events

| Name | Macro | Routing | Description |
|---|---|---|---|
| `onChange` | `LNV_UI_EVENT_CHANGE` | `bubble` | Raised when committed text changes. |
| `onSubmit` | `LNV_UI_EVENT_SUBMIT` | `bubble` | Raised when the user presses Enter. |

## States

`hover`, `focused`, `focusVisible`, `disabled`, `invalid`
