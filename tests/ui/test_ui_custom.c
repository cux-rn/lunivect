/*
 * Lunivect UI tests: classes that an application registers itself (RFC-0043): what registration refuses and says about it, and
 * classes that go on where their base class ends (LNV_WIDGET_CLASS_EXTENDS_BASE).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/ui.h"
#include "lunivect/ui_drag.h"
#include "lunivect/ui_pro.h"
#include "lunivect/ui_widgets.h"
#include "ui_drag_internal.h"
#include "ui_internal.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define CU_FRAME 16666667LL
#define CU_ALL (LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO)

typedef struct CuUi_ {
    LnvTrackingAllocator ta;
    LnvContext *ctx;
    LnvUi *ui;
    int64_t t;
    LnvLogSink sink;
    char warnings[2048];
} CuUi_;

static void cu_log(void *user, const LnvLogRecord *rec)
{
    CuUi_ *f = (CuUi_ *)user;
    const size_t len = strlen(f->warnings);
    if (rec->level != LNV_LOG_WARN) return;
    snprintf(f->warnings + len, sizeof(f->warnings) - len, "%s\n", rec->message);
}

static bool cu_open(CuUi_ *f, uint32_t groups)
{
    LnvContextDesc cd = lnv_context_desc_default();
    memset(f, 0, sizeof(*f));
    lnv_tracking_allocator_init(&f->ta, NULL);
    f->sink = lnv_log_sink_init();
    f->sink.write = cu_log;
    f->sink.user = f;
    f->sink.min_level = LNV_LOG_WARN;
    cd.allocator = &f->ta.iface;
    cd.log = &f->sink;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK || lnv_ui_create(f->ctx, NULL, &f->ui) != LNV_OK ||
        lnv_ui_register_builtin_widgets(f->ui, groups) != LNV_OK) {
        LNV_CHECK(false);
        return false;
    }
    return true;
}

static void cu_step(CuUi_ *f)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    f->t += CU_FRAME;
    fi.time_ns = f->t;
    fi.width = 400.0f;
    fi.height = 300.0f;
    LNV_CHECK_OK(lnv_ui_begin_frame(f->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(f->ui));
}

static void cu_close(CuUi_ *f)
{
    LnvAllocStats st;
    lnv_ui_destroy(f->ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(f->ctx), 0u);
    lnv_context_destroy(f->ctx);
    lnv_tracking_allocator_stats(&f->ta, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&f->ta);
}

/* Registering `d` fails with `want`, and the text has all of `parts` (up to NULL) in it. */
static void cu_refused(CuUi_ *f, const LnvWidgetClassDesc *d, LnvResult want, const char *const *parts, int line)
{
    const char *text;
    LnvWidgetClassId id = 77u;
    LnvUiEventType ev;
    LnvPropId prop;
    const size_t classes = f->ui->classes.count, props = f->ui->props.count, events = f->ui->events.count;
    LnvResult r;
    (void)lnv_context_fail(f->ctx, LNV_ERR_IO, "%s", "nothing was said");
    r = lnv_ui_register_widget(f->ui, d, &id);
    text = lnv_context_last_error(f->ctx);
    if (r != want) printf("line %d: %d instead of %d: %s\n", line, (int)r, (int)want, text);
    LNV_CHECK_EQ_INT(r, want);
    LNV_CHECK_EQ_U64(id, 0u);
    for (; *parts != NULL; ++parts) {
        if (strstr(text, *parts) == NULL) {
            printf("line %d: no '%s' in: %s\n", line, *parts, text);
            LNV_CHECK(false);
        }
    }
    LNV_CHECK_EQ_U64(f->ui->classes.count, classes);
    LNV_CHECK_EQ_U64(f->ui->props.count, props);
    LNV_CHECK_EQ_U64(f->ui->events.count, events);
    LNV_CHECK_EQ_INT(lnv_ui_find_property(f->ui, "cuFresh", &prop), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(lnv_ui_find_event(f->ui, "onCuFresh", &ev), LNV_ERR_NOT_FOUND);
}

#define CU_REFUSED(f, d, want, ...)                             \
    do {                                                        \
        static const char *const parts_[] = {__VA_ARGS__, NULL}; \
        cu_refused(f, d, want, parts_, __LINE__);               \
    } while (0)

/* ==== What is left at 0 ====================================================================== */

static const char *const k_cu_names[] = {"one", "two", "three"};

/* A property that says its name and type, and nothing else. */
static void test_custom_zeroed_property(void)
{
    CuUi_ f;
    LnvValueType type;
    if (!cu_open(&f, LNV_WIDGETS_LAYOUT)) return;
    for (type = LNV_VALUE_BOOL; type <= LNV_VALUE_FILTERS; ++type) {
        LnvPropertyDesc p;
        LnvWidgetClassDesc d = lnv_widget_class_desc_default();
        LnvWidgetClassId id = 0u;
        LnvPropId prop = 0u;
        LnvPropertyInfo info;
        LnvValue v;
        LnvNode n = {0u};
        char cls[16], name[16];
        LnvResult r;
        snprintf(cls, sizeof(cls), "Zero%u", (unsigned)type);
        snprintf(name, sizeof(name), "zero%u", (unsigned)type);
        memset(&p, 0, sizeof(p));
        p.name = name;
        p.type = type;
        if (type == LNV_VALUE_ENUM || type == LNV_VALUE_FLAGS) {
            p.value_names = k_cu_names;
            p.value_name_count = 3u;
        }
        d.name = cls;
        d.properties = &p;
        d.property_count = 1u;
        r = lnv_ui_register_widget(f.ui, &d, &id);
        if (r != LNV_OK) printf("type %u: %s\n", (unsigned)type, lnv_context_last_error(f.ctx));
        LNV_REQUIRE(r == LNV_OK);
        LNV_CHECK_OK(lnv_ui_find_property(f.ui, name, &prop));
        LNV_CHECK_OK(lnv_ui_property_info(f.ui, prop, &info));
        LNV_CHECK_EQ_U64(info.default_value.type, type);
        LNV_CHECK(info.min_value == -INFINITY && info.max_value == INFINITY);
        LNV_REQUIRE(lnv_node_create(f.ui, id, &n) == LNV_OK);
        LNV_CHECK_OK(lnv_node_get(f.ui, n, prop, &v));
        LNV_CHECK_EQ_U64(v.type, type);
        switch (type) {
        case LNV_VALUE_INT32:
            LNV_CHECK_EQ_INT(v.u.i, 0);
            LNV_CHECK_OK(lnv_node_set_int(f.ui, n, prop, -7));
            LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, n, prop), -7);
            break;
        case LNV_VALUE_FLOAT:
            LNV_CHECK_OK(lnv_node_set_float(f.ui, n, prop, 1.0e9f));
            break;
        case LNV_VALUE_STRING: LNV_CHECK_EQ_U64(v.u.str.len, 0u); break;
        case LNV_VALUE_ENUM: LNV_CHECK_EQ_U64(v.u.bits, 0u); break;
        case LNV_VALUE_COLOR: LNV_CHECK_EQ_U64(v.u.color.a, 0u); break;
        case LNV_VALUE_TRANSFORM: LNV_CHECK(v.u.transform.m[0] == 1.0f && v.u.transform.m[4] == 1.0f && v.u.transform.m[8] == 1.0f); break;
        default: break;
        }
        lnv_node_destroy(f.ui, n);
    }
    LNV_CHECK(f.warnings[0] == '\0');
    cu_close(&f);
}

/* A property that there is already keeps its default if the class has none for it, and its limits hold for one that it has. */
static void test_custom_known_property(void)
{
    static const char *const vis[] = {"visible", "hidden", "collapsed"};
    CuUi_ f;
    LnvPropertyDesc p[3];
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId id = 0u;
    LnvNode n = {0u};
    LnvPropId prop = 0u;
    LnvValue v;
    if (!cu_open(&f, LNV_WIDGETS_LAYOUT)) return;
    memset(p, 0, sizeof(p));
    p[0].name = "opacity"; /* 1 */
    p[0].type = LNV_VALUE_FLOAT;
    p[1].name = "minWidth";
    p[1].type = LNV_VALUE_LENGTH;
    p[1].default_value.type = LNV_VALUE_LENGTH;
    p[1].default_value.u.length = lnv_length_dp(30.0f);
    p[2].name = "visibility";
    p[2].type = LNV_VALUE_ENUM;
    p[2].value_names = vis;
    p[2].value_name_count = 3u;
    p[2].default_value.type = LNV_VALUE_ENUM;
    p[2].default_value.u.bits = 1u;
    d.name = "Known";
    d.properties = p;
    d.property_count = 3u;
    LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, &id));
    LNV_REQUIRE(lnv_node_create(f.ui, id, &n) == LNV_OK);
    LNV_CHECK_NEAR(lnv_node_get_float(f.ui, n, LNV_PROP_OPACITY), 1.0f, 0.0f);
    LNV_CHECK_OK(lnv_node_get(f.ui, n, LNV_PROP_VISIBILITY, &v));
    LNV_CHECK_EQ_U64(v.u.bits, 1u);
    LNV_CHECK_OK(lnv_ui_find_property(f.ui, "minWidth", &prop));
    LNV_CHECK_EQ_U64(prop, LNV_PROP_MIN_WIDTH);

    d.name = "TooClear";
    p[0].default_value.type = LNV_VALUE_FLOAT;
    p[0].default_value.u.f = 1.5f;
    d.property_count = 1u;
    CU_REFUSED(&f, &d, LNV_ERR_INVALID_ARGUMENT, "'TooClear'", "'opacity'", "1.5, not within 0 to 1");
    lnv_node_destroy(f.ui, n);
    cu_close(&f);
}

static LnvResult cu_align_init(const LnvWidgetSelf *self)
{
    LNV_CHECK(self->state != NULL && ((uintptr_t)self->state & 15u) == 0u);
    return LNV_OK;
}

static void test_custom_zeroed_align(void)
{
    static LnvWidgetCallbacks cb;
    CuUi_ f;
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId id = 0u;
    LnvNode n[4];
    size_t i;
    if (!cu_open(&f, LNV_WIDGETS_LAYOUT)) return;
    cb = lnv_widget_callbacks_init();
    cb.init = cu_align_init;
    d.name = "Aligned";
    d.callbacks = &cb;
    d.state_size = 3u;
    LNV_REQUIRE(lnv_ui_register_widget(f.ui, &d, &id) == LNV_OK);
    for (i = 0u; i < 4u; ++i) LNV_CHECK_OK(lnv_node_create(f.ui, id, &n[i]));
    for (i = 0u; i < 4u; ++i) lnv_node_destroy(f.ui, n[i]);
    cu_close(&f);
}

/* ==== What registration says ================================================================= */

static void cu_nothing_done(const LnvWidgetSelf *self)
{
    LNV_UNUSED(self);
}

static void test_custom_errors_have_text(void)
{
    static const char *const holes[] = {"a", "b", NULL, "d"};
    static const char *const other[] = {"left", "right"};
    CuUi_ f;
    LnvPropertyDesc p[2];
    LnvEventDesc e[2];
    LnvWidgetCallbacks cb = lnv_widget_callbacks_init();
    LnvWidgetClassDesc d;
    static LnvPropertyDesc many[LNV_UI_MAX_CLASS_PROPERTIES + 1u];
    if (!cu_open(&f, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC)) return;

#define FRESH()                                 \
    do {                                        \
        d = lnv_widget_class_desc_default();    \
        d.name = "HexView";                     \
        memset(p, 0, sizeof(p));                \
        memset(e, 0, sizeof(e));                \
        p[0].name = "cuFresh";                  \
        p[0].type = LNV_VALUE_INT32;            \
        p[1].name = "bytesPerRow";              \
        p[1].type = LNV_VALUE_INT32;            \
        e[0].name = "onCuFresh";                \
        e[1].name = "onSelect";                 \
        d.properties = p;                       \
        d.property_count = 2u;                  \
        d.events = e;                           \
        d.event_count = 2u;                     \
    } while (0)

    /* The class. */
    FRESH();
    d.size = 0u;
    CU_REFUSED(&f, &d, LNV_ERR_INVALID_ARGUMENT, "LnvWidgetClassDesc.size is 0; use lnv_widget_class_desc_default()");
    d.size = (uint32_t)offsetof(LnvWidgetClassDesc, flags) - 1u;
    CU_REFUSED(&f, &d, LNV_ERR_INVALID_ARGUMENT, "LnvWidgetClassDesc.size is ");
    FRESH();
    d.name = NULL;
    CU_REFUSED(&f, &d, LNV_ERR_INVALID_ARGUMENT, "needs a name");
    d.name = "";
    CU_REFUSED(&f, &d, LNV_ERR_INVALID_ARGUMENT, "needs a name");
    FRESH();
    d.content = 3u;
    CU_REFUSED(&f, &d, LNV_ERR_INVALID_ARGUMENT, "'HexView'", "content is 3");
    FRESH();
    d.base = "Pannel";
    CU_REFUSED(&f, &d, LNV_ERR_NOT_FOUND, "'HexView'", "'Pannel' is not registered");
    d.base = "TreeView";
    CU_REFUSED(&f, &d, LNV_ERR_NOT_FOUND, "'HexView'", "'TreeView' is not registered", "lnv_ui_register_widget_");
    FRESH();
    d.name = "Panel";
    CU_REFUSED(&f, &d, LNV_ERR_ALREADY_EXISTS, "'Panel'", "registered already");
    FRESH();
    d.state_size = 8u;
    d.state_align = 12u;
    CU_REFUSED(&f, &d, LNV_ERR_INVALID_ARGUMENT, "'HexView'", "state_align must be a power of two");
    FRESH();
    cb.size = 8u;
    d.callbacks = &cb;
    CU_REFUSED(&f, &d, LNV_ERR_INVALID_ARGUMENT, "'HexView'", "LnvWidgetCallbacks.size is 8; use lnv_widget_callbacks_init()");
    FRESH();
    d.flags = 0x82u;
    CU_REFUSED(&f, &d, LNV_ERR_INVALID_ARGUMENT, "'HexView'", "flags", "0x82");
    FRESH();
    d.default_rule_count = 1u; /* more of them: ui.rules.refused */
    CU_REFUSED(&f, &d, LNV_ERR_INVALID_ARGUMENT, "'HexView'", "default_rules is NULL");
    FRESH();
    d.properties = NULL;
    CU_REFUSED(&f, &d, LNV_ERR_INVALID_ARGUMENT, "'HexView'", "properties is NULL");
    FRESH();
    d.events = NULL;
    CU_REFUSED(&f, &d, LNV_ERR_INVALID_ARGUMENT, "'HexView'", "events is NULL");
    FRESH();
    d.properties = many;
    d.property_count = LNV_UI_MAX_CLASS_PROPERTIES + 1u;
    CU_REFUSED(&f, &d, LNV_ERR_LIMIT_EXCEEDED, "'HexView'", "257 properties, more than 256");

    /* Its properties. */
    FRESH();
    p[1].name = NULL;
    CU_REFUSED(&f, &d, LNV_ERR_INVALID_ARGUMENT, "'HexView'", "properties[1] has no name");
    FRESH();
    p[1].type = LNV_VALUE_NONE;
    CU_REFUSED(&f, &d, LNV_ERR_INVALID_ARGUMENT, "'HexView'", "'bytesPerRow' is 0");
    p[1].type = LNV_VALUE_FILTERS + 1u;
    CU_REFUSED(&f, &d, LNV_ERR_INVALID_ARGUMENT, "'HexView'", "'bytesPerRow' is 23");
    FRESH();
    p[1].name = "cuFresh";
    CU_REFUSED(&f, &d, LNV_ERR_INVALID_ARGUMENT, "'HexView'", "'cuFresh' is there twice");
    FRESH();
    p[1].min_value = 1.0f;
    p[1].max_value = 64.0f;
    CU_REFUSED(&f, &d, LNV_ERR_INVALID_ARGUMENT, "'HexView'", "default of property 'bytesPerRow' is 0, not within 1 to 64");
    p[1].default_value.type = LNV_VALUE_INT32;
    p[1].default_value.u.i = 65;
    CU_REFUSED(&f, &d, LNV_ERR_INVALID_ARGUMENT, "'HexView'", "default of property 'bytesPerRow' is 65, not within 1 to 64");
    p[1].default_value.type = LNV_VALUE_FLOAT;
    CU_REFUSED(&f, &d, LNV_ERR_INVALID_ARGUMENT, "'HexView'", "default of property 'bytesPerRow' has the type 3, not 2");
    FRESH();
    p[1].type = LNV_VALUE_FLOAT;
    p[1].default_value.type = LNV_VALUE_FLOAT;
    p[1].default_value.u.f = NAN;
    CU_REFUSED(&f, &d, LNV_ERR_INVALID_ARGUMENT, "'HexView'", "default of property 'bytesPerRow'", "nan");
    FRESH();
    p[1].type = LNV_VALUE_SIZE;
    p[1].default_value.type = LNV_VALUE_SIZE;
    p[1].default_value.u.vec2 = lnv_vec2(INFINITY, 1.0f);
    CU_REFUSED(&f, &d, LNV_ERR_INVALID_ARGUMENT, "'HexView'", "default of property 'bytesPerRow' is not a valid value");
    FRESH();
    p[1].type = LNV_VALUE_ENUM;
    CU_REFUSED(&f, &d, LNV_ERR_INVALID_ARGUMENT, "'HexView'", "'bytesPerRow' needs value_names");
    p[1].value_name_count = 2u;
    CU_REFUSED(&f, &d, LNV_ERR_INVALID_ARGUMENT, "'HexView'", "'bytesPerRow' needs value_names");
    p[1].value_names = holes;
    p[1].value_name_count = 4u;
    CU_REFUSED(&f, &d, LNV_ERR_INVALID_ARGUMENT, "'HexView'", "value_names[2] of property 'bytesPerRow' is NULL");
    p[1].value_name_count = 2u;
    p[1].default_value.type = LNV_VALUE_ENUM;
    p[1].default_value.u.bits = 2u;
    CU_REFUSED(&f, &d, LNV_ERR_INVALID_ARGUMENT, "'HexView'", "default of property 'bytesPerRow'", "2 value_names");
    p[1].value_name_count = 1025u;
    CU_REFUSED(&f, &d, LNV_ERR_LIMIT_EXCEEDED, "'HexView'", "'bytesPerRow' has 1025 value_names, more than 1024");
    p[1].type = LNV_VALUE_FLAGS;
    p[1].value_name_count = 33u;
    CU_REFUSED(&f, &d, LNV_ERR_INVALID_ARGUMENT, "'HexView'", "'bytesPerRow' has 33 value_names, more than 32");
    FRESH();
    p[1].name = "opacity";
    CU_REFUSED(&f, &d, LNV_ERR_INVALID_ARGUMENT, "'HexView'", "'opacity' conflicts");
    p[1].name = "visibility";
    p[1].type = LNV_VALUE_ENUM;
    p[1].value_names = other;
    p[1].value_name_count = 2u;
    CU_REFUSED(&f, &d, LNV_ERR_INVALID_ARGUMENT, "'HexView'", "'visibility' conflicts");

    /* Its events. */
    FRESH();
    e[1].name = NULL;
    CU_REFUSED(&f, &d, LNV_ERR_INVALID_ARGUMENT, "'HexView'", "events[1] has no name");
    FRESH();
    e[1].routing = 9u;
    CU_REFUSED(&f, &d, LNV_ERR_INVALID_ARGUMENT, "'HexView'", "'onSelect' is 9");
    FRESH();
    e[1].name = "onScroll";
    e[1].routing = LNV_ROUTING_DIRECT;
    CU_REFUSED(&f, &d, LNV_ERR_INVALID_ARGUMENT, "'HexView'", "'onScroll' is 0");

    /* None of that is left over. */
    FRESH();
    cb = lnv_widget_callbacks_init();
    cb.fini = cu_nothing_done;
    d.callbacks = &cb;
    LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, NULL));
#undef FRESH
    cu_close(&f);
}

/* A name that no layout can use is a warning, and the class can still be used from C. */
static void test_custom_names(void)
{
    static const struct {
        const char *cls, *prop, *event;
        const char *warns; /* about this name; NULL: about none */
    } k[] = {
        {"Good_Name2", "goodOne", "onGood", NULL},
        {"Ext.HexView", "Ext.row", "onExt", NULL},
        {"Hex View", "a1", "onA1", "'Hex View'"},
        {"2Hex", "a2", "onA2", "'2Hex'"},
        {"Hex..View", "a3", "onA3", "'Hex..View'"},
        {".Hex", "a4", "onA4", "'.Hex'"},
        {"Hex.", "a5", "onA5", "'Hex.'"},
        {"H\xC3\xA9x", "a6", "onA6", "'H\xC3\xA9x'"},
        {"HexA", "bytes-per-row", "onA7", "'bytes-per-row'"},
        {"HexB", "a8", "on click", "'on click'"},
    };
    CuUi_ f;
    size_t i;
    if (!cu_open(&f, LNV_WIDGETS_LAYOUT)) return;
    for (i = 0u; i < sizeof(k) / sizeof(k[0]); ++i) {
        LnvPropertyDesc p;
        LnvEventDesc e;
        LnvWidgetClassDesc d = lnv_widget_class_desc_default();
        LnvWidgetClassId id = 0u;
        LnvNode n = {0u};
        memset(&p, 0, sizeof(p));
        p.name = k[i].prop;
        p.type = LNV_VALUE_BOOL;
        memset(&e, 0, sizeof(e));
        e.name = k[i].event;
        d.name = k[i].cls;
        d.properties = &p;
        d.property_count = 1u;
        d.events = &e;
        d.event_count = 1u;
        f.warnings[0] = '\0';
        LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, &id));
        LNV_CHECK_OK(lnv_node_create(f.ui, id, &n));
        lnv_node_destroy(f.ui, n);
        if (k[i].warns == NULL) {
            LNV_CHECK(f.warnings[0] == '\0');
        } else if (strstr(f.warnings, k[i].warns) == NULL || strchr(f.warnings, '\n') != strrchr(f.warnings, '\n')) {
            printf("%s: %s\n", k[i].warns, f.warnings);
            LNV_CHECK(false);
        }
    }
    cu_close(&f);
}

/* A property that a node does not have is called by its name. */
static void test_custom_property_does_not_apply(void)
{
    CuUi_ f;
    LnvPropertyDesc p;
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvPropId prop = 0u;
    LnvNode panel = {0u};
    LnvValue v;
    const char *text;
    int how;
    if (!cu_open(&f, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC)) return;
    memset(&p, 0, sizeof(p));
    p.name = "bytesPerRow";
    p.type = LNV_VALUE_INT32;
    d.name = "HexView";
    d.properties = &p;
    d.property_count = 1u;
    LNV_REQUIRE(lnv_ui_register_widget(f.ui, &d, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_ui_find_property(f.ui, "bytesPerRow", &prop) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &panel) == LNV_OK);
    for (how = 0; how < 2; ++how) {
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_INT32;
        LNV_CHECK_EQ_INT(how == 0 ? lnv_node_get(f.ui, panel, prop, &v) : lnv_node_set(f.ui, panel, prop, &v), LNV_ERR_INVALID_ARGUMENT);
        text = lnv_context_last_error(f.ctx);
        LNV_CHECK(strstr(text, how == 0 ? "lnv_node_get" : "lnv_node_set") != NULL);
        if (strstr(text, "'bytesPerRow' (of HexView) does not apply to Panel") == NULL) {
            printf("%s\n", text);
            LNV_CHECK(false);
        }
    }
    LNV_CHECK_EQ_INT(lnv_node_get(f.ui, panel, 999999u, &v), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(strstr(lnv_context_last_error(f.ctx), "999999") != NULL);
    lnv_node_destroy(f.ui, panel);
    cu_close(&f);
}

/* ==== Programs that were built before ======================================================== */

/* The two structures as they were before RFC-0043. */
typedef struct CuOldClass_ {
    uint32_t size;
    const char *name;
    const char *base;
    LnvWidgetContent content;
    const LnvPropertyDesc *properties;
    uint32_t property_count;
    const LnvEventDesc *events;
    uint32_t event_count;
    uint32_t states;
    uint32_t semantic_role;
    bool focusable;
    const LnvWidgetCallbacks *callbacks;
    size_t state_size, state_align;
} CuOldClass_;

typedef struct CuOldCallbacks_ {
    uint32_t size;
    LnvResult (*init)(const LnvWidgetSelf *self);
    void (*rest[18])(void); /* up to drop_place */
} CuOldCallbacks_;

static uint32_t g_cu_old_inits;

static LnvResult cu_old_init(const LnvWidgetSelf *self)
{
    g_cu_old_inits++;
    LNV_CHECK(self->state != NULL);
    return LNV_OK;
}

/* What is behind the end of the old structures is not read. */
static void test_custom_old_sizes(void)
{
    static struct {
        CuOldCallbacks_ cb;
        unsigned char behind[64];
    } cbs;
    struct {
        CuOldClass_ d;
        unsigned char behind[64];
    } old;
    CuUi_ f;
    LnvWidgetClassId id = 0u;
    LnvNode n = {0u};
    LNV_CHECK_EQ_U64(sizeof(CuOldClass_), offsetof(LnvWidgetClassDesc, flags));
    LNV_CHECK_EQ_U64(sizeof(CuOldCallbacks_), offsetof(LnvWidgetCallbacks, touch_drag));
    if (!cu_open(&f, LNV_WIDGETS_LAYOUT)) return;
    memset(&cbs, 0, sizeof(cbs));
    memset(cbs.behind, 0xFF, sizeof(cbs.behind));
    cbs.cb.size = (uint32_t)sizeof(cbs.cb);
    cbs.cb.init = cu_old_init;
    memset(&old, 0, sizeof(old));
    memset(old.behind, 0xFF, sizeof(old.behind));
    old.d.size = (uint32_t)sizeof(old.d);
    old.d.name = "Old";
    old.d.callbacks = (const LnvWidgetCallbacks *)(const void *)&cbs.cb;
    old.d.state_size = 8u;
    old.d.state_align = 8u;
    g_cu_old_inits = 0u;
    LNV_CHECK_OK(lnv_ui_register_widget(f.ui, (const LnvWidgetClassDesc *)(const void *)&old.d, &id));
    LNV_REQUIRE(lnv_node_create(f.ui, id, &n) == LNV_OK);
    LNV_CHECK_EQ_U64(g_cu_old_inits, 1u);
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), n));
    cu_step(&f);
    cu_close(&f);
}

/* ==== Three classes that go on where the one below ends ====================================== */

#define CU_LEVELS 3

typedef struct CuLevel_ {
    LnvWidgetClassId id;
    size_t size, align;
} CuLevel_;

typedef enum CuDo_ {
    CU_DO_NOTHING,
    CU_DO_FAIL,           /* init */
    CU_DO_DESTROY_SELF,
    CU_DO_DESTROY_PARENT,
    CU_DO_DESTROY_SELF_AND_FAIL,
    CU_DO_HANDLE          /* event */
} CuDo_;

static struct {
    char log[512];
    CuLevel_ level[CU_LEVELS];
    CuDo_ act;
    int act_level;
    const char *act_at;     /* the callback */
    LnvNode parent;
    uint32_t inits[CU_LEVELS], finis[CU_LEVELS];
    LnvNode last;           /* the last node that a callback was for */
} g_cu;

static const char k_cu_letters[CU_LEVELS + 1] = "ABC";

/* A callback of `level` runs: its state is its own, and has what its `init` has put there. */
static CuDo_ cu_enter(const LnvWidgetSelf *self, int level, const char *what)
{
    const CuLevel_ *l = &g_cu.level[level];
    const bool init = strcmp(what, "init") == 0;
    unsigned char *s = (unsigned char *)self->state;
    size_t len = strlen(g_cu.log), i;
    CuDo_ act = CU_DO_NOTHING;
    g_cu.last = self->node;
    if (len + 32u < sizeof(g_cu.log)) {
        snprintf(g_cu.log + len, sizeof(g_cu.log) - len, "%s%c.%s", len > 0u ? " " : "", k_cu_letters[level], what);
    }
    if (l->size == 0u) {
        LNV_CHECK(s == NULL);
    } else {
        LNV_CHECK(s != NULL);
        if (s == NULL) return CU_DO_NOTHING;
        LNV_CHECK_EQ_U64((uintptr_t)s % (l->align != 0u ? l->align : 16u), 0u);
        for (i = 0u; i < l->size; ++i) {
            if (s[i] != (init ? 0u : 0xA0u + (unsigned)level)) {
                printf("%c.%s: byte %u is %02x\n", k_cu_letters[level], what, (unsigned)i, (unsigned)s[i]);
                LNV_CHECK(false);
                break;
            }
        }
        memset(s, 0xA0 + level, l->size);
        if (strcmp(what, "fini") == 0) memset(s, 0xEE, l->size); /* no later than this is anything of it read */
    }
    if (init) g_cu.inits[level]++;
    if (strcmp(what, "fini") == 0) g_cu.finis[level]++;
    if (g_cu.act != CU_DO_NOTHING && g_cu.act_level == level && strcmp(g_cu.act_at, what) == 0) {
        act = g_cu.act;
        g_cu.act = CU_DO_NOTHING;
        if (act == CU_DO_DESTROY_SELF || act == CU_DO_DESTROY_SELF_AND_FAIL) lnv_node_destroy(self->ui, self->node);
        if (act == CU_DO_DESTROY_PARENT) lnv_node_destroy(self->ui, g_cu.parent);
    }
    return act;
}

#define CU_LEVEL_CALLBACKS(L, N)                                                                      \
    static LnvResult cu_init_##L(const LnvWidgetSelf *self)                                           \
    {                                                                                                 \
        const CuDo_ act = cu_enter(self, N, "init");                                                  \
        return act == CU_DO_FAIL || act == CU_DO_DESTROY_SELF_AND_FAIL ? LNV_ERR_IO : LNV_OK;          \
    }                                                                                                 \
    static void cu_fini_##L(const LnvWidgetSelf *self)                                                \
    {                                                                                                 \
        (void)cu_enter(self, N, "fini");                                                              \
    }                                                                                                 \
    static bool cu_event_##L(const LnvWidgetSelf *self, LnvUiEvent *event)                            \
    {                                                                                                 \
        if (event->type != LNV_UI_EVENT_KEY_DOWN) return false;                                       \
        return cu_enter(self, N, "event") == CU_DO_HANDLE;                                            \
    }                                                                                                 \
    static void cu_changed_##L(const LnvWidgetSelf *self, LnvPropId prop)                             \
    {                                                                                                 \
        if (prop == LNV_PROP_Z_INDEX) (void)cu_enter(self, N, "changed");                             \
    }                                                                                                 \
    static LnvMeasureResult cu_measure_##L(const LnvWidgetSelf *self, LnvConstraints c)               \
    {                                                                                                 \
        LnvMeasureResult r;                                                                           \
        LNV_UNUSED(c);                                                                                \
        (void)cu_enter(self, N, "measure");                                                           \
        r.size = lnv_vec2(10.0f, 10.0f);                                                              \
        r.baseline = NAN;                                                                             \
        return r;                                                                                     \
    }                                                                                                 \
    static bool cu_hit_##L(const LnvWidgetSelf *self, LnvVec2 at)                                     \
    {                                                                                                 \
        LNV_UNUSED(at);                                                                               \
        (void)cu_enter(self, N, "hit");                                                               \
        return true;                                                                                  \
    }

CU_LEVEL_CALLBACKS(a, 0)
CU_LEVEL_CALLBACKS(b, 1)
CU_LEVEL_CALLBACKS(c, 2)

static LnvWidgetCallbacks g_cu_cb[CU_LEVELS];

/* `with`: what each level fills in besides init, fini, event and property_changed: 1 measure, 2 hit_test; 4: none of the four. */
static LnvResult cu_register_levels(LnvUi *ui, const size_t size[CU_LEVELS], const size_t align[CU_LEVELS],
                                    const uint32_t with[CU_LEVELS])
{
    static LnvResult (*const init[])(const LnvWidgetSelf *) = {cu_init_a, cu_init_b, cu_init_c};
    static void (*const fini[])(const LnvWidgetSelf *) = {cu_fini_a, cu_fini_b, cu_fini_c};
    static bool (*const event[])(const LnvWidgetSelf *, LnvUiEvent *) = {cu_event_a, cu_event_b, cu_event_c};
    static void (*const changed[])(const LnvWidgetSelf *, LnvPropId) = {cu_changed_a, cu_changed_b, cu_changed_c};
    static LnvMeasureResult (*const measure[])(const LnvWidgetSelf *, LnvConstraints) = {cu_measure_a, cu_measure_b, cu_measure_c};
    static bool (*const hit[])(const LnvWidgetSelf *, LnvVec2) = {cu_hit_a, cu_hit_b, cu_hit_c};
    static const char *const names[] = {"LevelA", "LevelB", "LevelC"};
    int i;
    memset(&g_cu, 0, sizeof(g_cu));
    for (i = 0; i < CU_LEVELS; ++i) {
        LnvWidgetClassDesc d = lnv_widget_class_desc_default();
        LnvResult r;
        g_cu_cb[i] = lnv_widget_callbacks_init();
        if ((with[i] & 4u) == 0u) {
            g_cu_cb[i].init = init[i];
            g_cu_cb[i].fini = fini[i];
            g_cu_cb[i].event = event[i];
            g_cu_cb[i].property_changed = changed[i];
        }
        if ((with[i] & 1u) != 0u) g_cu_cb[i].measure = measure[i];
        if ((with[i] & 2u) != 0u) g_cu_cb[i].hit_test = hit[i];
        d.name = names[i];
        d.base = i > 0 ? names[i - 1] : NULL;
        d.content = LNV_CONTENT_MULTIPLE;
        d.focusable = true;
        d.flags = i > 0 ? LNV_WIDGET_CLASS_EXTENDS_BASE : 0u;
        d.callbacks = &g_cu_cb[i];
        d.state_size = g_cu.level[i].size = size[i];
        d.state_align = g_cu.level[i].align = align[i];
        r = lnv_ui_register_widget(ui, &d, &g_cu.level[i].id);
        if (r != LNV_OK) return r;
    }
    return LNV_OK;
}

static void cu_logged(const char *want, int line)
{
    if (strcmp(g_cu.log, want) != 0) {
        printf("line %d:\n  got  %s\n  want %s\n", line, g_cu.log, want);
        LNV_CHECK(false);
    }
    g_cu.log[0] = '\0';
}
#define CU_LOGGED(want) cu_logged(want, __LINE__)

static void cu_key(CuUi_ *f)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = f->t;
    ev.u.key.key = (LnvKey)'x';
    LNV_CHECK_OK(lnv_ui_push_event(f->ui, &ev));
}

/* Every callback gets the state of its own class, in the order that the header says. Several sizes and alignments, also classes
 * without a state between others. */
static void test_custom_three_levels(void)
{
    static const size_t sizes[][CU_LEVELS] = {{8u, 24u, 1u}, {1u, 1u, 1u}, {13u, 0u, 5u}, {0u, 7u, 0u}, {0u, 0u, 0u}, {100u, 64u, 3u}};
    static const size_t aligns[][CU_LEVELS] = {{8u, 8u, 1u}, {1u, 64u, 32u}, {4u, 0u, 2u}, {0u, 0u, 0u}, {0u, 0u, 0u}, {16u, 128u, 1u}};
    static const uint32_t with[CU_LEVELS] = {3u, 1u, 0u};
    size_t k;
    for (k = 0u; k < sizeof(sizes) / sizeof(sizes[0]); ++k) {
        CuUi_ f;
        LnvNode n = {0u};
        int i;
        if (!cu_open(&f, LNV_WIDGETS_LAYOUT)) return;
        LNV_REQUIRE(cu_register_levels(f.ui, sizes[k], aligns[k], with) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, g_cu.level[2].id, &n) == LNV_OK);
        CU_LOGGED("A.init B.init C.init");
        LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), n));
        cu_step(&f);
        LNV_CHECK(strstr(g_cu.log, "A.measure") == NULL && strstr(g_cu.log, "B.measure") != NULL);
        g_cu.log[0] = '\0';
        LNV_CHECK_EQ_U64(lnv_ui_hit_test(f.ui, lnv_vec2(2.0f, 2.0f)).id, n.id);
        CU_LOGGED("A.hit");
        LNV_CHECK_OK(lnv_node_set_int(f.ui, n, LNV_PROP_Z_INDEX, 1));
        CU_LOGGED("A.changed B.changed C.changed");
        LNV_CHECK_OK(lnv_node_focus(f.ui, n, LNV_FOCUS_PROGRAM));
        cu_key(&f);
        cu_step(&f);
        LNV_CHECK(strstr(g_cu.log, "C.event B.event A.event") != NULL);
        g_cu.log[0] = '\0';
        /* The one above has handled it. */
        for (i = 0; i < CU_LEVELS; ++i) {
            static const char *const want[] = {"C.event B.event A.event", "C.event B.event", "C.event"};
            g_cu.act = CU_DO_HANDLE;
            g_cu.act_at = "event";
            g_cu.act_level = i;
            cu_key(&f);
            cu_step(&f);
            CU_LOGGED(want[i]);
        }
        /* Each class finds its own part, and nobody that of a class above. */
        for (i = 0; i < CU_LEVELS; ++i) {
            void *state = &f;
            LNV_CHECK_OK(lnv_node_widget_state(f.ui, n, g_cu.level[i].id, &state));
            if (sizes[k][i] == 0u) LNV_CHECK(state == NULL);
            else LNV_CHECK(state != NULL && *(const unsigned char *)state == 0xA0u + (unsigned)i);
        }
        g_cu.log[0] = '\0';
        lnv_node_destroy(f.ui, n);
        CU_LOGGED("C.fini B.fini A.fini");
        LNV_REQUIRE(lnv_node_create(f.ui, g_cu.level[1].id, &n) == LNV_OK);
        {
            void *state = &f;
            LNV_CHECK_EQ_INT(lnv_node_widget_state(f.ui, n, g_cu.level[2].id, &state), LNV_ERR_INVALID_ARGUMENT);
            LNV_CHECK(state == NULL);
        }
        lnv_node_destroy(f.ui, n);
        CU_LOGGED("A.init B.init B.fini A.fini");
        cu_close(&f);
        if (lnv_test_current_failed()) {
            printf("sizes %u\n", (unsigned)k);
            return;
        }
    }
}

/* `init` of one level fails, or destroys the node: those below have been initialized, and they alone get their `fini`. */
static void test_custom_init_fails(void)
{
    static const size_t size[CU_LEVELS] = {8u, 24u, 40u}, align[CU_LEVELS] = {8u, 16u, 8u};
    static const uint32_t with[CU_LEVELS] = {0u, 0u, 0u};
    static const struct {
        CuDo_ act;
        LnvResult want;
        const char *log[CU_LEVELS];
    } k[] = {
        {CU_DO_FAIL, LNV_ERR_IO, {"A.init", "A.init B.init A.fini", "A.init B.init C.init B.fini A.fini"}},
        {CU_DO_DESTROY_SELF_AND_FAIL, LNV_ERR_IO, {"A.init", "A.init B.init A.fini", "A.init B.init C.init B.fini A.fini"}},
        {CU_DO_DESTROY_SELF,
         LNV_ERR_STALE_HANDLE,
         {"A.init A.fini", "A.init B.init B.fini A.fini", "A.init B.init C.init C.fini B.fini A.fini"}},
    };
    CuUi_ f;
    size_t i;
    int level;
    if (!cu_open(&f, LNV_WIDGETS_LAYOUT)) return;
    LNV_REQUIRE(cu_register_levels(f.ui, size, align, with) == LNV_OK);
    for (i = 0u; i < sizeof(k) / sizeof(k[0]); ++i) {
        for (level = 0; level < CU_LEVELS; ++level) {
            LnvNode n = {5u};
            const uint32_t nodes = lnv_handle_table_count(&f.ui->nodes);
            g_cu.act = k[i].act;
            g_cu.act_at = "init";
            g_cu.act_level = level;
            LNV_CHECK_EQ_INT(lnv_node_create(f.ui, g_cu.level[2].id, &n), k[i].want);
            LNV_CHECK_EQ_U64(n.id, 0u);
            CU_LOGGED(k[i].log[level]);
            LNV_CHECK_EQ_U64(lnv_handle_table_count(&f.ui->nodes), nodes);
        }
    }
    cu_close(&f);
}

static LnvNode g_cu_made;
static LnvResult g_cu_made_result;

static void cu_make_in_handler(LnvUi *ui, LnvUiEvent *event, void *user)
{
    LNV_UNUSED(event);
    LNV_UNUSED(user);
    g_cu_made_result = lnv_node_create(ui, g_cu.level[2].id, &g_cu_made);
    LNV_CHECK(strstr(g_cu.log, "fini") == NULL); /* not while handlers run: that is later */
}

/* The same where nodes are not taken apart at once. */
static void test_custom_init_fails_in_a_handler(void)
{
    static const size_t size[CU_LEVELS] = {8u, 24u, 40u}, align[CU_LEVELS] = {8u, 16u, 8u};
    static const uint32_t with[CU_LEVELS] = {0u, 0u, 0u};
    static const char *const want[CU_LEVELS] = {"A.init", "A.init B.init A.fini", "A.init B.init C.init B.fini A.fini"};
    CuUi_ f;
    LnvNode panel = {0u};
    int level;
    if (!cu_open(&f, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC)) return;
    LNV_REQUIRE(cu_register_levels(f.ui, size, align, with) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &panel) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), panel));
    LNV_CHECK_OK(lnv_node_on(f.ui, panel, LNV_UI_EVENT_CLICK, 0u, cu_make_in_handler, NULL, NULL));
    for (level = 0; level < CU_LEVELS; ++level) {
        LnvClickEventArgs ca;
        const uint32_t nodes = lnv_handle_table_count(&f.ui->nodes);
        memset(&ca, 0, sizeof(ca));
        g_cu.act = CU_DO_FAIL;
        g_cu.act_at = "init";
        g_cu.act_level = level;
        g_cu_made_result = LNV_OK;
        (void)lnv_uiev_dispatch_ext_(f.ui, panel, LNV_UI_EVENT_CLICK, LNV_ROUTING_BUBBLE, &ca);
        LNV_CHECK_EQ_INT(g_cu_made_result, LNV_ERR_IO);
        CU_LOGGED(want[level]);
        LNV_CHECK_EQ_U64(lnv_handle_table_count(&f.ui->nodes), nodes);
    }
    cu_close(&f);
}

/* The node goes, or what it is in, in a callback of any level. Those that come after it are not asked any more; every `init` that
 * was has its `fini`. */
static void test_custom_destroyed_in_a_callback(void)
{
    static const size_t size[CU_LEVELS] = {8u, 24u, 40u}, align[CU_LEVELS] = {8u, 16u, 8u};
    static const uint32_t with[CU_LEVELS] = {0u, 0u, 0u};
    static const char *const at[] = {"event", "changed", "fini"};
    static const char *const want[3][CU_LEVELS] = {
        {"C.event B.event A.event C.fini B.fini A.fini", "C.event B.event C.fini B.fini A.fini", "C.event C.fini B.fini A.fini"},
        {"A.changed C.fini B.fini A.fini", "A.changed B.changed C.fini B.fini A.fini",
         "A.changed B.changed C.changed C.fini B.fini A.fini"},
        {"C.fini B.fini A.fini", "C.fini B.fini A.fini", "C.fini B.fini A.fini"},
    };
    int what, level, up;
    for (what = 0; what < 3; ++what) {
        for (level = 0; level < CU_LEVELS; ++level) {
            for (up = 0; up < 2; ++up) {
                CuUi_ f;
                LnvNode n = {0u}, panel = {0u};
                if (!cu_open(&f, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC)) return;
                LNV_REQUIRE(cu_register_levels(f.ui, size, align, with) == LNV_OK);
                LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &panel) == LNV_OK);
                LNV_REQUIRE(lnv_node_create(f.ui, g_cu.level[2].id, &n) == LNV_OK);
                LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), panel));
                LNV_CHECK_OK(lnv_node_append(f.ui, panel, n));
                LNV_CHECK_OK(lnv_node_focus(f.ui, n, LNV_FOCUS_PROGRAM));
                cu_step(&f);
                g_cu.log[0] = '\0';
                g_cu.parent = panel;
                g_cu.act = up != 0 ? CU_DO_DESTROY_PARENT : CU_DO_DESTROY_SELF;
                g_cu.act_at = at[what];
                g_cu.act_level = level;
                if (what == 0) cu_key(&f);
                else if (what == 1) (void)lnv_node_set_int(f.ui, n, LNV_PROP_Z_INDEX, 1);
                else lnv_node_destroy(f.ui, n);
                if (what == 0) cu_step(&f);
                CU_LOGGED(want[what][level]);
                LNV_CHECK(!lnv_node_is_valid(f.ui, n));
                LNV_CHECK_EQ_INT(lnv_node_is_valid(f.ui, panel), up == 0);
                cu_close(&f);
                if (lnv_test_current_failed()) {
                    printf("%s, level %d, up %d\n", at[what], level, up);
                    return;
                }
            }
        }
    }
}

/* Every allocation fails once, while the classes are registered and while a node is made. */
static void test_custom_out_of_memory(void)
{
    static const char *const letters[] = {"alpha", "beta"};
    static const LnvEventDesc events[] = {{"onCuOne", LNV_ROUTING_BUBBLE}, {"onCuTwo", LNV_ROUTING_DIRECT}};
    LnvPropertyDesc props[3];
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    bool did = false;
    static const size_t size[CU_LEVELS] = {8u, 24u, 40u}, align[CU_LEVELS] = {8u, 64u, 8u};
    static const uint32_t with[CU_LEVELS] = {3u, 0u, 0u};
    int64_t step;
    int phase;
    for (phase = 0; phase < 2; ++phase) {
        bool done = false;
        for (step = 0; step < 200 && !done; ++step) {
            CuUi_ f;
            LnvNode n = {0u};
            LnvResult r;
            if (!cu_open(&f, LNV_WIDGETS_LAYOUT)) return;
            if (phase == 0) lnv_tracking_allocator_fail_after(&f.ta, step);
            r = cu_register_levels(f.ui, size, align, with);
            if (phase == 1) {
                LNV_REQUIRE(r == LNV_OK);
                lnv_tracking_allocator_fail_after(&f.ta, step);
                r = lnv_node_create(f.ui, g_cu.level[2].id, &n);
                LNV_CHECK_EQ_U64(g_cu.inits[2], r == LNV_OK ? 1u : 0u);
            }
            lnv_tracking_allocator_fail_after(&f.ta, -1);
            done = r == LNV_OK;
            if (!done) LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
            cu_close(&f);
            LNV_CHECK(g_cu.inits[0] == g_cu.finis[0] && g_cu.inits[1] == g_cu.finis[1] && g_cu.inits[2] == g_cu.finis[2]);
        }
        LNV_CHECK(done && step > 1);
    }

    /* Nothing is left of a class that has not been registered, so that it can be registered again. */
    memset(props, 0, sizeof(props));
    props[0].name = "cuFresh";
    props[0].type = LNV_VALUE_STRING;
    props[1].name = "cuLetter";
    props[1].type = LNV_VALUE_ENUM;
    props[1].value_names = letters;
    props[1].value_name_count = 2u;
    props[2].name = "cuPlace";
    props[2].type = LNV_VALUE_INT32;
    props[2].flags = LNV_PROP_ATTACHED;
    d.name = "Fresh";
    d.properties = props;
    d.property_count = 3u;
    d.events = events;
    d.event_count = 2u;
    for (step = 0; step < 200 && !did; ++step) {
        CuUi_ f;
        LnvWidgetClassId id = 0u;
        size_t was[3];
        if (!cu_open(&f, LNV_WIDGETS_LAYOUT)) return;
        was[0] = f.ui->classes.count;
        was[1] = f.ui->props.count;
        was[2] = f.ui->events.count;
        lnv_tracking_allocator_fail_after(&f.ta, step);
        did = lnv_ui_register_widget(f.ui, &d, &id) == LNV_OK;
        lnv_tracking_allocator_fail_after(&f.ta, -1);
        if (!did) {
            LnvEventDesc other = events[1];
            LNV_CHECK_EQ_U64(id, 0u);
            LNV_CHECK_EQ_U64(f.ui->classes.count, was[0]);
            LNV_CHECK_EQ_U64(f.ui->props.count, was[1]);
            LNV_CHECK_EQ_U64(f.ui->events.count, was[2]);
            other.routing = LNV_ROUTING_BUBBLE; /* no conflict with one that is not there */
            d.events = &other;
            d.event_count = 1u;
            LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, &id));
            LNV_CHECK_EQ_U64(f.ui->events.count, was[2] + 1u);
            d.events = events;
            d.event_count = 2u;
        }
        cu_close(&f);
    }
    LNV_CHECK(did && step > 5);
}

static void test_custom_too_many_levels(void)
{
    CuUi_ f;
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId id = 0u;
    LnvNode n = {0u};
    char name[2][16];
    uint32_t i;
    if (!cu_open(&f, LNV_WIDGETS_LAYOUT)) return;
    d.flags = LNV_WIDGET_CLASS_EXTENDS_BASE;
    d.state_size = 4u;
    d.state_align = 4u;
    snprintf(name[0], sizeof(name[0]), "Control");
    /* Node + Control already occupy 2 levels of the 64-level inheritance chain (KI-1266). */
    for (i = 1u; i <= LNV_UI_MAX_CLASS_LEVELS - 2u; ++i) {
        d.base = name[(i + 1u) % 2u];
        d.name = name[i % 2u];
        snprintf(name[i % 2u], sizeof(name[0]), "L%u", (unsigned)i);
        LNV_REQUIRE(lnv_ui_register_widget(f.ui, &d, &id) == LNV_OK);
    }
    LNV_CHECK_OK(lnv_node_create(f.ui, id, &n));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, n, LNV_PROP_WIDTH, lnv_length_dp(10.0f)));
    lnv_node_destroy(f.ui, n);
    d.base = name[(i + 1u) % 2u];
    d.name = "OneMore";
    CU_REFUSED(&f, &d, LNV_ERR_LIMIT_EXCEEDED, "'OneMore'", "64 classes");
    d.base = "L3";
    d.state_size = SIZE_MAX - 3u;
    CU_REFUSED(&f, &d, LNV_ERR_LIMIT_EXCEEDED, "'OneMore'", "state_size is too large");
    cu_close(&f);
}

/* ==== Which class goes on where another one ends (RFC-0043 §5.3) ============================= */

/* One of each callback; what they get is not looked at. */
static LnvResult cu_any_init(const LnvWidgetSelf *self) { LNV_UNUSED(self); return LNV_OK; }
static LnvMeasureResult cu_any_measure(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvMeasureResult r;
    LNV_UNUSED(self);
    LNV_UNUSED(c);
    r.size = lnv_vec2(50.0f, 50.0f);
    r.baseline = NAN;
    return r;
}
static void cu_any_arrange(const LnvWidgetSelf *self, LnvRect content) { LNV_UNUSED(self); LNV_UNUSED(content); }
static void cu_any_draw(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds) { LNV_UNUSED(self); LNV_UNUSED(canvas); LNV_UNUSED(bounds); }
static bool cu_any_event(const LnvWidgetSelf *self, LnvUiEvent *event) { LNV_UNUSED(self); LNV_UNUSED(event); return false; }
static void cu_any_semantics(const LnvWidgetSelf *self, LnvSemantics *out) { LNV_UNUSED(self); LNV_UNUSED(out); }
static void cu_any_changed(const LnvWidgetSelf *self, LnvPropId prop) { LNV_UNUSED(self); LNV_UNUSED(prop); }
static bool cu_any_hit(const LnvWidgetSelf *self, LnvVec2 at) { LNV_UNUSED(self); LNV_UNUSED(at); return true; }
static uint32_t cu_any_children(const LnvWidgetSelf *self, uint32_t *out, uint32_t max)
{
    LNV_UNUSED(self); LNV_UNUSED(out); LNV_UNUSED(max);
    return 0u;
}
static LnvResult cu_any_info(const LnvWidgetSelf *self, uint32_t sub, LnvSemanticInfo *info)
{
    LNV_UNUSED(self); LNV_UNUSED(sub); LNV_UNUSED(info);
    return LNV_OK;
}
static LnvResult cu_any_action(const LnvWidgetSelf *self, uint32_t sub, uint32_t action, const LnvValue *arg)
{
    LNV_UNUSED(self); LNV_UNUSED(sub); LNV_UNUSED(action); LNV_UNUSED(arg);
    return LNV_ERR_UNSUPPORTED;
}
static uint32_t cu_any_focused(const LnvWidgetSelf *self) { LNV_UNUSED(self); return 0u; }
static uint32_t cu_any_hit_sub(const LnvWidgetSelf *self, LnvVec2 at) { LNV_UNUSED(self); LNV_UNUSED(at); return 0u; }
static LnvResult cu_any_unit(const LnvWidgetSelf *self, uint32_t sub, uint32_t unit, uint32_t at, uint32_t *a, uint32_t *b)
{
    LNV_UNUSED(self); LNV_UNUSED(sub); LNV_UNUSED(unit); LNV_UNUSED(at); LNV_UNUSED(a); LNV_UNUSED(b);
    return LNV_ERR_UNSUPPORTED;
}
static LnvResult cu_any_rects(const LnvWidgetSelf *self, uint32_t sub, uint32_t a, uint32_t b, LnvRect *out, uint32_t max, uint32_t *n)
{
    LNV_UNUSED(self); LNV_UNUSED(sub); LNV_UNUSED(a); LNV_UNUSED(b); LNV_UNUSED(out); LNV_UNUSED(max); LNV_UNUSED(n);
    return LNV_ERR_UNSUPPORTED;
}
static LnvResult cu_any_text_hit(const LnvWidgetSelf *self, uint32_t sub, LnvVec2 at, uint32_t *out)
{
    LNV_UNUSED(self); LNV_UNUSED(sub); LNV_UNUSED(at); LNV_UNUSED(out);
    return LNV_ERR_UNSUPPORTED;
}
static bool cu_any_items(const LnvWidgetSelf *self, LnvVec2 at, LnvDragItems *out)
{
    LNV_UNUSED(self); LNV_UNUSED(at); LNV_UNUSED(out);
    return false;
}
static bool cu_any_place(const LnvWidgetSelf *self, LnvVec2 at, LnvDropPlace *out, LnvRect *mark)
{
    LNV_UNUSED(self); LNV_UNUSED(at); LNV_UNUSED(out); LNV_UNUSED(mark);
    return false;
}

static LnvWidgetCallbacks cu_all_callbacks(void)
{
    LnvWidgetCallbacks cb = lnv_widget_callbacks_init();
    cb.init = cu_any_init;
    cb.fini = cu_nothing_done;
    cb.measure = cu_any_measure;
    cb.arrange = cu_any_arrange;
    cb.draw = cu_any_draw;
    cb.event = cu_any_event;
    cb.semantics = cu_any_semantics;
    cb.property_changed = cu_any_changed;
    cb.hit_test = cu_any_hit;
    cb.semantic_virtual_children = cu_any_children;
    cb.semantic_info = cu_any_info;
    cb.semantic_action = cu_any_action;
    cb.semantic_focused_sub_id = cu_any_focused;
    cb.semantic_hit_test_sub_id = cu_any_hit_sub;
    cb.semantic_text_unit_range = cu_any_unit;
    cb.semantic_text_rects = cu_any_rects;
    cb.semantic_text_hit_test = cu_any_text_hit;
    cb.drag_items = cu_any_items;
    cb.drop_place = cu_any_place;
    return cb;
}

static bool cu_open_rest(CuUi_ *f)
{
    if (!cu_open(f, CU_ALL)) return false;
    LNV_CHECK_OK(lnv_ui_register_widget_calendar(f->ui));
    LNV_CHECK_OK(lnv_ui_register_widget_color_picker(f->ui));
    LNV_CHECK_OK(lnv_ui_register_widget_scroll_area(f->ui));
    LNV_CHECK_OK(lnv_ui_register_widget_effect_text(f->ui));
    LNV_CHECK_OK(lnv_ui_register_widget_animated_image(f->ui));
    LNV_CHECK_OK(lnv_ui_register_widget_particle_view(f->ui));
    LNV_CHECK_OK(lnv_ui_register_widget_tilt_view(f->ui));
    LNV_CHECK_OK(lnv_ui_register_widget_mirror_view(f->ui));
    LNV_CHECK_OK(lnv_ui_register_widget_glass_view(f->ui));
    return true;
}

static uint32_t cu_callbacks_of(const LnvWidgetCallbacks *cb)
{
    const char *fn = (const char *)cb + offsetof(LnvWidgetCallbacks, init);
    uint32_t bit, mask = 0u;
    for (bit = 1u; fn < (const char *)cb + sizeof(*cb); fn += sizeof(void (*)(void)), bit <<= 1u) {
        void (*f)(void);
        memcpy(&f, fn, sizeof(f));
        if (f != NULL) mask |= bit;
    }
    return mask;
}

/* What metagen writes is not checked when it is registered. */
static void test_custom_builtin_defaults(void)
{
    CuUi_ f;
    size_t i;
    if (!cu_open_rest(&f)) return;
    LNV_CHECK(f.ui->props.count > 100u);
    for (i = 0u; i < f.ui->props.count; ++i) {
        const LnvUiPropEntry_ *p = *LNV_VEC_AT(&f.ui->props, LnvUiPropEntry_ *, i);
        LnvValue v;
        lnv_uival_materialize_(f.ui, &p->default_val, &v);
        if (lnv_uival_validate_(f.ui, p, &v) != LNV_OK || !(p->min_value < p->max_value)) {
            printf("%s\n", p->name);
            LNV_CHECK(false);
        }
    }
    cu_close(&f);
}

/* Every built-in class as the base of one, in each of the ways to say it. */
static void test_custom_every_base(void)
{
    static const char *const open[] = {"AnimatedImage", "Button", "EffectText", "GlassView", "ListView", "MirrorView", "ParticleView", "ScrollArea", "ScrollView", "Slider",
                                       "TabView", "TableView", "Text", "TiltView", "TreeView"};
    CuUi_ f;
    size_t i, classes, stateful = 0u, opened = 0u;
    const LnvWidgetCallbacks all = cu_all_callbacks();
    LnvWidgetCallbacks one = lnv_widget_callbacks_init();
    one.fini = cu_nothing_done;
    if (!cu_open_rest(&f)) return;
    classes = f.ui->classes.count;
    for (i = 0u; i < classes; ++i) {
        const LnvUiClassEntry_ base = *lnv_uireg_class_by_slot_(f.ui, (uint32_t)i);
        const bool state = base.state_size > 0u;
        const uint32_t has = cu_callbacks_of(&base.resolved_cb);
        bool is_open = false;
        int how;
        size_t k;
        if (base.id >= LNV_UI_CUSTOM_ID_FIRST) continue;
        for (k = 0u; k < LNV_ARRAY_COUNT(open); ++k) is_open = is_open || strcmp(base.name, open[k]) == 0;
        stateful += state ? 1u : 0u;
        opened += is_open ? 1u : 0u;
        LNV_CHECK(!is_open || state);
        for (how = 0; how < 8; ++how) { /* 1: the flag, 2: one callback, 4: all of them */
            LnvWidgetClassDesc d = lnv_widget_class_desc_default();
            LnvWidgetClassId id = 0u;
            char name[64];
            const char *text;
            const bool flag = (how & 1) != 0, some = (how & 6) != 0;
            const bool extends = flag || (!some && is_open) || base.id == LNV_WIDGET_SCROLL_AREA; /* that one always */
            /* What the base has and the class does not fill in. */
            const uint32_t missing = (how & 4) != 0 ? 0u : has & ((how & 2) != 0 ? ~LNV_UI_CB_(fini) : ~0u);
            const bool fits = extends ? is_open || !state : !state || missing == 0u;
            LnvResult r;
            (void)snprintf(name, sizeof(name), "On%s%d", base.name, how);
            d.name = name;
            d.base = base.name;
            d.content = base.content;
            d.flags = flag ? LNV_WIDGET_CLASS_EXTENDS_BASE : 0u;
            if (some) d.callbacks = (how & 4) != 0 ? &all : &one;
            if (some) d.state_size = 8u;
            lnv_context_clear_error(f.ctx);
            r = lnv_ui_register_widget(f.ui, &d, &id);
            text = lnv_context_last_error(f.ctx);
            if (r != (fits ? LNV_OK : LNV_ERR_INVALID_ARGUMENT)) {
                printf("%s: %d: %s\n", name, (int)r, text);
                LNV_CHECK(false);
                continue;
            }
            if (!fits) {
                LNV_CHECK(strstr(text, name) != NULL && strstr(text, base.name) != NULL);
                LNV_CHECK(flag || is_open || strstr(text, "LNV_WIDGET_CLASS_EXTENDS_BASE") == NULL);
                if (flag || !some) { /* no code: the flag alone would not help */
                    for (k = 0u; flag && k < LNV_ARRAY_COUNT(open); ++k) LNV_CHECK(strstr(text, open[k]) != NULL);
                    LNV_CHECK(!flag || strstr(text, "ScrollArea") != NULL);
                    LNV_CHECK(!flag || strstr(text, "inside") != NULL);
                } else {
                    LNV_CHECK_EQ_INT(strstr(text, "LNV_WIDGET_CLASS_EXTENDS_BASE") != NULL, is_open); /* else that is no way out */
                    LNV_CHECK_EQ_INT(strstr(text, "inside of the widget") != NULL, !is_open);
                    LNV_CHECK_EQ_INT(strstr(text, "init") != NULL, (missing & LNV_UI_CB_(init)) != 0u);
                    LNV_CHECK_EQ_INT(strstr(text, "fini") != NULL, false);
                    LNV_CHECK_EQ_INT(strstr(text, "semantic_action") != NULL, (missing & LNV_UI_CB_(semantic_action)) != 0u);
                    LNV_CHECK_EQ_INT(strstr(text, "drop_place") != NULL, (missing & LNV_UI_CB_(drop_place)) != 0u);
                }
                continue;
            }
            {
                const LnvUiClassEntry_ *c = lnv_uireg_class_by_id_(f.ui, id);
                LNV_CHECK_EQ_INT(c->extends, extends);
                LNV_CHECK_EQ_U64(c->kind, extends && state ? base.kind : id);   /* that of EffectText is Text */
                LNV_CHECK(c->hooks == (extends ? base.hooks : NULL));
                LNV_CHECK(c->touch_part == (extends ? base.touch_part : NULL));
                LNV_CHECK(!extends || c->uses_builtin_strs == base.uses_builtin_strs);
                LNV_CHECK(!extends || c->uses_date_style == base.uses_date_style);
                LNV_CHECK(!extends || c->fonts_changed == base.fonts_changed);
            }
            if (strcmp(base.name, "Root") != 0) {
                LnvNode n = {0u};
                LNV_CHECK_OK(lnv_node_create(f.ui, id, &n));
                LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), n));
                cu_step(&f);
                lnv_node_destroy(f.ui, n);
            }
        }
    }
    LNV_CHECK_EQ_U64(opened, LNV_ARRAY_COUNT(open));
    LNV_CHECK(stateful > opened + 20u);
    cu_close(&f);
}

/* `init` of the base does not run in a class that has its own and does not say that it extends it: as it always was. */
static void test_custom_without_the_flag(void)
{
    LnvWidgetCallbacks cb[2];
    CuUi_ f;
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId id = 0u;
    LnvNode n = {0u};
    if (!cu_open(&f, LNV_WIDGETS_LAYOUT)) return;
    memset(&g_cu, 0, sizeof(g_cu));
    cb[0] = lnv_widget_callbacks_init();
    cb[0].init = cu_init_a;
    cb[0].event = cu_event_a;
    cb[0].fini = cu_fini_a;
    cb[1] = lnv_widget_callbacks_init();
    cb[1].init = cu_init_b;
    cb[1].event = cu_event_b;
    d.name = "Low";
    d.callbacks = &cb[0];
    LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, NULL));
    d.name = "High";
    d.base = "Low"; /* that has no state */
    d.callbacks = &cb[1];
    d.focusable = true;
    LNV_REQUIRE(lnv_ui_register_widget(f.ui, &d, &id) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, id, &n) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), n));
    LNV_CHECK_OK(lnv_node_focus(f.ui, n, LNV_FOCUS_PROGRAM));
    cu_key(&f);
    cu_step(&f);
    lnv_node_destroy(f.ui, n);
    CU_LOGGED("B.init B.event A.fini");
    cu_close(&f);
}

/* ==== What a class hears before its `init`, and after ======================================== */

typedef struct CuTwo_ {
    uint32_t ready; /* `init` has run */
} CuTwo_;

static uint32_t g_cu_heard[2], g_cu_early;

static LnvResult cu_low_init(const LnvWidgetSelf *self)
{
    ((CuTwo_ *)self->state)->ready = 1u;
    LNV_CHECK_OK(lnv_node_set_bool(self->ui, self->node, LNV_PROP_ENABLED, false)); /* its own default */
    (void)lnv_ui_dispatch(self->ui, self->node, LNV_UI_EVENT_FOCUS_GAINED, NULL);
    return LNV_OK;
}

static LnvResult cu_high_init(const LnvWidgetSelf *self)
{
    ((CuTwo_ *)self->state)->ready = 1u;
    return LNV_OK;
}

static void cu_hears(const LnvWidgetSelf *self, uint32_t level)
{
    g_cu_heard[level]++;
    if (((const CuTwo_ *)self->state)->ready == 0u) g_cu_early++;
}

static void cu_low_changed(const LnvWidgetSelf *self, LnvPropId prop) { LNV_UNUSED(prop); cu_hears(self, 0u); }
static void cu_high_changed(const LnvWidgetSelf *self, LnvPropId prop) { LNV_UNUSED(prop); cu_hears(self, 1u); }
static bool cu_low_event(const LnvWidgetSelf *self, LnvUiEvent *e) { LNV_UNUSED(e); cu_hears(self, 0u); return false; }

static bool cu_high_event(const LnvWidgetSelf *self, LnvUiEvent *e)
{
    cu_hears(self, 1u);
    if (e->type == LNV_UI_EVENT_KEY_DOWN) e->handled = true; /* the other way to say it */
    return false;
}

/* What `init` of the class below does to the node is not for one whose state is not there yet. */
static void test_custom_not_before_init(void)
{
    LnvWidgetCallbacks cb[2];
    CuUi_ f;
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId id = 0u, low = 0u;
    LnvNode n = {0u};
    if (!cu_open(&f, LNV_WIDGETS_LAYOUT)) return;
    g_cu_heard[0] = g_cu_heard[1] = g_cu_early = 0u;
    cb[0] = cb[1] = lnv_widget_callbacks_init();
    cb[0].init = cu_low_init;
    cb[0].property_changed = cu_low_changed;
    cb[0].event = cu_low_event;
    cb[1].init = cu_high_init;
    cb[1].property_changed = cu_high_changed;
    cb[1].event = cu_high_event;
    d.name = "Low";
    d.callbacks = &cb[0];
    d.state_size = sizeof(CuTwo_);
    d.focusable = true;
    LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, &low));
    d.name = "High";
    d.base = "Low";
    d.callbacks = &cb[1];
    d.flags = LNV_WIDGET_CLASS_EXTENDS_BASE;
    LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, &id));
    LNV_REQUIRE(lnv_node_create(f.ui, id, &n) == LNV_OK);
    LNV_CHECK_EQ_U64(g_cu_early, 0u);
    LNV_CHECK_EQ_U64(g_cu_heard[1], 0u);
    LNV_CHECK(g_cu_heard[0] >= 1u);
    /* From then on both hear everything, and `handled` is as good as returning true. */
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, n, LNV_PROP_ENABLED, true));
    LNV_CHECK_EQ_U64(g_cu_heard[1], 1u);
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), n));
    LNV_CHECK_OK(lnv_node_focus(f.ui, n, LNV_FOCUS_PROGRAM));
    cu_step(&f);
    g_cu_heard[0] = g_cu_heard[1] = 0u;
    cu_key(&f);
    cu_step(&f);
    LNV_CHECK(g_cu_heard[1] >= 1u);
    LNV_CHECK_EQ_U64(g_cu_heard[0], 0u);
    cu_close(&f);
}

/* The state of a class that the one of the node is derived from, but does not extend, is not in the node. */
static void test_custom_no_state_of_a_replaced_base(void)
{
    const LnvWidgetCallbacks all = cu_all_callbacks();
    CuUi_ f;
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId low = 0u, high = 0u;
    LnvNode n = {0u};
    void *state = &f;
    if (!cu_open(&f, LNV_WIDGETS_LAYOUT)) return;
    d.name = "Low";
    d.callbacks = &all;
    d.state_size = 64u;
    LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, &low));
    d.name = "High";
    d.base = "Low";
    d.state_size = 8u;
    LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, &high));
    LNV_REQUIRE(lnv_node_create(f.ui, high, &n) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_node_widget_state(f.ui, n, low, &state), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(state == NULL);
    LNV_CHECK_OK(lnv_node_widget_state(f.ui, n, high, &state));
    LNV_CHECK(state != NULL);
    lnv_node_destroy(f.ui, n);
    cu_close(&f);
}

/* A function of a control that is given a node of a class with a state of its own does not take that for the state of the control
 * (KI-2139). */
static void test_custom_state_is_not_that_of_the_base(void)
{
    static const char *const bases[] = {"ListView", "TreeView", "TableView", "TabView", "ScrollView", "VideoView", "Menu", "MenuItem",
                                        "Dialog", "Text", "RichText", "TextArea", "PropertyGrid"};
    const LnvWidgetCallbacks all = cu_all_callbacks();
    CuUi_ f;
    size_t i;
    if (!cu_open(&f, CU_ALL)) return;
    for (i = 0u; i < LNV_ARRAY_COUNT(bases); ++i) {
        LnvWidgetClassDesc d = lnv_widget_class_desc_default();
        LnvWidgetClassId id = 0u;
        LnvNode n = {0u}, child = {0u};
        LnvSemanticInfo info = lnv_semantic_info_init();
        LnvUiTextShown_ shown;
        LnvVideoSubtitleCue cue;
        char name[32];
        void *state = NULL;
        uint64_t before;
        LnvListViewDelegate dg = lnv_list_view_delegate_default();
        (void)snprintf(name, sizeof(name), "Own%s", bases[i]);
        d.name = name;
        d.base = bases[i];
        d.content = LNV_CONTENT_MULTIPLE;
        d.callbacks = &all;
        d.state_size = sizeof(uint64_t);
        d.focusable = true;
        LNV_REQUIRE(lnv_ui_register_widget(f.ui, &d, &id) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, id, &n) == LNV_OK);
        LNV_REQUIRE(lnv_node_widget_state(f.ui, n, id, &state) == LNV_OK && state != NULL);
        before = 0x0102030405060708ull;
        memcpy(state, &before, sizeof(before));
        LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &child));
        LNV_CHECK_OK(lnv_node_append(f.ui, n, child));
        LNV_CHECK_EQ_INT(lnv_list_view_set_model(f.ui, n, NULL), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_list_view_set_delegate(f.ui, n, &dg), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_tree_view_set_model(f.ui, n, NULL), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_table_view_set_model(f.ui, n, NULL), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_scroll_view_scroll_to(f.ui, n, lnv_vec2(1.0f, 1.0f), false), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_video_view_set_frame(f.ui, n, NULL, 0u, 0u), LNV_ERR_INVALID_ARGUMENT);
        memset(&cue, 0, sizeof(cue));
        LNV_CHECK_EQ_INT(lnv_video_view_set_subtitle(f.ui, n, &cue, 1u), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(!lnv_wb_text_shown_(f.ui, n, &shown));
        LNV_CHECK(lnv_wmenu_item_displayed_shortcut_(f.ui, n)[0] == '\0');
        /* These need no state: a class that fills in everything can be a menu or a dialog, as before. */
        if (strcmp(bases[i], "Menu") == 0) {
            LNV_CHECK_OK(lnv_menu_open(f.ui, n, lnv_ui_root(f.ui), LNV_POPUP_BELOW, lnv_vec2(0.0f, 0.0f)));
            cu_step(&f);
            lnv_menu_close(f.ui, n);
        } else if (strcmp(bases[i], "Dialog") == 0) {
            LNV_CHECK_OK(lnv_dialog_open(f.ui, n, lnv_ui_root(f.ui)));
            cu_step(&f);
            LNV_CHECK(lnv_dialog_is_open(f.ui, n));
            lnv_dialog_close(f.ui, n, 1);
        } else {
            LNV_CHECK_EQ_INT(lnv_menu_open(f.ui, n, lnv_ui_root(f.ui), LNV_POPUP_BELOW, lnv_vec2(0.0f, 0.0f)),
                             LNV_ERR_INVALID_ARGUMENT);
        }
        LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), n));
        LNV_CHECK_OK(lnv_node_scroll_into_view(f.ui, child, false));
        cu_step(&f);
        LNV_CHECK_OK(lnv_node_scroll_into_view(f.ui, child, false));
        LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(child), &info));
        (void)lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_node(child), LNV_SEM_ACTION_SELECT, NULL);
        LNV_CHECK(memcmp(state, &before, sizeof(before)) == 0);
        lnv_node_destroy(f.ui, n);
        if (lnv_test_current_failed()) {
            printf("%s\n", bases[i]);
            break;
        }
    }
    cu_close(&f);
}

/* A class of the application knows which events are its own. (Those of the built-in ones are in metadata/widgets.) */
static void test_custom_own_events(void)
{
    CuUi_ f;
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvEventDesc e[2];
    LnvWidgetClassId id = 0u;
    const LnvUiClassEntry_ *c;
    LnvUiEventType row = 0u;
    int user;
    if (!cu_open(&f, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC)) return;
    memset(e, 0, sizeof(e));
    e[0].name = "onRowPicked";
    e[0].routing = LNV_ROUTING_BUBBLE;
    e[1].name = "onScroll"; /* there already */
    e[1].routing = LNV_ROUTING_BUBBLE;
    d.name = "Rows";
    d.events = e;
    d.event_count = 2u;
    d.user = &user;
    LNV_REQUIRE(lnv_ui_register_widget(f.ui, &d, &id) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_find_event(f.ui, "onRowPicked", &row));
    c = lnv_uireg_class_by_id_(f.ui, id);
    LNV_REQUIRE(c->own_event_count == 2u);
    LNV_CHECK_EQ_U64(c->own_events[0], row);
    LNV_CHECK_EQ_U64(c->own_events[1], LNV_UI_EVENT_SCROLL);
    LNV_CHECK(c->user == &user);
    cu_close(&f);
}

/* ==== Each callback has the state of the class that it is from =============================== */

typedef struct CuAsk_ {
    uint32_t magic;           /* its class, which `init` has said */
} CuAsk_;

static uint32_t g_cu_asked[2];/* LNV_UI_CB_(...) of what has run, of the class below and of the one that goes on from it */

static void cu_asked(const LnvWidgetSelf *self, uint32_t level, uint32_t callback)
{
    const CuAsk_ *s = (const CuAsk_ *)self->state;
    if (s == NULL || s->magic != 0xC0DE0000u + level) {
        printf("callback %x of class %u has the state %08x\n", (unsigned)callback, (unsigned)level, s != NULL ? (unsigned)s->magic : 0u);
        LNV_CHECK(false);
    }
    g_cu_asked[level] |= callback;
}

static LnvResult cu_ask_init0(const LnvWidgetSelf *self)
{
    ((CuAsk_ *)self->state)->magic = 0xC0DE0000u;
    return LNV_OK;
}

static LnvResult cu_ask_init1(const LnvWidgetSelf *self)
{
    ((CuAsk_ *)self->state)->magic = 0xC0DE0001u;
    return LNV_OK;
}

static LnvMeasureResult cu_ask_size(void)
{
    LnvMeasureResult r;
    r.size = lnv_vec2(100.0f, 100.0f);
    r.baseline = NAN;
    return r;
}

static LnvResult cu_ask_info(uint32_t sub_id, LnvSemanticInfo *io)
{
    io->base.role = LNV_ROLE_TEXT_FIELD;
    io->base.actions |= LNV_SEM_ACTION_CLICK;
    LNV_UNUSED(sub_id);
    return LNV_OK;
}

/* A callback for the class below and for the one above. */
#define CU_ASK(type, name, params, result)                                                                     \
    static type cu_ask_##name##0 params { cu_asked(self, 0u, LNV_UI_CB_(name)); return result; }               \
    static type cu_ask_##name##1 params { cu_asked(self, 1u, LNV_UI_CB_(name)); return result; }
#define CU_ASK_VOID(name, params, other)                                                                       \
    static void cu_ask_##name##0 params { LNV_UNUSED(other); cu_asked(self, 0u, LNV_UI_CB_(name)); }           \
    static void cu_ask_##name##1 params { LNV_UNUSED(other); cu_asked(self, 1u, LNV_UI_CB_(name)); }

CU_ASK_VOID(fini, (const LnvWidgetSelf *self), self)
CU_ASK(LnvMeasureResult, measure, (const LnvWidgetSelf *self, LnvConstraints c), (LNV_UNUSED(c), cu_ask_size()))
CU_ASK_VOID(arrange, (const LnvWidgetSelf *self, LnvRect r), r)
CU_ASK(bool, event, (const LnvWidgetSelf *self, LnvUiEvent *e), (LNV_UNUSED(e), false))
CU_ASK_VOID(semantics, (const LnvWidgetSelf *self, LnvSemantics *out), out)
CU_ASK_VOID(property_changed, (const LnvWidgetSelf *self, LnvPropId prop), prop)
CU_ASK(bool, hit_test, (const LnvWidgetSelf *self, LnvVec2 at), (LNV_UNUSED(at), true))
CU_ASK(uint32_t, semantic_virtual_children, (const LnvWidgetSelf *self, uint32_t *ids, uint32_t max),
       (LNV_UNUSED(ids), LNV_UNUSED(max), 0u))
CU_ASK(LnvResult, semantic_info, (const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io), cu_ask_info(sub_id, io))
CU_ASK(LnvResult, semantic_action, (const LnvWidgetSelf *self, uint32_t sub_id, uint32_t action, const LnvValue *arg),
       (LNV_UNUSED(sub_id), LNV_UNUSED(action), LNV_UNUSED(arg), LNV_OK))
CU_ASK(uint32_t, semantic_focused_sub_id, (const LnvWidgetSelf *self), 0u)
CU_ASK(uint32_t, semantic_hit_test_sub_id, (const LnvWidgetSelf *self, LnvVec2 at), (LNV_UNUSED(at), 0u))
CU_ASK(LnvResult, semantic_text_unit_range, (const LnvWidgetSelf *self, uint32_t sub_id, uint32_t unit, uint32_t at, uint32_t *start,
       uint32_t *end), (LNV_UNUSED(sub_id), LNV_UNUSED(unit), *start = *end = at, LNV_OK))
CU_ASK(LnvResult, semantic_text_rects, (const LnvWidgetSelf *self, uint32_t sub_id, uint32_t start, uint32_t end, LnvRect *rects,
       uint32_t max, uint32_t *total),
       (LNV_UNUSED(sub_id), LNV_UNUSED(start), LNV_UNUSED(end), LNV_UNUSED(rects), LNV_UNUSED(max), *total = 0u, LNV_OK))
CU_ASK(LnvResult, semantic_text_hit_test, (const LnvWidgetSelf *self, uint32_t sub_id, LnvVec2 at, uint32_t *offset),
       (LNV_UNUSED(sub_id), LNV_UNUSED(at), *offset = 0u, LNV_OK))
CU_ASK(bool, drag_items, (const LnvWidgetSelf *self, LnvVec2 at, LnvDragItems *out), (LNV_UNUSED(at), LNV_UNUSED(out), false))
CU_ASK(bool, drop_place, (const LnvWidgetSelf *self, LnvVec2 at, LnvDropPlace *out, LnvRect *mark),
       (LNV_UNUSED(at), LNV_UNUSED(out), LNV_UNUSED(mark), false))
CU_ASK(uint32_t, touch_drag, (const LnvWidgetSelf *self, LnvVec2 at), (LNV_UNUSED(at), LNV_TOUCH_DRAG_X))

/* Fill in the callbacks of `level` that are in `which`. */
static LnvWidgetCallbacks cu_ask_callbacks(uint32_t level, uint32_t which)
{
    LnvWidgetCallbacks cb = lnv_widget_callbacks_init();
    cb.init = level == 0u ? cu_ask_init0 : cu_ask_init1;
#define CU_FILL(name) \
    if ((which & LNV_UI_CB_(name)) != 0u) cb.name = level == 0u ? cu_ask_##name##0 : cu_ask_##name##1
    CU_FILL(fini);
    CU_FILL(measure);
    CU_FILL(arrange);
    CU_FILL(event);
    CU_FILL(semantics);
    CU_FILL(property_changed);
    CU_FILL(hit_test);
    CU_FILL(semantic_virtual_children);
    CU_FILL(semantic_info);
    CU_FILL(semantic_action);
    CU_FILL(semantic_focused_sub_id);
    CU_FILL(semantic_hit_test_sub_id);
    CU_FILL(semantic_text_unit_range);
    CU_FILL(semantic_text_rects);
    CU_FILL(semantic_text_hit_test);
    CU_FILL(drag_items);
    CU_FILL(drop_place);
    CU_FILL(touch_drag);
#undef CU_FILL
    return cb;
}

/* Make everything run that a class can fill in, but `draw`, which needs a canvas (golden.*.ui_scroll_area_*). */
static void cu_ask_all(CuUi_ *f, LnvNode n)
{
    static const char *const types[] = {"text/plain"};
    const LnvSemanticId id = lnv_semantic_id_node(n);
    LnvSemanticInfo info = lnv_semantic_info_init();
    LnvDropInput in = lnv_drop_input_default();
    LnvDropReply reply;
    LnvDragItems items;
    LnvVec rows;
    LnvEvent ev;
    LnvRect rect;
    uint32_t a = 0u, b = 0u;
    cu_step(f);
    LNV_CHECK_EQ_U64(lnv_ui_hit_test(f->ui, lnv_vec2(5.0f, 5.0f)).id, n.id);
    LNV_CHECK_OK(lnv_node_set_int(f->ui, n, LNV_PROP_Z_INDEX, 1));
    LNV_CHECK_OK(lnv_node_focus(f->ui, n, LNV_FOCUS_PROGRAM));
    cu_key(f);
    LNV_CHECK_OK(lnv_ui_semantic_info(f->ui, id, &info));
    (void)lnv_ui_semantic_children_ex(f->ui, id, NULL, 0u);
    (void)lnv_ui_semantic_focused(f->ui);
    (void)lnv_ui_semantic_hit_test(f->ui, lnv_vec2(5.0f, 5.0f));
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f->ui, id, LNV_SEM_ACTION_CLICK, NULL));
    LNV_CHECK_OK(lnv_ui_semantic_text_unit_range(f->ui, id, 0u, 0u, &a, &b));
    LNV_CHECK_OK(lnv_ui_semantic_text_rects(f->ui, id, 0u, 0u, &rect, 1u, &a));
    LNV_CHECK_OK(lnv_ui_semantic_text_hit_test(f->ui, id, lnv_vec2(1.0f, 1.0f), &a));
    lnv_vec_init(&rows, &f->ta.iface, sizeof(LnvListRange), LNV_ALIGNOF(LnvListRange));
    LNV_CHECK_OK(lnv_uidrag_find_items_(f->ui, n, n, lnv_vec2(5.0f, 5.0f), false, &rows, &items, NULL));
    lnv_vec_destroy(&rows);
    in.phase = LNV_DROP_PHASE_OVER;
    in.position = lnv_vec2(5.0f, 5.0f);
    in.allowed = LNV_DRAG_ACTION_COPY;
    in.types = types;
    in.type_count = 1u;
    LNV_CHECK_OK(lnv_ui_drop_input(f->ui, LNV_VIEWPORT_MAIN, &in, &reply));
    in.phase = LNV_DROP_PHASE_LEAVE;
    LNV_CHECK_OK(lnv_ui_drop_input(f->ui, LNV_VIEWPORT_MAIN, &in, &reply));
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.timestamp_ns = f->t;
    ev.u.pointer.pointer_type = LNV_POINTER_TOUCH;
    ev.u.pointer.pointer_id = 7u;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.x = ev.u.pointer.y = 5.0f;
    LNV_CHECK_OK(lnv_ui_push_event(f->ui, &ev));
    ev.type = LNV_EVENT_POINTER_UP;
    LNV_CHECK_OK(lnv_ui_push_event(f->ui, &ev));
}

/* A class of two that fills in only one callback, whichever that is: that one has the state of its class, all the others have the
 * one of the class below. */
static void test_custom_each_callback_has_its_state(void)
{
    const uint32_t all = LNV_UI_CB_(fini) | LNV_UI_CB_(measure) | LNV_UI_CB_(arrange) | LNV_UI_CB_(event) | LNV_UI_CB_(semantics) |
                         LNV_UI_CB_(property_changed) | LNV_UI_CB_(hit_test) | LNV_UI_CB_(semantic_virtual_children) |
                         LNV_UI_CB_(semantic_info) | LNV_UI_CB_(semantic_action) | LNV_UI_CB_(semantic_focused_sub_id) |
                         LNV_UI_CB_(semantic_hit_test_sub_id) | LNV_UI_CB_(semantic_text_unit_range) | LNV_UI_CB_(semantic_text_rects) |
                         LNV_UI_CB_(semantic_text_hit_test) | LNV_UI_CB_(drag_items) | LNV_UI_CB_(drop_place) | LNV_UI_CB_(touch_drag);
    const uint32_t both = LNV_UI_CB_(fini) | LNV_UI_CB_(event) | LNV_UI_CB_(property_changed); /* the class below hears of these as well */
    uint32_t bit, count = 0u;
    for (bit = 1u; bit != 0u && bit <= all; bit <<= 1u) {
        CuUi_ f;
        LnvWidgetCallbacks low = cu_ask_callbacks(0u, all), up = cu_ask_callbacks(1u, bit);
        LnvWidgetClassDesc d = lnv_widget_class_desc_default();
        LnvWidgetClassId id = 0u;
        LnvNode n = {0u};
        if ((all & bit) == 0u) continue;
        count++;
        if (!cu_open(&f, LNV_WIDGETS_LAYOUT)) return;
        LNV_CHECK_OK(lnv_ui_enable_drag_drop(f.ui, NULL));
        d.name = "Low";
        d.callbacks = &low;
        d.state_size = sizeof(CuAsk_);
        d.focusable = true;
        d.semantic_role = LNV_ROLE_TEXT_FIELD;
        LNV_REQUIRE(lnv_ui_register_widget(f.ui, &d, &id) == LNV_OK);
        d.name = "Up";
        d.base = "Low";
        d.callbacks = &up;
        d.flags = LNV_WIDGET_CLASS_EXTENDS_BASE;
        LNV_REQUIRE(lnv_ui_register_widget(f.ui, &d, &id) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, id, &n) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_string(f.ui, n, LNV_PROP_DROP_TYPES, "*/*"));
        LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), n));
        g_cu_asked[0] = g_cu_asked[1] = 0u;
        cu_ask_all(&f, n);
        cu_step(&f);
        lnv_node_destroy(f.ui, n);
        if (g_cu_asked[1] != bit || g_cu_asked[0] != (all & ~(bit & ~both))) {
            printf("callback %x: the class ran %x, the one below ran %x, and not %x\n", (unsigned)bit, (unsigned)g_cu_asked[1],
                   (unsigned)g_cu_asked[0], (unsigned)(all & ~(bit & ~both) & ~g_cu_asked[0]));
            LNV_CHECK(false);
        }
        cu_close(&f);
    }
    LNV_CHECK_EQ_U64(count, 18u);
}

/* A value that a property does not take: which property, what the value is, and what it can be. */
static void test_custom_wrong_value(void)
{
    static const char *const names[] = {"one", "two"};
    static LnvPropertyDesc props[3];
    CuUi_ f;
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId id = 0u;
    LnvPropId count = 0u, kind = 0u;
    LnvNode n = {0u};
    LnvValue v;
    if (!cu_open(&f, 0u)) return;
    memset(props, 0, sizeof(props));
    props[0].name = "bytesPerRow";
    props[0].type = LNV_VALUE_INT32;
    props[0].default_value = lnv_value_int(16);
    props[0].min_value = 4.0f;
    props[0].max_value = 64.0f;
    props[1].name = "kindOfRow";
    props[1].type = LNV_VALUE_ENUM;
    props[1].value_names = names;
    props[1].value_name_count = 2u;
    d.name = "CuWrong";
    d.properties = props;
    d.property_count = 2u;
    LNV_REQUIRE(lnv_ui_register_widget(f.ui, &d, &id) == LNV_OK && lnv_node_create(f.ui, id, &n) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_find_property(f.ui, "bytesPerRow", &count));
    LNV_CHECK_OK(lnv_ui_find_property(f.ui, "kindOfRow", &kind));
    LNV_CHECK_EQ_INT(lnv_node_set_int(f.ui, n, count, 300), LNV_ERR_INVALID_ARGUMENT);
#define CU_SAYS(part) LNV_CHECK(strstr(lnv_context_last_error(f.ctx), part) != NULL)
    CU_SAYS("bytesPerRow");
    CU_SAYS("300");
    CU_SAYS("4 to 64");
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, n, count), 16);
    LNV_CHECK_EQ_INT(lnv_node_set_float(f.ui, n, count, 8.0f), LNV_ERR_INVALID_ARGUMENT);
    CU_SAYS("bytesPerRow");
    CU_SAYS("type");
    LNV_CHECK_EQ_INT(lnv_node_set_enum(f.ui, n, kind, 2u), LNV_ERR_INVALID_ARGUMENT);
    CU_SAYS("kindOfRow");
    CU_SAYS("2 value_names");
    LNV_CHECK_EQ_INT(lnv_node_set_float(f.ui, n, LNV_PROP_OPACITY, 1.5f), LNV_ERR_INVALID_ARGUMENT); /* and the built-in ones */
    CU_SAYS("opacity");
    CU_SAYS("0 to 1");
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_FLOAT;
    v.u.f = 7.0f;
    LNV_CHECK_EQ_INT(lnv_node_animate_to(f.ui, n, LNV_PROP_OPACITY, &v, 1000, lnv_easing_preset(LNV_EASE_LINEAR), NULL), LNV_ERR_INVALID_ARGUMENT);
    CU_SAYS("opacity");
    CU_SAYS("0 to 1");
#undef CU_SAYS
    lnv_node_destroy(f.ui, n);
    cu_close(&f);
}

/* KI-1266: Total inheritance depth (including built-in classes and non-EXTENDS_BASE subclasses)
 * must not exceed LNV_UI_MAX_CLASS_LEVELS (64) so base-class property and theme walks never truncate. */
static void test_custom_inheritance_depth_limit(void)
{
    CuUi_ f;
    LnvWidgetClassDesc d;
    LnvWidgetCallbacks cb;
    LnvWidgetClassId id = 0u;
    LnvNode n = {0u};
    char name[2][16];
    uint32_t i;

    if (!cu_open(&f, LNV_WIDGETS_BASIC)) return;

    /* 1. EXTENDS_BASE chain from Button (Node -> Control -> Button = 3 built-in levels). */
    d = lnv_widget_class_desc_default();
    d.flags = LNV_WIDGET_CLASS_EXTENDS_BASE;
    d.state_size = 4u;
    d.state_align = 4u;
    snprintf(name[0], sizeof(name[0]), "Button");
    for (i = 1u; i <= LNV_UI_MAX_CLASS_LEVELS - 3u; ++i) {
        d.base = name[(i + 1u) % 2u];
        d.name = name[i % 2u];
        snprintf(name[i % 2u], sizeof(name[0]), "EB%u", (unsigned)i);
        LNV_REQUIRE(lnv_ui_register_widget(f.ui, &d, &id) == LNV_OK);
    }
    LNV_CHECK_OK(lnv_node_create(f.ui, id, &n));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, n, LNV_PROP_WIDTH, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, n, LNV_PROP_ENABLED, false));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, n, LNV_PROP_TEXT, "ok"));
    lnv_node_destroy(f.ui, n);
    d.base = name[(i + 1u) % 2u];
    d.name = "EBOver";
    CU_REFUSED(&f, &d, LNV_ERR_LIMIT_EXCEEDED, "'EBOver'", "64 classes");

    /* 2. Non-EXTENDS_BASE chain from Control (Node -> Control = 2 built-in levels). */
    cb = lnv_widget_callbacks_init();
    cb.draw = cu_any_draw;
    d = lnv_widget_class_desc_default();
    d.callbacks = &cb;
    d.state_size = 4u;
    d.state_align = 4u;
    snprintf(name[0], sizeof(name[0]), "Control");
    for (i = 1u; i <= LNV_UI_MAX_CLASS_LEVELS - 2u; ++i) {
        d.base = name[(i + 1u) % 2u];
        d.name = name[i % 2u];
        snprintf(name[i % 2u], sizeof(name[0]), "PB%u", (unsigned)i);
        LNV_REQUIRE(lnv_ui_register_widget(f.ui, &d, &id) == LNV_OK);
    }
    LNV_CHECK_OK(lnv_node_create(f.ui, id, &n));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, n, LNV_PROP_WIDTH, lnv_length_dp(24.0f)));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, n, LNV_PROP_ENABLED, false));
    lnv_node_destroy(f.ui, n);
    d.base = name[(i + 1u) % 2u];
    d.name = "PBOver";
    CU_REFUSED(&f, &d, LNV_ERR_LIMIT_EXCEEDED, "'PBOver'", "64 classes");

    cu_close(&f);
}

/* KI-2152: registering a custom class with a built-in property name before the built-in class
 * must not strip the built-in property's flags or limits once the built-in class registers. */
static void test_custom_before_builtin_restores_flags_and_limits(void)
{
    int mode;
    for (mode = 0; mode < 2; ++mode) {
        CuUi_ f;
        LnvPropertyDesc p;
        LnvWidgetClassDesc d = lnv_widget_class_desc_default();
        LnvWidgetClassId cid = 0u;
        LnvPropertyInfo info;
        LnvNode lv = {0u};

        if (!cu_open(&f, LNV_WIDGETS_LAYOUT)) return;
        memset(&p, 0, sizeof(p));
        p.name = "itemExtent";
        p.type = LNV_VALUE_FLOAT;
        if (mode == 1) {
            /* Narrow custom range that excludes ListView's 0.0 default must not block ListView registration. */
            p.min_value = 10.0f;
            p.max_value = 20.0f;
            p.default_value.type = LNV_VALUE_FLOAT;
            p.default_value.u.f = 15.0f;
        }
        d.name = "EarlyExtent";
        d.properties = &p;
        d.property_count = 1u;
        LNV_REQUIRE(lnv_ui_register_widget(f.ui, &d, &cid) == LNV_OK);

        LNV_REQUIRE(lnv_ui_register_builtin_widgets(f.ui, LNV_WIDGETS_EXTENDED) == LNV_OK);
        LNV_CHECK_OK(lnv_ui_property_info(f.ui, LNV_PROP_ITEM_EXTENT, &info));
        LNV_CHECK(info.min_value == 0.0f && info.max_value == INFINITY);
        LNV_CHECK((info.flags & LNV_PROP_AFFECTS_MEASURE) != 0u);

        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_LIST_VIEW, &lv) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), lv));
        LNV_CHECK_NEAR(lnv_node_get_float(f.ui, lv, LNV_PROP_ITEM_EXTENT), 0.0f, 0.0f);
        LNV_CHECK_EQ_INT(lnv_node_set_float(f.ui, lv, LNV_PROP_ITEM_EXTENT, -5.0f), LNV_ERR_INVALID_ARGUMENT);
        cu_step(&f);
        LNV_CHECK_OK(lnv_node_set_float(f.ui, lv, LNV_PROP_ITEM_EXTENT, 32.0f));
        LNV_CHECK(lnv_ui_needs_frame(f.ui, NULL));
        lnv_node_destroy(f.ui, lv);
        cu_close(&f);
    }
}

/* ==== A widget that asks for the insets while it is laid out (RFC-0025 section 4.3) ============ */

/* As high as the keyboard and the safe area below. `first` and `last` do not ask. */
static float cu_in_high;
static uint32_t cu_in_measured, cu_in_arranged, cu_in_others;
static bool cu_in_at_arrange;

static float cu_in_ask(const LnvWidgetSelf *self)
{
    LnvUiSafeInsets in = lnv_ui_safe_insets_default();
    LNV_CHECK_OK(lnv_ui_get_safe_insets(self->ui, &in));
    return in.ime.bottom + in.safe.bottom;
}

static LnvMeasureResult cu_in_measure(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvMeasureResult r;
    LNV_UNUSED(c);
    cu_in_measured++;
    r.size = lnv_vec2(10.0f, cu_in_at_arrange ? 5.0f : cu_in_ask(self));
    r.baseline = NAN;
    return r;
}

static void cu_in_arrange(const LnvWidgetSelf *self, LnvRect content)
{
    LNV_UNUSED(content);
    cu_in_arranged++;
    if (cu_in_at_arrange) cu_in_high = cu_in_ask(self);
}

static LnvMeasureResult cu_in_other(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvMeasureResult r;
    LNV_UNUSED(self);
    LNV_UNUSED(c);
    cu_in_others++;
    r.size = lnv_vec2(10.0f, 10.0f);
    r.baseline = NAN;
    return r;
}

static void test_custom_asks_for_insets(void)
{
    enum { MANY = 12 };       /* more than the interface remembers one by one */
    static const LnvSafeAreaMode mode[2] = {LNV_SAFE_AREA_AUTO, LNV_SAFE_AREA_MANUAL};
    uint32_t m, at, many;
    for (m = 0u; m < 2u; ++m) {
        for (at = 0u; at < 2u; ++at) {
            for (many = 1u; many <= MANY; many += MANY - 1u) {
                CuUi_ f;
                LnvWidgetClassDesc d = lnv_widget_class_desc_default();
                LnvWidgetCallbacks asks_cb = lnv_widget_callbacks_init(), quiet_cb = lnv_widget_callbacks_init();
                LnvWidgetClassId asks = 0u, quiet = 0u;
                LnvNode col, box, other, n[MANY];
                LnvUiSafeInsets in = lnv_ui_safe_insets_default();
                uint32_t i, measured, others;
                LNV_REQUIRE(cu_open(&f, CU_ALL));
                cu_in_at_arrange = at != 0u;
                cu_in_measured = cu_in_arranged = cu_in_others = 0u;
                d.name = "Asks";
                asks_cb.measure = cu_in_measure;
                asks_cb.arrange = cu_in_arrange;
                d.callbacks = &asks_cb;
                LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, &asks));
                d = lnv_widget_class_desc_default();
                d.name = "Quiet";
                quiet_cb.measure = cu_in_other;
                d.callbacks = &quiet_cb;
                LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, &quiet));
                LNV_CHECK_OK(lnv_ui_set_safe_area_mode(f.ui, mode[m]));
                LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &col));
                LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &box));
                LNV_CHECK_OK(lnv_node_create(f.ui, quiet, &other));
                LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), col));
                LNV_CHECK_OK(lnv_node_append(f.ui, col, box));
                LNV_CHECK_OK(lnv_node_append(f.ui, col, other));
                for (i = 0u; i < many; ++i) {
                    LNV_CHECK_OK(lnv_node_create(f.ui, asks, &n[i]));
                    LNV_CHECK_OK(lnv_node_append(f.ui, box, n[i]));
                }
                cu_step(&f);
                cu_step(&f);
                measured = cu_in_measured;
                others = cu_in_others;
                cu_step(&f);
                LNV_CHECK_EQ_U64(cu_in_measured, measured);     /* nothing is different: nobody is asked */

                for (i = 1u; i <= 3u; ++i) {                    /* the keyboard slides in */
                    in.ime = lnv_thickness(0.0f, 0.0f, 0.0f, 7.0f * (float)i);
                    in.ime_visible = true;
                    LNV_CHECK_OK(lnv_ui_set_safe_insets(f.ui, &in));
                    cu_step(&f);
                    LNV_CHECK_NEAR(at != 0u ? cu_in_high : lnv_node_bounds(f.ui, n[many - 1u]).h, 7.0f * (float)i, 0.01f);
                }
                if (many == 1u) LNV_CHECK_EQ_U64(cu_in_others, others);   /* the others are left alone */
                in.safe.bottom = 4.0f;                          /* a bar of the system comes, and the window has its size */
                LNV_CHECK_OK(lnv_ui_set_safe_insets(f.ui, &in));
                cu_step(&f);
                LNV_CHECK_NEAR(at != 0u ? cu_in_high : lnv_node_bounds(f.ui, n[0]).h, 25.0f, 0.01f);

                for (i = 0u; i < many; ++i) lnv_node_destroy(f.ui, n[i]);   /* those who asked are gone */
                in.ime.bottom = 50.0f;
                LNV_CHECK_OK(lnv_ui_set_safe_insets(f.ui, &in));
                cu_step(&f);
                cu_close(&f);
            }
        }
    }
}

LNV_TEST_SUITE(ui_custom) = {
    {"ui.custom.zeroed_property", test_custom_zeroed_property},
    {"ui.custom.known_property", test_custom_known_property},
    {"ui.custom.zeroed_align", test_custom_zeroed_align},
    {"ui.custom.errors_have_text", test_custom_errors_have_text},
    {"ui.custom.names", test_custom_names},
    {"ui.custom.property_does_not_apply", test_custom_property_does_not_apply},
    {"ui.custom.old_sizes", test_custom_old_sizes},
    {"ui.custom.three_levels", test_custom_three_levels},
    {"ui.custom.init_fails", test_custom_init_fails},
    {"ui.custom.init_fails_in_a_handler", test_custom_init_fails_in_a_handler},
    {"ui.custom.destroyed_in_a_callback", test_custom_destroyed_in_a_callback},
    {"ui.custom.out_of_memory", test_custom_out_of_memory},
    {"ui.custom.too_many_levels", test_custom_too_many_levels},
    {"ui.custom.inheritance_depth_limit", test_custom_inheritance_depth_limit},
    {"ui.custom.builtin_defaults", test_custom_builtin_defaults},
    {"ui.custom.every_base", test_custom_every_base},
    {"ui.custom.without_the_flag", test_custom_without_the_flag},
    {"ui.custom.not_before_init", test_custom_not_before_init},
    {"ui.custom.no_state_of_a_replaced_base", test_custom_no_state_of_a_replaced_base},
    {"ui.custom.state_is_not_that_of_the_base", test_custom_state_is_not_that_of_the_base},
    {"ui.custom.own_events", test_custom_own_events},
    {"ui.custom.each_callback_has_its_state", test_custom_each_callback_has_its_state},
    {"ui.custom.wrong_value", test_custom_wrong_value},
    {"ui.custom.asks_for_insets", test_custom_asks_for_insets},
    {"ui.custom.before_builtin_restores_flags_and_limits", test_custom_before_builtin_restores_flags_and_limits},
};
LNV_TEST_SUITE_COUNT(ui_custom);
