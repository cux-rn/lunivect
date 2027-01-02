/*
 * State machines in a layout, from the text to what the nodes show (RFC-0058 §7).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"
#if defined(LNV_TEST_INSPECT)
#  include "lunivect/inspect.h"
#endif
#include "lunivect/layout.h"
#include "lunivect/ui.h"
#include "lunivect/ui_machine.h"
#include "lunivect/ui_pro.h"
#include "layout_internal.h"
#include "lnvl_binary.h"
#include "lnvl_schema.h"
#include "lnvl_sema.h"
#include "lnvl_syntax.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ==== The Fixture ============================================================================ */

typedef struct LmAlloc_ {
    const LnvAllocator *inner;
    int64_t             live;
    int64_t             fail_after;  /* < 0: never */
    bool                once, failed;
} LmAlloc_;

static bool lm_fails_(LmAlloc_ *a)
{
    if (a->fail_after < 0) return false;
    if (a->fail_after > 0) {
        a->fail_after--;
        return false;
    }
    a->failed = true;
    if (a->once) a->fail_after = -1;
    return true;
}

static void *lm_alloc_(void *user, size_t size, size_t align)
{
    LmAlloc_ *a = (LmAlloc_ *)user;
    void *p = lm_fails_(a) ? NULL : a->inner->alloc(a->inner->user, size, align);
    if (p != NULL) a->live++;
    return p;
}

static void *lm_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    LmAlloc_ *a = (LmAlloc_ *)user;
    void *p = lm_fails_(a) ? NULL : a->inner->realloc(a->inner->user, ptr, old_size, new_size, align);
    if (p != NULL && ptr == NULL) a->live++;
    return p;
}

static void lm_free_(void *user, void *ptr, size_t size, size_t align)
{
    LmAlloc_ *a = (LmAlloc_ *)user;
    if (ptr != NULL) a->live--;
    a->inner->free(a->inner->user, ptr, size, align);
}

/* One file for `uses`. */
typedef struct LmFile_ {
    const char *text;
    size_t      pos;
} LmFile_;

typedef struct LmFx_ {
    LmAlloc_          count;
    LnvAllocator      alloc;
    LnvLogSink        sink;
    LnvContext       *ctx, *data_ctx;
    LnvUi            *ui;
    LnvStore         *data;
    LnvModel         *model;             /* instead of `data` */
    LnvLayoutDoc     *doc;
    LnvLayoutInstance *inst;
    int64_t           now_ns;
    uint32_t          errors;            /* in the log, and the last of them */
    char              error[512];
    uint32_t          told;              /* on_eval_error, and the last of them */
    LnvResult         told_what;
    char              seen[512];         /* handlers that have run */
    const char       *lang;
    LmFile_           lib;               /* res://lib.lnvl */
    bool              end_in_handler;
} LmFx_;

static void lm_log_(void *user, const LnvLogRecord *rec)
{
    LmFx_ *f = (LmFx_ *)user;
    const size_t n = rec->message_len < sizeof(f->error) ? rec->message_len : sizeof(f->error) - 1u;
    if (rec->level != LNV_LOG_ERROR) return;
    f->errors++;
    memcpy(f->error, rec->message, n);
    f->error[n] = '\0';
}

static void lm_told_(void *user, LnvNode node, LnvPropId prop, LnvResult err, const char *msg)
{
    LmFx_ *f = (LmFx_ *)user;
    LNV_UNUSED(node);
    LNV_UNUSED(prop);
    LNV_UNUSED(msg);
    f->told++;
    f->told_what = err;
}

static LnvResult lm_tr_(void *user, const char *key, const LnvValue *args, uint32_t argc, LnvStrBuf *out)
{
    LNV_UNUSED(args);
    LNV_UNUSED(argc);
    return lnv_strbuf_appendf(out, "%s:%s", ((const LmFx_ *)user)->lang, key);
}

typedef struct LmHook_ {
    LmFx_      *f;
    const char *name;
} LmHook_;

static void lm_note_(LmFx_ *f, const char *what)
{
    const size_t n = strlen(f->seen);
    (void)snprintf(f->seen + n, sizeof(f->seen) - n, "%s%s", n > 0u ? " " : "", what);
}

static void lm_handler_(LnvUi *ui, LnvUiEvent *e, void *user)
{
    LmHook_ *h = (LmHook_ *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(e);
    lm_note_(h->f, h->name);
    if (h->f->end_in_handler && h->f->inst != NULL) {
        lnv_layout_instance_destroy(h->f->inst);
        h->f->inst = NULL;
    }
}

static void lm_run_(LnvUi *ui, LnvCommand command, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(command);
    lm_note_((LmFx_ *)user, "command");
}

static bool lm_open_(LmFx_ *f, bool enable)
{
    LnvContextDesc cd = lnv_context_desc_default();
    memset(f, 0, sizeof(*f));
    f->now_ns = 1000LL * LNV_NS_PER_MS;
    f->lang = "en";
    f->count.inner = lnv_default_allocator();
    f->count.fail_after = -1;
    f->alloc = lnv_allocator_init();
    f->alloc.alloc = lm_alloc_;
    f->alloc.realloc = lm_realloc_;
    f->alloc.free = lm_free_;
    f->alloc.user = &f->count;
    f->sink = lnv_log_sink_init();
    f->sink.write = lm_log_;
    f->sink.user = f;
    f->sink.min_level = LNV_LOG_ERROR;
    if (lnv_context_create(&cd, &f->data_ctx) != LNV_OK) return false;  /* it has memory when the rest has not */
    cd.allocator = &f->alloc;
    cd.log = &f->sink;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK || lnv_ui_create(f->ctx, NULL, &f->ui) != LNV_OK ||
        lnv_ui_register_builtin_widgets(f->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) != LNV_OK || lnv_store_create(f->data_ctx, NULL, &f->data) != LNV_OK) {
        return false;
    }
    if (enable) LNV_CHECK_OK(lnv_layout_enable_machines(f->ui));
    return true;
}

static void lm_close_(LmFx_ *f)
{
    if (f->inst != NULL) lnv_layout_instance_destroy(f->inst);
    lnv_layout_doc_release(f->doc);
    lnv_ui_destroy(f->ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(f->ctx), 0u);
    lnv_context_destroy(f->ctx);
    LNV_CHECK_EQ_INT(f->count.live, 0);
    lnv_store_destroy(f->data);
    lnv_context_destroy(f->data_ctx);
}

static LnvResult lm_fs_open_(void *user, const char *path, LnvFile **out)
{
    LmFile_ *lib = (LmFile_ *)user;
    if (lib->text == NULL || strcmp(path, "lib.lnvl") != 0) return LNV_ERR_NOT_FOUND;
    lib->pos = 0u;
    *out = (LnvFile *)lib;
    return LNV_OK;
}

static LnvResult lm_fs_read_(void *user, LnvFile *file, void *buf, size_t n, size_t *got)
{
    LmFile_ *lib = (LmFile_ *)file;
    const size_t left = strlen(lib->text) - lib->pos;
    LNV_UNUSED(user);
    *got = n < left ? n : left;
    memcpy(buf, lib->text + lib->pos, *got);
    lib->pos += *got;
    return LNV_OK;
}

static LnvResult lm_fs_size_(void *user, LnvFile *file, uint64_t *out)
{
    LNV_UNUSED(user);
    *out = (uint64_t)strlen(((const LmFile_ *)file)->text);
    return LNV_OK;
}

static void lm_fs_close_(void *user, LnvFile *file)
{
    LNV_UNUSED(user);
    LNV_UNUSED(file);
}

static LnvResult lm_load_(LmFx_ *f, const char *text, LnvLayoutDoc **out)
{
    LnvLayoutLoadDesc ld = lnv_layout_load_desc_default();
    LnvFileSystem fs = lnv_file_system_init();
    LnvLayoutDiagList *diags = NULL;
    LnvLayoutSchema *schema = NULL;
    LnvResult r = lnv_layout_schema_create(f->ui, &schema);
    fs.open_read = lm_fs_open_;
    fs.read = lm_fs_read_;
    fs.file_size = lm_fs_size_;
    fs.close = lm_fs_close_;
    fs.user = &f->lib;
    ld.fs = &fs;
    ld.schema = schema;
    if (r == LNV_OK) r = lnv_layout_load_text(f->ctx, text, strlen(text), &ld, out, &diags);
    if (r != LNV_OK && lnv_layout_diag_count(diags) > 0u) {
        LnvLayoutDiag d;
        if (lnv_layout_diag_get(diags, 0u, &d) == LNV_OK) printf("      %s: %s\n", d.code, d.message);
    }
    lnv_layout_diag_list_destroy(diags);
    lnv_layout_schema_release(schema);
    return r;
}

static LnvResult lm_put_(LmFx_ *f)
{
    LnvLayoutInstantiateDesc d = lnv_layout_instantiate_desc_default();
    LnvLayoutResolveHooks hooks = lnv_layout_resolve_hooks_default();
    hooks.user = f;
    hooks.resolve_tr = lm_tr_;
    d.model = f->model != NULL ? f->model : lnv_store_model(f->data);
    d.hooks = &hooks;
    d.on_eval_error = lm_told_;
    d.user = f;
    return lnv_layout_instantiate(f->ui, f->doc, &d, &f->inst);
}

static bool lm_reload_(LmFx_ *f, const char *text)
{
    LnvLayoutDoc *doc = NULL;
    LnvResult r = lm_load_(f, text, &doc);
    if (r == LNV_OK) r = lnv_layout_apply_patch(f->inst, doc, NULL);
    lnv_layout_doc_release(f->doc);
    f->doc = doc;
    return r == LNV_OK;
}

static void lm_step_(LmFx_ *f, int ms)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    f->now_ns += ms * LNV_NS_PER_MS;
    fi.width = 640.0f;
    fi.height = 480.0f;
    fi.time_ns = f->now_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(f->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(f->ui));
}

static void lm_num_(LmFx_ *f, const char *path, float x)
{
    const LnvValue v = lnv_value_float(x);
    LNV_CHECK_OK(lnv_store_set(f->data, path, &v));
}

static void lm_flag_(LmFx_ *f, const char *path, bool on)
{
    const LnvValue v = lnv_value_bool(on);
    LNV_CHECK_OK(lnv_store_set(f->data, path, &v));
}

static void lm_word_(LmFx_ *f, const char *path, const char *word)
{
    const LnvValue v = lnv_value_string(word, strlen(word));
    LNV_CHECK_OK(lnv_store_set(f->data, path, &v));
}

static LnvNode lm_at_(const LmFx_ *f, const char *path)
{
    const LnvNode root = lnv_layout_instance_root(f->inst);
    return path[0] != '\0' ? lnv_ui_find(f->ui, root, path) : root;
}

static float lm_get_(const LmFx_ *f, const char *path, LnvPropId prop)
{
    LnvValue v;
    if (lnv_node_get(f->ui, lm_at_(f, path), prop, &v) != LNV_OK) return NAN;
    return v.type == LNV_VALUE_FLOAT ? v.u.f : v.type == LNV_VALUE_LENGTH ? v.u.length.value : NAN;
}

static bool lm_machine_has_(const LmFx_ *f, const char *path, LnvPropId prop)
{
    return lnv_node_value_source(f->ui, lm_at_(f, path), prop) == LNV_SOURCE_MACHINE;
}

static bool lm_text_(const LmFx_ *f, const char *path, const char *want)
{
    LnvValue v;
    const size_t n = strlen(want);
    return lnv_node_get(f->ui, lm_at_(f, path), LNV_PROP_TEXT, &v) == LNV_OK && v.type == LNV_VALUE_STRING && v.u.str.len == n &&
           memcmp(v.u.str.ptr, want, n) == 0;
}

static void lm_in_(const LmFx_ *f, const char *path, const char *want, int line)
{
    const char *state = lnv_node_machine_state(f->ui, lm_at_(f, path));
    if (state == NULL) state = "(none)";
    if (strcmp(state, want) != 0) printf("      line %d: in '%s', not in '%s'\n", line, state, want);
    LNV_CHECK(strcmp(state, want) == 0);
}
#define LM_IN(f, path, want) lm_in_((f), (path), (want), __LINE__)
#define LM_NEAR(a, b) LNV_CHECK_NEAR((a), (b), 0.002)

static void lm_seen_is_(LmFx_ *f, const char *want, int line)
{
    if (strcmp(f->seen, want) != 0) printf("      line %d: '%s', not '%s'\n", line, f->seen, want);
    LNV_CHECK(strcmp(f->seen, want) == 0);
    f->seen[0] = '\0';
}
#define LM_SEEN(f, want) lm_seen_is_((f), (want), __LINE__)

/* ==== What the RFC Shows ===================================================================== */

/* RFC-0058 §7, the first example: a button that shows what the player says. */
static const char LM_PLAY_LIB[] =
    "--! lnvl 1\n"
    "{ Library; { Component; name = \"PlayButton\"; params = { status = \"String\" };\n"
    "  { Button; onClick = \"togglePlay\";\n"
    "    { Stack; width = 32; height = 32;\n"
    "      { Icon; id = \"play\"; iconName = \"play\"; opacity = 0; scale = 0.6; };\n"
    "      { Icon; id = \"pause\"; iconName = \"pause\"; opacity = 0; scale = 0.6; };\n"
    "      { Icon; id = \"error\"; iconName = \"warning\"; opacity = 0; };\n"
    "      { ProgressBar; id = \"ring\"; indeterminate = true; opacity = 0; };\n"
    "    };\n"
    "    machine = {\n"
    "      initial = \"paused\";\n"
    "      states = {\n"
    "        paused  = { [\"play.opacity\"] = 1; [\"play.scale\"] = 1; };\n"
    "        playing = { [\"pause.opacity\"] = 1; [\"pause.scale\"] = 1; };\n"
    "        loading = { [\"ring.opacity\"] = 1; };\n"
    "        error   = { [\"error.opacity\"] = 1;\n"
    "                    play = { { [\"error.translateX\"] = { 0, -6, 6, -4, 4, 0 }; duration = 400; }; }; };\n"
    "      };\n"
    "      transitions = {\n"
    "        { to = \"error\"; when = bind \"param.status == 'error'\"; };\n"
    "        { to = \"loading\"; when = bind \"param.status == 'loading'\"; };\n"
    "        { to = \"playing\"; when = bind \"param.status == 'playing'\"; };\n"
    "        { to = \"paused\"; };\n"
    "      };\n"
    "      timing = { duration = 160; easing = \"easeOut\"; [\"ring.opacity\"] = { delay = 150; duration = 160; }; };\n"
    "    };\n"
    "  };\n"
    "}; }\n";

static void test_lm_play_button(void)
{
    static const char UI[] =
        "--! lnvl 1\n"
        "{ Column; uses = { \"res://lib.lnvl\" };\n"
        "  { PlayButton; id = \"one\"; status = bind \"player.status\"; };\n"
        "  { PlayButton; id = \"two\"; status = \"playing\"; };\n"
        "}\n";
    LmFx_ f;
    float was;
    LNV_REQUIRE(lm_open_(&f, true));
    f.lib.text = LM_PLAY_LIB;
    lm_word_(&f, "player.status", "loading");
    LNV_REQUIRE(lm_load_(&f, UI, &f.doc) == LNV_OK);
    LNV_REQUIRE(lm_put_(&f) == LNV_OK);
    /* It does not begin with a transition out of the first state: a list of these would all move when it is opened. */
    LM_IN(&f, "one", "loading");
    LM_IN(&f, "two", "playing");
    LM_NEAR(lm_get_(&f, "one/ring", LNV_PROP_OPACITY), 1.0f);
    LM_NEAR(lm_get_(&f, "one/play", LNV_PROP_OPACITY), 0.0f);
    LM_NEAR(lm_get_(&f, "two/pause", LNV_PROP_SCALE), 1.0f);
    LM_NEAR(lm_get_(&f, "two/ring", LNV_PROP_OPACITY), 0.0f);
    lm_step_(&f, 16);
    LM_NEAR(lm_get_(&f, "one/ring", LNV_PROP_OPACITY), 1.0f);

    lm_word_(&f, "player.status", "playing");
    lm_step_(&f, 16);
    LM_IN(&f, "one", "playing");
    lm_step_(&f, 80);
    was = lm_get_(&f, "one/pause", LNV_PROP_OPACITY);
    LNV_CHECK(was > 0.5f && was < 1.0f);         /* easeOut: more than half of it in half of the time */
    LM_NEAR(lm_get_(&f, "one/ring", LNV_PROP_OPACITY), 1.0f);  /* it has a delay, both ways */
    lm_step_(&f, 80);
    LM_NEAR(lm_get_(&f, "one/pause", LNV_PROP_OPACITY), 1.0f);
    lm_step_(&f, 160);
    LM_NEAR(lm_get_(&f, "one/ring", LNV_PROP_OPACITY), 0.0f);

    lm_word_(&f, "player.status", "error");
    lm_step_(&f, 16);
    LM_IN(&f, "one", "error");
    lm_step_(&f, 80);
    LM_NEAR(lm_get_(&f, "one/error", LNV_PROP_TRANSLATE_X), -6.0f);
    lm_step_(&f, 80);
    LM_NEAR(lm_get_(&f, "one/error", LNV_PROP_TRANSLATE_X), 6.0f);
    lm_step_(&f, 240);
    LM_NEAR(lm_get_(&f, "one/error", LNV_PROP_TRANSLATE_X), 0.0f); /* the last keyframe, though the picture before had 6 */
    LM_IN(&f, "two", "playing");
    LM_NEAR(lm_get_(&f, "two/error", LNV_PROP_OPACITY), 0.0f);

    lm_word_(&f, "player.status", "something else");
    lm_step_(&f, 16);
    LM_IN(&f, "one", "paused");
    LNV_CHECK_EQ_INT(f.errors, 0);
    LNV_CHECK_EQ_INT(f.told, 0);
    lm_close_(&f);
}

/* The second one: a list that follows the finger. */
static const char LM_PULL[] =
    "--! lnvl 1\n"
    "{ Stack;\n"
    "  { Row; mainAlign = \"center\"; height = 56;\n"
    "    { Icon; id = \"arrow\"; iconName = \"chevron-down\"; opacity = 0; };\n"
    "    { ProgressBar; id = \"ring\"; indeterminate = true; width = 40; opacity = 0; };\n"
    "    { Icon; id = \"tick\"; iconName = \"check\"; opacity = 0; };\n"
    "  };\n"
    "  { Column; id = \"list\"; };\n"
    "  machine = {\n"
    "    initial = \"rest\";\n"
    "    states = {\n"
    "      rest    = {};\n"
    "      pulling = { [\"list.translateY\"] = bind \"pull.distance\"; [\"arrow.opacity\"] = 1; };\n"
    "      armed   = { [\"list.translateY\"] = bind \"pull.distance\"; [\"arrow.opacity\"] = 1; [\"arrow.rotate\"] = 180; };\n"
    "      busy    = { [\"list.translateY\"] = 56; [\"ring.opacity\"] = 1; onEnter = \"refresh\"; };\n"
    "      done    = { [\"list.translateY\"] = 56; [\"tick.opacity\"] = 1; };\n"
    "    };\n"
    "    transitions = {\n"
    "      { from = { \"rest\", \"pulling\" }; to = \"armed\"; when = bind \"pull.held and pull.distance > 64\"; };\n"
    "      { from = { \"rest\", \"armed\" }; to = \"pulling\"; when = bind \"pull.held and pull.distance <= 64\"; };\n"
    "      { from = \"armed\"; to = \"busy\"; when = bind \"not pull.held\"; };\n"
    "      { from = \"pulling\"; to = \"rest\"; when = bind \"not pull.held\"; };\n"
    "      { from = \"busy\"; to = \"done\"; on = \"refreshed\"; };\n"
    "      { from = \"done\"; to = \"rest\"; after = 600; };\n"
    "    };\n"
    "    timing = { duration = 200; [\"list.translateY\"] = { spring = { ratio = 0.9; stiffness = 320; }; }; };\n"
    "  };\n"
    "}\n";

/* The same finger each time; `out` gets what the list and the arrow show after each update. */
static uint32_t lm_pull_(LmFx_ *f, float *out)
{
    uint32_t n = 0u;
    int i;
    for (i = 0; i <= 12; ++i) {
        lm_flag_(f, "pull.held", true);
        lm_num_(f, "pull.distance", (float)i * 8.0f);
        lm_step_(f, 16);
        out[n++] = lm_get_(f, "list", LNV_PROP_TRANSLATE_Y);
        out[n++] = lm_get_(f, "arrow", LNV_PROP_ROTATE);
    }
    lm_flag_(f, "pull.held", false);
    lm_num_(f, "pull.distance", 0.0f);
    for (i = 0; i < 30; ++i) {
        lm_step_(f, 16);
        out[n++] = lm_get_(f, "list", LNV_PROP_TRANSLATE_Y);
        out[n++] = lm_get_(f, "ring", LNV_PROP_OPACITY);
    }
    return n;
}

static void test_lm_pull_to_refresh(void)
{
    LmFx_ f;
    LmHook_ refresh = { &f, "refresh" };
    float seen[128], most = 0.0f;
    uint32_t n, i;
    LNV_REQUIRE(lm_open_(&f, true));
    LNV_CHECK_OK(lnv_ui_register_handler(f.ui, "refresh", lm_handler_, &refresh));
    lm_flag_(&f, "pull.held", false);
    lm_num_(&f, "pull.distance", 0.0f);
    LNV_REQUIRE(lm_load_(&f, LM_PULL, &f.doc) == LNV_OK);
    LNV_REQUIRE(lm_put_(&f) == LNV_OK);
    LM_IN(&f, "", "rest");
    n = lm_pull_(&f, seen);
    LNV_REQUIRE(n == 2u * 13u + 2u * 30u);
    for (i = 1u; i <= 12u; ++i) LM_NEAR(seen[2u * i], (float)i * 8.0f); /* under the finger, from the first update that it moves in */
    LNV_CHECK(seen[25] > 0.0f && seen[25] < 180.0f);                    /* the arrow is on its way */
    /* Let go: from where the finger was, though the distance says 0 already, and on in the same direction at first. */
    LM_IN(&f, "", "busy");
    LM_SEEN(&f, "refresh");
    LNV_CHECK(seen[26] >= 96.0f && seen[26] <= 104.0f);
    for (i = 26u; i < n; i += 2u) most = seen[i] > most ? seen[i] : most;
    LNV_CHECK(most > 98.0f && most < 130.0f);
    LNV_CHECK_NEAR(seen[n - 2u], 56.0f, 0.5);
    LM_NEAR(seen[n - 1u], 1.0f);

    LNV_CHECK_OK(lnv_node_machine_fire(f.ui, lm_at_(&f, ""), "refreshed"));
    lm_step_(&f, 16);
    LM_IN(&f, "", "done");
    lm_step_(&f, 590);
    LM_IN(&f, "", "done");
    lm_step_(&f, 10);
    LM_IN(&f, "", "rest");
    lm_step_(&f, 2000);
    LM_NEAR(lm_get_(&f, "list", LNV_PROP_TRANSLATE_Y), 0.0f);
    LM_NEAR(lm_get_(&f, "tick", LNV_PROP_OPACITY), 0.0f);
    LM_SEEN(&f, "");
    LNV_CHECK_EQ_INT(f.errors, 0);
    lm_close_(&f);
}

#if defined(LNV_TEST_INSPECT)
/* What the inspector calls the inputs that a layout has made: the path of a value, and where a condition leads. */
static void test_lm_inspector(void)
{
    static const char want[] =
        "machine: armed, for 0 ms, from rest by condition; moving: list.translateY, arrow.opacity, arrow.rotate; "   /* the list was not at 70 */
        "inputs: #0 pull.distance=70, #1 to armed [pull.held]=true, #2 to pulling [pull.held]=false, #3 to busy [pull.held]=false\n";
    LmFx_ f;
    LmHook_ refresh = { &f, "refresh" };
    LnvInspectSnapshotOpts opts = lnv_inspect_snapshot_opts_default();
    LnvStrBuf sb;
    const char *at;
    LNV_REQUIRE(lm_open_(&f, true));
    LNV_CHECK_OK(lnv_ui_register_handler(f.ui, "refresh", lm_handler_, &refresh));
    lm_flag_(&f, "pull.held", false);
    lm_num_(&f, "pull.distance", 0.0f);
    LNV_REQUIRE(lm_load_(&f, LM_PULL, &f.doc) == LNV_OK);
    LNV_REQUIRE(lm_put_(&f) == LNV_OK);
    lm_step_(&f, 16);
    lm_flag_(&f, "pull.held", true);
    lm_num_(&f, "pull.distance", 70.0f);
    lm_step_(&f, 16);
    opts.flags = LNV_INSPECT_SNAP_PROPERTIES;
    lnv_strbuf_init(&sb, lnv_default_allocator());
    LNV_CHECK_OK(lnv_inspect_snapshot(f.ui, LNV_VIEWPORT_MAIN, lm_at_(&f, ""), &opts, &sb));
    at = strstr(lnv_strbuf_cstr(&sb), "machine: ");
    LNV_REQUIRE(at != NULL);
    if (strncmp(at, want, sizeof(want) - 1u) != 0) printf("  %.*s\n", (int)strcspn(at, "\n"), at);
    LNV_CHECK(strncmp(at, want, sizeof(want) - 1u) == 0);
    lnv_strbuf_destroy(&sb);
    lm_close_(&f);
}
#endif

static LnvResult lm_encode_(const char *text, uint8_t **out, size_t *out_len)
{
    const LnvAllocator *al = lnv_default_allocator();
    LnvlCst *cst = NULL;
    LnvlSemaDoc *doc = NULL;
    LnvlSemaDiagList *diags = NULL;
    LnvResult r = lnvl_parse(al, text, strlen(text), LNVL_PARSE_DEFAULT, &cst);
    if (r == LNV_OK) r = lnvl_sema_analyze(al, cst, NULL, &doc, &diags);
    if (r == LNV_OK) r = lnvl_binary_encode(doc, false, al, out, out_len);
    lnvl_sema_diag_list_destroy(diags);
    lnvl_sema_doc_destroy(doc);
    lnvl_cst_destroy(cst);
    return r;
}

/* A program that has only the .lnvlb moves in the same way, to the last bit. */
static void test_lm_binary_moves_the_same(void)
{
    LmFx_ f;
    LmHook_ refresh = { &f, "refresh" };
    float seen[2][128];
    uint32_t n[2] = { 0u, 0u }, way;
    uint8_t *bytes = NULL;
    size_t len = 0u;
    LNV_REQUIRE(lm_encode_(LM_PULL, &bytes, &len) == LNV_OK);
    memset(seen, 0, sizeof(seen));
    for (way = 0u; way < 2u; ++way) {
        LNV_REQUIRE(lm_open_(&f, true));
        LNV_CHECK_OK(lnv_ui_register_handler(f.ui, "refresh", lm_handler_, &refresh));
        lm_flag_(&f, "pull.held", false);
        lm_num_(&f, "pull.distance", 0.0f);
        if (way == 0u) LNV_REQUIRE(lm_load_(&f, LM_PULL, &f.doc) == LNV_OK);
        else LNV_REQUIRE(lnv_layout_load_binary(f.ctx, bytes, len, NULL, &f.doc, NULL) == LNV_OK);
        LNV_REQUIRE(lm_put_(&f) == LNV_OK);
        n[way] = lm_pull_(&f, seen[way]);
        LM_IN(&f, "", "busy");
        lm_close_(&f);
    }
    LNV_CHECK_EQ_INT(n[0], n[1]);
    LNV_CHECK(memcmp(seen[0], seen[1], sizeof(seen[0])) == 0);
    lnv_free(lnv_default_allocator(), bytes, len, 1u);
}

/* With reduced motion the ring still says that something is going on; what is only pretty stands still. The .lnvlb says the same. */
static void test_lm_essential(void)
{
    static const char UI[] =
        "--! lnvl 1\n"
        "{ Column; { Panel; id = \"ring\"; }; { Panel; id = \"star\"; };\n"
        "  machine = { states = { on = { play = {\n"
        "    { [\"ring.rotate\"] = { 0, 100 }; duration = 100; easing = \"linear\"; loop = true; essential = true; };\n"
        "    { [\"star.rotate\"] = { 0, 100 }; duration = 100; easing = \"linear\"; loop = true; essential = false; }; }; }; }; };\n"
        "}\n";
    uint8_t *bytes = NULL;
    size_t len = 0u;
    int way;
    LNV_REQUIRE(lm_encode_(UI, &bytes, &len) == LNV_OK);
    for (way = 0; way < 2; ++way) {
        LmFx_ f;
        LNV_REQUIRE(lm_open_(&f, true));
        lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(f.ui), true);
        if (way == 0) LNV_REQUIRE(lm_load_(&f, UI, &f.doc) == LNV_OK);
        else LNV_REQUIRE(lnv_layout_load_binary(f.ctx, bytes, len, NULL, &f.doc, NULL) == LNV_OK);
        lm_step_(&f, 16);
        LNV_REQUIRE(lm_put_(&f) == LNV_OK);
        lm_step_(&f, 16);
        lm_step_(&f, 25);
        LM_NEAR(lm_get_(&f, "ring", LNV_PROP_ROTATE), 25.0f);
        LM_NEAR(lm_get_(&f, "star", LNV_PROP_ROTATE), 0.0f);
        lm_close_(&f);
    }
    lnv_free(lnv_default_allocator(), bytes, len, 1u);
}

/* ==== Which Node It Means ==================================================================== */

/* An id counts in the component that it is written in, for the machine as for the reader. */
static void test_lm_targets(void)
{
    static const char LIB[] =
        "--! lnvl 1\n"
        "{ Library;\n"
        "  { Component; name = \"Chip\"; { Panel; { Text; id = \"body\"; opacity = 0.25; }; }; };\n"
        "  { Component; name = \"Outer\"; { Chip; }; };\n"
        "  { Component; name = \"Card\"; params = { on = \"Bool\" };\n"
        "    { Column; { Slot; }; { Column; id = \"body\"; opacity = 0.5; };\n"
        "      machine = { states = { off = {}; on = { [\"body.opacity\"] = 1; [\"self.opacity\"] = 0.875; }; };\n"
        "                  transitions = { { to = \"on\"; when = param \"on\"; }; { to = \"off\"; }; }; };\n"
        "    };\n"
        "  };\n"
        "}\n";
    static const char UI[] =
        "--! lnvl 1\n"
        "{ Column; uses = { \"res://lib.lnvl\" };\n"
        "  { Card; id = \"card\"; on = bind \"m.on\"; { Text; id = \"body\"; opacity = 0.125; }; };\n"
        "  { Chip; id = \"chip\"; };\n"
        "  { Outer; id = \"outer\"; };\n"
        "  { Text; id = \"late\"; when = bind \"m.late\"; opacity = 0.5; };\n"
        "  machine = { states = { off = {}; on = { [\"body.opacity\"] = 0.75; [\"chip.opacity\"] = 0.5; [\"outer.opacity\"] = 0.625; [\"late.opacity\"] = 1; }; };\n"
        "              transitions = { { to = \"on\"; when = bind \"m.on\"; }; { to = \"off\"; }; }; timing = { duration = 0; }; };\n"
        "}\n";
    LmFx_ f;
    LnvNode card, in_slot, mine;
    LNV_REQUIRE(lm_open_(&f, true));
    f.lib.text = LIB;
    lm_flag_(&f, "m.on", false);
    lm_flag_(&f, "m.late", false);
    LNV_REQUIRE(lm_load_(&f, UI, &f.doc) == LNV_OK);
    LNV_REQUIRE(lm_put_(&f) == LNV_OK);
    lm_step_(&f, 16);
    card = lm_at_(&f, "card");
    in_slot = lnv_node_first_child(f.ui, card);
    mine = lnv_node_next_sibling(f.ui, in_slot);
    LNV_CHECK_EQ_INT(lnv_node_widget(f.ui, in_slot), LNV_WIDGET_TEXT);
    LNV_CHECK_EQ_INT(lnv_node_widget(f.ui, mine), LNV_WIDGET_COLUMN);

    lm_flag_(&f, "m.on", true);
    lm_step_(&f, 16);
    lm_step_(&f, 500);
    {
        LnvValue v;
        LNV_CHECK_OK(lnv_node_get(f.ui, in_slot, LNV_PROP_OPACITY, &v));
        LM_NEAR(v.u.f, 0.75f);
        LNV_CHECK_OK(lnv_node_get(f.ui, mine, LNV_PROP_OPACITY, &v));
        LM_NEAR(v.u.f, 1.0f);
    }
    LM_NEAR(lm_get_(&f, "card", LNV_PROP_OPACITY), 0.875f);
    LM_NEAR(lm_get_(&f, "chip", LNV_PROP_OPACITY), 0.5f);
    LM_NEAR(lm_get_(&f, "chip/body", LNV_PROP_OPACITY), 0.25f);
    LM_NEAR(lm_get_(&f, "outer", LNV_PROP_OPACITY), 0.625f);
    LNV_CHECK_EQ_INT(f.errors, 0);              /* that one is not there yet is no mistake */

    lm_flag_(&f, "m.late", true);
    lm_step_(&f, 16);
    LM_NEAR(lm_get_(&f, "late", LNV_PROP_OPACITY), 1.0f);
    lm_flag_(&f, "m.late", false);
    lm_step_(&f, 16);
    lm_flag_(&f, "m.on", false);
    lm_step_(&f, 16);
    lm_flag_(&f, "m.late", true);
    lm_step_(&f, 16);
    LM_NEAR(lm_get_(&f, "late", LNV_PROP_OPACITY), 0.5f);
    LNV_CHECK_EQ_INT(f.errors, 0);
    lm_close_(&f);
}

/* "a1b0": two rows, that of `a` is on. All of it can change at once. */
typedef struct LmRows_ {
    LnvModel    base;
    const char *rows;
    struct {
        char              path[32];
        LnvModelChangedFn fn;            /* NULL: free */
        void             *user;
    } subs[32];
} LmRows_;

static LnvResult lm_rows_get_(LnvModel *model, const char *path, LnvValue *out)
{
    const LmRows_ *m = (const LmRows_ *)model;
    const int count = (int)strlen(m->rows) / 2;
    int i = 0;
    char field[8];
    if (strcmp(path, "rows.count") == 0) {
        *out = lnv_value_int(count);
        return LNV_OK;
    }
    if (sscanf(path, "rows[%d].%7s", &i, field) != 2 || i < 0 || i >= count) return LNV_ERR_NOT_FOUND;
    *out = strcmp(field, "id") == 0 ? lnv_value_string(&m->rows[i * 2], 1u) : lnv_value_bool(m->rows[i * 2 + 1] == '1');
    return LNV_OK;
}

static LnvResult lm_rows_subscribe_(LnvModel *model, const char *path, LnvModelChangedFn fn, void *user, uint64_t *out)
{
    LmRows_ *m = (LmRows_ *)model;
    uint32_t i;
    for (i = 0u; i < 32u && m->subs[i].fn != NULL; ++i) {}
    if (i == 32u) return LNV_ERR_LIMIT_EXCEEDED;
    (void)snprintf(m->subs[i].path, sizeof(m->subs[i].path), "%s", path);
    m->subs[i].fn = fn;
    m->subs[i].user = user;
    *out = i + 1u;
    return LNV_OK;
}

static void lm_rows_unsubscribe_(LnvModel *model, uint64_t token) { ((LmRows_ *)model)->subs[token - 1u].fn = NULL; }

static void lm_rows_become_(LmRows_ *m, const char *rows, const char *changed)
{
    uint32_t i;
    m->rows = rows;
    for (i = 0u; i < 32u; ++i) {
        if (m->subs[i].fn != NULL && strcmp(m->subs[i].path, changed) == 0) m->subs[i].fn(m->subs[i].user, changed);
    }
}

static const LnvModelVtbl LM_ROWS_VTBL = { (uint32_t)sizeof(LnvModelVtbl), lm_rows_get_, NULL, lm_rows_subscribe_, lm_rows_unsubscribe_ };

/* Each row has its own, and it goes with its row. */
static void test_lm_rows(void)
{
    static const char UI[] =
        "--! lnvl 1\n"
        "{ Column; { Repeat; items = bind \"rows\"; key = \"id\";\n"
        "  { Row; { Text; id = \"t\"; opacity = 0; };\n"
        "    machine = { states = { off = {}; on = { [\"t.opacity\"] = 1; }; };\n"
        "                transitions = { { to = \"on\"; when = bind \"item.on\"; }; { to = \"off\"; }; }; timing = { duration = 100; }; };\n"
        "  };\n"
        "}; }\n";
    LmFx_ f;
    LmRows_ rows;
    LnvNode a, b, c;
    LnvValue v;
    memset(&rows, 0, sizeof(rows));
    rows.base.vtbl = &LM_ROWS_VTBL;
    rows.rows = "a1b0";
    LNV_REQUIRE(lm_open_(&f, true));
    f.model = &rows.base;
    LNV_REQUIRE(lm_load_(&f, UI, &f.doc) == LNV_OK);
    LNV_REQUIRE(lm_put_(&f) == LNV_OK);
    a = lnv_node_first_child(f.ui, lm_at_(&f, ""));
    b = lnv_node_next_sibling(f.ui, a);
    LNV_REQUIRE(!lnv_node_is_null(b));
    LNV_CHECK(strcmp(lnv_node_machine_state(f.ui, a), "on") == 0);
    LNV_CHECK(strcmp(lnv_node_machine_state(f.ui, b), "off") == 0);
    lm_step_(&f, 16);

    /* The rows change places, and one comes: nothing moves, as nothing has changed for a row. */
    lm_rows_become_(&rows, "b0a1c1", "rows.count");
    lm_step_(&f, 16);
    LNV_CHECK_EQ_U64(lnv_node_first_child(f.ui, lm_at_(&f, "")).id, b.id);
    c = lnv_node_next_sibling(f.ui, a);
    LNV_REQUIRE(!lnv_node_is_null(c));
    LNV_CHECK(strcmp(lnv_node_machine_state(f.ui, a), "on") == 0);
    LNV_CHECK(strcmp(lnv_node_machine_state(f.ui, b), "off") == 0);
    LNV_CHECK(strcmp(lnv_node_machine_state(f.ui, c), "on") == 0);
    LNV_CHECK_OK(lnv_node_get(f.ui, lnv_node_first_child(f.ui, a), LNV_PROP_OPACITY, &v));
    LM_NEAR(v.u.f, 1.0f);
    LNV_CHECK_OK(lnv_node_get(f.ui, lnv_node_first_child(f.ui, c), LNV_PROP_OPACITY, &v));
    LM_NEAR(v.u.f, 1.0f);
    lm_rows_become_(&rows, "b1a1c1", "rows[0].on"); /* now the row of b */
    lm_step_(&f, 16);
    LNV_CHECK(strcmp(lnv_node_machine_state(f.ui, b), "on") == 0);
    LNV_CHECK_OK(lnv_node_get(f.ui, lnv_node_first_child(f.ui, b), LNV_PROP_OPACITY, &v));
    LNV_CHECK(v.u.f < 1.0f);
    lm_close_(&f);
}

/* What `when` takes away and brings back while the state says nothing of it: the machine finds the one that is there now. */
static void test_lm_comes_back(void)
{
    static const char UI[] =
        "--! lnvl 1\n"
        "{ Column;\n"
        "  { Text; id = \"late\"; when = bind \"m.late\"; opacity = 0.5; };\n"
        "  machine = { states = { off = {}; on = { [\"late.opacity\"] = 1; }; };\n"
        "              transitions = { { to = \"on\"; when = bind \"m.on\"; }; { to = \"off\"; }; }; timing = { duration = 0; }; };\n"
        "}\n";
    static const char ROWS[] =
        "--! lnvl 1\n"
        "{ Column; { Repeat; items = bind \"rows\"; key = \"id\";\n"
        "  { Row; { Text; id = \"t\"; when = bind \"item.on\"; opacity = 0.5; };\n"
        "    machine = { states = { off = {}; on = { [\"t.opacity\"] = 1; }; }; timing = { duration = 0; }; };\n"
        "  };\n"
        "}; }\n";
    LmFx_ f;
    LmRows_ rows;
    LnvNode row;
    LnvValue v;
    int round;
    LNV_REQUIRE(lm_open_(&f, true));
    lm_flag_(&f, "m.on", false);
    lm_flag_(&f, "m.late", true);
    LNV_REQUIRE(lm_load_(&f, UI, &f.doc) == LNV_OK);
    LNV_REQUIRE(lm_put_(&f) == LNV_OK);
    lm_step_(&f, 16);
    for (round = 0; round < 3; ++round) { /* from the second time on it has been on before; the last time in one frame */
        lm_flag_(&f, "m.late", false);
        if (round < 2) lm_step_(&f, 16);
        lm_flag_(&f, "m.late", true);
        lm_step_(&f, 16);
        LM_NEAR(lm_get_(&f, "late", LNV_PROP_OPACITY), 0.5f);
        lm_flag_(&f, "m.on", true);
        lm_step_(&f, 16);
        LM_NEAR(lm_get_(&f, "late", LNV_PROP_OPACITY), 1.0f);
        lm_flag_(&f, "m.on", false);
        lm_step_(&f, 16);
        LM_NEAR(lm_get_(&f, "late", LNV_PROP_OPACITY), 0.5f);
    }
    LNV_CHECK_EQ_INT(f.errors, 0);
    lm_close_(&f);

    memset(&rows, 0, sizeof(rows));
    rows.base.vtbl = &LM_ROWS_VTBL;
    rows.rows = "a1b1";
    LNV_REQUIRE(lm_open_(&f, true));
    f.model = &rows.base;
    LNV_REQUIRE(lm_load_(&f, ROWS, &f.doc) == LNV_OK);
    LNV_REQUIRE(lm_put_(&f) == LNV_OK);
    lm_step_(&f, 16);
    lm_rows_become_(&rows, "a1b0", "rows[1].on");
    lm_step_(&f, 16);
    lm_rows_become_(&rows, "a1b1", "rows[1].on");
    lm_step_(&f, 16);
    row = lnv_node_first_child(f.ui, lm_at_(&f, ""));
    LNV_CHECK_OK(lnv_node_machine_go(f.ui, lnv_node_next_sibling(f.ui, row), "on"));
    lm_step_(&f, 16);
    LNV_CHECK_OK(lnv_node_get(f.ui, lnv_node_first_child(f.ui, row), LNV_PROP_OPACITY, &v));
    LM_NEAR(v.u.f, 0.5f);
    LNV_CHECK_OK(lnv_node_get(f.ui, lnv_node_first_child(f.ui, lnv_node_next_sibling(f.ui, row)), LNV_PROP_OPACITY, &v));
    LM_NEAR(v.u.f, 1.0f);
    LNV_CHECK_EQ_INT(f.errors, 0);
    lm_close_(&f);
}

/* ==== Two for One Property =================================================================== */

static const char LM_TWO_LIB[] =
    "--! lnvl 1\n"
    "{ Library; { Component; name = \"Chip\"; { Panel;\n"
    "  machine = { states = { off = { [\"self.opacity\"] = 0.25; }; }; };\n"
    "}; }; }\n";

static void test_lm_clash(void)
{
    static const char NOW[] =
        "--! lnvl 1\n"
        "{ Column; id = \"page\"; uses = { \"res://lib.lnvl\" }; { Chip; id = \"chip\"; };\n"
        "  machine = { states = { a = { [\"chip.opacity\"] = 1; [\"self.opacity\"] = 0.5; }; }; };\n"
        "}\n";
    static const char LATER[] =
        "--! lnvl 1\n"
        "{ Column; id = \"page\"; uses = { \"res://lib.lnvl\" }; { Chip; id = \"chip\"; when = bind \"m.on\"; };\n"
        "  machine = { states = { a = { [\"chip.opacity\"] = 1; [\"chip.scale\"] = 0.5; [\"self.opacity\"] = 0.5; }; }; };\n"
        "}\n";
    LmFx_ f;
    LNV_REQUIRE(lm_open_(&f, true));
    f.lib.text = LM_TWO_LIB;
    LNV_REQUIRE(lm_load_(&f, NOW, &f.doc) == LNV_OK);
    LNV_CHECK_EQ_INT(lm_put_(&f), LNV_ERR_ALREADY_EXISTS);
    LNV_CHECK(f.inst == NULL);
    LNV_CHECK_EQ_INT(lnv_node_child_count(f.ui, lnv_ui_root(f.ui)), 0);
    LNV_CHECK(strstr(f.error, "opacity") != NULL && strstr(f.error, "chip") != NULL && strstr(f.error, "page") != NULL);
    lnv_layout_doc_release(f.doc);
    f.doc = NULL;

    /* If the node comes later, the one that is there with it keeps the property, and all else goes on. */
    f.errors = 0u;
    lm_flag_(&f, "m.on", false);
    LNV_REQUIRE(lm_load_(&f, LATER, &f.doc) == LNV_OK);
    LNV_REQUIRE(lm_put_(&f) == LNV_OK);
    lm_step_(&f, 16);
    LNV_CHECK_EQ_INT(f.errors, 0);
    lm_flag_(&f, "m.on", true);
    lm_step_(&f, 16);
    LNV_CHECK_EQ_INT(f.errors, 1);
    LNV_CHECK(strstr(f.error, "opacity") != NULL && strstr(f.error, "chip") != NULL && strstr(f.error, "page") != NULL);
    LM_NEAR(lm_get_(&f, "chip", LNV_PROP_OPACITY), 0.25f);
    LM_NEAR(lm_get_(&f, "chip", LNV_PROP_SCALE), 0.5f);
    LM_NEAR(lm_get_(&f, "", LNV_PROP_OPACITY), 0.5f);
    lm_step_(&f, 16);
    LNV_CHECK_EQ_INT(f.errors, 1);

    /* The same if it is a change of the document that brings it. */
    lnv_layout_instance_destroy(f.inst);
    f.inst = NULL;
    lnv_layout_doc_release(f.doc);
    f.doc = NULL;
    f.errors = 0u;
    LNV_REQUIRE(lm_load_(&f, "--! lnvl 1\n{ Column; id = \"page\"; uses = { \"res://lib.lnvl\" }; { Chip; id = \"chip\"; };\n"
                             "  machine = { states = { a = { [\"self.opacity\"] = 0.5; }; }; };\n}\n", &f.doc) == LNV_OK);
    LNV_REQUIRE(lm_put_(&f) == LNV_OK);
    lm_step_(&f, 16);
    LNV_REQUIRE(lm_reload_(&f, "--! lnvl 1\n{ Column; id = \"page\"; uses = { \"res://lib.lnvl\" }; { Chip; id = \"chip\"; };\n"
                               "  machine = { states = { a = { [\"chip.opacity\"] = 1; [\"chip.scale\"] = 0.5; [\"self.opacity\"] = 0.75; }; }; };\n}\n"));
    LNV_CHECK_EQ_INT(f.errors, 1);
    LM_NEAR(lm_get_(&f, "chip", LNV_PROP_OPACITY), 0.25f);
    LM_NEAR(lm_get_(&f, "chip", LNV_PROP_SCALE), 0.5f);
    LM_NEAR(lm_get_(&f, "", LNV_PROP_OPACITY), 0.75f);
    lm_close_(&f);
}

/* ==== The Same Document, Changed ============================================================= */

#define LM_BOX(MACHINE) "--! lnvl 1\n{ Column; { Panel; id = \"p\"; opacity = 0.125; }; " MACHINE " }\n"

static void test_lm_reload(void)
{
    static const char OLD[] = LM_BOX(
        "machine = { states = { off = {}; on = { [\"p.opacity\"] = 1; onEnter = \"enter\"; }; };\n"
        "            transitions = { { from = \"off\"; to = \"on\"; when = bind \"m.on\"; }; { from = \"on\"; to = \"off\"; on = \"stop\"; }; }; };");
    static const char NEW[] = LM_BOX(
        "machine = { states = { off = {}; more = {}; on = { [\"p.opacity\"] = bind \"m.much\"; onEnter = \"enter\"; }; };\n"
        "            transitions = { { from = \"off\"; to = \"more\"; when = bind \"m.on\"; }; { from = \"on\"; to = \"off\"; on = \"halt\"; }; }; };");
    static const char OTHER[] = LM_BOX(
        "machine = { states = { idle = { [\"p.opacity\"] = 0.75; }; }; };");
    LmFx_ f;
    LmHook_ enter = { &f, "enter" };
    LNV_REQUIRE(lm_open_(&f, true));
    LNV_CHECK_OK(lnv_ui_register_handler(f.ui, "enter", lm_handler_, &enter));
    lm_flag_(&f, "m.on", false);
    lm_num_(&f, "m.much", 0.5f);
    LNV_REQUIRE(lm_load_(&f, OLD, &f.doc) == LNV_OK);
    LNV_REQUIRE(lm_put_(&f) == LNV_OK);
    lm_flag_(&f, "m.on", true);
    lm_step_(&f, 16);
    lm_step_(&f, 500);
    LM_IN(&f, "", "on");
    LM_SEEN(&f, "enter");

    /* It stays in the state that has the name, though the state is another one, and nobody has entered it again. */
    LNV_REQUIRE(lm_reload_(&f, NEW));
    LM_IN(&f, "", "on");
    LM_NEAR(lm_get_(&f, "p", LNV_PROP_OPACITY), 0.5f);
    lm_step_(&f, 16);
    LM_SEEN(&f, "");
    LNV_CHECK_EQ_INT(lnv_node_machine_fire(f.ui, lm_at_(&f, ""), "stop"), LNV_ERR_NOT_FOUND);
    f.errors = 0u;
    lm_num_(&f, "m.much", 0.25f);
    lm_step_(&f, 16);
    lm_step_(&f, 500);
    LM_NEAR(lm_get_(&f, "p", LNV_PROP_OPACITY), 0.25f);

    /* No such state any more: where the new one begins. */
    LNV_REQUIRE(lm_reload_(&f, OTHER));
    LM_IN(&f, "", "idle");
    LM_NEAR(lm_get_(&f, "p", LNV_PROP_OPACITY), 0.75f);

    LNV_REQUIRE(lm_reload_(&f, LM_BOX("")));
    LNV_CHECK(lnv_node_machine_state(f.ui, lm_at_(&f, "")) == NULL);
    LM_NEAR(lm_get_(&f, "p", LNV_PROP_OPACITY), 0.125f);
    LNV_CHECK(!lm_machine_has_(&f, "p", LNV_PROP_OPACITY));
    lm_num_(&f, "m.much", 1.0f);
    lm_step_(&f, 16);
    LM_NEAR(lm_get_(&f, "p", LNV_PROP_OPACITY), 0.125f);

    LNV_REQUIRE(lm_reload_(&f, OLD));
    LM_IN(&f, "", "on");
    LM_NEAR(lm_get_(&f, "p", LNV_PROP_OPACITY), 1.0f);
    LNV_CHECK_EQ_INT(f.errors, 0);
    lm_close_(&f);
}

/* With another model it is a page of something else: nothing travels from the one to the other. */
static void test_lm_other_model(void)
{
    static const char UI[] = LM_BOX(
        "machine = { states = { off = {}; on = { [\"p.opacity\"] = bind \"m.much\"; }; };\n"
        "            transitions = { { to = \"on\"; when = bind \"m.on\"; }; { to = \"off\"; }; }; };");
    LmFx_ f;
    LnvStore *other = NULL;
    LnvValue v = lnv_value_bool(true);
    LNV_REQUIRE(lm_open_(&f, true));
    lm_flag_(&f, "m.on", false);
    LNV_REQUIRE(lm_load_(&f, UI, &f.doc) == LNV_OK);
    LNV_REQUIRE(lm_put_(&f) == LNV_OK);
    lm_step_(&f, 16);
    LNV_REQUIRE(lnv_store_create(f.data_ctx, NULL, &other) == LNV_OK);
    LNV_CHECK_OK(lnv_store_set(other, "m.on", &v));
    v = lnv_value_float(0.75f);
    LNV_CHECK_OK(lnv_store_set(other, "m.much", &v));
    LNV_CHECK_OK(lnv_layout_instance_set_model(f.inst, lnv_store_model(other)));
    LM_IN(&f, "", "on");
    LM_NEAR(lm_get_(&f, "p", LNV_PROP_OPACITY), 0.75f);
    lm_flag_(&f, "m.on", false); /* nobody listens to that one now */
    lm_step_(&f, 16);
    LM_IN(&f, "", "on");
    LNV_CHECK_OK(lnv_layout_instance_set_model(f.inst, NULL));
    LM_IN(&f, "", "off");
    LM_NEAR(lm_get_(&f, "p", LNV_PROP_OPACITY), 0.125f);
    LNV_CHECK_OK(lnv_layout_instance_set_model(f.inst, lnv_store_model(f.data)));

    /* Nothing says how much: the property has its own value until something does. What is read once stays what it was. */
    lnv_layout_instance_destroy(f.inst);
    f.inst = NULL;
    lnv_layout_doc_release(f.doc);
    f.doc = NULL;
    lm_flag_(&f, "m.on", true);
    lm_num_(&f, "m.size", 0.5f);
    LNV_REQUIRE(lm_load_(&f, LM_BOX("machine = { states = { on = { [\"p.opacity\"] = bind \"m.absent\"; [\"p.scale\"] = bind { \"m.size\", mode = \"onetime\" }; }; }; };"), &f.doc) == LNV_OK);
    LNV_REQUIRE(lm_put_(&f) == LNV_OK);
    lm_step_(&f, 16);
    LM_NEAR(lm_get_(&f, "p", LNV_PROP_OPACITY), 0.125f);
    LM_NEAR(lm_get_(&f, "p", LNV_PROP_SCALE), 0.5f);
    v = lnv_value_float(0.25f);
    LNV_CHECK_OK(lnv_store_set(other, "m.size", &v));
    LNV_CHECK_OK(lnv_layout_instance_set_model(f.inst, lnv_store_model(other)));
    LM_NEAR(lm_get_(&f, "p", LNV_PROP_SCALE), 0.5f);
    LNV_CHECK_OK(lnv_store_set(other, "m.absent", &v));
    lm_step_(&f, 16);
    LM_NEAR(lm_get_(&f, "p", LNV_PROP_OPACITY), 0.25f);
    LNV_CHECK_OK(lnv_layout_instance_set_model(f.inst, lnv_store_model(f.data)));
    lnv_store_destroy(other);
    lm_close_(&f);
}

/* ==== Where Values Come From ================================================================= */

static void test_lm_values(void)
{
    static const char LIB[] =
        "--! lnvl 1\n"
        "{ Library; { Component; name = \"Box\"; params = { wide = \"Length\", say = \"String\" };\n"
        "  { Column; { Panel; id = \"p\"; width = 10; height = 10; }; { Text; id = \"t\"; text = \"own\"; }; { Text; id = \"u\"; }; { Text; id = \"w\"; };\n"
        "    machine = { states = { off = {}; on = { [\"p.width\"] = param \"wide\"; [\"p.height\"] = bind \"m.high\"; [\"p.background\"] = theme \"color.accent\";\n"
        "                                            [\"t.text\"] = tr \"hello\"; [\"u.text\"] = param \"say\"; [\"u.opacity\"] = bind { \"m.once\", mode = \"onetime\" };\n"
        "                                            [\"w.text\"] = bind \"m.word\"; [\"w.opacity\"] = bind { \"m.gone\", fallback = 0.25 }; }; };\n"
        "                transitions = { { to = \"on\"; when = bind \"m.on\"; }; { to = \"off\"; }; }; timing = { duration = 0; }; };\n"
        "  };\n"
        "}; }\n";
    static const char UI[] =
        "--! lnvl 1\n"
        "{ Column; uses = { \"res://lib.lnvl\" }; { Box; id = \"b\"; wide = 40; say = tr \"bye\"; }; }\n";
    LmFx_ f;
    LnvTheme *theme = NULL;
    LnvValue v, accent;
    LNV_REQUIRE(lm_open_(&f, true));
    f.lib.text = LIB;
    LNV_REQUIRE(lnv_theme_create_builtin(f.ctx, LNV_BUILTIN_THEME_DARK, NULL, &theme) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_set_theme(f.ui, theme));
    LNV_CHECK_OK(lnv_theme_token(theme, "color.accent", &accent));
    lnv_theme_release(theme);
    lm_flag_(&f, "m.on", true);
    lm_num_(&f, "m.high", 30.0f);
    lm_num_(&f, "m.once", 0.5f);
    lm_word_(&f, "m.word", "one");
    LNV_REQUIRE(lm_load_(&f, UI, &f.doc) == LNV_OK);
    LNV_REQUIRE(lm_put_(&f) == LNV_OK);
    lm_step_(&f, 16);
    LM_NEAR(lm_get_(&f, "b/p", LNV_PROP_WIDTH), 40.0f);
    LM_NEAR(lm_get_(&f, "b/p", LNV_PROP_HEIGHT), 30.0f);
    LNV_CHECK_OK(lnv_node_get(f.ui, lm_at_(&f, "b/p"), LNV_PROP_BACKGROUND, &v));
    LNV_CHECK(v.type == LNV_VALUE_BRUSH && memcmp(&v.u.brush.color, &accent.u.color, sizeof(accent.u.color)) == 0);
    LNV_CHECK(lm_text_(&f, "b/t", "en:hello"));
    LNV_CHECK(lm_text_(&f, "b/u", "en:bye"));
    LNV_CHECK(lm_text_(&f, "b/w", "one"));
    LM_NEAR(lm_get_(&f, "b/u", LNV_PROP_OPACITY), 0.5f);
    LM_NEAR(lm_get_(&f, "b/w", LNV_PROP_OPACITY), 0.25f);

    f.lang = "de";
    LNV_CHECK_OK(lnv_layout_instance_retranslate(f.inst));
    lm_num_(&f, "m.high", 50.0f);
    lm_num_(&f, "m.once", 1.0f);
    lm_word_(&f, "m.word", "two");
    lm_step_(&f, 16);
    LNV_CHECK(lm_text_(&f, "b/t", "de:hello"));
    LNV_CHECK(lm_text_(&f, "b/u", "de:bye"));
    LNV_CHECK(lm_text_(&f, "b/w", "two"));
    LM_NEAR(lm_get_(&f, "b/p", LNV_PROP_HEIGHT), 50.0f);
    LM_NEAR(lm_get_(&f, "b/u", LNV_PROP_OPACITY), 0.5f);
    LNV_CHECK_EQ_INT(f.told, 0);

    /* What is no value for the property is told once, and the state keeps the last one that was. */
    lm_word_(&f, "m.high", "tall");
    lm_step_(&f, 16);
    LM_NEAR(lm_get_(&f, "b/p", LNV_PROP_HEIGHT), 50.0f);
    LNV_CHECK_EQ_INT(f.told, 1);
    lm_num_(&f, "m.high", 20.0f);
    lm_step_(&f, 16);
    LM_NEAR(lm_get_(&f, "b/p", LNV_PROP_HEIGHT), 20.0f);

    lm_flag_(&f, "m.on", false);
    lm_step_(&f, 16);
    LNV_CHECK(lm_text_(&f, "b/t", "own"));
    LM_NEAR(lm_get_(&f, "b/p", LNV_PROP_WIDTH), 10.0f);
    lm_close_(&f);
}

/* ==== Handlers and Commands ================================================================== */

static const char LM_TELLS[] = LM_BOX(
    "machine = { states = { off = { onLeave = \"leave\"; }; on = { [\"p.opacity\"] = 1; onEnter = \"enter\"; onLeave = cmd \"lm.go\"; }; };\n"
    "            transitions = { { to = \"on\"; when = bind \"m.on\"; }; { to = \"off\"; }; }; };");

static bool lm_tells_(LmFx_ *f, LmHook_ hooks[2])
{
    LnvCommandDesc cd = lnv_command_desc_default();
    LnvCommand cmd;
    if (!lm_open_(f, true)) return false;
    hooks[0].f = hooks[1].f = f;
    hooks[0].name = "enter";
    hooks[1].name = "leave";
    LNV_CHECK_OK(lnv_ui_register_handler(f->ui, "enter", lm_handler_, &hooks[0]));
    LNV_CHECK_OK(lnv_ui_register_handler(f->ui, "leave", lm_handler_, &hooks[1]));
    cd.name = "lm.go";
    cd.execute = lm_run_;
    cd.user = f;
    LNV_CHECK_OK(lnv_ui_command_create(f->ui, &cd, &cmd));
    lm_flag_(f, "m.on", false);
    return lm_load_(f, LM_TELLS, &f->doc) == LNV_OK && lm_put_(f) == LNV_OK;
}

static void test_lm_handlers(void)
{
    LmFx_ f;
    LmHook_ hooks[2];
    LNV_REQUIRE(lm_tells_(&f, hooks));
    lm_step_(&f, 16);
    LM_SEEN(&f, "");           /* where it begins nobody has entered */
    lm_flag_(&f, "m.on", true);
    lm_step_(&f, 16);
    LM_SEEN(&f, "leave enter");
    lm_flag_(&f, "m.on", false);
    lm_step_(&f, 16);
    LM_SEEN(&f, "command");
    lm_close_(&f);

    /* The page may go in either of them. */
    LNV_REQUIRE(lm_tells_(&f, hooks));
    f.end_in_handler = true;
    lm_flag_(&f, "m.on", true);
    lm_step_(&f, 16);
    LM_SEEN(&f, "leave");
    LNV_CHECK(f.inst == NULL);
    lm_step_(&f, 16);
    lm_flag_(&f, "m.on", false);
    lm_close_(&f);
    LNV_REQUIRE(lm_tells_(&f, hooks));
    lm_flag_(&f, "m.on", true);
    LNV_CHECK_OK(lnv_node_machine_settle(f.ui, lm_at_(&f, "")));
    f.end_in_handler = true;
    LNV_CHECK_OK(lnv_node_machine_go(f.ui, lm_at_(&f, ""), "off"));
    LNV_CHECK_OK(lnv_node_machine_settle(f.ui, lm_at_(&f, "")));
    lm_step_(&f, 16);
    LNV_CHECK(strstr(f.seen, "command") == NULL || f.inst != NULL);
    lm_close_(&f);
}

/* ==== What Can Go Wrong ====================================================================== */

/* What a program finds that has never called lnv_layout_enable_machines: `lnv_layout_machine_ops_` says which code there is, and this
 * program has had it since another test. */
static void test_lm_not_enabled(void)
{
    static const char PLAIN[] = "--! lnvl 1\n{ Panel; id = \"p\"; opacity = 0.5; }";
    static const char UI[] = "--! lnvl 1\n{ Panel; id = \"p\";\n  machine = { states = { on = { [\"self.opacity\"] = 1; }; }; };\n}";
    void *code = lnv_atomic_load_ptr(&lnv_layout_machine_ops_, LNV_ORDER_ACQUIRE);
    LnvLayoutDiagList *diags = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutDiag d;
    uint8_t *bytes = NULL;
    size_t len = 0u;
    LmFx_ f;
    LNV_REQUIRE(lm_encode_(UI, &bytes, &len) == LNV_OK);
    LNV_REQUIRE(lm_open_(&f, false));
    lnv_atomic_store_ptr(&lnv_layout_machine_ops_, NULL, LNV_ORDER_RELEASE);

    LNV_CHECK_EQ_INT(lnv_layout_load_text(f.ctx, UI, sizeof(UI) - 1u, NULL, &doc, &diags), LNV_ERR_PARSE);
    memset(&d, 0, sizeof(d));
    LNV_CHECK(doc == NULL && lnv_layout_diag_count(diags) == 1u && lnv_layout_diag_get(diags, 0u, &d) == LNV_OK);
    LNV_CHECK(d.code != NULL && strcmp(d.code, "LNVL3015") == 0 && d.line == 3u);
    LNV_CHECK(d.hint != NULL && strstr(d.hint, "lnv_layout_enable_machines") != NULL && strstr(d.hint, "before") != NULL);
    lnv_layout_diag_list_destroy(diags);
    diags = NULL;
    LNV_CHECK_EQ_INT(lnv_layout_load_binary(f.ctx, bytes, len, NULL, &doc, &diags), LNV_ERR_PRECONDITION);
    memset(&d, 0, sizeof(d));
    LNV_CHECK(doc == NULL && lnv_layout_diag_count(diags) == 1u && lnv_layout_diag_get(diags, 0u, &d) == LNV_OK);
    LNV_CHECK(d.message != NULL && strstr(d.message, "lnv_layout_enable_machines") != NULL && strstr(d.message, "before") != NULL);
    lnv_layout_diag_list_destroy(diags);
    LNV_CHECK_EQ_INT(lnv_layout_load_binary(f.ctx, bytes, len, NULL, &doc, NULL), LNV_ERR_PRECONDITION);   /* and for who does not ask */
    LNV_CHECK(strstr(lnv_context_last_error(f.ctx), "lnv_layout_enable_machines") != NULL);

    /* Everything else goes on without that code: build, another model, another text, away with it. */
    LNV_REQUIRE(lm_load_(&f, PLAIN, &f.doc) == LNV_OK && lm_put_(&f) == LNV_OK);
    LNV_CHECK_OK(lnv_layout_instance_set_model(f.inst, lnv_store_model(f.data)));
    LNV_CHECK(lm_reload_(&f, "--! lnvl 1\n{ Panel; id = \"p\"; opacity = 0.25; { Panel; }; }"));
    LM_NEAR(lm_get_(&f, "p", LNV_PROP_OPACITY), 0.25f);
    LNV_CHECK_EQ_INT(lm_load_(&f, UI, &doc), LNV_ERR_PARSE);
    lnv_layout_instance_destroy(f.inst);
    f.inst = NULL;
    lnv_layout_doc_release(f.doc);
    f.doc = NULL;

    LNV_CHECK_OK(lnv_layout_enable_machines_binary(f.ui));   /* only the compiled ones, */
    LNV_CHECK_EQ_INT(lm_load_(&f, UI, &doc), LNV_ERR_PARSE);
    LNV_REQUIRE(lnv_layout_load_binary(f.ctx, bytes, len, NULL, &f.doc, NULL) == LNV_OK);
    LNV_CHECK_OK(lm_put_(&f));
    LM_NEAR(lm_get_(&f, "p", LNV_PROP_OPACITY), 1.0f);
    lnv_layout_instance_destroy(f.inst);
    f.inst = NULL;
    lnv_layout_doc_release(f.doc);
    f.doc = NULL;
    LNV_CHECK_OK(lnv_layout_enable_machines(f.ui));          /* all, */
    LNV_CHECK_OK(lnv_layout_enable_machines_binary(f.ui));   /* and it does not get less again */
    LNV_REQUIRE(lm_load_(&f, UI, &f.doc) == LNV_OK);
    LNV_CHECK_OK(lm_put_(&f));
    LM_NEAR(lm_get_(&f, "p", LNV_PROP_OPACITY), 1.0f);
    LNV_CHECK_OK(lnv_layout_load_binary(f.ctx, bytes, len, NULL, &doc, NULL));
    lnv_layout_doc_release(doc);
    LNV_CHECK_EQ_INT(lnv_layout_enable_machines(NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_layout_enable_machines_binary(NULL), LNV_ERR_INVALID_ARGUMENT);
    if (code != NULL) lnv_atomic_store_ptr(&lnv_layout_machine_ops_, code, LNV_ORDER_RELEASE);
    lnv_free(lnv_default_allocator(), bytes, len, 1u);
    lm_close_(&f);
}

/* Each UI has its own: that another one has them helps only to load. */
static void test_lm_not_enabled_in_this_ui(void)
{
    static const char UI[] = LM_BOX("machine = { states = { on = { [\"p.opacity\"] = 1; }; }; };");
    LmFx_ f, other;
    LNV_REQUIRE(lm_open_(&other, true) && lm_open_(&f, false));
    LNV_REQUIRE(lm_load_(&f, UI, &f.doc) == LNV_OK);
    LNV_CHECK_EQ_INT(lm_put_(&f), LNV_ERR_PRECONDITION);
    LNV_CHECK(strstr(f.error, "lnv_layout_enable_machines") != NULL);
    LNV_CHECK_EQ_INT(lnv_node_child_count(f.ui, lnv_ui_root(f.ui)), 0);
    LNV_CHECK_OK(lnv_layout_enable_machines(f.ui));
    LNV_CHECK_OK(lm_put_(&f));
    LM_NEAR(lm_get_(&f, "p", LNV_PROP_OPACITY), 1.0f);
    lm_close_(&f);
    lm_close_(&other);
}

/* The application may put its own machine on the node: the layout lets it. */
static void test_lm_the_application_takes_over(void)
{
    static const char UI[] = LM_BOX(
        "machine = { states = { off = {}; on = { [\"p.opacity\"] = bind \"m.much\"; }; };\n"
        "            transitions = { { to = \"on\"; when = bind \"m.on\"; }; { to = \"off\"; }; }; };");
    const LnvMachineSetter half = { "p", "opacity", { LNV_VALUE_FLOAT, { 0 } }, "much" };
    LnvMachineInput input;
    LnvMachineState state;
    LnvMachineDesc d = lnv_machine_desc_default();
    LnvMachine *mine = NULL;
    LmFx_ f;
    memset(&input, 0, sizeof(input));
    input.name = "much";
    input.initial = lnv_value_float(0.5f);
    memset(&state, 0, sizeof(state));
    state.name = "mine";
    state.setters = &half;
    state.setter_count = 1u;
    d.states = &state;
    d.state_count = 1u;
    d.inputs = &input;
    d.input_count = 1u;
    LNV_REQUIRE(lm_open_(&f, true));
    lm_flag_(&f, "m.on", true);
    lm_num_(&f, "m.much", 1.0f);
    LNV_REQUIRE(lm_load_(&f, UI, &f.doc) == LNV_OK);
    LNV_REQUIRE(lm_put_(&f) == LNV_OK);
    LM_NEAR(lm_get_(&f, "p", LNV_PROP_OPACITY), 1.0f);
    LNV_CHECK_OK(lnv_machine_create(f.ctx, &d, &mine));
    LNV_CHECK_OK(lnv_node_set_machine(f.ui, lm_at_(&f, ""), mine));
    lnv_machine_release(mine);
    LM_IN(&f, "", "mine");
    LNV_CHECK_OK(lnv_node_machine_settle(f.ui, lm_at_(&f, "")));
    lm_num_(&f, "m.much", 0.125f);
    lm_step_(&f, 16);
    lm_step_(&f, 500);
    LM_NEAR(lm_get_(&f, "p", LNV_PROP_OPACITY), 0.5f);
    LNV_CHECK_EQ_INT(f.told, 0);
    lm_close_(&f);
}

static void test_lm_out_of_memory(void)
{
    static const char NEW[] =
        "--! lnvl 1\n"
        "{ Column; uses = { \"res://lib.lnvl\" };\n"
        "  { PlayButton; id = \"one\"; status = bind \"player.status\"; };\n"
        "  machine = { states = { a = { [\"one.opacity\"] = 0.5; }; }; };\n"
        "}\n";
    static const char UI[] =
        "--! lnvl 1\n"
        "{ Column; uses = { \"res://lib.lnvl\" };\n"
        "  { PlayButton; id = \"one\"; status = bind \"player.status\"; };\n"
        "}\n";
    LnvLayoutDoc *other = NULL;
    LmFx_ f;
    int64_t at;
    bool done = false;
    LNV_REQUIRE(lm_open_(&f, true));
    f.lib.text = LM_PLAY_LIB;
    lm_word_(&f, "player.status", "loading");
    for (at = 0; at < 600 && !done; ++at) {
        LnvResult r;
        LNV_REQUIRE(lm_load_(&f, UI, &f.doc) == LNV_OK);    /* a new one each time: it keeps the machine */
        f.count.failed = false;
        f.count.fail_after = at;
        r = lm_put_(&f);
        f.count.fail_after = -1;
        done = !f.count.failed;
        if (r != LNV_OK) {
            LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
            LNV_CHECK_EQ_INT(lnv_node_child_count(f.ui, lnv_ui_root(f.ui)), 0);
            LNV_CHECK_OK(lm_put_(&f));
        }
        LM_IN(&f, "one", "loading");
        LM_NEAR(lm_get_(&f, "one/ring", LNV_PROP_OPACITY), 1.0f);
        lnv_layout_instance_destroy(f.inst);
        f.inst = NULL;
        lnv_layout_doc_release(f.doc);
        f.doc = NULL;
    }
    LNV_CHECK(done && at > 40);

    /* A reload that fails says so, and the next one is as good as ever. */
    done = false;
    LNV_REQUIRE(lm_load_(&f, NEW, &other) == LNV_OK);
    for (at = 0; at < 600 && !done; ++at) {
        LnvResult r;
        LNV_REQUIRE(lm_load_(&f, UI, &f.doc) == LNV_OK);
        LNV_REQUIRE(lm_put_(&f) == LNV_OK);
        f.count.failed = false;
        f.count.fail_after = at;
        r = lnv_layout_apply_patch(f.inst, other, NULL);
        f.count.fail_after = -1;
        done = !f.count.failed;
        if (r != LNV_OK) {
            LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
            lm_step_(&f, 16);
            LNV_CHECK_OK(lnv_layout_apply_patch(f.inst, other, NULL));
        }
        LM_IN(&f, "one", "loading");
        LM_NEAR(lm_get_(&f, "one", LNV_PROP_OPACITY), 0.5f);
        LM_NEAR(lm_get_(&f, "one/ring", LNV_PROP_OPACITY), 1.0f);
        lnv_layout_instance_destroy(f.inst);
        f.inst = NULL;
        lnv_layout_doc_release(f.doc);
        f.doc = NULL;
    }
    LNV_CHECK(done && at > 25);
    lnv_layout_doc_release(other);
    lm_close_(&f);
}

/* A value that there was no memory for comes with the next update. */
static void test_lm_no_memory_for_a_value(void)
{
    static const char UI[] = LM_BOX(
        "{ Text; id = \"t\"; };\n"
        "machine = { states = { off = {}; on = { [\"t.text\"] = bind \"m.word\"; }; };\n"
        "            transitions = { { to = \"on\"; when = bind \"m.word ~= ''\"; }; { to = \"off\"; }; }; timing = { duration = 0; }; };");
    static const char WORDS[2][64] = { "a word that is too long for the place beside the value: one", "a word that is too long for the place beside the value: two" };
    LmFx_ f;
    int64_t at;
    bool done = false;
    LNV_REQUIRE(lm_open_(&f, true));
    lm_word_(&f, "m.word", "");
    LNV_REQUIRE(lm_load_(&f, UI, &f.doc) == LNV_OK);
    LNV_REQUIRE(lm_put_(&f) == LNV_OK);
    lm_step_(&f, 16);
    f.count.once = true;
    for (at = 0; at < 40 && !done; ++at) {
        lm_word_(&f, "m.word", "");
        lm_step_(&f, 16);
        f.count.failed = false;
        f.count.fail_after = at;
        lm_word_(&f, "m.word", WORDS[at % 2]);
        f.count.fail_after = -1;
        done = !f.count.failed;
        lm_step_(&f, 16);
        lm_step_(&f, 16);
        LM_IN(&f, "", "on");
        LNV_CHECK(lm_text_(&f, "t", WORDS[at % 2]));
    }
    LNV_CHECK(done && at > 1);
    lm_close_(&f);
}

static void lm_put32_(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/* A file that somebody has changed, with a sum that is right: it is refused, or the layout does something else, and that is all. */
static void test_lm_changed_file(void)
{
    LmFx_ f;
    LmHook_ refresh = { &f, "refresh" };
    uint8_t *bin = NULL, *bad;
    size_t len = 0u, at, first = 0u, size = 0u;
    uint32_t i, shown = 0u, refused = 0u;
    float seen[128];
    LNV_REQUIRE(lm_encode_(LM_PULL, &bin, &len) == LNV_OK);
    bad = (uint8_t *)malloc(len);
    LNV_REQUIRE(bad != NULL);
    for (i = 0u; i < ((uint32_t)bin[30] | (uint32_t)bin[31] << 8); ++i) {
        const uint8_t *e = bin + 64u + (size_t)i * 16u;
        if (memcmp(e, "MACH", 4u) != 0) continue;
        first = (size_t)e[8] | (size_t)e[9] << 8 | (size_t)e[10] << 16;
        size = (size_t)e[12] | (size_t)e[13] << 8 | (size_t)e[14] << 16;
    }
    LNV_REQUIRE(size > 0u && first + size <= len);
    LNV_REQUIRE(lm_open_(&f, true));
    LNV_CHECK_OK(lnv_ui_register_handler(f.ui, "refresh", lm_handler_, &refresh));
    lm_flag_(&f, "pull.held", false);
    lm_num_(&f, "pull.distance", 0.0f);
    for (at = first; at < first + size; ++at) {
        memcpy(bad, bin, len);
        bad[at] ^= (uint8_t)(1u << (at * 7u % 8u));
        lm_put32_(bad + 24, 0u);
        lm_put32_(bad + 24, lnvl_crc32c(bad, len));
        f.doc = NULL;
        if (lnv_layout_load_binary(f.ctx, bad, len, NULL, &f.doc, NULL) != LNV_OK || lm_put_(&f) != LNV_OK) {
            refused++;
        } else {
            shown++;
            if (shown % 8u == 0u) (void)lm_pull_(&f, seen);
            else lm_step_(&f, 16);
            lnv_layout_instance_destroy(f.inst);
            f.inst = NULL;
        }
        f.seen[0] = '\0';
        lnv_layout_doc_release(f.doc);
        LNV_CHECK_EQ_INT(lnv_node_child_count(f.ui, lnv_ui_root(f.ui)), 0);
    }
    f.doc = NULL;
    LNV_CHECK(shown > 20u && refused > 20u);
    lm_close_(&f);
    free(bad);
    lnv_free(lnv_default_allocator(), bin, len, 1u);
}

/* The value of one property for another one, which has another type: no compiler writes that, so nobody reads it. */
static void test_lm_exchanged_inputs(void)
{
    static const char UI[] =
        "--! lnvl 1\n"
        "{ Column;\n"
        "  { Column; id = \"late\"; when = bind \"m.late\"; };\n"
        "  machine = { states = { on = { [\"late.background\"] = bind \"m.color\"; [\"late.width\"] = bind \"m.w\"; [\"late.height\"] = bind \"m.h\"; }; }; };\n"
        "}\n";
    static const char *const NAMES[] = { "background", "width", "height" };
    const LnvAllocator *al = lnv_default_allocator();
    uint32_t round, i, k;
    for (round = 0u; round < 3u; ++round) { /* as it was; two lengths; a length and a color */
        LmFx_ f;
        LnvlCst *cst = NULL;
        LnvlSemaDoc *doc = NULL;
        LnvlSemaDiagList *diags = NULL;
        uint8_t *bytes = NULL;
        size_t len = 0u;
        uint32_t set[3] = { 0u, 0u, 0u }, input;
        const LnvValue color = lnv_value_color(lnv_color8(1u, 2u, 3u, 255u));
        LNV_REQUIRE(lnvl_parse(al, UI, strlen(UI), LNVL_PARSE_DEFAULT, &cst) == LNV_OK);
        LNV_REQUIRE(lnvl_sema_analyze(al, cst, NULL, &doc, &diags) == LNV_OK && doc != NULL);
        LNV_REQUIRE(doc->mach_set_count == 3u);
        for (i = 0u; i < 3u; ++i) {
            for (k = 0u; k < 3u; ++k) {
                if (strcmp(doc->strings[doc->syms[doc->mach_sets[i].sym_prop].name_str], NAMES[k]) == 0) set[k] = i;
            }
        }
        if (round > 0u) {
            k = round == 1u ? set[2] : set[0];
            input = doc->mach_sets[set[1]].input;
            doc->mach_sets[set[1]].input = doc->mach_sets[k].input;
            doc->mach_sets[k].input = input;
        }
        LNV_REQUIRE(lnvl_binary_encode(doc, false, al, &bytes, &len) == LNV_OK);
        LNV_REQUIRE(lm_open_(&f, true));
        LNV_CHECK_OK(lnv_store_set(f.data, "m.color", &color));
        lm_num_(&f, "m.w", 12.0f);
        lm_num_(&f, "m.h", 24.0f);
        lm_flag_(&f, "m.late", false);
        if (round == 2u) {
            LNV_CHECK_EQ_INT(lnv_layout_load_binary(f.ctx, bytes, len, NULL, &f.doc, NULL), LNV_ERR_INVALID_DATA);
        } else {
            LNV_REQUIRE(lnv_layout_load_binary(f.ctx, bytes, len, NULL, &f.doc, NULL) == LNV_OK);
            LNV_REQUIRE(lm_put_(&f) == LNV_OK);
            lm_step_(&f, 16);
            lm_flag_(&f, "m.late", true);
            lm_step_(&f, 16);
            LM_NEAR(lm_get_(&f, "late", LNV_PROP_WIDTH), round == 0u ? 12.0f : 24.0f);
            LM_NEAR(lm_get_(&f, "late", LNV_PROP_HEIGHT), round == 0u ? 24.0f : 12.0f);
            LNV_CHECK_EQ_INT(f.errors, 0);
        }
        lm_close_(&f);
        lnv_free(al, bytes, len, 1u);
        lnvl_sema_diag_list_destroy(diags);
        lnvl_sema_doc_destroy(doc);
        lnvl_cst_destroy(cst);
    }
}

/* A trigger has a name and no binding: a file that says otherwise has the number of the name where the number of a binding would be. */
static void test_lm_trigger_with_a_binding(void)
{
    const LnvAllocator *al = lnv_default_allocator();
    uint32_t round, i;
    for (round = 0u; round < 2u; ++round) { /* as it was; changed */
        LmFx_ f;
        LnvlCst *cst = NULL;
        LnvlSemaDoc *doc = NULL;
        LnvlSemaDiagList *diags = NULL;
        uint8_t *bytes = NULL;
        size_t len = 0u;
        uint32_t triggers = 0u;
        LNV_REQUIRE(lnvl_parse(al, LM_PULL, strlen(LM_PULL), LNVL_PARSE_DEFAULT, &cst) == LNV_OK);
        LNV_REQUIRE(lnvl_sema_analyze(al, cst, NULL, &doc, &diags) == LNV_OK && doc != NULL);
        for (i = 0u; i < doc->mach_input_count; ++i) {
            if (doc->mach_inputs[i].kind != LNVL_MACH_INPUT_TRIGGER) continue;
            LNV_CHECK_EQ_INT(doc->mach_inputs[i].is_bind, 0);
            doc->mach_inputs[i].is_bind = (uint8_t)round;
            triggers++;
        }
        LNV_CHECK(triggers > 0u);
        LNV_REQUIRE(lnvl_binary_encode(doc, false, al, &bytes, &len) == LNV_OK);
        LNV_REQUIRE(lm_open_(&f, true));
        LNV_CHECK_EQ_INT(lnv_layout_load_binary(f.ctx, bytes, len, NULL, &f.doc, NULL), round == 0u ? LNV_OK : LNV_ERR_INVALID_DATA);
        lm_close_(&f);
        lnv_free(al, bytes, len, 1u);
        lnvl_sema_diag_list_destroy(diags);
        lnvl_sema_doc_destroy(doc);
        lnvl_cst_destroy(cst);
    }
}

/* What the control changes itself no state can have. The compiler says so before the program runs, for the same properties. */
static void test_lm_what_the_user_changes(void)
{
    const LnvlSchemaTable *schema = lnvl_builtin_schema();
    uint32_t w, p, both = 0u, free_ones = 0u;
    LmFx_ f;
    LNV_REQUIRE(lm_open_(&f, true));
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(f.ui, LNV_WIDGETS_PRO) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_register_widget_date_time_picker(f.ui));
    LNV_CHECK_OK(lnv_ui_register_widget_color_well(f.ui));
    LNV_CHECK_OK(lnv_ui_register_widget_font_picker(f.ui));
    for (w = 0u; w < schema->widget_count; ++w) {
        LnvWidgetClassId cls = 0u;
        LnvNode n = { 0u };
        if (schema->widgets[w].is_abstract || lnv_ui_find_widget(f.ui, schema->widgets[w].name, &cls) != LNV_OK) continue;
        if (lnv_node_create(f.ui, cls, &n) != LNV_OK) continue;
        for (p = 0u; p < schema->prop_count; ++p) {
            const LnvlSchemaProp *prop = &schema->props[p];
            LnvlCst *cst = NULL;
            LnvlSemaDoc *doc = NULL;
            LnvlSemaDiagList *diags = NULL;
            LnvMachineSetter set;
            LnvMachineState state;
            LnvMachineDesc d = lnv_machine_desc_default();
            LnvMachine *m = NULL;
            char text[256];
            bool refused, said = false;
            uint32_t i;
            for (i = 0u; i < p && schema->props[i].id != prop->id; ++i) {}
            if (i < p) continue; /* the table has it once for each class that brings it */
            if ((prop->flags & LNVL_PROP_FLAG_C_ONLY) != 0u || !lnv_ui_widget_has_property(f.ui, cls, prop->id)) continue;
            memset(&set, 0, sizeof(set));
            memset(&state, 0, sizeof(state));
            set.property = prop->name;
            if (lnv_node_get(f.ui, n, prop->id, &set.value) != LNV_OK) continue;
            state.name = "a";
            state.setters = &set;
            state.setter_count = 1u;
            d.states = &state;
            d.state_count = 1u;
            if (lnv_machine_create(f.ctx, &d, &m) != LNV_OK) continue;
            f.error[0] = '\0';
            refused = lnv_node_set_machine(f.ui, n, m) != LNV_OK && strstr(f.error, "the user could not") != NULL;
            LNV_CHECK_OK(lnv_node_set_machine(f.ui, n, NULL));
            lnv_machine_release(m);

            (void)snprintf(text, sizeof(text), "--! lnvl 1\n{ %s; machine = { states = { a = { [\"self.%s\"] = bind \"m.x\"; }; }; }; }", schema->widgets[w].name, prop->name);
            LNV_REQUIRE(lnvl_parse(lnv_default_allocator(), text, strlen(text), LNVL_PARSE_DEFAULT, &cst) == LNV_OK);
            (void)lnvl_sema_analyze(lnv_default_allocator(), cst, NULL, &doc, &diags);
            for (i = 0u; diags != NULL && i < diags->count; ++i) said = said || strstr(diags->items[i].message, "is what the user changes") != NULL;
            if (refused != said) printf("      '%s' of '%s': %d in the program, %d in the layout\n", prop->name, schema->widgets[w].name, refused, said);
            LNV_CHECK(refused == said);
            both += refused && said;
            free_ones += !refused && !said;
            lnvl_sema_diag_list_destroy(diags);
            lnvl_sema_doc_destroy(doc);
            lnvl_cst_destroy(cst);
        }
        lnv_node_destroy(f.ui, n);
    }
    LNV_CHECK(both > 15u && free_ones > 1000u);
    lm_close_(&f);
}

/* One document in two windows whose controls do not agree on what a name stands for. */
static void test_lm_two_uis(void)
{
    static const char *const NAMES[2][3] = { { "dark", "dim", "bright" }, { "bright", "dim", "dark" } };
    static const char UI[] =
        "--! lnvl 1\n"
        "{ Column; { Lamp; id = \"lamp\"; };\n"
        "  machine = { states = { a = { [\"lamp.glow\"] = \"bright\"; [\"lamp.opacity\"] = 0.5; }; }; };\n"
        "}\n";
    LmFx_ f, g;
    LmFx_ *each[2];
    LnvNode other = { 0u };
    uint32_t i;
    each[0] = &f;
    each[1] = &g;
    LNV_REQUIRE(lm_open_(&f, true) && lm_open_(&g, true));
    lnv_ui_destroy(g.ui); /* the second window is one of the same program */
    g.ui = NULL;
    LNV_REQUIRE(lnv_ui_create(f.ctx, NULL, &g.ui) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(g.ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    LNV_CHECK_OK(lnv_layout_enable_machines(g.ui));
    for (i = 0u; i < 2u; ++i) {
        LnvWidgetClassDesc cd;
        LnvPropertyDesc pd[2];
        LnvWidgetClassId cls = 0u;
        memset(&cd, 0, sizeof(cd));
        memset(pd, 0, sizeof(pd));
        pd[0].name = i == 0u ? "glow" : "hum"; /* and the numbers of the properties are other ones */
        pd[0].type = LNV_VALUE_ENUM;
        pd[1] = pd[0];
        pd[1].name = i == 0u ? "hum" : "glow";
        pd[0].value_names = pd[1].value_names = NAMES[i];
        pd[0].value_name_count = pd[1].value_name_count = 3u;
        cd.size = (uint32_t)sizeof(cd);
        cd.name = "Lamp";
        cd.properties = pd;
        cd.property_count = 2u;
        LNV_REQUIRE(lnv_ui_register_widget(each[i]->ui, &cd, &cls) == LNV_OK);
    }
    LNV_REQUIRE(lm_load_(&f, UI, &f.doc) == LNV_OK);
    LNV_REQUIRE(lm_put_(&f) == LNV_OK);
    {
        LnvLayoutInstance *inst = NULL;
        LnvPropId glow = 0u;
        LnvValue v;
        LNV_REQUIRE(lnv_layout_instantiate(g.ui, f.doc, NULL, &inst) == LNV_OK);
        other = lnv_ui_find(g.ui, lnv_layout_instance_root(inst), "lamp");
        LNV_CHECK_OK(lnv_ui_find_property(g.ui, "glow", &glow));
        LNV_CHECK_OK(lnv_node_get(g.ui, other, glow, &v));
        LNV_CHECK_EQ_INT(v.u.bits, 0);
        LNV_CHECK_OK(lnv_ui_find_property(f.ui, "glow", &glow));
        LNV_CHECK_OK(lnv_node_get(f.ui, lm_at_(&f, "lamp"), glow, &v));
        LNV_CHECK_EQ_INT(v.u.bits, 2);
        lnv_layout_instance_destroy(inst);
    }
    lnv_ui_destroy(g.ui);
    lm_close_(&f);
    lnv_context_destroy(g.ctx);
    LNV_CHECK_EQ_INT(g.count.live, 0);
    lnv_store_destroy(g.data);
    lnv_context_destroy(g.data_ctx);
}

/* What a program without the property is told, and what it has then: nothing. */
static void test_lm_no_such_property(void)
{
    static const char UI[] = "--! lnvl 1\n{ Column; { Lamp; id = \"lamp\"; }; machine = { states = { a = { [\"lamp.glow\"] = 1; }; }; }; }\n";
    LnvWidgetClassDesc cd;
    LnvPropertyDesc pd;
    LnvWidgetClassId cls = 0u;
    LmFx_ f, g;
    memset(&cd, 0, sizeof(cd));
    memset(&pd, 0, sizeof(pd));
    pd.name = "glow";
    pd.type = LNV_VALUE_FLOAT;
    cd.size = (uint32_t)sizeof(cd);
    cd.name = "Lamp";
    LNV_REQUIRE(lm_open_(&f, true) && lm_open_(&g, true));
    LNV_REQUIRE(lnv_ui_register_widget(g.ui, &cd, &cls) == LNV_OK);
    cd.properties = &pd;
    cd.property_count = 1u;
    LNV_REQUIRE(lnv_ui_register_widget(f.ui, &cd, &cls) == LNV_OK);
    LNV_REQUIRE(lm_load_(&f, UI, &f.doc) == LNV_OK); /* it knows the one of `f` */
    LNV_CHECK_EQ_INT(lnv_layout_instantiate(g.ui, f.doc, NULL, &g.inst), LNV_ERR_NOT_FOUND);
    LNV_CHECK(g.inst == NULL);
    LNV_CHECK_EQ_INT(lnv_node_child_count(g.ui, lnv_ui_root(g.ui)), 0);
    LNV_CHECK_OK(lm_put_(&f));
    lm_close_(&f);
    lm_close_(&g);
}

/* Instantiating a document into a different LnvContext first must not cache a machine owned by
 * that other context on doc->machines: destroying the other context first must leave 0 leaks and
 * releasing the document afterward must not free into the destroyed context/allocator. */
static void test_lm_other_context_first(void)
{
    static const char UI[] = "--! lnvl 1\n{ Column; { Lamp; id = \"lamp\"; }; machine = { states = { a = { [\"lamp.glow\"] = 1; }; }; }; }\n";
    LnvWidgetClassDesc cd;
    LnvPropertyDesc pd;
    LnvWidgetClassId cls = 0u;
    LmFx_ f, g;
    LnvLayoutInstance *inst = NULL;

    memset(&cd, 0, sizeof(cd));
    memset(&pd, 0, sizeof(pd));
    pd.name = "glow";
    pd.type = LNV_VALUE_FLOAT;
    cd.size = (uint32_t)sizeof(cd);
    cd.name = "Lamp";
    cd.properties = &pd;
    cd.property_count = 1u;

    LNV_REQUIRE(lm_open_(&f, true) && lm_open_(&g, true));
    LNV_REQUIRE(lnv_ui_register_widget(f.ui, &cd, &cls) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget(g.ui, &cd, &cls) == LNV_OK);
    LNV_REQUIRE(lm_load_(&f, UI, &f.doc) == LNV_OK);

    /* Instantiate into g.ui (g.ctx) BEFORE f.ui ever instantiates f.doc. */
    LNV_REQUIRE(lnv_layout_instantiate(g.ui, f.doc, NULL, &inst) == LNV_OK);
    lnv_layout_instance_destroy(inst);
    lnv_ui_destroy(g.ui);
    lnv_context_destroy(g.ctx);
    LNV_CHECK_EQ_INT(g.count.live, 0);
    lnv_store_destroy(g.data);
    lnv_context_destroy(g.data_ctx);

    /* Now instantiate in f.ui and release f.doc on f.ctx cleanly. */
    LNV_CHECK_OK(lm_put_(&f));
    lm_close_(&f);
}

/* OOM retry on a state machine input at bind_slots[i >= 1] (after another binding) must still
 * be visited by inst_run_late_ on the next update (inputs_again must be cleared before the loop). */
static void test_lm_no_memory_second_slot(void)
{
    static const char UI[] = LM_BOX(
        "{ Text; id = \"other\"; text = bind \"m.other\"; };\n"
        "{ Text; id = \"t\"; };\n"
        "machine = { states = { off = {}; on = { [\"t.text\"] = bind \"m.word\"; }; };\n"
        "            transitions = { { to = \"on\"; when = bind \"m.word ~= ''\"; }; { to = \"off\"; }; }; timing = { duration = 0; }; };");
    static const char WORDS[2][64] = { "second slot long string one for oom retry verification check", "second slot long string two for oom retry verification check" };
    LmFx_ f;
    int64_t at;
    bool done = false;
    LNV_REQUIRE(lm_open_(&f, true));
    lm_word_(&f, "m.other", "hello");
    lm_word_(&f, "m.word", "");
    LNV_REQUIRE(lm_load_(&f, UI, &f.doc) == LNV_OK);
    LNV_REQUIRE(lm_put_(&f) == LNV_OK);
    lm_step_(&f, 16);
    f.count.once = true;
    for (at = 0; at < 40 && !done; ++at) {
        lm_word_(&f, "m.word", "");
        lm_step_(&f, 16);
        f.count.failed = false;
        f.count.fail_after = at;
        lm_word_(&f, "m.word", WORDS[at % 2]);
        f.count.fail_after = -1;
        done = !f.count.failed;
        lm_step_(&f, 16);
        lm_step_(&f, 16);
        LM_IN(&f, "", "on");
        LNV_CHECK(lm_text_(&f, "t", WORDS[at % 2]));
    }
    LNV_CHECK(done && at > 1);
    lm_close_(&f);
}

LNV_TEST_SUITE(layout_machine) = {
    { "layout.runtime.machine.play_button", test_lm_play_button },
    { "layout.runtime.machine.pull_to_refresh", test_lm_pull_to_refresh },
    { "layout.runtime.machine.binary_moves_the_same", test_lm_binary_moves_the_same },
    { "layout.runtime.machine.essential", test_lm_essential },
#if defined(LNV_TEST_INSPECT)
    { "layout.runtime.machine.inspector", test_lm_inspector },
#endif
    { "layout.runtime.machine.targets", test_lm_targets },
    { "layout.runtime.machine.rows", test_lm_rows },
    { "layout.runtime.machine.comes_back", test_lm_comes_back },
    { "layout.runtime.machine.clash", test_lm_clash },
    { "layout.runtime.machine.reload", test_lm_reload },
    { "layout.runtime.machine.other_model", test_lm_other_model },
    { "layout.runtime.machine.values", test_lm_values },
    { "layout.runtime.machine.handlers", test_lm_handlers },
    { "layout.runtime.machine.not_enabled", test_lm_not_enabled },
    { "layout.runtime.machine.not_enabled_in_this_ui", test_lm_not_enabled_in_this_ui },
    { "layout.runtime.machine.the_application_takes_over", test_lm_the_application_takes_over },
    { "layout.runtime.machine.changed_file", test_lm_changed_file },
    { "layout.runtime.machine.exchanged_inputs", test_lm_exchanged_inputs },
    { "layout.runtime.machine.trigger_with_a_binding", test_lm_trigger_with_a_binding },
    { "layout.runtime.machine.what_the_user_changes", test_lm_what_the_user_changes },
    { "layout.runtime.machine.two_uis", test_lm_two_uis },
    { "layout.runtime.machine.no_such_property", test_lm_no_such_property },
    { "layout.runtime.machine.out_of_memory", test_lm_out_of_memory },
    { "layout.runtime.machine.no_memory_for_a_value", test_lm_no_memory_for_a_value },
    { "layout.runtime.machine.other_context_first", test_lm_other_context_first },
    { "layout.runtime.machine.no_memory_second_slot", test_lm_no_memory_second_slot },
};

LNV_TEST_SUITE_COUNT(layout_machine);
