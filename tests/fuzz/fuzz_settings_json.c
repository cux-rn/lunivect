/*
 * Fuzz target: LnvSettings versioned JSON loader & round-trip (RFC-0028 §7, T5-WB-05).
 * Feeds untrusted bytes into lnv_settings_load_json across USER and WORKSPACE layers,
 * verifies round-trip serialization on LNV_OK, exercises type/read-only invariants,
 * and asserts zero leaks with a tracking allocator.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

typedef struct FzSettingsAlloc_ {
    LnvAllocator iface;
    const LnvAllocator *inner;
    uint64_t live_bytes;
} FzSettingsAlloc_;

static void *fz_st_alloc_(void *u, size_t sz, size_t al)
{
    FzSettingsAlloc_ *a = (FzSettingsAlloc_ *)u;
    void *p = lnv_alloc(a->inner, sz, al);
    if (p != NULL) a->live_bytes += (uint64_t)sz;
    return p;
}

static void *fz_st_realloc_(void *u, void *ptr, size_t os, size_t ns, size_t al)
{
    FzSettingsAlloc_ *a = (FzSettingsAlloc_ *)u;
    void *p = lnv_realloc(a->inner, ptr, os, ns, al);
    if (p != NULL) {
        a->live_bytes += (uint64_t)ns;
        a->live_bytes -= (uint64_t)os;
    }
    return p;
}

static void fz_st_free_(void *u, void *ptr, size_t sz, size_t al)
{
    FzSettingsAlloc_ *a = (FzSettingsAlloc_ *)u;
    if (ptr != NULL) {
        a->live_bytes -= (uint64_t)sz;
        lnv_free(a->inner, ptr, sz, al);
    }
}

static void fz_st_log_noop_(void *user, const LnvLogRecord *rec)
{
    (void)user;
    (void)rec;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    FzSettingsAlloc_ tr;
    LnvContextDesc cd;
    LnvContext *ctx = NULL;
    LnvSettingsDesc sd;
    LnvSettings *s = NULL;
    LnvSettingsLoadReport rep;
    LnvResult r;
    if (data == NULL && size > 0u) return 0;
    if (size > LNV_SETTINGS_MAX_JSON_BYTES + 256u) size = LNV_SETTINGS_MAX_JSON_BYTES + 256u;

    memset(&tr, 0, sizeof(tr));
    tr.inner = lnv_default_allocator();
    tr.iface.size = (uint32_t)sizeof(tr.iface);
    tr.iface.alloc = fz_st_alloc_;
    tr.iface.realloc = fz_st_realloc_;
    tr.iface.free = fz_st_free_;
    tr.iface.user = &tr;

    LnvLogSink sink;
    memset(&sink, 0, sizeof(sink));
    sink.size = (uint32_t)sizeof(sink);
    sink.write = fz_st_log_noop_;
    sink.min_level = LNV_LOG_ERROR;
    cd = lnv_context_desc_default();
    cd.allocator = &tr.iface;
    cd.log = &sink;
    if (lnv_context_create(&cd, &ctx) != LNV_OK) return 0;

    sd = lnv_settings_desc_default();
    sd.schema_version = 2u;
    if (lnv_settings_create(ctx, &sd, &s) == LNV_OK) {
        rep = lnv_settings_load_report_default();
        r = lnv_settings_load_json(s, LNV_SETTINGS_LAYER_USER, (const char *)data, size, &rep);
        if (r == LNV_OK) {
            LnvStrBuf sb, sb2;
            LnvSettingsLoadReport rep2 = lnv_settings_load_report_default();
            lnv_strbuf_init(&sb, &tr.iface);
            lnv_strbuf_init(&sb2, &tr.iface);
            if (lnv_settings_save_json(s, LNV_SETTINGS_LAYER_USER, &sb) == LNV_OK) {
                if (lnv_settings_load_json(s, LNV_SETTINGS_LAYER_WORKSPACE,
                                           lnv_strbuf_cstr(&sb), sb.len, &rep2) != LNV_OK) {
                    abort();
                }
                /* Re-saving reloaded JSON must be byte-for-byte identical. */
                if (lnv_settings_save_json(s, LNV_SETTINGS_LAYER_WORKSPACE, &sb2) == LNV_OK) {
                    if (sb.len != sb2.len ||
                        (sb.len > 0u && memcmp(lnv_strbuf_cstr(&sb), lnv_strbuf_cstr(&sb2), sb.len) != 0)) {
                        abort();
                    }
                }
            }
            lnv_strbuf_destroy(&sb2);
            lnv_strbuf_destroy(&sb);
        } else if (r == LNV_ERR_UNSUPPORTED) {
            if (!rep.newer_version || rep.read_only || rep.corrupt || rep.fell_back_to_defaults) abort();
        } else if (r == LNV_ERR_INVALID_DATA) {
            if (!rep.corrupt || rep.fell_back_to_defaults) abort();
        }
        lnv_settings_destroy(s);
    }

    lnv_context_destroy(ctx);
    if (tr.live_bytes != 0u) abort();
    return 0;
}
