/*
 * SVG files of the user, read while the program runs (RFC-0056). For looking at, not a test.
 * SPDX-License-Identifier: MIT
 *
 * What an application does for it is in svg_open: read the file, lnv_svg_load, lnv_drawing_release for the one before. The report
 * says what was left out and where; svg_say puts it into words for the user. The rest here is a view to zoom and to move.
 */
#include "lunivect/app.h"
#include "lunivect/drawing.h"
#include "lunivect/ext/svg.h"
#include "lunivect/ui_widgets.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define SVG_MAX_BYTES ((size_t)4u << 20)
#define ZOOM_MIN 0.1f
#define ZOOM_MAX 400.0f

typedef struct Demo {
    LnvContext *ctx;
    LnvApp *app;
    LnvWindow *win;
    LnvUi *ui;
    LnvDrawing *drawing;       /* the file that is shown; one that cannot be read leaves it as it is */
    LnvNode name, view, sizes, said, zoom_text;
    float zoom;                /* 1 = as large as the view */
    LnvVec2 pan;               /* of the middle of the picture from the middle of the view, DIP */
    LnvVec2 last;              /* where the pointer was */
    bool dragging, dark;
    uint32_t ink;
} Demo;

static Demo demo;

static const struct {
    const char *name;
    LnvColor8 on_light, on_dark;
} demo_inks[] = {
    {"文字颜色：黑或白", {24u, 27u, 34u, 255u}, {240u, 243u, 248u, 255u}},
    {"文字颜色：蓝", {37u, 99u, 235u, 255u}, {96u, 165u, 250u, 255u}},
    {"文字颜色：红", {220u, 38u, 38u, 255u}, {248u, 113u, 113u, 255u}},
};

/* What is shown at first. It has a text and a shadow in it, so that there is something to say below. */
static const char demo_first[] =
    "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 240 160'>\n"
    "  <defs>\n"
    "    <linearGradient id='sky' x1='0' y1='0' x2='0' y2='1'><stop offset='0' stop-color='#60a5fa'/><stop offset='1' stop-color='#fde68a'/></linearGradient>\n"
    "    <clipPath id='frame'><rect x='8' y='8' width='224' height='144' rx='18'/></clipPath>\n"
    "    <filter id='shadow'><feDropShadow dx='2' dy='2'/></filter>\n"
    "  </defs>\n"
    "  <g clip-path='url(#frame)'>\n"
    "    <rect width='240' height='160' fill='url(#sky)'/>\n"
    "    <circle cx='172' cy='58' r='22' fill='#fff7d6'/>\n"
    "    <path d='M0 160V112L52 66l38 34 34-46 60 58 56-26v74z' fill='#334155'/>\n"
    "    <path d='M124 54l-17 23 12-4 8 8 9-7 13 4.1z' fill='#fff' filter='url(#shadow)'/>\n"
    "  </g>\n"
    "  <rect x='8' y='8' width='224' height='144' rx='18' fill='none' stroke='currentColor' stroke-width='4'/>\n"
    "  <text x='20' y='140'>Lunivect</text>\n"
    "</svg>\n";

/* ---- The file --------------------------------------------------------------------------------- */

/* In the order of the bits LNV_SVG_LEFT_*. */
static const char *const demo_left[] = {
    "文字没有画。想要它，就在绘图软件里把文字转成轮廓（路径）再导出。",
    "滤镜（模糊、阴影）没有用上，图形照没有滤镜的样子画。",
    "里面嵌着的位图或网页内容没有画。",
    "引用了别的文件或网址。程序不去读它。",
    "动画没有做，画的是静止的样子。",
    "脚本没有运行。",
    "图案填充（pattern）换成了它的备用颜色；没有备用颜色的没有填。",
    "线上的箭头和标记（marker）没有画。",
    "有一条样式或一个属性值看不懂，跳过了。",
    "渐变的焦点偏在一边，或者颜色多于 16 段，画的是相近的样子。",
    "混合模式或层数太多的分组，照普通的叠加画。",
    "有写坏的数据或找不到的引用，画到那里为止。",
};

static void svg_say(const char *name, LnvResult result, const LnvSvgReport *report)
{
    LnvStrBuf said;
    uint32_t i, next, rest;
    lnv_strbuf_init(&said, lnv_context_allocator(demo.ctx));
    if (result != LNV_OK) {
        const char *why = "读不了这个文件。";
        if (result == LNV_ERR_INVALID_DATA) why = "这不是 SVG 文件，或者写坏了。";
        else if (result == LNV_ERR_UNSUPPORTED) why = "这种 SVG 读不了：压缩过的（.svgz）和不是 UTF-8 的要先另存。";
        else if (result == LNV_ERR_LIMIT_EXCEEDED) why = "这个文件太大或太复杂。";
        (void)lnv_strbuf_appendf(&said, "%s：%s", name, why);
        if (report->line != 0u) (void)lnv_strbuf_appendf(&said, "\n第 %u 行第 %u 列：%s", (unsigned)report->line, (unsigned)report->column, report->message);
        (void)lnv_strbuf_append_cstr(&said, "\n上面还是原来那张图。");
    } else if (report->left_out == 0u) {
        (void)lnv_strbuf_append_cstr(&said, "全部都画了，没有省略什么。");
    } else {
        (void)lnv_strbuf_appendf(&said, "有 %u 处没有照文件画：", (unsigned)report->count);
        for (rest = report->left_out; rest != 0u; rest &= ~(1u << next)) {   /* from the top of the file to its end */
            next = (uint32_t)LNV_ARRAY_COUNT(demo_left);
            for (i = 0u; i < (uint32_t)LNV_ARRAY_COUNT(demo_left); ++i) {
                if ((rest & (1u << i)) != 0u && (next == (uint32_t)LNV_ARRAY_COUNT(demo_left) || report->lines[i] < report->lines[next])) next = i;
            }
            if (next == (uint32_t)LNV_ARRAY_COUNT(demo_left)) break;         /* something that this program does not know yet */
            (void)lnv_strbuf_appendf(&said, "\n第 %u 行起：%s", (unsigned)report->lines[next], demo_left[next]);
        }
    }
    (void)lnv_node_set_string(demo.ui, demo.said, LNV_PROP_TEXT, lnv_strbuf_cstr(&said));
    lnv_strbuf_destroy(&said);
}

static void view_say(void)
{
    char said[64];
    (void)snprintf(said, sizeof(said), "放大 %.1f 倍", (double)demo.zoom);
    (void)lnv_node_set_string(demo.ui, demo.zoom_text, LNV_PROP_TEXT, said);
    lnv_node_invalidate_render(demo.ui, demo.view);
}

static void view_reset(void)
{
    demo.zoom = 1.0f;
    demo.pan = lnv_vec2(0.0f, 0.0f);
    view_say();
}

static void svg_show(const char *name, const void *data, size_t size)
{
    LnvSvgDesc desc = lnv_svg_desc_default();
    LnvSvgReport report = lnv_svg_report_init();
    LnvDrawing *drawing = NULL;
    LnvResult r;
    desc.data = data;
    desc.data_size = size;
    r = lnv_svg_load(demo.ctx, &desc, &drawing, &report);
    if (r == LNV_OK) {
        lnv_drawing_release(demo.drawing);
        demo.drawing = drawing;
        (void)lnv_node_set_string(demo.ui, demo.name, LNV_PROP_TEXT, name);
        lnv_node_invalidate_render(demo.ui, demo.sizes);
        view_reset();
    }
    svg_say(name, r, &report);
}

static void svg_open(const char *path)
{
    const LnvAllocator *alloc = lnv_context_allocator(demo.ctx);
    const char *name = path, *p;
    void *data = NULL;
    size_t size = 0u;
    LnvResult r;
    for (p = path; *p != '\0'; ++p) {
        if (*p == '/' || *p == '\\') name = p + 1;
    }
    r = lnv_fs_read_all(lnv_native_file_system(), path, alloc, SVG_MAX_BYTES, &data, &size);
    if (r != LNV_OK) {
        const LnvSvgReport nothing = lnv_svg_report_init();
        svg_say(name, r, &nothing);
        return;
    }
    svg_show(name, data, size);
    lnv_free(alloc, data, size + 1u, 1u);
}

/* ---- The view --------------------------------------------------------------------------------- */

static LnvColor8 demo_paper(bool dark) { return dark ? lnv_color8(24u, 27u, 34u, 255u) : lnv_color8(255u, 255u, 255u, 255u); }

static void demo_fill(LnvCanvas *canvas, LnvRect r, LnvColor8 color)
{
    const LnvPaint paint = lnv_paint_solid(color);
    lnv_canvas_fill_rect(canvas, r, &paint);
}

/* The largest rectangle with the proportions of the drawing that fits `w` by `h`, about the middle `at`. */
static LnvRect demo_fit(LnvVec2 at, float w, float h)
{
    const LnvVec2 size = lnv_drawing_size(demo.drawing);
    const float scale = lnv_minf(w / size.x, h / size.y);
    return lnv_rect(at.x - size.x * scale * 0.5f, at.y - size.y * scale * 0.5f, size.x * scale, size.y * scale);
}

static void draw_view(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvDrawingDrawDesc desc = lnv_drawing_draw_desc_default();
    const LnvVec2 at = lnv_vec2(bounds.x + bounds.w * 0.5f + demo.pan.x, bounds.y + bounds.h * 0.5f + demo.pan.y);
    LNV_UNUSED(self);
    demo_fill(canvas, bounds, demo_paper(demo.dark));
    if (demo.drawing == NULL || bounds.w <= 32.0f || bounds.h <= 32.0f) return;
    desc.current = demo.dark ? demo_inks[demo.ink].on_dark : demo_inks[demo.ink].on_light;
    lnv_canvas_push_clip_rect(canvas, bounds);
    lnv_canvas_draw_drawing(canvas, demo.drawing, demo_fit(at, (bounds.w - 32.0f) * demo.zoom, (bounds.h - 32.0f) * demo.zoom), &desc);
    lnv_canvas_pop(canvas);
}

static bool event_view(const LnvWidgetSelf *self, LnvUiEvent *ev)
{
    const LnvRect bounds = lnv_node_bounds(self->ui, self->node);
    const LnvPointerEventData *pointer = ev->input != NULL ? &ev->input->u.pointer : NULL;
    if (pointer == NULL) return false;
    if (ev->type == LNV_UI_EVENT_POINTER_WHEEL) {
        /* What is below the pointer stays there. */
        const float x = ev->position.x - bounds.w * 0.5f, y = ev->position.y - bounds.h * 0.5f;
        const float zoom = lnv_clampf(demo.zoom * powf(1.2f, pointer->wheel_y), ZOOM_MIN, ZOOM_MAX);
        const float by = zoom / demo.zoom;
        demo.pan = lnv_vec2(x - (x - demo.pan.x) * by, y - (y - demo.pan.y) * by);
        demo.zoom = zoom;
        view_say();
        return true;
    }
    if (ev->type == LNV_UI_EVENT_POINTER_DOWN && pointer->button == LNV_BUTTON_LEFT) {
        if (pointer->clicks == 2u) {
            view_reset();
            return true;
        }
        demo.dragging = lnv_node_capture_pointer(self->ui, self->node, pointer->pointer_id) == LNV_OK;
        demo.last = ev->position;
        return true;
    }
    if (ev->type == LNV_UI_EVENT_POINTER_MOVE && demo.dragging) {
        demo.pan = lnv_vec2(demo.pan.x + ev->position.x - demo.last.x, demo.pan.y + ev->position.y - demo.last.y);
        demo.last = ev->position;
        view_say();
        return true;
    }
    if (ev->type == LNV_UI_EVENT_POINTER_UP || ev->type == LNV_UI_EVENT_POINTER_CANCEL) {
        if (demo.dragging) lnv_ui_release_pointer(self->ui, pointer->pointer_id);
        demo.dragging = false;
        return true;
    }
    return false;
}

/* The same drawing as an icon, on light and on dark. */
static void draw_sizes(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    static const float sizes[] = {16.0f, 20.0f, 24.0f, 32.0f, 48.0f};
    LnvDrawingDrawDesc desc = lnv_drawing_draw_desc_default();
    uint32_t side, i;
    LNV_UNUSED(self);
    for (side = 0u; side < 2u; ++side) {
        const LnvRect half = lnv_rect(bounds.x + bounds.w * 0.5f * (float)side, bounds.y, bounds.w * 0.5f, bounds.h);
        float x = half.x + 16.0f;
        demo_fill(canvas, half, demo_paper(side == 1u));
        if (demo.drawing == NULL) continue;
        desc.current = side == 1u ? demo_inks[demo.ink].on_dark : demo_inks[demo.ink].on_light;
        for (i = 0u; i < (uint32_t)LNV_ARRAY_COUNT(sizes); ++i) {
            const LnvVec2 at = lnv_vec2(x + sizes[i] * 0.5f, half.y + half.h * 0.5f);
            lnv_canvas_draw_drawing(canvas, demo.drawing, demo_fit(at, sizes[i], sizes[i]), &desc);
            x += sizes[i] + 16.0f;
        }
    }
}

/* ---- The window ------------------------------------------------------------------------------- */

static LnvResult demo_text(LnvNode parent, const char *utf8, float size, LnvNode *out)
{
    LnvUi *ui = demo.ui;
    LnvNode n = {0u};
    LnvResult r = lnv_node_create(ui, LNV_WIDGET_TEXT, &n);
    if (r == LNV_OK) r = lnv_node_set_string(ui, n, LNV_PROP_TEXT, utf8);
    if (r == LNV_OK) r = lnv_node_set_float(ui, n, LNV_PROP_FONT_SIZE, size);
    if (r == LNV_OK) r = lnv_node_set_enum(ui, n, LNV_PROP_TEXT_WRAP, LNV_TEXT_WRAP_WORD);
    if (r == LNV_OK) r = lnv_node_append(ui, parent, n);
    if (out != NULL) *out = n;
    return r;
}

static LnvResult demo_drawn(LnvNode parent, const char *name, LnvWidgetCallbacks *cb, LnvLength height, LnvNode *out)
{
    LnvUi *ui = demo.ui;
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId id = 0u;
    LnvResult r;
    d.name = name;
    d.callbacks = cb;
    r = lnv_ui_register_widget(ui, &d, &id);
    if (r == LNV_OK) r = lnv_node_create(ui, id, out);
    if (r == LNV_OK) r = lnv_node_set_length(ui, *out, LNV_PROP_HEIGHT, height);
    if (r == LNV_OK) r = lnv_node_append(ui, parent, *out);
    return r;
}

static LnvResult demo_button(LnvNode parent, const char *utf8, LnvUiHandlerFn on_click)
{
    LnvUi *ui = demo.ui;
    LnvNode n = {0u};
    LnvResult r = lnv_node_create(ui, LNV_WIDGET_BUTTON, &n);
    if (r == LNV_OK) r = lnv_node_set_string(ui, n, LNV_PROP_TEXT, utf8);
    if (r == LNV_OK) r = lnv_node_on(ui, n, LNV_UI_EVENT_CLICK, 0u, on_click, NULL, NULL);
    if (r == LNV_OK) r = lnv_node_append(ui, parent, n);
    return r;
}

static void on_reset(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    LNV_UNUSED(user);
    view_reset();
}

static void on_paper(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ev);
    LNV_UNUSED(user);
    demo.dark = !demo.dark;
    lnv_node_invalidate_render(ui, demo.view);
}

static void on_ink(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(user);
    demo.ink = (demo.ink + 1u) % (uint32_t)LNV_ARRAY_COUNT(demo_inks);
    (void)lnv_node_set_string(ui, ev->current, LNV_PROP_TEXT, demo_inks[demo.ink].name);
    lnv_node_invalidate_render(ui, demo.view);
    lnv_node_invalidate_render(ui, demo.sizes);
}

static LnvResult demo_build(void)
{
    static LnvWidgetCallbacks view, sizes;
    LnvUi *ui = demo.ui;
    LnvNode page = {0u}, row = {0u}, scroll = {0u};
    LnvValue v;
    LnvResult r = lnv_node_create(ui, LNV_WIDGET_COLUMN, &page);
    if (r == LNV_OK) r = lnv_node_set_float(ui, page, LNV_PROP_GAP, 10.0f);
    if (r == LNV_OK) r = lnv_node_set_length(ui, page, LNV_PROP_HEIGHT, lnv_length_fill(1.0f));
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    v.u.thickness = lnv_thickness_all(16.0f);
    if (r == LNV_OK) r = lnv_node_set(ui, page, LNV_PROP_PADDING, &v);
    if (r == LNV_OK) r = lnv_node_append(ui, lnv_ui_root(ui), page);

    if (r == LNV_OK) r = demo_text(page, "自带的例子（把一个 .svg 文件拖进窗口，就换成它）", 16.0f, &demo.name);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_ROW, &row);
    if (r == LNV_OK) r = lnv_node_set_float(ui, row, LNV_PROP_GAP, 8.0f);
    if (r == LNV_OK) r = lnv_node_append(ui, page, row);
    if (r == LNV_OK) r = demo_button(row, "放回原来大小", on_reset);
    if (r == LNV_OK) r = demo_button(row, "换深浅背景", on_paper);
    if (r == LNV_OK) r = demo_button(row, demo_inks[0].name, on_ink);
    if (r == LNV_OK) r = demo_text(row, "", 13.0f, &demo.zoom_text);
    if (r == LNV_OK) {
        r = demo_text(page, "滚轮放大缩小，按住左键拖动，双击复原。放到多大边缘都是清楚的，没有方块。"
                            "“文字颜色”只改图里写着 currentColor 的地方（例子里是边框），别的颜色不变。", 13.0f, NULL);
    }

    view = lnv_widget_callbacks_init();
    view.draw = draw_view;
    view.event = event_view;
    if (r == LNV_OK) r = demo_drawn(page, "SvgView", &view, lnv_length_fill(1.0f), &demo.view);
    if (r == LNV_OK) r = demo_text(page, "当作图标：16、20、24、32、48 像素，左边在浅色上，右边在深色上。", 13.0f, NULL);
    sizes = lnv_widget_callbacks_init();
    sizes.draw = draw_sizes;
    if (r == LNV_OK) r = demo_drawn(page, "SvgSizes", &sizes, lnv_length_dp(64.0f), &demo.sizes);

    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_SCROLL_VIEW, &scroll);
    if (r == LNV_OK) r = lnv_node_set_length(ui, scroll, LNV_PROP_HEIGHT, lnv_length_dp(120.0f));
    if (r == LNV_OK) r = lnv_node_append(ui, page, scroll);
    if (r == LNV_OK) r = demo_text(scroll, "", 13.0f, &demo.said);
    return r;
}

static bool demo_on_event(void *user, LnvApp *app, const LnvEvent *ev)
{
    LNV_UNUSED(user);
    LNV_UNUSED(app);
    if (ev->type == LNV_EVENT_DROP_FILE && ev->u.drop.text != NULL) svg_open(ev->u.drop.text);
    return false;
}

int main(void)
{
    LnvAppDesc ad = lnv_app_desc_default();
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvResult r;
    if (lnv_context_create(NULL, &demo.ctx) != LNV_OK) return 1;
    ad.app_name = "Lunivect svg-demo";
    ad.callbacks.event = demo_on_event;
    r = lnv_app_create(demo.ctx, &ad, &demo.app);
    if (r == LNV_OK) {
        wd.title = "SVG：把文件拖进来";
        wd.width = 820;
        wd.height = 820;
        wd.min_width = 480;
        wd.min_height = 480;
        wd.ui = true;
        r = lnv_window_create(demo.app, &wd, &demo.win);
    }
    if (r == LNV_OK) {
        demo.ui = lnv_window_ui(demo.win);
        r = lnv_ui_register_builtin_widgets(demo.ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC);
    }
    if (r == LNV_OK) r = demo_build();
    if (r == LNV_OK) {
        svg_show("自带的例子（把一个 .svg 文件拖进窗口，就换成它）", demo_first, sizeof(demo_first) - 1u);
        r = lnv_app_run(demo.app);
    }
    if (r != LNV_OK) fprintf(stderr, "svg-demo: %s: %s\n", lnv_result_name(r), lnv_context_last_error(demo.ctx));
    lnv_window_destroy(demo.win);
    lnv_app_destroy(demo.app);
    lnv_drawing_release(demo.drawing);
    lnv_context_destroy(demo.ctx);
    return r == LNV_OK ? 0 : 1;
}
