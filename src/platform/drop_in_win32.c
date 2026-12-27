/*
 * Lunivect Platform - Win32: an IDropTarget for every window (RFC-0040 §6.3).
 * SPDX-License-Identifier: MIT
 *
 * OLE calls it on this thread, while we look for messages. There is one mouse, so there is one drag at a time, and what is known about
 * it is in LnvPlatform.drop_in. But fetching the content of a slow program goes on looking for messages, and a second drag can begin
 * meanwhile: it is refused (`busy`).
 */
#include "platform_internal.h"

#if defined(_WIN32) && defined(LNV_PLATFORM_HAS_SDL3)

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>
#include <ole2.h>
#include <shlobj.h>

#include "drop_in.h"
#include "win32_formats.h"
#include "win32_ole.h"

#include <string.h>
#if defined(__cplusplus)
#  include <new>
#endif

#define LNV_W32I_MAX_ENUM_ 1024u        /* formats that a program may list */

static const IID LNV_IID_IDropTarget_ = {
    0x00000122u, 0x0000u, 0x0000u, {0xC0u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x46u}
};

static const IID LNV_IID_IDropTargetHelper_ = {
    0x4657278Bu, 0x411Bu, 0x11D2u, {0x83u, 0x9Au, 0x00u, 0xC0u, 0x4Fu, 0xD9u, 0x18u, 0xD0u}
};

#if defined(__cplusplus)
#  define LNV_W32I_GUID_(g) (g)
#  define LNV_W32I_PIC_ENTER_(h, w, o, pt, e) ((void)(h)->DragEnter((w), (o), (pt), (e)))
#  define LNV_W32I_PIC_OVER_(h, pt, e) ((void)(h)->DragOver((pt), (e)))
#  define LNV_W32I_PIC_LEAVE_(h) ((void)(h)->DragLeave())
#  define LNV_W32I_PIC_DROP_(h, o, pt, e) ((void)(h)->Drop((o), (pt), (e)))
#else
#  define LNV_W32I_GUID_(g) (&(g))
#  define LNV_W32I_PIC_ENTER_(h, w, o, pt, e) ((void)(h)->lpVtbl->DragEnter((h), (w), (o), (pt), (e)))
#  define LNV_W32I_PIC_OVER_(h, pt, e) ((void)(h)->lpVtbl->DragOver((h), (pt), (e)))
#  define LNV_W32I_PIC_LEAVE_(h) ((void)(h)->lpVtbl->DragLeave(h))
#  define LNV_W32I_PIC_DROP_(h, o, pt, e) ((void)(h)->lpVtbl->Drop((h), (o), (pt), (e)))
#endif

#if defined(__cplusplus)
#  define LNV_W32I_ADDREF_(o) ((void)(o)->AddRef())
#  define LNV_W32I_RELEASE_(o) ((void)(o)->Release())
#  define LNV_W32I_ENUM_(o, e) ((o)->EnumFormatEtc(DATADIR_GET, (e)))
#  define LNV_W32I_NEXT_(e, f, n) ((e)->Next(1u, (f), (n)))
#  define LNV_W32I_GET_(o, f, m) ((o)->GetData((f), (m)))
#  define LNV_W32I_SET_(o, f, m) ((o)->SetData((f), (m), TRUE))
#  define LNV_W32I_QUERY_(o, f) ((o)->QueryGetData(f))
#else
#  define LNV_W32I_ADDREF_(o) ((void)(o)->lpVtbl->AddRef(o))
#  define LNV_W32I_RELEASE_(o) ((void)(o)->lpVtbl->Release(o))
#  define LNV_W32I_ENUM_(o, e) ((o)->lpVtbl->EnumFormatEtc((o), DATADIR_GET, (e)))
#  define LNV_W32I_NEXT_(e, f, n) ((e)->lpVtbl->Next((e), 1u, (f), (n)))
#  define LNV_W32I_GET_(o, f, m) ((o)->lpVtbl->GetData((o), (f), (m)))
#  define LNV_W32I_SET_(o, f, m) ((o)->lpVtbl->SetData((o), (f), (m), TRUE))
#  define LNV_W32I_QUERY_(o, f) ((o)->lpVtbl->QueryGetData((o), (f)))
#endif

typedef struct LnvW32DropTarget_ LnvW32DropTarget_;

#if defined(__cplusplus)
struct LnvW32DropTargetCpp_ : public IDropTarget {
    LnvW32DropTarget_ *owner;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override;
    ULONG STDMETHODCALLTYPE AddRef(void) override;
    ULONG STDMETHODCALLTYPE Release(void) override;
    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject *data, DWORD keys, POINTL pt, DWORD *effect) override;
    HRESULT STDMETHODCALLTYPE DragOver(DWORD keys, POINTL pt, DWORD *effect) override;
    HRESULT STDMETHODCALLTYPE DragLeave(void) override;
    HRESULT STDMETHODCALLTYPE Drop(IDataObject *data, DWORD keys, POINTL pt, DWORD *effect) override;
};
#endif

/* On the heap of the process: others can keep it for longer than the window or the platform lives. */
struct LnvW32DropTarget_ {
#if defined(__cplusplus)
    LnvW32DropTargetCpp_ iface;
#else
    IDropTarget iface;                  /* first */
#endif
    LONG refs;
    LnvPlatformWindow *w;               /* NULL: gone */
    HWND hwnd;
};

typedef struct LnvW32DropType_ {
    UINT format;
    LnvW32Kind_ kind;
    char name[LNV_TRANSFER_MAX_TYPE_LEN + 1u];
} LnvW32DropType_;

struct LnvDropIn_ {
    LnvDropFn fn;
    void *user;
    const LnvW32DropTarget_ *over;      /* the drag is over this one; NULL: there is none */
    IDropTargetHelper *picture;         /* Windows shows the picture of a drag over our windows only if it is told where that is; NULL: it will not */
    DWORD effect;                       /* what the last answer was */
    bool busy;                          /* one of the functions below runs */
    LnvDragAction allowed;
    void *session;                      /* of lnv_platform_start_drag: it is a drag of our own */
    uint32_t type_count;
    LnvW32DropType_ types[LNV_TRANSFER_MAX_TYPES];
    const char *names[LNV_TRANSFER_MAX_TYPES];
};

/* ==== What a drag has ============================================================================================== */

static void lnv_w32i_add_type_(struct LnvDropIn_ *d, UINT format)
{
    LnvW32DropType_ t;
    uint32_t i;
    t.format = format;
    if (!lnv_w32_type_of_(format, t.name, &t.kind)) return;
    for (i = 0u; i < d->type_count && !lnv_w32_same_type_(d->types[i].name, t.name); ++i) {}
    if (i == LNV_TRANSFER_MAX_TYPES) return;
    if (i < d->type_count) {
        /* Another format for it. CF_HDROP comes before a list of URLs: of that nothing on another computer is taken. */
        const int now = d->types[i].kind == LNV_W32_FILES_ ? 0 : lnv_w32_rank_(d->types[i].kind);
        const int other = t.kind == LNV_W32_FILES_ ? 0 : lnv_w32_rank_(t.kind);
        if (other >= now) return;
    } else {
        d->type_count++;
    }
    d->types[i] = t;
    d->names[i] = d->types[i].name;
}

static void lnv_w32i_look_into_(struct LnvDropIn_ *d, IDataObject *data)
{
    IEnumFORMATETC *e = NULL;
    uint32_t i;
    d->type_count = 0u;
    if (LNV_W32I_ENUM_(data, &e) != S_OK || e == NULL) return;
    for (i = 0u; i < LNV_W32I_MAX_ENUM_; ++i) {
        FORMATETC f;
        ULONG n = 0u;
        memset(&f, 0, sizeof(f));
        if (LNV_W32I_NEXT_(e, &f, &n) != S_OK || n != 1u) break;
        if (f.ptd != NULL) CoTaskMemFree(f.ptd);
        if ((f.tymed & (DWORD)TYMED_HGLOBAL) == 0u || f.dwAspect != (DWORD)DVASPECT_CONTENT) continue;
        lnv_w32i_add_type_(d, f.cfFormat);
    }
    LNV_W32I_RELEASE_(e);
}

static FORMATETC lnv_w32i_format_(UINT id)
{
    FORMATETC f;
    memset(&f, 0, sizeof(f));
    f.cfFormat = (CLIPFORMAT)id;
    f.dwAspect = (DWORD)DVASPECT_CONTENT;
    f.lindex = -1;
    f.tymed = (DWORD)TYMED_HGLOBAL;
    return f;
}

/* Whether this is the drag that lnv_platform_start_drag is busy with. The object can be another one, which OLE has put around ours, so
 * it is asked. A program that lied would only get us to take something of our own. */
static void *lnv_w32i_session_(const LnvPlatform *p, IDataObject *data)
{
    FORMATETC f = lnv_w32i_format_(lnv_w32_own_drag_());
    if (p->active_drag_payload == NULL || p->active_drag_payload->session == NULL) return NULL;
    return LNV_W32I_QUERY_(data, &f) == S_OK ? p->active_drag_payload->session : NULL;
}

/* What has become of the content, for the program that it comes from. Not all of them listen. */
static void lnv_w32i_say_(IDataObject *data, const WCHAR *name, DWORD effect)
{
    FORMATETC f = lnv_w32i_format_(RegisterClipboardFormatW(name));
    STGMEDIUM m;
    void *mem;
    memset(&m, 0, sizeof(m));
    m.tymed = (DWORD)TYMED_HGLOBAL;
    m.hGlobal = GlobalAlloc(GMEM_MOVEABLE, sizeof(effect));
    mem = m.hGlobal != NULL ? GlobalLock(m.hGlobal) : NULL;
    if (mem != NULL) {
        memcpy(mem, &effect, sizeof(effect));
        GlobalUnlock(m.hGlobal);
        if (LNV_W32I_SET_(data, &f, &m) == S_OK) return;
    }
    if (m.hGlobal != NULL) GlobalFree(m.hGlobal);
}

/* ==== Telling the application ====================================================================================== */

static LnvDropInput lnv_w32i_input_(const LnvPlatform *p, const LnvW32DropTarget_ *t, LnvDropPhase phase)
{
    const struct LnvDropIn_ *d = p->drop_in;
    LnvDropInput in = lnv_drop_input_default();
    in.phase = phase;
    in.window_id = t->w->id;
    in.allowed = d->allowed;
    in.types = d->names;
    in.type_count = d->type_count;
    in.session = d->session;
    return in;
}

static bool lnv_w32i_place_(const LnvW32DropTarget_ *t, DWORD keys, POINTL pt, LnvDropInput *in)
{
    const float f = lnv_sdl_win32_pixels_per_dip_(t->w);
    POINT c;
    c.x = pt.x;
    c.y = pt.y;
    if (!ScreenToClient(t->hwnd, &c)) return false;
    in->position = lnv_vec2((float)c.x / f, (float)c.y / f);
    if ((keys & (DWORD)MK_SHIFT) != 0u) in->mods |= LNV_MOD_SHIFT;
    if ((keys & (DWORD)MK_CONTROL) != 0u) in->mods |= LNV_MOD_CTRL;
    if ((keys & (DWORD)MK_ALT) != 0u) in->mods |= LNV_MOD_ALT;
    return true;
}

static LnvDropReply lnv_w32i_tell_(LnvPlatform *p, const LnvDropInput *in)
{
    struct LnvDropIn_ *d = p->drop_in;
    LnvDragAction allowed = d->allowed;
    LnvDropReply reply;
    reply.action = LNV_DRAG_ACTION_NONE;
    reply.type = 0u;
    d->fn(d->user, in, &reply);
    if (d->session != NULL && reply.action == LNV_DRAG_ACTION_MOVE) allowed |= LNV_DRAG_ACTION_MOVE;   /* other programs may not */
    /* Whoever has got nothing cannot have moved it: that program would delete it. */
    if ((reply.action & allowed) != reply.action || (reply.action & (reply.action - 1u)) != 0u || reply.type >= d->type_count ||
        in->result != LNV_OK) {
        reply.action = LNV_DRAG_ACTION_NONE;
    }
    p->woken = true;                                       /* what it has changed wants to be drawn */
    return reply;
}

/* The application may run now, and what waits for us in Windows is not to be pulled away. */
static LnvPlatform *lnv_w32i_begin_(LnvW32DropTarget_ *t)
{
    LnvPlatform *p = t->w != NULL ? t->w->platform : NULL;
    if (p == NULL || p->drop_in == NULL || p->drop_in->fn == NULL || p->drop_in->busy || t->w->deferred_destroy) return NULL;
    (void)InterlockedIncrement(&t->refs);
    p->drop_in->busy = true;
    lnv_platform_call_out_(p, true);
    return p;
}

static void lnv_w32i_target_release_(LnvW32DropTarget_ *t);
static void lnv_w32i_end_(LnvPlatform *p, LnvW32DropTarget_ *t)
{
    lnv_platform_call_back_(p, true);
    p->drop_in->busy = false;
    lnv_w32i_target_release_(t);
}

static LnvDropReply lnv_w32i_over_(LnvPlatform *p, const LnvW32DropTarget_ *t, DWORD keys, POINTL pt)
{
    LnvDropInput in = lnv_w32i_input_(p, t, LNV_DROP_PHASE_OVER);
    LnvDropReply none;
    none.action = LNV_DRAG_ACTION_NONE;
    none.type = 0u;
    if (p->drop_in->over != t || t->w->deferred_destroy || in.type_count == 0u || in.allowed == LNV_DRAG_ACTION_NONE ||
        !lnv_w32i_place_(t, keys, pt, &in)) {
        return none;
    }
    return lnv_w32i_tell_(p, &in);
}

static void lnv_w32i_leave_(LnvPlatform *p, const LnvW32DropTarget_ *t)
{
    const LnvDropInput in = lnv_w32i_input_(p, t, LNV_DROP_PHASE_LEAVE);
    if (p->drop_in->over != t) return;
    p->drop_in->over = NULL;
    if (t->w->deferred_destroy) return;                    /* the application has closed it */
    (void)lnv_w32i_tell_(p, &in);
}

/* ==== Fetching ===================================================================================================== */

/* The content is that of another program: lnv_w32_decode_ checks all of it. The caller frees `bytes` and `files`, also after an error. */
static LnvResult lnv_w32i_fetch_(LnvPlatform *p, IDataObject *data, const LnvW32DropType_ *type, LnvW32Bytes_ *bytes,
                                 LnvTransferFiles_ *files, const char **why)
{
    FORMATETC f = lnv_w32i_format_(type->format);
    STGMEDIUM m;
    LnvResult r = LNV_ERR_IO;
    memset(&m, 0, sizeof(m));
    *why = "the program that has it gives nothing";
    if (LNV_W32I_GET_(data, &f, &m) != S_OK) return r;
    if (m.tymed == (DWORD)TYMED_HGLOBAL && m.hGlobal != NULL) {
        r = lnv_w32_decode_(p->clip_conv, type->kind, p->allocator, m.hGlobal, SIZE_MAX, bytes, files, why);
        if (r == LNV_OK && type->kind == LNV_W32_BYTES_ && strcmp(type->name, "text/uri-list") == 0) {
            r = p->clip_conv->list_decode(p->allocator, bytes->data, bytes->size, false, files);
            *why = "no list of files";
        }
    }
    ReleaseStgMedium(&m);
    return r;
}

static LnvDragAction lnv_w32i_drop_(LnvPlatform *p, const LnvW32DropTarget_ *t, IDataObject *data, DWORD keys, POINTL pt,
                                    bool *out_files)
{
    struct LnvDropIn_ *d = p->drop_in;
    LnvDropReply reply = lnv_w32i_over_(p, t, keys, pt);
    LnvDropInput in = lnv_w32i_input_(p, t, LNV_DROP_PHASE_DROP);
    LnvW32Bytes_ bytes;
    LnvTransferFiles_ files;
    const char *why = "";
    *out_files = false;
    if (reply.action == LNV_DRAG_ACTION_NONE || t->w->deferred_destroy || !lnv_w32i_place_(t, keys, pt, &in)) {
        lnv_w32i_leave_(p, t);
        return LNV_DRAG_ACTION_NONE;
    }
    memset(&bytes, 0, sizeof(bytes));
    memset(&files, 0, sizeof(files));
    in.type = d->names[reply.type];
    if (d->session == NULL) in.result = lnv_w32i_fetch_(p, data, &d->types[reply.type], &bytes, &files, &why);
    if (in.result != LNV_OK) {
        LNV_LOG_WARNF(p->ctx, "platform", "drop: '%s': %s", in.type, why);
    } else {
        in.data = bytes.data;
        in.data_size = bytes.size;
        in.files = files.paths;
        in.file_count = files.count;
        in.skipped = files.skipped;
    }
    d->over = NULL;
    if (t->w->deferred_destroy) reply.action = LNV_DRAG_ACTION_NONE;       /* closed while that program made the content */
    else reply = lnv_w32i_tell_(p, &in);
    if (reply.action != LNV_DRAG_ACTION_NONE) *out_files = strcmp(in.type, "text/uri-list") == 0;
    lnv_transfer_files_free_(p->allocator, &files);
    lnv_w32_bytes_free_(p->allocator, &bytes);
    return reply.action;
}

/* What Windows hears of the answer. An effect that the source has not allowed means to it that nobody takes the drag, so it hears of one
 * that is allowed when our own window moves what no other program may move; the source is told by the window what has really happened. */
static DWORD lnv_w32i_effect_(LnvPlatform *p, LnvDragAction action)
{
    const LnvDragAction allowed = p->drop_in->allowed;
    p->own_drag_moves = (action & ~allowed) != 0u;
    return lnv_w32_effects_of_(p->own_drag_moves ? allowed & (0u - allowed) : action);
}

/* ==== IDropTarget ================================================================================================== */

static POINT lnv_w32i_point_(POINTL pt)
{
    POINT at;
    at.x = pt.x;
    at.y = pt.y;
    return at;
}

static HRESULT lnv_w32i_do_enter_(LnvW32DropTarget_ *t, IDataObject *data, DWORD keys, POINTL pt, DWORD *effect)
{
    LnvPlatform *p;
    const DWORD offered = effect != NULL ? *effect : 0u;
    LnvDragAction action;
    if (data == NULL || effect == NULL) return E_INVALIDARG;
    *effect = DROPEFFECT_NONE;
    p = lnv_w32i_begin_(t);
    if (p == NULL) return S_OK;
    if (p->drop_in->over != NULL) {                        /* the last one has not said good-bye */
        if (p->drop_in->picture != NULL) LNV_W32I_PIC_LEAVE_(p->drop_in->picture);
        lnv_w32i_leave_(p, p->drop_in->over);
    }
    p->drop_in->over = t;
    p->drop_in->allowed = lnv_w32_actions_of_(offered);
    p->drop_in->session = lnv_w32i_session_(p, data);
    lnv_w32i_look_into_(p->drop_in, data);
    action = lnv_w32i_over_(p, t, keys, pt).action;
    *effect = p->drop_in->effect = lnv_w32i_effect_(p, action);
    if (p->drop_in->picture != NULL) {
        POINT at = lnv_w32i_point_(pt);
        LNV_W32I_PIC_ENTER_(p->drop_in->picture, t->hwnd, data, &at, *effect);
    }
    lnv_w32i_end_(p, t);
    return S_OK;
}

static HRESULT lnv_w32i_do_over_(LnvW32DropTarget_ *t, DWORD keys, POINTL pt, DWORD *effect)
{
    LnvPlatform *p;
    if (effect == NULL) return E_INVALIDARG;
    *effect = DROPEFFECT_NONE;
    p = lnv_w32i_begin_(t);
    if (p == NULL) return S_OK;
    *effect = p->drop_in->effect = lnv_w32i_effect_(p, lnv_w32i_over_(p, t, keys, pt).action);
    if (p->drop_in->picture != NULL && p->drop_in->over == t) {
        POINT at = lnv_w32i_point_(pt);
        LNV_W32I_PIC_OVER_(p->drop_in->picture, &at, *effect);
    }
    lnv_w32i_end_(p, t);
    lnv_platform_drag_frame_(p);
    return S_OK;
}

static HRESULT lnv_w32i_do_leave_(LnvW32DropTarget_ *t)
{
    LnvPlatform *p;
    if (t->w != NULL) t->w->platform->own_drag_moves = false;      /* also if the window is closed already */
    p = lnv_w32i_begin_(t);
    if (p == NULL) return S_OK;
    if (p->drop_in->picture != NULL && p->drop_in->over == t) LNV_W32I_PIC_LEAVE_(p->drop_in->picture);
    lnv_w32i_leave_(p, t);
    lnv_w32i_end_(p, t);
    return S_OK;
}

static HRESULT lnv_w32i_do_drop_(LnvW32DropTarget_ *t, IDataObject *data, DWORD keys, POINTL pt, DWORD *effect)
{
    LnvPlatform *p;
    LnvDragAction action;
    bool dropped_files = false, ours_to_move;
    if (data == NULL || effect == NULL) return E_INVALIDARG;
    *effect = DROPEFFECT_NONE;
    p = lnv_w32i_begin_(t);
    if (p == NULL) return S_OK;
    if (p->drop_in->picture != NULL && p->drop_in->over == t) {   /* first: what the application does now can take long */
        POINT at = lnv_w32i_point_(pt);
        LNV_W32I_PIC_DROP_(p->drop_in->picture, data, &at, p->drop_in->effect);
    }
    action = lnv_w32i_drop_(p, t, data, keys, pt, &dropped_files);
    /* The application only has the names of the files. "Moved" would make the other program delete them, before they are copied or although
     * the application has moved them itself: say that it has nothing to do (an optimized move, see lnv_w32d_outcome_). */
    ours_to_move = action == LNV_DRAG_ACTION_MOVE && dropped_files && p->drop_in->session == NULL;
    if (ours_to_move) {
        lnv_w32i_say_(data, L"Performed DropEffect", DROPEFFECT_NONE);
        lnv_w32i_say_(data, L"Logical Performed DropEffect", DROPEFFECT_MOVE);
        *effect = DROPEFFECT_COPY;
    } else if (action != LNV_DRAG_ACTION_NONE) {
        *effect = lnv_w32i_effect_(p, action);
        lnv_w32i_say_(data, L"Performed DropEffect", *effect);
    }
    lnv_w32i_end_(p, t);
    return S_OK;
}

static HRESULT lnv_w32i_do_qi_(LnvW32DropTarget_ *t, REFIID riid, void **ppv)
{
    if (ppv == NULL) return E_POINTER;
    *ppv = NULL;
    if (!lnv_w32_iid_is_(riid, &lnv_w32_iid_unknown_) && !lnv_w32_iid_is_(riid, &LNV_IID_IDropTarget_)) return E_NOINTERFACE;
    *ppv = &t->iface;
    (void)InterlockedIncrement(&t->refs);
    return S_OK;
}

static ULONG lnv_w32i_do_release_(LnvW32DropTarget_ *t)
{
    const LONG left = InterlockedDecrement(&t->refs);
    if (left == 0) (void)HeapFree(GetProcessHeap(), 0u, t);
    return (ULONG)left;
}

static void lnv_w32i_target_release_(LnvW32DropTarget_ *t)
{
    (void)lnv_w32i_do_release_(t);
}

#if defined(__cplusplus)
HRESULT STDMETHODCALLTYPE LnvW32DropTargetCpp_::QueryInterface(REFIID riid, void **ppv) { return lnv_w32i_do_qi_(owner, riid, ppv); }
ULONG STDMETHODCALLTYPE LnvW32DropTargetCpp_::AddRef(void) { return (ULONG)InterlockedIncrement(&owner->refs); }
ULONG STDMETHODCALLTYPE LnvW32DropTargetCpp_::Release(void) { return lnv_w32i_do_release_(owner); }
HRESULT STDMETHODCALLTYPE LnvW32DropTargetCpp_::DragEnter(IDataObject *data, DWORD keys, POINTL pt, DWORD *effect)
{
    return lnv_w32i_do_enter_(owner, data, keys, pt, effect);
}
HRESULT STDMETHODCALLTYPE LnvW32DropTargetCpp_::DragOver(DWORD keys, POINTL pt, DWORD *effect)
{
    return lnv_w32i_do_over_(owner, keys, pt, effect);
}
HRESULT STDMETHODCALLTYPE LnvW32DropTargetCpp_::DragLeave(void) { return lnv_w32i_do_leave_(owner); }
HRESULT STDMETHODCALLTYPE LnvW32DropTargetCpp_::Drop(IDataObject *data, DWORD keys, POINTL pt, DWORD *effect)
{
    return lnv_w32i_do_drop_(owner, data, keys, pt, effect);
}
#else
static HRESULT STDMETHODCALLTYPE lnv_w32i_qi_(IDropTarget *self, REFIID riid, void **ppv)
{
    return lnv_w32i_do_qi_((LnvW32DropTarget_ *)(void *)self, riid, ppv);
}
static ULONG STDMETHODCALLTYPE lnv_w32i_addref_(IDropTarget *self)
{
    return (ULONG)InterlockedIncrement(&((LnvW32DropTarget_ *)(void *)self)->refs);
}
static ULONG STDMETHODCALLTYPE lnv_w32i_release_(IDropTarget *self)
{
    return lnv_w32i_do_release_((LnvW32DropTarget_ *)(void *)self);
}
static HRESULT STDMETHODCALLTYPE lnv_w32i_enter_(IDropTarget *self, IDataObject *data, DWORD keys, POINTL pt, DWORD *effect)
{
    return lnv_w32i_do_enter_((LnvW32DropTarget_ *)(void *)self, data, keys, pt, effect);
}
static HRESULT STDMETHODCALLTYPE lnv_w32i_move_(IDropTarget *self, DWORD keys, POINTL pt, DWORD *effect)
{
    return lnv_w32i_do_over_((LnvW32DropTarget_ *)(void *)self, keys, pt, effect);
}
static HRESULT STDMETHODCALLTYPE lnv_w32i_exit_(IDropTarget *self)
{
    return lnv_w32i_do_leave_((LnvW32DropTarget_ *)(void *)self);
}
static HRESULT STDMETHODCALLTYPE lnv_w32i_let_go_(IDropTarget *self, IDataObject *data, DWORD keys, POINTL pt, DWORD *effect)
{
    return lnv_w32i_do_drop_((LnvW32DropTarget_ *)(void *)self, data, keys, pt, effect);
}
static IDropTargetVtbl g_lnv_w32i_vtbl_ = {
    lnv_w32i_qi_, lnv_w32i_addref_, lnv_w32i_release_, lnv_w32i_enter_, lnv_w32i_move_, lnv_w32i_exit_, lnv_w32i_let_go_
};
#endif

/* ==== Windows ====================================================================================================== */

static LnvResult lnv_w32i_window_on_(LnvPlatform *p, LnvPlatformWindow *w)
{
    const HWND hwnd = w->surface.kind == LNV_NATIVE_SURFACE_WIN32 ? (HWND)w->surface.window : NULL;
    LnvW32DropTarget_ *t;
    HRESULT hr;
    if (hwnd == NULL || w->drop_target != NULL) return LNV_OK;   /* it was destroyed together with its parent */
    t = (LnvW32DropTarget_ *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*t));
    if (t == NULL) return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "drop: out of memory");
#if defined(__cplusplus)
    new (&t->iface) LnvW32DropTargetCpp_();
    t->iface.owner = t;
#else
    t->iface.lpVtbl = &g_lnv_w32i_vtbl_;
#endif
    t->refs = 1;
    t->w = w;
    t->hwnd = hwnd;
    hr = RegisterDragDrop(hwnd, &t->iface);
    if (FAILED(hr)) {
        lnv_w32i_target_release_(t);
        return lnv_platform_fail_(p, LNV_ERR_IO, "drop: window %u: RegisterDragDrop failed (0x%08lx)", (unsigned)w->id, (unsigned long)hr);
    }
    w->drop_target = t;
    return LNV_OK;
}

static void lnv_w32i_window_off_(LnvPlatform *p, LnvPlatformWindow *w)
{
    LnvW32DropTarget_ *t = w->drop_target;
    if (t == NULL) return;
    (void)RevokeDragDrop(t->hwnd);
    w->drop_target = NULL;
    if (p->drop_in->over == t) {
        if (p->drop_in->picture != NULL) LNV_W32I_PIC_LEAVE_(p->drop_in->picture);
        p->drop_in->over = NULL;
        p->own_drag_moves = false;
    }
    t->w = NULL;
    lnv_w32i_target_release_(t);
}

static LnvResult lnv_w32i_drop_window_(LnvPlatform *p, LnvPlatformWindow *w, bool on)
{
    if (w != NULL) {
        if (on) return lnv_w32i_window_on_(p, w);
        lnv_w32i_window_off_(p, w);
        return LNV_OK;
    }
    for (w = p->windows; w != NULL; w = w->next) lnv_w32i_window_off_(p, w);
    if (p->drop_in->picture != NULL) LNV_W32I_RELEASE_(p->drop_in->picture);
    lnv_free(p->allocator, p->drop_in, sizeof(struct LnvDropIn_), LNV_ALIGNOF(struct LnvDropIn_));
    p->drop_in = NULL;
    p->drop_window = NULL;
    lnv_sdl_win32_accept_drops_(true);
    return LNV_OK;
}

LnvResult lnv_win32_set_drop_handler_(LnvPlatform *p, LnvDropFn fn, void *user, const char *name)
{
    LnvPlatformWindow *w;
    LnvResult r = LNV_OK;
    if (fn == NULL) return p->drop_in != NULL ? lnv_w32i_drop_window_(p, NULL, false) : LNV_OK;
    if (p->drop_in == NULL) {
        p->drop_in = (struct LnvDropIn_ *)lnv_alloc(p->allocator, sizeof(struct LnvDropIn_), LNV_ALIGNOF(struct LnvDropIn_));
        if (p->drop_in == NULL) return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", name);
        memset(p->drop_in, 0, sizeof(struct LnvDropIn_));
        /* Install fn/user before RegisterDragDrop and CoCreateInstance in case the STA pumps callbacks re-entrantly. */
        p->drop_in->fn = fn;
        p->drop_in->user = user;
        p->clip_conv = lnv_clip_conv_();
        p->drop_window = lnv_w32i_drop_window_;
        lnv_sdl_win32_accept_drops_(false);                /* before ours: a window has room for one */
        for (w = p->windows; w != NULL && r == LNV_OK; w = w->next) r = lnv_w32i_window_on_(p, w);
        if (r != LNV_OK) {
            (void)lnv_w32i_drop_window_(p, NULL, false);
            return r;
        }
        if (FAILED(CoCreateInstance(LNV_W32I_GUID_(lnv_w32_clsid_drag_drop_helper_), NULL, CLSCTX_INPROC_SERVER,
                                    LNV_W32I_GUID_(LNV_IID_IDropTargetHelper_), (void **)&p->drop_in->picture))) {
            p->drop_in->picture = NULL;                    /* everything else works */
        }
    }
    p->drop_in->fn = fn;
    p->drop_in->user = user;
    return LNV_OK;
}

void lnv_win32_drop_picture_for_test_(LnvPlatform *p, void *helper)
{
    if (p->drop_in->picture != NULL) LNV_W32I_RELEASE_(p->drop_in->picture);
    p->drop_in->picture = (IDropTargetHelper *)helper;
}

void *lnv_win32_drop_target_for_test_(const LnvPlatformWindow *w)
{
    return w->drop_target != NULL ? &w->drop_target->iface : NULL;
}

void lnv_win32_drop_clear_fn_for_test_(LnvPlatform *p)
{
    if (p != NULL && p->drop_in != NULL) p->drop_in->fn = NULL;
}

#endif /* _WIN32 && LNV_PLATFORM_HAS_SDL3 */
