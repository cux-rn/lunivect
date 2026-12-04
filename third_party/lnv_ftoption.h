/* FreeType build options for Lunivect: upstream's freetype/config/ftoption.h, unmodified, with a
 * few options switched off after it. Selected through FT_CONFIG_OPTIONS_H (third_party/CMakeLists.txt),
 * the customisation hook described in FreeType's docs/CUSTOMIZE.
 * SPDX-License-Identifier: MIT */
#ifndef LNV_FTOPTION_H
#define LNV_FTOPTION_H

#include <freetype/config/ftoption.h>

/* WOFF (zlib) and compressed PCF (LZW): web and X11 bitmap font containers. Text loads plain
 * TrueType/OpenType files and collections; leaving these out avoids building FreeType's zlib. */
#undef FT_CONFIG_OPTION_USE_ZLIB
#undef FT_CONFIG_OPTION_USE_LZW

/* Rendering must not depend on the FREETYPE_PROPERTIES environment variable of the machine. */
#undef FT_CONFIG_OPTION_ENVIRONMENT_PROPERTIES

/* Classic Mac OS resource-fork fonts. */
#undef FT_CONFIG_OPTION_MAC_FONTS
#undef FT_CONFIG_OPTION_GUESSING_EMBEDDED_RFORK

/* SVG-in-OpenType glyphs are not supported in 1.0 (docs/text/01-text-system.md: monochrome fallback). */
#undef FT_CONFIG_OPTION_SVG

#endif /* LNV_FTOPTION_H */
