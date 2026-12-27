/*
 * Lunivect UI tests: what widgets need that an application writes itself (ui_custom.h, RFC-0043 §6, §10): fonts, the text style, the
 * theme, the clipboard, timers and parts of a widget. ScrollArea has its own file.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/ui.h"
#include "lunivect/ui_custom.h"
#include "ui_internal.h"
#include "widgets/picker_ui.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* ==== When a function can be called ========================================================== */

typedef enum KtWhen_ {
    KT_INIT, KT_EVENT, KT_CHANGED, KT_TIMER, KT_HIT, /* any time */
    KT_MEASURE, KT_ARRANGE, KT_DRAW, KT_SEMANTICS, KT_INFO, KT_CHILDREN, KT_TOUCH,
    KT_FINI, KT_APP,
    KT_WHENS
} KtWhen_;

#define KT_ANY(when) ((when) <= KT_HIT || (when) == KT_FINI || (when) == KT_APP)

/* What is tried in every callback of the class "KtWhen". */
static struct {
    void (*fn)(const LnvWidgetSelf *self, KtWhen_ when);
    uint32_t tried[KT_WHENS];
} g_kt;

static void kt_try_(const LnvWidgetSelf *self, KtWhen_ when)
{
    g_kt.tried[when]++;
    g_kt.fn(self, when);
}

static LnvResult kt_init_(const LnvWidgetSelf *self)
{
    kt_try_(self, KT_INIT);
    return LNV_OK;
}
static void kt_fini_(const LnvWidgetSelf *self) { kt_try_(self, KT_FINI); }
static LnvMeasureResult kt_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvMeasureResult r;
    LNV_UNUSED(c);
    kt_try_(self, KT_MEASURE);
    r.size = lnv_vec2(50.0f, 50.0f);
    r.baseline = NAN;
    return r;
}
static void kt_arrange_(const LnvWidgetSelf *self, LnvRect box)
{
    LNV_UNUSED(box);
    kt_try_(self, KT_ARRANGE);
}
static void kt_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LNV_UNUSED(canvas);
    LNV_UNUSED(bounds);
    kt_try_(self, KT_DRAW);
}
static bool kt_event_(const LnvWidgetSelf *self, LnvUiEvent *e)
{
    if (e->type == LNV_UI_EVENT_TIMER) kt_try_(self, KT_TIMER);
    if (e->type == LNV_UI_EVENT_POINTER_UP) {
        kt_try_(self, KT_EVENT);
        lnv_widget_request_timer(self, lnv_ui_time_ns(self->ui));
    }
    return false;
}
static void kt_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    if (prop == LNV_PROP_Z_INDEX) kt_try_(self, KT_CHANGED);
}
static bool kt_hit_(const LnvWidgetSelf *self, LnvVec2 at)
{
    LNV_UNUSED(at);
    kt_try_(self, KT_HIT);
    return true;
}
static void kt_semantics_(const LnvWidgetSelf *self, LnvSemantics *out)
{
    LNV_UNUSED(out);
    kt_try_(self, KT_SEMANTICS);
}
static uint32_t kt_children_(const LnvWidgetSelf *self, uint32_t *out, uint32_t max)
{
    LNV_UNUSED(out);
    LNV_UNUSED(max);
    kt_try_(self, KT_CHILDREN);
    return 0u;
}
static LnvResult kt_info_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io)
{
    LNV_UNUSED(sub_id);
    LNV_UNUSED(io);
    kt_try_(self, KT_INFO);
    return LNV_OK;
}
static uint32_t kt_touch_(const LnvWidgetSelf *self, LnvVec2 at)
{
    LNV_UNUSED(at);
    kt_try_(self, KT_TOUCH);
    return LNV_TOUCH_DRAG_X;
}

/* Runs `fn` in every callback that there is, and once outside of all. `skip_draw` is for a UI that draws nothing. */
static void kt_everywhere_(PkUi *f, void (*fn)(const LnvWidgetSelf *self, KtWhen_ when))
{
    static LnvWidgetCallbacks cb;
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId id = 0u;
    LnvSemanticInfo info = lnv_semantic_info_init();
    LnvSemanticId ids[4];
    LnvWidgetSelf self;
    LnvEvent ev;
    int i;
    memset(&g_kt, 0, sizeof(g_kt));
    g_kt.fn = fn;
    cb = lnv_widget_callbacks_init();
    cb.init = kt_init_;
    cb.fini = kt_fini_;
    cb.measure = kt_measure_;
    cb.arrange = kt_arrange_;
    cb.draw = kt_draw_;
    cb.event = kt_event_;
    cb.property_changed = kt_changed_;
    cb.hit_test = kt_hit_;
    cb.semantics = kt_semantics_;
    cb.semantic_virtual_children = kt_children_;
    cb.semantic_info = kt_info_;
    cb.touch_drag = kt_touch_;
    d.name = "KtWhen";
    d.callbacks = &cb;
    d.state_size = 8u;
    LNV_CHECK_OK(lnv_ui_register_widget(f->ui, &d, &id));
    LNV_REQUIRE(lnv_node_create(f->ui, id, &f->node) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f->ui, lnv_ui_root(f->ui), f->node));
    pk_step(f);
    LNV_CHECK_OK(lnv_node_set_int(f->ui, f->node, LNV_PROP_Z_INDEX, 1));
    memset(&ev, 0, sizeof(ev));
    ev.u.pointer.pointer_type = LNV_POINTER_TOUCH;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.x = ev.u.pointer.y = 20.0f;
    ev.type = LNV_EVENT_POINTER_DOWN;
    pk_push(f, &ev);
    pk_step(f);
    ev.type = LNV_EVENT_POINTER_UP;
    pk_push(f, &ev);
    for (i = 0; i < 4; ++i) pk_step(f);
    LNV_CHECK_OK(lnv_ui_semantic_info(f->ui, lnv_semantic_id_node(f->node), &info));
    (void)lnv_ui_semantic_children_ex(f->ui, lnv_semantic_id_node(f->node), ids, 4u);
    if (f->dev != NULL) pk_draw(f);
    memset(&self, 0, sizeof(self));
    self.ui = f->ui;
    self.node = f->node;
    kt_try_(&self, KT_APP);
    lnv_node_destroy(f->ui, f->node);
    for (i = 0; i < KT_WHENS; ++i) {
        if (g_kt.tried[i] == 0u && (i != KT_DRAW || f->dev != NULL)) {
            printf("nothing was tried when %d\n", i);
            LNV_CHECK(false);
        }
    }
}

/* ==== A host with a clipboard ================================================================ */

static struct {
    char text[64];
    uint32_t sets, gets;
    LnvResult r;                                  /* what both return */
    LnvUi *ui;                                    /* the host changes something in it, which must be refused */
} g_kt_clip;

static void kt_clip_meddle_(void)
{
    if (g_kt_clip.ui == NULL) return;
    LNV_CHECK_EQ_INT(lnv_node_set_float(g_kt_clip.ui, lnv_ui_root(g_kt_clip.ui), LNV_PROP_OPACITY, 0.5f), LNV_ERR_PRECONDITION);
}
static LnvResult kt_clip_set_(void *user, const char *utf8)
{
    LNV_UNUSED(user);
    g_kt_clip.sets++;
    kt_clip_meddle_();
    if (g_kt_clip.r == LNV_OK) snprintf(g_kt_clip.text, sizeof(g_kt_clip.text), "%s", utf8);
    return g_kt_clip.r;
}
static LnvResult kt_clip_get_(void *user, LnvStrBuf *out)
{
    LNV_UNUSED(user);
    g_kt_clip.gets++;
    kt_clip_meddle_();
    return g_kt_clip.r != LNV_OK ? g_kt_clip.r : lnv_strbuf_append_cstr(out, g_kt_clip.text);
}
static void kt_clip_host_(PkUi *f)
{
    memset(&g_kt_clip, 0, sizeof(g_kt_clip));
    f->ui->host.set_clipboard_text = kt_clip_set_;
    f->ui->host.get_clipboard_text = kt_clip_get_;
    f->ui->has_host = true;
}

/* ==== What a widget can ask for ============================================================== */

static uint64_t kt_key_(const LnvUi *ui, LnvNode node)
{
    LnvTextStyle st;
    uint64_t key = 0u;
    LNV_CHECK_OK(lnv_node_text_style(ui, node, &st, &key));
    LNV_CHECK(key != 0u);
    return key;
}

static void kt_ask_(const LnvWidgetSelf *self, KtWhen_ when)
{
    LnvUi *ui = self->ui;
    LnvTextStyle st;
    LnvValue v;
    uint64_t key = 0u;
    LnvStrBuf sb;
    const uint32_t sets = g_kt_clip.sets, gets = g_kt_clip.gets;
    const LnvResult clip = KT_ANY(when) ? LNV_OK : LNV_ERR_PRECONDITION;
    LnvResult r;
    LNV_CHECK(lnv_ui_text_engine(ui) == ui->text);
    LNV_CHECK(lnv_ui_fonts(ui) == ui->fonts);
    LNV_CHECK_EQ_INT(lnv_ui_time_ns(ui), ui->has_frame ? ui->frame.time_ns : 0);
    LNV_CHECK(lnv_ui_widget_user(ui, ui->next_custom_widget_id - 1u) == NULL);
    if (when != KT_FINI) { /* the node is gone for whoever asks about it */
        LNV_CHECK(lnv_node_content_scale(ui, self->node) == 1.0f);
        LNV_CHECK_OK(lnv_node_text_style(ui, self->node, &st, &key));
        LNV_CHECK(st.size > 0.0f && st.font.weight == 400u && key != 0u);
        LNV_CHECK_OK(lnv_node_theme_token(ui, self->node, "color.accent", &v));
        LNV_CHECK_EQ_INT(v.type, LNV_VALUE_COLOR);
    }
    r = lnv_ui_set_clipboard_text(ui, "abc");
    if (r != clip) printf("set, when %d: %d\n", (int)when, (int)r);
    LNV_CHECK_EQ_INT(r, clip);
    LNV_CHECK_EQ_U64(g_kt_clip.sets, sets + (clip == LNV_OK ? 1u : 0u));
    lnv_strbuf_init(&sb, ui->alloc);
    r = lnv_ui_get_clipboard_text(ui, &sb);
    LNV_CHECK_EQ_INT(r, clip);
    LNV_CHECK_EQ_U64(g_kt_clip.gets, gets + (clip == LNV_OK ? 1u : 0u));
    LNV_CHECK_EQ_U64(sb.len, clip == LNV_OK ? 3u : 0u);
    lnv_strbuf_destroy(&sb);
}

/* The table of RFC-0043 §3.3. */
static void test_kit_ask_everywhere(void)
{
    PkUi f;
    if (!pk_open(&f, true)) return;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f.ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    kt_clip_host_(&f);
    kt_everywhere_(&f, kt_ask_);
    pk_close(&f);
}

/* Without a text engine, without a host, before the first frame, with a node that is gone. */
static void test_kit_nothing_there(void)
{
    PkUi f;
    LnvTextStyle st;
    LnvValue v;
    LnvNode gone = {0u};
    LnvStrBuf sb;
    uint64_t key = 7u;
    if (!pk_open(&f, false)) return;
    lnv_strbuf_init(&sb, f.ui->alloc);
    LNV_CHECK(lnv_ui_text_engine(f.ui) == NULL && lnv_ui_text_engine(NULL) == NULL);
    LNV_CHECK(lnv_ui_fonts(f.ui) == NULL && lnv_ui_fonts(NULL) == NULL);
    LNV_CHECK(lnv_ui_time_ns(f.ui) == 0 && lnv_ui_time_ns(NULL) == 0);
    LNV_CHECK(lnv_node_content_scale(f.ui, lnv_ui_root(f.ui)) == 1.0f && lnv_node_content_scale(NULL, gone) == 1.0f);
    LNV_CHECK(lnv_node_content_scale(f.ui, gone) == 1.0f);
    LNV_CHECK(lnv_ui_widget_user(NULL, LNV_WIDGET_NODE) == NULL && lnv_ui_widget_user(f.ui, 12345u) == NULL);

    LNV_CHECK_EQ_INT(lnv_ui_set_clipboard_text(f.ui, "a"), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(lnv_ui_get_clipboard_text(f.ui, &sb), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(lnv_ui_set_clipboard_text(NULL, "a"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_ui_get_clipboard_text(NULL, &sb), LNV_ERR_INVALID_ARGUMENT);
    kt_clip_host_(&f);
    LNV_CHECK_EQ_INT(lnv_ui_set_clipboard_text(f.ui, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_ui_set_clipboard_text(f.ui, "\xC3"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_ui_get_clipboard_text(f.ui, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_U64(g_kt_clip.sets + g_kt_clip.gets, 0u);

    memset(&st, 0xFF, sizeof(st));
    LNV_CHECK_EQ_INT(lnv_node_text_style(f.ui, gone, &st, &key), LNV_ERR_STALE_HANDLE);
    LNV_CHECK(st.size == 0.0f && st.font.family == NULL && st.features == NULL && key == 0u);
    key = 9u;
    LNV_CHECK_EQ_INT(lnv_node_text_style(f.ui, lnv_ui_root(f.ui), NULL, &key), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_U64(key, 0u);
    {
        LnvTextStyle zero_st;
        LnvTextLayout *lay = (LnvTextLayout *)&f;
        memset(&zero_st, 0, sizeof(zero_st));
        memset(&st, 0xAA, sizeof(st));
        key = 7u;
        LNV_CHECK_EQ_INT(lnv_node_text_style(NULL, gone, &st, &key), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(memcmp(&st, &zero_st, sizeof(st)) == 0 && key == 0u);
        LNV_CHECK_EQ_INT(lnv_widget_make_text(NULL, "a", 1u, 0.0f, 0.0f, &lay), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(lay == NULL);
    }
    LNV_CHECK_OK(lnv_node_text_style(f.ui, lnv_ui_root(f.ui), &st, NULL));

    memset(&v, 0xFF, sizeof(v));
    LNV_CHECK_EQ_INT(lnv_node_theme_token(f.ui, gone, "color.accent", &v), LNV_ERR_STALE_HANDLE);
    LNV_CHECK_EQ_INT(v.type, LNV_VALUE_NONE);
    memset(&v, 0xFF, sizeof(v));
    LNV_CHECK_EQ_INT(lnv_node_theme_token(f.ui, lnv_ui_root(f.ui), "color.there.is.none", &v), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(v.type, LNV_VALUE_NONE);
    LNV_CHECK_EQ_INT(lnv_node_theme_token(f.ui, lnv_ui_root(f.ui), "", &v), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_theme_token(f.ui, lnv_ui_root(f.ui), NULL, &v), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_theme_token(f.ui, lnv_ui_root(f.ui), "color.accent", NULL), LNV_ERR_INVALID_ARGUMENT);
    memset(&v, 0xAA, sizeof(v));
    LNV_CHECK_EQ_INT(lnv_node_theme_token(NULL, gone, "color.accent", &v), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(v.type, LNV_VALUE_NONE);
    lnv_strbuf_destroy(&sb);
    pk_close(&f);
}

typedef struct KtThread_ {
    PkUi *f;
    LnvResult r[6];
    bool nothing;
    LnvWidgetSelf self;
} KtThread_;

static void kt_thread_(void *arg)
{
    KtThread_ *a = (KtThread_ *)arg;
    LnvUi *ui = a->f->ui;
    LnvNode root = a->f->node;
    LnvTextStyle st;
    LnvValue v;
    LnvStrBuf sb;
    uint64_t key;
    lnv_strbuf_init(&sb, lnv_default_allocator());
    a->r[0] = lnv_node_text_style(ui, root, &st, &key);
    a->r[1] = lnv_node_theme_token(ui, root, "color.accent", &v);
    a->r[2] = lnv_ui_set_clipboard_text(ui, "x");
    a->r[3] = lnv_ui_get_clipboard_text(ui, &sb);
    a->nothing = lnv_ui_text_engine(ui) == NULL && lnv_ui_fonts(ui) == NULL && lnv_ui_time_ns(ui) == 0 &&
                 lnv_node_content_scale(ui, root) == 1.0f && lnv_ui_widget_user(ui, a->f->ui->next_custom_widget_id - 1u) == NULL;
    lnv_strbuf_destroy(&sb);
    a->r[4] = lnv_widget_set_timer(&a->self, 1u, 0);
    a->r[5] = lnv_widget_append_internal(&a->self, root);
    lnv_widget_cancel_timer(&a->self, 2u);
    lnv_node_invalidate_layout(ui, root);
}

static void test_kit_wrong_thread(void)
{
    PkUi f;
    KtThread_ a;
    LnvThread *th = NULL;
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    int i;
    if (!pk_open(&f, true)) return;
    kt_clip_host_(&f);
    d.name = "KtUser";
    d.user = &f;
    LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, NULL));
    f.node = lnv_ui_root(f.ui);
    fi.content_scale = 2.0f;
    fi.time_ns = 5;
    LNV_CHECK_OK(lnv_ui_begin_frame(f.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(f.ui));
    memset(&a, 0, sizeof(a));
    a.f = &f;
    a.self.ui = f.ui;
    a.self.node = f.node;
    LNV_CHECK_OK(lnv_widget_set_timer(&a.self, 2u, INT64_MAX));
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
    LNV_REQUIRE(lnv_thread_create(NULL, kt_thread_, &a, "kit", &th) == LNV_OK);
    lnv_thread_join(th);
    for (i = 0; i < 6; ++i) LNV_CHECK_EQ_INT(a.r[i], LNV_ERR_WRONG_THREAD);
    LNV_CHECK(f.ui->timers.count == 1u && !lnv_ui_needs_frame(f.ui, NULL));
    LNV_CHECK(a.nothing);
    LNV_CHECK_EQ_U64(g_kt_clip.sets + g_kt_clip.gets, 0u);
    pk_close(&f);
}

/* The style is what is set or inherited, and the key is another one exactly when a layout would be. */
static void test_kit_text_style(void)
{
    static const float scales[] = {1.0f, 1.5f};
    PkUi f;
    LnvNode outer = {0u}, inner = {0u};
    LnvTextStyle st;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    uint64_t was, key, first;
    int step;
    if (!pk_open(&f, true)) return;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f.ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &outer) == LNV_OK && lnv_node_create(f.ui, LNV_WIDGET_PANEL, &inner) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), outer));
    LNV_CHECK_OK(lnv_node_append(f.ui, outer, inner));
    pk_step(&f);
    first = was = kt_key_(f.ui, inner);
    LNV_CHECK_EQ_U64(kt_key_(f.ui, outer), was); /* the same for the same */
    for (step = 0; step < 10; ++step) {
        switch (step) {
        case 8: LNV_CHECK_OK(lnv_node_set_string(f.ui, outer, LNV_PROP_FONT_FAMILY, "One, Twn")); break; /* only the last letter */
        case 9: LNV_CHECK_OK(lnv_node_set_string(f.ui, outer, LNV_PROP_LANG, "dn")); break;
        case 0: LNV_CHECK_OK(lnv_node_set_float(f.ui, outer, LNV_PROP_FONT_SIZE, 21.0f)); break;
        case 1: LNV_CHECK_OK(lnv_node_set_int(f.ui, outer, LNV_PROP_FONT_WEIGHT, 700)); break;
        case 2: LNV_CHECK_OK(lnv_node_set_enum(f.ui, outer, LNV_PROP_FONT_STYLE, LNV_FONT_STYLE_ITALIC)); break;
        case 3: LNV_CHECK_OK(lnv_node_set_string(f.ui, outer, LNV_PROP_FONT_FAMILY, "One, Two")); break;
        case 4: LNV_CHECK_OK(lnv_node_set_string(f.ui, outer, LNV_PROP_LANG, "de")); break;
        case 5: LNV_CHECK_OK(lnv_node_set_float(f.ui, outer, LNV_PROP_LETTER_SPACING, 1.5f)); break;
        case 6: LNV_CHECK_OK(lnv_node_set_string(f.ui, outer, LNV_PROP_FONT_FEATURES, "tnum, ss01=1")); break;
        default: LNV_CHECK_OK(lnv_node_set_string(f.ui, outer, LNV_PROP_FONT_FEATURES, "tnum, ss01=2")); break; /* as many */
        }
        pk_step(&f);
        key = kt_key_(f.ui, inner);
        if (key == was) printf("step %d: the same key\n", step);
        LNV_CHECK(key != was);
        was = key;
    }
    LNV_CHECK_OK(lnv_node_set_string(f.ui, outer, LNV_PROP_FONT_FAMILY, "One, Two"));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, outer, LNV_PROP_LANG, "de"));
    pk_step(&f);
    was = kt_key_(f.ui, inner);
    LNV_CHECK_OK(lnv_node_text_style(f.ui, inner, &st, NULL));
    LNV_CHECK(st.size == 21.0f && st.letter_spacing == 1.5f);
    LNV_CHECK_EQ_U64(st.font.weight, 700u);
    LNV_CHECK_EQ_U64(st.font.style, LNV_FONT_STYLE_ITALIC);
    LNV_CHECK(st.font.family != NULL && strcmp(st.font.family, "One, Two") == 0);
    LNV_CHECK(st.lang != NULL && strcmp(st.lang, "de") == 0);
    LNV_CHECK_EQ_U64(st.feature_count, 2u);
    if (st.feature_count == 2u) LNV_CHECK(st.features[0].tag == LNV_FONT_TAG('t', 'n', 'u', 'm') && st.features[1].value == 2u);

    /* The color is in the style, and no reason for another layout. */
    LNV_CHECK_OK(lnv_node_set_color(f.ui, outer, LNV_PROP_FOREGROUND, lnv_color8(1u, 2u, 3u, 200u)));
    pk_step(&f);
    LNV_CHECK_OK(lnv_node_text_style(f.ui, inner, &st, &key));
    LNV_CHECK(st.color.r == 1u && st.color.g == 2u && st.color.b == 3u && st.color.a == 200u);
    LNV_CHECK_EQ_U64(key, was);

    /* Other fonts, other pixels. */
    LNV_CHECK_OK(lnv_ui_set_fonts(f.ui, NULL));
    pk_step(&f);
    key = kt_key_(f.ui, inner);
    LNV_CHECK(key != was);
    LNV_CHECK(lnv_ui_fonts(f.ui) == NULL);
    was = key;
    for (step = 1; step >= 0; --step) {
        f.t += LNV_NS_PER_MS;
        fi.time_ns = f.t;
        fi.content_scale = scales[step];
        LNV_CHECK_OK(lnv_ui_begin_frame(f.ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(f.ui));
        LNV_CHECK(lnv_node_content_scale(f.ui, inner) == scales[step]);
        LNV_CHECK_EQ_INT(lnv_ui_time_ns(f.ui), f.t);
        LNV_CHECK_EQ_INT(kt_key_(f.ui, inner) == was, step == 0);
    }

    /* Two families that are the same when put together with the language, and nothing of all that: the first key again. */
    LNV_CHECK_OK(lnv_node_set_string(f.ui, outer, LNV_PROP_FONT_FAMILY, "One, Twod"));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, outer, LNV_PROP_LANG, "e"));
    pk_step(&f);
    LNV_CHECK(kt_key_(f.ui, inner) != was);
    LNV_CHECK_OK(lnv_ui_set_fonts(f.ui, f.fc));
    LNV_CHECK_OK(lnv_node_clear(f.ui, outer, LNV_PROP_FONT_SIZE));
    LNV_CHECK_OK(lnv_node_clear(f.ui, outer, LNV_PROP_FONT_WEIGHT));
    LNV_CHECK_OK(lnv_node_clear(f.ui, outer, LNV_PROP_FONT_STYLE));
    LNV_CHECK_OK(lnv_node_clear(f.ui, outer, LNV_PROP_FONT_FAMILY));
    LNV_CHECK_OK(lnv_node_clear(f.ui, outer, LNV_PROP_LANG));
    LNV_CHECK_OK(lnv_node_clear(f.ui, outer, LNV_PROP_LETTER_SPACING));
    LNV_CHECK_OK(lnv_node_clear(f.ui, outer, LNV_PROP_FONT_FEATURES));
    pk_step(&f);
    LNV_CHECK_EQ_U64(kt_key_(f.ui, inner), kt_key_(f.ui, lnv_ui_root(f.ui)));
    /* A family of that name, or a language: not the same. */
    LNV_CHECK_OK(lnv_node_set_string(f.ui, outer, LNV_PROP_FONT_FAMILY, "de"));
    pk_step(&f);
    key = kt_key_(f.ui, inner);
    LNV_CHECK_OK(lnv_node_clear(f.ui, outer, LNV_PROP_FONT_FAMILY));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, outer, LNV_PROP_LANG, "de"));
    pk_step(&f);
    LNV_CHECK_OK(lnv_node_text_style(f.ui, inner, &st, NULL));
    LNV_CHECK(st.font.family == NULL && st.lang != NULL && kt_key_(f.ui, inner) != key);
    LNV_CHECK_OK(lnv_node_clear(f.ui, outer, LNV_PROP_LANG));
    pk_step(&f);
    LNV_CHECK(kt_key_(f.ui, inner) != first); /* these fonts were set again: they count as others */
    pk_close(&f);
}

static struct {
    LnvNode node[3];        /* in the main window, in the other one, in a popup of the main one */
    float seen[2][3];       /* [who asks][about which] */
    uint64_t key[2][3];
    uint32_t asked[2];
} g_kt_win;

static LnvMeasureResult kt_win_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    const int me = self->node.id == g_kt_win.node[1].id;
    LnvMeasureResult r;
    int i;
    LNV_UNUSED(c);
    g_kt_win.asked[me]++;
    for (i = 0; i < 3; ++i) {
        g_kt_win.seen[me][i] = lnv_node_content_scale(self->ui, g_kt_win.node[i]);
        g_kt_win.key[me][i] = kt_key_(self->ui, g_kt_win.node[i]);
    }
    r.size = lnv_vec2(10.0f, 10.0f);
    r.baseline = NAN;
    return r;
}

/* Two windows with other pixels: the answer is about the node, whoever asks, and also while the other one is laid out. */
static void test_kit_two_windows(void)
{
    static LnvWidgetCallbacks cb;
    PkUi f;
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId id = 0u;
    LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvPopupDesc pop = lnv_popup_desc_default();
    LnvViewportId vp = 0u;
    LnvNode alone = {0u};
    int i, k;
    if (!pk_open(&f, false)) return;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f.ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    memset(&g_kt_win, 0, sizeof(g_kt_win));
    cb = lnv_widget_callbacks_init();
    cb.measure = kt_win_measure_;
    d.name = "KtWin";
    d.callbacks = &cb;
    LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, &id));
    for (i = 0; i < 3; ++i) LNV_REQUIRE(lnv_node_create(f.ui, id, &g_kt_win.node[i]) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, id, &alone) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), g_kt_win.node[0]));
    m.width = 200.0f;
    m.height = 150.0f;
    m.content_scale = 2.0f;
    LNV_REQUIRE(lnv_ui_viewport_create_(f.ui, g_kt_win.node[1], "Two", lnv_rect(0.0f, 0.0f, 200.0f, 150.0f), &m, &vp) == LNV_OK);
    pop.content = g_kt_win.node[2];
    LNV_CHECK_OK(lnv_ui_open_popup(f.ui, &pop));
    f.t += LNV_NS_PER_MS;
    fi.time_ns = f.t;
    fi.content_scale = 1.25f;
    LNV_CHECK_OK(lnv_ui_begin_frame(f.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(f.ui));
    LNV_CHECK(g_kt_win.asked[0] > 0u && g_kt_win.asked[1] > 0u);
    for (i = 0; i < 2; ++i) {
        for (k = 0; k < 3; ++k) {
            LNV_CHECK(g_kt_win.seen[i][k] == (k != 1 ? 1.25f : 2.0f));
            LNV_CHECK_EQ_U64(g_kt_win.key[i][k], g_kt_win.key[1 - i][k]);
        }
        LNV_CHECK(lnv_node_content_scale(f.ui, g_kt_win.node[i]) == (i == 0 ? 1.25f : 2.0f));
        LNV_CHECK_EQ_U64(kt_key_(f.ui, g_kt_win.node[i]), g_kt_win.key[0][i]);
    }
    LNV_CHECK(g_kt_win.key[0][0] != g_kt_win.key[0][1]);
    LNV_CHECK(lnv_node_content_scale(f.ui, alone) == 1.25f); /* in no window */
    lnv_node_destroy(f.ui, alone);
    LNV_CHECK_OK(lnv_ui_viewport_destroy_(f.ui, vp, false));
    pk_close(&f);
}

/* A font feature is an entry in a table. When there is no memory for it, the rest of the style is there all the same. */
static void test_kit_text_style_out_of_memory(void)
{
    int64_t step;
    int lost = 0;
    bool done = false;
    for (step = 0; step < 60 && !done; ++step) {
        PkUi f;
        LnvTextStyle st;
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();
        LnvResult r;
        uint64_t key = 0u;
        if (!pk_open(&f, false)) return;
        LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f.ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &f.node) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), f.node));
        pk_step(&f);
        f.t += LNV_NS_PER_MS;
        fi.time_ns = f.t;
        LNV_CHECK_OK(lnv_ui_begin_frame(f.ui, &fi));
        lnv_tracking_allocator_fail_after(&f.tr, step);
        done = lnv_node_set_float(f.ui, f.node, LNV_PROP_LETTER_SPACING, 2.0f) == LNV_OK &&
               lnv_node_set_string(f.ui, f.node, LNV_PROP_FONT_FEATURES, "tnum") == LNV_OK && lnv_ui_update(f.ui) == LNV_OK;
        r = lnv_node_text_style(f.ui, f.node, &st, &key);
        lnv_tracking_allocator_fail_after(&f.tr, -1);
        LNV_CHECK(st.features == NULL || st.feature_count == 1u);
        if (r == LNV_ERR_OUT_OF_MEMORY) {
            lost++;
            LNV_CHECK(st.features == NULL && st.feature_count == 0u && st.letter_spacing == 2.0f && st.size > 0.0f && key != 0u);
        } else {
            LNV_CHECK_OK(r);
            if (done) LNV_CHECK_EQ_U64(st.feature_count, 1u);
        }
        pk_close(&f);
    }
    LNV_CHECK(done && lost > 0);

    /* Whitespace-only fontFeatures has no features to lose when text_ext falls back to LOST (KI-1278). */
    {
        PkUi f;
        LnvTextStyle st;
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();
        LnvNode sib = {0u};
        uint64_t key = 0u;
        uint32_t k;
        if (!pk_open(&f, false)) return;
        LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f.ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &f.node) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), f.node));
        LNV_CHECK_OK(lnv_node_set_float(f.ui, f.node, LNV_PROP_LETTER_SPACING, 1.0f));
        LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_FONT_FEATURES, "   "));
        /* Keep f.node's initial entry refcounted and fill the initial text_exts capacity so growing hits OOM. */
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &sib) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), sib));
        LNV_CHECK_OK(lnv_node_set_float(f.ui, sib, LNV_PROP_LETTER_SPACING, 1.0f));
        LNV_CHECK_OK(lnv_node_set_string(f.ui, sib, LNV_PROP_FONT_FEATURES, "   "));
        pk_step(&f);
        for (k = 0u; f.ui->text_exts.count < f.ui->text_exts.cap && k < 16u; ++k) {
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &sib) == LNV_OK);
            LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), sib));
            LNV_CHECK_OK(lnv_node_set_float(f.ui, sib, LNV_PROP_LETTER_SPACING, 10.0f + (float)k));
            pk_step(&f);
        }
        LNV_CHECK_EQ_U64(f.ui->text_exts.count, f.ui->text_exts.cap);
        f.t += LNV_NS_PER_MS;
        fi.time_ns = f.t;
        LNV_CHECK_OK(lnv_ui_begin_frame(f.ui, &fi));
        lnv_tracking_allocator_fail_after(&f.tr, 0);
        LNV_CHECK_OK(lnv_node_set_float(f.ui, f.node, LNV_PROP_LETTER_SPACING, 2.0f));
        (void)lnv_ui_update(f.ui);
        lnv_tracking_allocator_fail_after(&f.tr, -1);
        LNV_CHECK_EQ_U64(lnv_ui_get_node_(f.ui, f.node)->layout_cache.text_ext, LNV_UI_TEXT_EXT_LOST);
        LNV_CHECK_EQ_INT(lnv_node_text_style(f.ui, f.node, &st, &key), LNV_OK);
        LNV_CHECK(st.features == NULL && st.feature_count == 0u && st.letter_spacing == 2.0f && key != 0u);
        pk_close(&f);
    }
}

/* The theme of the node, of the nearest above it, of the UI. In a popup it is that of what the popup belongs to. */
static void test_kit_theme_token(void)
{
    static const LnvColor8 red = {200u, 0u, 0u, 255u}, blue = {0u, 0u, 200u, 255u};
    PkUi f;
    LnvThemeToken tok;
    LnvThemeDesc td = lnv_theme_desc_default();
    LnvTheme *own = NULL, *of_ui = NULL;
    LnvPopupDesc pd = lnv_popup_desc_default();
    LnvNode outer = {0u}, inner = {0u}, pop = {0u};
    LnvValue v;
    if (!pk_open(&f, false)) return;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f.ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    memset(&tok, 0, sizeof(tok));
    tok.name = "kit.mark";
    tok.value.type = LNV_VALUE_COLOR;
    tok.value.u.color = red;
    td.tokens = &tok;
    td.token_count = 1u;
    LNV_REQUIRE(lnv_theme_create(f.ctx, &td, &own) == LNV_OK);
    tok.value.u.color = blue;
    LNV_REQUIRE(lnv_theme_create(f.ctx, &td, &of_ui) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &outer) == LNV_OK && lnv_node_create(f.ui, LNV_WIDGET_PANEL, &inner) == LNV_OK &&
                lnv_node_create(f.ui, LNV_WIDGET_PANEL, &pop) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), outer));
    LNV_CHECK_OK(lnv_node_append(f.ui, outer, inner));
    pk_step(&f);
    LNV_CHECK_EQ_INT(lnv_node_theme_token(f.ui, inner, "kit.mark", &v), LNV_ERR_NOT_FOUND);
    pk_step(&f);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
    LNV_CHECK_OK(lnv_ui_set_theme(f.ui, of_ui));
    LNV_CHECK(lnv_ui_needs_frame(f.ui, NULL)); /* so it is drawn again */
    LNV_CHECK_OK(lnv_node_theme_token(f.ui, inner, "kit.mark", &v));
    LNV_CHECK(v.type == LNV_VALUE_COLOR && v.u.color.b == 200u);
    LNV_CHECK_OK(lnv_node_set_theme(f.ui, outer, own));
    LNV_CHECK_OK(lnv_node_theme_token(f.ui, inner, "kit.mark", &v));
    LNV_CHECK(v.u.color.r == 200u);
    LNV_CHECK_OK(lnv_node_theme_token(f.ui, lnv_ui_root(f.ui), "kit.mark", &v));
    LNV_CHECK(v.u.color.b == 200u);
    pd.content = pop;
    pd.anchor = inner;
    LNV_CHECK_OK(lnv_ui_open_popup(f.ui, &pd));
    pk_step(&f);
    LNV_CHECK_OK(lnv_node_theme_token(f.ui, pop, "kit.mark", &v));
    LNV_CHECK(v.u.color.r == 200u);
    lnv_ui_close_popup(f.ui, pop);
    lnv_node_destroy(f.ui, pop);
    lnv_theme_release(own);
    lnv_theme_release(of_ui);
    pk_close(&f);
}

/* The host does what it says, and cannot change the UI meanwhile: the widget that asks is in the middle of something. */
static void test_kit_clipboard(void)
{
    PkUi f;
    LnvStrBuf sb;
    if (!pk_open(&f, false)) return;
    kt_clip_host_(&f);
    g_kt_clip.ui = f.ui;
    lnv_strbuf_init(&sb, f.ui->alloc);
    LNV_CHECK_OK(lnv_ui_set_clipboard_text(f.ui, "gr\xC3\xBCn"));
    LNV_CHECK_OK(lnv_strbuf_append_cstr(&sb, "> "));
    LNV_CHECK_OK(lnv_ui_get_clipboard_text(f.ui, &sb));
    LNV_CHECK(strcmp(lnv_strbuf_cstr(&sb), "> gr\xC3\xBCn") == 0);
    LNV_CHECK_OK(lnv_ui_set_clipboard_text(f.ui, ""));
    LNV_CHECK_OK(lnv_ui_get_clipboard_text(f.ui, &sb));
    LNV_CHECK(strcmp(lnv_strbuf_cstr(&sb), "> gr\xC3\xBCn") == 0);
    g_kt_clip.r = LNV_ERR_BUSY;
    LNV_CHECK_EQ_INT(lnv_ui_set_clipboard_text(f.ui, "a"), LNV_ERR_BUSY);
    LNV_CHECK_EQ_INT(lnv_ui_get_clipboard_text(f.ui, &sb), LNV_ERR_BUSY);
    LNV_CHECK_EQ_U64(f.ui->callback_depth + f.ui->read_only_depth, 0u);
    f.ui->host.get_clipboard_text = NULL;
    LNV_CHECK_EQ_INT(lnv_ui_get_clipboard_text(f.ui, &sb), LNV_ERR_UNSUPPORTED);
    f.ui->host.set_clipboard_text = NULL;
    LNV_CHECK_EQ_INT(lnv_ui_set_clipboard_text(f.ui, "a"), LNV_ERR_UNSUPPORTED);
    lnv_strbuf_destroy(&sb);
    pk_close(&f);
}

static void test_kit_widget_user(void)
{
    PkUi f;
    int a = 0, c = 0;
    LnvWidgetClassId ids[3];
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    if (!pk_open(&f, false)) return;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f.ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    d.name = "KtA";
    d.base = "Panel";
    d.user = &a;
    LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, &ids[0]));
    d.name = "KtB";
    d.base = "KtA";
    d.user = NULL;
    LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, &ids[1]));
    d.name = "KtC";
    d.base = "KtB";
    d.user = &c;
    LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, &ids[2]));
    LNV_CHECK(lnv_ui_widget_user(f.ui, ids[0]) == &a);
    LNV_CHECK(lnv_ui_widget_user(f.ui, ids[1]) == &a);
    LNV_CHECK(lnv_ui_widget_user(f.ui, ids[2]) == &c);
    LNV_CHECK(lnv_ui_widget_user(f.ui, LNV_WIDGET_PANEL) == NULL);
    pk_close(&f);
}

/* ==== Timers ================================================================================= */

static struct {
    char log[256];                      /* "A1 B0 ": which class has heard of which timer */
    void (*then)(const LnvWidgetSelf *self, uint32_t id); /* in the class above */
    uint32_t takes;                     /* the ids for which the class above returns true: a bit each */
} g_kt_tm;

static void kt_tm_note_(char who, const LnvUiEvent *e)
{
    const size_t len = strlen(g_kt_tm.log);
    LNV_CHECK(e->args != NULL);
    if (e->args == NULL) return;
    snprintf(g_kt_tm.log + len, sizeof(g_kt_tm.log) - len, "%c%u ", who, (unsigned)((const LnvTimerEventArgs *)e->args)->id);
}
static bool kt_tm_below_(const LnvWidgetSelf *self, LnvUiEvent *e)
{
    LNV_UNUSED(self);
    if (e->type == LNV_UI_EVENT_TIMER) kt_tm_note_('A', e);
    return false;
}
static bool kt_tm_above_(const LnvWidgetSelf *self, LnvUiEvent *e)
{
    uint32_t id;
    if (e->type != LNV_UI_EVENT_TIMER) return false;
    kt_tm_note_('B', e);
    id = ((const LnvTimerEventArgs *)e->args)->id;
    if (g_kt_tm.then != NULL) g_kt_tm.then(self, id);
    return id < 32u && (g_kt_tm.takes & (1u << id)) != 0u;
}

/* A node of a class with timers that extends another one with timers. */
static bool kt_tm_open_(PkUi *f, LnvWidgetSelf *self)
{
    static LnvWidgetCallbacks below, above;
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId id = 0u;
    memset(&g_kt_tm, 0, sizeof(g_kt_tm));
    if (!pk_open(f, false)) return false;
    below = lnv_widget_callbacks_init();
    below.event = kt_tm_below_;
    above = lnv_widget_callbacks_init();
    above.event = kt_tm_above_;
    d.name = "KtBelow";
    d.callbacks = &below;
    d.state_size = 4u;
    LNV_CHECK_OK(lnv_ui_register_widget(f->ui, &d, NULL));
    d.name = "KtAbove";
    d.base = "KtBelow";
    d.callbacks = &above;
    d.flags = LNV_WIDGET_CLASS_EXTENDS_BASE;
    LNV_CHECK_OK(lnv_ui_register_widget(f->ui, &d, &id));
    LNV_CHECK_OK(lnv_node_create(f->ui, id, &f->node));
    LNV_CHECK_OK(lnv_node_append(f->ui, lnv_ui_root(f->ui), f->node));
    pk_step(f);
    memset(self, 0, sizeof(*self));
    self->ui = f->ui;
    self->node = f->node;
    return true;
}
static void kt_tm_logged_(PkUi *f, int steps, const char *want, int line)
{
    while (steps-- > 0) pk_step(f);
    if (strcmp(g_kt_tm.log, want) != 0) {
        printf("line %d: '%s' instead of '%s'\n", line, g_kt_tm.log, want);
        LNV_CHECK(false);
    }
    g_kt_tm.log[0] = '\0';
}
#define KT_TM_LOGGED(steps, want) kt_tm_logged_(&f, steps, want, __LINE__)

static void test_kit_timers(void)
{
    PkUi f;
    LnvWidgetSelf self, gone;
    int64_t deadline = INT64_MAX;
    LnvNode other = {0u};
    if (!kt_tm_open_(&f, &self)) return;
    g_kt_tm.takes = 1u << 1;
    /* Three at once, each on its own; what one class does not take, the one below sees. A step is 1 ms. */
    LNV_CHECK_OK(lnv_widget_set_timer(&self, 1u, f.t + 3 * LNV_NS_PER_MS));
    LNV_CHECK_OK(lnv_widget_set_timer(&self, LNV_WIDGET_TIMER_ID_MAX, f.t + 2 * LNV_NS_PER_MS));
    lnv_widget_request_timer(&self, f.t + 4 * LNV_NS_PER_MS);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, &deadline));
    LNV_CHECK_EQ_INT(deadline, f.t + 2 * LNV_NS_PER_MS);
    KT_TM_LOGGED(1, "");
    KT_TM_LOGGED(1, "B65535 A65535 ");
    KT_TM_LOGGED(1, "B1 ");
    KT_TM_LOGGED(1, "B0 A0 ");
    KT_TM_LOGGED(5, "");

    /* Moved to later and to sooner; the plain one only goes to sooner, as before. */
    LNV_CHECK_OK(lnv_widget_set_timer(&self, 1u, f.t + LNV_NS_PER_MS));
    lnv_widget_request_timer(&self, f.t + 2 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_widget_set_timer(&self, 1u, f.t + 3 * LNV_NS_PER_MS));
    lnv_widget_request_timer(&self, f.t + 9 * LNV_NS_PER_MS);
    KT_TM_LOGGED(2, "B0 A0 ");
    LNV_CHECK_OK(lnv_widget_set_timer(&self, 1u, f.t + 50 * LNV_NS_PER_MS));
    LNV_CHECK_OK(lnv_widget_set_timer(&self, 1u, f.t)); /* now is the next frame */
    LNV_CHECK(lnv_ui_needs_frame(f.ui, NULL));
    KT_TM_LOGGED(1, "B1 ");
    KT_TM_LOGGED(60, "");

    /* Cancelled: that one and no other, also not of another node; none, and no timer of the plain sort. */
    LNV_REQUIRE(lnv_node_create(f.ui, lnv_node_widget(f.ui, f.node), &other) == LNV_OK);
    gone = self;
    gone.node = other;
    LNV_CHECK_OK(lnv_widget_set_timer(&gone, 1u, f.t + LNV_NS_PER_MS));
    LNV_CHECK_OK(lnv_widget_set_timer(&self, 1u, f.t + LNV_NS_PER_MS));
    LNV_CHECK_OK(lnv_widget_set_timer(&self, 2u, f.t + LNV_NS_PER_MS));
    lnv_widget_request_timer(&self, f.t + LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(f.ui->timers.count, 4u);
    lnv_widget_cancel_timer(&self, 1u);
    LNV_CHECK_EQ_U64(f.ui->timers.count, 3u);
    lnv_widget_cancel_timer(&self, 1u);
    lnv_widget_cancel_timer(&self, 7u);
    lnv_widget_cancel_timer(&self, 0u);
    lnv_widget_cancel_timer(NULL, 1u);
    LNV_CHECK_EQ_U64(f.ui->timers.count, 3u);
    lnv_node_destroy(f.ui, other);
    LNV_CHECK_EQ_U64(f.ui->timers.count, 2u); /* gone with the node */
    pk_step(&f); /* both are due: nobody promises which one is first */
    LNV_CHECK(strcmp(g_kt_tm.log, "B0 A0 B2 A2 ") == 0 || strcmp(g_kt_tm.log, "B2 A2 B0 A0 ") == 0);
    g_kt_tm.log[0] = '\0';

    LNV_CHECK_EQ_INT(lnv_widget_set_timer(NULL, 1u, 0), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_widget_set_timer(&self, 0u, 0), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_widget_set_timer(&self, LNV_WIDGET_TIMER_ID_MAX + 1u, 0), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_widget_set_timer(&gone, 1u, 0), LNV_ERR_STALE_HANDLE);
    lnv_widget_cancel_timer(&gone, 1u);
    LNV_CHECK_EQ_U64(f.ui->timers.count, 0u);
    lnv_vec_destroy(&f.ui->timers); /* so that there is no room for one */
    lnv_vec_init(&f.ui->timers, f.ui->alloc, sizeof(LnvUiTimerEntry_), LNV_ALIGNOF(LnvUiTimerEntry_));
    lnv_tracking_allocator_fail_after(&f.tr, 0);
    LNV_CHECK_EQ_INT(lnv_widget_set_timer(&self, 1u, 0), LNV_ERR_OUT_OF_MEMORY);
    lnv_tracking_allocator_fail_after(&f.tr, -1);
    KT_TM_LOGGED(2, "");
    pk_close(&f);
}

static void kt_tm_again_(const LnvWidgetSelf *self, uint32_t id)
{
    if (id == 1u) LNV_CHECK_OK(lnv_widget_set_timer(self, 1u, lnv_ui_time_ns(self->ui)));
}
static void kt_tm_drop_other_(const LnvWidgetSelf *self, uint32_t id)
{
    lnv_widget_cancel_timer(self, 3u - id);
}
static void kt_tm_gone_(const LnvWidgetSelf *self, uint32_t id)
{
    LNV_UNUSED(id);
    lnv_node_destroy(self->ui, self->node);
    LNV_CHECK_EQ_INT(lnv_widget_set_timer(self, 1u, 0), LNV_ERR_STALE_HANDLE);
    lnv_widget_cancel_timer(self, 2u);
}

/* What a handler does with the timers. */
static void test_kit_timers_in_a_handler(void)
{
    PkUi f;
    LnvWidgetSelf self;
    if (!kt_tm_open_(&f, &self)) return;
    g_kt_tm.takes = 0xFFu;
    /* Again at once: with the next frame, not for ever in this one. */
    g_kt_tm.then = kt_tm_again_;
    LNV_CHECK_OK(lnv_widget_set_timer(&self, 1u, f.t));
    KT_TM_LOGGED(1, "B1 ");
    KT_TM_LOGGED(2, "B1 B1 ");
    lnv_widget_cancel_timer(&self, 1u);
    KT_TM_LOGGED(1, "");
    /* Two are due, and the first cancels the second. */
    g_kt_tm.then = kt_tm_drop_other_;
    LNV_CHECK_OK(lnv_widget_set_timer(&self, 1u, f.t));
    LNV_CHECK_OK(lnv_widget_set_timer(&self, 2u, f.t));
    pk_step(&f);
    LNV_CHECK(strcmp(g_kt_tm.log, "B1 ") == 0 || strcmp(g_kt_tm.log, "B2 ") == 0);
    g_kt_tm.log[0] = '\0';
    KT_TM_LOGGED(2, "");
    /* The widget goes: with it its other timer, and the class below hears nothing. */
    g_kt_tm.then = kt_tm_gone_;
    g_kt_tm.takes = 0u;
    LNV_CHECK_OK(lnv_widget_set_timer(&self, 1u, f.t + 5));
    LNV_CHECK_OK(lnv_widget_set_timer(&self, 2u, f.t + 1000 * LNV_NS_PER_MS));
    KT_TM_LOGGED(1, "B1 ");
    LNV_CHECK_EQ_U64(f.ui->timers.count, 0u);
    pk_close(&f);
}

/* ==== Layout again, and parts of a widget ==================================================== */

static struct {
    uint32_t measured, arranged;
    LnvVec2 size;
    LnvNode parts[2];           /* made in `init` */
    int count;                  /* of them; negative: `init` fails after them */
    LnvResult appended;
} g_kt_pt;

static LnvResult kt_pt_init_(const LnvWidgetSelf *self)
{
    int i;
    const int count = g_kt_pt.count < 0 ? -g_kt_pt.count : g_kt_pt.count;
    for (i = 0; i < count; ++i) {
        LnvResult r = lnv_node_create(self->ui, LNV_WIDGET_PANEL, &g_kt_pt.parts[i]);
        if (r == LNV_OK) {
            r = lnv_widget_append_internal(self, g_kt_pt.parts[i]);
            if (r != LNV_OK) lnv_node_destroy(self->ui, g_kt_pt.parts[i]);
        }
        if (r != LNV_OK) return r;
    }
    return g_kt_pt.count < 0 ? LNV_ERR_IO : LNV_OK;
}
static LnvMeasureResult kt_pt_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvMeasureResult r;
    LnvNode ch;
    g_kt_pt.measured++;
    for (ch = lnv_node_first_child(self->ui, self->node); ch.id != 0u; ch = lnv_node_next_sibling(self->ui, ch)) {
        (void)lnv_widget_measure_child(self, ch, c);
    }
    r.size = g_kt_pt.size;
    r.baseline = NAN;
    return r;
}
static void kt_pt_arrange_(const LnvWidgetSelf *self, LnvRect box)
{
    LnvNode ch;
    float x = 0.0f;
    LNV_UNUSED(box);
    g_kt_pt.arranged++;
    for (ch = lnv_node_first_child(self->ui, self->node); ch.id != 0u; ch = lnv_node_next_sibling(self->ui, ch)) {
        lnv_widget_arrange_child(self, ch, lnv_rect(x, 0.0f, 10.0f, 10.0f));
        x += 10.0f;
    }
}
static LnvWidgetClassId kt_pt_class_(LnvUi *ui, const char *name, LnvWidgetContent content)
{
    static LnvWidgetCallbacks cb;
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId id = 0u;
    cb = lnv_widget_callbacks_init();
    cb.init = kt_pt_init_;
    cb.measure = kt_pt_measure_;
    cb.arrange = kt_pt_arrange_;
    d.name = name;
    d.content = content;
    d.callbacks = &cb;
    LNV_CHECK_OK(lnv_ui_register_widget(ui, &d, &id));
    return id;
}
static void kt_pt_open_(PkUi *f)
{
    memset(&g_kt_pt, 0, sizeof(g_kt_pt));
    g_kt_pt.size = lnv_vec2(40.0f, 20.0f);
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
}

static void test_kit_invalidate_layout(void)
{
    PkUi f;
    LnvNode row = {0u}, next = {0u};
    if (!pk_open(&f, false)) return;
    kt_pt_open_(&f);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_ROW, &row) == LNV_OK && lnv_node_create(f.ui, LNV_WIDGET_PANEL, &next) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, kt_pt_class_(f.ui, "KtSized", LNV_CONTENT_NONE), &f.node) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), row));
    LNV_CHECK_OK(lnv_node_append(f.ui, row, f.node));
    LNV_CHECK_OK(lnv_node_append(f.ui, row, next));
    pk_step(&f);
    pk_step(&f);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
    LNV_CHECK(lnv_node_window_bounds(f.ui, next).x == 40.0f);
    g_kt_pt.measured = g_kt_pt.arranged = 0u;
    g_kt_pt.size = lnv_vec2(70.0f, 20.0f);
    pk_step(&f);
    LNV_CHECK_EQ_U64(g_kt_pt.measured, 0u); /* nobody knows yet */
    lnv_node_invalidate_layout(f.ui, f.node);
    LNV_CHECK(lnv_ui_needs_frame(f.ui, NULL));
    pk_step(&f);
    LNV_CHECK(g_kt_pt.measured > 0u && g_kt_pt.arranged > 0u);
    LNV_CHECK(lnv_node_window_bounds(f.ui, next).x == 70.0f);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
    g_kt_pt.measured = g_kt_pt.arranged = 0u;
    lnv_node_invalidate_layout(f.ui, f.node); /* the same size: arranged again all the same */
    pk_step(&f);
    LNV_CHECK(g_kt_pt.measured > 0u && g_kt_pt.arranged > 0u);
    lnv_node_destroy(f.ui, f.node);
    pk_step(&f);
    lnv_node_invalidate_layout(f.ui, f.node);
    lnv_node_invalidate_layout(NULL, f.node);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
    pk_close(&f);
}

/* A class that takes no children, or one, has parts besides. */
static void test_kit_parts(void)
{
    static const LnvWidgetContent content[] = {LNV_CONTENT_NONE, LNV_CONTENT_SINGLE, LNV_CONTENT_MULTIPLE};
    static const char *const names[] = {"KtNone", "KtSingle", "KtMultiple"};
    int i;
    for (i = 0; i < 3; ++i) {
        PkUi f;
        LnvNode kid[2] = {{0u}, {0u}}, parts[2], other = {0u};
        LnvWidgetSelf self;
        LnvWidgetClassId id;
        if (!pk_open(&f, false)) return;
        kt_pt_open_(&f);
        id = kt_pt_class_(f.ui, names[i], content[i]);
        g_kt_pt.count = 2;
        LNV_REQUIRE(lnv_node_create(f.ui, id, &f.node) == LNV_OK);
        memcpy(parts, g_kt_pt.parts, sizeof(parts));
        g_kt_pt.count = 0;
        LNV_REQUIRE(lnv_node_create(f.ui, id, &other) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), f.node));
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &kid[0]) == LNV_OK && lnv_node_create(f.ui, LNV_WIDGET_PANEL, &kid[1]) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_node_append(f.ui, f.node, kid[0]), i == 0 ? LNV_ERR_INVALID_ARGUMENT : LNV_OK);
        LNV_CHECK_EQ_INT(lnv_node_append(f.ui, f.node, kid[1]), i < 2 ? LNV_ERR_INVALID_ARGUMENT : LNV_OK);
        LNV_CHECK_EQ_U64(lnv_node_child_count(f.ui, f.node), (uint32_t)(2 + i));
        pk_step(&f);
        LNV_CHECK(lnv_node_first_child(f.ui, f.node).id == parts[0].id);
        LNV_CHECK(lnv_node_window_bounds(f.ui, parts[1]).x == 10.0f && lnv_node_window_bounds(f.ui, parts[1]).w == 10.0f);

        /* Another order among them: it stays a part, and there is still room for one child or none. */
        LNV_CHECK_OK(lnv_node_insert_before(f.ui, f.node, parts[1], parts[0]));
        LNV_CHECK(lnv_node_first_child(f.ui, f.node).id == parts[1].id);
        LNV_CHECK_OK(lnv_node_append(f.ui, f.node, parts[1]));
        LNV_CHECK_EQ_U64(lnv_node_child_count(f.ui, f.node), (uint32_t)(2 + i));
        if (i == 1) {
            LNV_CHECK_OK(lnv_node_detach(f.ui, kid[0]));
            LNV_CHECK_OK(lnv_node_append(f.ui, f.node, kid[1]));
            LNV_CHECK_EQ_INT(lnv_node_append(f.ui, f.node, kid[0]), LNV_ERR_INVALID_ARGUMENT);
        }

        /* Taken out it is a part no more. */
        LNV_CHECK_OK(lnv_node_detach(f.ui, parts[1]));
        LNV_CHECK_EQ_INT(lnv_node_append(f.ui, other, parts[1]), i == 0 ? LNV_ERR_INVALID_ARGUMENT : LNV_OK);
        if (i == 1) LNV_CHECK_EQ_INT(lnv_node_append(f.ui, other, parts[0]), LNV_ERR_INVALID_ARGUMENT);

        /* A child can become one, and then there is room again. */
        memset(&self, 0, sizeof(self));
        self.ui = f.ui;
        self.node = other;
        LNV_CHECK_OK(lnv_widget_append_internal(&self, parts[1]));
        LNV_CHECK_OK(lnv_widget_append_internal(&self, parts[0])); /* also from another parent */
        if (i == 1) LNV_CHECK_OK(lnv_node_append(f.ui, other, kid[0]));
        LNV_CHECK_EQ_U64(lnv_node_child_count(f.ui, other), i == 1 ? 3u : 2u);
        pk_step(&f);
        lnv_node_destroy(f.ui, other);
        LNV_CHECK(!lnv_node_is_valid(f.ui, parts[0]) && !lnv_node_is_valid(f.ui, parts[1]));
        if (kid[0].id != 0u && lnv_node_is_valid(f.ui, kid[0])) lnv_node_destroy(f.ui, kid[0]);
        if (lnv_node_is_valid(f.ui, kid[1])) lnv_node_destroy(f.ui, kid[1]);
        pk_step(&f);
        pk_close(&f);
    }
}

static void test_kit_parts_refused(void)
{
    static const char *const bases[] = {"ListView", "ScrollView", "TabView", "TableView", "TreeView"};
    PkUi f;
    LnvWidgetSelf self;
    LnvNode kid = {0u}, deep = {0u}, up = {0u};
    LnvPopupDesc pd = lnv_popup_desc_default();
    LnvWidgetClassId id;
    LnvResult r = LNV_OK;
    size_t i;
    if (!pk_open(&f, false)) return;
    kt_pt_open_(&f);
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f.ui, LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO));
    id = kt_pt_class_(f.ui, "KtPart", LNV_CONTENT_NONE);
    LNV_REQUIRE(lnv_node_create(f.ui, id, &f.node) == LNV_OK && lnv_node_create(f.ui, LNV_WIDGET_PANEL, &kid) == LNV_OK);
    memset(&self, 0, sizeof(self));
    self.ui = f.ui;
    self.node = f.node;
    LNV_CHECK_EQ_INT(lnv_widget_append_internal(NULL, kid), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_widget_append_internal(&self, f.node), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_widget_append_internal(&self, lnv_ui_root(f.ui)), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(strstr(lnv_context_last_error(f.ctx), "lnv_widget_append_internal: ") != NULL);
    LNV_CHECK_OK(lnv_widget_append_internal(&self, kid));
    self.node = kid;
    LNV_CHECK_EQ_INT(lnv_widget_append_internal(&self, f.node), LNV_ERR_INVALID_ARGUMENT); /* a cycle */
    self.node = f.node;
    LNV_CHECK_OK(lnv_node_detach(f.ui, kid));
    pd.content = kid;
    pd.anchor = lnv_ui_root(f.ui);
    LNV_CHECK_OK(lnv_ui_open_popup(f.ui, &pd));
    LNV_CHECK_EQ_INT(lnv_widget_append_internal(&self, kid), LNV_ERR_PRECONDITION);
    lnv_ui_close_popup(f.ui, kid);
    self.node.id = 0u;
    LNV_CHECK_EQ_INT(lnv_widget_append_internal(&self, kid), LNV_ERR_STALE_HANDLE);
    self.node = f.node;
    lnv_node_destroy(f.ui, kid);
    LNV_CHECK_EQ_INT(lnv_widget_append_internal(&self, kid), LNV_ERR_STALE_HANDLE);

    /* Too deep. */
    up = f.node;
    for (i = 0u; i < 2u * LNV_UI_MAX_DEPTH && r == LNV_OK; ++i) {
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &deep) == LNV_OK);
        self.node = up;
        r = lnv_widget_append_internal(&self, deep);
        up = deep;
    }
    LNV_CHECK_EQ_INT(r, LNV_ERR_LIMIT_EXCEEDED);
    lnv_node_destroy(f.ui, deep);

    /* Rows, pages and content are no parts. */
    for (i = 0u; i < sizeof(bases) / sizeof(bases[0]); ++i) {
        LnvWidgetClassDesc d = lnv_widget_class_desc_default();
        LnvNode n = {0u}, part = {0u};
        char name[32];
        snprintf(name, sizeof(name), "KtOf%s", bases[i]);
        d.name = name;
        d.base = bases[i];
        LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, &id));
        LNV_REQUIRE(lnv_node_create(f.ui, id, &n) == LNV_OK && lnv_node_create(f.ui, LNV_WIDGET_PANEL, &part) == LNV_OK);
        self.node = n;
        LNV_CHECK_EQ_INT(lnv_widget_append_internal(&self, part), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_U64(lnv_node_child_count(f.ui, n), 0u);
        lnv_node_destroy(f.ui, n);
        lnv_node_destroy(f.ui, part);
    }
    lnv_node_destroy(f.ui, f.node);
    pk_close(&f);
}

/* `init` fails after it has made parts, or there is no memory in between: nothing is left. */
static void test_kit_parts_init_fails(void)
{
    int64_t step;
    bool done = false;
    PkUi f;
    LnvNode n = {0u};
    if (!pk_open(&f, false)) return;
    kt_pt_open_(&f);
    g_kt_pt.count = -2;
    LNV_CHECK_EQ_INT(lnv_node_create(f.ui, kt_pt_class_(f.ui, "KtFails", LNV_CONTENT_NONE), &n), LNV_ERR_IO);
    LNV_CHECK(!lnv_node_is_valid(f.ui, g_kt_pt.parts[0]) && !lnv_node_is_valid(f.ui, g_kt_pt.parts[1]));
    pk_step(&f);
    pk_close(&f);
    for (step = 0; step < 100 && !done; ++step) {
        LnvWidgetClassId id;
        LnvResult r;
        if (!pk_open(&f, false)) return;
        kt_pt_open_(&f);
        id = kt_pt_class_(f.ui, "KtParts", LNV_CONTENT_NONE);
        g_kt_pt.count = 2;
        lnv_tracking_allocator_fail_after(&f.tr, step);
        r = lnv_node_create(f.ui, id, &n);
        lnv_tracking_allocator_fail_after(&f.tr, -1);
        done = r == LNV_OK;
        if (!done) {
            LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
            LNV_CHECK(!lnv_node_is_valid(f.ui, g_kt_pt.parts[0]) && !lnv_node_is_valid(f.ui, g_kt_pt.parts[1]));
        } else {
            lnv_node_destroy(f.ui, n);
        }
        pk_close(&f);
    }
    LNV_CHECK(done);
}

/* The rest of the table of RFC-0043 §3.3. */
static void kt_do_(const LnvWidgetSelf *self, KtWhen_ when)
{
    LnvNode kid = {0u};
    const uint16_t dirty = lnv_ui_get_node_(self->ui, self->node) != NULL ? lnv_ui_get_node_(self->ui, self->node)->dirty : 0u;
    const bool any = KT_ANY(when);
    LNV_CHECK_EQ_INT(lnv_widget_set_timer(self, 9u, INT64_MAX), when == KT_FINI ? LNV_ERR_STALE_HANDLE : LNV_OK);
    lnv_widget_cancel_timer(self, 9u);
    if (when == KT_FINI) return;
    lnv_ui_get_node_(self->ui, self->node)->dirty = 0u;
    lnv_node_invalidate_layout(self->ui, self->node);
    LNV_CHECK_EQ_U64((lnv_ui_get_node_(self->ui, self->node)->dirty & LNV_UI_DIRTY_MEASURE) != 0u, any);
    lnv_ui_get_node_(self->ui, self->node)->dirty |= dirty;
    if (any) LNV_CHECK_OK(lnv_node_create(self->ui, LNV_WIDGET_PANEL, &kid));
    LNV_CHECK_EQ_INT(lnv_widget_append_internal(self, kid), any ? LNV_OK : LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_U64(lnv_node_child_count(self->ui, self->node), any ? 1u : 0u);
    if (any) lnv_node_destroy(self->ui, kid);
}

static void test_kit_do_everywhere(void)
{
    PkUi f;
    if (!pk_open(&f, true)) return;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f.ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    kt_everywhere_(&f, kt_do_);
    LNV_CHECK_EQ_U64(f.ui->timers.count, 0u);
    pk_close(&f);
}

/* A number of a part for each callback, so that every one has its own events. */
static bool kt_told_(const LnvUi *ui, LnvSemanticEventKind kind, uint32_t sub_id)
{
    size_t i;
    for (i = 0u; i < ui->sem_events.count; ++i) {
        const LnvUiSemEv_ *e = LNV_VEC_AT(&ui->sem_events, LnvUiSemEv_, i);
        if (e->kind == kind && e->id.sub_id == sub_id) return true;
    }
    return false;
}
static void kt_tell_(const LnvWidgetSelf *self, KtWhen_ when)
{
    const bool any = when <= KT_HIT || when == KT_APP || when == KT_ARRANGE;
    const uint32_t part = (uint32_t)when + 1u;
    lnv_node_semantics_changed(self->ui, self->node, part, LNV_SEM_CHANGE_VALUE);
    LNV_CHECK_EQ_INT(kt_told_(self->ui, LNV_SEM_EVENT_VALUE_CHANGED, part), any);
    lnv_node_semantic_states_changed(self->ui, self->node, part, LNV_SEM_STATE_SELECTED);
    /* For the states the UI asks the widget, and not before `init` is done. */
    LNV_CHECK_EQ_INT(kt_told_(self->ui, LNV_SEM_EVENT_STATE_CHANGED, part), any && when != KT_INIT);
}
static void kt_listen_(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(events);
    *(uint32_t *)user += count;
}
static void test_kit_tell_everywhere(void)
{
    PkUi f;
    uint32_t heard = 0u;
    if (!pk_open(&f, true)) return;
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(f.ui, kt_listen_, &heard));
    kt_everywhere_(&f, kt_tell_);
    LNV_CHECK(heard > 0u);
    pk_close(&f);
}

static void test_kit_key_mods(void)
{
#if defined(__APPLE__)
    const LnvKeyMods main = LNV_MOD_SUPER, other = LNV_MOD_CTRL;
#else
    const LnvKeyMods main = LNV_MOD_CTRL, other = LNV_MOD_SUPER;
#endif
    LNV_CHECK_EQ_U64(lnv_key_mods_normalize(0u), 0u);
    LNV_CHECK_EQ_U64(lnv_key_mods_normalize(LNV_MOD_CAPS | LNV_MOD_NUM), 0u);
    LNV_CHECK_EQ_U64(lnv_key_mods_normalize(main | LNV_MOD_NUM), LNV_MOD_PRIMARY);
    LNV_CHECK_EQ_U64(lnv_key_mods_normalize(LNV_MOD_PRIMARY), LNV_MOD_PRIMARY);
    LNV_CHECK_EQ_U64(lnv_key_mods_normalize(LNV_MOD_PRIMARY | main | LNV_MOD_CAPS), LNV_MOD_PRIMARY);
    LNV_CHECK_EQ_U64(lnv_key_mods_normalize(other), other);
    LNV_CHECK_EQ_U64(lnv_key_mods_normalize(LNV_MOD_SHIFT | LNV_MOD_ALT | LNV_MOD_CTRL | LNV_MOD_SUPER),
                     LNV_MOD_SHIFT | LNV_MOD_ALT | LNV_MOD_PRIMARY | other);
}

LNV_TEST_SUITE(ui_kit) = {
    {"ui.kit.ask_everywhere", test_kit_ask_everywhere},
    {"ui.kit.nothing_there", test_kit_nothing_there},
    {"ui.kit.wrong_thread", test_kit_wrong_thread},
    {"ui.kit.text_style", test_kit_text_style},
    {"ui.kit.two_windows", test_kit_two_windows},
    {"ui.kit.text_style_out_of_memory", test_kit_text_style_out_of_memory},
    {"ui.kit.theme_token", test_kit_theme_token},
    {"ui.kit.clipboard", test_kit_clipboard},
    {"ui.kit.widget_user", test_kit_widget_user},
    {"ui.kit.timers", test_kit_timers},
    {"ui.kit.timers_in_a_handler", test_kit_timers_in_a_handler},
    {"ui.kit.invalidate_layout", test_kit_invalidate_layout},
    {"ui.kit.parts", test_kit_parts},
    {"ui.kit.parts_refused", test_kit_parts_refused},
    {"ui.kit.parts_init_fails", test_kit_parts_init_fails},
    {"ui.kit.do_everywhere", test_kit_do_everywhere},
    {"ui.kit.tell_everywhere", test_kit_tell_everywhere},
    {"ui.kit.key_mods", test_kit_key_mods},
};
LNV_TEST_SUITE_COUNT(ui_kit);
