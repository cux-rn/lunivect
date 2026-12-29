/*
 * A 3D model of the user in a window: how Viewport3D, Scene3D and ModelImport go together (RFC-0024). For looking at, not a test.
 * SPDX-License-Identifier: MIT
 *
 * model_open is what an application does with a file: a file system that ends at the folder of the model, lnv_model_import_fs, and the old
 * model goes only when the new one is there. The view turns, zooms and draws by itself, and only when something has changed.
 * A large file is read here on the thread of the window, which stands still for that long.
 */
#include "lunivect/app.h"
#include "lunivect/ext/model_import.h"
#include "lunivect/ext/viewport3d.h"
#include "lunivect/render3d.h"
#include "lunivect/scene3d.h"
#include "lunivect/ui_custom.h"
#include "lunivect/ui_widgets.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define PI 3.14159265f
#define RING_PARTS 96u
#define RING_SIDES 32u

typedef struct Demo {
    LnvContext *ctx;
    LnvApp *app;
    LnvWindow *win;
    LnvUi *ui;
    LnvRender3D *r3d;
    LnvScene3D *scene;
    LnvR3dEnv env;
    LnvR3dMesh ring;               /* what is shown before there is a file */
    LnvR3dMaterial ring_mat;
    LnvS3dNode ring_node;
    LnvS3dAsset model;             /* {0}: none */
    LnvModelImportStats stats;
    char path[1024];               /* of the model, to read it again after the GPU was reset */
    LnvNode view, name, said, frame, play;
    uint32_t paper;                /* in papers[] */
    bool playing, frame_asked;
    int64_t frame_said_ns;
} Demo;

static Demo demo;

static const struct { const char *name; LnvColor8 color; bool sky; } papers[] = {
    {"背景：深", {28u, 31u, 38u, 255u}, false},
    {"背景：浅", {240u, 242u, 246u, 255u}, false},
    {"背景：天空", {0u, 0u, 0u, 255u}, true},
};

/* ---- The scene -------------------------------------------------------------------------------- */

/* A golden ring. */
static LnvResult ring_make(void)
{
    static LnvVec3 pos[(RING_PARTS + 1u) * (RING_SIDES + 1u)], nrm[(RING_PARTS + 1u) * (RING_SIDES + 1u)];
    static uint16_t idx[RING_PARTS * RING_SIDES * 6u];
    LnvR3dMeshDesc md = lnv_r3d_mesh_desc_init();
    LnvR3dMaterialDesc gold = lnv_r3d_material_desc_init();
    uint32_t i, k, n = 0u;
    LnvResult r;
    for (i = 0u; i <= RING_PARTS; ++i) {
        const float a = 2.0f * PI * (float)i / (float)RING_PARTS;
        for (k = 0u; k <= RING_SIDES; ++k) {
            const float b = 2.0f * PI * (float)k / (float)RING_SIDES;
            const LnvVec3 out = lnv_vec3(cosf(b) * sinf(a), sinf(b), cosf(b) * cosf(a));
            nrm[n] = out;
            pos[n++] = lnv_vec3(sinf(a) + out.x * 0.35f, out.y * 0.35f, cosf(a) + out.z * 0.35f);
        }
    }
    for (i = 0u, n = 0u; i < RING_PARTS; ++i) {
        for (k = 0u; k < RING_SIDES; ++k) {
            const uint32_t a = i * (RING_SIDES + 1u) + k, b = a + RING_SIDES + 1u;
            idx[n++] = (uint16_t)a; idx[n++] = (uint16_t)b; idx[n++] = (uint16_t)(b + 1u);
            idx[n++] = (uint16_t)a; idx[n++] = (uint16_t)(b + 1u); idx[n++] = (uint16_t)(a + 1u);
        }
    }
    md.positions = pos;
    md.normals = nrm;
    md.vertex_count = (uint32_t)LNV_ARRAY_COUNT(pos);
    md.index_format = LNV_R3D_INDEX_UINT16;
    md.indices = idx;
    md.index_count = n;
    md.flags = LNV_R3D_MESH_RETAIN_CPU_COPY;   /* it comes back by itself when the GPU was reset */
    gold.base_color_factor.g = 0.72f;
    gold.base_color_factor.b = 0.30f;
    gold.roughness_factor = 0.25f;
    r = lnv_r3d_mesh_create(demo.r3d, &md, &demo.ring);
    if (r == LNV_OK) r = lnv_r3d_material_create(demo.r3d, &gold, &demo.ring_mat);
    if (r == LNV_OK) r = lnv_s3d_node_create(demo.scene, (LnvS3dNode){0u}, "ring", &demo.ring_node);
    if (r == LNV_OK) r = lnv_s3d_node_set_mesh(demo.scene, demo.ring_node, demo.ring, &demo.ring_mat, 1u);
    return r;
}

/* A sky that is reflected and lights the shadows. Made again after the GPU was reset. */
static LnvResult light_make(void)
{
    LnvR3dProceduralSkyDesc sky = lnv_r3d_procedural_sky_desc_init();
    LnvViewport3DConfig look = lnv_viewport3d_config_init();
    LnvR3dEnv env = {0u};
    LnvResult r;
    sky.cubemap_size = 128u;
    r = lnv_r3d_env_create_procedural_sky(demo.r3d, &sky, &env);
    if (r != LNV_OK) return r;
    look.env = env;
    look.draw_skybox = papers[demo.paper].sky;
    r = lnv_viewport3d_set_config(demo.ui, demo.view, &look);
    if (demo.env.id != 0u) lnv_r3d_env_destroy(demo.r3d, demo.env);
    demo.env = env;
    return r;
}

static LnvResult scene_make(void)
{
    LnvR3dLight sun = lnv_r3d_light_init();
    LnvS3dNode n = {0u};
    LnvResult r = lnv_r3d_create(lnv_app_device(demo.app), NULL, &demo.r3d);
    if (r == LNV_OK) r = lnv_s3d_create(demo.r3d, NULL, &demo.scene);
    if (r == LNV_OK) r = lnv_s3d_node_create(demo.scene, (LnvS3dNode){0u}, "sun", &n);
    sun.direction = lnv_vec3(-0.45f, -0.8f, -0.4f);
    sun.intensity = 3.0f;
    sun.cast_shadows = true;
    if (r == LNV_OK) r = lnv_s3d_node_set_light(demo.scene, n, &sun);
    if (r == LNV_OK) r = ring_make();
    return r;
}

/* ---- The file --------------------------------------------------------------------------------- */

static void say(LnvNode where, const char *utf8) { (void)lnv_node_set_string(demo.ui, where, LNV_PROP_TEXT, utf8); }

static LnvS3dClip model_clip(void)
{
    LnvS3dClip clip = {0u};
    uint32_t count = 0u;
    if (demo.model.id != 0u && lnv_s3d_asset_clip_count(demo.scene, demo.model, &count) == LNV_OK && count > 0u) {
        (void)lnv_s3d_asset_clip_at(demo.scene, demo.model, 0u, &clip);
    }
    return clip;
}

/* On LNV_ANIM_CLOCK_UI the view moves it on, in every frame in which it can be seen. */
static void model_play(bool on)
{
    const LnvS3dClip clip = model_clip();
    LnvS3dClipPlayDesc how = lnv_s3d_clip_play_desc_init();
    how.clock = LNV_ANIM_CLOCK_UI;
    how.loop = true;
    demo.playing = false;
    if (clip.id != 0u && !on) (void)lnv_s3d_clip_stop(demo.scene, clip);
    if (clip.id != 0u && on) demo.playing = lnv_s3d_clip_play(demo.scene, clip, &how) == LNV_OK;
    say(demo.play, clip.id == 0u ? "没有动画" : demo.playing ? "停止动画" : "播放动画");
    (void)lnv_node_set_bool(demo.ui, demo.play, LNV_PROP_ENABLED, clip.id != 0u);
}

static void model_failed(const char *name, LnvResult r)
{
    LnvStrBuf text;
    const char *why = "读不了这个文件。";
    if (r == LNV_ERR_INVALID_DATA) why = "这不是 glTF 或 OBJ 文件，或者写坏了。";
    else if (r == LNV_ERR_UNSUPPORTED) why = "这个文件用了读不了的功能。";
    else if (r == LNV_ERR_LIMIT_EXCEEDED) why = "这个模型太大。";
    else if (r == LNV_ERR_NOT_FOUND) why = "找不到这个文件，或者它要的 .bin、贴图不在旁边。";
    else if (r == LNV_ERR_OUT_OF_MEMORY) why = "内存或显存不够。";
    lnv_strbuf_init(&text, lnv_context_allocator(demo.ctx));
    (void)lnv_strbuf_appendf(&text, "%s：%s\n%s\n上面还是原来的模型。", name, why, lnv_context_last_error(demo.ctx));
    say(demo.said, lnv_strbuf_cstr(&text));
    lnv_strbuf_destroy(&text);
}

static void model_open(const char *path)
{
    const LnvAllocator *alloc = lnv_context_allocator(demo.ctx);
    LnvModelImportOptions how = lnv_model_import_options_init();
    LnvModelImportStats stats = lnv_model_import_stats_init();
    LnvFileSystem *folder = NULL;
    LnvS3dAsset model = {0u};
    LnvR3dBounds box;
    char root[sizeof(demo.path)], text[256];
    const char *name = path, *p;
    const size_t length = strlen(path);
    LnvResult r;

    if (length >= sizeof(root)) return;
    for (p = path; *p != '\0'; ++p) {
        if (*p == '/' || *p == '\\') name = p + 1;
    }
    memcpy(root, path, (size_t)(name - path));
    root[name - path] = '\0';

    how.allow_external_files = true;           /* a .bin, textures; from this folder only */
    how.retain_mesh_cpu_copy = true;
    how.max_file_bytes = (uint64_t)256u << 20;
    how.max_memory_budget_bytes = (uint64_t)512u << 20;
    r = lnv_dir_file_system_create(alloc, root[0] != '\0' ? root : ".", &folder);
    if (r == LNV_OK) r = lnv_model_import_fs(demo.scene, folder, name, &how, &model, &stats);
    lnv_dir_file_system_destroy(folder);
    if (r != LNV_OK) {
        model_failed(name, r);
        return;
    }

    if (demo.model.id != 0u) lnv_s3d_asset_destroy(demo.scene, demo.model);
    demo.model = model;
    demo.stats = stats;
    if (path != demo.path) memcpy(demo.path, path, length + 1u);
    (void)lnv_s3d_node_set_visible(demo.scene, demo.ring_node, false);
    if (lnv_s3d_asset_bounds(demo.scene, model, &box) == LNV_OK) (void)lnv_viewport3d_fit_bounds(demo.ui, demo.view, box, false);
    model_play(true);
    say(demo.name, name);
    (void)snprintf(text, sizeof(text), "%u 个三角形，%u 个顶点，%u 种材质，%u 张贴图，%u 段动画", (unsigned)stats.triangles_total,
                   (unsigned)stats.vertices_total, (unsigned)stats.materials_created, (unsigned)stats.textures_created, (unsigned)stats.clips_created);
    say(demo.said, text);
}

/* ---- How long a frame takes --------------------------------------------------------------------- */

static void frame_say(LnvUi *ui, void *user)
{
    LnvR3dStats scene = lnv_r3d_stats_init();
    LnvFrameStats last;
    char text[160];
    LNV_UNUSED(user);
    demo.frame_asked = false;
    demo.frame_said_ns = lnv_ui_time_ns(ui);
    if (lnv_app_frame_stats(demo.app, &last, 1u) != 1u || lnv_r3d_stats(demo.r3d, &scene) != LNV_OK) return;
    (void)snprintf(text, sizeof(text), "最近一帧：CPU %.2f 毫秒，画了 %u 个三角形，%u 次绘制",
                   (double)(last.t_submit_end_ns - last.t_input_ns) / (double)LNV_NS_PER_MS, (unsigned)scene.triangles, (unsigned)scene.draw_calls);
    say(demo.frame, text);
}

/* Runs whenever the view is drawn. Nothing in the UI can be changed in here, so the text is for the next frame; that one draws no 3D if
 * the scene stands still, and the program comes to rest. */
static void frame_drawn(LnvR3dFrame *frame, void *user)
{
    const int64_t now = lnv_ui_time_ns(demo.ui);
    LNV_UNUSED(frame);
    LNV_UNUSED(user);
    if (demo.frame_asked || now - demo.frame_said_ns < 250 * LNV_NS_PER_MS) return;
    demo.frame_asked = lnv_ui_post(demo.ui, frame_say, NULL) == LNV_OK;
}

/* ---- The window --------------------------------------------------------------------------------- */

static void paper_show(void)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_BRUSH;
    v.u.brush = lnv_paint_solid(papers[demo.paper].color);
    (void)lnv_node_set(demo.ui, demo.view, LNV_PROP_BACKGROUND, &v);
}

static void on_paper(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(user);
    demo.paper = (demo.paper + 1u) % (uint32_t)LNV_ARRAY_COUNT(papers);
    (void)lnv_node_set_string(ui, ev->current, LNV_PROP_TEXT, papers[demo.paper].name);
    paper_show();
    (void)light_make();
}

static void on_play(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    LNV_UNUSED(user);
    model_play(!demo.playing);
}

static void on_whole(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvR3dBounds box;
    LNV_UNUSED(ev);
    LNV_UNUSED(user);
    if ((demo.model.id != 0u ? lnv_s3d_asset_bounds(demo.scene, demo.model, &box) : lnv_s3d_bounds(demo.scene, &box)) == LNV_OK) {
        (void)lnv_viewport3d_fit_bounds(ui, demo.view, box, true);
    }
}

static LnvResult add_text(LnvNode parent, const char *utf8, float size, LnvNode *out)
{
    LnvNode n = {0u};
    LnvResult r = lnv_node_create(demo.ui, LNV_WIDGET_TEXT, &n);
    if (r == LNV_OK) r = lnv_node_set_string(demo.ui, n, LNV_PROP_TEXT, utf8);
    if (r == LNV_OK) r = lnv_node_set_float(demo.ui, n, LNV_PROP_FONT_SIZE, size);
    if (r == LNV_OK) r = lnv_node_set_enum(demo.ui, n, LNV_PROP_TEXT_WRAP, LNV_TEXT_WRAP_WORD);
    if (r == LNV_OK) r = lnv_node_append(demo.ui, parent, n);
    if (out != NULL) *out = n;
    return r;
}

static LnvResult add_button(LnvNode parent, const char *utf8, LnvUiHandlerFn on_click, LnvNode *out)
{
    LnvNode n = {0u};
    LnvResult r = lnv_node_create(demo.ui, LNV_WIDGET_BUTTON, &n);
    if (r == LNV_OK) r = lnv_node_set_string(demo.ui, n, LNV_PROP_TEXT, utf8);
    if (r == LNV_OK) r = lnv_node_on(demo.ui, n, LNV_UI_EVENT_CLICK, 0u, on_click, NULL, NULL);
    if (r == LNV_OK) r = lnv_node_append(demo.ui, parent, n);
    if (out != NULL) *out = n;
    return r;
}

static LnvResult window_fill(void)
{
    LnvUi *ui = demo.ui;
    LnvNode page = {0u}, row = {0u};
    LnvValue v;
    LnvResult r = lnv_node_create(ui, LNV_WIDGET_COLUMN, &page);
    if (r == LNV_OK) r = lnv_node_set_float(ui, page, LNV_PROP_GAP, 10.0f);
    if (r == LNV_OK) r = lnv_node_set_length(ui, page, LNV_PROP_HEIGHT, lnv_length_fill(1.0f));
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    v.u.thickness = lnv_thickness_all(16.0f);
    if (r == LNV_OK) r = lnv_node_set(ui, page, LNV_PROP_PADDING, &v);
    if (r == LNV_OK) r = lnv_node_append(ui, lnv_ui_root(ui), page);

    if (r == LNV_OK) r = add_text(page, "把一个 .glb、.gltf 或 .obj 文件拖进窗口", 16.0f, &demo.name);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_ROW, &row);
    if (r == LNV_OK) r = lnv_node_set_float(ui, row, LNV_PROP_GAP, 8.0f);
    if (r == LNV_OK) r = lnv_node_append(ui, page, row);
    if (r == LNV_OK) r = add_button(row, "看全", on_whole, NULL);
    if (r == LNV_OK) r = add_button(row, papers[0].name, on_paper, NULL);
    if (r == LNV_OK) r = add_button(row, "没有动画", on_play, &demo.play);

    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_VIEWPORT3D, &demo.view);
    if (r == LNV_OK) r = lnv_node_set_string(ui, demo.view, LNV_PROP_ACCESSIBLE_NAME, "模型");
    if (r == LNV_OK) r = lnv_node_set_length(ui, demo.view, LNV_PROP_HEIGHT, lnv_length_fill(1.0f));
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_CORNER_RADII;
    v.u.radii = lnv_corner_radii(12.0f);
    if (r == LNV_OK) r = lnv_node_set(ui, demo.view, LNV_PROP_CORNER_RADIUS, &v);
    if (r == LNV_OK) r = lnv_node_append(ui, page, demo.view);

    if (r == LNV_OK) {
        r = add_text(page, "左键拖动：转；右键拖动或按住 Shift 拖动：平移；滚轮：远近；双击：回到开始的样子。"
                           "点一下画面以后，方向键转，加减号改远近，Home 复原。", 13.0f, NULL);
    }
    if (r == LNV_OK) r = add_text(page, "", 13.0f, &demo.said);
    if (r == LNV_OK) r = add_text(page, "", 13.0f, &demo.frame);
    return r;
}

static bool on_event(void *user, LnvApp *app, const LnvEvent *ev)
{
    LNV_UNUSED(user);
    LNV_UNUSED(app);
    if (ev->type == LNV_EVENT_DROP_FILE && ev->u.drop.text != NULL) model_open(ev->u.drop.text);
    if (ev->type == LNV_EVENT_GPU_DEVICE_RESTORED && demo.scene != NULL) {
        /* Meshes with a copy are there again; what was drawn into textures is not. */
        (void)light_make();
        if (demo.path[0] != '\0') model_open(demo.path);
    }
    return false;
}

int main(void)
{
    LnvAppDesc ad = lnv_app_desc_default();
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvResult r;
    if (lnv_context_create(NULL, &demo.ctx) != LNV_OK) return 1;
    ad.app_name = "Lunivect model-viewer";
    ad.callbacks.event = on_event;
    r = lnv_app_create(demo.ctx, &ad, &demo.app);
    if (r == LNV_OK) {
        wd.title = "看模型：把文件拖进来";
        wd.width = 960;
        wd.height = 800;
        wd.min_width = 480;
        wd.min_height = 480;
        wd.ui = true;
        r = lnv_window_create(demo.app, &wd, &demo.win);
    }
    if (r == LNV_OK) {
        demo.ui = lnv_window_ui(demo.win);
        r = lnv_ui_register_builtin_widgets(demo.ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC);
    }
    if (r == LNV_OK) r = lnv_ui_register_widget_viewport3d(demo.ui);
    if (r == LNV_OK) r = scene_make();
    if (r == LNV_OK) r = window_fill();
    if (r == LNV_OK) r = light_make();
    if (r == LNV_OK) r = lnv_viewport3d_bind(demo.ui, demo.view, demo.scene, (LnvS3dNode){0u});
    if (r == LNV_OK) r = lnv_viewport3d_set_render_hook(demo.ui, demo.view, frame_drawn, NULL);
    if (r == LNV_OK) {
        paper_show();
        model_play(false);
        r = lnv_app_run(demo.app);
    }
    if (r != LNV_OK) fprintf(stderr, "model-viewer: %s: %s\n", lnv_result_name(r), lnv_context_last_error(demo.ctx));
    /* The scene first or the window first: the view does not mind. The renderer needs the device, so it goes before the app. */
    lnv_s3d_destroy(demo.scene);
    if (demo.r3d != NULL) {
        lnv_r3d_material_destroy(demo.r3d, demo.ring_mat);
        lnv_r3d_mesh_destroy(demo.r3d, demo.ring);
        lnv_r3d_env_destroy(demo.r3d, demo.env);
        lnv_r3d_destroy(demo.r3d);
    }
    lnv_window_destroy(demo.win);
    lnv_app_destroy(demo.app);
    lnv_context_destroy(demo.ctx);
    return r == LNV_OK ? 0 : 1;
}
