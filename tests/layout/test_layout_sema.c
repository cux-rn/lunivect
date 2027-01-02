/*
 * Lunivect Layout v1 semantic analysis, binding bytecode, .lnvlb binary & performance tests
 * (T3-LAY-02, RFC-0015 §2-§4, §7).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "test_font_features_cases.h"
#include "lnvl_binary.h"
#include "lnvl_bind.h"
#include "lnvl_sema.h"
#include "lnvl_sema_internal.h"
#include "lnvl_syntax.h"
#include "lunivect/core/text.h"

#include <locale.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LNV_CHECK_EQ_STR(a, b) LNV_CHECK(strcmp((a), (b)) == 0)

/* ==== Helper: Parse + Sema with Optional Resolver / Handlers / Model Schema ================== */

typedef struct MemFile_ {
    const char *rel_path;
    const char *content;
} MemFile_;

typedef struct MemResCtx_ {
    const MemFile_ *files;
    uint32_t        count;
} MemResCtx_;

static bool mem_res_exists_(void *user, const char *rel_path)
{
    const MemResCtx_ *m = (const MemResCtx_ *)user;
    uint32_t i;
    for (i = 0u; i < m->count; i++) {
        if (strcmp(m->files[i].rel_path, rel_path) == 0) return true;
    }
    return false;
}

static LnvResult mem_res_read_(void *user, const char *rel_path, const LnvAllocator *alloc,
                               char **out_utf8, size_t *out_len)
{
    const MemResCtx_ *m = (const MemResCtx_ *)user;
    uint32_t i;
    for (i = 0u; i < m->count; i++) {
        if (strcmp(m->files[i].rel_path, rel_path) == 0) {
            size_t n = strlen(m->files[i].content);
            char *p = (char *)lnv_alloc(alloc, n + 1u, 1u);
            if (p == NULL) return LNV_ERR_OUT_OF_MEMORY;
            memcpy(p, m->files[i].content, n + 1u);
            *out_utf8 = p;
            *out_len = n;
            return LNV_OK;
        }
    }
    return LNV_ERR_NOT_FOUND;
}

static bool has_diag_code_(const LnvlSemaDiagList *diags, const char *code)
{
    uint32_t i;
    if (diags == NULL) return false;
    for (i = 0u; i < diags->count; i++) {
        if (strcmp(diags->items[i].code, code) == 0) return true;
    }
    return false;
}

static const LnvlSemaDiag *find_diag_code_(const LnvlSemaDiagList *diags, const char *code)
{
    uint32_t i;
    if (diags == NULL) return NULL;
    for (i = 0u; i < diags->count; i++) {
        if (strcmp(diags->items[i].code, code) == 0) return &diags->items[i];
    }
    return NULL;
}

static LnvResult run_sema_(const char *src, const LnvlSemaOptions *opts,
                           LnvlSemaDoc **out_doc, LnvlSemaDiagList **out_diags)
{
    const LnvAllocator *al = lnv_default_allocator();
    LnvlCst *cst = NULL;
    LnvResult r;
    LNV_CHECK_EQ_INT(lnvl_parse(al, src, strlen(src), LNVL_PARSE_DEFAULT, &cst), LNV_OK);
    r = lnvl_sema_analyze(al, cst, opts, out_doc, out_diags);
    lnvl_cst_destroy(cst);
    return r;
}

/* ==== Test 1: Binding Expression Compiler, Verifier, Path Grammar & Cross-Platform fmt ======= */

static void test_bind_compiler_and_verifier(void)
{
    const LnvAllocator *al = lnv_default_allocator();
    LnvlBindProg prog;
    LnvlBindError err;
    LnvlBindCompileOpts opts;
    const char *params[2] = { "title", "count" };

    /* 1A. RFC-0015 §2.6 model path grammar */
    LNV_CHECK(lnvl_bind_validate_path("player", 6u));
    LNV_CHECK(lnvl_bind_validate_path("tracks[0].name", 14u));
    LNV_CHECK(lnvl_bind_validate_path("a.b[12].c[0].d", 14u));
    LNV_CHECK(!lnvl_bind_validate_path("", 0u));
    LNV_CHECK(!lnvl_bind_validate_path("tracks[01].name", 15u));  /* leading zero forbidden */
    LNV_CHECK(!lnvl_bind_validate_path("tracks[-1].name", 15u));
    LNV_CHECK(!lnvl_bind_validate_path("tracks[2147483648]", 18u)); /* > INT32_MAX */
    LNV_CHECK(!lnvl_bind_validate_path("a..b", 4u));
    LNV_CHECK(!lnvl_bind_validate_path("0abc", 4u));
    /* > 16 segments rejected */
    LNV_CHECK(!lnvl_bind_validate_path("a.b.c.d.e.f.g.h.i.j.k.l.m.n.o.p.q", 33u));

    /* 1B. Cross-platform `fmt` %.14g exponent normalization (PR #112 Claude note) */
    {
        char buf[64];
        size_t len = 0u;
        LNV_CHECK(lnvl_bind_format_double(0.5, buf, sizeof(buf), &len));
        LNV_CHECK_EQ_STR(buf, "0.5");
        LNV_CHECK(lnvl_bind_format_double(1.0, buf, sizeof(buf), &len));
        LNV_CHECK_EQ_STR(buf, "1");
        LNV_CHECK(lnvl_bind_format_double(-0.0, buf, sizeof(buf), &len));
        LNV_CHECK_EQ_STR(buf, "0");
        LNV_CHECK(lnvl_bind_format_double(1e21, buf, sizeof(buf), &len));
        LNV_CHECK_EQ_STR(buf, "1e+21");
        LNV_CHECK(lnvl_bind_format_double(-1e-21, buf, sizeof(buf), &len));
        LNV_CHECK_EQ_STR(buf, "-1e-21");
        LNV_CHECK(lnvl_bind_format_double(1e100, buf, sizeof(buf), &len));
        LNV_CHECK_EQ_STR(buf, "1e+100");
        LNV_CHECK(lnvl_bind_format_double(1.5e-7, buf, sizeof(buf), &len));
        LNV_CHECK_EQ_STR(buf, "1.5e-07");
        LNV_CHECK(!lnvl_bind_format_double(NAN, buf, sizeof(buf), &len));
        LNV_CHECK(!lnvl_bind_format_double(INFINITY, buf, sizeof(buf), &len));
    }

    /* 1C. All 14 whitelisted pure functions + operators + single/double quotes + param + item/index */
    memset(&opts, 0, sizeof(opts));
    opts.in_repeat = true;
    opts.repeat_items_path = "tracks";
    opts.in_component = true;
    opts.param_names = params;
    opts.param_count = 2u;
    opts.data_context = "player";

    {
        static const char *const K_VALID_EXPRS[] = {
            "title",
            "tracks[3].name",
            "item.title .. ' - ' .. item.artist",
            "index + 1",
            "param.title",
            "if(playing and not muted, 'Pause', 'Play')",
            "fmt('{0}: {1} ({2})', upper(trim(item.title)), time(duration), bytes(fileSize))",
            "lower(title) .. fmt(' [{0}]', len(title))",
            "clamp(round(volume * 100), min(0, 10), max(50, 100))",
            "floor(pos / 2.0) + ceil(neg % 3) - (-42)",
            "(a == b) or (a ~= c) or (a < b and b <= c and c > d and d >= 0)",
            "tracks[index].title",
        };
        size_t i;
        for (i = 0u; i < sizeof(K_VALID_EXPRS) / sizeof(K_VALID_EXPRS[0]); i++) {
            LNV_CHECK_EQ_INT(lnvl_bind_compile(al, K_VALID_EXPRS[i], strlen(K_VALID_EXPRS[i]), &opts, &prog, &err), LNV_OK);
            LNV_CHECK(prog.code_len >= 2u);
            LNV_CHECK(prog.max_stack >= 1u && prog.max_stack <= LNVL_BIND_MAX_VM_STACK);
            lnvl_bind_prog_destroy(al, &prog);
        }
    }

    /* 1D. Pure path vs non-pure path (`twoway` LNVL4003) */
    opts.mode = LNVL_BIND_MODE_TWOWAY;
    LNV_CHECK_EQ_INT(lnvl_bind_compile(al, "volume", 6u, &opts, &prog, &err), LNV_OK);
    LNV_CHECK(prog.is_pure_path);
    LNV_CHECK_EQ_INT(prog.dep_count, 1u);
    LNV_CHECK_EQ_STR(prog.dep_paths[0], "player.volume");
    lnvl_bind_prog_destroy(al, &prog);

    LNV_CHECK_EQ_INT(lnvl_bind_compile(al, "volume + 1", 10u, &opts, &prog, &err), LNV_ERR_PARSE);
    LNV_CHECK_EQ_STR(err.code, "LNVL4003");
    LNV_CHECK_EQ_INT(lnvl_bind_compile(al, "param.title", 11u, &opts, &prog, &err), LNV_ERR_PARSE);
    LNV_CHECK_EQ_STR(err.code, "LNVL4003");

    /* 1E. Error cases: LNVL4001 (syntax, item/index outside Repeat, bare param), LNVL4002 (bad fn/arity), LNVL4004 (limits) */
    memset(&opts, 0, sizeof(opts));
    LNV_CHECK_EQ_INT(lnvl_bind_compile(al, "item.name", 9u, &opts, &prog, &err), LNV_ERR_PARSE);
    LNV_CHECK_EQ_STR(err.code, "LNVL4001");
    LNV_CHECK_EQ_INT(lnvl_bind_compile(al, "index", 5u, &opts, &prog, &err), LNV_ERR_PARSE);
    LNV_CHECK_EQ_STR(err.code, "LNVL4001");
    LNV_CHECK_EQ_INT(lnvl_bind_compile(al, "param", 5u, &opts, &prog, &err), LNV_ERR_PARSE);
    LNV_CHECK_EQ_STR(err.code, "LNVL4001");
    LNV_CHECK_EQ_INT(lnvl_bind_compile(al, "param.foo", 9u, &opts, &prog, &err), LNV_ERR_PARSE);
    LNV_CHECK_EQ_STR(err.code, "LNVL4001");
    LNV_CHECK_EQ_INT(lnvl_bind_compile(al, "eval('bad')", 11u, &opts, &prog, &err), LNV_ERR_PARSE);
    LNV_CHECK_EQ_STR(err.code, "LNVL4002");
    LNV_CHECK_EQ_INT(lnvl_bind_compile(al, "clamp(1, 2)", 11u, &opts, &prog, &err), LNV_ERR_PARSE);
    LNV_CHECK_EQ_STR(err.code, "LNVL4002");

    /* > 4096 B expr -> LNVL4004 */
    {
        char big[4200];
        memset(big, 'a', sizeof(big) - 1u);
        big[sizeof(big) - 1u] = '\0';
        LNV_CHECK_EQ_INT(lnvl_bind_compile(al, big, sizeof(big) - 1u, &opts, &prog, &err), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_STR(err.code, "LNVL4004");
    }

    /* 1F. Static bytecode verifier rejects malicious/corrupt bytecode */
    {
        uint16_t ms = 0u;
        const uint8_t bad_op[2] = { 0x99u, LNVL_OP_RET };
        const uint8_t underflow[2] = { LNVL_OP_ADD, LNVL_OP_RET };
        const uint8_t backward_jmp[4] = { LNVL_OP_PUSH_NULL, LNVL_OP_JMP, 0x00u, 0x00u };
        const uint8_t oob_const[4] = { LNVL_OP_PUSH_I64, 0x05u, 0x00u, LNVL_OP_RET };
        const uint8_t extra_stack[3] = { LNVL_OP_PUSH_NULL, LNVL_OP_PUSH_NULL, LNVL_OP_RET };
        LNV_CHECK_EQ_INT(lnvl_bind_verify_bytecode(bad_op, sizeof(bad_op), 0u, 0u, 0u, 0u, 0u, &ms), LNV_ERR_INVALID_DATA);
        LNV_CHECK_EQ_INT(lnvl_bind_verify_bytecode(underflow, sizeof(underflow), 0u, 0u, 0u, 0u, 0u, &ms), LNV_ERR_INVALID_DATA);
        LNV_CHECK_EQ_INT(lnvl_bind_verify_bytecode(backward_jmp, sizeof(backward_jmp), 0u, 0u, 0u, 0u, 0u, &ms), LNV_ERR_INVALID_DATA);
        LNV_CHECK_EQ_INT(lnvl_bind_verify_bytecode(oob_const, sizeof(oob_const), 1u, 0u, 0u, 0u, 0u, &ms), LNV_ERR_INVALID_DATA);
        LNV_CHECK_EQ_INT(lnvl_bind_verify_bytecode(extra_stack, sizeof(extra_stack), 0u, 0u, 0u, 0u, 0u, &ms), LNV_ERR_INVALID_DATA);
    }
}

/* ==== Test 2: All 20 LnvValueTypes + All 7 Intrinsics + All LNVL3xxx-6xxx Codes ============== */

static void test_sema_all_types_and_diagnostics(void)
{
    LnvlSemaDoc *doc = NULL;
    LnvlSemaDiagList *diags = NULL;

    /* 2A. Rich positive document exercising all 20 LnvValueType kinds & all 7 intrinsics! */
    const char *all_types_src =
        "--! lnvl 1\n"
        "{ Window; id = \"mainWin\"; title = tr(\"app.title\", bind \"user.name\", 42);\n"
        "  width = 1280; height = \"720dp\"; minWidth = \"320px\"; maxWidth = \"100%\";\n"
        "  { Grid; id = \"rootGrid\"; margin = { left = 4, top = 4, right = 4, bottom = 4 };\n"
        "    columns = { \"200\", \"1*\", \"auto\", { size = \"2*\", min = 100, max = 400, group = \"g1\" } };\n"
        "    rows = { \"48dp\", \"1*\" };\n"
        "    { Panel; [\"Grid.row\"] = 0; [\"Grid.column\"] = 0; padding = { 12, 8 }; cornerRadius = { 8, 8, 0, 0 };\n"
        "      background = { type = \"linear\", from = { 0, 0 }, to = { 1, 1 },\n"
        "                     stops = { { 0, \"#101010\" }, { 1, { 32, 64, 96, 255 } } }, spread = \"pad\" };\n"
        "      opacity = 0.95; transform = { translate = { 1, 2 }, scale = { 1, 1 }, rotate = 0 };\n"
        "      style = style { background = theme \"color.surface\"; transition = { duration = \"150ms\", easing = \"easeOut\" }; };\n"
        "      { Column; gap = 8;\n"
        "        { Text; text = \"Hello\"; foreground = \"#f0f\"; fontSize = 16; fontWeight = 700; visibility = \"visible\"; };\n"
        "        { Button; id = \"okBtn\"; class = { \"primary\", \"compact\" }; text = \"OK\";\n"
        "          command = cmd \"app.ok\"; onClick = \"onOk\"; when = bind \"ui.ready\"; };\n"
        "        { Image; source = res \"res://icons/app.png\"; accessibleName = \"App Icon\"; };\n"
        "        { Slider; min = -12; max = 12; value = bind { \"eq.band0\", mode = \"twoway\", fallback = 0.0 }; };\n"
        "        { MenuItem; text = \"File\"; submenu = nil; };\n"
        "        { CheckBox; text = \"Enable\"; checked = true; toolTip = nil; };\n"
        "      };\n"
        "    };\n"
        "  };\n"
        "}\n";
    {
        LnvResult r = run_sema_(all_types_src, NULL, &doc, &diags);
        if (r != LNV_OK && diags != NULL) {
            uint32_t k;
            for (k = 0u; k < diags->count; k++) {
                printf("  [diag] %s: %s\n", diags->items[k].code, diags->items[k].message);
            }
        }
        LNV_CHECK_EQ_INT(r, LNV_OK);
        LNV_CHECK(doc != NULL);
        LNV_CHECK_EQ_INT(diags->error_count, 0u);
        LNV_CHECK_EQ_INT(diags->warning_count, 0u);
        if (doc != NULL) {
            LNV_CHECK(doc->node_count >= 9u);
            LNV_CHECK(doc->res_count == 1u);
        }
    }
    lnvl_sema_doc_destroy(doc);
    lnvl_sema_diag_list_destroy(diags);

    /* 2B. Every LNVL3xxx diagnostic code (3001..3010) positive/negative */
    /* LNVL3001: unknown widget with suggestion */
    LNV_CHECK_EQ_INT(run_sema_("--! lnvl 1\n{ Buton; text = \"x\"; }", NULL, &doc, &diags), LNV_ERR_PARSE);
    LNV_CHECK(has_diag_code_(diags, "LNVL3001"));
    LNV_CHECK(strstr(find_diag_code_(diags, "LNVL3001")->hint, "Button") != NULL);
    lnvl_sema_diag_list_destroy(diags);

    /* LNVL3002: unknown property with edit-distance suggestion + fix */
    LNV_CHECK_EQ_INT(run_sema_("--! lnvl 1\n{ Button; widht = 100; text = \"x\"; }", NULL, &doc, &diags), LNV_ERR_PARSE);
    {
        const LnvlSemaDiag *d = find_diag_code_(diags, "LNVL3002");
        LNV_CHECK(d != NULL && d->has_fix && strcmp(d->fix_replacement, "width") == 0);
    }
    lnvl_sema_diag_list_destroy(diags);

    /* LNVL3002 (KI-2176): built-in NodeRef property (MenuItem.submenu) cannot be set inline; nil is allowed. */
    {
        static const char k_sub_inline[] =
            "--! lnvl 1\n{ Menu; { MenuItem; text = \"File\"; submenu = { Menu; { MenuItem; text = \"Quit\"; command = cmd \"app.quit\"; }; }; }; }\n";
        static const char k_sub_num[] =
            "--! lnvl 1\n{ Menu; { MenuItem; text = \"File\"; submenu = 5; }; }\n";
        static const char k_sub_style[] =
            "--! lnvl 1\n{ Menu; { MenuItem; text = \"File\"; style = { submenu = { Menu; }; }; }; }\n";
        static const char k_sub_nil[] =
            "--! lnvl 1\n{ Menu; { MenuItem; text = \"File\"; submenu = nil; }; }\n";
        const LnvlSemaDiag *d;
        LNV_CHECK_EQ_INT(run_sema_(k_sub_inline, NULL, &doc, &diags), LNV_ERR_PARSE);
        LNV_CHECK(doc == NULL);
        d = find_diag_code_(diags, "LNVL3002");
        LNV_CHECK(d != NULL);
        if (d != NULL) {
            LNV_CHECK(strstr(d->message, "can only be set in C") != NULL);
            LNV_CHECK(strstr(d->message, "LnvMenuModel") != NULL);
        }
        lnvl_sema_doc_destroy(doc);
        lnvl_sema_diag_list_destroy(diags);
        doc = NULL; diags = NULL;

        LNV_CHECK_EQ_INT(run_sema_(k_sub_num, NULL, &doc, &diags), LNV_ERR_PARSE);
        LNV_CHECK(has_diag_code_(diags, "LNVL3002"));
        lnvl_sema_doc_destroy(doc);
        lnvl_sema_diag_list_destroy(diags);
        doc = NULL; diags = NULL;

        LNV_CHECK_EQ_INT(run_sema_(k_sub_style, NULL, &doc, &diags), LNV_ERR_PARSE);
        LNV_CHECK(has_diag_code_(diags, "LNVL3002"));
        lnvl_sema_doc_destroy(doc);
        lnvl_sema_diag_list_destroy(diags);
        doc = NULL; diags = NULL;

        LNV_CHECK_EQ_INT(run_sema_(k_sub_nil, NULL, &doc, &diags), LNV_OK);
        LNV_CHECK(doc != NULL && diags != NULL && diags->error_count == 0u);
        lnvl_sema_doc_destroy(doc);
        lnvl_sema_diag_list_destroy(diags);
        doc = NULL; diags = NULL;
    }

    /* LNVL3003: type/unit mismatch */
    LNV_CHECK_EQ_INT(run_sema_("--! lnvl 1\n{ Button; width = \"99zz\"; text = \"x\"; }", NULL, &doc, &diags), LNV_ERR_PARSE);
    LNV_CHECK(has_diag_code_(diags, "LNVL3003"));
    lnvl_sema_diag_list_destroy(diags);

    /* LNVL3004: numeric range out of bounds (opacity > 1.0) */
    LNV_CHECK_EQ_INT(run_sema_("--! lnvl 1\n{ Button; opacity = 2.5; text = \"x\"; }", NULL, &doc, &diags), LNV_ERR_PARSE);
    LNV_CHECK(has_diag_code_(diags, "LNVL3004"));
    lnvl_sema_diag_list_destroy(diags);

    /* LNVL3005: unknown enum value with suggestion + fix */
    LNV_CHECK_EQ_INT(run_sema_("--! lnvl 1\n{ Text; text = \"hi\"; visibility = \"visble\"; }", NULL, &doc, &diags), LNV_ERR_PARSE);
    {
        const LnvlSemaDiag *d = find_diag_code_(diags, "LNVL3005");
        LNV_CHECK(d != NULL && d->has_fix && strcmp(d->fix_replacement, "\"visible\"") == 0);
    }
    lnvl_sema_diag_list_destroy(diags);

    /* LNVL3006: duplicate id */
    LNV_CHECK_EQ_INT(run_sema_("--! lnvl 1\n{ Row; { Text; id = \"dup\"; text = \"a\"; }; { Text; id = \"dup\"; text = \"b\"; }; }",
                               NULL, &doc, &diags), LNV_ERR_PARSE);
    LNV_CHECK(has_diag_code_(diags, "LNVL3006"));
    lnvl_sema_diag_list_destroy(diags);

    /* LNVL3007: content model violation (Text with child; Window with 2 children) */
    LNV_CHECK_EQ_INT(run_sema_("--! lnvl 1\n{ Text; text = \"hi\"; { Text; text = \"child\"; }; }", NULL, &doc, &diags), LNV_ERR_PARSE);
    LNV_CHECK(has_diag_code_(diags, "LNVL3007"));
    lnvl_sema_diag_list_destroy(diags);
    LNV_CHECK_EQ_INT(run_sema_("--! lnvl 1\n{ Window; { Row; }; { Column; }; }", NULL, &doc, &diags), LNV_ERR_PARSE);
    LNV_CHECK(has_diag_code_(diags, "LNVL3007"));
    lnvl_sema_diag_list_destroy(diags);

    /* LNVL3008: unknown event & unregistered handler */
    LNV_CHECK_EQ_INT(run_sema_("--! lnvl 1\n{ Text; text = \"a\"; onExplode = \"boom\"; }", NULL, &doc, &diags), LNV_ERR_PARSE);
    LNV_CHECK(has_diag_code_(diags, "LNVL3008"));
    lnvl_sema_diag_list_destroy(diags);
    {
        const char *hs[1] = { "allowedFn" };
        LnvlSemaOptions o;
        memset(&o, 0, sizeof(o));
        o.handlers = hs;
        o.handler_count = 1u;
        LNV_CHECK_EQ_INT(run_sema_("--! lnvl 1\n{ Button; text = \"x\"; onClick = \"missingFn\"; }", &o, &doc, &diags), LNV_ERR_PARSE);
        LNV_CHECK(has_diag_code_(diags, "LNVL3008"));
        lnvl_sema_diag_list_destroy(diags);
    }

    /* LNVL3009: cyclic component reference */
    LNV_CHECK_EQ_INT(run_sema_("--! lnvl 1\n{ Component; name = \"SelfRec\"; { SelfRec; }; }", NULL, &doc, &diags), LNV_ERR_PARSE);
    LNV_CHECK(has_diag_code_(diags, "LNVL3009"));
    lnvl_sema_diag_list_destroy(diags);

    /* LNVL3010: id containing '/' or whitespace */
    LNV_CHECK_EQ_INT(run_sema_("--! lnvl 1\n{ Button; id = \"bad/id\"; text = \"x\"; }", NULL, &doc, &diags), LNV_ERR_PARSE);
    LNV_CHECK(has_diag_code_(diags, "LNVL3010"));
    lnvl_sema_diag_list_destroy(diags);

    /* 2C. LNVL4005: --model-schema mismatch vs match */
    {
        LnvlModelSchemaEntry ms[2] = {
            { "tracks[].name", LNVL_VTYPE_STRING },
            { "tracks.count",  LNVL_VTYPE_INT32 },
        };
        LnvlSemaOptions o;
        memset(&o, 0, sizeof(o));
        o.model_schema = ms;
        o.model_schema_count = 2u;
        LNV_CHECK_EQ_INT(run_sema_("--! lnvl 1\n{ Text; text = bind \"tracks[3].name\"; }", &o, &doc, &diags), LNV_OK);
        lnvl_sema_doc_destroy(doc);
        lnvl_sema_diag_list_destroy(diags);

        LNV_CHECK_EQ_INT(run_sema_("--! lnvl 1\n{ Text; text = bind \"tracks.missing\"; }", &o, &doc, &diags), LNV_ERR_PARSE);
        LNV_CHECK(has_diag_code_(diags, "LNVL4005"));
        lnvl_sema_diag_list_destroy(diags);
    }

    /* 2D. LNVL5001..5004: res URI escape, uses cycle, missing file, unknown theme token */
    LNV_CHECK_EQ_INT(run_sema_("--! lnvl 1\n{ Image; source = res \"res://../etc/passwd\"; accessibleName = \"x\"; }",
                               NULL, &doc, &diags), LNV_ERR_PARSE);
    LNV_CHECK(has_diag_code_(diags, "LNVL5001"));
    lnvl_sema_diag_list_destroy(diags);

    {
        const MemFile_ files[2] = {
            { "a.lnvl", "--! lnvl 1\n{ Library; uses = { \"res://b.lnvl\" }; }" },
            { "b.lnvl", "--! lnvl 1\n{ Library; uses = { \"res://a.lnvl\" }; }" },
        };
        MemResCtx_ mctx = { files, 2u };
        LnvlSemaResResolver rr = { &mctx, mem_res_exists_, mem_res_read_ };
        LnvlSemaOptions o;
        memset(&o, 0, sizeof(o));
        o.res_resolver = &rr;

        LNV_CHECK_EQ_INT(run_sema_("--! lnvl 1\n{ Window; uses = { \"res://a.lnvl\" }; }", &o, &doc, &diags), LNV_ERR_PARSE);
        LNV_CHECK(has_diag_code_(diags, "LNVL5002"));
        lnvl_sema_diag_list_destroy(diags);

        LNV_CHECK_EQ_INT(run_sema_("--! lnvl 1\n{ Image; source = res \"res://missing.png\"; accessibleName = \"x\"; }",
                                   &o, &doc, &diags), LNV_ERR_PARSE);
        LNV_CHECK(has_diag_code_(diags, "LNVL5003"));
        lnvl_sema_diag_list_destroy(diags);
    }

    LNV_CHECK_EQ_INT(run_sema_("--! lnvl 1\n{ Panel; background = theme \"color.doesNotExist\"; }", NULL, &doc, &diags), LNV_ERR_PARSE);
    LNV_CHECK(has_diag_code_(diags, "LNVL5004"));
    lnvl_sema_diag_list_destroy(diags);

    /* 2E. All LNVL6xxx lint codes (6001..6006) */
    /* LNVL6001: missing version pragma */
    LNV_CHECK_EQ_INT(run_sema_("{ Row; }", NULL, &doc, &diags), LNV_OK);
    LNV_CHECK(has_diag_code_(diags, "LNVL6001"));
    lnvl_sema_doc_destroy(doc);
    lnvl_sema_diag_list_destroy(diags);

    /* LNVL6002: missing accessible name on Image & textless Button */
    LNV_CHECK_EQ_INT(run_sema_("--! lnvl 1\n{ Row; { Image; source = res \"res://a.png\"; }; { Button; }; }", NULL, &doc, &diags), LNV_OK);
    LNV_CHECK(has_diag_code_(diags, "LNVL6002"));
    lnvl_sema_doc_destroy(doc);
    lnvl_sema_diag_list_destroy(diags);

    /* LNVL6003: fill child inside wrap parent */
    LNV_CHECK_EQ_INT(run_sema_("--! lnvl 1\n{ Row; width = \"wrap\"; { Panel; width = \"fill\"; }; }", NULL, &doc, &diags), LNV_OK);
    LNV_CHECK(has_diag_code_(diags, "LNVL6003"));
    lnvl_sema_doc_destroy(doc);
    lnvl_sema_diag_list_destroy(diags);

    /* LNVL6004: Repeat inside ScrollView */
    LNV_CHECK_EQ_INT(run_sema_("--! lnvl 1\n{ ScrollView; { Repeat; items = bind \"tracks\"; key = \"id\"; { Text; text = bind \"item.name\"; }; }; }",
                               NULL, &doc, &diags), LNV_OK);
    LNV_CHECK(has_diag_code_(diags, "LNVL6004"));
    lnvl_sema_doc_destroy(doc);
    lnvl_sema_diag_list_destroy(diags);

    /* LNVL6005: onClick = cmd "..." on Button (has `command` prop) */
    LNV_CHECK_EQ_INT(run_sema_("--! lnvl 1\n{ Button; text = \"Go\"; onClick = cmd \"app.go\"; }", NULL, &doc, &diags), LNV_OK);
    LNV_CHECK(has_diag_code_(diags, "LNVL6005"));
    lnvl_sema_doc_destroy(doc);
    lnvl_sema_diag_list_destroy(diags);

    /* LNVL6006: deprecated property flag in schema */
    {
        const LnvlSchemaTable *base = lnvl_builtin_schema();
        LnvlSchemaProp *props_copy = (LnvlSchemaProp *)malloc(base->prop_count * sizeof(LnvlSchemaProp));
        LnvlSchemaTable custom = *base;
        LnvlSemaOptions o;
        uint32_t i;
        LNV_CHECK(props_copy != NULL);
        memcpy(props_copy, base->props, base->prop_count * sizeof(LnvlSchemaProp));
        for (i = 0u; i < base->prop_count; i++) {
            if (strcmp(props_copy[i].name, "toolTip") == 0) {
                props_copy[i].flags |= LNVL_PROP_FLAG_DEPRECATED;
            }
        }
        custom.props = props_copy;
        memset(&o, 0, sizeof(o));
        o.schema = &custom;
        LNV_CHECK_EQ_INT(run_sema_("--! lnvl 1\n{ Text; text = \"x\"; toolTip = \"old\"; }", &o, &doc, &diags), LNV_OK);
        LNV_CHECK(has_diag_code_(diags, "LNVL6006"));
        lnvl_sema_doc_destroy(doc);
        lnvl_sema_diag_list_destroy(diags);
        free(props_copy);
    }
}

/* ==== Test 3: .lnvlb Binary Encode/Decode Round-Trip, Self-Contained uses & Untrusted Reject = */

static void test_binary_roundtrip_and_security(void)
{
    const LnvAllocator *al = lnv_default_allocator();
    const MemFile_ files[1] = {
        { "ui/components.lnvl",
          "--! lnvl 1\n"
          "{ Library;\n"
          "  { Theme; name = \"CustomDark\"; base = \"dark\";\n"
          "    tokens = { [\"brand.bg\"] = \"#18181b\" };\n"
          "    rules = { [\"Button.primary:hover\"] = { background = \"#3b82f6\", transition = { duration = 120, easing = \"easeOut\" } } };\n"
          "  };\n"
          "  { Component; name = \"TrackCard\"; params = { title = \"String\", active = { type = \"Bool\", default = false } };\n"
          "    { Row; { Text; text = param \"title\"; }; { Slot; }; };\n"
          "  };\n"
          "}\n" }
    };
    MemResCtx_ mctx = { files, 1u };
    LnvlSemaResResolver rr = { &mctx, mem_res_exists_, mem_res_read_ };
    LnvlSemaOptions sopts;
    LnvlSemaDoc *orig = NULL, *dec = NULL, *dec_strip = NULL;
    LnvlSemaDiagList *diags = NULL;
    uint8_t *bin = NULL, *bin_strip = NULL;
    size_t blen = 0u, blen_strip = 0u;
    char err_msg[128];

    const char *src =
        "--! lnvl 1\n"
        "{ Window; id = \"win\"; title = \"Player\"; uses = { \"res://ui/components.lnvl\" };\n"
        "  { Column; background = theme \"brand.bg\";\n"
        "    { TrackCard; title = \"Symphony\"; active = true; { Text; text = \"slot child\"; visibility = \"visible\"; }; };\n"
        "    { Repeat; items = bind \"tracks\"; key = \"id\";\n"
        "      { Text; text = bind \"fmt('{0}. {1}', index + 1, item.name)\"; };\n"
        "    };\n"
        "  };\n"
        "}\n";

    memset(&sopts, 0, sizeof(sopts));
    sopts.source_name = "res://ui/player.lnvl";
    sopts.res_resolver = &rr;

    LNV_CHECK_EQ_INT(run_sema_(src, &sopts, &orig, &diags), LNV_OK);
    LNV_CHECK(orig != NULL);
    LNV_CHECK_EQ_INT(orig->comp_count, 1u);
    LNV_CHECK_EQ_INT(orig->style_count, 1u);

    /* Encode full (with DBUG) and stripped (--strip-debug) */
    LNV_CHECK_EQ_INT(lnvl_binary_encode(orig, false, al, &bin, &blen), LNV_OK);
    LNV_CHECK_EQ_INT(lnvl_binary_encode(orig, true, al, &bin_strip, &blen_strip), LNV_OK);
    LNV_CHECK(blen_strip < blen);

    /* Decode with ZERO filesystem/resolver -> proves self-contained linked .lnvlb (RFC-0015 §2.3)! */
    LNV_CHECK_EQ_INT(lnvl_binary_decode(bin, blen, al, &dec, err_msg, sizeof(err_msg)), LNV_OK);
    LNV_CHECK(dec != NULL);
    LNV_CHECK_EQ_INT(dec->doc_kind, orig->doc_kind);
    LNV_CHECK_EQ_U64(dec->metadata_hash, orig->metadata_hash);
    LNV_CHECK_EQ_INT(dec->node_count, orig->node_count);
    LNV_CHECK_EQ_INT(dec->comp_count, orig->comp_count);
    LNV_CHECK_EQ_INT(dec->style_count, orig->style_count);
    LNV_CHECK_EQ_INT(dec->bcod_count, orig->bcod_count);
    LNV_CHECK_EQ_INT(dec->val_count, orig->val_count);
    LNV_CHECK(dec->has_debug);

    /* Verify ENUM value ("visible") is stored by name string pool index (RFC-0015 §4.2)! */
    {
        uint32_t i;
        bool found_enum_name = false;
        for (i = 0u; i < dec->val_count; i++) {
            if (dec->vals[i].kind == LNVL_VALP_ENUM
                && strcmp(dec->strings[dec->vals[i].u.str_idx], "visible") == 0) {
                found_enum_name = true;
            }
        }
        LNV_CHECK(found_enum_name);
    }

    LNV_CHECK_EQ_INT(lnvl_binary_decode(bin_strip, blen_strip, al, &dec_strip, err_msg, sizeof(err_msg)), LNV_OK);
    LNV_CHECK(!dec_strip->has_debug);
    LNV_CHECK_EQ_INT(dec_strip->node_count, orig->node_count);
    lnvl_sema_doc_destroy(dec_strip);
    lnvl_sema_doc_destroy(dec);

    /* Untrusted input corruption tests */
    {
        LnvlSemaDoc *bad = NULL;
        uint8_t *mut = (uint8_t *)malloc(blen);
        LNV_CHECK(mut != NULL);

        /* 1. Single bit flip anywhere -> CRC32C mismatch */
        memcpy(mut, bin, blen);
        mut[blen - 1u] ^= 0x01u;
        LNV_CHECK_EQ_INT(lnvl_binary_decode(mut, blen, al, &bad, err_msg, sizeof(err_msg)), LNV_ERR_INVALID_DATA);
        LNV_CHECK(bad == NULL);

        /* 2. Truncated header */
        LNV_CHECK_EQ_INT(lnvl_binary_decode(bin, 32u, al, &bad, err_msg, sizeof(err_msg)), LNV_ERR_INVALID_DATA);

        /* 3. Unsupported format_version = 3 */
        memcpy(mut, bin, blen);
        mut[4] = 3u; mut[5] = 0u;
        LNV_CHECK_EQ_INT(lnvl_binary_decode(mut, blen, al, &bad, err_msg, sizeof(err_msg)), LNV_ERR_UNSUPPORTED);

        /* 4. Unknown REQUIRED section (recompute valid CRC32C so we specifically hit section validation!) */
        memcpy(mut, bin, blen);
        /* Rename optional RESR or last section FourCC to "XXXX" and mark REQUIRED=1 */
        {
            uint16_t sc = (uint16_t)(mut[30] | ((uint16_t)mut[31] << 8));
            size_t last_off = LNVLB_HEADER_SIZE + (size_t)(sc - 1u) * LNVLB_SEC_ENTRY_SIZE;
            uint32_t crc;
            mut[last_off + 0u] = 'X'; mut[last_off + 1u] = 'X';
            mut[last_off + 2u] = 'X'; mut[last_off + 3u] = 'X';
            mut[last_off + 4u] = LNVLB_SEC_REQUIRED;
            mut[24] = mut[25] = mut[26] = mut[27] = 0u;
            crc = lnvl_crc32c(mut, blen);
            mut[24] = (uint8_t)(crc & 0xFFu);
            mut[25] = (uint8_t)((crc >> 8) & 0xFFu);
            mut[26] = (uint8_t)((crc >> 16) & 0xFFu);
            mut[27] = (uint8_t)((crc >> 24) & 0xFFu);
            LNV_CHECK_EQ_INT(lnvl_binary_decode(mut, blen, al, &bad, err_msg, sizeof(err_msg)), LNV_ERR_UNSUPPORTED);
        }

        free(mut);
    }

    lnv_free(al, bin, blen, 1u);
    lnv_free(al, bin_strip, blen_strip, 1u);
    lnvl_sema_doc_destroy(orig);
    lnvl_sema_diag_list_destroy(diags);
}

/* ==== Test 4: 10,000-line .lnvl Single-Threaded Parse + Sema Benchmark (02-compiler-pipeline §9) == */

static void test_perf_10k_lines(void)
{
    const LnvAllocator *al = lnv_default_allocator();
    /* 1,250 rows * 8 lines/row = 10,004 lines of realistic .lnvl UI with bindings & styles! */
    const uint32_t n_rows = 1250u;
    size_t cap = (size_t)n_rows * 260u + 256u;
    char *src = (char *)malloc(cap);
    size_t pos = 0u;
    uint32_t i;
    int64_t t0, t1;
    double elapsed_ms;
    LnvlCst *cst = NULL;
    LnvlSemaDoc *doc = NULL;
    LnvlSemaDiagList *diags = NULL;

    LNV_CHECK(src != NULL);
    pos = lnv_test_addf(src, cap, pos, "--! lnvl 1\n{ Column;\n    width = \"fill\";\n");
    for (i = 0u; i < n_rows; i++) {
        pos = lnv_test_addf(src, cap, pos,
            "    { Row;\n"
            "        id = \"r%u\";\n"
            "        height = 36;\n"
            "        padding = { 8, 4 };\n"
            "        { Text;\n"
            "            text = bind \"fmt('{0} - {1}', tracks[%u].title, tracks[%u].artist)\";\n"
            "            foreground = \"#e4e4e7\";\n"
            "        };\n"
            "    };\n", i, i, i);
    }
    pos = lnv_test_addf(src, cap, pos, "}\n");

    /* Warm once, then measure single-threaded parse + sema (LNVL_PARSE_FAST for release-path timing). */
    t0 = lnv_time_now_ns();
    LNV_CHECK_EQ_INT(lnvl_parse(al, src, pos, LNVL_PARSE_FAST, &cst), LNV_OK);
    LNV_CHECK_EQ_INT(lnvl_sema_analyze(al, cst, NULL, &doc, &diags), LNV_OK);
    t1 = lnv_time_now_ns();
    elapsed_ms = (double)(t1 - t0) / 1e6;

    LNV_CHECK_EQ_INT(diags->error_count, 0u);
    LNV_CHECK_EQ_INT(doc->node_count, 1u + n_rows * 2u);
    printf("  [perf] 10,000-line .lnvl parse+sema (%zu bytes, %u nodes): %.2f ms\n",
           pos, doc->node_count, elapsed_ms);
#if defined(__has_feature)
#  if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#    define LNV_LAYOUT_TEST_SANITIZED_ 1
#  endif
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#  define LNV_LAYOUT_TEST_SANITIZED_ 1
#endif
#if defined(NDEBUG) && !defined(LNV_LAYOUT_TEST_SANITIZED_)
    /* 02-compiler-pipeline.md §9 target: <= 20 ms single-threaded unsanitized Release (60 ms headroom for shared CI VMs). */
    LNV_CHECK(elapsed_ms <= 60.0);
#endif
#undef LNV_LAYOUT_TEST_SANITIZED_

    lnvl_sema_doc_destroy(doc);
    lnvl_sema_diag_list_destroy(diags);
    lnvl_cst_destroy(cst);
    free(src);
}

/* ==== Test 5: PR #118 Blocking Fixes (OP_INDEX_GET suffix, COMP cycle, two-array OOM) ======= */

typedef struct SizeTrackRec_ {
    void  *ptr;
    size_t size;
} SizeTrackRec_;

typedef struct SizeCheckAlloc_ {
    const LnvAllocator *inner;
    SizeTrackRec_       recs[2048];
    uint32_t            live_count;
    uint32_t            size_mismatches;
    int64_t             fail_after;
    bool                failed_once;
} SizeCheckAlloc_;

static void *sca_alloc_(void *user, size_t size, size_t align)
{
    SizeCheckAlloc_ *a = (SizeCheckAlloc_ *)user;
    void *p;
    if (a->fail_after >= 0) {
        if (a->fail_after == 0) { a->failed_once = true; return NULL; }
        a->fail_after--;
    }
    p = a->inner->alloc(a->inner->user, size, align);
    if (p != NULL && a->live_count < 2048u) {
        a->recs[a->live_count].ptr = p;
        a->recs[a->live_count].size = size;
        a->live_count++;
    }
    return p;
}

static void sca_free_(void *user, void *ptr, size_t size, size_t align)
{
    SizeCheckAlloc_ *a = (SizeCheckAlloc_ *)user;
    uint32_t i;
    if (ptr == NULL) return;
    for (i = 0u; i < a->live_count; i++) {
        if (a->recs[i].ptr == ptr) {
            if (a->recs[i].size != size) a->size_mismatches++;
            a->recs[i] = a->recs[--a->live_count];
            break;
        }
    }
    a->inner->free(a->inner->user, ptr, size, align);
}

static void *sca_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    SizeCheckAlloc_ *a = (SizeCheckAlloc_ *)user;
    void *np;
    uint32_t i;
    if (a->fail_after >= 0) {
        if (a->fail_after == 0) { a->failed_once = true; return NULL; }
        a->fail_after--;
    }
    if (ptr != NULL) {
        for (i = 0u; i < a->live_count; i++) {
            if (a->recs[i].ptr == ptr) {
                if (a->recs[i].size != old_size) a->size_mismatches++;
                break;
            }
        }
    }
    np = a->inner->realloc(a->inner->user, ptr, old_size, new_size, align);
    if (np != NULL) {
        bool updated = false;
        for (i = 0u; i < a->live_count; i++) {
            if (a->recs[i].ptr == ptr) {
                a->recs[i].ptr = np;
                a->recs[i].size = new_size;
                updated = true;
                break;
            }
        }
        if (!updated && a->live_count < 2048u) {
            a->recs[a->live_count].ptr = np;
            a->recs[a->live_count].size = new_size;
            a->live_count++;
        }
    }
    return np;
}

static void test_review_blocking_fixes(void)
{
    const LnvAllocator *al = lnv_default_allocator();

    /* 1. OP_INDEX_GET with 2-byte suffix operand, static-base enforcement, single-dynamic-subscript. */
    {
        LnvlBindCompileOpts opts;
        LnvlBindProg prog;
        LnvlBindError err;
        uint16_t max_s = 0u;
        memset(&opts, 0, sizeof(opts));
        opts.mode = LNVL_BIND_MODE_ONEWAY;

        /* Positive: tracks[sel].name -> single OP_INDEX_GET with ".name" suffix & deps {"tracks", "sel"}. */
        LNV_CHECK_EQ_INT(lnvl_bind_compile(al, "tracks[sel].name", 16u, &opts, &prog, &err), LNV_OK);
        LNV_CHECK_EQ_INT(lnvl_bind_verify_bytecode(prog.code, prog.code_len, prog.i64_count, prog.f64_count,
                                                   prog.str_count, prog.dep_count, 0u, &max_s), LNV_OK);
        {
            bool has_tracks = false, has_sel = false, has_suffix = false;
            uint32_t i;
            for (i = 0u; i < prog.dep_count; i++) {
                if (strcmp(prog.dep_paths[i], "tracks") == 0) has_tracks = true;
                if (strcmp(prog.dep_paths[i], "sel") == 0) has_sel = true;
            }
            for (i = 0u; i < prog.str_count; i++) {
                if (strcmp(prog.str_consts[i], ".name") == 0) has_suffix = true;
            }
            LNV_CHECK(has_tracks && has_sel && has_suffix);
        }
        lnvl_bind_prog_destroy(al, &prog);

        /* Positive: multi-segment static suffix tracks[sel].meta[0].label */
        LNV_CHECK_EQ_INT(lnvl_bind_compile(al, "tracks[sel].meta[0].label", 25u, &opts, &prog, &err), LNV_OK);
        {
            bool has_suf = false;
            uint32_t i;
            for (i = 0u; i < prog.str_count; i++) {
                if (strcmp(prog.str_consts[i], ".meta[0].label") == 0) has_suf = true;
            }
            LNV_CHECK(has_suf);
        }
        lnvl_bind_prog_destroy(al, &prog);

        /* Negative: literal / function-call / parenthesized base -> LNVL4001. */
        LNV_CHECK_EQ_INT(lnvl_bind_compile(al, "(\"secret\")[0]", 13u, &opts, &prog, &err), LNV_ERR_PARSE);
        LNV_CHECK(strcmp(err.code, "LNVL4001") == 0);
        LNV_CHECK_EQ_INT(lnvl_bind_compile(al, "fmt('{0}', x)[0]", 16u, &opts, &prog, &err), LNV_ERR_PARSE);
        LNV_CHECK(strcmp(err.code, "LNVL4001") == 0);
        LNV_CHECK_EQ_INT(lnvl_bind_compile(al, "(\"abc\").foo", 11u, &opts, &prog, &err), LNV_ERR_PARSE);
        LNV_CHECK(strcmp(err.code, "LNVL4001") == 0);

        /* Negative: second dynamic subscript in same path -> LNVL4003. */
        LNV_CHECK_EQ_INT(lnvl_bind_compile(al, "a[i].b[j]", 9u, &opts, &prog, &err), LNV_ERR_PARSE);
        LNV_CHECK(strcmp(err.code, "LNVL4003") == 0);
        LNV_CHECK_EQ_INT(lnvl_bind_compile(al, "a[i][j]", 7u, &opts, &prog, &err), LNV_ERR_PARSE);
        LNV_CHECK(strcmp(err.code, "LNVL4003") == 0);

        /* Verifier rejects OP_INDEX_GET with out-of-range suffix string index. */
        {
            static const uint8_t bad_ig[8] = {
                LNVL_OP_PUSH_STR, 0, 0,
                LNVL_OP_LOAD_INDEX,
                LNVL_OP_INDEX_GET, 5, 0, /* str_count == 1 -> out of bounds */
                LNVL_OP_RET
            };
            LNV_CHECK_EQ_INT(lnvl_bind_verify_bytecode(bad_ig, sizeof(bad_ig), 0u, 0u, 1u, 0u, 0u, &max_s),
                             LNV_ERR_INVALID_DATA);
        }
    }

    /* 2. Hand-crafted self-referencing and mutual-cycle Component .lnvlb rejected by decoder. */
    {
        /* Build a valid 2-component doc where CompB references CompA, then mutate CompA's template
         * in-memory to reference CompA (self-cycle) and CompB (mutual cycle), encode & decode! */
        static const char k_comp_src[] =
            "--! lnvl 1\n"
            "{ Library;\n"
            "    { Component; name = \"CompA\"; { Row; { Text; text = \"A\"; }; }; };\n"
            "    { Component; name = \"CompB\"; { Row; { CompA; }; }; };\n"
            "}\n";
        LnvlSemaDoc *doc = NULL, *dec = NULL;
        LnvlSemaDiagList *diags = NULL;
        uint8_t *bin = NULL;
        size_t bin_len = 0u;
        char err_buf[128];

        LNV_CHECK_EQ_INT(run_sema_(k_comp_src, NULL, &doc, &diags), LNV_OK);
        lnvl_sema_diag_list_destroy(diags);
        LNV_CHECK(doc != NULL && doc->comp_count == 2u);

        /* Mutate CompA's child Text node into COMPONENT_REF -> CompA (self-cycle 0 -> 0). */
        {
            uint32_t root_a = doc->comps[0].template_root_node;
            uint32_t child_a = doc->nodes[root_a].first_child_idx;
            doc->nodes[child_a].kind = LNVL_SNODE_COMPONENT_REF;
            doc->nodes[child_a].sym_widget = 0u;
            doc->nodes[child_a].prop_count = 0u;
            LNV_CHECK_EQ_INT(lnvl_binary_encode(doc, true, al, &bin, &bin_len), LNV_OK);
            LNV_CHECK_EQ_INT(lnvl_binary_decode(bin, bin_len, al, &dec, err_buf, sizeof(err_buf)),
                             LNV_ERR_INVALID_DATA);
            LNV_CHECK(dec == NULL);
            lnv_free(al, bin, bin_len, 1u);

            /* Mutate CompA -> CompB (mutual cycle 0 -> 1 -> 0). */
            doc->nodes[child_a].sym_widget = 1u;
            LNV_CHECK_EQ_INT(lnvl_binary_encode(doc, true, al, &bin, &bin_len), LNV_OK);
            LNV_CHECK_EQ_INT(lnvl_binary_decode(bin, bin_len, al, &dec, err_buf, sizeof(err_buf)),
                             LNV_ERR_INVALID_DATA);
            LNV_CHECK(dec == NULL);
            lnv_free(al, bin, bin_len, 1u);
        }
        lnvl_sema_doc_destroy(doc);
    }

    /* 2b. Wide component template (300 direct children under template root, plus COMP_REF child)
     * must encode and decode cleanly with LNV_OK (stackless traversal has no width cap). */
    {
        size_t cap = 32u * 1024u;
        char *src = (char *)malloc(cap);
        size_t pos = 0u;
        uint32_t i;
        LnvlSemaDoc *doc = NULL, *dec = NULL;
        LnvlSemaDiagList *diags = NULL;
        uint8_t *bin = NULL;
        size_t bin_len = 0u;
        char err_buf[128];

        LNV_CHECK(src != NULL);
        if (src != NULL) {
            pos = lnv_test_addf(src, cap, pos,
                                    "--! lnvl 1\n{ Library;\n"
                                    "  { Component; name = \"LeafItem\"; { Text; text = \"L\"; }; };\n"
                                    "  { Component; name = \"WideGrid\"; { Column;\n");
            for (i = 0u; i < 299u; ++i) {
                pos = lnv_test_addf(src, cap, pos,
                                        "    { Text; text = \"c%u\"; };\n", (unsigned)i);
            }
            /* Include a COMPONENT_REF as the 300th child so Pass 2 is exercised on the 300-wide subtree too! */
            pos = lnv_test_addf(src, cap, pos,
                                    "    { LeafItem; };\n"
                                    "  }; };\n}\n");

            LNV_CHECK_EQ_INT(run_sema_(src, NULL, &doc, &diags), LNV_OK);
            lnvl_sema_diag_list_destroy(diags);
            LNV_CHECK(doc != NULL && doc->comp_count == 2u);
            if (doc != NULL) {
                LNV_CHECK_EQ_INT(lnvl_binary_encode(doc, true, al, &bin, &bin_len), LNV_OK);
                LNV_CHECK_EQ_INT(lnvl_binary_decode(bin, bin_len, al, &dec, err_buf, sizeof(err_buf)), LNV_OK);
                LNV_CHECK(dec != NULL && dec->comp_count == 2u);
                if (dec != NULL) {
                    uint32_t wroot = dec->comps[1].template_root_node;
                    LNV_CHECK_EQ_INT(dec->nodes[wroot].child_count, 300u);
                    lnvl_sema_doc_destroy(dec);
                }
                lnv_free(al, bin, bin_len, 1u);
                lnvl_sema_doc_destroy(doc);
            }
            free(src);
        }
    }

    /* 3. Two-array realloc OOM size-consistency test for lnvl_sema_doc_intern_str_ & bc_add_str_. */
    {
        SizeCheckAlloc_ sca;
        LnvAllocator cal;
        int64_t fail_at;

        cal = lnv_allocator_init();
        cal.alloc = sca_alloc_;
        cal.realloc = sca_realloc_;
        cal.free = sca_free_;
        cal.user = &sca;

        /* 3a. Trigger OOM at every allocation across 40 string interns (grows past initial cap 32). */
        for (fail_at = 0; fail_at < 60; fail_at++) {
            LnvlSemaDoc *doc;
            uint32_t k;
            memset(&sca, 0, sizeof(sca));
            sca.inner = al;
            sca.fail_after = fail_at;
            doc = lnvl_sema_doc_new_(&cal);
            if (doc != NULL) {
                for (k = 0u; k < 40u; k++) {
                    char buf[32];
                    uint32_t id = 0u;
                    snprintf(buf, sizeof(buf), "str_%u", (unsigned)k);
                    if (!lnvl_sema_doc_intern_str_(doc, buf, strlen(buf), &id)) break;
                }
                lnvl_sema_doc_destroy(doc);
            }
            LNV_CHECK_EQ_INT(sca.size_mismatches, 0u);
            LNV_CHECK_EQ_INT(sca.live_count, 0u);
        }

        /* 3b. Trigger OOM at every allocation across bc_add_str_ growing past initial cap 16 (> 16 strings). */
        {
            static const char k_many_strs[] =
                "'s0'..'s1'..'s2'..'s3'..'s4'..'s5'..'s6'..'s7'..'s8'..'s9'.."
                "'s10'..'s11'..'s12'..'s13'..'s14'..'s15'..'s16'..'s17'..'s18'";
            LnvlBindCompileOpts opts;
            memset(&opts, 0, sizeof(opts));
            for (fail_at = 0; fail_at < 80; fail_at++) {
                LnvlBindProg prog;
                LnvlBindError err;
                memset(&sca, 0, sizeof(sca));
                sca.inner = al;
                sca.fail_after = fail_at;
                if (lnvl_bind_compile(&cal, k_many_strs, strlen(k_many_strs), &opts, &prog, &err) == LNV_OK) {
                    lnvl_bind_prog_destroy(&cal, &prog);
                }
                LNV_CHECK_EQ_INT(sca.size_mismatches, 0u);
                LNV_CHECK_EQ_INT(sca.live_count, 0u);
            }
        }
    }

    /* 4. Follow-up PR: LNVL4004 compile-time dynamic path total segment limit (> 16 segments). */
    {
        LnvlBindCompileOpts opts;
        LnvlBindProg prog;
        LnvlBindError err;
        static const char k_dyn_16[] = "a.b.c.d.e.f.g.h[i].j.k.l.m.n.o.p";   /* 8 + 1 + 7 = 16 */
        static const char k_dyn_17[] = "a.b.c.d.e.f.g.h[i].j.k.l.m.n.o.p.q"; /* 8 + 1 + 8 = 17 */
        static const char k_dyn_dc[] = "a.b.c.d[i].j.k.l.m.n.o.p.q";         /* + dataContext 4 = 17 */

        memset(&opts, 0, sizeof(opts));
        LNV_CHECK_EQ_INT(lnvl_bind_compile(al, k_dyn_16, strlen(k_dyn_16), &opts, &prog, &err), LNV_OK);
        lnvl_bind_prog_destroy(al, &prog);

        LNV_CHECK_EQ_INT(lnvl_bind_compile(al, k_dyn_17, strlen(k_dyn_17), &opts, &prog, &err),
                         LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK(strcmp(err.code, "LNVL4004") == 0);

        opts.data_context = "x.y.z.w";
        LNV_CHECK_EQ_INT(lnvl_bind_compile(al, k_dyn_dc, strlen(k_dyn_dc), &opts, &prog, &err),
                         LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK(strcmp(err.code, "LNVL4004") == 0);
    }

    /* 5. Follow-up PR: .lnvlb structural validation (HAS_DEBUG vs DBUG, root parent_idx, sum(child_count)). */
    {
        static const char k_tree[] =
            "--! lnvl 1\n"
            "{ Column;\n"
            "    { Text; text = \"a\"; };\n"
            "    { Text; text = \"b\"; };\n"
            "}\n";
        LnvlCst *cst = NULL;
        LnvlSemaDoc *orig = NULL;
        LnvlSemaDiagList *diags = NULL;
        uint8_t *bin = NULL, *bin_strip = NULL;
        size_t blen = 0u, blen_strip = 0u;
        char emsg[256];

        LNV_CHECK_EQ_INT(lnvl_parse(al, k_tree, strlen(k_tree), LNVL_PARSE_DEFAULT, &cst), LNV_OK);
        LNV_CHECK_EQ_INT(lnvl_sema_analyze(al, cst, NULL, &orig, &diags), LNV_OK);
        LNV_CHECK_EQ_INT(lnvl_binary_encode(orig, false, al, &bin, &blen), LNV_OK);
        LNV_CHECK_EQ_INT(lnvl_binary_encode(orig, true, al, &bin_strip, &blen_strip), LNV_OK);
        lnvl_cst_destroy(cst);
        lnvl_sema_diag_list_destroy(diags);
        lnvl_sema_doc_destroy(orig);

        /* 5a. HAS_DEBUG cleared while DBUG section is present -> LNV_ERR_INVALID_DATA. */
        {
            uint8_t *mut = (uint8_t *)malloc(blen);
            LnvlSemaDoc *bad = NULL;
            uint32_t crc;
            LNV_CHECK(mut != NULL);
            memcpy(mut, bin, blen);
            mut[8] &= 0xFEu; /* clear LNVLB_FLAG_HAS_DEBUG */
            mut[24] = mut[25] = mut[26] = mut[27] = 0u;
            crc = lnvl_crc32c(mut, blen);
            mut[24] = (uint8_t)(crc & 0xFFu); mut[25] = (uint8_t)((crc >> 8) & 0xFFu);
            mut[26] = (uint8_t)((crc >> 16) & 0xFFu); mut[27] = (uint8_t)((crc >> 24) & 0xFFu);
            LNV_CHECK_EQ_INT(lnvl_binary_decode(mut, blen, al, &bad, emsg, sizeof(emsg)), LNV_ERR_INVALID_DATA);
            free(mut);
        }

        /* 5b. HAS_DEBUG set while DBUG section is absent -> LNV_ERR_INVALID_DATA. */
        {
            uint8_t *mut = (uint8_t *)malloc(blen_strip);
            LnvlSemaDoc *bad = NULL;
            uint32_t crc;
            LNV_CHECK(mut != NULL);
            memcpy(mut, bin_strip, blen_strip);
            mut[8] |= 1u; /* set LNVLB_FLAG_HAS_DEBUG */
            mut[24] = mut[25] = mut[26] = mut[27] = 0u;
            crc = lnvl_crc32c(mut, blen_strip);
            mut[24] = (uint8_t)(crc & 0xFFu); mut[25] = (uint8_t)((crc >> 8) & 0xFFu);
            mut[26] = (uint8_t)((crc >> 16) & 0xFFu); mut[27] = (uint8_t)((crc >> 24) & 0xFFu);
            LNV_CHECK_EQ_INT(lnvl_binary_decode(mut, blen_strip, al, &bad, emsg, sizeof(emsg)), LNV_ERR_INVALID_DATA);
            free(mut);
        }

        /* Locate NODE section in bin_strip to test 5c (root parent_idx) and 5d (sum(child_count)). */
        {
            uint16_t scnt = (uint16_t)(bin_strip[30] | ((uint16_t)bin_strip[31] << 8));
            uint32_t node_off = 0u, si;
            for (si = 0u; si < scnt; si++) {
                size_t eoff = 64u + (size_t)si * 16u;
                if (memcmp(bin_strip + eoff, "NODE", 4) == 0) {
                    node_off = (uint32_t)bin_strip[eoff + 8u]
                             | ((uint32_t)bin_strip[eoff + 9u] << 8)
                             | ((uint32_t)bin_strip[eoff + 10u] << 16)
                             | ((uint32_t)bin_strip[eoff + 11u] << 24);
                    break;
                }
            }
            LNV_CHECK(node_off > 0u);

            /* 5c. Root node (node 0) parent_idx != UINT32_MAX (point to node 1, unlink node 1 from root
             * so only root parent_idx violates the root invariant while avoiding cycle). */
            {
                uint8_t *mut = (uint8_t *)malloc(blen_strip);
                LnvlSemaDoc *bad = NULL;
                uint32_t crc;
                /* NODE header: root_node_idx(4), node_count(4); node 0 starts at node_off + 8:
                 * kind/flags(4), parent_idx(4) at +12, first_child_idx(4) at +16, next_sibling(4) at +20, child_count(4) at +24 */
                LNV_CHECK(mut != NULL);
                memcpy(mut, bin_strip, blen_strip);
                /* Change root_node_idx from 0 to 1 (node 1 has parent_idx == 0 != UINT32_MAX!). */
                mut[node_off + 0u] = 1u; mut[node_off + 1u] = 0u; mut[node_off + 2u] = 0u; mut[node_off + 3u] = 0u;
                mut[24] = mut[25] = mut[26] = mut[27] = 0u;
                crc = lnvl_crc32c(mut, blen_strip);
                mut[24] = (uint8_t)(crc & 0xFFu); mut[25] = (uint8_t)((crc >> 8) & 0xFFu);
                mut[26] = (uint8_t)((crc >> 16) & 0xFFu); mut[27] = (uint8_t)((crc >> 24) & 0xFFu);
                LNV_CHECK_EQ_INT(lnvl_binary_decode(mut, blen_strip, al, &bad, emsg, sizeof(emsg)), LNV_ERR_INVALID_DATA);
                free(mut);
            }

            /* 5d. sum(child_count) != node_count - root_count: detach node 2 from root's child chain
             * (root child_count 2 -> 1, node 1 next_sibling -> UINT32_MAX) while node 2 keeps parent_idx == 0! */
            {
                uint8_t *mut = (uint8_t *)malloc(blen_strip);
                LnvlSemaDoc *bad = NULL;
                uint32_t crc;
                /* Node 0 has 0 classes, 0 props, 0 events => node 0 fixed size = 64 bytes -> node 1 starts at node_off + 8 + 64 = node_off + 72.
                 * Wait: compute node 0's exact size: 4 (flags) + 12*4 (12 u32 fields) + 3*4 (cc/pc/ec) = 64 bytes! */
                size_t n0 = (size_t)node_off + 8u;
                size_t n1 = n0 + 64u;
                LNV_CHECK(mut != NULL);
                memcpy(mut, bin_strip, blen_strip);
                /* Set node 0 child_count = 1 (offset +16 inside node 0). */
                mut[n0 + 16u] = 1u; mut[n0 + 17u] = 0u; mut[n0 + 18u] = 0u; mut[n0 + 19u] = 0u;
                /* Set node 1 next_sibling_idx = UINT32_MAX (offset +12 inside node 1). */
                mut[n1 + 12u] = 0xFFu; mut[n1 + 13u] = 0xFFu; mut[n1 + 14u] = 0xFFu; mut[n1 + 15u] = 0xFFu;
                mut[24] = mut[25] = mut[26] = mut[27] = 0u;
                crc = lnvl_crc32c(mut, blen_strip);
                mut[24] = (uint8_t)(crc & 0xFFu); mut[25] = (uint8_t)((crc >> 8) & 0xFFu);
                mut[26] = (uint8_t)((crc >> 16) & 0xFFu); mut[27] = (uint8_t)((crc >> 24) & 0xFFu);
                LNV_CHECK_EQ_INT(lnvl_binary_decode(mut, blen_strip, al, &bad, emsg, sizeof(emsg)), LNV_ERR_INVALID_DATA);
                free(mut);
            }
        }

        lnv_free(al, bin, blen, 1u);
        lnv_free(al, bin_strip, blen_strip, 1u);
    }

    /* 6. PR #121 review blocking: embedded NUL in Component.name / widget & prop lookup must not OOB-read. */
    {
        const LnvlSchemaTable *sc = lnvl_builtin_schema();
        int32_t text_widx = sema_find_widget_(sc, "Text", 4u);
        LNV_CHECK(text_widx >= 0);
        LNV_CHECK_EQ_INT(sema_find_widget_(sc, "Text\0", 5u), -1);
        LNV_CHECK_EQ_INT(sema_find_prop_for_widget_(sc, text_widx, "text\0", 5u), -1);

        {
            static const char k_nul_comp[] =
                "--! lnvl 1\n"
                "{ Library; { Component; name = \"Text\\x00\"; { Text; }; }; }\n";
            LnvlSemaDoc *doc = NULL;
            LnvlSemaDiagList *diags = NULL;
            LnvResult r = run_sema_(k_nul_comp, NULL, &doc, &diags);
            LNV_CHECK_EQ_INT(r, LNV_ERR_PARSE);
            LNV_CHECK(has_diag_code_(diags, "LNVL3003"));
            LNV_CHECK(!has_diag_code_(diags, "LNVL3006"));
            lnvl_sema_doc_destroy(doc);
            lnvl_sema_diag_list_destroy(diags);
        }
        {
            static const char k_nul_sel[] =
                "--! lnvl 1\n"
                "{ StyleSheet; rules = { [\"Text\\x00\"] = { width = 10; }; }; }\n";
            LnvlSemaDoc *doc = NULL;
            LnvlSemaDiagList *diags = NULL;
            LnvResult r = run_sema_(k_nul_sel, NULL, &doc, &diags);
            LNV_CHECK_EQ_INT(r, LNV_ERR_PARSE);
            LNV_CHECK(diags != NULL && diags->count > 0u);
            lnvl_sema_doc_destroy(doc);
            lnvl_sema_diag_list_destroy(diags);
        }
    }
}

static void assert_sema_diags_equal_(const LnvlSemaDiagList *a, const LnvlSemaDiagList *b)
{
    uint32_t i;
    LNV_REQUIRE(a != NULL && b != NULL);
    LNV_CHECK_EQ_U64(a->count, b->count);
    LNV_CHECK_EQ_U64(a->error_count, b->error_count);
    LNV_CHECK_EQ_U64(a->warning_count, b->warning_count);
    if (a->count != b->count) return;
    for (i = 0u; i < a->count; i++) {
        LNV_CHECK(strcmp(a->items[i].code, b->items[i].code) == 0);
        LNV_CHECK_EQ_U64(a->items[i].severity, b->items[i].severity);
        LNV_CHECK_EQ_U64(a->items[i].offset, b->items[i].offset);
        LNV_CHECK_EQ_U64(a->items[i].length, b->items[i].length);
        LNV_CHECK_EQ_U64(a->items[i].start_line, b->items[i].start_line);
        LNV_CHECK_EQ_U64(a->items[i].start_col, b->items[i].start_col);
        LNV_CHECK(strcmp(a->items[i].message, b->items[i].message) == 0);
    }
}

static void test_incremental_sema_cache_equivalence(void)
{
    LnvTrackingAllocator trk;
    LnvlSemaDiagCache *cache = NULL;
    LnvlCst *cst = NULL;
    LnvlSemaOptions opts;
    uint32_t step;

    static const char *const k_versions[] = {
        /* 0: initial clean UI doc with bindings, ids, buttons */
        "--! lnvl 1\n"
        "{ Column;\n"
        "  id = \"root\";\n"
        "  { Row; id = \"r1\"; gap = 4; { Text; text = bind \"fmt('{0}', x)\"; }; { Button; text = \"Ok\"; }; };\n"
        "  { Row; id = \"r2\"; gap = 8; { Text; text = \"Hello\"; }; { Button; { Text; text = \"Child\"; }; }; };\n"
        "  { Row; id = \"r3\"; gap = 6; { Slider; min = 0; max = 100; value = 50; }; };\n"
        "}\n",
        /* 1: single-char edit in r2 -> r1 & r3 hit cache */
        "--! lnvl 1\n"
        "{ Column;\n"
        "  id = \"root\";\n"
        "  { Row; id = \"r1\"; gap = 4; { Text; text = bind \"fmt('{0}', x)\"; }; { Button; text = \"Ok\"; }; };\n"
        "  { Row; id = \"r2\"; gap = 9; { Text; text = \"Hello\"; }; { Button; { Text; text = \"Child\"; }; }; };\n"
        "  { Row; id = \"r3\"; gap = 6; { Slider; min = 0; max = 100; value = 50; }; };\n"
        "}\n",
        /* 2: introduce unknown property (LNVL3002) & textless Button (LNVL6002) in r2 */
        "--! lnvl 1\n"
        "{ Column;\n"
        "  id = \"root\";\n"
        "  { Row; id = \"r1\"; gap = 4; { Text; text = bind \"fmt('{0}', x)\"; }; { Button; text = \"Ok\"; }; };\n"
        "  { Row; id = \"r2\"; bogusProp = 1; { Button; }; };\n"
        "  { Row; id = \"r3\"; gap = 6; { Slider; min = 0; max = 100; value = 50; }; };\n"
        "}\n",
        /* 3: cross-sibling duplicate id collision (r3 collides with cached r1) -> LNVL3006 */
        "--! lnvl 1\n"
        "{ Column;\n"
        "  id = \"root\";\n"
        "  { Row; id = \"r1\"; gap = 4; { Text; text = bind \"fmt('{0}', x)\"; }; { Button; text = \"Ok\"; }; };\n"
        "  { Row; id = \"r2\"; gap = 9; { Text; text = \"Hello\"; }; { Button; text = \"Ok\"; }; };\n"
        "  { Row; id = \"r1\"; gap = 6; { Slider; min = 0; max = 100; value = 50; }; };\n"
        "}\n",
        /* 4: parent width="wrap" with child width="fill" -> LNVL6003 */
        "--! lnvl 1\n"
        "{ Column;\n"
        "  id = \"root\";\n"
        "  width = \"wrap\";\n"
        "  { Row; id = \"r1\"; width = \"fill\"; gap = 4; { Text; text = \"A\"; }; };\n"
        "  { Row; id = \"r2\"; gap = 9; { Text; text = \"B\"; }; };\n"
        "}\n",
        /* 5: change parent width from "wrap" to 400 -> LNVL6003 must disappear even though r1 green unchanged! */
        "--! lnvl 1\n"
        "{ Column;\n"
        "  id = \"root\";\n"
        "  width = 400;\n"
        "  { Row; id = \"r1\"; width = \"fill\"; gap = 4; { Text; text = \"A\"; }; };\n"
        "  { Row; id = \"r2\"; gap = 9; { Text; text = \"B\"; }; };\n"
        "}\n",
        /* 6: ScrollView ancestor with Repeat -> LNVL6004 */
        "--! lnvl 1\n"
        "{ ScrollView;\n"
        "  { Column; { Repeat; items = bind \"list\"; { Text; text = \"row\"; }; }; };\n"
        "}\n",
        /* 7: syntax error then recover cleanly */
        "--! lnvl 1\n{ Column; { Row; gap = ; }; }\n",
        "--! lnvl 1\n{ Column; { Row; gap = 5; { Text; text = \"Recovered\"; }; }; }\n",
        /* 9: a state machine, then something beside it, in it, and in what it moves */
        "--! lnvl 1\n{ Column; { Text; text = \"a\"; }; { Row; { Text; id = \"go\"; };\n"
        "  machine = { initial = \"off\"; states = { off = {}; on = { [\"go.opacity\"] = 0.5; }; }; transitions = { { to = \"on\"; when = bind \"on\"; }; { to = \"off\"; }; }; }; }; }\n",
        "--! lnvl 1\n{ Column; { Text; text = \"b\"; }; { Row; { Text; id = \"go\"; };\n"
        "  machine = { initial = \"off\"; states = { off = {}; on = { [\"go.opacity\"] = 0.5; }; }; transitions = { { to = \"on\"; when = bind \"on\"; }; { to = \"off\"; }; }; }; }; }\n",
        "--! lnvl 1\n{ Column; { Text; text = \"b\"; }; { Row; { Text; id = \"go\"; };\n"
        "  machine = { initial = \"of\"; states = { off = {}; on = { [\"go.opacity\"] = 0.5; }; }; transitions = { { to = \"on\"; when = bind \"on\"; }; { to = \"off\"; }; }; }; }; }\n",
        "--! lnvl 1\n{ Column; { Text; text = \"b\"; }; { Row; { Text; id = \"gone\"; };\n"
        "  machine = { initial = \"off\"; states = { off = {}; on = { [\"go.opacity\"] = 0.5; }; }; transitions = { { to = \"on\"; when = bind \"on\"; }; { to = \"off\"; }; }; }; }; }\n",
    };

    LNV_REQUIRE(lnv_tracking_allocator_init(&trk, NULL) == LNV_OK);
    cache = lnvl_sema_diag_cache_create(&trk.iface);
    LNV_REQUIRE(cache != NULL);
    memset(&opts, 0, sizeof(opts));
    opts.source_name = "inc_equiv.lnvl";

    for (step = 0u; step < (uint32_t)(sizeof(k_versions) / sizeof(k_versions[0])); step++) {
        const char *src = k_versions[step];
        size_t slen = strlen(src);
        LnvlCst *ncst = NULL;
        LnvlSemaDiagList *inc_diags = NULL;
        LnvlSemaDiagList *full_diags = NULL;
        LnvlSemaDoc *full_doc = NULL;
        LnvResult r_inc, r_full;

        if (cst == NULL) {
            LNV_REQUIRE(lnvl_parse(&trk.iface, src, slen, LNVL_PARSE_DEFAULT, &ncst) == LNV_OK);
        } else {
            /* Compute minimal common prefix/suffix edit so incremental parser reuses unchanged subtrees. */
            LnvlStr prev = lnvl_cst_source(cst);
            size_t pref = 0u, suff = 0u;
            LnvlTextEdit ed;
            while (pref < prev.len && pref < slen && prev.data[pref] == src[pref]) pref++;
            while (suff < (prev.len - pref) && suff < (slen - pref)
                   && prev.data[prev.len - 1u - suff] == src[slen - 1u - suff]) suff++;
            ed.offset = (uint32_t)pref;
            ed.old_len = (uint32_t)(prev.len - pref - suff);
            ed.new_text = src + pref;
            ed.new_len = (uint32_t)(slen - pref - suff);
            LNV_REQUIRE(lnvl_parse_incremental(cst, &ed, LNVL_PARSE_DEFAULT, &ncst, NULL) == LNV_OK);
            lnvl_cst_destroy(cst);
        }
        cst = ncst;

        r_inc = lnvl_sema_analyze_incremental(&trk.iface, cst, &opts, cache, &inc_diags);
        r_full = lnvl_sema_analyze(&trk.iface, cst, &opts, &full_doc, &full_diags);

        LNV_CHECK_EQ_INT(r_inc, r_full);
        assert_sema_diags_equal_(inc_diags, full_diags);

        lnvl_sema_diag_list_destroy(inc_diags);
        lnvl_sema_diag_list_destroy(full_diags);
        lnvl_sema_doc_destroy(full_doc);
    }

    lnvl_cst_destroy(cst);
    lnvl_sema_diag_cache_destroy(cache);
    {
        LnvAllocStats st;
        lnv_tracking_allocator_stats(&trk, &st);
        LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    }
    lnv_tracking_allocator_destroy(&trk);
}

static bool enable_comma_locale_(char *saved, size_t saved_cap, const char *test_name)
{
    static const char *const k_cands[] = {
#if defined(_WIN32)
        "de-DE", "de_DE.UTF-8", "German_Germany.1252", "fr-FR"
#else
        "de_DE.UTF-8", "de_DE.utf8", "de_DE", "fr_FR.UTF-8"
#endif
    };
    const char *orig = setlocale(LC_ALL, NULL);
    size_t i;
    if (orig == NULL || strlen(orig) >= saved_cap) {
        fprintf(stdout, "[SKIP] %s: failed to snapshot current locale\n", test_name);
        return false;
    }
    memcpy(saved, orig, strlen(orig) + 1u);
    for (i = 0u; i < sizeof(k_cands) / sizeof(k_cands[0]); i++) {
        if (setlocale(LC_ALL, k_cands[i]) != NULL) {
            const struct lconv *lc = localeconv();
            if (lc != NULL && lc->decimal_point != NULL && lc->decimal_point[0] == ',') {
                return true;
            }
        }
    }
    (void)setlocale(LC_ALL, saved);
    fprintf(stdout, "[SKIP] %s: no comma-decimal locale installed (tried de_DE.UTF-8 / de-DE)\n", test_name);
    return false;
}

static void test_locale_numeric_independence(void)
{
    char saved[256];
    char raw_crt[32];
    if (!enable_comma_locale_(saved, sizeof(saved), "layout.sema.locale_numeric_independence")) {
        return;
    }

    /* Confirm CRT really formats decimals with ',' under the active German locale. */
    (void)snprintf(raw_crt, sizeof(raw_crt), "%.1f", 0.5);
    LNV_CHECK_EQ_STR(raw_crt, "0,5");

    /* 1. Direct Core C-locale parser rejects locale comma and accepts '.' strictly. */
    {
        double v_dot = 0.0, v_comma = 0.0;
        size_t consumed = 0u;
        LNV_CHECK_EQ_INT(lnv_parse_f64("0.5", 3u, &v_dot, &consumed), LNV_OK);
        LNV_CHECK_EQ_U64(consumed, 3u);
        LNV_CHECK(fabs(v_dot - 0.5) < 1e-12);

        LNV_CHECK_EQ_INT(lnv_parse_f64("0,5", 3u, &v_comma, &consumed), LNV_OK);
        LNV_CHECK_EQ_U64(consumed, 1u);
        LNV_CHECK(fabs(v_comma - 0.0) < 1e-12);
    }

    /* 2. .lnvl lexer + semantic value parsers (float, dp/%, cornerRadius) under German locale. */
    {
        static const char k_doc[] =
            "--! lnvl 1\n"
            "{ Panel;\n"
            "  opacity = 0.5;\n"
            "  width = \"12.5dp\";\n"
            "  height = \"50.5%\";\n"
            "  cornerRadius = 4.5;\n"
            "}\n";
        LnvTrackingAllocator trk;
        LnvlCst *cst = NULL;
        LnvlSemaDoc *doc = NULL;
        LnvlSemaDiagList *diags = NULL;
        LnvlSemaOptions opts;
        memset(&opts, 0, sizeof(opts));
        opts.source_name = "locale_de.lnvl";
        if (lnv_tracking_allocator_init(&trk, NULL) == LNV_OK) {
            LNV_CHECK_EQ_INT(lnvl_parse(&trk.iface, k_doc, strlen(k_doc), LNVL_PARSE_DEFAULT, &cst), LNV_OK);
            if (cst != NULL) {
                LNV_CHECK_EQ_INT(lnvl_sema_analyze(&trk.iface, cst, &opts, &doc, &diags), LNV_OK);
                if (diags != NULL) {
                    LNV_CHECK_EQ_U64(diags->error_count, 0u);
                }
                if (doc != NULL && doc->node_count >= 1u) {
                    const LnvlSemaNode *root = &doc->nodes[0];
                    uint32_t pi;
                    bool got_op = false, got_w = false, got_h = false, got_cr = false;
                    for (pi = 0u; pi < root->prop_count; pi++) {
                        const LnvlSemaPropAssign *ps = &doc->prop_assigns[root->prop_start + pi];
                        const LnvlSemaSym *sym = &doc->syms[ps->sym_prop];
                        const char *pname = doc->strings[sym->name_str];
                        const LnvlSemaVal *val = &doc->vals[ps->val_or_bcod];
                        if (strcmp(pname, "opacity") == 0) {
                            LNV_CHECK_EQ_INT(val->kind, LNVL_VALP_FLOAT);
                            LNV_CHECK(fabsf(val->u.f32 - 0.5f) < 1e-6f);
                            got_op = true;
                        } else if (strcmp(pname, "width") == 0) {
                            LNV_CHECK_EQ_INT(val->kind, LNVL_VALP_LENGTH);
                            LNV_CHECK(fabsf(val->u.length.value - 12.5f) < 1e-5f);
                            LNV_CHECK_EQ_INT(val->u.length.unit, LNVL_UNIT_DP);
                            got_w = true;
                        } else if (strcmp(pname, "height") == 0) {
                            LNV_CHECK_EQ_INT(val->kind, LNVL_VALP_LENGTH);
                            LNV_CHECK(fabsf(val->u.length.value - 50.5f) < 1e-5f);
                            LNV_CHECK_EQ_INT(val->u.length.unit, LNVL_UNIT_PERCENT);
                            got_h = true;
                        } else if (strcmp(pname, "cornerRadius") == 0) {
                            LNV_CHECK_EQ_INT(val->kind, LNVL_VALP_CORNER_RADII);
                            LNV_CHECK(fabsf(val->u.quad[0] - 4.5f) < 1e-5f);
                            got_cr = true;
                        }
                    }
                    LNV_CHECK(got_op);
                    LNV_CHECK(got_w);
                    LNV_CHECK(got_h);
                    LNV_CHECK(got_cr);
                }
            }
            lnvl_sema_diag_list_destroy(diags);
            lnvl_sema_doc_destroy(doc);
            lnvl_cst_destroy(cst);
            {
                LnvAllocStats st;
                lnv_tracking_allocator_stats(&trk, &st);
                LNV_CHECK_EQ_U64(st.live_bytes, 0u);
            }
            lnv_tracking_allocator_destroy(&trk);
        }
    }

    /* 3. fmt() float formatting always emits '.' (never ',') and normalized 2-digit exponent. */
    {
        char out[64];
        size_t len = 0u;
        LNV_CHECK(lnvl_bind_format_double(0.5, out, sizeof(out), &len));
        LNV_CHECK_EQ_STR(out, "0.5");
        LNV_CHECK(lnvl_bind_format_double(-12.345, out, sizeof(out), &len));
        LNV_CHECK_EQ_STR(out, "-12.345");
        LNV_CHECK(lnvl_bind_format_double(1.25e-7, out, sizeof(out), &len));
        LNV_CHECK_EQ_STR(out, "1.25e-07");
        LNV_CHECK(lnvl_bind_format_double(1.5e21, out, sizeof(out), &len));
        LNV_CHECK_EQ_STR(out, "1.5e+21");
    }

    (void)setlocale(LC_ALL, saved);
}

/* KI-077 (11#1): duplicate 'stops' fields in a gradient brush must not overflow tmp_stops[64]. */
static void test_qa_duplicate_brush_stops_no_overflow(void)
{
    size_t cap = 8192u;
    char *src = (char *)malloc(cap);
    size_t pos = 0u;
    uint32_t i;
    LnvlSemaDoc *doc = NULL;
    LnvlSemaDiagList *diags = NULL;
    LnvResult r;
    LNV_REQUIRE(src != NULL);

    pos = lnv_test_addf(src, cap, pos,
        "--! lnvl 1\n{ Panel; background = { type = \"linear\", stops = {");
    for (i = 0u; i < 40u; ++i) {
        pos = lnv_test_addf(src, cap, pos, "%s{%.2f,\"#112233\"}", i ? "," : "", (double)i / 40.0);
    }
    pos = lnv_test_addf(src, cap, pos, "}, stops = {");
    for (i = 0u; i < 40u; ++i) {
        pos = lnv_test_addf(src, cap, pos, "%s{%.2f,\"#445566\"}", i ? "," : "", (double)i / 40.0);
    }
    pos = lnv_test_addf(src, cap, pos, "} }; }\n");

    r = run_sema_(src, NULL, &doc, &diags);
    LNV_CHECK(r != LNV_OK || (diags != NULL && diags->error_count > 0u));
    if (doc != NULL) {
        LNV_CHECK(doc->grad_stop_count <= LNVL_SEMA_MAX_GRAD_STOPS);
        lnvl_sema_doc_destroy(doc);
    }
    if (diags != NULL) lnvl_sema_diag_list_destroy(diags);
    free(src);
}

/* KI-079 (11#3): .lnvlb COMP with template_root_node == UINT32_MAX must be rejected by decoder. */
static void test_qa_binary_comp_invalid_template_root(void)
{
    const LnvAllocator *al = lnv_default_allocator();
    static const char k_src[] =
        "--! lnvl 1\n"
        "{ Library;\n"
        "    { Component; name = \"CompA\"; { Row; { Text; text = \"A\"; }; }; };\n"
        "}\n";
    LnvlSemaDoc *doc = NULL, *dec = NULL;
    LnvlSemaDiagList *diags = NULL;
    uint8_t *bin = NULL;
    size_t bin_len = 0u;
    char err_buf[128];

    LNV_REQUIRE(run_sema_(k_src, NULL, &doc, &diags) == LNV_OK);
    lnvl_sema_diag_list_destroy(diags);
    LNV_REQUIRE(doc != NULL && doc->comp_count == 1u);

    doc->comps[0].template_root_node = UINT32_MAX;
    LNV_REQUIRE(lnvl_binary_encode(doc, true, al, &bin, &bin_len) == LNV_OK);
    LNV_CHECK_EQ_INT(lnvl_binary_decode(bin, bin_len, al, &dec, err_buf, sizeof(err_buf)), LNV_ERR_INVALID_DATA);
    LNV_CHECK(dec == NULL);
    lnv_free(al, bin, bin_len, 1u);
    lnvl_sema_doc_destroy(doc);
}

/* KI-121 (11#6): partial OOM in sema_analyze_component_def_ (comps grows, comp_visiting fails)
 * must not leave comp_cap > comp_visit_cap and crash on subsequent Component. */
static void test_qa_component_visiting_oom_sweep(void)
{
    static const char k_src[] =
        "--! lnvl 1\n"
        "{ Library;\n"
        "    { Component; name = \"C1\"; { Text; text = \"1\"; }; };\n"
        "    { Component; name = \"C2\"; { Text; text = \"2\"; }; };\n"
        "    { Component; name = \"C3\"; { Text; text = \"3\"; }; };\n"
        "}\n";
    const LnvAllocator *def_al = lnv_default_allocator();
    LnvlCst *cst = NULL;
    uint32_t k;

    LNV_REQUIRE(lnvl_parse(def_al, k_src, strlen(k_src), LNVL_PARSE_DEFAULT, &cst) == LNV_OK);
    for (k = 1u; k <= 80u; ++k) {
        LnvTrackingAllocator trk;
        LnvlSemaDoc *doc = NULL;
        LnvlSemaDiagList *diags = NULL;
        LnvAllocStats st;
        LnvResult r;
        LNV_REQUIRE(lnv_tracking_allocator_init(&trk, def_al) == LNV_OK);
        lnv_tracking_allocator_fail_after(&trk, k);
        r = lnvl_sema_analyze(&trk.iface, cst, NULL, &doc, &diags);
        LNV_CHECK(r == LNV_OK || r == LNV_ERR_OUT_OF_MEMORY);
        if (doc != NULL) lnvl_sema_doc_destroy(doc);
        if (diags != NULL) lnvl_sema_diag_list_destroy(diags);
        lnv_tracking_allocator_stats(&trk, &st);
        LNV_CHECK_EQ_U64(st.live_bytes, 0u);
        lnv_tracking_allocator_destroy(&trk);
        if (r == LNV_OK) break;
    }
    lnvl_cst_destroy(cst);
}

/* KI-123 (11#11): unary '-' followed by out-of-range i64 or malformed hex must not swallow the token. */
static void test_qa_bind_unary_minus_overflow_int(void)
{
    const LnvAllocator *al = lnv_default_allocator();
    LnvlBindCompileOpts opts;
    LnvlBindProg prog;
    LnvlBindError err;
    memset(&opts, 0, sizeof(opts));

    /* INT64_MIN (-9223372036854775808) remains valid. */
    memset(&prog, 0, sizeof(prog));
    LNV_CHECK_EQ_INT(lnvl_bind_compile(al, "-9223372036854775808", 20u, &opts, &prog, &err), LNV_OK);
    lnvl_bind_prog_destroy(al, &prog);

    /* Overflow integer followed by "- 1": must fall back to f64 (9223372036854775809.0),
     * NOT swallow the literal and compile "-(-1)" = +1 with f64_count == 0. */
    memset(&prog, 0, sizeof(prog));
    LNV_CHECK_EQ_INT(lnvl_bind_compile(al, "-9223372036854775809 - 1", 24u, &opts, &prog, &err), LNV_OK);
    LNV_CHECK_EQ_INT(prog.f64_count, 1u);
    if (prog.f64_count >= 1u) {
        LNV_CHECK(prog.f64_consts[0] > 9.0e18);
    }
    lnvl_bind_prog_destroy(al, &prog);

    /* Malformed hex "-0x 5": must NOT swallow "0x" and compile "-5". */
    memset(&prog, 0, sizeof(prog));
    LNV_CHECK(lnvl_bind_compile(al, "-0x 5", 5u, &opts, &prog, &err) != LNV_OK);
    lnvl_bind_prog_destroy(al, &prog);
}

/* KI-150 (28#15) & KI-151 (28#25): OOM in sema_push_val_, dataContext concat, loaded_uses,
   bracketed key unescape, and binding string unescape must return LNV_ERR_OUT_OF_MEMORY, never
   silently return LNV_OK with missing props/rules/tokens or LNV_ERR_PARSE. */
static bool qa_uses_exists_(void *user, const char *rel_path)
{
    (void)user;
    return strcmp(rel_path, "lib.lnvl") == 0;
}

static LnvResult qa_uses_read_all_(void *user, const char *rel_path, const LnvAllocator *alloc,
                                   char **out_data, size_t *out_size)
{
    static const char k_lib[] =
        "--! lnvl 1\n"
        "{ Library;\n"
        "  { Theme; name = \"QaTheme\"; base = \"dark\";\n"
        "    tokens = { [\"brand.accent\"] = \"#112233\" };\n"
        "    rules = { [\"Button.primary\"] = { [\"Grid.row\"] = 1, background = \"#3b82f6\" } };\n"
        "  };\n"
        "}\n";
    size_t len = sizeof(k_lib) - 1u;
    char *buf;
    (void)user;
    if (strcmp(rel_path, "lib.lnvl") != 0) return LNV_ERR_NOT_FOUND;
    buf = (char *)lnv_alloc(alloc, len + 1u, 1u);
    if (buf == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memcpy(buf, k_lib, len + 1u);
    *out_data = buf;
    *out_size = len;
    return LNV_OK;
}

static void test_qa_value_pool_and_unescape_oom_sweep(void)
{
    static const char k_src[] =
        "--! lnvl 1\n"
        "{ Column;\n"
        "    uses = { \"res://lib.lnvl\" };\n"
        "    dataContext = \"outer\";\n"
        "    { Grid;\n"
        "        dataContext = \"inner\";\n"
        "        { Text; [\"Grid.row\"] = 1; text = \"hello\"; opacity = 0.8; width = 120; };\n"
        "    };\n"
        "}\n";
    const LnvAllocator *def_al = lnv_default_allocator();
    LnvlCst *cst = NULL;
    LnvlSemaResResolver res;
    LnvlSemaOptions opts;
    LnvlSemaDoc *ref_doc = NULL;
    LnvlSemaDiagList *ref_diags = NULL;
    uint32_t ref_props, ref_vals, ref_tokens, ref_rules, ref_setters, ref_dc_count = 0u, i;
    int64_t k;
    bool reached_ok = false;

    memset(&res, 0, sizeof(res));
    res.exists = qa_uses_exists_;
    res.read_all = qa_uses_read_all_;
    memset(&opts, 0, sizeof(opts));
    opts.schema = lnvl_builtin_schema();
    opts.res_resolver = &res;

    LNV_REQUIRE(lnvl_parse(def_al, k_src, strlen(k_src), LNVL_PARSE_DEFAULT, &cst) == LNV_OK);
    {
        LnvResult rr = lnvl_sema_analyze(def_al, cst, &opts, &ref_doc, &ref_diags);
        if (rr != LNV_OK && ref_diags != NULL) {
            for (i = 0u; i < ref_diags->count; ++i) {
                printf("  [ref_diag %u] %s: %s\n", (unsigned)i, ref_diags->items[i].code, ref_diags->items[i].message);
            }
        }
        LNV_REQUIRE(rr == LNV_OK);
    }
    LNV_REQUIRE(ref_doc != NULL);
    ref_props = ref_doc->prop_assign_count;
    ref_vals = ref_doc->val_count;
    ref_tokens = ref_doc->theme_token_count;
    ref_rules = ref_doc->style_rule_count;
    ref_setters = ref_doc->style_setter_count;
    for (i = 0u; i < ref_doc->node_count; ++i) {
        if (ref_doc->nodes[i].data_context_str != 0u) ref_dc_count++;
    }
    LNV_REQUIRE(ref_props >= 4u && ref_vals >= 4u && ref_tokens >= 1u && ref_rules >= 1u &&
                ref_setters >= 1u && ref_dc_count >= 2u);
    lnvl_sema_doc_destroy(ref_doc);
    lnvl_sema_diag_list_destroy(ref_diags);

    for (k = 0; k < 512; ++k) {
        LnvTrackingAllocator trk;
        LnvAllocStats st;
        LnvlSemaDoc *doc = NULL;
        LnvlSemaDiagList *diags = NULL;
        LnvResult r;
        LNV_REQUIRE(lnv_tracking_allocator_init(&trk, def_al) == LNV_OK);
        lnv_tracking_allocator_fail_after(&trk, k);
        r = lnvl_sema_analyze(&trk.iface, cst, &opts, &doc, &diags);
        lnv_tracking_allocator_fail_after(&trk, -1);
        if (r == LNV_OK) {
            uint32_t dc_cnt = 0u;
            LNV_REQUIRE(doc != NULL);
            LNV_CHECK_EQ_U64(doc->prop_assign_count, ref_props);
            LNV_CHECK_EQ_U64(doc->val_count, ref_vals);
            LNV_CHECK_EQ_U64(doc->theme_token_count, ref_tokens);
            LNV_CHECK_EQ_U64(doc->style_rule_count, ref_rules);
            LNV_CHECK_EQ_U64(doc->style_setter_count, ref_setters);
            for (i = 0u; i < doc->node_count; ++i) {
                if (doc->nodes[i].data_context_str != 0u) dc_cnt++;
            }
            LNV_CHECK_EQ_U64(dc_cnt, ref_dc_count);
            reached_ok = true;
        } else {
            LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
            LNV_CHECK(doc == NULL);
        }
        if (doc != NULL) lnvl_sema_doc_destroy(doc);
        if (diags != NULL) lnvl_sema_diag_list_destroy(diags);
        lnv_tracking_allocator_stats(&trk, &st);
        LNV_CHECK_EQ_U64(st.live_bytes, 0u);
        lnv_tracking_allocator_destroy(&trk);
        if (reached_ok) break;
    }
    LNV_CHECK(reached_ok);
    lnvl_cst_destroy(cst);

    /* Part 2: lnvl_bind_compile string literal unescape OOM must return LNV_ERR_OUT_OF_MEMORY, not LNV_ERR_PARSE. */
    {
        static const char k_bind[] = "\"hello\\nworld\"";
        LnvlBindCompileOpts bopts;
        bool bind_ok = false;
        memset(&bopts, 0, sizeof(bopts));
        for (k = 0; k < 64; ++k) {
            LnvTrackingAllocator trk;
            LnvAllocStats st;
            LnvlBindProg prog;
            LnvlBindError err;
            LnvResult r;
            memset(&prog, 0, sizeof(prog));
            memset(&err, 0, sizeof(err));
            LNV_REQUIRE(lnv_tracking_allocator_init(&trk, def_al) == LNV_OK);
            lnv_tracking_allocator_fail_after(&trk, k);
            r = lnvl_bind_compile(&trk.iface, k_bind, strlen(k_bind), &bopts, &prog, &err);
            lnv_tracking_allocator_fail_after(&trk, -1);
            if (r == LNV_OK) {
                bind_ok = true;
            } else {
                LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
            }
            lnvl_bind_prog_destroy(&trk.iface, &prog);
            lnv_tracking_allocator_stats(&trk, &st);
            LNV_CHECK_EQ_U64(st.live_bytes, 0u);
            lnv_tracking_allocator_destroy(&trk);
            if (bind_ok) break;
        }
        LNV_CHECK(bind_ok);
    }
}

/* The compiler reads the days of a Calendar (RFC-0041 §6.1), and only those: any text can be the toolTip. */
static void test_date_literals(void)
{
    static const struct { const char *text; bool ok; } cases[] = {
        {"", true},           {"2026-12-25", true},        {"0001-01-01", true},  {"2024-02-29", true},  {"2026-02-29", false},
        {"2026-13-01", false}, {"2026-12-25T14:30", false}, {"14:30", false},      {"25.12.2026", false}, {" 2026-12-25", false},
        {"2026-12-25 ", false}, {"today", false},
    };
    static const char *const props[] = {"date", "minDate", "maxDate", "today", "toolTip"};
    size_t i, k, p;
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        for (k = 0u; k < sizeof(props) / sizeof(props[0]); ++k) {
            const bool ok = cases[i].ok || k == 4u;
            for (p = 0u; p < 2u; ++p) {
                char src[256];
                LnvlSemaDoc *doc = NULL;
                LnvlSemaDiagList *diags = NULL;
                LnvResult r;
                (void)snprintf(src, sizeof(src), p == 0u ? "--! lnvl 1\n{ Calendar; %s = \"%s\"; }\n"
                                                         : "--! lnvl 1\n{ Calendar; %s = bind { \"a\", fallback = \"%s\" }; }\n",
                               props[k], cases[i].text);
                r = run_sema_(src, NULL, &doc, &diags);
                if (r != (ok ? LNV_OK : LNV_ERR_PARSE)) {
                    lnv_test_failf(__FILE__, __LINE__, "%s = \"%s\", place %d: result %d", props[k], cases[i].text, (int)p, (int)r);
                }
                if (!ok) {
                    const LnvlSemaDiag *d = find_diag_code_(diags, "LNVL3003");
                    LNV_CHECK(d != NULL && strstr(d->message, props[k]) != NULL);
                }
                lnvl_sema_doc_destroy(doc);
                lnvl_sema_diag_list_destroy(diags);
            }
        }
    }
}

/* Those of a DateTimePicker can be any date or time: which one it needs depends on `parts`, which can be bound (RFC-0041 §7.1). */
static void test_date_time_literals(void)
{
    static const struct { const char *text; bool ok, day; } cases[] = {
        {"", true, true},       {"2026-12-25", true, true},        {"14:30", true, false},      {"14:30:05", true, false}, {"2026-12-25T14:30", true, false},
        {"24:00", false, false}, {"2026-12-25 14:30", false, false}, {"2026-02-30", false, false}, {"now", false, false},
    };
    static const char *const props[] = {"dateTime", "minDateTime", "maxDateTime", "today"};
    size_t i, k;
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        for (k = 0u; k < sizeof(props) / sizeof(props[0]); ++k) {
            const bool ok = k == 3u ? cases[i].day : cases[i].ok;
            char src[256];
            LnvlSemaDoc *doc = NULL;
            LnvlSemaDiagList *diags = NULL;
            LnvResult r;
            (void)snprintf(src, sizeof(src), "--! lnvl 1\n{ DateTimePicker; %s = \"%s\"; }\n", props[k], cases[i].text);
            r = run_sema_(src, NULL, &doc, &diags);
            if (r != (ok ? LNV_OK : LNV_ERR_PARSE)) lnv_test_failf(__FILE__, __LINE__, "%s = \"%s\": result %d", props[k], cases[i].text, (int)r);
            if (!ok) {
                const LnvlSemaDiag *d = find_diag_code_(diags, "LNVL3003");
                LNV_CHECK(d != NULL && strstr(d->message, props[k]) != NULL);
            }
            lnvl_sema_doc_destroy(doc);
            lnvl_sema_diag_list_destroy(diags);
        }
    }
}

/* The compiler checks a fontFeatures literal wherever one can be, with the rules that the UI has (RFC-0038 §2.2), and the
 * four properties of RFC-0038 go through a binary file. */
static void test_font_features_literals(void)
{
    static const char *const places[3][2] = { /* what is around the literal */
        {"--! lnvl 1\n{ Text; text = \"x\"; fontFeatures = \"", "\"; }\n"},
        {"--! lnvl 1\n{ Text; text = \"x\"; fontFeatures = bind { \"a\", fallback = \"", "\" }; }\n"},
        {"--! lnvl 1\n{ Column; style = style { fontFeatures = \"", "\"; }; }\n"},
    };
    size_t i, k;
    for (i = 0u; i < LNV_FONT_FEATURES_CASE_COUNT_; ++i) {
        const LnvFontFeaturesCase_ *c = &lnv_font_features_cases_[i];
        char esc[256], src[512];
        size_t n = 0u;
        const char *p;
        for (p = c->text; *p != '\0'; ++p) {
            if (*p == '"') { esc[n++] = '\\'; esc[n++] = '"'; }
            else if (*p == '\t') { esc[n++] = '\\'; esc[n++] = 't'; }
            else esc[n++] = *p;
        }
        esc[n] = '\0';
        for (k = 0u; k < 3u; ++k) {
            LnvlSemaDoc *doc = NULL;
            LnvlSemaDiagList *diags = NULL;
            LnvResult r;
            (void)snprintf(src, sizeof(src), "%s%s%s", places[k][0], esc, places[k][1]);
            r = run_sema_(src, NULL, &doc, &diags);
            if (r != (c->count < 0 ? LNV_ERR_PARSE : LNV_OK)) {
                lnv_test_failf(__FILE__, __LINE__, "place %d, \"%s\": result %d", (int)k, c->text, (int)r);
            }
            if (c->count < 0) {
                const LnvlSemaDiag *d = find_diag_code_(diags, "LNVL3003");
                LNV_CHECK(d != NULL && strstr(d->message, "fontFeatures") != NULL);
            }
            lnvl_sema_doc_destroy(doc);
            lnvl_sema_diag_list_destroy(diags);
        }
    }
    {
        static const char *const bad[] = {
            "--! lnvl 1\n{ Text; letterSpacing = 101; }\n", "--! lnvl 1\n{ Text; letterSpacing = -100.5; }\n",
            "--! lnvl 1\n{ Text; minFontSize = 0; }\n", "--! lnvl 1\n{ Text; fitMode = \"height\"; }\n",
            "--! lnvl 1\n{ Button; fitMode = \"width\"; }\n",
        };
        static const char good[] = "--! lnvl 1\n{ Text; text = \"x\"; letterSpacing = -100; fontFeatures = \"tnum\";"
                                   " fitMode = \"width\"; minFontSize = 1; }\n";
        LnvlSemaDoc *doc = NULL, *back = NULL;
        LnvlSemaDiagList *diags = NULL;
        uint8_t *bytes = NULL;
        size_t len = 0u;
        char err_msg[256];
        for (i = 0u; i < sizeof(bad) / sizeof(bad[0]); ++i) {
            LNV_CHECK_EQ_INT(run_sema_(bad[i], NULL, &doc, &diags), LNV_ERR_PARSE);
            lnvl_sema_diag_list_destroy(diags);
        }
        LNV_REQUIRE(run_sema_(good, NULL, &doc, &diags) == LNV_OK);
        LNV_CHECK_EQ_U64(diags->warning_count, 0u);
        lnvl_sema_diag_list_destroy(diags);
        LNV_CHECK_OK(lnvl_binary_encode(doc, false, lnv_default_allocator(), &bytes, &len));
        LNV_CHECK_OK(lnvl_binary_decode(bytes, len, lnv_default_allocator(), &back, err_msg, sizeof(err_msg)));
        LNV_REQUIRE(back != NULL);
        LNV_CHECK_EQ_U64(back->prop_assign_count, doc->prop_assign_count);
        LNV_CHECK_EQ_U64(back->prop_assign_count, 5u);
        lnvl_sema_doc_destroy(back);
        lnvl_sema_doc_destroy(doc);
        lnv_free(lnv_default_allocator(), bytes, len, 1u);
    }
}

/* ==== Shadows & Filters (T6-FX-10a, RFC-0029 §6.4.6) ========================================= */

static const char k_fx_all_[] =
    "--! lnvl 1\n"
    "{ Panel;\n"
    "  boxShadow = { { y = 4, blur = 12, color = \"#00000066\" },\n"
    "                { x = -1, y = 1.5, blur = 0, spread = -2, color = { 255, 254, 253, 34 }, inset = true } };\n"
    "  backdropFilter = { { type = \"blur\", sigma = 20 }, { amount = 1.3, type = \"saturate\" } };\n"
    "  filter = { { type = \"brightness\", amount = 0.5 }, { type = \"contrast\", amount = 2 },\n"
    "    { type = \"matrix\", m = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, -20 } },\n"
    "    { type = \"dropShadow\", x = 1, y = 2, sigma = 3, spread = 4, color = \"#01020304\", intensity = 5 },\n"
    "    { type = \"innerShadow\", color = \"#FFF\" },\n"
    "    { type = \"outline\", outer = 1, inner = 2, color = \"#FF0000\" },\n"
    "    { type = \"noise\", amount = 1, size = 2, seed = 4294967295, color = true }, { type = \"noise\", amount = 0 },\n"
    "    { type = \"bloom\", radius = 12 },\n"
    "    { type = \"bloom\", tint = \"#0A141E28\", softKnee = 0.25, threshold = 0.75, intensity = 3, radius = 0.5 } };\n"
    "  { Panel; boxShadow = {}; filter = { }; backdropFilter = nil; };\n"
    "}\n";

static void check_effects_(const LnvlSemaDoc *doc)
{
    const LnvlSemaEffect *e = doc->effects;
    uint32_t i, shadows = 0u, filters = 0u, empty = 0u;
    LNV_REQUIRE(doc->effect_count == 14u);
    for (i = 0u; i < doc->val_count; i++) {
        const LnvlSemaVal *v = &doc->vals[i];
        if (v->kind != LNVL_VALP_SHADOWS && v->kind != LNVL_VALP_FILTERS) continue;
        LNV_CHECK(v->u.list.start + v->u.list.count <= doc->effect_count);
        if (v->u.list.count == 0u) empty++;
        else if (v->kind == LNVL_VALP_SHADOWS) shadows += v->u.list.count;
        else filters += v->u.list.count;
    }
    LNV_CHECK_EQ_INT(shadows, 2u);
    LNV_CHECK_EQ_INT(filters, 12u);
    LNV_CHECK_EQ_INT(empty, 2u);
    LNV_CHECK(e[0].type == LNVL_EFFECT_SHADOW && e[0].num[0] == 0.0f && e[0].num[1] == 4.0f && e[0].num[2] == 12.0f &&
              e[0].num[3] == 0.0f && e[0].rgba[3] == 0x66u && e[0].on == 0u);
    LNV_CHECK(e[1].num[0] == -1.0f && e[1].num[1] == 1.5f && e[1].num[3] == -2.0f && e[1].on == 1u &&
              e[1].rgba[0] == 255u && e[1].rgba[1] == 254u && e[1].rgba[2] == 253u && e[1].rgba[3] == 34u);
    LNV_CHECK(e[2].type == LNVL_EFFECT_BLUR && e[2].num[0] == 20.0f);
    LNV_CHECK(e[3].type == LNVL_EFFECT_SATURATE && e[3].num[0] == 1.3f);
    LNV_CHECK(e[4].type == LNVL_EFFECT_BRIGHTNESS && e[4].num[0] == 0.5f);
    LNV_CHECK(e[5].type == LNVL_EFFECT_CONTRAST && e[5].num[0] == 2.0f);
    LNV_CHECK(e[6].type == LNVL_EFFECT_MATRIX);
    for (i = 0u; i < 19u; i++) LNV_CHECK_NEAR(e[6].num[i], (float)i + 1.0f, 0.0f);
    LNV_CHECK_NEAR(e[6].num[19], -20.0f, 0.0f);
    LNV_CHECK(e[7].type == LNVL_EFFECT_DROP_SHADOW && e[7].num[0] == 1.0f && e[7].num[1] == 2.0f && e[7].num[2] == 3.0f &&
              e[7].num[3] == 4.0f && e[7].num[4] == 5.0f && e[7].rgba[0] == 1u && e[7].rgba[3] == 4u);
    LNV_CHECK(e[8].type == LNVL_EFFECT_INNER_SHADOW && e[8].num[2] == 0.0f && e[8].num[4] == 1.0f && e[8].rgba[3] == 255u);
    LNV_CHECK(e[9].type == LNVL_EFFECT_OUTLINE && e[9].num[0] == 1.0f && e[9].num[1] == 2.0f && e[9].rgba[0] == 255u);
    LNV_CHECK(e[10].type == LNVL_EFFECT_NOISE && e[10].num[0] == 1.0f && e[10].num[1] == 2.0f &&
              e[10].seed == UINT32_MAX && e[10].on == 1u);
    LNV_CHECK(e[11].num[0] == 0.0f && e[11].num[1] == 1.0f && e[11].seed == 0u && e[11].on == 0u);
    LNV_CHECK(e[12].type == LNVL_EFFECT_BLOOM && e[12].num[0] == 12.0f && e[12].num[1] == 1.0f && e[12].num[2] == 0.0f &&
              e[12].num[3] == 0.5f && e[12].rgba[0] == 255u && e[12].rgba[1] == 255u && e[12].rgba[2] == 255u && e[12].rgba[3] == 255u);
    LNV_CHECK(e[13].num[0] == 0.5f && e[13].num[1] == 3.0f && e[13].num[2] == 0.75f && e[13].num[3] == 0.25f &&
              e[13].rgba[0] == 10u && e[13].rgba[1] == 20u && e[13].rgba[2] == 30u && e[13].rgba[3] == 40u);
}

/* Give the file a CRC that fits, so that what comes after that check is reached. */
static void fix_crc_(uint8_t *bin, size_t len)
{
    uint32_t crc;
    memset(bin + 24, 0, 4u);
    crc = lnvl_crc32c(bin, len);
    bin[24] = (uint8_t)crc;
    bin[25] = (uint8_t)(crc >> 8);
    bin[26] = (uint8_t)(crc >> 16);
    bin[27] = (uint8_t)(crc >> 24);
}

static void test_effects_literals(void)
{
    static const struct {
        const char *field;
        const char *code;
        const char *text;     /* in the message */
        const char *where;    /* what the message is about; NULL: do not care */
    } bad[] = {
        {"boxShadow = { { y = 4, colour = \"#000\" } }", "LNVL3002", "colour", "colour = \"#000\""},
        {"boxShadow = { { type = \"blur\", color = \"#000\" } }", "LNVL3002", "type", NULL},
        {"boxShadow = { { [\"y\"] = 4, color = \"#000\" } }", "LNVL3002", "y", NULL},
        {"boxShadow = { { y = 4, color = \"#000\", y = 5 } }", "LNVL3006", "duplicate key 'y'", "y = 5"},
        {"boxShadow = { { y = 4 } }", "LNVL3003", "needs 'color'", "{ y = 4 }"},
        {"boxShadow = { { y = \"4\", color = \"#000\" } }", "LNVL3003", "'y'", "\"4\""},
        {"boxShadow = { { blur = -1, color = \"#000\" } }", "LNVL3004", "'blur'", NULL},
        {"boxShadow = { { x = 1e39, color = \"#000\" } }", "LNVL3004", "'x'", NULL},
        {"boxShadow = { { color = \"#0000000\" } }", "LNVL3003", "'color'", "\"#0000000\""},
        {"boxShadow = { { color = \"#000\", inset = 1 } }", "LNVL3003", "'inset'", "1"},
        {"boxShadow = { { 4, color = \"#000\" } }", "LNVL3003", "key = value", "4"},
        {"boxShadow = { y = 4, color = \"#000\" }", "LNVL3003", "list of shadows", "y = 4"},
        {"boxShadow = { \"#000\" }", "LNVL3003", "a shadow is a table", "\"#000\""},
        {"boxShadow = 4", "LNVL3003", "list of shadows", "4"},
        {"boxShadow = bind \"x\"", "LNVL3003", "cannot use bind", NULL},
        {"boxShadow = theme \"color.accent\"", "LNVL3003", "Color", NULL},
        {"filter = { { sigma = 4 } }", "LNVL3003", "needs a 'type'", "{ sigma = 4 }"},
        {"filter = { { type = \"blurr\", sigma = 4 } }", "LNVL3005", "blurr", "\"blurr\""},
        {"filter = { { type = 1, sigma = 4 } }", "LNVL3003", "String", "1"},
        {"filter = { { type = \"blur\", type = \"blur\", sigma = 4 } }", "LNVL3006", "type", NULL},
        {"filter = { { type = \"blur\" } }", "LNVL3003", "needs 'sigma'", NULL},
        {"filter = { { type = \"blur\", sigma = 4, amount = 1 } }", "LNVL3002", "amount", "amount = 1"},
        {"filter = { { type = \"blur\", sigma = -4 } }", "LNVL3004", "'sigma'", NULL},
        {"filter = { { type = \"saturate\", amount = -0.1 } }", "LNVL3004", "'amount'", NULL},
        {"filter = { { type = \"noise\", amount = 1.5 } }", "LNVL3004", "'amount'", NULL},
        {"filter = { { type = \"noise\", amount = 1, seed = -1 } }", "LNVL3004", "'seed'", "-1"},
        {"filter = { { type = \"noise\", amount = 1, seed = 4294967296 } }", "LNVL3004", "'seed'", NULL},
        {"filter = { { type = \"noise\", amount = 1, seed = 1.5 } }", "LNVL3003", "'seed'", "1.5"},
        {"filter = { { type = \"bloom\", intensity = 1 } }", "LNVL3003", "needs 'radius'", NULL},
        {"filter = { { type = \"bloom\", radius = -1 } }", "LNVL3004", "'radius'", NULL},
        {"filter = { { type = \"bloom\", radius = 1, intensity = -1 } }", "LNVL3004", "'intensity'", NULL},
        {"filter = { { type = \"bloom\", radius = 1, threshold = 1.5 } }", "LNVL3004", "'threshold'", NULL},
        {"filter = { { type = \"bloom\", radius = 1, softKnee = -0.5 } }", "LNVL3004", "'softKnee'", NULL},
        {"filter = { { type = \"bloom\", radius = 1, soft_knee = 0.5 } }", "LNVL3002", "soft_knee", NULL},
        {"filter = { { type = \"bloom\", radius = 1, tint = 4 } }", "LNVL3003", "'tint'", "4"},
        {"filter = { { type = \"bloom\", radius = 1, color = \"#FFF\" } }", "LNVL3002", "color", NULL},
        {"filter = { { type = \"outline\", outer = -1, color = \"#000\" } }", "LNVL3004", "'outer'", NULL},
        {"filter = { { type = \"matrix\", m = { 1, 2, 3 } } }", "LNVL3003", "20 numbers", "{ 1, 2, 3 }"},
        {"filter = { { type = \"matrix\" } }", "LNVL3003", "needs 'm'", NULL},
        {"filter = { { type = \"dropShadow\", sigma = 1 } }", "LNVL3003", "needs 'color'", NULL},
        {"backdropFilter = { type = \"blur\", sigma = 4 }", "LNVL3003", "list of filters", NULL},
        {"backdropFilter = \"blur\"", "LNVL3003", "list of filters", "\"blur\""},
    };
    const LnvAllocator *al = lnv_default_allocator();
    LnvlSemaDoc *doc = NULL, *back = NULL;
    LnvlSemaDiagList *diags = NULL;
    uint8_t *bin = NULL, *again = NULL;
    size_t len = 0u, again_len = 0u, i;
    char err[128], src[1024];

    LNV_REQUIRE(run_sema_(k_fx_all_, NULL, &doc, &diags) == LNV_OK);
    LNV_CHECK_EQ_INT(diags->count, 0u);
    lnvl_sema_diag_list_destroy(diags);
    check_effects_(doc);

    /* Through the binary format and back; writing it once more gives the same bytes. */
    LNV_CHECK_OK(lnvl_binary_encode(doc, false, al, &bin, &len));
    LNV_REQUIRE(lnvl_binary_decode(bin, len, al, &back, err, sizeof(err)) == LNV_OK);
    check_effects_(back);
    LNV_CHECK_OK(lnvl_binary_encode(back, false, al, &again, &again_len));
    LNV_CHECK(again_len == len && memcmp(again, bin, len) == 0);
    lnvl_sema_doc_destroy(back);
    lnv_free(al, again, again_len, 1u);

    /* A file with one value changed at a time to what no text can say. */
    {
        LnvlSemaEffect keep;
        uint32_t k, v;
        const struct { uint32_t effect, num; float value; } nums[] = {
            {0u, 0u, (float)NAN}, {0u, 2u, -1.0f}, {2u, 0u, (float)INFINITY}, {3u, 0u, -1.0f}, {6u, 19u, (float)NAN},
            {7u, 2u, -0.5f}, {7u, 4u, -1.0f}, {9u, 1u, -1.0f}, {10u, 0u, 1.5f}, {10u, 1u, -1.0f},
            {12u, 0u, -1.0f}, {12u, 1u, (float)NAN}, {13u, 2u, 1.5f}, {13u, 3u, -0.5f},
        };
        for (k = 0u; k < 17u; k++) {
            uint8_t *bytes = NULL;
            size_t n = 0u;
            uint32_t shadows = UINT32_MAX;
            for (v = 0u; v < doc->val_count && shadows == UINT32_MAX; v++) {
                if (doc->vals[v].kind == LNVL_VALP_SHADOWS && doc->vals[v].u.list.count == 2u) shadows = v;
            }
            LNV_REQUIRE(shadows != UINT32_MAX);
            keep = doc->effects[k < 14u ? nums[k].effect : 1u];
            if (k < 14u) doc->effects[nums[k].effect].num[nums[k].num] = nums[k].value;
            if (k == 14u) doc->effects[1].on = 2u;
            if (k == 15u) doc->vals[shadows].kind = LNVL_VALP_FILTERS;      /* shadows where filters should be */
            if (k == 16u) doc->effects[1].on = 0u;                          /* still fine */
            LNV_CHECK_OK(lnvl_binary_encode(doc, false, al, &bytes, &n));
            back = NULL;
            if (lnvl_binary_decode(bytes, n, al, &back, err, sizeof(err)) != (k == 16u ? LNV_OK : LNV_ERR_INVALID_DATA)) {
                lnv_test_failf(__FILE__, __LINE__, "case %u", (unsigned)k);
            }
            lnvl_sema_doc_destroy(back);
            lnv_free(al, bytes, n, 1u);
            doc->effects[k < 14u ? nums[k].effect : 1u] = keep;
            doc->vals[shadows].kind = LNVL_VALP_SHADOWS;
            doc->vals[shadows].u.list.count = 2u;
        }
    }

    /* Each byte of it wrong once: rejected or read as something else, but never a crash. */
    for (i = 28u; i < len; i++) {
        const uint8_t was = bin[i];
        back = NULL;
        bin[i] = (uint8_t)(was ^ 0x9Bu);
        fix_crc_(bin, len);
        (void)lnvl_binary_decode(bin, len, al, &back, err, sizeof(err));
        lnvl_sema_doc_destroy(back);
        bin[i] = was;
    }
    lnv_free(al, bin, len, 1u);
    lnvl_sema_doc_destroy(doc);

    /* What is wrong, and where. */
    for (i = 0u; i < sizeof(bad) / sizeof(bad[0]); i++) {
        const LnvlSemaDiag *d;
        (void)snprintf(src, sizeof(src), "--! lnvl 1\n{ Panel; %s; }\n", bad[i].field);
        doc = NULL;
        diags = NULL;
        LNV_CHECK_EQ_INT(run_sema_(src, NULL, &doc, &diags), LNV_ERR_PARSE);
        d = find_diag_code_(diags, bad[i].code);
        if (d == NULL || strstr(d->message, bad[i].text) == NULL || diags->error_count != 1u) {
            lnv_test_failf(__FILE__, __LINE__, "%s: %s %s", bad[i].field, diags->count > 0u ? diags->items[0].code : "-",
                           diags->count > 0u ? diags->items[0].message : "no message");
        } else if (bad[i].where != NULL &&
                   (d->length != strlen(bad[i].where) || memcmp(src + d->offset, bad[i].where, d->length) != 0)) {
            lnv_test_failf(__FILE__, __LINE__, "%s: message at '%.*s'", bad[i].field, (int)d->length, src + d->offset);
        }
        lnvl_sema_doc_destroy(doc);
        lnvl_sema_diag_list_destroy(diags);
    }

    /* The most that fits, and one more. */
    for (i = 0u; i < 4u; i++) {
        const bool filters = i >= 2u;
        const uint32_t count = (filters ? 16u : 8u) + (uint32_t)(i & 1u);
        size_t n = (size_t)snprintf(src, sizeof(src), "--! lnvl 1\n{ Panel; %s = {", filters ? "filter" : "boxShadow");
        uint32_t k;
        for (k = 0u; k < count; k++) {
            const int w = snprintf(src + n, sizeof(src) - n, "%s", filters ? " { type = \"blur\", sigma = 1 }," : " { color = \"#000\" },");
            LNV_REQUIRE(w > 0 && (size_t)w < sizeof(src) - n);
            n += (size_t)w;
        }
        (void)snprintf(src + n, sizeof(src) - n, " }; }\n");
        doc = NULL;
        diags = NULL;
        LNV_CHECK_EQ_INT(run_sema_(src, NULL, &doc, &diags), (i & 1u) != 0u ? LNV_ERR_PARSE : LNV_OK);
        LNV_CHECK_EQ_INT(has_diag_code_(diags, "LNVL3004"), (i & 1u) != 0u);
        lnvl_sema_doc_destroy(doc);
        lnvl_sema_diag_list_destroy(diags);
        if ((i & 1u) == 0u) {
            /* As much in a file; and one more there, borrowed from the next value. */
            (void)snprintf(src + n, sizeof(src) - n, filters ? " }; { Panel; filter = { { type = \"blur\", sigma = 2 } }; }; }\n"
                                                             : " }; { Panel; boxShadow = { { color = \"#FFF\" } }; }; }\n");
            LNV_REQUIRE(run_sema_(src, NULL, &doc, NULL) == LNV_OK);
            LNV_REQUIRE(doc->effect_count == count + 1u);
            for (k = 0u; k < 2u; k++) {
                uint32_t v;
                for (v = 0u; v < doc->val_count; v++) {
                    if (doc->vals[v].kind >= LNVL_VALP_SHADOWS && doc->vals[v].u.list.count == count) doc->vals[v].u.list.count += k;
                }
                back = NULL;
                LNV_CHECK_OK(lnvl_binary_encode(doc, false, al, &bin, &len));
                LNV_CHECK_EQ_INT(lnvl_binary_decode(bin, len, al, &back, err, sizeof(err)), k == 0u ? LNV_OK : LNV_ERR_INVALID_DATA);
                lnvl_sema_doc_destroy(back);
                lnv_free(al, bin, len, 1u);
            }
            lnvl_sema_doc_destroy(doc);
        }
    }

    /* Tokens of a theme that have never been heard of get their type from the value. */
    LNV_REQUIRE(run_sema_("--! lnvl 1\n{ Theme; name = \"T\"; tokens = {"
                          " [\"my.shadow\"] = { { y = 1, color = \"#000\" } }, [\"my.glass\"] = { { sigma = 1, type = \"blur\" } },"
                          " [\"my.color\"] = { 1, 2, 3 } };"
                          " rules = { [\"Panel\"] = { boxShadow = theme \"my.shadow\", filter = theme \"my.glass\" } }; }\n",
                          NULL, &doc, &diags) == LNV_OK);
    LNV_REQUIRE(doc->theme_token_count == 3u);
    LNV_CHECK_EQ_INT(doc->theme_tokens[0].vtype, LNVL_VTYPE_SHADOWS);
    LNV_CHECK_EQ_INT(doc->theme_tokens[1].vtype, LNVL_VTYPE_FILTERS);
    LNV_CHECK_EQ_INT(doc->theme_tokens[2].vtype, LNVL_VTYPE_COLOR);
    lnvl_sema_diag_list_destroy(diags);
    lnvl_sema_doc_destroy(doc);
}

/* Fails one allocation and lets the ones after it through, so that a failure that nobody looked at shows. */
typedef struct FailOne_ {
    const LnvAllocator *inner;
    uint32_t left;
    bool     hit;
} FailOne_;

static bool fail_now_(FailOne_ *f)
{
    if (f->hit || f->left-- > 0u) return false;
    f->hit = true;
    return true;
}

static void *fail_one_alloc_(void *user, size_t size, size_t align)
{
    FailOne_ *f = (FailOne_ *)user;
    return fail_now_(f) ? NULL : f->inner->alloc(f->inner->user, size, align);
}

static void *fail_one_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    FailOne_ *f = (FailOne_ *)user;
    return fail_now_(f) ? NULL : f->inner->realloc(f->inner->user, ptr, old_size, new_size, align);
}

static void fail_one_free_(void *user, void *ptr, size_t size, size_t align)
{
    FailOne_ *f = (FailOne_ *)user;
    f->inner->free(f->inner->user, ptr, size, align);
}

/* Compile, write and read `src` with each allocation failing once. */
static void oom_sweep_(const char *src, void (*check)(const LnvlSemaDoc *doc))
{
    LnvTrackingAllocator tr;
    LnvlCst *cst = NULL;
    uint32_t k;
    bool done = false;
    LNV_REQUIRE(lnvl_parse(lnv_default_allocator(), src, strlen(src), LNVL_PARSE_DEFAULT, &cst) == LNV_OK);
    for (k = 0u; k < 400u && !done; k++) {
        LnvlSemaDoc *doc = NULL, *back = NULL;
        LnvlSemaDiagList *diags = NULL;
        LnvAllocStats st;
        LnvAllocator al = lnv_allocator_init();
        FailOne_ fail;
        uint8_t *bin = NULL;
        size_t len = 0u;
        char err[128];
        LnvResult r;
        lnv_tracking_allocator_init(&tr, lnv_default_allocator());
        fail.inner = &tr.iface;
        fail.left = k;
        fail.hit = false;
        al.alloc = fail_one_alloc_;
        al.realloc = fail_one_realloc_;
        al.free = fail_one_free_;
        al.user = &fail;
        r = lnvl_sema_analyze(&al, cst, NULL, &doc, &diags);
        if (r == LNV_OK) r = lnvl_binary_encode(doc, true, &al, &bin, &len);
        if (r == LNV_OK) r = lnvl_binary_decode(bin, len, &al, &back, err, sizeof(err));
        done = !fail.hit;
        fail.hit = true;
        if (r == LNV_OK) check(back);
        else LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
        lnvl_sema_doc_destroy(back);
        lnvl_sema_doc_destroy(doc);
        lnvl_sema_diag_list_destroy(diags);
        if (bin != NULL) lnv_free(&al, bin, len, 1u);
        lnv_tracking_allocator_stats(&tr, &st);
        LNV_CHECK_EQ_U64(st.live_count, 0u);
        lnv_tracking_allocator_destroy(&tr);
    }
    LNV_CHECK(done);
    lnvl_cst_destroy(cst);
}

static void test_effects_oom(void) { oom_sweep_(k_fx_all_, check_effects_); }

/* ==== Colors beyond sRGB (RFC-0055 §4.6) ==================================================== */

static bool near_f_(float a, float b) { return fabsf(a - b) <= 1e-6f * (1.0f + fabsf(b)); }

/* What `v` says: the color and the nearest one of sRGB. */
static bool is_wide_(const LnvlSemaVal *v, LnvColor c)
{
    const LnvColor8 n = lnv_color_fit_srgb8(c);
    const float *lin = v->u.wide.lin;
    const uint8_t *px = v->u.wide.rgba;
    if (v->kind == LNVL_VALP_BRUSH) {
        if (!v->u.brush.wide || v->u.brush.brush_type != 0u) return false;
        return near_f_(v->u.brush.p0[0], c.r) && near_f_(v->u.brush.p0[1], c.g) && near_f_(v->u.brush.p1[0], c.b) &&
               near_f_(v->u.brush.p1[1], c.a) && memcmp(v->u.brush.rgba, &n, 4u) == 0;
    }
    return v->kind == LNVL_VALP_COLOR_WIDE && near_f_(lin[0], c.r) && near_f_(lin[1], c.g) && near_f_(lin[2], c.b) && near_f_(lin[3], c.a) &&
           memcmp(px, &n, 4u) == 0;
}

static LnvColor lch_(float l, float c, float h, float a)
{
    LnvOklch o;
    o.L = l;
    o.C = c;
    o.h_deg = h;
    o.alpha = a;
    return lnv_oklch_to_linear(o);
}

/* The values of k_wide_all_, in a document that was compiled or read. */
static void check_wide_(const LnvlSemaDoc *doc)
{
    static const float offs[3] = {0.0f, 0.25f, 1.0f};
    const LnvColor stops[3] = {lnv_color_p3(1.0f, 0.0f, 0.0f, 1.0f), lnv_color8_to_linear(lnv_color8(10, 20, 30, 40)),
                               lch_(0.72f, 0.3f, 145.0f, 0.5f)};
    uint32_t i, k, solid = 0u, wide = 0u, gradients = 0u, plain = 0u;
    for (i = 0u; i < doc->val_count; i++) {
        const LnvlSemaVal *v = &doc->vals[i];
        if (v->kind == LNVL_VALP_COLOR_WIDE) {
            wide++;
            LNV_CHECK(is_wide_(v, lch_(0.7f, 0.3f, 30.0f, 0.25f)));
        } else if (v->kind == LNVL_VALP_BRUSH && v->u.brush.brush_type == 0u) {
            solid++;
            LNV_CHECK(is_wide_(v, lnv_color_p3(1.0f, 0.45f, 0.1f, 1.0f)));
        } else if (v->kind == LNVL_VALP_BRUSH && v->u.brush.wide) {
            gradients++;
            LNV_REQUIRE(v->u.brush.stop_count == 3u && v->u.brush.stop_start + 3u <= doc->wide_stop_count);
            LNV_CHECK(v->u.brush.brush_type == 1u && v->u.brush.spread == 2u && v->u.brush.p0[0] == 0.5f && v->u.brush.p1[1] == 1.0f);
            for (k = 0u; k < 3u; k++) {
                const LnvlSemaWideStop *w = &doc->wide_stops[v->u.brush.stop_start + k];
                const LnvColor8 n = lnv_color_fit_srgb8(stops[k]);
                LNV_CHECK(w->stop.offset == offs[k] && memcmp(w->stop.rgba, &n, 4u) == 0);
                LNV_CHECK(near_f_(w->lin[0], stops[k].r) && near_f_(w->lin[1], stops[k].g) && near_f_(w->lin[2], stops[k].b) &&
                          near_f_(w->lin[3], stops[k].a));
            }
        } else if (v->kind == LNVL_VALP_BRUSH) {
            plain++;
            LNV_CHECK(v->u.brush.brush_type == 2u && v->u.brush.stop_count == 2u && doc->grad_stop_count == 2u);
        }
    }
    LNV_CHECK(solid == 1u && wide == 1u && gradients == 1u && plain == 1u);
}

static const char k_wide_all_[] =
    "--! lnvl 1\n"
    "{ Column; background = \"color(display-p3 1 0.45 0.1)\"; foreground = \"oklch(0.7 0.3 30 / 0.25)\";\n"
    "  { Panel; background = { type = \"linear\", from = { 0.5, 0 }, to = { 0, 1 }, spread = \"reflect\",\n"
    "      stops = { { 0, \"color(display-p3 1 0 0)\" }, { 0.25, \"#0A141E28\" }, { 1, \"oklch(0.72 0.3 145 / 0.5)\" } } }; };\n"
    "  { Panel; background = { type = \"radial\", stops = { { 0, \"oklch(0.5 0.05 200)\" }, { 1, \"#FFF\" } } }; };\n"
    "}\n";

static void test_wide_colors(void)
{
    static const struct { const char *text; bool wide; bool is_lch; float v[4]; } good[] = {
        {"color(display-p3 1 0.45 0.1)", true, false, {1.0f, 0.45f, 0.1f, 1.0f}},
        {"color(display-p3 1 0.45 0.1 / 0.5)", true, false, {1.0f, 0.45f, 0.1f, 0.5f}},
        {"color(display-p3   0  1\t0/.25 )", true, false, {0.0f, 1.0f, 0.0f, 0.25f}},
        {"color(display-p3 -0.1 0 0)", true, false, {-0.1f, 0.0f, 0.0f, 1.0f}},
        {"color(display-p3 2 2 2)", true, false, {2.0f, 2.0f, 2.0f, 1.0f}},          /* brighter than white */
        {"color(display-p3 0.9 0 0.9)", true, false, {0.9f, 0.0f, 0.9f, 1.0f}},      /* only its green is outside */
        {"oklch(0.72 0.3 145)", true, true, {0.72f, 0.3f, 145.0f, 1.0f}},
        {"oklch( 7.2e-1 0.3 -215 / 0 )", true, true, {0.72f, 0.3f, 145.0f, 0.0f}},
        {"oklch(1.5 0 0)", true, true, {1.5f, 0.0f, 0.0f, 1.0f}},
        {"color(display-p3 1 1 1)", false, false, {1.0f, 1.0f, 1.0f, 1.0f}},
        {"color(display-p3 1.001 1.001 1.001)", false, false, {1.001f, 1.001f, 1.001f, 1.0f}},   /* less than half a step more */
        {"color(display-p3 0 0 0 / 1)", false, false, {0.0f, 0.0f, 0.0f, 1.0f}},
        {"color(display-p3 0.5 0.4 0.3 / 0.5)", false, false, {0.5f, 0.4f, 0.3f, 0.5f}},
        {"oklch(1 0 0)", false, true, {1.0f, 0.0f, 0.0f, 1.0f}},
        {"oklch(0.5 0.05 200 / 0.2)", false, true, {0.5f, 0.05f, 200.0f, 0.2f}},
    };
    static const char *const bad[] = {
        "color(display-p3 1 0.4)", "color(display-p3 1 0 0 1)", "color(display-p3 1 0 0 / 2)", "color(display-p3 1 0 0 / -0.1)",
        "color(display-p3 1 0 0 /)", "color(display-p3 1 0 0 / 1 / 1)", "color(display-p3 1, 0, 0)", "color(display-p3 100% 0 0)",
        "color(display-p3 none 0 0)", "color(display-p3 nan 0 0)", "color(display-p3 inf 0 0)", "color(display-p3 1e39 0 0)",
        "color(display-p3 1 0 0", "color(display-p3 1 0 0))", "color(display-p3 1 0 0) ", " color(display-p3 1 0 0)", "color(display-p3 )",
        "color(display-p31 0 0)", "color(display-p3", "color(srgb 1 0 0)", "color(rec2020 1 0 0)", "COLOR(display-p3 1 0 0)",
        "oklch()", "oklch(", "oklch(0.5)", "oklch(0.5 0.1)", "oklch(0.5 0.1 30deg)", "oklch(50% 0.1 30)", "oklch(-0.1 0 0)", "oklch(0.5 -0.1 0)",
        "oklch(1e30 0 0)", "oklch(1001 0 0)", "color(display-p3 0 0 -1e30)", "oklch (0.5 0.1 30)", "oklch(0.5 0.1 0000000000000000000000000000000000000000000000000000000000000000001)",
        "oklab(0.5 0.1 0.1)", "rgb(1 2 3)", "red",
    };
    const LnvAllocator *al = lnv_default_allocator();
    LnvlSemaDoc *doc = NULL, *back = NULL;
    LnvlSemaDiagList *diags = NULL;
    uint8_t *bin = NULL, *again = NULL;
    size_t len = 0u, again_len = 0u, i;
    uint32_t k;
    char err[128], src[512];

    for (i = 0u; i < sizeof(good) / sizeof(good[0]); i++) {
        const float *f = good[i].v;
        const LnvColor c = good[i].is_lch ? lch_(f[0], f[1], f[2], f[3]) : lnv_color_p3(f[0], f[1], f[2], f[3]);
        const LnvColor8 n = lnv_color_fit_srgb8(c);
        uint8_t px[4];
        uint32_t found = 0u;
        (void)snprintf(src, sizeof(src), "--! lnvl 1\n{ Panel; background = \"%s\"; foreground = '%s';\n"
                       "  boxShadow = { { color = \"%s\" } }; }\n", good[i].text, good[i].text, good[i].text);
        doc = NULL;
        diags = NULL;
        if (run_sema_(src, NULL, &doc, &diags) != LNV_OK) {
            lnv_test_failf(__FILE__, __LINE__, "%s: %s", good[i].text, diags != NULL && diags->count > 0u ? diags->items[0].message : "no message");
            lnvl_sema_diag_list_destroy(diags);
            continue;
        }
        for (k = 0u; k < doc->val_count; k++) {
            const LnvlSemaVal *v = &doc->vals[k];
            if (v->kind == LNVL_VALP_COLOR_WIDE || (v->kind == LNVL_VALP_BRUSH && v->u.brush.wide)) {
                found++;
                if (!good[i].wide || !is_wide_(v, c)) lnv_test_failf(__FILE__, __LINE__, "%s: value %u", good[i].text, (unsigned)k);
            } else if (v->kind == LNVL_VALP_COLOR || v->kind == LNVL_VALP_BRUSH) {
                found++;
                if (good[i].wide || memcmp(v->kind == LNVL_VALP_COLOR ? v->u.rgba : v->u.brush.rgba, &n, 4u) != 0) {
                    lnv_test_failf(__FILE__, __LINE__, "%s: value %u", good[i].text, (unsigned)k);
                }
            }
        }
        LNV_CHECK_EQ_INT(found, 2u);
        LNV_CHECK(doc->effect_count == 1u && memcmp(doc->effects[0].rgba, &n, 4u) == 0);   /* a shadow: the nearest */
        LNV_CHECK_OK(lnvl_binary_encode(doc, false, al, &bin, &len));
        LNV_CHECK_EQ_INT(bin[4], good[i].wide ? 2 : 1);     /* only a file that needs it asks for a reader that knows it */
        LNV_CHECK_EQ_INT(bin[5], 0);
        lnv_free(al, bin, len, 1u);
        LNV_CHECK(lnvl_sema_color(good[i].text, strlen(good[i].text), px) && memcmp(px, &n, 4u) == 0);
        lnvl_sema_doc_destroy(doc);
        lnvl_sema_diag_list_destroy(diags);
    }
    for (i = 0u; i < sizeof(bad) / sizeof(bad[0]); i++) {
        const LnvlSemaDiag *d;
        uint8_t px[4];
        (void)snprintf(src, sizeof(src), "--! lnvl 1\n{ Panel; foreground = \"%s\"; }\n", bad[i]);
        doc = NULL;
        diags = NULL;
        LNV_CHECK_EQ_INT(run_sema_(src, NULL, &doc, &diags), LNV_ERR_PARSE);
        d = find_diag_code_(diags, "LNVL3003");
        if (d == NULL || strstr(d->message, "oklch(l c h)") == NULL) lnv_test_failf(__FILE__, __LINE__, "%s is accepted", bad[i]);
        LNV_CHECK(!lnvl_sema_color(bad[i], strlen(bad[i]), px));
        lnvl_sema_doc_destroy(doc);
        lnvl_sema_diag_list_destroy(diags);
    }

    doc = NULL;
    diags = NULL;
    if (run_sema_(k_wide_all_, NULL, &doc, &diags) != LNV_OK) lnv_test_failf(__FILE__, __LINE__, "%s", diags->items[0].message);
    LNV_REQUIRE(doc != NULL);
    LNV_CHECK_EQ_INT(diags->count, 0u);
    lnvl_sema_diag_list_destroy(diags);
    check_wide_(doc);
    LNV_CHECK_OK(lnvl_binary_encode(doc, false, al, &bin, &len));
    LNV_REQUIRE(lnvl_binary_decode(bin, len, al, &back, err, sizeof(err)) == LNV_OK);
    check_wide_(back);
    LNV_CHECK_OK(lnvl_binary_encode(back, false, al, &again, &again_len));
    LNV_CHECK(again_len == len && memcmp(again, bin, len) == 0);
    lnvl_sema_doc_destroy(back);
    lnv_free(al, again, again_len, 1u);

    /* Said to be of version 1, which has none of this; of a version that is not there yet. */
    LNV_CHECK_EQ_INT(bin[4], 2);
    for (k = 1u; k <= 3u; k++) {
        back = NULL;
        bin[4] = (uint8_t)k;
        fix_crc_(bin, len);
        LNV_CHECK_EQ_INT(lnvl_binary_decode(bin, len, al, &back, err, sizeof(err)),
                         k == 1u ? LNV_ERR_INVALID_DATA : k == 2u ? LNV_OK : LNV_ERR_UNSUPPORTED);
        lnvl_sema_doc_destroy(back);
    }
    bin[4] = 2u;
    for (k = 0u; k < 3u; k++) {   /* one thing alone is enough: a color, a brush of one color, a gradient */
        static const char *const one[3] = {"foreground = \"color(display-p3 1 0 0)\"", "background = \"color(display-p3 1 0 0)\"",
                                           "background = { type = \"linear\", stops = { { 0, \"#000\" }, { 1, \"color(display-p3 1 0 0)\" } } }"};
        LnvlSemaDoc *small_doc = NULL;
        uint8_t *bytes = NULL;
        size_t n = 0u;
        (void)snprintf(src, sizeof(src), "--! lnvl 1\n{ Panel; %s; }\n", one[k]);
        diags = NULL;
        LNV_REQUIRE(run_sema_(src, NULL, &small_doc, &diags) == LNV_OK);
        LNV_CHECK_OK(lnvl_binary_encode(small_doc, false, al, &bytes, &n));
        LNV_CHECK_EQ_INT(bytes[4], 2);
        back = NULL;
        LNV_CHECK_OK(lnvl_binary_decode(bytes, n, al, &back, err, sizeof(err)));
        lnvl_sema_doc_destroy(back);
        back = NULL;
        bytes[4] = 1u;
        fix_crc_(bytes, n);
        LNV_CHECK_EQ_INT(lnvl_binary_decode(bytes, n, al, &back, err, sizeof(err)), LNV_ERR_INVALID_DATA);
        lnv_free(al, bytes, n, 1u);
        lnvl_sema_doc_destroy(small_doc);
        lnvl_sema_diag_list_destroy(diags);
    }

    /* Values that no text can say. */
    for (i = 0u; i < doc->val_count; i++) {
        LnvlSemaVal *v = &doc->vals[i];
        float *at[4] = {NULL, NULL, NULL, NULL}, keep;
        uint32_t m;
        if (v->kind == LNVL_VALP_COLOR_WIDE) {
            for (k = 0u; k < 4u; k++) at[k] = &v->u.wide.lin[k];
        } else if (v->kind == LNVL_VALP_BRUSH && v->u.brush.wide && v->u.brush.brush_type == 0u) {
            at[0] = &v->u.brush.p0[0];
            at[1] = &v->u.brush.p0[1];
            at[2] = &v->u.brush.p1[0];
            at[3] = &v->u.brush.p1[1];
        } else if (v->kind == LNVL_VALP_BRUSH && v->u.brush.wide) {
            for (k = 0u; k < 4u; k++) at[k] = &doc->wide_stops[v->u.brush.stop_start + 1u].lin[k];
        } else {
            continue;
        }
        for (k = 0u; k < 4u; k++) {
            const float wrong[4] = {(float)NAN, (float)INFINITY, -0.5f, 1.5f};
            keep = *at[k];
            for (m = 0u; m < 4u; m++) {
                uint8_t *bytes = NULL;
                size_t n = 0u;
                const bool fine = k < 3u && m >= 2u;     /* less than nothing and more than white are colors; not so the alpha */
                *at[k] = wrong[m];
                LNV_CHECK_OK(lnvl_binary_encode(doc, false, al, &bytes, &n));
                back = NULL;
                if (lnvl_binary_decode(bytes, n, al, &back, err, sizeof(err)) != (fine ? LNV_OK : LNV_ERR_INVALID_DATA)) {
                    lnv_test_failf(__FILE__, __LINE__, "value %u, number %u, case %u", (unsigned)i, (unsigned)k, (unsigned)m);
                }
                lnvl_sema_doc_destroy(back);
                lnv_free(al, bytes, n, 1u);
            }
            *at[k] = keep;
        }
    }

    /* Each byte of it wrong once, then cut off at each place: rejected or read as something else, but never a crash. */
    for (i = 28u; i < len; i++) {
        const uint8_t was = bin[i];
        for (k = 0u; k < 2u; k++) {
            back = NULL;
            bin[i] = (uint8_t)(was ^ (k == 0u ? 0x9Bu : 0x80u));
            fix_crc_(bin, len);
            (void)lnvl_binary_decode(bin, len, al, &back, err, sizeof(err));
            lnvl_sema_doc_destroy(back);
        }
        bin[i] = was;
    }
    lnv_free(al, bin, len, 1u);
    lnvl_sema_doc_destroy(doc);
}

static void test_wide_colors_oom(void) { oom_sweep_(k_wide_all_, check_wide_); }

/* KI-1318: finite doubles above FLT_MAX must be rejected without UB across all float-valued parsers. */
static void test_float_overflow(void)
{
    static const struct {
        const char *src;
        const char *code;
    } cases[] = {
        { "--! lnvl 1\n{ Panel; width = 1e39; }\n", "LNVL3003" },
        { "--! lnvl 1\n{ Panel; width = \"1e39dp\"; }\n", "LNVL3003" },
        { "--! lnvl 1\n{ Panel; width = \"1e39%\"; }\n", "LNVL3003" },
        { "--! lnvl 1\n{ Panel; width = \"1e39*\"; }\n", "LNVL3003" },
        { "--! lnvl 1\n{ Panel; padding = 1e39; }\n", "LNVL3003" },
        { "--! lnvl 1\n{ Panel; padding = { 1e39, 0 }; }\n", "LNVL3003" },
        { "--! lnvl 1\n{ Panel; cornerRadius = { 1e39, 0, 0, 0 }; }\n", "LNVL3003" },
        { "--! lnvl 1\n{ Panel; transform = { 1e39, 0, 0, 1, 0, 0 }; }\n", "LNVL3003" },
        { "--! lnvl 1\n{ Panel; transform = { translate = { 1e39, 0 } }; }\n", "LNVL3003" },
        { "--! lnvl 1\n{ Panel; transform = { rotate = 1e39 }; }\n", "LNVL3003" },
        { "--! lnvl 1\n{ Panel; background = { type = \"radial\", radius = 1e39, stops = { { 0, \"#000\" }, { 1, \"#fff\" } } }; }\n", "LNVL3003" },
        { "--! lnvl 1\n{ Grid; columns = { { size = \"1*\", min = 1e39 } }; }\n", "LNVL3003" },
        { "--! lnvl 1\n{ Grid; columns = { { size = \"1*\", max = 1e39 } }; }\n", "LNVL3003" },
        { "--! lnvl 1\n{ Slider; value = 1e39; }\n", "LNVL3004" },
        { "--! lnvl 1\n{ Slider; value = -1e39; }\n", "LNVL3004" },
        { "--! lnvl 1\n{ Text; text = tr(\"k\", 1e39); }\n", "LNVL3004" },
        { "--! lnvl 1\n{ Panel; boxShadow = { { x = 1e39, color = \"#000\" } }; }\n", "LNVL3004" },
        { "--! lnvl 1\n{ Panel; filter = { { type = \"matrix\", m = { 1e39,0,0,0,0, 0,1,0,0,0, 0,0,1,0,0, 0,0,0,1,0 } } }; }\n", "LNVL3004" },
        { "--! lnvl 1\n{ Panel; style = { background = \"#000\", transition = { duration = \"100ms\", easing = { cubicBezier = { 0, 1e39, 1, 1 } } } }; }\n", "LNVL3003" },
    };
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(cases); i++) {
        LnvlSemaDoc *doc = NULL;
        LnvlSemaDiagList *diags = NULL;
        LnvResult r = run_sema_(cases[i].src, NULL, &doc, &diags);
        if (r != LNV_ERR_PARSE || !has_diag_code_(diags, cases[i].code)) {
            lnv_test_failf(__FILE__, __LINE__, "case %u failed: r=%d want=%s", (unsigned)i, (int)r, cases[i].code);
        }
        lnvl_sema_doc_destroy(doc);
        lnvl_sema_diag_list_destroy(diags);
    }
}

/* KI-1319: reversed gradient stops, track max < min, and oversized track group must fail at compile time. */
static void test_brush_and_tracks_validation(void)
{
    LnvlSemaDoc *doc = NULL;
    LnvlSemaDiagList *diags = NULL;
    static const char *const bad_cases[] = {
        "--! lnvl 1\n{ Panel; background = { type = \"linear\", stops = { { 1, \"#fff\" }, { 0, \"#000\" } } }; }\n",
        "--! lnvl 1\n{ Panel; style = style { background = { type = \"linear\", stops = { { 0.5, \"#fff\" }, { 0.2, \"#000\" } } }; }; }\n",
        "--! lnvl 1\n{ Grid; columns = { { size = \"1*\", min = 200, max = 100 } }; }\n",
        "--! lnvl 1\n{ Grid; style = style { columns = { { size = \"1*\", min = 50, max = 10 } }; }; }\n",
    };
    static const char *const ok_cases[] = {
        "--! lnvl 1\n{ Panel; background = { type = \"linear\", stops = { { 0, \"#fff\" }, { 0.5, \"#888\" }, { 0.5, \"#444\" }, { 1, \"#000\" } } }; }\n",
        "--! lnvl 1\n{ Grid; columns = { { size = \"1*\", min = 100, max = 100, group = \"g\" }, { size = \"1*\", min = 50 } }; }\n",
    };
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(bad_cases); i++) {
        doc = NULL; diags = NULL;
        LNV_CHECK_EQ_INT(run_sema_(bad_cases[i], NULL, &doc, &diags), LNV_ERR_PARSE);
        LNV_CHECK(has_diag_code_(diags, "LNVL3004"));
        lnvl_sema_doc_destroy(doc);
        lnvl_sema_diag_list_destroy(diags);
    }
    for (i = 0u; i < LNV_ARRAY_COUNT(ok_cases); i++) {
        doc = NULL; diags = NULL;
        LNV_CHECK_EQ_INT(run_sema_(ok_cases[i], NULL, &doc, &diags), LNV_OK);
        lnvl_sema_doc_destroy(doc);
        lnvl_sema_diag_list_destroy(diags);
    }
    /* Track group longer than LNVL_BIND_MAX_STRING_BYTES (65536). */
    {
        const size_t gl = LNVL_BIND_MAX_STRING_BYTES + 1u;
        const size_t total = gl + 128u;
        char *buf = (char *)malloc(total);
        size_t pos;
        LNV_REQUIRE(buf != NULL);
        pos = (size_t)snprintf(buf, total, "--! lnvl 1\n{ Grid; columns = { { size = \"1*\", group = \"");
        memset(buf + pos, 'a', gl);
        pos += gl;
        pos = lnv_test_addf(buf, total, pos, "\" } }; }\n");
        (void)pos;
        doc = NULL; diags = NULL;
        LNV_CHECK_EQ_INT(run_sema_(buf, NULL, &doc, &diags), LNV_ERR_PARSE);
        LNV_CHECK(has_diag_code_(diags, "LNVL3004"));
        lnvl_sema_doc_destroy(doc);
        lnvl_sema_diag_list_destroy(diags);
        free(buf);
    }
}

/* KI-1320: Theme.tokens rejects nil, forward refs, and built-in refs without base; accepts earlier refs. */
static void test_theme_tokens_rules(void)
{
    static const struct {
        const char *src;
        const char *code;
    } bad_cases[] = {
        { "--! lnvl 1\n{ Theme; name = \"T\"; tokens = { [\"my.tok\"] = nil; }; }\n", "LNVL3003" },
        { "--! lnvl 1\n{ Theme; name = \"T\"; base = \"dark\"; tokens = { [\"my.tok\"] = nil; }; }\n", "LNVL3003" },
        { "--! lnvl 1\n{ Theme; name = \"T\"; tokens = { [\"my.b\"] = theme \"my.a\"; [\"my.a\"] = \"#ff0000\"; }; }\n", "LNVL5004" },
        { "--! lnvl 1\n{ Theme; name = \"T\"; base = \"dark\"; tokens = { [\"my.b\"] = theme \"my.a\"; [\"my.a\"] = \"#ff0000\"; }; }\n", "LNVL5004" },
        { "--! lnvl 1\n{ Theme; name = \"T\"; tokens = { [\"my.a\"] = theme \"my.a\"; }; }\n", "LNVL5004" },
        { "--! lnvl 1\n{ Theme; name = \"T\"; base = nil; tokens = { [\"my.b\"] = theme \"color.accent\"; }; }\n", "LNVL5004" },
        { "--! lnvl 1\n{ Theme; name = \"T\"; tokens = { [\"my.b\"] = theme \"color.accent\"; }; }\n", "LNVL5004" },
    };
    static const char *const ok_cases[] = {
        "--! lnvl 1\n{ Theme; name = \"T\"; tokens = { [\"my.a\"] = \"#ff0000\"; [\"my.b\"] = theme \"my.a\"; [\"my.c\"] = theme \"my.b\"; }; rules = { Panel = { background = theme \"my.c\"; }; }; }\n",
        "--! lnvl 1\n{ Theme; name = \"T\"; base = nil; tokens = { [\"color.accent\"] = \"#112233\"; [\"my.b\"] = theme \"color.accent\"; }; }\n",
        "--! lnvl 1\n{ Theme; name = \"T\"; base = \"dark\"; tokens = { [\"my.b\"] = theme \"color.accent\"; }; }\n",
        "--! lnvl 1\n{ Theme; name = \"T\"; tokens = { [\"my.b\"] = theme \"color.accent\"; }; base = \"dark\"; }\n",
    };
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(bad_cases); i++) {
        LnvlSemaDoc *doc = NULL;
        LnvlSemaDiagList *diags = NULL;
        LnvResult r = run_sema_(bad_cases[i].src, NULL, &doc, &diags);
        if (r != LNV_ERR_PARSE || !has_diag_code_(diags, bad_cases[i].code)) {
            lnv_test_failf(__FILE__, __LINE__, "bad case %u failed: r=%d want=%s", (unsigned)i, (int)r, bad_cases[i].code);
        }
        lnvl_sema_doc_destroy(doc);
        lnvl_sema_diag_list_destroy(diags);
    }
    for (i = 0u; i < LNV_ARRAY_COUNT(ok_cases); i++) {
        LnvlSemaDoc *doc = NULL;
        LnvlSemaDiagList *diags = NULL;
        LnvResult r = run_sema_(ok_cases[i], NULL, &doc, &diags);
        if (r != LNV_OK) {
            lnv_test_failf(__FILE__, __LINE__, "ok case %u failed: r=%d", (unsigned)i, (int)r);
        }
        lnvl_sema_doc_destroy(doc);
        lnvl_sema_diag_list_destroy(diags);
    }
}

/* KI-1321: tr() inherits allow_bind and forbids nesting; style rules reject nil; inline style accepts param. */
static void test_tr_and_inline_style_rules(void)
{
    static const struct {
        const char *src;
        const char *code;
    } bad_cases[] = {
        { "--! lnvl 1\n{ Text; style = style { text = tr(\"k\", bind \"x\"); }; }\n", "LNVL4001" },
        { "--! lnvl 1\n{ StyleSheet; rules = { Text = { text = tr(\"k\", bind \"x\"); }; }; }\n", "LNVL4001" },
        { "--! lnvl 1\n{ Theme; name = \"T\"; rules = { Text = { text = tr(\"k\", bind \"x\"); }; }; }\n", "LNVL4001" },
        { "--! lnvl 1\n{ Text; text = bind { \"a\", fallback = tr(\"k\", bind \"x\") }; }\n", "LNVL4001" },
        { "--! lnvl 1\n{ Library; { Component; name = \"C\"; params = { s = { type = \"String\", default = tr(\"k\", bind \"x\") } }; { Text; text = param \"s\"; }; }; }\n", "LNVL4001" },
        { "--! lnvl 1\n{ Text; text = tr(\"outer\", tr(\"inner\")); }\n", "LNVL3003" },
        { "--! lnvl 1\n{ Text; text = tr(\"outer\", tr(\"inner\", bind \"x\")); }\n", "LNVL3003" },
        { "--! lnvl 1\n{ Panel; style = style { background = nil; }; }\n", "LNVL3003" },
        { "--! lnvl 1\n{ StyleSheet; rules = { Panel = { background = nil; }; }; }\n", "LNVL3003" },
        { "--! lnvl 1\n{ Theme; name = \"T\"; rules = { Panel = { background = nil; }; }; }\n", "LNVL3003" },
    };
    static const char *const ok_cases[] = {
        "--! lnvl 1\n{ Text; text = tr(\"k\", bind \"x\"); }\n",
        "--! lnvl 1\n{ Text; style = style { text = tr(\"k\", 42); }; }\n",
        "--! lnvl 1\n{ Library; { Component; name = \"Card\"; params = { bg = { type = \"Color\", default = \"#112233\" } }; { Panel; style = style { background = param \"bg\"; }; }; }; }\n",
    };
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(bad_cases); i++) {
        LnvlSemaDoc *doc = NULL;
        LnvlSemaDiagList *diags = NULL;
        LnvResult r = run_sema_(bad_cases[i].src, NULL, &doc, &diags);
        if (r != LNV_ERR_PARSE || !has_diag_code_(diags, bad_cases[i].code)) {
            lnv_test_failf(__FILE__, __LINE__, "bad case %u failed: r=%d want=%s", (unsigned)i, (int)r, bad_cases[i].code);
        }
        lnvl_sema_doc_destroy(doc);
        lnvl_sema_diag_list_destroy(diags);
    }
    for (i = 0u; i < LNV_ARRAY_COUNT(ok_cases); i++) {
        LnvlSemaDoc *doc = NULL;
        LnvlSemaDiagList *diags = NULL;
        LnvResult r = run_sema_(ok_cases[i], NULL, &doc, &diags);
        if (r != LNV_OK) {
            lnv_test_failf(__FILE__, __LINE__, "ok case %u failed: r=%d", (unsigned)i, (int)r);
        }
        lnvl_sema_doc_destroy(doc);
        lnvl_sema_diag_list_destroy(diags);
    }
}

/* The 65th parameter of a component is refused where it is declared, not where it is used. */
static void test_component_param_limit(void)
{
    uint32_t count;
    for (count = 64u; count <= 66u; ++count) {
        char text[2400];
        size_t n = 0u;
        uint32_t i;
        LnvlSemaDoc *doc = NULL;
        LnvlSemaDiagList *diags = NULL;
        LnvResult r;
        static const char head[] = "--! lnvl 1\n{ Library; { Component; name = \"Many\"; params = {";
        static const char tail[] = " }; { Text; text = param \"p63\"; }; }; }\n";
        memcpy(text, head, sizeof(head) - 1u);
        n = sizeof(head) - 1u;
        for (i = 0u; i < count; ++i) {
            char one[32];
            const int w = snprintf(one, sizeof(one), " p%u = \"String\";", (unsigned)i);
            LNV_REQUIRE(w > 0 && (size_t)w < sizeof(one) && n + (size_t)w + sizeof(tail) <= sizeof(text));
            memcpy(text + n, one, (size_t)w);
            n += (size_t)w;
        }
        memcpy(text + n, tail, sizeof(tail));
        r = run_sema_(text, NULL, &doc, &diags);
        if (count == 64u) {
            LNV_CHECK_OK(r);
        } else {
            LNV_CHECK_EQ_INT(r, LNV_ERR_PARSE);
            LNV_CHECK_EQ_U64(diags->count, 1u);
            LNV_CHECK(has_diag_code_(diags, "LNVL3003"));
        }
        lnvl_sema_doc_destroy(doc);
        lnvl_sema_diag_list_destroy(diags);
    }
}

/* KI-1310: Slot as template root or direct Repeat child fails at compile time; forwarded & named slots pass. */
static void test_slot_placement_and_named_target(void)
{
    static const char *const bad_cases[] = {
        "--! lnvl 1\n{ Library; { Component; name = \"BadRoot\"; { Slot; }; }; }\n",
        "--! lnvl 1\n{ Library; { Component; name = \"BadRootNamed\"; { Slot; name = \"body\"; }; }; }\n",
        "--! lnvl 1\n{ Library; { Component; name = \"BadRep\"; { Column; { Repeat; items = bind \"xs\"; { Slot; }; }; }; }; }\n",
    };
    static const char *const ok_cases[] = {
        "--! lnvl 1\n{ Library; { Component; name = \"GoodRep\"; { Column; { Repeat; items = bind \"xs\"; { Column; { Slot; }; }; }; }; }; }\n",
        "--! lnvl 1\n{ Library;\n"
        "  { Component; name = \"Inner\"; { Column; { Slot; name = \"header\"; }; { Slot; }; }; };\n"
        "  { Component; name = \"Outer\"; { Inner; { Slot; name = \"header\"; }; { Slot; }; }; };\n"
        "  { Component; name = \"Caller\"; { Outer; { Text; slot = \"header\"; text = \"H\"; }; { Text; text = \"B\"; }; }; };\n"
        "}\n",
    };
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(bad_cases); i++) {
        LnvlSemaDoc *doc = NULL;
        LnvlSemaDiagList *diags = NULL;
        LnvResult r = run_sema_(bad_cases[i], NULL, &doc, &diags);
        if (r != LNV_ERR_PARSE || !has_diag_code_(diags, "LNVL3007")) {
            lnv_test_failf(__FILE__, __LINE__, "bad case %u failed: r=%d", (unsigned)i, (int)r);
        }
        lnvl_sema_doc_destroy(doc);
        lnvl_sema_diag_list_destroy(diags);
    }
    for (i = 0u; i < LNV_ARRAY_COUNT(ok_cases); i++) {
        LnvlSemaDoc *doc = NULL;
        LnvlSemaDiagList *diags = NULL;
        LnvResult r = run_sema_(ok_cases[i], NULL, &doc, &diags);
        if (r != LNV_OK) {
            lnv_test_failf(__FILE__, __LINE__, "ok case %u failed: r=%d", (unsigned)i, (int)r);
        }
        lnvl_sema_doc_destroy(doc);
        lnvl_sema_diag_list_destroy(diags);
    }
}

/* A child of a component call that fits no Slot would be missing without a word. */
static void test_slot_targets(void)
{
#define LIB_ "--! lnvl 1\n{ Library;\n" \
    "  { Component; name = \"Both\"; { Column; { Slot; name = \"head\"; }; { Slot; }; }; };\n" \
    "  { Component; name = \"Named\"; { Column; { Slot; name = \"head\"; }; { Slot; name = \"foot\"; }; }; };\n" \
    "  { Component; name = \"None\"; { Column; { Text; text = \"x\"; }; }; };\n"
    static const struct { const char *src; const char *code; const char *message; const char *hint; } cases[] = {
        {LIB_ "  { Component; name = \"C\"; { Both; { Text; slot = \"heda\"; text = \"H\"; }; }; };\n}\n",
         "LNVL3007", "'Both' has no Slot named 'heda'", "set slot = \"head\""},
        {LIB_ "  { Component; name = \"C\"; { Named; { Text; text = \"H\"; }; }; };\n}\n",
         "LNVL3007", "'Named' has no default Slot", "set slot = \"head\""},
        {LIB_ "  { Component; name = \"C\"; { None; { Text; text = \"H\"; }; }; };\n}\n",
         "LNVL3007", "'None' does not accept child nodes: its template has no Slot", "add { Slot; } inside the template of 'None'"},
        {LIB_ "  { Component; name = \"C\"; { Named; { Slot; }; }; };\n}\n",
         "LNVL3007", "'Named' has no default Slot", "set slot = \"head\""},
        {LIB_ "  { Component; name = \"C\"; { Named; { Slot; name = \"other\"; }; }; };\n}\n",
         "LNVL3007", "'Named' has no Slot named 'other'", "set slot = \"head\""},
        {LIB_ "  { Component; name = \"C\"; { Both; { Slot; slot = \"head\"; }; }; };\n}\n",
         "LNVL3002", "unknown field on Slot (expected name)",
         "a Slot goes into the Slot of the same name; for another one, put it in a container: "
         "{ Column; slot = \"other\"; { Slot; name = \"mine\"; }; }"},
        {LIB_ "  { Component; name = \"C\"; { Both; { Text; slot = 3; text = \"H\"; }; }; };\n}\n",
         "LNVL3003", "slot target expects a non-empty String", NULL},
        /* right ones */
        {LIB_ "  { Component; name = \"C\"; { Both; { Repeat; slot = \"head\"; items = bind \"xs\"; { Text; text = \"r\"; }; }; "
              "{ Slot; name = \"goesToTheDefault\"; }; }; };\n"
              "  { Component; name = \"D\"; { C; { Text; slot = \"goesToTheDefault\"; text = \"t\"; }; }; };\n}\n",
         NULL, NULL, NULL},
        {LIB_ "  { Component; name = \"C\"; { Named; { Column; slot = \"foot\"; { Slot; }; }; "
              "{ Text; slot = \"head\"; when = bind \"on\"; text = \"t\"; }; }; };\n}\n",
         NULL, NULL, NULL},
    };
#undef LIB_
    LnvStrBuf sb;
    uint32_t i, n;
    for (i = 0u; i < (uint32_t)LNV_ARRAY_COUNT(cases); i++) {
        LnvlSemaDoc *doc = NULL;
        LnvlSemaDiagList *diags = NULL;
        LnvResult r = run_sema_(cases[i].src, NULL, &doc, &diags);
        const LnvlSemaDiag *d = cases[i].code != NULL ? find_diag_code_(diags, cases[i].code) : NULL;
        if (cases[i].code == NULL) {
            if (r != LNV_OK || diags->count != 0u) lnv_test_failf(__FILE__, __LINE__, "case %u: r=%d", (unsigned)i, (int)r);
        } else if (r != LNV_ERR_PARSE || d == NULL || diags->count != 1u || strcmp(d->message, cases[i].message) != 0 ||
                   (cases[i].hint != NULL && strcmp(d->hint, cases[i].hint) != 0)) {
            lnv_test_failf(__FILE__, __LINE__, "case %u: r=%d count=%u '%s' '%s'", (unsigned)i, (int)r,
                           (unsigned)(diags != NULL ? diags->count : 0u), d != NULL ? d->message : "-", d != NULL ? d->hint : "-");
        }
        lnvl_sema_doc_destroy(doc);
        lnvl_sema_diag_list_destroy(diags);
    }
    /* At most 64 names in one component. */
    for (n = 64u; n <= 65u; n++) {
        LnvlSemaDoc *doc = NULL;
        LnvlSemaDiagList *diags = NULL;
        lnv_strbuf_init(&sb, lnv_default_allocator());
        LNV_CHECK_OK(lnv_strbuf_append_cstr(&sb, "--! lnvl 1\n{ Library; { Component; name = \"Many\"; { Column; "));
        for (i = 0u; i < n * 2u; i++) LNV_CHECK_OK(lnv_strbuf_appendf(&sb, "{ Slot; name = \"s%u\"; }; ", (unsigned)(i % n)));
        LNV_CHECK_OK(lnv_strbuf_append_cstr(&sb, "}; }; }\n"));
        LNV_CHECK_EQ_INT(run_sema_(lnv_strbuf_cstr(&sb), NULL, &doc, &diags), n == 64u ? LNV_OK : LNV_ERR_PARSE);
        LNV_CHECK(has_diag_code_(diags, "LNVL3007") == (n == 65u));
        lnvl_sema_doc_destroy(doc);
        lnvl_sema_diag_list_destroy(diags);
        lnv_strbuf_destroy(&sb);
    }
}

/* RFC-0044 §2.4 & §4: LNVL6007 warning for read-only twoway component params, LNVL4003, and .lnvlb twoway validation. */
static void test_rfc0044_param_binding_and_binary(void)
{
    static const char *const warn_cases[] = {
        /* 0: used only in expression */
        "--! lnvl 1\n{ Library;\n"
        "  { Component; name = \"C\"; params = { v = \"String\" }; { Text; text = bind \"param.v\"; }; };\n"
        "  { Component; name = \"U\"; { C; v = bind { \"form.x\", mode = \"twoway\" }; }; };\n"
        "}\n",
        /* 1: used only in when */
        "--! lnvl 1\n{ Library;\n"
        "  { Component; name = \"C\"; params = { b = \"Bool\" }; { Panel; { Text; when = param \"b\"; text = \"ok\"; }; }; };\n"
        "  { Component; name = \"U\"; { C; b = bind { \"form.on\", mode = \"twoway\" }; }; };\n"
        "}\n",
        /* 2: used only in tr() */
        "--! lnvl 1\n{ Library;\n"
        "  { Component; name = \"C\"; params = { v = \"String\" }; { Text; text = tr(\"k\", param \"v\"); }; };\n"
        "  { Component; name = \"U\"; { C; v = bind { \"form.x\", mode = \"twoway\" }; }; };\n"
        "}\n",
        /* 3: assigned only to non-bindable property (Dialog.modal) */
        "--! lnvl 1\n{ Library;\n"
        "  { Component; name = \"C\"; params = { b = \"Bool\" }; { Dialog; modal = param \"b\"; }; };\n"
        "  { Component; name = \"U\"; { C; b = bind { \"form.m\", mode = \"twoway\" }; }; };\n"
        "}\n",
        /* 4: forwarded as expression bind "param.v" instead of direct param "v" */
        "--! lnvl 1\n{ Library;\n"
        "  { Component; name = \"In\"; params = { v = \"String\" }; { TextField; text = param \"v\"; }; };\n"
        "  { Component; name = \"Out\"; params = { v = \"String\" }; { In; v = bind \"param.v\"; }; };\n"
        "  { Component; name = \"U\"; { Out; v = bind { \"form.x\", mode = \"twoway\" }; }; };\n"
        "}\n",
        /* 5: unused parameter */
        "--! lnvl 1\n{ Library;\n"
        "  { Component; name = \"C\"; params = { v = \"String\" }; { Text; text = \"static\"; }; };\n"
        "  { Component; name = \"U\"; { C; v = bind { \"form.x\", mode = \"twoway\" }; }; };\n"
        "}\n",
    };
    static const char *const clean_cases[] = {
        /* 0: direct writable property */
        "--! lnvl 1\n{ Library;\n"
        "  { Component; name = \"C\"; params = { v = \"String\" }; { TextField; text = param \"v\"; }; };\n"
        "  { Component; name = \"U\"; { C; v = bind { \"form.x\", mode = \"twoway\" }; }; };\n"
        "}\n",
        /* 1: direct forwarding through 2 layers to TextField */
        "--! lnvl 1\n{ Library;\n"
        "  { Component; name = \"In\"; params = { v = \"String\" }; { TextField; text = param \"v\"; }; };\n"
        "  { Component; name = \"Out\"; params = { v = \"String\" }; { In; v = param \"v\"; }; };\n"
        "  { Component; name = \"U\"; { Out; v = bind { \"form.x\", mode = \"twoway\" }; }; };\n"
        "}\n",
        /* 2: oneway and onetime never emit LNVL6007 */
        "--! lnvl 1\n{ Library;\n"
        "  { Component; name = \"C\"; params = { a = \"String\", b = \"String\" }; { Text; text = bind \"param.a .. param.b\"; }; };\n"
        "  { Component; name = \"U\"; { C; a = bind \"form.a\"; b = bind { \"form.b\", mode = \"onetime\" }; }; };\n"
        "}\n",
    };
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(warn_cases); i++) {
        LnvlSemaDoc *doc = NULL;
        LnvlSemaDiagList *diags = NULL;
        LnvResult r = run_sema_(warn_cases[i], NULL, &doc, &diags);
        if (r != LNV_OK || !has_diag_code_(diags, "LNVL6007")) {
            lnv_test_failf(__FILE__, __LINE__, "warn case %u failed: r=%d has_LNVL6007=%d",
                           (unsigned)i, (int)r, (int)has_diag_code_(diags, "LNVL6007"));
        }
        lnvl_sema_doc_destroy(doc);
        lnvl_sema_diag_list_destroy(diags);
    }
    for (i = 0u; i < LNV_ARRAY_COUNT(clean_cases); i++) {
        LnvlSemaDoc *doc = NULL;
        LnvlSemaDiagList *diags = NULL;
        LnvResult r = run_sema_(clean_cases[i], NULL, &doc, &diags);
        if (r != LNV_OK || has_diag_code_(diags, "LNVL6007")) {
            lnv_test_failf(__FILE__, __LINE__, "clean case %u failed: r=%d has_LNVL6007=%d",
                           (unsigned)i, (int)r, (int)has_diag_code_(diags, "LNVL6007"));
        }
        lnvl_sema_doc_destroy(doc);
        lnvl_sema_diag_list_destroy(diags);
    }
    /* Non-static-path twoway param must fail with LNVL4003. */
    {
        static const char k_bad_tw[] =
            "--! lnvl 1\n{ Library;\n"
            "  { Component; name = \"C\"; params = { v = \"String\" }; { TextField; text = param \"v\"; }; };\n"
            "  { Component; name = \"U\"; { C; v = bind { \"a .. b\", mode = \"twoway\" }; }; };\n"
            "}\n";
        LnvlSemaDoc *doc = NULL;
        LnvlSemaDiagList *diags = NULL;
        LNV_CHECK_EQ_INT(run_sema_(k_bad_tw, NULL, &doc, &diags), LNV_ERR_PARSE);
        LNV_CHECK(has_diag_code_(diags, "LNVL4003"));
        lnvl_sema_doc_destroy(doc);
        lnvl_sema_diag_list_destroy(diags);
    }
    /* Binary .lnvlb roundtrip & forged non-static-path twoway BCOD rejection. */
    {
        static const char k_bin[] =
            "--! lnvl 1\n{ Library;\n"
            "  { Component; name = \"F\"; params = { v = \"String\", n = \"Int32\" };\n"
            "    { Column; { TextField; text = param \"v\"; }; { Text; text = bind \"fmt('{0}', param.n)\"; }; };\n"
            "  };\n"
            "  { Component; name = \"U\";\n"
            "    { F; v = bind { \"form.v\", mode = \"twoway\", fallback = \"fb\" }; n = bind { \"a + 1\", mode = \"oneway\" }; };\n"
            "  };\n"
            "}\n";
        const LnvAllocator *al = lnv_default_allocator();
        LnvlSemaDoc *doc = NULL, *dec = NULL;
        LnvlSemaDiagList *diags = NULL;
        uint8_t *buf = NULL;
        size_t len = 0u;
        char err[256];
        uint32_t bi;
        LNV_REQUIRE(run_sema_(k_bin, NULL, &doc, &diags) == LNV_OK);
        lnvl_sema_diag_list_destroy(diags);
        LNV_REQUIRE(lnvl_binary_encode(doc, false, al, &buf, &len) == LNV_OK);
        LNV_CHECK_OK(lnvl_binary_decode(buf, len, al, &dec, err, sizeof(err)));
        lnvl_sema_doc_destroy(dec);
        lnv_free(al, buf, len, 1u);

        /* Forge mode=TWOWAY on the COMPONENT_REF's non-pure-path "a + 1" param BCOD: decode must reject it. */
        buf = NULL; len = 0u; dec = NULL;
        {
            uint32_t ni, pi;
            bool found = false;
            for (ni = 0u; ni < doc->node_count && !found; ++ni) {
                const LnvlSemaNode *cn = &doc->nodes[ni];
                if (cn->kind != LNVL_SNODE_COMPONENT_REF) continue;
                for (pi = 0u; pi < cn->prop_count; ++pi) {
                    const LnvlSemaPropAssign *pa = &doc->prop_assigns[cn->prop_start + pi];
                    if (pa->is_bind && pa->val_or_bcod < doc->bcod_count &&
                        !doc->bcods[pa->val_or_bcod].is_pure_path) {
                        doc->bcods[pa->val_or_bcod].mode = LNVL_BIND_MODE_TWOWAY;
                        found = true;
                        break;
                    }
                }
            }
            LNV_REQUIRE(found);
        }
        (void)bi;
        LNV_REQUIRE(lnvl_binary_encode(doc, false, al, &buf, &len) == LNV_OK);
        LNV_CHECK(lnvl_binary_decode(buf, len, al, &dec, err, sizeof(err)) != LNV_OK);
        lnvl_sema_doc_destroy(dec);
        lnv_free(al, buf, len, 1u);
        lnvl_sema_doc_destroy(doc);
    }
    /* Inline style state sub-rules with component params: valid [":hover"] and invalid selector diagnostic. */
    {
        static const char k_ok_st[] =
            "--! lnvl 1\n{ Library;\n"
            "  { Component; name = \"Sw\"; params = { bg = \"Color\", hbg = \"Color\" };\n"
            "    { Panel; style = style { background = param \"bg\"; [\":hover\"] = { background = param \"hbg\"; }; }; };\n"
            "  };\n"
            "}\n";
        static const char k_bad_st[] =
            "--! lnvl 1\n{ Panel; style = style { [\":bogus\"] = { background = \"#112233\"; }; }; }\n";
        LnvlSemaDoc *doc = NULL;
        LnvlSemaDiagList *diags = NULL;
        LNV_CHECK_EQ_INT(run_sema_(k_ok_st, NULL, &doc, &diags), LNV_OK);
        LNV_REQUIRE(doc != NULL && doc->style_count >= 1u);
        LNV_CHECK_EQ_U64(doc->styles[0].rule_count, 2u);
        lnvl_sema_doc_destroy(doc);
        lnvl_sema_diag_list_destroy(diags);

        doc = NULL; diags = NULL;
        LNV_CHECK_EQ_INT(run_sema_(k_bad_st, NULL, &doc, &diags), LNV_ERR_PARSE);
        LNV_CHECK(has_diag_code_(diags, "LNVL3003"));
        lnvl_sema_doc_destroy(doc);
        lnvl_sema_diag_list_destroy(diags);
    }
    /* RFC-0044 §7 #16: 40-level diamond of twoway param forwarding must complete in linear time. */
    {
        static const int k_levels = 40;
        int mode;
        for (mode = 0; mode < 2; ++mode) {
            LnvStrBuf src;
            int lv;
            LnvlSemaDoc *doc = NULL;
            LnvlSemaDiagList *diags = NULL;
            int64_t t0, t1;
            double elapsed_ms;
            lnv_strbuf_init(&src, lnv_default_allocator());
            LNV_CHECK_OK(lnv_strbuf_append_cstr(&src, "--! lnvl 1\n{ Library;\n"));
            if (mode == 0) {
                LNV_CHECK_OK(lnv_strbuf_appendf(&src,
                    "  { Component; name = \"C0\"; params = { a = \"String\", b = \"String\" };\n"
                    "    { Column; { Text; text = bind \"param.a\"; }; { TextField; text = param \"b\"; }; }; };\n"));
            } else {
                LNV_CHECK_OK(lnv_strbuf_appendf(&src,
                    "  { Component; name = \"C0\"; params = { a = \"String\", b = \"String\" };\n"
                    "    { Column; { Text; text = bind \"param.a\"; }; { Text; text = bind \"param.b\"; }; }; };\n"));
            }
            for (lv = 1; lv <= k_levels; ++lv) {
                LNV_CHECK_OK(lnv_strbuf_appendf(&src,
                    "  { Component; name = \"C%d\"; params = { a = \"String\", b = \"String\" };\n"
                    "    { Column;\n"
                    "      { C%d; a = param \"a\"; b = param \"b\"; };\n"
                    "      { C%d; a = param \"a\"; b = param \"b\"; };\n"
                    "    };\n"
                    "  };\n", lv, lv - 1, lv - 1));
            }
            LNV_CHECK_OK(lnv_strbuf_appendf(&src,
                "  { Component; name = \"U\";\n"
                "    { C%d; a = bind { \"form.a\", mode = \"twoway\" }; b = bind { \"form.b\", mode = \"twoway\" }; };\n"
                "  };\n}\n", k_levels));
            t0 = lnv_time_now_ns();
            LNV_CHECK_EQ_INT(run_sema_(lnv_strbuf_cstr(&src), NULL, &doc, &diags), LNV_OK);
            t1 = lnv_time_now_ns();
            elapsed_ms = (double)(t1 - t0) / 1e6;
            /* Must be linear (not 2^40): even under Debug + ASan this finishes in milliseconds. */
            LNV_CHECK(elapsed_ms < 5000.0);
            /* Mode 0: 'a' is read-only (1 LNVL6007), 'b' is writable (0 LNVL6007).
             * Mode 1: both 'a' and 'b' are read-only (2 LNVL6007). */
            {
                uint32_t di, cnt = 0u;
                for (di = 0u; di < diags->count; ++di) {
                    if (strcmp(diags->items[di].code, "LNVL6007") == 0) cnt++;
                }
                LNV_CHECK_EQ_U64(cnt, mode == 0 ? 1u : 2u);
            }
            lnvl_sema_doc_destroy(doc);
            lnvl_sema_diag_list_destroy(diags);
            lnv_strbuf_destroy(&src);
        }
    }
}

/* RFC-0046 §10 #6: motion flags, numeric/duration/string props, binary roundtrip, and invalid flag diagnostics. */
static void test_motion_props_and_invalid_flags(void)
{
    static const char k_good[] =
        "--! lnvl 1\n"
        "{ Column;\n"
        "  motionStagger = \"30ms\";\n"
        "  { Panel;\n"
        "    enterMotion = { \"fade\", \"up\", \"scale\", \"appear\" };\n"
        "    exitMotion = { \"fade\", \"down\", \"appear\" };\n"
        "    moveMotion = true;\n"
        "    motionId = \"hero\";\n"
        "    motionDuration = \"220ms\";\n"
        "    motionDistance = 24;\n"
        "    motionScale = 0.85;\n"
        "    motionBounce = 0.2;\n"
        "  };\n"
        "}\n";
    static const char *const k_bad[] = {
        "--! lnvl 1\n{ Panel; enterMotion = { \"fade\", \"bogus\" }; }\n",
        "--! lnvl 1\n{ Panel; exitMotion = \"slide\"; }\n",
        "--! lnvl 1\n{ Panel; motionScale = 5.0; }\n",
        "--! lnvl 1\n{ Panel; motionBounce = 1.2; }\n",
        "--! lnvl 1\n{ Panel; motionDistance = -5; }\n",
    };
    const LnvAllocator *al = lnv_default_allocator();
    LnvlSemaDoc *doc = NULL, *back = NULL;
    LnvlSemaDiagList *diags = NULL;
    uint8_t *bin = NULL;
    size_t len = 0u, i;
    char err[128];

    LNV_REQUIRE(run_sema_(k_good, NULL, &doc, &diags) == LNV_OK);
    LNV_CHECK_EQ_U64(diags->error_count, 0u);
    lnvl_sema_diag_list_destroy(diags);
    LNV_CHECK_OK(lnvl_binary_encode(doc, false, al, &bin, &len));
    LNV_CHECK_OK(lnvl_binary_decode(bin, len, al, &back, err, sizeof(err)));
    LNV_REQUIRE(back != NULL);
    LNV_CHECK_EQ_U64(back->prop_assign_count, doc->prop_assign_count);
    lnvl_sema_doc_destroy(back);
    lnvl_sema_doc_destroy(doc);
    lnv_free(al, bin, len, 1u);

    for (i = 0u; i < LNV_ARRAY_COUNT(k_bad); ++i) {
        doc = NULL; diags = NULL;
        LNV_CHECK_EQ_INT(run_sema_(k_bad[i], NULL, &doc, &diags), LNV_ERR_PARSE);
        LNV_CHECK(diags != NULL && diags->error_count > 0u);
        lnvl_sema_doc_destroy(doc);
        lnvl_sema_diag_list_destroy(diags);
    }
}

/* KI-2239: When `uses` is present without a resource resolver, LNVL3001 on an unknown component/widget
 * must explain that `uses` files were not loaded and suggest --res-root / LnvLayoutLoadDesc.fs. */
static void test_uses_without_resolver_hint(void)
{
    static const char k_with_uses[] =
        "--! lnvl 1\n"
        "{ Column; uses = { \"res://components.lnvl\" }; { FormField; }; }\n";
    static const char k_no_uses[] =
        "--! lnvl 1\n"
        "{ Column; { FormField; }; }\n";
    LnvlSemaDoc *doc = NULL;
    LnvlSemaDiagList *diags = NULL;
    const LnvlSemaDiag *found = NULL;
    uint32_t i;

    LNV_CHECK_EQ_INT(run_sema_(k_with_uses, NULL, &doc, &diags), LNV_ERR_PARSE);
    LNV_REQUIRE(diags != NULL);
    for (i = 0u; i < diags->count; ++i) {
        if (strcmp(diags->items[i].code, "LNVL3001") == 0) {
            found = &diags->items[i];
            break;
        }
    }
    LNV_REQUIRE(found != NULL);
    LNV_CHECK(strstr(found->hint, "uses") != NULL);
    LNV_CHECK(strstr(found->hint, "--res-root") != NULL);
    LNV_CHECK(strstr(found->hint, "LnvLayoutLoadDesc.fs") != NULL);
    lnvl_sema_doc_destroy(doc);
    lnvl_sema_diag_list_destroy(diags);

    /* Without `uses`, the existing --widgets / schema hint stays unchanged. */
    doc = NULL;
    diags = NULL;
    found = NULL;
    LNV_CHECK_EQ_INT(run_sema_(k_no_uses, NULL, &doc, &diags), LNV_ERR_PARSE);
    LNV_REQUIRE(diags != NULL);
    for (i = 0u; i < diags->count; ++i) {
        if (strcmp(diags->items[i].code, "LNVL3001") == 0) {
            found = &diags->items[i];
            break;
        }
    }
    LNV_REQUIRE(found != NULL);
    LNV_CHECK(strstr(found->hint, "--widgets") != NULL);
    lnvl_sema_doc_destroy(doc);
    lnvl_sema_diag_list_destroy(diags);
}

/* KI-2006: OOM while reading or parsing an imported `uses` file must return LNV_ERR_OUT_OF_MEMORY
 * with no spurious LNVL5003/LNVL2001 diagnostics (tested with one-shot failure on allocation k). */
typedef struct Ki2006Alloc_ {
    LnvAllocator iface;
    const LnvAllocator *inner;
    size_t fail_idx;
    size_t call_idx;
    size_t live_bytes;
} Ki2006Alloc_;

static void *ki2006_alloc_(void *user, size_t size, size_t align)
{
    Ki2006Alloc_ *a = (Ki2006Alloc_ *)user;
    void *p;
    if (a->call_idx++ == a->fail_idx) return NULL;
    p = lnv_alloc(a->inner, size, align);
    if (p != NULL) a->live_bytes += size;
    return p;
}

static void *ki2006_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    Ki2006Alloc_ *a = (Ki2006Alloc_ *)user;
    void *p;
    if (new_size > old_size && a->call_idx++ == a->fail_idx) return NULL;
    p = lnv_realloc(a->inner, ptr, old_size, new_size, align);
    if (p != NULL) {
        a->live_bytes -= old_size;
        a->live_bytes += new_size;
    }
    return p;
}

static void ki2006_free_(void *user, void *ptr, size_t size, size_t align)
{
    Ki2006Alloc_ *a = (Ki2006Alloc_ *)user;
    if (ptr != NULL) {
        a->live_bytes -= size;
        lnv_free(a->inner, ptr, size, align);
    }
}

static LnvResult ki2006_read_err_(void *user, const char *rel_path, const LnvAllocator *alloc,
                                  char **out_data, size_t *out_size)
{
    (void)rel_path;
    (void)alloc;
    *out_data = NULL;
    *out_size = 0u;
    return *(const LnvResult *)user;
}

static void test_uses_import_oom(void)
{
    static const char k_src[] =
        "--! lnvl 1\n"
        "{ Column;\n"
        "    uses = { \"res://lib.lnvl\" };\n"
        "    { Text; text = \"ok\"; };\n"
        "}\n";
    const LnvAllocator *def_al = lnv_default_allocator();
    LnvlCst *cst = NULL;
    LnvlSemaResResolver res;
    LnvlSemaOptions opts;
    size_t k;
    bool reached_ok = false;

    memset(&res, 0, sizeof(res));
    res.exists = qa_uses_exists_;
    res.read_all = qa_uses_read_all_;
    memset(&opts, 0, sizeof(opts));
    opts.schema = lnvl_builtin_schema();
    opts.res_resolver = &res;

    LNV_REQUIRE(lnvl_parse(def_al, k_src, strlen(k_src), LNVL_PARSE_DEFAULT, &cst) == LNV_OK);

    /* One-shot failure at allocation k: later diagnostic allocations succeed, so any OOM swallowed
     * into LNVL5003/LNVL2001/LNVL5001 would surface as LNV_ERR_PARSE instead of LNV_ERR_OUT_OF_MEMORY. */
    for (k = 0u; k < 512u; ++k) {
        Ki2006Alloc_ al;
        LnvlSemaDoc *doc = NULL;
        LnvlSemaDiagList *diags = NULL;
        LnvResult r;
        memset(&al, 0, sizeof(al));
        al.iface.size = (uint32_t)sizeof(al.iface);
        al.iface.alloc = ki2006_alloc_;
        al.iface.realloc = ki2006_realloc_;
        al.iface.free = ki2006_free_;
        al.iface.user = &al;
        al.inner = def_al;
        al.fail_idx = k;

        r = lnvl_sema_analyze(&al.iface, cst, &opts, &doc, &diags);
        if (r == LNV_OK) {
            LNV_REQUIRE(doc != NULL);
            LNV_CHECK(diags == NULL || diags->error_count == 0u);
            reached_ok = true;
        } else {
            LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
            LNV_CHECK(doc == NULL);
            LNV_CHECK(diags == NULL || diags->error_count == 0u);
        }
        if (doc != NULL) lnvl_sema_doc_destroy(doc);
        if (diags != NULL) lnvl_sema_diag_list_destroy(diags);
        LNV_CHECK_EQ_U64(al.live_bytes, 0u);
        if (reached_ok) break;
    }
    LNV_CHECK(reached_ok);

    /* Non-NOT_FOUND read failure should report the error name instead of claiming "not found". */
    {
        LnvResult forced_err = LNV_ERR_IO;
        LnvlSemaResResolver eres;
        LnvlSemaOptions eopts;
        LnvlSemaDoc *doc = NULL;
        LnvlSemaDiagList *diags = NULL;
        LnvResult r;
        memset(&eres, 0, sizeof(eres));
        eres.user = &forced_err;
        eres.exists = qa_uses_exists_;
        eres.read_all = ki2006_read_err_;
        memset(&eopts, 0, sizeof(eopts));
        eopts.schema = lnvl_builtin_schema();
        eopts.res_resolver = &eres;
        r = lnvl_sema_analyze(def_al, cst, &eopts, &doc, &diags);
        LNV_CHECK_EQ_INT(r, LNV_ERR_PARSE);
        LNV_REQUIRE(diags != NULL && diags->count >= 1u);
        LNV_CHECK(strcmp(diags->items[0].code, "LNVL5003") == 0);
        LNV_CHECK(strstr(diags->items[0].message, lnv_result_name(LNV_ERR_IO)) != NULL);
        LNV_CHECK(strstr(diags->items[0].message, "not found") == NULL);
        if (doc != NULL) lnvl_sema_doc_destroy(doc);
        lnvl_sema_diag_list_destroy(diags);
    }

    lnvl_cst_destroy(cst);
}

static bool uses_before_params_exists_(void *user, const char *rel_path)
{
    (void)user;
    return strcmp(rel_path, "child.lnvl") == 0;
}

static LnvResult uses_before_params_read_(void *user, const char *rel_path, const LnvAllocator *alloc,
                                          char **out_data, size_t *out_size)
{
    static const char k_child[] =
        "--! lnvl 1\n"
        "{ Library;\n"
        "    { Component; name = \"ChildBadge\"; params = { badge = \"String\"; };\n"
        "        { Text; text = bind \"badge\"; };\n"
        "    };\n"
        "}\n";
    char *buf;
    (void)user;
    if (strcmp(rel_path, "child.lnvl") != 0) return LNV_ERR_NOT_FOUND;
    buf = (char *)lnv_alloc(alloc, sizeof(k_child), 1u);
    if (buf == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memcpy(buf, k_child, sizeof(k_child));
    *out_data = buf;
    *out_size = sizeof(k_child) - 1u;
    return LNV_OK;
}

/* When a Component declares `uses` before `params`, imported components append to doc->comp_params
 * first; the outer Component's param_start must still point to its own parameters. */
static void test_component_uses_before_params(void)
{
    static const char k_src[] =
        "--! lnvl 1\n"
        "{ Library;\n"
        "    { Component; name = \"OuterCard\";\n"
        "        uses = { \"res://child.lnvl\" };\n"
        "        params = { heading = \"String\"; };\n"
        "        { Column;\n"
        "            { Text; text = bind \"heading\"; };\n"
        "            { ChildBadge; badge = \"hi\"; };\n"
        "        };\n"
        "    };\n"
        "}\n";
    const LnvAllocator *al = lnv_default_allocator();
    LnvlCst *cst = NULL;
    LnvlSemaResResolver res;
    LnvlSemaOptions opts;
    LnvlSemaDoc *doc = NULL;
    LnvlSemaDiagList *diags = NULL;
    uint32_t i;
    bool found_outer = false;

    memset(&res, 0, sizeof(res));
    res.exists = uses_before_params_exists_;
    res.read_all = uses_before_params_read_;
    memset(&opts, 0, sizeof(opts));
    opts.schema = lnvl_builtin_schema();
    opts.res_resolver = &res;

    LNV_REQUIRE(lnvl_parse(al, k_src, strlen(k_src), LNVL_PARSE_DEFAULT, &cst) == LNV_OK);
    LNV_CHECK_OK(lnvl_sema_analyze(al, cst, &opts, &doc, &diags));
    LNV_REQUIRE(doc != NULL);
    for (i = 0u; i < doc->comp_count; ++i) {
        const LnvlSemaComp *c = &doc->comps[i];
        if (strcmp(doc->strings[c->name_str], "OuterCard") == 0) {
            found_outer = true;
            LNV_CHECK_EQ_U64(c->param_count, 1u);
            if (c->param_count == 1u) {
                const char *pname = doc->strings[doc->comp_params[c->param_start].name_str];
                LNV_CHECK_EQ_STR(pname, "heading");
            }
        }
    }
    LNV_CHECK(found_outer);
    lnvl_sema_diag_list_destroy(diags);
    lnvl_sema_doc_destroy(doc);
    lnvl_cst_destroy(cst);
}

LNV_TEST_SUITE(layout_sema) = {
    { "layout.sema.bind_compiler_and_verifier", test_bind_compiler_and_verifier },
    { "layout.sema.all_types_and_diagnostics",  test_sema_all_types_and_diagnostics },
    { "layout.sema.binary_roundtrip_security",  test_binary_roundtrip_and_security },
    { "layout.sema.perf_10k_lines",             test_perf_10k_lines },
    { "layout.sema.review_blocking_fixes",      test_review_blocking_fixes },
    { "layout.sema.incremental_cache_equivalence", test_incremental_sema_cache_equivalence },
    { "layout.sema.locale_numeric_independence", test_locale_numeric_independence },
    { "layout.sema.font_features_literals", test_font_features_literals },
    { "layout.sema.date_literals", test_date_literals },
    { "layout.sema.date_time_literals", test_date_time_literals },
    { "layout.sema.effects_literals", test_effects_literals },
    { "layout.sema.effects_oom", test_effects_oom },
    { "layout.sema.wide_colors", test_wide_colors },
    { "layout.sema.wide_colors_oom", test_wide_colors_oom },
    { "layout.sema.float_overflow", test_float_overflow },
    { "layout.sema.brush_and_tracks_validation", test_brush_and_tracks_validation },
    { "layout.sema.theme_tokens_rules", test_theme_tokens_rules },
    { "layout.sema.tr_and_inline_style_rules", test_tr_and_inline_style_rules },
    { "layout.sema.slot_placement_and_named_target", test_slot_placement_and_named_target },
    { "layout.sema.component_param_limit", test_component_param_limit },
    { "layout.sema.slot_targets", test_slot_targets },
    { "layout.sema.rfc0044_param_binding_and_binary", test_rfc0044_param_binding_and_binary },
    { "layout.sema.qa_duplicate_brush_stops_no_overflow", test_qa_duplicate_brush_stops_no_overflow },
    { "layout.sema.qa_binary_comp_invalid_template_root", test_qa_binary_comp_invalid_template_root },
    { "layout.sema.qa_component_visiting_oom_sweep", test_qa_component_visiting_oom_sweep },
    { "layout.sema.qa_bind_unary_minus_overflow_int", test_qa_bind_unary_minus_overflow_int },
    { "layout.sema.qa_value_pool_and_unescape_oom_sweep", test_qa_value_pool_and_unescape_oom_sweep },
    { "layout.sema.motion_props_and_invalid_flags", test_motion_props_and_invalid_flags },
    { "layout.sema.uses_without_resolver_hint", test_uses_without_resolver_hint },
    { "layout.sema.uses_import_oom", test_uses_import_oom },
    { "layout.sema.component_uses_before_params", test_component_uses_before_params },
};
LNV_TEST_SUITE_COUNT(layout_sema);
