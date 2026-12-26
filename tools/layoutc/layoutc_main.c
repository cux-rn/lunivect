/*
 * layoutc - Lunivect Layout v1 CLI tool (check / build / fmt / --version; T3-LAY-02, RFC-0015 §7).
 * SPDX-License-Identifier: MIT
 *
 * Links ONLY Lunivect::LayoutSyntax (Lunivect::Core). Runs in headless / zero-graphics environments.
 */
#include "lnvl_binary.h"
#include "lnvl_sema.h"
#include "lnvl_syntax.h"
#include "lnvl_widgets_json.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LAYOUC_VERSION "0.1.0"

/* ==== File I/O Helpers ======================================================================= */

static bool read_file_all_(const LnvAllocator *al, const char *path, char **out_buf, size_t *out_len)
{
    FILE *f;
    long sz;
    char *buf;
    size_t got;
    *out_buf = NULL;
    *out_len = 0u;
    f = fopen(path, "rb");
    if (f == NULL) return false;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return false; }
    sz = ftell(f);
    if (sz < 0 || (size_t)sz > LNVL_SEMA_MAX_FILE_BYTES) { fclose(f); return false; }
    if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); return false; }
    buf = (char *)lnv_alloc(al, (size_t)sz + 1u, 1u);
    if (buf == NULL) { fclose(f); return false; }
    got = sz > 0 ? fread(buf, 1u, (size_t)sz, f) : 0u;
    fclose(f);
    if (got != (size_t)sz) { lnv_free(al, buf, (size_t)sz + 1u, 1u); return false; }
    buf[got] = '\0';
    *out_buf = buf;
    *out_len = got;
    return true;
}

static bool write_file_all_(const char *path, const void *data, size_t len)
{
    FILE *f = fopen(path, "wb");
    size_t put;
    if (f == NULL) return false;
    put = len > 0u ? fwrite(data, 1u, len, f) : 0u;
    if (fclose(f) != 0) return false;
    return put == len;
}

/* ==== Resource Root Resolver (`--res-root DIR`) ============================================== */

typedef struct DirResCtx_ {
    const char *root_dir;
} DirResCtx_;

static bool dir_join_path_(const char *root, const char *rel, char *out, size_t cap)
{
    size_t rl = strlen(root);
    bool has_sep = (rl > 0u && (root[rl - 1u] == '/' || root[rl - 1u] == '\\'));
    int n = snprintf(out, cap, has_sep ? "%s%s" : "%s/%s", root, rel);
    return n > 0 && (size_t)n < cap;
}

static bool dir_res_exists_(void *user, const char *rel_path)
{
    DirResCtx_ *ctx = (DirResCtx_ *)user;
    char full[1024];
    FILE *f;
    if (!dir_join_path_(ctx->root_dir, rel_path, full, sizeof(full))) return false;
    f = fopen(full, "rb");
    if (f == NULL) return false;
    fclose(f);
    return true;
}

static LnvResult dir_res_read_all_(void *user, const char *rel_path, const LnvAllocator *alloc,
                                   char **out_utf8, size_t *out_len)
{
    DirResCtx_ *ctx = (DirResCtx_ *)user;
    char full[1024];
    if (!dir_join_path_(ctx->root_dir, rel_path, full, sizeof(full))) return LNV_ERR_INVALID_ARGUMENT;
    return read_file_all_(alloc, full, out_utf8, out_len) ? LNV_OK : LNV_ERR_NOT_FOUND;
}

/* ==== Minimal Strict JSON Parser (CLI-only for `--handlers` & `--model-schema`) ============== */

typedef struct JsonCursor_ {
    const char *s;
    size_t      len;
    size_t      pos;
} JsonCursor_;

static void jc_ws_(JsonCursor_ *J)
{
    while (J->pos < J->len) {
        char c = J->s[J->pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') J->pos++;
        else break;
    }
}

static bool jc_str_(JsonCursor_ *J, const LnvAllocator *al, char **out_s, size_t *out_len)
{
    char *buf;
    size_t cap = 64u, w = 0u;
    jc_ws_(J);
    if (J->pos >= J->len || J->s[J->pos] != '"') return false;
    J->pos++;
    buf = (char *)lnv_alloc(al, cap, 1u);
    if (buf == NULL) return false;
    while (J->pos < J->len && J->s[J->pos] != '"') {
        char c = J->s[J->pos++];
        if ((unsigned char)c < 0x20u) { lnv_free(al, buf, cap, 1u); return false; }
        if (c == '\\') {
            if (J->pos >= J->len) { lnv_free(al, buf, cap, 1u); return false; }
            c = J->s[J->pos++];
            switch (c) {
            case '"': case '\\': case '/': break;
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            case 'n': c = '\n'; break;
            case 'r': c = '\r'; break;
            case 't': c = '\t'; break;
            default: lnv_free(al, buf, cap, 1u); return false;
            }
        }
        if (w + 2u >= cap) {
            size_t nc = cap * 2u;
            char *nb = (char *)lnv_realloc(al, buf, cap, nc, 1u);
            if (nb == NULL) { lnv_free(al, buf, cap, 1u); return false; }
            buf = nb; cap = nc;
        }
        buf[w++] = c;
    }
    if (J->pos >= J->len || J->s[J->pos] != '"') { lnv_free(al, buf, cap, 1u); return false; }
    J->pos++;
    buf[w] = '\0';
    {
        char *exact = (char *)lnv_alloc(al, w + 1u, 1u);
        if (exact == NULL) { lnv_free(al, buf, cap, 1u); return false; }
        memcpy(exact, buf, w + 1u);
        lnv_free(al, buf, cap, 1u);
        *out_s = exact;
        *out_len = w;
    }
    return true;
}

static bool load_handlers_json_(const LnvAllocator *al, const char *path,
                                char ***out_list, uint32_t *out_cnt)
{
    char *txt = NULL;
    size_t len = 0u;
    JsonCursor_ J;
    char **arr = NULL;
    uint32_t cnt = 0u, cap = 0u, i;

    *out_list = NULL;
    *out_cnt = 0u;
    if (!read_file_all_(al, path, &txt, &len)) return false;
    J.s = txt; J.len = len; J.pos = 0u;
    jc_ws_(&J);
    if (J.pos >= J.len || J.s[J.pos] != '[') goto fail;
    J.pos++;
    jc_ws_(&J);
    if (J.pos < J.len && J.s[J.pos] == ']') {
        J.pos++;
    } else {
        for (;;) {
            char *s = NULL; size_t sl = 0u;
            if (!jc_str_(&J, al, &s, &sl) || sl == 0u) {
                if (s != NULL) lnv_free(al, s, sl + 1u, 1u);
                goto fail;
            }
            if (cnt == cap) {
                uint32_t nc = cap == 0u ? 16u : cap * 2u;
                char **nb = (char **)lnv_realloc(al, arr, (size_t)cap * sizeof(char *),
                                                 (size_t)nc * sizeof(char *), LNV_ALIGNOF(char *));
                if (nb == NULL) { lnv_free(al, s, sl + 1u, 1u); goto fail; }
                arr = nb; cap = nc;
            }
            arr[cnt++] = s;
            jc_ws_(&J);
            if (J.pos < J.len && J.s[J.pos] == ',') { J.pos++; continue; }
            if (J.pos < J.len && J.s[J.pos] == ']') { J.pos++; break; }
            goto fail;
        }
    }
    jc_ws_(&J);
    if (J.pos != J.len) goto fail;
    lnv_free(al, txt, len + 1u, 1u);
    /* Compact to exact count */
    if (cnt > 0u && cnt != cap) {
        char **ex = (char **)lnv_alloc(al, (size_t)cnt * sizeof(char *), LNV_ALIGNOF(char *));
        if (ex != NULL) {
            memcpy(ex, arr, (size_t)cnt * sizeof(char *));
            lnv_free(al, arr, (size_t)cap * sizeof(char *), LNV_ALIGNOF(char *));
            arr = ex;
        }
    }
    *out_list = arr;
    *out_cnt = cnt;
    return true;

fail:
    lnv_free(al, txt, len + 1u, 1u);
    for (i = 0u; i < cnt; i++) lnv_free(al, arr[i], strlen(arr[i]) + 1u, 1u);
    if (arr != NULL) lnv_free(al, arr, (size_t)cap * sizeof(char *), LNV_ALIGNOF(char *));
    return false;
}

static bool load_model_schema_json_(const LnvAllocator *al, const char *path,
                                    LnvlModelSchemaEntry **out_entries, char ***out_keys, uint32_t *out_cnt)
{
    char *txt = NULL;
    size_t len = 0u;
    JsonCursor_ J;
    LnvlModelSchemaEntry *arr = NULL;
    char **keys = NULL;
    uint32_t cnt = 0u, cap = 0u, i;

    *out_entries = NULL;
    *out_keys = NULL;
    *out_cnt = 0u;
    if (!read_file_all_(al, path, &txt, &len)) return false;
    J.s = txt; J.len = len; J.pos = 0u;
    jc_ws_(&J);
    if (J.pos >= J.len || J.s[J.pos] != '{') goto fail;
    J.pos++;
    jc_ws_(&J);
    if (J.pos < J.len && J.s[J.pos] == '}') {
        J.pos++;
    } else {
        for (;;) {
            char *k = NULL, *v = NULL;
            size_t kl = 0u, vl = 0u;
            uint32_t vt;
            if (!jc_str_(&J, al, &k, &kl) || kl == 0u) {
                if (k != NULL) lnv_free(al, k, kl + 1u, 1u);
                goto fail;
            }
            jc_ws_(&J);
            if (J.pos >= J.len || J.s[J.pos] != ':') { lnv_free(al, k, kl + 1u, 1u); goto fail; }
            J.pos++;
            if (!jc_str_(&J, al, &v, &vl)) {
                lnv_free(al, k, kl + 1u, 1u);
                if (v != NULL) lnv_free(al, v, vl + 1u, 1u);
                goto fail;
            }
            vt = lnvl_vtype_from_name(v, vl);
            lnv_free(al, v, vl + 1u, 1u);
            if (vt == LNVL_VTYPE_NONE) { lnv_free(al, k, kl + 1u, 1u); goto fail; }
            if (cnt == cap) {
                uint32_t nc = cap == 0u ? 16u : cap * 2u;
                LnvlModelSchemaEntry *nb = (LnvlModelSchemaEntry *)lnv_realloc(
                    al, arr, (size_t)cap * sizeof(LnvlModelSchemaEntry),
                    (size_t)nc * sizeof(LnvlModelSchemaEntry), LNV_ALIGNOF(LnvlModelSchemaEntry));
                char **nkb;
                if (nb == NULL) { lnv_free(al, k, kl + 1u, 1u); goto fail; }
                arr = nb;
                nkb = (char **)lnv_realloc(al, keys, (size_t)cap * sizeof(char *),
                                           (size_t)nc * sizeof(char *), LNV_ALIGNOF(char *));
                if (nkb == NULL) { lnv_free(al, k, kl + 1u, 1u); goto fail; }
                keys = nkb;
                cap = nc;
            }
            keys[cnt] = k;
            arr[cnt].path_pattern = k;
            arr[cnt].vtype = (uint8_t)vt;
            cnt++;
            jc_ws_(&J);
            if (J.pos < J.len && J.s[J.pos] == ',') { J.pos++; continue; }
            if (J.pos < J.len && J.s[J.pos] == '}') { J.pos++; break; }
            goto fail;
        }
    }
    jc_ws_(&J);
    if (J.pos != J.len) goto fail;
    lnv_free(al, txt, len + 1u, 1u);
    if (cnt > 0u && cnt != cap) {
        LnvlModelSchemaEntry *ex = (LnvlModelSchemaEntry *)lnv_alloc(
            al, (size_t)cnt * sizeof(LnvlModelSchemaEntry), LNV_ALIGNOF(LnvlModelSchemaEntry));
        char **exk = (char **)lnv_alloc(al, (size_t)cnt * sizeof(char *), LNV_ALIGNOF(char *));
        if (ex != NULL && exk != NULL) {
            memcpy(ex, arr, (size_t)cnt * sizeof(LnvlModelSchemaEntry));
            memcpy(exk, keys, (size_t)cnt * sizeof(char *));
            lnv_free(al, arr, (size_t)cap * sizeof(LnvlModelSchemaEntry), LNV_ALIGNOF(LnvlModelSchemaEntry));
            lnv_free(al, keys, (size_t)cap * sizeof(char *), LNV_ALIGNOF(char *));
            arr = ex;
            keys = exk;
        } else {
            if (ex != NULL) lnv_free(al, ex, (size_t)cnt * sizeof(LnvlModelSchemaEntry), LNV_ALIGNOF(LnvlModelSchemaEntry));
            if (exk != NULL) lnv_free(al, exk, (size_t)cnt * sizeof(char *), LNV_ALIGNOF(char *));
        }
    }
    *out_entries = arr;
    *out_keys = keys;
    *out_cnt = cnt;
    return true;

fail:
    lnv_free(al, txt, len + 1u, 1u);
    for (i = 0u; i < cnt; i++) {
        lnv_free(al, keys[i], strlen(keys[i]) + 1u, 1u);
    }
    if (keys != NULL) lnv_free(al, keys, (size_t)cap * sizeof(char *), LNV_ALIGNOF(char *));
    if (arr != NULL) lnv_free(al, arr, (size_t)cap * sizeof(LnvlModelSchemaEntry), LNV_ALIGNOF(LnvlModelSchemaEntry));
    return false;
}

/* ==== Diagnostic Printing (text & RFC-0015 §7.3 JSON) ======================================== */

static const char *sev_str_(LnvlSemaSeverity s)
{
    switch (s) {
    case LNVL_SEMA_DIAG_ERROR:   return "error";
    case LNVL_SEMA_DIAG_WARNING: return "warning";
    case LNVL_SEMA_DIAG_INFO:    return "info";
    case LNVL_SEMA_DIAG_HINT:    return "hint";
    default:                     return "error";
    }
}

static void print_json_str_(FILE *out, const char *s)
{
    const unsigned char *p = (const unsigned char *)(s != NULL ? s : "");
    fputc('"', out);
    while (*p != '\0') {
        unsigned char c = *p++;
        switch (c) {
        case '"':  fputs("\\\"", out); break;
        case '\\': fputs("\\\\", out); break;
        case '\b': fputs("\\b", out); break;
        case '\f': fputs("\\f", out); break;
        case '\n': fputs("\\n", out); break;
        case '\r': fputs("\\r", out); break;
        case '\t': fputs("\\t", out); break;
        default:
            if (c < 0x20u) fprintf(out, "\\u%04x", (unsigned)c);
            else fputc((int)c, out);
            break;
        }
    }
    fputc('"', out);
}

static void emit_diags_text_(const LnvlSemaDiag *items, uint32_t count)
{
    uint32_t i;
    for (i = 0u; i < count; i++) {
        LnvlSemaDiag d = items[i];
        lnvl_one_line(d.file, false);
        lnvl_one_line(d.message, true);
        lnvl_one_line(d.hint, true);
        fprintf(stderr, "%s:%u:%u: %s[%s]: %s\n",
                d.file, d.start_line, d.start_col, sev_str_(d.severity), d.code, d.message);
        if (d.hint[0] != '\0') {
            fprintf(stderr, "  hint: %s\n", d.hint);
        }
    }
}

static void emit_diags_json_(uint64_t mhash, bool ok, const LnvlSemaDiag *items, uint32_t count)
{
    uint32_t i;
    printf("{\n  \"schema_version\": 1,\n  \"metadata_hash\": \"0x%016llx\",\n  \"ok\": %s,\n  \"diagnostics\": [",
           (unsigned long long)mhash, ok ? "true" : "false");
    for (i = 0u; i < count; i++) {
        const LnvlSemaDiag *d = &items[i];
        printf("%s\n    {\n", i > 0u ? "," : "");
        printf("      \"code\": "); print_json_str_(stdout, d->code); printf(",\n");
        printf("      \"severity\": "); print_json_str_(stdout, sev_str_(d->severity)); printf(",\n");
        printf("      \"file\": "); print_json_str_(stdout, d->file); printf(",\n");
        printf("      \"span\": { \"offset\": %u, \"length\": %u, \"start_line\": %u, \"start_col\": %u, \"end_line\": %u, \"end_col\": %u },\n",
               d->offset, d->length, d->start_line, d->start_col, d->end_line, d->end_col);
        printf("      \"message\": "); print_json_str_(stdout, d->message);
        if (d->hint[0] != '\0') {
            printf(",\n      \"hint\": "); print_json_str_(stdout, d->hint);
        }
        if (d->has_fix) {
            printf(",\n      \"fix\": { \"offset\": %u, \"length\": %u, \"replacement\": ",
                   d->fix_offset, d->fix_length);
            print_json_str_(stdout, d->fix_replacement);
            printf(" }");
        }
        printf("\n    }");
    }
    printf("%s]\n}\n", count > 0u ? "\n  " : "");
}

/* ==== Subcommands ============================================================================ */

static int cmd_check_or_build_(bool is_build, int argc, char **argv)
{
    const LnvAllocator *al = lnv_default_allocator();
    const char *res_root = NULL;
    const char *handlers_path = NULL;
    const char *model_schema_path = NULL;
    const char *out_path = NULL;
    bool json_fmt = false;
    bool werror = false;
    bool no_lint = false;
    bool strip_debug = false;
    const char *files[256];
    uint32_t file_cnt = 0u;
    const char *widget_files[64];
    uint32_t widget_file_cnt = 0u;
    LnvlAppSchema widgets;       /* the built-in ones and those of --widgets */
    bool has_widgets = false;
    int i;

    char **handlers = NULL;
    uint32_t handler_cnt = 0u;
    LnvlModelSchemaEntry *mschema = NULL;
    char **mschema_keys = NULL;
    uint32_t mschema_cnt = 0u;

    LnvlSemaDiag *all_diags = NULL;
    uint32_t all_cnt = 0u, all_cap = 0u;
    uint32_t total_errs = 0u, total_warns = 0u;
    int exit_code = 0;

    memset(&widgets, 0, sizeof(widgets));
    for (i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--res-root") == 0 && i + 1 < argc) { res_root = argv[++i]; }
        else if (strcmp(argv[i], "--handlers") == 0 && i + 1 < argc) { handlers_path = argv[++i]; }
        else if (strcmp(argv[i], "--model-schema") == 0 && i + 1 < argc) { model_schema_path = argv[++i]; }
        else if (strcmp(argv[i], "--widgets") == 0 && i + 1 < argc) {
            if (widget_file_cnt == sizeof(widget_files) / sizeof(widget_files[0])) {
                fprintf(stderr, "layoutc: more than %u times --widgets\n", (unsigned)widget_file_cnt);
                return 2;
            }
            widget_files[widget_file_cnt++] = argv[++i];
        }
        else if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) { out_path = argv[++i]; }
        else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) {
            const char *f = argv[++i];
            if (strcmp(f, "json") == 0) json_fmt = true;
            else if (strcmp(f, "text") == 0) json_fmt = false;
            else { fprintf(stderr, "layoutc: invalid --format '%s' (expected text|json)\n", f); return 2; }
        }
        else if (strcmp(argv[i], "--warnings-as-errors") == 0) { werror = true; }
        else if (strcmp(argv[i], "--no-lint") == 0) { no_lint = true; }
        else if (strcmp(argv[i], "--strip-debug") == 0) { strip_debug = true; }
        else if (argv[i][0] == '-') {
            fprintf(stderr, "layoutc: unknown option '%s'\n", argv[i]);
            return 2;
        } else if (file_cnt < 256u) {
            files[file_cnt++] = argv[i];
        }
    }

    if (file_cnt == 0u || (is_build && (file_cnt != 1u || out_path == NULL))) {
        fprintf(stderr, is_build
                ? "usage: layoutc build <input.lnvl> -o <out.lnvlb> [--widgets FILE]... [--res-root DIR] [--strip-debug] [--format text|json]\n"
                : "usage: layoutc check <files...> [--widgets FILE]... [--res-root DIR] [--handlers FILE] [--model-schema FILE] [--format text|json] [--warnings-as-errors] [--no-lint]\n");
        return 2;
    }

    for (i = 0; i < (int)widget_file_cnt; i++) {
        char why[LNVL_WIDGETS_ERROR_BYTES] = "out of memory";
        LnvResult wr = has_widgets ? LNV_OK : lnvl_app_schema_init(&widgets, al, 0u, 0u, 0u);
        if (wr == LNV_OK) {
            has_widgets = true;
            wr = lnvl_widgets_add_file(&widgets, widget_files[i], why, sizeof(why));
        }
        if (wr != LNV_OK) {
            fprintf(stderr, "layoutc: --widgets: %s\n", why);
            exit_code = 2;
            goto cleanup;
        }
    }
    if (handlers_path != NULL && !load_handlers_json_(al, handlers_path, &handlers, &handler_cnt)) {
        fprintf(stderr, "layoutc: failed to load --handlers JSON '%s'\n", handlers_path);
        exit_code = 2;
        goto cleanup;
    }
    if (model_schema_path != NULL && !load_model_schema_json_(al, model_schema_path, &mschema, &mschema_keys, &mschema_cnt)) {
        fprintf(stderr, "layoutc: failed to load --model-schema JSON '%s'\n", model_schema_path);
        exit_code = 2;
        goto cleanup;
    }

    {
        DirResCtx_ dctx = { res_root };
        LnvlSemaResResolver rres = { &dctx, dir_res_exists_, dir_res_read_all_ };
        uint32_t fi;

        for (fi = 0u; fi < file_cnt; fi++) {
            char *src = NULL;
            size_t slen = 0u;
            LnvlCst *cst = NULL;
            LnvlSemaOptions sopts;
            LnvlSemaDoc *doc = NULL;
            LnvlSemaDiagList *diags = NULL;
            LnvResult ar;

            if (!read_file_all_(al, files[fi], &src, &slen)) {
                fprintf(stderr, "layoutc: cannot read '%s'\n", files[fi]);
                exit_code = 2;
                goto cleanup;
            }
            if (lnvl_parse(al, src, slen, LNVL_PARSE_DEFAULT, &cst) != LNV_OK || cst == NULL) {
                lnv_free(al, src, slen + 1u, 1u);
                fprintf(stderr, "layoutc: parser failed on '%s'\n", files[fi]);
                exit_code = 2;
                goto cleanup;
            }
            lnv_free(al, src, slen + 1u, 1u);

            memset(&sopts, 0, sizeof(sopts));
            sopts.source_name = files[fi];
            sopts.schema = has_widgets ? &widgets.table : NULL;
            sopts.res_resolver = (res_root != NULL) ? &rres : NULL;
            sopts.handlers = (const char *const *)handlers;
            sopts.handler_count = handler_cnt;
            sopts.model_schema = mschema;
            sopts.model_schema_count = mschema_cnt;
            sopts.disable_lint = no_lint;

            ar = lnvl_sema_analyze(al, cst, &sopts, &doc, &diags);
            lnvl_cst_destroy(cst);

            if (diags != NULL) {
                uint32_t k;
                total_errs += diags->error_count;
                total_warns += diags->warning_count;
                for (k = 0u; k < diags->count; k++) {
                    if (all_cnt == all_cap) {
                        uint32_t nc = all_cap == 0u ? 32u : all_cap * 2u;
                        LnvlSemaDiag *nb = (LnvlSemaDiag *)lnv_realloc(
                            al, all_diags, (size_t)all_cap * sizeof(LnvlSemaDiag),
                            (size_t)nc * sizeof(LnvlSemaDiag), LNV_ALIGNOF(LnvlSemaDiag));
                        if (nb != NULL) { all_diags = nb; all_cap = nc; }
                    }
                    if (all_cnt < all_cap) all_diags[all_cnt++] = diags->items[k];
                }
                lnvl_sema_diag_list_destroy(diags);
            }

            if (is_build && ar == LNV_OK && doc != NULL && !(werror && total_warns > 0u)) {
                uint8_t *bin = NULL;
                size_t blen = 0u;
                LnvResult er = lnvl_binary_encode(doc, strip_debug, al, &bin, &blen);
                if (er != LNV_OK || !write_file_all_(out_path, bin, blen)) {
                    if (bin != NULL) lnv_free(al, bin, blen, 1u);
                    lnvl_sema_doc_destroy(doc);
                    fprintf(stderr, "layoutc: failed to write '%s'\n", out_path);
                    exit_code = 2;
                    goto cleanup;
                }
                lnv_free(al, bin, blen, 1u);
            }
            lnvl_sema_doc_destroy(doc);
        }
    }

    {
        bool ok = (total_errs == 0u) && !(werror && total_warns > 0u);
        if (json_fmt) {
            emit_diags_json_(has_widgets ? widgets.table.metadata_hash : lnvl_builtin_schema()->metadata_hash, ok, all_diags, all_cnt);
        } else {
            emit_diags_text_(all_diags, all_cnt);
        }
        exit_code = ok ? 0 : 1;
    }

cleanup:
    if (has_widgets) lnvl_app_schema_free(&widgets);
    if (all_diags != NULL) lnv_free(al, all_diags, (size_t)all_cap * sizeof(LnvlSemaDiag), LNV_ALIGNOF(LnvlSemaDiag));
    if (handlers != NULL) {
        uint32_t k;
        for (k = 0u; k < handler_cnt; k++) lnv_free(al, handlers[k], strlen(handlers[k]) + 1u, 1u);
        lnv_free(al, handlers, (size_t)handler_cnt * sizeof(char *), LNV_ALIGNOF(char *));
    }
    if (mschema != NULL) {
        uint32_t k;
        for (k = 0u; k < mschema_cnt; k++) {
            lnv_free(al, mschema_keys[k], strlen(mschema_keys[k]) + 1u, 1u);
        }
        lnv_free(al, mschema_keys, (size_t)mschema_cnt * sizeof(char *), LNV_ALIGNOF(char *));
        lnv_free(al, mschema, (size_t)mschema_cnt * sizeof(LnvlModelSchemaEntry), LNV_ALIGNOF(LnvlModelSchemaEntry));
    }
    return exit_code;
}

static int cmd_fmt_(int argc, char **argv)
{
    const LnvAllocator *al = lnv_default_allocator();
    bool check_only = false;
    bool write_back = false;
    uint32_t indent = 4u;
    const char *files[256];
    uint32_t file_cnt = 0u, fi;
    int i, exit_code = 0;

    for (i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--check") == 0) check_only = true;
        else if (strcmp(argv[i], "--write") == 0) write_back = true;
        else if (strcmp(argv[i], "--indent") == 0 && i + 1 < argc) {
            int iv = atoi(argv[++i]);
            if (iv < 1 || iv > 16) { fprintf(stderr, "layoutc: invalid --indent\n"); return 2; }
            indent = (uint32_t)iv;
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "layoutc: unknown option '%s'\n", argv[i]);
            return 2;
        } else if (file_cnt < 256u) {
            files[file_cnt++] = argv[i];
        }
    }
    if (file_cnt == 0u || (check_only && write_back)) {
        fprintf(stderr, "usage: layoutc fmt <files...> [--check | --write] [--indent 4]\n");
        return 2;
    }

    for (fi = 0u; fi < file_cnt; fi++) {
        char *src = NULL, *formatted = NULL;
        size_t slen = 0u, flen = 0u;
        LnvlCst *cst = NULL;
        LnvlFormatOptions fopts = lnvl_format_options_default();
        fopts.indent_width = indent;

        if (!read_file_all_(al, files[fi], &src, &slen)) {
            fprintf(stderr, "layoutc: cannot read '%s'\n", files[fi]);
            return 2;
        }
        if (lnvl_parse(al, src, slen, LNVL_PARSE_DEFAULT, &cst) != LNV_OK || cst == NULL) {
            lnv_free(al, src, slen + 1u, 1u);
            return 2;
        }
        if (lnvl_cst_has_errors(cst)) {
            fprintf(stderr, "layoutc fmt: syntax errors in '%s'\n", files[fi]);
            lnvl_cst_destroy(cst);
            lnv_free(al, src, slen + 1u, 1u);
            exit_code = 1;
            continue;
        }
        if (lnvl_format_cst(cst, &fopts, al, &formatted, &flen) != LNV_OK || formatted == NULL) {
            lnvl_cst_destroy(cst);
            lnv_free(al, src, slen + 1u, 1u);
            return 2;
        }
        if (check_only) {
            if (flen != slen || (slen > 0u && memcmp(src, formatted, slen) != 0)) {
                fprintf(stderr, "layoutc fmt --check: '%s' is not formatted\n", files[fi]);
                exit_code = 1;
            }
        } else if (write_back) {
            if (!write_file_all_(files[fi], formatted, flen)) {
                fprintf(stderr, "layoutc fmt --write: cannot write '%s'\n", files[fi]);
                lnv_free(al, formatted, flen + 1u, 1u);
                lnvl_cst_destroy(cst);
                lnv_free(al, src, slen + 1u, 1u);
                return 2;
            }
        } else {
            (void)fwrite(formatted, 1u, flen, stdout);
        }
        lnv_free(al, formatted, flen + 1u, 1u);
        lnvl_cst_destroy(cst);
        lnv_free(al, src, slen + 1u, 1u);
    }
    return exit_code;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: layoutc <check|build|fmt|--version> ...\n");
        return 2;
    }
    if (strcmp(argv[1], "--version") == 0) {
        printf("layoutc %s (lnvl v1, metadata_hash=0x%016llx)\n",
               LAYOUC_VERSION, (unsigned long long)lnvl_builtin_schema()->metadata_hash);
        return 0;
    }
    if (strcmp(argv[1], "check") == 0) return cmd_check_or_build_(false, argc, argv);
    if (strcmp(argv[1], "build") == 0) return cmd_check_or_build_(true, argc, argv);
    if (strcmp(argv[1], "fmt") == 0)   return cmd_fmt_(argc, argv);

    fprintf(stderr, "layoutc: unknown command '%s'\n", argv[1]);
    return 2;
}
