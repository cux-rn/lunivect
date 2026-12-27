/*
 * Lunivect Platform - Win32: content that is made when somebody pastes it, and a thread that reads the clipboard (RFC-0040 §7).
 * SPDX-License-Identifier: MIT
 *
 * Windows is told about a format without its content, and sends WM_RENDERFORMAT to the window that owns the clipboard when somebody
 * wants it. That somebody waits in GetClipboardData, with the clipboard open, for up to 30 s; the message arrives whenever this
 * thread looks for messages, so whoever waits for the clipboard here has to go on doing that (lnv_win32_clip_wait_).
 */
#include "platform_internal.h"

#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>

#include "clipboard_offer.h"
#include "clipboard_win32.h"

#include <string.h>

/* ==== Making it when asked ========================================================================================= */

/* Sleeps for `ms`, but answers those who have sent this thread a message. */
static void lnv_win32_clip_wait_(uint32_t ms)
{
    MSG m;
    (void)MsgWaitForMultipleObjectsEx(0u, NULL, ms, QS_SENDMESSAGE, 0u);
    (void)PeekMessageW(&m, NULL, 0u, 0u, PM_NOREMOVE | PM_QS_SENDMESSAGE);
}

/* The clipboard is open. The content of these types is nothing, but a block cannot be empty: write that down. */
static void lnv_win32_clip_note_empty_(const LnvClipOffer_ *o)
{
    LnvWin32ClipLength_ lengths[LNV_TRANSFER_MAX_TYPES];
    uint32_t i, n = 0u;
    HGLOBAL block;
    UINT id = 0u;
    for (i = 0u; i < o->offer.type_count; ++i) {
        if ((o->empty & ((uint64_t)1u << i)) == 0u) continue;
        lengths[n].type = o->canon[i];
        lengths[n].size = 0u;
        lengths[n++].flags = (uint16_t)LNV_WIN32_CLIP_FLAG_EMPTY_PLACE_;
    }
    if (n == 0u) return;
    block = lnv_win32_clip_lengths_(lengths, n, &id);
    if (block != NULL && SetClipboardData(id, block) == NULL) GlobalFree(block);
}

/* Lets go of the offer if there is nothing left to ask for, or if it was lost while the application made content. */
static void lnv_win32_clip_settle_(LnvPlatform *p, LnvClipOffer_ *o)
{
    uint32_t i;
    for (i = 0u; i < o->slot_count && !o->lost; ++i) {
        if (!o->slots[i].made) return;
    }
    lnv_clip_offer_end_(p, o);
}

static HGLOBAL lnv_win32_clip_encode_(LnvPlatform *p, const LnvClipOffer_ *o, const LnvClipSlot_ *slot, const LnvStrBuf *content)
{
    HGLOBAL block = NULL;
    const char *why = "";
    LnvResult r = lnv_w32_encode_(p->clip_conv, (LnvW32Kind_)slot->kind, (const uint8_t *)content->data, content->len, &block, &why);
    if (r != LNV_OK) LNV_LOG_WARNF(p->ctx, "platform", "clipboard: '%s': %s", o->canon[slot->type], why);
    return block;
}

/* Somebody has the clipboard open and waits for this format. */
static void lnv_win32_clip_render_(LnvPlatform *p, UINT id)
{
    LnvClipOffer_ *o = p->clip_offer;
    LnvClipSlot_ *slot = NULL;
    LnvStrBuf content;
    uint32_t i;
    if (o == NULL || p->in_provide) return;                /* `provide` looks for messages itself: that one gets nothing */
    for (i = 0u; i < o->slot_count; ++i) {
        if (o->slots[i].format == (uint32_t)id) slot = &o->slots[i];
    }
    if (slot == NULL || slot->made) return;                /* Windows has it: this message is not from there */
    o->busy++;
    lnv_strbuf_init(&content, p->allocator);
    if (lnv_clip_offer_paste_(p, o, slot->type, &content) == LNV_OK && !o->lost) {
        HGLOBAL block = lnv_win32_clip_encode_(p, o, slot, &content);
        if (block != NULL) {
            slot->made = SetClipboardData(id, block) != NULL;
            if (!slot->made) GlobalFree(block);
            else p->clip_made++;
            if (slot->made && content.len == 0u) lnv_win32_clip_note_empty_(o);
        }
    }
    lnv_strbuf_destroy(&content);
    o->busy--;
    lnv_win32_clip_settle_(p, o);
}

static LRESULT CALLBACK lnv_win32_clip_proc_(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    LnvPlatform *p = (LnvPlatform *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
    case WM_RENDERFORMAT:
        lnv_win32_clip_render_(p, (UINT)wp);
        return 0;
    case WM_RENDERALLFORMATS:                              /* lnv_platform_destroy has done what could be done */
        return 0;
    case WM_DESTROYCLIPBOARD:                              /* somebody empties it, perhaps we ourselves */
        if (p->clip_offer != NULL) lnv_clip_offer_end_(p, p->clip_offer);
        return 0;
    default:
        return CallWindowProcW((WNDPROC)GetClassLongPtrW(hwnd, GCLP_WNDPROC), hwnd, msg, wp, lp);
    }
}

LnvResult lnv_win32_clip_offer_put_(LnvPlatform *p, LnvClipOffer_ *o, const char *fn)
{
    LnvResult r;
    HWND hwnd;
    uint32_t i, k;
    for (i = 0u; i < o->offer.type_count; ++i) {
        LnvW32Format_ f[LNV_W32_FORMATS_PER_TYPE_];
        const uint32_t n = lnv_w32_formats_of_(o->canon[i], f);
        for (k = 0u; k < n; ++k) {
            uint32_t j = 0u;
            while (j < o->slot_count && o->slots[j].format != (uint32_t)f[k].id) ++j;
            if (j < o->slot_count) continue;               /* "text/html" and "text/html;charset=utf-8" */
            o->slots[j].format = (uint32_t)f[k].id;
            o->slots[j].kind = (uint8_t)f[k].kind;
            o->slots[j].type = (uint8_t)i;
            o->slots[j].made = false;
            o->slot_count++;
        }
        if (n == 0u) return lnv_platform_fail_(p, LNV_ERR_IO, "%s: Windows has no room for the name '%s'", fn, o->canon[i]);
    }
    hwnd = lnv_win32_clip_ensure_hwnd_(p);
    if (hwnd != NULL) {
        (void)SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)p);
        (void)SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)lnv_win32_clip_proc_);
        p->clip_wait = lnv_win32_clip_wait_;
    }
    r = lnv_win32_clip_open_(p, LNV_WIN32_CLIP_TRIES_, fn);
    if (r != LNV_OK) return r;
    if (!EmptyClipboard()) {                               /* releases the offer before this one */
        r = lnv_platform_fail_(p, LNV_ERR_IO, "%s: EmptyClipboard failed (err=%lu)", fn, (unsigned long)GetLastError());
    }
    for (i = 0u; i < o->slot_count && r == LNV_OK; ++i) {
        DWORD err;
        SetLastError(0u);                                  /* it returns NULL in any case */
        (void)SetClipboardData((UINT)o->slots[i].format, NULL);
        err = i + 1u == p->win32_clip_fail_at_for_test ? (DWORD)ERROR_GEN_FAILURE : GetLastError();
        if (err != 0u) {
            (void)EmptyClipboard();
            r = lnv_platform_fail_(p, LNV_ERR_IO, "%s: SetClipboardData(fmt=%u) failed (err=%lu)", fn, (unsigned)o->slots[i].format,
                                   (unsigned long)err);
        }
    }
    if (r == LNV_OK) p->clip_offer = o;
    CloseClipboard();
    return r;
}

LnvResult lnv_win32_clip_offer_flush_(LnvPlatform *p, uint32_t tries, const char *fn)
{
    LnvClipOffer_ *o = p->clip_offer;
    const size_t bytes = (size_t)o->slot_count * sizeof(HGLOBAL);
    HGLOBAL *blocks;
    LnvStrBuf content;
    size_t total = 0u;
    uint32_t t, i;
    LnvResult r;
    /* Another process may have taken the clipboard while WM_DESTROYCLIPBOARD is still queued. */
    if (o->lost || GetClipboardOwner() != (HWND)p->win32_clip_hwnd) {
        lnv_clip_offer_end_(p, o);
        return LNV_OK;
    }
    blocks = (HGLOBAL *)lnv_alloc(p->allocator, bytes, LNV_ALIGNOF(HGLOBAL));
    if (blocks == NULL) return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    memset(blocks, 0, bytes);
    o->busy++;
    /* Before the clipboard is opened, because nobody else can use it as long as it is open. */
    lnv_strbuf_init(&content, p->allocator);
    for (t = 0u; t < o->offer.type_count && !o->lost; ++t) {
        bool needed = false;
        LnvResult pr;
        for (i = 0u; i < o->slot_count; ++i) needed = needed || (o->slots[i].type == t && !o->slots[i].made);
        if (!needed) continue;
        pr = lnv_clip_offer_provide_(p, o, t, &content);
        if (o->lost || GetClipboardOwner() != (HWND)p->win32_clip_hwnd) {
            o->lost = true;
            break;
        }
        if (pr == LNV_OK && content.len > 0u && lnv_clip_offer_is_files_(o, t)) {
            pr = lnv_clip_offer_files_(p, o);
            if (pr != LNV_OK) lnv_strbuf_clear(&content);
        }
        if (o->lost || GetClipboardOwner() != (HWND)p->win32_clip_hwnd) {
            o->lost = true;
            break;
        }
        if (pr != LNV_OK) continue;
        if (content.len > LNV_TRANSFER_MAX_BYTES - total) {
            LNV_LOG_WARNF(p->ctx, "platform", "clipboard: '%s' is left out, there is more than 64 MiB", o->canon[t]);
            continue;
        }
        total += content.len;
        for (i = 0u; i < o->slot_count; ++i) {
            if (o->slots[i].type == t && !o->slots[i].made) blocks[i] = lnv_win32_clip_encode_(p, o, &o->slots[i], &content);
        }
    }
    lnv_strbuf_destroy(&content);
    if (o->lost || GetClipboardOwner() != (HWND)p->win32_clip_hwnd) {
        o->lost = true;
        r = LNV_OK;
    } else {
        r = lnv_win32_clip_open_(p, tries, fn);
        if (r == LNV_OK) {
            if (!o->lost && GetClipboardOwner() == (HWND)p->win32_clip_hwnd) {
                for (i = 0u; i < o->slot_count; ++i) {
                    if (blocks[i] == NULL || o->slots[i].made) continue;   /* somebody has asked meanwhile */
                    o->slots[i].made = SetClipboardData((UINT)o->slots[i].format, blocks[i]) != NULL;
                    if (o->slots[i].made) blocks[i] = NULL;
                }
                lnv_win32_clip_note_empty_(o);
            } else {
                o->lost = true;
            }
            CloseClipboard();
        }
    }
    for (i = 0u; i < o->slot_count; ++i) {
        if (blocks[i] != NULL) GlobalFree(blocks[i]);
    }
    lnv_free(p->allocator, blocks, bytes, LNV_ALIGNOF(HGLOBAL));
    o->busy--;
    lnv_win32_clip_settle_(p, o);
    return r;
}

/* ==== A thread that reads ========================================================================================== */

/* One thread is enough: only one program or thread at a time can have the clipboard open. It ends when there is nothing to do. When the
 * platform is destroyed nobody waits for it, since it can hang in GetClipboardData for 30 s. So it uses nothing of the platform, and
 * holds the module that its code is in. */

#define LNV_WIN32_CLIP_READ_OPEN_MS_ 1000u

typedef struct LnvW32ReadJob_ {
    struct LnvW32ReadJob_ *next;
    uint64_t id;
    LnvResult result;
    LnvW32Bytes_ bytes;
    char want[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    char type[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
} LnvW32ReadJob_;

typedef struct LnvW32ClipReader_ {
    LONG refs;                          /* the platform, and the thread while it runs */
    SRWLOCK lock;                       /* for all of the following */
    LnvPlatform *platform;              /* to wake it; NULL when it is gone */
    const LnvClipConv_ *conv;
    LnvW32ReadJob_ *todo, *done;        /* in order */
    bool running;
} LnvW32ClipReader_;

static void lnv_win32_clip_job_free_(LnvW32ReadJob_ *job)
{
    lnv_w32_bytes_free_(lnv_default_allocator(), &job->bytes);
    lnv_free(lnv_default_allocator(), job, sizeof(*job), LNV_ALIGNOF(LnvW32ReadJob_));
}

static void lnv_win32_clip_jobs_free_(LnvW32ReadJob_ *job)
{
    while (job != NULL) {
        LnvW32ReadJob_ *next = job->next;
        lnv_win32_clip_job_free_(job);
        job = next;
    }
}

static void lnv_win32_clip_job_add_(LnvW32ReadJob_ **list, LnvW32ReadJob_ *job)
{
    while (*list != NULL) list = &(*list)->next;
    job->next = NULL;
    *list = job;
}

static void lnv_win32_clip_reader_release_(LnvW32ClipReader_ *rd)
{
    if (InterlockedDecrement(&rd->refs) != 0) return;
    lnv_win32_clip_jobs_free_(rd->todo);
    lnv_win32_clip_jobs_free_(rd->done);
    lnv_free(lnv_default_allocator(), rd, sizeof(*rd), LNV_ALIGNOF(LnvW32ClipReader_));
}

static bool lnv_win32_clip_reader_wanted_(LnvW32ClipReader_ *rd)
{
    bool wanted;
    AcquireSRWLockShared(&rd->lock);
    wanted = rd->platform != NULL;
    ReleaseSRWLockShared(&rd->lock);
    return wanted;
}

/* `own` is a window of this thread: OpenClipboard(NULL) succeeds although somebody else has it open without a window, and takes it away
 * from there. */
static void lnv_win32_clip_read_job_(LnvW32ClipReader_ *rd, LnvW32ReadJob_ *job, HWND own)
{
    const DWORD begin = GetTickCount();
    const char *why;
    job->result = LNV_ERR_TIMEOUT;
    while (!OpenClipboard(own)) {                         /* somebody else has it open, usually for a moment */
        if (GetTickCount() - begin >= LNV_WIN32_CLIP_READ_OPEN_MS_ || !lnv_win32_clip_reader_wanted_(rd)) return;
        Sleep(5u);
    }
    job->result = lnv_win32_clip_read_(rd->conv, lnv_default_allocator(), job->want, job->type, &job->bytes, &why);
    CloseClipboard();
}

static DWORD WINAPI lnv_win32_clip_reader_main_(void *user)
{
    LnvW32ClipReader_ *rd = (LnvW32ClipReader_ *)user;
    HMODULE module = NULL;
    const HWND own = CreateWindowExW(0u, L"STATIC", L"", 0u, 0, 0, 0, 0, HWND_MESSAGE, NULL, NULL, NULL);
    (void)GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                             (LPCWSTR)(const void *)(uintptr_t)lnv_win32_clip_reader_main_, &module);
    lnv_thread_set_current_name("lnv-clipboard");
    AcquireSRWLockExclusive(&rd->lock);
    while (rd->todo != NULL) {
        LnvW32ReadJob_ *job = rd->todo;
        rd->todo = job->next;
        ReleaseSRWLockExclusive(&rd->lock);
        lnv_win32_clip_read_job_(rd, job, own);
        AcquireSRWLockExclusive(&rd->lock);
        lnv_win32_clip_job_add_(&rd->done, job);
        if (rd->platform != NULL) rd->platform->be->wake(rd->platform);   /* it cannot go away while we have the lock */
    }
    rd->running = false;
    ReleaseSRWLockExclusive(&rd->lock);
    if (own != NULL) (void)DestroyWindow(own);
    lnv_win32_clip_reader_release_(rd);
    if (module != NULL) FreeLibraryAndExitThread(module, 0u);   /* the reference that lnv_win32_clip_read_start_ has taken */
    return 0u;
}

LnvResult lnv_win32_clip_read_start_(LnvPlatform *p, LnvClipReads_ *reads, const LnvClipRead_ *read)
{
    const LnvAllocator *a = lnv_default_allocator();       /* the thread uses it at the same time as we do */
    LnvW32ClipReader_ *rd = reads->reader;
    LnvW32ReadJob_ *job;
    LnvResult r = LNV_OK;
    if (rd == NULL) {
        rd = (LnvW32ClipReader_ *)lnv_alloc(a, sizeof(*rd), LNV_ALIGNOF(LnvW32ClipReader_));
        if (rd == NULL) return LNV_ERR_OUT_OF_MEMORY;
        memset(rd, 0, sizeof(*rd));
        rd->refs = 1;
        InitializeSRWLock(&rd->lock);
        rd->platform = p;
        rd->conv = p->clip_conv;
        reads->reader = rd;
    }
    job = (LnvW32ReadJob_ *)lnv_alloc(a, sizeof(*job), LNV_ALIGNOF(LnvW32ReadJob_));
    if (job == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(job, 0, sizeof(*job));
    job->id = read->id;
    memcpy(job->want, read->want, sizeof(job->want));
    AcquireSRWLockExclusive(&rd->lock);
    lnv_win32_clip_job_add_(&rd->todo, job);
    if (!rd->running) {
        HMODULE module = NULL;
        HANDLE thread = NULL;
        rd->running = true;
        InterlockedIncrement(&rd->refs);
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (LPCWSTR)(const void *)(uintptr_t)lnv_win32_clip_reader_main_,
                               &module)) {
            thread = CreateThread(NULL, 0u, lnv_win32_clip_reader_main_, rd, 0u, NULL);
            if (thread == NULL) (void)FreeLibrary(module);
        }
        if (thread != NULL) {
            (void)CloseHandle(thread);
        } else {
            rd->running = false;
            InterlockedDecrement(&rd->refs);
            rd->todo = NULL;                               /* it was the only one, or somebody would be running */
            lnv_win32_clip_job_free_(job);
            r = LNV_ERR_OUT_OF_MEMORY;
        }
    }
    ReleaseSRWLockExclusive(&rd->lock);
    return r;
}

void lnv_win32_clip_read_forget_(LnvClipReads_ *reads, uint64_t id)
{
    LnvW32ClipReader_ *rd = reads->reader;
    LnvW32ReadJob_ **at, *job;
    AcquireSRWLockExclusive(&rd->lock);
    for (at = &rd->todo; *at != NULL && (*at)->id != id; at = &(*at)->next) {}
    job = *at;
    if (job != NULL) *at = job->next;
    ReleaseSRWLockExclusive(&rd->lock);
    if (job != NULL) lnv_win32_clip_job_free_(job);
}

void lnv_win32_clip_reads_take_(LnvPlatform *p, LnvClipReads_ *reads)
{
    LnvW32ClipReader_ *rd = reads->reader;
    LnvW32ReadJob_ *job, *next;
    AcquireSRWLockExclusive(&rd->lock);
    job = rd->done;
    rd->done = NULL;
    ReleaseSRWLockExclusive(&rd->lock);
    for (; job != NULL; job = next) {
        LnvClipRead_ *read = reads->first;
        next = job->next;
        while (read != NULL && read->id != job->id) read = read->next;   /* none: it was cancelled, and has been told so */
        if (read != NULL) lnv_clip_read_done_(p, read, job->result, job->type, job->bytes.data, job->bytes.size);
        lnv_win32_clip_job_free_(job);
    }
}

void lnv_win32_clip_reads_end_(LnvClipReads_ *reads)
{
    LnvW32ClipReader_ *rd = reads->reader;
    LnvW32ReadJob_ *todo;
    reads->reader = NULL;
    AcquireSRWLockExclusive(&rd->lock);
    rd->platform = NULL;
    todo = rd->todo;
    rd->todo = NULL;
    ReleaseSRWLockExclusive(&rd->lock);
    lnv_win32_clip_jobs_free_(todo);
    lnv_win32_clip_reader_release_(rd);
}

#endif /* _WIN32 */
