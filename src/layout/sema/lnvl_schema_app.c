/*
 * Lunivect Layout Sema - the built-in schema table with the widgets of an application behind it (RFC-0043 §9.5).
 * SPDX-License-Identifier: MIT
 *
 * Depends ONLY on Lunivect::Core.
 */
#include "lnvl_schema.h"
#include "../syntax/lnvl_syntax.h"

#include <string.h>

/* ==== Names ================================================================================== */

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

static bool name_is_letter_(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static bool name_is_ident_(const char *s, size_t len)
{
    size_t i;
    if (len == 0u || !name_is_letter_(s[0])) return false;
    for (i = 1u; i < len; ++i) {
        if (!name_is_letter_(s[i]) && !(s[i] >= '0' && s[i] <= '9')) return false;
    }
    return true;
}

static bool name_is_event_(const char *s, size_t len)
{
    return len >= 3u && s[0] == 'o' && s[1] == 'n' && s[2] >= 'A' && s[2] <= 'Z';
}

/* `list`: names with a 0 behind each, and one more at the end. */
static bool name_is_in_(const char *s, size_t len, const char *list)
{
    for (; *list != '\0'; list += strlen(list) + 1u) {
        if (strlen(list) == len && memcmp(list, s, len) == 0) return true;
    }
    return false;
}

const char *lnvl_name_problem(LnvlNameKind kind, const char *name, size_t len)
{
    static const char letters[] = "it is not letters, digits and '_'";
    static const char taken[] = "it means something else in a layout";
    LnvlTokenKind word;
    if (kind == LNVL_NAME_ATTACHED) {
        const char *dot = len > 0u ? (const char *)memchr(name, '.', len) : NULL;
        const size_t cls = dot != NULL ? (size_t)(dot - name) : 0u;
        if (dot == NULL || !name_is_ident_(name, cls) || !name_is_ident_(dot + 1, len - cls - 1u)) {
            return "an attached property needs a name such as 'Grid.row'";
        }
        return NULL;
    }
    if (!name_is_ident_(name, len) || len > UINT32_MAX) return letters;
    if (kind == LNVL_NAME_EVENT) return name_is_event_(name, len) ? NULL : "an event begins with 'on' and a capital letter there";
    word = lnvl_word_kind(name, (uint32_t)len);
    if (word != LNVL_TOK_IDENT && (kind == LNVL_NAME_WIDGET || word != LNVL_TOK_INTRINSIC)) return "it is a word of the layout language";
    if (kind == LNVL_NAME_WIDGET) {
        return name_is_in_(name, len, "Repeat\0Slot\0Library\0Component\0StyleSheet\0Theme\0") ? taken : NULL;
    }
    if (name_is_event_(name, len)) return "a layout takes it for an event";
    return name_is_in_(name, len, "id\0class\0when\0style\0dataContext\0") ? taken : NULL;
}

/* ==== Hash =================================================================================== */

/* FNV-1a, as tools/metagen does it for the built-in table. */
static uint64_t app_hash_bytes_(uint64_t h, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    size_t i;
    for (i = 0u; i < len; ++i) h = (h ^ p[i]) * UINT64_C(0x100000001B3);
    return h;
}

/* With the 0 at the end, so that "ab", "c" is not "a", "bc". */
static uint64_t app_hash_str_(uint64_t h, const char *s)
{
    return app_hash_bytes_(h, s, strlen(s) + 1u);
}

static uint64_t app_hash_u64_(uint64_t h, uint64_t v)
{
    uint8_t b[8];
    uint32_t i;
    for (i = 0u; i < 8u; ++i) b[i] = (uint8_t)(v >> (8u * i));
    return app_hash_bytes_(h, b, sizeof(b));
}

static uint64_t app_hash_f64_(uint64_t h, double v)
{
    uint64_t bits;
    if (v == 0.0) v = 0.0; /* not -0 */
    memcpy(&bits, &v, sizeof(bits));
    return app_hash_u64_(h, bits);
}

/* ==== Table ================================================================================== */

static void app_point_(LnvlAppSchema *s)
{
    s->table.widgets = (const LnvlSchemaWidget *)s->widgets.data;
    s->table.widget_count = (uint32_t)s->widgets.count;
    s->table.props = (const LnvlSchemaProp *)s->props.data;
    s->table.prop_count = (uint32_t)s->props.count;
    s->table.events = (const LnvlSchemaEvent *)s->events.data;
    s->table.event_count = (uint32_t)s->events.count;
}

LnvResult lnvl_app_schema_init(LnvlAppSchema *s, const LnvAllocator *alloc, uint32_t more_widgets, uint32_t more_props,
                               uint32_t more_events)
{
    const LnvlSchemaTable *b = lnvl_builtin_schema();
    LnvResult r;
    memset(s, 0, sizeof(*s));
    s->table = *b;
    s->alloc = alloc;
    lnv_arena_init(&s->names, alloc, 2048u, 0u);
    lnv_vec_init(&s->widgets, alloc, sizeof(LnvlSchemaWidget), LNV_ALIGNOF(LnvlSchemaWidget));
    lnv_vec_init(&s->props, alloc, sizeof(LnvlSchemaProp), LNV_ALIGNOF(LnvlSchemaProp));
    lnv_vec_init(&s->events, alloc, sizeof(LnvlSchemaEvent), LNV_ALIGNOF(LnvlSchemaEvent));
    r = lnv_vec_reserve(&s->widgets, (size_t)b->widget_count + more_widgets);
    if (r == LNV_OK) r = lnv_vec_reserve(&s->props, (size_t)b->prop_count + more_props);
    if (r == LNV_OK) r = lnv_vec_reserve(&s->events, (size_t)b->event_count + more_events);
    if (r == LNV_OK) r = lnv_vec_push_n(&s->widgets, b->widgets, b->widget_count);
    if (r == LNV_OK) r = lnv_vec_push_n(&s->props, b->props, b->prop_count);
    if (r == LNV_OK) r = lnv_vec_push_n(&s->events, b->events, b->event_count);
    if (r != LNV_OK) {
        lnvl_app_schema_free(s);
        return r;
    }
    app_point_(s);
    return LNV_OK;
}

void lnvl_app_schema_free(LnvlAppSchema *s)
{
    lnv_vec_destroy(&s->widgets);
    lnv_vec_destroy(&s->props);
    lnv_vec_destroy(&s->events);
    lnv_arena_destroy(&s->names);
    memset(s, 0, sizeof(*s));
}

LnvResult lnvl_app_schema_add_widget(LnvlAppSchema *s, const LnvlSchemaWidget *w)
{
    LnvlSchemaWidget row = *w;
    uint64_t h = s->table.metadata_hash;
    if (s->widgets.count >= LNVL_SCHEMA_MAX_ROWS) return LNV_ERR_LIMIT_EXCEEDED;
    row.name = lnv_arena_strndup(&s->names, w->name, strlen(w->name));
    if (row.name == NULL) return LNV_ERR_OUT_OF_MEMORY;
    row.id = 0u;
    row.own_prop_start = (uint16_t)s->props.count;
    row.own_prop_count = 0u;
    row.own_event_start = (uint16_t)s->events.count;
    row.own_event_count = 0u;
    row.state_start = 0u;
    row.state_count = 0u;
    if (lnv_vec_push(&s->widgets, &row) != LNV_OK) return LNV_ERR_OUT_OF_MEMORY;
    app_point_(s);
    h = app_hash_str_(app_hash_str_(h, "W"), row.name);
    h = app_hash_str_(h, s->table.widgets[row.base_idx].name);
    s->table.metadata_hash =
        app_hash_u64_(h, row.content_model | (row.is_abstract ? 0x100u : 0u) | (row.focusable ? 0x200u : 0u));
    return LNV_OK;
}

LnvResult lnvl_app_schema_add_prop(LnvlAppSchema *s, const LnvlSchemaProp *p)
{
    LnvlSchemaProp row = *p;
    LnvlSchemaWidget *owner = LNV_VEC_AT(&s->widgets, LnvlSchemaWidget, s->widgets.count - 1u);
    uint64_t h = s->table.metadata_hash;
    uint32_t i;
    if (s->props.count >= LNVL_SCHEMA_MAX_ROWS) return LNV_ERR_LIMIT_EXCEEDED;
    row.id = 0u;
    row.owner_widget_idx = (uint16_t)(s->widgets.count - 1u);
    row.flags = (uint8_t)(p->flags & ~LNVL_PROP_FLAG_C_ONLY);
    if (p->value_type == LNVL_VTYPE_NODE) row.flags |= LNVL_PROP_FLAG_C_ONLY;
    if (!row.has_min) row.min_val = 0.0;
    if (!row.has_max) row.max_val = 0.0;
    row.name = lnv_arena_strndup(&s->names, p->name, strlen(p->name));
    if (row.name == NULL) return LNV_ERR_OUT_OF_MEMORY;
    h = app_hash_str_(app_hash_str_(h, "P"), row.name);
    h = app_hash_u64_(h, row.value_type | ((uint64_t)row.flags << 8) | (row.has_min ? 0x10000u : 0u) | (row.has_max ? 0x20000u : 0u) |
                             ((uint64_t)row.enum_count << 32));
    h = app_hash_f64_(app_hash_f64_(h, row.min_val), row.max_val);
    row.enum_names = NULL;
    if (row.enum_count > 0u) {
        const char **names = (const char **)lnv_arena_alloc(&s->names, (size_t)row.enum_count * sizeof(char *), LNV_ALIGNOF(char *));
        if (names == NULL) return LNV_ERR_OUT_OF_MEMORY;
        for (i = 0u; i < row.enum_count; ++i) {
            names[i] = lnv_arena_strndup(&s->names, p->enum_names[i], strlen(p->enum_names[i]));
            if (names[i] == NULL) return LNV_ERR_OUT_OF_MEMORY;
            h = app_hash_str_(h, names[i]);
        }
        row.enum_names = names;
    }
    if (lnv_vec_push(&s->props, &row) != LNV_OK) return LNV_ERR_OUT_OF_MEMORY;
    owner->own_prop_count++;
    s->table.metadata_hash = h;
    app_point_(s);
    return LNV_OK;
}

LnvResult lnvl_app_schema_add_event(LnvlAppSchema *s, const LnvlSchemaEvent *e)
{
    LnvlSchemaEvent row = *e;
    LnvlSchemaWidget *owner = LNV_VEC_AT(&s->widgets, LnvlSchemaWidget, s->widgets.count - 1u);
    if (s->events.count >= LNVL_SCHEMA_MAX_ROWS) return LNV_ERR_LIMIT_EXCEEDED;
    row.id = 0u;
    row.owner_widget_idx = (uint16_t)(s->widgets.count - 1u);
    row.name = lnv_arena_strndup(&s->names, e->name, strlen(e->name));
    if (row.name == NULL || lnv_vec_push(&s->events, &row) != LNV_OK) return LNV_ERR_OUT_OF_MEMORY;
    owner->own_event_count++;
    s->table.metadata_hash = app_hash_u64_(app_hash_str_(app_hash_str_(s->table.metadata_hash, "E"), row.name), row.routing);
    app_point_(s);
    return LNV_OK;
}

LnvlAppSchemaMark lnvl_app_schema_mark(const LnvlAppSchema *s)
{
    LnvlAppSchemaMark m;
    m.names = lnv_arena_mark(&s->names);
    m.widgets = (uint32_t)s->widgets.count;
    m.props = (uint32_t)s->props.count;
    m.events = (uint32_t)s->events.count;
    m.hash = s->table.metadata_hash;
    return m;
}

void lnvl_app_schema_rewind(LnvlAppSchema *s, LnvlAppSchemaMark mark)
{
    /* Fewer rows than before: this cannot fail. */
    (void)lnv_vec_resize(&s->widgets, mark.widgets);
    (void)lnv_vec_resize(&s->props, mark.props);
    (void)lnv_vec_resize(&s->events, mark.events);
    lnv_arena_rewind(&s->names, mark.names);
    s->table.metadata_hash = mark.hash;
    app_point_(s);
}

/* ==== Looking things up ====================================================================== */

uint32_t lnvl_schema_first_app_widget(const LnvlSchemaTable *sc)
{
    const uint32_t n = lnvl_builtin_schema()->widget_count;
    return n < sc->widget_count ? n : sc->widget_count;
}

const LnvlSchemaProp *lnvl_schema_find_prop_any(const LnvlSchemaTable *sc, const char *name, size_t len)
{
    const uint32_t builtin = lnvl_builtin_schema()->prop_count;
    const uint32_t first = builtin < sc->prop_count ? builtin : 0u;
    uint32_t i;
    for (i = 0u; i < sc->prop_count; ++i) {
        /* First the rows behind the built-in ones, then these. */
        const LnvlSchemaProp *p = &sc->props[i < sc->prop_count - first ? first + i : i - (sc->prop_count - first)];
        if (strlen(p->name) == len && memcmp(p->name, name, len) == 0) return p;
    }
    return NULL;
}
