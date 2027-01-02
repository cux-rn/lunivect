/*
 * Tests: content for the clipboard that is made when it is asked for, and reading without waiting (RFC-0040 §7), on the host backend:
 * there everything is made at once. What Windows does with it is in tests/conformance/platform/win32_clip_iso_offers.c.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/platform.h"
#include "platform_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ==== A host with a clipboard ===================================================================================== */

typedef struct OfferHost {
    char log[512];                      /* "type=content;" of the last set, and '|' for a get */
    uint32_t sets;
    char type[8][LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    char text[8][64];
    size_t size[8];
    uint32_t count;
    char only_text[64];
    bool big_text;                      /* one byte too much */
    LnvResult set_result, get_result;
    uint32_t gets;
} OfferHost;

static void offer_log(char *log, size_t cap, const char *a, const char *b)
{
    const size_t at = strlen(log);
    (void)snprintf(log + at, cap - at, "%s%s", a, b);
}

static LnvResult offer_host_set(void *user, const LnvClipboardItem *items, uint32_t count)
{
    OfferHost *h = (OfferHost *)user;
    uint32_t i;
    h->sets++;
    if (h->set_result != LNV_OK) return h->set_result;
    h->log[0] = '\0';
    h->count = count < 8u ? count : 8u;
    for (i = 0u; i < h->count; ++i) {
        const size_t n = items[i].size < sizeof(h->text[i]) - 1u ? items[i].size : sizeof(h->text[i]) - 1u;
        (void)snprintf(h->type[i], sizeof(h->type[i]), "%s", items[i].mime_type);
        if (n > 0u) memcpy(h->text[i], items[i].data, n);
        h->text[i][n] = '\0';
        h->size[i] = items[i].size;
        offer_log(h->log, sizeof(h->log), items[i].mime_type, "=");
        offer_log(h->log, sizeof(h->log), h->text[i], ";");
    }
    return LNV_OK;
}

static LnvResult offer_host_get(void *user, const char *type, const LnvAllocator *a, size_t max, uint8_t **out, size_t *out_size)
{
    OfferHost *h = (OfferHost *)user;
    uint32_t i;
    LNV_UNUSED(max);
    h->gets++;
    if (h->get_result != LNV_OK) return h->get_result;
    for (i = 0u; i < h->count; ++i) {
        const size_t n = strlen(h->text[i]);
        if (strcmp(h->type[i], type) != 0) continue;
        *out = n > 0u ? (uint8_t *)lnv_alloc(a, n, 1u) : NULL;
        if (n > 0u && *out == NULL) return LNV_ERR_OUT_OF_MEMORY;
        if (n > 0u) memcpy(*out, h->text[i], n);
        *out_size = n;
        return LNV_OK;
    }
    return LNV_ERR_NOT_FOUND;
}

static bool offer_host_has(void *user, const char *type)
{
    const OfferHost *h = (const OfferHost *)user;
    uint32_t i;
    for (i = 0u; i < h->count; ++i) {
        if (strcmp(h->type[i], type) == 0) return true;
    }
    return false;
}

static LnvResult offer_host_list(void *user, LnvStrBuf *out, uint32_t *n)
{
    const OfferHost *h = (const OfferHost *)user;
    uint32_t i;
    LnvResult r = LNV_OK;
    for (i = 0u; i < h->count && r == LNV_OK; ++i) r = lnv_strbuf_append(out, lnv_str_make(h->type[i], strlen(h->type[i]) + 1u));
    *n = h->count;
    return r;
}

static LnvResult offer_host_clear(void *user)
{
    ((OfferHost *)user)->count = 0u;
    return LNV_OK;
}

static LnvResult offer_host_set_text(void *user, const char *utf8)
{
    OfferHost *h = (OfferHost *)user;
    (void)snprintf(h->only_text, sizeof(h->only_text), "%s", utf8);
    return h->set_result;
}

static LnvResult offer_host_get_text(void *user, LnvStrBuf *out)
{
    const OfferHost *h = (const OfferHost *)user;
    LnvResult r;
    char *big;
    if (!h->big_text) return lnv_strbuf_append_cstr(out, h->only_text);
    big = (char *)malloc((size_t)LNV_CLIPBOARD_MAX_BYTES + 1u);
    if (big == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(big, 'x', (size_t)LNV_CLIPBOARD_MAX_BYTES + 1u);
    r = lnv_strbuf_append(out, lnv_str_make(big, (size_t)LNV_CLIPBOARD_MAX_BYTES + 1u));
    free(big);
    return r;
}

typedef enum OfferClip { OFFER_ALL, OFFER_ONLY_TEXT, OFFER_NO_CLIPBOARD, OFFER_DATA_NO_HAS } OfferClip;

typedef struct OfferFx {
    LnvTrackingAllocator tr;
    LnvContext *ctx;
    LnvPlatform *p;
    LnvPlatformWindow *w;
    OfferHost host;
} OfferFx;

static bool offer_fx_begin(OfferFx *f, OfferClip clip)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformHostServices hs = lnv_platform_host_services_init();
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    memset(f, 0, sizeof(*f));
    if (lnv_tracking_allocator_init(&f->tr, lnv_default_allocator()) != LNV_OK) return false;
    cd.allocator = &f->tr.iface;
    cd.flags |= LNV_CONTEXT_CHECK_THREAD;                      /* also in Release */
    hs.user = &f->host;
    if (clip == OFFER_ALL || clip == OFFER_DATA_NO_HAS) {
        hs.set_clipboard_data = offer_host_set;
        hs.get_clipboard_data = offer_host_get;
        if (clip == OFFER_ALL) hs.has_clipboard_format = offer_host_has;
        hs.list_clipboard_formats = offer_host_list;
        hs.clear_clipboard = offer_host_clear;
    }
    if (clip == OFFER_ALL || clip == OFFER_ONLY_TEXT) {
        hs.set_clipboard_text = offer_host_set_text;
        hs.get_clipboard_text = offer_host_get_text;
    }
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    pd.host = &hs;
    wd.host_surface.kind = LNV_NATIVE_SURFACE_WIN32;
    wd.host_surface.window = (void *)(uintptr_t)1u;
    return lnv_context_create(&cd, &f->ctx) == LNV_OK && lnv_platform_create(f->ctx, &pd, &f->p) == LNV_OK &&
           lnv_platform_window_create(f->p, &wd, &f->w) == LNV_OK;
}

static void offer_fx_end(OfferFx *f)
{
    if (f->w != NULL) lnv_platform_window_destroy(f->w);
    lnv_platform_destroy(f->p);
    lnv_context_destroy(f->ctx);
    LNV_CHECK_EQ_U64(lnv_tracking_allocator_report(&f->tr, NULL, NULL), 0u);
    lnv_tracking_allocator_destroy(&f->tr);
}

/* ==== Who offers ================================================================================================== */

typedef struct Offerer {
    OfferFx *f;
    char asked[256];                    /* the types in the order in which they were asked for */
    uint32_t releases;
    const char *fail;                   /* this type cannot be made */
    LnvResult fail_result;
    const char *big;                    /* these are 40 MiB */
    const char *broken;                 /* no text */
    LnvResult make_result;              /* of the files */
    uint32_t mode;                      /* what else it does in the middle of it */
    uint32_t did;
} Offerer;

#define OFFER_DOES_ALL   1u             /* everything that it must not */
#define OFFER_CLOSES     2u             /* the window */
#define OFFER_IN_RELEASE 4u             /* not when it makes content, but when it lets go */

static void offerer_misbehaves(Offerer *o)
{
    LnvPlatform *p = o->f->p;
    const LnvClipboardItem item = { "text/plain", (const uint8_t *)"x", 1u };
    LnvDataOffer again = lnv_data_offer_default();
    LnvEvent ev;
    LnvStrBuf sb;
    uint8_t *data = NULL;
    size_t size = 0u;
    uint64_t id = 1u;
    LnvDragDesc drag = lnv_drag_desc_default();
    o->did++;
    if ((o->mode & OFFER_CLOSES) != 0u) {
        lnv_platform_window_destroy(o->f->w);
        LNV_CHECK(lnv_platform_window_id(o->f->w) != 0u);     /* it is still there: the system may be using it right now */
    }
    if ((o->mode & OFFER_DOES_ALL) == 0u) return;
    lnv_strbuf_init(&sb, NULL);
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_text(p, "x"), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_text(p, &sb), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_data(p, &item, 1u), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_data(p, "text/plain", &data, &size), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_list_formats(p, &sb, NULL), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_clear(p), LNV_ERR_PRECONDITION);
    LNV_CHECK(!lnv_platform_clipboard_has_format(p, "text/plain"));
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_offer(p, &again), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_flush(p), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_read_async(p, "text/plain", (LnvClipboardReadFn)NULL, NULL, &id), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_cancel_read(p, 1u), LNV_ERR_PRECONDITION);
    if (o->f->w != NULL) {
        drag.text_utf8 = "x";
        LNV_CHECK_EQ_INT(lnv_platform_start_drag(p, o->f->w, &drag, &id), LNV_ERR_PRECONDITION);
    }
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_USER;
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
    LNV_CHECK(!lnv_platform_poll_event(p, &ev) && !lnv_platform_wait_event(p, 0, &ev));   /* although there is one */
    LNV_CHECK_EQ_INT(lnv_platform_set_drop_handler(p, (LnvDropFn)NULL, NULL), LNV_ERR_PRECONDITION);
    lnv_platform_destroy(p);                                   /* says no, and everything goes on */
    lnv_strbuf_destroy(&sb);
}

static LnvResult offerer_provide(void *user, const char *type, LnvStrBuf *out)
{
    Offerer *o = (Offerer *)user;
    offer_log(o->asked, sizeof(o->asked), type, ";");
    LNV_CHECK(o->releases == 0u && out->len == 0u);
    if (o->mode != 0u && (o->mode & OFFER_IN_RELEASE) == 0u) offerer_misbehaves(o);
    if (o->fail != NULL && strstr(o->fail, type) != NULL) {
        (void)lnv_strbuf_append_cstr(out, "half of it");
        return o->fail_result;
    }
    if (o->broken != NULL && strstr(o->broken, type) != NULL) return lnv_strbuf_append(out, lnv_str_make("a\0b", 3u));
    if (o->big != NULL && strstr(o->big, type) != NULL) {
        uint32_t i;
        LnvResult r = LNV_OK;
        static char block[1024 * 1024];
        memset(block, 'b', sizeof(block));
        for (i = 0u; i < 40u && r == LNV_OK; ++i) r = lnv_strbuf_append(out, lnv_str_make(block, sizeof(block)));
        return r;
    }
    if (strstr(type, "empty") != NULL) return LNV_OK;
    return lnv_strbuf_append_cstr(out, strncmp(type, "text/", 5u) == 0 ? type + 5 : "binary");
}

static LnvResult offerer_make_files(void *user)
{
    Offerer *o = (Offerer *)user;
    offer_log(o->asked, sizeof(o->asked), "make", ";");
    LNV_CHECK_EQ_INT(o->releases, 0);
    if (o->mode != 0u && (o->mode & OFFER_IN_RELEASE) == 0u) offerer_misbehaves(o);
    return o->make_result;
}

static void offerer_release(void *user)
{
    Offerer *o = (Offerer *)user;
    o->releases++;
    if ((o->mode & OFFER_IN_RELEASE) != 0u) offerer_misbehaves(o);
}

static LnvDataOffer offerer_offer(Offerer *o, const char *const *types, uint32_t n)
{
    LnvDataOffer d = lnv_data_offer_default();
    d.types = types;
    d.type_count = n;
    d.provide = offerer_provide;
    d.release = offerer_release;
    d.user = o;
    return d;
}

/* ==== Offers ====================================================================================================== */

static void test_offer_made_at_once(void)
{
    static const char *const types[5] = { "text/html", "TEXT/Plain; charset=utf-8", "image/png", "text/plain", "x-a/empty" };
    OfferFx f;
    Offerer o;
    LnvDataOffer d;
    LNV_REQUIRE(offer_fx_begin(&f, OFFER_ALL));
    memset(&o, 0, sizeof(o));
    o.f = &f;
    d = offerer_offer(&o, types, 5u);
    LNV_CHECK_OK(lnv_platform_clipboard_set_offer(f.p, &d));
    /* The names as the application has written them, each content once; the host gets the canonical ones. */
    LNV_CHECK(strcmp(o.asked, "text/html;TEXT/Plain; charset=utf-8;image/png;x-a/empty;") == 0);
    LNV_CHECK(strcmp(f.host.log, "text/html=html;text/plain;charset=utf-8=binary;image/png=binary;x-a/empty=;") == 0);
    LNV_CHECK_EQ_INT(o.releases, 1);
    LNV_CHECK_OK(lnv_platform_clipboard_flush(f.p));           /* nothing is left to do */
    LNV_CHECK_EQ_INT(f.host.sets, 1);
    offer_fx_end(&f);
    LNV_CHECK_EQ_INT(o.releases, 1);
}

static void test_offer_leaves_out(void)
{
    static const char *const types[4] = { "text/html", "text/plain", "x/one", "x/two" };
    OfferFx f;
    Offerer o;
    LnvDataOffer d;
    LNV_REQUIRE(offer_fx_begin(&f, OFFER_ALL));
    /* What fails, and what is no text. */
    memset(&o, 0, sizeof(o));
    o.f = &f;
    o.fail = "text/html,x/two";
    o.fail_result = LNV_ERR_IO;
    o.broken = "text/plain";
    d = offerer_offer(&o, types, 4u);
    LNV_CHECK_OK(lnv_platform_clipboard_set_offer(f.p, &d));
    LNV_CHECK(strcmp(f.host.log, "x/one=binary;") == 0 && o.releases == 1u);
    /* Not text, but bytes: there a NUL is fine. */
    memset(&o, 0, sizeof(o));
    o.f = &f;
    o.broken = "text/html";
    LNV_CHECK_OK(lnv_platform_clipboard_set_offer(f.p, &d));
    LNV_CHECK(f.host.count == 4u && f.host.size[0] == 3u);
    /* 64 MiB together: the second one of 40 does not fit, what comes after it does. */
    memset(&o, 0, sizeof(o));
    o.f = &f;
    o.big = "text/plain,x/one";
    LNV_CHECK_OK(lnv_platform_clipboard_set_offer(f.p, &d));
    LNV_CHECK(f.host.count == 3u && f.host.size[1] == 40u * 1024u * 1024u && strcmp(f.host.type[2], "x/two") == 0);
    /* Nothing is left: the clipboard stays, and the application keeps what it has offered. */
    memset(&o, 0, sizeof(o));
    o.f = &f;
    o.fail = "text/html,text/plain,x/one,x/two";
    o.fail_result = LNV_ERR_DEVICE_LOST;
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_offer(f.p, &d), LNV_ERR_DEVICE_LOST);
    LNV_CHECK(f.host.sets == 3u && o.releases == 0u);
    /* The host says no: the same. */
    memset(&o, 0, sizeof(o));
    o.f = &f;
    f.host.set_result = LNV_ERR_BUSY;
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_offer(f.p, &d), LNV_ERR_BUSY);
    LNV_CHECK_EQ_INT(o.releases, 0);
    offer_fx_end(&f);
}

/* Here nobody asks later, so the files have to be there when the clipboard has their names. */
static void test_offer_makes_files(void)
{
    static const char *const types[3] = { "text/plain", "text/uri-list", "x/one" };
    OfferFx f;
    Offerer o;
    LnvDataOffer d;
    LnvEvent ev;
    LNV_REQUIRE(offer_fx_begin(&f, OFFER_ALL));
    memset(&o, 0, sizeof(o));
    o.f = &f;
    d = offerer_offer(&o, types, 3u);
    d.make_files = offerer_make_files;
    LNV_CHECK_OK(lnv_platform_clipboard_set_offer(f.p, &d));
    LNV_CHECK(strcmp(o.asked, "text/plain;text/uri-list;make;x/one;") == 0 && o.releases == 1u && f.host.count == 3u);
    /* They cannot be made: then their names are not there either, but the rest is. */
    memset(&o, 0, sizeof(o));
    o.f = &f;
    o.make_result = LNV_ERR_IO;
    LNV_CHECK_OK(lnv_platform_clipboard_set_offer(f.p, &d));
    LNV_CHECK(o.releases == 1u && f.host.count == 2u && strcmp(f.host.type[1], "x/one") == 0);
    memset(&o, 0, sizeof(o));
    o.f = &f;
    o.make_result = LNV_ERR_OUT_OF_MEMORY;
    d.types = &types[1];
    d.type_count = 1u;
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_offer(f.p, &d), LNV_ERR_OUT_OF_MEMORY);
    LNV_CHECK(strcmp(o.asked, "text/uri-list;make;") == 0 && o.releases == 0u && f.host.sets == 2u);
    /* Without names there are no files. */
    memset(&o, 0, sizeof(o));
    o.f = &f;
    o.fail = "text/uri-list";
    o.fail_result = LNV_ERR_IO;
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_offer(f.p, &d), LNV_ERR_IO);
    LNV_CHECK(strcmp(o.asked, "text/uri-list;") == 0);
    d.types = types;
    LNV_CHECK_OK(lnv_platform_clipboard_set_offer(f.p, &d));
    LNV_CHECK(strcmp(o.asked, "text/uri-list;text/plain;") == 0);
    /* What must not be done in the middle of it. */
    memset(&o, 0, sizeof(o));
    o.f = &f;
    o.mode = OFFER_DOES_ALL;
    d.types = &types[1];
    LNV_CHECK_OK(lnv_platform_clipboard_set_offer(f.p, &d));
    LNV_CHECK(o.did == 2u && o.releases == 1u);
    o.mode = OFFER_CLOSES;
    o.releases = 0u;
    LNV_CHECK_OK(lnv_platform_clipboard_set_offer(f.p, &d));
    LNV_CHECK(o.did == 4u && o.releases == 1u);
    while (lnv_platform_poll_event(f.p, &ev)) {}
    LNV_CHECK(f.p->windows == NULL);
    f.w = NULL;
    /* A program from before that: what is behind its structure is something else. */
    memset(&o, 0, sizeof(o));
    o.f = &f;
    d.size = (uint32_t)LNV_SIZE_THROUGH(LnvDataOffer, user);
    LNV_CHECK_OK(lnv_platform_clipboard_set_offer(f.p, &d));
    LNV_CHECK(strcmp(o.asked, "text/uri-list;") == 0 && o.releases == 1u);
    d.size -= 1u;
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_offer(f.p, &d), LNV_ERR_INVALID_ARGUMENT);
    offer_fx_end(&f);
}

static void test_offer_arguments(void)
{
    static const char *const good[2] = { "text/plain", "text/html" };
    static const char *const bad[2] = { "text/plain", "nothing" };
    static const char *const null_type[2] = { "text/plain", NULL };
    static const char *const twice[2] = { "x/a;B=c", "X/A; b=c" };
    static const char *const dup_skipped_plain[3] = { "text/plain", "text/plain;charset=utf-8", "text/plain;charset=utf-8" };
    static const char *const dup_skipped_plain2[3] = { "text/plain; charset=utf-8", "text/plain", "TEXT/PLAIN" };
    const char *many[65];
    char names[65][16];
    OfferFx f;
    Offerer o;
    LnvDataOffer d;
    uint32_t i;
    LNV_REQUIRE(offer_fx_begin(&f, OFFER_ALL));
    memset(&o, 0, sizeof(o));
    o.f = &f;
    for (i = 0u; i < 65u; ++i) {
        (void)snprintf(names[i], sizeof(names[i]), "x/t%u", (unsigned)i);
        many[i] = names[i];
    }
    d = offerer_offer(&o, good, 2u);
    d.size = 4u;
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_offer(f.p, &d), LNV_ERR_INVALID_ARGUMENT);
    d = offerer_offer(&o, good, 0u);
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_offer(f.p, &d), LNV_ERR_INVALID_ARGUMENT);
    d = offerer_offer(&o, NULL, 2u);
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_offer(f.p, &d), LNV_ERR_INVALID_ARGUMENT);
    d = offerer_offer(&o, good, 2u);
    d.provide = NULL;
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_offer(f.p, &d), LNV_ERR_INVALID_ARGUMENT);
    d = offerer_offer(&o, bad, 2u);
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_offer(f.p, &d), LNV_ERR_INVALID_ARGUMENT);
    d = offerer_offer(&o, null_type, 2u);
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_offer(f.p, &d), LNV_ERR_INVALID_ARGUMENT);
    d = offerer_offer(&o, twice, 2u);
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_offer(f.p, &d), LNV_ERR_INVALID_ARGUMENT);
    d = offerer_offer(&o, dup_skipped_plain, 3u);
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_offer(f.p, &d), LNV_ERR_INVALID_ARGUMENT);
    d = offerer_offer(&o, dup_skipped_plain2, 3u);
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_offer(f.p, &d), LNV_ERR_INVALID_ARGUMENT);
    d = offerer_offer(&o, many, 65u);
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_offer(f.p, &d), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_offer(f.p, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_flush(NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(o.asked[0] == '\0' && o.releases == 0u && f.host.sets == 0u);
    d.type_count = 64u;
    d.release = NULL;                                          /* it need not have one */
    o.asked[0] = '\0';
    LNV_CHECK_OK(lnv_platform_clipboard_set_offer(f.p, &d));
    LNV_CHECK(f.host.sets == 1u && o.releases == 0u);
    offer_fx_end(&f);
}

static void test_offer_other_hosts(void)
{
    static const char *const types[2] = { "text/html", "text/plain" };
    OfferFx f;
    Offerer o;
    LnvDataOffer d;
    /* A clipboard for text takes the text. */
    LNV_REQUIRE(offer_fx_begin(&f, OFFER_ONLY_TEXT));
    memset(&o, 0, sizeof(o));
    o.f = &f;
    d = offerer_offer(&o, types, 2u);
    LNV_CHECK_OK(lnv_platform_clipboard_set_offer(f.p, &d));
    LNV_CHECK(strcmp(f.host.only_text, "plain") == 0 && o.releases == 1u);
    d.type_count = 1u;
    o.releases = 0u;
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_offer(f.p, &d), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(o.releases, 0);
    offer_fx_end(&f);
    LNV_REQUIRE(offer_fx_begin(&f, OFFER_NO_CLIPBOARD));
    memset(&o, 0, sizeof(o));
    o.f = &f;
    o.fail = "text/plain";
    o.fail_result = LNV_ERR_IO;
    {
        static const char *const with_files[2] = { "text/plain", "text/uri-list" };
        LnvDataOffer d2 = offerer_offer(&o, with_files, 2u);
        d2.make_files = offerer_make_files;
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_offer(f.p, &d2), LNV_ERR_UNSUPPORTED);
        LNV_CHECK(o.asked[0] == '\0' && o.releases == 0u);
    }
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_offer(f.p, &d), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(o.asked[0] == '\0' && o.releases == 0u);
    offer_fx_end(&f);
}

static void test_offer_hands_off(void)
{
    static const char *const types[1] = { "text/plain" };
    uint32_t round;
    for (round = 0u; round < 2u; ++round) {
        OfferFx f;
        Offerer o;
        LnvDataOffer d;
        LnvEvent ev;
        const uint32_t when = round == 0u ? 0u : OFFER_IN_RELEASE;
        LNV_REQUIRE(offer_fx_begin(&f, OFFER_ALL));
        memset(&o, 0, sizeof(o));
        o.f = &f;
        o.mode = OFFER_DOES_ALL | when;
        d = offerer_offer(&o, types, 1u);
        LNV_CHECK_OK(lnv_platform_clipboard_set_offer(f.p, &d));
        LNV_CHECK(o.did == 1u && o.releases == 1u && strcmp(f.host.log, "text/plain=plain;") == 0);
        LNV_CHECK(lnv_platform_poll_event(f.p, &ev) && ev.type == LNV_EVENT_USER);
        /* A window is closed with the next look for events. */
        o.mode = OFFER_CLOSES | when;
        o.releases = 0u;
        LNV_CHECK_OK(lnv_platform_clipboard_set_offer(f.p, &d));
        LNV_CHECK(!lnv_platform_poll_event(f.p, &ev) && f.p->windows == NULL);
        f.w = NULL;
        /* All of that was only for the time of the call. */
        LNV_CHECK_OK(lnv_platform_clipboard_set_text(f.p, "after"));
        offer_fx_end(&f);
    }
}

static void test_offer_without_memory(void)
{
    static const char *const types[3] = { "text/html", "text/plain", "x/one" };
    OfferFx f;
    Offerer o;
    LnvDataOffer d;
    LnvAllocStats before, after;
    LnvResult r = LNV_ERR_OUT_OF_MEMORY;
    int n, partly = 0;
    LNV_REQUIRE(offer_fx_begin(&f, OFFER_ALL));
    for (n = 0; n < 32; ++n) {
        memset(&o, 0, sizeof(o));
        o.f = &f;
        d = offerer_offer(&o, types, 3u);
        lnv_tracking_allocator_stats(&f.tr, &before);
        lnv_tracking_allocator_fail_after(&f.tr, n);
        r = lnv_platform_clipboard_set_offer(f.p, &d);
        lnv_tracking_allocator_fail_after(&f.tr, -1);
        lnv_tracking_allocator_stats(&f.tr, &after);
        LNV_CHECK_EQ_U64(after.live_bytes, before.live_bytes);
        LNV_CHECK(r == LNV_OK || r == LNV_ERR_OUT_OF_MEMORY);
        LNV_CHECK_EQ_INT(o.releases, r == LNV_OK ? 1 : 0);
        if (r == LNV_OK && f.host.count == 3u) break;
        if (r == LNV_OK) ++partly;                             /* there was enough for some of them */
    }
    LNV_CHECK_OK(r);
    LNV_CHECK(n >= 4 && partly > 0 && f.host.count == 3u);
    offer_fx_end(&f);
}

/* ==== Reading ===================================================================================================== */

typedef struct Reader {
    OfferFx *f;
    char log[512];                      /* "type:result:content;" */
    uint32_t mode;
    uint32_t runs;
    uint64_t other;                     /* a read to cancel */
} Reader;

#define READER_AGAIN    1u              /* starts another one */
#define READER_PASTES   2u              /* reads and writes the clipboard in the usual way */
#define READER_DESTROYS 4u              /* and takes events */
#define READER_CANCELS  8u
#define READER_CLOSES   16u

static void reader_fn(void *user, LnvResult result, const char *type, const uint8_t *data, size_t size)
{
    Reader *rd = (Reader *)user;
    char text[96];
    LnvEvent ev;
    LNV_CHECK((size > 0u) == (data != NULL) && (result == LNV_OK || size == 0u));
    (void)snprintf(text, sizeof(text), "%s:%d:%.*s;", type, (int)result, (int)size, data != NULL ? (const char *)data : "");
    offer_log(rd->log, sizeof(rd->log), text, "");
    if (rd->runs++ > 0u) return;
    if ((rd->mode & READER_AGAIN) != 0u) LNV_CHECK_OK(lnv_platform_clipboard_read_async(rd->f->p, "x/one", reader_fn, rd, NULL));
    if ((rd->mode & READER_PASTES) != 0u) {
        uint8_t *mine = NULL;
        size_t n = 0u;
        LNV_CHECK_OK(lnv_platform_clipboard_get_data(rd->f->p, "text/html", &mine, &n));
        lnv_platform_clipboard_free(rd->f->p, mine);
        LNV_CHECK_OK(lnv_platform_clipboard_set_text(rd->f->p, "x"));
    }
    if ((rd->mode & READER_DESTROYS) != 0u) {
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_USER;
        LNV_CHECK_OK(lnv_platform_push_event(rd->f->p, &ev));
        LNV_CHECK(!lnv_platform_poll_event(rd->f->p, &ev) && !lnv_platform_wait_event(rd->f->p, 0, &ev));
        lnv_platform_destroy(rd->f->p);
    }
    if ((rd->mode & READER_CANCELS) != 0u) LNV_CHECK_OK(lnv_platform_clipboard_cancel_read(rd->f->p, rd->other));
    if ((rd->mode & READER_CLOSES) != 0u) {
        lnv_platform_window_destroy(rd->f->w);
        LNV_CHECK(rd->f->p->windows == NULL);                  /* the system is not waiting here: at once */
        rd->f->w = NULL;
    }
}

static void offer_host_fill(OfferHost *h)
{
    static const char *const types[5] = { "text/html", "image/png", "image/bmp", "text/plain;charset=utf-8", "x/one" };
    static const char *const texts[5] = { "<b>", "PNG", "BM", "plain", "" };
    uint32_t i;
    for (i = 0u; i < 5u; ++i) {
        (void)snprintf(h->type[i], sizeof(h->type[i]), "%s", types[i]);
        (void)snprintf(h->text[i], sizeof(h->text[i]), "%s", texts[i]);
    }
    h->count = 5u;
}

static void reader_begin(Reader *rd, OfferFx *f, uint32_t mode)
{
    memset(rd, 0, sizeof(*rd));
    rd->f = f;
    rd->mode = mode;
}

static void test_read_async(void)
{
    OfferFx f;
    Reader rd;
    LnvEvent ev;
    uint64_t a = 0u, b = 0u;
    int64_t t;
    uint32_t i;
    LNV_REQUIRE(offer_fx_begin(&f, OFFER_ALL));
    offer_host_fill(&f.host);
    reader_begin(&rd, &f, 0u);
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(f.p, "Text/HTML", reader_fn, &rd, &a));
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(f.p, "image/*", reader_fn, &rd, &b));
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(f.p, "text/rtf", reader_fn, &rd, NULL));
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(f.p, "audio/*", reader_fn, &rd, NULL));
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(f.p, "x/one", reader_fn, &rd, NULL));
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(f.p, "*/*", reader_fn, &rd, NULL));
    LNV_CHECK(a != 0u && b != 0u && a != b);
    LNV_CHECK(rd.runs == 0u && f.host.gets == 0u);              /* never inside of the call */
    LNV_CHECK(!lnv_platform_poll_event(f.p, &ev));
    LNV_CHECK(strcmp(rd.log, "text/html:0:<b>;image/png:0:PNG;text/rtf:-3:;audio/*:-3:;x/one:0:;text/html:0:<b>;") == 0);
    if (rd.runs != 6u) lnv_test_failf(__FILE__, __LINE__, "log '%s'", rd.log);
    LNV_CHECK(!lnv_platform_poll_event(f.p, &ev) && rd.runs == 6u);
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_cancel_read(f.p, a), LNV_ERR_NOT_FOUND);

    /* A name for text that all systems share. */
    reader_begin(&rd, &f, 0u);
    (void)snprintf(f.host.type[0], sizeof(f.host.type[0]), "text/plain;charset=utf-8");
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(f.p, "text/*", reader_fn, &rd, NULL));
    LNV_CHECK(!lnv_platform_poll_event(f.p, &ev) && strcmp(rd.log, "text/plain:0:<b>;") == 0);

    /* A wait ends for it, and a cancelled one still says so, once. */
    reader_begin(&rd, &f, 0u);
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(f.p, "x/one", reader_fn, &rd, &a));
    LNV_CHECK_OK(lnv_platform_clipboard_cancel_read(f.p, a));
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_cancel_read(f.p, a), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(rd.runs, 0);
    t = lnv_time_now_ns();
    LNV_CHECK(!lnv_platform_wait_event(f.p, 5 * LNV_NS_PER_SEC, &ev) && strcmp(rd.log, "x/one:-19:;") == 0);
    LNV_CHECK(lnv_time_now_ns() - t < 2 * LNV_NS_PER_SEC);
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(f.p, "x/one", reader_fn, &rd, NULL));   /* one that is not cancelled does that, too */
    LNV_CHECK(!lnv_platform_wait_event(f.p, 5 * LNV_NS_PER_SEC, &ev) && rd.runs == 2u);
    LNV_CHECK(lnv_time_now_ns() - t < 4 * LNV_NS_PER_SEC);

    /* An error of the clipboard. */
    reader_begin(&rd, &f, 0u);
    f.host.get_result = LNV_ERR_IO;
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(f.p, "image/bmp", reader_fn, &rd, NULL));
    LNV_CHECK(!lnv_platform_poll_event(f.p, &ev) && strcmp(rd.log, "image/bmp:-11:;") == 0);
    f.host.get_result = LNV_OK;

    /* No more than eight at a time; an end makes room. */
    reader_begin(&rd, &f, 0u);
    for (i = 0u; i < 8u; ++i) LNV_CHECK_OK(lnv_platform_clipboard_read_async(f.p, "x/one", reader_fn, &rd, &a));
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_read_async(f.p, "x/one", reader_fn, &rd, &b), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_U64(b, 0u);
    LNV_CHECK(!lnv_platform_poll_event(f.p, &ev) && rd.runs == 8u);
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(f.p, "x/one", reader_fn, &rd, NULL));

    LNV_CHECK_EQ_INT(lnv_platform_clipboard_read_async(f.p, "nothing", reader_fn, &rd, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_read_async(f.p, NULL, reader_fn, &rd, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_read_async(f.p, "x/one", (LnvClipboardReadFn)NULL, &rd, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_cancel_read(f.p, 0u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_cancel_read(f.p, 999u), LNV_ERR_NOT_FOUND);

    /* The one that is left hears of the end of the platform. */
    rd.log[0] = '\0';
    offer_fx_end(&f);
    LNV_CHECK(rd.runs == 9u && strcmp(rd.log, "x/one:-19:;") == 0);
}

static void test_read_async_in_the_callback(void)
{
    OfferFx f;
    Reader rd;
    LnvEvent ev;
    LNV_REQUIRE(offer_fx_begin(&f, OFFER_ALL));
    offer_host_fill(&f.host);
    reader_begin(&rd, &f, READER_AGAIN | READER_PASTES | READER_DESTROYS | READER_CANCELS | READER_CLOSES);
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(f.p, "image/bmp", reader_fn, &rd, NULL));
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(f.p, "image/png", reader_fn, &rd, &rd.other));
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(f.p, "image/bmp", reader_fn, &rd, NULL));
    LNV_CHECK(lnv_platform_poll_event(f.p, &ev) && ev.type == LNV_EVENT_USER);
    /* What it starts is for the next time. */
    LNV_CHECK(strcmp(rd.log, "image/bmp:0:BM;image/png:-19:;image/bmp:0:BM;") == 0);
    LNV_CHECK(!lnv_platform_poll_event(f.p, &ev));
    LNV_CHECK(strcmp(rd.log, "image/bmp:0:BM;image/png:-19:;image/bmp:0:BM;x/one:0:;") == 0);
    /* When the platform goes, nothing new begins. */
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(f.p, "x/one", reader_fn, &rd, NULL));
    offer_fx_end(&f);
    LNV_CHECK_EQ_INT(rd.runs, 5);
}

static void reader_restarts(void *user, LnvResult result, const char *type, const uint8_t *data, size_t size)
{
    Reader *rd = (Reader *)user;
    LNV_UNUSED(type);
    LNV_UNUSED(data);
    LNV_UNUSED(size);
    rd->runs++;
    LNV_CHECK_EQ_INT(result, LNV_ERR_CANCELLED);
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_read_async(rd->f->p, "x/one", reader_restarts, rd, NULL), LNV_ERR_PRECONDITION);
}

static void test_read_async_other_hosts(void)
{
    OfferFx f;
    Reader rd;
    LnvEvent ev;
    int n;
    LnvResult r = LNV_ERR_OUT_OF_MEMORY;
    LNV_REQUIRE(offer_fx_begin(&f, OFFER_ONLY_TEXT));
    reader_begin(&rd, &f, 0u);
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(f.p, "text/plain", reader_fn, &rd, NULL));
    LNV_CHECK(!lnv_platform_poll_event(f.p, &ev));
    (void)snprintf(f.host.only_text, sizeof(f.host.only_text), "words");
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(f.p, "text/plain;charset=utf-8", reader_fn, &rd, NULL));
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(f.p, "text/*", reader_fn, &rd, NULL));
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(f.p, "*/*", reader_fn, &rd, NULL));
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(f.p, "image/*", reader_fn, &rd, NULL));
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(f.p, "text/html", reader_fn, &rd, NULL));
    LNV_CHECK(!lnv_platform_poll_event(f.p, &ev));
    LNV_CHECK(strcmp(rd.log, "text/plain:-3:;text/plain;charset=utf-8:0:words;text/plain:0:words;text/plain:0:words;"
                             "image/*:-3:;text/html:-3:;") == 0);
    reader_begin(&rd, &f, 0u);
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(f.p, "text/plain", reader_restarts, &rd, NULL));
    offer_fx_end(&f);
    LNV_CHECK_EQ_INT(rd.runs, 1);

    LNV_REQUIRE(offer_fx_begin(&f, OFFER_ALL));
    offer_host_fill(&f.host);
    for (n = 0; n < 16 && r == LNV_ERR_OUT_OF_MEMORY; ++n) {
        reader_begin(&rd, &f, 0u);
        lnv_tracking_allocator_fail_after(&f.tr, n);
        r = lnv_platform_clipboard_read_async(f.p, "image/*", reader_fn, &rd, NULL);
        LNV_CHECK(r == LNV_OK || r == LNV_ERR_OUT_OF_MEMORY);
        LNV_CHECK(!lnv_platform_poll_event(f.p, &ev));
        lnv_tracking_allocator_fail_after(&f.tr, -1);
        LNV_CHECK_EQ_INT(rd.runs, r == LNV_OK ? 1 : 0);        /* it was told about, whatever went wrong */
    }
    LNV_CHECK_EQ_INT(n, 3);
    offer_fx_end(&f);

    /* KI-1227: real HOST backend without any clipboard callbacks must fail read_async synchronously. */
    LNV_REQUIRE(offer_fx_begin(&f, OFFER_NO_CLIPBOARD));
    reader_begin(&rd, &f, 0u);
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_read_async(f.p, "text/plain", reader_fn, &rd, NULL), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_read_async(f.p, "text/html", reader_fn, &rd, NULL), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(!lnv_platform_poll_event(f.p, &ev) && rd.runs == 0u);
    offer_fx_end(&f);

    /* KI-1227: real HOST backend with get_clipboard_data but has_clipboard_format == NULL must call get_data directly. */
    LNV_REQUIRE(offer_fx_begin(&f, OFFER_DATA_NO_HAS));
    offer_host_fill(&f.host);
    reader_begin(&rd, &f, 0u);
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(f.p, "text/html", reader_fn, &rd, NULL));
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(f.p, "text/plain;charset=utf-8", reader_fn, &rd, NULL));
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(f.p, "text/rtf", reader_fn, &rd, NULL));
    LNV_CHECK(!lnv_platform_poll_event(f.p, &ev));
    LNV_CHECK(strcmp(rd.log, "text/html:0:<b>;text/plain;charset=utf-8:0:plain;text/rtf:-3:;") == 0);
    offer_fx_end(&f);
}

/* ==== While the host is called ==================================================================================== */

static void test_drop_inside_the_host(void)
{
    OfferFx f;
    LnvEvent ev;
    LNV_REQUIRE(offer_fx_begin(&f, OFFER_ALL));
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_USER;
    LNV_CHECK_OK(lnv_platform_push_event(f.p, &ev));
    f.p->host_cb_depth = 1u;                                   /* as in a service of the host */
    LNV_CHECK(!lnv_platform_poll_event(f.p, &ev) && !lnv_platform_wait_event(f.p, 0, &ev));
    LNV_CHECK_EQ_INT(lnv_platform_set_drop_handler(f.p, (LnvDropFn)NULL, NULL), LNV_ERR_PRECONDITION);
    f.p->host_cb_depth = 0u;
    LNV_CHECK(lnv_platform_poll_event(f.p, &ev) && ev.type == LNV_EVENT_USER);
    offer_fx_end(&f);
}

/* ==== Where it cannot be used ===================================================================================== */

typedef struct OfferThread {
    LnvPlatform *p;
    LnvResult r[5];
} OfferThread;

static void offer_thread(void *user)
{
    static const char *const types[1] = { "text/plain" };
    OfferThread *t = (OfferThread *)user;
    Offerer o;
    LnvDataOffer d;
    memset(&o, 0, sizeof(o));
    d = offerer_offer(&o, types, 1u);
    t->r[0] = lnv_platform_clipboard_set_offer(t->p, &d);
    t->r[1] = lnv_platform_clipboard_flush(t->p);
    t->r[2] = lnv_platform_clipboard_read_async(t->p, "text/plain", reader_fn, NULL, NULL);
    t->r[3] = lnv_platform_clipboard_cancel_read(t->p, 1u);
    t->r[4] = lnv_platform_set_drop_handler(t->p, (LnvDropFn)NULL, NULL);
}

static void test_offer_other_threads_and_backends(void)
{
    static const char *const types[1] = { "text/plain" };
    LnvThread *thread = NULL;
    OfferThread t;
    OfferFx f;
    Offerer o;
    LnvDataOffer d;
    Reader rd;
    LnvEvent ev;
    LnvPlatformBackendIface be;
    const LnvPlatformBackendIface *full;
    uint32_t i;
    LNV_REQUIRE(offer_fx_begin(&f, OFFER_ALL));
    memset(&t, 0, sizeof(t));
    t.p = f.p;
    LNV_REQUIRE(lnv_thread_create(NULL, offer_thread, &t, "intruder", &thread) == LNV_OK);
    lnv_thread_join(thread);
    for (i = 0u; i < 5u; ++i) LNV_CHECK_EQ_INT(t.r[i], LNV_ERR_WRONG_THREAD);

    /* A backend without all of a clipboard, as that of Android. */
    memset(&o, 0, sizeof(o));
    o.f = &f;
    d = offerer_offer(&o, types, 1u);
    reader_begin(&rd, &f, 0u);
    full = f.p->be;
    be = *full;
    f.p->be = &be;
    be.clipboard_set_data = NULL;
    be.clipboard_get_data = NULL;
    LNV_CHECK_OK(lnv_platform_clipboard_set_offer(f.p, &d));
    LNV_CHECK(strcmp(f.host.only_text, "plain") == 0 && f.host.sets == 0u);
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(f.p, "text/*", reader_fn, &rd, NULL));
    LNV_CHECK(!lnv_platform_poll_event(f.p, &ev) && strcmp(rd.log, "text/plain:0:plain;") == 0);
    reader_begin(&rd, &f, 0u);
    f.host.big_text = true;                                    /* of another program */
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(f.p, "text/plain", reader_fn, &rd, NULL));
    LNV_CHECK(!lnv_platform_poll_event(f.p, &ev) && strcmp(rd.log, "text/plain:-9:;") == 0);
    f.host.big_text = false;
    be.clipboard_set_text = NULL;
    be.clipboard_get_text = NULL;
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_offer(f.p, &d), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_read_async(f.p, "text/plain", reader_fn, &rd, NULL), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(o.releases, 1);
    f.p->be = full;
    /* Letters after the '/', of which there is only one, are no pattern. */
    reader_begin(&rd, &f, 0u);
    {
        static const LnvClipboardItem two[2] = { { "x/a", (const uint8_t *)"A", 1u }, { "x/b", (const uint8_t *)"B", 1u } };
        LNV_CHECK_OK(lnv_platform_clipboard_set_data(f.p, two, 2u));
    }
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(f.p, "x/b", reader_fn, &rd, NULL));
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(f.p, "x/*", reader_fn, &rd, NULL));
    LNV_CHECK(!lnv_platform_poll_event(f.p, &ev) && strcmp(rd.log, "x/b:0:B;x/a:0:A;") == 0);
    f.p->be = &be;
    /* It cannot say what there is, or whether it is there. */
    reader_begin(&rd, &f, 0u);
    memset(&o, 0, sizeof(o));
    o.f = &f;
    offer_host_fill(&f.host);
    be = *full;
    be.clipboard_list_formats = NULL;
    be.clipboard_has_format = NULL;
    be.clipboard_set_text = NULL;
    be.clipboard_get_text = NULL;
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(f.p, "image/*", reader_fn, &rd, NULL));
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(f.p, "image/png", reader_fn, &rd, NULL));
    LNV_CHECK(!lnv_platform_poll_event(f.p, &ev) && strcmp(rd.log, "image/*:-3:;image/png:0:PNG;") == 0);
    LNV_CHECK_OK(lnv_platform_clipboard_set_offer(f.p, &d));
    LNV_CHECK(strcmp(f.host.log, "text/plain=plain;") == 0);
    f.p->be = full;
    offer_fx_end(&f);
}

/* ==== Drags of other programs ===================================================================================== */

static void offer_drop_fn(void *user, const LnvDropInput *in, LnvDropReply *out)
{
    LNV_UNUSED(user);
    LNV_UNUSED(in);
    LNV_UNUSED(out);
    lnv_test_failf(__FILE__, __LINE__, "nobody can drop anything here");
}

static void test_drop_handler_of_a_host(void)
{
    OfferFx f;
    LNV_REQUIRE(offer_fx_begin(&f, OFFER_ALL));
    LNV_CHECK_EQ_INT(lnv_platform_set_drop_handler(f.p, offer_drop_fn, NULL), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_OK(lnv_platform_set_drop_handler(f.p, NULL, NULL));
    LNV_CHECK_EQ_INT(lnv_platform_set_drop_handler(NULL, offer_drop_fn, NULL), LNV_ERR_INVALID_ARGUMENT);
    offer_fx_end(&f);
}

static uint32_t g_p1_cancel_calls = 0u;

static LnvResult p1_fake_cancel_drag(LnvPlatform *p, uint64_t drag_id)
{
    g_p1_cancel_calls++;
    if (p->active_drag_id == drag_id) p->active_drag_id = 0ull;
    return LNV_OK;
}

/* P1: cancel_drag and window_destroy called from inside LnvDataOffer.provide must not cancel/free
 * the active drag payload while provide() is still on the stack. */
static void test_drag_reentry_during_provide(void)
{
    OfferFx f;
    LnvPlatformBackendIface be;
    const LnvPlatformBackendIface *orig_be;
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    LnvPlatformWindow *win = NULL;
    LnvEvent ev;

    LNV_REQUIRE(offer_fx_begin(&f, OFFER_ALL));
    orig_be = f.p->be;
    be = *orig_be;
    be.cancel_drag = p1_fake_cancel_drag;
    f.p->be = &be;

    wd.title = "DragSrc";
    wd.width = 200u;
    wd.height = 120u;
    wd.host_surface.kind = LNV_NATIVE_SURFACE_WIN32;
    wd.host_surface.window = (void *)(uintptr_t)0x1234u;
    wd.host_scale = 1.0f;
    LNV_REQUIRE(lnv_platform_window_create(f.p, &wd, &win) == LNV_OK);

    /* Simulate an active outgoing drag while inside LnvDataOffer.provide(). */
    g_p1_cancel_calls = 0u;
    f.p->active_drag_id = 42ull;
    f.p->active_drag_source_wid = win->id;
    f.p->in_provide = true;
    lnv_platform_call_out_(f.p, true);

    /* 1. lnv_platform_cancel_drag must be refused during provide(). */
    LNV_CHECK_EQ_INT(lnv_platform_cancel_drag(f.p, 42ull), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_U64(g_p1_cancel_calls, 0u);
    LNV_CHECK_EQ_U64(f.p->active_drag_id, 42ull);

    /* 2. Destroying the drag source window during provide() must defer cancelling the drag until unwind. */
    lnv_platform_window_destroy(win);
    LNV_CHECK_EQ_U64(g_p1_cancel_calls, 0u);
    LNV_CHECK_EQ_U64(f.p->active_drag_id, 42ull);

    /* Once provide() finishes and deferred windows are reaped, the drag cancels cleanly. */
    lnv_platform_call_back_(f.p, true);
    f.p->in_provide = false;
    (void)lnv_platform_poll_event(f.p, &ev);
    LNV_CHECK_EQ_U64(g_p1_cancel_calls, 1u);
    LNV_CHECK_EQ_U64(f.p->active_drag_id, 0ull);

    f.p->be = orig_be;
    offer_fx_end(&f);
}

LNV_TEST_SUITE(clip_offer) = {
    { "platform.host.offer_made_at_once", test_offer_made_at_once },
    { "platform.host.offer_leaves_out", test_offer_leaves_out },
    { "platform.host.offer_makes_files", test_offer_makes_files },
    { "platform.host.offer_arguments", test_offer_arguments },
    { "platform.host.offer_other_hosts", test_offer_other_hosts },
    { "platform.host.offer_hands_off", test_offer_hands_off },
    { "platform.host.offer_without_memory", test_offer_without_memory },
    { "platform.host.read_async", test_read_async },
    { "platform.host.read_async_in_the_callback", test_read_async_in_the_callback },
    { "platform.host.read_async_other_hosts", test_read_async_other_hosts },
    { "platform.host.drop_handler_inside_the_host", test_drop_inside_the_host },
    { "platform.host.offer_other_threads_and_backends", test_offer_other_threads_and_backends },
    { "platform.host.drop_handler", test_drop_handler_of_a_host },
    { "platform.host.drag_reentry_during_provide", test_drag_reentry_during_provide },
};
LNV_TEST_SUITE_COUNT(clip_offer);
