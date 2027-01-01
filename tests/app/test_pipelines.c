/*
 * Tests: what the driver has made of the pipelines, from one start of the program to the next (RFC-0060 section 5). On a device that
 * is not there, in a folder of their own.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "files_fixture.h"
#include "../gpu/test_backend.h"
#include "pipelines.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PT_HEAD 64u

typedef struct Pt {
    FilesFolder disk;
    LnvContext *ctx;
    TestBackend tb;
    LnvGpuDevice *dev;
    LnvAppPipelines_ p;
    char folder[450], file[500], mark[500];
} Pt;

/* A start of the program, with a driver that has made `made` bytes by now. */
static bool pt_start(Pt *t, size_t made)
{
    if (lnv_context_create(NULL, &t->ctx) != LNV_OK) return false;
    tb_init(&t->tb, false);
    if (made != 0u) tb_enable_pipeline_cache(&t->tb, made);
    if (lnv_gpu_device_create_custom(t->ctx, NULL, &t->tb.iface, &t->tb, &t->dev) != LNV_OK) return false;
    lnv_app_pipelines_open_(&t->p, t->ctx, t->dev, t->folder);
    return true;
}

static void pt_stop(Pt *t)
{
    lnv_app_pipelines_close_(&t->p);
    lnv_gpu_device_destroy(t->dev);
    tb_free(&t->tb);
    lnv_context_destroy(t->ctx);
    t->dev = NULL;
    t->ctx = NULL;
}

static bool pt_begin(Pt *t)
{
    memset(t, 0, sizeof(*t));
    if (!files_folder_begin(&t->disk, "pipelines")) return false;
    (void)snprintf(t->folder, sizeof(t->folder), "%s", files_in(&t->disk, "cache/lunivect"));      /* not there yet */
    (void)snprintf(t->file, sizeof(t->file), "%s/pipelines.bin", t->folder);
    (void)snprintf(t->mark, sizeof(t->mark), "%s/pipelines.trying", t->folder);
    return true;
}

/* The first start makes them, the second has them. */
static void test_kept(void)
{
    char other[500];
    static uint8_t was[1024], is[1024];
    Pt t;
    LNV_REQUIRE(pt_begin(&t));
    LNV_REQUIRE(pt_start(&t, 100u));
    LNV_CHECK_EQ_U64(t.tb.cache_sets, 0u);
    lnv_app_pipelines_shown_(&t.p);
    lnv_app_pipelines_keep_(&t.p);                    /* nothing new since the start: nothing is written */
    LNV_CHECK(!files_exists(t.folder));
    t.tb.made_size = 700u;
    lnv_app_pipelines_keep_(&t.p);
    LNV_CHECK_EQ_INT(files_read(t.file, was, sizeof(was)), 700 + (int)PT_HEAD);
    LNV_CHECK(files_remove(t.file));
    lnv_app_pipelines_keep_(&t.p);                    /* and not twice */
    LNV_CHECK(!files_exists(t.file));
    LNV_CHECK(files_write(t.file, was, 700u + PT_HEAD));
    pt_stop(&t);

    LNV_REQUIRE(pt_start(&t, 700u));
    LNV_CHECK(t.tb.cache_sets == 1u && t.tb.given_size == 700u);
    LNV_CHECK(files_exists(t.mark));                  /* until something is on the screen */
    lnv_app_pipelines_shown_(&t.p);
    LNV_CHECK(!files_exists(t.mark) && files_exists(t.file));
    t.tb.made_size = 800u;
    (void)snprintf(other, sizeof(other), "%s/pipelines.bin.tmp.7869.1", t.folder);      /* the program ended while it was writing */
    LNV_CHECK(files_put(other, "x"));
    lnv_app_pipelines_keep_(&t.p);
    LNV_CHECK(!files_exists(other));
    LNV_CHECK_EQ_INT(files_read(t.file, is, sizeof(is)), 800 + (int)PT_HEAD);
    pt_stop(&t);

    LNV_REQUIRE(pt_start(&t, 0u));                    /* a device that has no such thing leaves everything alone */
    lnv_app_pipelines_shown_(&t.p);
    lnv_app_pipelines_keep_(&t.p);
    LNV_CHECK(files_exists(t.file) && !files_exists(t.mark));
    pt_stop(&t);
    files_folder_end(&t.disk);
}

/* The program ended after it had read them, and before it showed anything: that may have been the driver. */
static void test_nothing_shown(void)
{
    Pt t;
    LNV_REQUIRE(pt_begin(&t));
    LNV_REQUIRE(pt_start(&t, 100u));
    t.tb.made_size = 700u;
    lnv_app_pipelines_keep_(&t.p);
    pt_stop(&t);
    LNV_REQUIRE(pt_start(&t, 700u));
    LNV_CHECK(t.tb.cache_sets == 1u && files_exists(t.mark));
    pt_stop(&t);

    LNV_REQUIRE(pt_start(&t, 100u));
    LNV_CHECK_EQ_U64(t.tb.cache_sets, 0u);
    LNV_CHECK(!files_exists(t.mark) && !files_exists(t.file));
    t.tb.made_size = 700u;
    lnv_app_pipelines_keep_(&t.p);                    /* and the next one has a file again */
    pt_stop(&t);
    LNV_REQUIRE(pt_start(&t, 700u));
    LNV_CHECK_EQ_U64(t.tb.cache_sets, 1u);
    pt_stop(&t);
    files_folder_end(&t.disk);
}

/* A file that cannot be used is gone afterwards, and the program runs as without it. */
static void test_not_ours(void)
{
    const size_t too_much = LNV_GPU_PIPELINE_CACHE_MAX + 1u;
    uint8_t *data = (uint8_t *)calloc(1u, too_much);
    uint32_t i;
    LNV_REQUIRE(data != NULL);
    for (i = 0u; i < 4u; ++i) {
        Pt t;
        LNV_REQUIRE(pt_begin(&t));
        LNV_REQUIRE(pt_start(&t, 100u));
        t.tb.made_size = 700u;
        lnv_app_pipelines_keep_(&t.p);
        pt_stop(&t);
        if (i == 0u) LNV_CHECK(files_write(t.file, data, too_much));
        else if (i == 1u) LNV_CHECK(files_write(t.file, data, 0u));
        else if (i == 2u) {
            LNV_CHECK_EQ_INT(files_read(t.file, data, 700u + PT_HEAD), 700 + (int)PT_HEAD);
            data[300] ^= 1u;
            LNV_CHECK(files_write(t.file, data, 700u + PT_HEAD));
        }
        LNV_REQUIRE(lnv_context_create(NULL, &t.ctx) == LNV_OK);
        tb_init(&t.tb, false);
        tb_enable_pipeline_cache(&t.tb, 100u);
        if (i == 3u) t.tb.cache_key.driver_version++;      /* the system has been updated */
        LNV_REQUIRE(lnv_gpu_device_create_custom(t.ctx, NULL, &t.tb.iface, &t.tb, &t.dev) == LNV_OK);
        lnv_app_pipelines_open_(&t.p, t.ctx, t.dev, t.folder);
        if (t.tb.cache_sets != 0u || files_exists(t.file) || files_exists(t.mark)) lnv_test_failf(__FILE__, __LINE__, "file %u", (unsigned)i);
        t.tb.made_size = 701u;
        lnv_app_pipelines_keep_(&t.p);
        LNV_CHECK(files_exists(t.file));
        pt_stop(&t);
        files_folder_end(&t.disk);
    }
    free(data);
}

/* Where nothing can be written, nothing is read either: without the mark the next start could not know. */
static void test_no_place(void)
{
    static uint8_t was[1024];
    Pt t;
    int64_t size;
    LNV_REQUIRE(pt_begin(&t));
    LNV_REQUIRE(pt_start(&t, 100u));
    t.tb.made_size = 700u;
    lnv_app_pipelines_keep_(&t.p);
    pt_stop(&t);
    size = files_read(t.file, was, sizeof(was));
    LNV_CHECK(files_make_dir(t.mark));                /* a folder with its name: it cannot be written */
    LNV_CHECK(files_put(files_in(&t.disk, "cache/lunivect/pipelines.trying/x"), "x"));
    LNV_REQUIRE(pt_start(&t, 100u));
    LNV_CHECK_EQ_U64(t.tb.cache_sets, 0u);
    lnv_app_pipelines_shown_(&t.p);
    pt_stop(&t);
    LNV_CHECK(size > 0);
    files_folder_end(&t.disk);

    LNV_REQUIRE(pt_begin(&t));
    LNV_CHECK(files_put(files_in(&t.disk, "cache"), "a file"));
    LNV_REQUIRE(pt_start(&t, 100u));
    t.tb.made_size = 700u;
    lnv_app_pipelines_keep_(&t.p);                    /* fails, and that is all */
    t.tb.next_cache_result = LNV_ERR_OUT_OF_MEMORY;
    lnv_app_pipelines_keep_(&t.p);
    LNV_CHECK(files_has(files_in(&t.disk, "cache"), "a file"));
    pt_stop(&t);
    files_folder_end(&t.disk);
}

LNV_TEST_SUITE(app_pipelines) = {
    {"app.pipeline_cache.kept", test_kept},
    {"app.pipeline_cache.nothing_shown", test_nothing_shown},
    {"app.pipeline_cache.not_ours", test_not_ours},
    {"app.pipeline_cache.no_place", test_no_place},
};
LNV_TEST_SUITE_COUNT(app_pipelines);
