/*
 * Corpus replay driver for compilers without libFuzzer (e.g. MSVC). Accepts individual file
 * paths and/or directory paths on the command line, replaying every regular file through
 * LLVMFuzzerTestOneInput in deterministic lexicographical order per directory.
 * SPDX-License-Identifier: MIT
 */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "lunivect/core.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#if defined(_MSC_VER)
#include <crtdbg.h>
#endif
#else
#include <dirent.h>
#include <sys/stat.h>
#endif

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

static int cmp_str_ptr_(const void *a, const void *b)
{
    const char *sa = *(const char *const *)a;
    const char *sb = *(const char *const *)b;
    return strcmp(sa, sb);
}

static char *dup_str_(const char *s)
{
    size_t n = strlen(s);
    char *copy = (char *)malloc(n + 1u);
    if (copy == NULL) {
        return NULL;
    }
    memcpy(copy, s, n + 1u);
    return copy;
}

static char *join_path_(const char *dir, const char *name)
{
    size_t dlen = strlen(dir);
    size_t nlen = strlen(name);
    int need_sep = (dlen > 0u && dir[dlen - 1u] != '/' && dir[dlen - 1u] != '\\');
    size_t total;
    char *out;

    if (dlen > SIZE_MAX - nlen - 2u) {
        return NULL;
    }
    total = dlen + (size_t)need_sep + nlen;
    out = (char *)malloc(total + 1u);
    if (out == NULL) {
        return NULL;
    }
    memcpy(out, dir, dlen);
    if (need_sep) {
        out[dlen] = '/';
        memcpy(out + dlen + 1u, name, nlen + 1u);
    } else {
        memcpy(out + dlen, name, nlen + 1u);
    }
    return out;
}

#define REPLAY_BEFORE 16u   /* bytes in front of the input, so that it begins where any type may */

static int replay_file_(const char *path)
{
    void *data = NULL;
    size_t size = 0u;
    uint8_t *block;

    if (lnv_fs_read_all(lnv_native_file_system(), path, NULL, (size_t)1u << 30, &data, &size) != LNV_OK) {
        fprintf(stderr, "cannot read %s\n", path);
        return 2;
    }
    /* As from libFuzzer, the block ends with the input: AddressSanitizer sees a read behind it. */
    block = (uint8_t *)malloc(size + REPLAY_BEFORE);
    if (block != NULL && size != 0u) {
        memcpy(block + REPLAY_BEFORE, data, size);
    }
    lnv_free(lnv_default_allocator(), data, size + 1u, 1u);
    if (block == NULL) {
        return 2;
    }
    (void)LLVMFuzzerTestOneInput(block + REPLAY_BEFORE, size);
    free(block);
    return 0;
}

static int push_name_(char ***items, size_t *count, size_t *cap, const char *name)
{
    char *copy;
    if (*count == *cap) {
        size_t next_cap = (*cap == 0u) ? 64u : (*cap * 2u);
        char **grown;
        if (next_cap < *cap || next_cap > SIZE_MAX / sizeof(char *)) {
            return 2;
        }
        grown = (char **)realloc(*items, next_cap * sizeof(char *));
        if (grown == NULL) {
            return 2;
        }
        *items = grown;
        *cap = next_cap;
    }
    copy = dup_str_(name);
    if (copy == NULL) {
        return 2;
    }
    (*items)[(*count)++] = copy;
    return 0;
}

static void free_names_(char **items, size_t count)
{
    size_t i;
    for (i = 0u; i < count; ++i) {
        free(items[i]);
    }
    free(items);
}

static int is_dir_(const char *path)
{
#if defined(_WIN32)
    DWORD attrs = GetFileAttributesA(path);
    return (attrs != INVALID_FILE_ATTRIBUTES) && ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0u);
#else
    struct stat st;
    return (stat(path, &st) == 0) && S_ISDIR(st.st_mode);
#endif
}

static int replay_dir_(const char *dir, int allow_empty, size_t *replayed)
{
    char **names = NULL;
    size_t count = 0u;
    size_t cap = 0u;
    size_t i;
    int rc = 0;

#if defined(_WIN32)
    char *pattern = join_path_(dir, "*");
    WIN32_FIND_DATAA fd;
    HANDLE h;
    if (pattern == NULL) {
        return 2;
    }
    h = FindFirstFileA(pattern, &fd);
    free(pattern);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND) {
            if (allow_empty) {
                return 0;
            }
            fprintf(stderr, "empty corpus directory: %s\n", dir);
            return 2;
        }
        fprintf(stderr, "cannot scan directory %s (err=%lu)\n", dir, (unsigned long)err);
        return 2;
    }
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0u) {
            continue;
        }
        if (push_name_(&names, &count, &cap, fd.cFileName) != 0) {
            FindClose(h);
            free_names_(names, count);
            return 2;
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *dp = opendir(dir);
    struct dirent *ent;
    if (dp == NULL) {
        fprintf(stderr, "cannot open directory %s\n", dir);
        return 2;
    }
    while ((ent = readdir(dp)) != NULL) {
        char *full;
        struct stat st;
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
            continue;
        }
        full = join_path_(dir, ent->d_name);
        if (full == NULL) {
            closedir(dp);
            free_names_(names, count);
            return 2;
        }
        if (stat(full, &st) == 0 && S_ISREG(st.st_mode)) {
            if (push_name_(&names, &count, &cap, ent->d_name) != 0) {
                free(full);
                closedir(dp);
                free_names_(names, count);
                return 2;
            }
        }
        free(full);
    }
    closedir(dp);
#endif

    if (count == 0u) {
        free_names_(names, count);
        if (allow_empty) {
            return 0;
        }
        fprintf(stderr, "empty corpus directory: %s\n", dir);
        return 2;
    }

    if (count > 1u) {
        qsort(names, count, sizeof(char *), cmp_str_ptr_);
    }

    for (i = 0u; i < count; ++i) {
        char *full = join_path_(dir, names[i]);
        if (full == NULL) {
            rc = 2;
            break;
        }
        rc = replay_file_(full);
        free(full);
        if (rc != 0) {
            break;
        }
        (*replayed)++;
    }

    free_names_(names, count);
    return rc;
}

int main(int argc, char **argv)
{
    int i;
    int allow_empty = 0;
    size_t replayed = 0u;
#if defined(_WIN32) && defined(_MSC_VER)
    /* Prevent MSVC Debug CRT from popping a blocking modal dialog on abort(). */
    _set_abort_behavior(0u, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    /* Nor on an assertion of the CRT, e.g. for a block that is not from its heap. */
    (void)_CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE | _CRTDBG_MODE_DEBUG);
    (void)_CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
    (void)_CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE | _CRTDBG_MODE_DEBUG);
    (void)_CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
#endif
    for (i = 1; i < argc; ++i) {
        int rc;
        if (strcmp(argv[i], "--allow-empty") == 0) {
            allow_empty = 1;
            continue;
        }
        if (is_dir_(argv[i])) {
            rc = replay_dir_(argv[i], allow_empty, &replayed);
        } else {
            rc = replay_file_(argv[i]);
            if (rc == 0) {
                replayed++;
            }
        }
        if (rc != 0) {
            return rc;
        }
    }
    printf("replayed %zu inputs\n", replayed);
    return 0;
}
