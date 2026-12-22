# Module `ext`

Generated from the headers below; do not edit.

## `lunivect/ext/ext.h`

Lunivect Ext - optional extension widget bundle registration (RFC-0023 §12.1).
SPDX-License-Identifier: MIT

@stability experimental

#### `lnv_ext_register_all`

```c
LNV_API LnvResult lnv_ext_register_all(LnvUi *ui);
```

Idempotently register all compiled `Lunivect::Ext` widget classes on `ui` (RFC-0023 §12.1).
Each extension widget lives in its own translation unit and also exposes an individual
`lnv_ext_register_<widget>(ui, out_widget)` entry point so static consumers can link only
the widgets they use.
@thread owner-thread
@ownership Borrows `ui`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, or a widget registration error.
@stability experimental
