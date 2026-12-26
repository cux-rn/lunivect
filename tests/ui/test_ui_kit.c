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
    LNV_CHECK_EQ_INT(lnv_node_text_style(f.ui, lnv_ui_root(f.ui), NULL, &key), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_text_style(NULL, gone, &st, NULL), LNV_ERR_INVALID_ARGUMENT);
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
    LNV_CHECK_EQ_INT(lnv_node_theme_token(NULL, gone, "color.accent", &v), LNV_ERR_INVALID_ARGUMENT);
    lnv_strbuf_destroy(&sb);
    pk_close(&f);
}

typedef struct KtThread_ {
    PkUi *f;
    LnvResult r[4];
    bool nothing;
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
    LNV_REQUIRE(lnv_thread_create(NULL, kt_thread_, &a, "kit", &th) == LNV_OK);
    lnv_thread_join(th);
    for (i = 0; i < 4; ++i) LNV_CHECK_EQ_INT(a.r[i], LNV_ERR_WRONG_THREAD);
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
    for (step = 0; step < 7; ++step) {
        switch (step) {
        case 0: LNV_CHECK_OK(lnv_node_set_float(f.ui, outer, LNV_PROP_FONT_SIZE, 21.0f)); break;
        case 1: LNV_CHECK_OK(lnv_node_set_int(f.ui, outer, LNV_PROP_FONT_WEIGHT, 700)); break;
        case 2: LNV_CHECK_OK(lnv_node_set_enum(f.ui, outer, LNV_PROP_FONT_STYLE, LNV_FONT_STYLE_ITALIC)); break;
        case 3: LNV_CHECK_OK(lnv_node_set_string(f.ui, outer, LNV_PROP_FONT_FAMILY, "One, Two")); break;
        case 4: LNV_CHECK_OK(lnv_node_set_string(f.ui, outer, LNV_PROP_LANG, "de")); break;
        case 5: LNV_CHECK_OK(lnv_node_set_float(f.ui, outer, LNV_PROP_LETTER_SPACING, 1.5f)); break;
        default: LNV_CHECK_OK(lnv_node_set_string(f.ui, outer, LNV_PROP_FONT_FEATURES, "tnum, ss01=2")); break;
        }
        pk_step(&f);
        key = kt_key_(f.ui, inner);
        if (key == was) printf("step %d: the same key\n", step);
        LNV_CHECK(key != was);
        was = key;
    }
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
    LNV_CHECK(kt_key_(f.ui, inner) != first); /* these fonts were set again: they count as others */
    pk_close(&f);
}

static struct {
    LnvNode node[2];
    float seen[2][2];       /* [who asks][about which] */
    uint64_t key[2][2];
    uint32_t asked[2];
} g_kt_win;

static LnvMeasureResult kt_win_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    const int me = self->node.id == g_kt_win.node[1].id;
    LnvMeasureResult r;
    int i;
    LNV_UNUSED(c);
    g_kt_win.asked[me]++;
    for (i = 0; i < 2; ++i) {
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
    for (i = 0; i < 2; ++i) LNV_REQUIRE(lnv_node_create(f.ui, id, &g_kt_win.node[i]) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, id, &alone) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), g_kt_win.node[0]));
    m.width = 200.0f;
    m.height = 150.0f;
    m.content_scale = 2.0f;
    LNV_REQUIRE(lnv_ui_viewport_create_(f.ui, g_kt_win.node[1], "Two", lnv_rect(0.0f, 0.0f, 200.0f, 150.0f), &m, &vp) == LNV_OK);
    f.t += LNV_NS_PER_MS;
    fi.time_ns = f.t;
    fi.content_scale = 1.25f;
    LNV_CHECK_OK(lnv_ui_begin_frame(f.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(f.ui));
    LNV_CHECK(g_kt_win.asked[0] > 0u && g_kt_win.asked[1] > 0u);
    for (i = 0; i < 2; ++i) {
        for (k = 0; k < 2; ++k) {
            LNV_CHECK(g_kt_win.seen[i][k] == (k == 0 ? 1.25f : 2.0f));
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
};
LNV_TEST_SUITE_COUNT(ui_kit);
