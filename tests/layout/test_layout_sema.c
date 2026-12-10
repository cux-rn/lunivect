/*
 * Lunivect Layout v1 semantic analysis, binding bytecode, .lnvlb binary & performance tests
 * (T3-LAY-02, RFC-0015 §2-§4, §7).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lnvl_binary.h"
#include "lnvl_bind.h"
#include "lnvl_sema.h"
#include "lnvl_sema_internal.h"
#include "lnvl_syntax.h"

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
        "        { MenuItem; text = \"File\"; submenu = { Menu; { MenuItem; text = \"Quit\"; command = cmd \"app.quit\"; }; }; };\n"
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

        /* 3. Unsupported format_version = 2 */
        memcpy(mut, bin, blen);
        mut[4] = 2u; mut[5] = 0u;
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
    pos += (size_t)snprintf(src + pos, cap - pos, "--! lnvl 1\n{ Column;\n    width = \"fill\";\n");
    for (i = 0u; i < n_rows; i++) {
        pos += (size_t)snprintf(src + pos, cap - pos,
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
    pos += (size_t)snprintf(src + pos, cap - pos, "}\n");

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
            pos += (size_t)snprintf(src + pos, cap - pos,
                                    "--! lnvl 1\n{ Library;\n"
                                    "  { Component; name = \"LeafItem\"; { Text; text = \"L\"; }; };\n"
                                    "  { Component; name = \"WideGrid\"; { Column;\n");
            for (i = 0u; i < 299u; ++i) {
                pos += (size_t)snprintf(src + pos, cap - pos,
                                        "    { Text; text = \"c%u\"; };\n", (unsigned)i);
            }
            /* Include a COMPONENT_REF as the 300th child so Pass 2 is exercised on the 300-wide subtree too! */
            pos += (size_t)snprintf(src + pos, cap - pos,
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

LNV_TEST_SUITE(layout_sema) = {
    { "layout.sema.bind_compiler_and_verifier", test_bind_compiler_and_verifier },
    { "layout.sema.all_types_and_diagnostics",  test_sema_all_types_and_diagnostics },
    { "layout.sema.binary_roundtrip_security",  test_binary_roundtrip_and_security },
    { "layout.sema.perf_10k_lines",             test_perf_10k_lines },
    { "layout.sema.review_blocking_fixes",      test_review_blocking_fixes },
};
LNV_TEST_SUITE_COUNT(layout_sema);
