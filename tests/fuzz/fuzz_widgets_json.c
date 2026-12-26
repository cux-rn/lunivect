/*
 * libFuzzer target for the files of `layoutc --widgets` (RFC-0043 §9.4, T5-UI-12). The input is up to four files with a NUL
 * between them, read one after the other into one table. On every input:
 *   1. a file that is refused has an error text and leaves the table as it was;
 *   2. what is in the table is sound: a base class comes before, ranges are inside, no layout has trouble with a name;
 *   3. written, read again and written once more it is the same text and the same hash;
 *   4. a layout that uses each of the widgets is checked and compiled without a crash or a leak.
 * SPDX-License-Identifier: MIT
 */
#include "lnvl_binary.h"
#include "lnvl_schema.h"
#include "lnvl_sema.h"
#include "lnvl_syntax.h"
#include "lnvl_widgets_json.h"
#include "lunivect/core/alloc.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

#define WF_CHECK(cond) do { if (!(cond)) abort(); } while (0)

static void wf_sound(const LnvlSchemaTable *t)
{
    uint32_t i, k;
    for (i = lnvl_schema_first_app_widget(t); i < t->widget_count; ++i) {
        const LnvlSchemaWidget *w = &t->widgets[i];
        WF_CHECK(lnvl_name_problem(LNVL_NAME_WIDGET, w->name, strlen(w->name)) == NULL);
        WF_CHECK(w->base_idx >= 0 && (uint32_t)w->base_idx < i);
        WF_CHECK((uint32_t)w->own_prop_start + w->own_prop_count <= t->prop_count);
        WF_CHECK((uint32_t)w->own_event_start + w->own_event_count <= t->event_count);
        for (k = 0u; k < w->own_prop_count; ++k) {
            const LnvlSchemaProp *p = &t->props[w->own_prop_start + k];
            const LnvlNameKind kind = (p->flags & LNVL_PROP_FLAG_ATTACHED) != 0u ? LNVL_NAME_ATTACHED : LNVL_NAME_PROP;
            WF_CHECK(p->owner_widget_idx == i && lnvl_name_problem(kind, p->name, strlen(p->name)) == NULL);
            WF_CHECK((p->value_type == LNVL_VTYPE_ENUM || p->value_type == LNVL_VTYPE_FLAGS) == (p->enum_count > 0u));
        }
        for (k = 0u; k < w->own_event_count; ++k) {
            const LnvlSchemaEvent *e = &t->events[w->own_event_start + k];
            WF_CHECK(e->owner_widget_idx == i && e->routing <= 2u && lnvl_name_problem(LNVL_NAME_EVENT, e->name, strlen(e->name)) == NULL);
        }
    }
}

static void wf_round_trip(const LnvAllocator *al, const LnvlSchemaTable *t)
{
    char why[LNVL_WIDGETS_ERROR_BYTES];
    LnvlAppSchema again;
    LnvStrBuf a, b;
    lnv_strbuf_init(&a, al);
    lnv_strbuf_init(&b, al);
    WF_CHECK(lnvl_schema_write_json(t, &a) == LNV_OK);
    /* Escapes can make a text longer than the file it has been read from. */
    if (a.len <= LNVL_WIDGETS_MAX_FILE_BYTES) {
        WF_CHECK(lnvl_app_schema_init(&again, al, 0u, 0u, 0u) == LNV_OK);
        WF_CHECK(lnvl_widgets_add_json(&again, "again.json", a.data, a.len, why, sizeof(why)) == LNV_OK);
        WF_CHECK(lnvl_schema_write_json(&again.table, &b) == LNV_OK);
        WF_CHECK(a.len == b.len && memcmp(a.data, b.data, a.len) == 0);
        WF_CHECK(again.table.metadata_hash == t->metadata_hash);
        lnvl_app_schema_free(&again);
    }
    lnv_strbuf_destroy(&a);
    lnv_strbuf_destroy(&b);
}

/* Some values are right for some types; the others have to be found out. */
static void wf_layout(const LnvAllocator *al, const LnvlSchemaTable *t)
{
    static const char *const values[] = {"1", "0.5", "true", "\"a\"", "\"#336699\"", "{ 1, 2 }", "{ \"a\" }", "bind \"x\"", "nil", "res \"res://a.png\"", "\"1*, 20\""};
    const uint32_t first = lnvl_schema_first_app_widget(t);
    LnvlSemaOptions so;
    LnvlSemaDiagList *diags = NULL;
    LnvlSemaDoc *doc = NULL;
    LnvlCst *cst = NULL;
    LnvStrBuf text;
    uint32_t i, k, n = 0u;
    lnv_strbuf_init(&text, al);
    WF_CHECK(lnv_strbuf_append_cstr(&text, "--! lnvl 1\n{ Column;\n") == LNV_OK);
    for (i = first; i < t->widget_count && i < first + 16u; ++i) {
        const LnvlSchemaWidget *w = &t->widgets[i];
        WF_CHECK(lnv_strbuf_appendf(&text, "{ %s; width = 2; ", w->name) == LNV_OK);
        for (k = 0u; k < w->own_prop_count && k < 16u; ++k) {
            const char *v = values[n++ % LNV_ARRAY_COUNT(values)];
            WF_CHECK(lnv_strbuf_appendf(&text, "[\"%s\"] = %s; ", t->props[w->own_prop_start + k].name, v) == LNV_OK);
        }
        for (k = 0u; k < w->own_event_count && k < 4u; ++k) {
            WF_CHECK(lnv_strbuf_appendf(&text, "%s = \"h\"; ", t->events[w->own_event_start + k].name) == LNV_OK);
        }
        WF_CHECK(lnv_strbuf_append_cstr(&text, (i & 1u) != 0u ? "{ Text; }; };\n" : "};\n") == LNV_OK);
    }
    WF_CHECK(lnv_strbuf_append_cstr(&text, "}\n") == LNV_OK);
    memset(&so, 0, sizeof(so));
    so.schema = t;
    WF_CHECK(lnvl_parse(al, text.data, text.len, LNVL_PARSE_DEFAULT, &cst) == LNV_OK);
    if (lnvl_sema_analyze(al, cst, &so, &doc, &diags) == LNV_OK && doc != NULL) {
        uint8_t *bytes = NULL;
        size_t len = 0u;
        if (lnvl_binary_encode(doc, true, al, &bytes, &len) == LNV_OK) lnv_free(al, bytes, len, 1u);
    }
    lnvl_sema_diag_list_destroy(diags);
    lnvl_sema_doc_destroy(doc);
    lnvl_cst_destroy(cst);
    lnv_strbuf_destroy(&text);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    LnvTrackingAllocator trk;
    LnvAllocStats st;
    LnvlAppSchema s;
    size_t at = 0u;
    uint32_t file;
    if (size > 65536u || lnv_tracking_allocator_init(&trk, NULL) != LNV_OK) return 0;
    WF_CHECK(lnvl_app_schema_init(&s, &trk.iface, 0u, 0u, 0u) == LNV_OK);
    for (file = 0u; file < 4u && at <= size; ++file) {
        const uint8_t *end = at < size ? (const uint8_t *)memchr(data + at, 0, size - at) : NULL;
        const size_t len = end != NULL ? (size_t)(end - (data + at)) : size - at;
        const LnvlSchemaTable before = s.table;
        char why[LNVL_WIDGETS_ERROR_BYTES];
        /* A copy of its own, so that reading past the end is found. */
        char *text = (char *)malloc(len > 0u ? len : 1u);
        LnvResult r;
        WF_CHECK(text != NULL);
        if (len > 0u) memcpy(text, data + at, len);
        memset(why, 'x', sizeof(why));
        r = lnvl_widgets_add_json(&s, "f.json", text, len, why, sizeof(why));
        free(text);
        WF_CHECK(memchr(why, 0, sizeof(why)) != NULL && r != LNV_ERR_OUT_OF_MEMORY);
        WF_CHECK((r == LNV_OK) == (why[0] == '\0'));
        if (r != LNV_OK) {
            WF_CHECK(strncmp(why, "f.json:", 7u) == 0);
            WF_CHECK(before.widget_count == s.table.widget_count && before.prop_count == s.table.prop_count);
            WF_CHECK(before.event_count == s.table.event_count && before.metadata_hash == s.table.metadata_hash);
        }
        at += len + 1u;
    }
    wf_sound(&s.table);
    if (lnvl_schema_first_app_widget(&s.table) < s.table.widget_count) {
        wf_round_trip(&trk.iface, &s.table);
        wf_layout(&trk.iface, &s.table);
    }
    lnvl_app_schema_free(&s);
    lnv_tracking_allocator_stats(&trk, &st);
    WF_CHECK(st.live_bytes == 0u);
    lnv_tracking_allocator_destroy(&trk);
    return 0;
}
