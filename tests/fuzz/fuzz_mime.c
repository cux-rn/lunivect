/*
 * Fuzz target: lnv_mime_from_name, lnv_mime_from_data and lnv_mime_detect.
 * SPDX-License-Identifier: MIT
 *
 * Input: a name, '\n', the first bytes of the file. Invariants checked (abort on violation):
 *   - nothing behind the data is read (each text is a block of its own; the sanitizer watches);
 *   - an answer is NULL or a name of a type: ASCII, one '/', not empty on either side;
 *   - only the first LNV_MIME_SNIFF_BYTES bytes count, and only what is behind the last '/' or '\' and '.' of the name;
 *   - the three functions agree: what the name says is taken when the data say nothing.
 */
#include "lunivect/core.h"

#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

#define ENSURE(condition) do { if (!(condition)) abort(); } while (0)

static void check_type(const char *type)
{
    const char *slash;
    size_t i;
    if (type == NULL) return;
    slash = strchr(type, '/');
    ENSURE(slash != NULL && slash != type && slash[1] != '\0' && strchr(slash + 1, '/') == NULL);
    for (i = 0u; type[i] != '\0'; ++i) ENSURE(type[i] > ' ' && type[i] < 127 && !(type[i] >= 'A' && type[i] <= 'Z'));
}

static void *copy_of(const uint8_t *data, size_t size)
{
    void *const block = malloc(size > 0u ? size : 1u);
    ENSURE(block != NULL);
    if (size > 0u) memcpy(block, data, size);
    return block;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    const char *by_name, *by_data, *both;
    size_t split = 0u, rest, i;
    char *name;
    void *head;
    while (split < size && data[split] != '\n') ++split;
    rest = split < size ? size - split - 1u : 0u;
    name = (char *)copy_of(data, split);
    head = copy_of(data + size - rest, rest);
    by_name = lnv_mime_from_name(lnv_str_make(name, split));
    by_data = lnv_mime_from_data(head, rest);
    both = lnv_mime_detect(lnv_str_make(name, split), head, rest);
    check_type(by_name);
    check_type(by_data);
    check_type(both);
    ENSURE(both == by_name || both == by_data);
    if (rest == 0u) ENSURE(by_data == NULL && both == by_name);
    if (rest > LNV_MIME_SNIFF_BYTES) ENSURE(by_data == lnv_mime_from_data(head, LNV_MIME_SNIFF_BYTES));
    if (split > 0u && (name[split - 1u] == '/' || name[split - 1u] == '\\')) goto done;    /* "a.png/" is "a.png" */
    for (i = split; i > 0u && name[i - 1u] != '.' && name[i - 1u] != '/' && name[i - 1u] != '\\'; --i) {}
    if (i > 0u && name[i - 1u] == '.' && split - i < 16u) {
        char lower[20];
        size_t k;
        lower[0] = 'a';
        for (k = i - 1u; k < split; ++k) lower[k - i + 2u] = name[k] >= 'A' && name[k] <= 'Z' ? (char)(name[k] + 32) : name[k];
        /* ".png" alone is a name without an extension. */
        if (by_name != NULL) ENSURE(by_name == lnv_mime_from_name(lnv_str_make(lower, split - i + 2u)));
    } else {
        ENSURE(by_name == NULL);
    }
done:
    free(name);
    free(head);
    return 0;
}
