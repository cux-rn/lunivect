# `Calendar`

The days of one month, to choose one of them (Gregorian calendar). Include lunivect/ui_pickers.h.

- **ID**: `LNV_WIDGET_CALENDAR` (`46`)
- **Base**: `Control` · **Registered by**: `lnv_ui_register_widget_calendar`
- **Category**: `input` · **Content**: `none` · **Focusable**: `true` · **Stability**: `experimental` (since `0.5`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `date` | `LNV_PROP_DATE` | `String` | `""` | bindable | The chosen day, such as 2026-12-25; empty: none (two-way bindable). Another text is refused. The program can also set a day that the user cannot choose. |
| `minDate` | `LNV_PROP_MIN_DATE` | `String` | `""` | bindable | The first day that can be chosen, written like date; empty: no limit. |
| `maxDate` | `LNV_PROP_MAX_DATE` | `String` | `""` | bindable | The last day that can be chosen, written like date; empty: no limit. Before minDate, no day can be chosen. |
| `today` | `LNV_PROP_TODAY` | `String` | `""` | bindable | The day that is marked as today, written like date; empty: that of the system. For tests, screenshots and other time zones. |
| `firstDayOfWeek` | `LNV_PROP_FIRST_DAY_OF_WEEK` | `Enum` | `"auto"` | bindable | The day in the first column; auto: as the date style of the UI has it (lnv_app_set_date_language, lnv_ui_set_date_style). |
| `showWeekNumbers` | `LNV_PROP_SHOW_WEEK_NUMBERS` | `Bool` | `false` | bindable | A column with the ISO week of each row: the one that the Thursday of the row is in. |

## Events

| Name | Macro | Routing | Args | Description |
|---|---|---|---|---|
| `onChange` | `LNV_UI_EVENT_CHANGE` | `bubble` | — | Raised when the user has chosen another day. |
| `onValueCommitted` | `LNV_UI_EVENT_VALUE_COMMITTED` | `bubble` | — | Raised behind onChange. |

## States

`hover`, `pressed`, `focused`, `focusVisible`, `disabled`
