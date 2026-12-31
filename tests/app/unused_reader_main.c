/*
 * A program with a window and widgets, for a desktop where the screen readers have a bridge of their own (Windows) or none yet (Linux).
 * app.unused_reader looks into its link map: what iOS, macOS and Android share for theirs must not be there (RFC-0059 section 2). With
 * LNV_TEST_USE_ALL_PARTS it is there, which proves that the check can see it. Nobody runs these programs.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/app.h"
#include "lunivect/core.h"
#include "lunivect/ui.h"
#include "lunivect/ui_widgets.h"
#if defined(LNV_TEST_USE_ALL_PARTS)
#  include "a11y_tree.h"
#endif

int main(int argc, char **argv)
{
    int r = lnv_version() == 0u;
    LnvApp *app = NULL;
    LNV_UNUSED(argc);
    LNV_UNUSED(argv);
    r += (int)lnv_app_create(NULL, NULL, &app);
    r += (int)lnv_ui_register_builtin_widgets(NULL, LNV_WIDGETS_LAYOUT);
    r += (int)lnv_app_run(app);
    lnv_app_destroy(app);
#if defined(LNV_TEST_USE_ALL_PARTS)
    {
        LnvA11yTree_ tree;
        LnvA11yNews_ news;
        uint32_t n = 0u;
        lnv_a11y_tree_init_(&tree, NULL, lnv_default_allocator(), NULL, NULL);
        r += lnv_a11y_stops_(&tree, &n) != NULL;
        r += (int)lnv_a11y_news_(&tree, 0, &news);
        lnv_a11y_reached_(&tree, 0u);
        lnv_a11y_tree_destroy_(&tree);
    }
#endif
    return r;
}
