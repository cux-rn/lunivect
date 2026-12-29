/*
 * Lunivect Ext::Svg - reads SVG files: icons and illustrations become drawings (lunivect/drawing.h) that are sharp at any size.
 * RFC-0056, ADR-0023. Off by default: LNV_ENABLE_SVG=ON.
 *
 * A program that only shows its own pictures does not need this: the tool svgc (lnv_add_svg in CMake) turns .svg files into the same
 * data when the program is built. This is for files that come later: from the user, from a server.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_EXT_SVG_H
#define LUNIVECT_EXT_SVG_H

#include "lunivect/core.h"
#include "lunivect/drawing.h"

LNV_EXTERN_C_BEGIN

/**
 * How large a file may be. 0 is the default; more than four times a default counts as four times.
 * @stability experimental
 */
typedef struct LnvSvgLimits {
    uint32_t max_bytes;                   /* 0 = 4 MiB */
    uint32_t max_elements;                /* 0 = 16384 */
    uint32_t max_drawn;                   /* 0 = 65536: elements on the way through the picture, those of <use> as often as it is used.
                                           * It also limits what is read again for each of them: 4096 characters times this number */
    uint32_t max_points;                  /* 0 = 262144: of all paths */
} LnvSvgLimits;

/** @stability experimental */
typedef uint32_t LnvSvgFlags;
#define LNV_SVG_STRICT 0x1u               /* what would be left out is LNV_ERR_UNSUPPORTED instead */

/* What was left out or is not exact: bits of LnvSvgReport::left_out */
#define LNV_SVG_LEFT_TEXT       0x001u    /* <text>: turn it into outlines in the drawing program */
#define LNV_SVG_LEFT_FILTER     0x002u    /* filter: drawn without it */
#define LNV_SVG_LEFT_IMAGE      0x004u    /* <image>, <foreignObject>, <video> ... */
#define LNV_SVG_LEFT_EXTERNAL   0x008u    /* a reference to something outside of the file */
#define LNV_SVG_LEFT_ANIMATION  0x010u    /* <animate> ..., @keyframes: drawn as if it were not there */
#define LNV_SVG_LEFT_SCRIPT     0x020u    /* <script>, on... attributes */
#define LNV_SVG_LEFT_PATTERN    0x040u    /* <pattern> as a paint: its fallback color, or nothing */
#define LNV_SVG_LEFT_MARKER     0x080u    /* marker-start, -mid, -end */
#define LNV_SVG_LEFT_STYLE      0x100u    /* a rule or a value that is not read */
#define LNV_SVG_LEFT_GRADIENT   0x200u    /* a focal point, or more than 16 stops: something near is drawn */
#define LNV_SVG_LEFT_BLEND      0x400u    /* mix-blend-mode, vector-effect, groups in groups in ... */
#define LNV_SVG_LEFT_BROKEN     0x800u    /* bad path data (drawn up to there), numbers that are too large, a missing or circular reference */

/**
 * What became of a file.
 * @stability experimental
 */
typedef struct LnvSvgReport {
    uint32_t size;                        /* = sizeof(LnvSvgReport) */
    uint32_t left_out;                    /* LNV_SVG_LEFT_* */
    uint32_t count;                       /* how many places in the file that are */
    uint32_t line, column;                /* of the first of them, or of the error; from 1, columns in bytes; 0 = none */
    char message[128];                    /* about the first, or the error; UTF-8, "" = nothing to say */
    uint32_t lines[16];                   /* lines[n]: the first line with something of the bit 1u << n; 0 = none */
} LnvSvgReport;

/** Nothing left out. @return Value. @ownership Value return. @thread any-thread @stability experimental */
LNV_INLINE LnvSvgReport lnv_svg_report_init(void)
{
    LnvSvgReport r;
    memset(&r, 0, sizeof(r));
    r.size = (uint32_t)sizeof(LnvSvgReport);
    return r;
}

/** @stability experimental */
typedef struct LnvSvgDesc {
    uint32_t size;                        /* = sizeof(LnvSvgDesc) */
    const void *data;                     /* the file: UTF-8, borrowed for the call */
    size_t data_size;
    LnvSvgFlags flags;                    /* LNV_SVG_* */
    LnvSvgLimits limits;
} LnvSvgDesc;

/** No data, no flags, the default limits. @return Value. @ownership Value return. @thread any-thread @stability experimental */
LNV_INLINE LnvSvgDesc lnv_svg_desc_default(void)
{
    LnvSvgDesc d;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(LnvSvgDesc);
    return d;
}

/** @return Whether it begins like an SVG file: an <svg> after whatever XML allows before it. The rest may still be broken; `size` may be
 *          less than the file has, a few kilobytes are enough. @param data NULL: false. @param size Bytes. @ownership Borrows `data`
 *          for the call. @thread any-thread @stability experimental */
LNV_API bool lnv_svg_detect(const void *data, size_t size);

/**
 * Read an SVG file and make the data of a drawing of it (LNVD): for a tool, or to keep it instead of the file.
 * It opens no file and no connection, runs nothing and calls nothing back; whatever is in the file, it ends within the limits.
 * @param ctx Its allocator is used, and it gets the message of an error.
 * @param desc The file.
 * @param out_data The data; NULL after an error.
 * @param out_size Its size; 0 after an error.
 * @param report What was left out, and where; or where the error is. NULL: nobody asks.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA (not well-formed XML, or no <svg>), LNV_ERR_UNSUPPORTED (not UTF-8,
 *         compressed; with LNV_SVG_STRICT: something was left out), LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Caller owns `*out_data`: lnv_free(lnv_context_allocator(ctx), *out_data, *out_size, 4).
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_svg_compile(LnvContext *ctx, const LnvSvgDesc *desc, uint8_t **out_data, size_t *out_size, LnvSvgReport *report);

/**
 * Read an SVG file and make a drawing of it: lnv_svg_compile and lnv_drawing_create, with every part.
 * @param ctx Gets the message of an error. Must outlive the drawing.
 * @param desc The file.
 * @param out_drawing The drawing, with one reference; NULL after an error.
 * @param report As for lnv_svg_compile.
 * @return As lnv_svg_compile.
 * @ownership Caller owns `*out_drawing`; give it back with lnv_drawing_release. Nothing of `desc` is kept.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_svg_load(LnvContext *ctx, const LnvSvgDesc *desc, LnvDrawing **out_drawing, LnvSvgReport *report);

LNV_EXTERN_C_END

#endif /* LUNIVECT_EXT_SVG_H */
