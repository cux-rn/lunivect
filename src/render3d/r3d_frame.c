/*
 * Lunivect Render3D - frame recording, culling, sorting, GPU instancing batching,
 * HDR/MSAA forward PBR rendering, and tone mapping pass (T6-R3D-01, RFC-0024).
 * SPDX-License-Identifier: MIT
 */
#include "r3d_internal.h"

static void r3d_frame_fail_(LnvR3dFrame *f, LnvResult err, const char *msg)
{
    if (f == NULL || err == LNV_OK) return;
    if (f->sticky_error == LNV_OK) {
        f->sticky_error = err;
        (void)lnv_context_fail(f->r3d->ctx, err, "%s", msg);
    }
}

uint32_t lnv_r3d_pick_msaa_(const LnvRender3D *r3d, uint32_t req)
{
    const uint32_t most = r3d->caps.max_msaa_samples;
    uint32_t s = req != 0u ? req : r3d->desc.default_msaa_samples, n;
    if (s > most) s = most;
    s = s >= 8u ? 8u : (s >= 4u ? 4u : (s >= 2u ? 2u : 1u));
    if (s == 1u || (r3d->msaa_missing & s) == 0u) return s;
    for (n = s * 2u; n <= 8u && n <= most; n *= 2u) {
        if ((r3d->msaa_missing & n) == 0u) return n;
    }
    for (n = s / 2u; n > 1u; n /= 2u) {
        if ((r3d->msaa_missing & n) == 0u) return n;
    }
    return 1u;
}

LnvResult lnv_r3d_begin(LnvRender3D *r3d, const LnvR3dTarget *target, const LnvR3dCamera *camera,
                        LnvR3dFrame **out_frame)
{
    LnvGpuTextureDesc td;
    const LnvGpuFormatInfo *finfo;
    uint32_t vx, vy, vw, vh;
    float clear_alpha;
    float aspect;
    LnvMat4 proj;
    LnvR3dFrame *f;
    LnvResult r;

    if (out_frame != NULL) *out_frame = NULL;
    if (r3d == NULL || target == NULL || camera == NULL || out_frame == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    r = lnv_context_check_thread(r3d->ctx);
    if (r != LNV_OK) return r;
    if (r3d->frame.active) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_PRECONDITION, "lnv_r3d_begin: a Render3D frame is already open");
    }
    if (lnv_gpu_current_frame(r3d->device) == 0u) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_PRECONDITION, "lnv_r3d_begin: requires an open GPU frame");
    }
    if (target->size < (uint32_t)sizeof(LnvR3dTarget) || camera->size < (uint32_t)sizeof(LnvR3dCamera)) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_begin: invalid target or camera size");
    }
    if (target->msaa_samples != 0u && target->msaa_samples != 1u && target->msaa_samples != 2u &&
        target->msaa_samples != 4u && target->msaa_samples != 8u) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_r3d_begin: target msaa_samples must be 0, 1, 2, 4, or 8");
    }
    if (target->load != LNV_GPU_LOAD_CLEAR && target->load != LNV_GPU_LOAD_LOAD) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_begin: target load must be CLEAR or LOAD");
    }
    if (target->env.id != 0u && lnv_handle_table_get(&r3d->envs, target->env.id) == NULL) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_STALE_HANDLE, "lnv_r3d_begin: unknown/stale LnvR3dEnv handle");
    }
    if (target->post.size != 0u && target->post.anti_alias == LNV_R3D_AA_SMAA) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_NOT_IMPLEMENTED,
                                "lnv_r3d_begin: LNV_R3D_AA_SMAA is not implemented yet");
    }

    /* Validate camera parameters. */
    if (!lnv_r3d_mat4_is_finite_(&camera->view)) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_begin: non-finite camera view matrix");
    }
    if (camera->projection == LNV_R3D_PROJ_PERSPECTIVE) {
        if (!(camera->fov_y_rad > 0.0f && camera->fov_y_rad < LNV_R3D_PI_F) || !(camera->z_near > 0.0f) ||
            (camera->z_far != 0.0f && !(camera->z_far > camera->z_near))) {
            return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_r3d_begin: invalid perspective camera parameters");
        }
    } else if (camera->projection == LNV_R3D_PROJ_ORTHOGRAPHIC) {
        if (!(camera->ortho_width > 0.0f) || (camera->z_far != 0.0f && !(camera->z_far > camera->z_near))) {
            return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_r3d_begin: invalid orthographic camera parameters");
        }
    } else {
        return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_begin: unknown camera projection %u",
                                (unsigned)camera->projection);
    }

    /* Automatic device-loss generation recovery (RFC-0024 §6.3, OQ-4). */
    r = lnv_r3d_recover_if_needed_(r3d);
    if (r != LNV_OK) return r;

    /* Validate target color texture. */
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    r = lnv_gpu_texture_desc(r3d->device, target->color_texture, &td);
    if (r != LNV_OK) return r;
    if ((td.usage & LNV_GPU_TEXTURE_RENDER_TARGET) == 0u || td.width == 0u || td.height == 0u) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_r3d_begin: target->color_texture must be a RENDER_TARGET");
    }
    finfo = lnv_gpu_format_info(td.format);
    if (finfo == NULL) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_begin: unknown target texture format");
    }

    if (target->encoding > LNV_GPU_ENCODING_EXTENDED_SRGB ||
        (target->encoding == LNV_GPU_ENCODING_EXTENDED_SRGB && td.format != LNV_GPU_FORMAT_RGBA16_FLOAT)) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_r3d_begin: encoding %u does not exist or needs an RGBA16_FLOAT target", (unsigned)target->encoding);
    }

    if (target->viewport_px.w > 0.0f && target->viewport_px.h > 0.0f) {
        float x0 = lnv_clampf(target->viewport_px.x, 0.0f, (float)td.width);
        float y0 = lnv_clampf(target->viewport_px.y, 0.0f, (float)td.height);
        float x1 = lnv_clampf(target->viewport_px.x + target->viewport_px.w, x0, (float)td.width);
        float y1 = lnv_clampf(target->viewport_px.y + target->viewport_px.h, y0, (float)td.height);
        vx = (uint32_t)x0;
        vy = (uint32_t)y0;
        vw = (uint32_t)(x1 - x0);
        vh = (uint32_t)(y1 - y0);
        if (vw == 0u || vh == 0u) {
            return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_begin: clamped viewport is empty");
        }
    } else {
        vx = 0u;
        vy = 0u;
        vw = td.width;
        vh = td.height;
    }

    f = &r3d->frame;
    f->active = true;
    f->sticky_error = LNV_OK;
    f->target = *target;
    f->camera = *camera;
    f->target_w = td.width;
    f->target_h = td.height;
    f->target_format = td.format;
    f->target_encode = target->encoding == LNV_GPU_ENCODING_EXTENDED_SRGB ||
                       (!finfo->srgb && td.format != LNV_GPU_FORMAT_RGBA16_FLOAT && td.format != LNV_GPU_FORMAT_RGBA32_FLOAT);
    /* The picture is made and stored premultiplied, and the clear colour is not. */
    f->clear_stored = target->clear_color;
    if (f->target_encode) {
        f->clear_stored.r = lnv_linear_to_srgb(lnv_clampf(target->clear_color.r, 0.0f, 1.0f));
        f->clear_stored.g = lnv_linear_to_srgb(lnv_clampf(target->clear_color.g, 0.0f, 1.0f));
        f->clear_stored.b = lnv_linear_to_srgb(lnv_clampf(target->clear_color.b, 0.0f, 1.0f));
    }
    clear_alpha = lnv_clampf(target->clear_color.a, 0.0f, 1.0f);
    if (clear_alpha < 1.0f) {
        f->clear_stored.r *= clear_alpha;
        f->clear_stored.g *= clear_alpha;
        f->clear_stored.b *= clear_alpha;
        f->target.clear_color.r *= clear_alpha;
        f->target.clear_color.g *= clear_alpha;
        f->target.clear_color.b *= clear_alpha;
    }
    f->vp_x = vx;
    f->vp_y = vy;
    f->vp_w = vw;
    f->vp_h = vh;
    f->msaa_samples = lnv_r3d_pick_msaa_(r3d, target->msaa_samples);

    aspect = (camera->aspect > 0.0f) ? camera->aspect : ((float)vw / (float)vh);
    proj = lnv_r3d_proj_matrix_(camera, aspect, r3d->caps.reverse_z_active);
    f->view_proj = lnv_mat4_mul(proj, camera->view);
    f->camera_world_pos = lnv_r3d_camera_pos_from_view_(&camera->view);
    f->camera_forward = lnv_r3d_camera_forward_from_view_(&camera->view);
    lnv_r3d_extract_frustum_(&f->view_proj, r3d->caps.reverse_z_active, &f->frustum);

    f->light_count = 0u;
    f->culled_count = 0u;
    f->camera_item_count = 0u;
    f->shadow_only_item_count = 0u;
    f->shadow_only_limit_logged = false;
    lnv_vec_clear(&f->items);
    lnv_vec_clear(&f->instances);
    lnv_vec_clear(&f->inst_meta);
    lnv_vec_clear(&f->order);
    lnv_vec_clear(&f->skin_draws);
    lnv_vec_clear(&f->skin_joints);
    lnv_vec_clear(&f->particle_draws);

    *out_frame = f;
    return LNV_OK;
}

LnvResult lnv_r3d_frame_error(const LnvR3dFrame *frame)
{
    if (frame == NULL) return LNV_ERR_INVALID_ARGUMENT;
    return frame->sticky_error;
}

void lnv_r3d_frame_add_light(LnvR3dFrame *frame, const LnvR3dLight *light)
{
    LnvR3dLight copy;
    if (frame == NULL || !frame->active || frame->sticky_error != LNV_OK) return;
    if (lnv_context_check_thread(frame->r3d->ctx) != LNV_OK) {
        r3d_frame_fail_(frame, LNV_ERR_WRONG_THREAD, "lnv_r3d_frame_add_light: wrong thread");
        return;
    }
    if (light == NULL || light->size < (uint32_t)sizeof(LnvR3dLight)) {
        r3d_frame_fail_(frame, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_frame_add_light: invalid LnvR3dLight");
        return;
    }
    if (light->kind > LNV_R3D_LIGHT_SPOT) {
        r3d_frame_fail_(frame, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_frame_add_light: unknown light kind");
        return;
    }
    if (!lnv_r3d_vec3_is_finite_(light->position) || !lnv_r3d_vec3_is_finite_(light->direction) ||
        !lnv_r3d_vec3_is_finite_(light->color) || !(light->intensity >= 0.0f) || !(light->range >= 0.0f)) {
        r3d_frame_fail_(frame, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_frame_add_light: invalid light parameters");
        return;
    }
    if (frame->light_count >= LNV_R3D_MAX_FORWARD_LIGHTS) {
        r3d_frame_fail_(frame, LNV_ERR_LIMIT_EXCEEDED, "lnv_r3d_frame_add_light: exceeded max forward lights (64)");
        return;
    }
    copy = *light;
    if (copy.kind == LNV_R3D_LIGHT_DIRECTIONAL || copy.kind == LNV_R3D_LIGHT_SPOT) {
        float dlen = lnv_vec3_length(copy.direction);
        copy.direction = (dlen > 1e-7f) ? lnv_vec3_scale(copy.direction, 1.0f / dlen) : lnv_vec3(0.0f, -1.0f, 0.0f);
    }
    frame->lights[frame->light_count++] = copy;
}

static bool r3d_validate_mat_textures_(LnvR3dFrame *f, const LnvR3dMaterial_ *mat)
{
    uint32_t s;
    if (mat->kind == LNV_R3D_MATERIAL_CUSTOM &&
        lnv_handle_table_get(&f->r3d->shaders, mat->custom_shader_id) == NULL) {
        r3d_frame_fail_(f, LNV_ERR_STALE_HANDLE, "lnv_r3d_frame_draw: material references a destroyed LnvR3dShader");
        return false;
    }
    for (s = 0u; s < 5u; ++s) {
        if (mat->textures[s].id != 0u) {
            LnvGpuTextureDesc td;
            memset(&td, 0, sizeof(td));
            td.size = (uint32_t)sizeof(td);
            LnvResult r = lnv_gpu_texture_desc(f->r3d->device, mat->textures[s], &td);
            if (r != LNV_OK) {
                r3d_frame_fail_(f, r, "lnv_r3d_frame_draw: material references a destroyed GPU texture");
                return false;
            }
        }
    }
    return true;
}

void lnv_r3d_frame_draw_mesh_instanced(LnvR3dFrame *frame, LnvR3dMesh mesh, uint32_t submesh_index,
                                       LnvR3dMaterial mat, const LnvR3dInstance *instances, uint32_t count)
{
    LnvRender3D *r3d;
    const LnvR3dMesh_ *m;
    const LnvR3dMaterial_ *mt;
    LnvR3dBounds local_bounds;
    uint32_t inst_start;
    uint32_t vis_count = 0u;
    float depth_sum = 0.0f;
    uint32_t i;

    if (frame == NULL || !frame->active || frame->sticky_error != LNV_OK) return;
    r3d = frame->r3d;
    if (lnv_context_check_thread(r3d->ctx) != LNV_OK) {
        r3d_frame_fail_(frame, LNV_ERR_WRONG_THREAD, "lnv_r3d_frame_draw_mesh_instanced: wrong thread");
        return;
    }
    if (count == 0u) return;
    if (instances == NULL) {
        r3d_frame_fail_(frame, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_frame_draw_mesh_instanced: instances is NULL");
        return;
    }

    m = (const LnvR3dMesh_ *)lnv_handle_table_get(&r3d->meshes, mesh.id);
    if (m == NULL) {
        r3d_frame_fail_(frame, LNV_ERR_STALE_HANDLE, "lnv_r3d_frame_draw: stale LnvR3dMesh handle");
        return;
    }
    if (m->gpu_generation != r3d->gpu_generation) {
        r3d_frame_fail_(frame, LNV_ERR_DEVICE_LOST,
                        "lnv_r3d_frame_draw: mesh lacks LNV_R3D_MESH_RETAIN_CPU_COPY; call lnv_r3d_mesh_update after recovery");
        return;
    }
    if (submesh_index >= m->submesh_count) {
        r3d_frame_fail_(frame, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_frame_draw: submesh_index out of range");
        return;
    }

    mt = (const LnvR3dMaterial_ *)lnv_handle_table_get(&r3d->materials, mat.id);
    if (mt == NULL) {
        r3d_frame_fail_(frame, LNV_ERR_STALE_HANDLE, "lnv_r3d_frame_draw: stale LnvR3dMaterial handle");
        return;
    }
    if (!r3d_validate_mat_textures_(frame, mt)) return;

    local_bounds = m->submeshes[submesh_index].bounds;
    inst_start = (uint32_t)frame->instances.count;

    {
        uint32_t cam_count = 0u;
        for (i = 0u; i < count; ++i) {
            LnvR3dBounds wb;
            LnvR3dInstanceGpu_ gpu_inst;
            LnvR3dInstMeta_ meta;
            bool in_cam;
            if (!lnv_r3d_mat4_is_finite_(&instances[i].world)) {
                r3d_frame_fail_(frame, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_frame_draw: non-finite world matrix");
                return;
            }
            wb = lnv_r3d_transform_bounds_(local_bounds, &instances[i].world);
            in_cam = lnv_r3d_frustum_intersects_bounds_(&frame->frustum, wb);
            if (!in_cam) {
                frame->culled_count++;
                /* Retain off-frustum opaque/mask shadow casters only when shadows are active;
                 * blended materials do not cast shadows (31#2). */
                if (!mt->cast_shadows || mt->alpha_mode == LNV_R3D_ALPHA_BLEND ||
                    r3d->shadow_depth_format == LNV_GPU_FORMAT_UNDEFINED) {
                    continue;
                }
            }

            memcpy(gpu_inst.world_col, instances[i].world.m, sizeof(gpu_inst.world_col));
            if (instances[i].tint.r == 0.0f && instances[i].tint.g == 0.0f &&
                instances[i].tint.b == 0.0f && instances[i].tint.a == 0.0f) {
                gpu_inst.tint[0] = 1.0f;
                gpu_inst.tint[1] = 1.0f;
                gpu_inst.tint[2] = 1.0f;
                gpu_inst.tint[3] = 1.0f;
            } else {
                gpu_inst.tint[0] = instances[i].tint.r;
                gpu_inst.tint[1] = instances[i].tint.g;
                gpu_inst.tint[2] = instances[i].tint.b;
                gpu_inst.tint[3] = instances[i].tint.a;
            }
            meta.world_bounds = wb;
            meta.in_camera = in_cam ? 1u : 0u;
            if (lnv_vec_push(&frame->instances, &gpu_inst) != LNV_OK) {
                r3d_frame_fail_(frame, LNV_ERR_OUT_OF_MEMORY, "lnv_r3d_frame_draw: out of memory");
                return;
            }
            if (lnv_vec_push(&frame->inst_meta, &meta) != LNV_OK) {
                frame->instances.count--;
                r3d_frame_fail_(frame, LNV_ERR_OUT_OF_MEMORY, "lnv_r3d_frame_draw: out of memory");
                return;
            }
            if (in_cam) {
                LnvVec3 center = lnv_vec3((wb.min.x + wb.max.x) * 0.5f, (wb.min.y + wb.max.y) * 0.5f,
                                          (wb.min.z + wb.max.z) * 0.5f);
                depth_sum += lnv_vec3_dot(lnv_vec3_sub(center, frame->camera_world_pos), frame->camera_forward);
                cam_count++;
            }
            vis_count++;
        }

        if (vis_count == 0u) return;

        if (cam_count > 0u) {
            if (frame->camera_item_count >= r3d->max_draw_items) {
                frame->instances.count = inst_start;
                frame->inst_meta.count = inst_start;
                r3d_frame_fail_(frame, LNV_ERR_LIMIT_EXCEEDED, "lnv_r3d_frame_draw: exceeded max_draw_items");
                return;
            }
        } else {
            if (frame->shadow_only_item_count >= r3d->max_draw_items) {
                frame->instances.count = inst_start;
                frame->inst_meta.count = inst_start;
                if (!frame->shadow_only_limit_logged) {
                    frame->shadow_only_limit_logged = true;
                    lnv_log_write(lnv_log_default_sink(), LNV_LOG_WARN, "render3d", __FILE__, __LINE__,
                                  "lnv_r3d_frame_draw: off-frustum shadow-only item limit (%u) reached; dropping extras",
                                  r3d->max_draw_items);
                }
                return;
            }
        }

        {
            LnvR3dDrawItem_ item;
            item.mesh_id = mesh.id;
            item.mat_id = mat.id;
            item.submesh_index = submesh_index;
            item.inst_offset = inst_start;
            item.inst_count = vis_count;
            item.skin_index = -1;
            item.view_depth = (cam_count > 0u) ? (depth_sum / (float)cam_count) : 0.0f;
            item.is_blend = (mt->alpha_mode == LNV_R3D_ALPHA_BLEND) ? 1u : 0u;
            item.in_camera_any = (cam_count > 0u) ? 1u : 0u;
            if (lnv_vec_push(&frame->items, &item) != LNV_OK) {
                frame->instances.count = inst_start;
                frame->inst_meta.count = inst_start;
                r3d_frame_fail_(frame, LNV_ERR_OUT_OF_MEMORY, "lnv_r3d_frame_draw: out of memory");
                return;
            }
            if (cam_count > 0u) frame->camera_item_count++;
            else frame->shadow_only_item_count++;
        }
    }
}

void lnv_r3d_frame_draw_mesh(LnvR3dFrame *frame, LnvR3dMesh mesh, uint32_t submesh_index,
                             LnvR3dMaterial mat, const LnvMat4 *world_matrix)
{
    LnvR3dInstance inst;
    if (frame == NULL || !frame->active || frame->sticky_error != LNV_OK) return;
    if (world_matrix == NULL) {
        r3d_frame_fail_(frame, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_frame_draw_mesh: world_matrix is NULL");
        return;
    }
    memset(&inst, 0, sizeof(inst));
    inst.world = *world_matrix;
    lnv_r3d_frame_draw_mesh_instanced(frame, mesh, submesh_index, mat, &inst, 1u);
}

void lnv_r3d_frame_draw_mesh_skinned(LnvR3dFrame *frame, LnvR3dMesh mesh, uint32_t submesh_index,
                                     LnvR3dMaterial mat, const LnvMat4 *world_matrix,
                                     const LnvMat4 *joint_matrices, uint32_t joint_count,
                                     const float *morph_weights, uint32_t morph_count)
{
    LnvRender3D *r3d;
    const LnvR3dMesh_ *m;
    const LnvR3dMaterial_ *mt;
    uint32_t eff_joints, eff_morphs, i;
    LnvR3dBounds wb;
    LnvVec3 center;
    LnvR3dInstanceGpu_ gpu_inst;
    LnvR3dDrawItem_ item;
    int32_t skin_idx = -1;

    if (frame == NULL || !frame->active || frame->sticky_error != LNV_OK) return;
    r3d = frame->r3d;
    if (lnv_context_check_thread(r3d->ctx) != LNV_OK) {
        r3d_frame_fail_(frame, LNV_ERR_WRONG_THREAD, "lnv_r3d_frame_draw_mesh_skinned: wrong thread");
        return;
    }
    if (world_matrix == NULL || !lnv_r3d_mat4_is_finite_(world_matrix)) {
        r3d_frame_fail_(frame, LNV_ERR_INVALID_ARGUMENT,
                        "lnv_r3d_frame_draw_mesh_skinned: NULL or non-finite world_matrix");
        return;
    }
    if (joint_count > LNV_R3D_MAX_JOINTS) {
        r3d_frame_fail_(frame, LNV_ERR_LIMIT_EXCEEDED,
                        "lnv_r3d_frame_draw_mesh_skinned: joint_count exceeds LNV_R3D_MAX_JOINTS");
        return;
    }
    if (joint_count > 0u && joint_matrices == NULL) {
        r3d_frame_fail_(frame, LNV_ERR_INVALID_ARGUMENT,
                        "lnv_r3d_frame_draw_mesh_skinned: joint_matrices is NULL with joint_count > 0");
        return;
    }
    if (morph_count > LNV_R3D_MAX_MORPH_TARGETS) {
        r3d_frame_fail_(frame, LNV_ERR_LIMIT_EXCEEDED,
                        "lnv_r3d_frame_draw_mesh_skinned: morph_count exceeds LNV_R3D_MAX_MORPH_TARGETS");
        return;
    }
    if (morph_count > 0u && morph_weights == NULL) {
        r3d_frame_fail_(frame, LNV_ERR_INVALID_ARGUMENT,
                        "lnv_r3d_frame_draw_mesh_skinned: morph_weights is NULL with morph_count > 0");
        return;
    }
    if (frame->camera_item_count >= (size_t)r3d->max_draw_items) {
        r3d_frame_fail_(frame, LNV_ERR_LIMIT_EXCEEDED,
                        "lnv_r3d_frame_draw_mesh_skinned: draw item limit exceeded");
        return;
    }

    m = (const LnvR3dMesh_ *)lnv_handle_table_get(&r3d->meshes, mesh.id);
    if (m == NULL) {
        r3d_frame_fail_(frame, LNV_ERR_STALE_HANDLE, "lnv_r3d_frame_draw_mesh_skinned: stale LnvR3dMesh handle");
        return;
    }
    if (m->gpu_generation != r3d->gpu_generation) {
        r3d_frame_fail_(frame, LNV_ERR_DEVICE_LOST,
                        "lnv_r3d_frame_draw_mesh_skinned: mesh lacks LNV_R3D_MESH_RETAIN_CPU_COPY; call lnv_r3d_mesh_update after recovery");
        return;
    }
    if (submesh_index >= m->submesh_count) {
        r3d_frame_fail_(frame, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_frame_draw_mesh_skinned: submesh_index out of range");
        return;
    }

    mt = (const LnvR3dMaterial_ *)lnv_handle_table_get(&r3d->materials, mat.id);
    if (mt == NULL) {
        r3d_frame_fail_(frame, LNV_ERR_STALE_HANDLE, "lnv_r3d_frame_draw_mesh_skinned: stale LnvR3dMaterial handle");
        return;
    }
    if (!r3d_validate_mat_textures_(frame, mt)) return;

    for (i = 0u; i < joint_count; ++i) {
        if (!lnv_r3d_mat4_is_finite_(&joint_matrices[i])) {
            r3d_frame_fail_(frame, LNV_ERR_INVALID_ARGUMENT,
                            "lnv_r3d_frame_draw_mesh_skinned: non-finite joint matrix");
            return;
        }
    }
    for (i = 0u; i < morph_count; ++i) {
        if (!isfinite(morph_weights[i])) {
            r3d_frame_fail_(frame, LNV_ERR_INVALID_ARGUMENT,
                            "lnv_r3d_frame_draw_mesh_skinned: non-finite morph weight");
            return;
        }
    }

    eff_joints = (m->has_skin && m->skin_vb.id != 0u) ? joint_count : 0u;
    eff_morphs = (m->skin_vb.id != 0u && m->morph_target_count > 0u)
                     ? (morph_count < m->morph_target_count ? morph_count : m->morph_target_count)
                     : 0u;

    if (eff_joints > 0u || eff_morphs > 0u) {
        LnvR3dSkinDraw_ sd;
        memset(&sd, 0, sizeof(sd));
        sd.joint_offset = (uint32_t)frame->skin_joints.count;
        sd.joint_count = eff_joints;
        sd.morph_count = eff_morphs;
        for (i = 0u; i < eff_morphs; ++i) sd.morph_weights[i] = morph_weights[i];
        if (eff_joints > 0u) {
            size_t old_n = frame->skin_joints.count;
            size_t add_n = (size_t)eff_joints * 12u;
            if (lnv_vec_resize(&frame->skin_joints, old_n + add_n) != LNV_OK) {
                r3d_frame_fail_(frame, LNV_ERR_OUT_OF_MEMORY, "lnv_r3d_frame_draw_mesh_skinned: out of memory");
                return;
            }
            lnv_r3d_pack_skin_joints_3x4_(joint_matrices, eff_joints,
                                          (float *)frame->skin_joints.data + old_n);
        }
        skin_idx = (int32_t)frame->skin_draws.count;
        if (lnv_vec_push(&frame->skin_draws, &sd) != LNV_OK) {
            r3d_frame_fail_(frame, LNV_ERR_OUT_OF_MEMORY, "lnv_r3d_frame_draw_mesh_skinned: out of memory");
            return;
        }
    }

    memcpy(gpu_inst.world_col, world_matrix->m, sizeof(gpu_inst.world_col));
    gpu_inst.tint[0] = 1.0f;
    gpu_inst.tint[1] = 1.0f;
    gpu_inst.tint[2] = 1.0f;
    gpu_inst.tint[3] = 1.0f;
    item.inst_offset = (uint32_t)frame->instances.count;
    wb = lnv_r3d_transform_bounds_(m->submeshes[submesh_index].bounds, world_matrix);
    {
        LnvR3dInstMeta_ meta;
        meta.world_bounds = wb;
        meta.in_camera = 1u;
        if (lnv_vec_push(&frame->instances, &gpu_inst) != LNV_OK) {
            r3d_frame_fail_(frame, LNV_ERR_OUT_OF_MEMORY, "lnv_r3d_frame_draw_mesh_skinned: out of memory");
            return;
        }
        if (lnv_vec_push(&frame->inst_meta, &meta) != LNV_OK) {
            frame->instances.count--;
            r3d_frame_fail_(frame, LNV_ERR_OUT_OF_MEMORY, "lnv_r3d_frame_draw_mesh_skinned: out of memory");
            return;
        }
    }
    center = lnv_vec3((wb.min.x + wb.max.x) * 0.5f, (wb.min.y + wb.max.y) * 0.5f, (wb.min.z + wb.max.z) * 0.5f);
    item.mesh_id = mesh.id;
    item.mat_id = mat.id;
    item.submesh_index = submesh_index;
    item.inst_count = 1u;
    item.skin_index = skin_idx;
    item.view_depth = lnv_vec3_dot(lnv_vec3_sub(center, frame->camera_world_pos), frame->camera_forward);
    item.is_blend = (mt->alpha_mode == LNV_R3D_ALPHA_BLEND) ? 1u : 0u;
    item.in_camera_any = 1u;
    if (lnv_vec_push(&frame->items, &item) != LNV_OK) {
        r3d_frame_fail_(frame, LNV_ERR_OUT_OF_MEMORY, "lnv_r3d_frame_draw_mesh_skinned: out of memory");
        return;
    }
    frame->camera_item_count++;
}

void lnv_r3d_frame_draw_particles(LnvR3dFrame *frame, LnvR3dParticleSystem particles, const LnvMat4 *world_matrix)
{
    LnvRender3D *r3d;
    LnvR3dPartDrawItem_ item;
    if (frame == NULL || !frame->active || frame->sticky_error != LNV_OK) return;
    r3d = frame->r3d;
    if (lnv_context_check_thread(r3d->ctx) != LNV_OK) {
        r3d_frame_fail_(frame, LNV_ERR_WRONG_THREAD, "lnv_r3d_frame_draw_particles: wrong thread");
        return;
    }
    if (world_matrix == NULL || !lnv_r3d_mat4_is_finite_(world_matrix)) {
        r3d_frame_fail_(frame, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_frame_draw_particles: invalid world_matrix");
        return;
    }
    if (lnv_handle_table_get(&r3d->particles, particles.id) == NULL) {
        r3d_frame_fail_(frame, LNV_ERR_STALE_HANDLE, "lnv_r3d_frame_draw_particles: stale LnvR3dParticleSystem handle");
        return;
    }
    item.ps_id = particles.id;
    item.world = *world_matrix;
    if (lnv_vec_push(&frame->particle_draws, &item) != LNV_OK) {
        r3d_frame_fail_(frame, LNV_ERR_OUT_OF_MEMORY, "lnv_r3d_frame_draw_particles: out of memory");
        return;
    }
}

/* ---- Deterministic in-place heapsort for draw-item order (zero allocation, C17/C++17) -------- */

static int r3d_item_cmp_(const LnvR3dDrawItem_ *a, const LnvR3dDrawItem_ *b)
{
    if (a->is_blend != b->is_blend) return a->is_blend < b->is_blend ? -1 : 1;
    if (a->is_blend == 0u) {
        /* Opaque & mask: group by (material, mesh, submesh) for automatic instancing, then front-to-back. */
        if (a->mat_id != b->mat_id) return a->mat_id < b->mat_id ? -1 : 1;
        if (a->mesh_id != b->mesh_id) return a->mesh_id < b->mesh_id ? -1 : 1;
        if (a->submesh_index != b->submesh_index) return a->submesh_index < b->submesh_index ? -1 : 1;
        if (a->view_depth != b->view_depth) return a->view_depth < b->view_depth ? -1 : 1;
        return 0;
    } else {
        /* Transparent blend: strictly back-to-front (largest view_depth first). */
        if (a->view_depth != b->view_depth) return a->view_depth > b->view_depth ? -1 : 1;
        if (a->mat_id != b->mat_id) return a->mat_id < b->mat_id ? -1 : 1;
        if (a->mesh_id != b->mesh_id) return a->mesh_id < b->mesh_id ? -1 : 1;
        return 0;
    }
}

static void r3d_sift_down_(uint32_t *ord, const LnvR3dDrawItem_ *items, size_t start, size_t end)
{
    size_t root = start;
    while (root * 2u + 1u <= end) {
        size_t child = root * 2u + 1u;
        size_t swap_idx = root;
        if (r3d_item_cmp_(&items[ord[swap_idx]], &items[ord[child]]) < 0) swap_idx = child;
        if (child + 1u <= end && r3d_item_cmp_(&items[ord[swap_idx]], &items[ord[child + 1u]]) < 0) {
            swap_idx = child + 1u;
        }
        if (swap_idx == root) return;
        {
            uint32_t tmp = ord[root];
            ord[root] = ord[swap_idx];
            ord[swap_idx] = tmp;
        }
        root = swap_idx;
    }
}

static void r3d_sort_order_(uint32_t *ord, const LnvR3dDrawItem_ *items, size_t n)
{
    size_t i;
    if (n <= 1u) return;
    for (i = n / 2u; i > 0u; --i) {
        r3d_sift_down_(ord, items, i - 1u, n - 1u);
    }
    for (i = n - 1u; i > 0u; --i) {
        uint32_t tmp = ord[0];
        ord[0] = ord[i];
        ord[i] = tmp;
        r3d_sift_down_(ord, items, 0u, i - 1u);
    }
}

static uint32_t r3d_triangles_for_draw_(LnvGpuTopology topo, uint32_t index_count, uint32_t inst_count)
{
    if (topo == LNV_GPU_TOPOLOGY_TRIANGLE_LIST) return (index_count / 3u) * inst_count;
    return 0u;
}

static bool r3d_item_mesh_valid_(const LnvR3dMesh_ *m, const LnvR3dDrawItem_ *it)
{
    /* Re-validate after recording in case lnv_r3d_mesh_update shrunk submeshes or dropped skinning mid-frame. */
    if (m == NULL || m->vb.id == 0u || it->submesh_index >= m->submesh_count) return false;
    if (it->skin_index >= 0 && m->skin_vb.id == 0u) return false;
    return true;
}

static LnvResult r3d_bind_skin_group3_(LnvRender3D *r3d, LnvGpuCommandBuffer *cmd, const LnvR3dMesh_ *mesh,
                                       const LnvR3dSkinDraw_ *sd, uint32_t ubo_align, LnvR3dStats *stats)
{
    LnvGpuTransient skin_tr, morph_tr;
    LnvR3dMorphUbo_ mubo;
    LnvGpuBindGroupEntry bg3[3];
    LnvGpuBindGroupDesc bgd;
    LnvResult r;
    uint32_t i, eff_morphs;

    r = lnv_gpu_frame_alloc(r3d->device, sizeof(LnvR3dSkinUbo_), ubo_align, &skin_tr);
    if (r != LNV_OK) return r;
    if (sd->joint_count > 0u) {
        size_t copy_bytes = (size_t)sd->joint_count * 12u * sizeof(float);
        memcpy(skin_tr.data, (const float *)r3d->frame.skin_joints.data + sd->joint_offset, copy_bytes);
        stats->upload_bytes += (uint64_t)copy_bytes;
    }

    eff_morphs = sd->morph_count < mesh->morph_target_count ? sd->morph_count : mesh->morph_target_count;
    memset(&mubo, 0, sizeof(mubo));
    for (i = 0u; i < 4u && i < eff_morphs; ++i) mubo.morph_w0[i] = sd->morph_weights[i];
    for (i = 4u; i < 8u && i < eff_morphs; ++i) mubo.morph_w1[i - 4u] = sd->morph_weights[i];
    mubo.morph_info0[0] = (float)eff_morphs;
    mubo.morph_info0[1] = (float)mesh->vertex_count;
    mubo.morph_info0[2] = (float)(mesh->morph_tex_width > 0u ? mesh->morph_tex_width : 1u);
    mubo.morph_info1[0] = (mesh->has_skin && sd->joint_count > 0u) ? 1.0f : 0.0f;
    mubo.morph_info1[1] = (float)sd->joint_count;

    r = lnv_gpu_frame_alloc(r3d->device, sizeof(LnvR3dMorphUbo_), ubo_align, &morph_tr);
    if (r != LNV_OK) return r;
    memcpy(morph_tr.data, &mubo, sizeof(mubo));
    stats->upload_bytes += sizeof(mubo);

    memset(bg3, 0, sizeof(bg3));
    bg3[0].binding = 0u;
    bg3[0].buffer = skin_tr.buffer;
    bg3[0].offset = skin_tr.offset;
    bg3[0].range = sizeof(LnvR3dSkinUbo_);
    bg3[1].binding = 1u;
    bg3[1].buffer = morph_tr.buffer;
    bg3[1].offset = morph_tr.offset;
    bg3[1].range = sizeof(LnvR3dMorphUbo_);
    bg3[2].binding = 2u;
    if (r3d->caps.gpu_morph_storage) {
        bg3[2].buffer = (mesh->morph_buf.id != 0u) ? mesh->morph_buf : r3d->default_morph_buf;
    } else {
        bg3[2].texture = (mesh->morph_tex.id != 0u) ? mesh->morph_tex : r3d->default_morph_tex;
    }
    bgd.entries = bg3;
    bgd.entry_count = 3u;
    lnv_gpu_cmd_set_bind_group(cmd, 3u, &bgd);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 1u, mesh->skin_vb, 0u);
    return LNV_OK;
}

static LnvResult r3d_flush_batch_(LnvRender3D *r3d, LnvGpuCommandBuffer *cmd, const LnvR3dMesh_ *mesh,
                                  uint32_t submesh_index, const LnvR3dMaterial_ *mat,
                                  const LnvR3dInstanceGpu_ *batch_insts, uint32_t batch_count, int32_t skin_index,
                                  LnvGpuPipeline *bound_pipe, uint64_t *bound_mat_id, uint64_t *bound_mesh_id,
                                  LnvR3dStats *stats)
{
    const LnvR3dSubmesh *sm = &mesh->submeshes[submesh_index];
    LnvR3dPipeKey_ pk;
    LnvGpuPipeline pipe = {0};
    LnvGpuTransient inst_tr;
    LnvGpuBindGroupEntry bg2;
    LnvGpuBindGroupDesc bgd;
    uint32_t ubo_align = r3d->gpu_caps.uniform_offset_alignment;
    LnvResult r;

    if (ubo_align == 0u) ubo_align = 256u;
    memset(&pk, 0, sizeof(pk));
    pk.topology = sm->topology;
    pk.alpha_mode = mat->alpha_mode;
    pk.double_sided = mat->double_sided ? 1u : 0u;
    pk.sample_count = r3d->frame.msaa_samples;
    pk.color_format = r3d->caps.hdr_format;
    pk.depth_format = r3d->caps.depth_format;
    pk.reverse_z = r3d->caps.reverse_z_active ? 1u : 0u;
    pk.skinned = (skin_index >= 0) ? 1u : 0u;
    pk.custom_shader_id = (mat->kind == LNV_R3D_MATERIAL_CUSTOM) ? mat->custom_shader_id : 0u;

    r = lnv_r3d_get_pbr_pipeline_(r3d, &pk, &pipe);
    if (r != LNV_OK) return r;
    if (pipe.id != bound_pipe->id) {
        lnv_gpu_cmd_set_pipeline(cmd, pipe);
        *bound_pipe = pipe;
    }

    if (*bound_mat_id != (uint64_t)(uintptr_t)mat) {
        if (mat->kind == LNV_R3D_MATERIAL_CUSTOM) {
            LnvGpuTransient cmat_tr, cub_tr;
            LnvR3dCustomMatUbo_ cmat;
            LnvGpuBindGroupEntry bg1[6];
            r = lnv_gpu_frame_alloc(r3d->device, sizeof(cmat), ubo_align, &cmat_tr);
            if (r != LNV_OK) return r;
            cmat.flags[0] = (float)mat->alpha_mode;
            cmat.flags[1] = mat->ubo.emissive_alpha[3];
            cmat.flags[2] = mat->receive_shadows ? 1.0f : 0.0f;
            cmat.flags[3] = mat->double_sided ? 1.0f : 0.0f;
            memcpy(cmat_tr.data, &cmat, sizeof(cmat));
            stats->upload_bytes += sizeof(cmat);

            r = lnv_gpu_frame_alloc(r3d->device, LNV_R3D_MAX_CUSTOM_UNIFORM_SIZE, ubo_align, &cub_tr);
            if (r != LNV_OK) return r;
            memset(cub_tr.data, 0, LNV_R3D_MAX_CUSTOM_UNIFORM_SIZE);
            if (mat->custom_uniform_size > 0u) {
                memcpy(cub_tr.data, mat->custom_uniforms, mat->custom_uniform_size);
                stats->upload_bytes += mat->custom_uniform_size;
            }

            memset(bg1, 0, sizeof(bg1));
            bg1[0].binding = 0u; bg1[0].buffer = cmat_tr.buffer; bg1[0].offset = cmat_tr.offset; bg1[0].range = sizeof(cmat);
            bg1[1].binding = 1u; bg1[1].buffer = cub_tr.buffer;  bg1[1].offset = cub_tr.offset;  bg1[1].range = LNV_R3D_MAX_CUSTOM_UNIFORM_SIZE;
            bg1[2].binding = 2u; bg1[2].texture = (mat->textures[0].id != 0u) ? mat->textures[0] : r3d->default_white;
            bg1[3].binding = 3u; bg1[3].texture = (mat->textures[1].id != 0u) ? mat->textures[1] : r3d->default_white;
            bg1[4].binding = 4u; bg1[4].sampler = (mat->samplers[0].id != 0u) ? mat->samplers[0] : r3d->default_sampler;
            bg1[5].binding = 5u; bg1[5].sampler = (mat->samplers[1].id != 0u) ? mat->samplers[1] : r3d->default_sampler;
            bgd.entries = bg1;
            bgd.entry_count = 6u;
            lnv_gpu_cmd_set_bind_group(cmd, 1u, &bgd);
        } else {
            LnvGpuTransient mat_tr;
            LnvGpuBindGroupEntry bg1[11];
            uint32_t s;
            r = lnv_gpu_frame_alloc(r3d->device, sizeof(LnvR3dMaterialUbo_), ubo_align, &mat_tr);
            if (r != LNV_OK) return r;
            memcpy(mat_tr.data, &mat->ubo, sizeof(LnvR3dMaterialUbo_));
            stats->upload_bytes += sizeof(LnvR3dMaterialUbo_);

            memset(bg1, 0, sizeof(bg1));
            bg1[0].binding = 0u;
            bg1[0].buffer = mat_tr.buffer;
            bg1[0].offset = mat_tr.offset;
            bg1[0].range = sizeof(LnvR3dMaterialUbo_);
            for (s = 0u; s < 5u; ++s) {
                LnvGpuTexture def_tex = (s == 2u) ? r3d->default_normal : r3d->default_white;
                bg1[1u + s].binding = 1u + s;
                bg1[1u + s].texture = (mat->textures[s].id != 0u) ? mat->textures[s] : def_tex;
                bg1[6u + s].binding = 6u + s;
                bg1[6u + s].sampler = (mat->samplers[s].id != 0u) ? mat->samplers[s] : r3d->default_sampler;
            }
            bgd.entries = bg1;
            bgd.entry_count = 11u;
            lnv_gpu_cmd_set_bind_group(cmd, 1u, &bgd);
        }
        *bound_mat_id = (uint64_t)(uintptr_t)mat;
    }

    if (*bound_mesh_id != (uint64_t)(uintptr_t)mesh) {
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, mesh->vb, 0u);
        if (mesh->index_format != LNV_R3D_INDEX_NONE) {
            LnvGpuIndexFormat ifmt =
                (mesh->index_format == LNV_R3D_INDEX_UINT16) ? LNV_GPU_INDEX_U16 : LNV_GPU_INDEX_U32;
            lnv_gpu_cmd_set_index_buffer(cmd, mesh->ib, 0u, ifmt);
        }
        *bound_mesh_id = (uint64_t)(uintptr_t)mesh;
    }

    if (skin_index >= 0) {
        const LnvR3dSkinDraw_ *sd = LNV_VEC_AT(&r3d->frame.skin_draws, LnvR3dSkinDraw_, (size_t)skin_index);
        r = r3d_bind_skin_group3_(r3d, cmd, mesh, sd, ubo_align, stats);
        if (r != LNV_OK) return r;
    }

    r = lnv_gpu_frame_alloc(r3d->device, sizeof(LnvR3dInstanceUbo_), ubo_align, &inst_tr);
    if (r != LNV_OK) return r;
    memcpy(inst_tr.data, batch_insts, (size_t)batch_count * sizeof(LnvR3dInstanceGpu_));
    stats->upload_bytes += (uint64_t)batch_count * sizeof(LnvR3dInstanceGpu_);

    memset(&bg2, 0, sizeof(bg2));
    bg2.binding = 0u;
    bg2.buffer = inst_tr.buffer;
    bg2.offset = inst_tr.offset;
    bg2.range = sizeof(LnvR3dInstanceUbo_);
    bgd.entries = &bg2;
    bgd.entry_count = 1u;
    lnv_gpu_cmd_set_bind_group(cmd, 2u, &bgd);

    if (mesh->index_format != LNV_R3D_INDEX_NONE) {
        lnv_gpu_cmd_draw_indexed(cmd, sm->index_count, batch_count, sm->index_offset, sm->vertex_offset, 0u);
    } else {
        lnv_gpu_cmd_draw(cmd, sm->index_count, batch_count, sm->index_offset, 0u);
    }

    stats->draw_calls++;
    if (batch_count > 1u) stats->instanced_batches++;
    stats->total_instances += batch_count;
    stats->triangles += r3d_triangles_for_draw_(sm->topology, sm->index_count, batch_count);
    return LNV_OK;
}

static LnvResult r3d_flush_shadow_batch_(LnvRender3D *r3d, LnvGpuCommandBuffer *cmd, const LnvR3dMesh_ *mesh,
                                         uint32_t submesh_index, const LnvR3dMaterial_ *mat,
                                         const LnvR3dInstanceGpu_ *batch_insts, uint32_t batch_count,
                                         int32_t skin_index, LnvGpuPipeline *bound_pipe, uint64_t *bound_mesh_id,
                                         LnvR3dStats *stats)
{
    const LnvR3dSubmesh *sm = &mesh->submeshes[submesh_index];
    LnvR3dShadowPipeKey_ sk;
    LnvGpuPipeline pipe = {0};
    LnvGpuTransient inst_tr;
    LnvGpuBindGroupEntry bg2;
    LnvGpuBindGroupDesc bgd;
    uint32_t ubo_align = r3d->gpu_caps.uniform_offset_alignment;
    LnvResult r;

    if (ubo_align == 0u) ubo_align = 256u;
    memset(&sk, 0, sizeof(sk));
    sk.topology = sm->topology;
    sk.double_sided = mat->double_sided ? 1u : 0u;
    sk.depth_format = r3d->shadow_depth_format;
    sk.skinned = (skin_index >= 0) ? 1u : 0u;

    r = lnv_r3d_get_shadow_pipeline_(r3d, &sk, &pipe);
    if (r != LNV_OK) return r;
    if (pipe.id != bound_pipe->id) {
        lnv_gpu_cmd_set_pipeline(cmd, pipe);
        *bound_pipe = pipe;
    }

    if (*bound_mesh_id != (uint64_t)(uintptr_t)mesh) {
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, mesh->vb, 0u);
        if (mesh->index_format != LNV_R3D_INDEX_NONE) {
            LnvGpuIndexFormat ifmt =
                (mesh->index_format == LNV_R3D_INDEX_UINT16) ? LNV_GPU_INDEX_U16 : LNV_GPU_INDEX_U32;
            lnv_gpu_cmd_set_index_buffer(cmd, mesh->ib, 0u, ifmt);
        }
        *bound_mesh_id = (uint64_t)(uintptr_t)mesh;
    }

    if (skin_index >= 0) {
        const LnvR3dSkinDraw_ *sd = LNV_VEC_AT(&r3d->frame.skin_draws, LnvR3dSkinDraw_, (size_t)skin_index);
        r = r3d_bind_skin_group3_(r3d, cmd, mesh, sd, ubo_align, stats);
        if (r != LNV_OK) return r;
    }

    r = lnv_gpu_frame_alloc(r3d->device, sizeof(LnvR3dInstanceUbo_), ubo_align, &inst_tr);
    if (r != LNV_OK) return r;
    memcpy(inst_tr.data, batch_insts, (size_t)batch_count * sizeof(LnvR3dInstanceGpu_));
    stats->upload_bytes += (uint64_t)batch_count * sizeof(LnvR3dInstanceGpu_);

    memset(&bg2, 0, sizeof(bg2));
    bg2.binding = 0u;
    bg2.buffer = inst_tr.buffer;
    bg2.offset = inst_tr.offset;
    bg2.range = sizeof(LnvR3dInstanceUbo_);
    bgd.entries = &bg2;
    bgd.entry_count = 1u;
    lnv_gpu_cmd_set_bind_group(cmd, 2u, &bgd);

    if (mesh->index_format != LNV_R3D_INDEX_NONE) {
        lnv_gpu_cmd_draw_indexed(cmd, sm->index_count, batch_count, sm->index_offset, sm->vertex_offset, 0u);
    } else {
        lnv_gpu_cmd_draw(cmd, sm->index_count, batch_count, sm->index_offset, 0u);
    }
    stats->shadow_draw_calls++;
    return LNV_OK;
}

LnvResult lnv_r3d_end(LnvRender3D *r3d, LnvR3dFrame *frame, LnvGpuCommandBuffer *cmd)
{
    LnvGpuCommandBuffer *own_cmd = NULL;
    LnvGpuCommandBuffer *use_cmd = cmd;
    LnvR3dStats stats = lnv_r3d_stats_init();
    const LnvR3dEnv_ *env = NULL;
    LnvMat4 csm_vp[LNV_R3D_MAX_CSM_CASCADES];
    float csm_splits[LNV_R3D_MAX_CSM_CASCADES];
    uint32_t csm_count = 0u;
    int32_t shadow_light_idx = -1;
    float aspect;
    uint32_t ubo_align;
    LnvResult r = LNV_OK;
    size_t n_items, i;

    if (r3d == NULL || frame == NULL || frame != &r3d->frame) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(r3d->ctx);
    if (r != LNV_OK) return r;
    if (!frame->active) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_PRECONDITION, "lnv_r3d_end: no Render3D frame is open");
    }

    frame->active = false;
    if (frame->sticky_error != LNV_OK) {
        return frame->sticky_error;
    }

    if (frame->target.env.id != 0u) {
        env = (const LnvR3dEnv_ *)lnv_handle_table_get(&r3d->envs, frame->target.env.id);
        if (env == NULL) {
            return lnv_context_fail(r3d->ctx, LNV_ERR_STALE_HANDLE, "lnv_r3d_end: LnvR3dEnv was destroyed during frame");
        }
    }

    r = lnv_r3d_ensure_targets_(r3d, frame->vp_w, frame->vp_h, frame->msaa_samples);
    while (r == LNV_ERR_UNSUPPORTED && frame->msaa_samples > 1u) {   /* the device has more samples, but not this number */
        const uint32_t n = frame->msaa_samples;
        r3d->msaa_missing |= n;
        frame->msaa_samples = lnv_r3d_pick_msaa_(r3d, n);
        LNV_LOG_WARNF(r3d->ctx, "render3d", "this device cannot draw with %u samples in a pixel: it draws with %u", (unsigned)n,
                      (unsigned)frame->msaa_samples);
        r = lnv_r3d_ensure_targets_(r3d, frame->vp_w, frame->vp_h, frame->msaa_samples);
    }
    if (r != LNV_OK) return r;

    if (use_cmd == NULL) {
        r = lnv_gpu_acquire_command_buffer(r3d->device, &own_cmd);
        if (r != LNV_OK) return r;
        use_cmd = own_cmd;
    }

    r = lnv_r3d_ibl_ensure_ready_(r3d, use_cmd);
    if (r != LNV_OK) goto fail;

    if (frame->particle_draws.count > 0u) {
        r = lnv_r3d_particles_dispatch_pending_(r3d, use_cmd);
        if (r != LNV_OK) goto fail;
    }

    ubo_align = r3d->gpu_caps.uniform_offset_alignment;
    if (ubo_align == 0u) ubo_align = 256u;
    aspect = (frame->camera.aspect > 0.0f) ? frame->camera.aspect : ((float)frame->vp_w / (float)frame->vp_h);

    /* Prepare draw order (steady-state zero allocation: order vector stays reserved). */
    n_items = frame->items.count;
    if (n_items > 0u) {
        r = lnv_vec_resize(&frame->order, n_items);
        if (r != LNV_OK) goto fail;
        for (i = 0u; i < n_items; ++i) {
            *LNV_VEC_AT(&frame->order, uint32_t, i) = (uint32_t)i;
        }
        r3d_sort_order_((uint32_t *)frame->order.data, (const LnvR3dDrawItem_ *)frame->items.data, n_items);
    }

    /* ---- Pass 0: Directional Cascaded Shadow Maps (CSM) -------------------------------------- */
    {
        uint32_t li;
        for (li = 0u; li < frame->light_count; ++li) {
            if (frame->lights[li].kind == LNV_R3D_LIGHT_DIRECTIONAL && frame->lights[li].cast_shadows) {
                shadow_light_idx = (int32_t)li;
                break;
            }
        }
    }
    if (shadow_light_idx >= 0 && r3d->shadow_depth_format != LNV_GPU_FORMAT_UNDEFINED) {
        uint32_t ci;
        uint32_t want_cascades = (frame->target.shadows.size != 0u && frame->target.shadows.cascade_count != 0u)
                                     ? frame->target.shadows.cascade_count
                                     : 3u;
        if (want_cascades > LNV_R3D_MAX_CSM_CASCADES) want_cascades = LNV_R3D_MAX_CSM_CASCADES;
        r = lnv_r3d_csm_ensure_target_(r3d, want_cascades);
        if (r != LNV_OK) goto fail;
        LnvR3dFrustum_ csm_frustums[LNV_R3D_MAX_CSM_CASCADES];
        lnv_r3d_compute_csm_(&frame->camera, aspect, frame->lights[shadow_light_idx].direction,
                             &frame->target.shadows, r3d->csm_tile_size, csm_vp, csm_splits, &csm_count);
        for (ci = 0u; ci < csm_count; ++ci) {
            lnv_r3d_extract_frustum_(&csm_vp[ci], false, &csm_frustums[ci]);
        }

        if (r3d->caps.csm_uses_texture_array) {
            for (ci = 0u; ci < csm_count; ++ci) {
                LnvGpuDepthStencilAttachment dsa;
                LnvGpuRenderPassDesc rp = lnv_gpu_render_pass_desc_default();
                LnvR3dShadowPassUbo_ spu;
                LnvGpuPipeline bound_pipe = {0};
                uint64_t bound_mesh_id = 0u;
                LnvR3dInstanceGpu_ batch[LNV_R3D_INST_BATCH_MAX];
                uint32_t batch_n = 0u;
                const LnvR3dMesh_ *batch_mesh = NULL;
                uint32_t batch_sub = 0u;
                const LnvR3dMaterial_ *batch_mat = NULL;
                int32_t batch_skin = -1;

                memset(&dsa, 0, sizeof(dsa));
                dsa.texture = r3d->csm_depth;
                dsa.array_layer = ci;
                dsa.depth_load = LNV_GPU_LOAD_CLEAR;
                dsa.depth_store = LNV_GPU_STORE_STORE;
                dsa.clear_depth = 1.0f;
                dsa.stencil_load = LNV_GPU_LOAD_DONT_CARE;
                dsa.stencil_store = LNV_GPU_STORE_DONT_CARE;
                rp.depth_stencil = &dsa;

                lnv_gpu_cmd_begin_render_pass(use_cmd, &rp);
                lnv_gpu_cmd_set_viewport(use_cmd, 0.0f, 0.0f, (float)r3d->csm_tile_size, (float)r3d->csm_tile_size,
                                         0.0f, 1.0f);
                lnv_gpu_cmd_set_scissor(use_cmd, 0u, 0u, r3d->csm_tile_size, r3d->csm_tile_size);

                memcpy(spu.shadow_vp_col, csm_vp[ci].m, sizeof(spu.shadow_vp_col));
                lnv_gpu_cmd_push_uniforms(use_cmd, 0u, 0u, &spu, (uint32_t)sizeof(spu));
                stats.upload_bytes += sizeof(spu);

                for (i = 0u; i < n_items; ++i) {
                    uint32_t idx = *LNV_VEC_AT(&frame->order, uint32_t, i);
                    const LnvR3dDrawItem_ *it = LNV_VEC_AT(&frame->items, LnvR3dDrawItem_, idx);
                    const LnvR3dMesh_ *m;
                    const LnvR3dMaterial_ *mt;
                    uint32_t k;
                    if (it->is_blend != 0u) break; /* opaque/mask sorted first */
                    m = (const LnvR3dMesh_ *)lnv_handle_table_get(&r3d->meshes, it->mesh_id);
                    mt = (const LnvR3dMaterial_ *)lnv_handle_table_get(&r3d->materials, it->mat_id);
                    if (!r3d_item_mesh_valid_(m, it) || mt == NULL || !mt->cast_shadows) continue;

                    if (batch_n > 0u &&
                        (batch_skin >= 0 || it->skin_index >= 0 ||
                         batch_mesh != m || batch_sub != it->submesh_index ||
                         batch_mat->double_sided != mt->double_sided)) {
                        r = r3d_flush_shadow_batch_(r3d, use_cmd, batch_mesh, batch_sub, batch_mat, batch, batch_n,
                                                    batch_skin, &bound_pipe, &bound_mesh_id, &stats);
                        if (r != LNV_OK) {
                            lnv_gpu_cmd_end_render_pass(use_cmd);
                            goto fail;
                        }
                        batch_n = 0u;
                    }
                    batch_mesh = m;
                    batch_sub = it->submesh_index;
                    batch_mat = mt;
                    batch_skin = it->skin_index;
                    for (k = 0u; k < it->inst_count; ++k) {
                        const LnvR3dInstMeta_ *meta = LNV_VEC_AT(&frame->inst_meta, LnvR3dInstMeta_,
                                                                 (size_t)it->inst_offset + (size_t)k);
                        if (it->skin_index < 0 &&
                            !lnv_r3d_frustum_intersects_bounds_(&csm_frustums[ci], meta->world_bounds)) {
                            continue;
                        }
                        batch[batch_n++] = *LNV_VEC_AT(&frame->instances, LnvR3dInstanceGpu_,
                                                       (size_t)it->inst_offset + (size_t)k);
                        if (batch_n == LNV_R3D_INST_BATCH_MAX) {
                            r = r3d_flush_shadow_batch_(r3d, use_cmd, batch_mesh, batch_sub, batch_mat, batch, batch_n,
                                                        batch_skin, &bound_pipe, &bound_mesh_id, &stats);
                            if (r != LNV_OK) {
                                lnv_gpu_cmd_end_render_pass(use_cmd);
                                goto fail;
                            }
                            batch_n = 0u;
                        }
                    }
                }
                if (batch_n > 0u) {
                    r = r3d_flush_shadow_batch_(r3d, use_cmd, batch_mesh, batch_sub, batch_mat, batch, batch_n,
                                                batch_skin, &bound_pipe, &bound_mesh_id, &stats);
                    if (r != LNV_OK) {
                        lnv_gpu_cmd_end_render_pass(use_cmd);
                        goto fail;
                    }
                }
                lnv_gpu_cmd_end_render_pass(use_cmd);
            }
        } else {
            /* 2x2 2D shadow atlas fallback: single depth pass with per-cascade viewport/scissor quadrants. */
            LnvGpuDepthStencilAttachment dsa;
            LnvGpuRenderPassDesc rp = lnv_gpu_render_pass_desc_default();
            LnvGpuPipeline bound_pipe = {0};
            uint64_t bound_mesh_id = 0u;
            uint32_t tile = r3d->csm_tile_size;

            memset(&dsa, 0, sizeof(dsa));
            dsa.texture = r3d->csm_depth;
            dsa.array_layer = 0u;
            dsa.depth_load = LNV_GPU_LOAD_CLEAR;
            dsa.depth_store = LNV_GPU_STORE_STORE;
            dsa.clear_depth = 1.0f;
            dsa.stencil_load = LNV_GPU_LOAD_DONT_CARE;
            dsa.stencil_store = LNV_GPU_STORE_DONT_CARE;
            rp.depth_stencil = &dsa;

            lnv_gpu_cmd_begin_render_pass(use_cmd, &rp);
            for (ci = 0u; ci < csm_count; ++ci) {
                LnvR3dShadowPassUbo_ spu;
                LnvR3dInstanceGpu_ batch[LNV_R3D_INST_BATCH_MAX];
                uint32_t batch_n = 0u;
                const LnvR3dMesh_ *batch_mesh = NULL;
                uint32_t batch_sub = 0u;
                const LnvR3dMaterial_ *batch_mat = NULL;
                int32_t batch_skin = -1;
                uint32_t ox = (ci & 1u) * tile;
                uint32_t oy = (ci >> 1u) * tile;

                lnv_gpu_cmd_set_viewport(use_cmd, (float)ox, (float)oy, (float)tile, (float)tile, 0.0f, 1.0f);
                lnv_gpu_cmd_set_scissor(use_cmd, ox, oy, tile, tile);

                memcpy(spu.shadow_vp_col, csm_vp[ci].m, sizeof(spu.shadow_vp_col));
                lnv_gpu_cmd_push_uniforms(use_cmd, 0u, 0u, &spu, (uint32_t)sizeof(spu));
                stats.upload_bytes += sizeof(spu);

                for (i = 0u; i < n_items; ++i) {
                    uint32_t idx = *LNV_VEC_AT(&frame->order, uint32_t, i);
                    const LnvR3dDrawItem_ *it = LNV_VEC_AT(&frame->items, LnvR3dDrawItem_, idx);
                    const LnvR3dMesh_ *m;
                    const LnvR3dMaterial_ *mt;
                    uint32_t k;
                    if (it->is_blend != 0u) break;
                    m = (const LnvR3dMesh_ *)lnv_handle_table_get(&r3d->meshes, it->mesh_id);
                    mt = (const LnvR3dMaterial_ *)lnv_handle_table_get(&r3d->materials, it->mat_id);
                    if (!r3d_item_mesh_valid_(m, it) || mt == NULL || !mt->cast_shadows) continue;

                    if (batch_n > 0u &&
                        (batch_skin >= 0 || it->skin_index >= 0 ||
                         batch_mesh != m || batch_sub != it->submesh_index ||
                         batch_mat->double_sided != mt->double_sided)) {
                        r = r3d_flush_shadow_batch_(r3d, use_cmd, batch_mesh, batch_sub, batch_mat, batch, batch_n,
                                                    batch_skin, &bound_pipe, &bound_mesh_id, &stats);
                        if (r != LNV_OK) {
                            lnv_gpu_cmd_end_render_pass(use_cmd);
                            goto fail;
                        }
                        batch_n = 0u;
                    }
                    batch_mesh = m;
                    batch_sub = it->submesh_index;
                    batch_mat = mt;
                    batch_skin = it->skin_index;
                    for (k = 0u; k < it->inst_count; ++k) {
                        const LnvR3dInstMeta_ *meta = LNV_VEC_AT(&frame->inst_meta, LnvR3dInstMeta_,
                                                                 (size_t)it->inst_offset + (size_t)k);
                        if (it->skin_index < 0 &&
                            !lnv_r3d_frustum_intersects_bounds_(&csm_frustums[ci], meta->world_bounds)) {
                            continue;
                        }
                        batch[batch_n++] = *LNV_VEC_AT(&frame->instances, LnvR3dInstanceGpu_,
                                                       (size_t)it->inst_offset + (size_t)k);
                        if (batch_n == LNV_R3D_INST_BATCH_MAX) {
                            r = r3d_flush_shadow_batch_(r3d, use_cmd, batch_mesh, batch_sub, batch_mat, batch, batch_n,
                                                        batch_skin, &bound_pipe, &bound_mesh_id, &stats);
                            if (r != LNV_OK) {
                                lnv_gpu_cmd_end_render_pass(use_cmd);
                                goto fail;
                            }
                            batch_n = 0u;
                        }
                    }
                }
                if (batch_n > 0u) {
                    r = r3d_flush_shadow_batch_(r3d, use_cmd, batch_mesh, batch_sub, batch_mat, batch, batch_n,
                                                batch_skin, &bound_pipe, &bound_mesh_id, &stats);
                    if (r != LNV_OK) {
                        lnv_gpu_cmd_end_render_pass(use_cmd);
                        goto fail;
                    }
                }
            }
            lnv_gpu_cmd_end_render_pass(use_cmd);
        }
    }

    /* ---- Pass 1: Main HDR (optionally MSAA) 3D Forward PBR pass ------------------------------- */
    {
        LnvGpuColorAttachment ca;
        LnvGpuDepthStencilAttachment dsa;
        LnvGpuRenderPassDesc rp = lnv_gpu_render_pass_desc_default();
        LnvGpuTransient frame_tr, light_tr, shadow_tr;
        LnvR3dFrameUbo_ fubo;
        LnvR3dLightUbo_ lubo;
        LnvR3dShadowUbo_ subo;
        LnvGpuBindGroupEntry bg0[10];
        LnvGpuBindGroupDesc bgd0;
        const LnvR3dShadowConfig *scfg = &frame->target.shadows;
        bool scfg_def = (scfg->size == 0u);
        float env_int = frame->target.env_intensity > 0.0f ? frame->target.env_intensity : 1.0f;
        uint32_t li, ci;

        memset(&fubo, 0, sizeof(fubo));
        memcpy(fubo.view_proj_col, frame->view_proj.m, sizeof(fubo.view_proj_col));
        fubo.camera_pos_time[0] = frame->camera_world_pos.x;
        fubo.camera_pos_time[1] = frame->camera_world_pos.y;
        fubo.camera_pos_time[2] = frame->camera_world_pos.z;
        fubo.camera_pos_time[3] = (float)((double)frame->target.time_ns * 1e-9);
        fubo.ambient_sky[0] = 0.04f;
        fubo.ambient_sky[1] = 0.04f;
        fubo.ambient_sky[2] = 0.045f;
        fubo.ambient_sky[3] = env_int;
        fubo.ambient_ground[0] = 0.02f;
        fubo.ambient_ground[1] = 0.02f;
        fubo.ambient_ground[2] = 0.02f;
        fubo.ambient_ground[3] = (float)frame->light_count;
        fubo.fog_params0[0] = frame->target.post.fog_color.x;
        fubo.fog_params0[1] = frame->target.post.fog_color.y;
        fubo.fog_params0[2] = frame->target.post.fog_color.z;
        fubo.fog_params0[3] = (float)frame->target.post.fog_mode;
        fubo.fog_params1[0] = frame->target.post.fog_start;
        fubo.fog_params1[1] = frame->target.post.fog_end;
        fubo.fog_params1[2] = frame->target.post.fog_density;
        fubo.fog_params1[3] = r3d->caps.reverse_z_active ? 1.0f : 0.0f;

        memset(&lubo, 0, sizeof(lubo));
        for (li = 0u; li < frame->light_count; ++li) {
            const LnvR3dLight *l = &frame->lights[li];
            float *dst = &lubo.lights[li * 16u];
            float outer = l->outer_cone_rad > 0.0f ? l->outer_cone_rad : 0.78539816f;
            float inner = l->inner_cone_rad <= outer ? l->inner_cone_rad : outer;
            dst[0] = l->position.x; dst[1] = l->position.y; dst[2] = l->position.z; dst[3] = (float)l->kind;
            dst[4] = l->direction.x; dst[5] = l->direction.y; dst[6] = l->direction.z; dst[7] = l->range;
            dst[8] = l->color.x * l->intensity;
            dst[9] = l->color.y * l->intensity;
            dst[10] = l->color.z * l->intensity;
            dst[11] = cosf(inner);
            dst[12] = cosf(outer);
            dst[13] = l->cast_shadows ? 1.0f : 0.0f;
            dst[14] = 0.0f;
            dst[15] = 0.0f;
        }

        memset(&subo, 0, sizeof(subo));
        for (ci = 0u; ci < csm_count; ++ci) {
            memcpy(&subo.csm_vp_col[ci * 16u], csm_vp[ci].m, 16u * sizeof(float));
        }
        /* Copy all 4 split slots so unused entries carry far_d (needed for csm_splits.w check, 31#6). */
        if (csm_count > 0u) {
            for (ci = 0u; ci < LNV_R3D_MAX_CSM_CASCADES; ++ci) {
                subo.csm_splits[ci] = csm_splits[ci];
            }
        }
        subo.csm_params0[0] = (float)csm_count;
        subo.csm_params0[1] = scfg_def ? 0.0005f : scfg->depth_bias;
        subo.csm_params0[2] = scfg_def ? 0.02f : scfg->normal_bias;
        subo.csm_params0[3] = (scfg_def ? 1.5f : scfg->pcf_radius) /
                              (float)(r3d->csm_tile_size > 0u ? r3d->csm_tile_size : r3d->shadow_map_size);
        subo.csm_params1[0] = (csm_count > 0u) ? (float)shadow_light_idx : -1.0f;
        subo.csm_params1[1] = (env != NULL) ? 1.0f : 0.0f;
        subo.csm_params1[2] = (env != NULL && env->prefilter_mips > 1u) ? (float)(env->prefilter_mips - 1u) : 0.0f;
        subo.csm_params1[3] = r3d->caps.csm_uses_texture_array ? 0.0f : 1.0f;
        subo.csm_cam_fwd[0] = frame->camera_forward.x;
        subo.csm_cam_fwd[1] = frame->camera_forward.y;
        subo.csm_cam_fwd[2] = frame->camera_forward.z;

        r = lnv_gpu_frame_alloc(r3d->device, sizeof(LnvR3dFrameUbo_), ubo_align, &frame_tr);
        if (r != LNV_OK) goto fail;
        memcpy(frame_tr.data, &fubo, sizeof(fubo));
        stats.upload_bytes += sizeof(fubo);

        r = lnv_gpu_frame_alloc(r3d->device, sizeof(LnvR3dLightUbo_), ubo_align, &light_tr);
        if (r != LNV_OK) goto fail;
        memcpy(light_tr.data, &lubo, sizeof(lubo));
        stats.upload_bytes += sizeof(lubo);

        r = lnv_gpu_frame_alloc(r3d->device, sizeof(LnvR3dShadowUbo_), ubo_align, &shadow_tr);
        if (r != LNV_OK) goto fail;
        memcpy(shadow_tr.data, &subo, sizeof(subo));
        stats.upload_bytes += sizeof(subo);

        memset(&ca, 0, sizeof(ca));
        if (frame->msaa_samples > 1u) {
            ca.texture = r3d->rt.hdr_msaa_color;
            ca.resolve_texture = r3d->rt.hdr_color;
            ca.store = LNV_GPU_STORE_DONT_CARE;
        } else {
            ca.texture = r3d->rt.hdr_color;
            ca.store = LNV_GPU_STORE_STORE;
        }
        ca.load = LNV_GPU_LOAD_CLEAR;
        ca.clear[0] = frame->target.clear_color.r; /* premultiplied by lnv_r3d_begin */
        ca.clear[1] = frame->target.clear_color.g;
        ca.clear[2] = frame->target.clear_color.b;
        ca.clear[3] = frame->target.clear_color.a;

        memset(&dsa, 0, sizeof(dsa));
        dsa.texture = r3d->rt.depth_tex;
        dsa.depth_load = LNV_GPU_LOAD_CLEAR;
        dsa.depth_store = LNV_GPU_STORE_DONT_CARE;
        dsa.clear_depth = r3d->caps.reverse_z_active ? 0.0f : 1.0f;
        dsa.stencil_load = LNV_GPU_LOAD_DONT_CARE;
        dsa.stencil_store = LNV_GPU_STORE_DONT_CARE;

        rp.color = &ca;
        rp.color_count = 1u;
        rp.depth_stencil = &dsa;

        lnv_gpu_cmd_begin_render_pass(use_cmd, &rp);
        lnv_gpu_cmd_set_viewport(use_cmd, 0.0f, 0.0f, (float)frame->vp_w, (float)frame->vp_h, 0.0f, 1.0f);
        lnv_gpu_cmd_set_scissor(use_cmd, 0u, 0u, frame->vp_w, frame->vp_h);

        memset(bg0, 0, sizeof(bg0));
        bg0[0].binding = 0u; bg0[0].buffer = frame_tr.buffer;  bg0[0].offset = frame_tr.offset;  bg0[0].range = sizeof(LnvR3dFrameUbo_);
        bg0[1].binding = 1u; bg0[1].buffer = light_tr.buffer;  bg0[1].offset = light_tr.offset;  bg0[1].range = sizeof(LnvR3dLightUbo_);
        bg0[2].binding = 2u; bg0[2].buffer = shadow_tr.buffer; bg0[2].offset = shadow_tr.offset; bg0[2].range = sizeof(LnvR3dShadowUbo_);
        bg0[3].binding = 3u; bg0[3].texture = (csm_count > 0u && r3d->caps.csm_uses_texture_array) ? r3d->csm_depth : r3d->csm_dummy;
        bg0[4].binding = 4u; bg0[4].sampler = r3d->csm_cmp_sampler;
        bg0[5].binding = 5u; bg0[5].texture = (env != NULL) ? env->irradiance_cube : r3d->default_cube_black;
        bg0[6].binding = 6u; bg0[6].texture = (env != NULL) ? env->prefilter_cube : r3d->default_cube_black;
        bg0[7].binding = 7u; bg0[7].texture = r3d->brdf_lut;
        bg0[8].binding = 8u; bg0[8].sampler = r3d->ibl_sampler;
        bg0[9].binding = 9u; bg0[9].texture = (csm_count > 0u && !r3d->caps.csm_uses_texture_array) ? r3d->csm_depth : r3d->csm_atlas_dummy;
        bgd0.entries = bg0;
        bgd0.entry_count = 10u;
        lnv_gpu_cmd_set_bind_group(use_cmd, 0u, &bgd0);

        /* Draw opaque/mask items -> skybox (early-Z behind opaque, before blend) -> blend items. */
        {
            LnvGpuPipeline bound_pipe = {0};
            uint64_t bound_mat_id = 0u;
            uint64_t bound_mesh_id = 0u;
            LnvR3dInstanceGpu_ batch[LNV_R3D_INST_BATCH_MAX];
            uint32_t batch_n = 0u;
            const LnvR3dMesh_ *batch_mesh = NULL;
            uint32_t batch_sub = 0u;
            const LnvR3dMaterial_ *batch_mat = NULL;
            uint8_t batch_blend = 0u;
            int32_t batch_skin = -1;
            bool skybox_drawn = false;

            for (i = 0u; i < n_items; ++i) {
                uint32_t idx = *LNV_VEC_AT(&frame->order, uint32_t, i);
                const LnvR3dDrawItem_ *it = LNV_VEC_AT(&frame->items, LnvR3dDrawItem_, idx);
                const LnvR3dMesh_ *m = (const LnvR3dMesh_ *)lnv_handle_table_get(&r3d->meshes, it->mesh_id);
                const LnvR3dMaterial_ *mt = (const LnvR3dMaterial_ *)lnv_handle_table_get(&r3d->materials, it->mat_id);
                uint32_t k;
                if (!r3d_item_mesh_valid_(m, it) || mt == NULL || it->in_camera_any == 0u) continue;

                if (batch_n > 0u &&
                    (batch_blend != 0u || it->is_blend != 0u ||
                     batch_skin >= 0 || it->skin_index >= 0 ||
                     batch_mesh != m || batch_sub != it->submesh_index || batch_mat != mt)) {
                    r = r3d_flush_batch_(r3d, use_cmd, batch_mesh, batch_sub, batch_mat, batch, batch_n, batch_skin,
                                         &bound_pipe, &bound_mat_id, &bound_mesh_id, &stats);
                    if (r != LNV_OK) {
                        lnv_gpu_cmd_end_render_pass(use_cmd);
                        goto fail;
                    }
                    batch_n = 0u;
                }

                if (it->is_blend != 0u && !skybox_drawn && frame->target.draw_skybox && env != NULL) {
                    LnvGpuPipeline zero_p = {0};
                    lnv_r3d_record_skybox_(r3d, use_cmd, env, &frame->camera, aspect, env_int, frame->msaa_samples);
                    lnv_gpu_cmd_set_bind_group(use_cmd, 0u, &bgd0);
                    bound_pipe = zero_p;
                    bound_mat_id = 0u;
                    skybox_drawn = true;
                }

                batch_mesh = m;
                batch_sub = it->submesh_index;
                batch_mat = mt;
                batch_blend = it->is_blend;
                batch_skin = it->skin_index;

                for (k = 0u; k < it->inst_count; ++k) {
                    const LnvR3dInstMeta_ *meta = LNV_VEC_AT(&frame->inst_meta, LnvR3dInstMeta_,
                                                             (size_t)it->inst_offset + (size_t)k);
                    if (meta->in_camera == 0u) continue;
                    batch[batch_n++] = *LNV_VEC_AT(&frame->instances, LnvR3dInstanceGpu_,
                                                   (size_t)it->inst_offset + (size_t)k);
                    if (batch_n == LNV_R3D_INST_BATCH_MAX) {
                        r = r3d_flush_batch_(r3d, use_cmd, batch_mesh, batch_sub, batch_mat, batch, batch_n, batch_skin,
                                             &bound_pipe, &bound_mat_id, &bound_mesh_id, &stats);
                        if (r != LNV_OK) {
                            lnv_gpu_cmd_end_render_pass(use_cmd);
                            goto fail;
                        }
                        batch_n = 0u;
                    }
                }
            }
            if (batch_n > 0u) {
                r = r3d_flush_batch_(r3d, use_cmd, batch_mesh, batch_sub, batch_mat, batch, batch_n, batch_skin,
                                     &bound_pipe, &bound_mat_id, &bound_mesh_id, &stats);
                if (r != LNV_OK) {
                    lnv_gpu_cmd_end_render_pass(use_cmd);
                    goto fail;
                }
            }
            if (!skybox_drawn && frame->target.draw_skybox && env != NULL) {
                lnv_r3d_record_skybox_(r3d, use_cmd, env, &frame->camera, aspect, env_int, frame->msaa_samples);
            }
            if (frame->particle_draws.count > 0u) {
                r = lnv_r3d_particles_record_draws_(r3d, use_cmd, frame, &stats);
                if (r != LNV_OK) {
                    lnv_gpu_cmd_end_render_pass(use_cmd);
                    goto fail;
                }
            }
        }

        lnv_gpu_cmd_end_render_pass(use_cmd);
    }

    /* ---- Pass 2: Optional Bloom + HDR Tone Mapping & Color Grading + optional FXAA/SMAA ------ */
    {
        LnvR3dPostPipeKey_ ppk;
        LnvGpuPipeline post_pipe = {0};
        LnvGpuColorAttachment ca;
        LnvGpuRenderPassDesc rp = lnv_gpu_render_pass_desc_default();
        LnvGpuTransient post_tr;
        LnvR3dPostUbo_ pubo;
        LnvGpuBindGroupEntry bg0, bg1[3];
        LnvGpuBindGroupDesc bgd;
        const LnvR3dPostProcess *pp = &frame->target.post;
        bool use_defaults = (pp->size == 0u);
        float exposure = (!use_defaults && pp->exposure > 0.0f) ? pp->exposure : 1.0f;
        float sat = (!use_defaults && (pp->saturation > 0.0f || pp->contrast > 0.0f)) ? pp->saturation : 1.0f;
        float con = (!use_defaults && pp->contrast > 0.0f) ? pp->contrast : 1.0f;
        LnvVec3 tint = (!use_defaults && (pp->tint.x != 0.0f || pp->tint.y != 0.0f || pp->tint.z != 0.0f))
                           ? pp->tint
                           : lnv_vec3(1.0f, 1.0f, 1.0f);
        LnvR3dToneMap tm = use_defaults ? LNV_R3D_TONEMAP_NEUTRAL : pp->tone_map;
        bool bloom_on = (!use_defaults && pp->bloom_enabled && pp->bloom_intensity > 0.0f);
        LnvR3dAntiAlias aa_mode = use_defaults ? LNV_R3D_AA_NONE : pp->anti_alias;
        bool aa_on = (aa_mode == LNV_R3D_AA_FXAA);
        bool encode_srgb = aa_on || frame->target_encode;

        if (bloom_on) {
            r = lnv_r3d_pp_ensure_bloom_(r3d);
            if (r != LNV_OK) goto fail;
            lnv_r3d_pp_record_bloom_(r3d, use_cmd, pp->bloom_threshold, pp->bloom_radius);
        }
        if (aa_on) {
            r = lnv_r3d_pp_ensure_aa_(r3d);
            if (r != LNV_OK) goto fail;
        }

        memset(&ppk, 0, sizeof(ppk));
        ppk.color_format = aa_on ? LNV_GPU_FORMAT_RGBA8_UNORM : frame->target_format;
        ppk.alpha_blend = (!aa_on && frame->target.load == LNV_GPU_LOAD_LOAD) ? 1u : 0u;
        r = lnv_r3d_get_post_pipeline_(r3d, &ppk, &post_pipe);
        if (r != LNV_OK) goto fail;

        memset(&pubo, 0, sizeof(pubo));
        pubo.post0[0] = (float)tm;
        pubo.post0[1] = exposure;
        pubo.post0[2] = encode_srgb ? 1.0f : 0.0f;
        pubo.post0[3] = sat;
        pubo.post1[0] = con;
        pubo.post1[1] = bloom_on ? pp->bloom_intensity : 0.0f;
        pubo.post_tint[0] = tint.x;
        pubo.post_tint[1] = tint.y;
        pubo.post_tint[2] = tint.z;
        pubo.post_uv[0] = 0.0f;
        pubo.post_uv[1] = 0.0f;
        pubo.post_uv[2] = 1.0f;
        pubo.post_uv[3] = 1.0f;

        r = lnv_gpu_frame_alloc(r3d->device, sizeof(LnvR3dPostUbo_), ubo_align, &post_tr);
        if (r != LNV_OK) goto fail;
        memcpy(post_tr.data, &pubo, sizeof(pubo));
        stats.upload_bytes += sizeof(pubo);

        memset(&ca, 0, sizeof(ca));
        if (aa_on) {
            ca.texture = r3d->rt.aa_ldr;
            ca.load = LNV_GPU_LOAD_DONT_CARE;
            ca.store = LNV_GPU_STORE_STORE;
        } else {
            ca.texture = frame->target.color_texture;
            ca.load = frame->target.load;
            ca.store = LNV_GPU_STORE_STORE;
            ca.clear[0] = frame->clear_stored.r;
            ca.clear[1] = frame->clear_stored.g;
            ca.clear[2] = frame->clear_stored.b;
            ca.clear[3] = frame->clear_stored.a;
        }

        rp.color = &ca;
        rp.color_count = 1u;

        lnv_gpu_cmd_begin_render_pass(use_cmd, &rp);
        if (aa_on) {
            lnv_gpu_cmd_set_viewport(use_cmd, 0.0f, 0.0f, (float)frame->vp_w, (float)frame->vp_h, 0.0f, 1.0f);
            lnv_gpu_cmd_set_scissor(use_cmd, 0u, 0u, frame->vp_w, frame->vp_h);
        } else {
            lnv_gpu_cmd_set_viewport(use_cmd, (float)frame->vp_x, (float)frame->vp_y,
                                     (float)frame->vp_w, (float)frame->vp_h, 0.0f, 1.0f);
            lnv_gpu_cmd_set_scissor(use_cmd, frame->vp_x, frame->vp_y, frame->vp_w, frame->vp_h);
        }
        lnv_gpu_cmd_set_pipeline(use_cmd, post_pipe);

        memset(&bg0, 0, sizeof(bg0));
        bg0.binding = 0u;
        bg0.buffer = post_tr.buffer;
        bg0.offset = post_tr.offset;
        bg0.range = sizeof(LnvR3dPostUbo_);
        bgd.entries = &bg0;
        bgd.entry_count = 1u;
        lnv_gpu_cmd_set_bind_group(use_cmd, 0u, &bgd);

        memset(bg1, 0, sizeof(bg1));
        bg1[0].binding = 0u;
        bg1[0].texture = r3d->rt.hdr_color;
        bg1[1].binding = 1u;
        bg1[1].sampler = r3d->clamp_sampler;
        bg1[2].binding = 2u;
        bg1[2].texture = bloom_on ? r3d->rt.bloom_a : r3d->default_black;
        bgd.entries = bg1;
        bgd.entry_count = 3u;
        lnv_gpu_cmd_set_bind_group(use_cmd, 1u, &bgd);

        lnv_gpu_cmd_draw(use_cmd, 3u, 1u, 0u, 0u);
        lnv_gpu_cmd_end_render_pass(use_cmd);

        if (aa_on) {
            r = lnv_r3d_pp_record_aa_(r3d, use_cmd, frame->target.color_texture, frame->target_format,
                                      frame->target_encode,
                                      frame->target.load, frame->clear_stored,
                                      frame->vp_x, frame->vp_y, frame->vp_w, frame->vp_h, aa_mode);
            if (r != LNV_OK) goto fail;
        }
    }

    if (own_cmd != NULL) {
        r = lnv_gpu_submit(r3d->device, own_cmd);
        own_cmd = NULL;
        if (r != LNV_OK) return r;
    }

    stats.culled_items = frame->culled_count;
    stats.active_lights = frame->light_count;
    r3d->last_stats = stats;
    return LNV_OK;

fail:
    if (own_cmd != NULL) {
        (void)lnv_gpu_submit(r3d->device, own_cmd);
    }
    return r;
}
