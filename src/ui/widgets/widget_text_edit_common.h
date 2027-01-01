/*
 * Lunivect UI - Shared internal text-editing helpers for TextField and TextArea
 * (UTF-8 / CRLF / grapheme / word navigation, selection, clipboard, IME preedit,
 * caret blink, pointer drag, and Cut/Copy/Paste/Select All context menu;
 * T5-UI-05, RFC-0023 §2.1 & §11).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_SRC_UI_WIDGET_TEXT_EDIT_COMMON_H
#define LUNIVECT_SRC_UI_WIDGET_TEXT_EDIT_COMMON_H

#include "widget_common.h"

#define LNV_TE_BLINK_NS (530LL * LNV_NS_PER_MS)
#define LNV_TE_COALESCE_NS (1000LL * LNV_NS_PER_MS)
#define LNV_TE_DRAG_SCROLL_NS (50LL * LNV_NS_PER_MS)
#define LNV_TE_DRAG_SCROLL_STEP_X 24.0f
#define LNV_TE_MAX_PREEDIT_BYTES 16384u
#define LNV_TE_KEY_F10 LNV_KEY_FROM_SCANCODE(67u)
#define LNV_TE_KEY_MENU LNV_KEY_FROM_SCANCODE(101u)

typedef enum LnvTeEditKind_ {
    LNV_TE_EDIT_OTHER = 0,
    LNV_TE_EDIT_INSERT = 1,
    LNV_TE_EDIT_DELETE_BACK = 2,
    LNV_TE_EDIT_DELETE_FWD = 3,
    LNV_TE_EDIT_MOVE = 4,    /* characters have only changed places; like OTHER a step of its own */
    LNV_TE_EDIT_BACK = 5     /* LnvUiEditPut_.back */
} LnvTeEditKind_;

typedef enum LnvTeDragUnit_ {
    LNV_TE_DRAG_CHAR = 0,
    LNV_TE_DRAG_WORD = 1,
    LNV_TE_DRAG_LINE = 2
} LnvTeDragUnit_;

typedef enum LnvTeMenuAction_ {
    LNV_TE_MENU_CUT = 0,
    LNV_TE_MENU_COPY = 1,
    LNV_TE_MENU_PASTE = 2,
    LNV_TE_MENU_SELECT_ALL = 3,
    LNV_TE_MENU_ACTION_COUNT = 4
} LnvTeMenuAction_;

typedef void (*LnvTeMenuActionFn_)(LnvUi *ui, LnvNode owner, LnvTeMenuAction_ action);

typedef struct LnvTePreedit_ {
    char *text;
    size_t len;
    size_t cap;
    int32_t cursor;
    int32_t sel_len;
} LnvTePreedit_;

typedef struct LnvTeMenuItemCtx_ {
    LnvUi *ui;
    LnvNode owner;
    LnvNode popup;
    LnvTeMenuAction_ action;
    LnvTeMenuActionFn_ fn;
} LnvTeMenuItemCtx_;

typedef struct LnvTeContextMenu_ {
    LnvNode popup;
    LnvTeMenuItemCtx_ item_ctx[LNV_TE_MENU_ACTION_COUNT];
    bool open;
} LnvTeContextMenu_;

/* ==== Property & Modifier Helpers ============================================================ */

bool lnv_te_prop_bool_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid);
int32_t lnv_te_prop_int_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, int32_t fallback);
float lnv_te_prop_float_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, float fallback);
const char *lnv_te_prop_str_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, size_t *out_len);
bool lnv_te_is_disabled_(const LnvUiNode_ *n);
bool lnv_te_reduced_motion_(const LnvUi *ui);
bool lnv_te_is_primary_mod_(LnvKeyMods mods);
bool lnv_te_is_mac_platform_(void);
bool lnv_te_is_word_mod_for_(LnvKeyMods mods, bool is_mac);
bool lnv_te_is_line_mod_for_(LnvKeyMods mods, bool is_mac);
bool lnv_te_is_doc_mod_for_(LnvKeyMods mods, bool is_mac);
bool lnv_te_is_word_mod_(LnvKeyMods mods);
bool lnv_te_is_line_mod_(LnvKeyMods mods);
bool lnv_te_is_doc_mod_(LnvKeyMods mods);
bool lnv_te_is_context_menu_key_(LnvKey key, LnvKeyMods mods);

/* ==== Buffer & UTF-8 Helpers ================================================================= */

bool lnv_te_reserve_buf_(const LnvAllocator *alloc, char **buf, size_t *cap, size_t need);
size_t lnv_te_clamp_utf8_boundary_(const char *s, size_t len, size_t off);
size_t lnv_te_clamp_grapheme_boundary_(const char *s, size_t len, size_t off);
uint32_t lnv_te_count_cps_(const char *s, size_t len);

/* Sanitize arbitrary bytes to valid UTF-8 (invalid sequences -> U+FFFD), optionally stripping
 * NUL/CR/LF (`single_line`), truncating at code-point boundaries to `max_cps` (> 0) and `max_bytes`.
 * Allocates initially at `src_len + 1` (grows only if invalid bytes expand to U+FFFD) and writes
 * `*out_buf` / `*out_len` strictly on final success (fixes 33#29). Returned buffer is allocated
 * at exact size `*out_len + 1` bytes. */
LnvResult lnv_te_sanitize_utf8_alloc_(const LnvAllocator *alloc, const char *src, size_t src_len,
                                      uint32_t max_cps, size_t max_bytes, bool single_line,
                                      char **out_buf, size_t *out_len);

/* ==== Grapheme / CRLF / Word / Selection Helpers ============================================= */

size_t lnv_te_prev_grapheme_crlf_(const char *s, size_t len, size_t off);
size_t lnv_te_next_grapheme_crlf_(const char *s, size_t len, size_t off);
size_t lnv_te_prev_word_(const char *s, size_t len, size_t off);
size_t lnv_te_next_word_(const char *s, size_t len, size_t off);
void lnv_te_selection_bounds_(size_t caret, size_t anchor, size_t *out_lo, size_t *out_hi);
void lnv_te_word_at_(const char *s, size_t len, size_t hit_byte, size_t *out_anchor, size_t *out_caret);
void lnv_te_drag_extend_(LnvTeDragUnit_ unit, size_t base_lo, size_t base_hi,
                         size_t hit_lo, size_t hit_hi, size_t *out_anchor, size_t *out_caret);
bool lnv_te_can_coalesce_(bool undo_break, LnvTeEditKind_ prev_kind, int64_t prev_time_ns,
                          size_t prev_pos, size_t prev_old_len, size_t prev_new_len,
                          LnvTeEditKind_ kind, int64_t now_ns,
                          size_t pos, size_t old_len, size_t new_len);

/* ==== Clipboard & IME Preedit Helpers ======================================================== */

void lnv_te_clipboard_copy_(LnvUi *ui, const char *utf8, size_t len);
bool lnv_te_clipboard_paste_(LnvUi *ui, LnvStrBuf *out_sb);

void lnv_te_preedit_fini_(const LnvAllocator *alloc, LnvTePreedit_ *pre);
void lnv_te_preedit_clear_(LnvTePreedit_ *pre);
bool lnv_te_preedit_set_(const LnvAllocator *alloc, LnvTePreedit_ *pre,
                         const char *comp, int32_t cursor, int32_t sel_len, bool single_line);

/* Draw thin underline across [pre_start, pre_start + pre_len) and thick underline for target clause. */
void lnv_te_draw_preedit_underline_(LnvCanvas *canvas, const LnvTextLayout *layout,
                                    LnvVec2 origin, size_t pre_start, const LnvTePreedit_ *pre,
                                    LnvColor8 color);

/* ==== Caret Blink Timer Helper =============================================================== */

void lnv_te_arm_blink_(const LnvWidgetSelf *self, bool read_only);

/* Which part of a long text the keyboard has (RFC-0025 §5.2). It gets another one when it has written this one full, or when the caret
 * comes near an end of it that is not the end of the text. But not while somebody types: what the keyboard has just written is still
 * about the old part then, and is lost. */
typedef struct LnvTeImePart_ {
    int64_t calm_ns;        /* a frame since which there was no edit */
    bool edited;            /* there was one since the last look */
    bool due;
    bool composing;
    /* The part before this one: its revision (0: none that counts), where it begins, and its length with all that has been written into it.
     * What the keyboard writes before it hears of another part is about that. The text is the same, so it still has its place. */
    uint64_t was_revision;
    uint32_t was_origin, was_len;
} LnvTeImePart_;

/* After an edit of the keyboard: it has `len` bytes now, the caret is at `caret`; `more_before`, `more_behind`: they are not all of the
 * text. True: there is no room for more, so it is now or never. */
bool lnv_te_ime_part_edited_(const LnvWidgetSelf *self, LnvTeImePart_ *part, bool composing, uint32_t len, uint32_t caret,
                             bool more_before, bool more_behind);
/* At a timer. True: nobody types any more, and it is due. */
bool lnv_te_ime_part_idle_(const LnvWidgetSelf *self, LnvTeImePart_ *part);

/* What the keyboard still writes about a text that is gone, for the application has set another one: a chat clears its field after sending,
 * and the next letter is typed before the keyboard has heard of that (RFC-0025 §5.2, KI-2296). A revision that has only got more is good:
 * what has come is for the text of now, and goes where the caret is. As soon as something of that revision has gone or has changed, its
 * author means the old text: nothing of it counts any more. Places in it are units of the mirror: a character of a password, else a byte. */
typedef struct LnvTeLate_ {
    uint64_t changed;           /* a revision before this one is about another text */
    uint64_t revision;          /* the one of those that the keyboard writes about; 0: none so far */
    uint32_t from, len;         /* what it has added to that one, there; 0: nothing that is still in the text */
    size_t at;                  /* where that begins in the text of now, in bytes */
    size_t comp_from, comp_to;  /* for the next mirror: this much of the text is being composed; equal: nothing */
    bool other;                 /* since the last mirror something has come into the text that this keyboard does not know */
    bool cut;                   /* nothing of `revision` counts any more */
    bool placing;               /* between lnv_te_late_place_ and lnv_te_late_placed_, and it is still there */
} LnvTeLate_;

/* The text changes, and not by the keyboard. */
void lnv_te_late_other_(LnvTeLate_ *late);
/* The mirror that goes out with cfg->revision begins at mirror_origin_byte: what is composed in it. `secret`: the text of a password. */
void lnv_te_late_told_(LnvTeLate_ *late, const char *secret, LnvTextInputConfig *cfg);
/* An edit of a revision that is not the last one. True: it is good, and its text goes in place of these bytes; `lo` and `hi` are what is
 * selected. */
bool lnv_te_late_place_(LnvTeLate_ *late, const LnvTextReplaceEventData *tr, const char *secret, size_t len, size_t lo, size_t hi,
                        size_t *out_from, size_t *out_to);
/* It is in the text, `whole`: just as the keyboard has it. True: and still there; the selection is this now. The control has to give the
 * keyboard its text in any case. */
bool lnv_te_late_placed_(LnvTeLate_ *late, const LnvTextReplaceEventData *tr, bool whole, const char *secret, size_t len, size_t *out_anchor,
                         size_t *out_caret);

/* ==== Shared Right-Click Context Menu (Cut / Copy / Paste / Select All) ====================== */

void lnv_te_ctx_menu_fini_(LnvUi *ui, LnvTeContextMenu_ *menu);
void lnv_te_ctx_menu_close_(LnvUi *ui, LnvTeContextMenu_ *menu);
LnvResult lnv_te_ctx_menu_open_(LnvUi *ui, LnvNode owner, LnvTeContextMenu_ *menu,
                                LnvVec2 pointer_pos, bool has_sel, bool can_copy,
                                bool read_only, bool has_text, LnvTeMenuActionFn_ fn);

/* ==== Soft-Keyboard Nearby-Cursor Mirror Helpers (RFC-0025 §5.1–§5.2) ======================== */

/* Build a <= LNV_TEXT_INPUT_MAX_MIRROR_BYTES grapheme-aligned mirror slice around [sel_lo, sel_hi].
 * When `is_password == true`, maps each Unicode codepoint strictly 1:1 to '*' so plaintext never
 * leaves the widget. Returns mirror byte length written to `out_buf` (always NUL-terminated). */
uint32_t lnv_te_build_mirror_utf8_(const char *doc_utf8, size_t doc_len,
                                   size_t sel_lo, size_t sel_hi, bool is_password,
                                   char *out_buf, size_t out_cap,
                                   uint32_t *out_origin_byte,
                                   uint32_t *out_sel_start, uint32_t *out_sel_end);

/* Map a mirror-relative UTF-8 byte offset back to a document UTF-8 byte offset.
 * For password mode, each '*' byte represents 1 Unicode codepoint starting at `origin_byte`. */
size_t lnv_te_mirror_to_doc_offset_(const char *doc_utf8, size_t doc_len,
                                    uint32_t origin_byte, uint32_t mirror_off, bool is_password);

#endif
