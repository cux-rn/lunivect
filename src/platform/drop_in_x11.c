/*
 * Lunivect Platform - X11 XDND v5 incoming drag-and-drop (RFC-0040 §6.3, §9, §10).
 * SPDX-License-Identifier: MIT
 *
 * Installed only when lnv_platform_set_drop_handler() receives a non-NULL callback so programs
 * without drag-and-drop never link this file (RFC-0040 §12). Intercepts Xdnd* messages ahead of
 * SDL via LNV_X11_HOOK_DROP_IN_, fetches XdndSelection asynchronously (including INCR) without
 * blocking the event loop, and treats every peer window/message/property as untrusted input.
 */
#include "drop_in.h"

#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)

#include "transfer_unix.h"
#include "x11_internal.h"

#include <SDL3/SDL.h>

#include <math.h>
#include <string.h>

#define LNV_X11I_PROP_CHUNK_LONGS_ 65536L /* 256 KiB per XGetWindowProperty slice */

struct LnvDropIn_ {
    LnvDropFn fn;
    void *user;
    const LnvX11CApi_ *api;
    void *dpy;
    LnvX11CAtom_ a_xdnd_aware;
    LnvX11CAtom_ a_xdnd_enter;
    LnvX11CAtom_ a_xdnd_position;
    LnvX11CAtom_ a_xdnd_status;
    LnvX11CAtom_ a_xdnd_leave;
    LnvX11CAtom_ a_xdnd_drop;
    LnvX11CAtom_ a_xdnd_finished;
    LnvX11CAtom_ a_xdnd_type_list;
    LnvX11CAtom_ a_xdnd_action_list;
    LnvX11CAtom_ a_xdnd_selection;
    LnvX11CAtom_ a_incr;
    LnvX11CAtom_ a_prop;               /* where the answer to our last question is written to */
    uint32_t turn;
    LnvXdndActionAtoms_ act_atoms;
    LnvXdndIn_ xdnd;
    LnvUnixRecvBuf_ recv;
    LnvDragAction last_allowed;
    LnvX11Xid_ fetch_target_win;
    LnvX11Xid_ fetch_source_win;
    uint32_t fetch_type_idx;
    bool busy;
    bool hook_installed;
};

/* ==== Window & X11 helpers ==================================================================== */

static LnvX11Xid_ lnv_x11i_window_xid_(const LnvPlatformWindow *w)
{
    if (w == NULL || w->surface.kind != LNV_NATIVE_SURFACE_XLIB) return 0ul;
    return (LnvX11Xid_)w->surface.window_id;
}

static LnvPlatformWindow *lnv_x11i_find_window_(LnvPlatform *p, LnvX11Xid_ xwin)
{
    LnvPlatformWindow *w;
    if (p == NULL || xwin == 0ul) return NULL;
    for (w = p->windows; w != NULL; w = w->next) {
        if (!w->deferred_destroy && lnv_x11i_window_xid_(w) == xwin) return w;
    }
    return NULL;
}

static float lnv_x11i_scale_(const LnvPlatformWindow *w)
{
    return (w != NULL && isfinite(w->scale) && w->scale > 0.0f) ? w->scale : 1.0f;
}

static void *lnv_x11i_own_session_(const LnvPlatform *p, LnvX11Xid_ source_win)
{
    if (p == NULL || source_win == 0ul || p->active_drag_payload == NULL ||
        p->active_drag_payload->session == NULL) {
        return NULL;
    }
    if (lnv_sdl_x11_drag_owner_win_(p) != (unsigned long)source_win) return NULL;
    return p->active_drag_payload->session;
}

static void lnv_x11i_send_client_msg_(struct LnvDropIn_ *d, LnvX11Xid_ dst_win,
                                      LnvX11CAtom_ msg_type, const long l[5])
{
    LnvX11CEvent_ ev;
    LnvX11ErrorHandlerFn_ prev;
    if (d == NULL || d->api == NULL || d->dpy == NULL || dst_win == 0ul || msg_type == 0ul) return;
    memset(&ev, 0, sizeof(ev));
    ev.xclient.type = LNV_X11C_CLIENT_MESSAGE_;
    ev.xclient.display = d->dpy;
    ev.xclient.window = dst_win;
    ev.xclient.message_type = msg_type;
    ev.xclient.format = 32;
    ev.xclient.data.l[0] = l[0];
    ev.xclient.data.l[1] = l[1];
    ev.xclient.data.l[2] = l[2];
    ev.xclient.data.l[3] = l[3];
    ev.xclient.data.l[4] = l[4];
    prev = lnv_x11c_trap_begin_(d->api);
    (void)d->api->send_event(d->dpy, dst_win, 0, LNV_X11C_NO_EVENT_MASK_, &ev);
    (void)d->api->flush(d->dpy);
    (void)lnv_x11c_trap_end_(d->api, d->dpy, prev);
}

static void lnv_x11i_send_status_(struct LnvDropIn_ *d, LnvX11Xid_ source_win, LnvX11Xid_ target_win,
                                  uint64_t wire_action)
{
    long l[5];
    l[0] = (long)target_win;
    /* Bit 0 = accepted, bit 1 = always send XdndPosition inside window (empty rect in l[2..3]). */
    l[1] = (wire_action != 0ull) ? 3L : 2L;
    l[2] = 0L;
    l[3] = 0L;
    l[4] = (long)wire_action;
    lnv_x11i_send_client_msg_(d, source_win, d->a_xdnd_status, l);
}

static void lnv_x11i_send_finished_(struct LnvDropIn_ *d, LnvX11Xid_ source_win, LnvX11Xid_ target_win,
                                    bool accepted, uint64_t wire_action)
{
    long l[5];
    l[0] = (long)target_win;
    l[1] = accepted ? 1L : 0L;
    l[2] = accepted ? (long)wire_action : 0L;
    l[3] = 0L;
    l[4] = 0L;
    lnv_x11i_send_client_msg_(d, source_win, d->a_xdnd_finished, l);
}

/* Reads an XA_ATOM format-32 property from an untrusted peer window, capped at `max_atoms`. */
static uint32_t lnv_x11i_read_atom_prop_(struct LnvDropIn_ *d, LnvX11Xid_ win, LnvX11CAtom_ prop,
                                         uint64_t *out_atoms, uint32_t max_atoms)
{
    LnvX11CAtom_ actual_type = 0ul;
    int actual_fmt = 0;
    unsigned long nitems = 0ul, bytes_after = 0ul, i;
    unsigned char *raw = NULL;
    LnvX11ErrorHandlerFn_ prev;
    int rc;
    uint32_t count = 0u;

    if (d == NULL || d->api == NULL || d->dpy == NULL || win == 0ul || prop == 0ul || max_atoms == 0u) return 0u;
    prev = lnv_x11c_trap_begin_(d->api);
    rc = d->api->get_window_property(d->dpy, win, prop, 0L, (long)max_atoms, 0, LNV_X11C_XA_ATOM_,
                                     &actual_type, &actual_fmt, &nitems, &bytes_after, &raw);
    if (lnv_x11c_trap_end_(d->api, d->dpy, prev) || rc != 0 || raw == NULL) {
        if (raw != NULL) (void)d->api->xfree(raw);
        return 0u;
    }
    if (actual_type == LNV_X11C_XA_ATOM_ && actual_fmt == 32 && nitems > 0ul) {
        const unsigned long *arr = (const unsigned long *)(const void *)raw;
        unsigned long lim = (nitems < (unsigned long)max_atoms) ? nitems : (unsigned long)max_atoms;
        for (i = 0ul; i < lim; ++i) {
            if (arr[i] != 0ul) out_atoms[count++] = (uint64_t)arr[i];
        }
    }
    (void)d->api->xfree(raw);
    return count;
}

static void lnv_x11i_populate_types_(struct LnvDropIn_ *d, const uint64_t *atoms, uint32_t count,
                                     LnvUnixTypeList_ *out_types)
{
    uint32_t i;
    lnv_unix_types_init_(out_types);
    for (i = 0u; i < count && out_types->count < LNV_TRANSFER_MAX_TYPES; ++i) {
        char *name = NULL;
        LnvX11ErrorHandlerFn_ prev;
        if (atoms[i] == 0ull) continue;
        prev = lnv_x11c_trap_begin_(d->api);
        name = d->api->get_atom_name(d->dpy, (LnvX11CAtom_)atoms[i]);
        if (lnv_x11c_trap_end_(d->api, d->dpy, prev) || name == NULL) {
            if (name != NULL) (void)d->api->xfree(name);
            continue;
        }
        (void)lnv_unix_types_add_(out_types, atoms[i], name, true);
        (void)d->api->xfree(name);
    }
}

static bool lnv_x11i_query_place_(struct LnvDropIn_ *d, const LnvPlatformWindow *w,
                                  int32_t root_x, int32_t root_y, LnvDropInput *in)
{
    LnvX11Xid_ xwin = lnv_x11i_window_xid_(w);
    LnvX11Xid_ root_win, qr = 0ul, qc = 0ul, child = 0ul;
    int wx = 0, wy = 0, qrx = 0, qry = 0, qwx = 0, qwy = 0;
    unsigned int mask = 0u;
    int trc = 0, qrc = 0;
    LnvX11ErrorHandlerFn_ prev;
    float scale = lnv_x11i_scale_(w);

    if (d == NULL || d->api == NULL || d->dpy == NULL || xwin == 0ul) return false;
    root_win = d->api->root_window(d->dpy, d->api->default_screen(d->dpy));
    prev = lnv_x11c_trap_begin_(d->api);
    trc = d->api->translate_coords(d->dpy, root_win, xwin, (int)root_x, (int)root_y, &wx, &wy, &child);
    qrc = d->api->query_pointer(d->dpy, xwin, &qr, &qc, &qrx, &qry, &qwx, &qwy, &mask);
    if (lnv_x11c_trap_end_(d->api, d->dpy, prev) || trc == 0) return false;
    in->position = lnv_vec2((float)wx / scale, (float)wy / scale);
    in->mods = 0u;
    if (qrc != 0) {
        if ((mask & LNV_X11C_SHIFT_MASK_) != 0u) in->mods |= LNV_MOD_SHIFT;
        if ((mask & LNV_X11C_CONTROL_MASK_) != 0u) in->mods |= LNV_MOD_CTRL;
        if ((mask & LNV_X11C_MOD1_MASK_) != 0u) in->mods |= LNV_MOD_ALT;
        if ((mask & LNV_X11C_MOD4_MASK_) != 0u) in->mods |= LNV_MOD_SUPER;
    }
    return true;
}

/* ==== Invoking the application drop callback ================================================== */

static LnvDropReply lnv_x11i_tell_(LnvPlatform *p, const LnvDropInput *in)
{
    struct LnvDropIn_ *d = p->drop_in;
    LnvDropReply reply;
    reply.action = LNV_DRAG_ACTION_NONE;
    reply.type = 0u;
    if (d == NULL || d->fn == NULL || d->busy) return reply;
    d->busy = true;
    lnv_platform_call_out_(p, true);
    d->fn(d->user, in, &reply);
    lnv_platform_call_back_(p, true);
    if (p->drop_in != NULL) p->drop_in->busy = false;
    p->woken = true;
    /* Wake SDL_WaitEventTimeout(-1) so the app repaints drop cues / advances auto-scroll (KI-1326). */
    if (p->be != NULL && p->be->wake != NULL) p->be->wake(p);
    return reply;
}

static LnvDropInput lnv_x11i_make_input_(const LnvPlatform *p, const LnvPlatformWindow *w,
                                         LnvDropPhase phase, LnvDragAction allowed, LnvDragAction proposed)
{
    const struct LnvDropIn_ *d = p->drop_in;
    LnvDropInput in = lnv_drop_input_default();
    in.phase = phase;
    in.window_id = w->id;
    in.allowed = allowed;
    in.proposed = proposed;
    in.types = d->xdnd.types.names;
    in.type_count = d->xdnd.types.count;
    in.session = d->xdnd.is_own_drag ? lnv_x11i_own_session_(p, (LnvX11Xid_)d->xdnd.source_win) : NULL;
    return in;
}

static void lnv_x11i_emit_leave_(LnvPlatform *p, LnvX11Xid_ target_win)
{
    LnvPlatformWindow *w = lnv_x11i_find_window_(p, target_win);
    LnvDropInput in;
    if (w == NULL || p->drop_in == NULL) return;
    p->own_drag_moves = false;
    in = lnv_x11i_make_input_(p, w, LNV_DROP_PHASE_LEAVE, p->drop_in->last_allowed, LNV_DRAG_ACTION_NONE);
    (void)lnv_x11i_tell_(p, &in);
}

/* ==== Asynchronous XdndSelection fetch (single-shot + INCR) =================================== */

static void lnv_x11i_finish_fetch_(LnvPlatform *p, LnvResult fetch_res)
{
    struct LnvDropIn_ *d = p->drop_in;
    LnvX11Xid_ src_win, tgt_win;
    uint32_t type_idx;
    LnvPlatformWindow *w;
    uint8_t *raw = NULL;
    size_t raw_len = 0u, raw_cap = 0u;
    uint8_t *decoded = NULL;
    size_t dec_len = 0u, dec_cap = 0u;
    LnvTransferFiles_ files;
    LnvDropReply reply;
    uint64_t wire_act = 0ull;
    bool accepted = false;
    LnvUnixTypeEntry_ entry;
    bool has_entry = false;

    if (d == NULL || d->xdnd.phase != LNV_XDND_IN_FETCHING_) return;
    src_win = d->fetch_source_win;
    tgt_win = d->fetch_target_win;
    type_idx = d->fetch_type_idx;
    if (type_idx < d->xdnd.types.count) {
        entry = d->xdnd.types.items[type_idx];
        has_entry = true;
    }
    lnv_unix_recv_take_(&d->recv, &raw, &raw_len, &raw_cap);
    memset(&files, 0, sizeof(files));
    reply.action = LNV_DRAG_ACTION_NONE;
    reply.type = 0u;

    w = lnv_x11i_find_window_(p, tgt_win);
    if (w != NULL && has_entry) {
        const LnvDragAction allowed = d->last_allowed;
        LnvDropInput in;
        in = lnv_x11i_make_input_(p, w, LNV_DROP_PHASE_DROP, allowed, d->xdnd.accepted_action);
        (void)lnv_x11i_query_place_(d, w, d->xdnd.last_root_x, d->xdnd.last_root_y, &in);
        in.type = entry.canon;
        in.result = fetch_res;
        if (fetch_res == LNV_OK) {
            if (strcmp(entry.canon, "text/uri-list") == 0) {
                in.result = lnv_transfer_decode_uri_list_(p->allocator, raw, raw_len, false, &files);
                if (in.result == LNV_OK) {
                    in.files = files.paths;
                    in.file_count = files.count;
                    in.skipped = files.skipped;
                }
            } else if (entry.kind != LNV_UNIX_TYPE_BYTES_) {
                in.result = lnv_unix_decode_text_(p->allocator, entry.kind, raw, raw_len, &decoded, &dec_len, &dec_cap);
                if (in.result == LNV_OK) {
                    in.data = decoded;
                    in.data_size = dec_len;
                }
            } else {
                in.data = raw;
                in.data_size = raw_len;
            }
        }
        if (in.result != LNV_OK) {
            LNV_LOG_WARNF(p->ctx, "platform", "drop: '%s': fetch failed (%d)", entry.canon, (int)in.result);
        }
        reply = lnv_x11i_tell_(p, &in);
        if (in.result != LNV_OK) reply.action = LNV_DRAG_ACTION_NONE;
        if (p->drop_in != NULL) {
            bool own_moves = false;
            wire_act = lnv_xdnd_in_apply_reply_(&p->drop_in->xdnd, allowed, reply, &p->drop_in->act_atoms, &own_moves);
            accepted = wire_act != 0ull;
            p->own_drag_moves = own_moves;
        }
    }

    if (p->drop_in != NULL) {
        lnv_x11i_send_finished_(p->drop_in, src_win, tgt_win, accepted, wire_act);
        lnv_xdnd_in_reset_(&p->drop_in->xdnd);
        p->drop_in->fetch_target_win = 0ul;
        p->drop_in->fetch_source_win = 0ul;
        p->drop_in->fetch_type_idx = 0u;
    }
    lnv_transfer_files_free_(p->allocator, &files);
    if (decoded != NULL && dec_cap > 0u) lnv_free(p->allocator, decoded, dec_cap, 1u);
    if (raw != NULL && raw_cap > 0u) lnv_free(p->allocator, raw, raw_cap, 1u);
}

/* Reads all slices of property `prop` on `win` into `d->recv`, then deletes `prop`.
 * When `allow_incr` is true and the property type is INCR, initializes INCR mode instead. */
static bool lnv_x11i_read_selection_prop_(LnvPlatform *p, LnvX11Xid_ win, LnvX11CAtom_ prop,
                                          bool allow_incr, bool *out_done, LnvResult *out_res,
                                          bool *out_empty)
{
    struct LnvDropIn_ *d = p->drop_in;
    int64_t now_ns = lnv_time_now_ns();
    long off_longs = 0L;
    bool there = false, got_any = false;
    *out_done = false;
    *out_res = LNV_OK;
    *out_empty = false;

    for (;;) {
        LnvX11CAtom_ actual_type = 0ul;
        int actual_fmt = 0;
        unsigned long nitems = 0ul, bytes_after = 0ul;
        unsigned char *raw = NULL;
        LnvX11ErrorHandlerFn_ prev;
        int rc;
        size_t chunk_bytes;

        prev = lnv_x11c_trap_begin_(d->api);
        rc = d->api->get_window_property(d->dpy, win, prop, off_longs, LNV_X11I_PROP_CHUNK_LONGS_, 0,
                                         LNV_X11C_ANY_PROP_TYPE_, &actual_type, &actual_fmt,
                                         &nitems, &bytes_after, &raw);
        if (lnv_x11c_trap_end_(d->api, d->dpy, prev) || rc != 0) {
            if (raw != NULL) (void)d->api->xfree(raw);
            *out_done = true;
            *out_res = LNV_ERR_IO;
            return false;
        }
        if (actual_type != 0ul) there = true;
        if (allow_incr && off_longs == 0L && actual_type == d->a_incr) {
            uint64_t claimed = 0ull;
            LnvResult hr;
            if (actual_fmt == 32 && nitems >= 1ul && raw != NULL) {
                claimed = (uint64_t)(*(const unsigned long *)(const void *)raw);
            }
            if (raw != NULL) (void)d->api->xfree(raw);
            prev = lnv_x11c_trap_begin_(d->api);
            (void)d->api->delete_property(d->dpy, win, prop);
            (void)d->api->flush(d->dpy);
            (void)lnv_x11c_trap_end_(d->api, d->dpy, prev);
            hr = lnv_unix_recv_incr_hint_(&d->recv, claimed, now_ns);
            if (hr != LNV_OK) {
                *out_done = true;
                *out_res = hr;
                return false;
            }
            *out_done = false;
            *out_res = LNV_OK;
            return true;
        }
        if (actual_fmt == 8) chunk_bytes = (size_t)nitems;
        else if (actual_fmt == 16) chunk_bytes = (size_t)nitems * 2u;
        else if (actual_fmt == 32) chunk_bytes = (size_t)nitems * sizeof(unsigned long);
        else chunk_bytes = 0u;

        if (chunk_bytes > 0u && raw != NULL) {
            LnvResult ar = lnv_unix_recv_append_(&d->recv, raw, chunk_bytes, now_ns);
            got_any = true;
            if (ar != LNV_OK) {
                (void)d->api->xfree(raw);
                prev = lnv_x11c_trap_begin_(d->api);
                (void)d->api->delete_property(d->dpy, win, prop);
                (void)d->api->flush(d->dpy);
                (void)lnv_x11c_trap_end_(d->api, d->dpy, prev);
                *out_done = true;
                *out_res = ar;
                return false;
            }
        }
        if (raw != NULL) (void)d->api->xfree(raw);
        if (bytes_after == 0ul || chunk_bytes == 0u) break;
        {
            /* X11 property offsets count 32-bit wire words; on LP64 Xlib expands format-32 to 8-byte longs. */
            const size_t wire_bytes = (actual_fmt == 32) ? (size_t)nitems * 4u : chunk_bytes;
            off_longs += (long)((wire_bytes + 3u) / 4u);
        }
    }

    if (there) {                                              /* else the next piece may be there by now */
        LnvX11ErrorHandlerFn_ prev = lnv_x11c_trap_begin_(d->api);
        (void)d->api->delete_property(d->dpy, win, prop);
        (void)d->api->flush(d->dpy);
        (void)lnv_x11c_trap_end_(d->api, d->dpy, prev);
    }
    *out_empty = there && !got_any;                           /* the end of INCR has a type and no length */
    *out_done = true;
    *out_res = LNV_OK;
    return true;
}

/* ==== XDND ClientMessage handlers ============================================================= */

static void lnv_x11i_on_enter_(LnvPlatform *p, LnvX11Xid_ target_win, const int64_t l[5])
{
    struct LnvDropIn_ *d = p->drop_in;
    bool need_list = false, replaced = false;
    uint64_t prev_target = 0ull;
    uint64_t inline_atoms[3] = {0ull, 0ull, 0ull};
    uint32_t inline_count = 0u;
    bool is_own = lnv_x11i_own_session_(p, (LnvX11Xid_)(uint32_t)l[0]) != NULL;
    LnvUnixTypeList_ types;
    uint64_t act_atoms[32];
    uint32_t act_count;

    if (d->xdnd.phase == LNV_XDND_IN_OVER_ &&
        (uint64_t)(uint32_t)l[0] != 0ull &&
        (uint32_t)(((uint64_t)l[1] >> 24) & 0xFFu) >= 3u) {
        /* Deliver LEAVE for the previous target while its types and session are still populated. */
        lnv_x11i_emit_leave_(p, (LnvX11Xid_)d->xdnd.target_win);
        if (p->drop_in == NULL) return;
        d = p->drop_in;
        lnv_xdnd_in_reset_(&d->xdnd);
    }
    if (!lnv_xdnd_in_enter_(&d->xdnd, (uint64_t)target_win, l, is_own,
                            &need_list, &replaced, &prev_target, inline_atoms, &inline_count)) {
        return;
    }
    (void)replaced;
    (void)prev_target;
    if (need_list) {
        uint64_t list_atoms[LNV_UNIX_MAX_RAW_TYPES_];
        uint32_t list_count = lnv_x11i_read_atom_prop_(d, (LnvX11Xid_)d->xdnd.source_win,
                                                       d->a_xdnd_type_list, list_atoms, LNV_UNIX_MAX_RAW_TYPES_);
        lnv_x11i_populate_types_(d, list_atoms, list_count, &types);
    } else {
        lnv_x11i_populate_types_(d, inline_atoms, inline_count, &types);
    }
    lnv_xdnd_in_set_types_(&d->xdnd, &types);

    act_count = lnv_x11i_read_atom_prop_(d, (LnvX11Xid_)d->xdnd.source_win,
                                         d->a_xdnd_action_list, act_atoms, 32u);
    if (act_count > 0u) {
        lnv_xdnd_in_set_action_list_(&d->xdnd, act_atoms, act_count, &d->act_atoms);
    }
}

static void lnv_x11i_on_position_(LnvPlatform *p, LnvX11Xid_ target_win, const int64_t l[5])
{
    struct LnvDropIn_ *d = p->drop_in;
    LnvDragAction allowed = LNV_DRAG_ACTION_NONE, proposed = LNV_DRAG_ACTION_NONE;
    int32_t rx = 0, ry = 0;
    uint64_t ev_time = 0ull;
    LnvPlatformWindow *w;
    LnvDropInput in;
    LnvDropReply reply;
    uint64_t wire_act = 0ull;
    bool own_moves = false;

    if (!lnv_xdnd_in_position_(&d->xdnd, (uint64_t)target_win, l, &d->act_atoms,
                               &allowed, &proposed, &rx, &ry, &ev_time)) {
        return;
    }
    d->last_allowed = allowed;
    w = lnv_x11i_find_window_(p, target_win);
    if (w == NULL || d->xdnd.types.count == 0u) {
        lnv_x11i_send_status_(d, (LnvX11Xid_)d->xdnd.source_win, target_win, 0ull);
        return;
    }
    in = lnv_x11i_make_input_(p, w, LNV_DROP_PHASE_OVER, allowed, proposed);
    if (!lnv_x11i_query_place_(d, w, rx, ry, &in)) {
        lnv_x11i_send_status_(d, (LnvX11Xid_)d->xdnd.source_win, target_win, 0ull);
        return;
    }
    reply = lnv_x11i_tell_(p, &in);
    if (p->drop_in == NULL) return;
    d = p->drop_in;
    if (lnv_x11i_find_window_(p, target_win) == NULL) {
        lnv_x11i_send_status_(d, (LnvX11Xid_)d->xdnd.source_win, target_win, 0ull);
        return;
    }
    wire_act = lnv_xdnd_in_apply_reply_(&d->xdnd, allowed, reply, &d->act_atoms, &own_moves);
    p->own_drag_moves = own_moves;
    lnv_x11i_send_status_(d, (LnvX11Xid_)d->xdnd.source_win, target_win, wire_act);
}

static void lnv_x11i_on_leave_(LnvPlatform *p, LnvX11Xid_ target_win, const int64_t l[5])
{
    struct LnvDropIn_ *d = p->drop_in;
    if (d->xdnd.phase == LNV_XDND_IN_OVER_ &&
        (uint64_t)(uint32_t)l[0] == d->xdnd.source_win &&
        (uint64_t)target_win == d->xdnd.target_win) {
        lnv_x11i_emit_leave_(p, target_win);
        if (p->drop_in == NULL) return;
        d = p->drop_in;
    }
    (void)lnv_xdnd_in_leave_(&d->xdnd, (uint64_t)target_win, l);
}

static void lnv_x11i_on_drop_(LnvPlatform *p, LnvX11Xid_ target_win, const int64_t l[5])
{
    struct LnvDropIn_ *d = p->drop_in;
    LnvX11Xid_ src_win = (LnvX11Xid_)d->xdnd.source_win;
    uint64_t drop_time = 0ull;
    bool accepted = false;
    uint32_t type_idx = 0u;
    LnvPlatformWindow *w;

    if (d->xdnd.phase == LNV_XDND_IN_OVER_ &&
        (uint64_t)(uint32_t)l[0] == d->xdnd.source_win &&
        (uint64_t)target_win == d->xdnd.target_win &&
        (!d->xdnd.accepted || d->xdnd.accepted_type >= d->xdnd.types.count)) {
        lnv_x11i_send_finished_(d, src_win, target_win, false, 0ull);
        lnv_x11i_emit_leave_(p, target_win);
        if (p->drop_in != NULL) (void)lnv_xdnd_in_drop_(&p->drop_in->xdnd, (uint64_t)target_win, l, &drop_time, &accepted, &type_idx);
        return;
    }
    if (!lnv_xdnd_in_drop_(&d->xdnd, (uint64_t)target_win, l, &drop_time, &accepted, &type_idx)) {
        return;
    }
    w = lnv_x11i_find_window_(p, target_win);
    if (!accepted || w == NULL || type_idx >= d->xdnd.types.count) {
        lnv_x11i_send_finished_(d, src_win, target_win, false, 0ull);
        return;
    }

    /* Re-ask OVER right before DROP (RFC-0040 §6.1), matching drop_in_win32.c. */
    {
        const LnvDragAction allowed = d->last_allowed;
        LnvDropInput in;
        LnvDropReply reply;
        uint64_t wire_act;
        bool own_moves = false;
        in = lnv_x11i_make_input_(p, w, LNV_DROP_PHASE_OVER, allowed, d->xdnd.accepted_action);
        if (!lnv_x11i_query_place_(d, w, d->xdnd.last_root_x, d->xdnd.last_root_y, &in)) {
            lnv_x11i_send_finished_(d, src_win, target_win, false, 0ull);
            lnv_x11i_emit_leave_(p, target_win);
            if (p->drop_in != NULL) lnv_xdnd_in_reset_(&p->drop_in->xdnd);
            return;
        }
        reply = lnv_x11i_tell_(p, &in);
        if (p->drop_in == NULL) return;
        d = p->drop_in;
        w = lnv_x11i_find_window_(p, target_win);
        wire_act = (w != NULL) ? lnv_xdnd_in_apply_reply_(&d->xdnd, allowed, reply, &d->act_atoms, &own_moves) : 0ull;
        if (wire_act == 0ull || w == NULL) {
            lnv_x11i_send_finished_(d, src_win, target_win, false, 0ull);
            if (w != NULL) lnv_x11i_emit_leave_(p, target_win);
            if (p->drop_in != NULL) lnv_xdnd_in_reset_(&p->drop_in->xdnd);
            return;
        }
        type_idx = d->xdnd.accepted_type;
        p->own_drag_moves = own_moves;

        /* Own drag between our windows: deliver DROP directly via session without X11 transfer. */
        if (d->xdnd.is_own_drag && lnv_x11i_own_session_(p, src_win) != NULL) {
            LnvDropInput din = lnv_x11i_make_input_(p, w, LNV_DROP_PHASE_DROP, allowed, d->xdnd.accepted_action);
            LnvDropReply dreply;
            uint64_t final_wire = 0ull;
            bool final_own_moves = false;
            din.position = in.position;
            din.mods = in.mods;
            din.type = d->xdnd.types.names[type_idx];
            din.result = LNV_OK;
            dreply = lnv_x11i_tell_(p, &din);
            if (p->drop_in == NULL) return;
            d = p->drop_in;
            final_wire = lnv_xdnd_in_apply_reply_(&d->xdnd, allowed, dreply, &d->act_atoms, &final_own_moves);
            p->own_drag_moves = final_own_moves;
            lnv_x11i_send_finished_(d, src_win, target_win, final_wire != 0ull, final_wire);
            lnv_xdnd_in_reset_(&d->xdnd);
            return;
        }
    }

    /* External drop: start non-blocking XConvertSelection on target_win using private property. */
    d->fetch_target_win = target_win;
    d->fetch_source_win = src_win;
    d->fetch_type_idx = type_idx;
    lnv_unix_recv_init_(&d->recv, p->allocator, lnv_time_now_ns(),
                        LNV_UNIX_IDLE_TIMEOUT_NS_, LNV_UNIX_TOTAL_TIMEOUT_NS_);
    {
        LnvX11ErrorHandlerFn_ prev;
        d->a_prop = lnv_x11c_answer_prop_(d->api, d->dpy, 'D', &d->turn);
        prev = lnv_x11c_trap_begin_(d->api);
        (void)d->api->delete_property(d->dpy, target_win, d->a_prop);
        (void)d->api->convert_selection(d->dpy, d->a_xdnd_selection,
                                        (LnvX11CAtom_)d->xdnd.types.items[type_idx].wire_id,
                                        d->a_prop, target_win,
                                        (unsigned long)(drop_time != 0ull ? drop_time : LNV_X11C_CURRENT_TIME_));
        (void)d->api->flush(d->dpy);
        if (lnv_x11c_trap_end_(d->api, d->dpy, prev)) {
            lnv_x11i_finish_fetch_(p, LNV_ERR_IO);
        } else if (p->be != NULL && p->be->wake != NULL) {
            /* Wake main loop so lnv_sdl_pump switches to short-wait for fetch timeouts (KI-1326). */
            p->be->wake(p);
        }
    }
}

/* ==== SDL X11 event hook ====================================================================== */

static bool lnv_x11i_hook_(void *user, const void *xevent)
{
    LnvPlatform *p = (LnvPlatform *)user;
    struct LnvDropIn_ *d = (p != NULL) ? p->drop_in : NULL;
    const LnvX11CEvent_ *ev = (const LnvX11CEvent_ *)xevent;
    if (d == NULL || ev == NULL || d->fn == NULL) return true;

    if (ev->type == LNV_X11C_CLIENT_MESSAGE_) {
        LnvX11CAtom_ mt = ev->xclient.message_type;
        if (mt != d->a_xdnd_enter && mt != d->a_xdnd_position &&
            mt != d->a_xdnd_leave && mt != d->a_xdnd_drop) {
            return true;
        }
        if (lnv_x11i_find_window_(p, ev->xclient.window) == NULL) return true;
        if (ev->xclient.format != 32) return false; /* consume forged non-32-bit XDND message */
        {
            int64_t l[5];
            int i;
            for (i = 0; i < 5; ++i) l[i] = (int64_t)ev->xclient.data.l[i];
            if (mt == d->a_xdnd_enter) lnv_x11i_on_enter_(p, ev->xclient.window, l);
            else if (mt == d->a_xdnd_position) lnv_x11i_on_position_(p, ev->xclient.window, l);
            else if (mt == d->a_xdnd_leave) lnv_x11i_on_leave_(p, ev->xclient.window, l);
            else lnv_x11i_on_drop_(p, ev->xclient.window, l);
        }
        return false;
    }

    if (ev->type == LNV_X11C_SELECTION_NOTIFY_ &&
        d->xdnd.phase == LNV_XDND_IN_FETCHING_ &&
        ev->xselection.selection == d->a_xdnd_selection &&
        ev->xselection.requestor == d->fetch_target_win) {
        if (ev->xselection.property == 0ul) {
            if (d->fetch_type_idx < d->xdnd.types.count &&
                ev->xselection.target == (LnvX11CAtom_)d->xdnd.types.items[d->fetch_type_idx].wire_id) {
                lnv_x11i_finish_fetch_(p, LNV_ERR_IO);
            }
        } else if (ev->xselection.property == d->a_prop) {
            bool done = false, empty = false;
            LnvResult res = LNV_OK;
            (void)lnv_x11i_read_selection_prop_(p, ev->xselection.requestor, ev->xselection.property,
                                                true, &done, &res, &empty);
            if (done) lnv_x11i_finish_fetch_(p, res);
        }
        return false;
    }

    if (ev->type == LNV_X11C_PROPERTY_NOTIFY_ &&
        d->xdnd.phase == LNV_XDND_IN_FETCHING_ &&
        d->recv.incr_started &&
        ev->xproperty.window == d->fetch_target_win &&
        ev->xproperty.atom == d->a_prop &&
        ev->xproperty.state == LNV_X11C_PROP_NEW_VALUE_) {
        bool done = false, empty = false;
        LnvResult res = LNV_OK;
        (void)lnv_x11i_read_selection_prop_(p, ev->xproperty.window, ev->xproperty.atom,
                                            false, &done, &res, &empty);
        if (res != LNV_OK) {
            lnv_x11i_finish_fetch_(p, res);
        } else if (empty) {
            lnv_x11i_finish_fetch_(p, LNV_OK);
        }
        return false;
    }

    return true;
}

/* ==== Window & platform lifecycle ============================================================= */

static void lnv_x11i_ensure_window_(struct LnvDropIn_ *d, LnvPlatformWindow *w)
{
    LnvX11Xid_ xwin = lnv_x11i_window_xid_(w);
    LnvX11CWinAttr_ attr;
    LnvX11ErrorHandlerFn_ prev;
    unsigned long ver = 5ul;
    if (d == NULL || d->api == NULL || d->dpy == NULL || xwin == 0ul) return;
    prev = lnv_x11c_trap_begin_(d->api);
    (void)d->api->change_property(d->dpy, xwin, d->a_xdnd_aware, LNV_X11C_XA_ATOM_, 32,
                                  LNV_X11C_PROP_REPLACE_, (const unsigned char *)&ver, 1);
    memset(&attr, 0, sizeof(attr));
    if (d->api->get_window_attributes(d->dpy, xwin, &attr) != 0) {
        (void)d->api->select_input(d->dpy, xwin, attr.your_event_mask | LNV_X11C_PROP_CHANGE_MASK_);
    }
    (void)d->api->flush(d->dpy);
    (void)lnv_x11c_trap_end_(d->api, d->dpy, prev);
}

static void lnv_x11i_pump_(LnvPlatform *p)
{
    struct LnvDropIn_ *d = (p != NULL) ? p->drop_in : NULL;
    if (d == NULL || d->xdnd.phase != LNV_XDND_IN_FETCHING_) return;
    if (lnv_unix_recv_expired_(&d->recv, lnv_time_now_ns())) {
        lnv_x11i_finish_fetch_(p, LNV_ERR_TIMEOUT);
    }
}

static bool lnv_x11i_busy_(const LnvPlatform *p)
{
    const struct LnvDropIn_ *d = (p != NULL) ? p->drop_in : NULL;
    return d != NULL && d->xdnd.phase == LNV_XDND_IN_FETCHING_;
}

static void lnv_x11i_end_(LnvPlatform *p);

static LnvResult lnv_x11i_drop_window_(LnvPlatform *p, LnvPlatformWindow *w, bool on)
{
    struct LnvDropIn_ *d = (p != NULL) ? p->drop_in : NULL;
    if (d == NULL) return LNV_OK;
    if (w == NULL) {
        lnv_x11i_end_(p);
        return LNV_OK;
    }
    if (on) {
        lnv_x11i_ensure_window_(d, w);
        return LNV_OK;
    }
    /* Window closing: abort any drag/fetch targeting it with NO LEAVE callback (RFC-0040 §6.1). */
    {
        LnvX11Xid_ xwin = lnv_x11i_window_xid_(w);
        bool was_fetching = d->xdnd.phase == LNV_XDND_IN_FETCHING_ && d->fetch_target_win == xwin;
        LnvX11Xid_ src_win = d->fetch_source_win;
        if (lnv_xdnd_in_window_closed_(&d->xdnd, (uint64_t)xwin)) {
            p->own_drag_moves = false;
            if (was_fetching) {
                lnv_unix_recv_free_(&d->recv);
                lnv_x11i_send_finished_(d, src_win, xwin, false, 0ull);
                d->fetch_target_win = 0ul;
                d->fetch_source_win = 0ul;
                d->fetch_type_idx = 0u;
            }
        }
    }
    return LNV_OK;
}

static void lnv_x11i_end_(LnvPlatform *p)
{
    struct LnvDropIn_ *d = (p != NULL) ? p->drop_in : NULL;
    if (d == NULL) return;
    if (d->hook_installed) {
        lnv_x11_hook_set_(LNV_X11_HOOK_DROP_IN_, NULL, NULL);
        d->hook_installed = false;
    }
    if (d->xdnd.phase == LNV_XDND_IN_FETCHING_) {
        lnv_unix_recv_free_(&d->recv);
        lnv_x11i_send_finished_(d, d->fetch_source_win, d->fetch_target_win, false, 0ull);
    }
    p->own_drag_moves = false;
    lnv_free(p->allocator, d, sizeof(struct LnvDropIn_), LNV_ALIGNOF(struct LnvDropIn_));
    p->drop_in = NULL;
    p->drop_window = NULL;
    p->drop_in_pump = NULL;
    p->drop_in_end = NULL;
    p->drop_in_busy = NULL;
    SDL_SetEventEnabled(SDL_EVENT_DROP_FILE, true);
    SDL_SetEventEnabled(SDL_EVENT_DROP_TEXT, true);
}

LnvResult lnv_x11_set_drop_handler_(LnvPlatform *p, LnvDropFn fn, void *user, const char *name)
{
    struct LnvDropIn_ *d;
    const LnvX11CApi_ *api;
    void *dpy;
    LnvPlatformWindow *w;

    if (fn == NULL) {
        if (p->drop_in != NULL) lnv_x11i_end_(p);
        return LNV_OK;
    }
    if (p->drop_in != NULL) {
        p->drop_in->fn = fn;
        p->drop_in->user = user;
        return LNV_OK;
    }
    if (!lnv_x11c_is_x11_driver_()) return LNV_ERR_UNSUPPORTED;
    api = lnv_x11c_api_();
    dpy = lnv_x11c_sdl_display_();
    if (api == NULL || dpy == NULL) return LNV_ERR_UNSUPPORTED;

    d = (struct LnvDropIn_ *)lnv_alloc(p->allocator, sizeof(struct LnvDropIn_), LNV_ALIGNOF(struct LnvDropIn_));
    if (d == NULL) return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", name);
    memset(d, 0, sizeof(*d));
    d->fn = fn;
    d->user = user;
    d->api = api;
    d->dpy = dpy;
    d->a_xdnd_aware = api->intern_atom(dpy, "XdndAware", 0);
    d->a_xdnd_enter = api->intern_atom(dpy, "XdndEnter", 0);
    d->a_xdnd_position = api->intern_atom(dpy, "XdndPosition", 0);
    d->a_xdnd_status = api->intern_atom(dpy, "XdndStatus", 0);
    d->a_xdnd_leave = api->intern_atom(dpy, "XdndLeave", 0);
    d->a_xdnd_drop = api->intern_atom(dpy, "XdndDrop", 0);
    d->a_xdnd_finished = api->intern_atom(dpy, "XdndFinished", 0);
    d->a_xdnd_type_list = api->intern_atom(dpy, "XdndTypeList", 0);
    d->a_xdnd_action_list = api->intern_atom(dpy, "XdndActionList", 0);
    d->a_xdnd_selection = api->intern_atom(dpy, "XdndSelection", 0);
    d->a_incr = api->intern_atom(dpy, "INCR", 0);
    d->act_atoms.copy = (uint64_t)api->intern_atom(dpy, "XdndActionCopy", 0);
    d->act_atoms.move = (uint64_t)api->intern_atom(dpy, "XdndActionMove", 0);
    d->act_atoms.link = (uint64_t)api->intern_atom(dpy, "XdndActionLink", 0);
    d->act_atoms.ask = (uint64_t)api->intern_atom(dpy, "XdndActionAsk", 0);
    d->act_atoms.priv = (uint64_t)api->intern_atom(dpy, "XdndActionPrivate", 0);
    if (d->a_xdnd_aware == 0ul || d->a_xdnd_enter == 0ul || d->a_xdnd_position == 0ul ||
        d->a_xdnd_status == 0ul || d->a_xdnd_leave == 0ul || d->a_xdnd_drop == 0ul ||
        d->a_xdnd_finished == 0ul || d->a_xdnd_selection == 0ul) {
        lnv_free(p->allocator, d, sizeof(struct LnvDropIn_), LNV_ALIGNOF(struct LnvDropIn_));
        return lnv_platform_fail_(p, LNV_ERR_IO, "%s: failed to intern X11 XDND atoms", name);
    }
    lnv_xdnd_in_reset_(&d->xdnd);
    p->drop_in = d;
    p->drop_window = lnv_x11i_drop_window_;
    p->drop_in_pump = lnv_x11i_pump_;
    p->drop_in_end = lnv_x11i_end_;
    p->drop_in_busy = lnv_x11i_busy_;
    SDL_SetEventEnabled(SDL_EVENT_DROP_FILE, false);
    SDL_SetEventEnabled(SDL_EVENT_DROP_TEXT, false);
    for (w = p->windows; w != NULL; w = w->next) lnv_x11i_ensure_window_(d, w);
    lnv_x11_hook_set_(LNV_X11_HOOK_DROP_IN_, lnv_x11i_hook_, p);
    d->hook_installed = true;
    return LNV_OK;
}

#endif /* __linux__ && !__ANDROID__ && LNV_PLATFORM_HAS_SDL3 */
