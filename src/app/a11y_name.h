/*
 * Lunivect App - names from what is inside (RFC-0059 §2.1, §6). Internal.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_APP_A11Y_NAME_H
#define LUNIVECT_APP_A11Y_NAME_H

#include "lunivect/core.h"
#include "lunivect/ui.h"

LNV_EXTERN_C_BEGIN

#define LNV_A11Y_NAME_MAX_ 512u      /* bytes of a name that is put together: nobody listens to more */

/* The reader stops at these, and what is written in them is their name. */
bool lnv_a11y_is_control_(LnvSemanticRole role);
/* These are read if they have a name: texts, and pictures that are not only for show. */
bool lnv_a11y_is_said_(LnvSemanticRole role);
/* The keys can reach it, and neither it nor a part that it draws itself says anything (those of a colour picker do). */
bool lnv_a11y_is_nameless_(const LnvUi *ui, LnvSemanticId id, const LnvSemanticInfo *info);
/* A text that is empty, or white space, or a picture that is only for show: nobody has to stop there. */
bool lnv_a11y_is_silent_(const LnvUi *ui, LnvSemanticId id, const LnvSemanticInfo *info);
/* What it is said to be. A box of the application is a button if something happens when it is clicked, and also if it is nameless: it has
 * to be called something. The strings of `info` may be gone afterwards. */
LnvSemanticRole lnv_a11y_role_(const LnvUi *ui, LnvSemanticId id, const LnvSemanticInfo *info);
/* Append what is written in the control `id`, in the order of the screen and with commas; not what is in another control in it. */
LnvResult lnv_a11y_name_inside_(const LnvUi *ui, LnvSemanticId id, LnvStrBuf *out);

LNV_EXTERN_C_END

#endif /* LUNIVECT_APP_A11Y_NAME_H */
