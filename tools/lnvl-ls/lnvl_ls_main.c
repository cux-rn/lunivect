/*
 * lnvl-ls - Lunivect Layout v1 Language Server executable (stdio JSON-RPC 2.0; T4-LSP-01, ADR-0017).
 * SPDX-License-Identifier: MIT
 *
 * Links ONLY Lunivect::LayoutSyntax (Lunivect::Core). Zero graphics or runtime JSON dependencies.
 */
#include "lnvl_lsp_server.h"

#include <stdio.h>
#include <string.h>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#endif

static void print_help_(void)
{
    (void)fprintf(stdout,
                  "lnvl-ls %s - Lunivect Layout v1 Language Server (LSP 3.17 over stdio)\n"
                  "Usage:\n"
                  "  lnvl-ls            Start JSON-RPC 2.0 LSP server on stdin/stdout\n"
                  "  lnvl-ls --stdio    Same as no arguments\n"
                  "  --widgets FILE     Also know the widgets of the application in FILE, which\n"
                  "                     lnv_layout_schema_write_json has written; can be given several times\n"
                  "  lnvl-ls --version  Print version and exit\n"
                  "  lnvl-ls --help     Print this help and exit\n",
                  LNVL_LS_VERSION);
}

int main(int argc, char **argv)
{
    int i;
    LnvlLspServer *srv = NULL;
    LnvlRpcReader in;
    LnvlRpcWriter out;
    int rc;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--version") == 0 || strcmp(argv[i], "-V") == 0) {
            (void)fprintf(stdout, "lnvl-ls %s\n", LNVL_LS_VERSION);
            return 0;
        }
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_help_();
            return 0;
        }
        if (strcmp(argv[i], "--stdio") == 0) {
            continue;
        }
        if (strcmp(argv[i], "--widgets") == 0 && i + 1 < argc) {
            i++;
            continue;
        }
        (void)fprintf(stderr, "lnvl-ls: unknown option '%s'\n", argv[i]);
        return 2;
    }

#if defined(_WIN32)
    /* LSP Content-Length framing requires exact CRLF byte counts on stdin/stdout. */
    (void)_setmode(_fileno(stdin), _O_BINARY);
    (void)_setmode(_fileno(stdout), _O_BINARY);
#endif

    if (lnvl_lsp_server_create(NULL, &srv) != LNV_OK) {
        (void)fprintf(stderr, "lnvl-ls: out of memory\n");
        return 1;
    }
    for (i = 1; i + 1 < argc; i++) {
        char why[LNVL_WIDGETS_ERROR_BYTES];
        if (strcmp(argv[i], "--widgets") != 0) continue;
        if (lnvl_lsp_server_add_widgets(srv, argv[++i], why, sizeof(why)) != LNV_OK) {
            (void)fprintf(stderr, "lnvl-ls: --widgets: %s\n", why[0] != '\0' ? why : "out of memory");
        }
    }
    in = lnvl_rpc_file_reader(stdin);
    out = lnvl_rpc_file_writer(stdout);
    rc = lnvl_lsp_server_run(srv, &in, &out);
    lnvl_lsp_server_destroy(srv);
    return rc;
}
