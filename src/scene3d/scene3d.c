/*
 * Lunivect Scene3D - scene graph, hierarchy transforms, skeletal skinning,
 * asset bundle lifecycle, and Render3D submission (T6-S3D-01, RFC-0024 §3).
 * SPDX-License-Identifier: MIT
 */
#include "s3d_internal.h"

#ifdef __cplusplus
extern "C" {
#endif
extern LnvContext *lnv_r3d_get_context_(const LnvRender3D *r3d);
extern LnvGpuDevice *lnv_r3d_get_device_(const LnvRender3D *r3d);
#ifdef __cplusplus
}
#endif
extern void lnv_r3d_watch_(LnvRender3D *r3d, LnvWatch_ *watch);

LnvResult lnv_s3d_check_thread_(const LnvScene3D *scene)
{
    if (scene == NULL) return LNV_ERR_INVALID_ARGUMENT;
    return lnv_context_check_thread(scene->ctx);
}

static bool lnv_s3d_mat4_is_finite_(const LnvMat4 *m)
{
    uint32_t i;
    for (i = 0u; i < 16u; ++i) {
        if (!isfinite(m->m[i])) return false;
    }
    return true;
}

bool lnv_s3d_vec3_is_finite_(LnvVec3 v)
{
    return isfinite(v.x) && isfinite(v.y) && isfinite(v.z);
}

bool lnv_s3d_quat_is_finite_(LnvQuat q)
{
    return isfinite(q.x) && isfinite(q.y) && isfinite(q.z) && isfinite(q.w);
}

LnvQuat lnv_s3d_quat_normalize_safe_(LnvQuat q)
{
    float n2 = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
    if (n2 <= 1e-12f || !isfinite(n2)) {
        LnvQuat id = {0.0f, 0.0f, 0.0f, 1.0f};
        return id;
    }
    {
        float inv = 1.0f / sqrtf(n2);
        LnvQuat out = {q.x * inv, q.y * inv, q.z * inv, q.w * inv};
        return out;
    }
}

LnvMat4 lnv_s3d_trs_to_mat4_(const LnvS3dTransform *trs)
{
    LnvQuat q = lnv_s3d_quat_normalize_safe_(trs->rotation);
    LnvMat4 m = lnv_mat4_from_quat(q);
    m.m[0]  *= trs->scale.x; m.m[1]  *= trs->scale.x; m.m[2]  *= trs->scale.x;
    m.m[4]  *= trs->scale.y; m.m[5]  *= trs->scale.y; m.m[6]  *= trs->scale.y;
    m.m[8]  *= trs->scale.z; m.m[9]  *= trs->scale.z; m.m[10] *= trs->scale.z;
    m.m[12]  = trs->translation.x;
    m.m[13]  = trs->translation.y;
    m.m[14]  = trs->translation.z;
    return m;
}

static bool s3d_mat4_invert_(const LnvMat4 *src, LnvMat4 *out)
{
    const float *m = src->m;
    float inv[16];
    float det;
    int i;

    inv[0] = m[5]*m[10]*m[15] - m[5]*m[11]*m[14] - m[9]*m[6]*m[15] + m[9]*m[7]*m[14] + m[13]*m[6]*m[11] - m[13]*m[7]*m[10];
    inv[4] = -m[4]*m[10]*m[15] + m[4]*m[11]*m[14] + m[8]*m[6]*m[15] - m[8]*m[7]*m[14] - m[12]*m[6]*m[11] + m[12]*m[7]*m[10];
    inv[8] = m[4]*m[9]*m[15] - m[4]*m[11]*m[13] - m[8]*m[5]*m[15] + m[8]*m[7]*m[13] + m[12]*m[5]*m[11] - m[12]*m[7]*m[9];
    inv[12] = -m[4]*m[9]*m[14] + m[4]*m[10]*m[13] + m[8]*m[5]*m[14] - m[8]*m[6]*m[13] - m[12]*m[5]*m[10] + m[12]*m[6]*m[9];

    inv[1] = -m[1]*m[10]*m[15] + m[1]*m[11]*m[14] + m[9]*m[2]*m[15] - m[9]*m[3]*m[14] - m[13]*m[2]*m[11] + m[13]*m[3]*m[10];
    inv[5] = m[0]*m[10]*m[15] - m[0]*m[11]*m[14] - m[8]*m[2]*m[15] + m[8]*m[3]*m[14] + m[12]*m[2]*m[11] - m[12]*m[3]*m[10];
    inv[9] = -m[0]*m[9]*m[15] + m[0]*m[11]*m[13] + m[8]*m[1]*m[15] - m[8]*m[3]*m[13] - m[12]*m[1]*m[11] + m[12]*m[3]*m[9];
    inv[13] = m[0]*m[9]*m[14] - m[0]*m[10]*m[13] - m[8]*m[1]*m[14] + m[8]*m[2]*m[13] + m[12]*m[1]*m[10] - m[12]*m[2]*m[9];

    inv[2] = m[1]*m[6]*m[15] - m[1]*m[7]*m[14] - m[5]*m[2]*m[15] + m[5]*m[3]*m[14] + m[13]*m[2]*m[7] - m[13]*m[3]*m[6];
    inv[6] = -m[0]*m[6]*m[15] + m[0]*m[7]*m[14] + m[4]*m[2]*m[15] - m[4]*m[3]*m[14] - m[12]*m[2]*m[7] + m[12]*m[3]*m[6];
    inv[10] = m[0]*m[5]*m[15] - m[0]*m[7]*m[13] - m[4]*m[1]*m[15] + m[4]*m[3]*m[13] + m[12]*m[1]*m[7] - m[12]*m[3]*m[5];
    inv[14] = -m[0]*m[5]*m[14] + m[0]*m[6]*m[13] + m[4]*m[1]*m[14] - m[4]*m[2]*m[13] - m[12]*m[1]*m[6] + m[12]*m[2]*m[5];

    inv[3] = -m[1]*m[6]*m[11] + m[1]*m[7]*m[10] + m[5]*m[2]*m[11] - m[5]*m[3]*m[10] - m[9]*m[2]*m[7] + m[9]*m[3]*m[6];
    inv[7] = m[0]*m[6]*m[11] - m[0]*m[7]*m[10] - m[4]*m[2]*m[11] + m[4]*m[3]*m[10] + m[8]*m[2]*m[7] - m[8]*m[3]*m[6];
    inv[11] = -m[0]*m[5]*m[11] + m[0]*m[7]*m[9] + m[4]*m[1]*m[11] - m[4]*m[3]*m[9] - m[8]*m[1]*m[7] + m[8]*m[3]*m[5];
    inv[15] = m[0]*m[5]*m[10] - m[0]*m[6]*m[9] - m[4]*m[1]*m[10] + m[4]*m[2]*m[9] + m[8]*m[1]*m[6] - m[8]*m[2]*m[5];

    det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    if (fabsf(det) <= 1e-12f || !isfinite(det)) return false;
    det = 1.0f / det;
    for (i = 0; i < 16; ++i) out->m[i] = inv[i] * det;
    return true;
}

static LnvVec3 s3d_transform_point_(const LnvMat4 *m, LnvVec3 p)
{
    return lnv_vec3(m->m[0] * p.x + m->m[4] * p.y + m->m[8] * p.z + m->m[12],
                    m->m[1] * p.x + m->m[5] * p.y + m->m[9] * p.z + m->m[13],
                    m->m[2] * p.x + m->m[6] * p.y + m->m[10] * p.z + m->m[14]);
}

static LnvVec3 s3d_transform_dir_(const LnvMat4 *m, LnvVec3 d)
{
    LnvVec3 v = lnv_vec3(m->m[0] * d.x + m->m[4] * d.y + m->m[8] * d.z,
                         m->m[1] * d.x + m->m[5] * d.y + m->m[9] * d.z,
                         m->m[2] * d.x + m->m[6] * d.y + m->m[10] * d.z);
    float len = lnv_vec3_length(v);
    return (len > 1e-7f) ? lnv_vec3_scale(v, 1.0f / len) : lnv_vec3(0.0f, -1.0f, 0.0f);
}

static void s3d_node_free_payload_(LnvScene3D *scene, LnvS3dNode_ *n)
{
    if (n == NULL) return;
    if (n->submesh_materials != NULL) {
        size_t bytes = (size_t)n->material_count * sizeof(LnvR3dMaterial);
        lnv_free(scene->allocator, n->submesh_materials, bytes, LNV_ALIGNOF(LnvR3dMaterial));
        n->submesh_materials = NULL;
        n->material_count = 0u;
    }
    if (n->name != NULL) {
        lnv_free(scene->allocator, n->name, n->name_bytes, 1u);
        n->name = NULL;
        n->name_bytes = 0u;
    }
}

static void s3d_skin_free_payload_(LnvScene3D *scene, LnvS3dSkin_ *sk)
{
    if (sk == NULL) return;
    if (sk->joints != NULL) {
        lnv_free(scene->allocator, sk->joints, (size_t)sk->joint_count * sizeof(LnvS3dNode), LNV_ALIGNOF(LnvS3dNode));
        sk->joints = NULL;
    }
    if (sk->inverse_bind_matrices != NULL) {
        lnv_free(scene->allocator, sk->inverse_bind_matrices, (size_t)sk->joint_count * sizeof(LnvMat4),
                 LNV_ALIGNOF(LnvMat4));
        sk->inverse_bind_matrices = NULL;
    }
    sk->joint_count = 0u;
}

static void s3d_asset_free_payload_(LnvScene3D *scene, LnvS3dAsset_ *as)
{
    if (as == NULL) return;
    if (as->nodes != NULL) {
        lnv_free(scene->allocator, as->nodes, (size_t)as->node_count * sizeof(LnvS3dNode), LNV_ALIGNOF(LnvS3dNode));
    }
    if (as->skins != NULL) {
        lnv_free(scene->allocator, as->skins, (size_t)as->skin_count * sizeof(LnvS3dSkin), LNV_ALIGNOF(LnvS3dSkin));
    }
    if (as->clips != NULL) {
        lnv_free(scene->allocator, as->clips, (size_t)as->clip_count * sizeof(LnvS3dClip), LNV_ALIGNOF(LnvS3dClip));
    }
    if (as->materials != NULL) {
        lnv_free(scene->allocator, as->materials, (size_t)as->material_count * sizeof(LnvR3dMaterial),
                 LNV_ALIGNOF(LnvR3dMaterial));
    }
    if (as->meshes != NULL) {
        lnv_free(scene->allocator, as->meshes, (size_t)as->mesh_count * sizeof(LnvR3dMesh), LNV_ALIGNOF(LnvR3dMesh));
    }
    if (as->textures != NULL) {
        lnv_free(scene->allocator, as->textures, (size_t)as->texture_count * sizeof(LnvGpuTexture),
                 LNV_ALIGNOF(LnvGpuTexture));
    }
    if (as->samplers != NULL) {
        lnv_free(scene->allocator, as->samplers, (size_t)as->sampler_count * sizeof(LnvGpuSampler),
                 LNV_ALIGNOF(LnvGpuSampler));
    }
    memset(as, 0, sizeof(*as));
}

void lnv_s3d_mark_dirty_subtree_(LnvScene3D *scene, LnvS3dNode_ *root)
{
    /* Sibling-list DFS: stack depth is strictly O(hierarchy height), independent of fanout (31#1). */
    uint64_t stack[LNV_S3D_MAX_HIERARCHY_DEPTH + 2u];
    uint32_t sp = 0u;
    uint64_t cur_id;
    if (root == NULL) return;
    lnv_watch_tell_(scene->watching);
    scene->any_dirty = true;
    cur_id = root->self_id;
    while (cur_id != 0u || sp > 0u) {
        LnvS3dNode_ *n;
        if (cur_id == 0u) {
            cur_id = stack[--sp];
            continue;
        }
        n = (LnvS3dNode_ *)lnv_handle_table_get(&scene->nodes, cur_id);
        if (n == NULL) {
            cur_id = 0u;
            continue;
        }
        if (cur_id != root->self_id && n->next_sibling_id != 0u &&
            sp < (uint32_t)(sizeof(stack) / sizeof(stack[0]))) {
            stack[sp++] = n->next_sibling_id;
        }
        scene->dirty_visits_for_test++;
        if (cur_id != root->self_id && n->world_dirty) {
            /* A dirty non-root node already has dirty descendants; skip its subtree (O(N) amortized). */
            cur_id = 0u;
            continue;
        }
        if (!n->world_dirty) {
            /* Set world_dirty only if enqueuing succeeds so OOM never strands a node permanently (31#13). */
            if (lnv_vec_push(&scene->dirty_nodes, &cur_id) == LNV_OK) {
                n->world_dirty = true;
            }
        }
        cur_id = n->first_child_id;
    }
}

LnvResult lnv_s3d_flush_transforms_(LnvScene3D *scene)
{
    uint32_t max_d = 0u;
    uint32_t d;
    size_t i;
    if (!scene->any_dirty) return LNV_OK;

    for (d = 0u; d <= LNV_S3D_MAX_HIERARCHY_DEPTH; ++d) {
        lnv_vec_clear(&scene->depth_lists[d]);
    }
    for (i = 0u; i < scene->dirty_nodes.count; ++i) {
        uint64_t id = *LNV_VEC_AT(&scene->dirty_nodes, uint64_t, i);
        LnvS3dNode_ *n = (LnvS3dNode_ *)lnv_handle_table_get(&scene->nodes, id);
        if (n == NULL || !n->world_dirty) continue;
        if (n->depth > max_d) max_d = n->depth;
        if (lnv_vec_push(&scene->depth_lists[n->depth], &id) != LNV_OK) {
            return LNV_ERR_OUT_OF_MEMORY;
        }
    }
    for (d = 0u; d <= max_d; ++d) {
        LnvVec *bucket = &scene->depth_lists[d];
        for (i = 0u; i < bucket->count; ++i) {
            uint64_t id = *LNV_VEC_AT(bucket, uint64_t, i);
            LnvS3dNode_ *n = (LnvS3dNode_ *)lnv_handle_table_get(&scene->nodes, id);
            if (n == NULL) continue;
            if (n->local_dirty) {
                n->local_matrix = lnv_s3d_trs_to_mat4_(&n->trs);
                n->local_dirty = false;
            }
            if (n->parent_id != 0u) {
                const LnvS3dNode_ *p = (const LnvS3dNode_ *)lnv_handle_table_get(&scene->nodes, n->parent_id);
                n->world_matrix = (p != NULL) ? lnv_mat4_mul(p->world_matrix, n->local_matrix) : n->local_matrix;
                n->effective_visible = (p != NULL) ? (n->visible && p->effective_visible) : n->visible;
            } else {
                n->world_matrix = n->local_matrix;
                n->effective_visible = n->visible;
            }
            n->world_dirty = false;
        }
    }
    lnv_vec_clear(&scene->dirty_nodes);
    scene->any_dirty = false;
    return LNV_OK;
}

static void s3d_unlink_from_parent_(LnvScene3D *scene, LnvS3dNode_ *n)
{
    if (n->parent_id != 0u) {
        LnvS3dNode_ *p = (LnvS3dNode_ *)lnv_handle_table_get(&scene->nodes, n->parent_id);
        if (p != NULL && p->first_child_id == n->self_id) {
            p->first_child_id = n->next_sibling_id;
        }
    }
    if (n->prev_sibling_id != 0u) {
        LnvS3dNode_ *prev = (LnvS3dNode_ *)lnv_handle_table_get(&scene->nodes, n->prev_sibling_id);
        if (prev != NULL) prev->next_sibling_id = n->next_sibling_id;
    }
    if (n->next_sibling_id != 0u) {
        LnvS3dNode_ *next = (LnvS3dNode_ *)lnv_handle_table_get(&scene->nodes, n->next_sibling_id);
        if (next != NULL) next->prev_sibling_id = n->prev_sibling_id;
    }
    n->parent_id = 0u;
    n->prev_sibling_id = 0u;
    n->next_sibling_id = 0u;
}

static void s3d_link_to_parent_(LnvScene3D *scene, LnvS3dNode_ *n, LnvS3dNode_ *p)
{
    n->parent_id = p->self_id;
    n->prev_sibling_id = 0u;
    n->next_sibling_id = p->first_child_id;
    if (p->first_child_id != 0u) {
        LnvS3dNode_ *old_first = (LnvS3dNode_ *)lnv_handle_table_get(&scene->nodes, p->first_child_id);
        if (old_first != NULL) old_first->prev_sibling_id = n->self_id;
    }
    p->first_child_id = n->self_id;
}

static uint32_t s3d_subtree_max_rel_depth_(LnvScene3D *scene, const LnvS3dNode_ *root)
{
    /* Sibling-list DFS: stack depth is strictly O(hierarchy height), independent of fanout (31#1). */
    uint32_t max_rel = 0u;
    uint64_t stack_id[LNV_S3D_MAX_HIERARCHY_DEPTH + 2u];
    uint32_t stack_d[LNV_S3D_MAX_HIERARCHY_DEPTH + 2u];
    uint32_t sp = 0u;
    uint64_t cur_id = root->self_id;
    uint32_t rd = 0u;
    while (cur_id != 0u || sp > 0u) {
        const LnvS3dNode_ *n;
        if (cur_id == 0u) {
            --sp;
            cur_id = stack_id[sp];
            rd = stack_d[sp];
            continue;
        }
        n = (const LnvS3dNode_ *)lnv_handle_table_get(&scene->nodes, cur_id);
        if (n == NULL) {
            cur_id = 0u;
            continue;
        }
        if (rd > max_rel) max_rel = rd;
        if (cur_id != root->self_id && n->next_sibling_id != 0u &&
            sp < (uint32_t)(sizeof(stack_id) / sizeof(stack_id[0]))) {
            stack_id[sp] = n->next_sibling_id;
            stack_d[sp] = rd;
            sp++;
        }
        if (n->first_child_id != 0u) {
            cur_id = n->first_child_id;
            rd++;
        } else {
            cur_id = 0u;
        }
    }
    return max_rel;
}

static void s3d_update_subtree_depths_(LnvScene3D *scene, LnvS3dNode_ *root, uint32_t new_depth)
{
    /* Sibling-list DFS: stack depth is strictly O(hierarchy height), independent of fanout (31#1). */
    uint64_t stack_id[LNV_S3D_MAX_HIERARCHY_DEPTH + 2u];
    uint32_t stack_d[LNV_S3D_MAX_HIERARCHY_DEPTH + 2u];
    uint32_t sp = 0u;
    uint64_t cur_id = root->self_id;
    uint32_t d = new_depth;
    while (cur_id != 0u || sp > 0u) {
        LnvS3dNode_ *n;
        if (cur_id == 0u) {
            --sp;
            cur_id = stack_id[sp];
            d = stack_d[sp];
            continue;
        }
        n = (LnvS3dNode_ *)lnv_handle_table_get(&scene->nodes, cur_id);
        if (n == NULL) {
            cur_id = 0u;
            continue;
        }
        n->depth = d;
        if (cur_id != root->self_id && n->next_sibling_id != 0u &&
            sp < (uint32_t)(sizeof(stack_id) / sizeof(stack_id[0]))) {
            stack_id[sp] = n->next_sibling_id;
            stack_d[sp] = d;
            sp++;
        }
        if (n->first_child_id != 0u) {
            cur_id = n->first_child_id;
            d++;
        } else {
            cur_id = 0u;
        }
    }
}

/* A mesh, a material or an environment has changed, or the renderer goes before the scene, against the rule: the views let go then. */
static void s3d_r3d_changed_(void *user)
{
    LnvScene3D *scene = (LnvScene3D *)user;
    scene->r3d_watch.told = false;
    lnv_watch_tell_(scene->watching);
}

static void s3d_r3d_gone_(void *user)
{
    lnv_watch_gone_(&((LnvScene3D *)user)->watching);
}

void lnv_s3d_watch_(LnvScene3D *scene, LnvWatch_ *watch)
{
    lnv_watch_add_(&scene->watching, watch);
}

/* ==== Public API ============================================================================== */

LnvResult lnv_s3d_create(LnvRender3D *r3d, const LnvS3dDesc *desc, LnvScene3D **out_scene)
{
    LnvContext *ctx;
    const LnvAllocator *a;
    LnvS3dDesc d;
    LnvScene3D *scene;
    uint32_t init_cap, i;
    LnvResult r;

    if (out_scene != NULL) *out_scene = NULL;
    if (r3d == NULL || out_scene == NULL) return LNV_ERR_INVALID_ARGUMENT;
    ctx = lnv_r3d_get_context_(r3d);
    if (ctx == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(ctx);
    if (r != LNV_OK) return r;

    d = lnv_s3d_desc_init();
    if (desc != NULL) {
        if (desc->size < (uint32_t)sizeof(LnvS3dDesc)) {
            return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_s3d_create: invalid LnvS3dDesc size");
        }
        if (desc->max_nodes > LNV_S3D_MAX_NODES) {
            return lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED,
                                    "lnv_s3d_create: max_nodes %u exceeds LNV_S3D_MAX_NODES (%u)",
                                    desc->max_nodes, LNV_S3D_MAX_NODES);
        }
        d = *desc;
    }

    a = lnv_context_allocator(ctx);
    scene = (LnvScene3D *)lnv_alloc(a, sizeof(LnvScene3D), LNV_ALIGNOF(LnvScene3D));
    if (scene == NULL) return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_s3d_create: out of memory");
    memset(scene, 0, sizeof(*scene));
    scene->r3d = r3d;
    scene->ctx = ctx;
    scene->allocator = a;
    scene->max_nodes = d.max_nodes != 0u ? d.max_nodes : LNV_S3D_MAX_NODES;
    scene->r3d_watch.changed = s3d_r3d_changed_;
    scene->r3d_watch.gone = s3d_r3d_gone_;
    scene->r3d_watch.user = scene;
    lnv_r3d_watch_(r3d, &scene->r3d_watch);
    init_cap = d.initial_nodes != 0u ? d.initial_nodes : 256u;
    if (init_cap > scene->max_nodes) init_cap = scene->max_nodes;

    for (i = 0u; i <= LNV_S3D_MAX_HIERARCHY_DEPTH; ++i) {
        lnv_vec_init(&scene->depth_lists[i], a, sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    }
    lnv_vec_init(&scene->dirty_nodes, a, sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    lnv_vec_init(&scene->submit_joint_mats, a, sizeof(LnvMat4), LNV_ALIGNOF(LnvMat4));
    lnv_vec_init(&scene->anim_touched_nodes, a, sizeof(uint64_t), LNV_ALIGNOF(uint64_t));

    lnv_context_object_created(ctx);

    /* Pass scene->max_nodes as handle table max_slots (init_cap is only initial vec reserve). */
    r = lnv_handle_table_init(&scene->nodes, a, sizeof(LnvS3dNode_), LNV_ALIGNOF(LnvS3dNode_),
                              LNV_HANDLE_TAG_S3D_NODE, scene->max_nodes);
    if (r != LNV_OK) goto fail;
    r = lnv_handle_table_init(&scene->skins, a, sizeof(LnvS3dSkin_), LNV_ALIGNOF(LnvS3dSkin_),
                              LNV_HANDLE_TAG_S3D_SKIN, 0u);
    if (r != LNV_OK) goto fail;
    r = lnv_handle_table_init(&scene->clips, a, sizeof(LnvS3dClip_), LNV_ALIGNOF(LnvS3dClip_),
                              LNV_HANDLE_TAG_S3D_CLIP, 0u);
    if (r != LNV_OK) goto fail;
    r = lnv_handle_table_init(&scene->assets, a, sizeof(LnvS3dAsset_), LNV_ALIGNOF(LnvS3dAsset_),
                              LNV_HANDLE_TAG_S3D_ASSET, 0u);
    if (r != LNV_OK) goto fail;

    r = lnv_vec_reserve(&scene->dirty_nodes, init_cap);
    if (r != LNV_OK) goto fail;
    r = lnv_vec_reserve(&scene->submit_joint_mats, LNV_R3D_MAX_JOINTS);
    if (r != LNV_OK) goto fail;
    r = lnv_vec_reserve(&scene->anim_touched_nodes, 64u);
    if (r != LNV_OK) goto fail;

    *out_scene = scene;
    return LNV_OK;

fail:
    lnv_s3d_destroy(scene);
    return r;
}

void lnv_s3d_destroy(LnvScene3D *scene)
{
    uint32_t cursor, i;
    uint64_t h;
    void *payload;
    LnvContext *ctx;
    const LnvAllocator *a;
    if (scene == NULL) return;
    ctx = scene->ctx;
    a = scene->allocator;
    lnv_watch_gone_(&scene->watching);
    lnv_watch_remove_(&scene->r3d_watch);

    cursor = 0u;
    while (lnv_handle_table_next(&scene->assets, &cursor, &h, &payload)) {
        s3d_asset_free_payload_(scene, (LnvS3dAsset_ *)payload);
    }
    cursor = 0u;
    while (lnv_handle_table_next(&scene->clips, &cursor, &h, &payload)) {
        lnv_s3d_clip_free_payload_(scene, (LnvS3dClip_ *)payload);
    }
    cursor = 0u;
    while (lnv_handle_table_next(&scene->skins, &cursor, &h, &payload)) {
        s3d_skin_free_payload_(scene, (LnvS3dSkin_ *)payload);
    }
    cursor = 0u;
    while (lnv_handle_table_next(&scene->nodes, &cursor, &h, &payload)) {
        s3d_node_free_payload_(scene, (LnvS3dNode_ *)payload);
    }

    lnv_handle_table_destroy(&scene->assets);
    lnv_handle_table_destroy(&scene->clips);
    lnv_handle_table_destroy(&scene->skins);
    lnv_handle_table_destroy(&scene->nodes);

    for (i = 0u; i <= LNV_S3D_MAX_HIERARCHY_DEPTH; ++i) {
        lnv_vec_destroy(&scene->depth_lists[i]);
    }
    lnv_vec_destroy(&scene->dirty_nodes);
    lnv_vec_destroy(&scene->submit_joint_mats);
    lnv_vec_destroy(&scene->anim_touched_nodes);

    lnv_context_object_destroyed(ctx);
    lnv_free(a, scene, sizeof(LnvScene3D), LNV_ALIGNOF(LnvScene3D));
}

LnvResult lnv_s3d_node_create(LnvScene3D *scene, LnvS3dNode parent_or_zero, const char *name, LnvS3dNode *out_node)
{
    LnvS3dNode_ *parent = NULL;
    LnvS3dNode_ *n;
    uint64_t id = 0u;
    void *payload = NULL;
    uint32_t depth = 0u;
    LnvResult r;

    if (out_node != NULL) out_node->id = 0u;
    if (scene == NULL || out_node == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_s3d_check_thread_(scene);
    if (r != LNV_OK) return r;

    if (scene->nodes.live_count_ >= scene->max_nodes) {
        return lnv_context_fail(scene->ctx, LNV_ERR_LIMIT_EXCEEDED,
                                "lnv_s3d_node_create: exceeded max_nodes (%u)", scene->max_nodes);
    }
    if (parent_or_zero.id != 0u) {
        parent = (LnvS3dNode_ *)lnv_handle_table_get(&scene->nodes, parent_or_zero.id);
        if (parent == NULL) {
            return lnv_context_fail(scene->ctx, LNV_ERR_STALE_HANDLE, "lnv_s3d_node_create: stale parent handle");
        }
        depth = parent->depth + 1u;
        if (depth > LNV_S3D_MAX_HIERARCHY_DEPTH) {
            return lnv_context_fail(scene->ctx, LNV_ERR_LIMIT_EXCEEDED,
                                    "lnv_s3d_node_create: depth %u exceeds LNV_S3D_MAX_HIERARCHY_DEPTH (%u)",
                                    depth, LNV_S3D_MAX_HIERARCHY_DEPTH);
        }
    }

    r = lnv_handle_table_create(&scene->nodes, &id, &payload);
    if (r != LNV_OK) return r;
    n = (LnvS3dNode_ *)payload;
    memset(n, 0, sizeof(*n));
    n->self_id = id;
    n->depth = depth;
    n->trs = lnv_s3d_transform_init();
    n->local_matrix = lnv_mat4_identity();
    n->world_matrix = lnv_mat4_identity();
    n->visible = true;
    n->effective_visible = (parent != NULL) ? parent->effective_visible : true;

    if (name != NULL && name[0] != '\0') {
        size_t len = strlen(name);
        if (len >= LNV_S3D_MAX_NAME_LEN) len = LNV_S3D_MAX_NAME_LEN - 1u;
        n->name = (char *)lnv_alloc(scene->allocator, len + 1u, 1u);
        if (n->name == NULL) {
            (void)lnv_handle_table_release(&scene->nodes, id);
            return lnv_context_fail(scene->ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_s3d_node_create: out of memory");
        }
        memcpy(n->name, name, len);
        n->name[len] = '\0';
        n->name_bytes = len + 1u;
    }

    if (parent != NULL) {
        s3d_link_to_parent_(scene, n, parent);
        if (parent->world_dirty) {
            if (lnv_vec_push(&scene->dirty_nodes, &id) != LNV_OK) {
                s3d_unlink_from_parent_(scene, n);
                if (n->name != NULL) {
                    lnv_free(scene->allocator, n->name, n->name_bytes, 1u);
                    n->name = NULL;
                }
                (void)lnv_handle_table_release(&scene->nodes, id);
                return lnv_context_fail(scene->ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_s3d_node_create: out of memory");
            }
            n->world_dirty = true;
            scene->any_dirty = true;
        } else {
            n->world_matrix = parent->world_matrix;
        }
    }

    out_node->id = id;
    return LNV_OK;
}

void lnv_s3d_node_destroy(LnvScene3D *scene, LnvS3dNode node)
{
    /* Zero-allocation sibling-list DFS: stack depth is O(hierarchy height), immune to OOM (31#1, 39#9). */
    LnvS3dNode_ *root;
    uint64_t stack[LNV_S3D_MAX_HIERARCHY_DEPTH + 2u];
    uint32_t sp = 0u;
    uint64_t cur_id;
    if (scene == NULL || node.id == 0u) return;
    if (lnv_s3d_check_thread_(scene) != LNV_OK) return;
    root = (LnvS3dNode_ *)lnv_handle_table_get(&scene->nodes, node.id);
    if (root == NULL) return;

    s3d_unlink_from_parent_(scene, root);

    cur_id = node.id;
    while (cur_id != 0u || sp > 0u) {
        LnvS3dNode_ *cur;
        uint64_t next_sib, first_ch;
        if (cur_id == 0u) {
            cur_id = stack[--sp];
            continue;
        }
        cur = (LnvS3dNode_ *)lnv_handle_table_get(&scene->nodes, cur_id);
        if (cur == NULL) {
            cur_id = 0u;
            continue;
        }
        next_sib = (cur_id != node.id) ? cur->next_sibling_id : 0u;
        first_ch = cur->first_child_id;
        if (next_sib != 0u && sp < (uint32_t)(sizeof(stack) / sizeof(stack[0]))) {
            stack[sp++] = next_sib;
        }
        s3d_node_free_payload_(scene, cur);
        (void)lnv_handle_table_release(&scene->nodes, cur_id);
        cur_id = first_ch;
    }
    lnv_watch_tell_(scene->watching);
}

LnvResult lnv_s3d_node_set_parent(LnvScene3D *scene, LnvS3dNode node, LnvS3dNode new_parent_or_zero)
{
    LnvS3dNode_ *n;
    LnvS3dNode_ *np = NULL;
    uint32_t new_depth = 0u;
    uint32_t sub_h;
    uint64_t walk;
    LnvResult r;

    if (scene == NULL || node.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_s3d_check_thread_(scene);
    if (r != LNV_OK) return r;
    n = (LnvS3dNode_ *)lnv_handle_table_get(&scene->nodes, node.id);
    if (n == NULL) return lnv_context_fail(scene->ctx, LNV_ERR_STALE_HANDLE, "lnv_s3d_node_set_parent: stale node");

    if (new_parent_or_zero.id == n->parent_id) return LNV_OK;
    if (new_parent_or_zero.id == node.id) {
        return lnv_context_fail(scene->ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_s3d_node_set_parent: node cannot parent itself");
    }

    if (new_parent_or_zero.id != 0u) {
        np = (LnvS3dNode_ *)lnv_handle_table_get(&scene->nodes, new_parent_or_zero.id);
        if (np == NULL) {
            return lnv_context_fail(scene->ctx, LNV_ERR_STALE_HANDLE, "lnv_s3d_node_set_parent: stale parent");
        }
        walk = np->self_id;
        while (walk != 0u) {
            const LnvS3dNode_ *w;
            if (walk == node.id) {
                return lnv_context_fail(scene->ctx, LNV_ERR_INVALID_ARGUMENT,
                                        "lnv_s3d_node_set_parent: reparenting would create a cycle");
            }
            w = (const LnvS3dNode_ *)lnv_handle_table_get(&scene->nodes, walk);
            walk = (w != NULL) ? w->parent_id : 0u;
        }
        new_depth = np->depth + 1u;
    }

    sub_h = s3d_subtree_max_rel_depth_(scene, n);
    if (new_depth + sub_h > LNV_S3D_MAX_HIERARCHY_DEPTH) {
        return lnv_context_fail(scene->ctx, LNV_ERR_LIMIT_EXCEEDED,
                                "lnv_s3d_node_set_parent: hierarchy depth %u exceeds LNV_S3D_MAX_HIERARCHY_DEPTH (%u)",
                                new_depth + sub_h, LNV_S3D_MAX_HIERARCHY_DEPTH);
    }

    s3d_unlink_from_parent_(scene, n);
    if (np != NULL) s3d_link_to_parent_(scene, n, np);
    s3d_update_subtree_depths_(scene, n, new_depth);
    lnv_s3d_mark_dirty_subtree_(scene, n);
    return LNV_OK;
}

LnvResult lnv_s3d_node_set_trs(LnvScene3D *scene, LnvS3dNode node, const LnvS3dTransform *trs)
{
    LnvS3dNode_ *n;
    LnvResult r;
    if (scene == NULL || trs == NULL || node.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_s3d_check_thread_(scene);
    if (r != LNV_OK) return r;
    if (!lnv_s3d_vec3_is_finite_(trs->translation) || !lnv_s3d_quat_is_finite_(trs->rotation) ||
        !lnv_s3d_vec3_is_finite_(trs->scale)) {
        return lnv_context_fail(scene->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_s3d_node_set_trs: non-finite TRS");
    }
    n = (LnvS3dNode_ *)lnv_handle_table_get(&scene->nodes, node.id);
    if (n == NULL) return lnv_context_fail(scene->ctx, LNV_ERR_STALE_HANDLE, "lnv_s3d_node_set_trs: stale node");
    if (memcmp(&n->trs, trs, sizeof(*trs)) == 0) return LNV_OK;
    n->trs = *trs;
    n->local_dirty = true;
    lnv_s3d_mark_dirty_subtree_(scene, n);
    return LNV_OK;
}

LnvResult lnv_s3d_node_get_trs(const LnvScene3D *scene, LnvS3dNode node, LnvS3dTransform *out_trs)
{
    const LnvS3dNode_ *n;
    LnvResult r;
    if (scene == NULL || out_trs == NULL || node.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_s3d_check_thread_(scene);
    if (r != LNV_OK) return r;
    n = (const LnvS3dNode_ *)lnv_handle_table_get(&scene->nodes, node.id);
    if (n == NULL) return lnv_context_fail(scene->ctx, LNV_ERR_STALE_HANDLE, "lnv_s3d_node_get_trs: stale node");
    *out_trs = n->trs;
    return LNV_OK;
}

LnvResult lnv_s3d_node_get_world_matrix(LnvScene3D *scene, LnvS3dNode node, LnvMat4 *out_world)
{
    const LnvS3dNode_ *n;
    LnvResult r;
    if (scene == NULL || out_world == NULL || node.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_s3d_check_thread_(scene);
    if (r != LNV_OK) return r;
    n = (const LnvS3dNode_ *)lnv_handle_table_get(&scene->nodes, node.id);
    if (n == NULL) {
        return lnv_context_fail(scene->ctx, LNV_ERR_STALE_HANDLE, "lnv_s3d_node_get_world_matrix: stale node");
    }
    r = lnv_s3d_flush_transforms_(scene);
    if (r != LNV_OK) return r;
    *out_world = n->world_matrix;
    return LNV_OK;
}

LnvResult lnv_s3d_node_set_visible(LnvScene3D *scene, LnvS3dNode node, bool visible)
{
    LnvS3dNode_ *n;
    LnvResult r;
    if (scene == NULL || node.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_s3d_check_thread_(scene);
    if (r != LNV_OK) return r;
    n = (LnvS3dNode_ *)lnv_handle_table_get(&scene->nodes, node.id);
    if (n == NULL) return lnv_context_fail(scene->ctx, LNV_ERR_STALE_HANDLE, "lnv_s3d_node_set_visible: stale node");
    if (n->visible != visible) {
        n->visible = visible;
        lnv_s3d_mark_dirty_subtree_(scene, n);
    }
    return LNV_OK;
}

LnvResult lnv_s3d_node_find_by_name(const LnvScene3D *scene, const char *name, LnvS3dNode *out_node)
{
    uint32_t cursor = 0u;
    uint64_t h = 0u;
    void *payload = NULL;
    LnvResult r;
    if (out_node != NULL) out_node->id = 0u;
    if (scene == NULL || name == NULL || out_node == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_s3d_check_thread_(scene);
    if (r != LNV_OK) return r;
    while (lnv_handle_table_next(&((LnvScene3D *)(uintptr_t)scene)->nodes, &cursor, &h, &payload)) {
        const LnvS3dNode_ *n = (const LnvS3dNode_ *)payload;
        if (n->name != NULL && strcmp(n->name, name) == 0) {
            out_node->id = h;
            return LNV_OK;
        }
    }
    return LNV_ERR_NOT_FOUND;
}

LnvResult lnv_s3d_node_set_mesh(LnvScene3D *scene, LnvS3dNode node, LnvR3dMesh mesh,
                                const LnvR3dMaterial *submesh_materials, uint32_t material_count)
{
    LnvS3dNode_ *n;
    LnvR3dMaterial *mats = NULL;
    LnvResult r;
    if (scene == NULL || node.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_s3d_check_thread_(scene);
    if (r != LNV_OK) return r;
    n = (LnvS3dNode_ *)lnv_handle_table_get(&scene->nodes, node.id);
    if (n == NULL) return lnv_context_fail(scene->ctx, LNV_ERR_STALE_HANDLE, "lnv_s3d_node_set_mesh: stale node");

    if (mesh.id == 0u) {
        if (n->submesh_materials != NULL) {
            lnv_free(scene->allocator, n->submesh_materials, (size_t)n->material_count * sizeof(LnvR3dMaterial),
                     LNV_ALIGNOF(LnvR3dMaterial));
            n->submesh_materials = NULL;
            n->material_count = 0u;
        }
        n->mesh.id = 0u;
        lnv_watch_tell_(scene->watching);
        return LNV_OK;
    }

    {
        LnvR3dBounds b;
        r = lnv_r3d_mesh_bounds(scene->r3d, mesh, &b);
        if (r != LNV_OK) return r;
    }
    if (material_count == 0u || submesh_materials == NULL) {
        return lnv_context_fail(scene->ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_s3d_node_set_mesh: submesh_materials and material_count >= 1 required");
    }
    {
        size_t bytes = 0u;
        if (lnv_mul_overflow_size((size_t)material_count, sizeof(LnvR3dMaterial), &bytes)) {
            return lnv_context_fail(scene->ctx, LNV_ERR_LIMIT_EXCEEDED, "lnv_s3d_node_set_mesh: overflow");
        }
        mats = (LnvR3dMaterial *)lnv_alloc(scene->allocator, bytes, LNV_ALIGNOF(LnvR3dMaterial));
        if (mats == NULL) return lnv_context_fail(scene->ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_s3d_node_set_mesh: OOM");
        memcpy(mats, submesh_materials, bytes);
    }
    if (n->submesh_materials != NULL) {
        lnv_free(scene->allocator, n->submesh_materials, (size_t)n->material_count * sizeof(LnvR3dMaterial),
                 LNV_ALIGNOF(LnvR3dMaterial));
    }
    n->mesh = mesh;
    n->submesh_materials = mats;
    n->material_count = material_count;
    lnv_watch_tell_(scene->watching);
    return LNV_OK;
}

LnvResult lnv_s3d_node_set_skin(LnvScene3D *scene, LnvS3dNode node, LnvS3dSkin skin_or_zero)
{
    LnvS3dNode_ *n;
    LnvResult r;
    if (scene == NULL || node.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_s3d_check_thread_(scene);
    if (r != LNV_OK) return r;
    n = (LnvS3dNode_ *)lnv_handle_table_get(&scene->nodes, node.id);
    if (n == NULL) return lnv_context_fail(scene->ctx, LNV_ERR_STALE_HANDLE, "lnv_s3d_node_set_skin: stale node");
    if (skin_or_zero.id != 0u && lnv_handle_table_get(&scene->skins, skin_or_zero.id) == NULL) {
        return lnv_context_fail(scene->ctx, LNV_ERR_STALE_HANDLE, "lnv_s3d_node_set_skin: stale skin");
    }
    n->skin = skin_or_zero;
    lnv_watch_tell_(scene->watching);
    return LNV_OK;
}

LnvResult lnv_s3d_node_set_morph_weights(LnvScene3D *scene, LnvS3dNode node, const float *weights, uint32_t count)
{
    LnvS3dNode_ *n;
    uint32_t i;
    LnvResult r;
    if (scene == NULL || node.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_s3d_check_thread_(scene);
    if (r != LNV_OK) return r;
    if (count > LNV_R3D_MAX_MORPH_TARGETS) {
        return lnv_context_fail(scene->ctx, LNV_ERR_LIMIT_EXCEEDED,
                                "lnv_s3d_node_set_morph_weights: count %u exceeds %u",
                                count, LNV_R3D_MAX_MORPH_TARGETS);
    }
    if (count > 0u && weights == NULL) {
        return lnv_context_fail(scene->ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_s3d_node_set_morph_weights: weights is NULL");
    }
    for (i = 0u; i < count; ++i) {
        if (!isfinite(weights[i])) {
            return lnv_context_fail(scene->ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_s3d_node_set_morph_weights: non-finite weight");
        }
    }
    n = (LnvS3dNode_ *)lnv_handle_table_get(&scene->nodes, node.id);
    if (n == NULL) {
        return lnv_context_fail(scene->ctx, LNV_ERR_STALE_HANDLE, "lnv_s3d_node_set_morph_weights: stale node");
    }
    if (n->morph_count == count && (count == 0u || memcmp(n->morph_weights, weights, (size_t)count * sizeof(float)) == 0)) return LNV_OK;
    n->morph_count = count;
    if (count > 0u) memcpy(n->morph_weights, weights, (size_t)count * sizeof(float));
    lnv_watch_tell_(scene->watching);
    return LNV_OK;
}

LnvResult lnv_s3d_node_set_camera(LnvScene3D *scene, LnvS3dNode node, const LnvR3dCamera *camera_or_null)
{
    LnvS3dNode_ *n;
    LnvResult r;
    if (scene == NULL || node.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_s3d_check_thread_(scene);
    if (r != LNV_OK) return r;
    n = (LnvS3dNode_ *)lnv_handle_table_get(&scene->nodes, node.id);
    if (n == NULL) return lnv_context_fail(scene->ctx, LNV_ERR_STALE_HANDLE, "lnv_s3d_node_set_camera: stale node");
    if (camera_or_null == NULL) {
        n->has_camera = false;
        lnv_watch_tell_(scene->watching);
        return LNV_OK;
    }
    if (camera_or_null->size < (uint32_t)sizeof(LnvR3dCamera)) {
        return lnv_context_fail(scene->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_s3d_node_set_camera: invalid camera size");
    }
    n->camera = *camera_or_null;
    n->has_camera = true;
    lnv_watch_tell_(scene->watching);
    return LNV_OK;
}

LnvResult lnv_s3d_node_set_light(LnvScene3D *scene, LnvS3dNode node, const LnvR3dLight *light_or_null)
{
    LnvS3dNode_ *n;
    LnvResult r;
    if (scene == NULL || node.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_s3d_check_thread_(scene);
    if (r != LNV_OK) return r;
    n = (LnvS3dNode_ *)lnv_handle_table_get(&scene->nodes, node.id);
    if (n == NULL) return lnv_context_fail(scene->ctx, LNV_ERR_STALE_HANDLE, "lnv_s3d_node_set_light: stale node");
    if (light_or_null == NULL) {
        n->has_light = false;
        lnv_watch_tell_(scene->watching);
        return LNV_OK;
    }
    if (light_or_null->size < (uint32_t)sizeof(LnvR3dLight)) {
        return lnv_context_fail(scene->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_s3d_node_set_light: invalid light size");
    }
    n->light = *light_or_null;
    n->has_light = true;
    lnv_watch_tell_(scene->watching);
    return LNV_OK;
}

LnvResult lnv_s3d_skin_create(LnvScene3D *scene, const LnvS3dSkinDesc *desc, LnvS3dSkin *out_skin)
{
    uint32_t i;
    uint64_t handle = 0u;
    void *payload = NULL;
    LnvS3dSkin_ *sk;
    LnvResult r;

    if (out_skin != NULL) out_skin->id = 0u;
    if (scene == NULL || desc == NULL || out_skin == NULL || desc->size < (uint32_t)sizeof(LnvS3dSkinDesc)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    r = lnv_s3d_check_thread_(scene);
    if (r != LNV_OK) return r;
    if (desc->joint_count == 0u || desc->joints == NULL) {
        return lnv_context_fail(scene->ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_s3d_skin_create: joints and joint_count >= 1 required");
    }
    if (desc->joint_count > LNV_R3D_MAX_JOINTS) {
        return lnv_context_fail(scene->ctx, LNV_ERR_LIMIT_EXCEEDED,
                                "lnv_s3d_skin_create: joint_count %u exceeds LNV_R3D_MAX_JOINTS (%u)",
                                desc->joint_count, LNV_R3D_MAX_JOINTS);
    }
    for (i = 0u; i < desc->joint_count; ++i) {
        if (lnv_handle_table_get(&scene->nodes, desc->joints[i].id) == NULL) {
            return lnv_context_fail(scene->ctx, LNV_ERR_STALE_HANDLE,
                                    "lnv_s3d_skin_create: joint %u has stale node handle", i);
        }
    }
    if (desc->skeleton_root.id != 0u && lnv_handle_table_get(&scene->nodes, desc->skeleton_root.id) == NULL) {
        return lnv_context_fail(scene->ctx, LNV_ERR_STALE_HANDLE, "lnv_s3d_skin_create: stale skeleton_root");
    }
    if (desc->inverse_bind_matrices != NULL) {
        for (i = 0u; i < desc->joint_count; ++i) {
            if (!lnv_s3d_mat4_is_finite_(&desc->inverse_bind_matrices[i])) {
                return lnv_context_fail(scene->ctx, LNV_ERR_INVALID_ARGUMENT,
                                        "lnv_s3d_skin_create: inverse_bind_matrices[%u] contains non-finite value", i);
            }
        }
    }

    r = lnv_handle_table_create(&scene->skins, &handle, &payload);
    if (r != LNV_OK) return r;
    sk = (LnvS3dSkin_ *)payload;
    memset(sk, 0, sizeof(*sk));
    sk->joint_count = desc->joint_count;
    sk->skeleton_root = desc->skeleton_root;
    sk->joints = (LnvS3dNode *)lnv_alloc(scene->allocator, (size_t)desc->joint_count * sizeof(LnvS3dNode),
                                         LNV_ALIGNOF(LnvS3dNode));
    sk->inverse_bind_matrices = (LnvMat4 *)lnv_alloc(scene->allocator, (size_t)desc->joint_count * sizeof(LnvMat4),
                                                     LNV_ALIGNOF(LnvMat4));
    if (sk->joints == NULL || sk->inverse_bind_matrices == NULL) {
        s3d_skin_free_payload_(scene, sk);
        (void)lnv_handle_table_release(&scene->skins, handle);
        return lnv_context_fail(scene->ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_s3d_skin_create: out of memory");
    }
    memcpy(sk->joints, desc->joints, (size_t)desc->joint_count * sizeof(LnvS3dNode));
    if (desc->inverse_bind_matrices != NULL) {
        memcpy(sk->inverse_bind_matrices, desc->inverse_bind_matrices,
               (size_t)desc->joint_count * sizeof(LnvMat4));
    } else {
        for (i = 0u; i < desc->joint_count; ++i) {
            sk->inverse_bind_matrices[i] = lnv_mat4_identity();
        }
    }

    out_skin->id = handle;
    return LNV_OK;
}

void lnv_s3d_skin_destroy(LnvScene3D *scene, LnvS3dSkin skin)
{
    LnvS3dSkin_ *sk;
    if (scene == NULL || skin.id == 0u) return;
    if (lnv_s3d_check_thread_(scene) != LNV_OK) return;
    sk = (LnvS3dSkin_ *)lnv_handle_table_get(&scene->skins, skin.id);
    if (sk == NULL) return;
    s3d_skin_free_payload_(scene, sk);
    (void)lnv_handle_table_release(&scene->skins, skin.id);
    lnv_watch_tell_(scene->watching);
}

LnvResult lnv_s3d_submit(LnvScene3D *scene, LnvR3dFrame *frame)
{
    uint32_t cursor = 0u;
    uint64_t h = 0u;
    void *payload = NULL;
    LnvResult r;
    if (scene == NULL || frame == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_s3d_check_thread_(scene);
    if (r != LNV_OK) return r;
    r = lnv_s3d_flush_transforms_(scene);
    if (r != LNV_OK) return r;

    while (lnv_handle_table_next(&scene->nodes, &cursor, &h, &payload)) {
        const LnvS3dNode_ *n = (const LnvS3dNode_ *)payload;
        uint32_t s;
        if (!n->effective_visible) continue;

        if (n->has_light) {
            LnvR3dLight wl = n->light;
            if (wl.kind == LNV_R3D_LIGHT_POINT || wl.kind == LNV_R3D_LIGHT_SPOT) {
                wl.position = s3d_transform_point_(&n->world_matrix, n->light.position);
            }
            if (wl.kind == LNV_R3D_LIGHT_DIRECTIONAL || wl.kind == LNV_R3D_LIGHT_SPOT) {
                wl.direction = s3d_transform_dir_(&n->world_matrix, n->light.direction);
            }
            lnv_r3d_frame_add_light(frame, &wl);
        }

        if (n->mesh.id != 0u && n->material_count > 0u) {
            const LnvS3dSkin_ *sk = (n->skin.id != 0u)
                                        ? (const LnvS3dSkin_ *)lnv_handle_table_get(&scene->skins, n->skin.id)
                                        : NULL;
            if (sk != NULL || n->morph_count > 0u) {
                LnvMat4 *jmats = NULL;
                uint32_t jcount = 0u;
                LnvMat4 draw_world = n->world_matrix;
                if (sk != NULL) {
                    LnvMat4 inv_mesh_world;
                    LnvMat4 base_world = n->world_matrix;
                    uint32_t j;
                    if (sk->skeleton_root.id != 0u) {
                        const LnvS3dNode_ *sr =
                            (const LnvS3dNode_ *)lnv_handle_table_get(&scene->nodes, sk->skeleton_root.id);
                        if (sr != NULL) base_world = sr->world_matrix;
                    }
                    if (!s3d_mat4_invert_(&base_world, &inv_mesh_world)) {
                        inv_mesh_world = lnv_mat4_identity();
                    }
                    if (lnv_vec_resize(&scene->submit_joint_mats, sk->joint_count) != LNV_OK) {
                        return LNV_ERR_OUT_OF_MEMORY;
                    }
                    jmats = (LnvMat4 *)scene->submit_joint_mats.data;
                    jcount = sk->joint_count;
                    for (j = 0u; j < jcount; ++j) {
                        const LnvS3dNode_ *jn =
                            (const LnvS3dNode_ *)lnv_handle_table_get(&scene->nodes, sk->joints[j].id);
                        LnvMat4 jw = (jn != NULL) ? jn->world_matrix : lnv_mat4_identity();
                        jmats[j] = lnv_mat4_mul(inv_mesh_world, lnv_mat4_mul(jw, sk->inverse_bind_matrices[j]));
                    }
                    draw_world = base_world;
                }
                for (s = 0u; s < n->material_count; ++s) {
                    lnv_r3d_frame_draw_mesh_skinned(frame, n->mesh, s, n->submesh_materials[s], &draw_world,
                                                    jmats, jcount, n->morph_count > 0u ? n->morph_weights : NULL,
                                                    n->morph_count);
                }
            } else {
                for (s = 0u; s < n->material_count; ++s) {
                    lnv_r3d_frame_draw_mesh(frame, n->mesh, s, n->submesh_materials[s], &n->world_matrix);
                }
            }
        }
    }
    return LNV_OK;
}

LnvResult lnv_s3d_camera_(LnvScene3D *scene, LnvS3dNode camera_node, LnvR3dCamera *out_camera)
{
    const LnvS3dNode_ *cn;
    LnvMat4 inv_v;
    LnvResult r = lnv_s3d_flush_transforms_(scene);
    if (r != LNV_OK) return r;
    cn = (const LnvS3dNode_ *)lnv_handle_table_get(&scene->nodes, camera_node.id);
    if (cn == NULL) return LNV_ERR_STALE_HANDLE;
    *out_camera = cn->has_camera ? cn->camera : lnv_r3d_camera_init();
    if (s3d_mat4_invert_(&cn->world_matrix, &inv_v)) out_camera->view = inv_v;
    return LNV_OK;
}

LnvResult lnv_s3d_render(LnvScene3D *scene, const LnvR3dTarget *target, LnvS3dNode camera_node_or_zero,
                         const LnvR3dCamera *override_camera, LnvGpuCommandBuffer *cmd)
{
    LnvR3dCamera cam;
    LnvR3dFrame *frame = NULL;
    LnvResult r;
    if (scene == NULL || target == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_s3d_check_thread_(scene);
    if (r != LNV_OK) return r;
    r = lnv_s3d_flush_transforms_(scene);
    if (r != LNV_OK) return r;

    if (override_camera != NULL) {
        cam = *override_camera;
    } else if (camera_node_or_zero.id != 0u) {
        r = lnv_s3d_camera_(scene, camera_node_or_zero, &cam);
        if (r == LNV_ERR_STALE_HANDLE) return lnv_context_fail(scene->ctx, r, "lnv_s3d_render: stale camera node");
        if (r != LNV_OK) return r;
    } else {
        return lnv_context_fail(scene->ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_s3d_render: requires camera_node_or_zero or override_camera");
    }

    r = lnv_r3d_begin(scene->r3d, target, &cam, &frame);
    if (r != LNV_OK) return r;
    r = lnv_s3d_submit(scene, frame);
    if (r != LNV_OK) {
        (void)lnv_r3d_end(scene->r3d, frame, cmd);
        return r;
    }
    return lnv_r3d_end(scene->r3d, frame, cmd);
}

/* ==== Asset Bundles =========================================================================== */

LnvResult lnv_s3d_asset_root(const LnvScene3D *scene, LnvS3dAsset asset, LnvS3dNode *out_root)
{
    const LnvS3dAsset_ *as;
    LnvResult r;
    if (out_root != NULL) out_root->id = 0u;
    if (scene == NULL || out_root == NULL || asset.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_s3d_check_thread_(scene);
    if (r != LNV_OK) return r;
    as = (const LnvS3dAsset_ *)lnv_handle_table_get(&((LnvScene3D *)(uintptr_t)scene)->assets, asset.id);
    if (as == NULL) return lnv_context_fail(scene->ctx, LNV_ERR_STALE_HANDLE, "lnv_s3d_asset_root: stale asset");
    *out_root = as->root_node;
    return LNV_OK;
}

/* Makes `acc` hold the mesh of `n` too. */
static void s3d_grow_bounds_(const LnvScene3D *scene, const LnvS3dNode_ *n, LnvR3dBounds *acc, bool *any)
{
    LnvR3dBounds lb;
    int c;
    memset(&lb, 0, sizeof(lb));
    if (n->mesh.id == 0u || lnv_r3d_mesh_bounds(scene->r3d, n->mesh, &lb) != LNV_OK) return;
    for (c = 0; c < 8; ++c) {
        LnvVec3 pt = lnv_vec3((c & 1) ? lb.max.x : lb.min.x,
                              (c & 2) ? lb.max.y : lb.min.y,
                              (c & 4) ? lb.max.z : lb.min.z);
        LnvVec3 wp = s3d_transform_point_(&n->world_matrix, pt);
        if (!*any) {
            acc->min = wp;
            acc->max = wp;
            *any = true;
        } else {
            if (wp.x < acc->min.x) acc->min.x = wp.x;
            if (wp.y < acc->min.y) acc->min.y = wp.y;
            if (wp.z < acc->min.z) acc->min.z = wp.z;
            if (wp.x > acc->max.x) acc->max.x = wp.x;
            if (wp.y > acc->max.y) acc->max.y = wp.y;
            if (wp.z > acc->max.z) acc->max.z = wp.z;
        }
    }
}

LnvResult lnv_s3d_bounds(LnvScene3D *scene, LnvR3dBounds *out_world_bounds)
{
    LnvR3dBounds acc;
    bool any = false;
    uint32_t cursor = 0u;
    uint64_t h;
    void *payload;
    LnvResult r;

    if (scene == NULL || out_world_bounds == NULL) return LNV_ERR_INVALID_ARGUMENT;
    memset(&acc, 0, sizeof(acc));
    *out_world_bounds = acc;
    r = lnv_s3d_check_thread_(scene);
    if (r != LNV_OK) return r;
    r = lnv_s3d_flush_transforms_(scene);
    if (r != LNV_OK) return r;
    while (lnv_handle_table_next(&scene->nodes, &cursor, &h, &payload)) {
        const LnvS3dNode_ *n = (const LnvS3dNode_ *)payload;
        if (n->effective_visible) s3d_grow_bounds_(scene, n, &acc, &any);
    }
    if (!any) return LNV_ERR_NOT_FOUND;
    *out_world_bounds = acc;
    return LNV_OK;
}

LnvResult lnv_s3d_asset_bounds(LnvScene3D *scene, LnvS3dAsset asset, LnvR3dBounds *out_world_bounds)
{
    const LnvS3dAsset_ *as;
    LnvR3dBounds acc;
    bool any = false;
    uint32_t i;
    LnvResult r;

    if (scene == NULL || out_world_bounds == NULL || asset.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_s3d_check_thread_(scene);
    if (r != LNV_OK) return r;
    as = (const LnvS3dAsset_ *)lnv_handle_table_get(&scene->assets, asset.id);
    if (as == NULL) return lnv_context_fail(scene->ctx, LNV_ERR_STALE_HANDLE, "lnv_s3d_asset_bounds: stale asset");
    r = lnv_s3d_flush_transforms_(scene);
    if (r != LNV_OK) return r;

    memset(&acc, 0, sizeof(acc));
    for (i = 0u; i < as->node_count; ++i) {
        const LnvS3dNode_ *n = (const LnvS3dNode_ *)lnv_handle_table_get(&scene->nodes, as->nodes[i].id);
        if (n != NULL) s3d_grow_bounds_(scene, n, &acc, &any);
    }
    *out_world_bounds = acc;
    return LNV_OK;
}

LnvResult lnv_s3d_asset_clip_count(const LnvScene3D *scene, LnvS3dAsset asset, uint32_t *out_count)
{
    const LnvS3dAsset_ *as;
    LnvResult r;
    if (out_count != NULL) *out_count = 0u;
    if (scene == NULL || out_count == NULL || asset.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_s3d_check_thread_(scene);
    if (r != LNV_OK) return r;
    as = (const LnvS3dAsset_ *)lnv_handle_table_get(&((LnvScene3D *)(uintptr_t)scene)->assets, asset.id);
    if (as == NULL) return lnv_context_fail(scene->ctx, LNV_ERR_STALE_HANDLE, "lnv_s3d_asset_clip_count: stale asset");
    *out_count = as->clip_count;
    return LNV_OK;
}

LnvResult lnv_s3d_asset_clip_at(const LnvScene3D *scene, LnvS3dAsset asset, uint32_t index, LnvS3dClip *out_clip)
{
    const LnvS3dAsset_ *as;
    LnvResult r;
    if (out_clip != NULL) out_clip->id = 0u;
    if (scene == NULL || out_clip == NULL || asset.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_s3d_check_thread_(scene);
    if (r != LNV_OK) return r;
    as = (const LnvS3dAsset_ *)lnv_handle_table_get(&((LnvScene3D *)(uintptr_t)scene)->assets, asset.id);
    if (as == NULL) return lnv_context_fail(scene->ctx, LNV_ERR_STALE_HANDLE, "lnv_s3d_asset_clip_at: stale asset");
    if (index >= as->clip_count) {
        return lnv_context_fail(scene->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_s3d_asset_clip_at: index out of range");
    }
    *out_clip = as->clips[index];
    return LNV_OK;
}

#if defined(_MSC_VER) && !defined(__clang__)
#define LNV_S3D_NOINLINE_ __declspec(noinline)
#else
#define LNV_S3D_NOINLINE_
#endif

static LNV_S3D_NOINLINE_ void s3d_asset_destroy_clips_(LnvScene3D *scene, LnvS3dAsset_ *as)
{
    uint32_t i = as->clip_count;
    while (i > 0u) {
        --i;
        lnv_s3d_clip_destroy(scene, as->clips[i]);
    }
}

static LNV_S3D_NOINLINE_ void s3d_asset_destroy_skins_(LnvScene3D *scene, LnvS3dAsset_ *as)
{
    uint32_t i = as->skin_count;
    while (i > 0u) {
        --i;
        lnv_s3d_skin_destroy(scene, as->skins[i]);
    }
}

static LNV_S3D_NOINLINE_ void s3d_asset_destroy_nodes_(LnvScene3D *scene, LnvS3dAsset_ *as)
{
    uint32_t i = as->node_count;
    while (i > 0u) {
        --i;
        lnv_s3d_node_destroy(scene, as->nodes[i]);
    }
}

static LNV_S3D_NOINLINE_ void s3d_asset_destroy_materials_(LnvRender3D *r3d, LnvS3dAsset_ *as)
{
    uint32_t i = as->material_count;
    while (i > 0u) {
        --i;
        lnv_r3d_material_destroy(r3d, as->materials[i]);
    }
}

static LNV_S3D_NOINLINE_ void s3d_asset_destroy_meshes_(LnvRender3D *r3d, LnvS3dAsset_ *as)
{
    uint32_t i = as->mesh_count;
    while (i > 0u) {
        --i;
        lnv_r3d_mesh_destroy(r3d, as->meshes[i]);
    }
}

static LNV_S3D_NOINLINE_ void s3d_asset_destroy_gpu_res_(LnvGpuDevice *dev, LnvS3dAsset_ *as)
{
    uint32_t i;
    if (dev == NULL) return;
    i = as->sampler_count;
    while (i > 0u) {
        --i;
        lnv_gpu_sampler_destroy(dev, as->samplers[i]);
    }
    i = as->texture_count;
    while (i > 0u) {
        --i;
        lnv_gpu_texture_destroy(dev, as->textures[i]);
    }
}

void lnv_s3d_asset_destroy(LnvScene3D *scene, LnvS3dAsset asset)
{
    LnvS3dAsset_ *as;
    LnvGpuDevice *dev;
    if (scene == NULL || asset.id == 0u) return;
    if (lnv_s3d_check_thread_(scene) != LNV_OK) return;
    as = (LnvS3dAsset_ *)lnv_handle_table_get(&scene->assets, asset.id);
    if (as == NULL) return;
    dev = lnv_r3d_get_device_(scene->r3d);

    /* Strict reverse creation order cleanup (RFC-0024 §3.4). */
    s3d_asset_destroy_clips_(scene, as);
    s3d_asset_destroy_skins_(scene, as);
    if (as->root_node.id != 0u) {
        lnv_s3d_node_destroy(scene, as->root_node);
    }
    s3d_asset_destroy_nodes_(scene, as);
    s3d_asset_destroy_materials_(scene->r3d, as);
    s3d_asset_destroy_meshes_(scene->r3d, as);
    s3d_asset_destroy_gpu_res_(dev, as);
    s3d_asset_free_payload_(scene, as);
    (void)lnv_handle_table_release(&scene->assets, asset.id);
}

#ifdef __cplusplus
extern "C" {
#endif

LnvRender3D *lnv_s3d_get_r3d_(const LnvScene3D *scene)
{
    return scene != NULL ? scene->r3d : NULL;
}

LnvContext *lnv_s3d_get_context_(const LnvScene3D *scene)
{
    return scene != NULL ? scene->ctx : NULL;
}

const LnvAllocator *lnv_s3d_get_allocator_(const LnvScene3D *scene)
{
    return scene != NULL ? scene->allocator : NULL;
}

LnvResult lnv_s3d_asset_create_(
    LnvScene3D *scene,
    LnvS3dNode root_node,
    const LnvS3dNode *nodes, uint32_t node_count,
    const LnvS3dSkin *skins, uint32_t skin_count,
    const LnvS3dClip *clips, uint32_t clip_count,
    const LnvR3dMaterial *materials, uint32_t material_count,
    const LnvR3dMesh *meshes, uint32_t mesh_count,
    const LnvGpuTexture *textures, uint32_t texture_count,
    const LnvGpuSampler *samplers, uint32_t sampler_count,
    LnvS3dAsset *out_asset)
{
    LnvS3dAsset_ *as;
    void *payload = NULL;
    LnvResult r;
    uint64_t id = 0u;
    if (out_asset != NULL) out_asset->id = 0u;
    if (scene == NULL || out_asset == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_s3d_check_thread_(scene);
    if (r != LNV_OK) return r;

    r = lnv_handle_table_create(&scene->assets, &id, &payload);
    if (r != LNV_OK) return r;
    as = (LnvS3dAsset_ *)payload;
    memset(as, 0, sizeof(*as));
    as->root_node = root_node;

#define S3D_DUP_ARR_(dst, dst_cnt, src, cnt, T)                                                              \
    do {                                                                                                     \
        if ((cnt) > 0u) {                                                                                    \
            size_t bytes_ = 0u;                                                                              \
            if (lnv_mul_overflow_size((size_t)(cnt), sizeof(T), &bytes_)) {                                  \
                s3d_asset_free_payload_(scene, as);                                                          \
                (void)lnv_handle_table_release(&scene->assets, id);                                          \
                return lnv_context_fail(scene->ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_s3d_asset_create_: overflow");\
            }                                                                                                \
            (dst) = (T *)lnv_alloc(scene->allocator, bytes_, LNV_ALIGNOF(T));                                \
            if ((dst) == NULL) {                                                                             \
                s3d_asset_free_payload_(scene, as);                                                          \
                (void)lnv_handle_table_release(&scene->assets, id);                                          \
                return lnv_context_fail(scene->ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_s3d_asset_create_: OOM");    \
            }                                                                                                \
            memcpy((dst), (src), bytes_);                                                                    \
            (dst_cnt) = (cnt);                                                                               \
        }                                                                                                    \
    } while (0)

    S3D_DUP_ARR_(as->nodes, as->node_count, nodes, node_count, LnvS3dNode);
    S3D_DUP_ARR_(as->skins, as->skin_count, skins, skin_count, LnvS3dSkin);
    S3D_DUP_ARR_(as->clips, as->clip_count, clips, clip_count, LnvS3dClip);
    S3D_DUP_ARR_(as->materials, as->material_count, materials, material_count, LnvR3dMaterial);
    S3D_DUP_ARR_(as->meshes, as->mesh_count, meshes, mesh_count, LnvR3dMesh);
    S3D_DUP_ARR_(as->textures, as->texture_count, textures, texture_count, LnvGpuTexture);
    S3D_DUP_ARR_(as->samplers, as->sampler_count, samplers, sampler_count, LnvGpuSampler);
#undef S3D_DUP_ARR_

    out_asset->id = id;
    return LNV_OK;
}

void lnv_s3d_reset_dirty_visits_for_test_(LnvScene3D *scene)
{
    if (scene != NULL) scene->dirty_visits_for_test = 0u;
}

uint64_t lnv_s3d_dirty_visits_for_test_(const LnvScene3D *scene)
{
    return scene != NULL ? scene->dirty_visits_for_test : 0u;
}

#ifdef __cplusplus
}
#endif
