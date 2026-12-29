/*
 * Lunivect tests - what the tests of Ext::Svg share: a file, the commands that it becomes and what is left out.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_TEST_SVG_TEST_H
#define LUNIVECT_TEST_SVG_TEST_H

#include "lnv_test.h"
#include "lnvd_text.h"

#include "lunivect/ext/svg.h"

typedef struct SvgRow {
    const char *body;                  /* what is in an <svg> of 200 x 100 */
    const char *text;                  /* its commands, as lnvd_text writes them, without the clip to the edge of the picture */
    uint32_t left;                     /* LNV_SVG_LEFT_* */
} SvgRow;

/* `file` becomes `text`, and `left` is left out. `size`: the first line of `text` is the size. */
void svg_file(const char *file, bool size, const char *text, uint32_t left);
void svg_rows(const SvgRow *rows, size_t count);

/* `file` is refused; `about` is in the message. Line 0: no place. */
void svg_error(const char *file, LnvSvgFlags flags, LnvResult want, uint32_t line, uint32_t column, const char *about);

#endif /* LUNIVECT_TEST_SVG_TEST_H */
