/*
 * Lunivect Core - context internals. Not installed.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_SRC_CORE_CONTEXT_INTERNAL_H
#define LUNIVECT_SRC_CORE_CONTEXT_INTERNAL_H

#include "lunivect/core.h"

LNV_EXTERN_C_BEGIN

/* What lnv_context_last_error returns from now on, without a line in the log: for errors that come again in every frame. */
void lnv_context_note_error_(const LnvContext *ctx, const char *text);

LNV_EXTERN_C_END

#endif /* LUNIVECT_SRC_CORE_CONTEXT_INTERNAL_H */
