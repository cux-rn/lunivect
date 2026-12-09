/*
 * Corpus replay driver for compilers without libFuzzer (e.g. MSVC). Runs every file given on
 * the command line (or every file listed in a directory is NOT supported portably; pass files)
 * through LLVMFuzzerTestOneInput. Used as a regression test with the checked-in seed corpus.
 * SPDX-License-Identifier: MIT
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int main(int argc, char **argv)
{
    int i;
#if defined(_WIN32) && defined(_MSC_VER)
    /* Prevent MSVC Debug CRT from popping a blocking modal dialog on abort(). */
    _set_abort_behavior(0u, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    for (i = 1; i < argc; ++i) {
        FILE *f = fopen(argv[i], "rb");
        long len;
        uint8_t *buf;
        if (f == NULL) { fprintf(stderr, "cannot open %s\n", argv[i]); return 2; }
        (void)fseek(f, 0, SEEK_END);
        len = ftell(f);
        (void)fseek(f, 0, SEEK_SET);
        if (len < 0) { fclose(f); return 2; }
        buf = (uint8_t *)malloc((size_t)len + 1u);
        if (buf == NULL) { fclose(f); return 2; }
        if (len > 0 && fread(buf, 1, (size_t)len, f) != (size_t)len) { free(buf); fclose(f); return 2; }
        fclose(f);
        (void)LLVMFuzzerTestOneInput(buf, (size_t)len);
        free(buf);
    }
    printf("replayed %d inputs\n", argc - 1);
    return 0;
}
