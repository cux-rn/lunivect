/*
 * Lunivect Animation - LnvStoryboardBuilder, immutable LnvStoryboard, stateless sampling,
 * and deterministic marker collection (T4-ANIM-02, RFC-0016).
 * SPDX-License-Identifier: MIT
 */
#include "anim_internal.h"

#include "lunivect/core/overflow.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

#define SB_MAX_FINITE_NS (INT64_MAX / 2)

/* ---- Builder types -------------------------------------------------------------------------- */

typedef struct BuilderGroup_ {
    uint32_t parent_group; /* UINT32_MAX for root */
    uint32_t depth;
    LnvTimelineGroupKind kind;
    int64_t offset_ns;
    int64_t min_duration_ns;
    uint32_t repeat_count;
    LnvAnimDirection direction;
    LnvAnimFillMode fill_mode;
    float speed;
    uint32_t first_child; /* index into builder->children, UINT32_MAX if none */
    uint32_t last_child;
    uint32_t child_group_count;
    uint32_t marker_count;
} BuilderGroup_;

typedef struct BuilderChild_ {
    bool is_group;
    uint32_t index;
    uint32_t next_sibling; /* UINT32_MAX if last */
} BuilderChild_;

typedef struct BuilderTrack_ {
    uint32_t parent_group;
    uint32_t target_slot;
    uint32_t prop_id;
    LnvAnimValue from;
    LnvAnimValue to;
    uint32_t kf_offset;
    uint32_t kf_count;
    LnvAnimColorSpace color_space;
    int64_t offset_ns;
    int64_t duration_ns;
    LnvEasing easing;
    uint32_t repeat_count;
    LnvAnimDirection direction;
    LnvAnimFillMode fill_mode;
    float speed;
} BuilderTrack_;

typedef struct BuilderMarker_ {
    uint32_t parent_group;
    int64_t time_ns;
    uint32_t marker_id;
    uint32_t name_offset;
    uint64_t payload;
} BuilderMarker_;

struct LnvStoryboardBuilder {
    LnvContext *ctx;
    const LnvAllocator *alloc;

    BuilderGroup_ *groups;
    uint32_t group_count;
    uint32_t group_cap;

    BuilderChild_ *children;
    uint32_t child_count;
    uint32_t child_cap;

    BuilderTrack_ *tracks;
    uint32_t track_count;
    uint32_t track_cap;

    BuilderMarker_ *markers;
    uint32_t marker_count;
    uint32_t marker_cap;

    LnvKeyframe *keyframes;
    uint32_t kf_count;
    uint32_t kf_cap;

    char *strings;
    size_t str_len;
    size_t str_cap;
};

/* ---- Generic grow helper -------------------------------------------------------------------- */

static bool sb_grow_array_(const LnvAllocator *alloc, void **ptr, uint32_t *cap, uint32_t need,
                           size_t elem_size, size_t elem_align)
{
    uint32_t ncap;
    size_t obytes = 0u, nbytes = 0u;
    void *grown;
    if (need <= *cap) return true;
    ncap = *cap == 0u ? 8u : *cap;
    while (ncap < need) {
        if (ncap > UINT32_MAX / 2u) return false;
        ncap *= 2u;
    }
    if (lnv_mul_overflow_size((size_t)(*cap), elem_size, &obytes) ||
        lnv_mul_overflow_size((size_t)ncap, elem_size, &nbytes)) {
        return false;
    }
    grown = lnv_realloc(alloc, *ptr, obytes, nbytes, elem_align);
    if (grown == NULL) return false;
    *ptr = grown;
    *cap = ncap;
    return true;
}

static bool sb_grow_strings_(LnvStoryboardBuilder *b, size_t add_bytes)
{
    size_t need, ncap;
    char *grown;
    if (lnv_add_overflow_size(b->str_len, add_bytes, &need)) return false;
    if (need <= b->str_cap) return true;
    ncap = b->str_cap == 0u ? 64u : b->str_cap;
    while (ncap < need) {
        if (ncap > SIZE_MAX / 2u) return false;
        ncap *= 2u;
    }
    grown = (char *)lnv_realloc(b->alloc, b->strings, b->str_cap, ncap, 1u);
    if (grown == NULL) return false;
    b->strings = grown;
    b->str_cap = ncap;
    return true;
}

static LnvResult sb_append_child_(LnvStoryboardBuilder *b, uint32_t parent_group, bool is_group,
                                  uint32_t child_idx)
{
    void *p = b->children;
    uint32_t idx;
    if (!sb_grow_array_(b->alloc, &p, &b->child_cap, b->child_count + 1u, sizeof(BuilderChild_),
                        ANIM_ALIGNOF(BuilderChild_))) {
        return LNV_ERR_OUT_OF_MEMORY;
    }
    b->children = (BuilderChild_ *)p;
    idx = b->child_count++;
    b->children[idx].is_group = is_group;
    b->children[idx].index = child_idx;
    b->children[idx].next_sibling = UINT32_MAX;

    if (b->groups[parent_group].first_child == UINT32_MAX) {
        b->groups[parent_group].first_child = idx;
    } else {
        b->children[b->groups[parent_group].last_child].next_sibling = idx;
    }
    b->groups[parent_group].last_child = idx;
    return LNV_OK;
}

/* ---- Builder lifecycle & authoring ---------------------------------------------------------- */

LnvResult lnv_storyboard_builder_create(LnvContext *ctx, const LnvStoryboardBuilderDesc *desc,
                                        LnvStoryboardBuilder **out_builder)
{
    const LnvAllocator *alloc;
    LnvStoryboardBuilder *b;
    LnvStoryboardBuilderDesc cfg;
    void *gp = NULL;

    if (out_builder != NULL) *out_builder = NULL;
    if (ctx == NULL || out_builder == NULL) return LNV_ERR_INVALID_ARGUMENT;

    memset(&cfg, 0, sizeof(cfg));
    cfg.size = (uint32_t)sizeof(cfg);
    cfg.root_kind = LNV_TIMELINE_GROUP_PARALLEL;
    cfg.root_direction = LNV_ANIM_DIR_NORMAL;
    cfg.root_fill_mode = LNV_ANIM_FILL_NONE;
    cfg.root_speed = 1.0f;

    if (desc != NULL) {
        if (!LNV_DESC_HAS(desc, LnvStoryboardBuilderDesc, flags)) {
            return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_storyboard_builder_create: desc->size too small");
        }
        if (desc->flags != 0u) {
            return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_storyboard_builder_create: reserved flags must be 0");
        }
        if (desc->root_kind > LNV_TIMELINE_GROUP_SERIAL ||
            desc->root_min_duration_ns < 0 ||
            desc->root_direction > LNV_ANIM_DIR_ALTERNATE_REVERSE ||
            desc->root_fill_mode > LNV_ANIM_FILL_BOTH ||
            !isfinite(desc->root_speed) || desc->root_speed < 0.0f) {
            return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_storyboard_builder_create: invalid root group parameters");
        }
        cfg = *desc;
        if (cfg.root_speed == 0.0f) cfg.root_speed = 1.0f;
    }

    alloc = lnv_context_allocator(ctx);
    b = (LnvStoryboardBuilder *)lnv_alloc(alloc, sizeof(LnvStoryboardBuilder),
                                          ANIM_ALIGNOF(LnvStoryboardBuilder));
    if (b == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(b, 0, sizeof(*b));
    b->ctx = ctx;
    b->alloc = alloc;

    if (!sb_grow_array_(alloc, &gp, &b->group_cap, 1u, sizeof(BuilderGroup_), ANIM_ALIGNOF(BuilderGroup_)) ||
        !sb_grow_strings_(b, 1u)) {
        if (gp != NULL) {
            lnv_free(alloc, gp, (size_t)b->group_cap * sizeof(BuilderGroup_), ANIM_ALIGNOF(BuilderGroup_));
        }
        if (b->strings != NULL) lnv_free(alloc, b->strings, b->str_cap, 1u);
        lnv_free(alloc, b, sizeof(LnvStoryboardBuilder), ANIM_ALIGNOF(LnvStoryboardBuilder));
        return LNV_ERR_OUT_OF_MEMORY;
    }
    b->groups = (BuilderGroup_ *)gp;
    b->strings[0] = '\0';
    b->str_len = 1u;

    b->groups[0].parent_group = UINT32_MAX;
    b->groups[0].depth = 0u;
    b->groups[0].kind = cfg.root_kind;
    b->groups[0].offset_ns = 0;
    b->groups[0].min_duration_ns = cfg.root_min_duration_ns;
    b->groups[0].repeat_count = cfg.root_repeat_count;
    b->groups[0].direction = cfg.root_direction;
    b->groups[0].fill_mode = cfg.root_fill_mode;
    b->groups[0].speed = cfg.root_speed;
    b->groups[0].first_child = UINT32_MAX;
    b->groups[0].last_child = UINT32_MAX;
    b->groups[0].child_group_count = 0u;
    b->groups[0].marker_count = 0u;
    b->group_count = 1u;

    lnv_context_object_created(ctx);
    *out_builder = b;
    return LNV_OK;
}

void lnv_storyboard_builder_destroy(LnvStoryboardBuilder *builder)
{
    if (builder == NULL) return;
    if (builder->groups != NULL) {
        lnv_free(builder->alloc, builder->groups, (size_t)builder->group_cap * sizeof(BuilderGroup_),
                 ANIM_ALIGNOF(BuilderGroup_));
    }
    if (builder->children != NULL) {
        lnv_free(builder->alloc, builder->children, (size_t)builder->child_cap * sizeof(BuilderChild_),
                 ANIM_ALIGNOF(BuilderChild_));
    }
    if (builder->tracks != NULL) {
        lnv_free(builder->alloc, builder->tracks, (size_t)builder->track_cap * sizeof(BuilderTrack_),
                 ANIM_ALIGNOF(BuilderTrack_));
    }
    if (builder->markers != NULL) {
        lnv_free(builder->alloc, builder->markers, (size_t)builder->marker_cap * sizeof(BuilderMarker_),
                 ANIM_ALIGNOF(BuilderMarker_));
    }
    if (builder->keyframes != NULL) {
        lnv_free(builder->alloc, builder->keyframes, (size_t)builder->kf_cap * sizeof(LnvKeyframe),
                 ANIM_ALIGNOF(LnvKeyframe));
    }
    if (builder->strings != NULL) {
        lnv_free(builder->alloc, builder->strings, builder->str_cap, 1u);
    }
    lnv_context_object_destroyed(builder->ctx);
    lnv_free(builder->alloc, builder, sizeof(LnvStoryboardBuilder), ANIM_ALIGNOF(LnvStoryboardBuilder));
}

LnvResult lnv_storyboard_builder_add_group(LnvStoryboardBuilder *builder, const LnvTimelineGroupDesc *desc,
                                           uint32_t *out_group_id)
{
    uint32_t new_id, depth;
    float speed;
    void *gp;
    LnvResult res;

    if (out_group_id != NULL) *out_group_id = 0u;
    if (builder == NULL || desc == NULL || out_group_id == NULL) return LNV_ERR_INVALID_ARGUMENT;

    if (!LNV_DESC_HAS(desc, LnvTimelineGroupDesc, flags)) {
        return lnv_context_fail(builder->ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_storyboard_builder_add_group: desc->size too small");
    }
    if (desc->flags != 0u ||
        desc->parent_group >= builder->group_count ||
        desc->kind > LNV_TIMELINE_GROUP_SERIAL ||
        desc->offset_ns < 0 ||
        desc->min_duration_ns < 0 ||
        desc->direction > LNV_ANIM_DIR_ALTERNATE_REVERSE ||
        desc->fill_mode > LNV_ANIM_FILL_BOTH ||
        !isfinite(desc->speed) || desc->speed < 0.0f) {
        return lnv_context_fail(builder->ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_storyboard_builder_add_group: invalid group descriptor");
    }

    depth = builder->groups[desc->parent_group].depth + 1u;
    if (depth > LNV_TIMELINE_MAX_DEPTH) {
        return lnv_context_fail(builder->ctx, LNV_ERR_LIMIT_EXCEEDED,
                                "lnv_storyboard_builder_add_group: exceeds LNV_TIMELINE_MAX_DEPTH");
    }
    if (builder->group_count >= LNV_TIMELINE_MAX_GROUPS) {
        return lnv_context_fail(builder->ctx, LNV_ERR_LIMIT_EXCEEDED,
                                "lnv_storyboard_builder_add_group: exceeds LNV_TIMELINE_MAX_GROUPS");
    }

    speed = (desc->speed == 0.0f) ? 1.0f : desc->speed;

    gp = builder->groups;
    if (!sb_grow_array_(builder->alloc, &gp, &builder->group_cap, builder->group_count + 1u,
                        sizeof(BuilderGroup_), ANIM_ALIGNOF(BuilderGroup_))) {
        return LNV_ERR_OUT_OF_MEMORY;
    }
    builder->groups = (BuilderGroup_ *)gp;

    new_id = builder->group_count;
    res = sb_append_child_(builder, desc->parent_group, true, new_id);
    if (res != LNV_OK) return res;

    builder->groups[new_id].parent_group = desc->parent_group;
    builder->groups[new_id].depth = depth;
    builder->groups[new_id].kind = desc->kind;
    builder->groups[new_id].offset_ns = desc->offset_ns;
    builder->groups[new_id].min_duration_ns = desc->min_duration_ns;
    builder->groups[new_id].repeat_count = desc->repeat_count;
    builder->groups[new_id].direction = desc->direction;
    builder->groups[new_id].fill_mode = desc->fill_mode;
    builder->groups[new_id].speed = speed;
    builder->groups[new_id].first_child = UINT32_MAX;
    builder->groups[new_id].last_child = UINT32_MAX;
    builder->groups[new_id].child_group_count = 0u;
    builder->groups[new_id].marker_count = 0u;
    builder->groups[desc->parent_group].child_group_count++;
    builder->group_count++;

    *out_group_id = new_id;
    return LNV_OK;
}

LnvResult lnv_storyboard_builder_add_track(LnvStoryboardBuilder *builder, const LnvTimelineTrackDesc *desc,
                                           uint32_t *out_track_index)
{
    bool has_kf;
    float speed;
    uint32_t new_idx;
    uint32_t kf_off = 0u;
    void *tp;
    LnvResult res;

    if (out_track_index != NULL) *out_track_index = 0u;
    if (builder == NULL || desc == NULL) return LNV_ERR_INVALID_ARGUMENT;

    if (!LNV_DESC_HAS(desc, LnvTimelineTrackDesc, flags)) {
        return lnv_context_fail(builder->ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_storyboard_builder_add_track: desc->size too small");
    }
    if (desc->flags != 0u ||
        desc->parent_group >= builder->group_count ||
        desc->color_space > LNV_ANIM_COLOR_LINEAR_SRGB ||
        desc->offset_ns < 0 ||
        desc->duration_ns < 0 ||
        desc->direction > LNV_ANIM_DIR_ALTERNATE_REVERSE ||
        desc->fill_mode > LNV_ANIM_FILL_BOTH ||
        !isfinite(desc->speed) || desc->speed < 0.0f) {
        return lnv_context_fail(builder->ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_storyboard_builder_add_track: invalid track descriptor");
    }

    if (builder->track_count >= LNV_TIMELINE_MAX_TRACKS) {
        return lnv_context_fail(builder->ctx, LNV_ERR_LIMIT_EXCEEDED,
                                "lnv_storyboard_builder_add_track: exceeds LNV_TIMELINE_MAX_TRACKS");
    }

    has_kf = (desc->keyframes != NULL || desc->keyframe_count != 0u);
    if (has_kf) {
        LnvAnimTrack tr;
        tr.keyframes = desc->keyframes;
        tr.keyframe_count = desc->keyframe_count;
        tr.color_space = desc->color_space;
        res = lnv_anim_track_validate(&tr);
        if (res != LNV_OK) return res;
        if (desc->keyframe_count > LNV_TIMELINE_MAX_TOTAL_KEYFRAMES - builder->kf_count) {
            return lnv_context_fail(builder->ctx, LNV_ERR_LIMIT_EXCEEDED,
                                    "lnv_storyboard_builder_add_track: exceeds LNV_TIMELINE_MAX_TOTAL_KEYFRAMES");
        }
    } else {
        if (desc->from.type != desc->to.type ||
            !lnv_anim_value_is_valid_(&desc->from) ||
            !lnv_anim_value_is_valid_(&desc->to)) {
            return lnv_context_fail(builder->ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_storyboard_builder_add_track: invalid or mismatched from/to values");
        }
        if (lnv_ease_validate(&desc->easing) != LNV_OK) {
            return lnv_context_fail(builder->ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_storyboard_builder_add_track: invalid easing");
        }
    }

    speed = (desc->speed == 0.0f) ? 1.0f : desc->speed;

    tp = builder->tracks;
    if (!sb_grow_array_(builder->alloc, &tp, &builder->track_cap, builder->track_count + 1u,
                        sizeof(BuilderTrack_), ANIM_ALIGNOF(BuilderTrack_))) {
        return LNV_ERR_OUT_OF_MEMORY;
    }
    builder->tracks = (BuilderTrack_ *)tp;

    if (has_kf) {
        void *kp = builder->keyframes;
        if (!sb_grow_array_(builder->alloc, &kp, &builder->kf_cap, builder->kf_count + desc->keyframe_count,
                            sizeof(LnvKeyframe), ANIM_ALIGNOF(LnvKeyframe))) {
            return LNV_ERR_OUT_OF_MEMORY;
        }
        builder->keyframes = (LnvKeyframe *)kp;
    }

    new_idx = builder->track_count;
    res = sb_append_child_(builder, desc->parent_group, false, new_idx);
    if (res != LNV_OK) return res;

    if (has_kf) {
        kf_off = builder->kf_count;
        memcpy(&builder->keyframes[kf_off], desc->keyframes,
               (size_t)desc->keyframe_count * sizeof(LnvKeyframe));
        builder->kf_count += desc->keyframe_count;
    }

    {
        BuilderTrack_ *t = &builder->tracks[new_idx];
        t->parent_group = desc->parent_group;
        t->target_slot = desc->target_slot;
        t->prop_id = desc->prop_id;
        t->from = has_kf ? desc->keyframes[0].value : desc->from;
        t->to = has_kf ? desc->keyframes[desc->keyframe_count - 1u].value : desc->to;
        t->kf_offset = kf_off;
        t->kf_count = has_kf ? desc->keyframe_count : 0u;
        t->color_space = desc->color_space;
        t->offset_ns = desc->offset_ns;
        t->duration_ns = desc->duration_ns;
        t->easing = desc->easing;
        t->repeat_count = desc->repeat_count;
        t->direction = desc->direction;
        t->fill_mode = desc->fill_mode;
        t->speed = speed;
    }
    builder->track_count++;

    if (out_track_index != NULL) *out_track_index = new_idx;
    return LNV_OK;
}

LnvResult lnv_storyboard_builder_add_marker(LnvStoryboardBuilder *builder, const LnvTimelineMarkerDesc *desc,
                                            uint32_t *out_marker_index)
{
    uint32_t new_idx;
    uint32_t name_off = 0u;
    size_t name_len = 0u;
    void *mp;

    if (out_marker_index != NULL) *out_marker_index = 0u;
    if (builder == NULL || desc == NULL) return LNV_ERR_INVALID_ARGUMENT;

    if (!LNV_DESC_HAS(desc, LnvTimelineMarkerDesc, payload)) {
        return lnv_context_fail(builder->ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_storyboard_builder_add_marker: desc->size too small");
    }
    if (desc->parent_group >= builder->group_count || desc->time_ns < 0) {
        return lnv_context_fail(builder->ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_storyboard_builder_add_marker: invalid parent_group or negative time");
    }
    if (builder->marker_count >= LNV_TIMELINE_MAX_MARKERS) {
        return lnv_context_fail(builder->ctx, LNV_ERR_LIMIT_EXCEEDED,
                                "lnv_storyboard_builder_add_marker: exceeds LNV_TIMELINE_MAX_MARKERS");
    }
    if (desc->name != NULL) {
        name_len = strlen(desc->name);
        if (name_len > LNV_TIMELINE_MAX_MARKER_NAME_LEN) {
            return lnv_context_fail(builder->ctx, LNV_ERR_LIMIT_EXCEEDED,
                                    "lnv_storyboard_builder_add_marker: name exceeds LNV_TIMELINE_MAX_MARKER_NAME_LEN");
        }
        if (!lnv_utf8_validate(desc->name, name_len, NULL)) {
            return lnv_context_fail(builder->ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_storyboard_builder_add_marker: name is not valid UTF-8");
        }
    }

    mp = builder->markers;
    if (!sb_grow_array_(builder->alloc, &mp, &builder->marker_cap, builder->marker_count + 1u,
                        sizeof(BuilderMarker_), ANIM_ALIGNOF(BuilderMarker_))) {
        return LNV_ERR_OUT_OF_MEMORY;
    }
    builder->markers = (BuilderMarker_ *)mp;

    if (desc->name != NULL && name_len > 0u) {
        if (!sb_grow_strings_(builder, name_len + 1u)) {
            return LNV_ERR_OUT_OF_MEMORY;
        }
        name_off = (uint32_t)builder->str_len;
        memcpy(&builder->strings[name_off], desc->name, name_len);
        builder->strings[name_off + name_len] = '\0';
        builder->str_len += name_len + 1u;
    }

    new_idx = builder->marker_count++;
    builder->markers[new_idx].parent_group = desc->parent_group;
    builder->markers[new_idx].time_ns = desc->time_ns;
    builder->markers[new_idx].marker_id = desc->marker_id;
    builder->markers[new_idx].name_offset = name_off;
    builder->markers[new_idx].payload = desc->payload;
    builder->groups[desc->parent_group].marker_count++;

    if (out_marker_index != NULL) *out_marker_index = new_idx;
    return LNV_OK;
}

/* ---- Build & Schedule Compilation ----------------------------------------------------------- */

static void sb_free_internal_(LnvStoryboard *sb)
{
    const LnvAllocator *alloc = sb->alloc;
    if (sb->groups != NULL) {
        lnv_free(alloc, sb->groups, (size_t)sb->group_count * sizeof(SbGroup_), ANIM_ALIGNOF(SbGroup_));
    }
    if (sb->tracks != NULL) {
        lnv_free(alloc, sb->tracks, (size_t)sb->track_count * sizeof(SbTrack_), ANIM_ALIGNOF(SbTrack_));
    }
    if (sb->markers != NULL) {
        lnv_free(alloc, sb->markers, (size_t)sb->marker_count * sizeof(SbMarker_), ANIM_ALIGNOF(SbMarker_));
    }
    if (sb->group_children != NULL) {
        lnv_free(alloc, sb->group_children, (size_t)sb->group_children_count * sizeof(uint32_t),
                 ANIM_ALIGNOF(uint32_t));
    }
    if (sb->group_markers != NULL) {
        lnv_free(alloc, sb->group_markers, (size_t)sb->group_markers_count * sizeof(uint32_t),
                 ANIM_ALIGNOF(uint32_t));
    }
    if (sb->keyframes != NULL) {
        lnv_free(alloc, sb->keyframes, (size_t)sb->total_keyframes * sizeof(LnvKeyframe),
                 ANIM_ALIGNOF(LnvKeyframe));
    }
    if (sb->strings != NULL) {
        lnv_free(alloc, sb->strings, sb->strings_bytes, 1u);
    }
    lnv_free(alloc, sb, sizeof(LnvStoryboard), ANIM_ALIGNOF(LnvStoryboard));
}

static LnvResult sb_compute_node_durations_(LnvContext *ctx, int64_t iter_dur_ns, float speed,
                                            uint32_t repeat_count, LnvAnimDirection dir,
                                            int64_t *out_parent_iter, int64_t *out_total)
{
    int64_t d_parent;

    if (iter_dur_ns == LNV_TIMELINE_DURATION_INFINITE) {
        if (repeat_count != 0u || dir != LNV_ANIM_DIR_NORMAL) {
            return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_storyboard_builder_build: infinite group cannot repeat or reverse");
        }
        *out_parent_iter = LNV_TIMELINE_DURATION_INFINITE;
        *out_total = LNV_TIMELINE_DURATION_INFINITE;
        return LNV_OK;
    }

    if (iter_dur_ns > SB_MAX_FINITE_NS) {
        return lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED,
                                "lnv_storyboard_builder_build: duration exceeds safe int64 limit");
    }

    if (repeat_count == LNV_ANIM_REPEAT_INFINITE && iter_dur_ns <= 0) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_storyboard_builder_build: infinite repeat on 0-duration node is invalid");
    }

    if (speed == 1.0f) {
        d_parent = iter_dur_ns;
    } else {
        double dp = (double)iter_dur_ns / (double)speed;
        if (!isfinite(dp) || dp < 0.0 || dp > (double)SB_MAX_FINITE_NS) {
            return lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED,
                                    "lnv_storyboard_builder_build: speed-scaled duration overflow");
        }
        d_parent = (int64_t)llround(dp);
        if (d_parent < 0 || d_parent > SB_MAX_FINITE_NS) {
            return lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED,
                                    "lnv_storyboard_builder_build: speed-scaled duration overflow");
        }
    }

    *out_parent_iter = d_parent;
    if (repeat_count == LNV_ANIM_REPEAT_INFINITE) {
        *out_total = LNV_TIMELINE_DURATION_INFINITE;
        return LNV_OK;
    }

    {
        uint64_t iters = (uint64_t)repeat_count + 1u;
        if (d_parent > 0 && (uint64_t)d_parent > (uint64_t)SB_MAX_FINITE_NS / iters) {
            return lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED,
                                    "lnv_storyboard_builder_build: repeated total duration overflow");
        }
        *out_total = (int64_t)((uint64_t)d_parent * iters);
    }
    return LNV_OK;
}

static bool sb_safe_add_ns_(int64_t a, int64_t b, int64_t *out)
{
    if (a < 0 || b < 0 || a > SB_MAX_FINITE_NS || b > SB_MAX_FINITE_NS - a) return false;
    *out = a + b;
    return true;
}

static uint64_t sb_sat_mul_u64_(uint64_t a, uint64_t b)
{
    if (a == 0u || b == 0u) return 0u;
    if (a > UINT64_MAX / b) return UINT64_MAX;
    return a * b;
}

static uint64_t sb_sat_add_u64_(uint64_t a, uint64_t b)
{
    if (a > UINT64_MAX - b) return UINT64_MAX;
    return a + b;
}

LnvResult lnv_storyboard_builder_build(LnvStoryboardBuilder *builder, LnvStoryboard **out_storyboard)
{
    const LnvAllocator *alloc;
    LnvStoryboard *sb;
    uint32_t i;
    LnvResult res = LNV_OK;

    if (out_storyboard != NULL) *out_storyboard = NULL;
    if (builder == NULL || out_storyboard == NULL) return LNV_ERR_INVALID_ARGUMENT;

    alloc = builder->alloc;
    sb = (LnvStoryboard *)lnv_alloc(alloc, sizeof(LnvStoryboard), ANIM_ALIGNOF(LnvStoryboard));
    if (sb == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(sb, 0, sizeof(*sb));
    sb->ctx = builder->ctx;
    sb->alloc = alloc;
    lnv_atomic_store_u32(&sb->refcount, 1u, LNV_ORDER_RELAXED);

    sb->group_count = builder->group_count;
    sb->track_count = builder->track_count;
    sb->marker_count = builder->marker_count;
    sb->total_keyframes = builder->kf_count;
    sb->strings_bytes = builder->str_len;
    sb->group_children_count = (builder->group_count > 1u) ? (builder->group_count - 1u) : 0u;
    sb->group_markers_count = builder->marker_count;

    sb->groups = (SbGroup_ *)lnv_alloc(alloc, (size_t)sb->group_count * sizeof(SbGroup_),
                                       ANIM_ALIGNOF(SbGroup_));
    if (sb->groups == NULL) { sb_free_internal_(sb); return LNV_ERR_OUT_OF_MEMORY; }
    memset(sb->groups, 0, (size_t)sb->group_count * sizeof(SbGroup_));

    if (sb->track_count > 0u) {
        sb->tracks = (SbTrack_ *)lnv_alloc(alloc, (size_t)sb->track_count * sizeof(SbTrack_),
                                           ANIM_ALIGNOF(SbTrack_));
        if (sb->tracks == NULL) { sb_free_internal_(sb); return LNV_ERR_OUT_OF_MEMORY; }
        memset(sb->tracks, 0, (size_t)sb->track_count * sizeof(SbTrack_));
    }
    if (sb->marker_count > 0u) {
        sb->markers = (SbMarker_ *)lnv_alloc(alloc, (size_t)sb->marker_count * sizeof(SbMarker_),
                                             ANIM_ALIGNOF(SbMarker_));
        if (sb->markers == NULL) { sb_free_internal_(sb); return LNV_ERR_OUT_OF_MEMORY; }
        memset(sb->markers, 0, (size_t)sb->marker_count * sizeof(SbMarker_));
    }
    if (sb->group_children_count > 0u) {
        sb->group_children = (uint32_t *)lnv_alloc(
            alloc, (size_t)sb->group_children_count * sizeof(uint32_t), ANIM_ALIGNOF(uint32_t));
        if (sb->group_children == NULL) { sb_free_internal_(sb); return LNV_ERR_OUT_OF_MEMORY; }
    }
    if (sb->group_markers_count > 0u) {
        sb->group_markers = (uint32_t *)lnv_alloc(
            alloc, (size_t)sb->group_markers_count * sizeof(uint32_t), ANIM_ALIGNOF(uint32_t));
        if (sb->group_markers == NULL) { sb_free_internal_(sb); return LNV_ERR_OUT_OF_MEMORY; }
    }
    if (sb->total_keyframes > 0u) {
        sb->keyframes = (LnvKeyframe *)lnv_alloc(
            alloc, (size_t)sb->total_keyframes * sizeof(LnvKeyframe), ANIM_ALIGNOF(LnvKeyframe));
        if (sb->keyframes == NULL) { sb_free_internal_(sb); return LNV_ERR_OUT_OF_MEMORY; }
        memcpy(sb->keyframes, builder->keyframes, (size_t)sb->total_keyframes * sizeof(LnvKeyframe));
    }
    sb->strings = (char *)lnv_alloc(alloc, sb->strings_bytes, 1u);
    if (sb->strings == NULL) { sb_free_internal_(sb); return LNV_ERR_OUT_OF_MEMORY; }
    memcpy(sb->strings, builder->strings, sb->strings_bytes);

    /* Copy groups & allocate CSR slices for child groups and markers. */
    {
        uint32_t cg_cursor = 0u;
        uint32_t gm_cursor = 0u;
        for (i = 0u; i < sb->group_count; ++i) {
            const BuilderGroup_ *bg = &builder->groups[i];
            SbGroup_ *g = &sb->groups[i];
            g->parent_group = bg->parent_group;
            g->depth = bg->depth;
            g->kind = bg->kind;
            g->offset_ns = bg->offset_ns;
            g->min_duration_ns = bg->min_duration_ns;
            g->repeat_count = bg->repeat_count;
            g->direction = bg->direction;
            g->fill_mode = bg->fill_mode;
            g->speed = bg->speed;
            g->first_child_group = cg_cursor;
            g->child_group_count = 0u; /* filled below */
            cg_cursor += bg->child_group_count;
            g->first_marker = gm_cursor;
            g->marker_count = 0u; /* filled below */
            gm_cursor += bg->marker_count;
        }
        for (i = 1u; i < sb->group_count; ++i) {
            uint32_t p = sb->groups[i].parent_group;
            SbGroup_ *pg = &sb->groups[p];
            sb->group_children[pg->first_child_group + pg->child_group_count] = i;
            pg->child_group_count++;
        }
        for (i = 0u; i < sb->marker_count; ++i) {
            const BuilderMarker_ *bm = &builder->markers[i];
            SbMarker_ *m = &sb->markers[i];
            SbGroup_ *pg = &sb->groups[bm->parent_group];
            m->marker_index = i;
            m->parent_group = bm->parent_group;
            m->time_ns = bm->time_ns;
            m->marker_id = bm->marker_id;
            m->name_offset = bm->name_offset;
            m->payload = bm->payload;
            sb->group_markers[pg->first_marker + pg->marker_count] = i;
            pg->marker_count++;
        }
    }

    /* Copy tracks and compute track durations. */
    for (i = 0u; i < sb->track_count; ++i) {
        const BuilderTrack_ *bt = &builder->tracks[i];
        SbTrack_ *t = &sb->tracks[i];
        t->parent_group = bt->parent_group;
        t->target_slot = bt->target_slot;
        t->prop_id = bt->prop_id;
        t->from = bt->from;
        t->to = bt->to;
        t->kf_offset = bt->kf_offset;
        t->kf_count = bt->kf_count;
        t->color_space = bt->color_space;
        t->offset_ns = bt->offset_ns;
        t->duration_ns = bt->duration_ns;
        t->easing = bt->easing;
        t->repeat_count = bt->repeat_count;
        t->direction = bt->direction;
        t->fill_mode = bt->fill_mode;
        t->speed = bt->speed;

        if (t->offset_ns > SB_MAX_FINITE_NS) {
            res = lnv_context_fail(builder->ctx, LNV_ERR_LIMIT_EXCEEDED,
                                   "lnv_storyboard_builder_build: track offset_ns overflow");
            sb_free_internal_(sb);
            return res;
        }
        res = sb_compute_node_durations_(builder->ctx, t->duration_ns, t->speed, t->repeat_count,
                                         t->direction, &t->parent_iter_duration_ns, &t->total_duration_ns);
        if (res != LNV_OK) {
            sb_free_internal_(sb);
            return res;
        }
    }

    /* Bottom-up schedule calculation (parent_group < child_group_id guarantees reverse index order
     * is topological bottom-up). */
    for (i = sb->group_count; i > 0u; --i) {
        uint32_t gid = i - 1u;
        SbGroup_ *g = &sb->groups[gid];
        const BuilderGroup_ *bg = &builder->groups[gid];
        int64_t cursor = 0;
        int64_t max_end = 0;
        bool has_inf_child = false;
        bool saw_inf_in_serial = false;
        uint32_t cidx;
        uint32_t mi;
        uint64_t sub_markers = g->marker_count;

        if (g->offset_ns > SB_MAX_FINITE_NS || g->min_duration_ns > SB_MAX_FINITE_NS) {
            res = lnv_context_fail(builder->ctx, LNV_ERR_LIMIT_EXCEEDED,
                                   "lnv_storyboard_builder_build: group timing overflow");
            sb_free_internal_(sb);
            return res;
        }

        for (cidx = bg->first_child; cidx != UINT32_MAX; cidx = builder->children[cidx].next_sibling) {
            const BuilderChild_ *ch = &builder->children[cidx];
            int64_t ch_off, ch_tot, start_ns, end_ns;

            if (g->kind == LNV_TIMELINE_GROUP_SERIAL && saw_inf_in_serial) {
                res = lnv_context_fail(builder->ctx, LNV_ERR_INVALID_ARGUMENT,
                                       "lnv_storyboard_builder_build: non-last infinite child in SERIAL group");
                sb_free_internal_(sb);
                return res;
            }

            if (ch->is_group) {
                SbGroup_ *cg = &sb->groups[ch->index];
                ch_off = cg->offset_ns;
                ch_tot = cg->total_duration_ns;
            } else {
                SbTrack_ *ct = &sb->tracks[ch->index];
                ch_off = ct->offset_ns;
                ch_tot = ct->total_duration_ns;
            }

            if (g->kind == LNV_TIMELINE_GROUP_PARALLEL) {
                start_ns = ch_off;
            } else {
                if (!sb_safe_add_ns_(cursor, ch_off, &start_ns)) {
                    res = lnv_context_fail(builder->ctx, LNV_ERR_LIMIT_EXCEEDED,
                                           "lnv_storyboard_builder_build: SERIAL child start overflow");
                    sb_free_internal_(sb);
                    return res;
                }
            }

            if (ch->is_group) {
                sb->groups[ch->index].start_ns = start_ns;
            } else {
                sb->tracks[ch->index].start_ns = start_ns;
            }

            if (ch_tot == LNV_TIMELINE_DURATION_INFINITE) {
                has_inf_child = true;
                if (g->kind == LNV_TIMELINE_GROUP_SERIAL) saw_inf_in_serial = true;
            } else {
                if (!sb_safe_add_ns_(start_ns, ch_tot, &end_ns)) {
                    res = lnv_context_fail(builder->ctx, LNV_ERR_LIMIT_EXCEEDED,
                                           "lnv_storyboard_builder_build: child end_ns overflow");
                    sb_free_internal_(sb);
                    return res;
                }
                if (end_ns > max_end) max_end = end_ns;
                if (g->kind == LNV_TIMELINE_GROUP_SERIAL) cursor = end_ns;
            }

            if (ch->is_group && !has_inf_child) {
                const SbGroup_ *cg = &sb->groups[ch->index];
                uint64_t cg_iters = (uint64_t)cg->repeat_count + 1u;
                sub_markers = sb_sat_add_u64_(sub_markers,
                                              sb_sat_mul_u64_(cg->subtree_markers_per_iter, cg_iters));
            }
        }

        for (mi = 0u; mi < g->marker_count; ++mi) {
            int64_t mt = sb->markers[sb->group_markers[g->first_marker + mi]].time_ns;
            if (mt > SB_MAX_FINITE_NS) {
                res = lnv_context_fail(builder->ctx, LNV_ERR_LIMIT_EXCEEDED,
                                       "lnv_storyboard_builder_build: marker time_ns overflow");
                sb_free_internal_(sb);
                return res;
            }
            if (mt > max_end) max_end = mt;
        }

        if (has_inf_child) {
            g->iter_duration_ns = LNV_TIMELINE_DURATION_INFINITE;
            g->subtree_markers_per_iter = 0u;
        } else {
            g->iter_duration_ns = (g->min_duration_ns > max_end) ? g->min_duration_ns : max_end;
            g->subtree_markers_per_iter = sub_markers;
        }

        res = sb_compute_node_durations_(builder->ctx, g->iter_duration_ns, g->speed, g->repeat_count,
                                         g->direction, &g->parent_iter_duration_ns, &g->total_duration_ns);
        if (res != LNV_OK) {
            sb_free_internal_(sb);
            return res;
        }
    }

    sb->groups[0].start_ns = 0;

    lnv_context_object_created(builder->ctx);
    *out_storyboard = sb;
    return LNV_OK;
}

/* ---- Immutable asset refcount & queries ----------------------------------------------------- */

void lnv_storyboard_retain(LnvStoryboard *sb)
{
    if (sb == NULL) return;
    (void)lnv_atomic_fetch_add_u32(&sb->refcount, 1u, LNV_ORDER_RELAXED);
}

void lnv_storyboard_release(LnvStoryboard *sb)
{
    uint32_t prev;
    if (sb == NULL) return;
    prev = lnv_atomic_fetch_sub_u32(&sb->refcount, 1u, LNV_ORDER_ACQ_REL);
    LNV_ASSERT(prev > 0u);
    if (prev == 1u) {
        LnvContext *ctx = sb->ctx;
        sb_free_internal_(sb);
        lnv_context_object_destroyed(ctx);
    }
}

int64_t lnv_storyboard_duration_ns(const LnvStoryboard *sb)
{
    if (sb == NULL || sb->group_count == 0u) return 0;
    return sb->groups[0].total_duration_ns;
}

int64_t lnv_storyboard_iteration_duration_ns(const LnvStoryboard *sb)
{
    if (sb == NULL || sb->group_count == 0u) return 0;
    return sb->groups[0].iter_duration_ns;
}

uint32_t lnv_storyboard_group_count(const LnvStoryboard *sb)
{
    return sb != NULL ? sb->group_count : 0u;
}

uint32_t lnv_storyboard_track_count(const LnvStoryboard *sb)
{
    return sb != NULL ? sb->track_count : 0u;
}

uint32_t lnv_storyboard_marker_count(const LnvStoryboard *sb)
{
    return sb != NULL ? sb->marker_count : 0u;
}

LnvResult lnv_storyboard_marker_info(const LnvStoryboard *sb, uint32_t marker_index,
                                     LnvTimelineMarkerInfo *out_info)
{
    const SbMarker_ *m;
    if (sb == NULL || out_info == NULL || marker_index >= sb->marker_count) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    m = &sb->markers[marker_index];
    out_info->marker_index = m->marker_index;
    out_info->parent_group = m->parent_group;
    out_info->time_ns = m->time_ns;
    out_info->marker_id = m->marker_id;
    out_info->name = &sb->strings[m->name_offset];
    out_info->payload = m->payload;
    return LNV_OK;
}

/* ---- Hierarchical Time Math & Stateless Sampling (§4) --------------------------------------- */

typedef struct SbTimePoint_ {
    bool is_exact;
    int64_t t_i64;
    double t_f64;
} SbTimePoint_;

/* Map parent time point `tp` through a node (group or track) with parameters
 * `(start_ns, iter_dur_ns, total_dur_ns, repeat_count, direction, fill_mode, speed)`.
 * Returns node phase (`INACTIVE`, `ACTIVE`, `FILL_BACKWARDS`, `FILL_FORWARDS`), and writes
 * mapped local time into `*out_local` (or `out_zero_dur_end` when `iter_dur_ns == 0`). */
static LnvTimelineTrackPhase sb_map_node_time_(SbTimePoint_ tp, int64_t start_ns, int64_t iter_dur_ns,
                                               int64_t total_dur_ns, uint32_t repeat_count,
                                               LnvAnimDirection direction, LnvAnimFillMode fill_mode,
                                               float speed, SbTimePoint_ *out_local,
                                               bool *out_zero_dur_norm_one)
{
    bool before, after;
    *out_zero_dur_norm_one = false;

    if (tp.is_exact) {
        before = (tp.t_i64 < start_ns);
        after = (total_dur_ns != LNV_TIMELINE_DURATION_INFINITE) && (tp.t_i64 - start_ns >= total_dur_ns);
    } else {
        double tau = tp.t_f64 - (double)start_ns;
        before = (tau < 0.0);
        after = (total_dur_ns != LNV_TIMELINE_DURATION_INFINITE) && (tau >= (double)total_dur_ns);
    }

    if (before) {
        if (fill_mode == LNV_ANIM_FILL_BACKWARDS || fill_mode == LNV_ANIM_FILL_BOTH) {
            bool rev0 = lnv_anim_is_reverse_iter_(direction, 0u);
            int64_t b = (rev0 && iter_dur_ns != LNV_TIMELINE_DURATION_INFINITE) ? iter_dur_ns : 0;
            out_local->is_exact = true;
            out_local->t_i64 = b;
            out_local->t_f64 = (double)b;
            *out_zero_dur_norm_one = rev0;
            return LNV_TIMELINE_TRACK_FILL_BACKWARDS;
        }
        return LNV_TIMELINE_TRACK_INACTIVE;
    }

    if (after) {
        if (fill_mode == LNV_ANIM_FILL_FORWARDS || fill_mode == LNV_ANIM_FILL_BOTH) {
            bool rev_last = lnv_anim_is_reverse_iter_(direction, (uint64_t)repeat_count);
            int64_t b = rev_last ? 0 : iter_dur_ns;
            out_local->is_exact = true;
            out_local->t_i64 = b;
            out_local->t_f64 = (double)b;
            *out_zero_dur_norm_one = !rev_last;
            return LNV_TIMELINE_TRACK_FILL_FORWARDS;
        }
        return LNV_TIMELINE_TRACK_INACTIVE;
    }

    /* Inside active window: 0 <= tau < total_dur_ns (therefore iter_dur_ns > 0). */
    if (iter_dur_ns == LNV_TIMELINE_DURATION_INFINITE) {
        if (tp.is_exact && speed == 1.0f) {
            out_local->is_exact = true;
            out_local->t_i64 = tp.t_i64 - start_ns;
            out_local->t_f64 = (double)out_local->t_i64;
        } else {
            double tau = tp.is_exact ? (double)(tp.t_i64 - start_ns) : (tp.t_f64 - (double)start_ns);
            out_local->is_exact = false;
            out_local->t_f64 = tau * (double)speed;
            out_local->t_i64 = (int64_t)out_local->t_f64;
        }
        return LNV_TIMELINE_TRACK_ACTIVE;
    }

    /* Finite positive iter_dur_ns */
    if (tp.is_exact && speed == 1.0f) {
        int64_t tau = tp.t_i64 - start_ns;
        uint64_t iter_raw = (uint64_t)(tau / iter_dur_ns);
        int64_t rem = tau % iter_dur_ns;
        uint64_t iter;
        bool rev;

        if (repeat_count != LNV_ANIM_REPEAT_INFINITE && iter_raw > (uint64_t)repeat_count) {
            iter = (uint64_t)repeat_count;
            rem = iter_dur_ns;
        } else {
            iter = iter_raw;
        }
        rev = lnv_anim_is_reverse_iter_(direction, iter);
        out_local->is_exact = true;
        out_local->t_i64 = rev ? (iter_dur_ns - rem) : rem;
        out_local->t_f64 = (double)out_local->t_i64;
        return LNV_TIMELINE_TRACK_ACTIVE;
    } else {
        double tau = tp.is_exact ? (double)(tp.t_i64 - start_ns) : (tp.t_f64 - (double)start_ns);
        double u = tau * (double)speed;
        double d = (double)iter_dur_ns;
        double iter_f = floor(u / d);
        uint64_t iter_raw = (iter_f < 0.0) ? 0u : (uint64_t)iter_f;
        uint64_t iter;
        double rem;
        bool rev;

        if (repeat_count != LNV_ANIM_REPEAT_INFINITE && iter_raw > (uint64_t)repeat_count) {
            iter = (uint64_t)repeat_count;
            rem = d;
        } else {
            iter = iter_raw;
            rem = u - (double)iter * d;
            if (rem < 0.0) rem = 0.0;
            if (rem > d) rem = d;
        }
        rev = lnv_anim_is_reverse_iter_(direction, iter);
        out_local->is_exact = false;
        out_local->t_f64 = rev ? (d - rem) : rem;
        out_local->t_i64 = (int64_t)out_local->t_f64;
        return LNV_TIMELINE_TRACK_ACTIVE;
    }
}

static LnvAnimValue sb_eval_track_at_norm_(const LnvStoryboard *sb, const SbTrack_ *t, float t_norm)
{
    if (t_norm < 0.0f) t_norm = 0.0f;
    if (t_norm > 1.0f) t_norm = 1.0f;
    if (t->kf_count > 0u) {
        LnvAnimTrack tr;
        LnvAnimValue out = t->from;
        tr.keyframes = &sb->keyframes[t->kf_offset];
        tr.keyframe_count = t->kf_count;
        tr.color_space = t->color_space;
        (void)lnv_anim_track_sample(&tr, t_norm, &out);
        return out;
    }
    {
        float eased = lnv_ease_eval(&t->easing, t_norm);
        return lnv_anim_value_lerp(&t->from, &t->to, eased, t->color_space);
    }
}

void lnv_sb_eval_track_(const LnvStoryboard *sb, uint32_t track_index, int64_t root_time_ns,
                        LnvTimelineTrackPhase *out_phase, LnvAnimValue *out_value)
{
    const SbTrack_ *t = &sb->tracks[track_index];
    uint32_t chain[LNV_TIMELINE_MAX_DEPTH + 1u];
    uint32_t chain_len = 0u;
    uint32_t cur_g = t->parent_group;
    SbTimePoint_ tp;
    LnvTimelineTrackPhase outer_fill = LNV_TIMELINE_TRACK_ACTIVE;
    LnvTimelineTrackPhase tr_phase;
    SbTimePoint_ tr_local;
    bool dummy_zero = false, tr_zero_one = false;
    uint32_t k;

    /* Collect ancestor chain bottom-up into stack array (depth <= 16). */
    while (cur_g != UINT32_MAX && chain_len <= LNV_TIMELINE_MAX_DEPTH) {
        chain[chain_len++] = cur_g;
        cur_g = sb->groups[cur_g].parent_group;
    }

    tp.is_exact = true;
    tp.t_i64 = root_time_ns;
    tp.t_f64 = (double)root_time_ns;

    /* Evaluate top-down from root (chain[chain_len - 1]) down to track's parent group (chain[0]). */
    for (k = chain_len; k > 0u; --k) {
        const SbGroup_ *g = &sb->groups[chain[k - 1u]];
        SbTimePoint_ next_tp;
        LnvTimelineTrackPhase gp = sb_map_node_time_(tp, g->start_ns, g->iter_duration_ns,
                                                     g->total_duration_ns, g->repeat_count, g->direction,
                                                     g->fill_mode, g->speed, &next_tp, &dummy_zero);
        if (gp == LNV_TIMELINE_TRACK_INACTIVE) {
            *out_phase = LNV_TIMELINE_TRACK_INACTIVE;
            memset(out_value, 0, sizeof(*out_value));
            return;
        }
        if (gp != LNV_TIMELINE_TRACK_ACTIVE && outer_fill == LNV_TIMELINE_TRACK_ACTIVE) {
            outer_fill = gp;
        }
        tp = next_tp;
    }

    /* Evaluate track itself. */
    tr_phase = sb_map_node_time_(tp, t->start_ns, t->duration_ns, t->total_duration_ns, t->repeat_count,
                                 t->direction, t->fill_mode, t->speed, &tr_local, &tr_zero_one);
    if (tr_phase == LNV_TIMELINE_TRACK_INACTIVE) {
        *out_phase = LNV_TIMELINE_TRACK_INACTIVE;
        memset(out_value, 0, sizeof(*out_value));
        return;
    }

    *out_phase = (outer_fill != LNV_TIMELINE_TRACK_ACTIVE) ? outer_fill : tr_phase;
    {
        float t_norm;
        if (t->duration_ns <= 0) {
            t_norm = tr_zero_one ? 1.0f : 0.0f;
        } else if (tr_local.is_exact) {
            t_norm = (float)((double)tr_local.t_i64 / (double)t->duration_ns);
        } else {
            t_norm = (float)(tr_local.t_f64 / (double)t->duration_ns);
        }
        *out_value = sb_eval_track_at_norm_(sb, t, t_norm);
    }
}

LnvResult lnv_storyboard_sample_track(const LnvStoryboard *sb, uint32_t track_index, int64_t time_ns,
                                      LnvTimelineTrackPhase *out_phase, LnvAnimValue *out_value)
{
    if (sb == NULL || out_phase == NULL || out_value == NULL ||
        track_index >= sb->track_count || time_ns < 0) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    lnv_sb_eval_track_(sb, track_index, time_ns, out_phase, out_value);
    return LNV_OK;
}

/* ---- Marker Collection, Cycle Coalescing & Newest-256 Min-Heap (§6.2) ----------------------- */

static int sb_marker_cmp_(const LnvTimelineMarkerEvent *a, const LnvTimelineMarkerEvent *b)
{
    if (a->occurrence_time_ns < b->occurrence_time_ns) return -1;
    if (a->occurrence_time_ns > b->occurrence_time_ns) return 1;
    if (a->marker_index < b->marker_index) return -1;
    if (a->marker_index > b->marker_index) return 1;
    if (a->iteration < b->iteration) return -1;
    if (a->iteration > b->iteration) return 1;
    return 0;
}

static void sb_heap_sift_up_(LnvTimelineMarkerEvent *h, uint32_t idx)
{
    while (idx > 0u) {
        uint32_t p = (idx - 1u) / 2u;
        if (sb_marker_cmp_(&h[idx], &h[p]) < 0) {
            LnvTimelineMarkerEvent tmp = h[idx];
            h[idx] = h[p];
            h[p] = tmp;
            idx = p;
        } else {
            break;
        }
    }
}

static void sb_heap_sift_down_(LnvTimelineMarkerEvent *h, uint32_t n, uint32_t idx)
{
    for (;;) {
        uint32_t l = idx * 2u + 1u;
        uint32_t r = l + 1u;
        uint32_t best = idx;
        if (l < n && sb_marker_cmp_(&h[l], &h[best]) < 0) best = l;
        if (r < n && sb_marker_cmp_(&h[r], &h[best]) < 0) best = r;
        if (best == idx) break;
        {
            LnvTimelineMarkerEvent tmp = h[idx];
            h[idx] = h[best];
            h[best] = tmp;
            idx = best;
        }
    }
}

static void sb_collector_push_(SbMarkerCollector_ *c, const LnvTimelineMarkerEvent *ev)
{
    if (c->count < LNV_TIMELINE_MAX_MARKERS_PER_STEP) {
        c->events[c->count] = *ev;
        sb_heap_sift_up_(c->events, c->count);
        c->count++;
        return;
    }
    /* Min-heap root is the oldest of the 256 kept events. Keep the newest 256. */
    c->any_truncated = true;
    c->dropped_total = sb_sat_add_u64_(c->dropped_total, 1u);
    if (sb_marker_cmp_(ev, &c->events[0]) > 0) {
        c->events[0] = *ev;
        sb_heap_sift_down_(c->events, c->count, 0u);
    }
}

static void sb_collector_sort_ascending_(SbMarkerCollector_ *c)
{
    /* Insertion sort on <= 256 entries: strictly in-place, deterministic, zero allocations. */
    uint32_t i;
    for (i = 1u; i < c->count; ++i) {
        LnvTimelineMarkerEvent key = c->events[i];
        uint32_t j = i;
        while (j > 0u && sb_marker_cmp_(&c->events[j - 1u], &key) > 0) {
            c->events[j] = c->events[j - 1u];
            j--;
        }
        c->events[j] = key;
    }
}

typedef struct SbAffineMap_ {
    bool is_exact;
    int64_t root_at_0_i64;
    int64_t sign_i64; /* +1 or -1 */
    double root_at_0_f64;
    double droot_dp;  /* positive = forward in root time, negative = reversed in root time */
} SbAffineMap_;

typedef struct SbMarkerVisitCtx_ {
    const LnvStoryboard *sb;
    LnvTimeline tl_handle;
    int64_t r_start;
    int64_t r_end;
    bool inclusive_start;
    SbMarkerCollector_ *col;
    bool count_only;
    uint64_t counted;
} SbMarkerVisitCtx_;

static bool sb_occ_in_window_(const SbMarkerVisitCtx_ *vc, int64_t occ)
{
    if (vc->inclusive_start) return occ >= vc->r_start && occ <= vc->r_end;
    return occ > vc->r_start && occ <= vc->r_end;
}

static int64_t sb_affine_eval_(const SbAffineMap_ *m, int64_t t_local)
{
    if (m->is_exact) {
        return m->root_at_0_i64 + m->sign_i64 * t_local;
    }
    return (int64_t)llround(m->root_at_0_f64 + m->droot_dp * (double)t_local);
}

static void sb_visit_group_markers_(SbMarkerVisitCtx_ *vc, uint32_t gid, SbAffineMap_ parent_map,
                                    double p_lo, double p_hi, bool exact_p, int64_t p_lo_i64,
                                    int64_t p_hi_i64, bool inherited_coalesced);

/* Emit or count a single iteration `iter` of group `g` (finite D_iter > 0), intersecting
 * local cumulative range `[u_lo, u_hi]` with `[iter * D, (iter + 1) * D]`. */
static void sb_visit_group_single_iter_(SbMarkerVisitCtx_ *vc, uint32_t gid, const SbAffineMap_ *parent_map,
                                        uint64_t iter, double u_lo, double u_hi, bool exact_u,
                                        int64_t u_lo_i64, int64_t u_hi_i64, bool coalesced)
{
    const LnvStoryboard *sb = vc->sb;
    const SbGroup_ *g = &sb->groups[gid];
    int64_t D = g->iter_duration_ns;
    double d_f = (double)D;
    double base_u = (double)iter * d_f;
    double seg_lo = (u_lo > base_u) ? (u_lo - base_u) : 0.0;
    double seg_hi = (u_hi < base_u + d_f) ? (u_hi - base_u) : d_f;
    bool rev = lnv_anim_is_reverse_iter_(g->direction, iter);
    double local_lo, local_hi;
    bool exact_local = false;
    int64_t local_lo_i64 = 0, local_hi_i64 = 0;
    SbAffineMap_ iter_map;
    uint32_t mi, ci;

    if (seg_hi < seg_lo) return;

    if (exact_u && g->speed == 1.0f && parent_map->is_exact && iter <= (uint64_t)(SB_MAX_FINITE_NS / D)) {
        int64_t base_i64 = (int64_t)iter * D;
        int64_t slo = (u_lo_i64 > base_i64) ? (u_lo_i64 - base_i64) : 0;
        int64_t shi = (u_hi_i64 < base_i64 + D) ? (u_hi_i64 - base_i64) : D;
        if (shi < slo) return;
        exact_local = true;
        if (!rev) {
            local_lo_i64 = slo;
            local_hi_i64 = shi;
            iter_map.is_exact = true;
            iter_map.sign_i64 = parent_map->sign_i64;
            iter_map.root_at_0_i64 =
                parent_map->root_at_0_i64 + parent_map->sign_i64 * (g->start_ns + base_i64);
        } else {
            local_lo_i64 = D - shi;
            local_hi_i64 = D - slo;
            iter_map.is_exact = true;
            iter_map.sign_i64 = -parent_map->sign_i64;
            iter_map.root_at_0_i64 =
                parent_map->root_at_0_i64 + parent_map->sign_i64 * (g->start_ns + base_i64 + D);
        }
        iter_map.root_at_0_f64 = (double)iter_map.root_at_0_i64;
        iter_map.droot_dp = (double)iter_map.sign_i64;
        local_lo = (double)local_lo_i64;
        local_hi = (double)local_hi_i64;
    } else {
        double inv_spd = 1.0 / (double)g->speed;
        double root_at_iter_start =
            parent_map->root_at_0_f64 + parent_map->droot_dp * ((double)g->start_ns + base_u * inv_spd);
        double droot_du = parent_map->droot_dp * inv_spd;
        iter_map.is_exact = false;
        iter_map.root_at_0_i64 = 0;
        iter_map.sign_i64 = (droot_du < 0.0) ? -1 : 1;
        if (!rev) {
            local_lo = seg_lo;
            local_hi = seg_hi;
            iter_map.root_at_0_f64 = root_at_iter_start;
            iter_map.droot_dp = droot_du;
        } else {
            local_lo = d_f - seg_hi;
            local_hi = d_f - seg_lo;
            iter_map.root_at_0_f64 = root_at_iter_start + droot_du * d_f;
            iter_map.droot_dp = -droot_du;
        }
    }

    /* Direct markers on group `gid`. */
    for (mi = 0u; mi < g->marker_count; ++mi) {
        const SbMarker_ *m = &sb->markers[sb->group_markers[g->first_marker + mi]];
        int64_t occ;
        if (exact_local) {
            if (m->time_ns < local_lo_i64 || m->time_ns > local_hi_i64) continue;
        } else {
            if ((double)m->time_ns < local_lo - 1.0 || (double)m->time_ns > local_hi + 1.0) continue;
        }
        occ = sb_affine_eval_(&iter_map, m->time_ns);
        if (!sb_occ_in_window_(vc, occ)) continue;

        if (vc->count_only) {
            vc->counted = sb_sat_add_u64_(vc->counted, 1u);
        } else {
            LnvTimelineMarkerEvent ev;
            ev.timeline = vc->tl_handle;
            ev.marker_index = m->marker_index;
            ev.parent_group = gid;
            ev.marker_id = m->marker_id;
            ev.name = &sb->strings[m->name_offset];
            ev.payload = m->payload;
            ev.occurrence_time_ns = occ;
            ev.iteration = (iter > UINT32_MAX) ? UINT32_MAX : (uint32_t)iter;
            ev.flags = 0u;
            if (iter_map.droot_dp < 0.0) ev.flags |= LNV_TIMELINE_MARKER_REVERSE;
            if (coalesced) ev.flags |= LNV_TIMELINE_MARKER_COALESCED;
            ev.dropped_count = 0u;
            sb_collector_push_(vc->col, &ev);
        }
    }

    /* Child groups inside `gid`. */
    for (ci = 0u; ci < g->child_group_count; ++ci) {
        uint32_t cgid = sb->group_children[g->first_child_group + ci];
        sb_visit_group_markers_(vc, cgid, iter_map, local_lo, local_hi, exact_local, local_lo_i64,
                                local_hi_i64, coalesced);
    }
}

static uint64_t sb_count_single_iter_(const SbMarkerVisitCtx_ *vc, uint32_t gid,
                                      const SbAffineMap_ *parent_map, uint64_t iter, double u_lo,
                                      double u_hi, bool exact_u, int64_t u_lo_i64, int64_t u_hi_i64)
{
    SbMarkerVisitCtx_ tmp = *vc;
    tmp.count_only = true;
    tmp.counted = 0u;
    sb_visit_group_single_iter_(&tmp, gid, parent_map, iter, u_lo, u_hi, exact_u, u_lo_i64, u_hi_i64,
                                false);
    return tmp.counted;
}

static void sb_visit_group_markers_(SbMarkerVisitCtx_ *vc, uint32_t gid, SbAffineMap_ parent_map,
                                    double p_lo, double p_hi, bool exact_p, int64_t p_lo_i64,
                                    int64_t p_hi_i64, bool inherited_coalesced)
{
    const LnvStoryboard *sb = vc->sb;
    const SbGroup_ *g = &sb->groups[gid];
    double s_f = (double)g->start_ns;
    double tau_lo, tau_hi;
    bool exact_u = false;
    int64_t u_lo_i64 = 0, u_hi_i64 = 0;
    double u_lo, u_hi;

    /* Fast reject if group window does not overlap [p_lo, p_hi]. */
    if (exact_p) {
        int64_t t_lo, t_hi;
        if (p_hi_i64 < g->start_ns) return;
        if (g->total_duration_ns != LNV_TIMELINE_DURATION_INFINITE &&
            p_lo_i64 > g->start_ns + g->total_duration_ns) {
            return;
        }
        t_lo = (p_lo_i64 > g->start_ns) ? (p_lo_i64 - g->start_ns) : 0;
        t_hi = p_hi_i64 - g->start_ns;
        if (g->total_duration_ns != LNV_TIMELINE_DURATION_INFINITE && t_hi > g->total_duration_ns) {
            t_hi = g->total_duration_ns;
        }
        if (t_hi < t_lo) return;
        tau_lo = (double)t_lo;
        tau_hi = (double)t_hi;
        if (g->speed == 1.0f && parent_map.is_exact) {
            exact_u = true;
            u_lo_i64 = t_lo;
            u_hi_i64 = t_hi;
            u_lo = tau_lo;
            u_hi = tau_hi;
        } else {
            u_lo = tau_lo * (double)g->speed;
            u_hi = tau_hi * (double)g->speed;
        }
    } else {
        if (p_hi < s_f - 1.0) return;
        if (g->total_duration_ns != LNV_TIMELINE_DURATION_INFINITE &&
            p_lo > s_f + (double)g->total_duration_ns + 1.0) {
            return;
        }
        tau_lo = (p_lo > s_f) ? (p_lo - s_f) : 0.0;
        tau_hi = p_hi - s_f;
        if (tau_hi < 0.0) tau_hi = 0.0;
        if (g->total_duration_ns != LNV_TIMELINE_DURATION_INFINITE && tau_hi > (double)g->total_duration_ns) {
            tau_hi = (double)g->total_duration_ns;
        }
        if (tau_hi < tau_lo) return;
        u_lo = tau_lo * (double)g->speed;
        u_hi = tau_hi * (double)g->speed;
    }

    /* Case 1: zero-duration group (all markers/children sit at t_local == 0). */
    if (g->iter_duration_ns == 0) {
        int64_t occ = sb_affine_eval_(&parent_map, g->start_ns);
        if (!sb_occ_in_window_(vc, occ)) return;
        {
            SbAffineMap_ zero_map;
            uint32_t k, mi, ci;
            uint32_t iters = g->repeat_count + 1u; /* finite; 0-dur infinite rejected at build */
            zero_map.is_exact = parent_map.is_exact;
            zero_map.root_at_0_i64 = occ;
            zero_map.sign_i64 = parent_map.sign_i64;
            zero_map.root_at_0_f64 = (double)occ;
            zero_map.droot_dp = parent_map.droot_dp;
            for (k = 0u; k < iters; ++k) {
                bool rev = lnv_anim_is_reverse_iter_(g->direction, (uint64_t)k);
                for (mi = 0u; mi < g->marker_count; ++mi) {
                    const SbMarker_ *m = &sb->markers[sb->group_markers[g->first_marker + mi]];
                    if (vc->count_only) {
                        vc->counted = sb_sat_add_u64_(vc->counted, 1u);
                    } else {
                        LnvTimelineMarkerEvent ev;
                        ev.timeline = vc->tl_handle;
                        ev.marker_index = m->marker_index;
                        ev.parent_group = gid;
                        ev.marker_id = m->marker_id;
                        ev.name = &sb->strings[m->name_offset];
                        ev.payload = m->payload;
                        ev.occurrence_time_ns = occ;
                        ev.iteration = k;
                        ev.flags = 0u;
                        if ((parent_map.droot_dp < 0.0) ^ rev) ev.flags |= LNV_TIMELINE_MARKER_REVERSE;
                        if (inherited_coalesced) ev.flags |= LNV_TIMELINE_MARKER_COALESCED;
                        ev.dropped_count = 0u;
                        sb_collector_push_(vc->col, &ev);
                    }
                }
                for (ci = 0u; ci < g->child_group_count; ++ci) {
                    uint32_t cgid = sb->group_children[g->first_child_group + ci];
                    sb_visit_group_markers_(vc, cgid, zero_map, 0.0, 0.0, true, 0, 0, inherited_coalesced);
                }
            }
        }
        return;
    }

    /* Case 2: infinite-iteration-duration group (repeat_count == 0, direction == NORMAL). */
    if (g->iter_duration_ns == LNV_TIMELINE_DURATION_INFINITE) {
        SbAffineMap_ inf_map;
        uint32_t mi, ci;
        if (exact_u) {
            inf_map.is_exact = true;
            inf_map.sign_i64 = parent_map.sign_i64;
            inf_map.root_at_0_i64 = parent_map.root_at_0_i64 + parent_map.sign_i64 * g->start_ns;
            inf_map.root_at_0_f64 = (double)inf_map.root_at_0_i64;
            inf_map.droot_dp = (double)inf_map.sign_i64;
        } else {
            double inv_spd = 1.0 / (double)g->speed;
            inf_map.is_exact = false;
            inf_map.root_at_0_i64 = 0;
            inf_map.sign_i64 = (parent_map.droot_dp < 0.0) ? -1 : 1;
            inf_map.root_at_0_f64 = parent_map.root_at_0_f64 + parent_map.droot_dp * s_f;
            inf_map.droot_dp = parent_map.droot_dp * inv_spd;
        }
        for (mi = 0u; mi < g->marker_count; ++mi) {
            const SbMarker_ *m = &sb->markers[sb->group_markers[g->first_marker + mi]];
            int64_t occ;
            if (exact_u) {
                if (m->time_ns < u_lo_i64 || m->time_ns > u_hi_i64) continue;
            } else {
                if ((double)m->time_ns < u_lo - 1.0 || (double)m->time_ns > u_hi + 1.0) continue;
            }
            occ = sb_affine_eval_(&inf_map, m->time_ns);
            if (!sb_occ_in_window_(vc, occ)) continue;
            if (vc->count_only) {
                vc->counted = sb_sat_add_u64_(vc->counted, 1u);
            } else {
                LnvTimelineMarkerEvent ev;
                ev.timeline = vc->tl_handle;
                ev.marker_index = m->marker_index;
                ev.parent_group = gid;
                ev.marker_id = m->marker_id;
                ev.name = &sb->strings[m->name_offset];
                ev.payload = m->payload;
                ev.occurrence_time_ns = occ;
                ev.iteration = 0u;
                ev.flags = 0u;
                if (inf_map.droot_dp < 0.0) ev.flags |= LNV_TIMELINE_MARKER_REVERSE;
                if (inherited_coalesced) ev.flags |= LNV_TIMELINE_MARKER_COALESCED;
                ev.dropped_count = 0u;
                sb_collector_push_(vc->col, &ev);
            }
        }
        for (ci = 0u; ci < g->child_group_count; ++ci) {
            uint32_t cgid = sb->group_children[g->first_child_group + ci];
            sb_visit_group_markers_(vc, cgid, inf_map, u_lo, u_hi, exact_u, u_lo_i64, u_hi_i64,
                                    inherited_coalesced);
        }
        return;
    }

    /* Case 3: finite positive D_iter > 0. */
    {
        int64_t D = g->iter_duration_ns;
        double d_f = (double)D;
        uint64_t max_iter_cap = (g->repeat_count == LNV_ANIM_REPEAT_INFINITE)
                                    ? UINT64_MAX
                                    : (uint64_t)g->repeat_count;
        uint64_t iter_lo, iter_hi;
        bool u_hi_exact_mult = false;
        uint64_t u_hi_quot = 0u;
        bool span_gt_cycle;
        bool parent_rev = (parent_map.droot_dp < 0.0);

        if (exact_u) {
            iter_lo = (uint64_t)(u_lo_i64 / D);
            u_hi_quot = (uint64_t)(u_hi_i64 / D);
            u_hi_exact_mult = (u_hi_i64 > 0) && ((u_hi_i64 % D) == 0);
            iter_hi = u_hi_quot;
            span_gt_cycle = (u_hi_i64 - u_lo_i64) > D;
        } else {
            double q0 = floor(u_lo / d_f);
            double q1 = floor(u_hi / d_f);
            iter_lo = (q0 < 0.0) ? 0u : (uint64_t)q0;
            u_hi_quot = (q1 < 0.0) ? 0u : (uint64_t)q1;
            u_hi_exact_mult = (u_hi > 0.0) && (fabs(u_hi - (double)u_hi_quot * d_f) <= 1e-6);
            iter_hi = u_hi_quot;
            span_gt_cycle = (u_hi - u_lo) > d_f;
        }

        if (iter_lo > max_iter_cap) iter_lo = max_iter_cap;
        if (iter_hi > max_iter_cap) iter_hi = max_iter_cap;

        /* Cycle coalescing (§6.2.2): when span > D_iter on a repeating group and not count_only. */
        if (!vc->count_only && g->repeat_count > 0u && span_gt_cycle && iter_hi > iter_lo &&
            g->subtree_markers_per_iter > 0u) {
            if (!parent_rev) {
                /* Forward chronological sweep: latest cycle is at the u_hi end. */
                uint64_t final_iter = (u_hi_exact_mult && u_hi_quot > 0u) ? (u_hi_quot - 1u) : iter_hi;
                if (final_iter > max_iter_cap) final_iter = max_iter_cap;
                if (final_iter < iter_lo) final_iter = iter_lo;

                if (final_iter > iter_lo) {
                    uint64_t dropped = 0u;
                    uint64_t hits_in_final;
                    bool check_boundary_next = u_hi_exact_mult && (u_hi_quot <= max_iter_cap) &&
                                               (u_hi_quot > final_iter);

                    /* If final_iter (plus optional exact boundary start of u_hi_quot) contains 0
                     * hits in window (e.g. u_hi = 1003ms with marker only at 5ms), step back 1
                     * cycle to the latest cycle that actually has hits. */
                    hits_in_final = sb_count_single_iter_(vc, gid, &parent_map, final_iter, u_lo, u_hi,
                                                          exact_u, u_lo_i64, u_hi_i64);
                    if (check_boundary_next) {
                        hits_in_final += sb_count_single_iter_(vc, gid, &parent_map, u_hi_quot, u_lo, u_hi,
                                                               exact_u, u_lo_i64, u_hi_i64);
                    }
                    if (hits_in_final == 0u && final_iter > iter_lo) {
                        final_iter--;
                        check_boundary_next = false;
                    }

                    if (final_iter > iter_lo) {
                        uint64_t first_cnt = sb_count_single_iter_(vc, gid, &parent_map, iter_lo, u_lo,
                                                                   u_hi, exact_u, u_lo_i64, u_hi_i64);
                        uint64_t mid_cycles = (final_iter - iter_lo) - 1u;
                        dropped = sb_sat_add_u64_(first_cnt,
                                                  sb_sat_mul_u64_(mid_cycles, g->subtree_markers_per_iter));
                        vc->col->dropped_total = sb_sat_add_u64_(vc->col->dropped_total, dropped);
                        vc->col->any_coalesced = true;

                        sb_visit_group_single_iter_(vc, gid, &parent_map, final_iter, u_lo, u_hi, exact_u,
                                                    u_lo_i64, u_hi_i64, true);
                        if (check_boundary_next) {
                            sb_visit_group_single_iter_(vc, gid, &parent_map, u_hi_quot, u_lo, u_hi,
                                                        exact_u, u_lo_i64, u_hi_i64, true);
                        }
                        return;
                    }
                }
            } else {
                /* Reversed parent sweep: latest chronological cycle is at the u_lo end! */
                uint64_t final_iter = iter_lo;
                if (iter_hi > final_iter) {
                    uint64_t hits_in_final = sb_count_single_iter_(vc, gid, &parent_map, final_iter, u_lo,
                                                                   u_hi, exact_u, u_lo_i64, u_hi_i64);
                    if (hits_in_final == 0u && final_iter < iter_hi) {
                        final_iter++;
                    }
                    if (iter_hi > final_iter) {
                        uint64_t last_cnt = sb_count_single_iter_(vc, gid, &parent_map, iter_hi, u_lo,
                                                                  u_hi, exact_u, u_lo_i64, u_hi_i64);
                        uint64_t mid_cycles = (iter_hi - final_iter) - 1u;
                        uint64_t dropped =
                            sb_sat_add_u64_(last_cnt,
                                            sb_sat_mul_u64_(mid_cycles, g->subtree_markers_per_iter));
                        vc->col->dropped_total = sb_sat_add_u64_(vc->col->dropped_total, dropped);
                        vc->col->any_coalesced = true;

                        sb_visit_group_single_iter_(vc, gid, &parent_map, final_iter, u_lo, u_hi, exact_u,
                                                    u_lo_i64, u_hi_i64, true);
                        return;
                    }
                }
            }
        }

        /* Non-coalesced path: iterate touched cycles (bounded to <= 2..3 cycles when span <= D,
         * or if g has 0 markers in subtree we skip immediately). */
        if (g->subtree_markers_per_iter == 0u) return;
        if (vc->count_only && iter_hi > iter_lo + 1u) {
            uint64_t mid_cycles = (iter_hi - iter_lo) - 1u;
            sb_visit_group_single_iter_(vc, gid, &parent_map, iter_lo, u_lo, u_hi, exact_u, u_lo_i64,
                                        u_hi_i64, false);
            vc->counted = sb_sat_add_u64_(vc->counted,
                                          sb_sat_mul_u64_(mid_cycles, g->subtree_markers_per_iter));
            sb_visit_group_single_iter_(vc, gid, &parent_map, iter_hi, u_lo, u_hi, exact_u, u_lo_i64,
                                        u_hi_i64, false);
            return;
        }
        {
            uint64_t it;
            for (it = iter_lo; it <= iter_hi; ++it) {
                sb_visit_group_single_iter_(vc, gid, &parent_map, it, u_lo, u_hi, exact_u, u_lo_i64,
                                            u_hi_i64, inherited_coalesced);
                if (it == UINT64_MAX) break;
            }
        }
    }
}

void lnv_sb_collect_markers_(const LnvStoryboard *sb, LnvTimeline tl_handle, int64_t r_start,
                             int64_t r_end, bool inclusive_start, SbMarkerCollector_ *out)
{
    SbMarkerVisitCtx_ vc;
    SbAffineMap_ root_map;

    out->count = 0u;
    out->dropped_total = 0u;
    out->any_coalesced = false;
    out->any_truncated = false;

    if (sb == NULL || sb->marker_count == 0u || r_end < 0) return;
    if (!inclusive_start && r_end <= r_start) return;
    if (inclusive_start && r_end < r_start) return;

    if (r_start < 0) {
        r_start = 0;
        inclusive_start = true;
    }

    vc.sb = sb;
    vc.tl_handle = tl_handle;
    vc.r_start = r_start;
    vc.r_end = r_end;
    vc.inclusive_start = inclusive_start;
    vc.col = out;
    vc.count_only = false;
    vc.counted = 0u;

    root_map.is_exact = true;
    root_map.root_at_0_i64 = 0;
    root_map.sign_i64 = 1;
    root_map.root_at_0_f64 = 0.0;
    root_map.droot_dp = 1.0;

    sb_visit_group_markers_(&vc, LNV_TIMELINE_GROUP_ROOT, root_map, (double)r_start, (double)r_end, true,
                            r_start, r_end, false);

    if (out->count > 0u) {
        sb_collector_sort_ascending_(out);
        if (out->any_coalesced || out->any_truncated) {
            out->events[0].dropped_count =
                (out->dropped_total > UINT32_MAX) ? UINT32_MAX : (uint32_t)out->dropped_total;
            if (out->any_coalesced) out->events[0].flags |= LNV_TIMELINE_MARKER_COALESCED;
            if (out->any_truncated) out->events[0].flags |= LNV_TIMELINE_MARKER_TRUNCATED;
        }
    }
}
