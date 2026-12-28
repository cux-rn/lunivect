/*
 * Lunivect App - internal: the material of a window and the theme (RFC-0054 section 4).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_SRC_APP_WINDOW_MATERIAL_H
#define LUNIVECT_SRC_APP_WINDOW_MATERIAL_H

#include "lunivect/app.h"

LNV_EXTERN_C_BEGIN

typedef struct LnvAppMaterial_ {
    LnvWindowMaterial want;     /* what the application has asked for */
    LnvWindowMaterial now;      /* what the window has */
    bool dark;                  /* only with a material */
    bool can;                   /* the window and its swapchain are transparent */
} LnvAppMaterial_;

/* Whether a window that asks for `material` can have it on this platform and this device. */
bool lnv_app_material_can_(const LnvPlatform *platform, const LnvGpuDevice *device, LnvWindowMaterial material);

/*
 * Give the window what goes with `theme`, before a frame is drawn: nothing under a high-contrast theme, and light or dark like the
 * window background of the theme. `ui` may be NULL: then the application draws everything, and `theme` too may be NULL: `dark` is
 * for that. When the system refuses, the window goes on without a material and is not asked for it again.
 */
void lnv_app_material_sync_(LnvAppMaterial_ *m, LnvPlatform *platform, LnvPlatformWindow *window, LnvUi *ui, const LnvTheme *theme,
                            bool dark);

LNV_EXTERN_C_END

#endif /* LUNIVECT_SRC_APP_WINDOW_MATERIAL_H */
