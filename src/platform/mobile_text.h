/*
 * The text that a soft keyboard works on (T7-IOS-01, RFC-0025 §5): a copy of what is near the caret, which the keyboard reads and edits at
 * its own speed, while the application hears of every edit as LNV_EVENT_TEXT_REPLACE. Android tells us the whole text after an edit, iOS
 * the edit itself (UITextInput); both end here. Plain C, without anything of either system, so the tests run it on a desktop.
 * One thread: the platform's.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_PLATFORM_MOBILE_TEXT_H
#define LUNIVECT_PLATFORM_MOBILE_TEXT_H

#include "platform_internal.h"

LNV_EXTERN_C_BEGIN

/* A mirror of the application is at most LNV_TEXT_INPUT_MAX_MIRROR_BYTES; the keyboard may write as much again before the next one. */
#define LNV_MOBILE_TEXT_MAX_ (2u * LNV_TEXT_INPUT_MAX_MIRROR_BYTES)

typedef struct LnvMobileText_ {
    bool open;                         /* the keyboard is there for a control; the caller's */
    bool mirrored;                     /* the control has told its text: TEXT_REPLACE. Else TEXT_INPUT and TEXT_EDITING. */
    bool secret;                       /* a password: the control counts one byte for a character, so the events do too */
    bool known;                        /* the keyboard has the text below */
    bool composed;                     /* not mirrored: a TEXT_EDITING is out whose text is not final */
    uint64_t revision;
    LnvRect caret;                     /* DIP */
    uint32_t len;                      /* this and the positions: UTF-8 bytes, never inside a character */
    uint32_t sel_start, sel_end;       /* start <= end */
    int32_t comp_start, comp_end;      /* what is being composed; -1, -1: nothing */
    char text[LNV_MOBILE_TEXT_MAX_ + 1u];
} LnvMobileText_;

/* Positions in UTF-16 units, which both systems count in. A position inside a surrogate pair is the one before the pair, one behind the
 * end is the end. */
uint32_t lnv_mobile_utf16_to_utf8_(const char *utf8, size_t utf8_len, int32_t utf16_at);
int32_t lnv_mobile_utf8_to_utf16_(const char *utf8, size_t utf8_len, uint32_t utf8_at);
/* One edit that makes `new_utf8` of `old_utf8`: the bytes from *out_start to *out_end go, *out_len bytes at *out_text come. */
void lnv_mobile_text_diff_(const char *old_utf8, size_t old_len, const char *new_utf8, size_t new_len, uint32_t *out_start,
                           uint32_t *out_end, const char **out_text, size_t *out_len);

/* What lnv_platform_window_set_text_input_ex was given. */
/* True: only the caret has moved. The keyboard must not be told anything, or it drops what is being composed. */
bool lnv_mobile_text_only_caret_(LnvMobileText_ *t, const LnvTextInputConfig *cfg);
/* The keyboard has been given just this text already. */
bool lnv_mobile_text_has_(const LnvMobileText_ *t, const LnvTextInputConfig *cfg);
/* Take the text of the control. True: the keyboard has another one and has to be told. */
bool lnv_mobile_text_take_(LnvMobileText_ *t, const LnvTextInputConfig *cfg);
/* The keyboard is gone; so is the text. */
void lnv_mobile_text_close_(LnvMobileText_ *t);
/* What lnv_mobile_text_take_ would change, for a system that has to hear of it before: composing something counts as text, which it ends. */
typedef enum LnvMobileNews_ { LNV_MOBILE_NEWS_NONE_, LNV_MOBILE_NEWS_SELECTION_, LNV_MOBILE_NEWS_TEXT_ } LnvMobileNews_;
LnvMobileNews_ lnv_mobile_text_news_(const LnvMobileText_ *t, const LnvTextInputConfig *cfg);
/* For a system that reads the text from here and has none of its own: what was typed into a password becomes '*' too, one for each
 * character, as in the mirror of the control. */
void lnv_mobile_text_hide_(LnvMobileText_ *t);

/* Android: the keyboard has a copy of the text and edits it in another thread. `seq` numbers what it was given, from 1 on. What it writes
 * before it takes the next text is about the one before, and a control that has only gone to another part of its text still has a place for
 * that: it gets it with the revision of that part (KI-2273). The control answers each of these with the text as it is then, and several may
 * come in one frame: the one that the keyboard writes about stays until it has written about a newer one (KI-2291). */
typedef struct LnvMobilePast_ {
    LnvMobileText_ text;               /* the last one that it has written about, or the first one that it was given */
    LnvMobileText_ given;              /* the last one that it was given since, before `t`, and may have taken by now */
    uint64_t seq, given_seq;           /* 0: there is none that counts */
} LnvMobilePast_;

/* lnv_mobile_text_take_, for one that was given `seq` until now. `taken`: it has it. If it was taken back before that, nothing can ever come
 * about it, and it must not push out the one that the keyboard does have (KI-2296). */
bool lnv_mobile_text_next_(LnvMobileText_ *t, uint64_t seq, bool taken, LnvMobilePast_ *past, const LnvTextInputConfig *cfg);
/* The text that an edit of the text `about` belongs to; NULL: nobody can tell any more where it was. */
LnvMobileText_ *lnv_mobile_text_about_(LnvMobileText_ *t, uint64_t seq, LnvMobilePast_ *past, uint64_t about);
void lnv_mobile_past_forget_(LnvMobilePast_ *past);

/* The keyboard has edited. The caller has asked lnv_platform_ime_accept_backend_event_ before. True: the application is told, with the
 * revision that `t` has. False: nothing has changed, or there is no room for it; then the keyboard has to read the text again. */

/* Android: the text is this now, positions in UTF-8. `utf8` is not t->text. */
bool lnv_mobile_text_becomes_(LnvPlatform *p, uint32_t window_id, LnvMobileText_ *t, int64_t ns, const char *utf8, size_t len,
                              uint32_t sel_start, uint32_t sel_end, int32_t comp_start, int32_t comp_end);

/* iOS: the edits of UITextInput, positions in UTF-16 units and in any order. `utf8` ends at its first NUL or at `len`. */
/* insertText: instead of what is composed, or of the selection. */
bool lnv_mobile_text_insert_(LnvPlatform *p, uint32_t window_id, LnvMobileText_ *t, int64_t ns, const char *utf8, size_t len);
/* setMarkedText:selectedRange: the same, and it is composed from now on. The selection counts from its beginning. */
bool lnv_mobile_text_mark_(LnvPlatform *p, uint32_t window_id, LnvMobileText_ *t, int64_t ns, const char *utf8, size_t len, int32_t sel_from,
                           int32_t sel_to);
/* unmarkText: what is composed stays as it is. */
bool lnv_mobile_text_unmark_(LnvPlatform *p, uint32_t window_id, LnvMobileText_ *t, int64_t ns);
/* replaceRange:withText: and, with an empty text, deleteBackward. The caret stays where it is in the rest of the text; if it was in what
 * goes, it is behind what comes. What is composed goes on if the edit is inside of it or outside, and ends if the edit cuts it. Without a
 * mirror nobody hears of a deletion: the caller sends the key. */
bool lnv_mobile_text_replace_(LnvPlatform *p, uint32_t window_id, LnvMobileText_ *t, int64_t ns, int32_t from, int32_t to, const char *utf8,
                              size_t len);
/* Before lnv_mobile_text_becomes_ with the same text: how many characters go that a control without a mirror has as final, and nothing comes
 * for them. It gets that many backspaces from the caller, for it hears of a deletion in no other way (KI-2115). What a person sees as one
 * character counts once, as with a deletion of the keyboard. */
uint32_t lnv_mobile_text_gone_(const LnvMobileText_ *t, const char *utf8, size_t len);
/* deleteBackward: what goes, in UTF-16 units; false: nothing here is before the caret. The keyboard of iOS counts one unit back, selects that
 * and then deletes: of a flag it has selected half. So an end of the selection that is within a character is moved to the end of that
 * character, and without a selection the one before the caret goes. What the user sees as one character goes at once - a family, a flag, a
 * letter with its accent -, except in the scripts from Armenian to Limbu (U+0530 to U+194F, with Hebrew, Arabic, Thai and those of India),
 * where a vowel or a tone is taken back alone: that is how the fields of the system do it (CFString's cluster for deleting backwards).
 * `one` says what the system takes for one character: the one that has the unit `at`. */
typedef void (*LnvMobileOneFn_)(void *user, int32_t at, int32_t *from, int32_t *to);
bool lnv_mobile_text_back_(const LnvMobileText_ *t, LnvMobileOneFn_ one, void *user, int32_t *out_from, int32_t *out_to);
/* What the keyboard does, for who looks for a mistake in it: a line of the log at LNV_LOG_TRACE, module "ime", with `what`, from where to
 * where (UTF-16; -1: that says nothing) and how many units come. Never the text, and of a password only `what`. */
void lnv_mobile_text_trace_(const LnvPlatform *p, const LnvMobileText_ *t, const char *what, int32_t from, int32_t to, uint32_t units);
/* setSelectedTextRange: */
bool lnv_mobile_text_select_(LnvPlatform *p, uint32_t window_id, LnvMobileText_ *t, int64_t ns, int32_t from, int32_t to);

LNV_EXTERN_C_END

#endif /* LUNIVECT_PLATFORM_MOBILE_TEXT_H */
