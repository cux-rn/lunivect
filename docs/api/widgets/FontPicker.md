# `FontPicker`

A list of the fonts, each shown in its own letters, that can be searched by typing. No functions of its own.

- **ID**: `LNV_WIDGET_FONT_PICKER` (`50`)
- **Base**: `Control` · **Registered by**: `lnv_ui_register_widget_font_picker`
- **Category**: `input` · **Content**: `none` · **Focusable**: `true` · **Stability**: `experimental` (since `0.5`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `family` | `LNV_PROP_FAMILY` | `String` | `""` | bindable | The chosen font family (two-way bindable): LnvFontFamilyInfo::name, which does not depend on the language. Empty = none. One that this computer does not have is shown and kept. In fontFamily write it in quotation marks, because that is a list. |
| `placeholder` | `LNV_PROP_PLACEHOLDER` | `String` | `""` | bindable | Text shown when no family is chosen. |
| `maxDropdownHeight` | `LNV_PROP_MAX_DROPDOWN_HEIGHT` | `Length` | `"280dp"` | bindable | Maximum height of the list in DIP. |
| `open` | `LNV_PROP_OPEN` | `Bool` | `false` | bindable | Whether the list is open (two-way bindable). |

## Events

| Name | Macro | Routing | Args | Description |
|---|---|---|---|---|
| `onChange` | `LNV_UI_EVENT_CHANGE` | `bubble` | — | Raised when the user has chosen another family, not while the arrow keys move through the open list. |
| `onValueCommitted` | `LNV_UI_EVENT_VALUE_COMMITTED` | `bubble` | — | Raised after onChange: every choice is one step to undo. |

## States

`hover`, `pressed`, `focused`, `focusVisible`, `disabled`
