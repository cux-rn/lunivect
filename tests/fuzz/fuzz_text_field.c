/*
 * Fuzz target: TextField untrusted UTF-8 insertion, selection, clipboard paste, IME preedit,
 * deletion, and undo/redo invariant checking (T2-UI-02, AGENTS §4).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core.h"
#include "lunivect/text.h"
#include "lunivect/ui.h"
#include "../unit/test_synth_font.h"

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct FuzzTfHost {
    uint8_t clip[512];
    size_t clip_len;
} FuzzTfHost;

static LnvContext *g_fuzz_tf_ctx = NULL;
static LnvTextEngine *g_fuzz_tf_te = NULL;
static LnvFontCollection *g_fuzz_tf_fc = NULL;
static uint8_t *g_fuzz_tf_ttf = NULL;
static LnvUi *g_fuzz_tf_ui = NULL;
static FuzzTfHost g_fuzz_tf_host;
static int64_t g_fuzz_tf_time_ns = 16LL * LNV_NS_PER_MS;

static void fuzz_tf_noop_log(void *user, const LnvLogRecord *record)
{
    (void)user;
    (void)record;
}

static const LnvLogSink g_fuzz_tf_log = {fuzz_tf_noop_log, NULL, LNV_LOG_OFF};

static LnvResult fuzz_tf_set_clip(void *user, const char *utf8)
{
    FuzzTfHost *h = (FuzzTfHost *)user;
    size_t n = utf8 != NULL ? strlen(utf8) : 0u;
    if (n > sizeof(h->clip)) n = sizeof(h->clip);
    if (n > 0u) memcpy(h->clip, utf8, n);
    h->clip_len = n;
    return LNV_OK;
}

static LnvResult fuzz_tf_get_clip(void *user, LnvStrBuf *out)
{
    FuzzTfHost *h = (FuzzTfHost *)user;
    return lnv_strbuf_append(out, lnv_str_make((const char *)h->clip, h->clip_len));
}

static LnvResult fuzz_tf_set_ime(void *user, bool enabled, LnvRect caret)
{
    (void)user;
    (void)enabled;
    (void)caret;
    return LNV_OK;
}

static void fuzz_tf_shutdown(void)
{
    if (g_fuzz_tf_ui != NULL) {
        lnv_ui_destroy(g_fuzz_tf_ui);
        g_fuzz_tf_ui = NULL;
    }
    if (g_fuzz_tf_fc != NULL) {
        lnv_font_collection_release(g_fuzz_tf_fc);
        g_fuzz_tf_fc = NULL;
    }
    if (g_fuzz_tf_te != NULL) {
        lnv_text_engine_destroy(g_fuzz_tf_te);
        g_fuzz_tf_te = NULL;
    }
    if (g_fuzz_tf_ctx != NULL) {
        lnv_context_destroy(g_fuzz_tf_ctx);
        g_fuzz_tf_ctx = NULL;
    }
    if (g_fuzz_tf_ttf != NULL) {
        free(g_fuzz_tf_ttf);
        g_fuzz_tf_ttf = NULL;
    }
}

static bool fuzz_tf_init(void)
{
    LnvContextDesc cd;
    LnvFontSource src;
    LnvFontCollectionDesc fcd;
    LnvUiHostServices host;
    LnvUiDesc ud;
    size_t ttf_sz = 0u;

    if (g_fuzz_tf_ui != NULL) return true;

    cd = lnv_context_desc_default();
    cd.log = &g_fuzz_tf_log;
    if (lnv_context_create(&cd, &g_fuzz_tf_ctx) != LNV_OK) return false;
    if (lnv_text_engine_create(g_fuzz_tf_ctx, NULL, &g_fuzz_tf_te) != LNV_OK) {
        fuzz_tf_shutdown();
        return false;
    }
    g_fuzz_tf_ttf = lnv_build_synth_multiscript_ttf("FuzzSans", &ttf_sz);
    if (g_fuzz_tf_ttf == NULL || ttf_sz == 0u) {
        fuzz_tf_shutdown();
        return false;
    }
    memset(&src, 0, sizeof(src));
    src.data = g_fuzz_tf_ttf;
    src.data_size = ttf_sz;
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = &src;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    if (lnv_font_collection_create(g_fuzz_tf_te, &fcd, &g_fuzz_tf_fc) != LNV_OK) {
        fuzz_tf_shutdown();
        return false;
    }

    memset(&g_fuzz_tf_host, 0, sizeof(g_fuzz_tf_host));
    memset(&host, 0, sizeof(host));
    host.size = (uint32_t)sizeof(host);
    host.user = &g_fuzz_tf_host;
    host.set_clipboard_text = fuzz_tf_set_clip;
    host.get_clipboard_text = fuzz_tf_get_clip;
    host.set_text_input = fuzz_tf_set_ime;

    ud = lnv_ui_desc_default();
    ud.text = g_fuzz_tf_te;
    ud.fonts = g_fuzz_tf_fc;
    ud.host = &host;
    if (lnv_ui_create(g_fuzz_tf_ctx, &ud, &g_fuzz_tf_ui) != LNV_OK) {
        fuzz_tf_shutdown();
        return false;
    }
    if (lnv_ui_register_builtin_widgets(g_fuzz_tf_ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) != LNV_OK) {
        fuzz_tf_shutdown();
        return false;
    }
    (void)atexit(fuzz_tf_shutdown);
    return true;
}

static void fuzz_tf_step(int64_t dt_ns)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    g_fuzz_tf_time_ns += dt_ns;
    fi.width = 240.0f;
    fi.height = 48.0f;
    fi.content_scale = 1.0f;
    fi.time_ns = g_fuzz_tf_time_ns;
    (void)lnv_ui_begin_frame(g_fuzz_tf_ui, &fi);
    (void)lnv_ui_update(g_fuzz_tf_ui);
}

static void fuzz_tf_check_invariants(LnvNode tf)
{
    LnvValue v, pv;
    LnvSemantics sem;
    size_t i;

    memset(&v, 0, sizeof(v));
    if (lnv_node_get(g_fuzz_tf_ui, tf, LNV_PROP_TEXT, &v) != LNV_OK) abort();
    if (v.type != LNV_VALUE_STRING) abort();
    if (v.u.str.len > 0u) {
        if (v.u.str.ptr == NULL) abort();
        if (!lnv_utf8_validate(v.u.str.ptr, v.u.str.len, NULL)) abort();
        for (i = 0u; i < v.u.str.len; ++i) {
            char c = v.u.str.ptr[i];
            if (c == '\0' || c == '\r' || c == '\n') abort();
        }
    }

    memset(&pv, 0, sizeof(pv));
    memset(&sem, 0, sizeof(sem));
    if (lnv_ui_semantics(g_fuzz_tf_ui, tf, &sem) != LNV_OK) abort();
    if (lnv_node_get(g_fuzz_tf_ui, tf, LNV_PROP_PASSWORD, &pv) == LNV_OK && pv.type == LNV_VALUE_BOOL && pv.u.b) {
        if (sem.value_text != NULL) abort();
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    LnvNode root, tf;
    size_t pos = 0u;
    uint32_t ops = 0u;

    if (size == 0u || size > 4096u) return 0;
    if (!fuzz_tf_init()) return 0;

    root = lnv_ui_root(g_fuzz_tf_ui);
    if (lnv_node_create(g_fuzz_tf_ui, LNV_WIDGET_TEXT_FIELD, &tf) != LNV_OK) return 0;
    if (lnv_node_append(g_fuzz_tf_ui, root, tf) != LNV_OK) {
        (void)lnv_node_destroy(g_fuzz_tf_ui, tf);
        return 0;
    }
    (void)lnv_node_set_length(g_fuzz_tf_ui, tf, LNV_PROP_WIDTH, lnv_length_dp(220.0f));
    (void)lnv_node_focus(g_fuzz_tf_ui, tf, LNV_FOCUS_TAB);
    fuzz_tf_step(16LL * LNV_NS_PER_MS);
    fuzz_tf_check_invariants(tf);

    while (pos < size && ops < 96u) {
        uint8_t cmd = data[pos++];
        uint8_t op = cmd & 0x0Fu;
        uint8_t flags = cmd >> 4;
        LnvEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.timestamp_ns = g_fuzz_tf_time_ns + LNV_NS_PER_MS;
        ops++;

        switch (op) {
        case 0u: {
            /* TEXT_INPUT with arbitrary raw bytes (may contain invalid UTF-8, CR/LF). */
            size_t len = (pos < size) ? (size_t)(data[pos++] & 0x3Fu) : 0u;
            char buf[65];
            if (len > size - pos) len = size - pos;
            if (len > 64u) len = 64u;
            if (len > 0u) memcpy(buf, data + pos, len);
            buf[len] = '\0';
            pos += len;
            ev.type = LNV_EVENT_TEXT_INPUT;
            ev.u.text.text = buf;
            (void)lnv_ui_push_event(g_fuzz_tf_ui, &ev);
            break;
        }
        case 1u: {
            /* Clipboard paste with arbitrary bytes (including embedded NULs & invalid UTF-8). */
            size_t len = (pos < size) ? (size_t)(data[pos++] & 0x7Fu) : 0u;
            if (len > size - pos) len = size - pos;
            if (len > sizeof(g_fuzz_tf_host.clip)) len = sizeof(g_fuzz_tf_host.clip);
            if (len > 0u) memcpy(g_fuzz_tf_host.clip, data + pos, len);
            g_fuzz_tf_host.clip_len = len;
            pos += len;
            ev.type = LNV_EVENT_KEY_DOWN;
            ev.u.key.key = (LnvKey)'v';
            ev.u.key.mods = LNV_MOD_PRIMARY;
            (void)lnv_ui_push_event(g_fuzz_tf_ui, &ev);
            break;
        }
        case 2u: {
            /* IME TEXT_EDITING with arbitrary bytes and fuzzed cursor / selection_length. */
            size_t len = (pos < size) ? (size_t)(data[pos++] & 0x1Fu) : 0u;
            char buf[33];
            int32_t cur = (flags & 1u) ? INT32_MAX : (int32_t)(int8_t)((pos < size) ? data[pos++] : 0u);
            int32_t sel = (flags & 2u) ? INT32_MAX : (int32_t)(int8_t)((pos < size) ? data[pos++] : 0u);
            if (len > size - pos) len = size - pos;
            if (len > 32u) len = 32u;
            if (len > 0u) memcpy(buf, data + pos, len);
            buf[len] = '\0';
            pos += len;
            ev.type = LNV_EVENT_TEXT_EDITING;
            ev.u.editing.text = buf;
            ev.u.editing.cursor = cur;
            ev.u.editing.selection_length = sel;
            (void)lnv_ui_push_event(g_fuzz_tf_ui, &ev);
            break;
        }
        case 3u:
            ev.type = LNV_EVENT_KEY_DOWN;
            ev.u.key.key = LNV_KEY_BACKSPACE;
            ev.u.key.mods = (flags & 1u) ? LNV_MOD_PRIMARY : 0u;
            (void)lnv_ui_push_event(g_fuzz_tf_ui, &ev);
            break;
        case 4u:
            ev.type = LNV_EVENT_KEY_DOWN;
            ev.u.key.key = LNV_KEY_DELETE;
            ev.u.key.mods = (flags & 1u) ? LNV_MOD_PRIMARY : 0u;
            (void)lnv_ui_push_event(g_fuzz_tf_ui, &ev);
            break;
        case 5u: {
            static const LnvKey nav[4] = {LNV_KEY_LEFT, LNV_KEY_RIGHT, LNV_KEY_HOME, LNV_KEY_END};
            ev.type = LNV_EVENT_KEY_DOWN;
            ev.u.key.key = nav[flags & 3u];
            ev.u.key.mods = ((flags & 4u) ? LNV_MOD_SHIFT : 0u) | ((flags & 8u) ? LNV_MOD_PRIMARY : 0u);
            (void)lnv_ui_push_event(g_fuzz_tf_ui, &ev);
            break;
        }
        case 6u:
            ev.type = LNV_EVENT_KEY_DOWN;
            ev.u.key.key = (LnvKey)'a';
            ev.u.key.mods = LNV_MOD_PRIMARY;
            (void)lnv_ui_push_event(g_fuzz_tf_ui, &ev);
            break;
        case 7u:
            ev.type = LNV_EVENT_KEY_DOWN;
            ev.u.key.key = (LnvKey)'c';
            ev.u.key.mods = LNV_MOD_PRIMARY;
            (void)lnv_ui_push_event(g_fuzz_tf_ui, &ev);
            break;
        case 8u:
            ev.type = LNV_EVENT_KEY_DOWN;
            ev.u.key.key = (LnvKey)'x';
            ev.u.key.mods = LNV_MOD_PRIMARY;
            (void)lnv_ui_push_event(g_fuzz_tf_ui, &ev);
            break;
        case 9u:
            ev.type = LNV_EVENT_KEY_DOWN;
            ev.u.key.key = (LnvKey)'z';
            ev.u.key.mods = LNV_MOD_PRIMARY;
            (void)lnv_ui_push_event(g_fuzz_tf_ui, &ev);
            break;
        case 10u:
            ev.type = LNV_EVENT_KEY_DOWN;
            ev.u.key.key = (flags & 1u) ? (LnvKey)'y' : (LnvKey)'z';
            ev.u.key.mods = LNV_MOD_PRIMARY | ((flags & 1u) ? 0u : LNV_MOD_SHIFT);
            (void)lnv_ui_push_event(g_fuzz_tf_ui, &ev);
            break;
        case 11u: {
            float x = (pos < size) ? (float)data[pos++] : 12.0f;
            float y = 16.0f;
            ev.type = (flags & 3u) == 0u ? LNV_EVENT_POINTER_DOWN
                      : (flags & 3u) == 1u ? LNV_EVENT_POINTER_MOVE
                                           : LNV_EVENT_POINTER_UP;
            ev.u.pointer.pointer_id = 1u;
            ev.u.pointer.button = LNV_BUTTON_LEFT;
            ev.u.pointer.clicks = (uint32_t)((flags >> 2) % 3u) + 1u;
            ev.u.pointer.x = x;
            ev.u.pointer.y = y;
            (void)lnv_ui_push_event(g_fuzz_tf_ui, &ev);
            break;
        }
        case 12u: {
            int32_t ml = (flags & 1u) ? 0 : (int32_t)((pos < size) ? (data[pos++] & 0x3Fu) : 8u);
            (void)lnv_node_set_int(g_fuzz_tf_ui, tf, LNV_PROP_MAX_LENGTH, ml);
            break;
        }
        case 13u:
            if ((flags & 1u) != 0u) {
                (void)lnv_node_set_bool(g_fuzz_tf_ui, tf, LNV_PROP_PASSWORD, (flags & 2u) != 0u);
            } else {
                (void)lnv_node_set_bool(g_fuzz_tf_ui, tf, LNV_PROP_READ_ONLY, (flags & 2u) != 0u);
            }
            break;
        case 14u:
            if ((flags & 3u) == 0u) {
                ev.type = LNV_EVENT_KEY_DOWN;
                ev.u.key.key = LNV_KEY_ESCAPE;
                (void)lnv_ui_push_event(g_fuzz_tf_ui, &ev);
            } else if ((flags & 3u) == 1u) {
                ev.type = LNV_EVENT_KEY_DOWN;
                ev.u.key.key = LNV_KEY_RETURN;
                (void)lnv_ui_push_event(g_fuzz_tf_ui, &ev);
            } else {
                /* External valid UTF-8 overwrite (tests caret boundary clamp in prop_changed). */
                (void)lnv_node_set_string(g_fuzz_tf_ui, tf, LNV_PROP_TEXT,
                                          (flags & 4u) ? "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E" : "hi");
            }
            break;
        default:
            if ((flags & 1u) != 0u) {
                LnvNode none = {0u};
                (void)lnv_node_focus(g_fuzz_tf_ui, none, LNV_FOCUS_PROGRAM);
                fuzz_tf_step(16LL * LNV_NS_PER_MS);
                (void)lnv_node_focus(g_fuzz_tf_ui, tf, LNV_FOCUS_TAB);
            } else {
                fuzz_tf_step(550LL * LNV_NS_PER_MS);
            }
            break;
        }

        fuzz_tf_step(16LL * LNV_NS_PER_MS);
        fuzz_tf_check_invariants(tf);
    }

    (void)lnv_node_destroy(g_fuzz_tf_ui, tf);
    fuzz_tf_step(16LL * LNV_NS_PER_MS);
    return 0;
}
