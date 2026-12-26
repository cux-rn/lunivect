/*
 * Layouts with the widgets of an application (RFC-0043 §9): what lnv_layout_schema_create finds in a UI, loading with
 * LnvLayoutLoadDesc.schema, and that a widget from a layout is the same as one made in C.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core/thread.h"
#include "lunivect/layout.h"
#include "lunivect/ui_custom.h"
#include "lunivect/ui_widgets.h"
#include "lnvl_binary.h"
#include "lnvl_sema.h"
#include "lnvl_syntax.h"
#if defined(LNV_TEST_WIDGETS_JSON)
#include "lnvl_widgets_json.h"
#endif

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LW_ALL (LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO)

typedef struct LwUi_ {
    LnvTrackingAllocator ta;
    LnvContext *ctx;
    LnvUi *ui;
    int64_t t;
    LnvLogSink sink;
    char warnings[4096];
} LwUi_;

static void lw_log(void *user, const LnvLogRecord *rec)
{
    LwUi_ *f = (LwUi_ *)user;
    const size_t len = strlen(f->warnings);
    if (rec->level == LNV_LOG_WARN) snprintf(f->warnings + len, sizeof(f->warnings) - len, "%s\n", rec->message);
}

static bool lw_open(LwUi_ *f, uint32_t groups)
{
    LnvContextDesc cd = lnv_context_desc_default();
    memset(f, 0, sizeof(*f));
    lnv_tracking_allocator_init(&f->ta, NULL);
    f->sink = lnv_log_sink_init();
    f->sink.write = lw_log;
    f->sink.user = f;
    f->sink.min_level = LNV_LOG_WARN;
    cd.allocator = &f->ta.iface;
    cd.log = &f->sink;
    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK || lnv_ui_create(f->ctx, NULL, &f->ui) != LNV_OK ||
        lnv_ui_register_builtin_widgets(f->ui, groups) != LNV_OK) {
        LNV_CHECK(false);
        return false;
    }
    return true;
}

static void lw_step(LwUi_ *f)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    f->t += 16666667;
    fi.time_ns = f->t;
    fi.width = 400.0f;
    fi.height = 300.0f;
    LNV_CHECK_OK(lnv_ui_begin_frame(f->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(f->ui));
}

static void lw_close(LwUi_ *f)
{
    LnvAllocStats st;
    lnv_ui_destroy(f->ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(f->ctx), 0u);
    lnv_context_destroy(f->ctx);
    lnv_tracking_allocator_stats(&f->ta, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&f->ta);
}

/* ==== Classes ================================================================================ */

static const char *const k_lw_modes[] = {"hex", "octal", "binary"};
static const char *const k_lw_parts[] = {"offsets", "bytes", "text"};

static const LnvPropertyDesc k_lw_hex_props[] = {
    {.name = "bytesPerRow", .type = LNV_VALUE_INT32, .flags = LNV_PROP_BINDABLE,
     .default_value = {.type = LNV_VALUE_INT32, .u.i = 16}, .min_value = 1.0f, .max_value = 64.0f},
    {.name = "readOnly", .type = LNV_VALUE_BOOL, .flags = LNV_PROP_BINDABLE},
    {.name = "radix", .type = LNV_VALUE_ENUM, .value_names = k_lw_modes, .value_name_count = 3u},
    {.name = "shown", .type = LNV_VALUE_FLAGS, .value_names = k_lw_parts, .value_name_count = 3u},
    {.name = "zoom", .type = LNV_VALUE_FLOAT, .flags = LNV_PROP_ANIMATABLE,
     .default_value = {.type = LNV_VALUE_FLOAT, .u.f = 1.0f}, .min_value = 0.1f, .max_value = INFINITY},
    {.name = "lineBrush", .type = LNV_VALUE_BRUSH, .flags = LNV_PROP_AFFECTS_RENDER | LNV_PROP_INHERITS},
    {.name = "ruler", .type = LNV_VALUE_NODE},
    {.name = "HexView.column", .type = LNV_VALUE_INT32, .flags = LNV_PROP_ATTACHED},
};
static const LnvEventDesc k_lw_hex_events[] = {{"onSelectionChange", LNV_ROUTING_BUBBLE}, {"onHexEdit", LNV_ROUTING_DIRECT}};

static LnvWidgetClassId lw_register(LnvUi *ui, const char *name, const char *base, LnvWidgetContent content,
                                    const LnvPropertyDesc *props, uint32_t prop_count, const LnvEventDesc *events,
                                    uint32_t event_count)
{
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId id = 0u;
    d.name = name;
    d.base = base;
    d.content = content;
    d.properties = props;
    d.property_count = prop_count;
    d.events = events;
    d.event_count = event_count;
    d.focusable = true;
    if (lnv_ui_register_widget(ui, &d, &id) != LNV_OK) {
        printf("%s\n", lnv_context_last_error(lnv_ui_context(ui)));
        LNV_CHECK(false);
    }
    return id;
}

static LnvWidgetClassId lw_hex_view(LnvUi *ui)
{
    LNV_CHECK_OK(lnv_ui_register_widget_scroll_area(ui)); /* in no group */
    return lw_register(ui, "HexView", "ScrollArea", LNV_CONTENT_NONE, k_lw_hex_props, LNV_ARRAY_COUNT(k_lw_hex_props), k_lw_hex_events,
                       LNV_ARRAY_COUNT(k_lw_hex_events));
}

/* ==== Loading ================================================================================ */

static LnvLayoutSchema *lw_schema(LwUi_ *f)
{
    LnvLayoutSchema *s = NULL;
    LNV_CHECK_OK(lnv_layout_schema_create(f->ui, &s));
    return s;
}

/* Load `text`, which has to give `want`; the diagnostics go to `out` as "CODE line message | hint\n". */
static LnvLayoutDoc *lw_load(LwUi_ *f, const char *text, LnvLayoutSchema *schema, LnvResult want, char *out, size_t cap)
{
    LnvLayoutLoadDesc ld = lnv_layout_load_desc_default();
    LnvLayoutDiagList *diags = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvResult r;
    uint32_t i;
    size_t at = 0u;
    ld.schema = schema;
    r = lnv_layout_load_text(f->ctx, text, strlen(text), &ld, &doc, &diags);
    out[0] = '\0';
    for (i = 0u; i < lnv_layout_diag_count(diags) && at < cap; ++i) {
        LnvLayoutDiag d;
        int n;
        LNV_CHECK_OK(lnv_layout_diag_get(diags, i, &d));
        n = snprintf(out + at, cap - at, "%s %u %s | %s\n", d.code, (unsigned)d.line, d.message, d.hint != NULL ? d.hint : "");
        if (n < 0) break;
        at += (size_t)n;
    }
    lnv_layout_diag_list_destroy(diags);
    if (r != want) printf("%s\n%s", text, out);
    LNV_CHECK_EQ_INT(r, want);
    return doc;
}

static LnvLayoutInstance *lw_show(LwUi_ *f, LnvLayoutDoc *doc, LnvModel *model)
{
    LnvLayoutInstantiateDesc id = lnv_layout_instantiate_desc_default();
    LnvLayoutInstance *inst = NULL;
    id.model = model;
    LNV_CHECK_OK(lnv_layout_instantiate(f->ui, doc, &id, &inst));
    return inst;
}

static LnvValue lw_get(const LnvUi *ui, LnvNode n, const char *name)
{
    LnvPropId prop = 0u;
    LnvValue v;
    memset(&v, 0, sizeof(v));
    LNV_CHECK_OK(lnv_ui_find_property(ui, name, &prop));
    LNV_CHECK_OK(lnv_node_get(ui, n, prop, &v));
    return v;
}

static void lw_count(LnvUi *ui, LnvUiEvent *event, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(event);
    ++*(int *)user;
}

static const char k_lw_hint[] =
    "if it is a widget of the application, pass LnvLayoutLoadDesc.schema, or --widgets to layoutc\n";
static const char k_lw_hint_again[] = "if it is a widget of the application, register it before lnv_layout_schema_create, or export "
                                      "the file for --widgets again\n";

/* The same text with and without the widgets of the application. */
static void test_lw_with_and_without(void)
{
    static const char text[] = "--! lnvl 1\n"
                               "{ Column;\n"
                               "  { HexView; id = \"hex\"; bytesPerRow = 24; readOnly = bind \"locked\"; radix = \"octal\";\n"
                               "    shown = { \"offsets\", \"text\" }; zoom = 1.5; width = 200; height = 100;\n"
                               "    onSelectionChange = \"selected\"; [\"HexView.column\"] = 3; };\n"
                               "}\n";
    LwUi_ f;
    LnvLayoutSchema *schema;
    LnvLayoutDoc *doc;
    LnvLayoutInstance *inst;
    LnvStore *store = NULL;
    LnvUiEventType ev = 0u;
    LnvValue v;
    LnvNode hex;
    char diags[1024], want[512];
    int calls = 0;
    if (!lw_open(&f, LW_ALL)) return;
    (void)lw_hex_view(f.ui);

    doc = lw_load(&f, text, NULL, LNV_ERR_PARSE, diags, sizeof(diags));
    LNV_CHECK(doc == NULL);
    /* One error for the widget, one for the attached property, whose class is not known either; none for its event. */
    snprintf(want, sizeof(want), "LNVL3001 3 unknown widget or component 'HexView' | %sLNVL3002 5 unknown attached property 'HexView.column' | \n",
             k_lw_hint);
    LNV_CHECK(strcmp(diags, want) == 0);
    if (strcmp(diags, want) != 0) printf("%s", diags);

    schema = lw_schema(&f);
    LNV_CHECK(f.warnings[0] == '\0');
    doc = lw_load(&f, text, schema, LNV_OK, diags, sizeof(diags));
    LNV_CHECK(diags[0] == '\0');
    lnv_layout_schema_release(schema); /* the document has its own reference */
    LNV_CHECK_OK(lnv_store_create(f.ctx, NULL, &store));
    v = lnv_value_bool(true);
    LNV_CHECK_OK(lnv_store_set(store, "locked", &v));
    LNV_CHECK_OK(lnv_ui_register_handler(f.ui, "selected", lw_count, &calls));
    inst = lw_show(&f, doc, lnv_store_model(store));
    lnv_layout_doc_release(doc);
    lw_step(&f);
    hex = lnv_ui_find(f.ui, lnv_ui_root(f.ui), "hex");
    LNV_CHECK_EQ_INT(lw_get(f.ui, hex, "bytesPerRow").u.i, 24);
    LNV_CHECK(lw_get(f.ui, hex, "readOnly").u.b);
    LNV_CHECK_EQ_U64(lw_get(f.ui, hex, "radix").u.bits, 1u);
    LNV_CHECK_EQ_U64(lw_get(f.ui, hex, "shown").u.bits, 5u);
    LNV_CHECK_NEAR(lw_get(f.ui, hex, "zoom").u.f, 1.5f, 0.0f);
    LNV_CHECK_EQ_INT(lw_get(f.ui, hex, "HexView.column").u.i, 3);
    v = lnv_value_bool(false);
    LNV_CHECK_OK(lnv_store_set(store, "locked", &v));
    lw_step(&f);
    LNV_CHECK(!lw_get(f.ui, hex, "readOnly").u.b);
    LNV_CHECK_OK(lnv_ui_find_event(f.ui, "onSelectionChange", &ev));
    LNV_CHECK_OK(lnv_ui_dispatch(f.ui, hex, ev, NULL));
    LNV_CHECK_EQ_INT(calls, 1);
    lnv_layout_instance_destroy(inst);
    lnv_store_destroy(store);
    lw_close(&f);
}

/* Everything that can be wrong about such a widget is said while loading. */
static void test_lw_mistakes(void)
{
    static const struct {
        const char *node, *want;
    } cases[] = {
        {"{ HexVeiw; }", "LNVL3001 2 unknown widget or component 'HexVeiw' | did you mean 'HexView'? if it is a widget of the application, "
                         "register it before lnv_layout_schema_create, or export the file for --widgets again\n"},
        {"{ Hexagon; }", "LNVL3001 2 unknown widget or component 'Hexagon' | if it is a widget of the application, register it before "
                         "lnv_layout_schema_create, or export the file for --widgets again\n"},
        {"{ HexView; bytesPerRwo = 4; }", "LNVL3002 2 'HexView' has no property 'bytesPerRwo' | did you mean 'bytesPerRow'?\n"},
        {"{ HexView; ruller = 4; }", "LNVL3002 2 'HexView' has no property 'ruller' | \n"},
        {"{ HexView; onSelect = \"x\"; }", "LNVL3008 2 'HexView' has no event 'onSelect' | \n"},
        {"{ HexView; radix = \"hexx\"; }", "LNVL3005 2 unknown enum value 'hexx' for property 'radix' | did you mean 'hex'?\n"},
        {"{ HexView; bytesPerRow = 65; }", "LNVL3004 2 "},
        {"{ HexView; bytesPerRow = 0; }", "LNVL3004 2 "},
        {"{ HexView; bytesPerRow = \"16\"; }", "LNVL3003 2 "},
        {"{ HexView; zoom = 0.09; }", "LNVL3004 2 "},
        {"{ HexView; ruler = { Text; }; }", "LNVL3002 2 property 'ruler' of 'HexView' can only be set in C | \n"},
        {"{ HexView; ruler = 5; }", "LNVL3002 2 property 'ruler' of 'HexView' can only be set in C | \n"},
        {"{ HexView; style = { ruler = 5; }; }", "LNVL3002 2 property 'ruler' of 'HexView' can only be set in C | \n"},
        {"{ HexView; ruler = nil; }", "LNVL3002 2 property 'ruler' of 'HexView' can only be set in C | \n"},
        {"{ HexView; { Text; }; }", "LNVL3007 2 'HexView' does not accept child nodes (content model: none) | \n"},
        {"{ OneView; { Text; }; { Text; }; }", "LNVL3007 2 'OneView' accepts at most 1 child node (content model: single), got 2 | \n"},
        {"{ OneView; bytesPerRow = 4; }", "LNVL3002 2 'OneView' has no property 'bytesPerRow' | \n"},
        {"{ HexView; [\"HexView.colunm\"] = 1; }", "LNVL3002 2 unknown attached property 'HexView.colunm' | did you mean '[\"HexView.column\"]'?\n"},
        {"{ HexView; [\"a.text\"] = 1; }", "LNVL3002 2 unknown attached property 'a.text' | \n"},
        {"{ HexView; style = { radix = \"none\"; }; }", "LNVL3005 2 unknown enum value 'none' for property 'radix' | \n"},
        {"{ HexView; style = { ruler = nil; }; }", "LNVL3002 2 property 'ruler' of 'HexView' can only be set in C | \n"},
    };
    static const char *const right[] = {
        "{ HexView; zoom = 0.1; }", "{ HexView; zoom = 1000000; bytesPerRow = 64; }", "{ OneView; { Text; }; }", "{ HexView; radix = nil; }",
        "{ HexView; smoothScroll = false; onScroll = \"x\"; accessibleName = \"n\"; onHexEdit = cmd \"edit\"; }",
        "{ Component; name = \"Hexa\"; { HexView; }; }",
    };
    LwUi_ f;
    LnvLayoutSchema *schema;
    char diags[1024], text[256];
    size_t i;
    if (!lw_open(&f, LW_ALL)) return;
    (void)lw_hex_view(f.ui);
    (void)lw_register(f.ui, "OneView", NULL, LNV_CONTENT_SINGLE, NULL, 0u, NULL, 0u);
    schema = lw_schema(&f);
    for (i = 0u; i < LNV_ARRAY_COUNT(cases); ++i) {
        const size_t len = strlen(cases[i].want);
        snprintf(text, sizeof(text), "--! lnvl 1\n%s\n", cases[i].node);
        LNV_CHECK(lw_load(&f, text, schema, LNV_ERR_PARSE, diags, sizeof(diags)) == NULL);
        /* Those that end in a space say more, which is the same for built-in widgets. */
        if (strncmp(diags, cases[i].want, len) != 0 || (cases[i].want[len - 1u] == '\n' && diags[len] != '\0')) {
            printf("%s\n  %s  instead of\n  %s\n", cases[i].node, diags, cases[i].want);
            LNV_CHECK(false);
        }
    }
    for (i = 0u; i < LNV_ARRAY_COUNT(right); ++i) {
        snprintf(text, sizeof(text), "--! lnvl 1\n%s\n", right[i]);
        lnv_layout_doc_release(lw_load(&f, text, schema, LNV_OK, diags, sizeof(diags)));
        LNV_CHECK(diags[0] == '\0');
        if (diags[0] != '\0') printf("%s\n  %s", right[i], diags);
    }
    /* A component cannot be called like a widget of the application. */
    LNV_CHECK(lw_load(&f, "--! lnvl 1\n{ Component; name = \"HexView\"; { Text; }; }\n", schema, LNV_ERR_PARSE, diags, sizeof(diags)) == NULL);
    LNV_CHECK(strstr(diags, "LNVL3006 2 Component name 'HexView' conflicts with the application's widget") != NULL);
    LNV_CHECK(lw_load(&f, "--! lnvl 1\n{ Component; name = \"Button\"; { Text; }; }\n", schema, LNV_ERR_PARSE, diags, sizeof(diags)) == NULL);
    LNV_CHECK(strstr(diags, "conflicts with built-in widget") != NULL);
    /* Style sheets say the same about widgets. */
    LNV_CHECK(lw_load(&f, "--! lnvl 1\n{ StyleSheet; rules = { [\"HexVeiw\"] = { radix = \"hex\"; }; }; }\n", schema, LNV_ERR_PARSE, diags,
                      sizeof(diags)) == NULL);
    snprintf(text, sizeof(text), "LNVL3001 2 unknown widget 'HexVeiw' in style selector | did you mean 'HexView'? %s", k_lw_hint_again);
    LNV_CHECK(strcmp(diags, text) == 0);
    LNV_CHECK(lw_load(&f, "--! lnvl 1\n{ StyleSheet; rules = { [\"HexView\"] = { radix = \"hex\"; }; }; }\n", NULL, LNV_ERR_PARSE, diags,
                      sizeof(diags)) == NULL);
    snprintf(text, sizeof(text), "LNVL3001 2 unknown widget 'HexView' in style selector | %s", k_lw_hint);
    LNV_CHECK(strcmp(diags, text) == 0);
    lnv_layout_schema_release(schema);
    lw_close(&f);
}

/* ==== The same as in C ======================================================================= */

static bool lw_value_eq(const LnvValue *a, const LnvValue *b)
{
    uint32_t i;
    if (a->type != b->type) return false;
    switch (a->type) {
    case LNV_VALUE_BOOL: return a->u.b == b->u.b;
    case LNV_VALUE_INT32: return a->u.i == b->u.i;
    case LNV_VALUE_FLOAT: return a->u.f == b->u.f;
    case LNV_VALUE_LENGTH: return a->u.length.value == b->u.length.value && a->u.length.unit == b->u.length.unit;
    case LNV_VALUE_COLOR: return memcmp(&a->u.color, &b->u.color, sizeof(a->u.color)) == 0;
    case LNV_VALUE_STRING: return a->u.str.len == b->u.str.len && (a->u.str.len == 0u || memcmp(a->u.str.ptr, b->u.str.ptr, a->u.str.len) == 0);
    case LNV_VALUE_ENUM:
    case LNV_VALUE_FLAGS: return a->u.bits == b->u.bits;
    case LNV_VALUE_THICKNESS: return memcmp(&a->u.thickness, &b->u.thickness, sizeof(a->u.thickness)) == 0;
    case LNV_VALUE_CORNER_RADII: return memcmp(&a->u.radii, &b->u.radii, sizeof(a->u.radii)) == 0;
    case LNV_VALUE_SIZE:
    case LNV_VALUE_POINT: return a->u.vec2.x == b->u.vec2.x && a->u.vec2.y == b->u.vec2.y;
    case LNV_VALUE_TRANSFORM:
        for (i = 0u; i < 9u; ++i) {
            if (a->u.transform.m[i] != b->u.transform.m[i]) return false; /* 0 and -0 are the same */
        }
        return true;
    case LNV_VALUE_IMAGE: return a->u.image.id == b->u.image.id;
    case LNV_VALUE_BRUSH: return a->u.brush.kind == b->u.brush.kind && memcmp(&a->u.brush.color, &b->u.brush.color, sizeof(a->u.brush.color)) == 0;
    case LNV_VALUE_DURATION: return a->u.duration_ns == b->u.duration_ns;
    case LNV_VALUE_EASING: return a->u.easing.kind == b->u.easing.kind;
    case LNV_VALUE_NODE: return a->u.node.id == b->u.node.id;
    case LNV_VALUE_COMMAND: return a->u.command.id == b->u.command.id;
    case LNV_VALUE_TRACKS:
        for (i = 0u; i < a->u.tracks.count && i < b->u.tracks.count; ++i) {
            const LnvLength x = a->u.tracks.items[i].size, y = b->u.tracks.items[i].size;
            if (x.value != y.value || x.unit != y.unit) return false;
        }
        return a->u.tracks.count == b->u.tracks.count;
    case LNV_VALUE_SHADOWS:
        for (i = 0u; i < a->u.shadows.count && i < b->u.shadows.count; ++i) {
            const LnvUiShadow *x = &a->u.shadows.items[i], *y = &b->u.shadows.items[i];
            if (x->offset.x != y->offset.x || x->offset.y != y->offset.y || x->blur != y->blur || x->spread != y->spread ||
                memcmp(&x->color, &y->color, sizeof(x->color)) != 0 || x->flags != y->flags) {
                return false;
            }
        }
        return a->u.shadows.count == b->u.shadows.count;
    case LNV_VALUE_FILTERS:
        for (i = 0u; i < a->u.filters.count && i < b->u.filters.count; ++i) {
            const LnvFilterOp *x = &a->u.filters.items[i], *y = &b->u.filters.items[i];
            if (x->kind != y->kind || memcmp(x->u.reserved, y->u.reserved, sizeof(x->u.reserved)) != 0) return false;
        }
        return a->u.filters.count == b->u.filters.count;
    default: return true;
    }
}

/* Every property that there is, in both. */
static uint32_t lw_same(const LnvUi *ui, LnvNode a, LnvNode b)
{
    LnvPropId prop;
    uint32_t seen = 0u;
    for (prop = 1u; prop < LNV_UI_CUSTOM_ID_FIRST + 200u; ++prop) {
        LnvPropertyInfo info;
        LnvValue va, vb;
        LnvResult ra, rb;
        if (prop == 4096u) prop = LNV_UI_CUSTOM_ID_FIRST;
        if (lnv_ui_property_info(ui, prop, &info) != LNV_OK) continue;
        ra = lnv_node_get(ui, a, prop, &va);
        rb = lnv_node_get(ui, b, prop, &vb);
        LNV_CHECK_EQ_INT(ra, rb);
        if (ra != LNV_OK) continue;
        if (!lw_value_eq(&va, &vb) || lnv_node_value_source(ui, a, prop) != lnv_node_value_source(ui, b, prop)) {
            printf("'%s' is not the same\n", info.name);
            LNV_CHECK(false);
        }
        seen++;
    }
    return seen;
}

static LnvResult lw_image(void *user, const char *uri, LnvRender2DImage *out)
{
    LNV_CHECK(strcmp(uri, "res://a.png") == 0);
    *out = *(const LnvRender2DImage *)user;
    return LNV_OK;
}

static void lw_save(LnvUi *ui, LnvCommand command, void *user)
{
    LNV_UNUSED(user);
    LNV_UNUSED(ui);
    LNV_UNUSED(command);
}

/* A widget with a property of each type that a layout can write, once from a layout and once made in C. */
static void test_lw_same_as_c(void)
{
    static const LnvPropertyDesc props[] = {
        {.name = "aBool", .type = LNV_VALUE_BOOL},
        {.name = "aInt", .type = LNV_VALUE_INT32},
        {.name = "aFloat", .type = LNV_VALUE_FLOAT},
        {.name = "aLength", .type = LNV_VALUE_LENGTH},
        {.name = "aColor", .type = LNV_VALUE_COLOR},
        {.name = "aString", .type = LNV_VALUE_STRING},
        {.name = "aEnum", .type = LNV_VALUE_ENUM, .value_names = k_lw_modes, .value_name_count = 3u},
        {.name = "aFlags", .type = LNV_VALUE_FLAGS, .value_names = k_lw_parts, .value_name_count = 3u},
        {.name = "aThickness", .type = LNV_VALUE_THICKNESS},
        {.name = "aRadii", .type = LNV_VALUE_CORNER_RADII},
        {.name = "aSize", .type = LNV_VALUE_SIZE},
        {.name = "aPoint", .type = LNV_VALUE_POINT},
        {.name = "aTransform", .type = LNV_VALUE_TRANSFORM},
        {.name = "aImage", .type = LNV_VALUE_IMAGE},
        {.name = "aBrush", .type = LNV_VALUE_BRUSH},
        {.name = "aDuration", .type = LNV_VALUE_DURATION},
        {.name = "aEasing", .type = LNV_VALUE_EASING},
        {.name = "aCommand", .type = LNV_VALUE_COMMAND},
        {.name = "aTracks", .type = LNV_VALUE_TRACKS},
        {.name = "aShadows", .type = LNV_VALUE_SHADOWS},
        {.name = "aFilters", .type = LNV_VALUE_FILTERS},
        {.name = "aBound", .type = LNV_VALUE_INT32, .flags = LNV_PROP_BINDABLE},
        {.name = "aStyled", .type = LNV_VALUE_ENUM, .value_names = k_lw_modes, .value_name_count = 3u},
    };
    static const char text[] =
        "--! lnvl 1\n"
        "{ Every; id = \"every\"; class = \"big\"; aBool = true; aInt = -7; aFloat = 1.25; aLength = \"50%\"; aColor = \"#11223344\";\n"
        "  aString = \"text\"; aEnum = \"binary\"; aFlags = { \"bytes\", \"text\" }; aThickness = { 1, 2, 3, 4 }; aRadii = 3;\n"
        "  aSize = { 4, 5 }; aPoint = { 6, 7 }; aTransform = { translate = { 8, 9 } }; aImage = res \"res://a.png\"; aBrush = \"#ff0000\";\n"
        "  aDuration = 150; aEasing = \"easeOut\"; aCommand = cmd \"save\"; aTracks = { \"1*\", \"20\" };\n"
        "  aShadows = { { y = 2, blur = 4, color = \"#00000066\" } }; aFilters = { { type = \"blur\", sigma = 3 } };\n"
        "  aBound = bind \"n\"; width = 50; onEvery = \"every\";\n"
        "}\n";
    static const LnvEventDesc events[] = {{"onEvery", LNV_ROUTING_DIRECT}};
    static const char sheet[] = "--! lnvl 1\n"
                                "{ StyleSheet; rules = { [\"Every\"] = { aStyled = \"octal\"; }; [\"Every.big\"] = { opacity = 0.5; }; }; }\n";
    LwUi_ f;
    LnvLayoutSchema *schema;
    LnvLayoutDoc *doc, *styles;
    LnvLayoutInstantiateDesc id = lnv_layout_instantiate_desc_default();
    LnvLayoutResolveHooks hooks = lnv_layout_resolve_hooks_default();
    LnvLayoutInstance *inst = NULL;
    LnvStore *store = NULL;
    LnvTheme *theme = NULL, *base = NULL;
    LnvRender2DImage image;
    LnvCommandDesc cmd;
    LnvCommand command = {0u};
    LnvUiEventType ev = 0u;
    LnvGridTrack tracks[2];
    LnvUiShadow shadow;
    LnvFilterOp blur;
    LnvNode made = {0u}, found;
    LnvValue v[21], n = lnv_value_int(42);
    char diags[1024];
    int calls = 0;
    size_t i;

    if (!lw_open(&f, LW_ALL)) return;
    memset(&image, 0, sizeof(image));
    image.id = 77u;
    (void)lw_register(f.ui, "Every", "Control", LNV_CONTENT_NONE, props, LNV_ARRAY_COUNT(props), events, 1u);
    schema = lw_schema(&f);
    doc = lw_load(&f, text, schema, LNV_OK, diags, sizeof(diags));
    LNV_CHECK(diags[0] == '\0');
    if (diags[0] != '\0') printf("%s", diags);
    styles = lw_load(&f, sheet, schema, LNV_OK, diags, sizeof(diags));
    lnv_layout_schema_release(schema);
    LNV_CHECK_OK(lnv_theme_create_builtin(f.ctx, LNV_BUILTIN_THEME_LIGHT, NULL, &base));
    LNV_CHECK_OK(lnv_layout_doc_create_theme(styles, base, &theme));
    LNV_CHECK(strstr(f.warnings, "aStyled") == NULL);
    LNV_CHECK_OK(lnv_ui_set_theme(f.ui, theme));
    lnv_theme_release(theme);
    lnv_theme_release(base);
    lnv_layout_doc_release(styles);
    LNV_CHECK_OK(lnv_store_create(f.ctx, NULL, &store));
    LNV_CHECK_OK(lnv_store_set(store, "n", &n));
    LNV_CHECK_OK(lnv_ui_register_handler(f.ui, "every", lw_count, &calls));
    cmd = lnv_command_desc_default();
    cmd.name = "save";
    cmd.label = "Save";
    cmd.execute = lw_save;
    LNV_CHECK_OK(lnv_ui_command_create(f.ui, &cmd, &command));

    hooks.user = &image;
    hooks.resolve_image = lw_image;
    id.hooks = &hooks;
    id.model = lnv_store_model(store);
    LNV_CHECK_OK(lnv_layout_instantiate(f.ui, doc, &id, &inst));
    lnv_layout_doc_release(doc);
    found = lnv_layout_instance_root(inst);

    {
        LnvWidgetClassId cls = 0u;
        LnvPropId prop = 0u;
        LnvBindingDesc bind = lnv_binding_desc_default();
        LNV_CHECK_OK(lnv_ui_find_widget(f.ui, "Every", &cls));
        LNV_CHECK_OK(lnv_node_create(f.ui, cls, &made));
        LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), made));
        LNV_CHECK_OK(lnv_node_add_class(f.ui, made, "big"));
        memset(v, 0, sizeof(v));
        v[0] = lnv_value_bool(true);
        v[1] = lnv_value_int(-7);
        v[2] = lnv_value_float(1.25f);
        v[3] = lnv_value_length(lnv_length(50.0f, LNV_UNIT_PERCENT));
        v[4] = lnv_value_color(lnv_color8(0x11, 0x22, 0x33, 0x44));
        v[5] = lnv_value_string("text", 4u);
        v[6] = lnv_value_enum(2u);
        v[7] = lnv_value_flags(6u);
        v[8].type = LNV_VALUE_THICKNESS;
        v[8].u.thickness.left = 1.0f;
        v[8].u.thickness.top = 2.0f;
        v[8].u.thickness.right = 3.0f;
        v[8].u.thickness.bottom = 4.0f;
        v[9].type = LNV_VALUE_CORNER_RADII;
        v[9].u.radii = lnv_corner_radii(3.0f);
        v[10].type = LNV_VALUE_SIZE;
        v[10].u.vec2 = lnv_vec2(4.0f, 5.0f);
        v[11].type = LNV_VALUE_POINT;
        v[11].u.vec2 = lnv_vec2(6.0f, 7.0f);
        v[12].type = LNV_VALUE_TRANSFORM;
        v[12].u.transform = lnv_mat3_translate(8.0f, 9.0f);
        v[13].type = LNV_VALUE_IMAGE;
        v[13].u.image = image;
        v[14] = lnv_value_brush(lnv_paint_solid(lnv_color8(255, 0, 0, 255)));
        v[15].type = LNV_VALUE_DURATION;
        v[15].u.duration_ns = 150 * LNV_NS_PER_MS;
        v[16].type = LNV_VALUE_EASING;
        v[16].u.easing = lnv_easing_preset(LNV_EASE_EASE_OUT);
        v[17] = lnv_value_command(command);
        memset(tracks, 0, sizeof(tracks));
        tracks[0].size = lnv_length_fill(1.0f);
        tracks[1].size = lnv_length_dp(20.0f);
        v[18].type = LNV_VALUE_TRACKS;
        v[18].u.tracks.items = tracks;
        v[18].u.tracks.count = 2u;
        memset(&shadow, 0, sizeof(shadow));
        shadow.offset = lnv_vec2(0.0f, 2.0f);
        shadow.blur = 4.0f;
        shadow.color = lnv_color8(0, 0, 0, 0x66);
        v[19] = lnv_value_shadows(&shadow, 1u);
        blur = lnv_filter_blur(3.0f);
        v[20] = lnv_value_filters(&blur, 1u);
        for (i = 0u; i < LNV_ARRAY_COUNT(v); ++i) {
            LNV_CHECK_OK(lnv_ui_find_property(f.ui, props[i].name, &prop));
            LNV_CHECK_OK(lnv_node_set(f.ui, made, prop, &v[i]));
        }
        v[0] = lnv_value_length(lnv_length_dp(50.0f));
        LNV_CHECK_OK(lnv_node_set(f.ui, made, LNV_PROP_WIDTH, &v[0]));
        LNV_CHECK_OK(lnv_ui_find_property(f.ui, "aBound", &prop));
        bind.model = lnv_store_model(store);
        bind.path = "n";
        LNV_CHECK_OK(lnv_node_bind(f.ui, made, prop, &bind, NULL));
        LNV_CHECK_OK(lnv_ui_find_event(f.ui, "onEvery", &ev));
        LNV_CHECK_OK(lnv_node_on(f.ui, made, ev, 0u, lw_count, &calls, NULL));
    }
    lw_step(&f);
    lw_step(&f);
    /* The name of a node is not a property. */
    LNV_CHECK(lw_same(f.ui, found, made) > 60u);
    LNV_CHECK_EQ_INT(lw_get(f.ui, found, "aBound").u.i, 42);
    LNV_CHECK_EQ_U64(lw_get(f.ui, found, "aStyled").u.bits, 1u); /* from the style sheet */
    LNV_CHECK_NEAR(lw_get(f.ui, found, "opacity").u.f, 0.5f, 0.0f);
    LNV_CHECK_OK(lnv_ui_dispatch(f.ui, found, ev, NULL));
    LNV_CHECK_EQ_INT(calls, 1);
    LNV_CHECK_OK(lnv_ui_dispatch(f.ui, made, ev, NULL));
    LNV_CHECK_EQ_INT(calls, 2);
    lnv_node_destroy(f.ui, made);
    lnv_layout_instance_destroy(inst);
    lnv_store_destroy(store);
    lw_close(&f);
}

/* ==== Compiled =============================================================================== */

/* `layoutc build` without the files: `text` with the widgets of `table`. */
static bool lw_compile(const char *text, const LnvlSchemaTable *table, uint8_t **out_bytes, size_t *out_len)
{
    const LnvAllocator *al = lnv_default_allocator();
    LnvlSemaOptions so;
    LnvlSemaDiagList *diags = NULL;
    LnvlSemaDoc *doc = NULL;
    LnvlCst *cst = NULL;
    LnvResult r;
    memset(&so, 0, sizeof(so));
    so.schema = table;
    r = lnvl_parse(al, text, strlen(text), LNVL_PARSE_DEFAULT, &cst);
    if (r == LNV_OK) r = lnvl_sema_analyze(al, cst, &so, &doc, &diags);
    if (r == LNV_OK) r = lnvl_binary_encode(doc, true, al, out_bytes, out_len);
    LNV_CHECK_OK(r);
    lnvl_sema_diag_list_destroy(diags);
    lnvl_sema_doc_destroy(doc);
    lnvl_cst_destroy(cst);
    return r == LNV_OK;
}

#if defined(LNV_TEST_WIDGETS_JSON)
/* The whole way: a program writes its widgets, layoutc reads them and compiles, and another program loads that. */
static void test_lw_compiled(void)
{
    static const char text[] = "--! lnvl 1\n{ HexView; bytesPerRow = 8; radix = \"binary\"; style = { shown = { \"text\" }; }; }\n";
    static const char sheet[] = "--! lnvl 1\n{ StyleSheet; rules = { [\"HexView\"] = { radix = \"octal\"; }; }; }\n";
    LwUi_ f;
    LnvLayoutSchema *schema;
    LnvlAppSchema read;
    LnvLayoutLoadDesc ld = lnv_layout_load_desc_default();
    LnvLayoutInstance *inst;
    LnvLayoutDoc *doc = NULL;
    LnvTheme *theme = NULL;
    LnvStrBuf json, again;
    char why[LNVL_WIDGETS_ERROR_BYTES];
    uint8_t *bytes = NULL;
    size_t len = 0u;
    uint64_t hash = 0u;
    uint32_t i;
    LnvNode n;
    if (!lw_open(&f, LW_ALL)) return;
    (void)lw_hex_view(f.ui);
    (void)lw_register(f.ui, "DeepHex", "HexView", LNV_CONTENT_SINGLE, NULL, 0u, NULL, 0u);
    schema = lw_schema(&f);
    lnv_strbuf_init(&json, NULL);
    lnv_strbuf_init(&again, NULL);
    LNV_CHECK_OK(lnv_strbuf_append_cstr(&json, "before\n")); /* it goes to the end */
    LNV_CHECK_OK(lnv_layout_schema_write_json(schema, &json));
    LNV_CHECK(memcmp(json.data, "before\n{\n", 9u) == 0 && json.data[json.len - 1u] == '\n');
    LNV_CHECK_OK(lnvl_app_schema_init(&read, lnv_default_allocator(), 0u, 0u, 0u));
    LNV_CHECK_OK(lnvl_widgets_add_json(&read, "widgets.json", json.data + 7, json.len - 7u, why, sizeof(why)));
    if (why[0] != '\0') printf("%s\n%s", why, json.data);
    LNV_CHECK_OK(lnvl_schema_write_json(&read.table, &again));
    LNV_CHECK(again.len == json.len - 7u && memcmp(again.data, json.data + 7, again.len) == 0);

    LNV_REQUIRE(lw_compile(text, &read.table, &bytes, &len));
    for (i = 0u; i < 8u; ++i) hash |= (uint64_t)bytes[16u + i] << (8u * i);
    LNV_CHECK_EQ_U64(hash, read.table.metadata_hash);
    LNV_CHECK(hash != lnvl_builtin_schema()->metadata_hash);
    /* A compiled layout asks the UI for the names, in the style of a node as well. */
    LNV_CHECK_OK(lnv_layout_load_binary(f.ctx, bytes, len, NULL, &doc, NULL));
    inst = lw_show(&f, doc, NULL);
    lw_step(&f);
    n = lnv_layout_instance_root(inst);
    LNV_CHECK_EQ_INT(lw_get(f.ui, n, "bytesPerRow").u.i, 8);
    LNV_CHECK_EQ_U64(lw_get(f.ui, n, "radix").u.bits, 2u);
    LNV_CHECK_EQ_U64(lw_get(f.ui, n, "shown").u.bits, 4u);
    LNV_CHECK(f.warnings[0] == '\0');
    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    ld.schema = schema;
    LNV_CHECK_OK(lnv_layout_load_binary(f.ctx, bytes, len, &ld, &doc, NULL));
    inst = lw_show(&f, doc, NULL);
    lw_step(&f);
    LNV_CHECK_EQ_U64(lw_get(f.ui, lnv_layout_instance_root(inst), "shown").u.bits, 4u);
    LNV_CHECK(f.warnings[0] == '\0');
    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_free(lnv_default_allocator(), bytes, len, 1u);

    LNV_REQUIRE(lw_compile(sheet, &read.table, &bytes, &len));
    LNV_CHECK_OK(lnv_layout_load_binary(f.ctx, bytes, len, &ld, &doc, NULL));
    LNV_CHECK_OK(lnv_layout_doc_create_theme(doc, NULL, &theme));
    LNV_CHECK(f.warnings[0] == '\0');
    LNV_CHECK_OK(lnv_ui_set_theme(f.ui, theme));
    lnv_theme_release(theme);
    lnv_layout_doc_release(doc);
    lnv_free(lnv_default_allocator(), bytes, len, 1u);
    {
        LnvWidgetClassId cls = 0u;
        LNV_CHECK_OK(lnv_ui_find_widget(f.ui, "DeepHex", &cls)); /* rules are for what is based on it as well */
        LNV_CHECK_OK(lnv_node_create(f.ui, cls, &n));
        LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), n));
        lw_step(&f);
        LNV_CHECK_EQ_U64(lw_get(f.ui, n, "radix").u.bits, 1u);
    }
    lnvl_app_schema_free(&read);
    lnv_strbuf_destroy(&json);
    lnv_strbuf_destroy(&again);
    lnv_layout_schema_release(schema);
    lw_close(&f);
}
#endif

/* A compiled layout, loaded without the schema. The property is named like a built-in one, and its values are in another order. */
static void test_lw_compiled_without_schema(void)
{
    static const char *const turned[] = {"vertical", "horizontal", "both"};
    static const LnvPropertyDesc props[] = {
        {.name = "orientation", .type = LNV_VALUE_ENUM, .value_names = turned, .value_name_count = 3u},
        {.name = "sides", .type = LNV_VALUE_FLAGS, .value_names = turned, .value_name_count = 3u},
    };
    static const char hint[] =
        "lnv_layout_doc_create_theme: 'app.lnvlb' was compiled with other widgets than those built in here: if a rule sets an Enum or Flags "
        "property of a widget of the application, pass LnvLayoutLoadDesc.schema, or it can get another value\n";
    static const struct {
        const char *rule;
        const char *log;     /* what comes after the hint; NULL: not even that */
        uint32_t bits;       /* of `orientation` */
    } rules[] = {
        {"orientation = \"vertical\"", "", 1u}, /* what the built-in table says */
        {"orientation = \"both\"; opacity = 0.5", "unknown enum value 'both' for style property 'orientation'; skipped (RFC-0015 §4.3)\n", 0u},
        {"sides = { \"both\" }", "unknown flag value 'both' for style property 'sides'; skipped (RFC-0015 §4.3)\n", 0u},
        {"opacity = 0.5", NULL, 0u},
        {"sides = {}", NULL, 0u}, /* no name */
        /* in the second rule */
        {"opacity = 0.5; }; [\".x\"] = { opacity = 0.4; sides = { \"both\" }", "unknown flag value 'both' for style property 'sides'; skipped (RFC-0015 §4.3)\n", 0u},
    };
    LwUi_ f;
    LnvlAppSchema app;
    LnvlSchemaWidget w;
    LnvlSchemaProp p;
    LnvLayoutSchema *schema;
    LnvLayoutLoadDesc ld = lnv_layout_load_desc_default();
    LnvLayoutInstance *inst;
    LnvLayoutDoc *doc = NULL;
    LnvTheme *theme = NULL;
    char text[256], want[512];
    uint8_t *bytes = NULL;
    size_t len = 0u, i;
    if (!lw_open(&f, 0u)) return;
    LNV_CHECK_OK(lnv_ui_register_widget_column(f.ui));
    (void)lw_register(f.ui, "Odd", NULL, LNV_CONTENT_NONE, props, 2u, NULL, 0u);
    schema = lw_schema(&f);
    ld.source_name = "app.lnvlb";
    LNV_CHECK_OK(lnvl_app_schema_init(&app, lnv_default_allocator(), 1u, 2u, 0u));
    memset(&w, 0, sizeof(w));
    w.name = "Odd";
    LNV_CHECK_OK(lnvl_app_schema_add_widget(&app, &w));
    memset(&p, 0, sizeof(p));
    p.name = "orientation";
    p.value_type = LNVL_VTYPE_ENUM;
    p.enum_names = turned;
    p.enum_count = 3u;
    LNV_CHECK_OK(lnvl_app_schema_add_prop(&app, &p));
    p.name = "sides";
    p.value_type = LNVL_VTYPE_FLAGS;
    LNV_CHECK_OK(lnvl_app_schema_add_prop(&app, &p));

    /* The style of a node: the UI is there to ask. */
    LNV_REQUIRE(lw_compile("--! lnvl 1\n{ Odd; style = { orientation = \"vertical\"; sides = { \"both\" }; }; }\n", &app.table, &bytes, &len));
    LNV_CHECK_OK(lnv_layout_load_binary(f.ctx, bytes, len, &ld, &doc, NULL));
    inst = lw_show(&f, doc, NULL);
    lw_step(&f);
    LNV_CHECK_EQ_U64(lw_get(f.ui, lnv_layout_instance_root(inst), "orientation").u.bits, 0u);
    LNV_CHECK_EQ_U64(lw_get(f.ui, lnv_layout_instance_root(inst), "sides").u.bits, 4u);
    LNV_CHECK(f.warnings[0] == '\0');
    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_free(lnv_default_allocator(), bytes, len, 1u);

    /* A theme: nobody is there to ask. It says so once for each document, and only if a name is looked up at all. */
    for (i = 0u; i < LNV_ARRAY_COUNT(rules); ++i) {
        LnvNode n;
        LnvWidgetClassId cls = 0u;
        snprintf(text, sizeof(text), "--! lnvl 1\n{ StyleSheet; rules = { Odd = { %s; }; }; }\n", rules[i].rule);
        LNV_REQUIRE(lw_compile(text, &app.table, &bytes, &len));
        LNV_CHECK_OK(lnv_layout_load_binary(f.ctx, bytes, len, &ld, &doc, NULL));
        LNV_CHECK_OK(lnv_layout_doc_create_theme(doc, NULL, &theme));
        snprintf(want, sizeof(want), "%s%s", rules[i].log != NULL ? hint : "", rules[i].log != NULL ? rules[i].log : "");
        if (strcmp(f.warnings, want) != 0) printf("%s\n%s", text, f.warnings);
        LNV_CHECK(strcmp(f.warnings, want) == 0);
        LNV_CHECK_OK(lnv_ui_set_theme(f.ui, theme));
        lnv_theme_release(theme);
        LNV_CHECK_OK(lnv_ui_find_widget(f.ui, "Odd", &cls));
        LNV_CHECK_OK(lnv_node_create(f.ui, cls, &n));
        LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), n));
        lw_step(&f);
        LNV_CHECK_EQ_U64(lw_get(f.ui, n, "orientation").u.bits, rules[i].bits);
        lnv_node_destroy(f.ui, n);
        f.warnings[0] = '\0';
        LNV_CHECK_OK(lnv_layout_doc_create_theme(doc, NULL, &theme));
        LNV_CHECK(strcmp(f.warnings, rules[i].log != NULL ? rules[i].log : "") == 0);
        lnv_theme_release(theme);
        lnv_layout_doc_release(doc);
        f.warnings[0] = '\0';
        /* With the schema it is right, and there is nothing to say. */
        ld.schema = schema;
        LNV_CHECK_OK(lnv_layout_load_binary(f.ctx, bytes, len, &ld, &doc, NULL));
        ld.schema = NULL;
        LNV_CHECK_OK(lnv_layout_doc_create_theme(doc, NULL, &theme));
        lnv_theme_release(theme);
        lnv_layout_doc_release(doc);
        LNV_CHECK(f.warnings[0] == '\0');
        lnv_free(lnv_default_allocator(), bytes, len, 1u);
    }
    /* Compiled with the built-in widgets, it needs nothing. */
    LNV_REQUIRE(lw_compile("--! lnvl 1\n{ StyleSheet; rules = { [\".x\"] = { orientation = \"vertical\"; }; }; }\n", NULL, &bytes, &len));
    LNV_CHECK_OK(lnv_layout_load_binary(f.ctx, bytes, len, &ld, &doc, NULL));
    LNV_CHECK_OK(lnv_layout_doc_create_theme(doc, NULL, &theme));
    LNV_CHECK(f.warnings[0] == '\0');
    lnv_theme_release(theme);
    lnv_layout_doc_release(doc);
    lnv_free(lnv_default_allocator(), bytes, len, 1u);
    lnvl_app_schema_free(&app);
    lnv_layout_schema_release(schema);
    lw_close(&f);
}

/* The rules of a theme document, for a widget, for its base, for a class of it and with a token. */
static void test_lw_theme(void)
{
    static const char text[] =
        "--! lnvl 1\n"
        "{ Theme; name = \"mine\"; base = \"dark\"; tokens = { [\"color.accent\"] = \"#102030\"; };\n"
        "  rules = {\n"
        "    [\"HexView\"] = { radix = \"octal\"; shown = { \"bytes\", \"text\" }; bytesPerRow = 8; zoom = 0.1; };\n"
        "    [\"HexView.wide\"] = { bytesPerRow = 32; lineBrush = theme \"color.accent\"; };\n"
        "    [\"ScrollArea\"] = { smoothScroll = false; };\n"
        "  };\n"
        "}\n";
    LwUi_ f;
    LnvLayoutSchema *schema;
    LnvLayoutInstance *inst;
    LnvLayoutDoc *doc;
    LnvTheme *theme = NULL;
    LnvNode a, b;
    LnvValue v;
    char diags[1024];
    if (!lw_open(&f, LW_ALL)) return;
    (void)lw_hex_view(f.ui);
    LNV_CHECK(lw_load(&f, text, NULL, LNV_ERR_PARSE, diags, sizeof(diags)) == NULL);
    schema = lw_schema(&f);
    doc = lw_load(&f, text, schema, LNV_OK, diags, sizeof(diags));
    if (diags[0] != '\0') printf("%s", diags);
    LNV_CHECK(lnv_layout_doc_kind(doc) == LNV_LAYOUT_DOC_THEME);
    LNV_CHECK_OK(lnv_layout_doc_create_theme(doc, NULL, &theme));
    lnv_layout_doc_release(doc);
    LNV_CHECK(f.warnings[0] == '\0');
    LNV_CHECK_OK(lnv_ui_set_theme(f.ui, theme));
    lnv_theme_release(theme);
    doc = lw_load(&f, "--! lnvl 1\n{ Column; { HexView; id = \"a\"; }; { HexView; id = \"b\"; class = \"wide\"; radix = \"hex\"; }; }\n", schema, LNV_OK,
                  diags, sizeof(diags));
    inst = lw_show(&f, doc, NULL);
    lnv_layout_doc_release(doc);
    lw_step(&f);
    a = lnv_ui_find(f.ui, lnv_ui_root(f.ui), "a");
    b = lnv_ui_find(f.ui, lnv_ui_root(f.ui), "b");
    LNV_CHECK_EQ_U64(lw_get(f.ui, a, "radix").u.bits, 1u);
    LNV_CHECK_EQ_U64(lw_get(f.ui, a, "shown").u.bits, 6u);
    LNV_CHECK_EQ_INT(lw_get(f.ui, a, "bytesPerRow").u.i, 8);
    LNV_CHECK_NEAR(lw_get(f.ui, a, "zoom").u.f, 0.1f, 0.0f);
    LNV_CHECK(!lw_get(f.ui, a, "smoothScroll").u.b);
    LNV_CHECK_EQ_U64(lw_get(f.ui, b, "radix").u.bits, 0u); /* what the layout says itself */
    LNV_CHECK_EQ_INT(lw_get(f.ui, b, "bytesPerRow").u.i, 32);
    v = lw_get(f.ui, b, "lineBrush");
    LNV_CHECK(v.type == LNV_VALUE_BRUSH && v.u.brush.kind == LNV_PAINT_SOLID && v.u.brush.color.b > v.u.brush.color.r);
    lnv_layout_instance_destroy(inst);
    lnv_layout_schema_release(schema);
    lw_close(&f);
}

/* ==== Programs that were made before there was a schema ====================================== */

static const char k_lw_file[] = "--! lnvl 1\n{ Column; { Button; text = \"b\"; }; }\n";

/* A file system with one file. `user`: how much of it has been read. */
static LnvResult lw_fs_open(void *user, const char *path, LnvFile **out)
{
    *(size_t *)user = 0u;
    *out = (LnvFile *)user;
    return strcmp(path, "a.lnvl") == 0 ? LNV_OK : LNV_ERR_NOT_FOUND;
}

static LnvResult lw_fs_read(void *user, LnvFile *file, void *dst, size_t size, size_t *out_read)
{
    size_t *at = (size_t *)user;
    const size_t left = sizeof(k_lw_file) - 1u - *at;
    LNV_UNUSED(file);
    *out_read = size < left ? size : left;
    memcpy(dst, k_lw_file + *at, *out_read);
    *at += *out_read;
    return LNV_OK;
}

static LnvResult lw_fs_size(void *user, LnvFile *file, uint64_t *out_size)
{
    LNV_UNUSED(user);
    LNV_UNUSED(file);
    *out_size = sizeof(k_lw_file) - 1u;
    return LNV_OK;
}

static void lw_fs_close(void *user, LnvFile *file)
{
    LNV_UNUSED(user);
    LNV_UNUSED(file);
}

/* Structures of other sizes: what is not in them is not read. */
static void test_lw_old_desc(void)
{
    LwUi_ f;
    LnvFileSystem fs;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutDiagList *diags = NULL;
    uint8_t *bytes = NULL;
    size_t len = 0u, at = 0u, i;
    /* A program that was made before there was the last field, and one that is made when there are more. */
    volatile size_t sizes[2] = {offsetof(LnvLayoutLoadDesc, schema), sizeof(LnvLayoutLoadDesc) + 64u};
    if (!lw_open(&f, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC)) return;
    memset(&fs, 0, sizeof(fs));
    fs.size = (uint32_t)sizeof(fs);
    fs.open_read = lw_fs_open;
    fs.read = lw_fs_read;
    fs.file_size = lw_fs_size;
    fs.close = lw_fs_close;
    fs.user = &at;
    LNV_REQUIRE(lw_compile(k_lw_file, NULL, &bytes, &len));
    for (i = 0u; i < 2u; ++i) {
        const size_t size = sizes[i];
        LnvLayoutLoadDesc *d = (LnvLayoutLoadDesc *)malloc(size); /* no byte more, for AddressSanitizer */
        LNV_REQUIRE(d != NULL);
        memset(d, 0xA5, size);
        d->size = (uint32_t)size;
        d->source_name = NULL;
        d->fs = &fs;
        d->flags = 0u;
        if (size > offsetof(LnvLayoutLoadDesc, schema)) d->schema = NULL;
        LNV_CHECK_OK(lnv_layout_load_text(f.ctx, k_lw_file, sizeof(k_lw_file) - 1u, d, &doc, &diags));
        lnv_layout_diag_list_destroy(diags);
        lnv_layout_doc_release(doc);
        LNV_CHECK_OK(lnv_layout_load_uri(f.ctx, "res://a.lnvl", d, &doc, NULL));
        lnv_layout_doc_release(doc);
        LNV_CHECK_OK(lnv_layout_load_binary(f.ctx, bytes, len, d, &doc, NULL));
        lnv_layout_doc_release(doc);
        d->size = (uint32_t)offsetof(LnvLayoutLoadDesc, schema) - 1u; /* no program was ever made with this */
        LNV_CHECK_EQ_INT(lnv_layout_load_text(f.ctx, k_lw_file, sizeof(k_lw_file) - 1u, d, &doc, NULL), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_layout_load_uri(f.ctx, "res://a.lnvl", d, &doc, NULL), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_layout_load_binary(f.ctx, bytes, len, d, &doc, NULL), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(doc == NULL);
        free(d);
    }
    lnv_free(lnv_default_allocator(), bytes, len, 1u);
    lw_close(&f);
}

/* Nothing about the arguments is taken on trust. */
static void test_lw_arguments(void)
{
    LwUi_ f;
    LnvLayoutSchema *schema = (LnvLayoutSchema *)(uintptr_t)16u;
    LnvStrBuf b;
    if (!lw_open(&f, LNV_WIDGETS_LAYOUT)) return;
    lnv_strbuf_init(&b, NULL);
    LNV_CHECK_EQ_INT(lnv_layout_schema_create(NULL, &schema), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(schema == NULL);
    LNV_CHECK_EQ_INT(lnv_layout_schema_create(f.ui, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_layout_schema_write_json(NULL, &b), LNV_ERR_INVALID_ARGUMENT);
    lnv_layout_schema_retain(NULL);
    lnv_layout_schema_release(NULL);
    {
        LnvLayoutLoadDesc ld = lnv_layout_load_desc_default();
        LnvLayoutDoc *doc = NULL;
        ld.fs = lnv_native_file_system();
        LNV_CHECK_EQ_INT(lnv_layout_load_uri(f.ctx, NULL, &ld, &doc, NULL), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_layout_load_uri(f.ctx, "res://a.lnvl", NULL, &doc, NULL), LNV_ERR_INVALID_ARGUMENT);
    }
    schema = lw_schema(&f);
    {
        /* With the source text kept in the document, too. */
        LnvLayoutLoadDesc ld = lnv_layout_load_desc_default();
        LnvLayoutDoc *doc = NULL;
        ld.schema = schema;
        ld.flags = LNV_LAYOUT_LOAD_KEEP_CST;
        LNV_CHECK_OK(lnv_layout_load_text(f.ctx, k_lw_file, sizeof(k_lw_file) - 1u, &ld, &doc, NULL));
        LNV_CHECK(doc != NULL);
        lnv_layout_doc_release(doc);
    }
    LNV_CHECK_EQ_INT(lnv_layout_schema_write_json(schema, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_layout_schema_write_json(schema, &b)); /* no widgets */
    LNV_CHECK(strcmp(lnv_strbuf_cstr(&b), "{\n  \"format\": 1,\n  \"widgets\": []\n}\n") == 0);
    lnv_layout_schema_retain(schema);
    lnv_layout_schema_release(schema);
    lnv_layout_schema_release(schema);
    lnv_strbuf_destroy(&b);
    lw_close(&f);
}

/* ==== Based on built-in widgets ============================================================== */

typedef struct LwPart_ {
    int marks;
} LwPart_;

static LnvResult lw_part_init(const LnvWidgetSelf *self)
{
    LnvNode part = {0u};
    LnvResult r = lnv_node_create(self->ui, LNV_WIDGET_BUTTON, &part);
    ((LwPart_ *)self->state)->marks = 1;
    if (r == LNV_OK) r = lnv_widget_append_internal(self, part);
    return r;
}

static const LnvWidgetCallbacks k_lw_part_cb = {
    .size = (uint32_t)sizeof(LnvWidgetCallbacks),
    .init = lw_part_init,
};

/* Each of the built-in classes that can be extended: a layout knows the properties, events and children of the base. */
static void test_lw_derived(void)
{
    static const struct {
        const char *base, *props;
        LnvWidgetContent content;
    } bases[] = {
        {"ScrollArea", "smoothScroll = false; onScroll = \"x\";", LNV_CONTENT_NONE},
        {"Button", "text = \"t\"; variant = \"primary\"; onClick = \"x\"; command = nil;", LNV_CONTENT_SINGLE},
        {"ListView", "itemExtent = 20; selectionMode = \"multiple\"; onSelectionChange = \"x\";", LNV_CONTENT_NONE},
        {"ScrollView", "scrollOffset = { 0, 0 }; scrollY = \"always\"; onScroll = \"x\";", LNV_CONTENT_SINGLE},
        {"Slider", "min = 1; max = 5; value = 2; onChange = \"x\";", LNV_CONTENT_NONE},
        {"TabView", "tabPlacement = \"bottom\"; onTabChange = \"x\";", LNV_CONTENT_MULTIPLE},
        {"TableView", "rowHeight = 20; onSortRequest = \"x\";", LNV_CONTENT_NONE},
        {"Text", "text = \"t\"; textAlign = \"center\";", LNV_CONTENT_NONE},
        {"TreeView", "indent = 8; onItemActivate = \"x\";", LNV_CONTENT_NONE},
    };
    static const LnvPropertyDesc own[] = {{.name = "extra", .type = LNV_VALUE_INT32}};
    LwUi_ f;
    char name[48], text[512], diags[1024];
    size_t i;
    uint32_t kids;
    if (!lw_open(&f, LW_ALL)) return;
    LNV_CHECK_OK(lnv_ui_register_widget_scroll_area(f.ui));
    for (i = 0u; i < LNV_ARRAY_COUNT(bases); ++i) {
        LnvWidgetClassDesc d = lnv_widget_class_desc_default();
        LnvLayoutInstance *inst;
        LnvLayoutSchema *schema;
        LnvLayoutDoc *doc;
        LnvNode n;
        snprintf(name, sizeof(name), "My%s", bases[i].base);
        d.name = name;
        d.base = bases[i].base;
        d.content = bases[i].content;
        d.properties = own;
        d.property_count = 1u;
        d.flags = LNV_WIDGET_CLASS_EXTENDS_BASE;
        LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, NULL));
        schema = lw_schema(&f);
        for (kids = 0u; kids <= 2u; ++kids) {
            const bool fits = bases[i].content == LNV_CONTENT_MULTIPLE || kids <= (uint32_t)bases[i].content;
            snprintf(text, sizeof(text), "--! lnvl 1\n{ %s; extra = 5; %s %s %s }\n", name, bases[i].props, kids > 0u ? "{ Text; };" : "",
                     kids > 1u ? "{ Text; };" : "");
            doc = lw_load(&f, text, schema, fits ? LNV_OK : LNV_ERR_PARSE, diags, sizeof(diags));
            LNV_CHECK(fits ? diags[0] == '\0' : strncmp(diags, "LNVL3007 ", 9u) == 0);
            if (!fits || doc == NULL) {
                if (diags[0] != '\0' && fits) printf("%s%s", text, diags);
                continue;
            }
            inst = lw_show(&f, doc, NULL);
            lnv_layout_doc_release(doc);
            lw_step(&f);
            n = lnv_layout_instance_root(inst);
            LNV_CHECK_EQ_INT(lw_get(f.ui, n, "extra").u.i, 5);
            lnv_layout_instance_destroy(inst);
        }
        lnv_layout_schema_release(schema);
    }
    lw_close(&f);
}

static uint32_t lw_kids(const LnvUi *ui, LnvNode n, LnvWidgetClassId cls)
{
    uint32_t count = 0u;
    LnvNode c;
    for (c = lnv_node_first_child(ui, n); c.id != 0u; c = lnv_node_next_sibling(ui, c)) count += lnv_node_widget(ui, c) == cls;
    return count;
}

/* The parts that a widget has added itself are no content: neither for the one child that it takes, nor when a layout is replaced. */
static void test_lw_parts(void)
{
    static const char *const texts[] = {
        "--! lnvl 1\n{ Column; { Framed; id = \"w\"; { Text; id = \"a\"; }; }; { Closed; id = \"c\"; }; }\n",
        "--! lnvl 1\n{ Column; { Framed; id = \"w\"; { Panel; id = \"b\"; }; }; { Closed; id = \"c\"; label = \"l\"; }; }\n",
        "--! lnvl 1\n{ Column; { Framed; id = \"w\"; }; { Closed; id = \"c\"; }; }\n",
        "--! lnvl 1\n{ Column; { Closed; id = \"c\"; }; { Framed; id = \"w\"; { Text; id = \"a\"; }; }; }\n",
    };
    static const LnvPropertyDesc own[] = {{.name = "label", .type = LNV_VALUE_STRING}};
    LwUi_ f;
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvLayoutInstance *inst = NULL;
    LnvLayoutSchema *schema;
    LnvLayoutDoc *doc;
    char diags[1024];
    LnvNode w = {0u};
    size_t i;
    if (!lw_open(&f, LW_ALL)) return;
    d.name = "Framed";
    d.content = LNV_CONTENT_SINGLE;
    d.callbacks = &k_lw_part_cb;
    d.state_size = sizeof(LwPart_);
    LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, NULL));
    d.name = "Closed";
    d.content = LNV_CONTENT_NONE;
    d.properties = own;
    d.property_count = 1u;
    LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, NULL));
    schema = lw_schema(&f);
    for (i = 0u; i < 3u * LNV_ARRAY_COUNT(texts); ++i) {
        const size_t k = i % LNV_ARRAY_COUNT(texts);
        LnvNode now;
        doc = lw_load(&f, texts[k], schema, LNV_OK, diags, sizeof(diags));
        if (inst == NULL) inst = lw_show(&f, doc, NULL);
        else LNV_CHECK_OK(lnv_layout_apply_patch(inst, doc, NULL));
        lnv_layout_doc_release(doc);
        lw_step(&f);
        now = lnv_ui_find(f.ui, lnv_ui_root(f.ui), "w");
        if (i > 0u) LNV_CHECK_EQ_U64(now.id, w.id); /* the same node all the time */
        w = now;
        LNV_CHECK_EQ_U64(lw_kids(f.ui, w, LNV_WIDGET_BUTTON), 1u);
        LNV_CHECK_EQ_U64(lw_kids(f.ui, w, LNV_WIDGET_TEXT), k == 0u || k == 3u ? 1u : 0u);
        LNV_CHECK_EQ_U64(lw_kids(f.ui, w, LNV_WIDGET_PANEL), k == 1u ? 1u : 0u);
        LNV_CHECK_EQ_U64(lw_kids(f.ui, lnv_ui_find(f.ui, lnv_ui_root(f.ui), "c"), LNV_WIDGET_BUTTON), 1u);
    }
    LNV_CHECK(f.warnings[0] == '\0');
    lnv_layout_instance_destroy(inst);
    lnv_layout_schema_release(schema);
    lw_close(&f);
}

/* ==== Names ================================================================================== */

static uint32_t lw_times(const char *text, const char *what)
{
    uint32_t n = 0u;
    for (text = strstr(text, what); text != NULL; text = strstr(text + 1, what)) n++;
    return n;
}

/* What no layout can name is left out, and the log says each of them once. */
static void test_lw_names(void)
{
    static const char bad_utf8[] = "\xFF";
    static const char *const odd_names[] = {"good", bad_utf8};
    static const LnvPropertyDesc props[] = {
        {.name = "fine", .type = LNV_VALUE_INT32},
        {.name = "not-fine", .type = LNV_VALUE_INT32},
        {.name = "end", .type = LNV_VALUE_INT32},
        {.name = "bind", .type = LNV_VALUE_INT32},   /* no word of the language in this place */
        {.name = "class", .type = LNV_VALUE_INT32},
        {.name = "onTop", .type = LNV_VALUE_BOOL},
        {.name = "odd", .type = LNV_VALUE_ENUM, .value_names = odd_names, .value_name_count = 2u},
        {.name = "loose", .type = LNV_VALUE_INT32, .flags = LNV_PROP_ATTACHED},
        {.name = "Names.kept", .type = LNV_VALUE_INT32, .flags = LNV_PROP_ATTACHED},
    };
    static const LnvEventDesc events[] = {{"onFine", LNV_ROUTING_BUBBLE}, {"changed", LNV_ROUTING_BUBBLE}, {"on-x", LNV_ROUTING_BUBBLE}, {"onTwo", LNV_ROUTING_BUBBLE}};
    static const char want[] =
        "lnv_layout_schema_create: 'Names': no layout can use the property 'not-fine': it is not letters, digits and '_'\n"
        "lnv_layout_schema_create: 'Names': no layout can use the property 'end': it is a word of the layout language\n"
        "lnv_layout_schema_create: 'Names': no layout can use the property 'class': it means something else in a layout\n"
        "lnv_layout_schema_create: 'Names': no layout can use the property 'onTop': a layout takes it for an event\n"
        "lnv_layout_schema_create: 'Names': no layout can use the property 'odd': one of its value_names is not UTF-8\n"
        "lnv_layout_schema_create: 'Names': no layout can use the property 'loose': an attached property needs a name such as 'Grid.row'\n"
        "lnv_layout_schema_create: 'Names': no layout can use the event 'changed': an event begins with 'on' and a capital letter there\n"
        "lnv_layout_schema_create: 'Names': no layout can use the event 'on-x': it is not letters, digits and '_'\n"
        "lnv_layout_schema_create: 'Repeat': no layout can use the widget 'Repeat': it means something else in a layout\n"
        "lnv_layout_schema_create: 'Slider': no layout can use the widget 'Slider': a built-in widget has this name\n"
        "lnv_layout_schema_create: 'my view': no layout can use the widget 'my view': it is not letters, digits and '_'\n"
        "lnv_layout_schema_create: 'my view': no layout can use the property 'a b': it is not letters, digits and '_'\n"
        "lnv_layout_schema_create: 'theme': no layout can use the widget 'theme': it is a word of the layout language\n";
    static const LnvPropertyDesc base_props[] = {
        {.name = "fromBase", .type = LNV_VALUE_INT32, .min_value = 0.0f, .max_value = 9.0f},
        {.name = "a b", .type = LNV_VALUE_INT32},
        {.name = "both", .type = LNV_VALUE_INT32},
    };
    static const LnvPropertyDesc both[] = {{.name = "both", .type = LNV_VALUE_INT32}};
    static const LnvEventDesc base_events[] = {{"onBase", LNV_ROUTING_BUBBLE}, {"onFine", LNV_ROUTING_BUBBLE}, {"onTwo", LNV_ROUTING_BUBBLE}, {"onOwn", LNV_ROUTING_BUBBLE}};
    static const LnvEventDesc last_events[] = {{"onFine", LNV_ROUTING_BUBBLE}, {"onOwn", LNV_ROUTING_BUBBLE}};
    LwUi_ f;
    LnvLayoutSchema *schema;
    LnvLayoutInstance *inst;
    LnvLayoutDoc *doc;
    LnvStrBuf json;
    char diags[1024];
    if (!lw_open(&f, LNV_WIDGETS_LAYOUT)) return;
    (void)lw_register(f.ui, "Names", NULL, LNV_CONTENT_NONE, props, LNV_ARRAY_COUNT(props), events, LNV_ARRAY_COUNT(events));
    (void)lw_register(f.ui, "Repeat", NULL, LNV_CONTENT_NONE, NULL, 0u, NULL, 0u);
    (void)lw_register(f.ui, "Slider", NULL, LNV_CONTENT_NONE, NULL, 0u, NULL, 0u); /* that group is not registered */
    (void)lw_register(f.ui, "my view", "Names", LNV_CONTENT_MULTIPLE, base_props, 3u, base_events, 4u);
    (void)lw_register(f.ui, "theme", "my view", LNV_CONTENT_NONE, NULL, 0u, NULL, 0u);
    (void)lw_register(f.ui, "Last", "theme", LNV_CONTENT_SINGLE, both, 1u, last_events, 2u);
    (void)lw_register(f.ui, "Later", "Last", LNV_CONTENT_SINGLE, NULL, 0u, NULL, 0u);
    f.warnings[0] = '\0'; /* registering has said something as well */
    schema = lw_schema(&f);
    if (strcmp(f.warnings, want) != 0) printf("%s", f.warnings);
    LNV_CHECK(strcmp(f.warnings, want) == 0);
    lnv_strbuf_init(&json, NULL);
    LNV_CHECK_OK(lnv_layout_schema_write_json(schema, &json));
    /* The class behind them has what they had, and the next one that is there is its base. */
    LNV_CHECK(strstr(json.data, "\"name\": \"Last\",\n      \"base\": \"Names\"") != NULL);
    LNV_CHECK(strstr(json.data, "\"name\": \"Later\",\n      \"base\": \"Last\"") != NULL);
    LNV_CHECK_EQ_U64(lw_times(json.data, "\"name\": \"onFine\""), 2u); /* of 'Names' and of 'Last', which had it twice */
    LNV_CHECK_EQ_U64(lw_times(json.data, "\"name\": \"onTwo\""), 2u);
    LNV_CHECK_EQ_U64(lw_times(json.data, "\"name\": \"onOwn\""), 1u);
    LNV_CHECK_EQ_U64(lw_times(json.data, "\"name\": \"both\""), 1u);
    LNV_CHECK_EQ_U64(lw_times(json.data, "\"name\": \"onBase\""), 1u);
    LNV_CHECK(strstr(json.data, "changed") == NULL && strstr(json.data, "on-x") == NULL);
    LNV_CHECK(strstr(json.data, "my view") == NULL && strstr(json.data, "not-fine") == NULL && strstr(json.data, "Repeat") == NULL);
    lnv_strbuf_destroy(&json);
    doc = lw_load(&f, "--! lnvl 1\n{ Later; fromBase = 9; both = 2; fine = 3; bind = 4; [\"Names.kept\"] = 5; onBase = \"b\"; onFine = \"f\"; }\n",
                  schema, LNV_OK, diags, sizeof(diags));
    if (diags[0] != '\0') printf("%s", diags);
    inst = lw_show(&f, doc, NULL);
    lnv_layout_doc_release(doc);
    LNV_CHECK_EQ_INT(lw_get(f.ui, lnv_layout_instance_root(inst), "fromBase").u.i, 9);
    LNV_CHECK_EQ_INT(lw_get(f.ui, lnv_layout_instance_root(inst), "bind").u.i, 4);
    lnv_layout_instance_destroy(inst);
    LNV_CHECK(lw_load(&f, "--! lnvl 1\n{ Later; fromBase = 10; }\n", schema, LNV_ERR_PARSE, diags, sizeof(diags)) == NULL);
    lnv_layout_schema_release(schema);
    lw_close(&f);
}

/* Names that mean something else in one place only: they are in the table, and the log says where they cannot be used. */
static void test_lw_names_in_one_place(void)
{
    static const LnvPropertyDesc props[] = {
        {.name = "model", .type = LNV_VALUE_STRING},      {.name = "uses", .type = LNV_VALUE_INT32},
        {.name = "transition", .type = LNV_VALUE_INT32},  {.name = "models", .type = LNV_VALUE_INT32},
        {.name = "Car.model", .type = LNV_VALUE_INT32, .flags = LNV_PROP_ATTACHED},
    };
    static const char want[] =
        "lnv_layout_schema_create: 'Car': no layout can use the property 'model' on the root node of a layout or component: it means something else "
        "there\n"
        "lnv_layout_schema_create: 'Car': no layout can use the property 'uses' on the root node of a layout or component: it means something else "
        "there\n"
        "lnv_layout_schema_create: 'Car': no layout can use the property 'transition' in a style: it means something else there\n";
    LwUi_ f;
    LnvLayoutSchema *schema;
    LnvLayoutInstance *inst;
    LnvLayoutDoc *doc;
    LnvNode n;
    char diags[1024];
    if (!lw_open(&f, LNV_WIDGETS_LAYOUT)) return;
    (void)lw_register(f.ui, "Car", NULL, LNV_CONTENT_NONE, props, LNV_ARRAY_COUNT(props), NULL, 0u);
    f.warnings[0] = '\0';
    schema = lw_schema(&f);
    if (strcmp(f.warnings, want) != 0) printf("%s", f.warnings);
    LNV_CHECK(strcmp(f.warnings, want) == 0);
    f.warnings[0] = '\0';
    doc = lw_load(&f, "--! lnvl 1\n{ Column; { Car; id = \"c\"; model = \"T\"; uses = 2; transition = 3; style = { model = \"S\"; uses = 4; }; }; }\n", schema,
                  LNV_OK, diags, sizeof(diags));
    LNV_CHECK(diags[0] == '\0');
    inst = lw_show(&f, doc, NULL);
    lnv_layout_doc_release(doc);
    lw_step(&f);
    n = lnv_ui_find(f.ui, lnv_ui_root(f.ui), "c");
    LNV_CHECK_EQ_INT(lw_get(f.ui, n, "uses").u.i, 2);
    LNV_CHECK_EQ_INT(lw_get(f.ui, n, "transition").u.i, 3);
    LNV_CHECK(f.warnings[0] == '\0');
    lnv_layout_instance_destroy(inst);
    LNV_CHECK(lw_load(&f, "--! lnvl 1\n{ Car; model = \"T\"; }\n", schema, LNV_ERR_PARSE, diags, sizeof(diags)) == NULL);
    LNV_CHECK(strncmp(diags, "LNVL5001 2 ", 11u) == 0);
    LNV_CHECK(lw_load(&f, "--! lnvl 1\n{ Car; style = { transition = 3; }; }\n", schema, LNV_ERR_PARSE, diags, sizeof(diags)) == NULL);
    LNV_CHECK(strncmp(diags, "LNVL3003 2 ", 11u) == 0);
    lnv_layout_schema_release(schema);
    lw_close(&f);
}

/* A property of the application may be called like one of a built-in widget and be something else, as long as the UI does not have
 * that widget. Then the names of values are those of the application, also in rules that are for no widget. */
static void test_lw_named_like_a_builtin(void)
{
    static const LnvPropertyDesc props[] = {
        {.name = "orientation", .type = LNV_VALUE_ENUM, .value_names = k_lw_modes, .value_name_count = 3u}};
    LwUi_ f;
    LnvLayoutSchema *schema;
    LnvLayoutInstance *inst;
    LnvLayoutDoc *doc;
    LnvTheme *theme = NULL;
    LnvNode n;
    char diags[1024];
    if (!lw_open(&f, 0u)) return;
    LNV_CHECK_OK(lnv_ui_register_widget_column(f.ui));
    (void)lw_register(f.ui, "Odd", NULL, LNV_CONTENT_NONE, props, 1u, NULL, 0u);
    schema = lw_schema(&f);
    LNV_CHECK(f.warnings[0] == '\0');
    doc = lw_load(&f, "--! lnvl 1\n{ StyleSheet; rules = { [\".x\"] = { orientation = \"octal\"; }; }; }\n", schema, LNV_OK, diags, sizeof(diags));
    LNV_CHECK_OK(lnv_layout_doc_create_theme(doc, NULL, &theme));
    lnv_layout_doc_release(doc);
    LNV_CHECK_OK(lnv_ui_set_theme(f.ui, theme));
    lnv_theme_release(theme);
    doc = lw_load(&f, "--! lnvl 1\n{ Column; { Odd; id = \"a\"; class = \"x\"; }; { Odd; id = \"b\"; style = { orientation = \"binary\"; }; }; }\n",
                  schema, LNV_OK, diags, sizeof(diags));
    inst = lw_show(&f, doc, NULL);
    lnv_layout_doc_release(doc);
    lw_step(&f);
    n = lnv_ui_find(f.ui, lnv_ui_root(f.ui), "a");
    LNV_CHECK_EQ_U64(lw_get(f.ui, n, "orientation").u.bits, 1u);
    n = lnv_ui_find(f.ui, lnv_ui_root(f.ui), "b");
    LNV_CHECK_EQ_U64(lw_get(f.ui, n, "orientation").u.bits, 2u);
    lnv_layout_instance_destroy(inst);
    lnv_layout_schema_release(schema);
    lw_close(&f);
}

/* ==== What does not fit, and what is not there ================================================= */

static void test_lw_too_many(void)
{
    LnvPropertyDesc *props = (LnvPropertyDesc *)calloc(256u, sizeof(*props));
    char (*names)[8] = (char (*)[8])calloc(256u, sizeof(*names));
    const uint32_t room = LNVL_SCHEMA_MAX_ROWS - lnvl_builtin_schema()->prop_count;
    LwUi_ f;
    LnvLayoutSchema *schema;
    char cls[16];
    uint32_t i;
    LNV_REQUIRE(props != NULL && names != NULL);
    for (i = 0u; i < 256u; ++i) {
        snprintf(names[i], sizeof(names[i]), "p%u", (unsigned)i);
        props[i].name = names[i];
        props[i].type = LNV_VALUE_INT32;
    }
    if (lw_open(&f, 0u)) {
        for (i = 0u; i < room / 256u; ++i) {
            snprintf(cls, sizeof(cls), "C%u", (unsigned)i);
            (void)lw_register(f.ui, cls, NULL, LNV_CONTENT_NONE, props, 256u, NULL, 0u);
        }
        (void)lw_register(f.ui, "Rest", NULL, LNV_CONTENT_NONE, props, room % 256u, NULL, 0u);
        schema = lw_schema(&f); /* 65535 exactly */
        lnv_layout_schema_release(schema);
        (void)lw_register(f.ui, "More", NULL, LNV_CONTENT_NONE, props, 1u, NULL, 0u);
        LNV_CHECK_EQ_INT(lnv_layout_schema_create(f.ui, &schema), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK(schema == NULL);
        LNV_CHECK(strstr(lnv_context_last_error(f.ctx), "more than 65535 properties") != NULL);
        lw_close(&f);
    }
    free(props);
    free(names);
}

/* A number of an Int32 can be as large as it gets, and the UI does not mind names for other types than Enum and Flags. */
static void test_lw_int32_limits_and_names(void)
{
    static const LnvPropertyDesc props[] = {
        {.name = "samples", .type = LNV_VALUE_INT32, .min_value = (float)INT32_MIN, .max_value = (float)INT32_MAX},
        {.name = "level", .type = LNV_VALUE_INT32, .value_names = k_lw_modes, .value_name_count = 3u},
        {.name = "frames", .type = LNV_VALUE_INT32, .min_value = -(float)16777217, .max_value = (float)16777217}, /* a float is even there */
    };
    static const char *const right[] = {"samples = 2147483647", "samples = -2147483648", "level = 2", "frames = 16777217", "frames = -16777217"};
    static const char *const wrong[] = {"frames = 16777219", "frames = -16777219"};
    LwUi_ f;
    LnvLayoutSchema *schema;
    LnvStrBuf json;
    char diags[256], text[128];
    size_t i;
    if (!lw_open(&f, LW_ALL)) return;
    (void)lw_register(f.ui, "Meter", NULL, LNV_CONTENT_NONE, props, LNV_ARRAY_COUNT(props), NULL, 0u);
    schema = lw_schema(&f);
    for (i = 0u; i < LNV_ARRAY_COUNT(right); ++i) {
        LnvLayoutInstance *inst;
        LnvLayoutDoc *doc;
        snprintf(text, sizeof(text), "--! lnvl 1\n{ Meter; %s; }\n", right[i]);
        doc = lw_load(&f, text, schema, LNV_OK, diags, sizeof(diags));
        if (doc == NULL) continue;
        inst = lw_show(&f, doc, NULL);
        LNV_CHECK(f.warnings[0] == '\0');
        lnv_layout_instance_destroy(inst);
        lnv_layout_doc_release(doc);
    }
    for (i = 0u; i < LNV_ARRAY_COUNT(wrong); ++i) { /* the UI refuses them as well */
        LnvWidgetClassId cls = 0u;
        LnvPropId id = 0u;
        LnvNode n;
        snprintf(text, sizeof(text), "--! lnvl 1\n{ Meter; %s; }\n", wrong[i]);
        LNV_CHECK(lw_load(&f, text, schema, LNV_ERR_PARSE, diags, sizeof(diags)) == NULL);
        LNV_CHECK(strncmp(diags, "LNVL3004 2 ", 11u) == 0);
        LNV_CHECK_OK(lnv_ui_find_property(f.ui, "frames", &id));
        LNV_CHECK_OK(lnv_ui_find_widget(f.ui, "Meter", &cls));
        LNV_CHECK_OK(lnv_node_create(f.ui, cls, &n));
        LNV_CHECK_OK(lnv_node_set_int(f.ui, n, id, i == 0u ? 16777217 : -16777217));
        LNV_CHECK_EQ_INT(lnv_node_set_int(f.ui, n, id, i == 0u ? 16777219 : -16777219), LNV_ERR_INVALID_ARGUMENT);
        lnv_node_destroy(f.ui, n);
    }
    lnv_strbuf_init(&json, NULL);
    LNV_CHECK_OK(lnv_layout_schema_write_json(schema, &json));
#if defined(LNV_TEST_WIDGETS_JSON)
    {
        LnvlAppSchema read;
        char why[LNVL_WIDGETS_ERROR_BYTES];
        LNV_CHECK_OK(lnvl_app_schema_init(&read, lnv_default_allocator(), 0u, 0u, 0u));
        LNV_CHECK_OK(lnvl_widgets_add_json(&read, "widgets.json", json.data, json.len, why, sizeof(why)));
        lnvl_app_schema_free(&read);
    }
#endif
    lnv_strbuf_destroy(&json);
    lnv_layout_schema_release(schema);
    lw_close(&f);
}

/* An inherited property is set where it is wanted for all below. */
static void test_lw_inherited(void)
{
    static const char *const right[] = {
        "{ Column; lineBrush = \"#102030\"; { Row; { HexView; id = \"hex\"; }; }; }",
        "{ Column; style = { lineBrush = \"#102030\"; }; { Row; { HexView; id = \"hex\"; }; }; }",
    };
    LnvValue want;
    LwUi_ f;
    LnvLayoutSchema *schema;
    char diags[256], text[256];
    size_t i;
    if (!lw_open(&f, LW_ALL)) return;
    (void)lw_hex_view(f.ui);
    schema = lw_schema(&f);
    memset(&want, 0, sizeof(want));
    want.type = LNV_VALUE_BRUSH;
    want.u.brush = lnv_paint_solid(lnv_color8(0x10, 0x20, 0x30, 0xFF));
    for (i = 0u; i < LNV_ARRAY_COUNT(right); ++i) {
        LnvLayoutInstance *inst;
        LnvLayoutDoc *doc;
        LnvValue v;
        snprintf(text, sizeof(text), "--! lnvl 1\n%s\n", right[i]);
        doc = lw_load(&f, text, schema, LNV_OK, diags, sizeof(diags));
        if (doc == NULL) continue;
        inst = lw_show(&f, doc, NULL);
        lw_step(&f);
        v = lw_get(f.ui, lnv_ui_find(f.ui, lnv_ui_root(f.ui), "hex"), "lineBrush");
        LNV_CHECK(lw_value_eq(&v, &want));
        LNV_CHECK(f.warnings[0] == '\0');
        lnv_layout_instance_destroy(inst);
        lnv_layout_doc_release(doc);
    }
    LNV_CHECK(lw_load(&f, "--! lnvl 1\n{ Column; bytesPerRow = 4; }\n", schema, LNV_ERR_PARSE, diags, sizeof(diags)) == NULL);
    LNV_CHECK(lw_load(&f, "--! lnvl 1\n{ Column; lineBrush = \"#102030\"; }\n", NULL, LNV_ERR_PARSE, diags, sizeof(diags)) == NULL);
    lnv_layout_schema_release(schema);
    lw_close(&f);
}

/* An event that the checker knows, but the UI does not. */
static void test_lw_event_not_registered(void)
{
    LwUi_ f, other;
    LnvLayoutSchema *schema;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutDoc *doc;
    char diags[256];
    if (!lw_open(&f, LW_ALL)) return;
    if (!lw_open(&other, LW_ALL)) return;
    (void)lw_hex_view(other.ui);
    LNV_CHECK_OK(lnv_ui_register_widget_scroll_area(f.ui));
    (void)lw_register(f.ui, "HexView", "ScrollArea", LNV_CONTENT_NONE, NULL, 0u, NULL, 0u);
    schema = lw_schema(&other);
    doc = lw_load(&f, "--! lnvl 1\n{ HexView; onHexEdit = \"x\"; }\n", schema, LNV_OK, diags, sizeof(diags));
    LNV_CHECK_EQ_INT(lnv_layout_instantiate(f.ui, doc, NULL, &inst), LNV_ERR_NOT_FOUND);
    LNV_CHECK(inst == NULL);
    LNV_CHECK(strcmp(lnv_context_last_error(f.ctx), "event 'onHexEdit' is not registered in this UI") == 0);
    lnv_layout_doc_release(doc);
    lnv_layout_schema_release(schema);
    lw_close(&f);
    lw_close(&other);
}

/* A widget that the checker knows, but the UI does not. */
static void test_lw_not_registered(void)
{
    LwUi_ f, other;
    LnvLayoutSchema *schema;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutDoc *doc, *with, *without;
    char diags[256];
    uint32_t before;
    if (!lw_open(&f, LW_ALL)) return;
    if (!lw_open(&other, LW_ALL)) return;
    (void)lw_hex_view(other.ui);
    schema = lw_schema(&other);
    doc = lw_load(&f, "--! lnvl 1\n{ Column; { Text; }; { HexView; }; }\n", schema, LNV_OK, diags, sizeof(diags));
    before = lnv_node_child_count(f.ui, lnv_ui_root(f.ui));
    LNV_CHECK_EQ_INT(lnv_layout_instantiate(f.ui, doc, NULL, &inst), LNV_ERR_NOT_FOUND);
    LNV_CHECK(inst == NULL);
    LNV_CHECK(strcmp(lnv_context_last_error(f.ctx), "widget 'HexView' is not registered in this UI") == 0);
    LNV_CHECK_EQ_U64(lnv_node_child_count(f.ui, lnv_ui_root(f.ui)), before);
    lnv_layout_doc_release(doc);
    /* Also when a layout is replaced. */
    without = lw_load(&f, "--! lnvl 1\n{ Column; { Text; id = \"a\"; }; }\n", schema, LNV_OK, diags, sizeof(diags));
    with = lw_load(&f, "--! lnvl 1\n{ Column; { HexView; id = \"a\"; }; }\n", schema, LNV_OK, diags, sizeof(diags));
    inst = lw_show(&f, without, NULL);
    lnv_context_clear_error(f.ctx);
    LNV_CHECK_EQ_INT(lnv_layout_apply_patch(inst, with, NULL), LNV_ERR_NOT_FOUND);
    LNV_CHECK(strcmp(lnv_context_last_error(f.ctx), "widget 'HexView' is not registered in this UI") == 0);
    lw_step(&f);
    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(without);
    lnv_layout_doc_release(with);
    lnv_layout_schema_release(schema);
    lw_close(&f);
    lw_close(&other);
}

/* Each allocation fails once; after it, everything works as before. */
static void test_lw_out_of_memory(void)
{
    static const char text[] = "--! lnvl 1\n{ HexView; bytesPerRow = 4; style = { radix = \"octal\"; }; }\n";
    LwUi_ f;
    int64_t left;
    LnvResult r = LNV_ERR_OUT_OF_MEMORY;
    if (!lw_open(&f, LW_ALL)) return;
    (void)lw_hex_view(f.ui);
    (void)lw_register(f.ui, "my view", "HexView", LNV_CONTENT_NONE, k_lw_hex_props, 1u, k_lw_hex_events, 1u);
    (void)lw_register(f.ui, "Deep", "my view", LNV_CONTENT_NONE, NULL, 0u, NULL, 0u);
    for (left = 0; r != LNV_OK && left < 500; ++left) {
        LnvLayoutSchema *schema = NULL;
        LnvLayoutLoadDesc ld = lnv_layout_load_desc_default();
        LnvLayoutDoc *doc = NULL;
        LnvStrBuf b;
        const uint64_t live = lnv_context_live_objects(f.ctx);
        lnv_strbuf_init(&b, &f.ta.iface);
        lnv_tracking_allocator_fail_after(&f.ta, left);
        r = lnv_layout_schema_create(f.ui, &schema);
        if (r == LNV_OK) {
            r = lnv_layout_schema_write_json(schema, &b);
            LNV_CHECK(r == LNV_OK || b.len == 0u);
        }
        if (r == LNV_OK) {
            ld.schema = schema;
            r = lnv_layout_load_text(f.ctx, text, sizeof(text) - 1u, &ld, &doc, NULL);
        }
        lnv_tracking_allocator_fail_after(&f.ta, -1);
        LNV_CHECK(r == LNV_OK || r == LNV_ERR_OUT_OF_MEMORY);
        lnv_strbuf_destroy(&b);
        lnv_layout_doc_release(doc);
        lnv_layout_schema_release(schema);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(f.ctx), live);
    }
    LNV_CHECK_OK(r);
    LNV_CHECK(left > 20);
    lw_close(&f);
}

/* ==== Threads ================================================================================ */

typedef struct LwLoader_ {
    LwUi_ *f;
    LnvLayoutSchema *schema;
    LnvAtomicU32 done;
    uint32_t wrong;
} LwLoader_;

static void lw_loader(void *user)
{
    LwLoader_ *l = (LwLoader_ *)user;
    static const char text[] = "--! lnvl 1\n{ HexView; bytesPerRow = 4; onSelectionChange = \"x\"; }\n";
    uint32_t i;
    for (i = 0u; i < 100u; ++i) {
        LnvLayoutLoadDesc ld = lnv_layout_load_desc_default();
        LnvLayoutDoc *doc = NULL;
        LnvStrBuf b;
        ld.schema = l->schema;
        if (lnv_layout_load_text(l->f->ctx, text, sizeof(text) - 1u, &ld, &doc, NULL) != LNV_OK) l->wrong++;
        lnv_layout_doc_release(doc);
        lnv_strbuf_init(&b, NULL);
        if (lnv_layout_schema_write_json(l->schema, &b) != LNV_OK) l->wrong++;
        lnv_strbuf_destroy(&b);
    }
    {
        LnvLayoutSchema *none = NULL;
        if (lnv_layout_schema_create(l->f->ui, &none) != LNV_ERR_WRONG_THREAD || none != NULL) l->wrong++;
    }
    lnv_layout_schema_release(l->schema);
    lnv_atomic_store_u32(&l->done, 1u, LNV_ORDER_RELEASE);
}

/* Another thread loads layouts while the UI gets new classes: a schema is a copy. */
static void test_lw_threads(void)
{
    LwUi_ f;
    LwLoader_ l;
    LnvThread *thread = NULL;
    char name[16];
    uint32_t i;
    if (!lw_open(&f, LW_ALL)) return;
    (void)lw_hex_view(f.ui);
    memset(&l, 0, sizeof(l));
    l.f = &f;
    l.schema = lw_schema(&f);
    LNV_REQUIRE(lnv_thread_create(NULL, lw_loader, &l, "loader", &thread) == LNV_OK);
    for (i = 0u; i < 2000u && (i < 50u || lnv_atomic_load_u32(&l.done, LNV_ORDER_ACQUIRE) == 0u); ++i) {
        LnvLayoutSchema *now;
        snprintf(name, sizeof(name), "New%u", (unsigned)i);
        if (i < 200u) (void)lw_register(f.ui, name, "HexView", LNV_CONTENT_NONE, NULL, 0u, NULL, 0u);
        now = lw_schema(&f);
        lnv_layout_schema_release(now);
    }
    lnv_thread_join(thread);
    LNV_CHECK_EQ_U64(l.wrong, 0u);
    lw_close(&f);
}

/* ==== The test that an application has ======================================================= */

/* Written with layout.h alone: the file next to the layouts has what the program registers. */
static void test_lw_committed_file(void)
{
    static const char committed[] = "{\n"
                                    "  \"format\": 1,\n"
                                    "  \"widgets\": [\n"
                                    "    {\n"
                                    "      \"name\": \"HexView\",\n"
                                    "      \"base\": \"ScrollArea\",\n"
                                    "      \"content\": \"none\",\n"
                                    "      \"focusable\": true,\n"
                                    "      \"properties\": [\n"
                                    "        {\n"
                                    "          \"name\": \"bytesPerRow\",\n"
                                    "          \"type\": \"Int32\",\n"
                                    "          \"min\": 1,\n"
                                    "          \"max\": 64,\n"
                                    "          \"bindable\": true\n"
                                    "        },\n"
                                    "        {\n"
                                    "          \"name\": \"readOnly\",\n"
                                    "          \"type\": \"Bool\",\n"
                                    "          \"bindable\": true\n"
                                    "        },\n"
                                    "        {\n"
                                    "          \"name\": \"radix\",\n"
                                    "          \"type\": \"Enum\",\n"
                                    "          \"values\": [\n"
                                    "            \"hex\",\n"
                                    "            \"octal\",\n"
                                    "            \"binary\"\n"
                                    "          ]\n"
                                    "        },\n"
                                    "        {\n"
                                    "          \"name\": \"shown\",\n"
                                    "          \"type\": \"Flags\",\n"
                                    "          \"values\": [\n"
                                    "            \"offsets\",\n"
                                    "            \"bytes\",\n"
                                    "            \"text\"\n"
                                    "          ]\n"
                                    "        },\n"
                                    "        {\n"
                                    "          \"name\": \"zoom\",\n"
                                    "          \"type\": \"Float\",\n"
                                    "          \"min\": 0.1,\n"
                                    "          \"animatable\": true\n"
                                    "        },\n"
                                    "        {\n"
                                    "          \"name\": \"lineBrush\",\n"
                                    "          \"type\": \"Brush\",\n"
                                    "          \"inherits\": true\n"
                                    "        },\n"
                                    "        {\n"
                                    "          \"name\": \"ruler\",\n"
                                    "          \"type\": \"NodeRef\"\n"
                                    "        },\n"
                                    "        {\n"
                                    "          \"name\": \"column\",\n"
                                    "          \"type\": \"Int32\",\n"
                                    "          \"attached\": true\n"
                                    "        }\n"
                                    "      ],\n"
                                    "      \"events\": [\n"
                                    "        {\n"
                                    "          \"name\": \"onSelectionChange\",\n"
                                    "          \"routing\": \"bubble\"\n"
                                    "        },\n"
                                    "        {\n"
                                    "          \"name\": \"onHexEdit\",\n"
                                    "          \"routing\": \"direct\"\n"
                                    "        }\n"
                                    "      ]\n"
                                    "    }\n"
                                    "  ]\n"
                                    "}\n";
    LwUi_ f;
    LnvLayoutSchema *schema = NULL;
    LnvStrBuf now;
    if (!lw_open(&f, LW_ALL)) return;
    (void)lw_hex_view(f.ui); /* what the program does at its start */
    lnv_strbuf_init(&now, NULL);
    LNV_CHECK_OK(lnv_layout_schema_create(f.ui, &schema));
    LNV_CHECK_OK(lnv_layout_schema_write_json(schema, &now));
    if (strcmp(lnv_strbuf_cstr(&now), committed) != 0) {
        printf("ui/widgets.json is not what the program registers. Put this into it:\n%s", lnv_strbuf_cstr(&now));
        LNV_CHECK(false);
    }
    lnv_strbuf_destroy(&now);
    lnv_layout_schema_release(schema);
    lw_close(&f);
}

LNV_TEST_SUITE(layout_widgets) = {
    {"layout.runtime.widgets.with_and_without", test_lw_with_and_without},
    {"layout.runtime.widgets.mistakes", test_lw_mistakes},
    {"layout.runtime.widgets.same_as_c", test_lw_same_as_c},
#if defined(LNV_TEST_WIDGETS_JSON)
    {"layout.runtime.widgets.compiled", test_lw_compiled},
#endif
    {"layout.runtime.widgets.compiled_without_schema", test_lw_compiled_without_schema},
    {"layout.runtime.widgets.theme", test_lw_theme},
    {"layout.runtime.widgets.old_desc", test_lw_old_desc},
    {"layout.runtime.widgets.arguments", test_lw_arguments},
    {"layout.runtime.widgets.derived", test_lw_derived},
    {"layout.runtime.widgets.parts", test_lw_parts},
    {"layout.runtime.widgets.names", test_lw_names},
    {"layout.runtime.widgets.names_in_one_place", test_lw_names_in_one_place},
    {"layout.runtime.widgets.named_like_a_builtin", test_lw_named_like_a_builtin},
    {"layout.runtime.widgets.too_many", test_lw_too_many},
    {"layout.runtime.widgets.not_registered", test_lw_not_registered},
    {"layout.runtime.widgets.int32_limits_and_names", test_lw_int32_limits_and_names},
    {"layout.runtime.widgets.inherited", test_lw_inherited},
    {"layout.runtime.widgets.event_not_registered", test_lw_event_not_registered},
    {"layout.runtime.widgets.out_of_memory", test_lw_out_of_memory},
    {"layout.runtime.widgets.threads", test_lw_threads},
    {"layout.runtime.widgets.committed_file", test_lw_committed_file},
};
LNV_TEST_SUITE_COUNT(layout_widgets);
