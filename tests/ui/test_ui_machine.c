/*
 * Lunivect UI tests - translateX, translateY, rotate, scale of every node, and state machines (T6-PAR-10, RFC-0058).
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"
#include "ui_gpu.h"
#include "ui_machine_layout.h"
#include "lunivect/ui_machine.h"
#include "lnv_test.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { SM_W = 240, SM_H = 180, SM_PITCH = 1024 };

typedef struct SmFx_ {
    LnvTrackingAllocator trk;
    LnvLogSink sink;
    LnvContext *ctx;
    LnvGpuDevice *dev;
    LnvRender2D *r2d;
    LnvUi *ui;
    LnvGpuTexture tex;
    LnvGpuBuffer rb;
    uint8_t *px;
    int64_t now_ns;
    uint32_t clock;
    LnvNode page;
    uint32_t errors;                     /* in the log, and the last of them */
    char error[512];
} SmFx_;

static void sm_log(void *user, const LnvLogRecord *rec)
{
    SmFx_ *f = (SmFx_ *)user;
    const size_t n = rec->message_len < sizeof(f->error) ? rec->message_len : sizeof(f->error) - 1u;
    if (rec->level != LNV_LOG_ERROR) return;
    f->errors++;
    memcpy(f->error, rec->message, n);
    f->error[n] = '\0';
}

static LnvValue sm_len(float dip)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_LENGTH;
    v.u.length = lnv_length_dp(dip);
    return v;
}

static LnvValue sm_xf(LnvMat3 m)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_TRANSFORM;
    v.u.transform = m;
    return v;
}

static void sm_set(SmFx_ *f, LnvNode n, LnvPropId id, LnvValue v) { LNV_CHECK_OK(lnv_node_set(f->ui, n, id, &v)); }
static void sm_num(SmFx_ *f, LnvNode n, LnvPropId id, float x) { sm_set(f, n, id, lnv_value_float(x)); }

static float sm_get(const SmFx_ *f, LnvNode n, LnvPropId id)
{
    LnvValue v;
    if (lnv_node_get(f->ui, n, id, &v) != LNV_OK || v.type != LNV_VALUE_FLOAT) return NAN;
    return v.u.f;
}

static LnvNode sm_add(SmFx_ *f, LnvNode parent, LnvWidgetClassId cls, LnvRect at)
{
    LnvNode n = {0u};
    LNV_CHECK_OK(lnv_node_create(f->ui, cls, &n));
    sm_set(f, n, LNV_PROP_WIDTH, sm_len(at.w));
    sm_set(f, n, LNV_PROP_HEIGHT, sm_len(at.h));
    LNV_CHECK_OK(lnv_node_append(f->ui, parent, n));
    sm_set(f, n, LNV_PROP_ABSOLUTE_LEFT, sm_len(at.x));
    sm_set(f, n, LNV_PROP_ABSOLUTE_TOP, sm_len(at.y));
    return n;
}

static void sm_ground(SmFx_ *f, LnvNode n, LnvColor8 c) { sm_set(f, n, LNV_PROP_BACKGROUND, lnv_value_brush(lnv_paint_solid(c))); }

static bool sm_open(SmFx_ *f, bool gpu)
{
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvContextDesc cd = lnv_context_desc_default();
    memset(f, 0, sizeof(*f));
    f->now_ns = 1000LL * LNV_NS_PER_MS;
    if (lnv_tracking_allocator_init(&f->trk, lnv_default_allocator()) != LNV_OK) return false;
    f->sink = lnv_log_sink_init();
    f->sink.write = sm_log;
    f->sink.user = f;
    f->sink.min_level = LNV_LOG_ERROR;
    cd.allocator = &f->trk.iface;
    cd.log = &f->sink;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK) return false;
#if defined(LNV_GPU_HAS_D3D11) || defined(LNV_GPU_HAS_VULKAN) || defined(LNV_GPU_HAS_METAL)
    if (gpu) {
        LnvGpuDeviceDesc dd = ui_test_gpu_desc();
        LnvGpuTextureDesc td = lnv_gpu_texture_desc_default();
        LnvGpuBufferDesc bd;
        if (lnv_gpu_device_create(f->ctx, &dd, &f->dev) != LNV_OK || lnv_render2d_create(f->dev, NULL, &f->r2d) != LNV_OK) return false;
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.width = SM_W;
        td.height = SM_H;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
        memset(&bd, 0, sizeof(bd));
        bd.size = (uint32_t)sizeof(bd);
        bd.byte_size = (uint64_t)SM_PITCH * SM_H;
        bd.usage = LNV_GPU_BUFFER_COPY_DST;
        bd.memory = LNV_GPU_MEMORY_READBACK;
        if (lnv_gpu_texture_create(f->dev, &td, NULL, &f->tex) != LNV_OK || lnv_gpu_buffer_create(f->dev, &bd, NULL, &f->rb) != LNV_OK) return false;
        f->px = (uint8_t *)calloc(SM_PITCH, SM_H);
        if (f->px == NULL) return false;
        ud.render2d = f->r2d;
    }
#else
    if (gpu) return false;
#endif
    if (lnv_ui_create(f->ctx, &ud, &f->ui) != LNV_OK) return false;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED));
    sm_ground(f, lnv_ui_root(f->ui), lnv_color8(0u, 0u, 0u, 255u));
    LNV_CHECK_OK(lnv_node_create(f->ui, LNV_WIDGET_ABSOLUTE, &f->page));
    LNV_CHECK_OK(lnv_node_append(f->ui, lnv_ui_root(f->ui), f->page));
    return true;
}

static void sm_close(SmFx_ *f)
{
    LnvAllocStats st;
    if (f->ui != NULL) lnv_ui_destroy(f->ui);
    free(f->px);
    if (f->rb.id != 0u) lnv_gpu_buffer_destroy(f->dev, f->rb);
    if (f->tex.id != 0u) lnv_gpu_texture_destroy(f->dev, f->tex);
    if (f->r2d != NULL) lnv_render2d_destroy(f->r2d);
    if (f->dev != NULL) lnv_gpu_device_destroy(f->dev);
    lnv_context_destroy(f->ctx);
    lnv_tracking_allocator_stats(&f->trk, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&f->trk);
}

static void sm_step_ns(SmFx_ *f, int64_t ns)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    f->now_ns += ns;
    fi.width = (float)SM_W;
    fi.height = (float)SM_H;
    fi.time_ns = f->now_ns;
    fi.clock_generation = f->clock;
    LNV_CHECK_OK(lnv_ui_begin_frame(f->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(f->ui));
}

static void sm_step(SmFx_ *f, int ms) { sm_step_ns(f, ms * LNV_NS_PER_MS); }

static void sm_draw(SmFx_ *f, uint8_t *out)
{
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    LNV_REQUIRE(lnv_gpu_begin_frame(f->dev, NULL) == LNV_OK);
    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = f->tex;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.clear_color = lnv_color8(0u, 0u, 0u, 255u);
    rt.content_scale = 1.0f;
    rt.time_ns = f->now_ns;
    LNV_REQUIRE(lnv_render2d_begin(f->r2d, &rt, &canvas) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_draw(f->ui, canvas));
    LNV_CHECK_OK(lnv_render2d_end(f->r2d, canvas, NULL));
    memset(&reg, 0, sizeof(reg));
    reg.width = SM_W;
    reg.height = SM_H;
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f->dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, f->tex, &reg, f->rb, 0u, SM_PITCH);
    LNV_REQUIRE(lnv_gpu_submit(f->dev, cmd) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(f->dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(f->dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_buffer_read(f->dev, f->rb, 0u, f->px, (uint64_t)SM_PITCH * SM_H) == LNV_OK);
    memcpy(out, f->px, (size_t)SM_PITCH * SM_H);
}

/* ==== The four properties (§9) =============================================================== */

typedef struct SmBox_ {
    LnvNode box, inner;
} SmBox_;

static SmBox_ sm_box(SmFx_ *f)
{
    SmBox_ b;
    b.box = sm_add(f, f->page, LNV_WIDGET_ABSOLUTE, lnv_rect(70.0f, 50.0f, 90.0f, 60.0f));
    b.inner = sm_add(f, b.box, LNV_WIDGET_ABSOLUTE, lnv_rect(10.0f, 5.0f, 30.0f, 20.0f));
    sm_ground(f, b.box, lnv_color8(200u, 60u, 40u, 255u));
    sm_ground(f, b.inner, lnv_color8(30u, 180u, 220u, 255u));
    return b;
}

typedef struct SmMove_ {
    float x, y, turn, scale;
    bool own;                     /* and a `transform` of its own inside of that */
    LnvVec2 origin;
} SmMove_;

static const SmMove_ sm_moves[] = {
    {12.0f, -7.0f, 0.0f, 1.0f, false, {0.5f, 0.5f}}, {0.0f, 0.0f, 30.0f, 1.0f, false, {0.5f, 0.5f}},
    {0.0f, 0.0f, 0.0f, 0.6f, false, {0.5f, 0.5f}},   {9.0f, 14.0f, -40.0f, 1.3f, false, {0.0f, 1.0f}},
    {5.0f, 3.0f, 75.0f, 0.8f, true, {0.25f, 0.5f}},  {0.0f, 0.0f, 0.0f, -1.0f, true, {0.5f, 0.5f}},
};

static LnvMat3 sm_own(void) { return lnv_mat3_mul(lnv_mat3_translate(6.0f, -4.0f), lnv_mat3_scale(1.2f, 0.7f)); }

static void sm_move(SmFx_ *f, LnvNode n, const SmMove_ *m, bool as_one)
{
    LnvValue at;
    memset(&at, 0, sizeof(at));
    at.type = LNV_VALUE_POINT;
    at.u.vec2 = m->origin;
    sm_set(f, n, LNV_PROP_TRANSFORM_ORIGIN, at);
    if (as_one) {
        LnvMat3 all = lnv_mat3_mul(lnv_mat3_translate(m->x, m->y),
                                   lnv_mat3_mul(lnv_mat3_rotate(m->turn * 3.14159265358979f / 180.0f), lnv_mat3_scale(m->scale, m->scale)));
        sm_set(f, n, LNV_PROP_TRANSFORM, sm_xf(m->own ? lnv_mat3_mul(all, sm_own()) : all));
        return;
    }
    sm_num(f, n, LNV_PROP_TRANSLATE_X, m->x);
    sm_num(f, n, LNV_PROP_TRANSLATE_Y, m->y);
    sm_num(f, n, LNV_PROP_ROTATE, m->turn);
    sm_num(f, n, LNV_PROP_SCALE, m->scale);
    if (m->own) sm_set(f, n, LNV_PROP_TRANSFORM, sm_xf(sm_own()));
}

/* The same as one `transform` made of them, for the picture, the pointer and a screen reader. */
static void test_move_same_as_transform(void)
{
    size_t k;
    for (k = 0u; k < sizeof(sm_moves) / sizeof(sm_moves[0]); ++k) {
        SmFx_ f[2];
        SmBox_ b[2];
        uint8_t *px[2];
        int i, x, y, worst = 0, hits = 0;
        for (i = 0; i < 2; ++i) {
            const bool ok = sm_open(&f[i], true);
            LNV_REQUIRE(ok);
            b[i] = sm_box(&f[i]);
            sm_move(&f[i], b[i].box, &sm_moves[k], i == 1);
            sm_step(&f[i], 16);
            px[i] = (uint8_t *)calloc(SM_PITCH, SM_H);
            LNV_REQUIRE(px[i] != NULL);
            sm_draw(&f[i], px[i]);
        }
        for (y = 0; y < SM_H; ++y) {
            for (x = 0; x < SM_W; ++x) {
                const uint8_t *a = px[0] + y * SM_PITCH + x * 4, *c = px[1] + y * SM_PITCH + x * 4;
                int j;
                for (j = 0; j < 3; ++j) worst = abs(a[j] - c[j]) > worst ? abs(a[j] - c[j]) : worst;
            }
        }
        LNV_CHECK(worst <= 2);
        for (y = 1; y < SM_H; y += 3) {
            for (x = 1; x < SM_W; x += 3) {
                const LnvVec2 at = lnv_vec2((float)x + 0.37f, (float)y + 0.41f);
                const uint64_t a = lnv_ui_hit_test(f[0].ui, at).id, c = lnv_ui_hit_test(f[1].ui, at).id;
                LNV_CHECK((a == b[0].box.id) == (c == b[1].box.id) && (a == b[0].inner.id) == (c == b[1].inner.id));
                hits += a == b[0].inner.id;
            }
        }
        LNV_CHECK(hits > 10);
        for (i = 0; i < 2; ++i) {
            free(px[i]);
            sm_close(&f[i]);
        }
    }
}

static bool sm_hits(SmFx_ *f, LnvNode n, float x, float y) { return lnv_ui_hit_test(f->ui, lnv_vec2(x, y)).id == n.id; }

/* Whichever layer the value comes from, and none is left behind when it goes. */
static void test_move_layers(void)
{
    SmFx_ f;
    LnvNode n;
    LnvAnim a = {0u};
    const LnvValue far_away = lnv_value_float(100.0f);
    const LnvAnimValue none = lnv_anim_value_f32(0.0f), all = lnv_anim_value_f32(100.0f);
    LnvAnimDesc d;
    const bool ok = sm_open(&f, false);
    LNV_REQUIRE(ok);
    n = sm_add(&f, f.page, LNV_WIDGET_PANEL, lnv_rect(20.0f, 20.0f, 40.0f, 40.0f));
    sm_ground(&f, n, lnv_color8(200u, 60u, 40u, 255u));
    sm_step(&f, 16);
    LNV_CHECK(sm_hits(&f, n, 40.0f, 40.0f) && !sm_hits(&f, n, 140.0f, 40.0f));
    /* set here */
    sm_set(&f, n, LNV_PROP_TRANSLATE_X, far_away);
    LNV_CHECK(!sm_hits(&f, n, 40.0f, 40.0f) && sm_hits(&f, n, 140.0f, 40.0f)); /* at once, without a layout */
    LNV_CHECK_OK(lnv_node_clear(f.ui, n, LNV_PROP_TRANSLATE_X));
    LNV_CHECK(sm_hits(&f, n, 40.0f, 40.0f) && !sm_hits(&f, n, 140.0f, 40.0f));
    /* a style */
    {
        LnvStyleSetter set;
        LnvStyleRule rule;
        LnvThemeDesc td = lnv_theme_desc_default();
        LnvTheme *base = NULL, *theme = NULL;
        memset(&set, 0, sizeof(set));
        memset(&rule, 0, sizeof(rule));
        set.property = "translateX";
        set.value = far_away;
        rule.style_class = "moved";
        rule.setters = &set;
        rule.setter_count = 1u;
        LNV_REQUIRE(lnv_theme_create_builtin(f.ctx, LNV_BUILTIN_THEME_LIGHT, NULL, &base) == LNV_OK);
        td.base = base;
        td.rules = &rule;
        td.rule_count = 1u;
        LNV_REQUIRE(lnv_theme_create(f.ctx, &td, &theme) == LNV_OK);
        LNV_CHECK_OK(lnv_ui_set_theme(f.ui, theme));
        lnv_theme_release(theme);
        lnv_theme_release(base);
    }
    LNV_CHECK_OK(lnv_node_add_class(f.ui, n, "moved"));
    sm_step(&f, 16);
    LNV_CHECK(!sm_hits(&f, n, 40.0f, 40.0f) && sm_hits(&f, n, 140.0f, 40.0f));
    LNV_CHECK_OK(lnv_node_remove_class(f.ui, n, "moved"));
    sm_step(&f, 16);
    LNV_CHECK(sm_hits(&f, n, 40.0f, 40.0f) && !sm_hits(&f, n, 140.0f, 40.0f));
    /* an animation */
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.from = none;
    d.to = all;
    d.duration_ns = 100 * LNV_NS_PER_MS;
    d.easing = lnv_easing_preset(LNV_EASE_LINEAR);
    LNV_CHECK_OK(lnv_node_animate(f.ui, n, LNV_PROP_TRANSLATE_X, &d, &a));
    sm_step(&f, 0);
    sm_step(&f, 95);
    LNV_CHECK_NEAR(sm_get(&f, n, LNV_PROP_TRANSLATE_X), 95.0f, 0.5f);
    LNV_CHECK(!sm_hits(&f, n, 40.0f, 40.0f) && sm_hits(&f, n, 134.0f, 40.0f));
    sm_step(&f, 10);
    LNV_CHECK(sm_hits(&f, n, 40.0f, 40.0f) && !sm_hits(&f, n, 134.0f, 40.0f));
    /* nothing of it with a size of 0 */
    sm_num(&f, n, LNV_PROP_SCALE, 0.0f);
    LNV_CHECK(!sm_hits(&f, n, 40.0f, 40.0f));
    sm_num(&f, n, LNV_PROP_SCALE, 1.0f);
    LNV_CHECK(sm_hits(&f, n, 40.0f, 40.0f));
    sm_close(&f);
}

/* The default of a class of the application. */
static void test_move_class_default(void)
{
    SmFx_ f;
    LnvNode n;
    LnvWidgetClassId cls = 0u;
    LnvPropertyDesc p;
    LnvWidgetClassDesc cd = lnv_widget_class_desc_default();
    const bool ok = sm_open(&f, false);
    LNV_REQUIRE(ok);
    memset(&p, 0, sizeof(p));
    p.name = "translateX";
    p.type = LNV_VALUE_FLOAT;
    p.default_value = lnv_value_float(100.0f);
    p.flags = LNV_PROP_AFFECTS_RENDER | LNV_PROP_ANIMATABLE;
    cd.name = "Shifted";
    cd.base = "Absolute";
    cd.properties = &p;
    cd.property_count = 1u;
    LNV_REQUIRE(lnv_ui_register_widget(f.ui, &cd, &cls) == LNV_OK);
    n = sm_add(&f, f.page, cls, lnv_rect(20.0f, 20.0f, 40.0f, 40.0f));
    sm_ground(&f, n, lnv_color8(200u, 60u, 40u, 255u));
    sm_step(&f, 16);
    LNV_CHECK(!sm_hits(&f, n, 40.0f, 40.0f) && sm_hits(&f, n, 140.0f, 40.0f));
    sm_close(&f);
}

/* ==== State machines ========================================================================= */

#define SM_MS LNV_NS_PER_MS

/* What LNV_UI_EVENT_MACHINE_CHANGED has said: "a>b a>c:trigger ". */
typedef struct SmSeen_ {
    char text[4096];
    size_t len;
} SmSeen_;

static void sm_put(SmSeen_ *s, const char *what)
{
    const size_t n = strlen(what);
    if (s->len + n + 1u > sizeof(s->text)) return;
    memcpy(s->text + s->len, what, n + 1u);
    s->len += n;
}

static void sm_on_changed(LnvUi *ui, LnvUiEvent *e, void *user)
{
    const LnvMachineChangedEventArgs *a = (const LnvMachineChangedEventArgs *)e->args;
    SmSeen_ *s = (SmSeen_ *)user;
    LNV_UNUSED(ui);
    sm_put(s, a->from);
    sm_put(s, ">");
    sm_put(s, a->to);
    if (a->trigger != NULL) {
        sm_put(s, ":");
        sm_put(s, a->trigger);
    }
    sm_put(s, " ");
}

static void sm_watch(SmFx_ *f, LnvNode n, SmSeen_ *s)
{
    memset(s, 0, sizeof(*s));
    LNV_CHECK_OK(lnv_node_on(f->ui, n, LNV_UI_EVENT_MACHINE_CHANGED, 0u, sm_on_changed, s, NULL));
}

/* Says what is different and forgets it. */
static void sm_said(SmSeen_ *s, const char *want, int line)
{
    if (strcmp(s->text, want) != 0) {
        printf("line %d: the events are '%s', not '%s'\n", line, s->text, want);
        LNV_CHECK(false);
    }
    s->len = 0u;
    s->text[0] = '\0';
}
#define SM_SAID(s, want) sm_said((s), (want), __LINE__)

static void sm_at(const SmFx_ *f, LnvNode n, const char *want, int line)
{
    const char *is = lnv_node_machine_state(f->ui, n);
    if (is == NULL || strcmp(is, want) != 0) {
        printf("line %d: the state is '%s', not '%s'\n", line, is != NULL ? is : "(none)", want);
        LNV_CHECK(false);
    }
}
#define SM_AT(f, n, want) sm_at((f), (n), (want), __LINE__)

/* A description, piece by piece. */
typedef struct SmDesc_ {
    LnvMachineState states[10];
    LnvMachineTransition go[20];
    LnvMachineInput in[8];
    LnvMachineDesc d;
} SmDesc_;

static void sm_begin(SmDesc_ *b, int ms)
{
    memset(b, 0, sizeof(*b));
    b->d = lnv_machine_desc_default();
    b->d.timing = lnv_machine_timing(ms * SM_MS, LNV_EASE_LINEAR);
    b->d.states = b->states;
    b->d.transitions = b->go;
    b->d.inputs = b->in;
}

static void sm_state(SmDesc_ *b, const char *name, const LnvMachineSetter *setters, uint32_t count)
{
    LnvMachineState *s = &b->states[b->d.state_count++];
    s->name = name;
    s->setters = setters;
    s->setter_count = count;
}

static void sm_input(SmDesc_ *b, const char *name, LnvValue v)
{
    LnvMachineInput *i = &b->in[b->d.input_count++];
    i->name = name;
    i->initial = v;
}

static void sm_trigger(SmDesc_ *b, const char *name)
{
    LnvMachineInput *i = &b->in[b->d.input_count++];
    i->name = name;
    i->trigger = true;
}

static void sm_go(SmDesc_ *b, LnvMachineTransition t) { b->go[b->d.transition_count++] = t; }

static LnvMachine *sm_make(SmFx_ *f, const SmDesc_ *b)
{
    LnvMachine *m = NULL;
    if (lnv_machine_create(f->ctx, &b->d, &m) != LNV_OK) printf("lnv_machine_create: %s\n", lnv_context_last_error(f->ctx));
    LNV_CHECK(m != NULL);
    return m;
}

static void sm_give(SmFx_ *f, LnvNode n, const SmDesc_ *b)
{
    LnvMachine *m = sm_make(f, b);
    LNV_CHECK_OK(lnv_node_set_machine(f->ui, n, m));
    lnv_machine_release(m);
}

static LnvMachineSetter sm_sets(const char *target, const char *property, float x)
{
    LnvMachineSetter s;
    s.target = target;
    s.property = property;
    s.value = lnv_value_float(x);
    s.input = NULL;
    return s;
}

static LnvMachineSetter sm_follows(const char *target, const char *property, const char *input)
{
    LnvMachineSetter s = sm_sets(target, property, 0.0f);
    s.input = input;
    return s;
}

/* A card with the machine, and two boxes in it. */
typedef struct SmCard_ {
    LnvNode card, a, b;
} SmCard_;

static SmCard_ sm_card(SmFx_ *f)
{
    SmCard_ c;
    c.card = sm_add(f, f->page, LNV_WIDGET_ABSOLUTE, lnv_rect(20.0f, 20.0f, 200.0f, 140.0f));
    c.a = sm_add(f, c.card, LNV_WIDGET_ABSOLUTE, lnv_rect(10.0f, 10.0f, 30.0f, 20.0f));
    c.b = sm_add(f, c.card, LNV_WIDGET_ABSOLUTE, lnv_rect(10.0f, 60.0f, 30.0f, 20.0f));
    LNV_CHECK_OK(lnv_node_set_name(f->ui, c.card, "card"));
    LNV_CHECK_OK(lnv_node_set_name(f->ui, c.a, "a"));
    LNV_CHECK_OK(lnv_node_set_name(f->ui, c.b, "b"));
    return c;
}

static void sm_flag(SmFx_ *f, LnvNode n, const char *input, bool on) { LNV_CHECK_OK(lnv_node_machine_set_bool(f->ui, n, input, on)); }
static void sm_say(SmFx_ *f, LnvNode n, const char *input, float x) { LNV_CHECK_OK(lnv_node_machine_set_number(f->ui, n, input, x)); }
static void sm_fire(SmFx_ *f, LnvNode n, const char *trigger) { LNV_CHECK_OK(lnv_node_machine_fire(f->ui, n, trigger)); }
static void sm_jump(SmFx_ *f, LnvNode n, const char *state) { LNV_CHECK_OK(lnv_node_machine_go(f->ui, n, state)); }

/* INT64_MAX: no frame. 0: as soon as possible. */
static int64_t sm_deadline(const SmFx_ *f)
{
    int64_t at = INT64_MAX;
    return lnv_ui_needs_frame(f->ui, &at) ? 0 : at;
}

/* ==== Which state (§3) ======================================================================= */

static void test_sm_order(void)
{
    SmFx_ f;
    SmDesc_ b;
    SmSeen_ seen;
    SmCard_ c;
    LnvMachineTest x = {"x", LNV_MACHINE_EQ, 1.0f}, y = {"y", LNV_MACHINE_EQ, 1.0f};
    const bool ok = sm_open(&f, false);
    LNV_REQUIRE(ok);
    c = sm_card(&f);
    sm_begin(&b, 0);
    sm_state(&b, "s0", NULL, 0u);
    sm_state(&b, "s1", NULL, 0u);
    sm_state(&b, "s2", NULL, 0u);
    sm_state(&b, "s3", NULL, 0u);
    sm_input(&b, "x", lnv_value_bool(false));
    sm_input(&b, "y", lnv_value_bool(false));
    sm_trigger(&b, "t");
    sm_trigger(&b, "u");
    sm_go(&b, lnv_machine_when("s0", "s1", &x, 1u));
    sm_go(&b, lnv_machine_when("s0", "s2", &y, 1u));
    sm_go(&b, lnv_machine_on("s1", "s2", "t"));
    sm_go(&b, lnv_machine_on("s2", "s3", "u"));
    sm_go(&b, lnv_machine_on("s3", "s0", "t"));
    sm_give(&f, c.card, &b);
    sm_watch(&f, c.card, &seen);
    SM_AT(&f, c.card, "s0");
    sm_step(&f, 16);
    SM_SAID(&seen, ""); /* nobody went to the first state */
    /* two are possible: the first that is written */
    sm_flag(&f, c.card, "y", true);
    sm_flag(&f, c.card, "x", true);
    SM_AT(&f, c.card, "s0"); /* not before the update */
    sm_step(&f, 16);
    SM_SAID(&seen, "s0>s1 ");
    sm_step(&f, 16);
    SM_SAID(&seen, "");
    LNV_CHECK(sm_deadline(&f) == INT64_MAX);
    /* a trigger that nobody waits for is forgotten */
    sm_fire(&f, c.card, "u");
    sm_fire(&f, c.card, "t");
    sm_step(&f, 16);
    SM_SAID(&seen, "s1>s2:t ");
    sm_step(&f, 16);
    SM_SAID(&seen, "");
    /* one after the other, and what needs no trigger in between */
    sm_fire(&f, c.card, "u");
    sm_fire(&f, c.card, "t");
    sm_fire(&f, c.card, "t");
    sm_step(&f, 16);
    SM_SAID(&seen, "s2>s3:u s3>s0:t s0>s1 s1>s2:t ");
    /* where the application says comes first; there already is nothing */
    sm_fire(&f, c.card, "t");
    sm_jump(&f, c.card, "s1");
    sm_jump(&f, c.card, "s3"); /* the last one counts */
    sm_step(&f, 16);
    SM_SAID(&seen, "s2>s3 s3>s0:t s0>s1 ");
    sm_jump(&f, c.card, "s1");
    sm_step(&f, 16);
    SM_SAID(&seen, "");
    /* only the last value of an input counts */
    sm_jump(&f, c.card, "s0");
    sm_flag(&f, c.card, "x", false);
    sm_flag(&f, c.card, "y", false);
    sm_step(&f, 16);
    SM_SAID(&seen, "s1>s0 ");
    sm_flag(&f, c.card, "x", true);
    sm_flag(&f, c.card, "x", false);
    sm_step(&f, 16);
    SM_SAID(&seen, "");
    sm_close(&f);
}

/* From any state: what is most important is written first, and one that leads to where it is keeps it there. */
static void test_sm_any_state(void)
{
    SmFx_ f;
    SmDesc_ b;
    SmSeen_ seen;
    SmCard_ c;
    LnvMachineTest hot = {"n", LNV_MACHINE_GT, 10.0f}, warm = {"n", LNV_MACHINE_GE, 5.0f}, cold = {"n", LNV_MACHINE_LT, 5.0f};
    LnvMachineTest none = {"n", LNV_MACHINE_NE, 0.0f}, both[2];
    LnvMachineTransition over;
    const bool ok = sm_open(&f, false);
    LNV_REQUIRE(ok);
    c = sm_card(&f);
    both[0] = none;
    both[1] = cold;
    sm_begin(&b, 0);
    sm_state(&b, "off", NULL, 0u);
    sm_state(&b, "cold", NULL, 0u);
    sm_state(&b, "warm", NULL, 0u);
    sm_state(&b, "hot", NULL, 0u);
    sm_input(&b, "n", lnv_value_float(7.0f));
    over = lnv_machine_when(NULL, "off", NULL, 0u);
    over.states = LNV_STATE_CHECKED | LNV_STATE_SELECTED;
    sm_go(&b, over);
    sm_go(&b, lnv_machine_when(NULL, "hot", &hot, 1u));
    sm_go(&b, lnv_machine_when(NULL, "warm", &warm, 1u));
    sm_go(&b, lnv_machine_when(NULL, "cold", both, 2u));
    b.d.initial = "hot";
    sm_give(&f, c.card, &b);
    sm_watch(&f, c.card, &seen);
    sm_step(&f, 16);
    SM_SAID(&seen, "hot>warm "); /* the first update goes on from there */
    sm_say(&f, c.card, "n", 11.0f);
    sm_step(&f, 16);
    sm_say(&f, c.card, "n", 12.0f);
    sm_step(&f, 16);
    sm_say(&f, c.card, "n", 4.0f);
    sm_step(&f, 16);
    sm_say(&f, c.card, "n", 0.0f);
    sm_step(&f, 16);
    SM_SAID(&seen, "warm>hot hot>cold "); /* with 0 nothing is possible, so it stays */
    LNV_CHECK_OK(lnv_node_set_state(f.ui, c.card, LNV_STATE_CHECKED, true));
    sm_step(&f, 16);
    SM_SAID(&seen, "");
    LNV_CHECK_OK(lnv_node_set_state(f.ui, c.card, LNV_STATE_SELECTED, true));
    sm_step(&f, 16);
    SM_SAID(&seen, "cold>off ");
    sm_say(&f, c.card, "n", 6.0f);
    sm_step(&f, 16);
    SM_SAID(&seen, "");
    LNV_CHECK_OK(lnv_node_set_state(f.ui, c.card, LNV_STATE_CHECKED, false));
    sm_step(&f, 16);
    SM_SAID(&seen, "off>warm ");
    LNV_CHECK(sm_deadline(&f) == INT64_MAX);
    sm_close(&f);
}

static uint32_t sm_rand(uint32_t *seed)
{
    *seed = *seed * 1664525u + 1013904223u;
    return *seed >> 12;
}

/* Triggers in one frame and in many come to the same. */
static void test_sm_frames(void)
{
    static const char *const names[6] = {"s0", "s1", "s2", "s3", "s4", "s5"};
    static const char *const fires[3] = {"t", "u", "v"};
    uint32_t round, k, seed = 7u;
    for (round = 0u; round < 40u; ++round) {
        SmFx_ f;
        SmDesc_ b;
        SmSeen_ one, many;
        LnvNode x, y;
        LnvMachine *m;
        const bool ok = sm_open(&f, false);
        LNV_REQUIRE(ok);
        x = sm_add(&f, f.page, LNV_WIDGET_ABSOLUTE, lnv_rect(0.0f, 0.0f, 10.0f, 10.0f));
        y = sm_add(&f, f.page, LNV_WIDGET_ABSOLUTE, lnv_rect(20.0f, 0.0f, 10.0f, 10.0f));
        sm_begin(&b, 0);
        for (k = 0u; k < 6u; ++k) sm_state(&b, names[k], NULL, 0u);
        for (k = 0u; k < 3u; ++k) sm_trigger(&b, fires[k]);
        for (k = 0u; k < 12u; ++k) {
            const uint32_t from = k % 6u, to = sm_rand(&seed) % 5u; /* one for each trigger, more would never be looked at */
            sm_go(&b, lnv_machine_on(names[from], names[to >= from ? to + 1u : to], fires[(k / 6u + round + k) % 3u]));
        }
        sm_go(&b, lnv_machine_when("s4", "s2", NULL, 0u));
        m = sm_make(&f, &b);
        LNV_CHECK_OK(lnv_node_set_machine(f.ui, x, m));
        LNV_CHECK_OK(lnv_node_set_machine(f.ui, y, m));
        lnv_machine_release(m);
        sm_watch(&f, x, &one);
        sm_watch(&f, y, &many);
        sm_step(&f, 16);
        for (k = 0u; k < 20u; ++k) {
            const char *a = fires[sm_rand(&seed) % 3u], *c = fires[sm_rand(&seed) % 3u], *d = fires[sm_rand(&seed) % 3u];
            sm_fire(&f, x, a);
            sm_fire(&f, x, c);
            sm_fire(&f, x, d);
            sm_fire(&f, y, a);
            sm_step(&f, 16);
            sm_fire(&f, y, c);
            sm_step(&f, 16);
            sm_fire(&f, y, d);
            sm_step(&f, 16);
            LNV_CHECK(strcmp(lnv_node_machine_state(f.ui, x), lnv_node_machine_state(f.ui, y)) == 0);
        }
        LNV_CHECK(strcmp(one.text, many.text) == 0);
        sm_close(&f);
    }
}

static void test_sm_after(void)
{
    SmFx_ f;
    SmDesc_ b;
    SmSeen_ seen;
    SmCard_ c;
    LnvMachineTest held = {"held", LNV_MACHINE_EQ, 0.0f};
    LnvMachineTransition t;
    int64_t entered;
    const bool ok = sm_open(&f, false);
    LNV_REQUIRE(ok);
    c = sm_card(&f);
    sm_begin(&b, 0);
    sm_state(&b, "on", NULL, 0u);
    sm_state(&b, "off", NULL, 0u);
    sm_state(&b, "gone", NULL, 0u);
    sm_input(&b, "held", lnv_value_bool(false));
    sm_trigger(&b, "back");
    sm_go(&b, lnv_machine_after("on", "off", 100 * SM_MS));
    sm_go(&b, lnv_machine_after("off", "gone", 50 * SM_MS));
    t = lnv_machine_after("gone", "on", 20 * SM_MS);
    t.tests = &held;
    t.test_count = 1u;
    sm_go(&b, t);
    sm_go(&b, lnv_machine_on(NULL, "on", "back"));
    sm_give(&f, c.card, &b); /* before the first frame: the time begins with that */
    sm_watch(&f, c.card, &seen);
    sm_step(&f, 16);
    entered = f.now_ns;
    LNV_CHECK(sm_deadline(&f) == entered + 100 * SM_MS);
    sm_step(&f, 60);
    LNV_CHECK(sm_deadline(&f) == entered + 100 * SM_MS);
    sm_step_ns(&f, 40 * SM_MS - 1);
    SM_AT(&f, c.card, "on");
    sm_step_ns(&f, 1);
    SM_SAID(&seen, "on>off ");
    /* after ten seconds without a frame one step, and the next state begins now */
    sm_step(&f, 10000);
    SM_SAID(&seen, "off>gone ");
    LNV_CHECK(sm_deadline(&f) == f.now_ns + 20 * SM_MS);
    /* while something else is missing nobody is waiting */
    sm_flag(&f, c.card, "held", true);
    sm_step(&f, 16);
    LNV_CHECK(sm_deadline(&f) == INT64_MAX);
    sm_step(&f, 500);
    SM_SAID(&seen, "");
    sm_flag(&f, c.card, "held", false);
    sm_step(&f, 1); /* it has been there for long enough */
    SM_SAID(&seen, "gone>on ");
    /* the same state again is no news and does not begin the time again */
    sm_step(&f, 60);
    sm_fire(&f, c.card, "back");
    sm_step(&f, 0);
    SM_SAID(&seen, "");
    LNV_CHECK(sm_deadline(&f) == f.now_ns + 40 * SM_MS);
    /* a clock that begins again */
    f.clock++;
    f.now_ns = 5 * SM_MS;
    sm_step(&f, 0);
    LNV_CHECK(sm_deadline(&f) == f.now_ns + 40 * SM_MS);
    sm_step(&f, 39);
    SM_SAID(&seen, "");
    sm_step(&f, 1);
    SM_SAID(&seen, "on>off ");
    sm_close(&f);
}

/* Two transitions that lead to each other. */
static void test_sm_stops(void)
{
    SmFx_ f;
    SmDesc_ b;
    SmSeen_ seen;
    SmCard_ c;
    LnvMachineTest x = {"x", LNV_MACHINE_EQ, 1.0f}, big = {"n", LNV_MACHINE_GE, 0.0f}, both[2];
    LnvMachineSetter up = sm_sets("a", "opacity", 0.5f);
    int i;
    const bool ok = sm_open(&f, false);
    LNV_REQUIRE(ok);
    c = sm_card(&f);
    both[0] = x;
    both[1] = big;
    sm_begin(&b, 0);
    sm_state(&b, "up", &up, 1u);
    sm_state(&b, "down", NULL, 0u);
    sm_input(&b, "x", lnv_value_bool(false));
    sm_input(&b, "n", lnv_value_float(0.0f));
    sm_go(&b, lnv_machine_when("up", "down", both, 2u));
    sm_go(&b, lnv_machine_when("down", "up", &x, 1u));
    sm_give(&f, c.card, &b);
    sm_watch(&f, c.card, &seen);
    sm_step(&f, 16);
    sm_flag(&f, c.card, "x", true);
    sm_step(&f, 16);
    SM_SAID(&seen, "up>down down>up up>down down>up up>down down>up up>down down>up ");
    SM_AT(&f, c.card, "up");
    LNV_CHECK_EQ_INT((int)f.errors, 1);
    LNV_CHECK(strstr(f.error, "'card'") != NULL && strstr(f.error, "'up'") != NULL && strstr(f.error, "'down'") != NULL);
    LNV_CHECK(sm_get(&f, c.a, LNV_PROP_OPACITY) == 0.5f);
    LNV_CHECK(sm_deadline(&f) == INT64_MAX);
    sm_step(&f, 16);
    SM_SAID(&seen, "");
    for (i = 1; i < 6; ++i) { /* it is said once */
        sm_say(&f, c.card, "n", (float)i);
        sm_step(&f, 16);
    }
    LNV_CHECK_EQ_INT((int)f.errors, 1);
    LNV_CHECK(sm_deadline(&f) == INT64_MAX);
    sm_flag(&f, c.card, "x", false);
    sm_step(&f, 16);
    SM_AT(&f, c.card, "up");
    LNV_CHECK_EQ_INT((int)f.errors, 1);
    sm_flag(&f, c.card, "x", true); /* it has been well in between */
    sm_step(&f, 16);
    LNV_CHECK_EQ_INT((int)f.errors, 2);
    sm_close(&f);
}

/* ==== How it gets there (§4) ================================================================= */

/* From rest it is what lnv_node_animate_to does. */
static void test_sm_like_animate_to(void)
{
    static const LnvEaseKind eases[] = {LNV_EASE_LINEAR, LNV_EASE_EASE_IN, LNV_EASE_EASE_OUT, LNV_EASE_EASE_IN_OUT, LNV_EASE_STANDARD, LNV_EASE_EMPHASIZED};
    size_t e;
    for (e = 0u; e < sizeof(eases) / sizeof(eases[0]); ++e) {
        SmFx_ f;
        SmDesc_ b;
        SmCard_ c;
        LnvAnim anim;
        LnvMachineSetter over[2];
        const LnvValue there = lnv_value_float(90.0f);
        int i;
        const bool ok = sm_open(&f, false);
        LNV_REQUIRE(ok);
        c = sm_card(&f);
        over[0] = sm_sets("a", "translateX", 90.0f);
        over[1] = sm_sets("a", "opacity", 0.25f);
        sm_begin(&b, 0);
        b.d.timing = lnv_machine_timing(200 * SM_MS, eases[e]);
        sm_state(&b, "rest", NULL, 0u);
        sm_state(&b, "over", over, 2u);
        sm_give(&f, c.card, &b);
        sm_step(&f, 16);
        LNV_CHECK_EQ_INT((int)lnv_node_value_source(f.ui, c.a, LNV_PROP_TRANSLATE_X), LNV_SOURCE_DEFAULT);
        sm_jump(&f, c.card, "over");
        sm_step(&f, 16);
        LNV_CHECK_OK(lnv_node_animate_to(f.ui, c.b, LNV_PROP_TRANSLATE_X, &there, 200 * SM_MS, lnv_easing_preset(eases[e]), &anim));
        for (i = 0; i < 25; ++i) {
            const float is = sm_get(&f, c.a, LNV_PROP_TRANSLATE_X), want = sm_get(&f, c.b, LNV_PROP_TRANSLATE_X);
            if (i < 20) LNV_CHECK_NEAR(is, want, 0.002f); /* then the animation is over, and shows nothing */
            LNV_CHECK((sm_deadline(&f) == 0) == (is != 90.0f || i == 0));
            sm_step(&f, 10);
        }
        LNV_CHECK(sm_get(&f, c.a, LNV_PROP_TRANSLATE_X) == 90.0f && sm_get(&f, c.a, LNV_PROP_OPACITY) == 0.25f);
        LNV_CHECK_EQ_INT((int)lnv_node_value_source(f.ui, c.a, LNV_PROP_TRANSLATE_X), LNV_SOURCE_MACHINE);
        sm_jump(&f, c.card, "rest");
        sm_step(&f, 16);
        sm_step(&f, 100);
        LNV_CHECK_EQ_INT((int)lnv_node_value_source(f.ui, c.a, LNV_PROP_TRANSLATE_X), LNV_SOURCE_MACHINE);
        sm_step(&f, 100); /* at its own value it has nothing to do with the machine any more */
        LNV_CHECK_EQ_INT((int)lnv_node_value_source(f.ui, c.a, LNV_PROP_TRANSLATE_X), LNV_SOURCE_DEFAULT);
        LNV_CHECK(sm_get(&f, c.a, LNV_PROP_OPACITY) == 1.0f && sm_deadline(&f) == INT64_MAX);
        sm_close(&f);
    }
}

/* At any time to any state: nothing jumps, and it arrives exactly. */
static void test_sm_smooth(void)
{
    static const char *const names[4] = {"s0", "s1", "s2", "s3"};
    uint32_t round, k, seed = 99u;
    for (round = 0u; round < 24u; ++round) {
        SmFx_ f;
        SmDesc_ b;
        SmCard_ c;
        LnvMachineSetter s[4];
        float was = 0.0f, slope = 0.0f, most = 0.0f;
        const bool spring = round % 3u == 2u;
        const bool ok = sm_open(&f, false);
        LNV_REQUIRE(ok);
        c = sm_card(&f);
        sm_begin(&b, 0);
        b.d.timing = lnv_machine_timing(200 * SM_MS, (LnvEaseKind)(LNV_EASE_EASE_IN_OUT));
        b.d.timing.use_spring = spring;
        b.d.timing.spring = lnv_spring_from_ratio(0.7f, 250.0f);
        for (k = 0u; k < 4u; ++k) {
            s[k] = sm_sets("a", "translateX", 100.0f * (float)k);
            sm_state(&b, names[k], &s[k], 1u);
        }
        sm_give(&f, c.card, &b);
        sm_step(&f, 16);
        for (k = 0u; k < 3500u; ++k) {
            float now;
            bool jumped = false;
            if (k < 1000u && sm_rand(&seed) % 40u == 0u) {
                sm_jump(&f, c.card, names[sm_rand(&seed) % 4u]);
                jumped = true;
            }
            sm_step(&f, 1);
            now = sm_get(&f, c.a, LNV_PROP_TRANSLATE_X);
            /* 300 in 200 ms at 1.7 times the mean speed is 2.6 a step; what bends may be faster for a moment. Its speed does not jump. */
            LNV_CHECK(fabsf(now - was) < (spring ? 6.0f : 8.0f));
            LNV_CHECK(fabsf((now - was) - slope) < (spring ? 0.5f : 1.0f) || jumped);
            most = lnv_maxf(most, fabsf((now - was) - slope));
            slope = now - was;
            was = now;
        }
        for (k = 0u; k < 4u && strcmp(lnv_node_machine_state(f.ui, c.card), names[k]) != 0; ++k) {}
        LNV_CHECK(sm_get(&f, c.a, LNV_PROP_TRANSLATE_X) == 100.0f * (float)k);
        LNV_CHECK(sm_deadline(&f) == INT64_MAX);
        LNV_CHECK(most < 3.0f);
        sm_close(&f);
    }
}

/* The application has been busy for half a second: what begins then begins from what is on the screen, and has not been going since. */
static void test_sm_stall(void)
{
    SmFx_ f;
    SmDesc_ b;
    SmCard_ c;
    LnvMachineSetter s1 = sm_sets("a", "translateX", 100.0f), s2 = sm_sets("a", "translateX", 300.0f);
    float x;
    const bool ok = sm_open(&f, false);
    LNV_REQUIRE(ok);
    c = sm_card(&f);
    sm_begin(&b, 200);
    b.d.timing.easing = lnv_easing_preset(LNV_EASE_LINEAR);
    sm_state(&b, "s0", NULL, 0u);
    sm_state(&b, "s1", &s1, 1u);
    sm_state(&b, "s2", &s2, 1u);
    sm_give(&f, c.card, &b);
    sm_num(&f, c.a, LNV_PROP_TRANSLATE_X, 0.0f);
    sm_step(&f, 16);
    sm_jump(&f, c.card, "s1");
    sm_step(&f, 16);
    sm_step(&f, 50);
    LNV_CHECK_NEAR(sm_get(&f, c.a, LNV_PROP_TRANSLATE_X), 25.0f, 0.001f);
    sm_jump(&f, c.card, "s2");
    sm_step(&f, 500);
    x = sm_get(&f, c.a, LNV_PROP_TRANSLATE_X);
    LNV_CHECK_NEAR(x, 25.0f, 0.001f);
    sm_step(&f, 16);
    LNV_CHECK(sm_get(&f, c.a, LNV_PROP_TRANSLATE_X) > x && sm_get(&f, c.a, LNV_PROP_TRANSLATE_X) < 80.0f);
    sm_close(&f);
}

/* A property that goes to the same in both states arrives when it would have. */
static void test_sm_same_goal(void)
{
    SmFx_ f;
    SmDesc_ b;
    SmCard_ c;
    LnvMachineSetter s1[3], s2[3];
    LnvMachinePropertyTiming late;
    int i;
    const bool ok = sm_open(&f, false);
    LNV_REQUIRE(ok);
    c = sm_card(&f);
    s1[0] = sm_sets("a", "opacity", 0.0f);
    s1[1] = sm_sets("a", "translateX", 50.0f);
    s1[2] = sm_sets("b", "opacity", 0.0f);
    s2[0] = s1[0];
    s2[1] = sm_sets("a", "translateX", 100.0f);
    s2[2] = s1[2];
    sm_begin(&b, 200);
    late.target = "b";
    late.property = "opacity";
    late.timing = lnv_machine_timing(100 * SM_MS, LNV_EASE_LINEAR);
    late.timing.delay_ns = 100 * SM_MS;
    b.d.property_timings = &late;
    b.d.property_timing_count = 1u;
    sm_state(&b, "none", NULL, 0u);
    sm_state(&b, "s1", s1, 3u);
    sm_state(&b, "s2", s2, 3u);
    sm_give(&f, c.card, &b);
    sm_num(&f, c.b, LNV_PROP_TRANSLATE_X, 0.0f);
    sm_step(&f, 16);
    sm_jump(&f, c.card, "s1");
    sm_step(&f, 16);
    for (i = 1; i <= 20; ++i) {
        if (i % 5 == 0) sm_jump(&f, c.card, i % 10 == 0 ? "s1" : "s2");
        sm_step(&f, 10);
        LNV_CHECK_NEAR(sm_get(&f, c.a, LNV_PROP_OPACITY), 1.0f - (float)i / 20.0f, 0.0001f);
        LNV_CHECK_NEAR(sm_get(&f, c.b, LNV_PROP_OPACITY), i <= 10 ? 1.0f : 1.0f - (float)(i - 10) / 10.0f, 0.0001f);
    }
    LNV_CHECK(sm_get(&f, c.a, LNV_PROP_OPACITY) == 0.0f && sm_get(&f, c.b, LNV_PROP_OPACITY) == 0.0f);
    sm_close(&f);
}

/* The same for a property that neither of the two states writes, and for one that follows the same input in both. */
static void test_sm_same_source(void)
{
    SmFx_ f;
    SmDesc_ b;
    SmCard_ c;
    LnvMachineSetter s0, s1[2], s2[2];
    int i;
    const bool ok = sm_open(&f, false);
    LNV_REQUIRE(ok);
    c = sm_card(&f);
    s0 = sm_sets("a", "opacity", 0.0f);
    s1[0] = s2[0] = sm_follows("b", "translateX", "x");
    s1[1] = sm_sets("a", "translateX", 50.0f);
    s2[1] = sm_sets("a", "translateX", 100.0f);
    sm_begin(&b, 200);
    b.d.timing.easing = lnv_easing_preset(LNV_EASE_LINEAR);
    sm_input(&b, "x", lnv_value_float(40.0f));
    sm_state(&b, "faded", &s0, 1u);
    sm_state(&b, "s1", s1, 2u);
    sm_state(&b, "s2", s2, 2u);
    sm_give(&f, c.card, &b);
    sm_step(&f, 16);
    LNV_CHECK(sm_get(&f, c.a, LNV_PROP_OPACITY) == 0.0f && sm_get(&f, c.b, LNV_PROP_TRANSLATE_X) == 0.0f);
    sm_jump(&f, c.card, "s1");
    sm_step(&f, 16);
    for (i = 1; i <= 20; ++i) {
        if (i % 5 == 0) sm_jump(&f, c.card, i % 10 == 0 ? "s1" : "s2");
        sm_step(&f, 10);
        LNV_CHECK_NEAR(sm_get(&f, c.a, LNV_PROP_OPACITY), (float)i / 20.0f, 0.0001f);
        LNV_CHECK_NEAR(sm_get(&f, c.b, LNV_PROP_TRANSLATE_X), 40.0f * (float)i / 20.0f, 0.001f);
    }
    LNV_CHECK(sm_get(&f, c.a, LNV_PROP_OPACITY) == 1.0f && sm_get(&f, c.b, LNV_PROP_TRANSLATE_X) == 40.0f);
    sm_close(&f);
}

/* A list that follows the pointer, and a spring takes it back when it is let go (§8.2). */
static void sm_pull(SmDesc_ *b, LnvMachineSetter *follow, LnvMachinePropertyTiming *list, const LnvMachineTest *held, const LnvMachineTest *loose)
{
    sm_begin(b, 0);
    *follow = sm_follows("a", "translateY", "distance");
    list->target = "a";
    list->property = "translateY";
    list->timing = lnv_machine_timing(0, LNV_EASE_LINEAR);
    list->timing.use_spring = true;
    list->timing.spring = lnv_spring_from_ratio(0.9f, 320.0f);
    b->d.property_timings = list;
    b->d.property_timing_count = 1u;
    sm_state(b, "rest", NULL, 0u);
    sm_state(b, "pulling", follow, 1u);
    sm_input(b, "distance", lnv_value_float(0.0f));
    sm_input(b, "held", lnv_value_bool(false));
    sm_go(b, lnv_machine_when("rest", "pulling", held, 1u));
    sm_go(b, lnv_machine_when("pulling", "rest", loose, 1u));
}

/* The speed with which the spring must have begun so that it is at `x` after `t`, from `from` to 0. */
static float sm_speed_of(float from, float x, double t)
{
    const LnvSpringParams p = lnv_spring_from_ratio(0.9f, 320.0f);
    LnvSpringSample a, b;
    lnv_spring_eval(&p, 1.0f, 0.0f, 0.0f, t, &a);
    lnv_spring_eval(&p, 0.0f, 0.0f, 1.0f, t, &b);
    return (x - from * a.value) / b.value;
}

static void test_sm_let_go(void)
{
    const int64_t frame = 1000000000LL / 144;
    const LnvMachineTest held = {"held", LNV_MACHINE_EQ, 1.0f}, loose = {"held", LNV_MACHINE_EQ, 0.0f};
    int last, way;
    for (way = 0; way < 3; ++way) { /* 1: the distance is 0 in the same update; 2: it has been still for 100 ms */
        for (last = 20; last < 48; ++last) {
            SmFx_ f;
            SmDesc_ b;
            SmCard_ c;
            LnvMachineSetter follow;
            LnvMachinePropertyTiming list;
            int64_t start;
            float at = 0.0f, x, speed;
            int i;
            const bool ok = sm_open(&f, false);
            LNV_REQUIRE(ok);
            c = sm_card(&f);
            sm_pull(&b, &follow, &list, &held, &loose);
            sm_give(&f, c.card, &b);
            sm_step(&f, 16);
            sm_flag(&f, c.card, "held", true);
            start = f.now_ns + frame;
            for (i = 0; i < last; ++i) {
                const int64_t t = f.now_ns + frame - start, tick = t / (8 * SM_MS); /* the mouse says something every 8 ms */
                at = 500.0f * (float)((double)(tick * 8 * SM_MS) * 1e-9);
                sm_say(&f, c.card, "distance", at);
                sm_step_ns(&f, frame);
                LNV_CHECK(sm_get(&f, c.a, LNV_PROP_TRANSLATE_Y) == at);
            }
            if (way == 2) sm_step(&f, 100);
            sm_flag(&f, c.card, "held", false);
            if (way == 1) sm_say(&f, c.card, "distance", 0.0f);
            sm_step_ns(&f, frame);
            x = sm_get(&f, c.a, LNV_PROP_TRANSLATE_Y);
            if (way == 2) {
                /* nothing moves: the spring begins with this update */
                LNV_CHECK(x == at);
                sm_step_ns(&f, frame);
                x = sm_get(&f, c.a, LNV_PROP_TRANSLATE_Y);
            }
            speed = sm_speed_of(at, x, (double)frame * 1e-9);
            LNV_CHECK_NEAR(speed, way == 2 ? 0.0f : 500.0f, way == 2 ? 1.0f : 75.0f);
            for (i = 0; i < 300 && sm_deadline(&f) == 0; ++i) sm_step_ns(&f, frame);
            LNV_CHECK(i < 300 && sm_get(&f, c.a, LNV_PROP_TRANSLATE_Y) == 0.0f);
            sm_close(&f);
        }
    }
}

/* The pointer is moving already when the list begins to follow it: the list begins from rest, and not with the speed of the pointer. */
static void test_sm_joins(void)
{
    const int64_t frame = 1000000000LL / 144;
    const LnvMachineTest held = {"held", LNV_MACHINE_EQ, 1.0f}, loose = {"held", LNV_MACHINE_EQ, 0.0f};
    SmFx_ f;
    SmDesc_ b;
    SmCard_ c;
    LnvMachineSetter follow;
    LnvMachinePropertyTiming list;
    float at = 0.0f, was = 0.0f, x = 0.0f;
    int i;
    const bool ok = sm_open(&f, false);
    LNV_REQUIRE(ok);
    c = sm_card(&f);
    sm_pull(&b, &follow, &list, &held, &loose);
    sm_give(&f, c.card, &b);
    sm_step(&f, 16);
    /* let go in the middle and caught again two frames later: by then the samples say how fast the pointer is */
    sm_flag(&f, c.card, "held", true);
    for (i = 0; i < 40; ++i) {
        at += 500.0f * (float)((double)frame * 1e-9);
        sm_say(&f, c.card, "distance", at);
        sm_step_ns(&f, frame);
    }
    sm_flag(&f, c.card, "held", false);
    for (i = 0; i < 300 && sm_deadline(&f) == 0; ++i) sm_step_ns(&f, frame);
    LNV_CHECK(sm_get(&f, c.a, LNV_PROP_TRANSLATE_Y) == 0.0f);
    sm_flag(&f, c.card, "held", true);
    for (i = 0; i < 12; ++i) {
        at += 500.0f * (float)((double)frame * 1e-9);
        sm_say(&f, c.card, "distance", at);
        sm_step_ns(&f, frame);
        was = x;
        x = sm_get(&f, c.a, LNV_PROP_TRANSLATE_Y);
        /* it catches up, and never faster than its spring takes it */
        LNV_CHECK(x >= was - 0.001f && x <= at + 0.001f);
        if (i == 0) LNV_CHECK(x < 1.5f);
    }
    sm_close(&f);
}

/* `a` follows the pointer, and then `b` does too: `b` was at rest, so it does not have the speed of the pointer at once. */
static void test_sm_second_follower(void)
{
    const int64_t frame = 1000000000LL / 144;
    SmFx_ f;
    SmDesc_ b;
    SmCard_ c;
    LnvMachineSetter one = sm_sets("a", "translateY", 0.0f), two[2];
    float at = 0.0f, was = 0.0f, x;
    int i;
    const bool ok = sm_open(&f, false);
    LNV_REQUIRE(ok);
    c = sm_card(&f);
    one.input = "distance";
    two[0] = one;
    two[1] = sm_sets("b", "translateY", 0.0f);
    two[1].input = "distance";
    sm_begin(&b, 200);
    b.d.timing.use_spring = true;
    b.d.timing.spring = lnv_spring_from_ratio(1.0f, 200.0f);
    sm_state(&b, "one", &one, 1u);
    sm_state(&b, "two", two, 2u);
    sm_input(&b, "distance", lnv_value_float(0.0f));
    sm_give(&f, c.card, &b);
    sm_step(&f, 16);
    for (i = 0; i < 32; ++i) {
        if (i == 20) sm_jump(&f, c.card, "two");
        at += 500.0f * (float)((double)frame * 1e-9);
        sm_say(&f, c.card, "distance", at);
        sm_step_ns(&f, frame);
        LNV_CHECK(sm_get(&f, c.a, LNV_PROP_TRANSLATE_Y) == at);
        x = sm_get(&f, c.b, LNV_PROP_TRANSLATE_Y);
        LNV_CHECK(i < 20 ? x == 0.0f : x >= was - 0.001f && x <= at);
        if (i == 20 || i == 21) LNV_CHECK(x < 1.0f); /* the pointer: 3.5 in a frame */
        was = x;
    }
    LNV_CHECK(was > 5.0f);
    sm_close(&f);
}

/* Taken hold of on its way back: it does not jump to the finger, and is there soon. */
static void test_sm_caught(void)
{
    const LnvMachineTest held = {"held", LNV_MACHINE_EQ, 1.0f}, loose = {"held", LNV_MACHINE_EQ, 0.0f};
    SmFx_ f;
    SmDesc_ b;
    SmCard_ c;
    LnvMachineSetter follow;
    LnvMachinePropertyTiming list;
    float was, now = 0.0f, finger = 60.0f;
    int i;
    const bool ok = sm_open(&f, false);
    LNV_REQUIRE(ok);
    c = sm_card(&f);
    sm_pull(&b, &follow, &list, &held, &loose);
    sm_give(&f, c.card, &b);
    sm_step(&f, 16);
    sm_flag(&f, c.card, "held", true);
    sm_say(&f, c.card, "distance", 120.0f);
    sm_step(&f, 1);
    for (i = 0; i < 1500 && sm_deadline(&f) == 0; ++i) sm_step(&f, 1);
    LNV_CHECK(sm_get(&f, c.a, LNV_PROP_TRANSLATE_Y) == 120.0f);
    sm_flag(&f, c.card, "held", false);
    for (i = 0; i < 60; ++i) sm_step(&f, 1);
    was = sm_get(&f, c.a, LNV_PROP_TRANSLATE_Y);
    LNV_CHECK(was > 20.0f && was < 110.0f);
    sm_say(&f, c.card, "distance", finger);
    sm_flag(&f, c.card, "held", true);
    for (i = 0; i < 1000; ++i) {
        finger += 0.1f;
        sm_say(&f, c.card, "distance", finger);
        sm_step(&f, 1);
        now = sm_get(&f, c.a, LNV_PROP_TRANSLATE_Y);
        LNV_CHECK(fabsf(now - was) < 3.0f);
        was = now;
    }
    LNV_CHECK(now == finger);
    sm_close(&f);
}

/* ==== Keyframes ============================================================================== */

static LnvKeyframe sm_key(float at, float x)
{
    LnvKeyframe k;
    memset(&k, 0, sizeof(k));
    k.time_norm = at;
    k.value = lnv_anim_value_f32(x);
    k.easing = lnv_easing_preset(LNV_EASE_LINEAR);
    return k;
}

static LnvMachineTrack sm_track(const char *target, const char *property, const LnvKeyframe *k, uint32_t count, int ms, uint32_t repeat)
{
    LnvMachineTrack t;
    memset(&t, 0, sizeof(t));
    t.target = target;
    t.property = property;
    t.keyframes = k;
    t.keyframe_count = count;
    t.duration_ns = ms * SM_MS;
    t.repeat_count = repeat;
    return t;
}

static void test_sm_tracks(void)
{
    SmFx_ f;
    SmDesc_ b;
    SmSeen_ seen;
    SmCard_ c;
    LnvKeyframe shake[3], turn[2];
    LnvMachineTrack once, forever;
    LnvMachineSetter after;
    int i;
    const bool ok = sm_open(&f, false);
    LNV_REQUIRE(ok);
    c = sm_card(&f);
    shake[0] = sm_key(0.0f, 0.0f);
    shake[1] = sm_key(0.5f, 40.0f);
    shake[2] = sm_key(1.0f, 20.0f);
    turn[0] = sm_key(0.0f, 0.0f);
    turn[1] = sm_key(1.0f, 360.0f);
    once = sm_track("a", "translateX", shake, 3u, 100, 1u); /* two rounds */
    once.offset_ns = 20 * SM_MS;
    forever = sm_track("b", "rotate", turn, 2u, 400, LNV_ANIM_REPEAT_INFINITE);
    after = sm_sets("a", "translateX", 60.0f);
    sm_begin(&b, 100);
    sm_state(&b, "rest", NULL, 0u);
    sm_state(&b, "shake", &after, 1u);
    b.states[1].tracks = &once;
    b.states[1].track_count = 1u;
    sm_state(&b, "turn", NULL, 0u);
    b.states[2].tracks = &forever;
    b.states[2].track_count = 1u;
    sm_trigger(&b, "again");
    sm_go(&b, lnv_machine_after("shake", "turn", LNV_MACHINE_AFTER_TRACKS));
    b.go[0].trigger = "again";
    sm_give(&f, c.card, &b);
    sm_watch(&f, c.card, &seen);
    sm_step(&f, 16);
    sm_jump(&f, c.card, "shake");
    sm_step(&f, 16); /* the time begins here */
    for (i = 0; i <= 42; ++i) {
        const float t = (float)(i * 5 - 20), in_round = t < 100.0f ? t : t - 100.0f;
        const float track = t <= 0.0f ? 0.0f : in_round < 50.0f ? in_round * 0.8f : 40.0f - (in_round - 50.0f) * 0.4f;
        LNV_CHECK_NEAR(sm_get(&f, c.a, LNV_PROP_TRANSLATE_X), track, 0.01f);
        LNV_CHECK(sm_deadline(&f) == (i < 4 ? f.now_ns + (20 - i * 5) * SM_MS : 0));
        sm_step(&f, 5);
    }
    sm_step(&f, 5); /* 220: over; from 20 to what the state says, in 100 ms */
    LNV_CHECK_NEAR(sm_get(&f, c.a, LNV_PROP_TRANSLATE_X), 20.0f, 1.0f);
    sm_step(&f, 50);
    LNV_CHECK_NEAR(sm_get(&f, c.a, LNV_PROP_TRANSLATE_X), 40.0f, 1.0f);
    sm_step(&f, 60);
    LNV_CHECK(sm_get(&f, c.a, LNV_PROP_TRANSLATE_X) == 60.0f && sm_deadline(&f) == INT64_MAX);
    SM_SAID(&seen, "rest>shake ");
    /* a picture that comes late begins with the last keyframe too, and at the time that it was over */
    sm_jump(&f, c.card, "rest");
    LNV_CHECK_OK(lnv_node_machine_settle(f.ui, c.card));
    sm_jump(&f, c.card, "shake");
    sm_step(&f, 16);
    sm_step(&f, 70); /* 40 */
    LNV_CHECK_NEAR(sm_get(&f, c.a, LNV_PROP_TRANSLATE_X), 40.0f, 0.01f);
    sm_step(&f, 150);
    LNV_CHECK_NEAR(sm_get(&f, c.a, LNV_PROP_TRANSLATE_X), 20.0f, 0.01f);
    sm_step(&f, 50);
    LNV_CHECK_NEAR(sm_get(&f, c.a, LNV_PROP_TRANSLATE_X), 40.0f, 1.0f);
    sm_step(&f, 50);
    LNV_CHECK(sm_get(&f, c.a, LNV_PROP_TRANSLATE_X) == 60.0f);
    SM_SAID(&seen, "shake>rest rest>shake ");
    /* `after` its tracks, together with a trigger */
    sm_fire(&f, c.card, "again");
    sm_step(&f, 16);
    SM_SAID(&seen, "shake>turn:again ");
    sm_step(&f, 100);
    LNV_CHECK_NEAR(sm_get(&f, c.b, LNV_PROP_ROTATE), 90.0f, 0.01f);
    LNV_CHECK(sm_get(&f, c.a, LNV_PROP_TRANSLATE_X) == 0.0f);
    sm_step(&f, 4000);
    LNV_CHECK_NEAR(sm_get(&f, c.b, LNV_PROP_ROTATE), 90.0f, 0.01f);
    LNV_CHECK(sm_deadline(&f) == 0);
    /* it ends where it is: no jump, and with the speed that it has */
    sm_jump(&f, c.card, "rest");
    sm_step(&f, 10);
    LNV_CHECK(sm_get(&f, c.b, LNV_PROP_ROTATE) > 85.0f && sm_get(&f, c.b, LNV_PROP_ROTATE) < 100.0f);
    sm_step(&f, 100);
    LNV_CHECK(sm_get(&f, c.b, LNV_PROP_ROTATE) == 0.0f && sm_deadline(&f) == INT64_MAX);
    /* from where it is into the first keyframe */
    sm_num(&f, c.b, LNV_PROP_ROTATE, 200.0f);
    sm_jump(&f, c.card, "turn");
    sm_step(&f, 16);
    LNV_CHECK_NEAR(sm_get(&f, c.b, LNV_PROP_ROTATE), 200.0f, 0.01f);
    sm_step(&f, 50);
    LNV_CHECK_NEAR(sm_get(&f, c.b, LNV_PROP_ROTATE), 45.0f + 100.0f, 0.01f);
    /* the offset is waited for again each time */
    sm_jump(&f, c.card, "shake");
    sm_step(&f, 16);
    LNV_CHECK_NEAR(sm_get(&f, c.a, LNV_PROP_TRANSLATE_X), 0.0f, 0.01f);
    sm_close(&f);
}

static void test_sm_played(void)
{
    SmFx_ f;
    SmDesc_ b;
    SmSeen_ seen;
    SmCard_ c;
    LnvKeyframe k[2];
    LnvMachineTrack t[2];
    const bool ok = sm_open(&f, false);
    LNV_REQUIRE(ok);
    c = sm_card(&f);
    k[0] = sm_key(0.0f, 0.0f);
    k[1] = sm_key(1.0f, 1.0f);
    t[0] = sm_track("a", "opacity", k, 2u, 100, 1u);
    t[0].offset_ns = 50 * SM_MS;
    t[1] = sm_track("b", "opacity", k, 2u, 70, LNV_ANIM_REPEAT_INFINITE); /* does not count */
    sm_begin(&b, 100);
    sm_state(&b, "in", NULL, 0u);
    b.states[0].tracks = t;
    b.states[0].track_count = 2u;
    sm_state(&b, "there", NULL, 0u);
    sm_go(&b, lnv_machine_after("in", "there", LNV_MACHINE_AFTER_TRACKS));
    sm_give(&f, c.card, &b);
    sm_watch(&f, c.card, &seen);
    sm_step(&f, 16);
    sm_step(&f, 249);
    SM_SAID(&seen, "");
    sm_step(&f, 1);
    SM_SAID(&seen, "in>there ");
    sm_step(&f, 200);
    LNV_CHECK(sm_deadline(&f) == INT64_MAX);
    sm_close(&f);
}

/* ==== Several things for one property (§5) =================================================== */

static void test_sm_layers(void)
{
    SmFx_ f;
    SmDesc_ b;
    SmCard_ c;
    LnvMachineSetter half = sm_sets("a", "opacity", 0.5f), low = sm_sets("a", "opacity", 0.1f);
    LnvAnimDesc ad = lnv_anim_desc_default();
    LnvAnim anim;
    LnvStyleSetter s[2];
    LnvStyleRule rules[2];
    LnvThemeDesc td = lnv_theme_desc_default();
    LnvTheme *th = NULL;
    const bool ok = sm_open(&f, false);
    LNV_REQUIRE(ok);
    c = sm_card(&f);
    sm_begin(&b, 100);
    sm_state(&b, "rest", NULL, 0u);
    sm_state(&b, "half", &half, 1u);
    sm_state(&b, "low", &low, 1u);
    sm_give(&f, c.card, &b);
    sm_num(&f, c.a, LNV_PROP_OPACITY, 0.9f);
    sm_step(&f, 16);
    LNV_CHECK_EQ_INT((int)lnv_node_value_source(f.ui, c.a, LNV_PROP_OPACITY), LNV_SOURCE_LOCAL);
    sm_jump(&f, c.card, "half");
    sm_step(&f, 16);
    sm_step(&f, 100);
    LNV_CHECK(sm_get(&f, c.a, LNV_PROP_OPACITY) == 0.5f);
    LNV_CHECK_EQ_INT((int)lnv_node_value_source(f.ui, c.a, LNV_PROP_OPACITY), LNV_SOURCE_MACHINE);
    /* a local value is kept until the state has none */
    sm_num(&f, c.a, LNV_PROP_OPACITY, 0.2f);
    sm_step(&f, 16);
    LNV_CHECK(sm_get(&f, c.a, LNV_PROP_OPACITY) == 0.5f && sm_deadline(&f) == INT64_MAX);
    sm_jump(&f, c.card, "rest");
    sm_step(&f, 16);
    sm_step(&f, 50);
    LNV_CHECK_NEAR(sm_get(&f, c.a, LNV_PROP_OPACITY), 0.35f, 0.0001f);
    sm_num(&f, c.a, LNV_PROP_OPACITY, 0.4f); /* what it goes to may change on the way */
    sm_step(&f, 0);
    LNV_CHECK_NEAR(sm_get(&f, c.a, LNV_PROP_OPACITY), 0.55f, 0.0001f);
    sm_step(&f, 50);
    LNV_CHECK(sm_get(&f, c.a, LNV_PROP_OPACITY) == 0.4f);
    LNV_CHECK_EQ_INT((int)lnv_node_value_source(f.ui, c.a, LNV_PROP_OPACITY), LNV_SOURCE_LOCAL);
    /* lnv_node_animate is above it, whatever the state does meanwhile */
    ad.from = lnv_anim_value_f32(1.0f);
    ad.to = lnv_anim_value_f32(0.8f);
    ad.duration_ns = 100 * SM_MS;
    LNV_CHECK_OK(lnv_node_animate(f.ui, c.a, LNV_PROP_OPACITY, &ad, &anim));
    sm_step(&f, 16);
    sm_jump(&f, c.card, "low");
    sm_step(&f, 50);
    LNV_CHECK(sm_get(&f, c.a, LNV_PROP_OPACITY) > 0.8f);
    LNV_CHECK_EQ_INT((int)lnv_node_value_source(f.ui, c.a, LNV_PROP_OPACITY), LNV_SOURCE_ANIMATION);
    sm_step(&f, 60); /* over: from 0.4 it is at 60 of 100 */
    LNV_CHECK_NEAR(sm_get(&f, c.a, LNV_PROP_OPACITY), 0.4f - 0.3f * 0.6f, 0.0001f);
    LNV_CHECK_EQ_INT((int)lnv_node_value_source(f.ui, c.a, LNV_PROP_OPACITY), LNV_SOURCE_MACHINE);
    sm_step(&f, 60);
    LNV_CHECK(sm_get(&f, c.a, LNV_PROP_OPACITY) == 0.1f);
    /* the style of a property that a state has cannot be seen, and moves nothing */
    LNV_CHECK_OK(lnv_node_clear(f.ui, c.a, LNV_PROP_OPACITY));
    memset(s, 0, sizeof(s));
    memset(rules, 0, sizeof(rules));
    s[0].property = s[1].property = "opacity";
    s[0].value = lnv_value_float(1.0f);
    s[1].value = lnv_value_float(0.7f);
    s[0].transition_ns = s[1].transition_ns = 100 * SM_MS;
    s[0].transition_easing = s[1].transition_easing = lnv_easing_preset(LNV_EASE_LINEAR);
    rules[0].widget = rules[1].widget = "Absolute";
    rules[1].states = LNV_STATE_CHECKED;
    rules[0].setters = &s[0];
    rules[1].setters = &s[1];
    rules[0].setter_count = rules[1].setter_count = 1u;
    td.rules = rules;
    td.rule_count = 2u;
    LNV_CHECK_OK(lnv_theme_create(f.ctx, &td, &th));
    LNV_CHECK_OK(lnv_ui_set_theme(f.ui, th));
    lnv_theme_release(th);
    sm_step(&f, 16);
    LNV_CHECK_OK(lnv_node_set_state(f.ui, c.a, LNV_STATE_CHECKED, true));
    sm_step(&f, 16);
    LNV_CHECK(sm_get(&f, c.a, LNV_PROP_OPACITY) == 0.1f && sm_deadline(&f) == INT64_MAX);
    /* a machine takes over from a transition where that is */
    sm_jump(&f, c.card, "rest");
    sm_step(&f, 16);
    sm_step(&f, 200);
    LNV_CHECK(sm_get(&f, c.a, LNV_PROP_OPACITY) == 0.7f);
    LNV_CHECK_OK(lnv_node_set_state(f.ui, c.a, LNV_STATE_CHECKED, false));
    sm_step(&f, 16);
    sm_step(&f, 50);
    LNV_CHECK_NEAR(sm_get(&f, c.a, LNV_PROP_OPACITY), 0.85f, 0.001f);
    sm_jump(&f, c.card, "low");
    sm_step(&f, 0);
    LNV_CHECK_NEAR(sm_get(&f, c.a, LNV_PROP_OPACITY), 0.85f, 0.001f);
    sm_step(&f, 50);
    LNV_CHECK_NEAR(sm_get(&f, c.a, LNV_PROP_OPACITY), 0.475f, 0.001f);
    sm_step(&f, 50);
    /* and a transition from it */
    sm_jump(&f, c.card, "rest");
    sm_step(&f, 16);
    sm_step(&f, 50);
    LNV_CHECK_NEAR(sm_get(&f, c.a, LNV_PROP_OPACITY), 0.55f, 0.001f);
    LNV_CHECK_OK(lnv_node_set_state(f.ui, c.a, LNV_STATE_CHECKED, true));
    sm_step(&f, 0);
    LNV_CHECK_NEAR(sm_get(&f, c.a, LNV_PROP_OPACITY), 0.55f, 0.001f); /* from here to 0.7, and not to 1 any more */
    sm_step(&f, 1);
    LNV_CHECK_NEAR(sm_get(&f, c.a, LNV_PROP_OPACITY), 0.55f, 0.02f);
    sm_step(&f, 98);
    LNV_CHECK(fabsf(sm_get(&f, c.a, LNV_PROP_OPACITY) - 0.7f) < 0.02f);
    sm_step(&f, 20);
    LNV_CHECK(sm_get(&f, c.a, LNV_PROP_OPACITY) == 0.7f && sm_deadline(&f) == INT64_MAX);
    sm_close(&f);
}

static void test_sm_clash(void)
{
    SmFx_ f;
    SmDesc_ b, d;
    SmCard_ c;
    LnvNode late;
    LnvMachineSetter one = sm_sets("a", "opacity", 0.5f), own = sm_sets(NULL, "opacity", 0.25f), two[2], names[2], first[2];
    LnvMachine *m;
    const bool ok = sm_open(&f, false);
    LNV_REQUIRE(ok);
    c = sm_card(&f);
    sm_begin(&b, 0);
    sm_state(&b, "s", &one, 1u);
    sm_give(&f, c.card, &b);
    /* the node itself, and one that is around both */
    sm_begin(&d, 0);
    sm_state(&d, "s", &own, 1u);
    m = sm_make(&f, &d);
    LNV_CHECK_EQ_INT((int)lnv_node_set_machine(f.ui, c.a, m), LNV_ERR_ALREADY_EXISTS);
    LNV_CHECK(strstr(lnv_context_last_error(f.ctx), "'opacity' of 'a' belongs to the state machine of 'card'") != NULL);
    LNV_CHECK(lnv_node_machine_state(f.ui, c.a) == NULL);
    LNV_CHECK_OK(lnv_node_set_machine(f.ui, c.b, m));
    lnv_machine_release(m);
    /* another machine for the same node takes the place of the first */
    LNV_CHECK_OK(lnv_node_set_machine(f.ui, c.card, NULL));
    sm_give(&f, c.card, &b);
    sm_give(&f, c.card, &b);
    sm_step(&f, 16);
    LNV_CHECK(sm_get(&f, c.a, LNV_PROP_OPACITY) == 0.5f && sm_get(&f, c.b, LNV_PROP_OPACITY) == 0.25f);
    /* two names for the same */
    names[0] = one;
    names[1] = sm_sets("card/a", "opacity", 0.75f);
    sm_begin(&d, 0);
    sm_state(&d, "s", names, 2u);
    LNV_CHECK_OK(lnv_node_set_machine(f.ui, c.card, NULL));
    m = sm_make(&f, &d);
    LNV_CHECK_EQ_INT((int)lnv_node_set_machine(f.ui, f.page, m), LNV_ERR_ALREADY_EXISTS);
    lnv_machine_release(m);
    /* what comes later: the first one keeps it, and only this property is left out */
    two[0] = sm_sets("late", "opacity", 0.5f);
    two[1] = sm_sets("late", "translateX", 7.0f);
    sm_begin(&b, 0);
    sm_state(&b, "s", &two[0], 1u);
    sm_begin(&d, 0);
    two[0] = sm_sets("late", "opacity", 0.125f);
    sm_state(&d, "s", two, 2u);
    sm_give(&f, f.page, &d);
    first[0] = sm_sets("late", "opacity", 0.5f);
    first[1] = sm_sets("later", "opacity", 0.75f);
    b.states[0].setters = first;
    b.states[0].setter_count = 2u;
    sm_give(&f, c.card, &b);
    sm_step(&f, 16);
    f.errors = 0u;
    late = sm_add(&f, c.card, LNV_WIDGET_ABSOLUTE, lnv_rect(60.0f, 60.0f, 10.0f, 10.0f));
    LNV_CHECK_OK(lnv_node_set_name(f.ui, f.page, "page"));
    LNV_CHECK_OK(lnv_node_set_name(f.ui, late, "late"));
    sm_step(&f, 16);
    LNV_CHECK(sm_get(&f, late, LNV_PROP_OPACITY) == 0.125f && sm_get(&f, late, LNV_PROP_TRANSLATE_X) == 7.0f);
    LNV_CHECK_EQ_INT((int)f.errors, 1);
    LNV_CHECK(strstr(f.error, "'opacity' of 'late' belongs to the state machine of 'page', so that of 'card'") != NULL);
    LNV_CHECK_OK(lnv_node_set_name(f.ui, late, "late"));
    sm_step(&f, 16);
    LNV_CHECK_EQ_INT((int)f.errors, 1);
    late = sm_add(&f, c.card, LNV_WIDGET_ABSOLUTE, lnv_rect(70.0f, 60.0f, 10.0f, 10.0f));
    LNV_CHECK_OK(lnv_node_set_name(f.ui, late, "later"));
    sm_step(&f, 16);
    LNV_CHECK(sm_get(&f, late, LNV_PROP_OPACITY) == 0.75f);
    LNV_CHECK_EQ_INT((int)f.errors, 1);
    sm_close(&f);
}

/* ==== Nodes that come and go ================================================================= */

/* A node that everybody has seen gets a machine: where it belongs with these inputs is where it is, without a way there. */
static void test_sm_first(void)
{
    const LnvMachineTest open = {"open", LNV_MACHINE_EQ, 1.0f};
    SmFx_ f;
    SmDesc_ b;
    SmCard_ c;
    LnvMachineSetter s = sm_sets("a", "opacity", 0.25f);
    const bool ok = sm_open(&f, false);
    LNV_REQUIRE(ok);
    c = sm_card(&f);
    sm_step(&f, 16);
    sm_step(&f, 16);
    sm_begin(&b, 200);
    sm_input(&b, "open", lnv_value_bool(false));
    sm_state(&b, "closed", NULL, 0u);
    sm_state(&b, "open", &s, 1u);
    sm_go(&b, lnv_machine_when("closed", "open", &open, 1u));
    sm_give(&f, c.card, &b);
    sm_flag(&f, c.card, "open", true);
    sm_step(&f, 16);
    sm_at(&f, c.card, "open", __LINE__);
    LNV_CHECK(sm_get(&f, c.a, LNV_PROP_OPACITY) == 0.25f && sm_deadline(&f) == INT64_MAX);
    sm_close(&f);
}

static void test_sm_later(void)
{
    SmFx_ f;
    SmDesc_ b;
    SmCard_ c;
    LnvNode late, inside;
    LnvMachineSetter on[2];
    int i;
    const bool ok = sm_open(&f, false);
    LNV_REQUIRE(ok);
    c = sm_card(&f);
    on[0] = sm_sets("late", "opacity", 0.5f);
    on[1] = sm_sets("late/inside", "translateX", 30.0f);
    sm_begin(&b, 100);
    sm_state(&b, "off", NULL, 0u);
    sm_state(&b, "on", on, 2u);
    sm_give(&f, c.card, &b);
    sm_step(&f, 16);
    sm_jump(&f, c.card, "on");
    sm_step(&f, 16);
    sm_step(&f, 16);
    LNV_CHECK(sm_deadline(&f) == INT64_MAX);
    for (i = 0; i < 3; ++i) {
        late = sm_add(&f, c.card, LNV_WIDGET_ABSOLUTE, lnv_rect(60.0f, 60.0f, 40.0f, 10.0f));
        inside = sm_add(&f, late, LNV_WIDGET_ABSOLUTE, lnv_rect(0.0f, 0.0f, 5.0f, 5.0f));
        LNV_CHECK_OK(lnv_node_set_name(f.ui, late, "late"));
        LNV_CHECK_OK(lnv_node_set_name(f.ui, inside, "inside"));
        LNV_CHECK(sm_deadline(&f) == 0);
        sm_step(&f, 16); /* it is there at once, as if it had always been */
        LNV_CHECK(sm_get(&f, late, LNV_PROP_OPACITY) == 0.5f && sm_get(&f, inside, LNV_PROP_TRANSLATE_X) == 30.0f);
        LNV_CHECK(sm_deadline(&f) == INT64_MAX);
        if (i == 1) lnv_node_destroy(f.ui, inside); /* only this one, and then the other */
        if (i == 2) {
            sm_jump(&f, c.card, "off"); /* half way */
            sm_step(&f, 16);
            sm_step(&f, 50);
            LNV_CHECK_NEAR(sm_get(&f, late, LNV_PROP_OPACITY), 0.75f, 0.0001f);
        }
        lnv_node_destroy(f.ui, late);
        sm_step(&f, 16);
        LNV_CHECK(sm_deadline(&f) == INT64_MAX);
    }
    sm_close(&f);
}

static LnvNode sm_late(SmFx_ *f, const SmCard_ *c, LnvWidgetClassId cls)
{
    const LnvNode n = sm_add(f, c->card, cls, lnv_rect(60.0f, 60.0f, 40.0f, 10.0f));
    LNV_CHECK_OK(lnv_node_set_name(f->ui, n, "late"));
    return n;
}

static LnvNode sm_doomed;

static void sm_ends(const LnvWidgetSelf *self, LnvPropId prop)
{
    if (prop == LNV_PROP_OPACITY) lnv_node_destroy(self->ui, sm_doomed);
}

/* A target goes while the machine says nothing of it, so that nothing of the machine is on that node, and another one comes. */
static void test_sm_replaced(void)
{
    const LnvMachineTest up = {"up", LNV_MACHINE_EQ, 1.0f};
    int how;
    for (how = 0; how < 6; ++how) {
        SmFx_ f;
        SmDesc_ b;
        SmCard_ c;
        LnvNode late;
        LnvMachineSetter on = sm_sets("late", "opacity", 0.5f), old = sm_sets("killer", "opacity", 0.25f);
        const bool ok = sm_open(&f, false);
        LNV_REQUIRE(ok);
        c = sm_card(&f);
        late = sm_late(&f, &c, LNV_WIDGET_ABSOLUTE);
        if (how == 5) { /* the machine before this one lets go of a widget that ends the target then, which has been found already */
            LnvWidgetCallbacks cb = lnv_widget_callbacks_init();
            LnvWidgetClassDesc d = lnv_widget_class_desc_default();
            LnvWidgetClassId cls = 0u;
            cb.property_changed = sm_ends;
            d.name = "SmKiller";
            d.callbacks = &cb;
            LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, &cls));
            LNV_CHECK_OK(lnv_node_set_name(f.ui, sm_add(&f, c.card, cls, lnv_rect(0.0f, 0.0f, 5.0f, 5.0f)), "killer"));
            sm_doomed.id = 0u;
            sm_begin(&b, 0);
            sm_state(&b, "s", &old, 1u);
            sm_give(&f, c.card, &b);
            sm_step(&f, 16);
            sm_doomed = late;
        }
        sm_begin(&b, 0);
        sm_input(&b, "up", lnv_value_bool(false));
        sm_state(&b, "off", NULL, 0u);
        sm_state(&b, "on", &on, 1u);
        sm_go(&b, lnv_machine_when("off", "on", &up, 1u));
        sm_give(&f, c.card, &b);
        LNV_CHECK(lnv_node_is_valid(f.ui, late) == (how != 5));
        sm_step(&f, 16);
        if (how == 1 || how == 3) {
            sm_jump(&f, c.card, "on");
            sm_step(&f, 16);
            LNV_CHECK(sm_get(&f, late, LNV_PROP_OPACITY) == 0.5f);
        }
        if (how == 1) {
            sm_jump(&f, c.card, "off");
            sm_step(&f, 16);
            LNV_CHECK(sm_get(&f, late, LNV_PROP_OPACITY) == 1.0f);
        }
        if (how != 5) lnv_node_destroy(f.ui, late);
        if (how < 2) { /* 2, 3 and 4: another one in the same frame */
            sm_step(&f, 16);
            LNV_CHECK(sm_deadline(&f) == INT64_MAX);
        }
        late = sm_late(&f, &c, LNV_WIDGET_ABSOLUTE);
        LNV_CHECK(sm_deadline(&f) == 0);
        if (how == 4) {
            sm_flag(&f, c.card, "up", true);
            LNV_CHECK_OK(lnv_node_machine_settle(f.ui, c.card));
        } else {
            sm_step(&f, 16);
            LNV_CHECK(sm_get(&f, late, LNV_PROP_OPACITY) == (how == 3 ? 0.5f : 1.0f));
            sm_jump(&f, c.card, "on");
            sm_step(&f, 16);
        }
        LNV_CHECK(sm_get(&f, late, LNV_PROP_OPACITY) == 0.5f);
        sm_step(&f, 16);
        LNV_CHECK(sm_deadline(&f) == INT64_MAX && f.errors == 0u);
        sm_close(&f);
    }
}

static LnvValue sm_prop(const SmFx_ *f, LnvNode n, LnvPropId id)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    LNV_CHECK_OK(lnv_node_get(f->ui, n, id, &v));
    return v;
}

static LnvNode sm_there; /* what a layout finds */

static LnvNode sm_find(void *user, const char *target)
{
    LNV_UNUSED(user);
    LNV_UNUSED(target);
    return sm_there;
}

/* What the machine says of a node that is not there is right when the node comes, or it is not said at all. */
static void test_sm_absent(void)
{
    static const char *const KINDS[] = {"one", "two"};
    SmFx_ f;
    SmDesc_ b;
    SmCard_ c;
    LnvNode late;
    LnvMachine *m;
    LnvMachineSetter s[2];
    LnvValue v = lnv_value_enum(999u);
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId cls = 0u;
    LnvPropertyDesc p;
    LnvPropId id = 0u;
    LnvUiMachineGiven_ g;
    const LnvUiMachineBridge_ *br;
    const bool ok = sm_open(&f, false);
    LNV_REQUIRE(ok);
    c = sm_card(&f);
    /* an input: the mistake is one at once, as it is with the node there */
    s[0] = sm_follows("late", "hAlign", "h");
    sm_begin(&b, 0);
    sm_input(&b, "h", v);
    sm_state(&b, "s", s, 1u);
    m = sm_make(&f, &b);
    LNV_CHECK_EQ_INT((int)lnv_node_set_machine(f.ui, c.card, m), LNV_ERR_INVALID_ARGUMENT);
    lnv_machine_release(m);
    b.in[0].initial = lnv_value_enum(1u);
    sm_give(&f, c.card, &b);
    sm_step(&f, 16);
    LNV_CHECK_EQ_INT((int)lnv_node_machine_set(f.ui, c.card, "h", &v), LNV_ERR_INVALID_ARGUMENT);
    v = lnv_value_enum(2u);
    LNV_CHECK_OK(lnv_node_machine_set(f.ui, c.card, "h", &v));
    late = sm_late(&f, &c, LNV_WIDGET_ABSOLUTE);
    sm_step(&f, 16);
    LNV_CHECK(sm_prop(&f, late, LNV_PROP_H_ALIGN).u.bits == 2u);
    lnv_node_destroy(f.ui, late);

    /* a node that cannot have it, and then one that can */
    s[0] = sm_sets("late", "gap", 7.0f);
    s[1] = sm_sets("late", "opacity", 0.5f);
    sm_begin(&b, 0);
    sm_state(&b, "s", s, 2u);
    sm_give(&f, c.card, &b);
    sm_step(&f, 16);
    f.errors = 0u;
    late = sm_late(&f, &c, LNV_WIDGET_ABSOLUTE);
    sm_step(&f, 16);
    LNV_CHECK(sm_get(&f, late, LNV_PROP_OPACITY) == 0.5f);
    LNV_CHECK_EQ_INT((int)f.errors, 1);
    LNV_CHECK_OK(lnv_node_set_name(f.ui, late, "late")); /* that one has been asked */
    sm_step(&f, 16);
    LNV_CHECK_EQ_INT((int)f.errors, 1);
    LNV_CHECK(sm_deadline(&f) == INT64_MAX);
    lnv_node_destroy(f.ui, late);
    late = sm_late(&f, &c, LNV_WIDGET_COLUMN);
    sm_step(&f, 16);
    LNV_CHECK(sm_get(&f, late, LNV_PROP_GAP) == 7.0f && sm_get(&f, late, LNV_PROP_OPACITY) == 0.5f);
    LNV_CHECK_EQ_INT((int)f.errors, 1);
    lnv_node_destroy(f.ui, late);

    /* a property that nobody knew of when the input got its value */
    s[0] = sm_follows("late", "smKind", "k");
    sm_begin(&b, 0);
    sm_input(&b, "k", lnv_value_enum(0u));
    sm_state(&b, "s", s, 1u);
    sm_give(&f, c.card, &b);
    v = lnv_value_enum(5u);
    LNV_CHECK_OK(lnv_node_machine_set(f.ui, c.card, "k", &v));
    memset(&p, 0, sizeof(p));
    p.name = "smKind";
    p.type = LNV_VALUE_ENUM;
    p.value_names = KINDS;
    p.value_name_count = 2u;
    d.name = "SmLate";
    d.properties = &p;
    d.property_count = 1u;
    LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, &cls));
    LNV_CHECK_OK(lnv_ui_find_property(f.ui, "smKind", &id));
    f.errors = 0u;
    late = sm_late(&f, &c, cls);
    sm_step(&f, 16);
    LNV_CHECK(sm_prop(&f, late, id).u.bits == 0u);
    LNV_CHECK_EQ_INT((int)f.errors, 1);
    v = lnv_value_enum(1u);
    LNV_CHECK_OK(lnv_node_machine_set(f.ui, c.card, "k", &v));
    lnv_node_destroy(f.ui, late);
    late = sm_late(&f, &c, cls);
    sm_step(&f, 16);
    LNV_CHECK(sm_prop(&f, late, id).u.bits == 1u);
    LNV_CHECK_EQ_INT((int)f.errors, 1);
    lnv_node_destroy(f.ui, late);

    /* what a layout could say, if its file has been changed: an input of one type, a property of another */
    br = lnv_ui_machine_bridge_(f.ui);
    LNV_REQUIRE(br != NULL);
    s[0] = sm_follows("late", "background", "h");
    s[1] = sm_follows("late", "width", "h");
    sm_begin(&b, 0);
    sm_input(&b, "h", sm_len(4.0f));
    sm_state(&b, "s", s, 2u);
    memset(&g, 0, sizeof(g));
    sm_there.id = 0u;
    g.find = sm_find;
    g.empty = 1u;
    m = sm_make(&f, &b);
    LNV_CHECK_EQ_INT((int)br->set(f.ui, c.card, m, &g), LNV_ERR_INVALID_ARGUMENT);
    g.late = true;
    LNV_CHECK_OK(br->set(f.ui, c.card, m, &g));
    lnv_machine_release(m);
    v = sm_len(12.0f);
    LNV_CHECK_OK(br->input(f.ui, c.card, 0u, &v)); /* for the other property it is one */
    f.errors = 0u;
    sm_there = sm_late(&f, &c, LNV_WIDGET_ABSOLUTE);
    sm_step(&f, 16);
    v = sm_prop(&f, sm_there, LNV_PROP_BACKGROUND);
    LNV_CHECK_EQ_INT((int)v.type, LNV_VALUE_BRUSH);
    LNV_CHECK(sm_prop(&f, sm_there, LNV_PROP_WIDTH).u.length.value == 12.0f);
    LNV_CHECK_EQ_INT((int)f.errors, 1);
    sm_close(&f);
}

typedef struct SmAct_ {
    SmFx_ *f;
    SmCard_ c;
    LnvMachine *other;
    int what, calls;
} SmAct_;

static void sm_act(LnvUi *ui, LnvUiEvent *e, void *user)
{
    SmAct_ *a = (SmAct_ *)user;
    LNV_UNUSED(e);
    a->calls++;
    switch (a->what) {
    case 0: lnv_node_destroy(ui, a->c.card); break;
    case 1: lnv_node_destroy(ui, a->c.a); break;
    case 2: LNV_CHECK_OK(lnv_node_set_machine(ui, a->c.card, a->other)); break;
    case 3: LNV_CHECK_OK(lnv_node_set_machine(ui, a->c.card, NULL)); break;
    case 4:
        if (lnv_node_machine_state(ui, a->c.card) != NULL) LNV_CHECK_OK(lnv_node_machine_settle(ui, a->c.card));
        break;
    case 5:
        LNV_CHECK_OK(lnv_node_set_machine(ui, a->c.b, a->other));
        lnv_node_destroy(ui, a->c.card);
        break;
    default: LNV_CHECK_OK(lnv_node_machine_go(ui, a->c.card, "off")); break;
    }
}

/* Whatever a handler does, when a state changes or a property does. */
static void test_sm_life(void)
{
    int what, from;
    for (from = 0; from < 3; ++from) {
        for (what = 0; what < 7; ++what) {
            SmFx_ f;
            SmDesc_ b, d;
            SmAct_ act;
            LnvMachineSetter on[4], mine;
            LnvKeyframe k[2];
            LnvMachineTrack t;
            const bool ok = sm_open(&f, false);
            LNV_REQUIRE(ok);
            memset(&act, 0, sizeof(act));
            act.f = &f;
            act.c = sm_card(&f);
            act.what = what;
            on[0] = sm_sets("b", "opacity", 0.5f);
            on[1] = sm_sets("a", "opacity", 0.5f);
            on[2] = sm_sets("a", "translateX", 5.0f);
            on[3] = sm_sets("b", "translateX", 5.0f);
            k[0] = sm_key(0.0f, 1.0f);
            k[1] = sm_key(1.0f, 2.0f);
            t = sm_track("b", "scale", k, 2u, 40, 0u);
            sm_begin(&b, 40);
            sm_state(&b, "off", NULL, 0u);
            sm_state(&b, "on", on, 4u);
            b.states[1].tracks = &t;
            b.states[1].track_count = 1u;
            sm_give(&f, act.c.card, &b);
            mine = sm_sets(NULL, "rotate", 20.0f);
            sm_begin(&d, 40);
            sm_state(&d, "off", &mine, 1u);
            act.other = sm_make(&f, &d);
            sm_step(&f, 16);
            if (from == 0) LNV_CHECK_OK(lnv_node_on(f.ui, act.c.card, LNV_UI_EVENT_MACHINE_CHANGED, 0u, sm_act, &act, NULL));
            else LNV_CHECK_OK(lnv_node_on(f.ui, from == 1 ? act.c.a : act.c.b, LNV_UI_EVENT_PROPERTY_CHANGED, 0u, sm_act, &act, NULL));
            sm_jump(&f, act.c.card, "on");
            sm_step(&f, 10);
            sm_step(&f, 10);
            sm_step(&f, 10);
            LNV_CHECK(act.calls > 0);
            sm_step(&f, 100);
            sm_step(&f, 100);
            sm_step(&f, 100);
            if (what == 0 || what == 5) LNV_CHECK(!lnv_node_is_valid(f.ui, act.c.card));
            else if (what == 1) LNV_CHECK(!lnv_node_is_valid(f.ui, act.c.a) && sm_get(&f, act.c.b, LNV_PROP_OPACITY) == 0.5f);
            else if (what == 2) LNV_CHECK(sm_get(&f, act.c.a, LNV_PROP_OPACITY) == 1.0f && sm_get(&f, act.c.card, LNV_PROP_ROTATE) == 20.0f);
            else if (what == 3) LNV_CHECK(sm_get(&f, act.c.b, LNV_PROP_OPACITY) == 1.0f && lnv_node_machine_state(f.ui, act.c.card) == NULL);
            else if (what == 4) LNV_CHECK(sm_get(&f, act.c.a, LNV_PROP_OPACITY) == 0.5f && sm_get(&f, act.c.b, LNV_PROP_TRANSLATE_X) == 5.0f);
            else SM_AT(&f, act.c.card, "off");
            lnv_machine_release(act.other);
            sm_close(&f);
        }
    }
}

/* What leaves with an exit motion looks as it did, and what is moved elsewhere has its own values again. */
static void test_sm_leaving(void)
{
    SmFx_ f;
    SmDesc_ b;
    SmCard_ c;
    LnvMachineSetter on[2];
    const LnvValue fade = lnv_value_flags(1u);
    LnvNode other;
    const bool ok = sm_open(&f, false);
    LNV_REQUIRE(ok);
    LNV_CHECK_OK(lnv_ui_enable_motion(f.ui));
    c = sm_card(&f);
    other = sm_add(&f, f.page, LNV_WIDGET_ABSOLUTE, lnv_rect(0.0f, 0.0f, 10.0f, 10.0f));
    on[0] = sm_sets("a", "opacity", 0.5f);
    on[1] = sm_sets("b", "opacity", 0.5f);
    sm_begin(&b, 100);
    sm_state(&b, "on", on, 2u);
    sm_give(&f, c.card, &b);
    sm_set(&f, c.card, LNV_PROP_EXIT_MOTION, fade);
    sm_step(&f, 16);
    LNV_CHECK_OK(lnv_node_append(f.ui, other, c.b)); /* not below the card any more, but the machine has not lost it */
    sm_step(&f, 16);
    LNV_CHECK(sm_get(&f, c.b, LNV_PROP_OPACITY) == 0.5f);
    lnv_node_destroy(f.ui, c.card);
    sm_step(&f, 16);
    sm_step(&f, 16);
    LNV_CHECK(sm_get(&f, c.b, LNV_PROP_OPACITY) == 1.0f);
    sm_step(&f, 2000);
    sm_step(&f, 16);
    LNV_CHECK(sm_deadline(&f) == INT64_MAX);
    sm_close(&f);
}

/* ==== What nobody sees, and less motion ====================================================== */

static void test_sm_hidden(void)
{
    SmFx_ f;
    SmDesc_ b;
    SmSeen_ seen;
    SmCard_ c;
    LnvMachineSetter on = sm_sets("a", "translateX", 50.0f);
    LnvKeyframe k[2];
    LnvMachineTrack t;
    float was;
    const bool ok = sm_open(&f, false);
    LNV_REQUIRE(ok);
    c = sm_card(&f);
    k[0] = sm_key(0.0f, 0.0f);
    k[1] = sm_key(1.0f, 360.0f);
    t = sm_track("b", "rotate", k, 2u, 360, LNV_ANIM_REPEAT_INFINITE);
    sm_begin(&b, 100);
    sm_state(&b, "off", NULL, 0u);
    sm_state(&b, "on", &on, 1u);
    b.states[1].tracks = &t;
    b.states[1].track_count = 1u;
    sm_give(&f, c.card, &b);
    sm_watch(&f, c.card, &seen);
    /* there from the beginning: nothing moves when the page opens */
    sm_jump(&f, c.card, "on");
    sm_step(&f, 16);
    LNV_CHECK(sm_get(&f, c.a, LNV_PROP_TRANSLATE_X) == 50.0f);
    SM_SAID(&seen, "off>on ");
    sm_step(&f, 90);
    LNV_CHECK_NEAR(sm_get(&f, c.b, LNV_PROP_ROTATE), 90.0f, 0.01f);
    /* hidden: the state goes on, what moves is there at once, and what turns stands still */
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, c.card, LNV_PROP_VISIBILITY, 2u));
    sm_step(&f, 10);
    sm_step(&f, 10);
    was = sm_get(&f, c.b, LNV_PROP_ROTATE);
    LNV_CHECK(sm_deadline(&f) == INT64_MAX);
    sm_step(&f, 5000);
    LNV_CHECK(sm_get(&f, c.b, LNV_PROP_ROTATE) == was);
    sm_jump(&f, c.card, "off");
    sm_step(&f, 10);
    LNV_CHECK(sm_get(&f, c.a, LNV_PROP_TRANSLATE_X) == 0.0f && sm_get(&f, c.b, LNV_PROP_ROTATE) == 0.0f);
    SM_SAID(&seen, "on>off ");
    sm_jump(&f, c.card, "on");
    sm_step(&f, 10);
    LNV_CHECK(sm_get(&f, c.a, LNV_PROP_TRANSLATE_X) == 50.0f && sm_deadline(&f) == INT64_MAX);
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, c.card, LNV_PROP_VISIBILITY, 0u));
    sm_step(&f, 10);
    LNV_CHECK(sm_deadline(&f) == 0);
    was = sm_get(&f, c.b, LNV_PROP_ROTATE);
    sm_step(&f, 30);
    LNV_CHECK_NEAR(sm_get(&f, c.b, LNV_PROP_ROTATE), was + 30.0f, 0.01f);
    sm_close(&f);
}

static void test_sm_less(void)
{
    SmFx_ f;
    SmDesc_ b;
    SmSeen_ seen;
    SmCard_ c;
    LnvMachineSetter on[4];
    LnvKeyframe k[2];
    LnvMachineTrack t[2];
    LnvMachinePropertyTiming late;
    LnvValue v;
    const bool ok = sm_open(&f, false);
    LNV_REQUIRE(ok);
    c = sm_card(&f);
    on[0] = sm_sets("a", "opacity", 0.0f);
    on[1] = sm_sets("a", "translateX", 50.0f);
    on[2] = sm_sets("b", "opacity", 0.0f);
    on[3] = sm_sets("b", "background", 0.0f);
    on[3].value = lnv_value_brush(lnv_paint_solid(lnv_color8(0u, 0u, 0u, 255u)));
    k[0] = sm_key(0.0f, 1.0f);
    k[1] = sm_key(1.0f, 3.0f);
    t[0] = sm_track("a", "scale", k, 2u, 300, LNV_ANIM_REPEAT_INFINITE);
    t[1] = sm_track("b", "scale", k, 2u, 300, 0u);
    late.target = "b";
    late.property = "opacity";
    late.timing = lnv_machine_timing(100 * SM_MS, LNV_EASE_LINEAR);
    late.timing.delay_ns = 100 * SM_MS;
    sm_begin(&b, 600);
    b.d.property_timings = &late;
    b.d.property_timing_count = 1u;
    sm_state(&b, "off", NULL, 0u);
    sm_state(&b, "on", on, 4u);
    b.states[1].tracks = t;
    b.states[1].track_count = 2u;
    sm_state(&b, "end", NULL, 0u);
    sm_go(&b, lnv_machine_after("end", "off", LNV_MACHINE_AFTER_TRACKS));
    sm_state(&b, "shake", NULL, 0u);
    b.states[3].tracks = &t[1];
    b.states[3].track_count = 1u;
    sm_go(&b, lnv_machine_after("shake", "off", LNV_MACHINE_AFTER_TRACKS));
    sm_ground(&f, c.b, lnv_color8(255u, 255u, 255u, 255u));
    sm_give(&f, c.card, &b);
    sm_watch(&f, c.card, &seen);
    sm_step(&f, 16);
    /* it begins on the way */
    sm_jump(&f, c.card, "on");
    sm_step(&f, 16);
    sm_step(&f, 60);
    LNV_CHECK_NEAR(sm_get(&f, c.a, LNV_PROP_TRANSLATE_X), 5.0f, 0.01f);
    LNV_CHECK_NEAR(sm_get(&f, c.a, LNV_PROP_SCALE), 1.4f, 0.01f);
    lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(f.ui), true);
    sm_step(&f, 10);
    LNV_CHECK(sm_get(&f, c.a, LNV_PROP_TRANSLATE_X) == 50.0f && sm_get(&f, c.a, LNV_PROP_SCALE) == 1.0f && sm_get(&f, c.b, LNV_PROP_SCALE) == 1.0f);
    sm_step(&f, 1000);
    LNV_CHECK(sm_deadline(&f) == INT64_MAX);
    /* colors and opacity: 150 ms at the most, and after their delay */
    sm_jump(&f, c.card, "off");
    sm_step(&f, 16);
    LNV_CHECK(sm_get(&f, c.a, LNV_PROP_TRANSLATE_X) == 0.0f && sm_get(&f, c.a, LNV_PROP_OPACITY) == 0.0f);
    sm_step(&f, 75);
    LNV_CHECK_NEAR(sm_get(&f, c.a, LNV_PROP_OPACITY), 0.5f, 0.001f);
    LNV_CHECK_OK(lnv_node_get(f.ui, c.b, LNV_PROP_BACKGROUND, &v));
    LNV_CHECK(v.type == LNV_VALUE_BRUSH && v.u.brush.color.r > 60u && v.u.brush.color.r < 200u);
    LNV_CHECK(sm_get(&f, c.b, LNV_PROP_OPACITY) == 0.0f);
    sm_step(&f, 75);
    LNV_CHECK(sm_get(&f, c.a, LNV_PROP_OPACITY) == 1.0f);
    LNV_CHECK_NEAR(sm_get(&f, c.b, LNV_PROP_OPACITY), 0.5f, 0.001f);
    sm_step(&f, 50);
    LNV_CHECK(sm_get(&f, c.b, LNV_PROP_OPACITY) == 1.0f && sm_deadline(&f) == INT64_MAX);
    /* the tracks of a state are over as soon as it is there */
    seen.len = 0u;
    seen.text[0] = '\0';
    sm_jump(&f, c.card, "end");
    sm_step(&f, 16);
    SM_SAID(&seen, "off>end end>off ");
    sm_jump(&f, c.card, "shake");
    sm_step(&f, 16);
    SM_SAID(&seen, "off>shake shake>off ");
    /* and with motion again what turns begins to turn */
    sm_jump(&f, c.card, "on");
    sm_step(&f, 16);
    sm_step(&f, 1000);
    lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(f.ui), false);
    sm_step(&f, 16);
    sm_step(&f, 150);
    LNV_CHECK_NEAR(sm_get(&f, c.a, LNV_PROP_SCALE), 2.0f, 0.01f);
    sm_close(&f);
}

/* A track that says "still at work" plays with reduced motion too, and only that one. */
static void test_sm_essential(void)
{
    SmFx_ f;
    SmDesc_ b;
    SmSeen_ seen;
    SmCard_ c;
    LnvAnimDriver *driver;
    LnvMachineSetter idle = sm_sets("a", "rotate", 40.0f);
    LnvKeyframe turn[2], move[2];
    LnvMachineTrack busy[2], shake[2];
    const bool ok = sm_open(&f, false);
    LNV_REQUIRE(ok);
    c = sm_card(&f);
    driver = lnv_ui_anim_driver(f.ui);
    turn[0] = sm_key(0.0f, 0.0f);
    turn[1] = sm_key(1.0f, 100.0f);
    move[0] = sm_key(0.0f, 10.0f);
    move[1] = sm_key(1.0f, 20.0f);
    busy[0] = sm_track("a", "rotate", turn, 2u, 100, LNV_ANIM_REPEAT_INFINITE);
    busy[0].essential = true;
    busy[1] = sm_track("b", "rotate", turn, 2u, 100, LNV_ANIM_REPEAT_INFINITE);
    shake[0] = sm_track("a", "translateX", move, 2u, 60, 0u);
    shake[0].essential = true;
    shake[1] = sm_track("b", "translateX", move, 2u, 200, 0u);
    sm_begin(&b, 0);
    sm_state(&b, "idle", &idle, 1u);
    sm_state(&b, "busy", NULL, 0u);
    b.states[1].tracks = busy;
    b.states[1].track_count = 2u;
    sm_state(&b, "shake", NULL, 0u);
    b.states[2].tracks = shake;
    b.states[2].track_count = 2u;
    sm_state(&b, "done", NULL, 0u);
    sm_go(&b, lnv_machine_after("shake", "done", LNV_MACHINE_AFTER_TRACKS));
    b.d.timing = lnv_machine_timing(400 * SM_MS, LNV_EASE_LINEAR);
    sm_give(&f, c.card, &b);
    lnv_anim_driver_set_reduced_motion(driver, true);
    sm_step(&f, 16);
    sm_step(&f, 16);
    sm_jump(&f, c.card, "busy");
    sm_step(&f, 16);
    LNV_CHECK(sm_get(&f, c.a, LNV_PROP_ROTATE) == 0.0f); /* no way from 40 to there: that would be a motion of its own */
    sm_step(&f, 25);
    LNV_CHECK_NEAR(sm_get(&f, c.a, LNV_PROP_ROTATE), 25.0f, 0.01f);
    LNV_CHECK(sm_get(&f, c.b, LNV_PROP_ROTATE) == 0.0f && sm_deadline(&f) == 0);
    sm_step(&f, 125);
    LNV_CHECK_NEAR(sm_get(&f, c.a, LNV_PROP_ROTATE), 50.0f, 0.01f);
    /* both directions while it plays: this one goes on, the other one begins, and stops */
    lnv_anim_driver_set_reduced_motion(driver, false);
    sm_step(&f, 10);
    LNV_CHECK_NEAR(sm_get(&f, c.a, LNV_PROP_ROTATE), 60.0f, 0.01f);
    sm_step(&f, 20);
    LNV_CHECK_NEAR(sm_get(&f, c.a, LNV_PROP_ROTATE), 80.0f, 0.01f);
    LNV_CHECK_NEAR(sm_get(&f, c.b, LNV_PROP_ROTATE), 20.0f, 0.01f);
    lnv_anim_driver_set_reduced_motion(driver, true);
    sm_step(&f, 10);
    LNV_CHECK_NEAR(sm_get(&f, c.a, LNV_PROP_ROTATE), 90.0f, 0.01f);
    sm_watch(&f, c.card, &seen);
    LNV_CHECK(sm_get(&f, c.b, LNV_PROP_ROTATE) == 0.0f);
    sm_jump(&f, c.card, "idle");
    sm_step(&f, 16);
    LNV_CHECK(sm_get(&f, c.a, LNV_PROP_ROTATE) == 40.0f && sm_deadline(&f) == INT64_MAX);
    /* "when the tracks are over": those that play */
    sm_jump(&f, c.card, "shake");
    sm_step(&f, 16);
    sm_step(&f, 30);
    LNV_CHECK_NEAR(sm_get(&f, c.a, LNV_PROP_TRANSLATE_X), 15.0f, 0.01f);
    LNV_CHECK(sm_get(&f, c.b, LNV_PROP_TRANSLATE_X) == 0.0f);
    SM_SAID(&seen, "busy>idle idle>shake ");
    sm_step(&f, 29);
    SM_SAID(&seen, "");
    sm_step(&f, 1);
    SM_SAID(&seen, "shake>done ");
    LNV_CHECK(sm_get(&f, c.a, LNV_PROP_TRANSLATE_X) == 0.0f);
    /* half way: with less motion the long one does not count any more, and without it does */
    sm_jump(&f, c.card, "shake");
    lnv_anim_driver_set_reduced_motion(driver, false);
    sm_step(&f, 16);
    sm_step(&f, 100);
    SM_SAID(&seen, "done>shake ");
    lnv_anim_driver_set_reduced_motion(driver, true);
    sm_step(&f, 1);
    SM_SAID(&seen, "shake>done ");
    sm_jump(&f, c.card, "shake");
    sm_step(&f, 16);
    sm_step(&f, 30);
    lnv_anim_driver_set_reduced_motion(driver, false);
    sm_step(&f, 100);
    SM_SAID(&seen, "done>shake ");
    sm_step(&f, 70);
    SM_SAID(&seen, "shake>done ");
    sm_step(&f, 500);
    LNV_CHECK(sm_deadline(&f) == INT64_MAX);
    sm_close(&f);
}

static void test_sm_settle(void)
{
    SmFx_ f;
    SmDesc_ b;
    SmSeen_ seen;
    SmCard_ c;
    LnvMachineTest x = {"x", LNV_MACHINE_EQ, 1.0f}, no = {"x", LNV_MACHINE_EQ, 0.0f};
    LnvMachineSetter on = sm_sets("a", "translateX", 50.0f);
    const bool ok = sm_open(&f, false);
    LNV_REQUIRE(ok);
    c = sm_card(&f);
    sm_begin(&b, 100);
    sm_state(&b, "off", NULL, 0u);
    sm_state(&b, "on", &on, 1u);
    sm_input(&b, "x", lnv_value_bool(false));
    sm_go(&b, lnv_machine_when("off", "on", &x, 1u));
    sm_go(&b, lnv_machine_when("on", "off", &no, 1u));
    sm_give(&f, c.card, &b);
    sm_watch(&f, c.card, &seen);
    sm_step(&f, 16);
    sm_flag(&f, c.card, "x", true);
    LNV_CHECK_OK(lnv_node_machine_settle(f.ui, c.card));
    SM_AT(&f, c.card, "on"); /* now, without an update */
    LNV_CHECK(sm_get(&f, c.a, LNV_PROP_TRANSLATE_X) == 50.0f);
    SM_SAID(&seen, "");
    LNV_CHECK(sm_deadline(&f) == 0);
    sm_step(&f, 16);
    SM_SAID(&seen, "off>on ");
    LNV_CHECK(sm_deadline(&f) == INT64_MAX);
    /* on the way */
    sm_flag(&f, c.card, "x", false);
    sm_step(&f, 16);
    sm_step(&f, 50);
    LNV_CHECK_NEAR(sm_get(&f, c.a, LNV_PROP_TRANSLATE_X), 25.0f, 0.01f);
    LNV_CHECK_OK(lnv_node_machine_settle(f.ui, c.card));
    LNV_CHECK(sm_get(&f, c.a, LNV_PROP_TRANSLATE_X) == 0.0f);
    /* and everything at once */
    sm_flag(&f, c.card, "x", true);
    sm_step(&f, 16);
    sm_step(&f, 50);
    lnv_ui_finish_motion(f.ui);
    LNV_CHECK(sm_get(&f, c.a, LNV_PROP_TRANSLATE_X) == 50.0f);
    sm_step(&f, 16);
    LNV_CHECK(sm_deadline(&f) == INT64_MAX);
    sm_close(&f);
}

static LnvValue sm_radii(float r)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_CORNER_RADII;
    v.u.radii = lnv_corner_radii(r);
    return v;
}

/* ==== Values ================================================================================= */

static void test_sm_kinds(void)
{
    SmFx_ f;
    SmDesc_ b;
    SmCard_ c;
    LnvMachineSetter on[8], off[1];
    const LnvUiShadow shadow = {{0.0f, 10.0f}, 20.0f, 0.0f, {0u, 0u, 0u, 200u}, 0u};
    LnvValue v;
    const bool ok = sm_open(&f, false);
    LNV_REQUIRE(ok);
    c = sm_card(&f);
    sm_ground(&f, c.a, lnv_color8(255u, 0u, 0u, 255u));
    on[0] = sm_sets("a", "width", 0.0f);
    on[0].value = lnv_value_length(lnv_length_dp(60.0f));
    on[1] = sm_sets("a", "background", 0.0f);
    on[1].value = lnv_value_brush(lnv_paint_solid(lnv_color8(0u, 0u, 255u, 255u)));
    on[2] = sm_sets("a", "boxShadow", 0.0f);
    on[2].value = lnv_value_shadows(&shadow, 1u);
    on[3] = sm_sets("a", "cornerRadius", 0.0f);
    on[3].value = sm_radii(8.0f);
    on[4] = sm_sets("b", "width", 0.0f);
    on[4].value = lnv_value_length(lnv_length(50.0f, LNV_UNIT_PERCENT)); /* nothing between 30 and half of it */
    on[5] = sm_sets("b", "visibility", 0.0f);
    on[5].value = lnv_value_enum(2u);
    on[6] = sm_sets("b", "opacity", 0.0f);
    on[7] = sm_sets("card", "motionId", 0.0f);
    on[7].target = NULL;
    on[7].value = lnv_value_string("hello", 5u);
    off[0] = sm_sets("b", "opacity", 1.0f);
    sm_begin(&b, 100);
    sm_state(&b, "off", off, 1u);
    sm_state(&b, "on", on, 7u);
    sm_give(&f, c.card, &b);
    sm_step(&f, 16);
    sm_jump(&f, c.card, "on");
    sm_step(&f, 16);
    sm_step(&f, 50);
    LNV_CHECK_OK(lnv_node_get(f.ui, c.a, LNV_PROP_WIDTH, &v));
    LNV_CHECK_NEAR(v.u.length.value, 45.0f, 0.01f);
    LNV_CHECK_OK(lnv_node_get(f.ui, c.a, LNV_PROP_BACKGROUND, &v));
    LNV_CHECK(v.u.brush.color.r > 60u && v.u.brush.color.r < 220u && v.u.brush.color.b > 60u);
    LNV_CHECK_OK(lnv_node_get(f.ui, c.a, LNV_PROP_BOX_SHADOW, &v));
    LNV_REQUIRE(v.type == LNV_VALUE_SHADOWS && v.u.shadows.count == 1u);
    LNV_CHECK(v.u.shadows.items[0].color.a > 80u && v.u.shadows.items[0].color.a < 120u); /* what is not there has no color */
    LNV_CHECK_OK(lnv_node_get(f.ui, c.a, LNV_PROP_CORNER_RADIUS, &v));
    LNV_CHECK_NEAR(v.u.radii.top_left, 4.0f, 0.01f);
    LNV_CHECK_OK(lnv_node_get(f.ui, c.b, LNV_PROP_WIDTH, &v));
    LNV_CHECK(v.u.length.unit == LNV_UNIT_PERCENT && v.u.length.value == 50.0f);
    /* what disappears waits for the rest of it */
    LNV_CHECK_OK(lnv_node_get(f.ui, c.b, LNV_PROP_VISIBILITY, &v));
    LNV_CHECK(v.u.bits == 0u);
    sm_step(&f, 50);
    LNV_CHECK_OK(lnv_node_get(f.ui, c.b, LNV_PROP_VISIBILITY, &v));
    LNV_CHECK(v.u.bits == 2u && sm_get(&f, c.b, LNV_PROP_OPACITY) == 0.0f);
    LNV_CHECK_OK(lnv_node_get(f.ui, c.a, LNV_PROP_BOX_SHADOW, &v));
    LNV_CHECK(v.u.shadows.count == 1u && v.u.shadows.items[0].blur == 20.0f);
    LNV_CHECK(sm_deadline(&f) == INT64_MAX);
    /* and what appears is there from the beginning */
    sm_jump(&f, c.card, "off");
    sm_step(&f, 16);
    LNV_CHECK_OK(lnv_node_get(f.ui, c.b, LNV_PROP_VISIBILITY, &v));
    LNV_CHECK(v.u.bits == 0u);
    sm_step(&f, 50);
    LNV_CHECK_NEAR(sm_get(&f, c.b, LNV_PROP_OPACITY), 0.5f, 0.01f);
    sm_step(&f, 50);
    LNV_CHECK(sm_get(&f, c.b, LNV_PROP_OPACITY) == 1.0f);
    LNV_CHECK_OK(lnv_node_get(f.ui, c.a, LNV_PROP_BOX_SHADOW, &v));
    LNV_CHECK(v.type != LNV_VALUE_SHADOWS || v.u.shadows.count == 0u);
    LNV_CHECK(sm_deadline(&f) == INT64_MAX);
    /* a text of its own, and a spring stays in the range of what cannot be less than nothing */
    sm_begin(&b, 0);
    b.d.timing.use_spring = true;
    b.d.timing.spring = lnv_spring_from_ratio(0.3f, 400.0f);
    sm_state(&b, "off", NULL, 0u);
    on[0].value = lnv_value_length(lnv_length_dp(0.0f));
    on[1] = on[7];
    sm_state(&b, "on", on, 2u);
    sm_give(&f, c.card, &b);
    sm_step(&f, 16);
    sm_jump(&f, c.card, "on");
    sm_step(&f, 16);
    LNV_CHECK_OK(lnv_node_get(f.ui, c.card, LNV_PROP_MOTION_ID, &v));
    LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == 5u && memcmp(v.u.str.ptr, "hello", 5u) == 0);
    {
        int i;
        for (i = 0; i < 400; ++i) {
            sm_step(&f, 5);
            LNV_CHECK_OK(lnv_node_get(f.ui, c.a, LNV_PROP_WIDTH, &v));
            LNV_CHECK(v.u.length.value >= 0.0f);
        }
        LNV_CHECK(v.u.length.value == 0.0f);
    }
    sm_close(&f);
}

static void test_sm_inputs(void)
{
    SmFx_ f;
    SmDesc_ b;
    SmCard_ c;
    LnvMachineSetter on[4];
    LnvMachineTest x = {"x", LNV_MACHINE_EQ, 1.0f};
    LnvMachine *m;
    LnvValue v = lnv_value_float(3.0f);
    int i;
    const LnvNode nobody = {0u};
    const bool ok = sm_open(&f, false);
    LNV_REQUIRE(ok);
    c = sm_card(&f);
    on[0] = sm_follows("a", "width", "wide"); /* a number as a length */
    on[1] = sm_follows("a", "opacity", "wide");
    on[2] = sm_follows("b", "background", "paint");
    sm_begin(&b, 100);
    on[3] = sm_follows("b", "visibility", "there");
    sm_state(&b, "s", on, 4u);
    sm_input(&b, "there", lnv_value_enum(0u));
    sm_input(&b, "x", lnv_value_bool(false));
    sm_input(&b, "wide", lnv_value_float(40.0f));
    sm_input(&b, "paint", lnv_value_brush(lnv_paint_solid(lnv_color8(1u, 2u, 3u, 255u))));
    sm_trigger(&b, "t");
    sm_state(&b, "z", NULL, 0u);
    sm_go(&b, lnv_machine_when("s", "z", &x, 1u));
    LNV_CHECK_EQ_INT((int)lnv_node_machine_set(f.ui, c.card, "x", &v), LNV_ERR_NOT_FOUND);
    LNV_CHECK_OK(lnv_node_set_machine(f.ui, c.card, NULL)); /* there is none */
    m = sm_make(&f, &b);
    LNV_CHECK_EQ_INT((int)lnv_node_set_machine(f.ui, nobody, m), LNV_ERR_STALE_HANDLE);
    LNV_CHECK_OK(lnv_node_set_machine(f.ui, c.card, m));
    lnv_machine_release(m);
    sm_step(&f, 16);
    LNV_CHECK_OK(lnv_node_get(f.ui, c.a, LNV_PROP_WIDTH, &v));
    LNV_CHECK(v.type == LNV_VALUE_LENGTH && v.u.length.value == 40.0f && v.u.length.unit == LNV_UNIT_DP);
    LNV_CHECK(sm_get(&f, c.a, LNV_PROP_OPACITY) == 1.0f); /* brought into its range */
    LNV_CHECK_OK(lnv_node_get(f.ui, c.b, LNV_PROP_BACKGROUND, &v));
    LNV_CHECK(v.type == LNV_VALUE_BRUSH && v.u.brush.color.g == 2u);
    sm_say(&f, c.card, "wide", 0.25f);
    LNV_CHECK(sm_deadline(&f) == 0);
    sm_step(&f, 16);
    LNV_CHECK(sm_get(&f, c.a, LNV_PROP_OPACITY) == 0.25f && sm_deadline(&f) == INT64_MAX); /* without a way */
    sm_say(&f, c.card, "wide", 0.25f); /* no news */
    LNV_CHECK(sm_deadline(&f) == INT64_MAX);
    /* what is wrong is said, and changes nothing */
    v = lnv_value_float(3.0f);
    LNV_CHECK_EQ_INT((int)lnv_node_machine_set(f.ui, c.card, "nothing", &v), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT((int)lnv_node_machine_set(f.ui, c.card, "x", &v), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT((int)lnv_node_machine_set(f.ui, c.card, "t", &v), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT((int)lnv_node_machine_set(f.ui, c.card, NULL, &v), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT((int)lnv_node_machine_set(f.ui, c.card, "wide", NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT((int)lnv_node_machine_set_number(f.ui, c.card, "wide", NAN), LNV_ERR_INVALID_ARGUMENT);
    v = lnv_value_enum(99u); /* no visibility is that */
    LNV_CHECK_EQ_INT((int)lnv_node_machine_set(f.ui, c.card, "there", &v), LNV_ERR_INVALID_ARGUMENT);
    v = lnv_value_float(3.0f);
    LNV_CHECK_EQ_INT((int)lnv_node_machine_set(f.ui, nobody, "x", &v), LNV_ERR_STALE_HANDLE);
    LNV_CHECK_EQ_INT((int)lnv_node_machine_fire(f.ui, c.card, "x"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT((int)lnv_node_machine_fire(f.ui, c.card, "u"), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT((int)lnv_node_machine_go(f.ui, c.card, "y"), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT((int)lnv_node_machine_settle(f.ui, c.a), LNV_ERR_NOT_FOUND);
    LNV_CHECK(lnv_node_machine_state(f.ui, c.a) == NULL && lnv_node_machine_state(NULL, c.a) == NULL);
    LNV_CHECK(sm_deadline(&f) == INT64_MAX);
    for (i = 0; i < (int)LNV_MACHINE_MAX_FIRED; ++i) sm_fire(&f, c.card, "t");
    LNV_CHECK_EQ_INT((int)lnv_node_machine_fire(f.ui, c.card, "t"), LNV_ERR_LIMIT_EXCEEDED);
    sm_step(&f, 16);
    sm_fire(&f, c.card, "t");
    sm_close(&f);
}

/* What a node cannot have. */
static void test_sm_refused(void)
{
    static const struct {
        const char *target, *property, *says;
    } bad[] = {{"a", "nothing", "a Absolute has no such property"},
               {"a", "value", "a Absolute has no such property"},
               {"tick", "checked", "the control changes itself"},
               {"field", "text", "the control changes itself"},
               {"slider", "value", "the control changes itself"},
               {"a", "visibility", "visibility"}};
    SmFx_ f;
    SmDesc_ b;
    SmCard_ c;
    LnvNode n;
    LnvKeyframe k[2];
    LnvMachineTrack t;
    LnvMachine *m;
    LnvMachineSetter fine;
    size_t i;
    const bool ok = sm_open(&f, false);
    LNV_REQUIRE(ok);
    c = sm_card(&f);
    n = sm_add(&f, c.card, LNV_WIDGET_CHECK_BOX, lnv_rect(0.0f, 0.0f, 10.0f, 10.0f));
    LNV_CHECK_OK(lnv_node_set_name(f.ui, n, "tick"));
    n = sm_add(&f, c.card, LNV_WIDGET_TEXT_FIELD, lnv_rect(0.0f, 0.0f, 10.0f, 10.0f));
    LNV_CHECK_OK(lnv_node_set_name(f.ui, n, "field"));
    n = sm_add(&f, c.card, LNV_WIDGET_SLIDER, lnv_rect(0.0f, 0.0f, 10.0f, 10.0f));
    LNV_CHECK_OK(lnv_node_set_name(f.ui, n, "slider"));
    n = sm_add(&f, c.card, LNV_WIDGET_PROGRESS_BAR, lnv_rect(0.0f, 0.0f, 10.0f, 10.0f));
    LNV_CHECK_OK(lnv_node_set_name(f.ui, n, "bar"));
    for (i = 0u; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        LnvMachineSetter s = sm_sets(bad[i].target, bad[i].property, 0.5f);
        sm_begin(&b, 0);
        sm_state(&b, "s", &s, 1u);
        m = sm_make(&f, &b);
        LNV_CHECK(lnv_node_set_machine(f.ui, c.card, m) == LNV_ERR_INVALID_ARGUMENT);
        if (strstr(lnv_context_last_error(f.ctx), bad[i].says) == NULL) {
            printf("%s: '%s'\n", bad[i].property, lnv_context_last_error(f.ctx));
            LNV_CHECK(false);
        }
        lnv_machine_release(m);
    }
    LNV_CHECK(lnv_node_machine_state(f.ui, c.card) == NULL);
    fine = sm_sets("bar", "value", 0.5f); /* nobody drags that */
    sm_begin(&b, 0);
    sm_state(&b, "s", &fine, 1u);
    sm_give(&f, c.card, &b);
    /* keyframes of another type; and what was there stays */
    k[0] = sm_key(0.0f, 0.0f);
    k[1] = sm_key(1.0f, 1.0f);
    t = sm_track("a", "background", k, 2u, 100, 0u);
    sm_begin(&b, 0);
    sm_state(&b, "u", NULL, 0u);
    b.states[0].tracks = &t;
    b.states[0].track_count = 1u;
    m = sm_make(&f, &b);
    LNV_CHECK_EQ_INT((int)lnv_node_set_machine(f.ui, c.card, m), LNV_ERR_INVALID_ARGUMENT);
    lnv_machine_release(m);
    SM_AT(&f, c.card, "s");
    sm_step(&f, 16);
    LNV_CHECK(sm_get(&f, n, LNV_PROP_VALUE) == 0.5f);
    sm_close(&f);
}

/* ==== Descriptions (§8) ====================================================================== */

typedef struct SmBad_ {
    SmDesc_ b;
    LnvMachineSetter one, other;
    LnvMachineSetter both[2];
    LnvMachineTest test;
    LnvKeyframe k[2];
    LnvMachineTrack track;
    LnvMachinePropertyTiming timing[2];
    LnvMachineTiming slow;
} SmBad_;

/* A good one, and then what is wrong with number `which`. Returns the words that the message must have; NULL: there are no more. */
static const char *sm_break(SmBad_ *x, int which)
{
    SmDesc_ *b = &x->b;
    memset(x, 0, sizeof(*x));
    x->one = sm_sets("a", "opacity", 0.5f);
    x->other = sm_sets("a", "scale", 0.5f);
    x->both[0] = x->one;
    x->both[1] = x->other;
    x->test.input = "x";
    x->test.op = LNV_MACHINE_EQ;
    x->test.number = 1.0f;
    x->k[0] = sm_key(0.0f, 0.0f);
    x->k[1] = sm_key(1.0f, 1.0f);
    x->track = sm_track("a", "rotate", x->k, 2u, 100, 0u);
    x->timing[0].target = x->timing[1].target = "a";
    x->timing[0].property = "opacity";
    x->timing[1].property = "scale";
    x->timing[0].timing = x->timing[1].timing = x->slow = lnv_machine_timing(100 * SM_MS, LNV_EASE_EASE);
    sm_begin(b, 100);
    sm_state(b, "p", x->both, 2u);
    b->states[0].tracks = &x->track;
    b->states[0].track_count = 1u;
    sm_state(b, "q", &x->one, 1u);
    sm_state(b, "r", NULL, 0u);
    sm_input(b, "x", lnv_value_bool(false));
    sm_input(b, "n", lnv_value_float(0.0f));
    sm_trigger(b, "t");
    sm_go(b, lnv_machine_when("p", "q", &x->test, 1u));
    sm_go(b, lnv_machine_on("q", "p", "t"));
    sm_go(b, lnv_machine_when(NULL, "r", NULL, 0u));
    b->go[0].timing = &x->slow;
    b->go[0].property_timings = x->timing;
    b->go[0].property_timing_count = 1u;
    b->go[2].after_ns = LNV_MACHINE_ONLY_GO;
    b->d.property_timings = x->timing;
    b->d.property_timing_count = 2u;
    switch (which) {
    case 0: return "";
    case 1: b->d.state_count = 0u; return "there has to be a state";
    case 2: b->states[1].name = "p"; return "two states 'p'";
    case 3: b->states[1].name = ""; return "without a name";
    case 4: b->states[1].name = "\xff"; return "not UTF-8";
    case 5: b->d.initial = "nobody"; return "'nobody'";
    case 6: b->in[1].name = "x"; return "two inputs 'x'";
    case 7: b->in[1].initial = lnv_value_float(NAN); return "`initial` of the input 'n'";
    case 8: x->both[1].property = "opacity"; return "the state 'p' sets a.opacity twice";
    case 9: x->both[1].input = "y"; return "the input 'y', which is not there";
    case 10: x->both[1].input = "t"; return "is a trigger and has no value";
    case 11: x->both[1].value = lnv_value_float(INFINITY); return "not a valid value";
    case 12: x->track.keyframe_count = 1u; return "the track of the state 'p' for a.rotate";
    case 13: x->k[1].time_norm = -0.5f; return "the track of the state 'p' for a.rotate";
    case 14: x->track.duration_ns = 0; return "the track of the state 'p' for a.rotate";
    case 15: x->track.offset_ns = -1; return "the track of the state 'p' for a.rotate";
    case 16: x->k[1].value = lnv_anim_value_vec2(lnv_vec2(0.0f, 0.0f)); return "the track of the state 'p' for a.rotate";
    case 17: b->go[0].to = "nobody"; return "the transition 0 names the state 'nobody'";
    case 18: b->go[1].from = "nobody"; return "the transition 1 names the state 'nobody'";
    case 19: b->go[1].from = "p"; return "from 'p' to itself";
    case 20: b->go[1].trigger = "n"; return "waits for the trigger 'n'";
    case 21: x->test.input = "y"; return "tests the input 'y'";
    case 22: x->test.input = "t"; return "tests the input 't'";
    case 23: x->test.op = LNV_MACHINE_LT; return "for a Bool only";
    case 24: x->test.op = 6u; return "the test of 'x'";
    case 25: x->test.input = "n"; x->test.number = NAN; return "the test of 'n'";
    case 26: b->go[0].states = 0x8000u; return "bits that mean nothing";
    case 27: b->go[0].after_ns = -3; return "`after_ns` of the transition 0";
    case 28: b->go[2].trigger = "t"; return "LNV_MACHINE_ONLY_GO";
    case 29: x->slow.duration_ns = -1; return "the timing of the transition 0";
    case 30: x->slow.use_spring = true; x->slow.spring.mass = -1.0f; return "the timing of the transition 0";
    case 31: x->timing[1].property = "width"; return "a timing for a.width, but no state has that property";
    case 32: x->timing[1].property = "opacity"; return "two timings for a.opacity";
    case 33: b->go[2].after_ns = 0; return NULL; /* fine: it is the last one */
    case 34: b->go[0].test_count = 0u; b->go[1].trigger = NULL; return "go in a circle";
    case 35: b->go[0].tests = NULL; return "without an array";
    case 36: b->d.states = NULL; return "without an array";
    case 37: x->both[0].property = NULL; return "without a name";
    case 38: x->both[0].target = ""; return "without a name";
    case 39: b->go[0].from = NULL; b->go[0].test_count = 0u; b->go[1] = lnv_machine_when("p", "r", &x->test, 1u); return "the transition 1 is never looked at";
    default: return NULL;
    }
}

static void test_sm_descriptions(void)
{
    SmFx_ f;
    int which;
    LnvMachine *m = NULL;
    SmBad_ x;
    LnvMachineState many[LNV_MACHINE_MAX_STATES + 1u];
    char names[LNV_MACHINE_MAX_STATES + 1u][8];
    uint32_t k;
    const bool ok = sm_open(&f, false);
    LNV_REQUIRE(ok);
    for (which = 0; which < 40; ++which) {
        const char *says = sm_break(&x, which);
        LnvResult r;
        m = NULL;
        r = lnv_machine_create(f.ctx, &x.b.d, &m);
        if (says == NULL || says[0] == '\0') {
            LNV_CHECK(r == LNV_OK && m != NULL);
        } else if (r != LNV_ERR_INVALID_ARGUMENT || m != NULL || strstr(lnv_context_last_error(f.ctx), says) == NULL) {
            printf("number %d: %d '%s'\n", which, (int)r, lnv_context_last_error(f.ctx));
            LNV_CHECK(false);
        }
        lnv_machine_release(m);
    }
    (void)sm_break(&x, 0);
    LNV_CHECK_EQ_INT((int)lnv_machine_create(NULL, &x.b.d, &m), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT((int)lnv_machine_create(f.ctx, NULL, &m), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT((int)lnv_machine_create(f.ctx, &x.b.d, NULL), LNV_ERR_INVALID_ARGUMENT);
    x.b.d.size = 4u;
    LNV_CHECK(lnv_machine_create(f.ctx, &x.b.d, &m) != LNV_OK);
    memset(many, 0, sizeof(many));
    for (k = 0u; k <= LNV_MACHINE_MAX_STATES; ++k) {
        (void)snprintf(names[k], sizeof(names[k]), "s%u", (unsigned)k);
        many[k].name = names[k];
    }
    sm_begin(&x.b, 0);
    x.b.d.states = many;
    x.b.d.state_count = LNV_MACHINE_MAX_STATES;
    LNV_CHECK_OK(lnv_machine_create(f.ctx, &x.b.d, &m));
    lnv_machine_retain(m);
    lnv_machine_release(m);
    lnv_machine_release(m);
    x.b.d.state_count++;
    LNV_CHECK_EQ_INT((int)lnv_machine_create(f.ctx, &x.b.d, &m), LNV_ERR_LIMIT_EXCEEDED);
    lnv_machine_retain(NULL);
    lnv_machine_release(NULL);
    sm_close(&f);
}

/* ==== Against another one, written as simply as possible (§12.3) ============================= */

enum { SM_STATES = 5, SM_GOES = 12, SM_PROPS = 4 };

typedef struct SmPlain_ {
    const LnvMachineDesc *d;
    float in[4];
    uint32_t state;
    int64_t since;
    bool stopped;                        /* until something happens */
    SmSeen_ seen;
} SmPlain_;

static uint32_t sm_plain_named(const LnvMachineDesc *d, const char *name)
{
    uint32_t i;
    for (i = 0u; strcmp(d->states[i].name, name) != 0; ++i) {}
    return i;
}

static bool sm_plain_can(const SmPlain_ *p, const LnvMachineTransition *t, const char *trigger, int64_t now)
{
    uint32_t k;
    if (t->after_ns == LNV_MACHINE_ONLY_GO) return false;
    if ((t->trigger == NULL) != (trigger == NULL) || (trigger != NULL && strcmp(trigger, t->trigger) != 0)) return false;
    if (t->from != NULL && sm_plain_named(p->d, t->from) != p->state) return false;
    if (now - p->since < t->after_ns) return false;
    for (k = 0u; k < t->test_count; ++k) {
        const LnvMachineTest *c = &t->tests[k];
        const float x = p->in[c->input[1] - '0'];
        const bool yes = c->op == LNV_MACHINE_EQ ? x == c->number : c->op == LNV_MACHINE_NE ? x != c->number : c->op == LNV_MACHINE_LT ? x < c->number :
                         c->op == LNV_MACHINE_LE ? x <= c->number : c->op == LNV_MACHINE_GT ? x > c->number : x >= c->number;
        if (!yes) return false;
    }
    return true;
}

static void sm_plain_update(SmPlain_ *p, const char *const *fired, uint32_t count, int64_t now)
{
    uint32_t i, k, hops = 0u;
    for (i = 0u; i <= count; ++i) {
        const char *trigger = i < count ? fired[i] : NULL;
        for (;;) {
            for (k = 0u; k < p->d->transition_count && !sm_plain_can(p, &p->d->transitions[k], trigger, now); ++k) {}
            if (k == p->d->transition_count || sm_plain_named(p->d, p->d->transitions[k].to) == p->state) {
                if (trigger == NULL) break;
            } else {
                p->stopped = hops == LNV_MACHINE_MAX_HOPS;
                if (hops++ == LNV_MACHINE_MAX_HOPS) return;
                sm_put(&p->seen, p->d->states[p->state].name);
                sm_put(&p->seen, ">");
                sm_put(&p->seen, p->d->transitions[k].to);
                if (trigger != NULL) {
                    sm_put(&p->seen, ":");
                    sm_put(&p->seen, trigger);
                }
                sm_put(&p->seen, " ");
                p->state = sm_plain_named(p->d, p->d->transitions[k].to);
                p->since = now;
            }
            trigger = NULL;
        }
    }
}

static void test_sm_compare(void)
{
    static const char *const states[SM_STATES] = {"s0", "s1", "s2", "s3", "s4"};
    static const char *const inputs[4] = {"i0", "i1", "i2", "i3"};
    static const char *const triggers[2] = {"t0", "t1"};
    static const struct {
        const char *target, *property;
        LnvPropId id;
        float own;
    } props[SM_PROPS] = {{"a", "opacity", LNV_PROP_OPACITY, 1.0f}, {"a", "translateX", LNV_PROP_TRANSLATE_X, 0.0f},
                         {"b", "scale", LNV_PROP_SCALE, 1.0f}, {"b", "opacity", LNV_PROP_OPACITY, 1.0f}};
    uint32_t round, k, p, seed = 4242u;
    for (round = 0u; round < 60u; ++round) {
        SmFx_ f;
        SmDesc_ b;
        SmSeen_ seen;
        SmPlain_ plain;
        SmCard_ c;
        LnvMachineSetter sets[SM_STATES][SM_PROPS];
        LnvMachineTest tests[SM_GOES][2];
        const bool ok = sm_open(&f, false);
        LNV_REQUIRE(ok);
        c = sm_card(&f);
        memset(&plain, 0, sizeof(plain));
        sm_begin(&b, 0);
        if (round % 2u == 1u) {
            b.d.timing = lnv_machine_timing(30 * SM_MS, LNV_EASE_EASE_IN_OUT);
            b.d.timing.use_spring = round % 4u == 3u;
            b.d.timing.spring = lnv_spring_from_ratio(1.0f, 4000.0f);
        }
        for (k = 0u; k < SM_STATES; ++k) {
            uint32_t n = 0u;
            for (p = 0u; p < SM_PROPS; ++p) {
                const uint32_t what = sm_rand(&seed) % 4u;
                if (what == 0u) continue;
                sets[k][n] = what == 1u ? sm_follows(props[p].target, props[p].property, inputs[2u + p % 2u])
                                        : sm_sets(props[p].target, props[p].property, (float)(sm_rand(&seed) % 5u) * 0.25f);
                n++;
            }
            sm_state(&b, states[k], sets[k], n);
        }
        for (k = 0u; k < 4u; ++k) sm_input(&b, inputs[k], lnv_value_float(0.0f));
        for (k = 0u; k < 2u; ++k) sm_trigger(&b, triggers[k]);
        for (k = 0u; k < SM_GOES; ++k) {
            const uint32_t from = sm_rand(&seed) % (SM_STATES + 2u), to = sm_rand(&seed) % SM_STATES;
            LnvMachineTransition t = lnv_machine_when(from < SM_STATES && from != to ? states[from] : NULL, states[to], tests[k], 1u + sm_rand(&seed) % 2u);
            tests[k][0].input = inputs[sm_rand(&seed) % 4u];
            tests[k][0].op = sm_rand(&seed) % 6u;
            tests[k][0].number = (float)(sm_rand(&seed) % 4u) * 0.25f;
            tests[k][1] = tests[k][0];
            tests[k][1].input = inputs[sm_rand(&seed) % 4u];
            if (sm_rand(&seed) % 3u == 0u) t.trigger = triggers[sm_rand(&seed) % 2u];
            if (sm_rand(&seed) % 4u == 0u) t.after_ns = (int64_t)(sm_rand(&seed) % 90u) * SM_MS;
            sm_go(&b, t);
        }
        plain.d = &b.d;
        sm_give(&f, c.card, &b);
        sm_watch(&f, c.card, &seen);
        plain.since = f.now_ns + 16 * SM_MS;
        for (k = 0u; k < 120u; ++k) {
            const char *fired[3];
            uint32_t count = 0u, i;
            float was;
            for (i = 0u; i < 4u; ++i) {
                if (sm_rand(&seed) % 6u != 0u) continue;
                was = plain.in[i];
                plain.in[i] = (float)(sm_rand(&seed) % 5u) * 0.25f;
                if (was != plain.in[i]) plain.stopped = false;
                sm_say(&f, c.card, inputs[i], plain.in[i]);
            }
            while (count < 3u && sm_rand(&seed) % 4u == 0u) {
                fired[count] = triggers[sm_rand(&seed) % 2u];
                sm_fire(&f, c.card, fired[count++]);
            }
            sm_step(&f, k == 0u ? 16 : (int)(sm_rand(&seed) % 25u));
            if (!plain.stopped || count > 0u) sm_plain_update(&plain, fired, count, f.now_ns);
            if (strcmp(seen.text, plain.seen.text) != 0) printf("round %u, step %u:\n  %s\n  %s\n", (unsigned)round, (unsigned)k, seen.text, plain.seen.text);
            LNV_REQUIRE(strcmp(seen.text, plain.seen.text) == 0);
            SM_AT(&f, c.card, states[plain.state]);
            seen.len = plain.seen.len = 0u;
            seen.text[0] = plain.seen.text[0] = '\0';
            if (round % 2u == 1u && k % 10u != 9u) continue;
            if (round % 2u == 1u) { /* every now and then where all of it leads to; nothing changes the state in between */
                lnv_ui_finish_motion(f.ui);
            }
            for (p = 0u; p < SM_PROPS; ++p) {
                const LnvMachineState *s = &b.states[plain.state];
                const LnvNode n = props[p].target[0] == 'a' ? c.a : c.b;
                float want = props[p].own;
                for (i = 0u; i < s->setter_count; ++i) {
                    if (strcmp(s->setters[i].target, props[p].target) != 0 || strcmp(s->setters[i].property, props[p].property) != 0) continue;
                    want = s->setters[i].input != NULL ? plain.in[s->setters[i].input[1] - '0'] : s->setters[i].value.u.f;
                }
                LNV_CHECK(sm_get(&f, n, props[p].id) == want);
            }
        }
        sm_close(&f);
    }
}

/* The same again gives the same, to the last bit. */
static void test_sm_again(void)
{
    static float seen[2][400];
    const LnvMachineTest held = {"held", LNV_MACHINE_EQ, 1.0f}, loose = {"held", LNV_MACHINE_EQ, 0.0f};
    int side, i;
    for (side = 0; side < 2; ++side) {
        SmFx_ f;
        SmDesc_ b;
        SmCard_ c;
        LnvMachineSetter follow;
        LnvMachinePropertyTiming list;
        uint32_t seed = 5u;
        const bool ok = sm_open(&f, false);
        LNV_REQUIRE(ok);
        c = sm_card(&f);
        sm_pull(&b, &follow, &list, &held, &loose);
        sm_give(&f, c.card, &b);
        for (i = 0; i < 400; ++i) {
            if (sm_rand(&seed) % 20u == 0u) sm_flag(&f, c.card, "held", sm_rand(&seed) % 2u == 0u);
            sm_say(&f, c.card, "distance", (float)(sm_rand(&seed) % 1000u) * 0.1f);
            sm_step_ns(&f, 6000000 + (int64_t)(sm_rand(&seed) % 3000u) * 1000);
            seen[side][i] = sm_get(&f, c.a, LNV_PROP_TRANSLATE_Y);
        }
        sm_close(&f);
    }
    LNV_CHECK(memcmp(seen[0], seen[1], sizeof(seen[0])) == 0);
}

/* ==== Memory ================================================================================= */

/* A machine with something of every kind, through all of its states. Every result is looked at, none has to be good. */
static void sm_everything(SmFx_ *f, const SmCard_ *c, bool ends_well)
{
    SmDesc_ b;
    LnvMachine *m = NULL;
    LnvMachineSetter on[5];
    LnvKeyframe k[2];
    LnvMachineTrack t;
    const LnvUiShadow shadow = {{0.0f, 10.0f}, 20.0f, 0.0f, {0u, 0u, 0u, 200u}, 0u};
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvMachineTest x = {"x", LNV_MACHINE_GT, 1.0f};
    int i;
    on[0] = sm_sets("a", "translateX", 40.0f);
    on[1] = sm_sets("a", "boxShadow", 0.0f);
    on[1].value = lnv_value_shadows(&shadow, 1u);
    on[2] = sm_sets(NULL, "motionId", 0.0f);
    on[2].value = lnv_value_string("a text that has to be copied somewhere", 38u);
    on[3] = sm_follows("b", "translateY", "x");
    on[4] = sm_sets("late", "opacity", 0.5f);
    k[0] = sm_key(0.0f, 1.0f);
    k[1] = sm_key(1.0f, 2.0f);
    t = sm_track("b", "scale", k, 2u, 30, 0u);
    sm_begin(&b, 50);
    sm_state(&b, "off", NULL, 0u);
    sm_state(&b, "on", on, 5u);
    b.states[1].tracks = &t;
    b.states[1].track_count = 1u;
    sm_input(&b, "x", lnv_value_float(0.0f));
    sm_input(&b, "words", lnv_value_string("some words", 10u));
    sm_go(&b, lnv_machine_when("off", "on", &x, 1u));
    if (lnv_machine_create(f->ctx, &b.d, &m) == LNV_OK) {
        (void)lnv_node_set_machine(f->ui, c->card, m);
        lnv_machine_release(m);
    }
    for (i = 0; i < 12; ++i) {
        LnvNode late = {0u};
        LnvValue v = lnv_value_string("other words, and more of them than before", 41u);
        f->now_ns += 16 * SM_MS;
        fi.width = (float)SM_W;
        fi.height = (float)SM_H;
        fi.time_ns = f->now_ns;
        (void)lnv_ui_begin_frame(f->ui, &fi);
        (void)lnv_ui_update(f->ui);
        if (lnv_node_machine_state(f->ui, c->card) == NULL) continue;
        if (i == 1) (void)lnv_node_machine_set_number(f->ui, c->card, "x", 5.0f);
        if (i == 2) (void)lnv_node_machine_set(f->ui, c->card, "words", &v);
        if (i == 3 && lnv_node_create(f->ui, LNV_WIDGET_ABSOLUTE, &late) == LNV_OK) {
            (void)lnv_node_set_name(f->ui, late, "late");
            if (lnv_node_append(f->ui, c->card, late) != LNV_OK) lnv_node_destroy(f->ui, late);
        }
        if (i == 5) (void)lnv_node_machine_go(f->ui, c->card, "off");
        if (i == 6) (void)lnv_node_machine_settle(f->ui, c->card);
    }
    if (!ends_well) return;
    /* there is memory again: it goes on as if there had always been */
    if (lnv_node_machine_state(f->ui, c->card) != NULL) {
        LnvValue v;
        sm_step(f, 16);
        sm_say(f, c->card, "x", 0.0f);
        sm_jump(f, c->card, "on");
        sm_step(f, 16);
        sm_step(f, 200);
        sm_step(f, 200);
        LNV_CHECK(sm_get(f, c->a, LNV_PROP_TRANSLATE_X) == 40.0f && sm_get(f, c->b, LNV_PROP_TRANSLATE_Y) == 0.0f && sm_get(f, c->b, LNV_PROP_SCALE) == 1.0f);
        LNV_CHECK_OK(lnv_node_get(f->ui, c->card, LNV_PROP_MOTION_ID, &v));
        LNV_CHECK(v.u.str.len == 38u);
        LNV_CHECK_OK(lnv_node_get(f->ui, c->a, LNV_PROP_BOX_SHADOW, &v));
        LNV_CHECK(v.type == LNV_VALUE_SHADOWS && v.u.shadows.count == 1u && v.u.shadows.items[0].blur == 20.0f);
        LNV_CHECK(sm_deadline(f) == INT64_MAX);
        sm_jump(f, c->card, "off");
        sm_step(f, 16);
        sm_step(f, 200);
        LNV_CHECK(sm_get(f, c->a, LNV_PROP_TRANSLATE_X) == 0.0f && sm_deadline(f) == INT64_MAX);
    }
}

static void test_sm_oom(void)
{
    int64_t after, all = 0;
    SmFx_ f;
    SmCard_ c;
    LnvAllocStats before, st;
    bool ok = sm_open(&f, false);
    LNV_REQUIRE(ok);
    c = sm_card(&f);
    sm_step(&f, 16);
    lnv_tracking_allocator_stats(&f.trk, &before);
    sm_everything(&f, &c, true);
    lnv_tracking_allocator_stats(&f.trk, &st);
    all = (int64_t)(st.total_count - before.total_count);
    LNV_CHECK(all > 10 && all < 400);
    sm_close(&f);
    for (after = 0; after < all; ++after) {
        ok = sm_open(&f, false);
        LNV_REQUIRE(ok);
        c = sm_card(&f);
        sm_step(&f, 16);
        lnv_tracking_allocator_fail_after(&f.trk, after);
        sm_everything(&f, &c, false);
        lnv_tracking_allocator_fail_after(&f.trk, -1);
        sm_everything(&f, &c, true);
        sm_close(&f);
    }
}

/* A hundred machines that go to and fro: after the first round nothing is allocated. */
static void test_sm_steady(void)
{
    SmFx_ f;
    SmDesc_ b;
    LnvNode n[100];
    LnvMachine *m;
    LnvMachineSetter on[3];
    LnvAllocStats before, st;
    int i, round;
    const bool ok = sm_open(&f, false);
    LNV_REQUIRE(ok);
    on[0] = sm_sets(NULL, "translateX", 5.0f);
    on[1] = sm_sets(NULL, "opacity", 0.5f);
    on[2] = sm_sets(NULL, "scale", 2.0f);
    sm_begin(&b, 50);
    sm_state(&b, "off", NULL, 0u);
    sm_state(&b, "on", on, 3u);
    m = sm_make(&f, &b);
    for (i = 0; i < 100; ++i) {
        n[i] = sm_add(&f, f.page, LNV_WIDGET_ABSOLUTE, lnv_rect((float)i, 0.0f, 10.0f, 10.0f));
        LNV_CHECK_OK(lnv_node_set_machine(f.ui, n[i], m));
    }
    lnv_machine_release(m);
    memset(&before, 0, sizeof(before));
    for (round = 0; round < 6; ++round) {
        if (round == 2) lnv_tracking_allocator_stats(&f.trk, &before);
        for (i = 0; i < 100; ++i) sm_jump(&f, n[i], round % 2 == 0 ? "on" : "off");
        for (i = 0; i < 5; ++i) sm_step(&f, 16);
        LNV_CHECK(sm_deadline(&f) == INT64_MAX);
    }
    lnv_tracking_allocator_stats(&f.trk, &st);
    LNV_CHECK_EQ_U64(st.total_count, before.total_count);
    sm_close(&f);
}

LNV_TEST_SUITE(ui_machine) = {
    {"ui.move.same_as_transform", test_move_same_as_transform},
    {"ui.move.layers", test_move_layers},
    {"ui.move.class_default", test_move_class_default},
    {"ui.machine.order", test_sm_order},
    {"ui.machine.any_state", test_sm_any_state},
    {"ui.machine.frames", test_sm_frames},
    {"ui.machine.after", test_sm_after},
    {"ui.machine.stops", test_sm_stops},
    {"ui.machine.like_animate_to", test_sm_like_animate_to},
    {"ui.machine.smooth", test_sm_smooth},
    {"ui.machine.stall", test_sm_stall},
    {"ui.machine.same_goal", test_sm_same_goal},
    {"ui.machine.same_source", test_sm_same_source},
    {"ui.machine.let_go", test_sm_let_go},
    {"ui.machine.joins", test_sm_joins},
    {"ui.machine.second_follower", test_sm_second_follower},
    {"ui.machine.caught", test_sm_caught},
    {"ui.machine.tracks", test_sm_tracks},
    {"ui.machine.played", test_sm_played},
    {"ui.machine.layers", test_sm_layers},
    {"ui.machine.clash", test_sm_clash},
    {"ui.machine.first", test_sm_first},
    {"ui.machine.later", test_sm_later},
    {"ui.machine.replaced", test_sm_replaced},
    {"ui.machine.absent", test_sm_absent},
    {"ui.machine.life", test_sm_life},
    {"ui.machine.leaving", test_sm_leaving},
    {"ui.machine.hidden", test_sm_hidden},
    {"ui.machine.less", test_sm_less},
    {"ui.machine.essential", test_sm_essential},
    {"ui.machine.settle", test_sm_settle},
    {"ui.machine.kinds", test_sm_kinds},
    {"ui.machine.inputs", test_sm_inputs},
    {"ui.machine.refused", test_sm_refused},
    {"ui.machine.descriptions", test_sm_descriptions},
    {"ui.machine.compare", test_sm_compare},
    {"ui.machine.again", test_sm_again},
    {"ui.machine.oom", test_sm_oom},
    {"ui.machine.steady", test_sm_steady},
};
LNV_TEST_SUITE_COUNT(ui_machine);
