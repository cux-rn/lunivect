/*
 * A folder with fonts that fontconfig takes for those of the system, so that a test does not depend on what is installed.
 * Linux only; define _GNU_SOURCE before the first include (mkdtemp, setenv).
 * SPDX-License-Identifier: MIT
 */
#ifndef LNV_TEST_FONT_FOLDER_H
#define LNV_TEST_FONT_FOLDER_H

#include "lnv_test.h"

#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct LnvTestFontFolder {
    char folder[64];
    char *old_file;
} LnvTestFontFolder;

static void lnv_test_fonts_add(const LnvTestFontFolder *s, const char *name, const void *data, size_t size)
{
    char path[128];
    FILE *file;
    int fd, n = snprintf(path, sizeof(path), "%s/%s", s->folder, name);
    LNV_REQUIRE(n > 0 && (size_t)n < sizeof(path));
    fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    LNV_REQUIRE(fd >= 0);
    file = fdopen(fd, "wb");
    LNV_REQUIRE(file != NULL);
    LNV_CHECK(fwrite(data, 1u, size, file) == size);
    LNV_CHECK(fclose(file) == 0);
}

/* An empty folder: add the fonts, and then lnv_test_fonts_use. */
static void lnv_test_fonts_open(LnvTestFontFolder *s)
{
    memset(s, 0, sizeof(*s));
    (void)snprintf(s->folder, sizeof(s->folder), "/tmp/lnv-fonts-XXXXXX");
    LNV_REQUIRE(mkdtemp(s->folder) != NULL);
}

/* Text engines that are created from now on have these fonts. */
static void lnv_test_fonts_use(LnvTestFontFolder *s)
{
    char conf[512];
    const char *old = getenv("FONTCONFIG_FILE");
    int n = snprintf(conf, sizeof(conf),
                     "<?xml version=\"1.0\"?><!DOCTYPE fontconfig SYSTEM \"urn:fontconfig:fonts.dtd\"><fontconfig>"
                     "<dir>%s</dir><cachedir>%s/cache</cachedir></fontconfig>\n", s->folder, s->folder);
    LNV_REQUIRE(n > 0 && (size_t)n < sizeof(conf));
    lnv_test_fonts_add(s, "fonts.conf", conf, (size_t)n);
    if (old != NULL) {
        s->old_file = strdup(old);
        LNV_REQUIRE(s->old_file != NULL);
    }
    n = snprintf(conf, sizeof(conf), "%s/fonts.conf", s->folder);
    LNV_REQUIRE(n > 0 && (size_t)n < sizeof(conf));
    LNV_REQUIRE(setenv("FONTCONFIG_FILE", conf, 1) == 0);
}

/* The files in `folder`, which hold no folders, and the folder. */
static void lnv_test_fonts_remove_(const char *folder)
{
    DIR *dir = opendir(folder);
    if (dir != NULL) {
        const struct dirent *entry;
        while ((entry = readdir(dir)) != NULL) {
            if (strcmp(entry->d_name, ".") != 0 && strcmp(entry->d_name, "..") != 0) {
                (void)unlinkat(dirfd(dir), entry->d_name, 0);
            }
        }
        (void)closedir(dir);
    }
    (void)rmdir(folder);
}

static void lnv_test_fonts_close(LnvTestFontFolder *s)
{
    char cache[128];
    int n;
    if (s->old_file != NULL) (void)setenv("FONTCONFIG_FILE", s->old_file, 1);
    else (void)unsetenv("FONTCONFIG_FILE");
    free(s->old_file);
    n = snprintf(cache, sizeof(cache), "%s/cache", s->folder); /* of fontconfig */
    if (n > 0 && (size_t)n < sizeof(cache)) lnv_test_fonts_remove_(cache);
    lnv_test_fonts_remove_(s->folder);
    LNV_CHECK(access(s->folder, F_OK) != 0);
}

#endif /* LNV_TEST_FONT_FOLDER_H */
