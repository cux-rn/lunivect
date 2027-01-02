# 7. 怎么自己做控件

十六进制查看器、终端、时间轴、节点图这类专业控件，由应用自己写。这一章讲写它们要用到的全部接口。不需要看 Lunivect 的源码，公共头文件和这一章就够。

- 要包含的头文件：`lunivect/ui_custom.h`（它包含 `ui.h`）；写字再加 `lunivect/render2d_text.h`；用在 `.lnvl` 里再加 `lunivect/layout.h`。
- 完整的例子：[`examples/custom-widget/`](../../examples/custom-widget/)，1000 万行的日志列表，383 行，下面讲的大半都用到了，带着自己的 `CMakeLists.txt`。先跑通 7.2 的最小控件，再读它。
- 没有窗口也能测试的宿主：[`examples/widget-test-host/`](../../examples/widget-test-host/)，两个文件，拷进自己的项目就能用。
- 本章的 C 代码都能编译，C 和 C++ 都行。

## 我要做什么，用哪个接口

| 我要 | 用 | 在哪一节 |
|---|---|---|
| 画一个图，不要交互 | `Canvas` 和 `lnv_ui_canvas_set_draw` | 7.1 |
| 登记一个控件类 | `LnvWidgetClassDesc`、`lnv_ui_register_widget` | 7.2 |
| 让它重画 / 重新排 | `lnv_node_invalidate_render` / `lnv_node_invalidate_layout` | 7.3 |
| 过一会儿做一件事，光标闪烁 | `lnv_widget_set_timer` | 7.3 |
| 对齐到像素 | `lnv_node_content_scale` | 7.4 |
| 自己的属性、事件 | `LnvPropertyDesc`、`LnvEventDesc`、`lnv_ui_dispatch` | 7.5 |
| 写字，用生效的字体 | `lnv_node_text_style`、`lnv_widget_make_text` | 7.6 |
| 等宽的格子：终端、十六进制、代码 | `lnv_glyph_grid_update`、`lnv_glyph_grid_draw`、`lnv_text_cell_width` | 7.6 |
| 颜色跟着主题 | `default_rules`、`lnv_node_theme_token` | 7.7 |
| 拖动、选择、键盘、打字、手指 | `event`、`lnv_node_capture_pointer`、`lnv_key_mods_normalize`、`lnv_widget_set_text_input` | 7.8 |
| 滚动，任意大的内容 | 基类 `ScrollArea`、`lnv_scroll_area_*`（含 `lnv_scroll_area_push_view`） | 7.9 |
| 许多一样高的行 | `LnvScrollContent.row_height`、`lnv_scroll_row_rect`、`lnv_scroll_row_at` | 7.9 |
| 露出光标那一行，转到第 n 行 | `lnv_scroll_area_reveal_row` | 7.9 |
| 每行项数变了、折行变了以后停在同一处 | `LnvScrollContent.at_row`、`at_x`、`at_y` | 7.9 |
| 平移和缩放：画布、图片、地图、时间轴 | `lnv_scroll_area_set_zoom_content`、`lnv_scroll_area_zoom_state` | 7.9 |
| 拖到边缘外接着滚 | `lnv_scroll_area_follow_pointer` | 7.9 |
| 复制、粘贴、右键菜单 | `lnv_ui_set_clipboard_text`、`lnv_menu_open_context` | 7.10 |
| 读屏软件 | `semantic_row`、`semantic_info`、`lnv_node_semantics_changed` | 7.11 |
| 在现成的控件上加一点东西 | `base`、`LNV_WIDGET_CLASS_EXTENDS_BASE` | 7.12 |
| 控件里面放一个输入框 | `lnv_widget_append_internal` | 7.12 |
| 写在布局文件里 | `lnv_layout_schema_create`、`lnv_layout_schema_write_json` | 7.13 |
| 测试 | `host_open`、`host_frame`、`host_picture_diff` | 7.14 |
| 写一个终端、节点图、时间轴 | 上面这些怎么合在一起 | 7.15 |
| 自己用显卡画：三维、着色器、别的引擎 | `prepare`、`lnv_canvas_draw_texture` | 7.15 |
| 画几千样东西会不会慢，上限是多少 | 代价表 | 7.16 |

## 7.1 先选做法

| 做法 | 适合 | 不适合 |
|---|---|---|
| 组合现成的控件 | 表单、面板、几百行以内的东西 | 每一格都要控件的大表 |
| `Canvas` 加一个绘制函数 | 波形、图表、预览图：画出来就行 | 要键盘、焦点、属性、读屏 |
| 从内置控件派生 | 一个按钮，多一个属性或多一种反应（7.12） | 样子和行为完全不同 |
| **自己的控件类** | 其余全部。能滚动的，基类写 `ScrollArea` | — |

大量的格子、行、节点都由**一个**控件自己画，不要每个都建一个节点。

## 7.2 最小的控件

一个量表，显示 0 到 1 的值。存成 `meter.c`，和测试宿主的 `host.h`、`host.c` 放在一起编译，运行后在当前目录写出 `meter.png`：

```cmake
cmake_minimum_required(VERSION 3.25)
project(meter C CXX)
find_package(Lunivect CONFIG REQUIRED) # cmake -DCMAKE_PREFIX_PATH=<where the SDK is>
add_executable(meter meter.c host.c)
target_compile_features(meter PRIVATE c_std_17)
target_link_libraries(meter PRIVATE Lunivect::UI Lunivect::Image) # .lnvl as well: Lunivect::Layout
```

```c
#include "host.h"
#include "lunivect/ui_custom.h"

#include <math.h>

static LnvMeasureResult meter_measure(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvMeasureResult m;
    LNV_UNUSED(self);
    m.size = lnv_vec2(lnv_clampf(160.0f, c.min_width, c.max_width), lnv_clampf(12.0f, c.min_height, c.max_height));
    m.baseline = NAN; /* no text to align with */
    return m;
}

static void meter_draw(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvPaint paint = lnv_paint_solid(lnv_color8(37u, 99u, 235u, 255u));
    LnvValue accent;
    if (lnv_node_theme_token(self->ui, self->node, "color.accent", &accent) == LNV_OK && accent.type == LNV_VALUE_COLOR) {
        paint = lnv_paint_solid(accent.u.color);
    }
    bounds.w *= lnv_node_get_float(self->ui, self->node, LNV_PROP_VALUE);
    lnv_canvas_fill_rect(canvas, bounds, &paint);
}

static LnvResult meter_register(LnvUi *ui)
{
    static LnvWidgetCallbacks callbacks; /* must live longer than the UI */
    static LnvPropertyDesc value;        /* copied, like the rest; static so that all of it is 0 at first */
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    callbacks = lnv_widget_callbacks_init();
    callbacks.measure = meter_measure;
    callbacks.draw = meter_draw;
    value.name = "value";
    value.type = LNV_VALUE_FLOAT;
    value.flags = LNV_PROP_AFFECTS_RENDER | LNV_PROP_BINDABLE | LNV_PROP_ANIMATABLE;
    d.name = "Meter";
    d.callbacks = &callbacks;
    d.properties = &value;
    d.property_count = 1u;
    return lnv_ui_register_widget(ui, &d, NULL);
}

int main(void)
{
    Host *h = host_open(200u, 40u, 2.0f, LNV_BUILTIN_THEME_LIGHT);
    HostPicture picture;
    LnvNode meter;
    host_check(h, meter_register(host_ui(h)), "meter_register");
    host_check(h, lnv_node_create_by_name(host_ui(h), "Meter", &meter), "Meter");
    host_check(h, lnv_node_set_float(host_ui(h), meter, LNV_PROP_VALUE, 0.7f), "value");
    host_check(h, lnv_node_append(host_ui(h), lnv_ui_root(host_ui(h)), meter), "append");
    host_frame(h, 16u);
    picture = host_picture(h);
    host_picture_save(h, &picture, "meter.png");
    host_picture_free(&picture);
    host_close(h);
    return 0;
}
```

例子也这样编译：`cmake -S examples/custom-widget -B build -DCMAKE_PREFIX_PATH=<SDK 的文件夹>`，Windows 上在“x64 Native Tools”命令行里运行。`snprintf` 要自己包含 `<stdio.h>`，Lunivect 的头文件不带它。

在有窗口的应用里只有两处不同：`ui` 来自 `lnv_window_ui(win)`，帧由应用的循环跑。登记对每个 `LnvUi` 各做一次。

描述里要填什么：

| 字段 | 不填时 |
|---|---|
| `size` | 由 `lnv_widget_class_desc_default()` 填好。有 `size` 的结构都用它的 `*_default()` 或 `*_init()`；没有 `size` 的（`LnvPropertyDesc`、`LnvEventDesc`、`LnvStyleSetter`、`LnvStyleRule`）整个清零再填 |
| `name` | 必填。字母、数字、下划线，首字母大写 |
| `base` | `"Control"`：有背景、边框、圆角、内边距和字体属性，但样子要自己写（7.7）。`"ScrollArea"` 自带样子 |
| `content` | 0：应用不能给它加子节点。要加时写 `LNV_CONTENT_SINGLE` 或 `LNV_CONTENT_MULTIPLE` |
| `focusable` | 不能获得焦点，按键送不到它 |
| `semantic_role` | 读屏软件不知道它是什么（7.11） |
| `state_size` | 控件没有自己的状态。填了就有这么多字节，创建时全是 0，在回调里是 `self->state` |
| `user` | 没有。给别的语言做绑定时放自己的指针，回调里用 `lnv_ui_widget_user` 取 |
| 回调 | 用基类的。`Control` 没有绘制和事件 |

`init` 可以失败：返回错误，节点就不会建成，这时**自己的** `fini` 不会被调用，`init` 里已经拿到的东西自己放掉。`fini` 里放掉状态里拿着的东西。

登记失败时，`lnv_context_last_error(ctx)` 说是哪个类的哪个属性、为什么。

## 7.3 一帧里发生什么

`lnv_ui_update` 依次做：`lnv_ui_post` 投来的任务，到时间的定时器，绑定，输入事件，动画和滚动，样式，`measure`，`arrange`。然后 `lnv_ui_draw` 先给每个看得见的控件调用 `prepare`（自己用显卡画的才写它，7.15），再调用 `draw`。

- **输入只是排队**，下一次 `lnv_ui_update` 才处理，用的是上一帧的位置。
- **`draw` 每一帧都会调用**，界面别处变了也会。所以 `draw` 里只画；排好的文字、算好的几何留在状态里，变了才重做。可以写自己的 `self->state`，不能改界面。
- `measure` 和 `arrange` 只在需要时调用。

哪个函数在哪里能用。“平时”指 `init`、`event`、`property_changed` 和应用自己的代码；“否”是返回 `LNV_ERR_PRECONDITION`、什么也不做，没有返回值的记一条错误日志。`prepare` 照 `draw` 那一列，只有 `lnv_node_invalidate_render` 可以调：

| 函数 | 平时 | `measure` | `arrange` | `draw`、读屏的回调 |
|---|---|---|---|---|
| 读：`lnv_node_get*`、`lnv_scroll_area_state`、`lnv_scroll_area_zoom_state`、`lnv_scroll_area_bar_width`、`lnv_scroll_area_push_view`（有画布时）、`lnv_ui_text_engine`、`lnv_ui_fonts`、`lnv_node_text_style`、`lnv_node_content_scale`、`lnv_ui_time_ns`、`lnv_node_theme_token` | 能 | 能 | 能 | 能 |
| 排字：`lnv_widget_make_text`、`lnv_text_layout_create`、`lnv_glyph_grid_update` | 能 | 能 | 能 | 能，但 `draw` 每帧都来：只在变了时才排 |
| `lnv_widget_set_timer`、`lnv_widget_cancel_timer`、`lnv_ui_post` | 能 | 能 | 能 | 能 |
| `lnv_node_invalidate_render` | 能 | 能 | 能 | 不要：每一帧都要求下一帧，界面停不下来 |
| `lnv_scroll_area_set_content`、`_set_zoom_content` | 能 | 否 | 能 | 否 |
| `lnv_node_semantics_changed`、`lnv_node_semantic_states_changed` | 能 | 否 | 能 | 否 |
| `lnv_scroll_area_scroll_to`、`_reveal`、`_reveal_row`、`_follow_pointer`、`_zoom_by`、`_zoom_to`、`_zoom_to_show` | 能 | 否 | 否 | 否 |
| `lnv_node_invalidate_layout`、`lnv_widget_append_internal`、剪贴板 | 能 | 否 | 否 | 否 |
| 其余会改界面的：建节点、设属性、发事件、开弹出层 | 能 | 否 | 否 | `draw` 里否；读屏的回调里**不要**，见下 |

读屏的回调里不要改界面。上表最后一行的那些，界面在那里**不会拦**：真的会做，还返回 `LNV_OK`，而读屏软件正问到一半，前后得到的就对不上了。`semantic_action` 和 `semantic_row_action` 除外：它们就是来做事的，按“平时”算。

在 `draw` 或 `arrange` 里发现要改界面、要发一个事件告诉应用时，设一个马上到时间的定时器：`lnv_widget_set_timer(self, 自己的编号, lnv_ui_time_ns(self->ui))`。下一帧一开始 `event` 就收到 `LNV_UI_EVENT_TIMER`，在那里做。控件在那之前被销毁了，定时器也跟着没有；`lnv_ui_post` 要自己防这件事。滚动位置和缩放倍数变了不用这样，`LNV_UI_EVENT_SCROLL` 总会来（7.9）。

**什么会引起下一帧**：输入事件；带 `LNV_PROP_AFFECTS_*` 的属性变了；`lnv_node_invalidate_render`（只是画面变了）、`lnv_node_invalidate_layout`（大小变了）；动画；滚动；定时器；`lnv_ui_post`。没有这些就没有下一帧，应用不耗电。改了自己的状态、画面要变，就必须调前两个之一。

定时器只响一次，要重复就再设一次。同一个编号再设是改时间。编号 1 到 `LNV_WIDGET_TIMER_ID_MAX`（65535）全归写控件的人，库里的类（包括 `ScrollArea`）一个也不用；只要不和自己派生的上一级重复就行。下面是闪烁的光标：

```c
typedef struct BlinkState {
    bool shown;
} BlinkState;

enum { BLINK_TIMER = 1 };

static bool blink_event(const LnvWidgetSelf *self, LnvUiEvent *e)
{
    BlinkState *s = (BlinkState *)self->state;
    switch (e->type) {
    case LNV_UI_EVENT_FOCUS_GAINED:
        s->shown = false; /* the timer shows it at once */
        (void)lnv_widget_set_timer(self, BLINK_TIMER, lnv_ui_time_ns(self->ui));
        return false;
    case LNV_UI_EVENT_FOCUS_LOST:
        s->shown = false;
        lnv_widget_cancel_timer(self, BLINK_TIMER);
        lnv_node_invalidate_render(self->ui, self->node);
        return false;
    case LNV_UI_EVENT_TIMER:
        if (((const LnvTimerEventArgs *)e->args)->id != BLINK_TIMER) return false; /* of a base class */
        s->shown = !s->shown;
        lnv_node_invalidate_render(self->ui, self->node);
        (void)lnv_widget_set_timer(self, BLINK_TIMER, lnv_ui_time_ns(self->ui) + 500 * LNV_NS_PER_MS);
        return true;
    default:
        return false;
    }
}
```

每一帧都要动的东西（播放头），把时间设成 `lnv_ui_time_ns(ui) + 1`；停下来时不再设，界面就静止了。

## 7.4 坐标

单位都是 DIP，`y` 向下。控件里的位置都从**边框框的左上角**量起。

| 在哪里 | 拿到的框 |
|---|---|
| `measure` 的约束和返回值 | 内容框：内边距和边框已经减掉，返回以后由界面加上。最大值可能是 `INFINITY`，返回的大小要是有限的 |
| `arrange` 的 `content_rect` | 内容框，`x`、`y` 是左、上边框加内边距 |
| `draw` 的 `bounds` | 边框框，`x`、`y` 是 0。阴影、背景、边框已经画好；子节点在它之后画 |
| `event->position` | 从边框框左上角量起；拖到外面时可以是负数 |
| `lnv_node_window_bounds` | 边框框在窗口里的位置 |

- 画到边框框外面不会被剪掉，除非节点的 `clip` 是真，或基类是 `ScrollArea`。
- **整像素**：节点的左上角总在整像素上，`ScrollArea` 的视口（`LnvScrollState.view`）的左上角和它的每一行也是。别的不是：1 DIP 的边框在 1.25、1.5、1.75 倍时不是整数个像素，所以 `arrange` 拿到的内容框会带小数。细线和格子要清楚，自己把位置取整：`roundf(x * scale) / scale`，`scale` 来自 `lnv_node_content_scale`。窗口移到另一个显示器时它会变，那时会重新 `measure`。
- `float` 到 16 777 216 以后就分不清相邻的整数了。大的位置用 `double` 算，减掉滚动位置以后再变成 `float`（7.9）。

画图的函数在 `lunivect/render2d.h`：`lnv_canvas_fill_rect`、`_fill_rounded_rect`、`_stroke_rect`、`_stroke_line`、`_stroke_polyline`（很多点的折线，一次画完）、`_fill_path`、`_stroke_path`（贝塞尔曲线；几百条以上用 `_stroke_curves`，见 7.16）、`_draw_image`；`_push_clip_rect`、`_push_transform` 和 `_pop` 成对用。描边的 `LnvStroke` 清零再填 `width`，框线画在里面写 `align = LNV_STROKE_INSIDE`。参数错了（例如 NaN）只少那一笔，少写或多写了 `_pop` 也不影响别的控件；日志里有一条，前面是这个类的名字。更多见 [Render2D 与 Text 绘制](02-render2d-and-text.md)。

## 7.5 属性和事件

**属性**在 `LnvPropertyDesc` 里声明，于是主题、绑定、动画、`.lnvl` 都能用它。

- `flags`：变了要重新量写 `LNV_PROP_AFFECTS_MEASURE`，只要重画写 `LNV_PROP_AFFECTS_RENDER`，读屏的内容会变写 `LNV_PROP_AFFECTS_SEMANTICS`；要能绑定写 `LNV_PROP_BINDABLE`，能做动画写 `LNV_PROP_ANIMATABLE`；子节点继承写 `LNV_PROP_INHERITS`。
- 清零的字段都有合理的默认：没有范围，默认值是这个类型的零值。
- **和内置属性或事件同名时，得到的就是内置的那个**，用现成的编号，例如 `LNV_PROP_VALUE`、`LNV_PROP_READ_ONLY`、`LNV_UI_EVENT_SELECTION_CHANGE`。类型、枚举的名字、事件的路由必须和内置的一致，否则登记失败。内置的属性见[控件目录](../api/widgets/README.md)。每个节点都有的那些要特别留意：自己的控件登记一个 `Float` 的 `scale`，改它的时候**整个控件会跟着放大**（`translateX`、`translateY`、`rotate`、`opacity` 同理）；要另有意思，换个名字，例如 `zoomLevel`。
- 字符串的值是 `LnvStr`：指针加长度，后面**不一定有 0**。
- 不要取名 `id`、`class`、`when`、`style`、`dataContext`、`model`、`uses`、`transition`，布局语言用掉了。
- 没有 64 位整数的属性。数据的长度这类东西，和数据回调一起用自己的 C 函数设。
- 超出范围、类型不对的值设不进去：函数返回 `LNV_ERR_INVALID_ARGUMENT`，原来的值不变，`lnv_context_last_error` 说是哪个属性、范围是多少；`.lnvl` 里的在加载时报错，写明行和列。
- 自己的属性没有固定的编号：登记以后用 `lnv_ui_find_property(ui, "bytesPerRow", &id)` 查，存在状态里。

有默认值和范围的数字，和一个枚举：

```c
static LnvResult bytes_register(LnvUi *ui, const LnvWidgetCallbacks *callbacks)
{
    static const char *const cases[] = {"upper", "lower"}; /* 0 and 1, and what a layout file says */
    static LnvPropertyDesc p[2];
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    p[0].name = "bytesPerRow";
    p[0].type = LNV_VALUE_INT32;
    p[0].default_value = lnv_value_int(16);
    p[0].min_value = 4.0f;
    p[0].max_value = 64.0f;
    p[0].flags = LNV_PROP_AFFECTS_MEASURE | LNV_PROP_BINDABLE;
    p[1].name = "digitCase";
    p[1].type = LNV_VALUE_ENUM;
    p[1].value_names = cases;
    p[1].value_name_count = LNV_ARRAY_COUNT(cases);
    p[1].flags = LNV_PROP_AFFECTS_RENDER;
    d.name = "BytesView";
    d.callbacks = callbacks;
    d.properties = p;
    d.property_count = LNV_ARRAY_COUNT(p);
    return lnv_ui_register_widget(ui, &d, NULL);
}
```

| `type` | 做一个值 | 设 | 读 |
|---|---|---|---|
| `LNV_VALUE_BOOL` | `lnv_value_bool` | `lnv_node_set_bool` | `lnv_node_get_bool` |
| `LNV_VALUE_INT32` | `lnv_value_int` | `lnv_node_set_int` | `lnv_node_get_int` |
| `LNV_VALUE_FLOAT` | `lnv_value_float` | `lnv_node_set_float` | `lnv_node_get_float` |
| `LNV_VALUE_STRING` | `lnv_value_string(ptr, len)` | `lnv_node_set_string` | `lnv_node_get_string` |
| `LNV_VALUE_ENUM` | `lnv_value_enum` | `lnv_node_set_enum` | `lnv_node_get`，`v.u.bits` |
| `LNV_VALUE_FLAGS` | `lnv_value_flags` | `lnv_node_set` | `lnv_node_get`，`v.u.bits` |
| `LNV_VALUE_COLOR` | `lnv_value_color` | `lnv_node_set_color` | `lnv_node_get`，`v.u.color` |
| `LNV_VALUE_LENGTH` | `lnv_value_length` | `lnv_node_set_length` | `lnv_node_get`，`v.u.length` |
| `LNV_VALUE_THICKNESS`、`_BRUSH`、`_COMMAND` | `lnv_value_thickness`、`_brush`、`_command` | `lnv_node_set` | `lnv_node_get`，`v.u.thickness`…… |
| `LNV_VALUE_CORNER_RADII`、`_SIZE`、`_POINT`、`_DURATION`、`_EASING` | 没有函数：`LnvValue` 清零，填 `type` 和 `u.radii`、`u.vec2`、`u.vec2`、`u.duration_ns`、`u.easing` | `lnv_node_set` | `lnv_node_get` |

`property_changed` 在这个节点上的值变了时调用：C 里设的、绑定、动画、样式都算。继承来的值变了**不调用**，字体因此要在 `measure` 里看（7.6）。

**事件**用 `lnv_ui_dispatch` 发出，参数是自己的结构，只在处理器运行时有效。处理器可以做任何事，**包括销毁这个控件**，所以发完以后不要再碰 `self->state`：

```c
typedef struct RangeArgs {
    uint64_t first, count;
} RangeArgs;

typedef struct RangeState {
    RangeArgs selected;
} RangeState;

static void range_select(const LnvWidgetSelf *self, uint64_t first, uint64_t count)
{
    RangeState *s = (RangeState *)self->state;
    RangeArgs args;
    if (s->selected.first == first && s->selected.count == count) return; /* no event for no change */
    args.first = first;
    args.count = count;
    s->selected = args;
    lnv_node_invalidate_render(self->ui, self->node);
    (void)lnv_ui_dispatch(self->ui, self->node, LNV_UI_EVENT_SELECTION_CHANGE, &args); /* last: `s` may be gone now */
}
```

发完还要调界面函数的话，用 `self->ui` 和 `self->node`：节点不在了，它们返回 `LNV_ERR_STALE_HANDLE`，不会出错。

**调应用给的函数时也一样**，例如把改过的字节写回去的 `write(user, offset, value)`：应用在里面也可能销毁这个控件，或者换一份数据。把要用的先记在局部变量里，调它，然后**重新取一次状态**，取不到就停下：

```c
typedef struct PatchState {
    bool (*write)(void *user, uint64_t at, uint8_t value); /* of the application; false: it refuses */
    void *user;
    uint64_t caret;
} PatchState;

static void patch_byte(const LnvWidgetSelf *self, LnvWidgetClassId cls, uint8_t value)
{
    const PatchState *before = (const PatchState *)self->state;
    const uint64_t at = before->caret;
    void *state = NULL;
    if (!before->write(before->user, at, value)) return;
    if (lnv_node_widget_state(self->ui, self->node, cls, &state) != LNV_OK) return; /* the application has destroyed the node */
    ((PatchState *)state)->caret = at + 1u;
    lnv_node_invalidate_render(self->ui, self->node);
}
```

`cls` 是登记时 `lnv_ui_register_widget` 的最后一个参数给的编号，或者用 `lnv_ui_find_widget` 查。

给应用用的函数（`hex_view_set_source(ui, node, …)`）这样取状态。指针只在这一次调用里有效，不要存起来。要用只收 `const LnvWidgetSelf *` 的函数，或者和回调共用代码时，自己拼一个：`self.ui = ui; self.node = node; self.state = state;`。

```c
static RangeState *range_state(LnvUi *ui, LnvNode node)
{
    LnvWidgetClassId cls = 0u;
    void *state = NULL;
    if (lnv_ui_find_widget(ui, "RangeView", &cls) != LNV_OK) return NULL;
    return lnv_node_widget_state(ui, node, cls, &state) == LNV_OK ? (RangeState *)state : NULL;
}
```

## 7.6 写字

文字先排好（`LnvTextLayout`），再画。排版慢，画很快，所以排好的留着。一段一种样式的文字用 `lnv_widget_make_text`，它取控件上生效的字体、字号、颜色。`lnv_node_text_style` 给的 `key` 在字体、字号、像素比变了时不同，用它判断要不要重排：

```c
typedef struct LabelState {
    LnvTextLayout *text; /* kept until the font or the text is another one; destroyed in `fini` */
    uint64_t key;
} LabelState;

static LnvMeasureResult label_measure(const LnvWidgetSelf *self, LnvConstraints c)
{
    LabelState *s = (LabelState *)self->state;
    LnvTextStyle style;
    LnvTextMetrics metrics;
    LnvMeasureResult m;
    uint64_t key = 0u;
    if (lnv_node_text_style(self->ui, self->node, &style, &key) == LNV_OK && (s->text == NULL || key != s->key)) {
        lnv_text_layout_destroy(s->text);
        s->key = key;
        (void)lnv_widget_make_text(self, "Lunivect", SIZE_MAX, 0.0f, 0.0f, &s->text); /* NULL if it fails: draw nothing */
    }
    memset(&metrics, 0, sizeof(metrics));
    if (s->text != NULL) lnv_text_layout_metrics(s->text, &metrics);
    m.size = lnv_vec2(lnv_clampf(metrics.width, c.min_width, c.max_width), lnv_clampf(metrics.height, c.min_height, c.max_height));
    m.baseline = metrics.first_baseline;
    return m;
}

static void label_draw(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    const LabelState *s = (const LabelState *)self->state;
    LNV_UNUSED(bounds);
    if (s->text != NULL) lnv_canvas_draw_text_layout(canvas, s->text, lnv_vec2(0.0f, 0.0f));
}
```

- 颜色随排好的文字走。`foreground` 变了（换主题、变成禁用）而 `key` 不变，所以在 `draw` 里把 `style.color` 和上次的比一下，不同就重排。例子里的 `update_text` 就是这样。
- `max_width` 大于 0 时在词之间折行；`line_height` 是行距，DIP（`lunivect/text.h` 的 `LnvTextStyle` 里同名的那个是字号的倍数，别拿错）。
- 一段里有几种样式（行号用次要的颜色）、居中、末尾省略号：自己填 `LnvTextLayoutDesc`，用 `lnv_text_layout_create(lnv_ui_text_engine(ui), …)`，`fonts` 写 `lnv_ui_fonts(ui)`。

**许多行字**有两种写法：

1. **一次排看得见的所有行**，行与行之间用 `\n`，`line_height` 写取整后的行高（`LnvScrollState.row_height`），某一行用到别的字体也不会变高。例子就是这样。适合整行一种颜色的列表和日志。**每一行里先把 `\r`、`\n`、U+2028 一类会换行的字符换成空格**：按 `\n` 切开的 Windows 文件，每行末尾都带着 `\r`，不换掉，后面的字全部往下错一行，而选中的底色和点击还照原来的行。例子里的 `read_line` 可以照抄。
2. **等宽的格子**，终端、十六进制、反汇编、代码都用它。每个字符单独画在第 n 列，颜色随便换：

```c
typedef struct CellsState {
    LnvGlyphGrid *grid; /* NULL at first */
    LnvGlyphCell cell;
} CellsState;

static LnvMeasureResult cells_measure(const LnvWidgetSelf *self, LnvConstraints c)
{
    CellsState *s = (CellsState *)self->state;
    LnvMeasureResult m;
    (void)lnv_glyph_grid_update(self, &s->grid); /* each time: it finds out by itself whether the font is another one */
    s->cell = lnv_glyph_grid_cell(s->grid);      /* all 0 while there is no font */
    m.size = lnv_vec2(lnv_clampf(80.0f * s->cell.width, c.min_width, c.max_width),
                      lnv_clampf(24.0f * s->cell.height, c.min_height, c.max_height));
    m.baseline = s->cell.baseline;
    return m;
}

static void cells_fini(const LnvWidgetSelf *self)
{
    lnv_glyph_grid_destroy(((CellsState *)self->state)->grid);
}

typedef struct CellsPiece { /* a part of a line in which all characters look the same */
    const char *text;
    uint32_t style;      /* LNV_GLYPH_BOLD, LNV_GLYPH_ITALIC */
    LnvColor8 color, behind; /* behind.a is 0: nothing */
    bool underline;
} CellsPiece;

static void cells_draw_line(const CellsState *s, LnvCanvas *canvas, LnvVec2 at, const CellsPiece *pieces, uint32_t count)
{
    uint32_t i, column = 0u;
    for (i = 0u; i < count; ++i) {
        const CellsPiece *p = &pieces[i];
        const size_t len = strlen(p->text);
        const float x = at.x + (float)column * s->cell.width;
        const uint32_t columns = lnv_text_cell_width(p->text, len); /* 2 for each of the Chinese ones */
        const LnvPaint behind = lnv_paint_solid(p->behind), color = lnv_paint_solid(p->color);
        if (p->behind.a != 0u) {
            lnv_canvas_fill_rect(canvas, lnv_rect(x, at.y, (float)columns * s->cell.width, s->cell.height), &behind);
        }
        (void)lnv_glyph_grid_draw(s->grid, canvas, lnv_vec2(x, at.y), p->text, len, p->color, p->style);
        if (p->underline) {
            lnv_canvas_fill_rect(canvas, lnv_rect(x, at.y + s->cell.underline, (float)columns * s->cell.width,
                                                  s->cell.underline_height), &color);
        }
        column += columns;
    }
}

static void cells_draw(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    static const CellsPiece line[3] = {
        {"if ", LNV_GLYPH_BOLD, {0u, 90u, 200u, 255u}, {0u, 0u, 0u, 0u}, false},
        {"(a != b) ", 0u, {60u, 60u, 60u, 255u}, {255u, 240u, 150u, 255u}, false},
        {"/* \xE4\xB8\xAD\xE6\x96\x87 */", LNV_GLYPH_ITALIC, {0u, 120u, 60u, 255u}, {0u, 0u, 0u, 0u}, true},
    };
    LNV_UNUSED(bounds);
    cells_draw_line((const CellsState *)self->state, canvas, lnv_vec2(0.0f, 0.0f), line, 3u);
}
```

- 字体用令牌 `font.mono`（7.7）。格子的宽、高、基线都是整像素；粗体、斜体的格子和常规体一样大；没有连字，`!=` 就是两个字符；字体里没有的字从别的字体来。
- **一个字占几格**只看 Unicode，不看字体：汉字、假名、表情占两格，和前一个字合在一起的记号占零格，其余占一格。`lnv_text_cell_width` 和画的时候用的是同一个答案。终端里跑的程序用自己的表算，Unicode 版本不同时个别字会差一格，每个终端都有这个问题。
- 换颜色不用重排，一段一种颜色就调一次。**要多少时间**：200 列、60 行，全部写满（12 000 个字），平常的终端（一行五段颜色）每帧约 1.0 毫秒，每一格一种颜色约 1.2 毫秒，和 `TextArea` 画同样多的字（0.9 毫秒）差不多。这是 CPU 上 `lnv_ui_update` 加 `lnv_ui_draw` 的时间，**不含显卡画的时间**；2026-12-27 在 Windows 11、Core i7-14650HX（笔记本）、D3D11、独立显卡、Release 上量的。测试宿主用软件设备，那里是 2.2 和 2.5 毫秒。
- 没有做：画线字符（`U+2500` 到 `U+257F`）不保证上下拼得严，要严就自己用 `lnv_canvas_fill_rect` 画；从右往左的文字一格一格从左往右放，不连写。
- 还要更细，自己给每个字形位置：从 `lnv_text_layout_run` 取一段的字体和字形编号，改 `positions`，用 `lnv_canvas_draw_glyph_run` 画。排版要一直留着，字体属于它。

## 7.7 主题

控件的样子写在类描述的 `default_rules` 里：哪个属性，取主题的哪个令牌。深浅色、高对比度、强调色、某个子树用的别的主题，都自己跟着变，应用什么也不用做，还能在自己的主题里改掉。

```c
static LnvResult look_register(LnvUi *ui, const LnvWidgetCallbacks *callbacks)
{
    static LnvPropertyDesc caret; /* a property for each color that the theme of an application may want to change */
    static LnvStyleSetter setters[5];
    static LnvStyleRule rules[2];
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvResult r = lnv_ui_register_widget_scroll_area(ui); /* the base class first */
    if (r != LNV_OK && r != LNV_ERR_ALREADY_EXISTS) return r;
    caret.name = "caretColor";
    caret.type = LNV_VALUE_COLOR;
    caret.flags = LNV_PROP_AFFECTS_RENDER;
    setters[0].property = "fontFamily";
    setters[0].token = "font.mono";
    setters[1].property = "caretColor";
    setters[1].token = "color.accent";
    setters[1].value = lnv_value_color(lnv_color8(37u, 99u, 235u, 255u)); /* if the theme does not have the token */
    setters[2].property = "scrollBarStyle";
    setters[2].value = lnv_value_enum(LNV_PROP_SCROLL_BAR_STYLE_CLASSIC); /* a value and no token */
    rules[0].setters = setters;
    rules[0].setter_count = 3u;
    setters[3].property = "foreground";
    setters[3].token = "color.textDisabled";
    setters[4].property = "caretColor";
    setters[4].token = "color.textDisabled";
    rules[1].states = LNV_STATE_DISABLED; /* nothing turns gray by itself */
    rules[1].setters = &setters[3];
    rules[1].setter_count = 2u;
    d.name = "LookView";
    d.base = "ScrollArea"; /* background, border and corners, and the border with the focus, are those of ScrollArea */
    d.focusable = true;
    d.callbacks = callbacks;
    d.properties = &caret;
    d.property_count = 1u;
    d.default_rules = rules; /* copied */
    d.default_rule_count = 2u;
    return lnv_ui_register_widget(ui, &d, NULL);
}
```

- **`ScrollArea` 自带样子**，和 `ListView` 一致，得到焦点时边框换颜色；自己的规则盖过它的。`Control` 什么也没有，以它为基类时自己写齐：

| 状态 | 属性 | 令牌 |
|---|---|---|
| 平时 | `background` | `color.surface` |
| 平时 | `borderBrush` | `color.border` |
| 平时 | `borderThickness` | `border.thin` |
| 平时 | `cornerRadius` | `radius.sm` |
| `LNV_STATE_FOCUSED` | `borderBrush` | `color.focusRing` |

- **禁用**（`enabled` 是假）的控件收不到输入，也得不到焦点，但样子**不会自己变**：写一条 `LNV_STATE_DISABLED` 的规则，至少把 `foreground` 换成 `color.textDisabled`，自己画的颜色也换掉，例子里有。读屏的“不可用”状态由界面填。
- **令牌、用途和三套主题里的值**见[令牌表](../api/theme-tokens.md)。
- 不取令牌、直接给值也行，像上面的 `scrollBarStyle`；光标形状是 `setters[i].property = "cursor"; setters[i].value = lnv_value_enum(LNV_CURSOR_TEXT);`。
- 不想做成属性的颜色，在 `draw` 里用 `lnv_node_theme_token` 取；主题换了会重画。应用的主题可能没有某个令牌，要准备自己的颜色。
- 高对比度主题里 `color.surfaceHover`、`color.surfacePressed` 是很亮的颜色，上面的字要用 `color.accentText`。行和格子用 `color.list.hover`、`color.list.selected`，上面的字在三套主题里都是 `color.text`。
- **现在是不是高对比度**：令牌 `theme.highContrast`（`Bool`），三套内置主题都有。自己画的网格、半透明的底色，那时要换成实的：

```c
static bool is_high_contrast(const LnvWidgetSelf *self)
{
    LnvValue v;
    return lnv_node_theme_token(self->ui, self->node, "theme.highContrast", &v) == LNV_OK && v.type == LNV_VALUE_BOOL && v.u.b;
}
```

- 高对比度主题的边框是 2 DIP 宽，没有阴影。内边距和边框由界面处理，不要自己假定是 1。
- 应用的主题里只要给这个类（`HexView`）写了某个属性，就照主题的；给 `Control` 或所有控件写的，盖不过默认规则。带状态的规则在没有状态的上面。
- 自己的状态（例如“录制中”）用 `LNV_STATE_CUSTOM_FIRST` 起的位，在描述的 `states` 里写上，用 `lnv_node_set_state` 开关，规则里照样能写。

## 7.8 输入

一个 `event` 收全部事件。它在目标阶段和冒泡阶段调用，**在应用的处理器之前**，预览阶段不调用。

- 返回 `true`：处理完了，父节点和应用的处理器都收不到。返回 `false`：接着走。只在真的用掉了时返回 `true`。
- 子节点的事件多数会冒泡到这里，`e->target` 是最初的节点，`e->current` 是自己。**不是每一种都会**：`ui.h` 里每个 `LNV_UI_EVENT_*` 后面写着它怎么走。`FOCUS_GAINED`、`FOCUS_LOST`、`POINTER_ENTER`、`POINTER_LEAVE` 只到那个节点自己，所以要知道里面的 `TextField` 失去了焦点，在它身上另外 `lnv_node_on`。回车从 `TextField` 来的是 `SUBMIT`，Esc 是 `KEY_DOWN`。
- 要赶在子节点前面，在 `init` 里对自己登记一个 `LNV_HANDLER_PREVIEW` 的处理器。
- `e->input` 是原来的输入事件：指针在 `e->input->u.pointer`，按键在 `e->input->u.key`，打的字在 `e->input->u.text.text`。不是由输入产生的事件，它是 `NULL`。
- `e->timestamp_ns`：滚动、定时器、长按这些由界面发出的事件也有时间；`FOCUS_GAINED`、`FOCUS_LOST` 和 `lnv_ui_dispatch` 发的是 0，那时用 `lnv_ui_time_ns`。

**指针**。`POINTER_DOWN` 时捕获指针，之后的移动都归自己，拖到控件外面也一样；松开时自动放掉。左右键都会来，按下和松开时都先看 `button`：拖到一半点一下右键，不能算放下。描述里 `focusable` 是真的控件，按下时自动得到焦点，点在它的子节点上也算；`FOCUS_GAINED` 比 `POINTER_DOWN` 先来。

```c
typedef struct DragState {
    bool dragging;
    LnvVec2 at;
} DragState;

static bool drag_event(const LnvWidgetSelf *self, LnvUiEvent *e)
{
    DragState *s = (DragState *)self->state;
    switch (e->type) {
    case LNV_UI_EVENT_POINTER_DOWN:
        if (e->input->u.pointer.button != LNV_BUTTON_LEFT) return false;
        s->dragging = lnv_node_capture_pointer(self->ui, self->node, e->input->u.pointer.pointer_id) == LNV_OK;
        s->at = e->position;
        return true;
    case LNV_UI_EVENT_POINTER_MOVE:
        if (!s->dragging) return false;
        s->at = e->position;
        lnv_node_invalidate_render(self->ui, self->node);
        return true;
    case LNV_UI_EVENT_POINTER_UP:
        if (e->input->u.pointer.button == LNV_BUTTON_LEFT) s->dragging = false; /* the right one can be clicked in between */
        return false;
    case LNV_UI_EVENT_POINTER_CANCEL: /* taken away: by the system, or because a finger scrolls now */
        s->dragging = false;
        return false;
    default:
        return false;
    }
}
```

- `CLICK` 在松开之后来，`DOUBLE_CLICK` 紧跟在第二次 `CLICK` 后面。**右键和中键也一样**，所以先看是哪个键：`((const LnvClickEventArgs *)e->args)->button == LNV_BUTTON_LEFT`。
- 拖到一半，窗口失去焦点、控件被禁用时，`POINTER_CANCEL` 会来，不用另外处理。
- 滚动条上的按下，`ScrollArea` 先拿走，`event` 收不到；左键一律返回 `true` 也不会让滚动条拖不动。
- 光标形状是属性 `cursor`，整个控件一种就写进默认规则；一部分不同，用 `lnv_node_set_enum(ui, node, LNV_PROP_CURSOR, LNV_CURSOR_TEXT)` 换，一般在 `POINTER_MOVE` 里，值没变时没有代价。什么时候改都行，这一帧就生效，鼠标不动、按着键拖的时候也是。捕获着指针的控件，它的光标一直用到松开。
- 不是矩形的控件填 `hit_test`。

**手指**不用另写。能滚动的地方，按下先压着不发：手指移动了就是滚动，控件什么也收不到；轻点时 `POINTER_DOWN`、`POINTER_UP`、`CLICK` 一起来；停住半秒才来 `POINTER_DOWN`，再来 `LONG_PRESS`（鼠标没有这个事件），之后的移动归捕获它的控件。于是用鼠标选择的代码，手指长按以后拖动也能选。有些地方一按就要能拖（时间轴的边、节点图的节点），用回调 `touch_drag` 说出那里的方向：

```c
static uint32_t clip_touch_drag(const LnvWidgetSelf *self, LnvVec2 local_point)
{
    LNV_UNUSED(self);
    return local_point.x < 12.0f ? LNV_TOUCH_DRAG_X : 0u; /* the edge can be dragged sideways; elsewhere the finger scrolls */
}
```

两根手指的 `PINCH`、`ROTATE` 见 `LnvPinchEventArgs`；在 `BEGIN` 时返回 `true`，两根手指就不再滚动。

**按键**。

- `KEY_DOWN` 送给有焦点的控件，然后冒泡。没有人返回 `true` 时，Tab 移动焦点，其余的去找命令的快捷键。所以不认识的键一定返回 `false`。
- 修饰键一律先过 `lnv_key_mods_normalize`：Windows、Linux 的 Ctrl 和苹果系统的 Command 都变成 `LNV_MOD_PRIMARY`，大写锁定去掉。编辑菜单送来的“复制”就带着 `LNV_MOD_PRIMARY`，自己判断 Ctrl 的控件会收不到。
- 字母键是小写的字符：`(LnvKey)'c'`。

方向键、翻页、行首行尾，每个控件都要写一遍，差别只在一行几项。下面这段可以照抄，列表写 `per_row = 1`：

```c
static bool caret_key(const LnvKeyEventData *key, uint64_t count, uint32_t per_row, uint32_t page, uint64_t *io_at)
{
    /* `count` items, `per_row` of them in a row; `page` rows fit into the view: view.h / row_height. false: not one of these keys */
    const LnvKeyMods mods = lnv_key_mods_normalize(key->mods);
    const uint64_t at = *io_at, last = count > 0u ? count - 1u : 0u, column = at % per_row;
    const uint64_t jump = (uint64_t)(page > 2u ? page - 1u : 1u) * per_row; /* one row stays in view */
    const bool all = (mods & LNV_MOD_PRIMARY) != 0u || per_row == 1u;      /* to the beginning, not to that of the row */
    if (count == 0u || (mods & ~(LNV_MOD_SHIFT | LNV_MOD_PRIMARY)) != 0u) return false;
    if ((mods & LNV_MOD_PRIMARY) != 0u && key->key != LNV_KEY_HOME && key->key != LNV_KEY_END) return false;
    switch (key->key) {
    case LNV_KEY_LEFT: *io_at = at > 0u ? at - 1u : 0u; return true;
    case LNV_KEY_RIGHT: *io_at = at < last ? at + 1u : last; return true;
    case LNV_KEY_UP: *io_at = at >= per_row ? at - per_row : at; return true;
    case LNV_KEY_DOWN: *io_at = last - at >= per_row ? at + per_row : (at / per_row < last / per_row ? last : at); return true;
    case LNV_KEY_PAGEUP: *io_at = at >= jump ? at - jump : column; return true;
    case LNV_KEY_PAGEDOWN: *io_at = last - at >= jump ? at + jump : last; return true;
    case LNV_KEY_HOME: *io_at = all ? 0u : at - column; return true;
    case LNV_KEY_END: *io_at = all || last - at < per_row - column ? last : at + (per_row - 1u - column); return true;
    default: return false;
    }
}
```

选择是两个数：起点和光标。按着 Shift 移动，或拖动时，只动光标；否则起点跟着光标走。选中的是两个数之间的全部。然后调 `lnv_scroll_area_reveal_row` 露出光标（7.9），发 `SELECTION_CHANGE`。

**打字**。两种办法：

| | 用 `TEXT_INPUT` | 只用 `KEY_DOWN` |
|---|---|---|
| 适合 | 输入文字：任何语言、输入法、屏幕键盘 | 单个键就是一个动作：十六进制数字、快捷操作 |
| 怎么开 | 得到焦点时 `lnv_widget_set_text_input(self, true, caret)`，光标动了再调一次；失去焦点时自动关 | 什么也不用做；没有打开文字输入，输入法就不会拦截字母 |
| 代价 | 中文输入法开着时，字母先进候选框 | 手机上没有屏幕键盘；有的键盘布局数字要按 Shift，`key` 里是没按 Shift 的字符 |

只用 `KEY_DOWN` 收数字时，法语等键盘的数字排不按 Shift 给的是 `&`、`é`：那时看物理位置，`scancode` 30 到 39 是 1 到 9 和 0，89 到 98 是小键盘的 1 到 9 和 0（`mods` 里有 `LNV_MOD_NUM` 时才是数字）。

两种可以轮着用：十六进制查看器在十六进制列用 `KEY_DOWN`，光标到了文字列才打开文字输入，离开就 `lnv_widget_set_text_input(self, false, …)`。

用 `TEXT_INPUT` 时，正在组的字从 `TEXT_EDITING` 来（`e->input->u.editing`），画在光标处；`caret` 决定候选框的位置，用控件自己的坐标。

```c
static bool typing_event(const LnvWidgetSelf *self, LnvUiEvent *e)
{
    switch (e->type) {
    case LNV_UI_EVENT_FOCUS_GAINED:
        lnv_widget_set_text_input(self, true, lnv_rect(4.0f, 4.0f, 1.0f, 18.0f)); /* where the caret is */
        return false;
    case LNV_UI_EVENT_TEXT_INPUT:
        LNV_LOG_INFOF(lnv_ui_context(self->ui), "typing", "%s", e->input->u.text.text);
        return true;
    case LNV_UI_EVENT_KEY_DOWN:
        if (lnv_key_mods_normalize(e->input->u.key.mods) == LNV_MOD_PRIMARY && e->input->u.key.key == (LnvKey)'a') return true;
        return false; /* letters come as TEXT_INPUT as well: do not take them here */
    default:
        return false;
    }
}
```

## 7.9 滚动和很大的内容

基类写 `"ScrollArea"`，先调一次 `lnv_ui_register_widget_scroll_area(ui)`（再调返回 `LNV_ERR_ALREADY_EXISTS`，不写日志，没有关系）。滚轮、平滑、滚动条、触控板、手指和惯性、拖放到边缘时的滚动就和内置控件一样。控件只做两件事：说内容多大，画的时候问在哪里。

**滚动条的样式和 `ListView` 不同**：`ScrollArea` 默认是浮在内容上面、过一会儿淡掉的，`ListView`、`TreeView`、`TableView` 默认是占位置的。要一样，在自己的默认规则里把 `scrollBarStyle` 写成 `LNV_PROP_SCROLL_BAR_STYLE_CLASSIC`（7.7 的例子就是）。

内容是**许多一样高的行**时，说行高和行数，其余的由界面算：

```c
typedef struct RowsState {
    uint64_t count;   /* can be 10^11 */
    float row_height; /* set in `measure`, from the font */
} RowsState;

static void rows_arrange(const LnvWidgetSelf *self, LnvRect box)
{
    const RowsState *s = (const RowsState *)self->state;
    LnvScrollContent c = lnv_scroll_content_default();
    c.area = lnv_rect(box.x, box.y + 24.0f, box.w, fmaxf(0.0f, box.h - 24.0f)); /* a header that stays: outside of `area` */
    c.width = 900.0;
    c.row_height = (double)s->row_height; /* rounded to whole pixels */
    c.row_count = s->count;
    (void)lnv_scroll_area_set_content(self->ui, self->node, &c, NULL); /* each time */
}

static void rows_draw(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    const LnvPaint paint = lnv_paint_solid(lnv_color8(128u, 128u, 128u, 40u));
    LnvScrollState scroll = lnv_scroll_state_init();
    uint32_t i;
    LNV_UNUSED(bounds);
    if (lnv_scroll_area_state(self->ui, self->node, &scroll) != LNV_OK) return;
    if (lnv_scroll_area_push_view(self->ui, self->node, canvas) != LNV_OK) return;
    for (i = 0u; i < scroll.rows_in_view; ++i) { /* only what is in view */
        const uint64_t row = scroll.first_row + i;
        if (row % 2u == 1u) lnv_canvas_fill_rect(canvas, lnv_scroll_row_rect(&scroll, row), &paint);
    }
    lnv_canvas_pop(canvas);
}

static uint64_t rows_at(const LnvWidgetSelf *self, LnvVec2 at) /* for a click, and for each move of the pointer while selecting */
{
    LnvScrollState scroll = lnv_scroll_state_init();
    uint64_t row = 0u;
    if (lnv_scroll_area_state(self->ui, self->node, &scroll) == LNV_OK) (void)lnv_scroll_row_at(&scroll, at.y, &row);
    return row; /* above and below the view: the first and the last one in view. The function returns false then */
}
```

光标动了，露出它那一行；“转到第 n 行”把 `NEAREST` 换成 `LNV_LIST_SCROLL_CENTER`。第一次布局之前、还没有数据时也能调，记着，有了行再滚过去：

```c
static void rows_reveal(const LnvWidgetSelf *self, uint64_t row, double x, double width) /* x, width: the column of the caret, or NAN */
{
    (void)lnv_scroll_area_reveal_row(self->ui, self->node, row, x, width, LNV_LIST_SCROLL_NEAREST, false);
}
```

- **边缘渐隐**：用 `lnv_scroll_area_push_view` 代替 `lnv_canvas_push_clip_rect(canvas, scroll.view)`，就能自动响应 `ScrollArea` 的 `edgeFade` 属性——有还能滚的距离的边线性淡出，为 0 或滚到头时只做裁剪、不多加图层。失败时不会压入任何状态，返回后再对成功路径调用 `lnv_canvas_pop`。
- **行高由界面取成整数个像素**，至少一个。取整以后的在 `LnvScrollState.row_height` 里，排文字、算位置都用它，不用自己的那个。每一行都从整像素开始，1.5 倍时也一样高。
- **自己算位置只用 `row_height`，它是 `double`，不用 `float` 的格高。** 第 r 行在内容里的 `min_y + (double)r * row_height`。`LnvGlyphCell.height` 是 `float`，1.5 倍时的 17.33 存不准，乘上几百亿行就差几千行。能用 `lnv_scroll_row_rect`、`lnv_scroll_row_at`、`lnv_scroll_area_reveal_row` 的地方都用它们，就不用自己算。7.14 有一条查这个的测试。
- **换字号、换缩放时，原来最上面的一行还在最上面**，什么也不用写。只有行数变了，位置也不动。
- **数据源变短或换掉时**，除了 `lnv_node_invalidate_layout`，如果已经布局过（记住上一次 `arrange` 的 `box`），立刻再调一次 `lnv_scroll_area_set_content` 更新 `row_count`，不要等下一帧：两帧之间读屏软件随时会来问可见行。
- **每行的项数变了**（十六进制的 `bytesPerRow`），行号的意思就变了，只有控件知道该停在哪里。在 `arrange` 里说一次：`c.at_row = (double)(原来最上面的第一个字节 / 新的每行字节数);`。不写（`NAN`）就不动。一次调用以后，下一次 `arrange` 就不要再写了，不然滚不动。
- `lnv_scroll_row_at` 返回 `false` 时，点在行的外面。一行有许多项的（十六进制、文字），那时就不看横向：在上面取那一行的第一项，在下面取最后一项。
- 横向的位置是 `scroll.view.x - (float)scroll.x`，表头、行号栏自己在 `draw` 里画，横向用同一个数对齐。

内容**不是一样高的行**时（时间轴、节点图、折行的文字），填 `c.width` 和 `c.height`，自己把内容的位置换成控件里的位置：`scroll.view.x + (float)(x - scroll.x)`，`y` 也一样。

- **精度**：位置是 `double`，内容可以高 1e13 DIP。只有一条规矩：先用 `double` 减掉 `scroll.x`、`scroll.y`，再变成 `float` 去画。
- 高度取决于宽度时（折行）：`set_content` 的最后一个参数给出真正能看见的区域，按它再排一次、再调一次。折行变了、要停在同一段：用 `c.at_y` 说那一段现在在哪里。
- **占位置的滚动条有多宽**：`measure` 里用 `lnv_scroll_area_bar_width(self->ui, self->node)` 问，浮着的是 0。想让所有的列都看得见，就多要这么宽；不然一出现竖的滚动条，就跟着出现横的。
- **按键不会滚动**：自己移动光标（7.8），再调 `lnv_scroll_area_reveal_row`；内容不是行时用 `lnv_scroll_area_reveal`，给一个矩形。内容变大了、要滚到新的部分，先在 `event` 里调 `set_content`。
- **滚轮**先到 `event`，是 `LNV_UI_EVENT_POINTER_WHEEL`，数字在 `e->input->u.pointer` 的 `wheel_x`、`wheel_y`（格数，往下是负的）。自己处理了的返回 `true`；其余返回 `false`，界面就滚动。缩放不用自己写，见下。
- **停在末尾**：`flags` 写 `LNV_SCROLL_STICK_BOTTOM`，看着末尾时新的行会跟着走，往上翻了就不动。一开始也停在末尾。
- **内容的起点可以不是 0**（`c.x`、`c.y`），也可以是负数。终端丢掉最旧的 1000 行：`c.y` 加上 1000 行的高度，画面不动（7.15）。
- 滚动位置变了会来 `LNV_UI_EVENT_SCROLL`。它会冒泡，先看 `e->target` 是不是自己。
- 从右到左的界面里，滚动条仍在右边。

**拖出边缘接着选**：每次 `POINTER_MOVE` 调 `lnv_scroll_area_follow_pointer`，指针在外面时内容就跟着走，越远越快；每走一步来一次 `SCROLL`，在那里选到指针下面的位置：

```c
typedef struct PickState {
    bool dragging;
    LnvVec2 at;
} PickState;

static bool pick_event(const LnvWidgetSelf *self, LnvUiEvent *e)
{
    PickState *s = (PickState *)self->state;
    switch (e->type) {
    case LNV_UI_EVENT_POINTER_MOVE:
        if (!s->dragging) return false;
        s->at = e->position; /* select up to there */
        (void)lnv_scroll_area_follow_pointer(self->ui, self->node, e);
        return true;
    case LNV_UI_EVENT_SCROLL:
        if (s->dragging && lnv_node_eq(e->target, self->node)) lnv_node_invalidate_render(self->ui, self->node); /* select up to s->at */
        return false;
    default:
        return false; /* POINTER_DOWN and _UP as in 7.8 */
    }
}
```

**读数据**：控件通过应用给的函数取看得见的部分，数据不要复制进来。`draw` 每一帧都来，已经读过的留着，滚动时只读新出现的。

**能缩放的内容**（图片、画布、地图、节点图、时间轴）：`arrange` 里把 `set_content` 换成 `lnv_scroll_area_set_zoom_content`，`draw` 里问一次 `lnv_scroll_area_zoom_state`。滚轮、触控板和屏幕上的两指、中键、按着空格拖，都由 `ScrollArea` 做，指针下面的那一点不动。要哪些写在 `flags` 里，`event` 里一行也不用写：

```c
typedef struct SheetState {
    double x, y, width, height; /* all of the content in its own units, which are DIP at zoom 1; it may begin below 0 */
} SheetState;

static void sheet_arrange(const LnvWidgetSelf *self, LnvRect box)
{
    const SheetState *s = (const SheetState *)self->state;
    LnvZoomContent c = lnv_zoom_content_default();
    c.flags |= LNV_ZOOM_WHEEL | LNV_ZOOM_STICK_FIT; /* the wheel zooms also without Ctrl; all of it is in view until somebody zooms or scrolls */
    c.area = box;
    c.x = s->x;
    c.y = s->y;
    c.width = s->width;
    c.height = s->height;
    c.ends_x = c.ends_y = LNV_ZOOM_ENDS_CENTER;
    (void)lnv_scroll_area_set_zoom_content(self->ui, self->node, &c, NULL); /* each time */
}

static void sheet_draw(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    const SheetState *s = (const SheetState *)self->state;
    const LnvPaint paper = lnv_paint_solid(lnv_color8(255u, 255u, 255u, 255u));
    LnvZoomState z = lnv_zoom_state_init();
    LNV_UNUSED(bounds);
    if (lnv_scroll_area_zoom_state(self->ui, self->node, &z) != LNV_OK) return;
    lnv_canvas_push_clip_rect(canvas, z.view);
    lnv_canvas_push_transform(canvas, &z.to_view); /* from here on in the units of the content, minus the origin */
    lnv_canvas_fill_rect(canvas, lnv_rect((float)(s->x - z.origin_x), (float)(s->y - z.origin_y), (float)s->width, (float)s->height), &paper);
    lnv_canvas_pop(canvas);
    lnv_canvas_pop(canvas);
}
```

- **先用 `double` 减掉 `origin`，再变成 `float`**，和滚动位置是同一条规矩。`origin` 总在视口附近，而且一段时间里不变，按它算好的几何可以留着用。
- 指针在内容的哪里：`lnv_zoom_from_view(&z, e->position, &x, &y)`。内容里的一块在控件的哪里：`lnv_zoom_rect`，放子节点、读屏的 `bounds_dip` 用它；看不看得见：`lnv_zoom_in_view`。
- 位置或倍数变了就来 `LNV_UI_EVENT_SCROLL`，不管是谁改的，在 `arrange` 里变的也来。要告诉应用倍数是多少，在那里问一次、和上次比一下就够。
- 别的滚动函数照常，单位仍是 DIP：露出内容里的 `x`，写 `lnv_scroll_area_reveal(…, x * z.zoom_x, …)`。

**边缘选哪种**（`ends_x`、`ends_y`，两个方向可以不同）：

| 内容 | 选 | 样子 |
|---|---|---|
| 图片、一页文档 | `LNV_ZOOM_ENDS_CENTER` | 比视口小时居中，看不到外面 |
| 时间轴 | `LNV_ZOOM_ENDS_HARD` | 开头在左边，0 秒之前没有东西 |
| 节点图、画布 | `LNV_ZOOM_ENDS_FREE` | 四周都能推开，最后留 48 DIP 看得见 |
| 地图 | `LNV_ZOOM_ENDS_NONE` | 没有边，也没有滚动条 |

前两种缩小到露出边时，边贴着视口，这时指针下面的点会动；后两种不会。

**手势选哪些**：默认有 Ctrl+滚轮、两指、中键、空格加左键。`LNV_ZOOM_WHEEL` 让滚轮直接缩放（画布、地图）；看文档时不要写，滚轮留给滚动。左键没有别的用处时（图片、地图）写 `LNV_ZOOM_LEFT_DRAG`；里面能拖的东西（地图上的图钉）照样能拖：移动超过门槛时先问 `onDragPrepare`、`onDragStart`，有人开始拖，或者把 `onDragStart` 当成处理了，就不平移。内容里放着能滚动的列表时，滚轮在列表上只滚列表，滚到头了也不缩放；Ctrl+滚轮在哪里都缩放。空格只在这个控件自己有焦点时算，应用的快捷键照样收得到它；空格在应用里是播放时，去掉 `LNV_ZOOM_SPACE_DRAG`。

**键盘也要能缩放**：没有滚轮的人、用读屏软件的人靠它。照抄这一段，“看选中的”没有时去掉：

```c
static bool sheet_key(const LnvWidgetSelf *self, const LnvKeyEventData *key, const double *selected) /* x, y, width, height, or NULL */
{
    const LnvVec2 middle = lnv_vec2(NAN, NAN);
    const LnvKeyMods mods = lnv_key_mods_normalize(key->mods);
    if (mods == 0u && key->key == LNV_KEY_HOME) { /* all of it */
        return lnv_scroll_area_zoom_to_show(self->ui, self->node, NAN, NAN, NAN, NAN, true) == LNV_OK;
    }
    if (mods == 0u && key->key == (LnvKey)'f' && selected != NULL) {
        return lnv_scroll_area_zoom_to_show(self->ui, self->node, selected[0], selected[1], selected[2], selected[3], true) == LNV_OK;
    }
    if ((mods & ~LNV_MOD_SHIFT) != LNV_MOD_PRIMARY) return false; /* on many keyboards + is Shift and = */
    switch (key->key) {
    case (LnvKey)'+':
    case (LnvKey)'=': return lnv_scroll_area_zoom_by(self->ui, self->node, middle, 1.2, 1.2, true) == LNV_OK;
    case (LnvKey)'-': return lnv_scroll_area_zoom_by(self->ui, self->node, middle, 1.0 / 1.2, 1.0 / 1.2, true) == LNV_OK;
    case (LnvKey)'0': return lnv_scroll_area_zoom_to(self->ui, self->node, NAN, NAN, 1.0, 1.0, true) == LNV_OK;
    default: return false;
    }
}
```

应用的“放大”“看全部”按钮也调这几个函数。第一次布局之前调 `zoom_to`、`zoom_to_show`，记着，布局好了再做；`zoom_by` 那时改的是开始时的倍数。内容变了、已经调过 `lnv_node_invalidate_layout` 时也一样：换一份文档，调它，再调 `zoom_to_show`，看到的就是新的那份。

## 7.10 剪贴板、命令、右键菜单

```c
static bool copy_event(const LnvWidgetSelf *self, LnvUiEvent *e)
{
    const LnvKeyEventData *k;
    if (e->type != LNV_UI_EVENT_KEY_DOWN) return false;
    k = &e->input->u.key;
    if (lnv_key_mods_normalize(k->mods) != LNV_MOD_PRIMARY || k->key != (LnvKey)'c') return false;
    return lnv_ui_set_clipboard_text(self->ui, "what is selected") == LNV_OK;
}

static void open_menu(LnvUi *ui, LnvUiEvent *e, void *user) /* POINTER_DOWN of the widget, in the application */
{
    const LnvNode *menu = (const LnvNode *)user; /* a Menu with items, created once and not attached to anything */
    if (e->input->u.pointer.button != LNV_BUTTON_RIGHT) return;
    e->handled = true;
    if (lnv_menu_open_context(ui, *menu, e->current, lnv_vec2(e->input->u.pointer.x, e->input->u.pointer.y)) != LNV_OK) {
        LNV_LOG_WARNF(lnv_ui_context(ui), "app", "no menu");
    }
}
```

- 能选的数据可能没有尽头：**给复制的字节数定一个上限**，并写在头文件里。
- 窗口的“编辑”菜单里，“复制”“粘贴”“全选”会作为按键送给有焦点的控件，和按 Ctrl+C 走同一段代码，不用另写。
- 命令（`lnv_ui_command_create`）写了 `scope = 控件的节点` 时，只在焦点在里面时有效。控件返回 `false` 的按键才会去找命令。
- **右键先选中，再开菜单**，菜单才有对象：点在选中的东西上，保持选择；点在别处，先选中那里。然后返回 `false`，应用的处理器（上面的 `open_menu`）接着开菜单。例子里是两行：`if (button == LNV_BUTTON_RIGHT && !is_selected(…)) select_lines(…);`，再 `if (button != LNV_BUTTON_LEFT) return false;`。

## 7.11 读屏

自己画的控件，读屏软件什么也看不见，要自己说。

1. 类描述里写 `semantic_role`：列表 `LNV_ROLE_LIST`，表格 `LNV_ROLE_TABLE`，文字区 `LNV_ROLE_TEXT_AREA`，图 `LNV_ROLE_GRAPH`。名字由应用给：属性 `accessibleName`。
2. 看得见的每一行是读屏软件里的一项。内容是一样高的行时（7.9），界面把它们做好：编号、位置、第几个、点在哪一行、滚到看得见。控件只填名字和状态。
3. 光标在哪一行由 `semantic_focused_row` 说。它变了，界面自己通知读屏软件，于是移动光标就会念出新的一行。滚出视野时，焦点自动回到控件自己身上。
4. 其余变化自己通知。

```c
typedef struct LinesState {
    uint64_t count; /* rows */
    uint64_t caret; /* a byte; 16 of them in a row */
    char name[64];
} LinesState;

static LnvResult lines_row(const LnvWidgetSelf *self, uint64_t row, LnvSemanticInfo *info)
{
    LinesState *s = (LinesState *)self->state;
    if (row >= s->count) return LNV_ERR_NOT_FOUND;
    if (snprintf(s->name, sizeof(s->name), "address %llX", (unsigned long long)(row * 16u)) < 0) return LNV_ERR_IO;
    info->base.name = s->name; /* role, place, number and "scroll into view" are filled in already */
    info->base.states = row == s->caret / 16u ? LNV_SEM_STATE_SELECTED : 0u;
    info->base.actions |= LNV_SEM_ACTION_SELECT;
    return LNV_OK;
}

static LnvResult lines_row_action(const LnvWidgetSelf *self, uint64_t row, uint32_t action, const LnvValue *arg)
{
    LinesState *s = (LinesState *)self->state;
    const uint64_t before = s->caret / 16u;
    LNV_UNUSED(arg);
    if (row >= s->count) return LNV_ERR_NOT_FOUND;
    if (action != LNV_SEM_ACTION_SELECT) return LNV_ERR_UNSUPPORTED;
    s->caret = row * 16u;
    lnv_node_invalidate_render(self->ui, self->node);
    lnv_node_semantic_states_changed(self->ui, self->node, lnv_scroll_row_id(before), LNV_SEM_STATE_SELECTED); /* not any more */
    lnv_node_semantic_states_changed(self->ui, self->node, lnv_scroll_row_id(row), LNV_SEM_STATE_SELECTED);
    return LNV_OK;
}

static uint64_t lines_focused_row(const LnvWidgetSelf *self) /* UINT64_MAX: none */
{
    return ((const LinesState *)self->state)->caret / 16u;
}
```

| 回调 | 回答 |
|---|---|
| `semantics` | 控件自己的值和状态。角色、名字、焦点这些已经填好，只改要改的 |
| `semantic_row`、`semantic_row_action`、`semantic_focused_row` | 上面这三个，只给以 `ScrollArea` 为基类、内容是行的控件 |
| `semantic_info` | 编号 0：控件自己的更多信息（可以多选）。别的编号：自己加的那一部分，角色、名字、位置、状态、动作**全部自己填** |
| `semantic_virtual_children` | 自己加的部分的编号。先用 `NULL, 0` 问个数 |
| `semantic_action` | 对自己加的部分做一个动作。编号 0 不会做的返回 `LNV_ERR_UNSUPPORTED`，由界面做 |
| `semantic_focused_sub_id` | 光标在自己加的哪一部分，0 是没有 |
| `semantic_hit_test_sub_id` | 这一点下面是自己加的哪一部分，0 是没有 |

**自己加的部分**，例如光标所在的一个字节：读屏软件要一个一个字节念，就给它一个单独的编号，光标每动一次编号就不同。和行一起用时，编号从 `LNV_SCROLL_PART_ID` 起，下面的归行用；没有行的控件（节点图，7.15）用 1 以上的任何数。

```c
static uint32_t lines_byte_id(const LinesState *s)
{
    return LNV_SCROLL_PART_ID + (uint32_t)(s->caret % 0x7FFFFFFFu);
}

static uint32_t lines_parts(const LnvWidgetSelf *self, uint32_t *out_ids, uint32_t max)
{
    if (max > 0u) out_ids[0] = lines_byte_id((const LinesState *)self->state);
    return 1u;
}

static uint32_t lines_focused_part(const LnvWidgetSelf *self)
{
    return lines_byte_id((const LinesState *)self->state);
}

static LnvResult lines_part_info(const LnvWidgetSelf *self, uint32_t id, LnvSemanticInfo *info)
{
    LinesState *s = (LinesState *)self->state;
    const LnvRect box = lnv_node_window_bounds(self->ui, self->node);
    LnvScrollState scroll = lnv_scroll_state_init();
    LnvRect row;
    if (id == 0u) return LNV_OK; /* the widget itself: nothing to add */
    if (id != lines_byte_id(s) || lnv_scroll_area_state(self->ui, self->node, &scroll) != LNV_OK ||
        !lnv_scroll_row_in_view(&scroll, s->caret / 16u)) {
        return LNV_ERR_NOT_FOUND; /* out of view: the widget itself has the focus then */
    }
    if (snprintf(s->name, sizeof(s->name), "byte %llX", (unsigned long long)s->caret) < 0) return LNV_ERR_IO;
    row = lnv_scroll_row_rect(&scroll, s->caret / 16u);
    info->base.role = LNV_ROLE_TABLE_CELL;
    info->base.name = s->name;
    info->bounds_dip = lnv_rect(box.x + row.x + 20.0f * (float)(s->caret % 16u), box.y + row.y, 20.0f, row.h);
    return LNV_OK;
}
```

规矩：

- 回调在两帧之间随时会来，只读，不改界面。`semantic_row` 和 `semantic_row_action` 要检查行号不超过当前行数（超界返回 `LNV_ERR_NOT_FOUND`），数据源变短时立即再调一次 `lnv_scroll_area_set_content` 更新行数。返回的字符串由控件保管，到**同一个回调下一次被调用**或界面改变为止，所以一块缓冲就够。
- `bounds_dip` 是**窗口**里的位置：`lnv_node_window_bounds` 的左上角加上控件里的位置。
- 焦点不用填进 `states`：读屏软件问的是 `semantic_focused_row` 和 `semantic_focused_sub_id`，不看 `LNV_SEM_STATE_FOCUSED`。
- `semantic_row_action`、`semantic_action` 的 `arg` 只有 `LNV_SEM_ACTION_SET_VALUE` 一定有，类型自己查；字符串是 `LnvStr`，后面不一定有 0。
- 只有一层。表格的格子不在行里面，和行并列，用 `row_index`、`col_index`（从 1 数）说明自己在哪里。

变了要说的：

```c
static void lines_changed(const LnvWidgetSelf *self, uint64_t row)
{
    lnv_node_semantics_changed(self->ui, self->node, 0u, LNV_SEM_CHANGE_VALUE);                    /* what `semantics` says */
    lnv_node_semantics_changed(self->ui, self->node, lnv_scroll_row_id(row), LNV_SEM_CHANGE_NAME); /* the text of a row */
    lnv_node_semantic_states_changed(self->ui, self->node, lnv_scroll_row_id(row), LNV_SEM_STATE_SELECTED); /* or not any more */
    lnv_node_semantics_changed(self->ui, self->node, 0u, LNV_SEM_CHANGE_STRUCTURE);                /* other data, other parts */
}
```

- 不用通知：焦点，节点自己的状态，内置的属性，滚动，行数变了，带 `LNV_PROP_AFFECTS_SEMANTICS` 的自己的属性。没有读屏软件时，通知几乎不花时间。
- 只在这时要说的话（“已复制 3 行”）用 `lnv_ui_semantic_announce`。
- 只是装饰的内部节点，把属性 `accessibleHidden` 设成 `LNV_PROP_ACCESSIBLE_HIDDEN_SELF`（里面的还在）或 `_SUBTREE`（全部不要）。
- 检查：`host_print_semantics` 打印读屏软件会看到的树，焦点所在的那一项后面有 `<- focus`；测试里直接问用 `lnv_ui_semantic_focused(ui)`，光标在第 `r` 行时它的 `sub_id` 是 `lnv_scroll_row_id(r)`。有没有通知，用 `lnv_ui_set_semantic_observer` 登记一个函数来数。系统读屏桥接目前在 Windows（UI Automation）、macOS（`NSAccessibility`）、iOS（`UIAccessibility`）和 Android（TalkBack）上已接通，Linux 留到 1.0 以后（各平台实测状态见[特性矩阵](../status/feature-matrix.md)）。

## 7.12 基类和内部的子节点

派生类得到基类的什么：

| 得到 | 得不到，要自己写 |
|---|---|
| 属性和事件；主题给基类写的规则；没填的回调 | `semantic_role`、`focusable`、`content` |

基类有自己的状态时（多数内置控件有），写 `flags = LNV_WIDGET_CLASS_EXTENDS_BASE`：两个类各有自己的状态，`init` 和 `property_changed` 基类先，`event` 和 `fini` 派生类先，`event` 返回 `false` 才轮到基类。可以这样用的内置控件：`Button`、`ListView`、`ScrollArea`、`ScrollView`、`Slider`、`TabView`、`TableView`、`Text`、`TreeView`，以及没有状态的（`Panel`、`Row`……）。不写而写错时，登记失败，错误文字说缺什么。`ScrollArea` 不用写这个标志，它的样子、滚动、读屏的行都自动得到；只加属性、没有回调的类也不用。

```c
static bool hold_event(const LnvWidgetSelf *self, LnvUiEvent *e)
{
    if (e->type != LNV_UI_EVENT_LONG_PRESS) return false; /* of a finger or a pen; the rest is for the Button */
    return lnv_ui_dispatch(self->ui, self->node, LNV_UI_EVENT_DOUBLE_CLICK, e->args) == LNV_OK;
}

static LnvResult hold_button_register(LnvUi *ui)
{
    static LnvWidgetCallbacks callbacks;
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    callbacks = lnv_widget_callbacks_init();
    callbacks.event = hold_event;
    d.name = "HoldButton";
    d.base = "Button"; /* registered before: LNV_WIDGETS_BASIC */
    d.flags = LNV_WIDGET_CLASS_EXTENDS_BASE;
    d.focusable = true;
    d.semantic_role = LNV_ROLE_BUTTON;
    d.callbacks = &callbacks;
    return lnv_ui_register_widget(ui, &d, NULL);
}
```

`TextField`、`TextArea` 不能派生。要一个输入框，把它放在控件**里面**：在 `init` 里建好，用 `lnv_widget_append_internal` 接上。它不算内容，应用看不出来；`measure` 和 `arrange` 里要自己量、自己摆：

```c
static LnvResult editor_init(const LnvWidgetSelf *self)
{
    LnvNode field = {0u};
    LnvResult r = lnv_node_create(self->ui, LNV_WIDGET_TEXT_FIELD, &field);
    if (r != LNV_OK) return r;
    r = lnv_widget_append_internal(self, field);
    if (r != LNV_OK) lnv_node_destroy(self->ui, field);
    return r;
}

static LnvMeasureResult editor_measure(const LnvWidgetSelf *self, LnvConstraints c)
{
    return lnv_widget_measure_child(self, lnv_node_first_child(self->ui, self->node), c);
}

static void editor_arrange(const LnvWidgetSelf *self, LnvRect box)
{
    lnv_widget_arrange_child(self, lnv_node_first_child(self->ui, self->node), box);
}
```

基类是 `ScrollArea` 时，子节点是内容的一部分：在 `arrange` 里按 `scroll.view.x - scroll.x` 摆，滚动以后 `arrange` 会再来。

## 7.13 在 `.lnvl` 里用

登记过的类、它的属性和事件，布局文件里都能写。读布局的一方要先知道有这些类。

```c
static LnvResult load_layout(LnvUi *ui, const LnvFileSystem *files, LnvLayoutInstance **out_view)
{
    LnvLayoutLoadDesc load = lnv_layout_load_desc_default();
    LnvLayoutInstantiateDesc desc = lnv_layout_instantiate_desc_default();
    LnvLayoutSchema *schema = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutDiagList *diags = NULL;
    LnvLayoutDiag what;
    LnvResult r = lnv_layout_schema_create(ui, &schema); /* after all classes have been registered */
    if (r != LNV_OK) return r;
    load.fs = files;
    load.schema = schema; /* without it HexView is an unknown widget */
    r = lnv_layout_load_uri(lnv_ui_context(ui), "res://ui/main.lnvl", &load, &doc, &diags);
    if (r != LNV_OK && lnv_layout_diag_get(diags, 0u, &what) == LNV_OK) { /* why, and where */
        LNV_LOG_ERRORF(lnv_ui_context(ui), "app", "%s:%u: %s", what.file, (unsigned)what.line, what.message);
    }
    lnv_layout_diag_list_destroy(diags);
    lnv_layout_schema_release(schema);
    if (r != LNV_OK) return r;
    r = lnv_layout_instantiate(ui, doc, &desc, out_view);
    lnv_layout_doc_release(doc);
    return r;
}
```

布局里写 `onSelectionChange = "on_selection"` 时，这个名字指的是用 `lnv_ui_register_handler(ui, "on_selection", fn, user)` 登记的函数；`user` 要活到取消登记。放进布局的控件用 `lnv_ui_find(ui, lnv_ui_root(ui), "它的 id")` 找到，再调自己的 C 函数给它数据。

`layoutc` 和编辑器用的 `lnvl-ls` 不能运行你的程序，它们读一个文件 `widgets.json`：

1. 程序用 `lnv_layout_schema_write_json` 写出它，和布局文件放在一起，提交进仓库。
2. `layoutc check ui/main.lnvl --widgets ui/widgets.json`，`build` 也一样；`lnvl-ls` 的启动参数写 `--widgets ui/widgets.json`。
3. **写一个测试**，每次重新导出并和文件比较，否则改了属性以后工具说的和程序做的就不一样了。例子里的 `test_widgets_json` 可以直接抄。
4. `.gitattributes` 加一行 `widgets.json text eol=lf`，不然 Windows 上换行会变，比较就失败。
5. 重新导出以后，重启编辑器的语言服务器。

拿不到 `.lnvl` 里去的：节点类型的属性只能在 C 里设；名字不是字母、数字、下划线的类和属性会被略过，日志里有一行。带 `LNV_PROP_INHERITS` 的属性可以写在任何控件上，对它下面的全部有效。

## 7.14 测试

[`examples/widget-test-host/`](../../examples/widget-test-host/) 的 `host.h`、`host.c` 是一个没有窗口的宿主。用软件渲染，不需要显示器和显卡（macOS、iOS 没有软件设备，用真的显卡），时间只在 `host_frame` 里走，结果每次一样。`host_test.c` 是用法，也是一个测试该有的样子。

```c
#include "host.h"

static void rows_test(Host *h, LnvNode view)
{
    HostPicture before = host_picture(h), after;
    host_wheel(h, 100.0f, 100.0f, -1.0f, 0u);          /* waits for the next frame */
    host_frame(h, 16u);
    host_settle(h);                                    /* until the smooth scrolling has ended */
    after = host_picture(h);
    if (host_picture_diff(&before, &after, 0u, NULL) == 0u) printf("FAILED: the wheel does nothing\n");
    host_picture_save(h, &after, "after_wheel.png");   /* have a look at it */
    host_picture_free(&before);
    host_picture_free(&after);
    host_click(h, 100.0f, 50.0f, 0u);
    host_key(h, (LnvKey)'c', LNV_MOD_PRIMARY);
    host_frame(h, 16u);
    printf("copied: %s\n", host_clipboard(h));
    if (host_wants_frame(h)) printf("FAILED: asks for frames while nothing happens\n");
    host_print_semantics(h, view, stdout);
}
```

内容能很大的控件，抄这一条：缩放 1.5 倍，数据是 1 TB（回调里现算，不用真的有），走到末尾。`float` 算出来的位置在这里露馅：

```c
static void far_end_test(Host *h, LnvNode view)
{
    /* host_open with a scale of 1.5; `view` has 1 TB, for example 2^36 rows of 16 bytes */
    const LnvRect box = lnv_node_window_bounds(host_ui(h), view);
    LnvScrollState s = lnv_scroll_state_init();
    LnvRect row;
    uint64_t last;
    host_check(h, lnv_node_focus(host_ui(h), view, LNV_FOCUS_PROGRAM), "focus");
    host_key(h, LNV_KEY_END, LNV_MOD_PRIMARY);
    host_frame(h, 16u);
    host_settle(h);
    host_check(h, lnv_scroll_area_state(host_ui(h), view, &s), "lnv_scroll_area_state");
    last = s.row_count - 1u;
    row = lnv_scroll_row_rect(&s, last);
    if (!lnv_scroll_row_in_view(&s, last) || fabsf(row.y + row.h - (s.view.y + s.view.h)) > 0.01f) {
        printf("FAILED: Ctrl+End does not show the end\n");
    }
    host_click(h, box.x + s.view.x + 20.0f, box.y + row.y + 1.0f, 0u); /* a scroll bar may lie over the lower part of it */
    host_frame(h, 16u); /* now ask the widget what is selected: something in the row `last` */
}
```

- 要按键而不点它：`lnv_node_focus(ui, node, LNV_FOCUS_PROGRAM)`。
- 右键是 `host_right_click`，别的键盘布局是 `host_key_at`（给出 `scancode`），切换到别的窗口再回来是 `host_window_focus`。中键和一直按着的键：`host_button`、`host_key_down`、`host_key_up`；按着 Shift 移动：`host_mouse_move_with`；触控板：两指平移 `host_touchpad`、捏合 `host_pinch`；屏幕上的手指：`host_touch_down` 一组。还没有的输入，用 `lnv_ui_push_event` 自己送。
- `host_close` 会查泄漏：还有 Lunivect 的对象、还有内存没放掉就报错退出。内存只查从 `lnv_context_allocator(lnv_ui_context(ui))` 拿的，所以控件自己要内存时用 `lnv_alloc` 和它，不用 `malloc`。
- **`host_open_gpu`** 用真的显卡，只在要量时间时用：`host_last_frame_ms` 是 CPU 上 `lnv_ui_update` 加 `lnv_ui_draw` 的毫秒，两种设备差很多。比较图的检查用 `host_open`。
- 光标是 `host_cursor`，拖动的中间也查一次。
- 图里的字随系统的字体变，所以和同一次运行里拍的图比较，不要和另一台机器上存的文件比较。
- 把图存下来**看一看**，再写检查。大小正确、位置错开一格的控件，只查数值是发现不了的。

## 7.15 终端、节点图、时间轴

**终端**。内容是等高的行（7.9），行高用格子的高度，`flags` 写 `LNV_SCROLL_STICK_BOTTOM`；字用格子画（7.6），一行里每段颜色一次。光标闪烁在 7.3，选择和复制在 7.8～7.10。

丢掉最旧的行时，把内容的起点往下挪同样多：`c.y` 加上 `(double)丢掉的行数 * scroll.row_height`（`scroll` 是丢之前的状态），`c.row_count` 减去丢掉的。往上翻着看的人，画面不动；行号从还在的第一行算起。同一次 `arrange` 里字号也变了的话，起点不挪，改说 `c.at_row = (double)scroll.first_row - (double)丢掉的行数;`。

按键要变成字节发给里面的程序。**会写出字的键，`KEY_DOWN` 和 `TEXT_INPUT` 都会来**，只在一处处理，否则字母发两次。Ctrl+C 要发给程序，不是复制；macOS 上 Command+C 是复制，Ctrl+C 发给程序：

```c
typedef struct TermState {
    void (*send)(void *user, const char *bytes, size_t len); /* to the program in the terminal */
    void *user;
} TermState;

static bool term_send(const TermState *s, const char *bytes)
{
    s->send(s->user, bytes, strlen(bytes));
    return true;
}

static bool term_key(const LnvWidgetSelf *self, const LnvKeyEventData *key)
{
    const TermState *s = (const TermState *)self->state;
    const bool ctrl = (key->mods & LNV_MOD_CTRL) != 0u; /* of the keyboard as it is: here Ctrl and Command are not the same */
    const bool primary = (lnv_key_mods_normalize(key->mods) & LNV_MOD_PRIMARY) != 0u;
    char control[2] = {0, 0};
    if (key->key == (LnvKey)'c' && primary && (!ctrl || (key->mods & LNV_MOD_SHIFT) != 0u)) {
        return lnv_ui_set_clipboard_text(self->ui, "what is selected") == LNV_OK; /* Command+C, the Edit menu, Ctrl+Shift+C */
    }
    if (ctrl && (key->mods & LNV_MOD_ALT) == 0u && key->key >= (LnvKey)'a' && key->key <= (LnvKey)'z') { /* Ctrl+Alt is AltGr */
        control[0] = (char)(key->key - (LnvKey)'a' + 1u); /* Ctrl+C is 3 */
        return term_send(s, control);
    }
    switch (key->key) {
    case LNV_KEY_RETURN: return term_send(s, "\r");
    case LNV_KEY_BACKSPACE: return term_send(s, "\x7F");
    case LNV_KEY_ESCAPE: return term_send(s, "\x1B");
    case LNV_KEY_TAB: return term_send(s, "\t"); /* Tab does not leave the terminal: say so where the user can read it */
    case LNV_KEY_UP: return term_send(s, "\x1B[A");
    case LNV_KEY_DOWN: return term_send(s, "\x1B[B");
    case LNV_KEY_RIGHT: return term_send(s, "\x1B[C");
    case LNV_KEY_LEFT: return term_send(s, "\x1B[D");
    default: return false; /* what a key writes comes as TEXT_INPUT */
    }
}

static bool term_event(const LnvWidgetSelf *self, LnvUiEvent *e)
{
    switch (e->type) {
    case LNV_UI_EVENT_FOCUS_GAINED:
        lnv_widget_set_text_input(self, true, lnv_rect(0.0f, 0.0f, 1.0f, 17.0f)); /* where the caret is; again when it moves */
        return false;
    case LNV_UI_EVENT_TEXT_INPUT: return term_send((const TermState *)self->state, e->input->u.text.text);
    case LNV_UI_EVENT_KEY_DOWN: return term_key(self, &e->input->u.key);
    default: return false;
    }
}
```

**输出很快时**，读输出的线程一秒能给几千次。攒在一起，一帧取一次：

```c
typedef struct TermFeed { /* between the thread that reads and the UI. Stop the thread before the UI is destroyed */
    LnvMutex lock;        /* for `bytes` and `asked` */
    LnvStrBuf bytes;
    bool asked;           /* term_take is waiting to run */
    LnvUi *ui;
    LnvNode node;
} TermFeed;

static void term_take(LnvUi *ui, void *user) /* on the thread of the UI, at the beginning of the next frame */
{
    TermFeed *f = (TermFeed *)user;
    LnvStrBuf got;
    lnv_mutex_lock(&f->lock);
    got = f->bytes; /* all of it, and the thread can go on at once */
    lnv_strbuf_init(&f->bytes, lnv_context_allocator(lnv_ui_context(ui)));
    f->asked = false;
    lnv_mutex_unlock(&f->lock);
    /* change the lines of the terminal with got.data and got.len here */
    lnv_strbuf_destroy(&got);
    lnv_node_invalidate_layout(ui, f->node); /* once, however much has come */
}

static LnvResult term_give(TermFeed *f, const char *bytes, size_t len) /* on the thread that reads */
{
    LnvResult r;
    bool ask;
    lnv_mutex_lock(&f->lock);
    r = lnv_strbuf_append(&f->bytes, lnv_str_make(bytes, len));
    ask = r == LNV_OK && !f->asked;
    if (ask) f->asked = true;
    lnv_mutex_unlock(&f->lock);
    if (!ask) return r;
    r = lnv_ui_post(f->ui, term_take, f); /* also asks for a frame */
    if (r != LNV_OK) {
        lnv_mutex_lock(&f->lock);
        f->asked = false;
        lnv_mutex_unlock(&f->lock);
    }
    return r;
}
```

程序不停地输出时，给 `bytes` 定一个上限（例如 1 MB），满了就让读的线程等，不然内存一直涨。

**节点图**。坐标可以是负数，两个方向都滚、都缩放（7.9）。整个图放进一个变换里，节点和文字都按 1 倍的坐标画。文字只排一次：字形按最后的大小重新生成，放大、缩小以后都清楚，不用每一级重新排版。

下面是能用的骨架：画节点和连线、拖节点、从右边拉出连线、框选。**拖动只有一个状态和两个点**：按下时指针在内容的哪里，现在在控件的哪里。中间的样子每次画的时候现算，所以拖着时滚轮缩放、到了边缘自己滚动，都不用另外处理；取消就是把状态清掉。

```c
typedef struct GraphNode {
    double x, y;         /* its corner */
    float width, height;
    LnvTextLayout *name; /* made once, at zoom 1 */
    const char *spoken;  /* "Blur, from Image, to Output": the links of a node belong to what is read out */
    bool selected;
} GraphNode;

typedef struct GraphLink {
    uint32_t from, to;   /* from the right side of one node to the left side of the other */
} GraphLink;

typedef enum GraphDrag { GRAPH_NOTHING, GRAPH_MOVE, GRAPH_PULL, GRAPH_SELECT } GraphDrag;

typedef struct GraphState {
    GraphNode *nodes;      /* the last one lies on top */
    GraphLink *links;
    uint32_t node_count, link_count;
    GraphDrag drag;
    bool moved;            /* far enough that it is not a click */
    uint32_t grabbed;      /* the node of GRAPH_MOVE and GRAPH_PULL */
    uint64_t pointer_id;
    LnvVec2 pressed;       /* where the pointer went down, local to the widget */
    double from_x, from_y; /* the same in the graph */
    LnvVec2 pointer;       /* where it is now, local to the widget: what is under it changes when somebody zooms */
} GraphState;

static void graph_arrange(const LnvWidgetSelf *self, LnvRect box)
{
    const GraphState *s = (const GraphState *)self->state;
    double x0 = INFINITY, y0 = INFINITY, x1 = -INFINITY, y1 = -INFINITY;
    LnvZoomContent c = lnv_zoom_content_default();
    uint32_t i;
    for (i = 0u; i < s->node_count; ++i) {
        const GraphNode *n = &s->nodes[i];
        x0 = fmin(x0, n->x);
        y0 = fmin(y0, n->y);
        x1 = fmax(x1, n->x + (double)n->width);
        y1 = fmax(y1, n->y + (double)n->height);
    }
    c.flags |= LNV_ZOOM_WHEEL; /* not STICK_FIT: a node that is dropped further out would make all of it smaller */
    c.area = box;
    c.ends_x = c.ends_y = LNV_ZOOM_ENDS_FREE;
    if (s->node_count > 0u) {
        c.x = x0;
        c.y = y0;
        c.width = x1 - x0;
        c.height = y1 - y0;
    }
    (void)lnv_scroll_area_set_zoom_content(self->ui, self->node, &c, NULL);
}

static bool graph_view(const LnvWidgetSelf *self, LnvZoomState *out)
{
    *out = lnv_zoom_state_init();
    return lnv_scroll_area_zoom_state(self->ui, self->node, out) == LNV_OK;
}

/* The corner of a node, minus the origin, for drawing with z->to_view. What is dragged is drawn where it would be dropped. */
static LnvVec2 graph_corner(const GraphState *s, const LnvZoomState *z, uint32_t node)
{
    double x = s->nodes[node].x, y = s->nodes[node].y;
    if (s->drag == GRAPH_MOVE && s->moved && s->nodes[node].selected) {
        double to_x, to_y;
        lnv_zoom_from_view(z, s->pointer, &to_x, &to_y);
        x += to_x - s->from_x;
        y += to_y - s->from_y;
    }
    return lnv_vec2((float)(x - z->origin_x), (float)(y - z->origin_y));
}

static LnvVec2 graph_port(const GraphState *s, const LnvZoomState *z, uint32_t node, bool output)
{
    const LnvVec2 at = graph_corner(s, z, node);
    return lnv_vec2(at.x + (output ? s->nodes[node].width : 0.0f), at.y + s->nodes[node].height * 0.5f);
}

static LnvVec2 curve_point(const LnvVec2 c[4], float t) /* of a cubic Bezier curve */
{
    const float u = 1.0f - t, k0 = u * u * u, k1 = 3.0f * u * u * t, k2 = 3.0f * u * t * t, k3 = t * t * t;
    return lnv_vec2(k0 * c[0].x + k1 * c[1].x + k2 * c[2].x + k3 * c[3].x, k0 * c[0].y + k1 * c[1].y + k2 * c[2].y + k3 * c[3].y);
}

/* `dip`: a DIP of the screen in the units of the graph, 1 / zoom. As many straight pieces as it takes that nobody sees them. */
static void graph_draw_link(LnvCanvas *canvas, const LnvZoomState *z, LnvVec2 from, LnvVec2 to, float dip, const LnvPaint *paint)
{
    const float reach = fmaxf(fabsf(to.x - from.x) * 0.5f, 40.0f);
    const LnvVec2 c[4] = {from, {from.x + reach, from.y}, {to.x - reach, to.y}, to};
    const LnvVec2 a = lnv_vec2(c[0].x - 2.0f * c[1].x + c[2].x, c[0].y - 2.0f * c[1].y + c[2].y);
    const LnvVec2 b = lnv_vec2(c[1].x - 2.0f * c[2].x + c[3].x, c[1].y - 2.0f * c[2].y + c[3].y);
    const float bend = sqrtf(fmaxf(lnv_vec2_dot(a, a), lnv_vec2_dot(b, b)));
    const uint32_t pieces = (uint32_t)lnv_clampf(ceilf(sqrtf(0.75f * bend / (0.2f * dip))), 1.0f, 32.0f);
    const float left = fminf(from.x, c[2].x), right = fmaxf(to.x, c[1].x), top = fminf(from.y, to.y), bottom = fmaxf(from.y, to.y);
    LnvVec2 points[33];
    LnvStroke stroke;
    uint32_t i;
    if (!lnv_zoom_in_view(z, z->origin_x + (double)left, z->origin_y + (double)top, (double)(right - left), (double)(bottom - top))) return;
    for (i = 0u; i <= pieces; ++i) points[i] = curve_point(c, (float)i / (float)pieces);
    memset(&stroke, 0, sizeof(stroke));
    stroke.width = fmaxf(2.0f, 1.25f * dip); /* not thinner than that on the screen */
    lnv_canvas_stroke_polyline(canvas, points, pieces + 1u, &stroke, paint);
}

static void graph_draw(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    const GraphState *s = (const GraphState *)self->state;
    const LnvPaint fill = lnv_paint_solid(lnv_color8(200u, 215u, 240u, 255u)); /* a real widget asks the theme: 7.7 */
    const LnvPaint chosen = lnv_paint_solid(lnv_color8(120u, 165u, 250u, 255u)), line = lnv_paint_solid(lnv_color8(110u, 110u, 120u, 255u));
    const LnvPaint area = lnv_paint_solid(lnv_color8(120u, 165u, 250u, 60u));
    LnvZoomState z;
    LnvVec2 here;
    double x, y;
    float dip;
    uint32_t i;
    LNV_UNUSED(bounds);
    if (!graph_view(self, &z)) return;
    dip = (float)(1.0 / z.zoom_x);
    lnv_zoom_from_view(&z, s->pointer, &x, &y);
    here = lnv_vec2((float)(x - z.origin_x), (float)(y - z.origin_y));
    lnv_canvas_push_clip_rect(canvas, z.view);
    lnv_canvas_push_transform(canvas, &z.to_view);
    for (i = 0u; i < s->link_count; ++i) {
        graph_draw_link(canvas, &z, graph_port(s, &z, s->links[i].from, true), graph_port(s, &z, s->links[i].to, false), dip, &line);
    }
    for (i = 0u; i < s->node_count; ++i) {
        const GraphNode *n = &s->nodes[i];
        const LnvVec2 at = graph_corner(s, &z, i);
        if (!lnv_zoom_in_view(&z, z.origin_x + (double)at.x, z.origin_y + (double)at.y, (double)n->width, (double)n->height)) continue;
        lnv_canvas_fill_rounded_rect(canvas, lnv_rect(at.x, at.y, n->width, n->height), lnv_corner_radii(6.0f), n->selected ? &chosen : &fill);
        if (n->name != NULL && z.zoom_x >= 0.4) { /* smaller than that nobody can read it */
            lnv_canvas_draw_text_layout(canvas, n->name, lnv_vec2(at.x + 8.0f, at.y + 6.0f));
        }
    }
    if (s->drag == GRAPH_PULL && s->moved) graph_draw_link(canvas, &z, graph_port(s, &z, s->grabbed, true), here, dip, &line);
    if (s->drag == GRAPH_SELECT && s->moved) {
        const float from_x = (float)(s->from_x - z.origin_x), from_y = (float)(s->from_y - z.origin_y);
        lnv_canvas_fill_rect(canvas, lnv_rect(fminf(from_x, here.x), fminf(from_y, here.y), fabsf(here.x - from_x), fabsf(here.y - from_y)), &area);
    }
    lnv_canvas_pop(canvas);
    lnv_canvas_pop(canvas);
}

static uint32_t graph_node_at(const LnvWidgetSelf *self, LnvVec2 at) /* UINT32_MAX: none */
{
    const GraphState *s = (const GraphState *)self->state;
    LnvZoomState z;
    double x, y;
    uint32_t i;
    if (!graph_view(self, &z)) return UINT32_MAX;
    lnv_zoom_from_view(&z, at, &x, &y);
    for (i = s->node_count; i > 0u; --i) {
        const GraphNode *n = &s->nodes[i - 1u];
        if (x >= n->x && x < n->x + (double)n->width && y >= n->y && y < n->y + (double)n->height) return i - 1u;
    }
    return UINT32_MAX;
}

static void graph_drop(const LnvWidgetSelf *self, GraphState *s) /* the button is up */
{
    const GraphDrag drag = s->drag;
    LnvZoomState z;
    double x, y;
    uint32_t i, hit;
    s->drag = GRAPH_NOTHING;
    lnv_node_invalidate_render(self->ui, self->node);
    if (!graph_view(self, &z)) return;
    lnv_zoom_from_view(&z, s->pointer, &x, &y);
    if (drag == GRAPH_SELECT) { /* a click on nothing selects nothing */
        for (i = 0u; i < s->node_count; ++i) {
            GraphNode *n = &s->nodes[i];
            n->selected = s->moved && n->x < fmax(x, s->from_x) && n->x + (double)n->width > fmin(x, s->from_x) &&
                          n->y < fmax(y, s->from_y) && n->y + (double)n->height > fmin(y, s->from_y);
        }
    } else if (s->moved && drag == GRAPH_MOVE) { /* the application has the nodes: raise an event (7.5), and it changes them */
        for (i = 0u; i < s->node_count; ++i) {
            if (!s->nodes[i].selected) continue;
            s->nodes[i].x += x - s->from_x;
            s->nodes[i].y += y - s->from_y;
        }
        lnv_node_invalidate_layout(self->ui, self->node); /* all of it may be larger now */
    } else if (s->moved) { /* the same with a link */
        hit = graph_node_at(self, s->pointer);
        if (hit != UINT32_MAX && hit != s->grabbed) LNV_LOG_INFOF(lnv_ui_context(self->ui), "graph", "%u to %u", (unsigned)s->grabbed, (unsigned)hit);
    }
}

static bool graph_event(const LnvWidgetSelf *self, LnvUiEvent *e)
{
    GraphState *s = (GraphState *)self->state;
    LnvZoomState z;
    double x, y;
    uint32_t i, hit;
    bool on_port;
    switch (e->type) {
    case LNV_UI_EVENT_POINTER_DOWN: /* the middle button, and the left one with Space, do not come here: they move the view */
        if (e->input->u.pointer.button != LNV_BUTTON_LEFT || !graph_view(self, &z)) return false;
        s->pointer_id = e->input->u.pointer.pointer_id;
        if (lnv_node_capture_pointer(self->ui, self->node, s->pointer_id) != LNV_OK) return false;
        s->pressed = s->pointer = e->position;
        lnv_zoom_from_view(&z, e->position, &s->from_x, &s->from_y);
        s->moved = false;
        s->grabbed = hit = graph_node_at(self, e->position);
        if (hit == UINT32_MAX) s->drag = GRAPH_SELECT;
        else if (s->from_x > s->nodes[hit].x + (double)s->nodes[hit].width - 12.0) s->drag = GRAPH_PULL;
        else s->drag = GRAPH_MOVE;
        if (s->drag == GRAPH_MOVE && !s->nodes[hit].selected) { /* of several that are selected all are moved */
            for (i = 0u; i < s->node_count; ++i) s->nodes[i].selected = i == hit;
        }
        lnv_node_invalidate_render(self->ui, self->node);
        return true;
    case LNV_UI_EVENT_POINTER_MOVE:
        if (s->drag != GRAPH_NOTHING) {
            s->pointer = e->position;
            s->moved = s->moved || hypotf(e->position.x - s->pressed.x, e->position.y - s->pressed.y) > 4.0f;
            if (s->moved) (void)lnv_scroll_area_follow_pointer(self->ui, self->node, e); /* beside the view it scrolls */
            lnv_node_invalidate_render(self->ui, self->node);
            return true;
        }
        if (!graph_view(self, &z)) return false;
        lnv_zoom_from_view(&z, e->position, &x, &y);
        hit = graph_node_at(self, e->position);
        on_port = hit != UINT32_MAX && x > s->nodes[hit].x + (double)s->nodes[hit].width - 12.0;
        (void)lnv_node_set_enum(self->ui, self->node, LNV_PROP_CURSOR,
                                hit == UINT32_MAX ? LNV_CURSOR_DEFAULT : (on_port ? LNV_CURSOR_CROSSHAIR : LNV_CURSOR_MOVE));
        return false;
    case LNV_UI_EVENT_SCROLL: /* the graph has moved under the pointer */
        if (s->drag != GRAPH_NOTHING) lnv_node_invalidate_render(self->ui, self->node);
        return false;
    case LNV_UI_EVENT_POINTER_UP:
        if (s->drag == GRAPH_NOTHING || e->input->u.pointer.button != LNV_BUTTON_LEFT) return false; /* the right one can be clicked in between */
        s->pointer = e->position;
        graph_drop(self, s);
        return true;
    case LNV_UI_EVENT_KEY_DOWN:
        if (e->input->u.key.key != LNV_KEY_ESCAPE || s->drag == GRAPH_NOTHING) return false;
        s->drag = GRAPH_NOTHING;
        lnv_ui_release_pointer(self->ui, s->pointer_id);
        lnv_node_invalidate_render(self->ui, self->node);
        return true;
    case LNV_UI_EVENT_POINTER_CANCEL: /* another window, a second finger: as if nothing had happened */
        s->drag = GRAPH_NOTHING;
        lnv_node_invalidate_render(self->ui, self->node);
        return false;
    default:
        return false;
    }
}

/* How far `p` is from a curve: from 24 straight pieces of it. */
static float curve_distance(const LnvVec2 c[4], LnvVec2 p)
{
    LnvVec2 from = c[0];
    float best = INFINITY;
    int i;
    for (i = 1; i <= 24; ++i) {
        const LnvVec2 to = curve_point(c, (float)i / 24.0f);
        const LnvVec2 along = lnv_vec2_sub(to, from), away = lnv_vec2_sub(p, from);
        const float length2 = lnv_vec2_dot(along, along);
        const float part = length2 > 0.0f ? lnv_clampf(lnv_vec2_dot(away, along) / length2, 0.0f, 1.0f) : 0.0f;
        const LnvVec2 miss = lnv_vec2_sub(away, lnv_vec2_scale(along, part));
        best = fminf(best, sqrtf(lnv_vec2_dot(miss, miss)));
        from = to;
    }
    return best;
}
```

- **打开、换一份图时看全部**：换了数据，先调 `lnv_node_invalidate_layout`，再调 `lnv_scroll_area_zoom_to_show(ui, node, NAN, NAN, NAN, NAN, false)`，第一次布局之前也行。
- **连线用 `lnv_canvas_stroke_curves`**，画在节点之前：一次给出全部，看不见的不用自己筛，每条两头可以各有一种颜色，颜色不限多少种。例子在 [Render2D 指南](02-render2d-and-text.md) 2.2 节，代价见 7.16。
- **找看得见的、点中的**：从头到尾查一遍就行，一万个约 10 微秒（和 7.6 同一台机器）。几十万个才值得用 `lunivect/game2d.h` 的 `LnvG2dSpatialGrid`（模块 `Lunivect::Game2D`，还在试验阶段）。
- 点连线的容差按屏幕算：`curve_distance(…) * (float)z.zoom_x < 6.0f`。先用四个控制点的外框筛掉离得远的。
- 端口的半径也按屏幕算，手指再大一倍多：`(手指 ? 22 : 9) / z.zoom_x`。
- 对齐到格子：把新位置取成 `round(x / grid) * grid`，不是把移动的距离取整，否则原来没对齐的一直对不齐。
- 每换一次比例，看得见的字形都要按新的大小重新生成。五十来个节点、每个一行字，一直不停地缩放时每帧约 0.4 毫秒，停着时 0.1 毫秒（同一台机器，独立显卡）。
- **读屏**：控件的角色写 `LNV_ROLE_GRAPH`，看得见的每个节点是自己加的一部分，角色 `LNV_ROLE_LIST_ITEM`，**连到哪里写进名字里**：没有“连线”这种角色，读屏软件的用户靠名字知道图的样子。

```c
static uint32_t graph_parts(const LnvWidgetSelf *self, uint32_t *out_ids, uint32_t max)
{
    const GraphState *s = (const GraphState *)self->state;
    LnvZoomState z;
    uint32_t i, count = 0u;
    if (!graph_view(self, &z)) return 0u;
    for (i = 0u; i < s->node_count; ++i) {
        const GraphNode *n = &s->nodes[i];
        if (!lnv_zoom_in_view(&z, n->x, n->y, (double)n->width, (double)n->height)) continue;
        if (count < max) out_ids[count] = i + 1u; /* never 0: that is the widget */
        ++count;
    }
    return count;
}

static LnvResult graph_part_info(const LnvWidgetSelf *self, uint32_t id, LnvSemanticInfo *info)
{
    const GraphState *s = (const GraphState *)self->state;
    const LnvRect box = lnv_node_window_bounds(self->ui, self->node);
    const GraphNode *n;
    LnvZoomState z;
    LnvRect r;
    if (id == 0u) return LNV_OK;
    if (id > s->node_count || !graph_view(self, &z)) return LNV_ERR_NOT_FOUND;
    n = &s->nodes[id - 1u];
    if (!lnv_zoom_in_view(&z, n->x, n->y, (double)n->width, (double)n->height)) return LNV_ERR_NOT_FOUND;
    r = lnv_zoom_rect(&z, n->x, n->y, (double)n->width, (double)n->height);
    info->base.role = LNV_ROLE_LIST_ITEM;
    info->base.name = n->spoken;
    info->base.actions = LNV_SEM_ACTION_SELECT; /* semantic_action gets it with this id */
    info->bounds_dip = lnv_rect(box.x + r.x, box.y + r.y, r.w, r.h);
    return LNV_OK;
}

static uint32_t graph_part_at(const LnvWidgetSelf *self, LnvVec2 local_point)
{
    const uint32_t i = graph_node_at(self, local_point);
    return i == UINT32_MAX ? 0u : i + 1u;
}
```

- **撤销**：`lunivect/core/undo.h` 的 `LnvUndoStack`，每个改动登记“做”和“撤销”两个函数，一串拖动能合成一步。

**时间轴**。横向一个单位是一秒，纵向不缩放。左边的轨道名和上面的刻度尺**不在 `area` 里**，自己画，位置用 `lnv_zoom_to_view` 问，就和内容对得上：

```c
typedef struct TimelineState {
    double seconds;          /* how long all of it is */
    uint32_t tracks;
    double play;             /* where the playhead is, seconds */
    bool playing;
    LnvTextLayout *label[64]; /* on the ruler, by the number of the mark: enough for 64 of them in view. Destroyed in `fini` */
    double label_of[64];
    uint64_t label_key;
} TimelineState;

#define TIMELINE_NAMES 96.0f /* the names of the tracks, to the left */
#define TIMELINE_RULER 22.0f
#define TIMELINE_TRACK 40.0  /* the height of a track, DIP */

static void timeline_arrange(const LnvWidgetSelf *self, LnvRect box)
{
    const TimelineState *s = (const TimelineState *)self->state;
    LnvZoomContent c = lnv_zoom_content_default(); /* ends HARD: nothing before 0 */
    c.flags = LNV_ZOOM_X | LNV_ZOOM_CTRL_WHEEL | LNV_ZOOM_PINCH | LNV_ZOOM_MIDDLE_DRAG | LNV_SCROLL_WHEEL_SIDEWAYS; /* Space plays */
    c.area = lnv_rect(box.x + TIMELINE_NAMES, box.y + TIMELINE_RULER, fmaxf(0.0f, box.w - TIMELINE_NAMES), fmaxf(0.0f, box.h - TIMELINE_RULER));
    c.width = s->seconds;
    c.height = TIMELINE_TRACK * (double)s->tracks;
    c.min_zoom = 0.5; /* DIP for a second */
    c.max_zoom = 5000.0;
    c.min_zoom_y = c.max_zoom_y = 1.0;
    c.fit_zoom = 5000.0; /* to show a short clip it may be as large as anything */
    (void)lnv_scroll_area_set_zoom_content(self->ui, self->node, &c, NULL);
}

/* From one mark to the next, seconds: the smallest step that people count in and that leaves `room` DIP for each number. */
static double timeline_step(double zoom, double room)
{
    static const double steps[] = {0.01, 0.02, 0.05, 0.1, 0.2, 0.5, 1.0, 2.0, 5.0, 10.0, 15.0, 30.0, 60.0, 120.0, 300.0, 600.0, 900.0, 1800.0};
    uint32_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(steps); ++i) {
        if (steps[i] * zoom >= room) return steps[i];
    }
    return 3600.0 * ceil(room / (3600.0 * zoom));
}

static LnvTextLayout *timeline_label(const LnvWidgetSelf *self, TimelineState *s, double mark, double step) /* made once, not in each frame */
{
    const uint32_t slot = (uint32_t)fmod(mark, 64.0);
    const double t = mark * step;
    char text[32];
    if (s->label[slot] != NULL && s->label_of[slot] == t) return s->label[slot];
    lnv_text_layout_destroy(s->label[slot]);
    s->label[slot] = NULL;
    s->label_of[slot] = t;
    if (step < 1.0) (void)snprintf(text, sizeof(text), "%d:%05.2f", (int)(t / 60.0), fmod(t, 60.0));
    else (void)snprintf(text, sizeof(text), "%d:%02d", (int)(t / 60.0), (int)fmod(t + 0.5, 60.0));
    (void)lnv_widget_make_text(self, text, SIZE_MAX, 0.0f, 0.0f, &s->label[slot]);
    return s->label[slot];
}

static void timeline_draw(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    TimelineState *s = (TimelineState *)self->state;
    const LnvPaint line = lnv_paint_solid(lnv_color8(128u, 128u, 128u, 90u)), head = lnv_paint_solid(lnv_color8(220u, 50u, 50u, 255u));
    const float scale = lnv_node_content_scale(self->ui, self->node), pixel = fmaxf(1.0f, roundf(scale)) / scale;
    LnvZoomState z = lnv_zoom_state_init();
    LnvTextStyle style;
    LnvRect ruler;
    uint64_t key = 0u;
    double step, mark, last;
    float x;
    uint32_t i;
    LNV_UNUSED(bounds);
    if (lnv_scroll_area_zoom_state(self->ui, self->node, &z) != LNV_OK || !(z.view.w > 0.0f)) return;
    if (lnv_node_text_style(self->ui, self->node, &style, &key) == LNV_OK && key != s->label_key) { /* another font */
        for (i = 0u; i < 64u; ++i) {
            lnv_text_layout_destroy(s->label[i]);
            s->label[i] = NULL;
        }
        s->label_key = key;
    }
    step = timeline_step(z.zoom_x, fmax(64.0, (double)z.view.w / 60.0));
    last = floor((z.x + (double)z.view.w / z.zoom_x) / step);
    ruler = lnv_rect(z.view.x, z.view.y - TIMELINE_RULER, z.view.w, TIMELINE_RULER); /* it moves sideways only */
    lnv_canvas_push_clip_rect(canvas, lnv_rect(ruler.x, ruler.y, ruler.w, ruler.h + z.view.h));
    for (mark = fmax(0.0, floor(z.x / step)); mark <= last; mark += 1.0) {
        const LnvTextLayout *text = timeline_label(self, s, mark, step);
        x = roundf(lnv_zoom_to_view(&z, mark * step, 0.0).x * scale) / scale;
        lnv_canvas_fill_rect(canvas, lnv_rect(x, ruler.y, pixel, ruler.h + z.view.h), &line);
        if (text != NULL) lnv_canvas_draw_text_layout(canvas, text, lnv_vec2(x + 4.0f, ruler.y + 2.0f));
    }
    lnv_canvas_pop(canvas);
    lnv_canvas_push_clip_rect(canvas, lnv_rect(z.view.x - TIMELINE_NAMES, z.view.y, TIMELINE_NAMES + z.view.w, z.view.h));
    for (i = 0u; i < s->tracks; ++i) { /* the names move up and down only; draw the clips here as well */
        const LnvRect track = lnv_zoom_rect(&z, 0.0, TIMELINE_TRACK * (double)i, s->seconds, TIMELINE_TRACK);
        if (track.y >= z.view.y + z.view.h || track.y + track.h <= z.view.y) continue;
        lnv_canvas_fill_rect(canvas, lnv_rect(z.view.x - TIMELINE_NAMES, track.y + track.h - pixel, TIMELINE_NAMES + z.view.w, pixel), &line);
    }
    lnv_canvas_pop(canvas);
    x = roundf(lnv_zoom_to_view(&z, s->play, 0.0).x * scale) / scale;
    if (x >= z.view.x && x < z.view.x + z.view.w) lnv_canvas_fill_rect(canvas, lnv_rect(x, ruler.y, 2.0f * pixel, ruler.h + z.view.h), &head);
}

enum { TIMELINE_PLAYS = 1 };

static bool timeline_event(const LnvWidgetSelf *self, LnvUiEvent *e)
{
    TimelineState *s = (TimelineState *)self->state;
    LnvZoomState z = lnv_zoom_state_init();
    if (e->type != LNV_UI_EVENT_TIMER || ((const LnvTimerEventArgs *)e->args)->id != TIMELINE_PLAYS || !s->playing) return false;
    s->play = (double)lnv_ui_time_ns(self->ui) * 1e-9; /* ask the clock of the sound, do not add up the frames */
    if (lnv_scroll_area_zoom_state(self->ui, self->node, &z) == LNV_OK && s->play > z.x + 0.9 * (double)z.view.w / z.zoom_x) {
        (void)lnv_scroll_area_scroll_to(self->ui, self->node, s->play * z.zoom_x, NAN, true); /* the next page */
    }
    lnv_node_invalidate_render(self->ui, self->node);
    (void)lnv_widget_set_timer(self, TIMELINE_PLAYS, lnv_ui_time_ns(self->ui) + 1); /* again in the next frame */
    return true;
}
```

- 开始时一秒占几个 DIP：在 `init` 里 `lnv_scroll_area_zoom_by(self->ui, self->node, lnv_vec2(NAN, NAN), 50.0, 1.0, false)`。
- **播放头每帧都动，整个控件就每帧都重画**，现在没有办法只画一小条。所以 `draw` 里不排字、不读数据，波形预先算好每一级的最大最小值；代价按 7.16 的表估。
- 波形：一像素一根竖线，用 `lnv_canvas_fill_rect`，一轨最多就是视口的宽度那么多根，和录音多长没有关系。
- 剪辑的两端能拖：指针在那里时把 `cursor` 设成 `LNV_CURSOR_RESIZE_EW`，按下时捕获指针，拖动时一直是它；手指用 `touch_drag`（7.8）。
- 时间存成整数（采样数、帧数），画的时候才变成秒。

**没有现成的接口，要自己写的**：点到曲线的距离（上面那段）、对齐和吸附、自动排布、连线绕开节点、终端的控制序列解析、画线字符拼严、折行的长文字编辑。

### 自己用显卡画：`prepare`

画布画不了的东西（三维画面、自己的着色器、别的引擎），先画进一张自己的纹理，`draw` 里再用 `lnv_canvas_draw_texture` 贴上去。**不要在 `draw` 里提交命令**，画纹理有专门的时候：`prepare`，它在 `lnv_ui_draw` 画任何东西之前调用。三维场景不用自己写，有 [`Viewport3D`](03-ui-and-themes.md#322-三维画面viewport3d)。

```c
#include "lunivect/gpu.h"
#include "lunivect/ui_custom.h"

#include <math.h>
#include <string.h>

typedef struct EngineView {
    LnvGpuDevice *device;
    LnvGpuTexture texture;
    uint32_t w, h;
    uint64_t generation;
    bool fresh; /* what is in the texture is right */
} EngineView;

static LnvResult engine_draw(LnvGpuDevice *device, LnvGpuTexture target, uint32_t w, uint32_t h)
{
    /* Yours: here only one colour. */
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuColorAttachment color;
    LnvGpuRenderPassDesc pass;
    LnvResult r = lnv_gpu_acquire_command_buffer(device, &cmd);
    LNV_UNUSED(w);
    LNV_UNUSED(h);
    if (r != LNV_OK) return r;
    memset(&color, 0, sizeof(color));
    color.texture = target;
    color.load = LNV_GPU_LOAD_CLEAR;
    color.store = LNV_GPU_STORE_STORE;
    color.clear[2] = color.clear[3] = 1.0f; /* blue; multiplied by alpha, if that is below 1 */
    pass = lnv_gpu_render_pass_desc_default();
    pass.color = &color;
    pass.color_count = 1u;
    lnv_gpu_cmd_begin_render_pass(cmd, &pass);
    lnv_gpu_cmd_end_render_pass(cmd);
    return lnv_gpu_submit(device, cmd);
}

static void engine_let_go(EngineView *s)
{
    if (s->texture.id != 0u) lnv_gpu_texture_destroy(s->device, s->texture);
    s->texture.id = 0u;
}

static void engine_prepare(const LnvWidgetSelf *self, const LnvWidgetPrepare *info)
{
    EngineView *s = (EngineView *)self->state;
    const uint32_t w = (uint32_t)lroundf(info->bounds.w * info->content_scale), h = (uint32_t)lroundf(info->bounds.h * info->content_scale);
    if (!info->in_view || w == 0u || h == 0u) { /* out of view for a while: only the memory */
        engine_let_go(s);
        return;
    }
    if (s->w != w || s->h != h) engine_let_go(s);
    if (s->texture.id != 0u && s->fresh && s->generation == lnv_gpu_device_generation(info->device)) return;
    if (s->texture.id == 0u) {
        LnvGpuTextureDesc d = lnv_gpu_texture_desc_default();
        d.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        d.width = w;
        d.height = h;
        d.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED;
        if (lnv_gpu_texture_create(info->device, &d, NULL, &s->texture) != LNV_OK) return;
    }
    s->device = info->device;
    s->w = w;
    s->h = h;
    s->generation = lnv_gpu_device_generation(info->device);
    s->fresh = engine_draw(info->device, s->texture, w, h) == LNV_OK;
}

static void engine_paint(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    const EngineView *s = (const EngineView *)self->state;
    if (s->texture.id == 0u) return;
    lnv_canvas_draw_texture(canvas, s->texture, NULL, bounds, lnv_color8(255u, 255u, 255u, 255u), LNV_CANVAS_SAMPLING_LINEAR);
}

static void engine_fini(const LnvWidgetSelf *self) { engine_let_go((EngineView *)self->state); }

static LnvResult engine_register(LnvUi *ui)
{
    static LnvWidgetCallbacks callbacks;
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    callbacks = lnv_widget_callbacks_init();
    callbacks.prepare = engine_prepare;
    callbacks.draw = engine_paint;
    callbacks.fini = engine_fini;
    d.name = "EngineView";
    d.callbacks = &callbacks;
    d.state_size = sizeof(EngineView);
    return lnv_ui_register_widget(ui, &d, NULL);
}
```

- **应用不用做什么**：`LnvApp`、自己写的循环、嵌进别人的程序，只要调 `lnv_ui_draw`（或 `lnv_ui_draw_viewport`），`prepare` 就会来，在弹出层和浮动窗口里也一样。
- 看得见的控件每画一帧来一次，所以**先看要不要重画**：内容变了，自己把 `fresh` 设成 false，再调 `lnv_node_invalidate_render`。
- 一直在动的，在 `prepare` 的最后调 `lnv_node_invalidate_render` 要下一帧。`draw` 里不要这样做。
- 滚出去、标签页没选中、折叠起来满两秒，`in_view` 是 false 的来一次；窗口最小化时马上来。这时没有打开的帧，只放掉占显存的东西。之后又看得见时照常来，重新建。`MirrorView` 照着它不算看得见：原来的那个滚出去以后，镜子里停在最后一次的画面，放掉以后是空的。
- 和 `draw` 一样不能改界面；`bounds` 和 `draw` 里的一样，乘 `content_scale` 就是像素。
- 显卡重置以后纹理还在，里面的画没了，所以要比 `lnv_gpu_device_generation`。着色器和管线不用管，缓冲和贴图的内容要自己再传一遍（[第 6 章](06-embedding.md)）。
- 纹理里的颜色按 sRGB 存、乘过 alpha，就和界面别的颜色一致；宽颜色的窗口里也是。
## 7.16 画一样东西要多少

控件重画一次就是把看得见的全部再画一遍，每帧都动的东西（播放头、拖动、滚动）就每帧付一次。60 帧每秒时一帧有 16.7 毫秒，要留给程序的别的部分；一个控件最好在 4 毫秒以内。

2026-12-27 在一台笔记本上量的（Core i7-14650HX、GeForce RTX 4070 Laptop、Windows 11，Direct3D 11，Release，窗口 1600 × 1000、100% 缩放），41 帧的中位数。**“处理器”是 `lnv_ui_update` 加 `lnv_ui_draw` 的时间，每一样东西多少微秒**；数量级比准确的数字要紧，别的机器会差几倍。软件设备是没有显卡时用的那一种（远程桌面、虚拟机），测试宿主默认也用它。

| 画什么 | 显卡，微秒 | 软件设备，微秒 | 一帧的临时内存 | 说明 |
|---|---|---|---|---|
| 矩形、圆角矩形、描边的圆角矩形、一段线 | 0.2 | 0.35 | 128 字节 | 一万个 2 毫秒 |
| 图片（同一张） | 0.2 | 0.4 | 128 字节 | |
| `push_opacity`，画一个矩形，`pop` | 0.2 | 0.4 | 128 字节 | 不多花 |
| `push_clip_rect`，画一个矩形，`pop` | 0.6 | 7～8 | 128 字节 | 每换一次裁剪，就不能和前面的合在一起画。先排好次序，同一个裁剪里的一起画 |
| 9 个点的折线 | 1.5 | 2.5 | 1 KB | |
| 17 个点的折线 | 2.7 | 5.2 | 2 KB | 渐变色的多 0.3 |
| `lnv_canvas_stroke_path` 画一条贝塞尔曲线 | 2.4 | 3.7 | 1.5 KB | 这是第一帧，切成直线段；长的、弯的切得多。形状不变的留到下一帧，只要一半 |
| 小图形、图标，`_fill_path` 或 `_stroke_path` | 1～2 | — | 128 字节 | 64 × 64 像素以内、一种颜色、第二帧起。第一帧，以及大小或形状每帧都变时，15～30 |
| `lnv_canvas_stroke_curves`，每条曲线 | 0.2 | 0.3 | 约 70～100 字节 | 连线用它。没有显卡时像素也由处理器算：一万条 60 × 30 的要 30 毫秒才画完 |
| 排好的一段字，6 个字母 | 0.9 | 1.7 | 每个字 128 字节 | 排好的留着用 |
| 现排现画，6 个字母 | 14 | 15 | 同上 | 所以内容没变就不要重新排（7.6） |
| 第一次出现的汉字，每个 | 90 | 90 | 约 7 KB | 只有第一次。滚动到没见过的内容时，一屏新字要几毫秒；换字号也算新字 |
| `push_layer`，100 × 60，两个矩形 | 5.5 | 38 | — | 另有一块一样大的显存。只在真的要整组半透明、混合或滤镜时用 |

上限。超过了只少那一笔，窗口的其余部分照画；日志里有一条，说明是哪个函数、超过了哪个上限：

| 什么 | 上限 | 超过了 | 怎么避开 |
|---|---|---|---|
| 三种颜色以上的渐变 | 整个窗口每帧 256 种 | 后面的只用头尾两种颜色 | 只有两种颜色、位置是 0 和 1 的不占名额 |
| 一条路径的点 | 65 536 | 这条不画 | 分成几条 |
| 一条折线的点 | 1024 | 这条不画 | 分成几条，接头处重复一个点；或者用 `_stroke_path` |
| 一次 `_stroke_curves` 的曲线 | 65 536 | 这一次的都不画 | 分几次调用 |
| 裁剪、变换、图层叠几层 | 64；图层 8 | 多出来的那几层里面都不画 | — |

只有内存不够、显卡丢失，才整个窗口这一帧都不画。

还有不是画画的：

- **界面里节点多**：指针停着时，只在有东西动过以后才重新找它下面是谁，一万个节点时一次 0.25～0.5 毫秒；没有东西动时不花。你的一千样东西画在**一个**控件里，就只算一个节点。
- **只画看得见的**。一万个节点、一万五千条连线的图，读一遍数据 8 毫秒；拉近到只看见 60 个节点时，一帧 2 毫秒，不管全图多大。缩得很小、几千个都看得见时，不画字、不画阴影和圆角，用一个矩形代替（7.15）。
- 自己量：测试宿主的 `host_last_frame_ms`，它就是上面的“处理器”；真的显卡用 `host_open_gpu`。

## 7.17 检查清单

- [ ] 浅色、深色、高对比度三套主题各存一张图，字都看得清
- [ ] 100%、150%、200% 各一张，细线不发虚，格子不参差
- [ ] 字号改大、换字体以后，行高、滚动范围、点击位置都跟着变；**在几百万行的中间改，最上面还是原来那一行**
- [ ] 每行的项数变了以后，看着的内容还在
- [ ] 禁用以后看得出来
- [ ] 右键：点在选中的东西上保持选择，点在别处先选中
- [ ] 只用键盘能做完所有的事；Tab 能进来，也能出去
- [ ] Shift、Ctrl（Command）加方向键；到头以后不再动，也不再发事件
- [ ] 拖到控件外面接着选；在外面松手；拖的时候按 Esc 或切换窗口
- [ ] 能缩放的：滚轮、Ctrl+滚轮、触控板、两指、键盘；指针下面的点不动；拖着东西时滚一格；离原点 1e9 的地方放到最大
- [ ] 光标：悬停、拖动中、松开以后
- [ ] 手指：滚动、滑行、轻点、长按以后拖动
- [ ] `host_print_semantics` 打印出来的，闭着眼睛也听得懂；移动光标会念出新的位置
- [ ] 没有数据、一行、半屏、极大（最后一行的底边贴着视口的底边，点它是它）
- [ ] 数据变短以后，选区和光标没有落在外面
- [ ] 静止时 `host_wants_frame` 是假，也不读数据
- [ ] 应用在它的每一个事件里把它销毁，不崩溃
- [ ] 反复创建、销毁，`host_close` 不报泄漏
- [ ] 复制有上限；读不到的数据有表示
- [ ] 能写在 `.lnvl` 里，`widgets.json` 有测试看着
