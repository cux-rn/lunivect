# What reads SVG files (RFC-0056): Core is enough for these. The module adds svg_load.c, which makes a drawing of the data and
# needs Render2D; the tool svgc is built from these alone, whether or not the module is.
# SPDX-License-Identifier: MIT

set(LNV_SVG_READER_SOURCES
    svg.c
    svg_css.c
    svg_doc.c
    svg_draw.c
    svg_group.c
    svg_paint.c
    svg_tidy.c
    svg_value.c
    svg_write.c
    svg_xml.c)
list(TRANSFORM LNV_SVG_READER_SOURCES PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
