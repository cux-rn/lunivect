/*
 * Tests: the text a soft keyboard works on (T7-IOS-01, RFC-0025 §5). A model of the control applies every event to a text of its own, as
 * TextField and TextArea do; it has to be the same text as the keyboard's after each edit. On the host backend, so they run everywhere.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"
#include "mobile_text.h"

#include <stdio.h>
#include <string.h>

#define NI "\xE4\xBD\xA0"            /* 3 bytes, 1 unit */
#define HAO "\xE5\xA5\xBD"
#define E_ACUTE "\xC3\xA9"           /* 2 bytes, 1 unit */
#define SMILE "\xF0\x9F\x98\x80"     /* 4 bytes, 2 units */

#define MT_TEXT(got, want)                                                                                                           \
    do {                                                                                                                             \
        const char *const mt_got_ = (got);                                                                                           \
        if (strcmp(mt_got_, want) != 0) lnv_test_failf(__FILE__, __LINE__, "%s is \"%s\", not \"%s\"", #got, mt_got_, want);         \
    } while (0)

typedef struct Mt {
    LnvContext *ctx;
    LnvPlatform *p;
    LnvPlatformWindow *w;
    uint32_t id;
    int64_t ns;
    LnvMobileText_ t;
    /* The application's side. */
    char text[LNV_MOBILE_TEXT_MAX_ + 1u];
    uint32_t len, sel_start, sel_end;
    int32_t comp_start, comp_end;
    char composed[256];                /* without a mirror */
    uint32_t events;
} Mt;

static LnvResult mt_host_input(void *user, uint32_t window_id, bool enabled, LnvRect caret)
{
    LNV_UNUSED(user);
    LNV_UNUSED(window_id);
    LNV_UNUSED(enabled);
    LNV_UNUSED(caret);
    return LNV_OK;
}

static const LnvLogSink *mt_log_;      /* for the next one that is opened */

static bool mt_open(Mt *m)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    LnvPlatformHostServices host = lnv_platform_host_services_init();
    LnvEvent ev;
    memset(m, 0, sizeof(*m));
    host.set_text_input = mt_host_input;
    cd.log = mt_log_;
    if (lnv_context_create(&cd, &m->ctx) != LNV_OK) return false;
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    pd.host = &host;
    if (lnv_platform_create(m->ctx, &pd, &m->p) != LNV_OK) return false;
    wd.host_surface.kind = LNV_NATIVE_SURFACE_UIKIT;
    wd.host_surface.window = m;
    if (lnv_platform_window_create(m->p, &wd, &m->w) != LNV_OK) return false;
    m->id = lnv_platform_window_id(m->w);
    if (lnv_platform_window_set_text_input(m->w, true, lnv_rect(0.0f, 0.0f, 1.0f, 1.0f)) != LNV_OK) return false;      /* or no event */
    m->ns = lnv_time_now_ns();
    while (lnv_platform_poll_event(m->p, &ev)) {}
    lnv_mobile_text_close_(&m->t);
    return true;
}

static void mt_close(Mt *m)
{
    lnv_platform_window_destroy(m->w);
    lnv_platform_destroy(m->p);
    lnv_context_destroy(m->ctx);
}

/* The control has this text and this selection, and says so. */
static bool mt_say(Mt *m, LnvTextInputKind kind, uint64_t revision, const char *text, uint32_t sel_start, uint32_t sel_end)
{
    LnvTextInputConfig cfg = lnv_text_input_config_default();
    bool tell;
    cfg.enabled = true;
    cfg.kind = kind;
    cfg.revision = revision;
    cfg.mirror_utf8 = text;
    cfg.mirror_len = (uint32_t)strlen(text);
    cfg.selection_start = sel_start;
    cfg.selection_end = sel_end;
    cfg.composing_start = cfg.composing_end = -1;
    tell = lnv_mobile_text_take_(&m->t, &cfg);
    m->t.open = true;
    memcpy(m->text, text, strlen(text) + 1u);
    m->len = (uint32_t)strlen(text);
    m->sel_start = sel_start;
    m->sel_end = sel_end;
    m->comp_start = m->comp_end = -1;
    return tell;
}

static void mt_splice(Mt *m, uint32_t start, uint32_t end, const char *text)
{
    const uint32_t len = (uint32_t)strlen(text);
    LNV_REQUIRE(m->len - (end - start) + len <= LNV_MOBILE_TEXT_MAX_);
    memmove(m->text + start + len, m->text + end, m->len - end + 1u);
    memcpy(m->text + start, text, len);
    m->len = m->len - (end - start) + len;
}

/* Give the application its events; false if one of them makes no sense. */
static bool mt_hear(Mt *m)
{
    LnvEvent ev;
    while (lnv_platform_poll_event(m->p, &ev)) {
        m->events += 1u;
        if (ev.window_id != m->id || ev.timestamp_ns != m->ns) return false;
        if (ev.type == LNV_EVENT_TEXT_REPLACE) {
            const LnvTextReplaceEventData *r = &ev.u.text_replace;
            const uint32_t len = m->len - (r->replace_end - r->replace_start) + (uint32_t)strlen(r->text);
            if (r->revision != m->t.revision || r->replace_start > r->replace_end || r->replace_end > m->len) return false;
            if (r->selection_start > r->selection_end || r->selection_end > len) return false;
            if ((r->composing_start < 0) != (r->composing_end < 0) || r->composing_start > r->composing_end || r->composing_end > (int32_t)len) {
                return false;
            }
            mt_splice(m, r->replace_start, r->replace_end, r->text);
            m->sel_start = r->selection_start;
            m->sel_end = r->selection_end;
            m->comp_start = r->composing_start;
            m->comp_end = r->composing_end;
        } else if (ev.type == LNV_EVENT_TEXT_EDITING) {
            if (strlen(ev.u.editing.text) >= sizeof(m->composed) || ev.u.editing.cursor != (int32_t)strlen(ev.u.editing.text)) return false;
            memcpy(m->composed, ev.u.editing.text, strlen(ev.u.editing.text) + 1u);
        } else if (ev.type == LNV_EVENT_TEXT_INPUT) {
            if (m->composed[0] != '\0') return false;      /* a control would still show it */
            mt_splice(m, m->len, m->len, ev.u.text.text);
        } else {
            return false;
        }
    }
    return true;
}

static bool mt_same(const Mt *m)
{
    return m->len == m->t.len && memcmp(m->text, m->t.text, m->len + 1u) == 0 && m->sel_start == m->t.sel_start && m->sel_end == m->t.sel_end &&
           m->comp_start == m->t.comp_start && m->comp_end == m->t.comp_end;
}

/* After an edit: the application has this text, the selection and what is composed are these (bytes). */
#define MT_IS(want, s0, s1, c0, c1)                                                                                                  \
    do {                                                                                                                             \
        LNV_CHECK(mt_hear(&m));                                                                                                      \
        LNV_CHECK(mt_same(&m));                                                                                                      \
        MT_TEXT(m.text, want);                                                                                              \
        LNV_CHECK(m.sel_start == (uint32_t)(s0) && m.sel_end == (uint32_t)(s1) && m.comp_start == (c0) && m.comp_end == (c1));       \
    } while (0)

#define MT_INSERT(s) lnv_mobile_text_insert_(m.p, m.id, &m.t, m.ns, s, strlen(s))
#define MT_MARK(s, a, b) lnv_mobile_text_mark_(m.p, m.id, &m.t, m.ns, s, strlen(s), a, b)
#define MT_UNMARK() lnv_mobile_text_unmark_(m.p, m.id, &m.t, m.ns)
#define MT_REPLACE(a, b, s) lnv_mobile_text_replace_(m.p, m.id, &m.t, m.ns, a, b, s, strlen(s))
#define MT_SELECT(a, b) lnv_mobile_text_select_(m.p, m.id, &m.t, m.ns, a, b)

static void test_positions(void)
{
    static const char k[] = "a" SMILE NI;
    static const char k_bad[] = "\x80\xE4\xBD" "b\xF8\xF0\x9F";      /* no character begins in these */
    LNV_CHECK_EQ_U64(lnv_mobile_utf16_to_utf8_(k, 8u, -3), 0u);
    LNV_CHECK_EQ_U64(lnv_mobile_utf16_to_utf8_(k, 8u, 2), 1u);
    LNV_CHECK_EQ_U64(lnv_mobile_utf16_to_utf8_(k, 8u, 3), 5u);
    LNV_CHECK_EQ_U64(lnv_mobile_utf16_to_utf8_(k, 8u, INT32_MAX), 8u);
    LNV_CHECK_EQ_INT(lnv_mobile_utf8_to_utf16_(k, 8u, 5u), 3);
    LNV_CHECK_EQ_INT(lnv_mobile_utf8_to_utf16_(k, 8u, UINT32_MAX), 4);
    LNV_CHECK_EQ_U64(lnv_mobile_utf16_to_utf8_(NULL, 0u, 4), 0u);
    LNV_CHECK_EQ_INT(lnv_mobile_utf8_to_utf16_(NULL, 0u, 4u), 0);
    LNV_CHECK_EQ_INT(lnv_mobile_utf8_to_utf16_(k_bad, 7u, 7u), 7);
    LNV_CHECK_EQ_U64(lnv_mobile_utf16_to_utf8_(k_bad, 7u, 7), 7u);
}

/* Pinyin, a correction, the keyboard's own cursor: what each is as an event. */
static void test_edits(void)
{
    Mt m;
    LnvEvent ev;
    LNV_REQUIRE(mt_open(&m));
    LNV_CHECK(mt_say(&m, LNV_TEXT_INPUT_DEFAULT, 5u, "ab", 1u, 1u));

    LNV_CHECK(MT_MARK("n", 1, 1));
    MT_IS("anb", 2, 2, 1, 2);
    LNV_CHECK(MT_MARK("ni", 2, 2));
    LNV_REQUIRE(lnv_platform_poll_event(m.p, &ev) && ev.type == LNV_EVENT_TEXT_REPLACE);
    MT_TEXT(ev.u.text_replace.text, "i");           /* one letter more is one letter, not the word again */
    LNV_CHECK(ev.u.text_replace.replace_start == 2u && ev.u.text_replace.replace_end == 2u && ev.u.text_replace.revision == 5u);
    mt_splice(&m, 2u, 2u, "i");
    LNV_CHECK(!MT_MARK("ni", 2, 2));                         /* the same again: nothing */
    LNV_CHECK(MT_MARK("ni", 0, 1));
    MT_IS("anib", 1, 2, 1, 3);
    LNV_CHECK(MT_INSERT(NI));
    MT_IS("a" NI "b", 4, 4, -1, -1);
    LNV_CHECK(MT_MARK("ha", 2, 2));
    LNV_CHECK(MT_UNMARK());
    MT_IS("a" NI "hab", 6, 6, -1, -1);
    LNV_CHECK(!MT_UNMARK());
    LNV_CHECK(MT_REPLACE(2, 4, HAO));                        /* chosen from the bar above the keys */
    MT_IS("a" NI HAO "b", 7, 7, -1, -1);

    LNV_CHECK(MT_REPLACE(0, 1, SMILE));                      /* in front of the caret, which stays between the same characters */
    MT_IS(SMILE NI HAO "b", 10, 10, -1, -1);
    LNV_CHECK(MT_REPLACE(0, 2, ""));                         /* a pair is deleted as one */
    MT_IS(NI HAO "b", 6, 6, -1, -1);
    LNV_CHECK(MT_REPLACE(3, 3, "c"));                        /* behind it */
    MT_IS(NI HAO "bc", 6, 6, -1, -1);
    LNV_CHECK(!MT_REPLACE(1, 1, ""));

    LNV_CHECK(MT_SELECT(2, 0));
    MT_IS(NI HAO "bc", 0, 6, -1, -1);
    LNV_CHECK(!MT_SELECT(0, 2));
    LNV_CHECK(MT_MARK("x", 1, 1));                           /* instead of the selection */
    MT_IS("xbc", 1, 1, 0, 1);
    LNV_CHECK(MT_MARK("", 0, 0));                            /* given up */
    MT_IS("bc", 0, 0, -1, -1);
    LNV_CHECK(!MT_MARK("", 0, 0));
    LNV_CHECK(!MT_INSERT(""));
    LNV_CHECK(lnv_mobile_text_insert_(m.p, m.id, &m.t, m.ns, "q\0r", 3u));      /* an event ends at a NUL, so the edit does */
    MT_IS("qbc", 1, 1, -1, -1);
    mt_close(&m);
}

/* An edit in, around and across what is composed. */
static void test_composed(void)
{
    static const struct {
        int32_t from, to;
        const char *text, *want;
        uint32_t caret;
        int32_t c0, c1;
    } k[] = {
        {1, 2, "XY", "aXYcdef", 5u, 3, 5},      /* in front of it */
        {3, 4, "", "abcef", 3u, 2, 3},          /* the last letter of it */
        {2, 4, "", "abef", 2u, -1, -1},         /* all of it */
        {2, 3, "XY", "abXYdef", 5u, 2, 5},
        {4, 6, "", "abcd", 4u, 2, 4},           /* behind it */
        {1, 3, "X", "aXdef", 3u, -1, -1},       /* across its beginning */
        {3, 5, "X", "abcXf", 4u, -1, -1},       /* across its end */
    };
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(k); ++i) {
        Mt m;
        LNV_REQUIRE(mt_open(&m));
        (void)mt_say(&m, LNV_TEXT_INPUT_DEFAULT, 1u, "abef", 2u, 2u);
        LNV_CHECK(MT_MARK("cd", 2, 2));
        MT_IS("abcdef", 4, 4, 2, 4);
        LNV_CHECK(MT_REPLACE(k[i].from, k[i].to, k[i].text));
        MT_IS(k[i].want, k[i].caret, k[i].caret, k[i].c0, k[i].c1);
        mt_close(&m);
    }
}

static uint32_t mt_next(uint32_t *s, uint32_t below)
{
    *s = *s * 1664525u + 1013904223u;
    return (*s >> 8) % below;
}

/* Whatever a keyboard does, the application has the same text afterwards, and positions between characters. */
static void test_any_edits(void)
{
    static const char *const k_piece[] = {"a", "b", " ", E_ACUTE, NI, HAO, SMILE, "\r\n", "ab" NI SMILE, "", "the same word"};
    uint32_t seed = 20261230u, i, told = 0u;
    Mt m;
    LNV_REQUIRE(mt_open(&m));
    (void)mt_say(&m, LNV_TEXT_INPUT_DEFAULT, 9u, "", 0u, 0u);
    for (i = 0u; i < 20000u; ++i) {
        const int32_t units = lnv_mobile_utf8_to_utf16_(m.t.text, m.t.len, m.t.len);
        const int32_t a = (int32_t)mt_next(&seed, (uint32_t)units + 3u) - 1, b = (int32_t)mt_next(&seed, (uint32_t)units + 3u) - 1;
        const char *s = k_piece[mt_next(&seed, LNV_ARRAY_COUNT(k_piece))];
        const uint32_t before = m.events;
        bool did;
        switch (mt_next(&seed, 7u)) {
        case 0u: did = MT_INSERT(s); break;
        case 1u:
        case 2u: did = MT_MARK(s, a, b); break;
        case 3u: did = MT_UNMARK(); break;
        case 4u: did = MT_REPLACE(a, m.t.len > 200u ? units : a + 2, m.t.len > 200u ? "" : s); break;
        case 5u: did = MT_SELECT(a, b); break;
        default: {
            char now[LNV_MOBILE_TEXT_MAX_ + 1u];                    /* as Android says it: all of the text */
            const uint32_t at = lnv_mobile_utf16_to_utf8_(m.t.text, m.t.len, a), n = (uint32_t)strlen(s);
            memcpy(now, m.t.text, at);
            memcpy(now + at, s, n);
            memcpy(now + at + n, m.t.text + at, m.t.len - at);
            did = lnv_mobile_text_becomes_(m.p, m.id, &m.t, m.ns, now, m.t.len + n, at + n, at, -1, -1);
            break;
        }
        }
        if (!mt_hear(&m) || !mt_same(&m) || (m.events != before) != did || !lnv_utf8_validate(m.t.text, m.t.len, NULL) ||
            !lnv_utf8_validate(m.t.text, m.t.sel_start, NULL) || !lnv_utf8_validate(m.t.text, m.t.sel_end, NULL) ||
            (m.t.comp_start >= 0 && !lnv_utf8_validate(m.t.text, (size_t)m.t.comp_start, NULL))) {
            lnv_test_failf(__FILE__, __LINE__, "step %u", i);
            break;
        }
        told += did ? 1u : 0u;
    }
    LNV_CHECK(told > 10000u);
    mt_close(&m);
}

/* A control without a mirror: what is composed is shown, and becomes final once, even if it does not change then. */
static void test_plain(void)
{
    LnvTextInputConfig cfg = lnv_text_input_config_default();
    Mt m;
    LNV_REQUIRE(mt_open(&m));
    cfg.enabled = true;
    (void)lnv_mobile_text_take_(&m.t, &cfg);
    m.t.open = true;
    LNV_CHECK(!m.t.mirrored);

    LNV_CHECK(MT_MARK("n", 1, 1) && MT_MARK("ni", 2, 2) && mt_hear(&m));
    MT_TEXT(m.composed, "ni");
    MT_TEXT(m.text, "");
    LNV_CHECK(MT_INSERT(NI) && mt_hear(&m));
    MT_TEXT(m.composed, "");
    MT_TEXT(m.text, NI);
    LNV_CHECK(MT_MARK("hi", 2, 2) && MT_UNMARK() && mt_hear(&m));      /* final as it is */
    MT_TEXT(m.composed, "");
    MT_TEXT(m.text, NI "hi");
    /* Android composes a word letter by letter and ends it with the space. */
    LNV_CHECK(lnv_mobile_text_becomes_(m.p, m.id, &m.t, m.ns, NI "hiyo", 7u, 7u, 7u, 5, 7));
    LNV_CHECK(lnv_mobile_text_becomes_(m.p, m.id, &m.t, m.ns, NI "hiyo ", 8u, 8u, 8u, -1, -1) && mt_hear(&m));
    MT_TEXT(m.text, NI "hiyo ");
    /* Half of it is final, the rest goes on. */
    LNV_CHECK(MT_MARK("kana", 4, 4));
    LNV_CHECK(lnv_mobile_text_becomes_(m.p, m.id, &m.t, m.ns, NI "hiyo KAna", 12u, 12u, 12u, 10, 12) && mt_hear(&m));
    MT_TEXT(m.text, NI "hiyo KA");
    MT_TEXT(m.composed, "na");
    LNV_CHECK(MT_MARK("", 0, 0) && mt_hear(&m));                       /* given up */
    MT_TEXT(m.composed, "");
    /* A word that is final is composed again: it is not said twice. */
    LNV_CHECK(lnv_mobile_text_becomes_(m.p, m.id, &m.t, m.ns, NI "hiyo KA", 10u, 10u, 10u, 8, 10));
    LNV_CHECK(lnv_mobile_text_becomes_(m.p, m.id, &m.t, m.ns, NI "hiyo KAx", 11u, 11u, 11u, 8, 11));
    LNV_CHECK(lnv_mobile_text_becomes_(m.p, m.id, &m.t, m.ns, NI "hiyo KAx", 11u, 11u, 11u, -1, -1) && mt_hear(&m));
    MT_TEXT(m.text, NI "hiyo KAx");
    MT_TEXT(m.composed, "");
    LNV_CHECK(MT_SELECT(0, 1) && !MT_SELECT(1, 0) && mt_hear(&m));
    mt_close(&m);
}

/* What a keyboard takes away that a control without a mirror has as final (KI-2115). */
static void test_plain_deleted(void)
{
    static const struct { const char *before, *after; uint32_t gone; } k_all[] = {
        {"123", "12", 1u}, {"123", "", 3u}, {"1234", "14", 2u}, {"12", "123", 0u}, {"12", "12", 0u}, {"12", "3", 0u}, {"", "", 0u},
        {NI "a", "a", 1u}, {"a\xCC\x81", "", 1u}, {"xa\xCC\x81", "xa", 1u},                                    /* an accent: with its letter, and alone */
        {"\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD", "", 1u},                                                        /* a thumb with a colour */
        {"\xF0\x9F\x87\xA8\xF0\x9F\x87\xB3\xF0\x9F\x87\xAF\xF0\x9F\x87\xB5", "", 2u},                      /* two flags */
        {"\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7", "", 1u},             /* a family */
        {"1\xEF\xB8\x8F\xE2\x83\xA3" "2", "2", 1u}};
    LnvTextInputConfig cfg = lnv_text_input_config_default();
    size_t i;
    Mt m;
    LNV_REQUIRE(mt_open(&m));
    cfg.enabled = true;
    for (i = 0u; i < LNV_ARRAY_COUNT(k_all); ++i) {
        const char *b = k_all[i].before, *a = k_all[i].after;
        lnv_mobile_text_close_(&m.t);
        (void)lnv_mobile_text_take_(&m.t, &cfg);
        m.t.open = true;
        if (b[0] != '\0') LNV_CHECK(MT_INSERT(b));
        if (lnv_mobile_text_gone_(&m.t, a, strlen(a)) != k_all[i].gone) {
            lnv_test_failf(__FILE__, __LINE__, "%u: %u characters gone", (unsigned)i, (unsigned)lnv_mobile_text_gone_(&m.t, a, strlen(a)));
        }
    }
    /* What was only composed has never been there: "12", then "ab" composed behind it. */
    lnv_mobile_text_close_(&m.t);
    (void)lnv_mobile_text_take_(&m.t, &cfg);
    m.t.open = true;
    LNV_CHECK(MT_INSERT("12") && MT_MARK("ab", 2, 2));
    LNV_CHECK(lnv_mobile_text_gone_(&m.t, "12a", 3u) == 0u && lnv_mobile_text_gone_(&m.t, "12b", 3u) == 0u && lnv_mobile_text_gone_(&m.t, "12", 2u) == 0u);
    LNV_CHECK(lnv_mobile_text_gone_(&m.t, "1", 1u) == 1u && lnv_mobile_text_gone_(&m.t, "", 0u) == 2u && lnv_mobile_text_gone_(&m.t, "1ab", 3u) == 1u);
    /* One with a mirror hears of it as TEXT_REPLACE. */
    lnv_mobile_text_close_(&m.t);
    cfg.mirror_utf8 = "123";
    cfg.mirror_len = 3u;
    (void)lnv_mobile_text_take_(&m.t, &cfg);
    LNV_CHECK(lnv_mobile_text_gone_(&m.t, "12", 2u) == 0u);
    mt_close(&m);
}

/* The control's mirror of a password has one '*' for a character, so the positions count characters. */
static void test_password(void)
{
    Mt m;
    LnvEvent ev;
    LNV_REQUIRE(mt_open(&m));
    (void)mt_say(&m, LNV_TEXT_INPUT_PASSWORD, 1u, "****", 2u, 2u);
    LNV_CHECK(MT_INSERT(E_ACUTE));
    LNV_REQUIRE(lnv_platform_poll_event(m.p, &ev) && ev.type == LNV_EVENT_TEXT_REPLACE);
    MT_TEXT(ev.u.text_replace.text, E_ACUTE);
    LNV_CHECK(ev.u.text_replace.replace_start == 2u && ev.u.text_replace.replace_end == 2u);
    LNV_CHECK(ev.u.text_replace.selection_start == 3u && ev.u.text_replace.selection_end == 3u);
    LNV_CHECK(MT_MARK(NI "x", 1, 2));
    LNV_REQUIRE(lnv_platform_poll_event(m.p, &ev));
    LNV_CHECK(ev.u.text_replace.replace_start == 3u && ev.u.text_replace.selection_start == 4u && ev.u.text_replace.selection_end == 5u);
    LNV_CHECK(ev.u.text_replace.composing_start == 3 && ev.u.text_replace.composing_end == 5);
    LNV_CHECK(MT_REPLACE(2, 4, ""));                         /* two characters of five bytes */
    LNV_REQUIRE(lnv_platform_poll_event(m.p, &ev));
    LNV_CHECK(ev.u.text_replace.replace_start == 2u && ev.u.text_replace.replace_end == 4u);
    LNV_CHECK(ev.u.text_replace.composing_start == -1 && ev.u.text_replace.selection_start == 2u && ev.u.text_replace.selection_end == 3u);
    lnv_mobile_text_close_(&m.t);
    LNV_CHECK(m.t.text[2] == '\0' && !m.t.open && !m.t.known);
    mt_close(&m);
}

/* A system that reads the password from here gets none to read, and the positions go on being right. */
static void test_password_hidden(void)
{
    Mt m;
    LnvEvent ev;
    uint32_t i;
    LNV_REQUIRE(mt_open(&m));
    (void)mt_say(&m, LNV_TEXT_INPUT_PASSWORD, 1u, "**", 1u, 1u);
    LNV_CHECK(MT_INSERT(E_ACUTE NI SMILE));
    LNV_REQUIRE(lnv_platform_poll_event(m.p, &ev));
    MT_TEXT(ev.u.text_replace.text, E_ACUTE NI SMILE);
    LNV_CHECK_EQ_INT(ev.u.text_replace.selection_end, 4);
    lnv_mobile_text_hide_(&m.t);
    MT_TEXT(m.t.text, "*****");
    LNV_CHECK(m.t.len == 5u && m.t.sel_start == 4u && m.t.sel_end == 4u && m.t.comp_start == -1);
    for (i = m.t.len; i < sizeof(m.t.text); ++i) LNV_REQUIRE(m.t.text[i] == '\0');
    LNV_CHECK(MT_REPLACE(3, 4, ""));                         /* Backspace: the smile, one character for the control */
    LNV_REQUIRE(lnv_platform_poll_event(m.p, &ev));
    LNV_CHECK(ev.u.text_replace.replace_start == 3u && ev.u.text_replace.replace_end == 4u && ev.u.text_replace.selection_start == 3u);
    LNV_CHECK(MT_MARK(NI NI, 1, 2));
    LNV_REQUIRE(lnv_platform_poll_event(m.p, &ev));
    lnv_mobile_text_hide_(&m.t);
    LNV_CHECK(m.t.comp_start == 3 && m.t.comp_end == 5 && m.t.sel_start == 4u && m.t.sel_end == 5u);
    (void)mt_say(&m, LNV_TEXT_INPUT_DEFAULT, 2u, NI, 3u, 3u);
    lnv_mobile_text_hide_(&m.t);
    MT_TEXT(m.t.text, NI);                                   /* no password: as it is */
    mt_close(&m);
}

/* What a system is told before it changes: the same as what then changes. */
static void test_news(void)
{
    LnvTextInputConfig cfg = lnv_text_input_config_default();
    Mt m;
    LNV_REQUIRE(mt_open(&m));
    cfg.enabled = true;
    cfg.revision = 1u;
    cfg.mirror_utf8 = "abc";
    cfg.mirror_len = 3u;
    cfg.selection_start = cfg.selection_end = 3u;
    LNV_CHECK_EQ_INT(lnv_mobile_text_news_(&m.t, &cfg), LNV_MOBILE_NEWS_TEXT_);
    (void)mt_say(&m, LNV_TEXT_INPUT_DEFAULT, 1u, "abc", 3u, 3u);
    LNV_CHECK_EQ_INT(lnv_mobile_text_news_(&m.t, &cfg), LNV_MOBILE_NEWS_NONE_);
    cfg.revision = 2u;                                       /* said again, and nothing is different */
    LNV_CHECK_EQ_INT(lnv_mobile_text_news_(&m.t, &cfg), LNV_MOBILE_NEWS_NONE_);
    cfg.selection_start = 1u;
    LNV_CHECK_EQ_INT(lnv_mobile_text_news_(&m.t, &cfg), LNV_MOBILE_NEWS_SELECTION_);
    cfg.mirror_utf8 = "abd";
    LNV_CHECK_EQ_INT(lnv_mobile_text_news_(&m.t, &cfg), LNV_MOBILE_NEWS_TEXT_);
    cfg.mirror_utf8 = NULL;                                  /* only where the caret is on the screen */
    cfg.mirror_len = 0u;
    cfg.revision = 1u;
    LNV_CHECK_EQ_INT(lnv_mobile_text_news_(&m.t, &cfg), LNV_MOBILE_NEWS_NONE_);
    LNV_CHECK(MT_MARK("x", 1, 1));                           /* it is being composed, and the control has made it final */
    cfg.revision = 2u;
    cfg.mirror_utf8 = "abcx";
    cfg.mirror_len = 4u;
    cfg.selection_start = cfg.selection_end = 4u;
    LNV_CHECK_EQ_INT(lnv_mobile_text_news_(&m.t, &cfg), LNV_MOBILE_NEWS_TEXT_);
    mt_close(&m);
}

/* What the keyboard is told and what not: telling it ends what it composes. */
static void test_session(void)
{
    LnvTextInputConfig cfg = lnv_text_input_config_default();
    Mt m;
    LNV_REQUIRE(mt_open(&m));
    cfg.enabled = true;
    cfg.revision = 3u;
    cfg.caret_dip = lnv_rect(1.0f, 2.0f, 3.0f, 4.0f);
    LNV_CHECK(!lnv_mobile_text_only_caret_(&m.t, &cfg));     /* the first */
    LNV_CHECK(mt_say(&m, LNV_TEXT_INPUT_DEFAULT, 3u, "abc", 3u, 1u));
    LNV_CHECK(m.t.sel_start == 1u && m.t.sel_end == 3u);
    LNV_CHECK(lnv_mobile_text_only_caret_(&m.t, &cfg) && m.t.caret.x == 1.0f);      /* the control has moved */
    LNV_CHECK(!mt_say(&m, LNV_TEXT_INPUT_DEFAULT, 3u, "abc", 1u, 3u));              /* the same once more */
    LNV_CHECK(MT_INSERT("z") && mt_hear(&m) && mt_same(&m));
    cfg.revision = 4u;
    LNV_CHECK(!lnv_mobile_text_only_caret_(&m.t, &cfg));     /* the control has changed something itself */
    LNV_CHECK(mt_say(&m, LNV_TEXT_INPUT_DEFAULT, 4u, "azz", 3u, 3u));
    LNV_CHECK(MT_INSERT("!") && mt_hear(&m) && mt_same(&m));
    /* Positions behind the end, from a control that is wrong. */
    LNV_CHECK(mt_say(&m, LNV_TEXT_INPUT_DEFAULT, 5u, "ab", 9u, 9u));
    LNV_CHECK(m.t.sel_start == 2u && m.t.sel_end == 2u);
    cfg.revision = 6u;
    cfg.mirror_utf8 = "ab";
    cfg.mirror_len = 2u;
    cfg.composing_start = 1;
    cfg.composing_end = 9;
    LNV_CHECK(lnv_mobile_text_take_(&m.t, &cfg) && m.t.comp_start == 1 && m.t.comp_end == 2);
    lnv_mobile_text_close_(&m.t);
    LNV_CHECK(!lnv_mobile_text_only_caret_(&m.t, &cfg) && lnv_mobile_text_take_(&m.t, &cfg));
    mt_close(&m);
}

/* More than there is room for: nothing happens to the text, at whatever place. */
static void test_full(void)
{
    static char big[LNV_MOBILE_TEXT_MAX_ + 2u];
    Mt m;
    LNV_REQUIRE(mt_open(&m));
    memset(big, 'x', sizeof(big) - 1u);
    (void)mt_say(&m, LNV_TEXT_INPUT_DEFAULT, 1u, "ab", 1u, 1u);
    LNV_CHECK(!lnv_mobile_text_insert_(m.p, m.id, &m.t, m.ns, big, LNV_MOBILE_TEXT_MAX_ + 1u));
    LNV_CHECK(!lnv_mobile_text_mark_(m.p, m.id, &m.t, m.ns, big, LNV_MOBILE_TEXT_MAX_ - 1u, 0, 0));
    LNV_CHECK(!lnv_mobile_text_replace_(m.p, m.id, &m.t, m.ns, 0, 1, big, LNV_MOBILE_TEXT_MAX_));
    LNV_CHECK(mt_hear(&m) && m.events == 0u && mt_same(&m));
    LNV_CHECK(lnv_mobile_text_insert_(m.p, m.id, &m.t, m.ns, big, LNV_MOBILE_TEXT_MAX_ - 2u));
    LNV_CHECK(mt_hear(&m) && mt_same(&m) && m.len == LNV_MOBILE_TEXT_MAX_);
    LNV_CHECK(!MT_INSERT("y"));
    LNV_CHECK(MT_REPLACE(0, 1, "y") && mt_hear(&m) && mt_same(&m));      /* one for one still goes */
    LNV_CHECK(MT_REPLACE(0, INT32_MAX, "") && mt_hear(&m) && mt_same(&m) && m.len == 0u);
    mt_close(&m);
}

/* ==== A keyboard in another thread (Android) ================================================= */

typedef struct Late {
    Mt m;
    LnvMobilePast_ past;
    uint64_t seq;                      /* what the platform has given last */
} Late;

static bool late_say_as(Late *l, uint64_t revision, const char *text, bool taken)
{
    LnvTextInputConfig cfg = lnv_text_input_config_default();
    bool tell;
    cfg.enabled = true;
    cfg.revision = revision;
    cfg.mirror_utf8 = text;
    cfg.mirror_len = text != NULL ? (uint32_t)strlen(text) : 0u;
    cfg.selection_start = cfg.selection_end = cfg.mirror_len;
    tell = lnv_mobile_text_next_(&l->m.t, l->seq, taken, &l->past, &cfg);
    l->m.t.open = true;
    if (tell) l->seq += 1u;
    return tell;
}

/* The keyboard has the text before. */
static bool late_say(Late *l, uint64_t revision, const char *text) { return late_say_as(l, revision, text, true); }

/* The keyboard has made `text` of the one with the number `about`. What comes of it, "" for nothing: revision, place, what is new. */
static const char *late_write(Late *l, uint64_t about, const char *text)
{
    static char said[128];
    LnvMobileText_ *const t = lnv_mobile_text_about_(&l->m.t, l->seq, &l->past, about);
    const uint32_t len = (uint32_t)strlen(text);
    LnvEvent ev;
    said[0] = '\0';
    if (t == NULL || !lnv_mobile_text_becomes_(l->m.p, l->m.id, t, l->m.ns, text, len, len, len, -1, -1)) return said;
    if (!lnv_platform_poll_event(l->m.p, &ev) || ev.type != LNV_EVENT_TEXT_REPLACE) return "no event";
    snprintf(said, sizeof(said), "%u:%u-%u %s", (unsigned)ev.u.text_replace.revision, (unsigned)ev.u.text_replace.replace_start,
             (unsigned)ev.u.text_replace.replace_end, ev.u.text_replace.text);
    return lnv_platform_poll_event(l->m.p, &ev) ? "more than one event" : said;
}

static void test_late(void)
{
    static Late l;
    LnvMobilePast_ none;
    memset(&none, 0, sizeof(none));
    LNV_REQUIRE(mt_open(&l.m));
    l.past = none;
    l.seq = 40u;                                                  /* a platform that is made again goes on counting */
    LNV_CHECK(late_say(&l, 7u, "0123456789"));                    /* 41 */
    MT_TEXT(late_write(&l, 41u, "0123456789a"), "7:10-10 a");

    /* The control goes to another part. The keyboard writes on in the one it has, more than once, and across the next text, too. */
    LNV_CHECK(late_say(&l, 8u, "56789aBCDE"));                    /* 42 */
    MT_TEXT(late_write(&l, 41u, "0123456789ax"), "7:11-11 x");
    MT_TEXT(late_write(&l, 41u, "0123456789axy"), "7:12-12 y");
    LNV_CHECK(late_say(&l, 9u, "56789axyBC"));                    /* 43 */
    MT_TEXT(late_write(&l, 41u, "0123456789axyz"), "7:13-13 z");
    LNV_CHECK(late_say(&l, 10u, "56789axyzB"));                   /* 44 */
    LNV_CHECK(!late_say(&l, 10u, "56789axyzB"));                  /* nothing new: it changes nothing */
    MT_TEXT(late_write(&l, 41u, "0123456789axyz"), "");           /* the same again */
    MT_TEXT(late_write(&l, 44u, "56789axyzB!"), "10:10-10 !");
    MT_TEXT(late_write(&l, 41u, "0123456789axyz?"), "");          /* it cannot be so late: it has written about the new one */

    /* Two at once: it may still write about the one that it has written about last, or have taken the one before. */
    LNV_CHECK(late_say(&l, 11u, "one"));                          /* 45 */
    LNV_CHECK(late_say(&l, 12u, "two"));                          /* 46 */
    MT_TEXT(late_write(&l, 44u, "56789axyzB!?"), "10:11-11 ?");
    MT_TEXT(late_write(&l, 45u, "one1"), "11:3-3 1");
    MT_TEXT(late_write(&l, 0u, "never given"), "");

    /* Another control: the keyboard was closed, or the revision says so. Nothing of the one before gets into it (KI-2259). */
    lnv_mobile_text_close_(&l.m.t);
    lnv_mobile_past_forget_(&l.past);
    LNV_CHECK(memcmp(&l.past, &none, sizeof(none)) == 0);
    LNV_CHECK(late_say(&l, 13u, "another"));                      /* 47 */
    MT_TEXT(late_write(&l, 46u, "two2"), "");
    MT_TEXT(late_write(&l, 47u, "another."), "13:7-7 .");
    LNV_CHECK(late_say(&l, 3u, "a third"));                       /* 48 */
    MT_TEXT(late_write(&l, 47u, "another.."), "");
    LNV_CHECK(memcmp(&l.past, &none, sizeof(none)) == 0);

    /* Without a mirror there are no places. */
    LNV_CHECK(late_say(&l, 4u, NULL));                            /* 49 */
    MT_TEXT(late_write(&l, 48u, "a third!"), "");
    LNV_CHECK(memcmp(&l.past, &none, sizeof(none)) == 0);
    mt_close(&l.m);
}

/* The keyboard takes the second text while the third is already there. */
/* KI-2291: a control gives the text again for each late edit, and two of those may come in one frame. */
static void test_late_many(void)
{
    static const LnvMobilePast_ none = {0};
    static Late l;
    char wrote[32] = "part A", want[32], text[64];
    uint32_t i, j;
    if (!mt_open(&l.m)) { mt_close(&l.m); return; }
    l.past = none;
    l.seq = 0u;
    LNV_CHECK(late_say(&l, 5u, "part A"));                        /* 1 */
    MT_TEXT(late_write(&l, 1u, "part A"), "");
    LNV_CHECK(late_say(&l, 6u, "part B"));                        /* 2 */
    for (i = 0u; i < 10u; ++i) {
        wrote[6u + i] = (char)('0' + (char)i);
        wrote[7u + i] = '\0';
        (void)snprintf(want, sizeof(want), "5:%u-%u %u", (unsigned)(6u + i), (unsigned)(6u + i), (unsigned)i);
        MT_TEXT(late_write(&l, 1u, wrote), want);
        for (j = 0u; j < i % 4u; ++j) {
            (void)snprintf(text, sizeof(text), "part B %u %u", (unsigned)i, (unsigned)j);
            LNV_CHECK(late_say(&l, l.m.t.revision + 1u, text));
        }
    }
    MT_TEXT(late_write(&l, l.seq, "part B 9 0!"), "19:10-10 !");
    LNV_CHECK(memcmp(&l.past, &none, sizeof(none)) == 0);
    mt_close(&l.m);
}

static void test_late_twice(void)
{
    static Late l;
    LnvMobilePast_ none;
    memset(&none, 0, sizeof(none));
    LNV_REQUIRE(mt_open(&l.m));
    l.past = none;
    l.seq = 0u;
    LNV_CHECK(late_say(&l, 5u, "part A"));                        /* 1 */
    LNV_CHECK(late_say(&l, 6u, "part B"));                        /* 2 */
    MT_TEXT(late_write(&l, 1u, "part A1"), "5:6-6 1");
    LNV_CHECK(late_say(&l, 7u, "part C"));                        /* 3 */
    MT_TEXT(late_write(&l, 2u, "part B2"), "6:6-6 2");
    MT_TEXT(late_write(&l, 1u, "part A12"), "");                  /* it has gone on from there */
    MT_TEXT(late_write(&l, 2u, "part B23"), "6:7-7 3");
    LNV_CHECK(late_say(&l, 8u, "part D"));                        /* 4 */
    MT_TEXT(late_write(&l, 2u, "part B234"), "6:8-8 4");          /* and once more */
    MT_TEXT(late_write(&l, 3u, "part C5"), "7:6-6 5");
    MT_TEXT(late_write(&l, 4u, "part D6"), "8:6-6 6");
    LNV_CHECK(memcmp(&l.past, &none, sizeof(none)) == 0);
    MT_TEXT(late_write(&l, 3u, "part C57"), "");

    /* Of more than that, the first and the last. */
    LNV_CHECK(late_say(&l, 9u, "part E"));                        /* 5 */
    MT_TEXT(late_write(&l, 4u, "part D67"), "8:7-7 7");
    LNV_CHECK(late_say(&l, 10u, "part F"));                       /* 6 */
    MT_TEXT(late_write(&l, 4u, "part D678"), "8:8-8 8");
    LNV_CHECK(late_say(&l, 11u, "part G"));                       /* 7 */
    MT_TEXT(late_write(&l, 5u, "part E9"), "");
    MT_TEXT(late_write(&l, 6u, "part F9"), "10:6-6 9");

    /* Another control: neither of them. */
    lnv_mobile_text_close_(&l.m.t);
    lnv_mobile_past_forget_(&l.past);
    LNV_CHECK(memcmp(&l.past, &none, sizeof(none)) == 0);
    mt_close(&l.m);
}

/* KI-2296: the control gives the text twice in one frame, and the keyboard never sees the first of them. */
static void test_late_untaken(void)
{
    static Late l;
    static const LnvMobilePast_ none = {0};
    if (!mt_open(&l.m)) { mt_close(&l.m); return; }
    l.past = none;
    l.seq = 0u;
    LNV_CHECK(late_say(&l, 5u, "sent"));                          /* 1 */
    MT_TEXT(late_write(&l, 1u, "sent."), "5:4-4 .");
    LNV_CHECK(late_say(&l, 6u, ""));                              /* 2: cleared */
    MT_TEXT(late_write(&l, 1u, "sent.a"), "5:5-5 a");
    MT_TEXT(late_write(&l, 1u, "sent.ab"), "5:6-6 b");
    LNV_CHECK(late_say(&l, 7u, "a"));                             /* 3: the keyboard has taken 2 by now */
    LNV_CHECK(late_say_as(&l, 8u, "ab", false));                  /* 4: but not 3 */
    MT_TEXT(late_write(&l, 2u, "c"), "6:0-0 c");
    LNV_CHECK(late_say_as(&l, 9u, "abc", false));                 /* 5: nor 4 */
    LNV_CHECK(late_say_as(&l, 10u, "abc!", false));               /* 6 */
    MT_TEXT(late_write(&l, 2u, "cd"), "6:1-1 d");
    MT_TEXT(late_write(&l, 6u, "abc!e"), "10:4-4 e");
    LNV_CHECK(memcmp(&l.past, &none, sizeof(none)) == 0);
    mt_close(&l.m);
}

/* What a system takes for one character: where each of them ends, in UTF-16 units. */
typedef struct Back {
    const char *text;
    int32_t ends[6];
    const char *left[8];               /* after each press */
} Back;

static void back_one(void *user, int32_t at, int32_t *from, int32_t *to)
{
    const Back *b = (const Back *)user;
    uint32_t i = 0u;
    while (i < LNV_ARRAY_COUNT(b->ends) - 1u && b->ends[i] <= at) ++i;
    *from = i != 0u ? b->ends[i - 1u] : 0;
    *to = b->ends[i];
}

#define HAND "\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD"                                                 /* with a skin */
#define FAMILY "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7"
#define FLAG "\xF0\x9F\x87\xA8\xF0\x9F\x87\xB3"
#define KEYCAP "1\xEF\xB8\x8F\xE2\x83\xA3"
#define E_AND_ACUTE "e\xCC\x81"
#define THO "\xE0\xB8\x97"
#define SARA_II "\xE0\xB8\xB5"
#define MAI_EK "\xE0\xB9\x88"
#define KA "\xE0\xA4\x95"
#define VIRAMA "\xE0\xA5\x8D"
#define SSA "\xE0\xA4\xB7"
#define SIGN_I "\xE0\xA4\xBF"
#define JAMO_H "\xE1\x84\x92"
#define JAMO_A "\xE1\x85\xA1"
#define JAMO_N "\xE1\x86\xAB"

static const Back k_back[] = {
    {"A" SMILE HAND FAMILY FLAG, {1, 3, 7, 15, 19}, {"A" SMILE HAND FAMILY, "A" SMILE HAND, "A" SMILE, "A", ""}},
    {"a" KEYCAP, {1, 4}, {"a", ""}},
    {"a" E_AND_ACUTE, {1, 3}, {"a", ""}},
    {"a" THO SARA_II MAI_EK, {1, 4}, {"a" THO SARA_II, "a" THO, "a", ""}},
    {KA VIRAMA SSA SIGN_I, {4}, {KA VIRAMA SSA, KA VIRAMA, KA, ""}},
    {"\xED\x95\x9C" NI, {1, 2}, {"\xED\x95\x9C", ""}},                                                  /* one syllable, one unit */
    {JAMO_H JAMO_A JAMO_N, {3}, {JAMO_H JAMO_A, JAMO_H, ""}},
    {THO SMILE, {1, 3}, {THO, ""}},
    {E_AND_ACUTE THO MAI_EK, {2, 4}, {E_AND_ACUTE THO, E_AND_ACUTE, ""}},
    {"a" MAI_EK "\xCC\x81", {3}, {"a", ""}},                                /* a mark of its own that has another one */
    {NI, {1}, {""}},
};

/* A key for deleting, as an input method calls it and as the keyboard does: that counts one unit back, selects it, and then deletes. */
static void test_back(void)
{
    uint32_t i, way, k;
    for (i = 0u; i < LNV_ARRAY_COUNT(k_back); ++i) {
        for (way = 0u; way < 2u; ++way) {
            Back b = k_back[i];
            Mt m;
            int32_t from = 0, to = 0;
            LNV_REQUIRE(mt_open(&m));
            (void)mt_say(&m, LNV_TEXT_INPUT_DEFAULT, 1u, b.text, (uint32_t)strlen(b.text), (uint32_t)strlen(b.text));
            for (k = 0u; m.len != 0u && k < LNV_ARRAY_COUNT(b.left); ++k) {
                if (way == 1u) {
                    const int32_t end = lnv_mobile_utf8_to_utf16_(m.t.text, m.t.len, m.t.sel_end);
                    (void)lnv_mobile_text_select_(m.p, m.id, &m.t, m.ns, end - 1, end);
                    LNV_CHECK(mt_hear(&m));
                }
                LNV_REQUIRE(lnv_mobile_text_back_(&m.t, back_one, &b, &from, &to));
                LNV_CHECK(MT_REPLACE(from, to, ""));
                LNV_REQUIRE(mt_hear(&m));
                if (strcmp(m.text, b.left[k]) != 0) lnv_test_failf(__FILE__, __LINE__, "text %u, way %u, press %u: \"%s\"", i, way, k + 1u, m.text);
            }
            LNV_CHECK(k != 0u && m.len == 0u);
            LNV_CHECK(!lnv_mobile_text_back_(&m.t, back_one, &b, &from, &to));      /* before what is here: the control has to look */
            LNV_CHECK(from == 0 && to == 0);
            mt_close(&m);
        }
    }
}

/* What the user has selected goes, and no more; an end that is within a character is a selection nobody has made. */
static void test_back_selected(void)
{
    static const struct {
        uint32_t text;
        int32_t from, to, want_from, want_to;
    } k_case[] = {
        {0u, 1, 3, 1, 3},   {0u, 0, 19, 0, 19}, {0u, 5, 9, 3, 15},  {0u, 17, 19, 15, 19}, {0u, 15, 17, 15, 19}, {0u, 10, 12, 7, 15},
        {0u, 0, 1, 0, 1},   {3u, 2, 3, 2, 3},   {3u, 3, 4, 3, 4},   {3u, 0, 2, 0, 2},     {4u, 1, 3, 1, 3},     {2u, 2, 3, 1, 3},
        {2u, 0, 2, 0, 3},   {8u, 1, 3, 0, 3},   {1u, 1, 2, 1, 4},
    };
    uint32_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(k_case); ++i) {
        Back b = k_back[k_case[i].text];
        Mt m;
        int32_t from = -1, to = -1;
        uint32_t start, end;
        LNV_REQUIRE(mt_open(&m));
        start = lnv_mobile_utf16_to_utf8_(b.text, strlen(b.text), k_case[i].from);
        end = lnv_mobile_utf16_to_utf8_(b.text, strlen(b.text), k_case[i].to);
        (void)mt_say(&m, LNV_TEXT_INPUT_DEFAULT, 1u, b.text, start, end);
        LNV_CHECK(lnv_mobile_text_back_(&m.t, back_one, &b, &from, &to));
        if (from != k_case[i].want_from || to != k_case[i].want_to) lnv_test_failf(__FILE__, __LINE__, "%u: %d..%d", i, (int)from, (int)to);
        mt_close(&m);
    }
}

static struct {
    char last[128];
    uint32_t count;
} g_trace;

static void trace_write(void *user, const LnvLogRecord *r)
{
    LNV_UNUSED(user);
    if (strcmp(r->module, "ime") != 0) return;
    LNV_CHECK_EQ_INT(r->level, LNV_LOG_TRACE);
    (void)snprintf(g_trace.last, sizeof(g_trace.last), "%s", r->message);
    g_trace.count += 1u;
}

/* The log says what the keyboard does, and never what is typed: of a password not even how much. */
static void test_trace(void)
{
    LnvLogSink sink = lnv_log_sink_init();
    Mt m;
    memset(&g_trace, 0, sizeof(g_trace));
    sink.write = trace_write;
    mt_log_ = &sink;
    LNV_REQUIRE(mt_open(&m));
    mt_log_ = NULL;
    (void)mt_say(&m, LNV_TEXT_INPUT_DEFAULT, 1u, NI, 3u, 3u);
    lnv_mobile_text_trace_(m.p, &m.t, "insertText", 1, 1, 2u);
    MT_TEXT(g_trace.last, "insertText 1..1, 2");
    lnv_mobile_text_trace_(m.p, &m.t, "unmarkText", -1, -1, 0u);
    MT_TEXT(g_trace.last, "unmarkText");
    (void)mt_say(&m, LNV_TEXT_INPUT_PASSWORD, 2u, "***", 3u, 3u);
    lnv_mobile_text_trace_(m.p, &m.t, "insertText", 3, 3, 1u);
    MT_TEXT(g_trace.last, "insertText");
    LNV_CHECK_EQ_U64(g_trace.count, 3u);
    lnv_mobile_text_trace_(NULL, &m.t, "insertText", 3, 3, 1u);
    LNV_CHECK_EQ_U64(g_trace.count, 3u);
    mt_close(&m);
}

LNV_TEST_SUITE(mobile_text) = {
    {"mobile.text.positions", test_positions},
    {"mobile.text.edits", test_edits},
    {"mobile.text.composed", test_composed},
    {"mobile.text.any_edits", test_any_edits},
    {"mobile.text.plain", test_plain},
    {"mobile.text.plain_deleted", test_plain_deleted},
    {"mobile.text.password", test_password},
    {"mobile.text.password_hidden", test_password_hidden},
    {"mobile.text.news", test_news},
    {"mobile.text.session", test_session},
    {"mobile.text.full", test_full},
    {"mobile.text.late", test_late},
    {"mobile.text.late_many", test_late_many},
    {"mobile.text.late_twice", test_late_twice},
    {"mobile.text.late_untaken", test_late_untaken},
    {"mobile.text.back", test_back},
    {"mobile.text.back_selected", test_back_selected},
    {"mobile.text.trace", test_trace},
};
LNV_TEST_SUITE_COUNT(mobile_text);
