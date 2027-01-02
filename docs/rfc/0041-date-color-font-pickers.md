# RFC-0041 · 日期时间、颜色、字体选择

- **状态**：Accepted（2026-12-25，Claude；决定见 §14.1、§14.2 和 `docs/decisions/2026-12-25-rfc-0041-pickers.md`）
- **任务**：`T5-PAR-07`、`T5-PAR-08`
- **关联文档**：`docs/api/01-c-api-conventions.md`、`RFC-0011` §5、§10、§11（布局、弹出层、语义）、`RFC-0017`（读屏）、`RFC-0023` §2.2、§8（`ComboBox`、`SpinBox`、内置文字）、`RFC-0025` §8（触摸）、`RFC-0026` §6（语言）、`RFC-0038` §2.2（带格式的文本属性）、`docs/decisions/2026-12-24-formatters-only-read.md`、`KI-2008`、`KI-2013`–`KI-2015`、`KI-2110`–`KI-2113`
- **修改已有决定**：`TASKS.md` 和 `docs/status/parity/qt6.md` 里这两项的“优先系统对话框”；`phase5-7-taskbook.md` §8 第 1 条（放到 1.x）和第 15 条中日期、时间的部分。见 §14.1。

标着“实测”的是 2026-12-25 用不开窗口的小程序测的：Windows 11（10.0.26300）和 WSL 里的 Ubuntu 24.04（glibc、fontconfig 2.15.0）。标着“没有核实”的只是推断，实现那一步要先写测试，汇总在 §14.3。

---

## 1. 现状

| 能力 | 仓库里已有 | 缺什么 |
|---|---|---|
| 日期计算 | 没有。`time(NULL)` 只用来给损坏的设置文件起名（`core/settings.c:1499`），文件时间是纳秒数，媒体标签里的日期是原样的文字 | 全部。没有要合并的第二份 |
| 语言 | `lnv_platform_preferred_locales`、`LNV_EVENT_LOCALE_CHANGED` | 月份和星期的名字、日期的次序；这个事件在 Windows 上从来不发（`KI-2111`） |
| 数字输入 | `SpinBox`、`Slider` | 按段编辑的日期时间 |
| 颜色 | 属性类型 `Color`；`PropertyGrid` 里有十六进制输入 | 能看着选的面板 |
| 字体 | 按名字找字体，五个后端 | 列出有哪些字族 |
| 弹出 | `lnv_ui_open_popup`、`ComboBox` | 从右到左时，比锚点宽的弹出层放错边（`KI-2110`） |

系统对话框不用：Windows 的颜色和字体对话框会阻塞调用者，外观是旧的；Linux 的 portal 没有这两种；Android 要经过 Java。自己的控件在五个平台上一样，跟主题走，也能嵌在面板里。

## 2. 总体做法

| 模块 | 加什么 |
|---|---|
| Core | `lunivect/core/date.h`：日期时间的类型、计算、ISO 文本，“写法”`LnvDateStyle` 和按写法排成文字 |
| Platform | `lnv_platform_date_style`：某个语言的写法 |
| UI | `lunivect/ui_pickers.h`：`lnv_ui_set_date_style`，五个控件的函数 |
| App | `lnv_app_set_date_language`：把上面两个接起来，并跟着系统变 |
| Text | 列出字族；用完可以释放的字体集合 |

`LnvDateStyle` 放在 Core，所以 UI 不必依赖 Platform，也没有新的模块依赖。

五个控件，各自一个注册函数，**不进 `LNV_WIDGETS_*` 的任何一组**（那几组是整组链接的）：

| 控件 | 用途 | 自动带上的控件 |
|---|---|---|
| `Calendar` | 一个月的格子，内嵌 | 无 |
| `DateTimePicker` | 按段编辑的框，弹出 `Calendar` | `Calendar` |
| `ColorPicker` | 颜色面板，内嵌 | `TextField` |
| `ColorWell` | 显示颜色的小按钮，弹出 `ColorPicker` | `ColorPicker` |
| `FontPicker` | 选一个字族 | `ComboBox`（它带 `ListView`、`TextField`）、`Canvas` |

自动带上的在注册时一起注册，和 `ComboBox` 带上 `ListView` 相同。

### 2.1 属性名

一个属性名在全部控件里只能有一种类型：`metagen.py` 会报错，运行时的 `lnv_uireg_prop_matches_` 也会拒绝。`value`、`min`、`max` 已经是 `Float`，所以日期用别的名字：`date`、`minDate`、`maxDate`，`dateTime`、`minDateTime`、`maxDateTime`。

控件编号 46–50，属性编号从 166 接着编（164、165 在分支 `claude/T5-REF-01-list-reorder` 里用了）。

### 2.2 最小的例子

```c
lnv_app_set_date_language(app, NULL);              /* 用户的区域设置 */
lnv_ui_register_widget_date_time_picker(ui);

LnvNode when;
lnv_node_create(ui, LNV_WIDGET_DATE_TIME_PICKER, &when);
lnv_node_set_enum(ui, when, LNV_PROP_PARTS, LNV_PROP_PARTS_DATE_TIME);
lnv_node_set_string(ui, when, LNV_PROP_DATE_TIME, "2026-12-25T14:30");
lnv_node_on(ui, when, LNV_UI_EVENT_CHANGE, 0u, on_when_changed, NULL, NULL);
```

## 3. Core：`lunivect/core/date.h`

只有公历，向前推算到公元 1 年；年份 1–9999；没有时区，没有闰秒。全部是纯计算，只有 `lnv_date_time_now` 和 `lnv_date_time_from_unix_ns` 问系统。文件里没有别处要引用的全局变量，不调用就不进二进制。

```c
#define LNV_DATE_MIN_YEAR 1
#define LNV_DATE_MAX_YEAR 9999

/** A day in the Gregorian calendar, also before 1582. All zero: no date. @stability experimental */
typedef struct LnvDate {
    int32_t year;                  /* 1..9999 */
    uint8_t month;                 /* 1..12 */
    uint8_t day;                   /* 1..31 */
} LnvDate;

/** A time of day without a time zone. @stability experimental */
typedef struct LnvTime {
    uint8_t hour;                  /* 0..23 */
    uint8_t minute;                /* 0..59 */
    uint8_t second;                /* 0..59 */
} LnvTime;

/** @stability experimental */
typedef struct LnvDateTime {
    LnvDate date;
    LnvTime time;
} LnvDateTime;

typedef uint32_t LnvWeekday;
#define LNV_WEEKDAY_SUNDAY    0u
#define LNV_WEEKDAY_MONDAY    1u
#define LNV_WEEKDAY_TUESDAY   2u
#define LNV_WEEKDAY_WEDNESDAY 3u
#define LNV_WEEKDAY_THURSDAY  4u
#define LNV_WEEKDAY_FRIDAY    5u
#define LNV_WEEKDAY_SATURDAY  6u

typedef uint32_t LnvDateParts;
#define LNV_DATE_PARTS_DATE    0x1u
#define LNV_DATE_PARTS_TIME    0x2u
#define LNV_DATE_PARTS_SECONDS 0x4u   /* only together with TIME */

/**
 * Whether `date` is a day that exists, in the years 1..9999.
 * @return true if it is.
 * @ownership Value argument.
 * @thread any-thread
 * @stability experimental
 */
LNV_API bool lnv_date_is_valid(LnvDate date);

/**
 * Whether `time` is a time of day. 24:00 and second 60 are not.
 * @return true if it is.
 * @ownership Value argument.
 * @thread any-thread
 * @stability experimental
 */
LNV_API bool lnv_time_is_valid(LnvTime time);

/**
 * The number of days of a month.
 * @return 28..31, or 0 if `year` or `month` is out of range.
 * @ownership Value arguments.
 * @thread any-thread
 * @stability experimental
 */
LNV_API uint32_t lnv_date_days_in_month(int32_t year, uint32_t month);

/**
 * The day of the week.
 * @return LNV_WEEKDAY_*; LNV_WEEKDAY_SUNDAY for a date that is not valid.
 * @ownership Value argument.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvWeekday lnv_date_weekday(LnvDate date);

/**
 * The day `days` days after `date`, or before it if `days` is negative.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (`date` is not valid, `out_date` is NULL), LNV_ERR_LIMIT_EXCEEDED (the
 *         result is not in the years 1..9999). `*out_date` changes only with LNV_OK.
 * @ownership Writes to caller-provided `out_date`.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_date_add_days(LnvDate date, int32_t days, LnvDate *out_date);

/**
 * The same day `months` months later, or earlier if `months` is negative. A day that the month does not have becomes its
 * last one: January 31 and one month is February 28 or 29.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED; as lnv_date_add_days.
 * @ownership Writes to caller-provided `out_date`.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_date_add_months(LnvDate date, int32_t months, LnvDate *out_date);

/**
 * The order of two points in time. The date counts first; two values without a date are compared by their time.
 * Compare with this and not with memcmp: the structures have padding.
 * @return Less than 0, 0 or greater than 0, as `a` is before, equal to or after `b`.
 * @ownership Value arguments.
 * @thread any-thread
 * @stability experimental
 */
LNV_API int lnv_date_time_compare(LnvDateTime a, LnvDateTime b);

/**
 * The number of days from `from` to `to`; negative if `to` is earlier.
 * @return Days, or 0 if one of the dates is not valid.
 * @ownership Value arguments.
 * @thread any-thread
 * @stability experimental
 */
LNV_API int32_t lnv_date_days_between(LnvDate from, LnvDate to);

/**
 * The week of ISO 8601: weeks begin on Monday, and week 1 is the one with the first Thursday of the year.
 * @param out_year Optional; the year that the week belongs to, which is another one for a few days around New Year.
 * @return 1..53, or 0 if `date` is not valid.
 * @ownership Writes to caller-provided `out_year`.
 * @thread any-thread
 * @stability experimental
 */
LNV_API uint32_t lnv_date_iso_week(LnvDate date, int32_t *out_year);

/**
 * Read a date or time in ISO 8601: "2026-12-25", "14:30", "14:30:05", "2026-12-25T14:30" or "2026-12-25T14:30:05". Nothing
 * else is accepted: no spaces, no time zone, no fractions, no years with other than four digits.
 * @param out_parts Optional; what the text had (LNV_DATE_PARTS_*). The other fields of `*out_value` are zero.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL), LNV_ERR_INVALID_DATA (anything else, a day that does not exist). The
 *         outputs change only with LNV_OK.
 * @ownership Borrows `text` for the call; it need not be NUL-terminated.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_date_time_parse(const char *text, size_t len, LnvDateTime *out_value, LnvDateParts *out_parts);

/**
 * Write what lnv_date_time_parse reads; `parts` says which of its forms. 20 bytes are enough for every form.
 * @param buf May be NULL only when `cap` is 0 and `out_len` is not NULL, to ask for the length.
 * @param out_len Optional; the length without the NUL, also with LNV_ERR_LIMIT_EXCEEDED.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (a part that is asked for is not valid, unknown or no `parts`),
 *         LNV_ERR_LIMIT_EXCEEDED (`cap` is too small).
 * @ownership Writes to caller-provided `buf`.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_date_time_to_iso(LnvDateTime value, LnvDateParts parts, char *buf, size_t cap, size_t *out_len);

/**
 * The date and time that the clock of the computer shows, in its time zone.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL), LNV_ERR_IO (the system does not say, or the year is not 1..9999).
 * @ownership Writes to caller-provided `out_now`.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_date_time_now(LnvDateTime *out_now);

/**
 * A moment in time as the clock of this computer showed it, in its time zone, or will show it: for LnvFileInfo::modified_ns and the
 * time stamps of other programs. In summer time if that applied on that day, whatever applies today. What is left of a second is cut off.
 * @param unix_ns Nanoseconds since 1970-01-01 00:00 UTC; before that, below 0.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (`out_value` is NULL), LNV_ERR_IO (the system does not say).
 * @ownership Writes to caller-provided `out_value`, only on LNV_OK.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_date_time_from_unix_ns(int64_t unix_ns, LnvDateTime *out_value);
```

和任务里列的函数一一对应：有效、每月天数、星期几、加天数、加月数、比较、相差天数、ISO 读写、ISO 周数、现在。比较只有一个，两个日期就让时间都是零。

### 3.1 写法

任务里说的是“年月日的次序和分隔”。只有次序和一个分隔符不够（实测，Windows 的短日期）：匈牙利语 `yyyy. MM. dd.` 和保加利亚语 `d.M.yyyy 'г.'` 结尾还有字，中文长日期每段后面都有字，韩语和繁体中文的上午下午在前面（`tt h:mm`）。所以写法是**一小段格式文字**，五个系统给的本来也是这种东西。

```c
/**
 * How a language writes dates. All strings are UTF-8 and never NULL.
 * The patterns are made of: yyyy (year, four digits), M MM (month), MMMM (its name), d dd (day), dddd (name of the day of
 * the week), H HH (hour 0..23), h hh (hour 1..12), mm (minute), ss (second), tt (am or pm). Two letters always write two
 * digits. Text in '...' stays as it is, '' is one quote; so do all characters that are not ASCII letters.
 * @stability experimental
 */
typedef struct LnvDateStyle {
    uint32_t size;                    /* = sizeof(LnvDateStyle) */
    LnvWeekday first_day_of_week;
    const char *months[12];           /* by itself, as in the title of a calendar: "Январь" */
    const char *months_in_date[12];   /* with a day: "января"; the same as `months` in many languages */
    const char *weekdays[7];          /* Sunday first */
    const char *weekdays_short[7];    /* for the head of a column: "Mo", "一" */
    const char *am, *pm;
    const char *date;                 /* "d.M.yyyy"; numbers only */
    const char *month_year;           /* "MMMM yyyy" */
    const char *full_date;            /* "dddd, d MMMM yyyy"; has the day of the week */
    const char *time;                 /* "H:mm" or "h:mm tt" */
    const char *time_seconds;         /* "H:mm:ss" */
} LnvDateStyle;

/**
 * The style that is used when nothing else is set: English names, ISO order ("yyyy-MM-dd", "HH:mm"), Monday first.
 * @return Pointer to constant data.
 * @ownership Static; never freed.
 * @thread any-thread
 * @stability experimental
 */
LNV_API const LnvDateStyle *lnv_date_style_default(void);

/**
 * Write `value` after `pattern`, which is one of `style` or of your own ("MMMM d").
 * MMMM takes `months_in_date` if the pattern has a day, otherwise `months`. Digits are always 0..9.
 * @param style NULL: lnv_date_style_default().
 * @param out_len Optional; the length without the NUL, also with LNV_ERR_LIMIT_EXCEEDED.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (the pattern asks for a part that is not valid, or has an unknown letter),
 *         LNV_ERR_LIMIT_EXCEEDED (`cap` is too small; `buf` then is an empty string).
 * @ownership Borrows everything for the call; writes to caller-provided `buf`.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_date_time_format(LnvDateTime value, const char *pattern, const LnvDateStyle *style,
                                       char *buf, size_t cap, size_t *out_len);
```

- `months` 和 `months_in_date` 要分开。实测：波兰语 `styczeń` / `stycznia`，俄语 `Январь` / `января`，捷克语 `leden` / `ledna`。
- `lnv_date_time_format` 不在任务的列表里。控件自己就要用它，公开出来没有额外的代码，应用列表里的日期也能和控件写得一样。它不做货币、数字和复数。
- 数字总是 0–9。Windows 给沙特阿拉伯和伊朗的是另一套数字（实测，`LOCALE_IDIGITSUBSTITUTION` = 0），1.0 不跟；以后在结构体末尾加一个字段。

## 4. Platform：`lnv_platform_date_style`

```c
/**
 * How the system writes dates in a language, always in the Gregorian calendar.
 * @param language BCP 47 ("de", "zh-CN"), or NULL for the regional settings of the user, which may be of another language
 *        than the one that the desktop is in.
 * @param out_style `size` set by the caller. Its strings are in `out_text` and live until that changes or is destroyed.
 * @param out_text Initialised by the caller; its content is replaced.
 * @return LNV_OK; LNV_ERR_NOT_FOUND (the system does not know the language) and LNV_ERR_UNSUPPORTED (the backend cannot
 *         ask), both with lnv_date_style_default() in `*out_style`; LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY,
 *         LNV_ERR_IO, LNV_ERR_WRONG_THREAD, which leave the outputs as they were.
 * @ownership Borrows `platform` and `language`; writes to the outputs of the caller.
 * @thread platform-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_date_style(LnvPlatform *platform, const char *language, LnvDateStyle *out_style,
                                          LnvStrBuf *out_text);
```

| 系统 | 来源 | 核实了什么 |
|---|---|---|
| Windows | `GetLocaleInfoEx`、`GetCalendarInfoEx(…, CAL_GREGORIAN, …)` | 实测 28 个区域；取一个语言的 29 项一共 0.002 ms |
| Linux | `newlocale`、`nl_langinfo_l`（glibc） | 实测 12 个区域，每个不到 0.1 ms |
| macOS、iOS | `CFDateFormatter` 的符号和 `CFDateFormatterCreateDateFormatFromTemplate`，`CFCalendarGetFirstWeekday` | 没有核实 |
| Android | JNI：`java.text.DateFormatSymbols`、`android.text.format.DateFormat.getBestDateTimePattern` 和 `is24HourFormat`、`java.util.Calendar.getFirstDayOfWeek` | 没有核实。NDK 里的 ICU 帮不上忙：r27 的头文件没有 `udat.h`、`udatpg.h` |
| 宿主后端 | 和所在的系统相同；Android 上没有 JNI 环境，返回 `LNV_ERR_UNSUPPORTED` | — |

每个系统都有要处理的地方：

- **Windows**：
  - 一定要指明公历。沙特阿拉伯、伊朗、泰国默认是别的历法（实测，`LOCALE_ICALENDARTYPE` 是 23、22、7），不指明就得到那种历法的格式。
  - 德语、法语、俄语、瑞典语的上午下午是空的，填 `AM`、`PM`。
  - 测了长日期的 26 个区域里有 10 个没有星期（中文、日文、俄文、英国英语等）。没有时在末尾加上 ` dddd`。
  - 一周的第一天 0 是星期一，要换算。
  - 不认识的语言也返回成功（实测，`xx-YY` 得到英文和 `MM/dd/yyyy`），所以这里不会有 `LNV_ERR_NOT_FOUND`。
- **Linux**：
  - 只有装了的语言能用，C/POSIX 是英文。带地区的标签找 `ll_RR.UTF-8`；没有地区的，先看 `LC_TIME` 是不是同一种语言，再查一张约 20 行的表（`zh` → `zh_CN`、`en` → `en_US`）。
  - 单独的月份名是 `ALTMON_*`，跟在日子后面的是 `MON_*`，和直觉相反（实测：波兰语 `ALTMON_1` = `styczeń`，`MON_1` = `stycznia`）。
  - `D_FMT` 可能带名字（沙特阿拉伯是 `%A %e %B %Y`），也可能用佛历的年（泰国的 `%Ey`）。有名字时只取年月日的次序，用 `/` 分隔；年总是公历的四位。
  - `full_date`、`month_year` 没有现成的，按次序从三种写法里选。
  - 一周的第一天是 glibc 自己加的（`_NL_TIME_FIRST_WEEKDAY`）；别的 C 库没有，用星期一。
- **两边都要**：两位的年一律写成四位；多余的空格合并。

**`LNV_EVENT_LOCALE_CHANGED`** 在 Windows 上从来不发（`KI-2111`）。`system_prefs_win32.c` 已经有收 `WM_SETTINGCHANGE` 的隐藏窗口，这次让它认出 `intl`，补上事件。

## 5. 接到界面

`lunivect/ui_pickers.h`：

```c
/**
 * How the date controls of `ui` write dates; they are laid out again. Without this call they use lnv_date_style_default().
 * The `lang` property does not change it.
 * @param style NULL: back to the default.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (a string is NULL, not UTF-8 or longer than 256 bytes; a pattern lacks a part or
 *         has an unknown letter; `date` has names), LNV_ERR_PRECONDITION (the UI can only be read now),
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD. On error the style that was there stays.
 * @ownership Copies `style` and its strings.
 * @thread ui-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_set_date_style(LnvUi *ui, const LnvDateStyle *style);
```

`lunivect/app.h`：

```c
/**
 * Let the date controls of all windows, also of those created later, write dates as the system does in `language`, and
 * follow the system when its settings change. Call it again when your program changes its own language.
 * Without this call the controls use English names and ISO order, and programs do not contain the code that asks the system.
 * @param language BCP 47, or NULL for the regional settings of the user. Pass the language of your interface if the user
 *        can choose it in your program: otherwise the names of the months may be in another language than the rest.
 * @return LNV_OK (also if the system does not know the language: the default stays, with a message in the log),
 *         LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (a UI can only be read now), LNV_ERR_OUT_OF_MEMORY,
 *         LNV_ERR_IO (the system does not answer), LNV_ERR_WRONG_THREAD. On error every window keeps the style that it had.
 * @ownership Copies `language`.
 * @thread main-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_app_set_date_language(LnvApp *app, const char *language);
```

任务里定的是“App 自动接上”。自动接要付出体积：`LnvApp` 引用了 Platform 的函数，每个程序都会带上约 4 KB 的查询代码，不管有没有日期控件。所以改成调用一次，办法和 `lnv_app_enable_drag_drop` 相同：`LnvApp` 里只有一个函数指针。之后创建的窗口、系统设置变化，仍然是 App 自动处理。

不用 `LnvApp` 的程序自己调用 `lnv_platform_date_style` 和 `lnv_ui_set_date_style`。

## 6. `Calendar`

```
   ‹      December 2026       ›
     Mo  Tu  We  Th  Fr  Sa  Su
49   30   1   2   3   4   5   6      上个月和下个月的日子用淡色
50    7   8   9  10  11  12  13
51   14  15  16  17  18  19  20
52   21  22  23  24 [25] 26  27      选中的填强调色，今天有一圈边框
53   28  29  30  31   1   2   3
 1    4   5   6   7   8   9  10      总是六行，换月时高度不变
```

### 6.1 属性

| 属性 | 类型 | 默认 | 说明 |
|---|---|---|---|
| `date` | `String` | `""` | 选中的日子，`2026-12-25`；空 = 没有。可绑定（双向） |
| `minDate`、`maxDate` | `String` | `""` | 能选的范围，含两端；空 = 不限。可绑定 |
| `today` | `String` | `""` | 空 = 系统的今天。测试、截图和按别的时区显示的应用自己给。可绑定 |
| `firstDayOfWeek` | `Enum` | `auto` | `auto`、`sunday`、`monday` … `saturday`；`auto` 按写法 |
| `showWeekNumbers` | `Bool` | `false` | 每行前面加 ISO 周数。一行的周数是这一行的星期四所在的周，所以一周从星期天开始时也只有一个答案 |

事件：`onChange`、`onValueCommitted`，用户选了一天就各发一次。

写错的文本和 `fontFeatures` 相同（`RFC-0038` §2.2）：布局文件里的字面量由编译器报错；运行时设置返回 `LNV_ERR_INVALID_ARGUMENT`，保留原来的值；绑定求出来的错误值走 `on_eval_error`。不在 `minDate`–`maxDate` 里的日期可以由程序设置，照样显示成选中，用户选不到它；`minDate` 晚于 `maxDate` 时一天也选不了。程序设置的顺序因此无关紧要。

`date` 改变时翻到那个月。没有选中的日子时显示今天所在的月，今天在范围外就显示最近的一端。

### 6.2 函数

```c
typedef uint32_t LnvCalendarDayFlags;
#define LNV_CALENDAR_DAY_DISABLED    0x01u   /* cannot be chosen; the keyboard can still go there */
#define LNV_CALENDAR_DAY_MARKED      0x02u   /* a dot below the number */
#define LNV_CALENDAR_DAY_IN_RANGE    0x04u   /* a band behind the number */
#define LNV_CALENDAR_DAY_RANGE_START 0x08u   /* filled like the chosen day; the band begins here */
#define LNV_CALENDAR_DAY_RANGE_END   0x10u

/**
 * What is special about `date`. Called for the 42 days that are shown, once when another month appears and once after
 * lnv_calendar_days_changed. It only reads: the UI cannot be changed in here.
 */
typedef LnvCalendarDayFlags (*LnvCalendarDayFlagsFn)(void *user, LnvDate date);

/**
 * Set or remove (`fn` NULL) the function that marks and disables days.
 * @param node A Calendar, or a DateTimePicker, which uses it for the calendar that it opens.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not such a control), LNV_ERR_PRECONDITION (the UI can only be read now),
 *         LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `user`; it must live as long as the function is set.
 * @thread ui-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_calendar_set_day_flags(LnvUi *ui, LnvNode node, LnvCalendarDayFlagsFn fn, void *user);

/**
 * Ask for the flags of the days again. May be called in the function itself: the next update asks again, so a program can
 * begin to load a month when it is first asked for it.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `ui`.
 * @thread ui-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_calendar_days_changed(LnvUi *ui, LnvNode node);

/**
 * Set the chosen day, as the `date` property does. Raises no event.
 * @param date NULL: none.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not a Calendar, not a valid date), LNV_ERR_PRECONDITION, LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD. On error the day that was chosen stays.
 * @ownership Borrows `date` for the call.
 * @thread ui-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_calendar_set_date(LnvUi *ui, LnvNode node, const LnvDate *date);

/**
 * Read the chosen day.
 * @param out_date All zero if none is chosen.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership Writes to caller-provided `out_date`.
 * @thread ui-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_calendar_get_date(const LnvUi *ui, LnvNode node, LnvDate *out_date);
```

选日期范围由应用用这几个标志画：在 `onChange` 里记下第一天和第二天，调用 `lnv_calendar_days_changed`。

### 6.3 换月、换年

点标题换到这一年的 12 个月，再点换到 12 年（3 列 4 行，标题 `2016 – 2027`），点一格回到下一层。`‹ ›` 在三层里分别走一个月、一年、12 年。到了 `minDate`、`maxDate` 或 1 年、9999 年就停用。

### 6.4 键盘

焦点在控件上，控件里有一个“当前的日子”。方向键只移动它，不改变选择。

| 键 | 日 | 月、年 |
|---|---|---|
| 左、右 | 前后一天；从右到左时跟画面走 | 前后一格 |
| 上、下 | 前后一周 | 上下一行 |
| Home、End | 这一行的第一天、最后一天 | 第一格、最后一格 |
| PageUp、PageDown | 前后一个月 | 前后一页 |
| Shift+PageUp、Shift+PageDown | 前后一年 | — |
| Ctrl+Home | 今天 | — |
| Ctrl+上 | 换到月，再按换到年 | |
| Ctrl+下 | — | 进入当前的一格 |
| 回车、空格 | 选中这一天 | 进入这一格 |

跨到别的月就翻页。移到 `minDate`、`maxDate` 为止。停用的日子可以停在上面，这样读屏能读出它停用，按回车没有反应。滚轮只在有焦点时换月，触控板的零碎滚动先攒着（同 `SpinBox` 的 `wheel_rest`）。

### 6.5 画法和代价

- 控件自己画所有格子，没有子节点。数字 1–31、星期、标题的排版各缓存一次，换月只重排标题；空闲和鼠标移动时不分配内存。
- 格子的高是 `control.height`（24 / 28 / 36 DIP），宽比高多 8 DIP。正常密度下整个控件宽 252 DIP，加周数 284。
- 鼠标指着的那一格用 `color.surfaceHover` 填底，按下时用 `color.surfacePressed`。字和底的对比度不到 3 时，字、描边和小点换成 `color.accentText`：高对比主题里这两种底是亮青色和黄色，白字看不清。日期时间框的按钮也一样。
- 今天在每次布局和获得焦点时重新取，另外定一个到下一个零点的计时器；看不见时不定。
- 只用现有的主题令牌，不加主题规则（规则会进每个程序）。

## 7. `DateTimePicker`

```
┌────────────────────────────┐
│ 25.12.2026  14:30        ▾ │      按写法分段，当前的段填强调色
└────────────────────────────┘
│  Calendar                  │
│  ┌──────────────┐          │      parts = dateTime 时，下面是一个
│  │ 14:30      ▴▾│          │      parts = time 的 DateTimePicker
```

### 7.1 属性

| 属性 | 类型 | 默认 | 说明 |
|---|---|---|---|
| `dateTime` | `String` | `""` | 值，形式由 `parts` 定；空 = 没有。可绑定（双向） |
| `minDateTime`、`maxDateTime` | `String` | `""` | 和 `dateTime` 同样的形式；`parts = dateTime` 时也可以只写日期，表示那一天的开头或结尾。可绑定 |
| `parts` | `Enum` | `date` | `date`、`time`、`dateTime` |
| `showSeconds` | `Bool` | `false` | 多一段秒 |
| `allowEmpty` | `Bool` | `false` | 用户能不能清空。程序总是可以 |
| `open` | `Bool` | `false` | 弹出层开着；和 `ComboBox` 同名同义。可绑定（双向）。`parts = time` 没有弹出层，设成 `true` 没有作用；以后 `parts` 改成有日期的，也不会自己打开，要先设 `false` 再设 `true` |
| `today`、`firstDayOfWeek`、`showWeekNumbers` | | | 交给弹出的 `Calendar`；`today` 也是空的时候第一次编辑的起点 |

`dateTime` 写出来的形式固定：`parts` 有时间时到分，`showSeconds` 时到秒。读的时候宽一些：完整的 `2026-12-25T14:30:05` 在三种 `parts` 下都接受，只取要的部分。缺了需要的部分是写错，返回 `LNV_ERR_INVALID_ARGUMENT`；但 `parts` 还没有设过（或者是绑定的）时先收下，当作没有值，设了 `parts` 再读一次。所以布局文件里 `parts` 写在 `dateTime` 前面还是后面都行（实现时改的：原来写的是一律报错，那样 `dateTime = "14:30"; parts = "time"` 会失败）。

### 7.2 函数

```c
/**
 * Set the value, as the `dateTime` property does. The parts that the control does not show are ignored. Raises no event.
 * @param value NULL: none.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not a DateTimePicker, a part that it shows is not valid),
 *         LNV_ERR_PRECONDITION (the UI can only be read now), LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY,
 *         LNV_ERR_WRONG_THREAD. On error the value that was there stays.
 * @ownership Borrows `value` for the call.
 * @thread ui-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_date_time_picker_set_value(LnvUi *ui, LnvNode node, const LnvDateTime *value);

/**
 * Read the value, without what the user has begun to type.
 * @param out_value The parts that the control does not show are zero.
 * @param out_has_value false: there is none, and `*out_value` is zero. Midnight is a value.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership Writes to the outputs of the caller.
 * @thread ui-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_date_time_picker_get_value(const LnvUi *ui, LnvNode node, LnvDateTime *out_value,
                                                 bool *out_has_value);
```

### 7.3 按段编辑

段从写法的 `date`、`time` 拆出来，中间的字照画。没有值时每段画 `–`，不需要翻译。

还没有确认的内容只存在“正在打的段”里，`dateTime` 不动。`KI-2008`、`KI-2013` 的教训是：不要为了“退回去”另存一份值，会有很多地方忘了更新它。

| 用户做什么 | 结果 |
|---|---|
| 打数字 | 写进当前的段。段满了，或者再打一位一定超出（月份打 `3`），就确认这一段并走到下一段 |
| 上、下；在段上滚轮 | 加减 1，到头绕回来，不进位；分钟从 59 到 00 时小时不变 |
| PageUp、PageDown | 年 10，月 3，日 7，时 6，分和秒 10 |
| Home、End | 这一段的最小、最大 |
| 左、右 | 上一段、下一段；从右到左时跟画面走 |
| 打 `/ . : -` 或空格 | 确认这一段，走到下一段 |
| `A`、`P`，或写法里上午下午的第一个字 | 换上午、下午 |
| 退格、Delete | 清空这一段 |
| 回车、失去焦点 | 确认 |
| Esc | 丢掉正在打的段；没有正在打的段时不处理，留给外面的对话框 |
| F4、Alt+下 | 打开；在开着时关上 |
| Tab | 离开控件，不在段之间走 |

确认一段时：

1. 其余的段都有内容，合起来是一个在 `minDateTime`–`maxDateTime` 之间的日期：写入 `dateTime`，发 `onChange`。现在还不是（2 月里打了 31，或者先打的日子早于 `minDateTime`）就等着，后面的段打完再看；按上、下，回车或失去焦点时取月末，再夹到范围里。（实现时改的：原来每段都立刻取月末、立刻夹，想在 2 月 10 日上打 `31.01` 会得到 1 月 28 日。）
2. 还有空的段：等着。原来没有值时，第一次按上、下会用今天和现在填好其余的段。
3. 失去焦点时仍有空的段：`allowEmpty` 并且全是空的，就清空；否则恢复原来的值。程序给的值可以在范围外面，放弃编辑和弹出层里的 Esc 都原样恢复，不夹。

年份只打了一两位时，取最多往后 20 年的那一个：2026 年打 `46` 是 2046，打 `47` 是 1947。

`onValueCommitted`：上下键和滚轮每一步一次（同 `SpinBox`）；打字在回车或失去焦点时一次，值没有变就不发。程序在 `onChange` 里改了值（例如凑整到 15 分钟）也照样发。

`parts = time` 没有日历可弹，末尾画 `SpinBox` 那样的一对加减钮，作用于当前的段，按住会连续走。

### 7.4 弹出层

`LNV_POPUP_BELOW`，点外面和 Esc 关闭。打开时焦点进 `Calendar`，关闭后回到框里。内容第一次打开时才创建。

| | 选一天 | 关闭（点外面、Tab、再按按钮、窗口失去焦点） | Esc |
|---|---|---|---|
| `parts = date` | 写入，发 `onChange` 和 `onValueCommitted`，关闭 | 不变 | 不变 |
| `parts = dateTime` | 写入日期，时间不变，发 `onChange`；弹出层留着，还能调时间 | 和打开时不同就发 `onValueCommitted` | 回到打开时的值；中途改过就发 `onChange` |

`parts = dateTime` 要记住打开时的值，这是唯一一份备份。弹出层开着时程序写了 `dateTime`，就用新值替换备份，所以 Esc 不会盖掉程序写的值。时间框里还有正在打的数字时，第一次 Esc 只丢掉数字。弹出层里的时间框每次改动只发 `onChange`，确认等到关闭时一起发。

## 8. `ColorPicker` 和 `ColorWell`

### 8.1 属性和函数

| 属性 | 类型 | 默认 | 说明 |
|---|---|---|---|
| `color` | `Color` | `#000000` | 可绑定（双向）、可动画 |
| `showAlpha` | `Bool` | `false` | 多一条透明度，十六进制是 8 位。`false` 时保留写入的透明度，不能编辑 |
| `open` | `Bool` | `false` | 只有 `ColorWell` 有 |

两个控件的事件都是 `onChange`、`onValueCommitted`。

```c
#define LNV_COLOR_PICKER_MAX_SWATCHES 64u

/**
 * The row of colours to choose from, such as those of the document. None at first.
 * @param node A ColorPicker, or a ColorWell, which uses them for the panel that it opens.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not such a control, `colors` is NULL with a count), LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_PRECONDITION (the UI can only be read now), LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY,
 *         LNV_ERR_WRONG_THREAD. On error the colours that were there stay.
 * @ownership Copies `colors`.
 * @thread ui-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_color_picker_set_swatches(LnvUi *ui, LnvNode node, const LnvColor8 *colors, uint32_t count);
```

### 8.2 面板

从上到下：饱和度明度平面 240×160 DIP，色相条 14，透明度条 14（可选），色块 20×20 一行排满就换行（可选），最后一行是当前颜色和十六进制输入框。宽度可以拉大，平面跟着变宽。

平面是一张 2×2 的图（白、色相、黑、黑）放大画出来，只取四个像素中心之间的部分。比较过两种画法（实测，软件设备，256×180，四种色相，和公式逐像素比较）：

| 画法 | `RGBA8_UNORM`（默认的交换链格式） | `RGBA8_UNORM_SRGB` |
|---|---|---|
| 两层渐变 | 最大差 1.7/255，平均 0.3 | **最大差 74/255**，平均 31–34 |
| 一张 2×2 的图放大（白、色相、黑、黑，取四个像素中心之间） | 最大差 1.8/255，平均 0.6 | 最大差 1.9/255，平均 0.6 |
| 色相条，7 个色标 | 最大差 1.0/255 | 最大差 1.0/255 |

两层渐变不用：`_SRGB` 和浮点格式的目标在线性空间混合，第二层就不对了。

图在色相改变时用 `lnv_render2d_image_update` 更新，**不在画的时候更新**：它要到下一次 `lnv_render2d_begin` 才上传，画的时候再更新，拖动色相条时平面会慢一帧。控件第一次画之前创建；设备丢失后重建，办法同 `ui_icons.c` 看设备的代数。没有 `Render2D` 的界面（只做布局的测试）不创建。

透明度条和当前颜色下面垫一层方格，用小矩形画，不需要图片。

### 8.3 色相不丢

控件里存的是浮点的 H、S、V、A，`color` 是 8 位的结果。

- 拖平面只改 S、V，拖色相条只改 H。
- 写入 `color` 时，先看它是不是等于现在的 HSV 取整的结果，等于就什么也不动。绑定把同一个颜色写回来属于这种情况。
- 不等于才换算。新颜色是灰的，保留原来的 H；是黑的，保留 H 和 S。

### 8.4 操作

焦点依次停在平面、色相条、透明度条、色块、十六进制框；Shift+Tab 反过来。

| 键 | 平面 | 色相条、透明度条 | 色块 |
|---|---|---|---|
| 左、右 | 饱和度 ±1% | 色相 ±1°，透明度 ±1% | 上一个、下一个 |
| 上、下 | 明度 ±1% | 同左、右 | 上一行、下一行 |
| Shift + 方向键 | ±10% | ±10 | — |
| PageUp、PageDown | 明度 ±10% | ±10 | — |
| Home、End | 饱和度 0、100% | 两端 | 第一个、最后一个 |
| 回车、空格 | — | — | 选这个颜色 |

- 拖动时每次变化发 `onChange`，松开发一次 `onValueCommitted`；键盘每一步两个都发，和 `Slider` 相同。拖动中按 Esc 回到按下时的颜色。拖动中控件被停用，或者程序把 `showAlpha` 改成假时，已经改掉的留着，照样确认一次：停用时在下一次更新里（框架取消拖动），`showAlpha` 时在松开时。另一根手指接着拖别的滑块时，前一根的先确认。
- 十六进制接受 `#RGB`、`#RRGGBB`，`showAlpha` 时还有 `#RRGGBBAA`，`#` 可以省略。回车或失去焦点时确认，写错就恢复原来的文字。读十六进制的函数从 `PropertyGrid` 挪到 `widget_common.c`，两处共用。

### 8.5 `ColorWell`

默认 44 DIP 宽，高是 `control.height`；画当前颜色，半透明时垫方格。按下、空格、回车、Alt+下打开 `ColorPicker`。

弹出层开着时颜色随时写入并发 `onChange`，这样文档里能马上看到效果；**关闭时**和打开时不同才发一次 `onValueCommitted`，应用据此记一步撤销。Esc 回到打开时的颜色，中途改过就发 `onChange`，不发 `onValueCommitted`。备份的规则和 §7.4 相同。

## 9. `FontPicker`

### 9.1 列出字族：`lunivect/text.h`

```c
typedef struct LnvFontFamilyList LnvFontFamilyList;

typedef uint32_t LnvFontFamilyFlags;
#define LNV_FONT_FAMILY_APP 0x1u      /* from the sources of the collection, not of the system */

typedef struct LnvFontFamilyInfo {
    uint32_t size;                    /* = sizeof(LnvFontFamilyInfo) */
    LnvFontFamilyFlags flags;
    const char *name;                 /* to store and to pass as a font family; does not depend on the language */
    const char *local_name;           /* to show; the same as `name` if the font has none in the language */
} LnvFontFamilyInfo;

/**
 * List the font families that `collection` can use: those of its sources first, then those of the system, each part sorted
 * by the name to show, every name once. It does not load the fonts of the system.
 * @param lang BCP 47 language of `local_name`; NULL: the default language of the engine.
 * @return LNV_OK (also if there are none), LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO.
 * @ownership Caller owns `*out_list`; destroy with lnv_font_family_list_destroy. It does not refer to `collection`.
 * @thread any
 * @stability experimental
 */
LNV_API LnvResult lnv_font_family_list_create(LnvFontCollection *collection, const char *lang,
                                              LnvFontFamilyList **out_list);

/**
 * The number of families.
 * @return Count; 0 for NULL.
 * @ownership Borrows `list`.
 * @thread any
 * @stability experimental
 */
LNV_API uint32_t lnv_font_family_list_count(const LnvFontFamilyList *list);

/**
 * One family.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL, `index` out of range, `size` too small).
 * @ownership The strings live as long as `list`.
 * @thread any
 * @stability experimental
 */
LNV_API LnvResult lnv_font_family_list_get(const LnvFontFamilyList *list, uint32_t index, LnvFontFamilyInfo *out_info);

/**
 * Destroy a list. Accepts NULL.
 * @return None.
 * @ownership Consumes `list`.
 * @thread any
 * @stability experimental
 */
LNV_API void lnv_font_family_list_destroy(LnvFontFamilyList *list);

/**
 * Whether the letters of `face` are pictures, as in Wingdings: its own name is not readable in it.
 * @return true for a font of symbols; false for NULL.
 * @ownership Borrows `face`.
 * @thread any
 * @stability experimental
 */
LNV_API bool lnv_font_face_is_symbol(const LnvFontFace *face);

#define LNV_FONT_COLLECTION_OWN_SYSTEM_FONTS 0x2u  /* fonts of the system that it loads go when it goes (for previews);
                                                      otherwise the engine keeps them */
```

| 后端 | 怎么列 | 时间 | 后台线程 |
|---|---|---|---|
| Windows | `IDWriteFontCollection` 的每个字族取 `GetFamilyNames` | 实测 297 个 **0.54 ms**（引擎已经建好字体集合，那一步 2.9 ms） | 可以：DirectWrite 的共享工厂能多线程用 |
| Linux | `FcFontList` 取 `FC_FAMILY`、`FC_FAMILYLANG` | 实测 7 个 0.02 ms；几百个时没有核实 | 持后端现有的锁 |
| macOS、iOS | `CTFontManagerCopyAvailableFontFamilyNames`（iOS 用 `CTFontCollection`） | 没有核实 | 没有核实 |
| Android | 引擎已经读好的 `fonts.xml` 表：有名字的字族，加上只能按文件名找的那些 | 在内存里，没有测 | 表建好后只读 |
| 桩 | 只有应用的字体 | — | 可以 |

- `name` 必须能找回同一个字体，所以各后端给的是自己能匹配的名字：Windows 是英文名；Linux 也是英文名，没有英文名时是第一个 `FC_FAMILY`（起草时匹配只认第一个，修好 KI-2120 以后任何一个名字都能匹配）；Android 是表里的名字，不是字体文件里写的。
- 297 个里有 21 个另有中文名（`Microsoft YaHei` / `微软雅黑`）。文档里存英文名，换一台语言不同的电脑也能打开；列表显示和筛选两个都用。
- 等宽、符号这些性质不放进列表：实测全部问一遍要 61 ms，是列名字的一百多倍。符号字体在加载之后判断，不用再读文件：有 (3,0) 字符表，或 PANOSE 的族类是 5。实测和 DirectWrite 的 `IsSymbolFont` 一致：同样的 12 个字族，不多不少。
- `fontFamily` 属性是一个列表（`"A, B"`），名字里有逗号或等于 `serif` 这类通用名时要加引号。总是写成 `"\"名字\""` 就不会错；297 个里没有带引号的名字。

### 9.2 内存

引擎把用过的字体文件整个留在内存里，直到引擎销毁（`KI-2113`）。实测：每个名字用自己的字体排一次，从头滚到尾增加 **487 MB**；每行中位 1.8 ms，十分之一超过 28 ms，最慢 142 ms（一个大的中文字体）。“只加载看得见的行”只管开头，滚动照样会全部加载。所以：

1. 预览用单独的集合，带 `LNV_FONT_COLLECTION_OWN_SYSTEM_FONTS`。没有这个标志不行：现在由集合加载的系统字体总是记在引擎的系统集合上（`font_match.c:388`）。
2. 每加载 24 个字族换一个新集合，旧的在用它的最后一行消失时释放。内存因此只和看得见的行数有关。弹出层关上就全部释放。
3. 集合释放时，把只剩缓存引用的文件从后端的文件缓存里去掉（`KI-2113` 第 1 条）。
4. 应用自己的字体已经在内存里，直接用界面的集合。

加载放在一个后台线程上，不占界面的时间：第一次打开时创建只有一个线程的 `LnvJobPool`，和 `LnvImageProvider` 自带线程池的做法相同，因为 `LnvApp` 的上下文默认没有工作线程。线程做完排版，界面线程拿到结果再换上；在那之前这一行用界面字体。只排看得见的行，滚走的取消。不能开线程的平台在界面线程上加载，每帧加载到 4 ms 就停，至少一个。关闭弹出层不等正在读的那个字体，控件销毁时才等。

### 9.3 复用 `ComboBox`

| | A. 里面放一个 `ComboBox`，开一个内部的口子 | B. 用 `ListView` 和 `TextField` 另写 |
|---|---|---|
| 新代码 | 约 650 行，`ComboBox` 里加约 90 行 | 约 1500 行 |
| 体积（没用 `ComboBox` 的程序） | 自己约 11 KB，加 `ComboBox` 57 KB | 自己约 26 KB |
| 体积（已经用了 `ComboBox`） | 约 11 KB | 约 26 KB |
| 两种办法都要带上的 | `ListView` 52 KB，`TextField` 34 KB（含和 `TextArea` 共用的部分） | 同左 |
| 弹出、筛选、Esc、读屏、从右到左 | 都是现成的，改错一次两处都好 | 重写一遍；`KI-2000`、`2008`、`2013`–`2015` 都是在这里出的错 |

选 A。有字体菜单的程序几乎都有下拉框。

内部的口子放在 `widget_common.h`，不公开：

```c
typedef struct LnvWcbExtra_ {
    void *user;
    /* Instead of the items of the box. The text stays until the next lnv_wcb_set_extra_. */
    uint32_t (*count)(void *user);
    const char *(*text)(void *user, uint32_t index, size_t *out_len);
    /* Instead of the prefix comparison. */
    bool (*matches)(void *user, uint32_t index, const char *typed, size_t len);
    /* Instead of the Text in a row: a node that the owner draws. `index` UINT32_MAX: the row shows nothing now. */
    LnvResult (*row_create)(void *user, LnvUi *ui, LnvNode *out_node);
    void (*row_bind)(void *user, LnvUi *ui, LnvNode node, uint32_t index);
    void (*before_open)(void *user, LnvUi *ui);   /* not while the user is typing */
    void (*open_changed)(void *user, LnvUi *ui, bool open);
} LnvWcbExtra_;
/* `index`: the chosen item. Call it again when the items are others. */
LnvResult lnv_wcb_set_extra_(LnvUi *ui, LnvNode combo, const LnvWcbExtra_ *extra, int32_t index);
```

（实现时加的：`count` 和 `text`，因为给 `ComboBox` 设 `items` 要把所有名字再复制一份，应用的事件里还会看到它；`before_open` 用来重新列字体，`open_changed` 用来开始和放掉预览。）

- 筛选：`name` 或 `local_name` 里任意位置出现打的字，不分大小写。`ComboBox` 现在只比开头，`Yahei` 找不到 `Microsoft YaHei`。大小写折叠用 `CommandPalette` 已有的函数，挪到 `widget_common.c`。
- 行里的节点是 `Canvas`，画自己的排版结果。普通的 `Text` 不行：它总是用整个界面的字体集合，字体就留在引擎里了。

### 9.4 属性

| 属性 | 类型 | 默认 | 说明 |
|---|---|---|---|
| `family` | `String` | `""` | 选中的字族，`LnvFontFamilyInfo::name`；空 = 没有。可绑定（双向） |
| `placeholder`、`maxDropdownHeight`、`open` | | | 同 `ComboBox` |

- 选了一个就发 `onChange` 和 `onValueCommitted`。方向键在列表里走动时不发。
- 键盘、触摸、Esc 都和可以筛选的 `ComboBox` 相同。
- `family` 不在这台电脑上：照样显示名字，不清空也不改写，打开别人的文档不会丢掉设置。
- 每行高 32 DIP，字太高的字体按行裁剪，不缩小。
- 这台电脑没有的 `family` 排在列表最前面，选了别的以后还能选回来；下次打开列表时去掉。
- 读屏看到的是里面的 `ComboBox`（`accessibleName` 等交给它），`FontPicker` 自己的节点不在语义树里（`LNV_UI_NODE_FLAG_FRAME`）。
- `lang` 改变时，或者设 `family` 时还没有挂到有 `lang` 的地方：下一帧换成那种语言的名字。
- 列表在每次打开时重新列。Windows 的字体集合在引擎创建时取一次，程序运行中新装的字体要重启才有，匹配也是如此。

没有控件专用的 C 函数。

## 10. 共同的规则

### 10.1 事件

- 只有用户操作才发事件；程序写属性、调用函数都不发。销毁也不发：打了一半的字跟着控件一起没了，不写进绑定的模型（还有一个例外，见 KI-2125 第 3 点）。
- 处理函数里可以销毁节点、关闭弹出层、改属性。每次派发之后都重新取节点和状态。
- 弹出层和里面的子控件（日历、时间框、颜色面板、`ComboBox`、输入框）的事件不冒到应用；应用只收到外面那个控件的。
- 写入属性时不发自己的通知（现有的 `internal_prop_write` 办法）。

### 10.2 内存不足

先备齐再替换；失败就保持原样。

| 情况 | 结果 |
|---|---|
| `lnv_node_create` | 返回错误，没有节点 |
| 写属性、`set_date`、`set_value`、`set_swatches`、`set_date_style` | 返回错误，值、画面和弹出层都不变（`prop_refused` 的现有办法） |
| `lnv_app_set_date_language` 有多个窗口 | 先给每个窗口准备好再一起换上，任何一个失败就都不换 |
| 用户点按钮打开弹出层 | 不打开，日志里一条警告；再点一次重试。程序写 `open = true` 时返回错误 |
| 用户选了一天、拖到一个颜色 | 值不变，不发事件 |
| 预览字体加载失败 | 那一行一直用界面字体 |
| 画的时候排版失败 | 这一帧少画那几个字，下一帧再试（现有的行为） |

### 10.3 读屏

现有的角色够用，不加新角色，`a11y_win32.cpp` 不用改。

| 部分 | 角色 | 内容 | Windows UIA |
|---|---|---|---|
| 日历 | `LIST`，名字是标题 | 子项：上一页、标题、下一页（`BUTTON`），格子 | `List` + `Selection` |
| 一天 | `LIST_ITEM` | 名字是写法里的完整日期（`dddd, d MMMM yyyy`），是今天就再加“Today”；状态 `SELECTED`、`DISABLED`、`FOCUSED`；`pos_in_set` 是几号；填好行列号 | `ListItem` + `SelectionItem`；停用是 `IsEnabled = false` |
| 日期时间框 | `TEXT_FIELD`，动作 `EXPAND`、`COLLAPSE` | 值是显示的文字；当前的段是选区，换段时读屏读出它；可以写入 ISO 文本 | `Edit` + `Value` + `Text` + `ExpandCollapse` |
| 颜色平面 | 两个 `SLIDER`：饱和度、明度 | 0–100，步长 1，`45%`；焦点落在最后动过的那个 | `Slider` + `RangeValue` |
| 色相、透明度 | `SLIDER` | 0–360，0–100 | 同上 |
| 色块 | `BUTTON` | 名字是十六进制 | `Button` + `Invoke` |
| `ColorWell` | `BUTTON` + `EXPAND` | 名字由应用给，值是十六进制 | `Button` + `Invoke` + `ExpandCollapse` |
| `FontPicker` | `COMBO_BOX` | 同 `ComboBox`，读 `local_name` | 同 `ComboBox` |

- UIA 的 `Calendar` 类型要求 `Grid`，桥里还没有（`KI-2112`）。用列表时，每一天都能读全、能选；少的是读屏自己的表格浏览命令，控件的方向键不受影响。桥补上 `Grid` 之后改成表格，节点的编号和名字不变。
- 一天的编号按日期算（16 + 从公元 1 年起的天数），翻页后同一天还是同一个编号。
- 点 `‹ ›` 换月时用 `lnv_ui_semantic_announce` 报新的标题；键盘换月时焦点落到新的一天，那一天的名字里有月份，不再报。
- macOS、iOS、Android 的桥是 `T7-A11Y-01`，用同一棵语义树。

### 10.4 从右到左

- 日历的列、`‹ ›` 和左右键反过来。框里的按钮在左边。
- 框里的日期和时间各自从左到右排，两块的次序反过来。和 Windows 阿拉伯语界面的实际排列是不是一样，没有核实。
- 颜色平面、色相条、透明度条不反：它们是一张图，左右键跟着图走。面板里的其他内容反。
- 弹出层靠锚点的右边。`KI-2110` 在这次改掉，菜单和下拉框也一起变对。

### 10.5 触摸

- 平面和两条滑块按下就抓住指针，两个方向都归自己；`RFC-0025` §8.2 的归属规则实现时（`T7-TOUCH-01`，还没开始），它们登记成“接受拖动”，外面的滚动容器不抢。`ui_drag.c` 的 `lnv_uidrag_is_busy_` 也要加上 `ColorPicker`。
- 日历的格子在触摸密度下是 44×36 DIP，格子之间没有空隙，点到哪格算哪格。滑动换月等手势做好再加。
- 时间用弹出层里的加减钮调，不需要键盘。点到段上时弹出数字键盘；手指点按钮、在日历里选一天不弹（在手机上试过之后加的：弹出层关闭后焦点回到框里，键盘会跟着出来）。

### 10.6 内置文字

| 编号 | 英文 | 用在 |
|---|---|---|
| 12 `LNV_UI_STR_TODAY` | `Today` | 一天的名字后面 |
| 13 `LNV_UI_STR_PREVIOUS` | `Previous` | `‹` |
| 14 `LNV_UI_STR_NEXT` | `Next` | `›` |
| 15 `LNV_UI_STR_SATURATION` | `Saturation` | 平面 |
| 16 `LNV_UI_STR_BRIGHTNESS` | `Brightness` | 平面 |
| 17 `LNV_UI_STR_HUE` | `Hue` | 色相条 |
| 18 `LNV_UI_STR_OPACITY` | `Opacity` | 透明度条 |
| 19 `LNV_UI_STR_HEX_COLOR` | `Hex color` | 输入框的名字 |

只有八个，都只给读屏，画面上没有内置文字。8–11 在分支 `claude/T5-REF-01-list-reorder` 里用了，要等它先合并。时间的加减钮用已有的 `LNV_UI_STR_SPIN_INCREMENT`、`DECREMENT`。

### 10.7 线程

除了 Core 和 Text 里标着 `any` 的函数，都只能在界面线程调用。后台线程只加载预览字体，不碰 `LnvUi`。`LnvCalendarDayFlagsFn` 在界面线程、界面只读时调用（`docs/decisions/2026-12-24-formatters-only-read.md`）。

### 10.8 上限

| | 上限 |
|---|---|
| 年份 | 1–9999 |
| 写法里每段文字 | 256 字节 |
| 色块 | 64 |
| 列出的字族 | 65 536，多的不列 |
| 字族名 | 127 字节，和引擎现有的相同，更长的不列 |

## 11. 体积

x64、MSVC Release，代码加只读数据。现有控件每行 16–21 字节（量的是目标文件）：`widget_spin_box.c` 747 行 12.1 KB，`widget_text_field.c` 1630 行 25.3 KB，`widget_combo_box.c` 2751 行 57.2 KB。`RFC-0040` 把行数估低了约三倍，所以这里的行数是照同类控件的实际行数取的。

| 部分 | 预算 | 实测（2026-12-25，链接映射） |
|---|---|---|
| 有界面、但不注册任何一个控件的程序 | **约 1 KB** | `hello-ui.exe` 大了 2 KB：日期 1.5 KB，颜色和字体 0.5 KB |
| Core 日期和写法 | 6 KB，各函数用到才链接 | 6.6 KB |
| Platform 的写法 | 4 KB，调用了才链接 | 9.8 KB，另有界面里存写法的 1.8 KB |
| 列出字族 | 3 KB | 6.1 KB |
| `Calendar` | 24 KB | 20.8 KB |
| `DateTimePicker` | 24 KB，加 `Calendar` | 26.6 KB |
| `ColorPicker` | 20 KB，加 `TextField` | 19.5 KB |
| `ColorWell` | 8 KB，加 `ColorPicker` | 5.0 KB |
| `FontPicker` | 11 KB，加 `ComboBox` | 12.4 KB |
| 五个全部注册 | **约 100 KB**，另外是它们带上的 `ComboBox`、`ListView`、`TextField` | 97 KB，含 Core 日期和列出字族 |

列出字族超出一倍：按读者的语言选名字（语言、地区、简繁）和从应用自己的字体文件里读本地名字，起草时没有算进去，只有用到 `FontPicker` 或者调用 `lnv_font_family_list_create` 的程序才有。`FontPicker` 多出的是预览换集合、取消和没有线程时的那一条路。`ComboBox` 开了内部的口子，但取条目的两个函数不再到处内联，反而小了 1.4 KB。

日期那一半超过预算的有三项。Platform 的写法超得最多：把系统的格式文字转成 §3.1 的记号，再逐个核对名字，起草时没有算进去；只有调用 `lnv_app_set_date_language` 的程序才有这一份。`hello-ui` 加上两个日期控件和系统的写法，`.exe` 一共大 74 KB。

0 做不到，差在现有的登记方式上：`ui_registry.c` 有一张所有内置控件和属性的名字表，每个有界面的程序都带着。5 个控件、15 个新属性名是 20 项，约 520 字节；8 段内置文字约 140 字节；App 里的几个判断和 Windows 上补发的事件约 200 字节。没有新事件，没有新主题规则。每个 `LnvUi` 在堆上多 136 字节（文字的覆写表和写法的指针）。要到 0 得让名字表按控件拆开，那会改动每个控件的登记，不放在这里。

不用界面的程序是 0。

检查：和 `check_drag_zero_link.py` 一样读链接映射，`hello-ui` 和 `layout-demo` 里不能出现 `lnv_date_`、`lnv_platform_date_style`、五个控件的内部函数和 `lnv_font_family_list_`。例外：读 `.lnvl` 的程序（`layout-demo`）要检查布局里写的日期，所以有 Core 的 `lnv_date_time_parse`、`lnv_date_is_valid`、`lnv_date_days_in_month` 三个函数，它们不带别的。

## 12. 不做的，和以后能加的

**1.0 不做**：屏幕取色、农历和其他历法、时区、日期范围控件、色轮、CMYK、在 `PropertyGrid` 里接入这些控件。

1.0 之后只能在末尾加（`RFC-0021`）。下面这些都不用改已有的接口：

| 以后要的 | 怎么加 |
|---|---|
| 日期范围控件 | 新控件，里面用 `Calendar` 和现有的标志 |
| 农历、节日等每天的第二行字 | `lnv_calendar_set_day_text`，新函数；新属性 `showDayText` |
| 选择时用别的历法 | `Calendar` 的新枚举属性，默认公历；`date` 仍是公历的 ISO 文本 |
| 时区 | `LnvDateTime` 不变，另加带时区的类型和函数 |
| 本地数字、短的月份名 | `LnvDateStyle` 末尾的字段，用 `size` 判断 |
| 分钟步长、固定 12 或 24 小时、只读 | `DateTimePicker` 的新属性 |
| 只选年月 | `parts` 的新枚举值 |
| 屏幕取色 | Platform 的新函数；`ColorPicker` 的新属性打开那个按钮 |
| 色轮、RGB 和 HSL 数字框 | `ColorPicker` 的新枚举属性 |
| CMYK、广色域、HDR | 新的属性类型和控件；`color` 仍是 8 位的 sRGB |
| 用户往色块里加颜色 | 新属性和新事件 |
| 只列等宽字体、分组、最近用过的 | `FontPicker` 的新属性；`LnvFontFamilyFlags` 的新位 |
| 选粗细和斜体 | 新控件或新属性；`family` 不变 |

和 Qt 对照：`QCalendarWidget`、`QDateTimeEdit`、`QColorDialog`、`QFontComboBox` 的常用功能都有。没有的是 `QFontDialog`（字号、样式和预览放在一个对话框里，应用用 `FontPicker` 加 `SpinBox` 搭）和 `QColorDialog` 的屏幕取色。

## 13. 测试

都不开窗口，不看系统的语言和时间：`today` 固定，写法用默认的或测试自己给的。

### 13.1 单元测试

1. **日期**：每一天和参照实现（逐日累加）比较，1–9999 全部 3 652 059 天；加减月、闰年（1900、2000）、ISO 周数的年初年末；`parse(to_iso(x)) == x`；写错的文本每种一例；`format` 的每个记号、引号、缓冲区差一个字节。
2. **写法**：Windows 读 26 个区域，检查公历、上午下午不空、`full_date` 有星期；Linux 用纯函数测 `D_FMT` 的转换（CI 上只有 `C`，把实测的 12 个区域的数据写进测试）；`lnv_ui_set_date_style` 的每种拒绝；`WM_SETTINGCHANGE` 的 `intl` 变成一次事件。
3. **`Calendar`**：键盘表的每一格，两种方向；换月、换年、两端停住；标志只在换月和通知后各取一次；回调里改界面被拒绝；零点换今天；双向绑定。
4. **`DateTimePicker`**：每种写法的分段（中文、匈牙利语、韩语的上午下午在前、保加利亚语的结尾）；打字、绕回、月末；没有确认的内容不进属性；§7.4 的两行三列；弹出层开着时程序写入再按 Esc；处理函数里销毁节点。
5. **`ColorPicker`、`ColorWell`**：拖到灰和黑再拖回来，色相不变；同一个颜色写回来不动；4096 种颜色转成 HSV 再转回来相同；一次打开只有一次 `onValueCommitted`；Esc。
6. **`FontPicker`**：用测试字体的集合（`NO_SYSTEM`），列表的次序、去重、两种名字、筛选；滚过 200 个假字族之后，活着的集合不超过两个，关闭后是零；符号字体用界面字体；线程还在加载时关闭、销毁。`text` 里另测释放集合之后文件缓存变小。
7. **弹出层**：`KI-2110`，从右到左时靠右边，菜单、下拉框、三个新控件各一例。
8. **内存不足**：现有的逐次失败分配器跑遍 §10.2 的每一行，失败后值、画面用的状态、弹出层都和之前相同。
9. **读屏**：语义树的内容；Windows 上用 `IUIAutomation` 客户端读一天的名字、选中、停用，改滑块。
10. **编译**：C++17、合并成单文件的分发、ABI 布局的登记。

**fuzz**：`date_text`（ASan + UBSan）。输入当作文本读，读成功就写回去，必须一字不差；再当作格式文字，用固定的日期排一次，长度和两遍的结果要一致。

### 13.2 参考图

| 图 | 内容 |
|---|---|
| `ui_calendar_light_100`、`_dark_150`、`_contrast_100`、`_rtl_100` | 选中、今天、停用、标记、范围、周数；旁边是月和年两层 |
| `ui_date_time_picker_light_100`、`_dark_150`、`_contrast_100`、`_rtl_100` | 三种 `parts`，空的，当前的段，停用；打开的弹出层带时间 |
| `ui_color_picker_light_100`、`_dark_150`、`_contrast_100`、`_rtl_100` | 面板带透明度和色块；几个 `ColorWell`，有半透明的 |
| `ui_font_picker_light_100`、`_dark_150` | 打开的列表，测试字体，正在筛选 |

共 14 张，每个 GPU 后端各一份。平面另有一个单元测试按公式逐点比较，不靠看图。

## 14. 已定、待定、没有核实

### 14.1 决定

1. 不用系统对话框（§1），推翻“优先系统对话框”。
2. 写法是格式文字，不是次序加分隔符（§3.1）。
3. 属性叫 `date`、`dateTime`，不叫 `value`（§2.1）。
4. 打开的弹出层里不断地改（`ColorWell`、`parts = dateTime`），一次打开只算一次确认，Esc 不发 `onValueCommitted`（§7.4、§8.5）。
5. `FontPicker` 复用 `ComboBox`（§9.3），预览的字体用完就释放（§9.2）。
6. 日历给读屏的是列表，不是表格（§10.3）。
7. `KI-2110`、`KI-2111`、`KI-2113` 的第 1 条随这次实现改掉；`KI-2112` 不改。

### 14.2 起草时的问题（2026-12-25 定）

| # | 问题 | 决定 | 理由和代价 |
|---|---|---|---|
| 1 | App 自动接上系统的写法，还是调用一次 `lnv_app_set_date_language`？ | 调用一次 | 自动接的话，每个用 `LnvApp` 的程序多约 4 KB。忘了调用时是英文和 ISO 次序，指南里写在第一行 |
| 2 | 公开 `lnv_date_time_format` 吗？ | 公开 | 控件自己就要这段代码。多一个要长期保持的函数和一套格式记号 |
| 3 | 颜色平面用两层渐变，还是一张 2×2 的图？ | 用图 | 所有目标格式都对。每个打开的面板有一张小图 |
| 4 | `FontPicker` 开一个后台线程加载字体吗？ | 开，弹出层打开时才有 | 不开则滚动时停顿 28–142 ms。`lnv_text_layout_create` 本来就允许多个线程同时用一个引擎；字体集合仍在界面线程创建 |

### 14.3 没有核实

1. macOS、iOS 的写法和字族列表：接口的名字按苹果文档写，没有在 Mac 上跑。
2. Android 的字族列表：没有在真机上跑。写法（JNI）在一台 Android 16 手机上核实过，33 种语言标签，见 `docs/handoff/2026-12-25-T5-PAR-07-dates.md`。
3. Linux 上字体很多时列字族的时间；这里只有 7 个字族。
4. Windows 上用户改过区域格式之后，传明确的语言时得不得到改过的值。要改系统设置，没有试。
5. Windows 阿拉伯语界面里日期和时间两块的次序。
6. 读屏软件实际怎么念：`TEXT_FIELD` 换选区时念不念出那一段，讲述人和 NVDA 都没有试。
7. Vulkan 和 GLES3 真机上颜色平面的误差：只在 Windows 的软件设备上量过。

## 15. 实现顺序

两个 PR，各自能单独审查和合并：

- **A**：第 1–4 步，日期和时间；加上第 8 步里属于它们的部分。
- **B**：第 5–7 步，颜色和字体；加上第 8 步其余的部分。B 不依赖 A，可以同时做。编号先分好：控件 46、47 归 A，48–50 归 B；内置文字 12–14 归 A，15–19 归 B；属性编号由后合并的一方重新生成。

第 1、2 步现在就可以做；控件从 `claude/T5-REF-01-list-reorder` 合并之后开始（文字编号和属性编号从它后面接）。每一步先写会失败的测试，做完就推送：

1. `core/date.h`、fuzz。
2. Platform 的写法、`KI-2111`、`lnv_ui_set_date_style`、`lnv_app_set_date_language`。
3. `KI-2110`，`Calendar`。
4. `DateTimePicker`。
5. `ColorPicker`、`ColorWell`。
6. 列出字族、`LNV_FONT_COLLECTION_OWN_SYSTEM_FONTS`、`KI-2113` 第 1 条。
7. `ComboBox` 的口子，`FontPicker`。
8. 画廊里一页，指南里一节，`qt6.md`、`feature-matrix.md`、合并分发、ABI 登记、体积检查。

macOS 和 Android 的部分由 CI 编译，写 `implemented (untested on macOS/iOS/Android)`，在下一次每周的 macOS 运行和真机上补测。
