# `ComboBox`

Single-selection dropdown combo box with optional editable/filterable input and virtualized popup list.

- **ID**: `LNV_WIDGET_COMBO_BOX` (`34`)
- **Base**: `Control` · **Registration group**: `LNV_WIDGETS_PRO`
- **Category**: `input` · **Content**: `none` · **Focusable**: `true` · **Stability**: `experimental` (since `0.5`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `selectedIndex` | `LNV_PROP_SELECTED_INDEX` | `Int32` | `-1` | bindable | Selected item index (-1 = none). May be set before the items are there. |
| `text` | `LNV_PROP_TEXT` | `String` | `""` | bindable | Editable text value (two-way bindable; active only when editable is true). |
| `placeholder` | `LNV_PROP_PLACEHOLDER` | `String` | `""` | bindable | Placeholder text shown when no item is selected. |
| `editable` | `LNV_PROP_EDITABLE` | `Bool` | `false` | bindable | Allow typing directly in the combo box field. |
| `filterable` | `LNV_PROP_FILTERABLE` | `Bool` | `false` | bindable | Filter dropdown items by typed prefix. |
| `maxDropdownHeight` | `LNV_PROP_MAX_DROPDOWN_HEIGHT` | `Length` | `"280dp"` | bindable | Maximum dropdown popup height in DIP. |
| `open` | `LNV_PROP_OPEN` | `Bool` | `false` | bindable | Whether the dropdown popup list is currently open. |

## Events

| Name | Macro | Routing | Args | Description |
|---|---|---|---|---|
| `onChange` | `LNV_UI_EVENT_CHANGE` | `bubble` | — | Raised when selected index or editable text changes. |
| `onSelectionChange` | `LNV_UI_EVENT_SELECTION_CHANGE` | `bubble` | — | Raised when the selected item index changes. |

## States

`hover`, `pressed`, `focused`, `focusVisible`, `disabled`
