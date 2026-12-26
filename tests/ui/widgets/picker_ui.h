/*
 * Lunivect UI tests - internal: a UI without a window for the tests of ColorPicker, ColorWell and FontPicker (RFC-0041).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_TESTS_UI_PICKER_UI_H
#define LUNIVECT_TESTS_UI_PICKER_UI_H

#include "ui_internal.h"
#include "lnv_test.h"
#include "test_feature_font.h"

#include "lunivect/gpu.h"
#include "lunivect/render2d.h"
#include "lunivect/ui_pickers.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PK_W_ 600u
#define PK_H_ 500u

typedef struct PkUi {
    LnvTrackingAllocator tr;
    LnvContext *ctx;
    LnvGpuDevice *dev;       /* these five only if something is drawn */
    LnvRender2D *r2d;
    LnvTextEngine *te;
    LnvFontCollection *fc;
    float scale; /* of the content; 0: 1 */
    LnvGpuTexture tex;
    uint8_t *ttf;
    LnvUi *ui;
    LnvNode node;            /* the control under test */
    int64_t t;
    uint32_t changes, commits, inner;   /* inner: events of what is inside of it, which nobody must see */
} PkUi;

/* What all of the memory comes from; NULL: the default. */
static const LnvAllocator *pk_memory;

/* `fonts`: for the text; NULL: one font of the tests with `gpu`, and else no text engine. The caller keeps what they are in. */
static inline bool pk_open_fonts(PkUi *f, bool gpu, const LnvFontCollectionDesc *fonts)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUiDesc ud = lnv_ui_desc_default();
    memset(f, 0, sizeof(*f));
    lnv_tracking_allocator_init(&f->tr, pk_memory != NULL ? pk_memory : lnv_default_allocator());
    cd.allocator = &f->tr.iface;
    cd.flags = LNV_CONTEXT_CHECK_THREAD;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK) {
        lnv_test_fail(__FILE__, __LINE__, "no context");
        return false;
    }
    if (gpu) {
        LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
        LnvGpuTextureDesc td;
#if !defined(__APPLE__) && !defined(__ANDROID__)
        gd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
        if (lnv_gpu_device_create(f->ctx, &gd, &f->dev) != LNV_OK || lnv_render2d_create(f->dev, NULL, &f->r2d) != LNV_OK) {
            printf("  SKIP: no GPU device\n");
            lnv_gpu_device_destroy(f->dev);
            lnv_context_destroy(f->ctx);
            lnv_tracking_allocator_destroy(&f->tr);
            return false;
        }
        ud.render2d = f->r2d;
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.width = PK_W_;
        td.height = PK_H_;
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
        LNV_CHECK_OK(lnv_gpu_texture_create(f->dev, &td, NULL, &f->tex));
    }
    if (gpu || fonts != NULL) {
        LnvFontSource src;
        LnvFontCollectionDesc fcd = lnv_font_collection_desc_default();
        memset(&src, 0, sizeof(src));
        if (fonts == NULL) {
            f->ttf = lnv_build_synth_features_ttf("LnvFeatures", &src.data_size);
            src.data = f->ttf;
            fcd.sources = &src;
            fcd.source_count = 1u;
            fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
            fonts = &fcd;
        }
        LNV_CHECK_OK(lnv_text_engine_create(f->ctx, NULL, &f->te));
        LNV_CHECK_OK(lnv_font_collection_create(f->te, fonts, &f->fc));
        ud.text = f->te;
        ud.fonts = f->fc;
    }
    if (lnv_ui_create(f->ctx, &ud, &f->ui) != LNV_OK) {
        lnv_test_fail(__FILE__, __LINE__, "no UI");
        return false;
    }
    return true;
}

static inline bool pk_open(PkUi *f, bool gpu)
{
    return pk_open_fonts(f, gpu, NULL);
}

static inline void pk_close(PkUi *f)
{
    LnvAllocStats st;
    lnv_ui_destroy(f->ui);
    lnv_font_collection_release(f->fc);
    lnv_text_engine_destroy(f->te);
    if (f->dev != NULL) lnv_gpu_texture_destroy(f->dev, f->tex);
    lnv_render2d_destroy(f->r2d);
    lnv_gpu_device_destroy(f->dev);
    free(f->ttf);
    lnv_context_destroy(f->ctx);
    lnv_tracking_allocator_stats(&f->tr, &st);
    LNV_CHECK_EQ_INT(st.live_count, 0);
    lnv_tracking_allocator_destroy(&f->tr);
}

static inline void pk_step(PkUi *f)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    f->t += LNV_NS_PER_MS;
    fi.width = (float)PK_W_;
    fi.height = (float)PK_H_;
    fi.content_scale = f->scale > 0.0f ? f->scale : 1.0f;
    fi.time_ns = f->t;
    LNV_CHECK_OK(lnv_ui_begin_frame(f->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(f->ui));
}

static inline void pk_push(PkUi *f, const LnvEvent *ev)
{
    LnvEvent e = *ev;
    f->t += LNV_NS_PER_MS;
    e.timestamp_ns = f->t;
    LNV_CHECK_OK(lnv_ui_push_event(f->ui, &e));
}

static inline void pk_key(PkUi *f, LnvKey key, LnvKeyMods mods)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.u.key.key = key;
    ev.u.key.mods = mods;
    pk_push(f, &ev);
    ev.type = LNV_EVENT_KEY_UP;
    pk_push(f, &ev);
    pk_step(f);
}

/* Everything in the text field that has the focus. */
static inline void pk_select_all(PkUi *f)
{
#if defined(__APPLE__)
    pk_key(f, (LnvKey)'a', LNV_MOD_SUPER);
#else
    pk_key(f, (LnvKey)'a', LNV_MOD_CTRL);
#endif
}

static inline void pk_type(PkUi *f, const char *text)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_INPUT;
    ev.u.text.text = text;
    pk_push(f, &ev);
    pk_step(f);
}

static inline void pk_pointer(PkUi *f, LnvEventType type, float x, float y)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    ev.u.pointer.button = type == LNV_EVENT_POINTER_MOVE ? LNV_BUTTON_NONE : LNV_BUTTON_LEFT;
    pk_push(f, &ev);
    pk_step(f);
}

static inline void pk_click(PkUi *f, LnvVec2 at)
{
    pk_pointer(f, LNV_EVENT_POINTER_MOVE, at.x, at.y);
    pk_pointer(f, LNV_EVENT_POINTER_DOWN, at.x, at.y);
    pk_pointer(f, LNV_EVENT_POINTER_UP, at.x, at.y);
}

static inline LnvSemanticInfo pk_info(PkUi *f, LnvNode node, uint32_t sub)
{
    LnvSemanticInfo si = lnv_semantic_info_init();
    const LnvResult r = lnv_ui_semantic_info(f->ui, lnv_semantic_id_virtual(node, sub), &si);
    if (r != LNV_OK) {
        lnv_test_failf(__FILE__, __LINE__, "part %u: %d", (unsigned)sub, (int)r);
        si.base.name = si.base.value_text = "";
    }
    return si;
}

static inline LnvVec2 pk_middle(PkUi *f, LnvNode node, uint32_t sub)
{
    const LnvRect r = sub == 0u ? lnv_node_window_bounds(f->ui, node) : pk_info(f, node, sub).bounds_dip;
    LNV_CHECK(r.w > 0.0f && r.h > 0.0f);
    return lnv_vec2(r.x + r.w * 0.5f, r.y + r.h * 0.5f);
}

static inline void pk_draw(PkUi *f)
{
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = f->tex;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.content_scale = f->scale > 0.0f ? f->scale : 1.0f;
    LNV_REQUIRE(lnv_gpu_begin_frame(f->dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_render2d_begin(f->r2d, &rt, &canvas) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_draw(f->ui, canvas));
    LNV_CHECK_OK(lnv_render2d_end(f->r2d, canvas, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(f->dev));
}

/* What has been drawn, 4 bytes per pixel and PK_PITCH_ bytes per row; the caller frees it. */
#define PK_PITCH_ 2560u
static inline uint8_t *pk_pixels(PkUi *f)
{
    uint8_t *px = (uint8_t *)malloc((size_t)PK_PITCH_ * PK_H_);
    LnvGpuBufferDesc bd;
    LnvGpuBuffer rb;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    LnvResult r;
    memset(&rb, 0, sizeof(rb));
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)PK_PITCH_ * PK_H_;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    r = px != NULL ? lnv_gpu_buffer_create(f->dev, &bd, NULL, &rb) : LNV_ERR_OUT_OF_MEMORY;
    if (r == LNV_OK) r = lnv_gpu_begin_frame(f->dev, NULL);
    if (r == LNV_OK) r = lnv_gpu_acquire_command_buffer(f->dev, &cmd);
    if (r == LNV_OK) {
        memset(&reg, 0, sizeof(reg));
        reg.width = PK_W_;
        reg.height = PK_H_;
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, f->tex, &reg, rb, 0u, PK_PITCH_);
        r = lnv_gpu_submit(f->dev, cmd);
    }
    if (r == LNV_OK) r = lnv_gpu_end_frame(f->dev);
    if (r == LNV_OK) r = lnv_gpu_wait_idle(f->dev);
    if (r == LNV_OK) r = lnv_gpu_buffer_read(f->dev, rb, 0u, px, (uint64_t)PK_PITCH_ * PK_H_);
    lnv_gpu_buffer_destroy(f->dev, rb);
    if (r != LNV_OK) {
        lnv_test_failf(__FILE__, __LINE__, "the picture cannot be read: %d", (int)r);
        free(px);
        return NULL;
    }
    return px;
}

/* Events that come out at the root. */
static inline void pk_on_event(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    PkUi *f = (PkUi *)user;
    (void)ui;
    if (ev->target.id != f->node.id) ++f->inner;
    else if (ev->type == LNV_UI_EVENT_CHANGE) ++f->changes;
    else if (ev->type == LNV_UI_EVENT_VALUE_COMMITTED) ++f->commits;
}

static inline void pk_listen(PkUi *f)
{
    static const LnvUiEventType types[] = {LNV_UI_EVENT_CHANGE, LNV_UI_EVENT_VALUE_COMMITTED, LNV_UI_EVENT_VALUE_CHANGED,
                                           LNV_UI_EVENT_SUBMIT, LNV_UI_EVENT_SELECTION_CHANGE};
    size_t i;
    for (i = 0u; i < sizeof(types) / sizeof(types[0]); ++i) {
        LNV_CHECK_OK(lnv_node_on(f->ui, lnv_ui_root(f->ui), types[i], 0u, pk_on_event, f, NULL));
    }
}

/* The same at the control itself, for when it is taken out of the tree: then nothing comes out at the root. */
static inline void pk_listen_there(PkUi *f)
{
    LNV_CHECK_OK(lnv_node_on(f->ui, f->node, LNV_UI_EVENT_CHANGE, 0u, pk_on_event, f, NULL));
    LNV_CHECK_OK(lnv_node_on(f->ui, f->node, LNV_UI_EVENT_VALUE_COMMITTED, 0u, pk_on_event, f, NULL));
}

/* A model for a two-way binding that answers at once, from inside the write of the control. */
typedef struct PkAnswer {
    LnvModel model;
    PkUi *f;
    LnvPropId prop;
    LnvValue has;                /* a string is not copied: the tests bind only what they compare in the control */
    const LnvValue *answer;      /* once, for the next thing that is written; NULL: it takes that as it is */
    void (*then)(PkUi *f);       /* the same, for something else */
} PkAnswer;

static inline LnvResult pk_answer_get(LnvModel *model, const char *path, LnvValue *out)
{
    (void)path;
    *out = ((const PkAnswer *)(void *)model)->has;
    return LNV_OK;
}

static inline LnvResult pk_answer_set(LnvModel *model, const char *path, const LnvValue *value)
{
    PkAnswer *a = (PkAnswer *)(void *)model;
    const LnvValue *answer = a->answer;
    void (*then)(PkUi *) = a->then;
    (void)path;
    (void)value;
    a->answer = NULL;
    a->then = NULL;
    if (answer != NULL) LNV_CHECK_OK(lnv_node_set(a->f->ui, a->f->node, a->prop, answer));
    if (then != NULL) then(a->f);
    return LNV_OK;
}

static inline LnvResult pk_answer_subscribe(LnvModel *model, const char *path, LnvModelChangedFn fn, void *user, uint64_t *out_token)
{
    (void)model;
    (void)path;
    (void)fn;
    (void)user;
    *out_token = 1u;
    return LNV_OK;
}

static inline void pk_answer_unsubscribe(LnvModel *model, uint64_t token)
{
    (void)model;
    (void)token;
}

static inline void pk_bind_answer(PkUi *f, PkAnswer *a, LnvPropId prop)
{
    static const LnvModelVtbl vtbl = {(uint32_t)sizeof(LnvModelVtbl), pk_answer_get, pk_answer_set, pk_answer_subscribe, pk_answer_unsubscribe};
    LnvBindingDesc bd = lnv_binding_desc_default();
    memset(a, 0, sizeof(*a));
    a->model.vtbl = &vtbl;
    a->f = f;
    a->prop = prop;
    LNV_CHECK_OK(lnv_node_get(f->ui, f->node, prop, &a->has));
    bd.model = &a->model;
    bd.mode = LNV_BINDING_TWO_WAY;
    bd.path = "it";
    LNV_CHECK_OK(lnv_node_bind(f->ui, f->node, prop, &bd, NULL));
}

#define PK_CHECK_STR(a, b) pk_check_str(__LINE__, (a), (b))
static inline void pk_check_str(int line, const char *a, const char *b)
{
    if (a == NULL) a = "(NULL)";
    if (strcmp(a, b) != 0) lnv_test_failf(__FILE__, line, "\"%s\", expected \"%s\"", a, b);
}

#endif /* LUNIVECT_TESTS_UI_PICKER_UI_H */
