/*
 * The files of `layoutc --widgets` (RFC-0043 §9.4): what is read, what is refused and what is said about it, and the table that
 * comes out of it.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lnvl_sema.h"
#include "lnvl_syntax.h"
#include "lnvl_widgets_json.h"
#include "lunivect/core/alloc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct WjT_ {
    LnvTrackingAllocator ta;
    LnvlAppSchema s;
    char why[LNVL_WIDGETS_ERROR_BYTES];
} WjT_;

static void wt_open(WjT_ *t)
{
    memset(t, 0, sizeof(*t));
    lnv_tracking_allocator_init(&t->ta, NULL);
    LNV_CHECK_OK(lnvl_app_schema_init(&t->s, &t->ta.iface, 0u, 0u, 0u));
}

static void wt_close(WjT_ *t)
{
    LnvAllocStats st;
    lnvl_app_schema_free(&t->s);
    lnv_tracking_allocator_stats(&t->ta, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&t->ta);
}

static LnvResult wt_add(WjT_ *t, const char *file, const char *json)
{
    return lnvl_widgets_add_json(&t->s, file, json, strlen(json), t->why, sizeof(t->why));
}

static void wt_good(WjT_ *t, const char *file, const char *json)
{
    LnvResult r = wt_add(t, file, json);
    if (r != LNV_OK) printf("%s\n", t->why);
    LNV_CHECK_OK(r);
    LNV_CHECK(t->why[0] == '\0');
}

/* As text, and with the hash, so that two tables can be compared. */
static char *wt_dump(const LnvlSchemaTable *s)
{
    LnvStrBuf b;
    lnv_strbuf_init(&b, NULL);
    LNV_CHECK_OK(lnvl_schema_write_json(s, &b));
    LNV_CHECK_OK(lnv_strbuf_appendf(&b, "%016llx %u %u %u", (unsigned long long)s->metadata_hash, (unsigned)s->widget_count,
                                    (unsigned)s->prop_count, (unsigned)s->event_count));
    return b.data; /* of the default allocator, freed with it below */
}

static void wt_dump_free(char *s)
{
    /* The size does not matter to the default allocator. */
    lnv_free(lnv_default_allocator(), s, strlen(s) + 1u, 1u);
}

/* Diagnostics of `text`, as "CODE message\n". */
static void wt_check(const LnvlSchemaTable *s, const char *text, char *out, size_t cap)
{
    const LnvAllocator *al = lnv_default_allocator();
    LnvlSemaOptions so;
    LnvlSemaDiagList *diags = NULL;
    LnvlSemaDoc *doc = NULL;
    LnvlCst *cst = NULL;
    uint32_t i;
    size_t at = 0u;
    memset(&so, 0, sizeof(so));
    so.schema = s;
    out[0] = '\0';
    LNV_CHECK_OK(lnvl_parse(al, text, strlen(text), LNVL_PARSE_DEFAULT, &cst));
    (void)lnvl_sema_analyze(al, cst, &so, &doc, &diags);
    for (i = 0u; diags != NULL && i < diags->count && at < cap; ++i) {
        const LnvlSemaDiag *d = &diags->items[i];
        const bool fix = strncmp(d->hint, "did you", 7u) == 0;
        const int n = snprintf(out + at, cap - at, "%s %s%s%s%s\n", d->code, d->message, fix ? " (" : "", fix ? d->hint : "", fix ? ")" : "");
        if (n > 0) at += (size_t)n;
    }
    lnvl_sema_diag_list_destroy(diags);
    lnvl_sema_doc_destroy(doc);
    lnvl_cst_destroy(cst);
}

#define WT_FILE(widgets) "{ \"format\": 1,\n \"widgets\": [\n" widgets "\n] }"

/* ==== What is wrong, and where =============================================================== */

static void test_wj_errors(void)
{
    static const struct {
        const char *json, *want;
        LnvResult result;
    } cases[] = {
        /* no JSON */
        {"", "w.json:1:1: ", LNV_ERR_PARSE},
        {"{ \"format\": 1,\n \"widgets\": [ }", "w.json:2:15: expected a value", LNV_ERR_PARSE},
        {"{ \"format\": 1, \"widgets\": [], \"format\": 1 }", "w.json:1:", LNV_ERR_INVALID_DATA},
        /* the file */
        {"[]", "w.json:1: expected { \"format\": 1, \"widgets\": [ ... ] }, as lnv_layout_schema_write_json writes it", LNV_ERR_INVALID_DATA},
        {"{ \"widgets\": [] }", "w.json:1: expected { \"format\": 1, ", LNV_ERR_INVALID_DATA},
        {"{ \"widgets\": [],\n \"format\": \"1\" }", "w.json:2: 'format' is not 1", LNV_ERR_INVALID_DATA},
        {"{ \"format\": 0, \"widgets\": [] }", "w.json:1: 'format' is not 1", LNV_ERR_INVALID_DATA},
        {"{ \"colors\": [],\n \"format\": 2, \"widgets\": {} }",
         "w.json:2: 'format' is 2: a later version of Lunivect has written the file, this one knows 1", LNV_ERR_UNSUPPORTED},
        {"{ \"format\": 1 }", "w.json:1: 'widgets' is missing", LNV_ERR_INVALID_DATA},
        {"{ \"format\": 1,\n \"widgets\": {} }", "w.json:2: 'widgets' is not a list", LNV_ERR_INVALID_DATA},
        {"{ \"format\": 1,\n\n \"widget\": [],\n \"widgets\": [] }", "w.json:3: the file has no 'widget'", LNV_ERR_INVALID_DATA},
        /* a widget */
        {WT_FILE("3"), "w.json:3: expected { \"name\": ... }", LNV_ERR_INVALID_DATA},
        {WT_FILE("{}"), "w.json:3: 'name' is missing", LNV_ERR_INVALID_DATA},
        {"{}", "w.json:1: 'name' is missing", LNV_ERR_INVALID_DATA},
        {WT_FILE("{ \"name\": 5 }"), "w.json:3: 'name' is not a text", LNV_ERR_INVALID_DATA},
        {WT_FILE("{ \"name\": \"A\\u0000\" }"), "w.json:3: 'name' is not a text", LNV_ERR_INVALID_DATA},
        {WT_FILE("{ \"name\": \"A\", \"content\": \"none\",\n \"propertys\": [] }"), "w.json:4: a widget has no 'propertys'", LNV_ERR_INVALID_DATA},
        {WT_FILE("{ \"name\": \"A b\" }"), "w.json:3: no layout can use the name 'A b': it is not letters, digits and '_'", LNV_ERR_INVALID_DATA},
        {WT_FILE("{ \"name\": \"2x\" }"), "w.json:3: no layout can use the name '2x': it is not letters, digits and '_'", LNV_ERR_INVALID_DATA},
        {WT_FILE("{ \"name\": \"\" }"), "w.json:3: no layout can use the name '': it is not letters, digits and '_'", LNV_ERR_INVALID_DATA},
        {WT_FILE("{ \"name\": \"Slot\" }"), "w.json:3: no layout can use the name 'Slot': it means something else in a layout", LNV_ERR_INVALID_DATA},
        {WT_FILE("{ \"name\": \"end\" }"), "w.json:3: no layout can use the name 'end': it is a word of the layout language", LNV_ERR_INVALID_DATA},
        {WT_FILE("{ \"name\": \"A\" }"), "w.json:3: 'content' is missing", LNV_ERR_INVALID_DATA},
        {WT_FILE("{ \"name\": \"A\",\n\n\"content\": \"many\" }"), "w.json:5: 'content' is \"many\", which is none of its values", LNV_ERR_INVALID_DATA},
        {WT_FILE("{ \"name\": \"A\", \"content\": 1 }"), "w.json:3: 'content' is \"\", which is none of its values", LNV_ERR_INVALID_DATA},
        {WT_FILE("{ \"name\": \"A\", \"content\": \"none\", \"base\": null }"), "w.json:3: 'base' is not a text", LNV_ERR_INVALID_DATA},
        {WT_FILE("{ \"name\": \"A\", \"content\": \"none\", \"focusable\": 1 }"), "w.json:3: 'focusable' is neither true nor false", LNV_ERR_INVALID_DATA},
        {WT_FILE("{ \"name\": \"A\", \"content\": \"none\",\n \"events\": 4 }"), "w.json:4: 'events' is not a list", LNV_ERR_INVALID_DATA},
        /* the same name */
        {WT_FILE("{ \"name\": \"Button\", \"content\": \"none\" }"), "w.json:3: there is a built-in widget 'Button'", LNV_ERR_INVALID_DATA},
        {WT_FILE("{ \"name\": \"A\", \"content\": \"none\" },\n{ \"name\": \"A\", \"content\": \"none\" }"),
         "w.json:4: this file has two times the widget 'A'", LNV_ERR_INVALID_DATA},
        {WT_FILE("{ \"name\": \"Before\", \"content\": \"none\" }"), "w.json:3: a file that was given before has a widget 'Before'", LNV_ERR_INVALID_DATA},
        /* the base class */
        {WT_FILE("{ \"name\": \"A\", \"content\": \"none\", \"base\": \"Buton\" }"),
         "w.json:3: there is no base class 'Buton' of 'A': it is not built in, not in this file and not in one that was given before",
         LNV_ERR_INVALID_DATA},
        {"{ \"name\": \"A\", \"content\": \"none\", \"base\": \"B\" }", "w.json:1: there is no base class 'B' of 'A'", LNV_ERR_INVALID_DATA},
        {WT_FILE("{ \"name\": \"A\", \"content\": \"none\", \"base\": \"B\" },\n{ \"name\": \"B\", \"content\": \"none\" }"),
         "w.json:3: base class 'B' of 'A' comes later: put it before", LNV_ERR_INVALID_DATA},
        {WT_FILE("{ \"name\": \"A\", \"content\": \"none\", \"base\": \"A\" }"), "w.json:3: the base classes of 'A' go in a circle", LNV_ERR_INVALID_DATA},
        {WT_FILE("{ \"name\": \"X\", \"content\": \"none\" },\n{ \"name\": \"A\", \"content\": \"none\", \"base\": \"B\" },\n"
                 "{ \"name\": \"B\", \"content\": \"none\", \"base\": \"C\" },\n{ \"name\": \"C\", \"content\": \"none\", \"base\": \"A\" }"),
         "w.json:4: the base classes of 'A' go in a circle", LNV_ERR_INVALID_DATA},
        {WT_FILE("{ \"name\": \"A\", \"content\": \"none\", \"base\": \"B\" },\n"
                 "{ \"name\": \"B\", \"content\": \"none\", \"base\": \"C\" },\n{ \"name\": \"C\", \"content\": \"none\", \"base\": \"B\" }"),
         "w.json:3: the base classes of 'A' go in a circle", LNV_ERR_INVALID_DATA},
        /* a property; the widget has the lines 3 and 4 */
#define WT_PROP(p) WT_FILE("{ \"name\": \"A\", \"content\": \"none\",\n  \"properties\": [ { \"name\": \"p\", \"type\": \"Bool\" },\n" p " ] }")
        {WT_PROP("[]"), "w.json:5: expected { \"name\": ... }", LNV_ERR_INVALID_DATA},
        {WT_PROP("{ \"name\": \"q\" }"), "w.json:5: 'type' of property 'q' is missing", LNV_ERR_INVALID_DATA},
        {WT_PROP("{ \"name\": \"q\", \"type\": \"int32\" }"), "w.json:5: property 'q' has the type 'int32', which there is not", LNV_ERR_INVALID_DATA},
        {WT_PROP("{ \"name\": \"q\", \"type\": \"Int32\",\n \"minimum\": 1 }"), "w.json:6: a property has no 'minimum'", LNV_ERR_INVALID_DATA},
        {WT_PROP("{ \"name\": \"q\", \"type\": \"Int32\", \"min\": \"1\" }"), "w.json:5: 'min' is not a number", LNV_ERR_INVALID_DATA},
        {WT_PROP("{ \"name\": \"q\", \"type\": \"Int32\", \"min\": 1,\n \"max\": 5, \"attached\": false,\n \"bindable\": 1 }"),
         "w.json:7: 'bindable' is neither true nor false", LNV_ERR_INVALID_DATA},
        {WT_PROP("{ \"name\": \"q\", \"type\": \"Int32\", \"bindable\": 1 }"), "w.json:5: 'bindable' is neither true nor false", LNV_ERR_INVALID_DATA},
        {WT_PROP("{ \"name\": \"p\", \"type\": \"Bool\" }"), "w.json:5: property 'p' is there twice in 'A'", LNV_ERR_INVALID_DATA},
        {WT_PROP("{ \"name\": \"id\", \"type\": \"Bool\" }"), "w.json:5: no layout can use the name 'id': it means something else in a layout",
         LNV_ERR_INVALID_DATA},
        {WT_PROP("{ \"name\": \"onX\", \"type\": \"Bool\" }"), "w.json:5: no layout can use the name 'onX': a layout takes it for an event",
         LNV_ERR_INVALID_DATA},
        {WT_PROP("{ \"name\": \"a.b.c\", \"type\": \"Bool\", \"attached\": true }"),
         "w.json:5: no layout can use the name 'a.b.c': an attached property needs a name such as 'Grid.row'", LNV_ERR_INVALID_DATA},
        {WT_PROP("{ \"name\": \"a.\", \"type\": \"Bool\", \"attached\": true }"),
         "w.json:5: no layout can use the name 'a.': an attached property needs a name such as 'Grid.row'", LNV_ERR_INVALID_DATA},
        {WT_PROP("{ \"name\": \".b\", \"type\": \"Bool\", \"attached\": true }"),
         "w.json:5: no layout can use the name '.b': an attached property needs a name such as 'Grid.row'", LNV_ERR_INVALID_DATA},
        {WT_PROP("{ \"name\": \"q\", \"type\": \"Enum\" }"), "w.json:5: property 'q' needs 'values'", LNV_ERR_INVALID_DATA},
        {WT_PROP("{ \"name\": \"q\", \"type\": \"CommandRef\",\n \"values\": [ \"a\" ] }"),
         "w.json:6: property 'q' has the type 'CommandRef', which has no 'values'", LNV_ERR_INVALID_DATA},
        {WT_PROP("{ \"name\": \"q\", \"type\": \"Int32\", \"min\": 2, \"max\": 1 }"), "w.json:5: 'min' of property 'q' is more than its 'max'",
         LNV_ERR_INVALID_DATA},
        {WT_PROP("{ \"name\": \"q\", \"type\": \"Enum\", \"values\": [] }"), "w.json:5: 'values' of 'q' is not a list of 1 to 1024 texts",
         LNV_ERR_INVALID_DATA},
        {WT_PROP("{ \"name\": \"q\", \"type\": \"Flags\", \"values\": [ \"a\",\n\"b\",\n 3 ] }"), "w.json:7: one of the 'values' of 'q' is not a text",
         LNV_ERR_INVALID_DATA},
        {WT_PROP("{ \"name\": \"seen\", \"type\": \"Enum\", \"values\": [ \"b\", \"a\" ] }"),
         "w.json:5: property 'seen' has another type or other values than that of 'Before': a UI cannot have both", LNV_ERR_INVALID_DATA},
        {WT_PROP("{ \"name\": \"seen\", \"type\": \"Enum\", \"values\": [ \"a\" ] }"),
         "w.json:5: property 'seen' has another type or other values than that of 'Before': a UI cannot have both", LNV_ERR_INVALID_DATA},
        {WT_FILE("{ \"name\": \"A\", \"content\": \"none\", \"properties\": [ { \"name\": \"q\", \"type\": \"Bool\" }, { \"name\": \"p\", \"type\": \"Int32\" } ] },\n"
                 "{ \"name\": \"B\", \"content\": \"none\", \"properties\": [ { \"name\": \"q\", \"type\": \"Bool\" }, { \"name\": \"p\", \"type\": \"Float\" } ] }"),
         "w.json:4: property 'p' has another type or other values than that of 'A': a UI cannot have both", LNV_ERR_INVALID_DATA},
        {WT_FILE("{ \"name\": \"A\", \"content\": \"none\", \"properties\": [ { \"name\": \"p\", \"type\": \"Int32\", \"inherits\": true } ] },\n"
                 "{ \"name\": \"B\", \"content\": \"none\", \"properties\": [ { \"name\": \"p\", \"type\": \"Int32\" } ] }"),
         "w.json:4: property 'p' differs in 'inherits' or 'attached' from that of 'A': a UI cannot have both", LNV_ERR_INVALID_DATA},
        {WT_FILE("{ \"name\": \"A\", \"content\": \"none\", \"properties\": [ { \"name\": \"p\", \"type\": \"Int32\" } ] },\n"
                 "{ \"name\": \"B\", \"content\": \"none\", \"properties\": [ { \"name\": \"p\", \"type\": \"Int32\", \"inherits\": true } ] }"),
         "w.json:4: property 'p' differs in 'inherits' or 'attached' from that of 'A': a UI cannot have both", LNV_ERR_INVALID_DATA},
        {WT_FILE("{ \"name\": \"A\", \"content\": \"none\", \"properties\": [ { \"name\": \"A.x\", \"type\": \"Int32\", \"attached\": true, \"inherits\": true } ] },\n"
                 "{ \"name\": \"B\", \"content\": \"none\", \"properties\": [ { \"name\": \"A.x\", \"type\": \"Int32\", \"attached\": true } ] }"),
         "w.json:4: property 'A.x' differs in 'inherits' or 'attached' from that of 'A': a UI cannot have both", LNV_ERR_INVALID_DATA},
        {WT_PROP("{ \"name\": \"also\", \"type\": \"Int32\", \"inherits\": true }"),
         "w.json:5: property 'also' differs in 'inherits' or 'attached' from that of 'Before': a UI cannot have both", LNV_ERR_INVALID_DATA},
        {WT_FILE("{ \"name\": \"A\", \"content\": \"none\", \"events\": [ { \"name\": \"onP\", \"routing\": \"direct\" }, { \"name\": \"onQ\", \"routing\": \"bubble\" } ] },\n"
                 "{ \"name\": \"B\", \"content\": \"none\", \"events\": [ { \"name\": \"onP\", \"routing\": \"direct\" },\n{ \"name\": \"onQ\", \"routing\": \"direct\" } ] }"),
         "w.json:5: event 'onQ' has another routing than that of 'A': a UI cannot have both", LNV_ERR_INVALID_DATA},
        {WT_PROP("{ \"name\": \"seen\", \"type\": \"Bool\" }"),
         "w.json:5: property 'seen' has another type or other values than that of 'Before': a UI cannot have both", LNV_ERR_INVALID_DATA},
        /* Control characters of the file do not get into the text: LF, ESC, DEL and the ones that take two bytes. */
        {WT_FILE("{ \"name\": \"A\\n\\u001b[31m\", \"content\": \"none\" }"), "w.json:3: no layout can use the name 'A??[31m': it is not", LNV_ERR_INVALID_DATA},
        {WT_FILE("{ \"name\": \"A\", \"content\": \"none\", \"base\": \"\\u0085\\u007f\\u009b\\u00a0\\u00e9\\u0001\\r\\n\" }"),
         "w.json:3: there is no base class '???\xC2\xA0\xC3\xA9??\?' of 'A'", LNV_ERR_INVALID_DATA},
        {WT_FILE("{ \"name\": \"A\", \"content\": \"a\\nb\" }"), "w.json:3: 'content' is \"a?b\", which", LNV_ERR_INVALID_DATA},
        {WT_FILE("{ \"name\": \"A\", \"content\": \"none\", \"\\n\": 1 }"), "w.json:3: a widget has no '?'", LNV_ERR_INVALID_DATA},
        /* an event */
#define WT_EVENT(e) WT_FILE("{ \"name\": \"A\", \"content\": \"none\", \"events\": [ { \"name\": \"onA\", \"routing\": \"direct\" },\n" e " ] }")
        {WT_EVENT("{ \"name\": \"onB\" }"), "w.json:4: 'routing' is missing", LNV_ERR_INVALID_DATA},
        {WT_EVENT("{ \"name\": \"onB\", \"routing\": \"tunnel\" }"), "w.json:4: 'routing' is \"tunnel\", which is none of its values",
         LNV_ERR_INVALID_DATA},
        {WT_EVENT("{ \"name\": \"click\", \"routing\": \"direct\" }"),
         "w.json:4: no layout can use the name 'click': an event begins with 'on' and a capital letter there", LNV_ERR_INVALID_DATA},
        {WT_EVENT("{ \"name\": \"onA\", \"routing\": \"direct\" }"), "w.json:4: event 'onA' is there twice in 'A'", LNV_ERR_INVALID_DATA},
        {WT_EVENT("{ \"name\": \"onSeen\", \"routing\": \"direct\" }"),
         "w.json:4: event 'onSeen' has another routing than that of 'Before': a UI cannot have both", LNV_ERR_INVALID_DATA},
        {WT_EVENT("{ \"name\": \"onAlso\", \"routing\": \"bubble\" }"),
         "w.json:4: event 'onAlso' has another routing than that of 'Before': a UI cannot have both", LNV_ERR_INVALID_DATA},
        {WT_PROP("{ \"name\": \"also\", \"type\": \"Float\" }"),
         "w.json:5: property 'also' has another type or other values than that of 'Before': a UI cannot have both", LNV_ERR_INVALID_DATA},
        {WT_EVENT("{ \"name\": \"onB\", \"routing\": \"direct\", \"arg\": null }"), "w.json:4: an event has no 'arg'", LNV_ERR_INVALID_DATA},
    };
    WjT_ t;
    char *before, *after;
    size_t i;
    wt_open(&t);
    wt_good(&t, "before.json",
            WT_FILE("{ \"name\": \"Before\", \"content\": \"none\", \"properties\": [ { \"name\": \"seen\", \"type\": \"Enum\", \"values\": [ \"a\", "
                    "\"b\" ] }, { \"name\": \"also\", \"type\": \"Int32\" } ], \"events\": [ { \"name\": \"onSeen\", \"routing\": \"bubble\" }, { \"name\": \"onAlso\", "
                    "\"routing\": \"direct\" } ] }"));
    before = wt_dump(&t.s.table);
    for (i = 0u; i < LNV_ARRAY_COUNT(cases); ++i) {
        const LnvResult r = wt_add(&t, "w.json", cases[i].json);
        if (r != cases[i].result || strncmp(t.why, cases[i].want, strlen(cases[i].want)) != 0) {
            printf("%s\n  %d %s\n  instead of\n  %d %s\n", cases[i].json, (int)r, t.why, (int)cases[i].result, cases[i].want);
            LNV_CHECK(false);
        }
        after = wt_dump(&t.s.table);
        LNV_CHECK(strcmp(before, after) == 0); /* nothing of the file is left */
        wt_dump_free(after);
    }
    wt_dump_free(before);
    /* What they had is not kept either. */
    {
        LnvAllocStats st;
        uint64_t held = 0u;
        for (i = 0u; i < 40u * LNV_ARRAY_COUNT(cases); ++i) {
            (void)wt_add(&t, "w.json", cases[i % LNV_ARRAY_COUNT(cases)].json);
            if (i + 1u == LNV_ARRAY_COUNT(cases)) {
                lnv_tracking_allocator_stats(&t.ta, &st);
                held = st.live_bytes;
            }
        }
        lnv_tracking_allocator_stats(&t.ta, &st);
        LNV_CHECK_EQ_U64(st.live_bytes, held);
    }
    /* Nor do those of the name of the file, with whatever is wrong. */
    LNV_CHECK_EQ_INT(wt_add(&t, "a\nb", "{"), LNV_ERR_PARSE);
    LNV_CHECK(strncmp(t.why, "a?b:1:2: ", 9u) == 0);
    LNV_CHECK_EQ_INT(wt_add(&t, "a\nb", "{}"), LNV_ERR_INVALID_DATA);
    LNV_CHECK(strcmp(t.why, "a?b:1: 'name' is missing") == 0);
    LNV_CHECK_EQ_INT(lnvl_widgets_add_file(&t.s, "no\nsuch/file\x1b", t.why, sizeof(t.why)), LNV_ERR_IO);
    LNV_CHECK(strcmp(t.why, "no?such/file?: cannot open the file") == 0);
    LNV_CHECK_EQ_INT(wt_add(&t, "\xC2\x9B", "{}"), LNV_ERR_INVALID_DATA); /* a Chinese letter in the encoding that Windows gives a path in */
    LNV_CHECK(strcmp(t.why, "\xC2\x9B:1: 'name' is missing") == 0);
    lnv_tracking_allocator_fail_after(&t.ta, 0);
    LNV_CHECK_EQ_INT(wt_add(&t, "a\nb", "{}"), LNV_ERR_OUT_OF_MEMORY);
    lnv_tracking_allocator_fail_after(&t.ta, -1);
    LNV_CHECK(strcmp(t.why, "a?b: out of memory") == 0);
    /* With a byte order mark and with CR LF the lines are the same. */
    LNV_CHECK_EQ_INT(wt_add(&t, "w.json", "\xEF\xBB\xBF{\r\n\"format\": 1,\r\n\"widgets\": [ { \"na\\\"me\": [ { }, \"]\" ] } ] }"), LNV_ERR_INVALID_DATA);
    LNV_CHECK(strcmp(t.why, "w.json:3: 'name' is missing") == 0);
    LNV_CHECK_EQ_INT(wt_add(&t, "w.json", "{ \"name\": \"A\", \"doc\": \"}\\\\\",\n \"examples\": [ [ { \"x\": -1.5e3 } ], null ],\r\n \"x\": 1 }"),
                     LNV_ERR_INVALID_DATA);
    LNV_CHECK(strcmp(t.why, "w.json:3: a widget has no 'x'") == 0);
    LNV_CHECK_EQ_INT(wt_add(&t, "w.json", "{ \"name\": \"A\", \"doc\": \"a\\\"} , \\\\\",\n \"y\": [ \"\\\"\", 1 ],\n\n \"x\": 1 }"), LNV_ERR_INVALID_DATA);
    LNV_CHECK(strcmp(t.why, "w.json:2: a widget has no 'y'") == 0);
    LNV_CHECK_EQ_INT(wt_add(&t, "w.json", "{ \"name\": \"A\", \"doc\": \"a\\\"} , \\\\\",\n \"since\": [ \"\\\"\", 1 ],\n\n \"x\": 1 }"), LNV_ERR_INVALID_DATA);
    LNV_CHECK(strcmp(t.why, "w.json:4: a widget has no 'x'") == 0);
    LNV_CHECK_EQ_INT(wt_add(&t, "w.json", "\n \n{ \"name\": \"A\",\n \"x\": 1 }"), LNV_ERR_INVALID_DATA);
    LNV_CHECK(strcmp(t.why, "w.json:4: a widget has no 'x'") == 0);
    wt_close(&t);
}

/* ==== What is read =========================================================================== */

/* Without any widgets it is the built-in table, with the tokens and the states. */
static void test_wj_empty(void)
{
    const LnvlSchemaTable *b = lnvl_builtin_schema();
    static const char wildcard[] = "--! lnvl 1\n{ StyleSheet; rules = { [\".x\"] = { opacity = 0.5; background = theme \"color.accent\"; orientation = \"vertical\"; }; }; }\n";
    static const char none[] = "--! lnvl 1\n{ StyleSheet; rules = { [\".x\"] = { opacitty = 0.5; }; }; }\n";
    WjT_ t;
    char out[512], same[512];
    wt_open(&t);
    wt_good(&t, "e", "{ \"format\": 1, \"widgets\": [] }");
    LNV_CHECK_EQ_U64(t.s.table.metadata_hash, b->metadata_hash);
    LNV_CHECK(t.s.table.tokens == b->tokens && t.s.table.token_count == b->token_count && b->token_count > 0u);
    LNV_CHECK(t.s.table.custom_states == b->custom_states && t.s.table.custom_state_count == b->custom_state_count);
    LNV_CHECK(t.s.table.widget_count == b->widget_count && t.s.table.prop_count == b->prop_count && t.s.table.event_count == b->event_count);
    /* A rule that is for no widget in particular can have the properties of all of them. */
    wt_check(b, wildcard, out, sizeof(out));
    LNV_CHECK(strcmp(out, "") == 0);
    wt_check(&t.s.table, wildcard, out, sizeof(out));
    LNV_CHECK(strcmp(out, "") == 0);
    wt_check(b, none, out, sizeof(out));
    LNV_CHECK(strncmp(out, "LNVL3002 ", 9u) == 0);
    wt_check(b, "--! lnvl 1\n{ StyleSheet; rules = { [\".x\"] = { [\"Grid.row\"] = 1; }; }; }\n", out, sizeof(out));
    LNV_CHECK(strcmp(out, "") == 0);
    wt_good(&t, "a", "{ \"name\": \"A\", \"content\": \"none\", \"properties\": [ { \"name\": \"own\", \"type\": \"Int32\" } ] }");
    wt_check(&t.s.table, wildcard, out, sizeof(out));
    LNV_CHECK(strcmp(out, "") == 0);
    wt_check(&t.s.table, none, same, sizeof(same));
    LNV_CHECK(strncmp(same, "LNVL3002 ", 9u) == 0);
    wt_check(&t.s.table, "--! lnvl 1\n{ StyleSheet; rules = { [\".x\"] = { own = 5; }; }; }\n", out, sizeof(out));
    LNV_CHECK(strcmp(out, "") == 0);
    wt_close(&t);
}

/* A file of the form of metadata/widgets, which has more in it than a layout needs. */
static void test_wj_metagen_form(void)
{
    static const char json[] =
        "{\n"
        "  \"name\": \"Dial\", \"since\": \"0.1\", \"stability\": \"stable\", \"category\": \"input\", \"summary\": \"Turns.\", \"doc\": \"x\",\n"
        "  \"base\": \"Control\", \"abstract\": false, \"content\": \"single\", \"focusable\": true,\n"
        "  \"semantics\": { \"role\": \"slider\" }, \"studio\": {}, \"examples\": [], \"states\": [\"hover\"],\n"
        "  \"properties\": [\n"
        "    { \"name\": \"angle\", \"type\": \"Float\", \"default\": 0.0, \"min\": 0, \"max\": 359.5, \"affects\": [\"render\"], \"bindable\": true,\n"
        "      \"animatable\": true, \"since\": \"0.1\", \"doc\": \"x\" },\n"
        "    { \"name\": \"slot\", \"type\": \"Int32\", \"default\": 0, \"attached\": true },\n"
        "    { \"name\": \"old\", \"type\": \"String\", \"default\": \"\", \"deprecated\": \"use angle\", \"inherits\": true }\n"
        "  ],\n"
        "  \"events\": [ { \"name\": \"onTurn\", \"args\": null, \"routing\": \"tunnelBubble\", \"doc\": \"x\" } ]\n"
        "}\n";
    WjT_ t;
    char out[512];
    const LnvlSchemaWidget *w;
    const LnvlSchemaProp *p;
    wt_open(&t);
    wt_good(&t, "Dial.json", json);
    w = &t.s.table.widgets[t.s.table.widget_count - 1u];
    LNV_CHECK(strcmp(w->name, "Dial") == 0 && w->focusable && w->content_model == LNVL_CONTENT_SINGLE && !w->is_abstract);
    LNV_CHECK(strcmp(t.s.table.widgets[w->base_idx].name, "Control") == 0);
    LNV_CHECK_EQ_U64(w->own_prop_count, 3u);
    p = &t.s.table.props[w->own_prop_start];
    LNV_CHECK(p[0].has_min && p[0].has_max && p[0].min_val == 0.0 && p[0].max_val == 359.5);
    LNV_CHECK_EQ_U64(p[0].flags, LNVL_PROP_FLAG_BINDABLE | LNVL_PROP_FLAG_ANIMATABLE);
    LNV_CHECK(strcmp(p[1].name, "Dial.slot") == 0 && p[1].flags == LNVL_PROP_FLAG_ATTACHED);
    LNV_CHECK_EQ_U64(p[2].flags, LNVL_PROP_FLAG_DEPRECATED | LNVL_PROP_FLAG_INHERITS);
    LNV_CHECK_EQ_U64(t.s.table.events[w->own_event_start].routing, 2u);
    LNV_CHECK_EQ_U64(t.s.table.event_count, lnvl_builtin_schema()->event_count + 1u);
    LNV_CHECK_EQ_U64(t.s.table.prop_count, lnvl_builtin_schema()->prop_count + 3u);
    wt_check(&t.s.table, "--! lnvl 1\n{ Dial; angle = 90; [\"Dial.slot\"] = 1; onTurn = \"t\"; { Text; }; }\n", out, sizeof(out));
    LNV_CHECK(out[0] == '\0');
    wt_check(&t.s.table, "--! lnvl 1\n{ Dial; old = \"x\"; angle = 360; }\n", out, sizeof(out));
    LNV_CHECK(strstr(out, "LNVL6006 property 'old' is deprecated\n") != NULL && strstr(out, "LNVL3004 ") != NULL);
    wt_close(&t);
}

/* A property that is inherited can be on any widget, for those below it. The built-in ones stay as they were. */
static void test_wj_inherited(void)
{
    static const char json[] = WT_FILE(
        "{ \"name\": \"Meter\", \"base\": \"Node\", \"content\": \"none\", \"properties\": [ { \"name\": \"density\", \"type\": \"Int32\", \"min\": 0, \"max\": 9, "
        "\"inherits\": true }, { \"name\": \"level\", \"type\": \"Int32\" }, { \"name\": \"gauge\", \"type\": \"NodeRef\", \"inherits\": true }, "
        "{ \"name\": \"at\", \"type\": \"Int32\", \"attached\": true, \"inherits\": true }, { \"name\": \"old\", \"type\": \"Bool\", \"inherits\": true, "
        "\"deprecated\": true } ] }");
    static const char again[] = "{ \"name\": \"Own\", \"base\": \"Node\", \"content\": \"none\", \"properties\": [ { \"name\": \"fontSize\", \"type\": \"Float\", "
                                "\"inherits\": true } ] }";
    static const struct {
        const char *text, *want;
    } cases[] = {
        {"{ Column; density = 2; { Meter; }; }", ""},
        {"{ Column; style = { density = 2; }; { Meter; }; }", ""},
        {"{ StyleSheet; rules = { Column = { density = 2; }; [\".x\"] = { density = 2; }; }; }", ""},
        {"{ Library; { Component; name = \"C\"; { Column; { Meter; }; }; }; { Component; name = \"D\"; { C; density = 2; }; }; }", ""},
        {"{ Column; density = bind \"n\"; { Meter; }; }", ""},
        {"{ Column; density = 10; }", "LNVL3004 Int32 value out of allowed range\n"},
        {"{ Column; densty = 2; }", "LNVL3002 'Column' has no property 'densty' (did you mean 'density'?)\n"},
        {"{ Column; gauges = 2; }", "LNVL3002 'Column' has no property 'gauges'\n"}, /* nothing that only C can set */
        {"{ Column; level = 2; }", "LNVL3002 'Column' has no property 'level'\n"},
        {"{ Column; [\"Meter.at\"] = 2; }", ""},
        {"{ Column; gauge = nil; }", "LNVL3002 property 'gauge' of 'Meter' can only be set in C"},
        {"{ Column; old = true; }", "LNVL6006 property 'old' is deprecated\n"},
        {"{ MenuSeparator; fontSize = 12; }", "LNVL3002 'MenuSeparator' has no property 'fontSize'\n"},
    };
    WjT_ t;
    char out[512], text[256];
    size_t i;
    wt_open(&t);
    wt_check(&t.s.table, "--! lnvl 1\n{ Column; density = 2; }\n", out, sizeof(out));
    LNV_CHECK(strncmp(out, "LNVL3002 ", 9u) == 0);
    wt_good(&t, "w.json", json);
    for (i = 0u; i < LNV_ARRAY_COUNT(cases); ++i) {
        snprintf(text, sizeof(text), "--! lnvl 1\n%s\n", cases[i].text);
        wt_check(&t.s.table, text, out, sizeof(out));
        if (strncmp(out, cases[i].want, strlen(cases[i].want)) != 0 || (cases[i].want[0] == '\0' && out[0] != '\0')) {
            printf("%s\n%s", text, out);
            LNV_CHECK(false);
        }
    }
    /* Once the application has declared one with the name of a built-in one, it is a property of the application. */
    wt_good(&t, "own.json", again);
    wt_check(&t.s.table, "--! lnvl 1\n{ MenuSeparator; fontSize = 12; }\n", out, sizeof(out));
    LNV_CHECK(strcmp(out, "") == 0);
    wt_close(&t);
}

/* Several files: a base class in one that was given before. The order of the files counts for the hash, and for nothing else. */
static void test_wj_several_files(void)
{
    static const char lib[] = WT_FILE("{ \"name\": \"Graph\", \"content\": \"multiple\", \"abstract\": true, \"properties\": [ { \"name\": \"zoom\", "
                                      "\"type\": \"Float\" } ] }");
    static const char app[] = WT_FILE("{ \"name\": \"NodeGraph\", \"base\": \"Graph\", \"content\": \"multiple\", \"properties\": [ { \"name\": "
                                      "\"zoom\", \"type\": \"Float\", \"min\": 1 } ] }");
    static const char other[] = WT_FILE("{ \"name\": \"Other\", \"content\": \"none\" }");
    WjT_ a, b, c;
    char out[512];
    char *x, *y;
    wt_open(&a);
    wt_open(&b);
    wt_open(&c);
    wt_good(&a, "lib.json", lib);
    wt_good(&a, "app.json", app);
    wt_check(&a.s.table, "--! lnvl 1\n{ NodeGraph; zoom = 0.5; }\n", out, sizeof(out)); /* that of the class itself, not of its base */
    LNV_CHECK(strstr(out, "LNVL3004 ") != NULL);
    wt_check(&a.s.table, "--! lnvl 1\n{ Graph; zoom = 0.5; }\n", out, sizeof(out));
    LNV_CHECK(strcmp(out, "LNVL3001 abstract widget 'Graph' cannot be instantiated directly\n") == 0);
    LNV_CHECK_EQ_INT(wt_add(&b, "app.json", app), LNV_ERR_INVALID_DATA);
    wt_good(&b, "lib.json", lib);
    wt_good(&b, "app.json", app);
    x = wt_dump(&a.s.table);
    y = wt_dump(&b.s.table);
    LNV_CHECK(strcmp(x, y) == 0);
    wt_dump_free(y);
    wt_good(&c, "other.json", other);
    wt_good(&c, "lib.json", lib);
    wt_good(&c, "app.json", app);
    wt_good(&b, "other.json", other);
    LNV_CHECK(b.s.table.metadata_hash != c.s.table.metadata_hash);
    LNV_CHECK_EQ_U64(b.s.table.widget_count, c.s.table.widget_count);
    wt_dump_free(x);
    wt_close(&a);
    wt_close(&b);
    wt_close(&c);
}

/* Written and read again it is the same, whatever is in it; and each part of it counts for the hash. */
static void test_wj_round_trip(void)
{
    static const char *const parts[] = {
        "{ \"name\": \"A\", \"content\": \"none\" }",
        "{ \"name\": \"B\", \"content\": \"none\" }",
        "{ \"name\": \"A\", \"content\": \"single\" }",
        "{ \"name\": \"A\", \"content\": \"none\", \"base\": \"Node\" }",
        "{ \"name\": \"A\", \"content\": \"none\", \"focusable\": true }",
        "{ \"name\": \"A\", \"content\": \"none\", \"abstract\": true }",
        "{ \"name\": \"A\", \"content\": \"none\", \"properties\": [ { \"name\": \"p\", \"type\": \"Int32\" } ] }",
        "{ \"name\": \"A\", \"content\": \"none\", \"properties\": [ { \"name\": \"q\", \"type\": \"Int32\" } ] }",
        "{ \"name\": \"A\", \"content\": \"none\", \"properties\": [ { \"name\": \"p\", \"type\": \"Float\" } ] }",
        "{ \"name\": \"A\", \"content\": \"none\", \"properties\": [ { \"name\": \"p\", \"type\": \"Int32\", \"min\": 0 } ] }",
        "{ \"name\": \"A\", \"content\": \"none\", \"properties\": [ { \"name\": \"p\", \"type\": \"Int32\", \"max\": 0 } ] }",
        "{ \"name\": \"A\", \"content\": \"none\", \"properties\": [ { \"name\": \"p\", \"type\": \"Int32\", \"max\": 5 } ] }",
        "{ \"name\": \"A\", \"content\": \"none\", \"properties\": [ { \"name\": \"p\", \"type\": \"Int32\", \"min\": -7.25 } ] }",
        "{ \"name\": \"A\", \"content\": \"none\", \"properties\": [ { \"name\": \"p\", \"type\": \"Int32\", \"min\": 1e300 } ] }",
        "{ \"name\": \"A\", \"content\": \"none\", \"properties\": [ { \"name\": \"p\", \"type\": \"Int32\", \"bindable\": true } ] }",
        "{ \"name\": \"A\", \"content\": \"none\", \"properties\": [ { \"name\": \"p\", \"type\": \"Int32\", \"animatable\": true } ] }",
        "{ \"name\": \"A\", \"content\": \"none\", \"properties\": [ { \"name\": \"p\", \"type\": \"Int32\", \"inherits\": true } ] }",
        "{ \"name\": \"A\", \"content\": \"none\", \"properties\": [ { \"name\": \"p\", \"type\": \"Int32\", \"deprecated\": true } ] }",
        "{ \"name\": \"A\", \"content\": \"none\", \"properties\": [ { \"name\": \"p\", \"type\": \"Int32\", \"attached\": true } ] }",
        "{ \"name\": \"A\", \"content\": \"none\", \"properties\": [ { \"name\": \"B.p\", \"type\": \"Int32\", \"attached\": true } ] }",
        /* an attached property of another class, whose name begins like this one */
        "{ \"name\": \"A\", \"content\": \"none\", \"properties\": [ { \"name\": \"A2.p\", \"type\": \"Int32\", \"attached\": true } ] }",
        "{ \"name\": \"A\", \"content\": \"none\", \"properties\": [ { \"name\": \"p\", \"type\": \"Enum\", \"values\": [ \"a\", \"bc\" ] } ] }",
        "{ \"name\": \"A\", \"content\": \"none\", \"properties\": [ { \"name\": \"p\", \"type\": \"Enum\", \"values\": [ \"ab\", \"c\" ] } ] }",
        "{ \"name\": \"A\", \"content\": \"none\", \"properties\": [ { \"name\": \"p\", \"type\": \"Flags\", \"values\": [ \"\\\"\\n\\u00e9\" ] } ] }",
        "{ \"name\": \"A\", \"content\": \"none\", \"properties\": [ { \"name\": \"p\", \"type\": \"NodeRef\" } ] }",
        "{ \"name\": \"A\", \"content\": \"none\", \"events\": [ { \"name\": \"onX\", \"routing\": \"direct\" } ] }",
        "{ \"name\": \"A\", \"content\": \"none\", \"events\": [ { \"name\": \"onX\", \"routing\": \"bubble\" } ] }",
        "{ \"name\": \"A\", \"content\": \"none\", \"events\": [ { \"name\": \"onX\", \"routing\": \"tunnelBubble\" } ] }",
        "{ \"name\": \"A\", \"content\": \"none\", \"events\": [ { \"name\": \"onY\", \"routing\": \"direct\" } ] }",
    };
    static const char *const types[] = {"Bool", "Int32", "Float", "Length", "Color", "String", "Thickness", "CornerRadii", "Size", "Point",
                                        "Transform2D", "ImageRef", "Brush", "Duration", "Easing", "NodeRef", "CommandRef", "Tracks", "Shadows",
                                        "Filters"};
    uint64_t hashes[LNV_ARRAY_COUNT(parts)];
    WjT_ a, b;
    LnvStrBuf json;
    size_t i, k;
    char *x, *y;
    for (i = 0u; i < LNV_ARRAY_COUNT(parts); ++i) {
        wt_open(&a);
        wt_open(&b);
        wt_good(&a, "a", parts[i]);
        lnv_strbuf_init(&json, NULL);
        LNV_CHECK_OK(lnvl_schema_write_json(&a.s.table, &json));
        wt_good(&b, "b", json.data);
        lnv_strbuf_destroy(&json);
        x = wt_dump(&a.s.table);
        y = wt_dump(&b.s.table);
        LNV_CHECK(strcmp(x, y) == 0);
        if (strcmp(x, y) != 0) printf("%s\n%s\n", x, y);
        wt_dump_free(x);
        wt_dump_free(y);
        hashes[i] = a.s.table.metadata_hash;
        LNV_CHECK(hashes[i] != lnvl_builtin_schema()->metadata_hash);
        for (k = 0u; k < i; ++k) {
            LNV_CHECK(hashes[k] != hashes[i]);
            if (hashes[k] == hashes[i]) printf("%s\n%s\n", parts[k], parts[i]);
        }
        wt_close(&a);
        wt_close(&b);
    }
    {
        /* -0 is 0 */
        static const char *const zero[] = {
            "{ \"name\": \"A\", \"content\": \"none\", \"properties\": [ { \"name\": \"p\", \"type\": \"Int32\", \"min\": 0 } ] }",
            "{ \"name\": \"A\", \"content\": \"none\", \"properties\": [ { \"name\": \"p\", \"type\": \"Int32\", \"min\": -0.0 } ] }",
        };
        wt_open(&a);
        wt_open(&b);
        wt_good(&a, "a", zero[0]);
        wt_good(&b, "b", zero[1]);
        LNV_CHECK_EQ_U64(a.s.table.metadata_hash, b.s.table.metadata_hash);
        wt_close(&a);
        wt_close(&b);
    }
    for (i = 0u; i < LNV_ARRAY_COUNT(types); ++i) {
        char text[160];
        snprintf(text, sizeof(text), "{ \"name\": \"A\", \"content\": \"none\", \"properties\": [ { \"name\": \"p\", \"type\": \"%s\" } ] }", types[i]);
        wt_open(&a);
        wt_good(&a, "a", text);
        x = wt_dump(&a.s.table);
        snprintf(text, sizeof(text), "\"type\": \"%s\"", types[i]);
        LNV_CHECK(strstr(x, text) != NULL);
        LNV_CHECK_EQ_INT((a.s.table.props[a.s.table.prop_count - 1u].flags & LNVL_PROP_FLAG_C_ONLY) != 0u, strcmp(types[i], "NodeRef") == 0);
        wt_dump_free(x);
        wt_close(&a);
    }
}

/* ==== Limits ================================================================================= */

/* A file of `count` widgets, each based on the one before if `chain`, each with `props` properties. */
static void wt_many(LnvStrBuf *b, const char *prefix, uint32_t count, bool chain, uint32_t props, uint32_t values)
{
    uint32_t i, k;
    lnv_strbuf_init(b, NULL);
    LNV_CHECK_OK(lnv_strbuf_append_cstr(b, "{\"format\":1,\"widgets\":["));
    for (i = 0u; i < count; ++i) {
        (void)lnv_strbuf_appendf(b, "%s{\"name\":\"%s%u\",\"content\":\"none\"", i > 0u ? "," : "", prefix, (unsigned)i);
        if (chain && i > 0u) (void)lnv_strbuf_appendf(b, ",\"base\":\"%s%u\"", prefix, (unsigned)(i - 1u));
        if (props > 0u) (void)lnv_strbuf_append_cstr(b, ",\"properties\":[");
        for (k = 0u; k < props; ++k) {
            uint32_t v;
            (void)lnv_strbuf_appendf(b, "%s{\"name\":\"p%u\",\"type\":\"%s\"", k > 0u ? "," : "", (unsigned)k, values > 0u ? "Enum" : "Bool");
            for (v = 0u; v < values; ++v) (void)lnv_strbuf_appendf(b, "%s\"v%u\"", v > 0u ? "," : ",\"values\":[", (unsigned)v);
            (void)lnv_strbuf_append_cstr(b, values > 0u ? "]}" : "}");
        }
        LNV_CHECK_OK(lnv_strbuf_append_cstr(b, props > 0u ? "]}" : "}"));
    }
    LNV_CHECK_OK(lnv_strbuf_append_cstr(b, "]}"));
}

static void test_wj_limits(void)
{
    const uint32_t room = LNVL_SCHEMA_MAX_ROWS - lnvl_builtin_schema()->prop_count;
    WjT_ t;
    LnvStrBuf b;
    char out[512];

    /* 4096 widgets, here one based on the other all the way */
    wt_open(&t);
    wt_many(&b, "W", 4096u, true, 0u, 0u);
    wt_good(&t, "w", b.data);
    lnv_strbuf_destroy(&b);
    wt_check(&t.s.table, "--! lnvl 1\n{ W4095; width = 5; widht = 5; }\n", out, sizeof(out)); /* what the first has from Node */
    LNV_CHECK(strcmp(out, "LNVL3002 'W4095' has no property 'widht' (did you mean 'width'?)\n") == 0);
    LNV_CHECK_EQ_INT(wt_add(&t, "w", "{ \"name\": \"One\", \"content\": \"none\" }"), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(strcmp(t.why, "w:1: more than 4096 widgets") == 0);
    wt_close(&t);
    wt_open(&t);
    wt_many(&b, "W", 4097u, false, 0u, 0u);
    LNV_CHECK_EQ_INT(lnvl_widgets_add_json(&t.s, "w", b.data, b.len, t.why, sizeof(t.why)), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(strcmp(t.why, "w:1: more than 4096 widgets") == 0);
    lnv_strbuf_destroy(&b);

    /* 65535 properties */
    wt_many(&b, "P", 1u, false, room, 0u);
    wt_good(&t, "p", b.data);
    lnv_strbuf_destroy(&b);
    LNV_CHECK_EQ_U64(t.s.table.prop_count, 65535u);
    wt_good(&t, "p", "{ \"name\": \"None\", \"content\": \"none\" }"); /* a widget without any still fits */
    LNV_CHECK_EQ_INT(wt_add(&t, "p", "{ \"name\": \"One\", \"content\": \"none\",\n\"properties\": [ { \"name\": \"p\", \"type\": \"Bool\" } ] }"),
                     LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(strcmp(t.why, "p:2: more than 65535 properties with those of the built-in widgets") == 0);
    wt_close(&t);

    /* 1024 names of values, 32 for Flags */
    wt_open(&t);
    wt_many(&b, "E", 1u, false, 1u, 1024u);
    wt_good(&t, "e", b.data);
    lnv_strbuf_destroy(&b);
    wt_many(&b, "F", 1u, false, 1u, 1025u);
    LNV_CHECK_EQ_INT(wt_add(&t, "e", b.data), LNV_ERR_INVALID_DATA);
    LNV_CHECK(strcmp(t.why, "e:1: 'values' of 'p0' is not a list of 1 to 1024 texts") == 0);
    {
        char *type = strstr(b.data, "\"Enum\"");
        LNV_REQUIRE(type != NULL);
        memcpy(type, "\"Tint\"", 6u);
        LNV_CHECK_EQ_INT(wt_add(&t, "e", b.data), LNV_ERR_INVALID_DATA);
        LNV_CHECK(strcmp(t.why, "e:1: property 'p0' has the type 'Tint', which there is not") == 0);
    }
    lnv_strbuf_destroy(&b);
    {
        LnvlSchemaProp p;
        LNV_CHECK(wt_add(&t, "e", "{ \"name\": \"G\", \"content\": \"none\", \"properties\": [ { \"name\": \"f\", \"type\": \"Flags\", \"values\": [ "
                                  "\"0\",\"1\",\"2\",\"3\",\"4\",\"5\",\"6\",\"7\",\"8\",\"9\",\"a\",\"b\",\"c\",\"d\",\"e\",\"f\",\"g\",\"h\",\"i\",\"j\",\"k\","
                                  "\"l\",\"m\",\"n\",\"o\",\"p\",\"q\",\"r\",\"s\",\"t\",\"u\",\"v\" ] } ] }") == LNV_OK);
        p = t.s.table.props[t.s.table.prop_count - 1u];
        LNV_CHECK_EQ_U64(p.enum_count, 32u);
        LNV_CHECK_EQ_INT(wt_add(&t, "e", "{ \"name\": \"H\", \"content\": \"none\", \"properties\": [ { \"name\": \"g\", \"type\": \"Flags\", \"values\": [ "
                                         "\"0\",\"1\",\"2\",\"3\",\"4\",\"5\",\"6\",\"7\",\"8\",\"9\",\"a\",\"b\",\"c\",\"d\",\"e\",\"f\",\"g\",\"h\",\"i\","
                                         "\"j\",\"k\",\"l\",\"m\",\"n\",\"o\",\"p\",\"q\",\"r\",\"s\",\"t\",\"u\",\"v\",\"w\" ] } ] }"),
                         LNV_ERR_INVALID_DATA);
        LNV_CHECK(strcmp(t.why, "e:1: 'values' of 'g' is not a list of 1 to 32 texts") == 0);
    }

    /* Many values that say nothing about layouts */
    lnv_strbuf_init(&b, NULL);
    LNV_CHECK_OK(lnv_strbuf_append_cstr(&b, "{ \"name\": \"Large\", \"content\": \"none\", \"examples\": [0"));
    {
        uint32_t i;
        for (i = 0u; i < 2100000u; ++i) (void)lnv_strbuf_append_cstr(&b, ",0");
    }
    LNV_CHECK_OK(lnv_strbuf_append_cstr(&b, "] }"));
    wt_good(&t, "l", b.data);
    lnv_strbuf_destroy(&b);

    /* 8 MiB */
    lnv_strbuf_init(&b, NULL);
    LNV_CHECK_OK(lnv_strbuf_append_cstr(&b, "{\"format\":1,\"widgets\":[]}"));
    LNV_CHECK_OK(lnv_strbuf_reserve(&b, LNVL_WIDGETS_MAX_FILE_BYTES + 1u));
    memset(b.data + b.len, ' ', LNVL_WIDGETS_MAX_FILE_BYTES + 1u - b.len);
    LNV_CHECK_OK(lnvl_widgets_add_json(&t.s, "b", b.data, LNVL_WIDGETS_MAX_FILE_BYTES, t.why, sizeof(t.why)));
    LNV_CHECK_EQ_INT(lnvl_widgets_add_json(&t.s, "b", b.data, LNVL_WIDGETS_MAX_FILE_BYTES + 1u, t.why, sizeof(t.why)), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(strncmp(t.why, "b: ", 3u) == 0);
    lnv_strbuf_destroy(&b);
    LNV_CHECK_EQ_INT(lnvl_widgets_add_file(&t.s, "there/is/no/such.json", t.why, sizeof(t.why)), LNV_ERR_IO);
    LNV_CHECK(strcmp(t.why, "there/is/no/such.json: cannot open the file") == 0);
    wt_close(&t);
}

/* ==== Out of memory ========================================================================== */

static void test_wj_out_of_memory(void)
{
    static const char first[] = "{ \"name\": \"A\", \"content\": \"none\", \"properties\": [ { \"name\": \"p\", \"type\": \"Int32\" } ], \"events\": [ { "
                                "\"name\": \"onA\", \"routing\": \"bubble\" } ] }";
    static const char json[] =
        WT_FILE("{ \"name\": \"B_with_a_name_that_is_longer_than_the_first_piece_of_memory_for_a_text_of_this_kind\", \"base\": \"A\", \"content\": "
                "\"none\", \"properties\": [ { \"name\": \"slot\", \"type\": \"Enum\", \"values\": [ \"a\" ], "
                "\"attached\": true } ], \"events\": [ { \"name\": \"onA\", \"routing\": \"bubble\" } ] }");
    WjT_ t;
    LnvResult r = LNV_ERR_OUT_OF_MEMORY;
    int64_t left;
    char *before, *after;
    wt_open(&t);
    wt_good(&t, "a.json", first);
    before = wt_dump(&t.s.table);
    for (left = 0; r != LNV_OK && left < 200; ++left) {
        lnv_tracking_allocator_fail_after(&t.ta, left);
        r = wt_add(&t, "b.json", json);
        lnv_tracking_allocator_fail_after(&t.ta, -1);
        if (r != LNV_OK) {
            LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
            LNV_CHECK(strcmp(t.why, "b.json: out of memory") == 0);
            after = wt_dump(&t.s.table);
            LNV_CHECK(strcmp(before, after) == 0);
            wt_dump_free(after);
        }
    }
    LNV_CHECK_OK(r);
    LNV_CHECK(left > 5);
    wt_dump_free(before);
    /* Writing: whatever it is that has no room, also the last character, the text is as before. */
    {
        size_t len;
        uint32_t cut = 0u;
        for (len = 0u; len < 600u; ++len) {
            LnvStrBuf b;
            for (r = LNV_ERR_OUT_OF_MEMORY, left = 0; r != LNV_OK && left < 50; ++left) {
                size_t k;
                lnv_strbuf_init(&b, &t.ta.iface);
                for (k = 0u; k < len; ++k) LNV_CHECK_OK(lnv_strbuf_append_char(&b, 'x'));
                lnv_tracking_allocator_fail_after(&t.ta, left);
                r = lnvl_schema_write_json(&t.s.table, &b);
                lnv_tracking_allocator_fail_after(&t.ta, -1);
                if (r != LNV_OK) {
                    cut++;
                    LNV_CHECK_EQ_U64(b.len, len);
                    LNV_CHECK_EQ_U64(strlen(lnv_strbuf_cstr(&b)), len);
                }
                lnv_strbuf_destroy(&b);
            }
            LNV_CHECK_OK(r);
        }
        LNV_CHECK(cut > 600u);
    }
    /* A file. */
#if defined(LNV_TEST_METADATA_DIR)
    for (r = LNV_ERR_OUT_OF_MEMORY, left = 0; r == LNV_ERR_OUT_OF_MEMORY && left < 200; ++left) {
        lnv_tracking_allocator_fail_after(&t.ta, left);
        r = lnvl_widgets_add_file(&t.s, LNV_TEST_METADATA_DIR "/Slider.json", t.why, sizeof(t.why));
        lnv_tracking_allocator_fail_after(&t.ta, -1);
        if (r == LNV_ERR_OUT_OF_MEMORY) LNV_CHECK(strstr(t.why, "/Slider.json: out of memory") != NULL);
    }
    LNV_CHECK_EQ_INT(r, LNV_ERR_INVALID_DATA);
    LNV_CHECK(left > 3 && strstr(t.why, "/Slider.json:1: there is a built-in widget 'Slider'") != NULL);
    if (strstr(t.why, "Slider.json:1: there is") == NULL) printf("%s\n", t.why);
#endif
    wt_close(&t);
    {
        LnvTrackingAllocator ta;
        LnvlAppSchema s;
        LnvAllocStats st;
        lnv_tracking_allocator_init(&ta, NULL);
        for (r = LNV_ERR_OUT_OF_MEMORY, left = 0; r != LNV_OK && left < 20; ++left) {
            lnv_tracking_allocator_fail_after(&ta, left);
            r = lnvl_app_schema_init(&s, &ta.iface, 3u, 3u, 3u);
        }
        LNV_CHECK_OK(r);
        LNV_CHECK(left > 2);
        lnvl_app_schema_free(&s);
        lnv_tracking_allocator_stats(&ta, &st);
        LNV_CHECK_EQ_U64(st.live_bytes, 0u);
        lnv_tracking_allocator_destroy(&ta);
    }
}

/* ==== The editor's cache ===================================================================== */

/* One cache, and other widgets each time: the hash tells them apart. */
static void test_wj_incremental(void)
{
    static const char text[] = "--! lnvl 1\n{ Column; { A; p = 3; }; { Text; text = \"x\"; }; }\n";
    static const char *const files[] = {
        "{ \"name\": \"A\", \"content\": \"none\", \"properties\": [ { \"name\": \"p\", \"type\": \"Int32\" } ] }",
        "{ \"name\": \"A\", \"content\": \"none\", \"properties\": [ { \"name\": \"p\", \"type\": \"Int32\", \"max\": 2 } ] }",
        "{ \"name\": \"A\", \"content\": \"none\", \"properties\": [ { \"name\": \"p\", \"type\": \"String\" } ] }",
        "{ \"name\": \"B\", \"content\": \"none\" }",
    };
    static const char *const want[] = {"", "LNVL3004", "LNVL3003", "LNVL3001"};
    const LnvAllocator *al = lnv_default_allocator();
    LnvlSemaDiagCache *cache = lnvl_sema_diag_cache_create(al);
    LnvlCst *cst = NULL;
    size_t i;
    LNV_REQUIRE(cache != NULL);
    LNV_REQUIRE(lnvl_parse(al, text, strlen(text), LNVL_PARSE_DEFAULT, &cst) == LNV_OK);
    for (i = 0u; i < 3u * LNV_ARRAY_COUNT(files); ++i) {
        const size_t k = i % LNV_ARRAY_COUNT(files);
        LnvlSemaDiagList *diags = NULL;
        LnvlSemaOptions so;
        WjT_ t;
        wt_open(&t);
        wt_good(&t, "f", files[k]);
        memset(&so, 0, sizeof(so));
        so.schema = &t.s.table;
        (void)lnvl_sema_analyze_incremental(al, cst, &so, cache, &diags);
        LNV_REQUIRE(diags != NULL);
        LNV_CHECK_EQ_U64(diags->count, want[k][0] != '\0' ? 1u : 0u);
        if (diags->count > 0u) LNV_CHECK(strcmp(diags->items[0].code, want[k]) == 0);
        lnvl_sema_diag_list_destroy(diags);
        wt_close(&t);
    }
    lnvl_cst_destroy(cst);
    lnvl_sema_diag_cache_destroy(cache);
}

LNV_TEST_SUITE(layout_widgets_json) = {
    {"layout.sema.widgets_json.errors", test_wj_errors},
    {"layout.sema.widgets_json.empty", test_wj_empty},
    {"layout.sema.widgets_json.metagen_form", test_wj_metagen_form},
    {"layout.sema.widgets_json.inherited", test_wj_inherited},
    {"layout.sema.widgets_json.several_files", test_wj_several_files},
    {"layout.sema.widgets_json.round_trip", test_wj_round_trip},
    {"layout.sema.widgets_json.limits", test_wj_limits},
    {"layout.sema.widgets_json.out_of_memory", test_wj_out_of_memory},
    {"layout.sema.widgets_json.incremental", test_wj_incremental},
};
LNV_TEST_SUITE_COUNT(layout_widgets_json);
