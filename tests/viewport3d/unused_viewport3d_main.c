/*
 * A program with all built-in widgets that has no 3D in it. ext.viewport3d.unused looks into its link map: the control, Scene3D
 * and Render3D must not be there. With LNV_TEST_USE_ALL_PARTS it shows a scene, which proves that the check can see
 * them. With LNV_TEST_USE_SCENE it draws a scene without a user interface: then the control and the UI must not be there
 * (ext.viewport3d.unused_control). Nobody runs these programs.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core.h"
#include "lunivect/ext/viewport3d.h"
#include "lunivect/render3d.h"
#include "lunivect/scene3d.h"
#include "lunivect/ui.h"
#include "lunivect/ui_widgets.h"

int main(int argc, char **argv)
{
    int r = lnv_version() == 0u;
    LNV_UNUSED(argc);
    LNV_UNUSED(argv);
#if defined(LNV_TEST_USE_ALL_PARTS) || defined(LNV_TEST_USE_SCENE)
    {
        LnvRender3D *r3d = NULL;
        LnvScene3D *scene = NULL;
        r += (int)lnv_r3d_create(NULL, NULL, &r3d);
        r += (int)lnv_s3d_create(r3d, NULL, &scene);
        r += (int)lnv_s3d_submit(scene, NULL);
        lnv_s3d_destroy(scene);
        lnv_r3d_destroy(r3d);
    }
#endif
#if !defined(LNV_TEST_USE_SCENE)
    r += (int)(lnv_ui_register_builtin_widgets)(NULL, LNV_WIDGETS_LAYOUT);   /* the function: it has all groups */
    r += (int)lnv_ui_draw(NULL, NULL);
#endif
#if defined(LNV_TEST_USE_ALL_PARTS)
    r += (int)lnv_ui_register_widget_viewport3d(NULL);
#endif
    return r;
}
