# `TabView`

Multi-page tabbed container preserving inactive page state with attached tab metadata and keyboard switching.

- **ID**: `LNV_WIDGET_TAB_VIEW` (`31`)
- **Base**: `Control` · **Registered by**: `LNV_WIDGETS_EXTENDED`
- **Category**: `container` · **Content**: `multiple` · **Focusable**: `true` · **Stability**: `stable` (since `0.2`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `selectedIndex` | `LNV_PROP_SELECTED_INDEX` | `Int32` | `0` | bindable | Requested active page index (-1 = none). When that page is disabled, the nearest enabled page is shown without changing selectedIndex or raising onTabChange, and re-enabling it restores it into view. Follows the page in view when pages are inserted/removed in front of it or moved within this TabView. |
| `tabPlacement` | `LNV_PROP_TAB_PLACEMENT` | `Enum` | `"top"` | bindable | Edge where the tab bar is placed (start/end mirror in RTL). |
| `tabBarAlignment` | `LNV_PROP_TAB_BAR_ALIGNMENT` | `Enum` | `"start"` | bindable | Alignment of tabs inside the tab bar. |
| `tabOverflow` | `LNV_PROP_TAB_OVERFLOW` | `Enum` | `"scroll"` | bindable | Behavior when tabs exceed the tab bar extent (scroll or shrink). |
| `tabSwitchMode` | `LNV_PROP_TAB_SWITCH_MODE` | `Enum` | `"linear"` | bindable | Ctrl+Tab / Ctrl+Shift+Tab switching order: visual linear order (linear) or most-recently-used with switcher popup (mru). |
| `canReorder` | `LNV_PROP_CAN_REORDER` | `Bool` | `false` | bindable | Whether the user can move tabs to another place in this tab bar: by dragging, with Alt and the arrow keys along the bar, and with a screen reader. The control only asks: it gets onDrop with the tab in `items->ranges` and the place in `place.index`, and the application moves the page with lnv_node_insert_before. Needs lnv_app_enable_drag_drop or lnv_ui_enable_drag_drop. dropTypes and dropActions do not matter for this. Experimental. |
| `TabView.title` | `LNV_PROP_TAB_VIEW_TITLE` | `String` | `""` | attached, bindable | Attached tab label text on each page child. |
| `TabView.iconName` | `LNV_PROP_TAB_VIEW_ICON_NAME` | `String` | `""` | attached, bindable | Attached tab icon name on each page child. |
| `TabView.closable` | `LNV_PROP_TAB_VIEW_CLOSABLE` | `Bool` | `false` | attached, bindable | Attached flag showing a close button on the tab; raises onTabCloseRequested without auto-destroying the page. |
| `TabView.disabled` | `LNV_PROP_TAB_VIEW_DISABLED` | `Bool` | `false` | attached, bindable | Attached flag disabling selection of the tab. Disabling the currently viewed page temporarily displays the nearest enabled page without altering selectedIndex or raising onTabChange; re-enabling restores it. |
| `TabView.dirty` | `LNV_PROP_TAB_VIEW_DIRTY` | `Bool` | `false` | attached, bindable | Attached flag marking a page as having unsaved changes: displays a dirty dot indicator and appends the modified description for assistive technology. |
| `TabView.pinned` | `LNV_PROP_TAB_VIEW_PINNED` | `Bool` | `false` | attached, bindable | Attached flag pinning a tab to the start of the tab bar (LTR left / RTL right), replacing its close button with a non-clickable pin indicator and suppressing user close requests without changing child indices. |

## Events

| Name | Macro | Routing | Args | Description |
|---|---|---|---|---|
| `onTabChange` | `LNV_UI_EVENT_TAB_CHANGE` | `bubble` | `LnvTabChangeEventArgs` | Raised when the viewed page or its index changes (including old_index == new_index when the viewed page is removed and the next page takes its index). Not raised when disabling/re-enabling the page at selectedIndex. |
| `onTabCloseRequested` | `LNV_UI_EVENT_TAB_CLOSE_REQUESTED` | `bubble` | `LnvTabCloseEventArgs` | Raised when the user requests closing a closable tab (close button, middle-click, Delete, Ctrl+W). |

## States

`hover`, `focused`, `focusVisible`, `disabled`
