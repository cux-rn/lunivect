/*
 * Lunivect Ext - umbrella registration entry point (RFC-0023 §12.1, T5-EXT-01).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/ext/ext.h"

LnvResult lnv_ext_register_all(LnvUi *ui)
{
    LnvContext *ctx;
    if (ui == NULL) return LNV_ERR_INVALID_ARGUMENT;
    ctx = lnv_ui_context(ui);
    if (ctx == NULL || lnv_context_check_thread(ctx) != LNV_OK) {
        return ctx != NULL
            ? lnv_context_fail(ctx, LNV_ERR_WRONG_THREAD, "lnv_ext_register_all: called from wrong thread")
            : LNV_ERR_WRONG_THREAD;
    }
    /* Individual T5-EXT-01 widget registrations (CodeEditor, TerminalView, TimelineView,
     * WaveformView, SpectrumView) will be invoked here as their PRs land. */
    return LNV_OK;
}
