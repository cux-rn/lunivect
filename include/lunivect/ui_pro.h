/*
 * Lunivect UI Pro - Phase 5 built-in professional widgets (T5-UI-05..07, RFC-0023).
 * SPDX-License-Identifier: MIT
 *
 * @stability experimental
 */
#ifndef LUNIVECT_UI_PRO_H
#define LUNIVECT_UI_PRO_H

#include "lunivect/ui.h"
#include "lunivect/ui_widgets.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

LNV_EXTERN_C_BEGIN

/* ==== TextArea (RFC-0023 §2.1) =============================================================== */

#define LNV_TEXT_AREA_MAX_BYTES (64u << 20) /* 64 MiB hard cap */
#define LNV_TEXT_AREA_MAX_LINES 1000000u    /* 1,000,000 logical lines hard cap */

/* LnvTextRange is defined in lunivect/ui.h. */

/**
 * Replace the entire TextArea document with `utf8[0..len-1]`.
 * Invalid UTF-8 bytes are sanitized to U+FFFD; truncates at code-point boundaries if maxLength > 0.
 * @thread ui-thread
 * @ownership Borrows `ui` and `utf8` (copied into internal line storage).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_text_area_set_text(LnvUi *ui, LnvNode node, const char *utf8, size_t len);

/**
 * Query the current UTF-8 byte length of the TextArea document.
 * @thread ui-thread
 * @ownership Borrows `ui`; writes `*out_len`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_text_area_byte_length(const LnvUi *ui, LnvNode node, size_t *out_len);

/**
 * Copy UTF-8 bytes starting at `byte_offset` into `out_buf` (always NUL-terminated when `buf_cap > 0`).
 * Copies up to `min(remaining, buf_cap - 1)` bytes rounded down to a UTF-8 codepoint boundary, writes
 * the actual copied byte count (excluding NUL) to `*out_written`, and returns `LNV_ERR_LIMIT_EXCEEDED`
 * when truncated (including `buf_cap == 0`, which writes `0`). Use `lnv_text_area_byte_length()` to
 * query total length and advance `byte_offset` to read large documents in chunks.
 * @thread ui-thread
 * @ownership Borrows `ui`; writes into caller-owned `out_buf` and `*out_written`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (including `byte_offset > doc_len`), LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_text_area_get_text(const LnvUi *ui, LnvNode node, size_t byte_offset,
                                         char *out_buf, size_t buf_cap, size_t *out_written);

/**
 * Get the current selection/caret UTF-8 byte range.
 * @thread ui-thread
 * @ownership Borrows `ui`; writes `*out_range`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_text_area_get_selection(const LnvUi *ui, LnvNode node, LnvTextRange *out_range);

/**
 * Set the current selection/caret UTF-8 byte range (must lie on valid code-point boundaries). The caret is at `end_byte`.
 * UINT32_MAX is the end of the text, so {0, UINT32_MAX} selects all of it.
 * @thread ui-thread
 * @ownership Borrows `ui`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE, or
 *         LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_text_area_set_selection(LnvUi *ui, LnvNode node, LnvTextRange range);

/**
 * What is selected in a TextField, in bytes of its `text`, also if that is a password; start_byte == end_byte: only the caret.
 * @thread ui-thread
 * @ownership Borrows `ui`; writes `*out_range`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (also for a node that is no TextField), LNV_ERR_STALE_HANDLE, or
 *         LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_text_field_get_selection(const LnvUi *ui, LnvNode node, LnvTextRange *out_range);

/**
 * Select text in a TextField, as lnv_text_area_set_selection does in a TextArea. Whether it has the focus makes no difference:
 * for a field that is about to be edited call lnv_node_focus as well, before this or after it. What an input method has not
 * finished yet is dropped.
 * @thread ui-thread
 * @ownership Borrows `ui`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (beyond the text, within a character, start after end, no TextField),
 *         LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_text_field_set_selection(LnvUi *ui, LnvNode node, LnvTextRange range);

/**
 * Replace the UTF-8 byte range `range` with `utf8[0..len-1]` as a single undoable edit.
 * @thread ui-thread
 * @ownership Borrows `ui` and `utf8` (copied into internal line storage).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_text_area_replace_range(LnvUi *ui, LnvNode node, LnvTextRange range,
                                              const char *utf8, size_t len);

/**
 * Scroll the TextArea viewport so logical `line_index` is visible.
 * @thread ui-thread
 * @ownership Borrows `ui`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE, or
 *         LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_text_area_scroll_to_line(LnvUi *ui, LnvNode node, uint32_t line_index);

/**
 * Undo the most recent edit in the TextArea undo stack.
 * @thread ui-thread
 * @ownership Borrows `ui`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE, or
 *         LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_text_area_undo(LnvUi *ui, LnvNode node);

/**
 * Redo the most recently undone edit in the TextArea undo stack.
 * @thread ui-thread
 * @ownership Borrows `ui`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE, or
 *         LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_text_area_redo(LnvUi *ui, LnvNode node);

/* ==== ComboBox (RFC-0023 §2.2) =============================================================== */

/**
 * Bind a `LnvListModel` data source to a ComboBox (replaces any previous model or item array).
 * What was selected in the previous data is not selected any more. If nothing was, `selectedIndex`, or the text of an
 * editable box, that was set before the rows were there selects its row as soon as the model has it. LNV_ERR_OUT_OF_MEMORY
 * can come from that too; the model is the new one then, and its next change tries again.
 * `format_item` and the `count` of the model only read: while one of them runs, nodes and properties cannot be changed
 * (LNV_ERR_PRECONDITION), as during layout and draw. A model may change in them, also this one; what follows from that is
 * done in the next lnv_ui_update.
 * @thread ui-thread
 * @ownership Borrows `ui`, `model`, and `user` (`model` and `user` must outlive binding).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE (also if the application destroyed `node` in
 *         something that this called), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_PRECONDITION (layout/draw, or see above), or
 *         LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_combo_box_set_model(LnvUi *ui, LnvNode node, LnvListModel *model,
                                          LnvResult (*format_item)(void *user, const LnvListModel *model,
                                                                   uint32_t index, LnvStrBuf *out),
                                          void *user);

/**
 * Replace ComboBox items with a deep copy of `utf8_items[0..count-1]` (replaces any bound model).
 * Passing `(ui, node, NULL, 0)` clears all items, and with them the selection: to replace items, do not clear them first.
 * An item that is selected stays so if there still is one at its index. If nothing is, `selectedIndex`, or the text of an
 * editable box, that was set before there were items selects its item now. LNV_ERR_OUT_OF_MEMORY can come from that too;
 * the items are the new ones then.
 * @thread ui-thread
 * @ownership Borrows `ui` and `utf8_items` (copied into ui-owned storage).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, LNV_ERR_STALE_HANDLE (also if the application
 *         destroyed `node` in something that this called), LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY,
 *         LNV_ERR_PRECONDITION (layout/draw, or in a function that formats an item), or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_combo_box_set_items(LnvUi *ui, LnvNode node,
                                          const char *const *utf8_items, uint32_t count);

/**
 * Open or close the ComboBox dropdown popup list.
 * @thread ui-thread
 * @ownership Borrows `ui`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE (also if the application destroyed `node` in
 *         something that this called), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_PRECONDITION (layout/draw, or in a function
 *         that formats an item), or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_combo_box_set_open(LnvUi *ui, LnvNode node, bool open);

/* ==== Toast (RFC-0023 §2.3 & §11) ============================================================ */

typedef uint32_t LnvToastSeverity;
#define LNV_TOAST_INFO    0u
#define LNV_TOAST_SUCCESS 1u
#define LNV_TOAST_WARNING 2u
#define LNV_TOAST_ERROR   3u

/* Sentinel: choose LNV_LIVE_ASSERTIVE for error severity, LNV_LIVE_POLITE otherwise. */
#define LNV_TOAST_LIVE_AUTO UINT32_MAX

/**
 * Event payload for `LNV_UI_EVENT_TOAST_ACTION` and Toast `LNV_UI_EVENT_CLOSE` (RFC-0023 §11).
 * `reason` is populated on `LNV_UI_EVENT_CLOSE` (0=timeout, 1=user, 2=action, 3=api, 4=evicted);
 * `reason` is 0 on `LNV_UI_EVENT_TOAST_ACTION`.
 * @stability experimental
 */
typedef struct LnvToastEventArgs {
    uint32_t size;
    uint32_t reason;
    uint64_t toast_id;
} LnvToastEventArgs;

typedef struct LnvToastDesc {
    uint32_t size;
    LnvToastSeverity severity;
    const char *title_utf8;    /* optional */
    const char *message_utf8;  /* required */
    const char *action_label;  /* optional action button label */
    uint32_t duration_ms;      /* 0 = persistent until dismissed */
    bool dismissible;
    LnvLiveRegion live_region; /* default LNV_TOAST_LIVE_AUTO; LNV_LIVE_OFF (0u) = silent */
} LnvToastDesc;

LNV_INLINE LnvToastDesc lnv_toast_desc_default(void)
{
    LnvToastDesc d;
    d.size = (uint32_t)sizeof(LnvToastDesc);
    d.severity = LNV_TOAST_INFO;
    d.title_utf8 = NULL;
    d.message_utf8 = NULL;
    d.action_label = NULL;
    d.duration_ms = 4000u;
    d.dismissible = true;
    d.live_region = LNV_TOAST_LIVE_AUTO;
    return d;
}

/**
 * Push a toast notification into a Toast host node and optionally return its unique ID.
 * When `maxVisible` is exceeded, evicts the oldest non-error toast (or oldest overall) and emits
 * `LNV_UI_EVENT_CLOSE` with `LnvToastEventArgs::reason == 4` (evicted).
 * @thread ui-thread
 * @ownership Borrows `ui` and `desc` strings (copied into ui-owned storage); writes `*out_toast_id` if non-NULL.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, LNV_ERR_STALE_HANDLE, LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD. LNV_OK says that the work was done: an event handler may
 *         have destroyed `host` since.
 * @stability experimental
 */
LNV_API LnvResult lnv_toast_host_push(LnvUi *ui, LnvNode host, const LnvToastDesc *desc,
                                      uint64_t *out_toast_id);

/**
 * Dismiss a specific active or queued toast notification by ID, emitting `LNV_UI_EVENT_CLOSE`
 * with `LnvToastEventArgs::reason == 3` (API dismiss).
 * @thread ui-thread
 * @ownership Borrows `ui`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_NOT_FOUND, or LNV_ERR_WRONG_THREAD. LNV_OK says that the work was done: an event handler may have
 *         destroyed `host` since.
 * @stability experimental
 */
LNV_API LnvResult lnv_toast_host_dismiss(LnvUi *ui, LnvNode host, uint64_t toast_id);

/**
 * Dismiss and clear all active and queued toast notifications in `host`.
 * @thread ui-thread
 * @ownership Borrows `ui`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE, or
 *         LNV_ERR_WRONG_THREAD. LNV_OK says that the work was done: an event handler may have destroyed `host` since.
 * @stability experimental
 */
LNV_API LnvResult lnv_toast_host_clear(LnvUi *ui, LnvNode host);

/* ==== SpinBox (RFC-0023 §8.1) ================================================================ */

/**
 * Set the SpinBox numeric value (clamped to `[min, max]`; NaN falls back to `min`).
 * Updates state and synced Float property without dispatching `onChange` (matches Slider).
 * @thread ui-thread
 * @ownership Borrows `ui`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_spin_box_set_value(LnvUi *ui, LnvNode node, double value);

/**
 * Read the current SpinBox double-precision value.
 * @thread ui-thread
 * @ownership Borrows `ui`; writes `*out_value`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_spin_box_get_value(const LnvUi *ui, LnvNode node, double *out_value);

/**
 * Configure SpinBox range, step, and display decimal places (`0..15`).
 * Requires `isfinite(min_val)`, `isfinite(max_val)`, `min_val <= max_val`, `isfinite(step)`,
 * `step > 0.0`, and `0 <= decimals <= 15`; otherwise returns `LNV_ERR_INVALID_ARGUMENT` without
 * mutating state. Re-clamps current value to `[min_val, max_val]` without dispatching `onChange`.
 * @thread ui-thread
 * @ownership Borrows `ui`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE, or
 *         LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_spin_box_set_range(LnvUi *ui, LnvNode node,
                                         double min_val, double max_val,
                                         double step, int32_t decimals);

/* ==== Read-Only RichText (RFC-0023 §8.2) ===================================================== */

#define LNV_RICH_TEXT_MAX_SPANS 65536u
#define LNV_RICH_TEXT_MAX_BYTES LNV_UI_MAX_STRING_BYTES

typedef uint32_t LnvRichTextStyleFlags;
#define LNV_RICH_TEXT_BOLD          0x1u
#define LNV_RICH_TEXT_ITALIC        0x2u
#define LNV_RICH_TEXT_UNDERLINE     0x4u
#define LNV_RICH_TEXT_STRIKETHROUGH 0x8u
#define LNV_RICH_TEXT_CUSTOM_COLOR  0x10u

typedef struct LnvRichTextSpan {
    const char *text_utf8;          /* valid UTF-8; NULL allowed only when text_len == 0 */
    uint32_t text_len;              /* byte length (0 -> empty span) */
    LnvRichTextStyleFlags style;
    LnvColor8 color;                /* used when LNV_RICH_TEXT_CUSTOM_COLOR is set */
    float font_scale;               /* NaN or <= 0.0f -> 1.0f; clamped to [0.1f, 16.0f] */
    uint64_t link_id;               /* 0 = plain text; non-zero = focusable/clickable link */
} LnvRichTextSpan;

typedef void (*LnvRichTextLinkFn)(void *user, LnvUi *ui, LnvNode node, uint64_t link_id);

/**
 * Replace the RichText node's content with a deep copy of `spans[0..count-1]`.
 * Validates UTF-8 and enforces span/byte limits atomically before mutating state.
 * Passing `(ui, node, NULL, 0)` clears the content.
 * @thread ui-thread
 * @ownership Copies all span text and metadata into ui-owned storage; caller retains ownership of `spans`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, LNV_ERR_PRECONDITION (layout/draw),
 *         LNV_ERR_STALE_HANDLE, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_rich_text_set_spans(LnvUi *ui, LnvNode node,
                                          const LnvRichTextSpan *spans, uint32_t count);

/**
 * Set or clear the callback invoked when a link span (`link_id != 0`) is clicked or activated via Enter.
 * Callback obeys UI reentry rules (may destroy node or mutate spans).
 * @thread ui-thread
 * @ownership Borrows `ui` and `user` (`user` must outlive callback registration or be cleared with `fn=NULL`).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE, or
 *         LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_rich_text_set_link_callback(LnvUi *ui, LnvNode node,
                                                  LnvRichTextLinkFn fn, void *user);

/**
 * Copy concatenated plain UTF-8 text into caller buffer (NUL-terminated when `buf_cap > 0`).
 * Copies up to `min(total, buf_cap - 1)` bytes rounded down to a UTF-8 codepoint boundary, writes
 * the actual copied byte count (excluding NUL) into `*out_len`, and returns `LNV_ERR_LIMIT_EXCEEDED`
 * when truncated (including `buf_cap == 0`, which writes `0`).
 * @thread ui-thread
 * @ownership Borrows `ui`; writes into caller-owned `out_buf` and `*out_len`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_LIMIT_EXCEEDED,
 *         or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_rich_text_get_plain_text(const LnvUi *ui, LnvNode node,
                                               char *out_buf, size_t buf_cap, size_t *out_len);

/* ==== TreeView & LnvTreeModel (RFC-0023 §2.4) ================================================ */

#define LNV_TREE_ROOT_ID          0ull
#define LNV_TREE_MAX_DEPTH        256u
#define LNV_TREE_MAX_VISIBLE_ROWS 10000000u

#define LNV_TREE_CHANGE_RESET           0u
#define LNV_TREE_CHANGE_CHILDREN_INSERT 1u
#define LNV_TREE_CHANGE_CHILDREN_REMOVE 2u
#define LNV_TREE_CHANGE_NODE_UPDATE     3u

typedef struct LnvTreeModel LnvTreeModel;

typedef struct LnvTreeChange {
    uint32_t kind;
    uint64_t parent_id;
    uint32_t index;
    uint32_t count;
} LnvTreeChange;

typedef void (*LnvTreeModelChangedFn)(void *user, const LnvTreeChange *change);

/**
 * What a tree asks its model, at any time on the thread of the UI, also during the layout.
 * Query callbacks (`child_count`, `child_id`, `has_children`, `item_view_type`) must not mutate the model or emit change
 * notifications; defer model changes to an event handler or the next update.
 * `subscribe`: as in LnvListModelVtbl, call `fn` only when something has really changed; a tree whose model does so
 * each time it is asked logs a warning once.
 * @stability experimental
 */
typedef struct LnvTreeModelVtbl {
    uint32_t size;
    uint32_t (*child_count)(const LnvTreeModel *model, uint64_t parent_id);
    uint64_t (*child_id)(const LnvTreeModel *model, uint64_t parent_id, uint32_t child_index);
    bool (*has_children)(const LnvTreeModel *model, uint64_t node_id);
    uint32_t (*item_view_type)(const LnvTreeModel *model, uint64_t node_id);
    LnvResult (*subscribe)(LnvTreeModel *model, LnvTreeModelChangedFn fn, void *user, uint64_t *out_token);
    void (*unsubscribe)(LnvTreeModel *model, uint64_t token);
} LnvTreeModelVtbl;

/** @thread any-thread @ownership None. @return A zeroed LnvTreeModelVtbl with `size` set. @stability experimental */
LNV_INLINE LnvTreeModelVtbl lnv_tree_model_vtbl_default(void)
{
    LnvTreeModelVtbl d;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    return d;
}

struct LnvTreeModel {
    const LnvTreeModelVtbl *vtbl;
};

/**
 * Item factory and binding delegate for `TreeView` (RFC-0023 §2.4).
 *
 * `TreeView` draws its own expand/collapse chevron arrows and indentation per `depth`; do not add
 * `[+]`/`[-]` text prefixes inside bound item labels. Row height is controlled by `LNV_PROP_ITEM_EXTENT`
 * (default 28 DIP), not `LNV_PROP_ROW_HEIGHT`.
 * Events: `onSelectionChange` passes `LnvListSelectionEventArgs` (`primary_index` = flattened visible
 * row index or `LNV_LIST_NO_INDEX`); `onItemActivate` (Enter) passes `LnvListItemEventArgs` (`index` =
 * flattened visible row index, `key` = `node_id`).
 * Errors of `create_item` are treated as those of `LnvListViewDelegate`. If the memory runs out while the model is read again,
 * lnv_ui_update returns LNV_ERR_OUT_OF_MEMORY as well, the rows stay as they were, and the next update reads it once more.
 * Delegate callbacks (`create_item`, `bind_item`, `unbind_item`) must not mutate the model or emit change notifications;
 * defer model changes to an event handler or the next update.
 */
typedef struct LnvTreeViewDelegate {
    uint32_t size;
    LnvResult (*create_item)(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out_node);
    void (*bind_item)(LnvUi *ui, LnvNode item_node, const LnvTreeModel *model,
                      uint64_t node_id, uint32_t depth, bool expanded, bool has_children, void *user);
    void (*unbind_item)(LnvUi *ui, LnvNode item_node, uint64_t node_id, void *user);
    void *user;
} LnvTreeViewDelegate;

LNV_INLINE LnvTreeViewDelegate lnv_tree_view_delegate_default(void)
{
    LnvTreeViewDelegate d;
    d.size = (uint32_t)sizeof(LnvTreeViewDelegate);
    d.create_item = NULL;
    d.bind_item = NULL;
    d.unbind_item = NULL;
    d.user = NULL;
    return d;
}

/**
 * Attach or detach a hierarchical tree model (`NULL` clears).
 * @thread ui-thread
 * @ownership Borrows `ui` and `model` (`model` must outlive attachment or be cleared before destroy).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA (cycle or exceeds max depth), LNV_ERR_LIMIT_EXCEEDED (more
 *         than LNV_TREE_MAX_VISIBLE_ROWS visible nodes), LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE (also if
 *         the application destroyed `tree_view` in something that this called), LNV_ERR_OUT_OF_MEMORY, or
 *         LNV_ERR_WRONG_THREAD. If `subscribe` fails, the model before stays; if reading the nodes fails, `model` is
 *         attached: the tree shows what is right of it, or the first LNV_TREE_MAX_VISIBLE_ROWS nodes, and without memory it
 *         is read again at the next update.
 * @stability experimental
 */
LNV_API LnvResult lnv_tree_view_set_model(LnvUi *ui, LnvNode tree_view, LnvTreeModel *model);

/**
 * Set or clear the item recycling delegate (`NULL` clears).
 * @thread ui-thread
 * @ownership Borrows `ui` and copies `delegate` struct; caller retains ownership of `delegate->user`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE (also if the
 *         application destroyed `tree_view` in something that this called), or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_tree_view_set_delegate(LnvUi *ui, LnvNode tree_view, const LnvTreeViewDelegate *delegate);

/**
 * Expand `node_id` in `tree_view`, incrementally splicing its visible descendants (cycle-safe).
 * @thread ui-thread
 * @ownership Borrows `ui`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, LNV_ERR_LIMIT_EXCEEDED (more than
 *         LNV_TREE_MAX_VISIBLE_ROWS nodes would be visible), LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE (also
 *         if the application destroyed `tree_view` in something that this called), LNV_ERR_OUT_OF_MEMORY, or
 *         LNV_ERR_WRONG_THREAD. After an error `node_id` is as it was.
 * @stability experimental
 */
LNV_API LnvResult lnv_tree_view_expand(LnvUi *ui, LnvNode tree_view, uint64_t node_id);

/**
 * Collapse `node_id` in `tree_view`, incrementally removing its visible descendants.
 * @thread ui-thread
 * @ownership Borrows `ui`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE (also if the
 *         application destroyed `tree_view` in something that this called), or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_tree_view_collapse(LnvUi *ui, LnvNode tree_view, uint64_t node_id);

/**
 * Query whether `node_id` is currently expanded in `tree_view`.
 * @thread ui-thread
 * @ownership Borrows `ui`; writes `*out_expanded`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_tree_view_is_expanded(const LnvUi *ui, LnvNode tree_view, uint64_t node_id,
                                            bool *out_expanded);

/**
 * Query the current flattened visible row count in `tree_view`.
 * @thread ui-thread
 * @ownership Borrows `ui`; writes `*out_count`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE (also if the application destroyed `tree_view` in
 *         something that this called), LNV_ERR_OUT_OF_MEMORY (the model has changed and could not be read), or
 *         LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_tree_view_visible_count(const LnvUi *ui, LnvNode tree_view, uint32_t *out_count);

/**
 * Read visible row `visible_index` node ID and depth.
 * @thread ui-thread
 * @ownership Borrows `ui`; writes `*out_node_id` and optional `*out_depth`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_STALE_HANDLE (also if the application
 *         destroyed `tree_view` in something that this called), LNV_ERR_OUT_OF_MEMORY (the model has changed and could not be
 *         read), or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_tree_view_get_visible_node(const LnvUi *ui, LnvNode tree_view,
                                                 uint32_t visible_index, uint64_t *out_node_id,
                                                 uint32_t *out_depth);

/**
 * Select `node_id` in `tree_view` (0 clears selection when `clear_others` is true).
 * @thread ui-thread
 * @ownership Borrows `ui`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE (also if the
 *         application destroyed `tree_view` in something that this called), LNV_ERR_OUT_OF_MEMORY, or
 *         LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_tree_view_select_node(LnvUi *ui, LnvNode tree_view, uint64_t node_id, bool clear_others);

/**
 * Copy selected `node_id`s into caller buffer; `*out_total` receives total selected count.
 * @thread ui-thread
 * @ownership Borrows `ui`; writes into caller-owned `out_ids` and `*out_total`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_tree_view_get_selected(const LnvUi *ui, LnvNode tree_view,
                                             uint64_t *out_ids, uint32_t max_ids, uint32_t *out_total);

/* ==== TableView & Background Sort Contract (RFC-0023 §2.5) =================================== */

#define LNV_TABLE_MAX_COLUMNS 256u

typedef uint32_t LnvSortDirection;
#define LNV_SORT_NONE 0u
#define LNV_SORT_ASC  1u
#define LNV_SORT_DESC 2u

typedef struct LnvTableColumnDesc {
    uint32_t size;
    uint32_t column_id;
    const char *title_utf8;
    float width_dip;
    float min_width_dip;
    float max_width_dip; /* 0 = unlimited */
    bool resizable;
    bool sortable;
    bool hidden;
    LnvTextAlign align;
} LnvTableColumnDesc;

LNV_INLINE LnvTableColumnDesc lnv_table_column_desc_default(void)
{
    LnvTableColumnDesc d;
    d.size = (uint32_t)sizeof(LnvTableColumnDesc);
    d.column_id = 0u;
    d.title_utf8 = NULL;
    d.width_dip = 120.0f;
    d.min_width_dip = 32.0f;
    d.max_width_dip = 0.0f;
    d.resizable = true;
    d.sortable = false;
    d.hidden = false;
    d.align = LNV_TEXT_ALIGN_START;
    return d;
}

/**
 * Cell factory and binding delegate for `TableView`. Errors of `create_cell` are treated as those of `LnvListViewDelegate`.
 * Delegate callbacks (`create_cell`, `bind_cell`, `unbind_cell`) must not mutate the model or emit change notifications;
 * defer model changes to an event handler or the next update.
 */
typedef struct LnvTableCellDelegate {
    uint32_t size;
    LnvResult (*create_cell)(LnvUi *ui, uint32_t column_id, void *user, LnvNode *out_node);
    void (*bind_cell)(LnvUi *ui, LnvNode cell_node, const LnvListModel *model,
                      uint32_t row_index, uint32_t column_id, void *user);
    void (*unbind_cell)(LnvUi *ui, LnvNode cell_node, uint32_t column_id, void *user);
    void *user;
} LnvTableCellDelegate;

LNV_INLINE LnvTableCellDelegate lnv_table_cell_delegate_default(void)
{
    LnvTableCellDelegate d;
    d.size = (uint32_t)sizeof(LnvTableCellDelegate);
    d.create_cell = NULL;
    d.bind_cell = NULL;
    d.unbind_cell = NULL;
    d.user = NULL;
    return d;
}

typedef struct LnvTableSortRequestArgs {
    uint32_t column_id;
    LnvSortDirection direction;
    uint64_t sort_epoch;
} LnvTableSortRequestArgs;

typedef int (*LnvTableSortCmpFn)(uint32_t a_row, uint32_t b_row, void *user);
typedef void (*LnvTableSortDoneFn)(void *user, LnvResult status, uint64_t expected_epoch);

typedef struct LnvTableColumnState {
    uint32_t size;       /* = sizeof(LnvTableColumnState) */
    uint32_t column_id;
    float width_dip;
    bool hidden;
} LnvTableColumnState;

LNV_INLINE LnvTableColumnState lnv_table_column_state_default(void)
{
    LnvTableColumnState s;
    s.size = (uint32_t)sizeof(LnvTableColumnState);
    s.column_id = 0u;
    s.width_dip = 120.0f;
    s.hidden = false;
    return s;
}

/**
 * Replace column definitions on `table_view` (validates unique `column_id` and width bounds atomically;
 * titles longer than `LNV_TABLE_MAX_TITLE_BYTES` are truncated on code-point boundaries).
 * @thread ui-thread
 * @ownership Borrows `ui` and copies `columns[0..count-1]`; caller retains ownership.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OVERFLOW, LNV_ERR_PRECONDITION
 *         (layout/draw), LNV_ERR_STALE_HANDLE (also if the application destroyed `table_view` in something that this
 *         called), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_table_view_set_columns(LnvUi *ui, LnvNode table_view,
                                             const LnvTableColumnDesc *columns, uint32_t count);

/**
 * Query TableView column display order, widths, and visibility (RFC-0023 §11).
 * @thread ui-thread
 * @ownership Borrows `ui`; writes up to `max` entries to `out` and total column count to optional `*out_total`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_table_view_get_column_states(const LnvUi *ui, LnvNode node,
                                                   LnvTableColumnState *out, uint32_t max,
                                                   uint32_t *out_total);

/**
 * Update TableView column display order, widths, and visibility atomically (RFC-0023 §11).
 * Unknown column IDs are ignored; omitted existing columns stay in their prior relative order
 * after the listed columns. On validation or allocation failure, existing state is unchanged.
 * @thread ui-thread
 * @ownership Borrows `ui` and `states`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE (also if the
 *         application destroyed `node` in something that this called), LNV_ERR_OUT_OF_MEMORY, or
 *         LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_table_view_set_column_states(LnvUi *ui, LnvNode node,
                                                   const LnvTableColumnState *states, uint32_t count);

/**
 * Attach or detach the underlying `LnvListModel` row source (`NULL` clears).
 * Model query callbacks must not mutate the model or emit change notifications; defer model changes to an event handler
 * or the next update.
 * @thread ui-thread
 * @ownership Borrows `ui` and `model`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE (also if the
 *         application destroyed `table_view` in something that this called), or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_table_view_set_model(LnvUi *ui, LnvNode table_view, LnvListModel *model);

/**
 * Set or clear the cell recycling delegate (`NULL` clears). The old one gets all its cells back in `unbind_cell` before this
 * returns, and is not used any more afterwards.
 * @thread ui-thread
 * @ownership Borrows `ui` and copies `delegate`; caller retains `delegate->user`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw, or called from `unbind_cell` of the same table),
 *         LNV_ERR_STALE_HANDLE (also if the application destroyed `table_view` in something that this called), or
 *         LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_table_view_set_delegate(LnvUi *ui, LnvNode table_view,
                                              const LnvTableCellDelegate *delegate);

/**
 * Request an asynchronous sort for `column_id` in `dir`, incrementing `sort_epoch` and raising
 * `LNV_UI_EVENT_SORT_REQUEST` (`LnvTableSortRequestArgs`) without blocking the UI thread.
 * Async sort workflow (RFC-0023 §2.5): handle `onSortRequest`, run `lnv_table_sort_index_async()`
 * off the UI thread (pass `LNV_CONTEXT_JOB_THREADS` on `LnvContextDesc` if no custom executor is
 * supplied), then post back to the UI thread and call `lnv_table_view_commit_sort()` with the same
 * `sort_epoch` (stale epochs are safely ignored).
 * @thread ui-thread
 * @ownership Borrows `ui`; writes optional `*out_sort_epoch`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION (layout/draw),
 *         LNV_ERR_STALE_HANDLE (also if the application destroyed `table_view` in something that this called), or
 *         LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_table_view_request_sort(LnvUi *ui, LnvNode table_view,
                                              uint32_t column_id, LnvSortDirection dir,
                                              uint64_t *out_sort_epoch);

/**
 * Commit a completed background sort result if `sort_epoch` matches the latest requested epoch.
 * Stale epochs are ignored cleanly (`LNV_OK` returned, `*out_committed = false`); the same if the model has been replaced in
 * something that this called.
 * @thread ui-thread
 * @ownership Borrows `ui`; writes optional `*out_committed`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE (also if the
 *         application destroyed `table_view` in something that this called), or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_table_view_commit_sort(LnvUi *ui, LnvNode table_view,
                                             uint64_t sort_epoch, uint32_t column_id,
                                             LnvSortDirection dir, bool *out_committed);

/**
 * Query active/pending sort state on `table_view`.
 * @thread ui-thread
 * @ownership Borrows `ui`; writes optional outputs.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_table_view_get_sort_state(const LnvUi *ui, LnvNode table_view,
                                                uint32_t *out_column_id, LnvSortDirection *out_dir,
                                                uint64_t *out_epoch, bool *out_pending);

/**
 * Select or clear rows on `table_view`.
 * @thread ui-thread
 * @ownership Borrows `ui`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE (also if the
 *         application destroyed `table_view` in something that this called), LNV_ERR_OUT_OF_MEMORY, or
 *         LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_table_view_set_selected_row(LnvUi *ui, LnvNode table_view,
                                                  uint32_t row_index, bool clear_others);

/**
 * Copy selected row indices into caller buffer; `*out_total` receives total selected count.
 * @thread ui-thread
 * @ownership Borrows `ui`; writes into caller-owned `out_rows` and `*out_total`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE (also if the application destroyed `table_view` in
 *         something that this called), or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_table_view_get_selected_rows(const LnvUi *ui, LnvNode table_view,
                                                   uint32_t *out_rows, uint32_t max_rows,
                                                   uint32_t *out_total);

/**
 * Sort `indices[0..count-1]` off the UI thread via `executor` using stable merge sort with
 * cooperative cancellation (`*cancel_epoch != expected_epoch`).
 * Calls `on_done` on the worker when finished or cancelled (`LNV_ERR_PRECONDITION`).
 * Passing `NULL` for `allocator` falls back to `lnv_default_allocator()`.
 * @thread any
 * @ownership Borrows `executor`, `allocator` (must be thread-safe and outlive the job), `indices`,
 *            `scratch` (must have `count` elements), `cancel_epoch`, and `user` until `on_done`
 *            returns or `lnv_job_group_wait` completes.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, or submission error from `executor`.
 * @stability experimental
 */
LNV_API LnvResult lnv_table_sort_index_async(const LnvJobExecutor *executor, LnvJobGroup *group,
                                             const LnvAllocator *allocator,
                                             uint32_t *indices, uint32_t *scratch, uint32_t count,
                                             LnvTableSortCmpFn cmp, void *cmp_user,
                                             const LnvAtomicU64 *cancel_epoch, uint64_t expected_epoch,
                                             LnvTableSortDoneFn on_done, void *done_user);

/* ==== PropertyGrid & LnvPropertySource (RFC-0023 §2.6) ======================================= */

typedef struct LnvPropertySource LnvPropertySource;

typedef struct LnvPropertyEntry {
    uint32_t size;                 /* = sizeof(LnvPropertyEntry) */
    uint32_t id;
    const char *group_utf8;        /* NULL = default group */
    const char *name_utf8;
    const char *display_name_utf8; /* optional; NULL uses name_utf8 */
    const char *description_utf8;  /* optional tooltip / accessible description */
    LnvValueType type;
    bool read_only;
    float min_value;
    float max_value;
    float step;
    const char *const *enum_names;
    uint32_t enum_count;
} LnvPropertyEntry;

LNV_INLINE LnvPropertyEntry lnv_property_entry_default(void)
{
    LnvPropertyEntry e;
    e.size = (uint32_t)sizeof(LnvPropertyEntry);
    e.id = 0u;
    e.group_utf8 = NULL;
    e.name_utf8 = NULL;
    e.display_name_utf8 = NULL;
    e.description_utf8 = NULL;
    e.type = LNV_VALUE_NONE;
    e.read_only = false;
    e.min_value = 0.0f;
    e.max_value = 0.0f;
    e.step = 0.0f;
    e.enum_names = NULL;
    e.enum_count = 0u;
    return e;
}

/**
 * Property source vtable for `PropertyGrid` (RFC-0023 §2.6).
 *
 * String lifetime: `PropertyGrid` stores `LnvPropertyEntry` pointers returned by `describe()`
 * without copying them; those strings must remain valid until the next `lnv_property_grid_refresh()`,
 * `set_source(..., NULL)`, or grid destruction. Strings returned inside `LnvValue` by `get_value()`
 * are read synchronously during layout/draw/query and must remain valid until the next UI call or
 * mutation on the owner thread.
 */
typedef struct LnvPropertySourceVtbl {
    uint32_t size;
    uint32_t (*count)(const LnvPropertySource *src);
    LnvResult (*describe)(const LnvPropertySource *src, uint32_t index, LnvPropertyEntry *out_entry);
    LnvResult (*get_value)(const LnvPropertySource *src, uint32_t prop_id, LnvValue *out_val);
    LnvResult (*set_value)(LnvPropertySource *src, uint32_t prop_id, const LnvValue *val);
} LnvPropertySourceVtbl;

/** @thread any-thread @ownership None. @return A zeroed LnvPropertySourceVtbl with `size` set. @stability experimental */
LNV_INLINE LnvPropertySourceVtbl lnv_property_source_vtbl_default(void)
{
    LnvPropertySourceVtbl d;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    return d;
}

struct LnvPropertySource {
    const LnvPropertySourceVtbl *vtbl;
};

/**
 * Attach or detach a metadata-driven property source (`NULL` clears).
 * @thread ui-thread
 * @ownership Borrows `ui` and `source` (`source` must outlive attachment or be cleared before destroy).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE (also if the
 *         application destroyed `property_grid` in something that this called), LNV_ERR_OUT_OF_MEMORY, or
 *         LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_property_grid_set_source(LnvUi *ui, LnvNode property_grid, LnvPropertySource *source);

/**
 * Rebuild visible rows from the attached property source and active filter.
 * @thread ui-thread
 * @ownership Borrows `ui`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_STALE_HANDLE (also if the
 *         application destroyed `property_grid` in something that this called), LNV_ERR_OUT_OF_MEMORY, or
 *         LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_property_grid_refresh(LnvUi *ui, LnvNode property_grid);

/**
 * Query the number of visible rows (group headers + filtered property rows).
 * @thread ui-thread
 * @ownership Borrows `ui`; writes `*out_count`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE (also if the application destroyed `property_grid`
 *         in something that this called), or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_property_grid_visible_count(const LnvUi *ui, LnvNode property_grid, uint32_t *out_count);

/**
 * Inspect a visible row in `property_grid` (group header or property entry).
 * @thread ui-thread
 * @ownership Borrows `ui`; writes `*out_entry` and optional `*out_is_group_header`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_STALE_HANDLE (also if the application
 *         destroyed `property_grid` in something that this called), or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_property_grid_get_visible_entry(const LnvUi *ui, LnvNode property_grid,
                                                      uint32_t visible_index,
                                                      LnvPropertyEntry *out_entry,
                                                      bool *out_is_group_header);

/**
 * Toggle collapsed/expanded state of `group_utf8` in `property_grid`.
 * @thread ui-thread
 * @ownership Borrows `ui` and `group_utf8`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION (layout/draw),
 *         LNV_ERR_STALE_HANDLE (also if the application destroyed `property_grid` in something that this called),
 *         LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_property_grid_toggle_group(LnvUi *ui, LnvNode property_grid, const char *group_utf8);

/**
 * Edit property `prop_id` through `property_grid`, validating read-only/range and raising `onPropertyChange`.
 * @thread ui-thread
 * @ownership Borrows `ui` and `val`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_UNSUPPORTED, LNV_ERR_PRECONDITION
 *         (layout/draw), LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD. LNV_OK says that the work was done: an event
 *         handler may have destroyed `property_grid` since.
 * @stability experimental
 */
LNV_API LnvResult lnv_property_grid_set_value(LnvUi *ui, LnvNode property_grid,
                                              uint32_t prop_id, const LnvValue *val);

/**
 * Create a built-in `LnvPropertySource` reflecting `target`'s `metagen`-registered UI properties.
 * @thread ui-thread
 * @ownership Borrows `ui`; caller owns `*out_source` and must free it via `lnv_property_source_destroy`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_property_source_from_ui_node(LnvUi *ui, LnvNode target, LnvPropertySource **out_source);

/**
 * Destroy a property source created by `lnv_property_source_from_ui_node` (NULL-safe).
 * @thread ui-thread
 * @ownership Transfers ownership of `source` back to Lunivect for destruction.
 * @return None.
 * @stability experimental
 */
LNV_API void lnv_property_source_destroy(LnvPropertySource *source);

/* ==== DockSpace (RFC-0023 §2.7, Steps 1–3: layout tree, JSON save/load & floating windows) ==== */

#define LNV_DOCK_MAX_JSON_BYTES     (256u * 1024u)
#define LNV_DOCK_MAX_DEPTH          32u
#define LNV_DOCK_MAX_NODES          1024u
#define LNV_DOCK_MAX_PANELS         256u
#define LNV_DOCK_MAX_FLOATING       32u
#define LNV_DOCK_MAX_PANEL_ID_BYTES 128u
#define LNV_DOCK_MAX_TITLE_BYTES    256u

typedef uint32_t LnvDockDropZone;
#define LNV_DOCK_DROP_CENTER 0u
#define LNV_DOCK_DROP_LEFT   1u
#define LNV_DOCK_DROP_RIGHT  2u
#define LNV_DOCK_DROP_TOP    3u
#define LNV_DOCK_DROP_BOTTOM 4u

typedef struct LnvDockEventArgs {
    const char *panel_id;   /* Valid only synchronously during event dispatch; do not cache pointer */
} LnvDockEventArgs;

typedef struct LnvDockPanelDesc {
    uint32_t size;
    const char *panel_id;   /* Unique stable UTF-8 identifier (1..128 bytes, no NUL/control chars) */
    const char *title_utf8; /* Optional UTF-8 title (0..256 bytes; NULL falls back to panel_id) */
    LnvNode content;        /* Detached content subtree in the same LnvUi; ownership moves on LNV_OK */
    float min_width_dip;
    float min_height_dip;
    bool closable;
    bool floatable;
    /* Tail extensions (RFC-0028 §8.1–8.2, §8.5, read via LNV_DESC_HAS; @stability experimental). */
    bool pinned;
    bool dirty;
    const char *icon_name;  /* Optional icon name (<= LNV_UI_MAX_ICON_NAME_BYTES; NULL = none) */
} LnvDockPanelDesc;

LNV_INLINE LnvDockPanelDesc lnv_dock_panel_desc_default(void)
{
    LnvDockPanelDesc d;
    d.size = (uint32_t)sizeof(LnvDockPanelDesc);
    d.panel_id = NULL;
    d.title_utf8 = NULL;
    d.content.id = 0u;
    d.min_width_dip = 120.0f;
    d.min_height_dip = 80.0f;
    d.closable = true;
    d.floatable = true;
    d.pinned = false;
    d.dirty = false;
    d.icon_name = NULL;
    return d;
}

/**
 * Add a panel to `dock` relative to `anchor_panel_id` (`NULL` targets the default center group, or
 * creates the first group when empty). Rejects self-anchor by UTF-8 bytes, invalid `zone`, non-finite
 * `split_ratio` (finite values clamp to [0.05, 0.95], specifying the fraction of space given to
 * the newly added panel), duplicate `panel_id`, or unknown non-NULL anchor.
 * @thread ui-thread
 * @ownership Borrows `ui`, `desc`, and `anchor_panel_id`. Deep-copies `panel_id` and `title_utf8` and
 *            takes ownership of `desc->content` ONLY when returning `LNV_OK`; on failure `desc->content`
 *            remains caller-owned and workspace state is unchanged.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, LNV_ERR_ALREADY_EXISTS, LNV_ERR_NOT_FOUND,
 *         LNV_ERR_PRECONDITION, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY, or
 *         LNV_ERR_WRONG_THREAD. LNV_OK says that the work was done: an event handler may have destroyed `dock` since.
 * @stability experimental
 */
LNV_API LnvResult lnv_dock_space_add_panel(LnvUi *ui, LnvNode dock, const LnvDockPanelDesc *desc,
                                           const char *anchor_panel_id, LnvDockDropZone zone,
                                           float split_ratio);

/**
 * Remove the panel identified by `panel_id` from `dock`, collapsing empty groups/splits and
 * destroying its owned content subtree. Safe to call reentrantly from DockSpace event callbacks;
 * returns `LNV_ERR_PRECONDITION` without mutating state if called during layout or draw.
 * @thread ui-thread
 * @ownership Borrows `ui` and `panel_id`; destroys the panel's owned content subtree.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION, LNV_ERR_STALE_HANDLE, or
 *         LNV_ERR_WRONG_THREAD. LNV_OK says that the work was done: an event handler may have destroyed `dock` since.
 * @stability experimental
 */
LNV_API LnvResult lnv_dock_space_remove_panel(LnvUi *ui, LnvNode dock, const char *panel_id);

/**
 * Make `panel_id` the active tab in its group and the active panel of `dock`.
 * Returns `LNV_ERR_PRECONDITION` without mutating state if called during layout or draw.
 * @thread ui-thread
 * @ownership Borrows `ui` and `panel_id`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION, LNV_ERR_STALE_HANDLE, or
 *         LNV_ERR_WRONG_THREAD. LNV_OK says that the work was done: an event handler may have destroyed `dock` since.
 * @stability experimental
 */
LNV_API LnvResult lnv_dock_space_activate_panel(LnvUi *ui, LnvNode dock, const char *panel_id);

/**
 * Detach an existing panel `panel_id` from `dock` into a floating secondary viewport window
 * (RFC-0023 §§2.7–2.7.1). `placement_hint` specifies the optional position (`x`/`y` in RFC-0026
 * virtual desktop coordinates, may be negative; ignored on platforms without global positioning
 * such as Wayland) and initial size (`w`/`h` in DIP; 0 uses default 320x240 DIP / panel minimum;
 * finite non-negative values are normalized to `[64, 16384]` DIP before host window creation). If
 * `allowFloating` is false or the panel's `floatable` is false, returns `LNV_ERR_PRECONDITION`. If
 * the host does not provide `create_floating_window` or rejects floating window creation, returns
 * `LNV_ERR_UNSUPPORTED` (or the host error) and keeps the panel docked unchanged.
 * @thread ui-thread
 * @ownership Borrows `ui` and `panel_id`; the panel content subtree remains in `ui`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION, LNV_ERR_UNSUPPORTED,
 *         LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD. LNV_OK says
 *         that the work was done: an event handler may have destroyed `dock` since.
 * @stability experimental
 */
LNV_API LnvResult lnv_dock_space_float_panel(LnvUi *ui, LnvNode dock, const char *panel_id,
                                             LnvRect placement_hint);

/**
 * Re-dock an existing docked or floating panel `panel_id` relative to `anchor_panel_id` (`NULL`
 * targets the default center group, or creates the first group when the main dock tree is empty).
 * `split_ratio` specifies the fraction of space given to `panel_id` (finite values clamp to [0.05, 0.95]).
 * When re-docking a floating panel, destroys its secondary viewport and host floating window.
 * Preserves existing layout atomically on any validation, precondition, or allocation failure.
 * @thread ui-thread
 * @ownership Borrows `ui`, `panel_id`, and `anchor_panel_id`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION, LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD. LNV_OK says that the work was done:
 *         an event handler may have destroyed `dock` since.
 * @stability experimental
 */
LNV_API LnvResult lnv_dock_space_dock_panel(LnvUi *ui, LnvNode dock, const char *panel_id,
                                            const char *anchor_panel_id, LnvDockDropZone zone,
                                            float split_ratio);

/**
 * Query whether `panel_id` in `dock` is currently floating in a secondary viewport window
 * (RFC-0023 §2.7). Safe to call during layout or draw (read-only).
 * @thread ui-thread
 * @ownership Borrows `ui` and `panel_id`; writes `*out_floating`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_STALE_HANDLE,
 *         or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_dock_space_is_floating(const LnvUi *ui, LnvNode dock, const char *panel_id,
                                             bool *out_floating);

/**
 * Pin or unpin `panel_id` in `dock` (RFC-0028 §8.2). Pinned panels appear first in their tab group
 * (LTR left / RTL right) in stable index order, show a non-clickable pin indicator, and suppress
 * user close requests (close button, middle-click, Ctrl+W, Delete, accessibility close) while
 * leaving programmatic `lnv_dock_space_remove_panel` unaffected.
 * Returns `LNV_ERR_PRECONDITION` without mutating state if called during layout or draw.
 * @thread ui-thread
 * @ownership Borrows `ui` and `panel_id`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION,
 *         LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_dock_space_set_panel_pinned(LnvUi *ui, LnvNode dock, const char *panel_id,
                                                  bool pinned);

/**
 * Query whether `panel_id` in `dock` is pinned (RFC-0028 §8.2). Safe to call during layout or draw.
 * @thread ui-thread
 * @ownership Borrows `ui` and `panel_id`; writes `*out_pinned`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_STALE_HANDLE,
 *         or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_dock_space_is_panel_pinned(const LnvUi *ui, LnvNode dock, const char *panel_id,
                                                 bool *out_pinned);

/**
 * Mark or unmark `panel_id` in `dock` as having unsaved changes (RFC-0028 §8.1). Dirty panels
 * display a dot indicator (switching to a close icon on hover/focus/press when closable and not
 * pinned) and expose the modified description to assistive technology. Not persisted in layout JSON.
 * Returns `LNV_ERR_PRECONDITION` without mutating state if called during layout or draw.
 * @thread ui-thread
 * @ownership Borrows `ui` and `panel_id`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION,
 *         LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_dock_space_set_panel_dirty(LnvUi *ui, LnvNode dock, const char *panel_id,
                                                 bool dirty);

/**
 * Query whether `panel_id` in `dock` is marked dirty (RFC-0028 §8.1). Safe to call during layout or draw.
 * @thread ui-thread
 * @ownership Borrows `ui` and `panel_id`; writes `*out_dirty`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_STALE_HANDLE,
 *         or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_dock_space_is_panel_dirty(const LnvUi *ui, LnvNode dock, const char *panel_id,
                                                bool *out_dirty);

/**
 * Update the display title of `panel_id` in `dock` (RFC-0028 §8.5). Passing `NULL` or `""` clears the
 * custom title so the tab displays `panel_id` (and `lnv_dock_space_panel_title` returns `""`, length 0).
 * Limits match `LnvDockPanelDesc::title_utf8` (`<= LNV_DOCK_MAX_TITLE_BYTES` valid UTF-8). Re-lays out
 * the tab bar, updates the floating window title if floating, and notifies assistive technology. Titles
 * are not persisted in layout JSON. Returns `LNV_ERR_PRECONDITION` during layout or draw.
 * @thread ui-thread
 * @ownership Borrows `ui`, `panel_id`, and `title_utf8` (deep-copied on `LNV_OK`; unchanged on failure).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, LNV_ERR_NOT_FOUND,
 *         LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_PRECONDITION, LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY,
 *         or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_dock_space_set_panel_title(LnvUi *ui, LnvNode dock, const char *panel_id,
                                                 const char *title_utf8);

/**
 * Copy the explicit UTF-8 title of `panel_id` in `dock` into `out_buf` (RFC-0028 §8.5). When no custom
 * title is set (`NULL` or `""`), writes `""` with length `0`. Uses the same UTF-8-boundary truncation
 * and `LNV_ERR_LIMIT_EXCEEDED` contract as `lnv_dock_space_active_panel`. Safe to call during layout or draw.
 * @thread ui-thread
 * @ownership Borrows `ui` and `panel_id`; writes caller buffer `out_buf` and optional `*out_len`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_dock_space_panel_title(const LnvUi *ui, LnvNode dock, const char *panel_id,
                                             char *out_buf, size_t buf_cap, size_t *out_len);

/**
 * Set or clear (`NULL` / `""`) the leading tab icon name of `panel_id` in `dock` (RFC-0028 §8.5).
 * Drawn before the tab title (hidden when the tab cannot fit the icon plus 24 DIP of text) and shown
 * in the `Ctrl+Tab` MRU switcher. Accepts valid UTF-8 up to `LNV_UI_MAX_ICON_NAME_BYTES` (128 bytes)
 * without control characters; unregistered names draw nothing while still reserving icon space.
 * Returns `LNV_ERR_PRECONDITION` during layout or draw.
 * @thread ui-thread
 * @ownership Borrows `ui`, `panel_id`, and `icon_name` (deep-copied on `LNV_OK`; unchanged on failure).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, LNV_ERR_NOT_FOUND,
 *         LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_PRECONDITION, LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY,
 *         or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_dock_space_set_panel_icon(LnvUi *ui, LnvNode dock, const char *panel_id,
                                                const char *icon_name);

/**
 * Query total number of registered panels in `dock`.
 * @thread ui-thread
 * @ownership Borrows `ui`; writes `*out_count`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_dock_space_panel_count(const LnvUi *ui, LnvNode dock, uint32_t *out_count);

/**
 * Copy the active panel's UTF-8 `panel_id` into `out_buf` (NUL-terminated when `buf_cap > 0`).
 * Copies up to `min(id_len, buf_cap - 1)` bytes rounded down to a UTF-8 codepoint boundary, writes
 * the actual copied byte count (excluding NUL) to `*out_len`, and returns `LNV_ERR_LIMIT_EXCEEDED`
 * when truncated (including `buf_cap == 0`, which writes `0`).
 * @thread ui-thread
 * @ownership Borrows `ui`; writes caller buffer `out_buf` and optional `*out_len`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_dock_space_active_panel(const LnvUi *ui, LnvNode dock,
                                              char *out_buf, size_t buf_cap, size_t *out_len);

/**
 * Serialize the current DockSpace layout tree to a versioned UTF-8 JSON document (`version: 1`,
 * including `"active"`, optional `"default_center"`, `"root"`, and `"floating"`) into `out_json`
 * (replacing its contents atomically on `LNV_OK`; leaving `out_json` unchanged on failure).
 * Each `TABS` group optionally writes `"pinned": [...]` for its pinned panel IDs (omitted when none
 * are pinned); `"panels"` stays in index order and `dirty` state is not persisted (RFC-0028 §8.2, §8.4).
 * For floating panels, `x`/`y` serialize the current effective viewport position in RFC-0026
 * virtual desktop coordinates (normalized to `[-32768, 32768]`; reported solely by `LnvApp` on
 * platforms with global window positioning, or preserving the last placement hint on Wayland/host)
 * and `w`/`h` serialize the effective size in DIP (normalized to `[64, 16384]` so every saved
 * layout can be reloaded cleanly; preserving the last non-zero size/position while minimized).
 * Safe to call during layout/draw (read-only).
 * @thread ui-thread
 * @ownership Borrows `ui` and `out_json`; writes UTF-8 JSON into caller-owned `out_json`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_dock_space_save_layout(const LnvUi *ui, LnvNode dock, LnvStrBuf *out_json);

/**
 * Parse and apply a versioned UTF-8 JSON layout document (`version: 1`) to `dock` atomically.
 * Enforces strict hard limits (`len <= LNV_DOCK_MAX_JSON_BYTES`, semantic layout-node depth
 * <= `LNV_DOCK_MAX_DEPTH` (32) with fixed JSON wrapper containers counted separately — +2 main tree,
 * +4 floating tree, independent JSON DOM depth cap 36 — layout nodes <= `LNV_DOCK_MAX_NODES`,
 * panels <= `LNV_DOCK_MAX_PANELS`, `panel_id` <= `LNV_DOCK_MAX_PANEL_ID_BYTES`), rejects malformed
 * JSON, unknown versions, NaN/Inf or out-of-range split ratios (`[0.05, 0.95]`), duplicate object
 * keys (including Unicode-escaped keys), and duplicate `panel_id` entries.
 * On any validation, precondition, limit, or allocation failure, existing workspace state is left
 * completely unchanged. Unknown panel IDs in JSON are ignored; optional `"pinned"` arrays on `TABS`
 * groups ignore IDs not listed in that group's `"panels"`, reject duplicates or malformed entries
 * with atomic rollback, and leave `dirty` flags untouched; older layouts without `"pinned"` unpin
 * panels cleanly. Registered panels absent from JSON
 * fall back into the preserved `"default_center"` group (or deterministically the first leaf when
 * omitted/missing, never losing or leaking content nodes). Existing floating viewports are torn
 * down cleanly when panels return to the docked tree.
 * Current scope (T5-UI-07 Step 3): optional `"floating"` entries in JSON are strictly validated
 * (finite `x`/`y` in `[-32768, 32768]` virtual desktop coordinates, `w`/`h` in `(0, 16384]` DIP,
 * schema/depth/uniqueness limits); unknown-only entries are ignored, single-panel registered
 * entries are restored as floating secondary viewports (reusing matching live floating windows and
 * staging new ones with full atomic rollback on host rejection, viewport cap, OOM, or re-entrancy;
 * off-screen positions are clamped by `LnvApp` into the nearest display's usable area), and
 * multi-panel nested floating containers return `LNV_ERR_UNSUPPORTED` without mutating state.
 * Returns `LNV_ERR_PRECONDITION` without mutating state if called during layout or draw, or when
 * floating restoration is requested while `allowFloating` or a target panel's `floatable` is false.
 * @thread ui-thread
 * @ownership Borrows `ui` and `json[0..len)`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_PRECONDITION,
 *         LNV_ERR_UNSUPPORTED, LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD, or a host error
 *         propagated from `create_floating_window`. LNV_OK says that the work was done: an event handler may have
 *         destroyed `dock` since.
 * @stability experimental
 */
LNV_API LnvResult lnv_dock_space_load_layout(LnvUi *ui, LnvNode dock, const char *json, size_t len);

LNV_EXTERN_C_END

#endif /* LUNIVECT_UI_PRO_H */
