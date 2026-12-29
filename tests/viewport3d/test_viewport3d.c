/*
 * Lunivect tests - the widget Viewport3D (T6-VAL-01, RFC-0024 section 5).
 * SPDX-License-Identifier: MIT
 *
 * The picture itself is in the golden tests (tests/golden/golden_viewport3d.c). Here: what the hand and the keys do with the camera, when the
 * scene is drawn and when it is not, and who may go first. How often it is drawn is counted with a render hook.
 */
#include "../../src/ext/viewport3d/viewport3d_internal.h"
#include "../../src/render3d/r3d_internal.h"
#include "../../src/ui/ui_internal.h"
#include "../ui/ui_gpu.h"
#include "lnv_test.h"

#include "lunivect/core/memory.h"
#include "lunivect/ui_custom.h"
#if defined(LNV_TEST_HAS_LAYOUT)
#  include "lunivect/layout.h"
#endif

#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { VT_W = 240, VT_H = 160, VT_PITCH = 1024 };
#define VT_PI 3.14159265358979f
#define VT_MS LNV_NS_PER_MS
#define VT_IDLE ((int)(LNV_V3D_IDLE_NS / VT_MS))

typedef struct VtFx_ {
    LnvTrackingAllocator track;
    LnvContext *ctx;
    LnvGpuDevice *dev;
    LnvRender2D *r2d;
    LnvRender3D *r3d;
    LnvScene3D *scene;
    LnvUi *ui;
    LnvGpuTexture tex;
    LnvGpuBuffer rb;
    uint8_t *px;
    int64_t now_ns;
    float scale;
    LnvNode page, view;
    LnvR3dMesh mesh;
    LnvR3dMaterial mat;
    LnvS3dNode box;               /* from -1 to 1 */
    uint32_t drawn;               /* times the scene was drawn in `view` */
    uint32_t buttons;             /* held */
    LnvLogSink sink;
} VtFx_;

static VtFx_ vt;
static uint32_t vt_leaks;         /* what the device had to clean up when it went */

static void vt_log(void *user, const LnvLogRecord *rec)
{
    LNV_UNUSED(user);
    if (strstr(rec->message, "leak:") != NULL) ++vt_leaks;
}


static LnvValue vt_len(float dip) { LnvValue v; memset(&v, 0, sizeof(v)); v.type = LNV_VALUE_LENGTH; v.u.length.value = dip; v.u.length.unit = LNV_UNIT_DP; return v; }
static LnvValue vt_enum(uint32_t e) { LnvValue v; memset(&v, 0, sizeof(v)); v.type = LNV_VALUE_ENUM; v.u.bits = e; return v; }
static void vt_set(LnvNode n, LnvPropId id, LnvValue v) { LNV_CHECK_OK(lnv_node_set(vt.ui, n, id, &v)); }
static void vt_controller(uint32_t c) { vt_set(vt.view, LNV_PROP_CONTROLLER, vt_enum(c)); }
static void vt_calm(bool on) { lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(vt.ui), on); }

static LnvViewport3DState_ *vt_state(LnvNode n)
{
    return (LnvViewport3DState_ *)lnv_ui_builtin_state_(vt.ui, lnv_ui_get_node_(vt.ui, n), LNV_WIDGET_VIEWPORT3D);
}

static void vt_count(LnvR3dFrame *frame, void *user)
{
    LNV_CHECK(frame != NULL);
    ++*(uint32_t *)user;
}

static void vt_place(LnvNode n, LnvRect at)
{
    vt_set(n, LNV_PROP_WIDTH, vt_len(at.w));
    vt_set(n, LNV_PROP_HEIGHT, vt_len(at.h));
    vt_set(n, LNV_PROP_ABSOLUTE_LEFT, vt_len(at.x));
    vt_set(n, LNV_PROP_ABSOLUTE_TOP, vt_len(at.y));
}

static LnvNode vt_add(LnvNode parent, LnvWidgetClassId cls, LnvRect at)
{
    LnvNode n = {0u};
    LNV_CHECK_OK(lnv_node_create(vt.ui, cls, &n));
    LNV_CHECK_OK(lnv_node_append(vt.ui, parent, n));
    if (at.w > 0.0f) vt_place(n, at);
    return n;
}

/* An unlit red box from -1 to 1. */
static void vt_box(void)
{
    static const uint16_t idx[36] = {0, 2, 1, 1, 2, 3, 4, 5, 6, 5, 7, 6, 0, 1, 4, 1, 5, 4, 2, 6, 3, 3, 6, 7, 0, 4, 2, 2, 4, 6, 1, 3, 5, 3, 7, 5};
    LnvVec3 pos[8];
    LnvR3dMeshDesc md = lnv_r3d_mesh_desc_init();
    LnvR3dMaterialDesc td = lnv_r3d_material_desc_init();
    int i;
    for (i = 0; i < 8; ++i) pos[i] = lnv_vec3((i & 1) != 0 ? 1.0f : -1.0f, (i & 2) != 0 ? 1.0f : -1.0f, (i & 4) != 0 ? 1.0f : -1.0f);
    md.vertex_count = 8u;
    md.positions = pos;
    md.index_format = LNV_R3D_INDEX_UINT16;
    md.indices = idx;
    md.index_count = 36u;
    md.flags = LNV_R3D_MESH_RETAIN_CPU_COPY;
    td.kind = LNV_R3D_MATERIAL_UNLIT;
    td.double_sided = true;
    td.base_color_factor.g = td.base_color_factor.b = 0.0f;
    LNV_CHECK_OK(lnv_r3d_mesh_create(vt.r3d, &md, &vt.mesh));
    LNV_CHECK_OK(lnv_r3d_material_create(vt.r3d, &td, &vt.mat));
    LNV_CHECK_OK(lnv_s3d_node_create(vt.scene, (LnvS3dNode){0}, "box", &vt.box));
    LNV_CHECK_OK(lnv_s3d_node_set_mesh(vt.scene, vt.box, vt.mesh, &vt.mat, 1u));
}

static bool vt_open_scaled(float scale)
{
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvContextDesc xd = lnv_context_desc_default();
    LnvGpuDeviceDesc dd = ui_test_gpu_desc();
    LnvGpuTextureDesc td = lnv_gpu_texture_desc_default();
    LnvGpuBufferDesc bd;
    memset(&vt, 0, sizeof(vt));
    vt.now_ns = 1000 * VT_MS;
    vt.scale = scale;
    LNV_CHECK_OK(lnv_tracking_allocator_init(&vt.track, NULL));
    xd.allocator = &vt.track.iface;
    vt.sink = lnv_log_sink_init();
    vt.sink.write = vt_log;
    vt.sink.min_level = LNV_LOG_ERROR;
    xd.log = &vt.sink;
    if (lnv_context_create(&xd, &vt.ctx) != LNV_OK) return false;
    if (lnv_gpu_device_create(vt.ctx, &dd, &vt.dev) != LNV_OK || lnv_render2d_create(vt.dev, NULL, &vt.r2d) != LNV_OK) return false;
    if (lnv_r3d_create(vt.dev, NULL, &vt.r3d) != LNV_OK || lnv_s3d_create(vt.r3d, NULL, &vt.scene) != LNV_OK) return false;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = VT_W;
    td.height = VT_H;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)VT_PITCH * VT_H;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_CHECK_OK(lnv_gpu_texture_create(vt.dev, &td, NULL, &vt.tex));
    LNV_CHECK_OK(lnv_gpu_buffer_create(vt.dev, &bd, NULL, &vt.rb));
    vt.px = (uint8_t *)calloc(VT_PITCH, VT_H);
    ud.render2d = vt.r2d;
    LNV_CHECK_OK(lnv_ui_create(vt.ctx, &ud, &vt.ui));
    if (vt.px == NULL || vt.ui == NULL) return false;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(vt.ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    LNV_CHECK_OK(lnv_ui_register_widget_viewport3d(vt.ui));
    vt.page = vt_add(lnv_ui_root(vt.ui), LNV_WIDGET_ABSOLUTE, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));
    vt.view = vt_add(vt.page, LNV_WIDGET_VIEWPORT3D, lnv_rect(20.0f, 10.0f, 200.0f, 100.0f));
    LNV_CHECK_OK(lnv_viewport3d_set_render_hook(vt.ui, vt.view, vt_count, &vt.drawn));
    return true;
}

/* The view is at 20, 10 and 200 x 100 DIP. It shows a red box. */
static bool vt_open(void)
{
    if (!vt_open_scaled(1.0f)) return false;
    vt_box();
    LNV_CHECK_OK(lnv_viewport3d_bind(vt.ui, vt.view, vt.scene, (LnvS3dNode){0}));
    return true;
}

static void vt_close(void)
{
    LnvAllocStats stats;
    if (vt.ui != NULL) lnv_ui_destroy(vt.ui);
    free(vt.px);
    if (vt.scene != NULL) lnv_s3d_destroy(vt.scene);
    if (vt.r3d != NULL) lnv_r3d_destroy(vt.r3d);
    if (vt.rb.id != 0u) lnv_gpu_buffer_destroy(vt.dev, vt.rb);
    if (vt.tex.id != 0u) lnv_gpu_texture_destroy(vt.dev, vt.tex);
    if (vt.r2d != NULL) lnv_render2d_destroy(vt.r2d);
    vt_leaks = 0u;
    if (vt.dev != NULL) lnv_gpu_device_destroy(vt.dev);
    LNV_CHECK_EQ_U64(vt_leaks, 0u);
    if (vt.ctx != NULL) lnv_context_destroy(vt.ctx);
    lnv_tracking_allocator_stats(&vt.track, &stats);
    LNV_CHECK_EQ_U64(stats.live_count, 0u);
    lnv_tracking_allocator_destroy(&vt.track);
    memset(&vt, 0, sizeof(vt));
}

static LnvResult vt_draw(void)
{
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    LnvResult r;
    LNV_CHECK_OK(lnv_gpu_begin_frame(vt.dev, NULL));
    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = vt.tex;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.clear_color = lnv_color8(0u, 0u, 255u, 255u);
    rt.content_scale = vt.scale;
    r = lnv_render2d_begin(vt.r2d, &rt, &canvas);
    if (r == LNV_OK) {
        r = lnv_ui_draw(vt.ui, canvas);
        if (lnv_render2d_end(vt.r2d, canvas, NULL) != LNV_OK && r == LNV_OK) r = LNV_ERR_OUT_OF_MEMORY;
    }
    memset(&reg, 0, sizeof(reg));
    reg.width = VT_W;
    reg.height = VT_H;
    if (lnv_gpu_acquire_command_buffer(vt.dev, &cmd) == LNV_OK) {
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, vt.tex, &reg, vt.rb, 0u, VT_PITCH);
        (void)lnv_gpu_submit(vt.dev, cmd);
    }
    LNV_CHECK_OK(lnv_gpu_end_frame(vt.dev));
    LNV_CHECK_OK(lnv_gpu_wait_idle(vt.dev));
    if (r == LNV_OK) LNV_CHECK_OK(lnv_gpu_buffer_read(vt.dev, vt.rb, 0u, vt.px, (uint64_t)VT_PITCH * VT_H));
    return r;
}

/* The next frame comes `ms` after the last one. */
static LnvResult vt_update(int ms)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvResult r;
    vt.now_ns += ms * VT_MS;
    fi.width = (float)VT_W / vt.scale;
    fi.height = (float)VT_H / vt.scale;
    fi.content_scale = vt.scale;
    fi.time_ns = vt.now_ns;
    r = lnv_ui_begin_frame(vt.ui, &fi);
    return r == LNV_OK ? lnv_ui_update(vt.ui) : r;
}

static void vt_frame(int ms)
{
    LNV_CHECK_OK(vt_update(ms));
    LNV_CHECK_OK(vt_draw());
}

/* Frames until nothing wants another one; how many there were. */
static int vt_settle(void)
{
    int64_t due;
    int i;
    for (i = 0; i < 400; ++i) {
        if (!lnv_ui_needs_frame(vt.ui, &due) && due > vt.now_ns + 500 * VT_MS) return i;   /* one is waited for: a new texture */
        vt_frame(16);
    }
    LNV_CHECK(false);
    return i;
}

static bool vt_red(int x, int y)
{
    const uint8_t *p = vt.px + (size_t)y * VT_PITCH + (size_t)x * 4u;
    return p[0] > 180u && p[1] < 60u && p[2] < 60u;
}

static bool vt_bare(int x, int y)   /* the window as it is where nothing is in it */
{
    const uint8_t *p = vt.px + (size_t)y * VT_PITCH + (size_t)x * 4u, *q = vt.px + (size_t)(VT_H - 1) * VT_PITCH + (size_t)(VT_W - 1) * 4u;
    return memcmp(p, q, 4u) == 0;
}

/* How many red pixels there are, and where their middle is. */
static uint32_t vt_reds(float *out_x, float *out_y)
{
    uint32_t n = 0u;
    double sx = 0.0, sy = 0.0;
    int x, y;
    for (y = 0; y < VT_H; ++y) {
        for (x = 0; x < VT_W; ++x) {
            if (!vt_red(x, y)) continue;
            ++n;
            sx += x + 0.5;
            sy += y + 0.5;
        }
    }
    if (out_x != NULL) *out_x = n > 0u ? (float)(sx / n) : 0.0f;
    if (out_y != NULL) *out_y = n > 0u ? (float)(sy / n) : 0.0f;
    return n;
}

static LnvViewport3DOrbit vt_orbit(void)
{
    LnvViewport3DOrbit o;
    memset(&o, 0, sizeof(o));
    LNV_CHECK_OK(lnv_viewport3d_get_orbit(vt.ui, vt.view, &o));
    return o;
}

/* Where a point of the scene is, in DIP of the view (0, 0 is its corner), with the camera that the application is told. */
static LnvVec2 vt_project(LnvVec3 p)
{
    LnvR3dCamera c;
    LnvVec4 v;
    float half;
    LNV_CHECK_OK(lnv_viewport3d_get_camera(vt.ui, vt.view, &c));
    v = lnv_mat4_transform(c.view, lnv_vec4(p.x, p.y, p.z, 1.0f));
    if (c.projection == LNV_R3D_PROJ_ORTHOGRAPHIC) {
        const float tall = c.ortho_height > 0.0f ? c.ortho_height : c.ortho_width / c.aspect;
        return lnv_vec2(100.0f + 100.0f * v.x / (tall * c.aspect * 0.5f), 50.0f - 50.0f * v.y / (tall * 0.5f));
    }
    half = -v.z * tanf(c.fov_y_rad * 0.5f);
    return lnv_vec2(100.0f + 100.0f * v.x / (half * c.aspect), 50.0f - 50.0f * v.y / half);
}

static bool vt_near2(LnvVec2 a, LnvVec2 b, float eps) { return fabsf(a.x - b.x) < eps && fabsf(a.y - b.y) < eps; }

/* ==== The hand =============================================================================== */

typedef struct VtPush_ {
    LnvPointerType pointer;
    LnvKeyMods mods;
    uint32_t clicks;
} VtPush_;

static VtPush_ vt_with;

/* `x`, `y` in the view. */
static void vt_push(LnvEventType type, uint64_t id, LnvPointerButton button, float x, float y)
{
    LnvEvent e;
    memset(&e, 0, sizeof(e));
    e.type = type;
    e.timestamp_ns = vt.now_ns;
    e.u.pointer.pointer_type = vt_with.pointer;
    e.u.pointer.pointer_id = id;
    e.u.pointer.x = 20.0f + x;
    e.u.pointer.y = 10.0f + y;
    e.u.pointer.mods = vt_with.mods;
    e.u.pointer.pressure = 0.5f;
    if (type == LNV_EVENT_POINTER_DOWN) vt.buttons |= (uint32_t)LNV_BUTTON_MASK(button);
    if (type == LNV_EVENT_POINTER_UP) vt.buttons = 0u;
    e.u.pointer.button = type == LNV_EVENT_POINTER_MOVE ? LNV_BUTTON_NONE : button;
    e.u.pointer.buttons = vt.buttons;
    e.u.pointer.clicks = vt_with.clicks > 0u ? vt_with.clicks : 1u;
    LNV_CHECK_OK(lnv_ui_push_event(vt.ui, &e));
}

/* Drags slowly and stops before letting go, so that nothing slides on. */
static void vt_drag(LnvPointerButton button, float x0, float y0, float x1, float y1)
{
    int i;
    vt_push(LNV_EVENT_POINTER_DOWN, 0u, button, x0, y0);
    vt_frame(16);
    for (i = 1; i <= 8; ++i) {
        vt_push(LNV_EVENT_POINTER_MOVE, 0u, button, x0 + (x1 - x0) * (float)i / 8.0f, y0 + (y1 - y0) * (float)i / 8.0f);
        vt_frame(16);
    }
    vt_frame(200);
    vt_push(LNV_EVENT_POINTER_UP, 0u, button, x1, y1);
    vt_frame(16);
    (void)vt_settle();
}

static void vt_wheel(float notches, bool precise, float x, float y)
{
    LnvEvent e;
    memset(&e, 0, sizeof(e));
    e.type = LNV_EVENT_POINTER_WHEEL;
    e.timestamp_ns = vt.now_ns;
    e.u.pointer.x = 20.0f + x;
    e.u.pointer.y = 10.0f + y;
    e.u.pointer.wheel_y = notches;
    e.u.pointer.wheel_flags = precise ? LNV_WHEEL_PRECISE : 0u;
    LNV_CHECK_OK(lnv_ui_push_event(vt.ui, &e));
    vt_frame(16);
}

static void vt_key(LnvKey key, LnvKeyMods mods)
{
    LnvEvent e;
    memset(&e, 0, sizeof(e));
    e.type = LNV_EVENT_KEY_DOWN;
    e.timestamp_ns = vt.now_ns;
    e.u.key.key = key;
    e.u.key.mods = mods;
    LNV_CHECK_OK(lnv_ui_push_event(vt.ui, &e));
    vt_frame(16);
}

/* A drag to the right turns the box to the right: the camera goes left around it. Over the whole height it is half a turn. */
static void test_v3d_turns(void)
{
    LnvViewport3DOrbit o, was;
    if (!vt_open()) { vt_close(); return; }
    vt_frame(0);
    was = vt_orbit();
    LNV_CHECK_NEAR(was.yaw_rad, VT_PI / 6.0f, 1e-5f);
    vt_drag(LNV_BUTTON_LEFT, 50.0f, 50.0f, 75.0f, 50.0f);
    o = vt_orbit();
    LNV_CHECK_NEAR(o.yaw_rad, was.yaw_rad - VT_PI / 4.0f, 1e-3f);
    LNV_CHECK_NEAR(o.pitch_rad, was.pitch_rad, 1e-5f);
    LNV_CHECK_NEAR(o.distance, was.distance, 1e-4f);
    LNV_CHECK_NEAR(o.target.x, was.target.x, 1e-5f);
    vt_drag(LNV_BUTTON_LEFT, 50.0f, 20.0f, 50.0f, 30.0f);          /* the top comes nearer: from above */
    LNV_CHECK_NEAR(vt_orbit().pitch_rad, was.pitch_rad + VT_PI / 10.0f, 1e-3f);
    vt_drag(LNV_BUTTON_LEFT, 50.0f, 10.0f, 50.0f, 95.0f);          /* not over the top */
    LNV_CHECK_NEAR(vt_orbit().pitch_rad, 89.0f * VT_PI / 180.0f, 1e-4f);
    vt_drag(LNV_BUTTON_LEFT, 50.0f, 500.0f - 400.0f - 2.0f, 50.0f, -200.0f);
    LNV_CHECK_NEAR(vt_orbit().pitch_rad, -89.0f * VT_PI / 180.0f, 1e-4f);

    /* A click with a hand that shakes does nothing. */
    was = vt_orbit();
    vt_push(LNV_EVENT_POINTER_DOWN, 0u, LNV_BUTTON_LEFT, 50.0f, 50.0f);
    vt_push(LNV_EVENT_POINTER_MOVE, 0u, LNV_BUTTON_LEFT, 51.0f, 50.0f);
    vt_push(LNV_EVENT_POINTER_UP, 0u, LNV_BUTTON_LEFT, 51.0f, 50.0f);
    vt_frame(16);
    o = vt_orbit();
    LNV_CHECK(o.yaw_rad == was.yaw_rad && o.pitch_rad == was.pitch_rad);

    /* With `none` nothing moves. */
    vt_controller(LNV_PROP_CONTROLLER_NONE);
    vt_drag(LNV_BUTTON_LEFT, 50.0f, 50.0f, 90.0f, 50.0f);
    vt_drag(LNV_BUTTON_RIGHT, 50.0f, 50.0f, 90.0f, 50.0f);
    vt_wheel(1.0f, false, 50.0f, 50.0f);
    o = vt_orbit();
    LNV_CHECK(o.yaw_rad == was.yaw_rad && o.target.x == was.target.x && o.distance == was.distance);
    vt_close();
}

/* What was under the pointer stays under it. */
static void test_v3d_pans(void)
{
    static const LnvPointerButton buttons[4] = {LNV_BUTTON_RIGHT, LNV_BUTTON_MIDDLE, LNV_BUTTON_LEFT, LNV_BUTTON_LEFT};
    int i;
    if (!vt_open()) { vt_close(); return; }
    vt_frame(0);
    LNV_CHECK(vt_near2(vt_project(lnv_vec3(0.0f, 0.0f, 0.0f)), lnv_vec2(100.0f, 50.0f), 0.01f));
    for (i = 0; i < 4; ++i) {
        const LnvViewport3DOrbit was = vt_orbit();
        const LnvVec3 there = was.target;
        LnvViewport3DOrbit o;
        vt_with.mods = i == 2 ? LNV_MOD_SHIFT : 0u;
        if (i == 3) vt_controller(LNV_PROP_CONTROLLER_PAN_ZOOM);
        vt_drag(buttons[i], 100.0f, 50.0f, 130.0f, 35.0f);
        vt_with.mods = 0u;
        o = vt_orbit();
        LNV_CHECK(vt_near2(vt_project(there), lnv_vec2(130.0f, 35.0f), 0.05f));
        LNV_CHECK(o.yaw_rad == was.yaw_rad && o.pitch_rad == was.pitch_rad && o.distance == was.distance);
    }
    vt_close();
}

static void test_v3d_zooms(void)
{
    LnvViewport3DOrbit o, was;
    LnvVec3 there;
    int i;
    if (!vt_open()) { vt_close(); return; }
    vt_frame(0);
    was = vt_orbit();
    LNV_CHECK_NEAR(was.min_distance, sqrtf(3.0f) * 0.01f, 1e-5f);
    LNV_CHECK_NEAR(was.max_distance, sqrtf(3.0f) * 100.0f, 0.01f);
    vt_wheel(1.0f, false, 30.0f, 30.0f);                            /* in steps that the eye can follow */
    LNV_CHECK(vt_orbit().distance > was.distance / 1.15f);
    (void)vt_settle();
    o = vt_orbit();
    LNV_CHECK_NEAR(o.distance, was.distance / 1.15f, 1e-4f);
    LNV_CHECK_NEAR(o.target.x, was.target.x, 1e-5f);                /* wherever the pointer is */
    vt_wheel(-1.0f, false, 30.0f, 30.0f);
    vt_wheel(-1.0f, false, 30.0f, 30.0f);                           /* before the first one is over */
    (void)vt_settle();
    LNV_CHECK_NEAR(vt_orbit().distance, was.distance * 1.15f, 1e-3f);
    vt_wheel(0.5f, true, 30.0f, 30.0f);                             /* a touchpad is followed at once */
    LNV_CHECK_NEAR(vt_orbit().distance, was.distance * 1.15f / powf(1.15f, 0.5f), 1e-3f);
    for (i = 0; i < 40; ++i) vt_wheel(30.0f, true, 30.0f, 30.0f);
    LNV_CHECK_NEAR(vt_orbit().distance, was.min_distance, 1e-4f);
    for (i = 0; i < 40; ++i) vt_wheel(-30.0f, true, 30.0f, 30.0f);
    LNV_CHECK_NEAR(vt_orbit().distance, was.max_distance, 0.05f);

    /* panZoom: towards the pointer. */
    vt_controller(LNV_PROP_CONTROLLER_PAN_ZOOM);
    o = was;
    o.target = lnv_vec3(0.0f, 0.0f, 0.0f);
    o.yaw_rad = o.pitch_rad = 0.0f;
    LNV_CHECK_OK(lnv_viewport3d_set_orbit(vt.ui, vt.view, &o, false));
    vt_frame(16);
    there = lnv_vec3(1.0f, -0.5f, 0.0f);
    {
        const LnvVec2 at = vt_project(there);
        LNV_CHECK(at.x > 110.0f && at.y > 55.0f);
        vt_wheel(3.0f, false, at.x, at.y);
        LNV_CHECK(vt_near2(vt_project(there), at, 0.05f));          /* also on the way */
        (void)vt_settle();
        LNV_CHECK(vt_near2(vt_project(there), at, 0.05f));
        LNV_CHECK_NEAR(vt_orbit().distance, o.distance / powf(1.15f, 3.0f), 1e-3f);
    }
    vt_close();
}

static void test_v3d_keys(void)
{
    const float ten = 10.0f * VT_PI / 180.0f;
    LnvViewport3DOrbit o, was;
    if (!vt_open()) { vt_close(); return; }
    vt_frame(0);
    LNV_CHECK_OK(lnv_node_focus(vt.ui, vt.view, LNV_FOCUS_TAB));
    (void)vt_settle();
    was = vt_orbit();
    vt_key(LNV_KEY_RIGHT, 0u);
    vt_key(LNV_KEY_RIGHT, 0u);                                       /* counts from where the first one goes */
    (void)vt_settle();
    LNV_CHECK_NEAR(vt_orbit().yaw_rad, was.yaw_rad - 2.0f * ten, 1e-4f);
    vt_key(LNV_KEY_LEFT, 0u);
    vt_key(LNV_KEY_UP, 0u);
    (void)vt_settle();
    o = vt_orbit();
    LNV_CHECK_NEAR(o.yaw_rad, was.yaw_rad - ten, 1e-4f);
    LNV_CHECK_NEAR(o.pitch_rad, was.pitch_rad - ten, 1e-4f);
    vt_key((LnvKey)'=', LNV_MOD_SHIFT);
    (void)vt_settle();
    LNV_CHECK_NEAR(vt_orbit().distance, was.distance / 1.25f, 1e-3f);
    vt_key((LnvKey)'-', 0u);
    vt_key(LNV_KEY_FROM_SCANCODE(86u), 0u);
    (void)vt_settle();
    LNV_CHECK_NEAR(vt_orbit().distance, was.distance * 1.25f, 1e-3f);
    vt_key(LNV_KEY_HOME, 0u);
    (void)vt_settle();
    o = vt_orbit();
    LNV_CHECK_NEAR(o.yaw_rad, was.yaw_rad, 1e-4f);
    LNV_CHECK_NEAR(o.pitch_rad, was.pitch_rad, 1e-4f);
    LNV_CHECK_NEAR(o.distance, was.distance, 1e-3f);

    /* With Shift the view moves, as something that scrolls: what is there goes the other way. */
    vt_key(LNV_KEY_RIGHT, LNV_MOD_SHIFT);
    (void)vt_settle();
    LNV_CHECK(vt_near2(vt_project(was.target), lnv_vec2(90.0f, 50.0f), 0.05f));
    vt_key(LNV_KEY_DOWN, LNV_MOD_SHIFT);
    (void)vt_settle();
    LNV_CHECK(vt_near2(vt_project(was.target), lnv_vec2(90.0f, 40.0f), 0.05f));

    /* Not ours: with Ctrl, and without the focus. */
    o = vt_orbit();
    vt_key(LNV_KEY_LEFT, LNV_MOD_CTRL);
    (void)vt_settle();
    LNV_CHECK(vt_orbit().yaw_rad == o.yaw_rad);

    /* Around and around: the number stays small. */
    {
        int i;
        for (i = 0; i < 40; ++i) vt_key(LNV_KEY_LEFT, 0u);
        (void)vt_settle();
        LNV_CHECK(fabsf(vt_orbit().yaw_rad) <= VT_PI + 1e-3f);
        LNV_CHECK_NEAR(remainderf(vt_orbit().yaw_rad - (o.yaw_rad + 40.0f * ten), 2.0f * VT_PI), 0.0f, 1e-3f);
    }
    vt_close();
}

/* A double click goes back to what was set last. */
static void test_v3d_home(void)
{
    LnvViewport3DOrbit o, was;
    LnvR3dCamera cam = lnv_r3d_camera_init(), now;
    int i;
    if (!vt_open()) { vt_close(); return; }
    vt_frame(0);
    memset(&o, 0, sizeof(o));
    o.target = lnv_vec3(0.5f, 0.25f, 0.0f);
    o.distance = 7.0f;
    o.yaw_rad = 1.0f;
    o.pitch_rad = 0.5f;
    LNV_CHECK_OK(lnv_viewport3d_set_orbit(vt.ui, vt.view, &o, false));
    vt_drag(LNV_BUTTON_LEFT, 50.0f, 50.0f, 90.0f, 60.0f);
    vt_drag(LNV_BUTTON_RIGHT, 50.0f, 50.0f, 90.0f, 60.0f);
    LNV_CHECK(fabsf(vt_orbit().yaw_rad - 1.0f) > 0.5f);
    vt_with.clicks = 2u;
    vt_push(LNV_EVENT_POINTER_DOWN, 0u, LNV_BUTTON_LEFT, 50.0f, 50.0f);
    vt_push(LNV_EVENT_POINTER_UP, 0u, LNV_BUTTON_LEFT, 50.0f, 50.0f);
    vt_with.clicks = 0u;
    vt_frame(16);
    vt_frame(100);
    LNV_CHECK(fabsf(vt_orbit().yaw_rad - 1.0f) > 1e-3f);             /* on the way */
    (void)vt_settle();
    was = vt_orbit();
    LNV_CHECK_NEAR(was.yaw_rad, 1.0f, 1e-5f);
    LNV_CHECK_NEAR(was.target.x, 0.5f, 1e-5f);
    LNV_CHECK_NEAR(was.distance, 7.0f, 1e-4f);

    /* A camera with a roll comes back with it, and its lens too. */
    cam.view = lnv_r3d_mat4_look_at(lnv_vec3(0.0f, 0.0f, 6.0f), lnv_vec3(0.0f, 0.0f, 0.0f), lnv_vec3(1.0f, 1.0f, 0.0f));
    cam.fov_y_rad = 0.5f;
    LNV_CHECK_OK(lnv_viewport3d_set_camera(vt.ui, vt.view, &cam));
    LNV_CHECK_OK(lnv_viewport3d_get_camera(vt.ui, vt.view, &now));
    LNV_CHECK(memcmp(&now.view, &cam.view, sizeof(cam.view)) == 0);
    LNV_CHECK_NEAR(now.aspect, 2.0f, 1e-5f);
    LNV_CHECK_NEAR(vt_orbit().distance, 6.0f, 1e-4f);
    LNV_CHECK_NEAR(vt_orbit().yaw_rad, 0.0f, 1e-5f);
    vt_drag(LNV_BUTTON_LEFT, 50.0f, 50.0f, 90.0f, 50.0f);
    LNV_CHECK_NEAR(vt_orbit().distance, 6.0f, 1e-4f);
    LNV_CHECK_OK(lnv_node_focus(vt.ui, vt.view, LNV_FOCUS_TAB));
    vt_key(LNV_KEY_HOME, 0u);
    (void)vt_settle();
    LNV_CHECK_OK(lnv_viewport3d_get_camera(vt.ui, vt.view, &now));
    for (i = 0; i < 16; ++i) LNV_CHECK_NEAR(now.view.m[i], cam.view.m[i], 1e-5f);
    LNV_CHECK_NEAR(now.fov_y_rad, 0.5f, 1e-6f);

    /* A parallel projection: the wheel makes what is in view smaller. */
    cam = lnv_r3d_camera_init();
    cam.projection = LNV_R3D_PROJ_ORTHOGRAPHIC;
    cam.ortho_width = 8.0f;
    cam.view = lnv_r3d_mat4_look_at(lnv_vec3(0.0f, 0.0f, 6.0f), lnv_vec3(0.0f, 0.0f, 0.0f), lnv_vec3(0.0f, 1.0f, 0.0f));
    LNV_CHECK_OK(lnv_viewport3d_set_camera(vt.ui, vt.view, &cam));
    vt_wheel(1.0f, true, 50.0f, 50.0f);
    LNV_CHECK_OK(lnv_viewport3d_get_camera(vt.ui, vt.view, &now));
    LNV_CHECK_NEAR(now.ortho_width, 8.0f / 1.15f, 1e-3f);
    vt_drag(LNV_BUTTON_RIGHT, 100.0f, 50.0f, 120.0f, 40.0f);
    LNV_CHECK(vt_near2(vt_project(lnv_vec3(0.0f, 0.0f, 0.0f)), lnv_vec2(120.0f, 40.0f), 0.05f));
    {
        LnvR3dBounds b;
        b.min = lnv_vec3(-2.0f, -1.0f, -1.0f);
        b.max = lnv_vec3(2.0f, 1.0f, 1.0f);
        LNV_CHECK_OK(lnv_viewport3d_fit_bounds(vt.ui, vt.view, b, false));
        LNV_CHECK_OK(lnv_viewport3d_get_camera(vt.ui, vt.view, &now));
        LNV_CHECK_NEAR(now.ortho_width / 2.0f, 2.0f * 1.05f * sqrtf(6.0f), 1e-3f);
    }
    vt_close();
}

/* What the hand threw goes on for a moment. */
static void test_v3d_glides(void)
{
    int pass;
    for (pass = 0; pass < 4; ++pass) {   /* thrown; held still before letting go; less motion; caught by the next press */
        LnvViewport3DOrbit at_up, o;
        int i, frames;
        if (!vt_open()) { vt_close(); return; }
        vt_calm(pass == 2);
        vt_frame(0);
        vt_push(LNV_EVENT_POINTER_DOWN, 0u, LNV_BUTTON_LEFT, 40.0f, 50.0f);
        vt_frame(16);
        for (i = 1; i <= 6; ++i) {
            vt_push(LNV_EVENT_POINTER_MOVE, 0u, LNV_BUTTON_LEFT, 40.0f + 8.0f * (float)i, 50.0f);
            vt_frame(16);
        }
        if (pass == 1) vt_frame(100);
        vt_push(LNV_EVENT_POINTER_UP, 0u, LNV_BUTTON_LEFT, 88.0f, 50.0f);
        vt_frame(0);
        at_up = vt_orbit();
        if (pass == 3) {
            vt_frame(16);
            vt_frame(16);
            vt_push(LNV_EVENT_POINTER_DOWN, 0u, LNV_BUTTON_LEFT, 88.0f, 50.0f);
            vt_frame(16);
            o = vt_orbit();
            LNV_CHECK(remainderf(at_up.yaw_rad - o.yaw_rad, 2.0f * VT_PI) > 0.05f);
            vt_frame(16);
            LNV_CHECK(vt_orbit().yaw_rad == o.yaw_rad);
            vt_push(LNV_EVENT_POINTER_UP, 0u, LNV_BUTTON_LEFT, 88.0f, 50.0f);
            vt_frame(16);
            LNV_CHECK(vt_orbit().yaw_rad == o.yaw_rad);
        } else {
            frames = vt_settle();
            o = vt_orbit();
            if (pass == 0) {
                /* 500 DIP per second with a time constant of 0.15 s: 75 DIP more, not quite as the last of the speed is cut off */
                const float more = remainderf(at_up.yaw_rad - o.yaw_rad, 2.0f * VT_PI) * 100.0f / VT_PI;
                LNV_CHECK(more > 55.0f && more < 76.0f);
                LNV_CHECK(frames > 20 && frames < 60);
            } else {
                LNV_CHECK(o.yaw_rad == at_up.yaw_rad && frames <= 1);
            }
        }
        vt_close();
    }
}

/* `animate`: a quarter of a second, the short way round; at once if there is to be less motion. */
static void test_v3d_animate(void)
{
    LnvViewport3DOrbit o;
    if (!vt_open()) { vt_close(); return; }
    vt_frame(0);
    o = vt_orbit();
    o.min_distance = o.max_distance = 0.0f;
    o.yaw_rad = 170.0f * VT_PI / 180.0f;
    LNV_CHECK_OK(lnv_viewport3d_set_orbit(vt.ui, vt.view, &o, false));
    vt_frame(16);
    o.yaw_rad = -170.0f * VT_PI / 180.0f;
    o.distance *= 2.0f;
    vt.now_ns += 5000 * VT_MS;                                       /* nothing was drawn for a while: it begins with the next frame */
    LNV_CHECK_OK(lnv_viewport3d_set_orbit(vt.ui, vt.view, &o, true));
    LNV_CHECK_NEAR(vt_orbit().distance, o.distance * 0.5f, 1e-4f);
    vt_frame(16);
    LNV_CHECK_NEAR(vt_orbit().distance, o.distance * 0.5f, 1e-4f);
    vt_frame(100);
    LNV_CHECK(vt_orbit().distance > o.distance * 0.6f && vt_orbit().distance < o.distance * 0.99f);
    LNV_CHECK(vt_orbit().yaw_rad > 170.0f * VT_PI / 180.0f && vt_orbit().yaw_rad < 190.0f * VT_PI / 180.0f);
    vt_frame(150);
    LNV_CHECK_NEAR(vt_orbit().distance, o.distance, 1e-4f);
    LNV_CHECK_NEAR(vt_orbit().yaw_rad, o.yaw_rad, 1e-4f);
    LNV_CHECK(vt_settle() <= 1);
    vt_calm(true);
    o.distance = 3.0f;
    LNV_CHECK_OK(lnv_viewport3d_set_orbit(vt.ui, vt.view, &o, true));
    LNV_CHECK_NEAR(vt_orbit().distance, 3.0f, 1e-5f);
    vt_close();
}

/* One finger turns the view although it is in something that scrolls; two zoom and move it. */
static void test_v3d_fingers(void)
{
    LnvNode scroll, tall, view;
    LnvViewport3DOrbit o, was;
    LnvValue v;
    int pass, i;
    for (pass = 0; pass < 2; ++pass) {
        if (!vt_open()) { vt_close(); return; }
        lnv_node_destroy(vt.ui, vt.view);
        scroll = vt_add(vt.page, LNV_WIDGET_SCROLL_VIEW, lnv_rect(20.0f, 10.0f, 200.0f, 100.0f));
        tall = vt_add(scroll, LNV_WIDGET_ABSOLUTE, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));
        vt_set(tall, LNV_PROP_WIDTH, vt_len(200.0f));
        vt_set(tall, LNV_PROP_HEIGHT, vt_len(400.0f));
        view = vt.view = vt_add(tall, LNV_WIDGET_VIEWPORT3D, lnv_rect(0.0f, 0.0f, 200.0f, 100.0f));
        LNV_CHECK_OK(lnv_viewport3d_bind(vt.ui, view, vt.scene, (LnvS3dNode){0}));
        if (pass == 1) vt_controller(LNV_PROP_CONTROLLER_NONE);
        vt_frame(0);
        was = vt_orbit();
        vt_with.pointer = LNV_POINTER_TOUCH;
        vt_push(LNV_EVENT_POINTER_DOWN, 7u, LNV_BUTTON_LEFT, 100.0f, 80.0f);
        vt_frame(16);
        for (i = 1; i <= 5; ++i) {
            vt_push(LNV_EVENT_POINTER_MOVE, 7u, LNV_BUTTON_LEFT, 100.0f, 80.0f - 10.0f * (float)i);
            vt_frame(16);
        }
        vt_frame(300);
        vt_push(LNV_EVENT_POINTER_UP, 7u, LNV_BUTTON_LEFT, 100.0f, 30.0f);
        vt_frame(16);
        (void)vt_settle();
        o = vt_orbit();
        memset(&v, 0, sizeof(v));
        LNV_CHECK_OK(lnv_node_get(vt.ui, scroll, LNV_PROP_SCROLL_OFFSET, &v));
        if (pass == 0) {
            LNV_CHECK_NEAR(o.pitch_rad, was.pitch_rad - VT_PI * 0.5f, 0.1f);
            LNV_CHECK(v.u.vec2.y == 0.0f);
            /* Two fingers, 40 apart: they part to 80 and move 30 to the right. It starts when they are 45 apart. */
            was = o;
            vt_push(LNV_EVENT_POINTER_DOWN, 8u, LNV_BUTTON_LEFT, 80.0f, 50.0f);
            vt_push(LNV_EVENT_POINTER_DOWN, 9u, LNV_BUTTON_LEFT, 120.0f, 50.0f);
            vt_frame(16);
            for (i = 1; i <= 8; ++i) {
                vt_push(LNV_EVENT_POINTER_MOVE, 8u, LNV_BUTTON_LEFT, 80.0f + (float)i * 10.0f / 8.0f, 50.0f);
                vt_push(LNV_EVENT_POINTER_MOVE, 9u, LNV_BUTTON_LEFT, 120.0f + (float)i * 50.0f / 8.0f, 50.0f);
                vt_frame(16);
            }
            o = vt_orbit();
            LNV_CHECK_NEAR(o.distance, was.distance * 45.0f / 80.0f, was.distance * 0.01f);
            LNV_CHECK_NEAR(o.yaw_rad, was.yaw_rad, 0.02f);
            LNV_CHECK(vt_project(was.target).x > 125.0f);
            vt_push(LNV_EVENT_POINTER_UP, 8u, LNV_BUTTON_LEFT, 90.0f, 50.0f);
            vt_push(LNV_EVENT_POINTER_UP, 9u, LNV_BUTTON_LEFT, 170.0f, 50.0f);
            vt_frame(16);
            LNV_CHECK(vt_settle() <= 1);
            /* The second one comes when the first turns it already: the same, and it does not turn any more. */
            vt_push(LNV_EVENT_POINTER_DOWN, 8u, LNV_BUTTON_LEFT, 100.0f, 50.0f);
            vt_frame(16);
            for (i = 1; i <= 5; ++i) {
                vt_push(LNV_EVENT_POINTER_MOVE, 8u, LNV_BUTTON_LEFT, 100.0f - 8.0f * (float)i, 50.0f);
                vt_frame(16);
            }
            LNV_CHECK(fabsf(remainderf(vt_orbit().yaw_rad - o.yaw_rad, 2.0f * VT_PI)) > 0.5f);
            was = vt_orbit();
            vt_push(LNV_EVENT_POINTER_DOWN, 9u, LNV_BUTTON_LEFT, 100.0f, 50.0f);
            for (i = 1; i <= 8; ++i) {
                vt_push(LNV_EVENT_POINTER_MOVE, 9u, LNV_BUTTON_LEFT, 100.0f + 5.0f * (float)i, 50.0f);
                vt_frame(16);
            }
            o = vt_orbit();
            LNV_CHECK_NEAR(o.distance, was.distance * 45.0f / 80.0f, was.distance * 0.01f);
            LNV_CHECK_NEAR(o.yaw_rad, was.yaw_rad, 0.02f);
            vt_push(LNV_EVENT_POINTER_UP, 8u, LNV_BUTTON_LEFT, 60.0f, 50.0f);
            vt_push(LNV_EVENT_POINTER_UP, 9u, LNV_BUTTON_LEFT, 140.0f, 50.0f);
            vt_frame(16);
            LNV_CHECK(vt_settle() <= 1);
        } else {
            LNV_CHECK(o.pitch_rad == was.pitch_rad);
            LNV_CHECK(v.u.vec2.y > 30.0f);
        }
        vt_with.pointer = LNV_POINTER_MOUSE;
        vt_close();
    }
}

static uint32_t vt_menus;

static void vt_menu(LnvUi *ui, LnvUiEvent *event, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(user);
    if (((const LnvClickEventArgs *)event->args)->button == LNV_BUTTON_RIGHT) ++vt_menus;
}

/* The right button moves the view, and only if it did not the application hears a click: there it opens its menu. */
/* What docs/guides/03-ui-and-themes.md §3.22 says about finding what is under the mouse. */
static void test_v3d_ray(void)
{
    LnvViewport3DOrbit o;
    const LnvVec2 at = {40.0f, 30.0f};                               /* in the view */
    LnvR3dCamera c;
    LnvVec3 d, from, way, p;
    LnvVec2 back;
    float tall, *f = &from.x, *w = &way.x;
    int i;
    if (!vt_open()) { vt_close(); return; }
    vt_frame(0);
    o = vt_orbit();
    o.target = lnv_vec3(0.3f, -0.2f, 0.7f);
    o.yaw_rad = 2.0f;
    LNV_CHECK_OK(lnv_viewport3d_set_orbit(vt.ui, vt.view, &o, false));
    vt_frame(16);
    LNV_CHECK_OK(lnv_viewport3d_get_camera(vt.ui, vt.view, &c));
    tall = tanf(c.fov_y_rad * 0.5f);
    d = lnv_vec3((2.0f * at.x / 200.0f - 1.0f) * tall * c.aspect, (1.0f - 2.0f * at.y / 100.0f) * tall, -1.0f);
    for (i = 0; i < 3; ++i) {
        const float *m = &c.view.m[i * 4];
        w[i] = m[0] * d.x + m[1] * d.y + m[2] * d.z;
        f[i] = -(m[0] * c.view.m[12] + m[1] * c.view.m[13] + m[2] * c.view.m[14]);
    }
    LNV_CHECK_NEAR(lnv_vec3_length(lnv_vec3_sub(o.target, from)), o.distance, 1e-3f);
    p = lnv_vec3_add(from, lnv_vec3_scale(way, 3.0f));
    back = vt_project(p);
    LNV_CHECK_NEAR(back.x, at.x, 0.05f);
    LNV_CHECK_NEAR(back.y, at.y, 0.05f);
    vt_close();
}

static void test_v3d_right_click(void)
{
    LnvSubscription sub;
    if (!vt_open()) { vt_close(); return; }
    vt_menus = 0u;
    LNV_CHECK_OK(lnv_node_on(vt.ui, vt.view, LNV_UI_EVENT_CLICK, 0u, vt_menu, NULL, &sub));
    vt_frame(0);
    vt_drag(LNV_BUTTON_RIGHT, 50.0f, 50.0f, 90.0f, 60.0f);
    LNV_CHECK_EQ_U64(vt_menus, 0u);
    vt_push(LNV_EVENT_POINTER_DOWN, 0u, LNV_BUTTON_RIGHT, 50.0f, 50.0f);
    vt_push(LNV_EVENT_POINTER_UP, 0u, LNV_BUTTON_RIGHT, 50.0f, 50.0f);
    vt_frame(16);
    LNV_CHECK_EQ_U64(vt_menus, 1u);
    vt_close();
}

/* ==== What is in view ======================================================================== */

static bool vt_box_in_view(void)
{
    int i;
    for (i = 0; i < 8; ++i) {
        const LnvVec2 p = vt_project(lnv_vec3((i & 1) != 0 ? 1.0f : -1.0f, (i & 2) != 0 ? 1.0f : -1.0f, (i & 4) != 0 ? 1.0f : -1.0f));
        if (!(p.x >= 0.0f && p.x <= 200.0f && p.y >= 0.0f && p.y <= 100.0f)) return false;   /* vt_project counts in 200 x 100 */
    }
    return true;
}

static void test_v3d_fits(void)
{
    LnvR3dBounds far_away;
    LnvViewport3DOrbit o;
    if (!vt_open()) { vt_close(); return; }
    /* Nothing in the scene yet: it waits. */
    LNV_CHECK_OK(lnv_s3d_node_set_visible(vt.scene, vt.box, false));
    vt_frame(0);
    LNV_CHECK_EQ_INT(vt_state(vt.view)->start, LNV_V3D_START_NONE_);
    LNV_CHECK_OK(lnv_s3d_node_set_visible(vt.scene, vt.box, true));
    vt_frame(16);
    LNV_CHECK_EQ_INT(vt_state(vt.view)->start, LNV_V3D_START_AUTO_);
    LNV_CHECK(vt_box_in_view());
    LNV_CHECK(vt_reds(NULL, NULL) > 200u);
    /* Tall and narrow: the width counts. */
    vt_place(vt.view, lnv_rect(0.0f, 0.0f, 30.0f, 150.0f));
    vt_frame(16);
    LNV_CHECK(vt_box_in_view());
    o = vt_orbit();
    LNV_CHECK_NEAR(o.distance, 1.05f * sqrtf(3.0f) / sinf(atanf(tanf(VT_PI / 8.0f) * 0.2f)), 0.01f);
    /* Once it has been moved by hand it stays as it is, */
    vt_place(vt.view, lnv_rect(20.0f, 10.0f, 200.0f, 100.0f));
    vt_frame(200);
    vt_wheel(-1.0f, true, 100.0f, 50.0f);
    o = vt_orbit();
    vt_place(vt.view, lnv_rect(20.0f, 10.0f, 50.0f, 100.0f));
    vt_frame(200);
    LNV_CHECK(vt_orbit().distance == o.distance);
    /* until it is fitted again. */
    LNV_CHECK_OK(lnv_node_focus(vt.ui, vt.view, LNV_FOCUS_TAB));
    vt_key(LNV_KEY_HOME, 0u);
    (void)vt_settle();
    LNV_CHECK(vt_box_in_view());
    vt_place(vt.view, lnv_rect(20.0f, 10.0f, 200.0f, 100.0f));
    vt_frame(200);
    LNV_CHECK_NEAR(vt_orbit().distance, 1.05f * sqrtf(3.0f) / sinf(VT_PI / 8.0f), 1e-3f);

    /* A box of the application, before the view has a size. */
    far_away.min = lnv_vec3(99.0f, -1.0f, -1.0f);
    far_away.max = lnv_vec3(101.0f, 1.0f, 1.0f);
    {
        const LnvNode view = vt_add(vt.page, LNV_WIDGET_VIEWPORT3D, lnv_rect(0.0f, 0.0f, 20.0f, 80.0f));
        LNV_CHECK_OK(lnv_viewport3d_fit_bounds(vt.ui, view, far_away, true));
        LNV_CHECK_OK(lnv_viewport3d_bind(vt.ui, view, vt.scene, (LnvS3dNode){0}));
        vt_frame(16);
        LNV_CHECK_OK(lnv_viewport3d_get_orbit(vt.ui, view, &o));
        LNV_CHECK_NEAR(o.target.x, 100.0f, 1e-3f);
        LNV_CHECK_NEAR(o.distance, 1.05f * sqrtf(3.0f) / sinf(atanf(tanf(VT_PI / 8.0f) * 0.25f)), 0.01f);
    }
    /* Another scene: all of that one. What the application has set stays. */
    LNV_CHECK_OK(lnv_viewport3d_bind(vt.ui, vt.view, NULL, (LnvS3dNode){0}));
    vt_frame(16);
    LNV_CHECK_EQ_INT(vt_state(vt.view)->start, LNV_V3D_START_NONE_);
    LNV_CHECK(vt_bare(120, 60));
    vt_close();
}

/* Looking through a node of the scene: the hand moves nothing, and when it goes the view has its own camera again. */
static void test_v3d_camera_of_the_scene(void)
{
    LnvS3dNode eye = {0};
    LnvS3dTransform t = lnv_s3d_transform_init();
    LnvR3dCamera cam = lnv_r3d_camera_init(), now;
    float x = 0.0f, was;
    if (!vt_open()) { vt_close(); return; }
    LNV_CHECK_OK(lnv_s3d_node_create(vt.scene, (LnvS3dNode){0}, "eye", &eye));
    t.translation = lnv_vec3(1.0f, 0.0f, 8.0f);
    LNV_CHECK_OK(lnv_s3d_node_set_trs(vt.scene, eye, &t));
    cam.fov_y_rad = 0.9f;
    LNV_CHECK_OK(lnv_s3d_node_set_camera(vt.scene, eye, &cam));
    LNV_CHECK_OK(lnv_viewport3d_bind(vt.ui, vt.view, vt.scene, eye));
    vt_frame(0);
    LNV_CHECK_OK(lnv_viewport3d_get_camera(vt.ui, vt.view, &now));
    LNV_CHECK_NEAR(now.fov_y_rad, 0.9f, 1e-6f);
    LNV_CHECK_NEAR(now.view.m[12], -1.0f, 1e-5f);
    LNV_CHECK(vt_reds(&x, NULL) > 100u && x < 115.0f);               /* the box is left of the middle */
    was = x;
    vt_drag(LNV_BUTTON_LEFT, 50.0f, 50.0f, 90.0f, 60.0f);
    (void)vt_reds(&x, NULL);
    LNV_CHECK(x == was);
    vt.drawn = 0u;
    t.translation.x = -1.0f;                                         /* the application moves the node */
    LNV_CHECK_OK(lnv_s3d_node_set_trs(vt.scene, eye, &t));
    vt_frame(16);
    LNV_CHECK_EQ_U64(vt.drawn, 1u);
    LNV_CHECK(vt_reds(&x, NULL) > 100u && x > 125.0f);
    lnv_s3d_node_destroy(vt.scene, eye);
    vt_frame(16);
    LNV_CHECK_EQ_U64(vt_state(vt.view)->camera.id, 0u);
    LNV_CHECK(vt_reds(&x, NULL) > 100u && fabsf(x - 120.0f) < 3.0f);
    vt_drag(LNV_BUTTON_LEFT, 50.0f, 50.0f, 75.0f, 50.0f);
    LNV_CHECK_NEAR(vt_orbit().yaw_rad, VT_PI / 6.0f - VT_PI / 4.0f, 1e-3f);
    vt_close();
}

/* ==== When it is drawn ======================================================================= */

static void test_v3d_only_when_something_changes(void)
{
    LnvS3dTransform t = lnv_s3d_transform_init();
    LnvR3dMaterialDesc td = lnv_r3d_material_desc_init();
    LnvS3dClipDesc cd = lnv_s3d_clip_desc_init();
    LnvS3dClipPlayDesc pd = lnv_s3d_clip_play_desc_init();
    LnvS3dAnimChannelDesc ch;
    LnvS3dClip clip = {0};
    LnvViewport3DConfig cfg = lnv_viewport3d_config_init();
    LnvNode other;
    int64_t due = 0;
    static const float times[2] = {0.0f, 0.1f};
    static const float where[6] = {0.0f, 0.0f, 0.0f, 0.5f, 0.0f, 0.0f};
    int i;
    if (!vt_open()) { vt_close(); return; }
    other = vt_add(vt.page, LNV_WIDGET_PANEL, lnv_rect(0.0f, 130.0f, 20.0f, 20.0f));
    vt_frame(0);
    LNV_CHECK_EQ_U64(vt.drawn, 1u);
    LNV_CHECK(!lnv_ui_needs_frame(vt.ui, &due));                     /* and the window rests */
    for (i = 0; i < 5; ++i) {
        lnv_node_invalidate_render(vt.ui, other);                    /* something else is drawn again */
        vt_frame(16);
    }
    LNV_CHECK_EQ_U64(vt.drawn, 1u);
    LNV_CHECK(vt_red(120, 60));

    /* A node: the application calls nothing else. */
    t.translation.x = 0.25f;
    LNV_CHECK_OK(lnv_s3d_node_set_trs(vt.scene, vt.box, &t));
    LNV_CHECK(lnv_ui_needs_frame(vt.ui, &due));
    vt_frame(16);
    LNV_CHECK_EQ_U64(vt.drawn, 2u);
    LNV_CHECK_OK(lnv_s3d_node_set_trs(vt.scene, vt.box, &t));
    LNV_CHECK(!lnv_ui_needs_frame(vt.ui, &due));

    td.kind = LNV_R3D_MATERIAL_UNLIT;
    td.double_sided = true;
    td.base_color_factor.r = 0.0f;
    td.base_color_factor.b = 0.0f;
    LNV_CHECK_OK(lnv_r3d_material_update(vt.r3d, vt.mat, &td));
    LNV_CHECK(lnv_ui_needs_frame(vt.ui, &due));
    vt_frame(16);
    LNV_CHECK_EQ_U64(vt.drawn, 3u);
    LNV_CHECK(!vt_red(120, 60) && !vt_bare(120, 60));                /* green */
    td.base_color_factor.r = 1.0f;
    td.base_color_factor.g = 0.0f;
    LNV_CHECK_OK(lnv_r3d_material_update(vt.r3d, vt.mat, &td));      /* and the second time */
    LNV_CHECK(lnv_ui_needs_frame(vt.ui, &due));
    vt_frame(16);
    LNV_CHECK_EQ_U64(vt.drawn, 4u);
    LNV_CHECK(vt_red(120, 60));
    vt.drawn = 3u;

    LNV_CHECK_OK(lnv_viewport3d_invalidate(vt.ui, vt.view));
    vt_frame(16);
    LNV_CHECK_EQ_U64(vt.drawn, 4u);
    cfg.post.exposure = 0.5f;
    LNV_CHECK_OK(lnv_viewport3d_set_config(vt.ui, vt.view, &cfg));
    vt_frame(16);
    LNV_CHECK_EQ_U64(vt.drawn, 5u);
    LNV_CHECK_EQ_INT(vt_settle(), 0);

    /* A clip on the clock of the UI is taken along, and when it has ended the window rests again. */
    memset(&ch, 0, sizeof(ch));
    ch.target_node = vt.box;
    ch.path = LNV_S3D_ANIM_TRANSLATION;
    ch.interpolation = LNV_S3D_INTERP_LINEAR;
    ch.times_sec = times;
    ch.values = where;
    ch.keyframe_count = 2u;
    cd.name = "move";
    cd.channels = &ch;
    cd.channel_count = 1u;
    LNV_CHECK_OK(lnv_s3d_clip_create(vt.scene, &cd, &clip));
    pd.clock = LNV_ANIM_CLOCK_UI;
    vt.drawn = 0u;
    LNV_CHECK_OK(lnv_s3d_clip_play(vt.scene, clip, &pd));
    LNV_CHECK(lnv_ui_needs_frame(vt.ui, &due));
    i = vt_settle();
    LNV_CHECK(i >= 6 && i <= 10);
    LNV_CHECK(vt.drawn >= 6u && vt.drawn <= 9u);
    LNV_CHECK_OK(lnv_s3d_node_get_trs(vt.scene, vt.box, &t));
    LNV_CHECK_NEAR(t.translation.x, 0.5f, 1e-5f);

    /* Every frame, if that is wanted. */
    vt.drawn = 0u;
    vt_set(vt.view, LNV_PROP_RENDER_MODE, vt_enum(LNV_PROP_RENDER_MODE_CONTINUOUS));
    for (i = 0; i < 3; ++i) {
        vt_frame(16);
        LNV_CHECK(lnv_ui_needs_frame(vt.ui, &due));
    }
    LNV_CHECK_EQ_U64(vt.drawn, 3u);
    vt_set(vt.view, LNV_PROP_RENDER_MODE, vt_enum(LNV_PROP_RENDER_MODE_ON_DEMAND));
    LNV_CHECK(vt_settle() <= 2);
    vt_close();
}

/* The same scene twice, from different sides and in different sizes. */
static void test_v3d_two_views(void)
{
    LnvNode second;
    LnvS3dTransform t = lnv_s3d_transform_init();
    LnvViewport3DOrbit o;
    uint32_t drawn = 0u;
    if (!vt_open()) { vt_close(); return; }
    vt_place(vt.view, lnv_rect(0.0f, 0.0f, 120.0f, 100.0f));
    second = vt_add(vt.page, LNV_WIDGET_VIEWPORT3D, lnv_rect(130.0f, 0.0f, 100.0f, 80.0f));
    LNV_CHECK_OK(lnv_viewport3d_set_render_hook(vt.ui, second, vt_count, &drawn));
    LNV_CHECK_OK(lnv_viewport3d_bind(vt.ui, second, vt.scene, (LnvS3dNode){0}));
    vt_frame(0);
    LNV_CHECK(vt.drawn == 1u && drawn == 1u);
    LNV_CHECK(vt_red(60, 50) && vt_red(180, 40));
    t.translation.y = 0.1f;
    LNV_CHECK_OK(lnv_s3d_node_set_trs(vt.scene, vt.box, &t));
    vt_frame(16);
    LNV_CHECK(vt.drawn == 2u && drawn == 2u);
    /* The camera of the one is nothing to the other. */
    LNV_CHECK_OK(lnv_viewport3d_get_orbit(vt.ui, second, &o));
    o.yaw_rad += 1.0f;
    LNV_CHECK_OK(lnv_viewport3d_set_orbit(vt.ui, second, &o, false));
    vt_frame(16);
    LNV_CHECK(vt.drawn == 2u && drawn == 3u);
    LNV_CHECK_NEAR(vt_orbit().yaw_rad, VT_PI / 6.0f, 1e-5f);
    /* One of them goes, and the other is told as before. */
    lnv_node_destroy(vt.ui, vt.view);
    t.translation.y = 0.2f;
    LNV_CHECK_OK(lnv_s3d_node_set_trs(vt.scene, vt.box, &t));
    vt_frame(16);
    LNV_CHECK_EQ_U64(drawn, 4u);
    LNV_CHECK(vt_bare(60, 50) && vt_red(180, 40));
    vt_close();
}

/* A window that is dragged by its edge: a new texture now and then, the last one in between, a right one at the end. */
static void test_v3d_another_size(void)
{
    const LnvViewport3DState_ *st;
    uint64_t last;
    uint32_t made = 0u, i;
    if (!vt_open()) { vt_close(); return; }
    vt_frame(0);
    st = vt_state(vt.view);
    last = st->texture.id;
    LNV_CHECK(st->w == 200u && st->h == 100u);
    for (i = 1u; i <= 30u; ++i) {                                    /* half a second */
        vt_place(vt.view, lnv_rect(20.0f, 10.0f, 200.0f - 4.0f * (float)i, 100.0f));
        vt_frame(16);
        if (st->texture.id != last) ++made;
        last = st->texture.id;
        LNV_CHECK(vt_red(20 + (200 - 4 * (int)i) / 2, 60));          /* the box is in the middle all the time */
        LNV_CHECK(vt_bare(20 + (200 - 4 * (int)i) + 1, 60));         /* and nothing comes out at the side */
    }
    LNV_CHECK(made >= 3u && made <= 6u);
    LNV_CHECK(vt_settle() <= 8);
    LNV_CHECK(st->w == 80u && st->h == 100u);
    /* Nowhere pulled out of shape: as tall as before, and the picture has the size of the view. */
    vt_place(vt.view, lnv_rect(20.0f, 10.0f, 80.0f, 50.0f));
    vt_frame(500);
    LNV_CHECK(st->w == 80u && st->h == 50u);
    /* Too small to draw, and back. */
    vt_place(vt.view, lnv_rect(20.0f, 10.0f, 80.0f, 0.2f));
    vt_frame(500);
    vt_place(vt.view, lnv_rect(20.0f, 10.0f, 80.0f, 50.0f));
    vt_frame(500);
    LNV_CHECK(vt_red(60, 35));
    vt_close();
}

/* Pixels, not DIP; and padding and border keep the picture out. */
static void test_v3d_pixels(void)
{
    LnvValue v;
    if (!vt_open_scaled(1.25f)) { vt_close(); return; }
    vt_box();
    LNV_CHECK_OK(lnv_viewport3d_bind(vt.ui, vt.view, vt.scene, (LnvS3dNode){0}));
    vt_place(vt.view, lnv_rect(8.0f, 8.0f, 100.0f, 80.0f));
    vt_frame(0);
    LNV_CHECK(vt_state(vt.view)->w == 125u && vt_state(vt.view)->h == 100u);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    v.u.thickness.left = v.u.thickness.right = 4.0f;
    v.u.thickness.top = v.u.thickness.bottom = 8.0f;
    vt_set(vt.view, LNV_PROP_PADDING, v);
    vt_frame(200);
    LNV_CHECK(vt_state(vt.view)->w == 115u && vt_state(vt.view)->h == 80u);
    v.type = LNV_VALUE_INT32;
    v.u.i = 4;
    vt_set(vt.view, LNV_PROP_MSAA_SAMPLES, v);
    vt_frame(16);
    LNV_CHECK_EQ_U64(vt_state(vt.view)->msaa, 4u);
    v.u.i = 7;                                                       /* there is no such thing: the next lower one */
    vt_set(vt.view, LNV_PROP_MSAA_SAMPLES, v);
    vt_frame(16);
    LNV_CHECK_EQ_U64(vt_state(vt.view)->msaa, 4u);
    LNV_CHECK(!vt_state(vt.view)->failed);
    vt_close();
}

/* The corners of the picture are cut as those of the view; within a padding they are that much less round. And a picture of before that is
 * stretched to another height keeps its shape. */
static void test_v3d_corners(void)
{
    LnvViewport3DOrbit o;
    LnvValue v;
    float x = 0.0f, y = 0.0f, was;
    uint32_t reds;
    if (!vt_open()) { vt_close(); return; }
    vt_place(vt.view, lnv_rect(20.0f, 10.0f, 100.0f, 100.0f));
    vt_frame(0);
    reds = vt_reds(&was, &y);
    vt_place(vt.view, lnv_rect(20.0f, 10.0f, 200.0f, 100.0f));       /* wider only: the box is as large as before */
    vt_frame(16);
    LNV_CHECK_EQ_U64(vt_state(vt.view)->w, 100u);
    LNV_CHECK_NEAR((float)vt_reds(&x, &y), (float)reds, (float)reds * 0.03f);
    LNV_CHECK_NEAR(x, was + 50.0f, 0.5f);

    o = vt_orbit();
    o.distance = 1.2f;                                               /* nothing but the box */
    o.yaw_rad = o.pitch_rad = 0.0f;
    LNV_CHECK_OK(lnv_viewport3d_set_orbit(vt.ui, vt.view, &o, false));
    vt_frame(200);
    LNV_CHECK(vt_red(21, 11) && vt_red(218, 108));
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_CORNER_RADII;
    v.u.radii = lnv_corner_radii(20.0f);
    vt_set(vt.view, LNV_PROP_CORNER_RADIUS, v);
    vt_frame(16);
    LNV_CHECK(vt_bare(23, 13) && vt_bare(216, 106) && vt_bare(216, 13) && vt_bare(23, 106));
    LNV_CHECK(vt_red(30, 20) && vt_red(40, 11));
    v.type = LNV_VALUE_THICKNESS;
    v.u.thickness = lnv_thickness_all(10.0f);
    vt_set(vt.view, LNV_PROP_PADDING, v);
    vt_frame(200);
    LNV_CHECK(vt_bare(31, 21) && vt_red(34, 24));                    /* 10 round, not 20 */
    vt_close();
}

/* Out of view: not drawn, and after two seconds the texture is gone; back in view it is there in the same frame. */
static void test_v3d_out_of_view(void)
{
    LnvS3dTransform t = lnv_s3d_transform_init();
    int64_t due = 0;
    if (!vt_open()) { vt_close(); return; }
    vt_frame(0);
    vt_place(vt.view, lnv_rect(300.0f, 10.0f, 200.0f, 100.0f));
    vt_frame(16);
    t.translation.x = 0.25f;
    LNV_CHECK_OK(lnv_s3d_node_set_trs(vt.scene, vt.box, &t));
    vt_frame(16);
    LNV_CHECK_EQ_U64(vt.drawn, 1u);
    LNV_CHECK(vt_state(vt.view)->texture.id != 0u);
    LNV_CHECK(!lnv_ui_needs_frame(vt.ui, &due) && due > vt.now_ns && due != INT64_MAX);   /* only to let go of it */
    vt_frame(2100);
    LNV_CHECK_EQ_U64(vt_state(vt.view)->texture.id, 0u);
    LNV_CHECK_EQ_INT(vt_settle(), 0);
    vt_place(vt.view, lnv_rect(20.0f, 10.0f, 200.0f, 100.0f));
    vt_frame(16);
    LNV_CHECK_EQ_U64(vt.drawn, 2u);
    LNV_CHECK(vt_red(120, 60));
    vt_close();
}

/* Has Render3D what a picture that is `w` wide is made in? */
static bool vt_has_targets(uint32_t w)
{
    uint32_t i;
    bool has = vt.r3d->rt.w == w && vt.r3d->rt.hdr_color.id != 0u;
    for (i = 0u; i < LNV_R3D_PARKED_TARGETS_; ++i) has = has || (vt.r3d->parked[i].w == w && vt.r3d->parked[i].hdr_color.id != 0u);
    return has;
}

/* In view, and nothing moves: after VT_IDLE only the picture itself is left, without another frame, and the next one is right. */
static void test_v3d_rests(void)
{
    const LnvViewport3DState_ *st;
    LnvR3dLight sun = lnv_r3d_light_init();
    LnvS3dNode at;
    LnvViewport3DOrbit o;
    uint64_t picture;
    int64_t due = 0;
    if (!vt_open()) { vt_close(); return; }
    sun.kind = LNV_R3D_LIGHT_DIRECTIONAL;
    sun.cast_shadows = true;
    LNV_CHECK_OK(lnv_s3d_node_create(vt.scene, (LnvS3dNode){0}, "sun", &at));
    LNV_CHECK_OK(lnv_s3d_node_set_light(vt.scene, at, &sun));
    vt_frame(0);
    st = vt_state(vt.view);
    picture = st->texture.id;
    LNV_CHECK(vt_has_targets(200u) && vt.r3d->csm_depth.id != 0u && picture != 0u);
    LNV_CHECK(!lnv_ui_needs_frame(vt.ui, &due) && due <= vt.now_ns + VT_IDLE * VT_MS);
    LNV_CHECK_OK(vt_update(VT_IDLE - 100));
    LNV_CHECK(vt_has_targets(200u));
    LNV_CHECK_OK(vt_update(110));
    LNV_CHECK(!vt_has_targets(200u) && vt.r3d->csm_depth.id == 0u);
    LNV_CHECK(!lnv_ui_needs_frame(vt.ui, &due) && due == INT64_MAX);
    vt_frame(16);                                                    /* somebody else wants one */
    LNV_CHECK(vt.drawn == 1u && st->texture.id == picture && vt_red(120, 60));
    LNV_CHECK(!vt_has_targets(200u));

    o = vt_orbit();
    o.yaw_rad += 1.0f;
    LNV_CHECK_OK(lnv_viewport3d_set_orbit(vt.ui, vt.view, &o, false));
    vt_frame(16);
    LNV_CHECK(vt.drawn == 2u && st->texture.id == picture && vt_red(120, 60));
    LNV_CHECK(vt_has_targets(200u) && vt.r3d->csm_depth.id != 0u);
    o.yaw_rad += 1.0f;
    LNV_CHECK_OK(lnv_viewport3d_set_orbit(vt.ui, vt.view, &o, false));
    vt_frame(16);                                                    /* in the same targets, with the same shadow map */
    LNV_CHECK(vt.drawn == 3u && vt_red(120, 60));
    LNV_CHECK_OK(vt_update(VT_IDLE + 10));                           /* and again */
    LNV_CHECK(!vt_has_targets(200u) && vt.r3d->csm_depth.id == 0u);
    LNV_CHECK_OK(vt_draw());
    vt_close();
}

/* One that is drawn again and again keeps what it is made in. */
static void test_v3d_rests_not_while_it_moves(void)
{
    uint64_t made;
    LnvViewport3DOrbit o;
    int i;
    if (!vt_open()) { vt_close(); return; }
    vt_frame(0);
    made = vt.r3d->rt.hdr_color.id;
    for (i = 0; i < 50; ++i) {                                       /* longer than that */
        o = vt_orbit();
        o.yaw_rad += 0.01f;
        LNV_CHECK_OK(lnv_viewport3d_set_orbit(vt.ui, vt.view, &o, false));
        vt_frame(VT_IDLE / 20);
        LNV_CHECK_EQ_U64(vt.r3d->rt.hdr_color.id, made);
    }
    LNV_CHECK_OK(vt_update(VT_IDLE - 50));
    LNV_CHECK(vt_has_targets(200u));
    LNV_CHECK_OK(vt_update(60));
    LNV_CHECK(!vt_has_targets(200u));
    /* A size that is about to be right, and then the rest: neither forgets the other. */
    vt_place(vt.view, lnv_rect(20.0f, 10.0f, 160.0f, 100.0f));
    vt_frame(16);
    vt_place(vt.view, lnv_rect(20.0f, 10.0f, 120.0f, 100.0f));
    vt_frame(16);
    LNV_CHECK(vt_state(vt.view)->w == 160u);
    LNV_CHECK(vt_settle() <= 8);
    LNV_CHECK(vt_state(vt.view)->w == 120u && vt_red(80, 60));
    for (i = 0; i < (int)LNV_R3D_PARKED_TARGETS_; ++i) vt.r3d->parked[i].used_ns -= LNV_R3D_TARGETS_KEPT_NS_;   /* that goes by the clock on the wall */
    LNV_CHECK_OK(vt_update(VT_IDLE + 10));
    LNV_CHECK(!vt_has_targets(120u) && !vt_has_targets(160u));
    LNV_CHECK_OK(vt_draw());
    vt_close();
}

/* Two views of one size are drawn in the same set: it stays as long as one of them is drawn, whichever goes to rest or goes away. */
static void test_v3d_rests_with_another(void)
{
    LnvNode second, third;
    LnvViewport3DOrbit o;
    int i;
    if (!vt_open()) { vt_close(); return; }
    vt_place(vt.view, lnv_rect(0.0f, 0.0f, 100.0f, 80.0f));
    second = vt_add(vt.page, LNV_WIDGET_VIEWPORT3D, lnv_rect(110.0f, 0.0f, 100.0f, 80.0f));
    third = vt_add(vt.page, LNV_WIDGET_VIEWPORT3D, lnv_rect(110.0f, 90.0f, 60.0f, 60.0f));
    LNV_CHECK_OK(lnv_viewport3d_bind(vt.ui, second, vt.scene, (LnvS3dNode){0}));
    LNV_CHECK_OK(lnv_viewport3d_bind(vt.ui, third, vt.scene, (LnvS3dNode){0}));
    vt_frame(0);
    LNV_CHECK(vt_has_targets(100u) && vt_has_targets(60u));
    for (i = 0; i < 25; ++i) {                                       /* only the second */
        LNV_CHECK_OK(lnv_viewport3d_get_orbit(vt.ui, second, &o));
        o.yaw_rad += 0.01f;
        LNV_CHECK_OK(lnv_viewport3d_set_orbit(vt.ui, second, &o, false));
        LNV_CHECK_OK(vt_update(VT_IDLE / 20));                       /* in one of these the others go to rest */
        LNV_CHECK(vt_has_targets(100u));
        LNV_CHECK_OK(vt_draw());
    }
    LNV_CHECK(!vt_has_targets(60u));
    lnv_node_destroy(vt.ui, vt.view);                                /* it was not the last that was drawn */
    LNV_CHECK_OK(vt_update(16));
    LNV_CHECK(vt_has_targets(100u));
    LNV_CHECK_OK(vt_update(VT_IDLE));
    LNV_CHECK(!vt_has_targets(100u));
    LNV_CHECK_OK(vt_draw());
    LNV_CHECK(vt_red(160, 40));
    /* The scene goes and Render3D stays: nothing is left behind. */
    lnv_viewport3d_invalidate(vt.ui, second);
    vt_frame(16);
    LNV_CHECK(vt_has_targets(100u));
    lnv_s3d_destroy(vt.scene);
    vt.scene = NULL;
    LNV_CHECK(!vt_has_targets(100u));
    vt_close();
}

static void test_v3d_lost_device(void)
{
    if (!vt_open()) { vt_close(); return; }
    vt_frame(0);
    LNV_CHECK(vt_red(120, 60));
    LNV_CHECK_OK(lnv_gpu_device_simulate_loss(vt.dev));
    LNV_CHECK_OK(lnv_gpu_device_recover(vt.dev));
    vt_frame(16);
    LNV_CHECK_EQ_U64(vt.drawn, 2u);
    LNV_CHECK(vt_red(120, 60));
    vt_frame(16);
    LNV_CHECK_EQ_U64(vt.drawn, 2u);
    vt_close();
}

/* ==== Who goes first ========================================================================= */

static void vt_end_scene_in_draw(LnvUi *ui, LnvNode node, LnvCanvas *canvas, LnvRect bounds, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(node);
    LNV_UNUSED(canvas);
    LNV_UNUSED(bounds);
    if (*(bool *)user) return;
    *(bool *)user = true;
    lnv_s3d_destroy(vt.scene);
    vt.scene = NULL;
}

static void vt_end_scene_in_hook(LnvR3dFrame *frame, void *user)
{
    LNV_CHECK(frame != NULL);
    ++*(uint32_t *)user;
    if (vt.scene != NULL) lnv_s3d_destroy(vt.scene);
    vt.scene = NULL;
}

static void test_v3d_scene_goes_first(void)
{
    int pass;
    for (pass = 0; pass < 5; ++pass) {
        /* between frames; while another widget is drawn, before and after the view; in the hook, with a picture and without */
        LnvNode canvas;
        LnvViewport3DOrbit o;
        bool ended = false;
        if (!vt_open()) { vt_close(); return; }
        if (pass != 4) vt_frame(0);
        if (pass == 0) {
            lnv_s3d_destroy(vt.scene);
            vt.scene = NULL;
        } else if (pass <= 2) {
            canvas = vt_add(vt.page, LNV_WIDGET_CANVAS, lnv_rect(0.0f, 130.0f, 20.0f, 20.0f));
            if (pass == 1) LNV_CHECK_OK(lnv_node_insert_before(vt.ui, vt.page, canvas, vt.view));
            LNV_CHECK_OK(lnv_ui_canvas_set_draw(vt.ui, canvas, vt_end_scene_in_draw, &ended));
            vt_frame(16);
        } else {
            LNV_CHECK_OK(lnv_viewport3d_set_render_hook(vt.ui, vt.view, vt_end_scene_in_hook, &vt.drawn));
            vt_frame(16);
        }
        LNV_CHECK(vt.scene == NULL);
        vt_frame(16);
        LNV_CHECK(vt_bare(120, 60));
        LNV_CHECK(vt_state(vt.view)->scene == NULL && vt_state(vt.view)->texture.id == 0u);
        LNV_CHECK_OK(lnv_viewport3d_get_orbit(vt.ui, vt.view, &o));
        LNV_CHECK_EQ_INT(vt_settle(), 0);
        /* And another one in its place. */
        LNV_CHECK_OK(lnv_viewport3d_set_render_hook(vt.ui, vt.view, NULL, NULL));
        LNV_CHECK_OK(lnv_s3d_create(vt.r3d, NULL, &vt.scene));
        LNV_CHECK_OK(lnv_s3d_node_create(vt.scene, (LnvS3dNode){0}, "box", &vt.box));
        LNV_CHECK_OK(lnv_s3d_node_set_mesh(vt.scene, vt.box, vt.mesh, &vt.mat, 1u));
        LNV_CHECK_OK(lnv_viewport3d_bind(vt.ui, vt.view, vt.scene, (LnvS3dNode){0}));
        vt_frame(16);
        LNV_CHECK(vt_red(120, 60));
        vt_close();
    }
}

/* ==== Wrong and scarce ======================================================================= */

static LnvResult vt_in_hook[3];

static void vt_try_things(LnvR3dFrame *frame, void *user)
{
    LnvViewport3DOrbit o = *(const LnvViewport3DOrbit *)user;
    LNV_UNUSED(frame);
    vt_in_hook[0] = lnv_viewport3d_invalidate(vt.ui, vt.view);
    vt_in_hook[1] = lnv_viewport3d_set_orbit(vt.ui, vt.view, &o, false);
    vt_in_hook[2] = lnv_viewport3d_get_orbit(vt.ui, vt.view, &o);
}

static void test_v3d_errors(void)
{
    const LnvS3dNode none = {0};
    LnvR3dBounds b;
    LnvViewport3DOrbit o, good;
    LnvR3dCamera c;
    LnvViewport3DConfig cfg = lnv_viewport3d_config_init();
    LnvNode panel, gone;
    LnvS3dNode eye = {0};
    if (!vt_open()) { vt_close(); return; }
    vt_frame(0);
    good = vt_orbit();
    panel = vt_add(vt.page, LNV_WIDGET_PANEL, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));
    gone = vt_add(vt.page, LNV_WIDGET_VIEWPORT3D, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));
    lnv_node_destroy(vt.ui, gone);
    b.min = lnv_vec3(0.0f, 0.0f, 0.0f);
    b.max = lnv_vec3(1.0f, 1.0f, 1.0f);
    LNV_CHECK_EQ_INT(lnv_viewport3d_bind(vt.ui, panel, vt.scene, none), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_viewport3d_bind(vt.ui, gone, vt.scene, none), LNV_ERR_STALE_HANDLE);
    LNV_CHECK_EQ_INT(lnv_viewport3d_set_config(vt.ui, panel, &cfg), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_viewport3d_set_config(vt.ui, vt.view, NULL), LNV_ERR_INVALID_ARGUMENT);
    cfg.size = 4u;
    LNV_CHECK_EQ_INT(lnv_viewport3d_set_config(vt.ui, vt.view, &cfg), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_viewport3d_set_render_hook(vt.ui, gone, NULL, NULL), LNV_ERR_STALE_HANDLE);
    LNV_CHECK_EQ_INT(lnv_viewport3d_invalidate(vt.ui, panel), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_viewport3d_get_orbit(vt.ui, gone, &o), LNV_ERR_STALE_HANDLE);
    LNV_CHECK_EQ_INT(lnv_viewport3d_get_camera(vt.ui, panel, &c), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_viewport3d_fit_bounds(vt.ui, panel, b, false), LNV_ERR_INVALID_ARGUMENT);
    b.max.y = -1.0f;
    LNV_CHECK_EQ_INT(lnv_viewport3d_fit_bounds(vt.ui, vt.view, b, false), LNV_ERR_INVALID_ARGUMENT);
    b.max.y = NAN;
    LNV_CHECK_EQ_INT(lnv_viewport3d_fit_bounds(vt.ui, vt.view, b, false), LNV_ERR_INVALID_ARGUMENT);

    o = good; o.distance = 0.0f;
    LNV_CHECK_EQ_INT(lnv_viewport3d_set_orbit(vt.ui, vt.view, &o, false), LNV_ERR_INVALID_ARGUMENT);
    o = good; o.yaw_rad = INFINITY;
    LNV_CHECK_EQ_INT(lnv_viewport3d_set_orbit(vt.ui, vt.view, &o, false), LNV_ERR_INVALID_ARGUMENT);
    o = good; o.min_distance = 5.0f; o.max_distance = 4.0f;
    LNV_CHECK_EQ_INT(lnv_viewport3d_set_orbit(vt.ui, vt.view, &o, false), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_viewport3d_set_orbit(vt.ui, vt.view, NULL, false), LNV_ERR_INVALID_ARGUMENT);
    c = lnv_r3d_camera_init(); c.view.m[3] = NAN;
    LNV_CHECK_EQ_INT(lnv_viewport3d_set_camera(vt.ui, vt.view, &c), LNV_ERR_INVALID_ARGUMENT);
    c = lnv_r3d_camera_init(); memset(&c.view, 0, sizeof(c.view));
    LNV_CHECK_EQ_INT(lnv_viewport3d_set_camera(vt.ui, vt.view, &c), LNV_ERR_INVALID_ARGUMENT);
    c = lnv_r3d_camera_init(); c.fov_y_rad = 4.0f;
    LNV_CHECK_EQ_INT(lnv_viewport3d_set_camera(vt.ui, vt.view, &c), LNV_ERR_INVALID_ARGUMENT);
    c = lnv_r3d_camera_init(); c.size = 8u;
    LNV_CHECK_EQ_INT(lnv_viewport3d_set_camera(vt.ui, vt.view, &c), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(memcmp(&o, &good, sizeof(o)) != 0);
    o = vt_orbit();
    LNV_CHECK(memcmp(&o, &good, sizeof(o)) == 0);                    /* none of it has done anything */

    /* A camera that is gone; a device of its own. */
    LNV_CHECK_OK(lnv_s3d_node_create(vt.scene, none, "eye", &eye));
    lnv_s3d_node_destroy(vt.scene, eye);
    LNV_CHECK_EQ_INT(lnv_viewport3d_bind(vt.ui, vt.view, vt.scene, eye), LNV_ERR_STALE_HANDLE);
    {
        LnvGpuDeviceDesc dd = ui_test_gpu_desc();
        LnvGpuDevice *dev = NULL;
        LnvRender3D *r3d = NULL;
        LnvScene3D *scene = NULL;
        if (lnv_gpu_device_create(vt.ctx, &dd, &dev) == LNV_OK && lnv_r3d_create(dev, NULL, &r3d) == LNV_OK &&
            lnv_s3d_create(r3d, NULL, &scene) == LNV_OK) {
            LNV_CHECK_EQ_INT(lnv_viewport3d_bind(vt.ui, vt.view, scene, none), LNV_ERR_INVALID_ARGUMENT);
        }
        if (scene != NULL) lnv_s3d_destroy(scene);
        if (r3d != NULL) lnv_r3d_destroy(r3d);
        if (dev != NULL) lnv_gpu_device_destroy(dev);
    }
    LNV_CHECK(vt_state(vt.view)->scene == vt.scene);

    /* In a hook the UI can only be read. */
    LNV_CHECK_OK(lnv_viewport3d_set_render_hook(vt.ui, vt.view, vt_try_things, &good));
    vt_frame(16);
    LNV_CHECK_EQ_INT(vt_in_hook[0], LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(vt_in_hook[1], LNV_ERR_PRECONDITION);
    LNV_CHECK_OK(vt_in_hook[2]);
    LNV_CHECK_EQ_INT(vt_settle(), 0);
    vt_close();
}

/* The scene cannot be drawn: that is said once, and the last picture stays. */
static void test_v3d_cannot_be_drawn(void)
{
    LnvViewport3DConfig cfg = lnv_viewport3d_config_init();
    LnvR3dCamera cam = lnv_r3d_camera_init();
    LnvS3dNode eye = {0};
    if (!vt_open()) { vt_close(); return; }
    vt_frame(0);
    LNV_CHECK_OK(lnv_s3d_node_create(vt.scene, (LnvS3dNode){0}, "eye", &eye));
    cam.fov_y_rad = -1.0f;                                           /* Scene3D takes it; Render3D will not */
    LNV_CHECK_OK(lnv_s3d_node_set_camera(vt.scene, eye, &cam));
    LNV_CHECK_OK(lnv_viewport3d_bind(vt.ui, vt.view, vt.scene, eye));
    vt_frame(16);
    LNV_CHECK(vt_state(vt.view)->failed);
    LNV_CHECK(vt_red(120, 60));
    LNV_CHECK_EQ_INT(vt_settle(), 0);                                /* and it is not tried for ever */
    vt_place(vt.view, lnv_rect(20.0f, 10.0f, 160.0f, 100.0f));       /* a texture of the new size, and nothing gets into it */
    vt_frame(200);
    LNV_CHECK(vt_state(vt.view)->failed && vt_state(vt.view)->w == 200u);
    vt_place(vt.view, lnv_rect(20.0f, 10.0f, 200.0f, 100.0f));
    LNV_CHECK_OK(lnv_viewport3d_bind(vt.ui, vt.view, vt.scene, (LnvS3dNode){0}));
    cfg.post.exposure = 0.9f;
    LNV_CHECK_OK(lnv_viewport3d_set_config(vt.ui, vt.view, &cfg));
    vt_frame(16);
    LNV_CHECK(!vt_state(vt.view)->failed);
    LNV_CHECK(vt_red(120, 60));
    vt_close();
}

/* Each allocation of making a view and drawing it fails once: nothing worse than an error, and afterwards it is all there. */
static void test_v3d_no_memory(void)
{
    int64_t n;
    bool through = false;
    for (n = 0; n < 400 && !through; ++n) {
        LnvNode view = {0u};
        LnvAllocStats before, after;
        LnvResult r;
        if (!vt_open_scaled(1.0f)) { vt_close(); return; }
        vt_box();
        vt_frame(0);
        lnv_tracking_allocator_stats(&vt.track, &before);
        lnv_tracking_allocator_fail_after(&vt.track, n);
        r = lnv_node_create(vt.ui, LNV_WIDGET_VIEWPORT3D, &view);
        if (r == LNV_OK) r = lnv_node_append(vt.ui, vt.page, view);
        if (r == LNV_OK) r = lnv_viewport3d_bind(vt.ui, view, vt.scene, (LnvS3dNode){0});
        if (r == LNV_OK) r = vt_update(16);
        if (r == LNV_OK) (void)vt_draw();
        lnv_tracking_allocator_fail_after(&vt.track, -1);
        lnv_tracking_allocator_stats(&vt.track, &after);
        through = after.failed_count == before.failed_count;
        if (view.id == 0u) LNV_CHECK_OK(lnv_node_create(vt.ui, LNV_WIDGET_VIEWPORT3D, &view));
        if (lnv_node_parent(vt.ui, view).id == 0u) LNV_CHECK_OK(lnv_node_append(vt.ui, vt.page, view));
        vt_place(view, lnv_rect(20.0f, 10.0f, 200.0f, 100.0f));
        LNV_CHECK_OK(lnv_viewport3d_bind(vt.ui, view, vt.scene, (LnvS3dNode){0}));
        vt_frame(200);
        LNV_CHECK(vt_red(120, 60));
        lnv_node_destroy(vt.ui, view);
        vt_frame(16);
        vt_close();
    }
    LNV_CHECK(through && n > 1);
}

/* ==== The rest of the UI ===================================================================== */

static void test_v3d_says_how(void)
{
    LnvSemantics s;
    LnvValue v;
    if (!vt_open()) { vt_close(); return; }
    vt_frame(0);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_STRING;
    v.u.str.ptr = "Engine";
    v.u.str.len = 6u;
    vt_set(vt.view, LNV_PROP_ACCESSIBLE_NAME, v);
    LNV_CHECK_OK(lnv_ui_semantics(vt.ui, vt.view, &s));
    LNV_CHECK_EQ_INT(s.role, LNV_ROLE_GRAPH);
    LNV_CHECK(s.name != NULL && strcmp(s.name, "Engine") == 0);
    LNV_CHECK(s.description != NULL && strcmp(s.description, "The arrow keys turn it") == 0);
    vt_controller(LNV_PROP_CONTROLLER_PAN_ZOOM);
    LNV_CHECK_OK(lnv_ui_semantics(vt.ui, vt.view, &s));
    LNV_CHECK(s.description != NULL && strcmp(s.description, "The arrow keys move it") == 0);
    vt_controller(LNV_PROP_CONTROLLER_NONE);
    LNV_CHECK_OK(lnv_ui_semantics(vt.ui, vt.view, &s));
    LNV_CHECK(s.description == NULL || s.description[0] == '\0');
    vt_controller(LNV_PROP_CONTROLLER_ORBIT);
    vt_set(vt.view, LNV_PROP_ACCESSIBLE_DESCRIPTION, v);             /* the application knows better */
    LNV_CHECK_OK(lnv_ui_semantics(vt.ui, vt.view, &s));
    LNV_CHECK(s.description != NULL && strcmp(s.description, "Engine") == 0);
    vt_close();
}

/* A widget of the application that extends it is a view as well. */
static void test_v3d_derived(void)
{
    LnvWidgetClassDesc cd = lnv_widget_class_desc_default();
    LnvWidgetClassId cls = 0u;
    LnvNode n;
    if (!vt_open()) { vt_close(); return; }
    cd.name = "ModelView";
    cd.base = "Viewport3D";
    cd.flags = LNV_WIDGET_CLASS_EXTENDS_BASE;
    cd.state_size = 64u;
    LNV_CHECK_OK(lnv_ui_register_widget(vt.ui, &cd, &cls));
    lnv_node_destroy(vt.ui, vt.view);
    n = vt_add(vt.page, cls, lnv_rect(20.0f, 10.0f, 200.0f, 100.0f));
    LNV_CHECK_OK(lnv_viewport3d_bind(vt.ui, n, vt.scene, (LnvS3dNode){0}));
    vt_frame(0);
    LNV_CHECK(vt_red(120, 60));
    vt.view = n;
    vt_drag(LNV_BUTTON_LEFT, 50.0f, 50.0f, 75.0f, 50.0f);
    LNV_CHECK_NEAR(vt_orbit().yaw_rad, VT_PI / 6.0f - VT_PI / 4.0f, 1e-3f);
    vt_close();
}

#if defined(LNV_TEST_HAS_LAYOUT)
/* A layout names it without anything else, and binds what it has. */
static void test_v3d_layout(void)
{
    static const char text[] =
        "return { Panel;\n"
        "    { Viewport3D; id = \"view\"; width = 200; height = 100; background = bind \"ground\";\n"
        "      controller = bind \"hand\"; renderMode = bind \"mode\"; msaaSamples = 2; accessibleName = \"Model\"; };\n"
        "}\n";
    LnvLayoutLoadDesc ld = lnv_layout_load_desc_default();
    LnvLayoutInstantiateDesc id = lnv_layout_instantiate_desc_default();
    LnvLayoutDoc *doc = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvStore *store = NULL;
    LnvValue v;
    LnvNode view;
    if (!vt_open()) { vt_close(); return; }
    LNV_CHECK_OK(lnv_store_create(vt.ctx, NULL, &store));
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_STRING;
    v.u.str.ptr = "panZoom"; v.u.str.len = 7u;
    LNV_CHECK_OK(lnv_store_set(store, "hand", &v));
    v.u.str.ptr = "continuous"; v.u.str.len = 10u;
    LNV_CHECK_OK(lnv_store_set(store, "mode", &v));
    v.u.str.ptr = "#00FF00"; v.u.str.len = 7u;
    LNV_CHECK_OK(lnv_store_set(store, "ground", &v));
    LNV_CHECK_OK(lnv_layout_load_text(vt.ctx, text, sizeof(text) - 1u, &ld, &doc, NULL));
    if (doc != NULL) {
        id.model = lnv_store_model(store);
        LNV_CHECK_OK(lnv_layout_instantiate(vt.ui, doc, &id, &inst));
        LNV_CHECK_OK(lnv_node_append(vt.ui, vt.page, lnv_layout_instance_root(inst)));
        view = lnv_ui_find(vt.ui, lnv_layout_instance_root(inst), "view");
        lnv_node_destroy(vt.ui, vt.view);
        LNV_CHECK_OK(lnv_viewport3d_bind(vt.ui, view, vt.scene, (LnvS3dNode){0}));
        vt_frame(0);
        LNV_CHECK_OK(lnv_node_get(vt.ui, view, LNV_PROP_CONTROLLER, &v));
        LNV_CHECK_EQ_U64(v.u.bits, LNV_PROP_CONTROLLER_PAN_ZOOM);
        LNV_CHECK_OK(lnv_node_get(vt.ui, view, LNV_PROP_RENDER_MODE, &v));
        LNV_CHECK_EQ_U64(v.u.bits, LNV_PROP_RENDER_MODE_CONTINUOUS);
        LNV_CHECK(vt_state(view)->msaa == 2u || vt_state(view)->msaa == 4u);   /* not every device has 2 */
        LNV_CHECK(vt_red(100, 50));
        LNV_CHECK(vt.px[4u * 4u + VT_PITCH * 4u + 1u] == 255u && vt.px[4u * 4u + VT_PITCH * 4u] == 0u);   /* its background around the box */
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_STRING;
        v.u.str.ptr = "orbit"; v.u.str.len = 5u;
        LNV_CHECK_OK(lnv_store_set(store, "hand", &v));
        vt_frame(16);
        LNV_CHECK_OK(lnv_node_get(vt.ui, view, LNV_PROP_CONTROLLER, &v));
        LNV_CHECK_EQ_U64(v.u.bits, LNV_PROP_CONTROLLER_ORBIT);
        lnv_layout_instance_destroy(inst);
        lnv_layout_doc_release(doc);
    }
    lnv_store_destroy(store);
    vt_close();
}
#endif

const LnvTestCase lnv_suite_viewport3d[] = {
    {"ext.viewport3d.turns", test_v3d_turns},
    {"ext.viewport3d.pans", test_v3d_pans},
    {"ext.viewport3d.zooms", test_v3d_zooms},
    {"ext.viewport3d.keys", test_v3d_keys},
    {"ext.viewport3d.home", test_v3d_home},
    {"ext.viewport3d.glides", test_v3d_glides},
    {"ext.viewport3d.animate", test_v3d_animate},
    {"ext.viewport3d.fingers", test_v3d_fingers},
    {"ext.viewport3d.right_click", test_v3d_right_click},
    {"ext.viewport3d.fits", test_v3d_fits},
    {"ext.viewport3d.camera_of_the_scene", test_v3d_camera_of_the_scene},
    {"ext.viewport3d.only_when_something_changes", test_v3d_only_when_something_changes},
    {"ext.viewport3d.two_views", test_v3d_two_views},
    {"ext.viewport3d.another_size", test_v3d_another_size},
    {"ext.viewport3d.pixels", test_v3d_pixels},
    {"ext.viewport3d.corners", test_v3d_corners},
    {"ext.viewport3d.ray", test_v3d_ray},
    {"ext.viewport3d.out_of_view", test_v3d_out_of_view},
    {"ext.viewport3d.rests", test_v3d_rests},
    {"ext.viewport3d.rests_not_while_it_moves", test_v3d_rests_not_while_it_moves},
    {"ext.viewport3d.rests_with_another", test_v3d_rests_with_another},
    {"ext.viewport3d.lost_device", test_v3d_lost_device},
    {"ext.viewport3d.scene_goes_first", test_v3d_scene_goes_first},
    {"ext.viewport3d.errors", test_v3d_errors},
    {"ext.viewport3d.cannot_be_drawn", test_v3d_cannot_be_drawn},
    {"ext.viewport3d.no_memory", test_v3d_no_memory},
    {"ext.viewport3d.says_how", test_v3d_says_how},
    {"ext.viewport3d.derived", test_v3d_derived},
#if defined(LNV_TEST_HAS_LAYOUT)
    {"ext.viewport3d.layout", test_v3d_layout},
#endif
};
const size_t lnv_suite_viewport3d_count = sizeof(lnv_suite_viewport3d) / sizeof(lnv_suite_viewport3d[0]);
