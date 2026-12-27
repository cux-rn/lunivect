/*
 * Lunivect UI tests - ColorPicker and ColorWell (RFC-0041 section 8).
 * SPDX-License-Identifier: MIT
 */
#include "widgets/widget_color_picker.h"
#include "picker_ui.h"

#include <math.h>

#define CW_FIELD_ 999u   /* the text field, where a test names a part */

static LnvColor8 cw_rgb(uint32_t rrggbb)
{
    return lnv_color8((uint8_t)(rrggbb >> 16), (uint8_t)(rrggbb >> 8), (uint8_t)rrggbb, 255u);
}

static const char *cw_color(PkUi *f, LnvNode node)
{
    static char buf[LNV_WCLR_HEX_BYTES_];
    LnvValue v;
    LNV_CHECK_OK(lnv_node_get(f->ui, node, LNV_PROP_COLOR, &v));
    LNV_CHECK_EQ_INT(v.type, LNV_VALUE_COLOR);
    lnv_wclr_hex_(v.u.color, v.u.color.a < 255u, buf);
    return buf;
}

static const char *cw_text(PkUi *f, LnvNode picker)
{
    LnvValue v;
    LNV_CHECK_OK(lnv_node_get(f->ui, lnv_node_first_child(f->ui, picker), LNV_PROP_TEXT, &v));
    return v.type == LNV_VALUE_STRING && v.u.str.ptr != NULL ? v.u.str.ptr : "";
}

/* The part of `picker` that has the keyboard; 0: none. */
static uint32_t cw_part(PkUi *f, LnvNode picker)
{
    const LnvSemanticId id = lnv_ui_semantic_focused(f->ui);
    if (id.node.id == picker.id) return id.sub_id;
    return id.node.id != 0u && id.node.id == lnv_node_first_child(f->ui, picker).id ? CW_FIELD_ : 0u;
}

/* The parts that are drawn; the text field is a control of its own. */
static uint32_t cw_children(PkUi *f, LnvNode node, uint32_t ids[80])
{
    LnvSemanticId all[80];
    const uint32_t count = lnv_ui_semantic_children_ex(f->ui, lnv_semantic_id_node(node), all, 80u);
    uint32_t i, n = 0u;
    for (i = 0u; i < count && i < 80u; ++i) {
        if (all[i].node.id == node.id) ids[n++] = all[i].sub_id;
    }
    return n;
}

static LnvNode cw_add(PkUi *f, LnvNode parent, LnvWidgetClassId widget, float x, float y)
{
    LnvNode node = {0u};
    LNV_CHECK_OK(lnv_node_create(f->ui, widget, &node));
    LNV_CHECK_OK(lnv_node_append(f->ui, parent, node));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, node, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(x)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, node, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(y)));
    return node;
}

/* f->node is at (40, 30), and there is nothing else. */
static bool cw_open_ex(PkUi *f, LnvWidgetClassId widget, uint32_t color, bool rtl, bool gpu, LnvNode *out_area)
{
    LnvNode area = {0u};
    if (!pk_open(f, gpu)) return false;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f->ui, LNV_WIDGETS_LAYOUT));
    LNV_CHECK_OK(lnv_ui_register_widget_color_well(f->ui));   /* brings the picker */
    LNV_CHECK_OK(lnv_node_create(f->ui, LNV_WIDGET_ABSOLUTE, &area));
    LNV_CHECK_OK(lnv_node_append(f->ui, lnv_ui_root(f->ui), area));
    LNV_CHECK_OK(lnv_node_set_enum(f->ui, lnv_ui_root(f->ui), LNV_PROP_DIRECTION, rtl ? 2u : 1u));
    f->node = cw_add(f, area, widget, 40.0f, 30.0f);
    LNV_CHECK_OK(lnv_node_set_color(f->ui, f->node, LNV_PROP_COLOR, cw_rgb(color)));
    pk_listen(f);
    pk_step(f);
    if (out_area != NULL) *out_area = area;
    return true;
}

static bool cw_open(PkUi *f, LnvWidgetClassId widget, uint32_t color)
{
    return cw_open_ex(f, widget, color, false, false, NULL);
}

#define CW_CHECK_COUNTS(ch, co)                                                                                  \
    do {                                                                                                         \
        if (f.changes != (ch) || f.commits != (co) || f.inner != 0u) {                                           \
            lnv_test_failf(__FILE__, __LINE__, "%u changes (%u), %u commits (%u), %u from inside", (unsigned)f.changes, \
                           (unsigned)(ch), (unsigned)f.commits, (unsigned)(co), (unsigned)f.inner);              \
        }                                                                                                        \
    } while (0)

/* ==== Colours ================================================================================ */

static void test_color_convert(void)
{
    static const struct { uint32_t rgb; float h, s, v; } known[] = {
        {0xFF0000u, 0.0f, 1.0f, 1.0f}, {0xFFFF00u, 60.0f, 1.0f, 1.0f}, {0x00FF00u, 120.0f, 1.0f, 1.0f}, {0x00FFFFu, 180.0f, 1.0f, 1.0f},
        {0x0000FFu, 240.0f, 1.0f, 1.0f}, {0xFF00FFu, 300.0f, 1.0f, 1.0f}, {0x804040u, 0.0f, 0.5f, 0.50196f}, {0xFF0080u, 329.88f, 1.0f, 1.0f},
        {0x336699u, 210.0f, 0.66667f, 0.6f},
    };
    const LnvWclrHsva_ none = {77.0f, 0.25f, 0.5f, 0.75f};
    LnvWclrHsva_ c;
    uint32_t i, bad = 0u;
    for (i = 0u; i < sizeof(known) / sizeof(known[0]); ++i) {
        c = lnv_wclr_hsva_(cw_rgb(known[i].rgb), none);
        LNV_CHECK_NEAR(c.h, known[i].h, 0.01f);
        LNV_CHECK_NEAR(c.s, known[i].s, 0.0001f);
        LNV_CHECK_NEAR(c.v, known[i].v, 0.0001f);
        LNV_CHECK_NEAR(c.a, 1.0f, 0.0f);
    }
    for (i = 0u; i < 4096u; ++i) {
        const LnvColor8 was = lnv_color8((uint8_t)((i >> 8) * 17u), (uint8_t)((i >> 4 & 15u) * 17u), (uint8_t)((i & 15u) * 17u), (uint8_t)(i % 256u));
        c = lnv_wclr_hsva_(was, none);
        if (!lnv_wclr_same_(lnv_wclr_rgba_(c), was) || !(c.h >= 0.0f && c.h < 360.0f)) ++bad;
    }
    LNV_CHECK_EQ_INT(bad, 0);
    /* Grey has no hue, black no saturation either. */
    c = lnv_wclr_hsva_(cw_rgb(0x808080u), none);
    LNV_CHECK(c.h == 77.0f && c.s == 0.0f && c.a == 1.0f);
    c = lnv_wclr_hsva_(cw_rgb(0x000000u), none);
    LNV_CHECK(c.h == 77.0f && c.s == 0.25f && c.v == 0.0f);
    /* 360 degrees are red again. */
    c.h = 360.0f;
    c.s = c.v = 1.0f;
    LNV_CHECK(lnv_wclr_same_(lnv_wclr_rgba_(c), lnv_color8(255u, 0u, 0u, 255u)));
}

/* ==== The keyboard =========================================================================== */

/* < > ^ v the arrows, l r u d with Shift, P N page up and down, H E home and end, + Tab, - Shift+Tab, \n Return, s Space,
 * \033 Escape. */
static void cw_do(PkUi *f, const char *script)
{
    static const char codes[] = "<>^vlrudPNHE+-\ns\033";
    static const LnvKey keys[] = {LNV_KEY_LEFT, LNV_KEY_RIGHT, LNV_KEY_UP, LNV_KEY_DOWN, LNV_KEY_LEFT, LNV_KEY_RIGHT, LNV_KEY_UP,
                                  LNV_KEY_DOWN, LNV_KEY_PAGEUP, LNV_KEY_PAGEDOWN, LNV_KEY_HOME, LNV_KEY_END, LNV_KEY_TAB, LNV_KEY_TAB,
                                  LNV_KEY_RETURN, LNV_KEY_SPACE, LNV_KEY_ESCAPE};
    for (; *script != '\0'; ++script) {
        const char *k = strchr(codes, *script);
        LNV_REQUIRE(k != NULL);
        pk_key(f, keys[k - codes], strchr("lrud-", *script) != NULL ? LNV_MOD_SHIFT : 0u);
    }
}

static const uint32_t cw_twelve[12] = {0xFF0000u, 0x00FF00u, 0x0000FFu, 0xFFFF00u, 0x00FFFFu, 0xFF00FFu,
                                       0x000000u, 0x808080u, 0xFFFFFFu, 0x336699u, 0x996633u, 0x123456u};

static void cw_set_swatches(PkUi *f, LnvNode node, uint32_t count)
{
    LnvColor8 colors[12];
    uint32_t i;
    for (i = 0u; i < count; ++i) colors[i] = cw_rgb(cw_twelve[i]);
    LNV_CHECK_OK(lnv_color_picker_set_swatches(f->ui, node, count > 0u ? colors : NULL, count));
    pk_step(f);
}

#define CW_SWATCH_(i) (LNV_WCLR_SWATCH_ + (i))

static void test_color_keys(void)
{
    static const struct {
        uint32_t color, swatches;
        bool alpha, rtl;
        const char *script, *want;
        uint32_t part, changes, commits;
    } cases[] = {
        /* the plane: left and right are the saturation, up and down the brightness */
        {0xFF0000u, 0u, false, false, "", "#FF0000", LNV_WCLR_SATURATION_, 0u, 0u},
        {0xFF0000u, 0u, false, false, "<", "#FF0303", LNV_WCLR_SATURATION_, 1u, 1u},
        {0xFF0000u, 0u, false, false, "<>", "#FF0000", LNV_WCLR_SATURATION_, 2u, 2u},
        {0xFF0000u, 0u, false, false, ">", "#FF0000", LNV_WCLR_SATURATION_, 0u, 0u},
        {0xFF0000u, 0u, false, false, "v", "#FC0000", LNV_WCLR_BRIGHTNESS_, 1u, 1u},
        {0xFF0000u, 0u, false, false, "^", "#FF0000", LNV_WCLR_BRIGHTNESS_, 0u, 0u},
        {0xFF0000u, 0u, false, false, "ll", "#FF3333", LNV_WCLR_SATURATION_, 2u, 2u},
        {0xFF0000u, 0u, false, false, "lllr", "#FF3333", LNV_WCLR_SATURATION_, 4u, 4u},
        {0xFF0000u, 0u, false, false, "dd", "#CC0000", LNV_WCLR_BRIGHTNESS_, 2u, 2u},
        {0xFF0000u, 0u, false, false, "dddu", "#CC0000", LNV_WCLR_BRIGHTNESS_, 4u, 4u},
        {0xFF0000u, 0u, false, false, "NN", "#CC0000", LNV_WCLR_BRIGHTNESS_, 2u, 2u},
        {0xFF0000u, 0u, false, false, "NNNP", "#CC0000", LNV_WCLR_BRIGHTNESS_, 4u, 4u},
        {0xFF0000u, 0u, false, false, "H", "#FFFFFF", LNV_WCLR_SATURATION_, 1u, 1u},
        {0xFFCCCCu, 0u, false, false, "E", "#FF0000", LNV_WCLR_SATURATION_, 1u, 1u},
        {0xFF0000u, 0u, false, false, "\ns\033", "#FF0000", LNV_WCLR_SATURATION_, 0u, 0u},   /* not for this */
        /* black: the saturation is there, but it cannot be seen yet */
        {0x000000u, 0u, false, false, ">", "#000000", LNV_WCLR_SATURATION_, 0u, 0u},
        {0x000000u, 0u, false, false, "rrrrru", "#1A0D0D", LNV_WCLR_BRIGHTNESS_, 1u, 1u},
        /* it is a picture: the same from right to left */
        {0xFF0000u, 0u, false, true, "ll", "#FF3333", LNV_WCLR_SATURATION_, 2u, 2u},
        /* the hue */
        {0xFF0000u, 0u, false, false, "+>", "#FF0400", LNV_WCLR_HUE_, 1u, 1u},
        {0xFF0000u, 0u, false, false, "+^", "#FF0400", LNV_WCLR_HUE_, 1u, 1u},
        {0xFF0400u, 0u, false, false, "+<", "#FF0000", LNV_WCLR_HUE_, 1u, 1u},
        {0xFF0400u, 0u, false, false, "+v", "#FF0000", LNV_WCLR_HUE_, 1u, 1u},
        {0xFF0000u, 0u, false, false, "+<v", "#FF0000", LNV_WCLR_HUE_, 0u, 0u},
        {0xFF0000u, 0u, false, false, "+rr", "#FF5500", LNV_WCLR_HUE_, 2u, 2u},
        {0xFF0000u, 0u, false, false, "+uuud", "#FF5500", LNV_WCLR_HUE_, 4u, 4u},
        {0xFF0000u, 0u, false, false, "+PPPN", "#FF5500", LNV_WCLR_HUE_, 4u, 4u},
        {0xFF5500u, 0u, false, false, "+H", "#FF0000", LNV_WCLR_HUE_, 1u, 1u},
        {0xFF0000u, 0u, false, false, "+E", "#FF0000", LNV_WCLR_HUE_, 0u, 0u},   /* 360 degrees are the same red */
        {0xFF0000u, 0u, false, false, "+Ell", "#FF0055", LNV_WCLR_HUE_, 2u, 2u},
        {0x808080u, 0u, false, false, "+rr-E", "#802B00", LNV_WCLR_SATURATION_, 1u, 1u},   /* a grey keeps it until it can be seen */
        {0xFF0000u, 0u, false, true, "+rr", "#FF5500", LNV_WCLR_HUE_, 2u, 2u},
        /* the opacity */
        {0xFF0000u, 0u, true, false, "++<", "#FF0000FC", LNV_WCLR_OPACITY_, 1u, 1u},
        {0xFF0000u, 0u, true, false, "++<<", "#FF0000FA", LNV_WCLR_OPACITY_, 2u, 2u},   /* 98 %, not 1 % less than FC */
        {0xFF0000u, 0u, true, false, "++ll", "#FF0000CC", LNV_WCLR_OPACITY_, 2u, 2u},
        {0xFF0000u, 0u, true, false, "++NNNP", "#FF0000CC", LNV_WCLR_OPACITY_, 4u, 4u},
        {0xFF0000u, 0u, true, false, "++H", "#FF000000", LNV_WCLR_OPACITY_, 1u, 1u},
        {0xFF0000u, 0u, true, false, "++HE", "#FF0000", LNV_WCLR_OPACITY_, 2u, 2u},
        {0xFF0000u, 0u, true, false, "++HE--", "#FF0000", LNV_WCLR_SATURATION_, 2u, 2u},
        /* Tab, there and back */
        {0xFF0000u, 0u, false, false, "+", "#FF0000", LNV_WCLR_HUE_, 0u, 0u},
        {0xFF0000u, 0u, false, false, "++", "#FF0000", CW_FIELD_, 0u, 0u},
        {0xFF0000u, 0u, false, false, "++-", "#FF0000", LNV_WCLR_HUE_, 0u, 0u},
        {0xFF0000u, 0u, true, false, "+++", "#FF0000", CW_FIELD_, 0u, 0u},
        {0xFF0000u, 0u, true, false, "+++-", "#FF0000", LNV_WCLR_OPACITY_, 0u, 0u},
        {0xFF0000u, 3u, true, false, "+++", "#FF0000", CW_SWATCH_(0u), 0u, 0u},
        {0xFF0000u, 3u, true, false, "++++-", "#FF0000", CW_SWATCH_(0u), 0u, 0u},
        {0xFF0000u, 3u, true, false, "++++----", "#FF0000", LNV_WCLR_SATURATION_, 0u, 0u},
        {0xFF0000u, 0u, false, false, "^+-", "#FF0000", LNV_WCLR_BRIGHTNESS_, 0u, 0u},   /* back to the one that was moved last */
        /* the swatches, 10 in a row */
        {0xFF0000u, 12u, false, false, "++<^", "#FF0000", CW_SWATCH_(0u), 0u, 0u},
        {0xFF0000u, 12u, false, false, "++>", "#FF0000", CW_SWATCH_(1u), 0u, 0u},
        {0xFF0000u, 12u, false, false, "++>\n", "#00FF00", CW_SWATCH_(1u), 1u, 1u},
        {0xFF0000u, 12u, false, false, "++>>s", "#0000FF", CW_SWATCH_(2u), 1u, 1u},
        {0xFF0000u, 12u, false, false, "++>>s\n", "#0000FF", CW_SWATCH_(2u), 1u, 1u},   /* chosen already */
        {0xFF0000u, 12u, false, false, "++>v", "#FF0000", CW_SWATCH_(11u), 0u, 0u},
        {0xFF0000u, 12u, false, false, "++>vv^", "#FF0000", CW_SWATCH_(1u), 0u, 0u},
        {0xFF0000u, 12u, false, false, "++>>v", "#FF0000", CW_SWATCH_(2u), 0u, 0u},   /* there is none below */
        {0xFF0000u, 12u, false, false, "++E>", "#FF0000", CW_SWATCH_(11u), 0u, 0u},
        {0xFF0000u, 12u, false, false, "++E<", "#FF0000", CW_SWATCH_(10u), 0u, 0u},
        {0xFF0000u, 12u, false, false, "++EH", "#FF0000", CW_SWATCH_(0u), 0u, 0u},
        {0xFF0000u, 12u, false, false, "++rP", "#FF0000", CW_SWATCH_(0u), 0u, 0u},
        {0xFF0000u, 12u, false, true, "++<", "#FF0000", CW_SWATCH_(1u), 0u, 0u},   /* these do turn round */
        {0xFF0000u, 12u, false, true, "++<<>", "#FF0000", CW_SWATCH_(1u), 0u, 0u},
    };
    size_t i;
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        PkUi f;
        uint32_t part;
        if (!cw_open_ex(&f, LNV_WIDGET_COLOR_PICKER, cases[i].color, cases[i].rtl, false, NULL)) return;
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_SHOW_ALPHA, cases[i].alpha));
        cw_set_swatches(&f, f.node, cases[i].swatches);
        LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
        cw_do(&f, cases[i].script);
        part = cw_part(&f, f.node);
        if (strcmp(cw_color(&f, f.node), cases[i].want) != 0 || part != cases[i].part || f.changes != cases[i].changes || f.commits != cases[i].commits || f.inner != 0u) {
            lnv_test_failf(__FILE__, __LINE__, "case %u \"%s\": %s (%s), part %u (%u), %u changes (%u), %u commits (%u), %u from inside", (unsigned)i,
                           cases[i].script, cw_color(&f, f.node), cases[i].want, (unsigned)part, (unsigned)cases[i].part, (unsigned)f.changes,
                           (unsigned)cases[i].changes, (unsigned)f.commits, (unsigned)cases[i].commits, (unsigned)f.inner);
        }
        PK_CHECK_STR(cw_text(&f, f.node) + (cases[i].alpha ? 9u : 7u), "");   /* so many digits, and the right ones: */
        LNV_CHECK(strncmp(cw_text(&f, f.node), cases[i].want, 7u) == 0);
        pk_close(&f);
    }
}

/* With the controls around it: Tab comes in at the plane, goes out behind the text field, and tabIndex counts for all of it. */
static void test_color_tab_order(void)
{
    PkUi f;
    LnvNode area = {0u}, before, after;
    if (!cw_open_ex(&f, LNV_WIDGET_COLOR_PICKER, 0xFF0000u, false, false, &area)) return;
    before = cw_add(&f, area, LNV_WIDGET_COLOR_WELL, 400.0f, 10.0f);
    after = cw_add(&f, area, LNV_WIDGET_COLOR_WELL, 400.0f, 60.0f);
    LNV_CHECK_OK(lnv_node_set_int(f.ui, before, LNV_PROP_TAB_INDEX, 1));
    LNV_CHECK_OK(lnv_node_set_int(f.ui, f.node, LNV_PROP_TAB_INDEX, 2));
    LNV_CHECK_OK(lnv_node_set_int(f.ui, after, LNV_PROP_TAB_INDEX, 3));
    pk_step(&f);
    LNV_CHECK_OK(lnv_node_focus(f.ui, before, LNV_FOCUS_TAB));
    cw_do(&f, "+");
    LNV_CHECK_EQ_INT(cw_part(&f, f.node), LNV_WCLR_SATURATION_);
    cw_do(&f, "++");
    LNV_CHECK_EQ_INT(cw_part(&f, f.node), CW_FIELD_);
    cw_do(&f, "+");
    LNV_CHECK_EQ_U64(f.ui->focused_node.id, after.id);
    cw_do(&f, "-");
    LNV_CHECK_EQ_INT(cw_part(&f, f.node), CW_FIELD_);
    cw_do(&f, "--");
    LNV_CHECK_EQ_INT(cw_part(&f, f.node), LNV_WCLR_SATURATION_);
    cw_do(&f, "-");
    LNV_CHECK_EQ_U64(f.ui->focused_node.id, before.id);
    /* Left on the hue, entered at the plane. */
    cw_do(&f, "++");
    LNV_CHECK_EQ_INT(cw_part(&f, f.node), LNV_WCLR_HUE_);
    LNV_CHECK_OK(lnv_node_focus(f.ui, before, LNV_FOCUS_POINTER));
    cw_do(&f, "+");
    LNV_CHECK_EQ_INT(cw_part(&f, f.node), LNV_WCLR_SATURATION_);
    pk_close(&f);
}

/* ==== The pointer ============================================================================ */

static LnvVec2 cw_at(PkUi *f, LnvNode node, uint32_t part, float x, float y)
{
    const LnvRect r = pk_info(f, node, part).bounds_dip;
    LNV_CHECK(r.w > 0.0f && r.h > 0.0f);
    return part <= LNV_WCLR_BRIGHTNESS_ ? lnv_vec2(r.x + x * r.w, r.y + y * r.h) : lnv_vec2(r.x + 7.0f + x * (r.w - 14.0f), r.y + 7.0f);
}

static void test_color_drag(void)
{
    PkUi f;
    LnvVec2 at;
    if (!cw_open(&f, LNV_WIDGET_COLOR_PICKER, 0xFF0000u)) return;
    /* One commit for a whole drag. */
    at = cw_at(&f, f.node, LNV_WCLR_SATURATION_, 0.25f, 0.25f);
    pk_pointer(&f, LNV_EVENT_POINTER_DOWN, at.x, at.y);
    PK_CHECK_STR(cw_color(&f, f.node), "#BF8F8F");
    CW_CHECK_COUNTS(1u, 0u);
    at = cw_at(&f, f.node, LNV_WCLR_SATURATION_, 0.6f, 0.4f);
    pk_pointer(&f, LNV_EVENT_POINTER_MOVE, at.x, at.y);
    PK_CHECK_STR(cw_color(&f, f.node), "#993D3D");
    CW_CHECK_COUNTS(2u, 0u);
    pk_pointer(&f, LNV_EVENT_POINTER_MOVE, -100.0f, 499.0f);   /* outside: the nearest */
    PK_CHECK_STR(cw_color(&f, f.node), "#000000");
    pk_pointer(&f, LNV_EVENT_POINTER_MOVE, 599.0f, 0.0f);
    PK_CHECK_STR(cw_color(&f, f.node), "#FF0000");
    pk_pointer(&f, LNV_EVENT_POINTER_MOVE, 599.0f, 1.0f);
    CW_CHECK_COUNTS(4u, 0u);
    pk_pointer(&f, LNV_EVENT_POINTER_UP, 599.0f, 0.0f);
    CW_CHECK_COUNTS(4u, 1u);
    pk_pointer(&f, LNV_EVENT_POINTER_MOVE, at.x, at.y);
    CW_CHECK_COUNTS(4u, 1u);
    LNV_CHECK_EQ_U64(f.ui->focused_node.id, f.node.id);

    /* The hue stays through grey and black. */
    pk_click(&f, cw_at(&f, f.node, LNV_WCLR_HUE_, 0.5f, 0.0f));
    PK_CHECK_STR(cw_color(&f, f.node), "#00FFFF");
    CW_CHECK_COUNTS(5u, 2u);
    LNV_CHECK_EQ_INT(cw_part(&f, f.node), LNV_WCLR_HUE_);
    at = cw_at(&f, f.node, LNV_WCLR_SATURATION_, 0.0f, 0.0f);
    pk_pointer(&f, LNV_EVENT_POINTER_DOWN, at.x, at.y);
    PK_CHECK_STR(cw_color(&f, f.node), "#FFFFFF");
    LNV_CHECK_NEAR(pk_info(&f, f.node, LNV_WCLR_HUE_).base.value, 180.0f, 0.0f);
    pk_pointer(&f, LNV_EVENT_POINTER_MOVE, at.x + 300.0f, at.y + 300.0f);
    PK_CHECK_STR(cw_color(&f, f.node), "#000000");
    LNV_CHECK_NEAR(pk_info(&f, f.node, LNV_WCLR_HUE_).base.value, 180.0f, 0.0f);
    LNV_CHECK_NEAR(pk_info(&f, f.node, LNV_WCLR_SATURATION_).base.value, 100.0f, 0.0f);
    pk_pointer(&f, LNV_EVENT_POINTER_MOVE, at.x + 300.0f, at.y);
    PK_CHECK_STR(cw_color(&f, f.node), "#00FFFF");
    pk_pointer(&f, LNV_EVENT_POINTER_UP, at.x + 300.0f, at.y);
    CW_CHECK_COUNTS(8u, 3u);

    /* A hue for white: nothing to see, nothing to report, and there when the plane is used. */
    LNV_CHECK_OK(lnv_node_set_color(f.ui, f.node, LNV_PROP_COLOR, cw_rgb(0xFFFFFFu)));
    pk_click(&f, cw_at(&f, f.node, LNV_WCLR_HUE_, 1.0f / 3.0f, 0.0f));
    PK_CHECK_STR(cw_color(&f, f.node), "#FFFFFF");
    CW_CHECK_COUNTS(8u, 3u);
    at = cw_at(&f, f.node, LNV_WCLR_SATURATION_, 1.0f, 0.0f);
    pk_click(&f, lnv_vec2(at.x - 0.01f, at.y));
    PK_CHECK_STR(cw_color(&f, f.node), "#00FF00");
    CW_CHECK_COUNTS(9u, 4u);

    /* The bars can be hit a little above and below; between the plane and the bar there is the hue as well, but only half-way. */
    at = cw_at(&f, f.node, LNV_WCLR_HUE_, 0.0f, 0.0f);
    pk_click(&f, lnv_vec2(at.x, at.y - 7.0f - 5.0f));
    CW_CHECK_COUNTS(9u, 4u);
    pk_click(&f, lnv_vec2(at.x, at.y - 7.0f - 3.0f));
    PK_CHECK_STR(cw_color(&f, f.node), "#FF0000");
    CW_CHECK_COUNTS(10u, 5u);
    pk_close(&f);
}

/* The same as pk_pointer, by another finger. */
static void cw_finger(PkUi *f, LnvEventType type, float x, float y)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.u.pointer.pointer_id = 7u;
    ev.u.pointer.pointer_type = LNV_POINTER_TOUCH;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    ev.u.pointer.button = type == LNV_EVENT_POINTER_MOVE ? LNV_BUTTON_NONE : LNV_BUTTON_LEFT;
    pk_push(f, &ev);
    pk_step(f);
}

static void test_color_drag_escape(void)
{
    PkUi f;
    LnvVec2 at;
    LnvEvent ev;
    char was[16];
    uint32_t i;
    if (!cw_open(&f, LNV_WIDGET_COLOR_PICKER, 0x808080u)) return;
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_SHOW_ALPHA, true));
    pk_step(&f);
    pk_click(&f, cw_at(&f, f.node, LNV_WCLR_HUE_, 0.5f, 0.0f));   /* the grey has a hue now */
    CW_CHECK_COUNTS(0u, 0u);
    at = cw_at(&f, f.node, LNV_WCLR_SATURATION_, 1.0f, 0.5f);
    pk_pointer(&f, LNV_EVENT_POINTER_DOWN, at.x - 1.0f, at.y);
    pk_pointer(&f, LNV_EVENT_POINTER_MOVE, at.x, at.y - 200.0f);
    PK_CHECK_STR(cw_color(&f, f.node), "#00FFFF");
    CW_CHECK_COUNTS(2u, 0u);
    pk_key(&f, LNV_KEY_ESCAPE, 0u);
    PK_CHECK_STR(cw_color(&f, f.node), "#808080");
    PK_CHECK_STR(cw_text(&f, f.node), "#808080FF");
    LNV_CHECK_NEAR(pk_info(&f, f.node, LNV_WCLR_HUE_).base.value, 180.0f, 0.0f);
    CW_CHECK_COUNTS(3u, 0u);
    pk_pointer(&f, LNV_EVENT_POINTER_MOVE, at.x, at.y);   /* the button is still down: over */
    pk_pointer(&f, LNV_EVENT_POINTER_UP, at.x, at.y);
    PK_CHECK_STR(cw_color(&f, f.node), "#808080");
    CW_CHECK_COUNTS(3u, 0u);

    /* The opacity, cancelled by the system: as if the button had been released. */
    at = cw_at(&f, f.node, LNV_WCLR_OPACITY_, 0.2f, 0.0f);
    pk_pointer(&f, LNV_EVENT_POINTER_DOWN, at.x, at.y);
    PK_CHECK_STR(cw_color(&f, f.node), "#80808033");
    CW_CHECK_COUNTS(4u, 0u);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_CANCEL;
    ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    pk_push(&f, &ev);
    pk_step(&f);
    CW_CHECK_COUNTS(4u, 1u);

    /* Switched off in the middle of a drag, and on again: it is over. */
    pk_pointer(&f, LNV_EVENT_POINTER_DOWN, at.x, at.y);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_ENABLED, false));
    pk_step(&f);
    pk_pointer(&f, LNV_EVENT_POINTER_MOVE, at.x + 100.0f, at.y);
    pk_pointer(&f, LNV_EVENT_POINTER_UP, at.x + 100.0f, at.y);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_ENABLED, true));
    pk_step(&f);
    pk_pointer(&f, LNV_EVENT_POINTER_MOVE, at.x + 50.0f, at.y);
    PK_CHECK_STR(cw_color(&f, f.node), "#80808033");
    CW_CHECK_COUNTS(4u, 1u);

    /* The same behind a change: that stays, so there is one step to undo. The UI cancels the drag of a control that is off. */
    pk_pointer(&f, LNV_EVENT_POINTER_DOWN, at.x, at.y);
    pk_pointer(&f, LNV_EVENT_POINTER_MOVE, at.x + 20.0f, at.y);
    CW_CHECK_COUNTS(5u, 1u);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_ENABLED, false));
    CW_CHECK_COUNTS(5u, 1u);
    pk_step(&f);
    CW_CHECK_COUNTS(5u, 2u);
    pk_pointer(&f, LNV_EVENT_POINTER_UP, at.x + 20.0f, at.y);
    CW_CHECK_COUNTS(5u, 2u);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_ENABLED, true));
    LNV_CHECK_OK(lnv_node_set_color(f.ui, f.node, LNV_PROP_COLOR, lnv_color8(0x80u, 0x80u, 0x80u, 0x33u)));
    pk_step(&f);

    /* The bar goes away while it is held. */
    pk_pointer(&f, LNV_EVENT_POINTER_DOWN, at.x, at.y);
    LNV_CHECK_EQ_INT(cw_part(&f, f.node), LNV_WCLR_OPACITY_);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_SHOW_ALPHA, false));
    pk_step(&f);
    LNV_CHECK_EQ_INT(cw_part(&f, f.node), LNV_WCLR_HUE_);
    pk_pointer(&f, LNV_EVENT_POINTER_MOVE, at.x + 100.0f, at.y);
    PK_CHECK_STR(cw_color(&f, f.node), "#80808033");   /* the opacity stays as it was */
    PK_CHECK_STR(cw_text(&f, f.node), "#808080");
    pk_pointer(&f, LNV_EVENT_POINTER_UP, at.x + 100.0f, at.y);
    CW_CHECK_COUNTS(5u, 2u);

    /* The same behind a change, which is committed when the user lets go: the program has only written a property. */
    for (i = 0u; i < 2u; ++i) {
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_SHOW_ALPHA, true));
        pk_step(&f);
        pk_pointer(&f, LNV_EVENT_POINTER_DOWN, at.x, at.y);
        pk_pointer(&f, LNV_EVENT_POINTER_MOVE, at.x + 20.0f, at.y);
        (void)snprintf(was, sizeof(was), "%s", cw_color(&f, f.node));
        CW_CHECK_COUNTS(6u + i, 2u + i);
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_SHOW_ALPHA, false));
        pk_step(&f);
        CW_CHECK_COUNTS(6u + i, 2u + i);
        pk_pointer(&f, LNV_EVENT_POINTER_MOVE, at.x + 100.0f, at.y - 100.0f);
        PK_CHECK_STR(cw_color(&f, f.node), was);
        if (i == 0u) {
            pk_pointer(&f, LNV_EVENT_POINTER_UP, at.x + 100.0f, at.y);
            CW_CHECK_COUNTS(6u, 3u);
            pk_pointer(&f, LNV_EVENT_POINTER_MOVE, at.x + 50.0f, at.y);
            LNV_CHECK_OK(lnv_node_set_color(f.ui, f.node, LNV_PROP_COLOR, lnv_color8(0x80u, 0x80u, 0x80u, 0x33u)));
        } else {   /* Escape still takes it back */
            pk_key(&f, LNV_KEY_ESCAPE, 0u);
            pk_pointer(&f, LNV_EVENT_POINTER_UP, at.x + 100.0f, at.y);
            PK_CHECK_STR(cw_color(&f, f.node), "#80808033");
            CW_CHECK_COUNTS(8u, 3u);
        }
    }
    pk_close(&f);
}

static void cw_no_opacity(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    (void)user;
    LNV_CHECK_OK(lnv_node_set_bool(ui, ev->current, LNV_PROP_SHOW_ALPHA, false));
}

/* A second finger does not move what the first one holds, and what the first one has changed is committed once. */
static void test_color_other_finger(void)
{
    PkUi f;
    LnvVec2 hue, plane;
    char was[16];
    if (!cw_open(&f, LNV_WIDGET_COLOR_PICKER, 0x804040u)) return;
    hue = cw_at(&f, f.node, LNV_WCLR_HUE_, 0.3f, 0.0f);
    plane = cw_at(&f, f.node, LNV_WCLR_SATURATION_, 0.2f, 0.2f);
    pk_pointer(&f, LNV_EVENT_POINTER_DOWN, hue.x, hue.y);
    CW_CHECK_COUNTS(1u, 0u);
    (void)snprintf(was, sizeof(was), "%s", cw_color(&f, f.node));
    cw_finger(&f, LNV_EVENT_POINTER_MOVE, hue.x + 60.0f, hue.y);
    PK_CHECK_STR(cw_color(&f, f.node), was);
    cw_finger(&f, LNV_EVENT_POINTER_UP, hue.x + 60.0f, hue.y);
    CW_CHECK_COUNTS(1u, 0u);
    pk_pointer(&f, LNV_EVENT_POINTER_MOVE, hue.x + 10.0f, hue.y);
    CW_CHECK_COUNTS(2u, 0u);
    pk_pointer(&f, LNV_EVENT_POINTER_UP, hue.x + 10.0f, hue.y);
    CW_CHECK_COUNTS(2u, 1u);

    /* It presses somewhere else, and that changes nothing: the plane is there already. */
    pk_click(&f, plane);
    CW_CHECK_COUNTS(3u, 2u);
    pk_pointer(&f, LNV_EVENT_POINTER_DOWN, hue.x, hue.y);
    CW_CHECK_COUNTS(4u, 2u);
    cw_finger(&f, LNV_EVENT_POINTER_DOWN, plane.x, plane.y);
    cw_finger(&f, LNV_EVENT_POINTER_UP, plane.x, plane.y);
    pk_pointer(&f, LNV_EVENT_POINTER_UP, hue.x, hue.y);
    CW_CHECK_COUNTS(4u, 3u);

    /* It presses on the opacity, and the program takes that bar away when it hears of what the first one has chosen. */
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_SHOW_ALPHA, true));
    LNV_CHECK_OK(lnv_node_set_color(f.ui, f.node, LNV_PROP_COLOR, lnv_color8(0x80u, 0x40u, 0x40u, 0x80u)));
    pk_step(&f);
    plane = cw_at(&f, f.node, LNV_WCLR_OPACITY_, 0.8f, 0.0f);
    pk_pointer(&f, LNV_EVENT_POINTER_DOWN, hue.x, hue.y);
    CW_CHECK_COUNTS(5u, 3u);
    LNV_CHECK_OK(lnv_node_on(f.ui, f.node, LNV_UI_EVENT_VALUE_COMMITTED, 0u, cw_no_opacity, NULL, NULL));
    (void)snprintf(was, sizeof(was), "%s", cw_color(&f, f.node));
    cw_finger(&f, LNV_EVENT_POINTER_DOWN, plane.x, plane.y);
    cw_finger(&f, LNV_EVENT_POINTER_MOVE, plane.x - 50.0f, plane.y);
    cw_finger(&f, LNV_EVENT_POINTER_UP, plane.x - 50.0f, plane.y);
    pk_pointer(&f, LNV_EVENT_POINTER_UP, hue.x, hue.y);
    PK_CHECK_STR(cw_color(&f, f.node), was);
    CW_CHECK_COUNTS(5u, 4u);
    pk_close(&f);
}

static void test_color_swatches(void)
{
    PkUi f;
    LnvColor8 colors[LNV_COLOR_PICKER_MAX_SWATCHES + 1u];
    const LnvColor8 half = {0u, 255u, 0u, 128u}, others[3] = {{1u, 1u, 1u, 255u}, {2u, 2u, 2u, 255u}, {3u, 3u, 3u, 255u}};
    uint32_t ids[80];
    LnvVec2 at;
    LnvNode none = {0u};
    uint32_t i;
    if (!cw_open(&f, LNV_WIDGET_COLOR_PICKER, 0xFF0000u)) return;
    cw_set_swatches(&f, f.node, 12u);
    /* Pressed and released on the same one. */
    pk_click(&f, pk_middle(&f, f.node, CW_SWATCH_(9u)));
    PK_CHECK_STR(cw_color(&f, f.node), "#336699");
    PK_CHECK_STR(cw_text(&f, f.node), "#336699");
    CW_CHECK_COUNTS(1u, 1u);
    LNV_CHECK_EQ_INT(cw_part(&f, f.node), CW_SWATCH_(9u));
    at = pk_middle(&f, f.node, CW_SWATCH_(1u));
    pk_pointer(&f, LNV_EVENT_POINTER_DOWN, at.x, at.y);
    CW_CHECK_COUNTS(1u, 1u);
    at = pk_middle(&f, f.node, CW_SWATCH_(2u));
    pk_pointer(&f, LNV_EVENT_POINTER_UP, at.x, at.y);
    PK_CHECK_STR(cw_color(&f, f.node), "#336699");
    CW_CHECK_COUNTS(1u, 1u);
    /* There are others when it is released: the user has not chosen that one. */
    pk_pointer(&f, LNV_EVENT_POINTER_DOWN, at.x, at.y);
    LNV_CHECK_OK(lnv_color_picker_set_swatches(f.ui, f.node, others, 3u));
    pk_step(&f);
    pk_pointer(&f, LNV_EVENT_POINTER_UP, at.x, at.y);
    PK_CHECK_STR(cw_color(&f, f.node), "#336699");
    CW_CHECK_COUNTS(1u, 1u);

    /* Without the bar the opacity of the program stays; with it a swatch has its own. */
    LNV_CHECK_OK(lnv_color_picker_set_swatches(f.ui, f.node, &half, 1u));
    LNV_CHECK_OK(lnv_node_set_color(f.ui, f.node, LNV_PROP_COLOR, lnv_color8(1u, 2u, 3u, 100u)));
    pk_step(&f);
    PK_CHECK_STR(pk_info(&f, f.node, CW_SWATCH_(0u)).base.name, "#00FF0080");
    pk_click(&f, pk_middle(&f, f.node, CW_SWATCH_(0u)));
    PK_CHECK_STR(cw_color(&f, f.node), "#00FF0064");
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_SHOW_ALPHA, true));
    pk_step(&f);
    pk_click(&f, pk_middle(&f, f.node, CW_SWATCH_(0u)));
    PK_CHECK_STR(cw_color(&f, f.node), "#00FF0080");

    /* Fewer than the current one, and none. */
    cw_set_swatches(&f, f.node, 12u);
    pk_click(&f, pk_middle(&f, f.node, CW_SWATCH_(11u)));
    cw_set_swatches(&f, f.node, 3u);
    LNV_CHECK_EQ_INT(cw_part(&f, f.node), CW_SWATCH_(0u));
    LNV_CHECK_EQ_INT(cw_children(&f, f.node, ids), 7);
    LNV_CHECK_EQ_INT(ids[3], LNV_WCLR_OPACITY_);
    LNV_CHECK_EQ_INT(ids[6], CW_SWATCH_(2u));
    cw_set_swatches(&f, f.node, 0u);
    LNV_CHECK_EQ_INT(cw_part(&f, f.node), LNV_WCLR_SATURATION_);
    LNV_CHECK_EQ_INT(cw_children(&f, f.node, ids), 4);

    /* What it does not take. */
    for (i = 0u; i <= LNV_COLOR_PICKER_MAX_SWATCHES; ++i) colors[i] = cw_rgb(i);
    LNV_CHECK_OK(lnv_color_picker_set_swatches(f.ui, f.node, colors, LNV_COLOR_PICKER_MAX_SWATCHES));
    LNV_CHECK_EQ_INT(lnv_color_picker_set_swatches(f.ui, f.node, colors, LNV_COLOR_PICKER_MAX_SWATCHES + 1u), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_INT(lnv_color_picker_set_swatches(f.ui, f.node, NULL, 1u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_color_picker_set_swatches(NULL, f.node, colors, 1u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_color_picker_set_swatches(f.ui, lnv_ui_root(f.ui), colors, 1u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_color_picker_set_swatches(f.ui, none, colors, 1u), LNV_ERR_STALE_HANDLE);
    lnv_ui_begin_read_only_(f.ui);
    LNV_CHECK_EQ_INT(lnv_color_picker_set_swatches(f.ui, f.node, colors, 1u), LNV_ERR_PRECONDITION);
    lnv_ui_end_read_only_(f.ui);
    LNV_CHECK_EQ_INT(cw_children(&f, f.node, ids), 68);
    pk_step(&f);
    pk_click(&f, pk_middle(&f, f.node, CW_SWATCH_(63u)));
    PK_CHECK_STR(cw_color(&f, f.node), "#00003F");
    pk_close(&f);
}

/* ==== The program and the text ============================================================== */

static void test_color_program(void)
{
    PkUi f;
    if (!cw_open(&f, LNV_WIDGET_COLOR_PICKER, 0xFF0000u)) return;
    /* A hue and a saturation that the 8 bits do not tell: they stay if the same colour is written, as a binding does. */
    pk_click(&f, cw_at(&f, f.node, LNV_WCLR_HUE_, 0.6f, 0.0f));
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
    cw_do(&f, "-HN");
    PK_CHECK_STR(cw_color(&f, f.node), "#E6E6E6");
    f.changes = f.commits = 0u;
    LNV_CHECK_OK(lnv_node_set_color(f.ui, f.node, LNV_PROP_COLOR, cw_rgb(0xE6E6E6u)));
    LNV_CHECK_NEAR(pk_info(&f, f.node, LNV_WCLR_HUE_).base.value, 216.0f, 0.0f);
    LNV_CHECK_NEAR(pk_info(&f, f.node, LNV_WCLR_BRIGHTNESS_).base.value, 90.0f, 0.0f);
    /* Another opacity is not another hue. */
    LNV_CHECK_OK(lnv_node_set_color(f.ui, f.node, LNV_PROP_COLOR, lnv_color8(0xE6u, 0xE6u, 0xE6u, 0x80u)));
    LNV_CHECK_NEAR(pk_info(&f, f.node, LNV_WCLR_HUE_).base.value, 216.0f, 0.0f);
    PK_CHECK_STR(cw_text(&f, f.node), "#E6E6E6");
    /* Another grey keeps the hue, another colour has its own. */
    LNV_CHECK_OK(lnv_node_set_color(f.ui, f.node, LNV_PROP_COLOR, cw_rgb(0x333333u)));
    LNV_CHECK_NEAR(pk_info(&f, f.node, LNV_WCLR_HUE_).base.value, 216.0f, 0.0f);
    PK_CHECK_STR(cw_text(&f, f.node), "#333333");
    LNV_CHECK_OK(lnv_node_set_color(f.ui, f.node, LNV_PROP_COLOR, cw_rgb(0x00FF00u)));
    LNV_CHECK_NEAR(pk_info(&f, f.node, LNV_WCLR_HUE_).base.value, 120.0f, 0.0f);
    LNV_CHECK_NEAR(pk_info(&f, f.node, LNV_WCLR_SATURATION_).base.value, 100.0f, 0.0f);
    CW_CHECK_COUNTS(0u, 0u);   /* the program raises no events */
    LNV_CHECK_OK(lnv_node_clear(f.ui, f.node, LNV_PROP_COLOR));
    PK_CHECK_STR(cw_text(&f, f.node), "#000000");
    LNV_CHECK_NEAR(pk_info(&f, f.node, LNV_WCLR_SATURATION_).base.value, 100.0f, 0.0f);
    /* So dark that there is no other hue near it: not lost when only the opacity is another one. */
    LNV_CHECK_OK(lnv_node_set_color(f.ui, f.node, LNV_PROP_COLOR, cw_rgb(0x020000u)));
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
    cw_do(&f, "+>>>>>");
    LNV_CHECK_NEAR(pk_info(&f, f.node, LNV_WCLR_HUE_).base.value, 5.0f, 0.0f);
    LNV_CHECK_OK(lnv_node_set_color(f.ui, f.node, LNV_PROP_COLOR, lnv_color8(2u, 0u, 0u, 0x80u)));
    LNV_CHECK_NEAR(pk_info(&f, f.node, LNV_WCLR_HUE_).base.value, 5.0f, 0.0f);
    CW_CHECK_COUNTS(0u, 0u);
    pk_close(&f);
}

/* A handler that only allows some colours, such as those of a palette. */
static void cw_on_change_round(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvValue v;
    (void)user;
    LNV_CHECK_OK(lnv_node_get(ui, ev->target, LNV_PROP_COLOR, &v));
    v.u.color.r = (uint8_t)(v.u.color.r & 0xC0u);
    LNV_CHECK_OK(lnv_node_set(ui, ev->target, LNV_PROP_COLOR, &v));
}

static void test_color_rounded_by_the_program(void)
{
    PkUi f;
    LnvVec2 at;
    if (!cw_open(&f, LNV_WIDGET_COLOR_PICKER, 0xC00000u)) return;
    LNV_CHECK_OK(lnv_node_on(f.ui, f.node, LNV_UI_EVENT_CHANGE, 0u, cw_on_change_round, NULL, NULL));
    at = cw_at(&f, f.node, LNV_WCLR_SATURATION_, 1.0f, 0.4f);
    pk_pointer(&f, LNV_EVENT_POINTER_DOWN, at.x - 0.01f, at.y);
    PK_CHECK_STR(cw_color(&f, f.node), "#800000");
    PK_CHECK_STR(cw_text(&f, f.node), "#800000");
    LNV_CHECK_NEAR(pk_info(&f, f.node, LNV_WCLR_BRIGHTNESS_).base.value, 50.0f, 0.0f);
    pk_key(&f, LNV_KEY_ESCAPE, 0u);   /* back to where the drag began */
    PK_CHECK_STR(cw_color(&f, f.node), "#C00000");
    pk_close(&f);
}

/* Select everything in the text field and type over it. */
static void cw_type(PkUi *f, const char *text)
{
    pk_select_all(f);
    if (text[0] == '\0') pk_key(f, LNV_KEY_DELETE, 0u);
    else pk_type(f, text);
}

static void test_color_text(void)
{
    static const struct { bool alpha; const char *typed, *want, *shown; bool counts; } cases[] = {
        {false, "#00FF00", "#00FF00", "#00FF00", true},
        {false, "00ff00", "#00FF00", "#00FF00", true},
        {false, "#0f0", "#00FF00", "#00FF00", true},
        {false, "0f0", "#00FF00", "#00FF00", true},
        {false, "f00", "#FF0000", "#FF0000", false},   /* the same colour */
        {false, "#00FF0080", "#FF0000", "#FF0000", false},
        {false, "00FF0080", "#FF0000", "#FF0000", false},
        {false, "#00FF0", "#FF0000", "#FF0000", false},
        {false, "#0FG", "#FF0000", "#FF0000", false},
        {false, "green", "#FF0000", "#FF0000", false},
        {false, "", "#FF0000", "#FF0000", false},
        {false, "#", "#FF0000", "#FF0000", false},
        {true, "#00FF0080", "#00FF0080", "#00FF0080", true},
        {true, "00ff0080", "#00FF0080", "#00FF0080", true},
        {true, "#00FF00", "#00FF00", "#00FF00FF", true},
        {true, "#0f08", "#FF0000", "#FF0000FF", false},
    };
    size_t i;
    uint32_t how;
    for (how = 0u; how < 3u; ++how) {   /* Return, Tab, or another control */
        for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
            PkUi f;
            LnvNode none = {0u};
            if (!cw_open(&f, LNV_WIDGET_COLOR_PICKER, 0xFF0000u)) return;
            LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_SHOW_ALPHA, cases[i].alpha));
            LNV_CHECK_OK(lnv_node_focus(f.ui, lnv_node_first_child(f.ui, f.node), LNV_FOCUS_TAB));
            cw_type(&f, cases[i].typed);
            PK_CHECK_STR(cw_text(&f, f.node), cases[i].typed);
            PK_CHECK_STR(cw_color(&f, f.node), "#FF0000");   /* not yet */
            CW_CHECK_COUNTS(0u, 0u);
            if (how == 0u) cw_do(&f, "\n");
            else if (how == 1u) cw_do(&f, "-");
            else LNV_CHECK_OK(lnv_node_focus(f.ui, none, LNV_FOCUS_PROGRAM));
            if (strcmp(cw_color(&f, f.node), cases[i].want) != 0 || strcmp(cw_text(&f, f.node), cases[i].shown) != 0) {
                lnv_test_failf(__FILE__, __LINE__, "\"%s\" (%u): %s, shows \"%s\"", cases[i].typed, (unsigned)how, cw_color(&f, f.node), cw_text(&f, f.node));
            }
            CW_CHECK_COUNTS(cases[i].counts ? 1u : 0u, cases[i].counts ? 1u : 0u);
            pk_close(&f);
        }
    }
    {
        PkUi f;
        if (!cw_open(&f, LNV_WIDGET_COLOR_PICKER, 0xFF0000u)) return;
        LNV_CHECK_OK(lnv_node_focus(f.ui, lnv_node_first_child(f.ui, f.node), LNV_FOCUS_TAB));
        /* Escape brings the text back, and nothing else happens. */
        cw_type(&f, "#12");
        cw_do(&f, "\033");
        PK_CHECK_STR(cw_text(&f, f.node), "#FF0000");
        CW_CHECK_COUNTS(0u, 0u);
        /* A colour of the program takes the place of what is being typed; the same one does not. */
        cw_type(&f, "#12");
        LNV_CHECK_OK(lnv_node_set_color(f.ui, f.node, LNV_PROP_COLOR, cw_rgb(0xFF0000u)));
        PK_CHECK_STR(cw_text(&f, f.node), "#12");
        LNV_CHECK_OK(lnv_node_set_color(f.ui, f.node, LNV_PROP_COLOR, cw_rgb(0x0000FFu)));
        PK_CHECK_STR(cw_text(&f, f.node), "#0000FF");
        /* A press on the plane: first the text counts, then the plane. */
        cw_type(&f, "#0f0");
        pk_click(&f, cw_at(&f, f.node, LNV_WCLR_SATURATION_, 0.0f, 0.0f));
        PK_CHECK_STR(cw_color(&f, f.node), "#FFFFFF");
        LNV_CHECK_NEAR(pk_info(&f, f.node, LNV_WCLR_HUE_).base.value, 120.0f, 0.0f);
        CW_CHECK_COUNTS(2u, 2u);
        pk_close(&f);
    }
}

/* ==== Layout and accessibility =============================================================== */

static void test_color_size(void)
{
    PkUi f;
    LnvRect box, r;
    LnvValue pad;
    const float field_h = 28.0f;
    if (!cw_open(&f, LNV_WIDGET_COLOR_PICKER, 0xFF0000u)) return;
    box = lnv_node_window_bounds(f.ui, f.node);
    LNV_CHECK_NEAR(box.w, 240.0f, 0.01f);
    LNV_CHECK_NEAR(box.h, 160.0f + 8.0f + 14.0f + 8.0f + field_h, 0.01f);
    r = pk_info(&f, f.node, LNV_WCLR_SATURATION_).bounds_dip;
    LNV_CHECK(r.x == box.x && r.y == box.y && r.w == 240.0f && r.h == 160.0f);
    r = pk_info(&f, f.node, LNV_WCLR_HUE_).bounds_dip;
    LNV_CHECK(r.x == box.x && r.y == box.y + 168.0f && r.w == 240.0f && r.h == 14.0f);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_SHOW_ALPHA, true));
    cw_set_swatches(&f, f.node, 11u);
    box = lnv_node_window_bounds(f.ui, f.node);
    LNV_CHECK_NEAR(box.h, 160.0f + 22.0f + 22.0f + 8.0f + 44.0f + 8.0f + field_h, 0.01f);
    r = pk_info(&f, f.node, CW_SWATCH_(10u)).bounds_dip;
    LNV_CHECK(r.x == box.x && r.y == box.y + 212.0f + 24.0f && r.w == 20.0f && r.h == 20.0f);
    r = lnv_node_window_bounds(f.ui, lnv_node_first_child(f.ui, f.node));
    LNV_CHECK_NEAR(r.x, box.x + 52.0f, 0.01f);
    LNV_CHECK_NEAR(r.w, 188.0f, 0.01f);
    LNV_CHECK_NEAR(r.y + r.h, box.y + box.h, 0.01f);

    /* Wider: the plane too, and more swatches in a row. */
    LNV_CHECK_OK(lnv_node_set_length(f.ui, f.node, LNV_PROP_WIDTH, lnv_length_dp(400.0f)));
    pk_step(&f);
    box = lnv_node_window_bounds(f.ui, f.node);
    LNV_CHECK_NEAR(box.h, 160.0f + 22.0f + 22.0f + 8.0f + 20.0f + 8.0f + field_h, 0.01f);
    r = pk_info(&f, f.node, LNV_WCLR_BRIGHTNESS_).bounds_dip;
    LNV_CHECK(r.w == 400.0f && r.h == 160.0f);
    LNV_CHECK_NEAR(pk_info(&f, f.node, CW_SWATCH_(10u)).bounds_dip.x, box.x + 240.0f, 0.01f);
    /* Less high: only the plane gives way, and higher: it stays. */
    LNV_CHECK_OK(lnv_node_set_length(f.ui, f.node, LNV_PROP_HEIGHT, lnv_length_dp(200.0f)));
    pk_step(&f);
    LNV_CHECK_NEAR(pk_info(&f, f.node, LNV_WCLR_SATURATION_).bounds_dip.h, 200.0f - 108.0f, 0.01f);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, f.node, LNV_PROP_HEIGHT, lnv_length_dp(400.0f)));
    pk_step(&f);
    LNV_CHECK_NEAR(pk_info(&f, f.node, LNV_WCLR_SATURATION_).bounds_dip.h, 160.0f, 0.01f);
    LNV_CHECK_OK(lnv_node_clear(f.ui, f.node, LNV_PROP_HEIGHT));
    LNV_CHECK_OK(lnv_node_clear(f.ui, f.node, LNV_PROP_WIDTH));
    /* The padding is outside. */
    memset(&pad, 0, sizeof(pad));
    pad.type = LNV_VALUE_THICKNESS;
    pad.u.thickness = lnv_thickness_all(10.0f);
    LNV_CHECK_OK(lnv_node_set(f.ui, f.node, LNV_PROP_PADDING, &pad));
    pk_step(&f);
    box = lnv_node_window_bounds(f.ui, f.node);
    LNV_CHECK_NEAR(box.w, 260.0f, 0.01f);
    LNV_CHECK_NEAR(box.h, 160.0f + 22.0f + 22.0f + 8.0f + 44.0f + 8.0f + field_h + 20.0f, 0.01f);
    LNV_CHECK_NEAR(pk_info(&f, f.node, LNV_WCLR_SATURATION_).bounds_dip.x, box.x + 10.0f, 0.01f);
    pk_close(&f);

    /* From right to left the swatches begin at the right, and the text field is on the left. */
    if (!cw_open_ex(&f, LNV_WIDGET_COLOR_PICKER, 0xFF0000u, true, false, NULL)) return;
    cw_set_swatches(&f, f.node, 3u);
    box = lnv_node_window_bounds(f.ui, f.node);
    LNV_CHECK_NEAR(pk_info(&f, f.node, CW_SWATCH_(0u)).bounds_dip.x, box.x + 220.0f, 0.01f);
    LNV_CHECK_NEAR(pk_info(&f, f.node, CW_SWATCH_(1u)).bounds_dip.x, box.x + 196.0f, 0.01f);
    LNV_CHECK_NEAR(lnv_node_window_bounds(f.ui, lnv_node_first_child(f.ui, f.node)).x, box.x, 0.01f);
    pk_click(&f, pk_middle(&f, f.node, CW_SWATCH_(2u)));
    PK_CHECK_STR(cw_color(&f, f.node), "#0000FF");
    pk_click(&f, cw_at(&f, f.node, LNV_WCLR_HUE_, 0.0f, 0.0f));   /* but red is at the left */
    PK_CHECK_STR(cw_color(&f, f.node), "#FF0000");
    pk_close(&f);
}

static LnvResult cw_act(PkUi *f, LnvNode node, uint32_t sub, uint32_t action, const LnvValue *arg)
{
    const LnvResult r = lnv_ui_semantic_action_ex(f->ui, lnv_semantic_id_virtual(node, sub), action, arg);
    pk_step(f);
    return r;
}

static void test_color_semantics(void)
{
    static const struct { const char *name; float value, most; const char *text; uint32_t flag; } sliders[] = {
        {"Saturation", 67.0f, 100.0f, "67%", LNV_SEM_FLAG_HORIZONTAL}, {"Brightness", 60.0f, 100.0f, "60%", LNV_SEM_FLAG_VERTICAL},
        {"Hue", 210.0f, 360.0f, "210\xC2\xB0", LNV_SEM_FLAG_HORIZONTAL}, {"Opacity", 50.0f, 100.0f, "50%", LNV_SEM_FLAG_HORIZONTAL},
    };
    PkUi f;
    LnvSemanticInfo si = lnv_semantic_info_init();
    LnvValue v;
    LnvNode field;
    LnvUiStringEntry hue = {LNV_UI_STR_HUE, "Farbton"}, hex = {LNV_UI_STR_HEX_COLOR, "Hex-Farbe"}, both[2];
    uint32_t i;
    if (!cw_open(&f, LNV_WIDGET_COLOR_PICKER, 0x336699u)) return;
    LNV_CHECK_OK(lnv_node_set_color(f.ui, f.node, LNV_PROP_COLOR, lnv_color8(0x33u, 0x66u, 0x99u, 0x80u)));
    LNV_CHECK_EQ_INT(lnv_ui_semantic_info(f.ui, lnv_semantic_id_virtual(f.node, LNV_WCLR_OPACITY_), &si), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(lnv_ui_semantic_info(f.ui, lnv_semantic_id_virtual(f.node, CW_SWATCH_(0u)), &si), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(lnv_ui_semantic_info(f.ui, lnv_semantic_id_virtual(f.node, 5u), &si), LNV_ERR_NOT_FOUND);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_SHOW_ALPHA, true));
    cw_set_swatches(&f, f.node, 3u);
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
    LNV_CHECK_EQ_INT(pk_info(&f, f.node, 0u).base.role, LNV_ROLE_GROUP);
    for (i = 0u; i < 4u; ++i) {
        si = pk_info(&f, f.node, i + 1u);
        LNV_CHECK_EQ_INT(si.base.role, LNV_ROLE_SLIDER);
        PK_CHECK_STR(si.base.name, sliders[i].name);
        PK_CHECK_STR(si.base.value_text, sliders[i].text);
        LNV_CHECK(si.base.value == sliders[i].value && si.base.min_value == 0.0f && si.base.max_value == sliders[i].most && si.step == 1.0f);
        LNV_CHECK_EQ_INT(si.flags & (LNV_SEM_FLAG_HORIZONTAL | LNV_SEM_FLAG_VERTICAL), sliders[i].flag);
        LNV_CHECK_EQ_INT((si.base.states & LNV_SEM_STATE_FOCUSED) != 0u, i == 0u);
    }
    si = pk_info(&f, f.node, CW_SWATCH_(1u));
    LNV_CHECK_EQ_INT(si.base.role, LNV_ROLE_BUTTON);
    PK_CHECK_STR(si.base.name, "#00FF00");
    LNV_CHECK(si.pos_in_set == 2u && si.set_size == 3u);
    field = lnv_node_first_child(f.ui, f.node);
    PK_CHECK_STR(pk_info(&f, field, 0u).base.name, "Hex color");
    LNV_CHECK_EQ_INT(lnv_ui_semantic_hit_test(f.ui, cw_at(&f, f.node, LNV_WCLR_HUE_, 0.3f, 0.0f)).sub_id, LNV_WCLR_HUE_);
    LNV_CHECK_EQ_INT(lnv_ui_semantic_hit_test(f.ui, cw_at(&f, f.node, LNV_WCLR_SATURATION_, 0.3f, 0.5f)).sub_id, LNV_WCLR_SATURATION_);
    LNV_CHECK_EQ_INT(lnv_ui_semantic_hit_test(f.ui, pk_middle(&f, f.node, CW_SWATCH_(2u))).sub_id, CW_SWATCH_(2u));

    /* A screen reader changes the sliders, each of them with one onValueCommitted. */
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_FLOAT;
    v.u.f = 100.0f;
    LNV_CHECK_OK(cw_act(&f, f.node, LNV_WCLR_BRIGHTNESS_, LNV_SEM_ACTION_SET_VALUE, &v));
    LNV_CHECK_OK(cw_act(&f, f.node, LNV_WCLR_SATURATION_, LNV_SEM_ACTION_SET_VALUE, &v));
    v.u.f = 120.0f;
    LNV_CHECK_OK(cw_act(&f, f.node, LNV_WCLR_HUE_, LNV_SEM_ACTION_SET_VALUE, &v));
    v.type = LNV_VALUE_INT32;
    v.u.i = 1000;
    LNV_CHECK_OK(cw_act(&f, f.node, LNV_WCLR_OPACITY_, LNV_SEM_ACTION_SET_VALUE, &v));
    PK_CHECK_STR(cw_color(&f, f.node), "#00FF00");
    CW_CHECK_COUNTS(4u, 4u);
    LNV_CHECK_OK(cw_act(&f, f.node, LNV_WCLR_OPACITY_, LNV_SEM_ACTION_DECREMENT, NULL));
    PK_CHECK_STR(cw_color(&f, f.node), "#00FF00FC");
    LNV_CHECK_OK(cw_act(&f, f.node, LNV_WCLR_OPACITY_, LNV_SEM_ACTION_INCREMENT, NULL));
    PK_CHECK_STR(cw_color(&f, f.node), "#00FF00");
    LNV_CHECK_OK(cw_act(&f, f.node, CW_SWATCH_(2u), LNV_SEM_ACTION_CLICK, NULL));
    PK_CHECK_STR(cw_color(&f, f.node), "#0000FF");
    LNV_CHECK_EQ_INT(cw_part(&f, f.node), LNV_WCLR_SATURATION_);   /* none of this moves the focus */
    LNV_CHECK_OK(cw_act(&f, f.node, CW_SWATCH_(2u), LNV_SEM_ACTION_FOCUS, NULL));
    LNV_CHECK_EQ_INT(cw_part(&f, f.node), CW_SWATCH_(2u));
    LNV_CHECK_OK(cw_act(&f, f.node, LNV_WCLR_BRIGHTNESS_, LNV_SEM_ACTION_FOCUS, NULL));
    LNV_CHECK_EQ_INT(cw_part(&f, f.node), LNV_WCLR_BRIGHTNESS_);
    LNV_CHECK_EQ_INT(cw_act(&f, f.node, LNV_WCLR_HUE_, LNV_SEM_ACTION_SET_VALUE, NULL), LNV_ERR_INVALID_ARGUMENT);
    v.type = LNV_VALUE_FLOAT;
    for (i = 0u; i < 3u; ++i) {
        v.u.f = i == 0u ? NAN : i == 1u ? INFINITY : -INFINITY;
        LNV_CHECK_EQ_INT(cw_act(&f, f.node, LNV_WCLR_HUE_, LNV_SEM_ACTION_SET_VALUE, &v), LNV_ERR_INVALID_ARGUMENT);
    }
    PK_CHECK_STR(cw_color(&f, f.node), "#0000FF");
    LNV_CHECK_EQ_INT(cw_act(&f, f.node, LNV_WCLR_HUE_, LNV_SEM_ACTION_CLICK, NULL), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(cw_act(&f, f.node, CW_SWATCH_(3u), LNV_SEM_ACTION_CLICK, NULL) != LNV_OK);
    CW_CHECK_COUNTS(7u, 7u);

    /* Another language. */
    both[0] = hue;
    both[1] = hex;
    LNV_CHECK_OK(lnv_ui_set_string_overrides(f.ui, both, 2u));
    PK_CHECK_STR(pk_info(&f, f.node, LNV_WCLR_HUE_).base.name, "Farbton");
    PK_CHECK_STR(pk_info(&f, field, 0u).base.name, "Hex-Farbe");

    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_ENABLED, false));
    pk_step(&f);
    si = pk_info(&f, f.node, LNV_WCLR_HUE_);
    LNV_CHECK((si.base.states & LNV_SEM_STATE_DISABLED) != 0u && si.base.actions == 0u);
    LNV_CHECK(cw_act(&f, f.node, LNV_WCLR_HUE_, LNV_SEM_ACTION_INCREMENT, NULL) != LNV_OK);
    pk_click(&f, cw_at(&f, f.node, LNV_WCLR_HUE_, 0.0f, 0.0f));
    PK_CHECK_STR(cw_color(&f, f.node), "#0000FF");
    CW_CHECK_COUNTS(7u, 7u);
    pk_close(&f);
}

/* ==== The picture ============================================================================ */

/* Every point of the plane against the formula; it is one image stretched, and no picture is compared by eye here. */
static void cw_check_plane(PkUi *f, float hue, int line)
{
    const LnvRect r = pk_info(f, f->node, LNV_WCLR_SATURATION_).bounds_dip;
    uint8_t *px;
    int32_t x, y, worst = 0;
    pk_step(f);
    pk_draw(f);
    px = pk_pixels(f);
    if (px == NULL) return;
    for (y = 3; y < (int32_t)r.h - 3; y += 2) {
        for (x = 3; x < (int32_t)r.w - 3; x += 2) {
            const uint8_t *p = px + (size_t)((int32_t)r.y + y) * PK_PITCH_ + (size_t)((int32_t)r.x + x) * 4u;
            LnvWclrHsva_ c;
            LnvColor8 want;
            int32_t d;
            c.h = hue;
            c.s = ((float)x + 0.5f) / r.w;
            c.v = 1.0f - ((float)y + 0.5f) / r.h;
            c.a = 1.0f;
            if (y < 14 && (x > (int32_t)r.w - 14 || x < 14)) continue;   /* the handle: the colour is a pure one, or white */
            want = lnv_wclr_rgba_(c);
            d = abs((int32_t)p[0] - want.r);
            if (d > worst) worst = d;
            d = abs((int32_t)p[1] - want.g);
            if (d > worst) worst = d;
            d = abs((int32_t)p[2] - want.b);
            if (d > worst) worst = d;
        }
    }
    if (worst > 3) lnv_test_failf(__FILE__, line, "hue %.0f: %d off", (double)hue, (int)worst);
    /* The bar of the hues: 7 stops. */
    for (x = 0; x <= 24; ++x) {
        const LnvVec2 at = cw_at(f, f->node, LNV_WCLR_HUE_, (float)x / 24.0f, 0.0f);
        const uint8_t *p = px + (size_t)at.y * PK_PITCH_ + (size_t)at.x * 4u;
        LnvWclrHsva_ c;
        LnvColor8 want;
        if (fabsf(15.0f * (float)x - hue) < 20.0f) continue;
        c.h = 15.0f * (float)x;
        c.s = c.v = c.a = 1.0f;
        want = lnv_wclr_rgba_(c);
        if (abs((int32_t)p[0] - want.r) > 6 || abs((int32_t)p[1] - want.g) > 6 || abs((int32_t)p[2] - want.b) > 6) {
            lnv_test_failf(__FILE__, line, "hue %.0f in the bar: %u %u %u, expected %u %u %u", (double)c.h, p[0], p[1], p[2], want.r, want.g, want.b);
        }
    }
    free(px);
}

static void test_color_plane(void)
{
    PkUi f;
    LnvAllocStats st;
    uint64_t made[2] = {0u, 1u};
    LnvVec2 at;
    uint32_t i, round;
    if (!cw_open_ex(&f, LNV_WIDGET_COLOR_PICKER, 0xFF0000u, false, true, NULL)) return;
    cw_check_plane(&f, 0.0f, __LINE__);   /* in the first frame */
    LNV_CHECK_OK(lnv_node_set_color(f.ui, f.node, LNV_PROP_COLOR, cw_rgb(0x00FF00u)));
    cw_check_plane(&f, 120.0f, __LINE__);
    at = cw_at(&f, f.node, LNV_WCLR_HUE_, 0.75f, 0.0f);   /* a drag: the plane is not a frame behind */
    pk_pointer(&f, LNV_EVENT_POINTER_DOWN, at.x, at.y);
    cw_check_plane(&f, 270.0f, __LINE__);
    pk_pointer(&f, LNV_EVENT_POINTER_UP, at.x, at.y);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
    /* Nothing else changes with the hue of white, not even the text. */
    LNV_CHECK_OK(lnv_node_set_color(f.ui, f.node, LNV_PROP_COLOR, cw_rgb(0xFFFFFFu)));
    pk_step(&f);
    pk_draw(&f);
    at = cw_at(&f, f.node, LNV_WCLR_HUE_, 0.25f, 0.0f);
    pk_pointer(&f, LNV_EVENT_POINTER_DOWN, at.x, at.y);
    pk_pointer(&f, LNV_EVENT_POINTER_UP, at.x, at.y);
    cw_check_plane(&f, 90.0f, __LINE__);

    /* Drawing the same again allocates nothing. */
    cw_set_swatches(&f, f.node, 12u);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_SHOW_ALPHA, true));
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
    for (round = 0u; round < 2u; ++round) {
        for (i = 0u; i < 30u; ++i) {
            pk_pointer(&f, LNV_EVENT_POINTER_MOVE, 42.0f + 4.0f * (float)i, 32.0f + 8.0f * (float)i);
            pk_draw(&f);
        }
        lnv_tracking_allocator_stats(&f.tr, &st);
        made[round] = st.total_count;
    }
    LNV_CHECK_EQ_U64(made[1], made[0]);
    pk_close(&f);
}

/* ==== ColorWell ============================================================================== */

static LnvNode cw_popup_picker(PkUi *f, LnvNode well)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(f->ui, well);
    LnvNode none = {0u};
    return n != NULL && n->widget_id == LNV_WIDGET_COLOR_WELL ? ((const LnvWclrSwatches_ *)n->widget_state)->picker : none;
}

static bool cw_is_open(PkUi *f)
{
    return f->ui->popups.count > 0u;
}

static bool cw_open_prop(PkUi *f)
{
    LnvValue v;
    LNV_CHECK_OK(lnv_node_get(f->ui, f->node, LNV_PROP_OPEN, &v));
    return v.u.b;
}

#define CW_CHECK_WELL(want, is_open, ch, co)                                   \
    do {                                                                       \
        PK_CHECK_STR(cw_color(&f, f.node), (want));                            \
        LNV_CHECK_EQ_INT(cw_is_open(&f), (is_open));                           \
        LNV_CHECK_EQ_INT(cw_open_prop(&f), (is_open));                         \
        CW_CHECK_COUNTS((ch), (co));                                           \
    } while (0)

static void test_well_open(void)
{
    PkUi f;
    LnvRect box;
    LnvVec2 mid;
    LnvNode picker;
    LnvNode area = {0u}, other;
    uint32_t i;
    static const struct { LnvKey key; LnvKeyMods mods; bool opens; } keys[] = {
        {LNV_KEY_SPACE, 0u, true}, {LNV_KEY_RETURN, 0u, true}, {LNV_KEY_DOWN, LNV_MOD_ALT, true}, {LNV_KEY_UP, LNV_MOD_ALT, true},
        {LNV_KEY_DOWN, 0u, false}, {LNV_KEY_RETURN, LNV_MOD_CTRL, false},
    };
    if (!cw_open_ex(&f, LNV_WIDGET_COLOR_WELL, 0x336699u, false, false, &area)) return;
    other = cw_add(&f, area, LNV_WIDGET_COLOR_WELL, 400.0f, 30.0f);
    pk_step(&f);
    box = lnv_node_window_bounds(f.ui, f.node);
    mid = pk_middle(&f, f.node, 0u);
    LNV_CHECK_NEAR(box.w, 44.0f, 0.01f);
    LNV_CHECK_NEAR(box.h, 28.0f, 0.01f);
    LNV_CHECK_EQ_U64(cw_popup_picker(&f, f.node).id, 0u);   /* not before it is needed */
    for (i = 0u; i < sizeof(keys) / sizeof(keys[0]); ++i) {
        LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
        pk_key(&f, keys[i].key, keys[i].mods);
        CW_CHECK_WELL("#336699", keys[i].opens, 0u, 0u);
        if (!keys[i].opens) continue;
        picker = cw_popup_picker(&f, f.node);
        LNV_CHECK_EQ_INT(cw_part(&f, picker), LNV_WCLR_SATURATION_);
        pk_key(&f, LNV_KEY_ESCAPE, 0u);
        CW_CHECK_WELL("#336699", false, 0u, 0u);
        LNV_CHECK_EQ_U64(f.ui->focused_node.id, f.node.id);
    }
    /* A press opens it, and the next one closes it. */
    pk_pointer(&f, LNV_EVENT_POINTER_DOWN, mid.x, mid.y);
    CW_CHECK_WELL("#336699", true, 0u, 0u);
    pk_pointer(&f, LNV_EVENT_POINTER_UP, mid.x, mid.y);
    CW_CHECK_WELL("#336699", true, 0u, 0u);
    picker = cw_popup_picker(&f, f.node);
    PK_CHECK_STR(cw_text(&f, picker), "#336699");
    LNV_CHECK_NEAR(lnv_node_window_bounds(f.ui, picker).x, box.x + 9.0f, 0.01f);   /* its border and padding */
    LNV_CHECK_NEAR(lnv_node_window_bounds(f.ui, picker).y, box.y + box.h + 2.0f + 9.0f, 0.01f);
    LNV_CHECK_NEAR(lnv_node_window_bounds(f.ui, picker).w, 240.0f, 0.01f);
    pk_click(&f, mid);
    CW_CHECK_WELL("#336699", false, 0u, 0u);

    /* Return, Alt+Down, and Tab at both ends close it. */
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
    cw_do(&f, "s\n");
    CW_CHECK_WELL("#336699", false, 0u, 0u);
    cw_do(&f, "s");
    pk_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    CW_CHECK_WELL("#336699", false, 0u, 0u);
    cw_do(&f, "s-");
    CW_CHECK_WELL("#336699", false, 0u, 0u);
    LNV_CHECK_EQ_U64(f.ui->focused_node.id, f.node.id);
    cw_do(&f, "s++");
    CW_CHECK_WELL("#336699", true, 0u, 0u);
    LNV_CHECK_EQ_INT(cw_part(&f, picker), CW_FIELD_);
    cw_do(&f, "+");
    CW_CHECK_WELL("#336699", false, 0u, 0u);
    LNV_CHECK_EQ_U64(f.ui->focused_node.id, other.id);
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
    cw_do(&f, "s++\n");   /* in the text field, with nothing typed */
    CW_CHECK_WELL("#336699", false, 0u, 0u);

    /* Disabled. */
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_ENABLED, false));
    pk_step(&f);
    pk_click(&f, mid);
    LNV_CHECK(cw_act(&f, f.node, 0u, LNV_SEM_ACTION_EXPAND, NULL) != LNV_OK);
    CW_CHECK_WELL("#336699", false, 0u, 0u);
    pk_close(&f);
}

static void test_well_commit(void)
{
    PkUi f;
    LnvNode picker, area = {0u};
    LnvVec2 at;
    if (!cw_open_ex(&f, LNV_WIDGET_COLOR_WELL, 0xFF0000u, false, false, &area)) return;
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
    cw_do(&f, "s");
    picker = cw_popup_picker(&f, f.node);
    /* Every change is there at once; one commit, at the end. */
    cw_do(&f, "ll");
    CW_CHECK_WELL("#FF3333", true, 2u, 0u);
    pk_click(&f, cw_at(&f, picker, LNV_WCLR_HUE_, 1.0f / 3.0f, 0.0f));
    CW_CHECK_WELL("#33FF33", true, 3u, 0u);
    PK_CHECK_STR(cw_color(&f, picker), "#000000");   /* it has nothing of its own */
    pk_click(&f, lnv_vec2(590.0f, 490.0f));
    CW_CHECK_WELL("#33FF33", false, 3u, 1u);
    /* There and back again. */
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
    cw_do(&f, "s<>\n");
    CW_CHECK_WELL("#33FF33", false, 5u, 1u);
    /* Escape: the colour from before, and no commit. */
    cw_do(&f, "sdd");
    CW_CHECK_WELL("#29CC29", true, 7u, 1u);
    cw_do(&f, "\033");
    CW_CHECK_WELL("#33FF33", false, 8u, 1u);
    /* ... in the middle of a drag first to where that began. */
    cw_do(&f, "sdd");
    at = cw_at(&f, picker, LNV_WCLR_SATURATION_, 0.0f, 0.0f);
    pk_pointer(&f, LNV_EVENT_POINTER_DOWN, at.x, at.y);
    CW_CHECK_WELL("#FFFFFF", true, 11u, 1u);
    cw_do(&f, "\033");
    CW_CHECK_WELL("#29CC29", true, 12u, 1u);
    cw_do(&f, "\033");
    CW_CHECK_WELL("#33FF33", false, 13u, 1u);
    pk_pointer(&f, LNV_EVENT_POINTER_UP, at.x, at.y);
    CW_CHECK_WELL("#33FF33", false, 13u, 1u);

    /* Closed in the middle of a drag: that is over. */
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
    cw_do(&f, "s");
    pk_pointer(&f, LNV_EVENT_POINTER_DOWN, at.x, at.y);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_OPEN, false));
    CW_CHECK_WELL("#FFFFFF", false, 14u, 2u);
    pk_pointer(&f, LNV_EVENT_POINTER_UP, at.x, at.y);
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
    cw_do(&f, "s");
    pk_pointer(&f, LNV_EVENT_POINTER_MOVE, at.x + 100.0f, at.y + 100.0f);
    CW_CHECK_WELL("#FFFFFF", true, 14u, 2u);
    cw_do(&f, "\033");

    /* A hue that was chosen for a grey is there the next time. */
    LNV_CHECK_NEAR(pk_info(&f, picker, LNV_WCLR_HUE_).base.value, 120.0f, 0.0f);

    /* The swatches and the opacity are for the picker. */
    cw_set_swatches(&f, f.node, 3u);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_SHOW_ALPHA, true));
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
    cw_do(&f, "s++ll+E\n");
    CW_CHECK_WELL("#0000FF", true, 17u, 2u);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_SHOW_ALPHA, false));
    PK_CHECK_STR(cw_text(&f, picker), "#0000FF");
    cw_set_swatches(&f, f.node, 0u);
    LNV_CHECK_EQ_INT(cw_part(&f, picker), LNV_WCLR_SATURATION_);
    cw_do(&f, "\n");
    CW_CHECK_WELL("#0000FF", false, 17u, 3u);
    pk_close(&f);
}

/* Escape, with a text that is being typed (the rule of section 7.4). */
static void test_well_text(void)
{
    PkUi f;
    LnvNode picker;
    if (!cw_open(&f, LNV_WIDGET_COLOR_WELL, 0xFF0000u)) return;
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
    cw_do(&f, "sll++");
    picker = cw_popup_picker(&f, f.node);
    LNV_CHECK_EQ_INT(cw_part(&f, picker), CW_FIELD_);
    cw_type(&f, "#0f");
    cw_do(&f, "\033");   /* only the text */
    CW_CHECK_WELL("#FF3333", true, 2u, 0u);
    PK_CHECK_STR(cw_text(&f, picker), "#FF3333");
    LNV_CHECK_EQ_INT(cw_part(&f, picker), CW_FIELD_);
    cw_do(&f, "\033");   /* then everything */
    CW_CHECK_WELL("#FF0000", false, 3u, 0u);
    cw_do(&f, "s++\033");   /* nothing typed: at once */
    CW_CHECK_WELL("#FF0000", false, 3u, 0u);

    /* Return takes the text over, and closes when there is nothing to take over. */
    cw_do(&f, "s++");
    cw_type(&f, "#0f0");
    cw_do(&f, "\n");
    CW_CHECK_WELL("#00FF00", true, 4u, 0u);
    cw_do(&f, "\n");
    CW_CHECK_WELL("#00FF00", false, 4u, 1u);
    /* It counts too when the popup closes, but not if it is no colour. */
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
    cw_do(&f, "s++");
    cw_type(&f, "00f");
    pk_click(&f, lnv_vec2(590.0f, 490.0f));
    CW_CHECK_WELL("#0000FF", false, 5u, 2u);
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
    cw_do(&f, "s++");
    cw_type(&f, "0f0");
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_OPEN, false));
    CW_CHECK_WELL("#00FF00", false, 6u, 3u);
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
    cw_do(&f, "s++");
    cw_type(&f, "00");
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_OPEN, false));
    CW_CHECK_WELL("#00FF00", false, 6u, 3u);
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
    cw_do(&f, "s");
    PK_CHECK_STR(cw_text(&f, picker), "#00FF00");
    pk_close(&f);
}

/* What Escape does where several could want it: it is for the innermost popup, and for a text in it first. */
/* What a model puts in the place of a colour, or of `open`, is the program's: Escape leaves it alone. */
static void test_well_model_answers_at_once(void)
{
    PkUi f;
    PkAnswer color, open;
    LnvValue blue, yes = lnv_value_bool(true);
    if (!cw_open(&f, LNV_WIDGET_COLOR_WELL, 0xFF0000u)) return;
    memset(&blue, 0, sizeof(blue));
    blue.type = LNV_VALUE_COLOR;
    blue.u.color = cw_rgb(0x0000FFu);
    pk_bind_answer(&f, &color, LNV_PROP_COLOR);
    pk_bind_answer(&f, &open, LNV_PROP_OPEN);
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
    cw_do(&f, "s");
    color.answer = &blue;
    cw_do(&f, "l");
    CW_CHECK_WELL("#0000FF", true, 1u, 0u);
    PK_CHECK_STR(cw_text(&f, cw_popup_picker(&f, f.node)), "#0000FF");
    cw_do(&f, "\033");
    CW_CHECK_WELL("#0000FF", false, 1u, 0u);
    /* The user has finished something, whatever has become of it. */
    cw_do(&f, "s");
    color.answer = &blue;
    cw_do(&f, "l\n");
    CW_CHECK_WELL("#0000FF", false, 2u, 1u);

    cw_do(&f, "s");
    open.answer = &yes;
    cw_do(&f, "\033");
    CW_CHECK_WELL("#0000FF", true, 2u, 1u);
    cw_do(&f, "\033");
    CW_CHECK_WELL("#0000FF", false, 2u, 1u);
    pk_close(&f);
}

static char cw_order[8];

static void cw_note_order(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    const size_t len = strlen(cw_order);
    (void)ui;
    (void)user;
    if (len + 1u >= sizeof(cw_order)) return;
    cw_order[len] = ev->type == LNV_UI_EVENT_CHANGE ? 'c' : 'v';
    cw_order[len + 1u] = '\0';
}

static void cw_then_close(PkUi *f)
{
    LNV_CHECK_OK(lnv_node_set_bool(f->ui, f->node, LNV_PROP_OPEN, false));
}

static void cw_then_destroy(PkUi *f)
{
    lnv_node_destroy(f->ui, f->node);
}

/* A model that ends the choosing from inside the write: onValueCommitted still comes once, and after onChange. */
static void test_well_model_ends_the_choosing(void)
{
    int destroy;
    for (destroy = 0; destroy < 2; ++destroy) {
        PkUi f;
        PkAnswer color;
        if (!cw_open(&f, LNV_WIDGET_COLOR_WELL, 0xFF0000u)) return;
        pk_bind_answer(&f, &color, LNV_PROP_COLOR);
        LNV_CHECK_OK(lnv_node_on(f.ui, f.node, LNV_UI_EVENT_CHANGE, 0u, cw_note_order, NULL, NULL));
        LNV_CHECK_OK(lnv_node_on(f.ui, f.node, LNV_UI_EVENT_VALUE_COMMITTED, 0u, cw_note_order, NULL, NULL));
        cw_order[0] = '\0';
        LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
        cw_do(&f, "s");
        color.then = destroy != 0 ? cw_then_destroy : cw_then_close;
        cw_do(&f, "l");
        PK_CHECK_STR(cw_order, destroy != 0 ? "" : "cv");
        if (destroy == 0) {   /* nothing of it is left for the next change */
            CW_CHECK_WELL("#FF1A1A", false, 1u, 1u);
            LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
            cw_do(&f, "sl");
            PK_CHECK_STR(cw_order, "cvc");
            cw_do(&f, "\n");
            PK_CHECK_STR(cw_order, "cvcv");
        }
        pk_close(&f);
    }
}

/* `open = true` that is refused leaves nothing behind. */
static void test_well_open_refused(void)
{
    PkUi f;
    int64_t left;
    LnvResult r = LNV_ERR_OUT_OF_MEMORY;
    for (left = 0; r == LNV_ERR_OUT_OF_MEMORY; ++left) {
        if (!cw_open(&f, LNV_WIDGET_COLOR_WELL, 0xFF0000u)) return;
        LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
        lnv_tracking_allocator_fail_after(&f.tr, left);
        r = lnv_node_set_bool(f.ui, f.node, LNV_PROP_OPEN, true);
        lnv_tracking_allocator_fail_after(&f.tr, -1);
        CW_CHECK_WELL("#FF0000", r == LNV_OK, 0u, 0u);
        if (r != LNV_OK) cw_do(&f, "s");
        CW_CHECK_WELL("#FF0000", true, 0u, 0u);
        cw_do(&f, "\033");
        CW_CHECK_WELL("#FF0000", false, 0u, 0u);
        pk_close(&f);
    }
    LNV_CHECK_OK(r);
    LNV_CHECK(left > 5);
}

/* The program can get at the popup, and destroy it. */
static void test_well_popup_destroyed(void)
{
    PkUi f;
    if (!cw_open(&f, LNV_WIDGET_COLOR_WELL, 0xFF0000u)) return;
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
    cw_do(&f, "s");
    lnv_node_destroy(f.ui, LNV_VEC_AT(&f.ui->popups, LnvUiPopupEntry_, 0u)->content);
    pk_step(&f);
    CW_CHECK_WELL("#FF0000", false, 0u, 0u);
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
    cw_do(&f, "sl");
    CW_CHECK_WELL("#FF1A1A", true, 1u, 0u);
    pk_close(&f);
}

static void cw_then_open(PkUi *f)
{
    LNV_CHECK_OK(lnv_node_set_bool(f->ui, f->node, LNV_PROP_OPEN, true));
}

static void cw_then_close_and_open(PkUi *f)
{
    cw_then_close(f);
    cw_then_open(f);
}

static void cw_open_on_change(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    (void)user;
    LNV_CHECK_OK(lnv_node_set_bool(ui, ev->current, LNV_PROP_OPEN, true));
}

/* The program does not let the popup close: what the user has chosen is not lost for onValueCommitted, nor for Escape. */
static void test_well_opened_again(void)
{
    PkUi f;
    PkAnswer color, open;
    if (!cw_open(&f, LNV_WIDGET_COLOR_WELL, 0xFF0000u)) return;
    pk_bind_answer(&f, &color, LNV_PROP_COLOR);
    pk_bind_answer(&f, &open, LNV_PROP_OPEN);
    LNV_CHECK_OK(lnv_node_on(f.ui, f.node, LNV_UI_EVENT_CHANGE, 0u, cw_note_order, NULL, NULL));
    LNV_CHECK_OK(lnv_node_on(f.ui, f.node, LNV_UI_EVENT_VALUE_COMMITTED, 0u, cw_note_order, NULL, NULL));
    cw_order[0] = '\0';
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
    cw_do(&f, "sl");
    open.then = cw_then_open;
    cw_do(&f, "\n");
    CW_CHECK_WELL("#FF1A1A", true, 1u, 0u);
    cw_do(&f, "\n");
    CW_CHECK_WELL("#FF1A1A", false, 1u, 1u);

    cw_do(&f, "sl");
    open.then = cw_then_open;
    cw_do(&f, "\n");
    CW_CHECK_WELL("#FF3333", true, 2u, 1u);
    cw_do(&f, "\033");
    CW_CHECK_WELL("#FF1A1A", false, 3u, 1u);

    /* Closed and opened again from inside the write: that ends one choice, and begins another. */
    cw_order[0] = '\0';
    cw_do(&f, "s");
    color.then = cw_then_close_and_open;
    cw_do(&f, "l");
    PK_CHECK_STR(cw_order, "cv");
    CW_CHECK_WELL("#FF3333", true, 4u, 2u);
    cw_do(&f, "\n");
    CW_CHECK_WELL("#FF3333", false, 4u, 2u);

    /* The model closes it, and onChange opens it again: onValueCommitted is still to come then. */
    LNV_CHECK_OK(lnv_node_on(f.ui, f.node, LNV_UI_EVENT_CHANGE, 0u, cw_open_on_change, NULL, NULL));
    cw_order[0] = '\0';
    cw_do(&f, "s");
    color.then = cw_then_close;
    cw_do(&f, "l");
    PK_CHECK_STR(cw_order, "cv");
    CW_CHECK_WELL("#FF4D4D", true, 5u, 3u);
    pk_close(&f);
}

/* The input method is composing in the text of an open ColorWell: Escape is for that, and the popup stays. */
static void test_well_composing(void)
{
    PkUi f;
    LnvEvent ev;
    LnvNode picker;
    if (!cw_open(&f, LNV_WIDGET_COLOR_WELL, 0x336699u)) return;
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
    cw_do(&f, "s");
    picker = cw_popup_picker(&f, f.node);
    LNV_CHECK_OK(lnv_node_focus(f.ui, lnv_node_first_child(f.ui, picker), LNV_FOCUS_TAB));
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_EDITING;
    ev.u.editing.text = "ab";
    pk_push(&f, &ev);
    pk_step(&f);
    LNV_CHECK(lnv_uitf_is_composing_(f.ui, lnv_node_first_child(f.ui, picker)));
    PK_CHECK_STR(cw_text(&f, picker), "#336699");   /* nothing has been typed yet */
    cw_do(&f, "\033");
    CW_CHECK_WELL("#336699", true, 0u, 0u);
    ev.u.editing.text = "";
    pk_push(&f, &ev);
    pk_step(&f);
    cw_do(&f, "\033");
    CW_CHECK_WELL("#336699", false, 0u, 0u);
    pk_close(&f);
}

static void test_escape_text_first(void)
{
    PkUi f;
    LnvNode dialog = {0u}, well = {0u}, picker, inner, panel = {0u};
    LnvPopupDesc pd = lnv_popup_desc_default();
    uint32_t modal;
    for (modal = 0u; modal < 2u; ++modal) {
        if (!cw_open(&f, LNV_WIDGET_COLOR_PICKER, 0xFF0000u)) return;
        LNV_CHECK_OK(lnv_ui_register_widget_dialog(f.ui));
        LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_DIALOG, &dialog));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, dialog, LNV_PROP_MODAL, modal != 0u));
        LNV_CHECK_OK(lnv_node_append(f.ui, dialog, f.node));   /* it leaves the window */
        LNV_CHECK_OK(lnv_dialog_open(f.ui, dialog, lnv_ui_root(f.ui)));
        pk_step(&f);
        LNV_CHECK_OK(lnv_node_focus(f.ui, lnv_node_first_child(f.ui, f.node), LNV_FOCUS_TAB));
        cw_type(&f, "#0f");
        cw_do(&f, "\033");
        LNV_CHECK(lnv_dialog_is_open(f.ui, dialog));
        PK_CHECK_STR(cw_text(&f, f.node), "#FF0000");
        cw_do(&f, "\033");
        LNV_CHECK(!lnv_dialog_is_open(f.ui, dialog));
        LNV_CHECK_EQ_INT(f.inner, 0);
        lnv_node_destroy(f.ui, dialog);
        pk_close(&f);
    }

    /* A ColorWell next to a picker, both in a popup of the program. */
    if (!cw_open(&f, LNV_WIDGET_COLOR_WELL, 0xFF0000u)) return;
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &panel));
    {
        LnvNode column = {0u};
        LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &column));
        LNV_CHECK_OK(lnv_node_append(f.ui, panel, column));
        LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_COLOR_WELL, &well));
        LNV_CHECK_OK(lnv_node_append(f.ui, column, well));
        LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_COLOR_PICKER, &picker));
        LNV_CHECK_OK(lnv_node_append(f.ui, column, picker));
    }
    pd.content = panel;
    pd.anchor = f.node;
    pd.flags = LNV_POPUP_LIGHT_DISMISS;
    LNV_CHECK_OK(lnv_ui_open_popup(f.ui, &pd));
    pk_step(&f);
    LNV_CHECK_OK(lnv_node_focus(f.ui, well, LNV_FOCUS_TAB));
    cw_do(&f, "s++");
    inner = cw_popup_picker(&f, well);
    LNV_CHECK_EQ_INT(cw_part(&f, inner), CW_FIELD_);
    LNV_CHECK_EQ_INT(f.ui->popups.count, 2);
    cw_type(&f, "#0f");
    cw_do(&f, "\033");
    LNV_CHECK_EQ_INT(f.ui->popups.count, 2);
    PK_CHECK_STR(cw_text(&f, inner), "#000000");
    cw_do(&f, "\033");
    LNV_CHECK_EQ_INT(f.ui->popups.count, 1);
    /* A text in the outer one does not hold the inner one open: that has the focus. */
    LNV_CHECK_OK(lnv_node_set_string(f.ui, lnv_node_first_child(f.ui, picker), LNV_PROP_TEXT, "#12"));
    LNV_CHECK_OK(lnv_node_focus(f.ui, well, LNV_FOCUS_TAB));
    cw_do(&f, "s\033");
    LNV_CHECK_EQ_INT(f.ui->popups.count, 1);
    PK_CHECK_STR(cw_text(&f, picker), "#12");
    LNV_CHECK_OK(lnv_node_focus(f.ui, lnv_node_first_child(f.ui, picker), LNV_FOCUS_TAB));
    cw_do(&f, "\033");
    PK_CHECK_STR(cw_text(&f, picker), "#000000");
    LNV_CHECK_EQ_INT(f.ui->popups.count, 1);
    cw_do(&f, "\033");
    LNV_CHECK_EQ_INT(f.ui->popups.count, 0);
    lnv_node_destroy(f.ui, panel);
    pk_close(&f);
}

static void test_well_program(void)
{
    PkUi f;
    LnvNode picker;
    if (!cw_open(&f, LNV_WIDGET_COLOR_WELL, 0xFF0000u)) return;
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
    /* `open` from the program: no events, and the focus goes in. */
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_OPEN, true));
    pk_step(&f);
    CW_CHECK_WELL("#FF0000", true, 0u, 0u);
    picker = cw_popup_picker(&f, f.node);
    LNV_CHECK_EQ_INT(cw_part(&f, picker), LNV_WCLR_SATURATION_);
    /* The program writes while it is open: that is what Escape goes back to, and the picker shows it. */
    cw_do(&f, "ll");
    LNV_CHECK_OK(lnv_node_set_color(f.ui, f.node, LNV_PROP_COLOR, cw_rgb(0x0000FFu)));
    PK_CHECK_STR(cw_text(&f, picker), "#0000FF");
    cw_do(&f, "\033");
    CW_CHECK_WELL("#0000FF", false, 2u, 0u);
    cw_do(&f, "s");
    LNV_CHECK_OK(lnv_node_set_color(f.ui, f.node, LNV_PROP_COLOR, cw_rgb(0x00FF00u)));
    cw_do(&f, "ll");
    CW_CHECK_WELL("#33FF33", true, 4u, 0u);
    cw_do(&f, "\033");
    CW_CHECK_WELL("#00FF00", false, 5u, 0u);
    /* Only the program: nothing to commit. */
    cw_do(&f, "s");
    LNV_CHECK_OK(lnv_node_set_color(f.ui, f.node, LNV_PROP_COLOR, cw_rgb(0x0000FFu)));
    cw_do(&f, "\n");
    CW_CHECK_WELL("#0000FF", false, 5u, 0u);
    /* The program puts another one in the place of what the user has chosen: there is something to commit. */
    LNV_CHECK_OK(lnv_node_set_color(f.ui, f.node, LNV_PROP_COLOR, cw_rgb(0xC00000u)));
    LNV_CHECK_OK(lnv_node_on(f.ui, f.node, LNV_UI_EVENT_CHANGE, 0u, cw_on_change_round, NULL, NULL));
    cw_do(&f, "sdd");
    CW_CHECK_WELL("#400000", true, 7u, 0u);
    cw_do(&f, "\n");
    CW_CHECK_WELL("#400000", false, 7u, 1u);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_OPEN, true));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_OPEN, false));
    CW_CHECK_WELL("#400000", false, 7u, 1u);
    pk_close(&f);
}

static void test_well_semantics(void)
{
    PkUi f;
    LnvSemanticInfo si;
    if (!cw_open(&f, LNV_WIDGET_COLOR_WELL, 0x336699u)) return;
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_ACCESSIBLE_NAME, "Fill"));
    si = pk_info(&f, f.node, 0u);
    LNV_CHECK_EQ_INT(si.base.role, LNV_ROLE_BUTTON);
    PK_CHECK_STR(si.base.name, "Fill");
    PK_CHECK_STR(si.base.value_text, "#336699");
    LNV_CHECK((si.base.states & LNV_SEM_STATE_EXPANDED) == 0u && (si.base.actions & LNV_SEM_ACTION_EXPAND) != 0u && (si.base.actions & LNV_SEM_ACTION_CLICK) != 0u);
    LNV_CHECK_OK(cw_act(&f, f.node, 0u, LNV_SEM_ACTION_EXPAND, NULL));
    CW_CHECK_WELL("#336699", true, 0u, 0u);
    LNV_CHECK((pk_info(&f, f.node, 0u).base.states & LNV_SEM_STATE_EXPANDED) != 0u);
    LNV_CHECK_OK(cw_act(&f, f.node, 0u, LNV_SEM_ACTION_COLLAPSE, NULL));
    CW_CHECK_WELL("#336699", false, 0u, 0u);
    LNV_CHECK_OK(cw_act(&f, f.node, 0u, LNV_SEM_ACTION_CLICK, NULL));
    CW_CHECK_WELL("#336699", true, 0u, 0u);
    LNV_CHECK_OK(lnv_node_set_color(f.ui, f.node, LNV_PROP_COLOR, lnv_color8(1u, 2u, 3u, 4u)));
    PK_CHECK_STR(pk_info(&f, f.node, 0u).base.value_text, "#01020304");
    pk_close(&f);
}

/* ==== Memory and lifetime ==================================================================== */

/* Run `code` with one allocation more every time until it succeeds; `done` has to be set by it. */
#define CW_WITHOUT_MEMORY(most, ...)                              \
    do {                                                          \
        for (n = 0, done = false; n < (most) && !done; ++n) {     \
            lnv_tracking_allocator_fail_after(&f.tr, n);          \
            __VA_ARGS__                                           \
        }                                                         \
        LNV_CHECK(done && n > 1);                                 \
    } while (0)

static void test_color_out_of_memory(void)
{
    static const LnvWidgetClassId widgets[] = {LNV_WIDGET_COLOR_PICKER, LNV_WIDGET_COLOR_WELL};
    PkUi f;
    LnvNode made = {0u}, picker;
    LnvColor8 colors[3];
    uint32_t ids[80], i;
    int64_t n;
    bool done;
    LnvResult r;
    colors[0] = colors[1] = colors[2] = cw_rgb(0x123456u);
    if (!cw_open(&f, LNV_WIDGET_COLOR_PICKER, 0xFF0000u)) return;
    CW_WITHOUT_MEMORY(300, {
        r = lnv_node_create(f.ui, LNV_WIDGET_COLOR_PICKER, &made);
        lnv_tracking_allocator_fail_after(&f.tr, -1);
        done = r == LNV_OK;
        LNV_CHECK(done || (r == LNV_ERR_OUT_OF_MEMORY && made.id == 0u));
    });
    lnv_node_destroy(f.ui, made);
    /* The program: an error, and everything as before. */
    CW_WITHOUT_MEMORY(300, {
        r = lnv_node_set_color(f.ui, f.node, LNV_PROP_COLOR, cw_rgb(0x00FF01u));
        lnv_tracking_allocator_fail_after(&f.tr, -1);
        done = r == LNV_OK;
        LNV_CHECK(done || r == LNV_ERR_OUT_OF_MEMORY);
        PK_CHECK_STR(cw_color(&f, f.node), done ? "#00FF01" : "#FF0000");
        PK_CHECK_STR(cw_text(&f, f.node), done ? "#00FF01" : "#FF0000");
        LNV_CHECK_NEAR(pk_info(&f, f.node, LNV_WCLR_HUE_).base.value, done ? 120.0f : 0.0f, 0.0f);
    });
    CW_WITHOUT_MEMORY(300, {
        r = lnv_node_set_bool(f.ui, f.node, LNV_PROP_SHOW_ALPHA, true);
        lnv_tracking_allocator_fail_after(&f.tr, -1);
        done = r == LNV_OK;
        LNV_CHECK(done || r == LNV_ERR_OUT_OF_MEMORY);
        PK_CHECK_STR(cw_text(&f, f.node), done ? "#00FF01FF" : "#00FF01");
        LNV_CHECK_EQ_INT(cw_children(&f, f.node, ids), done ? 4 : 3);
    });
    for (i = 0u; i < 2u; ++i) {
        LnvNode node = f.node;
        if (i == 1u) LNV_CHECK_OK(lnv_node_create(f.ui, widgets[i], &node));
        LNV_CHECK_OK(lnv_color_picker_set_swatches(f.ui, node, colors, 1u));
        lnv_tracking_allocator_fail_after(&f.tr, 0);
        LNV_CHECK_EQ_INT(lnv_color_picker_set_swatches(f.ui, node, colors, 3u), LNV_ERR_OUT_OF_MEMORY);
        lnv_tracking_allocator_fail_after(&f.tr, -1);
        if (i == 0u) LNV_CHECK_EQ_INT(cw_children(&f, node, ids), 5);
        else lnv_node_destroy(f.ui, node);
    }
    pk_close(&f);

    /* The user drags to a colour that cannot be written, because the property has never been set: as if not dragged. */
    if (!cw_open(&f, LNV_WIDGET_COLOR_PICKER, 0x000000u)) return;
    made = cw_add(&f, lnv_node_parent(f.ui, f.node), LNV_WIDGET_COLOR_PICKER, 300.0f, 30.0f);
    f.node = made;
    pk_step(&f);
    CW_WITHOUT_MEMORY(300, {
        LnvValue v;
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_FLOAT;
        v.u.f = 100.0f;
        (void)lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_virtual(made, LNV_WCLR_BRIGHTNESS_), LNV_SEM_ACTION_SET_VALUE, &v);
        lnv_tracking_allocator_fail_after(&f.tr, -1);
        done = strcmp(cw_color(&f, made), "#FFFFFF") == 0;
        PK_CHECK_STR(cw_text(&f, made), done ? "#FFFFFF" : "#000000");
        LNV_CHECK_NEAR(pk_info(&f, made, LNV_WCLR_BRIGHTNESS_).base.value, done ? 100.0f : 0.0f, 0.0f);
        CW_CHECK_COUNTS(done ? 1u : 0u, done ? 1u : 0u);
    });
    pk_close(&f);

    /* Opening the well. */
    if (!cw_open(&f, LNV_WIDGET_COLOR_WELL, 0xFF0000u)) return;
    CW_WITHOUT_MEMORY(2000, {
        r = lnv_node_set_bool(f.ui, f.node, LNV_PROP_OPEN, true);
        lnv_tracking_allocator_fail_after(&f.tr, -1);
        done = r == LNV_OK;
        LNV_CHECK(done || r == LNV_ERR_OUT_OF_MEMORY);
        CW_CHECK_WELL("#FF0000", done, 0u, 0u);
    });
    pk_step(&f);
    picker = cw_popup_picker(&f, f.node);
    CW_WITHOUT_MEMORY(300, {
        r = lnv_node_set_color(f.ui, f.node, LNV_PROP_COLOR, cw_rgb(0x00FE01u));
        lnv_tracking_allocator_fail_after(&f.tr, -1);
        done = r == LNV_OK;
        PK_CHECK_STR(cw_color(&f, f.node), done ? "#00FE01" : "#FF0000");
        PK_CHECK_STR(cw_text(&f, picker), done ? "#00FE01" : "#FF0000");
    });
    CW_WITHOUT_MEMORY(300, {
        (void)lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_virtual(picker, LNV_WCLR_SATURATION_), LNV_SEM_ACTION_DECREMENT, NULL);
        lnv_tracking_allocator_fail_after(&f.tr, -1);
        done = strcmp(cw_color(&f, f.node), "#03FE04") == 0;
        PK_CHECK_STR(cw_color(&f, f.node), done ? "#03FE04" : "#00FE01");
        PK_CHECK_STR(cw_text(&f, picker), cw_color(&f, f.node));
        CW_CHECK_COUNTS(done ? 1u : 0u, 0u);
    });
    cw_do(&f, "\033");
    CW_CHECK_WELL("#00FE01", false, 2u, 0u);
    pk_close(&f);
}

static void cw_destroy_it(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    const LnvNode node = *(const LnvNode *)user;
    (void)ev;
    lnv_node_destroy(ui, node);
}

/* A handler destroys the control, in every place where one can run. */
static void test_color_destroyed_in_a_handler(void)
{
    static const struct { LnvWidgetClassId widget; LnvUiEventType type; const char *script, *typed, *then; } cases[] = {
        {LNV_WIDGET_COLOR_PICKER, LNV_UI_EVENT_CHANGE, "<", NULL, ""},
        {LNV_WIDGET_COLOR_PICKER, LNV_UI_EVENT_VALUE_COMMITTED, "<", NULL, ""},
        {LNV_WIDGET_COLOR_PICKER, LNV_UI_EVENT_CHANGE, "++>\n", NULL, ""},
        {LNV_WIDGET_COLOR_PICKER, LNV_UI_EVENT_CHANGE, "+++", "#0f0", "\n"},
        {LNV_WIDGET_COLOR_PICKER, LNV_UI_EVENT_VALUE_COMMITTED, "+++", "#0f0", "\n"},
        {LNV_WIDGET_COLOR_PICKER, LNV_UI_EVENT_CHANGE, "+++", "#0f0", "-"},
        {LNV_WIDGET_COLOR_PICKER, LNV_UI_EVENT_FOCUS_LOST, "+++", NULL, ""},
        {LNV_WIDGET_COLOR_WELL, LNV_UI_EVENT_CHANGE, "s<", NULL, ""},
        {LNV_WIDGET_COLOR_WELL, LNV_UI_EVENT_CHANGE, "s++>\n", NULL, ""},
        {LNV_WIDGET_COLOR_WELL, LNV_UI_EVENT_CHANGE, "s+++", "#0f0", "\n"},
        {LNV_WIDGET_COLOR_WELL, LNV_UI_EVENT_CHANGE, "s+++", "#0f0", "+"},
        {LNV_WIDGET_COLOR_WELL, LNV_UI_EVENT_VALUE_COMMITTED, "s<\n", NULL, ""},
        {LNV_WIDGET_COLOR_WELL, LNV_UI_EVENT_VALUE_COMMITTED, "s+++", "#0f0", "+"},
        {LNV_WIDGET_COLOR_WELL, LNV_UI_EVENT_FOCUS_LOST, "s", NULL, ""},
    };
    PkUi f;
    LnvVec2 at;
    size_t i;
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        if (!cw_open(&f, cases[i].widget, 0xFF0000u)) return;
        cw_set_swatches(&f, f.node, 12u);
        LNV_CHECK_OK(lnv_node_on(f.ui, f.node, cases[i].type, 0u, cw_destroy_it, &f.node, NULL));
        LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
        cw_do(&f, cases[i].script);
        if (cases[i].typed != NULL) cw_type(&f, cases[i].typed);
        cw_do(&f, cases[i].then);
        if (lnv_ui_get_node_(f.ui, f.node) != NULL || cw_is_open(&f)) lnv_test_failf(__FILE__, __LINE__, "case %u", (unsigned)i);
        pk_close(&f);
    }
    /* With Escape, in a drag and in the popup. */
    if (!cw_open(&f, LNV_WIDGET_COLOR_PICKER, 0xFF0000u)) return;
    at = cw_at(&f, f.node, LNV_WCLR_SATURATION_, 0.0f, 0.0f);
    pk_pointer(&f, LNV_EVENT_POINTER_DOWN, at.x, at.y);
    LNV_CHECK_OK(lnv_node_on(f.ui, f.node, LNV_UI_EVENT_CHANGE, 0u, cw_destroy_it, &f.node, NULL));
    cw_do(&f, "\033");
    LNV_CHECK(lnv_ui_get_node_(f.ui, f.node) == NULL);
    pk_pointer(&f, LNV_EVENT_POINTER_UP, at.x, at.y);
    pk_close(&f);
    if (!cw_open(&f, LNV_WIDGET_COLOR_WELL, 0xFF0000u)) return;
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
    cw_do(&f, "s<");
    LNV_CHECK_OK(lnv_node_on(f.ui, f.node, LNV_UI_EVENT_CHANGE, 0u, cw_destroy_it, &f.node, NULL));
    cw_do(&f, "\033");
    LNV_CHECK(lnv_ui_get_node_(f.ui, f.node) == NULL && !cw_is_open(&f));
    pk_close(&f);
    /* While its popup is open, by the program. */
    if (!cw_open(&f, LNV_WIDGET_COLOR_WELL, 0xFF0000u)) return;
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_OPEN, true));
    lnv_node_destroy(f.ui, f.node);
    pk_step(&f);
    LNV_CHECK(!cw_is_open(&f));
    CW_CHECK_COUNTS(0u, 0u);
    pk_close(&f);
}

static uint32_t cw_model_writes;
static void cw_count_write(PkUi *f)
{
    (void)f;
    ++cw_model_writes;
}

/* To destroy a control is not to leave it: no event, and nothing for the model (RFC-0041 section 10.1). */
static void test_color_destroyed_while_typing(void)
{
    uint32_t i;
    for (i = 0u; i < 12u; ++i) {   /* it, or what it is in; the text counts, does not count, or is another way to write the colour */
        static const char *const typed[] = {"#00FF00", "#12", "f00"};
        PkUi f;
        PkAnswer model;
        LnvNode area = {0u}, field;
        if (!cw_open_ex(&f, LNV_WIDGET_COLOR_PICKER, 0xFF0000u, false, false, &area)) return;
        if (i >= 6u) {
            pk_bind_answer(&f, &model, LNV_PROP_COLOR);
            model.then = cw_count_write;
        }
        cw_model_writes = 0u;
        field = lnv_node_first_child(f.ui, f.node);
        LNV_CHECK_OK(lnv_node_focus(f.ui, field, LNV_FOCUS_TAB));
        cw_type(&f, typed[i % 3u]);
        pk_listen_there(&f);
        lnv_node_destroy(f.ui, i % 6u < 3u ? f.node : area);
        CW_CHECK_COUNTS(0u, 0u);
        LNV_CHECK_EQ_INT(cw_model_writes, 0u);
        pk_step(&f);
        CW_CHECK_COUNTS(0u, 0u);
        LNV_CHECK(lnv_ui_get_node_(f.ui, f.node) == NULL && lnv_ui_get_node_(f.ui, field) == NULL && f.ui->focused_node.id != field.id);
        pk_close(&f);
    }
}

/* The number sign stays in front: from right to left it would go behind letters, and "#ABCDEF" would read "ABCDEF#". */
static void test_color_text_rtl(void)
{
    PkUi f;
    LnvNode field;
    if (!cw_open_ex(&f, LNV_WIDGET_COLOR_PICKER, 0xABCDEFFFu, true, false, NULL)) return;
    pk_step(&f);
    field = lnv_node_first_child(f.ui, f.node);
    LNV_CHECK_EQ_INT(lnv_ui_get_node_(f.ui, f.node)->layout_cache.direction, LNV_TEXT_DIRECTION_RTL);
    LNV_CHECK_EQ_INT(lnv_ui_get_node_(f.ui, field)->layout_cache.direction, LNV_TEXT_DIRECTION_LTR);
    pk_close(&f);
}

static void cw_count_log_errors_(void *user, const LnvLogRecord *rec)
{
    if (rec != NULL && rec->level >= LNV_LOG_ERROR) (*(uint32_t *)user)++;
}

typedef struct CwPinchSpy_ {
    uint32_t count;
    LnvGesturePhase last_phase;
    float last_total;
} CwPinchSpy_;

static void cw_on_pinch_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    CwPinchSpy_ *spy = (CwPinchSpy_ *)user;
    const LnvPinchEventArgs *pa = (const LnvPinchEventArgs *)ev->args;
    LNV_UNUSED(ui);
    if (pa == NULL) return;
    spy->count++;
    spy->last_phase = pa->phase;
    spy->last_total = pa->total_scale;
}

static void cw_touch_(PkUi *f, LnvEventType type, uint64_t pid, float x, float y)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.u.pointer.pointer_id = pid;
    ev.u.pointer.pointer_type = LNV_POINTER_TOUCH;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    ev.u.pointer.button = type == LNV_EVENT_POINTER_MOVE ? LNV_BUTTON_NONE : LNV_BUTTON_LEFT;
    pk_push(f, &ev);
    pk_step(f);
}

/* Two fingers on ColorPicker inside a pinchable container still start and finish a pinch gesture (KI-1201). */
static void test_color_second_finger_pinch(void)
{
    PkUi f;
    LnvNode area = {0u};
    CwPinchSpy_ spy;
    LnvVec2 p1, p2;
    int i;
    memset(&spy, 0, sizeof(spy));
    if (!cw_open_ex(&f, LNV_WIDGET_COLOR_PICKER, 0x804040u, false, false, &area)) return;
    LNV_CHECK_OK(lnv_node_on(f.ui, area, LNV_UI_EVENT_PINCH, 0u, cw_on_pinch_, &spy, NULL));
    p1 = cw_at(&f, f.node, LNV_WCLR_SATURATION_, 0.25f, 0.5f);
    p2 = cw_at(&f, f.node, LNV_WCLR_SATURATION_, 0.65f, 0.5f);
    cw_touch_(&f, LNV_EVENT_POINTER_DOWN, 1u, p1.x, p1.y);
    cw_touch_(&f, LNV_EVENT_POINTER_DOWN, 2u, p2.x, p2.y);
    for (i = 1; i <= 5; ++i) {
        cw_touch_(&f, LNV_EVENT_POINTER_MOVE, 2u, p2.x + 8.0f * (float)i, p2.y);
    }
    cw_touch_(&f, LNV_EVENT_POINTER_UP, 1u, p1.x, p1.y);
    cw_touch_(&f, LNV_EVENT_POINTER_UP, 2u, p2.x + 40.0f, p2.y);
    LNV_CHECK(spy.count >= 4u);
    LNV_CHECK_EQ_INT(spy.last_phase, LNV_GESTURE_END);
    LNV_CHECK(spy.last_total > 1.1f);
    pk_close(&f);
}

/* Registering ColorWell before LNV_WIDGETS_BASIC does not log ALREADY_EXISTS errors (KI-2124). */
static void test_color_register_before_basic(void)
{
    LnvLogSink sink = lnv_log_sink_init();
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode n_well = {0u}, n_panel = {0u}, n_field = {0u};
    uint32_t errors = 0u;
    sink.write = cw_count_log_errors_;
    sink.user = &errors;
    sink.min_level = LNV_LOG_ERROR;
    cd.log = &sink;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_register_widget_color_well(ui));
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_BASIC));
    LNV_CHECK_EQ_INT(errors, 0u);
    LNV_CHECK_EQ_INT(lnv_context_last_error(ctx)[0], '\0');
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_COLOR_WELL, &n_well));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, &n_panel));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &n_field));
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO));
    LNV_CHECK_EQ_INT(errors, 0u);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

typedef struct CwExpSpy_ {
    uint32_t expanded_added;
    bool last_expanded;
} CwExpSpy_;

static void cw_watch_expanded_(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    CwExpSpy_ *s = (CwExpSpy_ *)user;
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

/* KI-1299: model denying open=true must not notify EXPANDED or try to focus closed popup. */
static void test_well_open_denied_by_model(void)
{
    PkUi f;
    PkAnswer open;
    CwExpSpy_ spy;
    LnvValue no = lnv_value_bool(false);
    memset(&spy, 0, sizeof(spy));
    if (!cw_open(&f, LNV_WIDGET_COLOR_WELL, 0xFF0000u)) return;
    pk_bind_answer(&f, &open, LNV_PROP_OPEN);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_ENABLED, false));
    pk_step(&f);
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(f.ui, cw_watch_expanded_, &spy));
    lnv_context_clear_error(f.ctx);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_ENABLED, true));
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
    open.answer = &no;
    cw_do(&f, "s");
    CW_CHECK_WELL("#FF0000", false, 0u, 0u);
    LNV_CHECK_EQ_INT(f.ui->popups.count, 0u);
    LNV_CHECK_EQ_U64(f.ui->focused_node.id, f.node.id);
    LNV_CHECK_EQ_INT(spy.expanded_added, 0u);
    LNV_CHECK(!spy.last_expanded);
    LNV_CHECK_EQ_INT(lnv_context_last_error(f.ctx)[0], '\0');

    LNV_CHECK_OK(lnv_ui_set_semantic_observer(f.ui, NULL, NULL));
    pk_close(&f);
}

LNV_TEST_SUITE(ui_widgets_color) = {
    {"ui.widgets.color.text_rtl", test_color_text_rtl},
    {"ui.widgets.color.register_before_basic", test_color_register_before_basic},
    {"ui.widgets.color.second_finger_pinch", test_color_second_finger_pinch},
    {"ui.widgets.color.convert", test_color_convert},
    {"ui.widgets.color.keys", test_color_keys},
    {"ui.widgets.color.tab_order", test_color_tab_order},
    {"ui.widgets.color.drag", test_color_drag},
    {"ui.widgets.color.drag_escape", test_color_drag_escape},
    {"ui.widgets.color.other_finger", test_color_other_finger},
    {"ui.widgets.color.swatches", test_color_swatches},
    {"ui.widgets.color.program", test_color_program},
    {"ui.widgets.color.rounded_by_the_program", test_color_rounded_by_the_program},
    {"ui.widgets.color.text", test_color_text},
    {"ui.widgets.color.destroyed_while_typing", test_color_destroyed_while_typing},
    {"ui.widgets.color.size", test_color_size},
    {"ui.widgets.color.semantics", test_color_semantics},
    {"ui.widgets.color.plane", test_color_plane},
    {"ui.widgets.color.well_open", test_well_open},
    {"ui.widgets.color.well_commit", test_well_commit},
    {"ui.widgets.color.well_text", test_well_text},
    {"ui.widgets.color.well_model_answers_at_once", test_well_model_answers_at_once},
    {"ui.widgets.color.well_model_ends_the_choosing", test_well_model_ends_the_choosing},
    {"ui.widgets.color.well_open_refused", test_well_open_refused},
    {"ui.widgets.color.well_popup_destroyed", test_well_popup_destroyed},
    {"ui.widgets.color.well_opened_again", test_well_opened_again},
    {"ui.widgets.color.well_composing", test_well_composing},
    {"ui.widgets.color.escape_text_first", test_escape_text_first},
    {"ui.widgets.color.well_program", test_well_program},
    {"ui.widgets.color.well_semantics", test_well_semantics},
    {"ui.widgets.color.out_of_memory", test_color_out_of_memory},
    {"ui.widgets.color.destroyed_in_a_handler", test_color_destroyed_in_a_handler},
    {"ui.widgets.color.well_open_denied_by_model", test_well_open_denied_by_model},
};
LNV_TEST_SUITE_COUNT(ui_widgets_color);
