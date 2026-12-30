/* Made by svgc. Do not edit: change the .svg files. */
#ifndef SVGC_GALLERY_ICONS_H
#define SVGC_GALLERY_ICONS_H

#include "lunivect/drawing.h"

LNV_EXTERN_C_BEGIN

/* Each makes a new drawing, with one reference: give it back with lnv_drawing_release. What is never called is not in the
 * program, neither the function nor the picture. */
LnvResult gal_icon_arrow_left(LnvContext *ctx, LnvDrawing **out_drawing);   /* arrow-left.svg, 24 x 24 */
LnvResult gal_icon_bell(LnvContext *ctx, LnvDrawing **out_drawing);   /* bell.svg, 24 x 24 */
LnvResult gal_icon_cloud_down(LnvContext *ctx, LnvDrawing **out_drawing);   /* cloud-down.svg, 24 x 24 */
LnvResult gal_icon_heart(LnvContext *ctx, LnvDrawing **out_drawing);   /* heart.svg, 24 x 24 */
LnvResult gal_icon_home(LnvContext *ctx, LnvDrawing **out_drawing);   /* home.svg, 24 x 24 */
LnvResult gal_icon_mail(LnvContext *ctx, LnvDrawing **out_drawing);   /* mail.svg, 24 x 24 */
LnvResult gal_icon_search(LnvContext *ctx, LnvDrawing **out_drawing);   /* search.svg, 24 x 24 */
LnvResult gal_icon_sliders(LnvContext *ctx, LnvDrawing **out_drawing);   /* sliders.svg, 24 x 24 */
LnvResult gal_icon_star(LnvContext *ctx, LnvDrawing **out_drawing);   /* star.svg, 24 x 24 */
LnvResult gal_icon_trash(LnvContext *ctx, LnvDrawing **out_drawing);   /* trash.svg, 24 x 24 */

/* All of them: X("name of the file", function) for each */
#define GAL_ICON_LIST(X) \
    X("arrow-left", gal_icon_arrow_left) \
    X("bell", gal_icon_bell) \
    X("cloud-down", gal_icon_cloud_down) \
    X("heart", gal_icon_heart) \
    X("home", gal_icon_home) \
    X("mail", gal_icon_mail) \
    X("search", gal_icon_search) \
    X("sliders", gal_icon_sliders) \
    X("star", gal_icon_star) \
    X("trash", gal_icon_trash)

LNV_EXTERN_C_END

#endif
