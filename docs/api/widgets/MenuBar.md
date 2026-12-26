# `MenuBar`

In-window menu bar bound to LnvMenuModel with mnemonics, AltGr safety, RTL mirroring, and submenu navigation.

- **ID**: `LNV_WIDGET_MENU_BAR` (`45`)
- **Base**: `Control` · **Registered by**: `LNV_WIDGETS_PRO`
- **Category**: `container` · **Content**: `none` · **Focusable**: `true` · **Stability**: `experimental` (since `0.5`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `tabIndex` | `LNV_PROP_TAB_INDEX` | `Int32` | `-1` | bindable | Tab navigation order. A menu bar is not a Tab stop: the left Alt key or F10 enters it. |
| `autoHideOnNativeAppMenu` | `LNV_PROP_AUTO_HIDE_ON_NATIVE_APP_MENU` | `Bool` | `true` | bindable | Hide in-window menu bar when LnvApp uses a native global app menu (macOS). |
| `showMnemonics` | `LNV_PROP_SHOW_MNEMONICS` | `Enum` | `"auto"` | bindable | When to underline '&' mnemonic access keys. |

## States

`hover`, `pressed`, `focused`, `focusVisible`, `disabled`
