/*
 * Lunivect UI tests - FontPicker (RFC-0041 section 9).
 * SPDX-License-Identifier: MIT
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1 /* mkdtemp, setenv */
#endif
#include "picker_ui.h"
#include "test_named_font.h"
#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_TEST_FONTCONFIG)
#  include "test_font_folder.h"
#  define FP_FOLDER_ 1
#endif

#define FP_ZH_HEI "\xE9\xBB\x91\xE4\xBD\x93"   /* 黑体 */
#define FP_ZH_SONG "\xE5\xAE\x8B\xE4\xBD\x93"  /* 宋体 */

typedef struct FpFont {
    const char *name, *zh;   /* zh: NULL if it has no other name */
    uint32_t flags;
} FpFont;

/* In the order of the English names; Base is the font of the UI. */
static const FpFont fp_fonts[] = {
    {"Another \"Hand\", 2", NULL, 0u}, {"Base", NULL, 0u}, {"Dingbats", NULL, LNV_TEST_FONT_SYMBOL_PANOSE},
    {"New Hei", FP_ZH_HEI, 0u}, {"New Hei Light", NULL, 0u}, {"Old Song", FP_ZH_SONG, 0u}, {"Zed", NULL, 0u},
};
#define FP_FONTS_ (sizeof(fp_fonts) / sizeof(fp_fonts[0]))
#define FP_ALL_ "Another \"Hand\", 2|Base|Dingbats|New Hei|New Hei Light|Old Song|Zed"

typedef struct FpUi {
    PkUi ui;
    LnvFontSource sources[FP_FONTS_];
    uint8_t *data[FP_FONTS_];
    LnvNode combo, field;
} FpUi;

static uint8_t *fp_make_font(const FpFont *font, size_t *out_size)
{
    LnvTestFontName names[2];
    size_t base_size = 0u;
    uint8_t *base = lnv_build_synth_multiscript_ttf("Base", &base_size), *made;
    names[0].name_id = names[1].name_id = 1u;
    names[0].language = 0x0409u;
    names[0].text = font->name;
    names[1].language = 0x0804u;
    names[1].text = font->zh;
    made = lnv_test_font_renamed(base, names, font->zh != NULL ? 2u : 1u, font->flags, out_size);
    free(base);
    return made;
}

/* What pk_open_fonts cannot do: the control, at (40, 30) and 260 wide. */
static void fp_add(FpUi *f, LnvNode *out_area)
{
    LnvNode area = {0u};
    LnvUi *ui = f->ui.ui;
    LNV_CHECK_OK(lnv_ui_register_widget_font_picker(ui));   /* brings the rest */
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &area));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), area));
    LNV_CHECK_OK(lnv_node_set_string(ui, area, LNV_PROP_FONT_FAMILY, "Base"));
    LNV_CHECK_OK(lnv_node_set_string(ui, area, LNV_PROP_LANG, "en"));   /* and not that of the computer */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_FONT_PICKER, &f->ui.node) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, area, f->ui.node));
    LNV_CHECK_OK(lnv_node_set_length(ui, f->ui.node, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, f->ui.node, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(30.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, f->ui.node, LNV_PROP_WIDTH, lnv_length_dp(260.0f)));
    f->combo = lnv_node_first_child(ui, f->ui.node);
    f->field = lnv_node_first_child(ui, f->combo);
    pk_listen(&f->ui);
    if (out_area != NULL) *out_area = area;
}

static bool fp_open(FpUi *f, bool gpu)
{
    LnvFontCollectionDesc cd = lnv_font_collection_desc_default();
    size_t i;
    memset(f, 0, sizeof(*f));
    for (i = 0u; i < FP_FONTS_; ++i) {
        LnvFontSource *src = &f->sources[FP_FONTS_ - 1u - i];   /* the first one is taken for every name that is not found */
        f->data[i] = fp_make_font(&fp_fonts[i], &src->data_size);
        src->data = f->data[i];
    }
    cd.sources = f->sources;
    cd.source_count = (uint32_t)FP_FONTS_;
    cd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    if (!pk_open_fonts(&f->ui, gpu, &cd)) {
        for (i = 0u; i < FP_FONTS_; ++i) free(f->data[i]);
        return false;
    }
    fp_add(f, NULL);
    pk_step(&f->ui);
    return true;
}

static void fp_close(FpUi *f)
{
    size_t i;
    pk_close(&f->ui);
    for (i = 0u; i < FP_FONTS_; ++i) free(f->data[i]);
}

static const char *fp_family(FpUi *f)
{
    LnvValue v;
    LNV_CHECK_OK(lnv_node_get(f->ui.ui, f->ui.node, LNV_PROP_FAMILY, &v));
    return v.type == LNV_VALUE_STRING && v.u.str.ptr != NULL ? v.u.str.ptr : "";
}

/* What the field shows. */
static const char *fp_text(FpUi *f)
{
    LnvValue v;
    LNV_CHECK_OK(lnv_node_get(f->ui.ui, f->field, LNV_PROP_TEXT, &v));
    return v.type == LNV_VALUE_STRING && v.u.str.ptr != NULL ? v.u.str.ptr : "";
}

static bool fp_is_open(FpUi *f)
{
    LnvValue v;
    LNV_CHECK_OK(lnv_node_get(f->ui.ui, f->ui.node, LNV_PROP_OPEN, &v));
    LNV_CHECK_EQ_INT(v.u.b, f->ui.ui->popups.count > 0u);
    return v.u.b;
}

/* The names in the open list, with '|' between them; "-": the list is closed. */
static const char *fp_items(FpUi *f)
{
    static char out[1024];
    LnvSemanticId ids[64];
    const uint32_t count = lnv_ui_semantic_children_ex(f->ui.ui, lnv_semantic_id_node(f->combo), ids, 64u);
    size_t len = 0u;
    uint32_t i;
    out[0] = '\0';
    if (!fp_is_open(f)) return "-";
    for (i = 0u; i < count && i < 64u; ++i) {
        LnvSemanticInfo si = lnv_semantic_info_init();
        int n;
        if (ids[i].sub_id == 0u) continue;   /* the field */
        LNV_CHECK_OK(lnv_ui_semantic_info(f->ui.ui, ids[i], &si));
        n = snprintf(out + len, sizeof(out) - len, "%s%s", len > 0u ? "|" : "", si.base.name);
        LNV_CHECK(n >= 0 && (size_t)n < sizeof(out) - len);
        if (n < 0 || (size_t)n >= sizeof(out) - len) break;
        len += (size_t)n;
    }
    return out;
}

/* The number of the item with this name, for screen readers; 0: there is none. */
static uint32_t fp_sub(FpUi *f, const char *name)
{
    LnvSemanticId ids[64];
    const uint32_t count = lnv_ui_semantic_children_ex(f->ui.ui, lnv_semantic_id_node(f->combo), ids, 64u);
    uint32_t i;
    for (i = 0u; i < count && i < 64u; ++i) {
        LnvSemanticInfo si = lnv_semantic_info_init();
        if (ids[i].sub_id == 0u) continue;
        LNV_CHECK_OK(lnv_ui_semantic_info(f->ui.ui, ids[i], &si));
        if (strcmp(si.base.name, name) == 0) return ids[i].sub_id;
    }
    return 0u;
}

/* The one that the keyboard is at. */
static const char *fp_at(FpUi *f)
{
    LnvSemanticId ids[64];
    const uint32_t count = lnv_ui_semantic_children_ex(f->ui.ui, lnv_semantic_id_node(f->combo), ids, 64u);
    uint32_t i;
    for (i = 0u; i < count && i < 64u; ++i) {
        LnvSemanticInfo si = lnv_semantic_info_init();
        if (ids[i].sub_id == 0u) continue;
        LNV_CHECK_OK(lnv_ui_semantic_info(f->ui.ui, ids[i], &si));
        if ((si.base.states & LNV_SEM_STATE_FOCUSED) != 0u) return si.base.name;
    }
    return "";
}

/* The node that is drawn in the row with this name; id 0: there is no such row. */
static LnvNode fp_row(FpUi *f, const char *name)
{
    LnvUi *ui = f->ui.ui;
    const LnvNode none = {0u};
    LnvNode row;
    if (ui->popups.count == 0u) return none;
    row = lnv_node_first_child(ui, lnv_node_first_child(ui, LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, 0u)->content));
    for (; row.id != 0u; row = lnv_node_next_sibling(ui, row)) {
        const LnvNode canvas = lnv_node_first_child(ui, row);
        LnvValue v;
        if (canvas.id != 0u && lnv_node_get(ui, canvas, LNV_PROP_ACCESSIBLE_NAME, &v) == LNV_OK && v.type == LNV_VALUE_STRING &&
            v.u.str.ptr != NULL && strcmp(v.u.str.ptr, name) == 0) {
            return canvas;
        }
    }
    return none;
}

static void fp_type(FpUi *f, const char *text)
{
    pk_select_all(&f->ui);
    pk_type(&f->ui, text);
}

#define FP_CHECK(want_family, want_text, is_open, ch)                                                                  \
    do {                                                                                                               \
        PK_CHECK_STR(fp_family(&f), (want_family));                                                                    \
        PK_CHECK_STR(fp_text(&f), (want_text));                                                                        \
        LNV_CHECK_EQ_INT(fp_is_open(&f), (is_open));                                                                   \
        if (f.ui.changes != (ch) || f.ui.commits != (ch) || f.ui.inner != 0u) {                                        \
            lnv_test_failf(__FILE__, __LINE__, "%u changes, %u commits (%u), %u from inside", (unsigned)f.ui.changes,  \
                           (unsigned)f.ui.commits, (unsigned)(ch), (unsigned)f.ui.inner);                              \
        }                                                                                                              \
    } while (0)

/* ==== The list =============================================================================== */

static void test_font_list_and_filter(void)
{
    static const struct { const char *typed, *items; } cases[] = {
        {"new", "New Hei|New Hei Light"}, {"HEI", "New Hei|New Hei Light"}, {"ed", "Zed"}, {"o", "Another \"Hand\", 2|Old Song"},
        {FP_ZH_HEI, ""}, {"w h", "New Hei|New Hei Light"}, {"zedd", ""}, {"\"", "Another \"Hand\", 2"},
    };
    FpUi f;
    size_t i;
    if (!fp_open(&f, false)) return;
    LNV_CHECK(!fp_is_open(&f));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui.ui, f.ui.node, LNV_PROP_OPEN, true));
    pk_step(&f.ui);
    PK_CHECK_STR(fp_items(&f), FP_ALL_);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui.ui, f.ui.node, LNV_PROP_OPEN, false));
    LNV_CHECK_OK(lnv_node_focus(f.ui.ui, f.ui.node, LNV_FOCUS_TAB));
    LNV_CHECK_EQ_U64(f.ui.ui->focused_node.id, f.field.id);
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        fp_type(&f, cases[i].typed);
        PK_CHECK_STR(fp_items(&f), cases[i].items);
        pk_key(&f.ui, LNV_KEY_ESCAPE, 0u);
        FP_CHECK("", "", false, 0u);
    }
    /* The names in the language of the control are shown, and both are found. */
    LNV_CHECK_OK(lnv_node_set_string(f.ui.ui, lnv_node_parent(f.ui.ui, f.ui.node), LNV_PROP_LANG, "zh-Hans"));
    pk_step(&f.ui);
    pk_key(&f.ui, LNV_KEY_DOWN, LNV_MOD_ALT);
    LNV_CHECK(strstr(fp_items(&f), FP_ZH_HEI) != NULL);
    LNV_CHECK(strstr(fp_items(&f), "New Hei|") == NULL);
    pk_key(&f.ui, LNV_KEY_ESCAPE, 0u);
    fp_type(&f, "\xE4\xBD\x93");
    PK_CHECK_STR(fp_items(&f), FP_ZH_SONG "|" FP_ZH_HEI);
    fp_type(&f, "new hei");
    PK_CHECK_STR(fp_items(&f), "New Hei Light|" FP_ZH_HEI);
    pk_key(&f.ui, LNV_KEY_DOWN, 0u);
    pk_key(&f.ui, LNV_KEY_RETURN, 0u);
    FP_CHECK("New Hei", FP_ZH_HEI, false, 1u);   /* one is shown, the other is stored */
    fp_close(&f);
}

/* The control is told what it shows before it is put where the language is known, and that can change. */
static void test_font_language(void)
{
    FpUi f;
    LnvUi *ui;
    LnvNode area, made = {0u};
    if (!fp_open(&f, false)) return;
    ui = f.ui.ui;
    area = lnv_node_parent(ui, f.ui.node);
    LNV_CHECK_OK(lnv_node_set_string(ui, area, LNV_PROP_LANG, "zh-Hans"));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_FONT_PICKER, &made));
    LNV_CHECK_OK(lnv_node_set_string(ui, made, LNV_PROP_FAMILY, "New Hei"));
    LNV_CHECK_OK(lnv_node_append(ui, area, made));
    f.ui.node = made;
    f.combo = lnv_node_first_child(ui, made);
    f.field = lnv_node_first_child(ui, f.combo);
    pk_step(&f.ui);
    LNV_CHECK(lnv_ui_needs_frame(ui, NULL));
    pk_step(&f.ui);
    FP_CHECK("New Hei", FP_ZH_HEI, false, 0u);
    LNV_CHECK_OK(lnv_node_set_bool(ui, made, LNV_PROP_OPEN, true));
    LNV_CHECK_OK(lnv_node_set_string(ui, area, LNV_PROP_LANG, "en"));
    pk_step(&f.ui);
    pk_step(&f.ui);
    FP_CHECK("New Hei", "New Hei", true, 0u);
    PK_CHECK_STR(fp_items(&f), FP_ALL_);
    PK_CHECK_STR(fp_at(&f), "New Hei");
    pk_step(&f.ui);
    LNV_CHECK(!lnv_ui_needs_frame(ui, NULL));
    fp_close(&f);
}

static void test_font_choose(void)
{
    FpUi f;
    LnvRect r;
    LnvSemanticId ids[64];
    if (!fp_open(&f, false)) return;
    LNV_CHECK_OK(lnv_node_focus(f.ui.ui, f.ui.node, LNV_FOCUS_TAB));
    /* In the closed control the arrow keys choose, */
    pk_key(&f.ui, LNV_KEY_DOWN, 0u);
    FP_CHECK("Another \"Hand\", 2", "Another \"Hand\", 2", false, 1u);
    pk_key(&f.ui, LNV_KEY_DOWN, 0u);
    FP_CHECK("Base", "Base", false, 2u);
    pk_key(&f.ui, LNV_KEY_UP, 0u);
    pk_key(&f.ui, LNV_KEY_UP, 0u);   /* the first one */
    FP_CHECK("Another \"Hand\", 2", "Another \"Hand\", 2", false, 3u);
    /* ... in the open list they only go there. */
    pk_key(&f.ui, LNV_KEY_RETURN, 0u);
    PK_CHECK_STR(fp_at(&f), "Another \"Hand\", 2");
    pk_key(&f.ui, LNV_KEY_DOWN, 0u);
    pk_key(&f.ui, LNV_KEY_DOWN, 0u);
    PK_CHECK_STR(fp_at(&f), "Dingbats");
    FP_CHECK("Another \"Hand\", 2", "Another \"Hand\", 2", true, 3u);
    pk_key(&f.ui, LNV_KEY_ESCAPE, 0u);
    FP_CHECK("Another \"Hand\", 2", "Another \"Hand\", 2", false, 3u);
    pk_key(&f.ui, LNV_KEY_RETURN, 0u);
    PK_CHECK_STR(fp_at(&f), "Another \"Hand\", 2");
    pk_key(&f.ui, LNV_KEY_DOWN, 0u);
    pk_key(&f.ui, LNV_KEY_RETURN, 0u);
    FP_CHECK("Base", "Base", false, 4u);
    /* The one that is chosen already. */
    pk_key(&f.ui, LNV_KEY_RETURN, 0u);
    pk_key(&f.ui, LNV_KEY_RETURN, 0u);
    FP_CHECK("Base", "Base", false, 4u);
    /* Typed: the first that has it, when Return or Tab says so. */
    fp_type(&f, "song");
    FP_CHECK("Base", "song", true, 4u);
    pk_key(&f.ui, LNV_KEY_RETURN, 0u);
    FP_CHECK("Old Song", "Old Song", false, 5u);
    fp_type(&f, "zed");
    pk_key(&f.ui, LNV_KEY_TAB, 0u);
    FP_CHECK("Zed", "Zed", false, 6u);
    LNV_CHECK_OK(lnv_node_focus(f.ui.ui, f.ui.node, LNV_FOCUS_TAB));
    fp_type(&f, "there is none");
    pk_key(&f.ui, LNV_KEY_RETURN, 0u);
    FP_CHECK("Zed", "Zed", false, 6u);

    /* With the pointer: a press on the field opens, and one on a row chooses. */
    r = lnv_node_window_bounds(f.ui.ui, f.ui.node);
    LNV_CHECK_NEAR(r.w, 260.0f, 0.01f);
    LNV_CHECK_NEAR(r.h, 34.0f, 0.01f);
    pk_pointer(&f.ui, LNV_EVENT_POINTER_DOWN, r.x + r.w - 8.0f, r.y + 10.0f);
    pk_pointer(&f.ui, LNV_EVENT_POINTER_UP, r.x + r.w - 8.0f, r.y + 10.0f);
    LNV_CHECK(fp_is_open(&f));
    r = lnv_node_window_bounds(f.ui.ui, fp_row(&f, "New Hei"));
    pk_click(&f.ui, lnv_vec2(r.x + 5.0f, r.y + 5.0f));
    FP_CHECK("New Hei", "New Hei", false, 7u);
    /* ... and a screen reader. */
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui.ui, lnv_semantic_id_node(f.combo), LNV_SEM_ACTION_EXPAND, NULL));
    pk_step(&f.ui);
    LNV_CHECK(lnv_ui_semantic_children_ex(f.ui.ui, lnv_semantic_id_node(f.combo), ids, 64u) >= 7u);
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui.ui, lnv_semantic_id_virtual(f.combo, 1u), LNV_SEM_ACTION_CLICK, NULL));
    pk_step(&f.ui);
    FP_CHECK("Another \"Hand\", 2", "Another \"Hand\", 2", false, 8u);
    fp_close(&f);
}

static void test_font_program(void)
{
    FpUi f;
    LnvUi *ui;
    LnvValue v;
    if (!fp_open(&f, false)) return;
    ui = f.ui.ui;
    LNV_CHECK_OK(lnv_node_set_string(ui, f.ui.node, LNV_PROP_FAMILY, "New Hei"));
    FP_CHECK("New Hei", "New Hei", false, 0u);
    /* Any spelling, and the other name, but nothing is rewritten. */
    LNV_CHECK_OK(lnv_node_set_string(ui, f.ui.node, LNV_PROP_FAMILY, "zED"));
    FP_CHECK("zED", "Zed", false, 0u);
    LNV_CHECK_OK(lnv_node_set_string(ui, f.ui.node, LNV_PROP_FAMILY, "Zed Black"));
    FP_CHECK("Zed Black", "Zed Black", false, 0u);
    LNV_CHECK_OK(lnv_node_set_string(ui, f.ui.node, LNV_PROP_FAMILY, "New"));   /* not the first that begins so */
    FP_CHECK("New", "New", false, 0u);
    /* One that is not here is the first in the list, so that it can be chosen again until another list is there. */
    LNV_CHECK_OK(lnv_node_set_bool(ui, f.ui.node, LNV_PROP_OPEN, true));
    pk_step(&f.ui);
    PK_CHECK_STR(fp_items(&f), "New|" FP_ALL_);
    PK_CHECK_STR(fp_at(&f), "New");
    LNV_CHECK_OK(lnv_node_focus(ui, f.ui.node, LNV_FOCUS_TAB));
    pk_key(&f.ui, LNV_KEY_DOWN, 0u);
    pk_key(&f.ui, LNV_KEY_RETURN, 0u);
    FP_CHECK("Another \"Hand\", 2", "Another \"Hand\", 2", false, 1u);
    pk_key(&f.ui, LNV_KEY_UP, 0u);
    FP_CHECK("New", "New", false, 2u);
    pk_key(&f.ui, LNV_KEY_DOWN, 0u);
    FP_CHECK("Another \"Hand\", 2", "Another \"Hand\", 2", false, 3u);
    fp_type(&f, "e");   /* this opens the list, too, but the text and the items stay as they are while the user types */
    PK_CHECK_STR(fp_text(&f), "e");
    PK_CHECK_STR(fp_items(&f), "New|Another \"Hand\", 2|Base|New Hei|New Hei Light|Zed");
    pk_key(&f.ui, LNV_KEY_ESCAPE, 0u);
    pk_key(&f.ui, LNV_KEY_RETURN, 0u);
    PK_CHECK_STR(fp_items(&f), FP_ALL_);
    PK_CHECK_STR(fp_at(&f), "Another \"Hand\", 2");
    /* While the list is open and the user is typing: the program is right. */
    fp_type(&f, "hei");
    LNV_CHECK_OK(lnv_node_set_string(ui, f.ui.node, LNV_PROP_FAMILY, "Lost"));
    pk_step(&f.ui);
    FP_CHECK("Lost", "Lost", true, 3u);
    PK_CHECK_STR(fp_items(&f), "Lost|" FP_ALL_);
    LNV_CHECK_OK(lnv_node_set_string(ui, f.ui.node, LNV_PROP_FAMILY, "Found"));   /* the same row, another name */
    pk_step(&f.ui);
    PK_CHECK_STR(fp_items(&f), "Found|" FP_ALL_);
    LNV_CHECK(fp_row(&f, "Found").id != 0u);
    FP_CHECK("Found", "Found", true, 3u);
    LNV_CHECK_OK(lnv_node_set_string(ui, f.ui.node, LNV_PROP_FAMILY, ""));
    pk_step(&f.ui);
    PK_CHECK_STR(fp_items(&f), FP_ALL_);
    pk_key(&f.ui, LNV_KEY_ESCAPE, 0u);
    FP_CHECK("", "", false, 3u);

    /* The properties of the box inside. */
    LNV_CHECK_OK(lnv_node_set_string(ui, f.ui.node, LNV_PROP_PLACEHOLDER, "Font"));
    LNV_CHECK_OK(lnv_node_get(ui, f.field, LNV_PROP_PLACEHOLDER, &v));
    PK_CHECK_STR(v.u.str.ptr, "Font");
    LNV_CHECK_OK(lnv_node_set_length(ui, f.ui.node, LNV_PROP_MAX_DROPDOWN_HEIGHT, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_bool(ui, f.ui.node, LNV_PROP_OPEN, true));
    pk_step(&f.ui);
    LNV_CHECK_NEAR(lnv_node_window_bounds(ui, LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, 0u)->content).h, 100.0f, 0.01f);
    LNV_CHECK_OK(lnv_node_set_bool(ui, f.ui.node, LNV_PROP_OPEN, false));
    LNV_CHECK_OK(lnv_node_set_int(ui, f.ui.node, LNV_PROP_TAB_INDEX, 4));
    LNV_CHECK_OK(lnv_node_get(ui, f.field, LNV_PROP_TAB_INDEX, &v));   /* Tab goes to the field */
    LNV_CHECK_EQ_INT(v.u.i, 4);
    fp_close(&f);
}

/* What a model puts in the place of the family, or of `open`, is what is shown and what the arrow keys go on from. */
static void test_font_model_answers_at_once(void)
{
    FpUi f;
    PkAnswer family, open;
    const LnvValue song = lnv_value_string("Old Song", 8u), yes = lnv_value_bool(true);
    if (!fp_open(&f, false)) return;
    pk_bind_answer(&f.ui, &family, LNV_PROP_FAMILY);
    pk_bind_answer(&f.ui, &open, LNV_PROP_OPEN);
    LNV_CHECK_OK(lnv_node_focus(f.ui.ui, f.ui.node, LNV_FOCUS_TAB));
    family.answer = &song;
    pk_key(&f.ui, LNV_KEY_DOWN, 0u);
    FP_CHECK("Old Song", "Old Song", false, 1u);
    pk_key(&f.ui, LNV_KEY_DOWN, 0u);
    FP_CHECK("Zed", "Zed", false, 2u);
    pk_key(&f.ui, LNV_KEY_RETURN, 0u);   /* the same from the open list */
    pk_key(&f.ui, LNV_KEY_UP, 0u);
    pk_key(&f.ui, LNV_KEY_UP, 0u);
    PK_CHECK_STR(fp_at(&f), "New Hei Light");
    family.answer = &song;
    pk_key(&f.ui, LNV_KEY_RETURN, 0u);
    FP_CHECK("Old Song", "Old Song", false, 3u);
    pk_key(&f.ui, LNV_KEY_RETURN, 0u);
    PK_CHECK_STR(fp_at(&f), "Old Song");

    open.answer = &yes;
    pk_key(&f.ui, LNV_KEY_ESCAPE, 0u);
    FP_CHECK("Old Song", "Old Song", true, 3u);
    pk_key(&f.ui, LNV_KEY_ESCAPE, 0u);
    FP_CHECK("Old Song", "Old Song", false, 3u);
    fp_close(&f);
}

/* One stop for Tab, there and back. */
static void test_font_tab_order(void)
{
    FpUi f;
    LnvUi *ui;
    LnvNode before = {0u}, after = {0u}, area;
    uint32_t i;
    if (!fp_open(&f, false)) return;
    ui = f.ui.ui;
    area = lnv_node_parent(ui, f.ui.node);
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &before));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &after));
    LNV_CHECK_OK(lnv_node_insert_before(ui, area, before, f.ui.node));
    LNV_CHECK_OK(lnv_node_append(ui, area, after));
    pk_step(&f.ui);
    LNV_CHECK_OK(lnv_node_focus(ui, before, LNV_FOCUS_TAB));
    pk_key(&f.ui, LNV_KEY_TAB, 0u);
    LNV_CHECK_EQ_U64(ui->focused_node.id, f.field.id);
    pk_key(&f.ui, LNV_KEY_TAB, 0u);
    LNV_CHECK_EQ_U64(ui->focused_node.id, after.id);
    pk_key(&f.ui, LNV_KEY_TAB, LNV_MOD_SHIFT);
    LNV_CHECK_EQ_U64(ui->focused_node.id, f.field.id);
    pk_key(&f.ui, LNV_KEY_TAB, LNV_MOD_SHIFT);
    LNV_CHECK_EQ_U64(ui->focused_node.id, before.id);

    /* Not a stop at all, the first one, not one again, and one as at the start; what has been written can be read. */
    for (i = 0u; i < 4u; ++i) {
        static const int32_t index[] = {-1, 4, -1, 0};
        LnvValue v;
        LNV_CHECK_OK(lnv_node_set_int(ui, f.ui.node, LNV_PROP_TAB_INDEX, index[i]));
        LNV_CHECK_OK(lnv_node_get(ui, f.ui.node, LNV_PROP_TAB_INDEX, &v));
        LNV_CHECK_EQ_INT(v.u.i, index[i]);
        LNV_CHECK_OK(lnv_node_focus(ui, before, LNV_FOCUS_TAB));
        pk_key(&f.ui, LNV_KEY_TAB, 0u);
        LNV_CHECK_EQ_U64(ui->focused_node.id, index[i] == 0 ? f.field.id : after.id);
        LNV_CHECK_OK(lnv_node_focus(ui, before, LNV_FOCUS_TAB));
        pk_key(&f.ui, LNV_KEY_TAB, LNV_MOD_SHIFT);
        LNV_CHECK_EQ_U64(ui->focused_node.id, index[i] == 4 ? f.field.id : after.id);
    }
    fp_close(&f);
}

static void test_font_semantics(void)
{
    FpUi f;
    LnvSemanticInfo si;
    LnvSemanticId ids[8];
    LnvUi *ui;
    if (!fp_open(&f, false)) return;
    ui = f.ui.ui;
    LNV_CHECK_OK(lnv_node_set_string(ui, f.ui.node, LNV_PROP_ACCESSIBLE_NAME, "Font of the text"));
    LNV_CHECK_OK(lnv_node_set_string(ui, f.ui.node, LNV_PROP_ACCESSIBLE_DESCRIPTION, "For the selection"));
    LNV_CHECK_OK(lnv_node_set_string(ui, f.ui.node, LNV_PROP_FAMILY, "Old Song"));
    pk_step(&f.ui);
    /* One box, not one in another. */
    LNV_CHECK_EQ_INT(lnv_ui_semantic_children_ex(ui, lnv_semantic_id_node(lnv_ui_root(ui)), ids, 8u), 1);
    LNV_CHECK_EQ_U64(ids[0].node.id, f.combo.id);
    si = pk_info(&f.ui, f.combo, 0u);
    LNV_CHECK_EQ_INT(si.base.role, LNV_ROLE_COMBO_BOX);
    PK_CHECK_STR(si.base.name, "Font of the text");
    PK_CHECK_STR(si.base.description, "For the selection");
    PK_CHECK_STR(si.base.value_text, "Old Song");
    LNV_CHECK((si.base.states & LNV_SEM_STATE_EXPANDED) == 0u);
    LNV_CHECK_OK(lnv_node_set_bool(ui, f.ui.node, LNV_PROP_OPEN, true));
    pk_step(&f.ui);
    LNV_CHECK((pk_info(&f.ui, f.combo, 0u).base.states & LNV_SEM_STATE_EXPANDED) != 0u);
    PK_CHECK_STR(fp_at(&f), "Old Song");
    LNV_CHECK_OK(lnv_node_set_bool(ui, f.ui.node, LNV_PROP_ENABLED, false));
    pk_step(&f.ui);
    LNV_CHECK((pk_info(&f.ui, f.combo, 0u).base.states & LNV_SEM_STATE_DISABLED) != 0u);
    fp_close(&f);
}

/* ==== Previews =============================================================================== */

/* Draw until every row that is shown has what it gets. */
static void fp_wait(FpUi *f)
{
    uint32_t i;
    pk_step(&f->ui);
    pk_draw(&f->ui);
    for (i = 0u; i < 20000u && lnv_wfont_pending_for_test_(f->ui.ui, f->ui.node) > 0u; ++i) {
        lnv_sleep_ns(LNV_NS_PER_MS);
        pk_step(&f->ui);
        pk_draw(&f->ui);
    }
    LNV_CHECK_EQ_INT(lnv_wfont_pending_for_test_(f->ui.ui, f->ui.node), 0);
}

/* The family that the name in this row is drawn with; "": with the font of the UI, "?": not made. */
static const char *fp_drawn_with(FpUi *f, const char *family)
{
    const LnvTextLayout *layout = NULL;
    LnvGlyphRun run;
    if (!lnv_wfont_preview_for_test_(f->ui.ui, f->ui.node, family, &layout)) return "?";
    if (layout == NULL) return "";
    if (!lnv_text_layout_run(layout, 0u, &run)) return "no text";
    return lnv_font_face_family(run.face);
}

static void fp_run_previews(bool threads)
{
    FpUi f;
    LnvUi *ui;
    LnvAllocStats st;
    uint64_t before, after;
    size_t i;
    if (!fp_open(&f, true)) return;
    ui = f.ui.ui;
    if (!threads) lnv_wfont_no_threads_for_test_(ui, f.ui.node, 4 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_node_set_bool(ui, f.ui.node, LNV_PROP_OPEN, true));
    fp_wait(&f);
    for (i = 0u; i < FP_FONTS_; ++i) {
        const bool pictures = fp_fonts[i].flags != 0u;
        PK_CHECK_STR(fp_drawn_with(&f, fp_fonts[i].name), pictures ? "" : fp_fonts[i].name);
    }
    pk_step(&f.ui);   /* the time can be up just behind the last one, and then there is another turn */
    LNV_CHECK(!lnv_ui_needs_frame(ui, NULL));

    /* The same picture again takes no memory. */
    lnv_tracking_allocator_stats(&f.ui.tr, &st);
    before = st.total_count;
    for (i = 0u; i < 10u; ++i) pk_draw(&f.ui);
    lnv_tracking_allocator_stats(&f.ui.tr, &st);
    LNV_CHECK_EQ_U64(st.total_count, before);

    /* Another size or width: made again, and the old one is there until then. */
    LNV_CHECK_OK(lnv_node_focus(ui, f.ui.node, LNV_FOCUS_TAB));
    for (i = 0u; i < 2u; ++i) {
        const LnvTextLayout *old = NULL, *made = NULL;
        LNV_CHECK(lnv_wfont_preview_for_test_(ui, f.ui.node, "Zed", &old));
        if (i == 0u) {
            LNV_CHECK_OK(lnv_node_set_float(ui, lnv_node_parent(ui, f.ui.node), LNV_PROP_FONT_SIZE, 19.0f));
            pk_step(&f.ui);
        } else {
            LNV_CHECK_OK(lnv_node_set_length(ui, f.ui.node, LNV_PROP_WIDTH, lnv_length_dp(180.0f)));
            pk_step(&f.ui);
            fp_type(&f, "e");   /* the list takes the width of the box over whenever its items change */
        }
        pk_draw(&f.ui);
        (void)lnv_wfont_preview_for_test_(ui, f.ui.node, "Zed", &made);
        LNV_CHECK(made == old && lnv_wfont_pending_for_test_(ui, f.ui.node) > 0u);
        fp_wait(&f);
        PK_CHECK_STR(fp_drawn_with(&f, "Zed"), "Zed");
    }

    /* Typing leaves the rows that stay as they are. */
    fp_type(&f, "ed");
    PK_CHECK_STR(fp_drawn_with(&f, "Zed"), "Zed");
    pk_draw(&f.ui);
    LNV_CHECK_EQ_INT(lnv_wfont_pending_for_test_(ui, f.ui.node), 0);

    /* Closed: nothing is left. */
    lnv_tracking_allocator_stats(&f.ui.tr, &st);
    before = st.live_count;
    pk_key(&f.ui, LNV_KEY_ESCAPE, 0u);
    PK_CHECK_STR(fp_drawn_with(&f, "Zed"), "?");
    lnv_tracking_allocator_stats(&f.ui.tr, &st);
    after = st.live_count;
    LNV_CHECK(after < before);
    for (i = 0u; i < 20u; ++i) {   /* and nothing is added every time, also while most of the rows are empty */
        fp_type(&f, "zed");
        fp_wait(&f);
        pk_key(&f.ui, LNV_KEY_ESCAPE, 0u);
    }
    LNV_CHECK(lnv_wfont_places_for_test_(ui, f.ui.node) <= FP_FONTS_);

    /* The list has rows below what can be seen of it, but does not read fonts for them. */
    LNV_CHECK_OK(lnv_node_set_length(ui, f.ui.node, LNV_PROP_MAX_DROPDOWN_HEIGHT, lnv_length_dp(80.0f)));
    pk_key(&f.ui, LNV_KEY_DOWN, LNV_MOD_ALT);
    fp_wait(&f);
    LNV_CHECK(fp_row(&f, "New Hei Light").id != 0u);
    PK_CHECK_STR(fp_drawn_with(&f, "Another \"Hand\", 2"), "Another \"Hand\", 2");
    PK_CHECK_STR(fp_drawn_with(&f, "New Hei Light"), "?");
    fp_close(&f);
}

static void test_font_previews(void)
{
    fp_run_previews(true);
}

/* Where there are no threads: a few in every frame. */
static void test_font_previews_without_threads(void)
{
    FpUi f;
    uint32_t left, now, frames = 0u;
    fp_run_previews(false);
    if (!fp_open(&f, true)) return;
    lnv_wfont_no_threads_for_test_(f.ui.ui, f.ui.node, 0);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui.ui, f.ui.node, LNV_PROP_OPEN, true));
    pk_step(&f.ui);
    pk_draw(&f.ui);
    left = lnv_wfont_pending_for_test_(f.ui.ui, f.ui.node);
    LNV_CHECK_EQ_INT(left, 7);
    while (left > 0u && frames < 20u) {
        LNV_CHECK(lnv_ui_needs_frame(f.ui.ui, NULL));
        pk_step(&f.ui);
        now = lnv_wfont_pending_for_test_(f.ui.ui, f.ui.node);
        LNV_CHECK_EQ_INT(now, left - 1u);   /* at least one, also if it takes longer than there is time */
        if (frames == 0u) {   /* the topmost first */
            PK_CHECK_STR(fp_drawn_with(&f, "Another \"Hand\", 2"), "Another \"Hand\", 2");
            PK_CHECK_STR(fp_drawn_with(&f, "Zed"), "?");
        }
        left = now;
        ++frames;
    }
    LNV_CHECK_EQ_INT(frames, 7);
    /* Gone while there is still something to do. */
    LNV_CHECK_OK(lnv_node_set_bool(f.ui.ui, f.ui.node, LNV_PROP_OPEN, false));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui.ui, f.ui.node, LNV_PROP_OPEN, true));
    pk_step(&f.ui);
    pk_draw(&f.ui);
    LNV_CHECK_EQ_INT(lnv_wfont_pending_for_test_(f.ui.ui, f.ui.node), 7);
    lnv_node_destroy(f.ui.ui, f.ui.node);
    pk_step(&f.ui);
    fp_close(&f);
}

/* From right to left the names begin at the right, also those in their own letters. */
static void test_font_previews_rtl(void)
{
    FpUi f;
    const LnvTextLayout *layout = NULL;
    LnvGlyphRun run;
    LnvValue v;
    uint32_t rtl;
    if (!fp_open(&f, true)) return;
    LNV_CHECK_OK(lnv_node_set_bool(f.ui.ui, f.ui.node, LNV_PROP_OPEN, true));
    for (rtl = 0u; rtl < 2u; ++rtl) {
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_ENUM;
        v.u.bits = 1u + rtl;
        LNV_CHECK_OK(lnv_node_set(f.ui.ui, lnv_ui_root(f.ui.ui), LNV_PROP_DIRECTION, &v));
        fp_wait(&f);
        LNV_CHECK(lnv_wfont_preview_for_test_(f.ui.ui, f.ui.node, "Zed", &layout));
        LNV_REQUIRE(layout != NULL && lnv_text_layout_run(layout, 0u, &run) && run.glyph_count == 3u);
        if (rtl == 0u) LNV_CHECK_NEAR(run.positions[0].x, 0.0f, 0.01f);
        else LNV_CHECK(run.positions[0].x > 150.0f);
    }
    fp_close(&f);
}

/* What was asked for and has gone out of sight is not read any more. */
static void test_font_scrolled_away(void)
{
    enum { COUNT = 60 };
    static char names[COUNT][16];
    LnvFontCollectionDesc cd = lnv_font_collection_desc_default();
    LnvFontSource sources[COUNT];
    uint8_t *data[COUNT];
    FpUi f;
    uint32_t i, frames, asked;
    memset(&f, 0, sizeof(f));
    memset(sources, 0, sizeof(sources));
    for (i = 0u; i < COUNT; ++i) {
        FpFont font = {NULL, NULL, 0u};
        (void)snprintf(names[i], sizeof(names[i]), "Family %03u", (unsigned)i);
        font.name = names[i];
        data[i] = fp_make_font(&font, &sources[i].data_size);
        sources[i].data = data[i];
    }
    cd.sources = sources;
    cd.source_count = COUNT;
    cd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    if (pk_open_fonts(&f.ui, true, &cd)) {
        fp_add(&f, NULL);
        lnv_wfont_no_threads_for_test_(f.ui.ui, f.ui.node, 0);
        pk_step(&f.ui);
        LNV_CHECK_OK(lnv_node_focus(f.ui.ui, f.ui.node, LNV_FOCUS_TAB));
        pk_key(&f.ui, LNV_KEY_DOWN, LNV_MOD_ALT);
        pk_draw(&f.ui);
        asked = lnv_wfont_pending_for_test_(f.ui.ui, f.ui.node);
        LNV_CHECK(asked >= 5u && asked <= 10u);   /* the rows that are seen */
        fp_type(&f, "059");
        pk_draw(&f.ui);
        LNV_CHECK_EQ_INT(lnv_wfont_pending_for_test_(f.ui.ui, f.ui.node), 1);
        pk_key(&f.ui, LNV_KEY_ESCAPE, 0u);
        pk_key(&f.ui, LNV_KEY_DOWN, LNV_MOD_ALT);
        pk_draw(&f.ui);
        asked = lnv_wfont_pending_for_test_(f.ui.ui, f.ui.node);
        for (i = 0u; i < 12u; ++i) pk_key(&f.ui, LNV_KEY_PAGEDOWN, 0u);
        pk_draw(&f.ui);
        for (frames = 0u; frames < 60u && lnv_wfont_pending_for_test_(f.ui.ui, f.ui.node) > 0u; ++frames) pk_step(&f.ui);
        LNV_CHECK(frames <= asked + 1u);
        PK_CHECK_STR(fp_drawn_with(&f, names[COUNT - 1]), names[COUNT - 1]);
        pk_close(&f.ui);
    }
    for (i = 0u; i < COUNT; ++i) free(data[i]);
}

/* An allocator that holds other threads than the one of the test for as long as `gate` is 1; `waiting` counts them. */
static LnvAtomicU32 fp_gate, fp_waiting;
static uint64_t fp_main;

static void *fp_gated_alloc(void *user, size_t size, size_t align)
{
    const LnvAllocator *base = lnv_default_allocator();
    (void)user;
    if (lnv_thread_current_id() != fp_main && lnv_atomic_load_u32(&fp_gate, LNV_ORDER_ACQUIRE) != 0u) {
        (void)lnv_atomic_fetch_add_u32(&fp_waiting, 1u, LNV_ORDER_RELEASE);
        while (lnv_atomic_load_u32(&fp_gate, LNV_ORDER_ACQUIRE) != 0u) lnv_sleep_ns(LNV_NS_PER_MS / 10);
    }
    return base->alloc(base->user, size, align);
}

static void fp_open_gate(void *user)
{
    (void)user;
    lnv_sleep_ns(50 * LNV_NS_PER_MS);
    lnv_atomic_store_u32(&fp_gate, 0u, LNV_ORDER_RELEASE);
}

/* While the thread is in the middle of a font the list is closed, which does not wait for it, and opened again for another
 * family in the same row: what the thread brings then belongs to nobody. */
static void test_font_late_for_its_row(void)
{
    LnvAllocator gated = *lnv_default_allocator();
    FpUi f;
    uint32_t i;
    bool opened;
    gated.alloc = fp_gated_alloc;
    gated.user = NULL;
    fp_main = lnv_thread_current_id();
    lnv_atomic_store_u32(&fp_gate, 0u, LNV_ORDER_RELEASE);
    lnv_atomic_store_u32(&fp_waiting, 0u, LNV_ORDER_RELEASE);
    pk_memory = &gated;
    opened = fp_open(&f, true);
    pk_memory = NULL;
    if (!opened) return;
    LNV_CHECK_OK(lnv_node_focus(f.ui.ui, f.ui.node, LNV_FOCUS_TAB));
    pk_key(&f.ui, LNV_KEY_DOWN, LNV_MOD_ALT);   /* the thread needs memory to begin with */
    fp_wait(&f);
    pk_key(&f.ui, LNV_KEY_ESCAPE, 0u);
    lnv_atomic_store_u32(&fp_gate, 1u, LNV_ORDER_RELEASE);
    pk_key(&f.ui, LNV_KEY_DOWN, LNV_MOD_ALT);
    pk_draw(&f.ui);
    for (i = 0u; i < 20000u && lnv_atomic_load_u32(&fp_waiting, LNV_ORDER_ACQUIRE) == 0u; ++i) lnv_sleep_ns(LNV_NS_PER_MS);
    LNV_CHECK_EQ_INT(lnv_atomic_load_u32(&fp_waiting, LNV_ORDER_ACQUIRE), 1);
    pk_key(&f.ui, LNV_KEY_ESCAPE, 0u);
    LNV_CHECK(!fp_is_open(&f));
    fp_type(&f, "zed");
    pk_draw(&f.ui);
    LNV_CHECK_EQ_INT(lnv_wfont_pending_for_test_(f.ui.ui, f.ui.node), 1);
    lnv_atomic_store_u32(&fp_gate, 0u, LNV_ORDER_RELEASE);
    fp_wait(&f);
    PK_CHECK_STR(fp_drawn_with(&f, "Zed"), "Zed");
    fp_close(&f);
}

/* Opens a UI whose other threads can be held at the gate, and the list for the first time: the thread needs memory to begin
 * with. NULL as `fonts`: those of fp_open. */
static bool fp_open_gated(FpUi *f, const LnvFontCollectionDesc *fonts)
{
    static LnvAllocator gated;   /* for as long as the UI */
    bool opened;
    gated = *lnv_default_allocator();
    gated.alloc = fp_gated_alloc;
    gated.user = NULL;
    fp_main = lnv_thread_current_id();
    lnv_atomic_store_u32(&fp_gate, 0u, LNV_ORDER_RELEASE);
    lnv_atomic_store_u32(&fp_waiting, 0u, LNV_ORDER_RELEASE);
    pk_memory = &gated;
    if (fonts == NULL) {
        opened = fp_open(f, true);
    } else {
        memset(f, 0, sizeof(*f));
        opened = pk_open_fonts(&f->ui, true, fonts);
        if (opened) fp_add(f, NULL);
    }
    pk_memory = NULL;
    if (!opened) return false;
    LNV_CHECK_OK(lnv_node_set_bool(f->ui.ui, f->ui.node, LNV_PROP_OPEN, true));
    fp_wait(f);
    LNV_CHECK_OK(lnv_node_set_bool(f->ui.ui, f->ui.node, LNV_PROP_OPEN, false));
    pk_step(&f->ui);
    return true;
}

/* Opens the list again, and comes back when the thread is in the middle of a font. */
static void fp_hold_thread(FpUi *f)
{
    uint32_t i;
    lnv_atomic_store_u32(&fp_gate, 1u, LNV_ORDER_RELEASE);
    LNV_CHECK_OK(lnv_node_set_bool(f->ui.ui, f->ui.node, LNV_PROP_OPEN, true));
    pk_step(&f->ui);
    pk_draw(&f->ui);
    for (i = 0u; i < 20000u && lnv_atomic_load_u32(&fp_waiting, LNV_ORDER_ACQUIRE) == 0u; ++i) lnv_sleep_ns(LNV_NS_PER_MS);
    LNV_CHECK(lnv_atomic_load_u32(&fp_waiting, LNV_ORDER_ACQUIRE) != 0u);
}

/* The list is closed while the thread is in the middle of a font of the system: now only the thread has that collection. */
static void test_font_closed_in_a_system_font(void)
{
    LnvFontCollectionDesc cd = lnv_font_collection_desc_default();
    FpUi f;
#if defined(FP_FOLDER_)
    LnvTestFontFolder folder;
    size_t i;
    lnv_test_fonts_open(&folder);
    for (i = 0u; i < FP_FONTS_; ++i) {
        char file[32];
        size_t size = 0u;
        uint8_t *data = fp_make_font(&fp_fonts[i], &size);
        (void)snprintf(file, sizeof(file), "f%u.ttf", (unsigned)i);
        lnv_test_fonts_add(&folder, file, data, size);
        free(data);
    }
    lnv_test_fonts_use(&folder);
#endif
    if (fp_open_gated(&f, &cd)) {
        if (lnv_wfont_places_for_test_(f.ui.ui, f.ui.node) > 0u) {   /* there are fonts */
            fp_hold_thread(&f);
            LNV_CHECK_OK(lnv_node_set_bool(f.ui.ui, f.ui.node, LNV_PROP_OPEN, false));
            lnv_atomic_store_u32(&fp_gate, 0u, LNV_ORDER_RELEASE);
        }
        pk_close(&f.ui);   /* waits for the thread */
    }
#if defined(FP_FOLDER_)
    lnv_test_fonts_close(&folder);
#endif
}

static void fp_destroy_picker(LnvUi *ui, void *user)
{
    lnv_node_destroy(ui, ((const FpUi *)user)->ui.node);
}

/* What the thread has posted is behind a task of the program that destroys the control, in the list that is being worked
 * through: it must not run any more. */
static void test_font_destroyed_by_a_task(void)
{
    FpUi f;
    LnvUi *ui;
    uint32_t i;
    if (!fp_open_gated(&f, NULL)) return;
    ui = f.ui.ui;
    fp_hold_thread(&f);
    LNV_CHECK_OK(lnv_ui_post(ui, fp_destroy_picker, &f));
    lnv_atomic_store_u32(&fp_gate, 0u, LNV_ORDER_RELEASE);
    for (i = 0u; i < 20000u && lnv_atomic_load_u32(&ui->post_count, LNV_ORDER_ACQUIRE) < 2u; ++i) lnv_sleep_ns(LNV_NS_PER_MS);
    LNV_CHECK_EQ_INT(lnv_atomic_load_u32(&ui->post_count, LNV_ORDER_ACQUIRE), 2u);
    pk_step(&f.ui);
    LNV_CHECK(lnv_ui_get_node_(ui, f.ui.node) == NULL);
    LNV_CHECK_EQ_INT(ui->popups.count, 0u);
    pk_step(&f.ui);
    fp_close(&f);
}

/* To destroy the control is not to leave it: what has been typed is gone, without an event (RFC-0041 section 10.1). */
static void test_font_destroyed_while_typing(void)
{
    uint32_t i;
    for (i = 0u; i < 4u; ++i) {
        FpUi f;
        if (!fp_open(&f, false)) return;
        LNV_CHECK_OK(lnv_node_focus(f.ui.ui, f.ui.node, LNV_FOCUS_TAB));
        fp_type(&f, i % 2u == 0u ? "zed" : "ze");
        LNV_CHECK(fp_is_open(&f));
        pk_listen_there(&f.ui);
        lnv_node_destroy(f.ui.ui, i < 2u ? f.ui.node : lnv_node_parent(f.ui.ui, f.ui.node));
        if (f.ui.changes != 0u || f.ui.commits != 0u || f.ui.inner != 0u) {
            lnv_test_failf(__FILE__, __LINE__, "%u: %u, %u, %u", (unsigned)i, (unsigned)f.ui.changes, (unsigned)f.ui.commits, (unsigned)f.ui.inner);
        }
        LNV_CHECK_EQ_INT(f.ui.ui->popups.count, 0u);
        pk_step(&f.ui);
        fp_close(&f);
    }
}

/* Closed, opened again and destroyed while the thread is at work. */
static void test_font_closed_while_loading(void)
{
    FpUi f;
    LnvUi *ui;
    uint32_t i;
    for (i = 0u; i < 24u; ++i) {
        if (!fp_open(&f, true)) return;
        ui = f.ui.ui;
        LNV_CHECK_OK(lnv_node_set_bool(ui, f.ui.node, LNV_PROP_OPEN, true));
        pk_step(&f.ui);
        pk_draw(&f.ui);
        if (i % 4u != 0u) lnv_sleep_ns((int64_t)(i % 7u) * 100000);
        LNV_CHECK_OK(lnv_node_set_bool(ui, f.ui.node, LNV_PROP_OPEN, false));
        if (i % 3u == 1u) {
            /* The first row has another family now, and what the thread was reading was for the one from before. */
            pk_step(&f.ui);
            LNV_CHECK_OK(lnv_node_focus(ui, f.ui.node, LNV_FOCUS_TAB));
            fp_type(&f, "zed");
            fp_wait(&f);
            PK_CHECK_STR(fp_drawn_with(&f, "Zed"), "Zed");
        } else if (i % 3u == 2u) {
            LNV_CHECK_OK(lnv_node_set_bool(ui, f.ui.node, LNV_PROP_OPEN, true));
            pk_step(&f.ui);
            pk_draw(&f.ui);
            lnv_node_destroy(ui, f.ui.node);   /* what the thread has posted finds nothing */
            pk_step(&f.ui);
        }
        fp_close(&f);
    }
}

/* The program gives the UI other fonts, shows a frame, and frees the old ones, which it may (LnvFontSource::data). `busy`: the
 * thread is in the middle of one of them, and the list has been closed, which does not wait for it. */
/* `where`: the control, which is 1 collapsed, 2 out of the tree. Then nothing measures it, and its list stays open. */
static void fp_other_fonts(bool busy, bool closes, uint32_t where)
{
    static const FpFont font = {"Added", NULL, 0u};
    LnvAllocator gated = *lnv_default_allocator();
    LnvFontCollectionDesc cd = lnv_font_collection_desc_default();
    LnvFontSource src;
    LnvFontCollection *fonts = NULL;
    LnvThread *opener = NULL;
    uint8_t *data;
    FpUi f;
    LnvNode area;
    size_t i;
    bool opened;
    gated.alloc = fp_gated_alloc;
    gated.user = NULL;
    fp_main = lnv_thread_current_id();
    lnv_atomic_store_u32(&fp_gate, 0u, LNV_ORDER_RELEASE);
    lnv_atomic_store_u32(&fp_waiting, 0u, LNV_ORDER_RELEASE);
    pk_memory = &gated;
    opened = fp_open(&f, true);
    pk_memory = NULL;
    if (!opened) return;
    memset(&src, 0, sizeof(src));
    data = fp_make_font(&font, &src.data_size);
    src.data = data;
    cd.sources = &src;
    cd.source_count = 1u;
    cd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_CHECK_OK(lnv_font_collection_create(f.ui.te, &cd, &fonts));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui.ui, f.ui.node, LNV_PROP_OPEN, true));
    if (busy) {
        lnv_atomic_store_u32(&fp_gate, 1u, LNV_ORDER_RELEASE);
        pk_step(&f.ui);
        pk_draw(&f.ui);
        for (i = 0u; i < 20000u && lnv_atomic_load_u32(&fp_waiting, LNV_ORDER_ACQUIRE) == 0u; ++i) lnv_sleep_ns(LNV_NS_PER_MS);
        LNV_CHECK(lnv_atomic_load_u32(&fp_waiting, LNV_ORDER_ACQUIRE) != 0u);
    } else {
        fp_wait(&f);
        PK_CHECK_STR(fp_items(&f), FP_ALL_);
    }
    if (closes) LNV_CHECK_OK(lnv_node_set_bool(f.ui.ui, f.ui.node, LNV_PROP_OPEN, false));
    area = lnv_node_parent(f.ui.ui, f.ui.node);
    if (where == 1u) LNV_CHECK_OK(lnv_node_set_enum(f.ui.ui, f.ui.node, LNV_PROP_VISIBILITY, LNV_PROP_VISIBILITY_COLLAPSED));
    if (where == 2u) LNV_CHECK_OK(lnv_node_detach(f.ui.ui, f.ui.node));
    pk_step(&f.ui);
    /* The UI waits for the thread now, so somebody else has to let it go on. */
    if (busy) LNV_CHECK_OK(lnv_thread_create(NULL, fp_open_gate, NULL, "gate", &opener));
    LNV_CHECK_OK(lnv_ui_set_fonts(f.ui.ui, fonts));
    for (i = 0u; i < FP_FONTS_; ++i) {   /* gone at once: the new fonts could have the same names, and then the list stays */
        const LnvTextLayout *old = NULL;
        (void)lnv_wfont_preview_for_test_(f.ui.ui, f.ui.node, fp_fonts[i].name, &old);
        LNV_CHECK(old == NULL);
    }
    lnv_font_collection_release(f.ui.fc);
    f.ui.fc = fonts;
    pk_step(&f.ui);
    pk_draw(&f.ui);
    for (i = 0u; i < FP_FONTS_; ++i) {
        free(f.data[i]);
        f.data[i] = NULL;
    }
    lnv_thread_join(opener);
    pk_step(&f.ui);
    pk_draw(&f.ui);
    if (where == 1u) LNV_CHECK_OK(lnv_node_set_enum(f.ui.ui, f.ui.node, LNV_PROP_VISIBILITY, LNV_PROP_VISIBILITY_VISIBLE));
    if (where == 2u) LNV_CHECK_OK(lnv_node_append(f.ui.ui, area, f.ui.node));
    pk_step(&f.ui);
    if (!closes) PK_CHECK_STR(fp_items(&f), "Added");
    LNV_CHECK_OK(lnv_node_set_bool(f.ui.ui, f.ui.node, LNV_PROP_OPEN, true));
    fp_wait(&f);
    PK_CHECK_STR(fp_items(&f), "Added");
    PK_CHECK_STR(fp_drawn_with(&f, "Added"), "Added");
    fp_close(&f);
    free(data);
}

static void test_font_other_fonts(void)
{
    uint32_t i;
    for (i = 0u; i < 12u; ++i) fp_other_fonts(i % 2u != 0u, (i / 2u) % 2u != 0u, i / 4u);
}

/* Every preview is made of the fonts of the system: from collections that go again. */
static void test_font_system_memory(void)
{
#if defined(FP_FOLDER_)
    enum { COUNT = 200, WEIGHT = 512 * 1024 };
    LnvTestFontFolder folder;
    static uint8_t weight[WEIGHT];
    FpUi f;
    LnvUi *ui;
    LnvAllocStats st;
    LnvFontCollectionDesc cd = lnv_font_collection_desc_default();
    uint64_t start, closed = 0u, most = 0u;
    size_t weigh = 0u;
    uint32_t i, round, seen = 0u;
    lnv_test_fonts_open(&folder);
    for (i = 0u; i < COUNT; ++i) {
        FpFont font = {NULL, NULL, 0u};
        char name[32], file[32];
        size_t size = 0u;
        uint8_t *data, *more;
        (void)snprintf(name, sizeof(name), "Family %03u", (unsigned)i);
        (void)snprintf(file, sizeof(file), "f%03u.ttf", (unsigned)i);
        font.name = name;
        data = fp_make_font(&font, &size);
        more = (uint8_t *)realloc(data, size + WEIGHT);   /* behind the tables nobody looks */
        LNV_REQUIRE(more != NULL);
        memcpy(more + size, weight, WEIGHT);
        lnv_test_fonts_add(&folder, file, more, size + WEIGHT);
        weigh = size + WEIGHT;
        free(more);
    }
    lnv_test_fonts_use(&folder);
    memset(&f, 0, sizeof(f));
    if (!pk_open_fonts(&f.ui, true, &cd)) {
        lnv_test_fonts_close(&folder);
        return;
    }
    ui = f.ui.ui;
    fp_add(&f, NULL);
    LNV_CHECK_OK(lnv_node_set_string(ui, lnv_node_parent(ui, f.ui.node), LNV_PROP_FONT_FAMILY, "Family 000"));
    fp_wait(&f);
    LNV_CHECK_OK(lnv_node_focus(ui, f.ui.node, LNV_FOCUS_TAB));
    lnv_tracking_allocator_stats(&f.ui.tr, &st);
    start = st.live_bytes;
    for (round = 0u; round < 2u; ++round) {
        pk_key(&f.ui, LNV_KEY_DOWN, LNV_MOD_ALT);
        fp_wait(&f);
        for (i = 0u; i < COUNT; ++i) {
            char name[32];
            (void)snprintf(name, sizeof(name), "Family %03u", (unsigned)i);
            if (strcmp(fp_drawn_with(&f, name), name) == 0) ++seen;
            else lnv_test_failf(__FILE__, __LINE__, "%s: %s", name, fp_drawn_with(&f, name));
            lnv_tracking_allocator_stats(&f.ui.tr, &st);
            if (st.live_bytes > most) most = st.live_bytes;
            pk_key(&f.ui, LNV_KEY_DOWN, 0u);
            fp_wait(&f);
        }
        pk_key(&f.ui, LNV_KEY_ESCAPE, 0u);
        pk_step(&f.ui);
        pk_draw(&f.ui);
        lnv_tracking_allocator_stats(&f.ui.tr, &st);
        /* The first time there are a popup, its rows and pictures of the letters, which stay; no font. */
        if (round == 0u) LNV_CHECK(st.live_bytes < start + weigh * 4u);
        else LNV_CHECK(st.live_bytes < closed + weigh);
        closed = st.live_bytes;
    }
    LNV_CHECK_EQ_INT(seen, 2 * COUNT);
    printf("  %u families, %.1f MB: at most %.1f MB, closed %.1f MB\n", (unsigned)COUNT, (double)weigh * COUNT / 1e6,
           (double)(most - start) / 1e6, (double)(closed - start) / 1e6);
    /* Two collections of 24 families at a time. */
    LNV_CHECK(most - start < weigh * 52u);
    pk_close(&f.ui);
    lnv_test_fonts_close(&folder);
#else
    /* The fonts that are installed: those that come first. */
    FpUi f;
    LnvUi *ui;
    LnvAllocStats st;
    LnvFontCollectionDesc cd = lnv_font_collection_desc_default();
#  if defined(__ANDROID__)
    /* The font of the UI may need another one for one of the names. Its whole file is in memory then, and stays: 20 MB for Chinese. */
    const uint64_t names = 64u * 1024u * 1024u;
#  else
    const uint64_t names = 4u * 1024u * 1024u;          /* the names in the font of the UI, and glyphs */
#  endif
    uint64_t start, kept[2];
    uint32_t i, round;
    memset(&f, 0, sizeof(f));
    if (!pk_open_fonts(&f.ui, true, &cd)) return;
    ui = f.ui.ui;
    fp_add(&f, NULL);
    fp_wait(&f);
    LNV_CHECK_OK(lnv_node_focus(ui, f.ui.node, LNV_FOCUS_TAB));
    lnv_tracking_allocator_stats(&f.ui.tr, &st);
    start = st.live_bytes;
    for (round = 0u; round < 2u; ++round) {
        pk_key(&f.ui, LNV_KEY_DOWN, LNV_MOD_ALT);
        fp_wait(&f);
        for (i = 0u; i < 6u; ++i) {
            pk_key(&f.ui, LNV_KEY_PAGEDOWN, 0u);
            fp_wait(&f);
        }
        pk_key(&f.ui, LNV_KEY_ESCAPE, 0u);
        pk_step(&f.ui);
        pk_draw(&f.ui);
        lnv_tracking_allocator_stats(&f.ui.tr, &st);
        kept[round] = st.live_bytes > start ? st.live_bytes - start : 0u;
    }
    printf("  closed: %.1f MB more than before, and %.1f MB the second time\n", (double)kept[0] / 1e6, (double)kept[1] / 1e6);
    LNV_CHECK(kept[0] < names);
    LNV_CHECK(kept[1] < kept[0] + 1024u * 1024u);       /* no font that was only shown stays */
    pk_close(&f.ui);
#endif
}

/* ==== Memory and lifetime ==================================================================== */

#define FP_WITHOUT_MEMORY(most, ...)                              \
    do {                                                          \
        for (n = 0, done = false; n < (most) && !done; ++n) {     \
            lnv_tracking_allocator_fail_after(&f.ui.tr, n);       \
            __VA_ARGS__                                           \
        }                                                         \
        LNV_CHECK(done && n > 1);                                 \
    } while (0)

static void test_font_out_of_memory(void)
{
    FpUi f;
    LnvUi *ui;
    LnvNode made = {0u};
    LnvResult r;
    int64_t n;
    bool done;
    if (!fp_open(&f, true)) return;
    ui = f.ui.ui;
    FP_WITHOUT_MEMORY(1000, {
        r = lnv_node_create(ui, LNV_WIDGET_FONT_PICKER, &made);
        lnv_tracking_allocator_fail_after(&f.ui.tr, -1);
        done = r == LNV_OK;
        LNV_CHECK(done || (r == LNV_ERR_OUT_OF_MEMORY && made.id == 0u));
    });
    lnv_node_destroy(ui, made);
    /* The program chooses: the first time the list is read, later there is one. */
    FP_WITHOUT_MEMORY(1000, {
        r = lnv_node_set_string(ui, f.ui.node, LNV_PROP_FAMILY, "Zed");
        lnv_tracking_allocator_fail_after(&f.ui.tr, -1);
        done = r == LNV_OK;
        LNV_CHECK(done || r == LNV_ERR_OUT_OF_MEMORY);
        FP_CHECK(done ? "Zed" : "", done ? "Zed" : "", false, 0u);
    });
    FP_WITHOUT_MEMORY(1000, {
        r = lnv_node_set_string(ui, f.ui.node, LNV_PROP_FAMILY, "Not here");
        lnv_tracking_allocator_fail_after(&f.ui.tr, -1);
        done = r == LNV_OK;
        FP_CHECK(done ? "Not here" : "Zed", done ? "Not here" : "Zed", false, 0u);
    });
    FP_WITHOUT_MEMORY(1000, {
        r = lnv_node_set_string(ui, f.ui.node, LNV_PROP_FAMILY, "Neither");
        lnv_tracking_allocator_fail_after(&f.ui.tr, -1);
        done = r == LNV_OK;
        FP_CHECK(done ? "Neither" : "Not here", done ? "Neither" : "Not here", false, 0u);
    });
    FP_WITHOUT_MEMORY(2000, {
        r = lnv_node_set_bool(ui, f.ui.node, LNV_PROP_OPEN, true);
        lnv_tracking_allocator_fail_after(&f.ui.tr, -1);
        done = r == LNV_OK;
        LNV_CHECK(done || r == LNV_ERR_OUT_OF_MEMORY);
        FP_CHECK("Neither", "Neither", done, 0u);
    });
    pk_step(&f.ui);
    PK_CHECK_STR(fp_items(&f), "Neither|" FP_ALL_);
    /* The user chooses one that is stored under another name, which nobody has written yet. */
    LNV_CHECK_OK(lnv_node_set_bool(ui, f.ui.node, LNV_PROP_OPEN, false));
    LNV_CHECK_OK(lnv_node_set_string(ui, lnv_node_parent(ui, f.ui.node), LNV_PROP_LANG, "zh-Hans"));
    pk_step(&f.ui);
    LNV_CHECK_OK(lnv_node_set_bool(ui, f.ui.node, LNV_PROP_OPEN, true));
    pk_step(&f.ui);
    FP_WITHOUT_MEMORY(1000, {
        const uint32_t sub = fp_sub(&f, FP_ZH_HEI);
        LNV_CHECK(sub != 0u);
        lnv_tracking_allocator_fail_after(&f.ui.tr, n);
        (void)lnv_ui_semantic_action_ex(ui, lnv_semantic_id_virtual(f.combo, sub), LNV_SEM_ACTION_CLICK, NULL);
        lnv_tracking_allocator_fail_after(&f.ui.tr, -1);
        done = f.ui.changes > 0u;
        pk_step(&f.ui);
        FP_CHECK(done ? "New Hei" : "Neither", done ? FP_ZH_HEI : "Neither", false, done ? 1u : 0u);
        if (!done) LNV_CHECK_OK(lnv_node_set_bool(ui, f.ui.node, LNV_PROP_OPEN, true));
        pk_step(&f.ui);
    });
    /* Drawing: a row without a preview has the font of the UI, and it is asked for again. */
    LNV_CHECK_OK(lnv_node_set_bool(ui, f.ui.node, LNV_PROP_OPEN, true));
    pk_step(&f.ui);
    pk_draw(&f.ui);
    fp_wait(&f);
    PK_CHECK_STR(fp_drawn_with(&f, "Zed"), "Zed");
    fp_close(&f);
}

/* There is no memory for the name of a row while its preview is there: a few letters are missing in that frame, not all of it. */
static void test_font_drawn_without_memory(void)
{
    FpUi f;
    LnvNode area;
    int64_t n;
    if (!fp_open(&f, true)) return;
    area = lnv_node_parent(f.ui.ui, f.ui.node);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui.ui, f.ui.node, LNV_PROP_OPEN, true));
    fp_wait(&f);
    for (n = 0; n < 60; ++n) {
        LnvRender2DTarget rt;
        LnvCanvas *canvas = NULL;
        LnvResult r;
        LNV_CHECK_OK(lnv_node_set_float(f.ui.ui, area, LNV_PROP_FONT_SIZE, n % 2 != 0 ? 13.0f : 15.0f));   /* all are laid out again */
        pk_step(&f.ui);
        memset(&rt, 0, sizeof(rt));
        rt.size = (uint32_t)sizeof(rt);
        rt.texture = f.ui.tex;
        rt.load = LNV_GPU_LOAD_CLEAR;
        rt.content_scale = 1.0f;
        LNV_REQUIRE(lnv_gpu_begin_frame(f.ui.dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_render2d_begin(f.ui.r2d, &rt, &canvas) == LNV_OK);
        lnv_tracking_allocator_fail_after(&f.ui.tr, n);
        LNV_CHECK_EQ_INT(lnv_ui_draw(f.ui.ui, canvas), LNV_OK);
        lnv_tracking_allocator_fail_after(&f.ui.tr, -1);
        r = lnv_render2d_end(f.ui.r2d, canvas, NULL);
        LNV_CHECK(r == LNV_OK || r == LNV_ERR_OUT_OF_MEMORY);
        LNV_CHECK_OK(lnv_gpu_end_frame(f.ui.dev));
        pk_step(&f.ui);
        fp_wait(&f);
    }
    fp_close(&f);
}

/* Chosen by typing: nothing shows the name of what was chosen before any more, and it has to come back. */
static void test_font_out_of_memory_typed(void)
{
    FpUi f;
    LnvUi *ui;
    LnvEvent ev;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    int64_t n;
    bool done;
    if (!fp_open(&f, false)) return;
    ui = f.ui.ui;
    LNV_CHECK_OK(lnv_node_set_string(ui, lnv_node_parent(ui, f.ui.node), LNV_PROP_LANG, "zh-Hans"));
    LNV_CHECK_OK(lnv_node_set_string(ui, f.ui.node, LNV_PROP_FAMILY, "Zed"));
    pk_step(&f.ui);
    pk_step(&f.ui);
    LNV_CHECK_OK(lnv_node_focus(ui, f.ui.node, LNV_FOCUS_TAB));
    pk_key(&f.ui, LNV_KEY_DOWN, 0u);
    FP_CHECK("Old Song", FP_ZH_SONG, false, 1u);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.u.key.key = LNV_KEY_RETURN;
    fi.width = (float)PK_W_;
    fi.height = (float)PK_H_;
    fi.content_scale = 1.0f;
    FP_WITHOUT_MEMORY(1000, {
        lnv_tracking_allocator_fail_after(&f.ui.tr, -1);
        fp_type(&f, "\xE9\xBB\x91");   /* the first letter of the name in Chinese */
        fi.time_ns = ev.timestamp_ns = f.ui.t += LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        lnv_tracking_allocator_fail_after(&f.ui.tr, n);
        (void)lnv_ui_update(ui);   /* the event has its turn here */
        lnv_tracking_allocator_fail_after(&f.ui.tr, -1);
        done = f.ui.changes > 1u;
        pk_step(&f.ui);
        if (!done) pk_key(&f.ui, LNV_KEY_ESCAPE, 0u);   /* the list can still be open */
        FP_CHECK(done ? "New Hei" : "Old Song", done ? FP_ZH_HEI : FP_ZH_SONG, false, done ? 2u : 1u);
    });
    fp_close(&f);
}

static void fp_destroy_it(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    const LnvNode node = *(const LnvNode *)user;
    (void)ev;
    lnv_node_destroy(ui, node);
}

static void test_font_destroyed_in_a_handler(void)
{
    static const LnvUiEventType types[] = {LNV_UI_EVENT_CHANGE, LNV_UI_EVENT_VALUE_COMMITTED};
    FpUi f;
    LnvUi *ui;
    uint32_t i, how;
    for (i = 0u; i < 2u; ++i) {
        for (how = 0u; how < 4u; ++how) {
            if (!fp_open(&f, false)) return;
            ui = f.ui.ui;
            LNV_CHECK_OK(lnv_node_on(ui, f.ui.node, types[i], 0u, fp_destroy_it, &f.ui.node, NULL));
            LNV_CHECK_OK(lnv_node_focus(ui, f.ui.node, LNV_FOCUS_TAB));
            if (how == 0u) {
                pk_key(&f.ui, LNV_KEY_DOWN, 0u);
            } else if (how == 3u) {
                LnvRect r;
                pk_key(&f.ui, LNV_KEY_RETURN, 0u);
                r = lnv_node_window_bounds(ui, fp_row(&f, "Zed"));
                pk_click(&f.ui, lnv_vec2(r.x + 5.0f, r.y + 5.0f));
            } else {
                fp_type(&f, "zed");
                pk_key(&f.ui, how == 1u ? LNV_KEY_RETURN : LNV_KEY_TAB, 0u);
            }
            if (lnv_ui_get_node_(ui, f.ui.node) != NULL || ui->popups.count > 0u) lnv_test_failf(__FILE__, __LINE__, "%u, %u", (unsigned)i, (unsigned)how);
            pk_step(&f.ui);
            fp_close(&f);
        }
    }
}

/* On OOM, FontPicker retries relisting (lang change) and stale row accessibleName on the next frame (KI-2124). */
static void test_font_oom_retry(void)
{
    /* 1. Relist in lnv_wfont_late_ fails with OOM after lang changes, then retries next frame. */
    {
        FpUi f;
        LnvUi *ui;
        LnvNode area;
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();
        uint32_t oom_hits = 0u;
        int64_t n;
        bool done = false;
        if (!fp_open(&f, false)) return;
        ui = f.ui.ui;
        area = lnv_node_parent(ui, f.ui.node);
        fi.width = (float)PK_W_;
        fi.height = (float)PK_H_;
        fi.content_scale = 1.0f;
        LNV_CHECK_OK(lnv_node_set_string(ui, f.ui.node, LNV_PROP_FAMILY, "New Hei"));
        LNV_CHECK_OK(lnv_node_set_bool(ui, f.ui.node, LNV_PROP_OPEN, true));
        pk_step(&f.ui);
        FP_CHECK("New Hei", "New Hei", true, 0u);
        for (n = 0; n < 200 && !done; ++n) {
            /* Start in English, switch to zh-Hans; first frame schedules lnv_wfont_late_ from measure_. */
            LNV_CHECK_OK(lnv_node_set_string(ui, area, LNV_PROP_LANG, "en"));
            pk_step(&f.ui);
            pk_step(&f.ui);
            FP_CHECK("New Hei", "New Hei", true, 0u);
            LNV_CHECK_OK(lnv_node_set_string(ui, area, LNV_PROP_LANG, "zh-Hans"));
            pk_step(&f.ui);
            LNV_CHECK(lnv_ui_needs_frame(ui, NULL));
            fi.time_ns = f.ui.t += LNV_NS_PER_MS;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            lnv_tracking_allocator_fail_after(&f.ui.tr, n);
            (void)lnv_ui_update(ui);
            lnv_tracking_allocator_fail_after(&f.ui.tr, -1);
            if (strcmp(fp_text(&f), FP_ZH_HEI) == 0 && strstr(fp_items(&f), FP_ZH_HEI) != NULL) {
                done = true;
            } else {
                int64_t dl = INT64_MAX;
                oom_hits++;
                /* Persistent OOM must back off (not spin every frame): needs_frame is false with a ~0.5s deadline. */
                LNV_CHECK(!lnv_ui_needs_frame(ui, &dl));
                LNV_CHECK(dl > f.ui.t && dl <= f.ui.t + 600 * LNV_NS_PER_MS);
                /* A short frame before the backoff deadline does not spin or retry early. */
                f.ui.t += 16 * LNV_NS_PER_MS;
                pk_step(&f.ui);
                LNV_CHECK(strcmp(fp_text(&f), "New Hei") == 0);
                dl = INT64_MAX;
                LNV_CHECK(!lnv_ui_needs_frame(ui, &dl));
                LNV_CHECK(dl > f.ui.t && dl <= f.ui.t + 600 * LNV_NS_PER_MS);
                /* Once 0.5 s elapses and memory is available, the retry runs and completes. */
                f.ui.t += 500 * LNV_NS_PER_MS;
                pk_step(&f.ui);
                FP_CHECK("New Hei", FP_ZH_HEI, true, 0u);
                LNV_CHECK(strstr(fp_items(&f), FP_ZH_HEI) != NULL);
                LNV_CHECK(strstr(fp_items(&f), "New Hei|") == NULL);
                dl = INT64_MAX;
                LNV_CHECK(!lnv_ui_needs_frame(ui, &dl));
                LNV_CHECK(dl == INT64_MAX);
            }
        }
        LNV_CHECK(done && oom_hits > 0u);
        fp_close(&f);
    }

    /* 2. Row accessibleName write in lnv_wfont_row_bind_ fails with OOM, then retries next frame. */
    {
        enum { COUNT = 60 };
        static char names[COUNT][16];
        LnvFontCollectionDesc cd = lnv_font_collection_desc_default();
        LnvFontSource sources[COUNT];
        uint8_t *data[COUNT];
        FpUi f;
        LnvUi *ui;
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();
        uint32_t i, stale_hits = 0u;
        int64_t n;
        bool done = false;
        memset(&f, 0, sizeof(f));
        memset(sources, 0, sizeof(sources));
        for (i = 0u; i < COUNT; ++i) {
            FpFont font = {NULL, NULL, 0u};
            (void)snprintf(names[i], sizeof(names[i]), "Family %03u", (unsigned)i);
            font.name = names[i];
            data[i] = fp_make_font(&font, &sources[i].data_size);
            sources[i].data = data[i];
        }
        cd.sources = sources;
        cd.source_count = COUNT;
        cd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        if (pk_open_fonts(&f.ui, false, &cd)) {
            ui = f.ui.ui;
            fp_add(&f, NULL);
            LNV_CHECK_OK(lnv_node_set_length(ui, f.ui.node, LNV_PROP_MAX_DROPDOWN_HEIGHT, lnv_length_dp(60.0f)));
            pk_step(&f.ui);
            LNV_CHECK_OK(lnv_node_focus(ui, f.ui.node, LNV_FOCUS_TAB));
            fi.width = (float)PK_W_;
            fi.height = (float)PK_H_;
            fi.content_scale = 1.0f;
            for (n = -1; n < 48 && !done; ++n) {   /* first without a limit, so that what is kept from then on is there */
                /* Another family each time: once a row has had a name, the name is there and needs no memory. */
                const char *name = names[COUNT - 2 - (int)n];
                LnvEvent ev;
                /* Open fresh with Family 000 at row 0 and this one off-screen. */
                pk_key(&f.ui, LNV_KEY_ESCAPE, 0u);
                pk_key(&f.ui, LNV_KEY_DOWN, LNV_MOD_ALT);
                LNV_REQUIRE(fp_row(&f, "Family 000").id != 0u);
                LNV_REQUIRE(fp_row(&f, name).id == 0u);
                /* Filter to it while limiting allocations so row_bind_ fails accessibleName. */
                memset(&ev, 0, sizeof(ev));
                ev.type = LNV_EVENT_TEXT_INPUT;
                ev.u.text.text = name + strlen("Family ");
                fi.time_ns = ev.timestamp_ns = f.ui.t += LNV_NS_PER_MS;
                LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
                LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
                lnv_tracking_allocator_fail_after(&f.ui.tr, n);
                (void)lnv_ui_update(ui);
                lnv_tracking_allocator_fail_after(&f.ui.tr, -1);
                if (strcmp(fp_items(&f), name) == 0) {
                    if (fp_row(&f, name).id != 0u) {
                        done = n >= 0;
                    } else {
                        stale_hits++;
                        LNV_CHECK(lnv_ui_needs_frame(ui, NULL));
                        pk_step(&f.ui);
                        LNV_CHECK(fp_row(&f, name).id != 0u);
                        LNV_CHECK(!lnv_ui_needs_frame(ui, NULL));
                    }
                }
            }
            LNV_CHECK(done && stale_hits > 0u);
            pk_close(&f.ui);
        }
        for (i = 0u; i < COUNT; ++i) free(data[i]);
    }
}

typedef struct FpExpSpy_ {
    uint32_t expanded_added;
    bool last_expanded;
} FpExpSpy_;

static void fp_watch_expanded_(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    FpExpSpy_ *s = (FpExpSpy_ *)user;
    uint32_t i;
    LNV_UNUSED(ui);
    for (i = 0u; i < count; ++i) {
        if (events[i].kind != LNV_SEM_EVENT_STATE_CHANGED) continue;
        if ((events[i].new_states & LNV_SEM_STATE_EXPANDED) != 0u) {
            s->expanded_added++;
            s->last_expanded = true;
        } else if ((events[i].old_states & LNV_SEM_STATE_EXPANDED) != 0u) {
            s->last_expanded = false;
        }
    }
}

/* KI-1299: model denying open=true on FontPicker must not notify EXPANDED on its ComboBox. */
static void test_font_open_denied_by_model(void)
{
    FpUi f;
    PkAnswer open;
    FpExpSpy_ spy;
    LnvValue no = lnv_value_bool(false);
    memset(&spy, 0, sizeof(spy));
    if (!fp_open(&f, false)) return;
    pk_bind_answer(&f.ui, &open, LNV_PROP_OPEN);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui.ui, f.ui.node, LNV_PROP_ENABLED, false));
    pk_step(&f.ui);
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(f.ui.ui, fp_watch_expanded_, &spy));

    lnv_context_clear_error(f.ui.ctx);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui.ui, f.ui.node, LNV_PROP_ENABLED, true));
    LNV_CHECK_OK(lnv_node_focus(f.ui.ui, f.ui.node, LNV_FOCUS_TAB));
    open.answer = &no;
    pk_key(&f.ui, LNV_KEY_DOWN, LNV_MOD_ALT);
    LNV_CHECK(!fp_is_open(&f));
    LNV_CHECK_EQ_INT(f.ui.ui->popups.count, 0u);
    LNV_CHECK_EQ_INT(spy.expanded_added, 0u);
    LNV_CHECK(!spy.last_expanded);
    LNV_CHECK_EQ_INT(lnv_context_last_error(f.ui.ctx)[0], '\0');

    LNV_CHECK_OK(lnv_ui_set_semantic_observer(f.ui.ui, NULL, NULL));
    fp_close(&f);
}

LNV_TEST_SUITE(ui_widgets_font) = {
    {"ui.widgets.font.list_and_filter", test_font_list_and_filter},
    {"ui.widgets.font.language", test_font_language},
    {"ui.widgets.font.choose", test_font_choose},
    {"ui.widgets.font.program", test_font_program},
    {"ui.widgets.font.model_answers_at_once", test_font_model_answers_at_once},
    {"ui.widgets.font.tab_order", test_font_tab_order},
    {"ui.widgets.font.semantics", test_font_semantics},
    {"ui.widgets.font.previews", test_font_previews},
    {"ui.widgets.font.previews_without_threads", test_font_previews_without_threads},
    {"ui.widgets.font.previews_rtl", test_font_previews_rtl},
    {"ui.widgets.font.scrolled_away", test_font_scrolled_away},
    {"ui.widgets.font.late_for_its_row", test_font_late_for_its_row},
    {"ui.widgets.font.closed_in_a_system_font", test_font_closed_in_a_system_font},
    {"ui.widgets.font.destroyed_by_a_task", test_font_destroyed_by_a_task},
    {"ui.widgets.font.destroyed_while_typing", test_font_destroyed_while_typing},
    {"ui.widgets.font.closed_while_loading", test_font_closed_while_loading},
    {"ui.widgets.font.other_fonts", test_font_other_fonts},
    {"ui.widgets.font.system_memory", test_font_system_memory},
    {"ui.widgets.font.out_of_memory", test_font_out_of_memory},
    {"ui.widgets.font.out_of_memory_typed", test_font_out_of_memory_typed},
    {"ui.widgets.font.drawn_without_memory", test_font_drawn_without_memory},
    {"ui.widgets.font.destroyed_in_a_handler", test_font_destroyed_in_a_handler},
    {"ui.widgets.font.oom_retry", test_font_oom_retry},
    {"ui.widgets.font.open_denied_by_model", test_font_open_denied_by_model},
};
LNV_TEST_SUITE_COUNT(ui_widgets_font);
