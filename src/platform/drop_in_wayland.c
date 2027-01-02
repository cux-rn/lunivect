/*
 * Lunivect Platform - Wayland incoming drag-and-drop (RFC-0040 §6.3, §9, §10, PR #7).
 * SPDX-License-Identifier: MIT
 *
 * Linked ONLY when lnv_platform_set_drop_handler() is called (zero-linked from hello-ui).
 * Consumes drag_out_wayland.c's unified platform-thread hover-queue engine (where wl_data_offer.receive
 * is already sent and flushed in wl_data_device.drop BEFORE SDL destroys its offer), translates
 * events to LnvDropInput/LnvDropReply, uses the compositor's final negotiated dnd_action as DROP
 * proposed, and reports LNV_ERR_IO if a cancelled source yields 0 bytes.
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1
#endif
#include "drop_in.h"
#include "wayland_internal.h"

#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)

#include <SDL3/SDL.h>

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

typedef enum LnvWlDropPhase_ {
    LNV_WLI_IDLE_ = 0,
    LNV_WLI_OVER_ = 1,
    LNV_WLI_FETCHING_ = 2
} LnvWlDropPhase_;

typedef struct LnvWlDropIn_ {
    LnvPlatform *p;
    LnvWlDragState_ *st;
    LnvDropFn fn;
    void *user;
    bool hooks_installed;

    LnvWlDropPhase_ phase;
    uint32_t session_gen;
    uint32_t enter_serial;
    uint64_t target_wid;
    LnvVec2 last_pos;
    LnvWlOffer_ *offer;             /* held ref during OVER or FETCHING */
    LnvUnixTypeList_ dnd_types;     /* plain-text aliases collapsed to "text/plain" */
    bool has_files;
    bool is_own_drag;
    bool app_fixed_action;          /* app disagreed with proposed once during this enter: stop widening */
    LnvDragAction last_allowed;
    LnvDragAction last_proposed;
    LnvDragAction drop_proposed;    /* compositor's final dnd_action snapshotted at DROP */
    LnvDragAction accepted_action;
    uint32_t accepted_type;
    bool accepted;
    bool saw_leave_after_drop;

    int fetch_fd;
    uint32_t fetch_type_idx;
    LnvUnixRecvBuf_ recv;
} LnvWlDropIn_;

static LnvWlDropIn_ *lnv_wli_get_(LnvPlatform *p)
{
    return (p != NULL) ? (LnvWlDropIn_ *)(void *)p->drop_in : NULL;
}

static LnvPlatformWindow *lnv_wli_find_window_by_surface_(LnvPlatform *p, struct wl_surface *surface)
{
    LnvPlatformWindow *w;
    if (p == NULL || surface == NULL) return NULL;
    for (w = p->windows; w != NULL; w = w->next) {
        SDL_Window *sw;
        struct wl_surface *ws;
        if (w->deferred_destroy || w->native_lost) continue;
        sw = (SDL_Window *)lnv_sdl_window_handle_(w);
        if (sw == NULL) continue;
        ws = (struct wl_surface *)SDL_GetPointerProperty(SDL_GetWindowProperties(sw),
                                                         SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, NULL);
        if (ws == surface) return w;
    }
    return NULL;
}

static LnvPlatformWindow *lnv_wli_find_window_by_id_(LnvPlatform *p, uint64_t wid)
{
    LnvPlatformWindow *w;
    if (p == NULL || wid == 0ull) return NULL;
    for (w = p->windows; w != NULL; w = w->next) {
        if (!w->deferred_destroy && !w->native_lost && w->id == wid) return w;
    }
    return NULL;
}

static void *lnv_wli_own_session_(const LnvPlatform *p, const LnvWlDropIn_ *d)
{
    if (p == NULL || d == NULL || !d->is_own_drag || p->active_drag_payload == NULL) return NULL;
    return p->active_drag_payload->session;
}

static void lnv_wli_reset_(LnvWlDropIn_ *d, bool destroy_offer_proxy)
{
    if (d->fetch_fd >= 0) {
        (void)close(d->fetch_fd);
        d->fetch_fd = -1;
    }
    lnv_unix_recv_free_(&d->recv);
    if (d->offer != NULL) {
        if (destroy_offer_proxy) lnv_wl_core_offer_destroy_proxy_(d->offer);
        lnv_wl_core_offer_unref_(d->offer);
        d->offer = NULL;
    }
    d->phase = LNV_WLI_IDLE_;
    d->enter_serial = 0u;
    d->target_wid = 0ull;
    d->has_files = false;
    d->is_own_drag = false;
    d->app_fixed_action = false;
    d->accepted = false;
    d->saw_leave_after_drop = false;
    d->accepted_action = LNV_DRAG_ACTION_NONE;
    d->accepted_type = 0u;
    d->last_allowed = LNV_DRAG_ACTION_NONE;
    d->last_proposed = LNV_DRAG_ACTION_NONE;
    d->drop_proposed = LNV_DRAG_ACTION_NONE;
    lnv_unix_types_init_(&d->dnd_types);
}

static LnvDropReply lnv_wli_tell_(LnvPlatform *p, const LnvDropInput *in)
{
    LnvWlDropIn_ *d = lnv_wli_get_(p);
    LnvDropReply reply;
    reply.action = LNV_DRAG_ACTION_NONE;
    reply.type = 0u;
    if (d == NULL || d->fn == NULL) return reply;
    lnv_platform_call_out_(p, true);
    d->fn(d->user, in, &reply);
    lnv_platform_call_back_(p, true);
    p->woken = true;
    return reply;
}

static LnvDropInput lnv_wli_make_input_(LnvPlatform *p, const LnvWlDropIn_ *d, LnvDropPhase phase,
                                        LnvDragAction allowed, LnvDragAction proposed)
{
    LnvDropInput in;
    memset(&in, 0, sizeof(in));
    in.size = (uint32_t)sizeof(in);
    in.phase = phase;
    in.window_id = d->target_wid;
    in.position = d->last_pos;
    in.mods = lnv_wl_core_mods_(d->st);
    in.allowed = allowed;
    in.proposed = proposed;
    in.types = d->dnd_types.count > 0u ? d->dnd_types.names : NULL;
    in.type_count = d->dnd_types.count;
    in.session = lnv_wli_own_session_(p, d);
    return in;
}

static void lnv_wli_compute_actions_(const LnvWlDropIn_ *d, LnvDragAction *out_allowed, LnvDragAction *out_proposed)
{
    LnvDragAction allowed = LNV_DRAG_ACTION_NONE;
    LnvDragAction proposed = LNV_DRAG_ACTION_NONE;
    const LnvWlOffer_ *o = d->offer;
    if (o != NULL && o->has_source_actions) {
        if ((o->source_actions & LNV_WL_DND_ACTION_COPY_) != 0u) allowed |= LNV_DRAG_ACTION_COPY;
        if ((o->source_actions & LNV_WL_DND_ACTION_MOVE_) != 0u) allowed |= LNV_DRAG_ACTION_MOVE;
        if ((o->source_actions & LNV_WL_DND_ACTION_ASK_) != 0u) allowed |= LNV_DRAG_ACTION_COPY;
        if ((o->dnd_action & LNV_WL_DND_ACTION_MOVE_) != 0u) proposed = LNV_DRAG_ACTION_MOVE;
        else if ((o->dnd_action & LNV_WL_DND_ACTION_COPY_) != 0u) proposed = LNV_DRAG_ACTION_COPY;
    } else {
        allowed = LNV_DRAG_ACTION_COPY;
        proposed = LNV_DRAG_ACTION_COPY;
    }
    /* RFC-0040 §6.3: external files NEVER allow MOVE on Wayland (only COPY/LINK). */
    if (d->has_files && !d->is_own_drag) {
        allowed &= ~LNV_DRAG_ACTION_MOVE;
        proposed &= ~LNV_DRAG_ACTION_MOVE;
    }
    if (proposed == LNV_DRAG_ACTION_NONE || (proposed & allowed) == 0u) {
        if ((allowed & LNV_DRAG_ACTION_COPY) != 0u) proposed = LNV_DRAG_ACTION_COPY;
        else if ((allowed & LNV_DRAG_ACTION_MOVE) != 0u) proposed = LNV_DRAG_ACTION_MOVE;
    }
    *out_allowed = allowed;
    *out_proposed = proposed;
}

static void lnv_wli_send_reply_(LnvPlatform *p, LnvWlDropIn_ *d, LnvDragAction allowed,
                                LnvDragAction proposed, LnvDropReply reply, bool *out_own_moves)
{
    bool ok = false;
    uint32_t wl_acts = LNV_WL_DND_ACTION_NONE_;
    uint32_t wl_pref = LNV_WL_DND_ACTION_NONE_;
    const char *accept_mime = NULL;

    *out_own_moves = false;
    d->accepted = false;
    d->accepted_action = LNV_DRAG_ACTION_NONE;
    d->accepted_type = 0u;

    if (reply.action != LNV_DRAG_ACTION_NONE && reply.type < d->dnd_types.count) {
        if ((reply.action & allowed) != 0u) {
            bool both_allowed = !d->has_files &&
                                ((allowed & (LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE)) ==
                                 (LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE));
            ok = true;
            d->accepted_action = reply.action;
            if (reply.action != proposed) {
                /* Once app overrides proposed, report only app's action until leave to avoid oscillation (KI-2405). */
                d->app_fixed_action = true;
            }
            wl_pref = (reply.action == LNV_DRAG_ACTION_MOVE) ? LNV_WL_DND_ACTION_MOVE_ : LNV_WL_DND_ACTION_COPY_;
            wl_acts = (both_allowed && !d->app_fixed_action)
                          ? (LNV_WL_DND_ACTION_COPY_ | LNV_WL_DND_ACTION_MOVE_)
                          : wl_pref;
        } else if (d->is_own_drag && reply.action == LNV_DRAG_ACTION_MOVE) {
            /* RFC-0040 §3.3: own window may MOVE even when external allowed only exposes COPY. */
            ok = true;
            d->accepted_action = LNV_DRAG_ACTION_MOVE;
            *out_own_moves = true;
            wl_acts = LNV_WL_DND_ACTION_COPY_;
            wl_pref = LNV_WL_DND_ACTION_COPY_;
        }
    }

    if (ok) {
        d->accepted = true;
        d->accepted_type = reply.type;
        accept_mime = d->dnd_types.items[reply.type].wire_name;
    }

    lnv_wl_core_dnd_set_accept_(d->st, d->offer, d->enter_serial, accept_mime, wl_acts, wl_pref,
                                lnv_wli_own_session_(p, d) != NULL);
}

/* On MOVE the source deletes what it offered once we say `finish`. When the compositor settled on MOVE and
 * the program copied in the end, the offer is destroyed without it: the source keeps its content. */
static bool lnv_wli_may_finish_(const LnvWlDropIn_ *d, LnvDragAction done)
{
    return d->offer == NULL || !d->offer->has_source_actions ||
           d->offer->dnd_action != LNV_WL_DND_ACTION_MOVE_ || done == LNV_DRAG_ACTION_MOVE;
}

static void lnv_wli_emit_leave_(LnvPlatform *p)
{
    LnvWlDropIn_ *d = lnv_wli_get_(p);
    LnvDropInput in;
    if (d == NULL || d->phase != LNV_WLI_OVER_) return;
    if (lnv_wli_find_window_by_id_(p, d->target_wid) == NULL) return; /* no LEAVE for closed window */
    in = lnv_wli_make_input_(p, d, LNV_DROP_PHASE_LEAVE, d->last_allowed, d->last_proposed);
    (void)lnv_wli_tell_(p, &in);
}

static void lnv_wli_finish_fetch_(LnvPlatform *p, LnvResult res)
{
    LnvWlDropIn_ *d = lnv_wli_get_(p);
    LnvPlatformWindow *w;
    LnvDropInput in;
    LnvDropReply reply;
    uint8_t *raw = NULL;
    size_t raw_len = 0u, raw_cap = 0u;
    LnvTransferFiles_ files;
    bool has_files_out = false;
    bool accepted_fin = false;

    if (d == NULL || d->phase != LNV_WLI_FETCHING_) return;
    if (d->fetch_fd >= 0) {
        (void)close(d->fetch_fd);
        d->fetch_fd = -1;
    }
    if (res == LNV_OK) {
        lnv_unix_recv_take_(&d->recv, &raw, &raw_len, &raw_cap);
    } else {
        lnv_unix_recv_free_(&d->recv);
    }
    memset(&files, 0, sizeof(files));

    w = lnv_wli_find_window_by_id_(p, d->target_wid);
    if (w == NULL || d->fetch_type_idx >= d->dnd_types.count) {
        if (raw != NULL) lnv_free(p->allocator, raw, raw_cap, 1u);
        lnv_wl_core_dnd_finish_offer_(d->st, d->offer, false);
        lnv_wli_reset_(d, true);
        return;
    }

    /* DROP proposed uses the compositor's final negotiated dnd_action, not app's last reply. */
    in = lnv_wli_make_input_(p, d, LNV_DROP_PHASE_DROP, d->last_allowed, d->drop_proposed);
    in.type = d->dnd_types.names[d->fetch_type_idx];
    in.result = res;

    if (res == LNV_OK) {
        const LnvUnixTypeEntry_ *te = &d->dnd_types.items[d->fetch_type_idx];
        if (te->kind != LNV_UNIX_TYPE_BYTES_) {
            uint8_t *clean = NULL;
            size_t clean_len = 0u, clean_cap = 0u;
            LnvResult tr = lnv_unix_decode_text_(p->allocator, te->kind, raw, raw_len, &clean, &clean_len, &clean_cap);
            if (raw != NULL) lnv_free(p->allocator, raw, raw_cap, 1u);
            raw = clean;
            raw_len = clean_len;
            raw_cap = clean_cap;
            if (tr != LNV_OK) in.result = tr;
        } else if (strcmp(te->canon, "text/uri-list") == 0) {
            LnvResult fr = lnv_transfer_decode_uri_list_(p->allocator, raw, raw_len, false, &files);
            if (fr != LNV_OK) {
                in.result = fr;
            } else {
                has_files_out = true;
                in.files = files.paths;
                in.file_count = files.count;
                in.skipped = files.skipped;
            }
        }
        if (in.result == LNV_OK) {
            in.data = (raw_len > 0u) ? raw : NULL;
            in.data_size = raw_len;
        }
    }

    reply = lnv_wli_tell_(p, &in);
    if (has_files_out) lnv_transfer_files_free_(p->allocator, &files);
    if (raw != NULL) lnv_free(p->allocator, raw, raw_cap, 1u);

    d = lnv_wli_get_(p);
    if (d == NULL) return;
    accepted_fin = (in.result == LNV_OK && reply.action != LNV_DRAG_ACTION_NONE &&
                    ((reply.action & d->last_allowed) != 0u ||
                     (d->is_own_drag && reply.action == LNV_DRAG_ACTION_MOVE)) &&
                    lnv_wli_may_finish_(d, reply.action));
    lnv_wl_core_dnd_finish_offer_(d->st, d->offer, accepted_fin);
    lnv_wli_reset_(d, true);
}

static void lnv_wli_ask_over_(LnvPlatform *p)
{
    LnvWlDropIn_ *d = lnv_wli_get_(p);
    LnvDragAction allowed = LNV_DRAG_ACTION_NONE, proposed = LNV_DRAG_ACTION_NONE;
    LnvDropInput in;
    LnvDropReply reply;
    bool own_moves = false;

    if (d == NULL || d->phase != LNV_WLI_OVER_) return;
    lnv_wli_compute_actions_(d, &allowed, &proposed);
    d->last_allowed = allowed;
    d->last_proposed = proposed;
    if (lnv_wli_find_window_by_id_(p, d->target_wid) == NULL ||
        d->dnd_types.count == 0u || allowed == LNV_DRAG_ACTION_NONE) {
        reply.action = LNV_DRAG_ACTION_NONE;
        reply.type = 0u;
        lnv_wli_send_reply_(p, d, allowed, proposed, reply, &own_moves);
        return;
    }
    in = lnv_wli_make_input_(p, d, LNV_DROP_PHASE_OVER, allowed, proposed);
    reply = lnv_wli_tell_(p, &in);
    d = lnv_wli_get_(p);
    if (d == NULL || d->phase != LNV_WLI_OVER_) return;
    if (lnv_wli_find_window_by_id_(p, d->target_wid) == NULL) {
        reply.action = LNV_DRAG_ACTION_NONE;
        reply.type = 0u;
    }
    lnv_wli_send_reply_(p, d, allowed, proposed, reply, &own_moves);
    p->own_drag_moves = own_moves;
}

/* ==== Hooks invoked from drag_out_wayland.c (always on platform thread, outside SDL) ========= */

static void lnv_wli_on_enter_(void *user, uint32_t serial, struct wl_surface *surface,
                              lnv_wl_fixed_t_ x, lnv_wl_fixed_t_ y, LnvWlOffer_ *offer, uint32_t session_gen)
{
    LnvPlatform *p = (LnvPlatform *)user;
    LnvWlDropIn_ *d = lnv_wli_get_(p);
    LnvPlatformWindow *w;
    uint32_t i;

    if (d == NULL) return;
    /* Reject overlapping drags while fetching an active drop. */
    if (d->phase == LNV_WLI_FETCHING_) {
        lnv_wl_core_dnd_set_accept_(d->st, offer, serial, NULL, 0u, 0u, false);
        lnv_wl_core_dnd_leave_hover_(d->st, session_gen);
        return;
    }
    if (d->phase == LNV_WLI_OVER_) {
        lnv_wli_emit_leave_(p);
        d = lnv_wli_get_(p);
        if (d == NULL) return;
        lnv_wli_reset_(d, true);
    }

    w = lnv_wli_find_window_by_surface_(p, surface);
    if (w == NULL || offer == NULL) {
        lnv_wl_core_dnd_leave_hover_(d->st, session_gen);
        return;
    }

    d->phase = LNV_WLI_OVER_;
    d->session_gen = session_gen;
    d->enter_serial = serial;
    d->target_wid = w->id;
    d->last_pos.x = (float)((double)x / 256.0);
    d->last_pos.y = (float)((double)y / 256.0);
    d->offer = offer;
    lnv_wl_core_offer_ref_(offer);
    d->is_own_drag = lnv_wl_core_is_own_drag_active_(d->st) &&
                     p->active_drag_payload != NULL && p->active_drag_payload->session != NULL;
    lnv_unix_types_init_(&d->dnd_types);
    d->has_files = false;
    d->app_fixed_action = false;
    for (i = 0u; i < offer->types.count; ++i) {
        (void)lnv_unix_types_add_(&d->dnd_types, 0ull, offer->types.items[i].wire_name, true);
        if (strcmp(offer->types.items[i].canon, "text/uri-list") == 0) d->has_files = true;
    }
    lnv_wli_ask_over_(p);
}

static void lnv_wli_on_motion_(void *user, lnv_wl_fixed_t_ x, lnv_wl_fixed_t_ y)
{
    LnvPlatform *p = (LnvPlatform *)user;
    LnvWlDropIn_ *d = lnv_wli_get_(p);
    if (d == NULL || d->phase != LNV_WLI_OVER_) return;
    d->last_pos.x = (float)((double)x / 256.0);
    d->last_pos.y = (float)((double)y / 256.0);
    lnv_wli_ask_over_(p);
}

static void lnv_wli_on_leave_(void *user, bool during_drop)
{
    LnvPlatform *p = (LnvPlatform *)user;
    LnvWlDropIn_ *d = lnv_wli_get_(p);
    if (d == NULL) return;
    if (d->phase == LNV_WLI_FETCHING_) {
        /* Record post-drop leave (source cancelled or GNOME) without cancelling non-empty reads. */
        d->saw_leave_after_drop = true;
        return;
    }
    if (during_drop || d->phase != LNV_WLI_OVER_) return;
    {
        uint32_t gen = d->session_gen;
        lnv_wli_emit_leave_(p);
        d = lnv_wli_get_(p);
        if (d != NULL) {
            lnv_wl_core_dnd_leave_hover_(d->st, gen);
            lnv_wli_reset_(d, true);
        }
    }
}

static void lnv_wli_on_drop_(void *user, lnv_wl_fixed_t_ x, lnv_wl_fixed_t_ y, int early_fd,
                             const char *early_wire_mime, bool saw_leave_after_drop)
{
    LnvPlatform *p = (LnvPlatform *)user;
    LnvWlDropIn_ *d = lnv_wli_get_(p);
    LnvPlatformWindow *w;
    LnvDragAction allowed = LNV_DRAG_ACTION_NONE, proposed = LNV_DRAG_ACTION_NONE;
    uint32_t gen;

    if (d == NULL || d->phase != LNV_WLI_OVER_) {
        if (early_fd >= 0) (void)close(early_fd);
        return;
    }
    gen = d->session_gen;
    d->last_pos.x = (float)((double)x / 256.0);
    d->last_pos.y = (float)((double)y / 256.0);
    lnv_wl_core_dnd_leave_hover_(d->st, gen);

    w = lnv_wli_find_window_by_id_(p, d->target_wid);
    if (w == NULL || !d->accepted || d->accepted_type >= d->dnd_types.count ||
        d->offer == NULL || d->offer->proxy == NULL || d->offer->finished) {
        if (early_fd >= 0) (void)close(early_fd);
        if (w != NULL) lnv_wli_emit_leave_(p);
        d = lnv_wli_get_(p);
        if (d != NULL) {
            lnv_wl_core_dnd_finish_offer_(d->st, d->offer, false);
            lnv_wli_reset_(d, true);
        }
        return;
    }

    /* Snapshot compositor's final negotiated dnd_action as proposed for both final OVER & DROP. */
    lnv_wli_compute_actions_(d, &allowed, &proposed);
    d->last_allowed = allowed;
    d->drop_proposed = proposed;

    /* Final OVER check right before DROP (RFC-0040 §6.1). */
    {
        LnvDropInput in = lnv_wli_make_input_(p, d, LNV_DROP_PHASE_OVER, allowed, proposed);
        LnvDropReply reply = lnv_wli_tell_(p, &in);
        bool ok = false;
        d = lnv_wli_get_(p);
        if (d == NULL || d->phase != LNV_WLI_OVER_) {
            if (early_fd >= 0) (void)close(early_fd);
            return;
        }
        w = lnv_wli_find_window_by_id_(p, d->target_wid);
        if (w != NULL && reply.action != LNV_DRAG_ACTION_NONE && reply.type < d->dnd_types.count &&
            ((reply.action & allowed) != 0u || (d->is_own_drag && reply.action == LNV_DRAG_ACTION_MOVE))) {
            ok = true;
            d->accepted_action = reply.action;
            d->accepted_type = reply.type;
            p->own_drag_moves = (d->is_own_drag && reply.action == LNV_DRAG_ACTION_MOVE &&
                                 (allowed & LNV_DRAG_ACTION_MOVE) == 0u);
        }
        if (!ok) {
            if (early_fd >= 0) (void)close(early_fd);
            if (w != NULL) lnv_wli_emit_leave_(p);
            d = lnv_wli_get_(p);
            if (d != NULL) {
                lnv_wl_core_dnd_finish_offer_(d->st, d->offer, false);
                lnv_wli_reset_(d, true);
            }
            return;
        }
    }

    /* Own drag between our windows: deliver DROP directly via session without pipe transfer. */
    if (d->is_own_drag && lnv_wli_own_session_(p, d) != NULL) {
        LnvDropInput din = lnv_wli_make_input_(p, d, LNV_DROP_PHASE_DROP, d->last_allowed, d->drop_proposed);
        LnvDropReply dreply;
        bool fin_ok;
        if (early_fd >= 0) (void)close(early_fd);
        lnv_wl_core_note_own_drop_(d->st);
        din.type = d->dnd_types.names[d->accepted_type];
        din.result = LNV_OK;
        dreply = lnv_wli_tell_(p, &din);
        d = lnv_wli_get_(p);
        if (d == NULL) return;
        fin_ok = (dreply.action != LNV_DRAG_ACTION_NONE && lnv_wli_may_finish_(d, dreply.action));
        lnv_wl_core_dnd_finish_offer_(d->st, d->offer, fin_ok);
        lnv_wli_reset_(d, true);
        return;
    }
    if (d->is_own_drag) lnv_wl_core_note_own_drop_(d->st);

    /* External drop: reuse the pipe already started in wl_data_device.drop when the MIME matches. */
    {
        const char *want_wire = d->dnd_types.items[d->accepted_type].wire_name;
        d->phase = LNV_WLI_FETCHING_;
        d->fetch_type_idx = d->accepted_type;
        d->saw_leave_after_drop = saw_leave_after_drop;
        lnv_unix_recv_init_(&d->recv, p->allocator, lnv_time_now_ns(),
                            LNV_UNIX_IDLE_TIMEOUT_NS_, LNV_UNIX_TOTAL_TIMEOUT_NS_);
        if (early_fd >= 0 && early_wire_mime != NULL && strcmp(early_wire_mime, want_wire) == 0) {
            d->fetch_fd = early_fd;
        } else {
            const LnvWlApi_ *api = lnv_wl_core_api_(d->st);
            int fds[2];
            if (early_fd >= 0) (void)close(early_fd);
            if (!lnv_wl_core_make_recv_pipe_(fds)) {
                lnv_wli_finish_fetch_(p, LNV_ERR_IO);
                return;
            }
            d->fetch_fd = fds[0];
            api->proxy_marshal((struct wl_proxy *)d->offer->proxy, LNV_WL_DATA_OFFER_RECEIVE_,
                               want_wire, fds[1]);
            (void)api->display_flush(lnv_wl_core_display_(d->st));
            (void)close(fds[1]);
        }
    }
}

/* ==== Pump / busy / teardown callbacks wired to LnvPlatform ================================== */

static void lnv_wli_pump_(LnvPlatform *p)
{
    LnvWlDropIn_ *d = lnv_wli_get_(p);
    if (d == NULL) return;
    if (d->phase == LNV_WLI_OVER_ && lnv_wli_find_window_by_id_(p, d->target_wid) == NULL) {
        lnv_wl_core_dnd_leave_hover_(d->st, d->session_gen);
        lnv_wl_core_dnd_finish_offer_(d->st, d->offer, false);
        lnv_wli_reset_(d, true);
        return;
    }
    if (d->phase == LNV_WLI_FETCHING_ && d->fetch_fd >= 0) {
        int64_t now = lnv_time_now_ns();
        uint32_t iters = 0u;
        while (iters < 32u) {
            uint8_t tmp[16384];
            ssize_t n = read(d->fetch_fd, tmp, sizeof(tmp));
            if (n > 0) {
                LnvResult ar = lnv_unix_recv_append_(&d->recv, tmp, (size_t)n, now);
                if (ar != LNV_OK) {
                    lnv_wli_finish_fetch_(p, ar);
                    return;
                }
                iters++;
                continue;
            }
            if (n == 0) {
                bool source_gone = d->saw_leave_after_drop ||
                                   (d->offer != NULL && d->offer->has_source_actions &&
                                    d->offer->dnd_action == LNV_WL_DND_ACTION_NONE_);
                lnv_wli_finish_fetch_(p, (d->recv.len == 0u && source_gone) ? LNV_ERR_IO : LNV_OK);
                return;
            }
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                if (lnv_unix_recv_expired_(&d->recv, now)) {
                    lnv_wli_finish_fetch_(p, LNV_ERR_TIMEOUT);
                }
                return;
            }
            lnv_wli_finish_fetch_(p, LNV_ERR_IO);
            return;
        }
    }
}

static bool lnv_wli_busy_(const LnvPlatform *p)
{
    const LnvWlDropIn_ *d = (p != NULL) ? (const LnvWlDropIn_ *)(const void *)p->drop_in : NULL;
    return d != NULL && d->phase == LNV_WLI_FETCHING_;
}

static void lnv_wli_end_(LnvPlatform *p)
{
    LnvWlDropIn_ *d = lnv_wli_get_(p);
    if (d == NULL) return;
    if (d->st != NULL) {
        if (d->phase == LNV_WLI_OVER_) lnv_wl_core_dnd_leave_hover_(d->st, d->session_gen);
        if (d->hooks_installed) lnv_wl_core_set_drop_hooks_(d->st, NULL);
        lnv_wl_core_set_keep_dd_(d->st, LNV_WL_KEEP_DD_DROP_, false);
    }
    lnv_wli_reset_(d, true);
    p->drop_in = NULL;
    p->drop_in_pump = NULL;
    p->drop_in_end = NULL;
    p->drop_in_busy = NULL;
    lnv_free(p->allocator, d, sizeof(LnvWlDropIn_), LNV_ALIGNOF(LnvWlDropIn_));
}

LnvResult lnv_wl_set_drop_handler_(LnvPlatform *p, LnvDropFn fn, void *user, const char *name)
{
    LnvWlDropIn_ *d = lnv_wli_get_(p);
    LnvWlDragState_ *st;
    LnvWlDropHooks_ hooks;

    if (fn == NULL) {
        if (d != NULL) lnv_wli_end_(p);
        return LNV_OK;
    }
    if (d != NULL) {
        d->fn = fn;
        d->user = user;
        return LNV_OK;
    }
    st = (LnvWlDragState_ *)lnv_sdl_wayland_drag_state_(p);
    if (st == NULL || !lnv_wl_core_has_seat_and_ddm_(st)) {
        return LNV_ERR_UNSUPPORTED; /* App asks everywhere: no error log on headless Wayland */
    }
    d = (LnvWlDropIn_ *)lnv_alloc(p->allocator, sizeof(LnvWlDropIn_), LNV_ALIGNOF(LnvWlDropIn_));
    if (d == NULL) return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", name);
    memset(d, 0, sizeof(*d));
    d->p = p;
    d->st = st;
    d->fn = fn;
    d->user = user;
    d->fetch_fd = -1;

    lnv_wl_core_set_keep_dd_(st, LNV_WL_KEEP_DD_DROP_, true);
    if (lnv_wl_core_ensure_dd_(st) == NULL) {
        lnv_wl_core_set_keep_dd_(st, LNV_WL_KEEP_DD_DROP_, false);
        lnv_free(p->allocator, d, sizeof(LnvWlDropIn_), LNV_ALIGNOF(LnvWlDropIn_));
        return lnv_platform_fail_(p, LNV_ERR_IO, "%s: wl_data_device unavailable", name);
    }
    hooks.user = p;
    hooks.on_enter = lnv_wli_on_enter_;
    hooks.on_motion = lnv_wli_on_motion_;
    hooks.on_leave = lnv_wli_on_leave_;
    hooks.on_drop = lnv_wli_on_drop_;
    lnv_wl_core_set_drop_hooks_(st, &hooks);
    d->hooks_installed = true;

    p->drop_in = (struct LnvDropIn_ *)(void *)d;
    p->drop_in_pump = lnv_wli_pump_;
    p->drop_in_end = lnv_wli_end_;
    p->drop_in_busy = lnv_wli_busy_;
    return LNV_OK;
}

#endif /* __linux__ && !__ANDROID__ && LNV_PLATFORM_HAS_SDL3 */
