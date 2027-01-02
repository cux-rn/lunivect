/*
 * iconc - The parts of the tool that makes the icons of a program (docs/adr/0024-what-1.0-promises.md, section 5).
 * SPDX-License-Identifier: MIT
 */
#ifndef LNV_TOOLS_ICONC_H
#define LNV_TOOLS_ICONC_H

#include "lunivect/core.h"

LNV_EXTERN_C_BEGIN

/* Bytes that grow. After an error `failed` is set and nothing more is written. */
typedef struct IcBytes {
    unsigned char *data;
    size_t count, room;
    bool failed;
} IcBytes;

void iconc_put(IcBytes *b, const void *data, size_t count);
void iconc_put_byte(IcBytes *b, uint32_t value);
void iconc_bytes_free(IcBytes *b);

/* Draws what lnv_svg_compile made into size x size pixels, straight RGBA. false: no memory. */
bool iconc_draw(const uint8_t *data, uint32_t size, unsigned char *out_rgba);

/* A PNG file of size x size pixels; `opaque`: without the fourth channel, as Apple wants it for iOS. */
void iconc_png(IcBytes *b, const unsigned char *rgba, uint32_t size, bool opaque);

/* The icon of a program for Windows, and for macOS. They ask `picture` for each size; it gives size x size pixels, or NULL. */
typedef const unsigned char *(*IcPicture)(void *user, uint32_t size);
void iconc_ico(IcBytes *b, IcPicture picture, void *user);
void iconc_icns(IcBytes *b, IcPicture picture, void *user);

LNV_EXTERN_C_END

#endif /* LNV_TOOLS_ICONC_H */
