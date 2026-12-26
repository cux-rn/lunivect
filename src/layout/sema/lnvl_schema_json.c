/*
 * Lunivect Layout Sema - the widgets of an application as JSON for `layoutc --widgets` (RFC-0043 §9.4).
 * A file of its own: a program that does not write it does not have it, also not the names below. tools/lnvl-widgets reads it.
 * SPDX-License-Identifier: MIT
 *
 * Depends ONLY on Lunivect::Core.
 */
#include "lnvl_schema.h"
#include "lunivect/core/json.h"

#include <string.h>

static const char *const lnvl_vtype_metadata_names_[] = {
    NULL,        "Bool",      "Int32",       "Float", "Length", "Color",       "String",   "Enum",
    "Flags",     "Thickness", "CornerRadii", "Size",  "Point",  "Transform2D", "ImageRef", "Brush",
    "Duration",  "Easing",    "NodeRef",     "CommandRef", "Tracks", "Shadows", "Filters",
};

const char *lnvl_vtype_metadata_name(uint32_t vtype)
{
    return vtype < sizeof(lnvl_vtype_metadata_names_) / sizeof(lnvl_vtype_metadata_names_[0]) ? lnvl_vtype_metadata_names_[vtype]
                                                                                              : NULL;
}

static void wsjson_text_(LnvJsonWriter *w, const char *key, const char *value)
{
    (void)lnv_json_write_key(w, key);
    (void)lnv_json_write_string(w, value);
}

static void wsjson_flag_(LnvJsonWriter *w, const char *key, bool set)
{
    if (!set) return;
    (void)lnv_json_write_key(w, key);
    (void)lnv_json_write_bool(w, true);
}

static void wsjson_limit_(LnvJsonWriter *w, const char *key, bool set, double v)
{
    if (!set) return;
    (void)lnv_json_write_key(w, key);
    if (v > -1e15 && v < 1e15 && v == (double)(int64_t)v) (void)lnv_json_write_i64(w, (int64_t)v);
    else (void)lnv_json_write_f64(w, v);
}

static void wsjson_prop_(LnvJsonWriter *w, const LnvlSchemaProp *p, const char *widget)
{
    const char *name = p->name;
    const size_t cls = strlen(widget);
    uint32_t i;
    /* As in metadata/widgets: without its class, unless that is another one. */
    if ((p->flags & LNVL_PROP_FLAG_ATTACHED) != 0u && strncmp(name, widget, cls) == 0 && name[cls] == '.') name += cls + 1u;
    (void)lnv_json_begin_object(w);
    wsjson_text_(w, "name", name);
    wsjson_text_(w, "type", lnvl_vtype_metadata_name(p->value_type));
    if (p->enum_count > 0u) {
        (void)lnv_json_write_key(w, "values");
        (void)lnv_json_begin_array(w);
        for (i = 0u; i < p->enum_count; ++i) (void)lnv_json_write_string(w, p->enum_names[i]);
        (void)lnv_json_end_array(w);
    }
    wsjson_limit_(w, "min", p->has_min, p->min_val);
    wsjson_limit_(w, "max", p->has_max, p->max_val);
    wsjson_flag_(w, "attached", (p->flags & LNVL_PROP_FLAG_ATTACHED) != 0u);
    wsjson_flag_(w, "inherits", (p->flags & LNVL_PROP_FLAG_INHERITS) != 0u);
    wsjson_flag_(w, "bindable", (p->flags & LNVL_PROP_FLAG_BINDABLE) != 0u);
    wsjson_flag_(w, "animatable", (p->flags & LNVL_PROP_FLAG_ANIMATABLE) != 0u);
    wsjson_flag_(w, "deprecated", (p->flags & LNVL_PROP_FLAG_DEPRECATED) != 0u);
    (void)lnv_json_end_object(w);
}

LnvResult lnvl_schema_write_json(const LnvlSchemaTable *sc, LnvStrBuf *io_text)
{
    static const char *const contents[] = { "none", "single", "multiple" };
    static const char *const routings[] = { "direct", "bubble", "tunnelBubble" };
    const size_t before = io_text->len;
    LnvJsonWriter w;
    uint32_t i, j;
    LnvResult r = lnv_json_writer_init(&w, io_text, 2u);
    if (r != LNV_OK) return r;
    (void)lnv_json_begin_object(&w);
    (void)lnv_json_write_key(&w, "format");
    (void)lnv_json_write_i64(&w, 1);
    (void)lnv_json_write_key(&w, "widgets");
    (void)lnv_json_begin_array(&w);
    for (i = lnvl_schema_first_app_widget(sc); i < sc->widget_count; ++i) {
        const LnvlSchemaWidget *c = &sc->widgets[i];
        (void)lnv_json_begin_object(&w);
        wsjson_text_(&w, "name", c->name);
        wsjson_text_(&w, "base", sc->widgets[c->base_idx].name);
        wsjson_flag_(&w, "abstract", c->is_abstract);
        wsjson_text_(&w, "content", contents[c->content_model]);
        (void)lnv_json_write_key(&w, "focusable");
        (void)lnv_json_write_bool(&w, c->focusable);
        (void)lnv_json_write_key(&w, "properties");
        (void)lnv_json_begin_array(&w);
        for (j = 0u; j < c->own_prop_count; ++j) wsjson_prop_(&w, &sc->props[c->own_prop_start + j], c->name);
        (void)lnv_json_end_array(&w);
        (void)lnv_json_write_key(&w, "events");
        (void)lnv_json_begin_array(&w);
        for (j = 0u; j < c->own_event_count; ++j) {
            const LnvlSchemaEvent *e = &sc->events[c->own_event_start + j];
            (void)lnv_json_begin_object(&w);
            wsjson_text_(&w, "name", e->name);
            wsjson_text_(&w, "routing", routings[e->routing]);
            (void)lnv_json_end_object(&w);
        }
        (void)lnv_json_end_array(&w);
        (void)lnv_json_end_object(&w);
    }
    (void)lnv_json_end_array(&w);
    (void)lnv_json_end_object(&w);
    r = lnv_json_writer_finish(&w);
    if (r == LNV_OK) {
        r = lnv_strbuf_append_char(io_text, '\n');
        if (r != LNV_OK) {
            io_text->len = before;
            io_text->data[before] = '\0';
        }
    }
    return r;
}
