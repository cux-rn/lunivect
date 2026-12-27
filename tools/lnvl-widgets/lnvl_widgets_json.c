/*
 * lnvl-widgets - reader for the files of `--widgets` (RFC-0043 §9.4).
 * SPDX-License-Identifier: MIT
 */
#include "lnvl_widgets_json.h"
#include "lunivect/core/json.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define WJ_MAX_PATH 8u

/* What has a name already: which rows of the table have it, and which widget was the last. */
typedef struct WjNames_ {
    LnvStrIntern ids;
    LnvVec rows;      /* WjRow_ for each id from 1 on */
} WjNames_;

typedef struct WjRow_ {
    uint32_t row;
    uint32_t widget;
} WjRow_;

typedef struct Wj_ {
    LnvlAppSchema *schema;
    uint32_t first_widget;          /* of this file */
    const char *file;
    const char *text;
    size_t len;
    const LnvJsonValue *widgets;    /* the array; NULL: the file is one widget */
    WjNames_ props, events;
    uint32_t path[WJ_MAX_PATH];     /* where the reader is: member or item number, level by level */
    uint32_t depth;
    char *out_error;
    size_t error_cap;
} Wj_;

/* ==== Where something is ===================================================================== */

/* JSON does not say where its values are. The text is known to be right, so the place is found by going through it again. */

static size_t wj_space_(const Wj_ *w, size_t at)
{
    while (at < w->len && (w->text[at] == ' ' || w->text[at] == '\t' || w->text[at] == '\r' || w->text[at] == '\n')) at++;
    return at;
}

/* From the quote at the beginning to behind the one at the end. */
static size_t wj_string_(const Wj_ *w, size_t at)
{
    for (at++; at < w->len && w->text[at] != '"'; at++) {
        if (w->text[at] == '\\') at++;
    }
    return at < w->len ? at + 1u : w->len;
}

static size_t wj_value_(const Wj_ *w, size_t at)
{
    uint32_t open = 0u;
    while (at < w->len) {
        const char c = w->text[at];
        if (c == '"') {
            at = wj_string_(w, at);
        } else if (c == '{' || c == '[') {
            open++;
            at++;
            continue;
        } else if (c == '}' || c == ']') {
            if (open == 0u) return at; /* what it is in ends */
            open--;
            at++;
        } else if (open > 0u) {
            at++;
            continue;
        } else {
            while (at < w->len && strchr(",]} \t\r\n", w->text[at]) == NULL) at++;
        }
        if (open == 0u) return at;
    }
    return at;
}

static uint32_t wj_line_(const Wj_ *w)
{
    size_t at = 0u, i;
    uint32_t d, line = 1u;
    if (w->len >= 3u && memcmp(w->text, "\xEF\xBB\xBF", 3u) == 0) at = 3u;
    at = wj_space_(w, at);
    for (d = 0u; d < w->depth && at < w->len; ++d) {
        const bool object = w->text[at] == '{';
        uint32_t k;
        if (!object && w->text[at] != '[') break;
        at = wj_space_(w, at + 1u);
        for (k = 0u; k < w->path[d] && at < w->len; ++k) {
            if (object) at = wj_space_(w, wj_space_(w, wj_string_(w, at)) + 1u); /* key, colon */
            at = wj_space_(w, wj_value_(w, at));
            if (at < w->len && w->text[at] == ',') at = wj_space_(w, at + 1u);
        }
        if (object && d + 1u < w->depth) at = wj_space_(w, wj_space_(w, wj_string_(w, at)) + 1u);
    }
    for (i = 0u; i < at && i < w->len; ++i) {
        if (w->text[i] == '\n') line++;
    }
    return line;
}

/* ==== Errors ================================================================================= */

void lnvl_one_line(char *text, bool utf8)
{
    const unsigned char *from = (const unsigned char *)text;
    while (*from != 0u) {
        if (utf8 && from[0] == 0xC2u && from[1] >= 0x80u && from[1] <= 0x9Fu) {
            *text++ = '?';
            from += 2;
        } else {
            *text++ = *from < 0x20u || *from == 0x7Fu ? '?' : (char)*from;
            from++;
        }
    }
    *text = '\0';
}

static void wj_say_(const char *file, char *out_error, size_t error_cap, const char *fmt, ...) LNV_PRINTF_FORMAT(4, 5);

/* All that is ever put into `out_error`: the name of the file and what comes behind it. */
static void wj_say_(const char *file, char *out_error, size_t error_cap, const char *fmt, ...)
{
    char why[440];
    va_list ap;
    if (error_cap == 0u) return;
    va_start(ap, fmt);
    (void)vsnprintf(why, sizeof(why), fmt, ap);
    va_end(ap);
    lnvl_one_line(why, true);
    (void)snprintf(out_error, error_cap, "%.400s%s", file, why);
    lnvl_one_line(out_error, false);
}

static LnvResult wj_fail_(const Wj_ *w, LnvResult r, const char *fmt, ...) LNV_PRINTF_FORMAT(3, 4);

/* "file:line: ..." with the line that the reader is at. */
static LnvResult wj_fail_(const Wj_ *w, LnvResult r, const char *fmt, ...)
{
    char why[400];
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(why, sizeof(why), fmt, ap);
    va_end(ap);
    wj_say_(w->file, w->out_error, w->error_cap, ":%u: %s", (unsigned)wj_line_(w), why);
    return r;
}

static LnvResult wj_no_memory_(const Wj_ *w)
{
    wj_say_(w->file, w->out_error, w->error_cap, ": out of memory");
    return LNV_ERR_OUT_OF_MEMORY;
}

/* ==== Reading ================================================================================ */

/* `known`: the keys that are read, and those that metadata/widgets has as well but that say nothing about layouts; each with a 0
 * behind it. Any other is an error: a misspelled one would only be noticed much later. */
static LnvResult wj_check_keys_(Wj_ *w, const LnvJsonValue *object, const char *what, const char *known)
{
    uint32_t i;
    for (i = 0u; i < lnv_json_count(object); ++i) {
        const LnvStr key = lnv_json_key_at(object, i);
        const char *k = known;
        while (*k != '\0' && (strlen(k) != key.len || memcmp(k, key.ptr, key.len) != 0)) k += strlen(k) + 1u;
        if (*k == '\0') {
            w->path[w->depth++] = i;
            return wj_fail_(w, LNV_ERR_INVALID_DATA, "%s has no '%.64s'", what, key.ptr);
        }
    }
    return LNV_OK;
}

/* Go to a member of `object`: its value, and the reader is there. NULL: there is none, and the reader stays. */
static const LnvJsonValue *wj_enter_(Wj_ *w, const LnvJsonValue *object, const char *key)
{
    uint32_t i;
    for (i = 0u; i < lnv_json_count(object); ++i) {
        if (strcmp(lnv_json_key_at(object, i).ptr, key) == 0) {
            w->path[w->depth++] = i;
            return lnv_json_at(object, i);
        }
    }
    return NULL;
}

/* *out stays as it is if there is no such member. */
static LnvResult wj_text_(Wj_ *w, const LnvJsonValue *object, const char *key, const char **out)
{
    const LnvJsonValue *v = wj_enter_(w, object, key);
    if (v == NULL) return LNV_OK;
    if (lnv_json_get_cstr(v, out) != LNV_OK) return wj_fail_(w, LNV_ERR_INVALID_DATA, "'%s' is not a text", key);
    w->depth--;
    return LNV_OK;
}

static LnvResult wj_flag_(Wj_ *w, const LnvJsonValue *object, const char *key, bool *out)
{
    const LnvJsonValue *v = wj_enter_(w, object, key);
    if (v == NULL) return LNV_OK;
    if (lnv_json_get_bool(v, out) != LNV_OK) return wj_fail_(w, LNV_ERR_INVALID_DATA, "'%s' is neither true nor false", key);
    w->depth--;
    return LNV_OK;
}

/* The number of the text of `object`[`key`] in `list`, which has a 0 behind each. */
static LnvResult wj_choice_(Wj_ *w, const LnvJsonValue *object, const char *key, const char *list, uint8_t *out)
{
    const LnvJsonValue *v = wj_enter_(w, object, key);
    const char *text = "", *l = list;
    if (v == NULL) return wj_fail_(w, LNV_ERR_INVALID_DATA, "'%s' is missing", key);
    (void)lnv_json_get_cstr(v, &text);
    for (*out = 0u; *l != '\0' && strcmp(l, text) != 0; l += strlen(l) + 1u) ++*out;
    if (*l == '\0') return wj_fail_(w, LNV_ERR_INVALID_DATA, "'%s' is \"%.64s\", which is none of its values", key, text);
    w->depth--;
    return LNV_OK;
}

static LnvResult wj_limit_(Wj_ *w, const LnvJsonValue *object, const char *key, bool *out_has, double *out)
{
    const LnvJsonValue *v = wj_enter_(w, object, key);
    if (v == NULL) return LNV_OK;
    if (lnv_json_get_f64(v, out) != LNV_OK) return wj_fail_(w, LNV_ERR_INVALID_DATA, "'%s' is not a number", key);
    *out_has = true;
    w->depth--;
    return LNV_OK;
}

static LnvResult wj_name_(Wj_ *w, const LnvJsonValue *object, const char **out)
{
    LnvResult r;
    if (lnv_json_type(object) != LNV_JSON_OBJECT) return wj_fail_(w, LNV_ERR_INVALID_DATA, "expected { \"name\": ... }");
    r = wj_text_(w, object, "name", out);
    if (r == LNV_OK && *out == NULL) r = wj_fail_(w, LNV_ERR_INVALID_DATA, "'name' is missing");
    return r;
}

static LnvResult wj_check_name_(Wj_ *w, LnvlNameKind kind, const char *name)
{
    const char *why = lnvl_name_problem(kind, name, strlen(name));
    return why != NULL ? wj_fail_(w, LNV_ERR_INVALID_DATA, "no layout can use the name '%.80s': %s", name, why) : LNV_OK;
}

/* ---- Names that are there already ---- */

static void wj_names_init_(WjNames_ *n, const LnvAllocator *alloc)
{
    lnv_str_intern_init(&n->ids, alloc, 0u);
    lnv_vec_init(&n->rows, alloc, sizeof(WjRow_), LNV_ALIGNOF(WjRow_));
}

static void wj_names_free_(WjNames_ *n)
{
    lnv_str_intern_destroy(&n->ids);
    lnv_vec_destroy(&n->rows);
}

/* Where the row of this name is remembered; before the first one its `row` is UINT32_MAX. NULL: no memory. */
static WjRow_ *wj_names_at_(WjNames_ *n, const char *name)
{
    static const WjRow_ none = { UINT32_MAX, UINT32_MAX };
    uint32_t id = 0u;
    if (lnv_str_intern(&n->ids, lnv_str_from_cstr(name), &id) != LNV_OK) return NULL;
    while (n->rows.count <= id) {
        if (lnv_vec_push(&n->rows, &none) != LNV_OK) return NULL;
    }
    return LNV_VEC_AT(&n->rows, WjRow_, id);
}

static bool wj_same_prop_(const LnvlSchemaProp *a, const LnvlSchemaProp *b)
{
    uint32_t i;
    if (a->value_type != b->value_type || a->enum_count != b->enum_count) return false;
    for (i = 0u; i < a->enum_count; ++i) {
        if (strcmp(a->enum_names[i], b->enum_names[i]) != 0) return false;
    }
    return true;
}

/* ---- The parts of a widget ---- */

/* `values`: room for LNVL_SCHEMA_MAX_VALUE_NAMES. */
static LnvResult wj_read_values_(Wj_ *w, const LnvJsonValue *object, LnvlSchemaProp *p, const char **values)
{
    const LnvJsonValue *v = wj_enter_(w, object, "values");
    const uint32_t most = p->value_type == LNVL_VTYPE_FLAGS ? 32u : LNVL_SCHEMA_MAX_VALUE_NAMES;
    uint32_t i;
    if (v == NULL) {
        if (p->value_type != LNVL_VTYPE_ENUM && p->value_type != LNVL_VTYPE_FLAGS) return LNV_OK;
        return wj_fail_(w, LNV_ERR_INVALID_DATA, "property '%.80s' needs 'values'", p->name);
    }
    if (p->value_type != LNVL_VTYPE_ENUM && p->value_type != LNVL_VTYPE_FLAGS) {
        return wj_fail_(w, LNV_ERR_INVALID_DATA, "property '%.80s' has the type '%s', which has no 'values'", p->name,
                        lnvl_vtype_metadata_name(p->value_type));
    }
    if (lnv_json_type(v) != LNV_JSON_ARRAY || lnv_json_count(v) == 0u || lnv_json_count(v) > most) {
        return wj_fail_(w, LNV_ERR_INVALID_DATA, "'values' of '%.80s' is not a list of 1 to %u texts", p->name, (unsigned)most);
    }
    w->depth++;
    for (i = 0u; i < lnv_json_count(v); ++i) {
        w->path[w->depth - 1u] = i;
        if (lnv_json_get_cstr(lnv_json_at(v, i), &values[i]) != LNV_OK) {
            return wj_fail_(w, LNV_ERR_INVALID_DATA, "one of the 'values' of '%.80s' is not a text", p->name);
        }
    }
    w->depth -= 2u;
    p->enum_names = values;
    p->enum_count = (uint16_t)lnv_json_count(v);
    return LNV_OK;
}

/* `p` with its whole name, for the widget that was added last. */
static LnvResult wj_add_prop_(Wj_ *w, const LnvlSchemaProp *p)
{
    const uint32_t widget = w->schema->table.widget_count - 1u;
    WjRow_ *seen = wj_names_at_(&w->props, p->name);
    LnvResult r;
    if (seen == NULL) return wj_no_memory_(w);
    if (seen->widget == widget) {
        return wj_fail_(w, LNV_ERR_INVALID_DATA, "property '%.80s' is there twice in '%.80s'", p->name, w->schema->table.widgets[widget].name);
    }
    if (seen->row != UINT32_MAX) {
        const LnvlSchemaProp *prev = &w->schema->table.props[seen->row];
        if (!wj_same_prop_(prev, p)) {
            return wj_fail_(w, LNV_ERR_INVALID_DATA, "property '%.80s' has another type or other values than that of '%.80s': a UI cannot have both",
                            p->name, w->schema->table.widgets[prev->owner_widget_idx].name);
        }
        if (((prev->flags ^ p->flags) & (LNVL_PROP_FLAG_INHERITS | LNVL_PROP_FLAG_ATTACHED)) != 0u) {
            return wj_fail_(w, LNV_ERR_INVALID_DATA, "property '%.80s' differs in 'inherits' or 'attached' from that of '%.80s': a UI cannot have both",
                            p->name, w->schema->table.widgets[prev->owner_widget_idx].name);
        }
    }
    r = lnvl_app_schema_add_prop(w->schema, p);
    if (r == LNV_ERR_LIMIT_EXCEEDED) {
        return wj_fail_(w, r, "more than %u properties with those of the built-in widgets", (unsigned)LNVL_SCHEMA_MAX_ROWS);
    }
    if (r != LNV_OK) return wj_no_memory_(w);
    seen->row = w->schema->table.prop_count - 1u;
    seen->widget = widget;
    return LNV_OK;
}

static LnvResult wj_read_prop_(Wj_ *w, const LnvJsonValue *object)
{
    static const char known[] = "name\0type\0values\0min\0max\0attached\0inherits\0bindable\0animatable\0deprecated\0"
                                "default\0affects\0since\0doc\0";
    const char *cls = w->schema->table.widgets[w->schema->table.widget_count - 1u].name;
    const char *type = NULL, *name = NULL;
    const char *values[LNVL_SCHEMA_MAX_VALUE_NAMES];
    const LnvJsonValue *old;
    LnvStrBuf full;
    LnvlSchemaProp p;
    bool attached = false, inherits = false, bindable = false, animatable = false, deprecated = false;
    LnvResult r;

    memset(&p, 0, sizeof(p));
    r = wj_name_(w, object, &name);
    if (r == LNV_OK) r = wj_check_keys_(w, object, "a property", known);
    if (r == LNV_OK) r = wj_text_(w, object, "type", &type);
    if (r != LNV_OK) return r;
    if (type == NULL) return wj_fail_(w, LNV_ERR_INVALID_DATA, "'type' of property '%.80s' is missing", name);
    for (p.value_type = 1u; lnvl_vtype_metadata_name(p.value_type) != NULL; ++p.value_type) {
        if (strcmp(lnvl_vtype_metadata_name(p.value_type), type) == 0) break;
    }
    if (lnvl_vtype_metadata_name(p.value_type) == NULL) {
        return wj_fail_(w, LNV_ERR_INVALID_DATA, "property '%.80s' has the type '%.64s', which there is not", name, type);
    }
    p.name = name;
    r = wj_read_values_(w, object, &p, values);
    if (r == LNV_OK) r = wj_limit_(w, object, "min", &p.has_min, &p.min_val);
    if (r == LNV_OK) r = wj_limit_(w, object, "max", &p.has_max, &p.max_val);
    if (r == LNV_OK && p.has_min && p.has_max && p.min_val > p.max_val) {
        r = wj_fail_(w, LNV_ERR_INVALID_DATA, "'min' of property '%.80s' is more than its 'max'", name);
    }
    if (r == LNV_OK) r = wj_flag_(w, object, "attached", &attached);
    if (r == LNV_OK) r = wj_flag_(w, object, "inherits", &inherits);
    if (r == LNV_OK) r = wj_flag_(w, object, "bindable", &bindable);
    if (r == LNV_OK) r = wj_flag_(w, object, "animatable", &animatable);
    if (r != LNV_OK) return r;
    /* metadata/widgets: true, or what to use instead */
    old = lnv_json_find(object, "deprecated");
    if (lnv_json_type(old) == LNV_JSON_STRING) deprecated = true;
    else r = wj_flag_(w, object, "deprecated", &deprecated);
    if (r != LNV_OK) return r;
    p.flags = (uint8_t)((attached ? LNVL_PROP_FLAG_ATTACHED : 0u) | (inherits ? LNVL_PROP_FLAG_INHERITS : 0u) |
                        (bindable ? LNVL_PROP_FLAG_BINDABLE : 0u) | (animatable ? LNVL_PROP_FLAG_ANIMATABLE : 0u) |
                        (deprecated ? LNVL_PROP_FLAG_DEPRECATED : 0u));

    lnv_strbuf_init(&full, w->schema->alloc);
    if (attached && strchr(name, '.') == NULL) {
        r = lnv_strbuf_append_cstr(&full, cls);
        if (r == LNV_OK) r = lnv_strbuf_append_char(&full, '.');
        if (r == LNV_OK) r = lnv_strbuf_append_cstr(&full, name);
        if (r != LNV_OK) {
            lnv_strbuf_destroy(&full);
            return wj_no_memory_(w);
        }
        p.name = lnv_strbuf_cstr(&full);
    }
    r = wj_check_name_(w, attached ? LNVL_NAME_ATTACHED : LNVL_NAME_PROP, p.name);
    if (r == LNV_OK) r = wj_add_prop_(w, &p);
    lnv_strbuf_destroy(&full);
    return r;
}

static LnvResult wj_read_event_(Wj_ *w, const LnvJsonValue *object)
{
    const uint32_t widget = w->schema->table.widget_count - 1u;
    LnvlSchemaEvent e;
    WjRow_ *seen;
    LnvResult r;
    memset(&e, 0, sizeof(e));
    r = wj_name_(w, object, &e.name);
    if (r == LNV_OK) r = wj_check_keys_(w, object, "an event", "name\0routing\0args\0doc\0");
    if (r == LNV_OK) r = wj_check_name_(w, LNVL_NAME_EVENT, e.name);
    if (r == LNV_OK) r = wj_choice_(w, object, "routing", "direct\0bubble\0tunnelBubble\0", &e.routing);
    if (r != LNV_OK) return r;
    seen = wj_names_at_(&w->events, e.name);
    if (seen == NULL) return wj_no_memory_(w);
    if (seen->widget == widget) {
        return wj_fail_(w, LNV_ERR_INVALID_DATA, "event '%.80s' is there twice in '%.80s'", e.name, w->schema->table.widgets[widget].name);
    }
    if (seen->row != UINT32_MAX && w->schema->table.events[seen->row].routing != e.routing) {
        return wj_fail_(w, LNV_ERR_INVALID_DATA, "event '%.80s' has another routing than that of '%.80s': a UI cannot have both", e.name,
                        w->schema->table.widgets[w->schema->table.events[seen->row].owner_widget_idx].name);
    }
    r = lnvl_app_schema_add_event(w->schema, &e);
    if (r == LNV_ERR_LIMIT_EXCEEDED) {
        return wj_fail_(w, r, "more than %u events with those of the built-in widgets", (unsigned)LNVL_SCHEMA_MAX_ROWS);
    }
    if (r != LNV_OK) return wj_no_memory_(w);
    seen->row = w->schema->table.event_count - 1u;
    seen->widget = widget;
    return LNV_OK;
}

static uint32_t wj_find_widget_(const LnvlSchemaTable *t, const char *name)
{
    uint32_t i;
    for (i = 0u; i < t->widget_count; ++i) {
        if (strcmp(t->widgets[i].name, name) == 0) break;
    }
    return i;
}

static const char *wj_text_of_(const LnvJsonValue *object, const char *key)
{
    const char *s = NULL;
    (void)lnv_json_get_cstr(lnv_json_find(object, key), &s);
    return s != NULL ? s : "";
}

/* Nothing before the widget has the name of its base. Does something behind it? */
static LnvResult wj_no_base_(const Wj_ *w, const char *name, const char *base)
{
    const uint32_t count = lnv_json_count(w->widgets); /* 0 for a file that is one widget */
    const char *next = base;
    uint32_t steps, i;
    for (steps = 0u; steps <= count; ++steps) {
        if (strcmp(next, name) == 0) break;
        for (i = 0u; i < count && strcmp(wj_text_of_(lnv_json_at(w->widgets, i), "name"), next) != 0; ++i) {}
        if (i == count) break;
        next = wj_text_of_(lnv_json_at(w->widgets, i), "base");
    }
    if (steps > count || strcmp(next, name) == 0) {
        return wj_fail_(w, LNV_ERR_INVALID_DATA, "the base classes of '%.80s' go in a circle", name);
    }
    if (steps > 0u) {
        return wj_fail_(w, LNV_ERR_INVALID_DATA, "base class '%.80s' of '%.80s' comes later: put it before", base, name);
    }
    return wj_fail_(w, LNV_ERR_INVALID_DATA, "there is no base class '%.80s' of '%.80s': it is not built in, not in this file and not in "
                    "one that was given before", base, name);
}

static LnvResult wj_read_list_(Wj_ *w, const LnvJsonValue *object, const char *key,
                               LnvResult (*read)(Wj_ *w, const LnvJsonValue *object))
{
    const LnvJsonValue *list = wj_enter_(w, object, key);
    uint32_t i;
    LnvResult r = LNV_OK;
    if (list == NULL) return LNV_OK;
    if (lnv_json_type(list) != LNV_JSON_ARRAY) return wj_fail_(w, LNV_ERR_INVALID_DATA, "'%s' is not a list", key);
    w->depth++;
    for (i = 0u; r == LNV_OK && i < lnv_json_count(list); ++i) {
        w->path[w->depth - 1u] = i;
        r = read(w, lnv_json_at(list, i));
    }
    if (r == LNV_OK) w->depth -= 2u;
    return r;
}

static LnvResult wj_read_widget_(Wj_ *w, const LnvJsonValue *object)
{
    static const char known[] = "name\0base\0abstract\0content\0focusable\0properties\0events\0"
                                "since\0stability\0category\0summary\0doc\0states\0semantics\0studio\0examples\0";
    const LnvlSchemaTable *t = &w->schema->table;
    const char *base = "Control";
    LnvlSchemaWidget row;
    uint32_t at;
    LnvResult r;
    memset(&row, 0, sizeof(row));
    r = wj_name_(w, object, &row.name);
    if (r == LNV_OK) r = wj_check_keys_(w, object, "a widget", known);
    if (r == LNV_OK) r = wj_check_name_(w, LNVL_NAME_WIDGET, row.name);
    if (r != LNV_OK) return r;
    at = wj_find_widget_(t, row.name);
    if (at < t->widget_count) {
        return wj_fail_(w, LNV_ERR_INVALID_DATA, "%s widget '%.80s'", at < lnvl_schema_first_app_widget(t) ? "there is a built-in"
                        : at < w->first_widget ? "a file that was given before has a" : "this file has two times the", row.name);
    }
    if (t->widget_count - lnvl_schema_first_app_widget(t) >= LNVL_SCHEMA_MAX_APP_WIDGETS) {
        return wj_fail_(w, LNV_ERR_LIMIT_EXCEEDED, "more than %u widgets", (unsigned)LNVL_SCHEMA_MAX_APP_WIDGETS);
    }
    r = wj_text_(w, object, "base", &base);
    if (r == LNV_OK) r = wj_choice_(w, object, "content", "none\0single\0multiple\0", &row.content_model);
    if (r == LNV_OK) r = wj_flag_(w, object, "abstract", &row.is_abstract);
    if (r == LNV_OK) r = wj_flag_(w, object, "focusable", &row.focusable);
    if (r != LNV_OK) return r;
    at = wj_find_widget_(t, base);
    if (at == t->widget_count) return wj_no_base_(w, row.name, base);
    row.base_idx = (int32_t)at;
    if (lnvl_app_schema_add_widget(w->schema, &row) != LNV_OK) return wj_no_memory_(w);
    r = wj_read_list_(w, object, "properties", wj_read_prop_);
    if (r == LNV_OK) r = wj_read_list_(w, object, "events", wj_read_event_);
    return r;
}

static LnvResult wj_read_root_(Wj_ *w, const LnvJsonValue *root)
{
    const LnvJsonValue *format = lnv_json_find(root, "format");
    int64_t number = 0;
    LnvResult r;
    if (lnv_json_type(root) == LNV_JSON_OBJECT && format == NULL && lnv_json_find(root, "widgets") == NULL) {
        return wj_read_widget_(w, root); /* like a file of metadata/widgets */
    }
    if (lnv_json_type(root) != LNV_JSON_OBJECT || format == NULL) {
        return wj_fail_(w, LNV_ERR_INVALID_DATA, "expected { \"format\": 1, \"widgets\": [ ... ] }, as lnv_layout_schema_write_json writes it");
    }
    if (lnv_json_get_i64(format, &number) != LNV_OK || number < 1) {
        (void)wj_enter_(w, root, "format");
        return wj_fail_(w, LNV_ERR_INVALID_DATA, "'format' is not 1");
    }
    if (number > 1) {
        (void)wj_enter_(w, root, "format");
        return wj_fail_(w, LNV_ERR_UNSUPPORTED, "'format' is %lld: a later version of Lunivect has written the file, this one knows 1",
                        (long long)number);
    }
    r = wj_check_keys_(w, root, "the file", "format\0widgets\0");
    if (r != LNV_OK) return r;
    w->widgets = lnv_json_find(root, "widgets");
    if (w->widgets == NULL) return wj_fail_(w, LNV_ERR_INVALID_DATA, "'widgets' is missing");
    if (lnv_json_count(w->widgets) > LNVL_SCHEMA_MAX_APP_WIDGETS) {
        return wj_fail_(w, LNV_ERR_LIMIT_EXCEEDED, "more than %u widgets", (unsigned)LNVL_SCHEMA_MAX_APP_WIDGETS);
    }
    return wj_read_list_(w, root, "widgets", wj_read_widget_);
}

/* The names of the widgets that other files have brought. */
static LnvResult wj_names_before_(Wj_ *w)
{
    const LnvlSchemaTable *t = &w->schema->table;
    uint32_t i, k;
    for (i = lnvl_schema_first_app_widget(t); i < t->widget_count; ++i) {
        for (k = 0u; k < t->widgets[i].own_prop_count; ++k) {
            const uint32_t row = t->widgets[i].own_prop_start + k;
            WjRow_ *seen = wj_names_at_(&w->props, t->props[row].name);
            if (seen == NULL) return LNV_ERR_OUT_OF_MEMORY;
            seen->row = row;
        }
        for (k = 0u; k < t->widgets[i].own_event_count; ++k) {
            const uint32_t row = t->widgets[i].own_event_start + k;
            WjRow_ *seen = wj_names_at_(&w->events, t->events[row].name);
            if (seen == NULL) return LNV_ERR_OUT_OF_MEMORY;
            seen->row = row;
        }
    }
    return LNV_OK;
}

LnvResult lnvl_widgets_add_json(LnvlAppSchema *io_schema, const char *file, const char *json, size_t len, char *out_error,
                                size_t error_cap)
{
    const LnvlAppSchemaMark mark = lnvl_app_schema_mark(io_schema);
    LnvJsonParseDesc desc = lnv_json_parse_desc_default();
    LnvJsonDoc *doc = NULL;
    LnvJsonError err;
    Wj_ w;
    LnvResult r;
    if (error_cap > 0u) out_error[0] = '\0';
    memset(&w, 0, sizeof(w));
    w.schema = io_schema;
    w.first_widget = io_schema->table.widget_count;
    w.file = file;
    w.text = json;
    w.len = len;
    w.out_error = out_error;
    w.error_cap = error_cap;
    desc.flags = LNV_JSON_REJECT_DUPLICATE_KEYS;
    desc.max_bytes = LNVL_WIDGETS_MAX_FILE_BYTES;
    desc.max_values = LNVL_WIDGETS_MAX_FILE_BYTES / 2u; /* no file of that length has more */
    r = lnv_json_parse(io_schema->alloc, json, len, &desc, &doc, &err);
    if (r == LNV_ERR_OUT_OF_MEMORY) return wj_no_memory_(&w);
    if (r != LNV_OK) {
        if (err.line > 0u) wj_say_(file, out_error, error_cap, ":%u:%u: %s", (unsigned)err.line, (unsigned)err.column, err.message);
        else wj_say_(file, out_error, error_cap, ": %s", err.message);
        return r;
    }
    wj_names_init_(&w.props, io_schema->alloc);
    wj_names_init_(&w.events, io_schema->alloc);
    r = wj_names_before_(&w);
    r = r == LNV_OK ? wj_read_root_(&w, lnv_json_root(doc)) : wj_no_memory_(&w);
    wj_names_free_(&w.props);
    wj_names_free_(&w.events);
    lnv_json_doc_destroy(doc);
    if (r != LNV_OK) lnvl_app_schema_rewind(io_schema, mark);
    return r;
}

LnvResult lnvl_widgets_add_file(LnvlAppSchema *io_schema, const char *path, char *out_error, size_t error_cap)
{
    const size_t cap = LNVL_WIDGETS_MAX_FILE_BYTES + 1u; /* one more, to see that there is more */
    LnvStrBuf text;
    char piece[4096];
    size_t got;
    LnvResult r = LNV_OK;
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        wj_say_(path, out_error, error_cap, ": cannot open the file");
        return LNV_ERR_IO;
    }
    lnv_strbuf_init(&text, io_schema->alloc);
    while (r == LNV_OK && text.len < cap && (got = fread(piece, 1u, sizeof(piece), f)) > 0u) {
        r = lnv_strbuf_append(&text, lnv_str_make(piece, got));
    }
    if (r != LNV_OK) {
        wj_say_(path, out_error, error_cap, ": out of memory");
    } else if (ferror(f) != 0) {
        wj_say_(path, out_error, error_cap, ": cannot read the file");
        r = LNV_ERR_IO;
    } else if (text.len >= cap) {
        wj_say_(path, out_error, error_cap, ": larger than %u MiB", (unsigned)(LNVL_WIDGETS_MAX_FILE_BYTES >> 20));
        r = LNV_ERR_LIMIT_EXCEEDED;
    }
    (void)fclose(f);
    if (r == LNV_OK) r = lnvl_widgets_add_json(io_schema, path, lnv_strbuf_cstr(&text), text.len, out_error, error_cap);
    lnv_strbuf_destroy(&text);
    return r;
}
