/*
 * What a person with a screen reader is given on iOS, macOS and Android, one thing after the other (RFC-0059 §2): src/app/a11y_tree.c and
 * a11y_name.c, which need no system. SPDX-License-Identifier: MIT
 */
#include "../../src/app/a11y_tree.h"
#include "lnv_test.h"
#include "lunivect/ui.h"
#include "lunivect/ui_custom.h"
#include "lunivect/ui_pro.h"
#include "lunivect/ui_widgets.h"
#include "reader_list.h"
#include "widgets/picker_ui.h"

#include <stdio.h>
#include <string.h>

/* ==== A window with a reader ================================================================= */

typedef struct Rd {
    PkUi f;
    LnvA11yTree_ t;
    LnvA11yNews_ news;
    bool told;                          /* there were any, in the last update */
    uint32_t dropped;                   /* objects */
    LnvWidgetClassId box, focus_box;    /* nothing special; the other one can have the focus */
    int64_t ns;
    char text[2048];
} Rd;

static void rd_drop(void *object, void *user)
{
    LNV_UNUSED(object);
    ((Rd *)user)->dropped += 1u;
}

static bool rd_open(Rd *r)
{
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    memset(r, 0, sizeof(*r));
    if (!pk_open(&r->f, false)) return false;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(r->f.ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED));
    d.name = "RdBox";
    d.content = LNV_CONTENT_MULTIPLE;
    LNV_CHECK_OK(lnv_ui_register_widget(r->f.ui, &d, &r->box));
    d.name = "RdFocusBox";
    d.focusable = true;
    LNV_CHECK_OK(lnv_ui_register_widget(r->f.ui, &d, &r->focus_box));
    lnv_a11y_tree_init_(&r->t, r->f.ui, &r->f.tr.iface, rd_drop, r);
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(r->f.ui, lnv_a11y_observe_, &r->t));
    r->ns = LNV_NS_PER_SEC;
    return true;
}

static void rd_close(Rd *r)
{
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(r->f.ui, NULL, NULL));
    lnv_a11y_tree_destroy_(&r->t);
    pk_close(&r->f);
}

static void rd_update(Rd *r)
{
    r->ns += LNV_NS_PER_SEC / 60;
    pk_step(&r->f);
    r->told = lnv_a11y_news_(&r->t, r->ns, &r->news);
}

/* The same on iOS, where `typing` says that UIKit edits a text. */
static bool rd_edits(Rd *r, bool typing, uint32_t was, uint32_t *is)
{
    r->ns += LNV_NS_PER_SEC / 60;
    pk_step(&r->f);
    return lnv_a11y_news_edited_(&r->t, r->ns, typing, was, is, &r->news);
}

static LnvNode rd_add(Rd *r, LnvWidgetClassId id, LnvNode parent, const char *text)
{
    LnvNode n = {0u};
    LNV_CHECK_OK(lnv_node_create(r->f.ui, id, &n));
    if (text != NULL) LNV_CHECK_OK(lnv_node_set_string(r->f.ui, n, id == LNV_WIDGET_TEXT || id == LNV_WIDGET_BUTTON ? LNV_PROP_TEXT : LNV_PROP_ACCESSIBLE_NAME, text));
    LNV_CHECK_OK(lnv_node_append(r->f.ui, parent, n));
    return n;
}

static LnvNode rd_root(Rd *r) { return lnv_ui_root(r->f.ui); }

/* Everything that is heard, in order: "button Save|text Hello|". */
static const char *rd_all(Rd *r)
{
    uint32_t n = 0u, i;
    const LnvA11yStop_ *s = lnv_a11y_stops_(&r->t, &n);
    LnvStrBuf text;
    size_t at = 0u;
    r->text[0] = '\0';
    lnv_strbuf_init(&text, &r->f.tr.iface);
    for (i = 0u; i < n; ++i) {
        LnvA11yNode_ node;
        lnv_strbuf_clear(&text);
        const LnvResult got = lnv_a11y_read_(r->f.ui, s[i].id, &text, &node);
        LNV_CHECK_OK(got);
        if (got != LNV_OK) continue;
        LNV_CHECK(lnv_a11y_is_stop_(&r->t, s[i].number));
        at = lnv_test_addf(r->text, sizeof(r->text), at, "%u %s%s%s|", (unsigned)node.role, node.name, node.value[0] != '\0' ? "=" : "", node.value);
    }
    lnv_strbuf_destroy(&text);
    return r->text;
}

static void rd_expect_(Rd *r, const char *want, int line)
{
    const char *got = rd_all(r);
    if (strcmp(got, want) != 0) lnv_test_failf(__FILE__, line, "heard \"%s\", not \"%s\"", got, want);
}
#define RD_EXPECT(r, want) rd_expect_((r), (want), __LINE__)

static uint32_t rd_number(Rd *r, LnvNode n) { return lnv_a11y_has_number_(&r->t.ids, lnv_semantic_id_node(n)); }

/* ==== What is one thing, and what is not ===================================================== */

static void test_merges(void)
{
    Rd r;
    LnvNode button, row, inner, quiet, input;
    if (!rd_open(&r)) return;
    rd_add(&r, LNV_WIDGET_TEXT, rd_root(&r), "Title");
    button = rd_add(&r, LNV_WIDGET_BUTTON, rd_root(&r), NULL);
    row = rd_add(&r, LNV_WIDGET_ROW, button, NULL);
    rd_add(&r, LNV_WIDGET_TEXT, row, "Save");
    rd_add(&r, LNV_WIDGET_TEXT, row, "all");
    inner = rd_add(&r, LNV_WIDGET_BUTTON, row, "Delete");               /* a control in a control stops by itself, and is not in the name */
    quiet = rd_add(&r, LNV_WIDGET_IMAGE, rd_root(&r), NULL);            /* only for show */
    rd_update(&r);
    RD_EXPECT(&r, "3 Title|5 Save, all|5 Delete|");
    LNV_CHECK(rd_number(&r, quiet) == 0u && rd_number(&r, inner) != 0u);

    /* What the application says is what is said. */
    LNV_CHECK_OK(lnv_node_set_string(r.f.ui, button, LNV_PROP_ACCESSIBLE_NAME, "Save it"));
    LNV_CHECK_OK(lnv_node_set_string(r.f.ui, quiet, LNV_PROP_ACCESSIBLE_NAME, "A cat"));
    rd_update(&r);
    RD_EXPECT(&r, "3 Title|5 Save it|5 Delete|4 A cat|");
    LNV_CHECK(r.told && r.news.layout && r.news.to == 0u);              /* the picture is new */

    /* A password is dots, as many as there are letters; it is in nothing that is given away. */
    input = rd_add(&r, LNV_WIDGET_TEXT_FIELD, rd_root(&r), NULL);
    LNV_CHECK_OK(lnv_node_set_string(r.f.ui, input, LNV_PROP_PLACEHOLDER, "Password"));   /* there is no other name */
    LNV_CHECK_OK(lnv_node_set_bool(r.f.ui, input, LNV_PROP_PASSWORD, true));
    LNV_CHECK_OK(lnv_node_set_string(r.f.ui, input, LNV_PROP_TEXT, "s\xC3\xA9" "cret"));
    rd_update(&r);
    LNV_CHECK(strstr(rd_all(&r), "11 Password=\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2|") != NULL);
    LNV_CHECK(strstr(r.text, "cret") == NULL);
    rd_close(&r);
}

static void test_without_a_name(void)
{
    Rd r;
    LnvNode keys, page, slider, split;
    if (!rd_open(&r)) return;
    keys = rd_add(&r, r.focus_box, rd_root(&r), NULL);                  /* it can be reached with the keys: somebody has to hear of it */
    page = rd_add(&r, r.box, rd_root(&r), NULL);                        /* it cannot, and says nothing */
    rd_add(&r, LNV_WIDGET_TEXT, page, "On the page");
    rd_update(&r);
    RD_EXPECT(&r, "5 |3 On the page|");
    LNV_CHECK(rd_number(&r, keys) != 0u && rd_number(&r, page) == 0u);

    /* One without a role does not swallow what is in it. */
    rd_add(&r, LNV_WIDGET_TEXT, keys, "Inside");
    rd_update(&r);
    RD_EXPECT(&r, "5 |3 Inside|3 On the page|");

    slider = rd_add(&r, LNV_WIDGET_SLIDER, rd_root(&r), "Volume");
    LNV_CHECK_OK(lnv_node_set_float(r.f.ui, slider, LNV_PROP_MIN, 10.0f));
    LNV_CHECK_OK(lnv_node_set_float(r.f.ui, slider, LNV_PROP_MAX, 30.0f));
    LNV_CHECK_OK(lnv_node_set_float(r.f.ui, slider, LNV_PROP_VALUE, 15.0f));
    rd_update(&r);
    RD_EXPECT(&r, "5 |3 Inside|3 On the page|9 Volume=25%|");

    /* The keys can reach these as well, but the parts that they draw say what there is: nothing is left for a button without a name. */
    LNV_CHECK_OK(lnv_node_set_enum(r.f.ui, keys, LNV_PROP_ACCESSIBLE_HIDDEN, LNV_PROP_ACCESSIBLE_HIDDEN_SUBTREE));
    split = rd_add(&r, LNV_WIDGET_SPLIT_VIEW, rd_root(&r), NULL);
    LNV_CHECK_OK(lnv_node_set_length(r.f.ui, split, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(r.f.ui, split, LNV_PROP_HEIGHT, lnv_length_dp(60.0f)));
    rd_add(&r, LNV_WIDGET_TEXT, split, "Left");
    rd_add(&r, LNV_WIDGET_TEXT, split, "Right");
    rd_update(&r);
    LNV_CHECK(rd_number(&r, split) == 0u);
    (void)rd_all(&r);
    LNV_CHECK(strstr(r.text, "3 Left|") != NULL && strstr(r.text, "3 Right|") != NULL);
    LNV_CHECK_OK(lnv_node_set_string(r.f.ui, split, LNV_PROP_ACCESSIBLE_NAME, "Two"));          /* now it does say something */
    rd_update(&r);
    LNV_CHECK(rd_number(&r, split) != 0u && strstr(rd_all(&r), "1 Two|") != NULL);
    rd_close(&r);
}

static void rd_clicked(LnvUi *ui, LnvUiEvent *e, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(e);
    *(uint32_t *)user += 1u;
}

/* A page that hears of clicks, to take the focus from what has it, is not a button; what has nothing else to say is one. */
static void test_heard_of_clicks(void)
{
    Rd r;
    LnvNode page, icon, empty, outer, hidden, picture, card;
    LnvSubscription sub = {0u};
    uint32_t clicks = 0u;
    if (!rd_open(&r)) return;
    page = rd_add(&r, r.box, rd_root(&r), NULL);
    rd_add(&r, LNV_WIDGET_TEXT, page, "Hello");
    icon = rd_add(&r, r.box, page, NULL);
    picture = rd_add(&r, LNV_WIDGET_IMAGE, icon, NULL);
    outer = rd_add(&r, r.box, page, NULL);
    empty = rd_add(&r, r.box, outer, NULL);
    hidden = rd_add(&r, r.box, page, NULL);
    card = rd_add(&r, LNV_WIDGET_PANEL, page, NULL);                    /* a box too, although it has a role */
    LNV_CHECK_OK(lnv_node_set_enum(r.f.ui, rd_add(&r, LNV_WIDGET_TEXT, hidden, "nobody hears this"), LNV_PROP_ACCESSIBLE_HIDDEN, LNV_PROP_ACCESSIBLE_HIDDEN_SUBTREE));
    rd_update(&r);
    RD_EXPECT(&r, "3 Hello|");
    LNV_CHECK_OK(lnv_node_on(r.f.ui, page, LNV_UI_EVENT_CLICK, 0u, rd_clicked, &clicks, NULL));
    LNV_CHECK_OK(lnv_node_on(r.f.ui, icon, LNV_UI_EVENT_CLICK, 0u, rd_clicked, &clicks, NULL));
    LNV_CHECK_OK(lnv_node_on(r.f.ui, outer, LNV_UI_EVENT_CLICK, 0u, rd_clicked, &clicks, NULL));
    LNV_CHECK_OK(lnv_node_on(r.f.ui, empty, LNV_UI_EVENT_CLICK, 0u, rd_clicked, &clicks, &sub));
    LNV_CHECK_OK(lnv_node_on(r.f.ui, hidden, LNV_UI_EVENT_CLICK, 0u, rd_clicked, &clicks, NULL));
    rd_update(&r);
    RD_EXPECT(&r, "3 Hello|5 |5 |5 |");
    LNV_CHECK_OK(lnv_node_on(r.f.ui, card, LNV_UI_EVENT_CLICK, 0u, rd_clicked, &clicks, NULL));
    rd_update(&r);
    RD_EXPECT(&r, "3 Hello|5 |5 |5 |5 |");
    rd_add(&r, LNV_WIDGET_TEXT, card, "On a card");                     /* what is on it is read, and can be clicked */
    rd_update(&r);
    RD_EXPECT(&r, "3 Hello|5 |5 |5 |3 On a card|");
    LNV_CHECK(rd_number(&r, page) == 0u && rd_number(&r, outer) == 0u);
    LNV_CHECK(rd_number(&r, icon) != 0u && rd_number(&r, empty) != 0u && rd_number(&r, hidden) != 0u);
    LNV_CHECK_OK(lnv_ui_semantic_action(r.f.ui, empty, LNV_SEM_ACTION_CLICK, NULL));
    LNV_CHECK_EQ_U64(clicks, 3u);                                       /* it bubbles, as a click does */

    /* The picture has something to say after all. */
    LNV_CHECK_OK(lnv_node_set_string(r.f.ui, picture, LNV_PROP_ACCESSIBLE_NAME, "Star"));
    rd_update(&r);
    RD_EXPECT(&r, "3 Hello|4 Star|5 |5 |3 On a card|");

    /* The one in the other hears of nothing any more: the outer one is there now. The keys can reach the page. */
    lnv_ui_unsubscribe(r.f.ui, sub);
    rd_update(&r);
    RD_EXPECT(&r, "3 Hello|4 Star|5 |5 |3 On a card|");
    LNV_CHECK(!lnv_a11y_is_stop_(&r.t, rd_number(&r, empty)) && lnv_a11y_is_stop_(&r.t, rd_number(&r, outer)));
    LNV_CHECK_OK(lnv_node_set_bool(r.f.ui, page, LNV_PROP_FOCUSABLE, true));
    rd_update(&r);
    RD_EXPECT(&r, "5 |3 Hello|4 Star|5 |5 |3 On a card|");
    rd_close(&r);
}

/* KI-2295: a text of nothing but white space is there to be looked past. */
static void test_blank_text(void)
{
    static const char *const k_blank[] = {" ", "\t\n ", "\xC2\xA0", "\xE3\x80\x80", "\xE2\x80\x8B", "\xE2\x80\xAF\xEF\xBB\xBF", ""};
    Rd r;
    LnvNode text, button, row, inside;
    LnvSemantics sem;
    size_t i;
    if (!rd_open(&r)) return;
    rd_add(&r, LNV_WIDGET_TEXT, rd_root(&r), "before");
    text = rd_add(&r, LNV_WIDGET_TEXT, rd_root(&r), " ");
    button = rd_add(&r, LNV_WIDGET_BUTTON, rd_root(&r), NULL);
    row = rd_add(&r, LNV_WIDGET_ROW, button, NULL);
    inside = rd_add(&r, LNV_WIDGET_TEXT, row, "Save");
    rd_add(&r, LNV_WIDGET_TEXT, row, " ");
    for (i = 0u; i < LNV_ARRAY_COUNT(k_blank); ++i) {
        LNV_CHECK_OK(lnv_node_set_string(r.f.ui, text, LNV_PROP_TEXT, k_blank[i]));
        rd_update(&r);
        RD_EXPECT(&r, "3 before|5 Save|");
        LNV_CHECK_OK(lnv_ui_semantics(r.f.ui, text, &sem));
        LNV_CHECK(sem.name == NULL || sem.name[0] == '\0');
    }
    LNV_CHECK_OK(lnv_node_set_string(r.f.ui, text, LNV_PROP_TEXT, " . "));          /* somebody has written that */
    rd_update(&r);
    RD_EXPECT(&r, "3 before|3  . |5 Save|");
    /* A button that says only that is one without a name: it is still there. */
    LNV_CHECK_OK(lnv_node_set_string(r.f.ui, inside, LNV_PROP_TEXT, " "));
    LNV_CHECK_OK(lnv_node_set_string(r.f.ui, button, LNV_PROP_ACCESSIBLE_NAME, "  "));
    rd_update(&r);
    RD_EXPECT(&r, "3 before|3  . |5 |");
    rd_close(&r);
}

static void test_long_name(void)
{
    char word[400];
    Rd r;
    LnvNode button, row;
    LnvStrBuf name;
    size_t i;
    if (!rd_open(&r)) return;
    for (i = 0u; i + 3u < sizeof(word); i += 3u) memcpy(word + i, "\xE9\x95\xBF", 3u);
    word[i] = '\0';
    button = rd_add(&r, LNV_WIDGET_BUTTON, rd_root(&r), NULL);
    row = rd_add(&r, LNV_WIDGET_ROW, button, NULL);
    for (i = 0u; i < 3u; ++i) rd_add(&r, LNV_WIDGET_TEXT, row, word);
    rd_update(&r);
    lnv_strbuf_init(&name, &r.f.tr.iface);
    LNV_CHECK_OK(lnv_a11y_name_inside_(r.f.ui, lnv_semantic_id_node(button), &name));
    LNV_CHECK(name.len <= LNV_A11Y_NAME_MAX_ && name.len > LNV_A11Y_NAME_MAX_ - 4u);
    LNV_CHECK(lnv_utf8_validate(lnv_strbuf_cstr(&name), name.len, NULL));
    lnv_strbuf_destroy(&name);
    rd_close(&r);
}

/* ==== Numbers ================================================================================ */

static void test_numbers(void)
{
    LnvTrackingAllocator mem;
    LnvA11yIds_ t;
    Rd user;
    LnvSemanticId id;
    uint32_t i, first, last = 0u, seen = 0u;
    memset(&user, 0, sizeof(user));
    memset(&id, 0, sizeof(id));
    lnv_tracking_allocator_init(&mem, lnv_default_allocator());
    lnv_a11y_ids_init_(&t, &mem.iface, rd_drop, &user);
    LNV_CHECK_EQ_U64(lnv_a11y_number_(&t, id), 0u);
    id.node.id = 7u;
    first = lnv_a11y_number_(&t, id);
    LNV_CHECK(first != 0u && lnv_a11y_number_(&t, id) == first);
    *lnv_a11y_object_(&t, first) = &user;
    for (i = 0u; i < 5000u; ++i) {                                      /* the same one comes and goes: another number each time */
        lnv_a11y_gone_(&t, id);
        LNV_CHECK(lnv_semantic_id_is_null(lnv_a11y_id_(&t, first)) && lnv_a11y_object_(&t, first) == NULL);
        last = lnv_a11y_number_(&t, id);
        LNV_CHECK(last != first && last <= 0x7FFFFFFFu);
        if (last >> 11u != 0u) seen += 1u;
        LNV_CHECK(lnv_semantic_id_equal(lnv_a11y_id_(&t, last), id));
    }
    LNV_CHECK_EQ_U64(user.dropped, 1u);
    LNV_CHECK(seen != 0u);                                              /* the first place was used up, and is not used again */
    LNV_CHECK(lnv_semantic_id_is_null(lnv_a11y_id_(&t, first)));

    /* Many, with parts; those of one owner go with it. */
    for (i = 1u; i <= 3000u; ++i) {
        id.node.id = 100u + i % 30u;
        id.sub_id = i;
        LNV_CHECK(lnv_a11y_number_(&t, id) != 0u);
    }
    LNV_CHECK_EQ_U64(t.live, 3001u);
    id.node.id = 105u;
    id.sub_id = 0u;
    lnv_a11y_gone_(&t, id);
    LNV_CHECK_EQ_U64(t.live, 2901u);
    for (i = 1u; i <= 3000u; ++i) {
        id.node.id = 100u + i % 30u;
        id.sub_id = i;
        if ((lnv_a11y_has_number_(&t, id) != 0u) != (i % 30u != 5u)) lnv_test_failf(__FILE__, __LINE__, "part %u", (unsigned)i);
    }
    lnv_a11y_ids_destroy_(&t);
    LNV_CHECK_EQ_U64(user.dropped, 1u);
    lnv_tracking_allocator_destroy(&mem);
}

/* ==== A list ================================================================================= */

static void rm_tell(RdModel *m, LnvListChangeKind kind, uint32_t index, uint32_t count)
{
    LnvListChange c;
    memset(&c, 0, sizeof(c));
    c.kind = kind;
    c.index = index;
    c.count = count;
    if (m->fn != NULL) m->fn(m->user, &c);
}

static LnvNode rd_list(Rd *r, RdModel *m, uint32_t count)
{
    LnvNode list = {0u};
    LNV_CHECK_OK(lnv_node_create(r->f.ui, LNV_WIDGET_LIST_VIEW, &list));
    LNV_CHECK_OK(lnv_node_append(r->f.ui, rd_root(r), list));
    rd_fill(r->f.ui, list, m, count);
    return list;
}

/* The number of the row that says so; 0: it is not heard. */
static uint32_t rd_row(Rd *r, uint32_t key)
{
    uint32_t n = 0u, i, found = 0u;
    const LnvA11yStop_ *s = lnv_a11y_stops_(&r->t, &n);
    char want[32];
    LnvStrBuf text;
    (void)snprintf(want, sizeof(want), "row %u", (unsigned)key);
    lnv_strbuf_init(&text, &r->f.tr.iface);
    for (i = 0u; i < n && found == 0u; ++i) {
        LnvA11yNode_ node;
        lnv_strbuf_clear(&text);
        if (lnv_a11y_read_(r->f.ui, s[i].id, &text, &node) == LNV_OK && strcmp(node.name, want) == 0) found = s[i].number;
    }
    lnv_strbuf_destroy(&text);
    return found;
}

/* One swipe after the other goes through all of a list, although most of its rows are not there yet. */
static void test_through_a_list(void)
{
    static RdModel m;
    Rd r;
    uint32_t key, tries;
    if (!rd_open(&r)) return;
    rd_list(&r, &m, 100u);
    rd_update(&r);
    for (key = 1u; key <= 100u; ++key) {
        uint32_t number = 0u;
        for (tries = 0u; tries < 40u && number == 0u; ++tries) {
            number = rd_row(&r, key);
            if (number == 0u) rd_update(&r);                            /* the list is still on its way */
        }
        if (number == 0u) {
            lnv_test_failf(__FILE__, __LINE__, "row %u never comes", (unsigned)key);
            break;
        }
        lnv_a11y_reached_(&r.t, number);
        rd_update(&r);
        LNV_CHECK(lnv_a11y_is_stop_(&r.t, r.t.cursor));                 /* it is still there after the list has moved */
        LNV_CHECK_EQ_U64(r.t.cursor, rd_row(&r, key));
    }
    /* And back again. */
    for (key = 100u; key >= 60u; --key) {
        uint32_t number = 0u;
        for (tries = 0u; tries < 40u && number == 0u; ++tries) {
            number = rd_row(&r, key);
            if (number == 0u) rd_update(&r);
        }
        if (number == 0u) {
            lnv_test_failf(__FILE__, __LINE__, "row %u does not come back", (unsigned)key);
            break;
        }
        lnv_a11y_reached_(&r.t, number);
        rd_update(&r);
    }
    rd_close(&r);
}

/* Three fingers: a page further, and which one that is. A finger finds what is under it, and the button that a word is in. */
static void test_pages_and_places(void)
{
    static RdModel m;
    Rd r;
    LnvNode button, row, list;
    LnvSemanticInfo info = lnv_semantic_info_init();
    uint32_t on, page = 0u, pages = 0u, i, n;
    LnvVec2 mid;
    if (!rd_open(&r)) return;
    button = rd_add(&r, LNV_WIDGET_BUTTON, rd_root(&r), NULL);
    row = rd_add(&r, LNV_WIDGET_ROW, button, NULL);
    rd_add(&r, LNV_WIDGET_TEXT, row, "Save");
    list = rd_list(&r, &m, 50u);                                         /* 200 high, a row is 40: ten pages */
    for (i = 0u; i < 3u; ++i) rd_update(&r);
    on = rd_row(&r, 2u);
    LNV_REQUIRE(on != 0u);
    LNV_CHECK(!lnv_a11y_scroll_(&r.t, on, 0, -1, &page, &pages));       /* it is at the top */
    LNV_CHECK(!lnv_a11y_scroll_(&r.t, on, 1, 0, &page, &pages));
    LNV_CHECK(!lnv_a11y_scroll_(&r.t, rd_number(&r, button), 0, 1, &page, &pages));
    LNV_CHECK(lnv_a11y_scroll_(&r.t, on, 0, 1, &page, &pages));
    LNV_CHECK(page == 2u && pages >= 10u && pages <= 12u);              /* the padding of the list is not for rows */
    for (i = 0u; i < 60u; ++i) rd_update(&r);
    LNV_CHECK_OK(lnv_ui_semantic_info(r.f.ui, lnv_semantic_id_node(list), &info));
    LNV_CHECK(info.scroll_v_percent > 5.0f && info.scroll_v_percent < 12.0f && rd_row(&r, 6u) != 0u);
    for (n = 1u; n < 20u; ++n) {
        uint32_t next = 0u, all = 0u;
        if (!lnv_a11y_scroll_(&r.t, LNV_VEC_AT(&r.t.stops, LnvA11yStop_, r.t.stops.count - 1u)->number, 0, 1, &next, &all)) break;
        LNV_CHECK(all == pages && next >= page && next <= page + 1u);
        page = next;
        for (i = 0u; i < 60u; ++i) rd_update(&r);
    }
    LNV_CHECK_EQ_U64(page, pages);                                      /* it ends with the last one, not with one that is not there */
    LNV_CHECK(rd_row(&r, 50u) != 0u && n >= pages - 1u && n < 14u);

    (void)rd_all(&r);
    LNV_CHECK_OK(lnv_ui_semantic_info(r.f.ui, lnv_semantic_id_node(row), &info));
    mid = lnv_vec2(info.bounds_dip.x + info.bounds_dip.w * 0.5f, info.bounds_dip.y + info.bounds_dip.h * 0.5f);
    LNV_CHECK_EQ_U64(lnv_a11y_at_(&r.t, mid), rd_number(&r, button));
    LNV_CHECK_EQ_U64(lnv_a11y_at_(&r.t, lnv_vec2(-5.0f, -5.0f)), 0u);
    rd_close(&r);
}

/* A swipe from heading to heading: what is one says so, and how deep it is. */
static void test_headings(void)
{
    static const struct { uint32_t level, want; } k[] = {{0u, 0u}, {1u, 1u}, {6u, 6u}};
    Rd r;
    LnvNode text, button;
    LnvStrBuf buf;
    LnvA11yNode_ node;
    size_t i;
    if (!rd_open(&r)) return;
    text = rd_add(&r, LNV_WIDGET_TEXT, rd_root(&r), "News");
    button = rd_add(&r, LNV_WIDGET_BUTTON, rd_root(&r), "Go");
    lnv_strbuf_init(&buf, &r.f.tr.iface);
    LNV_CHECK_OK(lnv_node_set_int(r.f.ui, button, LNV_PROP_ACCESSIBLE_HEADING, 2));
    for (i = 0u; i < LNV_ARRAY_COUNT(k); ++i) {
        LNV_CHECK_OK(lnv_node_set_int(r.f.ui, text, LNV_PROP_ACCESSIBLE_HEADING, (int32_t)k[i].level));
        rd_update(&r);
        lnv_strbuf_clear(&buf);
        LNV_CHECK_OK(lnv_a11y_read_(r.f.ui, lnv_semantic_id_node(text), &buf, &node));
        LNV_CHECK(node.level == k[i].want && node.role == LNV_ROLE_TEXT);
    }
    LNV_CHECK_OK(lnv_a11y_read_(r.f.ui, lnv_semantic_id_node(button), &buf, &node));
    LNV_CHECK(node.level == 2u && node.role == LNV_ROLE_BUTTON);        /* one that opens a section is both */
    lnv_strbuf_destroy(&buf);
    rd_close(&r);
}

/* A node that shows another row now has another number, and the old one leads nowhere. */
static void test_rows_are_used_again(void)
{
    static RdModel m;
    Rd r;
    LnvNode list;
    LnvValue to;
    uint32_t old[8], i;
    if (!rd_open(&r)) return;
    list = rd_list(&r, &m, 100u);
    rd_update(&r);
    for (i = 0u; i < 4u; ++i) {
        old[i] = rd_row(&r, i + 1u);
        LNV_CHECK(old[i] != 0u);
    }
    memset(&to, 0, sizeof(to));
    to.type = LNV_VALUE_POINT;
    to.u.vec2 = lnv_vec2(-1.0f, 50.0f);
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(r.f.ui, lnv_semantic_id_node(list), LNV_SEM_ACTION_SCROLL, &to));
    for (i = 0u; i < 60u; ++i) rd_update(&r);
    LNV_CHECK_EQ_U64(rd_row(&r, 1u), 0u);
    (void)rd_all(&r);
    for (i = 0u; i < 4u; ++i) {
        const LnvSemanticId id = lnv_a11y_id_(&r.t.ids, old[i]);
        LnvStrBuf text;
        LnvA11yNode_ node;
        lnv_strbuf_init(&text, &r.f.tr.iface);
        if (!lnv_semantic_id_is_null(id) && lnv_a11y_read_(r.f.ui, id, &text, &node) == LNV_OK) {
            char want[32];
            (void)snprintf(want, sizeof(want), "row %u", (unsigned)(i + 1u));
            if (strcmp(node.name, want) != 0) lnv_test_failf(__FILE__, __LINE__, "the number of \"%s\" says \"%s\" now", want, node.name);
        }
        lnv_strbuf_destroy(&text);
    }
    rd_close(&r);
}

static void test_the_row_goes(void)
{
    static RdModel m;
    Rd r;
    uint32_t on, i;
    if (!rd_open(&r)) return;
    rd_add(&r, LNV_WIDGET_TEXT, rd_root(&r), "Title");
    rd_list(&r, &m, 20u);
    rd_update(&r);
    on = rd_row(&r, 2u);
    LNV_REQUIRE(on != 0u);
    lnv_a11y_reached_(&r.t, on);
    rd_update(&r);

    /* One more above it: nothing for the cursor. */
    for (i = m.count; i > 0u; --i) m.key[i] = m.key[i - 1u];
    m.key[0] = 77u;
    m.count += 1u;
    rm_tell(&m, LNV_LIST_CHANGE_INSERT, 0u, 1u);
    rd_update(&r);
    LNV_CHECK(r.news.to == 0u && r.t.cursor == on);
    LNV_CHECK_EQ_U64(rd_row(&r, 2u), on);

    /* It is deleted: the one that is in its place now. */
    for (i = 2u; i + 1u < m.count; ++i) m.key[i] = m.key[i + 1u];
    m.count -= 1u;
    rm_tell(&m, LNV_LIST_CHANGE_REMOVE, 2u, 1u);
    rd_update(&r);
    LNV_CHECK(r.told && r.news.layout && !r.news.screen);
    LNV_CHECK_EQ_U64(r.news.to, rd_row(&r, 3u));
    LNV_CHECK_EQ_U64(r.t.cursor, r.news.to);

    /* Other rows altogether: the same place. */
    for (i = 0u; i < 20u; ++i) m.key[i] = 200u + i;
    rm_tell(&m, LNV_LIST_CHANGE_RESET, 0u, 0u);
    rd_update(&r);
    LNV_CHECK(r.told && r.news.layout && !r.news.screen);
    LNV_CHECK_EQ_U64(r.news.to, rd_row(&r, 202u));

    /* None at all: what is before them. */
    m.count = 0u;
    rm_tell(&m, LNV_LIST_CHANGE_RESET, 0u, 0u);
    rd_update(&r);
    LNV_CHECK(r.told && r.news.layout && r.news.to != 0u);
    RD_EXPECT(&r, "3 Title|");
    rd_close(&r);
}

static LnvResult rt_create(LnvUi *ui, uint32_t column, void *user, LnvNode *out)
{
    LNV_UNUSED(user);
    return lnv_node_create(ui, column == 3u ? LNV_WIDGET_BUTTON : LNV_WIDGET_TEXT, out);
}
static void rt_bind(LnvUi *ui, LnvNode cell, const LnvListModel *m, uint32_t row, uint32_t column, void *user)
{
    char text[32];
    LNV_UNUSED(user);
    (void)snprintf(text, sizeof(text), "%c%u%.1s", (int)('A' + (int)column), (unsigned)((const RdModel *)m)->key[row], &((const RdModel *)m)->mark[row]);
    (void)lnv_node_set_string(ui, cell, LNV_PROP_TEXT, text);
}

/* A row says what is in its cells, in the order of the columns; a button in it is there by itself. */
static void test_a_table(void)
{
    static RdModel m;
    LnvTableCellDelegate del = lnv_table_cell_delegate_default();
    static const char *const k_titles[4] = {"B", "A", "hidden", ""};
    LnvTableColumnDesc cols[4];
    LnvNode table = {0u};
    uint32_t i;
    Rd r;
    if (!rd_open(&r)) return;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(r.f.ui, LNV_WIDGETS_PRO));
    memset(&m, 0, sizeof(m));
    m.base.vtbl = &k_rm;
    m.count = 3u;
    for (i = 0u; i < 3u; ++i) m.key[i] = i + 1u;
    for (i = 0u; i < 4u; ++i) {
        cols[i] = lnv_table_column_desc_default();
        cols[i].column_id = i == 0u ? 1u : i == 1u ? 0u : i;     /* the second one is the first to be read */
        cols[i].title_utf8 = k_titles[i];
        cols[i].hidden = i == 2u;
        cols[i].sortable = i < 2u;
    }
    del.create_cell = rt_create;
    del.bind_cell = rt_bind;
    LNV_CHECK_OK(lnv_node_create(r.f.ui, LNV_WIDGET_TABLE_VIEW, &table));
    LNV_CHECK_OK(lnv_node_set_length(r.f.ui, table, LNV_PROP_WIDTH, lnv_length_dp(580.0f)));
    LNV_CHECK_OK(lnv_node_set_length(r.f.ui, table, LNV_PROP_HEIGHT, lnv_length_dp(300.0f)));
    LNV_CHECK_OK(lnv_node_append(r.f.ui, rd_root(&r), table));
    LNV_CHECK_OK(lnv_table_view_set_columns(r.f.ui, table, cols, 4u));
    LNV_CHECK_OK(lnv_table_view_set_delegate(r.f.ui, table, &del));
    LNV_CHECK_OK(lnv_table_view_set_model(r.f.ui, table, &m.base));
    for (i = 0u; i < 3u; ++i) rd_update(&r);
    RD_EXPECT(&r, "34 B|34 A|32 B1, A1|32 B2, A2|32 B3, A3|5 D1|5 D2|5 D3|");

    /* What is in a cell is another thing now: that is news of the row it is in, if the cursor is there. */
    {
        uint32_t n = 0u, row;
        const uint32_t on = lnv_a11y_stops_(&r.t, &n)[3].number;
        lnv_a11y_reached_(&r.t, on);
        for (row = 0u; row < 2u; ++row) {
            bool told = false;
            uint32_t k;
            m.mark[row] = '!';
            rm_tell(&m, LNV_LIST_CHANGE_UPDATE, row, 1u);
            for (k = 0u; k < 3u; ++k) {
                rd_update(&r);
                told = told || r.news.name;
                LNV_CHECK(r.news.to == 0u && !r.news.screen);
            }
            LNV_CHECK_EQ_INT(told, row == 1u);
        }
        LNV_CHECK_EQ_U64(r.t.cursor, on);
        RD_EXPECT(&r, "34 B|34 A|32 B1!, A1!|32 B2!, A2!|32 B3, A3|5 D1!|5 D2!|5 D3|");
    }

    /* The header sorts, as it does under the mouse, and says how. */
    {
        const LnvSemanticId b = lnv_semantic_id_virtual(table, LNV_SCROLL_PART_ID), a = lnv_semantic_id_virtual(table, LNV_SCROLL_PART_ID + 1u);
        LnvSemanticInfo info = lnv_semantic_info_init();
        LnvTableColumnState states[2];
        LnvSortDirection dir = LNV_SORT_NONE;
        uint32_t col = 99u, n = 0u;
        LNV_CHECK_OK(lnv_ui_semantic_action_ex(r.f.ui, b, LNV_SEM_ACTION_CLICK, NULL));
        rd_update(&r);
        RD_EXPECT(&r, "34 B=Sorted ascending|34 A|32 B1!, A1!|32 B2!, A2!|32 B3, A3|5 D1!|5 D2!|5 D3|");
        lnv_a11y_reached_(&r.t, lnv_a11y_number_(&r.t.ids, b));
        LNV_CHECK_OK(lnv_ui_semantic_action_ex(r.f.ui, b, LNV_SEM_ACTION_CLICK, NULL));
        rd_update(&r);
        LNV_CHECK(r.told && r.news.value);
        LNV_CHECK_OK(lnv_table_view_get_sort_state(r.f.ui, table, &col, &dir, NULL, NULL));
        LNV_CHECK(col == 1u && dir == LNV_SORT_DESC);
        LNV_CHECK_OK(lnv_ui_semantic_action_ex(r.f.ui, a, LNV_SEM_ACTION_CLICK, NULL));
        rd_update(&r);
        LNV_CHECK(r.told && r.news.value);                              /* this one is not what it is sorted by any more */
        RD_EXPECT(&r, "34 B|34 A=Sorted ascending|32 B1!, A1!|32 B2!, A2!|32 B3, A3|5 D1!|5 D2!|5 D3|");

        lnv_a11y_reached_(&r.t, lnv_a11y_number_(&r.t.ids, b));
        LNV_CHECK_OK(lnv_ui_semantic_action_ex(r.f.ui, b, LNV_SEM_ACTION_CLICK, NULL));
        rd_update(&r);
        LNV_CHECK(r.told && r.news.value);                              /* and this one is now */

        /* The columns change places, one goes and comes again. */
        LNV_CHECK_OK(lnv_node_focus(r.f.ui, table, LNV_FOCUS_TAB));
        rd_update(&r);
        lnv_a11y_reached_(&r.t, lnv_a11y_number_(&r.t.ids, a));
        rd_update(&r);
        pk_key(&r.f, LNV_KEY_LEFT, LNV_MOD_ALT);
        rd_update(&r);
        LNV_CHECK(r.told && r.news.name);
        RD_EXPECT(&r, "34 A|34 B=Sorted ascending|32 A1!, B1!|32 A2!, B2!|32 A3, B3|5 D1!|5 D2!|5 D3|");
        states[0] = states[1] = lnv_table_column_state_default();
        states[0].column_id = 1u;
        states[0].hidden = true;
        LNV_CHECK_OK(lnv_table_view_set_column_states(r.f.ui, table, states, 1u));
        rd_update(&r);
        RD_EXPECT(&r, "34 A|32 A1!|32 A2!|32 A3|5 D1!|5 D2!|5 D3|");
        states[0].hidden = false;
        states[1].column_id = 0u;
        LNV_CHECK_OK(lnv_table_view_set_column_states(r.f.ui, table, states, 2u));
        rd_update(&r);
        RD_EXPECT(&r, "34 B=Sorted ascending|34 A|32 B1!, A1!|32 B2!, A2!|32 B3, A3|5 D1!|5 D2!|5 D3|");

        /* One that is beside the window comes into it when it is reached. */
        LNV_CHECK_OK(lnv_node_set_length(r.f.ui, table, LNV_PROP_WIDTH, lnv_length_dp(130.0f)));
        rd_update(&r);
        LNV_CHECK_OK(lnv_ui_semantic_info(r.f.ui, a, &info));
        LNV_CHECK(info.bounds_dip.x + info.bounds_dip.w > 131.0f);
        lnv_a11y_reached_(&r.t, lnv_a11y_number_(&r.t.ids, a));
        rd_update(&r);
        LNV_CHECK_OK(lnv_ui_semantic_info(r.f.ui, a, &info));
        LNV_CHECK(info.bounds_dip.x + info.bounds_dip.w <= 131.0f);
        LNV_CHECK_OK(lnv_node_set_length(r.f.ui, table, LNV_PROP_WIDTH, lnv_length_dp(580.0f)));
        rd_update(&r);

        /* A finger finds it, where it is drawn. */
        LNV_CHECK_OK(lnv_ui_semantic_info(r.f.ui, a, &info));
        LNV_CHECK(info.bounds_dip.w == cols[1].width_dip && info.bounds_dip.h > 10.0f && info.set_size == 0u);
        LNV_CHECK_EQ_U64(lnv_a11y_at_(&r.t, lnv_vec2(info.bounds_dip.x + 1.0f, info.bounds_dip.y + 5.0f)), lnv_a11y_number_(&r.t.ids, a));

        /* No sorting by the last one, and nothing is written there; what is hidden is not there; without a header there is none. */
        LNV_CHECK_EQ_INT(lnv_ui_semantic_info(r.f.ui, lnv_semantic_id_virtual(table, LNV_SCROLL_PART_ID + 2u), &info), LNV_ERR_NOT_FOUND);
        LNV_CHECK_EQ_INT(lnv_ui_semantic_info(r.f.ui, lnv_semantic_id_virtual(table, LNV_SCROLL_PART_ID + 3u), &info), LNV_ERR_NOT_FOUND);
        LNV_CHECK_EQ_INT(lnv_ui_semantic_info(r.f.ui, lnv_semantic_id_virtual(table, LNV_SCROLL_PART_ID + 4u), &info), LNV_ERR_NOT_FOUND);
        cols[0].sortable = false;
        cols[1].title_utf8 = "New";
        cols[2].hidden = false;
        LNV_CHECK_OK(lnv_table_view_set_columns(r.f.ui, table, cols, 4u));
        rd_update(&r);
        LNV_CHECK_EQ_INT(lnv_ui_semantic_action_ex(r.f.ui, b, LNV_SEM_ACTION_CLICK, NULL), LNV_ERR_UNSUPPORTED);
        RD_EXPECT(&r, "34 B|34 New|34 hidden|32 B1!, A1!, C1!|32 B2!, A2!, C2!|32 B3, A3, C3|5 D1!|5 D2!|5 D3|");
        m.count = 0u;
        rm_tell(&m, LNV_LIST_CHANGE_RESET, 0u, 0u);
        rd_update(&r);
        RD_EXPECT(&r, "34 B|34 New|34 hidden|");                                  /* also when there are no rows */
        states[0].hidden = true;
        LNV_CHECK_OK(lnv_table_view_set_column_states(r.f.ui, table, states, 1u));
        rd_update(&r);
        RD_EXPECT(&r, "34 New|34 hidden|");
        LNV_CHECK_OK(lnv_table_view_set_columns(r.f.ui, table, cols, 2u));
        rd_update(&r);
        RD_EXPECT(&r, "34 B|34 New|");
        LNV_CHECK_EQ_U64(lnv_a11y_at_(&r.t, lnv_vec2(575.0f, info.bounds_dip.y + 5.0f)), 0u);        /* beside the last one */
        LNV_CHECK_OK(lnv_node_set_bool(r.f.ui, table, LNV_PROP_SHOW_HEADER, false));
        rd_update(&r);
        (void)lnv_a11y_stops_(&r.t, &n);
        RD_EXPECT(&r, "");
    }
    rd_close(&r);
}

static LnvResult rtc_create(LnvUi *ui, uint32_t column, void *user, LnvNode *out)
{
    LnvNode row = {0u}, child = {0u};
    LnvResult r;
    LNV_UNUSED(user);
    r = lnv_node_create(ui, LNV_WIDGET_ROW, &row);
    if (r != LNV_OK) return r;
    if (column == 0u) {
        r = lnv_node_create(ui, LNV_WIDGET_TEXT, &child);
        if (r == LNV_OK) r = lnv_node_append(ui, row, child);
    } else if (column == 1u) {
        LnvNode btn = {0u};
        r = lnv_node_create(ui, LNV_WIDGET_TEXT, &child);
        if (r == LNV_OK) r = lnv_node_append(ui, row, child);
        if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn);
        if (r == LNV_OK) r = lnv_node_append(ui, row, btn);
    } else {
        r = lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &child);
        if (r == LNV_OK) r = lnv_node_append(ui, row, child);
    }
    if (r != LNV_OK) {
        lnv_node_destroy(ui, row);
        return r;
    }
    *out = row;
    return LNV_OK;
}

static void rtc_bind(LnvUi *ui, LnvNode cell, const LnvListModel *m, uint32_t row, uint32_t column, void *user)
{
    char text[32];
    uint32_t key = ((const RdModel *)m)->key[row];
    LnvNode first = lnv_node_first_child(ui, cell);
    LNV_UNUSED(user);
    if (column == 0u) {
        (void)snprintf(text, sizeof(text), "Name%u", (unsigned)key);
        (void)lnv_node_set_string(ui, first, LNV_PROP_TEXT, text);
    } else if (column == 1u) {
        LnvNode second = lnv_node_next_sibling(ui, first);
        (void)snprintf(text, sizeof(text), "State%u", (unsigned)key);
        (void)lnv_node_set_string(ui, first, LNV_PROP_TEXT, text);
        (void)snprintf(text, sizeof(text), "Edit%u", (unsigned)key);
        (void)lnv_node_set_string(ui, second, LNV_PROP_TEXT, text);
    } else {
        (void)snprintf(text, sizeof(text), "Note%u", (unsigned)key);
        (void)lnv_node_set_string(ui, first, LNV_PROP_PLACEHOLDER, text);
    }
}

/* KI-1075: TableView rows already read their cells; plain Row cells (role TABLE_CELL) must not stop
 * separately, while interactive controls inside those cells still stop. */
static void test_table_cell_containers(void)
{
    static RdModel m;
    static const char *const k_titles[3] = {"Name", "Action", "Input"};
    LnvTableCellDelegate del = lnv_table_cell_delegate_default();
    LnvTableColumnDesc cols[3];
    LnvNode table = {0u};
    LnvWidgetClassDesc d_tbl = lnv_widget_class_desc_default();
    LnvWidgetClassDesc d_row = lnv_widget_class_desc_default();
    LnvWidgetClassDesc d_cell = lnv_widget_class_desc_default();
    LnvWidgetClassId cid_tbl = 0u, cid_row = 0u, cid_cell = 0u;
    uint32_t i;
    Rd r;
    if (!rd_open(&r)) return;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(r.f.ui, LNV_WIDGETS_PRO));
    memset(&m, 0, sizeof(m));
    m.base.vtbl = &k_rm;
    m.count = 2u;
    m.key[0] = 1u;
    m.key[1] = 2u;
    for (i = 0u; i < 3u; ++i) {
        cols[i] = lnv_table_column_desc_default();
        cols[i].column_id = i;
        cols[i].title_utf8 = k_titles[i];
    }
    del.create_cell = rtc_create;
    del.bind_cell = rtc_bind;
    LNV_CHECK_OK(lnv_node_create(r.f.ui, LNV_WIDGET_TABLE_VIEW, &table));
    LNV_CHECK_OK(lnv_node_set_length(r.f.ui, table, LNV_PROP_WIDTH, lnv_length_dp(580.0f)));
    LNV_CHECK_OK(lnv_node_set_length(r.f.ui, table, LNV_PROP_HEIGHT, lnv_length_dp(300.0f)));
    LNV_CHECK_OK(lnv_node_append(r.f.ui, rd_root(&r), table));
    LNV_CHECK_OK(lnv_table_view_set_columns(r.f.ui, table, cols, 3u));
    LNV_CHECK_OK(lnv_table_view_set_delegate(r.f.ui, table, &del));
    LNV_CHECK_OK(lnv_table_view_set_model(r.f.ui, table, &m.base));
    for (i = 0u; i < 3u; ++i) rd_update(&r);
    RD_EXPECT(&r, "34 Name|34 Action|34 Input|32 Name1, State1|32 Name2, State2|5 Edit1|11 Note1|5 Edit2|11 Note2|");

    /* A custom table without self-reading virtual rows still stops on its TABLE_CELL nodes. */
    lnv_node_destroy(r.f.ui, table);
    d_tbl.name = "RdCustomTbl";
    d_tbl.content = LNV_CONTENT_MULTIPLE;
    d_tbl.semantic_role = LNV_ROLE_TABLE;
    d_row.name = "RdCustomRow";
    d_row.content = LNV_CONTENT_MULTIPLE;
    d_row.semantic_role = LNV_ROLE_TABLE_ROW;
    d_cell.name = "RdCustomCell";
    d_cell.content = LNV_CONTENT_MULTIPLE;
    d_cell.semantic_role = LNV_ROLE_TABLE_CELL;
    LNV_CHECK_OK(lnv_ui_register_widget(r.f.ui, &d_tbl, &cid_tbl));
    LNV_CHECK_OK(lnv_ui_register_widget(r.f.ui, &d_row, &cid_row));
    LNV_CHECK_OK(lnv_ui_register_widget(r.f.ui, &d_cell, &cid_cell));
    {
        LnvNode ct = rd_add(&r, cid_tbl, rd_root(&r), NULL);
        LnvNode cr = rd_add(&r, cid_row, ct, NULL);
        LnvNode cc = rd_add(&r, cid_cell, cr, NULL);
        rd_add(&r, LNV_WIDGET_TEXT, cc, "ManualCell");
    }
    rd_update(&r);
    RD_EXPECT(&r, "33 ManualCell|");
    rd_close(&r);
}

/* ==== What has happened ====================================================================== */

static void test_news(void)
{
    Rd r;
    LnvNode a, b, bar, dialog = {0u};
    uint32_t n;
    bool now = false;
    const char *say;
    if (!rd_open(&r)) return;
    a = rd_add(&r, LNV_WIDGET_BUTTON, rd_root(&r), "A");
    b = rd_add(&r, LNV_WIDGET_BUTTON, rd_root(&r), "B");
    bar = rd_add(&r, LNV_WIDGET_PROGRESS_BAR, rd_root(&r), "Copying");
    rd_update(&r);
    LNV_CHECK(!r.told);                                                 /* nobody has asked yet */
    (void)lnv_a11y_stops_(&r.t, &n);
    LNV_CHECK_EQ_U64(n, 3u);
    rd_update(&r);
    LNV_CHECK(!r.told);

    /* Only what the cursor is on is told about, and a progress bar once in a second. */
    lnv_a11y_reached_(&r.t, rd_number(&r, a));
    LNV_CHECK_OK(lnv_node_set_float(r.f.ui, bar, LNV_PROP_VALUE, 0.1f));
    rd_update(&r);
    LNV_CHECK(!r.told);
    LNV_CHECK_OK(lnv_node_set_string(r.f.ui, a, LNV_PROP_TEXT, "AA"));
    rd_update(&r);
    LNV_CHECK(r.told && r.news.name && !r.news.layout && !r.news.screen);
    lnv_a11y_reached_(&r.t, rd_number(&r, bar));
    for (n = 0u; n < 2u; ++n) {
        LNV_CHECK_OK(lnv_node_set_float(r.f.ui, bar, LNV_PROP_VALUE, 0.2f + 0.1f * (float)n));
        rd_update(&r);
        LNV_CHECK_EQ_INT(r.news.value, n == 0u);
    }
    r.ns += 2 * LNV_NS_PER_SEC;
    rd_update(&r);
    LNV_CHECK(r.news.value);                                            /* what was held back */

    /* The keys move the cursor too. */
    LNV_CHECK_OK(lnv_node_focus(r.f.ui, b, LNV_FOCUS_TAB));
    rd_update(&r);
    LNV_CHECK(r.news.layout && r.news.to == rd_number(&r, b) && r.t.cursor == r.news.to);

    /* A dialog: only what is in it, and afterwards back to where it was. */
    LNV_CHECK_OK(lnv_node_create(r.f.ui, LNV_WIDGET_DIALOG, &dialog));
    rd_add(&r, LNV_WIDGET_BUTTON, dialog, "Yes");
    LNV_CHECK_OK(lnv_dialog_open(r.f.ui, dialog, b));
    rd_update(&r);
    rd_update(&r);
    LNV_CHECK(strstr(rd_all(&r), "5 Yes|") != NULL && strstr(r.text, "AA") == NULL);
    LNV_CHECK(lnv_a11y_is_stop_(&r.t, r.t.cursor));
    lnv_dialog_close(r.f.ui, dialog, 0);
    for (n = 0u; n < 60u && !r.news.screen; ++n) rd_update(&r);
    LNV_CHECK(r.news.screen);
    LNV_CHECK_EQ_U64(r.news.to, rd_number(&r, b));

    /* Announcements, in their order, each once. */
    LNV_CHECK_OK(lnv_ui_semantic_announce(r.f.ui, lnv_semantic_id_node(a), LNV_LIVE_POLITE, "Saved"));
    LNV_CHECK_OK(lnv_ui_semantic_announce(r.f.ui, lnv_semantic_id_node(b), LNV_LIVE_ASSERTIVE, "No more room"));
    rd_update(&r);
    LNV_CHECK(r.told);
    say = lnv_a11y_say_(&r.t, &now);
    LNV_CHECK(say != NULL && strcmp(say, "Saved") == 0 && !now);
    say = lnv_a11y_say_(&r.t, &now);
    LNV_CHECK(say != NULL && strcmp(say, "No more room") == 0 && now);
    LNV_CHECK(lnv_a11y_say_(&r.t, &now) == NULL);
    rd_update(&r);
    LNV_CHECK(!r.told);
    rd_close(&r);
}

/* On iOS another object stands for the field while UIKit edits its text. That and the news are told as one thing. */
static void test_an_edited_field(void)
{
    Rd r;
    LnvNode page, a, b, made, dialog = {0u}, over = {0u}, form, yes, inside;
    uint32_t n, is = 0u;
    if (!rd_open(&r)) return;
    page = rd_add(&r, LNV_WIDGET_COLUMN, rd_root(&r), NULL);
    a = rd_add(&r, LNV_WIDGET_TEXT_FIELD, page, "A");
    b = rd_add(&r, LNV_WIDGET_TEXT_FIELD, page, "B");
    rd_update(&r);
    (void)lnv_a11y_stops_(&r.t, &n);

    /* A field gets the keys, and only then the keyboard comes: between two updates the platform says so. */
    LNV_CHECK_OK(lnv_node_focus(r.f.ui, a, LNV_FOCUS_POINTER));
    LNV_CHECK(rd_edits(&r, false, 0u, &is) && r.news.layout && r.news.to == rd_number(&r, a) && is == 0u);
    LNV_CHECK_EQ_U64(lnv_a11y_edited_(&r.t), rd_number(&r, a));
    LNV_CHECK(!rd_edits(&r, true, rd_number(&r, a), &is) && is == rd_number(&r, a));

    /* The application goes on to the next one ("next" on the keyboard). */
    LNV_CHECK_OK(lnv_node_focus(r.f.ui, b, LNV_FOCUS_PROGRAM));
    LNV_CHECK(rd_edits(&r, true, rd_number(&r, a), &is) && r.news.layout && !r.news.screen && is == rd_number(&r, b));
    LNV_CHECK(r.news.to == is && r.t.cursor == is);
    LNV_CHECK(!rd_edits(&r, true, is, &is) && r.news.to == 0u);

    /* To one that this very update has made: it is told of, and not the one before it. */
    made = rd_add(&r, LNV_WIDGET_TEXT_FIELD, page, "Made");
    LNV_CHECK_OK(lnv_node_focus(r.f.ui, made, LNV_FOCUS_PROGRAM));
    LNV_CHECK(rd_edits(&r, true, is, &is) && r.news.layout && is != 0u && is == rd_number(&r, made) && r.news.to == is);

    /* A screen that begins in a field: that is the news, and where to begin. */
    LNV_CHECK_OK(lnv_node_create(r.f.ui, LNV_WIDGET_DIALOG, &dialog));
    form = rd_add(&r, LNV_WIDGET_COLUMN, dialog, NULL);
    yes = rd_add(&r, LNV_WIDGET_BUTTON, form, "Yes");
    inside = rd_add(&r, LNV_WIDGET_TEXT_FIELD, form, "Inside");
    LNV_CHECK_OK(lnv_dialog_open(r.f.ui, dialog, made));
    LNV_CHECK_OK(lnv_node_focus(r.f.ui, inside, LNV_FOCUS_PROGRAM));
    LNV_CHECK(rd_edits(&r, true, is, &is) && r.news.screen && !r.news.layout);
    LNV_CHECK(is == rd_number(&r, inside) && r.news.to == is && r.t.cursor == is);

    /* The keyboard goes: the element itself again. */
    LNV_CHECK(rd_edits(&r, false, is, &is) && is == 0u && r.news.layout && !r.news.screen && r.news.to == rd_number(&r, inside));
    LNV_CHECK(!rd_edits(&r, false, 0u, &is));

    /* The cursor has gone on to the button, and then the keyboard comes: back to the field, and what is under the cursor is that. */
    lnv_a11y_reached_(&r.t, rd_number(&r, yes));
    LNV_CHECK(r.t.cursor == rd_number(&r, yes));
    LNV_CHECK(rd_edits(&r, true, 0u, &is) && is == rd_number(&r, inside) && r.news.layout && r.news.to == is && r.t.cursor == is);

    /* The field that is edited goes over to another screen, and stays the one that is edited: it is not begun at the button before it. */
    LNV_CHECK_OK(lnv_node_create(r.f.ui, LNV_WIDGET_DIALOG, &over));
    form = rd_add(&r, LNV_WIDGET_COLUMN, over, NULL);
    (void)rd_add(&r, LNV_WIDGET_BUTTON, form, "No");
    LNV_CHECK_OK(lnv_node_append(r.f.ui, form, inside));
    LNV_CHECK_OK(lnv_dialog_open(r.f.ui, over, made));
    LNV_CHECK_OK(lnv_node_focus(r.f.ui, inside, LNV_FOCUS_PROGRAM));
    LNV_CHECK(rd_edits(&r, true, is, &is) && is == rd_number(&r, inside) && r.news.screen && r.news.to == is && r.t.cursor == is);
    rd_close(&r);
}

/* Twenty numbers that move in every update, and somebody holds one of them. */
static void test_notes(void)
{
    LnvA11yNotes_ n;
    uint32_t i, held = 0u, under = 0u;
    memset(&n, 0, sizeof(n));
    for (i = 1u; i <= 18u; ++i) lnv_a11y_note_(&n, i, LNV_SEM_EVENT_VALUE_CHANGED, 19u, 20u);
    LNV_CHECK_EQ_U64(n.at[LNV_A11Y_NOTES_ - 1u].number, LNV_A11Y_NOTES_);           /* any other one waits for the next update */
    for (; i <= 20u; ++i) lnv_a11y_note_(&n, i, LNV_SEM_EVENT_VALUE_CHANGED, 19u, 20u);
    lnv_a11y_note_(&n, 19u, LNV_SEM_EVENT_VALUE_CHANGED, 19u, 20u);
    lnv_a11y_note_(&n, 19u, LNV_SEM_EVENT_STATE_CHANGED, 19u, 20u);
    LNV_CHECK_EQ_U64(n.count, LNV_A11Y_NOTES_);
    for (i = 0u; i < n.count; ++i) {
        held += n.at[i].number == 19u ? 1u : 0u;
        under += n.at[i].number == 20u ? 1u : 0u;
    }
    LNV_CHECK(held == 2u && under == 1u);
    for (i = 0u; i < n.count; ++i) n.at[i].number = i % 2u == 0u ? 19u : 20u;       /* nothing that could go */
    lnv_a11y_note_(&n, 19u, LNV_SEM_EVENT_NAME_CHANGED, 19u, 20u);
    LNV_CHECK_EQ_U64(n.count, LNV_A11Y_NOTES_);
}

/* A button that has no name of its own is called what is written in it. The event says that the text has changed, and not the button. */
static void test_a_name_from_inside(void)
{
    Rd r;
    LnvNode play, stop, label, other;
    uint32_t n;
    if (!rd_open(&r)) return;
    play = rd_add(&r, LNV_WIDGET_BUTTON, rd_root(&r), NULL);
    label = rd_add(&r, LNV_WIDGET_TEXT, play, "Play");
    stop = rd_add(&r, LNV_WIDGET_BUTTON, rd_root(&r), NULL);
    other = rd_add(&r, LNV_WIDGET_TEXT, stop, "Stop");
    rd_update(&r);
    RD_EXPECT(&r, "5 Play|5 Stop|");
    (void)lnv_a11y_stops_(&r.t, &n);
    lnv_a11y_reached_(&r.t, rd_number(&r, play));

    LNV_CHECK_OK(lnv_node_set_string(r.f.ui, other, LNV_PROP_TEXT, "End"));
    rd_update(&r);
    LNV_CHECK(!r.told);
    LNV_CHECK_OK(lnv_node_set_string(r.f.ui, label, LNV_PROP_TEXT, "Pause"));
    rd_update(&r);
    LNV_CHECK(r.told && r.news.name && !r.news.layout && !r.news.screen);
    rd_update(&r);
    LNV_CHECK(!r.told);
    LNV_CHECK_OK(lnv_node_set_string(r.f.ui, label, LNV_PROP_TEXT, "Play"));        /* and back */
    rd_update(&r);
    LNV_CHECK(r.told && r.news.name);

    /* Nothing of it is to be seen any more, and then something else is: that changes the name as well. */
    LNV_CHECK_OK(lnv_node_detach(r.f.ui, label));
    rd_update(&r);
    LNV_CHECK(r.told && r.news.name && r.news.to == 0u);
    LNV_CHECK_OK(lnv_node_append(r.f.ui, play, label));
    rd_update(&r);
    LNV_CHECK(r.told && r.news.name && r.news.to == 0u);

    /* The keys have brought the cursor to another one: what is told is what has changed since. */
    LNV_CHECK_OK(lnv_node_focus(r.f.ui, stop, LNV_FOCUS_TAB));
    LNV_CHECK_OK(lnv_node_set_string(r.f.ui, other, LNV_PROP_TEXT, "Halt"));
    rd_update(&r);
    LNV_CHECK(r.news.to == rd_number(&r, stop) && !r.news.name);
    rd_update(&r);
    LNV_CHECK(!r.told);
    LNV_CHECK_OK(lnv_node_set_string(r.f.ui, other, LNV_PROP_TEXT, "Stop"));
    rd_update(&r);
    LNV_CHECK(r.told && r.news.name);
    rd_close(&r);
}

/* The list of a combo box is what comes next after it, and afterwards one is on the box again. */
static void test_a_combo_box(void)
{
    static const char *const k_items[] = {"Red", "Green", "Blue"};
    Rd r;
    LnvNode page, box;
    uint32_t n = 0u, i, items[3];
    const LnvA11yStop_ *s;
    LnvSemanticInfo info = lnv_semantic_info_init();
    LnvRect at, was;
    const char *many[40];
    if (!rd_open(&r)) return;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(r.f.ui, LNV_WIDGETS_PRO));
    page = rd_add(&r, LNV_WIDGET_COLUMN, rd_root(&r), NULL);
    rd_add(&r, LNV_WIDGET_BUTTON, page, "Before");
    box = rd_add(&r, LNV_WIDGET_COMBO_BOX, page, NULL);
    LNV_CHECK_OK(lnv_node_set_string(r.f.ui, box, LNV_PROP_ACCESSIBLE_NAME, "Colour"));
    LNV_CHECK_OK(lnv_combo_box_set_items(r.f.ui, box, k_items, 3u));
    rd_add(&r, LNV_WIDGET_BUTTON, page, "After");
    rd_update(&r);
    RD_EXPECT(&r, "5 Before|27 Colour|5 After|");
    lnv_a11y_reached_(&r.t, rd_number(&r, box));
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(r.f.ui, lnv_semantic_id_node(box), LNV_SEM_ACTION_EXPAND, NULL));
    for (i = 0u; i < 20u; ++i) rd_update(&r);
    RD_EXPECT(&r, "5 Before|27 Colour|17 Red|17 Green|17 Blue|5 After|");            /* each once */
    LNV_CHECK_EQ_U64(r.t.cursor, rd_number(&r, box));
    s = lnv_a11y_stops_(&r.t, &n);
    LNV_REQUIRE(n == 6u);
    for (i = 0u; i < 3u; ++i) items[i] = s[2u + i].number;

    /* They are below the box, one after the other, and that is where a finger finds them. */
    at = lnv_node_window_bounds(r.f.ui, box);
    for (i = 0u; i < 3u; ++i) {
        was = at;
        info = lnv_semantic_info_init();
        LNV_CHECK_OK(lnv_ui_semantic_info(r.f.ui, lnv_a11y_id_(&r.t.ids, items[i]), &info));
        at = info.bounds_dip;
        LNV_CHECK(at.w > 40.0f && at.h > 10.0f && at.y >= was.y + was.h - 0.01f);
        LNV_CHECK_EQ_U64(info.pos_in_set, i + 1u);
        LNV_CHECK_EQ_U64(info.set_size, 3u);
        LNV_CHECK_EQ_U64(lnv_a11y_at_(&r.t, lnv_vec2(at.x + at.w * 0.5f, at.y + at.h * 0.5f)), items[i]);
    }

    /* One is taken: back on the box, wherever one was. */
    lnv_a11y_reached_(&r.t, items[1]);
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(r.f.ui, lnv_a11y_id_(&r.t.ids, items[1]), LNV_SEM_ACTION_CLICK, NULL));
    for (i = 0u; i < 20u; ++i) rd_update(&r);
    RD_EXPECT(&r, "5 Before|27 Colour=Green|5 After|");
    LNV_CHECK_EQ_U64(r.t.cursor, rd_number(&r, box));

    /* More than there is room for: each is shown when it is reached. */
    for (i = 0u; i < 40u; ++i) many[i] = k_items[i % 3u];
    LNV_CHECK_OK(lnv_combo_box_set_items(r.f.ui, box, many, 40u));
    LNV_CHECK_OK(lnv_combo_box_set_open(r.f.ui, box, true));
    for (i = 0u; i < 20u; ++i) rd_update(&r);
    s = lnv_a11y_stops_(&r.t, &n);
    LNV_REQUIRE(n == 43u);
    items[0] = s[2u + 30u].number;
    lnv_a11y_reached_(&r.t, items[0]);
    for (i = 0u; i < 20u; ++i) rd_update(&r);
    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(r.f.ui, lnv_a11y_id_(&r.t.ids, items[0]), &info));
    at = info.bounds_dip;
    LNV_CHECK_EQ_U64(lnv_a11y_at_(&r.t, lnv_vec2(at.x + at.w * 0.5f, at.y + at.h * 0.5f)), items[0]);
    rd_close(&r);
}

/* Names that change all the time do not have the stops looked for each time, unless there is no name any more or there is one now. */
static void test_a_clock(void)
{
    Rd r;
    LnvNode clock, label, many[40];
    uint32_t n, i, pass;
    char text[16];
    LnvValue v;
    memset(&v, 0, sizeof(v));
    if (!rd_open(&r)) return;
    clock = rd_add(&r, LNV_WIDGET_TEXT, rd_root(&r), "0:00");
    label = rd_add(&r, LNV_WIDGET_TEXT, rd_add(&r, LNV_WIDGET_BUTTON, rd_root(&r), NULL), "0:00");
    rd_update(&r);
    (void)lnv_a11y_stops_(&r.t, &n);
    lnv_a11y_reached_(&r.t, rd_number(&r, lnv_node_parent(r.f.ui, label)));
    pass = r.t.pass;
    for (i = 1u; i < 20u; ++i) {
        (void)snprintf(text, sizeof(text), "0:%02u", (unsigned)i);
        LNV_CHECK_OK(lnv_node_set_string(r.f.ui, clock, LNV_PROP_TEXT, text));
        rd_update(&r);
        LNV_CHECK(!r.told);
        LNV_CHECK_OK(lnv_node_set_string(r.f.ui, label, LNV_PROP_TEXT, text));
        rd_update(&r);
        LNV_CHECK(r.told && r.news.name);
    }
    LNV_CHECK_EQ_U64(r.t.pass, pass + 2u);                              /* the first time of each */
    RD_EXPECT(&r, "3 0:19|5 0:19|");

    LNV_CHECK_OK(lnv_node_set_string(r.f.ui, clock, LNV_PROP_TEXT, ""));
    rd_update(&r);
    RD_EXPECT(&r, "5 0:19|");
    LNV_CHECK_OK(lnv_node_set_string(r.f.ui, clock, LNV_PROP_TEXT, "1:00"));
    rd_update(&r);
    RD_EXPECT(&r, "3 1:00|5 0:19|");

    /* It loses its name where nobody hears of it. */
    LNV_CHECK_OK(lnv_node_set_string(r.f.ui, clock, LNV_PROP_TEXT, "1:01"));
    rd_update(&r);
    lnv_node_detach(r.f.ui, clock);
    LNV_CHECK_OK(lnv_node_set_string(r.f.ui, clock, LNV_PROP_TEXT, ""));
    rd_update(&r);
    LNV_CHECK_OK(lnv_node_append(r.f.ui, rd_root(&r), clock));
    rd_update(&r);
    RD_EXPECT(&r, "5 0:19|");
    LNV_CHECK_OK(lnv_node_set_string(r.f.ui, clock, LNV_PROP_TEXT, "1:02"));
    rd_update(&r);
    RD_EXPECT(&r, "5 0:19|3 1:02|");

    /* What is hidden does not even say so. */
    v.type = LNV_VALUE_ENUM;
    v.u.bits = LNV_PROP_ACCESSIBLE_HIDDEN_SUBTREE;
    LNV_CHECK_OK(lnv_node_set(r.f.ui, clock, LNV_PROP_ACCESSIBLE_HIDDEN, &v));
    rd_update(&r);
    LNV_CHECK_OK(lnv_node_set_string(r.f.ui, clock, LNV_PROP_TEXT, ""));
    rd_update(&r);
    v.u.bits = LNV_PROP_ACCESSIBLE_HIDDEN_NONE;
    LNV_CHECK_OK(lnv_node_set(r.f.ui, clock, LNV_PROP_ACCESSIBLE_HIDDEN, &v));
    rd_update(&r);
    RD_EXPECT(&r, "5 0:19|");
    LNV_CHECK_OK(lnv_node_set_string(r.f.ui, clock, LNV_PROP_TEXT, "1:03"));
    rd_update(&r);
    RD_EXPECT(&r, "5 0:19|3 1:03|");

    /* More at once than it takes notes of, and only the last ones are new. */
    for (i = 0u; i < 40u; ++i) many[i] = rd_add(&r, LNV_WIDGET_TEXT, rd_root(&r), i < 32u ? "w" : NULL);
    rd_update(&r);
    for (n = 0u; n < 2u; ++n) {
        for (i = 0u; i < (n == 0u ? 32u : 40u); ++i) LNV_CHECK_OK(lnv_node_set_string(r.f.ui, many[i], LNV_PROP_TEXT, n == 0u ? "x" : "y"));
        rd_update(&r);
    }
    (void)lnv_a11y_stops_(&r.t, &n);
    LNV_CHECK_EQ_U64(n, 42u);
    rd_close(&r);
}

/* Without memory there is less to hear, and nothing worse; with memory again there is all of it. */
static void test_no_memory(void)
{
    uint32_t after;
    for (after = 0u; after < 24u; ++after) {
        static RdModel m;
        Rd r;
        LnvStrBuf text;
        LnvA11yNode_ node;
        const LnvA11yStop_ *s;
        uint32_t n = 0u;
        if (!rd_open(&r)) return;
        rd_list(&r, &m, 50u);
        rd_add(&r, LNV_WIDGET_BUTTON, rd_root(&r), "End");
        rd_update(&r);
        lnv_tracking_allocator_fail_after(&r.f.tr, (int64_t)after);
        s = lnv_a11y_stops_(&r.t, &n);
        lnv_strbuf_init(&text, &r.f.tr.iface);
        if (n != 0u) (void)lnv_a11y_read_(r.f.ui, s[0].id, &text, &node);
        lnv_tracking_allocator_fail_after(&r.f.tr, -1);
        lnv_strbuf_destroy(&text);
        rd_update(&r);
        LNV_CHECK(rd_row(&r, 1u) != 0u && strstr(rd_all(&r), "5 End|") != NULL);
        rd_close(&r);
    }
}

LNV_TEST_SUITE(ui_reader) = {
    {"ui.reader.merges", test_merges},
    {"ui.reader.without_a_name", test_without_a_name},
    {"ui.reader.heard_of_clicks", test_heard_of_clicks},
    {"ui.reader.blank_text", test_blank_text},
    {"ui.reader.long_name", test_long_name},
    {"ui.reader.numbers", test_numbers},
    {"ui.reader.through_a_list", test_through_a_list},
    {"ui.reader.pages_and_places", test_pages_and_places},
    {"ui.reader.headings", test_headings},
    {"ui.reader.rows_are_used_again", test_rows_are_used_again},
    {"ui.reader.the_row_goes", test_the_row_goes},
    {"ui.reader.a_table", test_a_table},
    {"ui.reader.table_cell_containers", test_table_cell_containers},
    {"ui.reader.news", test_news},
    {"ui.reader.an_edited_field", test_an_edited_field},
    {"ui.reader.notes", test_notes},
    {"ui.reader.a_name_from_inside", test_a_name_from_inside},
    {"ui.reader.a_combo_box", test_a_combo_box},
    {"ui.reader.a_clock", test_a_clock},
    {"ui.reader.no_memory", test_no_memory},
};
LNV_TEST_SUITE_COUNT(ui_reader);
