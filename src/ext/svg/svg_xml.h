/*
 * Lunivect Ext::Svg - the part of XML that SVG files need (ADR-0023): elements, attributes, text, the five entities that every XML
 * file has. No entity is expanded, nothing is read from anywhere, nothing calls itself.
 * SPDX-License-Identifier: MIT
 */
#ifndef LNV_EXT_SVG_XML_H
#define LNV_EXT_SVG_XML_H

#include "lunivect/core.h"

#define SVG_XML_MAX_DEPTH 64u
#define SVG_XML_MAX_ATTRS 64u
#define SVG_XML_MAX_NAME 256u

/* Bytes of the file; the offsets are those in the file. */
typedef struct SvgSlice {
    uint32_t at, len;
} SvgSlice;

typedef struct SvgXmlAttr {
    SvgSlice name, value;
    bool broken;               /* the value has an entity that is declared somewhere else: nobody knows what it is */
} SvgXmlAttr;

typedef uint32_t SvgXmlToken;
#define SVG_XML_ERROR 0u       /* result, message, error_at */
#define SVG_XML_END 1u
#define SVG_XML_OPEN 2u        /* name, attrs */
#define SVG_XML_CLOSE 3u       /* follows after <a/>, too */
#define SVG_XML_TEXT 4u        /* text, inside of an element; blanks where entities have become shorter */

typedef struct SvgXml {
    char *s;                   /* a copy of the file: values and text are decoded in it */
    uint32_t len, pos;
    uint32_t depth;            /* elements that are open, that of OPEN included and that of CLOSE not */
    SvgSlice open[SVG_XML_MAX_DEPTH];
    SvgSlice name;
    SvgXmlAttr attrs[SVG_XML_MAX_ATTRS];
    uint32_t attr_count;
    SvgSlice text;
    bool closing;              /* the element was <a/>: CLOSE is next */
    bool rooted;               /* there was an element */
    bool doctype;
    LnvResult result;
    const char *message;
    uint32_t error_at;
} SvgXml;

/* `s` may be changed. Checks that it is UTF-8 without characters that XML does not have, and what it says about its encoding: result. */
LnvResult lnv_svg_xml_init_(SvgXml *x, char *s, uint32_t len);
SvgXmlToken lnv_svg_xml_next_(SvgXml *x);

#endif /* LNV_EXT_SVG_XML_H */
