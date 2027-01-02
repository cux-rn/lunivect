/*
 * What the compiler of layouts says about state machines, and what it writes into a .lnvlb (RFC-0058 §7).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lnvl_binary.h"
#include "lnvl_sema.h"
#include "lnvl_syntax.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MS_PAGE(MACHINE)                                                                                                     \
    "--! lnvl 1\n"                                                                                                           \
    "{ Column; id = \"page\"; { Panel; id = \"p\"; { Text; id = \"t\"; }; }; { Slider; id = \"slide\"; }; { TextField; id = \"field\"; }; " \
    "{ ProgressBar; id = \"bar\"; };\n  machine = " MACHINE ";\n}\n"
/* Two states, `one` first, and what else is given. */
#define MS_TWO(ONE, TWO, REST) MS_PAGE("{ states = { one = { " ONE " }; two = { " TWO " }; }; transitions = { { from = \"one\"; to = \"two\"; on = \"go\"; }; { from = \"two\"; to = \"one\"; on = \"back\"; }; }; " REST " }")
#define MS_GOES(GOS) MS_PAGE("{ states = { one = { [\"p.opacity\"] = 0; }; two = {}; }; transitions = { " GOS " }; }")

static LnvResult ms_read_(const LnvAllocator *al, const char *text, LnvlSemaDoc **out, LnvlSemaDiagList **diags)
{
    LnvlCst *cst = NULL;
    LnvResult r = lnvl_parse(al, text, strlen(text), LNVL_PARSE_DEFAULT, &cst);
    if (r == LNV_OK) r = lnvl_sema_analyze(al, cst, NULL, out, diags);
    lnvl_cst_destroy(cst);
    return r;
}

typedef struct MsCase_ {
    const char *text;
    const char *code;                    /* NULL: nothing at all */
    const char *says;                    /* in the message or in the hint */
    const char *at;                      /* the place begins with this; NULL: not looked at */
} MsCase_;

static void ms_check_(const MsCase_ *c, uint32_t index)
{
    LnvlSemaDoc *doc = NULL;
    LnvlSemaDiagList *diags = NULL;
    const LnvResult r = ms_read_(lnv_default_allocator(), c->text, &doc, &diags);
    const uint32_t count = diags != NULL ? diags->count : 0u;
    bool found = c->code == NULL && count == 0u;
    uint32_t i;
    for (i = 0u; i < count && !found && c->code != NULL; ++i) {
        const LnvlSemaDiag *d = &diags->items[i];
        found = strcmp(d->code, c->code) == 0 && (strstr(d->message, c->says) != NULL || strstr(d->hint, c->says) != NULL) &&
                (c->at == NULL || strncmp(c->text + d->offset, c->at, strlen(c->at)) == 0);
    }
    /* One mistake is one message. */
    found = found && (c->code == NULL || count == 1u);
    if (!found) {
        printf("      case %u, for %s '%s':\n", (unsigned)index, c->code != NULL ? c->code : "nothing", c->says != NULL ? c->says : "");
        for (i = 0u; i < count; ++i) {
            printf("        %s: %s (%s) at '%.24s'\n", diags->items[i].code, diags->items[i].message, diags->items[i].hint, c->text + diags->items[i].offset);
        }
    }
    LNV_CHECK(found);
    LNV_CHECK_EQ_INT(r, c->code != NULL && c->code[4] == '3' ? LNV_ERR_PARSE : LNV_OK);
    lnvl_sema_diag_list_destroy(diags);
    lnvl_sema_doc_destroy(doc);
}

static const MsCase_ MS_MISTAKES[] = {
    /* ---- what is no mistake ---- */
    { MS_TWO("[\"p.opacity\"] = 1", "[\"p.opacity\"] = 0; [\"self.opacity\"] = 0.5", ""), NULL, NULL, NULL },
    { MS_TWO("[\"p.opacity\"] = 1", "onEnter = \"in\"; onLeave = cmd \"app.out\"", "initial = \"two\"; timing = { duration = 100; easing = \"easeOut\"; delay = 20; }"), NULL, NULL, NULL },
    { MS_TWO("[\"p.scale\"] = 1", "play = { { [\"p.scale\"] = { { at = 0; value = 1; }, { at = 0.2; value = 1.2; }, { at = 1; value = 1; } }; duration = 300; times = 2; }; }",
             "timing = { spring = { ratio = 0.8; stiffness = 200; }; [\"p.scale\"] = { duration = 50; }; }"), NULL, NULL, NULL },
    { MS_PAGE("{ states = { one = { [\"p.width\"] = 10; [\"bar.value\"] = 0.5; }; }; timing = { duration = 0; }; }"), NULL, NULL, NULL },
    { MS_GOES("{ from = { \"one\" }; to = \"two\"; is = \":hover:pressed\"; }; { from = \"two\"; to = \"one\"; after = 600; }"), NULL, NULL, NULL },
    { MS_GOES("{ to = \"two\"; when = bind \"m.a\"; after = \"played\"; }; { to = \"one\"; }"), NULL, NULL, NULL },

    /* ---- the fields ---- */
    { MS_PAGE("{ }"), "LNVL3003", "a state machine has states", NULL },
    { MS_PAGE("5"), "LNVL3003", "machine", "5" },
    { MS_PAGE("{ states = {}; }"), "LNVL3003", "at least one state", NULL },
    { MS_PAGE("{ states = { {}; }; }"), "LNVL3003", "states is a table", NULL },
    { MS_PAGE("{ states = { one = 1; }; }"), "LNVL3003", "a state is a table", "1" },
    { MS_PAGE("{ states = { one = {}; }; speed = 1; }"), "LNVL3002", "speed", "speed" },
    { MS_PAGE("{ states = { one = {}; }; timings = {}; }"), "LNVL3002", "timing", "timings" },
    { MS_PAGE("{ states = { one = {}; }; initial = \"on\"; }"), "LNVL3011", "one", "\"on\"" },
    { MS_PAGE("{ states = { one = {}; }; initial = 1; }"), "LNVL3003", "a state is named by a String", "1" },
    { MS_PAGE("{ states = { one = {}; [\"one\"] = {}; }; }"), "LNVL3011", "one", NULL },
    { MS_PAGE("{ states = { one = {}; }; states = { two = {}; }; }"), "LNVL3006", "duplicate key 'states'", "states = { two" },
    { "--! lnvl 1\n{ Library; { Component; name = \"C\"; { Column; }; }; { Component; name = \"D\"; { C; machine = { states = { one = {}; }; }; }; }; }", "LNVL3002", "machine", "machine" },

    /* ---- what a state writes ---- */
    { MS_TWO("[\"q.opacity\"] = 1", "", ""), "LNVL3012", "did you mean 'p'", "[\"q.opacity\"]" },
    { MS_TWO("[\"p.opacitty\"] = 1", "", ""), "LNVL3002", "opacity", NULL },
    { MS_TWO("[\"p.text\"] = \"x\"", "", ""), "LNVL3002", "text", NULL },
    { MS_TWO("opacity = 1", "", ""), "LNVL3012", "self.opacity", "opacity" },
    { MS_TWO("[\"p.opacity\"] = \"much\"", "", ""), "LNVL3003", "Float", "\"much\"" },
    { MS_TWO("[\"p.opacity\"] = 2", "", ""), "LNVL3004", "out of allowed range", "2" },
    { MS_TWO("[\"p.opacity\"] = nil", "", ""), "LNVL3003", "nil is not a value for a state", NULL },
    { MS_TWO("[\"p.opacity\"] = bind { \"m.x\", mode = \"twoway\" }", "", ""), "LNVL3003", "only reads", NULL },
    { MS_TWO("[\"p.opacity\"] = 1; [\"p.opacity\"] = 0", "", ""), "LNVL3012", "twice", "[\"p.opacity\"] = 0" },
    { MS_TWO("[\"self.opacity\"] = 1; [\"page.opacity\"] = 0", "", ""), "LNVL3012", "'self' is that node", "[\"page.opacity\"]" },
    { MS_TWO("[\"slide.value\"] = 1", "", ""), "LNVL3012", "what the user changes", NULL },
    { MS_TWO("[\"field.text\"] = \"x\"", "", ""), "LNVL3012", "what the user changes", NULL },
    { MS_TWO("onEnter = 5", "", ""), "LNVL3008", "handler", "5" },

    /* ---- keyframes ---- */
    { MS_TWO("play = { [\"p.scale\"] = { 1, 2 }; duration = 100; }", "", ""), "LNVL3003", "play is a list", NULL },
    { MS_TWO("play = { { [\"p.scale\"] = { 1, 2 }; }; }", "", ""), "LNVL3003", "keyframes need a duration", NULL },
    { MS_TWO("play = { { [\"p.scale\"] = { 1 }; duration = 100; }; }", "", ""), "LNVL3003", "keyframes", NULL },
    { MS_TWO("play = { { [\"p.scale\"] = { 1, theme \"font.size\" }; duration = 100; }; }", "", ""), "LNVL3003", "the values of keyframes are written out", NULL },
    { MS_TWO("play = { { [\"p.scale\"] = { 1, 2 }; [\"p.rotate\"] = { 1, 2 }; duration = 100; }; }", "", ""), "LNVL3003", "moves one property", NULL },
    { MS_TWO("play = { { [\"p.scale\"] = { 1, 2 }; duration = 100; }; { [\"p.scale\"] = { 1, 2 }; duration = 100; }; }", "", ""), "LNVL3012", "plays the property already", NULL },
    { MS_TWO("play = { { [\"p.scale\"] = { 1, 2 }; duration = 100; times = 0; }; }", "", ""), "LNVL3003", "loop = true plays without end", "0" },
    { MS_TWO("play = { { [\"p.scale\"] = { 1, 2 }; duration = 100; essential = 1; }; }", "", ""), "LNVL3003", "essential is true or false", "1" },
    { MS_TWO("play = { { [\"p.scale\"] = { 1, 2 }; duration = 100; times = 2; loop = true; }; }", "", ""), "LNVL3003", "either times or loop", NULL },
    { MS_TWO("play = { { [\"p.scale\"] = { 1, { at = 0.7; value = 2; }, { at = 0.3; value = 2; }, 1 }; duration = 100; }; }", "", ""), "LNVL3003", "at", NULL },
    { MS_TWO("play = { { [\"p.scale\"] = { 1, { at = 0.5; value = 2; }, 1 }; duration = 100; }; }", "", ""), "LNVL3003", "keyframes are a list", "1," },
    { MS_TWO("play = { { [\"p.scale\"] = { { at = 0.1; value = 2; }, { at = 1; value = 2; } }; duration = 100; }; }", "", ""), "LNVL3003", "keyframes are a list", "{ at = 0.1" },
    { MS_TWO("play = { { [\"p.scale\"] = { { at = 0; value = 2; }, { at = 0.9; value = 2; } }; duration = 100; }; }", "", ""), "LNVL3003", "keyframes are a list", "{ at = 0.9" },
    { MS_TWO("play = { { [\"p.visibility\"] = { \"visible\", \"hidden\" }; duration = 100; }; }", "", ""), "LNVL3003", "visibility", NULL },

    /* ---- transitions ---- */
    { MS_GOES("to = \"two\""), "LNVL3003", "transitions is a list", NULL },
    { MS_GOES("{ from = \"one\"; }"), "LNVL3003", "a transition says where it goes", NULL },
    { MS_GOES("{ to = \"tow\"; on = \"a\"; }"), "LNVL3011", "two", "\"tow\"" },
    { MS_GOES("{ from = \"one\"; to = \"one\"; on = \"a\"; }"), "LNVL3011", "not to itself", NULL },
    { MS_GOES("{ from = {}; to = \"two\"; on = \"a\"; }"), "LNVL3003", "from names no state", NULL },
    { MS_GOES("{ to = \"two\"; on = 5; }"), "LNVL3003", "on is the name of a trigger", "5" },
    { MS_GOES("{ to = \"two\"; is = \"hover\"; }"), "LNVL3003", "is names what the node itself is", NULL },
    { MS_GOES("{ to = \"two\"; after = \"later\"; }"), "LNVL3003", "played", NULL },
    { MS_GOES("{ to = \"two\"; after = -5; }"), "LNVL3003", "after", NULL },
    { MS_GOES("{ to = \"two\"; when = 5; }"), "LNVL3003", "Bool", "5" },
    { MS_GOES("{ to = \"two\"; }; { to = \"one\"; when = bind \"m.a\"; }"), "LNVL3013", "nobody gets to this transition", NULL },
    { MS_GOES("{ from = \"one\"; to = \"two\"; }; { from = \"two\"; to = \"one\"; }"), "LNVL3013", "go in a circle", NULL },
    { MS_GOES("{ to = \"two\"; on = \"a\"; [\"p.scale\"] = { duration = 5; }; }; { to = \"one\"; on = \"b\"; }"), "LNVL3012", "no state writes or plays it", NULL },
    { MS_GOES("{ to = \"two\"; on = \"a\"; duration = 5; spring = {}; }; { to = \"one\"; on = \"b\"; }"), "LNVL3003", "either spring or duration", NULL },

    /* ---- timing ---- */
    { MS_TWO("[\"p.scale\"] = 2", "", "timing = { duration = -1; }"), "LNVL3003", "duration", "-1" },
    { MS_TWO("[\"p.scale\"] = 2", "", "timing = { easing = \"wobble\"; }"), "LNVL3003", "unknown easing", NULL },
    { MS_TWO("[\"p.scale\"] = 2", "", "timing = { spring = { ratio = 0; }; }"), "LNVL3003", "ratio", NULL },
    { MS_TWO("[\"p.scale\"] = 2", "", "timing = { speed = 3; }"), "LNVL3002", "speed", NULL },
    { MS_TWO("[\"p.scale\"] = 2", "", "timing = { duration = 3; delay = 1; duration = 4; }"), "LNVL3006", "duplicate key 'duration'", "duration = 4" },
    { MS_TWO("[\"self.scale\"] = 2", "", "timing = { [\"self.scale\"] = { duration = 5; }; [\"self.scale\"] = { duration = 6; }; }"), "LNVL3012", "two timings", NULL },

    /* ---- what is allowed, and likely not meant ---- */
    { MS_PAGE("{ states = { one = {}; two = {}; three = {}; }; transitions = { { from = \"one\"; to = \"two\"; on = \"a\"; }; { from = { \"two\", \"three\" }; to = \"one\"; on = \"b\"; }; }; }"),
      "LNVL6008", "no transition leads to the state 'three'", NULL },
    { MS_GOES("{ to = \"two\"; on = \"a\"; }"), "LNVL6009", "no transition leads away from the state 'two'", NULL },
    { MS_GOES("{ from = \"one\"; to = \"two\"; when = bind \"m.a\"; }; { from = \"two\"; to = \"one\"; when = bind \"m.a\"; }"), "LNVL6010", "one of the two wants `not`", NULL },
    { MS_TWO("[\"p.width\"] = 20", "", ""), "LNVL6011", "'width' moves", "[\"p.width\"]" },
};

static void test_ms_diagnostics(void)
{
    uint32_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(MS_MISTAKES); ++i) ms_check_(&MS_MISTAKES[i], i);
}

/* A machine inside of the reach of another one. */
static void test_ms_two_machines(void)
{
#define MS_BOTH(INNER, OUTER)                                                                                             \
    "--! lnvl 1\n{ Column; { Panel; id = \"p\"; { Text; id = \"t\"; };\n    machine = { states = { a = { " INNER " }; }; }; };\n" \
    "  machine = { states = { b = { " OUTER " }; }; };\n}\n"
    static const MsCase_ CASES[] = {
        { MS_BOTH("[\"t.opacity\"] = 1", "[\"p.opacity\"] = 1"), NULL, NULL, NULL },
        { MS_BOTH("[\"self.opacity\"] = 1", "[\"p.opacity\"] = 1"), "LNVL3014", "one property has one machine", "[\"p.opacity\"]" },
        { MS_BOTH("[\"t.opacity\"] = 1", "[\"t.opacity\"] = 1"), "LNVL3014", "one property has one machine", "[\"t.opacity\"]" },
    };
    uint32_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(CASES); ++i) ms_check_(&CASES[i], i);
}

/* ==== The .lnvlb ============================================================================= */

/* One of everything. */
static const char MS_ALL[] = MS_PAGE(
    "{ initial = \"two\";\n"
    "  states = { one = { [\"p.opacity\"] = bind \"m.much\"; [\"t.text\"] = tr \"hello\"; onEnter = \"in\"; onLeave = cmd \"app.out\"; };\n"
    "             two = { [\"p.background\"] = \"#336699\"; play = { { [\"p.scale\"] = { { at = 0; value = 1; }, { at = 0.2; value = 1.2; }, { at = 1; value = 1; } }; duration = 300; times = 2; easing = \"easeIn\"; };\n"
    "                                                             { [\"p.rotate\"] = { 0, 360 }; duration = 900; loop = true; delay = 5; essential = true; }; }; }; };\n"
    "  transitions = { { from = \"one\"; to = \"two\"; when = bind \"m.on and m.much > 1\"; is = \":hover\"; duration = 70; [\"p.opacity\"] = { delay = 9; }; };\n"
    "                  { from = \"two\"; to = \"one\"; on = \"back\"; after = \"played\"; }; { from = \"two\"; to = \"one\"; after = 600; }; };\n"
    "  timing = { spring = { ratio = 0.7; stiffness = 150; }; [\"p.scale\"] = { duration = 40; easing = { cubicBezier = { 0.1, 0.2, 0.3, 1 } }; }; };\n"
    "}");

static void ms_put32_(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t ms_get32_(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* Where the section is: its entry in the table, or 0. */
static size_t ms_section_(const uint8_t *bin, const char *name)
{
    const uint32_t count = (uint32_t)bin[30] | (uint32_t)bin[31] << 8;
    uint32_t i;
    for (i = 0u; i < count; ++i) {
        if (memcmp(bin + 64u + (size_t)i * 16u, name, 4u) == 0) return 64u + (size_t)i * 16u;
    }
    return 0u;
}

static LnvResult ms_decode_(uint8_t *bin, size_t len, LnvlSemaDoc **out)
{
    char why[256];
    ms_put32_(bin + 24, 0u);
    ms_put32_(bin + 24, lnvl_crc32c(bin, len));
    return lnvl_binary_decode(bin, len, lnv_default_allocator(), out, why, sizeof(why));
}

static bool ms_time_ok_(int64_t ns) { return ns >= 0 && ns <= 1000000000000000LL; }
static bool ms_timing_ok_(const LnvlSemaMachTiming *t) { return ms_time_ok_(t->delay_ns) && ms_time_ok_(t->duration_ns); }

/* What the runtime does not look at again. */
static bool ms_sound_(const LnvlSemaDoc *d)
{
    uint32_t m, i, k;
    for (m = 0u; m < d->machine_count; ++m) {
        const LnvlSemaMachine *sm = &d->machines[m];
        if (sm->initial >= sm->state_count || !ms_timing_ok_(&sm->timing)) return false;
        for (i = 0u; i < sm->part_count; ++i) {
            if (!ms_timing_ok_(&d->mach_part_timings[sm->part_start + i].timing)) return false;
        }
        for (i = 0u; i < sm->state_count; ++i) {
            const LnvlSemaMachState *s = &d->mach_states[sm->state_start + i];
            for (k = 0u; k < s->play_count; ++k) {
                const LnvlSemaMachPlay *p = &d->mach_plays[s->play_start + k];
                if (!ms_time_ok_(p->delay_ns) || !ms_time_ok_(p->duration_ns) || p->duration_ns == 0 || p->key_count < 2u || p->essential > 1u) return false;
            }
            for (k = 0u; k < s->set_count; ++k) {
                const LnvlSemaMachSet *e = &d->mach_sets[s->set_start + k];
                if (e->input != LNVL_SEMA_MACH_NONE &&
                    (e->input >= sm->input_count || d->mach_inputs[sm->input_start + e->input].kind != LNVL_MACH_INPUT_VALUE ||
                     d->syms[d->mach_inputs[sm->input_start + e->input].sym_prop].vtype != d->syms[e->sym_prop].vtype)) return false;
            }
        }
        for (i = 0u; i < sm->go_count; ++i) {
            const LnvlSemaMachGo *g = &d->mach_gos[sm->go_start + i];
            if ((g->from != LNVL_SEMA_MACH_NONE && g->from >= sm->state_count) || g->to >= sm->state_count || !ms_timing_ok_(&g->timing)) return false;
            if (g->on_input != LNVL_SEMA_MACH_NONE &&
                (g->on_input >= sm->input_count || d->mach_inputs[sm->input_start + g->on_input].kind != LNVL_MACH_INPUT_TRIGGER)) return false;
            if (g->when_input != LNVL_SEMA_MACH_NONE &&
                (g->when_input >= sm->input_count || d->mach_inputs[sm->input_start + g->when_input].kind != LNVL_MACH_INPUT_CONDITION)) return false;
        }
    }
    return true;
}

static void test_ms_binary(void)
{
    const LnvAllocator *al = lnv_default_allocator();
    LnvlSemaDoc *doc = NULL, *back = NULL;
    LnvlSemaDiagList *diags = NULL;
    uint8_t *bin = NULL, *again = NULL, *bad;
    size_t len = 0u, again_len = 0u, entry, at;
    uint32_t start, size, taken = 0u, refused = 0u, k;
    {
        const MsCase_ all = { MS_ALL, NULL, NULL, NULL };
        ms_check_(&all, 0u);
    }
    LNV_REQUIRE(ms_read_(al, MS_ALL, &doc, &diags) == LNV_OK);
    LNV_CHECK_EQ_INT(doc->machine_count, 1);
    LNV_REQUIRE(lnvl_binary_encode(doc, true, al, &bin, &len) == LNV_OK);
    LNV_REQUIRE(ms_decode_(bin, len, &back) == LNV_OK);
    LNV_CHECK_EQ_INT(back->machine_count, 1);
    LNV_CHECK_EQ_INT(back->machines[0].state_count, 2);
    LNV_CHECK_EQ_INT(back->machines[0].go_count, 3);
    LNV_CHECK_EQ_INT(back->machines[0].initial, 1);
    LNV_REQUIRE(lnvl_binary_encode(back, true, al, &again, &again_len) == LNV_OK);
    LNV_CHECK(again_len == len && memcmp(bin, again, len) == 0);
    lnvl_sema_doc_destroy(back);
    lnv_free(al, again, again_len, 1u);

    /* The runtime believes what the decoder has let through. Every byte of it, changed. */
    entry = ms_section_(bin, "MACH");
    LNV_REQUIRE(entry != 0u);
    start = ms_get32_(bin + entry + 8u);
    size = ms_get32_(bin + entry + 12u);
    LNV_REQUIRE(size > 200u && (size_t)start + size <= len);
    bad = (uint8_t *)malloc(len);
    LNV_REQUIRE(bad != NULL);
    for (at = start; at < (size_t)start + size; ++at) {
        static const uint8_t WITH[] = { 0x01u, 0x80u, 0xFFu };
        for (k = 0u; k < 3u; ++k) {
            LnvResult r;
            memcpy(bad, bin, len);
            bad[at] ^= WITH[k];
            back = NULL;
            r = ms_decode_(bad, len, &back);
            LNV_CHECK(r == LNV_OK || (r == LNV_ERR_INVALID_DATA && back == NULL));
            LNV_CHECK(back == NULL || ms_sound_(back));
            if (r == LNV_OK) taken++;
            else refused++;
            lnvl_sema_doc_destroy(back);
        }
    }
    LNV_CHECK(refused > taken);          /* most of it are counts and places in other tables */

    /* Too long, too short, not there. */
    memcpy(bad, bin, len);
    ms_put32_(bad + entry + 12u, size - 4u);
    LNV_CHECK_EQ_INT(ms_decode_(bad, len, &back), LNV_ERR_INVALID_DATA);
    memcpy(bad, bin, len);
    memcpy(bad + entry, "XACH", 4u);
    LNV_CHECK(ms_decode_(bad, len, &back) != LNV_OK);
    free(bad);
    lnv_free(al, bin, len, 1u);
    lnvl_sema_diag_list_destroy(diags);
    lnvl_sema_doc_destroy(doc);

    /* A layout without one has no such section: an older reader reads it. */
    doc = NULL;
    diags = NULL;
    LNV_REQUIRE(ms_read_(al, "--! lnvl 1\n{ Column; }", &doc, &diags) == LNV_OK);
    LNV_REQUIRE(lnvl_binary_encode(doc, true, al, &bin, &len) == LNV_OK);
    LNV_CHECK(ms_section_(bin, "MACH") == 0u);
    lnv_free(al, bin, len, 1u);
    lnvl_sema_diag_list_destroy(diags);
    lnvl_sema_doc_destroy(doc);
}

static void test_ms_binary_all_sections(void)
{
    static const char src[] =
        "--! lnvl 1\n"
        "{ Library;\n"
        "  { StyleSheet; rules = { Text = { opacity = 0.8; }; }; };\n"
        "  { Component;\n"
        "    name = \"Card\";\n"
        "    { Column;\n"
        "      id = \"root\";\n"
        "      { Text; id = \"t\"; text = bind \"m.title\"; };\n"
        "      { Image; source = res \"res://icon.png\"; accessibleName = \"Icon\"; };\n"
        "      machine = {\n"
        "        states = { one = { [\"t.opacity\"] = 1; }; two = { [\"t.opacity\"] = 0; }; };\n"
        "        transitions = { { from = \"one\"; to = \"two\"; on = \"go\"; }; { from = \"two\"; to = \"one\"; on = \"back\"; }; };\n"
        "      };\n"
        "    };\n"
        "  };\n"
        "}\n";
    LnvTrackingAllocator tr;
    LnvlSemaDoc *doc = NULL, *back = NULL;
    LnvlSemaDiagList *diags = NULL;
    uint8_t *bin = NULL;
    size_t len = 0u;
    LnvAllocStats st;

    LNV_REQUIRE(lnv_tracking_allocator_init(&tr, NULL) == LNV_OK);
    LNV_REQUIRE(ms_read_(&tr.iface, src, &doc, &diags) == LNV_OK);
    LNV_CHECK_EQ_INT(diags != NULL ? (int)diags->count : 0, 0);
    LNV_REQUIRE(doc->bcod_count > 0u && doc->node_count > 0u && doc->comp_count > 0u &&
                doc->style_count > 0u && doc->machine_count > 0u && doc->res_count > 0u && doc->has_debug);
    LNV_REQUIRE(lnvl_binary_encode(doc, false, &tr.iface, &bin, &len) == LNV_OK);
    LNV_CHECK(ms_section_(bin, "STRT") != 0u);
    LNV_CHECK(ms_section_(bin, "SYMT") != 0u);
    LNV_CHECK(ms_section_(bin, "VALP") != 0u);
    LNV_CHECK(ms_section_(bin, "BCOD") != 0u);
    LNV_CHECK(ms_section_(bin, "NODE") != 0u);
    LNV_CHECK(ms_section_(bin, "COMP") != 0u);
    LNV_CHECK(ms_section_(bin, "STYL") != 0u);
    LNV_CHECK(ms_section_(bin, "MACH") != 0u);
    LNV_CHECK(ms_section_(bin, "RESR") != 0u);
    LNV_CHECK(ms_section_(bin, "DBUG") != 0u);
    LNV_REQUIRE(lnvl_binary_decode(bin, len, &tr.iface, &back, NULL, 0u) == LNV_OK);
    LNV_CHECK_EQ_INT(back->machine_count, 1);
    LNV_CHECK_EQ_INT(back->res_count, 1);
    LNV_CHECK(back->has_debug);
    lnvl_sema_doc_destroy(back);
    lnv_free(&tr.iface, bin, len, 1u);
    lnvl_sema_diag_list_destroy(diags);
    lnvl_sema_doc_destroy(doc);
    lnv_tracking_allocator_stats(&tr, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

/* ==== No Memory ============================================================================== */

typedef struct MsAlloc_ {
    int64_t left, live;
    bool    failed;
} MsAlloc_;

static void *ms_alloc_(void *user, size_t size, size_t align)
{
    MsAlloc_ *a = (MsAlloc_ *)user;
    void *p;
    if (a->left == 0) {
        a->failed = true;
        return NULL;
    }
    if (a->left > 0) a->left--;
    p = lnv_alloc(lnv_default_allocator(), size, align);
    if (p != NULL) a->live++;
    return p;
}

static void *ms_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    MsAlloc_ *a = (MsAlloc_ *)user;
    void *p;
    if (a->left == 0) {
        a->failed = true;
        return NULL;
    }
    if (a->left > 0) a->left--;
    p = lnv_realloc(lnv_default_allocator(), ptr, old_size, new_size, align);
    if (p != NULL && ptr == NULL) a->live++;
    return p;
}

static void ms_free_(void *user, void *ptr, size_t size, size_t align)
{
    if (ptr != NULL) ((MsAlloc_ *)user)->live--;
    lnv_free(lnv_default_allocator(), ptr, size, align);
}

static void test_ms_out_of_memory(void)
{
    LnvAllocator al = lnv_allocator_init();
    MsAlloc_ a;
    uint8_t *bin = NULL;
    size_t len = 0u;
    int64_t at;
    uint32_t what;
    memset(&a, 0, sizeof(a));
    al.alloc = ms_alloc_;
    al.realloc = ms_realloc_;
    al.free = ms_free_;
    al.user = &a;
    for (what = 0u; what < 2u; ++what) {
        bool done = false;
        for (at = 0; at < 2000 && !done; ++at) {
            LnvlSemaDoc *doc = NULL;
            LnvlSemaDiagList *diags = NULL;
            LnvResult r;
            a.left = at;
            a.failed = false;
            if (what == 0u) {
                r = ms_read_(&al, MS_ALL, &doc, &diags);
                if (r == LNV_OK) r = lnvl_binary_encode(doc, true, &al, &bin, &len);
            } else {
                r = lnvl_binary_decode(bin, len, &al, &doc, NULL, 0u);
            }
            a.left = -1;
            done = !a.failed;
            LNV_CHECK_EQ_INT(r, done ? LNV_OK : LNV_ERR_OUT_OF_MEMORY);
            LNV_CHECK(r == LNV_OK || what == 1u || doc == NULL || doc->machine_count <= 1u);
            lnvl_sema_diag_list_destroy(diags);
            lnvl_sema_doc_destroy(doc);
            LNV_CHECK_EQ_INT(a.live, what == 0u && !done ? 0 : 1);
        }
        LNV_CHECK(done && at > 20);
    }
    lnv_free(&al, bin, len, 1u);
    LNV_CHECK_EQ_INT(a.live, 0);
}

LNV_TEST_SUITE(layout_machine_sema) = {
    { "layout.sema.machine.diagnostics", test_ms_diagnostics },
    { "layout.sema.machine.two_machines", test_ms_two_machines },
    { "layout.sema.machine.binary", test_ms_binary },
    { "layout.sema.machine.binary_all_sections", test_ms_binary_all_sections },
    { "layout.sema.machine.out_of_memory", test_ms_out_of_memory },
};
LNV_TEST_SUITE_COUNT(layout_machine_sema);
