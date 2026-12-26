# 7. 怎么自己做控件

十六进制查看器、终端、时间轴、节点图这类专业控件，由应用自己写。这一章讲写它们要用到的全部接口。不需要看 Lunivect 的源码，公共头文件和这一章就够。

- 要包含的头文件：`lunivect/ui_custom.h`（它包含 `ui.h`）；写字再加 `lunivect/render2d_text.h`；用在 `.lnvl` 里再加 `lunivect/layout.h`。
- 完整的例子：[`examples/custom-widget/`](../../examples/custom-widget/)，1000 万行的日志列表，420 行，下面讲的它都用到了。先跑通 7.2 的最小控件，再读它。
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
| 写字，用生效的字体 | `lnv_node_text_style`、`lnv_ui_text_engine`、`lnv_ui_fonts` | 7.6 |
| 颜色跟着主题 | `default_rules`、`lnv_node_theme_token` | 7.7 |
| 拖动、选择、键盘、打字、手指 | `event`、`lnv_node_capture_pointer`、`lnv_key_mods_normalize`、`lnv_widget_set_text_input` | 7.8 |
| 滚动，任意大的内容 | 基类 `ScrollArea`、`lnv_scroll_area_*` | 7.9 |
| 拖到边缘外接着滚 | `lnv_scroll_area_follow_pointer` | 7.9 |
| 复制、粘贴、右键菜单 | `lnv_ui_set_clipboard_text`、`lnv_menu_open_context` | 7.10 |
| 读屏软件 | `semantics`、`semantic_info`、`lnv_node_semantics_changed` | 7.11 |
| 在现成的控件上加一点东西 | `base`、`LNV_WIDGET_CLASS_EXTENDS_BASE` | 7.12 |
| 控件里面放一个输入框 | `lnv_widget_append_internal` | 7.12 |
| 写在布局文件里 | `lnv_layout_schema_create`、`lnv_layout_schema_write_json` | 7.13 |
| 测试 | `host_open`、`host_frame`、`host_picture_diff` | 7.14 |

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

在有窗口的应用里只有两处不同：`ui` 来自 `lnv_window_ui(win)`，帧由应用的循环跑。登记对每个 `LnvUi` 各做一次。

描述里要填什么：

| 字段 | 不填时 |
|---|---|
| `size` | 由 `lnv_widget_class_desc_default()` 填好。有 `size` 的结构都用它的 `*_default()` 或 `*_init()`；没有 `size` 的（`LnvPropertyDesc`、`LnvEventDesc`、`LnvStyleSetter`、`LnvStyleRule`）整个清零再填 |
| `name` | 必填。字母、数字、下划线，首字母大写 |
| `base` | `"Control"`：有背景、边框、圆角、内边距和字体属性 |
| `content` | 0：应用不能给它加子节点。要加时写 `LNV_CONTENT_SINGLE` 或 `LNV_CONTENT_MULTIPLE` |
| `focusable` | 不能获得焦点，按键送不到它 |
| `semantic_role` | 读屏软件不知道它是什么（7.11） |
| `state_size` | 控件没有自己的状态。填了就有这么多字节，创建时全是 0，在回调里是 `self->state` |
| `user` | 没有。给别的语言做绑定时放自己的指针，回调里用 `lnv_ui_widget_user` 取 |
| 回调 | 用基类的。`Control` 没有绘制和事件 |

`init` 可以失败：返回错误，节点就不会建成，这时**自己的** `fini` 不会被调用，`init` 里已经拿到的东西自己放掉。`fini` 里放掉状态里拿着的东西。

登记失败时，`lnv_context_last_error(ctx)` 说是哪个类的哪个属性、为什么。

## 7.3 一帧里发生什么

`lnv_ui_update` 依次做：`lnv_ui_post` 投来的任务，到时间的定时器，绑定，输入事件，动画和滚动，样式，`measure`，`arrange`。然后 `lnv_ui_draw` 调用 `draw`。

- **输入只是排队**，下一次 `lnv_ui_update` 才处理，用的是上一帧的位置。
- **`draw` 每一帧都会调用**，界面别处变了也会。所以 `draw` 里只画；排好的文字、算好的几何留在状态里，变了才重做。可以写自己的 `self->state`，不能改界面。
- `measure` 和 `arrange` 只在需要时调用。

哪个函数在哪里能用。“平时”指 `init`、`event`、`property_changed` 和应用自己的代码；“否”是返回 `LNV_ERR_PRECONDITION`、什么也不做，没有返回值的记一条错误日志：

| 函数 | 平时 | `measure` | `arrange` | `draw`、读屏的回调 |
|---|---|---|---|---|
| 读：`lnv_node_get*`、`lnv_scroll_area_state`、`lnv_ui_text_engine`、`lnv_ui_fonts`、`lnv_node_text_style`、`lnv_node_content_scale`、`lnv_ui_time_ns`、`lnv_node_theme_token` | 能 | 能 | 能 | 能 |
| `lnv_widget_set_timer`、`lnv_widget_cancel_timer`、`lnv_ui_post` | 能 | 能 | 能 | 能 |
| `lnv_node_invalidate_render` | 能 | 能 | 能 | 不要：每一帧都要求下一帧，界面停不下来 |
| `lnv_scroll_area_set_content` | 能 | 否 | 能 | 否 |
| `lnv_node_semantics_changed`、`lnv_node_semantic_states_changed` | 能 | 否 | 能 | 否 |
| `lnv_scroll_area_scroll_to`、`_reveal`、`_follow_pointer` | 能 | 否 | 否 | 否 |
| `lnv_node_invalidate_layout`、`lnv_widget_append_internal`、剪贴板 | 能 | 否 | 否 | 否 |
| 其余会改界面的：建节点、设属性、发事件、开弹出层 | 能 | 否 | 否 | 否 |

在 `draw` 或 `arrange` 里发现要改界面时，用 `lnv_ui_post` 放到下一帧。

**什么会引起下一帧**：输入事件；带 `LNV_PROP_AFFECTS_*` 的属性变了；`lnv_node_invalidate_render`（只是画面变了）、`lnv_node_invalidate_layout`（大小变了）；动画；滚动；定时器；`lnv_ui_post`。没有这些就没有下一帧，应用不耗电。改了自己的状态、画面要变，就必须调前两个之一。

定时器只响一次，要重复就再设一次。同一个编号再设是改时间。下面是闪烁的光标：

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
- 节点的左上角总在整像素上。细线和格子要清楚，自己把位置取整：`roundf(x * scale) / scale`，`scale` 来自 `lnv_node_content_scale`。窗口移到另一个显示器时它会变，那时会重新 `measure`。
- `float` 到 16 777 216 以后就分不清相邻的整数了。大的位置用 `double` 算，减掉滚动位置以后再变成 `float`（7.9）。

画图的函数在 `lunivect/render2d.h`：`lnv_canvas_fill_rect`、`_fill_rounded_rect`、`_stroke_rect`、`_stroke_line`、`_stroke_polyline`（很多点的折线，一次画完）、`_fill_path`、`_stroke_path`（贝塞尔曲线）、`_draw_image`；`_push_clip_rect`、`_push_transform` 和 `_pop` 成对用。描边的 `LnvStroke` 清零再填 `width`，框线画在里面写 `align = LNV_STROKE_INSIDE`。更多见 [Render2D 与 Text 绘制](02-render2d-and-text.md)。

## 7.5 属性和事件

**属性**在 `LnvPropertyDesc` 里声明，于是主题、绑定、动画、`.lnvl` 都能用它。

- `flags`：变了要重新量写 `LNV_PROP_AFFECTS_MEASURE`，只要重画写 `LNV_PROP_AFFECTS_RENDER`，读屏的内容会变写 `LNV_PROP_AFFECTS_SEMANTICS`；要能绑定写 `LNV_PROP_BINDABLE`，能做动画写 `LNV_PROP_ANIMATABLE`；子节点继承写 `LNV_PROP_INHERITS`。
- 清零的字段都有合理的默认：没有范围，默认值是这个类型的零值。
- **和内置属性或事件同名时，得到的就是内置的那个**，用现成的编号，例如 `LNV_PROP_VALUE`、`LNV_PROP_READ_ONLY`、`LNV_UI_EVENT_SELECTION_CHANGE`。类型、枚举的名字、事件的路由必须和内置的一致，否则登记失败。内置的属性见[控件目录](../api/widgets/README.md)。
- 字符串的值是 `LnvStr`：指针加长度，后面**不一定有 0**。
- 不要取名 `id`、`class`、`when`、`style`、`dataContext`、`model`、`uses`、`transition`，布局语言用掉了。
- 没有 64 位整数的属性。数据的长度这类东西，和数据回调一起用自己的 C 函数设。
- 自己的属性没有固定的编号：登记以后用 `lnv_ui_find_property(ui, "bytesPerRow", &id)` 查，存在状态里。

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

文字先排好（`LnvTextLayout`），再画。排版慢，画很快，所以排好的留着。生效的字体、字号、颜色一次取到：`lnv_node_text_style`。它给的 `key` 在字体、字号、像素比变了时不同，颜色不算在内。

```c
typedef struct LabelState {
    LnvTextLayout *text; /* kept until the font or the text is another one; destroyed in `fini` */
    uint64_t key;
} LabelState;

static LnvMeasureResult label_measure(const LnvWidgetSelf *self, LnvConstraints c)
{
    LabelState *s = (LabelState *)self->state;
    LnvTextLayoutDesc d = lnv_text_layout_desc_default();
    LnvTextStyle style;
    LnvTextMetrics metrics;
    LnvMeasureResult m;
    uint64_t key = 0u;
    if (lnv_node_text_style(self->ui, self->node, &style, &key) == LNV_OK && (s->text == NULL || key != s->key)) {
        d.fonts = lnv_ui_fonts(self->ui);
        d.text = "Lunivect";
        d.text_len = strlen(d.text);
        d.styles = &style;
        d.style_count = 1u;
        d.wrap = LNV_TEXT_WRAP_NONE;
        lnv_text_layout_destroy(s->text);
        s->text = NULL;
        s->key = key;
        (void)lnv_text_layout_create(lnv_ui_text_engine(self->ui), &d, &s->text); /* stays NULL if it fails: draw nothing */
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

- 颜色随排好的文字走。`foreground` 变了（换主题、变灰）而 `key` 不变，所以在 `draw` 里把 `style.color` 和上次的比一下，不同就重排。例子里的 `update_text` 就是这样。
- 一个排版里可以有几种样式（`styles` 和 `runs`），例如行号用次要的颜色。

**等宽的格子**（十六进制、终端、代码）有两种写法：

1. **一次排看得见的所有行**，行与行之间用 `\n`。字体用令牌 `font.mono`，格宽是排版 `"0"` 得到的宽度，第 n 列就在 `n * 格宽`。`d.line_height = 行高 / style.size` 让每一行一样高，某一行用到别的字体也不会变高。等宽字体有连字的（`!=` 画成一个符号），在 `style.features` 里关掉 `liga` 和 `calt`。大多数控件用这一种。
2. **自己摆每个字形**：汉字要占两格，或每格要对齐到整像素。先排一次，从 `lnv_text_layout_run` 取出字体和字形编号，再自己给位置：

```c
static void grid_draw_digits(const LnvWidgetSelf *self, LnvCanvas *canvas, const LnvTextLayout *digits, float cell, LnvVec2 origin)
{
    /* `digits` is the layout of "0123456789ABCDEF"; draw C, A, F, E, one in each cell, with the baseline at `origin` */
    static const uint32_t wanted[4] = {12u, 10u, 15u, 14u};
    LnvGlyphRun run;
    uint32_t glyphs[4], i;
    LnvVec2 positions[4];
    if (!lnv_text_layout_run(digits, 0u, &run) || run.glyph_count < 16u) return;
    for (i = 0u; i < 4u; ++i) {
        glyphs[i] = run.glyphs[wanted[i]];
        positions[i] = lnv_vec2((float)i * cell, 0.0f);
    }
    run.glyphs = glyphs;
    run.positions = positions;
    run.glyph_count = 4u; /* face, size and color stay as they are */
    lnv_canvas_draw_glyph_run(canvas, lnv_ui_text_engine(self->ui), &run, origin);
}
```

`digits` 要一直留着，字体属于它。按颜色分几次画，每次换 `run.color`；一行一次就行，不用攒成一大批。

## 7.7 主题

控件的样子写在类描述的 `default_rules` 里：哪个属性，取主题的哪个令牌。深浅色、高对比度、强调色、某个子树用的别的主题，都自己跟着变，应用什么也不用做，还能在自己的主题里改掉。

```c
static LnvResult look_register(LnvUi *ui, const LnvWidgetCallbacks *callbacks)
{
    static LnvPropertyDesc caret; /* a property for each color that the theme of an application may want to change */
    static LnvStyleSetter setters[6];
    static LnvStyleRule rules[2];
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    caret.name = "caretColor";
    caret.type = LNV_VALUE_COLOR;
    caret.flags = LNV_PROP_AFFECTS_RENDER;
    setters[0].property = "background";
    setters[0].token = "color.surface";
    setters[1].property = "borderBrush";
    setters[1].token = "color.border";
    setters[2].property = "borderThickness";
    setters[2].token = "border.thin";
    setters[3].property = "fontFamily";
    setters[3].token = "font.mono";
    setters[4].property = "caretColor";
    setters[4].token = "color.accent";
    setters[4].value = lnv_value_color(lnv_color8(37u, 99u, 235u, 255u)); /* if the theme does not have the token */
    rules[0].setters = setters;
    rules[0].setter_count = 5u;
    setters[5].property = "borderBrush";
    setters[5].token = "color.focusRing";
    rules[1].states = LNV_STATE_FOCUSED;
    rules[1].setters = &setters[5];
    rules[1].setter_count = 1u;
    d.name = "LookView";
    d.focusable = true;
    d.callbacks = callbacks;
    d.properties = &caret;
    d.property_count = 1u;
    d.default_rules = rules; /* copied */
    d.default_rule_count = 2u;
    return lnv_ui_register_widget(ui, &d, NULL);
}
```

- **令牌、用途和三套主题里的值**见[令牌表](../api/theme-tokens.md)。
- 不取令牌、直接给值也行：`setters[i].property = "cursor"; setters[i].value = lnv_value_enum(LNV_CURSOR_TEXT);`。
- 不想做成属性的颜色，在 `draw` 里用 `lnv_node_theme_token` 取；主题换了会重画。应用的主题可能没有某个令牌，要准备自己的颜色。
- 高对比度主题里 `color.surfaceHover`、`color.surfacePressed` 是很亮的颜色，上面的字要用 `color.accentText`。行和格子用 `color.list.hover`、`color.list.selected`，上面的字在三套主题里都是 `color.text`。
- 高对比度主题的边框是 2 DIP 宽，没有阴影。内边距和边框由界面处理，不要自己假定是 1。
- 应用的主题里只要给这个类（`HexView`）写了某个属性，就照主题的；给 `Control` 或所有控件写的，盖不过默认规则。带状态的规则在没有状态的上面。
- 自己的状态（例如“录制中”）用 `LNV_STATE_CUSTOM_FIRST` 起的位，在描述的 `states` 里写上，用 `lnv_node_set_state` 开关，规则里照样能写。

## 7.8 输入

一个 `event` 收全部事件。它在目标阶段和冒泡阶段调用，**在应用的处理器之前**，预览阶段不调用。

- 返回 `true`：处理完了，父节点和应用的处理器都收不到。返回 `false`：接着走。只在真的用掉了时返回 `true`。
- 子节点的事件也会冒泡到这里，`e->target` 是最初的节点，`e->current` 是自己。
- 要赶在子节点前面，在 `init` 里对自己登记一个 `LNV_HANDLER_PREVIEW` 的处理器。
- `e->input` 是原来的输入事件：指针在 `e->input->u.pointer`，按键在 `e->input->u.key`，打的字在 `e->input->u.text.text`。不是由输入产生的事件，它是 `NULL`。
- `e->timestamp_ns`：滚动、定时器、长按这些由界面发出的事件也有时间；`FOCUS_GAINED`、`FOCUS_LOST` 和 `lnv_ui_dispatch` 发的是 0，那时用 `lnv_ui_time_ns`。

**指针**。`POINTER_DOWN` 时捕获指针，之后的移动都归自己，拖到控件外面也一样；松开时自动放掉。左右键都会来，先看 `button`。描述里 `focusable` 是真的控件，按下时自动得到焦点，点在它的子节点上也算；`FOCUS_GAINED` 比 `POINTER_DOWN` 先来。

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
    case LNV_UI_EVENT_POINTER_CANCEL: /* taken away: by the system, or because a finger scrolls now */
        s->dragging = false;
        return false;
    default:
        return false;
    }
}
```

- `CLICK` 在松开之后来，`DOUBLE_CLICK` 紧跟在第二次 `CLICK` 后面。
- 光标形状是属性 `cursor`，整个控件一种就写进默认规则；一部分不同，在 `POINTER_MOVE` 里用 `lnv_node_set_enum(ui, node, LNV_PROP_CURSOR, LNV_CURSOR_TEXT)` 换，值没变时没有代价。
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

基类写 `"ScrollArea"`，先调一次 `lnv_ui_register_widget_scroll_area(ui)`（再调返回 `LNV_ERR_ALREADY_EXISTS`，没有关系）。滚轮、平滑、滚动条、触控板、手指和惯性、拖放到边缘时的滚动就和内置控件一样。控件只做两件事：说内容多大，画的时候问在哪里。

```c
typedef struct RowsState {
    uint64_t count; /* can be 10^11 */
    float row_h;    /* set in `measure` */
} RowsState;

static void rows_arrange(const LnvWidgetSelf *self, LnvRect box)
{
    const RowsState *s = (const RowsState *)self->state;
    LnvScrollContent c = lnv_scroll_content_default();
    c.area = lnv_rect(box.x, box.y + s->row_h, box.w, fmaxf(0.0f, box.h - s->row_h)); /* a header that stays: outside of `area` */
    c.width = 900.0;
    c.height = (double)s->count * (double)s->row_h;
    (void)lnv_scroll_area_set_content(self->ui, self->node, &c, NULL); /* each time */
}

static void rows_draw(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    const RowsState *s = (const RowsState *)self->state;
    const LnvPaint paint = lnv_paint_solid(lnv_color8(128u, 128u, 128u, 40u));
    LnvScrollState scroll = lnv_scroll_state_init();
    uint64_t row;
    LNV_UNUSED(bounds);
    if (lnv_scroll_area_state(self->ui, self->node, &scroll) != LNV_OK || s->row_h <= 0.0f) return;
    lnv_canvas_push_clip_rect(canvas, scroll.view);
    for (row = scroll.y > 0.0 ? (uint64_t)(scroll.y / (double)s->row_h) : 0u; row < s->count; ++row) { /* only what is in view */
        const float y = scroll.view.y + (float)((double)row * (double)s->row_h - scroll.y); /* subtract as double */
        if (y >= scroll.view.y + scroll.view.h) break;
        if (row % 2u == 1u) lnv_canvas_fill_rect(canvas, lnv_rect(scroll.view.x, y, scroll.view.w, s->row_h), &paint);
    }
    lnv_canvas_pop(canvas);
}

static bool rows_reveal(const LnvWidgetSelf *self, uint64_t row)
{
    const RowsState *s = (const RowsState *)self->state;
    const double h = (double)s->row_h;
    return lnv_scroll_area_reveal(self->ui, self->node, NAN, (double)row * h, 0.0, h, LNV_LIST_SCROLL_NEAREST, false) == LNV_OK;
}
```

- `measure` 里按内容定大小时，不用给滚动条留地方：它默认浮在内容上面。应用把 `scrollBarStyle` 设成 `classic` 时它占右边一条，`measure` 里不知道有多宽，放不下的部分横着滚。
- **精度**：位置是 `double`，内容可以高 1e13 DIP（64 位的行号乘行高）。只有一条规矩：先用 `double` 减掉 `scroll.x`、`scroll.y`，再变成 `float` 去画。
- 经典样式的滚动条占位置，`set_content` 的最后一个参数给出真正能看见的区域；高度取决于宽度时（折行），按它再排一次、再调一次。
- `area` 外面的部分（表头、行号）不滚，自己在 `draw` 里画，横向用 `scroll.x` 对齐。
- **按键不会滚动**：自己移动光标，再调 `lnv_scroll_area_reveal`。内容变大了、要滚到新的部分，先在 `event` 里调 `set_content`。
- **滚轮**先到 `event`，是 `LNV_UI_EVENT_POINTER_WHEEL`，数字在 `e->input->u.pointer` 的 `wheel_x`、`wheel_y`（格数，往下是负的）。要用 Ctrl+滚轮缩放，自己处理并返回 `true`；其余返回 `false`，界面就滚动。
- **停在末尾**：`flags` 写 `LNV_SCROLL_STICK_BOTTOM`，看着末尾时新的行会跟着走，往上翻了就不动。一开始也停在末尾。
- **内容的起点可以不是 0**（`c.x`、`c.y`）。终端丢掉最旧的 1000 行：`c.y` 加上 1000 行，画面不动。节点图的坐标可以是负数。
- 滚动位置变了会来 `LNV_UI_EVENT_SCROLL`。它会冒泡，先看 `e->target` 是不是自己。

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

**以鼠标为中心缩放**：指针下面的那一点缩放以后跑远了多少，就跟着滚多少。先 `set_content` 再滚，两步之间不会画，所以不闪：

```c
typedef struct ZoomState {
    double scale;    /* DIP for one second of a timeline, set in `init` */
    double duration; /* seconds */
    LnvRect area;    /* kept by `arrange` */
} ZoomState;

static LnvResult zoom_set_content(const LnvWidgetSelf *self) /* `arrange` calls it as well */
{
    const ZoomState *s = (const ZoomState *)self->state;
    LnvScrollContent c = lnv_scroll_content_default();
    c.area = s->area;
    c.width = s->duration * s->scale;
    c.height = (double)s->area.h;
    return lnv_scroll_area_set_content(self->ui, self->node, &c, NULL);
}

static void zoom_arrange(const LnvWidgetSelf *self, LnvRect box)
{
    ((ZoomState *)self->state)->area = box;
    (void)zoom_set_content(self);
}

static bool zoom_at(const LnvWidgetSelf *self, LnvVec2 at, double factor)
{
    ZoomState *s = (ZoomState *)self->state;
    LnvScrollState scroll = lnv_scroll_state_init();
    double before, second;
    if (lnv_scroll_area_state(self->ui, self->node, &scroll) != LNV_OK) return false;
    before = scroll.x + (double)(at.x - scroll.view.x); /* what is under the pointer, in the content */
    second = before / s->scale;
    s->scale = fmin(fmax(s->scale * factor, 0.01), 10000.0);
    if (zoom_set_content(self) != LNV_OK) return false;
    lnv_node_invalidate_render(self->ui, self->node);
    return lnv_scroll_area_scroll_to(self->ui, self->node, scroll.pos_x + (second * s->scale - before), NAN, false) == LNV_OK;
}

static bool zoom_event(const LnvWidgetSelf *self, LnvUiEvent *e)
{
    if (e->type == LNV_UI_EVENT_PINCH) { /* two fingers; `true` for BEGIN keeps them from scrolling */
        const LnvPinchEventArgs *p = (const LnvPinchEventArgs *)e->args;
        (void)zoom_at(self, p->center, (double)p->scale);
        return true;
    }
    if (e->type != LNV_UI_EVENT_POINTER_WHEEL || lnv_key_mods_normalize(e->input->u.pointer.mods) != LNV_MOD_PRIMARY) return false;
    return zoom_at(self, e->position, pow(1.2, (double)e->input->u.pointer.wheel_y));
}
```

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
- 右键在 `event` 里返回 `false`，应用就能自己开菜单。先按左键的规矩把右键下面的东西选中，菜单才有对象。

## 7.11 读屏

自己画的控件，读屏软件什么也看不见，要自己说。

1. 类描述里写 `semantic_role`：列表 `LNV_ROLE_LIST`，表格 `LNV_ROLE_TABLE`，文字区 `LNV_ROLE_TEXT_AREA`，图 `LNV_ROLE_CANVAS`。名字由应用给：属性 `accessibleName`。
2. 看得见的每一行（格、节点）是一个**虚拟子节点**，用 32 位的编号代表。
3. 光标在哪里由 `semantic_focused_sub_id` 说。它变了，界面自己通知读屏软件，于是移动光标就会念出新的一行。
4. 其余变化自己通知。

| 回调 | 回答 |
|---|---|
| `semantics` | 控件自己的值和状态。角色、名字、焦点这些已经填好，只改要改的 |
| `semantic_virtual_children` | 看得见的部分的编号。先用 `NULL, 0` 问个数 |
| `semantic_info` | 编号 0：控件自己的更多信息（行数、可以多选）。别的编号：那一部分的角色、名字、位置、状态、动作，**全部自己填** |
| `semantic_action` | 做一个动作，例如选中。编号 0 不会做的返回 `LNV_ERR_UNSUPPORTED`，由界面做 |
| `semantic_focused_sub_id` | 光标在哪一部分，0 是控件自己。**光标滚出视野后要返回 0**：那时它不在虚拟子节点里，读屏软件会找不到 |
| `semantic_hit_test_sub_id` | 这一点下面是哪一部分 |

规矩：

- 回调在两帧之间随时会来，只读，不改界面。返回的字符串由控件保管，到**同一个回调下一次被调用**或界面改变为止，所以一块缓冲就够。
- `bounds_dip` 是**窗口**里的位置：`lnv_node_window_bounds` 的左上角加上控件里的位置。
- `semantic_action` 的 `arg` 只有 `LNV_SEM_ACTION_SET_VALUE` 一定有，类型自己查；字符串是 `LnvStr`，后面不一定有 0。
- 要让读屏软件念出光标所在的一格（一个字节、一个单元格），给它一个单独的编号，光标每动一次编号就不同，例如 `0x80000000u + 位置 % 0x7FFFFFFFu`。
- 虚拟子节点只有一层。表格的格子不在行里面，和行并列，用 `row_index`、`col_index`（从 1 数）说明自己在哪里。
- 编号在看得见的期间不变，不是 0。64 位的行号取余，`0x80000000` 以上留给格子和按钮：

```c
typedef struct RowsSpoken {
    uint64_t first; /* row in view */
    uint32_t in_view;
    float row_h;
    char name[64];
} RowsSpoken;

static uint32_t spoken_children(const LnvWidgetSelf *self, uint32_t *out_ids, uint32_t max)
{
    const RowsSpoken *s = (const RowsSpoken *)self->state;
    uint32_t i;
    for (i = 0u; i < s->in_view && i < max; ++i) out_ids[i] = (uint32_t)((s->first + i) % 0x7FFFFFFFu) + 1u;
    return s->in_view;
}

static LnvResult spoken_info(const LnvWidgetSelf *self, uint32_t id, LnvSemanticInfo *info)
{
    RowsSpoken *s = (RowsSpoken *)self->state;
    const LnvRect box = lnv_node_window_bounds(self->ui, self->node);
    const uint64_t at = ((uint64_t)(id - 1u) + 0x7FFFFFFFu - s->first % 0x7FFFFFFFu) % 0x7FFFFFFFu; /* how far below the first */
    if (id == 0u) return LNV_OK;
    if (at >= s->in_view) return LNV_ERR_NOT_FOUND;
    if (snprintf(s->name, sizeof(s->name), "address %llX", (unsigned long long)((s->first + at) * 16u)) < 0) return LNV_ERR_IO;
    info->base.role = LNV_ROLE_LIST_ITEM;
    info->base.name = s->name;
    info->base.actions = LNV_SEM_ACTION_SELECT; /* semantic_action gets it with this id */
    info->bounds_dip = lnv_rect(box.x, box.y + (float)at * s->row_h, box.w, s->row_h);
    return LNV_OK; /* pos_in_set and set_size have 32 bits too: 0 when the numbers do not fit */
}

static void spoken_changed(const LnvWidgetSelf *self, uint32_t row_id)
{
    lnv_node_semantics_changed(self->ui, self->node, 0u, LNV_SEM_CHANGE_VALUE);                    /* what `semantics` says */
    lnv_node_semantics_changed(self->ui, self->node, row_id, LNV_SEM_CHANGE_NAME);                 /* the text of a row */
    lnv_node_semantic_states_changed(self->ui, self->node, row_id, LNV_SEM_STATE_SELECTED);        /* selected, or not any more */
    lnv_node_semantics_changed(self->ui, self->node, 0u, LNV_SEM_CHANGE_STRUCTURE);                /* other rows */
}
```

- 不用通知：焦点，节点自己的状态，内置的属性，滚动，带 `LNV_PROP_AFFECTS_SEMANTICS` 的自己的属性。没有读屏软件时，通知几乎不花时间。
- 只在这时要说的话（“已复制 3 行”）用 `lnv_ui_semantic_announce`。
- 只是装饰的内部节点，把属性 `accessibleHidden` 设成 `LNV_PROP_ACCESSIBLE_HIDDEN_SELF`（里面的还在）或 `_SUBTREE`（全部不要）。
- 检查：`host_print_semantics` 打印读屏软件会看到的树；有没有通知，用 `lnv_ui_set_semantic_observer` 登记一个函数来数。真的读屏软件目前只在 Windows 上接通（UI Automation）。

## 7.12 基类和内部的子节点

派生类得到基类的什么：

| 得到 | 得不到，要自己写 |
|---|---|
| 属性和事件；主题给基类写的规则；没填的回调 | `semantic_role`、`focusable`、`content` |

基类有自己的状态时（多数内置控件有），写 `flags = LNV_WIDGET_CLASS_EXTENDS_BASE`：两个类各有自己的状态，`init` 和 `property_changed` 基类先，`event` 和 `fini` 派生类先，`event` 返回 `false` 才轮到基类。可以这样用的内置控件：`Button`、`ListView`、`ScrollArea`、`ScrollView`、`Slider`、`TabView`、`TableView`、`Text`、`TreeView`，以及没有状态的（`Panel`、`Row`……）。不写而写错时，登记失败，错误文字说缺什么。`ScrollArea` 不用写这个标志；只加属性、没有回调的类也不用。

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

- 要按键而不点它：`lnv_node_focus(ui, node, LNV_FOCUS_PROGRAM)`。宿主没有的输入，用 `lnv_ui_push_event` 自己送。
- `host_close` 会查泄漏：还有对象没放掉就报错退出。
- 图里的字随系统的字体变，所以和同一次运行里拍的图比较，不要和另一台机器上存的文件比较。
- 把图存下来**看一看**，再写检查。大小正确、位置错开一格的控件，只查数值是发现不了的。

## 7.15 检查清单

- [ ] 浅色、深色、高对比度三套主题各存一张图，字都看得清
- [ ] 100%、150%、200% 各一张，细线不发虚，格子不参差
- [ ] 字号改大、换字体以后，行高、滚动范围、点击位置都跟着变
- [ ] 只用键盘能做完所有的事；Tab 能进来，也能出去
- [ ] Shift、Ctrl（Command）加方向键；到头以后不再动，也不再发事件
- [ ] 拖到控件外面接着选；在外面松手；拖的时候按 Esc 或切换窗口
- [ ] 手指：滚动、滑行、轻点、长按以后拖动
- [ ] `host_print_semantics` 打印出来的，闭着眼睛也听得懂；移动光标会念出新的位置
- [ ] 没有数据、一行、半屏、极大（最后一行的底边贴着视口的底边，点它是它）
- [ ] 数据变短以后，选区和光标没有落在外面
- [ ] 静止时 `host_wants_frame` 是假，也不读数据
- [ ] 应用在它的每一个事件里把它销毁，不崩溃
- [ ] 反复创建、销毁，`host_close` 不报泄漏
- [ ] 复制有上限；读不到的数据有表示
- [ ] 能写在 `.lnvl` 里，`widgets.json` 有测试看着
