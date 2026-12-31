/*
 * A program that registers only the layout containers (ui.unused_widgets), and one with the basic widgets as well
 * (LNV_TEST_WITH_BASIC, ui.unused_widgets_basic). The checks look into their link maps: no widget of the other groups may be in
 * there. With LNV_TEST_USE_ALL_PARTS all groups are registered, which proves that the check can see them. Nobody runs these programs.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core.h"
#include "lunivect/ui.h"

int main(int argc, char **argv)
{
    int r = lnv_version() == 0u;
    LnvUi *ui = NULL;
    LnvNode node = {0u};
    LNV_UNUSED(argc);
    LNV_UNUSED(argv);
    r += (int)lnv_ui_create(NULL, NULL, &ui);
    r += (int)lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT);
#if defined(LNV_TEST_WITH_BASIC)
    r += (int)lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC); /* a second call with other groups */
#endif
#if defined(LNV_TEST_USE_ALL_PARTS)
    r += (int)lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO);
#endif
    r += (int)lnv_node_create(ui, LNV_WIDGET_COLUMN, &node);
    r += (int)lnv_node_append(ui, lnv_ui_root(ui), node);
    r += (int)lnv_ui_begin_frame(ui, NULL);
    r += (int)lnv_ui_update(ui);
    r += (int)lnv_ui_draw(ui, NULL);
    lnv_ui_destroy(ui);
    return r;
}
