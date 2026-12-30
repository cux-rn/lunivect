/*
 * Tests: the text a soft keyboard works on (T7-IOS-01, RFC-0025 §5). A model of the control applies every event to a text of its own, as
 * TextField and TextArea do; it has to be the same text as the keyboard's after each edit. On the host backend, so they run everywhere.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"
#include "mobile_text.h"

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

static bool mt_open(Mt *m)
{
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    LnvPlatformHostServices host = lnv_platform_host_services_init();
    LnvEvent ev;
    memset(m, 0, sizeof(*m));
    host.set_text_input = mt_host_input;
    if (lnv_context_create(NULL, &m->ctx) != LNV_OK) return false;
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

LNV_TEST_SUITE(mobile_text) = {
    {"mobile.text.positions", test_positions},
    {"mobile.text.edits", test_edits},
    {"mobile.text.composed", test_composed},
    {"mobile.text.any_edits", test_any_edits},
    {"mobile.text.plain", test_plain},
    {"mobile.text.password", test_password},
    {"mobile.text.password_hidden", test_password_hidden},
    {"mobile.text.news", test_news},
    {"mobile.text.session", test_session},
    {"mobile.text.full", test_full},
};
LNV_TEST_SUITE_COUNT(mobile_text);
