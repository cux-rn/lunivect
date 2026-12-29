/*
 * Lunivect Ext::Viewport3D - the widget that shows an LnvScene3D (T6-VAL-01, RFC-0024 section 5).
 * SPDX-License-Identifier: MIT
 *
 * `prepare` draws the scene into a texture of its own, and only when that would come out different; `draw` puts the texture in place. The
 * scene says when something in it has changed (LnvWatch_). Whatever moves the camera does so in `prepare`, one step for each frame.
 */
#include "viewport3d_internal.h"

#include "../../ui/widgets/widget_common.h"

#include "lunivect/ui_custom.h"

#include <math.h>
#include <string.h>

#define LNV_V3D_PI 3.14159265358979f
#define LNV_V3D_PITCH_MAX (89.0f * LNV_V3D_PI / 180.0f)
#define LNV_V3D_KEY_TURN (10.0f * LNV_V3D_PI / 180.0f)
#define LNV_V3D_KEY_ZOOM 1.25f
#define LNV_V3D_NOTCH_ZOOM 1.15f                       /* one notch of the wheel */
#define LNV_V3D_NOTCH_DIP 48.0f                        /* what that is on a touchpad */
#define LNV_V3D_GO_NS (250 * LNV_NS_PER_MS)            /* `animate`, keys, notches, the way home */
#define LNV_V3D_GLIDE_S 0.15f                          /* time constant after the hand has let go */
#define LNV_V3D_GLIDE_END 6.0f                         /* DIP per second: too slow to be seen */
#define LNV_V3D_STALE_NS (250 * LNV_NS_PER_MS)         /* without a frame for so long nobody sees a glide end */
#define LNV_V3D_RESIZE_NS (100 * LNV_NS_PER_MS)        /* no new texture before that */
#define LNV_V3D_IDLE_NS (2000 * LNV_NS_PER_MS)         /* not drawn again for so long: only the picture stays */
#define LNV_V3D_UNSEEN INT64_MIN                       /* the first frame of a movement is yet to come */
#define LNV_V3D_FIT_ROOM 1.05f
#define LNV_V3D_KEY_KP_MINUS LNV_KEY_FROM_SCANCODE(86u)
#define LNV_V3D_KEY_KP_PLUS LNV_KEY_FROM_SCANCODE(87u)

LnvRender3D *lnv_s3d_get_r3d_(const LnvScene3D *scene);
LnvGpuDevice *lnv_r3d_get_device_(const LnvRender3D *r3d);
uint64_t lnv_r3d_last_stamp_(const LnvRender3D *r3d);
void lnv_r3d_release_targets_(LnvRender3D *r3d, uint64_t stamp);
uint32_t lnv_r3d_pick_msaa_(const LnvRender3D *r3d, uint32_t req);
LnvGpuDevice *lnv_r2d_device_(const LnvRender2D *r2d);

static float lnv_v3d_clamp_(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

static bool lnv_v3d_finite3_(LnvVec3 v) { return isfinite(v.x) && isfinite(v.y) && isfinite(v.z); }

static bool lnv_v3d_calm_(const LnvUi *ui)
{
    return ui->anim_driver != NULL && lnv_anim_driver_reduced_motion(ui->anim_driver);
}

static uint32_t lnv_v3d_prop_(const LnvViewport3DState_ *v, LnvPropId prop)
{
    LnvValue val;
    memset(&val, 0, sizeof(val));
    return lnv_node_get(v->ui, v->node, prop, &val) == LNV_OK ? val.u.bits : 0u;
}

/* The hand has nothing to move when the application or a node of the scene has the camera. */
static uint32_t lnv_v3d_controller_(const LnvViewport3DState_ *v)
{
    return v->camera.id != 0u ? LNV_PROP_CONTROLLER_NONE : lnv_v3d_prop_(v, LNV_PROP_CONTROLLER);
}

static void lnv_v3d_ask_(LnvViewport3DState_ *v)
{
    v->dirty = true;
    if (!v->inside) lnv_node_invalidate_render(v->ui, v->node);
}

/* Where the picture goes, node-local DIP. Empty before the first layout. */
static LnvRect lnv_v3d_area_(const LnvViewport3DState_ *v)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(v->ui, v->node);
    if (n == NULL || !n->layout.has_arranged) return lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
    return lnv_w_content_rect_(n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
}

/* ==== Camera ================================================================================= */

/* From what is looked at to the camera, and what is right and up on the screen. */
static void lnv_v3d_axes_(const LnvV3dPose_ *p, LnvVec3 *out_back, LnvVec3 *out_right, LnvVec3 *out_up)
{
    const float cy = cosf(p->yaw), sy = sinf(p->yaw), cp = cosf(p->pitch), sp = sinf(p->pitch);
    *out_back = lnv_vec3(sy * cp, sp, cy * cp);
    *out_right = lnv_vec3(cy, 0.0f, -sy);
    *out_up = lnv_vec3_cross(*out_back, *out_right);
}

static float lnv_v3d_aspect_(const LnvViewport3DState_ *v)
{
    const LnvRect r = lnv_v3d_area_(v);
    if (v->lens.aspect > 0.0f) return v->lens.aspect;
    return r.w > 0.0f && r.h > 0.0f ? r.w / r.h : 0.0f;
}

static float lnv_v3d_ortho_scale_(const LnvViewport3DState_ *v, float distance)
{
    return v->ortho_distance > 0.0f ? distance / v->ortho_distance : 1.0f;
}

/* `aspect` 0: that of the picture. */
static void lnv_v3d_camera_(const LnvViewport3DState_ *v, LnvR3dCamera *out)
{
    if (v->scene == NULL || v->camera.id == 0u || lnv_s3d_camera_(v->scene, v->camera, out) != LNV_OK) {
        LnvVec3 back, right, up;
        *out = v->lens;
        lnv_v3d_axes_(&v->pose, &back, &right, &up);
        if (!v->exact) {
            out->view = lnv_r3d_mat4_look_at(lnv_vec3_add(v->pose.target, lnv_vec3_scale(back, v->pose.distance)), v->pose.target, up);
        }
        if (out->projection == LNV_R3D_PROJ_ORTHOGRAPHIC) {
            const float k = lnv_v3d_ortho_scale_(v, v->pose.distance);
            out->ortho_width *= k;
            out->ortho_height *= k;
        }
    }
    if (!(out->z_near > 0.0f)) out->z_near = v->pose.distance * 0.01f;
}

/* How many units of the scene one DIP is, where the camera looks at. */
static float lnv_v3d_unit_(const LnvViewport3DState_ *v, float distance)
{
    const float h = lnv_v3d_area_(v).h;
    float tall = 2.0f * distance * tanf(v->lens.fov_y_rad * 0.5f);
    if (v->lens.projection == LNV_R3D_PROJ_ORTHOGRAPHIC) {
        const float aspect = lnv_v3d_aspect_(v);
        tall = v->lens.ortho_height > 0.0f ? v->lens.ortho_height : v->lens.ortho_width / (aspect > 0.0f ? aspect : 1.0f);
        tall *= lnv_v3d_ortho_scale_(v, distance);
    }
    return h > 0.0f ? tall / h : 0.0f;
}

static void lnv_v3d_limits_(const LnvViewport3DState_ *v, float *out_min, float *out_max)
{
    *out_min = v->min_distance > 0.0f ? v->min_distance : v->extent * 0.01f;
    *out_max = v->max_distance > 0.0f ? v->max_distance : v->extent * 100.0f;
    if (*out_max < *out_min) *out_max = *out_min;
}

static void lnv_v3d_turn_(const LnvViewport3DState_ *v, LnvV3dPose_ *p, LnvVec2 by)
{
    const float h = lnv_v3d_area_(v).h, k = h > 0.0f ? LNV_V3D_PI / h : 0.0f;
    p->yaw = remainderf(p->yaw - by.x * k, 2.0f * LNV_V3D_PI);
    p->pitch = lnv_v3d_clamp_(p->pitch + by.y * k, -LNV_V3D_PITCH_MAX, LNV_V3D_PITCH_MAX);
}

/* What is looked at goes along with a point that moves by `by` DIP. */
static void lnv_v3d_pan_(const LnvViewport3DState_ *v, LnvV3dPose_ *p, LnvVec2 by)
{
    const float unit = lnv_v3d_unit_(v, p->distance);
    LnvVec3 back, right, up, t;
    lnv_v3d_axes_(p, &back, &right, &up);
    t = lnv_vec3_add(p->target, lnv_vec3_add(lnv_vec3_scale(right, -by.x * unit), lnv_vec3_scale(up, by.y * unit)));
    if (lnv_v3d_finite3_(t)) p->target = t;
}

/* `factor` times the distance, and what is at `at` (local DIP) stays there. */
static void lnv_v3d_zoom_(const LnvViewport3DState_ *v, LnvV3dPose_ *p, float factor, LnvVec2 at)
{
    const LnvRect r = lnv_v3d_area_(v);
    const LnvVec2 off = lnv_vec2(at.x - (r.x + r.w * 0.5f), at.y - (r.y + r.h * 0.5f));
    float lo, hi, d;
    lnv_v3d_limits_(v, &lo, &hi);
    if (!(factor >= 0.0f)) return;
    /* A camera that was put outside of the limits is not brought back by the first step inwards, but goes no further out. */
    d = lnv_v3d_clamp_(p->distance * factor, fminf(lo, p->distance), fmaxf(hi, p->distance));
    lnv_v3d_pan_(v, p, lnv_vec2(-off.x, -off.y));
    p->distance = d;
    lnv_v3d_pan_(v, p, off);
}

static float lnv_v3d_box_radius_(LnvR3dBounds b)
{
    const float r = 0.5f * lnv_vec3_length(lnv_vec3_sub(b.max, b.min));
    return r > 0.0f ? r : 0.5f;   /* a point: anything will do */
}

/* Puts `p` so far away that all of `start_box` is in view, from whatever side. */
static void lnv_v3d_fit_(LnvViewport3DState_ *v, LnvV3dPose_ *p)
{
    const float radius = lnv_v3d_box_radius_(v->start_box), aspect = lnv_v3d_aspect_(v);
    const float narrow = aspect > 0.0f && aspect < 1.0f ? aspect : 1.0f;
    v->extent = radius;
    v->fitted_aspect = aspect;
    p->target = lnv_vec3_scale(lnv_vec3_add(v->start_box.min, v->start_box.max), 0.5f);
    if (v->lens.projection == LNV_R3D_PROJ_ORTHOGRAPHIC) {
        p->distance = radius * 3.0f;
        v->ortho_distance = p->distance;
        v->lens.ortho_width = 2.0f * LNV_V3D_FIT_ROOM * radius * (aspect > 0.0f ? aspect : 1.0f) / narrow;
        v->lens.ortho_height = 0.0f;
    } else {
        p->distance = LNV_V3D_FIT_ROOM * radius / sinf(atanf(tanf(v->lens.fov_y_rad * 0.5f) * narrow));
    }
}

static void lnv_v3d_stop_(LnvViewport3DState_ *v) { v->motion = LNV_V3D_RESTS_; }

/* Where the camera will be when it has come to rest. */
static LnvV3dPose_ lnv_v3d_goal_(const LnvViewport3DState_ *v) { return v->motion == LNV_V3D_GOES_ ? v->to : v->pose; }

static void lnv_v3d_go_(LnvViewport3DState_ *v, LnvV3dPose_ to, bool to_exact, bool animate)
{
    lnv_v3d_stop_(v);
    v->exact = false;
    if (animate && v->texture.id != 0u && !lnv_v3d_calm_(v->ui)) {
        v->from = v->pose;
        v->to = to;
        v->to.yaw = v->from.yaw + remainderf(to.yaw - v->from.yaw, 2.0f * LNV_V3D_PI);   /* the short way round */
        v->to_exact = to_exact;
        v->motion = LNV_V3D_GOES_;
        v->motion_ns = LNV_V3D_UNSEEN;
    } else {
        v->pose = to;
        v->exact = to_exact;
    }
    lnv_v3d_ask_(v);
}

static void lnv_v3d_home_(LnvViewport3DState_ *v)
{
    LnvV3dPose_ p = v->start_pose;
    if (v->start == LNV_V3D_START_NONE_) return;
    v->lens = v->start_lens;
    if (v->start <= LNV_V3D_START_FIT_) lnv_v3d_fit_(v, &p);
    v->touched = false;
    lnv_v3d_go_(v, p, v->start == LNV_V3D_START_CAMERA_, true);
}

/* One step of what the camera does by itself. False: it is at rest. */
static bool lnv_v3d_step_(LnvViewport3DState_ *v, int64_t now)
{
    if (v->motion == LNV_V3D_RESTS_) return false;
    if (v->motion_ns == LNV_V3D_UNSEEN || now < v->motion_ns) v->motion_ns = now;
    v->dirty = true;
    if (v->motion == LNV_V3D_GOES_) {
        const float s = (float)((double)(now - v->motion_ns) / (double)LNV_V3D_GO_NS);
        if (s >= 1.0f || lnv_v3d_calm_(v->ui)) {
            v->pose = v->to;
            v->pose.yaw = remainderf(v->pose.yaw, 2.0f * LNV_V3D_PI);
            v->exact = v->to_exact;
            lnv_v3d_stop_(v);
        } else {
            /* All in step with each other, so that what is under the pointer stays there on the way too. */
            const float e = 1.0f - (1.0f - s) * (1.0f - s) * (1.0f - s);
            v->pose.target = lnv_vec3_add(v->from.target, lnv_vec3_scale(lnv_vec3_sub(v->to.target, v->from.target), e));
            v->pose.distance = v->from.distance + (v->to.distance - v->from.distance) * e;
            v->pose.yaw = v->from.yaw + (v->to.yaw - v->from.yaw) * e;
            v->pose.pitch = v->from.pitch + (v->to.pitch - v->from.pitch) * e;
        }
    } else {
        const float dt = (float)((double)(now - v->motion_ns) / (double)LNV_NS_PER_SEC), k = expf(-dt / LNV_V3D_GLIDE_S);
        const LnvVec2 by = lnv_vec2(v->speed.x * LNV_V3D_GLIDE_S * (1.0f - k), v->speed.y * LNV_V3D_GLIDE_S * (1.0f - k));
        if (now - v->motion_ns > LNV_V3D_STALE_NS || lnv_v3d_calm_(v->ui)) {
            lnv_v3d_stop_(v);
            return false;
        }
        v->motion_ns = now;
        if (v->glide_pans) lnv_v3d_pan_(v, &v->pose, by);
        else lnv_v3d_turn_(v, &v->pose, by);
        v->speed = lnv_vec2(v->speed.x * k, v->speed.y * k);
        if (v->speed.x * v->speed.x + v->speed.y * v->speed.y < LNV_V3D_GLIDE_END * LNV_V3D_GLIDE_END) lnv_v3d_stop_(v);
    }
    return v->motion != LNV_V3D_RESTS_;
}

/* ==== Picture ================================================================================ */

/* What Render3D has made the last picture in is many times as large as the picture. */
static void lnv_v3d_rest_(LnvViewport3DState_ *v)
{
    if (v->scene != NULL && v->stamp != 0u) lnv_r3d_release_targets_(lnv_s3d_get_r3d_(v->scene), v->stamp);
    v->stamp = 0u;
}

static void lnv_v3d_drop_(LnvViewport3DState_ *v)
{
    lnv_ui_late_forget_(v->ui, &v->late);
    lnv_ui_late_forget_(v->ui, &v->idle);
    lnv_v3d_rest_(v);
    if (v->texture.id == 0u) return;
    lnv_gpu_texture_destroy(v->device, v->texture);
    v->texture.id = 0u;
}

static void lnv_v3d_idle_(void *user)
{
    LnvViewport3DState_ *v = (LnvViewport3DState_ *)user;
    const int64_t since = lnv_ui_time_ns(v->ui) - v->drawn_ns;
    if (since >= 0 && since < LNV_V3D_IDLE_NS) lnv_ui_late_at_(v->ui, &v->idle, v->drawn_ns + LNV_V3D_IDLE_NS);
    else lnv_v3d_rest_(v);
}

static void lnv_v3d_late_(void *user)
{
    LnvViewport3DState_ *v = (LnvViewport3DState_ *)user;
    lnv_node_invalidate_render(v->ui, v->node);
}

static LnvResult lnv_v3d_render_(LnvViewport3DState_ *v, LnvGpuTexture texture, uint32_t msaa, int64_t now)
{
    LnvRender3D *r3d = lnv_s3d_get_r3d_(v->scene);
    LnvR3dTarget target = lnv_r3d_target_init();
    LnvGpuCommandBuffer *cmd = NULL;
    LnvR3dFrame *frame = NULL;
    LnvR3dCamera camera;
    LnvResult r, done;
    uint64_t stamp;

    lnv_v3d_camera_(v, &camera);
    target.color_texture = texture;
    memset(&target.clear_color, 0, sizeof(target.clear_color));   /* the background of the widget is below */
    target.msaa_samples = msaa;
    target.time_ns = now;
    target.env = v->config.env;
    target.env_intensity = v->config.env_intensity;
    target.draw_skybox = v->config.draw_skybox;
    target.shadows = v->config.shadows;
    if (!(target.shadows.max_distance > 0.0f)) target.shadows.max_distance = v->pose.distance + v->extent * 2.0f;
    target.post = v->config.post;

    r = lnv_gpu_acquire_command_buffer(v->device, &cmd);
    if (r != LNV_OK) return r;
    r = lnv_r3d_begin(r3d, &target, &camera, &frame);
    if (r == LNV_OK) {
        r = lnv_s3d_submit(v->scene, frame);
        if (r == LNV_OK && v->hook != NULL) v->hook(frame, v->hook_user);   /* the scene may be gone now */
        stamp = lnv_r3d_last_stamp_(r3d);
        done = lnv_r3d_end(r3d, frame, cmd);
        if (lnv_r3d_last_stamp_(r3d) != stamp) {                      /* else it has not come so far */
            v->stamp = lnv_r3d_last_stamp_(r3d);
            v->drawn_ns = now;
            lnv_ui_late_at_(v->ui, &v->idle, now + LNV_V3D_IDLE_NS);  /* if it waits already, that asks again */
            if (v->scene == NULL) lnv_r3d_release_targets_(r3d, v->stamp);
        }
        if (r == LNV_OK) r = done;
        if (r == LNV_OK) v->msaa = lnv_r3d_pick_msaa_(r3d, msaa);     /* it may have another number of samples than that */
    }
    done = lnv_gpu_submit(v->device, cmd);
    return r == LNV_OK ? done : r;
}

static uint32_t lnv_v3d_msaa_(const LnvViewport3DState_ *v)
{
    const uint32_t n = lnv_v3d_prop_(v, LNV_PROP_MSAA_SAMPLES);
    return n >= 8u ? 8u : (n >= 4u ? 4u : (n >= 2u ? 2u : n));
}

/* Draws the scene if the picture is not right any more. */
static void lnv_v3d_picture_(LnvViewport3DState_ *v, const LnvWidgetPrepare *info, int64_t now)
{
    const uint32_t msaa = lnv_v3d_msaa_(v);
    const uint64_t generation = lnv_gpu_device_generation(info->device);
    const LnvRect area = lnv_v3d_area_(v);
    LnvGpuTexture texture = v->texture;
    float w = floorf(area.w * info->content_scale + 0.5f), h = floorf(area.h * info->content_scale + 0.5f), most;
    LnvGpuCaps caps = lnv_gpu_caps_init();
    LnvResult r;

    if (!(w >= 1.0f && h >= 1.0f) || lnv_gpu_device_caps(info->device, &caps) != LNV_OK) return;
    most = (float)caps.max_texture_2d;
    if (w > most || h > most) {
        const float k = most / fmaxf(w, h);
        w = fmaxf(1.0f, floorf(w * k));
        h = fmaxf(1.0f, floorf(h * k));
    }
    v->want_w = (uint32_t)w;
    v->want_h = (uint32_t)h;
    if (v->texture.id != 0u && (v->w != v->want_w || v->h != v->want_h)) {
        /* A window that is being resized has another size in every frame: a new texture now and then is enough. */
        if (now >= v->made_ns && now - v->made_ns < LNV_V3D_RESIZE_NS) {
            if (!v->failed) lnv_ui_late_at_(v->ui, &v->late, v->made_ns + LNV_V3D_RESIZE_NS);
        } else {
            texture.id = 0u;
        }
    }
    if (texture.id != 0u && !v->dirty && v->generation == generation) return;
    if (texture.id == 0u) {
        LnvGpuTextureDesc d = lnv_gpu_texture_desc_default();
        d.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        d.width = v->want_w;
        d.height = v->want_h;
        d.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_RENDER_TARGET;
        d.debug_name = "viewport3d";
        v->made_ns = now;
        r = lnv_gpu_texture_create(info->device, &d, NULL, &texture);
    } else {
        r = LNV_OK;
    }
    v->device = info->device;
    v->dirty = false;            /* what the hook changes is for the next frame */
    v->watch.told = false;
    if (r == LNV_OK) r = lnv_v3d_render_(v, texture, msaa, now);
    if (r != LNV_OK) {
        if (texture.id != v->texture.id) lnv_gpu_texture_destroy(info->device, texture);
        if (!v->failed && v->scene != NULL) {
            v->failed = true;
            LNV_LOG_ERRORF(v->ui->ctx, "viewport3d", "the scene could not be drawn (%s); the last picture stays", lnv_result_name(r));
        }
        return;
    }
    v->failed = false;
    if (texture.id != v->texture.id) {
        if (v->texture.id != 0u) lnv_gpu_texture_destroy(info->device, v->texture);
        v->texture = texture;
        v->w = v->want_w;
        v->h = v->want_h;
    }
    v->generation = generation;
}

static void lnv_v3d_prepare_(const LnvWidgetSelf *self, const LnvWidgetPrepare *info)
{
    LnvViewport3DState_ *v = (LnvViewport3DState_ *)self->state;
    const int64_t now = lnv_ui_time_ns(self->ui);
    bool again;
    if (!info->in_view || v->scene == NULL) {
        lnv_v3d_drop_(v);
        return;
    }
    v->inside = true;
    again = lnv_v3d_step_(v, now);
    (void)lnv_s3d_update_clock(v->scene, LNV_ANIM_CLOCK_UI, now);
    v->dirty = v->dirty || v->watch.told;
    if (v->camera.id != 0u && v->dirty) {
        LnvR3dCamera c;
        if (lnv_s3d_camera_(v->scene, v->camera, &c) == LNV_ERR_STALE_HANDLE) v->camera.id = 0u;
    }
    if (v->start == LNV_V3D_START_NONE_ && v->dirty) {
        LnvR3dBounds box;
        if (lnv_s3d_bounds(v->scene, &box) == LNV_OK && lnv_v3d_finite3_(box.min) && lnv_v3d_finite3_(box.max)) {
            if (lnv_v3d_controller_(v) == LNV_PROP_CONTROLLER_PAN_ZOOM) v->pose.yaw = v->pose.pitch = 0.0f;
            v->start = LNV_V3D_START_AUTO_;
            v->start_box = box;
            v->start_lens = v->lens;
            v->start_pose = v->pose;
            v->touched = false;
            v->fitted_aspect = 0.0f;
        }
    }
    if ((v->start == LNV_V3D_START_AUTO_ || v->start == LNV_V3D_START_FIT_) && !v->touched && v->fitted_aspect != lnv_v3d_aspect_(v)) {
        lnv_v3d_fit_(v, v->motion == LNV_V3D_GOES_ ? &v->to : &v->pose);
        v->dirty = true;
    }
    if (lnv_v3d_prop_(v, LNV_PROP_RENDER_MODE) == LNV_PROP_RENDER_MODE_CONTINUOUS) again = v->dirty = true;
    lnv_v3d_picture_(v, info, now);
    if (v->scene == NULL) lnv_v3d_drop_(v);   /* the hook has destroyed it */
    else again = again || v->dirty || v->watch.told || lnv_s3d_is_playing(v->scene, LNV_ANIM_CLOCK_UI);
    v->inside = false;
    if (again) lnv_node_invalidate_render(self->ui, self->node);
}

static void lnv_v3d_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    const LnvViewport3DState_ *v = (const LnvViewport3DState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvCornerRadii radii;
    if (n == NULL) return;
    radii = lnv_w_node_radii_(self->ui, n);
    if (v->texture.id != 0u && v->scene != NULL) {
        const LnvRect area = lnv_w_content_rect_(n, bounds);
        const float scale = lnv_node_content_scale(self->ui, self->node);
        LnvCornerRadii inner = radii;
        LnvRect at = area;
        float less = fminf(area.x - bounds.x, area.y - bounds.y);
        bool cut = false;
        if (v->w == v->want_w && v->h == v->want_h && scale > 0.0f && fabsf(area.w * scale - (float)v->w) < 1.0f &&
            fabsf(area.h * scale - (float)v->h) < 1.0f) {
            at.w = (float)v->w / scale;    /* pixel for pixel */
            at.h = (float)v->h / scale;
        } else if (v->h > 0u) {            /* the last picture as tall as the view is now: the camera sees as much from top to bottom */
            at.w = area.h * (float)v->w / (float)v->h;
            at.x = area.x + (area.w - at.w) * 0.5f;
            cut = at.w > area.w;
        }
        inner.top_left = fmaxf(0.0f, radii.top_left - less);
        inner.top_right = fmaxf(0.0f, radii.top_right - less);
        inner.bottom_right = fmaxf(0.0f, radii.bottom_right - less);
        inner.bottom_left = fmaxf(0.0f, radii.bottom_left - less);
        cut = cut || inner.top_left > 0.0f || inner.top_right > 0.0f || inner.bottom_right > 0.0f || inner.bottom_left > 0.0f;
        if (cut) lnv_canvas_push_clip_rounded_rect(canvas, area, inner);
        lnv_canvas_draw_texture(canvas, v->texture, NULL, at, lnv_color8(255u, 255u, 255u, 255u), LNV_CANVAS_SAMPLING_LINEAR);
        if (cut) lnv_canvas_pop(canvas);
    }
    lnv_w_draw_focus_ring_(self->ui, n, canvas, bounds, radii);
}

/* ==== Hand and keys ========================================================================== */

static void lnv_v3d_touch_(LnvViewport3DState_ *v)
{
    v->exact = false;
    v->touched = true;
    lnv_v3d_ask_(v);
}

/* For a key or a notch, which are steps that the eye can follow. */
static void lnv_v3d_step_to_(LnvViewport3DState_ *v, LnvV3dPose_ to)
{
    v->touched = true;
    lnv_v3d_go_(v, to, false, true);
}

static LnvVec2 lnv_v3d_center_(const LnvViewport3DState_ *v)
{
    const LnvRect r = lnv_v3d_area_(v);
    return lnv_vec2(r.x + r.w * 0.5f, r.y + r.h * 0.5f);
}

static void lnv_v3d_hand_moves_(LnvViewport3DState_ *v, LnvVec2 to, int64_t at_ns)
{
    const LnvVec2 by = lnv_vec2(to.x - v->hand_at.x, to.y - v->hand_at.y);
    const float dt = (float)((double)(at_ns - v->hand_ns) / (double)LNV_NS_PER_SEC);
    v->hand_at = to;
    if (v->hand == LNV_V3D_HAND_TURNS_) lnv_v3d_turn_(v, &v->pose, by);
    else lnv_v3d_pan_(v, &v->pose, by);
    v->hand_moved = lnv_vec2(v->hand_moved.x + by.x, v->hand_moved.y + by.y);
    if (dt >= 0.001f) {   /* several events can have the same time */
        const float k = 1.0f - expf(-dt / 0.03f);
        v->speed.x += (v->hand_moved.x / dt - v->speed.x) * k;
        v->speed.y += (v->hand_moved.y / dt - v->speed.y) * k;
        v->hand_moved = lnv_vec2(0.0f, 0.0f);
        v->hand_ns = at_ns;
    }
    lnv_v3d_touch_(v);
}

static bool lnv_v3d_drag_(LnvViewport3DState_ *v, const LnvUiEvent *event)
{
    const LnvDragEventArgs *args = (const LnvDragEventArgs *)event->args;
    if (v->hand == LNV_V3D_HAND_NONE_ || args == NULL || args->pointer_id != v->hand_id) return false;
    if (!isfinite(event->position.x) || !isfinite(event->position.y)) return true;
    if (event->type != LNV_UI_EVENT_DRAG_END) {
        v->hand_drags = true;
        lnv_v3d_hand_moves_(v, event->position, event->timestamp_ns);
        return true;
    }
    if (event->position.x != v->hand_at.x || event->position.y != v->hand_at.y) lnv_v3d_hand_moves_(v, event->position, event->timestamp_ns);
    else if (event->timestamp_ns - v->hand_ns > 50 * LNV_NS_PER_MS) v->speed = lnv_vec2(0.0f, 0.0f);   /* it had stopped */
    if (v->hand_drags && !lnv_v3d_calm_(v->ui)) {
        v->motion = LNV_V3D_GLIDES_;
        v->motion_ns = LNV_V3D_UNSEEN;
        v->glide_pans = v->hand == LNV_V3D_HAND_PANS_;
        lnv_v3d_ask_(v);
    }
    v->hand = LNV_V3D_HAND_NONE_;
    return true;
}

static bool lnv_v3d_pinch_(LnvViewport3DState_ *v, const LnvPinchEventArgs *args, bool orbit)
{
    LnvV3dPose_ *p = &v->pose;
    if (args == NULL || !isfinite(args->center.x) || !isfinite(args->center.y)) return false;
    if (args->phase == LNV_GESTURE_BEGIN) {
        lnv_v3d_stop_(v);
        v->hand = LNV_V3D_HAND_NONE_;
    } else if (args->phase == LNV_GESTURE_UPDATE && args->scale > 0.0f && isfinite(args->scale)) {
        lnv_v3d_pan_(v, p, lnv_vec2(args->center.x - v->hand_at.x, args->center.y - v->hand_at.y));
        lnv_v3d_zoom_(v, p, 1.0f / args->scale, orbit ? lnv_v3d_center_(v) : args->center);
        lnv_v3d_touch_(v);
    }
    v->hand_at = args->center;
    return true;
}

static bool lnv_v3d_wheel_(LnvViewport3DState_ *v, const LnvUiEvent *event, bool orbit)
{
    const LnvPointerEventData *pe = &event->input->u.pointer;
    const bool precise = (pe->wheel_flags & LNV_WHEEL_PRECISE) != 0u;
    const LnvVec2 at = orbit ? lnv_v3d_center_(v) : event->position;
    float notches = pe->wheel_y;
    LnvV3dPose_ p = lnv_v3d_goal_(v);
    if (!isfinite(notches) || notches == 0.0f) return false;
    if (precise && pe->wheel_unit_dip > 0.0f) notches *= fminf(pe->wheel_unit_dip, LNV_V3D_NOTCH_DIP) / LNV_V3D_NOTCH_DIP;
    lnv_v3d_zoom_(v, &p, powf(LNV_V3D_NOTCH_ZOOM, -lnv_v3d_clamp_(notches, -40.0f, 40.0f)), at);
    if (precise) {
        lnv_v3d_stop_(v);
        v->pose = p;
        lnv_v3d_touch_(v);
    } else {
        lnv_v3d_step_to_(v, p);
    }
    return true;   /* also at the limit: what is around it would scroll away */
}

static bool lnv_v3d_key_(LnvViewport3DState_ *v, const LnvKeyEventData *ke, bool orbit)
{
    const LnvKeyMods mods = lnv_key_mods_normalize(ke->mods);
    const float tenth = lnv_v3d_area_(v).h * 0.1f;
    LnvV3dPose_ p = lnv_v3d_goal_(v);
    float x = 0.0f, y = 0.0f;
    if ((mods & (LNV_MOD_PRIMARY | LNV_MOD_CTRL | LNV_MOD_ALT | LNV_MOD_SUPER)) != 0u) return false;
    switch (ke->key) {
    case LNV_KEY_HOME: lnv_v3d_home_(v); return true;
    case LNV_KEY_LEFT: x = -1.0f; break;
    case LNV_KEY_RIGHT: x = 1.0f; break;
    case LNV_KEY_UP: y = -1.0f; break;
    case LNV_KEY_DOWN: y = 1.0f; break;
    case (LnvKey)'+':
    case (LnvKey)'=':   /* the same key without Shift */
    case LNV_V3D_KEY_KP_PLUS: lnv_v3d_zoom_(v, &p, 1.0f / LNV_V3D_KEY_ZOOM, lnv_v3d_center_(v)); break;
    case (LnvKey)'-':
    case LNV_V3D_KEY_KP_MINUS: lnv_v3d_zoom_(v, &p, LNV_V3D_KEY_ZOOM, lnv_v3d_center_(v)); break;
    default: return false;
    }
    if (x != 0.0f || y != 0.0f) {
        if (orbit && (mods & LNV_MOD_SHIFT) == 0u) {   /* as if it was dragged that way */
            p.yaw -= x * LNV_V3D_KEY_TURN;
            p.pitch = lnv_v3d_clamp_(p.pitch + y * LNV_V3D_KEY_TURN, -LNV_V3D_PITCH_MAX, LNV_V3D_PITCH_MAX);
        } else {                                       /* the view goes that way, as when something scrolls */
            lnv_v3d_pan_(v, &p, lnv_vec2(-x * tenth, -y * tenth));
        }
    }
    lnv_v3d_step_to_(v, p);
    return true;
}

static bool lnv_v3d_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LnvViewport3DState_ *v = (LnvViewport3DState_ *)self->state;
    const uint32_t controller = lnv_v3d_controller_(v);
    const bool orbit = controller == LNV_PROP_CONTROLLER_ORBIT;
    if (controller == LNV_PROP_CONTROLLER_NONE) return false;
    switch (event->type) {
    case LNV_UI_EVENT_POINTER_DOWN: {
        const LnvPointerEventData *pe;
        if (event->input == NULL) return false;
        pe = &event->input->u.pointer;
        if (pe->button != LNV_BUTTON_LEFT && pe->button != LNV_BUTTON_MIDDLE && pe->button != LNV_BUTTON_RIGHT) return false;
        lnv_v3d_stop_(v);
        v->hand = orbit && pe->button == LNV_BUTTON_LEFT && (lnv_key_mods_normalize(pe->mods) & LNV_MOD_SHIFT) == 0u ? LNV_V3D_HAND_TURNS_
                                                                                                                     : LNV_V3D_HAND_PANS_;
        v->hand_drags = false;
        v->hand_id = pe->pointer_id;
        v->hand_at = event->position;
        v->hand_moved = v->speed = lnv_vec2(0.0f, 0.0f);
        v->hand_ns = event->timestamp_ns;
        return true;
    }
    case LNV_UI_EVENT_DRAG_START:
    case LNV_UI_EVENT_DRAG_MOVE:
    case LNV_UI_EVENT_DRAG_END: return lnv_v3d_drag_(v, event);
    case LNV_UI_EVENT_POINTER_CANCEL: v->hand = LNV_V3D_HAND_NONE_; return false;
    case LNV_UI_EVENT_DOUBLE_CLICK: {
        const LnvClickEventArgs *args = (const LnvClickEventArgs *)event->args;
        if (args == NULL || args->button != LNV_BUTTON_LEFT) return false;
        lnv_v3d_home_(v);
        return true;
    }
    case LNV_UI_EVENT_PINCH: return lnv_v3d_pinch_(v, (const LnvPinchEventArgs *)event->args, orbit);
    case LNV_UI_EVENT_POINTER_WHEEL: return event->input != NULL && lnv_v3d_wheel_(v, event, orbit);
    case LNV_UI_EVENT_KEY_DOWN: return event->input != NULL && event->target.id == self->node.id && lnv_v3d_key_(v, &event->input->u.key, orbit);
    default: return false;
    }
}

static uint32_t lnv_v3d_touch_drag_(const LnvWidgetSelf *self, LnvVec2 at)
{
    LNV_UNUSED(at);
    return lnv_v3d_controller_((const LnvViewport3DState_ *)self->state) != LNV_PROP_CONTROLLER_NONE ? LNV_TOUCH_DRAG_X | LNV_TOUCH_DRAG_Y : 0u;
}

static void lnv_v3d_semantics_(const LnvWidgetSelf *self, LnvSemantics *out)
{
    const uint32_t controller = lnv_v3d_controller_((const LnvViewport3DState_ *)self->state);
    if (controller == LNV_PROP_CONTROLLER_NONE || (out->description != NULL && out->description[0] != '\0')) return;
    out->description = lnv_ui_get_builtin_str_(self->ui, controller == LNV_PROP_CONTROLLER_ORBIT ? LNV_UI_STR_VIEW_TURNS : LNV_UI_STR_VIEW_MOVES);
}

/* ==== Life =================================================================================== */

static void lnv_v3d_changed_(void *user)
{
    LnvViewport3DState_ *v = (LnvViewport3DState_ *)user;
    if (!v->inside) lnv_node_invalidate_render(v->ui, v->node);
}

/* The picture may be in a canvas that is not drawn yet: it goes in the next `prepare`. */
static void lnv_v3d_gone_(void *user)
{
    LnvViewport3DState_ *v = (LnvViewport3DState_ *)user;
    lnv_v3d_rest_(v);
    v->scene = NULL;
    v->camera.id = 0u;
    lnv_v3d_ask_(v);
}

static LnvResult lnv_v3d_init_(const LnvWidgetSelf *self)
{
    LnvViewport3DState_ *v = (LnvViewport3DState_ *)self->state;
    v->ui = self->ui;
    v->node = self->node;
    v->watch.changed = lnv_v3d_changed_;
    v->watch.gone = lnv_v3d_gone_;
    v->watch.user = v;
    v->late.run = lnv_v3d_late_;
    v->late.user = v;
    v->idle.run = lnv_v3d_idle_;
    v->idle.user = v;
    v->config = lnv_viewport3d_config_init();
    v->lens = lnv_r3d_camera_init();
    v->lens.fov_y_rad = LNV_V3D_PI / 4.0f;
    v->lens.aspect = v->lens.z_near = v->lens.z_far = 0.0f;
    v->pose.distance = 5.0f;
    v->pose.yaw = LNV_V3D_PI / 6.0f;
    v->pose.pitch = LNV_V3D_PI / 9.0f;
    v->extent = 1.0f;
    v->dirty = true;
    return LNV_OK;
}

static void lnv_v3d_fini_(const LnvWidgetSelf *self)
{
    LnvViewport3DState_ *v = (LnvViewport3DState_ *)self->state;
    lnv_v3d_drop_(v);
    lnv_watch_remove_(&v->watch);
}

static void lnv_v3d_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    LnvViewport3DState_ *v = (LnvViewport3DState_ *)self->state;
    if (prop == LNV_PROP_CONTROLLER) {
        v->hand = LNV_V3D_HAND_NONE_;
        if (lnv_v3d_controller_(v) == LNV_PROP_CONTROLLER_NONE) lnv_v3d_stop_(v);
    } else if (prop == LNV_PROP_MSAA_SAMPLES || prop == LNV_PROP_RENDER_MODE) {
        lnv_v3d_ask_(v);
    }
}

static const LnvWidgetCallbacks lnv_cb_viewport3d_ = {
    (uint32_t)sizeof(LnvWidgetCallbacks),
    lnv_v3d_init_, lnv_v3d_fini_, NULL, NULL, lnv_v3d_draw_,
    lnv_v3d_event_, lnv_v3d_semantics_, lnv_v3d_prop_changed_, NULL,
    NULL, NULL, NULL, NULL, NULL,
    NULL, NULL, NULL, NULL, NULL, lnv_v3d_touch_drag_, NULL, NULL, NULL,
    lnv_v3d_prepare_,
};

LnvResult lnv_ui_register_widget_viewport3d(LnvUi *ui)
{
    LnvResult r;
    if (ui == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_viewport3d_, &lnv_cb_viewport3d_, sizeof(LnvViewport3DState_),
                                          LNV_ALIGNOF(LnvViewport3DState_));
    if (r == LNV_OK) {
        lnv_ui_prepare_use_(ui);
        lnv_uireg_set_hooks_(ui, LNV_WIDGET_VIEWPORT3D, &lnv_hooks_leave_);
        lnv_uireg_set_pinches_(ui, LNV_WIDGET_VIEWPORT3D);
    }
    return r;
}

/* ==== Public API ============================================================================= */

/* The view behind `node`, or NULL in `*out` and why; `change`: something is going to be changed. */
static LnvResult lnv_v3d_of_(const LnvUi *ui, LnvNode node, bool change, const char *fn, LnvViewport3DState_ **out)
{
    const LnvUiNode_ *n;
    LnvResult r;
    *out = NULL;
    LNV_VERIFY_ARG(ui != NULL);
    r = change ? lnv_ui_check_mutable_(ui, fn) : lnv_ui_enter_(ui, fn);
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return lnv_ui_fail_(ui, LNV_ERR_STALE_HANDLE, "%s: the node is gone", fn);
    *out = (LnvViewport3DState_ *)lnv_ui_builtin_state_(ui, n, LNV_WIDGET_VIEWPORT3D);
    return *out != NULL ? LNV_OK : lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: the node is not a Viewport3D", fn);
}

LnvResult lnv_viewport3d_bind(LnvUi *ui, LnvNode node, LnvScene3D *scene_or_null, LnvS3dNode camera_or_zero)
{
    static const char fn[] = "lnv_viewport3d_bind";
    LnvViewport3DState_ *v;
    LnvResult r = lnv_v3d_of_(ui, node, true, fn, &v);
    if (v == NULL) return r;
    if (scene_or_null != NULL) {
        r = lnv_s3d_check_thread_(scene_or_null);
        if (r != LNV_OK) return lnv_ui_fail_(ui, r, "%s: the scene belongs to another thread", fn);
        if (ui->render2d != NULL && lnv_r3d_get_device_(lnv_s3d_get_r3d_(scene_or_null)) != lnv_r2d_device_(ui->render2d)) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: the scene is on another GPU device than the UI", fn);
        }
        if (camera_or_zero.id != 0u) {
            LnvR3dCamera c;
            r = lnv_s3d_camera_(scene_or_null, camera_or_zero, &c);
            if (r != LNV_OK) return lnv_ui_fail_(ui, r, "%s: the camera is not in the scene", fn);
        }
    }
    if (v->scene != scene_or_null) {
        LnvScene3D *was = v->scene;
        if (was != NULL && (scene_or_null == NULL || lnv_s3d_get_r3d_(was) != lnv_s3d_get_r3d_(scene_or_null))) lnv_v3d_rest_(v);
        lnv_watch_remove_(&v->watch);
        v->scene = scene_or_null;
        if (scene_or_null != NULL) lnv_s3d_watch_(scene_or_null, &v->watch);
        if (v->start == LNV_V3D_START_AUTO_) v->start = LNV_V3D_START_NONE_;
    }
    v->camera.id = scene_or_null != NULL ? camera_or_zero.id : 0u;
    v->hand = LNV_V3D_HAND_NONE_;
    if (v->camera.id != 0u) lnv_v3d_stop_(v);
    v->failed = false;
    lnv_v3d_ask_(v);
    return LNV_OK;
}

LnvResult lnv_viewport3d_set_config(LnvUi *ui, LnvNode node, const LnvViewport3DConfig *config)
{
    static const char fn[] = "lnv_viewport3d_set_config";
    LnvViewport3DState_ *v;
    LnvResult r = lnv_v3d_of_(ui, node, true, fn, &v);
    if (v == NULL) return r;
    if (config == NULL || !LNV_DESC_HAS(config, LnvViewport3DConfig, post)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: begin with lnv_viewport3d_config_init()", fn);
    }
    v->config = *config;
    v->failed = false;
    lnv_v3d_ask_(v);
    return LNV_OK;
}

LnvResult lnv_viewport3d_set_render_hook(LnvUi *ui, LnvNode node, LnvViewport3DRenderHook hook_or_null, void *user)
{
    LnvViewport3DState_ *v;
    LnvResult r = lnv_v3d_of_(ui, node, true, "lnv_viewport3d_set_render_hook", &v);
    if (v == NULL) return r;
    v->hook = hook_or_null;
    v->hook_user = user;
    lnv_v3d_ask_(v);
    return LNV_OK;
}

LnvResult lnv_viewport3d_invalidate(LnvUi *ui, LnvNode node)
{
    LnvViewport3DState_ *v;
    LnvResult r = lnv_v3d_of_(ui, node, true, "lnv_viewport3d_invalidate", &v);
    if (v != NULL) lnv_v3d_ask_(v);
    return r;
}

LnvResult lnv_viewport3d_set_orbit(LnvUi *ui, LnvNode node, const LnvViewport3DOrbit *orbit, bool animate)
{
    static const char fn[] = "lnv_viewport3d_set_orbit";
    LnvViewport3DState_ *v;
    LnvV3dPose_ p;
    LnvResult r = lnv_v3d_of_(ui, node, true, fn, &v);
    float lo, hi;
    if (v == NULL) return r;
    if (orbit == NULL || !lnv_v3d_finite3_(orbit->target) || !isfinite(orbit->distance) || !(orbit->distance > 0.0f) || !isfinite(orbit->yaw_rad) ||
        !isfinite(orbit->pitch_rad) || isnan(orbit->min_distance) || isnan(orbit->max_distance) ||
        (orbit->min_distance > 0.0f && orbit->max_distance > 0.0f && orbit->max_distance < orbit->min_distance)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: not a place for a camera", fn);
    }
    if (v->start == LNV_V3D_START_NONE_ || v->start == LNV_V3D_START_ORBIT_) v->extent = orbit->distance;
    v->min_distance = orbit->min_distance;
    v->max_distance = orbit->max_distance;
    lnv_v3d_limits_(v, &lo, &hi);
    p.target = orbit->target;
    p.distance = lnv_v3d_clamp_(orbit->distance, v->min_distance > 0.0f ? lo : 0.0f, v->max_distance > 0.0f ? hi : INFINITY);
    p.yaw = remainderf(orbit->yaw_rad, 2.0f * LNV_V3D_PI);
    p.pitch = lnv_v3d_clamp_(orbit->pitch_rad, -LNV_V3D_PITCH_MAX, LNV_V3D_PITCH_MAX);
    v->start = LNV_V3D_START_ORBIT_;
    v->start_pose = p;
    v->start_lens = v->lens;
    lnv_v3d_go_(v, p, false, animate);
    return LNV_OK;
}

LnvResult lnv_viewport3d_get_orbit(const LnvUi *ui, LnvNode node, LnvViewport3DOrbit *out_orbit)
{
    static const char fn[] = "lnv_viewport3d_get_orbit";
    LnvViewport3DState_ *v;
    LnvResult r = lnv_v3d_of_(ui, node, false, fn, &v);
    if (v == NULL) return r;
    LNV_VERIFY_ARG(out_orbit != NULL);
    out_orbit->target = v->pose.target;
    out_orbit->distance = v->pose.distance;
    out_orbit->yaw_rad = v->pose.yaw;
    out_orbit->pitch_rad = v->pose.pitch;
    lnv_v3d_limits_(v, &out_orbit->min_distance, &out_orbit->max_distance);
    return LNV_OK;
}

LnvResult lnv_viewport3d_set_camera(LnvUi *ui, LnvNode node, const LnvR3dCamera *camera)
{
    static const char fn[] = "lnv_viewport3d_set_camera";
    LnvViewport3DState_ *v;
    LnvR3dBounds box;
    LnvMat4 place;
    LnvVec3 eye, back;
    float ahead;
    int i;
    bool ok = true;
    LnvResult r = lnv_v3d_of_(ui, node, true, fn, &v);
    if (v == NULL) return r;
    if (camera == NULL || !LNV_DESC_HAS(camera, LnvR3dCamera, z_far)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: begin with lnv_r3d_camera_init()", fn);
    }
    for (i = 0; i < 16; ++i) ok = ok && isfinite(camera->view.m[i]);
    ok = ok && isfinite(camera->aspect) && isfinite(camera->z_near) && isfinite(camera->z_far) && camera->z_near >= 0.0f &&
         (camera->z_far == 0.0f || camera->z_far > camera->z_near) && lnv_mat4_invert(camera->view, &place) &&
         (camera->projection == LNV_R3D_PROJ_ORTHOGRAPHIC
              ? camera->ortho_width > 0.0f && isfinite(camera->ortho_width) && camera->ortho_height >= 0.0f && isfinite(camera->ortho_height)
              : camera->projection == LNV_R3D_PROJ_PERSPECTIVE && camera->fov_y_rad > 0.0f && camera->fov_y_rad < LNV_V3D_PI);
    if (!ok) return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: not a camera that sees something", fn);

    if (v->start == LNV_V3D_START_NONE_ && v->scene != NULL && lnv_s3d_bounds(v->scene, &box) == LNV_OK) {
        v->extent = lnv_v3d_box_radius_(box);
        v->pose.target = lnv_vec3_scale(lnv_vec3_add(box.min, box.max), 0.5f);
    }
    /* Turning goes on around the point in the middle of the picture that is as far away as what was looked at before. */
    eye = lnv_vec3(place.m[12], place.m[13], place.m[14]);
    back = lnv_vec3_normalize(lnv_vec3(place.m[8], place.m[9], place.m[10]));
    ahead = lnv_vec3_dot(lnv_vec3_sub(eye, v->pose.target), back);
    if (ahead > v->extent * 0.01f && isfinite(ahead)) v->pose.distance = ahead;
    v->pose.target = lnv_vec3_sub(eye, lnv_vec3_scale(back, v->pose.distance));
    v->pose.yaw = atan2f(back.x, back.z);
    v->pose.pitch = lnv_v3d_clamp_(asinf(lnv_v3d_clamp_(back.y, -1.0f, 1.0f)), -LNV_V3D_PITCH_MAX, LNV_V3D_PITCH_MAX);
    v->lens = *camera;
    v->ortho_distance = v->pose.distance;
    v->start = LNV_V3D_START_CAMERA_;
    v->start_pose = v->pose;
    v->start_lens = v->lens;
    v->hand = LNV_V3D_HAND_NONE_;
    lnv_v3d_go_(v, v->pose, true, false);
    return LNV_OK;
}

LnvResult lnv_viewport3d_get_camera(const LnvUi *ui, LnvNode node, LnvR3dCamera *out_camera)
{
    static const char fn[] = "lnv_viewport3d_get_camera";
    LnvViewport3DState_ *v;
    LnvResult r = lnv_v3d_of_(ui, node, false, fn, &v);
    if (v == NULL) return r;
    LNV_VERIFY_ARG(out_camera != NULL);
    lnv_v3d_camera_(v, out_camera);
    if (!(out_camera->aspect > 0.0f)) {
        const LnvRect area = lnv_v3d_area_(v);
        out_camera->aspect = area.w > 0.0f && area.h > 0.0f ? area.w / area.h : 1.0f;
    }
    return LNV_OK;
}

LnvResult lnv_viewport3d_fit_bounds(LnvUi *ui, LnvNode node, LnvR3dBounds world_bounds, bool animate)
{
    static const char fn[] = "lnv_viewport3d_fit_bounds";
    LnvViewport3DState_ *v;
    LnvV3dPose_ p;
    LnvResult r = lnv_v3d_of_(ui, node, true, fn, &v);
    if (v == NULL) return r;
    if (!lnv_v3d_finite3_(world_bounds.min) || !lnv_v3d_finite3_(world_bounds.max) || world_bounds.max.x < world_bounds.min.x ||
        world_bounds.max.y < world_bounds.min.y || world_bounds.max.z < world_bounds.min.z) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: not a box", fn);
    }
    p = lnv_v3d_goal_(v);
    v->start = LNV_V3D_START_FIT_;
    v->start_box = world_bounds;
    v->start_pose = p;
    lnv_v3d_fit_(v, &p);
    v->start_lens = v->lens;
    v->touched = false;
    lnv_v3d_go_(v, p, false, animate);
    return LNV_OK;
}
