/*
 * What a text layout is made of, for those who move its parts by themselves (RFC-0048 §2.1): Render2D and EffectText.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_TEXT_PIECES_H
#define LUNIVECT_TEXT_PIECES_H

#include "lunivect/text.h"

LNV_EXTERN_C_BEGIN

/* Where the glyphs of a piece are. */
typedef struct LnvTextPieceAt_ {
    uint32_t run, from, to;   /* glyphs `from` to `to` of `run` */
    bool more;                /* and others: lnv_text_layout_piece_glyphs_ finds them all */
} LnvTextPieceAt_;

/* Every piece in reading order; `count` of the piece is 0 meanwhile. Until `fn` returns false; it may be NULL.
 * Returns how many there were. */
typedef bool (*LnvTextPieceVisitor_)(void *user, const LnvGlyphPiece *piece, const LnvTextPieceAt_ *at);
uint32_t lnv_text_layout_visit_pieces_(const LnvTextLayout *layout, LnvTextPieceVisitor_ fn, void *user);

typedef void (*LnvTextGlyphSliceVisitor_)(void *user, uint32_t run_index, uint32_t glyph_start, uint32_t glyph_count);
void lnv_text_layout_piece_glyphs_(const LnvTextLayout *layout, const LnvGlyphPiece *piece, LnvTextGlyphSliceVisitor_ fn, void *user);

/* Whether decoration `index` was given a colour, instead of having that of the text. */
bool lnv_text_layout_decoration_has_color_(const LnvTextLayout *layout, uint32_t index);

LNV_EXTERN_C_END

#endif /* LUNIVECT_TEXT_PIECES_H */
