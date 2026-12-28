/*
 * Fuzz target: drags of this UI, drags of the system over it, and handlers that destroy, cancel and start (RFC-0040 §14).
 * SPDX-License-Identifier: MIT
 *
 * The input is a list of steps. After each of them the books have to be right: one onDragFinish for each drag, an
 * onDragLeave or onDrop for each control that a drag has entered, and one `release` for each content. Two of the controls can be text
 * controls, whose selected text is dragged as well and which take what is dropped: what they have then is always text.
 */
#include "../../src/ui/ui_drag_internal.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define FUZZ_DROP_CHECK(c) \
    do {                   \
        if (!(c)) abort();  \
    } while (0)

#define FUZZ_DROP_NODES 6u
#define FUZZ_DROP_RECORDS 64u

typedef struct FuzzDropNode {
    LnvNode node;
    bool inside;                 /* has had onDragOver, and neither onDragLeave nor onDrop */
    uint8_t when;                /* the handler that does something: an event of the five, 0..4 */
    uint8_t what;
    uint8_t which;
} FuzzDropNode;

typedef struct FuzzDrop {
    const uint8_t *data;
    size_t size, at;
    LnvUi *ui;
    LnvNode board, popup;
    int64_t now;
    FuzzDropNode records[FUZZ_DROP_RECORDS];
    uint32_t record_count;
    uint32_t slot[FUZZ_DROP_NODES];  /* index of the record in use */
    uint32_t started, finished;
    bool texts;                      /* two of the nodes are text controls */
    bool shared;                     /* which show the same text of a model */
    bool shows[2];                   /* and only that: the field, the area */
    bool ours;                       /* the drag that runs is one of fuzz_drop_start, not of selected text */
    uint32_t begun;                  /* calls of fuzz_drop_start that did begin one */
    uint32_t offered, released;
    uint32_t depth;
    const LnvDropInput *in;          /* what is going on in lnv_ui_drop_input */
    /* the made-up system */
    LnvDataOffer out;
    void *session;
    LnvDragAction out_allowed;
    uint64_t out_id;
    bool has_out;
} FuzzDrop;

static LnvContext *g_fuzz_drop_ctx;
static LnvStore *g_fuzz_drop_store;

static void fuzz_drop_noop_log(void *user, const LnvLogRecord *record)
{
    (void)user;
    (void)record;
}

static const LnvLogSink g_fuzz_drop_log = { (uint32_t)sizeof(LnvLogSink), fuzz_drop_noop_log, NULL, LNV_LOG_OFF };

static uint8_t fuzz_drop_byte(FuzzDrop *f) { return f->at < f->size ? f->data[f->at++] : 0u; }

/* A place in and around the 256 x 256 of the window. */
static LnvVec2 fuzz_drop_point(FuzzDrop *f)
{
    float x = (float)fuzz_drop_byte(f) * 1.1f - 10.0f;
    return lnv_vec2(x, (float)fuzz_drop_byte(f) * 1.1f - 10.0f);
}

/* Longer than all of the others together, so that the characters of the types need another block. */
static const char g_fuzz_drop_long[] = "a/b; a-name-that-is-longer-than-all-of-the-others-together-and-still-can-be-a-type";
static const char *const g_fuzz_drop_types[] = { "text/plain", "text/uri-list", "image/png", "text/html", "app/x",
                                                 "no type",    "",              g_fuzz_drop_long };
static const char *const g_fuzz_drop_lists[] = { "",        "text/plain",           "app/x, text/*",
                                                 "*/*",     "text/uri-list,app/x",  "image/*" };
#if defined(_WIN32)
static const char *const g_fuzz_drop_files[] = { "C:\\a", "D:\\b c" };
#else
static const char *const g_fuzz_drop_files[] = { "/a", "/b c" };
#endif

static LnvResult fuzz_drop_provide(void *user, const char *type, LnvStrBuf *out)
{
    FuzzDrop *f = (FuzzDrop *)user;
    FUZZ_DROP_CHECK(strlen(type) <= LNV_TRANSFER_MAX_TYPE_LEN);
    if ((f->finished & 3u) == 3u) return LNV_ERR_IO;
    return lnv_strbuf_append_cstr(out, "file:///C:/x\r\nabc");
}

static void fuzz_drop_released(void *user) { ((FuzzDrop *)user)->released++; }

static LnvResult fuzz_drop_make_files(void *user)
{
    const FuzzDrop *f = (const FuzzDrop *)user;
    FUZZ_DROP_CHECK(f->released < f->offered);
    return (f->finished & 1u) != 0u ? LNV_ERR_IO : LNV_OK;
}

static void fuzz_drop_start(FuzzDrop *f, LnvNode source, uint8_t how)
{
    LnvUiDragDesc d = lnv_ui_drag_desc_default();
    LnvDataOffer offer = lnv_data_offer_default();
    const bool ours = f->ours;
    const uint32_t begun = f->begun;
    LnvResult r;
    if ((how & 1u) != 0u) {
        d.local_type = "app/x";
        d.local = f;
    }
    if ((how & 2u) != 0u) d.text = "text";
    if ((how & 4u) != 0u) {
        d.files = g_fuzz_drop_files;
        d.file_count = 2u;
    }
    if ((how & 8u) != 0u) {
        offer.types = g_fuzz_drop_types;
        offer.type_count = 4u;
        offer.provide = fuzz_drop_provide;
        offer.release = fuzz_drop_released;
        if ((how & 16u) != 0u) offer.make_files = fuzz_drop_make_files;
        offer.user = f;
        d.offer = &offer;
    }
    d.allowed = 1u + (LnvDragAction)((how >> 4u) & 7u) % 7u;
    if ((how & 0x80u) != 0u) d.flags = (LnvUiDragFlags)(how >> 4u) & 7u;
    if ((how & 0x0Cu) == 0x0Cu) d.preview = f->records[f->slot[how % FUZZ_DROP_NODES]].node;
    f->started++; /* onDragFinish can come before the function returns */
    f->ours = true;
    if ((how & 8u) != 0u) f->offered++;
    r = lnv_ui_start_drag(f->ui, source, &d);
    if (r != LNV_OK) {
        f->started--;
        /* If somebody began another drag from an event of this one, which was too late then, the other one runs now. */
        if (f->begun == begun) f->ours = ours;
        if ((how & 8u) != 0u) f->offered--;
    } else {
        f->begun++;
    }
}

static void fuzz_drop_handler(LnvUi *ui, LnvUiEvent *ev, void *user);

static void fuzz_drop_create(FuzzDrop *f, uint32_t i)
{
    static const LnvUiEventType types[] = { LNV_UI_EVENT_DRAG_PREPARE, LNV_UI_EVENT_DRAG_OVER, LNV_UI_EVENT_DRAG_LEAVE,
                                            LNV_UI_EVENT_DROP, LNV_UI_EVENT_DRAG_FINISH };
    static const LnvWidgetClassId kinds[] = { LNV_WIDGET_PANEL, LNV_WIDGET_BUTTON, LNV_WIDGET_ABSOLUTE, LNV_WIDGET_SCROLL_VIEW,
                                              LNV_WIDGET_PANEL, LNV_WIDGET_SLIDER };
    const LnvWidgetClassId kind = !f->texts || (i != 1u && i != 5u) ? kinds[i] : i == 1u ? LNV_WIDGET_TEXT_FIELD : LNV_WIDGET_TEXT_AREA;
    FuzzDropNode *n;
    LnvNode parent = i >= 2u && (i & 1u) == 0u ? f->records[f->slot[i - 2u]].node : f->board;
    size_t k;
    if (f->record_count == FUZZ_DROP_RECORDS) return;
    f->slot[i] = f->record_count++;
    n = &f->records[f->slot[i]];
    if (lnv_node_create(f->ui, kind, &n->node) != LNV_OK) return;
    if (lnv_node_append(f->ui, parent, n->node) != LNV_OK) (void)lnv_node_append(f->ui, f->board, n->node);
    (void)lnv_node_set_length(f->ui, n->node, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp((float)(i % 3u) * 60.0f));
    (void)lnv_node_set_length(f->ui, n->node, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp((float)(i / 3u) * 90.0f));
    (void)lnv_node_set_length(f->ui, n->node, LNV_PROP_WIDTH, lnv_length_dp(80.0f));
    (void)lnv_node_set_length(f->ui, n->node, LNV_PROP_HEIGHT, lnv_length_dp(90.0f));
    (void)lnv_node_set_string(f->ui, n->node, LNV_PROP_DROP_TYPES, g_fuzz_drop_lists[i % 6u]);
    if (kind == LNV_WIDGET_TEXT_FIELD || kind == LNV_WIDGET_TEXT_AREA) {
        (void)lnv_node_set_string(f->ui, n->node, LNV_PROP_DROP_TYPES, "");
        (void)lnv_node_set_string(f->ui, n->node, LNV_PROP_TEXT, "ab \xC3\xA4\xE6\xBC\xA2 \xF0\x9F\x98\x80\nc d e\r\nf");
        if (kind == LNV_WIDGET_TEXT_FIELD) (void)lnv_node_set_int(f->ui, n->node, LNV_PROP_MAX_LENGTH, 24);
        if (f->shared) {
            LnvBindingDesc bd = lnv_binding_desc_default();
            bd.path = "doc";
            bd.model = lnv_store_model(g_fuzz_drop_store);
            bd.mode = f->shows[kind == LNV_WIDGET_TEXT_AREA ? 1 : 0] ? LNV_BINDING_ONE_WAY : LNV_BINDING_TWO_WAY;
            FUZZ_DROP_CHECK(lnv_node_bind(f->ui, n->node, LNV_PROP_TEXT, &bd, NULL) == LNV_OK);
        }
    }
    for (k = 0u; k < sizeof(types) / sizeof(types[0]); ++k) {
        /* The record is found again by its index, which has to stay the same while the array does not move. */
        (void)lnv_node_on(f->ui, n->node, types[k], 0u, fuzz_drop_handler, n, NULL);
    }
}

static FuzzDrop g_fuzz_drop;

static void fuzz_drop_destroy(FuzzDrop *f, uint32_t i)
{
    uint32_t k;
    lnv_node_destroy(f->ui, f->records[f->slot[i]].node);
    for (k = 0u; k < f->record_count; ++k) {
        if (lnv_ui_get_node_(f->ui, f->records[k].node) == NULL) f->records[k].inside = false;
    }
}

static bool fuzz_drop_has(const char *const *types, uint32_t count, const char *type)
{
    uint32_t i;
    for (i = 0u; i < count && strcmp(types[i], type) != 0; ++i) {}
    return i < count;
}

static void fuzz_drop_handler(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    FuzzDrop *f = &g_fuzz_drop;
    FuzzDropNode *n = (FuzzDropNode *)user;
    uint8_t which = 0u;
    if (ev->current.id != ev->target.id && ev->type != LNV_UI_EVENT_DRAG_PREPARE) abort(); /* only onDragPrepare bubbles */
    switch (ev->type) {
    case LNV_UI_EVENT_DRAG_PREPARE: which = 0u; break;
    case LNV_UI_EVENT_DRAG_OVER: {
        const LnvDragOverEventArgs *a = (const LnvDragOverEventArgs *)ev->args;
        FUZZ_DROP_CHECK(((a->flags & LNV_DRAG_OVER_ENTERED) != 0u) == !n->inside);
        FUZZ_DROP_CHECK(a->proposed != 0u && (a->proposed & (a->proposed - 1u)) == 0u && (a->proposed & ~a->allowed) == 0u);
        FUZZ_DROP_CHECK(a->type != NULL && a->items != NULL);
        FUZZ_DROP_CHECK(a->local == (a->local_type != NULL ? f : NULL) && (!a->external || a->local_type == NULL));
        FUZZ_DROP_CHECK(fuzz_drop_has(a->types, a->type_count, a->type) ||
                        (a->local_type != NULL && strcmp(a->local_type, a->type) == 0));
        n->inside = true;
        which = 1u;
        break;
    }
    case LNV_UI_EVENT_DRAG_LEAVE:
        FUZZ_DROP_CHECK(n->inside);
        n->inside = false;
        which = 2u;
        break;
    case LNV_UI_EVENT_DROP: {
        const LnvDropEventArgs *a = (const LnvDropEventArgs *)ev->args;
        uint32_t i;
        FUZZ_DROP_CHECK(n->inside);
        n->inside = false;
        FUZZ_DROP_CHECK(a->local == (a->local_type != NULL ? f : NULL) && (!a->external || a->local_type == NULL));
        FUZZ_DROP_CHECK(!a->external || (f->in != NULL && fuzz_drop_has(f->in->types, f->in->type_count, a->type)));
        FUZZ_DROP_CHECK(strlen(a->type) > 0u);
        for (i = 0u; i < a->file_count; ++i) FUZZ_DROP_CHECK(a->files[i][0] != '\0');
        FUZZ_DROP_CHECK(a->result == LNV_OK || (a->data == NULL && a->file_count == 0u));
        which = 3u;
        break;
    }
    default: {
        const LnvDragFinishEventArgs *a = (const LnvDragFinishEventArgs *)ev->args;
        if (!f->ours) {
            f->started++; /* selected text, which its control deletes itself */
            FUZZ_DROP_CHECK(f->texts && !a->remove_source);
        }
        f->ours = false;
        f->finished++;
        FUZZ_DROP_CHECK(f->finished <= f->started);
        FUZZ_DROP_CHECK(!a->remove_source || a->action == LNV_DRAG_ACTION_MOVE);
        /* No other program takes anything away that it may not. */
        FUZZ_DROP_CHECK(!a->remove_source || !a->external || (lnv_uidrag_get_(ui)->flags & LNV_UI_DRAG_MOVE_OUT) != 0u);
        which = 4u;
        break;
    }
    }
    if (n->when != which || f->depth >= 4u) return;
    f->depth++;
    switch (n->what % 11u) {
    case 0u: break;
    case 1u: fuzz_drop_destroy(f, n->which % FUZZ_DROP_NODES); break;
    case 2u: (void)lnv_ui_cancel_drag(ui); break;
    case 3u: fuzz_drop_start(f, n->node, n->which); break;
    case 4u: (void)lnv_ui_drop_accept(ui, (LnvDragAction)(n->which & 7u), NULL); break;
    case 5u: (void)lnv_ui_drop_accept(ui, 1u, g_fuzz_drop_types[n->which & 7u]); break;
    case 6u: ev->handled = true; break;
    case 7u: (void)lnv_node_set_bool(ui, n->node, LNV_PROP_ENABLED, false); break;
    case 8u: (void)lnv_node_set_string(ui, n->node, LNV_PROP_DROP_TYPES, ""); break;
    case 9u: { /* the text that is dragged, or the one that it is dropped into */
        const LnvNode text = f->records[f->slot[(n->which & 1u) != 0u ? 1u : 5u]].node;
        if (!f->texts) break;
        if ((n->which & 2u) != 0u) (void)lnv_node_set_bool(ui, text, LNV_PROP_READ_ONLY, (n->which & 4u) != 0u);
        else (void)lnv_node_set_string(ui, text, LNV_PROP_TEXT, (n->which & 4u) != 0u ? "" : "ab \xE6\xBC\xA2");
        break;
    }
    default: lnv_ui_close_popup(ui, f->popup); break;
    }
    f->depth--;
}

static LnvResult fuzz_drop_host_start(void *user, LnvViewportId viewport, const LnvDataOffer *offer, LnvDragAction allowed,
                                      void *session, uint64_t *out_drag_id)
{
    FuzzDrop *f = (FuzzDrop *)user;
    const LnvDragAction real = ((const LnvUiDragPayload_ *)session)->allowed;
    const bool may = (lnv_uidrag_get_(f->ui)->flags & LNV_UI_DRAG_MOVE_OUT) != 0u;
    LNV_UNUSED(viewport);
    FUZZ_DROP_CHECK(allowed != 0u && ((allowed & LNV_DRAG_ACTION_MOVE) == 0u || may));
    if (allowed != (may ? real : real & ~LNV_DRAG_ACTION_MOVE)) {   /* only moving, and that is not for others: they see nothing of it */
        FUZZ_DROP_CHECK(real == LNV_DRAG_ACTION_MOVE && offer->type_count == 1u && offer->make_files == NULL);
        FUZZ_DROP_CHECK(strcmp(offer->types[0], "application/x-lunivect-drag") == 0);
    }
    if (f->has_out || (f->started & 7u) == 7u) return LNV_ERR_BUSY;
    f->out = *offer;
    f->session = session;
    f->out_allowed = allowed;
    f->has_out = true;
    *out_drag_id = ++f->out_id;
    return LNV_OK;
}

static void fuzz_drop_host_cancel(void *user, uint64_t drag_id)
{
    FuzzDrop *f = (FuzzDrop *)user;
    FUZZ_DROP_CHECK(f->has_out && drag_id == f->out_id);
}

static void fuzz_drop_host_done(FuzzDrop *f)
{
    if (!f->has_out) return;
    f->has_out = false;
    f->out.release(f->out.user);
}

static void fuzz_drop_input(FuzzDrop *f, LnvDropPhase phase)
{
    LnvDropInput in = lnv_drop_input_default();
    LnvDropReply reply;
    const char *types[8];
    LnvResult r;
    LnvDragAction may;
    uint8_t mask = fuzz_drop_byte(f), more = fuzz_drop_byte(f);
    uint32_t i;
    in.phase = phase;
    in.position = fuzz_drop_point(f);
    in.mods = (LnvKeyMods)(more & 7u);
    in.allowed = (LnvDragAction)((more >> 3u) & 7u);
    if ((more & 0x40u) != 0u) in.proposed = in.allowed & (0u - in.allowed);
    for (i = 0u; i < 8u; ++i) {
        if ((mask & (1u << i)) != 0u) types[in.type_count++] = g_fuzz_drop_types[i];
    }
    in.types = types;
    if ((more & 0x80u) != 0u && f->has_out) {
        in.session = f->session;
        in.allowed = f->out_allowed;
        in.types = f->out.types;
        in.type_count = f->out.type_count;
    }
    if (phase == LNV_DROP_PHASE_DROP && in.type_count > 0u && in.session == NULL) {
        in.type = in.types[mask % in.type_count];
        if (strcmp(in.type, "text/uri-list") == 0) {
            in.files = g_fuzz_drop_files;
            in.file_count = 2u;
        } else {
            in.data = f->data + (f->at < f->size ? f->at : 0u); /* anything, also what is no text */
            in.data_size = f->at < f->size ? f->size - f->at : 0u;
            if (in.data_size > (more >> 4u)) in.data_size = more >> 4u;
        }
        if ((more & 1u) != 0u) in.result = LNV_ERR_IO;
        if ((more & 2u) != 0u) in.type = NULL; /* only right when there is no content */
    }
    may = in.session != NULL ? ((const LnvUiDragPayload_ *)in.session)->allowed : in.allowed;
    f->in = &in;
    r = lnv_ui_drop_input(f->ui, LNV_VIEWPORT_MAIN, &in, &reply);
    f->in = NULL;
    FUZZ_DROP_CHECK(r == LNV_OK || reply.action == LNV_DRAG_ACTION_NONE);
    FUZZ_DROP_CHECK((reply.action & (reply.action - 1u)) == 0u && (reply.action & ~may) == 0u);
    FUZZ_DROP_CHECK(reply.type == 0u || reply.type < in.type_count);
}

static void fuzz_drop_pointer(FuzzDrop *f, LnvEventType type)
{
    LnvEvent ev;
    uint8_t who = fuzz_drop_byte(f);
    LnvVec2 at = fuzz_drop_point(f);
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = f->now;
    ev.u.pointer.pointer_type = (LnvPointerType)(who % 3u);
    ev.u.pointer.pointer_id = who % 3u;
    ev.u.pointer.button = (who & 0x30u) == 0x30u ? LNV_BUTTON_RIGHT : LNV_BUTTON_LEFT;
    if (type == LNV_EVENT_POINTER_MOVE) ev.u.pointer.button = LNV_BUTTON_NONE;
    ev.u.pointer.buttons = (who & 8u) != 0u ? LNV_BUTTON_MASK(LNV_BUTTON_LEFT) : 0u;
    ev.u.pointer.mods = (LnvKeyMods)(who >> 6u);
    ev.u.pointer.clicks = (who & 4u) != 0u ? 2u : 1u; /* selects a word */
    ev.u.pointer.x = at.x;
    ev.u.pointer.y = at.y;
    (void)lnv_ui_push_event(f->ui, &ev);
}

static void fuzz_drop_frame(FuzzDrop *f, int64_t ms)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    int64_t deadline = INT64_MAX;
    f->now += ms * LNV_NS_PER_MS;
    fi.width = 256.0f;
    fi.height = 256.0f;
    fi.time_ns = f->now;
    (void)lnv_ui_begin_frame(f->ui, &fi);
    (void)lnv_ui_update(f->ui);
    (void)lnv_ui_needs_frame(f->ui, &deadline);
}

static void fuzz_drop_books(const FuzzDrop *f)
{
    const LnvUiDrag_ *d = lnv_uidrag_get_(f->ui);
    uint32_t i;
    FUZZ_DROP_CHECK(f->finished + (d->own != NULL && !d->own->by_text ? 1u : 0u) == f->started);
    FUZZ_DROP_CHECK(f->released <= f->offered);
    for (i = 1u; f->texts && i < FUZZ_DROP_NODES; i += 4u) { /* whatever has been put into them */
        const LnvNode node = f->records[f->slot[i]].node;
        LnvSemanticInfo info = lnv_semantic_info_init();
        LnvValue v;
        memset(&v, 0, sizeof(v));
        if (lnv_ui_get_node_(f->ui, node) == NULL || lnv_node_get(f->ui, node, LNV_PROP_TEXT, &v) != LNV_OK) continue;
        FUZZ_DROP_CHECK(v.type == LNV_VALUE_STRING && lnv_utf8_validate(v.u.str.ptr, v.u.str.len, NULL));
        if (lnv_ui_semantic_info(f->ui, lnv_semantic_id_node(node), &info) != LNV_OK) continue;
        FUZZ_DROP_CHECK(!info.has_text_selection || (info.text_sel_start <= info.text_sel_end && info.text_sel_end <= v.u.str.len));
    }
    for (i = 0u; i < f->record_count; ++i) {
        const LnvUiNode_ *n = lnv_ui_get_node_(f->ui, f->records[i].node);
        if (n == NULL) continue;
        FUZZ_DROP_CHECK(d->over || !f->records[i].inside);
        FUZZ_DROP_CHECK((n->states & LNV_STATE_DROP_TARGET) == 0u || (d->over && d->target.id == n->self_handle.id));
        FUZZ_DROP_CHECK((n->states & LNV_STATE_DRAGGED) == 0u || (d->own != NULL && d->own->source.id == n->self_handle.id));
    }
}

static void fuzz_drop_step(FuzzDrop *f)
{
    uint8_t op = fuzz_drop_byte(f);
    uint32_t i;
    switch (op % 20u) {
    case 0u: fuzz_drop_pointer(f, LNV_EVENT_POINTER_DOWN); break;
    case 1u:
    case 2u: fuzz_drop_pointer(f, LNV_EVENT_POINTER_MOVE); break;
    case 3u: fuzz_drop_pointer(f, LNV_EVENT_POINTER_UP); break;
    case 4u: fuzz_drop_pointer(f, LNV_EVENT_POINTER_CANCEL); break;
    case 5u: {
        LnvEvent ev;
        memset(&ev, 0, sizeof(ev));
        i = fuzz_drop_byte(f);
        ev.type = (i & 1u) != 0u ? LNV_EVENT_KEY_DOWN : (i & 2u) != 0u ? LNV_EVENT_KEY_UP : LNV_EVENT_WINDOW_FOCUS_LOST;
        ev.timestamp_ns = f->now;
        if (ev.type != LNV_EVENT_WINDOW_FOCUS_LOST) {
            ev.u.key.key = (i & 4u) != 0u ? LNV_KEY_ESCAPE : LNV_KEY_TAB;
            ev.u.key.mods = (LnvKeyMods)(i >> 4u);
        }
        (void)lnv_ui_push_event(f->ui, &ev);
        break;
    }
    case 6u:
    case 7u: fuzz_drop_frame(f, (op & 0x80u) != 0u ? 700 : 16); break;
    case 8u: fuzz_drop_input(f, LNV_DROP_PHASE_OVER); break;
    case 9u: fuzz_drop_input(f, LNV_DROP_PHASE_LEAVE); break;
    case 10u: fuzz_drop_input(f, LNV_DROP_PHASE_DROP); break;
    case 11u:
        i = fuzz_drop_byte(f);
        fuzz_drop_start(f, f->records[f->slot[i % FUZZ_DROP_NODES]].node, fuzz_drop_byte(f));
        break;
    case 12u: (void)lnv_ui_cancel_drag(f->ui); break;
    case 13u:
        i = fuzz_drop_byte(f) % FUZZ_DROP_NODES;
        fuzz_drop_destroy(f, i);
        fuzz_drop_create(f, i);
        break;
    case 14u: {
        FuzzDropNode *n = &f->records[f->slot[fuzz_drop_byte(f) % FUZZ_DROP_NODES]];
        i = fuzz_drop_byte(f);
        n->when = (uint8_t)(i % 5u);
        n->what = (uint8_t)(i / 5u);
        n->which = fuzz_drop_byte(f);
        break;
    }
    case 15u: {
        LnvDragOutEventData end;
        i = fuzz_drop_byte(f);
        memset(&end, 0, sizeof(end));
        end.drag_id = f->out_id;
        end.accepted = (i & 1u) != 0u;
        end.action = end.accepted ? 1u << (i >> 1u) % 3u : 0u;
        end.remove_source = end.action == LNV_DRAG_ACTION_MOVE;
        end.dropped = end.accepted || (i & 0x10u) != 0u;
        end.outside = end.dropped && (i & 0x20u) != 0u;
        end.x = end.y = (float)i;
        end.result = (i & 0x40u) != 0u ? LNV_ERR_IO : LNV_OK;
        if ((i & 0x80u) != 0u) fuzz_drop_host_done(f);
        (void)lnv_ui_drag_out_finished(f->ui, &end);
        fuzz_drop_host_done(f);
        break;
    }
    case 16u:
        if (f->has_out) {
            LnvStrBuf buf;
            lnv_strbuf_init(&buf, lnv_default_allocator());
            i = fuzz_drop_byte(f);
            (void)f->out.provide(f->out.user, g_fuzz_drop_types[i & 7u], &buf);
            lnv_strbuf_destroy(&buf);
            if ((i & 8u) != 0u && f->out.make_files != NULL) (void)f->out.make_files(f->out.user);
        }
        break;
    case 17u:
        if (lnv_uipop_is_open_(f->ui, f->popup)) {
            lnv_ui_close_popup(f->ui, f->popup);
        } else {
            LnvPopupDesc pd = lnv_popup_desc_default();
            pd.content = f->popup;
            pd.placement = LNV_POPUP_CENTER;
            pd.flags = fuzz_drop_byte(f) & 3u;
            (void)lnv_ui_open_popup(f->ui, &pd);
        }
        break;
    case 18u:
        i = fuzz_drop_byte(f);
        (void)lnv_node_set_length(f->ui, f->records[f->slot[i % FUZZ_DROP_NODES]].node, LNV_PROP_ABSOLUTE_TOP,
                                  lnv_length_dp((float)i));
        break;
    default:
        i = fuzz_drop_byte(f);
        (void)lnv_node_set_string(f->ui, f->records[f->slot[i % FUZZ_DROP_NODES]].node, LNV_PROP_DROP_TYPES,
                                  g_fuzz_drop_lists[(i >> 4u) % 6u]);
        (void)lnv_node_set_bool(f->ui, f->records[f->slot[i % FUZZ_DROP_NODES]].node, LNV_PROP_ENABLED, (i & 0x80u) == 0u);
        break;
    }
}

/* Making a UI with all its widgets takes longer than most inputs: two of them, one with a host, are kept. */
static LnvUi *g_fuzz_drop_ui[2];
static int64_t g_fuzz_drop_time = LNV_NS_PER_MS;

static LnvUi *fuzz_drop_ui(FuzzDrop *f, uint32_t with_host)
{
    LnvUi **ui = &g_fuzz_drop_ui[with_host];
    LnvUiDragHost host = lnv_ui_drag_host_default();
    if (*ui != NULL) return *ui;
    host.user = f;
    host.start = fuzz_drop_host_start;
    host.cancel = fuzz_drop_host_cancel;
    if (lnv_ui_create(g_fuzz_drop_ctx, NULL, ui) != LNV_OK ||
        lnv_ui_register_builtin_widgets(*ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) != LNV_OK ||
        lnv_ui_register_widget_text_area(*ui) != LNV_OK ||
        lnv_ui_enable_drag_drop(*ui, with_host != 0u ? &host : NULL) != LNV_OK) {
        abort();
    }
    return *ui;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    FuzzDrop *f = &g_fuzz_drop;
    LnvDropInput leave = lnv_drop_input_default();
    LnvDropReply reply;
    uint32_t i;
    uint8_t how;
    if (size > 512u) return 0;
    if (g_fuzz_drop_ctx == NULL) {
        LnvContextDesc cd = lnv_context_desc_default();
        cd.log = &g_fuzz_drop_log;
        if (lnv_context_create(&cd, &g_fuzz_drop_ctx) != LNV_OK) abort();
        if (lnv_store_create(g_fuzz_drop_ctx, NULL, &g_fuzz_drop_store) != LNV_OK) abort();
    }
    memset(f, 0, sizeof(*f));
    f->data = data;
    f->size = size;
    f->now = g_fuzz_drop_time;
    how = fuzz_drop_byte(f);
    f->texts = (how & 0x10u) != 0u;
    f->shared = (how & 0x30u) == 0x30u;
    f->shows[0] = (how & 0x40u) != 0u;
    f->shows[1] = (how & 0x80u) != 0u;
    if (f->shared) {
        LnvValue v;
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_STRING;
        v.u.str.ptr = "ab \xC3\xA4\xE6\xBC\xA2 \xF0\x9F\x98\x80 cde";
        v.u.str.len = strlen(v.u.str.ptr);
        FUZZ_DROP_CHECK(lnv_store_set(g_fuzz_drop_store, "doc", &v) == LNV_OK);
    }
    f->ui = fuzz_drop_ui(f, how & 1u);
    if (lnv_node_create(f->ui, LNV_WIDGET_ABSOLUTE, &f->board) != LNV_OK ||
        lnv_node_append(f->ui, lnv_ui_root(f->ui), f->board) != LNV_OK ||
        lnv_node_create(f->ui, LNV_WIDGET_PANEL, &f->popup) != LNV_OK) {
        abort();
    }
    (void)lnv_node_set_length(f->ui, f->popup, LNV_PROP_WIDTH, lnv_length_dp(60.0f));
    (void)lnv_node_set_length(f->ui, f->popup, LNV_PROP_HEIGHT, lnv_length_dp(60.0f));
    for (i = 0u; i < FUZZ_DROP_NODES; ++i) fuzz_drop_create(f, i);
    fuzz_drop_frame(f, 16);
    while (f->at < f->size) {
        fuzz_drop_step(f);
        fuzz_drop_books(f);
    }
    for (i = 0u; i < f->record_count; ++i) f->records[i].what = 0u; /* none that begins another one at the end */
    if ((how & 0x0Eu) == 0x0Eu) { /* in the middle of everything */
        lnv_ui_destroy(f->ui);
        g_fuzz_drop_ui[how & 1u] = NULL;
    } else {
        LnvEvent ev;
        (void)lnv_ui_cancel_drag(f->ui);
        fuzz_drop_books(f);
        leave.phase = LNV_DROP_PHASE_LEAVE;
        FUZZ_DROP_CHECK(lnv_ui_drop_input(f->ui, LNV_VIEWPORT_MAIN, &leave, &reply) == LNV_OK);
        fuzz_drop_books(f);
        for (i = 0u; i < f->record_count; ++i) FUZZ_DROP_CHECK(!f->records[i].inside);
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_POINTER_CANCEL;
        for (i = 0u; i < 3u; ++i) {
            ev.u.pointer.pointer_type = (LnvPointerType)i;
            ev.u.pointer.pointer_id = i;
            (void)lnv_ui_push_event(f->ui, &ev);
        }
        lnv_node_destroy(f->ui, f->popup);
        lnv_node_destroy(f->ui, f->board);
        fuzz_drop_frame(f, 16);
    }
    fuzz_drop_host_done(f);
    g_fuzz_drop_time = f->now;
    FUZZ_DROP_CHECK(f->started == f->finished && f->offered == f->released);
    return 0;
}
