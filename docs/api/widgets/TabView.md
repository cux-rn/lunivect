# `TabView`

Multi-page tabbed container preserving inactive page state with attached tab metadata and keyboard switching.

- **ID**: `LNV_WIDGET_TAB_VIEW` (`31`)
- **Base**: `Control` · **Registration group**: `LNV_WIDGETS_EXTENDED`
- **Category**: `container` · **Content**: `multiple` · **Focusable**: `true` · **Stability**: `stable` (since `0.2`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `selectedIndex` | `LNV_PROP_SELECTED_INDEX` | `Int32` | `0` | bindable | Active page index (-1 = none); clamped to the nearest enabled page when pages are removed. |
| `tabPlacement` | `LNV_PROP_TAB_PLACEMENT` | `Enum` | `"top"` | bindable | Edge where the tab bar is placed (start/end mirror in RTL). |
| `tabBarAlignment` | `LNV_PROP_TAB_BAR_ALIGNMENT` | `Enum` | `"start"` | bindable | Alignment of tabs inside the tab bar. |
| `tabOverflow` | `LNV_PROP_TAB_OVERFLOW` | `Enum` | `"scroll"` | bindable | Behavior when tabs exceed the tab bar extent (scroll or shrink). |
| `TabView.title` | `LNV_PROP_TAB_VIEW_TITLE` | `String` | `""` | attached, bindable | Attached tab label text on each page child. |
| `TabView.iconName` | `LNV_PROP_TAB_VIEW_ICON_NAME` | `String` | `""` | attached, bindable | Attached tab icon name on each page child. |
| `TabView.closable` | `LNV_PROP_TAB_VIEW_CLOSABLE` | `Bool` | `false` | attached, bindable | Attached flag showing a close button on the tab; raises onTabCloseRequested without auto-destroying the page. |
| `TabView.disabled` | `LNV_PROP_TAB_VIEW_DISABLED` | `Bool` | `false` | attached, bindable | Attached flag disabling selection of the tab. |

## Events

| Name | Macro | Routing | Args | Description |
|---|---|---|---|---|
| `onTabChange` | `LNV_UI_EVENT_TAB_CHANGE` | `bubble` | `LnvTabChangeEventArgs` | Raised when selectedIndex changes. |
| `onTabCloseRequested` | `LNV_UI_EVENT_TAB_CLOSE_REQUESTED` | `bubble` | `LnvTabCloseEventArgs` | Raised when the user requests closing a closable tab (close button, middle-click, Delete, Ctrl+W). |

## States

`hover`, `focused`, `focusVisible`, `disabled`
