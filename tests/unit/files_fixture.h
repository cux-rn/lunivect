/*
 * Lunivect - tests: a folder of its own on the disk, and the system calls to fill it.
 * SPDX-License-Identifier: MIT
 *
 * Nothing here uses the functions under test. Paths are absolute UTF-8 with '/', of any length, and are taken literally:
 * "a." and "NUL" can be made on Windows too.
 */
#ifndef LUNIVECT_TESTS_FILES_FIXTURE_H
#define LUNIVECT_TESTS_FILES_FIXTURE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FILES_PATH_MAX 6000

typedef struct FilesFolder {
    char path[400];
    bool made;
} FilesFolder;

/* A new empty folder "<temporary files>/lnv_<tag>_<process>". */
bool files_folder_begin(FilesFolder *f, const char *tag);
/* Deletes it with everything in it, and never goes through a link. */
void files_folder_end(FilesFolder *f);
/* "<folder>/<name>"; the text is good until the eighth call after this one. */
const char *files_in(const FilesFolder *f, const char *name);

bool files_make_dir(const char *path);
bool files_write(const char *path, const void *data, size_t size);
/* Size of the content, or -1. At most `cap` bytes go to `out`. */
int64_t files_read(const char *path, void *out, size_t cap);
/* Is there something with this name, a link that leads nowhere included? */
bool files_exists(const char *path);
bool files_remove(const char *path);
/* A symbolic link. Windows: false without the right to make one. `folder` matters on Windows only. */
bool files_symlink(const char *target, const char *path, bool folder);
/* A Windows junction, which needs no right; elsewhere a symbolic link. `target` is absolute. */
bool files_junction(const char *target, const char *path);
bool files_set_read_only(const char *path, bool read_only);
bool files_set_time(const char *path, int64_t unix_ns);
/* `folder` and names of 50 characters behind it, all of them made, so that `out` has at least `chars` characters. */
bool files_make_long(const char *folder, size_t chars, char *out, size_t cap);
/* The number of names directly in a folder, or -1. */
int files_count(const char *path);

#endif
