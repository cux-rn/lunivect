/*
 * See bench_arguments.h.
 * SPDX-License-Identifier: MIT
 */
#include "bench_arguments.h"

#include <stdlib.h>
#include <string.h>

/* The next word of `*at` in `out`, cut if it is too long; false: there is none. */
static bool bs_word(const char **at, char *out, size_t cap)
{
    size_t n = 0u;
    while (**at == ' ') ++*at;
    while (**at != '\0' && **at != ' ') {
        if (n + 1u < cap) out[n++] = **at;
        ++*at;
    }
    out[n] = '\0';
    return n != 0u;
}

LnvResult bs_read(const char *arguments, BsWhat *out)
{
    const char *at = arguments;
    char word[32], value[32];
    char *end = value;
    unsigned long whole;
    memset(out, 0, sizeof(*out));
    memcpy(out->scene, "all", 4u);
    out->seconds = 8.0;
    while (bs_word(&at, word, sizeof(word))) {
        if (strcmp(word, "--effects") == 0) {
            out->effects = true;
            continue;
        }
        if (!bs_word(&at, value, sizeof(value))) return LNV_ERR_INVALID_ARGUMENT;
        if (strcmp(word, "--scene") == 0) {
            memcpy(out->scene, value, sizeof(value));
            continue;
        }
        if (strcmp(word, "--seconds") == 0) out->seconds = strtod(value, &end);
        else if (strcmp(word, "--heat") != 0) return LNV_ERR_INVALID_ARGUMENT;
        else {
            whole = strtoul(value, &end, 10);
            if (whole > 600u) return LNV_ERR_INVALID_ARGUMENT;
            out->heat_s = (uint32_t)whole;
        }
        if (*end != '\0') return LNV_ERR_INVALID_ARGUMENT;
    }
    return out->seconds >= 0.5 && out->seconds <= 20.0 ? LNV_OK : LNV_ERR_INVALID_ARGUMENT;
}
