# `DateTimePicker`

A box for a date, a time or both, edited part by part; it opens a calendar. Include lunivect/ui_pickers.h.

- **ID**: `LNV_WIDGET_DATE_TIME_PICKER` (`47`)
- **Base**: `Control` · **Registered by**: `lnv_ui_register_widget_date_time_picker`
- **Category**: `input` · **Content**: `none` · **Focusable**: `true` · **Stability**: `experimental` (since `0.5`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `dateTime` | `LNV_PROP_DATE_TIME` | `String` | `""` | bindable | The value in ISO 8601, such as 2026-12-25, 14:30 or 2026-12-25T14:30; empty: none (two-way bindable). It can have more than parts needs. If parts has been set, a text that lacks something is refused; before that it is no value yet. |
| `minDateTime` | `LNV_PROP_MIN_DATE_TIME` | `String` | `""` | bindable | The earliest value that the user can enter, written like dateTime; with date and time, a day alone means its beginning. Empty: no limit. |
| `maxDateTime` | `LNV_PROP_MAX_DATE_TIME` | `String` | `""` | bindable | The latest value that the user can enter; a day alone means its end. Before minDateTime, the user can change nothing. |
| `parts` | `LNV_PROP_PARTS` | `Enum` | `"date"` | bindable | What is shown and edited. |
| `showSeconds` | `LNV_PROP_SHOW_SECONDS` | `Bool` | `false` | bindable | The time has seconds. |
| `allowEmpty` | `LNV_PROP_ALLOW_EMPTY` | `Bool` | `false` | bindable | The user can remove the value by clearing all parts. The program always can. |
| `open` | `LNV_PROP_OPEN` | `Bool` | `false` | bindable | Whether the calendar is open (two-way bindable). Without effect for parts = time, also if `parts` is changed later: set it to false and to true again then. |
| `today` | `LNV_PROP_TODAY` | `String` | `""` | bindable | The day that the calendar marks and that editing begins with if there is no value, such as 2026-12-25; empty: that of the system. |
| `firstDayOfWeek` | `LNV_PROP_FIRST_DAY_OF_WEEK` | `Enum` | `"auto"` | bindable | For the calendar: the day in the first column; auto: as the date style of the UI has it. |
| `showWeekNumbers` | `LNV_PROP_SHOW_WEEK_NUMBERS` | `Bool` | `false` | bindable | For the calendar: a column with the ISO week of each row. |

## Events

| Name | Macro | Routing | Args | Description |
|---|---|---|---|---|
| `onChange` | `LNV_UI_EVENT_CHANGE` | `bubble` | — | Raised when the user has changed the value: by a part that is complete, a step or a day. |
| `onValueCommitted` | `LNV_UI_EVENT_VALUE_COMMITTED` | `bubble` | — | Raised once when the user has finished: after a step, by Enter, when the focus leaves, when the calendar closes. |

## States

`hover`, `pressed`, `focused`, `focusVisible`, `disabled`
