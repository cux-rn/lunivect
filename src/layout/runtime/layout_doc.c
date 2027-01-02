/*
 * Lunivect Layout Runtime - document loading (text/binary/uri), diagnostics, refcounting,
 * static value conversion, and Theme/StyleSheet builder (T3-LAY-03, RFC-0015 §6.1–§6.2).
 * SPDX-License-Identifier: MIT
 */
#include "layout_internal.h"
#include "lunivect/core/overflow.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

LnvAtomicPtr lnv_layout_machine_ops_;

/* ==== Diagnostics Public API (RFC-0015 §6.1) ================================================= */

uint32_t lnv_layout_diag_count(const LnvLayoutDiagList *list)
{
    if (list == NULL || list->sema == NULL) return 0u;
    return list->sema->count;
}

LnvResult lnv_layout_diag_get(const LnvLayoutDiagList *list, uint32_t index, LnvLayoutDiag *out_diag)
{
    const LnvlSemaDiag *sd;
    if (out_diag != NULL) memset(out_diag, 0, sizeof(*out_diag));
    if (list == NULL || out_diag == NULL || list->sema == NULL || index >= list->sema->count) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    sd = &list->sema->items[index];
    out_diag->code = sd->code;
    out_diag->severity = (LnvLayoutSeverity)sd->severity;
    out_diag->file = sd->file;
    out_diag->byte_offset = sd->offset;
    out_diag->byte_length = sd->length;
    out_diag->line = sd->start_line;
    out_diag->column = sd->start_col;
    out_diag->message = sd->message;
    out_diag->hint = (sd->hint[0] != '\0') ? sd->hint : NULL;
    return LNV_OK;
}

void lnv_layout_diag_list_destroy(LnvLayoutDiagList *list)
{
    LnvContext *ctx;
    const LnvAllocator *alloc;
    if (list == NULL) return;
    ctx = list->ctx;
    alloc = list->alloc;
    if (list->sema != NULL) {
        lnvl_sema_diag_list_destroy(list->sema);
    }
    lnv_free(alloc, list, sizeof(*list), LNV_ALIGNOF(LnvLayoutDiagList));
    lnv_context_object_destroyed(ctx);
}

static LnvLayoutDiagList *wrap_sema_diags_(LnvContext *ctx, LnvlSemaDiagList *sema_diags)
{
    const LnvAllocator *alloc = lnv_context_allocator(ctx);
    LnvLayoutDiagList *dl;
    if (sema_diags == NULL) return NULL;
    dl = (LnvLayoutDiagList *)lnv_alloc(alloc, sizeof(*dl), LNV_ALIGNOF(LnvLayoutDiagList));
    if (dl == NULL) {
        lnvl_sema_diag_list_destroy(sema_diags);
        return NULL;
    }
    dl->ctx = ctx;
    dl->alloc = alloc;
    dl->sema = sema_diags;
    lnv_context_object_created(ctx);
    return dl;
}

static LnvLayoutDiagList *make_single_diag_(LnvContext *ctx, const char *code, const char *file, const char *msg)
{
    const LnvAllocator *alloc = lnv_context_allocator(ctx);
    LnvlSemaDiagList *sl = (LnvlSemaDiagList *)lnv_alloc(alloc, sizeof(*sl), LNV_ALIGNOF(LnvlSemaDiagList));
    LnvlSemaDiag *d;
    if (sl == NULL) return NULL;
    memset(sl, 0, sizeof(*sl));
    sl->alloc = alloc;
    d = (LnvlSemaDiag *)lnv_alloc(alloc, sizeof(*d), LNV_ALIGNOF(LnvlSemaDiag));
    if (d == NULL) {
        lnv_free(alloc, sl, sizeof(*sl), LNV_ALIGNOF(LnvlSemaDiagList));
        return NULL;
    }
    memset(d, 0, sizeof(*d));
    snprintf(d->code, sizeof(d->code), "%s", code != NULL ? code : "LNVL2001");
    d->severity = LNVL_SEMA_DIAG_ERROR;
    snprintf(d->file, sizeof(d->file), "%s", file != NULL ? file : "<memory>");
    d->start_line = 1u;
    d->start_col = 1u;
    d->end_line = 1u;
    d->end_col = 1u;
    snprintf(d->message, sizeof(d->message), "%s", msg != NULL ? msg : "layout load error");
    sl->items = d;
    sl->count = 1u;
    sl->cap = 1u;
    sl->error_count = 1u;
    return wrap_sema_diags_(ctx, sl);
}

/* ==== FileSystem Adapter for `uses` Resolution =============================================== */

typedef struct FsResolverCtx_ {
    const LnvFileSystem *fs;
} FsResolverCtx_;

static bool fs_res_exists_(void *user, const char *rel_path)
{
    const FsResolverCtx_ *fc = (const FsResolverCtx_ *)user;
    LnvFile *f = NULL;
    if (fc == NULL || fc->fs == NULL || fc->fs->open_read == NULL || rel_path == NULL) return false;
    if (fc->fs->open_read(fc->fs->user, rel_path, &f) != LNV_OK || f == NULL) return false;
    if (fc->fs->close != NULL) fc->fs->close(fc->fs->user, f);
    return true;
}

static LnvResult fs_res_read_all_(void *user, const char *rel_path, const LnvAllocator *alloc,
                                  char **out_utf8, size_t *out_len)
{
    const FsResolverCtx_ *fc = (const FsResolverCtx_ *)user;
    void *data = NULL;
    size_t sz = 0u;
    LnvResult r;
    if (out_utf8 != NULL) *out_utf8 = NULL;
    if (out_len != NULL) *out_len = 0u;
    if (fc == NULL || fc->fs == NULL || rel_path == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_fs_read_all(fc->fs, rel_path, alloc, LNV_LAYOUT_MAX_FILE_BYTES, &data, &sz);
    if (r != LNV_OK) return r;
    if (out_utf8 != NULL) *out_utf8 = (char *)data;
    if (out_len != NULL) *out_len = sz;
    return LNV_OK;
}

/* ==== Document Refcounting & Loading (RFC-0015 §6.2) ========================================= */

/* `ui_effects` holds effect_count filters and behind them as many shadows; of each pair one is in use, the one that
 * effects[i] is. */
static LnvFilterOp *ui_filters_(const LnvlSemaDoc *doc)
{
    return (LnvFilterOp *)doc->ui_effects;
}

static LnvUiShadow *ui_shadows_(const LnvlSemaDoc *doc)
{
    return (LnvUiShadow *)(void *)(ui_filters_(doc) + doc->effect_count);
}

static LnvFilterOp ui_filter_of_(const LnvlSemaEffect *e)
{
    const LnvVec2 offset = lnv_vec2(e->num[0], e->num[1]);
    const LnvColor8 color = lnv_color8(e->rgba[0], e->rgba[1], e->rgba[2], e->rgba[3]);
    const float amount = e->num[0];
    LnvFilterOp op;
    switch (e->type) {
    case LNVL_EFFECT_SATURATE: return lnv_filter_saturate(amount);
    case LNVL_EFFECT_BRIGHTNESS: return lnv_filter_gain_offset(amount, 0.0f);
    case LNVL_EFFECT_CONTRAST: return lnv_filter_gain_offset(amount, 0.5f - 0.5f * amount);
    case LNVL_EFFECT_MATRIX: return lnv_filter_color_matrix(e->num);
    case LNVL_EFFECT_DROP_SHADOW:
    case LNVL_EFFECT_INNER_SHADOW:
        op = e->type == LNVL_EFFECT_DROP_SHADOW ? lnv_filter_drop_shadow(offset, e->num[2], color)
                                                : lnv_filter_inner_shadow(offset, e->num[2], color);
        op.u.shadow.spread = e->num[3];
        op.u.shadow.intensity = e->num[4];
        return op;
    case LNVL_EFFECT_OUTLINE:
        op = lnv_filter_outline(e->num[0], color);
        op.u.outline.inner = e->num[1];
        return op;
    case LNVL_EFFECT_NOISE:
        op = lnv_filter_noise(amount);
        op.u.noise.size = e->num[1];
        op.u.noise.seed = e->seed;
        op.u.noise.flags = e->on != 0u ? LNV_FILTER_NOISE_COLOR : 0u;
        return op;
    case LNVL_EFFECT_BLOOM:
        op = lnv_filter_bloom(e->num[0], e->num[1]);
        op.u.bloom.threshold = e->num[2];
        op.u.bloom.soft_knee = e->num[3];
        op.u.bloom.tint = color;
        return op;
    default: return lnv_filter_blur(e->num[0]);
    }
}

/* Once per document, so that setting a property or making a theme copies from there and needs no buffer. */
static bool make_ui_effects_(LnvlSemaDoc *doc)
{
    const uint32_t n = doc->effect_count;   /* at most LNVL_SEMA_MAX_EFFECTS */
    uint32_t i;
    if (n == 0u) return true;
    doc->ui_effects_bytes = (size_t)n * (sizeof(LnvFilterOp) + sizeof(LnvUiShadow));
    doc->ui_effects = lnv_alloc(doc->alloc, doc->ui_effects_bytes, 16u);
    if (doc->ui_effects == NULL) return false;
    memset(doc->ui_effects, 0, doc->ui_effects_bytes);
    for (i = 0u; i < n; ++i) {
        const LnvlSemaEffect *e = &doc->effects[i];
        if (e->type != LNVL_EFFECT_SHADOW) {
            ui_filters_(doc)[i] = ui_filter_of_(e);
        } else {
            LnvUiShadow *s = &ui_shadows_(doc)[i];
            s->offset = lnv_vec2(e->num[0], e->num[1]);
            s->blur = e->num[2];
            s->spread = e->num[3];
            s->color = lnv_color8(e->rgba[0], e->rgba[1], e->rgba[2], e->rgba[3]);
            s->flags = e->on != 0u ? LNV_UI_SHADOW_INSET : 0u;
        }
    }
    return true;
}

static LnvLayoutDoc *doc_wrap_(LnvContext *ctx, LnvlSemaDoc *sema, LnvlCst *kept_cst, const char *src_name,
                               LnvLayoutSchema *schema)
{
    const LnvAllocator *alloc = lnv_context_allocator(ctx);
    LnvLayoutDoc *doc;
    if (!make_ui_effects_(sema)) return NULL;
    doc = (LnvLayoutDoc *)lnv_alloc(alloc, sizeof(*doc), LNV_ALIGNOF(LnvLayoutDoc));
    if (doc == NULL) return NULL;
    memset(doc, 0, sizeof(*doc));
    doc->ctx = ctx;
    doc->alloc = alloc;
    lnv_atomic_store_u32(&doc->refcount, 1u, LNV_ORDER_RELAXED);
    doc->sema = sema;
    doc->kept_cst = kept_cst;
    if (src_name != NULL && src_name[0] != '\0') {
        size_t n = strlen(src_name);
        doc->source_name = (char *)lnv_alloc(alloc, n + 1u, 1u);
        if (doc->source_name == NULL) {
            lnv_free(alloc, doc, sizeof(*doc), LNV_ALIGNOF(LnvLayoutDoc));
            return NULL;
        }
        memcpy(doc->source_name, src_name, n);
        doc->source_name[n] = '\0';
        doc->source_name_bytes = n + 1u;
    }
    if (sema->machine_count > 0u) { /* less than there are nodes: no overflow */
        const size_t bytes = sizeof(LnvLayoutMachines_) + (size_t)sema->machine_count * sizeof(LnvAtomicPtr);
        doc->machines = (LnvLayoutMachines_ *)lnv_alloc(alloc, bytes, LNV_ALIGNOF(LnvLayoutMachines_));
        if (doc->machines == NULL) {
            if (doc->source_name != NULL) lnv_free(alloc, doc->source_name, doc->source_name_bytes, 1u);
            lnv_free(alloc, doc, sizeof(*doc), LNV_ALIGNOF(LnvLayoutDoc));
            return NULL;
        }
        memset(doc->machines, 0, bytes);
        doc->machines->made = (LnvAtomicPtr *)(void *)(doc->machines + 1);
        doc->machines->count = sema->machine_count;
    }
    if (schema != NULL) {
        lnv_layout_schema_retain(schema);
        doc->schema = schema;
        sema->schema = &schema->app.table;
    }
    lnv_context_object_created(ctx);
    return doc;
}

/* The fields that an application of any version has; what came later is asked for with LNV_DESC_HAS. */
static bool load_desc_ok_(const LnvLayoutLoadDesc *desc)
{
    return desc->size >= offsetof(LnvLayoutLoadDesc, schema);
}

static LnvLayoutSchema *load_desc_schema_(const LnvLayoutLoadDesc *desc)
{
    return desc != NULL && LNV_DESC_HAS(desc, LnvLayoutLoadDesc, schema) ? desc->schema : NULL;
}

void lnv_layout_schema_retain(LnvLayoutSchema *schema)
{
    if (schema != NULL) (void)lnv_atomic_fetch_add_u32(&schema->refcount, 1u, LNV_ORDER_RELAXED);
}

void lnv_layout_schema_release(LnvLayoutSchema *schema)
{
    if (schema != NULL && lnv_atomic_fetch_sub_u32(&schema->refcount, 1u, LNV_ORDER_ACQ_REL) == 1u) schema->destroy(schema);
}

void lnv_layout_doc_retain(LnvLayoutDoc *doc)
{
    if (doc == NULL) return;
    lnv_atomic_fetch_add_u32(&doc->refcount, 1u, LNV_ORDER_RELAXED);
}

void lnv_layout_doc_release(LnvLayoutDoc *doc)
{
    LnvContext *ctx;
    const LnvAllocator *alloc;
    if (doc == NULL) return;
    if (lnv_atomic_fetch_sub_u32(&doc->refcount, 1u, LNV_ORDER_ACQ_REL) > 1u) return;
    ctx = doc->ctx;
    alloc = doc->alloc;
    if (doc->source_name != NULL) {
        lnv_free(alloc, doc->source_name, doc->source_name_bytes, 1u);
        doc->source_name = NULL;
        doc->source_name_bytes = 0u;
    }
    if (doc->machines != NULL) {
        const uint32_t count = doc->machines->count;
        const LnvUiMachineBridge_ *bridge =
            (const LnvUiMachineBridge_ *)lnv_atomic_load_ptr(&doc->machines->bridge, LNV_ORDER_ACQUIRE);
        uint32_t i;
        for (i = 0u; i < count; ++i) {
            LnvMachine *m = (LnvMachine *)lnv_atomic_load_ptr(&doc->machines->made[i], LNV_ORDER_ACQUIRE);
            if (m != NULL && bridge != NULL) bridge->release(m);
        }
        lnv_free(alloc, doc->machines, sizeof(LnvLayoutMachines_) + (size_t)count * sizeof(LnvAtomicPtr), LNV_ALIGNOF(LnvLayoutMachines_));
    }
    if (doc->kept_cst != NULL) lnvl_cst_destroy(doc->kept_cst);
    if (doc->sema != NULL) lnvl_sema_doc_destroy(doc->sema);
    lnv_layout_schema_release(doc->schema);
    lnv_free(alloc, doc, sizeof(*doc), LNV_ALIGNOF(LnvLayoutDoc));
    lnv_context_object_destroyed(ctx);
}

LnvLayoutDocKind lnv_layout_doc_kind(const LnvLayoutDoc *doc)
{
    if (doc == NULL || doc->sema == NULL) return LNV_LAYOUT_DOC_UI;
    return (LnvLayoutDocKind)doc->sema->doc_kind;
}

LnvResult lnv_layout_load_text(LnvContext *ctx, const char *utf8, size_t len,
                               const LnvLayoutLoadDesc *desc,
                               LnvLayoutDoc **out_doc,
                               LnvLayoutDiagList **out_diags)
{
    const LnvLayoutMachineOps_ *machines = lnv_layout_machine_code_();
    const LnvAllocator *alloc;
    uint32_t pflags = LNVL_PARSE_DEFAULT;
    const char *src_name = "<memory>";
    LnvlCst *cst = NULL;
    LnvlSemaDoc *sema = NULL;
    LnvlSemaDiagList *sdiags = NULL;
    LnvlSemaOptions sopts;
    FsResolverCtx_ fctx;
    LnvlSemaResResolver rres;
    LnvLayoutDoc *doc = NULL;
    LnvResult r;

    if (out_doc != NULL) *out_doc = NULL;
    if (out_diags != NULL) *out_diags = NULL;
    if (ctx == NULL || out_doc == NULL || (utf8 == NULL && len > 0u)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (desc != NULL) {
        if (!load_desc_ok_(desc)) return LNV_ERR_INVALID_ARGUMENT;
        if ((desc->flags & ~(LNV_LAYOUT_LOAD_FAST_NO_TRIVIA | LNV_LAYOUT_LOAD_KEEP_CST)) != 0u) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        if (desc->source_name != NULL && desc->source_name[0] != '\0') src_name = desc->source_name;
        if ((desc->flags & LNV_LAYOUT_LOAD_FAST_NO_TRIVIA) != 0u &&
            (desc->flags & LNV_LAYOUT_LOAD_KEEP_CST) == 0u) {
            pflags |= LNVL_PARSE_FAST;
        }
    }
    if (len > LNV_LAYOUT_MAX_FILE_BYTES) {
        if (out_diags != NULL) {
            *out_diags = make_single_diag_(ctx, "LNVL2004", src_name, "layout text exceeds 8 MiB limit");
        }
        return LNV_ERR_LIMIT_EXCEEDED;
    }

    alloc = lnv_context_allocator(ctx);
    r = lnvl_parse(alloc, utf8 != NULL ? utf8 : "", len, pflags, &cst);
    if (r != LNV_OK || cst == NULL) {
        if (out_diags != NULL) {
            *out_diags = make_single_diag_(ctx, r == LNV_ERR_LIMIT_EXCEEDED ? "LNVL2004" : "LNVL2001",
                                           src_name, "failed to parse layout text");
        }
        return r != LNV_OK ? r : LNV_ERR_PARSE;
    }

    memset(&sopts, 0, sizeof(sopts));
    sopts.source_name = src_name;
    if (load_desc_schema_(desc) != NULL) sopts.schema = &load_desc_schema_(desc)->app.table;
    if (desc != NULL && desc->fs != NULL) {
        fctx.fs = desc->fs;
        rres.user = &fctx;
        rres.exists = fs_res_exists_;
        rres.read_all = fs_res_read_all_;
        sopts.res_resolver = &rres;
    }

    r = lnvl_sema_analyze_with_(alloc, cst, &sopts, machines != NULL ? machines->parse : NULL, &sema, &sdiags);
    if (out_diags != NULL && sdiags != NULL) {
        *out_diags = wrap_sema_diags_(ctx, sdiags);
    } else if (sdiags != NULL) {
        lnvl_sema_diag_list_destroy(sdiags);
    }

    if (r != LNV_OK || sema == NULL) {
        lnvl_cst_destroy(cst);
        if (sema != NULL) lnvl_sema_doc_destroy(sema);
        return r != LNV_OK ? r : LNV_ERR_PARSE;
    }

    /* Reject embedded NUL in string literals/table (44-H) so runtime C-string helpers match alloc sizes. */
    {
        uint32_t si;
        for (si = 0u; si < sema->string_count; ++si) {
            if (sema->strings[si] != NULL &&
                memchr(sema->strings[si], '\0', sema->string_lens[si]) != NULL) {
                lnvl_cst_destroy(cst);
                lnvl_sema_doc_destroy(sema);
                if (out_diags != NULL) {
                    if (*out_diags != NULL) lnv_layout_diag_list_destroy(*out_diags);
                    *out_diags = make_single_diag_(ctx, "LNVL2001", src_name,
                                                   "string literal contains embedded NUL byte");
                }
                return LNV_ERR_INVALID_DATA;
            }
        }
    }

    if (desc != NULL && (desc->flags & LNV_LAYOUT_LOAD_KEEP_CST) != 0u) {
        doc = doc_wrap_(ctx, sema, cst, src_name, load_desc_schema_(desc));
    } else {
        lnvl_cst_destroy(cst);
        cst = NULL;
        doc = doc_wrap_(ctx, sema, NULL, src_name, load_desc_schema_(desc));
    }
    if (doc == NULL) {
        if (cst != NULL) lnvl_cst_destroy(cst);
        lnvl_sema_doc_destroy(sema);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    *out_doc = doc;
    return LNV_OK;
}

LnvResult lnv_layout_load_binary(LnvContext *ctx, const void *bytes, size_t len,
                                 const LnvLayoutLoadDesc *desc,
                                 LnvLayoutDoc **out_doc,
                                 LnvLayoutDiagList **out_diags)
{
    const LnvAllocator *alloc;
    const char *src_name = "<memory>";
    LnvlSemaDoc *sema = NULL;
    LnvLayoutDoc *doc = NULL;
    const LnvLayoutMachineOps_ *machines = lnv_layout_machine_code_();
    char err_buf[224];
    LnvResult r;

    if (out_doc != NULL) *out_doc = NULL;
    if (out_diags != NULL) *out_diags = NULL;
    if (ctx == NULL || out_doc == NULL || (bytes == NULL && len > 0u)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (desc != NULL) {
        if (!load_desc_ok_(desc)) return LNV_ERR_INVALID_ARGUMENT;
        /* desc->fs is intentionally ignored by load_binary (self-contained .lnvlb, RFC-0015 §6.2). */
        if (desc->source_name != NULL && desc->source_name[0] != '\0') src_name = desc->source_name;
    }
    if (len > LNV_LAYOUT_MAX_FILE_BYTES) {
        if (out_diags != NULL) {
            *out_diags = make_single_diag_(ctx, "LNVL2004", src_name, "binary layout exceeds 8 MiB limit");
        }
        return LNV_ERR_LIMIT_EXCEEDED;
    }

    alloc = lnv_context_allocator(ctx);
    err_buf[0] = '\0';
    r = lnvl_binary_decode_with_(bytes, len, alloc, machines != NULL ? machines->decode : NULL, &sema, err_buf, sizeof(err_buf));
    if (r == LNV_ERR_PRECONDITION) (void)lnv_context_fail(ctx, r, "%s: %s", src_name, err_buf);
    if (r != LNV_OK || sema == NULL) {
        if (out_diags != NULL) {
            *out_diags = make_single_diag_(ctx,
                                           r == LNV_ERR_LIMIT_EXCEEDED ? "LNVL2004" : "LNVL2001",
                                           src_name,
                                           err_buf[0] != '\0' ? err_buf : "invalid .lnvlb binary layout");
        }
        if (sema != NULL) lnvl_sema_doc_destroy(sema);
        return r != LNV_OK ? r : LNV_ERR_INVALID_DATA;
    }

    doc = doc_wrap_(ctx, sema, NULL, src_name, load_desc_schema_(desc));
    if (doc == NULL) {
        lnvl_sema_doc_destroy(sema);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    *out_doc = doc;
    return LNV_OK;
}

LnvResult lnv_layout_load_uri(LnvContext *ctx, const char *res_uri,
                              const LnvLayoutLoadDesc *desc,
                              LnvLayoutDoc **out_doc,
                              LnvLayoutDiagList **out_diags)
{
    const LnvAllocator *alloc;
    char rel[LNV_PATH_MAX_BYTES];
    size_t rel_len = 0u;
    void *data = NULL;
    size_t sz = 0u;
    LnvLayoutLoadDesc sub_desc;
    LnvResult r;

    if (out_doc != NULL) *out_doc = NULL;
    if (out_diags != NULL) *out_diags = NULL;
    if (ctx == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (res_uri == NULL || desc == NULL || !load_desc_ok_(desc) ||
        desc->fs == NULL || out_doc == NULL) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_layout_load_uri: invalid arguments (res_uri, desc, desc->fs, and out_doc must be valid)");
    }

    r = lnv_res_uri_to_path(res_uri, strlen(res_uri), rel, sizeof(rel), &rel_len);
    if (r != LNV_OK) {
        if (out_diags != NULL) {
            *out_diags = make_single_diag_(ctx, "LNVL5001", res_uri, "invalid or unsafe res:// URI");
        }
        return lnv_context_fail(ctx, r, "lnv_layout_load_uri: invalid or unsafe res:// URI '%s'", res_uri);
    }

    alloc = lnv_context_allocator(ctx);
    r = lnv_fs_read_all(desc->fs, rel, alloc, LNV_LAYOUT_MAX_FILE_BYTES, &data, &sz);
    if (r != LNV_OK) {
        if (out_diags != NULL) {
            *out_diags = make_single_diag_(ctx,
                                           r == LNV_ERR_LIMIT_EXCEEDED ? "LNVL2004" : "LNVL5003",
                                           res_uri, "failed to read layout URI");
        }
        return lnv_context_fail(ctx, r, "lnv_layout_load_uri: failed to read '%s' (%s)", res_uri, lnv_result_name(r));
    }

    memset(&sub_desc, 0, sizeof(sub_desc)); /* `desc` may be shorter */
    memcpy(&sub_desc, desc, desc->size < sizeof(sub_desc) ? desc->size : sizeof(sub_desc));
    if (sub_desc.source_name == NULL || sub_desc.source_name[0] == '\0') {
        sub_desc.source_name = res_uri;
    }

    if (sz >= 4u && memcmp(data, "LNVL", 4u) == 0) {
        r = lnv_layout_load_binary(ctx, data, sz, &sub_desc, out_doc, out_diags);
    } else {
        r = lnv_layout_load_text(ctx, (const char *)data, sz, &sub_desc, out_doc, out_diags);
    }
    lnv_free(alloc, data, sz + 1u, 1u);
    return r;
}

/* ==== Static Value Conversion (LnvlSemaVal -> LnvValue) ====================================== */

LnvEasing lnv_layout_make_easing_(uint8_t ease_kind, uint8_t step_jump, uint32_t step_count, const float bezier[4])
{
    if (ease_kind == LNVL_EASE_CUBIC_BEZIER) {
        return lnv_easing_cubic_bezier(bezier[0], bezier[1], bezier[2], bezier[3]);
    }
    if (ease_kind == LNVL_EASE_STEPS) {
        return lnv_easing_steps(step_count > 0u ? step_count : 1u, (LnvStepPosition)step_jump);
    }
    if (ease_kind <= LNV_EASE_ACCELERATE) {
        return lnv_easing_preset((LnvEaseKind)ease_kind);
    }
    return lnv_easing_preset(LNV_EASE_LINEAR);
}

static bool lookup_enum_name_(const LnvPropertyInfo *pinfo, const char *name, uint32_t *out_idx)
{
    uint32_t i;
    if (pinfo == NULL || pinfo->value_names == NULL || name == NULL) return false;
    for (i = 0u; i < pinfo->value_name_count; ++i) {
        if (pinfo->value_names[i] != NULL && strcmp(pinfo->value_names[i], name) == 0) {
            *out_idx = i;
            return true;
        }
    }
    return false;
}

static const char *doc_str_(const LnvlSemaDoc *doc, uint32_t idx, size_t *out_len)
{
    if (doc == NULL || idx >= doc->string_count) {
        if (out_len != NULL) *out_len = 0u;
        return "";
    }
    if (out_len != NULL) *out_len = (size_t)doc->string_lens[idx];
    return doc->strings[idx] != NULL ? doc->strings[idx] : "";
}

LnvResult lnv_layout_sema_val_to_ui_ex_(const LnvlSemaDoc *doc,
                                        const LnvlSemaVal *sv,
                                        LnvValueType expected_type,
                                        const LnvPropertyInfo *prop_info,
                                        LnvUi *ui,
                                        LnvNode cmd_scope,
                                        const LnvTheme *eff_theme,
                                        const LnvLayoutResolveHooks *hooks,
                                        const LnvValue *param_vals,
                                        const LnvlSemaDoc *param_raw_doc,
                                        const uint32_t *param_raw_val_idxs,
                                        uint32_t param_count,
                                        LnvGradientStop *stop_scratch,
                                        uint32_t stop_cap,
                                        LnvGridTrack *track_scratch,
                                        uint32_t track_cap,
                                        LnvStrBuf *str_scratch,
                                        LnvValue *out_val)
{
    LnvValue v;
    if (doc == NULL || sv == NULL || out_val == NULL) return LNV_ERR_INVALID_ARGUMENT;
    memset(&v, 0, sizeof(v));

    switch (sv->kind) {
    case LNVL_VALP_NONE:
        v.type = LNV_VALUE_NONE;
        break;
    case LNVL_VALP_BOOL:
        v.type = LNV_VALUE_BOOL;
        v.u.b = sv->u.b;
        break;
    case LNVL_VALP_INT32:
        if (expected_type == LNV_VALUE_FLOAT) {
            v.type = LNV_VALUE_FLOAT;
            v.u.f = (float)sv->u.i32;
        } else if (expected_type == LNV_VALUE_LENGTH) {
            v.type = LNV_VALUE_LENGTH;
            v.u.length = lnv_length_dp((float)sv->u.i32);
        } else {
            v.type = LNV_VALUE_INT32;
            v.u.i = sv->u.i32;
        }
        break;
    case LNVL_VALP_FLOAT:
        if (expected_type == LNV_VALUE_INT32) {
            int32_t iv = 0;
            LnvResult cr = lnv_layout_f32_to_i32_checked_(sv->u.f32, &iv);
            if (cr != LNV_OK) return cr;
            v.type = LNV_VALUE_INT32;
            v.u.i = iv;
        } else if (expected_type == LNV_VALUE_LENGTH) {
            v.type = LNV_VALUE_LENGTH;
            v.u.length = lnv_length_dp(sv->u.f32);
        } else {
            v.type = LNV_VALUE_FLOAT;
            v.u.f = sv->u.f32;
        }
        break;
    case LNVL_VALP_LENGTH:
        v.type = LNV_VALUE_LENGTH;
        v.u.length = lnv_length(sv->u.length.value, (LnvLengthUnit)sv->u.length.unit);
        break;
    case LNVL_VALP_COLOR:
        if (expected_type == LNV_VALUE_BRUSH) {
            v.type = LNV_VALUE_BRUSH;
            v.u.brush = lnv_paint_solid(lnv_color8(sv->u.rgba[0], sv->u.rgba[1], sv->u.rgba[2], sv->u.rgba[3]));
        } else {
            v.type = LNV_VALUE_COLOR;
            v.u.color = lnv_color8(sv->u.rgba[0], sv->u.rgba[1], sv->u.rgba[2], sv->u.rgba[3]);
        }
        break;
    case LNVL_VALP_COLOR_WIDE:
        v.type = LNV_VALUE_COLOR_WIDE;
        v.u.wide.color.r = sv->u.wide.lin[0];
        v.u.wide.color.g = sv->u.wide.lin[1];
        v.u.wide.color.b = sv->u.wide.lin[2];
        v.u.wide.color.a = sv->u.wide.lin[3];
        v.u.wide.nearest = lnv_color8(sv->u.wide.rgba[0], sv->u.wide.rgba[1], sv->u.wide.rgba[2], sv->u.wide.rgba[3]);
        break;
    case LNVL_VALP_STRING:
        v.type = LNV_VALUE_STRING;
        v.u.str.ptr = doc_str_(doc, sv->u.str_idx, &v.u.str.len);
        break;
    case LNVL_VALP_ENUM: {
        const char *ename = doc_str_(doc, sv->u.str_idx, NULL);
        uint32_t idx = 0u;
        if (prop_info == NULL || !lookup_enum_name_(prop_info, ename, &idx)) {
            return LNV_ERR_NOT_FOUND;
        }
        v.type = LNV_VALUE_ENUM;
        v.u.bits = idx;
        break;
    }
    case LNVL_VALP_FLAGS: {
        uint32_t bits = 0u;
        uint32_t i;
        if (sv->u.list.start + sv->u.list.count > doc->u32_count) return LNV_ERR_INVALID_DATA;
        if (prop_info == NULL && sv->u.list.count > 0u) return LNV_ERR_NOT_FOUND;
        for (i = 0u; i < sv->u.list.count; ++i) {
            const char *fname = doc_str_(doc, doc->u32_pool[sv->u.list.start + i], NULL);
            uint32_t idx = 0u;
            if (!lookup_enum_name_(prop_info, fname, &idx) || idx >= 32u) return LNV_ERR_NOT_FOUND;
            bits |= (1u << idx);
        }
        v.type = LNV_VALUE_FLAGS;
        v.u.bits = bits;
        break;
    }
    case LNVL_VALP_THICKNESS:
        v.type = LNV_VALUE_THICKNESS;
        v.u.thickness = lnv_thickness(sv->u.quad[0], sv->u.quad[1], sv->u.quad[2], sv->u.quad[3]);
        break;
    case LNVL_VALP_CORNER_RADII:
        v.type = LNV_VALUE_CORNER_RADII;
        v.u.radii.top_left = sv->u.quad[0];
        v.u.radii.top_right = sv->u.quad[1];
        v.u.radii.bottom_right = sv->u.quad[2];
        v.u.radii.bottom_left = sv->u.quad[3];
        break;
    case LNVL_VALP_SIZE:
        v.type = LNV_VALUE_SIZE;
        v.u.vec2 = lnv_vec2(sv->u.vec2[0], sv->u.vec2[1]);
        break;
    case LNVL_VALP_POINT:
        v.type = LNV_VALUE_POINT;
        v.u.vec2 = lnv_vec2(sv->u.vec2[0], sv->u.vec2[1]);
        break;
    case LNVL_VALP_TRANSFORM:
        v.type = LNV_VALUE_TRANSFORM;
        /* Row-major / column-major affine 3x3 matching LnvMat3 (m[col*3 + row]). */
        v.u.transform = lnv_mat3_identity();
        v.u.transform.m[0] = sv->u.mat6[0];
        v.u.transform.m[1] = sv->u.mat6[1];
        v.u.transform.m[3] = sv->u.mat6[2];
        v.u.transform.m[4] = sv->u.mat6[3];
        v.u.transform.m[6] = sv->u.mat6[4];
        v.u.transform.m[7] = sv->u.mat6[5];
        break;
    case LNVL_VALP_IMAGE: {
        const char *uri = doc_str_(doc, sv->u.str_idx, NULL);
        LnvRender2DImage img;
        img.id = 0u;
        if (hooks != NULL && hooks->resolve_image != NULL) {
            LnvResult rr = hooks->resolve_image(hooks->user, uri, &img);
            if (rr != LNV_OK && rr != LNV_ERR_NOT_FOUND) return rr;
        }
        v.type = LNV_VALUE_IMAGE;
        v.u.image = img;
        break;
    }
    case LNVL_VALP_BRUSH: {
        v.type = LNV_VALUE_BRUSH;
        if (sv->u.brush.brush_type == 0u) {
            v.u.brush = lnv_paint_solid(
                lnv_color8(sv->u.brush.rgba[0], sv->u.brush.rgba[1], sv->u.brush.rgba[2], sv->u.brush.rgba[3]));
            if (sv->u.brush.wide) {   /* as lnv_paint_wide makes it, with the nearest color that the compiler found */
                v.u.brush.kind |= LNV_PAINT_WIDE;
                v.u.brush.p0 = lnv_vec2(sv->u.brush.p0[0], sv->u.brush.p0[1]);
                v.u.brush.p1 = lnv_vec2(sv->u.brush.p1[0], sv->u.brush.p1[1]);
            }
        } else {
            uint32_t sc = sv->u.brush.stop_count;
            uint32_t i;
            const bool wide = sv->u.brush.wide;
            if (sv->u.brush.stop_start + sc > (wide ? doc->wide_stop_count : doc->grad_stop_count)) return LNV_ERR_INVALID_DATA;
            if (!wide) {
                if (sc > stop_cap || stop_scratch == NULL) return LNV_ERR_LIMIT_EXCEEDED;
                for (i = 0u; i < sc; ++i) {
                    const LnvlSemaGradStop *gs = &doc->grad_stops[sv->u.brush.stop_start + i];
                    stop_scratch[i].offset = gs->offset;
                    stop_scratch[i].color = lnv_color8(gs->rgba[0], gs->rgba[1], gs->rgba[2], gs->rgba[3]);
                }
            }
            v.u.brush.kind = (sv->u.brush.brush_type == 1u) ? LNV_PAINT_LINEAR_GRADIENT : LNV_PAINT_RADIAL_GRADIENT;
            v.u.brush.p0 = lnv_vec2(sv->u.brush.p0[0], sv->u.brush.p0[1]);
            v.u.brush.p1 = lnv_vec2(sv->u.brush.p1[0], sv->u.brush.p1[1]);
            v.u.brush.radius = sv->u.brush.p1[0];
            v.u.brush.stops = stop_scratch;
            if (wide) {
                LNV_STATIC_ASSERT(sizeof(LnvlSemaWideStop) == sizeof(LnvWideStop) &&
                                  offsetof(LnvlSemaWideStop, stop.rgba) == offsetof(LnvWideStop, stop.color) &&
                                  offsetof(LnvlSemaWideStop, lin) == offsetof(LnvWideStop, color), "the stops of the document are read in place");
                v.u.brush.kind |= LNV_PAINT_WIDE;
                v.u.brush.stops = (const LnvGradientStop *)(const void *)&doc->wide_stops[sv->u.brush.stop_start];
            }
            v.u.brush.stop_count = sc;
            v.u.brush.spread = (LnvGradientSpread)sv->u.brush.spread;
        }
        break;
    }
    case LNVL_VALP_DURATION:
        v.type = LNV_VALUE_DURATION;
        v.u.duration_ns = sv->u.duration_ns;
        break;
    case LNVL_VALP_EASING:
        v.type = LNV_VALUE_EASING;
        v.u.easing = lnv_layout_make_easing_(sv->u.easing.ease_kind, sv->u.easing.step_jump,
                                             sv->u.easing.step_count, sv->u.easing.bezier);
        break;
    case LNVL_VALP_COMMAND: {
        const char *cname = doc_str_(doc, sv->u.str_idx, NULL);
        LnvCommand cmd;
        cmd.id = 0u;
        if (ui != NULL) {
            (void)lnv_ui_find_command(ui, cname, cmd_scope, &cmd);
        }
        v.type = LNV_VALUE_COMMAND;
        v.u.command = cmd;
        break;
    }
    case LNVL_VALP_TRACKS: {
        uint32_t tc = sv->u.list.count;
        uint32_t i;
        if (sv->u.list.start + tc > doc->track_count) return LNV_ERR_INVALID_DATA;
        if (tc > 0u && (tc > track_cap || track_scratch == NULL)) return LNV_ERR_LIMIT_EXCEEDED;
        for (i = 0u; i < tc; ++i) {
            const LnvlSemaTrack *st = &doc->tracks[sv->u.list.start + i];
            track_scratch[i].size = lnv_length(st->size_val, (LnvLengthUnit)st->size_unit);
            track_scratch[i].min_size = st->min_size;
            track_scratch[i].max_size = (st->max_size < 0.0f) ? INFINITY : st->max_size;
            track_scratch[i].shared_group =
                (st->group_str != 0u && st->group_str < doc->string_count) ? doc->strings[st->group_str] : NULL;
        }
        v.type = LNV_VALUE_TRACKS;
        v.u.tracks.items = tc > 0u ? track_scratch : NULL;
        v.u.tracks.count = tc;
        break;
    }
    case LNVL_VALP_SHADOWS:
    case LNVL_VALP_FILTERS: {
        const uint32_t start = sv->u.list.start, count = sv->u.list.count;
        if (count > 0u && (doc->ui_effects == NULL || start + count > doc->effect_count)) return LNV_ERR_INVALID_DATA;
        /* Borrowed from the document, which outlives every use of its values. */
        if (sv->kind == LNVL_VALP_SHADOWS) v = lnv_value_shadows(count > 0u ? ui_shadows_(doc) + start : NULL, count);
        else v = lnv_value_filters(count > 0u ? ui_filters_(doc) + start : NULL, count);
        break;
    }
    case LNVL_VALP_THEME_TOKEN: {
        const char *tname = doc_str_(doc, sv->u.str_idx, NULL);
        LnvValue tv;
        LnvResult tr;
        if (eff_theme == NULL) return LNV_ERR_NOT_FOUND;
        memset(&tv, 0, sizeof(tv));
        tr = lnv_theme_token(eff_theme, tname, &tv);
        if (tr != LNV_OK) return tr;
        if (expected_type == LNV_VALUE_BRUSH && tv.type == LNV_VALUE_COLOR) {   /* a wide one: the UI does it */
            v.type = LNV_VALUE_BRUSH;
            v.u.brush = lnv_paint_solid(tv.u.color);
        } else {
            v = tv;
        }
        break;
    }
    case LNVL_VALP_TR: {
        size_t klen = 0u;
        const char *key = doc_str_(doc, sv->u.tr.key_str, &klen);
        if (hooks != NULL && hooks->resolve_tr != NULL && str_scratch != NULL) {
            LnvValue arg_vals[16];
            uint32_t ac = sv->u.tr.arg_count;
            uint32_t i;
            LnvResult rr;
            if (ac > 16u) ac = 16u;
            for (i = 0u; i < ac; ++i) {
                const LnvlSemaTrArg *ta = &doc->tr_args[sv->u.tr.arg_start + i];
                memset(&arg_vals[i], 0, sizeof(arg_vals[i]));
                if (!ta->is_bind && ta->index < doc->val_count) {
                    (void)lnv_layout_sema_val_to_ui_(doc, &doc->vals[ta->index], LNV_VALUE_NONE, NULL,
                                                     ui, cmd_scope, eff_theme, hooks, param_vals, param_count,
                                                     stop_scratch, stop_cap, track_scratch, track_cap, NULL,
                                                     &arg_vals[i]);
                }
            }
            lnv_strbuf_clear(str_scratch);
            rr = hooks->resolve_tr(hooks->user, key, arg_vals, ac, str_scratch);
            if (rr == LNV_OK) {
                v.type = LNV_VALUE_STRING;
                v.u.str.ptr = lnv_strbuf_cstr(str_scratch);
                v.u.str.len = str_scratch->len;
                break;
            }
            if (rr != LNV_ERR_NOT_FOUND) return rr;
        }
        v.type = LNV_VALUE_STRING;
        v.u.str.ptr = key;
        v.u.str.len = klen;
        break;
    }
    case LNVL_VALP_PARAM:
        if (param_vals != NULL && sv->u.param_slot < param_count) {
            uint32_t ps = sv->u.param_slot;
            if (param_vals[ps].type == LNV_VALUE_NONE && param_raw_doc != NULL &&
                param_raw_val_idxs != NULL && param_raw_val_idxs[ps] != UINT32_MAX &&
                param_raw_val_idxs[ps] < param_raw_doc->val_count) {
                /* Resolve deferred enum/flags component param against the TARGET property's metadata. */
                return lnv_layout_sema_val_to_ui_ex_(param_raw_doc, &param_raw_doc->vals[param_raw_val_idxs[ps]],
                                                     expected_type, prop_info, ui, cmd_scope, eff_theme, hooks,
                                                     NULL, NULL, NULL, 0u, stop_scratch, stop_cap,
                                                     track_scratch, track_cap, str_scratch, out_val);
            }
            v = param_vals[ps];
            if (expected_type == LNV_VALUE_ENUM && v.type == LNV_VALUE_STRING) {
                uint32_t idx = 0u;
                if (prop_info == NULL || v.u.str.ptr == NULL || !lookup_enum_name_(prop_info, v.u.str.ptr, &idx)) {
                    return LNV_ERR_INVALID_ARGUMENT;
                }
                v.type = LNV_VALUE_ENUM;
                v.u.bits = idx;
            } else if (expected_type == LNV_VALUE_ENUM && v.type == LNV_VALUE_ENUM) {
                if (prop_info != NULL && v.u.bits >= prop_info->value_name_count) {
                    return LNV_ERR_INVALID_ARGUMENT;
                }
            } else if (expected_type == LNV_VALUE_BRUSH && v.type == LNV_VALUE_COLOR) {
                v.type = LNV_VALUE_BRUSH;
                v.u.brush = lnv_paint_solid(v.u.color);
            } else if (expected_type == LNV_VALUE_FLOAT && v.type == LNV_VALUE_INT32) {
                v.type = LNV_VALUE_FLOAT;
                v.u.f = (float)v.u.i;
            } else if (expected_type == LNV_VALUE_LENGTH && (v.type == LNV_VALUE_INT32 || v.type == LNV_VALUE_FLOAT)) {
                float fv = (v.type == LNV_VALUE_INT32) ? (float)v.u.i : v.u.f;
                v.type = LNV_VALUE_LENGTH;
                v.u.length = lnv_length_dp(fv);
            }
        } else {
            v.type = LNV_VALUE_NONE;
        }
        break;
    case LNVL_VALP_NODE:
        /* Legacy .lnvlb containing an inline NodeRef property (KI-2176). */
        if (ui != NULL) {
            return lnv_context_fail(lnv_ui_context(ui), LNV_ERR_INVALID_ARGUMENT,
                                    "NodeRef property '%s' cannot be set inline in a layout document "
                                    "(set it in C, or use LnvMenuModel)",
                                    prop_info != NULL && prop_info->name != NULL ? prop_info->name : "");
        }
        return LNV_ERR_INVALID_ARGUMENT;
    default:
        return LNV_ERR_INVALID_ARGUMENT;
    }

    *out_val = v;
    return LNV_OK;
}

LnvResult lnv_layout_sema_val_to_ui_(const LnvlSemaDoc *doc,
                                     const LnvlSemaVal *sv,
                                     LnvValueType expected_type,
                                     const LnvPropertyInfo *prop_info,
                                     LnvUi *ui,
                                     LnvNode cmd_scope,
                                     const LnvTheme *eff_theme,
                                     const LnvLayoutResolveHooks *hooks,
                                     const LnvValue *param_vals,
                                     uint32_t param_count,
                                     LnvGradientStop *stop_scratch,
                                     uint32_t stop_cap,
                                     LnvGridTrack *track_scratch,
                                     uint32_t track_cap,
                                     LnvStrBuf *str_scratch,
                                     LnvValue *out_val)
{
    return lnv_layout_sema_val_to_ui_ex_(doc, sv, expected_type, prop_info, ui, cmd_scope, eff_theme, hooks,
                                         param_vals, NULL, NULL, param_count, stop_scratch, stop_cap,
                                         track_scratch, track_cap, str_scratch, out_val);
}

/* ==== Theme / StyleSheet Builder (RFC-0015 §6.2) ============================================= */

static LnvNode doc_null_node_(void)
{
    LnvNode n;
    n.id = 0u;
    return n;
}

LnvResult lnv_layout_f32_to_i32_checked_(float f, int32_t *out)
{
    if (out == NULL || !isfinite(f)) return LNV_ERR_INVALID_ARGUMENT;
    /* (float)INT32_MIN == -2147483648.0f (exact); 2^31 == 2147483648.0f (exact). */
    if (f < -2147483648.0f || f >= 2147483648.0f) return LNV_ERR_OVERFLOW;
    *out = (int32_t)f;
    return LNV_OK;
}

/* Which value of the property `ename` is; `type`: Enum or Flags. */
static bool style_value_name_(const LnvlSemaDoc *doc, const LnvUi *ui, const char *prop_name, LnvValueType type, const char *ename,
                              uint32_t *out_idx)
{
    const LnvlSchemaProp *p;
    uint32_t j;
    if (prop_name == NULL || ename == NULL) return false;
    if (ui != NULL) {
        LnvPropertyInfo info;
        LnvPropId id = 0u;
        return lnv_ui_find_property(ui, prop_name, &id) == LNV_OK && lnv_ui_property_info(ui, id, &info) == LNV_OK && info.type == type &&
               lookup_enum_name_(&info, ename, out_idx);
    }
    p = lnvl_schema_find_prop_any(doc->schema != NULL ? doc->schema : lnvl_builtin_schema(), prop_name, strlen(prop_name));
    if (p == NULL || p->enum_names == NULL) return false;
    for (j = 0u; j < p->enum_count; ++j) {
        if (strcmp(p->enum_names[j], ename) == 0) {
            *out_idx = j;
            return true;
        }
    }
    return false;
}

/* Unwrap a deferred raw component param (Enum/Flags/theme token) when used in an inline style setter. */
static const LnvlSemaVal *style_unwrap_param_(const LnvlSemaDoc *doc, const LnvlSemaVal *sv,
                                              const LnvValue *param_vals, const LnvlSemaDoc *param_raw_doc,
                                              const uint32_t *param_raw_val_idxs, uint32_t param_count,
                                              const LnvlSemaDoc **out_doc)
{
    *out_doc = doc;
    if (sv->kind == LNVL_VALP_PARAM && param_vals != NULL && sv->u.param_slot < param_count) {
        uint32_t ps = sv->u.param_slot;
        if (param_vals[ps].type == LNV_VALUE_NONE && param_raw_doc != NULL && param_raw_val_idxs != NULL &&
            param_raw_val_idxs[ps] != UINT32_MAX && param_raw_val_idxs[ps] < param_raw_doc->val_count) {
            *out_doc = param_raw_doc;
            return &param_raw_doc->vals[param_raw_val_idxs[ps]];
        }
    }
    return sv;
}

static bool style_val_is_finite_(const LnvValue *v)
{
    uint32_t i;
    switch (v->type) {
    case LNV_VALUE_FLOAT: return isfinite(v->u.f);
    case LNV_VALUE_LENGTH: return isfinite(v->u.length.value);
    case LNV_VALUE_THICKNESS:
        return isfinite(v->u.thickness.left) && isfinite(v->u.thickness.top) &&
               isfinite(v->u.thickness.right) && isfinite(v->u.thickness.bottom);
    case LNV_VALUE_CORNER_RADII:
        return isfinite(v->u.radii.top_left) && isfinite(v->u.radii.top_right) &&
               isfinite(v->u.radii.bottom_right) && isfinite(v->u.radii.bottom_left);
    case LNV_VALUE_SIZE:
    case LNV_VALUE_POINT:
        return isfinite(v->u.vec2.x) && isfinite(v->u.vec2.y);
    case LNV_VALUE_TRANSFORM:
        for (i = 0u; i < 9u; ++i) if (!isfinite(v->u.transform.m[i])) return false;
        return true;
    default: return true;
    }
}

LnvResult lnv_layout_build_theme_from_block_(LnvContext *ctx,
                                             const LnvAllocator *alloc,
                                             const LnvlSemaDoc *doc,
                                             const LnvUi *ui,
                                             const LnvlSemaStyleBlock *blk,
                                             LnvTheme *base_override,
                                             const LnvValue *param_vals,
                                             const LnvlSemaDoc *param_raw_doc,
                                             const uint32_t *param_raw_val_idxs,
                                             uint32_t param_count,
                                             LnvTheme **out_theme)
{
    LnvTheme *tmp_base = NULL;
    LnvTheme *eff_base = base_override;
    LnvThemeToken *tokens = NULL;
    LnvStyleRule *rules = NULL;
    LnvStyleSetter *setters = NULL;
    LnvGradientStop *stops_pool = NULL;
    LnvGridTrack *tracks_pool = NULL;
    uint32_t total_setters = 0u;
    uint32_t total_stops = 0u;
    uint32_t total_tracks = 0u;
    uint32_t total_effects = 0u;   /* the theme copies them: many setters may name one long list */
    uint32_t stop_cursor = 0u;
    uint32_t track_cursor = 0u;
    uint32_t setter_cursor = 0u;
    uint32_t i, j;
    LnvThemeDesc td;
    LnvResult r = LNV_OK;

    if (out_theme != NULL) *out_theme = NULL;
    if (ctx == NULL || doc == NULL || blk == NULL || out_theme == NULL) return LNV_ERR_INVALID_ARGUMENT;

    if (eff_base == NULL && blk->base_str != 0u && blk->base_str < doc->string_count) {
        const char *bname = doc->strings[blk->base_str];
        if (strcmp(bname, "light") == 0) {
            r = lnv_theme_create_builtin(ctx, LNV_BUILTIN_THEME_LIGHT, NULL, &tmp_base);
        } else if (strcmp(bname, "dark") == 0) {
            r = lnv_theme_create_builtin(ctx, LNV_BUILTIN_THEME_DARK, NULL, &tmp_base);
        } else if (strcmp(bname, "high_contrast") == 0 || strcmp(bname, "highContrast") == 0) {
            r = lnv_theme_create_builtin(ctx, LNV_BUILTIN_THEME_HIGH_CONTRAST, NULL, &tmp_base);
        }
        if (r != LNV_OK) return r;
        eff_base = tmp_base;
    }

    /* Hard ceilings + overflow-checked pool sizes prevent 32-bit size_t wrap and DoS amplification (KI-120). */
    enum {
        LNVL_THEME_MAX_TOKENS_  = 65536u,
        LNVL_THEME_MAX_RULES_   = 65536u,
        LNVL_THEME_MAX_SETTERS_ = 262144u,
        LNVL_THEME_MAX_STOPS_   = 262144u,
        LNVL_THEME_MAX_TRACKS_  = 262144u
    };
    if (blk->token_count > LNVL_THEME_MAX_TOKENS_ || blk->rule_count > LNVL_THEME_MAX_RULES_) {
        r = LNV_ERR_LIMIT_EXCEEDED;
        goto cleanup;
    }

    for (i = 0u; i < blk->token_count; ++i) {
        const LnvlSemaThemeToken *tk = &doc->theme_tokens[blk->token_start + i];
        if (tk->val_idx < doc->val_count) {
            const LnvlSemaVal *sv = &doc->vals[tk->val_idx];
            if (sv->kind == LNVL_VALP_BRUSH && sv->u.brush.brush_type != 0u) {
                if (sv->u.brush.stop_count > LNVL_THEME_MAX_STOPS_ - total_stops) { r = LNV_ERR_LIMIT_EXCEEDED; goto cleanup; }
                total_stops += sv->u.brush.stop_count;
            }
            if (sv->kind == LNVL_VALP_TRACKS) {
                if (sv->u.list.count > LNVL_THEME_MAX_TRACKS_ - total_tracks) { r = LNV_ERR_LIMIT_EXCEEDED; goto cleanup; }
                total_tracks += sv->u.list.count;
            }
            if (sv->kind == LNVL_VALP_SHADOWS || sv->kind == LNVL_VALP_FILTERS) {
                if (sv->u.list.count > LNVL_SEMA_MAX_EFFECTS - total_effects) { r = LNV_ERR_LIMIT_EXCEEDED; goto cleanup; }
                total_effects += sv->u.list.count;
            }
        }
    }
    for (i = 0u; i < blk->rule_count; ++i) {
        const LnvlSemaStyleRule *sr = &doc->style_rules[blk->rule_start + i];
        if (sr->setter_count > LNVL_THEME_MAX_SETTERS_ - total_setters) { r = LNV_ERR_LIMIT_EXCEEDED; goto cleanup; }
        total_setters += sr->setter_count;
        for (j = 0u; j < sr->setter_count; ++j) {
            const LnvlSemaStyleSetter *ss = &doc->style_setters[sr->setter_start + j];
            if (ss->val_idx < doc->val_count) {
                const LnvlSemaDoc *vdoc = doc;
                const LnvlSemaVal *sv = style_unwrap_param_(doc, &doc->vals[ss->val_idx], param_vals,
                                                            param_raw_doc, param_raw_val_idxs, param_count, &vdoc);
                (void)vdoc;
                if (sv->kind == LNVL_VALP_BRUSH && sv->u.brush.brush_type != 0u) {
                    if (sv->u.brush.stop_count > LNVL_THEME_MAX_STOPS_ - total_stops) { r = LNV_ERR_LIMIT_EXCEEDED; goto cleanup; }
                    total_stops += sv->u.brush.stop_count;
                }
                if (sv->kind == LNVL_VALP_TRACKS) {
                    if (sv->u.list.count > LNVL_THEME_MAX_TRACKS_ - total_tracks) { r = LNV_ERR_LIMIT_EXCEEDED; goto cleanup; }
                    total_tracks += sv->u.list.count;
                }
                if (sv->kind == LNVL_VALP_SHADOWS || sv->kind == LNVL_VALP_FILTERS) {
                    if (sv->u.list.count > LNVL_SEMA_MAX_EFFECTS - total_effects) { r = LNV_ERR_LIMIT_EXCEEDED; goto cleanup; }
                    total_effects += sv->u.list.count;
                }
            }
        }
    }

    if (blk->token_count > 0u) {
        size_t bytes = 0u;
        if (lnv_mul_overflow_size((size_t)blk->token_count, sizeof(*tokens), &bytes)) { r = LNV_ERR_LIMIT_EXCEEDED; goto cleanup; }
        tokens = (LnvThemeToken *)lnv_alloc(alloc, bytes, LNV_ALIGNOF(LnvThemeToken));
        if (tokens == NULL) { r = LNV_ERR_OUT_OF_MEMORY; goto cleanup; }
        memset(tokens, 0, bytes);
    }
    if (blk->rule_count > 0u) {
        size_t bytes = 0u;
        if (lnv_mul_overflow_size((size_t)blk->rule_count, sizeof(*rules), &bytes)) { r = LNV_ERR_LIMIT_EXCEEDED; goto cleanup; }
        rules = (LnvStyleRule *)lnv_alloc(alloc, bytes, LNV_ALIGNOF(LnvStyleRule));
        if (rules == NULL) { r = LNV_ERR_OUT_OF_MEMORY; goto cleanup; }
        memset(rules, 0, bytes);
    }
    if (total_setters > 0u) {
        size_t bytes = 0u;
        if (lnv_mul_overflow_size((size_t)total_setters, sizeof(*setters), &bytes)) { r = LNV_ERR_LIMIT_EXCEEDED; goto cleanup; }
        setters = (LnvStyleSetter *)lnv_alloc(alloc, bytes, LNV_ALIGNOF(LnvStyleSetter));
        if (setters == NULL) { r = LNV_ERR_OUT_OF_MEMORY; goto cleanup; }
        memset(setters, 0, bytes);
    }
    if (total_stops > 0u) {
        size_t bytes = 0u;
        if (lnv_mul_overflow_size((size_t)total_stops, sizeof(*stops_pool), &bytes)) { r = LNV_ERR_LIMIT_EXCEEDED; goto cleanup; }
        stops_pool = (LnvGradientStop *)lnv_alloc(alloc, bytes, LNV_ALIGNOF(LnvGradientStop));
        if (stops_pool == NULL) { r = LNV_ERR_OUT_OF_MEMORY; goto cleanup; }
    }
    if (total_tracks > 0u) {
        size_t bytes = 0u;
        if (lnv_mul_overflow_size((size_t)total_tracks, sizeof(*tracks_pool), &bytes)) { r = LNV_ERR_LIMIT_EXCEEDED; goto cleanup; }
        tracks_pool = (LnvGridTrack *)lnv_alloc(alloc, bytes, LNV_ALIGNOF(LnvGridTrack));
        if (tracks_pool == NULL) { r = LNV_ERR_OUT_OF_MEMORY; goto cleanup; }
    }

    for (i = 0u; i < blk->token_count; ++i) {
        const LnvlSemaThemeToken *tk = &doc->theme_tokens[blk->token_start + i];
        const LnvlSemaVal *sv = &doc->vals[tk->val_idx];
        tokens[i].name = doc_str_(doc, tk->name_str, NULL);
        if (sv->kind == LNVL_VALP_ENUM) {
            uint32_t eidx = 0u;
            if (!style_value_name_(doc, ui, tokens[i].name, LNV_VALUE_ENUM, doc_str_(doc, sv->u.str_idx, NULL), &eidx)) {
                r = LNV_ERR_NOT_FOUND;
                goto cleanup;
            }
            tokens[i].value.type = LNV_VALUE_ENUM;
            tokens[i].value.u.bits = eidx;
        } else if (sv->kind == LNVL_VALP_FLAGS) {
            uint32_t bits = 0u;
            uint32_t fi;
            if (sv->u.list.start + sv->u.list.count > doc->u32_count) { r = LNV_ERR_INVALID_DATA; goto cleanup; }
            for (fi = 0u; fi < sv->u.list.count; ++fi) {
                uint32_t eidx = 0u;
                if (!style_value_name_(doc, ui, tokens[i].name, LNV_VALUE_FLAGS,
                                       doc_str_(doc, doc->u32_pool[sv->u.list.start + fi], NULL), &eidx) || eidx >= 32u) {
                    r = LNV_ERR_NOT_FOUND;
                    goto cleanup;
                }
                bits |= (1u << eidx);
            }
            tokens[i].value.type = LNV_VALUE_FLAGS;
            tokens[i].value.u.bits = bits;
        } else {
            bool resolved_local = false;
            if (sv->kind == LNVL_VALP_THEME_TOKEN) {
                const char *ref_name = doc_str_(doc, sv->u.str_idx, NULL);
                uint32_t k;
                /* Earlier tokens in the same Theme override the base theme (KI-1320). */
                for (k = i; k > 0u; --k) {
                    if (strcmp(tokens[k - 1u].name, ref_name) == 0) {
                        const LnvValue *tv = &tokens[k - 1u].value;
                        if ((LnvValueType)tk->vtype == LNV_VALUE_BRUSH && tv->type == LNV_VALUE_COLOR) {
                            tokens[i].value.type = LNV_VALUE_BRUSH;
                            tokens[i].value.u.brush = lnv_paint_solid(tv->u.color);
                        } else {
                            tokens[i].value = *tv;
                        }
                        resolved_local = true;
                        break;
                    }
                }
            }
            if (!resolved_local) {
                r = lnv_layout_sema_val_to_ui_(doc, sv, (LnvValueType)tk->vtype, NULL, NULL, doc_null_node_(),
                                               eff_base, NULL, NULL, 0u,
                                               stops_pool != NULL ? stops_pool + stop_cursor : NULL,
                                               total_stops - stop_cursor,
                                               tracks_pool != NULL ? tracks_pool + track_cursor : NULL,
                                               total_tracks - track_cursor,
                                               NULL, &tokens[i].value);
                if (r == LNV_ERR_INVALID_ARGUMENT && sv->kind == LNVL_VALP_NODE) {
                    (void)lnv_context_fail(ctx, r,
                                           "NodeRef value cannot be set inline in a layout document "
                                           "(set it in C, or use LnvMenuModel)");
                }
                if (r != LNV_OK) goto cleanup;
                if (sv->kind == LNVL_VALP_BRUSH && sv->u.brush.brush_type != 0u) stop_cursor += sv->u.brush.stop_count;
                if (sv->kind == LNVL_VALP_TRACKS) track_cursor += sv->u.list.count;
            }
        }
    }

    for (i = 0u; i < blk->rule_count; ++i) {
        const LnvlSemaStyleRule *sr = &doc->style_rules[blk->rule_start + i];
        LnvStyleRule *dr = &rules[i];
        dr->widget = (sr->widget_str != 0u && sr->widget_str < doc->string_count) ? doc->strings[sr->widget_str] : NULL;
        dr->style_class = (sr->class_str != 0u && sr->class_str < doc->string_count) ? doc->strings[sr->class_str] : NULL;
        dr->states = (LnvStates)sr->state_mask;
        uint32_t kept = 0u;
        dr->setters = (sr->setter_count > 0u) ? (setters + setter_cursor) : NULL;

        for (j = 0u; j < sr->setter_count; ++j) {
            const LnvlSemaStyleSetter *ss = &doc->style_setters[sr->setter_start + j];
            const LnvlSemaSym *psym = &doc->syms[ss->sym_prop];
            const char *pname = doc_str_(doc, psym->name_str, NULL);
            const LnvlSemaDoc *vdoc = doc;
            const LnvlSemaVal *sv = style_unwrap_param_(doc, &doc->vals[ss->val_idx], param_vals,
                                                        param_raw_doc, param_raw_val_idxs, param_count, &vdoc);
            LnvStyleSetter *ds = &setters[setter_cursor];
            uint32_t ti;

            memset(ds, 0, sizeof(*ds));
            ds->property = pname;
            if (sv->kind == LNVL_VALP_THEME_TOKEN) {
                ds->token = doc_str_(vdoc, sv->u.str_idx, NULL);
                ds->value.type = LNV_VALUE_NONE;
            } else if (sv->kind == LNVL_VALP_ENUM) {
                uint32_t eidx = 0u;
                const char *ename = doc_str_(vdoc, sv->u.str_idx, NULL);
                if (!style_value_name_(vdoc, ui, pname, LNV_VALUE_ENUM, ename, &eidx)) {
                    lnv_log_write(lnv_context_log_sink(ctx), LNV_LOG_WARN, "layout", NULL, 0,
                                  "unknown enum value '%s' for style property '%s'; skipped (RFC-0015 §4.3)",
                                  ename, pname);
                    continue;
                }
                ds->value.type = LNV_VALUE_ENUM;
                ds->value.u.bits = eidx;
            } else if (sv->kind == LNVL_VALP_FLAGS) {
                uint32_t bits = 0u;
                uint32_t fi;
                bool ok_flags = true;
                if (sv->u.list.start + sv->u.list.count > vdoc->u32_count) { r = LNV_ERR_INVALID_DATA; goto cleanup; }
                for (fi = 0u; fi < sv->u.list.count; ++fi) {
                    uint32_t eidx = 0u;
                    const char *fname = doc_str_(vdoc, vdoc->u32_pool[sv->u.list.start + fi], NULL);
                    if (!style_value_name_(vdoc, ui, pname, LNV_VALUE_FLAGS, fname, &eidx) || eidx >= 32u) {
                        lnv_log_write(lnv_context_log_sink(ctx), LNV_LOG_WARN, "layout", NULL, 0,
                                      "unknown flag value '%s' for style property '%s'; skipped (RFC-0015 §4.3)",
                                      fname, pname);
                        ok_flags = false;
                        break;
                    }
                    bits |= (1u << eidx);
                }
                if (!ok_flags) continue;
                ds->value.type = LNV_VALUE_FLAGS;
                ds->value.u.bits = bits;
            } else if (sv->kind == LNVL_VALP_PARAM && (LnvValueType)psym->vtype == LNV_VALUE_ENUM &&
                       param_vals != NULL && sv->u.param_slot < param_count &&
                       param_vals[sv->u.param_slot].type == LNV_VALUE_STRING) {
                uint32_t eidx = 0u;
                const char *ename = param_vals[sv->u.param_slot].u.str.ptr;
                if (!style_value_name_(vdoc, ui, pname, LNV_VALUE_ENUM, ename, &eidx)) continue;
                ds->value.type = LNV_VALUE_ENUM;
                ds->value.u.bits = eidx;
            } else {
                r = lnv_layout_sema_val_to_ui_ex_(vdoc, sv, (LnvValueType)psym->vtype, NULL, NULL, doc_null_node_(),
                                                  eff_base, NULL,
                                                  param_vals, param_raw_doc, param_raw_val_idxs, param_count,
                                                  stops_pool != NULL ? stops_pool + stop_cursor : NULL,
                                                  total_stops - stop_cursor,
                                                  tracks_pool != NULL ? tracks_pool + track_cursor : NULL,
                                                  total_tracks - track_cursor,
                                                  NULL, &ds->value);
                if (r == LNV_ERR_NOT_FOUND || r == LNV_ERR_OVERFLOW || r == LNV_ERR_INVALID_ARGUMENT ||
                    (r == LNV_OK && !style_val_is_finite_(&ds->value))) {
                    lnv_log_write(lnv_context_log_sink(ctx), LNV_LOG_WARN, "layout", NULL, 0,
                                  "invalid style value for property '%s' (%d); skipped (RFC-0015 §4.3)",
                                  pname, (int)r);
                    r = LNV_OK;
                    continue;
                }
                if (r != LNV_OK) goto cleanup;
                if (ds->value.type == LNV_VALUE_NONE) continue;
                if (sv->kind == LNVL_VALP_BRUSH && sv->u.brush.brush_type != 0u) stop_cursor += sv->u.brush.stop_count;
                if (sv->kind == LNVL_VALP_TRACKS) track_cursor += sv->u.list.count;
            }

            /* Apply matching transition (property-specific overrides rule-wide UINT32_MAX). */
            for (ti = 0u; ti < sr->trans_count; ++ti) {
                const LnvlSemaTransition *tr = &doc->style_transitions[sr->trans_start + ti];
                if (tr->sym_prop == UINT32_MAX || tr->sym_prop == ss->sym_prop) {
                    ds->transition_ns = tr->duration_ns;
                    ds->transition_easing = lnv_layout_make_easing_(tr->ease_kind, tr->step_jump,
                                                                    tr->step_count, tr->bezier);
                    if (tr->sym_prop == ss->sym_prop) break;
                }
            }
            setter_cursor++;
            kept++;
        }
        dr->setter_count = kept;
        if (kept == 0u) dr->setters = NULL;
    }

    td = lnv_theme_desc_default();
    td.base = eff_base;
    td.tokens = tokens;
    td.token_count = blk->token_count;
    td.rules = rules;
    td.rule_count = blk->rule_count;
    r = lnv_theme_create(ctx, &td, out_theme);

cleanup:
    if (tracks_pool != NULL) lnv_free(alloc, tracks_pool, (size_t)total_tracks * sizeof(*tracks_pool), LNV_ALIGNOF(LnvGridTrack));
    if (stops_pool != NULL) lnv_free(alloc, stops_pool, (size_t)total_stops * sizeof(*stops_pool), LNV_ALIGNOF(LnvGradientStop));
    if (setters != NULL) lnv_free(alloc, setters, (size_t)total_setters * sizeof(*setters), LNV_ALIGNOF(LnvStyleSetter));
    if (rules != NULL) lnv_free(alloc, rules, (size_t)blk->rule_count * sizeof(*rules), LNV_ALIGNOF(LnvStyleRule));
    if (tokens != NULL) lnv_free(alloc, tokens, (size_t)blk->token_count * sizeof(*tokens), LNV_ALIGNOF(LnvThemeToken));
    if (tmp_base != NULL) lnv_theme_release(tmp_base);
    return r;
}

static bool val_has_names_(const LnvlSemaVal *v)
{
    return v->kind == LNVL_VALP_ENUM || (v->kind == LNVL_VALP_FLAGS && v->u.list.count > 0u);
}

/* Not in its tokens: the checker gives none the type Enum or Flags. */
static bool style_has_value_names_(const LnvlSemaDoc *doc, const LnvlSemaStyleBlock *blk)
{
    uint32_t i, k;
    for (i = 0u; i < blk->rule_count; ++i) {
        const LnvlSemaStyleRule *rule = &doc->style_rules[blk->rule_start + i];
        for (k = 0u; k < rule->setter_count; ++k) {
            if (val_has_names_(&doc->vals[doc->style_setters[rule->setter_start + k].val_idx])) return true;
        }
    }
    return false;
}

/* The values of Enum and Flags are names in the file. If it was compiled with a table that is not here, "vertical" can be the
 * second value of one property and the first of another, and nobody would know why. */
static void doc_tell_no_schema_(LnvLayoutDoc *doc, const LnvlSemaStyleBlock *blk)
{
    if (doc->sema->schema != NULL || doc->sema->metadata_hash == lnvl_builtin_schema()->metadata_hash ||
        !style_has_value_names_(doc->sema, blk) || lnv_atomic_exchange_u32(&doc->told_no_schema, 1u, LNV_ORDER_RELAXED) != 0u) {
        return;
    }
    lnv_log_write(lnv_context_log_sink(doc->ctx), LNV_LOG_WARN, "layout", NULL, 0,
                  "lnv_layout_doc_create_theme: '%s' was compiled with other widgets than those built in here: if a rule sets an Enum or Flags "
                  "property of a widget of the application, pass LnvLayoutLoadDesc.schema, or it can get another value",
                  doc->source_name != NULL ? doc->source_name : "<memory>");
}

LnvResult lnv_layout_doc_create_theme(LnvLayoutDoc *doc, LnvTheme *base_override, LnvTheme **out_theme)
{
    if (out_theme != NULL) *out_theme = NULL;
    if (doc == NULL || doc->sema == NULL || out_theme == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (doc->sema->doc_kind != LNVL_DOC_THEME && doc->sema->doc_kind != LNVL_DOC_STYLE_SHEET) {
        return LNV_ERR_PRECONDITION;
    }
    if (doc->sema->style_count == 0u) return LNV_ERR_PRECONDITION;
    doc_tell_no_schema_(doc, &doc->sema->styles[0]);
    return lnv_layout_build_theme_from_block_(doc->ctx, doc->alloc, doc->sema, NULL, &doc->sema->styles[0],
                                              base_override, NULL, NULL, NULL, 0u, out_theme);
}
