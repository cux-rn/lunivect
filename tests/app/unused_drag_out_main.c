/*
 * A Linux program with a window and widgets that never starts an outgoing drag, paired with one
 * that calls lnv_platform_start_drag. app.unused_drag_out_linux inspects their link maps so
 * X11/Wayland outgoing drag code stays out of programs like hello-ui (KI-2408). Nobody runs these.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/app.h"
#include "lunivect/core.h"
#include "lunivect/platform.h"
#include "lunivect/ui.h"
#include "lunivect/ui_widgets.h"

int main(int argc, char **argv)
{
    int r = lnv_version() == 0u;
    LnvApp *app = NULL;
    LNV_UNUSED(argc);
    LNV_UNUSED(argv);
    r += (int)lnv_app_create(NULL, NULL, &app);
    r += (int)lnv_ui_register_builtin_widgets(NULL, LNV_WIDGETS_LAYOUT);
    r += (int)lnv_app_run(app);
#if defined(LNV_TEST_USE_ALL_PARTS)
    r += (int)lnv_platform_start_drag(NULL, NULL, NULL, NULL);
#endif
    lnv_app_destroy(app);
    return r;
}
