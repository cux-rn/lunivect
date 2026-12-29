/*
 * Lunivect Layout Runtime - the widgets that are registered in a UI, for the checker (RFC-0043 §9.3, §9.5).
 * A file of its own: a program that does not call lnv_layout_schema_create does not have it.
 * SPDX-License-Identifier: MIT
 */
#include "layout_internal.h"
#include "../../ui/ui_class_list.h"

#include <float.h>
#include <math.h>
#include <string.h>

/* One line for each name that no layout can use. `what` and `name` say which: "property", "my-prop"; `where`: "", or " in a style". */
static void schema_warn_(const LnvContext *ctx, const char *cls, const char *what, const char *name, const char *where, const char *why)
{
    lnv_log_write(lnv_context_log_sink(ctx), LNV_LOG_WARN, "layout", NULL, 0,
                  "lnv_layout_schema_create: '%s': no layout can use the %s '%s'%s: %s", cls, what, name, where, why);
}

/* Where a property cannot be used, although it can be elsewhere: the layout language has a field of that name there. */
static const char *schema_prop_not_where_(const char *name)
{
    if (strcmp(name, "model") == 0 || strcmp(name, "uses") == 0) return " on the root node of a layout or component";
    return strcmp(name, "transition") == 0 ? " in a style" : NULL;
}

/* Why a class is not in the table; NULL: it is, or it is built in. */
static const char *schema_class_problem_(const LnvUiClassView_ *c)
{
    const LnvlSchemaTable *b = lnvl_builtin_schema();
    const char *why;
    uint32_t i;
    if (c->id < LNV_UI_CUSTOM_ID_FIRST) return NULL;
    why = lnvl_name_problem(LNVL_NAME_WIDGET, c->name, strlen(c->name));
    for (i = 0u; why == NULL && i < b->widget_count; ++i) {
        if (strcmp(b->widgets[i].name, c->name) == 0) why = "a built-in widget has this name";
    }
    return why;
}

static const char *schema_prop_problem_(const LnvPropertyInfo *p)
{
    uint32_t i;
    const char *why = lnvl_name_problem((p->flags & LNV_PROP_ATTACHED) != 0u ? LNVL_NAME_ATTACHED : LNVL_NAME_PROP, p->name,
                                        strlen(p->name));
    for (i = 0u; why == NULL && i < p->value_name_count; ++i) {
        if (!lnv_utf8_validate(p->value_names[i], strlen(p->value_names[i]), NULL)) why = "one of its value_names is not UTF-8";
    }
    return why;
}

/* The number that the program has written: 0.1, not 0.10000000149011612, or a layout could not have the limit itself. */
static double schema_limit_(float f)
{
    int digits;
    for (digits = 6; digits <= 9; ++digits) {
        char text[32];
        size_t len = 0u;
        double v = 0.0;
        if (lnv_format_f64((double)f, digits, text, sizeof(text), &len) == LNV_OK &&
            lnv_parse_f64(text, len, &v, NULL) == LNV_OK && fabs(v) <= (double)FLT_MAX && (float)v == f) {
            return v;
        }
    }
    return (double)f;
}

/* The properties that `c` has declared go to the widget that was added last, except for those that it has already. */
static LnvResult schema_add_props_(LnvlAppSchema *app, const LnvUi *ui, const LnvPropId *ids, uint32_t count)
{
    uint32_t i, k;
    for (i = 0u; i < count; ++i) {
        const LnvlSchemaWidget *w = &app->table.widgets[app->table.widget_count - 1u];
        LnvPropertyInfo info;
        LnvlSchemaProp p;
        LnvResult r = lnv_ui_property_info(ui, ids[i], &info);
        if (r != LNV_OK) return r;
        if (schema_prop_problem_(&info) != NULL) continue;
        for (k = 0u; k < w->own_prop_count; ++k) {
            if (strcmp(app->table.props[w->own_prop_start + k].name, info.name) == 0) break;
        }
        if (k < w->own_prop_count) continue;
        memset(&p, 0, sizeof(p));
        p.name = info.name;
        p.value_type = (uint8_t)info.type; /* the numbers are the same */
        if ((info.flags & LNV_PROP_ATTACHED) != 0u) p.flags |= LNVL_PROP_FLAG_ATTACHED;
        if ((info.flags & LNV_PROP_INHERITS) != 0u) p.flags |= LNVL_PROP_FLAG_INHERITS;
        if ((info.flags & LNV_PROP_BINDABLE) != 0u) p.flags |= LNVL_PROP_FLAG_BINDABLE;
        if ((info.flags & LNV_PROP_ANIMATABLE) != 0u) p.flags |= LNVL_PROP_FLAG_ANIMATABLE;
        if ((info.flags & LNV_PROP_AFFECTS_MEASURE) != 0u) p.flags |= LNVL_PROP_FLAG_MEASURE;
        if (info.type == LNV_VALUE_INT32 || info.type == LNV_VALUE_FLOAT) {
            p.has_min = isfinite(info.min_value) != 0;
            p.has_max = isfinite(info.max_value) != 0;
            /* An Int32 has the limit that the UI compares with: the shortest number for (float)INT32_MAX is 2147483600. */
            if (p.has_min) p.min_val = info.type == LNV_VALUE_INT32 ? (double)info.min_value : schema_limit_(info.min_value);
            if (p.has_max) p.max_val = info.type == LNV_VALUE_INT32 ? (double)info.max_value : schema_limit_(info.max_value);
        }
        if (info.type == LNV_VALUE_ENUM || info.type == LNV_VALUE_FLAGS) { /* the UI lets others have names as well */
            p.enum_names = info.value_names;
            p.enum_count = (uint16_t)info.value_name_count; /* 1024 at most */
        }
        r = lnvl_app_schema_add_prop(app, &p);
        if (r != LNV_OK) return r;
    }
    return LNV_OK;
}

static LnvResult schema_add_events_(LnvlAppSchema *app, const LnvUi *ui, const LnvUiClassView_ *c)
{
    uint32_t i, k;
    for (i = 0u; i < c->event_count; ++i) {
        const LnvlSchemaWidget *w = &app->table.widgets[app->table.widget_count - 1u];
        uint32_t routing = 0u;
        LnvlSchemaEvent e;
        LnvResult r;
        memset(&e, 0, sizeof(e));
        e.name = lnv_ui_event_name_(ui, c->events[i], &routing);
        e.routing = (uint8_t)routing;
        if (e.name == NULL || lnvl_name_problem(LNVL_NAME_EVENT, e.name, strlen(e.name)) != NULL) continue;
        for (k = 0u; k < w->own_event_count; ++k) {
            if (strcmp(app->table.events[w->own_event_start + k].name, e.name) == 0) break;
        }
        if (k < w->own_event_count) continue;
        r = lnvl_app_schema_add_event(app, &e);
        if (r != LNV_OK) return r;
    }
    return LNV_OK;
}

static void schema_warn_names_(const LnvUi *ui, const LnvUiClassView_ *c)
{
    const LnvContext *ctx = lnv_ui_context(ui);
    const char *why = schema_class_problem_(c);
    uint32_t i;
    if (why != NULL) schema_warn_(ctx, c->name, "widget", c->name, "", why);
    for (i = 0u; i < c->prop_count + c->attached_count; ++i) {
        LnvPropertyInfo info;
        const char *where = "";
        if (lnv_ui_property_info(ui, i < c->prop_count ? c->props[i] : c->attached[i - c->prop_count], &info) != LNV_OK) continue;
        why = schema_prop_problem_(&info);
        if (why == NULL && (where = schema_prop_not_where_(info.name)) != NULL) why = "it means something else there";
        if (why != NULL) schema_warn_(ctx, c->name, "property", info.name, where, why);
    }
    for (i = 0u; i < c->event_count; ++i) {
        uint32_t routing = 0u;
        const char *name = lnv_ui_event_name_(ui, c->events[i], &routing);
        why = name != NULL ? lnvl_name_problem(LNVL_NAME_EVENT, name, strlen(name)) : NULL;
        if (why != NULL) schema_warn_(ctx, c->name, "event", name, "", why);
    }
}

/* `c` with what it has from classes that are not in the table themselves. */
static LnvResult schema_add_class_(LnvlAppSchema *app, const LnvUi *ui, const LnvUiClassView_ *c)
{
    LnvUiClassView_ level = *c;
    LnvlSchemaWidget w;
    LnvResult r;
    uint32_t i;
    memset(&w, 0, sizeof(w));
    w.name = c->name;
    w.content_model = (LnvlSchemaContentModel)c->content;
    w.focusable = c->focusable;
    do {
        if (!lnv_ui_class_at_(ui, level.base, &level)) return LNV_ERR_INVALID_ARGUMENT; /* only Node has no base */
    } while (schema_class_problem_(&level) != NULL);
    for (i = 0u; i < app->table.widget_count; ++i) {
        if (strcmp(app->table.widgets[i].name, level.name) == 0) break;
    }
    if (i == app->table.widget_count) return LNV_ERR_INVALID_ARGUMENT; /* every class before `c` is in it, and the built-in ones */
    w.base_idx = (int32_t)i;
    r = lnvl_app_schema_add_widget(app, &w);
    for (level = *c; r == LNV_OK;) {
        r = schema_add_props_(app, ui, level.props, level.prop_count);
        if (r == LNV_OK) r = schema_add_props_(app, ui, level.attached, level.attached_count);
        if (!lnv_ui_class_at_(ui, level.base, &level) || schema_class_problem_(&level) == NULL) break;
    }
    for (level = *c; r == LNV_OK;) {
        r = schema_add_events_(app, ui, &level);
        if (!lnv_ui_class_at_(ui, level.base, &level) || schema_class_problem_(&level) == NULL) break;
    }
    return r;
}

static void schema_destroy_(LnvLayoutSchema *schema)
{
    LnvContext *ctx = schema->ctx;
    lnvl_app_schema_free(&schema->app);
    lnv_free(schema->alloc, schema, sizeof(*schema), LNV_ALIGNOF(LnvLayoutSchema));
    lnv_context_object_destroyed(ctx);
}

LnvResult lnv_layout_schema_create(const LnvUi *ui, LnvLayoutSchema **out_schema)
{
    LnvContext *ctx;
    const LnvAllocator *alloc;
    LnvLayoutSchema *s;
    LnvUiClassView_ c;
    uint32_t i, props = 0u, events = 0u, widgets = 0u;
    LnvResult r;
    if (out_schema != NULL) *out_schema = NULL;
    if (ui == NULL || out_schema == NULL) return LNV_ERR_INVALID_ARGUMENT;
    ctx = lnv_ui_context(ui);
    r = lnv_context_check_thread(ctx);
    if (r != LNV_OK) return lnv_context_fail(ctx, r, "lnv_layout_schema_create: called from wrong thread");
    alloc = lnv_context_allocator(ctx);
    for (i = 0u; lnv_ui_class_at_(ui, i, &c); ++i) {
        if (c.id < LNV_UI_CUSTOM_ID_FIRST) continue;
        widgets++;
        props += c.prop_count + c.attached_count;
        events += c.event_count;
    }
    s = (LnvLayoutSchema *)lnv_alloc(alloc, sizeof(*s), LNV_ALIGNOF(LnvLayoutSchema));
    if (s == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(s, 0, sizeof(*s));
    s->ctx = ctx;
    s->alloc = alloc;
    s->destroy = schema_destroy_;
    lnv_atomic_store_u32(&s->refcount, 1u, LNV_ORDER_RELAXED);
    r = props > LNVL_SCHEMA_MAX_ROWS || events > LNVL_SCHEMA_MAX_ROWS
            ? LNV_ERR_LIMIT_EXCEEDED
            : lnvl_app_schema_init(&s->app, alloc, widgets, props, events);
    if (r == LNV_OK) {
        for (i = 0u; r == LNV_OK && lnv_ui_class_at_(ui, i, &c); ++i) {
            if (c.id < LNV_UI_CUSTOM_ID_FIRST) continue;
            schema_warn_names_(ui, &c);
            if (schema_class_problem_(&c) == NULL) r = schema_add_class_(&s->app, ui, &c);
        }
        if (r != LNV_OK) lnvl_app_schema_free(&s->app);
    }
    if (r != LNV_OK) {
        lnv_free(alloc, s, sizeof(*s), LNV_ALIGNOF(LnvLayoutSchema));
        if (r != LNV_ERR_LIMIT_EXCEEDED) return r;
        return lnv_context_fail(ctx, r, "lnv_layout_schema_create: more than %u properties or events with those of the built-in widgets",
                                (unsigned)LNVL_SCHEMA_MAX_ROWS);
    }
    lnv_context_object_created(ctx);
    *out_schema = s;
    return LNV_OK;
}

LnvResult lnv_layout_schema_write_json(const LnvLayoutSchema *schema, LnvStrBuf *io_text)
{
    if (schema == NULL || io_text == NULL) return LNV_ERR_INVALID_ARGUMENT;
    return lnvl_schema_write_json(&schema->app.table, io_text);
}
