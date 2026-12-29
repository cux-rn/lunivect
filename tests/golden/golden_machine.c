/*
 * Lunivect tests - Golden scenes of state machines that a layout has (T6-PAR-10, RFC-0058 §12).
 * SPDX-License-Identifier: MIT
 *
 *   ui_machine_states_125: a play button in each of its four states, and pull to refresh in each of its five
 *   ui_machine_release_100: a list that a finger has let go of, 1, 3 and 6 frames later
 */
#include "golden.h"
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/gpu.h"
#include "lunivect/layout.h"
#include "lunivect/ui_machine.h"
#include "lunivect/ui_widgets.h"
#include "lunivect/ui_workbench.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SM_G_FRAME_NS (LNV_NS_PER_SEC / 60)

static bool sm_g_env_on(const char *name)
{
    const char *v = getenv(name);
    return v != NULL && v[0] != '\0' && strcmp(v, "0") != 0;
}

static uint32_t sm_g_device_flags(LnvGpuBackend backend)
{
    uint32_t flags = LNV_GPU_DEVICE_DEBUG;
    if (backend != LNV_GPU_BACKEND_METAL && !sm_g_env_on("LNV_GOLDEN_HARDWARE")) flags |= LNV_GPU_DEVICE_SOFTWARE;
    if (backend == LNV_GPU_BACKEND_VULKAN && !sm_g_env_on("LNV_TEST_VK_VALIDATION")) flags &= ~(uint32_t)LNV_GPU_DEVICE_DEBUG;
    return flags;
}

/* For both pictures. */
static const char sm_g_library[] =
    "--! lnvl 1\n"
    "{ Library;\n"
    "  { Component; name = \"Play\"; params = { status = \"String\" };\n"
    "    { Button; width = 56; height = 56; padding = 0; cornerRadius = 28;\n"
    "      { Stack; width = 28; height = 28;\n"
    "        { Icon; id = \"go\"; iconName = \"sm.play\"; iconSize = 28; opacity = 0; scale = 0.6; };\n"
    "        { Icon; id = \"pause\"; iconName = \"sm.pause\"; iconSize = 28; opacity = 0; scale = 0.6; };\n"
    "        { Icon; id = \"wrong\"; iconName = \"warning\"; iconSize = 28; opacity = 0; foreground = \"#D13438\"; };\n"
    "        { Icon; id = \"ring\"; iconName = \"sm.ring\"; iconSize = 28; opacity = 0; };\n"
    "      };\n"
    "      machine = {\n"
    "        initial = \"paused\";\n"
    "        states = {\n"
    "          paused  = { [\"go.opacity\"] = 1; [\"go.scale\"] = 1; };\n"
    "          playing = { [\"pause.opacity\"] = 1; [\"pause.scale\"] = 1; };\n"
    "          loading = { [\"ring.opacity\"] = 1; [\"ring.rotate\"] = 45; };\n"
    "          failed  = { [\"wrong.opacity\"] = 1; [\"self.background\"] = \"#D134385C\";\n"
    "                      play = { { [\"wrong.translateX\"] = { 0, -6, 6, -4, 4, 0 }; duration = 400; }; }; };\n"
    "        };\n"
    "        transitions = {\n"
    "          { to = \"failed\"; when = bind \"param.status == 'failed'\"; };\n"
    "          { to = \"loading\"; when = bind \"param.status == 'loading'\"; };\n"
    "          { to = \"playing\"; when = bind \"param.status == 'playing'\"; };\n"
    "          { to = \"paused\"; };\n"
    "        };\n"
    "        timing = { duration = 160; easing = \"easeOut\"; [\"ring.opacity\"] = { delay = 150; }; };\n"
    "      };\n"
    "    };\n"
    "  };\n"
    "  { Component; name = \"Pull\"; params = { held = \"Bool\", distance = \"Float\" };\n"
    "    { Stack; width = 92; height = 140; clip = true; cornerRadius = 8; background = \"#80808033\";\n"
    "      { Icon; id = \"arrow\"; iconName = \"chevron-down\"; iconSize = 24; hAlign = \"center\"; vAlign = \"start\"; margin = { 0, 16, 0, 0 }; opacity = 0; };\n"
    "      { Icon; id = \"ring\"; iconName = \"sm.ring\"; iconSize = 24; hAlign = \"center\"; vAlign = \"start\"; margin = { 0, 16, 0, 0 }; opacity = 0; };\n"
    "      { Icon; id = \"tick\"; iconName = \"check\"; iconSize = 24; hAlign = \"center\"; vAlign = \"start\"; margin = { 0, 16, 0, 0 }; opacity = 0; foreground = \"#2E9E5B\"; };\n"
    "      { Column; id = \"list\"; width = \"fill\"; height = \"fill\"; padding = 10; gap = 8; background = \"#3B82F6\";\n"
    "        { Panel; width = \"fill\"; height = 14; background = \"#FFFFFFCC\"; cornerRadius = 4; };\n"
    "        { Panel; width = \"fill\"; height = 14; background = \"#FFFFFFCC\"; cornerRadius = 4; };\n"
    "        { Panel; width = \"fill\"; height = 14; background = \"#FFFFFFCC\"; cornerRadius = 4; };\n"
    "      };\n"
    "      machine = {\n"
    "        initial = \"rest\";\n"
    "        states = {\n"
    "          rest    = {};\n"
    "          pulling = { [\"list.translateY\"] = param \"distance\"; [\"arrow.opacity\"] = 1; };\n"
    "          armed   = { [\"list.translateY\"] = param \"distance\"; [\"arrow.opacity\"] = 1; [\"arrow.rotate\"] = 180; };\n"
    "          busy    = { [\"list.translateY\"] = 56; [\"ring.opacity\"] = 1; };\n"
    "          done    = { [\"list.translateY\"] = 56; [\"tick.opacity\"] = 1; };\n"
    "        };\n"
    "        transitions = {\n"
    "          { from = { \"rest\", \"pulling\" }; to = \"armed\"; when = bind \"param.held and param.distance > 64\"; };\n"
    "          { from = { \"rest\", \"armed\" }; to = \"pulling\"; when = bind \"param.held and param.distance <= 64\"; };\n"
    "          { from = \"armed\"; to = \"busy\"; when = bind \"not param.held\"; };\n"
    "          { from = \"pulling\"; to = \"rest\"; when = bind \"not param.held\"; };\n"
    "          { from = \"busy\"; to = \"done\"; on = \"refreshed\"; };\n"
    "          { from = \"done\"; to = \"rest\"; after = 60000; };\n"
    "        };\n"
    "        timing = { duration = 200; [\"list.translateY\"] = { spring = { ratio = 0.9; stiffness = 320; }; }; };\n"
    "      };\n"
    "    };\n"
    "  };\n"
    "}\n";

static const char sm_g_states[] =
    "--! lnvl 1\n"
    "{ Column; uses = { \"res://sm.lnvl\" }; padding = 16; gap = 16; width = \"fill\"; height = \"fill\"; background = theme \"window.background\";\n"
    "  { Row; gap = 16; { Play; status = bind \"p0\"; }; { Play; status = bind \"p1\"; }; { Play; status = bind \"p2\"; }; { Play; status = bind \"p3\"; }; };\n"
    "  { Row; gap = 12;\n"
    "    { Pull; id = \"pull0\"; held = bind \"h0\"; distance = bind \"d0\"; }; { Pull; id = \"pull1\"; held = bind \"h1\"; distance = bind \"d1\"; };\n"
    "    { Pull; id = \"pull2\"; held = bind \"h2\"; distance = bind \"d2\"; }; { Pull; id = \"pull3\"; held = bind \"h3\"; distance = bind \"d3\"; };\n"
    "    { Pull; id = \"pull4\"; held = bind \"h4\"; distance = bind \"d4\"; };\n"
    "  };\n"
    "}\n";

static const char sm_g_release[] =
    "--! lnvl 1\n"
    "{ Row; uses = { \"res://sm.lnvl\" }; padding = 16; gap = 12; width = \"fill\"; height = \"fill\"; background = theme \"window.background\";\n"
    "  { Pull; held = bind \"h0\"; distance = bind \"d0\"; }; { Pull; held = bind \"h1\"; distance = bind \"d1\"; }; { Pull; held = bind \"h2\"; distance = bind \"d2\"; };\n"
    "}\n";

/* The library, as the only file that there is. */
typedef struct SmGFile_ {
    size_t pos;
} SmGFile_;

static LnvResult sm_g_open(void *user, const char *path, LnvFile **out)
{
    if (strcmp(path, "sm.lnvl") != 0) return LNV_ERR_NOT_FOUND;
    ((SmGFile_ *)user)->pos = 0u;
    *out = (LnvFile *)user;
    return LNV_OK;
}

static LnvResult sm_g_read_file(void *user, LnvFile *file, void *dst, size_t size, size_t *out_read)
{
    SmGFile_ *f = (SmGFile_ *)user;
    const size_t left = sizeof(sm_g_library) - 1u - f->pos;
    LNV_UNUSED(file);
    *out_read = size < left ? size : left;
    memcpy(dst, sm_g_library + f->pos, *out_read);
    f->pos += *out_read;
    return LNV_OK;
}

static LnvResult sm_g_file_size(void *user, LnvFile *file, uint64_t *out_size)
{
    LNV_UNUSED(user);
    LNV_UNUSED(file);
    *out_size = sizeof(sm_g_library) - 1u;
    return LNV_OK;
}

static void sm_g_close(void *user, LnvFile *file)
{
    LNV_UNUSED(user);
    LNV_UNUSED(file);
}

static void sm_g_icon(LnvUi *ui, const char *name, const LnvPathVerb *verbs, uint32_t verb_count, const LnvVec2 *points, uint32_t point_count, float stroke)
{
    LnvPathData path;
    LnvIconDesc d;
    memset(&d, 0, sizeof(d));
    path.verbs = verbs;
    path.verb_count = verb_count;
    path.points = points;
    path.point_count = point_count;
    d.size = (uint32_t)sizeof(d);
    d.kind = LNV_ICON_VECTOR;
    d.flags = stroke > 0.0f ? LNV_ICON_FLAG_STROKE : 0u;
    d.path = &path;
    d.viewbox_width = d.viewbox_height = 24.0f;
    d.stroke_width = stroke;
    LNV_CHECK_OK(lnv_ui_icon_register(ui, name, &d));
}

static void sm_g_icons(LnvUi *ui)
{
    static const LnvPathVerb play_v[] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
    static const LnvVec2 play_p[] = {{7.0f, 4.5f}, {20.0f, 12.0f}, {7.0f, 19.5f}};
    static const LnvPathVerb pause_v[] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE,
                                          LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
    static const LnvVec2 pause_p[] = {{6.0f, 5.0f},  {10.0f, 5.0f}, {10.0f, 19.0f}, {6.0f, 19.0f},
                                      {14.0f, 5.0f}, {18.0f, 5.0f}, {18.0f, 19.0f}, {14.0f, 19.0f}};
    static const LnvPathVerb ring_v[] = {LNV_PATH_MOVE_TO, LNV_PATH_CUBIC_TO, LNV_PATH_CUBIC_TO, LNV_PATH_CUBIC_TO};
    static const LnvVec2 ring_p[] = {{12.0f, 3.0f},   {16.97f, 3.0f}, {21.0f, 7.03f}, {21.0f, 12.0f},  {21.0f, 16.97f},
                                     {16.97f, 21.0f}, {12.0f, 21.0f}, {7.03f, 21.0f}, {3.0f, 16.97f}, {3.0f, 12.0f}};
    sm_g_icon(ui, "sm.play", play_v, 4u, play_p, 3u, 0.0f);
    sm_g_icon(ui, "sm.pause", pause_v, 10u, pause_p, 8u, 0.0f);
    sm_g_icon(ui, "sm.ring", ring_v, 4u, ring_p, 10u, 2.5f);
}

typedef struct SmGolden_ {
    LnvContext *ctx;
    LnvGpuDevice *dev;
    LnvRender2D *r2d;
    LnvUi *ui;
    LnvStore *store;
    LnvGpuTexture tex;
    uint32_t w, h;
    float scale;
    int64_t now_ns;
} SmGolden_;

static void sm_g_set(SmGolden_ *g, char what, uint32_t i, LnvValue v)
{
    char path[3];
    path[0] = what;
    path[1] = (char)('0' + (int)i);
    path[2] = '\0';
    LNV_CHECK_OK(lnv_store_set(g->store, path, &v));
}

static void sm_g_update(SmGolden_ *g)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    g->now_ns += SM_G_FRAME_NS;
    fi.width = (float)g->w / g->scale;
    fi.height = (float)g->h / g->scale;
    fi.content_scale = g->scale;
    fi.time_ns = g->now_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(g->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(g->ui));
}

static void sm_g_draw(SmGolden_ *g)
{
    LnvRender2DTarget target;
    LnvCanvas *canvas = NULL;
    LNV_REQUIRE(lnv_gpu_begin_frame(g->dev, NULL) == LNV_OK);
    memset(&target, 0, sizeof(target));
    target.size = (uint32_t)sizeof(target);
    target.texture = g->tex;
    target.load = LNV_GPU_LOAD_CLEAR;
    target.content_scale = g->scale;
    target.time_ns = g->now_ns;
    LNV_REQUIRE(lnv_render2d_begin(g->r2d, &target, &canvas) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_draw(g->ui, canvas));
    LNV_CHECK_OK(lnv_render2d_end(g->r2d, canvas, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(g->dev));
}

static void sm_g_read(SmGolden_ *g, unsigned char *out)
{
    const uint32_t pitch = (g->w * 4u + 255u) & ~255u;
    LnvGpuBufferDesc bd;
    LnvGpuBuffer rb = {0u};
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    unsigned char *raw = (unsigned char *)malloc((size_t)pitch * g->h);
    uint32_t y;
    LNV_REQUIRE(raw != NULL);
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)pitch * g->h;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(g->dev, &bd, NULL, &rb) == LNV_OK);
    memset(&reg, 0, sizeof(reg));
    reg.width = g->w;
    reg.height = g->h;
    LNV_REQUIRE(lnv_gpu_begin_frame(g->dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(g->dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, g->tex, &reg, rb, 0u, pitch);
    LNV_CHECK_OK(lnv_gpu_submit(g->dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(g->dev));
    LNV_CHECK_OK(lnv_gpu_wait_idle(g->dev));
    LNV_CHECK_OK(lnv_gpu_buffer_read(g->dev, rb, 0u, raw, (uint64_t)pitch * g->h));
    for (y = 0u; y < g->h; ++y) memcpy(out + (size_t)y * g->w * 4u, raw + (size_t)y * pitch, (size_t)g->w * 4u);
    lnv_gpu_buffer_destroy(g->dev, rb);
    free(raw);
}

/* Each in one of its states, all of them come to rest. */
static void sm_g_play_states(SmGolden_ *g)
{
    static const char *const status[] = {"paused", "playing", "loading", "failed"};
    static const float far[] = {0.0f, 40.0f, 80.0f, 80.0f, 80.0f};
    uint32_t i;
    for (i = 0u; i < 5u; ++i) sm_g_set(g, 'd', i, lnv_value_float(far[i]));
    for (i = 1u; i < 5u; ++i) sm_g_set(g, 'h', i, lnv_value_bool(true));
    for (i = 0u; i < 4u; ++i) sm_g_set(g, 'p', i, lnv_value_string(status[i], strlen(status[i])));
    for (i = 0u; i < 3u; ++i) sm_g_update(g);
    for (i = 3u; i < 5u; ++i) sm_g_set(g, 'h', i, lnv_value_bool(false));
    for (i = 0u; i < 3u; ++i) sm_g_update(g);
    LNV_CHECK_OK(lnv_node_machine_fire(g->ui, lnv_ui_find(g->ui, lnv_ui_root(g->ui), "pull4"), "refreshed"));
    for (i = 0u; i < 120u; ++i) sm_g_update(g);
}

/* Eight pixels further down in each frame, then let go 6, 3 and 1 frames before the picture. */
static void sm_g_let_go(SmGolden_ *g)
{
    static const uint32_t left[] = {6u, 3u, 1u};
    uint32_t frame, i;
    for (frame = 0u; frame < 20u; ++frame) {
        for (i = 0u; i < 3u; ++i) {
            const uint32_t end = 20u - left[i], begin = end - 11u;
            if (frame >= begin && frame < end) {
                sm_g_set(g, 'h', i, lnv_value_bool(true));
                sm_g_set(g, 'd', i, lnv_value_float(8.0f * (float)(frame - begin)));
            } else if (frame == end) {
                sm_g_set(g, 'h', i, lnv_value_bool(false));
                sm_g_set(g, 'd', i, lnv_value_float(0.0f));
            }
        }
        sm_g_update(g);
    }
}

static void sm_g_run(LnvGpuBackend backend, uint32_t mode)
{
    static const struct { const char *name; uint32_t w, h; float scale; LnvBuiltinTheme theme; } modes[2] = {
        {"ui_machine_states_125", 700u, 310u, 1.25f, LNV_BUILTIN_THEME_LIGHT}, {"ui_machine_release_100", 332u, 172u, 1.0f, LNV_BUILTIN_THEME_DARK},
    };
    const char *const bname = backend == LNV_GPU_BACKEND_D3D11 ? "d3d11" : backend == LNV_GPU_BACKEND_D3D12 ? "d3d12"
                            : backend == LNV_GPU_BACKEND_VULKAN ? "vulkan" : backend == LNV_GPU_BACKEND_METAL ? "metal" : "gles3";
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvGpuTextureDesc td = lnv_gpu_texture_desc_default();
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvLayoutInstantiateDesc id = lnv_layout_instantiate_desc_default();
    LnvLayoutLoadDesc ld = lnv_layout_load_desc_default();
    LnvLayoutDiagList *diags = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvTheme *theme = NULL;
    SmGFile_ file;
    LnvFileSystem fs;
    SmGolden_ g;
    unsigned char *rgba;
    char msg[512];
    uint32_t i;

    memset(&g, 0, sizeof(g));
    g.w = modes[mode].w;
    g.h = modes[mode].h;
    g.scale = modes[mode].scale;
    LNV_REQUIRE(lnv_context_create(NULL, &g.ctx) == LNV_OK);
    gd.backend = backend;
    gd.flags = sm_g_device_flags(backend);
    if (lnv_gpu_device_create(g.ctx, &gd, &g.dev) != LNV_OK) {
        LNV_CHECK(backend == LNV_GPU_BACKEND_GLES3 && !sm_g_env_on("LNV_TEST_GLES3_REQUIRED"));
        printf("  SKIP golden.%s.%s (no device): %s\n", bname, modes[mode].name, lnv_context_last_error(g.ctx));
        lnv_context_destroy(g.ctx);
        return;
    }
    LNV_REQUIRE(lnv_render2d_create(g.dev, NULL, &g.r2d) == LNV_OK);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = g.w;
    td.height = g.h;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(g.dev, &td, NULL, &g.tex) == LNV_OK);
    ud.render2d = g.r2d;
    LNV_REQUIRE(lnv_ui_create(g.ctx, &ud, &g.ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(g.ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_layout_enable_machines(g.ui) == LNV_OK);
    LNV_REQUIRE(lnv_theme_create_builtin(g.ctx, modes[mode].theme, NULL, &theme) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_set_theme(g.ui, theme));
    lnv_theme_release(theme);
    sm_g_icons(g.ui);
    LNV_REQUIRE(lnv_store_create(g.ctx, NULL, &g.store) == LNV_OK);
    for (i = 0u; i < 5u; ++i) {
        sm_g_set(&g, 'h', i, lnv_value_bool(false));
        sm_g_set(&g, 'd', i, lnv_value_float(0.0f));
        sm_g_set(&g, 'p', i, lnv_value_string("paused", 6u));
    }

    memset(&fs, 0, sizeof(fs));
    fs.size = (uint32_t)sizeof(fs);
    fs.open_read = sm_g_open;
    fs.read = sm_g_read_file;
    fs.file_size = sm_g_file_size;
    fs.close = sm_g_close;
    fs.user = &file;
    ld.fs = &fs;
    if (lnv_layout_load_text(g.ctx, mode == 0u ? sm_g_states : sm_g_release, strlen(mode == 0u ? sm_g_states : sm_g_release), &ld, &doc, &diags) != LNV_OK) {
        LnvLayoutDiag d;
        if (lnv_layout_diag_get(diags, 0u, &d) == LNV_OK) lnv_test_failf(__FILE__, __LINE__, "%s:%u:%u %s", d.file, d.line, d.column, d.message);
    }
    lnv_layout_diag_list_destroy(diags);
    LNV_REQUIRE(doc != NULL);
    id.model = lnv_store_model(g.store);
    LNV_REQUIRE(lnv_layout_instantiate(g.ui, doc, &id, &inst) == LNV_OK);
    sm_g_update(&g);
    sm_g_draw(&g);
    if (mode == 0u) sm_g_play_states(&g);
    else sm_g_let_go(&g);
    sm_g_draw(&g);

    rgba = (unsigned char *)malloc((size_t)g.w * g.h * 4u);
    LNV_REQUIRE(rgba != NULL);
    sm_g_read(&g, rgba);
    if (!golden_check(bname, modes[mode].name, rgba, g.w, g.h, msg, sizeof(msg))) lnv_test_failf(__FILE__, __LINE__, "%s", msg);
    free(rgba);
    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_ui_destroy(g.ui);
    lnv_store_destroy(g.store);
    lnv_gpu_texture_destroy(g.dev, g.tex);
    lnv_render2d_destroy(g.r2d);
    lnv_gpu_device_destroy(g.dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(g.ctx), 0u);
    lnv_context_destroy(g.ctx);
}

#define SM_G_SUITE(name, id)                                                   \
    static void test_sm_g_states_##name(void) { sm_g_run(id, 0u); }            \
    static void test_sm_g_release_##name(void) { sm_g_run(id, 1u); }           \
    LNV_TEST_SUITE(golden_machine_##name) = {                                  \
        {"golden." #name ".ui_machine_states_125", test_sm_g_states_##name},   \
        {"golden." #name ".ui_machine_release_100", test_sm_g_release_##name}, \
    };                                                                         \
    LNV_TEST_SUITE_COUNT(golden_machine_##name)

#if defined(LNV_GOLDEN_D3D11)
SM_G_SUITE(d3d11, LNV_GPU_BACKEND_D3D11);
#endif
#if defined(LNV_GOLDEN_D3D12)
SM_G_SUITE(d3d12, LNV_GPU_BACKEND_D3D12);
#endif
#if defined(LNV_GOLDEN_VULKAN)
SM_G_SUITE(vulkan, LNV_GPU_BACKEND_VULKAN);
#endif
#if defined(LNV_GOLDEN_METAL)
SM_G_SUITE(metal, LNV_GPU_BACKEND_METAL);
#endif
#if defined(LNV_GOLDEN_GLES3)
SM_G_SUITE(gles3, LNV_GPU_BACKEND_GLES3);
#endif
