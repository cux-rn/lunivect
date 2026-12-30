/* Made by svgc. Do not edit: change the .svg files. */
#ifndef SVGC_GALLERY_PICTURES_H
#define SVGC_GALLERY_PICTURES_H

#include "lunivect/drawing.h"

LNV_EXTERN_C_BEGIN

/* Each makes a new drawing, with one reference: give it back with lnv_drawing_release. What is never called is not in the
 * program, neither the function nor the picture. */
LnvResult gal_picture_landscape(LnvContext *ctx, LnvDrawing **out_drawing);   /* landscape.svg, 320 x 200 */

/* All of them: X("name of the file", function) for each */
#define GAL_PICTURE_LIST(X) \
    X("landscape", gal_picture_landscape)

LNV_EXTERN_C_END

#endif
