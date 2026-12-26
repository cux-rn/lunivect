/*
 * LogView: a widget of an application, written with the public API only. It shows a log of any length.
 * SPDX-License-Identifier: MIT
 *
 *   log_view_register(ui)                                 once for each LnvUi
 *   lnv_node_create_by_name(ui, LOG_VIEW_CLASS, &node)    or { LogView; ... } in a layout
 *   log_view_set_source(ui, node, &source)
 *
 * Property: selectionColor (Color), besides those of ScrollArea.
 * Events: onSelectionChange (args: const LogViewRange *), onLineActivate (double click or Enter; args: const uint64_t *, the line).
 * Keys: Up, Down, Page Up, Page Down, Home, End, all with Shift; Ctrl+A, Ctrl+C (Command on Apple systems).
 */
#ifndef LOG_VIEW_H
#define LOG_VIEW_H

#include "lunivect/ui.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LOG_VIEW_CLASS "LogView"
#define LOG_VIEW_MAX_LINE 512u                       /* bytes of a line that are shown */
#define LOG_VIEW_MAX_COPY (1024u * 1024u)            /* Ctrl+C copies whole lines up to this many bytes */

/* The lines stay with the application, and only those in view are asked for. */
typedef struct LogViewSource {
    uint64_t count;                                  /* lines */
    /* Write line `line` to `buf` as UTF-8, at most `cap` bytes, and return its length. A line break in it is shown as a space. It
     * is called while the UI is drawn: do not change the UI in it, and do not wait. */
    size_t (*read)(void *user, uint64_t line, char *buf, size_t cap);
    void *user;
} LogViewSource;

typedef struct LogViewRange {
    uint64_t first, count;                           /* count 0: nothing is selected */
} LogViewRange;

LnvResult log_view_register(LnvUi *ui);
LnvResult log_view_set_source(LnvUi *ui, LnvNode node, const LogViewSource *source);  /* copied; selects nothing */
/* Lines have been added at the end. If the end is in view it stays in view. */
LnvResult log_view_set_count(LnvUi *ui, LnvNode node, uint64_t count);
LogViewRange log_view_selection(LnvUi *ui, LnvNode node);

#ifdef __cplusplus
}
#endif
#endif
